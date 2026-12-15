#include "qcc/codegen.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/*
 * QBE IL builder implementation.
 *
 * Ownership: a QbeModule owns its types, data definitions and
 * functions; a function owns its params, temp registry, blocks and
 * instructions; instructions own copies of every name they reference.
 * qbe_module_destroy() frees the whole tree.
 */

struct QbeType {
  char* name;       /* NULL for base types */
  QbeTypeKind kind; /* meaningful for base types only */
  int align;        /* 0 = default alignment */
  struct QbeField {
    const QbeType* type;
    unsigned long count;
  }* fields;
  size_t nfields, fieldcap;
};

enum { QBE_ITEM_STR, QBE_ITEM_W, QBE_ITEM_L, QBE_ITEM_Z };

typedef struct QbeItem {
  int kind;
  char* str;   /* QBE_ITEM_STR */
  size_t len;
  int64_t num; /* w/l value or z byte count */
} QbeItem;

struct QbeData {
  char* name;
  int align;
  QbeItem* items;
  size_t nitems, itemcap;
};

typedef enum {
  QBE_I_BINOP, QBE_I_CMP, QBE_I_COPY, QBE_I_NEG,
  QBE_I_LOAD, QBE_I_STORE, QBE_I_ALLOC, QBE_I_EXT,
  QBE_I_CALL, QBE_I_PHI,
  QBE_I_JMP, QBE_I_JNZ, QBE_I_RET, QBE_I_HLT
} QbeInstrKind;

typedef struct QbeInstr QbeInstr;

struct QbeInstr {
  QbeInstrKind kind;
  int op;             /* QbeOp/QbeCmp/QbeLoad/QbeStore/QbeAlloc/QbeExt */
  QbeVal res;         /* defined temp for value-producing instructions */
  QbeVal a, b;        /* operands; store uses a=value, b=address */
  const char* label;  /* jmp target */
  const char* tlabel; /* jnz true label */
  const char* flabel; /* jnz false label */
  int has_val;        /* ret carries a value */
  QbeVal retval;
  const char* callee;
  QbeVal* args;       /* call arguments */
  size_t nargs;
  QbePhiArg* phi;     /* phi arguments */
  size_t nphi;
};

struct QbeBlock {
  char* name;
  QbeInstr* instrs;
  size_t ninstrs, instrcap;
  int terminated;
};

typedef struct QbeTemp {
  const QbeType* type;
  char* name;
} QbeTemp;

struct QbeFunc {
  char* name;
  const QbeType* ret; /* NULL = no return value */
  int export_;
  QbeTemp* params;
  size_t nparams, paramcap;
  QbeTemp* temps;
  size_t ntemps, tempcap;
  QbeBlock** blocks;
  size_t nblocks, blockcap;
};

struct QbeModule {
  int failed;
  char err[512];
  QbeType** types;
  size_t ntypes, typecap;
  QbeData** datas;
  size_t ndatas, datacap;
  QbeFunc** funcs;
  size_t nfuncs, funccap;
};

/* Base type singletons; aggregates are heap allocated. */
static struct QbeType base_types[4] = {
  { NULL, QBE_W, 0, NULL, 0, 0 },
  { NULL, QBE_L, 0, NULL, 0, 0 },
  { NULL, QBE_S, 0, NULL, 0, 0 },
  { NULL, QBE_D, 0, NULL, 0, 0 }
};

/* ------------------------------------------------------------------ */
/* helpers                                                             */

static int fail(QbeModule* m, const char* fmt, ...) {
  va_list ap;
  if (m == NULL || m->failed)
    return -1;
  m->failed = 1;
  va_start(ap, fmt);
  vsnprintf(m->err, sizeof m->err, fmt, ap);
  va_end(ap);
  return -1;
}

static int name_char(int c, int first) {
  if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
      c == '.')
    return 1;
  return !first && c >= '0' && c <= '9';
}

static int name_ok(const char* s) {
  const unsigned char* p = (const unsigned char*)s;
  if (s == NULL || *p == '\0' || !name_char(*p, 1))
    return 0;
  for (p++; *p; p++)
    if (!name_char(*p, 0))
      return 0;
  return 1;
}

static char* xstrdup(const char* s) {
  size_t n = strlen(s) + 1;
  char* p = malloc(n);
  if (p != NULL)
    memcpy(p, s, n);
  return p;
}

static void* grow(void* p, size_t* cap, size_t esize) {
  size_t n = *cap ? *cap * 2 : 8;
  p = realloc(p, n * esize);
  *cap = n;
  return p;
}

static int is_base(const QbeType* t) {
  return t != NULL && t->name == NULL;
}

static char kind_char(QbeTypeKind k) {
  return "wlsd"[k];
}

static int align_ok(int a) {
  return a > 0 && (a & (a - 1)) == 0;
}

static QbeType* find_type(QbeModule* m, const char* name) {
  size_t i;
  for (i = 0; i < m->ntypes; i++)
    if (strcmp(m->types[i]->name, name) == 0)
      return m->types[i];
  return NULL;
}

static QbeData* find_data(QbeModule* m, const char* name) {
  size_t i;
  for (i = 0; i < m->ndatas; i++)
    if (strcmp(m->datas[i]->name, name) == 0)
      return m->datas[i];
  return NULL;
}

static QbeFunc* find_func(QbeModule* m, const char* name) {
  size_t i;
  for (i = 0; i < m->nfuncs; i++)
    if (strcmp(m->funcs[i]->name, name) == 0)
      return m->funcs[i];
  return NULL;
}

/* ------------------------------------------------------------------ */
/* module lifecycle                                                    */

QbeModule* qbe_module_new(void) {
  return calloc(1, sizeof(QbeModule));
}

static void instr_free(QbeInstr* i) {
  size_t k;
  free((void*)i->res.name);
  free((void*)i->a.name);
  free((void*)i->b.name);
  free((void*)i->retval.name);
  free((void*)i->label);
  free((void*)i->tlabel);
  free((void*)i->flabel);
  free((void*)i->callee);
  for (k = 0; k < i->nargs; k++)
    free((void*)i->args[k].name);
  free(i->args);
  for (k = 0; k < i->nphi; k++) {
    free((void*)i->phi[k].label);
    free((void*)i->phi[k].val.name);
  }
  free(i->phi);
}

void qbe_module_destroy(QbeModule* m) {
  size_t i, j, k;
  if (m == NULL)
    return;
  for (i = 0; i < m->ntypes; i++) {
    QbeType* t = m->types[i];
    free(t->fields);
    free(t->name);
    free(t);
  }
  free(m->types);
  for (i = 0; i < m->ndatas; i++) {
    QbeData* d = m->datas[i];
    for (j = 0; j < d->nitems; j++)
      free(d->items[j].str);
    free(d->items);
    free(d->name);
    free(d);
  }
  free(m->datas);
  for (i = 0; i < m->nfuncs; i++) {
    QbeFunc* f = m->funcs[i];
    for (j = 0; j < f->nblocks; j++) {
      QbeBlock* b = f->blocks[j];
      for (k = 0; k < b->ninstrs; k++)
        instr_free(&b->instrs[k]);
      free(b->instrs);
      free(b->name);
      free(b);
    }
    free(f->blocks);
    for (j = 0; j < f->nparams; j++)
      free(f->params[j].name);
    free(f->params);
    for (j = 0; j < f->ntemps; j++)
      free(f->temps[j].name);
    free(f->temps);
    free(f->name);
    free(f);
  }
  free(m->funcs);
  free(m);
}

const char* qbe_error(const QbeModule* m) {
  if (m == NULL || !m->failed)
    return NULL;
  return m->err;
}

/* ------------------------------------------------------------------ */
/* types                                                               */

const QbeType* qbe_type_base(QbeTypeKind kind) {
  if ((unsigned)kind > QBE_D)
    return NULL;
  return &base_types[kind];
}

const QbeType* qbe_type_aggregate(QbeModule* m, const char* name,
                                  int align) {
  QbeType* t;
  if (m == NULL || m->failed)
    return NULL;
  if (!name_ok(name)) {
    fail(m, "invalid type name ':%s'", name ? name : "");
    return NULL;
  }
  if (align != 0 && !align_ok(align)) {
    fail(m, "invalid alignment %d for type :%s", align, name);
    return NULL;
  }
  if (find_type(m, name) != NULL) {
    fail(m, "duplicate type :%s", name);
    return NULL;
  }
  t = calloc(1, sizeof *t);
  t->name = xstrdup(name);
  t->align = align;
  if (m->ntypes == m->typecap)
    m->types = grow(m->types, &m->typecap, sizeof *m->types);
  m->types[m->ntypes++] = t;
  return t;
}

int qbe_type_field(QbeModule* m, const QbeType* agg, const QbeType* type,
                   unsigned long count) {
  QbeType* t;
  if (m == NULL || m->failed)
    return -1;
  if (agg == NULL)
    return fail(m, "type is missing");
  if (is_base(agg))
    return fail(m, "cannot add a field to base type %c",
                kind_char(agg->kind));
  /* The module owns aggregates mutably; the const is for callers. */
  t = (QbeType*)agg;
  if (find_type(m, t->name) != t)
    return fail(m, "type :%s does not belong to this module", t->name);
  if (type == NULL)
    return fail(m, "field type is missing");
  if (!is_base(type) && find_type(m, type->name) != type)
    return fail(m, "field type :%s is not defined in this module",
                type->name ? type->name : "?");
  if (t->nfields == t->fieldcap)
    t->fields = grow(t->fields, &t->fieldcap, sizeof *t->fields);
  t->fields[t->nfields].type = type;
  t->fields[t->nfields].count = count;
  t->nfields++;
  return 0;
}

/* ------------------------------------------------------------------ */
/* data                                                                */

QbeData* qbe_data(QbeModule* m, const char* name, int align) {
  QbeData* d;
  if (m == NULL || m->failed)
    return NULL;
  if (!name_ok(name)) {
    fail(m, "invalid data name '$%s'", name ? name : "");
    return NULL;
  }
  if (align != 0 && !align_ok(align)) {
    fail(m, "invalid alignment %d for data $%s", align, name);
    return NULL;
  }
  if (find_data(m, name) != NULL) {
    fail(m, "duplicate data $%s", name);
    return NULL;
  }
  if (find_func(m, name) != NULL) {
    fail(m, "name $%s is already used by a function", name);
    return NULL;
  }
  d = calloc(1, sizeof *d);
  d->name = xstrdup(name);
  d->align = align;
  if (m->ndatas == m->datacap)
    m->datas = grow(m->datas, &m->datacap, sizeof *m->datas);
  m->datas[m->ndatas++] = d;
  return d;
}

static int data_check(QbeModule* m, QbeData* d) {
  if (m == NULL || m->failed)
    return -1;
  if (d == NULL)
    return fail(m, "data definition is missing");
  return 0;
}

static int data_append(QbeModule* m, QbeData* d, QbeItem it) {
  if (data_check(m, d) != 0)
    return -1;
  if (d->nitems == d->itemcap)
    d->items = grow(d->items, &d->itemcap, sizeof *d->items);
  d->items[d->nitems++] = it;
  return 0;
}

int qbe_data_w(QbeModule* m, QbeData* d, int64_t value) {
  QbeItem it;
  if (value < INT32_MIN || value > (int64_t)UINT32_MAX)
    return fail(m, "value %lld out of range for a w data item",
                (long long)value);
  it.kind = QBE_ITEM_W;
  it.str = NULL;
  it.len = 0;
  it.num = value;
  return data_append(m, d, it);
}

int qbe_data_l(QbeModule* m, QbeData* d, int64_t value) {
  QbeItem it;
  it.kind = QBE_ITEM_L;
  it.str = NULL;
  it.len = 0;
  it.num = value;
  return data_append(m, d, it);
}

int qbe_data_str(QbeModule* m, QbeData* d, const char* s, size_t len) {
  QbeItem it;
  if (data_check(m, d) != 0)
    return -1;
  if (s == NULL)
    return fail(m, "string data item is missing");
  it.kind = QBE_ITEM_STR;
  it.str = malloc(len);
  if (it.str != NULL)
    memcpy(it.str, s, len);
  it.len = len;
  it.num = 0;
  return data_append(m, d, it);
}

int qbe_data_zero(QbeModule* m, QbeData* d, size_t nbytes) {
  QbeItem it;
  it.kind = QBE_ITEM_Z;
  it.str = NULL;
  it.len = 0;
  it.num = (int64_t)nbytes;
  return data_append(m, d, it);
}

static void print_type(FILE* out, const QbeType* t) {
  if (is_base(t))
    fputc(kind_char(t->kind), out);
  else
    fprintf(out, ":%s", t->name);
}

static void print_str_item(FILE* out, const char* s, size_t len) {
  size_t i;
  fputc('"', out);
  for (i = 0; i < len; i++) {
    unsigned char c = (unsigned char)s[i];
    switch (c) {
    case '"':
      fputs("\\\"", out);
      break;
    case '\\':
      fputs("\\\\", out);
      break;
    case '\n':
      fputs("\\n", out);
      break;
    case '\t':
      fputs("\\t", out);
      break;
    default:
      if (c >= 0x20 && c < 0x7f)
        fputc(c, out);
      else
        fprintf(out, "\\%03o", c);
      break;
    }
  }
  fputc('"', out);
}

static void print_typedef(FILE* out, QbeType* t) {
  size_t j;
  fprintf(out, "type :%s =", t->name);
  if (t->align != 0)
    fprintf(out, " align %d", t->align);
  if (t->nfields == 0) {
    fputs(" { }\n", out);
    return;
  }
  fputs(" {\n", out);
  for (j = 0; j < t->nfields; j++) {
    fputs("  ", out);
    print_type(out, t->fields[j].type);
    fprintf(out, " %lu,\n", t->fields[j].count);
  }
  fputs("}\n", out);
}

static void print_datadef(FILE* out, QbeData* d) {
  size_t j;
  fprintf(out, "data $%s =", d->name);
  if (d->align != 0)
    fprintf(out, " align %d", d->align);
  if (d->nitems == 0) {
    fputs(" { }\n", out);
    return;
  }
  fputs(" {\n", out);
  for (j = 0; j < d->nitems; j++) {
    QbeItem* it = &d->items[j];
    fputs("  ", out);
    switch (it->kind) {
    case QBE_ITEM_W:
      fprintf(out, "w %lld,\n", (long long)it->num);
      break;
    case QBE_ITEM_L:
      fprintf(out, "l %lld,\n", (long long)it->num);
      break;
    case QBE_ITEM_Z:
      fprintf(out, "z %lu,\n", (unsigned long)it->num);
      break;
    case QBE_ITEM_STR:
      fputs("b ", out);
      print_str_item(out, it->str, it->len);
      fputs(",\n", out);
      break;
    }
  }
  fputs("}\n", out);
}

int qbe_print(QbeModule* m, FILE* out) {
  size_t i;
  if (m == NULL)
    return -1;
  if (m->failed)
    return -1;
  for (i = 0; i < m->ntypes; i++) {
    print_typedef(out, m->types[i]);
    fputc('\n', out);
  }
  for (i = 0; i < m->ndatas; i++) {
    print_datadef(out, m->datas[i]);
    fputc('\n', out);
  }
  return 0;
}
