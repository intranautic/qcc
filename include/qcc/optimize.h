#ifndef OPTIMIZE_H_
#define OPTIMIZE_H_

#include <stddef.h>
#include "qcc/cfg.h"
#include "qcc/llir.h"

typedef struct OptContext OptContext;
typedef int (*optpass_t)(IrModule *module);
typedef int (*optpass_ctx_t)(OptContext *ctx);

enum {
  OPT_PASS_FLAG_NONE = 0,
  OPT_PASS_ANALYSIS = 1u << 0,
  OPT_PASS_MUTATES_CFG = 1u << 1
};

typedef struct OptRunStats {
  size_t executed;
  size_t mutations;
} OptRunStats;

typedef struct OptPass {
  char *name;
  optpass_t run;
  optpass_ctx_t run_ctx;
  unsigned flags;
} OptPass;

typedef struct Optreg {
  OptPass *passes;
  size_t count, cap;
} Optreg;

int opt_registry_init(Optreg *registry);
void opt_registry_release(Optreg *registry);
int opt_registry_add(Optreg *registry, const char *name, optpass_t run);
int opt_registry_add_ctx(Optreg *registry, const char *name,
                         optpass_ctx_t run, unsigned flags);
const OptPass *opt_registry_find(const Optreg *registry, const char *name);
int opt_registry_run_pass(Optreg *registry, IrModule *module,
                          const char *name);
int opt_registry_run_pass_with(Optreg *registry, IrModule *module,
                               const char *name, OptRunStats *stats);
int opt_registry_run_pipeline(Optreg *registry, IrModule *module,
                              const char *const *names, size_t count);
int opt_registry_run_pipeline_with(Optreg *registry, IrModule *module,
                                   const char *const *names, size_t count,
                                   OptRunStats *stats);

/* Shared state for context-aware passes.  The context owns cached CFG and
 * dominator analyses for one selected function and invalidates them whenever
 * a mutation wrapper is used, so stale analyses cannot leak between edits. */
OptContext *opt_context_create(IrModule *module);
void opt_context_destroy(OptContext *ctx);
IrModule *opt_context_module(OptContext *ctx);
IrFunction *opt_context_function(OptContext *ctx);
int opt_context_set_function(OptContext *ctx, IrFunction *function);
int opt_context_cfg(OptContext *ctx, Cfg **cfg_out);
int opt_context_idom(OptContext *ctx, const size_t **idom_out);
void opt_context_invalidate_cfg(OptContext *ctx);
size_t opt_context_mutations(const OptContext *ctx);
int opt_context_mark_changed(OptContext *ctx);
int opt_context_fail(OptContext *ctx, const char *message);
const char *opt_context_error(const OptContext *ctx);

/* Mutation wrappers that update accounting and invalidate cached CFG data. */
int opt_ctx_split_block(OptContext *ctx, IrBlock *block, IrInst *at,
                        IrBlock **out);
int opt_ctx_split_edge(OptContext *ctx, IrBlock *from, IrBlock *to,
                       IrBlock **out);
int opt_ctx_merge_blocks(OptContext *ctx, IrBlock *first, IrBlock *second);
int opt_ctx_fold_jnz(OptContext *ctx, IrBlock *block, int condition);
int opt_ctx_erase_inst(OptContext *ctx, IrBlock *block, IrInst *inst);
int opt_ctx_replace_inst(OptContext *ctx, IrBlock *block, IrInst *inst,
                         IrValue value);
int opt_ctx_block_remove(OptContext *ctx, IrFunction *function,
                         IrBlock *block);
int opt_ctx_phi_add_arg(OptContext *ctx, IrBlock *block, IrInst *phi,
                        IrBlock *pred, IrValue value);
int opt_ctx_phi_remove_arg(OptContext *ctx, IrBlock *block, IrInst *phi,
                           IrBlock *pred);
int opt_register_defaults(Optreg *registry);
int opt_run_default(IrModule *module);

int opt_pass_cfg_simplify(IrModule *module);
int opt_pass_mem2reg(IrModule *module);
int opt_pass_constfold(IrModule *module);
int opt_pass_instcombine(IrModule *module);
int opt_pass_copyprop(IrModule *module);
int opt_pass_loop_vectorize(IrModule *module);
int opt_pass_loop_unroll(IrModule *module);
int opt_pass_dce(IrModule *module);
int opt_pass_global_dce(IrModule *module);
int opt_pass_regalloc(IrModule *module);

#endif /* OPTIMIZE_H_ */
