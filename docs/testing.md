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
| `make sanitize-check` | Compiles the compiler and probes with AddressSanitizer + UndefinedBehaviorSanitizer and runs the unit suite (every `tests/test_*.c` probe), the frontend, negative, multi-TU and e2e suites under them (`tools/run_sanitize.py`). |
| `make check-all` | Runs `check`, `selfhost`, and `sanitize-check`. |
| `make fuzz` | Runs `tools/run_fuzz.py ./qcc`: uses Csmith to generate random C programs and classifies each qcc compile as a valid binary, a clean compiler error, or a crash. Defaults are bounded; set `FUZZ_SEED`, `FUZZ_ITERATIONS`, `FUZZ_TIMEOUT`, and `FUZZ_JOBS` to control a run. |

`make tests` expects a C compiler and Python 3 on `PATH`; linking `qcc`
executables on Windows requires `clang` or `clang-cl` (or `QCC_LD`/`QCC_CC`
pointing at a usable driver). POSIX cross-linking uses `cc` or
`x86_64-w64-mingw32-gcc` for Windows targets.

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
## Known sanitizer findings

`tools/run_sanitize.py` sets `detect_leaks=0`, so LeakSanitizer exit leaks are
not gated by the sanitized suite. Running the compiler with leak detection on
previously reported parser-owned `Type` allocations at `type_ptrto`
(`src/type.c:213`), `type_array` (`src/type.c:243`) and `type_func`
(`src/type.c:265`). These were real leaks, not program-lifetime singletons:
`parse_parameter_list` rewrites an array parameter as a pointer to its element
type, discarding the array type built by `parse_declarator`; parse errors skip
semantics so derived types allocated before the error are never adopted; and
the `sizeof` abstract-declarator path leaked its derived chain on errors such
as a missing `)`. Before the fix, 1/10/100 array-parameter declarations leaked
72/720/7200 bytes, `#include <stdio.h>` leaked 216 bytes, a `sizeof` parse
error leaked 144 bytes, and the `missing_semicolon.c` / `unclosed_block.c`
negative fixtures each leaked 72 bytes.

Disposition: fixed in Ownership Wave 4 Task 1. `src/parser.c` records the
`Type` objects it allocates (pointer, array, function, aggregate and `_Atomic`
copies) in a side registry keyed by `Parser *`, and `parser_destroy` frees
those not adopted into `Unit.owned_types` after the node registry is torn
down. Types adopted by semantics have `Type.owned` set and are released once
by `unit_destroy`; parser-created scalar `_Atomic` copies are not adopted, so
they stay parser-owned and are freed by `parser_destroy`; borrowed
typedef/builtin types are never recorded. Tracked types are deliberately not
released on a repeated `parser_run`: the shared symtab can still reference
types from an earlier failed run until `parser_destroy`. With an ASan/LSan
build, the array-parameter (1/10/100), `stdio.h`, `sizeof`-error and all
`tests/negative` fixtures now report zero leaks from these paths. No known
parser derived-type leaks remain; `detect_leaks=0` stays in the sanitized
runner so other non-parser leaks, if any, are not gated there. The registry is
process-global and unsynchronized (the compiler is single-threaded), and a
registry-allocation failure under OOM leaves that type untracked (best
effort).

## Layout

* `tests/test_*.c` — standalone C unit probes linked against the compiler
  objects except `main.o`; each returns zero on success. They cover the
  token/source/lexer/parser/symbol/logger/AST modules, the IR allocation
  pool (`test_ir_pool`), literal decoding and
  constant evaluation (`test_literal`), configuration parsing, diagnostics
  (located helpers, caret rendering and pty color gating in `test_error`),
  semantics conversion annotations (`test_semantics`), LLIR mutation helpers,
  CFG/dominance, SSA verification and construction, optimizer/register
  placement, and native x86-64 ABI/encoding/object/lowering/inline-asm
  assembly (`test_x86_abi`, `test_x86_encode`, `test_x86_object`,
  `test_x86_lower`, `test_x86_asm`).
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
* `tests/test_x86_abi.c`, `test_x86_encode.c`, `test_x86_object.c`,
  `test_x86_lower.c`, `test_x86_asm.c` — native x86-64 ABI classification/frame
  layout, instruction encoding, ELF64/COFF64 object serialization (including
  ELF `.tdata`/`.tbss` TLS sections and `R_X86_64_TPOFF32` relocations),
  lowering of scalar integer/FP, loads/stores, allocas, phis, calls, data and
  relocations, and inline-asm helper assembly. `test_x86_asm` is portable
  (no POSIX-only headers) and is listed in both the POSIX `UNIT_PROBES`
  list and the Windows `WIN_UNIT_NAMES` list in `Makefile.windows`; native
  Windows execution has not been verified on this host.
* `tests/test_optimize.c` — optimizer registry, scalar/CFG passes, mem2reg,
  SSA construction/verification (including refusal on unreachable CFGs),
  mutation helpers, register-allocation classes/coalescing and copy erasure.

## Platform coverage

All suites are developed and verified on POSIX (Linux) hosts. Native Windows
verification is unavailable on the development hosts, so nothing here claims
Windows parity.

* POSIX-only in practice: `tools/run_sanitize.py` (needs `cc` with GCC-style
  `-fsanitize=address,undefined` flags and POSIX paths),
  `tools/run_tests.py`, `tools/run_negative.py` and `tools/run_multi.py`.
* `tools/run_e2e.py` carries `IS_WINDOWS` branches so it can run on Windows
  hosts, but it is verified on POSIX only. The
  `test_derived_output_alias_via_link` cases exercise POSIX
  symlink/hardlink semantics and skip on Windows.
* Unit probes: POSIX `make unit` builds and runs every `tests/test_*.c`
  probe. The Windows unit list in `Makefile.windows` (`WIN_UNIT_NAMES`) is a
  subset: `test_error` (pty/termios capture), `test_ast` (`dup2`/`tmpfile`
  stdout capture), `test_parser`, `test_source` and `test_semantics`
  (`mkstemp` scratch files under `/tmp`) are POSIX-only, and
  `test_optimize` and `test_logger` are excluded there because they use
  POSIX `open_memstream`, which the `clang-cl` toolchain lacks. Whether the
  Windows list passes natively is not verified on this host.

## Adding tests

* Add a runnable regression to `tests/e2e/name.c` with `main` returning zero.
  Avoid assertions that depend on host addresses or uninitialized data; print
  deterministic values so the GCC comparison is exact.
* Add an invalid program to `tests/negative/name.c` with no includes beyond
  standard headers. Verify GCC rejects it; the qcc diagnostic is compared by
  shape (located line, single error, clean streams), not by exact prose.
* Add unit assertions to the matching `tests/test_*.c` probe. Probes are built
  by the `build/%: tests/%.c` pattern rule and linked with all `src/*.c`
  objects except `main.o`; add new probe names to `UNIT_PROBES` in `Makefile`
  and to `UNIT_TESTS` in `tools/run_sanitize.py` so both inventories stay
  identical (add the name to `WIN_UNIT_NAMES` in `Makefile.windows` only
  when the probe is portable).
* Keep output deterministic. A successful probe and `make tests` run must
  leave stdout clean except for expected dump/probe output hidden by the
  Makefile loop.
