#include "qcc/ssa.h"

#include <stdlib.h>

static int mark_defined(IrFunction *f, const IrValue *v, size_t n) {
  /* Linear check over all temp ids in the function is small for this slice;
     verify each temp used/defined belongs to f and has one definition. */
  for (size_t k = 0; k < n; k++) {
    if (!v[k].temp)
      continue;
    if (ir_temp_owner(v[k].temp) != f)
      return -1;
  }
  return 0;
}

int ssa_construct(IrModule *m) {
  IrFunction *f;

  if (!m)
    return -1;
  for (f = m->first; f; f = f->next) {
    size_t ntemps = ir_temp_count(f), defs = 0;
    if (ntemps == 0)
      continue;
    size_t *seen = (size_t *)calloc(ntemps, sizeof *seen);
    if (!seen)
      return -1;
    for (IrParam *p = f->params; p; p = p->next) {
      if (mark_defined(f, &p->value, 1) != 0 || !p->value.temp) {
        free(seen);
        return -1;
      }
      if (seen[ir_temp_id(p->value.temp)]++) {
        free(seen);
        return -1;
      }
    }
    for (IrBlock *b = f->first; b; b = b->next) {
      if (!b->term) {
        free(seen);
        return -1;
      }
      for (IrInst *i = b->first; i; i = i->next) {
        if (mark_defined(f, &i->a, 1) != 0 ||
            mark_defined(f, &i->b, 1) != 0 ||
            mark_defined(f, &i->dest, 1) != 0) {
          free(seen);
          return -1;
        }
        for (size_t k = 0; k < i->nargs; k++) {
          if (mark_defined(f, &i->args[k], 1) != 0) {
            free(seen);
            return -1;
          }
        }
        for (size_t k = 0; k < i->nphi; k++) {
          if (mark_defined(f, &i->phi[k].value, 1) != 0) {
            free(seen);
            return -1;
          }
        }
        if (i->dest.temp) {
          size_t id = ir_temp_id(i->dest.temp);
          if (id >= ntemps || seen[id]++) {
            free(seen);
            return -1;
          }
          defs++;
        }
      }
      if (b->term == IR_JMP) {
        if (!b->target || b->target->function != f) {
          free(seen);
          return -1;
        }
      } else if (b->term == IR_JNZ) {
        if (mark_defined(f, &b->value, 1) != 0 || !b->target ||
            !b->otherwise || b->target->function != f ||
            b->otherwise->function != f) {
          free(seen);
          return -1;
        }
      } else if (b->term == IR_RET) {
        if (mark_defined(f, &b->value, 1) != 0) {
          free(seen);
          return -1;
        }
      }
    }
    free(seen);
    (void)defs;
  }
  return 0;
}
