# Track: Expression Completeness for Lowering

**ID:** expr-completeness_20261214
**Status:** Pending

Function calls, unary `&` and `*`, casts in expression position and character
constants typed in the checked AST, so IR lowering and the end-to-end driver can
consume real programs.

## Documents

- [Specification](./spec.md)
- [Implementation Plan](./plan.md)

## Progress

- Phases: 0/4 complete
- Tasks: 0/10 complete

## Blocked On

- `declarator-raise_20261214` must be complete (pointer types, storage classes,
  `has_prototype`, `sizeof`, statement validation, recorded spec types).

## Quick Links

- [Back to Tracks](../../tracks.md)
- [Product Context](../../product.md)
- [Tech Stack](../../tech-stack.md)
