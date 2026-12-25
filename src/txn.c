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

static IrBlock *find_block(IrBlock *b, IrFunction *dst) {
  return b ? ir_pool_get(dst->block_pool, b->handle) : NULL;
}

static void free_function_contents(IrFunction *f) {
  if (!f)
    return;
  IrBlock *b = f->first;
  while (b) {
    IrBlock *nb = ir_block_successor(b);
    IrInst *in = b->first;
    while (in) {
      IrInst *ni = ir_inst_successor(in);
      free(in->callee);
      free(in->args);
      free(in->phi);
      in = ni;
    }
    free(b->name);
    b = nb;
  }
  ir_pool_free(f->inst_pool);
  f->inst_pool = NULL;
  ir_pool_free(f->block_pool);
  f->block_pool = NULL;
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

static int reserve_snapshot(IrPool **pool, size_t size, const IrPool *src,
                            const IrPool *dst) {
  uint32_t a = ir_pool_limit(src), b = ir_pool_limit(dst);
  return (!a && !b) || ir_pool_reserve_ids(pool, size, a > b ? a : b);
}

static int copy_function(IrFunction *dst, const IrFunction *src) {
  IrPool *temps = NULL;
  IrPool *blocks = NULL;
  IrPool *insts = NULL;
  if (!reserve_snapshot(&insts, sizeof(IrInst), src->inst_pool, dst->inst_pool))
    goto fail;
  for (size_t k = 0; k < ir_pool_count(src->inst_pool); ++k) {
    const IrInst *i = ir_pool_at(src->inst_pool, k);
    if (!ir_pool_restore(&insts, sizeof(*i), i->handle))
      goto fail;
  }
  if (!reserve_snapshot(&temps, sizeof(IrTemp), src->temp_pool, dst->temp_pool) ||
      !reserve_snapshot(&blocks, sizeof(IrBlock), src->block_pool, dst->block_pool))
    goto fail;
  for (size_t i = 0; i < ir_temp_count(src); ++i) {
    const IrTemp *t = ir_pool_at(src->temp_pool, i);
    IrTemp *copy = ir_pool_restore(&temps, sizeof(*t), t->id + 1);
    if (!copy)
      goto fail;
    *copy = *t;
    copy->owner = dst;
  }
  for (const IrBlock *b = src->first; b; b = ir_block_successor(b))
    if (!ir_pool_restore(&blocks, sizeof(*b), b->handle))
      goto fail;
  free_function_contents(dst);
  dst->block_pool = blocks;
  dst->inst_pool = insts;

  dst->name = src->name ? strdup(src->name) : NULL;
  dst->result = src->result;
  dst->variadic = src->variadic;
  dst->exported = src->exported;
  dst->version = src->version;
  /* The module owns dst->order_next. A rollback must preserve its siblings. */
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
  for (const IrBlock *b = src->first; b; b = ir_block_successor(b)) {
    IrBlock *copy = ir_pool_get(blocks, b->handle);
    copy->handle = b->handle;
    copy->name = b->name ? strdup(b->name) : NULL;
    copy->function = dst;
    copy->term = b->term;
    copy->value = map_value(b->value, dst);
    copy->target = find_block(b->target, dst);
    copy->otherwise = find_block(b->otherwise, dst);
    copy->order_prev = b->order_prev;
    copy->order_next = 0;
    if (dst->last)
      dst->last->order_next = copy->handle;
    else
      dst->first = copy;
    dst->last = copy;
    IrInst *last_inst = NULL;
    for (const IrInst *in = b->first; in; in = ir_inst_successor(in)) {
      IrInst *ni = ir_pool_get(insts, in->handle);
      ni->block = copy;
      ni->handle = in->handle;
      ni->order_prev = in->order_prev;
      copy->inst_count++;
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
              find_block(in->phi[k].block, dst);
          ni->phi[k].value =
              map_value(in->phi[k].value, dst);
        }
      } else {
        ni->phi = NULL;
      }
      ni->order_next = 0;
      ni->callee_val = map_value(in->callee_val, dst);
      ni->named_nargs = in->named_nargs;
      ni->indirect = in->indirect;
      ni->variadic = in->variadic;
      ni->mem_width = in->mem_width;
      ni->mem_signed = in->mem_signed;

      if (!copy->first)
        copy->first = ni;
      if (last_inst)
        last_inst->order_next = ni->handle;
      last_inst = ni;
    }
    copy->last = last_inst;
  }

  return 0;
fail:
  ir_pool_free(insts);
  ir_pool_free(blocks);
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

/* ------------------------------------------------------------------ */
/* Module transactions                                                 */
/* ------------------------------------------------------------------ */

struct IrModuleTxn {
  IrModule *module;
  uint32_t *func_handles; /* recorded function ordering */
  size_t func_count;
  uint32_t *data_handles; /* recorded data ordering */
  size_t data_count;
  IrTxn **func_txns; /* parallel to func_handles; NULL until snapshotted */
  int changed;
};

static int handle_recorded(const uint32_t *handles, size_t count,
                           uint32_t handle) {
  for (size_t i = 0; i < count; i++)
    if (handles[i] == handle)
      return 1;
  return 0;
}

/* A snapshot is only usable while its function still occupies its slot. */
static int function_txn_alive(const IrModuleTxn *txn, size_t i) {
  IrFunction *f = ir_pool_get(txn->module->func_pool, txn->func_handles[i]);
  return f && txn->func_txns[i] && ir_txn_function(txn->func_txns[i]) == f;
}

static void destroy_function(IrModule *m, IrFunction *f) {
  free_function_contents(f);
  ir_pool_remove(m->func_pool, f->handle);
}

static void destroy_data(IrModule *m, IrData *d) {
  IrDataPatch *p = d->patches;
  while (p) {
    IrDataPatch *next = p->next;
    free(p->symbol);
    free(p);
    p = next;
  }
  free(d->name);
  free(d->bytes);
  ir_pool_remove(m->data_pool, d->handle);
}

IrModuleTxn *ir_txn_begin_module(IrModule *m) {
  if (!m)
    return NULL;
  IrModuleTxn *txn = calloc(1, sizeof *txn);
  if (!txn)
    return NULL;
  txn->module = m;
  size_t funcs = 0, data = 0;
  for (IrFunction *f = m->first; f; f = ir_func_successor(f))
    funcs++;
  for (IrData *d = m->data_first; d; d = ir_data_successor(d))
    data++;
  txn->func_handles = calloc(funcs ? funcs : 1, sizeof *txn->func_handles);
  txn->data_handles = calloc(data ? data : 1, sizeof *txn->data_handles);
  txn->func_txns = calloc(funcs ? funcs : 1, sizeof *txn->func_txns);
  if (!txn->func_handles || !txn->data_handles || !txn->func_txns)
    goto fail;
  size_t i = 0;
  for (IrFunction *f = m->first; f; f = ir_func_successor(f))
    txn->func_handles[i++] = f->handle;
  txn->func_count = funcs;
  i = 0;
  for (IrData *d = m->data_first; d; d = ir_data_successor(d))
    txn->data_handles[i++] = d->handle;
  txn->data_count = data;
  txn->changed = 0;
  return txn;
fail:
  free(txn->func_handles);
  free(txn->data_handles);
  free(txn->func_txns);
  free(txn);
  return NULL;
}

IrTxn *ir_txn_module_function(IrModuleTxn *txn, IrFunction *f) {
  if (!txn || !f)
    return NULL;
  for (size_t i = 0; i < txn->func_count; i++) {
    if (txn->func_handles[i] != f->handle)
      continue;
    if (!txn->func_txns[i]) {
      txn->func_txns[i] = ir_txn_begin(f);
      if (!txn->func_txns[i])
        return NULL;
      txn->changed = 1;
    }
    return txn->func_txns[i];
  }
  return NULL;
}

int ir_txn_commit_module(IrModuleTxn *txn) {
  if (!txn || !txn->module)
    return -1;
  for (size_t i = 0; i < txn->func_count; i++) {
    IrTxn *ft = txn->func_txns[i];
    if (!ft)
      continue;
    if (function_txn_alive(txn, i) && ir_txn_commit(ft) < 0)
      return -1;
    ir_txn_free(ft);
    txn->func_txns[i] = NULL;
  }
  free(txn->func_handles);
  free(txn->data_handles);
  free(txn->func_txns);
  txn->func_handles = NULL;
  txn->data_handles = NULL;
  txn->func_txns = NULL;
  txn->func_count = 0;
  txn->data_count = 0;
  return 0;
}

int ir_txn_rollback_module(IrModuleTxn *txn) {
  if (!txn || !txn->module)
    return -1;
  IrModule *m = txn->module;

  /* Restore snapshotted function contents while their slots still exist. */
  for (size_t i = 0; i < txn->func_count; i++) {
    IrTxn *ft = txn->func_txns[i];
    if (!ft)
      continue;
    if (function_txn_alive(txn, i) && ir_txn_rollback(ft) < 0)
      return -1;
    ir_txn_free(ft);
    txn->func_txns[i] = NULL;
  }

  /* Drop definitions created inside the transaction. */
  for (IrFunction *f = m->first; f;) {
    IrFunction *next = ir_func_successor(f);
    if (!handle_recorded(txn->func_handles, txn->func_count, f->handle))
      destroy_function(m, f);
    f = next;
  }
  for (IrData *d = m->data_first; d;) {
    IrData *next = ir_data_successor(d);
    if (!handle_recorded(txn->data_handles, txn->data_count, d->handle))
      destroy_data(m, d);
    d = next;
  }

  /* Rebuild the recorded ordering over the surviving nodes. */
  IrFunction *first = NULL, *last = NULL;
  for (size_t i = 0; i < txn->func_count; i++) {
    IrFunction *f = ir_pool_get(m->func_pool, txn->func_handles[i]);
    if (!f)
      continue;
    f->order_next = 0;
    if (last)
      last->order_next = f->handle;
    else
      first = f;
    last = f;
  }
  m->first = first;
  m->last = last;

  IrData *data_first = NULL, *data_last = NULL;
  size_t data_count = 0;
  for (size_t i = 0; i < txn->data_count; i++) {
    IrData *d = ir_pool_get(m->data_pool, txn->data_handles[i]);
    if (!d)
      continue;
    d->order_next = 0;
    if (data_last)
      data_last->order_next = d->handle;
    else
      data_first = d;
    data_last = d;
    data_count++;
  }
  m->data_first = data_first;
  m->data_last = data_last;
  m->data_count = data_count;
  m->version++;
  txn->changed = 0;
  return 0;
}

void ir_txn_free_module(IrModuleTxn *txn) {
  if (!txn)
    return;
  for (size_t i = 0; i < txn->func_count; i++)
    ir_txn_free(txn->func_txns[i]);
  free(txn->func_handles);
  free(txn->data_handles);
  free(txn->func_txns);
  free(txn);
}

IrModule *ir_txn_module(const IrModuleTxn *txn) {
  return txn ? txn->module : NULL;
}

int ir_txn_module_changed(const IrModuleTxn *txn) {
  return txn ? txn->changed : 0;
}

void ir_txn_module_set_changed(IrModuleTxn *txn, int v) {
  if (txn)
    txn->changed = v;
}
