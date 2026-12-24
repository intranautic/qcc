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
| `make fuzz` | Runs `tools/run_fuzz.py ./qcc`: uses Csmith to generate random C programs and classifies each qcc compile as a valid binary, a clean compiler error, or a crash. Defaults are bounded; set `FUZZ_SEED`, `FUZZ_ITERATIONS`, `FUZZ_TIMEOUT`, and `FUZZ_JOBS` to control a run. |

`make tests` expects QBE and a C compiler on `PATH` (or a configured backend,
as described in `README.md`).

## Fuzz runner
The fuzzer invokes [Csmith](https://github.com/csmith-project/csmith) to
generate random C programs and runs the target compiler on each one. Csmith and
its runtime headers are user-provided dependencies: install the `csmith`
binary and `libcsmith-dev` (for example `sudo apt install csmith
libcsmith-dev`), or point the runner at an existing installation with
`--csmith PATH` / `CSMITH` and `--include-dir DIR` / `CSMITH_INCLUDE`.
`make fuzz` defaults to `./qcc` with a random seed, 40 iterations, and a
10-second per-case timeout. Cases run in parallel with a worker count of
half the available CPU cores by default. `FUZZ_SEED`, `FUZZ_ITERATIONS`,
`FUZZ_TIMEOUT`, and `FUZZ_JOBS` override these defaults. The runner can also be invoked directly:
```sh
python3 tools/run_fuzz.py ./qcc --seed 7 --iterations 10
```
Options are `--csmith PATH`, `--include-dir DIR`, `--seed`, `--iterations`,
`--timeout`, `--jobs N` (parallel cases, default half the CPU cores, or
`FUZZ_JOBS`), `--keep` (retain the generated cases and compiler output; also
enabled by `FUZZ_KEEP=1`), `--out FILE` (write the final report, default
`report.log`; also configurable with `FUZZ_OUT`), and `--verbose` (print
additional per-case details).
By default, Csmith's stdout is piped directly to the compiler's stdin via
`/dev/stdin`, and no generated source files are stored; only temporary output
binaries are created and removed per case. Use `--keep`/`FUZZ_KEEP=1` when
generated source files and per-case logs are needed for debugging. Successful
case outcomes are printed to stdout as they finish, and the same outcome lines,
failure reports, and final summary are written to the report file. Reports are
deterministic and ordered by case index even when cases run in parallel. Each
case is generated deterministically from the supplied seed and case index, so
a failure report includes a reproduce command.
For every generated program the runner distinguishes three outcomes:
* **valid** (`valid=N`): qcc exits zero and leaves a nonempty ELF executable.
* **error** (`errors=N`): qcc exits nonzero cleanly, reporting a compiler
  error. This is a normal result for random Csmith programs and does not fail
  the run.
* **crash** (`crashes=N`): qcc is terminated by a signal (SIGSEGV, SIGABRT,
  SIGBUS, and so on), or emits a sanitizer diagnostic. Crashes are reported
  with the signal name, source, compiler output, reproduce command, and
  retained work directory, and make the run exit nonzero.
Timeouts and cases where qcc exits zero without producing a valid ELF binary
are also reported as failures. A progress bar on stderr shows case count,
percentage, and totals for valid compiles, errors, crashes, timeouts, and
invalid outputs; per-case outcome lines are streamed to stdout as cases
finish. A clean run prints a summary and exits zero; configuration errors exit
with status 2.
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
* `tools/run_fuzz.py` — Csmith-backed fuzzer invoked by `make fuzz`; runs qcc
  on generated programs, classifies valid binaries, clean errors, crashes,
  timeouts, and invalid outputs, and displays a progress bar.
* `tests/test_fuzz_runner.py` — Python self-tests for the fuzz runner.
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
