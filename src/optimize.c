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
      pass_context_set_changed(ctx, 0);
      int r = p->run_func(ctx, f);
      ir_temp_cleanup(f);
      if (r < 0)
        return -1;
      if (r > 0)
        any_changed = 1;
    }
    return any_changed ? 1 : 0;
  } else if (p->run_module) {
    int r = p->run_module(m);
    IR_FOREACH_FUNCTION(m, f)
      ir_temp_cleanup(f);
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
      opt_registry_add_func(r, "strength-reduce",
                            opt_pass_strength_reduce_func) != 0 ||
      opt_registry_add_func(r, "cse", opt_pass_cse_func) != 0 ||
      opt_registry_add_func(r, "licm", opt_pass_licm_func) != 0 ||
      opt_registry_add(r, "inline", opt_pass_inline) != 0 ||
      opt_registry_add_func(r, "dce", opt_pass_dce_func) != 0 ||
      opt_registry_add(r, "global-dce", opt_pass_global_dce) != 0)
    return -1;
  return 0;
}

int opt_run_default(IrModule *m) {
  return opt_run_default_with_trace(m, 0);
}

int opt_run_default_with_trace(IrModule *m, int trace_passes) {
  static const OptPass early[] = {
      {"inline", NULL, opt_pass_inline},
      {"cfg-simplify", opt_pass_cfg_simplify_func, NULL},
      {"constfold", opt_pass_constfold_func, NULL},
      {"instcombine", opt_pass_instcombine_func, NULL},
      {"copyprop", opt_pass_copyprop_func, NULL},
      {"mem2reg", opt_pass_mem2reg_func, NULL},
      {"dce", opt_pass_dce_func, NULL},
      {"inline", NULL, opt_pass_inline},
  };
  static const OptPass loops[] = {
      {"loop-vectorize", NULL, opt_pass_loop_vectorize},
      {"loop-unroll", NULL, opt_pass_loop_unroll},
  };
  static const OptPass late[] = {
      {"cse", opt_pass_cse_func, NULL},
      {"strength-reduce", opt_pass_strength_reduce_func, NULL},
      {"licm", opt_pass_licm_func, NULL},
      {"dce", opt_pass_dce_func, NULL},
  };
  static const OptPass tail[] = {
      {"global-dce", NULL, opt_pass_global_dce},
  };
  if (!m)
    return -1;
  PassContext *ctx = pass_context_new(m);
  if (!ctx)
    return -1;
  pass_context_set_trace(ctx, trace_passes);
  int status = -1;
  /* Scalar cleanup reaches its own fixed point before the structural loop
   * passes run; post-loop cleanup must not disturb vectorizer patterns. */
  for (size_t i = 0; i < sizeof(early) / sizeof(*early); i++) {
    IR_TRACE(ctx, "pass: %s", early[i].name);
    int r;
    do {
      r = run_pass_entry(&early[i], m, ctx);
    } while (r > 0);
    if (r < 0)
      goto done;
  }
  pass_context_set_function(ctx, NULL);
  for (size_t i = 0; i < sizeof(loops) / sizeof(*loops); i++) {
    IR_TRACE(ctx, "pass: %s", loops[i].name);
    if (run_pass_entry(&loops[i], m, ctx) < 0)
      goto done;
  }
  for (size_t i = 0; i < sizeof(late) / sizeof(*late); i++) {
    IR_TRACE(ctx, "pass: %s", late[i].name);
    int r;
    do {
      r = run_pass_entry(&late[i], m, ctx);
    } while (r > 0);
    if (r < 0)
      goto done;
  }
  for (size_t i = 0; i < sizeof(tail) / sizeof(*tail); i++) {
    IR_TRACE(ctx, "pass: %s", tail[i].name);
    if (run_pass_entry(&tail[i], m, ctx) < 0)
      goto done;
  }
  status = 0;
done:
  pass_context_free(ctx);
  return status;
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

static int replace_match(IrBlock *b, IrInst *in, void *data) {
  return ir_replace_inst(b, in, *(IrValue *)data);
}

static int rewrite_function(PassContext *ctx, IrFunction *f,
                            ir_inst_match_fn match, const char *name) {
  if (!ctx || !f)
    return -1;
  size_t count = 0;
  IR_FOREACH_BLOCK(f, b) {
    IrValue replacement;
    int n = ir_rewrite_insts(b, match, replace_match, &replacement);
    if (n < 0)
      return -1;
    count += (size_t)n;
  }
  if (count) {
    pass_context_set_changed(ctx, 1);
    IR_TRACE(ctx, "%s: rewrote %zu instructions in %s", name, count, f->name);
  }
  return count != 0;
}

static int fold_copy(const IrInst *in, IrValue *out) {
  return !in->a.temp && retag_const(in->dest.type, in->a, out) == 0;
}

static int fold_phi(const IrInst *in, IrValue *out) {
  if (!in->nphi)
    return 0;
  *out = in->phi[0].value;
  for (size_t k = 1; k < in->nphi; k++)
    if (!value_same(*out, in->phi[k].value))
      return 0;
  return 1;
}

static int integer_constant(IrValue v) {
  return is_imm(v) && (v.type == IR_W || v.type == IR_L || v.type == IR_PTR);
}

static int fold_neg(const IrInst *in, IrValue *out) {
  if (!integer_constant(in->a))
    return 0;
  *out = ir_imm(in->dest.type, norm_value(in->dest.type, -(uint64_t)in->a.imm));
  return 1;
}

static int fold_extend(const IrInst *in, IrValue *out) {
  if (!is_imm(in->a) || in->a.type != IR_W)
    return 0;
  int64_t v = in->op == IR_EXT ? (int64_t)(int32_t)in->a.imm
                               : (int64_t)(uint32_t)in->a.imm;
  *out = ir_imm(in->dest.type, v);
  return 1;
}

static int fold_truncate(const IrInst *in, IrValue *out) {
  if (!is_imm(in->a) || (in->a.type != IR_L && in->a.type != IR_PTR))
    return 0;
  *out = ir_imm(IR_W, norm_value(IR_W, (uint64_t)in->a.imm));
  return 1;
}

static int fold_pair(const IrInst *in, IrValue *out) {
  IrValue a = in->a, b = in->b;
  int64_t v;
  if (!integer_constant(a) || !is_imm(b) || a.type != b.type)
    return 0;
  if (in->op >= IR_EQ) {
    if (in->dest.type != IR_W || fold_compare(in->op, a.type, a.imm, b.imm, &v))
      return 0;
  } else if (a.type != in->dest.type || fold_binary(in->op, a.type, a.imm, b.imm, &v))
    return 0;
  *out = ir_imm(in->dest.type, v);
  return 1;
}

static int match_fold(IrInst *in, void *data) {
  static const struct {
    IrOp first, last;
    int (*evaluate)(const IrInst *, IrValue *);
  } rules[] = {
      {IR_COPY, IR_COPY, fold_copy}, {IR_PHI, IR_PHI, fold_phi},
      {IR_ADD, IR_SAR, fold_pair},   {IR_EQ, IR_UGE, fold_pair},
      {IR_NEG, IR_NEG, fold_neg},    {IR_EXT, IR_EXTU, fold_extend},
      {IR_TRUNC, IR_TRUNC, fold_truncate},
  };
  IrValue *out = data;
  if (!in->dest.temp)
    return 0;
  for (size_t i = 0; i < sizeof(rules) / sizeof(*rules); i++)
    if (in->op >= rules[i].first && in->op <= rules[i].last)
      /* ir_replace_uses cannot substitute floating-point immediates. */
      return rules[i].evaluate(in, out) && out->type == in->dest.type &&
             out->temp != in->dest.temp && (!is_imm(*out) || integer_constant(*out));
  return 0;
}

int opt_pass_constfold_func(PassContext *ctx, IrFunction *f) {
  return rewrite_function(ctx, f, match_fold, "constfold");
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
        pass_context_free(ctx);
        return -1;
      }
      if (r > 0)
        changed = 1;
    }
  }
  pass_context_free(ctx);
  return 0;
}

/* ------------------------------------------------------------------ */
/* Algebraic simplification                                            */
/* ------------------------------------------------------------------ */

static int match_combine(IrInst *in, void *data) {
  enum Pattern { END, RIGHT_ZERO, EITHER_ZERO, RIGHT_ONE, EITHER_ONE,
                 EITHER_MASK, SAME };
  enum Result { LEFT, OTHER, ZERO, ONE, MASK };
  static const struct {
    enum Pattern pattern;
    enum Result result;
  } rules[][3] = {
      [IR_ADD] = {{EITHER_ZERO, OTHER}},
      [IR_SUB] = {{RIGHT_ZERO, LEFT}, {SAME, ZERO}},
      [IR_MUL] = {{EITHER_ZERO, ZERO}, {EITHER_ONE, OTHER}},
      [IR_DIV] = {{RIGHT_ONE, LEFT}},
      [IR_UDIV] = {{RIGHT_ONE, LEFT}},
      [IR_REM] = {{RIGHT_ONE, ZERO}},
      [IR_UREM] = {{RIGHT_ONE, ZERO}},
      [IR_AND] = {{EITHER_ZERO, ZERO}, {EITHER_MASK, OTHER}, {SAME, LEFT}},
      [IR_OR] = {{EITHER_ZERO, OTHER}, {SAME, LEFT}, {EITHER_MASK, MASK}},
      [IR_XOR] = {{EITHER_ZERO, OTHER}, {SAME, ZERO}},
      [IR_SHL] = {{RIGHT_ZERO, LEFT}},
      [IR_SHR] = {{RIGHT_ZERO, LEFT}},
      [IR_SAR] = {{RIGHT_ZERO, LEFT}},
      [IR_EQ] = {{SAME, ONE}}, [IR_NE] = {{SAME, ZERO}},
      [IR_LT] = {{SAME, ZERO}}, [IR_LE] = {{SAME, ONE}},
      [IR_GT] = {{SAME, ZERO}}, [IR_GE] = {{SAME, ONE}},
      [IR_ULT] = {{SAME, ZERO}}, [IR_ULE] = {{SAME, ONE}},
      [IR_UGT] = {{SAME, ZERO}}, [IR_UGE] = {{SAME, ONE}},
  };
  IrValue a = in->a, b = in->b, *out = data;
  IrType type = in->dest.type;
  if (!in->dest.temp || (unsigned)in->op >= sizeof(rules) / sizeof(*rules) ||
      a.type == IR_S || a.type == IR_D || a.type != b.type ||
      type != (in->op >= IR_EQ ? IR_W : a.type))
    return 0;
  for (size_t i = 0; i < sizeof(*rules) / sizeof(**rules); i++) {
    enum Pattern p = rules[in->op][i].pattern;
    IrValue other = a;
    if (p == END)
      break;
    if (p == SAME) {
      if (!value_same(a, b))
        continue;
    } else {
      int imm = p == EITHER_MASK ? -1 : (p == RIGHT_ONE || p == EITHER_ONE);
      if (!is_imm(b) || b.imm != imm) {
        if (p == RIGHT_ZERO || p == RIGHT_ONE || !is_imm(a) || a.imm != imm)
          continue;
        other = b;
      }
    }
    switch (rules[in->op][i].result) {
    case LEFT: *out = a; break;
    case OTHER: *out = other; break;
    case ZERO: *out = ir_imm(type, 0); break;
    case ONE: *out = ir_imm(type, 1); break;
    case MASK: *out = ir_imm(type, -1); break;
    }
    return out->temp != in->dest.temp;
  }
  return 0;
}

int opt_pass_instcombine_func(PassContext *ctx, IrFunction *f) {
  return rewrite_function(ctx, f, match_combine, "instcombine");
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
        pass_context_free(ctx);
        return -1;
      }
      if (r > 0)
        changed = 1;
    }
  }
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
        pass_context_free(ctx);
        return -1;
      }
      if (r > 0)
        changed = 1;
    }
  }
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
  size_t n = ir_temp_id_limit(f);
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
    for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
      for (IrInst *in = b->first; in; in = ir_inst_successor(in)) {
        size_t id;
        if (in->dest.temp && temp_id_of(in->dest, n, &id) == 0)
          defs[id] = in;
      }
    }
    for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
      if ((b->term == IR_RET || b->term == IR_JNZ) && b->value.temp)
        dce_mark_value(b->value, live, n, stack, &top);
      for (IrInst *in = b->first; in; in = ir_inst_successor(in))
        if (dce_is_root(in->op))
          dce_mark_uses(in, live, n, stack, &top);
    }
    while (top) {
      size_t id = stack[--top];
      IrInst *def = id < n ? defs[id] : NULL;
      if (def)
        dce_mark_uses(def, live, n, stack, &top);
    }
    for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
      IrInst *in = b->first;
      while (in) {
        IrInst *next = ir_inst_successor(in);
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
        pass_context_free(ctx);
        return -1;
      }
      if (r > 0)
        changed = 1;
    }
  }
  pass_context_free(ctx);
  return 0;
}

/* ------------------------------------------------------------------ */
/* CFG simplification                                                  */
/* ------------------------------------------------------------------ */

static void remove_phi_pred(IrFunction *f, IrBlock *pred) {
  for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
    for (IrInst *in = b->first; in; in = ir_inst_successor(in)) {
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
  for (IrBlock *b = f->first; b; b = ir_block_successor(b))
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
  for (phi = s->first; phi && phi->op == IR_PHI; phi = ir_inst_successor(phi)) {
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
    for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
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
        pass_context_free(ctx);
        return -1;
      }
      if (r > 0)
        changed = 1;
    }
  }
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
  for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
    for (IrInst *in = b->first; in; in = ir_inst_successor(in)) {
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

static int mem2reg_function(PassContext *ctx, IrFunction *f) {
  size_t nslots = 0, nlist = 0, i = 0;
  MemSlot *slots = NULL;
  SsaSlot *list = NULL;
  int rc = -1;

  for (IrInst *in = f->first->first; in; in = ir_inst_successor(in))
    if (in->op == IR_ALLOC && in->dest.temp && in->dest.type == IR_PTR)
      nslots++;
  if (!nslots)
    return 0;
  slots = qcc_calloc_array(nslots, sizeof(*slots));
  if (!slots)
    return -1;
  for (IrInst *in = f->first->first; in; in = ir_inst_successor(in)) {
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
  if (nlist) {
    const SsaView *view = ctx_ssa(ctx);
    if (!view || ssa_promote(f, view, list, nlist) != 0)
      goto done;
  }
  rc = (nlist > 0) ? 1 : 0;

done:
  free(list);
  free(slots);
  return rc;
}

int opt_pass_mem2reg_func(PassContext *ctx, IrFunction *f) {
  if (!ctx || !f)
    return -1;
  int r = mem2reg_function(ctx, f);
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
        pass_context_free(ctx);
        return -1;
      }
      if (r > 0)
        changed = 1;
    }
  }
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
  for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
    mark_reference(ctx, b->value.global);
    for (IrInst *in = b->first; in; in = ir_inst_successor(in)) {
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
  for (IrFunction *f = m->first; f; f = ir_func_successor(f))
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
  for (IrFunction *f = m->first; f; f = ir_func_successor(f)) {
    ctx.defs[n] = (GlobalDef){.name = f->name, .function = f, .index = n};
    n++;
  }
  for (IrData *d = m->data_first; d; d = ir_data_successor(d)) {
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

/* ------------------------------------------------------------------ */
/* Control-flow flattening (example transformation pass).              */
/* ------------------------------------------------------------------ */

static int cff_case_of(IrBlock **orig, size_t n, IrBlock *b) {
  for (size_t i = 0; i < n; i++)
    if (orig[i] == b)
      return (int)i;
  return -1;
}

/* Flattening routes every case block through the dispatcher, so after
 * the rewrite no original block dominates another. A use therefore still
 * verifies only when its definition is in the same block or in the entry
 * block (the entry executes first and dominates every case); parameters
 * count as entry definitions, matching ssa_verify. Returns 0 when the
 * use is safe, -1 when the pass must bail out. */
static int cff_use_safe(IrFunction *f, IrBlock *entry, IrBlock *const *defs,
                        size_t ntemps, IrBlock *use_block, IrValue v) {
  size_t id;
  IrBlock *def;
  if (!v.temp)
    return 0;
  if (ir_temp_owner(v.temp) != f)
    return -1;
  id = ir_temp_id(v.temp);
  if (id >= ntemps)
    return -1;
  def = defs[id];
  if (!def)
    return -1;
  return (def == use_block || def == entry) ? 0 : -1;
}

/* Conservative pre-checks beyond the phi bail: the entry block must end
 * in a branch and must not be a jump target (it keeps its instructions
 * and runs once, before dispatch), and every temp use must satisfy
 * cff_use_safe. Returns 1 when flattening must be skipped. */
static int cff_needs_bail(IrFunction *f) {
  IrBlock *entry = f->first;
  size_t ntemps = ir_temp_id_limit(f);
  IrBlock **defs = NULL;
  int bail = 0;

  if (!entry || (entry->term != IR_JMP && entry->term != IR_JNZ))
    return 1;
  if (ntemps) {
    defs = calloc(ntemps, sizeof(*defs));
    if (!defs)
      return 1;
  }

  for (IrParam *p = f->params; p && !bail; p = p->next) {
    size_t id;
    if (!p->value.temp || ir_temp_owner(p->value.temp) != f) {
      bail = 1;
      break;
    }
    id = ir_temp_id(p->value.temp);
    if (id >= ntemps || defs[id]) {
      bail = 1;
      break;
    }
    defs[id] = entry;
  }

  for (IrBlock *b = f->first; b && !bail; b = ir_block_successor(b)) {
    if (b->term == IR_JMP && b->target == entry)
      bail = 1;
    else if (b->term == IR_JNZ &&
             (b->target == entry || b->otherwise == entry))
      bail = 1;
  }

  for (IrBlock *b = f->first; b && !bail; b = ir_block_successor(b))
    for (IrInst *in = b->first; in && !bail; in = ir_inst_successor(in)) {
      size_t id;
      if (!in->dest.temp)
        continue;
      if (ir_temp_owner(in->dest.temp) != f) {
        bail = 1;
        break;
      }
      id = ir_temp_id(in->dest.temp);
      if (id >= ntemps || defs[id]) {
        bail = 1;
        break;
      }
      defs[id] = b;
    }

  for (IrBlock *b = f->first; b && !bail; b = ir_block_successor(b)) {
    if (cff_use_safe(f, entry, defs, ntemps, b, b->value) != 0) {
      bail = 1;
      break;
    }
    for (IrInst *in = b->first; in && !bail; in = ir_inst_successor(in)) {
      if (cff_use_safe(f, entry, defs, ntemps, b, in->a) != 0 ||
          cff_use_safe(f, entry, defs, ntemps, b, in->b) != 0 ||
          (in->indirect &&
           cff_use_safe(f, entry, defs, ntemps, b, in->callee_val) != 0))
        bail = 1;
      for (size_t k = 0; !bail && k < in->nargs; k++)
        if (cff_use_safe(f, entry, defs, ntemps, b, in->args[k]) != 0)
          bail = 1;
    }
  }

  free(defs);
  return bail;
}

int opt_pass_cff_func(PassContext *ctx, IrFunction *f) {
  if (!ctx || !f || !f->first)
    return -1;

  size_t nblocks = 0;
  for (IrBlock *b = f->first; b; b = ir_block_successor(b))
    nblocks++;
  if (nblocks <= 1)
    return 0;

  /* Conservative: bail on any phi (phi demotion is future work). */
  for (IrBlock *b = f->first; b; b = ir_block_successor(b))
    for (IrInst *i = b->first; i; i = ir_inst_successor(i))
      if (i->op == IR_PHI)
        return 0;

  /* ... and whenever a definition would stop dominating its use. */
  if (cff_needs_bail(f))
    return 0;

  IrTxn *txn = ir_txn_begin(f);
  if (!txn)
    return -1;

  IrBlock **orig = qcc_calloc_array(nblocks, sizeof(*orig));
  /* One cmp block per case beyond the first; the dispatcher itself
   * compares against case 1. */
  IrBlock **cmps = (nblocks > 2)
                       ? qcc_calloc_array(nblocks - 2, sizeof(*cmps))
                       : NULL;
  if (!orig || (nblocks > 2 && !cmps)) {
    free(orig);
    free(cmps);
    ir_txn_rollback(txn);
    ir_txn_free(txn);
    return -1;
  }
  size_t ni = 0;
  for (IrBlock *b = f->first; b; b = ir_block_successor(b))
    orig[ni++] = b;

  /* The entry block keeps its original instructions and terminator and
   * runs once before dispatch, so definitions made there (locals, the
   * stack guard, parameters) still dominate every case block. It gets
   * no case number; cases 1..N-1 cover the remaining blocks. */
  IrBlock *entry = orig[0];

  IrBlock *loopEnd = ir_block(f, "cff.loopend");
  if (!loopEnd)
    goto fail;

  for (size_t k = 2; k < nblocks; k++) {
    char name[32];
    snprintf(name, sizeof(name), "cff.cmp%zu", k);
    cmps[k - 2] = ir_block(f, name);
    if (!cmps[k - 2])
      goto fail;
  }

  IrBlock *dispatcher = ir_block(f, "cff.dispatch");
  if (!dispatcher)
    goto fail;

  IrValue sv = ir_temp(f, IR_PTR);
  if (!sv.temp)
    goto fail;

  /* Dispatcher: load sv, compare to 1, jnz -> case 1 or first cmp. */
  {
    IrValue t = ir_temp(f, IR_W);
    IrValue c = ir_temp(f, IR_W);
    if (!t.temp || !c.temp)
      goto fail;
    if (ir_load(dispatcher, t, sv) != 0)
      goto fail;
    if (ir_append(dispatcher, IR_EQ, c, t, ir_imm(IR_W, 1)) != 0)
      goto fail;
    IrBlock *nextCmp = (nblocks > 2) ? cmps[0] : loopEnd;
    if (ir_jnz(dispatcher, c, orig[1], nextCmp) != 0)
      goto fail;
  }

  /* cmp blocks for original blocks 2..N-1 (case 1 is the dispatcher). */
  for (size_t k = 2; k < nblocks; k++) {
    IrBlock *cb = cmps[k - 2];
    IrValue t = ir_temp(f, IR_W);
    IrValue c = ir_temp(f, IR_W);
    if (!t.temp || !c.temp)
      goto fail;
    if (ir_load(cb, t, sv) != 0)
      goto fail;
    if (ir_append(cb, IR_EQ, c, t, ir_imm(IR_W, (int64_t)k)) != 0)
      goto fail;
    IrBlock *nextCmp = (k + 1 < nblocks) ? cmps[k - 1] : loopEnd;
    if (ir_jnz(cb, c, orig[k], nextCmp) != 0)
      goto fail;
  }

  if (ir_jmp(loopEnd, dispatcher) != 0)
    goto fail;

  /* Prologue: allocate the state slot at the end of the entry block.
   * Builders only append to open blocks, so save the entry terminator,
   * reopen, append, then restore it; the rewrite loop below rewrites it
   * like any other block's, and control reaches the dispatcher through
   * a trampoline (or directly for a jump) with the successor case
   * already stored. */
  {
    IrTerm entry_term = entry->term;
    IrValue entry_value = entry->value;
    IrBlock *entry_target = entry->target;
    IrBlock *entry_otherwise = entry->otherwise;
    ir_open_block(entry);
    if (ir_alloc(entry, sv, 4) != 0)
      goto fail;
    if (ir_store(entry, ir_imm(IR_W, 0), sv) != 0)
      goto fail;
    entry->term = entry_term;
    entry->value = entry_value;
    entry->target = entry_target;
    entry->otherwise = entry_otherwise;
  }

  /* Rewrite each original block's terminator. */
  for (size_t i = 0; i < nblocks; i++) {
    IrBlock *b = orig[i];
    if (b->term == IR_RET)
      continue;
    if (b->term == IR_JMP) {
      IrBlock *succ = b->target;
      int succCase = cff_case_of(orig, nblocks, succ);
      if (succCase < 0)
        goto fail;
      ir_open_block(b);
      if (ir_store(b, ir_imm(IR_W, succCase), sv) != 0)
        goto fail;
      if (ir_jmp(b, loopEnd) != 0)
        goto fail;
    } else if (b->term == IR_JNZ) {
      IrValue cond = b->value;
      IrBlock *yes = b->target;
      IrBlock *no = b->otherwise;
      int yesCase = cff_case_of(orig, nblocks, yes);
      int noCase = cff_case_of(orig, nblocks, no);
      if (yesCase < 0 || noCase < 0)
        goto fail;
      ir_open_block(b);
      char yn[32], nn[32];
      snprintf(yn, sizeof(yn), "cff.yes%zu", i);
      snprintf(nn, sizeof(nn), "cff.no%zu", i);
      IrBlock *bYes = ir_block(f, yn);
      IrBlock *bNo = ir_block(f, nn);
      if (!bYes || !bNo)
        goto fail;
      if (ir_store(bYes, ir_imm(IR_W, yesCase), sv) != 0)
        goto fail;
      if (ir_jmp(bYes, loopEnd) != 0)
        goto fail;
      if (ir_store(bNo, ir_imm(IR_W, noCase), sv) != 0)
        goto fail;
      if (ir_jmp(bNo, loopEnd) != 0)
        goto fail;
      if (ir_jnz(b, cond, bYes, bNo) != 0)
        goto fail;
    } else {
      goto fail;
    }
  }

  f->version++;
  ir_txn_set_changed(txn, 1);
  if (ir_txn_commit(txn) != 0) {
    ir_txn_free(txn);
    free(orig);
    free(cmps);
    return -1;
  }
  ir_txn_free(txn);
  free(orig);
  free(cmps);

  pass_context_set_changed(ctx, 1);
  IR_TRACE(ctx, "cff: flattened %s (%zu blocks)", f->name, nblocks);
  return 1;

fail:
  ir_txn_rollback(txn);
  ir_txn_free(txn);
  free(orig);
  free(cmps);
  return -1;
}

int opt_pass_cff(IrModule *m) {
  if (!m)
    return -1;
  PassContext *ctx = pass_context_new(m);
  if (!ctx)
    return -1;
  int any_changed = 0;
  IR_FOREACH_FUNCTION(m, f) {
    pass_context_set_function(ctx, f);
    int r = opt_pass_cff_func(ctx, f);
    if (r < 0) {
      pass_context_free(ctx);
      return -1;
    }
    if (r > 0)
      any_changed = 1;
  }
  pass_context_free(ctx);
  return any_changed;
}

int opt_register_cff(Optreg *r) {
  if (!r)
    return -1;
  return opt_registry_add_func(r, "cff", opt_pass_cff_func);
}
