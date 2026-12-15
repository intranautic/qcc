#ifndef SSA_H_
#define SSA_H_

#include "qcc/llir.h"

/*
 * Verify SSA form: every temp has one definition, every operand belongs to its
 * function, blocks are terminated, and every reachable use is dominated by its
 * definition (phi arguments are checked on the incoming CFG edge).
 * Returns 0 on success and -1 when the module violates SSA structure.
 */
int ssa_construct(IrModule *module);
int ssa_verify(IrModule *module);

#endif /* SSA_H_ */
