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
| `make fuzz` | Runs `tools/run_fuzz.py ./qcc grammar/C.g4`: uses Grammarinator to generate random C programs from the ANTLR grammar in `grammar/C.g4` and runs qcc on each generated program, reporting crashes, hangs, and sanitizer diagnostics. Defaults are bounded; set `FUZZ_SEED`, `FUZZ_ITERATIONS`, `FUZZ_TIMEOUT`, and `FUZZ_MAX_DEPTH` to control a run. |

`make tests` expects QBE and a C compiler on `PATH` (or a configured backend,
as described in `README.md`).

## Fuzz runner

The fuzzer takes the program under test and an ANTLR grammar as its inputs.
It uses [Grammarinator](https://github.com/renatahodovan/grammarinator) to
process the grammar and generate random programs. Each generated program is
compiled with a reference standard C compiler (`gcc -std=c99 -pedantic-errors
-O0 -c` by default) and with the target binary (`<binary> -c`); the run fails when they
disagree: the target rejects a program the reference compiler accepts, or the
target accepts a program the reference compiler rejects. Crashes, timeouts,
and sanitizer diagnostics are also failures. Install the runtime dependency
with:

```sh
pip install grammarinator
```

`make fuzz` defaults to `./qcc` and `grammar/C.g4` with a random seed, 40
iterations, maximum grammar depth 20, and a 10-second per-case timeout.
`FUZZ_SEED`, `FUZZ_ITERATIONS`, `FUZZ_TIMEOUT`, and `FUZZ_MAX_DEPTH` override
these defaults. The runner can also be invoked directly:

```sh
python3 tools/run_fuzz.py ./qcc grammar/C.g4 --seed 7 --iterations 10 --max-depth 20
```

Options are `--seed`, `--cc` (reference compiler, default `gcc` or `$CC`),
`--iterations`, `--timeout`, `--max-depth`, `--keep` (retain the temporary
generated grammar and cases), and `--verbose` (print each generated case).
Each case is generated deterministically from the supplied seed and case
index, so a reported failure includes a reproduce command.

Randomly generated programs may be valid or invalid C. A case passes when the
target compiler and the reference compiler agree: both accept it and produce
an object file, or both reject it with diagnostics. A failure is reported when
the target rejects a program accepted by the reference compiler, accepts a
program rejected by the reference compiler, hangs past `--timeout`, dies from
a signal, emits AddressSanitizer or UndefinedBehaviorSanitizer diagnostics, or
when Grammarinator fails to generate a case. A failing case prints its kind,
source, compiler output, reproduce command, and work directory.

The bundled `grammar/C.g4` describes C99 declarations, functions, statements,
expressions, type names, and literals. Replace the grammar file to fuzz a
different language or a different subset of C.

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
* `grammar/C.g4` — self-contained ANTLR4 C99 grammar used by `make fuzz`.
* `tools/run_fuzz.py` — Grammarinator-backed fuzzer invoked by `make fuzz`;
  takes a binary and a `.g4` grammar, generates deterministic random cases,
  runs the binary, and reports crashes, timeouts, and sanitizer diagnostics.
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
