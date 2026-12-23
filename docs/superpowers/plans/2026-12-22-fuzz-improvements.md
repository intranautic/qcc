# Fuzz Improvements Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the template-based parser fuzzer with a compositional typed C99 generator, layered malformed/general mutation engine, corpus-aware deterministic campaign runner, bounded failure minimization, and sanitizer campaign target.

**Architecture:** `tools/fuzz_generator.py` becomes a deterministic scoped program generator; `tools/fuzz_mutations.py` owns a lightweight C lexer and two separate mutation contracts; `tools/fuzz_minimize.py` provides a bounded black-box delta minimizer; `tools/run_fuzz.py` owns scheduling, oracles, signatures, artifacts, corpora, replay, and parallel execution. A `SeedScheduler` interface isolates mutation-base selection for future coverage guidance.

**Tech Stack:** Python 3 stdlib only (`unittest`, `subprocess`, `concurrent.futures`, `hashlib`, `json`, `tempfile`, `pathlib`, `random`), existing C qcc and GCC-compatible reference compiler.

**Spec:** `docs/superpowers/specs/2026-12-22-fuzz-improvements-design.md`

## Global Constraints

- Do not modify `src/parser.c` or replace the existing parser.
- Preserve `ProgramGenerator`, `FuzzCase`, `CATEGORIES`, existing `make fuzz` target, and existing runner CLI options/defaults (`--seed 20261222`, `--iterations 40`, `--timeout 10.0`, `--qcc`, `--cc`, `--replay`, `--keep`, `--verbose`; env `FUZZ_SEED`, `FUZZ_ITERATIONS`, `FUZZ_TIMEOUT`).
- Keep existing tests `tests/test_fuzz_generator.py` and `tests/test_fuzz_runner.py` passing unchanged.
- Generated valid programs must be strict C99, compile with GCC `-std=c99 -O0`, exit 0, and print deterministic output. Avoid signed overflow, invalid shifts, division by zero, out-of-bounds access, uninitialized reads, and unsequenced modifications.
- General mutations are never judged with the guaranteed-invalid oracle. Invalid cases must be rejected by both GCC and qcc; mutated cases may be accepted or cleanly rejected, but must not timeout, signal, trigger sanitizer output, or leave files.
- Never overwrite or delete pre-existing corpus files or failure artifacts; all writes are atomic and deterministic.
- No third-party Python dependencies.

## Review Focus

- Generated valid programs must not introduce undefined or unsequenced behavior that creates false differential failures.
- General mutations must never be judged with the guaranteed-invalid oracle; accepted mutations are successful outcomes.
- Parallel execution and corpus updates must be deterministic, race-free, leak no processes, and keep failure artifacts.
- Minimization must preserve the exact failure class/signature and respect evaluation/time budgets.
- Existing generator API, runner CLI, and `make fuzz` defaults must remain compatible.

---

### Task 1: Compositional Generator Core

**Files:**
- Modify: `tools/fuzz_generator.py`
- Test: `tests/test_fuzz_generator.py`

**Interfaces:**
- Consumes: existing `FuzzCase`, `CATEGORIES`, `ProgramGenerator`, `_rng`.
- Produces:
  - `FuzzCase(source: str, category: str, kind: str, tags: tuple[str, ...] = (), operator: str = "")`
  - `ProgramGenerator.valid_case(index: int, category: str | None = None) -> FuzzCase`
  - Internal generator model: `TypeSpec`, `Symbol`, `Scope`, scoped name allocator, deterministic expression/statement emitters, `ProgramGenerator` resetting all state per `valid_case` call.
  - Every valid program has includes as needed, top-level declarations, `int main(void)`, deterministic `printf` lines, exit 0, and non-empty `tags`.

- [ ] **Step 1: Write failing tests** in `tests/test_fuzz_generator.py`:
  - Add `test_scoped_names_are_unique_and_compile`: for seed `20261222`, categories `arithmetic`, `conversions`, `control_flow`, `functions`, assert each source compiles with `gcc -std=c99 -O0 -fsyntax-only` in a temporary file, contains `int main(void)`, and has at least one tag.
  - Add `test_shadowed_scopes_and_deterministic_reset`: generate same `(seed,index,category)` twice after generating other cases; sources and tags match; `scopes`/control-flow generated programs contain a nested block with a new scope tag when scopes feature is enabled.
  - Add helper `gcc_syntax_ok(source: str) -> bool` in the test file using `subprocess.run`.

- [ ] **Step 2: Run test to verify failure**:
  Run: `python3 tests/test_fuzz_generator.py`
  Expected: new tests fail because tags/scoped compositional generator do not exist.

- [ ] **Step 3: Implement generator core** in `tools/fuzz_generator.py`:
  - Keep `CATEGORIES` existing 12 names and add new names: `"types"`, `"floats"`, `"enums"`, `"unions"`, `"initializers"`, `"variadics"`, `"function_pointers"`, `"scopes"`, `"recursion"`.
  - Define scalar specs (`_Bool`, `signed/unsigned char`, `short`, `int`, `long`, `long long`, `float`, `double`), deterministic keyword-safe name allocator, scope stack with shadowing, deterministic `_rng` seeded by `(seed, index, category, salt)` using the existing stable numeric mix.
  - Implement type-directed expression emitters for integer/unsigned/float literals, variables, casts, unary, binary arithmetic/bitwise/comparison/logical, ternary, comma, and calls. Unsigned arithmetic wraps; signed arithmetic uses small bounded values/constants; division/modulo use nonzero divisors; shifts use `unsigned` types or masked shift counts; float literals avoid NaN/Inf and non-finite operations.
  - Implement statements: declarations/initialization, assignments and compound assignments as separate statements, `++`/`--` on lvalues, blocks/scopes, `if`/`else`, bounded `for`/`while`/`do`, `break`/`continue`, `return`, and `printf` of typed values with format matching type (`%lld`, `%llu`, `%.6f`).
  - Generate `int main(void)` that runs statements and prints deterministic values; valid programs always compile and exit 0.
  - Preserve `FuzzCase(..., source, category, kind)` field names; `valid_case` sets `kind="valid"`, `tags` from features used.

- [ ] **Step 4: Run tests**:
  Run: `python3 tests/test_fuzz_generator.py`
  Expected: all existing and new generator tests pass.

- [ ] **Step 5: Commit**:
  `git add tools/fuzz_generator.py tests/test_fuzz_generator.py && git commit -m "add compositional fuzz generator core"`

---

### Task 2: Generator Advanced C99 Features

**Files:**
- Modify: `tools/fuzz_generator.py`
- Test: `tests/test_fuzz_generator.py`

**Interfaces:**
- Consumes: Task 1 generator model and `FuzzCase`; existing test helpers.
- Produces: type/feature support for fixed arrays, structs, unions, enums, pointers, function pointers, variadic functions, designated initializers, preprocessor macros/conditionals/include guards, recursion, `switch`, function prototypes, globals, and `sizeof`.

- [ ] **Step 1: Write failing tests** in `tests/test_fuzz_generator.py`:
  - Add `test_all_categories_compile_with_gcc`: for two seeds (`20261222`, `1`) and every category in `CATEGORIES`, generate valid cases at indexes `0..2`, assert `gcc_syntax_ok(source)` and `source` contains `int main(void)`.
  - Add `test_feature_tags_cover_advanced_families`: over categories and seeds, collected union of tags includes `"arrays"`, `"structs"`, `"unions"`, `"enums"`, `"pointers"`, `"function_pointers"`, `"variadic"`, `"designated_init"`, `"macros"`, `"recursion"`, `"switch"`, `"scopes"`, `"floats"`, `"globals"`.
  - Add `test_generated_programs_run_deterministically`: generate 12 valid cases across categories, compile/run each twice with GCC `-std=c99 -O0`, assert exit 0 and identical stdout.

- [ ] **Step 2: Run test to verify failure**:
  Run: `python3 tests/test_fuzz_generator.py`
  Expected: advanced category/feature tests fail.

- [ ] **Step 3: Implement advanced features** in `tools/fuzz_generator.py`:
  - Add record/enum/array/pointer/function-pointer type specs and declaration synthesis; emit typedef/struct/union/enum definitions with safe names.
  - Add expression emitters: array indexing with constant in-bounds indices, pointer dereference/address-of of live locals/globals, struct/union member access, enum constants, function calls/prototypes including bounded recursion (depth parameter max 3), function-pointer calls, `sizeof`, casts between scalar types, ternary, `va_list` helpers using `<stdarg.h>`.
  - Add designated initializers for arrays/structs/unions in globals and locals; preprocessor feature emits `#define`, `#ifdef/#ifndef`, and standard includes; `switch` emits `case`/`default`/`break`/fallthrough-safe blocks; loops keep bounded iteration counts and valid `continue` placement.
  - Ensure no unsequenced writes: mutate at most one lvalue per full expression/statement; keep pointer indices valid or one-past only without dereference; initialize all locals before reads.
  - Derive feature tags from emitted constructs and category so tags cover required families.

- [ ] **Step 4: Run tests**:
  Run: `python3 tests/test_fuzz_generator.py`
  Expected: all generator tests pass, including GCC compile/run checks.

- [ ] **Step 5: Commit**:
  `git add tools/fuzz_generator.py tests/test_fuzz_generator.py && git commit -m "add advanced C99 feature generation"`

---

### Task 3: Mutation Engine

**Files:**
- Create: `tools/fuzz_mutations.py`
- Test: `tests/test_fuzz_mutations.py`

**Interfaces:**
- Produces:
  - `Token(text: str, start: int, end: int, kind: str)`
  - `Mutation(source: str, operator: str, description: str)`
  - `tokenize_c(source: str) -> list[Token]` preserving exact source when token texts are joined.
  - `content_hash(data: str | bytes) -> str` SHA-256 hex.
  - `GUARANTEED_MALFORMED_OPERATORS: tuple[str, ...]` with `remove-final-brace`, `stray-at`, `unterminated-char`, `unterminated-string`, `missing-main-paren`, `insert-top-level-garbage`, `append-unclosed-brace`, `append-extra-brace`.
  - `GENERAL_MUTATION_OPERATORS: tuple[str, ...]` with `delete-token`, `duplicate-token`, `replace-token`, `perturb-literal`, `perturb-operator`, `manipulate-delimiter`, `truncate-source`, `insert-token`.
  - `apply_malformed_operator(source: str, operator: str) -> Mutation`
  - `apply_general_operator(source: str, operator: str, rng: random.Random) -> Mutation`
  - `guaranteed_malformed(source: str, seed: int, index: int) -> Mutation`
  - `general_mutation(source: str, seed: int, index: int, ordinal: int = 0) -> Mutation`
  - `general_mutations(source: str, seed: int, index: int, count: int) -> list[Mutation]`

- [ ] **Step 1: Write failing tests** in `tests/test_fuzz_mutations.py`:
  - `test_tokenizer_roundtrip_and_categories`: tokenize sample containing identifiers, numbers, strings/escapes, char literals, comments, and multi-char operators; joining texts equals source; token kinds include expected categories.
  - `test_malformed_operators_are_rejected`: for each guaranteed operator apply to a fixed valid C program; assert source differs; compile with `gcc -std=c99 -fsyntax-only` returns nonzero; assert deterministic `guaranteed_malformed` across calls and multiple seeds produce varied operators.
  - `test_general_mutation_operators_change_source`: for each general operator call `apply_general_operator` with `random.Random(7)`; assert source differs and returned operator matches.
  - `test_general_mutation_determinism_and_coverage`: same `(source, seed, index, ordinal)` gives identical mutation; `general_mutations(..., count=3)` chains deterministically; loop over many seeds sees all general operator names.

- [ ] **Step 2: Run test to verify failure**:
  Run: `python3 tests/test_fuzz_mutations.py`
  Expected: import/file failure because module does not exist.

- [ ] **Step 3: Implement `tools/fuzz_mutations.py`**:
  - Lexer recognizes whitespace, comments (`//`, `/* */`), string/char literals with escapes, numeric literals, identifiers, multi-char punctuators (`>>= <<= ... -> ++ -- && || <= >= == != += -= *= /= %= &= |= ^= << >>`), and single-char punctuators; preserve original spans.
  - Guaranteed operators produce clearly syntactically invalid C (unbalanced braces/quotes, stray `@`, malformed main header, top-level garbage); each operator deterministic and idempotent on a valid source.
  - General operators use deterministic RNG seeded from stable mix of `(seed, index, content_hash(source), ordinal, operator)`; choose valid target tokens where relevant; keep strings/chars lexically coherent when perturbing literals; all operators return new text and never mutate inputs.
  - `general_mutations` applies one mutation per ordinal, chaining each result; use stable RNG independent of Python hash randomization.

- [ ] **Step 4: Run tests**:
  Run: `python3 tests/test_fuzz_mutations.py`
  Expected: all mutation tests pass.

- [ ] **Step 5: Commit**:
  `git add tools/fuzz_mutations.py tests/test_fuzz_mutations.py && git commit -m "add deterministic mutation engine"`

---

### Task 4: Generator Invalid Integration

**Files:**
- Modify: `tools/fuzz_generator.py`
- Test: `tests/test_fuzz_generator.py`

**Interfaces:**
- Consumes: Task 3 `guaranteed_malformed`; Task 1 `FuzzCase`.
- Produces: `ProgramGenerator.invalid_case(index: int, source: str | None = None) -> FuzzCase` using guaranteed malformed operators; sets `kind="invalid"`, `operator` to chosen operator, nonempty `tags`.

- [ ] **Step 1: Write failing tests** in `tests/test_fuzz_generator.py`:
  - Extend invalid test: same generator/seed/index/source gives identical invalid source/operator; different indexes produce different malformed forms across first 20 indexes; each invalid source has `kind=="invalid"`, `operator` in `GUARANTEED_MALFORMED_OPERATORS`, and is nonempty/different from valid.
  - Add `test_invalid_cases_rejected_by_gcc_and_qcc` for 8 indexes if qcc binary exists: run `gcc -std=c99 -fsyntax-only` and `qcc -fsyntax-only` on temp files; both return nonzero and stderr contains `error:`.

- [ ] **Step 2: Run test to verify failure**:
  Run: `python3 tests/test_fuzz_generator.py`
  Expected: operator metadata/coverage assertions fail.

- [ ] **Step 3: Implement invalid integration**:
  - If `source is None`, call `valid_case(index)` to get a base source and category.
  - Call `guaranteed_malformed(base_source, self.seed, index)`; return `FuzzCase(source=mutation.source, category=base.category, kind="invalid", tags=("malformed",), operator=mutation.operator)`.
  - Remove old mode-based malformed implementations while preserving `invalid_case` signature.

- [ ] **Step 4: Run tests**:
  Run: `python3 tests/test_fuzz_generator.py tests/test_fuzz_mutations.py`
  Expected: all pass.

- [ ] **Step 5: Commit**:
  `git add tools/fuzz_generator.py tests/test_fuzz_generator.py && git commit -m "integrate malformed generator with mutation engine"`

---

### Task 5: Bounded Minimizer

**Files:**
- Create: `tools/fuzz_minimize.py`
- Test: `tests/test_fuzz_minimize.py`

**Interfaces:**
- Produces:
  - `MinimizeResult(source: str, evaluations: int, elapsed: float, improved: bool, budget_exhausted: bool)`
  - `minimize_source(source: str, predicate: Callable[[str], bool], *, time_budget: float = 5.0, max_evaluations: int = 200) -> MinimizeResult`

- [ ] **Step 1: Write failing tests** in `tests/test_fuzz_minimize.py`:
  - `test_line_chunk_removal`: source with preamble/comment lines and `BUG_HERE` predicate `"BUG_HERE" in s`; result source shorter, predicate true, `improved=True`, original unchanged.
  - `test_token_and_character_deletion`: predicate requires two tokens/substrings, verify result reduces to minimal-ish subset while preserving predicate.
  - `test_determinism_and_original_unchanged`: same call twice returns identical source/evaluations; input string equal before/after.
  - `test_budget_respected`: predicate always true with `max_evaluations=3` gives `evaluations <= 3` and `budget_exhausted` true; always-false predicate returns original `improved=False`; `time_budget=0` returns original without shrinking.

- [ ] **Step 2: Run test to verify failure**:
  Run: `python3 tests/test_fuzz_minimize.py`
  Expected: import failure.

- [ ] **Step 3: Implement `tools/fuzz_minimize.py`**:
  - Wrap predicate in evaluator counting calls and checking `max_evaluations` and monotonic time budget; catch nothing silently; stop accepting candidates when budget exhausted.
  - Check original once first (unless zero budget/max evals, then return unchanged); if false return unchanged `improved=False`.
  - Stage 1: line/chunk removal using deterministic greedy delta-debug over lines (chunks from max(1, len//2) down to 1), accept only candidates whose predicate returns true.
  - Stage 2: token deletion using `fuzz_mutations.tokenize_c` with greedy chunk removal over non-whitespace tokens, preserving replacement by empty string.
  - Stage 3: character deletion over remaining non-whitespace chunks down to single characters while budget remains.
  - Build candidate strictly from original and accepted units; never mutate input; record elapsed/evaluations/budget_exhausted.

- [ ] **Step 4: Run tests**:
  Run: `python3 tests/test_fuzz_minimize.py`
  Expected: all pass.

- [ ] **Step 5: Commit**:
  `git add tools/fuzz_minimize.py tests/test_fuzz_minimize.py && git commit -m "add bounded delta-debugging minimizer"`

---

### Task 6: Runner Core, Oracles, and Failure Signatures

**Files:**
- Modify: `tools/run_fuzz.py`
- Test: `tests/test_fuzz_runner.py`

**Interfaces:**
- Consumes: `ProgramGenerator`, `FuzzCase`, mutation engine; existing `_run`, `SANITIZER_MARK`, defaults.
- Produces:
  - `FuzzInput(source: str, category: str, kind: str, iteration: int, case_index: int, mutation_index: int = -1, origin: str = "generated", base_hash: str = "", operator: str = "", description: str = "", tags: tuple[str, ...] = (), metadata: dict[str, object] = field(default_factory=dict))`
  - `FailureInfo(kind: str, failure_class: str, detail: str, signature: str, message: str)`
  - `CaseOutcome(input: FuzzInput, passed: bool, failure: FailureInfo | None, workdir: str | None = None, artifact: str | None = None)`
  - `RunResult(returncode: int | None, stdout: str, stderr: str, timed_out: bool, signaled: bool, phase: str)`
  - `normalize_error_detail(stderr: str) -> str`, `make_failure(kind, failure_class, detail, message) -> FailureInfo`, `signature_for(kind, failure_class, detail) -> str`
  - `run_valid_case(input, workdir, qcc, cc, timeout, env=None) -> CaseOutcome`
  - `run_invalid_case(input, workdir, qcc, timeout, env=None) -> CaseOutcome`
  - `run_mutated_case(input, workdir, qcc, timeout, env=None) -> CaseOutcome`
  - Failure classes: the eight from the spec (`gcc-reject`, `qcc-reject`, `qcc-timeout`, `qcc-signal`, `sanitizer`, `leftover-files`, `exit-mismatch`, `stdout-mismatch`) plus `qcc-accepted` and `diagnostic-missing` for invalid/mutated contract failures.
  - Preserve `_run`, `_env_number`, CLI options, default constants, and failure output substrings used by existing tests.

- [ ] **Step 1: Write failing tests** in `tests/test_fuzz_runner.py` using temporary fake `cc`/`qcc` shell scripts:
  - `test_valid_oracle_detects_mismatch_and_signature`: fake compilers emit/run outputs differing on stdout; failure class `stdout-mismatch`, detail contains `line-0`, signature `valid:stdout-mismatch:stdout:line-0`.
  - `test_invalid_oracle_acceptance_is_failure`: fake qcc exits 0 for syntax-only; outcome fails with class `qcc-accepted`; fake qcc nonzero without `error:` fails with `diagnostic-missing`.
  - `test_mutated_oracle_accepts_clean_accept_or_reject`: fake qcc exits 0 passes; exits 1 with `error:` passes; exits 1 with no diagnostic fails; signal/timeout/leftover/sanitizer fail.
  - `test_error_normalization_strips_location`: normalize errors from different paths/line numbers to same detail and signature; first `error:` line used.

- [ ] **Step 2: Run test to verify failure**:
  Run: `python3 tests/test_fuzz_runner.py`
  Expected: new tests fail because runner APIs/classes absent.

- [ ] **Step 3: Implement core types, signatures, `_run` result/environment handling** in `tools/run_fuzz.py`:
  - Keep existing `_run` behavior (start_new_session, timeout killpg) but return `RunResult` or add internal result; support optional `env` and cancellation hook parameter `cancel=None`.
  - Implement normalization: first `error:` line; strip leading file path/line/column/error prefix; collapse whitespace; sanitizer name plus first summary line; process phase/signal; leftover filename; mismatch channel/detail without values. Signature exactly `f"{kind}:{failure_class}:{detail}"`.
  - Implement oracles with isolated per-case subdirectories under `workdir`, writing `case.c`; valid: GCC compile (`-std=c99 -O0`), qcc compile, run both, compare exit/stdout, sanitize markers; invalid: qcc `-fsyntax-only`, require timeout-free/non-signal, nonzero, `error:` stderr, empty stdout, no leftover files, no sanitizer output; mutated: qcc `-fsyntax-only`, timeout-free, no signal/sanitizer/leftovers, exit 0 accepted or nonzero with `error:` accepted.
  - Add `--env` sanitizer options support in compile/run env; always scan markers in stderr/stdout.

- [ ] **Step 4: Run tests**:
  Run: `python3 tests/test_fuzz_runner.py`
  Expected: new tests and existing CLI tests pass.

- [ ] **Step 5: Commit**:
  `git add tools/run_fuzz.py tests/test_fuzz_runner.py && git commit -m "add fuzz oracles and failure signatures"`

---

### Task 7: Campaign Runner, Corpus, Minimization, Replay

**Files:**
- Modify: `tools/run_fuzz.py`
- Test: `tests/test_fuzz_runner.py`

**Interfaces:**
- Consumes: Task 5 `minimize_source`, `MinimizeResult`; Task 3 `content_hash`, `general_mutations`; Task 6 oracle/signature types.
- Produces:
  - `MutationBase(source, origin, category, base_hash, tags)`
  - `SeedScheduler.mutation_bases(iteration, generated: FuzzCase, corpus: CorpusSnapshot, count: int) -> list[MutationBase]` deterministic pool `[generated] + corpus entries`, select `pool[(iteration + mutation_index) % len(pool)]`; default scheduler class/interface for future replacement.
  - `CorpusEntry`, `CorpusSnapshot`, `load_corpus(directory)`, `commit_corpus(directory, passing_valid_cases)`, `CorpusMismatchError`, `verify_corpus_snapshot(expected, current)`.
  - `build_cases(generator, seed, iterations, categories, mutations, scheduler, corpus, replay_index=None) -> list[FuzzInput]` deterministic order per iteration: valid, invalid, mutated `0..mutations-1`.
  - `make_minimize_predicate(input, qcc, cc, timeout, env, original_failure)` kind-aware black-box predicate.
  - `write_artifact(artifact_root, input, failure, snapshot, options, minimized=None)`, `write_campaign_manifest`, `run_minimize_case(...)`.
  - CLI additions: `--jobs` default 1, `--mutations` default 1, `--category` comma list, `--max-failures` default 1 (`0` unlimited), `--artifacts DIR`, `--no-minimize`, `--minimize-time` default 5.0, `--minimize-case PATH`, `--kind` choices; preserve all existing flags/repro lines and success/failure output requirements (`seed=`, `case=`, `category=`, `--replay {iteration}`).

- [ ] **Step 1: Write failing tests** in `tests/test_fuzz_runner.py`:
  - `test_corpus_save_atomic_and_no_overwrite`: run CLI with `--qcc real qcc` (or fake passing compilers) + `--corpus DIR` + `--mutations 0`; verify hash-named `.c` files + metadata JSON created only for passing valid generated cases; rerun does not alter existing files; filename = `content_hash(source)+".c"`.
  - `test_corpus_is_mutation_base_not_valid_case`: pre-populate corpus file; fake qcc records invocation sources; run `--iterations 2 --mutations 1`; verify corpus entry used as mutation base (iteration 1) and never passed to full valid oracle as a `valid` case; `--mutations 0` generates no corpus cases.
  - `test_artifacts_metadata_and_signature_grouping`: fake qcc fails with same normalized error for multiple iterations; `--max-failures 0 --artifacts DIR`; one artifact per signature, report occurrence count >1, metadata contains corpus snapshot/input metadata/repro; existing artifact collision gets stable suffix and original untouched.
  - `test_auto_minimize_and_offline_minimize_case`: failing source reduced; `case.min.c`/minimized metadata written; `--minimize-case artifact_dir` writes minimized output without modifying original `case.c`; `--minimize-case source.c --kind invalid` works; kind-aware predicate rejects minimized candidate if required GCC/malformed contract no longer holds.
  - `test_replay_snapshot_mismatch`: create artifacts with campaign manifest snapshot; rerun `--replay INDEX` with modified corpus and `--artifacts DIR`; expects nonzero clear corpus snapshot mismatch error instead of silent replay.
  - `test_cli_new_options_and_category_filter`: `--category arithmetic --mutations 0 --iterations 2` output only arithmetic categories and still contains expected old success lines.

- [ ] **Step 2: Run test to verify failure**:
  Run: `python3 tests/test_fuzz_runner.py`
  Expected: new tests fail due missing options/corpus/artifacts/replay/minimization.

- [ ] **Step 3: Implement scheduling, corpus, artifacts, minimization, replay** in `tools/run_fuzz.py`:
  - Implement corpus snapshot loading sorted `.c` files with SHA-256; metadata sidecar `.json` with hash/category/tags; commit only passing generated valid cases, check existing names, write temp in target dir then `os.replace`, never overwrite/delete.
  - Implement `build_cases` and `SeedScheduler`; mutate corpus/generated base through `general_mutation`; include base source/hash/origin/operator in artifact metadata for self-contained reproduction; category filter selects valid category cycle and preserves origin category for mutations.
  - Implement kind-aware minimization predicate for valid (reference compiler accepts candidate + same failure signature), invalid (reference compiler rejects candidate + same failure signature), mutated (oracle failure signature and qcc branch preserved); offline `--minimize-case` loads artifact metadata or direct source with `--kind`, checks snapshot if corpus present, reproduces failure, runs `minimize_source`; writes minimized files alongside, never overwrites originals; return nonzero if original failure not reproducible.
  - Implement artifact writer and campaign manifest (`campaign.json` with seed/options/corpus snapshot); signature grouping in deterministic case order; artifact names stable and collision-safe; report unique signatures with counts, representative case source/path, reproduce command containing `--replay {iteration}` and relevant options; auto-minimize unique signature first reps unless `--no-minimize`.
  - Implement `--replay INDEX` behavior: build cases only for that iteration across valid/invalid/mutations; validate snapshot against manifest when `--artifacts DIR` existing campaign manifest is present; print recorded snapshot metadata; clear `CorpusMismatchError` error message and exit status 2 on mismatch. Print corpus snapshot in reproduction metadata on failures.
  - Preserve existing failure/victory formatting substrings and cleanup semantics (success removes temp dir unless `--keep`; failures keep workdir if no artifacts).

- [ ] **Step 4: Run tests**:
  Run: `python3 tests/test_fuzz_runner.py`
  Expected: all old and new runner tests pass.

- [ ] **Step 5: Commit**:
  `git add tools/run_fuzz.py tests/test_fuzz_runner.py && git commit -m "add corpus artifacts minimization and replay to fuzz runner"`

---

### Task 8: Parallel Execution and Deterministic Early Stop

**Files:**
- Modify: `tools/run_fuzz.py`
- Test: `tests/test_fuzz_runner.py`

**Interfaces:**
- Consumes: Task 7 case list, oracle functions, artifact/corpus writers; `_run` with cancellation support.
- Produces: batch/threaded worker execution honoring `--jobs`; deterministic outcome processing; `Cancellation`/process-group tracking killing in-flight later cases after Nth failure; parallel equivalence with jobs=1; no leaked child processes.

- [ ] **Step 1: Write failing tests** in `tests/test_fuzz_runner.py`:
  - `test_parallel_equivalence_and_deterministic_reporting`: fake compilers with known pass/fail behavior across 6 iterations; run same CLI with `--jobs 1` and `--jobs 4`, compare normalized unique signature report ordering and exit code; verify case order deterministic.
  - `test_early_stop_cancels_later_inflight_processes`: fake qcc sleeps for higher-index case while first case fails; run `--jobs 4 --max-failures 1` with timeout budget; assert exit nonzero quickly (not waiting full sleep), only first failure reported, no lingering child marker file/process group; `--max-failures 0` reports all failures.
  - `test_parallel_artifacts_one_per_signature`: duplicate signature failures in parallel batch produce one artifact with occurrence count and deterministic representative case.

- [ ] **Step 2: Run test to verify failure**:
  Run: `python3 tests/test_fuzz_runner.py`
  Expected: new tests fail because `--jobs` ignored/sequential.

- [ ] **Step 3: Implement parallel worker execution** in `tools/run_fuzz.py`:
  - Add `WorkerCancellation` with `threading.Event`, lock, active process registry; `_run` accepts cancel token, registers Popen before waiting, checks cancel before launching and kills process group on cancel; cancellation drains/kills process groups.
  - Execute cases in deterministic batches of at most `jobs` using `ThreadPoolExecutor` or equivalent bounded workers; each case gets own isolated directory under campaign temp root; collect outcomes in case order.
  - Process batch outcomes in ascending `case_index`: update failures/signatures/records; when `max_failures > 0` and failure count reaches threshold, trigger cancellation for remaining in-flight batch, wait/drain futures, discard later results; stop launching later batches; keep committed deterministic prefix successes/artifacts/corpus writes.
  - Aggregate signature counts; first representative in case order gets artifact/minimization; report deterministic order; ensure `jobs=1` runs identical cases/outcomes/reports as before.
  - Commit corpus only from deterministic prefix valid successes after result collection; validate no race due atomic temp+replace and unique generated names.

- [ ] **Step 4: Run tests**:
  Run: `python3 tests/test_fuzz_runner.py`
  Expected: all runner tests pass including parallel/timeout/cancellation tests.

- [ ] **Step 5: Commit**:
  `git add tools/run_fuzz.py tests/test_fuzz_runner.py && git commit -m "add deterministic parallel fuzz execution"`

---

### Task 9: Sanitizer Target, Docs, and Integration Verification

**Files:**
- Modify: `Makefile`
- Create: `tools/run_fuzz_sanitize.py`
- Modify: `docs/testing.md`
- Test: `tests/test_fuzz_runner.py` (add CLI/sanitizer option smoke tests if needed)

**Interfaces:**
- Consumes: `make fuzz` target, `tools/run_fuzz.py`, existing sanitizer flags in `tools/run_sanitize.py`; `QCC_BUILD_DIR`, `FUZZ_*` env.
- Produces: `make fuzz-sanitize` target building temporary ASan/UBSan qcc in temp dir with `-D_DEFAULT_SOURCE -I include -std=c99 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer` and running bounded `run_fuzz.py --qcc <tmp>/qcc --cc gcc` with sanitizer env `ASAN_OPTIONS=detect_leaks=0:abort_on_error=1`, `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`; docs updated for all runner flags, oracles, corpus, artifacts, minimization, replay, sanitizer mode.

- [ ] **Step 1: Write failing test**:
  - Add runner test `test_sanitizer_target_script_help_or_smoke` (or test that `tools/run_fuzz_sanitize.py --help` works / dry bounded run with `FUZZ_ITERATIONS` small if fast) and docs grep check not necessary; primary integration verify commands below.
  - Run: `python3 tests/test_fuzz_runner.py`
  - Expected: new smoke test fails before script exists.

- [ ] **Step 2: Implement `tools/run_fuzz_sanitize.py`**:
  - Use stdlib only; locate repo; create temporary directory; compile all `src/*.c` (excluding `main.o` semantics: include all sources including main to link qcc) with sanitizer flags; link temporary qcc; set sanitizer env; invoke `tools/run_fuzz.py` with `--qcc temp/qcc --cc gcc`, bounded iterations default 8 (`FUZZ_ITERATIONS` override), forward `FUZZ_SEED`, `FUZZ_TIMEOUT`, `FUZZ_CATEGORY` or args; cleanup temp directory; propagate return code.
  - Update `Makefile`: add `fuzz-sanitize` to `.PHONY`; target `fuzz-sanitize:` runs `python3 tools/run_fuzz_sanitize.py` (no dependency on normal qcc build needed or depends on toolchain only).
  - Update `docs/testing.md`: document `make fuzz`, all new CLI flags (`--jobs`, `--mutations`, `--category`, `--max-failures`, `--artifacts`, `--no-minimize`, `--minimize-time`, `--minimize-case`, `--kind`), three input kinds and oracles, corpus layout/lifecycle/replay snapshots, artifact metadata/minimization, failure signatures, `make fuzz-sanitize`, and new test files.

- [ ] **Step 3: Run unit tests**:
  Run: `python3 tests/test_fuzz_generator.py && python3 tests/test_fuzz_mutations.py && python3 tests/test_fuzz_minimize.py && python3 tests/test_fuzz_runner.py`
  Expected: all pass.

- [ ] **Step 4: Run integration checks**:
  - `make fuzz` (default 40 iterations / 80 base cases) passes.
  - `FUZZ_SEED=1 FUZZ_ITERATIONS=6 make fuzz` and `FUZZ_SEED=2 FUZZ_ITERATIONS=6 FUZZ_CATEGORY=arithmetic,conversions make fuzz` pass.
  - `make fuzz-sanitize` bounded run passes.
  - `make check-all` passes.

- [ ] **Step 5: Commit**:
  `git add Makefile tools/run_fuzz_sanitize.py docs/testing.md tests/test_fuzz_runner.py && git commit -m "add fuzz sanitizer target and documentation"`

---

## Self-Review Notes

- **Spec coverage:** compositional typed scoped generator (Tasks 1–2), malformed/general mutations (Tasks 3–4), bounded minimizer (Task 5), oracles/signatures (Task 6), corpus/artifacts/replay/CLI options/offline minimization (Task 7), parallel deterministic early stop (Task 8), sanitizer target/docs/regression integration (Task 9).
- **Backward compatibility:** existing `FuzzCase`/`ProgramGenerator`/`CATEGORIES` and runner CLI/default tests remain; new `FuzzCase` fields have defaults.
- **Type consistency:** `FuzzInput` is shared by oracles, artifacts, scheduler-derived cases, and minimization; `FailureInfo.signature` is the grouping/minimization key; `CorpusSnapshot` shape is shared by load/commit/replay/manifest.
- **Review Focus tests:** GCC strict-compile deterministic generator tests (Tasks 1–2), mutation oracle separation tests (Tasks 3, 6), parallel deterministic/cancellation/artifact tests (Tasks 7–8), bounded minimization tests (Tasks 5, 7), compatibility tests (Tasks 1, 6, 9).
