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
  /* Dense adjacency lists parallel to preds/succs in the same order. */
  IrBlock **pred_list;
  IrBlock **succ_list;
  size_t npreds;
  size_t nsuccs;
  size_t pred_cap;
  size_t succ_cap;
  int reachable;
  int rpo_index;
} CfgNode;

typedef struct Cfg {
  IrFunction *function;
  CfgNode *nodes;
  size_t count;
  size_t reachable;
  /* Open-addressed IrBlock* -> node index table (slot stores index + 1). */
  size_t *index_slots;
  size_t index_cap;
} Cfg;

typedef struct CfgEdgePair {
  IrBlock *from;
  IrBlock *to;
} CfgEdgePair;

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

/* Edge list queries; indexes follow the stored preds/succs lists. */
size_t cfg_pred_count(const CfgNode *node);
size_t cfg_succ_count(const CfgNode *node);
IrBlock *cfg_pred_at(const CfgNode *node, size_t index);
IrBlock *cfg_succ_at(const CfgNode *node, size_t index);
int cfg_edge_exists(const Cfg *cfg, const IrBlock *from, const IrBlock *to);
/* Recompute nodes, edges, reachability and RPO in place after IR mutations.
 * On failure the previous snapshot is preserved. */
int cfg_refresh(Cfg *cfg);
/* Caller frees *edges_out.  A critical edge leaves a branch block with more
 * than one successor and enters a block with more than one predecessor. */
int cfg_critical_edges(const Cfg *cfg, CfgEdgePair **edges_out,
                       size_t *count_out);

#endif /* CFG_H_ */
