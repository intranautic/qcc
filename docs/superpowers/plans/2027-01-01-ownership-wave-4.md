# Ownership wave 4 — plan

Branch: `main` (controller commits/pushes; workers do not commit).
Worker config: `@deepseekv4-1-flash-1214` (subagent agent `deepseekv4-1-flash-1214`).

Two disjoint tracks closing actionable Wave 3 deferred items.  Public
layout/reentrancy stays parked pending a compatibility decision; native
Windows verification remains unavailable on this host.

## Task 1: parser derived-type leak fix (correctness, reproducer-first)

Goal: stop the parser leaking derived `Type` objects (documented in
`docs/testing.md` "Known sanitizer findings").

- Files owned: `src/parser.c`, `src/type.c`, `src/semantics.c`,
  `docs/testing.md`, `tests/test_parser.c` (and a new unit probe plus
  `Makefile` / `tools/run_sanitize.py` inventory updates only if a new
  probe file is added).
- Root cause known: `parse_parameter_list` (`src/parser.c:1568-1575`)
  wraps array parameter types in `type_ptrto` and drops the array type
  built by `parse_declarator`, so `adopt_decl_type` never sees it; the
  `sizeof` abstract-declarator path (`src/parser.c:2796`) leaks on parse
  errors; parse-error paths leak `type_func`/`type_ptrto` because
  semantics never runs.
- Reproducer-first: measure under ASan/LSan before and after on (a) N
  array-parameter declarations (linear 72 B/declaration leak),
  (b) `#include <stdio.h>` (216 B), (c) `sizeof` parse error (144 B),
  (d) parse-error fixtures.  Capture before numbers, then fix.
- Fix must preserve semantics and ownership: free only types that are
  provably unreferenced after replacement/discard; audit aliasing with
  `adopt_decl_type`, `Unit.owned_types`, type pools/singletons.  No
  public interface change; diagnostics unchanged.
- Update `docs/testing.md` after the fix (findings section reflects the
  new state; do not claim fixes not verified).

## Task 2: lower/llir ownership and hardening follow-ups

Goal: close the remaining Wave 3 lower/llir deferred items without
changing generated code or diagnostics.

- Files owned: `src/lower.c`, `src/llir.c`, `include/qcc/llir.h`,
  `tests/test_llir.c`.
- Items:
  1. Owned function-parameter iteration API in llir (e.g. count/get
     accessor mirroring existing llir accessor style) and route the
     direct read-only `fn->params` traversal in `src/lower.c` through it.
  2. `lower_function` return value is currently discarded in
     `lower_unit`; check the return and propagate failure so a future
     `-1` return without `fail_at` cannot continue lowering.  Verify all
     existing failure paths behave the same.
  3. Capacity-doubling guard in the dynamic scope lists: make the guard
     overflow-safe for `size_t`/32-bit (e.g. cap against
     `SIZE_MAX / sizeof`) while preserving current amd64 behavior.
  4. Module mutator `m->version` consistency: audit whether
     `ir_set_ordered_memory` (and other module mutators) should bump
     `m->version`; align with the documented convention without
     changing IR dumps or generated code.
- Contracts: `--dump-ir` byte-identical across all e2e fixtures; emitted
  objects byte-identical for representative fixtures; all lower/llir/opt
  unit suites pass; diagnostics unchanged; `-Wall -Wextra` clean for
  edited files.

## Orchestration

Workers: one subagent per task on `deepseekv4-1-flash-1214`, isolated
build dirs `build/wave4-task{1,2}`, no commits, no shared rebuilds.
Controller integrates, runs gates (`make -s -j4 check`,
`make -s sanitize-check`, `git diff --check`), dispatches independent
reviewers, resolves findings, updates this ledger, commits/pushes.

## Status

Both tracks implemented on top of `6889b1c`, independently reviewed and
resolved in-tree before commit.

- Task 1 — parser derived-type leak fix: reviewer REJECT on the first
  pass, then APPROVE after the fix.  The first review confirmed all leak
  reproducers fixed under ASan/LSan (array-parameter declarations
  72/720/7200 bytes -> 0, `#include <stdio.h>` 216 -> 0, `sizeof` parse
  error 144 -> 0, `missing_semicolon.c`/`unclosed_block.c` 72 -> 0),
  all 16 negative-fixture diagnostics unchanged, and all 101 e2e
  `--dump-ir` outputs byte-identical.  Its blocking finding was a
  heap-use-after-free on a repeated `parser_run` after a parse error:
  releasing tracked types at the `parser_run` reset freed types still
  referenced by the shared symtab.  Fixed by keeping tracked types alive
  until `parser_destroy` (release only there, after node release), with
  a repeated-`parser_run` regression test in `tests/test_parser.c` and
  corrected ownership wording in `docs/testing.md`.  Re-review verified
  the reproducer, the regression test under ASan/LSan, zero leaks on all
  reproducers and negative fixtures, and a 10-reparse lifecycle on
  adopted types with no double free or leak.
- Task 2 — lower/llir ownership and hardening: APPROVE_WITH_CONCERNS,
  findings resolved.  Added NULL-safe `ir_param_count`/`ir_param_at`
  accessors and removed the last direct LLIR `fn->params` traversal in
  `src/lower.c`; checked `lower_function`'s return in `lower_unit` with
  failure propagation only for silent failures (existing diagnostics
  unchanged); shared overflow-safe `grow_capacity` (`cap < 0`,
  `elem_size == 0`, `INT_MAX / 2`, `SIZE_MAX / elem_size`) for the three
  dynamic scope lists; `ir_set_ordered_memory` now bumps `m->version`
  consistently (no production reader) and the `ir_mark_changed` comment
  is corrected.  The Important finding — a cubic parameter lookup
  introduced by calling `ir_param_at` inside the per-declaration loop —
  was fixed with a one-time heap lookup array freed on every path.
  Evidence: `--dump-ir` 100/100 e2e fixtures byte-identical, emitted
  objects 100/100 byte-identical, `run_ir.py`/`run_negative.py` pass,
  all lower/llir/opt unit suites pass, `-Wall -Wextra` clean on edited
  files.

Gates on the combined tree after review fixes: `make -s -j4 check`
(40 tests, exit 0), `make -s sanitize-check` (`sanitize: ok`, exit 0),
`git diff --check` clean.

## Deferred (recorded, not fixed)

- Remaining capacity-growth sites in `src/lower.c` (`slot_index`,
  `slots`, `labels`, switch `cases`, `globals`, byte buffers) still lack
  `SIZE_MAX / sizeof` overflow guards (outside the push-helper scope).
- Direct `fn->params` traversals remain in `src/x86_lower.c`,
  `src/opt_*.c`, `src/txn.c`, `src/ssa.c` (outside this task's owned
  files; the new accessors are available for them).
- The unused recursive `free_decl_type` helper remains in
  `src/parser.c` (pre-existing; conceptually conflicts with the
  non-recursive `type_free` invariant).
- Registry tracking is best-effort under OOM (allocation failure leaves
  that type untracked, not empirically fault-injected); the registry is
  process-global and unsynchronized (compiler is single-threaded).
- Pre-existing token use-after-free when retrying `unit_compile` was
  observed by the Task 1 reviewer (stale symtab token keys); out of
  scope here.
- Public layout/reentrancy decisions remain parked pending a
  compatibility decision.
- Native Windows verification remains unavailable on this host.
