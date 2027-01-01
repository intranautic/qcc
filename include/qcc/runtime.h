#ifndef QCC_RUNTIME_H_
#define QCC_RUNTIME_H_

#include "qcc/llir.h"

/*
 * Emit local definitions for compiler runtime helpers referenced by module
 * (the stack-protector guard hooks and failure path).  Helpers already defined
 * by the translation unit are left alone.  Returns 0 on success, -1 on
 * allocation failure.
 */
int runtime_add_helpers(IrModule *module);

#endif /* QCC_RUNTIME_H_ */
