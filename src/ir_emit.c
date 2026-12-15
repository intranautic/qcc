#include "qcc/ir_emit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/codegen.h"

typedef struct Emit {
  char (*names)[32]; /* persistent per-temp names for one function */
  size_t ntemps;
  unsigned aux_counter;
} Emit;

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
  return qbe_imm_l(v.imm);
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

static QbeCmp cmp_of(IrOp op) {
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
  QbeFunc *qf;
  IrBlock *b;
  IrParam *p;
  size_t nt = ir_temp_count(f);

  e->ntemps = nt;
  e->names = nt ? (char (*)[32])calloc(nt, sizeof *e->names) : NULL;
  if (nt && !e->names)
    return -1;
  for (size_t k = 0; k < nt; k++)
    snprintf(e->names[k], 32, "t%zu", k);

  qf = qbe_func(qm, f->name, f->result == IR_VOID ? NULL : qbe_of(f->result), 1);
  if (!qf)
    goto fail;
  for (p = f->params; p; p = p->next) {
    if (qbe_func_param(qm, qf, qbe_of(p->type), temp_name(e, p->value)) != 0)
      goto fail;
  }
  for (b = f->first; b; b = b->next) {
    IrInst *i;
    if (!qbe_block(qm, qf, b->name))
      goto fail;
    for (i = b->first; i; i = i->next) {
      const char *dname = temp_name(e, i->dest);
      switch (i->op) {
      case IR_COPY:
        if (qbe_copy(qm, qf, dname, qval(e, i->a)) != 0)
          goto fail;
        break;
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
        if (qbe_binop(qm, qf, binop_of(i->op), dname, qval(e, i->a),
              qval(e, i->b)) != 0)
          goto fail;
        break;
      case IR_NEG: {
        QbeVal a = qval(e, i->a);
        if (i->a.temp) {
          if (qbe_neg(qm, qf, dname, a) != 0)
            goto fail;
        } else {
          char aux[32];
          snprintf(aux, sizeof aux, "aux%u", e->aux_counter++);
          if (qbe_copy(qm, qf, aux, a) != 0)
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
        if (i->dest.type == i->a.type) {
          if (qbe_cmp(qm, qf, cmp_of(i->op), dname, qval(e, i->a),
                qval(e, i->b)) != 0)
            goto fail;
        } else {
          char aux[32];
          snprintf(aux, sizeof aux, "cmp%u", e->aux_counter++);
          if (qbe_cmp(qm, qf, cmp_of(i->op), aux, qval(e, i->a),
                qval(e, i->b)) != 0)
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
        if (qbe_ext(qm, qf, QBE_EXTSW, dname, qval(e, i->a)) != 0)
          goto fail;
        break;
      case IR_EXTU:
        if (qbe_ext(qm, qf, QBE_EXTUW, dname, qval(e, i->a)) != 0)
          goto fail;
        break;
      case IR_TRUNC:
        if (qbe_trunc(qm, qf, dname, qval(e, i->a)) != 0)
          goto fail;
        break;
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
        QbeLoad op = i->dest.type == IR_W ? QBE_LOADW : QBE_LOADL;
        if (qbe_load(qm, qf, op, dname, qval(e, i->a)) != 0)
          goto fail;
        break;
      }
      case IR_STORE: {
        QbeStore op = i->a.type == IR_W ? QBE_STOREW : QBE_STOREL;
        if (qbe_store(qm, qf, op, qval(e, i->a), qval(e, i->b)) != 0)
          goto fail;
        break;
      }
      case IR_CALL: {
        QbeVal *args = NULL;
        const QbeType *rt = NULL;
        const char *res = NULL;
        if (i->nargs) {
          args = malloc(i->nargs * sizeof *args);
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
          int status = qbe_call(qm, qf, rt, res, i->callee, i->nargs, args);
          free(args);
          if (status != 0)
            goto fail;
        }
        break;
      }
      case IR_PHI: {
        QbePhiArg *args = calloc(i->nphi ? i->nphi : 1, sizeof *args);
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
      if (qbe_jnz(qm, qf, qval(e, b->value), b->target->name,
            b->otherwise->name) != 0)
        goto fail;
    } else {
      goto fail;
    }
  }
  free(e->names);
  e->names = NULL;
  e->ntemps = 0;
  return 0;
fail:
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
    QbeData *qd = qbe_data(qm, d->name, d->scalar && d->width >= 8 ? 8 : 4);
    int bad = !qd;
    if (!bad) {
      if (d->scalar && d->width >= 8)
        bad = qbe_data_l(qm, qd, d->init) != 0;
      else if (d->scalar)
        bad = qbe_data_w(qm, qd, d->init) != 0;
      else
        bad = qbe_data_str(qm, qd, d->bytes, d->length) != 0;
    }
    if (bad) {
      qbe_module_destroy(qm);
      return -1;
    }
  }
  for (IrFunction *f = m->first; f; f = f->next) {
    if (emit_function(qm, f, &e) != 0) {
      qbe_module_destroy(qm);
      return -1;
    }
  }
  if (qbe_print(qm, out) != 0) {
    qbe_module_destroy(qm);
    return -1;
  }
  qbe_module_destroy(qm);
  return 0;
}
