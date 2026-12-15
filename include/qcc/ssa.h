#ifndef SSA_H_
#define SSA_H_

#include "qcc/llir.h"

/*
 * Put every function of `module` into SSA form for its scalar temporaries.
 * The lowering already keeps automatic objects in memory slots and gives
 * every value temp a single definition; this pass validates that invariant
 * (single definition per temp, dominated/defined uses, terminated blocks) and
 * accepts phi nodes produced by short-circuit and conditional lowering.
 * Returns 0 on success and -1 when the module violates SSA structure.
 */
int ssa_construct(IrModule *module);

#endif /* SSA_H_ */
