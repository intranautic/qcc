#include "qcc/regalloc.h"

#include "qcc/alloc.h"
#include "qcc/cfg.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define RA_MAX_BITSET_BYTES ((size_t)64 * 1024 * 1024)

typedef struct IdxSet {
  size_t *items;
  size_t count;
  size_t cap;
} IdxSet;

int regalloc_type_class(IrType type) {
  switch (type) {
  case IR_W:
    return 0;
  case IR_L:
  case IR_PTR:
    return 1;
  case IR_S:
    return 2;
  case IR_D:
    return 3;
  default:
    return -1;
  }
}

static int set_add(IdxSet *set, size_t value) {
  size_t *grown;
  size_t cap;
  for (size_t i = 0; i < set->count; i++)
    if (set->items[i] == value)
      return 0;
  if (set->count == set->cap) {
    if (qcc_size_mul(set->cap ? set->cap * 2 : 8, sizeof(*grown), &cap) != 0)
      return -1;
    grown = qcc_realloc_array(set->items, cap / sizeof(*grown), sizeof(*grown));
    if (!grown)
      return -1;
    set->items = grown;
    set->cap = cap / sizeof(*grown);
  }
  set->items[set->count++] = value;
  return 0;
}

static void sets_free(IdxSet *sets, size_t count) {
  if (!sets)
    return;
  for (size_t i = 0; i < count; i++)
    free(sets[i].items);
  free(sets);
}

static RegAllocResult *result_new(size_t ntemps) {
  RegAllocResult *ra = qcc_calloc_array(1, sizeof(*ra));
  if (!ra)
    return NULL;
  ra->ntemps = ntemps;
  ra->classes = qcc_calloc_array(ntemps ? ntemps : 1, sizeof(*ra->classes));
  ra->colors = qcc_calloc_array(ntemps ? ntemps : 1, sizeof(*ra->colors));
  ra->roots = qcc_calloc_array(ntemps ? ntemps : 1, sizeof(*ra->roots));
  if (!ra->classes || !ra->colors || !ra->roots) {
    regalloc_free(ra);
    return NULL;
  }
  for (size_t i = 0; i < ntemps; i++) {
    ra->classes[i] = 0xff;
    ra->colors[i] = REGALLOC_NO_COLOR;
    ra->roots[i] = i;
  }
  return ra;
}

void regalloc_free(RegAllocResult *result) {
  if (!result)
    return;
  free(result->classes);
  free(result->colors);
  free(result->roots);
  free(result);
}

static void fill_types(const IrFunction *f, RegAllocResult *ra) {
  IrType *types;
  if (!f || !ra->ntemps)
    return;
  types = qcc_calloc_array(ra->ntemps, sizeof(*types));
  if (!types)
    return;
  if (ir_temp_types(f, types, ra->ntemps) == 0) {
    for (size_t id = 0; id < ra->ntemps; id++) {
      int cls = regalloc_type_class(types[id]);
      ra->classes[id] = cls < 0 ? 0xff : (unsigned char)cls;
    }
  }
  free(types);
}

static void fill_pinned(const IrFunction *f, RegAllocResult *ra,
                        unsigned char *pinned) {
  if (!f || !ra->ntemps)
    return;
  for (IrParam *p = f->params; p; p = p->next)
    if (p->value.temp && ir_temp_id(p->value.temp) < ra->ntemps)
      pinned[ir_temp_id(p->value.temp)] = 1;
  for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
    for (IrInst *in = b->first; in; in = ir_inst_successor(in)) {
      if (in->op == IR_ALLOC && in->dest.temp &&
          ir_temp_id(in->dest.temp) < ra->ntemps)
        pinned[ir_temp_id(in->dest.temp)] = 1;
      if (in->op != IR_PHI)
        continue;
      if (in->dest.temp && ir_temp_id(in->dest.temp) < ra->ntemps)
        pinned[ir_temp_id(in->dest.temp)] = 1;
      for (size_t k = 0; k < in->nphi; k++) {
        const IrTemp *t = in->phi[k].value.temp;
        if (t && ir_temp_id(t) < ra->ntemps)
          pinned[ir_temp_id(t)] = 1;
      }
    }
  }
}

static void bits_set(uint64_t *bits, size_t i) {
  bits[i >> 6] |= (uint64_t)1 << (i & 63);
}

static void bits_clear(uint64_t *bits, size_t i) {
  bits[i >> 6] &= ~((uint64_t)1 << (i & 63));
}

static int bits_test(const uint64_t *bits, size_t i) {
  return (bits[i >> 6] >> (i & 63)) & 1;
}

static void add_use(uint64_t *use, const uint64_t *def, size_t ntemps,
                    const IrTemp *t) {
  size_t id;
  if (!t)
    return;
  id = ir_temp_id(t);
  if (id >= ntemps || bits_test(def, id))
    return;
  bits_set(use, id);
}

static void add_inst_uses(uint64_t *use, const uint64_t *def, size_t ntemps,
                          const IrInst *in) {
  add_use(use, def, ntemps, in->a.temp);
  add_use(use, def, ntemps, in->b.temp);
  if (in->op == IR_CALL) {
    if (in->indirect)
      add_use(use, def, ntemps, in->callee_val.temp);
    for (size_t k = 0; k < in->nargs; k++)
      add_use(use, def, ntemps, in->args[k].temp);
  }
}

static int build_use_def(const Cfg *cfg, size_t ntemps, uint64_t **use_out,
                         uint64_t **def_out) {
  size_t words = (ntemps + 63) / 64;
  size_t blocks = cfg->count;
  size_t count;
  uint64_t *use;
  uint64_t *def;
  if (qcc_size_mul(blocks, words, &count) != 0)
    return -1;
  use = qcc_calloc_array(count, sizeof(*use));
  def = qcc_calloc_array(count, sizeof(*def));
  if (!use || !def) {
    free(use);
    free(def);
    return -1;
  }
  for (size_t bi = 0; bi < blocks; bi++) {
    IrBlock *b = cfg->nodes[bi].block;
    uint64_t *u = use + bi * words;
    uint64_t *d = def + bi * words;
    IrInst *in = b->first;
    /* Parallel phi nodes at the block head: all operands are used before
     * any phi destination is defined. */
    for (; in && in->op == IR_PHI; in = ir_inst_successor(in))
      for (size_t k = 0; k < in->nphi; k++)
        add_use(u, d, ntemps, in->phi[k].value.temp);
    for (; in; in = ir_inst_successor(in)) {
      if (in->op == IR_PHI)
        continue;
      add_inst_uses(u, d, ntemps, in);
      if (in->dest.temp && ir_temp_id(in->dest.temp) < ntemps)
        bits_set(d, ir_temp_id(in->dest.temp));
    }
    if ((b->term == IR_RET || b->term == IR_JNZ) && b->value.temp &&
        ir_temp_id(b->value.temp) < ntemps &&
        !bits_test(d, ir_temp_id(b->value.temp)))
      bits_set(u, ir_temp_id(b->value.temp));
    /* Now all leading phi destinations become definitions. */
    for (in = b->first; in && in->op == IR_PHI; in = ir_inst_successor(in))
      if (in->dest.temp && ir_temp_id(in->dest.temp) < ntemps)
        bits_set(d, ir_temp_id(in->dest.temp));
  }
  *use_out = use;
  *def_out = def;
  return 0;
}

static int compute_liveness(const Cfg *cfg, size_t ntemps, const uint64_t *use,
                            const uint64_t *def, uint64_t **in_out,
                            uint64_t **out_out) {
  size_t words = (ntemps + 63) / 64;
  size_t blocks = cfg->count;
  size_t count;
  uint64_t *in;
  if (qcc_size_mul(blocks, words, &count) != 0)
    return -1;
  in = qcc_calloc_array(count, sizeof(*in));
  uint64_t *out = qcc_calloc_array(count, sizeof(*out));
  uint64_t *scratch = qcc_calloc_array(words ? words : 1, sizeof(*scratch));
  int changed = 1;
  if (!in || !out || !scratch) {
    free(in);
    free(out);
    free(scratch);
    return -1;
  }
  while (changed) {
    changed = 0;
    for (size_t bi = 0; bi < blocks; bi++) {
      const CfgNode *node = &cfg->nodes[bi];
      uint64_t *u = in + bi * words;
      uint64_t *o = out + bi * words;
      const uint64_t *ub = use + bi * words;
      const uint64_t *db = def + bi * words;
      memset(scratch, 0, words * sizeof(*scratch));
      for (size_t si = 0; si < node->nsuccs; si++) {
        size_t sidx = cfg_node_index(cfg, node->succ_list[si]);
        if (sidx == (size_t)-1)
          continue;
        const uint64_t *sin = in + sidx * words;
        for (size_t w = 0; w < words; w++)
          scratch[w] |= sin[w];
      }
      if (memcmp(o, scratch, words * sizeof(*scratch)) != 0) {
        memcpy(o, scratch, words * sizeof(*scratch));
        changed = 1;
      }
      for (size_t w = 0; w < words; w++)
        scratch[w] = ub[w] | (o[w] & ~db[w]);
      if (memcmp(u, scratch, words * sizeof(*u)) != 0) {
        memcpy(u, scratch, words * sizeof(*u));
        changed = 1;
      }
    }
  }
  free(scratch);
  *in_out = in;
  *out_out = out;
  return 0;
}

static int add_interference(IdxSet *adj, const RegAllocResult *ra,
                            const unsigned char *pinned, size_t u, size_t v) {
  if (u == v || u >= ra->ntemps || v >= ra->ntemps)
    return 0;
  if (pinned[u] || pinned[v])
    return 0;
  if (ra->classes[u] >= 4 || ra->classes[v] >= 4)
    return 0;
  if (ra->classes[u] != ra->classes[v])
    return 0;
  if (set_add(&adj[u], v) != 0 || set_add(&adj[v], u) != 0)
    return -1;
  return 0;
}

static int build_interference(const Cfg *cfg, const RegAllocResult *ra,
                              const uint64_t *live_out, const uint64_t *use,
                              const uint64_t *def, const unsigned char *pinned,
                              IdxSet **adj_out) {
  /* use/def are used to derive liveness within a block only through the
   * instruction stream; keep the parameters for clarity and future reuse. */
  (void)use;
  (void)def;
  size_t ntemps = ra->ntemps;
  size_t words = (ntemps + 63) / 64;
  IdxSet *adj = qcc_calloc_array(ntemps ? ntemps : 1, sizeof(*adj));
  uint64_t *live = qcc_calloc_array(words ? words : 1, sizeof(*live));
  IrInst **insts = NULL;
  size_t inst_cap = 0;
  if (!adj || !live) {
    free(adj);
    free(live);
    return -1;
  }
  int failed = 0;
  for (size_t bi = 0; bi < cfg->count && !failed; bi++) {
    IrBlock *b = cfg->nodes[bi].block;
    size_t ninst = 0;
    for (IrInst *in = b->first; in; in = ir_inst_successor(in))
      ninst++;
    if (ninst > inst_cap) {
      IrInst **grown = qcc_realloc_array(insts, ninst, sizeof(*grown));
      if (!grown) {
        free(insts);
        free(live);
        sets_free(adj, ntemps);
        return -1;
      }
      insts = grown;
      inst_cap = ninst;
    }
    ninst = 0;
    for (IrInst *in = b->first; in; in = ir_inst_successor(in))
      insts[ninst++] = in;
    memcpy(live, live_out + bi * words, words * sizeof(*live));
    /* Terminator operands are used at the very end of the block. */
    if ((b->term == IR_RET || b->term == IR_JNZ) && b->value.temp &&
        ir_temp_id(b->value.temp) < ntemps)
      bits_set(live, ir_temp_id(b->value.temp));
    for (size_t k = ninst; k-- > 0;) {
      IrInst *in = insts[k];
      size_t did = (size_t)-1;
      if (in->op == IR_PHI)
        continue;
      if (in->dest.temp && ir_temp_id(in->dest.temp) < ntemps) {
        did = ir_temp_id(in->dest.temp);
        if (!pinned[did]) {
          for (size_t w = 0; w < words; w++) {
            uint64_t bits = live[w];
            while (bits && !failed) {
              size_t bit = 0;
              while (!((bits >> bit) & 1))
                bit++;
              size_t other = w * 64 + bit;
              bits &= ~((uint64_t)1 << bit);
              if (other < ntemps &&
                  add_interference(adj, ra, pinned, did, other) != 0)
                failed = 1;
            }
          }
        }
      }
      /* Keep a destination from sharing storage with a source operand of a
       * non-copy instruction; copy coalescing is handled explicitly below. */
      if (in->op != IR_COPY && did != (size_t)-1) {
        if (in->a.temp && ir_temp_id(in->a.temp) < ntemps &&
            ir_temp_id(in->a.temp) != did)
          if (add_interference(adj, ra, pinned, did, ir_temp_id(in->a.temp)) !=
              0)
            failed = 1;
        if (in->b.temp && ir_temp_id(in->b.temp) < ntemps &&
            ir_temp_id(in->b.temp) != did)
          if (add_interference(adj, ra, pinned, did, ir_temp_id(in->b.temp)) !=
              0)
            failed = 1;
        if (in->op == IR_CALL) {
          if (in->indirect && in->callee_val.temp &&
              ir_temp_id(in->callee_val.temp) < ntemps &&
              ir_temp_id(in->callee_val.temp) != did)
            if (add_interference(adj, ra, pinned, did,
                                 ir_temp_id(in->callee_val.temp)) != 0)
              failed = 1;
          for (size_t ai = 0; ai < in->nargs; ai++)
            if (in->args[ai].temp && ir_temp_id(in->args[ai].temp) < ntemps &&
                ir_temp_id(in->args[ai].temp) != did)
              if (add_interference(adj, ra, pinned, did,
                                   ir_temp_id(in->args[ai].temp)) != 0)
                failed = 1;
        }
      }
      if (did != (size_t)-1)
        bits_clear(live, did);
      /* Add remaining uses without the add_use def-masking shortcut. */
      {
        IrValue vals[2];
        vals[0] = in->a;
        vals[1] = in->b;
        for (int vi = 0; vi < 2; vi++)
          if (vals[vi].temp && ir_temp_id(vals[vi].temp) < ntemps)
            bits_set(live, ir_temp_id(vals[vi].temp));
        if (in->op == IR_CALL) {
          if (in->indirect && in->callee_val.temp &&
              ir_temp_id(in->callee_val.temp) < ntemps)
            bits_set(live, ir_temp_id(in->callee_val.temp));
          for (size_t ai = 0; ai < in->nargs; ai++)
            if (in->args[ai].temp && ir_temp_id(in->args[ai].temp) < ntemps)
              bits_set(live, ir_temp_id(in->args[ai].temp));
        }
      }
    }
  }
  if (failed) {
    free(insts);
    free(live);
    sets_free(adj, ntemps);
    return -1;
  }
  free(insts);
  free(live);
  *adj_out = adj;
  return 0;
}

static size_t uf_find(size_t *parent, size_t x) {
  size_t root = x;
  while (parent[root] != root)
    root = parent[root];
  while (parent[x] != x) {
    size_t next = parent[x];
    parent[x] = root;
    x = next;
  }
  return root;
}

static int groups_interfere(size_t *parent, const size_t *head,
                            const size_t *next_member, const IdxSet *adj,
                            size_t a, size_t b) {
  for (size_t m = head[a]; m != (size_t)-1; m = next_member[m]) {
    const IdxSet *neighbors = &adj[m];
    for (size_t k = 0; k < neighbors->count; k++)
      if (uf_find(parent, neighbors->items[k]) == b)
        return 1;
  }
  return 0;
}

static int try_coalesce(IrFunction *f, RegAllocResult *ra,
                        const unsigned char *pinned, const IdxSet *adj,
                        size_t *parent, size_t *size, size_t *head,
                        size_t *tail, size_t *next_member) {
  for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
    for (IrInst *in = b->first; in; in = ir_inst_successor(in)) {
      size_t d, s, rd, rs;
      if (in->op != IR_COPY || !in->dest.temp || !in->a.temp)
        continue;
      d = ir_temp_id(in->dest.temp);
      s = ir_temp_id(in->a.temp);
      if (d >= ra->ntemps || s >= ra->ntemps || d == s)
        continue;
      if (pinned[d] || pinned[s] || ra->classes[d] >= 4 ||
          ra->classes[d] != ra->classes[s])
        continue;
      rd = uf_find(parent, d);
      rs = uf_find(parent, s);
      if (rd == rs)
        continue;
      if (groups_interfere(parent, head, next_member, adj, rd, rs) ||
          groups_interfere(parent, head, next_member, adj, rs, rd))
        continue;
      if (size[rd] < size[rs]) {
        size_t tmp = rd;
        rd = rs;
        rs = tmp;
      }
      parent[rs] = rd;
      size[rd] += size[rs];
      if (head[rd] == (size_t)-1) {
        head[rd] = head[rs];
        tail[rd] = tail[rs];
      } else if (head[rs] != (size_t)-1) {
        next_member[tail[rd]] = head[rs];
        tail[rd] = tail[rs];
      }
      ra->coalesced++;
    }
  }
  return 0;
}

static int color_roots(RegAllocResult *ra, size_t max_regs,
                       const unsigned char *pinned, const IdxSet *adj,
                       const size_t *parent, const size_t *head,
                       const size_t *next_member) {
  size_t ntemps = ra->ntemps;
  size_t *assigned = qcc_calloc_array(ntemps ? ntemps : 1, sizeof(*assigned));
  size_t *mark = qcc_calloc_array(ntemps + 1, sizeof(*mark));
  size_t next_color[4] = {0, 0, 0, 0};
  size_t stamp = 0;
  if (!assigned || !mark) {
    free(assigned);
    free(mark);
    return -1;
  }
  for (size_t i = 0; i < ntemps; i++)
    assigned[i] = REGALLOC_NO_COLOR;
  /* Pinned temporaries get unique colors and their colors remain reserved. */
  for (size_t i = 0; i < ntemps; i++) {
    size_t cls;
    if (!pinned[i] || ra->classes[i] >= 4)
      continue;
    cls = ra->classes[i];
    if (max_regs && next_color[cls] >= max_regs) {
      ra->spills++;
      continue;
    }
    ra->colors[i] = next_color[cls]++;
    assigned[i] = ra->colors[i];
  }
  size_t palette_start[4];
  for (int c = 0; c < 4; c++)
    palette_start[c] = next_color[c];
  for (size_t root = 0; root < ntemps; root++) {
    size_t cls;
    if (pinned[root] || ra->classes[root] >= 4 || parent[root] != root)
      continue;
    cls = ra->classes[root];
    stamp++;
    for (size_t m = head[root]; m != (size_t)-1; m = next_member[m]) {
      const IdxSet *neighbors = &adj[m];
      for (size_t k = 0; k < neighbors->count; k++) {
        size_t nr = uf_find((size_t *)parent, neighbors->items[k]);
        size_t nc = assigned[nr];
        if (nc != REGALLOC_NO_COLOR && nc <= ntemps)
          mark[nc] = stamp;
      }
    }
    {
      size_t limit = max_regs ? max_regs : ntemps;
      size_t color = palette_start[cls];
      while (color < limit && mark[color] == stamp)
        color++;
      if (color >= limit) {
        for (size_t m = head[root]; m != (size_t)-1; m = next_member[m]) {
          ra->colors[m] = REGALLOC_NO_COLOR;
          ra->spills++;
        }
        continue;
      }
      assigned[root] = color;
      for (size_t m = head[root]; m != (size_t)-1; m = next_member[m])
        ra->colors[m] = color;
      if (color + 1 > next_color[cls])
        next_color[cls] = color + 1;
    }
  }
  for (int c = 0; c < 4; c++)
    ra->color_count[c] = next_color[c];
  free(assigned);
  free(mark);
  return 0;
}

static int fallback_result(const IrFunction *f, RegAllocResult **out) {
  RegAllocResult *ra;
  size_t ntemps = ir_temp_id_limit(f);
  ra = result_new(ntemps);
  if (!ra)
    return -1;
  fill_types(f, ra);
  for (size_t i = 0; i < ntemps; i++)
    ra->roots[i] = i;
  *out = ra;
  return 0;
}

int regalloc_compute(const IrFunction *f, size_t max_regs,
                     RegAllocResult **out) {
  Cfg *cfg = NULL;
  RegAllocResult *ra = NULL;
  unsigned char *pinned = NULL;
  uint64_t *use = NULL, *def = NULL, *live_in = NULL, *live_out = NULL;
  IdxSet *adj = NULL;
  size_t *parent = NULL, *ufsize = NULL, *head = NULL, *tail = NULL;
  size_t *next_member = NULL;
  size_t ntemps;
  int rc = -1;
  if (!f || !out)
    return -1;
  *out = NULL;
  ntemps = ir_temp_id_limit(f);
  ra = result_new(ntemps);
  if (!ra)
    return -1;
  fill_types(f, ra);
  if (!ntemps || !f->first) {
    *out = ra;
    return 0;
  }
  if (cfg_create((IrFunction *)f, &cfg) != 0)
    goto fallback;
  {
    size_t words = (ntemps + 63) / 64;
    size_t cells = 0, bytes = 0, total = 0;
    if (qcc_size_mul(cfg->count, words, &cells) != 0 ||
        qcc_size_mul(cells, sizeof(uint64_t), &bytes) != 0 ||
        qcc_size_mul(bytes, 4, &total) != 0 || total > RA_MAX_BITSET_BYTES) {
      cfg_destroy(cfg);
      cfg = NULL;
      goto fallback;
    }
  }
  pinned = qcc_calloc_array(ntemps, sizeof(*pinned));
  if (!pinned)
    goto cleanup;
  fill_pinned(f, ra, pinned);
  if (build_use_def(cfg, ntemps, &use, &def) != 0)
    goto cleanup;
  if (compute_liveness(cfg, ntemps, use, def, &live_in, &live_out) != 0)
    goto cleanup;
  if (build_interference(cfg, ra, live_out, use, def, pinned, &adj) != 0)
    goto cleanup;
  parent = qcc_calloc_array(ntemps, sizeof(*parent));
  ufsize = qcc_calloc_array(ntemps, sizeof(*ufsize));
  head = qcc_calloc_array(ntemps, sizeof(*head));
  tail = qcc_calloc_array(ntemps, sizeof(*tail));
  next_member = qcc_calloc_array(ntemps, sizeof(*next_member));
  if (!parent || !ufsize || !head || !tail || !next_member)
    goto cleanup;
  for (size_t i = 0; i < ntemps; i++) {
    parent[i] = i;
    ufsize[i] = 1;
    head[i] = i;
    tail[i] = i;
    next_member[i] = (size_t)-1;
  }
  try_coalesce((IrFunction *)f, ra, pinned, adj, parent, ufsize, head, tail,
               next_member);
  for (size_t i = 0; i < ntemps; i++)
    ra->roots[i] = uf_find(parent, i);
  if (color_roots(ra, max_regs, pinned, adj, parent, head, next_member) != 0)
    goto cleanup;
  rc = 0;
  goto cleanup;
fallback:
  free(ra);
  ra = NULL;
  rc = fallback_result(f, &ra);
cleanup:
  sets_free(adj, ntemps);
  free(pinned);
  free(use);
  free(def);
  free(live_in);
  free(live_out);
  free(parent);
  free(ufsize);
  free(head);
  free(tail);
  free(next_member);
  if (cfg)
    cfg_destroy(cfg);
  if (rc == 0 && ra)
    *out = ra;
  else
    regalloc_free(ra);
  return rc;
}

struct RegAllocPlacement {
  size_t count;
  IrFunction **functions;
  RegAllocResult **results;
};

void regalloc_placement_free(RegAllocPlacement *placement) {
  if (!placement)
    return;
  for (size_t i = 0; i < placement->count; i++)
    regalloc_free(placement->results[i]);
  free(placement->functions);
  free(placement->results);
  free(placement);
}

const RegAllocResult *regalloc_placement_for(const RegAllocPlacement *placement,
                                             const IrFunction *function) {
  if (!placement || !function)
    return NULL;
  for (size_t i = 0; i < placement->count; i++)
    if (placement->functions[i] == function)
      return placement->results[i];
  return NULL;
}

int regalloc_finalize(IrModule *module, RegAllocPlacement **out) {
  RegAllocPlacement *placement;
  size_t count = 0;

  if (!module || !out)
    return -1;
  *out = NULL;
  for (IrFunction *f = module->first; f; f = ir_func_successor(f))
    count++;
  placement = qcc_calloc_array(1, sizeof(*placement));
  if (!placement)
    return -1;
  placement->functions =
      qcc_calloc_array(count ? count : 1, sizeof(*placement->functions));
  placement->results =
      qcc_calloc_array(count ? count : 1, sizeof(*placement->results));
  if (!placement->functions || !placement->results) {
    regalloc_placement_free(placement);
    return -1;
  }
  for (IrFunction *f = module->first; f; f = ir_func_successor(f)) {
    RegAllocResult *ra = NULL;
    if (regalloc_compute(f, 0, &ra) != 0 || !ra) {
      regalloc_free(ra);
      regalloc_placement_free(placement);
      return -1;
    }
    for (IrBlock *b = f->first; b; b = ir_block_successor(b)) {
      IrInst *in = b->first;
      while (in) {
        IrInst *next = ir_inst_successor(in);
        if (in->op == IR_COPY && in->dest.temp && in->a.temp &&
            ir_temp_type(in->dest.temp) == ir_temp_type(in->a.temp)) {
          size_t d = ir_temp_id(in->dest.temp);
          size_t s = ir_temp_id(in->a.temp);
          if (d < ra->ntemps && s < ra->ntemps && d != s &&
              ra->roots[d] == ra->roots[s]) {
            IrValue src = {ir_temp_type(in->a.temp), in->a.temp, 0, NULL};
            if (ir_replace_uses(f, in->dest.temp, src) != 0 ||
                ir_erase_inst(b, in) != 0) {
              regalloc_free(ra);
              regalloc_placement_free(placement);
              return -1;
            }
          }
        }
        in = next;
      }
    }
    placement->functions[placement->count] = f;
    placement->results[placement->count] = ra;
    placement->count++;
  }
  *out = placement;
  return 0;
}
