#include "qcc/ssa.h"

#include "qcc/cfg.h"

#include <stdlib.h>

typedef struct {
  IrBlock *block;
  int order; /* -1 for parameters, otherwise instruction position */
} DefInfo;

static int check_owner(IrFunction *f, IrValue v) {
  if (v.temp && ir_temp_owner(v.temp) != f)
    return -1;
  return 0;
}

static size_t temp_id(IrValue v) { return ir_temp_id(v.temp); }

static int verify_use(IrFunction *f, const Cfg *cfg, const size_t *idom,
                      const DefInfo *defs, size_t ntemps, IrBlock *use_block,
                      IrValue v, int order, int edge_use, IrBlock *pred) {
  size_t id, bi, di;
  if (!v.temp)
    return 0;
  if (ir_temp_owner(v.temp) != f)
    return -1;
  id = temp_id(v);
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
    return order >= 0 && (defs[id].order < 0 || defs[id].order < order)
      ? 0 : -1;
  return cfg_dominates(cfg, idom, defs[id].block, use_block) ? 0 : -1;
}

static int verify_function(IrFunction *f) {
  size_t ntemps = ir_temp_count(f), i;
  DefInfo *defs;
  Cfg *cfg = NULL;
  size_t *idom = NULL;
  int rc = -1;

  if (!f->first)
    return -1;
  if (ntemps == 0) {
    /* Still validate CFG structure and terminators. */
    if (cfg_create(f, &cfg) != 0)
      return -1;
    cfg_destroy(cfg);
    return 0;
  }
  defs = calloc(ntemps, sizeof(*defs));
  if (!defs)
    return -1;

  for (IrParam *p = f->params; p; p = p->next) {
    size_t id;
    if (!p->value.temp || ir_temp_owner(p->value.temp) != f ||
        p->value.type != p->type)
      goto done;
    id = temp_id(p->value);
    if (id >= ntemps || defs[id].block)
      goto done;
    defs[id].block = f->first;
    defs[id].order = -1;
  }

  for (IrBlock *b = f->first; b; b = b->next) {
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
          b->otherwise->function != f || check_owner(f, b->value) != 0)
        goto done;
    } else if (b->term == IR_RET) {
      if (check_owner(f, b->value) != 0)
        goto done;
    }
    for (IrInst *in = b->first; in; in = in->next) {
      if (check_owner(f, in->a) != 0 || check_owner(f, in->b) != 0 ||
          check_owner(f, in->dest) != 0 ||
          (in->indirect && check_owner(f, in->callee_val) != 0))
        goto done;
      for (size_t k = 0; k < in->nargs; k++)
        if (check_owner(f, in->args[k]) != 0)
          goto done;
      for (size_t k = 0; k < in->nphi; k++)
        if (check_owner(f, in->phi[k].value) != 0 ||
            !in->phi[k].block ||
            in->phi[k].block->function != f)
          goto done;
      if (in->dest.temp) {
        size_t id = temp_id(in->dest);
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

  for (IrBlock *b = f->first; b; b = b->next) {
    int order = 0;
    size_t bi = cfg_node_index(cfg, b);
    if (bi == (size_t)-1)
      goto done;
    for (IrInst *in = b->first; in; in = in->next) {
      if (in->op == IR_PHI) {
        /* Each incoming block must be a unique predecessor of b. */
        for (size_t k = 0; k < in->nphi; k++) {
          IrBlock *pred = in->phi[k].block;
          int found = 0;
          for (CfgEdge *e = cfg->nodes[bi].preds; e; e = e->next)
            if (e->block == pred) { found = 1; break; }
          if (!found)
            goto done;
          for (size_t j = 0; j < k; j++)
            if (in->phi[j].block == pred)
              goto done;
          if (verify_use(f, cfg, idom, defs, ntemps, b,
                in->phi[k].value, order, 1, pred) != 0)
            goto done;
        }
        for (CfgEdge *e = cfg->nodes[bi].preds; e; e = e->next) {
          int found = 0;
          for (size_t k = 0; k < in->nphi; k++)
            if (in->phi[k].block == e->block) { found = 1; break; }
          if (!found)
            goto done;
        }
      } else {
        if (in->op == IR_CALL && in->indirect &&
            verify_use(f, cfg, idom, defs, ntemps, b, in->callee_val,
              order, 0, NULL) != 0)
          goto done;
        if (verify_use(f, cfg, idom, defs, ntemps, b, in->a, order, 0,
              NULL) != 0)
          goto done;
        if (verify_use(f, cfg, idom, defs, ntemps, b, in->b, order, 0,
              NULL) != 0)
          goto done;
        for (size_t k = 0; k < in->nargs; k++)
          if (verify_use(f, cfg, idom, defs, ntemps, b, in->args[k], order,
                0, NULL) != 0)
            goto done;
      }
      order++;
    }
    if (b->term == IR_RET || b->term == IR_JNZ) {
      if (verify_use(f, cfg, idom, defs, ntemps, b, b->value, order, 0,
            NULL) != 0)
        goto done;
    }
  }
  rc = 0;
done:
  free(idom);
  cfg_destroy(cfg);
  free(defs);
  (void)i;
  return rc;
}

int ssa_verify(IrModule *m) {
  if (!m)
    return -1;
  for (IrFunction *f = m->first; f; f = f->next)
    if (verify_function(f) != 0)
      return -1;
  return 0;
}

int ssa_construct(IrModule *m) { return ssa_verify(m); }
