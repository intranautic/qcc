# Remaining Preprocessing Implementation Plan

**Goal:** Compile macro-realistic multi-file C99 programs — function-like macros with `#` and `##`, conditional groups, quoted `#include` with guards, predefined names, and concatenated string literals — to the same checked AST as pass 1, or report a located error.

**Architecture:** Extend translation phase 4 inside the existing scan → preprocess → classify → parse → check pipeline. `src/preprocess.c` becomes a thin driver over focused modules — `directive`, `expand`, `ppexpr`, `include`, `literal` — so every extension below owns its own file. Classification, parsing and checking keep their current interfaces and are not re-opened except where a task says so.

**Tech Stack:** C99, existing hand-written frontend, Make, Python 3 standard library for fixture checks.

**Spec:** [Frontend design](../specs/2026-12-14-frontend-design.md), remaining preprocessing scope; [WG14 N1256](../../n1256.pdf), especially §§5.1.1.2, 6.4, 6.10–6.10.8. Clause numbers below refer to this PDF.

## Global Constraints

- One documented x86-64 Linux LP64 profile; no host `sizeof` for target properties.
- A translation unit owns its source locations, declarations, types, symbols and nodes until destruction, including after scope exit.
- Errors produce `path:line:column: error:` on stderr, nonzero status and no successful tree on stdout. Unsupported constructs are not necessarily invalid C.
- Run `make -B` after header or flag edits. Keep assertions enabled. Never use `make clean` to prepare fixtures.
- Parser and checker interfaces do not change; every extension happens in or below the preprocessing token stream.
- Variadic macros (§6.10.3p1 `...`, `__VA_ARGS__`) remain unsupported and are diagnosed, matching the pass-1 rejection of variadic parameter lists.
- Wide characters/strings and UCNs are diagnosed as unsupported at classification time, never silently converted.
- `#include <...>` (system search) is diagnosed as unsupported this pass; quoted includes resolve relative to the including file's directory only.
- Expansion depth and include depth are capped; both overflows are located errors, not crashes.

## Review Focus

1. Arguments are fully macro-expanded before substitution except as operands of `#` or `##` (§6.10.3.1; §§6.10.3.2–3).
2. A recursive function-macro reference terminates through the hide set (§6.10.3.4).
3. A skipped conditional group neither defines, undefines, nor includes (§6.10.1p6).
4. A diagnostic from an included file names that file and the right line/column.
5. Pasting that would form an invalid preprocessing token is diagnosed at the `##` (§6.10.3.3).
6. String-literal concatenation happens after expansion and joins only plain literals.
7. A valid first definition still cannot hide a malformed second one, now including function-like macros (§6.10.3p2).

---

## File map and evidence

`source` maps logical text to physical positions and now also resolves quoted include paths; `lexer` and `token` retain spellings and, with Task 3, the source a token came from; `preprocess` drives the line loop, `directive` dispatches directives, `expand` substitutes macros, `ppexpr` evaluates conditional expressions, `include` splices headers, `literal` finalizes literals. `unit` owns the result; `main` controls output and status. Each task lists its write scope below.

Use `tools/run_tests.py` as before: `check(src, *, out=(), error=None, mode="ast")` writes `case.c` in a temporary directory. Task 3 extends it with a `files={name: text}` argument that writes auxiliary files next to `case.c` and cleans them up; later tasks use it for multi-header fixtures. All fixture sources end in a newline, appended by `check` if absent.

For every task, `focus NAME` means `make -B && python3 tools/run_tests.py Frontend.test_NAME`. First run against the old behavior and inspect the specified failure, then rerun after implementation. Commit only the listed files. The implementer owns focused checks; the final integrator owns the end-to-end checks.

### Task 1: Function-like macros, stringize and paste

**Files:** Modify `include/qcc/{preprocess,macro,lexer}.h`, `src/{preprocess,macro,lexer}.c`, `tools/run_tests.py`; create `src/expand.c`, `src/directive.c`.

**Interfaces:** Consume the pass-1 scan. Produce `src/directive.c` (directive dispatch: `#define`/`#undef`/null moved verbatim from `preprocess.c`) and `src/expand.c` (the pass-1 `expand_range` moved verbatim, then raised). `Macro` gains `char** params`, `size_t param_count`, and `macro_create_function(name, params, param_count, replacement, count)`; `macro_table_find` result stays borrowed. `preprocess_run(Lexer*)`, `lexer_pp_take` and the diagnostics contract are unchanged. The `pp_dump` probe keeps working as-is.

Implement §6.10.3 end to end: a function-like definition is `name(params)` with no space before `(` (§6.10.3p9 rejects the space as an object definition), parameters are identifiers, duplicates (§6.10.3p6) and `...` are diagnosed. Invocation: collect arguments across logical lines, balanced on `()`; a missing or surplus argument is a located error (§6.10.3p10 allows an empty argument; whitespace-only is empty). Substitution: fully expand each argument before substitution unless the parameter is an operand of `#` or `##` (§6.10.3.1, §§6.10.3.2–3). `#param` stringizes the unexpanded argument spelling with surrounding quotes and inner `"`/`\` escaped (§6.10.3.2). `a ## b` pastes spellings; a paste that is not a valid preprocessing token is a located error at the `##` (§6.10.3.3); `##` between an empty argument and its neighbor deletes the empty side. The result is rescanned with the hide set carried from the invocation point, so `f(f(1))` terminates (§6.10.3.4–5). Redefinition requires the same parameter list and replacement (§6.10.3p2). Add an expansion-depth cap of 512 to the recursive rescanner: crossing it is a located `macro expansion too deep` error, which also closes the pass-1 path where a long chain of distinct macro names could recurse without bound. Expansion location rewriting still reports the use site. `focus fn`: fixtures for argument prescan suppression (`#define G(x) x` `#define S #x` shapes), stringize escaping, paste forming one token, invalid paste diagnosed, recursive invocation terminating, empty arguments, redefinition rules, and the depth cap.

### Task 2: Conditional groups and line control

**Files:** Modify `src/directive.c`, `src/preprocess.c`, `tools/run_tests.py`; create `src/ppexpr.c`.

**Interfaces:** Consume Task 1's dispatch. Produce a conditional-state module inside `directive.c` (`conditional_active()`, `conditional_process(directive)`) consulted by the `preprocess_run` line loop: text lines in a false group are dropped without expansion, while `#if`/`#ifdef`/`#ifndef`/`#elif`/`#else`/`#endif` inside it keep the stack balanced (§6.10.1p6). Produce `src/ppexpr.c`: `int ppexpr_eval(Lexer*, Token** toks, size_t count, long* out)` evaluating a restricted §6.10.1p4 expression after macro-expanding the line with `defined` operands protected: integer constants in decimal/octal/hex with `u`/`U`/`l`/`L` suffixes, `defined X` and `defined(X)`, unary `+ - ~ !`, binary `* / % + - << >> < > <= >= == != & ^ | && ||`, `?:` and parentheses; identifiers evaluate to 0; division by zero, character constants, floating constants and trailing junk are located errors; arithmetic is signed/unsigned `long` and `unsigned long`. An unterminated group is a located error naming the opening `#if` line; `#elif` after `#else` and duplicate `#else` are located errors. `#error` reports its operand spellings as a located error (§6.10.4). `#pragma` is accepted and ignored, including in skipped groups (§6.10.6). `#line digits ["file"]` (§6.10.4) adjusts the reported line number — and, when given, the reported file name — of every later token of the current file; the driver applies the adjustment while copying tokens, after expansion has fixed use-site locations. All predefined macro names (§6.10.8) are rejected as subjects of `#define`/`#undef` with a located error, so Task 3 can register them safely. `focus cond`: true/false branches, nesting, skipped groups leaving macros untouched, `#elif` chains, `defined` both spellings, identifier-to-0, division by zero, unterminated `#if`, `#error`, `#line` shifting a diagnostic, `#pragma` ignored, and a rejected `#define __LINE__`.

### Task 3: Includes and predefined names

**Files:** Modify `include/qcc/{token,lexer,source,unit}.h`, `src/{token,lexer,source,unit}.c`, `src/directive.c`, `src/expand.c`, `tools/run_tests.py`; create `src/include.c`.

**Interfaces:** Consume Task 2's dispatch; the `include` handler registered there. Produce `src/include.c`: `int include_process(Lexer*, Source* includer, const Token* directive, const char* filename)` — resolve `#include "name"` relative to the including file's directory (§6.10.2p2), reject `<...>` with a located `unsupported system include`, diagnose a missing file at the directive, scan the header through the existing `lexer_scan_pp` on a fresh `Source`, preprocess it recursively, and splice its token stream in place of the directive line. The include stack lives on the `Lexer`, is capped at 64 with a located `include nesting too deep` error, and is freed by the existing teardown order (sources outlive borrowers). `Token` gains `Source* origin` — set at scan time, preserved by `macro_token_clone`, never rewritten by use-site location fixing — and every diagnostic path that takes line/column now takes the token's own `Source` (pass-1 callers pass `lexer->pp_source` unchanged, which stays correct for the main file). Produce the §6.10.8 predefined names as dynamic expansions consulted by `expand.c` after the macro table and before treating a name as plain text: `__LINE__` (the decimal expansion-use-site line), `__FILE__` (a string literal of the use-site `Source` path), `__DATE__` `"Mmm dd yyyy"`, `__TIME__` `"hh:mm:ss"` from `time()`, `__STDC__` 1, `__STDC_VERSION__` 199901L, `__STDC_HOSTED__` 1; the values are non-deterministic only for date/time and fixtures assert shape, not value. Extend the harness: `check(src, *, out=(), error=None, mode="ast", files=None)` writes `files` next to `case.c` and removes them with the case directory. `focus inc`: a two-header splice, a guard suppressing double inclusion, a header re-included deliberately, missing file, angled include, depth cap, a diagnostic located inside a header, `__LINE__`/`__FILE__` before and after an include, and macro state flowing through headers.

### Task 4: Literal conversion and concatenation

**Files:** Modify `src/{lexer,unit}.c`, `src/literal.c` (create), `include/qcc/lexer.h`, `tools/run_tests.py`.

**Interfaces:** Consume the expanded stream at classification time. Produce `src/literal.c`: `int literal_convert(Token** toks, size_t count, Source* source)` running inside `lexer_classify` after per-token classification — adjacent `TOKEN_PP_STRING` tokens with only whitespace between them concatenate into the first token's spelling (§5.1.1.2 phase 7, after phase 4, so macro-produced strings concatenate); a concatenation that would involve a wide literal (`L"..."`) is a located `unsupported wide string literal`, and single literals that are wide (`L'a'`), contain a UCN, or carry an unrecognized escape are located `unsupported literal form` errors instead of passing through silently. Character-literal and string escape sequences that pass the supported set stay accepted with their pass-1 spelling-ownership rules; no value folding is added. The parser sees one `TOKEN_PP_STRING` where it previously saw several, which requires no parser change. Newline tokens between string tokens do not block concatenation, matching gcc. `focus lit`: adjacent strings on one line, across lines, produced by a macro expansion, with comments between, wide diagnosed, UCN diagnosed, bad escape diagnosed, and the pass-1 fixtures unchanged.

## Integration gate and remaining scope

Run `./scripts/verify_frontend.sh`, then compare against `gcc -std=c99 -pedantic-errors -fsyntax-only` over every new fixture source and header (accept/reject agreement, plus 0 stdout bytes on rejection), including one multi-header program that uses a function macro, a paste, a conditional, a guard, a predefined name and string concatenation across files.

This is still not full C99 conformance. Remaining, for later plans: variadic macros and `__VA_ARGS__` (§6.10.3p1), angled/system includes, `#pragma` behaviors beyond ignoring, `_Pragma`, spelled-out and digraph operator forms beyond `%:` handling already present, and the paired syntax and semantic extensions (§§6.2–6.9: typedef disambiguation, separate namespaces, complete declarators, aggregates, qualifiers, variably modified types, initializers, calls, conversions, constant expressions and remaining statements). Preserve short-circuit and volatile semantics. IR, analysis, optimization and backend work remain outside these plans.
