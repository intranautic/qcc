# Implementation Plan: Preprocessor Gaps — Variadic Macros, Angled Includes and `_Pragma`

**Track ID:** pp-gaps_20261214
**Spec:** [spec.md](./spec.md)
**Created:** 2026-12-14
**Status:** [ ] Not Started

## Overview

Three preprocessor gaps are closed in order, each in its own phase with its own test method: variadic macros with `__VA_ARGS__`, the include search path with angled `<...>` includes, and the `_Pragma` operator. The phases are sequential because they share `src/directive.c`, `src/expand.c`, `src/include.c` and `tools/run_tests.py`. Every task is one logical change with one Conventional Commit, verified with `make -B` (mandatory after any header or flag change), the phase's focus test, `make tests`, the `./qcc test.c` smoke output, and gcc agreement (`gcc -std=c99 -pedantic-errors -fsyntax-only`, plus `-E` where syntax-only cannot observe preprocessing) with zero stdout on every qcc rejection. Preprocessing behavior outside these three gaps stays frozen, no new process-global state is introduced, and the parser keeps rejecting `...` in a function parameter list.

## Phase 0: Prerequisite Gate

Confirm the shared test file is free and record the extension points before any code changes.

### Tasks

- [ ] Task 0.1: Confirm `declarator-raise_20261214` is complete (all its tasks `[x]`, its integration gate green, `make -B && make tests` green) and record the commit hash and gate evidence in this plan; stop and report if it is not green.
- [ ] Task 0.2: Recon the landed preprocessor state and record the extension points this plan relies on — `parse_parameters`, `handle_define`, `handle_include`, `include_process` / `include_splice`, `macro_param_index`, `collect_arguments`, the argument-count check, `struct macro`, `src/main.c` argument handling, `src/path.c` / `include/qcc/path.h`, `include/qcc/config.h` — and classify the existing "unsupported variadic parameter list" fixtures in `tools/run_tests.py` (lines 249, 254, 413, 415) as macro-side or parser-side. No code changes.

### Verification

- [ ] Gate evidence for Task 0.1 recorded in this plan (commit hash, `make -B` and `make tests` exit codes).
- [ ] Recon notes for Task 0.2 recorded, including the macro-side/parser-side fixture split.
- [ ] Working tree clean apart from this track's own files.

## Phase 1: Variadic Macros and `__VA_ARGS__`

Teach the macro table and the directive reader about the ellipsis, then teach the expander how to bind and count variadic arguments.

### Tasks

- [ ] Task 1.1: Add the variadic representation — a variadic flag on `struct macro` in `include/qcc/macro.h` with the matching `src/macro.c` handling and a `__VA_ARGS__` parameter binding — and accept `...` as the last element of a function-like macro parameter list plus `#define M(...)` with no named parameters in `parse_parameters` / `handle_define` (`src/directive.c`). Reject `...` in any other position, a named parameter after it, and `__VA_ARGS__` outside a variadic macro's replacement list (6.10.3p5) with located diagnostics; remove the macro-side "unsupported variadic parameter list" rejection.
- [ ] Task 1.2: Expand variadic invocations in `src/expand.c`: `collect_arguments` merges the trailing arguments with their separating commas into a single `__VA_ARGS__` argument, `macro_param_index` resolves `__VA_ARGS__` only for variadic macros, the argument-count check requires more arguments than named parameters (6.10.3p4, "missing macro argument" family) and still rejects surplus arguments, and `#` / `##` apply to `__VA_ARGS__` under plain C99 rules with no GNU comma swallowing.
- [ ] Task 1.3: Add `Frontend.test_variadic` to `tools/run_tests.py` with gcc comparison (`-std=c99 -pedantic-errors -fsyntax-only`, `-E` where needed), and update only the macro-side expectations among the existing fixtures at lines 249, 254, 413 and 415 while keeping the parser-side rejections green.

### Verification

- [ ] `make -B && python3 tools/run_tests.py Frontend.test_variadic` exits 0 with the new fixtures passing.
- [ ] `make tests` exits 0 with every existing method green, including the parser-side `...` rejection fixtures.
- [ ] `./qcc test.c` smoke output is unchanged.
- [ ] gcc agrees accept/reject on every new variadic fixture, with zero stdout on every qcc rejection.

## Phase 2: Include Search Path and Angled Includes

Create the search-path plumbing that does not exist today, then resolve `<...>` through it.

### Tasks

- [ ] Task 2.1: Build the include-path plumbing — an ordered `-I` directory list and a path-join helper in `src/path.c` / `include/qcc/path.h` (today empty stubs), the list carried on the existing unit/preprocessor state rather than a new global, and repeatable `-I dir` parsing through `Config`/`config_parse` in `src/config.c` / `include/qcc/config.h` (the `driver-options_20261214` track owns `src/main.c` argv handling; extend that extension point and flip its `-I` rejection to a real option instead of parsing argv in `main`).
- [ ] Task 2.2: Resolve angled includes in `handle_include` (`src/directive.c`) and `include_process` / `include_splice` (`src/include.c`): lex the `<...>` operand into a filename and search the `-I` list in order, keep quoted includes resolving against the including file's directory first and then falling back to the `-I` list, replace "unsupported system include" with located "cannot find include file" and operand diagnostics, make an angled include with an empty search path a located error, and leave the include depth cap, `#line` deltas, splice behavior and use-site locations unchanged.
- [ ] Task 2.3: Add `Frontend.test_include_path` to `tools/run_tests.py` — project-local header directories created by the test, single and repeated `-I`, quoted fallback into the search path, not-found and empty-path rejects — with gcc `-E` / `-fsyntax-only` comparison and zero stdout on rejection.

**Scope amendment (2026-12-15, user request — system-header include support):** angled includes additionally search the default system directories (`/usr/local/include`, `/usr/include`, and the multiarch include directory when present) after the `-I` list, and quoted includes fall back to the system directories after the `-I` list. Task 2.1 also seeds that default system list on `struct config` beside the `-I` list (still no new process-global state); Task 2.2 searches `-I` then the system directories and still reports a located "cannot find include file" when nothing matches; Task 2.3 adds fixtures for a system-directory angled include and for a not-found system include; Task 4.2 documents the resolution order and states that resolved system headers still fail in the checker for constructs outside the supported subset.

### Verification

- [ ] `make -B && python3 tools/run_tests.py Frontend.test_include_path` exits 0.
- [ ] `make tests` exits 0 with every existing method green and `./qcc test.c` smoke output unchanged.
- [ ] `grep -rn "unsupported system include" src include` returns nothing.
- [ ] gcc agrees on every new include-path fixture, with zero stdout on every qcc rejection.

## Phase 3: `_Pragma` Operator

Recognize the operator, destringize its operand per 6.10.9, and route the result into the existing `#pragma` path.

### Tasks

- [ ] Task 3.1: Recognize `_Pragma ( string-literal )` in the preprocessing pass after macro expansion of the surrounding tokens, destringize per 6.10.9 (drop an optional `L` prefix, strip the quotes, unescape `\"` and `\\`), and hand the result to the existing `#pragma` handling, which accepts and ignores it. Malformed forms — missing parenthesis, non-string operand, unterminated string, trailing tokens — are located diagnostics, and a `_Pragma` inside a skipped group is dropped like every other token.
- [ ] Task 3.2: Add `Frontend.test_pragma` to `tools/run_tests.py` — plain, wide-string, escaped-quote and macro-produced `_Pragma`, skipped-group behavior, malformed rejects — with gcc comparison and zero stdout on rejection.

### Verification

- [ ] `make -B && python3 tools/run_tests.py Frontend.test_pragma` exits 0.
- [ ] `make tests` exits 0 with every existing method green and `./qcc test.c` smoke output unchanged.
- [ ] `#pragma` directive behavior is unchanged (still accepted and ignored, no new semantics).
- [ ] gcc agrees on every new `_Pragma` fixture, with zero stdout on every qcc rejection.

## Phase 4: Integration Gate and Handoff

Run the whole-project gate once on the reconciled state, then document what later tracks can rely on.

### Tasks

- [ ] Task 4.1: Run the full gate — `make -B`, `make tests`, `./scripts/verify_frontend.sh`, `./qcc test.c` smoke output unchanged, the separately built `tests/test_hashmap.c`, and an ASAN+UBSAN build over the preprocessor modules — plus one integration program (a project-local header reached through `-I`, a variadic logging macro using `__VA_ARGS__` with stringize and paste, an angled include of a second header, and a `_Pragma` produced by macro expansion) checked against both qcc and gcc.
- [ ] Task 4.2: Update `docs/preprocessor.md` with variadic macros and `__VA_ARGS__`, the `-I` flag and angled-include resolution order, and `_Pragma`, and write the handoff note: supported subset, rejected constructs (GNU variadic extensions, computed includes, `#include_next`, pragma semantics, system headers), the `-I` contract, and the preprocessor guarantees later tracks may rely on.

### Verification

- [ ] Full gate green: `make -B`, `make tests`, `./scripts/verify_frontend.sh`, `./qcc test.c`, `tests/test_hashmap.c`, ASAN+UBSAN build.
- [ ] Integration program agrees between qcc and gcc, with zero stdout on any rejection.
- [ ] `docs/preprocessor.md` and the handoff note written.

## Final Verification

- [ ] All acceptance criteria in [spec.md](./spec.md) met
- [ ] Tests passing (`make -B`, `make tests`, the three new focus methods, smoke output unchanged)
- [ ] Documentation updated (`docs/preprocessor.md`, handoff note)
- [ ] Ready for review

---

_Generated by Conductor. Tasks will be marked [~] in progress and [x] complete._
