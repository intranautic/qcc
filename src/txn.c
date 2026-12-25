#include "qcc/txn.h"
#include "ir_pool.h"
#include "qcc/llir.h"

#include <stdlib.h>
#include <string.h>

struct IrTxn {
  IrFunction *function;
  IrFunction *snapshot;
  int changed;
};

/* ------------------------------------------------------------------ */
/* Deep copy helpers                                                  */
/* ------------------------------------------------------------------ */

static IrValue map_value(IrValue v, IrFunction *dst) {
  if (v.temp)
    v.temp = ir_pool_get(dst->temp_pool, v.temp->id + 1);
  return v;
}

static IrBlock *find_block(IrBlock *b, IrBlock **old_blocks, IrBlock **new_blocks,
                           size_t nblk) {
  if (!b)
    return NULL;
  for (size_t i = 0; i < nblk; i++) {
    if (old_blocks[i] == b)
      return new_blocks[i];
  }
  return NULL;
}

static void free_function_contents(IrFunction *f) {
  if (!f)
    return;
  IrBlock *b = f->first;
  while (b) {
    IrBlock *nb = b->next;
    IrInst *in = b->first;
    while (in) {
      IrInst *ni = in->next;
      free(in->callee);
      free(in->args);
      free(in->phi);
      free(in);
      in = ni;
    }
    free(b->name);
    free(b);
    b = nb;
  }
  f->first = NULL;
  f->last = NULL;

  ir_pool_free(f->temp_pool);
  f->temp_pool = NULL;

  IrParam *p = f->params;
  while (p) {
    IrParam *np = p->next;
    free(p->name);
    free(p);
    p = np;
  }
  f->params = NULL;
  f->last_param = NULL;

  free(f->name);
  f->name = NULL;
}

static int copy_function(IrFunction *dst, const IrFunction *src) {
  IrPool *temps = NULL;
  uint32_t high = ir_pool_limit(dst->temp_pool);
  if (ir_pool_limit(src->temp_pool) > high)
    high = ir_pool_limit(src->temp_pool);
  if (high && !ir_pool_reserve_ids(&temps, sizeof(IrTemp), high))
    goto fail;
  for (size_t i = 0; i < ir_temp_count(src); ++i) {
    const IrTemp *t = ir_pool_at(src->temp_pool, i);
    IrTemp *copy = ir_pool_restore(&temps, sizeof(*t), t->id + 1);
    if (!copy)
      goto fail;
    *copy = *t;
    copy->owner = dst;
  }
  free_function_contents(dst);

  dst->name = src->name ? strdup(src->name) : NULL;
  dst->result = src->result;
  dst->variadic = src->variadic;
  dst->exported = src->exported;
  dst->version = src->version;
  /* The module owns dst->next. A rollback must preserve its siblings. */
  dst->temp_pool = temps;
  dst->newest_temp = src->newest_temp;
  dst->scratch_count = src->scratch_count;

  /* params */
  IrParam *last_param = NULL;
  for (const IrParam *p = src->params; p; p = p->next) {
    IrParam *np = calloc(1, sizeof(*np));
    np->name = p->name ? strdup(p->name) : NULL;
    np->type = p->type;
    np->value = map_value(p->value, dst);
    np->next = NULL;
    if (!dst->params)
      dst->params = np;
    else
      last_param->next = np;
    last_param = np;
  }
  dst->last_param = last_param;

  /* blocks */
  size_t nblk = 0;
  for (const IrBlock *b = src->first; b; b = b->next)
    nblk++;
  IrBlock **old_blocks = nblk ? calloc(nblk, sizeof(*old_blocks)) : NULL;
  IrBlock **new_blocks = nblk ? calloc(nblk, sizeof(*new_blocks)) : NULL;
  size_t bi = 0;
  for (const IrBlock *b = src->first; b; b = b->next) {
    old_blocks[bi] = (IrBlock *)b;
    new_blocks[bi] = calloc(1, sizeof(*new_blocks[bi]));
    new_blocks[bi]->name = b->name ? strdup(b->name) : NULL;
    new_blocks[bi]->function = dst;
    new_blocks[bi]->term = b->term;
    new_blocks[bi]->value = map_value(b->value, dst);
    new_blocks[bi]->target = NULL;
    new_blocks[bi]->otherwise = NULL;
    new_blocks[bi]->first = NULL;
    new_blocks[bi]->last = NULL;
    new_blocks[bi]->next = NULL;
    bi++;
  }
  for (bi = 0; bi < nblk; bi++)
    new_blocks[bi]->next = (bi + 1 < nblk) ? new_blocks[bi + 1] : NULL;
  dst->first = nblk ? new_blocks[0] : NULL;
  dst->last = nblk ? new_blocks[nblk - 1] : NULL;

  /* remap block targets */
  bi = 0;
  for (const IrBlock *b = src->first; b; b = b->next) {
    new_blocks[bi]->target = find_block(b->target, old_blocks, new_blocks, nblk);
    new_blocks[bi]->otherwise =
        find_block(b->otherwise, old_blocks, new_blocks, nblk);
    bi++;
  }

  /* clone instructions */
  bi = 0;
  for (const IrBlock *b = src->first; b; b = b->next) {
    IrInst *last_inst = NULL;
    for (const IrInst *in = b->first; in; in = in->next) {
      IrInst *ni = calloc(1, sizeof(*ni));
      ni->op = in->op;
      ni->dest = map_value(in->dest, dst);
      ni->a = map_value(in->a, dst);
      ni->b = map_value(in->b, dst);
      ni->callee = in->callee ? strdup(in->callee) : NULL;
      ni->nargs = in->nargs;
      if (in->nargs) {
        ni->args = calloc(in->nargs, sizeof(*ni->args));
        for (size_t k = 0; k < in->nargs; k++)
          ni->args[k] = map_value(in->args[k], dst);
      } else {
        ni->args = NULL;
      }
      ni->nphi = in->nphi;
      if (in->nphi) {
        ni->phi = calloc(in->nphi, sizeof(*ni->phi));
        for (size_t k = 0; k < in->nphi; k++) {
          ni->phi[k].block =
              find_block(in->phi[k].block, old_blocks, new_blocks, nblk);
          ni->phi[k].value =
              map_value(in->phi[k].value, dst);
        }
      } else {
        ni->phi = NULL;
      }
      ni->next = NULL;
      ni->callee_val = map_value(in->callee_val, dst);
      ni->named_nargs = in->named_nargs;
      ni->indirect = in->indirect;
      ni->variadic = in->variadic;
      ni->mem_width = in->mem_width;
      ni->mem_signed = in->mem_signed;

      if (!new_blocks[bi]->first)
        new_blocks[bi]->first = ni;
      if (last_inst)
        last_inst->next = ni;
      last_inst = ni;
    }
    new_blocks[bi]->last = last_inst;
    bi++;
  }

  free(old_blocks);
  free(new_blocks);
  return 0;
fail:
  ir_pool_free(temps);
  return -1;
}

static IrFunction *clone_function(const IrFunction *src) {
  if (!src)
    return NULL;
  IrFunction *dst = calloc(1, sizeof(*dst));
  if (!dst)
    return NULL;
  if (copy_function(dst, src) < 0) {
    free(dst);
    return NULL;
  }
  return dst;
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

IrTxn *ir_txn_begin(IrFunction *f) {
  IrTxn *txn = calloc(1, sizeof(*txn));
  if (!txn)
    return NULL;
  txn->function = f;
  txn->snapshot = clone_function(f);
  if (!txn->snapshot) {
    free(txn);
    return NULL;
  }
  txn->changed = 0;
  return txn;
}

int ir_txn_commit(IrTxn *txn) {
  if (!txn)
    return -1;
  ir_temp_cleanup(txn->function);
  free_function_contents(txn->snapshot);
  free(txn->snapshot);
  txn->snapshot = NULL;
  return 0;
}

int ir_txn_rollback(IrTxn *txn) {
  if (!txn || !txn->function)
    return -1;
  if (!txn->snapshot || copy_function(txn->function, txn->snapshot) < 0)
    return -1;
  txn->changed = 0;
  return 0;
}

void ir_txn_free(IrTxn *txn) {
  if (!txn)
    return;
  free_function_contents(txn->snapshot);
  free(txn->snapshot);
  free(txn);
}

int ir_txn_changed(const IrTxn *txn) {
  return txn ? txn->changed : 0;
}

void ir_txn_set_changed(IrTxn *txn, int v) {
  if (txn)
    txn->changed = v;
}

IrFunction *ir_txn_function(const IrTxn *txn) {
  return txn ? txn->function : NULL;
}
