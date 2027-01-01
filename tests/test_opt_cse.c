#include "qcc/optimize.h"
#include "qcc/ssa.h"

#include <stdio.h>

int opt_pass_cse_func(PassContext *ctx, IrFunction *f);
int opt_pass_cse(IrModule *m);

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      return 1;                                                                \
    }                                                                          \
  } while (0)

static int test_duplicate_eliminated(void) {
  IrModule *m = ir_module_new();
  CHECK(m != NULL);
  IrFunction *f = ir_function(m, "dup", IR_W);
  IrBlock *b = ir_block(f, "entry");
  IrValue x, y;
  CHECK(ir_param(f, "x", IR_W, &x) == 0);
  CHECK(ir_param(f, "y", IR_W, &y) == 0);
  IrValue first = ir_temp(f, IR_W), dup = ir_temp(f, IR_W);
  IrValue use = ir_temp(f, IR_W);
  CHECK(ir_append(b, IR_ADD, first, x, y) == 0);
  CHECK(ir_append(b, IR_ADD, dup, x, y) == 0);
  CHECK(ir_append(b, IR_MUL, use, dup, ir_imm(IR_W, 3)) == 0);
  CHECK(ir_ret(b, use) == 0);
  CHECK(b->inst_count == 3);

  CHECK(opt_pass_cse(m) == 1);
  CHECK(b->inst_count == 2);
  CHECK(b->first->op == IR_ADD && b->first->dest.temp == first.temp);
  CHECK(b->first->a.temp == x.temp && b->first->b.temp == y.temp);
  IrInst *mul = ir_inst_successor(b->first);
  CHECK(mul != NULL && mul->op == IR_MUL);
  CHECK(mul->a.temp == first.temp && mul->b.imm == 3);
  CHECK(b->last == mul);
  CHECK(b->term == IR_RET && b->value.temp == use.temp);
  CHECK(ir_verify_function(f) == 0);
  CHECK(ssa_verify(m) == 0);
  CHECK(opt_pass_cse(m) == 0);
  CHECK(b->inst_count == 2);
  ir_module_destroy(m);
  return 0;
}

static int test_commutative_duplicate(void) {
  IrModule *m = ir_module_new();
  CHECK(m != NULL);
  IrFunction *f = ir_function(m, "comm", IR_W);
  IrBlock *b = ir_block(f, "entry");
  IrValue x, y;
  CHECK(ir_param(f, "x", IR_W, &x) == 0);
  CHECK(ir_param(f, "y", IR_W, &y) == 0);
  IrValue t1 = ir_temp(f, IR_W), t2 = ir_temp(f, IR_W);
  CHECK(ir_append(b, IR_ADD, t1, x, y) == 0);
  CHECK(ir_append(b, IR_ADD, t2, y, x) == 0);
  CHECK(ir_ret(b, t2) == 0);

  CHECK(opt_pass_cse(m) == 1);
  CHECK(b->inst_count == 1);
  CHECK(b->first->op == IR_ADD && b->first->dest.temp == t1.temp);
  CHECK(b->first->a.temp == x.temp && b->first->b.temp == y.temp);
  CHECK(b->term == IR_RET && b->value.temp == t1.temp);
  CHECK(ir_verify_function(f) == 0);
  CHECK(ssa_verify(m) == 0);
  ir_module_destroy(m);
  return 0;
}

static int test_not_merged_different_keys(void) {
  IrModule *m = ir_module_new();
  CHECK(m != NULL);
  IrFunction *f = ir_function(m, "keys", IR_W);
  IrBlock *b = ir_block(f, "entry");
  IrValue xw, yw, zw, xl, yl;
  CHECK(ir_param(f, "xw", IR_W, &xw) == 0);
  CHECK(ir_param(f, "yw", IR_W, &yw) == 0);
  CHECK(ir_param(f, "zw", IR_W, &zw) == 0);
  CHECK(ir_param(f, "xl", IR_L, &xl) == 0);
  CHECK(ir_param(f, "yl", IR_L, &yl) == 0);
  IrValue a = ir_temp(f, IR_W), b2 = ir_temp(f, IR_W);
  IrValue c = ir_temp(f, IR_L), d = ir_temp(f, IR_W);
  IrValue e = ir_temp(f, IR_W), g = ir_temp(f, IR_W), h = ir_temp(f, IR_W);
  CHECK(ir_append(b, IR_ADD, a, xw, yw) == 0);
  CHECK(ir_append(b, IR_ADD, b2, xw, zw) == 0);
  CHECK(ir_append(b, IR_ADD, c, xl, yl) == 0);
  CHECK(ir_append(b, IR_SUB, d, xw, yw) == 0);
  CHECK(ir_append(b, IR_SUB, e, yw, xw) == 0);
  CHECK(ir_append(b, IR_DIV, g, xw, yw) == 0);
  CHECK(ir_append(b, IR_UDIV, h, xw, yw) == 0);
  CHECK(ir_ret(b, a) == 0);
  CHECK(b->inst_count == 7);

  CHECK(opt_pass_cse(m) == 0);
  CHECK(b->inst_count == 7);
  CHECK(b->first->op == IR_ADD && b->first->dest.temp == a.temp);
  CHECK(ir_inst_successor(ir_inst_successor(b->first))->dest.temp == c.temp);
  CHECK(ir_verify_function(f) == 0);
  CHECK(ssa_verify(m) == 0);
  ir_module_destroy(m);
  return 0;
}

static int test_impure_not_merged(void) {
  IrModule *m = ir_module_new();
  CHECK(m != NULL);

  IrFunction *fl = ir_function(m, "loads", IR_W);
  IrBlock *bl = ir_block(fl, "entry");
  IrValue p;
  CHECK(ir_param(fl, "p", IR_PTR, &p) == 0);
  IrValue l1 = ir_temp(fl, IR_W), l2 = ir_temp(fl, IR_W);
  CHECK(ir_load(bl, l1, p) == 0);
  CHECK(ir_load(bl, l2, p) == 0);
  CHECK(ir_ret(bl, l1) == 0);
  CHECK(bl->inst_count == 2);

  IrFunction *fc = ir_function(m, "calls", IR_W);
  IrBlock *bc = ir_block(fc, "entry");
  IrValue c1 = ir_temp(fc, IR_W), c2 = ir_temp(fc, IR_W);
  CHECK(ir_call(bc, c1, "callee", 0, NULL) == 0);
  CHECK(ir_call(bc, c2, "callee", 0, NULL) == 0);
  CHECK(ir_ret(bc, c1) == 0);
  CHECK(bc->inst_count == 2);

  IrFunction *fp = ir_function(m, "phis", IR_W);
  IrBlock *entry = ir_block(fp, "entry");
  IrBlock *t = ir_block(fp, "t");
  IrBlock *d = ir_block(fp, "d");
  IrBlock *join = ir_block(fp, "join");
  IrValue cond;
  CHECK(ir_param(fp, "cond", IR_W, &cond) == 0);
  IrValue p1 = ir_temp(fp, IR_W), p2 = ir_temp(fp, IR_W);
  IrPhiArg args[2];
  args[0].block = t;
  args[0].value = ir_imm(IR_W, 1);
  args[1].block = d;
  args[1].value = ir_imm(IR_W, 2);
  CHECK(ir_jnz(entry, cond, t, d) == 0);
  CHECK(ir_jmp(t, join) == 0);
  CHECK(ir_jmp(d, join) == 0);
  CHECK(ir_phi(join, p1, 2, args) == 0);
  CHECK(ir_phi(join, p2, 2, args) == 0);
  CHECK(ir_ret(join, p1) == 0);
  CHECK(join->inst_count == 2);

  IrFunction *fv = ir_function(m, "va", IR_W);
  IrBlock *bv = ir_block(fv, "entry");
  IrValue ap;
  CHECK(ir_set_variadic(fv, 1) == 0);
  CHECK(ir_param(fv, "ap", IR_PTR, &ap) == 0);
  IrValue v1 = ir_temp(fv, IR_W), v2 = ir_temp(fv, IR_W);
  CHECK(ir_vastart(bv, ap) == 0);
  CHECK(ir_vaarg(bv, v1, ap) == 0);
  CHECK(ir_vaarg(bv, v2, ap) == 0);
  CHECK(ir_vaend(bv, ap) == 0);
  CHECK(ir_ret(bv, v1) == 0);
  CHECK(bv->inst_count == 4);

  CHECK(opt_pass_cse(m) == 0);
  CHECK(bl->inst_count == 2 && bl->first->op == IR_LOAD &&
        ir_inst_successor(bl->first)->op == IR_LOAD);
  CHECK(bc->inst_count == 2 && bc->first->op == IR_CALL &&
        ir_inst_successor(bc->first)->op == IR_CALL);
  CHECK(join->inst_count == 2 && join->first->op == IR_PHI &&
        ir_inst_successor(join->first)->op == IR_PHI);
  CHECK(bv->inst_count == 4);
  int vaargs = 0;
  IR_FOREACH_INST(bv, in) {
    if (in->op == IR_VAARG)
      vaargs++;
  }
  CHECK(vaargs == 2);
  CHECK(ir_verify_function(fl) == 0);
  CHECK(ir_verify_function(fc) == 0);
  CHECK(ir_verify_function(fp) == 0);
  CHECK(ir_verify_function(fv) == 0);
  CHECK(ssa_verify(m) == 0);
  ir_module_destroy(m);
  return 0;
}

static int test_different_blocks_not_merged(void) {
  IrModule *m = ir_module_new();
  CHECK(m != NULL);
  IrFunction *f = ir_function(m, "blocks", IR_W);
  IrBlock *entry = ir_block(f, "entry");
  IrBlock *next = ir_block(f, "next");
  IrValue x, y;
  CHECK(ir_param(f, "x", IR_W, &x) == 0);
  CHECK(ir_param(f, "y", IR_W, &y) == 0);
  IrValue t1 = ir_temp(f, IR_W), t2 = ir_temp(f, IR_W);
  CHECK(ir_append(entry, IR_ADD, t1, x, y) == 0);
  CHECK(ir_jmp(entry, next) == 0);
  CHECK(ir_append(next, IR_ADD, t2, x, y) == 0);
  CHECK(ir_ret(next, t2) == 0);
  CHECK(entry->inst_count == 1 && next->inst_count == 1);

  CHECK(opt_pass_cse(m) == 0);
  CHECK(entry->inst_count == 1 && entry->first->dest.temp == t1.temp);
  CHECK(next->inst_count == 1 && next->first->dest.temp == t2.temp);
  CHECK(next->term == IR_RET && next->value.temp == t2.temp);
  CHECK(ir_verify_function(f) == 0);
  CHECK(ssa_verify(m) == 0);
  ir_module_destroy(m);
  return 0;
}

static int test_chained_duplicates_fixpoint(void) {
  IrModule *m = ir_module_new();
  CHECK(m != NULL);
  IrFunction *f = ir_function(m, "chain", IR_W);
  IrBlock *b = ir_block(f, "entry");
  IrValue x, y, w, q;
  CHECK(ir_param(f, "x", IR_W, &x) == 0);
  CHECK(ir_param(f, "y", IR_W, &y) == 0);
  CHECK(ir_param(f, "w", IR_W, &w) == 0);
  CHECK(ir_param(f, "q", IR_W, &q) == 0);
  IrValue a1 = ir_temp(f, IR_W), a2 = ir_temp(f, IR_W);
  IrValue b1 = ir_temp(f, IR_W), b2 = ir_temp(f, IR_W);
  IrValue c1 = ir_temp(f, IR_W), c2 = ir_temp(f, IR_W);
  IrValue d1 = ir_temp(f, IR_W), d2 = ir_temp(f, IR_W);
  CHECK(ir_append(b, IR_ADD, a1, x, y) == 0);
  CHECK(ir_append(b, IR_ADD, a2, y, x) == 0);
  CHECK(ir_append(b, IR_MUL, b1, a1, w) == 0);
  CHECK(ir_append(b, IR_MUL, b2, a2, w) == 0);
  CHECK(ir_append(b, IR_XOR, c1, b1, q) == 0);
  CHECK(ir_append(b, IR_XOR, c2, b2, q) == 0);
  CHECK(ir_append(b, IR_ADD, d1, c1, ir_imm(IR_W, 1)) == 0);
  CHECK(ir_append(b, IR_ADD, d2, c2, ir_imm(IR_W, 1)) == 0);
  CHECK(ir_ret(b, d2) == 0);
  CHECK(b->inst_count == 8);

  CHECK(opt_pass_cse(m) == 1);
  CHECK(b->inst_count == 4);
  IrInst *i1 = b->first;
  IrInst *i2 = ir_inst_successor(i1);
  IrInst *i3 = ir_inst_successor(i2);
  IrInst *i4 = ir_inst_successor(i3);
  CHECK(i1 && i1->op == IR_ADD && i1->dest.temp == a1.temp);
  CHECK(i2 && i2->op == IR_MUL && i2->dest.temp == b1.temp &&
        i2->a.temp == a1.temp);
  CHECK(i3 && i3->op == IR_XOR && i3->dest.temp == c1.temp &&
        i3->a.temp == b1.temp);
  CHECK(i4 && i4->op == IR_ADD && i4->dest.temp == d1.temp &&
        i4->a.temp == c1.temp);
  CHECK(ir_inst_successor(i4) == NULL && b->last == i4);
  CHECK(b->term == IR_RET && b->value.temp == d1.temp);
  CHECK(ir_verify_function(f) == 0);
  CHECK(ssa_verify(m) == 0);
  CHECK(opt_pass_cse(m) == 0);
  ir_module_destroy(m);
  return 0;
}

static int test_func_pass_context(void) {
  IrModule *m = ir_module_new();
  CHECK(m != NULL);
  IrFunction *f = ir_function(m, "ctx", IR_W);
  IrBlock *b = ir_block(f, "entry");
  IrValue x, y;
  CHECK(ir_param(f, "x", IR_W, &x) == 0);
  CHECK(ir_param(f, "y", IR_W, &y) == 0);
  IrValue t1 = ir_temp(f, IR_W), t2 = ir_temp(f, IR_W);
  CHECK(ir_append(b, IR_ADD, t1, x, y) == 0);
  CHECK(ir_append(b, IR_ADD, t2, x, y) == 0);
  CHECK(ir_ret(b, t2) == 0);

  PassContext *ctx = pass_context_new(m);
  CHECK(ctx != NULL);
  pass_context_set_function(ctx, f);
  pass_context_set_changed(ctx, 0);
  CHECK(opt_pass_cse_func(ctx, f) == 1);
  CHECK(pass_context_changed(ctx) == 1);
  CHECK(b->inst_count == 1 && b->first->dest.temp == t1.temp);
  CHECK(b->term == IR_RET && b->value.temp == t1.temp);
  pass_context_set_changed(ctx, 0);
  CHECK(opt_pass_cse_func(ctx, f) == 0);
  CHECK(pass_context_changed(ctx) == 0);
  CHECK(ir_verify_function(f) == 0);
  CHECK(ssa_verify(m) == 0);
  pass_context_free(ctx);
  ir_module_destroy(m);
  return 0;
}

int main(void) {
  struct {
    const char *name;
    int (*run)(void);
  } tests[] = {
      {"duplicate_eliminated", test_duplicate_eliminated},
      {"commutative_duplicate", test_commutative_duplicate},
      {"not_merged_different_keys", test_not_merged_different_keys},
      {"impure_not_merged", test_impure_not_merged},
      {"different_blocks_not_merged", test_different_blocks_not_merged},
      {"chained_duplicates_fixpoint", test_chained_duplicates_fixpoint},
      {"func_pass_context", test_func_pass_context},
  };
  for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
    if (tests[i].run() != 0) {
      fprintf(stderr, "test_opt_cse: %s failed\n", tests[i].name);
      return 1;
    }
  }
  printf("test_opt_cse: all tests passed\n");
  return 0;
}
