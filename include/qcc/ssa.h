#ifndef SSA_H_
#define SSA_H_

#include "qcc/cfg.h"
#include "qcc/llir.h"
#include <stddef.h>
#include <stdint.h>

/*
 * Promote the allocator slots listed in `slots` for one function: build the
 * CFG, insert phis, wire incoming values, rename loads/stores to SSA values,
 * and erase each allocator instruction.  A slot with `type == IR_INVALID` is
 * erased without promotion.  Promotion requires every reachable block to be
 * reachable from entry; otherwise nothing is changed and 0 is returned.
 */
typedef struct SsaSlot {
  IrInst *alloc;
  IrType type;
} SsaSlot;

/*
 * Immutable SSA analysis view (Phase 6).  The mutable IR is the working set
 * and is not required to be in SSA form; this view is derived from it on
 * demand by ssa_analyze() and is never mutated by passes.  Mutating the base
 * IR bumps the function version, which invalidates the cached view (see
 * ctx_ssa); the next access recomputes it lazily.  Accessors tolerate a NULL
 * view and out-of-range indexes.
 */
typedef struct SsaView SsaView;

/* Definition site of one temporary, indexed by ir_temp_id().  `block` is
 * NULL when the temp has no recorded definition.  is_param marks function
 * parameters (inst is NULL, order is -1).  def_count counts every definition
 * site found, so multiply-defined temps (not SSA form) keep their first
 * definition in block/inst/order and report def_count > 1. */
typedef struct SsaDef {
  IrBlock *block;
  IrInst *inst;
  int order;
  int is_param;
  size_t def_count;
} SsaDef;

/* One use of a temporary.  Phi arguments are edge uses: is_phi is set and
 * pred is the incoming block.  Terminator uses (ret/jnz value) have
 * inst == NULL and is_term set. */
typedef struct SsaUse {
  IrInst *inst;
  IrBlock *block;
  IrBlock *pred;
  int order;
  int is_phi;
  int is_term;
} SsaUse;

/* Build the immutable view for `f`.  Pure analysis: the IR and its version
 * are left unchanged.  Returns 0 and stores the view in *out, or -1 on
 * failure (NULL arguments, no entry block, CFG/dominator construction
 * failure).  The caller owns the view; release it with ssa_view_free(). */
int ssa_analyze(IrFunction *f, SsaView **out);
void ssa_view_free(SsaView *view);
IrFunction *ssa_view_function(const SsaView *view);
uint64_t ssa_view_version(const SsaView *view);
const Cfg *ssa_view_cfg(const SsaView *view);
const size_t *ssa_view_idom(const SsaView *view);
size_t ssa_view_temp_limit(const SsaView *view);
const SsaDef *ssa_view_def(const SsaView *view, size_t id);
size_t ssa_view_use_count(const SsaView *view, size_t id);
const SsaUse *ssa_view_use(const SsaView *view, size_t id, size_t index);
/* Phi placement: IR_PHI instructions already present in `block`. */
size_t ssa_view_phi_count(const SsaView *view, const IrBlock *block);
IrInst *ssa_view_phi(const SsaView *view, const IrBlock *block, size_t index);

/*
 * Mutating promotion engine used by mem2reg: rename the listed allocator
 * slots to SSA values using the CFG, dominators and dominance frontier
 * precomputed in `view` (which must belong to `f`), inserting phi nodes and
 * erasing loads/stores/allocs in the base IR.  As before, an unreachable CFG
 * changes nothing and returns 0.  The view is borrowed, not consumed; after
 * promotion the base IR has a new version and the view is stale.
 */
int ssa_promote(IrFunction *f, const SsaView *view, const SsaSlot *slots,
                size_t count);

/*
 * Verify SSA form: every temp has one definition, every operand belongs to its
 * function, blocks are terminated, and every reachable use is dominated by its
 * definition (phi arguments are checked on the incoming CFG edge).
 * Returns 0 on success and -1 when the module violates SSA structure.
 */
int ssa_verify(IrModule *module);

#endif /* SSA_H_ */
