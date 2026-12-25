#include "qcc/alloc.h"
#include "qcc/analysis.h"
#include "qcc/cfg.h"
#include "qcc/optimize.h"

#include <stdlib.h>

/* Recognize the SSA form of for (int i = constant; i < limit; ++i).
 * The body and latch must execute exactly once per successful test. */
typedef struct {
  IrBlock *header, *body, *latch;
  IrInst *iv, *step;
} Loop;

static int same(IrValue a, IrValue b) { return a.temp && a.temp == b.temp; }

static int constant(IrValue v) {
  return !v.temp && !v.global &&
         (v.type == IR_W || v.type == IR_L || v.type == IR_PTR);
}

static int sole_pred(Cfg *cfg, IrBlock *b, IrBlock *pred) {
  CfgNode *node = cfg_node(cfg, b);
  return node && node->preds && node->preds->block == pred &&
         !node->preds->next;
}

static IrValue *incoming(IrInst *phi, IrBlock *pred) {
  for (size_t i = 0; i < phi->nphi; i++)
    if (phi->phi[i].block == pred)
      return &phi->phi[i].value;
  return NULL;
}

static int match_loop(Cfg *cfg, IrBlock *h, Loop *loop) {
  if (h->term != IR_JNZ || h->target == h->otherwise ||
      h == cfg->function->first)
    return 0;
  IrBlock *body = h->target;
  if (body == h || body == cfg->function->first || body->term != IR_JMP ||
      !sole_pred(cfg, body, h))
    return 0;
  IrBlock *latch = body->target;
  if (latch == h || latch == cfg->function->first || latch->term != IR_JMP ||
      latch->target != h || !sole_pred(cfg, latch, body))
    return 0;

  IrInst *iv = NULL, *cmp = h->first;
  while (cmp && cmp->op == IR_PHI) {
    if (cmp->nphi != 2 || !incoming(cmp, latch))
      return 0;
    cmp = ir_inst_successor(cmp);
  }
  if (!cmp || cmp->op != IR_LT || cmp->a.type != IR_W || !constant(cmp->b))
    return 0;
  IrInst *test = ir_inst_successor(cmp);
  if (test && (ir_inst_successor(test) || test->op != IR_NE || !same(test->a, cmp->dest) ||
               !constant(test->b) || test->b.imm != 0))
    return 0;
  if (!same(h->value, h->last->dest))
    return 0;
  for (IrInst *p = h->first; p != cmp; p = ir_inst_successor(p))
    if (same(p->dest, cmp->a))
      iv = p;
  IrInst *step = latch->first;
  if (!iv || !step || ir_inst_successor(step) || step->op != IR_ADD ||
      !same(step->a, iv->dest) || !constant(step->b) || step->b.imm != 1 ||
      !same(*incoming(iv, latch), step->dest))
    return 0;
  size_t initial = iv->phi[0].block == latch ? 1 : 0;
  IrValue start = iv->phi[initial].value;
  if (!constant(start) || start.imm < 0 || cmp->b.imm > INT32_MAX ||
      cmp->b.imm <= start.imm || (cmp->b.imm - start.imm) % 2)
    return 0;
  *loop = (Loop){h, body, latch, iv, step};
  return 1;
}

/* A pointer spilled into an unescaped entry slot cannot be changed by
 * stores through the pointer. Reject all other uses of the slot address. */
static int stable_slot(IrFunction *f, IrValue slot) {
  int allocated = 0, initialized = 0;
  for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
    if (same(b->value, slot))
      return 0;
    for (IrInst *i = b->first; i; i = ir_inst_successor(i)) {
      if (same(i->dest, slot))
        allocated = b == f->first && i->op == IR_ALLOC;
      if (same(i->a, slot) && i->op != IR_LOAD)
        return 0;
      if (same(i->b, slot)) {
        if (b != f->first || i->op != IR_STORE || initialized ||
            i->mem_width != 8)
          return 0;
        initialized = 1;
      }
      if (same(i->callee_val, slot))
        return 0;
      for (size_t k = 0; k < i->nargs; k++)
        if (same(i->args[k], slot))
          return 0;
      for (size_t k = 0; k < i->nphi; k++)
        if (same(i->phi[k].value, slot))
          return 0;
    }
  }
  return allocated && initialized;
}

/* Recognize base + 4*i. Lowering may reload the same pointer slot for
 * both sides of a[i] = a[i] op K, or compute it once for a[i] op= K. */
static IrInst *word_address(IrInst *base, IrValue index) {
  if (!base || base->op != IR_LOAD || base->mem_width != 8)
    return NULL;
  IrInst *ext = ir_inst_successor(base);
  if (!ext || ext->op != IR_EXT || !same(ext->a, index))
    return NULL;
  IrInst *mul = ir_inst_successor(ext);
  if (!mul || mul->op != IR_MUL || !same(mul->a, ext->dest) ||
      !constant(mul->b) || mul->b.imm != 4)
    return NULL;
  IrInst *addr = ir_inst_successor(mul);
  if (!addr || addr->op != IR_ADD || !same(addr->a, base->dest) ||
      !same(addr->b, mul->dest))
    return NULL;
  return addr;
}

/* QBE has no vector type. Pack two adjacent words in one long; bitwise
 * operations have independent lanes, unlike integer addition with carry. */
static int vectorize(Loop *loop) {
  IrBlock *b = loop->body;
  IrFunction *f = b->function;
  if (loop->header->first != loop->iv || ir_inst_successor(loop->iv)->op == IR_PHI)
    return 0;
  IrInst *addr = word_address(b->first, loop->iv->dest);
  if (!addr || !stable_slot(f, b->first->a))
    return 0;
  IrInst *store = b->last;
  if (store->op != IR_STORE || store->mem_width != 4 || store->a.type != IR_W ||
      !same(store->b, addr->dest))
    return 0;

  IrInst *load = ir_inst_successor(addr), *op = NULL;
  IrValue word = store->a;
  if (load != store) {
    if (same(load->a, b->first->a)) {
      addr = word_address(load, loop->iv->dest);
      if (!addr || !ir_inst_successor(addr) || ir_inst_successor(addr) == store)
        return 0;
      load = ir_inst_successor(addr);
    }
    if (load->op != IR_LOAD || load->mem_width != 4 ||
        !same(load->a, addr->dest))
      return 0;
    op = ir_inst_successor(load);
    if (ir_inst_successor(op) != store || !same(op->dest, store->a) ||
        !same(op->a, load->dest) ||
        (op->op != IR_AND && op->op != IR_OR && op->op != IR_XOR))
      return 0;
    word = op->b;
  }
  if (!constant(word))
    return 0;
  uint64_t bits = (uint32_t)word.imm;
  IrValue packed = ir_imm(IR_L, (int64_t)(bits | (bits << 32)));
  if (op) {
    IrValue x = ir_temp(f, IR_L), y = ir_temp(f, IR_L);
    if (!x.temp || !y.temp)
      return -1;
    load->dest = x;
    load->mem_width = 8;
    op->dest = y;
    op->a = x;
    op->b = packed;
    packed = y;
  }
  store->a = packed;
  store->mem_width = 8;
  loop->step->b = ir_imm(IR_W, 2);
  return 1;
}

/* Second-iteration inputs are the first iteration's backedge values.
 * Look them up only once so a reduction reads the original result. */
static IrValue remap(IrValue v, const IrValue *map) {
  if (v.temp && map[ir_temp_id(v.temp)].temp)
    return map[ir_temp_id(v.temp)];
  return v;
}

static int duplicate_inst(IrBlock *out, IrInst *i, IrValue *map) {
  IrValue a = remap(i->a, map), b = remap(i->b, map);
  if (i->op == IR_STORE)
    return ir_store_width(out, a, b, i->mem_width);
  IrValue dest = ir_temp(out->function, i->dest.type);
  if (!dest.temp)
    return -1;
  map[ir_temp_id(i->dest.temp)] = dest;
  switch (i->op) {
  case IR_LOAD:
    return ir_load_ext(out, dest, a, i->mem_width, i->mem_signed);
  case IR_EXT:
  case IR_EXTU:
    return ir_ext(out, dest, a, i->op == IR_EXTU);
  case IR_TRUNC:
    return ir_trunc(out, dest, a);
  case IR_NEG:
    return ir_neg(out, dest, a);
  default:
    return ir_append(out, i->op, dest, a, b);
  }
}

static int unroll(Loop *loop) {
  IrBlock *body = loop->body;
  IrFunction *f = body->function;
  int cost = 0;
  if (!body->first)
    return 0;
  for (IrInst *i = body->first; i; i = ir_inst_successor(i)) {
    if (++cost > 12 ||
        (i->op > IR_TRUNC && i->op != IR_LOAD && i->op != IR_STORE))
      return 0;
  }
  IrValue *map = qcc_calloc_array(ir_temp_id_limit(f), sizeof *map);
  if (!map)
    return -1;
  IrBlock extra = {.function = f};
  int status = 0;
  for (IrInst *p = loop->header->first; p->op == IR_PHI; p = ir_inst_successor(p)) {
    if (p == loop->iv)
      continue;
    IrValue next = *incoming(p, loop->latch);
    IrInst *def = body->first;
    while (def && !same(def->dest, next))
      def = ir_inst_successor(def);
    if (!def)
      goto done;
    map[ir_temp_id(p->dest.temp)] = next;
  }

  status = -1;
  IrValue second = ir_temp(f, IR_W);
  if (ir_append(&extra, IR_ADD, second, loop->iv->dest, ir_imm(IR_W, 1)))
    goto done;
  map[ir_temp_id(loop->iv->dest.temp)] = second;
  for (IrInst *i = body->first; i; i = ir_inst_successor(i))
    if (duplicate_inst(&extra, i, map))
      goto done;

  /* Commit after all allocations succeed. The original edge and block
   * identities stay valid, including for PHIs in the exit block. */
  ir_splice_insts(body, &extra);
  for (IrInst *p = loop->header->first; p->op == IR_PHI; p = ir_inst_successor(p)) {
    IrValue *back = incoming(p, loop->latch);
    *back = remap(*back, map);
  }
  loop->step->b = ir_imm(IR_W, 2);
  status = 1;
done:
  while (extra.first)
    ir_erase_inst(&extra, extra.first);
  free(map);
  return status;
}

static int transform_function(IrFunction *f, int (*transform)(Loop *)) {
  if (!f)
    return 0;
  if (!f->first)
    return 0;
  Cfg *cfg = NULL;
  if (cfg_create(f, &cfg))
    return -1;
  int changed = 0;
  for (IrBlock *h = f->first; h; h = ir_block_successor(h)) {
    Loop loop;
    if (match_loop(cfg, h, &loop)) {
      int r = transform(&loop);
      if (r < 0) {
        cfg_destroy(cfg);
        return -1;
      }
      if (r > 0)
        changed = 1;
    }
  }
  cfg_destroy(cfg);
  return changed;
}

static int transform_loops(IrModule *m, int (*transform)(Loop *)) {
  if (!m)
    return -1;
  IR_FOREACH_FUNCTION(m, f) {
    if (transform_function(f, transform) != 0)
      return -1;
  }
  return 0;
}

int opt_pass_loop_vectorize_func(PassContext *ctx, IrFunction *f) {
  if (!ctx || !f)
    return -1;
  int r = transform_function(f, vectorize);
  if (r < 0)
    return -1;
  int changed = 0;
  if (r > 0)
    changed = 1;
  return changed;
}

int opt_pass_loop_unroll_func(PassContext *ctx, IrFunction *f) {
  if (!ctx || !f)
    return -1;
  int r = transform_function(f, unroll);
  if (r < 0)
    return -1;
  int changed = 0;
  if (r > 0)
    changed = 1;
  return changed;
}

int opt_pass_loop_vectorize(IrModule *m) {
  if (m && m->has_ordered_memory)
    return 0;
  PassContext *ctx = pass_context_new(m);
  if (!ctx)
    return -1;
  int made_change = 0;
  IR_FOREACH_FUNCTION(m, f) {
    pass_context_set_function(ctx, f);
    int r = opt_pass_loop_vectorize_func(ctx, f);
    if (r < 0) {
      analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
      pass_context_free(ctx);
      return -1;
    }
    if (r > 0)
      made_change = 1;
  }
  analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
  pass_context_free(ctx);
  return made_change ? 1 : 0;
}

int opt_pass_loop_unroll(IrModule *m) { 
  PassContext *ctx = pass_context_new(m);
  if (!ctx)
    return -1;
  int made_change = 0;
  IR_FOREACH_FUNCTION(m, f) {
    pass_context_set_function(ctx, f);
    int r = opt_pass_loop_unroll_func(ctx, f);
    if (r < 0) {
      analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
      pass_context_free(ctx);
      return -1;
    }
    if (r > 0)
      made_change = 1;
  }
  analysis_cache_free((AnalysisCache *)pass_context_analyses(ctx));
  pass_context_free(ctx);
  return made_change ? 1 : 0;
}
