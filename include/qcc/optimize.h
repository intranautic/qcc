#ifndef OPTIMIZE_H_
#define OPTIMIZE_H_

#include "qcc/cfg.h"
#include "qcc/llir.h"
#include <stddef.h>

typedef struct PassContext PassContext;
typedef struct AnalysisRegistry AnalysisRegistry;

typedef int (*optpass_t)(IrModule *module);
typedef int (*optpass_func_t)(PassContext *ctx, IrFunction *f);

PassContext *pass_context_new(IrModule *m);
void pass_context_free(PassContext *ctx);
IrModule *pass_context_module(const PassContext *ctx);
IrFunction *pass_context_function(const PassContext *ctx);
void pass_context_set_function(PassContext *ctx, IrFunction *f);
int pass_context_changed(const PassContext *ctx);
void pass_context_set_changed(PassContext *ctx, int v);
void *pass_context_analyses(const PassContext *ctx);
void pass_context_set_analyses(PassContext *ctx, void *a);
AnalysisRegistry *pass_context_analysis_registry(const PassContext *ctx);
void pass_context_set_analysis_registry(PassContext *ctx, AnalysisRegistry *r);
int pass_context_trace_enabled(const PassContext *ctx);
void pass_context_set_trace(PassContext *ctx, int enabled);
void ir_trace_printf(const char *format, ...);

/* Emit one line to stderr. Disabled traces skip argument evaluation. */
#define IR_TRACE(ctx, ...)                     \
  do {                                         \
    if (pass_context_trace_enabled(ctx))       \
      ir_trace_printf(__VA_ARGS__);            \
  } while (0)

typedef struct OptRunStats {
  size_t executed;
} OptRunStats;


typedef struct OptPass {
  char *name;
  optpass_func_t run_func;  /* function-level pass (NULL if module-level) */
  optpass_t run_module;     /* module-level pass (NULL if function-level) */
} OptPass;

typedef struct Optreg {
  OptPass *passes;
  size_t count, cap;
} Optreg;

int opt_registry_init(Optreg *registry);
void opt_registry_release(Optreg *registry);
int opt_registry_add(Optreg *registry, const char *name, optpass_t run);
int opt_registry_add_func(Optreg *registry, const char *name, optpass_func_t run);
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
int opt_run_default_with_trace(IrModule *module, int trace_passes);

int opt_pass_cfg_simplify(IrModule *module);
int opt_pass_mem2reg(IrModule *module);
int opt_pass_constfold(IrModule *module);
int opt_pass_instcombine(IrModule *module);
int opt_pass_copyprop(IrModule *module);
int opt_pass_loop_vectorize(IrModule *module);
int opt_pass_loop_unroll(IrModule *module);
int opt_pass_strength_reduce(IrModule *module);
int opt_pass_cse(IrModule *module);
int opt_pass_licm(IrModule *module);
int opt_pass_inline(IrModule *module);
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
int opt_pass_strength_reduce_func(PassContext *ctx, IrFunction *f);
int opt_pass_cse_func(PassContext *ctx, IrFunction *f);
int opt_pass_licm_func(PassContext *ctx, IrFunction *f);
int opt_pass_cff(IrModule *module);
int opt_pass_cff_func(PassContext *ctx, IrFunction *f);
int opt_register_cff(Optreg *r);

#endif /* OPTIMIZE_H_ */
