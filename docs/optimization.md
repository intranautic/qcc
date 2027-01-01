# Machine-independent optimization

`src/optimize.c` implements the pass registry and scalar/CFG passes;
`src/loop_opt.c` implements loop vectorization and unrolling. All passes
operate on the typed LLIR module.

## Registry API

Passes are plain `int (*)(IrModule *)` callbacks:

```c
typedef int (*optpass_t)(IrModule *module);

int opt_registry_init(Optreg *r);
void opt_registry_release(Optreg *r);
int opt_registry_add(Optreg *r, const char *name, optpass_t run);
const OptPass *opt_registry_find(const Optreg *r, const char *name);
int opt_registry_run_pass(Optreg *r, IrModule *m, const char *name);
int opt_registry_run_pass_with(Optreg *r, IrModule *m, const char *name,
                               OptRunStats *stats);
int opt_registry_run_pipeline(Optreg *r, IrModule *m,
                              const char *const *names, size_t count);
int opt_registry_run_pipeline_with(Optreg *r, IrModule *m,
                                   const char *const *names, size_t count,
                                   OptRunStats *stats);
```

`OptRunStats` records only `executed` pass count. The old context-aware pass
interface (`OptContext`, `opt_registry_add_ctx`, mutation counters, context
CFG helpers) was removed; passes query/build CFG state locally or through the
IR helpers. `regalloc` was removed from the pass registry and is no longer an
optimization pass — see [regalloc.md](regalloc.md).

## Default pipeline

`opt_run_default()` runs this named sequence:

```
inline
cfg-simplify, constfold, instcombine, copyprop, mem2reg, dce, inline
loop-vectorize, loop-unroll
cse, strength-reduce, licm, dce, global-dce
```

The early scalar passes expose constants and copies, `cfg-simplify` removes
unreachable/trivial CFG structure so `mem2reg` can promote slots, and the
final DCE/global-DCE cleanup removes unused values and unreachable private
definitions. Inlining runs once before scalar cleanup (catching already small
callees) and again after `mem2reg`/`dce` (so callees whose size dropped below
the cap become inlineable). The loop passes run before
CSE/strength-reduction/LICM because the vectorizer and unroller match the
canonical lowered loop shape; running those cleanup passes afterwards avoids
rewriting address arithmetic in the middle of the structural patterns.

## Passes (`optimize.c`)

* **`constfold`** — folds constant unary/binary/comparison operations,
  extension/truncation, copies of constants and degenerate phis. Includes
  signed overflow/div-by-zero guards and 32-bit normalization.
* **`instcombine`** — algebraic simplification of integer identity patterns
  (`+ 0`, `* 0/1`, `- x x`, division/remainder by 1, masks/shifts by 0,
  same-operand `&`/`|`/`^`) and self-comparisons to constants.
* **`copyprop`** — propagates non-temporary constants/globals and retagged
  `L`/`PTR` values through copy chains.
* **`dce`** — removes pure instructions whose destination has no uses; stores,
  calls and variadic operations are treated as side-effecting and kept.
* **`cfg-simplify`** — folds conditional branches with constant conditions or
  identical targets, removes unreachable blocks and drops phi arguments for
  removed predecessors.
* **`mem2reg`** — identifies promotable allocator slots (word/long/pointer
  scalars not escaping or accessed with unsupported widths), classifies unused
  slots for erasure and delegates real SSA construction to
  `ssa_construct_function()` in `ssa.c`.
* **`global-dce`** — reachability over module definitions from exported
  functions/data. Private definitions unreachable from any export (including
  cycles of private definitions) are pruned via `ir_module_prune()`; data
  patches and function references form the dependency graph.
* **`cse`** — local common-subexpression elimination within each basic block
  over pure arithmetic, bitwise, shift, comparison and conversion operations.
  Duplicate results are replaced by the earlier canonical temp and erased;
  loads, stores, calls, phis, allocs and varargs are never merged.
* **`strength-reduce`** — rewrites integer `IR_W`/`IR_L` multiply by a positive
  power-of-two constant to a left shift, unsigned division to a logical right
  shift, and unsigned remainder to a mask. Signed division/remainder and
  constants `<= 1` are left to other passes.
* **`licm`** — hoists pure loop-invariant instructions out of natural loops
  with a unique outside-loop jump preheader, in dependency order, preserving
  SSA. Functions that fail SSA verification are skipped.
* **`inline`** (module pass) — inlines direct calls to small, non-variadic
  module functions (up to 40 body instructions, 200 added instructions per
  caller, 8 sweeps), including multi-block callees with branches, phis and
  multiple returns (stack-protector epilogues included). Calls that are
  recursive, indirect, variadic or reference inline asm are skipped.

## Loop optimizations (`loop_opt.c`)

Both loop passes recognize straight-line, unit-step scalar `for` loops in SSA
form: a canonical header (`i_phi`, signed `<` constant bound, loop test), a
single-body block and a single latch incrementing by one, with a constant
nonnegative start, positive even trip count and no extra branches.

* **`loop-vectorize`** — packs two adjacent 32-bit words into one 64-bit QBE
  operation for constant fills and in-place AND/OR/XOR with constants. It
  requires a stable, unescaped pointer slot and word-addressed access pattern.
  Units containing volatile or atomic qualifiers are skipped because IR does
  not retain those qualifiers on individual accesses.
* **`loop-unroll`** — duplicates eligible scalar loop bodies (up to 12
  instructions), preserving memory order and carrying reduction values into
  the second iteration through a value map. Calls and loops with additional
  branches are excluded.

Both passes rebuild/consult the CFG and leave the module in SSA form; the
driver re-verifies it after optimization.
