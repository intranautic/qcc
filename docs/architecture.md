# Compiler architecture

`qcc` compiles one C translation unit at a time through a checked AST, a typed
low-level IR, CFG/SSA form, machine-independent optimization and a native
x86-64 lowering/object writer. Executable linking is delegated to a host link
driver (`clang`/`clang-cl` on Windows, `cc` on SysV, or a mingw cross driver).

This page describes the current pipeline and the contracts between components.
Each component has its own document; see [readme.md](readme.md) for the index.

## Source layout

| Area | Modules |
| --- | --- |
| Sources, scan, preprocessing tokens | `source.c`, `token.c`, `lexer.c`, `keyword.c` |
| Preprocessor | `preprocess.c`, `directive.c`, `expand.c`, `include.c`, `macro.c`, `ppexpr.c` |
| Literal conversion and constant evaluation | `literal.c`, `literal.h` |
| Syntax and AST | `parser.c`, `ast.c`, `symbol.c`, `type.c`, `target.c`, `error.c` |
| Type checking | `semantics.c` |
| IR and AST lowering | `llir.c`, `lower.c` |
| CFG and SSA | `cfg.c`, `ssa.c` |
| Optimization | `optimize.c`, `loop_opt.c` |
| Native x86-64 backend | `x86_lower.c`, `x86_abi.c`, `x86_encode.c`, `x86_object.c`, `x86_asm.c`, `runtime.c` |
| Driver and toolchain | `main.c`, `config.c`, `path.c`, `toolchain.c`, `unit.c` |
| Diagnostics | `error.c`, `logger.c`, `source.c`, `color.h` |

`dataflow.c`/`dataflow.h` and `lopt.h` are currently empty placeholders.
Liveness/placement helpers live in `regalloc.c`; dominators and dominance
frontiers are built from `cfg.c` by the SSA passes. The native backend uses
fixed stack slots per IR temporary.

## Translation-unit pipeline

### 1. Frontend (`unit_compile`)

`unit_compile()` in `unit.c` runs:

1. `lexer_scan_pp()` turns the source into a preprocessing-token stream.
2. `preprocess_run()` applies command-line macros, forced includes,
   directives, conditional groups, macro expansion and `#include` collection.
3. `lexer_classify()` splices collected header streams, classifies every token
   as a C99 token and keyword, and calls `literal_convert()` to validate
   literal spellings and concatenate adjacent string literals (phase 7).
4. `parser_run()` parses the classified stream into an AST owned by the
   parser registry. Parser-time constant expressions (for example array
   bounds, enumerators and case labels) use `const_eval_int()` from
   `literal.c`.
5. `semantics_check()` resolves declarations, binds identifiers, performs type
   checking against the target profile, records conversion annotations on
   expression/initializer nodes, resolves labels and validates that every
   node required by lowering carries the expected annotation.

`unit_preprocess()` is the `-E` path: it stops after preprocessing and
`include_splice()`; `unit_dump_pp()` prints the expanded stream.

### 2. Lowering and optimization (`unit_lower`)

`unit_lower()` in `unit.c` runs:

1. `lower_unit()` in `lower.c` translates the checked AST and initializers into
   an `IrModule` (`llir.h`). Local variables start as `alloc` slots with typed
   loads/stores; globals become `IrData` objects, blobs and relocations.
2. `cfg_build()` plus `ssa_verify()` validate the lowered module.
3. `opt_run_default()` runs the registered pass pipeline (see
   [optimization.md](optimization.md)). `mem2reg` delegates promotion to
   `ssa_construct_function()`, which builds real SSA form with phis.
4. `ir_materialize_phi_globals()` materializes globals referenced by phi
   arguments when needed.
5. `cfg_sort_blocks()` orders blocks and the CFG/SSA verifier runs again.

`--dump-ir` prints the module at this point; no native lowering or object
emission has happened yet.

### 3. Native code generation (`emit_and_toolchain`)

For object/executable output, the driver:

1. adds local runtime helper definitions (stack-protector guard hooks and
   failure path) to the IR when referenced;
2. calls `x86_lower_module(module, target, &error)` to lower the module into
   an in-memory `X86Object` (ELF64 for `amd64_sysv`, COFF64 for `amd64_win`);
3. writes the object atomically with `x86_object_write()`; `-c` stops here,
   while link mode collects objects and invokes the selected linker driver.

`-S` (assembly text) is rejected because the backend emits objects directly.

Every stage returns `0` on success or a positive diagnostic status; internal
failures are normalized to a non-zero status. A failed stage destroys its
partial result and leaves no output artifact.

## Ownership and lifetimes

A `Unit` owns every object used during its compilation:

* `Source` outlives tokens, AST nodes, symbols and diagnostics that borrow its
  text and paths.
* `Lexer` owns the token stream, macro table, include search state and pending
  header streams.
* `Parser` owns the node registry and frees all nodes on teardown.
* `Symtab` owns symbols, whose names borrow tokens.
* `Unit` owns types constructed by the checker via `unit_own_type()` and
  borrows builtin predicate types bound from the target profile.
* `Unit->ir` owns the lowered/optimized IR module.

`unit_destroy()` frees these in dependency order: IR, parser nodes, symbols,
owned types, lexer/tokens, then the source. `unit_compile()` and `unit_lower()`
clear previous results so the same unit can be re-run safely.

## Component contracts

* **Target profile** — all sizes, alignments, ranks, signedness, ranges and
  byte order come from `target_x86_64_linux()` or `target_x86_64_windows()`;
  no host type property leaks into the frontend.
* **Literals and constants** — `literal.c` is the single implementation of
  C literal decoding, integer/float spelling classification, phase-7 string
  conversion and typed scalar constant folding. Callers pass a `ConstResolver`
  for symbol/sizeof lookup instead of duplicating evaluators.
* **Conversion annotations** — `semantics.c` records the exact conversions
  lowering must perform on each AST node: `conv_kind` (`SEM_CONV_VALUE` or
  `SEM_CONV_TRUTH`), `conv_type` (target type) and `op_type` (computation
  type for binary, compound-assignment and increment nodes). The checker
  validates these annotations over the whole tree before returning; lowering
  rejects a node that is missing one instead of re-deriving C conversion
  rules.
* **SSA** — `ssa_verify()` checks single definitions, operand locality, block
  termination and dominance (including phi arguments on incoming edges).
  `mem2reg` may only create phis for allocator slots after the CFG is fully
  reachable; otherwise the function is left unchanged.
* **Native lowering and objects** — `x86_lower_module()` lowers scalar IR,
  loads/stores, allocas, phis, arithmetic, direct/indirect calls and data
  objects for the selected x86-64 ABI; `x86_object_write()` serializes ELF64
  or COFF64 relocatables. Runtime helpers are local to each object so
  multi-source links do not collide.
* **Diagnostics** — frontend and lowering report located diagnostics through
  `error.c` (`qcc_error_*`/`source_error`), which share one output path,
  `#line`-aware logical/physical position mapping, optional source-line/caret
  rendering and terminal-aware color selection. See
  [diagnostics.md](diagnostics.md).

## Recent structural changes reflected here

* `charlit.c` was removed; all literal and constant work moved into
  `literal.c` and is used by the lexer, preprocessor expression evaluator,
  parser, checker and lowering.
* Semantics now annotates conversions and operation types and runs a
  post-check tree validator; lowering no longer contains a `common_type`
  reconstruction or performs implicit conversions on its own.
* SSA construction is a real dominance-frontier/phi/rename implementation
  (`ssa_construct_function`) with a verifier used before and after the
  optimizer.
* Code generation is a native x86-64 lowering and object writer.
  `regalloc.c` remains as an IR copy-coalescing helper covered by unit tests.
* Loop vectorization/unrolling and the Csmith-backed fuzz runner are part of
  the default test surface.
