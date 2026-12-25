#include "qcc/ir_emit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/alloc.h"
#include "qcc/codegen.h"
#include "qcc/regalloc.h"

typedef struct Emit {
  char (*names)[32]; /* persistent per-temp names for one function */
  size_t ntemps;
  unsigned aux_counter;
  char **aux_names;
  size_t aux_count;
  size_t aux_capacity;
  unsigned char *escaped_allocs;
  size_t nescaped;
} Emit;

static void free_aux_names(Emit *e) {
  if (!e)
    return;
  for (size_t i = 0; i < e->aux_count; i++)
    free(e->aux_names[i]);
  free(e->aux_names);
  e->aux_names = NULL;
  e->aux_count = 0;
  e->aux_capacity = 0;
}

static const char *aux_name(Emit *e, const char *prefix) {
  char **grown;
  size_t cap;
  char *slot;
  if (e->aux_count == e->aux_capacity) {
    if (qcc_size_mul(e->aux_capacity ? e->aux_capacity : 16, 2, &cap) != 0)
      return NULL;
    grown = qcc_realloc_array(e->aux_names, cap, sizeof *grown);
    if (!grown)
      return NULL;
    e->aux_names = grown;
    e->aux_capacity = cap;
  }
  slot = qcc_malloc_array(32, 1);
  if (!slot)
    return NULL;
  snprintf(slot, 32, "%s%u", prefix, e->aux_counter++);
  e->aux_names[e->aux_count++] = slot;
  return slot;
}

static const QbeType *qbe_of(IrType t) {
  switch (t) {
  case IR_W:
    return qbe_type_base(QBE_W);
  case IR_L:
  case IR_PTR:
    return qbe_type_base(QBE_L);
  case IR_S:
    return qbe_type_base(QBE_S);
  case IR_D:
    return qbe_type_base(QBE_D);
  default:
    return NULL;
  }
}

static void mark_escape(unsigned char *escaped, size_t n, IrValue v) {
  size_t id;
  if (!escaped || !v.temp)
    return;
  id = ir_temp_id(v.temp);
  if (id < n)
    escaped[id] = 1;
}

/* Collect allocation temps whose address is used as a value rather than as
 * the direct address operand of a load or store.  QBE 1.2's alias pass visits
 * a loop phi before the backedge definition of a copy/add derived from the
 * slot address, so it can miss that the slot escapes; coalesce then kills the
 * dead slot and asserts when it follows the address into the phi. */
static int collect_escaped_allocs(IrFunction *f, unsigned char **out,
                                  size_t *nout) {
  size_t n = ir_temp_id_limit(f);
  unsigned char *escaped = NULL;
  if (n) {
    escaped = qcc_calloc_array(n, 1);
    if (!escaped)
      return -1;
  }
  for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
    for (IrInst *i = b->first; i; i = ir_inst_successor(i)) {
      switch (i->op) {
      case IR_ALLOC:
        break;
      case IR_LOAD:
        /* i->a is only the direct address operand. */
        break;
      case IR_STORE:
        /* i->b is the direct address operand; i->a is a stored value. */
        mark_escape(escaped, n, i->a);
        break;
      default:
        mark_escape(escaped, n, i->a);
        mark_escape(escaped, n, i->b);
        mark_escape(escaped, n, i->callee_val);
        for (size_t k = 0; k < i->nargs; k++)
          mark_escape(escaped, n, i->args[k]);
        for (size_t k = 0; k < i->nphi; k++)
          mark_escape(escaped, n, i->phi[k].value);
        break;
      }
    }
    mark_escape(escaped, n, b->value);
  }
  *out = escaped;
  *nout = n;
  return 0;
}

static const char *temp_name(Emit *e, IrValue v) {
  if (!v.temp || ir_temp_id(v.temp) >= e->ntemps)
    return NULL;
  return e->names[ir_temp_id(v.temp)];
}

static QbeVal qval(Emit *e, IrValue v) {
  const QbeType *qt = qbe_of(v.type);

  if (v.global)
    return v.tls ? qbe_global_tls(v.global) : qbe_global(v.global);
  if (v.temp)
    return qbe_temp(qt, temp_name(e, v));
  if (v.type == IR_W)
    return qbe_imm_w(v.imm);
  if (v.type == IR_S || v.type == IR_D) {
    QbeVal imm;
    imm.kind = QBE_VAL_IMM;
    imm.type = qt;
    imm.name = NULL;
    imm.imm = v.imm;
    imm.tls = 0;
    return imm;
  }
  return qbe_imm_l(v.imm);
}

static QbeVal qop(QbeModule *qm, QbeFunc *qf, Emit *e, IrValue v) {
  QbeVal q = qval(e, v);
  if (v.global) {
    const char *aux = aux_name(e, "g");
    QbeVal t;
    if (!aux || qbe_copy(qm, qf, aux, q) != 0)
      return q;
    t = qbe_temp(qbe_type_base(QBE_L), aux);
    return t;
  }
  return q;
}

static QbeOp binop_of(IrOp op) {
  switch (op) {
  case IR_ADD:
    return QBE_ADD;
  case IR_SUB:
    return QBE_SUB;
  case IR_MUL:
    return QBE_MUL;
  case IR_DIV:
    return QBE_DIV;
  case IR_REM:
    return QBE_REM;
  case IR_UDIV:
    return QBE_UDIV;
  case IR_UREM:
    return QBE_UREM;
  case IR_AND:
    return QBE_AND;
  case IR_OR:
    return QBE_OR;
  case IR_XOR:
    return QBE_XOR;
  case IR_SHL:
    return QBE_SHL;
  case IR_SHR:
    return QBE_SHR;
  case IR_SAR:
    return QBE_SAR;
  default:
    return QBE_ADD;
  }
}

static QbeCmp cmp_of(IrOp op, IrType optype) {
  if (optype == IR_S || optype == IR_D) {
    switch (op) {
    case IR_EQ:
      return QBE_FEQ;
    case IR_NE:
      return QBE_FNE;
    case IR_LT:
      return QBE_FLT;
    case IR_LE:
      return QBE_FLE;
    case IR_GT:
      return QBE_FGT;
    case IR_GE:
      return QBE_FGE;
    default:
      return QBE_FEQ;
    }
  }
  switch (op) {
  case IR_EQ:
    return QBE_CEQ;
  case IR_NE:
    return QBE_CNE;
  case IR_LT:
    return QBE_CSLT;
  case IR_LE:
    return QBE_CSLE;
  case IR_GT:
    return QBE_CSGT;
  case IR_GE:
    return QBE_CSGE;
  case IR_ULT:
    return QBE_CULT;
  case IR_ULE:
    return QBE_CULE;
  case IR_UGT:
    return QBE_CUGT;
  case IR_UGE:
    return QBE_CUGE;
  default:
    return QBE_CEQ;
  }
}

static int emit_inst(QbeModule *qm, QbeFunc *qf, Emit *e, IrInst *i) {
  const char *dname = temp_name(e, i->dest);
  switch (i->op) {
  case IR_COPY: {
    const char *sname = temp_name(e, i->a);
    if (dname && sname && strcmp(dname, sname) == 0)
      return 0;
    return qbe_copy(qm, qf, dname, qval(e, i->a)) == 0 ? 0 : -1;
  }
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_DIV:
  case IR_REM:
  case IR_UDIV:
  case IR_UREM:
  case IR_AND:
  case IR_OR:
  case IR_XOR:
  case IR_SHL:
  case IR_SHR:
  case IR_SAR:
    return qbe_binop(qm, qf, binop_of(i->op), dname, qop(qm, qf, e, i->a),
                     qop(qm, qf, e, i->b)) == 0
               ? 0
               : -1;
  case IR_NEG: {
    QbeVal a = qop(qm, qf, e, i->a);
    if (i->a.temp)
      return qbe_neg(qm, qf, dname, a) == 0 ? 0 : -1;
    const char *aux = aux_name(e, "aux");
    if (!aux || qbe_copy(qm, qf, aux, a) != 0)
      return -1;
    return qbe_neg(qm, qf, dname, qbe_temp(qbe_of(i->dest.type), aux)) == 0
               ? 0
               : -1;
  }
  case IR_EQ:
  case IR_NE:
  case IR_LT:
  case IR_LE:
  case IR_GT:
  case IR_GE:
  case IR_ULT:
  case IR_ULE:
  case IR_UGT:
  case IR_UGE:
    if (i->a.type == IR_S || i->a.type == IR_D || i->dest.type == i->a.type)
      return qbe_cmp(qm, qf, cmp_of(i->op, i->a.type), dname,
                     qop(qm, qf, e, i->a), qop(qm, qf, e, i->b)) == 0
                 ? 0
                 : -1;
    {
      const char *aux = aux_name(e, "cmp");
      if (!aux || qbe_cmp(qm, qf, cmp_of(i->op, i->a.type), aux,
                          qop(qm, qf, e, i->a), qop(qm, qf, e, i->b)) != 0)
        return -1;
      if (i->dest.type != IR_W || (i->a.type != IR_L && i->a.type != IR_PTR))
        return -1;
      return qbe_trunc(qm, qf, dname, qbe_temp(qbe_of(i->a.type), aux)) == 0
                 ? 0
                 : -1;
    }
  case IR_EXT:
    return qbe_ext(qm, qf, QBE_EXTSW, dname, qop(qm, qf, e, i->a)) == 0 ? 0
                                                                        : -1;
  case IR_EXTU:
    return qbe_ext(qm, qf, QBE_EXTUW, dname, qop(qm, qf, e, i->a)) == 0 ? 0
                                                                        : -1;
  case IR_TRUNC:
    return qbe_trunc(qm, qf, dname, qop(qm, qf, e, i->a)) == 0 ? 0 : -1;
  case IR_FEXT:
    return qbe_conv(qm, qf, QBE_EXTS, qbe_of(i->dest.type), dname,
                    qop(qm, qf, e, i->a)) == 0
               ? 0
               : -1;
  case IR_FTRUNC:
    return qbe_conv(qm, qf, QBE_TRUNCD, qbe_of(i->dest.type), dname,
                    qop(qm, qf, e, i->a)) == 0
               ? 0
               : -1;
  case IR_F2I:
  case IR_F2UI: {
    QbeConv cv = i->a.type == IR_S ? (i->op == IR_F2UI ? QBE_STOUI : QBE_STOSI)
                                   : (i->op == IR_F2UI ? QBE_DTOUI : QBE_DTOSI);
    return qbe_conv(qm, qf, cv, qbe_of(i->dest.type), dname,
                    qop(qm, qf, e, i->a)) == 0
               ? 0
               : -1;
  }
  case IR_I2F:
  case IR_I2FUI: {
    QbeConv cv = i->a.type == IR_W
                     ? (i->op == IR_I2FUI ? QBE_UWTOF : QBE_SWTOF)
                     : (i->op == IR_I2FUI ? QBE_ULTOF : QBE_SLTOF);
    return qbe_conv(qm, qf, cv, qbe_of(i->dest.type), dname,
                    qop(qm, qf, e, i->a)) == 0
               ? 0
               : -1;
  }
  case IR_ALLOC: {
    QbeAlloc op;
    int sz = (int)i->b.imm;
    if (sz <= 2)
      op = QBE_ALLOC2;
    else if (sz <= 4)
      op = QBE_ALLOC4;
    else if (sz <= 8)
      op = QBE_ALLOC8;
    else
      op = QBE_ALLOC16;
    if (qbe_alloc(qm, qf, op, qbe_imm_w(sz), dname) != 0)
      return -1;
    if (i->dest.temp) {
      size_t id = ir_temp_id(i->dest.temp);
      if (e->escaped_allocs && id < e->nescaped && e->escaped_allocs[id]) {
        /* Identity sub that QBE's fillalias treats as escaping its first
           operand and its copy pass later removes. */
        const char *aux = aux_name(e, "esc");
        if (!aux ||
            qbe_binop(qm, qf, QBE_SUB, aux,
                      qbe_temp(qbe_of(i->dest.type), dname), qbe_imm_l(0)) != 0)
          return -1;
      }
    }
    return 0;
  }
  case IR_LOAD: {
    QbeLoad op;
    if (i->dest.type == IR_S)
      op = QBE_LOADS;
    else if (i->dest.type == IR_D)
      op = QBE_LOADD;
    else if (i->mem_width == 1)
      op = i->mem_signed ? QBE_LOADSB : QBE_LOADUB;
    else if (i->mem_width == 2)
      op = i->mem_signed ? QBE_LOADSH : QBE_LOADUH;
    else if (i->mem_width == 8 || i->dest.type == IR_L ||
             i->dest.type == IR_PTR)
      op = QBE_LOADL;
    else
      op = QBE_LOADW;
    return qbe_load(qm, qf, op, dname, qval(e, i->a)) == 0 ? 0 : -1;
  }
  case IR_STORE: {
    QbeStore op;
    if (i->a.type == IR_S)
      op = QBE_STORES;
    else if (i->a.type == IR_D)
      op = QBE_STORED;
    else if (i->mem_width == 1)
      op = QBE_STOREB;
    else if (i->mem_width == 2)
      op = QBE_STOREH;
    else if (i->mem_width == 8 || i->a.type == IR_L || i->a.type == IR_PTR)
      op = QBE_STOREL;
    else
      op = QBE_STOREW;
    return qbe_store(qm, qf, op, qval(e, i->a), qval(e, i->b)) == 0 ? 0 : -1;
  }
  case IR_CALL: {
    QbeVal *args = NULL;
    const QbeType *rt = NULL;
    const char *res = NULL;
    QbeVal callee;
    int status;
    if (i->nargs) {
      args = qcc_malloc_array(i->nargs, sizeof *args);
      if (!args)
        return -1;
      for (size_t k = 0; k < i->nargs; k++)
        args[k] = qval(e, i->args[k]);
    }
    if (i->dest.temp) {
      rt = qbe_of(i->dest.type);
      res = dname;
    }
    if (i->indirect)
      callee = qop(qm, qf, e, i->callee_val);
    else
      callee = qbe_global(i->callee);
    status = qbe_call_val(qm, qf, rt, res, callee, i->nargs, args, i->variadic,
                          i->named_nargs);
    free(args);
    return status == 0 ? 0 : -1;
  }
  case IR_VASTART:
    return qbe_vastart(qm, qf, qop(qm, qf, e, i->a)) == 0 ? 0 : -1;
  case IR_VAEND:
    return 0;
  case IR_VAARG:
    return qbe_vaarg(qm, qf, qbe_of(i->dest.type), dname,
                     qop(qm, qf, e, i->a)) == 0
               ? 0
               : -1;
  case IR_PHI: {
    QbePhiArg *args = qcc_calloc_array(i->nphi ? i->nphi : 1, sizeof *args);
    int status;
    if (!args)
      return -1;
    for (size_t k = 0; k < i->nphi; k++) {
      args[k].label = i->phi[k].block->name;
      args[k].val = qval(e, i->phi[k].value);
    }
    status = qbe_phi(qm, qf, qbe_of(i->dest.type), dname, i->nphi, args);
    free(args);
    return status == 0 ? 0 : -1;
  }
  default:
    return -1;
  }
}

static int emit_terminator(QbeModule *qm, QbeFunc *qf, Emit *e, IrBlock *b) {
  if (b->term == IR_RET) {
    if (b->value.type == IR_VOID)
      return qbe_ret(qm, qf) == 0 ? 0 : -1;
    return qbe_ret_val(qm, qf, qval(e, b->value)) == 0 ? 0 : -1;
  }
  if (b->term == IR_JMP)
    return qbe_jmp(qm, qf, b->target->name) == 0 ? 0 : -1;
  if (b->term == IR_JNZ)
    return qbe_jnz(qm, qf, qop(qm, qf, e, b->value), b->target->name,
                   b->otherwise->name) == 0
               ? 0
               : -1;
  return -1;
}

static int finish_function(Emit *e, int status) {
  free(e->names);
  e->names = NULL;
  e->ntemps = 0;
  free(e->escaped_allocs);
  e->escaped_allocs = NULL;
  e->nescaped = 0;
  return status;
}

static int emit_function(QbeModule *qm, IrFunction *f,
                         const RegAllocPlacement *placement, Emit *e) {
  static const char *const prefixes[4] = {"rw", "rl", "rs", "rd"};
  QbeFunc *qf;
  IrBlock *b;
  IrParam *p;
  size_t nt = ir_temp_id_limit(f);
  const RegAllocResult *ra = regalloc_placement_for(placement, f);
  int have_ra = ra != NULL;

  e->ntemps = nt;
  e->names = nt ? (char (*)[32])qcc_calloc_array(nt, sizeof *e->names) : NULL;
  if (nt && !e->names) {
    e->ntemps = 0;
    return -1;
  }
  for (size_t k = 0; k < nt; k++) {
    if (have_ra && k < ra->ntemps && ra->classes[k] < 4 &&
        ra->colors[k] != REGALLOC_NO_COLOR)
      snprintf(e->names[k], 32, "%s%zu", prefixes[ra->classes[k]],
               ra->colors[k]);
    else
      snprintf(e->names[k], 32, "t%zu", k);
  }
  if (collect_escaped_allocs(f, &e->escaped_allocs, &e->nescaped) != 0)
    return finish_function(e, -1);

  qf = qbe_func(qm, f->name, f->result == IR_VOID ? NULL : qbe_of(f->result),
                f->exported);
  if (!qf)
    return finish_function(e, -1);
  for (p = f->params; p; p = p->next)
    if (qbe_func_param(qm, qf, qbe_of(p->type), temp_name(e, p->value)) != 0)
      return finish_function(e, -1);
  if (f->variadic && qbe_func_variadic(qm, qf) != 0)
    return finish_function(e, -1);
  for (b = f->first; b; b = ir_block_successor(b)) {
    if (!qbe_block(qm, qf, b->name))
      return finish_function(e, -1);
    for (IrInst *i = b->first; i; i = ir_inst_successor(i))
      if (emit_inst(qm, qf, e, i) != 0)
        return finish_function(e, -1);
    if (emit_terminator(qm, qf, e, b) != 0)
      return finish_function(e, -1);
  }
  return finish_function(e, 0);
}

static int emit_data(QbeModule *qm, IrData *d) {
  int align = d->align;
  QbeData *qd;
  int bad;
  if (!d->is_blob)
    align = d->scalar && d->width >= 8 ? 8 : 4;
  if (!align)
    align = d->is_blob ? 1 : 4;
  qd = qbe_data(qm, d->name, align);
  bad = !qd;
  if (!bad && d->exported && qbe_data_export(qm, qd) != 0)
    bad = 1;
  if (!bad && d->thread_local && qbe_data_thread(qm, qd) != 0)
    bad = 1;
  if (bad)
    return -1;
  if (d->is_blob) {
    size_t off = 0;
    while (off < d->length) {
      IrDataPatch *patch = NULL;
      size_t patch_off = d->length + 1;
      for (IrDataPatch *p = d->patches; p; p = p->next)
        if (p->offset >= off && p->offset < patch_off) {
          patch = p;
          patch_off = p->offset;
        }
      if (patch && patch_off == off) {
        if (qbe_data_sym(qm, qd, patch->symbol, patch->addend) != 0)
          return -1;
        off += 8;
        continue;
      }
      size_t limit = patch ? patch_off : d->length;
      if (d->bytes[off] == 0) {
        size_t z = off;
        while (z < limit && d->bytes[z] == 0)
          z++;
        if (qbe_data_zero(qm, qd, z - off) != 0)
          return -1;
        off = z;
      } else {
        if (qbe_data_b(qm, qd, (unsigned char)d->bytes[off]) != 0)
          return -1;
        off++;
      }
    }
  } else if (d->scalar && d->width >= 8) {
    if (qbe_data_l(qm, qd, d->init) != 0)
      return -1;
  } else if (d->scalar) {
    if (qbe_data_w(qm, qd, d->init) != 0)
      return -1;
  } else if (qbe_data_str(qm, qd, d->bytes, d->length) != 0) {
    return -1;
  }
  return 0;
}

int ir_emit_qbe(const IrModule *m, const RegAllocPlacement *placement,
                FILE *out) {
  QbeModule *qm;
  Emit e = {NULL, 0, 0};

  if (!m || !out)
    return -1;
  qm = qbe_module_new();
  if (!qm)
    return -1;
  for (IrData *d = m->data_first; d; d = ir_data_successor(d)) {
    if (emit_data(qm, d) != 0) {
      if (qbe_error(qm))
        fprintf(stderr, "qbe emit: %s\n", qbe_error(qm));
      free_aux_names(&e);
      qbe_module_destroy(qm);
      return -1;
    }
  }
  for (IrFunction *f = m->first; f; f = ir_func_successor(f)) {
    if (emit_function(qm, f, placement, &e) != 0) {
      if (qbe_error(qm))
        fprintf(stderr, "qbe emit: %s\n", qbe_error(qm));
      free_aux_names(&e);
      qbe_module_destroy(qm);
      return -1;
    }
  }
  if (qbe_print(qm, out) != 0) {
    if (qbe_error(qm))
      fprintf(stderr, "qbe emit: %s\n", qbe_error(qm));
    free_aux_names(&e);
    qbe_module_destroy(qm);
    return -1;
  }
  free_aux_names(&e);
  qbe_module_destroy(qm);
  return 0;
}
