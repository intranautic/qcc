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
  char (*aux_names)[32];
  size_t aux_count;
  size_t aux_capacity;
} Emit;

static const char *aux_name(Emit *e, const char *prefix) {
  char (*grown)[32];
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
  slot = e->aux_names[e->aux_count++];
  snprintf(slot, 32, "%s%u", prefix, e->aux_counter++);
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

static const char *temp_name(Emit *e, IrValue v) {
  if (!v.temp || ir_temp_id(v.temp) >= e->ntemps)
    return NULL;
  return e->names[ir_temp_id(v.temp)];
}

static QbeVal qval(Emit *e, IrValue v) {
  const QbeType *qt = qbe_of(v.type);

  if (v.global)
    return qbe_global(v.global);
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
  case IR_ADD: return QBE_ADD;
  case IR_SUB: return QBE_SUB;
  case IR_MUL: return QBE_MUL;
  case IR_DIV: return QBE_DIV;
  case IR_REM: return QBE_REM;
  case IR_UDIV: return QBE_UDIV;
  case IR_UREM: return QBE_UREM;
  case IR_AND: return QBE_AND;
  case IR_OR: return QBE_OR;
  case IR_XOR: return QBE_XOR;
  case IR_SHL: return QBE_SHL;
  case IR_SHR: return QBE_SHR;
  case IR_SAR: return QBE_SAR;
  default: return QBE_ADD;
  }
}

static QbeCmp cmp_of(IrOp op, IrType optype) {
  if (optype == IR_S || optype == IR_D) {
    switch (op) {
    case IR_EQ: return QBE_FEQ;
    case IR_NE: return QBE_FNE;
    case IR_LT: return QBE_FLT;
    case IR_LE: return QBE_FLE;
    case IR_GT: return QBE_FGT;
    case IR_GE: return QBE_FGE;
    default: return QBE_FEQ;
    }
  }
  switch (op) {
  case IR_EQ: return QBE_CEQ;
  case IR_NE: return QBE_CNE;
  case IR_LT: return QBE_CSLT;
  case IR_LE: return QBE_CSLE;
  case IR_GT: return QBE_CSGT;
  case IR_GE: return QBE_CSGE;
  case IR_ULT: return QBE_CULT;
  case IR_ULE: return QBE_CULE;
  case IR_UGT: return QBE_CUGT;
  case IR_UGE: return QBE_CUGE;
  default: return QBE_CEQ;
  }
}

static int emit_function(QbeModule *qm, IrFunction *f, Emit *e) {
  static const char *const prefixes[4] = { "rw", "rl", "rs", "rd" };
  QbeFunc *qf;
  IrBlock *b;
  IrParam *p;
  size_t nt = ir_temp_id_limit(f);
  RegAllocResult *ra = NULL;
  int have_ra = regalloc_compute(f, 0, &ra) == 0 && ra != NULL;

  e->ntemps = nt;
  e->names = nt ? (char (*)[32])qcc_calloc_array(nt, sizeof *e->names) : NULL;
  if (nt && !e->names) {
    regalloc_free(ra);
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

  qf = qbe_func(qm, f->name, f->result == IR_VOID ? NULL : qbe_of(f->result),
    f->exported);
  if (!qf)
    goto fail;
  for (p = f->params; p; p = p->next) {
    if (qbe_func_param(qm, qf, qbe_of(p->type), temp_name(e, p->value)) != 0)
      goto fail;
  }
  if (f->variadic && qbe_func_variadic(qm, qf) != 0)
    goto fail;
  for (b = f->first; b; b = b->next) {
    IrInst *i;
    if (!qbe_block(qm, qf, b->name))
      goto fail;
    for (i = b->first; i; i = i->next) {
      const char *dname = temp_name(e, i->dest);
      switch (i->op) {
      case IR_COPY: {
        const char *sname = temp_name(e, i->a);
        if (dname && sname && strcmp(dname, sname) == 0)
          break;
        if (qbe_copy(qm, qf, dname, qval(e, i->a)) != 0)
          goto fail;
        break;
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
        if (qbe_binop(qm, qf, binop_of(i->op), dname, qop(qm, qf, e, i->a),
              qop(qm, qf, e, i->b)) != 0)
          goto fail;
        break;
      case IR_NEG: {
        QbeVal a = qop(qm, qf, e, i->a);
        if (i->a.temp) {
          if (qbe_neg(qm, qf, dname, a) != 0)
            goto fail;
        } else {
          const char *aux = aux_name(e, "aux");
          if (!aux || qbe_copy(qm, qf, aux, a) != 0)
            goto fail;
          if (qbe_neg(qm, qf, dname, qbe_temp(qbe_of(i->dest.type), aux)) != 0)
            goto fail;
        }
        break;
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
        if (i->a.type == IR_S || i->a.type == IR_D) {
          if (qbe_cmp(qm, qf, cmp_of(i->op, i->a.type), dname,
                qop(qm, qf, e, i->a), qop(qm, qf, e, i->b)) != 0)
            goto fail;
        } else if (i->dest.type == i->a.type) {
          if (qbe_cmp(qm, qf, cmp_of(i->op, i->a.type), dname,
                qop(qm, qf, e, i->a), qop(qm, qf, e, i->b)) != 0)
            goto fail;
        } else {
          const char *aux = aux_name(e, "cmp");
          if (!aux || qbe_cmp(qm, qf, cmp_of(i->op, i->a.type), aux,
                qop(qm, qf, e, i->a), qop(qm, qf, e, i->b)) != 0)
            goto fail;
          if (i->dest.type == IR_W &&
              (i->a.type == IR_L || i->a.type == IR_PTR)) {
            if (qbe_trunc(qm, qf, dname,
                  qbe_temp(qbe_of(i->a.type), aux)) != 0)
              goto fail;
          } else {
            goto fail;
          }
        }
        break;
      case IR_EXT:
        if (qbe_ext(qm, qf, QBE_EXTSW, dname, qop(qm, qf, e, i->a)) != 0)
          goto fail;
        break;
      case IR_EXTU:
        if (qbe_ext(qm, qf, QBE_EXTUW, dname, qop(qm, qf, e, i->a)) != 0)
          goto fail;
        break;
      case IR_TRUNC:
        if (qbe_trunc(qm, qf, dname, qop(qm, qf, e, i->a)) != 0)
          goto fail;
        break;
      case IR_FEXT:
        if (qbe_conv(qm, qf, QBE_EXTS, qbe_of(i->dest.type), dname,
              qop(qm, qf, e, i->a)) != 0)
          goto fail;
        break;
      case IR_FTRUNC:
        if (qbe_conv(qm, qf, QBE_TRUNCD, qbe_of(i->dest.type), dname,
              qop(qm, qf, e, i->a)) != 0)
          goto fail;
        break;
      case IR_F2I:
      case IR_F2UI: {
        QbeConv cv;
        if (i->a.type == IR_S)
          cv = i->op == IR_F2UI ? QBE_STOUI : QBE_STOSI;
        else
          cv = i->op == IR_F2UI ? QBE_DTOUI : QBE_DTOSI;
        if (qbe_conv(qm, qf, cv, qbe_of(i->dest.type), dname,
              qop(qm, qf, e, i->a)) != 0)
          goto fail;
        break;
      }
      case IR_I2F:
      case IR_I2FUI: {
        QbeConv cv;
        if (i->a.type == IR_W)
          cv = i->op == IR_I2FUI ? QBE_UWTOF : QBE_SWTOF;
        else
          cv = i->op == IR_I2FUI ? QBE_ULTOF : QBE_SLTOF;
        if (qbe_conv(qm, qf, cv, qbe_of(i->dest.type), dname,
              qop(qm, qf, e, i->a)) != 0)
          goto fail;
        break;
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
          goto fail;
        break;
      }
      case IR_LOAD: {
        QbeLoad op;
        if (i->dest.type == IR_S) op = QBE_LOADS;
        else if (i->dest.type == IR_D) op = QBE_LOADD;
        else if (i->mem_width == 1)
          op = i->mem_signed ? QBE_LOADSB : QBE_LOADUB;
        else if (i->mem_width == 2)
          op = i->mem_signed ? QBE_LOADSH : QBE_LOADUH;
        else if (i->mem_width == 8 || i->dest.type == IR_L ||
                 i->dest.type == IR_PTR)
          op = QBE_LOADL;
        else
          op = QBE_LOADW;
        if (qbe_load(qm, qf, op, dname, qval(e, i->a)) != 0)
          goto fail;
        break;
      }
      case IR_STORE: {
        QbeStore op;
        if (i->a.type == IR_S) op = QBE_STORES;
        else if (i->a.type == IR_D) op = QBE_STORED;
        else if (i->mem_width == 1) op = QBE_STOREB;
        else if (i->mem_width == 2) op = QBE_STOREH;
        else if (i->mem_width == 8 || i->a.type == IR_L ||
                 i->a.type == IR_PTR)
          op = QBE_STOREL;
        else
          op = QBE_STOREW;
        if (qbe_store(qm, qf, op, qval(e, i->a), qval(e, i->b)) != 0)
          goto fail;
        break;
      }
      case IR_CALL: {
        QbeVal *args = NULL;
        const QbeType *rt = NULL;
        const char *res = NULL;
        if (i->nargs) {
          args = qcc_malloc_array(i->nargs, sizeof *args);
          if (!args)
            goto fail;
          for (size_t k = 0; k < i->nargs; k++)
            args[k] = qval(e, i->args[k]);
        }
        if (i->dest.temp) {
          rt = qbe_of(i->dest.type);
          res = dname;
        }
        {
          QbeVal callee;
          int status;
          if (i->indirect)
            callee = qop(qm, qf, e, i->callee_val);
          else
            callee = qbe_global(i->callee);
          status = qbe_call_val(qm, qf, rt, res, callee, i->nargs, args,
            i->variadic, i->named_nargs);
          free(args);
          if (status != 0)
            goto fail;
        }
        break;
      }
      case IR_VASTART:
        if (qbe_vastart(qm, qf, qop(qm, qf, e, i->a)) != 0)
          goto fail;
        break;
      case IR_VAEND:
        break;
      case IR_VAARG:
        if (qbe_vaarg(qm, qf, qbe_of(i->dest.type), dname, qop(qm, qf, e, i->a)) != 0)
          goto fail;
        break;
      case IR_PHI: {
        QbePhiArg *args = qcc_calloc_array(i->nphi ? i->nphi : 1, sizeof *args);
        if (!args)
          goto fail;
        for (size_t k = 0; k < i->nphi; k++) {
          args[k].label = i->phi[k].block->name;
          args[k].val = qval(e, i->phi[k].value);
        }
        {
          int status = qbe_phi(qm, qf, qbe_of(i->dest.type), dname, i->nphi,
            args);
          free(args);
          if (status != 0)
            goto fail;
        }
        break;
      }
      default:
        goto fail;
      }
    }
    if (b->term == IR_RET) {
      if (b->value.type == IR_VOID) {
        if (qbe_ret(qm, qf) != 0)
          goto fail;
      } else if (qbe_ret_val(qm, qf, qval(e, b->value)) != 0)
        goto fail;
    } else if (b->term == IR_JMP) {
      if (qbe_jmp(qm, qf, b->target->name) != 0)
        goto fail;
    } else if (b->term == IR_JNZ) {
      if (qbe_jnz(qm, qf, qop(qm, qf, e, b->value), b->target->name,
            b->otherwise->name) != 0)
        goto fail;
    } else {
      goto fail;
    }
  }
  regalloc_free(ra);
  free(e->names);
  e->names = NULL;
  e->ntemps = 0;
  return 0;
fail:
  regalloc_free(ra);
  free(e->names);
  e->names = NULL;
  e->ntemps = 0;
  return -1;
}

int ir_emit_qbe(const IrModule *m, FILE *out) {
  QbeModule *qm;
  Emit e = { NULL, 0, 0 };

  if (!m || !out)
    return -1;
  qm = qbe_module_new();
  if (!qm)
    return -1;
  for (IrData *d = m->data_first; d; d = d->next) {
    int align = d->align;
    if (!d->is_blob)
      align = d->scalar && d->width >= 8 ? 8 : 4;
    if (!align)
      align = d->is_blob ? 1 : 4;
    QbeData *qd = qbe_data(qm, d->name, align);
    int bad = !qd;
    if (!bad && d->exported && qbe_data_export(qm, qd) != 0)
      bad = 1;
    if (!bad) {
      if (d->is_blob) {
        size_t off = 0;
        while (off < d->length && !bad) {
          IrDataPatch *patch = NULL;
          size_t patch_off = d->length + 1;
          for (IrDataPatch *p = d->patches; p; p = p->next)
            if (p->offset >= off && p->offset < patch_off) {
              patch = p;
              patch_off = p->offset;
            }
          if (patch && patch_off == off) {
            bad = qbe_data_sym(qm, qd, patch->symbol, patch->addend) != 0;
            off += 8;
            continue;
          }
          size_t limit = patch ? patch_off : d->length;
          if (d->bytes[off] == 0) {
            size_t z = off;
            while (z < limit && d->bytes[z] == 0) z++;
            bad = qbe_data_zero(qm, qd, z - off) != 0;
            off = z;
          } else {
            bad = qbe_data_b(qm, qd, (unsigned char)d->bytes[off]) != 0;
            off++;
          }
        }
      } else if (d->scalar && d->width >= 8)
        bad = qbe_data_l(qm, qd, d->init) != 0;
      else if (d->scalar)
        bad = qbe_data_w(qm, qd, d->init) != 0;
      else
        bad = qbe_data_str(qm, qd, d->bytes, d->length) != 0;
    }
    if (bad) {
      if (qbe_error(qm)) fprintf(stderr, "qbe emit: %s\n", qbe_error(qm));
      free(e.aux_names);
      qbe_module_destroy(qm);
      return -1;
    }
  }
  for (IrFunction *f = m->first; f; f = f->next) {
    if (emit_function(qm, f, &e) != 0) {
      if (qbe_error(qm)) fprintf(stderr, "qbe emit: %s\n", qbe_error(qm));
      free(e.aux_names);
      qbe_module_destroy(qm);
      return -1;
    }
  }
  if (qbe_print(qm, out) != 0) {
    if (qbe_error(qm)) fprintf(stderr, "qbe emit: %s\n", qbe_error(qm));
    free(e.aux_names);
    qbe_module_destroy(qm);
    return -1;
  }
  free(e.aux_names);
  qbe_module_destroy(qm);
  return 0;
}
