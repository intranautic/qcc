# AST lowering and the low-level IR

`lower_unit(Unit *unit, IrModule **out)` in `src/lower.c` translates the
checked AST into `IrModule` defined in `include/qcc/llir.h` and implemented by
`src/llir.c`.

## LLIR model

An `IrModule` contains a linked list of functions and data objects:

* **Types** — `IR_W` (32-bit word), `IR_L` (64-bit integer), `IR_PTR`
  (pointer), `IR_S` (single), `IR_D` (double), plus `IR_VOID`/`IR_INVALID`.
* **Values** — `IrValue` is an immediate, a typed virtual temporary, or a
  global symbol (with a TLS flag). Temporaries are numbered and typed per
  function (`ir_temp`).
* **Instructions** — arithmetic (`IR_ADD`..`IR_SAR`), comparisons including
  signed/unsigned variants, conversions (`IR_EXT`/`IR_EXTU`, `IR_TRUNC`,
  `IR_FEXT`/`IR_FTRUNC`, `IR_F2I`/`IR_F2UI`, `IR_I2F`/`IR_I2FUI`), memory
  (`IR_ALLOC`, `IR_LOAD`, `IR_STORE` with byte width), calls (direct/indirect,
  fixed/variadic), `IR_PHI`, `IR_VASTART`/`IR_VAEND`/`IR_VAARG`, and
  terminators (`IR_RET`, `IR_JMP`, `IR_JNZ`).
* **Data** — scalars, byte blobs, strings, explicit alignment, exported flag,
  thread-local flag and symbol patches with addends (`IrDataPatch`).

`llir.c` provides builders, mutation helpers (`ir_replace_uses`,
`ir_replace_inst`, `ir_fold_jnz`, `ir_split_block`, `ir_split_edge`,
`ir_merge_blocks`, `ir_erase_inst`, `ir_block_remove`, phi argument edits),
`ir_materialize_phi_globals`, module pruning, dumping and destruction.

## Lowering contract

Lowering consumes the semantics annotations described in
[semantics.md](semantics.md) instead of recomputing C conversion rules:

* `lower_value()` requires `SEM_CONV_VALUE` with a `conv_type`;
* `lower_truth()` requires `SEM_CONV_TRUTH` with a `conv_type`;
* binary/compound assignment/increment lowering reads `node->op_type` for the
  computation type and chooses unsigned div/rem/shift forms from it;
* compound assignments and `++`/`--` convert the old value to `op_type`,
  operate there, then convert back to the left-hand type (pointer forms scale
  by pointee size via `pred_long`);
* call arguments, casts, subscripts, ternary arms, comma's right operand and
  atomic operands/orders arrive already converted or annotated.

A missing annotation is reported as an internal lowering error rather than
silently miscompiling.

## Functions and locals

Automatic locals with storage are represented by `IR_ALLOC` slots and typed
load/store instructions; `collect_locals()` finds declarations before body
lowering. Block-scope static/thread-local locals are emitted as named `IrData`
objects (matching the checker's storage/linkage classification) rather than
stack slots. Scopes map identifiers to slots/global symbols. Control flow lowers
to explicit basic blocks and jumps (`new_block`, `emit_jmp`), including labels
and `goto`, short-circuit logic, ternaries, loops, `switch`/`case` jumps, and
returns. `break`/`continue` target stacks handle nested statements.

Strings and wide strings are decoded with `literal_decode_string()` and added
to module data. Static initializers are serialized into little-endian bytes,
string blobs and relocation patches; static constant folding uses
`const_eval_int()`/`const_eval_double()` from `literal.c` with permissive flags
(`CONST_ALLOW_CASTS | CONST_ALLOW_COMMA | CONST_LC_SHORT |
CONST_TERNARY_SHORT | CONST_ALLOW_FLOAT`) because the checker already
validated the source expression. Local initializers copy aggregate/string data
or store converted scalars.

## Calls, variadics, atomics and TLS

* Direct/indirect calls carry typed arguments and a variadic marker; prototype
  parameters and default promotions were resolved by semantics.
* `va_start`/`va_end`/`va_arg` lower to the IR variadic instructions.
* C11 `_Atomic` accesses and `__atomic_*`/`__sync_*` builtins lower to
  width-aware memory operations. Simple RMW forms use direct operations; forms
  that need read-modify-write loops or a different computation type use a
  compare-exchange loop (`lower_atomic_cas_rmw`), converting operands to/from
  the operation type. Out-of-line helpers are called as ordinary IR calls
  (linked against `libatomic` by the driver when needed).
* `_Thread_local`/`__thread` symbols are marked thread-local in IR data and
  values.

## Error handling

Unsupported types, invalid lvalues, unsupported operators or lowering failures
call `fail_at()` with the AST node location and abort the current function.
`lower_unit()` destroys the partial module on failure and leaves
`unit->ir` untouched. On success the driver runs CFG construction and SSA
verification before optimization (see [ssa.md](ssa.md)).
