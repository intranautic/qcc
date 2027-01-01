#include "qcc/optimize.h"

#include "qcc/llir.h"

#include <stdint.h>

/* Strength reduction for integer IR_W / IR_L binary ops. */

typedef struct StrengthPlan {
  IrOp op;
  IrValue a;
  IrValue b;
} StrengthPlan;

static int is_int_imm(IrValue v, IrType type) {
  return !v.temp && !v.global && v.type == type;
}

/* Positive power of two greater than one, normalized to the value width.
 * IR_W immediates are truncated to int32 first so 0x80000000 is negative. */
static int positive_pow2_gt1(IrType type, int64_t raw, unsigned *shift) {
  uint64_t v;
  if (type == IR_W) {
    int32_t w = (int32_t)(uint32_t)raw;
    if (w <= 1)
      return 0;
    v = (uint32_t)w;
  } else {
    if (raw <= 1)
      return 0;
    v = (uint64_t)raw;
  }
  if ((v & (v - 1)) != 0)
    return 0;
  unsigned sh = 0;
  while (v > 1) {
    v >>= 1;
    sh++;
  }
  *shift = sh;
  return 1;
}

static int strength_plan(const IrInst *in, StrengthPlan *out) {
  IrType type = in->dest.type;
  unsigned sh;

  if (!in->dest.temp || (type != IR_W && type != IR_L))
    return 0;
  if (in->a.type != type || in->b.type != type)
    return 0;

  switch (in->op) {
  case IR_MUL: {
    IrValue src;
    if (is_int_imm(in->b, type) && !is_int_imm(in->a, type) &&
        positive_pow2_gt1(type, in->b.imm, &sh)) {
      src = in->a;
    } else if (is_int_imm(in->a, type) && !is_int_imm(in->b, type) &&
               positive_pow2_gt1(type, in->a.imm, &sh)) {
      src = in->b;
    } else {
      return 0;
    }
    out->op = IR_SHL;
    out->a = src;
    out->b = ir_imm(type, (int64_t)sh);
    return out->b.type != IR_INVALID;
  }
  case IR_UDIV:
    if (!is_int_imm(in->b, type) || !positive_pow2_gt1(type, in->b.imm, &sh))
      return 0;
    out->op = IR_SHR;
    out->a = in->a;
    out->b = ir_imm(type, (int64_t)sh);
    return out->b.type != IR_INVALID;
  case IR_UREM:
    if (!is_int_imm(in->b, type) || !positive_pow2_gt1(type, in->b.imm, &sh))
      return 0;
    out->op = IR_AND;
    out->a = in->a;
    out->b = ir_imm(type, (int64_t)(((uint64_t)1 << sh) - 1));
    return out->b.type != IR_INVALID;
  default:
    return 0;
  }
}

static int match_strength(IrInst *in, void *data) {
  return strength_plan(in, (StrengthPlan *)data);
}

static int apply_strength(IrBlock *b, IrInst *in, void *data) {
  const StrengthPlan *plan = data;
  (void)b;
  in->op = plan->op;
  in->a = plan->a;
  in->b = plan->b;
  return 0;
}

int opt_pass_strength_reduce_func(PassContext *ctx, IrFunction *f) {
  if (!ctx || !f)
    return -1;
  size_t count = 0;
  IR_FOREACH_BLOCK(f, b) {
    StrengthPlan plan;
    int n = ir_rewrite_insts(b, match_strength, apply_strength, &plan);
    if (n < 0)
      return -1;
    count += (size_t)n;
  }
  if (count) {
    pass_context_set_changed(ctx, 1);
    IR_TRACE(ctx, "strength-reduce: rewrote %zu instructions in %s", count,
             f->name);
  }
  return count != 0;
}

int opt_pass_strength_reduce(IrModule *m) {
  if (!m)
    return -1;
  PassContext *ctx = pass_context_new(m);
  if (!ctx)
    return -1;
  int any_changed = 0;
  IR_FOREACH_FUNCTION(m, f) {
    pass_context_set_function(ctx, f);
    int r = opt_pass_strength_reduce_func(ctx, f);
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
