#include "qcc/optimize.h"

#include "qcc/alloc.h"
#include "qcc/cfg.h"
#include "qcc/ssa.h"
#include "qcc/regalloc.h"

#include <limits.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Pass registry                                                       */
/* ------------------------------------------------------------------ */

struct OptContext {
  IrModule *module;
  IrFunction *function;
  Cfg *cfg;
  size_t *idom;
  size_t mutations;
  char error[256];
};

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

static int registry_add_pass(Optreg *r, const char *name, optpass_t run,
                             optpass_ctx_t run_ctx, unsigned flags) {
  if (!r || !name || !*name || (!run && !run_ctx))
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
  r->passes[r->count].run = run;
  r->passes[r->count].run_ctx = run_ctx;
  r->passes[r->count].flags = flags;
  r->count++;
  return 0;
}

int opt_registry_add(Optreg *r, const char *name, optpass_t run) {
  return registry_add_pass(r, name, run, NULL, 0);
}

int opt_registry_add_ctx(Optreg *r, const char *name, optpass_ctx_t run,
                         unsigned flags) {
  return registry_add_pass(r, name, NULL, run, flags);
}

const OptPass *opt_registry_find(const Optreg *r, const char *name) {
  if (!r || !name)
    return NULL;
  for (size_t i = 0; i < r->count; i++)
    if (!strcmp(r->passes[i].name, name))
      return &r->passes[i];
  return NULL;
}

static int run_pass_entry(const OptPass *p, IrModule *m, size_t *mutations) {
  OptContext *ctx;
  int status;
  if (!p || !m)
    return -1;
  ctx = opt_context_create(m);
  if (!ctx)
    return -1;
  status = p->run_ctx ? p->run_ctx(ctx) : p->run(m);
  if (mutations)
    *mutations += opt_context_mutations(ctx);
  opt_context_destroy(ctx);
  return status == 0 ? 0 : -1;
}

int opt_registry_run_pass_with(Optreg *r, IrModule *m, const char *name,
                               OptRunStats *stats) {
  const OptPass *p = opt_registry_find(r, name);
  size_t mutations = 0;
  int status;
  if (stats) {
    stats->executed = 0;
    stats->mutations = 0;
  }
  if (!p)
    return -1;
  status = run_pass_entry(p, m, &mutations);
  if (stats) {
    stats->executed = 1;
    stats->mutations = mutations;
  }
  return status;
}

int opt_registry_run_pass(Optreg *r, IrModule *m, const char *name) {
  return opt_registry_run_pass_with(r, m, name, NULL);
}

int opt_registry_run_pipeline_with(Optreg *r, IrModule *m,
                                   const char *const *names, size_t count,
                                   OptRunStats *stats) {
  size_t mutations = 0, executed = 0;
  if (stats) {
    stats->executed = 0;
    stats->mutations = 0;
  }
  if (!r || !m || (count && !names))
    return -1;
  for (size_t i = 0; i < count; i++) {
    const OptPass *p = opt_registry_find(r, names[i]);
    size_t mut = 0;
    int status;
    if (!p)
      return -1;
    status = run_pass_entry(p, m, &mut);
    executed++;
    mutations += mut;
    if (status != 0) {
      if (stats) {
        stats->executed = executed;
        stats->mutations = mutations;
      }
      return -1;
    }
  }
  if (stats) {
    stats->executed = executed;
    stats->mutations = mutations;
  }
  return 0;
}

int opt_registry_run_pipeline(Optreg *r, IrModule *m,
                              const char *const *names, size_t count) {
  return opt_registry_run_pipeline_with(r, m, names, count, NULL);
}

int opt_pass_regalloc(IrModule *m) {
  if (!m)
    return -1;
  for (IrFunction *f = m->first; f; f = f->next) {
    RegAllocResult *ra = NULL;
    if (regalloc_compute(f, 0, &ra) != 0 || !ra)
      return -1;
    for (IrBlock *b = f->first; b; b = b->next) {
      IrInst *in = b->first;
      while (in) {
        IrInst *next = in->next;
        if (in->op == IR_COPY && in->dest.temp && in->a.temp &&
            ir_temp_type(in->dest.temp) == ir_temp_type(in->a.temp)) {
          size_t d = ir_temp_id(in->dest.temp);
          size_t s = ir_temp_id(in->a.temp);
          if (d < ra->ntemps && s < ra->ntemps && d != s &&
              ra->roots[d] == ra->roots[s]) {
            IrValue src = { ir_temp_type(in->a.temp), in->a.temp, 0, NULL };
            if (ir_replace_uses(f, in->dest.temp, src) != 0 ||
                ir_erase_inst(b, in) != 0) {
              regalloc_free(ra);
              return -1;
            }
          }
        }
        in = next;
      }
    }
    regalloc_free(ra);
  }
  return 0;
}

int opt_register_defaults(Optreg *r) {
  if (!r)
    return -1;
  if (opt_registry_add(r, "cfg-simplify", opt_pass_cfg_simplify) != 0 ||
      opt_registry_add(r, "mem2reg", opt_pass_mem2reg) != 0 ||
      opt_registry_add(r, "constfold", opt_pass_constfold) != 0 ||
      opt_registry_add(r, "instcombine", opt_pass_instcombine) != 0 ||
      opt_registry_add(r, "copyprop", opt_pass_copyprop) != 0 ||
      opt_registry_add(r, "loop-vectorize", opt_pass_loop_vectorize) != 0 ||
      opt_registry_add(r, "loop-unroll", opt_pass_loop_unroll) != 0 ||
      opt_registry_add(r, "regalloc", opt_pass_regalloc) != 0 ||
      opt_registry_add(r, "dce", opt_pass_dce) != 0 ||
      opt_registry_add(r, "global-dce", opt_pass_global_dce) != 0)
    return -1;
  return 0;
}

int opt_run_default(IrModule *m) {
  static const char *const pipeline[] = {
    "cfg-simplify", "constfold", "instcombine", "copyprop",
    "cfg-simplify", "mem2reg", "constfold", "instcombine", "copyprop",
    "cfg-simplify", "constfold", "instcombine", "copyprop",
    "dce", "loop-vectorize", "loop-unroll", "regalloc", "dce", "global-dce"
  };
  Optreg r;
  int status;
  if (!m)
    return -1;
  if (opt_registry_init(&r) != 0 || opt_register_defaults(&r) != 0) {
    opt_registry_release(&r);
    return -1;
  }
  status = opt_registry_run_pipeline(&r, m, pipeline,
    sizeof(pipeline) / sizeof(pipeline[0]));
  opt_registry_release(&r);
  return status;
}

/* ------------------------------------------------------------------ */
/* Context-aware pass helpers                                          */
/* ------------------------------------------------------------------ */

OptContext *opt_context_create(IrModule *module) {
  OptContext *ctx;
  if (!module)
    return NULL;
  ctx = qcc_calloc_array(1, sizeof(*ctx));
  if (!ctx)
    return NULL;
  ctx->module = module;
  ctx->function = module->first;
  return ctx;
}

void opt_context_invalidate_cfg(OptContext *ctx) {
  if (!ctx)
    return;
  cfg_destroy(ctx->cfg);
  ctx->cfg = NULL;
  free(ctx->idom);
  ctx->idom = NULL;
}

void opt_context_destroy(OptContext *ctx) {
  if (!ctx)
    return;
  opt_context_invalidate_cfg(ctx);
  free(ctx);
}

IrModule *opt_context_module(OptContext *ctx) {
  return ctx ? ctx->module : NULL;
}

IrFunction *opt_context_function(OptContext *ctx) {
  return ctx ? ctx->function : NULL;
}

int opt_context_set_function(OptContext *ctx, IrFunction *function) {
  int found = 0;
  if (!ctx || !function)
    return -1;
  for (IrFunction *f = ctx->module ? ctx->module->first : NULL; f;
       f = f->next)
    if (f == function) {
      found = 1;
      break;
    }
  if (!found)
    return -1;
  ctx->function = function;
  opt_context_invalidate_cfg(ctx);
  return 0;
}

int opt_context_cfg(OptContext *ctx, Cfg **cfg_out) {
  if (!ctx || !cfg_out)
    return -1;
  *cfg_out = NULL;
  if (!ctx->function)
    return -1;
  if (!ctx->cfg) {
    if (cfg_create(ctx->function, &ctx->cfg) != 0)
      return -1;
  }
  *cfg_out = ctx->cfg;
  return 0;
}

int opt_context_idom(OptContext *ctx, const size_t **idom_out) {
  Cfg *cfg = NULL;
  if (!ctx || !idom_out)
    return -1;
  *idom_out = NULL;
  if (opt_context_cfg(ctx, &cfg) != 0)
    return -1;
  if (!ctx->idom) {
    if (cfg_dominators(cfg, &ctx->idom) != 0)
      return -1;
  }
  *idom_out = ctx->idom;
  return 0;
}

size_t opt_context_mutations(const OptContext *ctx) {
  return ctx ? ctx->mutations : 0;
}

int opt_context_mark_changed(OptContext *ctx) {
  if (!ctx)
    return -1;
  ctx->mutations++;
  opt_context_invalidate_cfg(ctx);
  return 0;
}

int opt_context_fail(OptContext *ctx, const char *message) {
  if (ctx) {
    if (message)
      snprintf(ctx->error, sizeof(ctx->error), "%s", message);
    else
      ctx->error[0] = '\0';
  }
  return -1;
}

const char *opt_context_error(const OptContext *ctx) {
  return ctx ? ctx->error : NULL;
}

static int ctx_mutated(OptContext *ctx) {
  if (!ctx)
    return -1;
  ctx->mutations++;
  opt_context_invalidate_cfg(ctx);
  return 0;
}

int opt_ctx_split_block(OptContext *ctx, IrBlock *block, IrInst *at,
                        IrBlock **out) {
  if (ir_split_block(block, at, out) != 0)
    return -1;
  return ctx_mutated(ctx);
}

int opt_ctx_split_edge(OptContext *ctx, IrBlock *from, IrBlock *to,
                       IrBlock **out) {
  if (ir_split_edge(from, to, out) != 0)
    return -1;
  return ctx_mutated(ctx);
}

int opt_ctx_merge_blocks(OptContext *ctx, IrBlock *first, IrBlock *second) {
  if (ir_merge_blocks(first, second) != 0)
    return -1;
  return ctx_mutated(ctx);
}

int opt_ctx_fold_jnz(OptContext *ctx, IrBlock *block, int condition) {
  if (ir_fold_jnz(block, condition) != 0)
    return -1;
  return ctx_mutated(ctx);
}

int opt_ctx_erase_inst(OptContext *ctx, IrBlock *block, IrInst *inst) {
  if (ir_erase_inst(block, inst) != 0)
    return -1;
  return ctx_mutated(ctx);
}

int opt_ctx_replace_inst(OptContext *ctx, IrBlock *block, IrInst *inst,
                         IrValue value) {
  if (ir_replace_inst(block, inst, value) != 0)
    return -1;
  return ctx_mutated(ctx);
}

int opt_ctx_block_remove(OptContext *ctx, IrFunction *function,
                         IrBlock *block) {
  if (ir_block_remove(function, block) != 0)
    return -1;
  return ctx_mutated(ctx);
}

int opt_ctx_phi_add_arg(OptContext *ctx, IrBlock *block, IrInst *phi,
                        IrBlock *pred, IrValue value) {
  if (ir_phi_add_arg(block, phi, pred, value) != 0)
    return -1;
  return ctx_mutated(ctx);
}

int opt_ctx_phi_remove_arg(OptContext *ctx, IrBlock *block, IrInst *phi,
                           IrBlock *pred) {
  if (ir_phi_remove_arg(block, phi, pred) != 0)
    return -1;
  return ctx_mutated(ctx);
}

/* ------------------------------------------------------------------ */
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
  case IR_ADD: *out = norm_value(type, ua + ub); return 0;
  case IR_SUB: *out = norm_value(type, ua - ub); return 0;
  case IR_MUL: *out = norm_value(type, ua * ub); return 0;
  case IR_DIV:
    if (bv == 0) return -1;
    if (wide) {
      if (av == INT64_MIN && bv == -1) return -1;
      *out = av / bv;
    } else {
      int32_t x = (int32_t)av, y = (int32_t)bv;
      if (x == INT32_MIN && y == -1) return -1;
      *out = x / y;
    }
    return 0;
  case IR_REM:
    if (bv == 0) return -1;
    if (wide) {
      if (av == INT64_MIN && bv == -1) return -1;
      *out = av % bv;
    } else {
      int32_t x = (int32_t)av, y = (int32_t)bv;
      if (x == INT32_MIN && y == -1) return -1;
      *out = x % y;
    }
    return 0;
  case IR_UDIV:
    if (bv == 0) return -1;
    *out = norm_value(type,
      wide ? (uint64_t)(ua / ub) : (uint64_t)((uint32_t)ua / (uint32_t)ub));
    return 0;
  case IR_UREM:
    if (bv == 0) return -1;
    *out = norm_value(type,
      wide ? (uint64_t)(ua % ub) : (uint64_t)((uint32_t)ua % (uint32_t)ub));
    return 0;
  case IR_AND: *out = norm_value(type, ua & ub); return 0;
  case IR_OR: *out = norm_value(type, ua | ub); return 0;
  case IR_XOR: *out = norm_value(type, ua ^ ub); return 0;
  case IR_SHL: {
    unsigned sh = (unsigned)bv & (wide ? 63u : 31u);
    *out = norm_value(type, ua << sh);
    return 0;
  }
  case IR_SHR:
  case IR_SAR: {
    unsigned sh = (unsigned)bv & (wide ? 63u : 31u);
    if (op == IR_SHR) {
      if (wide) *out = norm_value(type, ua >> sh);
      else *out = (int64_t)((uint32_t)ua >> sh);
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
  case IR_EQ: r = av == bv; break;
  case IR_NE: r = av != bv; break;
  case IR_LT: r = wide ? av < bv : aw < bw; break;
  case IR_LE: r = wide ? av <= bv : aw <= bw; break;
  case IR_GT: r = wide ? av > bv : aw > bw; break;
  case IR_GE: r = wide ? av >= bv : aw >= bw; break;
  case IR_ULT: r = wide ? ua < ub : auw < buw; break;
  case IR_ULE: r = wide ? ua <= ub : auw <= buw; break;
  case IR_UGT: r = wide ? ua > ub : auw > buw; break;
  case IR_UGE: r = wide ? ua >= ub : auw >= buw; break;
  default: return -1;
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
    if (in->op == IR_EXT) v = (int32_t)a.imm;
    else v = (uint32_t)a.imm;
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

int opt_pass_constfold(IrModule *m) {
  if (!m)
    return -1;
  int changed = 1;
  while (changed) {
    changed = 0;
    for (IrFunction *f = m->first; f; f = f->next) {
      for (IrBlock *b = f->first; b; b = b->next) {
        IrInst *in = b->first;
        while (in) {
          IrInst *next = in->next;
          IrValue folded;
          if (fold_inst(in, &folded) == 0 &&
              ir_replace_inst(b, in, folded) == 0)
            changed = 1;
          in = next;
        }
      }
    }
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* Algebraic simplification                                            */
/* ------------------------------------------------------------------ */

int opt_pass_instcombine(IrModule *m) {
  if (!m)
    return -1;
  int changed = 1;
  while (changed) {
    changed = 0;
    for (IrFunction *f = m->first; f; f = f->next) {
      for (IrBlock *b = f->first; b; b = b->next) {
        IrInst *in = b->first;
        while (in) {
          IrInst *next = in->next;
          IrValue a = in->a, bv = in->b, repl;
          int have = 0;
          if (in->dest.temp) {
            if (a.type != IR_S && a.type != IR_D &&
                in->op >= IR_ADD && in->op <= IR_SAR &&
                a.type == in->dest.type && bv.type == in->dest.type) {
              int a0 = is_imm(a) && a.imm == 0;
              int b0 = is_imm(bv) && bv.imm == 0;
              int a1 = is_imm(a) && a.imm == 1;
              int b1 = is_imm(bv) && bv.imm == 1;
              int am1 = is_imm(a) && a.imm == -1;
              int bm1 = is_imm(bv) && bv.imm == -1;
              int same = value_same(a, bv);
              switch (in->op) {
              case IR_ADD:
                if (b0) { repl = a; have = 1; }
                else if (a0) { repl = bv; have = 1; }
                break;
              case IR_SUB:
                if (b0) { repl = a; have = 1; }
                else if (same) { repl = zero_of(in->dest.type); have = 1; }
                break;
              case IR_MUL:
                if (a0 || b0) { repl = zero_of(in->dest.type); have = 1; }
                else if (b1) { repl = a; have = 1; }
                else if (a1) { repl = bv; have = 1; }
                break;
              case IR_DIV:
              case IR_UDIV:
                if (b1) { repl = a; have = 1; }
                break;
              case IR_REM:
              case IR_UREM:
                if (b1) { repl = zero_of(in->dest.type); have = 1; }
                break;
              case IR_AND:
                if (a0 || b0) { repl = zero_of(in->dest.type); have = 1; }
                else if (bm1) { repl = a; have = 1; }
                else if (am1) { repl = bv; have = 1; }
                else if (same) { repl = a; have = 1; }
                break;
              case IR_OR:
                if (b0) { repl = a; have = 1; }
                else if (a0) { repl = bv; have = 1; }
                else if (same) { repl = a; have = 1; }
                else if (am1 || bm1) {
                  repl = ir_imm(in->dest.type, -1); have = 1;
                }
                break;
              case IR_XOR:
                if (b0) { repl = a; have = 1; }
                else if (a0) { repl = bv; have = 1; }
                else if (same) {
                  repl = zero_of(in->dest.type); have = 1;
                }
                break;
              case IR_SHL:
              case IR_SHR:
              case IR_SAR:
                if (b0) { repl = a; have = 1; }
                break;
              default:
                break;
              }
            } else if (a.type != IR_S && a.type != IR_D &&
                       in->op >= IR_EQ && in->op <= IR_UGE &&
                       in->dest.type == IR_W && value_same(a, bv)) {
              int truth = (in->op == IR_EQ || in->op == IR_LE ||
                           in->op == IR_GE || in->op == IR_ULE ||
                           in->op == IR_UGE);
              repl = ir_imm(IR_W, truth ? 1 : 0);
              have = 1;
            }
          }
          if (have && repl.type == in->dest.type &&
              ir_replace_inst(b, in, repl) == 0)
            changed = 1;
          in = next;
        }
      }
    }
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* Copy propagation                                                    */
/* ------------------------------------------------------------------ */

int opt_pass_copyprop(IrModule *m) {
  if (!m)
    return -1;
  int changed = 1;
  while (changed) {
    changed = 0;
    for (IrFunction *f = m->first; f; f = f->next) {
      for (IrBlock *b = f->first; b; b = b->next) {
        IrInst *in = b->first;
        while (in) {
          IrInst *next = in->next;
          IrValue repl;
          if (in->op == IR_COPY && in->dest.temp &&
              retag_const(in->dest.type, in->a, &repl) == 0 &&
              !(repl.temp && repl.temp == in->dest.temp) &&
              ir_replace_inst(b, in, repl) == 0)
            changed = 1;
          in = next;
        }
      }
    }
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* Dead code elimination                                               */
/* ------------------------------------------------------------------ */

int opt_pass_dce(IrModule *m) {
  if (!m)
    return -1;
  for (IrFunction *f = m->first; f; f = f->next) {
    int changed = 1;
    while (changed) {
      changed = 0;
      size_t n = ir_temp_count(f);
      size_t *uses = n ? qcc_calloc_array(n, sizeof(*uses)) : NULL;
      if (n && !uses)
        return -1;
      for (IrBlock *b = f->first; b; b = b->next) {
        if ((b->term == IR_RET || b->term == IR_JNZ) &&
            b->value.temp) {
          size_t id;
          if (temp_id_of(b->value, n, &id) == 0)
            uses[id]++;
        }
        for (IrInst *in = b->first; in; in = in->next) {
          if (in->op == IR_PHI) {
            for (size_t k = 0; k < in->nphi; k++) {
              size_t id;
              if (temp_id_of(in->phi[k].value, n, &id) == 0)
                uses[id]++;
            }
            continue;
          }
          if (in->op == IR_CALL) {
            if (in->indirect && in->callee_val.temp) {
              size_t id;
              if (temp_id_of(in->callee_val, n, &id) == 0)
                uses[id]++;
            }
            for (size_t k = 0; k < in->nargs; k++) {
              size_t id;
              if (temp_id_of(in->args[k], n, &id) == 0)
                uses[id]++;
            }
            continue;
          }
          size_t id;
          if (temp_id_of(in->a, n, &id) == 0)
            uses[id]++;
          if (temp_id_of(in->b, n, &id) == 0)
            uses[id]++;
        }
      }
      for (IrBlock *b = f->first; b; b = b->next) {
        IrInst *in = b->first;
        while (in) {
          IrInst *next = in->next;
          int pure = in->op != IR_STORE && in->op != IR_CALL &&
            in->op != IR_VASTART && in->op != IR_VAEND &&
            in->op != IR_VAARG;
          size_t id = 0;
          int unused = !in->dest.temp ||
            (temp_id_of(in->dest, n, &id) == 0 && uses[id] == 0);
          if (pure && unused && ir_erase_inst(b, in) == 0) {
            changed = 1;
          }
          in = next;
        }
      }
      free(uses);
    }
  }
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

static int simplify_function(IrFunction *f) {
  for (;;) {
    Cfg *cfg = NULL;
    int changed = 0;
    if (cfg_create(f, &cfg) != 0)
      return -1;
    for (IrBlock *b = f->first; b; b = b->next) {
      if (b->term == IR_JNZ) {
        if (b->target == b->otherwise) {
          if (ir_fold_jnz(b, 1) != 0) { cfg_destroy(cfg); return -1; }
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
      cfg_destroy(cfg);
      continue;
    }
    if (cfg->reachable < cfg->count) {
      IrBlock **dead = qcc_malloc_array(cfg->count, sizeof(*dead));
      size_t ndead = 0;
      if (!dead) { cfg_destroy(cfg); return -1; }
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
      continue;
    }
    cfg_destroy(cfg);
    break;
  }
  return 0;
}

int opt_pass_cfg_simplify(IrModule *m) {
  if (!m)
    return -1;
  for (IrFunction *f = m->first; f; f = f->next)
    if (simplify_function(f) != 0)
      return -1;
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
  int promote;
  int remove_alloc;
  IrInst **phi; /* indexed by CFG node index */
  IrValue *stack;
  size_t top, cap;
} MemSlot;

typedef struct BlockSet {
  size_t *items;
  size_t count;
  size_t cap;
} BlockSet;

typedef struct MemCtx {
  IrFunction *f;
  Cfg *cfg;
  size_t *idom;
  BlockSet *df; /* sparse dominance frontier per block */
  unsigned char *has_def;
  unsigned char *in_work;
  size_t *queue;
  MemSlot *slots;
  size_t nslots;
  size_t nblocks;
} MemCtx;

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
          if (in->mem_width == 1 || in->mem_width == 2 ||
              in->mem_width == 8)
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
          if (in->mem_width == 1 || in->mem_width == 2 ||
              in->mem_width == 8)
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
    if ((b->term == IR_RET || b->term == IR_JNZ) &&
        b->value.temp == addr)
      s->promotable = 0;
  }
  if (s->promotable && s->used) {
    int64_t size = s->alloc ? s->alloc->b.imm : 0;
    if (s->type == IR_W && (size <= 0 || size > 4))
      s->promotable = 0;
    else if ((s->type == IR_L || s->type == IR_PTR) &&
             (size <= 0 || size > 8))
      s->promotable = 0;
  }
}

static int slot_push(MemSlot *s, IrValue v) {
  if (s->top == s->cap) {
    size_t cap = s->cap ? s->cap * 2 : 16;
    IrValue *grown;
    if (cap <= s->cap)
      return -1;
    grown = qcc_realloc_array(s->stack, cap, sizeof(*grown));
    if (!grown)
      return -1;
    s->stack = grown;
    s->cap = cap;
  }
  s->stack[s->top++] = v;
  return 0;
}

static MemSlot *find_slot(MemCtx *ctx, const IrTemp *addr) {
  if (!addr)
    return NULL;
  for (size_t i = 0; i < ctx->nslots; i++) {
    if (ctx->slots[i].promote &&
        ctx->slots[i].addr.temp == addr)
      return &ctx->slots[i];
  }
  return NULL;
}

static int blockset_add(BlockSet *set, size_t value) {
  for (size_t i = 0; i < set->count; i++)
    if (set->items[i] == value)
      return 0;
  if (set->count == set->cap) {
    size_t cap = set->cap ? set->cap * 2 : 4;
    size_t *grown;
    if (cap <= set->cap)
      return -1;
    grown = qcc_realloc_array(set->items, cap, sizeof(*grown));
    if (!grown)
      return -1;
    set->items = grown;
    set->cap = cap;
  }
  set->items[set->count++] = value;
  return 0;
}

static int build_dominance_frontiers(MemCtx *ctx) {
  size_t n = ctx->nblocks;
  if (!n)
    return -1;
  ctx->df = qcc_calloc_array(n, sizeof(*ctx->df));
  if (!ctx->df)
    return -1;
  for (size_t bi = 0; bi < n; bi++) {
    const CfgNode *node = &ctx->cfg->nodes[bi];
    size_t dom = ctx->idom[bi];
    if (!node->reachable || dom == (size_t)-1)
      continue;
    for (size_t pi = 0; pi < node->npreds; pi++) {
      size_t p = cfg_node_index(ctx->cfg, node->pred_list[pi]);
      if (p == (size_t)-1 || !ctx->cfg->nodes[p].reachable)
        continue;
      size_t runner = p;
      while (runner != dom) {
        if (blockset_add(&ctx->df[runner], bi) != 0)
          return -1;
        if (runner == ctx->idom[runner] || ctx->idom[runner] == (size_t)-1)
          break;
        runner = ctx->idom[runner];
      }
    }
  }
  return 0;
}

static int insert_phis(MemCtx *ctx, MemSlot *slot) {
  size_t n = ctx->nblocks;
  unsigned char *has_def = ctx->has_def;
  unsigned char *in_work = ctx->in_work;
  size_t *queue = ctx->queue;
  size_t head = 0, tail = 0;
  if (!has_def || !in_work || !queue)
    return -1;
  memset(has_def, 0, n);
  memset(in_work, 0, n);
  slot->phi = qcc_calloc_array(n, sizeof(*slot->phi));
  if (!slot->phi)
    return -1;
  for (size_t bi = 0; bi < n; bi++) {
    IrBlock *b = ctx->cfg->nodes[bi].block;
    if (!ctx->cfg->nodes[bi].reachable)
      continue;
    for (IrInst *in = b->first; in; in = in->next) {
      if (in->op == IR_STORE && in->b.temp == slot->addr.temp) {
        has_def[bi] = 1;
        break;
      }
    }
    if (has_def[bi] && !in_work[bi]) {
      in_work[bi] = 1;
      queue[tail++] = bi;
    }
  }
  while (head < tail) {
    size_t b = queue[head++];
    BlockSet *set = &ctx->df[b];
    for (size_t k = 0; k < set->count; k++) {
      size_t y = set->items[k];
      if (slot->phi[y])
        continue;
      IrValue dest = ir_temp(ctx->f, slot->type);
      if (dest.type == IR_INVALID)
        return -1;
      slot->phi[y] = ir_phi_front(ctx->cfg->nodes[y].block, dest, 0, NULL);
      if (!slot->phi[y])
        return -1;
      if (!in_work[y]) {
        in_work[y] = 1;
        queue[tail++] = y;
      }
    }
  }
  return 0;
}

static int rename_block(MemCtx *ctx, size_t bi, size_t **children,
                        size_t *child_count) {
  IrBlock *b = ctx->cfg->nodes[bi].block;
  size_t nslots = ctx->nslots;
  size_t *saved = qcc_malloc_array(nslots, sizeof(*saved));
  if (!saved)
    return -1;
  for (size_t si = 0; si < nslots; si++) {
    MemSlot *s = &ctx->slots[si];
    if (!s->promote)
      continue;
    saved[si] = s->top;
    if (s->phi[bi]) {
      IrValue pv = {s->type, s->phi[bi]->dest.temp, 0, NULL};
      if (slot_push(s, pv) != 0) { free(saved); return -1; }
    }
  }
  IrInst *in = b->first;
  while (in) {
    IrInst *next = in->next;
    if (in->op == IR_LOAD) {
      MemSlot *s = find_slot(ctx, in->a.temp);
      if (s) {
        IrValue val = s->top ? s->stack[s->top - 1] : zero_of(s->type);
        if (ir_replace_uses(ctx->f, in->dest.temp, val) != 0 ||
            ir_erase_inst(b, in) != 0) {
          free(saved);
          return -1;
        }
      }
    } else if (in->op == IR_STORE) {
      MemSlot *s = find_slot(ctx, in->b.temp);
      if (s) {
        if (slot_push(s, in->a) != 0 ||
            ir_erase_inst(b, in) != 0) {
          free(saved);
          return -1;
        }
      }
    }
    in = next;
  }
  for (CfgEdge *e = ctx->cfg->nodes[bi].succs; e; e = e->next) {
    size_t si_idx = cfg_node_index(ctx->cfg, e->block);
    if (si_idx == (size_t)-1)
      continue;
    for (size_t si = 0; si < nslots; si++) {
      MemSlot *s = &ctx->slots[si];
      if (!s->promote || !s->phi[si_idx])
        continue;
      IrValue val = s->top ? s->stack[s->top - 1] : zero_of(s->type);
      if (ir_phi_add_arg(e->block, s->phi[si_idx], b, val) != 0) {
        free(saved);
        return -1;
      }
    }
  }
  for (size_t k = 0; k < child_count[bi]; k++) {
    if (rename_block(ctx, children[bi][k], children, child_count) != 0) {
      free(saved);
      return -1;
    }
  }
  for (size_t si = 0; si < nslots; si++)
    if (ctx->slots[si].promote)
      ctx->slots[si].top = saved[si];
  free(saved);
  return 0;
}

static int mem2reg_function(IrFunction *f) {
  MemCtx ctx;
  Cfg *cfg = NULL;
  size_t nslots = 0;
  int rc = -1;

  memset(&ctx, 0, sizeof ctx);
  if (cfg_create(f, &cfg) != 0)
    return -1;
  /* Promotion requires a fully reachable CFG; cfg-simplify runs first. */
  if (cfg->reachable != cfg->count) {
    cfg_destroy(cfg);
    return 0;
  }
  ctx.f = f;
  ctx.cfg = cfg;
  ctx.nblocks = cfg->count;
  if (cfg_dominators(cfg, &ctx.idom) != 0)
    goto done;
  for (IrInst *in = f->first->first; in; in = in->next)
    if (in->op == IR_ALLOC && in->dest.temp &&
        in->dest.type == IR_PTR)
      nslots++;
  if (!nslots) {
    rc = 0;
    goto done;
  }
  ctx.slots = qcc_calloc_array(nslots, sizeof(*ctx.slots));
  if (!ctx.slots)
    goto done;
  size_t si = 0;
  for (IrInst *in = f->first->first; in; in = in->next) {
    if (in->op == IR_ALLOC && in->dest.temp &&
        in->dest.type == IR_PTR) {
      ctx.slots[si].addr = in->dest;
      ctx.slots[si].alloc = in;
      si++;
    }
  }
  ctx.nslots = nslots;
  for (si = 0; si < nslots; si++) {
    MemSlot *s = &ctx.slots[si];
    scan_slot(s, f);
    if (s->promotable) {
      if (!s->used)
        s->remove_alloc = 1;
      else if (s->type != IR_INVALID)
        s->promote = 1;
    }
  }
  if (build_dominance_frontiers(&ctx) != 0)
    goto done;
  ctx.has_def = qcc_calloc_array(ctx.nblocks, sizeof(*ctx.has_def));
  ctx.in_work = qcc_calloc_array(ctx.nblocks, sizeof(*ctx.in_work));
  ctx.queue = qcc_malloc_array(ctx.nblocks, sizeof(*ctx.queue));
  if (!ctx.has_def || !ctx.in_work || !ctx.queue)
    goto done;
  for (si = 0; si < nslots; si++) {
    MemSlot *s = &ctx.slots[si];
    if (s->promote && insert_phis(&ctx, s) != 0)
      goto done;
  }
  {
    size_t n = ctx.nblocks;
    size_t **children = qcc_calloc_array(n, sizeof(*children));
    size_t *child_count = qcc_calloc_array(n, sizeof(*child_count));
    if (!children || !child_count) {
      free(children); free(child_count);
      goto done;
    }
    size_t entry = cfg_node_index(cfg, f->first);
    int ok = 1;
    for (size_t i = 0; i < n; i++) {
      size_t p = ctx.idom[i];
      if (i == entry || p == (size_t)-1 || p == i)
        continue;
      size_t new_count = child_count[p] + 1;
      size_t *grown;
      if (new_count <= child_count[p]) { ok = 0; break; }
      grown = qcc_realloc_array(children[p], new_count, sizeof(*grown));
      if (!grown) { ok = 0; break; }
      children[p] = grown;
      children[p][child_count[p]++] = i;
    }
    if (ok && rename_block(&ctx, entry, children, child_count) != 0)
      ok = 0;
    for (size_t i = 0; i < n; i++)
      free(children[i]);
    free(children);
    free(child_count);
    if (!ok)
      goto done;
  }
  for (si = 0; si < nslots; si++) {
    MemSlot *s = &ctx.slots[si];
    if ((s->promote || s->remove_alloc) && s->alloc) {
      if (ir_erase_inst(f->first, s->alloc) != 0)
        goto done;
      s->alloc = NULL;
    }
  }
  rc = 0;
done:
  for (size_t i = 0; i < ctx.nslots; i++) {
    free(ctx.slots[i].phi);
    free(ctx.slots[i].stack);
  }
  free(ctx.slots);
  if (ctx.df) {
    for (size_t i = 0; i < ctx.nblocks; i++)
      free(ctx.df[i].items);
  }
  free(ctx.df);
  free(ctx.has_def);
  free(ctx.in_work);
  free(ctx.queue);
  free(ctx.idom);
  cfg_destroy(cfg);
  return rc;
}

int opt_pass_mem2reg(IrModule *m) {
  if (!m)
    return -1;
  for (IrFunction *f = m->first; f; f = f->next)
    if (mem2reg_function(f) != 0)
      return -1;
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
  GlobalDef *def = bsearch(&key, ctx->defs, ctx->count, sizeof *def,
                          compare_global);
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
