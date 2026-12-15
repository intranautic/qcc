#ifndef CFG_H_
#define CFG_H_

#include "qcc/llir.h"

/*
 * Build and normalize the control-flow graph of every function in `module`.
 * Every block must be terminated and every branch target must belong to the
 * same function.  Returns 0 on success and -1 on a malformed module.
 */
int cfg_build(IrModule *module);

#endif /* CFG_H_ */
