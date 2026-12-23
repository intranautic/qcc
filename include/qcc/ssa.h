#ifndef SSA_H_
#define SSA_H_

#include "qcc/llir.h"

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
int ssa_construct_function(IrFunction *f, const SsaSlot *slots, size_t count);

/*
 * Verify SSA form: every temp has one definition, every operand belongs to its
 * function, blocks are terminated, and every reachable use is dominated by its
 * definition (phi arguments are checked on the incoming CFG edge).
 * Returns 0 on success and -1 when the module violates SSA structure.
 */
int ssa_verify(IrModule *module);

#endif /* SSA_H_ */
