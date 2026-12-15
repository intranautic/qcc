#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <wchar.h>
struct S { char c; int x; double y; };
static const wchar_t blocks[] = L"\u2580\u2584\u2588";
int main(void) {
  atomic_int a;
  int expected = 4;
  atomic_init(&a, 4);
  int ok = atomic_compare_exchange_weak_explicit(&a, &expected, 9,
    memory_order_acq_rel, memory_order_acquire);
  int wrong = atomic_compare_exchange_strong_explicit(&a, &expected, 12,
    memory_order_seq_cst, memory_order_relaxed);
  int old = atomic_fetch_add_explicit(&a, 2, memory_order_relaxed);
  int val = atomic_load_explicit(&a, memory_order_acquire);
  printf("%d %d %d %d %d %lu %lu %lu %d %u %u %u\n",
    ok, wrong, expected, old, val,
    (unsigned long)offsetof(struct S, x),
    (unsigned long)offsetof(struct S, y),
    (unsigned long)(sizeof blocks / sizeof blocks[0]),
    (int)blocks[0], (unsigned)blocks[1], (unsigned)blocks[2],
    atomic_is_lock_free(&a));
  return 0;
}
