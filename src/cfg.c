#include "qcc/cfg.h"

#include "qcc/alloc.h"

#include <stdlib.h>
#include <string.h>

static size_t block_hash(const IrBlock *block) {
  size_t v = (size_t)block;
  v >>= 4;
  v ^= v >> 16;
  v *= (size_t)2654435761u;
  v ^= v >> 16;
  return v;
}

static void cfg_clear(Cfg *cfg) {
  if (!cfg)
    return;
  if (cfg->nodes) {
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
      free(cfg->nodes[i].pred_list);
      free(cfg->nodes[i].succ_list);
    }
    free(cfg->nodes);
  }
  free(cfg->index_slots);
  cfg->function = NULL;
  cfg->nodes = NULL;
  cfg->count = 0;
  cfg->reachable = 0;
  cfg->index_slots = NULL;
  cfg->index_cap = 0;
}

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

static int cfg_index_build(Cfg *cfg) {
  size_t cap = 8;
  if (cfg->count > ((size_t)-1) / 2 - 8)
    return -1;
  while (cap < cfg->count * 2)
    cap <<= 1;
  cfg->index_slots = qcc_calloc_array(cap, sizeof(*cfg->index_slots));
  if (!cfg->index_slots)
    return -1;
  cfg->index_cap = cap;
  for (size_t i = 0; i < cfg->count; i++) {
    size_t pos = block_hash(cfg->nodes[i].block) & (cap - 1);
    while (cfg->index_slots[pos])
      pos = (pos + 1) & (cap - 1);
    cfg->index_slots[pos] = i + 1;
  }
  return 0;
}

size_t cfg_node_index(const Cfg *cfg, const IrBlock *block) {
  if (!cfg || !block)
    return (size_t)-1;
  if (cfg->index_slots && cfg->index_cap) {
    size_t mask = cfg->index_cap - 1;
    size_t pos = block_hash(block) & mask;
    for (size_t step = 0; step < cfg->index_cap; step++) {
      size_t entry = cfg->index_slots[pos];
      if (!entry)
        return (size_t)-1;
      if (cfg->nodes[entry - 1].block == block)
        return entry - 1;
      pos = (pos + 1) & mask;
    }
    return (size_t)-1;
  }
  for (size_t i = 0; i < cfg->count; i++)
    if (cfg->nodes[i].block == block)
      return i;
  return (size_t)-1;
}

CfgNode *cfg_node(Cfg *cfg, IrBlock *block) {
  size_t i = cfg_node_index(cfg, block);
  return i == (size_t)-1 ? NULL : &cfg->nodes[i];
}

static int push_block(IrBlock ***items, size_t *count, size_t *cap,
                      IrBlock *block) {
  if (*count == *cap) {
    size_t next = *cap ? *cap * 2 : 4;
    IrBlock **grown;
    if (next < *cap || next > (size_t)-1 / sizeof(**items))
      return -1;
    grown = qcc_realloc_array(*items, next, sizeof(**items));
    if (!grown)
      return -1;
    *items = grown;
    *cap = next;
  }
  (*items)[(*count)++] = block;
  return 0;
}

static int add_edge(Cfg *cfg, size_t fi, size_t ti) {
  CfgNode *from = &cfg->nodes[fi];
  CfgNode *to = &cfg->nodes[ti];
  CfgEdge *succ, *pred;
  for (size_t k = 0; k < from->nsuccs; k++)
    if (from->succ_list[k] == to->block)
      return 0;
  succ = qcc_calloc_array(1, sizeof(*succ));
  pred = qcc_calloc_array(1, sizeof(*pred));
  if (!succ || !pred) {
    free(succ);
    free(pred);
    return -1;
  }
  if (push_block(&from->succ_list, &from->nsuccs, &from->succ_cap, to->block) !=
      0) {
    free(succ);
    free(pred);
    return -1;
  }
  if (push_block(&to->pred_list, &to->npreds, &to->pred_cap, from->block) !=
      0) {
    from->nsuccs--;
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

static void reverse_blocks(IrBlock **blocks, size_t n) {
  for (size_t i = 0; i < n / 2; i++) {
    IrBlock *tmp = blocks[i];
    blocks[i] = blocks[n - 1 - i];
    blocks[n - 1 - i] = tmp;
  }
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
  cfg = qcc_calloc_array(1, sizeof(*cfg));
  if (!cfg)
    return -1;
  cfg->function = f;
  cfg->count = n;
  cfg->nodes = qcc_calloc_array(n, sizeof(*cfg->nodes));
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
  if (cfg_index_build(cfg) != 0) {
    cfg_destroy(cfg);
    return -1;
  }
  for (size_t i = 0; i < cfg->count; i++) {
    IrBlock *b = cfg->nodes[i].block;
    if (!b->term) {
      cfg_destroy(cfg);
      return -1;
    }
    if (b->term == IR_JMP) {
      size_t ti = cfg_node_index(cfg, b->target);
      if (ti == (size_t)-1 || add_edge(cfg, i, ti) != 0) {
        cfg_destroy(cfg);
        return -1;
      }
    } else if (b->term == IR_JNZ) {
      size_t ti = cfg_node_index(cfg, b->target);
      size_t fi = cfg_node_index(cfg, b->otherwise);
      if (ti == (size_t)-1 || fi == (size_t)-1 || add_edge(cfg, i, ti) != 0 ||
          add_edge(cfg, i, fi) != 0) {
        cfg_destroy(cfg);
        return -1;
      }
    } else if (b->term != IR_RET) {
      cfg_destroy(cfg);
      return -1;
    }
  }
  for (size_t i = 0; i < cfg->count; i++) {
    reverse_blocks(cfg->nodes[i].pred_list, cfg->nodes[i].npreds);
    reverse_blocks(cfg->nodes[i].succ_list, cfg->nodes[i].nsuccs);
  }
  /* Reachability and reverse postorder from the entry block.  One scratch
   * allocation holds all four DFS arrays; explicit frames keep true
   * preorder/postorder even for large CFGs. */
  {
    size_t slots_count;
    size_t *scratch;
    int *seen;
    size_t *st_node;
    size_t *st_pos;
    size_t *post;
    size_t sp = 0, order_count = 0;
    size_t entry = cfg_node_index(cfg, f->first);
    if (entry == (size_t)-1 || qcc_size_mul(cfg->count, 4, &slots_count) != 0) {
      cfg_destroy(cfg);
      return -1;
    }
    scratch = qcc_calloc_array(slots_count, sizeof(*scratch));
    if (!scratch) {
      cfg_destroy(cfg);
      return -1;
    }
    seen = (int *)(void *)scratch;
    st_node = scratch + cfg->count;
    st_pos = scratch + cfg->count * 2;
    post = scratch + cfg->count * 3;
    seen[entry] = 1;
    st_node[sp] = entry;
    st_pos[sp] = 0;
    sp++;
    while (sp) {
      size_t idx = st_node[sp - 1];
      size_t pos = st_pos[sp - 1];
      CfgNode *node = &cfg->nodes[idx];
      size_t child = (size_t)-1;
      while (pos < node->nsuccs) {
        size_t ci = cfg_node_index(cfg, node->succ_list[pos++]);
        if (ci != (size_t)-1 && !seen[ci]) {
          child = ci;
          break;
        }
      }
      st_pos[sp - 1] = pos;
      if (child == (size_t)-1) {
        post[order_count++] = idx;
        sp--;
        continue;
      }
      seen[child] = 1;
      st_node[sp] = child;
      st_pos[sp] = 0;
      sp++;
    }
    cfg->reachable = order_count;
    for (size_t k = 0; k < order_count; k++) {
      size_t idx = post[order_count - 1 - k];
      cfg->nodes[idx].reachable = 1;
      cfg->nodes[idx].rpo_index = (int)k;
    }
    free(scratch);
  }
  *out = cfg;
  return 0;
}

void cfg_destroy(Cfg *cfg) {
  if (!cfg)
    return;
  cfg_clear(cfg);
  free(cfg);
}

int cfg_dominators(const Cfg *cfg, size_t **idom_out) {
  size_t *idom;
  size_t n;
  if (!cfg || !idom_out || cfg->count == 0)
    return -1;
  n = cfg->count;
  idom = qcc_malloc_array(n, sizeof(*idom));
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
  size_t *by_rpo = qcc_malloc_array(cfg->reachable, sizeof(*by_rpo));
  if (!by_rpo) {
    free(idom);
    return -1;
  }
  for (size_t i = 0; i < n; i++) {
    if (cfg->nodes[i].reachable) {
      int rpo = cfg->nodes[i].rpo_index;
      if (rpo < 0 || (size_t)rpo >= cfg->reachable) {
        free(by_rpo);
        free(idom);
        return -1;
      }
      by_rpo[rpo] = i;
    }
  }
  int changed = 1;
  while (changed) {
    changed = 0;
    for (size_t r = 0; r < cfg->reachable; r++) {
      size_t i = by_rpo[r];
      CfgNode *node = (CfgNode *)&cfg->nodes[i];
      if (i == entry)
        continue;
      size_t new_idom = (size_t)-1;
      for (size_t k = 0; k < node->npreds; k++) {
        size_t p = cfg_node_index(cfg, node->pred_list[k]);
        if (p == (size_t)-1 || !cfg->nodes[p].reachable ||
            idom[p] == (size_t)-1)
          continue;
        if (new_idom == (size_t)-1)
          new_idom = p;
        else {
          size_t a = new_idom, b = p;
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
  free(by_rpo);
  *idom_out = idom;
  return 0;
}

int cfg_dominates(const Cfg *cfg, const size_t *idom, IrBlock *a, IrBlock *b) {
  size_t ai, bi;
  if (!cfg || !idom || !a || !b)
    return 0;
  ai = cfg_node_index(cfg, a);
  bi = cfg_node_index(cfg, b);
  if (ai == (size_t)-1 || bi == (size_t)-1 || !cfg->nodes[ai].reachable ||
      !cfg->nodes[bi].reachable)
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
  size_t k;
  if (!f)
    return -1;
  if (cfg_create(f, &cfg) != 0)
    return -1;
  order = qcc_calloc_array(cfg->count, sizeof(*order));
  if (!order) {
    cfg_destroy(cfg);
    return -1;
  }
  for (size_t i = 0; i < cfg->count; i++) {
    if (cfg->nodes[i].reachable) {
      int rpo = cfg->nodes[i].rpo_index;
      if (rpo < 0 || (size_t)rpo >= cfg->reachable) {
        free(order);
        cfg_destroy(cfg);
        return -1;
      }
      order[rpo] = cfg->nodes[i].block;
    }
  }
  k = cfg->reachable;
  for (size_t i = 0; i < cfg->count; i++)
    if (!cfg->nodes[i].reachable)
      order[k++] = cfg->nodes[i].block;
  f->first = k ? order[0] : NULL;
  f->last = k ? order[k - 1] : NULL;
  for (size_t i = 0; i < k; i++) {
    order[i]->prev = i ? order[i - 1] : NULL;
    order[i]->next = (i + 1 < k) ? order[i + 1] : NULL;
    order[i]->function = f;
  }
  free(order);
  cfg_destroy(cfg);
  return 0;
}

size_t cfg_pred_count(const CfgNode *node) { return node ? node->npreds : 0; }

size_t cfg_succ_count(const CfgNode *node) { return node ? node->nsuccs : 0; }

IrBlock *cfg_pred_at(const CfgNode *node, size_t index) {
  if (!node || index >= node->npreds)
    return NULL;
  return node->pred_list[index];
}

IrBlock *cfg_succ_at(const CfgNode *node, size_t index) {
  if (!node || index >= node->nsuccs)
    return NULL;
  return node->succ_list[index];
}

int cfg_edge_exists(const Cfg *cfg, const IrBlock *from, const IrBlock *to) {
  size_t fi;
  const CfgNode *node;
  if (!cfg || !from || !to)
    return 0;
  fi = cfg_node_index(cfg, from);
  if (fi == (size_t)-1)
    return 0;
  node = &cfg->nodes[fi];
  for (size_t k = 0; k < node->nsuccs; k++)
    if (node->succ_list[k] == to)
      return 1;
  return 0;
}

int cfg_refresh(Cfg *cfg) {
  Cfg *fresh = NULL;
  Cfg old;
  if (!cfg || !cfg->function)
    return -1;
  if (cfg_create(cfg->function, &fresh) != 0)
    return -1;
  old = *cfg;
  *cfg = *fresh;
  free(fresh);
  cfg_clear(&old);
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
    if (!from->reachable || from->nsuccs <= 1)
      continue;
    for (size_t k = 0; k < from->nsuccs; k++) {
      size_t ti = cfg_node_index(cfg, from->succ_list[k]);
      if (ti != (size_t)-1 && cfg->nodes[ti].reachable &&
          cfg->nodes[ti].npreds > 1)
        count++;
    }
  }
  if (!count)
    return 0;
  edges = qcc_calloc_array(count, sizeof(*edges));
  if (!edges)
    return -1;
  for (size_t i = 0; i < cfg->count; i++) {
    const CfgNode *from = &cfg->nodes[i];
    if (!from->reachable || from->nsuccs <= 1)
      continue;
    for (size_t k = 0; k < from->nsuccs; k++) {
      size_t ti = cfg_node_index(cfg, from->succ_list[k]);
      if (ti != (size_t)-1 && cfg->nodes[ti].reachable &&
          cfg->nodes[ti].npreds > 1) {
        edges[at].from = from->block;
        edges[at].to = cfg->nodes[ti].block;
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
    fprintf(out, "@%s rpo=%d%s preds:", node->block->name, node->rpo_index,
            node->reachable ? "" : " unreachable");
    for (size_t k = 0; k < node->npreds; k++)
      fprintf(out, " @%s", node->pred_list[k]->name);
    fputc('\n', out);
  }
  return ferror(out) ? -1 : 0;
}
