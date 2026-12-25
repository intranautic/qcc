#ifndef OPTIMIZE_H_
#define OPTIMIZE_H_

#include "qcc/cfg.h"
#include "qcc/llir.h"
#include <stddef.h>

typedef int (*optpass_t)(IrModule *module);

typedef struct PassContext {
  IrModule *module;
  IrFunction *function;
  void *analyses; /* AnalysisCache* or opaque */
  void *stats;
  int changed;
} PassContext;

typedef struct OptRunStats {
  size_t executed;
} OptRunStats;

typedef struct OptPass {
  char *name;
  optpass_t run;
} OptPass;

typedef struct Optreg {
  OptPass *passes;
  size_t count, cap;
} Optreg;

int opt_registry_init(Optreg *registry);
void opt_registry_release(Optreg *registry);
int opt_registry_add(Optreg *registry, const char *name, optpass_t run);
const OptPass *opt_registry_find(const Optreg *registry, const char *name);
int opt_registry_run_pass(Optreg *registry, IrModule *module, const char *name);
int opt_registry_run_pass_with(Optreg *registry, IrModule *module,
                               const char *name, OptRunStats *stats);
int opt_registry_run_pipeline(Optreg *registry, IrModule *module,
                              const char *const *names, size_t count);
int opt_registry_run_pipeline_with(Optreg *registry, IrModule *module,
                                   const char *const *names, size_t count,
                                   OptRunStats *stats);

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

int opt_pass_constfold_func(PassContext *ctx, IrFunction *f);
int opt_pass_instcombine_func(PassContext *ctx, IrFunction *f);
int opt_pass_copyprop_func(PassContext *ctx, IrFunction *f);
int opt_pass_dce_func(PassContext *ctx, IrFunction *f);
int opt_pass_cfg_simplify_func(PassContext *ctx, IrFunction *f);
int opt_pass_mem2reg_func(PassContext *ctx, IrFunction *f);
int opt_pass_global_dce_func(PassContext *ctx, IrFunction *f);
int opt_pass_loop_vectorize_func(PassContext *ctx, IrFunction *f);
int opt_pass_loop_unroll_func(PassContext *ctx, IrFunction *f);

#endif /* OPTIMIZE_H_ */
