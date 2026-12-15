#include "qcc/optimize.h"
#include "qcc/cfg.h"
#include "qcc/ssa.h"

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
  assert(ir_erase_inst(e, phi) == 0);
  assert(ir_erase_inst(e, phi) < 0);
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

int main(void) {
  test_registry();
  test_folding_and_instcombine();
  test_copyprop();
  test_cfg_simplify();
  test_mem2reg();
  test_mem2reg_escape();
  test_ssa_dominance();
  test_mutation_helpers();
  return 0;
}
