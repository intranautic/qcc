# qcc TODO

Findings from a Csmith fuzz run against the current compiler.

## Fuzz run summary

- Date: 2026-12-24
- Compiler: `./qcc` built from `main` (after `c1ab7ad`)
- Generator: Csmith 2.3.0 (`/usr/bin/csmith`, headers in `/usr/include/csmith`)
- Command: `FUZZ_ITERATIONS=1024 FUZZ_JOBS=16 FUZZ_KEEP=1 make fuzz`
- Result: exit 0; `cases=1024 valid=1023 errors=1 crashes=0 timeouts=0 invalid=0 failures=0`
- Kept work directory: `/tmp/qcc-fuzz-rc29hjcu`
- Failing case: `cases/case_0778`

## Bugs to fix

### 1. Generated QBE IL triggers QBE regalloc dying assertion

- Diagnostic:
  ```text
  qcc-qbe: rega.c: dying: cannot have more moves than registers
  qcc: error: tool '/home/folly/qcc/qcc-qbe' terminated by signal 6
  ```
- Source: `/tmp/qcc-fuzz-rc29hjcu/cases/case_0778/source.c`
- Reproduce:
  ```sh
  ./qcc -I /usr/include/csmith \
    /tmp/qcc-fuzz-rc29hjcu/cases/case_0778/source.c -o /tmp/case778
  ```
- Root cause: QBE 1.2's register allocator builds a parallel-move list for
  every live-in temporary at each block edge and stores it in a fixed
  `pm[NBit]` array (`NBit == 64`). qcc's DCE only erased instructions whose
  immediate use count was zero, so cycles of dead loop-carried phi nodes were
  never removed: each dead phi kept another dead phi alive. In `func_6` this
  left 65 dead phi cycles plus 2 live phis at a loop header, causing QBE's
  `rega.c` `pmadd` to exceed 64 moves and abort in `dying`.
- Fix: `opt_pass_dce()` in `src/optimize.c` now performs mark-and-sweep DCE
  starting from side-effecting roots and terminators, propagating liveness
  through phi arguments, and erasing unreachable pure instructions including
  complete dead phi cycles. Live phi chains remain intact.
- Regression tests:
  - `tests/e2e/dead_phi_cycles.c`: a loop with 67 dead loop-carried scalar
    variables that previously produced the QBE `rega.c` `dying` assertion;
    now compiles and runs.
  - `tests/test_optimize.c`: `test_dce_dead_phi_cycles` verifies mutually
    referential dead phis are removed while a live phi chain is preserved.
- Verification: `case_0778` compiles and runs (`checksum = 564C3FC9`);
  `make check-all` passes; `FUZZ_SEED=645070322 FUZZ_ITERATIONS=1024
  FUZZ_JOBS=16 make fuzz` reports `cases=1024 valid=1024 errors=0 crashes=0
  timeouts=0 invalid=0 failures=0`.
- **Status: COMPLETED**
