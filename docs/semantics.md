# Semantics and type checking

`semantics_check(Unit *unit)` in `src/semantics.c` resolves names, checks
declarations and expressions against the LP64 target profile and annotates the
tree for lowering. The contract is:

* every binding gets a stable `binding_id` assigned in declaration order;
* identifiers, symbols and types are attached to AST nodes;
* every node that lowering will convert carries a conversion annotation;
* the first violation is reported as a located diagnostic and the function
  returns a positive status.

See [target.md](target.md) for the profile values and [symbol.md](symbol.md) for
the AST/symbol relationship.

## Check phases

1. `check_items()` walks top-level declarations and function bodies with
   scope/symbol handling (`declare_binding`, `check_decl`), records linkage,
   storage duration, target-resolved sizes/alignments and type ownership.
2. `check_expr()` checks expressions: literals (via `literal.c`), identifiers,
   unary/postfix/binary/conditional/assignment expressions, casts,
   `sizeof`, calls, subscript/member access, initializers and atomic builtins.
3. `check_statement()` checks control flow, conditions, switch cases, return
   values and declarations inside blocks; function labels are collected and
   resolved after all bodies (`resolve_labels()`).
4. Types created during checking are registered with `unit_own_type()` so they
   are freed with the unit. `adopt_*` helpers also adjust parser-created types
   where needed.
5. `validate_decl_tree()` / `validate_stmt_tree()` / `validate_expr_tree()`
   perform a final consistency pass over the annotated tree. Missing or
   inconsistent conversion/operation annotations are internal errors, not user
   type errors.

Constant-expression checks (case labels, array bounds where required, enum
values and similar) use `eval_const_expr()`, which delegates to
`const_eval_int()` with `CONST_STRICT_SHIFTS`.

## Conversion and operation annotations

`include/qcc/ast.h` extends each expression node with:

```c
Type *conv_type;          /* borrowed target type */
Type *op_type;            /* computation/common type for binary/compound/incdec */
unsigned char conv_kind;  /* SEM_CONV_NONE / SEM_CONV_VALUE / SEM_CONV_TRUTH */
```

The checker records what lowering must do:

* `SEM_CONV_VALUE` — convert the node's value to `conv_type`;
* `SEM_CONV_TRUTH` — convert the value to a 0/1 truth value (`pred_int`);
* `op_type` on binary operators, compound assignments and `++`/`--` — the
  promoted/common type in which the operation is computed.

Annotation rules include:

* Usual arithmetic conversions and integer promotions are resolved with
  `type_conv()`/`promote_integer()`. Binary operands are annotated with the
  common operation type; comparisons use the converted common type and yield
  `pred_int`. Shifts promote the left operand and annotate both operands with
  that type; the result has the promoted left type.
* Pointer arithmetic annotates the integer operand/result as `pred_long`
  (`op_type = pred_long`); pointer subtraction also uses `pred_long`.
* Logical `&&`/`||`, `!`, conditions of `if`/`while`/`do`/`for`, and ternary
  conditions use `SEM_CONV_TRUTH`. Ternary value arms and comma's right
  operand are annotated as values; comma's left operand is evaluated for
  side effects only.
* Assignments and initializers annotate the right-hand/value expression with
  the destination type (unless both sides are aggregates or a string array
  initialization is handled specially). Compound assignments compute in a
  promoted/common `op_type` and convert the result back to the left-hand type;
  pointer `+=`/`-=` use `pred_long` and scale by pointee size. Unary/postfix
  `++`/`--` record the promoted or pointer operation type.
* Calls annotate each argument with the prototype parameter type, or with the
  default-argument-promoted type when no prototype applies. Casts annotate
  their operand with the cast target; subscripts annotate the index with its
  promoted integer type; `sizeof` checks its operand expression/type.
* Atomic builtins (`__atomic_*`, `__sync_*`, `atomic_*` forms routed through
  `qcc_atomic`) require integer/pointer value operands, type-check pointer
  arguments and annotate value/order arguments according to the operation.
  `va_arg` is checked specially.

## Initializers and designators

`check_initializer()` walks brace lists with a field cursor for structs/unions
and element type tracking for arrays. Designators (`.member`, `[index]`,
chained designators) are resolved by `apply_initializer_designators()`, which
reports unknown members and designators applied to non-aggregates. Scalar
elements are annotated with the assigned target type (or the first scalar leaf
when initializing an aggregate from a scalar); strings assigned to character
arrays and aggregate-to-aggregate initializers are left for lowering's
aggregate copy.

## Supported checking scope

The checker supports scalar integer and floating types (with `long double`
literal support limited), pointers, arrays, structs/unions, typedefs, enums,
function prototypes and old-style declarations, variadics, aggregate
assignment/pass/return, bitfields, initializer designators, C11 atomics,
thread-local storage, and GNU-compatible attributes and extended inline
assembly syntax. Unsupported
constructs (for example non-constant-only parser array bounds such as VLAs,
unsupported floating forms, constructs outside the documented target profile)
produce located diagnostics rather than reaching lowering.

## Diagnostic details

Name-resolution failures (`undeclared identifier`, `no member named`) append
a `did you mean '...'?` suggestion when a visible binding or aggregate field
is within a small edit distance. Call diagnostics include callee names and
argument counts/indices, and redeclaration/redefinition/conflicting-type
errors emit a `note:` at the previous declaration. Duplicate `case` values,
`default` labels and labels note the earlier occurrence.
