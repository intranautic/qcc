#ifndef QCC_REGALLOC_H
#define QCC_REGALLOC_H

#include "qcc/llir.h"

#define REGALLOC_NO_COLOR ((size_t)-1)

typedef struct RegAllocResult {
  size_t ntemps;
  unsigned char *classes; /* 0=W, 1=L/PTR, 2=S, 3=D, 0xff=unused */
  size_t *colors;         /* color within class, or REGALLOC_NO_COLOR */
  size_t *roots;          /* coalesced representative temp id */
  size_t color_count[4];
  size_t spills;
  size_t coalesced;
} RegAllocResult;

int regalloc_type_class(IrType type);
/* Compute a virtual-register coloring for f.  max_regs == 0 means unbounded;
 * otherwise at most max_regs colors are used per type class and remaining
 * live ranges are left uncolored (spilled) for the backend to handle. */
int regalloc_compute(const IrFunction *f, size_t max_regs,
                     RegAllocResult **out);
void regalloc_free(RegAllocResult *result);

/* Opaque placement for every function in a module.  Finalization computes
 * register placement and erases copies whose endpoints share a root, so the
 * emitter consumes the exact IR it was computed for. */
typedef struct RegAllocPlacement RegAllocPlacement;
int regalloc_finalize(IrModule *module, RegAllocPlacement **out);
void regalloc_placement_free(RegAllocPlacement *placement);
const RegAllocResult *regalloc_placement_for(const RegAllocPlacement *placement,
                                             const IrFunction *function);

#endif /* QCC_REGALLOC_H */
