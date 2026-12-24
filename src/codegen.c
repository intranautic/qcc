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
  char *name;       /* NULL for base types */
  QbeTypeKind kind; /* meaningful for base types only */
  int align;        /* 0 = default alignment */
  struct QbeField {
    const QbeType *type;
    unsigned long count;
  } *fields;
  size_t nfields, fieldcap;
};

enum {
  QBE_ITEM_STR,
  QBE_ITEM_W,
  QBE_ITEM_L,
  QBE_ITEM_Z,
  QBE_ITEM_B,
  QBE_ITEM_SYM
};

typedef struct QbeItem {
  int kind;
  char *str; /* QBE_ITEM_STR or QBE_ITEM_SYM symbol name */
  size_t len;
  int64_t num; /* w/l value, z byte count, b value, or symbol addend */
} QbeItem;

struct QbeData {
  char *name;
  int align;
  int export_;
  int thread_;
  QbeItem *items;
  size_t nitems, itemcap;
};

typedef enum {
  QBE_I_BINOP,
  QBE_I_CMP,
  QBE_I_COPY,
  QBE_I_NEG,
  QBE_I_LOAD,
  QBE_I_STORE,
  QBE_I_ALLOC,
  QBE_I_EXT,
  QBE_I_CONV,
  QBE_I_CALL,
  QBE_I_PHI,
  QBE_I_VASTART,
  QBE_I_VAARG,
  QBE_I_JMP,
  QBE_I_JNZ,
  QBE_I_RET,
  QBE_I_HLT
} QbeInstrKind;

typedef struct QbeInstr QbeInstr;

struct QbeInstr {
  QbeInstrKind kind;
  int op;             /* QbeOp/QbeCmp/QbeLoad/QbeStore/QbeAlloc/QbeExt */
  QbeVal res;         /* defined temp for value-producing instructions */
  QbeVal a, b;        /* operands; store uses a=value, b=address */
  const char *label;  /* jmp target */
  const char *tlabel; /* jnz true label */
  const char *flabel; /* jnz false label */
  int has_val;        /* ret carries a value */
  QbeVal retval;
  const char *callee;
  QbeVal callee_val;
  int indirect;
  int variadic;
  size_t named_args;
  QbeVal *args; /* call arguments */
  size_t nargs;
  QbePhiArg *phi; /* phi arguments */
  size_t nphi;
};

struct QbeBlock {
  char *name;
  QbeInstr *instrs;
  size_t ninstrs, instrcap;
  int terminated;
};

typedef struct QbeTemp {
  const QbeType *type;
  char *name;
} QbeTemp;

/* Open-addressed string -> index+1 table; keys are borrowed from the
   owning module/function objects and stay alive until teardown. */
typedef struct NameSlot {
  const char *key;
  size_t value;
} NameSlot;

typedef struct NameMap {
  NameSlot *slots;
  size_t capacity;
  size_t count;
} NameMap;

struct QbeFunc {
  char *name;
  const QbeType *ret; /* NULL = no return value */
  int export_;
  int variadic;
  QbeTemp *params;
  size_t nparams, paramcap;
  QbeTemp *temps;
  size_t ntemps, tempcap;
  QbeBlock **blocks;
  size_t nblocks, blockcap;
  NameMap temp_names;
  NameMap block_names;
};

struct QbeModule {
  int failed;
  char err[512];
  QbeType **types;
  size_t ntypes, typecap;
  QbeData **datas;
  size_t ndatas, datacap;
  QbeFunc **funcs;
  size_t nfuncs, funccap;
  NameMap type_names;
  NameMap data_names;
  NameMap func_names;
};

static const char *const op_names[] = {"add",  "sub",  "mul", "div", "rem",
                                       "udiv", "urem", "and", "or",  "xor",
                                       "shl",  "sar",  "shr"};

static const char *const cmp_names[] = {
    "ceq",  "cne",  "cslt", "csle", "csgt", "csge", "cult", "cule",
    "cugt", "cuge", "ceq",  "cne",  "clt",  "cle",  "cgt",  "cge"};

static const char *const load_names[] = {"loadw",  "loadl",  "loads",  "loadd",
                                         "loadsb", "loadub", "loadsh", "loaduh",
                                         "loadsw", "loaduw"};

static const char *const store_names[] = {"storeb", "storeh", "storew",
                                          "storel", "stores", "stored"};

static const char *const alloc_names[] = {"alloc2", "alloc4", "alloc8",
                                          "alloc16"};

static const char *const ext_names[] = {"extsb", "extub", "extsh",
                                        "extuh", "extsw", "extuw"};

static const char *const conv_names[] = {"exts",  "truncd", "stosi", "stoui",
                                         "dtosi", "dtoui",  "swtof", "uwtof",
                                         "sltof", "ultof"};

/* Base type singletons; aggregates are heap allocated. */
static struct QbeType base_types[4] = {{NULL, QBE_W, 0, NULL, 0, 0},
                                       {NULL, QBE_L, 0, NULL, 0, 0},
                                       {NULL, QBE_S, 0, NULL, 0, 0},
                                       {NULL, QBE_D, 0, NULL, 0, 0}};

/* ------------------------------------------------------------------ */
/* helpers                                                             */

static int fail(QbeModule *m, const char *fmt, ...) {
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
  if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '.')
    return 1;
  return !first && c >= '0' && c <= '9';
}

static int name_ok(const char *s) {
  const unsigned char *p = (const unsigned char *)s;
  if (s == NULL || *p == '\0' || !name_char(*p, 1))
    return 0;
  for (p++; *p; p++)
    if (!name_char(*p, 0))
      return 0;
  return 1;
}

static char *xstrdup(const char *s) {
  size_t n = strlen(s) + 1;
  char *p = malloc(n);
  if (p != NULL)
    memcpy(p, s, n);
  return p;
}

static void *grow(void *p, size_t *cap, size_t esize) {
  size_t n = *cap ? *cap * 2 : 8;
  p = realloc(p, n * esize);
  *cap = n;
  return p;
}

static int is_base(const QbeType *t) { return t != NULL && t->name == NULL; }

static char kind_char(QbeTypeKind k) { return "wlsd"[k]; }

static int align_ok(int a) { return a > 0 && (a & (a - 1)) == 0; }

static size_t name_hash(const char *key) {
  size_t hash = (size_t)1469598103934665603ull;
  for (const unsigned char *p = (const unsigned char *)key; *p; p++) {
    hash ^= *p;
    hash *= (size_t)1099511628211ull;
  }
  return hash;
}

static void name_map_destroy(NameMap *map) {
  free(map->slots);
  map->slots = NULL;
  map->capacity = 0;
  map->count = 0;
}

static int name_map_get(const NameMap *map, const char *key, size_t *index) {
  size_t mask;
  size_t slot;
  if (!map->slots || map->capacity == 0)
    return 0;
  mask = map->capacity - 1;
  slot = name_hash(key) & mask;
  while (map->slots[slot].key) {
    if (strcmp(map->slots[slot].key, key) == 0) {
      if (index)
        *index = map->slots[slot].value - 1;
      return 1;
    }
    slot = (slot + 1) & mask;
  }
  return 0;
}

static int name_map_rehash(NameMap *map, size_t capacity) {
  NameSlot *slots = calloc(capacity, sizeof *slots);
  size_t mask;
  if (!slots)
    return -1;
  mask = capacity - 1;
  for (size_t i = 0; i < map->capacity; i++) {
    size_t slot;
    if (!map->slots[i].key)
      continue;
    slot = name_hash(map->slots[i].key) & mask;
    while (slots[slot].key)
      slot = (slot + 1) & mask;
    slots[slot] = map->slots[i];
  }
  free(map->slots);
  map->slots = slots;
  map->capacity = capacity;
  return 0;
}

static int name_map_put(NameMap *map, const char *key, size_t index) {
  size_t mask;
  size_t slot;
  if (map->capacity == 0) {
    if (name_map_rehash(map, 32) != 0)
      return -1;
  } else if ((map->count + 1) * 4 >= map->capacity * 3) {
    if (map->capacity > ((size_t)-1) / 2 ||
        name_map_rehash(map, map->capacity * 2) != 0)
      return -1;
  }
  mask = map->capacity - 1;
  slot = name_hash(key) & mask;
  while (map->slots[slot].key) {
    if (strcmp(map->slots[slot].key, key) == 0) {
      map->slots[slot].value = index + 1;
      return 0;
    }
    slot = (slot + 1) & mask;
  }
  map->slots[slot].key = key;
  map->slots[slot].value = index + 1;
  map->count++;
  return 0;
}

static QbeType *find_type(QbeModule *m, const char *name) {
  size_t index;
  if (!name_map_get(&m->type_names, name, &index) || index >= m->ntypes)
    return NULL;
  return m->types[index];
}

static QbeData *find_data(QbeModule *m, const char *name) {
  size_t index;
  if (!name_map_get(&m->data_names, name, &index) || index >= m->ndatas)
    return NULL;
  return m->datas[index];
}

static QbeFunc *find_func(QbeModule *m, const char *name) {
  size_t index;
  if (!name_map_get(&m->func_names, name, &index) || index >= m->nfuncs)
    return NULL;
  return m->funcs[index];
}

static QbeBlock *find_block(QbeFunc *f, const char *name) {
  size_t index;
  if (!name_map_get(&f->block_names, name, &index) || index >= f->nblocks)
    return NULL;
  return f->blocks[index];
}

static QbeTemp *find_temp(QbeFunc *f, const char *name) {
  size_t index;
  if (!name_map_get(&f->temp_names, name, &index) || index >= f->ntemps)
    return NULL;
  return &f->temps[index];
}

static QbeVal dupval(QbeVal v) {
  if (v.name != NULL)
    v.name = xstrdup(v.name);
  return v;
}

static QbeVal mkres(const char *res, const QbeType *type) {
  QbeVal v;
  v.kind = QBE_VAL_TEMP;
  v.type = type;
  v.imm = 0;
  v.tls = 0;
  v.name = xstrdup(res);
  return v;
}

/* ------------------------------------------------------------------ */
/* operands                                                            */

QbeVal qbe_temp(const QbeType *type, const char *name) {
  QbeVal v;
  v.kind = QBE_VAL_TEMP;
  v.type = type;
  v.name = name;
  v.imm = 0;
  v.tls = 0;
  return v;
}

QbeVal qbe_imm_w(int64_t value) {
  QbeVal v;
  v.kind = QBE_VAL_IMM;
  v.type = &base_types[QBE_W];
  v.name = NULL;
  v.imm = value;
  v.tls = 0;
  return v;
}

QbeVal qbe_imm_l(int64_t value) {
  QbeVal v;
  v.kind = QBE_VAL_IMM;
  v.type = &base_types[QBE_L];
  v.name = NULL;
  v.imm = value;
  v.tls = 0;
  return v;
}

QbeVal qbe_global(const char *name) {
  QbeVal v;
  v.kind = QBE_VAL_GLOBAL;
  v.type = &base_types[QBE_L];
  v.name = name;
  v.imm = 0;
  v.tls = 0;
  return v;
}

QbeVal qbe_global_tls(const char *name) {
  QbeVal v = qbe_global(name);
  v.tls = 1;
  return v;
}

/* ------------------------------------------------------------------ */
/* module lifecycle                                                    */

QbeModule *qbe_module_new(void) { return calloc(1, sizeof(QbeModule)); }

static void instr_free(QbeInstr *i) {
  size_t k;
  free((void *)i->res.name);
  free((void *)i->a.name);
  free((void *)i->b.name);
  free((void *)i->retval.name);
  free((void *)i->label);
  free((void *)i->tlabel);
  free((void *)i->flabel);
  free((void *)i->callee);
  free((void *)i->callee_val.name);
  for (k = 0; k < i->nargs; k++)
    free((void *)i->args[k].name);
  free(i->args);
  for (k = 0; k < i->nphi; k++) {
    free((void *)i->phi[k].label);
    free((void *)i->phi[k].val.name);
  }
  free(i->phi);
}

void qbe_module_destroy(QbeModule *m) {
  size_t i, j, k;
  if (m == NULL)
    return;
  for (i = 0; i < m->ntypes; i++) {
    QbeType *t = m->types[i];
    free(t->fields);
    free(t->name);
    free(t);
  }
  free(m->types);
  for (i = 0; i < m->ndatas; i++) {
    QbeData *d = m->datas[i];
    for (j = 0; j < d->nitems; j++)
      free(d->items[j].str);
    free(d->items);
    free(d->name);
    free(d);
  }
  free(m->datas);
  for (i = 0; i < m->nfuncs; i++) {
    QbeFunc *f = m->funcs[i];
    name_map_destroy(&f->temp_names);
    name_map_destroy(&f->block_names);
    for (j = 0; j < f->nblocks; j++) {
      QbeBlock *b = f->blocks[j];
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
  name_map_destroy(&m->type_names);
  name_map_destroy(&m->data_names);
  name_map_destroy(&m->func_names);
  free(m);
}

const char *qbe_error(const QbeModule *m) {
  if (m == NULL || !m->failed)
    return NULL;
  return m->err;
}

/* ------------------------------------------------------------------ */
/* types                                                               */

const QbeType *qbe_type_base(QbeTypeKind kind) {
  if ((unsigned)kind > QBE_D)
    return NULL;
  return &base_types[kind];
}

const QbeType *qbe_type_aggregate(QbeModule *m, const char *name, int align) {
  QbeType *t;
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
  if (!t) {
    fail(m, "out of memory");
    return NULL;
  }
  t->name = xstrdup(name);
  if (!t->name) {
    free(t);
    fail(m, "out of memory");
    return NULL;
  }
  t->align = align;
  if (m->ntypes == m->typecap) {
    void *grown = grow(m->types, &m->typecap, sizeof *m->types);
    if (!grown) {
      free(t->name);
      free(t);
      fail(m, "out of memory");
      return NULL;
    }
    m->types = grown;
  }
  if (name_map_put(&m->type_names, t->name, m->ntypes) != 0) {
    free(t->name);
    free(t);
    fail(m, "out of memory");
    return NULL;
  }
  m->types[m->ntypes++] = t;
  return t;
}

int qbe_type_field(QbeModule *m, const QbeType *agg, const QbeType *type,
                   unsigned long count) {
  QbeType *t;
  if (m == NULL || m->failed)
    return -1;
  if (agg == NULL)
    return fail(m, "type is missing");
  if (is_base(agg))
    return fail(m, "cannot add a field to base type %c", kind_char(agg->kind));
  /* The module owns aggregates mutably; the const is for callers. */
  t = (QbeType *)agg;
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

QbeData *qbe_data(QbeModule *m, const char *name, int align) {
  QbeData *d;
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
  if (!d) {
    fail(m, "out of memory");
    return NULL;
  }
  d->name = xstrdup(name);
  if (!d->name) {
    free(d);
    fail(m, "out of memory");
    return NULL;
  }
  d->align = align;
  if (m->ndatas == m->datacap) {
    void *grown = grow(m->datas, &m->datacap, sizeof *m->datas);
    if (!grown) {
      free(d->name);
      free(d);
      fail(m, "out of memory");
      return NULL;
    }
    m->datas = grown;
  }
  if (name_map_put(&m->data_names, d->name, m->ndatas) != 0) {
    free(d->name);
    free(d);
    fail(m, "out of memory");
    return NULL;
  }
  m->datas[m->ndatas++] = d;
  return d;
}

static int data_check(QbeModule *m, QbeData *d) {
  if (m == NULL || m->failed)
    return -1;
  if (d == NULL)
    return fail(m, "data definition is missing");
  return 0;
}

static int data_append(QbeModule *m, QbeData *d, QbeItem it) {
  if (data_check(m, d) != 0)
    return -1;
  if (d->nitems == d->itemcap)
    d->items = grow(d->items, &d->itemcap, sizeof *d->items);
  d->items[d->nitems++] = it;
  return 0;
}

int qbe_data_export(QbeModule *m, QbeData *d) {
  if (data_check(m, d) != 0)
    return -1;
  d->export_ = 1;
  return 0;
}

int qbe_data_thread(QbeModule *m, QbeData *d) {
  if (data_check(m, d) != 0)
    return -1;
  d->thread_ = 1;
  return 0;
}

int qbe_data_w(QbeModule *m, QbeData *d, int64_t value) {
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

int qbe_data_l(QbeModule *m, QbeData *d, int64_t value) {
  QbeItem it;
  it.kind = QBE_ITEM_L;
  it.str = NULL;
  it.len = 0;
  it.num = value;
  return data_append(m, d, it);
}

int qbe_data_str(QbeModule *m, QbeData *d, const char *s, size_t len) {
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

int qbe_data_zero(QbeModule *m, QbeData *d, size_t nbytes) {
  QbeItem it;
  it.kind = QBE_ITEM_Z;
  it.str = NULL;
  it.len = 0;
  it.num = (int64_t)nbytes;
  return data_append(m, d, it);
}

int qbe_data_b(QbeModule *m, QbeData *d, int64_t value) {
  QbeItem it;
  if (value < 0 || value > 255)
    return fail(m, "byte data item %lld out of range", (long long)value);
  it.kind = QBE_ITEM_B;
  it.str = NULL;
  it.len = 0;
  it.num = value;
  return data_append(m, d, it);
}

int qbe_data_sym(QbeModule *m, QbeData *d, const char *symbol, int64_t addend) {
  QbeItem it;
  if (data_check(m, d) != 0)
    return -1;
  if (!symbol || !name_ok(symbol))
    return fail(m, "invalid symbol '%s' in data item", symbol ? symbol : "");
  it.kind = QBE_ITEM_SYM;
  it.str = xstrdup(symbol);
  if (it.str == NULL)
    return fail(m, "out of memory");
  it.len = 0;
  it.num = addend;
  return data_append(m, d, it);
}

/* ------------------------------------------------------------------ */
/* functions, blocks, temps                                            */

QbeFunc *qbe_func(QbeModule *m, const char *name, const QbeType *ret,
                  int export_) {
  QbeFunc *f;
  if (m == NULL || m->failed)
    return NULL;
  if (!name_ok(name)) {
    fail(m, "invalid function name '$%s'", name ? name : "");
    return NULL;
  }
  if (ret != NULL && !is_base(ret)) {
    fail(m, "return type of $%s must be a base type", name);
    return NULL;
  }
  if (find_func(m, name) != NULL) {
    fail(m, "duplicate function $%s", name);
    return NULL;
  }
  if (find_data(m, name) != NULL) {
    fail(m, "name $%s is already used by a data definition", name);
    return NULL;
  }
  f = calloc(1, sizeof *f);
  if (!f) {
    fail(m, "out of memory");
    return NULL;
  }
  f->name = xstrdup(name);
  if (!f->name) {
    free(f);
    fail(m, "out of memory");
    return NULL;
  }
  f->ret = ret;
  f->export_ = export_;
  if (m->nfuncs == m->funccap) {
    void *grown = grow(m->funcs, &m->funccap, sizeof *m->funcs);
    if (!grown) {
      free(f->name);
      free(f);
      fail(m, "out of memory");
      return NULL;
    }
    m->funcs = grown;
  }
  if (name_map_put(&m->func_names, f->name, m->nfuncs) != 0) {
    free(f->name);
    free(f);
    fail(m, "out of memory");
    return NULL;
  }
  m->funcs[m->nfuncs++] = f;
  return f;
}

static int func_check(QbeModule *m, QbeFunc *f) {
  if (m == NULL || m->failed)
    return -1;
  if (f == NULL)
    return fail(m, "function is missing");
  return 0;
}

static int add_temp(QbeModule *m, QbeFunc *f, const QbeType *type,
                    const char *name) {
  char *copy;
  if (f->ntemps == f->tempcap) {
    QbeTemp *grown = grow(f->temps, &f->tempcap, sizeof *f->temps);
    if (!grown)
      return fail(m, "out of memory");
    f->temps = grown;
  }
  copy = xstrdup(name);
  if (!copy)
    return fail(m, "out of memory");
  if (name_map_put(&f->temp_names, copy, f->ntemps) != 0) {
    free(copy);
    return fail(m, "out of memory");
  }
  f->temps[f->ntemps].type = type;
  f->temps[f->ntemps].name = copy;
  f->ntemps++;
  return 0;
}

/* Declare a temp; redeclaring with a different type is an error. */
static int define_temp(QbeModule *m, QbeFunc *f, const char *res,
                       const QbeType *type) {
  QbeTemp *t;
  if (!name_ok(res))
    return fail(m, "invalid temp name '%%%s'", res ? res : "");
  if (!is_base(type))
    return fail(m, "result %%%s must have a base type", res);
  t = find_temp(f, res);
  if (t != NULL) {
    if (t->type != type)
      return fail(m, "temp %%%s redeclared from %c to %c", res,
                  kind_char(t->type->kind), kind_char(type->kind));
    return 0;
  }
  return add_temp(m, f, type, res);
}

int qbe_func_param(QbeModule *m, QbeFunc *f, const QbeType *type,
                   const char *name) {
  size_t i;
  if (func_check(m, f) != 0)
    return -1;
  if (!is_base(type))
    return fail(m, "parameter %%%s of $%s must have a base type",
                name ? name : "?", f->name);
  if (!name_ok(name))
    return fail(m, "invalid parameter name '%%%s'", name ? name : "");
  for (i = 0; i < f->nparams; i++)
    if (strcmp(f->params[i].name, name) == 0)
      return fail(m, "duplicate parameter %%%s in $%s", name, f->name);
  if (find_temp(f, name) != NULL)
    return fail(m, "duplicate parameter %%%s in $%s", name, f->name);
  if (f->nparams == f->paramcap) {
    QbeTemp *grown = grow(f->params, &f->paramcap, sizeof *f->params);
    if (!grown)
      return fail(m, "out of memory");
    f->params = grown;
  }
  {
    char *copy = xstrdup(name);
    if (!copy)
      return fail(m, "out of memory");
    if (add_temp(m, f, type, name) != 0) {
      free(copy);
      return -1;
    }
    f->params[f->nparams].type = type;
    f->params[f->nparams].name = copy;
    f->nparams++;
  }
  return 0;
}

int qbe_local(QbeModule *m, QbeFunc *f, const QbeType *type, const char *name) {
  if (func_check(m, f) != 0)
    return -1;
  return define_temp(m, f, name, type) ? -1 : 0;
}

QbeBlock *qbe_block(QbeModule *m, QbeFunc *f, const char *name) {
  QbeBlock *b;
  if (func_check(m, f) != 0)
    return NULL;
  if (!name_ok(name)) {
    fail(m, "invalid block name '@%s'", name ? name : "");
    return NULL;
  }
  if (find_block(f, name) != NULL) {
    fail(m, "duplicate block @%s in $%s", name, f->name);
    return NULL;
  }
  b = calloc(1, sizeof *b);
  if (!b) {
    fail(m, "out of memory");
    return NULL;
  }
  b->name = xstrdup(name);
  if (!b->name) {
    free(b);
    fail(m, "out of memory");
    return NULL;
  }
  if (f->nblocks == f->blockcap) {
    void *grown = grow(f->blocks, &f->blockcap, sizeof *f->blocks);
    if (!grown) {
      free(b->name);
      free(b);
      fail(m, "out of memory");
      return NULL;
    }
    f->blocks = grown;
  }
  if (name_map_put(&f->block_names, b->name, f->nblocks) != 0) {
    free(b->name);
    free(b);
    fail(m, "out of memory");
    return NULL;
  }
  f->blocks[f->nblocks++] = b;
  return b;
}

/* ------------------------------------------------------------------ */
/* instruction plumbing                                                */

static QbeBlock *cur_block(QbeModule *m, QbeFunc *f) {
  if (f->nblocks == 0) {
    fail(m, "function $%s has no block for instructions", f->name);
    return NULL;
  }
  return f->blocks[f->nblocks - 1];
}

static QbeInstr *instr_new(QbeModule *m, QbeFunc *f, QbeInstrKind kind) {
  QbeBlock *b = cur_block(m, f);
  QbeInstr *i;
  if (b == NULL)
    return NULL;
  if (b->terminated) {
    fail(m, "block @%s in $%s is already terminated", b->name, f->name);
    return NULL;
  }
  if (b->ninstrs == b->instrcap)
    b->instrs = grow(b->instrs, &b->instrcap, sizeof *b->instrs);
  i = &b->instrs[b->ninstrs++];
  memset(i, 0, sizeof *i);
  i->kind = kind;
  return i;
}

/*
 * Operand validation.  `want` is the required type (NULL for any),
 * `allow_global` permits $globals (used as addresses), `what` names the
 * instruction for error messages.
 */
static int val_check(QbeModule *m, QbeFunc *f, QbeVal v, const QbeType *want,
                     int allow_global, const char *what) {
  switch (v.kind) {
  case QBE_VAL_TEMP: {
    QbeTemp *t;
    if (!name_ok(v.name))
      return fail(m, "invalid temp name in %s", what);
    if (!is_base(v.type))
      return fail(m, "temp %%%s in %s must have a base type",
                  v.name ? v.name : "?", what);
    t = find_temp(f, v.name);
    if (t == NULL)
      return fail(m, "undefined temp %%%s in %s", v.name, what);
    if (t->type != v.type)
      return fail(m, "temp %%%s in %s was declared with type %c", v.name, what,
                  kind_char(t->type->kind));
    break;
  }
  case QBE_VAL_IMM:
    if (v.type == &base_types[QBE_W]) {
      if (v.imm < INT32_MIN || v.imm > (int64_t)UINT32_MAX)
        return fail(m, "immediate %lld out of range for w in %s",
                    (long long)v.imm, what);
    } else if (v.type != &base_types[QBE_L] && v.type != &base_types[QBE_S] &&
               v.type != &base_types[QBE_D]) {
      return fail(m, "immediate has no base type in %s", what);
    }
    break;
  case QBE_VAL_GLOBAL:
    if (!name_ok(v.name))
      return fail(m, "invalid global name in %s", what);
    if (!allow_global)
      return fail(m, "global $%s is not allowed in %s", v.name, what);
    break;
  }
  if (want != NULL && v.type != want)
    return fail(m, "type mismatch in %s: expected %c, got %c", what,
                kind_char(want->kind), kind_char(v.type->kind));
  return 0;
}

static const QbeType *base(QbeTypeKind k) { return &base_types[k]; }

static const QbeType *load_result_type(QbeLoad op) {
  switch (op) {
  case QBE_LOADL:
    return base(QBE_L);
  case QBE_LOADS:
    return base(QBE_S);
  case QBE_LOADD:
    return base(QBE_D);
  case QBE_LOADW:
  case QBE_LOADSB:
  case QBE_LOADUB:
  case QBE_LOADSH:
  case QBE_LOADUH:
  case QBE_LOADSW:
  case QBE_LOADUW:
  default:
    return base(QBE_W);
  }
}

static const QbeType *store_value_type(QbeStore op) {
  switch (op) {
  case QBE_STOREL:
    return base(QBE_L);
  case QBE_STORES:
    return base(QBE_S);
  case QBE_STORED:
    return base(QBE_D);
  case QBE_STOREB:
  case QBE_STOREH:
  case QBE_STOREW:
  default:
    return base(QBE_W);
  }
}

/* ------------------------------------------------------------------ */
/* instructions                                                        */

int qbe_binop(QbeModule *m, QbeFunc *f, QbeOp op, const char *res, QbeVal a,
              QbeVal b) {
  const char *nm;
  QbeInstr *i;
  if (func_check(m, f) != 0)
    return -1;
  if ((unsigned)op > QBE_SHR)
    return fail(m, "invalid arithmetic opcode");
  nm = op_names[op];
  {
    int is_int = a.type == base(QBE_W) || a.type == base(QBE_L);
    int is_flt = a.type == base(QBE_S) || a.type == base(QBE_D);
    if (a.type != b.type || (!is_int && !is_flt))
      return fail(m, "%s requires operands of the same base type", nm);
    if (is_flt && (unsigned)op > QBE_DIV)
      return fail(m, "%s is not available for floating operands", nm);
  }
  if (val_check(m, f, a, a.type, 0, nm) != 0)
    return -1;
  if (val_check(m, f, b, a.type, 0, nm) != 0)
    return -1;
  if (define_temp(m, f, res, a.type) != 0)
    return -1;
  i = instr_new(m, f, QBE_I_BINOP);
  if (i == NULL)
    return -1;
  i->op = op;
  i->res = mkres(res, a.type);
  i->a = dupval(a);
  i->b = dupval(b);
  return 0;
}

int qbe_cmp(QbeModule *m, QbeFunc *f, QbeCmp cmp, const char *res, QbeVal a,
            QbeVal b) {
  const char *nm;
  QbeInstr *i;
  if (func_check(m, f) != 0)
    return -1;
  if ((unsigned)cmp > QBE_FGE)
    return fail(m, "invalid comparison opcode");
  nm = cmp_names[cmp];
  if (cmp >= QBE_FEQ) {
    if (a.type != b.type || (a.type != base(QBE_S) && a.type != base(QBE_D)))
      return fail(m, "%s requires two s or d operands of the same type", nm);
  } else if (a.type != b.type ||
             (a.type != base(QBE_W) && a.type != base(QBE_L))) {
    return fail(m, "%s requires two w or l operands of the same type", nm);
  }
  if (val_check(m, f, a, a.type, 0, nm) != 0)
    return -1;
  if (val_check(m, f, b, a.type, 0, nm) != 0)
    return -1;
  {
    const QbeType *rt = cmp >= QBE_FEQ ? base(QBE_W) : a.type;
    if (define_temp(m, f, res, rt) != 0)
      return -1;
    i = instr_new(m, f, QBE_I_CMP);
    if (i == NULL)
      return -1;
    i->op = cmp;
    i->res = mkres(res, rt);
  }
  i->a = dupval(a);
  i->b = dupval(b);
  return 0;
}

int qbe_copy(QbeModule *m, QbeFunc *f, const char *res, QbeVal src) {
  QbeInstr *i;
  if (func_check(m, f) != 0)
    return -1;
  if (!is_base(src.type))
    return fail(m, "copy source must have a base type");
  if (val_check(m, f, src, NULL, 1, "copy") != 0)
    return -1;
  if (define_temp(m, f, res, src.type) != 0)
    return -1;
  i = instr_new(m, f, QBE_I_COPY);
  if (i == NULL)
    return -1;
  i->res = mkres(res, src.type);
  i->a = dupval(src);
  return 0;
}

int qbe_trunc(QbeModule *m, QbeFunc *f, const char *res, QbeVal a) {
  QbeInstr *i;
  if (func_check(m, f) != 0)
    return -1;
  if (a.type != base(QBE_L))
    return fail(m, "trunc operand must be l");
  if (val_check(m, f, a, base(QBE_L), 0, "trunc") != 0)
    return -1;
  if (define_temp(m, f, res, base(QBE_W)) != 0)
    return -1;
  if (a.kind == QBE_VAL_IMM) {
    QbeVal norm = a;
    norm.type = base(QBE_W);
    norm.imm = (int64_t)(int32_t)(uint32_t)a.imm;
    i = instr_new(m, f, QBE_I_COPY);
    if (i == NULL)
      return -1;
    i->res = mkres(res, base(QBE_W));
    i->a = dupval(norm);
    return 0;
  }
  /* QBE 1.2's amd64 backend prints a wide constant in a `w copy` as
     `movl $<64-bit value>`, which triggers assembler truncation warnings.
     Use a word `and` so constant folding also truncates to 32 bits. */
  i = instr_new(m, f, QBE_I_BINOP);
  if (i == NULL)
    return -1;
  i->op = QBE_AND;
  i->res = mkres(res, base(QBE_W));
  i->a = dupval(a);
  i->b = qbe_imm_w(-1);
  return 0;
}

int qbe_neg(QbeModule *m, QbeFunc *f, const char *res, QbeVal a) {
  QbeInstr *i;
  if (func_check(m, f) != 0)
    return -1;
  if (a.kind != QBE_VAL_TEMP || !is_base(a.type))
    return fail(m, "neg requires a temp operand of base type");
  if (val_check(m, f, a, NULL, 0, "neg") != 0)
    return -1;
  if (define_temp(m, f, res, a.type) != 0)
    return -1;
  i = instr_new(m, f, QBE_I_NEG);
  if (i == NULL)
    return -1;
  i->res = mkres(res, a.type);
  i->a = dupval(a);
  return 0;
}

int qbe_load(QbeModule *m, QbeFunc *f, QbeLoad op, const char *res,
             QbeVal addr) {
  QbeInstr *i;
  const QbeType *rt;
  if (func_check(m, f) != 0)
    return -1;
  if ((unsigned)op > QBE_LOADUW)
    return fail(m, "invalid load opcode");
  if (addr.type != base(QBE_L))
    return fail(m, "%s address must be an l", load_names[op]);
  if (val_check(m, f, addr, base(QBE_L), 1, load_names[op]) != 0)
    return -1;
  rt = load_result_type(op);
  if (define_temp(m, f, res, rt) != 0)
    return -1;
  i = instr_new(m, f, QBE_I_LOAD);
  if (i == NULL)
    return -1;
  i->op = op;
  i->res = mkres(res, rt);
  i->a = dupval(addr);
  return 0;
}

int qbe_store(QbeModule *m, QbeFunc *f, QbeStore op, QbeVal val, QbeVal addr) {
  QbeInstr *i;
  if (func_check(m, f) != 0)
    return -1;
  if ((unsigned)op > QBE_STORED)
    return fail(m, "invalid store opcode");
  if (addr.type != base(QBE_L))
    return fail(m, "%s address must be an l", store_names[op]);
  if (val_check(m, f, val, store_value_type(op), 1, store_names[op]) != 0)
    return -1;
  if (val_check(m, f, addr, base(QBE_L), 1, store_names[op]) != 0)
    return -1;
  i = instr_new(m, f, QBE_I_STORE);
  if (i == NULL)
    return -1;
  i->op = op;
  i->a = dupval(val);
  i->b = dupval(addr);
  return 0;
}

int qbe_func_variadic(QbeModule *m, QbeFunc *f) {
  if (func_check(m, f) != 0)
    return -1;
  f->variadic = 1;
  return 0;
}

int qbe_alloc(QbeModule *m, QbeFunc *f, QbeAlloc op, QbeVal size,
              const char *res) {
  QbeInstr *i;
  if (func_check(m, f) != 0)
    return -1;
  if ((unsigned)op > QBE_ALLOC16)
    return fail(m, "invalid alloc opcode");
  if (size.kind == QBE_VAL_GLOBAL)
    return fail(m, "%s size cannot be a global", alloc_names[op]);
  if (size.kind == QBE_VAL_TEMP && size.type != base(QBE_L))
    return fail(m, "%s size temp must have type l", alloc_names[op]);
  if (val_check(m, f, size, NULL, 0, alloc_names[op]) != 0)
    return -1;
  if (define_temp(m, f, res, base(QBE_L)) != 0)
    return -1;
  i = instr_new(m, f, QBE_I_ALLOC);
  if (i == NULL)
    return -1;
  i->op = op;
  i->a = dupval(size);
  i->res = mkres(res, base(QBE_L));
  return 0;
}

int qbe_ext(QbeModule *m, QbeFunc *f, QbeExt op, const char *res, QbeVal a) {
  QbeInstr *i;
  if (func_check(m, f) != 0)
    return -1;
  if ((unsigned)op > QBE_EXTUW)
    return fail(m, "invalid extension opcode");
  if (a.type != base(QBE_W) && a.type != base(QBE_L))
    return fail(m, "%s operand must be w or l", ext_names[op]);
  if (val_check(m, f, a, NULL, 0, ext_names[op]) != 0)
    return -1;
  if (define_temp(m, f, res, base(QBE_L)) != 0)
    return -1;
  i = instr_new(m, f, QBE_I_EXT);
  if (i == NULL)
    return -1;
  i->op = op;
  i->res = mkres(res, base(QBE_L));
  i->a = dupval(a);
  return 0;
}

int qbe_call_val(QbeModule *m, QbeFunc *f, const QbeType *rtype,
                 const char *res, QbeVal callee, size_t nargs,
                 const QbeVal *args, int variadic, size_t named_args) {
  QbeFunc *g = NULL;
  QbeInstr *i;
  size_t k;
  const char *cname = NULL;
  if (func_check(m, f) != 0)
    return -1;
  if (callee.kind != QBE_VAL_TEMP && callee.kind != QBE_VAL_GLOBAL)
    return fail(m, "call callee must be a function name or pointer");
  if (callee.kind == QBE_VAL_GLOBAL) {
    if (!name_ok(callee.name))
      return fail(m, "invalid callee name '$%s'",
                  callee.name ? callee.name : "");
    cname = callee.name;
  } else if (val_check(m, f, callee, NULL, 0, "call callee") != 0) {
    return -1;
  }
  if (variadic && named_args > nargs)
    return fail(m, "variadic call named argument count exceeds argument count");
  if (rtype != NULL) {
    if (res == NULL)
      return fail(m, "call has a result type but no result temp");
    if (!is_base(rtype))
      return fail(m, "call result must have a base type");
  } else if (res != NULL) {
    return fail(m, "call result %%%s without a result type", res);
  }
  if (cname != NULL)
    g = find_func(m, cname);
  if (g != NULL) {
    if (g->ret != rtype) {
      if (g->ret == NULL)
        return fail(m, "function $%s returns no value", cname);
      if (rtype == NULL)
        return fail(m, "function $%s returns a value", cname);
      return fail(m, "call result type mismatch for $%s", cname);
    }
    if (g->variadic) {
      if (nargs < g->nparams || named_args != g->nparams)
        return fail(m, "function $%s expects at least %d named arguments",
                    cname, (int)g->nparams);
    } else if (nargs != g->nparams || named_args != nargs) {
      return fail(m, "function $%s expects %d arguments, got %d", cname,
                  (int)g->nparams, (int)nargs);
    }
  }
  for (k = 0; k < nargs; k++) {
    if (val_check(m, f, args[k], NULL, 1, "call argument") != 0)
      return -1;
    if (g != NULL && k < g->nparams && args[k].type != g->params[k].type)
      return fail(m, "argument %d of $%s has type %c, expected %c",
                  (int)(k + 1), cname, kind_char(args[k].type->kind),
                  kind_char(g->params[k].type->kind));
  }
  if (rtype != NULL && define_temp(m, f, res, rtype) != 0)
    return -1;
  i = instr_new(m, f, QBE_I_CALL);
  if (i == NULL)
    return -1;
  i->indirect = callee.kind != QBE_VAL_GLOBAL;
  if (cname != NULL)
    i->callee = xstrdup(cname);
  else
    i->callee_val = dupval(callee);
  i->variadic = variadic ? 1 : 0;
  i->named_args = named_args;
  if (rtype != NULL)
    i->res = mkres(res, rtype);
  i->nargs = nargs;
  if (nargs > 0) {
    i->args = malloc(nargs * sizeof *i->args);
    if (!i->args)
      return fail(m, "out of memory");
    for (k = 0; k < nargs; k++)
      i->args[k] = dupval(args[k]);
  }
  return 0;
}

int qbe_conv(QbeModule *m, QbeFunc *f, QbeConv op, const QbeType *rtype,
             const char *res, QbeVal a) {
  QbeInstr *i;
  const QbeType *at;
  int ok = 0;
  if (func_check(m, f) != 0)
    return -1;
  if ((unsigned)op > QBE_ULTOF)
    return fail(m, "invalid conversion opcode");
  switch (op) {
  case QBE_EXTS:
    at = base(QBE_S);
    ok = rtype == base(QBE_D);
    break;
  case QBE_TRUNCD:
    at = base(QBE_D);
    ok = rtype == base(QBE_S);
    break;
  case QBE_STOSI:
  case QBE_STOUI:
    at = base(QBE_S);
    ok = rtype == base(QBE_W) || rtype == base(QBE_L);
    break;
  case QBE_DTOSI:
  case QBE_DTOUI:
    at = base(QBE_D);
    ok = rtype == base(QBE_W) || rtype == base(QBE_L);
    break;
  case QBE_SWTOF:
  case QBE_UWTOF:
    at = base(QBE_W);
    ok = rtype == base(QBE_S) || rtype == base(QBE_D);
    break;
  default:
    at = base(QBE_L);
    ok = rtype == base(QBE_S) || rtype == base(QBE_D);
    break;
  }
  if (!ok)
    return fail(m, "%s has incompatible operand and result types",
                conv_names[op]);
  if (val_check(m, f, a, at, 0, conv_names[op]) != 0)
    return -1;
  if (define_temp(m, f, res, rtype) != 0)
    return -1;
  i = instr_new(m, f, QBE_I_CONV);
  if (i == NULL)
    return -1;
  i->op = op;
  i->res = mkres(res, rtype);
  i->a = dupval(a);
  return 0;
}

int qbe_call(QbeModule *m, QbeFunc *f, const QbeType *rtype, const char *res,
             const char *callee, size_t nargs, const QbeVal *args) {
  return qbe_call_val(m, f, rtype, res, qbe_global(callee), nargs, args, 0,
                      nargs);
}

int qbe_vastart(QbeModule *m, QbeFunc *f, QbeVal addr) {
  QbeInstr *i;
  if (func_check(m, f) != 0)
    return -1;
  if (val_check(m, f, addr, NULL, 0, "vastart") != 0)
    return -1;
  i = instr_new(m, f, QBE_I_VASTART);
  if (i == NULL)
    return -1;
  i->a = dupval(addr);
  return 0;
}

int qbe_vaarg(QbeModule *m, QbeFunc *f, const QbeType *type, const char *res,
              QbeVal addr) {
  QbeInstr *i;
  if (func_check(m, f) != 0)
    return -1;
  if (type == NULL || !is_base(type))
    return fail(m, "vaarg result must have a base type");
  if (val_check(m, f, addr, NULL, 0, "vaarg") != 0)
    return -1;
  if (define_temp(m, f, res, type) != 0)
    return -1;
  i = instr_new(m, f, QBE_I_VAARG);
  if (i == NULL)
    return -1;
  i->res = mkres(res, type);
  i->a = dupval(addr);
  return 0;
}

int qbe_phi(QbeModule *m, QbeFunc *f, const QbeType *type, const char *res,
            size_t nargs, const QbePhiArg *args) {
  QbeBlock *b;
  QbeInstr *i;
  size_t k, j;
  if (func_check(m, f) != 0)
    return -1;
  if (!is_base(type))
    return fail(m, "phi result must have a base type");
  if (nargs < 1)
    return fail(m, "phi requires at least one argument");
  b = cur_block(m, f);
  if (b == NULL)
    return -1;
  for (k = 0; k < b->ninstrs; k++)
    if (b->instrs[k].kind != QBE_I_PHI)
      return fail(m, "phi must be at the top of block @%s", b->name);
  for (k = 0; k < nargs; k++) {
    QbeVal v = args[k].val;
    if (!name_ok(args[k].label))
      return fail(m, "invalid block name in phi");
    if (v.kind == QBE_VAL_TEMP) {
      QbeTemp *t;
      if (!name_ok(v.name))
        return fail(m, "invalid temp name in phi");
      if (v.type != type)
        return fail(m, "phi argument %%%s must have type %c", v.name,
                    kind_char(type->kind));
      t = find_temp(f, v.name);
      if (t == NULL) {
        /* forward reference: a pred block defining it later */
        if (add_temp(m, f, type, v.name) != 0)
          return -1;
      } else if (t->type != type) {
        return fail(m, "phi argument %%%s was declared with type %c", v.name,
                    kind_char(t->type->kind));
      }
    } else if (v.kind == QBE_VAL_IMM) {
      if (v.type != type)
        return fail(m, "phi immediate must match the phi type");
      if (v.type == base(QBE_W) &&
          (v.imm < INT32_MIN || v.imm > (int64_t)UINT32_MAX))
        return fail(m, "immediate %lld out of range for w in phi",
                    (long long)v.imm);
    } else {
      return fail(m, "globals are not allowed in phi");
    }
  }
  if (define_temp(m, f, res, type) != 0)
    return -1;
  i = instr_new(m, f, QBE_I_PHI);
  if (i == NULL)
    return -1;
  i->res = mkres(res, type);
  i->nphi = nargs;
  i->phi = malloc(nargs * sizeof *i->phi);
  for (j = 0; j < nargs; j++) {
    i->phi[j].label = xstrdup(args[j].label);
    i->phi[j].val = dupval(args[j].val);
  }
  return 0;
}

int qbe_jmp(QbeModule *m, QbeFunc *f, const char *label) {
  QbeInstr *i;
  QbeBlock *b;
  if (func_check(m, f) != 0)
    return -1;
  if (!name_ok(label))
    return fail(m, "invalid block name '@%s'", label ? label : "");
  i = instr_new(m, f, QBE_I_JMP);
  if (i == NULL)
    return -1;
  i->label = xstrdup(label);
  b = f->blocks[f->nblocks - 1];
  b->terminated = 1;
  return 0;
}

int qbe_jnz(QbeModule *m, QbeFunc *f, QbeVal cond, const char *if_true,
            const char *if_false) {
  QbeInstr *i;
  QbeBlock *b;
  if (func_check(m, f) != 0)
    return -1;
  if (cond.type != base(QBE_W) && cond.type != base(QBE_L))
    return fail(m, "jnz condition must be w or l");
  if (!name_ok(if_true))
    return fail(m, "invalid block name '@%s'", if_true ? if_true : "");
  if (!name_ok(if_false))
    return fail(m, "invalid block name '@%s'", if_false ? if_false : "");
  if (val_check(m, f, cond, NULL, 0, "jnz") != 0)
    return -1;
  i = instr_new(m, f, QBE_I_JNZ);
  if (i == NULL)
    return -1;
  i->a = dupval(cond);
  i->tlabel = xstrdup(if_true);
  i->flabel = xstrdup(if_false);
  b = f->blocks[f->nblocks - 1];
  b->terminated = 1;
  return 0;
}

int qbe_ret(QbeModule *m, QbeFunc *f) {
  QbeInstr *i;
  QbeBlock *b;
  if (func_check(m, f) != 0)
    return -1;
  if (f->ret != NULL)
    return fail(m, "function $%s must return a value", f->name);
  i = instr_new(m, f, QBE_I_RET);
  if (i == NULL)
    return -1;
  b = f->blocks[f->nblocks - 1];
  b->terminated = 1;
  return 0;
}

int qbe_ret_val(QbeModule *m, QbeFunc *f, QbeVal v) {
  QbeInstr *i;
  QbeBlock *b;
  if (func_check(m, f) != 0)
    return -1;
  if (f->ret == NULL)
    return fail(m, "function $%s returns no value", f->name);
  if (v.type != f->ret)
    return fail(m, "return value of $%s must have type %c", f->name,
                kind_char(f->ret->kind));
  if (val_check(m, f, v, f->ret, 1, "ret") != 0)
    return -1;
  i = instr_new(m, f, QBE_I_RET);
  if (i == NULL)
    return -1;
  i->has_val = 1;
  i->retval = dupval(v);
  b = f->blocks[f->nblocks - 1];
  b->terminated = 1;
  return 0;
}

int qbe_hlt(QbeModule *m, QbeFunc *f) {
  QbeInstr *i;
  QbeBlock *b;
  if (func_check(m, f) != 0)
    return -1;
  i = instr_new(m, f, QBE_I_HLT);
  if (i == NULL)
    return -1;
  b = f->blocks[f->nblocks - 1];
  b->terminated = 1;
  return 0;
}

/* ------------------------------------------------------------------ */
/* printing                                                            */

static void print_type(FILE *out, const QbeType *t) {
  if (is_base(t))
    fputc(kind_char(t->kind), out);
  else
    fprintf(out, ":%s", t->name);
}

static void print_val(FILE *out, QbeVal v) {
  switch (v.kind) {
  case QBE_VAL_TEMP:
    fprintf(out, "%%%s", v.name);
    break;
  case QBE_VAL_IMM:
    fprintf(out, "%lld", (long long)v.imm);
    break;
  case QBE_VAL_GLOBAL:
    if (v.tls)
      fputs("thread ", out);
    fprintf(out, "$%s", v.name);
    break;
  }
}

static void print_str_item(FILE *out, const char *s, size_t len) {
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

static void print_typedef(FILE *out, QbeType *t) {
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

static void print_datadef(FILE *out, QbeData *d) {
  size_t j;
  if (d->export_)
    fputs("export ", out);
  if (d->thread_)
    fputs("thread ", out);
  fprintf(out, "data $%s =", d->name);
  if (d->align != 0)
    fprintf(out, " align %d", d->align);
  if (d->nitems == 0) {
    fputs(" { }\n", out);
    return;
  }
  fputs(" {\n", out);
  for (j = 0; j < d->nitems; j++) {
    QbeItem *it = &d->items[j];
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
    case QBE_ITEM_B:
      fprintf(out, "b %lld,\n", (long long)it->num);
      break;
    case QBE_ITEM_SYM:
      fprintf(out, "l $%s", it->str);
      if (it->num > 0)
        fprintf(out, "+%lld", (long long)it->num);
      else if (it->num < 0)
        fprintf(out, "%lld", (long long)it->num);
      fputs(",\n", out);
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

static void print_instr(FILE *out, QbeInstr *i) {
  size_t k;
  fputc('\t', out);
  switch (i->kind) {
  case QBE_I_BINOP:
  case QBE_I_CMP: {
    const char *nm =
        i->kind == QBE_I_BINOP ? op_names[i->op] : cmp_names[i->op];
    fprintf(out, "%%%s =%c %s", i->res.name, kind_char(i->res.type->kind), nm);
    /* Comparisons carry the operand type as a suffix (csltw, ceql). */
    if (i->kind == QBE_I_CMP)
      fputc(kind_char(i->a.type->kind), out);
    fputc(' ', out);
    print_val(out, i->a);
    fputs(", ", out);
    print_val(out, i->b);
    break;
  }
  case QBE_I_COPY:
    fprintf(out, "%%%s =%c copy ", i->res.name, kind_char(i->res.type->kind));
    print_val(out, i->a);
    break;
  case QBE_I_NEG:
    fprintf(out, "%%%s =%c neg ", i->res.name, kind_char(i->res.type->kind));
    print_val(out, i->a);
    break;
  case QBE_I_LOAD:
    fprintf(out, "%%%s =%c %s ", i->res.name, kind_char(i->res.type->kind),
            load_names[i->op]);
    print_val(out, i->a);
    break;
  case QBE_I_STORE:
    fprintf(out, "%s ", store_names[i->op]);
    print_val(out, i->a);
    fputs(", ", out);
    print_val(out, i->b);
    break;
  case QBE_I_ALLOC:
    fprintf(out, "%%%s =l %s ", i->res.name, alloc_names[i->op]);
    print_val(out, i->a);
    break;
  case QBE_I_EXT:
    fprintf(out, "%%%s =l %s ", i->res.name, ext_names[i->op]);
    print_val(out, i->a);
    break;
  case QBE_I_CONV:
    fprintf(out, "%%%s =%c %s ", i->res.name, kind_char(i->res.type->kind),
            conv_names[i->op]);
    print_val(out, i->a);
    break;
  case QBE_I_CALL: {
    int first = 1;
    if (i->res.name != NULL) {
      fprintf(out, "%%%s =%c ", i->res.name, kind_char(i->res.type->kind));
    }
    fputs("call ", out);
    if (i->indirect) {
      print_val(out, i->callee_val);
    } else {
      fprintf(out, "$%s", i->callee);
    }
    fputc('(', out);
    for (k = 0; k < i->nargs; k++) {
      if (i->variadic && k == i->named_args) {
        if (!first)
          fputs(", ", out);
        fputs("...", out);
        first = 0;
      }
      if (!first)
        fputs(", ", out);
      fputc(kind_char(i->args[k].type->kind), out);
      fputc(' ', out);
      print_val(out, i->args[k]);
      first = 0;
    }
    if (i->variadic && i->named_args == i->nargs) {
      if (!first)
        fputs(", ", out);
      fputs("...", out);
    }
    fputc(')', out);
    break;
  }
  case QBE_I_VASTART:
    fputs("vastart ", out);
    print_val(out, i->a);
    break;
  case QBE_I_VAARG:
    fprintf(out, "%%%s =%c vaarg ", i->res.name, kind_char(i->res.type->kind));
    print_val(out, i->a);
    break;
  case QBE_I_PHI:
    fprintf(out, "%%%s =%c phi ", i->res.name, kind_char(i->res.type->kind));
    for (k = 0; k < i->nphi; k++) {
      if (k > 0)
        fputs(", ", out);
      fprintf(out, "@%s ", i->phi[k].label);
      print_val(out, i->phi[k].val);
    }
    break;
  case QBE_I_JMP:
    fprintf(out, "jmp @%s", i->label);
    break;
  case QBE_I_JNZ:
    fputs("jnz ", out);
    print_val(out, i->a);
    fprintf(out, ", @%s, @%s", i->tlabel, i->flabel);
    break;
  case QBE_I_RET:
    if (i->has_val) {
      fputs("ret ", out);
      print_val(out, i->retval);
    } else {
      fputs("ret", out);
    }
    break;
  case QBE_I_HLT:
    fputs("hlt", out);
    break;
  }
  fputc('\n', out);
}

static int is_terminator(QbeInstr *i) {
  return i->kind == QBE_I_JMP || i->kind == QBE_I_JNZ || i->kind == QBE_I_RET ||
         i->kind == QBE_I_HLT;
}

static int check_label(QbeModule *m, QbeFunc *f, const char *label) {
  if (find_block(f, label) == NULL) {
    fail(m, "unknown block @%s in function $%s", label, f->name);
    return -1;
  }
  return 0;
}

static int validate_func(QbeModule *m, QbeFunc *f) {
  size_t j, k, p;
  if (f->nblocks == 0)
    return fail(m, "function $%s has no blocks", f->name);
  for (j = 0; j < f->nblocks; j++) {
    QbeBlock *b = f->blocks[j];
    if (b->ninstrs == 0 || !is_terminator(&b->instrs[b->ninstrs - 1]))
      return fail(m, "block @%s in $%s is not terminated", b->name, f->name);
    for (k = 0; k < b->ninstrs; k++) {
      QbeInstr *i = &b->instrs[k];
      switch (i->kind) {
      case QBE_I_JMP:
        if (check_label(m, f, i->label) != 0)
          return -1;
        break;
      case QBE_I_JNZ:
        if (check_label(m, f, i->tlabel) != 0)
          return -1;
        if (check_label(m, f, i->flabel) != 0)
          return -1;
        break;
      case QBE_I_PHI:
        for (p = 0; p < i->nphi; p++)
          if (check_label(m, f, i->phi[p].label) != 0)
            return -1;
        break;
      default:
        break;
      }
    }
  }
  return 0;
}

static void print_func(FILE *out, QbeFunc *f) {
  size_t j, k;
  if (f->export_)
    fputs("export ", out);
  fputs("function ", out);
  if (f->ret != NULL) {
    print_type(out, f->ret);
    fputc(' ', out);
  }
  fprintf(out, "$%s(", f->name);
  for (j = 0; j < f->nparams; j++) {
    if (j > 0)
      fputs(", ", out);
    print_type(out, f->params[j].type);
    fprintf(out, " %%%s", f->params[j].name);
  }
  if (f->variadic) {
    if (f->nparams > 0)
      fputs(", ", out);
    fputs("...", out);
  }
  fputs(") {\n", out);
  for (j = 0; j < f->nblocks; j++) {
    QbeBlock *b = f->blocks[j];
    fprintf(out, "@%s\n", b->name);
    for (k = 0; k < b->ninstrs; k++)
      print_instr(out, &b->instrs[k]);
  }
  fputs("}\n", out);
}

int qbe_print(QbeModule *m, FILE *out) {
  size_t i;
  if (m == NULL)
    return -1;
  if (m->failed)
    return -1;
  for (i = 0; i < m->nfuncs; i++)
    if (validate_func(m, m->funcs[i]) != 0)
      return -1;
  for (i = 0; i < m->ntypes; i++) {
    print_typedef(out, m->types[i]);
    fputc('\n', out);
  }
  for (i = 0; i < m->ndatas; i++) {
    print_datadef(out, m->datas[i]);
    fputc('\n', out);
  }
  for (i = 0; i < m->nfuncs; i++) {
    print_func(out, m->funcs[i]);
    fputc('\n', out);
  }
  return 0;
}
