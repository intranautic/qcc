#include "../src/ir_pool.h"

#include <assert.h>
#include <string.h>

static void test_growth_and_recycling(void) {
  IrPool *p = NULL;
  uint32_t h;
  unsigned char *first = NULL;
  const unsigned char zero[13] = {0};
  assert(!ir_pool_count(p) && !ir_pool_limit(p));
  assert(!ir_pool_at(p, 0) && !ir_pool_get(p, 1));
  ir_pool_remove(p, 1);
  ir_pool_free(p);

  for (uint32_t i = 1; i <= 5000; i++) {
    unsigned char *item = ir_pool_add(&p, sizeof zero, &h);
    assert(item && h == i && !memcmp(item, zero, sizeof zero));
    if (i == 1)
      first = item;
    memset(item, 42, sizeof zero);
  }
  assert(ir_pool_get(p, 1) == first && first[12] == 42);
  assert(!ir_pool_get(p, 0) && !ir_pool_get(p, 5001));
  void *hole = ir_pool_get(p, 2);
  ir_pool_remove(p, 2);
  ir_pool_remove(p, 2);
  assert(ir_pool_count(p) == 4999 && !ir_pool_at(p, 4999));
  assert(ir_pool_at(p, 1) == ir_pool_get(p, 5000));
  assert(!ir_pool_restore(&p, sizeof zero, 2));
  assert(ir_pool_add(&p, sizeof zero, &h) == hole);
  assert(h == 5001 && !ir_pool_get(p, 2) && !memcmp(hole, zero, sizeof zero));
  for (uint32_t i = 1; i <= 5001; i++)
    ir_pool_remove(p, i);
  assert(!ir_pool_count(p) && ir_pool_limit(p) == 5001);
  ir_pool_free(p);
}

static void test_snapshot(void) {
  IrPool *p = NULL;
  uint32_t h;
  assert(ir_pool_reserve_ids(&p, sizeof(int), 100));
  int *a = ir_pool_restore(&p, sizeof(int), 77);
  int *b = ir_pool_restore(&p, sizeof(int), 3);
  assert(a && b && a != b && !*a && !*b);
  assert(!ir_pool_restore(&p, sizeof(int), 77));
  assert(ir_pool_get(p, 77) == a && ir_pool_get(p, 3) == b);
  assert(ir_pool_reserve_ids(&p, sizeof(int), 5));
  assert(ir_pool_limit(p) == 100 && ir_pool_count(p) == 2);
  assert(ir_pool_add(&p, sizeof(int), &h) && h == 101);
  assert(ir_pool_restore(&p, sizeof(int), UINT32_MAX - 1));
  assert(ir_pool_add(&p, sizeof(int), &h) && h == UINT32_MAX);
  ir_pool_remove(p, h);
  assert(!ir_pool_add(&p, sizeof(int), &h));
  assert(ir_pool_limit(p) == UINT32_MAX && ir_pool_get(p, 77) == a);
  ir_pool_free(p);
}

static void test_invalid_sizes(void) {
  IrPool *p = NULL;
  uint32_t h;
  assert(!ir_pool_add(&p, 0, &h));
  assert(!ir_pool_add(&p, SIZE_MAX, &h));
  assert(!ir_pool_restore(&p, 1, 0));
  assert(ir_pool_add(&p, 1, &h) && h == 1);
  assert(!ir_pool_add(&p, 2, &h));
  assert(!ir_pool_reserve_ids(&p, 2, 50));
  assert(ir_pool_count(p) == 1 && ir_pool_limit(p) == 1);
  ir_pool_free(p);
}

int main(void) {
  test_growth_and_recycling();
  test_snapshot();
  test_invalid_sizes();
  return 0;
}
