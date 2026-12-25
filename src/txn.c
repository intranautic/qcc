#include "qcc/txn.h"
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

static IrValue map_value(IrValue v, IrTemp **old_temps, IrTemp **new_temps,
                         size_t ntemp) {
  if (v.temp) {
    for (size_t i = 0; i < ntemp; i++) {
      if (old_temps[i] == (IrTemp *)v.temp) {
        v.temp = new_temps[i];
        return v;
      }
    }
  }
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

  IrTemp *t = f->temps;
  while (t) {
    IrTemp *nt = t->next;
    free(t);
    t = nt;
  }
  f->temps = NULL;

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

static void copy_function(IrFunction *dst, const IrFunction *src) {
  if (!dst)
    return;
  free_function_contents(dst);
  if (!src)
    return;

  dst->name = src->name ? strdup(src->name) : NULL;
  dst->result = src->result;
  dst->variadic = src->variadic;
  dst->exported = src->exported;
  dst->version = src->version;
  /* The module owns dst->next. A rollback must preserve its siblings. */
  dst->next_temp_id = src->next_temp_id;
  dst->scratch_count = src->scratch_count;

  /* temps */
  size_t ntemp = 0;
  for (const IrTemp *t = src->temps; t; t = t->next)
    ntemp++;
  IrTemp **old_temps = ntemp ? calloc(ntemp, sizeof(*old_temps)) : NULL;
  IrTemp **new_temps = ntemp ? calloc(ntemp, sizeof(*new_temps)) : NULL;
  size_t ti = 0;
  for (const IrTemp *t = src->temps; t; t = t->next) {
    old_temps[ti] = (IrTemp *)t;
    new_temps[ti] = calloc(1, sizeof(*new_temps[ti]));
    new_temps[ti]->owner = dst;
    new_temps[ti]->type = t->type;
    new_temps[ti]->id = t->id;
    new_temps[ti]->scratch = t->scratch;
    new_temps[ti]->next = NULL;
    ti++;
  }
  for (ti = 0; ti < ntemp; ti++)
    new_temps[ti]->next = (ti + 1 < ntemp) ? new_temps[ti + 1] : NULL;
  dst->temps = ntemp ? new_temps[0] : NULL;

  /* params */
  IrParam *last_param = NULL;
  for (const IrParam *p = src->params; p; p = p->next) {
    IrParam *np = calloc(1, sizeof(*np));
    np->name = p->name ? strdup(p->name) : NULL;
    np->type = p->type;
    np->value = map_value(p->value, old_temps, new_temps, ntemp);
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
    new_blocks[bi]->value = map_value(b->value, old_temps, new_temps, ntemp);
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
      ni->dest = map_value(in->dest, old_temps, new_temps, ntemp);
      ni->a = map_value(in->a, old_temps, new_temps, ntemp);
      ni->b = map_value(in->b, old_temps, new_temps, ntemp);
      ni->callee = in->callee ? strdup(in->callee) : NULL;
      ni->nargs = in->nargs;
      if (in->nargs) {
        ni->args = calloc(in->nargs, sizeof(*ni->args));
        for (size_t k = 0; k < in->nargs; k++)
          ni->args[k] = map_value(in->args[k], old_temps, new_temps, ntemp);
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
              map_value(in->phi[k].value, old_temps, new_temps, ntemp);
        }
      } else {
        ni->phi = NULL;
      }
      ni->next = NULL;
      ni->callee_val = map_value(in->callee_val, old_temps, new_temps, ntemp);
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

  free(old_temps);
  free(new_temps);
  free(old_blocks);
  free(new_blocks);
}

static IrFunction *clone_function(const IrFunction *src) {
  if (!src)
    return NULL;
  IrFunction *dst = calloc(1, sizeof(*dst));
  if (!dst)
    return NULL;
  copy_function(dst, src);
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
  if (txn->snapshot)
    copy_function(txn->function, txn->snapshot);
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
