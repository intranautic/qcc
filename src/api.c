#include "qcc/api.h"
#include "ir_pool.h"
#include "qcc/llir.h"

/* Functions within a module. */
IrFuncH ir_func_handle(IrModule *m, IrFunction *f) {
  if (!m || !f || f->module != m)
    return 0;
  return ir_func_from_handle(m, f->handle) == f ? f->handle : 0;
}

IrFunction *ir_func_from_handle(IrModule *m, IrFuncH h) {
  return m ? ir_pool_get(m->func_pool, h) : NULL;
}

size_t ir_func_count(IrModule *m) {
  return m ? ir_pool_count(m->func_pool) : 0;
}

IrFuncH ir_func_first(IrModule *m) {
  return m && m->first ? m->first->handle : 0;
}

IrFunction *ir_func_successor(const IrFunction *f) {
  return f && f->module ? ir_pool_get(f->module->func_pool, f->order_next) : NULL;
}

IrFuncH ir_func_next(IrModule *m, IrFuncH h) {
  IrFunction *cur = ir_func_from_handle(m, h);
  IrFunction *next = ir_func_successor(cur);
  return next ? next->handle : 0;
}

/* Blocks within a function. */
IrBlockH ir_block_handle(IrFunction *f, IrBlock *b) {
  return b && ir_block_from_handle(f, b->handle) == b ? b->handle : 0;
}

IrBlock *ir_block_from_handle(IrFunction *f, IrBlockH h) {
  return f ? ir_pool_get(f->block_pool, h) : NULL;
}

size_t ir_block_count(IrFunction *f) {
  return f ? ir_pool_count(f->block_pool) : 0;
}

IrBlockH ir_block_first(IrFunction *f) {
  return f && f->first ? f->first->handle : 0;
}

IrBlock *ir_block_successor(const IrBlock *b) {
  return b && b->function ? ir_pool_get(b->function->block_pool, b->order_next) : NULL;
}

IrBlockH ir_block_next(IrFunction *f, IrBlockH h) {
  IrBlock *cur, *next;
  if (!f || h == 0)
    return 0;
  cur = ir_block_from_handle(f, h);
  next = ir_block_successor(cur);
  return next ? ir_block_handle(f, next) : 0;
}

/* Instructions within a block. */
IrInstH ir_inst_handle(IrBlock *b, IrInst *i) {
  return i && ir_inst_from_handle(b, i->handle) == i ? i->handle : 0;
}

IrInst *ir_inst_from_handle(IrBlock *b, IrInstH h) {
  IrInst *i = b && b->function ? ir_pool_get(b->function->inst_pool, h) : NULL;
  return i && i->block == b ? i : NULL;
}

size_t ir_inst_count(IrBlock *b) {
  return b ? b->inst_count : 0;
}

IrInstH ir_inst_first(IrBlock *b) {
  return b && b->first ? b->first->handle : 0;
}

IrInst *ir_inst_successor(const IrInst *i) {
  IrInst *next;
  if (!i || !i->block || !i->block->function)
    return NULL;
  next = ir_pool_get(i->block->function->inst_pool, i->order_next);
  return next && next->block == i->block ? next : NULL;
}

IrInstH ir_inst_next(IrBlock *b, IrInstH h) {
  IrInst *cur, *next;
  if (!b || h == 0)
    return 0;
  cur = ir_inst_from_handle(b, h);
  next = ir_inst_successor(cur);
  return next ? ir_inst_handle(b, next) : 0;
}

/* Temporaries within a function. */
IrTempH ir_temp_handle(IrFunction *f, IrTemp *t) {
  if (!f || !t)
    return 0;
  IrTempH h = t->id + 1;
  return ir_temp_from_handle(f, h) == t ? h : 0;
}

IrTemp *ir_temp_from_handle(IrFunction *f, IrTempH h) {
  return f ? ir_pool_get(f->temp_pool, h) : NULL;
}

IrTempH ir_temp_first(IrFunction *f) {
  return f ? f->newest_temp : 0;
}

IrTempH ir_temp_next(IrFunction *f, IrTempH h) {
  IrTemp *cur = ir_temp_from_handle(f, h);
  return cur ? cur->older : 0;
}

/* Data objects within a module. */
IrDataH ir_data_handle(IrModule *m, IrData *d) {
  if (!m || !d || d->module != m)
    return 0;
  return ir_data_from_handle(m, d->handle) == d ? d->handle : 0;
}

IrData *ir_data_from_handle(IrModule *m, IrDataH h) {
  return m ? ir_pool_get(m->data_pool, h) : NULL;
}

size_t ir_data_count(IrModule *m) {
  return m ? ir_pool_count(m->data_pool) : 0;
}

IrDataH ir_data_first(IrModule *m) {
  return m && m->data_first ? m->data_first->handle : 0;
}

IrData *ir_data_successor(const IrData *d) {
  return d && d->module ? ir_pool_get(d->module->data_pool, d->order_next) : NULL;
}

IrDataH ir_data_next(IrModule *m, IrDataH h) {
  IrData *cur = ir_data_from_handle(m, h);
  IrData *next = ir_data_successor(cur);
  return next ? next->handle : 0;
}
