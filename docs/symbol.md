# Symbols and AST annotations

The parser builds AST nodes (`include/qcc/ast.h`) while maintaining scopes in
the unit's symbol table (`symbol.c`). `semantics_check()` re-resolves and
binds declarations, assigns stable `binding_id`s in declaration order and
annotates every expression with its checked type and conversion contract.

## Example

```
C:
  int x = 3 + y;

AST/semantics:
AssignExpr / object initialization:
  left:
    symbol:
      ident: x;
      scope: -> scope in symtab;
      type: int;
      binding_id: <declaration-order id>;
  right:
    BinaryExpr:
      op: add
      type: int;
      op_type: int;                 /* computation/common type */
      conv_kind: SEM_CONV_VALUE;    /* result conversion */
      conv_type: int;
      left:
        Const: 3                    /* typed int literal */
      right:
        symbol:
          ident: y;
          scope: -> scope in symtab;
          type: int;
          conv_kind: SEM_CONV_VALUE;
          conv_type: int;
```

## Semantics fields on nodes

* `type` — checked C type (borrowed from builtin predicate types or
  unit-owned derived types).
* `symbol` / `binding_id` — resolved declaration and stable binding identifier.
* `sem_op` — canonical operator name (`add`, `inc`, `assign`, `qcc_atomic`,
  etc.) used by lowering.
* `sem_flags` — `SEM_LVALUE`, `SEM_PARAMETER` and related flags.
* `conv_kind` / `conv_type` — `SEM_CONV_NONE`, `SEM_CONV_VALUE` (convert value
  to `conv_type`) or `SEM_CONV_TRUTH` (convert to 0/1 truth value).
* `op_type` — computation/common type for binary operators, compound
  assignments and increment/decrement nodes.

These annotations are validated by the checker's post-check pass and consumed
by lowering as an exact contract. See [semantics.md](semantics.md) and
[lowering.md](lowering.md).
