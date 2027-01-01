# Ownership wave 2 — plan

Branch: `main` (user directive: work in main, controller commits/pushes).
Worker config: `@deepseekv4-1-flash-1214` (subagent agent `deepseekv4-1-flash-1214`).

Three tracks from the parked "Subsequent waves" list in
`docs/superpowers/specs/2026-12-31-codebase-ownership-design.md`. File
ownership is disjoint. Public-layout/reentrancy work stays parked: the design
requires a compatibility decision before changing type pools, per-Lexer
conditional state or process-global target binding, and no such decision has
been made.

## Task 1: encoder instruction ownership

Goal: make instruction encoding ownership complete in the encoder without
changing emitted bytes.

- Files owned: `src/x86_encode.c`, `src/x86_asm.c` (only if ownership requires
  moving encoding knowledge out of it), `include/qcc/x86_encode.h`,
  `tests/test_x86_encode.c`.
- Audit first: locate encoding decisions (opcode/modrm/immediate selection,
  instruction tables) duplicated outside the encoder.
- Contracts: emitted bytes identical — object-byte comparison of a
  representative fixture set before/after; assembler entry points unchanged;
  diagnostics unchanged; no behavior change at all (pure refactor).
- Focused test: `tests/test_x86_encode.c` plus object-byte comparison.

## Task 2: lowering cleanup + IR mutation ownership

Goal: consolidate lowering function-state cleanup and IR mutation ownership.

- Files owned: `src/lower.c`, `src/llir.c`, `include/qcc/llir.h`,
  `tests/test_llir.c`.
- Audit first: find scattered function-state teardown paths and direct IR
  structure mutations that bypass owned APIs.
- Contracts: `--dump-ir` output byte-identical across all e2e fixtures
  before/after; no public API change beyond owned mutation entry points;
  diagnostics unchanged; pure refactor.
- Focused test: `tests/test_llir.c`, `tools/run_ir.py`.

## Task 3: unified test inventory + build/test docs

Goal: one test inventory with explicit platform exclusions; correct current
build/test documentation.

- Files owned: `tools/run_sanitize.py`, `tools/run_e2e.py` (POSIX alias test
  only), `README`/`docs` build-and-test sections, `tools/run_sanitize.py`
  unit inventory.
- Add `test_literal` and any other buildable unit tests missing from
  `UNIT_TESTS`; document deliberate exclusions with reasons.
- Deferred item closed here: POSIX symlink/hardlink alias test for the Fix A
  collision check in `tools/run_e2e.py`.
- Contracts: no qcc behavior change; sanitizer suite passes with the extended
  inventory; documentation matches observed reality (no Windows parity
  claims).

## Orchestration

Workers: one subagent per task, isolated build dir `build/wave2-task{1,2,3}`,
no commits, no shared rebuilds. Controller integrates, runs gates
(`make check`, `make sanitize-check`, `git diff --check`, byte/dump
comparisons), dispatches independent reviewers, then commits per track and
pushes. Ledger updated in this file as work completes.

## Status

All three tracks implemented and independently reviewed:

- Task 1 — APPROVE.  Reviewer rebuilt the HEAD baseline and compared object
  bytes for 14 fixtures (identical), confirmed the NEG-then-patch hack and
  hardcoded `0x90`/`0xC9` are gone from `x86_asm.c`, audited group 4/5
  encoding byte-exactness and the new emit paths' memory safety.  Minor
  notes only concern encoder-internal diagnostics unreachable through the
  assembler.
- Task 2 — APPROVE.  Reviewer rebuilt the HEAD baseline: 96/96 fixture
  `--dump-ir` dumps (stdout/stderr/exit) byte-identical; `lower_state_clear`
  teardown set verified complete and idempotent; all fixtures run under
  ASan/UBSan with 0 attributable leaks; no direct llir writes remain in
  `lower.c`.
- Task 3 — APPROVE_WITH_CONCERNS, resolved in-tree: `test_optimize`/
  `test_logger` Windows-exclusion reason documented (POSIX `open_memstream`,
  absent in clang-cl) in `docs/testing.md`, `README.md` and the
  `run_sanitize.py` docstring/comment context; multi-TU suite added to the
  sanitize-coverage descriptions; hardlink-preservation assertion now
  compares `st_ino`; README `make check` summary now lists the IR and
  multi suites.  E2E suite re-run: 40 tests OK.

Gates on the final combined tree: `make -s -j4 check` (40 E2E + unit, exit
0), `make sanitize-check` (24-unit extended inventory + frontend/negative/
multi/e2e, exit 0), `git diff --check` clean.  Worker evidence: task 1
15-fixture object-hash table all identical; task 2 96/96 dump hashes all
identical.

## Deferred (recorded, not fixed)

- `src/optimize.c` writes block terminators directly, bypassing owned llir
  APIs (same ownership gap task 2 closed in `lower.c`) — future pass.
- Pre-existing `-Wall -Wextra` warnings in `src/lower.c` (`rtype` unused,
  `dest` maybe-uninitialized) and direct `fn->params` traversal.
- Fixed-depth `breaks[128]`/`continues[128]`/`switches[64]` arrays in
  `Lower` — design-level overflow hazard.
- Pre-existing `type.c` type-array leaks at process exit (LSan).
- `tools/run_negative.py`/`tools/run_multi.py` fail when `QCC_BUILD_DIR` is
  relative (they `chdir`); `run_ir.py` handles it.
- Public layout/reentrancy decisions remain parked pending a compatibility
  decision.
