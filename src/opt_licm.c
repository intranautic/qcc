#include "qcc/cfg.h"
#include "qcc/optimize.h"
#include "qcc/ssa.h"

#include <stdlib.h>

/* ------------------------------------------------------------------ */
/* Per-function SSA validation (the public verifier is module-wide).    */
/* ------------------------------------------------------------------ */

typedef struct LicmDef {
  IrBlock *block;
  int order;
} LicmDef;

static int licm_check_owner(IrFunction *f, IrValue v) {
  if (v.temp && ir_temp_owner(v.temp) != f)
    return -1;
  return 0;
}

static int licm_verify_use(IrFunction *f, const Cfg *cfg, const size_t *idom,
                           const LicmDef *defs, size_t ntemps,
                           IrBlock *use_block, IrValue v, int order,
                           int edge_use, IrBlock *pred) {
  size_t id, bi, di;
  if (!v.temp)
    return 0;
  if (ir_temp_owner(v.temp) != f)
    return -1;
  id = ir_temp_id(v.temp);
  if (id >= ntemps || !defs[id].block)
    return -1;
  if (edge_use) {
    if (!pred || pred->function != f)
      return -1;
    bi = cfg_node_index(cfg, pred);
    if (bi == (size_t)-1)
      return -1;
    if (!cfg->nodes[bi].reachable)
      return 0;
    di = cfg_node_index(cfg, defs[id].block);
    if (di == (size_t)-1 || !cfg->nodes[di].reachable)
      return -1;
    return cfg_dominates(cfg, idom, defs[id].block, pred) ? 0 : -1;
  }
  bi = cfg_node_index(cfg, use_block);
  if (bi == (size_t)-1)
    return -1;
  if (!cfg->nodes[bi].reachable)
    return 0;
  di = cfg_node_index(cfg, defs[id].block);
  if (di == (size_t)-1 || !cfg->nodes[di].reachable)
    return -1;
  if (defs[id].block == use_block)
    return (order >= 0 && (defs[id].order < 0 || defs[id].order < order)) ? 0
                                                                          : -1;
  return cfg_dominates(cfg, idom, defs[id].block, use_block) ? 0 : -1;
}

static int licm_ssa_valid(IrFunction *f) {
  size_t ntemps;
  LicmDef *defs;
  Cfg *cfg = NULL;
  size_t *idom = NULL;
  int rc = 0;
  if (!f || !f->first)
    return 0;
  if (ir_verify_function(f) != 0)
    return 0;
  ntemps = ir_temp_id_limit(f);
  if (ntemps == 0) {
    if (cfg_create(f, &cfg) != 0)
      return 0;
    cfg_destroy(cfg);
    return 1;
  }
  defs = calloc(ntemps, sizeof(*defs));
  if (!defs)
    return 0;
  for (IrParam *p = f->params; p; p = p->next) {
    size_t id;
    if (!p->value.temp || ir_temp_owner(p->value.temp) != f ||
        p->value.type != p->type)
      goto done;
    id = ir_temp_id(p->value.temp);
    if (id >= ntemps || defs[id].block)
      goto done;
    defs[id].block = f->first;
    defs[id].order = -1;
  }
  for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
    int order = 0;
    if (!b->term || b->function != f)
      goto done;
    if (b->term != IR_RET && b->term != IR_JMP && b->term != IR_JNZ)
      goto done;
    if (b->term == IR_JMP) {
      if (!b->target || b->target->function != f)
        goto done;
    } else if (b->term == IR_JNZ) {
      if (!b->target || !b->otherwise || b->target->function != f ||
          b->otherwise->function != f || licm_check_owner(f, b->value) != 0)
        goto done;
    } else if (b->term == IR_RET) {
      if (licm_check_owner(f, b->value) != 0)
        goto done;
    }
    for (IrInst *in = b->first; in; in = ir_inst_successor(in)) {
      if (licm_check_owner(f, in->a) != 0 || licm_check_owner(f, in->b) != 0 ||
          licm_check_owner(f, in->dest) != 0 ||
          (in->indirect && licm_check_owner(f, in->callee_val) != 0))
        goto done;
      for (size_t k = 0; k < in->nargs; k++)
        if (licm_check_owner(f, in->args[k]) != 0)
          goto done;
      for (size_t k = 0; k < in->nphi; k++)
        if (licm_check_owner(f, in->phi[k].value) != 0 || !in->phi[k].block ||
            in->phi[k].block->function != f)
          goto done;
      if (in->dest.temp) {
        size_t id = ir_temp_id(in->dest.temp);
        if (id >= ntemps || ir_temp_owner(in->dest.temp) != f ||
            in->dest.type != ir_temp_type(in->dest.temp) || defs[id].block)
          goto done;
        defs[id].block = b;
        defs[id].order = order;
      }
      order++;
    }
  }
  if (cfg_create(f, &cfg) != 0 || cfg_dominators(cfg, &idom) != 0)
    goto done;
  for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
    int order = 0;
    size_t bi = cfg_node_index(cfg, b);
    if (bi == (size_t)-1)
      goto done;
    for (IrInst *in = b->first; in; in = ir_inst_successor(in)) {
      if (in->op == IR_PHI) {
        for (size_t k = 0; k < in->nphi; k++) {
          IrBlock *pred = in->phi[k].block;
          int found = 0;
          for (CfgEdge *e = cfg->nodes[bi].preds; e; e = e->next)
            if (e->block == pred) {
              found = 1;
              break;
            }
          if (!found)
            goto done;
          for (size_t j = 0; j < k; j++)
            if (in->phi[j].block == pred)
              goto done;
          if (licm_verify_use(f, cfg, idom, defs, ntemps, b, in->phi[k].value,
                              order, 1, pred) != 0)
            goto done;
        }
        for (CfgEdge *e = cfg->nodes[bi].preds; e; e = e->next) {
          int found = 0;
          for (size_t k = 0; k < in->nphi; k++)
            if (in->phi[k].block == e->block) {
              found = 1;
              break;
            }
          if (!found)
            goto done;
        }
      } else {
        if (in->op == IR_CALL && in->indirect &&
            licm_verify_use(f, cfg, idom, defs, ntemps, b, in->callee_val,
                            order, 0, NULL) != 0)
          goto done;
        if (licm_verify_use(f, cfg, idom, defs, ntemps, b, in->a, order, 0,
                            NULL) != 0)
          goto done;
        if (licm_verify_use(f, cfg, idom, defs, ntemps, b, in->b, order, 0,
                            NULL) != 0)
          goto done;
        for (size_t k = 0; k < in->nargs; k++)
          if (licm_verify_use(f, cfg, idom, defs, ntemps, b, in->args[k], order,
                              0, NULL) != 0)
            goto done;
      }
      order++;
    }
    if (b->term == IR_RET || b->term == IR_JNZ) {
      if (licm_verify_use(f, cfg, idom, defs, ntemps, b, b->value, order, 0,
                          NULL) != 0)
        goto done;
    }
  }
  rc = 1;
done:
  free(idom);
  cfg_destroy(cfg);
  free(defs);
  return rc;
}

/* ------------------------------------------------------------------ */
/* LICM                                                               */
/* ------------------------------------------------------------------ */

typedef struct LicmItem {
  IrBlock *block;
  IrInst *inst;
} LicmItem;

static int licm_hoistable_op(IrOp op) {
  switch (op) {
  case IR_COPY:
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_AND:
  case IR_OR:
  case IR_XOR:
  case IR_SHL:
  case IR_SHR:
  case IR_SAR:
  case IR_NEG:
  case IR_EQ:
  case IR_NE:
  case IR_LT:
  case IR_LE:
  case IR_GT:
  case IR_GE:
  case IR_ULT:
  case IR_ULE:
  case IR_UGT:
  case IR_UGE:
  case IR_EXT:
  case IR_EXTU:
  case IR_TRUNC:
  case IR_FEXT:
  case IR_FTRUNC:
  case IR_F2I:
  case IR_F2UI:
  case IR_I2F:
  case IR_I2FUI:
    return 1;
  default:
    return 0;
  }
}

static int licm_clone(IrBlock *dst, IrInst *i) {
  switch (i->op) {
  case IR_COPY:
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_AND:
  case IR_OR:
  case IR_XOR:
  case IR_SHL:
  case IR_SHR:
  case IR_SAR:
  case IR_EQ:
  case IR_NE:
  case IR_LT:
  case IR_LE:
  case IR_GT:
  case IR_GE:
  case IR_ULT:
  case IR_ULE:
  case IR_UGT:
  case IR_UGE:
    return ir_append(dst, i->op, i->dest, i->a, i->b);
  case IR_NEG:
    return ir_neg(dst, i->dest, i->a);
  case IR_EXT:
    return ir_ext(dst, i->dest, i->a, 0);
  case IR_EXTU:
    return ir_ext(dst, i->dest, i->a, 1);
  case IR_TRUNC:
    return ir_trunc(dst, i->dest, i->a);
  case IR_FEXT:
    return ir_fext(dst, i->dest, i->a);
  case IR_FTRUNC:
    return ir_ftrunc(dst, i->dest, i->a);
  case IR_F2I:
    return ir_f2i(dst, i->dest, i->a, 0);
  case IR_F2UI:
    return ir_f2i(dst, i->dest, i->a, 1);
  case IR_I2F:
    return ir_i2f(dst, i->dest, i->a, 0);
  case IR_I2FUI:
    return ir_i2f(dst, i->dest, i->a, 1);
  default:
    return -1;
  }
}

static int licm_operand_invariant(IrValue v, IrFunction *f, Cfg *cfg,
                                  const size_t *idom, IrBlock *pre,
                                  unsigned char *in_loop, IrBlock **def_block,
                                  unsigned char *is_param,
                                  unsigned char *hoistable_temp,
                                  size_t ntemps) {
  size_t id, di;
  if (!v.temp)
    return 1;
  if (ir_temp_owner(v.temp) != f)
    return 0;
  id = ir_temp_id(v.temp);
  if (id >= ntemps)
    return 0;
  if (is_param[id])
    return cfg_dominates(cfg, idom, f->first, pre) ? 1 : 0;
  if (!def_block[id])
    return 0;
  di = cfg_node_index(cfg, def_block[id]);
  if (di == (size_t)-1 || !cfg->nodes[di].reachable)
    return 0;
  if (in_loop[di])
    return hoistable_temp[id] ? 1 : 0;
  return cfg_dominates(cfg, idom, def_block[id], pre) ? 1 : 0;
}

static int licm_try_hoist(IrFunction *f, Cfg *cfg, size_t *idom, size_t hidx,
                          size_t *hoisted_out) {
  size_t n = cfg->count;
  IrBlock *header = cfg->nodes[hidx].block;
  size_t *sources = NULL;
  size_t *stack = NULL;
  unsigned char *in_loop = NULL;
  IrBlock **def_block = NULL;
  unsigned char *is_param = NULL;
  unsigned char *hoistable_temp = NULL;
  LicmItem *items = NULL;
  int rc = 0;
  size_t nsrc = 0, total = 0, nhoist = 0, ntemps;

  *hoisted_out = 0;
  if (!cfg->nodes[hidx].reachable || header == f->first)
    return 0;
  sources = calloc(n, sizeof(*sources));
  stack = calloc(n, sizeof(*stack));
  in_loop = calloc(n, 1);
  if (!sources || !stack || !in_loop) {
    rc = -1;
    goto done;
  }
  for (size_t bi = 0; bi < n; bi++) {
    IrBlock *b = cfg->nodes[bi].block;
    if (!cfg->nodes[bi].reachable)
      continue;
    if (!cfg_edge_exists(cfg, b, header))
      continue;
    if (cfg_dominates(cfg, idom, header, b))
      sources[nsrc++] = bi;
  }
  if (nsrc == 0) {
    rc = 0;
    goto done;
  }
  in_loop[hidx] = 1;
  {
    size_t sp = 0;
    for (size_t k = 0; k < nsrc; k++) {
      size_t si = sources[k];
      if (!in_loop[si]) {
        in_loop[si] = 1;
        stack[sp++] = si;
      }
    }
    while (sp > 0) {
      size_t u = stack[--sp];
      CfgNode *un = &cfg->nodes[u];
      for (size_t k = 0; k < un->npreds; k++) {
        size_t pi = cfg_node_index(cfg, un->pred_list[k]);
        if (pi == (size_t)-1 || !cfg->nodes[pi].reachable || pi == hidx)
          continue;
        if (!in_loop[pi]) {
          in_loop[pi] = 1;
          stack[sp++] = pi;
        }
      }
    }
  }

  {
    size_t outside = 0;
    IrBlock *pre = NULL;
    CfgNode *hn = &cfg->nodes[hidx];
    for (size_t k = 0; k < hn->npreds; k++) {
      size_t pi = cfg_node_index(cfg, hn->pred_list[k]);
      if (pi != (size_t)-1 && in_loop[pi])
        continue;
      outside++;
      pre = hn->pred_list[k];
    }
    if (outside != 1 || !pre || pre->term != IR_JMP || pre->target != header) {
      rc = 0;
      goto done;
    }
  }

  for (size_t bi = 0; bi < n; bi++) {
    if (!in_loop[bi])
      continue;
    for (IrInst *in = cfg->nodes[bi].block->first; in;
         in = ir_inst_successor(in))
      total++;
  }
  if (total == 0) {
    rc = 0;
    goto done;
  }
  items = calloc(total, sizeof(*items));
  if (!items) {
    rc = -1;
    goto done;
  }
  ntemps = ir_temp_id_limit(f);
  if (ntemps) {
    def_block = calloc(ntemps, sizeof(*def_block));
    is_param = calloc(ntemps, 1);
    hoistable_temp = calloc(ntemps, 1);
    if (!def_block || !is_param || !hoistable_temp) {
      rc = -1;
      goto done;
    }
  }
  for (IrParam *p = f->params; p; p = p->next) {
    if (!p->value.temp || ir_temp_owner(p->value.temp) != f)
      continue;
    size_t id = ir_temp_id(p->value.temp);
    if (id < ntemps)
      is_param[id] = 1;
  }
  for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
    for (IrInst *in = b->first; in; in = ir_inst_successor(in)) {
      if (!in->dest.temp || ir_temp_owner(in->dest.temp) != f)
        continue;
      size_t id = ir_temp_id(in->dest.temp);
      if (id < ntemps)
        def_block[id] = b;
    }
  }

  {
    IrBlock *pre = NULL;
    CfgNode *hn = &cfg->nodes[hidx];
    for (size_t k = 0; k < hn->npreds; k++) {
      size_t pi = cfg_node_index(cfg, hn->pred_list[k]);
      if (pi == (size_t)-1 || !in_loop[pi]) {
        pre = hn->pred_list[k];
        break;
      }
    }
    if (!pre) {
      rc = 0;
      goto done;
    }
    int progress = 1;
    while (progress) {
      progress = 0;
      for (size_t bi = 0; bi < n; bi++) {
        if (!in_loop[bi])
          continue;
        IrBlock *b = cfg->nodes[bi].block;
        for (IrInst *in = b->first; in; in = ir_inst_successor(in)) {
          size_t id;
          if (!licm_hoistable_op(in->op) || !in->dest.temp ||
              ir_temp_owner(in->dest.temp) != f)
            continue;
          id = ir_temp_id(in->dest.temp);
          if (id >= ntemps || hoistable_temp[id])
            continue;
          if (!licm_operand_invariant(in->a, f, cfg, idom, pre, in_loop,
                                      def_block, is_param, hoistable_temp,
                                      ntemps) ||
              !licm_operand_invariant(in->b, f, cfg, idom, pre, in_loop,
                                      def_block, is_param, hoistable_temp,
                                      ntemps))
            continue;
          hoistable_temp[id] = 1;
          items[nhoist].block = b;
          items[nhoist].inst = in;
          nhoist++;
          progress = 1;
        }
      }
    }
    if (nhoist == 0) {
      rc = 0;
      goto done;
    }
    if (ir_open_block(pre) != 0) {
      rc = -1;
      goto done;
    }
    for (size_t k = 0; k < nhoist; k++) {
      if (licm_clone(pre, items[k].inst) != 0) {
        rc = -1;
        goto done;
      }
    }
    if (ir_jmp(pre, header) != 0) {
      rc = -1;
      goto done;
    }
    for (size_t k = 0; k < nhoist; k++) {
      if (ir_erase_inst(items[k].block, items[k].inst) != 0) {
        rc = -1;
        goto done;
      }
    }
    *hoisted_out = nhoist;
    rc = 1;
  }
done:
  free(items);
  free(hoistable_temp);
  free(is_param);
  free(def_block);
  free(in_loop);
  free(stack);
  free(sources);
  return rc;
}

int opt_pass_licm_func(PassContext *ctx, IrFunction *f) {
  IrTxn *txn;
  IrModule *m;
  int module_ssa = 0;
  int changed = 0;
  size_t total_hoisted = 0;

  if (!ctx || !f)
    return -1;
  if (!f->first)
    return 0;
  m = pass_context_module(ctx);
  if (m && m->first == f && !ir_func_successor(f)) {
    if (ssa_verify(m) == 0)
      module_ssa = 1;
    else
      return 0;
  } else if (!licm_ssa_valid(f)) {
    return 0;
  }
  txn = ir_txn_begin(f);
  if (!txn)
    return -1;

  for (;;) {
    Cfg *cfg = NULL;
    size_t *idom = NULL;
    int did = 0;
    if (cfg_create(f, &cfg) != 0) {
      ir_txn_rollback(txn);
      ir_txn_free(txn);
      return -1;
    }
    if (cfg_dominators(cfg, &idom) != 0) {
      cfg_destroy(cfg);
      ir_txn_rollback(txn);
      ir_txn_free(txn);
      return -1;
    }
    for (size_t hidx = 0; hidx < cfg->count; hidx++) {
      size_t hoisted = 0;
      int r = licm_try_hoist(f, cfg, idom, hidx, &hoisted);
      if (r < 0) {
        free(idom);
        cfg_destroy(cfg);
        ir_txn_rollback(txn);
        ir_txn_free(txn);
        return -1;
      }
      if (r > 0) {
        total_hoisted += hoisted;
        changed = 1;
        did = 1;
        break;
      }
    }
    free(idom);
    cfg_destroy(cfg);
    if (!did)
      break;
    if (licm_ssa_valid(f) == 0 || (module_ssa && ssa_verify(m) != 0)) {
      ir_txn_rollback(txn);
      ir_txn_free(txn);
      return -1;
    }
  }

  if (!changed) {
    ir_txn_free(txn);
    return 0;
  }
  if (licm_ssa_valid(f) == 0 || (module_ssa && ssa_verify(m) != 0)) {
    ir_txn_rollback(txn);
    ir_txn_free(txn);
    return -1;
  }
  ir_txn_set_changed(txn, 1);
  if (ir_txn_commit(txn) != 0) {
    ir_txn_free(txn);
    return -1;
  }
  ir_txn_free(txn);
  pass_context_set_changed(ctx, 1);
  IR_TRACE(ctx, "licm: hoisted %zu instruction(s) in %s", total_hoisted,
           f->name ? f->name : "<anonymous>");
  return 1;
}

int opt_pass_licm(IrModule *m) {
  PassContext *ctx;
  int changed = 0;
  if (!m)
    return -1;
  ctx = pass_context_new(m);
  if (!ctx)
    return -1;
  IR_FOREACH_FUNCTION(m, f) {
    pass_context_set_function(ctx, f);
    int r = opt_pass_licm_func(ctx, f);
    if (r < 0) {
      pass_context_free(ctx);
      return -1;
    }
    if (r > 0)
      changed = 1;
  }
  pass_context_free(ctx);
  return changed;
}
