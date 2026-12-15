#include "qcc/cfg.h"

int cfg_build(IrModule *m) {
  IrFunction *f;

  if (!m)
    return -1;
  for (f = m->first; f; f = f->next) {
    IrBlock *b;
    if (!f->first)
      return -1;
    for (b = f->first; b; b = b->next) {
      if (!b->term)
        return -1;
      if (b->term == IR_JMP) {
        if (!b->target || b->target->function != f)
          return -1;
      } else if (b->term == IR_JNZ) {
        if (!b->target || !b->otherwise || b->target->function != f ||
            b->otherwise->function != f)
          return -1;
      }
    }
  }
  return 0;
}
