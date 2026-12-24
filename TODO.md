# qcc TODO

Findings from a Csmith fuzz run against the current compiler.

## Fuzz run summary

- Date: 2026-12-24
- Compiler: `./qcc` built from `main` (after `031369f`)
- Generator: Csmith 2.3.0 (`/usr/bin/csmith`, headers in `/usr/include/csmith`)
- Command: `FUZZ_SEED=1027043976 FUZZ_ITERATIONS=256 FUZZ_JOBS=16 FUZZ_KEEP=1 make fuzz`
- Result: exit 0; `cases=256 valid=254 errors=2 crashes=0 timeouts=0 invalid=0 failures=0`
- Kept work directory: `/tmp/qcc-fuzz-2gpiw9eh`
- Failing cases: `cases/case_0001` and `cases/case_0238`

Both failures have identical stderr:

```text
qcc-qbe: mem.c:361: coalesce: Assertion `u->type == UIns' failed.
qcc: error: tool '/home/folly/qcc/qcc-qbe' terminated by signal 6
```

## Bugs to fix

### 1. Generated QBE IL triggers QBE coalesce assertion in qcc-qbe

- Diagnostic:
  ```text
  qcc-qbe: mem.c:361: coalesce: Assertion `u->type == UIns' failed.
  qcc: error: tool '/home/folly/qcc/qcc-qbe' terminated by signal 6
  ```
- Cases:
  - Seed `1027043976 + 1` (`case_0001`): `/tmp/qcc-fuzz-2gpiw9eh/cases/case_0001/source.c`
  - Seed `1027043976 + 238` (`case_0238`): `/tmp/qcc-fuzz-2gpiw9eh/cases/case_0238/source.c`
- Reproduce:
  ```sh
  ./qcc -I /usr/include/csmith \
    /tmp/qcc-fuzz-2gpiw9eh/cases/case_0001/source.c -o /tmp/case1
  ./qcc -I /usr/include/csmith \
    /tmp/qcc-fuzz-2gpiw9eh/cases/case_0238/source.c -o /tmp/case238
  ```
- The compiler does not crash itself; it reports a clean error after the private
  `qcc-qbe` backend aborts. The generated QBE IL is triggering an assertion in
  QBE 1.2's coalescing pass (`mem.c:361`, `u->type == UIns`).
- Root cause: QBE 1.2's `fillalias()` processes phi arguments before backedge
  definitions in RPO, so an address derived from a local `alloc` via a
  `copy`/constant-offset `add` and carried into a loop phi can miss the escape
  marking (`esc()`). `coalesce()` then treats the dead stack slot as a live
  slot with an empty live range, walks its uses, reaches the phi use through
  the derived temp, and fails `assert(u->type == UIns)` because it only
  handles `UIns`/`UJmp` uses.
- Fix: `src/ir_emit.c` now identifies `alloc` results whose address is used as
  a value (anything other than the direct address operand of a load/store) and
  emits an identity `sub %alloc, 0` marker right after the allocation. QBE's
  alias pass marks the slot escaped for that instruction, while QBE's copy
  pass removes the identity `sub` afterwards. Allocations used only through
  direct load/store addresses are unchanged.
- Regression tests:
  - `tests/e2e/qbe_slot_escape.c`: carries a local address and a constant
    offset local address through loop phis; failed with the QBE assertion
    before the fix and now compiles and runs.
  - `tests/test_ir_emit.c`: asserts the escaped-address marker is emitted for
    the minimized loop-local pointer case.
- Verification: both Csmith cases compile and run with matching checksums;
  `make check-all` passes; `FUZZ_SEED=1027043976 FUZZ_ITERATIONS=256
  FUZZ_JOBS=16 make fuzz` reports `cases=256 valid=256 errors=0 crashes=0
  timeouts=0 invalid=0 failures=0`.
- **Status: COMPLETED**

### 2. Global variable definition fails in static initializer lowering

- Diagnostic:
  ```text
  /tmp/qcc-fuzz-f5x4zmws/cases/case_0016/source.c:1:1: error: cannot define global variable in IR lowering
  ```
- Source: `case_0016` from a follow-up 256-case run with random seed
  `249115083`:
  `/tmp/qcc-fuzz-f5x4zmws/cases/case_0016/source.c`
- Reproduce:
  ```sh
  ./qcc -I /usr/include/csmith \
    /tmp/qcc-fuzz-f5x4zmws/cases/case_0016/source.c -o /tmp/case16
  ```
- `emit_static_data_object()` in `src/lower.c` fails while emitting one of the
  Csmith global initializers, and `lower_unit()` reports the generic
  "cannot define global variable in IR lowering" error. Needs root-cause
  investigation and a minimized regression test/e2e fixture.
- Root cause: `struct S1` contains an unnamed zero-width bit-field
  (`signed : 0;`). Positional struct initializers in `static_write_value()`
  advanced over every `Field`, including unnamed bit-fields, so initializer
  values shifted: an aggregate `struct S0` initializer was consumed by the
  following scalar bit-field and `-817` was then applied to the `struct S0`
  field, making `static_write_value()` fail. In addition, parser layout treated
  every bit-field as a full base-type field, so `static_type_size()` and field
  offsets did not follow C bit-field packing/layout rules.
- Fix:
  - `src/parser.c`: layout aggregates with bit-field packing, unnamed/zero-width
    bit-field rules, storage-unit placement, and struct alignment/size
    semantics, so `static_type_size()` and field offsets reflect the C layout.
  - `src/lower.c`: skip unnamed bit-fields when matching positional initializer
    elements in both static and automatic initializer lowering; write
    bit-field values into packed bit positions for static/designated
    initialization and automatic initialization RMW.
- Regression test: `tests/e2e/static_unnamed_bitfield_init.c` covers global and
  local nested structs with an unnamed zero-width bit-field, positional and
  designated initializers, adjacent packed bit-fields, `sizeof`, and raw
  bit-field byte layout. It failed to compile before the fix and now matches GCC.
- Verification: the original `case_0016` compiles and runs (`checksum =
  882F3CB6`); the minimized fixture compiles and runs with both qcc and GCC;
  `make check-all` passes; `FUZZ_SEED=249115083 FUZZ_ITERATIONS=256
  FUZZ_JOBS=16 make fuzz` reports `cases=256 valid=256 errors=0 crashes=0
  timeouts=0 invalid=0 failures=0`.
- **Status: COMPLETED**
