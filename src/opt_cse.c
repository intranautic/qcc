#include "qcc/optimize.h"

#include "qcc/alloc.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Local CSE table entry. The key is normalized only on insertion/lookup;
 * the canonical instruction keeps its original operand order. */
typedef struct {
  int used;
  IrOp op;
  IrType dest_type;
  IrValue a, b;
  IrValue canonical;
} CseEntry;

static int cse_value_equal(IrValue a, IrValue b) {
  if (a.type != b.type)
    return 0;
  if (a.temp || b.temp)
    return a.temp == b.temp;
  if (a.global || b.global)
    return a.global && b.global && a.tls == b.tls &&
           strcmp(a.global, b.global) == 0;
  return a.imm == b.imm;
}

static unsigned cse_value_kind(IrValue v) {
  if (v.temp)
    return 0;
  if (v.global)
    return 1;
  return 2;
}

static int cse_value_cmp(IrValue a, IrValue b) {
  unsigned ka, kb;
  if (a.type != b.type)
    return a.type < b.type ? -1 : 1;
  ka = cse_value_kind(a);
  kb = cse_value_kind(b);
  if (ka != kb)
    return ka < kb ? -1 : 1;
  if (ka == 0) {
    uintptr_t pa = (uintptr_t)a.temp;
    uintptr_t pb = (uintptr_t)b.temp;
    return pa < pb ? -1 : pa > pb ? 1 : 0;
  }
  if (ka == 1) {
    int c;
    if (a.tls != b.tls)
      return a.tls < b.tls ? -1 : 1;
    c = strcmp(a.global, b.global);
    return c < 0 ? -1 : c > 0 ? 1 : 0;
  }
  return a.imm < b.imm ? -1 : a.imm > b.imm ? 1 : 0;
}

static uint64_t cse_hash_mix(uint64_t h, uint64_t x) {
  h ^= x + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
  return h;
}

static uint64_t cse_hash_value(uint64_t h, IrValue v) {
  unsigned kind = cse_value_kind(v);
  h = cse_hash_mix(h, (uint64_t)(int)v.type);
  h = cse_hash_mix(h, (uint64_t)kind);
  if (kind == 0)
    return cse_hash_mix(h, (uint64_t)(uintptr_t)v.temp);
  if (kind == 1) {
    const unsigned char *p = (const unsigned char *)v.global;
    h = cse_hash_mix(h, (uint64_t)(unsigned)v.tls);
    while (*p)
      h = cse_hash_mix(h, (uint64_t)*p++);
    return h;
  }
  return cse_hash_mix(h, (uint64_t)v.imm);
}

/* The eligible range IR_COPY..IR_I2FUI contains only pure arithmetic,
 * bitwise, shift, comparison and conversion ops. */
static int cse_eligible(const IrInst *i) {
  return i->op >= IR_COPY && i->op <= IR_I2FUI && i->dest.temp &&
         ir_temp_type(i->dest.temp) == i->dest.type;
}

static int cse_commutative(IrOp op) {
  return op == IR_ADD || op == IR_MUL || op == IR_AND || op == IR_OR ||
         op == IR_XOR || op == IR_EQ || op == IR_NE;
}

static void cse_make_key(const IrInst *i, IrOp *op, IrType *dest_type,
                         IrValue *a, IrValue *b) {
  *op = i->op;
  *dest_type = i->dest.type;
  *a = i->a;
  *b = i->b;
  if (cse_commutative(i->op) && cse_value_cmp(*a, *b) > 0) {
    IrValue tmp = *a;
    *a = *b;
    *b = tmp;
  }
}

static CseEntry *cse_lookup(CseEntry *entries, size_t cap, IrOp op,
                            IrType dest_type, IrValue a, IrValue b) {
  uint64_t h = 0x9e3779b97f4a7c15ull;
  size_t idx;
  h = cse_hash_mix(h, (uint64_t)(int)op);
  h = cse_hash_mix(h, (uint64_t)(int)dest_type);
  h = cse_hash_value(h, a);
  h = cse_hash_value(h, b);
  idx = (size_t)h & (cap - 1);
  for (;;) {
    CseEntry *e = &entries[idx];
    if (!e->used)
      return e;
    if (e->op == op && e->dest_type == dest_type && cse_value_equal(e->a, a) &&
        cse_value_equal(e->b, b))
      return e;
    idx = (idx + 1) & (cap - 1);
  }
}

static int cse_block(IrFunction *f, IrBlock *b, CseEntry *entries, size_t cap,
                     size_t *eliminated) {
  size_t limit = b->inst_count + 1;
  for (size_t round = 0; round < limit; round++) {
    int round_changed = 0;
    IrInst *i;
    memset(entries, 0, cap * sizeof(*entries));
    i = b->first;
    while (i) {
      IrInst *next = ir_inst_successor(i);
      if (cse_eligible(i) && ir_temp_owner(i->dest.temp) == f) {
        IrOp op;
        IrType dest_type;
        IrValue a, bval;
        CseEntry *e;
        cse_make_key(i, &op, &dest_type, &a, &bval);
        e = cse_lookup(entries, cap, op, dest_type, a, bval);
        if (!e->used) {
          e->used = 1;
          e->op = op;
          e->dest_type = dest_type;
          e->a = a;
          e->b = bval;
          e->canonical = i->dest;
        } else if (e->canonical.temp && e->canonical.temp != i->dest.temp) {
          if (ir_replace_uses(f, i->dest.temp, e->canonical) != 0 ||
              ir_erase_inst(b, i) != 0)
            return -1;
          (*eliminated)++;
          round_changed = 1;
        }
      }
      i = next;
    }
    if (!round_changed)
      return 0;
  }
  return -1;
}

int opt_pass_cse_func(PassContext *ctx, IrFunction *f) {
  CseEntry *entries;
  size_t max_inst = 0, need, cap = 1, eliminated = 0;
  if (!ctx || !f)
    return -1;
  for (IrBlock *b = f->first; b; b = ir_block_successor(b))
    if (b->inst_count > max_inst)
      max_inst = b->inst_count;
  if (!max_inst)
    return 0;
  if (qcc_size_mul(max_inst, 2, &need) != 0 ||
      qcc_size_add(need, 1, &need) != 0)
    return -1;
  while (cap < need) {
    if (cap > SIZE_MAX / 2)
      return -1;
    cap <<= 1;
  }
  entries = qcc_calloc_array(cap, sizeof(*entries));
  if (!entries)
    return -1;
  for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
    if (cse_block(f, b, entries, cap, &eliminated) != 0) {
      free(entries);
      return -1;
    }
  }
  free(entries);
  if (!eliminated)
    return 0;
  pass_context_set_changed(ctx, 1);
  IR_TRACE(ctx, "cse: eliminated %zu instructions in %s", eliminated, f->name);
  return 1;
}

int opt_pass_cse(IrModule *m) {
  PassContext *ctx;
  int any_changed = 0;
  if (!m)
    return -1;
  ctx = pass_context_new(m);
  if (!ctx)
    return -1;
  IR_FOREACH_FUNCTION(m, f) {
    pass_context_set_function(ctx, f);
    int r = opt_pass_cse_func(ctx, f);
    if (r < 0) {
      pass_context_free(ctx);
      return -1;
    }
    if (r > 0)
      any_changed = 1;
  }
  pass_context_free(ctx);
  return any_changed;
}
