#include "qcc/cfg.h"

#include <stdlib.h>
#include <string.h>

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

size_t cfg_node_index(const Cfg *cfg, const IrBlock *block) {
  if (!cfg || !block)
    return (size_t)-1;
  for (size_t i = 0; i < cfg->count; i++)
    if (cfg->nodes[i].block == block)
      return i;
  return (size_t)-1;
}

CfgNode *cfg_node(Cfg *cfg, IrBlock *block) {
  size_t i = cfg_node_index(cfg, block);
  return i == (size_t)-1 ? NULL : &cfg->nodes[i];
}

static int add_edge(CfgNode *from, CfgNode *to) {
  CfgEdge *succ, *pred;
  for (succ = from->succs; succ; succ = succ->next)
    if (succ->block == to->block)
      return 0;
  succ = calloc(1, sizeof(*succ));
  pred = calloc(1, sizeof(*pred));
  if (!succ || !pred) {
    free(succ);
    free(pred);
    return -1;
  }
  succ->block = to->block;
  succ->next = from->succs;
  from->succs = succ;
  pred->block = from->block;
  pred->next = to->preds;
  to->preds = pred;
  return 0;
}

static int find_node(const Cfg *cfg, const IrBlock *b) {
  size_t i = cfg_node_index(cfg, b);
  return i == (size_t)-1 ? -1 : (int)i;
}

int cfg_create(IrFunction *f, Cfg **out) {
  Cfg *cfg;
  size_t n = 0;
  if (!f || !out)
    return -1;
  *out = NULL;
  for (IrBlock *b = f->first; b; b = b->next)
    n++;
  if (!n)
    return -1;
  cfg = calloc(1, sizeof(*cfg));
  if (!cfg)
    return -1;
  cfg->function = f;
  cfg->count = n;
  cfg->nodes = calloc(n, sizeof(*cfg->nodes));
  if (!cfg->nodes) {
    free(cfg);
    return -1;
  }
  n = 0;
  for (IrBlock *b = f->first; b; b = b->next) {
    cfg->nodes[n].block = b;
    cfg->nodes[n].rpo_index = -1;
    n++;
  }
  for (size_t i = 0; i < cfg->count; i++) {
    IrBlock *b = cfg->nodes[i].block;
    if (!b->term) {
      cfg_destroy(cfg);
      return -1;
    }
    if (b->term == IR_JMP) {
      int ti = find_node(cfg, b->target);
      if (ti < 0 || add_edge(&cfg->nodes[i], &cfg->nodes[ti]) != 0) {
        cfg_destroy(cfg);
        return -1;
      }
    } else if (b->term == IR_JNZ) {
      int ti = find_node(cfg, b->target);
      int fi = find_node(cfg, b->otherwise);
      if (ti < 0 || fi < 0 ||
          add_edge(&cfg->nodes[i], &cfg->nodes[ti]) != 0 ||
          add_edge(&cfg->nodes[i], &cfg->nodes[fi]) != 0) {
        cfg_destroy(cfg);
        return -1;
      }
    } else if (b->term != IR_RET) {
      cfg_destroy(cfg);
      return -1;
    }
  }
  /* Reachability and reverse postorder from the entry block.  Explicit
   * DFS frames keep a true preorder/postorder even for large CFGs. */
  int *seen = calloc(cfg->count, sizeof(*seen));
  int *nodes = malloc(cfg->count * sizeof(*nodes));
  CfgEdge **edges = malloc(cfg->count * sizeof(*edges));
  size_t *post = malloc(cfg->count * sizeof(*post));
  size_t sp = 0, order_count = 0;
  int entry = find_node(cfg, f->first);
  if (!seen || !nodes || !edges || !post) {
    free(seen); free(nodes); free(edges); free(post);
    cfg_destroy(cfg);
    return -1;
  }
  nodes[sp] = entry;
  edges[sp] = cfg->nodes[entry].succs;
  seen[entry] = 1;
  sp++;
  while (sp) {
    int idx = nodes[sp - 1];
    CfgEdge *e = edges[sp - 1];
    int child = -1;
    while (e) {
      int ci = find_node(cfg, e->block);
      e = e->next;
      if (ci >= 0 && !seen[ci]) {
        child = ci;
        break;
      }
    }
    edges[sp - 1] = e;
    if (child < 0) {
      post[order_count++] = (size_t)idx;
      sp--;
      continue;
    }
    seen[child] = 1;
    nodes[sp] = child;
    edges[sp] = cfg->nodes[child].succs;
    sp++;
  }
  cfg->reachable = order_count;
  for (size_t k = 0; k < order_count; k++) {
    size_t idx = post[order_count - 1 - k];
    cfg->nodes[idx].reachable = 1;
    cfg->nodes[idx].rpo_index = (int)k;
  }
  free(post);
  free(edges);
  free(nodes);
  free(seen);
  *out = cfg;
  return 0;
}

void cfg_destroy(Cfg *cfg) {
  if (!cfg)
    return;
  for (size_t i = 0; i < cfg->count; i++) {
    CfgEdge *e = cfg->nodes[i].preds;
    while (e) {
      CfgEdge *next = e->next;
      free(e);
      e = next;
    }
    e = cfg->nodes[i].succs;
    while (e) {
      CfgEdge *next = e->next;
      free(e);
      e = next;
    }
  }
  free(cfg->nodes);
  free(cfg);
}

int cfg_dominators(const Cfg *cfg, size_t **idom_out) {
  size_t *idom;
  size_t n;
  if (!cfg || !idom_out || cfg->count == 0)
    return -1;
  n = cfg->count;
  idom = malloc(n * sizeof(*idom));
  if (!idom)
    return -1;
  for (size_t i = 0; i < n; i++)
    idom[i] = (size_t)-1;
  size_t entry = cfg_node_index(cfg, cfg->function->first);
  if (entry == (size_t)-1 || !cfg->nodes[entry].reachable) {
    free(idom);
    return -1;
  }
  idom[entry] = entry;
  int changed = 1;
  while (changed) {
    changed = 0;
    for (size_t i = 0; i < n; i++) {
      CfgNode *node = (CfgNode *)&cfg->nodes[i];
      if (i == entry || !node->reachable)
        continue;
      size_t new_idom = (size_t)-1;
      for (CfgEdge *e = node->preds; e; e = e->next) {
        size_t p = cfg_node_index(cfg, e->block);
        if (p == (size_t)-1 || !cfg->nodes[p].reachable ||
            idom[p] == (size_t)-1)
          continue;
        if (new_idom == (size_t)-1)
          new_idom = p;
        else {
          size_t a = new_idom, b = p;
          /* Walk both up the current dominator tree using RPO depth. */
          while (a != b) {
            while (cfg->nodes[a].rpo_index > cfg->nodes[b].rpo_index)
              a = idom[a];
            while (cfg->nodes[b].rpo_index > cfg->nodes[a].rpo_index)
              b = idom[b];
            if (idom[a] == a || idom[b] == b)
              break;
          }
          new_idom = a;
        }
      }
      if (new_idom != (size_t)-1 && idom[i] != new_idom) {
        idom[i] = new_idom;
        changed = 1;
      }
    }
  }
  *idom_out = idom;
  return 0;
}

int cfg_dominates(const Cfg *cfg, const size_t *idom, IrBlock *a,
                  IrBlock *b) {
  size_t ai, bi;
  if (!cfg || !idom || !a || !b)
    return 0;
  ai = cfg_node_index(cfg, a);
  bi = cfg_node_index(cfg, b);
  if (ai == (size_t)-1 || bi == (size_t)-1 ||
      !cfg->nodes[ai].reachable || !cfg->nodes[bi].reachable)
    return 0;
  for (;;) {
    if (bi == ai)
      return 1;
    if (idom[bi] == bi || idom[bi] == (size_t)-1)
      return 0;
    bi = idom[bi];
  }
}

int cfg_sort_blocks(IrFunction *f) {
  Cfg *cfg = NULL;
  IrBlock **order;
  size_t n = 0, k = 0;
  if (!f)
    return -1;
  if (cfg_create(f, &cfg) != 0)
    return -1;
  for (IrBlock *b = f->first; b; b = b->next)
    n++;
  order = calloc(n ? n : 1, sizeof(*order));
  if (!order) {
    cfg_destroy(cfg);
    return -1;
  }
  /* First place reachable blocks in RPO. */
  for (int rpo = 0; rpo < (int)cfg->count; rpo++) {
    for (size_t i = 0; i < cfg->count; i++) {
      if (cfg->nodes[i].reachable && cfg->nodes[i].rpo_index == rpo) {
        order[k++] = cfg->nodes[i].block;
        break;
      }
    }
  }
  for (size_t i = 0; i < cfg->count; i++)
    if (!cfg->nodes[i].reachable)
      order[k++] = cfg->nodes[i].block;
  f->first = k ? order[0] : NULL;
  f->last = k ? order[k - 1] : NULL;
  for (size_t i = 0; i < k; i++) {
    order[i]->next = (i + 1 < k) ? order[i + 1] : NULL;
    order[i]->function = f;
  }
  free(order);
  cfg_destroy(cfg);
  return 0;
}

size_t cfg_pred_count(const CfgNode *node) {
  size_t n = 0;
  for (const CfgEdge *e = node ? node->preds : NULL; e; e = e->next)
    n++;
  return n;
}

size_t cfg_succ_count(const CfgNode *node) {
  size_t n = 0;
  for (const CfgEdge *e = node ? node->succs : NULL; e; e = e->next)
    n++;
  return n;
}

IrBlock *cfg_pred_at(const CfgNode *node, size_t index) {
  const CfgEdge *e = node ? node->preds : NULL;
  while (e && index--)
    e = e->next;
  return e ? e->block : NULL;
}

IrBlock *cfg_succ_at(const CfgNode *node, size_t index) {
  const CfgEdge *e = node ? node->succs : NULL;
  while (e && index--)
    e = e->next;
  return e ? e->block : NULL;
}

int cfg_edge_exists(const Cfg *cfg, const IrBlock *from, const IrBlock *to) {
  const CfgNode *node;
  const CfgEdge *e;
  if (!cfg || !from || !to)
    return 0;
  node = cfg_node((Cfg *)cfg, (IrBlock *)from);
  if (!node)
    return 0;
  for (e = node->succs; e; e = e->next)
    if (e->block == to)
      return 1;
  return 0;
}

int cfg_refresh(Cfg *cfg) {
  Cfg *fresh = NULL;
  if (!cfg || !cfg->function)
    return -1;
  if (cfg_create(cfg->function, &fresh) != 0)
    return -1;
  for (size_t i = 0; i < cfg->count; i++) {
    CfgEdge *e = cfg->nodes[i].preds;
    while (e) {
      CfgEdge *next = e->next;
      free(e);
      e = next;
    }
    e = cfg->nodes[i].succs;
    while (e) {
      CfgEdge *next = e->next;
      free(e);
      e = next;
    }
  }
  free(cfg->nodes);
  *cfg = *fresh;
  free(fresh);
  return 0;
}

int cfg_critical_edges(const Cfg *cfg, CfgEdgePair **edges_out,
                       size_t *count_out) {
  CfgEdgePair *edges;
  size_t count = 0, at = 0;
  if (!cfg || !edges_out || !count_out)
    return -1;
  *edges_out = NULL;
  *count_out = 0;
  for (size_t i = 0; i < cfg->count; i++) {
    const CfgNode *from = &cfg->nodes[i];
    if (!from->reachable || cfg_succ_count(from) <= 1)
      continue;
    for (const CfgEdge *e = from->succs; e; e = e->next) {
      const CfgNode *to = cfg_node((Cfg *)cfg, e->block);
      if (to && to->reachable && cfg_pred_count(to) > 1)
        count++;
    }
  }
  if (!count)
    return 0;
  edges = calloc(count, sizeof(*edges));
  if (!edges)
    return -1;
  for (size_t i = 0; i < cfg->count; i++) {
    const CfgNode *from = &cfg->nodes[i];
    if (!from->reachable || cfg_succ_count(from) <= 1)
      continue;
    for (const CfgEdge *e = from->succs; e; e = e->next) {
      const CfgNode *to = cfg_node((Cfg *)cfg, e->block);
      if (to && to->reachable && cfg_pred_count(to) > 1) {
        edges[at].from = from->block;
        edges[at].to = to->block;
        at++;
      }
    }
  }
  *edges_out = edges;
  *count_out = at;
  return 0;
}

int cfg_dump(const Cfg *cfg, FILE *out) {
  if (!cfg || !out)
    return -1;
  for (size_t i = 0; i < cfg->count; i++) {
    const CfgNode *node = &cfg->nodes[i];
    fprintf(out, "@%s rpo=%d%s preds:", node->block->name,
      node->rpo_index, node->reachable ? "" : " unreachable");
    for (const CfgEdge *e = node->preds; e; e = e->next)
      fprintf(out, " @%s", e->block->name);
    fputc('\n', out);
  }
  return ferror(out) ? -1 : 0;
}
