#ifndef QCC_LOWER_H_
#define QCC_LOWER_H_

#include "qcc/llir.h"
#include "qcc/unit.h"

/*
 * Lower a checked translation unit into the typed low-level IR.  On success
 * returns 0 and stores the new module in *out; the caller owns it with
 * ir_module_destroy.  Unsupported constructs produce a located diagnostic and
 * a positive status, and *out is left NULL.
 */
int lower_unit(Unit *unit, IrModule **out);

#endif /* QCC_LOWER_H_ */
