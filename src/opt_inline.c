#include "qcc/alloc.h"
#include "qcc/optimize.h"
#include "qcc/ssa.h"
#include "qcc/txn.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INLINE_MAX_INSTS 40
#define INLINE_MAX_ADDED 200
#define INLINE_MAX_ITERS 8

typedef struct {
  IrFunction **funcs;
  size_t count;
} FuncTable;

typedef struct {
  IrFunction *callee;
  IrBlock **blocks;
  size_t block_count;
  size_t inst_count;
} CalleeInfo;

typedef struct {
  IrFunction *caller;
  IrInst *call;
} CallSite;

static int scalar_type(IrType t) { return t >= IR_W && t <= IR_D; }

static int is_asm_helper(const IrModule *m, const char *name) {
  if (!m || !name)
    return 0;
  for (const IrAsmHelper *h = m->asm_first; h; h = h->next)
    if (h->name && strcmp(h->name, name) == 0)
      return 1;
  return 0;
}

static size_t func_index(const FuncTable *ft, const IrFunction *f) {
  for (size_t i = 0; i < ft->count; i++)
    if (ft->funcs[i] == f)
      return i;
  return ft->count;
}

static size_t func_name_index(const FuncTable *ft, const char *name) {
  if (!name)
    return ft->count;
  for (size_t i = 0; i < ft->count; i++)
    if (ft->funcs[i]->name && strcmp(ft->funcs[i]->name, name) == 0)
      return i;
  return ft->count;
}

static int func_table_init(IrModule *m, FuncTable *ft) {
  size_t n = 0;
  IR_FOREACH_FUNCTION(m, f) {
    (void)f;
    n++;
  }
  ft->funcs = NULL;
  ft->count = n;
  if (!n)
    return 0;
  ft->funcs = qcc_malloc_array(n, sizeof(*ft->funcs));
  if (!ft->funcs) {
    ft->count = 0;
    return -1;
  }
  size_t i = 0;
  IR_FOREACH_FUNCTION(m, f) { ft->funcs[i++] = f; }
  return 0;
}

static size_t callee_block_index(const CalleeInfo *info, const IrBlock *block) {
  for (size_t i = 0; i < info->block_count; i++)
    if (info->blocks[i] == block)
      return i;
  return info->block_count;
}

static int block_is_pred(const IrBlock *pred, const IrBlock *block) {
  if (!pred || !block)
    return 0;
  if (pred->term == IR_JMP)
    return pred->target == block;
  if (pred->term == IR_JNZ)
    return pred->target == block || pred->otherwise == block;
  return 0;
}

static int check_value_ref(IrValue v, IrFunction *callee,
                           const unsigned char *defined, const IrType *types,
                           size_t limit, int allow_void) {
  if (v.temp) {
    if (ir_temp_owner(v.temp) != callee)
      return 0;
    size_t id = ir_temp_id(v.temp);
    if (id >= limit || !defined[id])
      return 0;
    if (types[id] != v.type || ir_temp_type(v.temp) != v.type)
      return 0;
    return 1;
  }
  if (v.global)
    return v.type == IR_PTR || v.type == IR_L;
  if (v.type == IR_VOID)
    return allow_void;
  return v.type >= IR_W && v.type <= IR_D;
}

/* Validate CFG shape, cloneable operations, unique temp definitions,
 * phi predecessor lists and terminator types. Allocates info->blocks on
 * success. Returns 1 eligible, 0 ineligible, -1 on allocation failure. */
static int analyze_callee(IrModule *m, IrFunction *callee, CalleeInfo *out) {
  memset(out, 0, sizeof(*out));
  if (!m || !callee || callee->variadic)
    return 0;
  if (!callee->name || is_asm_helper(m, callee->name))
    return 0;

  size_t nblocks = 0;
  for (IrBlock *b = callee->first; b; b = ir_block_successor(b)) {
    if (b->function != callee)
      return 0;
    if (b->term != IR_RET && b->term != IR_JMP && b->term != IR_JNZ)
      return 0;
    if (b->term == IR_JMP) {
      if (!b->target || b->target->function != callee)
        return 0;
    } else if (b->term == IR_JNZ) {
      if (!b->target || !b->otherwise || b->target->function != callee ||
          b->otherwise->function != callee)
        return 0;
    }
    nblocks++;
  }
  if (!nblocks)
    return 0;

  out->callee = callee;
  out->block_count = nblocks;
  out->blocks = qcc_malloc_array(nblocks, sizeof(*out->blocks));
  if (!out->blocks) {
    out->block_count = 0;
    return -1;
  }
  size_t bi = 0;
  for (IrBlock *b = callee->first; b; b = ir_block_successor(b))
    out->blocks[bi++] = b;

  size_t limit = ir_temp_id_limit(callee);
  size_t count = limit ? limit : 1;
  unsigned char *defined = qcc_calloc_array(count, sizeof(*defined));
  IrType *types = qcc_malloc_array(count, sizeof(*types));
  if (!defined || !types) {
    free(defined);
    free(types);
    free(out->blocks);
    memset(out, 0, sizeof(*out));
    return -1;
  }

  int ok = 0;
  size_t k = 0;
  for (IrParam *p = callee->params; p; p = p->next, k++) {
    if (!p->value.temp || ir_temp_owner(p->value.temp) != callee ||
        p->value.type != p->type || !scalar_type(p->type))
      goto done;
    size_t id = ir_temp_id(p->value.temp);
    if (id >= limit || defined[id])
      goto done;
    defined[id] = 1;
    types[id] = p->type;
  }

  for (bi = 0; bi < nblocks; bi++) {
    IrBlock *b = out->blocks[bi];
    int seen_non_phi = 0;
    for (IrInst *in = b->first; in; in = ir_inst_successor(in)) {
      if (in->op == IR_PHI) {
        /* Cloning the entry block creates an extra predecessor edge from the
         * caller block, so an entry phi cannot keep a valid predecessor list.
         */
        if (bi == 0 || seen_non_phi)
          goto done;
      } else {
        seen_non_phi = 1;
        if (in->op < IR_COPY || in->op > IR_CALL)
          goto done;
        if (in->op == IR_CALL && (in->indirect || !in->callee))
          goto done;
      }
      if (out->inst_count >= INLINE_MAX_INSTS)
        goto done;
      out->inst_count++;
      if (in->dest.temp) {
        if (ir_temp_owner(in->dest.temp) != callee ||
            !scalar_type(in->dest.type) ||
            in->dest.type != ir_temp_type(in->dest.temp))
          goto done;
        size_t id = ir_temp_id(in->dest.temp);
        if (id >= limit || defined[id])
          goto done;
        defined[id] = 1;
        types[id] = in->dest.type;
      } else if (in->op == IR_PHI || in->dest.type != IR_VOID ||
                 in->dest.global) {
        goto done;
      }
    }
  }

  for (bi = 0; bi < nblocks; bi++) {
    IrBlock *b = out->blocks[bi];
    for (IrInst *in = b->first; in && in->op == IR_PHI;
         in = ir_inst_successor(in)) {
      for (size_t j = 0; j < in->nphi; j++) {
        IrBlock *pred = in->phi[j].block;
        if (!pred || pred->function != callee ||
            callee_block_index(out, pred) >= nblocks || !block_is_pred(pred, b))
          goto done;
        for (size_t p = 0; p < j; p++)
          if (in->phi[p].block == pred)
            goto done;
        if (in->phi[j].value.type != in->dest.type ||
            !check_value_ref(in->phi[j].value, callee, defined, types, limit,
                             0))
          goto done;
      }
      for (size_t p = 0; p < nblocks; p++) {
        if (!block_is_pred(out->blocks[p], b))
          continue;
        int found = 0;
        for (size_t j = 0; j < in->nphi; j++)
          if (in->phi[j].block == out->blocks[p]) {
            found = 1;
            break;
          }
        if (!found)
          goto done;
      }
    }
    for (IrInst *in = b->first; in; in = ir_inst_successor(in)) {
      if (in->op == IR_PHI)
        continue;
      if (!check_value_ref(in->a, callee, defined, types, limit, 1) ||
          !check_value_ref(in->b, callee, defined, types, limit, 1))
        goto done;
      for (size_t j = 0; j < in->nargs; j++)
        if (!check_value_ref(in->args[j], callee, defined, types, limit, 0))
          goto done;
    }
    if (b->term == IR_JNZ) {
      if ((b->value.type != IR_W && b->value.type != IR_L) ||
          !check_value_ref(b->value, callee, defined, types, limit, 0))
        goto done;
    } else if (b->term == IR_RET) {
      if (callee->result == IR_VOID) {
        if (b->value.type != IR_VOID || b->value.temp || b->value.global)
          goto done;
      } else if (b->value.type == IR_VOID && !b->value.temp &&
                 !b->value.global) {
        /* A bare ret on a noreturn path; inline treats it as zero. */
      } else if (b->value.type != callee->result ||
                 !check_value_ref(b->value, callee, defined, types, limit, 0)) {
        goto done;
      }
    }
  }
  ok = 1;
done:
  free(defined);
  free(types);
  if (!ok) {
    free(out->blocks);
    memset(out, 0, sizeof(*out));
    return 0;
  }
  return 1;
}

static int value_usable_in(IrValue v, IrFunction *f) {
  if (v.temp)
    return ir_temp_owner(v.temp) == f && v.type == ir_temp_type(v.temp);
  if (v.global)
    return v.type == IR_PTR || v.type == IR_L;
  return v.type >= IR_W && v.type <= IR_D;
}

/* True when `start` can reach itself via at least one direct call edge, or
 * can reach `caller`. Both cases are recursion for inlining purposes. */
static int callee_reaches(const FuncTable *ft, size_t start, size_t caller,
                          unsigned char *seen, size_t *queue) {
  memset(seen, 0, ft->count * sizeof(*seen));
  size_t head = 0, tail = 0;
  seen[start] = 1;
  queue[tail++] = start;
  while (head < tail) {
    IrFunction *f = ft->funcs[queue[head++]];
    for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
      for (IrInst *i = b->first; i; i = ir_inst_successor(i)) {
        if (i->op != IR_CALL || i->indirect || !i->callee)
          continue;
        size_t idx = func_name_index(ft, i->callee);
        if (idx >= ft->count)
          continue;
        if (idx == start || idx == caller)
          return 1;
        if (!seen[idx]) {
          seen[idx] = 1;
          queue[tail++] = idx;
        }
      }
    }
  }
  return 0;
}

/* Validate call arguments and destination against a structurally valid
 * callee. Returns 1 if inlinable, 0 if skipped. */
static int validate_call_site(IrFunction *caller, IrInst *call,
                              IrFunction *callee) {
  if (!caller || !call || !callee)
    return 0;
  if (!call->callee || call->indirect || call->variadic)
    return 0;
  size_t nparams = 0;
  for (IrParam *p = callee->params; p; p = p->next)
    nparams++;
  if (call->nargs != nparams)
    return 0;
  if (callee->result == IR_VOID) {
    if (call->dest.type != IR_VOID || call->dest.temp || call->dest.global)
      return 0;
  } else {
    if (call->dest.type != callee->result || !call->dest.temp)
      return 0;
    if (ir_temp_owner(call->dest.temp) != caller ||
        ir_temp_type(call->dest.temp) != call->dest.type)
      return 0;
  }
  size_t k = 0;
  for (IrParam *p = callee->params; p; p = p->next, k++) {
    if (!p->value.temp || ir_temp_owner(p->value.temp) != callee ||
        p->value.type != p->type || !scalar_type(p->type))
      return 0;
    if (call->args[k].type != p->type ||
        !value_usable_in(call->args[k], caller))
      return 0;
  }
  return k == call->nargs;
}

static int remap_value(IrValue v, IrFunction *callee, const IrValue *map,
                       const unsigned char *mapped, size_t limit,
                       IrValue *out) {
  if (v.temp) {
    if (ir_temp_owner(v.temp) != callee)
      return 0;
    size_t id = ir_temp_id(v.temp);
    if (id >= limit || !mapped[id] || map[id].type != v.type)
      return 0;
    *out = map[id];
    return 1;
  }
  *out = v;
  return 1;
}

static int valid_mem_width(int width) {
  return width == 1 || width == 2 || width == 4 || width == 8;
}

static int clone_body_inst(IrBlock *blk, IrInst *src, IrValue dest, IrValue a,
                           IrValue b, IrFunction *callee, const IrValue *map,
                           const unsigned char *mapped, size_t limit) {
  if (src->op >= IR_ADD && src->op <= IR_SAR)
    return ir_append(blk, src->op, dest, a, b);
  if (src->op >= IR_EQ && src->op <= IR_UGE)
    return ir_append(blk, src->op, dest, a, b);
  switch (src->op) {
  case IR_COPY:
    return ir_append(blk, IR_COPY, dest, a, ir_none());
  case IR_NEG:
    return ir_neg(blk, dest, a);
  case IR_EXT:
  case IR_EXTU:
    return ir_ext(blk, dest, a, src->op == IR_EXTU);
  case IR_TRUNC:
    return ir_trunc(blk, dest, a);
  case IR_FEXT:
    return ir_fext(blk, dest, a);
  case IR_FTRUNC:
    return ir_ftrunc(blk, dest, a);
  case IR_F2I:
  case IR_F2UI:
    return ir_f2i(blk, dest, a, src->op == IR_F2UI);
  case IR_I2F:
  case IR_I2FUI:
    return ir_i2f(blk, dest, a, src->op == IR_I2FUI);
  case IR_ALLOC:
    if (src->b.temp || src->b.global || src->b.type != IR_W ||
        src->b.imm <= 0 || src->b.imm > INT_MAX)
      return -1;
    return ir_alloc(blk, dest, (int)src->b.imm);
  case IR_LOAD:
    if (!valid_mem_width(src->mem_width))
      return -1;
    return ir_load_ext(blk, dest, a, src->mem_width, src->mem_signed);
  case IR_STORE:
    if (!valid_mem_width(src->mem_width))
      return -1;
    return ir_store_width(blk, a, b, src->mem_width);
  case IR_CALL: {
    if (src->indirect || !src->callee)
      return -1;
    IrValue *args = NULL;
    if (src->nargs) {
      args = qcc_malloc_array(src->nargs, sizeof(*args));
      if (!args)
        return -1;
      for (size_t j = 0; j < src->nargs; j++) {
        if (!remap_value(src->args[j], callee, map, mapped, limit, &args[j])) {
          free(args);
          return -1;
        }
      }
    }
    int rc;
    if (src->variadic)
      rc = ir_call_variadic(blk, dest, src->callee, src->named_nargs,
                            src->nargs, args);
    else
      rc = ir_call(blk, dest, src->callee, src->nargs, args);
    free(args);
    return rc;
  }
  default:
    return -1;
  }
}

static int block_name_exists(const IrFunction *f, const char *name) {
  for (const IrBlock *b = f->first; b; b = ir_block_successor(b))
    if (strcmp(b->name, name) == 0)
      return 1;
  return 0;
}

static IrBlock *new_inline_block(IrFunction *caller, IrBlock *after,
                                 size_t *counter) {
  size_t existing = 0;
  for (IrBlock *b = caller->first; b; b = ir_block_successor(b))
    existing++;
  for (size_t tries = 0; tries <= existing; tries++) {
    char name[64];
    int n = snprintf(name, sizeof(name), "inl%zu", (*counter)++);
    if (n <= 0 || (size_t)n >= sizeof(name))
      return NULL;
    if (!block_name_exists(caller, name))
      return ir_block_insert_after(caller, after, name);
  }
  return NULL;
}

static int inline_call(IrModule *m, IrFunction *caller, IrInst *call,
                       IrFunction *callee, const CalleeInfo *info,
                       int module_was_ssa) {
  IrBlock *blk = call ? call->block : NULL;
  if (!m || !caller || !call || !callee || !info || !info->blocks || !blk ||
      blk->function != caller)
    return -1;

  size_t limit = ir_temp_id_limit(callee);
  size_t count = limit ? limit : 1;
  IrValue *map = qcc_calloc_array(count, sizeof(*map));
  unsigned char *mapped = qcc_calloc_array(count, sizeof(*mapped));
  IrBlock **block_map = qcc_calloc_array(info->block_count, sizeof(*block_map));
  IrPhiArg *ret_args = qcc_malloc_array(info->block_count, sizeof(*ret_args));
  if (!map || !mapped || !block_map || !ret_args) {
    free(map);
    free(mapped);
    free(block_map);
    free(ret_args);
    return -1;
  }

  size_t k = 0;
  for (IrParam *p = callee->params; p; p = p->next, k++) {
    if (k >= call->nargs || !p->value.temp) {
      free(map);
      free(mapped);
      free(block_map);
      free(ret_args);
      return -1;
    }
    size_t id = ir_temp_id(p->value.temp);
    if (id >= limit || mapped[id]) {
      free(map);
      free(mapped);
      free(block_map);
      free(ret_args);
      return -1;
    }
    map[id] = call->args[k];
    mapped[id] = 1;
  }
  if (k != call->nargs) {
    free(map);
    free(mapped);
    free(block_map);
    free(ret_args);
    return -1;
  }

  const IrTemp *call_dest = call->dest.temp;
  int has_ret = callee->result != IR_VOID;
  IrInst *after = ir_inst_successor(call);

  IrTxn *txn = ir_txn_begin(caller);
  if (!txn) {
    free(map);
    free(mapped);
    free(block_map);
    free(ret_args);
    return -1;
  }

  IrBlock *cont = NULL;
  if (ir_split_block(blk, after, &cont) != 0 || !cont)
    goto rollback;
  if (ir_open_block(blk) != 0 || ir_erase_inst(blk, call) != 0)
    goto rollback;

  /* Allocate caller temps for every callee instruction result before cloning
   * uses so backedges and phi inputs can reference them out of textual order.
   */
  for (size_t bi = 0; bi < info->block_count; bi++) {
    for (IrInst *si = info->blocks[bi]->first; si; si = ir_inst_successor(si)) {
      if (!si->dest.temp)
        continue;
      size_t id = ir_temp_id(si->dest.temp);
      IrType dt = si->dest.type;
      if (id >= limit || mapped[id] || !scalar_type(dt))
        goto rollback;
      IrValue nt = ir_temp(caller, dt);
      if (!nt.temp)
        goto rollback;
      map[id] = nt;
      mapped[id] = 1;
    }
  }

  IrBlock *insert_after = blk;
  size_t name_counter = 0;
  for (size_t bi = 0; bi < info->block_count; bi++) {
    IrBlock *nb = new_inline_block(caller, insert_after, &name_counter);
    if (!nb)
      goto rollback;
    block_map[bi] = nb;
    insert_after = nb;
  }

  for (size_t bi = 0; bi < info->block_count; bi++) {
    IrBlock *src = info->blocks[bi];
    IrBlock *dst = block_map[bi];
    for (IrInst *si = src->first; si; si = ir_inst_successor(si)) {
      if (si->op == IR_PHI) {
        IrPhiArg *args = NULL;
        if (si->nphi) {
          args = qcc_malloc_array(si->nphi, sizeof(*args));
          if (!args)
            goto rollback;
          for (size_t j = 0; j < si->nphi; j++) {
            if (!remap_value(si->phi[j].value, callee, map, mapped, limit,
                             &args[j].value)) {
              free(args);
              goto rollback;
            }
            size_t pred_i = callee_block_index(info, si->phi[j].block);
            if (pred_i >= info->block_count || !block_map[pred_i]) {
              free(args);
              goto rollback;
            }
            args[j].block = block_map[pred_i];
          }
        }
        IrValue pdest = ir_none();
        size_t did = ir_temp_id(si->dest.temp);
        if (did >= limit || !mapped[did] || map[did].type != si->dest.type) {
          free(args);
          goto rollback;
        }
        pdest = map[did];
        int prc = ir_phi(dst, pdest, si->nphi, args);
        free(args);
        if (prc != 0)
          goto rollback;
        continue;
      }
      IrValue ma, mb;
      if (!remap_value(si->a, callee, map, mapped, limit, &ma) ||
          !remap_value(si->b, callee, map, mapped, limit, &mb))
        goto rollback;
      IrValue dest = ir_none();
      if (si->dest.temp) {
        size_t id = ir_temp_id(si->dest.temp);
        if (id >= limit || !mapped[id] || map[id].type != si->dest.type)
          goto rollback;
        dest = map[id];
      } else if (si->dest.type != IR_VOID || si->dest.global) {
        goto rollback;
      }
      if (clone_body_inst(dst, si, dest, ma, mb, callee, map, mapped, limit) !=
          0)
        goto rollback;
    }
  }

  size_t total_rets = 0;
  for (size_t bi = 0; bi < info->block_count; bi++)
    if (info->blocks[bi]->term == IR_RET)
      total_rets++;

  size_t nrets = 0;
  for (size_t bi = 0; bi < info->block_count; bi++) {
    IrBlock *src = info->blocks[bi];
    IrBlock *dst = block_map[bi];
    if (src->term == IR_RET) {
      if (has_ret) {
        IrValue rv;
        if (src->value.type == IR_VOID && !src->value.temp &&
            !src->value.global) {
          rv = ir_imm(callee->result, 0);
        } else if (!remap_value(src->value, callee, map, mapped, limit, &rv)) {
          goto rollback;
        }
        if (rv.type != callee->result)
          goto rollback;
        if (!rv.temp) {
          int needs_copy =
              total_rets != 1 || (!rv.global && rv.type != IR_W &&
                                  rv.type != IR_L && rv.type != IR_PTR);
          if (needs_copy) {
            IrValue cp = ir_temp(caller, callee->result);
            if (!cp.temp)
              goto rollback;
            if (ir_append(dst, IR_COPY, cp, rv, ir_none()) != 0)
              goto rollback;
            rv = cp;
          }
        }
        ret_args[nrets].block = dst;
        ret_args[nrets].value = rv;
        nrets++;
      }
      if (ir_jmp(dst, cont) != 0)
        goto rollback;
    } else if (src->term == IR_JMP) {
      size_t ti = callee_block_index(info, src->target);
      if (ti >= info->block_count || !block_map[ti] ||
          ir_jmp(dst, block_map[ti]) != 0)
        goto rollback;
    } else if (src->term == IR_JNZ) {
      IrValue cond;
      if (!remap_value(src->value, callee, map, mapped, limit, &cond))
        goto rollback;
      size_t ti = callee_block_index(info, src->target);
      size_t oi = callee_block_index(info, src->otherwise);
      if (ti >= info->block_count || oi >= info->block_count ||
          !block_map[ti] || !block_map[oi] ||
          ir_jnz(dst, cond, block_map[ti], block_map[oi]) != 0)
        goto rollback;
    } else {
      goto rollback;
    }
  }

  size_t entry_i = callee_block_index(info, callee->first);
  if (entry_i >= info->block_count || !block_map[entry_i] ||
      ir_jmp(blk, block_map[entry_i]) != 0)
    goto rollback;
  if (has_ret) {
    if (nrets == 1) {
      if (ir_replace_uses(caller, call_dest, ret_args[0].value) != 0)
        goto rollback;
    } else {
      IrValue phi_dest = {callee->result, call_dest, 0, NULL, 0};
      if (!ir_phi_front(cont, phi_dest, nrets, ret_args))
        goto rollback;
    }
  }

  if (ir_verify_function(caller) != 0)
    goto rollback;
  if (module_was_ssa && ssa_verify(m) != 0)
    goto rollback;

  if (ir_txn_commit(txn) != 0) {
    ir_txn_free(txn);
    free(map);
    free(mapped);
    free(block_map);
    free(ret_args);
    return -1;
  }
  ir_txn_free(txn);
  free(map);
  free(mapped);
  free(block_map);
  free(ret_args);
  m->version++;
  return 1;

rollback:
  ir_txn_rollback(txn);
  ir_txn_free(txn);
  free(map);
  free(mapped);
  free(block_map);
  free(ret_args);
  return -1;
}

static int try_inline_call(IrModule *m, const FuncTable *ft, size_t *added,
                           unsigned char *seen, size_t *queue,
                           IrFunction *caller, IrInst *call,
                           int module_was_ssa) {
  if (!call || call->op != IR_CALL || call->indirect || call->variadic)
    return 0;
  if (!call->callee || !call->block || call->block->function != caller)
    return 0;
  IrTerm term = call->block->term;
  if (term != IR_RET && term != IR_JMP && term != IR_JNZ)
    return 0;
  if (is_asm_helper(m, call->callee))
    return 0;
  size_t caller_i = func_index(ft, caller);
  if (caller_i >= ft->count)
    return 0;
  size_t callee_i = func_name_index(ft, call->callee);
  if (callee_i >= ft->count)
    return 0;
  IrFunction *callee = ft->funcs[callee_i];
  if (callee == caller)
    return 0;
  if (callee_reaches(ft, callee_i, caller_i, seen, queue))
    return 0;

  CalleeInfo info;
  int ar = analyze_callee(m, callee, &info);
  if (ar < 0)
    return -1;
  if (!ar)
    return 0;
  if (added[caller_i] > INLINE_MAX_ADDED ||
      info.inst_count > INLINE_MAX_ADDED - added[caller_i]) {
    free(info.blocks);
    return 0;
  }
  if (!validate_call_site(caller, call, callee)) {
    free(info.blocks);
    return 0;
  }
  int r = inline_call(m, caller, call, callee, &info, module_was_ssa);
  if (r > 0)
    added[caller_i] += info.inst_count;
  free(info.blocks);
  return r;
}

static int collect_calls(IrModule *m, CallSite **out, size_t *count) {
  CallSite *list = NULL;
  size_t n = 0, cap = 0;
  IR_FOREACH_FUNCTION(m, f){IR_FOREACH_BLOCK(f, b){
      IR_FOREACH_INST(b, i){if (i->op != IR_CALL || i->indirect ||
                                i->variadic || !i->callee) continue;
  if (n == cap) {
    size_t ncap = cap ? cap * 2 : 16;
    CallSite *grown = qcc_realloc_array(list, ncap, sizeof(*grown));
    if (!grown) {
      free(list);
      return -1;
    }
    list = grown;
    cap = ncap;
  }
  list[n].caller = f;
  list[n].call = i;
  n++;
}
}
}
*out = list;
*count = n;
return 0;
}

int opt_pass_inline(IrModule *m) {
  if (!m)
    return -1;
  FuncTable ft;
  if (func_table_init(m, &ft) != 0)
    return -1;
  if (ft.count == 0) {
    free(ft.funcs);
    return 0;
  }
  size_t *added = qcc_calloc_array(ft.count, sizeof(*added));
  unsigned char *seen = qcc_calloc_array(ft.count, sizeof(*seen));
  size_t *queue = qcc_malloc_array(ft.count, sizeof(*queue));
  if (!added || !seen || !queue) {
    free(ft.funcs);
    free(added);
    free(seen);
    free(queue);
    return -1;
  }
  int module_was_ssa = ssa_verify(m) == 0;
  int any_changed = 0;

  for (size_t iter = 0; iter < INLINE_MAX_ITERS; iter++) {
    CallSite *sites = NULL;
    size_t nsites = 0;
    if (collect_calls(m, &sites, &nsites) != 0) {
      free(ft.funcs);
      free(added);
      free(seen);
      free(queue);
      return -1;
    }
    int iter_changed = 0;
    for (size_t i = 0; i < nsites; i++) {
      int r = try_inline_call(m, &ft, added, seen, queue, sites[i].caller,
                              sites[i].call, module_was_ssa);
      if (r < 0) {
        free(sites);
        free(ft.funcs);
        free(added);
        free(seen);
        free(queue);
        return -1;
      }
      if (r > 0) {
        iter_changed = 1;
        any_changed = 1;
      }
    }
    free(sites);
    if (!iter_changed)
      break;
  }

  free(ft.funcs);
  free(added);
  free(seen);
  free(queue);
  return any_changed ? 1 : 0;
}
