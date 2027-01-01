#include "qcc/x86_lower.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/llir.h"
#include "qcc/target.h"
#include "qcc/x86_object.h"

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      exit(1);                                                                 \
    }                                                                          \
  } while (0)

static const char *core_string = NULL;

static IrValue bin(IrBlock *block, IrFunction *fn, IrOp op, IrType type,
                   IrValue a, IrValue b) {
  IrValue dest = ir_temp(fn, type);
  CHECK(ir_append(block, op, dest, a, b) == 0);
  return dest;
}

static IrValue immw(int v) { return ir_imm(IR_W, v); }
static IrValue immd(uint64_t bits) { return ir_imm(IR_D, (int64_t)bits); }

static void build_data(IrModule *m) {
  static const unsigned char table[16] = {0};

  CHECK(ir_data_scalar(m, "g_counter", 4, 7) == 0);
  CHECK(ir_data_export(m, "g_counter") == 0);
  CHECK(ir_data_scalar(m, "g_zero", 8, 0) == 0);
  CHECK(ir_data_export(m, "g_zero") == 0);
  CHECK(ir_data_scalar(m, "g_big", 8, (int64_t)0x1122334455667788LL) == 0);
  CHECK(ir_data_export(m, "g_big") == 0);
  core_string = ir_data_string(m, "hello world", 12);
  CHECK(core_string != NULL);
  CHECK(ir_data_blob(m, "g_table", 8, (const char *)table, sizeof table) ==
        0);
  CHECK(ir_data_patch(m, "g_table", 0, "ext_data", 0) == 0);
  CHECK(ir_data_patch(m, "g_table", 8, "ext_fn", 4) == 0);
  CHECK(ir_data_export(m, "g_table") == 0);
}

static void add_add(IrModule *m) {
  IrFunction *f = ir_function(m, "add", IR_W);
  IrBlock *b;
  IrValue a, c, sum;

  CHECK(f != NULL);
  CHECK(ir_set_export(f, 1) == 0);
  CHECK(ir_param(f, "a", IR_W, &a) == 0);
  CHECK(ir_param(f, "b", IR_W, &c) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  sum = bin(b, f, IR_ADD, IR_W, a, c);
  CHECK(ir_ret(b, sum) == 0);
}

static void add_loop_sum(IrModule *m) {
  IrFunction *f = ir_function(m, "loop_sum", IR_W);
  IrBlock *entry;
  IrBlock *loop;
  IrBlock *body;
  IrBlock *exit0;
  IrBlock *exit1;
  IrValue n, zero, one, c0, c1;
  IrValue i, acc, i_next, acc_next;
  IrPhiArg iphi[2];
  IrPhiArg aphi[2];

  CHECK(f != NULL);
  CHECK(ir_set_export(f, 1) == 0);
  CHECK(ir_param(f, "n", IR_W, &n) == 0);
  entry = ir_block(f, "entry");
  loop = ir_block(f, "loop");
  body = ir_block(f, "body");
  exit0 = ir_block(f, "exit0");
  exit1 = ir_block(f, "exit1");
  CHECK(entry && loop && body && exit0 && exit1);
  /* The builder only accepts identifier names, but lowering must not rely on
   * block names being valid assembler labels. */
  free(loop->name);
  loop->name = strdup("loop header ???");
  CHECK(loop->name != NULL);
  free(body->name);
  body->name = strdup("body/1:weird");
  CHECK(body->name != NULL);
  zero = immw(0);
  one = immw(1);
  c0 = bin(entry, f, IR_GT, IR_W, n, zero);
  CHECK(ir_jnz(entry, c0, loop, exit0) == 0);
  CHECK(ir_ret(exit0, zero) == 0);

  i = ir_temp(f, IR_W);
  acc = ir_temp(f, IR_W);
  i_next = ir_temp(f, IR_W);
  acc_next = ir_temp(f, IR_W);
  iphi[0].block = entry;
  iphi[0].value = one;
  iphi[1].block = body;
  iphi[1].value = i_next;
  aphi[0].block = entry;
  aphi[0].value = zero;
  aphi[1].block = body;
  aphi[1].value = acc_next;
  CHECK(ir_phi(loop, i, 2, iphi) == 0);
  CHECK(ir_phi(loop, acc, 2, aphi) == 0);
  c1 = bin(loop, f, IR_GT, IR_W, i, n);
  CHECK(ir_jnz(loop, c1, exit1, body) == 0);
  CHECK(ir_append(body, IR_ADD, i_next, i, one) == 0);
  CHECK(ir_append(body, IR_ADD, acc_next, acc, i) == 0);
  CHECK(ir_jmp(body, loop) == 0);
  CHECK(ir_ret(exit1, acc) == 0);
}

static void add_local_call(IrModule *m) {
  IrFunction *f = ir_function(m, "local_mul", IR_W);
  IrBlock *b;
  IrValue a, c, prod;

  CHECK(f != NULL);
  CHECK(ir_param(f, "a", IR_W, &a) == 0);
  CHECK(ir_param(f, "b", IR_W, &c) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  prod = bin(b, f, IR_MUL, IR_W, a, c);
  CHECK(ir_ret(b, prod) == 0);

  f = ir_function(m, "via_local", IR_W);
  CHECK(f != NULL);
  CHECK(ir_set_export(f, 1) == 0);
  CHECK(ir_param(f, "a", IR_W, &a) == 0);
  CHECK(ir_param(f, "b", IR_W, &c) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  {
    IrValue args[2];
    IrValue r;
    args[0] = a;
    args[1] = c;
    r = ir_temp(f, IR_W);
    CHECK(ir_call(b, r, "local_mul", 2, args) == 0);
    CHECK(ir_ret(b, r) == 0);
  }
}

static void add_int_ops(IrModule *m) {
  IrFunction *f = ir_function(m, "int_ops", IR_W);
  IrBlock *b;
  IrValue a, c, acc, neg;
  static const IrOp cmps[] = {IR_EQ, IR_NE, IR_LT, IR_LE, IR_GT,
                              IR_GE, IR_ULT, IR_ULE, IR_UGT, IR_UGE};
  size_t i;

  CHECK(f != NULL);
  CHECK(ir_set_export(f, 1) == 0);
  CHECK(ir_param(f, "a", IR_W, &a) == 0);
  CHECK(ir_param(f, "b", IR_W, &c) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  acc = bin(b, f, IR_ADD, IR_W, a, c);
  acc = bin(b, f, IR_SUB, IR_W, acc, a);
  acc = bin(b, f, IR_MUL, IR_W, acc, c);
  acc = bin(b, f, IR_DIV, IR_W, acc, c);
  acc = bin(b, f, IR_REM, IR_W, acc, c);
  acc = bin(b, f, IR_UDIV, IR_W, acc, c);
  acc = bin(b, f, IR_UREM, IR_W, acc, c);
  acc = bin(b, f, IR_AND, IR_W, acc, c);
  acc = bin(b, f, IR_OR, IR_W, acc, a);
  acc = bin(b, f, IR_XOR, IR_W, acc, c);
  acc = bin(b, f, IR_SHL, IR_W, acc, c);
  acc = bin(b, f, IR_SHR, IR_W, acc, c);
  acc = bin(b, f, IR_SAR, IR_W, acc, c);
  neg = ir_temp(f, IR_W);
  CHECK(ir_neg(b, neg, acc) == 0);
  acc = bin(b, f, IR_ADD, IR_W, acc, neg);
  for (i = 0; i < sizeof cmps / sizeof cmps[0]; i++) {
    IrValue cmp = bin(b, f, cmps[i], IR_W, acc, c);
    acc = bin(b, f, IR_ADD, IR_W, acc, cmp);
  }
  CHECK(ir_ret(b, acc) == 0);
}

static void add_long_ops(IrModule *m) {
  IrFunction *f = ir_function(m, "long_ops", IR_L);
  IrBlock *b;
  IrValue a, c, acc, cmp, zero;

  CHECK(f != NULL);
  CHECK(ir_set_export(f, 1) == 0);
  CHECK(ir_param(f, "a", IR_L, &a) == 0);
  CHECK(ir_param(f, "b", IR_L, &c) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  acc = bin(b, f, IR_ADD, IR_L, a, c);
  acc = bin(b, f, IR_SUB, IR_L, acc, a);
  acc = bin(b, f, IR_MUL, IR_L, acc, c);
  acc = bin(b, f, IR_DIV, IR_L, acc, c);
  acc = bin(b, f, IR_REM, IR_L, acc, c);
  acc = bin(b, f, IR_UDIV, IR_L, acc, c);
  acc = bin(b, f, IR_UREM, IR_L, acc, c);
  acc = bin(b, f, IR_AND, IR_L, acc, c);
  acc = bin(b, f, IR_OR, IR_L, acc, a);
  acc = bin(b, f, IR_XOR, IR_L, acc, c);
  acc = bin(b, f, IR_SHL, IR_L, acc, c);
  acc = bin(b, f, IR_SHR, IR_L, acc, c);
  acc = bin(b, f, IR_SAR, IR_L, acc, c);
  zero = ir_imm(IR_L, 0);
  cmp = bin(b, f, IR_ULT, IR_W, acc, c);
  {
    IrValue ext = ir_temp(f, IR_L);
    CHECK(ir_ext(b, ext, cmp, 0) == 0);
    acc = bin(b, f, IR_ADD, IR_L, acc, ext);
  }
  CHECK(ir_ret(b, acc) == 0);
  (void)zero;
}

static void add_conv_ops(IrModule *m) {
  IrFunction *f = ir_function(m, "conv_ops", IR_D);
  IrBlock *b;
  IrValue w, l, s, d;
  IrValue ext_u, ext_s, tr, fd, fs, out;
  IrValue i1, i2, i3, i4, f1, f2, f3, f4;
  IrValue d1, d2, d3, d4, d5, d6, d7, d8, tmp;

  CHECK(f != NULL);
  CHECK(ir_set_export(f, 1) == 0);
  CHECK(ir_param(f, "w", IR_W, &w) == 0);
  CHECK(ir_param(f, "l", IR_L, &l) == 0);
  CHECK(ir_param(f, "s", IR_S, &s) == 0);
  CHECK(ir_param(f, "d", IR_D, &d) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  ext_u = ir_temp(f, IR_L);
  ext_s = ir_temp(f, IR_L);
  CHECK(ir_ext(b, ext_u, w, 1) == 0);
  CHECK(ir_ext(b, ext_s, w, 0) == 0);
  tr = ir_temp(f, IR_W);
  CHECK(ir_trunc(b, tr, ext_u) == 0);
  fd = ir_temp(f, IR_D);
  CHECK(ir_fext(b, fd, s) == 0);
  fs = ir_temp(f, IR_S);
  CHECK(ir_ftrunc(b, fs, fd) == 0);

  i1 = ir_temp(f, IR_W);
  CHECK(ir_f2i(b, i1, s, 0) == 0);
  i2 = ir_temp(f, IR_W);
  CHECK(ir_f2i(b, i2, d, 1) == 0);
  i3 = ir_temp(f, IR_L);
  CHECK(ir_f2i(b, i3, s, 0) == 0);
  i4 = ir_temp(f, IR_L);
  CHECK(ir_f2i(b, i4, d, 1) == 0);
  f1 = ir_temp(f, IR_D);
  CHECK(ir_i2f(b, f1, w, 0) == 0);
  f2 = ir_temp(f, IR_S);
  CHECK(ir_i2f(b, f2, w, 1) == 0);
  f3 = ir_temp(f, IR_D);
  CHECK(ir_i2f(b, f3, l, 0) == 0);
  f4 = ir_temp(f, IR_S);
  CHECK(ir_i2f(b, f4, l, 1) == 0);

  d1 = ir_temp(f, IR_D);
  d2 = ir_temp(f, IR_D);
  d3 = ir_temp(f, IR_D);
  d4 = ir_temp(f, IR_D);
  d5 = ir_temp(f, IR_D);
  d6 = ir_temp(f, IR_D);
  d7 = ir_temp(f, IR_D);
  d8 = ir_temp(f, IR_D);
  CHECK(ir_fext(b, d1, f2) == 0);
  CHECK(ir_fext(b, d2, f4) == 0);
  CHECK(ir_i2f(b, d3, i1, 0) == 0);
  CHECK(ir_i2f(b, d4, i2, 0) == 0);
  CHECK(ir_i2f(b, d5, i3, 0) == 0);
  CHECK(ir_i2f(b, d6, i4, 0) == 0);
  CHECK(ir_i2f(b, d7, tr, 0) == 0);
  CHECK(ir_i2f(b, d8, ext_s, 0) == 0);

  out = bin(b, f, IR_ADD, IR_D, d, fd);
  out = bin(b, f, IR_ADD, IR_D, out, f1);
  out = bin(b, f, IR_ADD, IR_D, out, f3);
  out = bin(b, f, IR_ADD, IR_D, out, d1);
  out = bin(b, f, IR_ADD, IR_D, out, d2);
  out = bin(b, f, IR_ADD, IR_D, out, d3);
  out = bin(b, f, IR_ADD, IR_D, out, d4);
  out = bin(b, f, IR_ADD, IR_D, out, d5);
  out = bin(b, f, IR_ADD, IR_D, out, d6);
  out = bin(b, f, IR_ADD, IR_D, out, d7);
  out = bin(b, f, IR_ADD, IR_D, out, d8);
  out = bin(b, f, IR_ADD, IR_D, out, fd);
  tmp = bin(b, f, IR_MUL, IR_D, out, out);
  out = bin(b, f, IR_SUB, IR_D, tmp, out);
  out = bin(b, f, IR_DIV, IR_D, out, d);
  (void)fs;
  CHECK(ir_ret(b, out) == 0);
}

static void add_fp_ops(IrModule *m) {
  IrFunction *f = ir_function(m, "fp_ops", IR_D);
  IrBlock *b;
  IrValue x, y, s;
  IrValue acc, neg, negs, nf, sy, cmp, cvt;
  static const IrOp cmps[] = {IR_EQ, IR_NE, IR_LT, IR_LE, IR_GT, IR_GE};
  size_t i;

  CHECK(f != NULL);
  CHECK(ir_set_export(f, 1) == 0);
  CHECK(ir_param(f, "x", IR_D, &x) == 0);
  CHECK(ir_param(f, "y", IR_D, &y) == 0);
  CHECK(ir_param(f, "s", IR_S, &s) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  acc = bin(b, f, IR_ADD, IR_D, x, y);
  acc = bin(b, f, IR_SUB, IR_D, acc, y);
  acc = bin(b, f, IR_MUL, IR_D, acc, x);
  acc = bin(b, f, IR_DIV, IR_D, acc, y);
  neg = ir_temp(f, IR_D);
  CHECK(ir_neg(b, neg, x) == 0);
  acc = bin(b, f, IR_ADD, IR_D, acc, neg);
  negs = ir_temp(f, IR_S);
  CHECK(ir_neg(b, negs, s) == 0);
  nf = ir_temp(f, IR_D);
  CHECK(ir_fext(b, nf, negs) == 0);
  acc = bin(b, f, IR_ADD, IR_D, acc, nf);
  sy = ir_temp(f, IR_S);
  CHECK(ir_ftrunc(b, sy, y) == 0);
  for (i = 0; i < sizeof cmps / sizeof cmps[0]; i++) {
    cmp = bin(b, f, cmps[i], IR_W, x, y);
    cvt = ir_temp(f, IR_D);
    CHECK(ir_i2f(b, cvt, cmp, 0) == 0);
    acc = bin(b, f, IR_ADD, IR_D, acc, cvt);
    cmp = bin(b, f, cmps[i], IR_W, s, sy);
    cvt = ir_temp(f, IR_D);
    CHECK(ir_i2f(b, cvt, cmp, 0) == 0);
    acc = bin(b, f, IR_ADD, IR_D, acc, cvt);
  }
  CHECK(ir_ret(b, acc) == 0);
}

static void add_mem_ops(IrModule *m) {
  IrFunction *f = ir_function(m, "mem_ops", IR_W);
  IrBlock *b;
  IrValue p, fp, a, c, d, s;
  IrValue buf, lval, l8, tr, l1s, l1u, l2s, l2u, l4s, l4u;
  IrValue fd, fs, gp, gl, gb, gbig, strp, ch;
  IrValue addres, extres, indres, vres, acc;
  IrValue addargs[2];
  IrValue vargs[5];

  CHECK(f != NULL);
  CHECK(ir_set_export(f, 1) == 0);
  CHECK(ir_param(f, "p", IR_PTR, &p) == 0);
  CHECK(ir_param(f, "fp", IR_PTR, &fp) == 0);
  CHECK(ir_param(f, "a", IR_W, &a) == 0);
  CHECK(ir_param(f, "b", IR_W, &c) == 0);
  CHECK(ir_param(f, "d", IR_D, &d) == 0);
  CHECK(ir_param(f, "s", IR_S, &s) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  buf = ir_temp(f, IR_PTR);
  CHECK(ir_alloc(b, buf, 32) == 0);
  CHECK(ir_store_width(b, a, buf, 1) == 0);
  CHECK(ir_store_width(b, a, buf, 2) == 0);
  CHECK(ir_store_width(b, a, buf, 4) == 0);
  CHECK(ir_store_width(b, d, buf, 8) == 0);
  CHECK(ir_store_width(b, s, buf, 4) == 0);

  l1s = ir_temp(f, IR_W);
  CHECK(ir_load_ext(b, l1s, buf, 1, 1) == 0);
  l1u = ir_temp(f, IR_W);
  CHECK(ir_load_ext(b, l1u, buf, 1, 0) == 0);
  l2s = ir_temp(f, IR_W);
  CHECK(ir_load_ext(b, l2s, buf, 2, 1) == 0);
  l2u = ir_temp(f, IR_W);
  CHECK(ir_load_ext(b, l2u, buf, 2, 0) == 0);
  l4s = ir_temp(f, IR_W);
  CHECK(ir_load_ext(b, l4s, buf, 4, 1) == 0);
  l4u = ir_temp(f, IR_W);
  CHECK(ir_load_ext(b, l4u, buf, 4, 0) == 0);
  fd = ir_temp(f, IR_D);
  CHECK(ir_load(b, fd, buf) == 0);
  fs = ir_temp(f, IR_S);
  CHECK(ir_load(b, fs, buf) == 0);

  lval = ir_temp(f, IR_L);
  CHECK(ir_ext(b, lval, a, 0) == 0);
  CHECK(ir_store_width(b, lval, buf, 8) == 0);
  l8 = ir_temp(f, IR_L);
  CHECK(ir_load_ext(b, l8, buf, 8, 0) == 0);
  tr = ir_temp(f, IR_W);
  CHECK(ir_trunc(b, tr, l8) == 0);

  gp = ir_global("g_counter", IR_PTR);
  CHECK(ir_store_width(b, a, gp, 4) == 0);
  gl = ir_temp(f, IR_W);
  CHECK(ir_load_ext(b, gl, gp, 4, 1) == 0);
  gb = ir_global("g_big", IR_PTR);
  gbig = ir_temp(f, IR_L);
  CHECK(ir_load_ext(b, gbig, gb, 8, 0) == 0);
  strp = ir_global(core_string, IR_PTR);
  ch = ir_temp(f, IR_W);
  CHECK(ir_load_ext(b, ch, strp, 1, 1) == 0);

  CHECK(ir_call(b, ir_none(), "puts", 1, &strp) == 0);
  addargs[0] = a;
  addargs[1] = c;
  addres = ir_temp(f, IR_W);
  CHECK(ir_call(b, addres, "add", 2, addargs) == 0);
  extres = ir_temp(f, IR_W);
  CHECK(ir_call(b, extres, "ext_fn", 2, addargs) == 0);
  indres = ir_temp(f, IR_W);
  CHECK(ir_call_indirect(b, indres, fp, 2, addargs) == 0);
  vargs[0] = strp;
  vargs[1] = a;
  vargs[2] = c;
  vargs[3] = d;
  vargs[4] = s;
  vres = ir_temp(f, IR_W);
  CHECK(ir_call_variadic(b, vres, "printf", 1, 5, vargs) == 0);

  acc = bin(b, f, IR_ADD, IR_W, addres, extres);
  acc = bin(b, f, IR_ADD, IR_W, acc, indres);
  acc = bin(b, f, IR_ADD, IR_W, acc, vres);
  acc = bin(b, f, IR_XOR, IR_W, acc, l1s);
  acc = bin(b, f, IR_ADD, IR_W, acc, l1u);
  acc = bin(b, f, IR_XOR, IR_W, acc, l2s);
  acc = bin(b, f, IR_ADD, IR_W, acc, l2u);
  acc = bin(b, f, IR_XOR, IR_W, acc, l4s);
  acc = bin(b, f, IR_ADD, IR_W, acc, l4u);
  acc = bin(b, f, IR_ADD, IR_W, acc, tr);
  acc = bin(b, f, IR_ADD, IR_W, acc, gl);
  acc = bin(b, f, IR_ADD, IR_W, acc, ch);
  (void)p;
  (void)gbig;
  (void)fd;
  (void)fs;
  CHECK(ir_ret(b, acc) == 0);
}

static void add_sum8(IrModule *m) {
  IrFunction *f = ir_function(m, "sum8", IR_W);
  IrBlock *b;
  IrValue p[8];
  IrValue acc;
  size_t i;

  CHECK(f != NULL);
  CHECK(ir_set_export(f, 1) == 0);
  for (i = 0; i < 8; i++) {
    char name[8];
    snprintf(name, sizeof name, "p%zu", i);
    CHECK(ir_param(f, name, IR_W, &p[i]) == 0);
  }
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  acc = p[0];
  for (i = 1; i < 8; i++)
    acc = bin(b, f, IR_ADD, IR_W, acc, p[i]);
  CHECK(ir_ret(b, acc) == 0);
}

static void add_call_more(IrModule *m) {
  IrFunction *f = ir_function(m, "call_more", IR_D);
  IrBlock *b;
  IrValue args8[8];
  IrValue s8, d0, fargs[9], fr, out;
  size_t i;

  CHECK(f != NULL);
  CHECK(ir_set_export(f, 1) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  for (i = 0; i < 8; i++)
    args8[i] = immw((int)(i * 3 + 1));
  s8 = ir_temp(f, IR_W);
  CHECK(ir_call(b, s8, "sum8", 8, args8) == 0);
  d0 = ir_temp(f, IR_D);
  CHECK(ir_i2f(b, d0, s8, 0) == 0);
  for (i = 0; i < 9; i++)
    fargs[i] = immd(0x3ff0000000000000ULL + (uint64_t)i);
  fr = ir_temp(f, IR_D);
  CHECK(ir_call(b, fr, "ext_fp", 9, fargs) == 0);
  out = bin(b, f, IR_ADD, IR_D, d0, fr);
  CHECK(ir_ret(b, out) == 0);
}

static IrModule *build_core_module(void) {
  IrModule *m = ir_module_new();

  CHECK(m != NULL);
  build_data(m);
  add_add(m);
  add_local_call(m);
  add_loop_sum(m);
  add_int_ops(m);
  add_long_ops(m);
  add_conv_ops(m);
  add_fp_ops(m);
  add_mem_ops(m);
  add_sum8(m);
  add_call_more(m);
  return m;
}

static IrModule *build_va_module(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "va_user", IR_VOID);
  IrBlock *b;
  IrValue ap;

  CHECK(m && f);
  b = ir_block(f, "entry");
  ap = ir_temp(f, IR_PTR);
  CHECK(ir_alloc(b, ap, 32) == 0);
  CHECK(ir_vastart(b, ap) == 0);
  CHECK(ir_ret(b, ir_none()) == 0);
  return m;
}

static IrModule *build_variadic_module(void) {
  IrModule *m = ir_module_new();
  IrFunction *f;
  IrBlock *b;
  IrValue ap, x, y, sum, p, n;

  CHECK(m != NULL);

  f = ir_function(m, "va_int", IR_W);
  CHECK(f != NULL && ir_set_variadic(f, 1) == 0 && ir_set_export(f, 1) == 0);
  CHECK(ir_param(f, "n", IR_W, &n) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  ap = ir_temp(f, IR_PTR);
  x = ir_temp(f, IR_W);
  y = ir_temp(f, IR_W);
  CHECK(ir_alloc(b, ap, 32) == 0);
  CHECK(ir_vastart(b, ap) == 0);
  CHECK(ir_vaarg(b, x, ap) == 0);
  CHECK(ir_vaarg(b, y, ap) == 0);
  sum = bin(b, f, IR_ADD, IR_W, x, y);
  CHECK(ir_vaend(b, ap) == 0);
  CHECK(ir_ret(b, sum) == 0);

  f = ir_function(m, "va_dbl", IR_D);
  CHECK(f != NULL && ir_set_variadic(f, 1) == 0 && ir_set_export(f, 1) == 0);
  CHECK(ir_param(f, "scale", IR_D, &p) == 0);
  CHECK(ir_param(f, "n", IR_W, &n) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  ap = ir_temp(f, IR_PTR);
  x = ir_temp(f, IR_D);
  y = ir_temp(f, IR_D);
  CHECK(ir_alloc(b, ap, 32) == 0);
  CHECK(ir_vastart(b, ap) == 0);
  CHECK(ir_vaarg(b, x, ap) == 0);
  CHECK(ir_vaarg(b, y, ap) == 0);
  sum = bin(b, f, IR_ADD, IR_D, x, y);
  CHECK(ir_vaend(b, ap) == 0);
  CHECK(ir_ret(b, sum) == 0);

  f = ir_function(m, "va_flt", IR_S);
  CHECK(f != NULL && ir_set_variadic(f, 1) == 0 && ir_set_export(f, 1) == 0);
  CHECK(ir_param(f, "n", IR_W, &n) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  ap = ir_temp(f, IR_PTR);
  x = ir_temp(f, IR_S);
  y = ir_temp(f, IR_S);
  CHECK(ir_alloc(b, ap, 32) == 0);
  CHECK(ir_vastart(b, ap) == 0);
  CHECK(ir_vaarg(b, x, ap) == 0);
  CHECK(ir_vaarg(b, y, ap) == 0);
  CHECK(ir_vaend(b, ap) == 0);
  CHECK(ir_ret(b, x) == 0);

  f = ir_function(m, "va_long", IR_L);
  CHECK(f != NULL && ir_set_variadic(f, 1) == 0 && ir_set_export(f, 1) == 0);
  CHECK(ir_param(f, "n", IR_W, &n) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  ap = ir_temp(f, IR_PTR);
  x = ir_temp(f, IR_L);
  CHECK(ir_alloc(b, ap, 32) == 0);
  CHECK(ir_vastart(b, ap) == 0);
  CHECK(ir_vaarg(b, x, ap) == 0);
  CHECK(ir_vaend(b, ap) == 0);
  CHECK(ir_ret(b, x) == 0);

  f = ir_function(m, "va_ptr", IR_PTR);
  CHECK(f != NULL && ir_set_variadic(f, 1) == 0 && ir_set_export(f, 1) == 0);
  CHECK(ir_param(f, "n", IR_W, &n) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  ap = ir_temp(f, IR_PTR);
  x = ir_temp(f, IR_PTR);
  CHECK(ir_alloc(b, ap, 32) == 0);
  CHECK(ir_vastart(b, ap) == 0);
  CHECK(ir_vaarg(b, x, ap) == 0);
  CHECK(ir_vaend(b, ap) == 0);
  CHECK(ir_ret(b, x) == 0);

  return m;
}

static int file_contains_text(const unsigned char *file, size_t len,
                              const char *text) {
  size_t need = strlen(text);
  size_t i;

  if (need == 0 || len < need)
    return 0;
  for (i = 0; i + need <= len; i++) {
    if (memcmp(file + i, text, need) == 0)
      return 1;
  }
  return 0;
}

static int file_contains_bytes(const unsigned char *file, size_t len,
                               const unsigned char *pat, size_t pat_len) {
  size_t i;

  if (pat_len == 0 || len < pat_len)
    return 0;
  for (i = 0; i + pat_len <= len; i++) {
    if (memcmp(file + i, pat, pat_len) == 0)
      return 1;
  }
  return 0;
}

static IrModule *build_asm_module(void) {
  IrModule *m = ir_module_new();

  CHECK(m != NULL);
  CHECK(ir_add_asm_helper(m, "helper", "nop") == 0);
  return m;
}

static IrModule *build_intrinsics_module(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "intrinsics_user", IR_L);
  IrBlock *b;
  IrValue aux, tsc, tscp, args[1];

  CHECK(m && f);
  CHECK(ir_set_export(f, 1) == 0);
  CHECK(ir_param(f, "aux", IR_PTR, &aux) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  CHECK(ir_call(b, ir_none(), "__qcc_mm_lfence", 0, NULL) == 0);
  CHECK(ir_call(b, ir_none(), "__qcc_mm_mfence", 0, NULL) == 0);
  CHECK(ir_call(b, ir_none(), "__qcc_mm_sfence", 0, NULL) == 0);
  CHECK(ir_call(b, ir_none(), "__qcc_mm_pause", 0, NULL) == 0);
  tsc = ir_temp(f, IR_L);
  CHECK(ir_call(b, tsc, "__qcc_rdtsc", 0, NULL) == 0);
  args[0] = aux;
  tscp = ir_temp(f, IR_L);
  CHECK(ir_call(b, tscp, "__qcc_rdtscp", 1, args) == 0);
  tsc = bin(b, f, IR_XOR, IR_L, tsc, tscp);
  CHECK(ir_ret(b, tsc) == 0);
  return m;
}

static IrModule *build_tls_module(void) {
  IrModule *m = ir_module_new();

  CHECK(m != NULL);
  CHECK(ir_data_scalar(m, "tls_counter", 8, 0) == 0);
  CHECK(ir_data_thread_local(m, "tls_counter") == 0);
  return m;
}

static IrModule *build_tls_elf_module(void) {
  static const unsigned char blob[4] = {1, 2, 3, 4};
  IrModule *m = ir_module_new();
  IrFunction *f;
  IrBlock *b;
  IrValue addr, val;

  CHECK(m != NULL);
  CHECK(ir_data_scalar(m, "tls_init", 4, 7) == 0);
  CHECK(ir_data_export(m, "tls_init") == 0);
  CHECK(ir_data_thread_local(m, "tls_init") == 0);
  CHECK(ir_data_blob(m, "tls_blob", 4, (const char *)blob, sizeof blob) == 0);
  CHECK(ir_data_export(m, "tls_blob") == 0);
  CHECK(ir_data_thread_local(m, "tls_blob") == 0);
  CHECK(ir_data_scalar(m, "tls_zero", 8, 0) == 0);
  CHECK(ir_data_export(m, "tls_zero") == 0);
  CHECK(ir_data_thread_local(m, "tls_zero") == 0);

  f = ir_function(m, "read_tls_init", IR_W);
  CHECK(f && ir_set_export(f, 1) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  val = ir_temp(f, IR_W);
  addr = ir_global_tls("tls_init", IR_PTR);
  CHECK(ir_load(b, val, addr) == 0);
  CHECK(ir_ret(b, val) == 0);

  f = ir_function(m, "read_tls_blob", IR_W);
  CHECK(f && ir_set_export(f, 1) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  val = ir_temp(f, IR_W);
  addr = ir_global_tls("tls_blob", IR_PTR);
  CHECK(ir_load(b, val, addr) == 0);
  CHECK(ir_ret(b, val) == 0);

  f = ir_function(m, "read_tls_zero", IR_L);
  CHECK(f && ir_set_export(f, 1) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  val = ir_temp(f, IR_L);
  addr = ir_global_tls("tls_zero", IR_PTR);
  CHECK(ir_load(b, val, addr) == 0);
  CHECK(ir_ret(b, val) == 0);

  f = ir_function(m, "read_ext_tls", IR_W);
  CHECK(f && ir_set_export(f, 1) == 0);
  b = ir_block(f, "entry");
  CHECK(b != NULL);
  val = ir_temp(f, IR_W);
  addr = ir_global_tls("ext_tls", IR_PTR);
  CHECK(ir_load(b, val, addr) == 0);
  CHECK(ir_ret(b, val) == 0);
  return m;
}

/* ------------------------------------------------------------------------- */
/* Object file inspection helpers                                             */

static uint16_t rd16(const unsigned char *p) {
  return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const unsigned char *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const unsigned char *p) {
  return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static unsigned char *read_file(const char *path, size_t *out_len) {
  FILE *fp = fopen(path, "rb");
  long size;
  unsigned char *buf;

  CHECK(fp != NULL);
  CHECK(fseek(fp, 0, SEEK_END) == 0);
  size = ftell(fp);
  CHECK(size > 0);
  CHECK(fseek(fp, 0, SEEK_SET) == 0);
  buf = malloc((size_t)size);
  CHECK(buf != NULL);
  CHECK(fread(buf, 1, (size_t)size, fp) == (size_t)size);
  fclose(fp);
  *out_len = (size_t)size;
  return buf;
}

typedef struct {
  uint64_t hdr_off;
  uint64_t offset;
  uint64_t size;
  uint32_t link;
  uint32_t type;
  uint64_t entsize;
} ElfSection;

static int elf_find_section(const unsigned char *file, size_t len,
                            const ElfSection *sh, uint32_t nsh,
                            const char *shstr, size_t shstr_size,
                            const char *name, ElfSection *out) {
  uint32_t i;
  size_t name_len = strlen(name);

  (void)file;
  (void)len;
  for (i = 0; i < nsh; i++) {
    uint32_t name_off;
    if (sh[i].hdr_off > len || sh[i].hdr_off + 64 > len)
      continue;
    name_off = rd32(file + sh[i].hdr_off);
    if ((size_t)name_off < shstr_size &&
        (size_t)name_off + name_len < shstr_size &&
        memcmp(shstr + name_off, name, name_len + 1) == 0) {
      *out = sh[i];
      return 1;
    }
  }
  return 0;
}

static void check_elf_object(const char *path) {
  size_t len;
  unsigned char *file = read_file(path, &len);
  uint64_t shoff;
  uint16_t shentsize, shnum, shstrndx;
  ElfSection *sh;
  ElfSection text, rodata, data, bss, rela_text, rela_data, symtab, strtab;
  const char *shstr;
  const char *strs;
  int have_text, have_rodata, have_data, have_bss, have_symtab, have_strtab;
  int have_rela_text, have_rela_data;
  uint64_t reloc_count = 0;
  int found_add = 0, found_int_ops = 0, found_mem_ops = 0, found_sum8 = 0;
  int found_loop = 0, found_local = 0, found_via_local = 0;
  int found_counter = 0, found_zero = 0, found_table = 0;
  int found_puts = 0, found_printf = 0, found_ext_data = 0, found_ext_fn = 0;
  uint32_t i;

  CHECK(len >= 64);
  CHECK(file[0] == 0x7f && file[1] == 'E' && file[2] == 'L' &&
        file[3] == 'F');
  CHECK(file[4] == 2 && file[5] == 1);
  CHECK(rd16(file + 16) == 1);
  CHECK(rd16(file + 18) == 62);
  shoff = rd64(file + 40);
  shentsize = rd16(file + 58);
  shnum = rd16(file + 60);
  shstrndx = rd16(file + 62);
  CHECK(shentsize == 64 && shnum > 0 && shoff + (uint64_t)shnum * 64 <= len);
  sh = calloc(shnum, sizeof *sh);
  CHECK(sh != NULL);
  for (i = 0; i < shnum; i++) {
    const unsigned char *p = file + shoff + (uint64_t)i * 64;
    sh[i].hdr_off = shoff + (uint64_t)i * 64;
    sh[i].offset = rd64(p + 24);
    sh[i].size = rd64(p + 32);
    sh[i].link = rd32(p + 40);
    sh[i].type = rd32(p + 4);
    sh[i].entsize = rd64(p + 56);
  }
  CHECK(shstrndx < shnum);
  CHECK(sh[shstrndx].offset + sh[shstrndx].size <= len);
  shstr = (const char *)file + sh[shstrndx].offset;
  have_text = elf_find_section(file, len, sh, shnum, shstr,
                               sh[shstrndx].size, ".text", &text);
  have_rodata = elf_find_section(file, len, sh, shnum, shstr,
                                 sh[shstrndx].size, ".rodata", &rodata);
  have_data = elf_find_section(file, len, sh, shnum, shstr,
                               sh[shstrndx].size, ".data", &data);
  have_bss = elf_find_section(file, len, sh, shnum, shstr,
                              sh[shstrndx].size, ".bss", &bss);
  have_rela_text = elf_find_section(file, len, sh, shnum, shstr,
                                    sh[shstrndx].size, ".rela.text",
                                    &rela_text);
  have_rela_data = elf_find_section(file, len, sh, shnum, shstr,
                                    sh[shstrndx].size, ".rela.data",
                                    &rela_data);
  have_symtab = elf_find_section(file, len, sh, shnum, shstr,
                                 sh[shstrndx].size, ".symtab", &symtab);
  have_strtab = elf_find_section(file, len, sh, shnum, shstr,
                                 sh[shstrndx].size, ".strtab", &strtab);
  CHECK(have_text && have_rodata && have_data && have_bss);
  CHECK(text.size > 0 && rodata.size > 0 && data.size > 0 && bss.size > 0);
  CHECK(have_rela_text && rela_text.size > 0);
  CHECK(have_rela_data && rela_data.size > 0);
  CHECK(have_symtab && have_strtab);
  CHECK(rela_text.entsize == 24 && rela_text.size % 24 == 0);
  CHECK(rela_data.entsize == 24 && rela_data.size % 24 == 0);
  reloc_count = rela_text.size / 24 + rela_data.size / 24;
  CHECK(reloc_count >= 10);
  CHECK(symtab.entsize == 24 && symtab.offset + symtab.size <= len);
  CHECK(strtab.offset + strtab.size <= len);
  strs = (const char *)file + strtab.offset;
  for (i = 0; i < symtab.size / 24; i++) {
    const unsigned char *sym = file + symtab.offset + (uint64_t)i * 24;
    uint32_t name_off = rd32(sym);
    const char *name;
    if (name_off >= strtab.size)
      continue;
    name = strs + name_off;
    if (strcmp(name, "add") == 0)
      found_add = 1;
    else if (strcmp(name, "int_ops") == 0)
      found_int_ops = 1;
    else if (strcmp(name, "mem_ops") == 0)
      found_mem_ops = 1;
    else if (strcmp(name, "sum8") == 0)
      found_sum8 = 1;
    else if (strcmp(name, "loop_sum") == 0)
      found_loop = 1;
    else if (strcmp(name, "local_mul") == 0)
      found_local = 1;
    else if (strcmp(name, "via_local") == 0)
      found_via_local = 1;
    else if (strcmp(name, "g_counter") == 0)
      found_counter = 1;
    else if (strcmp(name, "g_zero") == 0)
      found_zero = 1;
    else if (strcmp(name, "g_table") == 0)
      found_table = 1;
    else if (strcmp(name, "puts") == 0)
      found_puts = 1;
    else if (strcmp(name, "printf") == 0)
      found_printf = 1;
    else if (strcmp(name, "ext_data") == 0)
      found_ext_data = 1;
    else if (strcmp(name, "ext_fn") == 0)
      found_ext_fn = 1;
  }
  CHECK(found_add && found_int_ops && found_mem_ops && found_sum8 &&
        found_loop && found_local && found_via_local && found_counter &&
        found_zero && found_table);
  CHECK(found_puts && found_printf && found_ext_data && found_ext_fn);
  free(sh);
  free(file);
}

static void check_coff_object(const char *path) {
  size_t len;
  unsigned char *file = read_file(path, &len);
  uint16_t nsec;
  uint32_t sym_off, nsym;
  const unsigned char *secs;
  const unsigned char *strtab;
  uint32_t strtab_size = 0;
  int have_text = 0, have_rodata = 0, have_data = 0, have_bss = 0;
  int text_nonempty = 0, rodata_nonempty = 0, data_nonempty = 0;
  int bss_size = 0;
  uint32_t total_relocs = 0;
  int found_add = 0, found_mem_ops = 0, found_sum8 = 0;
  int found_local = 0, found_via_local = 0;
  int found_counter = 0, found_zero = 0, found_table = 0;
  int found_puts = 0, found_printf = 0, found_ext_data = 0, found_ext_fn = 0;
  uint16_t i;
  uint32_t s;
  uint32_t si = 0;

  CHECK(len >= 20);
  CHECK(rd16(file) == 0x8664);
  nsec = rd16(file + 2);
  sym_off = rd32(file + 8);
  nsym = rd32(file + 12);
  CHECK(rd16(file + 16) == 0);
  CHECK(nsec >= 4);
  CHECK(20u + (uint32_t)nsec * 40u <= len);
  secs = file + 20;
  for (i = 0; i < nsec; i++) {
    const unsigned char *sh = secs + (uint32_t)i * 40u;
    char name[9];
    uint32_t raw_size = rd32(sh + 16);
    uint32_t raw_ptr = rd32(sh + 20);
    uint32_t rel_ptr = rd32(sh + 24);
    uint16_t nrel = rd16(sh + 32);
    memcpy(name, sh, 8);
    name[8] = '\0';
    if (rd32(sh) == 0) {
      /* long section name forms are not produced for the fixed sections */
      continue;
    }
    total_relocs += nrel;
    if (strcmp(name, ".text") == 0) {
      have_text = 1;
      if (raw_size > 0 && raw_ptr + raw_size <= len)
        text_nonempty = 1;
      CHECK(rel_ptr == 0 || rel_ptr + (uint32_t)nrel * 10u <= len);
    } else if (strcmp(name, ".rodata") == 0) {
      have_rodata = 1;
      if (raw_size > 0 && raw_ptr + raw_size <= len)
        rodata_nonempty = 1;
    } else if (strcmp(name, ".data") == 0) {
      have_data = 1;
      if (raw_size > 0 && raw_ptr + raw_size <= len)
        data_nonempty = 1;
      CHECK(rel_ptr == 0 || rel_ptr + (uint32_t)nrel * 10u <= len);
    } else if (strcmp(name, ".bss") == 0) {
      have_bss = 1;
      if (rd32(sh + 8) > 0 || raw_size > 0)
        bss_size = 1;
    }
  }
  CHECK(have_text && have_rodata && have_data && have_bss);
  CHECK(text_nonempty && rodata_nonempty && data_nonempty && bss_size);
  CHECK(total_relocs >= 10);
  CHECK(sym_off != 0 && nsym > 0 && sym_off + (uint64_t)nsym * 18u <= len);
  if (sym_off + (uint64_t)nsym * 18u + 4u <= len) {
    strtab = file + sym_off + (uint64_t)nsym * 18u;
    strtab_size = rd32(strtab);
    CHECK(strtab_size <= 4u + (len - (sym_off + (uint64_t)nsym * 18u)));
  }
  if (sym_off + (uint64_t)nsym * 18u + 4u <= len)
    strtab = file + sym_off + (uint64_t)nsym * 18u;
  else
    strtab = NULL;
  while (si < nsym) {
    const unsigned char *sym = file + sym_off + (uint64_t)si * 18u;
    char name[256];
    unsigned char naux = sym[17];
    if (rd32(sym) == 0) {
      uint32_t off = rd32(sym + 4);
      if (strtab && off >= 4 && off < strtab_size) {
        size_t avail = strtab_size - off;
        size_t copy_len = avail < sizeof name - 1 ? avail : sizeof name - 1;
        memcpy(name, strtab + off, copy_len);
        name[copy_len] = '\0';
      } else {
        name[0] = '\0';
      }
    } else {
      size_t n = 0;
      while (n < 8 && sym[n] != '\0') {
        name[n] = (char)sym[n];
        n++;
      }
      name[n] = '\0';
    }
    if (strcmp(name, "add") == 0)
      found_add = 1;
    else if (strcmp(name, "mem_ops") == 0)
      found_mem_ops = 1;
    else if (strcmp(name, "sum8") == 0)
      found_sum8 = 1;
    else if (strcmp(name, "local_mul") == 0)
      found_local = 1;
    else if (strcmp(name, "via_local") == 0)
      found_via_local = 1;
    else if (strcmp(name, "g_counter") == 0)
      found_counter = 1;
    else if (strcmp(name, "g_zero") == 0)
      found_zero = 1;
    else if (strcmp(name, "g_table") == 0)
      found_table = 1;
    else if (strcmp(name, "puts") == 0)
      found_puts = 1;
    else if (strcmp(name, "printf") == 0)
      found_printf = 1;
    else if (strcmp(name, "ext_data") == 0)
      found_ext_data = 1;
    else if (strcmp(name, "ext_fn") == 0)
      found_ext_fn = 1;
    si += 1u + (uint32_t)naux;
    (void)s;
  }
  CHECK(found_add && found_mem_ops && found_sum8 && found_local &&
        found_via_local);
  CHECK(found_counter && found_zero && found_table);
  CHECK(found_puts && found_printf && found_ext_data && found_ext_fn);
  free(file);
}

static void check_intrinsics_object(const char *path) {
  static const unsigned char lfence[] = {0x0F, 0xAE, 0xE8};
  static const unsigned char mfence[] = {0x0F, 0xAE, 0xF0};
  static const unsigned char sfence[] = {0x0F, 0xAE, 0xF8};
  static const unsigned char pause_insn[] = {0xF3, 0x90};
  static const unsigned char rdtsc_seq[] = {0x0F, 0x31, 0x48, 0xC1,
                                            0xE2, 0x20, 0x48, 0x09, 0xD0};
  static const unsigned char rdtscp_seq[] = {
      0x0F, 0x01, 0xF9, 0x48, 0xC1, 0xE2, 0x20,
      0x48, 0x09, 0xD0, 0x41, 0x89, 0x0B};
  static const char *helper_names[] = {
      "__qcc_mm_lfence", "__qcc_mm_mfence", "__qcc_mm_sfence",
      "__qcc_mm_pause",  "__qcc_rdtsc",    "__qcc_rdtscp"};
  unsigned char *file;
  size_t len, i;

  file = read_file(path, &len);
  CHECK(file_contains_bytes(file, len, lfence, sizeof lfence));
  CHECK(file_contains_bytes(file, len, mfence, sizeof mfence));
  CHECK(file_contains_bytes(file, len, sfence, sizeof sfence));
  CHECK(file_contains_bytes(file, len, pause_insn, sizeof pause_insn));
  CHECK(file_contains_bytes(file, len, rdtsc_seq, sizeof rdtsc_seq));
  CHECK(file_contains_bytes(file, len, rdtscp_seq, sizeof rdtscp_seq));
  for (i = 0; i < sizeof helper_names / sizeof helper_names[0]; i++)
    CHECK(!file_contains_text(file, len, helper_names[i]));
  free(file);
}

static void check_tls_elf_object(const char *path) {
  size_t len;
  unsigned char *file = read_file(path, &len);
  uint64_t shoff;
  uint16_t shentsize, shnum, shstrndx;
  ElfSection *sh;
  ElfSection tdata, tbss, rela_text, symtab, strtab;
  const char *shstr;
  const char *strs;
  int have_tdata, have_tbss, have_rela_text, have_symtab, have_strtab;
  uint32_t i;
  uint32_t nsyms;
  uint32_t tls_init_idx = UINT32_MAX, tls_blob_idx = UINT32_MAX;
  uint32_t tls_zero_idx = UINT32_MAX, ext_tls_idx = UINT32_MAX;
  uint32_t tpoff_count = 0;

  CHECK(len >= 64);
  shoff = rd64(file + 40);
  shentsize = rd16(file + 58);
  shnum = rd16(file + 60);
  shstrndx = rd16(file + 62);
  CHECK(shentsize == 64 && shnum > 0 && shoff + (uint64_t)shnum * 64 <= len);
  sh = calloc(shnum, sizeof *sh);
  CHECK(sh != NULL);
  for (i = 0; i < shnum; i++) {
    const unsigned char *p = file + shoff + (uint64_t)i * 64;
    sh[i].hdr_off = shoff + (uint64_t)i * 64;
    sh[i].offset = rd64(p + 24);
    sh[i].size = rd64(p + 32);
    sh[i].link = rd32(p + 40);
    sh[i].type = rd32(p + 4);
    sh[i].entsize = rd64(p + 56);
  }
  shstr = (const char *)file + sh[shstrndx].offset;
  have_tdata = elf_find_section(file, len, sh, shnum, shstr,
                                sh[shstrndx].size, ".tdata", &tdata);
  have_tbss = elf_find_section(file, len, sh, shnum, shstr,
                               sh[shstrndx].size, ".tbss", &tbss);
  have_rela_text = elf_find_section(file, len, sh, shnum, shstr,
                                    sh[shstrndx].size, ".rela.text",
                                    &rela_text);
  have_symtab = elf_find_section(file, len, sh, shnum, shstr,
                                 sh[shstrndx].size, ".symtab", &symtab);
  have_strtab = elf_find_section(file, len, sh, shnum, shstr,
                                 sh[shstrndx].size, ".strtab", &strtab);
  CHECK(have_tdata && have_tbss && have_rela_text && have_symtab &&
        have_strtab);
  CHECK(tdata.type == 1 && rd64(file + tdata.hdr_off + 8) == 0x403);
  CHECK(tdata.size == 8);
  CHECK(memcmp(file + tdata.offset, "\x07\x00\x00\x00\x01\x02\x03\x04",
               8) == 0);
  CHECK(tbss.type == 8 && rd64(file + tbss.hdr_off + 8) == 0x403);
  CHECK(tbss.size == 8);
  CHECK(rela_text.type == 4 && rela_text.size % 24 == 0);
  CHECK(rela_text.link > 0 && rela_text.link < shnum);
  CHECK(symtab.entsize == 24 && symtab.offset + symtab.size <= len);
  CHECK(strtab.offset + strtab.size <= len);
  strs = (const char *)file + strtab.offset;
  nsyms = (uint32_t)(symtab.size / 24);
  for (i = 0; i < nsyms; i++) {
    const unsigned char *sym = file + symtab.offset + (uint64_t)i * 24;
    uint32_t name_off = rd32(sym);
    const char *name = name_off < strtab.size ? strs + name_off : "";
    uint8_t info = sym[4];
    uint16_t shndx = rd16(sym + 6);
    uint64_t value = rd64(sym + 8);
    uint64_t size = rd64(sym + 16);
    if (strcmp(name, "tls_init") == 0) {
      tls_init_idx = i;
      CHECK(info == 0x16 && shndx == 5 && value == 0 && size == 4);
    } else if (strcmp(name, "tls_blob") == 0) {
      tls_blob_idx = i;
      CHECK(info == 0x16 && shndx == 5 && value == 4 && size == 4);
    } else if (strcmp(name, "tls_zero") == 0) {
      tls_zero_idx = i;
      CHECK(info == 0x16 && shndx == 6 && value == 0 && size == 8);
    } else if (strcmp(name, "ext_tls") == 0) {
      ext_tls_idx = i;
      CHECK(info == 0x16 && shndx == 0 && value == 0 && size == 0);
    }
  }
  CHECK(tls_init_idx != UINT32_MAX && tls_blob_idx != UINT32_MAX);
  CHECK(tls_zero_idx != UINT32_MAX && ext_tls_idx != UINT32_MAX);
  for (i = 0; i < (uint32_t)(rela_text.size / 24); i++) {
    const unsigned char *r = file + rela_text.offset + (uint64_t)i * 24;
    uint64_t info = rd64(r + 8);
    uint32_t type = (uint32_t)(info & 0xffffffffu);
    uint32_t sym = (uint32_t)(info >> 32);
    int64_t addend = (int64_t)rd64(r + 16);
    if (type != 23)
      continue;
    tpoff_count++;
    CHECK(addend == 0);
    CHECK(sym == tls_init_idx || sym == tls_blob_idx ||
          sym == tls_zero_idx || sym == ext_tls_idx);
  }
  CHECK(tpoff_count == 4);
  free(sh);
  free(file);
}

static void make_object_path(char *buf, size_t cap, const char *stem) {
  const char *tmp = getenv("TEMP");
  if (!tmp || !*tmp)
    tmp = getenv("TMP");
  if (!tmp || !*tmp)
    tmp = ".";
  snprintf(buf, cap, "%s/qcc_test_x86_lower_%s", tmp, stem);
}

int main(void) {
  IrModule *m = build_core_module();
  const char *err = NULL;
  X86Object *obj;
  char elf_path[512];
  char coff_path[512];
  int keep = getenv("QCC_X86_LOWER_KEEP") != NULL;

  obj = x86_lower_module(m, target_x86_64_linux(), &err);
  if (!obj) {
    fprintf(stderr, "ELF lower failed: %s\n", err ? err : "<no error>");
    return 1;
  }
  CHECK(err == NULL);
  make_object_path(elf_path, sizeof elf_path, "elf.o");
  CHECK(x86_object_write(obj, elf_path) == 0);
  x86_object_free(obj);
  check_elf_object(elf_path);

  err = NULL;
  obj = x86_lower_module(m, target_x86_64_windows(), &err);
  if (!obj) {
    fprintf(stderr, "COFF lower failed: %s\n", err ? err : "<no error>");
    return 1;
  }
  CHECK(err == NULL);
  make_object_path(coff_path, sizeof coff_path, "coff.obj");
  CHECK(x86_object_write(obj, coff_path) == 0);
  x86_object_free(obj);
  check_coff_object(coff_path);

  {
    IrModule *vm = build_variadic_module();
    static const char *va_names[] = {"va_int", "va_dbl", "va_flt",
                                     "va_long", "va_ptr"};
    char va_elf_path[512];
    char va_coff_path[512];
    unsigned char *file;
    size_t len, i;

    err = NULL;
    obj = x86_lower_module(vm, target_x86_64_linux(), &err);
    if (!obj) {
      fprintf(stderr, "variadic ELF lower failed: %s\n",
              err ? err : "<no error>");
      return 1;
    }
    CHECK(err == NULL);
    make_object_path(va_elf_path, sizeof va_elf_path, "va_elf.o");
    CHECK(x86_object_write(obj, va_elf_path) == 0);
    x86_object_free(obj);
    file = read_file(va_elf_path, &len);
    for (i = 0; i < sizeof va_names / sizeof va_names[0]; i++)
      CHECK(file_contains_text(file, len, va_names[i]));
    free(file);

    err = NULL;
    obj = x86_lower_module(vm, target_x86_64_windows(), &err);
    if (!obj) {
      fprintf(stderr, "variadic COFF lower failed: %s\n",
              err ? err : "<no error>");
      return 1;
    }
    CHECK(err == NULL);
    make_object_path(va_coff_path, sizeof va_coff_path, "va_coff.obj");
    CHECK(x86_object_write(obj, va_coff_path) == 0);
    x86_object_free(obj);
    file = read_file(va_coff_path, &len);
    for (i = 0; i < sizeof va_names / sizeof va_names[0]; i++)
      CHECK(file_contains_text(file, len, va_names[i]));
    free(file);

    if (!keep) {
      remove(va_elf_path);
      remove(va_coff_path);
    }
    ir_module_destroy(vm);
  }

  {
    IrModule *im = build_intrinsics_module();
    char intr_elf_path[512];
    char intr_coff_path[512];

    err = NULL;
    obj = x86_lower_module(im, target_x86_64_linux(), &err);
    if (!obj) {
      fprintf(stderr, "intrinsics ELF lower failed: %s\n",
              err ? err : "<no error>");
      return 1;
    }
    CHECK(err == NULL);
    make_object_path(intr_elf_path, sizeof intr_elf_path, "intr_elf.o");
    CHECK(x86_object_write(obj, intr_elf_path) == 0);
    x86_object_free(obj);
    check_intrinsics_object(intr_elf_path);

    err = NULL;
    obj = x86_lower_module(im, target_x86_64_windows(), &err);
    if (!obj) {
      fprintf(stderr, "intrinsics COFF lower failed: %s\n",
              err ? err : "<no error>");
      return 1;
    }
    CHECK(err == NULL);
    make_object_path(intr_coff_path, sizeof intr_coff_path, "intr_coff.obj");
    CHECK(x86_object_write(obj, intr_coff_path) == 0);
    x86_object_free(obj);
    check_intrinsics_object(intr_coff_path);

    if (!keep) {
      remove(intr_elf_path);
      remove(intr_coff_path);
    }
    ir_module_destroy(im);
  }

  {
    IrModule *tm = build_tls_elf_module();
    char tls_path[512];
    err = NULL;
    obj = x86_lower_module(tm, target_x86_64_linux(), &err);
    if (!obj) {
      fprintf(stderr, "TLS ELF lower failed: %s\n", err ? err : "<no error>");
      return 1;
    }
    CHECK(err == NULL);
    make_object_path(tls_path, sizeof tls_path, "tls_elf.o");
    CHECK(x86_object_write(obj, tls_path) == 0);
    x86_object_free(obj);
    check_tls_elf_object(tls_path);
    if (!keep)
      remove(tls_path);
    ir_module_destroy(tm);
  }

  {
    IrModule *bad = build_va_module();
    err = NULL;
    CHECK(x86_lower_module(bad, target_x86_64_linux(), &err) == NULL);
    CHECK(err != NULL && strstr(err, "va_") != NULL);
    ir_module_destroy(bad);
  }
  {
    IrModule *asm_module = build_asm_module();
    X86Object *asm_obj = NULL;

    err = NULL;
    asm_obj = x86_lower_module(asm_module, target_x86_64_linux(), &err);
    CHECK(asm_obj != NULL);
    CHECK(err == NULL);
    x86_object_free(asm_obj);
    ir_module_destroy(asm_module);
  }
  {
    IrModule *bad = build_tls_module();
    err = NULL;
    CHECK(x86_lower_module(bad, target_x86_64_windows(), &err) == NULL);
    CHECK(err != NULL && strstr(err, "thread-local") != NULL);
    ir_module_destroy(bad);
  }

  if (!keep) {
    remove(elf_path);
    remove(coff_path);
  } else {
    printf("kept %s and %s\n", elf_path, coff_path);
  }
  ir_module_destroy(m);
  printf("test_x86_lower: ok\n");
  return 0;
}
