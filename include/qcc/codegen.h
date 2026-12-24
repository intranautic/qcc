#ifndef QCC_CODEGEN_H_
#define QCC_CODEGEN_H_

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/*
 * In-memory QBE IL builder and textual emitter.
 *
 * A QbeModule accumulates type, data and function definitions.
 * Every builder call validates its operands and, on error, records a
 * message retrievable with qbe_error() and returns -1 (creators return
 * NULL).  The builder itself never writes to stderr.  qbe_print()
 * performs a final structural check before emitting anything, so a
 * module that passed validation prints IL accepted by the installed
 * qbe(1).
 *
 * Types are opaque handles: the four base kinds below plus aggregates
 * created with qbe_type_aggregate().  Operands are passed by value as
 * QbeVal.  All names use the qbe charset: [A-Za-z._][A-Za-z0-9._]*
 * (given without the leading %, $ or :).
 */

typedef struct QbeModule QbeModule;
typedef struct QbeFunc QbeFunc;
typedef struct QbeBlock QbeBlock;
typedef struct QbeType QbeType;
typedef struct QbeData QbeData;

/* Base types. */
typedef enum {
  QBE_W, /* 32-bit word */
  QBE_L, /* 64-bit long */
  QBE_S, /* 32-bit single-precision float */
  QBE_D  /* 64-bit double-precision float */
} QbeTypeKind;

/* Arithmetic and bitwise instructions (integer operands only). */
typedef enum {
  QBE_ADD,
  QBE_SUB,
  QBE_MUL,
  QBE_DIV,
  QBE_REM,
  QBE_UDIV,
  QBE_UREM,
  QBE_AND,
  QBE_OR,
  QBE_XOR,
  QBE_SHL,
  QBE_SAR,
  QBE_SHR
} QbeOp;

/* Comparisons (integer operands only; result type matches operands). */
typedef enum {
  QBE_CEQ,
  QBE_CNE,
  QBE_CSLT,
  QBE_CSLE,
  QBE_CSGT,
  QBE_CSGE,
  QBE_CULT,
  QBE_CULE,
  QBE_CUGT,
  QBE_CUGE,
  QBE_FEQ,
  QBE_FNE,
  QBE_FLT,
  QBE_FLE,
  QBE_FGT,
  QBE_FGE
} QbeCmp;

/* Loads.  Extending forms produce a w. */
typedef enum {
  QBE_LOADW,
  QBE_LOADL,
  QBE_LOADS,
  QBE_LOADD,
  QBE_LOADSB,
  QBE_LOADUB,
  QBE_LOADSH,
  QBE_LOADUH,
  QBE_LOADSW,
  QBE_LOADUW
} QbeLoad;

/* Stores. */
typedef enum {
  QBE_STOREB,
  QBE_STOREH,
  QBE_STOREW,
  QBE_STOREL,
  QBE_STORES,
  QBE_STORED
} QbeStore;

/* Stack allocation.  The result is always an l. */
typedef enum { QBE_ALLOC2, QBE_ALLOC4, QBE_ALLOC8, QBE_ALLOC16 } QbeAlloc;

/* Integer extensions.  The result is always an l. */
typedef enum {
  QBE_EXTSB,
  QBE_EXTUB,
  QBE_EXTSH,
  QBE_EXTUH,
  QBE_EXTSW,
  QBE_EXTUW
} QbeExt;

/* Numeric precision and integer/floating conversions. */
typedef enum {
  QBE_EXTS,
  QBE_TRUNCD,
  QBE_STOSI,
  QBE_STOUI,
  QBE_DTOSI,
  QBE_DTOUI,
  QBE_SWTOF,
  QBE_UWTOF,
  QBE_SLTOF,
  QBE_ULTOF
} QbeConv;

/* Operand kinds. */
typedef enum {
  QBE_VAL_TEMP,  /* %name, typed by the temp's declared type */
  QBE_VAL_IMM,   /* integer literal */
  QBE_VAL_GLOBAL /* $name, used as an address (typed l) */
} QbeValKind;

typedef struct {
  QbeValKind kind;
  const QbeType *type; /* operand type; NULL only for unset values */
  const char *name;    /* temp/global name without sigil */
  int64_t imm;
  int tls; /* global operand is thread-local */
} QbeVal;

/* Phi argument: value coming from block `label`. */
typedef struct {
  const char *label;
  QbeVal val;
} QbePhiArg;

/* Operand constructors. */
QbeVal qbe_temp(const QbeType *type, const char *name);
QbeVal qbe_imm_w(int64_t value);
QbeVal qbe_imm_l(int64_t value);
QbeVal qbe_global(const char *name);
QbeVal qbe_global_tls(const char *name);

/* Module lifecycle.  qbe_module_destroy frees every allocation made
   through the module; there is no other teardown call. */
QbeModule *qbe_module_new(void);
void qbe_module_destroy(QbeModule *m);

/* First error recorded by a builder call, or NULL.  Sticky: once set,
   later builder calls keep failing and printing is refused. */
const char *qbe_error(const QbeModule *m);

/* Types. */
const QbeType *qbe_type_base(QbeTypeKind kind);
/* Aggregate types may be built incrementally; `align` is 0 for the
   default alignment or a power of two. */
const QbeType *qbe_type_aggregate(QbeModule *m, const char *name, int align);
/* Append a field of `count` bytes of `type` to an aggregate. */
int qbe_type_field(QbeModule *m, const QbeType *agg, const QbeType *type,
                   unsigned long count);

/* Data definitions.  Items are appended in order; `align` is 0 for the
   default or a power of two. */
QbeData *qbe_data(QbeModule *m, const char *name, int align);
int qbe_data_export(QbeModule *m, QbeData *d);
int qbe_data_thread(QbeModule *m, QbeData *d);
int qbe_data_w(QbeModule *m, QbeData *d, int64_t value);
int qbe_data_l(QbeModule *m, QbeData *d, int64_t value);
int qbe_data_str(QbeModule *m, QbeData *d, const char *s, size_t len);
int qbe_data_zero(QbeModule *m, QbeData *d, size_t nbytes);
int qbe_data_b(QbeModule *m, QbeData *d, int64_t value);
int qbe_data_sym(QbeModule *m, QbeData *d, const char *symbol, int64_t addend);

/* Functions.  `ret` is NULL for a function without a return value.
   `export_` requests external (C) linkage. */
QbeFunc *qbe_func(QbeModule *m, const char *name, const QbeType *ret,
                  int export_);
int qbe_func_param(QbeModule *m, QbeFunc *f, const QbeType *type,
                   const char *name);
int qbe_func_variadic(QbeModule *m, QbeFunc *f);
/* Declare a local temp so it can be referenced by later operands.
   Redefinition with the same type is allowed. */
int qbe_local(QbeModule *m, QbeFunc *f, const QbeType *type, const char *name);
/* Blocks are emitted in creation order; the first one is the entry
   block. */
QbeBlock *qbe_block(QbeModule *m, QbeFunc *f, const char *name);

/*
 * Instructions.  Every call appends to the most recently created block
 * of `f` and returns 0 on success, -1 on validation failure.
 *
 * Value-producing instructions define the temp `res`; its type is
 * fixed by the instruction (shown per call) and must not conflict with
 * an earlier declaration of the same name.
 */

/* res type = operand type (w or l). */
int qbe_binop(QbeModule *m, QbeFunc *f, QbeOp op, const char *res, QbeVal a,
              QbeVal b);
/* res type = operand type (w or l). */
int qbe_cmp(QbeModule *m, QbeFunc *f, QbeCmp cmp, const char *res, QbeVal a,
            QbeVal b);
/* res type = source type. */
int qbe_copy(QbeModule *m, QbeFunc *f, const char *res, QbeVal src);
/* Truncate an l operand into a w result. */
int qbe_trunc(QbeModule *m, QbeFunc *f, const char *res, QbeVal a);
/* res type = operand type. */
int qbe_neg(QbeModule *m, QbeFunc *f, const char *res, QbeVal a);
/* res type per QbeLoad; `addr` is an l temp or a global. */
int qbe_load(QbeModule *m, QbeFunc *f, QbeLoad op, const char *res,
             QbeVal addr);
/* val type per QbeStore; `addr` is an l temp or a global. */
int qbe_store(QbeModule *m, QbeFunc *f, QbeStore op, QbeVal val, QbeVal addr);
/* res type is l; `size` is an immediate (w or l) or an l temp. */
int qbe_alloc(QbeModule *m, QbeFunc *f, QbeAlloc op, QbeVal size,
              const char *res);
/* res type is l; operand is w or l. */
int qbe_ext(QbeModule *m, QbeFunc *f, QbeExt op, const char *res, QbeVal a);
int qbe_conv(QbeModule *m, QbeFunc *f, QbeConv op, const QbeType *rtype,
             const char *res, QbeVal a);
/* `rtype`/`res` are both NULL for a call without a result.  When the
   callee is defined in the same module, argument count, argument types
   and the result type are checked against its signature. */
int qbe_call(QbeModule *m, QbeFunc *f, const QbeType *rtype, const char *res,
             const char *callee, size_t nargs, const QbeVal *args);
int qbe_call_val(QbeModule *m, QbeFunc *f, const QbeType *rtype,
                 const char *res, QbeVal callee, size_t nargs,
                 const QbeVal *args, int variadic, size_t named_args);
int qbe_vastart(QbeModule *m, QbeFunc *f, QbeVal addr);
int qbe_vaarg(QbeModule *m, QbeFunc *f, const QbeType *type, const char *res,
              QbeVal addr);
/* Every block label must name a block of the same function. */
int qbe_phi(QbeModule *m, QbeFunc *f, const QbeType *type, const char *res,
            size_t nargs, const QbePhiArg *args);
int qbe_jmp(QbeModule *m, QbeFunc *f, const char *label);
/* Condition must be w or l. */
int qbe_jnz(QbeModule *m, QbeFunc *f, QbeVal cond, const char *if_true,
            const char *if_false);
/* Terminators; a block accepts exactly one, as its last instruction. */
int qbe_ret(QbeModule *m, QbeFunc *f);
int qbe_ret_val(QbeModule *m, QbeFunc *f, QbeVal v);
int qbe_hlt(QbeModule *m, QbeFunc *f);

/* Validate and emit the module as textual IL.  Returns 0 and writes
   `out` on success; returns -1 and records an error otherwise, in
   which case nothing is written. */
int qbe_print(QbeModule *m, FILE *out);

#endif /* QCC_CODEGEN_H_ */
