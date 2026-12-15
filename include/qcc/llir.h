#ifndef QCC_LLIR_H_
#define QCC_LLIR_H_

#include <stdint.h>
#include <stdio.h>

typedef struct IrModule IrModule;
typedef struct IrFunction IrFunction;
typedef struct IrBlock IrBlock;
typedef struct IrTemp IrTemp;
typedef struct IrInst IrInst;
typedef enum { IR_INVALID = -1, IR_VOID, IR_W, IR_L, IR_PTR, IR_S, IR_D } IrType;
typedef enum { IR_COPY, IR_ADD, IR_SUB, IR_MUL } IrOp;
typedef enum { IR_OPEN, IR_RET, IR_JMP, IR_JNZ } IrTerm;
typedef struct {
  IrType type;
  const IrTemp *temp; /* NULL for an immediate or ir_none() */
  int64_t imm;
} IrValue;

/* Module owns all nodes and copies names. Handles remain stable until
 * ir_module_destroy. Functions, blocks and instructions can be traversed in insertion order;
 * use the builders (not direct field writes) to mutate the model. */
struct IrModule { IrFunction *first, *last; };
struct IrFunction {
  char *name;
  IrType result;
  IrFunction *next;
  IrBlock *first, *last;
  IrTemp *temps;
};
struct IrBlock {
  char *name;
  IrFunction *function;
  IrBlock *next;
  IrInst *first, *last;
  IrTerm term;
  IrValue value;
  IrBlock *target, *otherwise;
};
struct IrInst { IrOp op; IrValue dest, a, b; IrInst *next; };

/* Pointer creators return NULL on failure. Failed value constructors return
 * IR_INVALID, distinct from the intentional absence represented by ir_none().
 * Mutations return -1 on failure without changing the block. */
IrModule *ir_module_new(void);
void ir_module_destroy(IrModule *m);
IrFunction *ir_function(IrModule *m, const char *name, IrType result);
IrBlock *ir_block(IrFunction *f, const char *name);
IrValue ir_temp(IrFunction *f, IrType type);
IrValue ir_imm(IrType type, int64_t imm);
IrValue ir_none(void);
int ir_append(IrBlock *b, IrOp op, IrValue dest, IrValue a, IrValue rhs);
int ir_ret(IrBlock *b, IrValue value);
int ir_jmp(IrBlock *b, IrBlock *target);
int ir_jnz(IrBlock *b, IrValue condition, IrBlock *yes, IrBlock *no);
/* Preflight structural completeness before writing. Pointer values print
 * with the emitter's LP64 address width; the in-memory type stays distinct. */
int ir_dump(const IrModule *m, FILE *out);
#endif
