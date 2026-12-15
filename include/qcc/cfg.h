#ifndef CFG_H_
#define CFG_H_

#include "qcc/llir.h"

typedef struct CfgEdge {
  IrBlock *block;
  struct CfgEdge *next;
} CfgEdge;

typedef struct CfgNode {
  IrBlock *block;
  CfgEdge *preds;
  CfgEdge *succs;
  int reachable;
  int rpo_index;
} CfgNode;

typedef struct Cfg {
  IrFunction *function;
  CfgNode *nodes;
  size_t count;
  size_t reachable;
} Cfg;

/* Validate that every block is terminated and branches within its function. */
int cfg_build(IrModule *module);
int cfg_create(IrFunction *f, Cfg **out);
void cfg_destroy(Cfg *cfg);
CfgNode *cfg_node(Cfg *cfg, IrBlock *block);
size_t cfg_node_index(const Cfg *cfg, const IrBlock *block);
/* Caller frees the returned array.  idom[entry] == entry; unreachable blocks
 * have idom == (size_t)-1. */
int cfg_dominators(const Cfg *cfg, size_t **idom_out);
int cfg_dominates(const Cfg *cfg, const size_t *idom, IrBlock *a, IrBlock *b);
int cfg_dump(const Cfg *cfg, FILE *out);
int cfg_sort_blocks(IrFunction *f);

#endif /* CFG_H_ */
