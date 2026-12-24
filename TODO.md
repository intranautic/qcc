# qcc TODO

Findings from a Csmith fuzz run against the current compiler.

## Fuzz run summary

- Date: 2026-12-24
- Compiler: `./qcc` built from `main` (after `f78b24e`)
- Generator: Csmith 2.3.0 (`/usr/bin/csmith`, headers in `/usr/include/csmith`)
- Command: `FUZZ_ITERATIONS=1024 FUZZ_JOBS=16 FUZZ_KEEP=1 make fuzz`
- Result: exit 0; `cases=1024 valid=1023 errors=1 crashes=0 timeouts=0 invalid=0 failures=0`
- Kept work directory: `/tmp/qcc-fuzz-muqb8gy6`
- Failing case: `cases/case_0658` (Csmith seed `731754053`)

## Bugs to fix

### 1. Local aggregate initializer fails with `cannot lower typed store`

- Diagnostic:
  ```text
  /tmp/qcc-fuzz-muqb8gy6/cases/case_0658/source.c:338:9: error: cannot lower typed store
          struct S1 l_2077 = {-0,6134,0L,661,382,0x8D4CL};
          ^
  ```
- Source: `/tmp/qcc-fuzz-muqb8gy6/cases/case_0658/source.c`
- Reproduce:
  ```sh
  ./qcc -I /usr/include/csmith \
    /tmp/qcc-fuzz-muqb8gy6/cases/case_0658/source.c -o /tmp/case658
  ```
- `struct S1` contains bit-fields including an unnamed zero-width bit-field
  (`signed : 0;`) between named bit-fields and ordinary members; the local
  initializer uses positional values across the whole struct.
- Root cause: `semantics.c` `check_initializer()` still advanced its
  positional field cursor over unnamed bit-fields, including the unnamed
  zero-width `signed : 0;` in `struct S1`. Values were therefore annotated for
  the wrong member types: the `long long` member received an initializer
  annotated as the preceding unsigned bit-field type, so lowering saw a
  mismatched IR value type and `lower_store_typed()` failed. The same
  unnamed-bit-field mismatch existed in `initializer_scalar_type()`.
- Fix: `src/semantics.c` now skips unnamed bit-fields in the initializer field
  cursor and in scalar brace-elision type lookup, matching the packed
  bit-field layout and unnamed-bit-field handling already used by lowering and
  the parser. This covers both positional local/global initializers and
  brace-elided struct initializers.
- Regression test: `tests/e2e/semantics_unnamed_bitfield_init.c` uses a struct
  with an unnamed zero-width bit-field between named bit-fields and
  `long long` / `unsigned short` members, initialized both globally and
  locally. It failed before the fix with `cannot lower typed store` and now
  compiles and runs like GCC.
- Verification: `case_0658` compiles and runs (`checksum = DCD73C6A`);
  `make check-all` passes; `FUZZ_SEED=731753395 FUZZ_ITERATIONS=1024
  FUZZ_JOBS=16 make fuzz` reports `cases=1024 valid=1024 errors=0 crashes=0
  timeouts=0 invalid=0 failures=0`.
- **Status: COMPLETED**
