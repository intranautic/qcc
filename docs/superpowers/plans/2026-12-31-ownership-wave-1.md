# Ownership Wave 1 Implementation Plan

> **For agentic workers:** Use subagent-driven-development. Work only within
> your assigned files. Preserve other workers' and existing changes.

**Goal:** Establish single owners for preprocessing declarations, section sizes
and driver output lifecycle without changing compiler behavior.

**Architecture:** Consolidate at existing module boundaries. Keep public entry
points and diagnostics; do not merge whole preprocessing drivers or change
target/type layouts.

**Tech Stack:** C, existing Makefiles, Python E2E harness.

**Spec:** `docs/superpowers/specs/2026-12-31-codebase-ownership-design.md`

## Global constraints

* QBE remains removed. No dependencies or speculative abstractions.
* Preserve existing octal edits in `src/x86_asm.c` and `tests/test_x86_asm.c`.
* Keep correctness fixes separate; no derived-output collision fix, stricter
  assembler offset checks, relocation policy changes or optimizer changes.
* Workers do not commit, switch branches, clean builds or change shared build
  files. Controller owns integration and commits, if any.
* Use task-specific build output paths for focused tests. Do not rebuild shared
  `qcc` or run broad suites while another worker is editing.
* Characterize preserved behavior before structural changes. New API tests
  must fail for the expected missing implementation before passing.

## Review focus

* `#line` locations and nested includes retain ordering and diagnostics.
* Alignment does not acquire new effects when already aligned or empty.
* Empty helper modules retain arbitrary offset passthrough behavior.
* Failed output writes preserve existing destination content and mode.
* Stream and external-tool temporaries have one cleanup owner on every exit.

## Task 1: Preprocessor internal contract

Files: create `src/preprocess_internal.h`; modify only `src/preprocess.c`,
`src/include.c`, `src/directive.c`, `src/lexer.c`, and stale comments in
`include/qcc/preprocess.h`. Focused regression fixtures may be added under
`tests/frontend/` only if that directory's existing harness supports them.

Interface: private `void pp_apply_line_delta(PpTokenList *out, size_t first,
int delta)` plus exact existing signatures of locally repeated declarations.
Do not remove exported declarations or alter existing entry points.

- [ ] Characterize nested include and `#line` behavior using existing probes.
- [ ] Centralize private declarations and the identical line-delta helper.
- [ ] Verify preprocessing output and failure diagnostics against baseline.
- [ ] Report changed files, focused proof, and independent review concerns.

## Task 2: Object-owned section sizes

Files: `include/qcc/x86_object.h`, `src/x86_object.c`, `src/x86_lower.c`,
`tests/test_x86_object.c`. Update `include/qcc/x86_asm.h` comments only if needed.
Do not edit `src/x86_asm.c` or `tests/test_x86_asm.c`.

Interface: `int x86_object_section_size(const X86Object *obj,
X86Section section, uint64_t *out_size)`. Return 0 for a valid query and -1
for invalid arguments, leave output untouched on failure, never mutate object
state or diagnostics. Valid queries reflect actual logical size, including
NOBITS and padding.

- [ ] Add query tests for append, reserve, alignment, empty sections and invalid
      inputs. Observe the missing API fail before implementing it.
- [ ] Implement the query at the section owner.
- [ ] Replace lowering's mirrored counters with queries, preserving existing
      overflow/alignment diagnostics and no-op behavior.
- [ ] Run object/lowering/assembler focused proof and compare output bytes.

## Task 3: Driver output planning and cleanup

Files: `src/main.c`; output-lifecycle characterization tests in
`tools/run_e2e.py` if needed. Do not alter configuration or toolchain interfaces.

Interfaces: keep all external APIs. Establish one internal calculation for
output paths used by emission and existing collision checks; keep current
collision coverage unchanged in this pure refactor. Establish one temporary
output owner with explicit begin/commit/abort lifecycle for stream and tool
outputs. Choose private names consistent with surrounding code.

- [ ] Characterize explicit/derived names, stdout modes, destination modes,
      failed writes/tools and rename failures before edits.
- [ ] Consolidate output planning without broadening collision rejection.
- [ ] Centralize temporary ownership, preserving destination contents, mode,
      diagnostics and tool invocation; avoid redundant unlinks.
- [ ] Run focused lifecycle proof and report any platform verification limits.

## Integration

- [ ] Independently review each task for spec compliance and code quality.
- [ ] Run all focused probes after edits settle.
- [ ] Run `make check`, relevant sanitizer proof and `git diff --check`.
- [ ] Review integrated diff; report native Windows proof as unavailable unless
      it was actually executed.
- [ ] Stop after this approved wave. Record deferred findings, not extra edits.
