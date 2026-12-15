# Specification: Expression Completeness for Lowering

**Track ID:** expr-completeness_20261214
**Type:** Feature
**Created:** 2026-12-14
**Status:** Draft

## Summary

Close the expression-level gaps that still make the checked AST unusable for IR
lowering and end-to-end compilation: function call expressions, the unary
pointer operators `&` and `*`, type casts in expression position and ordinary
character constants. Each is currently rejected with a located "unsupported ..."
diagnostic even though the declarator surface they build on is implemented.

## Context

The declarator and type-model raise (`declarator-raise_20261214`, commits
`384f2c9`, `16f43dd`, `3470f0c`, `370b8e4`) landed multi-token specifiers with
`long long`, pointer declarators and storage classes with the `has_prototype`
composite, `sizeof` and shift typing, statement validation and recorded spec
`Type*` on AST nodes. A probe at `370b8e4` against
`gcc -std=c99 -pedantic-errors -fsyntax-only` shows the checker still rejects:

- function calls - `unsupported function call: this slice checks int
  declarations and expressions only`
- unary `&` and unary `*` - `unsupported unary operator '&'` / `'*'`
- casts in expression position - the parser emits `expected expression`
- character constants - `unsupported character constant`
- string literals - `unsupported string literal` (owned by
  `arrays-typedef_20261214`, which introduces array types and decay)
- array declarators and subscript - owned by `arrays-typedef_20261214`
- member access - owned by `aggregates-enums_20261214`

Already accepted and agreeing with gcc: compound assignment, prefix and postfix
`++`/`--`, unary `-`, `!`, `~`, the ternary operator, the comma operator,
logical, bitwise, shift and multiplicative operators, `sizeof expr` and
parenthesized expressions.

`ir-ssa_20261214` assumes the checked AST contains prototyped functions and
calls and pointer values; `e2e-pipeline_20261214` cannot compile any real
program without calls and pointer expressions. This track closes that gap
before either track reaches the phases that need it.

## User Story

As a compiler developer, I want function calls, pointer address-of and
dereference, casts and character constants typed in the checked AST so that IR
lowering and the end-to-end driver can consume real programs instead of
rejecting them.

## Acceptance Criteria

- [ ] Function call expressions type-check against a prior declaration:
      argument count and assignability are validated for prototyped functions,
      the return type propagates into the enclosing expression, recursion
      works, and calls are accepted both as statements and inside expressions.
- [ ] Calling an undeclared function is a located diagnostic with zero stdout
      and a positive exit status, matching `gcc -std=c99 -pedantic-errors`.
- [ ] Unary `&` yields a pointer to the operand type for lvalue operands and
      rejects non-lvalues; `&` applied to a function designator is rejected as
      unsupported (function pointers are out of scope).
- [ ] Unary `*` yields the pointee type as an lvalue, supports chained
      dereference, allows assignment and reads through a pointer, and rejects
      non-pointer operands.
- [ ] Type casts in expression position parse and type: integer to integer,
      pointer to pointer, the null pointer constant to pointer, and `(void)`
      casts; casts to or from aggregates, function types and anything outside
      the supported subset are rejected with located "unsupported cast"
      wording.
- [ ] Ordinary character constants have type `int` with the encoded value,
      including the standard escapes; wide and UTF-prefixed character
      constants are rejected as unsupported.
- [ ] The diagnostics contract is unchanged: first diagnostic wins, one
      `path:line:column: error: <message>` line on stderr, zero stdout and a
      positive exit on rejection, and never "expected identifier" for an
      out-of-pass construct.
- [ ] Every new fixture agrees with `gcc -std=c99 -pedantic-errors
      -fsyntax-only` on accept/reject, with zero stdout on every qcc rejection.
- [ ] New test methods in `tools/run_tests.py` cover the new expressions; all
      existing methods stay green and the `./qcc test.c` smoke output is
      byte-identical.
- [ ] The checked AST records the callee's function type and return type, the
      pointer types produced by `&` and `*`, the cast target type and the
      character-constant type, so lowering never re-derives them.
- [ ] An ASAN+UBSAN build runs the new fixtures clean.

## Dependencies

- `declarator-raise_20261214` must be complete: pointer types, storage
  classes, `has_prototype`, `sizeof`, statement validation and recorded spec
  types are the substrate for every expression in this track.
- Existing modules: `src/parser.c`, `src/semantics.c`, `include/qcc/ast.h`,
  `src/ast.c`, `include/qcc/type.h`, `src/type.c`, `src/symbol.c`,
  `tools/run_tests.py`.
- Shares files with `arrays-typedef_20261214` and `aggregates-enums_20261214`,
  so it runs before them.
- Unblocks the call, pointer and cast lowering in `ir-ssa_20261214` and the
  compilation of real programs in `e2e-pipeline_20261214`.

## Out of Scope

- String literals, array declarators, array-to-pointer decay and subscript
  typing - owned by `arrays-typedef_20261214`.
- Struct, union and enum declarations and member access - owned by
  `aggregates-enums_20261214`.
- Function pointers, variadic calls, by-value aggregate arguments and returns,
  compound literals, designated initializers, qualifiers, floating point,
  `_Bool` conversions beyond the existing integer rules, `__func__`,
  `offsetof`, `_Static_assert`.
- IR lowering, optimization, code generation and driver behavior.

## Technical Notes

- Parser: `parse_unary_expression` already handles `sizeof` with a
  `( type-name )` lookahead through `tok_starts_declaration` and
  `parse_decl_spec`; the cast path must reuse that type-name reader while
  keeping parenthesized expressions working, and must keep `*` and `&` in
  expression position distinct from multiplication and bitwise-and.
- Checker: `&` and `*` use `type_ptrto` / `type_ptrfrom` and the existing
  pointer compatibility rule (exact `type_iseq` on pointer chains, no `void *`
  special case); lvalue tracking is limited to identifiers and dereferences.
- Calls: the callee must resolve to a declared function; prototyped functions
  check argument count and assignability against `param_types`, and the result
  type is the function's return type. A `void` call used as a value is a
  located error.
- Casts: pointer-to-pointer casts are allowed between any pointer types;
  integer-to-pointer is allowed only for the null pointer constant; everything
  else outside the subset rejects with located "unsupported cast" wording.
- Character constants are `int`-typed `NODE_CONST` nodes carrying the encoded
  value; escapes are decoded by the lexer and verified by fixtures.
- Constraints: no new process-global state, assertions kept, minimal diffs,
  `make -B` after header changes, one Conventional Commit per task, sequential
  tasks on the shared parser/checker files, and no fuzzing harness.

---

_Generated by Conductor. Review and edit as needed._
