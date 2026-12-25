#include "qcc/optimize.h"

#include "qcc/analysis.h"
#include "qcc/alloc.h"
#include "qcc/cfg.h"
#include "qcc/ssa.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Pass registry                                                       */
/* ------------------------------------------------------------------ */

int opt_registry_init(Optreg *r) {
  if (!r)
    return -1;
  r->passes = NULL;
  r->count = r->cap = 0;
  return 0;
}

void opt_registry_release(Optreg *r) {
  if (!r)
    return;
  for (size_t i = 0; i < r->count; i++)
    free(r->passes[i].name);
  free(r->passes);
  r->passes = NULL;
  r->count = r->cap = 0;
}

static int registry_add_pass_func(Optreg *r, const char *name,
                                 optpass_func_t run) {
  if (!r || !name || !*name || !run)
    return -1;
  if (opt_registry_find(r, name))
    return -1;
  if (r->count == r->cap) {
    size_t cap = r->cap ? r->cap * 2 : 8;
    OptPass *grown;
    if (cap <= r->cap)
      return -1;
    grown = qcc_realloc_array(r->passes, cap, sizeof(*grown));
    if (!grown)
      return -1;
    r->passes = grown;
    r->cap = cap;
  }
  r->passes[r->count].name = strdup(name);
  if (!r->passes[r->count].name)
    return -1;
  r->passes[r->count].run_func = run;
  r->passes[r->count].run_module = NULL;
  r->count++;
  return 0;
}

static int registry_add_pass_module(Optreg *r, const char *name, optpass_t run) {
  if (!r || !name || !*name || !run)
    return -1;
  if (opt_registry_find(r, name))
    return -1;
  if (r->count == r->cap) {
    size_t cap = r->cap ? r->cap * 2 : 8;
    OptPass *grown;
    if (cap <= r->cap)
      return -1;
    grown = qcc_realloc_array(r->passes, cap, sizeof(*grown));
    if (!grown)
      return -1;
    r->passes = grown;
    r->cap = cap;
  }
  r->passes[r->count].name = strdup(name);
  if (!r->passes[r->count].name)
    return -1;
  r->passes[r->count].run_func = NULL;
  r->passes[r->count].run_module = run;
  r->count++;
  return 0;
}

int opt_registry_add(Optreg *r, const char *name, optpass_t run) {
  return registry_add_pass_module(r, name, run);
}

int opt_registry_add_func(Optreg *r, const char *name, optpass_func_t run) {
  return registry_add_pass_func(r, name, run);
}

const OptPass *opt_registry_find(const Optreg *r, const char *name) {
  if (!r || !name)
    return NULL;
  for (size_t i = 0; i < r->count; i++)
    if (!strcmp(r->passes[i].name, name))
      return &r->passes[i];
  return NULL;
}

static int run_pass_entry(const OptPass *p, IrModule *m, PassContext *ctx) {
  if (!p || !m)
    return -1;
  if (p->run_func) {
    int any_changed = 0;
    IR_FOREACH_FUNCTION(m, f) {
      pass_context_set_function(ctx, f);
      int r = p->run_func(ctx, f);
      if (r < 0)
        return -1;
      if (r > 0)
        any_changed = 1;
    }
    return any_changed ? 1 : 0;
  } else if (p->run_module) {
    int r = p->run_module(m);
    return r < 0 ? -1 : 0;
  }
  return -1;
}

int opt_registry_run_pass_with(Optreg *r, IrModule *m, const char *name,
                               OptRunStats *stats) {
  const OptPass *p = opt_registry_find(r, name);
  PassContext *ctx;
  int status;
  if (stats)
    stats->executed = 0;
  if (!p || !m)
    return -1;
  ctx = pass_context_new(m);
  if (!ctx)
    return -1;
  status = run_pass_entry(p, m, ctx);
  pass_context_free(ctx);
  if (stats)
    stats->executed = 1;
  return status < 0 ? -1 : 0;
}

int opt_registry_run_pass(Optreg *r, IrModule *m, const char *name) {
  return opt_registry_run_pass_with(r, m, name, NULL);
}

int opt_registry_run_pipeline_with(Optreg *r, IrModule *m,
                                   const char *const *names, size_t count,
                                   OptRunStats *stats) {
  size_t executed = 0;
  if (stats)
    stats->executed = 0;
  if (!r || !m || (count && !names))
    return -1;
  for (size_t i = 0; i < count; i++) {
    const OptPass *p = opt_registry_find(r, names[i]);
    PassContext *ctx;
    int status;
    if (!p)
      return -1;
    ctx = pass_context_new(m);
    if (!ctx)
      return -1;
    status = run_pass_entry(p, m, ctx);
    pass_context_free(ctx);
    executed++;
    if (status < 0) {
      if (stats)
        stats->executed = executed;
      return -1;
    }
  }
  if (stats)
    stats->executed = executed;
  return 0;
}

int opt_registry_run_pipeline(Optreg *r, IrModule *m, const char *const *names,
                              size_t count) {
  return opt_registry_run_pipeline_with(r, m, names, count, NULL);
}

int opt_register_defaults(Optreg *r) {
  if (!r)
    return -1;
  if (opt_registry_add_func(r, "cfg-simplify", opt_pass_cfg_simplify_func) != 0 ||
      opt_registry_add_func(r, "mem2reg", opt_pass_mem2reg_func) != 0 ||
      opt_registry_add_func(r, "constfold", opt_pass_constfold_func) != 0 ||
      opt_registry_add_func(r, "instcombine", opt_pass_instcombine_func) != 0 ||
      opt_registry_add_func(r, "copyprop", opt_pass_copyprop_func) != 0 ||
      opt_registry_add_func(r, "loop-vectorize", opt_pass_loop_vectorize_func) != 0 ||
      opt_registry_add_func(r, "loop-unroll", opt_pass_loop_unroll_func) != 0 ||
      opt_registry_add_func(r, "dce", opt_pass_dce_func) != 0 ||
      opt_registry_add(r, "global-dce", opt_pass_global_dce) != 0)
    return -1;
  return 0;
}

int opt_run_default(IrModule *m) {
  if (!m)
    return -1;
  int any_changed;
  int iterations = 0;
  do {
    any_changed = 0;
    int r;
    r = opt_pass_cfg_simplify(m);
    if (r < 0)
      return -1;
    if (r > 0)
      any_changed = 1;
    r = opt_pass_constfold(m);
    if (r < 0)
      return -1;
    if (r > 0)
      any_changed = 1;
    r = opt_pass_instcombine(m);
    if (r < 0)
      return -1;
    if (r > 0)
      any_changed = 1;
    r = opt_pass_copyprop(m);
    if (r < 0)
      return -1;
    if (r > 0)
      any_changed = 1;
    r = opt_pass_mem2reg(m);
    if (r < 0)
      return -1;
    if (r > 0)
      any_changed = 1;
    r = opt_pass_dce(m);
    if (r < 0)
      return -1;
    if (r > 0)
      any_changed = 1;
    iterations++;
  } while (any_changed && iterations < 10);

  if (opt_pass_loop_vectorize(m) < 0)
    return -1;
  if (opt_pass_loop_unroll(m) < 0)
    return -1;
  if (opt_pass_global_dce(m) < 0)
    return -1;
  return 0;
}


/* Shared value helpers                                                */
/* ------------------------------------------------------------------ */

static int is_imm(IrValue v) { return !v.temp && !v.global; }

static int value_same(IrValue a, IrValue b) {
  if (a.type != b.type)
    return 0;
  if (a.temp || b.temp)
    return a.temp == b.temp;
  if (a.global || b.global)
    return a.global && b.global && a.tls == b.tls &&
           !strcmp(a.global, b.global);
  return a.imm == b.imm;
}

static IrValue zero_of(IrType type) { return ir_imm(type, 0); }

static int retag_const(IrType type, IrValue v, IrValue *out) {
  if (v.type == type) {
    *out = v;
    return 0;
  }
  if ((v.type == IR_L || v.type == IR_PTR) &&
      (type == IR_L || type == IR_PTR) && !v.temp) {
    if (v.global) {
      *out = v.tls ? ir_global_tls(v.global, type) : ir_global(v.global, type);
      return out->type == IR_INVALID ? -1 : 0;
    }
    *out = ir_imm(type, v.imm);
    return out->type == IR_INVALID ? -1 : 0;
  }
  return -1;
}

static int temp_id_of(IrValue v, size_t n, size_t *out) {
  size_t id;
  if (!v.temp)
    return -1;
  id = ir_temp_id(v.temp);
  if (id >= n)
    return -1;
  *out = id;
  return 0;
}

/* ------------------------------------------------------------------ */
/* Constant folding                                                    */
/* ------------------------------------------------------------------ */

static int64_t norm_value(IrType type, uint64_t v) {
  if (type == IR_W)
    return (int64_t)(int32_t)(uint32_t)v;
  return (int64_t)v;
}

static int fold_binary(IrOp op, IrType type, int64_t av, int64_t bv,
                       int64_t *out) {
  uint64_t ua = (uint64_t)av, ub = (uint64_t)bv;
  int wide = type != IR_W;
  switch (op) {
  case IR_ADD:
    *out = norm_value(type, ua + ub);
    return 0;
  case IR_SUB:
    *out = norm_value(type, ua - ub);
    return 0;
  case IR_MUL:
    *out = norm_value(type, ua * ub);
    return 0;
  case IR_DIV:
    if (bv == 0)
      return -1;
    if (wide) {
      if (av == INT64_MIN && bv == -1)
        return -1;
      *out = av / bv;
    } else {
      int32_t x = (int32_t)av, y = (int32_t)bv;
      if (x == INT32_MIN && y == -1)
        return -1;
      *out = x / y;
    }
    return 0;
  case IR_REM:
    if (bv == 0)
      return -1;
    if (wide) {
      if (av == INT64_MIN && bv == -1)
        return -1;
      *out = av % bv;
    } else {
      int32_t x = (int32_t)av, y = (int32_t)bv;
      if (x == INT32_MIN && y == -1)
        return -1;
      *out = x % y;
    }
    return 0;
  case IR_UDIV:
    if (bv == 0)
      return -1;
    *out = norm_value(type, wide ? (uint64_t)(ua / ub)
                                 : (uint64_t)((uint32_t)ua / (uint32_t)ub));
    return 0;
  case IR_UREM:
    if (bv == 0)
      return -1;
    *out = norm_value(type, wide ? (uint64_t)(ua % ub)
                                 : (uint64_t)((uint32_t)ua % (uint32_t)ub));
    return 0;
  case IR_AND:
    *out = norm_value(type, ua & ub);
    return 0;
  case IR_OR:
    *out = norm_value(type, ua | ub);
    return 0;
  case IR_XOR:
    *out = norm_value(type, ua ^ ub);
    return 0;
  case IR_SHL: {
    unsigned sh = (unsigned)bv & (wide ? 63u : 31u);
    *out = norm_value(type, ua << sh);
    return 0;
  }
  case IR_SHR:
  case IR_SAR: {
    unsigned sh = (unsigned)bv & (wide ? 63u : 31u);
    if (op == IR_SHR) {
      if (wide)
        *out = norm_value(type, ua >> sh);
      else
        *out = (int64_t)((uint32_t)ua >> sh);
    } else if (wide) {
      *out = av >> sh;
    } else {
      *out = (int64_t)((int32_t)av >> sh);
    }
    return 0;
  }
  default:
    return -1;
  }
}

static int fold_compare(IrOp op, IrType type, int64_t av, int64_t bv,
                        int64_t *out) {
  int wide = type != IR_W;
  uint64_t ua = (uint64_t)av, ub = (uint64_t)bv;
  int32_t aw = (int32_t)av, bw = (int32_t)bv;
  uint32_t auw = (uint32_t)ua, buw = (uint32_t)ub;
  int r = 0;
  switch (op) {
  case IR_EQ:
    r = av == bv;
    break;
  case IR_NE:
    r = av != bv;
    break;
  case IR_LT:
    r = wide ? av < bv : aw < bw;
    break;
  case IR_LE:
    r = wide ? av <= bv : aw <= bw;
    break;
  case IR_GT:
    r = wide ? av > bv : aw > bw;
    break;
  case IR_GE:
    r = wide ? av >= bv : aw >= bw;
    break;
  case IR_ULT:
    r = wide ? ua < ub : auw < buw;
    break;
  case IR_ULE:
    r = wide ? ua <= ub : auw <= buw;
    break;
  case IR_UGT:
    r = wide ? ua > ub : auw > buw;
    break;
  case IR_UGE:
    r = wide ? ua >= ub : auw >= buw;
    break;
  default:
    return -1;
  }
  *out = r ? 1 : 0;
  return 0;
}

static int fold_inst(const IrInst *in, IrValue *out) {
  IrValue a = in->a, b = in->b;
  if (!in->dest.temp)
    return -1;
  if (in->op == IR_COPY) {
    if (a.temp)
      return -1;
    return retag_const(in->dest.type, a, out);
  }
  if (in->op == IR_PHI) {
    if (in->nphi == 0)
      return -1;
    IrValue first = in->phi[0].value;
    if (first.temp == in->dest.temp)
      return -1;
    for (size_t k = 1; k < in->nphi; k++) {
      if (!value_same(first, in->phi[k].value))
        return -1;
    }
    if (first.type != in->dest.type)
      return -1;
    *out = first;
    return 0;
  }
  if (!is_imm(a))
    return -1;
  if (a.type == IR_S || a.type == IR_D)
    return -1;
  if (in->op == IR_NEG) {
    uint64_t v = (uint64_t)0 - (uint64_t)a.imm;
    *out = ir_imm(in->dest.type, norm_value(in->dest.type, v));
    return out->type == IR_INVALID ? -1 : 0;
  }
  if (in->op == IR_EXT || in->op == IR_EXTU) {
    int64_t v;
    if (a.type != IR_W)
      return -1;
    if (in->op == IR_EXT)
      v = (int32_t)a.imm;
    else
      v = (uint32_t)a.imm;
    *out = ir_imm(in->dest.type, v);
    return out->type == IR_INVALID ? -1 : 0;
  }
  if (in->op == IR_TRUNC) {
    if (a.type != IR_L && a.type != IR_PTR)
      return -1;
    *out = ir_imm(IR_W, norm_value(IR_W, (uint64_t)a.imm));
    return out->type == IR_INVALID ? -1 : 0;
  }
  if (in->op >= IR_ADD && in->op <= IR_SAR) {
    int64_t v;
    if (!is_imm(b) || a.type != b.type || a.type != in->dest.type)
      return -1;
    if (fold_binary(in->op, a.type, a.imm, b.imm, &v) != 0)
      return -1;
    *out = ir_imm(in->dest.type, v);
    return out->type == IR_INVALID ? -1 : 0;
  }
  if (in->op >= IR_EQ && in->op <= IR_UGE) {
    int64_t v;
    if (!is_imm(b) || a.type != b.type || in->dest.type != IR_W)
      return -1;
    if (fold_compare(in->op, a.type, a.imm, b.imm, &v) != 0)
      return -1;
    *out = ir_imm(IR_W, v);
    return out->type == IR_INVALID ? -1 : 0;
  }
  return -1;
}

int opt_pass_constfold_func(PassContext *ctx, IrFunction *f) {
  if (!ctx || !f)
    return -1;
  int changed = 0;
  /* single sweep; module wrapper drives fixpoint */
  IR_FOREACH_BLOCK(f, b) {
    IR_FOREACH_INST_SAFE(b, in, next) {
      IrValue folded;
      if (fold_inst(in, &folded) == 0 &&
          ir_replace_inst(b, in, folded) == 0) {
        changed = 1;
      }
    }
  }
  return changed;
}

int opt_pass_constfold(IrModule *m) {
  if (!m)
    return -1;
  PassContext *ctx = pass_context_new(m);
  if (!ctx)
    return -1;
  int changed = 1;
  while (changed) {
    changed = 0;
    IR_FOREACH_FUNCTION(m, f) {
      pass_context_set_function(ctx, f);
      int r = opt_pass_constfold_func(ctx, f);
      if (r < 0) {
        analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
        pass_context_free(ctx);
        return -1;
      }
      if (r > 0)
        changed = 1;
    }
  }
  analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
  pass_context_free(ctx);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Algebraic simplification                                            */
/* ------------------------------------------------------------------ */

int opt_pass_instcombine_func(PassContext *ctx, IrFunction *f) {
  if (!ctx || !f)
    return -1;
  int changed = 0;
  IR_FOREACH_BLOCK(f, b) {
    IR_FOREACH_INST_SAFE(b, in, next) {
      IrValue a = in->a, bv = in->b, repl;
          int have = 0;
          if (in->dest.temp) {
            if (a.type != IR_S && a.type != IR_D && in->op >= IR_ADD &&
                in->op <= IR_SAR && a.type == in->dest.type &&
                bv.type == in->dest.type) {
              int a0 = is_imm(a) && a.imm == 0;
              int b0 = is_imm(bv) && bv.imm == 0;
              int a1 = is_imm(a) && a.imm == 1;
              int b1 = is_imm(bv) && bv.imm == 1;
              int am1 = is_imm(a) && a.imm == -1;
              int bm1 = is_imm(bv) && bv.imm == -1;
              int same = value_same(a, bv);
              switch (in->op) {
              case IR_ADD:
                if (b0) {
                  repl = a;
                  have = 1;
                } else if (a0) {
                  repl = bv;
                  have = 1;
                }
                break;
              case IR_SUB:
                if (b0) {
                  repl = a;
                  have = 1;
                } else if (same) {
                  repl = zero_of(in->dest.type);
                  have = 1;
                }
                break;
              case IR_MUL:
                if (a0 || b0) {
                  repl = zero_of(in->dest.type);
                  have = 1;
                } else if (b1) {
                  repl = a;
                  have = 1;
                } else if (a1) {
                  repl = bv;
                  have = 1;
                }
                break;
              case IR_DIV:
              case IR_UDIV:
                if (b1) {
                  repl = a;
                  have = 1;
                }
                break;
              case IR_REM:
              case IR_UREM:
                if (b1) {
                  repl = zero_of(in->dest.type);
                  have = 1;
                }
                break;
              case IR_AND:
                if (a0 || b0) {
                  repl = zero_of(in->dest.type);
                  have = 1;
                } else if (bm1) {
                  repl = a;
                  have = 1;
                } else if (am1) {
                  repl = bv;
                  have = 1;
                } else if (same) {
                  repl = a;
                  have = 1;
                }
                break;
              case IR_OR:
                if (b0) {
                  repl = a;
                  have = 1;
                } else if (a0) {
                  repl = bv;
                  have = 1;
                } else if (same) {
                  repl = a;
                  have = 1;
                } else if (am1 || bm1) {
                  repl = ir_imm(in->dest.type, -1);
                  have = 1;
                }
                break;
              case IR_XOR:
                if (b0) {
                  repl = a;
                  have = 1;
                } else if (a0) {
                  repl = bv;
                  have = 1;
                } else if (same) {
                  repl = zero_of(in->dest.type);
                  have = 1;
                }
                break;
              case IR_SHL:
              case IR_SHR:
              case IR_SAR:
                if (b0) {
                  repl = a;
                  have = 1;
                }
                break;
              default:
                break;
              }
            } else if (a.type != IR_S && a.type != IR_D && in->op >= IR_EQ &&
                       in->op <= IR_UGE && in->dest.type == IR_W &&
                       value_same(a, bv)) {
              int truth =
                  (in->op == IR_EQ || in->op == IR_LE || in->op == IR_GE ||
                   in->op == IR_ULE || in->op == IR_UGE);
              repl = ir_imm(IR_W, truth ? 1 : 0);
              have = 1;
            }
          }
          if (have && repl.type == in->dest.type &&
              ir_replace_inst(b, in, repl) == 0)
            changed = 1;
    }
  }
  return changed;
}

int opt_pass_instcombine(IrModule *m) {
  if (!m)
    return -1;
  PassContext *ctx = pass_context_new(m);
  if (!ctx)
    return -1;
  int changed = 1;
  while (changed) {
    changed = 0;
    IR_FOREACH_FUNCTION(m, f) {
      pass_context_set_function(ctx, f);
      int r = opt_pass_instcombine_func(ctx, f);
      if (r < 0) {
        analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
        pass_context_free(ctx);
        return -1;
      }
      if (r > 0)
        changed = 1;
    }
  }
  analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
  pass_context_free(ctx);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Copy propagation                                                    */
/* ------------------------------------------------------------------ */

int opt_pass_copyprop_func(PassContext *ctx, IrFunction *f) {
  if (!ctx || !f)
    return -1;
  int changed = 0;
  IR_FOREACH_BLOCK(f, b) {
    IR_FOREACH_INST_SAFE(b, in, next) {
      IrValue repl;
      if (in->op == IR_COPY && in->dest.temp &&
          retag_const(in->dest.type, in->a, &repl) == 0 &&
          !(repl.temp && repl.temp == in->dest.temp) &&
          ir_replace_inst(b, in, repl) == 0)
        changed = 1;
    }
  }
  return changed;
}

int opt_pass_copyprop(IrModule *m) {
  if (!m)
    return -1;
  PassContext *ctx = pass_context_new(m);
  if (!ctx)
    return -1;
  int changed = 1;
  while (changed) {
    changed = 0;
    IR_FOREACH_FUNCTION(m, f) {
      pass_context_set_function(ctx, f);
      int r = opt_pass_copyprop_func(ctx, f);
      if (r < 0) {
        analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
        pass_context_free(ctx);
        return -1;
      }
      if (r > 0)
        changed = 1;
    }
  }
  analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
  pass_context_free(ctx);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Dead code elimination                                               */
/* ------------------------------------------------------------------ */

static int dce_is_root(IrOp op) {
  return op == IR_STORE || op == IR_CALL || op == IR_VASTART ||
         op == IR_VAEND || op == IR_VAARG;
}

static void dce_mark_value(IrValue v, unsigned char *live, size_t n,
                           size_t *stack, size_t *top) {
  size_t id;
  if (!v.temp || temp_id_of(v, n, &id) != 0)
    return;
  if (!live[id]) {
    live[id] = 1;
    stack[(*top)++] = id;
  }
}

static void dce_mark_uses(IrInst *in, unsigned char *live, size_t n,
                          size_t *stack, size_t *top) {
  if (in->op == IR_PHI) {
    for (size_t k = 0; k < in->nphi; k++)
      dce_mark_value(in->phi[k].value, live, n, stack, top);
    return;
  }
  dce_mark_value(in->a, live, n, stack, top);
  dce_mark_value(in->b, live, n, stack, top);
  dce_mark_value(in->callee_val, live, n, stack, top);
  for (size_t k = 0; k < in->nargs; k++)
    dce_mark_value(in->args[k], live, n, stack, top);
}

int opt_pass_dce_func(PassContext *ctx, IrFunction *f) {
  if (!ctx || !f)
    return -1;
  int changed = 0;
  size_t n = ir_temp_count(f);
    IrInst **defs = n ? qcc_calloc_array(n, sizeof(*defs)) : NULL;
    unsigned char *live = n ? qcc_calloc_array(n, 1) : NULL;
    size_t *stack = n ? qcc_malloc_array(n, sizeof(*stack)) : NULL;
    size_t top = 0;
    if (n && (!defs || !live || !stack)) {
      free(defs);
      free(live);
      free(stack);
      return -1;
    }
    for (IrBlock *b = f->first; b; b = b->next) {
      for (IrInst *in = b->first; in; in = in->next) {
        size_t id;
        if (in->dest.temp && temp_id_of(in->dest, n, &id) == 0)
          defs[id] = in;
      }
    }
    for (IrBlock *b = f->first; b; b = b->next) {
      if ((b->term == IR_RET || b->term == IR_JNZ) && b->value.temp)
        dce_mark_value(b->value, live, n, stack, &top);
      for (IrInst *in = b->first; in; in = in->next)
        if (dce_is_root(in->op))
          dce_mark_uses(in, live, n, stack, &top);
    }
    while (top) {
      size_t id = stack[--top];
      IrInst *def = id < n ? defs[id] : NULL;
      if (def)
        dce_mark_uses(def, live, n, stack, &top);
    }
    for (IrBlock *b = f->first; b; b = b->next) {
      IrInst *in = b->first;
      while (in) {
        IrInst *next = in->next;
        size_t id;
        int used =
            in->dest.temp && temp_id_of(in->dest, n, &id) == 0 && live[id];
        if (!dce_is_root(in->op) && !used) {
          if (ir_erase_inst(b, in) != 0) {
            free(defs);
            free(live);
            free(stack);
            return -1;
          }
          changed = 1;
        }
        in = next;
      }
    }
    free(defs);
    free(live);
    free(stack);
  return changed;
}

int opt_pass_dce(IrModule *m) {
  if (!m)
    return -1;
  PassContext *ctx = pass_context_new(m);
  if (!ctx)
    return -1;
  int changed = 1;
  while (changed) {
    changed = 0;
    IR_FOREACH_FUNCTION(m, f) {
      pass_context_set_function(ctx, f);
      int r = opt_pass_dce_func(ctx, f);
      if (r < 0) {
        analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
        pass_context_free(ctx);
        return -1;
      }
      if (r > 0)
        changed = 1;
    }
  }
  analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
  pass_context_free(ctx);
  return 0;
}

/* ------------------------------------------------------------------ */
/* CFG simplification                                                  */
/* ------------------------------------------------------------------ */

static void remove_phi_pred(IrFunction *f, IrBlock *pred) {
  for (IrBlock *b = f->first; b; b = b->next) {
    for (IrInst *in = b->first; in; in = in->next) {
      if (in->op != IR_PHI)
        continue;
      for (size_t k = 0; k < in->nphi;) {
        if (in->phi[k].block == pred) {
          ir_phi_remove_arg(b, in, pred);
        } else {
          k++;
        }
      }
    }
  }
}

static int fanin_name_used(IrFunction *f, const char *name) {
  for (IrBlock *b = f->first; b; b = b->next)
    if (!strcmp(b->name, name))
      return 1;
  return 0;
}

static int split_block_fanin(IrFunction *f, IrBlock *s, IrBlock **group,
                             size_t ng) {
  char name[64];
  unsigned serial = 0;
  IrBlock *m;
  IrInst *phi;
  do {
    snprintf(name, sizeof name, "fanin%u", serial++);
  } while (fanin_name_used(f, name));
  m = ir_block(f, name);
  if (!m)
    return -1;
  for (phi = s->first; phi && phi->op == IR_PHI; phi = phi->next) {
    IrValue dest = ir_temp(f, phi->dest.type);
    IrInst *merged;
    IrPhiArg *kept;
    size_t keep = 0;
    if (dest.type == IR_INVALID)
      return -1;
    merged = ir_phi_front(m, dest, 0, NULL);
    if (!merged)
      return -1;
    kept = qcc_malloc_array(phi->nphi + 1, sizeof(*kept));
    if (!kept)
      return -1;
    for (size_t k = 0; k < phi->nphi; k++) {
      IrPhiArg a = phi->phi[k];
      int in_group = 0;
      for (size_t j = 0; j < ng; j++)
        if (a.block == group[j]) {
          in_group = 1;
          break;
        }
      if (in_group) {
        if (ir_phi_add_arg(m, merged, a.block, a.value) != 0) {
          free(kept);
          return -1;
        }
      } else {
        kept[keep++] = a;
      }
    }
    kept[keep].block = m;
    kept[keep].value = dest;
    keep++;
    free(phi->phi);
    phi->phi = kept;
    phi->nphi = keep;
  }
  if (ir_jmp(m, s) != 0)
    return -1;
  for (size_t j = 0; j < ng; j++) {
    IrBlock *p = group[j];
    if (p->term == IR_JMP) {
      if (p->target != s)
        return -1;
      p->target = m;
    } else if (p->term == IR_JNZ) {
      if (p->target == s)
        p->target = m;
      if (p->otherwise == s)
        p->otherwise = m;
      if (p->target != m && p->otherwise != m)
        return -1;
    } else {
      return -1;
    }
  }
  return 0;
}

#define QCC_MAX_FANIN 60

static int split_function_fanin(IrFunction *f) {
  int any_changed = 0;
  for (;;) {
    Cfg *cfg = NULL;
    IrBlock *target = NULL;
    IrBlock **group = NULL;
    size_t npreds = 0;
    size_t ng = 0;
    if (cfg_create(f, &cfg) != 0)
      return -1;
    for (size_t i = 0; i < cfg->count; i++) {
      if (cfg->nodes[i].npreds > QCC_MAX_FANIN) {
        target = cfg->nodes[i].block;
        npreds = cfg->nodes[i].npreds;
        break;
      }
    }
    if (!target) {
      cfg_destroy(cfg);
      return any_changed ? 1 : 0;
    }
    ng = npreds - (QCC_MAX_FANIN - 1);
    if (ng > QCC_MAX_FANIN - 1)
      ng = QCC_MAX_FANIN - 1;
    group = qcc_malloc_array(ng, sizeof(*group));
    if (!group) {
      cfg_destroy(cfg);
      return -1;
    }
    for (size_t i = 0; i < cfg->count; i++)
      if (cfg->nodes[i].block == target) {
        for (size_t j = 0; j < ng; j++)
          group[j] = cfg->nodes[i].pred_list[j];
        break;
      }
    cfg_destroy(cfg);
    if (split_block_fanin(f, target, group, ng) != 0) {
      free(group);
      return -1;
    }
    free(group);
    any_changed = 1;
  }
}

static int simplify_function(IrFunction *f) {
  int any_changed = 0;
  for (;;) {
    Cfg *cfg = NULL;
    int changed = 0;
    if (cfg_create(f, &cfg) != 0)
      return -1;
    for (IrBlock *b = f->first; b; b = b->next) {
      if (b->term == IR_JNZ) {
        if (b->target == b->otherwise) {
          if (ir_fold_jnz(b, 1) != 0) {
            cfg_destroy(cfg);
            return -1;
          }
          changed = 1;
        } else if (!b->value.temp && !b->value.global) {
          if (ir_fold_jnz(b, b->value.imm != 0) != 0) {
            cfg_destroy(cfg);
            return -1;
          }
          changed = 1;
        }
      }
    }
    if (changed) {
      any_changed = 1;
      cfg_destroy(cfg);
      continue;
    }
    if (cfg->reachable < cfg->count) {
      IrBlock **dead = qcc_malloc_array(cfg->count, sizeof(*dead));
      size_t ndead = 0;
      if (!dead) {
        cfg_destroy(cfg);
        return -1;
      }
      for (size_t i = 0; i < cfg->count; i++)
        if (!cfg->nodes[i].reachable)
          dead[ndead++] = cfg->nodes[i].block;
      for (size_t i = 0; i < ndead; i++)
        remove_phi_pred(f, dead[i]);
      for (size_t i = 0; i < ndead; i++)
        if (ir_block_remove(f, dead[i]) != 0) {
          free(dead);
          cfg_destroy(cfg);
          return -1;
        }
      free(dead);
      cfg_destroy(cfg);
      any_changed = 1;
      continue;
    }
    cfg_destroy(cfg);
    break;
  }
  int sf = split_function_fanin(f);
  if (sf < 0)
    return -1;
  if (sf == 1)
    any_changed = 1;
  return any_changed ? 1 : 0;
}

int opt_pass_cfg_simplify_func(PassContext *ctx, IrFunction *f) {
  if (!ctx || !f)
    return -1;
  int r = simplify_function(f);
  if (r < 0)
    return -1;
  int changed = 0;
  if (r == 1)
    changed = 1;
  return changed;
}

int opt_pass_cfg_simplify(IrModule *m) {
  if (!m)
    return -1;
  PassContext *ctx = pass_context_new(m);
  if (!ctx)
    return -1;
  int changed = 1;
  while (changed) {
    changed = 0;
    IR_FOREACH_FUNCTION(m, f) {
      pass_context_set_function(ctx, f);
      int r = opt_pass_cfg_simplify_func(ctx, f);
      if (r < 0) {
        analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
        pass_context_free(ctx);
        return -1;
      }
      if (r > 0)
        changed = 1;
    }
  }
  analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
  pass_context_free(ctx);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Mem2reg                                                             */
/* ------------------------------------------------------------------ */

typedef struct MemSlot {
  IrValue addr;
  IrInst *alloc;
  IrType type;
  int used;
  int promotable;
} MemSlot;

static int slot_record_type(MemSlot *s, IrType type) {
  if (type != IR_W && type != IR_L && type != IR_PTR) {
    s->promotable = 0;
    return 0;
  }
  if (s->type == IR_INVALID)
    s->type = type;
  else if (s->type != type)
    s->promotable = 0;
  return 0;
}

static void scan_slot(MemSlot *s, IrFunction *f) {
  const IrTemp *addr = s->addr.temp;
  s->used = 0;
  s->promotable = 1;
  s->type = IR_INVALID;
  for (IrBlock *b = f->first; b; b = b->next) {
    for (IrInst *in = b->first; in; in = in->next) {
      if (in->op == IR_ALLOC) {
        if (in->dest.temp != addr && (in->a.temp == addr || in->b.temp == addr))
          s->promotable = 0;
        continue;
      }
      if (in->op == IR_LOAD) {
        if (in->b.temp == addr)
          s->promotable = 0;
        if (in->a.temp == addr) {
          s->used = 1;
          if (in->mem_width == 1 || in->mem_width == 2 || in->mem_width == 8)
            s->promotable = 0;
          slot_record_type(s, in->dest.type);
        }
        continue;
      }
      if (in->op == IR_STORE) {
        if (in->a.temp == addr) {
          s->promotable = 0; /* address escapes as a stored value */
        }
        if (in->b.temp == addr) {
          s->used = 1;
          if (in->mem_width == 1 || in->mem_width == 2 || in->mem_width == 8)
            s->promotable = 0;
          slot_record_type(s, in->a.type);
        }
        continue;
      }
      if (in->op == IR_PHI) {
        for (size_t k = 0; k < in->nphi; k++)
          if (in->phi[k].value.temp == addr)
            s->promotable = 0;
        continue;
      }
      if (in->op == IR_CALL) {
        if (in->indirect && in->callee_val.temp == addr)
          s->promotable = 0;
        for (size_t k = 0; k < in->nargs; k++)
          if (in->args[k].temp == addr)
            s->promotable = 0;
        continue;
      }
      if (in->a.temp == addr || in->b.temp == addr)
        s->promotable = 0;
    }
    if ((b->term == IR_RET || b->term == IR_JNZ) && b->value.temp == addr)
      s->promotable = 0;
  }
  if (s->promotable && s->used) {
    int64_t size = s->alloc ? s->alloc->b.imm : 0;
    if (s->type == IR_W && (size <= 0 || size > 4))
      s->promotable = 0;
    else if ((s->type == IR_L || s->type == IR_PTR) && (size <= 0 || size > 8))
      s->promotable = 0;
  }
}

static int mem2reg_function(IrFunction *f) {
  size_t nslots = 0, nlist = 0, i = 0;
  MemSlot *slots = NULL;
  SsaSlot *list = NULL;
  int rc = -1;

  for (IrInst *in = f->first->first; in; in = in->next)
    if (in->op == IR_ALLOC && in->dest.temp && in->dest.type == IR_PTR)
      nslots++;
  if (!nslots)
    return 0;
  slots = qcc_calloc_array(nslots, sizeof(*slots));
  if (!slots)
    return -1;
  for (IrInst *in = f->first->first; in; in = in->next) {
    if (in->op == IR_ALLOC && in->dest.temp && in->dest.type == IR_PTR) {
      slots[i].addr = in->dest;
      slots[i].alloc = in;
      i++;
    }
  }
  for (i = 0; i < nslots; i++)
    scan_slot(&slots[i], f);
  list = qcc_calloc_array(nslots, sizeof(*list));
  if (!list)
    goto done;
  for (i = 0; i < nslots; i++) {
    MemSlot *s = &slots[i];
    if (!s->promotable)
      continue;
    if (!s->used) {
      list[nlist].alloc = s->alloc;
      list[nlist].type = IR_INVALID;
      nlist++;
    } else if (s->type != IR_INVALID) {
      list[nlist].alloc = s->alloc;
      list[nlist].type = s->type;
      nlist++;
    }
  }
  if (nlist && ssa_construct_function(f, list, nlist) != 0)
    goto done;
  rc = (nlist > 0) ? 1 : 0;

done:
  free(list);
  free(slots);
  return rc;
}

int opt_pass_mem2reg_func(PassContext *ctx, IrFunction *f) {
  if (!ctx || !f)
    return -1;
  int r = mem2reg_function(f);
  if (r < 0)
    return -1;
  int changed = 0;
  if (r == 1)
    changed = 1;
  return changed;
}

int opt_pass_mem2reg(IrModule *m) {
  if (!m)
    return -1;
  PassContext *ctx = pass_context_new(m);
  if (!ctx)
    return -1;
  int changed = 1;
  while (changed) {
    changed = 0;
    IR_FOREACH_FUNCTION(m, f) {
      pass_context_set_function(ctx, f);
      int r = opt_pass_mem2reg_func(ctx, f);
      if (r < 0) {
        analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
        pass_context_free(ctx);
        return -1;
      }
      if (r > 0)
        changed = 1;
    }
  }
  analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
  pass_context_free(ctx);
  return 0;
}

/* Module reachability. Only exports are roots: private definitions that
 * reference one another do not keep an otherwise unused cycle alive. */
typedef struct GlobalDef {
  const char *name;
  IrFunction *function;
  IrData *data;
  size_t index;
  struct GlobalDef *next;
} GlobalDef;

typedef struct {
  GlobalDef *defs, *pending;
  size_t count;
  unsigned char *live;
} GlobalDce;

static int compare_global(const void *a, const void *b) {
  const GlobalDef *x = a, *y = b;
  return strcmp(x->name, y->name);
}

static void mark_global(GlobalDce *ctx, GlobalDef *def) {
  if (ctx->live[def->index])
    return;
  ctx->live[def->index] = 1;
  def->next = ctx->pending;
  ctx->pending = def;
}

static void mark_reference(GlobalDce *ctx, const char *name) {
  if (!name)
    return;
  GlobalDef key = {.name = name};
  GlobalDef *def =
      bsearch(&key, ctx->defs, ctx->count, sizeof *def, compare_global);
  if (def) /* References to definitions in other units need no traversal. */
    mark_global(ctx, def);
}

static void mark_function_refs(GlobalDce *ctx, const IrFunction *f) {
  for (IrBlock *b = f->first; b; b = b->next) {
    mark_reference(ctx, b->value.global);
    for (IrInst *in = b->first; in; in = in->next) {
      mark_reference(ctx, in->a.global);
      mark_reference(ctx, in->b.global);
      mark_reference(ctx, in->callee);
      mark_reference(ctx, in->callee_val.global);
      for (size_t i = 0; i < in->nargs; i++)
        mark_reference(ctx, in->args[i].global);
      for (size_t i = 0; i < in->nphi; i++)
        mark_reference(ctx, in->phi[i].value.global);
    }
  }
}

int opt_pass_global_dce(IrModule *m) {
  if (!m)
    return -1;
  GlobalDce ctx = {0};
  for (IrFunction *f = m->first; f; f = f->next)
    ctx.count++;
  ctx.count += m->data_count;
  if (!ctx.count)
    return 0;

  ctx.defs = qcc_calloc_array(ctx.count, sizeof *ctx.defs);
  ctx.live = qcc_calloc_array(ctx.count, sizeof *ctx.live);
  if (!ctx.defs || !ctx.live) {
    free(ctx.defs);
    free(ctx.live);
    return -1;
  }

  /* Sort the lookup table, retaining original indices for the sweep. */
  size_t n = 0;
  for (IrFunction *f = m->first; f; f = f->next) {
    ctx.defs[n] = (GlobalDef){.name = f->name, .function = f, .index = n};
    n++;
  }
  for (IrData *d = m->data_first; d; d = d->next) {
    ctx.defs[n] = (GlobalDef){.name = d->name, .data = d, .index = n};
    n++;
  }
  qsort(ctx.defs, n, sizeof *ctx.defs, compare_global);
  for (size_t i = 0; i < n; i++) {
    GlobalDef *def = &ctx.defs[i];
    if (def->function ? def->function->exported : def->data->exported)
      mark_global(&ctx, def);
  }
  while (ctx.pending) {
    GlobalDef *def = ctx.pending;
    ctx.pending = def->next;
    if (def->function)
      mark_function_refs(&ctx, def->function);
    else
      for (IrDataPatch *p = def->data->patches; p; p = p->next)
        mark_reference(&ctx, p->symbol);
  }
  ir_module_prune(m, ctx.live);
  free(ctx.live);
  free(ctx.defs);
  return 0;
}

int opt_pass_global_dce_func(PassContext *ctx, IrFunction *f) {
  (void)ctx;
  (void)f;
  /* Module-level pass; per-function work is a no-op. */
  return 0;
}
