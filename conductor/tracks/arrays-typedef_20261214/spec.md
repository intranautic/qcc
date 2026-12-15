# Specification: Arrays and Typedef

**Track ID:** arrays-typedef_20261214
**Type:** Feature
**Created:** 2026-12-14
**Status:** Draft

## Summary

Raise the frontend so that array declarators (including multi-dimensional
ones), subscript typing with array-to-pointer decay, `sizeof` on arrays and
`typedef` declarations and names are parsed and checked into a typed AST,
replacing today's located "unsupported" rejections.

## Context

Current state, verified in the repository:

- `parse_decl_spec` in `src/parser.c` reads a single type-specifier token;
  the declarator reader for pointer chains and storage classes is being added
  by `declarator-raise_20261214`.
- `parse_postfix_expression` already builds `NODE_SUBSCRIPT` for `a[i]`
  (`src/parser.c`), but the checker rejects it as unsupported.
- `NODE_ARRAY` exists in `src/ast.c` (dump and destroy) and is never
  constructed by the parser.
- `type_array(Type*, int length)`, `type_ptrto` and `type_iseq` (array-aware)
  already exist in `src/type.c`; there is no array predicate yet.
- `scope->typeref` in `src/symbol.c` already maps the built-in type names
  (`void`, `_Bool`, `char`, `short`, `int`, `long`, `float`, `double`)
  through a static `scope_typedef`; `include/qcc/symbol.h` exposes no public
  typedef install or lookup.
- `KWRD_TYPEDEF` exists in the keyword table.

Product context: `ir-ssa_20261214` lists arrays and typedef among the
constructs its lowering rejects. This track removes that frontend limitation
so that ordinary programs can reach IR lowering.

## User Story

As a compiler developer, I want array declarators, subscript typing and
typedef in the checked AST so that IR lowering can handle real programs
instead of rejecting them.

## Acceptance Criteria

- [ ] Array declarators are parsed and typed: `int a[10];`, `int a[2][3];`,
      arrays of pointers and pointers to arrays as far as the declarator
      reader allows, arrays of every integer type including `long long`, and
      array parameters adjusted to pointer (6.7.5.3p7). The bound must be an
      integer constant expression; zero or negative bounds are rejected with a
      located diagnostic.
- [ ] Subscript typing: `a[i]` on an array or pointer yields the element
      type; the index must have integer type; a non-pointer, non-array operand
      is rejected with a located diagnostic.
- [ ] Array-to-pointer decay (6.3.2.1p3) applies wherever an array appears as
      an operand, so `a` behaves as `&a[0]` in assignments, arguments and
      subscripts; the `sizeof` operand is excluded.
- [ ] `sizeof` on an array yields element count times element size, and on a
      subscripted element the element size, using the `sizeof` support from
      the declarator raise.
- [ ] Typedef declarations work at file and block scope: `typedef int T;`,
      `typedef T *PT;`, `typedef int A[4];`. Typedef names are usable as
      declaration specifiers in declarations, parameters, casts and
      `sizeof (T)`.
- [ ] Typedef redeclaration follows 6.7p3: redefining a typedef name with a
      compatible type in the same scope is accepted, with an incompatible type
      it is rejected; an inner scope may shadow an outer typedef name.
- [ ] An identifier that names a typedef in the current scope is treated as a
      type specifier, while the same identifier shadowed by an object
      declaration is not.
- [ ] Every in-scope program yields a typed AST or a located
      `path:line:column: error:`; nothing is accepted silently or rejected
      with a misleading "expected identifier". The first-diagnostic-wins
      contract is unchanged.
- [ ] Out-of-scope constructs are still rejected with explicit located
      wording: variable-length arrays, incomplete arrays (except the adjusted
      parameter form), function pointers and typedefs of function types,
      qualifiers, flexible array members, aggregates and enums, and
      initializers beyond the existing single-assignment form.
- [ ] gcc agrees with qcc on every fixture of this track:
      `gcc -std=c99 -pedantic-errors -fsyntax-only` accepts and rejects the
      same programs; qcc rejections produce zero stdout and a nonzero exit.
- [ ] New tests in `tools/run_tests.py` cover each criterion; all existing
      test methods stay green; `make -B`, `make tests` and the `./qcc test.c`
      smoke output are unchanged.
- [ ] The typed AST records what IR lowering needs (element type, length and
      the resolved type on declaration nodes) so that lowering consumes it
      without re-deriving types.

## Dependencies

- Blocking: `declarator-raise_20261214` — the declarator reader with pointer
  chains and storage classes, `has_prototype`, `sizeof` folding and recorded
  spec types on declaration nodes. This track starts only after that track
  completes.
- Existing code: `src/parser.c` (`parse_decl_spec`, declarator reader,
  `parse_postfix_expression`), `src/semantics.c`, `src/type.c` and
  `include/qcc/type.h` (`type_array`, `type_ptrto`, `type_iseq`),
  `src/symbol.c` and `include/qcc/symbol.h` (`scope->typeref`, static
  `scope_typedef`), `include/qcc/ast.h` and `src/ast.c` (`NODE_ARRAY`,
  `NODE_SUBSCRIPT`), `src/keyword.c` (`KWRD_TYPEDEF`), `tools/run_tests.py`,
  `scripts/verify_frontend.sh`.
- Unblocks: `ir-ssa_20261214`, whose reject list names arrays and typedef.

## Out of Scope

- IR lowering of arrays and typedefs; that belongs to `ir-ssa_20261214`.
- Aggregates (struct, union) and enums.
- Variable-length arrays and incomplete array types beyond the adjusted
  parameter form.
- Function pointers and typedefs of function types; type qualifiers.
- Flexible array members; array and string-literal initializers beyond what
  exists today.
- Pointer arithmetic beyond subscript and decay; general constant
  expressions.
- QBE emission, optimization passes, the x86 stubs.

## Technical Notes

- Chosen approach: extend the declarator reader with array suffixes composed
  onto the existing type layer; apply array-to-pointer decay at check time;
  resolve typedef names through the symbol table's per-scope `typeref` map.
- `type_array` already computes size and alignment; this track adds an array
  predicate and whatever incomplete-array representation it needs without
  changing existing predicates.
- `scope->typeref` already stores the built-in type names. A public install
  and lookup API in `include/qcc/symbol.h` is needed so the parser and checker
  can resolve and record typedef names, using exact-key lookup.
- The parser decides whether an identifier is a typedef name by scope lookup
  rather than by a spelling table.
- The single-pass parser and checker shape is preserved: no backtracking
  beyond `parser_peek`, no new process-global state, LP64 binding through
  `type_bind_target` unchanged.
- gcc is the oracle: `gcc -std=c99 -pedantic-errors -fsyntax-only`.
- Minimal diffs, no drive-by reformatting; `make -B` after header or flag
  changes; assertions stay enabled.
- Lanes that share `src/parser.c`, `src/semantics.c`, `src/type.c`,
  `include/qcc/type.h`, `include/qcc/symbol.h` or `tools/run_tests.py` must
  run sequentially.

---

_Generated by Conductor. Review and edit as needed._
