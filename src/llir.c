#include "qcc/llir.h"
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

static int scalar(IrType t) { return t >= IR_W && t <= IR_D; }
static int integer_type(IrType t) {
  return t == IR_W || t == IR_L || t == IR_PTR;
}

static int valid_name(const char *s) {
  const char *letters =
      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ._";
  if (!s || !*s || !strchr(letters, *s++))
    return 0;
  for (; *s; ++s)
    if (!strchr(letters, *s) && (*s < '0' || *s > '9'))
      return 0;
  return 1;
}

IrModule *ir_module_new(void) { return calloc(1, sizeof(IrModule)); }

IrFunction *ir_function(IrModule *m, const char *name, IrType result) {
  IrFunction *f;
  if (!m || !valid_name(name) || (result != IR_VOID && !scalar(result)))
    return NULL;
  for (f = m->first; f; f = f->next)
    if (!strcmp(name, f->name))
      return NULL;
  f = calloc(1, sizeof(*f));
  if (!f)
    return NULL;
  if (!(f->name = strdup(name))) {
    free(f);
    return NULL;
  }
  f->result = result;
  f->exported = 1;
  if (m->last)
    m->last->next = f;
  else
    m->first = f;
  m->version++;
  return m->last = f;
}

int ir_set_variadic(IrFunction *f, int variadic) {
  if (!f)
    return -1;
  f->variadic = variadic ? 1 : 0;
  f->version++;
  return 0;
}

int ir_set_export(IrFunction *f, int exported) {
  if (!f)
    return -1;
  f->exported = exported ? 1 : 0;
  f->version++;
  return 0;
}

static IrBlock *block_after(IrFunction *f, IrBlock *after, const char *name) {
  IrBlock *b;
  if (!f || !valid_name(name))
    return NULL;
  if (after && after->function != f)
    return NULL;
  for (b = f->first; b; b = b->next)
    if (!strcmp(b->name, name))
      return NULL;
  b = calloc(1, sizeof(*b));
  if (!b)
    return NULL;
  if (!(b->name = strdup(name))) {
    free(b);
    return NULL;
  }
  b->function = f;
  if (after) {
    b->next = after->next;
    after->next = b;
    if (f->last == after)
      f->last = b;
  } else {
    if (f->last)
      f->last->next = b;
    else
      f->first = b;
    f->last = b;
  }
  if (f)
    f->version++;
  return b;
}

IrBlock *ir_block(IrFunction *f, const char *name) {
  return block_after(f, NULL, name);
}

IrBlock *ir_block_insert_after(IrFunction *f, IrBlock *after,
                               const char *name) {
  if (!f || !after || after->function != f)
    return NULL;
  return block_after(f, after, name);
}

IrValue ir_none(void) { return (IrValue){IR_VOID, NULL, 0, NULL}; }
static IrValue invalid_value(void) {
  return (IrValue){IR_INVALID, NULL, 0, NULL};
}

IrValue ir_imm(IrType type, int64_t imm) {
  if (type != IR_W && type != IR_L && type != IR_PTR && type != IR_S &&
      type != IR_D)
    return invalid_value();
  return (IrValue){type, NULL, imm, NULL};
}

IrValue ir_global(const char *name, IrType type) {
  if (!name || !*name || (type != IR_PTR && type != IR_L))
    return invalid_value();
  return (IrValue){type, NULL, 0, name, 0};
}

IrValue ir_global_tls(const char *name, IrType type) {
  if (!name || !*name || (type != IR_PTR && type != IR_L))
    return invalid_value();
  return (IrValue){type, NULL, 0, name, 1};
}

IrValue ir_temp(IrFunction *f, IrType type) {
  if (!f || !scalar(type) || f->next_temp_id >= UINT32_MAX)
    return invalid_value();
  IrTemp *t = malloc(sizeof(*t));
  if (!t)
    return invalid_value();
  *t = (IrTemp){.next = f->temps, .owner = f, .type = type,
                .id = f->next_temp_id++};
  f->temps = t;
  f->version++;
  return (IrValue){type, t, 0, NULL};
}

IrValue ir_temp_scratch_typed(IrFunction *f, IrType type) {
  IrValue v = ir_temp(f, type);
  if (v.temp) {
    f->temps->scratch = 1;
    f->scratch_count++;
  }
  return v;
}

IrValue ir_temp_scratch(IrFunction *f) {
  return ir_temp_scratch_typed(f, IR_W);
}

static void mark_scratch(IrFunction *f, IrValue v) {
  if (v.temp && v.temp->owner == f && v.temp->scratch)
    ((IrTemp *)v.temp)->referenced = 1;
}

size_t ir_temp_cleanup(IrFunction *f) {
  if (!f || !f->scratch_count)
    return 0;
  for (IrParam *p = f->params; p; p = p->next)
    mark_scratch(f, p->value);
  for (IrBlock *b = f->first; b; b = b->next) {
    mark_scratch(f, b->value);
    for (IrInst *i = b->first; i; i = i->next) {
      mark_scratch(f, i->dest);
      mark_scratch(f, i->a);
      mark_scratch(f, i->b);
      mark_scratch(f, i->callee_val);
      for (size_t k = 0; k < i->nargs; k++)
        mark_scratch(f, i->args[k]);
      for (size_t k = 0; k < i->nphi; k++)
        mark_scratch(f, i->phi[k].value);
    }
  }
  size_t removed = 0;
  IrTemp **link = &f->temps;
  while (*link) {
    IrTemp *t = *link;
    if (t->scratch && !t->referenced) {
      *link = t->next;
      free(t);
      removed++;
    } else {
      t->referenced = 0;
      link = &t->next;
    }
  }
  f->scratch_count -= removed;
  if (removed)
    f->version++;
  return removed;
}

size_t ir_temp_id(const IrTemp *t) { return t ? t->id : 0; }
IrFunction *ir_temp_owner(const IrTemp *t) { return t ? t->owner : NULL; }
IrType ir_temp_type(const IrTemp *t) { return t ? t->type : IR_INVALID; }
size_t ir_temp_count(const IrFunction *f) {
  size_t n = 0;
  for (const IrTemp *t = f ? f->temps : NULL; t; t = t->next)
    n++;
  return n;
}

size_t ir_temp_id_limit(const IrFunction *f) {
  size_t limit = 0;
  for (const IrTemp *t = f ? f->temps : NULL; t; t = t->next)
    if (t->id + 1 > limit)
      limit = t->id + 1;
  return limit;
}

int ir_temp_types(const IrFunction *f, IrType *out, size_t count) {
  if (!f || (count && !out))
    return -1;
  size_t limit = ir_temp_id_limit(f);
  if (limit > count)
    return -1;
  for (size_t id = 0; id < limit; id++)
    out[id] = IR_INVALID;
  for (const IrTemp *t = f->temps; t; t = t->next) {
    if (t->id >= count)
      return -1;
    out[t->id] = t->type;
  }
  return 0;
}

const char *ir_data_lookup(IrModule *m, const char *name) {
  if (!m || !name)
    return NULL;
  for (IrData *d = m->data_first; d; d = d->next)
    if (!strcmp(d->name, name))
      return d->name;
  return NULL;
}

int ir_data_scalar(IrModule *m, const char *name, int width, int64_t init) {
  IrData *d;
  if (!m || !valid_name(name) || (width != 4 && width != 8))
    return -1;
  for (d = m->data_first; d; d = d->next)
    if (!strcmp(d->name, name))
      return -1;
  d = calloc(1, sizeof(*d));
  if (!d)
    return -1;
  d->name = strdup(name);
  if (!d->name) {
    free(d);
    return -1;
  }
  d->scalar = 1;
  d->width = width;
  d->init = init;
  if (m->data_last)
    m->data_last->next = d;
  else
    m->data_first = d;
  m->data_last = d;
  m->data_count++;
  m->version++;
  return 0;
}

int ir_data_blob(IrModule *m, const char *name, int align, const char *bytes,
                 size_t length) {
  IrData *d;
  if (!m || !name || !valid_name(name) || !bytes || length == 0)
    return -1;
  for (d = m->data_first; d; d = d->next)
    if (!strcmp(d->name, name))
      return -1;
  d = calloc(1, sizeof(*d));
  if (!d)
    return -1;
  d->name = strdup(name);
  d->bytes = malloc(length);
  if (!d->name || !d->bytes) {
    free(d->name);
    free(d->bytes);
    free(d);
    return -1;
  }
  memcpy(d->bytes, bytes, length);
  d->length = length;
  d->is_blob = 1;
  d->align = align;
  if (m->data_last)
    m->data_last->next = d;
  else
    m->data_first = d;
  m->data_last = d;
  m->data_count++;
  m->version++;
  return 0;
}

int ir_data_export(IrModule *m, const char *name) {
  IrData *d;
  if (!m || !name)
    return -1;
  for (d = m->data_first; d; d = d->next)
    if (!strcmp(d->name, name)) {
      d->exported = 1;
      m->version++;
      return 0;
    }
  return -1;
}

int ir_data_thread_local(IrModule *m, const char *name) {
  IrData *d;
  if (!m || !name)
    return -1;
  for (d = m->data_first; d; d = d->next)
    if (!strcmp(d->name, name)) {
      d->thread_local = 1;
      m->version++;
      return 0;
    }
  return -1;
}

int ir_data_patch(IrModule *m, const char *name, size_t offset,
                  const char *symbol, int64_t addend) {
  IrData *d = NULL;
  IrDataPatch *p;
  if (!m || !name || !symbol || !*symbol)
    return -1;
  for (d = m->data_first; d; d = d->next)
    if (!strcmp(d->name, name))
      break;
  if (!d || !d->is_blob || offset + 8 > d->length)
    return -1;
  p = calloc(1, sizeof(*p));
  if (!p)
    return -1;
  p->symbol = strdup(symbol);
  if (!p->symbol) {
    free(p);
    return -1;
  }
  p->offset = offset;
  p->addend = addend;
  p->next = d->patches;
  d->patches = p;
  m->version++;
  return 0;
}

const char *ir_data_string(IrModule *m, const char *bytes, size_t length) {
  IrData *d;
  char name[32];
  if (!m || !bytes)
    return NULL;
  d = calloc(1, sizeof(*d));
  if (!d)
    return NULL;
  /* Pruning may leave gaps in the sequence of string labels. */
  if (m->next_string < m->data_count)
    m->next_string = m->data_count;
  snprintf(name, sizeof name, ".str%zu", m->next_string++);
  d->name = strdup(name);
  d->bytes = malloc(length ? length : 1);
  if (!d->name || !d->bytes) {
    free(d->name);
    free(d->bytes);
    free(d);
    return NULL;
  }
  if (length)
    memcpy(d->bytes, bytes, length);
  d->length = length;
  if (m->data_last)
    m->data_last->next = d;
  else
    m->data_first = d;
  m->data_last = d;
  m->data_count++;
  m->version++;
  return d->name;
}

int ir_param(IrFunction *f, const char *name, IrType type, IrValue *out) {
  IrParam *p;
  IrValue v;
  if (!f || !valid_name(name) || !scalar(type) || !out)
    return -1;
  for (p = f->params; p; p = p->next)
    if (!strcmp(p->name, name))
      return -1;
  p = calloc(1, sizeof(*p));
  if (!p)
    return -1;
  if (!(p->name = strdup(name)) || (v = ir_temp(f, type)).type == IR_INVALID) {
    free(p->name);
    free(p);
    return -1;
  }
  p->type = type;
  p->value = v;
  if (f->last_param)
    f->last_param->next = p;
  else
    f->params = p;
  f->last_param = p;
  *out = v;
  f->version++;
  return 0;
}

static int usable(IrBlock *b, IrValue v) {
  if (v.temp)
    return v.temp->owner == b->function && v.type == v.temp->type;
  if (v.global)
    return v.type == IR_PTR || v.type == IR_L;
  return scalar(v.type);
}

static int is_binary_arith(IrOp op) { return op >= IR_ADD && op <= IR_SAR; }

static int is_compare(IrOp op) { return op >= IR_EQ && op <= IR_UGE; }

int ir_append(IrBlock *b, IrOp op, IrValue dest, IrValue a, IrValue rhs) {
  if (!b || b->term || !dest.temp || !usable(b, dest) || !usable(b, a) ||
      op < IR_COPY || op > IR_UGE)
    return -1;
  if (op == IR_COPY) {
    int same =
        a.type == dest.type || ((a.type == IR_L || a.type == IR_PTR) &&
                                (dest.type == IR_L || dest.type == IR_PTR));
    if (!same || rhs.type != IR_VOID || rhs.temp || rhs.global)
      return -1;
  } else if (is_binary_arith(op)) {
    int ok_type = integer_type(a.type) || a.type == IR_S || a.type == IR_D;
    if (a.type != dest.type || !ok_type || rhs.type != a.type ||
        !usable(b, rhs))
      return -1;
    if ((a.type == IR_S || a.type == IR_D) && op > IR_DIV)
      return -1;
  } else if (op == IR_NEG) {
    if (a.type != dest.type ||
        !(integer_type(a.type) || a.type == IR_S || a.type == IR_D))
      return -1;
  } else if (is_compare(op)) {
    if (dest.type != IR_W || !scalar(a.type) || a.type == IR_VOID ||
        rhs.type != a.type || !usable(b, rhs))
      return -1;
  } else {
    return -1;
  }
  IrInst *i = calloc(1, sizeof(*i));
  if (!i)
    return -1;
  *i = (IrInst){op, dest, a, rhs, NULL, NULL, 0, NULL, 0, NULL};
  if (b->last)
    b->last->next = i;
  else
    b->first = i;
  b->last = i;
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_neg(IrBlock *b, IrValue dest, IrValue a) {
  if (!b || b->term || !dest.temp || !usable(b, dest) || !usable(b, a) ||
      a.type != dest.type ||
      !(integer_type(a.type) || a.type == IR_S || a.type == IR_D))
    return -1;
  IrInst *i = calloc(1, sizeof(*i));
  if (!i)
    return -1;
  *i = (IrInst){IR_NEG, dest, a, ir_none(), NULL, NULL, 0, NULL, 0, NULL};
  if (b->last)
    b->last->next = i;
  else
    b->first = i;
  b->last = i;
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_ext(IrBlock *b, IrValue dest, IrValue a, int is_unsigned) {
  if (!b || b->term || !dest.temp || !usable(b, dest) ||
      (dest.type != IR_L && dest.type != IR_PTR) || !usable(b, a) ||
      a.type != IR_W)
    return -1;
  IrInst *i = calloc(1, sizeof(*i));
  if (!i)
    return -1;
  *i = (IrInst){is_unsigned ? IR_EXTU : IR_EXT,
                dest,
                a,
                ir_none(),
                NULL,
                NULL,
                0,
                NULL,
                0,
                NULL};
  if (b->last)
    b->last->next = i;
  else
    b->first = i;
  b->last = i;
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_trunc(IrBlock *b, IrValue dest, IrValue a) {
  if (!b || b->term || !dest.temp || !usable(b, dest) || dest.type != IR_W ||
      !usable(b, a) || (a.type != IR_L && a.type != IR_PTR))
    return -1;
  IrInst *i = calloc(1, sizeof(*i));
  if (!i)
    return -1;
  *i = (IrInst){IR_TRUNC, dest, a, ir_none(), NULL, NULL, 0, NULL, 0, NULL};
  if (b->last)
    b->last->next = i;
  else
    b->first = i;
  b->last = i;
  if (b->function)
    b->function->version++;
  return 0;
}

static int append_conv(IrBlock *b, IrOp op, IrValue dest, IrValue a) {
  IrInst *i;
  if (!b || b->term || !dest.temp || !usable(b, dest) || !usable(b, a))
    return -1;
  i = calloc(1, sizeof(*i));
  if (!i)
    return -1;
  *i = (IrInst){op, dest, a, ir_none(), NULL, NULL, 0, NULL, 0, NULL};
  if (b->last)
    b->last->next = i;
  else
    b->first = i;
  b->last = i;
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_fext(IrBlock *b, IrValue dest, IrValue a) {
  if (dest.type != IR_D || a.type != IR_S)
    return -1;
  return append_conv(b, IR_FEXT, dest, a);
}

int ir_ftrunc(IrBlock *b, IrValue dest, IrValue a) {
  if (dest.type != IR_S || a.type != IR_D)
    return -1;
  return append_conv(b, IR_FTRUNC, dest, a);
}

int ir_f2i(IrBlock *b, IrValue dest, IrValue a, int is_unsigned) {
  if ((dest.type != IR_W && dest.type != IR_L) ||
      (a.type != IR_S && a.type != IR_D))
    return -1;
  return append_conv(b, is_unsigned ? IR_F2UI : IR_F2I, dest, a);
}

int ir_i2f(IrBlock *b, IrValue dest, IrValue a, int is_unsigned) {
  if ((dest.type != IR_S && dest.type != IR_D) ||
      (a.type != IR_W && a.type != IR_L))
    return -1;
  return append_conv(b, is_unsigned ? IR_I2FUI : IR_I2F, dest, a);
}

int ir_alloc(IrBlock *b, IrValue dest, int size) {
  if (!b || b->term || !dest.temp || !usable(b, dest) || dest.type != IR_PTR ||
      size <= 0)
    return -1;
  IrInst *i = calloc(1, sizeof(*i));
  if (!i)
    return -1;
  *i = (IrInst){IR_ALLOC, dest, ir_none(), ir_none(), NULL,
                NULL,     0,    NULL,      0,         NULL};
  i->b = ir_imm(IR_W, size);
  if (b->last)
    b->last->next = i;
  else
    b->first = i;
  b->last = i;
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_load_ext(IrBlock *b, IrValue dest, IrValue addr, int width,
                int is_signed) {
  IrInst *i;
  if (!b || b->term || !dest.temp || !usable(b, dest) || !scalar(dest.type) ||
      !usable(b, addr) || (addr.type != IR_PTR && addr.type != IR_L))
    return -1;
  if (width != 1 && width != 2 && width != 4 && width != 8)
    return -1;
  if (width <= 4 && dest.type != IR_W && dest.type != IR_S)
    return -1;
  if (width == 8 && dest.type != IR_L && dest.type != IR_PTR &&
      dest.type != IR_D)
    return -1;
  i = calloc(1, sizeof(*i));
  if (!i)
    return -1;
  *i = (IrInst){IR_LOAD, dest, addr, ir_none(), NULL, NULL, 0, NULL, 0, NULL};
  i->mem_width = width;
  i->mem_signed = is_signed ? 1 : 0;
  if (b->last)
    b->last->next = i;
  else
    b->first = i;
  b->last = i;
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_load(IrBlock *b, IrValue dest, IrValue addr) {
  int width = 4, sgn = 1;
  if (dest.type == IR_L || dest.type == IR_PTR || dest.type == IR_D)
    width = 8;
  else if (dest.type == IR_S)
    width = 4;
  return ir_load_ext(b, dest, addr, width, sgn);
}

int ir_store_width(IrBlock *b, IrValue val, IrValue addr, int width) {
  IrInst *i;
  if (!b || b->term || !usable(b, val) || !usable(b, addr) ||
      !scalar(val.type) || (addr.type != IR_PTR && addr.type != IR_L))
    return -1;
  if (width != 1 && width != 2 && width != 4 && width != 8)
    return -1;
  if (width <= 4 && val.type != IR_W && val.type != IR_S)
    return -1;
  if (width == 8 && val.type != IR_L && val.type != IR_PTR && val.type != IR_D)
    return -1;
  i = calloc(1, sizeof(*i));
  if (!i)
    return -1;
  *i = (IrInst){IR_STORE, ir_none(), val, addr, NULL, NULL, 0, NULL, 0, NULL};
  i->mem_width = width;
  if (b->last)
    b->last->next = i;
  else
    b->first = i;
  b->last = i;
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_store(IrBlock *b, IrValue val, IrValue addr) {
  int width = 4;
  if (val.type == IR_L || val.type == IR_PTR || val.type == IR_D)
    width = 8;
  else if (val.type == IR_S)
    width = 4;
  return ir_store_width(b, val, addr, width);
}

static int call_build(IrBlock *b, IrValue dest, const char *callee,
                      IrValue callee_val, int indirect, int variadic,
                      size_t named, size_t nargs, const IrValue *args) {
  IrValue *copy = NULL;
  IrInst *i;
  if (!b || b->term)
    return -1;
  if (indirect) {
    if (!usable(b, callee_val) ||
        !(callee_val.type == IR_PTR || callee_val.type == IR_L))
      return -1;
  } else {
    if (!callee || !valid_name(callee))
      return -1;
  }
  if (dest.type == IR_VOID) {
    if (dest.temp)
      return -1;
  } else {
    if (!dest.temp || !usable(b, dest) || !scalar(dest.type))
      return -1;
  }
  if (nargs && !args)
    return -1;
  if (named > nargs)
    return -1;
  for (size_t k = 0; k < nargs; k++)
    if (!usable(b, args[k]) || !scalar(args[k].type))
      return -1;
  if (nargs) {
    copy = malloc(nargs * sizeof(*copy));
    if (!copy)
      return -1;
    memcpy(copy, args, nargs * sizeof(*copy));
  }
  i = calloc(1, sizeof(*i));
  if (!i) {
    free(copy);
    return -1;
  }
  i->op = IR_CALL;
  i->dest = dest;
  i->a = ir_none();
  i->b = ir_none();
  i->callee = indirect ? NULL : strdup(callee);
  i->args = copy;
  i->nargs = nargs;
  i->callee_val = indirect ? callee_val : ir_none();
  i->named_nargs = named;
  i->indirect = indirect;
  i->variadic = variadic ? 1 : 0;
  if (!indirect && !i->callee) {
    free(copy);
    free(i);
    return -1;
  }
  if (b->last)
    b->last->next = i;
  else
    b->first = i;
  b->last = i;
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_call(IrBlock *b, IrValue dest, const char *callee, size_t nargs,
            const IrValue *args) {
  return call_build(b, dest, callee, ir_none(), 0, 0, nargs, nargs, args);
}

int ir_call_indirect(IrBlock *b, IrValue dest, IrValue callee, size_t nargs,
                     const IrValue *args) {
  return call_build(b, dest, NULL, callee, 1, 0, nargs, nargs, args);
}

int ir_call_variadic(IrBlock *b, IrValue dest, const char *callee, size_t named,
                     size_t nargs, const IrValue *args) {
  return call_build(b, dest, callee, ir_none(), 0, 1, named, nargs, args);
}

int ir_call_indirect_variadic(IrBlock *b, IrValue dest, IrValue callee,
                              size_t named, size_t nargs, const IrValue *args) {
  return call_build(b, dest, NULL, callee, 1, 1, named, nargs, args);
}

int ir_vastart(IrBlock *b, IrValue addr) {
  IrInst *i;
  if (!b || b->term || !usable(b, addr) ||
      !(addr.type == IR_PTR || addr.type == IR_L))
    return -1;
  i = calloc(1, sizeof(*i));
  if (!i)
    return -1;
  *i = (IrInst){IR_VASTART, ir_none(), addr, ir_none(), NULL,
                NULL,       0,         NULL, 0,         NULL};
  if (b->last)
    b->last->next = i;
  else
    b->first = i;
  b->last = i;
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_vaend(IrBlock *b, IrValue addr) {
  IrInst *i;
  if (!b || b->term || !usable(b, addr) ||
      !(addr.type == IR_PTR || addr.type == IR_L))
    return -1;
  i = calloc(1, sizeof(*i));
  if (!i)
    return -1;
  *i = (IrInst){IR_VAEND, ir_none(), addr, ir_none(), NULL,
                NULL,     0,         NULL, 0,         NULL};
  if (b->last)
    b->last->next = i;
  else
    b->first = i;
  b->last = i;
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_vaarg(IrBlock *b, IrValue dest, IrValue addr) {
  IrInst *i;
  if (!b || b->term || !dest.temp || !usable(b, dest) || !scalar(dest.type) ||
      !usable(b, addr) || !(addr.type == IR_PTR || addr.type == IR_L))
    return -1;
  i = calloc(1, sizeof(*i));
  if (!i)
    return -1;
  *i = (IrInst){IR_VAARG, dest, addr, ir_none(), NULL, NULL, 0, NULL, 0, NULL};
  if (b->last)
    b->last->next = i;
  else
    b->first = i;
  b->last = i;
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_phi(IrBlock *b, IrValue dest, size_t nargs, const IrPhiArg *args) {
  IrPhiArg *copy = NULL;
  IrInst *i;
  if (!b || b->term || !dest.temp || !usable(b, dest) || !scalar(dest.type))
    return -1;
  if (nargs && !args)
    return -1;
  if (nargs) {
    copy = malloc(nargs * sizeof(*copy));
    if (!copy)
      return -1;
    memcpy(copy, args, nargs * sizeof(*copy));
  }
  i = calloc(1, sizeof(*i));
  if (!i) {
    free(copy);
    return -1;
  }
  i->op = IR_PHI;
  i->dest = dest;
  i->a = ir_none();
  i->b = ir_none();
  i->phi = copy;
  i->nphi = nargs;
  if (b->last)
    b->last->next = i;
  else
    b->first = i;
  b->last = i;
  if (b->function)
    b->function->version++;
  return 0;
}

static void free_inst(IrInst *i) {
  if (!i)
    return;
  free(i->callee);
  free(i->args);
  free(i->phi);
  free(i);
}

IrInst *ir_phi_front(IrBlock *b, IrValue dest, size_t nargs,
                     const IrPhiArg *args) {
  IrPhiArg *copy = NULL;
  IrInst *i;
  if (!b || !dest.temp || !usable(b, dest) || !scalar(dest.type))
    return NULL;
  if (nargs && !args)
    return NULL;
  for (size_t k = 0; k < nargs; k++)
    if (!args[k].block || args[k].block->function != b->function ||
        !usable(b, args[k].value) || args[k].value.type != dest.type)
      return NULL;
  if (nargs) {
    copy = malloc(nargs * sizeof(*copy));
    if (!copy)
      return NULL;
    memcpy(copy, args, nargs * sizeof(*copy));
  }
  i = calloc(1, sizeof(*i));
  if (!i) {
    free(copy);
    return NULL;
  }
  i->op = IR_PHI;
  i->dest = dest;
  i->a = ir_none();
  i->b = ir_none();
  i->phi = copy;
  i->nphi = nargs;
  i->next = b->first;
  b->first = i;
  if (!b->last)
    b->last = i;
  if (b->function)
    b->function->version++;
  return i;
}

int ir_phi_add_arg(IrBlock *b, IrInst *phi, IrBlock *pred, IrValue value) {
  IrPhiArg *grown;
  if (!b || !phi || phi->op != IR_PHI || !pred ||
      pred->function != b->function || !usable(b, value) ||
      value.type != phi->dest.type)
    return -1;
  for (size_t k = 0; k < phi->nphi; k++)
    if (phi->phi[k].block == pred)
      return -1;
  grown = realloc(phi->phi, (phi->nphi + 1) * sizeof(*grown));
  if (!grown)
    return -1;
  phi->phi = grown;
  phi->phi[phi->nphi].block = pred;
  phi->phi[phi->nphi].value = value;
  phi->nphi++;
  return 0;
}

int ir_phi_remove_arg(IrBlock *b, IrInst *phi, IrBlock *pred) {
  if (!b || !phi || phi->op != IR_PHI || !pred)
    return -1;
  for (size_t k = 0; k < phi->nphi; k++) {
    if (phi->phi[k].block == pred) {
      if (k + 1 < phi->nphi)
        memmove(&phi->phi[k], &phi->phi[k + 1],
                (phi->nphi - k - 1) * sizeof(*phi->phi));
      phi->nphi--;
      return 0;
    }
  }
  return -1;
}

int ir_erase_inst(IrBlock *b, IrInst *i) {
  IrInst *cur, *prev = NULL;
  if (!b || !i)
    return -1;
  for (cur = b->first; cur; prev = cur, cur = cur->next)
    if (cur == i)
      break;
  if (!cur)
    return -1;
  if (prev)
    prev->next = i->next;
  else
    b->first = i->next;
  if (b->last == i)
    b->last = prev;
  free_inst(i);
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_block_remove(IrFunction *f, IrBlock *b) {
  IrBlock *cur, *prev = NULL;
  if (!f || !b || b->function != f)
    return -1;
  for (cur = f->first; cur; prev = cur, cur = cur->next)
    if (cur == b)
      break;
  if (!cur)
    return -1;
  if (prev)
    prev->next = b->next;
  else
    f->first = b->next;
  if (f->last == b)
    f->last = prev;
  while (b->first) {
    IrInst *i = b->first;
    b->first = i->next;
    free_inst(i);
  }
  free(b->name);
  free(b);
  f->version++;
  return 0;
}

static int block_name_exists(const IrFunction *f, const char *name) {
  for (const IrBlock *b = f ? f->first : NULL; b; b = b->next)
    if (!strcmp(b->name, name))
      return 1;
  return 0;
}

static IrBlock *fresh_block_after(IrFunction *f, IrBlock *after,
                                  const char *base, const char *tag) {
  size_t cap = strlen(base) + strlen(tag) + 32;
  char *name = malloc(cap);
  IrBlock *b;
  if (!name)
    return NULL;
  for (unsigned n = 0;; n++) {
    snprintf(name, cap, "%s.%s%u", base, tag, n);
    if (!block_name_exists(f, name))
      break;
  }
  b = block_after(f, after, name);
  free(name);
  return b;
}

static void retag_phi_pred(IrBlock *succ, IrBlock *oldpred, IrBlock *newpred) {
  IrInst *i;
  if (!succ)
    return;
  for (i = succ->first; i && i->op == IR_PHI; i = i->next) {
    for (size_t k = 0; k < i->nphi; k++) {
      if (i->phi[k].block == oldpred)
        i->phi[k].block = newpred;
    }
  }
}
static void drop_phi_pred(IrBlock *succ, IrBlock *pred) {
  if (!succ)
    return;
  for (IrInst *i = succ->first; i && i->op == IR_PHI; i = i->next) {
    for (size_t k = 0; k < i->nphi;) {
      if (i->phi[k].block == pred)
        (void)ir_phi_remove_arg(succ, i, pred);
      else
        k++;
    }
  }
}

int ir_split_block(IrBlock *b, IrInst *at, IrBlock **out) {
  IrBlock *nb;
  IrInst *cur, *before = NULL;
  IrTerm term;
  IrValue term_value;
  IrBlock *target, *otherwise;
  if (!b || !b->function || b->term == IR_OPEN)
    return -1;
  if (at) {
    for (cur = b->first; cur && cur != at; cur = cur->next)
      before = cur;
    if (!cur)
      return -1;
    for (cur = at; cur; cur = cur->next)
      if (cur->op == IR_PHI)
        return -1;
  }
  nb = fresh_block_after(b->function, b, b->name, "split");
  if (!nb)
    return -1;
  term = b->term;
  term_value = b->value;
  target = b->target;
  otherwise = b->otherwise;
  if (at) {
    nb->first = at;
    nb->last = b->last;
    if (before)
      before->next = NULL;
    else
      b->first = NULL;
    b->last = before;
  }
  b->term = IR_OPEN;
  b->value = ir_none();
  b->target = b->otherwise = NULL;
  nb->term = term;
  nb->value = term_value;
  nb->target = target;
  nb->otherwise = otherwise;
  if (term == IR_JMP) {
    retag_phi_pred(target, b, nb);
  } else if (term == IR_JNZ) {
    retag_phi_pred(target, b, nb);
    if (otherwise != target)
      retag_phi_pred(otherwise, b, nb);
  }
  b->term = IR_JMP;
  b->target = nb;
  if (out)
    *out = nb;
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_split_edge(IrBlock *from, IrBlock *to, IrBlock **out) {
  IrBlock *nb;
  int target_hit, other_hit;
  if (!from || !to || !from->function || from->function != to->function)
    return -1;
  target_hit = from->target == to;
  other_hit = from->otherwise == to;
  if (from->term == IR_JMP) {
    if (!target_hit)
      return -1;
  } else if (from->term == IR_JNZ) {
    if ((target_hit && other_hit) || (!target_hit && !other_hit))
      return -1;
  } else {
    return -1;
  }
  nb = fresh_block_after(from->function, from, from->name, "edge");
  if (!nb)
    return -1;
  if (ir_jmp(nb, to) != 0) {
    ir_block_remove(from->function, nb);
    return -1;
  }
  if (from->term == IR_JMP)
    from->target = nb;
  else if (target_hit)
    from->target = nb;
  else
    from->otherwise = nb;
  retag_phi_pred(to, from, nb);
  if (out)
    *out = nb;
  if (from->function)
    from->function->version++;
  return 0;
}

int ir_merge_blocks(IrBlock *first, IrBlock *second) {
  IrFunction *f;
  IrBlock *cur, *prev = NULL;
  size_t preds = 0;
  IrTerm term;
  IrValue term_value;
  IrBlock *target, *otherwise;
  if (!first || !second || !first->function ||
      first->function != second->function || first == second)
    return -1;
  f = first->function;
  if (second == f->first || first->term != IR_JMP || first->target != second ||
      second->term == IR_OPEN)
    return -1;
  if (second->first && second->first->op == IR_PHI)
    return -1;
  if (second->target == second || second->otherwise == second)
    return -1;
  for (cur = f->first; cur; cur = cur->next) {
    if (cur->term == IR_JMP && cur->target == second)
      preds++;
    else if (cur->term == IR_JNZ) {
      if (cur->target == second)
        preds++;
      if (cur->otherwise == second)
        preds++;
    }
  }
  if (preds != 1)
    return -1;
  term = second->term;
  term_value = second->value;
  target = second->target;
  otherwise = second->otherwise;
  first->term = IR_OPEN;
  first->value = ir_none();
  first->target = first->otherwise = NULL;
  if (second->first) {
    if (first->last)
      first->last->next = second->first;
    else
      first->first = second->first;
    first->last = second->last;
    second->first = second->last = NULL;
  }
  first->term = term;
  first->value = term_value;
  first->target = target;
  first->otherwise = otherwise;
  if (term == IR_JMP) {
    retag_phi_pred(target, second, first);
  } else if (term == IR_JNZ) {
    retag_phi_pred(target, second, first);
    if (otherwise != target)
      retag_phi_pred(otherwise, second, first);
  }
  for (cur = f->first; cur; prev = cur, cur = cur->next)
    if (cur == second)
      break;
  if (!cur)
    return -1;
  if (prev)
    prev->next = second->next;
  else
    f->first = second->next;
  if (f->last == second)
    f->last = prev;
  free(second->name);
  free(second);
  f->version++;
  return 0;
}

int ir_replace_uses(IrFunction *f, const IrTemp *from, IrValue with) {
  if (!f || !from || ir_temp_owner(from) != f)
    return -1;
  if (with.temp == from)
    return 0;
  if (with.temp) {
    if (ir_temp_owner(with.temp) != f || with.type != with.temp->type)
      return -1;
  } else if (with.global) {
    if (with.type != IR_PTR && with.type != IR_L)
      return -1;
  } else if (with.type != IR_W && with.type != IR_L && with.type != IR_PTR) {
    return -1;
  }
  IrType ftype = IR_INVALID;
  for (IrTemp *t = f->temps; t; t = t->next)
    if (t == from) {
      ftype = t->type;
      break;
    }
  if (ftype == IR_INVALID)
    return -1;
  IrType wtype = with.type;
  if (wtype != ftype)
    return -1;
  for (IrBlock *b = f->first; b; b = b->next) {
    for (IrInst *i = b->first; i; i = i->next) {
      if (i->op == IR_PHI) {
        for (size_t k = 0; k < i->nphi; k++)
          if (i->phi[k].value.temp == from)
            i->phi[k].value = with;
        continue;
      }
      if (i->op == IR_CALL) {
        for (size_t k = 0; k < i->nargs; k++)
          if (i->args[k].temp == from)
            i->args[k] = with;
        if (i->indirect && i->callee_val.temp == from)
          i->callee_val = with;
        continue;
      }
      if (i->a.temp == from)
        i->a = with;
      if (i->b.temp == from)
        i->b = with;
    }
    if ((b->term == IR_RET || b->term == IR_JNZ) && b->value.temp == from)
      b->value = with;
  }
  f->version++;
  return 0;
}

int ir_replace_inst(IrBlock *b, IrInst *i, IrValue value) {
  if (!b || !i || !i->dest.temp || value.type != i->dest.type)
    return -1;
  if (value.temp == i->dest.temp)
    return -1;
  if (ir_replace_uses(b->function, i->dest.temp, value) != 0)
    return -1;
  return ir_erase_inst(b, i);
}

int ir_fold_jnz(IrBlock *b, int condition) {
  IrBlock *target;
  IrBlock *otherwise;
  IrBlock *chosen;
  if (!b || b->term != IR_JNZ)
    return -1;
  target = b->target;
  otherwise = b->otherwise;
  chosen = condition ? target : otherwise;
  b->term = IR_JMP;
  b->target = chosen;
  b->otherwise = NULL;
  b->value = ir_none();
  if (target != otherwise)
    drop_phi_pred(chosen == target ? otherwise : target, b);
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_ret(IrBlock *b, IrValue v) {
  if (!b || b->term || v.type != b->function->result ||
      (v.type == IR_VOID ? v.temp != NULL : !usable(b, v)))
    return -1;
  b->term = IR_RET;
  b->value = v;
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_jmp(IrBlock *b, IrBlock *target) {
  if (!b || b->term || !target || target->function != b->function)
    return -1;
  b->term = IR_JMP;
  b->target = target;
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_jnz(IrBlock *b, IrValue condition, IrBlock *yes, IrBlock *no) {
  if (!b || b->term || !yes || !no || yes->function != b->function ||
      no->function != b->function || !usable(b, condition) ||
      (condition.type != IR_W && condition.type != IR_L))
    return -1;
  b->term = IR_JNZ;
  b->value = condition;
  b->target = yes;
  b->otherwise = no;
  if (b->function)
    b->function->version++;
  return 0;
}

int ir_materialize_phi_globals(IrModule *m) {
  if (!m)
    return -1;
  for (IrFunction *f = m->first; f; f = f->next) {
    for (IrBlock *b = f->first; b; b = b->next) {
      for (IrInst *in = b->first; in; in = in->next) {
        if (in->op != IR_PHI)
          continue;
        for (size_t k = 0; k < in->nphi; k++) {
          IrValue v = in->phi[k].value;
          IrBlock *pred = in->phi[k].block;
          IrValue temp;
          IrInst *copy;
          if (!v.global)
            continue;
          if (!pred || pred->function != f)
            return -1;
          temp = ir_temp(f, v.type);
          if (temp.type == IR_INVALID)
            return -1;
          copy = calloc(1, sizeof(*copy));
          if (!copy)
            return -1;
          *copy = (IrInst){IR_COPY, temp, v,    ir_none(), NULL,
                           NULL,    0,    NULL, 0,         NULL};
          if (pred->last)
            pred->last->next = copy;
          else
            pred->first = copy;
          pred->last = copy;
          in->phi[k].value = temp;
        }
      }
    }
    f->version++;
  }
  return 0;
}

static void print_value(FILE *out, IrValue v) {
  if (v.temp)
    fprintf(out, "%%t%zu", v.temp->id);
  else if (v.global)
    fprintf(out, "%s$%s", v.tls ? "thread " : "", v.global);
  else
    fprintf(out, "%" PRId64, v.imm);
}

static void print_block(FILE *out, const IrBlock *b) {
  static const char *const ops[] = {
      "copy", "add",    "sub",  "mul",  "div",     "rem",   "udiv",
      "urem", "and",    "or",   "xor",  "shl",     "shr",   "sar",
      "neg",  "eq",     "ne",   "lt",   "le",      "gt",    "ge",
      "ult",  "ule",    "ugt",  "uge",  "ext",     "extu",  "trunc",
      "fext", "ftrunc", "f2i",  "f2ui", "i2f",     "i2fui", "alloc",
      "load", "store",  "call", "phi",  "vastart", "vaend", "vaarg"};
  fprintf(out, "@%s\n", b->name);
  for (const IrInst *i = b->first; i; i = i->next) {
    fputc('\t', out);
    if (i->dest.temp) {
      print_value(out, i->dest);
      fprintf(out, " =%c %s ", " wllsd"[i->dest.type], ops[i->op]);
    } else {
      fprintf(out, "%s ", ops[i->op]);
    }
    if (i->op == IR_EXT || i->op == IR_EXTU) {
      print_value(out, i->a);
    } else if (i->op == IR_TRUNC || i->op == IR_FEXT || i->op == IR_FTRUNC ||
               i->op == IR_F2I || i->op == IR_F2UI || i->op == IR_I2F ||
               i->op == IR_I2FUI) {
      print_value(out, i->a);
    } else if (i->op == IR_ALLOC) {
      print_value(out, i->b);
    } else if (i->op == IR_LOAD) {
      print_value(out, i->a);
    } else if (i->op == IR_STORE) {
      print_value(out, i->a);
      fputs(", ", out);
      print_value(out, i->b);
    } else if (i->op == IR_CALL) {
      if (i->indirect)
        print_value(out, i->callee_val);
      else
        fprintf(out, "$%s", i->callee);
      fputc('(', out);
      {
        int first = 1;
        for (size_t k = 0; k < i->nargs; k++) {
          if (i->variadic && k == i->named_nargs) {
            if (!first)
              fputs(", ", out);
            fputs("...", out);
            first = 0;
          }
          if (!first)
            fputs(", ", out);
          print_value(out, i->args[k]);
          first = 0;
        }
        if (i->variadic && i->named_nargs == i->nargs) {
          if (!first)
            fputs(", ", out);
          fputs("...", out);
        }
      }
      fputc(')', out);
    } else if (i->op == IR_VASTART || i->op == IR_VAEND) {
      print_value(out, i->a);
    } else if (i->op == IR_VAARG) {
      print_value(out, i->a);
    } else if (i->op == IR_PHI) {
      for (size_t k = 0; k < i->nphi; k++) {
        if (k)
          fputs(", ", out);
        fprintf(out, "@%s:", i->phi[k].block->name);
        print_value(out, i->phi[k].value);
      }
    } else {
      print_value(out, i->a);
      if (is_binary_arith(i->op) || is_compare(i->op)) {
        fputs(", ", out);
        print_value(out, i->b);
      }
    }
    fputc('\n', out);
  }
  if (b->term == IR_RET) {
    fputs("\tret", out);
    if (b->value.type != IR_VOID) {
      fputc(' ', out);
      print_value(out, b->value);
    }
  } else if (b->term == IR_JMP)
    fprintf(out, "\tjmp @%s", b->target->name);
  else {
    fputs("\tjnz ", out);
    print_value(out, b->value);
    fprintf(out, ", @%s, @%s", b->target->name, b->otherwise->name);
  }
  fputc('\n', out);
}

int ir_dump(const IrModule *m, FILE *out) {
  if (!m || !out)
    return -1;
  for (const IrFunction *f = m->first; f; f = f->next) {
    if (!f->first)
      return -1;
    for (const IrBlock *b = f->first; b; b = b->next)
      if (!b->term)
        return -1;
  }
  for (const IrFunction *f = m->first; f; f = f->next) {
    fputs("function ", out);
    if (f->result != IR_VOID)
      fprintf(out, "%c ", " wllsd"[f->result]);
    fprintf(out, "$%s(", f->name);
    for (const IrParam *p = f->params; p; p = p->next)
      fprintf(out, "%s%c %s", p == f->params ? "" : ", ", " wllsd"[p->type],
              p->name);
    if (f->variadic)
      fprintf(out, "%s...", f->params ? ", " : "");
    fputs(") {\n", out);
    for (const IrBlock *b = f->first; b; b = b->next)
      print_block(out, b);
    fputs("}\n", out);
  }
  return ferror(out) ? -1 : 0;
}

void ir_module_prune(IrModule *m, const unsigned char *keep) {
  if (!m)
    return;
  IrFunction **fn = &m->first;
  m->last = NULL;
  while (*fn) {
    IrFunction *f = *fn;
    if (keep && *keep++) {
      m->last = f;
      fn = &f->next;
      continue;
    }
    *fn = f->next;
    while (f->first) {
      IrBlock *b = f->first;
      f->first = b->next;
      while (b->first) {
        IrInst *i = b->first;
        b->first = i->next;
        free_inst(i);
      }
      free(b->name);
      free(b);
    }
    while (f->params) {
      IrParam *p = f->params;
      f->params = p->next;
      free(p->name);
      free(p);
    }
    while (f->temps) {
      IrTemp *t = f->temps;
      f->temps = t->next;
      free(t);
    }
    free(f->name);
    free(f);
  }
  IrData **data = &m->data_first;
  m->data_last = NULL;
  m->data_count = 0;
  while (*data) {
    IrData *d = *data;
    if (keep && *keep++) {
      m->data_last = d;
      m->data_count++;
      data = &d->next;
      continue;
    }
    *data = d->next;
    IrDataPatch *p = d->patches;
    while (p) {
      IrDataPatch *next = p->next;
      free(p->symbol);
      free(p);
      p = next;
    }
    free(d->name);
    free(d->bytes);
    free(d);
  }
  m->version++;
}

int ir_add_asm_helper(IrModule *m, const char *name, const char *body) {
  IrAsmHelper *h;
  if (!m || !name || !*name || !body)
    return -1;
  h = calloc(1, sizeof *h);
  if (!h)
    return -1;
  h->name = strdup(name);
  h->body = strdup(body);
  if (!h->name || !h->body) {
    free(h->name);
    free(h->body);
    free(h);
    return -1;
  }
  if (m->asm_last)
    m->asm_last->next = h;
  else
    m->asm_first = h;
  m->asm_last = h;
  m->version++;
  return 0;
}

static int value_temp_ok(IrValue v, IrFunction *f) {
  if (!v.temp)
    return 1;
  return ir_temp_owner(v.temp) == f;
}

int ir_verify_function(IrFunction *f) {
  if (!f)
    return -1;
  for (IrBlock *b = f->first; b; b = b->next) {
    if (b->function != f)
      return -1;
    if (!b->first) {
      if (b->term != IR_OPEN)
        return -1;
    } else {
      if (b->term == IR_OPEN)
        return -1;
    }
    if (b->term == IR_JMP || b->term == IR_JNZ) {
      if (!b->target || b->target->function != f)
        return -1;
      if (b->term == IR_JNZ) {
        if (!b->otherwise || b->otherwise->function != f)
          return -1;
      }
    }
    /* temp ownership and phi block validity */
    for (IrInst *i = b->first; i; i = i->next) {
      if (!value_temp_ok(i->dest, f) || !value_temp_ok(i->a, f) ||
          !value_temp_ok(i->b, f))
        return -1;
      if (i->op == IR_PHI) {
        for (size_t k = 0; k < i->nphi; k++) {
          if (!i->phi[k].block || i->phi[k].block->function != f)
            return -1;
          if (!value_temp_ok(i->phi[k].value, f))
            return -1;
        }
      } else if (i->op == IR_CALL) {
        if (i->indirect) {
          if (!value_temp_ok(i->callee_val, f))
            return -1;
        }
        for (size_t k = 0; k < i->nargs; k++)
          if (!value_temp_ok(i->args[k], f))
            return -1;
      }
    }
    if (b->term == IR_RET && !value_temp_ok(b->value, f))
      return -1;
    if (b->term == IR_JNZ && !value_temp_ok(b->value, f))
      return -1;
  }
  return 0;
}

int ir_rewrite_insts(IrBlock *b, ir_inst_match_fn match, ir_inst_apply_fn apply,
                     void *data) {
  int changed = 0;
  if (!b || !match || !apply)
    return -1;
  IrInst *i = b->first;
  while (i) {
    IrInst *nxt = i->next;
    if (match(i, data)) {
      if (apply(b, i, data) == 0)
        changed++;
      else
        return -1;
    }
    i = nxt;
  }
  if (changed && b->function)
    b->function->version++;
  return changed;
}

void ir_module_destroy(IrModule *m) {
  if (!m)
    return;
  ir_module_prune(m, NULL);
  while (m->asm_first) {
    IrAsmHelper *h = m->asm_first;
    m->asm_first = h->next;
    free(h->name);
    free(h->body);
    free(h);
  }
  free(m);
}
