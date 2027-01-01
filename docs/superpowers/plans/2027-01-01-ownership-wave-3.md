# Ownership wave 3 — plan

Branch: `main` (controller commits/pushes; workers do not commit).
Worker config: `@deepseekv4-1-flash-1214` (subagent agent `deepseekv4-1-flash-1214`).

Three tracks from the Wave 2 deferred list. File ownership is disjoint.
Public-layout/reentrancy work remains parked pending a compatibility
decision.

## Task 1: optimize.c IR mutation ownership

Goal: close the same ownership gap T2 closed in lower.c — direct llir
structure writes in `src/optimize.c` (block terminator writes:
`p->target = m`, `p->otherwise = m`, `entry->term/target/otherwise`).

- Files owned: `src/optimize.c`, `src/llir.c`, `include/qcc/llir.h`,
  `tests/test_optimize.c`, `tests/test_llir.c`.
- Audit all direct llir-struct mutations in optimize.c; add owned mutator
  entry points in llir (mirroring `ir_set_variadic`/`ir_set_export`/
  `ir_set_ordered_memory` style); route optimize.c writes through them.
- Contracts: `--dump-ir` byte-identical across all e2e fixtures
  before/after; optimizer output and pass behavior unchanged; unit tests
  `test_optimize`, `test_opt_*`, `test_llir` pass; diagnostics unchanged.
  Pure refactor — bugs found are reported, not fixed.

## Task 2: lower.c correctness hardening

Goal: eliminate the fixed-depth break/continue/switch overflow hazard and
resolve the two pre-existing `-Wall` warnings in `src/lower.c`.

- Files owned: `src/lower.c`; new e2e fixture file(s) under `tests/e2e/`
  (fixture files only — no harness edits).
- Overflow fix is a correctness change, reproducer-first: build a function
  with >128 breaks / >128 continues / >64 switches (one case at a time),
  observe current behavior on HEAD (silent miscompile vs assert), record
  the fail-before evidence, then fix. Preferred shape: dynamic growth of
  the pending lists (preserves semantics for all programs); a clear
  hard diagnostic is acceptable only if dynamic growth is infeasible.
  In-range behavior must keep `--dump-ir` byte-identical.
- Warnings: `IrType rtype` unused in `lower_call`; `dest` maybe-
  uninitialized in `convert_value`. Resolve without behavior change;
  if a warning reveals a real bug, fix it reproducer-first and say so.
- Focused evidence: full dump comparison before/after, `test_llir`,
  `tools/run_ir.py`, e2e suite.

## Task 3: tooling robustness + type.c leak investigation

Goal: fix the relative-`QCC_BUILD_DIR` failures and disposition the
`type.c` exit leaks.

- Files owned: `tools/run_negative.py`, `tools/run_multi.py`,
  `docs/testing.md` (leak notes only).
- Fix: both scripts chdir, so a relative `QCC_BUILD_DIR` breaks — resolve
  it to absolute before chdir (reproducer-first: show the failure, then
  the pass, with a relative QCC_BUILD_DIR).
- Investigate `type.c:243/213` exit leaks (ASan over all fixtures): are
  the type arrays intentionally program-lifetime? Report the
  disposition; free-at-exit only if it is clearly safe and does not
  change any observable behavior. Do NOT change type-pool design
  (that is the parked reentrancy decision).
- Contracts: no compiler behavior change; both suites pass with relative
  and absolute QCC_BUILD_DIR; sanitizer suite still `ok`.

## Orchestration

Workers: one subagent per task, isolated build dir `build/wave3-task{1,2,3}`,
no commits, no shared rebuilds. Controller integrates, runs gates
(`make check`, `make sanitize-check`, `git diff --check`), dispatches
independent reviewers, commits per track, pushes. Ledger updated here.

## Status

All three tracks implemented and independently reviewed.  The work landed
as a single external commit `e514834` ("new", parent `e0dcc26`) already
pushed to `origin/main`; history was not rewritten, so review follow-ups
land as separate commits.

- Task 1 — APPROVE_WITH_CONCERNS.  Reviewer rebuilt base/current from
  `git archive`: 96 common fixtures have identical `--dump-ir` output
  (rc/stdout/stderr), optimizer unit suites pass on both, ASan/UBSan
  clean.  All direct llir writes in `src/optimize.c` route through
  `ir_mark_changed`, `ir_phi_set_args`, `ir_redirect_successor` and the
  existing `ir_jmp`/`ir_jnz`; residual `->field =` hits are local structs.
  Minor observations only, no code change required.
- Task 2 — APPROVE_WITH_CONCERNS.  Reviewer confirmed fail-before
  segfaults (rc=139) on `break_129.c`/`continue_129.c`/`switch_65.c` with
  the base compiler and rc=0, outputs 42/2/42 matching gcc after; dynamic
  growth arrays audited for OOM rollback, smoke-tested to 300-deep loops
  under ASan/UBSan; in-range dumps and 14 fixture objects unchanged.
  The Important finding is a pre-existing `_Bool` truncation bug
  (`src/lower.c` converted `IR_L`/`IR_PTR` via `ir_trunc` to `IR_W`, so
  `_Bool b = 0x100000000L` gave 0).  Fixed reproducer-first in the
  follow-up: new `tests/e2e/bool_long.c` (pre-fix qcc printed `0000` vs
  gcc `1111`; post-fix both print `1111`); `convert_value` now accepts
  `IR_W`/`IR_L`/`IR_PTR` and compares full-width against `ir_imm(v.type, 0)`,
  mirroring `to_bool`.
- Task 3 — APPROVE_WITH_CONCERNS, resolved in-tree in the follow-up.
  Reviewer confirmed the `os.path.abspath` fix in both scripts, the
  relative-`QCC_BUILD_DIR` fail-before/pass-after, and the leak numbers
  under ASan.  Three minor doc findings (missing `sizeof` parse-error
  path, array-vs-function parameter distinction, `type_ptrto` on parse
  errors) were applied to `docs/testing.md`.

Gates: on `e514834`, `make -s -j4 check` (40 tests, exit 0),
`make -s sanitize-check` (24 unit probes + frontend/negative/multi/e2e,
exit 0), `git diff --check` clean.  On the follow-up tree, `make -s -j4
check` (40 tests, exit 0), `make -s sanitize-check` (`sanitize: ok`,
exit 0), and `git diff --check` clean.

## Deferred (recorded, not fixed)

- Parser derived-type leak: `parse_parameter_list`
  (`src/parser.c:1568-1575`) drops the array type built by
  `parse_declarator`, `sizeof` abstract declarators (`src/parser.c:2796`)
  leak on parse errors, and `type_func` (`src/type.c:265`) leaks on
  parse-error paths; `type_ptrto` (`src/type.c:213`) and `type_array`
  (`src/type.c:243`) are the affected allocations (real per-declaration
  leak, documented in `docs/testing.md`).
- `lower.c` still traverses `fn->params` directly read-only (no owned
  parameter-iteration API).
- Module mutators do not bump `m->version` (no readers today; matches
  existing `ir_set_*` style).
- `lower_function` return value is discarded in `lower_unit` (every
  failure path sets `l->failed`); pre-existing convention.
- Capacity-doubling guard permits cap up to ~2^30; theoretical 32-bit
  `size_t` overflow for >=2^29 entries, unreachable on amd64.
- Public layout/reentrancy decisions remain parked pending a
  compatibility decision.
- Native Windows verification remains unavailable on this host.
