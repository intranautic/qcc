# Specification: Preprocessor Gaps — Variadic Macros, Angled Includes and `_Pragma`

**Track ID:** pp-gaps_20261214
**Type:** Feature
**Created:** 2026-12-14
**Status:** Draft

## Summary

Close the three remaining preprocessor gaps so qcc can preprocess macro-heavy, real-world-shaped headers: variadic macros with `__VA_ARGS__`, angled `<...>` includes resolved through a new include search path, and the `_Pragma` operator. Today each of the three is rejected or absent, so such headers cannot be preprocessed at all.

## Context

qcc's preprocessor is implemented (`src/directive.c` 721, `src/expand.c` 799, `src/ppexpr.c` 504, `src/preprocess.c` 148, `src/include.c` 284, `src/macro.c` 227) and handles conditionals (including inside skipped groups, 6.10.1p6), `#define` / `#undef` with predefined-name protection (6.10.8p3), `#error`, `#line`, `#pragma` (accepted and ignored), the null directive, and quoted `#include`. The gaps verified in the current tree:

- **Variadic macros:** `parse_parameters` in `src/directive.c` rejects a `...` pp-punctuator with the located diagnostic "unsupported variadic parameter list". `struct macro` in `include/qcc/macro.h` has no variadic flag (`kind`, `name`, `params`, `param_count`, `replacement`, `count`), and `src/expand.c` has no `__VA_ARGS__` handling: `macro_param_index` looks parameters up by name, `collect_arguments` gathers arguments with nested invocations, and the argument-count check emits located "missing macro argument" / "surplus macro argument".
- **Angled includes:** `handle_include` in `src/directive.c` requires a `TOKEN_PP_STRING` operand and emits the located diagnostic "unsupported system include" for a `<` operand. `src/include.c` resolves quoted includes against the directory of the including file, splices the preprocessed header stream into the enclosing stream, caps the include stack at 64 and applies the per-Source `#line` delta. There is **no include-path infrastructure at all**: `src/path.c` is 0 lines, `src/config.c` is a single `#include`, `include/qcc/config.h` declares an empty `struct config {}`, and `src/main.c` passes only `argv[1]` to the compilation unit.
- **`_Pragma`:** the identifier appears nowhere in `src/` or `include/`; the only pragma handling is the `#pragma` directive name check.

`TOKEN_ELLIPSIS` already exists in `include/qcc/token.h` / `src/token.c` and `src/lexer.c` has `...` in its punctuator table, so the token layer needs no change.

The parser side must keep rejecting `...` in a function parameter list (`src/parser.c`, same "unsupported variadic parameter list" wording). Existing fixtures in `tools/run_tests.py` assert that message at lines 249 and 254 (`test_fn`) and 413 and 415 (`test_checked`); this track changes only the macro-side expectations, and the exact macro-side/parser-side split is determined when the fixtures are edited.

## User Story

As a compiler developer, I want variadic macros with `__VA_ARGS__`, angled includes and `_Pragma` so that qcc can preprocess real-world, macro-heavy headers instead of rejecting them.

## Acceptance Criteria

- [ ] Variadic macro definitions are accepted: `...` as the last element of a function-like macro parameter list (`#define M(a, ...)`) and `#define M(...)` with no named parameters. `...` anywhere else in the parameter list, or a named parameter after it, is a located error; duplicate named parameters are still rejected.
- [ ] `__VA_ARGS__` expands to the trailing arguments including their separating commas (6.10.3p4). An invocation with no variadic arguments (fewer arguments than named parameters plus one) is a located diagnostic in the "missing macro argument" family; surplus arguments are still rejected.
- [ ] `__VA_ARGS__` in the replacement list of a non-variadic macro, or anywhere outside a variadic macro's replacement list, is a located diagnostic (6.10.3p5). `#` and `##` apply to `__VA_ARGS__` under plain C99 rules only — no GNU comma-swallowing behavior.
- [ ] Angled includes `<...>` resolve through a new include search path; quoted includes keep resolving against the directory of the including file and then fall back to the same search path. The "unsupported system include" diagnostic no longer exists, and a header that cannot be found is a located error.
- [ ] `-I dir` (repeatable) is parsed by `qcc` and threaded into the preprocessor as an ordered search path without new process-global state. An angled include with an empty search path is a located error, never a silent success or a crash.
- [ ] `_Pragma ( "..." )` is recognized during preprocessing, destringized per 6.10.9 (optional `L` prefix dropped, quotes stripped, `\"` → `"`, `\\` → `\`), and the result is processed as a `#pragma` directive — which is accepted and ignored today. Malformed forms are located diagnostics, and the behavior in skipped groups and inside macro expansion is defined and covered by tests.
- [ ] Every preprocessor rejection keeps the diagnostics contract: `path:line:column: error: ...` on stderr, nothing on stdout, nonzero exit status, first diagnostic wins, no partial output.
- [ ] The parser keeps rejecting `...` in a function parameter list with its located message; only macro-side fixtures change.
- [ ] gcc agrees accept/reject on every new fixture (`gcc -std=c99 -pedantic-errors -fsyntax-only`, plus `-E` where syntax-only cannot observe preprocessing behavior), with zero stdout on every qcc rejection.
- [ ] New test methods in `tools/run_tests.py` cover variadic macros, angled includes and `_Pragma`; all existing methods stay green and the `./qcc test.c` smoke output is unchanged.
- [ ] Recursive and nested includes, the include depth cap, `#line` deltas, stringize/paste behavior and use-site locations keep working unchanged.

## Dependencies

None functionally. The preprocessor files this track touches (`src/directive.c`, `src/expand.c`, `src/macro.c`, `src/include.c`, `src/path.c`, `src/config.c`, `src/main.c`) are disjoint from the declarator, arrays/typedef and aggregates/enums lanes; only `tools/run_tests.py` is shared. The track therefore starts after `declarator-raise_20261214` completes so test-file edits stay serialized.

Existing code it builds on: `src/directive.c`, `src/expand.c`, `src/macro.c`, `src/include.c`, `src/ppexpr.c`, `src/lexer.c`, `src/token.c`, `src/source.c`, `src/main.c`, `src/unit.c`, `include/qcc/{macro,preprocess,token,source,path,config,unit}.h`, `tools/run_tests.py` and the `build/pp_dump` probe.

## Out of Scope

- GNU variadic extensions: `, ## __VA_ARGS__` comma swallowing and named variadic parameters (`args...`).
- Computed includes: a macro-expanded `#include` operand (6.10.2p4) — the operand is still read directly from the directive line.
- `#include_next` and other GNU directives.
- Any pragma semantics: every `#pragma` and every `_Pragma` result is still accepted and ignored.
- Parsing real system headers: the search path now includes the default system directories after `-I`, but no libc-compatibility work is done here. The parser/checker still rejects arrays, typedef, aggregates, enums, string literals, character constants, calls, unary `&`/`*`, casts and qualifiers, so a resolved system header usually fails with a located diagnostic. No header shims, no `-isystem`, no `#include_next`.
- Parser and checker changes: `...` in a function parameter list keeps rejecting, and no declarator, type or semantics work is touched.

## Technical Notes

- Search-path decision (confirmed 2026-12-15, user request): angled includes search the `-I` directories in order, then the default system directories (`/usr/local/include`, `/usr/include`, and the multiarch include directory when present). Quoted includes search the including file's directory first, then the `-I` list, then the system directories. A not-found include is a located error in every case. The system list lives on `struct config` next to the `-I` list, so no new process-global state is introduced. System headers are resolved but not made parseable by this track.
- Home for the new code: the ordered include-path list and a path-join helper in `src/path.c` / `include/qcc/path.h` (today an empty stub), with the path list carried on the existing unit/preprocessor state rather than a new global; `include/qcc/config.h`'s empty `struct config {}` is the natural carrier if the unit needs one. `src/main.c` grows `-I` parsing and still passes the source file to the compilation unit.
- Variadic representation: a variadic flag on `struct macro` plus a `__VA_ARGS__` parameter binding; `parse_parameters` accepts a trailing `...` and `#define M(...)`; `collect_arguments` merges the trailing arguments with their commas into one argument; the argument-count check enforces "more arguments than named parameters" (6.10.3p4).
- `_Pragma` is recognized in the preprocessing pass (after macro expansion of the surrounding tokens), destringized per 6.10.9, and handed to the existing `#pragma` path, which accepts and ignores it. In a skipped group `_Pragma` tokens are dropped like every other token.
- Constraints: preprocessing behavior outside these three gaps stays frozen; no new process-global state; diagnostics contract unchanged; minimal diffs, no drive-by reformatting; `make -B` after any header or flag change; `tools/run_tests.py` is the only test harness and its existing methods must stay green.
- Oracle: `gcc -std=c99 -pedantic-errors -fsyntax-only`, plus `-E` where preprocessing behavior cannot be observed by syntax-only; zero stdout on every qcc rejection.

---

_Generated by Conductor. Review and edit as needed._
