# Declarator and Type-Model Raise Implementation Plan

Binding plan for pass 3 of the qcc frontend (deepwork slug
`qcc-checked-frontend`). Continues
`docs/superpowers/plans/2026-12-14-preprocessing.md`; lane reports live in
`.superpowers/sdd/task-{N}-{brief,report}.md`. SDD tasks 9–12, lanes I–L,
dispatched sequentially.

## Goal

The frontend classifies, parses and checks the declarator surface of the
C99 subset: multi-token declaration specifiers with `long long`
materialized on the LP64 target, pointer declarators and storage classes,
`sizeof`, and validated jump statements. Every in-scope program either
gets a typed AST or a located `path:line:column: error:` diagnostic; no
misleading "expected identifier" for declarator shapes this pass owns.

## Architecture

Single-pass parser and checker are preserved. The parser gains a
declaration-specifier sequence reader (one or more specifier keywords
mapped to a `Type*` via the existing target-bound type layer) and a
declarator reader (`*` chains, storage classes). The checker consumes
recorded spec types from the AST instead of re-deriving them from the
token stream (removes the O(n) `declaration_spec` scan). `sizeof` becomes
a keyword and a unary node folded at check time to the target size.
Statement validation (break/continue/switch-case/goto-label) is a
checker-side context pass.

## Tech Stack

C99, no new dependencies. Existing modules only: `src/parser.c`,
`src/semantics.c`, `src/lexer.c`, `src/type.c`, `src/target.c`,
`src/ast.c`, `include/qcc/{parser-internal regions, type.h, ast.h,
lexer.h}` as needed, `tools/run_tests.py`. `gcc -std=c99
-pedantic-errors -fsyntax-only` stays the acceptance oracle.

## Spec

C99 §§6.7.1–6.7.2 (specifier sequences and validation), 6.7.5
(declarators: pointer chains this pass; arrays/function pointers stay
out), 6.2.1+6.2.2 (static/extern linkage, block-scope static duration),
6.7.5.3p15 (prototype vs no-prototype — `has_prototype` bit),
6.5.3.4 (sizeof), 6.5.7 (shift result = promoted left operand),
6.8.1/6.8.4/6.8.6 (labels, switch/case, break/continue), 6.4.4.1
(integer constant types incl. `long long` candidates and suffixes on the
LP64 profile in `docs/target.md` — `TARGET_TYPE_LLONG/ULLONG` rows
already exist in `src/target.c`).

## Global Constraints

- Diagnostics contract unchanged: `path:line:column: error:` on stderr,
  nonzero exit, zero stdout on failure; first diagnostic wins.
- Constructs that stay out of this pass (qualifiers `const/volatile/
  restrict`, arrays, function pointers, typedef, aggregates, enums,
  initializers beyond the existing single-assignment form) are rejected
  with an explicit located "unsupported declarator"-style message —
  never a misleading "expected identifier".
- LP64 profile via `type_bind_target` unchanged; `long` and `long long`
  are distinct ranks/sizes rows in the existing profile.
- Parser/checker interfaces keep their single-pass shape; no token
  backtracking beyond the existing `parser_peek` lookahead.
- Preprocessing behavior is frozen (pass 2 closed); regressions fail the
  gate.
- `sizeof` becomes a reserved keyword: `int sizeof;` must be rejected.
- Full-check mode must accept suffixed integer constants (`1L`, `199901L`,
  `0u`, `1ULL`) with their target types — fixing the parked
  `__STDC_VERSION__`-in-expression rejection.

## Review Focus

1. Specifier sequence validation: valid combos accept (`long long`,
  `unsigned int`, `signed char`, `unsigned long long`); invalid combos
  (`long char`, `int void`) give located errors; value preservation of
  `sign`/kind.
2. `type_iseq` after `has_prototype`: `int f(); int f(int);` accepts;
  `int f(int); int f();` still rejects as conflicting; variadic stays
  rejected at parse.
3. Pointer declarators: `char *x`, `char **x`, pointer params
  (`int f(char *s)`), pointer-to-pointer assignment compatibility;
  `*` on non-declarator positions still parses as multiplication.
4. `sizeof` on types and expressions folds to the target size with
  `unsigned long` type; `sizeof sizeof` rejects like gcc; shift result
  type = promoted left operand.
5. Statement validation: break/continue outside loops reject;
  duplicate/missing goto labels reject; case outside switch rejects;
  non-constant case rejects; fallthrough/still-valid programs unchanged.
6. Spec-token recording removes the `declaration_spec` O(n) scan —
  declaration nodes carry their spec type; no behavior change otherwise.
7. Ownership: any new node fields (spec type, storage class, has_prototype
  via function types) are unit-owned or borrowed per the existing model;
  no new process-global state.

## File map and evidence

`focus NAME` below means: `make -B && python3 tools/run_tests.py
Frontend.test_NAME` from the repo root; all ten existing test methods
must stay green after every task. New fixtures probe exact outputs first
(harness `check(src, mode=..., out=..., error=..., files=...)`).

### Task 9 — Lane I — Multi-token specifiers and `long long`

Files: modify `src/parser.c`, `include/qcc/type.h`, `src/type.c`,
`src/semantics.c`, `tools/run_tests.py`.

- `parse_decl_spec` reads a sequence: while the next token is a
  declaration-specifier keyword, take it; validate the combination
  (duplicate `long` allowed twice max per 6.7.2, others duplicate =
  error; `void` only alone; `signed`+`unsigned` = error; float/double
  never combine with integer specifiers); map to a `Type*` through the
  type layer: add `TYPE_LLONG` kind + `pred_llong`, bind size/align/rank
  from the existing `TARGET_TYPE_LLONG/ULLONG` profile rows.
- Checker constant fitting: integer constant candidates on LP64 become
  `{int, long, long long}` (+ unsigned variants; suffix rules per
  6.4.4.1p5); `9223372036854775807` accepts as long long; larger
  decimal rejects with the accurate "does not fit any integer type of
  this target"; suffixed constants accepted in full-check expressions
  with their types.
- `declaration_spec` consumes recorded spec types where available
  (parser records the derived `Type*` on the decl node in this task's
  minimal form: extend nodes with a borrowed-type pointer; the full
  removal of the O(n) scan lands in Task 12 once all declarator shapes
  record it).
- Commit: "Classify multi-token specifiers and long long constants".
- focus `spec`.

### Task 10 — Lane J — Pointer declarators and storage classes

Files: modify `src/parser.c`, `include/qcc/type.h`, `src/type.c`,
`src/semantics.c`, `tools/run_tests.py`.

- Declarator reading: `*` chains between specifiers and name (direct
  `type_ptrto` composition, pointer-to-pointer via existing `ty_ptr`);
  pointer parameters and pointer returns in prototypes and definitions;
  `int *f(void)` parses as function returning pointer.
- Storage classes: `static`/`extern` at file scope and block scope;
  `static` functions; linkage/duration annotated on symbols (external
  linkage only for non-static, static duration for static objects);
  redeclaration rules per 6.2.2 (tentative + static merge; extern after
  static keeps internal linkage).
- Function-type model gains a `has_prototype` bit: `int f();` (no
  prototype) and `int f(void);`/`int f(int);` (prototypes) are distinct;
  `type_iseq` compares the bit; `int f(); int f(int);` now accepts
  (6.7.5.3p15); conflicting prototypes still reject.
- Stays out with located "unsupported declarator" wording: qualifiers,
  arrays, function pointers, parenthesized declarators beyond the
  pointer chain.
- Commit: "Parse pointer declarators and storage classes".
- focus `decl`.

### Task 11 — Lane K — `sizeof` and shift typing

Files: modify `src/lexer.c`, `src/parser.c`, `include/qcc/ast.h`,
`src/ast.c`, `src/semantics.c`, `tools/run_tests.py`.

- `sizeof` added to the keyword table (classify path); `int sizeof;`
  rejects.
- Unary expression parses `sizeof (type-name)` and `sizeof expr` (unary
  binding per 6.5.3); `NODE_SIZEOF` node with operand type or
  expression; checker folds to the target size constant with
  `unsigned long` type; `sizeof(char)` = 1, `sizeof(long long)` = 8,
  `sizeof(int *)` = 8; `sizeof sizeof 1` and `sizeof(void)` reject like
  gcc; sizeof of unsupported type forms gives the located unsupported
  message.
- `check_binary` shift typing: result = integer-promoted left operand
  type (6.5.7p3), not `type_conv` of both.
- Commit: "Type sizeof expressions and shift operands".
- focus `sizeof`.

### Task 12 — Lane L — Statement validation and spec recording

Files: modify `src/parser.c`, `src/semantics.c`, `include/qcc/ast.h`,
`src/ast.c`, `include/qcc/preprocess.h`, `src/directive.c`,
`src/preprocess.c`, `tools/run_tests.py`.

- Checker context pass: break/continue require an enclosing iteration
  statement; `case`/`default` require an enclosing switch; duplicate
  case constants reject; case operands must be integer constant
  expressions; goto labels recorded and resolved at unit end (undefined
  label and duplicate label reject); labels on ordinary statements
  accepted.
- All declaration paths now record the spec `Type*` on the node;
  `declaration_spec`'s token-stream scan is removed (O(n) fix); local
  extern prototypes from Lanes F/G (`ppexpr_eval` in `directive.c`,
  `conditional_*` in `preprocess.c`) move to `include/qcc/preprocess.h`
  (or a new `include/qcc/ppexpr.h`) so cross-TU signatures are checked.
- Dump cosmetics as they fall out cheap: null statement no longer opens
  a scope block; DO dumps body before condition. `int f(void, int)`
  wording fix if trivial.
- Commit: "Validate jump statements and record declaration specifiers".
- focus `stmts`.

## Integration gate and remaining scope

After Task 12: `./scripts/verify_frontend.sh` green; gcc comparison
(`gcc -std=c99 -pedantic-errors -fsyntax-only`) over every new fixture
of the four families — accept/reject agreement, zero stdout on
rejection — plus one integration program using `unsigned long long`
constants, a pointer parameter with a static file-scope object, `sizeof`
in a shift, and a labeled loop with break/continue, checked against
both qcc and gcc. Fresh ASAN+UBSAN build sweep over the repro corpus.
Oracle end-of-pass gate (attempt 1 of 3) to the standing oracle session.

Remaining scope (later passes): qualifiers, arrays, function pointers,
typedef, aggregates/enums, full initializers, conversions beyond
integer/pointer assignment, constant-expression generalization,
remaining preprocessor items (variadic macros/`__VA_ARGS__`, angled
includes, `_Pragma`), IR/analysis/backend.
