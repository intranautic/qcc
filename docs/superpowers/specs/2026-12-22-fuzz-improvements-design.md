# Improved Grammar-Driven Fuzzer for qcc

## Intent

Improve qcc's existing generation-based fuzz suite so it explores substantially
more of the C99 frontend, produces useful mutations and persistent artifacts,
and scales to parallel campaigns while remaining deterministic, dependency-free,
and compatible with `make fuzz`. The existing parser and compiler implementation
remain untouched.

## Goals

- Replace the current one-template-per-category generator with a compositional,
  scoped, type-aware C99 program generator that emits large randomized programs
  from a shared grammar instead of twelve fixed program shapes.
- Generate rich malformed inputs and mutation-derived inputs, with explicit
  oracles that distinguish guaranteed-invalid syntax from general mutations.
- Support persistent corpora, parallel execution, stable failure artifacts,
  failure-signature deduplication, and bounded automatic source minimization.
- Preserve existing deterministic defaults, CLI compatibility, zero new
  third-party dependencies, and the existing `make fuzz` entry point.
- Leave an internal seed-selection seam so coverage-guided scheduling can be
  added later without replacing the generator, runner, or artifact format.

## Non-goals

- Replacing or generating qcc's parser.
- Adding libFuzzer, AFL++, clang, or another external fuzzing dependency.
- Proving full C99 conformance or exercising every compiler optimization.
- Requiring generated valid programs to use undefined, unspecified, or
  implementation-defined behavior.
- Adding coverage-guided scheduling in this iteration; only its seam is
  designed now.

## Anti-goals

- Flaky or nondeterministic failures caused by generated undefined behavior,
  uninitialized data, unsequenced side effects, random inputs, or scheduling
  races between workers.
- Treating a general mutation as guaranteed-invalid when it might still be valid
  C.
- Deleting failing source or artifacts when workers time out or fail.
- Making `make fuzz` depend on network access, external generators, or optional
  tools.

## Constraints

- Existing `make fuzz` defaults remain usable in CI: deterministic seed
  (`20261222`), bounded 40 iterations, 10-second per-command timeout, and
  `QCC_BUILD_DIR`/`FUZZ_SEED`/`FUZZ_ITERATIONS`/`FUZZ_TIMEOUT` environment
  controls.
- Existing `ProgramGenerator`, `FuzzCase`, `CATEGORIES`, and runner options
  remain available; existing generator/runner tests continue to pass after
  extension.
- Valid programs are strict C99, compile with GCC `-std=c99 -O0`, print only
  deterministic values, exit zero, and avoid signed overflow, invalid shifts,
  division by zero, out-of-bounds access, uninitialized reads, and unsequenced
  modifications.
- `src/parser.c` and existing parser behavior are not modified.

## Approaches Considered

### Approach 1: Compositional typed generator plus campaign runner (chosen)

Extend the Python suite into a scoped grammar engine that builds programs from
typed declarations, expressions, lvalues, statements, and control-flow
constructs, then add layered malformed generation, token/source mutations,
corpus storage, parallel workers, failure artifacts, signatures, and delta
minimization. Keep a `SeedScheduler` seam for future coverage feedback.

Why chosen: directly improves coverage, triage, and mutation quality while
preserving the current architecture, deterministic CLI, and dependency-free
constraint. Each layer can be tested independently and later coverage feedback
only replaces scheduling policy.

### Approach 2: Coverage-guided Python loop first

Instrument qcc with GCC coverage data and use it to select and mutate seeds.
Useful for reaching rare parser branches, but adds toolchain and build
complexity and is less valuable before the generator can produce diverse
programs and the runner can triage failures. It fits cleanly on top of
Approach 1's scheduler seam later.

### Approach 3: Native libFuzzer/AFL++ harness

High mutation throughput but introduces a required external fuzzing toolchain,
mostly finds crashes rather than GCC differential mismatches, and conflicts
with the existing design's no-libFuzzer constraint. Rejected for this
iteration.

## Design

### File Responsibilities

- `tools/fuzz_generator.py`
  - Deterministic seeded generator with a semantic model: type representation,
    symbol/scope stack, function/program builder, expression/statement
    builders, and C renderer.
  - Emits `FuzzCase` objects with source, kind, category, and feature tags.
  - Valid generation is compositional; category names select feature weights and
    guaranteed construct families rather than separate fixed templates.
- `tools/fuzz_mutations.py`
  - Lightweight C lexer and deterministic token/source mutators.
  - Guaranteed-malformed generator/mutator operators and general mutation
    operators with distinct oracle contracts.
- `tools/fuzz_minimize.py`
  - Bounded delta-debugging source minimizer driven by a failure predicate.
  - Line/chunk removal first, then token/character deletion attempts, preserving
    the same failure class/signature and respecting a time budget.
- `tools/run_fuzz.py`
  - Case scheduling, corpus persistence, isolated worker execution, oracles,
    parallel pool, artifact writing, signature grouping, replay, and
    minimization integration.
- `Makefile`
  - Keep `fuzz`; add `fuzz-sanitize` to run a bounded fuzz batch against a
    temporary ASan/UBSan qcc build.
- `tests/test_fuzz_generator.py`, `tests/test_fuzz_runner.py`,
  `tests/test_fuzz_mutations.py`, `tests/test_fuzz_minimize.py`
  - Unit tests for each module and end-to-end runner behavior.
- `docs/testing.md`
  - Document all new options, corpus/artifact workflow, oracles, and sanitizer
    mode.

### Typed Compositional Generation

The generator maintains:

- A **type model** covering C99 scalar types (`bool`/int/unsigned variants,
  `char`/`short`/`int`/`long`/`long long`, `float`/`double`), pointers,
  fixed-size arrays, structs, unions, enums, and function pointers. Derived
  types carry element/member/parameter types and alignment/size awareness.
- A **scope stack** mapping identifiers to types, mutability/lvalue status, and
  parameter/local/global category. Name generation is deterministic and avoids
  collisions and reserved keywords.
- A **program model** rendered to C: includes, macro definitions, typedefs,
  struct/union/enum declarations, globals with constant initializers,
  function prototypes/definitions, and a final `main` that prints deterministic
  results.

Expression generation is type-directed:

- Integer expressions choose a target integer type and combine operands through
  conversions/casts, arithmetic, bitwise, comparisons, ternary, sizeof,
  comma, and function calls. Unsigned arithmetic supplies wrapping values;
  signed operations are bounded or cast so the emitted program has defined
  behavior. Division/modulo uses nonzero divisors; shifts use bounded counts;
  signed overflow, negative shifts, and out-of-range conversions are avoided or
  explicitly defined by unsigned wrapping.
- Floating expressions use finite values with controlled formatting (`%.Nf`)
  and avoid NaN/infinity-dependent comparisons.
- Pointer expressions are restricted to live arrays/objects and valid indices
  or one-past addresses; pointer subtraction stays within one object.
- Lvalue generation produces assignments/compound assignments/`++`/`--` in
  separate statements, never in unsequenced side-effecting expressions.

Statement/declaration generation includes blocks/scopes, initialization,
if/else, for/while/do-while, switch/case/default with break/fallthrough,
continue/break, return, function definitions/prototypes, recursion with bounded
depth, variadic calls with matching `va_list` handling, arrays/designated
initializers, structs/unions with designated members, and preprocessor
macros/conditionals/include guards using only standard headers supported by
qcc.

Determinism is per `(seed, index, category)`. Program size is bounded by
deterministic depth/size budgets (with CLI-adjustable `--size` if exposed in
the runner later); no generated loop or recursive call has unbounded runtime.
Feature tags record which constructs were emitted so tests can assert coverage
and future coverage scheduling can weight seeds.

Existing `CATEGORIES` remain the 12 names; additional feature families are
emitted across them or added as new named categories while keeping the minimum
current set and compatibility tests.

### Malformed Cases, Mutations, and Oracles

Three input kinds:

1. **valid**: compositional seeded C99 program. Oracle: GCC `-std=c99 -O0`
   compile succeeds; qcc compiles with no diagnostics/sanitizer markers; both
   binaries run within timeout and match exit status and stdout.
2. **invalid**: generator-level malformed program or mutation explicitly
   guaranteed to be syntactically invalid. Oracle: qcc `-fsyntax-only` rejects
   with nonzero status, stderr diagnostics containing `error:`, no stdout, no
   leftover files, no signal/sanitizer/timeout. Invalid mutations must remain
   invalid by construction (removed closing delimiter/terminator, inserted
   invalid token in required grammar position, truncated declaration, etc.).
3. **mutated**: general deterministic token/source mutation of a valid or
   corpus source. Oracle is graceful-parser behavior: qcc must terminate within
   timeout, not die by signal, emit no sanitizer markers, and leave no output
   files; it may either accept (`-fsyntax-only` exit 0) or reject cleanly with
   diagnostics and no stdout. This avoids falsely assuming mutations stay
   invalid.

Mutation operators are deterministic from `(seed, index, source hash)` and
cover token deletion/duplication/replacement, literal/operator perturbation,
delimiter/semicolon manipulation, statement/declaration truncation, and
token-boundary insertion. Corpus sources are additional mutation bases.

### Corpus and Scheduler Seam

A `SeedScheduler` abstraction owns selection of mutation bases and ordering of
case indices. The default scheduler is deterministic round-robin over generated
cases and sorted corpus entries; a later coverage scheduler can implement the
same interface.

`--corpus DIR` persists generated valid sources and accepted corpus sources as
canonical files named by content hash plus a small metadata JSON record.
Workers never mutate corpus files directly; the main process atomically writes
new entries after deterministic result collection. Loading sorts entries by
filename so replay is stable for a fixed corpus snapshot. Failure artifacts
record the corpus path/options needed to reproduce.

### Runner, Parallelism, Artifacts, and Triage

Existing CLI options/behavior are retained. New behavior:

- `--jobs N` (default 1): run independent cases through a bounded worker pool;
  each case has its own temp directory and process group. Results are collected
  and reported in deterministic index/kind order. Failed/timed-out process
  groups are killed reliably.
- `--mutations N` (default 1): number of general mutation cases per iteration
  in addition to one valid and one invalid case; `0` preserves the old
  valid+invalid count. Mutation scheduling is deterministic.
- `--category NAME[,NAME...]` (default all): filters the category cycle; invalid
  and mutation cases retain their origin category metadata.
- `--max-failures N` (default 1, `0` unlimited): stop after N failures;
  failures are classified and grouped by signature.
- `--artifacts DIR`: copy failing source, metadata, and reproduction command
  into a stable directory per failure/unique signature. Without it, preserve
  the existing kept temp workdir on failure and clean on success.
- `--no-minimize` / `--minimize-time SECONDS` (default automatic minimization
  on, bounded budget e.g. 5s per failing case): after a failure, run the
  minimizer against the same oracle and write `case.min.c` if a smaller source
  still triggers the same failure class/signature.
- `--minimize-case PATH`: offline mode for an artifact directory or source
  file; loads metadata when present or accepts explicit `--kind`, reproduces
  the failure, minimizes, and writes the minimized source. Never modifies the
  original artifact.
- `--replay INDEX` keeps the existing meaning and replays every input kind and
  mutation for that iteration deterministically; reproduction line includes all
  options needed to recreate the exact run.
- `--cc` remains the GCC-compatible reference compiler; `--qcc` overrides qcc.
  qcc subprocesses receive sanitizer-friendly `ASAN_OPTIONS`/`UBSAN_OPTIONS`
  when needed while diagnostics are always scanned for sanitizer markers.
- A failure signature combines input kind, failing phase (GCC/qcc compile,
  runtime mismatch, diagnostic/oracle violation, timeout, signal), and a
  normalized diagnostic/mismatch summary with paths/line/column noise removed.
  Reports show unique signatures with occurrence counts and representative
  source/reproduction, while artifacts are keyed stably.

`make fuzz-sanitize` builds a temporary ASan/UBSan qcc using the existing
sanitizer flags/settings and runs a bounded fuzz batch with `--qcc` pointing to
it; normal `make fuzz` remains fast and unchanged in defaults.

### Minimization

The minimizer treats the oracle as a black-box predicate returning whether the
source still reproduces the original failure class and normalized signature.
It first removes line ranges/chunks, then attempts token/character deletions
with a bounded number of oracle evaluations and wall-clock budget. Timeout and
crash failures remain preserved within the per-case timeout; minimization
aborts safely if the budget expires or the predicate becomes nondeterministic.
The original artifact is always preserved; minimized source is written alongside
it with metadata describing whether minimization succeeded.

## Testing Strategy

- Generator unit tests: deterministic output per seed/index/category; all valid
  categories contain main and feature tags; generated programs compile with GCC
  for sampled seeds; scoped names/types are valid; syntax/type balance is
  maintained across multiple seeds; no duplicate declarations.
- Mutation/minimizer unit tests: deterministic mutations; guaranteed-invalid
  operators produce GCC/qcc syntax errors; general mutations preserve graceful
  oracle contract with fake compilers; minimizer shrinks a synthetic failing
  program while preserving its predicate, respects budget, and never alters the
  original.
- Runner tests: existing CLI/reproduction tests still pass; fake qcc/cc scripts
  verify parallel execution equivalence, deterministic output ordering,
  timeout/process-group cleanup, artifacts, signature deduplication,
  `--max-failures`, corpus save/replay, mutation oracles, and offline
  minimization.
- Integration: `make fuzz` default and `make fuzz` with multiple seeds/categories,
  `make fuzz-sanitize` bounded run, and full `make check-all` remain passing.

## Review Focus

- Generated valid programs must never contain undefined or unsequenced behavior
  that makes GCC/qcc output differ for reasons unrelated to a compiler bug.
- General mutations must never be judged with the guaranteed-invalid oracle;
  accepted mutations are valid outcomes, while crashes/timeouts/sanitizer
  output/leftover files remain failures.
- Parallel execution and corpus updates must remain deterministic and avoid
  races, leaked processes, and deleted failure artifacts.
- Minimization must preserve the original failure class/signature and remain
  bounded even for hangs/timeouts.
- Backward compatibility: existing `ProgramGenerator`/`FuzzCase`/runner CLI and
  `make fuzz` defaults must keep working for existing callers/tests.

### Resolved Builder-Check Decisions

These decisions are part of the design and settle the questions raised during
the builder check.

- **Corpus lifecycle.** Corpus entries are immutably named by content hash and
  are used only as additional mutation bases; they are never re-executed as
  valid cases. On startup the runner snapshots the sorted list of regular `.c`
  files and their hashes. With `--mutations 0`, no corpus-derived cases are
  generated (the run still writes newly passing generated valid cases when
  `--corpus` is set). Only generated valid cases that pass the full valid
  oracle are persisted; failing and mutated cases are never persisted. Corpus
  writes happen atomically after deterministic result collection and never
  modify or delete pre-existing files. Failure artifacts for corpus-derived
  mutations copy the mutation base source and record its hash plus mutation
  metadata, so artifact reproduction is self-contained even if the corpus
  later changes. `--replay` records the startup corpus snapshot (names and
  hashes) in its reproduction metadata and reports a clear mismatch instead of
  silently reproducing a different corpus state.
- **Kind-aware minimization.** The minimizer is driven by the runner's
  kind-aware predicate, not merely a failure signature. A valid case must
  still be accepted by the reference compiler and reproduce the same failure
  signature. An invalid case must still be rejected by the reference compiler
  (preserving its malformedness) and reproduce the same signature. A mutated
  case must preserve its original qcc accept/reject branch and, for failures,
  the same failure class/signature.
- **Failure signatures.** A signature contains the input kind, failure class
  (`gcc-reject`, `qcc-reject`, `qcc-timeout`, `qcc-signal`, `sanitizer`,
  `leftover-files`, `exit-mismatch`, `stdout-mismatch`), and a normalized
  summary: for compiler rejection, the first primary `error:` message after
  stripping locations, paths, and numeric line/column noise; for sanitizer
  failures, the sanitizer name and normalized first summary line; for
  leftover files, the first relative filename; for process failures, the
  normalized signal name or phase; for mismatches, the differing channel
  (`exit` or `stdout`) and the first differing line index without embedding
  variable values. Minimization requires this same normalized signature.
- **Parallel stop, commit, and artifacts.** Results are processed in
  deterministic case-index order. Once the Nth failure in that order is
  reached (with `--max-failures N`), the runner cancels process groups for
  later in-flight cases, drains them, and discards their results; successes
  and artifacts committed for the deterministic prefix ending at that failure
  are kept, and later failures are not reported/archived. One artifact is
  written per unique signature using the first representative in case order,
  with occurrence counts aggregated in the report. Existing artifact files are
  never overwritten or deleted: if a target name already exists, new files use
  a stable unique suffix.

## Open Builder Decisions

Minor implementation choices left to the builder: exact feature weights and
program-size defaults, exact metadata JSON field names, internal tokenizer data
structures, and the precise timeout/budget constants below the CLI defaults.
