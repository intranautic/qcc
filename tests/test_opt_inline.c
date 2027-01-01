#include "qcc/llir.h"
#include "qcc/ssa.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int opt_pass_inline(IrModule *m);

static size_t count_blocks(IrFunction *f) {
  size_t n = 0;
  for (IrBlock *b = f->first; b; b = ir_block_successor(b))
    n++;
  return n;
}

static size_t count_insts(IrFunction *f) {
  size_t n = 0;
  for (IrBlock *b = f->first; b; b = ir_block_successor(b))
    for (IrInst *i = b->first; i; i = ir_inst_successor(i))
      n++;
  return n;
}

static size_t count_calls(IrFunction *f) {
  size_t n = 0;
  for (IrBlock *b = f->first; b; b = ir_block_successor(b))
    for (IrInst *i = b->first; i; i = ir_inst_successor(i))
      if (i->op == IR_CALL)
        n++;
  return n;
}

static IrInst *find_op(IrFunction *f, IrOp op) {
  for (IrBlock *b = f->first; b; b = ir_block_successor(b))
    for (IrInst *i = b->first; i; i = ir_inst_successor(i))
      if (i->op == op)
        return i;
  return NULL;
}

static IrBlock *find_ret_block(IrFunction *f) {
  for (IrBlock *b = f->first; b; b = ir_block_successor(b))
    if (b->term == IR_RET)
      return b;
  return NULL;
}

static size_t count_calls_named(IrFunction *f, const char *name) {
  size_t n = 0;
  for (IrBlock *b = f->first; b; b = ir_block_successor(b))
    for (IrInst *i = b->first; i; i = ir_inst_successor(i))
      if (i->op == IR_CALL && i->callee && strcmp(i->callee, name) == 0)
        n++;
  return n;
}

static void test_simple_add_inline(void) {
  IrModule *m = ir_module_new();
  assert(m != NULL);

  IrFunction *add = ir_function(m, "add", IR_W);
  assert(add != NULL);
  assert(ir_set_export(add, 0) == 0);
  IrBlock *ab = ir_block(add, "entry");
  assert(ab != NULL);
  IrValue a, b;
  assert(ir_param(add, "a", IR_W, &a) == 0);
  assert(ir_param(add, "b", IR_W, &b) == 0);
  IrValue sum = ir_temp(add, IR_W);
  assert(ir_append(ab, IR_ADD, sum, a, b) == 0);
  assert(ir_ret(ab, sum) == 0);
  IrBlock *orig_ab = add->first;
  IrInst *orig_ai = ab->first;
  size_t orig_ac = count_insts(add);

  IrFunction *caller = ir_function(m, "caller", IR_W);
  IrBlock *cb = ir_block(caller, "entry");
  IrValue args[2] = {ir_imm(IR_W, 3), ir_imm(IR_W, 4)};
  IrValue cv = ir_temp(caller, IR_W);
  assert(ir_call(cb, cv, "add", 2, args) == 0);
  IrValue r = ir_temp(caller, IR_W);
  assert(ir_append(cb, IR_ADD, r, cv, ir_imm(IR_W, 1)) == 0);
  assert(ir_ret(cb, r) == 0);

  assert(ssa_verify(m) == 0);
  assert(ir_verify_function(caller) == 0);

  uint64_t mver = m->version;
  assert(opt_pass_inline(m) == 1);
  assert(m->version > mver);
  assert(ir_verify_function(caller) == 0);
  assert(ssa_verify(m) == 0);
  assert(count_calls(caller) == 0);
  assert(count_insts(caller) == 2);

  assert(add->first == orig_ab && add->last == orig_ab);
  assert(ab->first == orig_ai && ab->last == orig_ai);
  assert(ab->term == IR_RET && ab->value.temp == sum.temp);
  assert(count_insts(add) == orig_ac);
  assert(count_blocks(add) == 1);

  IrBlock *b0 = caller->first;
  assert(b0 != NULL && b0->first == NULL && b0->term == IR_JMP);
  IrBlock *clone = b0->target;
  assert(clone != NULL && clone != b0 && clone->term == IR_JMP);
  IrInst *cloned = clone->first;
  assert(cloned != NULL && cloned->op == IR_ADD);
  assert(cloned->a.temp == NULL && cloned->a.imm == 3);
  assert(cloned->b.temp == NULL && cloned->b.imm == 4);
  assert(cloned->dest.temp != NULL);
  assert(ir_inst_successor(cloned) == NULL);
  IrBlock *cont = clone->target;
  assert(cont != NULL && cont != b0 && cont != clone);
  IrInst *down = cont->first;
  assert(down != NULL && down->op == IR_ADD);
  assert(down->a.temp == cloned->dest.temp);
  assert(down->b.temp == NULL && down->b.imm == 1);
  assert(ir_inst_successor(down) == NULL);
  assert(cont->term == IR_RET && cont->value.temp == down->dest.temp);
  assert(count_blocks(caller) == 3);

  assert(opt_pass_inline(m) == 0);
  ir_module_destroy(m);
}

static void test_void_callee_inline(void) {
  IrModule *m = ir_module_new();
  IrFunction *side = ir_function(m, "side", IR_VOID);
  IrBlock *sb = ir_block(side, "entry");
  IrValue x;
  assert(ir_param(side, "x", IR_W, &x) == 0);
  IrValue t = ir_temp(side, IR_W);
  assert(ir_append(sb, IR_ADD, t, x, ir_imm(IR_W, 10)) == 0);
  assert(ir_ret(sb, ir_none()) == 0);

  IrFunction *caller = ir_function(m, "vcaller", IR_W);
  IrBlock *cb = ir_block(caller, "entry");
  IrValue r = ir_temp(caller, IR_W);
  assert(ir_append(cb, IR_ADD, r, ir_imm(IR_W, 1), ir_imm(IR_W, 2)) == 0);
  IrValue arg = ir_imm(IR_W, 5);
  assert(ir_call(cb, ir_none(), "side", 1, &arg) == 0);
  assert(ir_ret(cb, r) == 0);

  assert(ssa_verify(m) == 0);
  assert(opt_pass_inline(m) == 1);
  assert(ir_verify_function(caller) == 0);
  assert(ssa_verify(m) == 0);
  assert(count_calls(caller) == 0);
  assert(count_blocks(caller) == 3);
  assert(count_insts(caller) == 2);

  IrInst *first = cb->first;
  assert(first != NULL && first->op == IR_ADD);
  assert(first->a.imm == 1 && first->b.imm == 2);
  assert(ir_inst_successor(first) == NULL);
  assert(cb->term == IR_JMP);
  IrBlock *clone = cb->target;
  assert(clone != NULL && clone != cb && clone->term == IR_JMP);
  IrInst *second = clone->first;
  assert(second != NULL && second->op == IR_ADD);
  assert(second->a.temp == NULL && second->a.imm == 5);
  assert(second->b.temp == NULL && second->b.imm == 10);
  assert(ir_inst_successor(second) == NULL);
  IrBlock *cont = clone->target;
  assert(cont != NULL && cont != cb && cont != clone);
  assert(cont->first == NULL);
  assert(cont->term == IR_RET && cont->value.temp == r.temp);
  assert(count_calls(side) == 0 && count_insts(side) == 1 &&
         sb->term == IR_RET);
  ir_module_destroy(m);
}

static void test_multiple_calls_and_continuation(void) {
  IrModule *m = ir_module_new();
  IrFunction *inc = ir_function(m, "inc", IR_W);
  IrBlock *ib = ir_block(inc, "entry");
  IrValue x;
  assert(ir_param(inc, "x", IR_W, &x) == 0);
  IrValue y = ir_temp(inc, IR_W);
  assert(ir_append(ib, IR_ADD, y, x, ir_imm(IR_W, 1)) == 0);
  assert(ir_ret(ib, y) == 0);
  size_t inc_insts = count_insts(inc);

  IrFunction *caller = ir_function(m, "multi", IR_W);
  IrBlock *cb = ir_block(caller, "entry");
  IrValue a = ir_temp(caller, IR_W), b = ir_temp(caller, IR_W);
  IrValue arg1 = ir_imm(IR_W, 10);
  assert(ir_call(cb, a, "inc", 1, &arg1) == 0);
  IrValue arg2 = a;
  assert(ir_call(cb, b, "inc", 1, &arg2) == 0);
  IrValue d = ir_temp(caller, IR_W), e = ir_temp(caller, IR_W);
  assert(ir_append(cb, IR_MUL, d, b, ir_imm(IR_W, 2)) == 0);
  assert(ir_append(cb, IR_ADD, e, d, ir_imm(IR_W, 5)) == 0);
  assert(ir_ret(cb, e) == 0);

  assert(ssa_verify(m) == 0);
  assert(opt_pass_inline(m) == 1);
  assert(ir_verify_function(caller) == 0);
  assert(ssa_verify(m) == 0);
  assert(count_calls(caller) == 0);
  assert(count_insts(caller) == 4);
  assert(count_blocks(caller) == 5);
  assert(count_insts(inc) == inc_insts && count_calls(inc) == 0);

  IrBlock *b0 = caller->first;
  assert(b0 != NULL && b0->first == NULL && b0->term == IR_JMP);
  IrBlock *b1 = b0->target;
  assert(b1 != NULL && b1 != b0 && b1->term == IR_JMP);
  IrInst *i0 = b1->first;
  assert(i0 != NULL && i0->op == IR_ADD);
  assert(i0->a.imm == 10 && i0->b.imm == 1);
  assert(ir_inst_successor(i0) == NULL);
  IrBlock *b2 = b1->target;
  assert(b2 != NULL && b2 != b1 && b2->first == NULL && b2->term == IR_JMP);
  IrBlock *b3 = b2->target;
  assert(b3 != NULL && b3 != b2 && b3->term == IR_JMP);
  IrInst *i1 = b3->first;
  assert(i1 != NULL && i1->op == IR_ADD);
  assert(i1->a.temp == i0->dest.temp && i1->b.imm == 1);
  assert(ir_inst_successor(i1) == NULL);
  IrBlock *b4 = b3->target;
  assert(b4 != NULL && b4 != b3 && b4->term == IR_RET);
  IrInst *mul = b4->first;
  assert(mul != NULL && mul->op == IR_MUL);
  assert(mul->a.temp == i1->dest.temp && mul->b.imm == 2);
  IrInst *add = ir_inst_successor(mul);
  assert(add != NULL && add->op == IR_ADD);
  assert(add->a.temp == mul->dest.temp && add->b.imm == 5);
  assert(ir_inst_successor(add) == NULL);
  assert(b4->value.temp == add->dest.temp);
  ir_module_destroy(m);
}

static void test_multiblock_branch_inline(void) {
  IrModule *m = ir_module_new();
  IrFunction *branchy = ir_function(m, "branchy", IR_W);
  IrValue x;
  assert(ir_param(branchy, "x", IR_W, &x) == 0);
  IrBlock *entry = ir_block(branchy, "entry");
  IrBlock *thenb = ir_block(branchy, "then");
  IrBlock *elseb = ir_block(branchy, "else");
  assert(ir_jnz(entry, x, thenb, elseb) == 0);
  IrValue t = ir_temp(branchy, IR_W);
  assert(ir_append(thenb, IR_ADD, t, x, ir_imm(IR_W, 10)) == 0);
  assert(ir_ret(thenb, t) == 0);
  IrValue u = ir_temp(branchy, IR_W);
  assert(ir_append(elseb, IR_SUB, u, x, ir_imm(IR_W, 20)) == 0);
  assert(ir_ret(elseb, u) == 0);
  size_t branchy_insts = count_insts(branchy);

  IrFunction *caller = ir_function(m, "bcaller", IR_W);
  IrBlock *cb = ir_block(caller, "entry");
  IrValue arg = ir_imm(IR_W, 1), cv = ir_temp(caller, IR_W);
  assert(ir_call(cb, cv, "branchy", 1, &arg) == 0);
  IrValue r = ir_temp(caller, IR_W);
  assert(ir_append(cb, IR_ADD, r, cv, ir_imm(IR_W, 5)) == 0);
  assert(ir_ret(cb, r) == 0);

  assert(ssa_verify(m) == 0);
  assert(opt_pass_inline(m) == 1);
  assert(ir_verify_function(caller) == 0);
  assert(ssa_verify(m) == 0);
  assert(count_calls(caller) == 0);
  assert(count_insts(caller) == 4);
  assert(count_blocks(caller) == 5);
  assert(count_insts(branchy) == branchy_insts && count_calls(branchy) == 0);

  IrBlock *b0 = caller->first;
  assert(b0 != NULL && b0->first == NULL && b0->term == IR_JMP);
  IrBlock *entry_c = b0->target;
  IrBlock *then_c = entry_c ? entry_c->target : NULL;
  IrBlock *else_c = entry_c ? entry_c->otherwise : NULL;
  assert(entry_c != NULL && entry_c->first == NULL && entry_c->term == IR_JNZ);
  assert(entry_c->value.temp == NULL && entry_c->value.imm == 1);
  assert(then_c != NULL && else_c != NULL && then_c != else_c);
  assert(then_c->term == IR_JMP && else_c->term == IR_JMP);

  IrInst *ti = then_c->first;
  assert(ti != NULL && ti->op == IR_ADD);
  assert(ti->a.temp == NULL && ti->a.imm == 1);
  assert(ti->b.temp == NULL && ti->b.imm == 10);
  assert(ir_inst_successor(ti) == NULL);
  IrInst *ui = else_c->first;
  assert(ui != NULL && ui->op == IR_SUB);
  assert(ui->a.temp == NULL && ui->a.imm == 1);
  assert(ui->b.temp == NULL && ui->b.imm == 20);
  assert(ir_inst_successor(ui) == NULL);

  IrBlock *cont = then_c->target;
  assert(cont != NULL && cont != then_c && cont != else_c);
  assert(else_c->target == cont);
  assert(cont->term == IR_RET);
  IrInst *phi = cont->first;
  assert(phi != NULL && phi->op == IR_PHI);
  assert(phi->dest.temp == cv.temp);
  assert(phi->nphi == 2);
  assert(phi->phi[0].block == then_c &&
         phi->phi[0].value.temp == ti->dest.temp);
  assert(phi->phi[1].block == else_c &&
         phi->phi[1].value.temp == ui->dest.temp);
  IrInst *down = ir_inst_successor(phi);
  assert(down != NULL && down->op == IR_ADD);
  assert(down->a.temp == cv.temp && down->b.imm == 5);
  assert(ir_inst_successor(down) == NULL);
  assert(cont->value.temp == r.temp);
  assert(opt_pass_inline(m) == 0);
  ir_module_destroy(m);
}

static void test_multiblock_phi_inline(void) {
  IrModule *m = ir_module_new();
  IrFunction *choose = ir_function(m, "choose", IR_W);
  IrValue x;
  assert(ir_param(choose, "x", IR_W, &x) == 0);
  IrBlock *entry = ir_block(choose, "entry");
  IrBlock *left = ir_block(choose, "left");
  IrBlock *right = ir_block(choose, "right");
  IrBlock *join = ir_block(choose, "join");
  assert(ir_jnz(entry, x, left, right) == 0);
  IrValue a = ir_temp(choose, IR_W);
  assert(ir_append(left, IR_COPY, a, ir_imm(IR_W, 10), ir_none()) == 0);
  assert(ir_jmp(left, join) == 0);
  IrValue b = ir_temp(choose, IR_W);
  assert(ir_append(right, IR_COPY, b, ir_imm(IR_W, 20), ir_none()) == 0);
  assert(ir_jmp(right, join) == 0);
  IrValue p = ir_temp(choose, IR_W);
  IrPhiArg pargs[2] = {{left, a}, {right, b}};
  assert(ir_phi(join, p, 2, pargs) == 0);
  IrValue q = ir_temp(choose, IR_W);
  assert(ir_append(join, IR_ADD, q, p, x) == 0);
  assert(ir_ret(join, q) == 0);
  size_t choose_insts = count_insts(choose);

  IrFunction *caller = ir_function(m, "phicaller", IR_W);
  IrBlock *cb = ir_block(caller, "entry");
  IrValue arg = ir_imm(IR_W, 1), cv = ir_temp(caller, IR_W);
  assert(ir_call(cb, cv, "choose", 1, &arg) == 0);
  IrValue res = ir_temp(caller, IR_W);
  assert(ir_append(cb, IR_ADD, res, cv, ir_imm(IR_W, 7)) == 0);
  assert(ir_ret(cb, res) == 0);

  assert(ssa_verify(m) == 0);
  assert(opt_pass_inline(m) == 1);
  assert(ir_verify_function(caller) == 0);
  assert(ssa_verify(m) == 0);
  assert(count_calls(caller) == 0);
  assert(count_blocks(caller) == 6);
  assert(count_insts(caller) == 5);
  assert(count_insts(choose) == choose_insts && count_calls(choose) == 0);

  IrBlock *b0 = caller->first;
  assert(b0 != NULL && b0->first == NULL && b0->term == IR_JMP);
  IrBlock *entry_c = b0->target;
  assert(entry_c != NULL && entry_c->first == NULL && entry_c->term == IR_JNZ);
  assert(entry_c->value.imm == 1);
  IrBlock *left_c = entry_c->target;
  IrBlock *right_c = entry_c->otherwise;
  assert(left_c != NULL && right_c != NULL && left_c != right_c);
  IrBlock *join_c = left_c->target;
  assert(join_c != NULL && right_c->target == join_c);
  assert(left_c->term == IR_JMP && right_c->term == IR_JMP);

  IrInst *lc = left_c->first;
  IrInst *rc = right_c->first;
  assert(lc != NULL && lc->op == IR_COPY && lc->a.imm == 10);
  assert(rc != NULL && rc->op == IR_COPY && rc->a.imm == 20);
  assert(ir_inst_successor(lc) == NULL && ir_inst_successor(rc) == NULL);

  IrInst *phi = join_c->first;
  assert(phi != NULL && phi->op == IR_PHI && phi->nphi == 2);
  assert(phi->dest.temp != NULL);
  assert(phi->phi[0].block == left_c &&
         phi->phi[0].value.temp == lc->dest.temp);
  assert(phi->phi[1].block == right_c &&
         phi->phi[1].value.temp == rc->dest.temp);
  assert(phi->phi[0].block != left && phi->phi[1].block != right);
  assert(join_c->term == IR_JMP);
  IrInst *add = ir_inst_successor(phi);
  assert(add != NULL && add->op == IR_ADD);
  assert(add->a.temp == phi->dest.temp && add->b.imm == 1);
  assert(ir_inst_successor(add) == NULL);

  IrBlock *cont = join_c->target;
  assert(cont != NULL && cont->term == IR_RET);
  IrInst *down = cont->first;
  assert(down != NULL && down->op == IR_ADD);
  assert(down->a.temp == add->dest.temp && down->b.imm == 7);
  assert(ir_inst_successor(down) == NULL);
  assert(cont->value.temp == res.temp);
  assert(opt_pass_inline(m) == 0);
  ir_module_destroy(m);
}

static void test_stack_guard_callee_inline(void) {
  IrModule *m = ir_module_new();
  IrFunction *guarded = ir_function(m, "guarded", IR_W);
  IrValue x;
  assert(ir_param(guarded, "x", IR_W, &x) == 0);
  IrBlock *entry = ir_block(guarded, "entry");
  IrBlock *fail = ir_block(guarded, "fail");
  IrBlock *ok = ir_block(guarded, "ok");
  IrValue slot = ir_temp(guarded, IR_PTR);
  assert(ir_alloc(entry, slot, 16) == 0);
  IrValue init_args[1] = {slot};
  assert(ir_call(entry, ir_none(), "__qcc_stack_chk_guard_init", 1,
                 init_args) == 0);
  IrValue saved = ir_temp(guarded, IR_L);
  assert(ir_load_ext(entry, saved, slot, 8, 0) == 0);
  IrValue live = ir_temp(guarded, IR_L);
  assert(ir_call(entry, live, "__qcc_stack_chk_guard", 0, NULL) == 0);
  IrValue cmp = ir_temp(guarded, IR_W);
  assert(ir_append(entry, IR_NE, cmp, saved, live) == 0);
  assert(ir_jnz(entry, cmp, fail, ok) == 0);
  assert(ir_call(fail, ir_none(), "__stack_chk_fail", 0, NULL) == 0);
  assert(ir_ret(fail, ir_imm(IR_W, 0)) == 0);
  fail->value = ir_none();
  IrValue t = ir_temp(guarded, IR_W);
  assert(ir_append(ok, IR_ADD, t, x, ir_imm(IR_W, 1)) == 0);
  assert(ir_ret(ok, t) == 0);

  IrFunction *caller = ir_function(m, "gcaller", IR_W);
  IrBlock *cb = ir_block(caller, "entry");
  IrValue arg = ir_imm(IR_W, 41), cv = ir_temp(caller, IR_W);
  assert(ir_call(cb, cv, "guarded", 1, &arg) == 0);
  IrValue r = ir_temp(caller, IR_W);
  assert(ir_append(cb, IR_ADD, r, cv, ir_imm(IR_W, 5)) == 0);
  assert(ir_ret(cb, r) == 0);

  assert(ssa_verify(m) == 0);
  assert(opt_pass_inline(m) == 1);
  assert(ir_verify_function(caller) == 0);
  assert(ssa_verify(m) == 0);
  assert(count_calls_named(caller, "guarded") == 0);
  assert(count_calls_named(caller, "__stack_chk_fail") == 1);
  assert(count_calls_named(caller, "__qcc_stack_chk_guard") == 1);
  assert(count_calls_named(caller, "__qcc_stack_chk_guard_init") == 1);
  assert(count_calls(caller) == 3);
  assert(count_blocks(caller) == 5);
  assert(count_insts(caller) == 10);

  IrBlock *b0 = caller->first;
  assert(b0 != NULL && b0->first == NULL && b0->term == IR_JMP);
  IrBlock *entry_c = b0->target;
  IrBlock *fail_c = entry_c ? entry_c->target : NULL;
  IrBlock *ok_c = entry_c ? entry_c->otherwise : NULL;
  assert(entry_c != NULL && entry_c->term == IR_JNZ);
  assert(fail_c != NULL && ok_c != NULL && fail_c != ok_c);
  IrInst *i0 = entry_c->first;
  assert(i0 != NULL && i0->op == IR_ALLOC);
  i0 = ir_inst_successor(i0);
  assert(i0 != NULL && i0->op == IR_CALL &&
         strcmp(i0->callee, "__qcc_stack_chk_guard_init") == 0);
  i0 = ir_inst_successor(i0);
  assert(i0 != NULL && i0->op == IR_LOAD);
  i0 = ir_inst_successor(i0);
  assert(i0 != NULL && i0->op == IR_CALL &&
         strcmp(i0->callee, "__qcc_stack_chk_guard") == 0);
  i0 = ir_inst_successor(i0);
  assert(i0 != NULL && i0->op == IR_NE);
  assert(ir_inst_successor(i0) == NULL);
  assert(entry_c->value.temp == i0->dest.temp);

  IrInst *fc = fail_c->first;
  assert(fc != NULL && fc->op == IR_CALL &&
         strcmp(fc->callee, "__stack_chk_fail") == 0);
  IrInst *zero = ir_inst_successor(fc);
  assert(zero != NULL && zero->op == IR_COPY);
  assert(zero->a.temp == NULL && zero->a.imm == 0);
  assert(ir_inst_successor(zero) == NULL);
  assert(fail_c->term == IR_JMP);

  IrInst *ad = ok_c->first;
  assert(ad != NULL && ad->op == IR_ADD);
  assert(ad->a.temp == NULL && ad->a.imm == 41);
  assert(ad->b.temp == NULL && ad->b.imm == 1);
  assert(ir_inst_successor(ad) == NULL);
  assert(ok_c->term == IR_JMP);

  IrBlock *cont = fail_c->target;
  assert(cont != NULL && ok_c->target == cont && cont->term == IR_RET);
  IrInst *phi = cont->first;
  assert(phi != NULL && phi->op == IR_PHI && phi->nphi == 2);
  assert(phi->dest.temp == cv.temp);
  assert(phi->phi[0].block == fail_c &&
         phi->phi[0].value.temp == zero->dest.temp);
  assert(phi->phi[1].block == ok_c && phi->phi[1].value.temp == ad->dest.temp);
  IrInst *down = ir_inst_successor(phi);
  assert(down != NULL && down->op == IR_ADD);
  assert(down->a.temp == cv.temp && down->b.imm == 5);
  assert(ir_inst_successor(down) == NULL);
  assert(cont->value.temp == r.temp);
  assert(opt_pass_inline(m) == 0);
  ir_module_destroy(m);
}

static void test_skip_variadic(void) {
  IrModule *m = ir_module_new();
  IrFunction *vsum = ir_function(m, "vsum", IR_W);
  assert(ir_set_variadic(vsum, 1) == 0);
  IrBlock *vb = ir_block(vsum, "entry");
  IrValue x;
  assert(ir_param(vsum, "x", IR_W, &x) == 0);
  IrValue t = ir_temp(vsum, IR_W);
  assert(ir_append(vb, IR_ADD, t, x, ir_imm(IR_W, 1)) == 0);
  assert(ir_ret(vb, t) == 0);

  IrFunction *vcal = ir_function(m, "vcal", IR_W);
  assert(ir_set_variadic(vcal, 1) == 0);
  IrBlock *vcb = ir_block(vcal, "entry");
  assert(ir_ret(vcb, ir_imm(IR_W, 3)) == 0);

  IrFunction *caller = ir_function(m, "vcaller", IR_W);
  IrBlock *cb = ir_block(caller, "entry");
  IrValue va[2] = {ir_imm(IR_W, 5), ir_imm(IR_W, 7)};
  IrValue c1 = ir_temp(caller, IR_W);
  assert(ir_call_variadic(cb, c1, "vsum", 1, 2, va) == 0);
  IrValue c2 = ir_temp(caller, IR_W);
  assert(ir_call(cb, c2, "vcal", 0, NULL) == 0);
  IrValue r = ir_temp(caller, IR_W);
  assert(ir_append(cb, IR_ADD, r, c1, c2) == 0);
  assert(ir_ret(cb, r) == 0);

  assert(ssa_verify(m) == 0);
  assert(opt_pass_inline(m) == 0);
  assert(count_calls(caller) == 2);
  assert(count_calls(vsum) == 0 && count_calls(vcal) == 0);
  ir_module_destroy(m);
}

static void test_skip_indirect(void) {
  IrModule *m = ir_module_new();
  assert(ir_data_scalar(m, "target", 8, 0) == 0);

  IrFunction *wrap = ir_function(m, "wrap", IR_W);
  IrBlock *wb = ir_block(wrap, "entry");
  IrValue fp;
  assert(ir_param(wrap, "fp", IR_PTR, &fp) == 0);
  IrValue iarg = ir_imm(IR_W, 4);
  IrValue iv = ir_temp(wrap, IR_W);
  assert(ir_call_indirect(wb, iv, fp, 1, &iarg) == 0);
  assert(ir_ret(wb, iv) == 0);

  IrFunction *caller = ir_function(m, "icaller", IR_W);
  IrBlock *cb = ir_block(caller, "entry");
  IrValue ptr = ir_global("target", IR_PTR);
  IrValue cv = ir_temp(caller, IR_W);
  assert(ir_call(cb, cv, "wrap", 1, &ptr) == 0);
  assert(ir_ret(cb, cv) == 0);

  assert(ssa_verify(m) == 0);
  assert(opt_pass_inline(m) == 0);
  assert(count_calls(caller) == 1);
  assert(count_calls(wrap) == 1);
  ir_module_destroy(m);
}

static void test_skip_recursion(void) {
  IrModule *m = ir_module_new();

  IrFunction *rec = ir_function(m, "rec", IR_W);
  IrBlock *rb = ir_block(rec, "entry");
  IrValue rn;
  assert(ir_param(rec, "n", IR_W, &rn) == 0);
  IrValue rarg = ir_imm(IR_W, 0), rv = ir_temp(rec, IR_W);
  assert(ir_call(rb, rv, "rec", 1, &rarg) == 0);
  assert(ir_ret(rb, rv) == 0);

  IrFunction *even = ir_function(m, "even", IR_W);
  IrFunction *odd = ir_function(m, "odd", IR_W);
  IrBlock *eb = ir_block(even, "entry"), *ob = ir_block(odd, "entry");
  IrValue en, on;
  assert(ir_param(even, "n", IR_W, &en) == 0);
  assert(ir_param(odd, "n", IR_W, &on) == 0);
  IrValue earg = ir_imm(IR_W, 0), ev = ir_temp(even, IR_W);
  assert(ir_call(eb, ev, "odd", 1, &earg) == 0);
  assert(ir_ret(eb, ev) == 0);
  IrValue oarg = ir_imm(IR_W, 0), ov = ir_temp(odd, IR_W);
  assert(ir_call(ob, ov, "even", 1, &oarg) == 0);
  assert(ir_ret(ob, ov) == 0);

  IrFunction *crec = ir_function(m, "crec", IR_W);
  IrBlock *crb = ir_block(crec, "entry");
  IrValue carg = ir_imm(IR_W, 5), cv = ir_temp(crec, IR_W);
  assert(ir_call(crb, cv, "rec", 1, &carg) == 0);
  assert(ir_ret(crb, cv) == 0);

  IrFunction *cmut = ir_function(m, "cmut", IR_W);
  IrBlock *cmb = ir_block(cmut, "entry");
  IrValue marg = ir_imm(IR_W, 2), mv = ir_temp(cmut, IR_W);
  assert(ir_call(cmb, mv, "even", 1, &marg) == 0);
  assert(ir_ret(cmb, mv) == 0);

  assert(ssa_verify(m) == 0);
  assert(opt_pass_inline(m) == 0);
  assert(count_calls(rec) == 1);
  assert(count_calls(even) == 1);
  assert(count_calls(odd) == 1);
  assert(count_calls(crec) == 1);
  assert(count_calls(cmut) == 1);
  ir_module_destroy(m);
}

static void test_size_limit(void) {
  IrModule *m = ir_module_new();
  IrFunction *big = ir_function(m, "big", IR_W);
  IrBlock *bb = ir_block(big, "entry");
  IrValue last = ir_none();
  for (int k = 0; k < 41; k++) {
    last = ir_temp(big, IR_W);
    assert(last.temp != NULL);
    assert(ir_append(bb, IR_COPY, last, ir_imm(IR_W, k), ir_none()) == 0);
  }
  assert(ir_ret(bb, last) == 0);
  IrFunction *caller = ir_function(m, "bigcaller", IR_W);
  IrBlock *cb = ir_block(caller, "entry");
  IrValue cv = ir_temp(caller, IR_W);
  assert(ir_call(cb, cv, "big", 0, NULL) == 0);
  assert(ir_ret(cb, cv) == 0);
  assert(ssa_verify(m) == 0);
  assert(count_insts(big) == 41);
  assert(opt_pass_inline(m) == 0);
  assert(count_calls(caller) == 1);
  ir_module_destroy(m);

  m = ir_module_new();
  IrFunction *lim = ir_function(m, "lim", IR_W);
  IrBlock *lb = ir_block(lim, "entry");
  last = ir_none();
  for (int k = 0; k < 40; k++) {
    last = ir_temp(lim, IR_W);
    assert(ir_append(lb, IR_COPY, last, ir_imm(IR_W, k), ir_none()) == 0);
  }
  assert(ir_ret(lb, last) == 0);
  caller = ir_function(m, "limcaller", IR_W);
  cb = ir_block(caller, "entry");
  cv = ir_temp(caller, IR_W);
  assert(ir_call(cb, cv, "lim", 0, NULL) == 0);
  assert(ir_ret(cb, cv) == 0);
  assert(ssa_verify(m) == 0);
  assert(opt_pass_inline(m) == 1);
  assert(ir_verify_function(caller) == 0);
  assert(ssa_verify(m) == 0);
  assert(count_calls(caller) == 0);
  assert(count_insts(caller) == 40);
  ir_module_destroy(m);
}

static void test_const_global_and_returns_binding(void) {
  IrModule *m = ir_module_new();
  assert(ir_data_scalar(m, "g", 4, 7) == 0);
  assert(ir_data_scalar(m, "gp", 8, 0) == 0);

  IrFunction *la = ir_function(m, "loadadd", IR_W);
  IrBlock *lab = ir_block(la, "entry");
  IrValue pa, px;
  assert(ir_param(la, "p", IR_PTR, &pa) == 0);
  assert(ir_param(la, "x", IR_W, &px) == 0);
  IrValue v = ir_temp(la, IR_W), sum = ir_temp(la, IR_W);
  assert(ir_load(lab, v, pa) == 0);
  assert(ir_append(lab, IR_ADD, sum, v, px) == 0);
  assert(ir_ret(lab, sum) == 0);

  IrFunction *gc = ir_function(m, "gc", IR_W);
  IrBlock *gcb = ir_block(gc, "entry");
  IrValue gargs[2] = {ir_global("g", IR_PTR), ir_imm(IR_W, 42)};
  IrValue gcv = ir_temp(gc, IR_W);
  assert(ir_call(gcb, gcv, "loadadd", 2, gargs) == 0);
  IrValue gr = ir_temp(gc, IR_W);
  assert(ir_append(gcb, IR_ADD, gr, gcv, ir_imm(IR_W, 1)) == 0);
  assert(ir_ret(gcb, gr) == 0);

  IrFunction *id = ir_function(m, "ident", IR_W);
  IrBlock *idb = ir_block(id, "entry");
  IrValue ix;
  assert(ir_param(id, "x", IR_W, &ix) == 0);
  assert(ir_ret(idb, ix) == 0);
  IrFunction *ic = ir_function(m, "idcaller", IR_W);
  IrBlock *icb = ir_block(ic, "entry");
  IrValue iarg = ir_imm(IR_W, 9), icv = ir_temp(ic, IR_W);
  assert(ir_call(icb, icv, "ident", 1, &iarg) == 0);
  assert(ir_ret(icb, icv) == 0);

  IrFunction *crf = ir_function(m, "constret", IR_W);
  IrBlock *crb = ir_block(crf, "entry");
  assert(ir_ret(crb, ir_imm(IR_W, 123)) == 0);
  IrFunction *cc = ir_function(m, "ccaller", IR_W);
  IrBlock *ccb = ir_block(cc, "entry");
  IrValue ccv = ir_temp(cc, IR_W);
  assert(ir_call(ccb, ccv, "constret", 0, NULL) == 0);
  assert(ir_ret(ccb, ccv) == 0);

  IrFunction *pr = ir_function(m, "ptrret", IR_PTR);
  IrBlock *prb = ir_block(pr, "entry");
  assert(ir_ret(prb, ir_global("gp", IR_PTR)) == 0);
  IrFunction *pc = ir_function(m, "pcaller", IR_PTR);
  IrBlock *pcb = ir_block(pc, "entry");
  IrValue pcv = ir_temp(pc, IR_PTR);
  assert(ir_call(pcb, pcv, "ptrret", 0, NULL) == 0);
  assert(ir_ret(pcb, pcv) == 0);

  assert(ssa_verify(m) == 0);
  assert(opt_pass_inline(m) == 1);
  assert(ir_verify_function(gc) == 0);
  assert(ir_verify_function(ic) == 0);
  assert(ir_verify_function(cc) == 0);
  assert(ir_verify_function(pc) == 0);
  assert(ssa_verify(m) == 0);
  assert(count_calls(gc) == 0 && count_calls(ic) == 0 && count_calls(cc) == 0 &&
         count_calls(pc) == 0);

  IrInst *load = find_op(gc, IR_LOAD);
  assert(load != NULL);
  assert(load->a.temp == NULL && load->a.global != NULL);
  assert(strcmp(load->a.global, "g") == 0);
  IrInst *add42 = NULL;
  for (IrBlock *b = gc->first; b; b = ir_block_successor(b))
    for (IrInst *i = b->first; i; i = ir_inst_successor(i))
      if (i->op == IR_ADD && i->b.temp == NULL && i->b.imm == 42)
        add42 = i;
  assert(add42 != NULL);

  assert(icb->first == NULL);
  assert(icb->term == IR_JMP);
  IrBlock *iretb = find_ret_block(ic);
  assert(iretb != NULL && iretb->value.temp == NULL && iretb->value.imm == 9);
  assert(ccb->first == NULL);
  assert(ccb->term == IR_JMP);
  IrBlock *cretb = find_ret_block(cc);
  assert(cretb != NULL && cretb->value.temp == NULL && cretb->value.imm == 123);
  assert(pcb->first == NULL);
  assert(pcb->term == IR_JMP);
  IrBlock *pretb = find_ret_block(pc);
  assert(pretb != NULL && pretb->value.temp == NULL &&
         pretb->value.global != NULL);
  assert(strcmp(pretb->value.global, "gp") == 0);
  ir_module_destroy(m);
}

static void test_skip_asm_and_va(void) {
  IrModule *m = ir_module_new();
  assert(ir_add_asm_helper(m, "asmfn", "nop") == 0);
  IrFunction *asmfn = ir_function(m, "asmfn", IR_W);
  IrBlock *ab = ir_block(asmfn, "entry");
  assert(ir_ret(ab, ir_imm(IR_W, 1)) == 0);
  IrFunction *cas = ir_function(m, "casm", IR_W);
  IrBlock *cab = ir_block(cas, "entry");
  IrValue av = ir_temp(cas, IR_W);
  assert(ir_call(cab, av, "asmfn", 0, NULL) == 0);
  assert(ir_ret(cab, av) == 0);

  IrFunction *vaf = ir_function(m, "vafn", IR_VOID);
  IrBlock *vab = ir_block(vaf, "entry");
  IrValue ap;
  assert(ir_param(vaf, "ap", IR_PTR, &ap) == 0);
  assert(ir_vastart(vab, ap) == 0);
  assert(ir_vaend(vab, ap) == 0);
  assert(ir_ret(vab, ir_none()) == 0);
  assert(ir_data_scalar(m, "va_storage", 8, 0) == 0);
  IrFunction *cva = ir_function(m, "cvac", IR_VOID);
  IrBlock *cvab = ir_block(cva, "entry");
  IrValue p = ir_global("va_storage", IR_PTR);
  assert(ir_call(cvab, ir_none(), "vafn", 1, &p) == 0);
  assert(ir_ret(cvab, ir_none()) == 0);

  assert(ssa_verify(m) == 0);
  assert(opt_pass_inline(m) == 0);
  assert(count_calls(cas) == 1 && count_calls(cva) == 1);
  ir_module_destroy(m);
}

static void test_budget_cap(void) {
  IrModule *m = ir_module_new();
  IrFunction *nop = ir_function(m, "nop", IR_VOID);
  IrBlock *nb = ir_block(nop, "entry");
  IrValue x;
  assert(ir_param(nop, "x", IR_W, &x) == 0);
  IrValue t = ir_temp(nop, IR_W);
  assert(ir_append(nb, IR_ADD, t, x, ir_imm(IR_W, 1)) == 0);
  assert(ir_ret(nb, ir_none()) == 0);

  IrFunction *caller = ir_function(m, "budget", IR_VOID);
  IrBlock *cb = ir_block(caller, "entry");
  for (int k = 0; k < 230; k++) {
    IrValue arg = ir_imm(IR_W, k);
    assert(ir_call(cb, ir_none(), "nop", 1, &arg) == 0);
  }
  assert(ir_ret(cb, ir_none()) == 0);

  assert(ssa_verify(m) == 0);
  assert(opt_pass_inline(m) == 1);
  assert(ir_verify_function(caller) == 0);
  assert(ssa_verify(m) == 0);
  assert(count_calls(caller) == 30);
  assert(count_insts(caller) == 230);
  ir_module_destroy(m);
}

static void test_return_codes_and_external(void) {
  assert(opt_pass_inline(NULL) == -1);
  IrModule *empty = ir_module_new();
  assert(empty != NULL);
  assert(opt_pass_inline(empty) == 0);
  ir_module_destroy(empty);

  IrModule *m = ir_module_new();
  IrFunction *caller = ir_function(m, "extcaller", IR_W);
  IrBlock *cb = ir_block(caller, "entry");
  IrValue arg = ir_imm(IR_W, 4), v = ir_temp(caller, IR_W);
  assert(ir_call(cb, v, "external_fn", 1, &arg) == 0);
  assert(ir_ret(cb, v) == 0);
  assert(ssa_verify(m) == 0);
  assert(opt_pass_inline(m) == 0);
  assert(count_calls(caller) == 1);
  assert(ir_verify_function(caller) == 0);
  ir_module_destroy(m);
}

int main(void) {
  test_simple_add_inline();
  test_void_callee_inline();
  test_multiple_calls_and_continuation();
  test_multiblock_branch_inline();
  test_multiblock_phi_inline();
  test_stack_guard_callee_inline();
  test_skip_variadic();
  test_skip_indirect();
  test_skip_recursion();
  test_size_limit();
  test_const_global_and_returns_binding();
  test_skip_asm_and_va();
  test_budget_cap();
  test_return_codes_and_external();
  puts("test_opt_inline: ok");
  return 0;
}
