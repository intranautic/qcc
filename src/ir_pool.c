#include "ir_pool.h"

#include <stdlib.h>
#include <string.h>

enum { PAGE_SIZE = 64, ID_BITS = 6, FANOUT = 1 << ID_BITS };

typedef struct Slot Slot;
struct Slot {
  void *object;
  union {
    size_t index;
    Slot *next;
  } u;
};

typedef struct Page Page;
struct Page {
  Page *next;
  Slot slots[PAGE_SIZE];
};

/* Sparse radix tree: even a snapshot near UINT32_MAX needs only the
 * paths for its live IDs. A removed ID retains a tombstone. */
typedef union IdNode IdNode;
union IdNode {
  IdNode *child[FANOUT];
  Slot *slot[FANOUT];
};
static Slot removed;

struct IrPool {
  size_t size, count, capacity;
  uint32_t high;
  unsigned shift;
  IdNode *root;
  Page *pages;
  Slot *vacant;
  Slot **live;
};

static Slot **lookup(const IrPool *p, uint32_t handle) {
  if (!p || !handle || handle > p->high)
    return NULL;
  uint32_t key = handle - 1;
  if ((key >> p->shift) >= FANOUT)
    return NULL;
  IdNode *node = p->root;
  for (unsigned s = p->shift; node && s; s -= ID_BITS)
    node = node->child[(key >> s) & (FANOUT - 1)];
  return node ? &node->slot[key & (FANOUT - 1)] : NULL;
}

static Slot **ensure_entry(IrPool *p, uint32_t handle) {
  uint32_t key = handle - 1;
  while ((key >> p->shift) >= FANOUT) {
    IdNode *root = calloc(1, sizeof *root);
    if (!root)
      return NULL;
    root->child[0] = p->root;
    p->root = root;
    p->shift += ID_BITS;
  }
  IdNode **link = &p->root;
  for (unsigned s = p->shift;; s -= ID_BITS) {
    if (!*link && !(*link = calloc(1, sizeof **link)))
      return NULL;
    if (!s)
      return &(*link)->slot[key & (FANOUT - 1)];
    link = &(*link)->child[(key >> s) & (FANOUT - 1)];
  }
}

static int grow(IrPool *p) {
  if (p->count == p->capacity) {
    if (p->capacity > SIZE_MAX / sizeof *p->live / 2)
      return 0;
    size_t cap = p->capacity ? p->capacity * 2 : PAGE_SIZE;
    Slot **live = realloc(p->live, cap * sizeof *live);
    if (!live)
      return 0;
    p->live = live;
    p->capacity = cap;
  }

  Page *page = malloc(sizeof *page);
  if (!page)
    return 0;
  unsigned char *data = malloc(PAGE_SIZE * p->size);
  if (!data) {
    free(page);
    return 0;
  }
  page->next = p->pages;
  p->pages = page;
  for (size_t i = PAGE_SIZE; i-- > 0;) {
    Slot *slot = &page->slots[i];
    slot->object = data + i * p->size;
    slot->u.next = p->vacant;
    p->vacant = slot;
  }
  return 1;
}

int ir_pool_reserve_ids(IrPool **p, size_t size, uint32_t high) {
  if (!p || !size || size > SIZE_MAX / PAGE_SIZE)
    return 0;
  if (!*p) {
    *p = calloc(1, sizeof **p);
    if (!*p)
      return 0;
    (*p)->size = size;
  }
  if ((*p)->size != size)
    return 0;
  if (high > (*p)->high)
    (*p)->high = high;
  return 1;
}

void *ir_pool_restore(IrPool **p, size_t size, uint32_t handle) {
  if (!handle || !ir_pool_reserve_ids(p, size, 0))
    return NULL;
  IrPool *pool = *p;
  Slot **entry = ensure_entry(pool, handle);
  if (!entry || *entry || (!pool->vacant && !grow(pool)))
    return NULL;
  Slot *slot = pool->vacant;
  pool->vacant = slot->u.next;
  slot->u.index = pool->count;
  pool->live[pool->count++] = slot;
  *entry = slot;
  if (handle > pool->high)
    pool->high = handle;
  return memset(slot->object, 0, size);
}

void *ir_pool_add(IrPool **p, size_t size, uint32_t *handle) {
  if (!p || !handle)
    return NULL;
  *handle = 0;
  uint32_t high = ir_pool_limit(*p);
  if (high == UINT32_MAX)
    return NULL;
  void *object = ir_pool_restore(p, size, high + 1);
  if (object)
    *handle = high + 1;
  return object;
}

void *ir_pool_get(const IrPool *p, uint32_t handle) {
  Slot **entry = lookup(p, handle);
  return entry && *entry && *entry != &removed ? (*entry)->object : NULL;
}

void ir_pool_remove(IrPool *p, uint32_t handle) {
  Slot **entry = lookup(p, handle);
  if (!entry || !*entry || *entry == &removed)
    return;
  Slot *slot = *entry;
  *entry = &removed;
  Slot *last = p->live[--p->count];
  p->live[slot->u.index] = last;
  last->u.index = slot->u.index;
  slot->u.next = p->vacant;
  p->vacant = slot;
}

size_t ir_pool_count(const IrPool *p) {
  return p ? p->count : 0;
}

void *ir_pool_at(const IrPool *p, size_t index) {
  return p && index < p->count ? p->live[index]->object : NULL;
}

uint32_t ir_pool_limit(const IrPool *p) {
  return p ? p->high : 0;
}

static void free_ids(IdNode *node, unsigned shift) {
  if (!node)
    return;
  if (shift)
    for (size_t i = 0; i < FANOUT; i++)
      free_ids(node->child[i], shift - ID_BITS);
  free(node);
}

void ir_pool_free(IrPool *p) {
  if (!p)
    return;
  while (p->pages) {
    Page *page = p->pages;
    p->pages = page->next;
    free(page->slots[0].object);
    free(page);
  }
  free_ids(p->root, p->shift);
  free(p->live);
  free(p);
}
