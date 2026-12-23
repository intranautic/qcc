# Testing qcc

The test suite is split into fast checks and optional exhaustive targets. All
commands run from the repository root.

## Targets

| Command | Scope |
| --- | --- |
| `make tests` | Builds `qcc` and every unit probe, runs all probes, the Python frontend/diagnostic suite (`tools/run_tests.py`), the compile-and-reject suite (`tools/run_negative.py`), IR dump/SSA checks (`tools/run_ir.py`), and multi-translation-unit link checks (`tools/run_multi.py`). |
| `make e2e` | Compiles and runs every fixture in `tests/e2e/` with qcc and GCC, checks they match, and exercises driver/toolchain behavior (`tools/run_e2e.py`). |
| `make ir-check` / `make multi-check` | Runs only the IR dump/SSA checks or the multi-translation-unit link checks. |
| `make check` | Runs both `make tests` and `make e2e`. |
| `make selfhost` | Runs `tools/run_selfhost.py`: stage1 compiles every `src/*.c`, links stage2, stage2 compiles every source again, links stage3, and stage3 compiles and runs a smoke program. |
| `make sanitize-check` | Compiles the compiler and probes with AddressSanitizer + UndefinedBehaviorSanitizer and runs the unit, frontend, negative and e2e suites under them (`tools/run_sanitize.py`). |
| `make check-all` | Runs `check`, `selfhost`, and `sanitize-check`. |
| `make fuzz` | Runs `tools/run_fuzz.py`: a deterministic compositional C99 generator, mutation engine, corpus and parallel campaign runner differential-test generated valid programs against GCC, verify guaranteed-malformed inputs are rejected cleanly, and exercise general mutations gracefully. Defaults are bounded; set `FUZZ_SEED`, `FUZZ_ITERATIONS`, `FUZZ_TIMEOUT`, and `FUZZ_CATEGORY` to control a run. |
| `make fuzz-sanitize` | Compiles a temporary qcc with AddressSanitizer + UndefinedBehaviorSanitizer and runs a bounded `tools/run_fuzz.py` campaign under it (`tools/run_fuzz_sanitize.py`; 8 iterations by default, `FUZZ_ITERATIONS`/`FUZZ_SEED`/`FUZZ_TIMEOUT`/`FUZZ_CATEGORY` override). |

`make tests` expects QBE and a C compiler on `PATH` (or a configured backend,
as described in `README.md`).

## Fuzz runner

`make fuzz` defaults to seed `20261222`, 40 iterations (one valid and one
guaranteed-malformed case per iteration, plus one general mutation by default),
and a 10-second per-command timeout. `FUZZ_SEED`, `FUZZ_ITERATIONS`,
`FUZZ_TIMEOUT`, `FUZZ_CATEGORY`, and `QCC_BUILD_DIR` override these defaults.
Run `python3 tools/run_fuzz.py --help` for the complete option list:

* `--seed`, `--iterations`, `--timeout`, `--qcc`, `--cc` control the campaign;
* `--category NAME[,NAME...]` selects categories while preserving each base's
  origin category on derived mutations;
* `--jobs N` executes deterministic batches in parallel; results, reporting,
  early stopping, artifacts, and corpus commits stay in case order, and
  reaching `--max-failures` (default 1, `0` unlimited) cancels and drains
  in-flight process groups;
* `--mutations N` adds N general mutations per iteration (default 1; `0`
  leaves only valid + malformed generated cases and no corpus-derived cases);
* `--corpus DIR` loads immutable hash-named `.c` bases with JSON sidecars and
  commits only newly passing generated valid cases atomically after a run;
  corpus bases are used as mutation bases, never re-run as valid cases;
* `--artifacts DIR` writes one stable, collision-safe artifact directory per
  unique failure signature with `case.c`, `metadata.json` (input, failure,
  corpus snapshot, options, base source/hash/operator, reproduce command), and
  `campaign.json`; pre-existing artifacts and manifest snapshots are never
  overwritten or deleted;
* `--replay N` reproduces one iteration and verifies the startup corpus
  snapshot against `campaign.json` when artifacts are present, failing with a
  clear mismatch error if the corpus changed;
* `--no-minimize` disables automatic bounded delta-debugging of unique
  failures; `--minimize-time SECONDS` bounds each minimization (default 5),
  writing `case.min.c` and minimized metadata when the same kind-aware
  signature is preserved;
* `--minimize-case PATH` minimizes an artifact directory or direct source file
  (with `--kind valid|invalid|mutated`), verifies the failure is reproducible,
  checks corpus snapshots, and writes `*.min.c` alongside without overwriting
  originals;
* `--keep` retains the temporary work directory and `--verbose` prints each
  processed case; `--env KEY=VALUE` forwards environment variables to
  compilers.

The generator covers compositional types, expressions, statements, scopes,
records, unions, enums, pointers, function pointers, variadics, designated
initializers, preprocessor features, recursion, floating point, and switch
constructs across 21 categories (`arithmetic`, `bitwise`, `literals`,
`conversions`, `control_flow`, `arrays`, `records`, `pointers`, `functions`,
`globals`, `preprocessing`, `switch`, `types`, `floats`, `enums`, `unions`,
`initializers`, `variadics`, `function_pointers`, `scopes`, `recursion`).

There are three input kinds with distinct oracles:

* **valid** generated programs must compile with strict C99 GCC (`-std=c99
  -O0`) and qcc without diagnostics or sanitizer output, and both binaries
  must exit zero with identical stdout;
* **invalid** guaranteed-malformed programs must be rejected by qcc
  `-fsyntax-only` with a nonzero exit, an `error:` diagnostic, empty stdout,
  no leftover files, no signal/timeout, and no sanitizer output;
* **mutated** general token/source mutations only require graceful handling:
  qcc must finish within the timeout without a signal, sanitizer output, or
  leftover files, and may either accept cleanly or reject with a diagnostic
  and empty stdout.

Failures are grouped by normalized `kind:failure-class:detail` signatures
(`gcc-reject`, `qcc-reject`, `qcc-timeout`, `qcc-signal`, `sanitizer`,
`leftover-files`, `exit-mismatch`, `stdout-mismatch`, `qcc-accepted`,
`diagnostic-missing`) that strip source paths, line/column noise, and variable
mismatch values. Reports list unique signatures with occurrence counts, the
first representative in case order, reproduce commands, and artifact paths;
minimization predicates preserve the input kind's contract (reference compiler
acceptance/rejection for valid/invalid inputs and the same failure signature).

## Layout

* `tests/test_*.c` — standalone C unit probes linked against the compiler
  objects except `main.o`; each returns zero on success. They cover the
  token/source/lexer/parser/symbol/logger/AST modules, literal decoding and
  constant evaluation (`test_literal`), configuration parsing, diagnostics
  (located helpers, caret rendering and pty color gating in `test_error`),
  semantics conversion annotations (`test_semantics`), the QBE IL builder,
  LLIR mutation helpers, CFG/dominance, SSA verification and construction,
  optimizer/register-allocation placement and IR/QBE emission.
* `tests/pp_dump.c` — preprocessing/classification probe used by focused
  frontend tests. It dumps one `line:column class spelling` line per token.
* `tests/e2e/*.c` — end-to-end compile-and-run fixtures. `run_e2e.py`
  discovers fixtures automatically and compares runtime exit status and stdout
  against `gcc -std=c99 -O0`. `tests/e2e/reject_global_init.c` is the one
  negative fixture in this directory and is skipped by the run loop.
  `conversion_semantics.c` specifically covers usual arithmetic conversions in
  compound assignments and increment/decrement on narrow integer lvalues.
* `tools/fuzz_generator.py` — deterministic compositional typed/scoped C99
  source generator (`ProgramGenerator`, `FuzzCase`, `CATEGORIES`) for valid,
  malformed, and mutated programs.
* `tools/fuzz_mutations.py` — lossless C tokenizer and deterministic malformed
  and general mutation operators (`GUARANTEED_MALFORMED_OPERATORS`,
  `GENERAL_MUTATION_OPERATORS`, `content_hash`).
* `tools/fuzz_minimize.py` — bounded delta-debugging source minimizer.
* `tools/run_fuzz.py` — fuzz campaign runner invoked by `make fuzz`; handles
  scoped corpora, deterministic parallel batches, early cancellation,
  failure signatures, artifacts, replay, automatic/offline minimization, and
  the valid/invalid/mutated oracles.
* `tools/run_fuzz_sanitize.py` — temporary ASan/UBSan qcc builder and bounded
  fuzz smoke runner used by `make fuzz-sanitize`.
* `tests/test_fuzz_generator.py`, `tests/test_fuzz_mutations.py`,
  `tests/test_fuzz_minimize.py`, `tests/test_fuzz_runner.py` — Python
  self-tests for the fuzz generator, mutation engine, minimizer, and runner.
* `tests/negative/*.c` — invalid C programs that must be rejected by both GCC
  and qcc. `tools/run_negative.py` checks exit status, empty stdout, exactly one
  located diagnostic on stderr, absence of sanitizer output, and that no output
  object is left behind.
* `tools/run_tests.py` — Python unittest harness for preprocessing, macro
  expansion, parsing, checking, diagnostics, include resolution, and CLI
  behavior. It can be filtered, for example
  `python3 tools/run_tests.py Frontend.test_macro`.
* `tools/run_e2e.py` — Python unittest harness for fixtures and driver
  phases/options/toolchain failure paths.
* `tests/multi/*` — multi-source programs compiled one object at a time by
  qcc and linked with cc, then compared against GCC.
* `tools/run_ir.py` — compiles every e2e fixture with `--dump-ir`, checks
  per-function single-assignment/defined-temp invariants, and verifies that
  x86-64 codegen fixtures lower to the expected LLIR operations.
* `tests/test_ir_emit.c` — compiles C through the unit pipeline, finalizes
  register placement, and checks the emitted QBE IL: static linkage, exported
  data, subword loads/stores, signed and unsigned arithmetic/shifts,
  `vastart`/`vaarg`, the `...` marker on direct and indirect variadic calls,
  thread-local data/access, and direct `_Atomic` operations lowered to
  libatomic calls.
* `tests/test_codegen.c` — QBE builder tests including `qbe_trunc()` on immediates
  and temporaries (the QBE 1.2 `movl` truncation workaround), assembled with
  fatal assembler warnings.
* `tests/test_optimize.c` — optimizer registry, scalar/CFG passes, mem2reg,
  SSA construction/verification (including refusal on unreachable CFGs),
  mutation helpers, register-allocation classes/coalescing, finalized
  placement/copy erasure and emitter integration.
* Atomics and threads — `tests/e2e/x86_atomic_ops.c` covers C11 atomic
  operations across 1/2/4/8-byte widths, fences, flags, compare-exchange, and
  direct `_Atomic` compound/inc/dec operations; `x86_pthread_tls.c` and
  `pthread_cond.c` exercise glibc pthread creation/join, mutexes, condition
  variables, shared atomic contention, and `_Thread_local`/`__thread` storage;
  `tests/multi/tls_linkage` checks cross-translation-unit TLS symbols.
  `-latomic` is added to qcc link commands automatically, and `-pthread` is
  accepted and forwarded to the host link command.

## Adding tests

* Add a runnable regression to `tests/e2e/name.c` with `main` returning zero.
  Avoid assertions that depend on host addresses or uninitialized data; print
  deterministic values so the GCC comparison is exact.
* Add an invalid program to `tests/negative/name.c` with no includes beyond
  standard headers. Verify GCC rejects it; the qcc diagnostic is compared by
  shape (located line, single error, clean streams), not by exact prose.
* Add unit assertions to the matching `tests/test_*.c` probe. Probes are built
  by the `build/%: tests/%.c` pattern rule and linked with all `src/*.c`
  objects except `main.o`; add new probe names to `UNIT_PROBES` in `Makefile`.
* Keep output deterministic. A successful probe and `make tests` run must
  leave stdout clean except for expected dump/probe output hidden by the
  Makefile loop.
