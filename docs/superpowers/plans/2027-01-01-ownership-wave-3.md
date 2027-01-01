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
