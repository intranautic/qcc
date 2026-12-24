# qcc TODO

Findings from a Csmith fuzz run against the current compiler, plus compiler
bugs and missing/unimplemented features surfaced by the run.

## Fuzz run summary

- Date: 2026-12-24
- Compiler: `./qcc` built from `main` (after `22a910c`)
- Generator: Csmith 2.3.0 (`/usr/bin/csmith`, headers in `/usr/include/csmith`)
- Command: `FUZZ_SEED=20261222 FUZZ_ITERATIONS=40 FUZZ_KEEP=1 FUZZ_JOBS=16 make fuzz`
- Result: exit 0; `cases=40 valid=6 errors=34 crashes=0 timeouts=0 invalid=0 failures=0`
- Kept work directory: `/home/folly/fuzz-results/qcc-fuzz-wjb_xrqo`
- Per-case sources and compiler logs: `cases/case_0000` .. `cases/case_0039`
  (`source.c`, `stdout.log`, `stderr.log`, generator logs)

All 40 generated programs are accepted by
`gcc -std=c99 -O0 -I /usr/include/csmith -fsyntax-only`. Under
`-std=c99 -pedantic-errors`, GCC rejects 35/40 for pointer diagnostics
(30 distinct-pointer comparisons and 5 pointer-target signedness mismatches),
showing that most qcc errors below come from GCC-style relaxed pointer rules
in Csmith output rather than syntax errors. The two non-pointer compiler
errors are genuine qcc failures.

## Bugs to fix

### 1. Comma expressions yielding aggregate values fail in IR lowering

- Diagnostic: `error: unsupported type in IR lowering`
- Cases: `case_0004` (`source.c:964:228`), `case_0020` (`source.c:661:414`)
- Both end up with a comma expression whose right operand has a `struct` or
  `union` type (for example `((*g_872), ..., (*g_960))` where `g_960` points
  to `union U0`).
- Minimal reproductions:
  - `/home/folly/fuzz-results/qcc-fuzz-wjb_xrqo/min_comma.c`:
    ```c
    union U { long x; int y; };
    union U u = { 1 };
    union U v = ((f(), u));
    ```
  - `/home/folly/fuzz-results/qcc-fuzz-wjb_xrqo/min_comma_struct.c`: same shape with a `struct`.
  - GCC accepts both; qcc rejects both with the diagnostic above.
- Likely cause: `check_binary` unconditionally calls
  `annotate_value(node->e.rhs, rhs)` for the comma operator, and lower.c's
  `convert_value` requires a scalar IR type. `ir_type_of` returns
  `IR_INVALID` for aggregate types, so `lower_value` / `convert_value`
  fail at `src/lower.c:229`.
- Fix: don't apply a scalar value conversion annotation to an aggregate
  comma RHS (or make lowering handle aggregate comma results without
  conversion). Add a regression probe/e2e case for aggregate comma
  expressions.
- **Status: COMPLETED (2026-12-24)**: `check_binary` skips the scalar value
  annotation for aggregate comma RHS, `validate_expr_tree` accepts that
  missing annotation for aggregate comma RHS, and `lower_binary` lowers
  aggregate comma results via `lower_expr` instead of `convert_value`.
  Both minimal reproducers, `case_0004`, and `case_0020` now compile and
  run. Regression tests: `tests/e2e/aggregate_comma.c` and
  `tests/test_semantics.c` (aggregate comma lowering probe).

### 2. Post-optimization SSA verification fails on valid Csmith program

- Diagnostic: `error: IR optimization failed` at `source.c:1:1`
- Case: `case_0031`
- Reproduce:
  ```sh
  ./qcc -I /usr/include/csmith \
    /home/folly/fuzz-results/qcc-fuzz-wjb_xrqo/cases/case_0031/source.c -o /home/folly/fuzz-results/qcc-fuzz-wjb_xrqo/case31_bin
  ```
- Debug instrumentation (temporarily adding stage logs in `src/unit.c`)
  showed:
  - `opt_run_default()` succeeds.
  - `ir_materialize_phi_globals()` succeeds.
  - `cfg_sort_blocks()` / second `cfg_build()` succeed.
  - The **second `ssa_verify()` after optimization** fails and produces
    the generic `IR optimization failed` diagnostic.
- This is a compiler correctness bug: the optimizer/CFG rewrite leaves IR
  that fails the SSA verifier. It needs root-cause investigation in the
  optimization pipeline (and probably a regression test using this source).
- **Status: COMPLETED (2026-12-24)**: root cause was `ir_fold_jnz()` in
  `src/llir.c`: folding a conditional branch to one successor removed the
  edge but left that predecessor in the discarded successor's PHI nodes.
  When the discarded successor stayed reachable via another path (as in
  `case_0031` `func_47`), the second `ssa_verify()` failed on the stale PHI
  predecessor. `ir_fold_jnz()` now removes the dropped predecessor's PHI
  argument from the discarded successor (without touching it when both
  branches shared the same target). `case_0031` compiles and runs.
  Minimized C reproducer: `tests/e2e/ssa_fold_phi.c`; unit regression:
  `test_fold_jnz_phi_pred` in `tests/test_optimize.c`.

## Missing / unimplemented features

### 3. Distinct pointer-type comparisons are rejected as unsupported

- Diagnostic: `error: unsupported operand for '==': this slice checks int
  expressions only (unsupported is not invalid C)` (same for `!=`)
- 18 of 40 fuzz cases:
  - `==` (11): `case_0000`, `case_0010`, `case_0011`, `case_0019`,
    `case_0023`, `case_0025`, `case_0026`, `case_0033`, `case_0035`,
    `case_0038`, `case_0039`
  - `!=` (7): `case_0006`, `case_0007`, `case_0013`, `case_0014`,
    `case_0024`, `case_0034`, `case_0037`
- Examples observed:
  - `if ((((*l_743) = &g_375[6][6]) == l_682))`
  - `&g_2696[0] == (void*)0`
  - `(void*)0 != l_2700`
  - `l_1371 != &l_1372[6][0][1]`
- Current `check_binary` in `src/semantics.c` only permits pointer
  equality/relational comparisons when the pointer types are identical
  (`type_iseq`), compatible with `void *`, or one side is a null pointer
  constant. Csmith emits comparisons between different pointer types that
  GCC accepts (with warnings/under relaxed non-pedantic rules).
- Decide whether qcc should implement GCC-compatible distinct-pointer
  comparison semantics/conversions or keep strict C diagnostics and make
  the diagnostic clearly intentional. The current wording explicitly calls
  this slice unsupported, so treat it as an unimplemented feature gap.
- **Status: COMPLETED (2026-12-24)**: decision: implement GCC-compatible
  relaxed pointer comparison semantics as expected by Csmith/default GCC.
  `check_binary` in `src/semantics.c` now accepts `==`, `!=`, `<`, `<=`,
  `>`, and `>=` for any two pointer operands (including distinct target
  types and signedness variants) and permits a null pointer constant on
  either side; lowering compares pointer addresses as unsigned. All 18
  affected Csmith cases now compile. Regression tests:
  `Frontend.test_decl` in `tools/run_tests.py` (distinct, signedness,
  null/void equality and relational comparisons) and
  `tests/e2e/pointer_compat.c`.

### 4. Pointer assignment / argument compatibility is overly strict for
distinct pointer types

- Diagnostics:
  - `error: incompatible type 'pointer' in an assignment to 'pointer'`
    (11 cases: `case_0001`, `case_0008`, `case_0009`, `case_0015`,
    `case_0017`, `case_0018`, `case_0021`, `case_0022`, `case_0027`,
    `case_0032`, `case_0036`; some add `target is 'l_...'`)
  - `error: incompatible argument type 'pointer' for parameter 'pointer'`
    (2 cases: `case_0002` argument 2 of `func_40`, `case_0005` argument 1 of
    `func_85`)
- The assignments/arguments mix pointer targets with different pointee
  types or signedness, for example `int32_t *` from `uint32_t *`
  (`case_0001`, `case_0021`, `case_0022`, etc.). GCC accepts these without
  `-pedantic-errors` (and with pointer-sign diagnostics only).
- qcc currently requires exact pointer type compatibility. If Csmith/GCC
  output compatibility is desired, implement compatible pointer-assignment
  / argument conversion rules (or explicitly document strict C99 behavior
  and adjust the fuzzer classification accordingly).
- **Status: COMPLETED (2026-12-24)**: decision: align with GCC's default
  non-pedantic behavior for pointer-target signedness differences.
  `pointer_targets_differ_only_in_sign()` in `src/semantics.c` makes
  `type_assignable` (assignments, initializers, arguments, and returns)
  accept `int *`/`unsigned int *`-style signedness variants while keeping
  distinct pointee kinds/ranges (e.g. `char *` to `int *`, `long *` to
  `int *`) rejected with the existing diagnostics. All 13 affected
  assignment/argument Csmith cases now compile. Regression tests:
  `Frontend.test_decl` in `tools/run_tests.py` and
  `tests/e2e/pointer_compat.c`.

## Notes

- No crashes, signaled exits, timeouts, or invalid ELF outputs were observed
  in this 40-case run.
- Pointer diagnostics account for 31/34 compiler errors; the aggregate comma
  bug and post-optimization SSA verification failure are the two clear
  compiler defects to fix first.
- **Follow-up verification (2026-12-24)**: after the fixes above, rerunning
  the recorded seed command produced `cases=40 valid=40 errors=0 crashes=0
  timeouts=0 invalid=0 failures=0` (kept workdir on that run:
  `/tmp/qcc-fuzz-l2b45wj4`; the historical artifact directory remains
  `/home/folly/fuzz-results/qcc-fuzz-wjb_xrqo`). `make check-all` (unit,
  frontend, e2e, selfhost, sanitize) passes.
