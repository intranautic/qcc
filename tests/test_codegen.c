/*
 * Unit tests for the QBE IL builder and printer (src/codegen.c).
 *
 * Coverage: builder validation (every builder call must reject bad
 * operands and record an error), textual output shape, round trips
 * through the installed qbe(1), and two end-to-end fixtures that are
 * assembled, linked with gcc and executed.  Negative cases also check
 * that a failed module is never printed.
 *
 * Build (from the repository root):
 *   mkdir -p build
 *   gcc -D_DEFAULT_SOURCE -std=c99 -Iinclude tests/test_codegen.c \
 *       src/codegen.c -o build/test_codegen && ./build/test_codegen
 *
 * Requires qbe(1) and gcc on PATH; artifacts land in build/codegen-test/.
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "qcc/codegen.h"

static const QbeType* tw;
static const QbeType* tl;
static const QbeType* ts;
static const QbeType* td;

static char il_buf[256];
static char s_buf[256];
static char bin_buf[256];

static const char* il_path(const char* name) {
  snprintf(il_buf, sizeof(il_buf), "build/codegen-test/%s.il", name);
  return il_buf;
}

static const char* s_path(const char* name) {
  snprintf(s_buf, sizeof(s_buf), "build/codegen-test/%s.s", name);
  return s_buf;
}

static const char* bin_path(const char* name) {
  snprintf(bin_buf, sizeof(bin_buf), "build/codegen-test/%s.bin", name);
  return bin_buf;
}

static void run_ok(const char* cmd) {
  int st = system(cmd);
  assert(st != -1);
  assert(WIFEXITED(st));
  assert(WEXITSTATUS(st) == 0);
}

static int run_status(const char* cmd) {
  int st = system(cmd);
  assert(st != -1);
  assert(WIFEXITED(st));
  return WEXITSTATUS(st);
}

/* Print `m` to build/codegen-test/<name>.il; must succeed. */
static void write_module(QbeModule* m, const char* name) {
  FILE* f = fopen(il_path(name), "w");
  assert(f != NULL);
  assert(qbe_print(m, f) == 0);
  fclose(f);
}

/* Locate the backend used by this build: an explicit override, the
   bundled qcc-qbe shipped next to qcc, or a system qbe on PATH. */
static const char* qbe_program(void) {
  const char* env = getenv("QCC_QBE");
  if (env && env[0])
    return env;
  if (access("qcc-qbe", X_OK) == 0)
    return "./qcc-qbe";
  if (access("build/plain/qcc-qbe", X_OK) == 0)
    return "build/plain/qcc-qbe";
  if (access("build/release/qcc-qbe", X_OK) == 0)
    return "build/release/qcc-qbe";
  return "qbe";
}

/* Feed an emitted module to qbe; must exit 0. */
static void qbe_ok(const char* name) {
  char cmd[512];
  snprintf(cmd, sizeof(cmd), "%s -t amd64_sysv -o %s %s", qbe_program(),
           s_path(name), il_path(name));
  run_ok(cmd);
}

/* Full pipeline: emit, assemble with qbe, link with gcc, run; the
   process must exit with `expected`. */
static void build_and_run(QbeModule* m, const char* name, int expected) {
  char cmd[768];
  write_module(m, name);
  qbe_ok(name);
  snprintf(cmd, sizeof(cmd), "gcc %s -o %s", s_path(name), bin_path(name));
  run_ok(cmd);
  snprintf(cmd, sizeof(cmd), "%s", bin_path(name));
  assert(run_status(cmd) == expected);
}

/* A failed module must refuse to print and leave the output empty. */
static void print_refused(QbeModule* m) {
  FILE* f = fopen("build/codegen-test/refused.il", "w");
  int c;
  assert(f != NULL);
  assert(qbe_print(m, f) == -1);
  fclose(f);
  f = fopen("build/codegen-test/refused.il", "rb");
  assert(f != NULL);
  c = fgetc(f);
  fclose(f);
  assert(c == EOF);
}

/* Every negative case: the call fails, an error is recorded, and the
   module cannot be printed. */
static void check_failed(QbeModule* m) {
  assert(qbe_error(m) != NULL);
  print_refused(m);
}

int main(void) {
  tw = qbe_type_base(QBE_W);
  tl = qbe_type_base(QBE_L);
  ts = qbe_type_base(QBE_S);
  td = qbe_type_base(QBE_D);

  run_ok("mkdir -p build/codegen-test");

  /* ---- Exact printer output ------------------------------------- */

  {
    QbeModule* m = qbe_module_new();
    QbeData* d = qbe_data(m, "vals", 4);
    QbeFunc* f;
    char* buf = NULL;
    size_t len = 0;
    FILE* ms = open_memstream(&buf, &len);
    assert(ms != NULL);
    assert(qbe_data_w(m, d, 10) == 0);
    assert(qbe_data_w(m, d, 32) == 0);
    f = qbe_func(m, "main", tw, 1);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_ret_val(m, f, qbe_imm_w(0)) == 0);
    assert(qbe_print(m, ms) == 0);
    fclose(ms);
    assert(strcmp(buf,
                   "data $vals = align 4 {\n"
                   "  w 10,\n"
                   "  w 32,\n"
                   "}\n"
                   "\n"
                   "export function w $main() {\n"
                   "@entry\n"
                   "\tret 0\n"
                   "}\n"
                   "\n") == 0);
    free(buf);
    qbe_module_destroy(m);
  }

  {
    /* Params, arithmetic, comparison (typed mnemonic), phi with a
       forward-referenced temp, call, jnz, multiple blocks. */
    QbeModule* m = qbe_module_new();
    QbeFunc* sq = qbe_func(m, "sq", tw, 1);
    QbeFunc* f;
    QbePhiArg pa[2];
    char* buf = NULL;
    size_t len = 0;
    FILE* ms = open_memstream(&buf, &len);
    assert(ms != NULL);
    assert(qbe_func_param(m, sq, tw, "x") == 0);
    assert(qbe_block(m, sq, "entry") != NULL);
    assert(qbe_binop(m, sq, QBE_MUL, "r", qbe_temp(tw, "x"),
                     qbe_temp(tw, "x")) == 0);
    assert(qbe_ret_val(m, sq, qbe_temp(tw, "r")) == 0);

    f = qbe_func(m, "main", tw, 1);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_jmp(m, f, "loop") == 0);
    assert(qbe_block(m, f, "loop") != NULL);
    pa[0].label = "entry";
    pa[0].val = qbe_imm_w(1);
    pa[1].label = "body";
    pa[1].val = qbe_temp(tw, "inext");
    assert(qbe_phi(m, f, tw, "i", 2, pa) == 0);
    assert(qbe_cmp(m, f, QBE_CSLT, "c", qbe_temp(tw, "i"),
                   qbe_imm_w(5)) == 0);
    assert(qbe_jnz(m, f, qbe_temp(tw, "c"), "body", "done") == 0);
    assert(qbe_block(m, f, "body") != NULL);
    {
      QbeVal ca[1];
      ca[0] = qbe_temp(tw, "i");
      assert(qbe_call(m, f, tw, "s", "sq", 1, ca) == 0);
    }
    assert(qbe_binop(m, f, QBE_ADD, "inext", qbe_temp(tw, "i"),
                     qbe_imm_w(1)) == 0);
    assert(qbe_jmp(m, f, "loop") == 0);
    assert(qbe_block(m, f, "done") != NULL);
    assert(qbe_ret_val(m, f, qbe_imm_w(0)) == 0);

    assert(qbe_print(m, ms) == 0);
    fclose(ms);
    assert(strcmp(buf,
                   "export function w $sq(w %x) {\n"
                   "@entry\n"
                   "\t%r =w mul %x, %x\n"
                   "\tret %r\n"
                   "}\n"
                   "\n"
                   "export function w $main() {\n"
                   "@entry\n"
                   "\tjmp @loop\n"
                   "@loop\n"
                   "\t%i =w phi @entry 1, @body %inext\n"
                   "\t%c =w csltw %i, 5\n"
                   "\tjnz %c, @body, @done\n"
                   "@body\n"
                   "\t%s =w call $sq(w %i)\n"
                   "\t%inext =w add %i, 1\n"
                   "\tjmp @loop\n"
                   "@done\n"
                   "\tret 0\n"
                   "}\n"
                   "\n") == 0);
    free(buf);
    qbe_module_destroy(m);
  }

  /* ---- Truncation: immediates and folded wide constants --------- */

  {
    /* qbe_trunc must narrow a wide immediate itself and must not emit
       a `w copy` of a wide temporary (QBE 1.2 then prints an invalid
       movl immediate for folded constants). */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "truncs", tw, 0);
    char* buf = NULL;
    size_t len = 0;
    FILE* ms;
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_local(m, f, tl, "wide") == 0);
    assert(qbe_trunc(m, f, "imm", qbe_imm_l(-9000000000LL)) == 0);
    assert(qbe_trunc(m, f, "tmp", qbe_temp(tl, "wide")) == 0);
    assert(qbe_binop(m, f, QBE_ADD, "sum", qbe_temp(tw, "imm"),
                     qbe_temp(tw, "tmp")) == 0);
    assert(qbe_ret_val(m, f, qbe_temp(tw, "sum")) == 0);
    ms = open_memstream(&buf, &len);
    assert(ms != NULL);
    assert(qbe_print(m, ms) == 0);
    fclose(ms);
    assert(strcmp(buf,
                  "function w $truncs() {\n"
                  "@entry\n"
                  "\t%imm =w copy -410065408\n"
                  "\t%tmp =w and %wide, -1\n"
                  "\t%sum =w add %imm, %tmp\n"
                  "\tret %sum\n"
                  "}\n"
                  "\n") == 0);
    free(buf);
    qbe_module_destroy(m);
  }

  {
    /* Folded storel/loadl constant truncated to w, assembled with
       fatal warnings so the old QBE movl truncation warning fails. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "main", tw, 1);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_alloc(m, f, QBE_ALLOC8, qbe_imm_w(8), "slot") == 0);
    assert(qbe_store(m, f, QBE_STOREL, qbe_imm_l(4294967297LL),
                     qbe_temp(tl, "slot")) == 0);
    assert(qbe_load(m, f, QBE_LOADL, "wide", qbe_temp(tl, "slot")) == 0);
    assert(qbe_trunc(m, f, "low", qbe_temp(tl, "wide")) == 0);
    assert(qbe_ret_val(m, f, qbe_temp(tw, "low")) == 0);
    write_module(m, "trunc_fold");
    qbe_ok("trunc_fold");
    run_ok("gcc -Wa,--fatal-warnings build/codegen-test/trunc_fold.s "
           "-o build/codegen-test/trunc_fold.bin");
    assert(run_status("build/codegen-test/trunc_fold.bin") == 1);
    qbe_module_destroy(m);
  }

  /* ---- Executable fixture A: globals and pointer arithmetic ----- */

  {
    /* (10 + 32) * 2 - 22 = 62 */
    QbeModule* m = qbe_module_new();
    QbeData* vals = qbe_data(m, "vals", 4);
    QbeFunc* f;
    assert(qbe_data_w(m, vals, 10) == 0);
    assert(qbe_data_w(m, vals, 32) == 0);
    f = qbe_func(m, "main", tw, 1);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_load(m, f, QBE_LOADW, "a", qbe_global("vals")) == 0);
    assert(qbe_copy(m, f, "p", qbe_global("vals")) == 0);
    assert(qbe_binop(m, f, QBE_ADD, "q", qbe_temp(tl, "p"),
                     qbe_imm_l(4)) == 0);
    assert(qbe_load(m, f, QBE_LOADW, "b", qbe_temp(tl, "q")) == 0);
    assert(qbe_binop(m, f, QBE_ADD, "s", qbe_temp(tw, "a"),
                     qbe_temp(tw, "b")) == 0);
    assert(qbe_binop(m, f, QBE_MUL, "t", qbe_temp(tw, "s"),
                     qbe_imm_w(2)) == 0);
    assert(qbe_binop(m, f, QBE_SUB, "u", qbe_temp(tw, "t"),
                     qbe_imm_w(22)) == 0);
    assert(qbe_ret_val(m, f, qbe_temp(tw, "u")) == 0);
    build_and_run(m, "fixture_a", 62);
    qbe_module_destroy(m);
  }

  /* ---- Executable fixture B: loop with phi, call, stack slot ---- */

  {
    /* Sum of squares 1..4 = 1 + 4 + 9 + 16 = 30, staged through an
       alloc4'd stack slot. */
    QbeModule* m = qbe_module_new();
    QbeFunc* sq = qbe_func(m, "sq", tw, 1);
    QbeFunc* f;
    QbePhiArg pa[2];
    assert(qbe_func_param(m, sq, tw, "x") == 0);
    assert(qbe_block(m, sq, "entry") != NULL);
    assert(qbe_binop(m, sq, QBE_MUL, "r", qbe_temp(tw, "x"),
                     qbe_temp(tw, "x")) == 0);
    assert(qbe_ret_val(m, sq, qbe_temp(tw, "r")) == 0);

    f = qbe_func(m, "main", tw, 1);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_jmp(m, f, "loop") == 0);
    assert(qbe_block(m, f, "loop") != NULL);
    pa[0].label = "entry";
    pa[0].val = qbe_imm_w(1);
    pa[1].label = "body";
    pa[1].val = qbe_temp(tw, "inext");
    assert(qbe_phi(m, f, tw, "i", 2, pa) == 0);
    pa[0].val = qbe_imm_w(0);
    pa[1].val = qbe_temp(tw, "snext");
    assert(qbe_phi(m, f, tw, "sum", 2, pa) == 0);
    assert(qbe_cmp(m, f, QBE_CSLT, "c", qbe_temp(tw, "i"),
                   qbe_imm_w(5)) == 0);
    assert(qbe_jnz(m, f, qbe_temp(tw, "c"), "body", "done") == 0);

    assert(qbe_block(m, f, "body") != NULL);
    {
      QbeVal ca[1];
      ca[0] = qbe_temp(tw, "i");
      assert(qbe_call(m, f, tw, "sqv", "sq", 1, ca) == 0);
    }
    assert(qbe_binop(m, f, QBE_ADD, "snext", qbe_temp(tw, "sum"),
                     qbe_temp(tw, "sqv")) == 0);
    assert(qbe_binop(m, f, QBE_ADD, "inext", qbe_temp(tw, "i"),
                     qbe_imm_w(1)) == 0);
    assert(qbe_jmp(m, f, "loop") == 0);

    assert(qbe_block(m, f, "done") != NULL);
    assert(qbe_alloc(m, f, QBE_ALLOC4, qbe_imm_w(4), "slot") == 0);
    assert(qbe_store(m, f, QBE_STOREW, qbe_temp(tw, "sum"),
                     qbe_temp(tl, "slot")) == 0);
    assert(qbe_load(m, f, QBE_LOADW, "out", qbe_temp(tl, "slot")) == 0);
    assert(qbe_ret_val(m, f, qbe_temp(tw, "out")) == 0);
    build_and_run(m, "fixture_b", 30);
    qbe_module_destroy(m);
  }

  /* ---- Kitchen sink: every instruction, qbe round trip --------- */

  {
    QbeModule* m = qbe_module_new();
    const QbeType* inner = qbe_type_aggregate(m, "inner", 0);
    const QbeType* outer;
    const QbeType* empty = qbe_type_aggregate(m, "empty", 0);
    QbeData* msg;
    QbeData* arr;
    QbeFunc *is, *id, *vee, *haltee, *sink;
    QbeOp op;
    QbeCmp cmp;
    QbeLoad ld;
    QbeStore st;
    QbeExt ex;
    int k;

    assert(inner != NULL && empty != NULL);
    assert(qbe_type_field(m, inner, tw, 4) == 0);
    outer = qbe_type_aggregate(m, "outer", 8);
    assert(outer != NULL);
    assert(qbe_type_field(m, outer, tw, 4) == 0);
    assert(qbe_type_field(m, outer, tl, 8) == 0);
    assert(qbe_type_field(m, outer, inner, 2) == 0);

    msg = qbe_data(m, "msg", 0);
    assert(msg != NULL);
    assert(qbe_data_str(m, msg, "hello\n", 6) == 0);
    assert(qbe_data_zero(m, msg, 3) == 0);
    assert(qbe_data_w(m, msg, -5) == 0);
    assert(qbe_data_l(m, msg, -1234567890123LL) == 0);
    arr = qbe_data(m, "arr", 4);
    assert(arr != NULL);
    assert(qbe_data_w(m, arr, 1) == 0);
    assert(qbe_data_w(m, arr, 2) == 0);

    is = qbe_func(m, "ident_s", ts, 1);
    assert(is != NULL);
    assert(qbe_func_param(m, is, ts, "x") == 0);
    assert(qbe_block(m, is, "entry") != NULL);
    assert(qbe_copy(m, is, "y", qbe_temp(ts, "x")) == 0);
    assert(qbe_ret_val(m, is, qbe_temp(ts, "y")) == 0);

    id = qbe_func(m, "ident_d", td, 0);
    assert(id != NULL);
    assert(qbe_func_param(m, id, td, "x") == 0);
    assert(qbe_block(m, id, "entry") != NULL);
    assert(qbe_copy(m, id, "y", qbe_temp(td, "x")) == 0);
    assert(qbe_ret_val(m, id, qbe_temp(td, "y")) == 0);

    vee = qbe_func(m, "vee", NULL, 0);
    assert(vee != NULL);
    assert(qbe_block(m, vee, "entry") != NULL);
    assert(qbe_ret(m, vee) == 0);

    haltee = qbe_func(m, "haltee", NULL, 0);
    assert(haltee != NULL);
    assert(qbe_block(m, haltee, "entry") != NULL);
    assert(qbe_hlt(m, haltee) == 0);

    sink = qbe_func(m, "sink", tw, 0);
    assert(sink != NULL);
    assert(qbe_func_param(m, sink, tw, "a") == 0);
    assert(qbe_func_param(m, sink, tl, "b") == 0);
    assert(qbe_block(m, sink, "entry") != NULL);

    /* All arithmetic and bitwise ops, w and l. */
    for (op = 0; op <= QBE_SHR; op++) {
      char rn[8];
      snprintf(rn, sizeof(rn), "b%d", (int)op);
      assert(qbe_binop(m, sink, op, rn, qbe_temp(tw, "a"),
                       qbe_imm_w(3)) == 0);
      snprintf(rn, sizeof(rn), "l%d", (int)op);
      assert(qbe_binop(m, sink, op, rn, qbe_temp(tl, "b"),
                       qbe_imm_l(3)) == 0);
    }
    /* All comparisons, w and l. */
    for (cmp = 0; cmp <= QBE_CUGE; cmp++) {
      char rn[8];
      snprintf(rn, sizeof(rn), "cw%d", (int)cmp);
      assert(qbe_cmp(m, sink, cmp, rn, qbe_temp(tw, "a"),
                     qbe_imm_w(3)) == 0);
      snprintf(rn, sizeof(rn), "cl%d", (int)cmp);
      assert(qbe_cmp(m, sink, cmp, rn, qbe_temp(tl, "b"),
                     qbe_imm_l(3)) == 0);
    }

    assert(qbe_copy(m, sink, "ap", qbe_global("msg")) == 0);

    /* All loads (base and extending forms). */
    for (ld = 0; ld <= QBE_LOADUW; ld++) {
      const char* names[] = {"ldw", "ldl", "fs", "fd",
                             "lsb", "lub", "lsh", "luh", "lsw", "luw"};
      assert(qbe_load(m, sink, ld, names[ld], qbe_temp(tl, "ap")) == 0);
    }
    /* All stores, to a temp address and to globals. */
    for (st = 0; st <= QBE_STORED; st++) {
      QbeVal v;
      if (st == QBE_STORES)
        v = qbe_temp(ts, "fs");
      else if (st == QBE_STORED)
        v = qbe_temp(td, "fd");
      else if (st == QBE_STOREL)
        v = qbe_temp(tl, "ldl");
      else
        v = qbe_temp(tw, "ldw");
      assert(qbe_store(m, sink, st, v, qbe_temp(tl, "ap")) == 0);
    }
    assert(qbe_store(m, sink, QBE_STOREW, qbe_imm_w(42),
                     qbe_global("arr")) == 0);
    assert(qbe_store(m, sink, QBE_STOREL, qbe_imm_l(7),
                     qbe_global("arr")) == 0);

    /* Copies and negs across all base types. */
    assert(qbe_copy(m, sink, "cpw", qbe_temp(tw, "b0")) == 0);
    assert(qbe_copy(m, sink, "cpl", qbe_global("msg")) == 0);
    assert(qbe_neg(m, sink, "nw", qbe_temp(tw, "b0")) == 0);
    assert(qbe_neg(m, sink, "nl", qbe_temp(tl, "l0")) == 0);
    assert(qbe_neg(m, sink, "ns", qbe_temp(ts, "fs")) == 0);
    assert(qbe_neg(m, sink, "nd", qbe_temp(td, "fd")) == 0);

    /* All allocs; one takes its size from an l parameter. */
    assert(qbe_alloc(m, sink, QBE_ALLOC2, qbe_imm_w(2), "al2") == 0);
    assert(qbe_alloc(m, sink, QBE_ALLOC4, qbe_imm_w(4), "al4") == 0);
    assert(qbe_alloc(m, sink, QBE_ALLOC8, qbe_temp(tl, "b"), "al8") == 0);
    assert(qbe_alloc(m, sink, QBE_ALLOC16, qbe_imm_l(16), "al16") == 0);

    /* All extensions, on w and l operands. */
    for (ex = 0; ex <= QBE_EXTUW; ex++) {
      const char* names[] = {"esb", "eub", "esh", "euh", "esw", "euw"};
      assert(qbe_ext(m, sink, ex, names[ex], qbe_temp(tw, "b0")) == 0);
    }
    assert(qbe_ext(m, sink, QBE_EXTUW, "exl", qbe_temp(tl, "l1")) == 0);

    /* Calls: known callees (signature-checked), unknown callees. */
    {
      QbeVal ca[1];
      ca[0] = qbe_temp(ts, "fs");
      assert(qbe_call(m, sink, ts, "sres", "ident_s", 1, ca) == 0);
      ca[0] = qbe_temp(td, "fd");
      assert(qbe_call(m, sink, td, "dres", "ident_d", 1, ca) == 0);
    }
    {
      QbeVal ca[3];
      ca[0] = qbe_temp(ts, "fs");
      ca[1] = qbe_temp(td, "fd");
      ca[2] = qbe_imm_l(7);
      assert(qbe_call(m, sink, NULL, NULL, "unknown_void", 3, ca) == 0);
    }
    {
      QbeVal ca[2];
      ca[0] = qbe_temp(tw, "a");
      ca[1] = qbe_temp(tl, "b");
      assert(qbe_call(m, sink, tl, "ur", "unknown_ext", 2, ca) == 0);
    }

    /* Terminators and phis with matched predecessors. */
    assert(qbe_jnz(m, sink, qbe_temp(tw, "cw0"), "mid", "last") == 0);
    assert(qbe_block(m, sink, "mid") != NULL);
    assert(qbe_copy(m, sink, "s2", qbe_temp(ts, "sres")) == 0);
    assert(qbe_jnz(m, sink, qbe_temp(tl, "cl0"), "fin", "last") == 0);
    assert(qbe_block(m, sink, "last") != NULL);
    {
      QbePhiArg pa[2];
      pa[0].label = "entry";
      pa[0].val = qbe_imm_w(10);
      pa[1].label = "mid";
      pa[1].val = qbe_imm_w(20);
      assert(qbe_phi(m, sink, tw, "ph2", 2, pa) == 0);
    }
    assert(qbe_binop(m, sink, QBE_ADD, "fin0", qbe_temp(tw, "ph2"),
                     qbe_imm_w(1)) == 0);
    assert(qbe_jmp(m, sink, "fin") == 0);
    assert(qbe_block(m, sink, "fin") != NULL);
    {
      QbePhiArg pa[2];
      pa[0].label = "mid";
      pa[0].val = qbe_imm_w(1);
      pa[1].label = "last";
      pa[1].val = qbe_temp(tw, "fin0");
      assert(qbe_phi(m, sink, tw, "ph", 2, pa) == 0);
    }
    assert(qbe_binop(m, sink, QBE_ADD, "fin1", qbe_temp(tw, "ph"),
                     qbe_temp(tw, "cpw")) == 0);
    assert(qbe_ret_val(m, sink, qbe_temp(tw, "fin1")) == 0);

    write_module(m, "kitchen");
    qbe_ok("kitchen");
    qbe_module_destroy(m);
    (void)k;
  }

  /* ---- Builder validation: types and data ----------------------- */

  {
    /* Duplicate type name. */
    QbeModule* m = qbe_module_new();
    assert(qbe_type_aggregate(m, "t", 0) != NULL);
    assert(qbe_type_aggregate(m, "t", 0) == NULL);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Alignment must be a power of two. */
    QbeModule* m = qbe_module_new();
    assert(qbe_type_aggregate(m, "t", 3) == NULL);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Names use the qbe charset. */
    QbeModule* m = qbe_module_new();
    assert(qbe_type_aggregate(m, "9x", 0) == NULL);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Base types cannot take fields. */
    QbeModule* m = qbe_module_new();
    assert(qbe_type_field(m, tw, tw, 4) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* w data items are 32-bit. */
    QbeModule* m = qbe_module_new();
    QbeData* d = qbe_data(m, "d", 0);
    assert(d != NULL);
    assert(qbe_data_w(m, d, 4294967296LL) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Duplicate data name. */
    QbeModule* m = qbe_module_new();
    assert(qbe_data(m, "d", 0) != NULL);
    assert(qbe_data(m, "d", 0) == NULL);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Data and functions share the $ namespace. */
    QbeModule* m = qbe_module_new();
    assert(qbe_data(m, "x", 0) != NULL);
    assert(qbe_func(m, "x", tw, 0) == NULL);
    check_failed(m);
    qbe_module_destroy(m);
  }

  /* ---- Builder validation: functions ---------------------------- */

  {
    /* Return type must be a base type. */
    QbeModule* m = qbe_module_new();
    const QbeType* agg = qbe_type_aggregate(m, "t", 0);
    assert(agg != NULL);
    assert(qbe_func(m, "f", agg, 0) == NULL);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Duplicate function name. */
    QbeModule* m = qbe_module_new();
    assert(qbe_func(m, "f", tw, 0) != NULL);
    assert(qbe_func(m, "f", tw, 0) == NULL);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Duplicate parameter name. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_func_param(m, f, tw, "a") == 0);
    assert(qbe_func_param(m, f, tl, "a") == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Parameters must have base types. */
    QbeModule* m = qbe_module_new();
    const QbeType* agg = qbe_type_aggregate(m, "t", 0);
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(agg != NULL && f != NULL);
    assert(qbe_func_param(m, f, agg, "a") == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* A local cannot change type. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_local(m, f, tw, "t") == 0);
    assert(qbe_local(m, f, tl, "t") == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Duplicate block label. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_block(m, f, "entry") == NULL);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Instructions need a block. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_binop(m, f, QBE_ADD, "r", qbe_imm_w(1), qbe_imm_w(2)) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  /* ---- Builder validation: operands ------------------------------ */

  {
    /* Temps must be declared before use. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_binop(m, f, QBE_ADD, "r", qbe_temp(tw, "ghost"),
                     qbe_imm_w(1)) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Binop operands must share a type. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_local(m, f, tw, "a") == 0);
    assert(qbe_local(m, f, tl, "b") == 0);
    assert(qbe_binop(m, f, QBE_ADD, "r", qbe_temp(tw, "a"),
                     qbe_temp(tl, "b")) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Floating arithmetic accepts add/sub/mul/div. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_local(m, f, ts, "s1") == 0);
    assert(qbe_local(m, f, ts, "s2") == 0);
    assert(qbe_binop(m, f, QBE_ADD, "r", qbe_temp(ts, "s1"),
                     qbe_temp(ts, "s2")) == 0);
    assert(qbe_binop(m, f, QBE_DIV, "q", qbe_temp(ts, "s1"),
                     qbe_temp(ts, "s2")) == 0);
    qbe_module_destroy(m);
  }

  {
    /* Integer-only operators reject floating operands. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_local(m, f, ts, "s1") == 0);
    assert(qbe_local(m, f, ts, "s2") == 0);
    assert(qbe_binop(m, f, QBE_REM, "r", qbe_temp(ts, "s1"),
                     qbe_temp(ts, "s2")) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Globals are not arithmetic operands. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_data(m, "g", 0) != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_local(m, f, tw, "a") == 0);
    assert(qbe_binop(m, f, QBE_ADD, "r", qbe_temp(tw, "a"),
                     qbe_global("g")) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Immediates are range-checked. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_local(m, f, tw, "a") == 0);
    assert(qbe_binop(m, f, QBE_ADD, "r", qbe_temp(tw, "a"),
                     qbe_imm_w(4294967296LL)) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Store addresses are l. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_local(m, f, tw, "a") == 0);
    assert(qbe_store(m, f, QBE_STOREW, qbe_imm_w(1),
                     qbe_temp(tw, "a")) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Load addresses are l. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_local(m, f, tw, "a") == 0);
    assert(qbe_load(m, f, QBE_LOADW, "r", qbe_temp(tw, "a")) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* jnz conditions are w or l. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_local(m, f, ts, "c") == 0);
    assert(qbe_jnz(m, f, qbe_temp(ts, "c"), "a", "b") == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Result temps cannot change type either. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_local(m, f, tl, "t") == 0);
    assert(qbe_local(m, f, tw, "a") == 0);
    assert(qbe_binop(m, f, QBE_ADD, "t", qbe_temp(tw, "a"),
                     qbe_imm_w(1)) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  /* ---- Builder validation: control flow -------------------------- */

  {
    /* ret (no value) is for void functions. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_ret(m, f) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* ret with a value is for non-void functions. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", NULL, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_ret_val(m, f, qbe_imm_w(0)) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Return values match the function's return type. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_local(m, f, tl, "t") == 0);
    assert(qbe_ret_val(m, f, qbe_temp(tl, "t")) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Phis sit at the top of a block. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    QbePhiArg pa[1];
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_local(m, f, tw, "a") == 0);
    assert(qbe_binop(m, f, QBE_ADD, "r", qbe_temp(tw, "a"),
                     qbe_imm_w(1)) == 0);
    pa[0].label = "entry";
    pa[0].val = qbe_imm_w(0);
    assert(qbe_phi(m, f, tw, "p", 1, pa) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* A block takes exactly one terminator. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_local(m, f, tw, "a") == 0);
    assert(qbe_ret_val(m, f, qbe_temp(tw, "a")) == 0);
    assert(qbe_binop(m, f, QBE_ADD, "r", qbe_temp(tw, "a"),
                     qbe_imm_w(1)) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Known callees are signature-checked. */
    QbeModule* m = qbe_module_new();
    QbeFunc* known = qbe_func(m, "known", tw, 0);
    QbeFunc* f;
    QbeVal ca[1];
    assert(known != NULL);
    assert(qbe_func_param(m, known, tw, "a") == 0);
    assert(qbe_block(m, known, "entry") != NULL);
    assert(qbe_ret_val(m, known, qbe_temp(tw, "a")) == 0);
    f = qbe_func(m, "f", NULL, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    ca[0] = qbe_imm_l(3);
    assert(qbe_call(m, f, NULL, NULL, "known", 1, ca) == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Alloc sizes are l temps, not w. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_local(m, f, tw, "n") == 0);
    assert(qbe_alloc(m, f, QBE_ALLOC8, qbe_temp(tw, "n"), "p") == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  {
    /* Alloc sizes are not globals. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_data(m, "g", 0) != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_alloc(m, f, QBE_ALLOC8, qbe_global("g"), "p") == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  /* ---- Print-time validation ------------------------------------- */

  {
    /* jmp to a label that does not exist. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_jmp(m, f, "nowhere") == 0);
    assert(qbe_error(m) == NULL);
    print_refused(m);
    qbe_module_destroy(m);
  }

  {
    /* Block without a terminator. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "f", tw, 0);
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    assert(qbe_local(m, f, tw, "a") == 0);
    assert(qbe_binop(m, f, QBE_ADD, "r", qbe_temp(tw, "a"),
                     qbe_imm_w(1)) == 0);
    assert(qbe_error(m) == NULL);
    print_refused(m);
    qbe_module_destroy(m);
  }

  {
    /* Function without blocks. */
    QbeModule* m = qbe_module_new();
    assert(qbe_func(m, "f", tw, 0) != NULL);
    assert(qbe_error(m) == NULL);
    print_refused(m);
    qbe_module_destroy(m);
  }

  {
    /* Hash tables grow without losing validation or symbol lookups. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "many", tw, 0);
    char name[64];
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    for (int i = 0; i < 300; i++) {
      snprintf(name, sizeof name, "t%d", i);
      assert(qbe_local(m, f, tw, name) == 0);
    }
    assert(qbe_copy(m, f, "copied", qbe_temp(tw, "t299")) == 0);
    assert(qbe_ret_val(m, f, qbe_temp(tw, "copied")) == 0);
    for (int i = 0; i < 64; i++) {
      snprintf(name, sizeof name, "T%d", i);
      assert(qbe_type_aggregate(m, name, 0) != NULL);
      snprintf(name, sizeof name, "D%d", i);
      assert(qbe_data(m, name, 0) != NULL);
    }
    for (int i = 0; i < 40; i++) {
      snprintf(name, sizeof name, "blk%d", i);
      assert(qbe_block(m, f, name) != NULL);
      assert(qbe_ret_val(m, f, qbe_imm_w(0)) == 0);
      snprintf(name, sizeof name, "F%d", i);
      {
        QbeFunc* g = qbe_func(m, name, tw, 0);
        assert(g != NULL);
        assert(qbe_block(m, g, "entry") != NULL);
        assert(qbe_ret_val(m, g, qbe_imm_w(0)) == 0);
      }
    }
    write_module(m, "many_symbols");
    qbe_module_destroy(m);
  }

  {
    /* A duplicate temp after map growth still reports a type conflict. */
    QbeModule* m = qbe_module_new();
    QbeFunc* f = qbe_func(m, "dup", tw, 0);
    char name[64];
    assert(f != NULL);
    assert(qbe_block(m, f, "entry") != NULL);
    for (int i = 0; i < 100; i++) {
      snprintf(name, sizeof name, "t%d", i);
      assert(qbe_local(m, f, tw, name) == 0);
    }
    assert(qbe_local(m, f, tw, "t50") == 0);
    assert(qbe_local(m, f, tl, "t50") == -1);
    check_failed(m);
    qbe_module_destroy(m);
  }

  printf("test_codegen: all assertions passed\n");
  return 0;
}
