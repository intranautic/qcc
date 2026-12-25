#include "qcc/api.h"
#include "qcc/llir.h"

/* Functions within a module. */
IrFuncH ir_func_handle(IrModule *m, IrFunction *f) {
  size_t i = 1;
  if (!m || !f)
    return 0;
  for (IrFunction *cur = m->first; cur; cur = cur->next, i++)
    if (cur == f)
      return (IrFuncH)i;
  return 0;
}

IrFunction *ir_func_from_handle(IrModule *m, IrFuncH h) {
  size_t i = 1;
  if (!m || h == 0)
    return NULL;
  for (IrFunction *cur = m->first; cur; cur = cur->next, i++)
    if (i == h)
      return cur;
  return NULL;
}

size_t ir_func_count(IrModule *m) {
  size_t n = 0;
  if (!m)
    return 0;
  for (IrFunction *cur = m->first; cur; cur = cur->next)
    n++;
  return n;
}

IrFuncH ir_func_first(IrModule *m) {
  if (!m || !m->first)
    return 0;
  return 1;
}

IrFuncH ir_func_next(IrModule *m, IrFuncH h) {
  IrFunction *cur;
  if (!m || h == 0)
    return 0;
  cur = ir_func_from_handle(m, h);
  if (!cur || !cur->next)
    return 0;
  return ir_func_handle(m, cur->next);
}

/* Blocks within a function. */
IrBlockH ir_block_handle(IrFunction *f, IrBlock *b) {
  size_t i = 1;
  if (!f || !b)
    return 0;
  for (IrBlock *cur = f->first; cur; cur = cur->next, i++)
    if (cur == b)
      return (IrBlockH)i;
  return 0;
}

IrBlock *ir_block_from_handle(IrFunction *f, IrBlockH h) {
  size_t i = 1;
  if (!f || h == 0)
    return NULL;
  for (IrBlock *cur = f->first; cur; cur = cur->next, i++)
    if (i == h)
      return cur;
  return NULL;
}

size_t ir_block_count(IrFunction *f) {
  size_t n = 0;
  if (!f)
    return 0;
  for (IrBlock *cur = f->first; cur; cur = cur->next)
    n++;
  return n;
}

IrBlockH ir_block_first(IrFunction *f) {
  if (!f || !f->first)
    return 0;
  return 1;
}

IrBlockH ir_block_next(IrFunction *f, IrBlockH h) {
  IrBlock *cur;
  if (!f || h == 0)
    return 0;
  cur = ir_block_from_handle(f, h);
  if (!cur || !cur->next)
    return 0;
  return ir_block_handle(f, cur->next);
}

/* Instructions within a block. */
IrInstH ir_inst_handle(IrBlock *b, IrInst *i) {
  size_t n = 1;
  if (!b || !i)
    return 0;
  for (IrInst *cur = b->first; cur; cur = cur->next, n++)
    if (cur == i)
      return (IrInstH)n;
  return 0;
}

IrInst *ir_inst_from_handle(IrBlock *b, IrInstH h) {
  size_t n = 1;
  if (!b || h == 0)
    return NULL;
  for (IrInst *cur = b->first; cur; cur = cur->next, n++)
    if (n == h)
      return cur;
  return NULL;
}

size_t ir_inst_count(IrBlock *b) {
  size_t n = 0;
  if (!b)
    return 0;
  for (IrInst *cur = b->first; cur; cur = cur->next)
    n++;
  return n;
}

IrInstH ir_inst_first(IrBlock *b) {
  if (!b || !b->first)
    return 0;
  return 1;
}

IrInstH ir_inst_next(IrBlock *b, IrInstH h) {
  IrInst *cur;
  if (!b || h == 0)
    return 0;
  cur = ir_inst_from_handle(b, h);
  if (!cur || !cur->next)
    return 0;
  return ir_inst_handle(b, cur->next);
}

/* Temporaries within a function. */
IrTempH ir_temp_handle(IrFunction *f, IrTemp *t) {
  if (!f || !t)
    return 0;
  for (IrTemp *cur = f->temps; cur; cur = cur->next)
    if (cur == t)
      return (IrTempH)(cur->id + 1);
  return 0;
}

IrTemp *ir_temp_from_handle(IrFunction *f, IrTempH h) {
  if (!f || h == 0)
    return NULL;
  for (IrTemp *cur = f->temps; cur; cur = cur->next)
    if (cur->id == h - 1)
      return cur;
  return NULL;
}

IrTempH ir_temp_first(IrFunction *f) {
  if (!f || !f->temps)
    return 0;
  return ir_temp_handle(f, f->temps);
}

IrTempH ir_temp_next(IrFunction *f, IrTempH h) {
  IrTemp *cur;
  if (!f || h == 0)
    return 0;
  cur = ir_temp_from_handle(f, h);
  if (!cur || !cur->next)
    return 0;
  return ir_temp_handle(f, cur->next);
}

/* Data objects within a module. */
IrDataH ir_data_handle(IrModule *m, IrData *d) {
  size_t n = 1;
  if (!m || !d)
    return 0;
  for (IrData *cur = m->data_first; cur; cur = cur->next, n++)
    if (cur == d)
      return (IrDataH)n;
  return 0;
}

IrData *ir_data_from_handle(IrModule *m, IrDataH h) {
  size_t n = 1;
  if (!m || h == 0)
    return NULL;
  for (IrData *cur = m->data_first; cur; cur = cur->next, n++)
    if (n == h)
      return cur;
  return NULL;
}

size_t ir_data_count(IrModule *m) {
  /* Keep in sync with IrModule::data_count when maintained. */
  size_t n = 0;
  if (!m)
    return 0;
  for (IrData *cur = m->data_first; cur; cur = cur->next)
    n++;
  return n;
}

IrDataH ir_data_first(IrModule *m) {
  if (!m || !m->data_first)
    return 0;
  return 1;
}

IrDataH ir_data_next(IrModule *m, IrDataH h) {
  IrData *cur;
  if (!m || h == 0)
    return 0;
  cur = ir_data_from_handle(m, h);
  if (!cur || !cur->next)
    return 0;
  return ir_data_handle(m, cur->next);
}
