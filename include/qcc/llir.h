#ifndef QCC_LLIR_H_
#define QCC_LLIR_H_

#include <stdint.h>
#include <stdio.h>

#ifndef QCC_USE_HANDLES
#define QCC_USE_HANDLES 0
#endif

typedef struct IrModule IrModule;
typedef struct IrFunction IrFunction;
typedef struct IrBlock IrBlock;
typedef struct IrTemp IrTemp;
typedef struct IrInst IrInst;
typedef struct IrParam IrParam;
typedef struct IrData IrData;
typedef struct IrTxn IrTxn;
typedef struct IrAsmHelper {
  char *name;
  char *body;
  struct IrAsmHelper *next;
} IrAsmHelper;
typedef enum {
  IR_INVALID = -1,
  IR_VOID,
  IR_W,
  IR_L,
  IR_PTR,
  IR_S,
  IR_D
} IrType;
struct IrTemp {
  uint32_t older;
  struct IrFunction *owner;
  IrType type;
  size_t id;
  unsigned scratch : 1;
  unsigned referenced : 1; /* transient mark during ir_temp_cleanup */
};
typedef enum {
  IR_COPY,
  IR_ADD,
  IR_SUB,
  IR_MUL,
  IR_DIV,
  IR_REM,
  IR_UDIV,
  IR_UREM,
  IR_AND,
  IR_OR,
  IR_XOR,
  IR_SHL,
  IR_SHR,
  IR_SAR,
  IR_NEG,
  IR_EQ,
  IR_NE,
  IR_LT,
  IR_LE,
  IR_GT,
  IR_GE,
  IR_ULT,
  IR_ULE,
  IR_UGT,
  IR_UGE,
  IR_EXT,
  IR_EXTU,
  IR_TRUNC,
  IR_FEXT,
  IR_FTRUNC,
  IR_F2I,
  IR_F2UI,
  IR_I2F,
  IR_I2FUI,
  IR_ALLOC,
  IR_LOAD,
  IR_STORE,
  IR_CALL,
  IR_PHI,
  IR_VASTART,
  IR_VAEND,
  IR_VAARG
} IrOp;
typedef enum { IR_OPEN, IR_RET, IR_JMP, IR_JNZ } IrTerm;
typedef struct {
  IrType type;
  const IrTemp *temp; /* NULL for an immediate, global or ir_none() */
  int64_t imm;
  const char *global; /* module data symbol for an address, else NULL */
  int tls;            /* global is thread-local */
} IrValue;

typedef struct {
  IrBlock *block;
  IrValue value;
} IrPhiArg;

typedef struct IrDataPatch {
  size_t offset;
  char *symbol;
  int64_t addend;
  struct IrDataPatch *next;
} IrDataPatch;

/* Module owns all nodes and copies names. Handles remain stable until
 * removal or ir_module_destroy. Traverse functions, blocks and instructions
 * in insertion order and use the builders to mutate the model. */
struct IrData {
  IrModule *module;
  uint32_t handle;
  char *name;
  char *bytes;
  size_t length;
  int scalar; /* 1 for an integer object, 0 for string/blob bytes */
  int width;  /* scalar width in bytes */
  int64_t init;
  int is_blob; /* 1 for an arbitrary initialized byte object */
  int align;   /* explicit alignment, 0 when default */
  int exported;
  int thread_local;
  IrDataPatch *patches;
  uint32_t order_next;
};
struct IrModule {
  struct IrPool *func_pool, *data_pool;
  IrFunction *first, *last;
  IrData *data_first, *data_last;
  size_t data_count, next_string;
  int has_ordered_memory; /* volatile or atomic accesses may be present */
  IrAsmHelper *asm_first, *asm_last;
  uint64_t version;
};
struct IrParam {
  char *name;
  IrType type;
  IrValue value;
  IrParam *next;
};
struct IrFunction {
  IrModule *module;
  uint32_t handle;
  char *name;
  IrType result;
  int variadic;
  int exported;
  uint32_t order_next;
  IrBlock *first, *last;
  struct IrPool *temp_pool;
  struct IrPool *block_pool;
  struct IrPool *inst_pool;
  uint32_t newest_temp;
  IrParam *params, *last_param;
  uint64_t version;
  size_t scratch_count;
};
struct IrBlock {
  uint32_t handle;
  uint32_t order_prev;
  char *name;
  IrFunction *function;
  uint32_t order_next;
  IrInst *first, *last;
  size_t inst_count;
  IrTerm term;
  IrValue value;
  IrBlock *target, *otherwise;
};
struct IrInst {
  IrOp op;
  IrValue dest, a, b;
  char *callee;
  IrValue *args;
  size_t nargs;
  IrPhiArg *phi;
  size_t nphi;
  uint32_t order_next;
  IrValue callee_val;
  size_t named_nargs;
  int indirect;
  int variadic;
  int mem_width;
  int mem_signed;
  uint32_t handle;
  IrBlock *block;
  uint32_t order_prev;
};

/* Pointer creators return NULL on failure. Failed value constructors return
 * IR_INVALID, distinct from the intentional absence represented by ir_none().
 * Mutations return -1 on failure without changing the block. */
IrModule *ir_module_new(void);
void ir_module_destroy(IrModule *m);
/* One keep byte per function, then per data object, in list order.
 * NULL removes all definitions. Retain all references of surviving nodes. */
void ir_module_prune(IrModule *m, const unsigned char *keep);
IrFunction *ir_function(IrModule *m, const char *name, IrType result);
IrBlock *ir_block(IrFunction *f, const char *name);
IrValue ir_temp(IrFunction *f, IrType type);
/* Scratch defaults to IR_W. At pass end or transaction commit, only
 * scratch values absent from the IR (including definitions) expire. */
IrValue ir_temp_scratch(IrFunction *f);
IrValue ir_temp_scratch_typed(IrFunction *f, IrType type);
/* Call after finishing a standalone function edit. Returns the number freed. */
size_t ir_temp_cleanup(IrFunction *f);
IrValue ir_imm(IrType type, int64_t imm);
IrValue ir_global(const char *name, IrType type);
IrValue ir_global_tls(const char *name, IrType type);
IrValue ir_none(void);
size_t ir_temp_id(const IrTemp *t);
IrFunction *ir_temp_owner(const IrTemp *t);
IrType ir_temp_type(const IrTemp *t);
size_t ir_temp_count(const IrFunction *f);
/* IDs may have gaps. Size ID-indexed arrays by this limit, not the count.
 * ir_temp_types reports IR_INVALID for gaps below the limit. */
size_t ir_temp_id_limit(const IrFunction *f);
int ir_temp_types(const IrFunction *f, IrType *out, size_t count);
const char *ir_data_string(IrModule *m, const char *bytes, size_t length);
int ir_data_scalar(IrModule *m, const char *name, int width, int64_t init);
int ir_data_blob(IrModule *m, const char *name, int align, const char *bytes,
                 size_t length);
int ir_data_patch(IrModule *m, const char *name, size_t offset,
                  const char *symbol, int64_t addend);
int ir_data_export(IrModule *m, const char *name);
int ir_data_thread_local(IrModule *m, const char *name);
int ir_add_asm_helper(IrModule *m, const char *name, const char *body);
const char *ir_data_lookup(IrModule *m, const char *name);
/* Parameters in declaration order. Null-safe: ir_param_count(NULL) is 0 and
 * ir_param_at returns NULL for a null function or an out-of-range index. */
size_t ir_param_count(const IrFunction *f);
const IrParam *ir_param_at(const IrFunction *f, size_t index);
int ir_param(IrFunction *f, const char *name, IrType type, IrValue *out);
int ir_append(IrBlock *b, IrOp op, IrValue dest, IrValue a, IrValue rhs);
int ir_neg(IrBlock *b, IrValue dest, IrValue a);
int ir_ext(IrBlock *b, IrValue dest, IrValue a, int is_unsigned);
int ir_trunc(IrBlock *b, IrValue dest, IrValue a);
int ir_fext(IrBlock *b, IrValue dest, IrValue a);
int ir_ftrunc(IrBlock *b, IrValue dest, IrValue a);
int ir_f2i(IrBlock *b, IrValue dest, IrValue a, int is_unsigned);
int ir_i2f(IrBlock *b, IrValue dest, IrValue a, int is_unsigned);
int ir_alloc(IrBlock *b, IrValue dest, int size);
int ir_load(IrBlock *b, IrValue dest, IrValue addr);
int ir_store(IrBlock *b, IrValue val, IrValue addr);
int ir_load_ext(IrBlock *b, IrValue dest, IrValue addr, int width,
                int is_signed);
int ir_store_width(IrBlock *b, IrValue val, IrValue addr, int width);
int ir_call(IrBlock *b, IrValue dest, const char *callee, size_t nargs,
            const IrValue *args);
int ir_call_indirect(IrBlock *b, IrValue dest, IrValue callee, size_t nargs,
                     const IrValue *args);
int ir_call_variadic(IrBlock *b, IrValue dest, const char *callee, size_t named,
                     size_t nargs, const IrValue *args);
int ir_call_indirect_variadic(IrBlock *b, IrValue dest, IrValue callee,
                              size_t named, size_t nargs, const IrValue *args);
int ir_set_variadic(IrFunction *f, int variadic);
int ir_set_export(IrFunction *f, int exported);
/* Bump f's version to mark it changed. The module version is left alone:
 * no production code reads the module version; tests only observe that it
 * grows. */
int ir_mark_changed(IrFunction *f);
/* The only way to mark a module as containing ordered (volatile/atomic)
 * memory accesses. Zero clears the mark. Bumps the module version. */
int ir_set_ordered_memory(IrModule *m, int ordered);
int ir_vastart(IrBlock *b, IrValue addr);
int ir_vaend(IrBlock *b, IrValue addr);
int ir_vaarg(IrBlock *b, IrValue dest, IrValue addr);
int ir_phi(IrBlock *b, IrValue dest, size_t nargs, const IrPhiArg *args);
IrInst *ir_phi_front(IrBlock *b, IrValue dest, size_t nargs,
                     const IrPhiArg *args);
int ir_phi_add_arg(IrBlock *b, IrInst *phi, IrBlock *pred, IrValue value);
int ir_phi_remove_arg(IrBlock *b, IrInst *phi, IrBlock *pred);
/* Replace a phi's argument list with a copy of args. The phi arg mutators
 * do not bump the function version, matching ir_phi_add_arg/remove_arg. */
int ir_phi_set_args(IrBlock *b, IrInst *phi, size_t nargs,
                    const IrPhiArg *args);
int ir_erase_inst(IrBlock *b, IrInst *i);
/* Open a terminated block by clearing its terminator. The caller must set a
 * new terminator (ir_ret/ir_jmp/ir_jnz) afterwards; clears target/otherwise/
 * value. Bumps the function version. */
int ir_open_block(IrBlock *b);
int ir_block_remove(IrFunction *f, IrBlock *b);
IrBlock *ir_block_insert_after(IrFunction *f, IrBlock *after, const char *name);
int ir_split_block(IrBlock *b, IrInst *at, IrBlock **out);
int ir_split_edge(IrBlock *from, IrBlock *to, IrBlock **out);
int ir_merge_blocks(IrBlock *first, IrBlock *second);
void ir_splice_insts(IrBlock *dst, IrBlock *src);
int ir_replace_uses(IrFunction *f, const IrTemp *from, IrValue with);
int ir_replace_inst(IrBlock *b, IrInst *i, IrValue value);
int ir_fold_jnz(IrBlock *b, int condition);
int ir_ret(IrBlock *b, IrValue value);
int ir_jmp(IrBlock *b, IrBlock *target);
int ir_jnz(IrBlock *b, IrValue condition, IrBlock *yes, IrBlock *no);
/* Retarget every JMP/JNZ edge from old successor to new successor in b.
 * Bumps the function version. */
int ir_redirect_successor(IrBlock *b, IrBlock *from, IrBlock *to);
/* Preflight structural completeness before writing. Pointer values print
 * with the emitter's LP64 address width; the in-memory type stays distinct. */
int ir_materialize_phi_globals(IrModule *m);
int ir_dump(const IrModule *m, FILE *out);

/* Ordered traversal over handle-backed links. */
IrFunction *ir_func_successor(const IrFunction *f);
IrData *ir_data_successor(const IrData *d);
IrBlock *ir_block_successor(const IrBlock *b);
IrInst *ir_inst_successor(const IrInst *i);
void ir_reorder_blocks(IrFunction *f, IrBlock **order, size_t k);

/* Mutation-safe traversal macros. */
#define IR_FOREACH_FUNCTION(m, f) for (IrFunction *(f) = (m)->first; (f); (f) = ir_func_successor(f))
#define IR_FOREACH_BLOCK(f, b) for (IrBlock *(b) = (f)->first; (b); (b) = ir_block_successor(b))
#define IR_FOREACH_INST(b, i) for (IrInst *(i) = (b)->first; (i); (i) = ir_inst_successor(i))
#define IR_FOREACH_INST_SAFE(b, i, nxt) for (IrInst *(i) = (b)->first, *(nxt) = (i) ? ir_inst_successor(i) : NULL; (i); (i) = (nxt), (nxt) = (i) ? ir_inst_successor(i) : NULL)

typedef int (*ir_inst_match_fn)(IrInst *inst, void *data);
typedef int (*ir_inst_apply_fn)(IrBlock *b, IrInst *inst, void *data);
int ir_rewrite_insts(IrBlock *b, ir_inst_match_fn match, ir_inst_apply_fn apply,
                     void *data);

int ir_verify_function(IrFunction *f);

/* Transactions (per-function snapshot/rollback). */
IrTxn *ir_txn_begin(IrFunction *f);
int ir_txn_commit(IrTxn *txn);
int ir_txn_rollback(IrTxn *txn);
void ir_txn_free(IrTxn *txn);
int ir_txn_changed(const IrTxn *txn);
void ir_txn_set_changed(IrTxn *txn, int v);
IrFunction *ir_txn_function(const IrTxn *txn);
#endif
