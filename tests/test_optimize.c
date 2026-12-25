#include "qcc/optimize.h"
#include "qcc/api.h"
#include "qcc/alloc.h"
#include "qcc/cfg.h"
#include "qcc/regalloc.h"
#include "qcc/ir_emit.h"
#include "qcc/ssa.h"
#include "qcc/analysis.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int log_calls[16], log_count;
static int pass_a(IrModule *m) { (void)m; log_calls[log_count++] = 1; return 0; }
static int pass_b(IrModule *m) { (void)m; log_calls[log_count++] = 2; return 0; }
static int pass_fail(IrModule *m) { (void)m; return -1; }

static char *dump_module(IrModule *m) {
  char *buf = NULL;
  size_t len = 0;
  FILE *f = open_memstream(&buf, &len);
  assert(f != NULL);
  assert(ir_dump(m, f) == 0);
  assert(fclose(f) == 0);
  return buf;
}

static void test_registry(void) {
  Optreg r;
  IrModule *m = ir_module_new();
  const char *pipe[] = {"a", "b"};
  assert(opt_registry_init(&r) == 0);
  assert(opt_registry_add(&r, "b", pass_b) == 0);
  assert(opt_registry_add(&r, "a", pass_a) == 0);
  assert(opt_registry_add(&r, "a", pass_a) < 0);
  assert(opt_registry_add(&r, "", pass_a) < 0);
  assert(opt_registry_add(&r, "nil", NULL) < 0);
  assert(opt_registry_find(&r, "a") != NULL);
  assert(opt_registry_find(&r, "missing") == NULL);
  assert(opt_registry_add(&r, "bad", pass_fail) == 0);
  assert(opt_registry_run_pass(&r, m, "missing") < 0);
  assert(opt_registry_run_pass(&r, m, "bad") < 0);
  log_count = 0;
  assert(opt_registry_run_pipeline(&r, m, pipe, 2) == 0);
  assert(log_count == 2 && log_calls[0] == 1 && log_calls[1] == 2);
  assert(opt_registry_run_pipeline(&r, m, pipe, 0) == 0);
  opt_registry_release(&r);
  assert(r.passes == NULL && r.count == 0);
  ir_module_destroy(m);
}

static int add_scratch(PassContext *ctx, IrFunction *f) {
  assert(pass_context_function(ctx) == f);
  assert(ir_temp_scratch(f).temp);
  IrValue x;
  assert(ir_param(f, "x", IR_W, &x) == 0);
  assert(ir_ret(f->first, x) == 0);
  return 1;
}

static void test_pass_scratch_cleanup(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "scratch", IR_W);
  Optreg r;
  assert(ir_block(f, "entry"));
  assert(opt_registry_init(&r) == 0);
  assert(opt_registry_add_func(&r, "scratch", add_scratch) == 0);
  assert(opt_registry_run_pass(&r, m, "scratch") == 0);
  assert(ir_temp_count(f) == 1 && ir_temp_id_limit(f) == 2);
  assert(ssa_verify(m) == 0);
  assert(opt_run_default(m) == 0);
  assert(ssa_verify(m) == 0);
  opt_registry_release(&r);
  ir_module_destroy(m);
}

static void test_float_immediate_folds(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "floating", IR_D);
  IrBlock *entry = ir_block(f, "entry"), *exit = ir_block(f, "exit");
  IrValue copy = ir_temp(f, IR_S), phi = ir_temp(f, IR_D);
  IrPhiArg arg = {.block = entry, .value = ir_imm(IR_D, 0)};
  assert(ir_append(entry, IR_COPY, copy, ir_imm(IR_S, 0), ir_none()) == 0);
  assert(ir_jmp(entry, exit) == 0);
  assert(ir_phi(exit, phi, 1, &arg) == 0);
  assert(ir_ret(exit, phi) == 0);
  assert(opt_pass_constfold(m) == 0);
  assert(entry->first && exit->first && exit->value.temp == phi.temp);
  ir_module_destroy(m);
}

static void test_rewrite_sweeps(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "rules", IR_W);
  IrBlock *b = ir_block(f, "entry");
  PassContext *ctx = pass_context_new(m);
  IrValue x, neg = ir_temp(f, IR_W), wide = ir_temp(f, IR_L);
  IrValue word = ir_temp(f, IR_W), mask = ir_temp(f, IR_W);
  IrValue diff = ir_temp(f, IR_W), div = ir_temp(f, IR_W);
  pass_context_set_function(ctx, f);
  assert(ir_param(f, "x", IR_W, &x) == 0);
  assert(ir_neg(b, neg, ir_imm(IR_W, 1)) == 0);
  assert(ir_ext(b, wide, neg, 1) == 0);
  assert(ir_trunc(b, word, wide) == 0);
  assert(ir_append(b, IR_AND, mask, word, x) == 0);
  assert(ir_append(b, IR_XOR, diff, mask, x) == 0);
  assert(ir_append(b, IR_DIV, div, ir_imm(IR_W, 3), diff) == 0);
  assert(ir_ret(b, div) == 0);
  assert(opt_pass_constfold_func(ctx, f) == 1);
  assert(b->first->op == IR_AND && b->first->a.imm == -1);
  assert(pass_context_changed(ctx));
  pass_context_set_changed(ctx, 0);
  assert(opt_pass_instcombine_func(ctx, f) == 1);
  assert(pass_context_changed(ctx));
  assert(b->first == b->last && b->first->op == IR_DIV);
  assert(!b->first->b.temp && b->first->b.imm == 0);
  pass_context_set_changed(ctx, 0);
  uint64_t version = f->version;
  assert(opt_pass_constfold_func(ctx, f) == 0);
  assert(opt_pass_instcombine_func(ctx, f) == 0);
  assert(!pass_context_changed(ctx) && f->version == version);
  assert(ssa_verify(m) == 0);
  pass_context_free(ctx);
  ir_module_destroy(m);
}

static void test_folding_and_instcombine(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "fold", IR_W);
  IrBlock *b = ir_block(f, "entry");
  IrValue x = ir_temp(f, IR_W), y = ir_temp(f, IR_W), z = ir_temp(f, IR_W);
  IrValue k = ir_temp(f, IR_W), zero = ir_imm(IR_W, 0);
  IrValue c = ir_temp(f, IR_W);
  assert(ir_append(b, IR_ADD, x, ir_imm(IR_W, 40), ir_imm(IR_W, 2)) == 0);
  assert(ir_append(b, IR_ADD, y, x, zero) == 0);
  assert(ir_append(b, IR_MUL, z, y, ir_imm(IR_W, 1)) == 0);
  assert(ir_append(b, IR_EQ, c, z, z) == 0);
  /* dead value */
  assert(ir_append(b, IR_MUL, k, x, ir_imm(IR_W, 3)) == 0);
  assert(ir_ret(b, c) == 0);
  assert(opt_pass_constfold(m) == 0);
  assert(opt_pass_instcombine(m) == 0);
  assert(opt_pass_dce(m) == 0);
  assert(ssa_verify(m) == 0);
  char *text = dump_module(m);
  assert(strstr(text, "ret 1") != NULL);
  assert(strstr(text, "add") == NULL && strstr(text, "mul") == NULL);
  free(text);
  ir_module_destroy(m);

  /* Logical right shift must not sign-extend a negative word value. */
  m = ir_module_new();
  f = ir_function(m, "shr_logic", IR_W);
  b = ir_block(f, "entry");
  IrValue shr = ir_temp(f, IR_W), sar = ir_temp(f, IR_L);
  assert(ir_append(b, IR_SHR, shr, ir_imm(IR_W, -1),
                   ir_imm(IR_W, 4)) == 0);
  assert(ir_append(b, IR_SAR, sar, ir_imm(IR_L, -1),
                   ir_imm(IR_L, 4)) == 0);
  assert(ir_ret(b, shr) == 0);
  assert(opt_pass_constfold(m) == 0);
  text = dump_module(m);
  assert(strstr(text, "ret 268435455") != NULL);
  assert(strstr(text, "sar -1, 4") == NULL);
  free(text);
  ir_module_destroy(m);
}

static void test_copyprop(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "cp", IR_W);
  IrBlock *b = ir_block(f, "entry");
  IrValue xv;
  assert(ir_param(f, "x", IR_W, &xv) == 0);
  IrValue y = ir_temp(f, IR_W), z = ir_temp(f, IR_W);
  assert(ir_append(b, IR_COPY, y, xv, ir_none()) == 0);
  assert(ir_append(b, IR_ADD, z, y, ir_imm(IR_W, 5)) == 0);
  assert(ir_ret(b, z) == 0);
  assert(opt_pass_copyprop(m) == 0);
  assert(ssa_verify(m) == 0);
  char *text = dump_module(m);
  assert(strstr(text, "copy") == NULL);
  assert(strstr(text, "add %t0, 5") != NULL);
  free(text);
  ir_module_destroy(m);

  /* Retagged pointer copies still propagate only when the source is a
     non-temp pointer value, and copyprop rejects self replacement. */
  m = ir_module_new();
  f = ir_function(m, "cp2", IR_L);
  b = ir_block(f, "entry");
  IrValue p = ir_temp(f, IR_L), q = ir_temp(f, IR_PTR);
  assert(ir_data_scalar(m, "g", 8, 0) == 0);
  assert(ir_append(b, IR_COPY, q, ir_global("g", IR_PTR), ir_none()) == 0);
  assert(ir_append(b, IR_COPY, p, q, ir_none()) == 0);
  assert(ir_ret(b, p) == 0);
  assert(opt_pass_copyprop(m) == 0);
  assert(ssa_verify(m) == 0);
  ir_module_destroy(m);
}

static void test_cfg_simplify(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "simp", IR_W);
  IrBlock *entry = ir_block(f, "entry"), *t = ir_block(f, "t");
  IrBlock *d = ir_block(f, "d"), *join = ir_block(f, "join");
  IrValue c = ir_temp(f, IR_W), p = ir_temp(f, IR_W);
  IrPhiArg args[2];
  args[0].block = t; args[0].value = ir_imm(IR_W, 10);
  args[1].block = d; args[1].value = ir_imm(IR_W, 20);
  assert(ir_append(entry, IR_COPY, c, ir_imm(IR_W, 1), ir_none()) == 0);
  assert(ir_jnz(entry, c, t, d) == 0);
  assert(ir_jmp(t, join) == 0);
  assert(ir_jmp(d, join) == 0);
  assert(ir_phi(join, p, 2, args) == 0);
  assert(ir_ret(join, p) == 0);

  Cfg *cfg = NULL;
  assert(cfg_create(f, &cfg) == 0);
  assert(cfg->count == 4 && cfg->reachable == 4);
  size_t *idom = NULL;
  assert(cfg_dominators(cfg, &idom) == 0);
  assert(cfg_dominates(cfg, idom, entry, join));
  assert(!cfg_dominates(cfg, idom, t, d));
  free(idom);
  cfg_destroy(cfg);

  /* Fold the constant branch through copy propagation, then remove the
     unreachable arm and its phi incoming edge. */
  assert(opt_pass_copyprop(m) == 0);
  assert(opt_pass_cfg_simplify(m) == 0);
  assert(ssa_verify(m) == 0);
  char *text = dump_module(m);
  assert(strstr(text, "@d") == NULL);
  assert(strstr(text, "@t") != NULL);
  assert(strstr(text, "jnz") == NULL);
  assert(strstr(text, "@d:") == NULL);
  free(text);

  /* A directly-constant condition folds in cfg-simplify as well. */
  IrModule *m2 = ir_module_new();
  IrFunction *f2 = ir_function(m2, "c", IR_W);
  IrBlock *e2 = ir_block(f2, "entry"), *t2 = ir_block(f2, "t");
  IrBlock *d2 = ir_block(f2, "d");
  assert(ir_jnz(e2, ir_imm(IR_W, 0), t2, d2) == 0);
  assert(ir_ret(t2, ir_imm(IR_W, 1)) == 0);
  assert(ir_ret(d2, ir_imm(IR_W, 2)) == 0);
  assert(opt_pass_cfg_simplify(m2) == 0);
  assert(ssa_verify(m2) == 0);
  text = dump_module(m2);
  assert(strstr(text, "@t") == NULL);
  assert(strstr(text, "@d") != NULL);
  assert(strstr(text, "ret 2") != NULL);
  free(text);
  ir_module_destroy(m2);
  ir_module_destroy(m);
}

static IrModule *build_diamond(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "diamond", IR_W);
  IrBlock *entry = ir_block(f, "entry"), *t = ir_block(f, "t");
  IrBlock *e = ir_block(f, "e"), *merge = ir_block(f, "merge");
  IrValue pv;
  assert(ir_param(f, "x", IR_W, &pv) == 0);
  IrValue slot = ir_temp(f, IR_PTR);
  IrValue xv = ir_temp(f, IR_W), c = ir_temp(f, IR_W);
  IrValue a = ir_temp(f, IR_W), a2 = ir_temp(f, IR_W);
  IrValue b = ir_temp(f, IR_W), b2 = ir_temp(f, IR_W);
  IrValue r = ir_temp(f, IR_W);
  assert(ir_alloc(entry, slot, 4) == 0);
  assert(ir_store(entry, pv, slot) == 0);
  assert(ir_load(entry, xv, slot) == 0);
  assert(ir_append(entry, IR_GT, c, xv, ir_imm(IR_W, 0)) == 0);
  assert(ir_jnz(entry, c, t, e) == 0);
  assert(ir_load(t, a, slot) == 0);
  assert(ir_append(t, IR_ADD, a2, a, ir_imm(IR_W, 1)) == 0);
  assert(ir_store(t, a2, slot) == 0);
  assert(ir_jmp(t, merge) == 0);
  assert(ir_load(e, b, slot) == 0);
  assert(ir_append(e, IR_SUB, b2, b, ir_imm(IR_W, 1)) == 0);
  assert(ir_store(e, b2, slot) == 0);
  assert(ir_jmp(e, merge) == 0);
  assert(ir_load(merge, r, slot) == 0);
  assert(ir_ret(merge, r) == 0);
  return m;
}

static void test_mem2reg(void) {
  IrModule *m = build_diamond();
  assert(ssa_verify(m) == 0);
  assert(opt_pass_mem2reg(m) == 0);
  assert(ssa_verify(m) == 0);
  char *text = dump_module(m);
  assert(strstr(text, "alloc") == NULL);
  assert(strstr(text, "load") == NULL);
  assert(strstr(text, "store") == NULL);
  assert(strstr(text, "phi @t:") != NULL);
  assert(strstr(text, ", @e:") != NULL);
  free(text);
  ir_module_destroy(m);
}

static void test_mem2reg_escape(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "esc", IR_W);
  IrBlock *entry = ir_block(f, "entry");
  IrValue pv;
  assert(ir_param(f, "x", IR_W, &pv) == 0);
  IrValue slot = ir_temp(f, IR_PTR), r = ir_temp(f, IR_W);
  assert(ir_alloc(entry, slot, 4) == 0);
  assert(ir_store(entry, pv, slot) == 0);
  assert(ir_call(entry, ir_none(), "sink", 1, &slot) == 0);
  assert(ir_load(entry, r, slot) == 0);
  assert(ir_ret(entry, r) == 0);
  assert(ssa_verify(m) == 0);
  assert(opt_pass_mem2reg(m) == 0);
  assert(ssa_verify(m) == 0);
  char *text = dump_module(m);
  assert(strstr(text, "alloc") != NULL);
  assert(strstr(text, "load") != NULL);
  assert(strstr(text, "store") != NULL);
  assert(strstr(text, "call $sink") != NULL);
  free(text);
  ir_module_destroy(m);
}

static void test_ssa_dominance(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "bad", IR_W);
  IrBlock *entry = ir_block(f, "entry"), *a = ir_block(f, "a");
  IrBlock *b = ir_block(f, "b");
  IrValue pv;
  assert(ir_param(f, "c", IR_W, &pv) == 0);
  IrValue v = ir_temp(f, IR_W);
  assert(ir_jnz(entry, pv, a, b) == 0);
  assert(ir_append(a, IR_ADD, v, ir_imm(IR_W, 1), ir_imm(IR_W, 2)) == 0);
  assert(ir_jmp(a, a) == 0);
  assert(ir_ret(b, v) == 0);
  assert(ssa_verify(m) < 0);
  ir_module_destroy(m);

  /* A valid diamond with a phi passes. */
  m = build_diamond();
  assert(ssa_verify(m) == 0);
  ir_module_destroy(m);

  /* A join phi missing one predecessor edge is rejected. */
  m = ir_module_new();
  f = ir_function(m, "badphi", IR_W);
  IrBlock *e = ir_block(f, "entry"), *t = ir_block(f, "t");
  IrBlock *u = ir_block(f, "u"), *j = ir_block(f, "join");
  IrValue c = ir_temp(f, IR_W), pv2 = ir_temp(f, IR_W);
  IrPhiArg arg;
  assert(ir_append(e, IR_COPY, c, ir_imm(IR_W, 1), ir_none()) == 0);
  assert(ir_jnz(e, c, t, u) == 0);
  assert(ir_jmp(t, j) == 0);
  assert(ir_jmp(u, j) == 0);
  arg.block = t;
  arg.value = ir_imm(IR_W, 4);
  assert(ir_phi(j, pv2, 1, &arg) == 0);
  assert(ir_ret(j, pv2) == 0);
  assert(ssa_verify(m) < 0);
  ir_module_destroy(m);
}

static void test_mutation_helpers(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "mut", IR_VOID);
  IrBlock *e = ir_block(f, "entry"), *n = ir_block(f, "next");
  IrValue d = ir_temp(f, IR_W), s = ir_imm(IR_W, 3);
  IrInst *phi;
  phi = ir_phi_front(e, d, 0, NULL);
  assert(phi != NULL);
  assert(ir_phi_front(e, ir_temp(f, IR_W), 1, NULL) == NULL);
  assert(ir_phi_add_arg(e, phi, e, s) == 0);
  assert(ir_phi_add_arg(e, phi, e, s) < 0);
  assert(ir_phi_add_arg(e, phi, n, ir_imm(IR_L, 1)) < 0);
  assert(ir_phi_remove_arg(e, phi, n) < 0);
  assert(ir_phi_remove_arg(e, phi, e) == 0);
  IrInstH erased = ir_inst_handle(e, phi);
  assert(erased && ir_erase_inst(e, phi) == 0);
  assert(!ir_inst_from_handle(e, erased));
  assert(ir_replace_uses(f, d.temp, ir_imm(IR_L, 1)) < 0);
  IrInst *copy;
  IrValue t = ir_temp(f, IR_W);
  assert(ir_append(e, IR_COPY, t, s, ir_none()) == 0);
  copy = e->first;
  assert(ir_replace_inst(e, copy, t) < 0);
  assert(ir_replace_inst(e, copy, ir_imm(IR_W, 9)) == 0);
  assert(e->first == NULL);
  assert(ir_jmp(e, n) == 0);
  assert(ir_fold_jnz(e, 1) < 0);
  assert(ir_jmp(n, n) == 0);
  assert(ir_block_remove(f, n) == 0);
  assert(f->first == e && f->last == e);
  ir_module_destroy(m);
}

static IrFunction *private_fn(IrModule *m, const char *name) {
  IrFunction *f = ir_function(m, name, IR_VOID);
  assert(f && ir_set_export(f, 0) == 0);
  assert(ir_block(f, "entry"));
  return f;
}

static void test_global_dce(void) {
  IrModule *m = ir_module_new();
  Optreg registry;
  assert(opt_registry_init(&registry) == 0);
  assert(opt_register_defaults(&registry) == 0);
  const OptPass *pass = opt_registry_find(&registry, "global-dce");
  assert(pass && pass->run_module == opt_pass_global_dce);
  pass = opt_registry_find(&registry, "loop-vectorize");
  assert(pass && pass->run_func == opt_pass_loop_vectorize_func);
  pass = opt_registry_find(&registry, "loop-unroll");
  assert(pass && pass->run_func == opt_pass_loop_unroll_func);
  assert(opt_pass_global_dce(NULL) < 0);
  assert(opt_pass_global_dce(m) == 0);

  /* No main: exported library entry points must still be roots. */
  IrFunction *a = private_fn(m, "dead_a");
  IrFunction *helper = private_fn(m, "helper");
  IrFunction *api = ir_function(m, "api", IR_PTR);
  IrBlock *entry = ir_block(api, "entry");
  IrFunction *callback = private_fn(m, "callback");
  IrFunction *b = private_fn(m, "dead_b");
  assert(ir_call(a->first, ir_none(), "dead_b", 0, NULL) == 0);
  assert(ir_call(b->first, ir_none(), "dead_a", 0, NULL) == 0);
  assert(ir_ret(a->first, ir_none()) == 0);
  assert(ir_ret(b->first, ir_none()) == 0);

  assert(ir_data_string(m, "unused", 7));
  const char *str = ir_data_string(m, "live", 5);
  assert(str);
  IrValue arg = ir_global(str, IR_PTR);
  assert(ir_call(helper->first, ir_none(), "external", 1, &arg) == 0);
  assert(ir_ret(helper->first, ir_none()) == 0);
  assert(ir_call(entry, ir_none(), "helper", 0, NULL) == 0);
  assert(ir_call_indirect(entry, ir_none(), ir_global("callback", IR_PTR),
                          0, NULL) == 0);
  assert(ir_ret(callback->first, ir_none()) == 0);
  assert(ir_data_scalar(m, "result", 4, 42) == 0);
  assert(ir_ret(entry, ir_global("result", IR_PTR)) == 0);
  assert(ir_data_scalar(m, "dead_tail", 4, 0) == 0);

  assert(opt_registry_run_pass(&registry, m, "global-dce") == 0);
  assert(m->first == helper && ir_func_successor(helper) == api && ir_func_successor(api) == callback);
  assert(m->last == callback && !ir_func_successor(callback));
  assert(m->data_count == 2 && m->data_first->name == str);
  assert(ir_data_successor(m->data_first) == m->data_last && !ir_data_successor(m->data_last));
  assert(!strcmp(m->data_last->name, "result"));
  assert(ssa_verify(m) == 0);
  assert(opt_pass_global_dce(m) == 0);
  assert(m->data_count == 2 && m->last == callback);
  opt_registry_release(&registry);
  ir_module_destroy(m);
}

static void test_global_phi(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "choose", IR_PTR);
  IrBlock *entry = ir_block(f, "entry");
  IrBlock *left = ir_block(f, "left"), *right = ir_block(f, "right");
  IrBlock *exit = ir_block(f, "exit");
  IrValue cond, result = ir_temp(f, IR_PTR);
  assert(ir_param(f, "cond", IR_W, &cond) == 0);
  assert(ir_jnz(entry, cond, left, right) == 0);
  assert(ir_jmp(left, exit) == 0 && ir_jmp(right, exit) == 0);
  assert(ir_data_scalar(m, "x", 4, 1) == 0);
  assert(ir_data_scalar(m, "y", 4, 2) == 0);
  IrPhiArg args[] = {{left, ir_global("x", IR_PTR)},
                     {right, ir_global("y", IR_PTR)}};
  assert(ir_phi_front(exit, result, 2, args));
  assert(ir_ret(exit, result) == 0);
  assert(opt_pass_global_dce(m) == 0 && m->data_count == 2);
  assert(ir_set_export(f, 0) == 0);
  assert(opt_pass_global_dce(m) == 0);
  assert(!m->first && !m->last && !m->data_first && !m->data_last);
  assert(m->data_count == 0);
  ir_module_destroy(m);
}

static void test_global_initializers(void) {
  IrModule *m = ir_module_new();
  char bytes[8] = {0};
  IrFunction *target = private_fn(m, "target");
  assert(ir_ret(target->first, ir_none()) == 0);
  assert(ir_data_blob(m, "table", 8, bytes, sizeof bytes) == 0);
  assert(ir_data_blob(m, "slot", 8, bytes, sizeof bytes) == 0);
  assert(ir_data_export(m, "table") == 0);
  assert(ir_data_patch(m, "table", 0, "slot", 0) == 0);
  assert(ir_data_patch(m, "slot", 0, "target", 0) == 0);
  assert(ir_data_blob(m, "cycle", 8, bytes, sizeof bytes) == 0);
  assert(ir_data_patch(m, "cycle", 0, "cycle", 0) == 0);
  assert(opt_run_default(m) == 0);
  assert(m->first == target && m->data_count == 2);
  assert(!ir_data_lookup(m, "cycle"));
  assert(ir_data_lookup(m, "slot"));
  ir_module_destroy(m);

  m = ir_module_new();
  assert(ir_data_string(m, "dead", 5));
  const char *live = ir_data_string(m, "live", 5);
  assert(ir_data_export(m, live) == 0);
  assert(opt_pass_global_dce(m) == 0);
  assert(m->data_count == 1);
  const char *next = ir_data_string(m, "new", 4);
  assert(next && strcmp(next, live) && m->data_last->name == next);
  ir_module_destroy(m);
}

static int phi_has_pred(IrBlock *block, IrBlock *pred) {
  IrInst *i;
  for (i = block->first; i && i->op == IR_PHI; i = ir_inst_successor(i))
    for (size_t k = 0; k < i->nphi; k++)
      if (i->phi[k].block == pred)
        return 1;
  return 0;
}

static void test_cfg_queries_and_critical_edges(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "crit", IR_W);
  IrBlock *entry = ir_block(f, "entry"), *a = ir_block(f, "a");
  IrBlock *b = ir_block(f, "b"), *c = ir_block(f, "c");
  IrBlock *join = ir_block(f, "join");
  Cfg *cfg = NULL;
  CfgEdgePair *pairs = NULL;
  size_t count = 0;

  assert(ir_jnz(entry, ir_imm(IR_W, 1), a, b) == 0);
  assert(ir_jnz(a, ir_imm(IR_W, 1), join, c) == 0);
  assert(ir_jmp(b, join) == 0);
  assert(ir_ret(c, ir_imm(IR_W, 0)) == 0);
  assert(ir_ret(join, ir_imm(IR_W, 0)) == 0);
  assert(cfg_create(f, &cfg) == 0);
  CfgNode *an = cfg_node(cfg, a);
  CfgNode *jn = cfg_node(cfg, join);
  assert(an && jn);
  assert(cfg_succ_count(an) == 2);
  assert(cfg_pred_count(jn) == 2);
  assert(cfg_pred_at(jn, 0) != cfg_pred_at(jn, 1));
  assert(cfg_succ_at(an, 0) != cfg_succ_at(an, 1));
  assert(cfg_edge_exists(cfg, a, join) == 1);
  assert(cfg_edge_exists(cfg, a, b) == 0);
  int saw_a = 0, saw_b = 0;
  for (size_t k = 0; k < cfg_pred_count(jn); k++) {
    IrBlock *p = cfg_pred_at(jn, k);
    if (p == a) saw_a = 1;
    if (p == b) saw_b = 1;
  }
  assert(saw_a && saw_b);

  assert(cfg_critical_edges(cfg, &pairs, &count) == 0);
  assert(count == 1);
  assert(pairs && pairs[0].from == a && pairs[0].to == join);
  free(pairs);
  pairs = NULL;

  assert(ir_fold_jnz(a, 1) == 0);
  assert(cfg_refresh(cfg) == 0);
  assert(cfg_node(cfg, c)->reachable == 0);
  assert(cfg_node(cfg, join)->reachable == 1);
  assert(cfg_succ_count(cfg_node(cfg, a)) == 1);
  assert(cfg_edge_exists(cfg, a, join) == 1);
  assert(cfg_edge_exists(cfg, a, c) == 0);
  assert(cfg_critical_edges(cfg, &pairs, &count) == 0);
  assert(count == 0 && pairs == NULL);
  cfg_destroy(cfg);
  ir_module_destroy(m);
}

static void test_cfg_mutations(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "split", IR_W);
  IrBlock *entry = ir_block(f, "entry"), *b1 = ir_block(f, "b1");
  IrBlock *b2 = ir_block(f, "b2"), *join = ir_block(f, "join");
  IrValue v = ir_temp(f, IR_W), pv = ir_temp(f, IR_W);
  IrPhiArg args[2];
  IrBlock *tail = NULL;
  Cfg *cfg = NULL;

  assert(ir_jnz(entry, ir_imm(IR_W, 1), b1, b2) == 0);
  assert(ir_append(b1, IR_COPY, v, ir_imm(IR_W, 7), ir_none()) == 0);
  assert(ir_jmp(b1, join) == 0);
  assert(ir_jmp(b2, join) == 0);
  args[0].block = b1;
  args[0].value = ir_imm(IR_W, 7);
  args[1].block = b2;
  args[1].value = ir_imm(IR_W, 9);
  assert(ir_phi(join, pv, 2, args) == 0);
  assert(ir_ret(join, pv) == 0);
  IrInst *first = b1->first;
  assert(ir_split_block(b1, first, &tail) == 0);
  assert(tail && tail->function == f);
  assert(b1->term == IR_JMP && b1->target == tail);
  assert(tail->first == first && tail->term == IR_JMP && tail->target == join);
  assert(phi_has_pred(join, tail));
  assert(!phi_has_pred(join, b1));
  assert(ssa_verify(m) == 0);
  assert(cfg_create(f, &cfg) == 0);
  assert(cfg->count == 5);
  assert(cfg_edge_exists(cfg, b1, tail));
  assert(cfg_edge_exists(cfg, tail, join));
  assert(!cfg_edge_exists(cfg, b1, join));
  cfg_destroy(cfg);
  cfg = NULL;

  assert(ir_merge_blocks(b1, tail) == 0);
  assert(b1->term == IR_JMP && b1->target == join);
  assert(b1->first == first);
  assert(phi_has_pred(join, b1));
  assert(!phi_has_pred(join, tail));
  assert(ssa_verify(m) == 0);
  assert(cfg_create(f, &cfg) == 0);
  assert(cfg->count == 4);
  cfg_destroy(cfg);
  cfg = NULL;

  IrValue p2 = ir_temp(f, IR_W);
  IrInst *phi = ir_phi_front(b2, p2, 0, NULL);
  assert(phi != NULL);
  assert(ir_split_block(b2, phi, &tail) < 0);
  ir_module_destroy(m);

  /* Edge splitting on one arm of a branch and phi predecessor retagging. */
  m = ir_module_new();
  f = ir_function(m, "edge", IR_W);
  entry = ir_block(f, "entry");
  IrBlock *a = ir_block(f, "a"), *b = ir_block(f, "b");
  IrBlock *c = ir_block(f, "c"), *j = ir_block(f, "j");
  IrValue edge_pv = ir_temp(f, IR_W);
  assert(ir_jnz(entry, ir_imm(IR_W, 1), a, b) == 0);
  assert(ir_jnz(a, ir_imm(IR_W, 1), j, c) == 0);
  assert(ir_jmp(b, j) == 0);
  assert(ir_ret(c, ir_imm(IR_W, 0)) == 0);
  IrPhiArg eargs[2];
  eargs[0].block = a;
  eargs[0].value = ir_imm(IR_W, 1);
  eargs[1].block = b;
  eargs[1].value = ir_imm(IR_W, 2);
  assert(ir_phi(j, edge_pv, 2, eargs) == 0);
  assert(ir_ret(j, edge_pv) == 0);
  assert(ir_split_edge(a, j, &tail) == 0);
  assert(a->target == tail && a->otherwise == c);
  assert(tail->term == IR_JMP && tail->target == j);
  assert(phi_has_pred(j, tail));
  assert(!phi_has_pred(j, a));
  assert(ssa_verify(m) == 0);
  assert(ir_split_edge(a, b, &tail) < 0);
  ir_module_destroy(m);

  /* Both arms to the same target do not form a single splittable edge. */
  m = ir_module_new();
  f = ir_function(m, "same", IR_VOID);
  entry = ir_block(f, "entry");
  b = ir_block(f, "same_target");
  assert(ir_jnz(entry, ir_imm(IR_W, 1), b, b) == 0);
  assert(ir_ret(b, ir_none()) == 0);
  assert(ir_split_edge(entry, b, &tail) < 0);
  ir_module_destroy(m);

  /* Merge a linear pair of blocks. */
  m = ir_module_new();
  f = ir_function(m, "merge", IR_W);
  entry = ir_block(f, "entry");
  a = ir_block(f, "a");
  b = ir_block(f, "b");
  IrValue mv = ir_temp(f, IR_W);
  assert(ir_jmp(entry, a) == 0);
  assert(ir_append(a, IR_COPY, mv, ir_imm(IR_W, 5), ir_none()) == 0);
  assert(ir_jmp(a, b) == 0);
  assert(ir_ret(b, mv) == 0);
  assert(ir_merge_blocks(entry, a) == 0);
  assert(f->first == entry && ir_block_successor(entry) == b && f->last == b);
  assert(entry->term == IR_JMP && entry->target == b);
  assert(entry->first && entry->first->op == IR_COPY);
  assert(ir_merge_blocks(b, entry) < 0);
  ir_module_destroy(m);
}


static void test_execution_stats(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "stats", IR_W);
  IrBlock *entry = ir_block(f, "entry");
  Optreg r;
  OptRunStats stats;
  const char *pipe[] = { "a", "b" };
  const char *fail_pipe[] = { "a", "bad", "b" };
  assert(ir_ret(entry, ir_imm(IR_W, 0)) == 0);
  assert(opt_registry_init(&r) == 0);
  assert(opt_registry_add(&r, "a", pass_a) == 0);
  assert(opt_registry_add(&r, "b", pass_b) == 0);
  assert(opt_registry_add(&r, "bad", pass_fail) == 0);

  stats.executed = 99;
  log_count = 0;
  assert(opt_registry_run_pass_with(&r, m, "a", &stats) == 0);
  assert(stats.executed == 1 && log_count == 1 && log_calls[0] == 1);
  assert(opt_registry_run_pass_with(&r, m, "missing", &stats) < 0);
  assert(stats.executed == 0);

  log_count = 0;
  assert(opt_registry_run_pipeline_with(&r, m, pipe, 2, &stats) == 0);
  assert(stats.executed == 2 && log_count == 2);
  assert(log_calls[0] == 1 && log_calls[1] == 2);
  assert(opt_registry_run_pipeline_with(&r, m, fail_pipe, 3, &stats) < 0);
  assert(stats.executed == 2 && log_count == 3);
  opt_registry_release(&r);
  ir_module_destroy(m);
}

static void test_checked_allocations(void) {
  size_t out = 0;
  size_t max = (size_t)-1;
  assert(qcc_size_mul(max, 2, &out) < 0);
  assert(qcc_size_mul(4, 8, &out) == 0 && out == 32);
  assert(qcc_size_add(max, 1, &out) < 0);
  assert(qcc_size_add(10, 20, &out) == 0 && out == 30);
  assert(qcc_calloc_array(max, 2) == NULL);
  assert(qcc_malloc_array(max, 2) == NULL);
  assert(qcc_realloc_array(NULL, max, 2) == NULL);
  void *p = qcc_calloc_array(16, sizeof(size_t));
  assert(p != NULL);
  memset(p, 0, 16 * sizeof(size_t));
  p = qcc_realloc_array(p, 32, sizeof(size_t));
  assert(p != NULL);
  free(p);
}

static void test_large_cfg_and_sparse_frontiers(void) {
  enum { BLOCKS = 512 };
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "chain", IR_W);
  IrBlock *entry = ir_block(f, "b0");
  IrBlock *prev = entry;
  Cfg *cfg = NULL;
  size_t *idom = NULL;
  for (int i = 1; i < BLOCKS; i++) {
    char name[32];
    snprintf(name, sizeof name, "b%d", i);
    IrBlock *b = ir_block(f, name);
    assert(b != NULL);
    assert(ir_jmp(prev, b) == 0);
    prev = b;
  }
  assert(ir_ret(prev, ir_imm(IR_W, 0)) == 0);
  assert(cfg_create(f, &cfg) == 0);
  assert(cfg->count == (size_t)BLOCKS && cfg->reachable == (size_t)BLOCKS);
  for (int i = 0; i < BLOCKS; i++) {
    IrBlock *b = cfg->nodes[i].block;
    CfgNode *n = cfg_node(cfg, b);
    assert(cfg_node_index(cfg, b) == (size_t)i);
    assert(n == &cfg->nodes[i]);
    assert(cfg_pred_count(n) == (i == 0 ? 0u : 1u));
    assert(cfg_succ_count(n) == (i == BLOCKS - 1 ? 0u : 1u));
    if (i > 0)
      assert(cfg_pred_at(n, 0) == cfg->nodes[i - 1].block);
    if (i + 1 < BLOCKS)
      assert(cfg_succ_at(n, 0) == cfg->nodes[i + 1].block);
  }
  assert(cfg_dominators(cfg, &idom) == 0);
  for (int i = 0; i < BLOCKS; i++)
    assert(idom[i] == (size_t)(i == 0 ? 0 : i - 1));
  for (int i = 0; i + 1 < BLOCKS; i++)
    assert(cfg_edge_exists(cfg, cfg->nodes[i].block,
      cfg->nodes[i + 1].block));
  /* Invalid IR causes cfg_refresh to fail without corrupting the snapshot. */
  IrBlock *broken = ir_block(f, "broken");
  assert(broken != NULL);
  assert(ir_ret(broken, ir_imm(IR_W, 0)) == 0);
  assert(broken->term == IR_RET);
  broken->term = (IrTerm)0;
  assert(cfg_refresh(cfg) < 0);
  assert(cfg->count == (size_t)BLOCKS);
  assert(cfg_node_index(cfg, cfg->nodes[BLOCKS - 1].block) ==
    (size_t)(BLOCKS - 1));
  broken->term = IR_RET;
  assert(ir_block_remove(f, broken) == 0);
  assert(cfg_refresh(cfg) == 0);
  assert(cfg->count == (size_t)BLOCKS);
  free(idom);
  cfg_destroy(cfg);
  ir_module_destroy(m);
}

static void test_regalloc_classes_and_interference(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "ra_interf", IR_W);
  IrBlock *entry = ir_block(f, "entry");
  IrValue p, t1, t2, t3, out;
  RegAllocResult *ra = NULL;
  assert(f && entry);
  assert(ir_param(f, "p", IR_W, &p) == 0);
  t1 = ir_temp(f, IR_W);
  t2 = ir_temp(f, IR_W);
  t3 = ir_temp(f, IR_W);
  out = ir_temp(f, IR_W);
  assert(ir_append(entry, IR_ADD, t1, p, ir_imm(IR_W, 1)) == 0);
  assert(ir_append(entry, IR_ADD, t2, p, ir_imm(IR_W, 2)) == 0);
  assert(ir_append(entry, IR_ADD, t3, t1, t2) == 0);
  assert(ir_append(entry, IR_COPY, out, t3, ir_none()) == 0);
  assert(ir_ret(entry, out) == 0);
  assert(regalloc_type_class(IR_W) == 0);
  assert(regalloc_type_class(IR_L) == 1);
  assert(regalloc_type_class(IR_PTR) == 1);
  assert(regalloc_type_class(IR_S) == 2);
  assert(regalloc_type_class(IR_D) == 3);
  assert(regalloc_type_class(IR_VOID) < 0);

  assert(regalloc_compute(f, 0, &ra) == 0 && ra != NULL);
  assert(ra->ntemps == ir_temp_id_limit(f));
  assert(ra->classes[ir_temp_id(p.temp)] == 0);
  assert(ra->colors[ir_temp_id(t1.temp)] != REGALLOC_NO_COLOR);
  assert(ra->colors[ir_temp_id(t2.temp)] != REGALLOC_NO_COLOR);
  /* p, t1 and t2 are simultaneously live with incompatible values. */
  assert(ra->colors[ir_temp_id(t1.temp)] != ra->colors[ir_temp_id(t2.temp)]);
  assert(ra->colors[ir_temp_id(p.temp)] != ra->colors[ir_temp_id(t1.temp)]);
  assert(ra->spills == 0);
  /* out = copy t3 is a single-use copy chain and can share a color. */
  assert(ra->roots[ir_temp_id(out.temp)] == ra->roots[ir_temp_id(t3.temp)]);
  assert(ra->colors[ir_temp_id(out.temp)] == ra->colors[ir_temp_id(t3.temp)]);
  assert(ra->coalesced >= 1);
  regalloc_free(ra);

  /* A bounded palette must spill rather than overflow the register limit. */
  ra = NULL;
  assert(regalloc_compute(f, 1, &ra) == 0 && ra != NULL);
  assert(ra->spills > 0);
  assert(ra->colors[ir_temp_id(t1.temp)] == REGALLOC_NO_COLOR);
  assert(ra->colors[ir_temp_id(t2.temp)] == REGALLOC_NO_COLOR);
  regalloc_free(ra);
  ir_module_destroy(m);
}

static void test_regalloc_pass_and_emitter(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "ra_pass", IR_W);
  IrBlock *entry = ir_block(f, "entry");
  IrValue p, t1, copyv, t2;
  RegAllocResult *ra = NULL;
  RegAllocPlacement *placement = NULL;
  char *buf = NULL;
  size_t len = 0;
  FILE *out;
  assert(ir_param(f, "p", IR_W, &p) == 0);
  t1 = ir_temp(f, IR_W);
  copyv = ir_temp(f, IR_W);
  t2 = ir_temp(f, IR_W);
  assert(ir_append(entry, IR_ADD, t1, p, ir_imm(IR_W, 7)) == 0);
  assert(ir_append(entry, IR_COPY, copyv, t1, ir_none()) == 0);
  assert(ir_append(entry, IR_ADD, t2, copyv, ir_imm(IR_W, 1)) == 0);
  assert(ir_ret(entry, t2) == 0);
  assert(regalloc_compute(f, 0, &ra) == 0 && ra != NULL);
  assert(ra->roots[ir_temp_id(copyv.temp)] == ra->roots[ir_temp_id(t1.temp)]);
  regalloc_free(ra);

  assert(regalloc_finalize(m, &placement) == 0);
  assert(placement != NULL);
  assert(regalloc_placement_for(placement, f) != NULL);
  assert(regalloc_placement_for(placement, NULL) == NULL);
  assert(ssa_verify(m) == 0);
  buf = dump_module(m);
  assert(strstr(buf, "copy") == NULL);
  free(buf);

  out = open_memstream(&buf, &len);
  assert(out != NULL);
  assert(ir_emit_qbe(m, placement, out) == 0);
  assert(fclose(out) == 0);
  /* The emitter uses class-tagged virtual register names. */
  assert(strstr(buf, "rw0") != NULL || strstr(buf, "rw1") != NULL);
  free(buf);
  regalloc_placement_free(placement);
  ir_module_destroy(m);
}

static void test_ssa_promote_refuses_unreachable(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "cold", IR_W);
  IrBlock *entry = ir_block(f, "entry");
  IrBlock *dead = ir_block(f, "dead");
  IrValue slot = ir_temp(f, IR_PTR);
  IrValue value = ir_imm(IR_W, 7);
  IrValue loaded = ir_temp(f, IR_W);
  IrInst *alloc;
  SsaSlot promote;

  assert(ir_alloc(entry, slot, 4) == 0);
  assert(ir_store(entry, value, slot) == 0);
  assert(ir_load(entry, loaded, slot) == 0);
  assert(ir_ret(entry, loaded) == 0);
  assert(ir_ret(dead, ir_imm(IR_W, 0)) == 0);
  alloc = entry->first;
  assert(alloc && alloc->op == IR_ALLOC);
  promote.alloc = alloc;
  promote.type = IR_W;
  {
    SsaView *view = NULL;
    assert(ssa_analyze(f, &view) == 0 && view);
    assert(ssa_promote(f, view, &promote, 1) == 0);
    ssa_view_free(view);
  }
  assert(entry->first == alloc);
  ir_module_destroy(m);
}

static void test_ssa_view_analysis(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "ssaview", IR_W);
  IrBlock *entry = ir_block(f, "entry"), *thenb = ir_block(f, "then");
  IrBlock *join = ir_block(f, "join");
  IrValue cond, t1 = ir_temp(f, IR_W), t2 = ir_temp(f, IR_W);
  IrValue pv = ir_temp(f, IR_W);
  IrInst *phi;
  IrPhiArg args[2];
  SsaView *v = NULL;
  const SsaDef *def;
  const SsaView *cv1, *cv2;
  PassContext *ctx;
  uint64_t ver;
  size_t join_idx, entry_idx;

  assert(ir_param(f, "x", IR_W, &cond) == 0);
  assert(ir_append(entry, IR_ADD, t1, cond, ir_imm(IR_W, 1)) == 0);
  assert(ir_jnz(entry, t1, thenb, join) == 0);
  assert(ir_neg(thenb, t2, t1) == 0);
  assert(ir_jmp(thenb, join) == 0);
  args[0].block = entry;
  args[0].value = ir_imm(IR_W, 2);
  args[1].block = thenb;
  args[1].value = t2;
  assert(ir_phi(join, pv, 2, args) == 0);
  assert(ir_ret(join, pv) == 0);
  assert(ssa_verify(m) == 0);

  /* ssa_analyze is a pure, immutable analysis: it must not mutate the IR. */
  ver = f->version;
  assert(ssa_analyze(NULL, &v) < 0);
  assert(ssa_analyze(f, NULL) < 0);
  assert(ssa_analyze(f, &v) == 0 && v);
  assert(f->version == ver);
  assert(ssa_view_function(v) == f && ssa_view_version(v) == ver);
  assert(ssa_view_cfg(v) && ssa_view_idom(v));
  assert(ssa_view_temp_limit(v) == ir_temp_id_limit(f));

  def = ssa_view_def(v, ir_temp_id(cond.temp));
  assert(def && def->is_param && def->block == entry && !def->inst &&
         def->def_count == 1);
  def = ssa_view_def(v, ir_temp_id(t1.temp));
  assert(def && !def->is_param && def->block == entry && def->inst &&
         def->inst->op == IR_ADD && def->order == 0 && def->def_count == 1);
  def = ssa_view_def(v, ir_temp_id(t2.temp));
  assert(def && def->block == thenb && def->inst && def->inst->op == IR_NEG);
  def = ssa_view_def(v, ir_temp_id(pv.temp));
  assert(def && def->block == join && def->inst && def->inst->op == IR_PHI);
  assert(!ssa_view_def(v, (size_t)-1));

  /* t1 is used by the neg in thenb and by entry's jnz terminator. */
  assert(ssa_view_use_count(v, ir_temp_id(t1.temp)) == 2);
  assert(ssa_view_use_count(v, ir_temp_id(cond.temp)) == 1);
  assert(ssa_view_use_count(v, ir_temp_id(t2.temp)) == 1);
  {
    const SsaUse *use = ssa_view_use(v, ir_temp_id(t2.temp), 0);
    assert(use && use->is_phi && use->pred == thenb && use->block == join);
  }
  assert(ssa_view_use_count(v, ir_temp_id(pv.temp)) == 1);
  assert(!ssa_view_use(v, ir_temp_id(pv.temp), 7));

  /* Phi placement: exactly one phi, in join. */
  assert(ssa_view_phi_count(v, join) == 1);
  phi = ssa_view_phi(v, join, 0);
  assert(phi && phi->op == IR_PHI && phi->dest.temp == pv.temp);
  assert(ssa_view_phi_count(v, entry) == 0 && !ssa_view_phi(v, entry, 0));

  /* Dominance: entry dominates join. */
  join_idx = cfg_node_index(ssa_view_cfg(v), join);
  entry_idx = cfg_node_index(ssa_view_cfg(v), entry);
  assert(join_idx != (size_t)-1 && entry_idx != (size_t)-1);
  assert(ssa_view_idom(v)[join_idx] == entry_idx);
  assert(ssa_view_idom(v)[entry_idx] == entry_idx);
  ssa_view_free(v);
  v = NULL;

  /* ctx_ssa caches by (function, version) and invalidates on mutation. */
  assert(ctx_ssa(NULL) == NULL);
  ctx = pass_context_new(m);
  assert(ctx && ctx_ssa(ctx) == NULL);
  pass_context_set_function(ctx, f);
  cv1 = ctx_ssa(ctx);
  assert(cv1 && ssa_view_function(cv1) == f);
  assert(ctx_ssa(ctx) == cv1);
  ver = ssa_view_version(cv1);
  {
    IrBlock *extra = ir_block(f, "extra");
    assert(extra && ir_ret(extra, ir_imm(IR_W, 0)) == 0);
  }
  cv2 = ctx_ssa(ctx);
  /* The stale view was freed and recomputed at the new version (its address
   * may be reused, so compare versions, not pointers). */
  assert(cv2 && ssa_view_version(cv2) > ver &&
         ssa_view_version(cv2) == f->version);
  pass_context_free(ctx);
  ir_module_destroy(m);

  /* A multiply-defined temp is recorded with def_count > 1 (first def kept). */
  {
    IrModule *m2 = ir_module_new();
    IrFunction *f2 = ir_function(m2, "redef", IR_W);
    IrBlock *e2 = ir_block(f2, "entry");
    IrValue t = ir_temp(f2, IR_W);
    IrInst *first;
    assert(ir_neg(e2, t, ir_imm(IR_W, 1)) == 0);
    first = e2->first;
    assert(ir_neg(e2, t, t) == 0);
    assert(ir_ret(e2, t) == 0);
    assert(ssa_analyze(f2, &v) == 0 && v);
    def = ssa_view_def(v, ir_temp_id(t.temp));
    assert(def && def->def_count == 2 && def->inst == first);
    ssa_view_free(v);
    ir_module_destroy(m2);
  }
}

static void test_fold_jnz_phi_pred(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "foldphi", IR_W);
  IrBlock *entry = ir_block(f, "entry"), *test = ir_block(f, "test");
  IrBlock *left = ir_block(f, "left"), *right = ir_block(f, "right");
  IrValue cond, pv = ir_temp(f, IR_W);
  IrInst *phi;
  IrPhiArg args[2];
  assert(ir_param(f, "x", IR_W, &cond) == 0);
  assert(ir_jnz(entry, cond, test, right) == 0);
  assert(ir_jnz(test, ir_imm(IR_W, 1), left, right) == 0);
  assert(ir_ret(left, ir_imm(IR_W, 1)) == 0);
  args[0].block = entry;
  args[0].value = ir_imm(IR_W, 2);
  args[1].block = test;
  args[1].value = ir_imm(IR_W, 3);
  assert(ir_phi(right, pv, 2, args) == 0);
  phi = right->first;
  assert(phi && phi->op == IR_PHI);
  assert(ir_ret(right, pv) == 0);
  assert(ssa_verify(m) == 0);
  assert(opt_pass_cfg_simplify(m) == 0);
  assert(test->term == IR_JMP && test->target == left);
  assert(phi->nphi == 1 && phi->phi[0].block == entry);
  assert(ssa_verify(m) == 0);
  ir_module_destroy(m);
}
static void test_dce_dead_phi_cycles(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "dead_phi_cycles", IR_W);
  IrBlock *entry = ir_block(f, "entry"), *header = ir_block(f, "header");
  IrBlock *body = ir_block(f, "body"), *exitb = ir_block(f, "exit");
  IrValue live = ir_temp(f, IR_W), next = ir_temp(f, IR_W);
  IrValue d1 = ir_temp(f, IR_W), d2 = ir_temp(f, IR_W);
  IrValue cond = ir_temp(f, IR_W);
  IrInst *live_phi, *d1_phi, *d2_phi;
  char *text;
  size_t phis = 0;

  assert(ir_jmp(entry, header) == 0);
  live_phi = ir_phi_front(header, live, 0, NULL);
  d1_phi = ir_phi_front(header, d1, 0, NULL);
  d2_phi = ir_phi_front(header, d2, 0, NULL);
  assert(live_phi && d1_phi && d2_phi);
  assert(ir_phi_add_arg(header, live_phi, entry, ir_imm(IR_W, 0)) == 0);
  assert(ir_phi_add_arg(header, live_phi, body, next) == 0);
  assert(ir_phi_add_arg(header, d1_phi, entry, ir_imm(IR_W, 1)) == 0);
  assert(ir_phi_add_arg(header, d1_phi, body, d2) == 0);
  assert(ir_phi_add_arg(header, d2_phi, entry, ir_imm(IR_W, 2)) == 0);
  assert(ir_phi_add_arg(header, d2_phi, body, d1) == 0);
  assert(ir_append(header, IR_NE, cond, live, ir_imm(IR_W, 5)) == 0);
  assert(ir_jnz(header, cond, body, exitb) == 0);
  assert(ir_append(body, IR_ADD, next, live, ir_imm(IR_W, 1)) == 0);
  assert(ir_jmp(body, header) == 0);
  assert(ir_ret(exitb, live) == 0);
  assert(ssa_verify(m) == 0);
  assert(opt_pass_dce(m) == 0);
  assert(ssa_verify(m) == 0);
  text = dump_module(m);
  for (char *p = text; (p = strstr(p, "phi ")) != NULL; p += 4)
    phis++;
  assert(phis == 1);
  free(text);
  ir_module_destroy(m);
}

static void test_cfg_fanin_split(void) {
  enum { N = 66 };
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "fanin", IR_W);
  IrValue cond, pv = ir_temp(f, IR_W);
  IrBlock *entry = ir_block(f, "entry");
  IrBlock *join = ir_block(f, "join");
  IrBlock *preds[N];
  Cfg *cfg = NULL;
  char name[32];
  IrInst *phi;
  assert(ir_param(f, "cond", IR_W, &cond) == 0);
  assert(ir_jmp(entry, ir_block(f, "start")) == 0);
  {
    IrBlock *start = entry->target;
    for (int i = 0; i < N; i++) {
      snprintf(name, sizeof name, "p%d", i);
      preds[i] = ir_block(f, name);
      if (i == 0)
        assert(ir_jmp(start, preds[0]) == 0);
      else
        assert(ir_jnz(preds[i - 1], cond, join, preds[i]) == 0);
    }
    assert(ir_jmp(preds[N - 1], join) == 0);
  }
  assert(ir_phi_front(join, pv, 0, NULL) != NULL);
  phi = join->first;
  for (int i = 0; i < N; i++)
    assert(ir_phi_add_arg(join, phi, preds[i], ir_imm(IR_W, i)) == 0);
  assert(ir_ret(join, pv) == 0);
  assert(ssa_verify(m) == 0);
  assert(opt_pass_cfg_simplify(m) == 0);
  assert(ssa_verify(m) == 0);
  assert(cfg_create(f, &cfg) == 0);
  assert(cfg_node(cfg, join)->npreds <= 60);
  assert(phi->op == IR_PHI && phi->nphi == cfg_node(cfg, join)->npreds);
  cfg_destroy(cfg);
  ir_module_destroy(m);
}

static void *test_analysis_run(PassContext *ctx, IrFunction *f, void (**destroy)(void *)) {
  (void)ctx; (void)f;
  int *p = malloc(sizeof(int));
  assert(p);
  *p = 42;
  if (destroy)
    *destroy = free;
  return p;
}

static void test_analysis_registry(void) {
  AnalysisRegistry *reg = analysis_registry_new();
  assert(reg);
  assert(analysis_registry_add(reg, "foo", test_analysis_run) == 0);
  assert(analysis_registry_add(reg, "foo", test_analysis_run) < 0);
  assert(analysis_registry_add(reg, "", test_analysis_run) < 0);
  assert(analysis_registry_add(reg, "bar", NULL) < 0);
  assert(analysis_registry_find(reg, "foo") != NULL);
  assert(analysis_registry_find(reg, "missing") == NULL);
  assert(strcmp(analysis_entry_name(analysis_registry_find(reg, "foo")), "foo") == 0);

  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "f", IR_W);
  IrBlock *entry = ir_block(f, "entry");
  assert(entry);
  assert(ir_ret(entry, ir_imm(IR_W, 0)) == 0);
  PassContext *ctx = pass_context_new(m);
  pass_context_set_function(ctx, f);

  int *a1 = (int *)analysis_registry_get(reg, ctx, "foo");
  assert(a1 && *a1 == 42);
  int *a2 = (int *)analysis_registry_get(reg, ctx, "foo");
  assert(a1 == a2);

  AnalysisRegistry *def = analysis_registry_default();
  assert(def);
  assert(analysis_registry_find(def, "cfg") != NULL);
  assert(analysis_registry_find(def, "idom") != NULL);
  assert(analysis_registry_find(def, "ssa") != NULL);
  assert(analysis_registry_find(def, "liveness") != NULL);
  assert(ctx_cfg(ctx) != NULL);
  assert(ctx_ssa(ctx) != NULL);
  assert(ctx_liveness(ctx) == NULL);

  {
    IrBlock *extra = ir_block(f, "extra");
    assert(extra && ir_ret(extra, ir_imm(IR_W, 0)) == 0);
  }
  int *a3 = (int *)analysis_registry_get(reg, ctx, "foo");
  assert(a3 && a3 != a1);

  AnalysisRegistry *r2 = analysis_registry_new();
  assert(r2);
  assert(analysis_register_defaults(r2) == 0);
  analysis_registry_free(r2);

  pass_context_free(ctx);
  analysis_registry_free(reg);
  ir_module_destroy(m);
}


static void test_cff(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "cfftest", IR_W);
  IrBlock *entry = ir_block(f, "entry"), *t = ir_block(f, "t");
  IrBlock *d = ir_block(f, "d");
  IrValue x;
  assert(ir_param(f, "x", IR_W, &x) == 0);
  assert(ir_jnz(entry, x, t, d) == 0);
  assert(ir_ret(t, ir_imm(IR_W, 10)) == 0);
  assert(ir_ret(d, ir_imm(IR_W, 20)) == 0);
  assert(ssa_verify(m) == 0);

  Optreg r;
  assert(opt_registry_init(&r) == 0);
  assert(opt_register_cff(&r) == 0);
  assert(opt_registry_run_pass(&r, m, "cff") == 0); /* registry normalizes to 0 */
  /* The func returned 1 (changed); registry_run_pass returns 0 on success. */
  /* Verify structural result. */
  assert(ir_verify_function(f) == 0);

  /* There must be a dispatcher block. */
  int has_dispatch = 0;
  for (IrBlock *b = f->first; b; b = ir_block_successor(b))
    if (b->name && !strcmp(b->name, "cff.dispatch"))
      has_dispatch = 1;
  assert(has_dispatch);

  /* Block count grew. */
  size_t n = 0;
  for (IrBlock *b = f->first; b; b = ir_block_successor(b))
    n++;
  assert(n > 3);

  /* CFG builds. */
  assert(cfg_build(m) == 0);

  /* Dump for manual inspection. */
  /* (no-op) */

  opt_registry_release(&r);
  ir_module_destroy(m);
}

int main(void) {
  test_pass_scratch_cleanup();
  test_cff();
  test_float_immediate_folds();
  test_rewrite_sweeps();
  test_fold_jnz_phi_pred();
  test_dce_dead_phi_cycles();
  test_cfg_fanin_split();
  test_global_dce();
  test_global_initializers();
  test_global_phi();
  test_registry();
  test_folding_and_instcombine();
  test_copyprop();
  test_cfg_simplify();
  test_mem2reg();
  test_mem2reg_escape();
  test_ssa_promote_refuses_unreachable();
  test_ssa_view_analysis();
  test_ssa_dominance();
  test_analysis_registry();
  test_mutation_helpers();
  test_cfg_queries_and_critical_edges();
  test_cfg_mutations();
  test_execution_stats();
  test_checked_allocations();
  test_large_cfg_and_sparse_frontiers();
  test_regalloc_classes_and_interference();
  test_regalloc_pass_and_emitter();
  return 0;
}
