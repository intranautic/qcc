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
    if (!strcmp(name, b->name)) return NULL;
  b = calloc(1, sizeof(*b));
  if (!b) return NULL;
  if (!(b->name = strdup(name))) { free(b); return NULL; }
  b->function = f;
  if (f->last) f->last->next = b;
  else f->first = b;
  return f->last = b;
}

IrValue ir_none(void) { return (IrValue){IR_VOID, NULL, 0}; }
static IrValue invalid_value(void) { return (IrValue){IR_INVALID, NULL, 0}; }

IrValue ir_imm(IrType type, int64_t imm) {
  if (type != IR_W && type != IR_L && type != IR_PTR) return invalid_value();
  return (IrValue){type, NULL, imm};
}

IrValue ir_temp(IrFunction *f, IrType type) {
  if (!f || !scalar(type)) return invalid_value();
  IrTemp *t = malloc(sizeof(*t));
  if (!t) return invalid_value();
  *t = (IrTemp){f->temps, f, type, f->temps ? f->temps->id + 1 : 0};
  f->temps = t;
  return (IrValue){type, t, 0};
}

static int usable(IrBlock *b, IrValue v) {
  if (v.temp) return v.temp->owner == b->function && v.type == v.temp->type;
  return v.type == IR_W || v.type == IR_L || v.type == IR_PTR;
}

int ir_append(IrBlock *b, IrOp op, IrValue dest, IrValue a, IrValue rhs) {
  if (!b || b->term || !dest.temp || !usable(b, dest) || !usable(b, a) ||
      a.type != dest.type || op < IR_COPY || op > IR_MUL) return -1;
  if (op == IR_COPY) {
    if (rhs.type != IR_VOID || rhs.temp) return -1;
  } else if ((a.type != IR_W && a.type != IR_L) ||
             rhs.type != a.type || !usable(b, rhs)) return -1;
  IrInst *i = malloc(sizeof(*i));
  if (!i) return -1;
  *i = (IrInst){op, dest, a, rhs, NULL};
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
  else fprintf(out, "%" PRId64, v.imm);
}

static void print_block(FILE *out, const IrBlock *b) {
  static const char *const ops[] = {"copy", "add", "sub", "mul"};
  fprintf(out, "@%s\n", b->name);
  for (const IrInst *i = b->first; i; i = i->next) {
    fputc('\t', out);
    print_value(out, i->dest);
    fprintf(out, " =%c %s ", " wllsd"[i->dest.type], ops[i->op]);
    print_value(out, i->a);
    if (i->op != IR_COPY) { fputs(", ", out); print_value(out, i->b); }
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
    fprintf(out, "$%s() {\n", f->name);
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
        free(i);
      }
      free(b->name);
      free(b);
    }
    while (f->temps) {
      IrTemp *t = f->temps;
      f->temps = t->next;
      free(t);
    }
    free(f->name);
    free(f);
  }
  free(m);
}
