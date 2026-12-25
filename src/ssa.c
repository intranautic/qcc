#include "qcc/ssa.h"

#include "qcc/alloc.h"
#include "qcc/cfg.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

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
    return order >= 0 && (defs[id].order < 0 || defs[id].order < order) ? 0
                                                                        : -1;
  return cfg_dominates(cfg, idom, defs[id].block, use_block) ? 0 : -1;
}

static int verify_function(IrFunction *f) {
  size_t ntemps = ir_temp_id_limit(f), i;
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
          b->otherwise->function != f || check_owner(f, b->value) != 0)
        goto done;
    } else if (b->term == IR_RET) {
      if (check_owner(f, b->value) != 0)
        goto done;
    }
    for (IrInst *in = b->first; in; in = ir_inst_successor(in)) {
      if (check_owner(f, in->a) != 0 || check_owner(f, in->b) != 0 ||
          check_owner(f, in->dest) != 0 ||
          (in->indirect && check_owner(f, in->callee_val) != 0))
        goto done;
      for (size_t k = 0; k < in->nargs; k++)
        if (check_owner(f, in->args[k]) != 0)
          goto done;
      for (size_t k = 0; k < in->nphi; k++)
        if (check_owner(f, in->phi[k].value) != 0 || !in->phi[k].block ||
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

  for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
    int order = 0;
    size_t bi = cfg_node_index(cfg, b);
    if (bi == (size_t)-1)
      goto done;
    for (IrInst *in = b->first; in; in = ir_inst_successor(in)) {
      if (in->op == IR_PHI) {
        /* Each incoming block must be a unique predecessor of b. */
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
          if (verify_use(f, cfg, idom, defs, ntemps, b, in->phi[k].value, order,
                         1, pred) != 0)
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
            verify_use(f, cfg, idom, defs, ntemps, b, in->callee_val, order, 0,
                       NULL) != 0)
          goto done;
        if (verify_use(f, cfg, idom, defs, ntemps, b, in->a, order, 0, NULL) !=
            0)
          goto done;
        if (verify_use(f, cfg, idom, defs, ntemps, b, in->b, order, 0, NULL) !=
            0)
          goto done;
        for (size_t k = 0; k < in->nargs; k++)
          if (verify_use(f, cfg, idom, defs, ntemps, b, in->args[k], order, 0,
                         NULL) != 0)
            goto done;
      }
      order++;
    }
    if (b->term == IR_RET || b->term == IR_JNZ) {
      if (verify_use(f, cfg, idom, defs, ntemps, b, b->value, order, 0, NULL) !=
          0)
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
  for (IrFunction *f = m->first; f; f = ir_func_successor(f))
    if (verify_function(f) != 0)
      return -1;
  return 0;
}

typedef struct SsaSlotState {
  IrInst *alloc;
  IrValue addr;
  IrType type;
  IrInst **phi;
  IrValue *stack;
  size_t top, cap;
} SsaSlotState;

typedef struct SsaBlockSet {
  size_t *items;
  size_t count;
  size_t cap;
} SsaBlockSet;

typedef struct SsaCtx {
  IrFunction *f;
  Cfg *cfg;
  size_t *idom;
  SsaBlockSet *df;
  unsigned char *has_def;
  unsigned char *in_work;
  size_t *queue;
  SsaSlotState *slots;
  size_t nslots;
  size_t nblocks;
} SsaCtx;

static int ssa_slot_push(SsaSlotState *slot, IrValue value) {
  if (slot->top == slot->cap) {
    size_t cap = slot->cap ? slot->cap * 2 : 16;
    IrValue *grown;
    if (cap <= slot->cap)
      return -1;
    grown = qcc_realloc_array(slot->stack, cap, sizeof(*grown));
    if (!grown)
      return -1;
    slot->stack = grown;
    slot->cap = cap;
  }
  slot->stack[slot->top++] = value;
  return 0;
}

static SsaSlotState *ssa_find_slot(SsaCtx *ctx, const IrTemp *addr) {
  if (!addr)
    return NULL;
  for (size_t i = 0; i < ctx->nslots; i++)
    if (ctx->slots[i].addr.temp == addr)
      return &ctx->slots[i];
  return NULL;
}

static int ssa_blockset_add(SsaBlockSet *set, size_t value) {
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

static int ssa_build_df(SsaCtx *ctx) {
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
        if (ssa_blockset_add(&ctx->df[runner], bi) != 0)
          return -1;
        if (runner == ctx->idom[runner] || ctx->idom[runner] == (size_t)-1)
          break;
        runner = ctx->idom[runner];
      }
    }
  }
  return 0;
}

static int ssa_insert_phis(SsaCtx *ctx, SsaSlotState *slot) {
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
    for (IrInst *in = b->first; in; in = ir_inst_successor(in)) {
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
    SsaBlockSet *set = &ctx->df[b];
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

static int ssa_rename_block(SsaCtx *ctx, size_t bi, size_t **children,
                            size_t *child_count) {
  IrBlock *b = ctx->cfg->nodes[bi].block;
  size_t nslots = ctx->nslots;
  size_t *saved = qcc_malloc_array(nslots, sizeof(*saved));
  if (!saved)
    return -1;
  for (size_t si = 0; si < nslots; si++) {
    SsaSlotState *s = &ctx->slots[si];
    saved[si] = s->top;
    if (s->phi[bi]) {
      IrValue pv = {s->type, s->phi[bi]->dest.temp, 0, NULL};
      if (ssa_slot_push(s, pv) != 0) {
        free(saved);
        return -1;
      }
    }
  }
  IrInst *in = b->first;
  while (in) {
    IrInst *next = ir_inst_successor(in);
    if (in->op == IR_LOAD) {
      SsaSlotState *s = ssa_find_slot(ctx, in->a.temp);
      if (s) {
        IrValue val = s->top ? s->stack[s->top - 1] : ir_imm(s->type, 0);
        if (ir_replace_uses(ctx->f, in->dest.temp, val) != 0 ||
            ir_erase_inst(b, in) != 0) {
          free(saved);
          return -1;
        }
      }
    } else if (in->op == IR_STORE) {
      SsaSlotState *s = ssa_find_slot(ctx, in->b.temp);
      if (s) {
        if (ssa_slot_push(s, in->a) != 0 || ir_erase_inst(b, in) != 0) {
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
      SsaSlotState *s = &ctx->slots[si];
      if (!s->phi[si_idx])
        continue;
      IrValue val = s->top ? s->stack[s->top - 1] : ir_imm(s->type, 0);
      if (ir_phi_add_arg(e->block, s->phi[si_idx], b, val) != 0) {
        free(saved);
        return -1;
      }
    }
  }
  for (size_t k = 0; k < child_count[bi]; k++) {
    if (ssa_rename_block(ctx, children[bi][k], children, child_count) != 0) {
      free(saved);
      return -1;
    }
  }
  for (size_t si = 0; si < nslots; si++)
    ctx->slots[si].top = saved[si];
  free(saved);
  return 0;
}

int ssa_construct_function(IrFunction *f, const SsaSlot *slots, size_t count) {
  SsaCtx ctx;
  size_t promote_count = 0;
  int rc = -1;

  if (!f || (!slots && count))
    return -1;
  if (count == 0)
    return 0;
  for (size_t i = 0; i < count; i++) {
    IrInst *alloc = slots[i].alloc;
    if (!alloc || !alloc->dest.temp || alloc->op != IR_ALLOC ||
        alloc->dest.type != IR_PTR)
      return -1;
    if (slots[i].type == IR_INVALID)
      continue;
    if (slots[i].type != IR_W && slots[i].type != IR_L &&
        slots[i].type != IR_PTR)
      return -1;
    promote_count++;
  }

  memset(&ctx, 0, sizeof ctx);
  ctx.f = f;
  if (cfg_create(f, &ctx.cfg) != 0)
    return -1;
  /* Promotion requires a fully reachable CFG; cfg-simplify runs first. */
  if (ctx.cfg->reachable != ctx.cfg->count) {
    cfg_destroy(ctx.cfg);
    return 0;
  }
  ctx.nblocks = ctx.cfg->count;

  if (promote_count) {
    size_t pi = 0;
    size_t entry;
    ctx.nslots = promote_count;
    ctx.slots = qcc_calloc_array(promote_count, sizeof(*ctx.slots));
    if (!ctx.slots)
      goto done;
    for (size_t i = 0; i < count; i++) {
      if (slots[i].type == IR_INVALID)
        continue;
      ctx.slots[pi].alloc = slots[i].alloc;
      ctx.slots[pi].addr = slots[i].alloc->dest;
      ctx.slots[pi].type = slots[i].type;
      pi++;
    }
    if (cfg_dominators(ctx.cfg, &ctx.idom) != 0)
      goto done;
    if (ssa_build_df(&ctx) != 0)
      goto done;
    ctx.has_def = qcc_calloc_array(ctx.nblocks, sizeof(*ctx.has_def));
    ctx.in_work = qcc_calloc_array(ctx.nblocks, sizeof(*ctx.in_work));
    ctx.queue = qcc_malloc_array(ctx.nblocks, sizeof(*ctx.queue));
    if (!ctx.has_def || !ctx.in_work || !ctx.queue)
      goto done;
    for (size_t si = 0; si < ctx.nslots; si++)
      if (ssa_insert_phis(&ctx, &ctx.slots[si]) != 0)
        goto done;
    {
      size_t n = ctx.nblocks;
      size_t **children = qcc_calloc_array(n, sizeof(*children));
      size_t *child_count = qcc_calloc_array(n, sizeof(*child_count));
      int ok = 1;
      if (!children || !child_count) {
        free(children);
        free(child_count);
        goto done;
      }
      entry = cfg_node_index(ctx.cfg, f->first);
      for (size_t i = 0; i < n; i++) {
        size_t p = ctx.idom[i];
        size_t new_count;
        size_t *grown;
        if (i == entry || p == (size_t)-1 || p == i)
          continue;
        new_count = child_count[p] + 1;
        if (new_count <= child_count[p]) {
          ok = 0;
          break;
        }
        grown = qcc_realloc_array(children[p], new_count, sizeof(*grown));
        if (!grown) {
          ok = 0;
          break;
        }
        children[p] = grown;
        children[p][child_count[p]++] = i;
      }
      if (ok && entry != (size_t)-1 &&
          ssa_rename_block(&ctx, entry, children, child_count) != 0)
        ok = 0;
      for (size_t i = 0; i < n; i++)
        free(children[i]);
      free(children);
      free(child_count);
      if (!ok)
        goto done;
    }
  }

  for (size_t i = 0; i < count; i++) {
    if (ir_erase_inst(f->first, slots[i].alloc) != 0)
      goto done;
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
  cfg_destroy(ctx.cfg);
  return rc;
}
