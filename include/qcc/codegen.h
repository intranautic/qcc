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
  QBE_ADD, QBE_SUB, QBE_MUL, QBE_DIV, QBE_REM,
  QBE_UDIV, QBE_UREM,
  QBE_AND, QBE_OR, QBE_XOR, QBE_SHL, QBE_SAR, QBE_SHR
} QbeOp;

/* Comparisons (integer operands only; result type matches operands). */
typedef enum {
  QBE_CEQ, QBE_CNE,
  QBE_CSLT, QBE_CSLE, QBE_CSGT, QBE_CSGE,
  QBE_CULT, QBE_CULE, QBE_CUGT, QBE_CUGE
} QbeCmp;

/* Loads.  Extending forms produce a w. */
typedef enum {
  QBE_LOADW, QBE_LOADL, QBE_LOADS, QBE_LOADD,
  QBE_LOADSB, QBE_LOADUB, QBE_LOADSH, QBE_LOADUH,
  QBE_LOADSW, QBE_LOADUW
} QbeLoad;

/* Stores. */
typedef enum {
  QBE_STOREB, QBE_STOREH, QBE_STOREW, QBE_STOREL,
  QBE_STORES, QBE_STORED
} QbeStore;

/* Stack allocation.  The result is always an l. */
typedef enum {
  QBE_ALLOC2, QBE_ALLOC4, QBE_ALLOC8, QBE_ALLOC16
} QbeAlloc;

/* Integer extensions.  The result is always an l. */
typedef enum {
  QBE_EXTSB, QBE_EXTUB, QBE_EXTSH, QBE_EXTUH, QBE_EXTSW, QBE_EXTUW
} QbeExt;

/* Operand kinds. */
typedef enum {
  QBE_VAL_TEMP,   /* %name, typed by the temp's declared type */
  QBE_VAL_IMM,    /* integer literal */
  QBE_VAL_GLOBAL  /* $name, used as an address (typed l) */
} QbeValKind;

typedef struct {
  QbeValKind kind;
  const QbeType* type; /* operand type; NULL only for unset values */
  const char* name;    /* temp/global name without sigil */
  int64_t imm;
} QbeVal;

/* Phi argument: value coming from block `label`. */
typedef struct {
  const char* label;
  QbeVal val;
} QbePhiArg;
/* Module lifecycle.  qbe_module_destroy frees every allocation made
   through the module; there is no other teardown call. */
QbeModule* qbe_module_new(void);
void qbe_module_destroy(QbeModule* m);

/* First error recorded by a builder call, or NULL.  Sticky: once set,
   later builder calls keep failing and printing is refused. */
const char* qbe_error(const QbeModule* m);

/* Types. */
const QbeType* qbe_type_base(QbeTypeKind kind);
/* Aggregate types may be built incrementally; `align` is 0 for the
   default alignment or a power of two. */
const QbeType* qbe_type_aggregate(QbeModule* m, const char* name, int align);
/* Append a field of `count` bytes of `type` to an aggregate. */
int qbe_type_field(QbeModule* m, const QbeType* agg, const QbeType* type,
                   unsigned long count);

/* Data definitions.  Items are appended in order; `align` is 0 for the
   default or a power of two. */
QbeData* qbe_data(QbeModule* m, const char* name, int align);
int qbe_data_w(QbeModule* m, QbeData* d, int64_t value);
int qbe_data_l(QbeModule* m, QbeData* d, int64_t value);
int qbe_data_str(QbeModule* m, QbeData* d, const char* s, size_t len);
int qbe_data_zero(QbeModule* m, QbeData* d, size_t nbytes);
/* Validate and emit the module as textual IL.  Returns 0 and writes
   `out` on success; returns -1 and records an error otherwise, in
   which case nothing is written. */
int qbe_print(QbeModule* m, FILE* out);

#endif /* QCC_CODEGEN_H_ */
