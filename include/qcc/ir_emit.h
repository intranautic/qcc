#ifndef QCC_IR_EMIT_H_
#define QCC_IR_EMIT_H_

#include "qcc/llir.h"
#include "qcc/regalloc.h"
#include <stdio.h>

/*
 * Translate a validated low-level IR module into QBE IL and write it to out.
 * The placement handle must have been finalized for this module.  Returns 0
 * on success and -1 if the QBE builder rejects the translation or the output
 * cannot be written.
 */
int ir_emit_qbe(const IrModule *module, const RegAllocPlacement *placement,
                FILE *out);

#endif /* QCC_IR_EMIT_H_ */
