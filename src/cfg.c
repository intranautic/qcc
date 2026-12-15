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
  CfgEdge *e;
  for (e = from->succs; e; e = e->next)
    if (e->block == to->block)
      return 0;
  e = calloc(1, sizeof(*e));
  if (!e)
    return -1;
  e->block = to->block;
  e->next = from->succs;
  from->succs = e;

  e = calloc(1, sizeof(*e));
  if (!e)
    return -1;
  e->block = from->block;
  e->next = to->preds;
  to->preds = e;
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
  /* Reachability and reverse postorder from the entry block. */
  int *seen = calloc(cfg->count, sizeof(*seen));
  int *stack = malloc(cfg->count * 2 * sizeof(*stack));
  size_t sp = 0;
  if (!seen || !stack) {
    free(seen); free(stack);
    cfg_destroy(cfg);
    return -1;
  }
  int entry = find_node(cfg, f->first);
  stack[sp++] = entry;
  seen[entry] = 1;
  size_t order_count = 0;
  size_t *post = malloc(cfg->count * sizeof(*post));
  if (!post) {
    free(seen); free(stack);
    cfg_destroy(cfg);
    return -1;
  }
  while (sp) {
    int idx = stack[sp - 1];
    /* -1 marker encodes that children are done. */
    if (idx < 0) {
      sp--;
      post[order_count++] = (size_t)(-idx - 1);
      continue;
    }
    stack[sp - 1] = -(idx + 1);
    CfgNode *node = &cfg->nodes[idx];
    size_t child_start = sp;
    for (CfgEdge *e = node->succs; e; e = e->next) {
      int ci = find_node(cfg, e->block);
      if (ci >= 0 && !seen[ci]) {
        seen[ci] = 1;
        if (sp >= cfg->count * 2) {
          free(seen); free(stack); free(post);
          cfg_destroy(cfg);
          return -1;
        }
        stack[sp++] = ci;
      }
    }
    (void)child_start;
  }
  cfg->reachable = order_count;
  for (size_t k = 0; k < order_count; k++) {
    size_t idx = post[order_count - 1 - k];
    cfg->nodes[idx].reachable = 1;
    cfg->nodes[idx].rpo_index = (int)k;
  }
  free(post);
  free(stack);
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
