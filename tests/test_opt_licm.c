#include "qcc/cfg.h"
#include "qcc/optimize.h"
#include "qcc/ssa.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int opt_pass_licm_func(PassContext *ctx, IrFunction *f);
int opt_pass_licm(IrModule *m);

static int block_has_op(IrBlock *b, IrOp op) {
  for (IrInst *i = b->first; i; i = ir_inst_successor(i))
    if (i->op == op)
      return 1;
  return 0;
}

static int block_has_dest(IrBlock *b, IrValue v) {
  for (IrInst *i = b->first; i; i = ir_inst_successor(i))
    if (v.temp && i->dest.temp == v.temp)
      return 1;
  return 0;
}

static void check_pre_ops(IrBlock *pre, const IrOp *ops,
                          const IrTemp *const *dests, size_t n,
                          IrBlock *header) {
  IrInst *i = pre->first;
  for (size_t k = 0; k < n; k++) {
    assert(i != NULL);
    assert(i->op == ops[k]);
    if (dests)
      assert(i->dest.temp == dests[k]);
    i = ir_inst_successor(i);
  }
  assert(i == NULL);
  assert(pre->term == IR_JMP && pre->target == header);
}

/* Simple loop used by the module wrapper tests. */
enum { LOOP_INVARIANT, LOOP_DEPENDENT, LOOP_NON_SSA };

static IrFunction *build_simple_loop(IrModule *m, const char *name, int kind) {
  IrFunction *f = ir_function(m, name, IR_W);
  IrBlock *pre = ir_block(f, "pre");
  IrBlock *header = ir_block(f, "header");
  IrBlock *body = ir_block(f, "body");
  IrBlock *latch = ir_block(f, "latch");
  IrBlock *exit = ir_block(f, "exit");
  IrValue n, i, next, t, w, cmp;
  IrPhiArg args[2];
  assert(ir_param(f, "n", IR_W, &n) == 0);
  i = ir_temp(f, IR_W);
  next = ir_temp(f, IR_W);
  cmp = ir_temp(f, IR_W);
  args[0].block = pre;
  args[0].value = ir_imm(IR_W, 0);
  args[1].block = latch;
  args[1].value = next;
  assert(ir_phi(header, i, 2, args) == 0);
  assert(ir_append(header, IR_LT, cmp, i, n) == 0);
  assert(ir_jnz(header, cmp, body, exit) == 0);
  if (kind == LOOP_INVARIANT) {
    t = ir_temp(f, IR_W);
    w = ir_temp(f, IR_W);
    assert(ir_append(body, IR_MUL, t, n, ir_imm(IR_W, 3)) == 0);
    assert(ir_append(body, IR_ADD, w, t, i) == 0);
  } else if (kind == LOOP_DEPENDENT) {
    w = ir_temp(f, IR_W);
    assert(ir_append(body, IR_ADD, w, i, ir_imm(IR_W, 1)) == 0);
  } else {
    t = ir_temp(f, IR_W);
    assert(ir_append(body, IR_ADD, t, n, ir_imm(IR_W, 1)) == 0);
    assert(ir_append(body, IR_MUL, t, n, ir_imm(IR_W, 2)) == 0);
  }
  assert(ir_jmp(body, latch) == 0);
  assert(ir_append(latch, IR_ADD, next, i, ir_imm(IR_W, 1)) == 0);
  assert(ir_jmp(latch, header) == 0);
  assert(ir_ret(exit, i) == 0);
  assert(ir_jmp(pre, header) == 0);
  return f;
}

static void test_hoist_pure_and_dependent(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "inv", IR_W);
  IrBlock *pre = ir_block(f, "pre");
  IrBlock *header = ir_block(f, "header");
  IrBlock *body = ir_block(f, "body");
  IrBlock *latch = ir_block(f, "latch");
  IrBlock *exit = ir_block(f, "exit");
  IrValue n, i, next, cmp, t, u, w;
  IrPhiArg args[2];
  PassContext *ctx = pass_context_new(m);
  assert(ctx != NULL);
  assert(ir_param(f, "n", IR_W, &n) == 0);
  i = ir_temp(f, IR_W);
  next = ir_temp(f, IR_W);
  cmp = ir_temp(f, IR_W);
  t = ir_temp(f, IR_W);
  u = ir_temp(f, IR_W);
  w = ir_temp(f, IR_W);
  args[0].block = pre;
  args[0].value = ir_imm(IR_W, 0);
  args[1].block = latch;
  args[1].value = next;
  assert(ir_phi(header, i, 2, args) == 0);
  assert(ir_append(header, IR_LT, cmp, i, n) == 0);
  assert(ir_jnz(header, cmp, body, exit) == 0);
  assert(ir_append(body, IR_MUL, t, n, ir_imm(IR_W, 7)) == 0);
  assert(ir_append(body, IR_SUB, u, t, ir_imm(IR_W, 1)) == 0);
  assert(ir_append(body, IR_ADD, w, u, i) == 0);
  assert(ir_jmp(body, latch) == 0);
  assert(ir_append(latch, IR_ADD, next, i, ir_imm(IR_W, 1)) == 0);
  assert(ir_jmp(latch, header) == 0);
  assert(ir_ret(exit, i) == 0);
  assert(ir_jmp(pre, header) == 0);
  assert(ssa_verify(m) == 0);
  assert(ir_verify_function(f) == 0);
  pass_context_set_function(ctx, f);
  assert(opt_pass_licm_func(ctx, f) == 1);
  assert(pass_context_changed(ctx));
  assert(pre->first != NULL && pre->first->op == IR_MUL &&
         pre->first->dest.temp == t.temp);
  assert(ir_inst_successor(pre->first) != NULL &&
         ir_inst_successor(pre->first)->op == IR_SUB &&
         ir_inst_successor(pre->first)->dest.temp == u.temp);
  assert(ir_inst_successor(ir_inst_successor(pre->first)) == NULL);
  assert(pre->term == IR_JMP && pre->target == header);
  assert(block_has_dest(body, w));
  assert(!block_has_dest(body, t) && !block_has_dest(body, u));
  assert(block_has_dest(latch, next));
  assert(!block_has_dest(pre, w) && !block_has_dest(pre, next));
  assert(ssa_verify(m) == 0);
  assert(ir_verify_function(f) == 0);
  assert(cfg_build(m) == 0);
  pass_context_set_changed(ctx, 0);
  assert(opt_pass_licm_func(ctx, f) == 0);
  assert(!pass_context_changed(ctx));
  pass_context_free(ctx);
  ir_module_destroy(m);
}

static void test_loop_dependent_stays(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "dep", IR_W);
  IrBlock *pre = ir_block(f, "pre");
  IrBlock *header = ir_block(f, "header");
  IrBlock *body = ir_block(f, "body");
  IrBlock *latch = ir_block(f, "latch");
  IrBlock *exit = ir_block(f, "exit");
  IrValue n, i, next, cmp, x;
  IrPhiArg args[2];
  PassContext *ctx = pass_context_new(m);
  assert(ir_param(f, "n", IR_W, &n) == 0);
  i = ir_temp(f, IR_W);
  next = ir_temp(f, IR_W);
  cmp = ir_temp(f, IR_W);
  x = ir_temp(f, IR_W);
  args[0].block = pre;
  args[0].value = ir_imm(IR_W, 0);
  args[1].block = latch;
  args[1].value = next;
  assert(ir_phi(header, i, 2, args) == 0);
  assert(ir_append(header, IR_LT, cmp, i, n) == 0);
  assert(ir_jnz(header, cmp, body, exit) == 0);
  assert(ir_append(body, IR_ADD, x, i, n) == 0);
  assert(ir_jmp(body, latch) == 0);
  assert(ir_append(latch, IR_ADD, next, x, ir_imm(IR_W, 1)) == 0);
  assert(ir_jmp(latch, header) == 0);
  assert(ir_ret(exit, i) == 0);
  assert(ir_jmp(pre, header) == 0);
  assert(ssa_verify(m) == 0);
  pass_context_set_function(ctx, f);
  pass_context_set_changed(ctx, 0);
  uint64_t ver = f->version;
  assert(opt_pass_licm_func(ctx, f) == 0);
  assert(!pass_context_changed(ctx));
  assert(f->version == ver);
  assert(block_has_dest(body, x));
  assert(pre->first == NULL);
  assert(pre->term == IR_JMP && pre->target == header);
  pass_context_free(ctx);
  ir_module_destroy(m);
}

static void test_impure_not_hoisted(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "impure", IR_W);
  IrBlock *pre = ir_block(f, "pre");
  IrBlock *header = ir_block(f, "header");
  IrBlock *body = ir_block(f, "body");
  IrBlock *latch = ir_block(f, "latch");
  IrBlock *exit = ir_block(f, "exit");
  IrValue n, p, i, next, cmp, inv, ld, dv, call;
  IrPhiArg args[2];
  PassContext *ctx = pass_context_new(m);
  assert(ir_param(f, "n", IR_W, &n) == 0);
  assert(ir_param(f, "p", IR_PTR, &p) == 0);
  i = ir_temp(f, IR_W);
  next = ir_temp(f, IR_W);
  cmp = ir_temp(f, IR_W);
  inv = ir_temp(f, IR_W);
  ld = ir_temp(f, IR_W);
  dv = ir_temp(f, IR_W);
  call = ir_temp(f, IR_W);
  args[0].block = pre;
  args[0].value = ir_imm(IR_W, 0);
  args[1].block = latch;
  args[1].value = next;
  assert(ir_phi(header, i, 2, args) == 0);
  assert(ir_append(header, IR_LT, cmp, i, n) == 0);
  assert(ir_jnz(header, cmp, body, exit) == 0);
  assert(ir_append(body, IR_ADD, inv, n, ir_imm(IR_W, 5)) == 0);
  assert(ir_load(body, ld, p) == 0);
  assert(ir_append(body, IR_DIV, dv, n, ir_imm(IR_W, 3)) == 0);
  assert(ir_call(body, call, "g", 0, NULL) == 0);
  assert(ir_jmp(body, latch) == 0);
  assert(ir_append(latch, IR_ADD, next, i, ir_imm(IR_W, 1)) == 0);
  assert(ir_jmp(latch, header) == 0);
  assert(ir_ret(exit, i) == 0);
  assert(ir_jmp(pre, header) == 0);
  assert(ssa_verify(m) == 0);
  pass_context_set_function(ctx, f);
  assert(opt_pass_licm_func(ctx, f) == 1);
  assert(pre->first != NULL && pre->first->dest.temp == inv.temp &&
         pre->first->op == IR_ADD);
  assert(ir_inst_successor(pre->first) == NULL);
  assert(block_has_op(body, IR_LOAD));
  assert(block_has_op(body, IR_DIV));
  assert(block_has_op(body, IR_CALL));
  assert(block_has_dest(body, ld) && block_has_dest(body, dv) &&
         block_has_dest(body, call));
  assert(!block_has_dest(pre, ld) && !block_has_dest(pre, dv) &&
         !block_has_dest(pre, call));
  assert(ssa_verify(m) == 0);
  assert(ir_verify_function(f) == 0);
  pass_context_free(ctx);
  ir_module_destroy(m);
}

static void test_dependency_order_across_blocks(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "order", IR_W);
  IrBlock *pre = ir_block(f, "pre");
  IrBlock *header = ir_block(f, "header");
  IrBlock *cons = ir_block(f, "cons");
  IrBlock *prod = ir_block(f, "prod");
  IrBlock *latch = ir_block(f, "latch");
  IrBlock *exit = ir_block(f, "exit");
  IrValue n, i, next, cmp, a, b, v;
  IrPhiArg args[2];
  IrOp ops[2] = {IR_MUL, IR_ADD};
  const IrTemp *dests[2];
  PassContext *ctx = pass_context_new(m);
  assert(ir_param(f, "n", IR_W, &n) == 0);
  i = ir_temp(f, IR_W);
  next = ir_temp(f, IR_W);
  cmp = ir_temp(f, IR_W);
  a = ir_temp(f, IR_W);
  b = ir_temp(f, IR_W);
  v = ir_temp(f, IR_W);
  args[0].block = pre;
  args[0].value = ir_imm(IR_W, 0);
  args[1].block = latch;
  args[1].value = next;
  assert(ir_phi(header, i, 2, args) == 0);
  assert(ir_append(header, IR_LT, cmp, i, n) == 0);
  assert(ir_jnz(header, cmp, prod, exit) == 0);
  assert(ir_append(cons, IR_ADD, b, a, ir_imm(IR_W, 5)) == 0);
  assert(ir_append(cons, IR_ADD, v, i, b) == 0);
  assert(ir_jmp(cons, latch) == 0);
  assert(ir_append(prod, IR_MUL, a, n, ir_imm(IR_W, 3)) == 0);
  assert(ir_jmp(prod, cons) == 0);
  assert(ir_append(latch, IR_ADD, next, i, ir_imm(IR_W, 1)) == 0);
  assert(ir_jmp(latch, header) == 0);
  assert(ir_ret(exit, i) == 0);
  assert(ir_jmp(pre, header) == 0);
  assert(ssa_verify(m) == 0);
  dests[0] = a.temp;
  dests[1] = b.temp;
  pass_context_set_function(ctx, f);
  assert(opt_pass_licm_func(ctx, f) == 1);
  check_pre_ops(pre, ops, dests, 2, header);
  assert(block_has_dest(cons, v));
  assert(!block_has_dest(cons, b) && !block_has_dest(prod, a));
  assert(ssa_verify(m) == 0);
  assert(ir_verify_function(f) == 0);
  pass_context_free(ctx);
  ir_module_destroy(m);
}

static void test_no_unique_preheader_unchanged(void) {
  {
    IrModule *m = ir_module_new();
    IrFunction *f = ir_function(m, "two_preds", IR_W);
    IrBlock *entry = ir_block(f, "entry");
    IrBlock *left = ir_block(f, "left");
    IrBlock *right = ir_block(f, "right");
    IrBlock *header = ir_block(f, "header");
    IrBlock *body = ir_block(f, "body");
    IrBlock *latch = ir_block(f, "latch");
    IrBlock *exit = ir_block(f, "exit");
    IrValue x, n, i, next, cmp, t;
    IrPhiArg args[3];
    PassContext *ctx = pass_context_new(m);
    assert(ir_param(f, "x", IR_W, &x) == 0);
    assert(ir_param(f, "n", IR_W, &n) == 0);
    i = ir_temp(f, IR_W);
    next = ir_temp(f, IR_W);
    cmp = ir_temp(f, IR_W);
    t = ir_temp(f, IR_W);
    assert(ir_jnz(entry, x, left, right) == 0);
    assert(ir_jmp(left, header) == 0);
    assert(ir_jmp(right, header) == 0);
    args[0].block = left;
    args[0].value = ir_imm(IR_W, 0);
    args[1].block = right;
    args[1].value = ir_imm(IR_W, 1);
    args[2].block = latch;
    args[2].value = next;
    assert(ir_phi(header, i, 3, args) == 0);
    assert(ir_append(header, IR_LT, cmp, i, n) == 0);
    assert(ir_jnz(header, cmp, body, exit) == 0);
    assert(ir_append(body, IR_MUL, t, n, ir_imm(IR_W, 3)) == 0);
    assert(ir_jmp(body, latch) == 0);
    assert(ir_append(latch, IR_ADD, next, i, ir_imm(IR_W, 1)) == 0);
    assert(ir_jmp(latch, header) == 0);
    assert(ir_ret(exit, i) == 0);
    assert(ssa_verify(m) == 0);
    pass_context_set_function(ctx, f);
    pass_context_set_changed(ctx, 0);
    uint64_t ver = f->version;
    assert(opt_pass_licm_func(ctx, f) == 0);
    assert(!pass_context_changed(ctx));
    assert(f->version == ver);
    assert(block_has_dest(body, t));
    assert(!block_has_dest(left, t) && !block_has_dest(right, t));
    pass_context_free(ctx);
    ir_module_destroy(m);
  }
  {
    IrModule *m = ir_module_new();
    IrFunction *f = ir_function(m, "cond_pre", IR_W);
    IrBlock *entry = ir_block(f, "entry");
    IrBlock *sideexit = ir_block(f, "sideexit");
    IrBlock *header = ir_block(f, "header");
    IrBlock *body = ir_block(f, "body");
    IrBlock *latch = ir_block(f, "latch");
    IrBlock *exit = ir_block(f, "exit");
    IrValue x, n, i, next, cmp, t;
    IrPhiArg args[2];
    PassContext *ctx = pass_context_new(m);
    assert(ir_param(f, "x", IR_W, &x) == 0);
    assert(ir_param(f, "n", IR_W, &n) == 0);
    i = ir_temp(f, IR_W);
    next = ir_temp(f, IR_W);
    cmp = ir_temp(f, IR_W);
    t = ir_temp(f, IR_W);
    assert(ir_jnz(entry, x, header, sideexit) == 0);
    assert(ir_ret(sideexit, ir_imm(IR_W, 0)) == 0);
    args[0].block = entry;
    args[0].value = ir_imm(IR_W, 0);
    args[1].block = latch;
    args[1].value = next;
    assert(ir_phi(header, i, 2, args) == 0);
    assert(ir_append(header, IR_LT, cmp, i, n) == 0);
    assert(ir_jnz(header, cmp, body, exit) == 0);
    assert(ir_append(body, IR_MUL, t, n, ir_imm(IR_W, 3)) == 0);
    assert(ir_jmp(body, latch) == 0);
    assert(ir_append(latch, IR_ADD, next, i, ir_imm(IR_W, 1)) == 0);
    assert(ir_jmp(latch, header) == 0);
    assert(ir_ret(exit, i) == 0);
    assert(ssa_verify(m) == 0);
    pass_context_set_function(ctx, f);
    pass_context_set_changed(ctx, 0);
    uint64_t ver = f->version;
    assert(opt_pass_licm_func(ctx, f) == 0);
    assert(!pass_context_changed(ctx));
    assert(f->version == ver);
    assert(block_has_dest(body, t));
    assert(!block_has_dest(entry, t));
    pass_context_free(ctx);
    ir_module_destroy(m);
  }
}

static void test_non_ssa_unchanged(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = build_simple_loop(m, "badssa", LOOP_NON_SSA);
  IrBlock *pre = NULL, *body = NULL;
  PassContext *ctx = pass_context_new(m);
  for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
    if (!strcmp(b->name, "pre"))
      pre = b;
    else if (!strcmp(b->name, "body"))
      body = b;
  }
  assert(pre && body);
  assert(ssa_verify(m) != 0);
  pass_context_set_function(ctx, f);
  pass_context_set_changed(ctx, 0);
  uint64_t ver = f->version;
  assert(opt_pass_licm_func(ctx, f) == 0);
  assert(!pass_context_changed(ctx));
  assert(f->version == ver);
  assert(pre->first == NULL && pre->term == IR_JMP);
  assert(block_has_op(body, IR_ADD) && block_has_op(body, IR_MUL));
  pass_context_free(ctx);
  ir_module_destroy(m);
}

static void test_module_wrapper(void) {
  {
    IrModule *m = ir_module_new();
    IrFunction *f = build_simple_loop(m, "loop", LOOP_INVARIANT);
    assert(ssa_verify(m) == 0);
    assert(opt_pass_licm(m) == 1);
    assert(ssa_verify(m) == 0);
    assert(ir_verify_function(f) == 0);
    IrOp ops[1] = {IR_MUL};
    IrBlock *pre = NULL, *header = NULL, *body = NULL;
    for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
      if (!strcmp(b->name, "pre"))
        pre = b;
      else if (!strcmp(b->name, "header"))
        header = b;
      else if (!strcmp(b->name, "body"))
        body = b;
    }
    assert(pre && header && body);
    check_pre_ops(pre, ops, NULL, 1, header);
    assert(!block_has_op(body, IR_MUL));
    assert(opt_pass_licm(m) == 0);
    ir_module_destroy(m);
  }
  {
    IrModule *m = ir_module_new();
    IrFunction *f = build_simple_loop(m, "loop", LOOP_DEPENDENT);
    assert(ssa_verify(m) == 0);
    uint64_t ver = f->version;
    assert(opt_pass_licm(m) == 0);
    assert(f->version == ver);
    ir_module_destroy(m);
  }
  {
    IrModule *m = ir_module_new();
    IrFunction *bad = build_simple_loop(m, "bad", LOOP_NON_SSA);
    IrFunction *good = build_simple_loop(m, "good", LOOP_INVARIANT);
    IrBlock *bad_pre = NULL, *bad_body = NULL, *good_pre = NULL;
    assert(ssa_verify(m) != 0);
    uint64_t bad_ver = bad->version;
    assert(opt_pass_licm(m) == 1);
    for (IrBlock *b = bad->first; b; b = ir_block_successor(b)) {
      if (!strcmp(b->name, "pre"))
        bad_pre = b;
      else if (!strcmp(b->name, "body"))
        bad_body = b;
    }
    for (IrBlock *b = good->first; b; b = ir_block_successor(b))
      if (!strcmp(b->name, "pre"))
        good_pre = b;
    assert(bad_pre && bad_body && good_pre);
    assert(bad->version == bad_ver);
    assert(bad_pre->first == NULL);
    assert(block_has_op(bad_body, IR_ADD) && block_has_op(bad_body, IR_MUL));
    assert(block_has_op(good_pre, IR_MUL));
    assert(ssa_verify(m) != 0);
    ir_module_destroy(m);
  }
}

int main(void) {
  test_hoist_pure_and_dependent();
  test_loop_dependent_stays();
  test_impure_not_hoisted();
  test_dependency_order_across_blocks();
  test_no_unique_preheader_unchanged();
  test_non_ssa_unchanged();
  test_module_wrapper();
  puts("test_opt_licm: ok");
  return 0;
}
