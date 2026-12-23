# CFG, SSA construction and verification

`src/cfg.c` builds control-flow graphs and dominator information for
functions; `src/ssa.c` builds and verifies SSA form.

## CFG (`cfg.h` / `cfg.c`)

`cfg_create(IrFunction *f, Cfg **out)` builds a CFG with per-block predecessor
and successor edge lists and indexed node arrays. `cfg_build(IrModule *m)`
runs it over every function. The API provides:

* reachability and reverse-postorder indexing (`reachable`, `rpo_index`);
* dominators and dominance queries — `cfg_dominators()`, `cfg_dominates()`;
* edge queries and critical-edge discovery — `cfg_edge_exists()`,
  `cfg_critical_edges()`;
* block ordering — `cfg_sort_blocks()`;
* refreshes and dumps — `cfg_refresh()`, `cfg_dump()`.

Dominators are the shared basis for SSA phi placement and register-allocation
interference.

## SSA verification (`ssa_verify`)

`ssa_verify(IrModule *module)` checks that:

* every temporary has a single definition;
* every operand belongs to its function;
* blocks are terminated;
* every reachable use is dominated by its definition;
* phi arguments match incoming CFG edges.

It returns `0` on success and `-1` when the module violates SSA structure.

`unit_lower()` deliberately runs `cfg_build()` + `ssa_verify()` immediately
after lowering, and again after optimization and block sorting. Lowered code
with un-promoted `alloc`/load/store slots is valid in this IR (those memory
operations are not SSA violations); `mem2reg` creates phis when it promotes
slots.

## SSA construction (`ssa_construct_function`)

```c
typedef struct SsaSlot {
  IrInst *alloc;
  IrType type; /* IR_W, IR_L, IR_PTR, or IR_INVALID to erase without promotion */
} SsaSlot;

int ssa_construct_function(IrFunction *f, const SsaSlot *slots, size_t count);
```

The function promotes allocator slots listed by the caller:

1. validates slot instructions (`IR_ALLOC` pointer) and types;
2. builds a CFG with `cfg_create()`;
3. checks full reachability — promotion requires
   `cfg->reachable == cfg->count`; otherwise nothing is changed and it returns
   `0` (the caller's function stays in memory form);
4. computes dominators (`cfg_dominators`) and sparse dominance frontiers for
   reached blocks;
5. inserts phis at iterated dominance frontiers of blocks that store to each
   promoted slot (`ssa_insert_phis`);
6. renames loads/stores to SSA values along the dominator tree, wiring phi
   arguments on CFG edges (`ssa_rename_block`), using zero immediates for
   uninitialized reaching definitions as the rest of the IR does;
7. erases all listed allocator instructions, including erased-without-promotion
   slots (`type == IR_INVALID`).

Owned allocations are cleaned up on every exit path.

`opt_pass_mem2reg()` in `optimize.c` scans each function's `IR_ALLOC` slots,
classifies promotable/unused slots, builds the `SsaSlot` list and delegates
construction to `ssa_construct_function()`. This replaced the old inline
mem2reg implementation; the optimizer no longer builds dominance frontiers
itself.

## Invariants after optimization

* Function variables promoted by mem2reg use phi nodes with one incoming value
  per CFG predecessor edge.
* Blocks are sorted by reverse postorder before the final CFG/SSA check.
* Global references introduced into phi arguments are materialized by
  `ir_materialize_phi_globals()` in `unit_lower()` before final verification.
