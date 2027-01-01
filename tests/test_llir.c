#include "qcc/api.h"
#include "qcc/txn.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_module_pool_prune(void) {
  enum { N = 192 };
  IrModule *m = ir_module_new();
  IrFunction *funcs[N];
  IrData *data[N];
  IrFuncH fh[N];
  IrDataH dh[N];
  unsigned char keep[2 * N];
  for (int i = 0; i < N; ++i) {
    char name[32];
    snprintf(name, sizeof name, "fn%d", i);
    funcs[i] = ir_function(m, name, IR_W);
    assert(funcs[i]);
    fh[i] = ir_func_handle(m, funcs[i]);
    snprintf(name, sizeof name, "data%d", i);
    if (i % 3 == 0)
      assert(ir_data_scalar(m, name, 4, i) == 0);
    else if (i % 3 == 1)
      assert(ir_data_blob(m, name, 1, "x", 1) == 0);
    else
      assert(ir_data_string(m, "x", 1));
    data[i] = m->data_last;
    dh[i] = ir_data_handle(m, data[i]);
    assert(fh[i] && dh[i]);
    keep[i] = i != 0;
    keep[N + i] = i % 2;
  }
  assert(ir_func_count(m) == N && ir_data_count(m) == N);
  ir_module_prune(m, keep);
  assert(ir_func_count(m) == N - 1 && ir_data_count(m) == N / 2);
  assert(!ir_func_from_handle(m, fh[0]));
  IrFuncH f = ir_func_first(m);
  IrDataH d = ir_data_first(m);
  for (int i = 0; i < N; ++i) {
    if (keep[i]) {
      assert(f == fh[i] && ir_func_from_handle(m, f) == funcs[i]);
      f = ir_func_next(m, f);
    }
    if (keep[N + i]) {
      assert(d == dh[i] && ir_data_from_handle(m, d) == data[i]);
      d = ir_data_next(m, d);
    } else {
      assert(!ir_data_from_handle(m, dh[i]));
    }
  }
  assert(!f && !d);
  assert(ir_function(m, "new_fn", IR_W) && !ir_func_from_handle(m, fh[0]));
  assert(ir_data_string(m, "y", 1) && !ir_data_from_handle(m, dh[N - 2]));
  ir_module_destroy(m);
}

static void test_block_pool_order(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "blocks", IR_VOID);
  IrBlock *entry = ir_block(f, "entry"), *end = ir_block(f, "end");
  IrBlockH a = ir_block_first(f), z = ir_block_handle(f, end);
  IrBlock *mid = ir_block_insert_after(f, entry, "middle");
  IrBlockH h = ir_block_handle(f, mid);
  assert(h && ir_block_from_handle(f, z) == end);
  assert(ir_block_next(f, a) == h && ir_block_next(f, h) == z);
  IrTxn *txn = ir_txn_begin(f);
  assert(txn && ir_block_remove(f, mid) == 0);
  assert(!ir_block_from_handle(f, h) && ir_block_next(f, a) == z);
  IrBlockH transient = ir_block_handle(f, ir_block(f, "extra"));
  assert(ir_txn_rollback(txn) == 0);
  ir_txn_free(txn);
  assert(ir_block_count(f) == 3);
  assert(ir_block_next(f, a) == h && ir_block_next(f, h) == z);
  assert(ir_block(f, "extra") && !ir_block_from_handle(f, transient));
  assert(ir_block_remove(f, ir_block_from_handle(f, h)) == 0);
  assert(ir_block_next(f, a) == z);
  ir_module_destroy(m);
}

static void test_scratch(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "scratch", IR_W);
  IrBlock *b = ir_block(f, "entry");
  IrValue regular = ir_temp(f, IR_D);
  IrTempH first = ir_temp_first(f);
  assert(ir_temp_scratch(NULL).type == IR_INVALID);
  assert(ir_temp_scratch_typed(f, IR_VOID).type == IR_INVALID);
  assert(ir_temp_scratch(f).type == IR_W);
  IrTempH hole = ir_temp_first(f);
  IrValue dest = ir_temp_scratch(f);
  IrTempH kept = ir_temp_first(f);
  IrValue fn = ir_temp_scratch_typed(f, IR_PTR);
  IrValue arg = ir_temp_scratch_typed(f, IR_L);
  IrValue result = ir_temp_scratch(f);
  assert(ir_append(b, IR_COPY, dest, ir_imm(IR_W, 1), ir_none()) == 0);
  assert(ir_call_indirect(b, ir_none(), fn, 1, &arg) == 0);
  assert(ir_ret(b, result) == 0);
  assert(ir_temp_scratch(f).temp);
  IrTempH tail = ir_temp_first(f);
  uint64_t version = f->version;
  assert(ir_temp_cleanup(f) == 2);
  assert(f->version > version && ir_temp_count(f) == 5);
  assert(ir_temp_id_limit(f) == 6 && ir_temp_id(dest.temp) == 2);
  assert(ir_temp_from_handle(f, kept) == dest.temp);
  assert(ir_temp_next(f, kept) == first);
  assert(ir_temp_from_handle(f, first) == regular.temp);
  assert(!ir_temp_from_handle(f, hole));
  IrType types[6] = {0};
  assert(ir_temp_types(f, types, 6) == 0);
  assert(types[0] == IR_D && types[1] == IR_INVALID && types[2] == IR_W);
  assert(types[3] == IR_PTR && types[4] == IR_L && types[5] == IR_W);
  version = f->version;
  assert(ir_temp_cleanup(f) == 0 && f->version == version);
  assert(ir_temp_id(ir_temp(f, IR_W).temp) == 7);
  assert(!ir_temp_from_handle(f, tail));
  assert(ir_replace_uses(f, result.temp, dest) == 0);
  assert(ir_temp_cleanup(f) == 1 && b->value.temp == dest.temp);
  ir_module_destroy(m);
}

static void test_scratch_transaction(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "txn", IR_L);
  IrFunction *next = ir_function(m, "next", IR_VOID);
  IrBlock *b = ir_block(f, "entry");
  IrValue v = ir_temp_scratch_typed(f, IR_L);
  assert(ir_ret(b, v) == 0);
  assert(ir_temp_scratch(f).temp);
  IrTxn *txn = ir_txn_begin(f);
  assert(txn && ir_temp_cleanup(f) == 1);
  assert(ir_temp(f, IR_D).temp);
  assert(ir_txn_rollback(txn) == 0);
  ir_txn_free(txn);
  assert(ir_func_successor(f) == next && ir_temp_count(f) == 2);
  assert(ir_temp_cleanup(f) == 1);
  assert(f->first->value.temp == ir_temp_from_handle(f, ir_temp_first(f)));
  assert(f->first->value.temp->type == IR_L);
  txn = ir_txn_begin(f);
  assert(txn && ir_temp_scratch(f).temp);
  assert(ir_txn_commit(txn) == 0);
  ir_txn_free(txn);
  assert(ir_temp_count(f) == 1);
  ir_module_destroy(m);
}

static void test_temp_pool_growth(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "growth", IR_W);
  IrValue v = ir_temp(f, IR_W);
  IrTempH first = ir_temp_first(f);
  assert(ir_temp_scratch(f).temp);
  IrTempH hole = ir_temp_first(f);
  for (int i = 0; i < 1024; ++i)
    assert(ir_temp(f, IR_L).temp);
  assert(ir_temp_cleanup(f) == 1);
  assert(ir_temp(f, IR_W).temp && !ir_temp_from_handle(f, hole));
  assert(ir_temp_from_handle(f, first) == v.temp);
  IrTxn *txn = ir_txn_begin(f);
  assert(txn && ir_temp(f, IR_D).temp);
  IrTempH transient = ir_temp_first(f);
  assert(ir_txn_rollback(txn) == 0);
  ir_txn_free(txn);
  assert(ir_temp(f, IR_W).temp && !ir_temp_from_handle(f, transient));
  assert(ir_temp_count(f) == 1027);
  ir_module_destroy(m);
}

static void test_inst_pool_moves(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "moves", IR_VOID);
  IrBlock *b = ir_block(f, "entry"), *tail;
  IrBlockH entry = ir_block_first(f);
  for (int k = 0; k < 3; k++)
    assert(!ir_neg(b, ir_temp(f, IR_W), ir_imm(IR_W, k)));
  assert(!ir_ret(b, ir_none()));
  IrInstH first = ir_inst_first(b), h = ir_inst_next(b, first);
  IrInst *second = ir_inst_from_handle(b, h);
  assert(!ir_split_block(b, second, &tail));
  assert(ir_inst_first(tail) == h && ir_inst_from_handle(tail, h) == second);
  assert(!ir_inst_from_handle(b, h) && ir_inst_count(b) == 1);
  assert(ir_inst_count(tail) == 2 && !ir_merge_blocks(b, tail));
  assert(ir_inst_next(b, first) == h && ir_inst_from_handle(b, h) == second);
  IrTxn *txn = ir_txn_begin(f);
  assert(txn && !ir_erase_inst(b, second));
  assert(!ir_inst_from_handle(b, h) && ir_inst_count(b) == 2);
  assert(!ir_txn_rollback(txn));
  ir_txn_free(txn);
  b = ir_block_from_handle(f, entry);
  assert(ir_inst_count(b) == 3 && ir_inst_next(b, first) == h);
  assert(!ir_erase_inst(b, ir_inst_from_handle(b, h)));
  assert(!ir_inst_from_handle(b, h));
  ir_module_destroy(m);
}

static void test_pool_erase_iteration(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "eraseiter", IR_W);
  IrBlock *b = ir_block(f, "entry");
  IrInstH orig[5];
  IrInst *ptr[5];
  int visited;
  IrInstH h;
  for (int k = 0; k < 5; k++) {
    IrInstH prev_h = k ? orig[k - 1] : 0;
    assert(!ir_neg(b, ir_temp(f, IR_W), ir_imm(IR_W, k)));
    h = prev_h ? ir_inst_next(b, prev_h) : ir_inst_first(b);
    assert(h && h != 0);
    orig[k] = h;
    ptr[k] = ir_inst_from_handle(b, h);
    assert(ptr[k]);
  }
  assert(ir_inst_count(b) == 5);
  /* Full handle traversal visits every original exactly once, in order. */
  visited = 0;
  for (h = ir_inst_first(b); h; h = ir_inst_next(b, h)) {
    assert(visited < 5 && h == orig[visited]);
    assert(ir_inst_from_handle(b, h) == ptr[visited]);
    visited++;
  }
  assert(visited == 5);
  /* Erase the first instruction. */
  assert(!ir_erase_inst(b, ptr[0]));
  assert(ir_inst_count(b) == 4 && ir_inst_first(b) == orig[1]);
  assert(!ir_inst_from_handle(b, orig[0]));
  /* Erase consecutive middle instructions. */
  assert(!ir_erase_inst(b, ptr[2]));
  assert(!ir_erase_inst(b, ptr[3]));
  assert(ir_inst_count(b) == 2);
  assert(!ir_inst_from_handle(b, orig[2]) && !ir_inst_from_handle(b, orig[3]));
  assert(ir_inst_from_handle(b, orig[1]) == ptr[1]);
  assert(ir_inst_next(b, orig[1]) == orig[4]);
  assert(ir_inst_from_handle(b, orig[4]) == ptr[4]);
  /* Erase the last remaining non-terminator-adjacent instruction. */
  assert(!ir_erase_inst(b, ptr[4]));
  assert(ir_inst_count(b) == 1 && ir_inst_first(b) == orig[1]);
  assert(ir_inst_next(b, orig[1]) == 0);
  assert(!ir_inst_from_handle(b, orig[4]));
  /* Append two more, then erase-current traversal visits each once. */
  assert(!ir_neg(b, ir_temp(f, IR_W), ir_imm(IR_W, 7)));
  assert(!ir_neg(b, ir_temp(f, IR_W), ir_imm(IR_W, 8)));
  assert(ir_inst_count(b) == 3);
  {
    IrInstH seen[3];
    int nseen = 0;
    IR_FOREACH_INST_SAFE(b, cur, nxt) {
      assert(nseen < 3);
      seen[nseen++] = ir_inst_handle(b, cur);
      assert(!ir_erase_inst(b, cur));
    }
    assert(nseen == 3 && seen[0] == orig[1]);
    for (int k = 0; k < 3; k++)
      assert(!ir_inst_from_handle(b, seen[k]));
  }
  assert(ir_inst_count(b) == 0 && ir_inst_first(b) == 0);
  ir_module_destroy(m);
}

static void test_module_ordered_memory(void) {
  IrModule *m = ir_module_new();
  uint64_t ver;
  assert(!m->has_ordered_memory);
  assert(ir_set_ordered_memory(NULL, 1) < 0);
  assert(!m->has_ordered_memory);
  ver = m->version;
  assert(ir_set_ordered_memory(m, 1) == 0 && m->has_ordered_memory == 1);
  assert(m->version == ver + 1);
  ver = m->version;
  assert(ir_set_ordered_memory(m, 0) == 0 && !m->has_ordered_memory);
  assert(m->version == ver + 1);
  ver = m->version;
  assert(ir_set_ordered_memory(m, 7) == 0 && m->has_ordered_memory == 1);
  assert(m->version == ver + 1);
  ir_module_destroy(m);
}

static void test_param_accessors(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "params", IR_W);
  IrValue a, b, c;
  const IrParam *p;
  assert(ir_param_count(NULL) == 0);
  assert(ir_param_at(NULL, 0) == NULL);
  assert(ir_param_count(f) == 0);
  assert(ir_param_at(f, 0) == NULL);
  assert(ir_param(f, "a", IR_W, &a) == 0);
  assert(ir_param(f, "b", IR_PTR, &b) == 0);
  assert(ir_param(f, "c", IR_D, &c) == 0);
  assert(ir_param_count(f) == 3);
  p = ir_param_at(f, 0);
  assert(p && !strcmp(p->name, "a") && p->type == IR_W &&
         p->value.type == IR_W && p->value.temp == a.temp);
  p = ir_param_at(f, 1);
  assert(p && !strcmp(p->name, "b") && p->type == IR_PTR &&
         p->value.type == IR_PTR && p->value.temp == b.temp);
  p = ir_param_at(f, 2);
  assert(p && !strcmp(p->name, "c") && p->type == IR_D &&
         p->value.type == IR_D && p->value.temp == c.temp);
  assert(ir_param_at(f, 3) == NULL);
  assert(ir_param_at(f, (size_t)-1) == NULL);
  assert(ir_param(f, "a", IR_W, &a) < 0);
  assert(ir_param_count(f) == 3);
  ir_module_destroy(m);
}

static void test_phi_set_args(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "phi", IR_W);
  IrFunction *g = ir_function(m, "other", IR_W);
  IrBlock *entry = ir_block(f, "entry");
  IrBlock *pred = ir_block(f, "pred");
  IrBlock *foreign = ir_block(g, "entry");
  IrValue dest = ir_temp(f, IR_W);
  IrValue x = ir_temp(f, IR_W);
  IrValue y = ir_imm(IR_W, 7);
  IrPhiArg args[2];
  assert(ir_phi(entry, dest, 0, NULL) == 0);
  IrInst *phi = entry->first;
  assert(phi && phi->op == IR_PHI);
  args[0].block = entry;
  args[0].value = x;
  args[1].block = pred;
  args[1].value = y;
  assert(ir_phi_set_args(NULL, phi, 2, args) < 0);
  assert(ir_phi_set_args(entry, NULL, 2, args) < 0);
  assert(ir_phi_set_args(entry, phi, 2, NULL) < 0);
  args[1].block = foreign;
  assert(ir_phi_set_args(entry, phi, 2, args) < 0);
  args[1].block = pred;
  args[1].value = ir_imm(IR_L, 7);
  assert(ir_phi_set_args(entry, phi, 2, args) < 0);
  assert(phi->nphi == 0 && !phi->phi);
  args[1].value = y;
  assert(ir_phi_set_args(entry, phi, 2, args) == 0);
  assert(phi->nphi == 2 && phi->phi[0].block == entry &&
         phi->phi[0].value.temp == x.temp &&
         phi->phi[1].block == pred && phi->phi[1].value.imm == 7);
  args[0].value = y;
  assert(phi->phi[0].value.temp == x.temp);
  assert(ir_phi_set_args(entry, phi, 0, NULL) == 0);
  assert(phi->nphi == 0 && !phi->phi);
  ir_module_destroy(m);
}

static void test_redirect_successor(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "redir", IR_W);
  IrFunction *g = ir_function(m, "other", IR_W);
  IrBlock *p = ir_block(f, "p");
  IrBlock *q = ir_block(f, "q");
  IrBlock *s = ir_block(f, "s");
  IrBlock *t = ir_block(f, "t");
  IrBlock *foreign = ir_block(g, "entry");
  IrValue c = ir_temp(f, IR_W);
  uint64_t ver;
  assert(ir_jmp(p, s) == 0);
  ver = f->version;
  assert(ir_redirect_successor(NULL, s, t) < 0);
  assert(ir_redirect_successor(p, NULL, t) < 0);
  assert(ir_redirect_successor(p, s, NULL) < 0);
  assert(ir_redirect_successor(p, t, s) < 0);
  assert(ir_redirect_successor(p, s, foreign) < 0);
  assert(p->term == IR_JMP && p->target == s && f->version == ver);
  assert(ir_redirect_successor(p, s, t) == 0);
  assert(p->term == IR_JMP && p->target == t && f->version > ver);
  assert(ir_redirect_successor(q, s, t) < 0);
  assert(q->term == IR_OPEN);
  assert(ir_jnz(q, c, s, t) == 0);
  ver = f->version;
  assert(ir_redirect_successor(q, t, p) == 0);
  assert(q->target == s && q->otherwise == p && f->version > ver);
  assert(ir_open_block(q) == 0);
  assert(ir_jnz(q, c, s, s) == 0);
  assert(ir_redirect_successor(q, s, p) == 0);
  assert(q->target == p && q->otherwise == p);
  ir_module_destroy(m);
}

static void test_mark_changed(void) {
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, "changed", IR_W);
  uint64_t fver = f->version;
  uint64_t mver = m->version;
  assert(ir_mark_changed(NULL) < 0);
  assert(ir_mark_changed(f) == 0);
  assert(f->version == fver + 1);
  assert(m->version == mver);
  ir_module_destroy(m);
}
static void test_module_txn_rollback(void) {
  IrModule *m = ir_module_new();
  IrFunction *a = ir_function(m, "a", IR_W);
  IrFunction *b = ir_function(m, "b", IR_W);
  IrBlock *ab = ir_block(a, "entry");
  IrValue at = ir_temp(a, IR_W);
  assert(ir_append(ab, IR_ADD, at, ir_imm(IR_W, 1), ir_imm(IR_W, 2)) == 0);
  assert(ir_ret(ab, at) == 0);
  IrBlock *bb = ir_block(b, "entry");
  IrValue bt = ir_temp(b, IR_W);
  assert(ir_append(bb, IR_ADD, bt, ir_imm(IR_W, 1), ir_imm(IR_W, 2)) == 0);
  assert(ir_ret(bb, bt) == 0);
  assert(ir_data_string(m, "s", 1));
  IrFuncH ha = ir_func_handle(m, a), hb = ir_func_handle(m, b);
  IrBlockH abh = ir_block_handle(a, ab);
  IrDataH hd = ir_data_first(m);
  size_t insts = ir_inst_count(ab);
  assert(ha);
  assert(hb);
  assert(abh);
  assert(hd);
  assert(insts);

  IrModuleTxn *txn = ir_txn_begin_module(m);
  assert(txn && ir_txn_module(txn) == m && !ir_txn_module_changed(txn));
  IrTxn *ta = ir_txn_module_function(txn, a);
  assert(ta && ir_txn_function(ta) == a);
  assert(ir_txn_module_function(txn, a) == ta); /* cached, not re-snapshotted */
  assert(ir_txn_module_changed(txn));
  size_t blocks = ir_block_count(a);
  IrBlock *extra = ir_block(a, "extra");
  assert(extra && ir_append(extra, IR_ADD, ir_temp(a, IR_W), ir_imm(IR_W, 1),
                            ir_imm(IR_W, 2)) == 0);
  assert(ir_block_count(a) == blocks + 1);
  IrFunction *added = ir_function(m, "added", IR_VOID);
  assert(added && ir_block(added, "entry"));
  assert(ir_data_string(m, "t", 1));
  assert(ir_txn_module_function(txn, added) == NULL); /* created after begin */
  assert(ir_txn_rollback_module(txn) == 0);
  ir_txn_free_module(txn);

  IrBlock *restored = ir_block_from_handle(a, abh);
  assert(restored && ir_inst_count(restored) == insts);
  assert(ir_block_count(a) == blocks);
  assert(ir_func_count(m) == 2 && ir_data_count(m) == 1);
  assert(ir_func_from_handle(m, ha) == a && ir_func_from_handle(m, hb) == b);
  assert(ir_func_first(m) == ha && ir_func_next(m, ha) == hb);
  assert(!ir_func_next(m, hb));
  assert(ir_data_from_handle(m, hd) && !ir_data_next(m, hd));
  ir_module_destroy(m);
}

static void test_module_txn_commit(void) {
  IrModule *m = ir_module_new();
  IrFunction *a = ir_function(m, "a", IR_W);
  IrBlock *ab = ir_block(a, "entry");
  IrValue at = ir_temp(a, IR_W);
  assert(ir_append(ab, IR_ADD, at, ir_imm(IR_W, 1), ir_imm(IR_W, 2)) == 0);
  assert(ir_ret(ab, at) == 0);
  IrFuncH ha = ir_func_handle(m, a);
  IrBlockH abh = ir_block_handle(a, ab);
  size_t insts = ir_inst_count(ab);

  IrModuleTxn *txn = ir_txn_begin_module(m);
  assert(txn && ir_txn_module_function(txn, a));
  size_t blocks = ir_block_count(a);
  IrBlock *extra = ir_block(a, "extra");
  assert(extra && ir_append(extra, IR_ADD, ir_temp(a, IR_W), ir_imm(IR_W, 1),
                            ir_imm(IR_W, 2)) == 0);
  assert(ir_function(m, "added", IR_VOID));
  assert(ir_txn_commit_module(txn) == 0);
  ir_txn_free_module(txn);

  IrBlock *kept = ir_block_from_handle(a, abh);
  assert(kept && ir_inst_count(kept) == insts);
  assert(ir_block_count(a) == blocks + 1);
  assert(ir_func_count(m) == 2 && ir_func_from_handle(m, ha) == a);
  assert(ir_func_first(m) == ha);
  ir_module_destroy(m);
}

static void test_module_txn_partial(void) {
  IrModule *m = ir_module_new();
  IrFunction *a = ir_function(m, "a", IR_W);
  IrFunction *b = ir_function(m, "b", IR_W);
  IrBlock *ab = ir_block(a, "entry");
  IrBlock *bb = ir_block(b, "entry");
  IrValue at = ir_temp(a, IR_W), bt = ir_temp(b, IR_W);
  assert(ir_append(ab, IR_ADD, at, ir_imm(IR_W, 1), ir_imm(IR_W, 2)) == 0);
  assert(ir_append(bb, IR_ADD, bt, ir_imm(IR_W, 1), ir_imm(IR_W, 2)) == 0);
  assert(ir_ret(ab, at) == 0);
  assert(ir_ret(bb, bt) == 0);
  IrBlockH abh = ir_block_handle(a, ab), bbh = ir_block_handle(b, bb);
  size_t insts_a = ir_inst_count(ab), insts_b = ir_inst_count(bb);

  IrModuleTxn *txn = ir_txn_begin_module(m);
  assert(txn && ir_txn_module_function(txn, a)); /* only a is snapshotted */
  size_t blocks_a = ir_block_count(a), blocks_b = ir_block_count(b);
  IrBlock *extra_a = ir_block(a, "extra");
  IrBlock *extra_b = ir_block(b, "extra");
  assert(extra_a && ir_append(extra_a, IR_ADD, ir_temp(a, IR_W),
                              ir_imm(IR_W, 1), ir_imm(IR_W, 2)) == 0);
  assert(extra_b && ir_append(extra_b, IR_ADD, ir_temp(b, IR_W),
                              ir_imm(IR_W, 1), ir_imm(IR_W, 2)) == 0);
  assert(ir_txn_rollback_module(txn) == 0);
  ir_txn_free_module(txn);

  assert(ir_inst_count(ir_block_from_handle(a, abh)) == insts_a);
  assert(ir_inst_count(ir_block_from_handle(b, bbh)) == insts_b);
  assert(ir_block_count(a) == blocks_a);
  assert(ir_block_count(b) == blocks_b + 1);
  assert(ir_func_count(m) == 2);
  ir_module_destroy(m);
}

int main(void) {
  test_module_ordered_memory();
  test_param_accessors();
  test_phi_set_args();
  test_redirect_successor();
  test_mark_changed();
  test_module_txn_rollback();
  test_module_txn_commit();
  test_module_txn_partial();
  test_pool_erase_iteration();
  test_inst_pool_moves();
  test_block_pool_order();
  test_temp_pool_growth();
  test_module_pool_prune();
  test_scratch();
  test_scratch_transaction();
  char name[] = "choose";
  IrModule *m = ir_module_new();
  IrFunction *f = ir_function(m, name, IR_W);
  IrBlock *entry = ir_block(f, "entry"), *yes = ir_block(f, "yes");
  IrBlock *no = ir_block(f, "no");
  IrValue x = ir_temp(f, IR_W);
  IrFunction *g = ir_function(m, "address", IR_PTR);
  IrBlock *addr = ir_block(g, "entry");
  IrValue p = ir_temp(g, IR_PTR);
  name[0] = 'X';
  assert(ir_append(entry, IR_ADD, x, ir_imm(IR_W, 40), ir_imm(IR_W, 2)) == 0);
  assert(ir_jnz(entry, x, yes, no) == 0);
  assert(ir_ret(yes, x) == 0);
  assert(ir_jmp(no, yes) == 0);
  assert(ir_append(addr, IR_COPY, p, ir_imm(IR_PTR, 0), ir_none()) == 0);
  assert(ir_ret(addr, p) == 0);
  assert(ir_dump(m, stdout) == 0);
  ir_module_destroy(m);

  m = ir_module_new();
  f = ir_function(m, "partial", IR_VOID);
  entry = ir_block(f, "entry");
  yes = ir_block(ir_function(m, "other", IR_VOID), "entry");
  assert(ir_dump(m, stdout) < 0);
  assert(ir_jmp(entry, yes) < 0);
  assert(ir_ret(entry, ir_imm(IR_VOID, 0)) < 0);
  assert(ir_ret(entry, ir_temp(f, IR_VOID)) < 0);
  assert(ir_ret(entry, ir_none()) == 0);
  assert(ir_ret(entry, ir_none()) < 0);
  ir_module_destroy(m);
  return 0;
}
