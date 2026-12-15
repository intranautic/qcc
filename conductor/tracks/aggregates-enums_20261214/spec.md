# Specification: Aggregates and Enums

**Track ID:** aggregates-enums_20261214
**Type:** Feature
**Created:** 2026-12-14
**Status:** Draft

## Summary

Add `struct`, `union` and `enum` declarations to the frontend: tagged
aggregate types with an ordered member table and target layout, `.` and `->`
member access typing, and enumerators usable as integer constants. Today these
constructs are either unparsed or rejected with located "unsupported" wording.

## Context

The product goal is a small, fully owned C99 toolchain whose phases are each
verified by their own tests. The frontend (lexer, preprocessor, parser,
semantics, types) is implemented; `declarator-raise_20261214` is adding
pointer declarators, storage classes, `sizeof` and statement validation, and
`arrays-typedef_20261214` is adding array declarators, subscript typing and
typedef names. `ir-ssa_20261214` lowers the checked AST to a QBE-shaped IR and
currently lists aggregates and enums among the constructs it rejects.

Verified current state (branch `frontend-slice`):

- `include/qcc/ast.h` declares `NODE_STRUCT`, `NODE_UNION`, `NODE_ENUM` and
  `NODE_ACCESS`; `Node.access` carries `op`, `object` and `member`. The parser
  already builds `NODE_ACCESS` for `.` and `->` in
  `parse_postfix_expression`, and `src/ast.c` dumps the member spelling and
  destroys the object child. `NODE_STRUCT`, `NODE_UNION` and `NODE_ENUM` have
  a kind name but no dump or destroy case.
- `src/semantics.c` rejects `NODE_ACCESS` with
  "unsupported member access: this slice checks int declarations and
  expressions only (unsupported is not invalid C)", alongside the same wording
  for subscript, `sizeof`, calls and casts.
- `include/qcc/type.h` has `TYPE_STRUCT`, `TYPE_UNION` and `TYPE_ENUM` kinds, a
  `ty_comp` member (`is_packed`, `is_flexible`, `is_anon`, `Field* fields`), a
  `struct field` with `type`, `name`, `index`, `align`, `offset`, a `bitfield`
  sub-struct and `next`, and a `type_struct(void)` constructor. There is no
  union or enum constructor and no field-append helper; `src/type.c` does not
  touch `Field` at all.
- `include/qcc/keyword.h` and `src/keyword.c` already classify `struct`,
  `union` and `enum` as `KWRD_STRUCT`, `KWRD_UNION` and `KWRD_ENUM`, but
  `src/parser.c` has no handling for them: `parse_decl_spec` reads a single
  type-specifier token.
- `include/qcc/symbol.h` gives the symbol table a dedicated `Scope* tag`
  ("struct/union/enum tag or file scope") next to the global and current
  scopes; each `struct scope` has `lookup`, `typeref`, `upref` and `subscope`.

## User Story

As a compiler developer, I want struct, union and enum declarations plus member
access typed in the checked AST so that IR lowering can handle real programs
instead of rejecting them.

## Acceptance Criteria

- [ ] `struct` and `union` declarations parse and type-check with a tag, an
      ordered member list and member types drawn from scalars, pointers,
      arrays, typedef names and nested aggregates; forward declarations
      (`struct S;`) parse and can be completed later in the same scope.
- [ ] Each aggregate type carries a member table (name, type, offset) and a
      size and alignment taken from the bound target profile, never from the
      host compiler.
- [ ] `a.m` and `p->m` yield the member type by member lookup; unknown
      members, a non-aggregate operand for `.` and a non-pointer-to-aggregate
      operand for `->` are rejected with located diagnostics.
- [ ] `enum` declarations parse with implicit and explicit enumerator values
      (6.7.2.2); enumerators are integer constants usable wherever a constant
      expression is required, and duplicate enumerator names in one scope are
      rejected.
- [ ] Tag scoping and redeclaration follow 6.7.2.3: a tag is declared in the
      current scope, redefinition in the same scope is rejected, a forward
      declaration may be completed once, inner scopes may shadow an outer tag,
      and tags live in a namespace separate from ordinary identifiers.
- [ ] `sizeof` on an aggregate and on a member yields the target layout size;
      an incomplete type is rejected where a complete type is required.
- [ ] Every in-scope program yields a typed AST or a located
      `path:line:column: error:` diagnostic (first diagnostic wins); rejections
      print nothing on stdout and exit nonzero.
- [ ] Out-of-scope shapes are rejected with explicit located wording that says
      they are unsupported rather than invalid: bitfields, flexible array
      members, anonymous struct and union members, brace and designated
      initializers for aggregates, by-value aggregate assignment, passing and
      returning, qualified members, `_Static_assert` and `offsetof`.
- [ ] gcc (`gcc -std=c99 -pedantic-errors -fsyntax-only`) accepts and rejects
      exactly the same fixtures as qcc.
- [ ] New test methods in `tools/run_tests.py` cover aggregates and enums;
      every existing test method and the `./qcc test.c` smoke output are
      unchanged.
- [ ] The AST and types record what lowering needs: member table with offsets,
      aggregate size and alignment, and enumerator constant values with their
      types.

## Dependencies

- Blocking: `declarator-raise_20261214` (pointer declarators, storage classes,
  `has_prototype`, `sizeof` folding, recorded spec types) and
  `arrays-typedef_20261214` (array declarators, subscript typing, typedef
  names). This track starts after both land, so members may use arrays and
  typedef names.
- Existing code: `src/parser.c`, `src/semantics.c`, `src/type.c`,
  `src/symbol.c`, `src/ast.c`, `src/keyword.c`, `include/qcc/ast.h`,
  `include/qcc/type.h`, `include/qcc/symbol.h`, `include/qcc/keyword.h`,
  `tools/run_tests.py`.
- Unblocks: `ir-ssa_20261214`, whose reject list narrows once aggregates and
  enums are typed.

## Out of Scope

- IR lowering of aggregates and enums (belongs to `ir-ssa_20261214`).
- By-value aggregate copies: assignment, passing as arguments and returning.
- Bitfields, flexible array members and anonymous struct or union members.
- Brace and designated initializers for aggregates.
- Qualified members and any qualifier support.
- `_Static_assert`, `offsetof`, `_Complex` and `_Imaginary`.
- Completeness rules beyond forward declaration and later completion in the
  same scope (no cross-scope tag completion, no incomplete-type punning).

## Technical Notes

- Resolve tags through the existing `Symtab.tag` scope; keep the ordinary
  identifier namespace separate. No new process-global state.
- Build aggregate types on the existing layer: `TYPE_STRUCT`, `TYPE_UNION`,
  `TYPE_ENUM`, `ty_comp` and `struct field` already exist; add the missing
  union and enum constructors and a field-append helper rather than a parallel
  representation. Layout (size, alignment, member offsets) comes from the
  target profile bound by `type_bind_target`.
- `struct field` already carries `bitfield` and `index` members; leave them
  zero and unused for now.
- The parser already produces `NODE_ACCESS`; the checker gains member lookup
  typing, and `src/ast.c` gains dump and destroy cases for the aggregate and
  enum nodes it will now construct.
- Enumerators have type `int`; the enum type itself is an integer type chosen
  from the target profile and documented in the track.
- Preserve the single-pass parser and checker shape (no backtracking beyond
  `parser_peek`) and the diagnostics contract: first diagnostic wins, located
  `path:line:column: error:`, zero stdout on failure.
- gcc `-std=c99 -pedantic-errors -fsyntax-only` is the accept/reject oracle.
- Minimal diffs, no drive-by reformatting; run `make -B` after any header or
  build-flag change; keep assertions enabled.
- Tasks share `src/parser.c`, `src/semantics.c`, `src/type.c`, `src/ast.c` and
  `tools/run_tests.py`, so they run sequentially.

---

_Generated by Conductor. Review and edit as needed._
