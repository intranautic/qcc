#include "qcc/llir.h"
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

struct IrTemp {
  IrTemp *next;
  IrFunction *owner;
  IrType type;
  size_t id;
};

static int scalar(IrType t) { return t >= IR_W && t <= IR_D; }
static int integer_type(IrType t) { return t == IR_W || t == IR_L || t == IR_PTR; }

static int valid_name(const char *s) {
  const char *letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ._";
  if (!s || !*s || !strchr(letters, *s++)) return 0;
  for (; *s; ++s)
    if (!strchr(letters, *s) && (*s < '0' || *s > '9')) return 0;
  return 1;
}

IrModule *ir_module_new(void) { return calloc(1, sizeof(IrModule)); }

IrFunction *ir_function(IrModule *m, const char *name, IrType result) {
  IrFunction *f;
  if (!m || !valid_name(name) || (result != IR_VOID && !scalar(result))) return NULL;
  for (f = m->first; f; f = f->next)
    if (!strcmp(name, f->name)) return NULL;
  f = calloc(1, sizeof(*f));
  if (!f) return NULL;
  if (!(f->name = strdup(name))) { free(f); return NULL; }
  f->result = result;
  if (m->last) m->last->next = f;
  else m->first = f;
  return m->last = f;
}

IrBlock *ir_block(IrFunction *f, const char *name) {
  IrBlock *b;
  if (!f || !valid_name(name)) return NULL;
  for (b = f->first; b; b = b->next)
    if (!strcmp(b->name, name)) return NULL;
  b = calloc(1, sizeof(*b));
  if (!b) return NULL;
  if (!(b->name = strdup(name))) { free(b); return NULL; }
  b->function = f;
  if (f->last) f->last->next = b;
  else f->first = b;
  return f->last = b;
}

IrValue ir_none(void) { return (IrValue){IR_VOID, NULL, 0, NULL}; }
static IrValue invalid_value(void) { return (IrValue){IR_INVALID, NULL, 0, NULL}; }

IrValue ir_imm(IrType type, int64_t imm) {
  if (type != IR_W && type != IR_L && type != IR_PTR) return invalid_value();
  return (IrValue){type, NULL, imm, NULL};
}

IrValue ir_global(const char *name, IrType type) {
  if (!name || !*name || (type != IR_PTR && type != IR_L)) return invalid_value();
  return (IrValue){type, NULL, 0, name};
}

IrValue ir_temp(IrFunction *f, IrType type) {
  if (!f || !scalar(type)) return invalid_value();
  IrTemp *t = malloc(sizeof(*t));
  if (!t) return invalid_value();
  *t = (IrTemp){f->temps, f, type, f->temps ? f->temps->id + 1 : 0};
  f->temps = t;
  return (IrValue){type, t, 0, NULL};
}

size_t ir_temp_id(const IrTemp *t) { return t ? t->id : 0; }
IrFunction *ir_temp_owner(const IrTemp *t) { return t ? t->owner : NULL; }
size_t ir_temp_count(const IrFunction *f) {
  size_t n = 0;
  for (const IrTemp *t = f ? f->temps : NULL; t; t = t->next) n++;
  return n;
}

const char *ir_data_lookup(IrModule *m, const char *name) {
  if (!m || !name) return NULL;
  for (IrData *d = m->data_first; d; d = d->next)
    if (!strcmp(d->name, name)) return d->name;
  return NULL;
}

int ir_data_scalar(IrModule *m, const char *name, int width, int64_t init) {
  IrData *d;
  if (!m || !valid_name(name) || (width != 4 && width != 8)) return -1;
  for (d = m->data_first; d; d = d->next)
    if (!strcmp(d->name, name)) return -1;
  d = calloc(1, sizeof(*d));
  if (!d) return -1;
  d->name = strdup(name);
  if (!d->name) { free(d); return -1; }
  d->scalar = 1;
  d->width = width;
  d->init = init;
  if (m->data_last) m->data_last->next = d;
  else m->data_first = d;
  m->data_last = d;
  m->data_count++;
  return 0;
}

const char *ir_data_string(IrModule *m, const char *bytes, size_t length) {
  IrData *d;
  char name[32];
  if (!m || !bytes) return NULL;
  d = calloc(1, sizeof(*d));
  if (!d) return NULL;
  snprintf(name, sizeof name, ".str%zu", m->data_count);
  d->name = strdup(name);
  d->bytes = malloc(length ? length : 1);
  if (!d->name || !d->bytes) {
    free(d->name); free(d->bytes); free(d);
    return NULL;
  }
  if (length) memcpy(d->bytes, bytes, length);
  d->length = length;
  if (m->data_last) m->data_last->next = d;
  else m->data_first = d;
  m->data_last = d;
  m->data_count++;
  return d->name;
}

int ir_param(IrFunction *f, const char *name, IrType type, IrValue *out) {
  IrParam *p;
  IrValue v;
  if (!f || !valid_name(name) || !scalar(type) || !out) return -1;
  for (p = f->params; p; p = p->next)
    if (!strcmp(p->name, name)) return -1;
  p = calloc(1, sizeof(*p));
  if (!p) return -1;
  if (!(p->name = strdup(name)) || (v = ir_temp(f, type)).type == IR_INVALID) {
    free(p->name);
    free(p);
    return -1;
  }
  p->type = type;
  p->value = v;
  if (f->last_param) f->last_param->next = p;
  else f->params = p;
  f->last_param = p;
  *out = v;
  return 0;
}

static int usable(IrBlock *b, IrValue v) {
  if (v.temp) return v.temp->owner == b->function && v.type == v.temp->type;
  if (v.global) return v.type == IR_PTR || v.type == IR_L;
  return v.type == IR_W || v.type == IR_L || v.type == IR_PTR;
}

static int is_binary_arith(IrOp op) {
  return op >= IR_ADD && op <= IR_SAR;
}

static int is_compare(IrOp op) { return op >= IR_EQ && op <= IR_UGE; }

int ir_append(IrBlock *b, IrOp op, IrValue dest, IrValue a, IrValue rhs) {
  if (!b || b->term || !dest.temp || !usable(b, dest) || !usable(b, a) ||
      op < IR_COPY || op > IR_UGE) return -1;
  if (op == IR_COPY) {
    int same = a.type == dest.type ||
      ((a.type == IR_L || a.type == IR_PTR) &&
       (dest.type == IR_L || dest.type == IR_PTR));
    if (!same || rhs.type != IR_VOID || rhs.temp || rhs.global) return -1;
  } else if (is_binary_arith(op)) {
    if (a.type != dest.type || !integer_type(a.type) || rhs.type != a.type ||
        !usable(b, rhs)) return -1;
  } else if (op == IR_NEG) {
    if (a.type != dest.type || !integer_type(a.type)) return -1;
  } else if (is_compare(op)) {
    if (dest.type != IR_W || !integer_type(a.type) || rhs.type != a.type ||
        !usable(b, rhs)) return -1;
  } else {
    return -1;
  }
  IrInst *i = calloc(1, sizeof(*i));
  if (!i) return -1;
  *i = (IrInst){op, dest, a, rhs, NULL, NULL, 0, NULL, 0, NULL};
  if (b->last) b->last->next = i;
  else b->first = i;
  b->last = i;
  return 0;
}

int ir_neg(IrBlock *b, IrValue dest, IrValue a) {
  if (!b || b->term || !dest.temp || !usable(b, dest) || !usable(b, a) ||
      a.type != dest.type || !integer_type(a.type)) return -1;
  IrInst *i = calloc(1, sizeof(*i));
  if (!i) return -1;
  *i = (IrInst){IR_NEG, dest, a, ir_none(), NULL, NULL, 0, NULL, 0, NULL};
  if (b->last) b->last->next = i;
  else b->first = i;
  b->last = i;
  return 0;
}

int ir_ext(IrBlock *b, IrValue dest, IrValue a, int is_unsigned) {
  if (!b || b->term || !dest.temp || !usable(b, dest) ||
      (dest.type != IR_L && dest.type != IR_PTR) || !usable(b, a) ||
      a.type != IR_W) return -1;
  IrInst *i = calloc(1, sizeof(*i));
  if (!i) return -1;
  *i = (IrInst){is_unsigned ? IR_EXTU : IR_EXT, dest, a, ir_none(),
    NULL, NULL, 0, NULL, 0, NULL};
  if (b->last) b->last->next = i;
  else b->first = i;
  b->last = i;
  return 0;
}

int ir_trunc(IrBlock *b, IrValue dest, IrValue a) {
  if (!b || b->term || !dest.temp || !usable(b, dest) ||
      dest.type != IR_W || !usable(b, a) ||
      (a.type != IR_L && a.type != IR_PTR)) return -1;
  IrInst *i = calloc(1, sizeof(*i));
  if (!i) return -1;
  *i = (IrInst){IR_TRUNC, dest, a, ir_none(), NULL, NULL, 0, NULL, 0, NULL};
  if (b->last) b->last->next = i;
  else b->first = i;
  b->last = i;
  return 0;
}

int ir_alloc(IrBlock *b, IrValue dest, int size) {
  if (!b || b->term || !dest.temp || !usable(b, dest) || dest.type != IR_PTR ||
      size <= 0) return -1;
  IrInst *i = calloc(1, sizeof(*i));
  if (!i) return -1;
  *i = (IrInst){IR_ALLOC, dest, ir_none(), ir_none(), NULL, NULL, 0, NULL, 0, NULL};
  i->b = ir_imm(IR_W, size);
  if (b->last) b->last->next = i;
  else b->first = i;
  b->last = i;
  return 0;
}

int ir_load(IrBlock *b, IrValue dest, IrValue addr) {
  if (!b || b->term || !dest.temp || !usable(b, dest) ||
      !integer_type(dest.type) || !usable(b, addr) ||
      (addr.type != IR_PTR && addr.type != IR_L)) return -1;
  IrInst *i = calloc(1, sizeof(*i));
  if (!i) return -1;
  *i = (IrInst){IR_LOAD, dest, addr, ir_none(), NULL, NULL, 0, NULL, 0, NULL};
  if (b->last) b->last->next = i;
  else b->first = i;
  b->last = i;
  return 0;
}

int ir_store(IrBlock *b, IrValue val, IrValue addr) {
  if (!b || b->term || !usable(b, val) || !usable(b, addr) ||
      !integer_type(val.type) ||
      (addr.type != IR_PTR && addr.type != IR_L)) return -1;
  IrInst *i = calloc(1, sizeof(*i));
  if (!i) return -1;
  *i = (IrInst){IR_STORE, ir_none(), val, addr, NULL, NULL, 0, NULL, 0, NULL};
  if (b->last) b->last->next = i;
  else b->first = i;
  b->last = i;
  return 0;
}

int ir_call(IrBlock *b, IrValue dest, const char *callee,
            size_t nargs, const IrValue *args) {
  IrValue *copy = NULL;
  IrInst *i;
  if (!b || b->term || !callee || !valid_name(callee)) return -1;
  if (dest.type != IR_VOID) {
    if (!dest.temp || !usable(b, dest) || !scalar(dest.type)) return -1;
  } else if (dest.temp) return -1;
  if (nargs && !args) return -1;
  for (size_t k = 0; k < nargs; k++)
    if (!usable(b, args[k]) || !integer_type(args[k].type)) return -1;
  if (nargs) {
    copy = malloc(nargs * sizeof(*copy));
    if (!copy) return -1;
    memcpy(copy, args, nargs * sizeof(*copy));
  }
  i = calloc(1, sizeof(*i));
  if (!i) { free(copy); return -1; }
  i->op = IR_CALL;
  i->dest = dest;
  i->a = ir_none();
  i->b = ir_none();
  i->callee = strdup(callee);
  i->args = copy;
  i->nargs = nargs;
  if (!i->callee) { free(copy); free(i); return -1; }
  if (b->last) b->last->next = i;
  else b->first = i;
  b->last = i;
  return 0;
}

int ir_phi(IrBlock *b, IrValue dest, size_t nargs, const IrPhiArg *args) {
  IrPhiArg *copy = NULL;
  IrInst *i;
  if (!b || b->term || !dest.temp || !usable(b, dest) || !scalar(dest.type))
    return -1;
  if (nargs && !args) return -1;
  if (nargs) {
    copy = malloc(nargs * sizeof(*copy));
    if (!copy) return -1;
    memcpy(copy, args, nargs * sizeof(*copy));
  }
  i = calloc(1, sizeof(*i));
  if (!i) { free(copy); return -1; }
  i->op = IR_PHI;
  i->dest = dest;
  i->a = ir_none();
  i->b = ir_none();
  i->phi = copy;
  i->nphi = nargs;
  if (b->last) b->last->next = i;
  else b->first = i;
  b->last = i;
  return 0;
}

int ir_ret(IrBlock *b, IrValue v) {
  if (!b || b->term || v.type != b->function->result ||
      (v.type == IR_VOID ? v.temp != NULL : !usable(b, v))) return -1;
  b->term = IR_RET;
  b->value = v;
  return 0;
}

int ir_jmp(IrBlock *b, IrBlock *target) {
  if (!b || b->term || !target || target->function != b->function) return -1;
  b->term = IR_JMP;
  b->target = target;
  return 0;
}

int ir_jnz(IrBlock *b, IrValue condition, IrBlock *yes, IrBlock *no) {
  if (!b || b->term || !yes || !no || yes->function != b->function ||
      no->function != b->function || !usable(b, condition) ||
      (condition.type != IR_W && condition.type != IR_L)) return -1;
  b->term = IR_JNZ;
  b->value = condition;
  b->target = yes;
  b->otherwise = no;
  return 0;
}

static void print_value(FILE *out, IrValue v) {
  if (v.temp) fprintf(out, "%%t%zu", v.temp->id);
  else if (v.global) fprintf(out, "$%s", v.global);
  else fprintf(out, "%" PRId64, v.imm);
}

static void print_block(FILE *out, const IrBlock *b) {
  static const char *const ops[] = {
    "copy", "add", "sub", "mul", "div", "rem", "udiv", "urem",
    "and", "or", "xor", "shl", "shr", "sar", "neg", "eq", "ne",
    "lt", "le", "gt", "ge", "ult", "ule", "ugt", "uge",
    "ext", "extu", "trunc", "alloc", "load", "store", "call", "phi"
  };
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
    } else if (i->op == IR_TRUNC) {
      print_value(out, i->a);
    } else if (i->op == IR_ALLOC) {
      print_value(out, i->b);
    } else if (i->op == IR_LOAD) {
      print_value(out, i->a);
    } else if (i->op == IR_STORE) {
      print_value(out, i->a); fputs(", ", out); print_value(out, i->b);
    } else if (i->op == IR_CALL) {
      fprintf(out, "$%s(", i->callee);
      for (size_t k = 0; k < i->nargs; k++) {
        if (k) fputs(", ", out);
        print_value(out, i->args[k]);
      }
      fputc(')', out);
    } else if (i->op == IR_PHI) {
      for (size_t k = 0; k < i->nphi; k++) {
        if (k) fputs(", ", out);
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
    if (b->value.type != IR_VOID) { fputc(' ', out); print_value(out, b->value); }
  } else if (b->term == IR_JMP) fprintf(out, "\tjmp @%s", b->target->name);
  else {
    fputs("\tjnz ", out);
    print_value(out, b->value);
    fprintf(out, ", @%s, @%s", b->target->name, b->otherwise->name);
  }
  fputc('\n', out);
}

int ir_dump(const IrModule *m, FILE *out) {
  if (!m || !out) return -1;
  for (const IrFunction *f = m->first; f; f = f->next) {
    if (!f->first) return -1;
    for (const IrBlock *b = f->first; b; b = b->next)
      if (!b->term) return -1;
  }
  for (const IrFunction *f = m->first; f; f = f->next) {
    fputs("function ", out);
    if (f->result != IR_VOID) fprintf(out, "%c ", " wllsd"[f->result]);
    fprintf(out, "$%s(", f->name);
    for (const IrParam *p = f->params; p; p = p->next)
      fprintf(out, "%s%c %s", p == f->params ? "" : ", ",
        " wllsd"[p->type], p->name);
    fputs(") {\n", out);
    for (const IrBlock *b = f->first; b; b = b->next) print_block(out, b);
    fputs("}\n", out);
  }
  return ferror(out) ? -1 : 0;
}

void ir_module_destroy(IrModule *m) {
  if (!m) return;
  while (m->first) {
    IrFunction *f = m->first;
    m->first = f->next;
    while (f->first) {
      IrBlock *b = f->first;
      f->first = b->next;
      while (b->first) {
        IrInst *i = b->first;
        b->first = i->next;
        free(i->callee);
        free(i->args);
        free(i->phi);
        free(i);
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
  while (m->data_first) {
    IrData *d = m->data_first;
    m->data_first = d->next;
    free(d->name);
    free(d->bytes);
    free(d);
  }
  free(m);
}
