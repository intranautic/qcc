#ifndef QCC_API_H_
#define QCC_API_H_

#include <stdint.h>

#include "qcc/llir.h"

/* Opaque uint32 handles. 0 always means invalid / not found. */
typedef uint32_t IrTempH;
typedef uint32_t IrBlockH;
typedef uint32_t IrInstH;
typedef uint32_t IrFuncH;
typedef uint32_t IrDataH;

/* Functions within a module. */
IrFuncH ir_func_handle(IrModule *m, IrFunction *f);
IrFunction *ir_func_from_handle(IrModule *m, IrFuncH h);
size_t ir_func_count(IrModule *m);
IrFuncH ir_func_first(IrModule *m);
IrFuncH ir_func_next(IrModule *m, IrFuncH h);

/* Blocks within a function. */
IrBlockH ir_block_handle(IrFunction *f, IrBlock *b);
IrBlock *ir_block_from_handle(IrFunction *f, IrBlockH h);
size_t ir_block_count(IrFunction *f);
IrBlockH ir_block_first(IrFunction *f);
IrBlockH ir_block_next(IrFunction *f, IrBlockH h);

/* Instructions within a block. */
IrInstH ir_inst_handle(IrBlock *b, IrInst *i);
IrInst *ir_inst_from_handle(IrBlock *b, IrInstH h);
size_t ir_inst_count(IrBlock *b);
IrInstH ir_inst_first(IrBlock *b);
IrInstH ir_inst_next(IrBlock *b, IrInstH h);

/* Temporary handles remain stable across additions and scratch cleanup.
 * Traverse with first/next; handles need not be contiguous. */
IrTempH ir_temp_handle(IrFunction *f, IrTemp *t);
IrTemp *ir_temp_from_handle(IrFunction *f, IrTempH h);
/* ir_temp_count is declared in llir.h. */
IrTempH ir_temp_first(IrFunction *f);
IrTempH ir_temp_next(IrFunction *f, IrTempH h);

/* Data objects within a module. */
IrDataH ir_data_handle(IrModule *m, IrData *d);
IrData *ir_data_from_handle(IrModule *m, IrDataH h);
size_t ir_data_count(IrModule *m);
IrDataH ir_data_first(IrModule *m);
IrDataH ir_data_next(IrModule *m, IrDataH h);

#endif /* QCC_API_H_ */
