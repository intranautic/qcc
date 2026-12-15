#ifndef QCC_IR_EMIT_H_
#define QCC_IR_EMIT_H_

#include <stdio.h>
#include "qcc/llir.h"

/*
 * Translate a validated low-level IR module into QBE IL and write it to out.
 * Returns 0 on success and -1 if the QBE builder rejects the translation or
 * the output cannot be written.
 */
int ir_emit_qbe(const IrModule *module, FILE *out);

#endif /* QCC_IR_EMIT_H_ */
