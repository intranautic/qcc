#include "qcc/cfg.h"
#include "qcc/optimize.h"
#include "qcc/ssa.h"

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int opt_pass_strength_reduce_func(PassContext *ctx, IrFunction *f);
int opt_pass_strength_reduce(IrModule *m);

static IrInst *inst_at(IrBlock *b, size_t n) {
  IrInst *i = b->first;
  while (i && n--)
    i = ir_inst_successor(i);
  return i;
}

static void test_mul_pow2_both_positions(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "mul_pow2", IR_W);
  IrBlock *b = ir_block(f, "entry");
  IrValue x, d2 = ir_temp(f, IR_W), r2 = ir_temp(f, IR_W);
  IrValue d8 = ir_temp(f, IR_W), r8 = ir_temp(f, IR_W);
  IrValue d64 = ir_temp(f, IR_W), r64 = ir_temp(f, IR_W);
  assert(ir_param(f, "x", IR_W, &x) == 0);
  assert(ir_append(b, IR_MUL, d2, x, ir_imm(IR_W, 2)) == 0);
  assert(ir_append(b, IR_MUL, r2, ir_imm(IR_W, 2), x) == 0);
  assert(ir_append(b, IR_MUL, d8, x, ir_imm(IR_W, 8)) == 0);
  assert(ir_append(b, IR_MUL, r8, ir_imm(IR_W, 8), x) == 0);
  assert(ir_append(b, IR_MUL, d64, x, ir_imm(IR_W, 64)) == 0);
  assert(ir_append(b, IR_MUL, r64, ir_imm(IR_W, 64), x) == 0);
  assert(ir_ret(b, d64) == 0);

  PassContext *ctx = pass_context_new(m);
  pass_context_set_function(ctx, f);
  uint64_t before = f->version;
  assert(opt_pass_strength_reduce_func(ctx, f) == 1);
  assert(pass_context_changed(ctx));
  assert(f->version > before);
  assert(ir_verify_function(f) == 0);
  assert(ssa_verify(m) == 0);

  const int shifts[] = {1, 1, 3, 3, 6, 6};
  const IrTemp *dests[] = {d2.temp, r2.temp,  d8.temp,
                           r8.temp, d64.temp, r64.temp};
  for (size_t k = 0; k < 6; k++) {
    IrInst *i = inst_at(b, k);
    assert(i && i->op == IR_SHL);
    assert(i->dest.temp == dests[k]);
    assert(i->dest.type == IR_W);
    assert(i->a.temp == x.temp && i->a.type == IR_W);
    assert(!i->b.temp && !i->b.global && i->b.type == IR_W);
    assert(i->b.imm == shifts[k]);
  }

  pass_context_set_changed(ctx, 0);
  uint64_t after = f->version;
  assert(opt_pass_strength_reduce_func(ctx, f) == 0);
  assert(!pass_context_changed(ctx));
  assert(f->version == after);
  pass_context_free(ctx);
  ir_module_destroy(m);
}

static void test_unchanged_cases(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "unchanged", IR_W);
  IrBlock *b = ir_block(f, "entry");
  IrValue x, y = ir_temp(f, IR_W);
  assert(ir_param(f, "x", IR_W, &x) == 0);
  assert(ir_param(f, "y", IR_W, &y) == 0);
  IrInst *instrs[10];
  size_t n = 0;

  /* MUL by non-power-of-two, negative, zero, one, and variable. */
  instrs[n] = NULL;
  assert(ir_append(b, IR_MUL, ir_temp(f, IR_W), x, ir_imm(IR_W, 3)) == 0);
  instrs[n++] = b->last;
  assert(ir_append(b, IR_MUL, ir_temp(f, IR_W), x, ir_imm(IR_W, -8)) == 0);
  instrs[n++] = b->last;
  assert(ir_append(b, IR_MUL, ir_temp(f, IR_W), x, ir_imm(IR_W, 0)) == 0);
  instrs[n++] = b->last;
  assert(ir_append(b, IR_MUL, ir_temp(f, IR_W), x, ir_imm(IR_W, 1)) == 0);
  instrs[n++] = b->last;
  assert(ir_append(b, IR_MUL, ir_temp(f, IR_W), x, y) == 0);
  instrs[n++] = b->last;

  /* Signed DIV/REM by power-of-two stay unchanged. */
  assert(ir_append(b, IR_DIV, ir_temp(f, IR_W), x, ir_imm(IR_W, 8)) == 0);
  instrs[n++] = b->last;
  assert(ir_append(b, IR_REM, ir_temp(f, IR_W), x, ir_imm(IR_W, 8)) == 0);
  instrs[n++] = b->last;

  /* Unsigned ops with non-power-of-two / negative / variable divisors. */
  assert(ir_append(b, IR_UDIV, ir_temp(f, IR_W), x, ir_imm(IR_W, 3)) == 0);
  instrs[n++] = b->last;
  assert(ir_append(b, IR_UREM, ir_temp(f, IR_W), x, ir_imm(IR_W, -8)) == 0);
  instrs[n++] = b->last;
  assert(ir_append(b, IR_UREM, ir_temp(f, IR_W), x, y) == 0);
  instrs[n++] = b->last;

  assert(ir_ret(b, x) == 0);

  uint64_t before = f->version;
  assert(opt_pass_strength_reduce(m) == 0);
  assert(f->version == before);
  assert(ir_verify_function(f) == 0);
  for (size_t k = 0; k < n; k++)
    assert(inst_at(b, k) == instrs[k]);
  ir_module_destroy(m);
}

static void test_udiv_urem(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "divrem", IR_W);
  IrBlock *b = ir_block(f, "entry");
  IrValue x, q = ir_temp(f, IR_W), r = ir_temp(f, IR_W);
  assert(ir_param(f, "x", IR_W, &x) == 0);
  assert(ir_append(b, IR_UDIV, q, x, ir_imm(IR_W, 4)) == 0);
  assert(ir_append(b, IR_UREM, r, x, ir_imm(IR_W, 8)) == 0);
  assert(ir_ret(b, r) == 0);

  assert(opt_pass_strength_reduce(m) == 1);
  assert(ir_verify_function(f) == 0);
  assert(ssa_verify(m) == 0);

  IrInst *udiv = inst_at(b, 0);
  assert(udiv && udiv->op == IR_SHR);
  assert(udiv->dest.temp == q.temp && udiv->a.temp == x.temp);
  assert(!udiv->b.temp && udiv->b.type == IR_W && udiv->b.imm == 2);

  IrInst *urem = inst_at(b, 1);
  assert(urem && urem->op == IR_AND);
  assert(urem->dest.temp == r.temp && urem->a.temp == x.temp);
  assert(!urem->b.temp && urem->b.type == IR_W && urem->b.imm == 7);

  assert(opt_pass_strength_reduce(m) == 0);
  ir_module_destroy(m);
}

static void test_width_handling(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "widths", IR_L);
  IrBlock *b = ir_block(f, "entry");
  IrValue xw, xl;
  assert(ir_param(f, "xw", IR_W, &xw) == 0);
  assert(ir_param(f, "xl", IR_L, &xl) == 0);
  IrValue w_unused = ir_temp(f, IR_W), l_unused = ir_temp(f, IR_L);
  assert(w_unused.temp && l_unused.temp);

  /* IR_W 0x80000000 and -2147483648 normalize to negative: rejected. */
  assert(ir_append(b, IR_MUL, ir_temp(f, IR_W), xw,
                   ir_imm(IR_W, (int64_t)0x80000000LL)) == 0);
  assert(ir_append(b, IR_MUL, ir_temp(f, IR_W), xw,
                   ir_imm(IR_W, (int64_t)INT32_MIN)) == 0);
  /* IR_W 2^30 is the largest positive power of two: rewritten, shift 30. */
  assert(ir_append(b, IR_MUL, ir_temp(f, IR_W), xw,
                   ir_imm(IR_W, (int64_t)0x40000000LL)) == 0);
  /* IR_L large power of two is rewritten with an IR_L shift immediate. */
  assert(ir_append(b, IR_MUL, ir_temp(f, IR_L), xl,
                   ir_imm(IR_L, (int64_t)(1ULL << 40))) == 0);
  /* IR_L INT64_MIN is negative: rejected. */
  assert(ir_append(b, IR_MUL, ir_temp(f, IR_L), xl, ir_imm(IR_L, INT64_MIN)) ==
         0);
  /* IR_L UDIV/UREM with wide constants use IR_L immediates. */
  assert(ir_append(b, IR_UDIV, ir_temp(f, IR_L), xl,
                   ir_imm(IR_L, (int64_t)(1ULL << 40))) == 0);
  assert(ir_append(b, IR_UREM, ir_temp(f, IR_L), xl,
                   ir_imm(IR_L, (int64_t)(1ULL << 40))) == 0);
  assert(ir_ret(b, xl) == 0);

  assert(opt_pass_strength_reduce(m) == 1);
  assert(ir_verify_function(f) == 0);
  assert(ssa_verify(m) == 0);

  assert(inst_at(b, 0)->op == IR_MUL);
  assert(inst_at(b, 1)->op == IR_MUL);
  IrInst *wshl = inst_at(b, 2);
  assert(wshl->op == IR_SHL && wshl->b.type == IR_W && wshl->b.imm == 30);
  IrInst *lshl = inst_at(b, 3);
  assert(lshl->op == IR_SHL && lshl->b.type == IR_L && lshl->b.imm == 40);
  assert(inst_at(b, 4)->op == IR_MUL);
  IrInst *lshr = inst_at(b, 5);
  assert(lshr->op == IR_SHR && lshr->b.type == IR_L && lshr->b.imm == 40);
  IrInst *land = inst_at(b, 6);
  assert(land->op == IR_AND && land->b.type == IR_L);
  assert(land->b.imm == (int64_t)((1ULL << 40) - 1));

  /* %1 %1 IR_W normalization: raw 0x100000002 normalizes to 2. */
  m = ir_module_new();
  f = ir_function(m, "norm", IR_W);
  b = ir_block(f, "entry");
  assert(ir_param(f, "x", IR_W, &xw) == 0);
  assert(ir_append(b, IR_MUL, ir_temp(f, IR_W), xw,
                   ir_imm(IR_W, (int64_t)0x100000002LL)) == 0);
  assert(ir_ret(b, xw) == 0);
  assert(opt_pass_strength_reduce(m) == 1);
  assert(inst_at(b, 0)->op == IR_SHL && inst_at(b, 0)->b.imm == 1);
  assert(inst_at(b, 0)->b.type == IR_W);
  assert(ir_verify_function(f) == 0);
  ir_module_destroy(m);

  /* NULL arguments are errors. */
  assert(opt_pass_strength_reduce(NULL) == -1);
  assert(opt_pass_strength_reduce_func(NULL, NULL) == -1);
}

int main(void) {
  test_mul_pow2_both_positions();
  test_unchanged_cases();
  test_udiv_urem();
  test_width_handling();
  return 0;
}
