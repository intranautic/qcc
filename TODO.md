# qcc TODO

Findings from a Csmith fuzz run against the current compiler.

## Fuzz run summary

- Date: 2026-12-24
- Compiler: `./qcc` built from `main` (after `c6f5be4`)
- Generator: Csmith 2.3.0 (`/usr/bin/csmith`, headers in `/usr/include/csmith`)
- Command: repeated `FUZZ_ITERATIONS=4096 FUZZ_JOBS=16 FUZZ_KEEP=1 make fuzz`
- Run 1: `cases=4096 valid=4096 errors=0 crashes=0 timeouts=0 invalid=0 failures=0`
- Run 2: seed `1475522396`; `cases=4096 valid=4095 errors=1 crashes=0 timeouts=0 invalid=0 failures=0`
- Kept work directory: `/tmp/qcc-fuzz-1i2zuo3f`
- Failing case: `cases/case_3925` (Csmith seed `1475526321`)

## Bugs to fix

### 1. QBE emitter rejects trunc temp name

- Diagnostic:
  ```text
  case_3925:
  qbe emit: invalid temp name in trunc
  qcc: error: cannot emit QBE IL
  ```
- Source: `/tmp/qcc-fuzz-1i2zuo3f/cases/case_3925/source.c`
- Reproduce:
  ```sh
  ./qcc -I /usr/include/csmith \
    /tmp/qcc-fuzz-1i2zuo3f/cases/case_3925/source.c -o /tmp/case3925
  ```
- Root cause: `aux_name()` in `src/ir_emit.c` returned pointers into a growable
  `aux_names` array that is reallocated when auxiliary temp names are added.
  During pointer/long comparison emission, the outer comparison temp name was
  taken before evaluating operands; a global operand emitted an extra `g`
  auxiliary temp and reallocated the array, leaving the outer `aux` pointer
  dangling. A subsequent QBE temp-map rehash reused/overwrote the freed block,
  producing an empty/invalid temp name in `qbe_trunc`/`qbe_cmp`.
- Fix: store auxiliary names as individually allocated strings referenced by a
  growable pointer array, so returned `const char *` names remain valid across
  any later `aux_name()` calls; free all strings during emitter cleanup.
- Regression test: `tests/e2e/qbe_aux_name_realloc.c` recreates the auxiliary
  name capacity boundary and QBE temp-map rehash with a global pointer
  comparison; it failed before the fix with `qbe emit: invalid temp name '%'`
  and now compiles and runs.
- Verification: original `case_3925` compiles and runs (`checksum =
  48B13290`); `make check-all` passes; `FUZZ_SEED=1475522396
  FUZZ_ITERATIONS=4096 FUZZ_JOBS=16 make fuzz` reports `cases=4096
  valid=4096 errors=0 crashes=0 timeouts=0 invalid=0 failures=0`.
- **Status: COMPLETED**
