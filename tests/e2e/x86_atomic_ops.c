#include <stdatomic.h>
#include <stdio.h>

int main(void) {
  atomic_int ai;
  atomic_init(&ai, 10);
  int a1 = atomic_fetch_add(&ai, 5);
  int a2 = atomic_fetch_sub_explicit(&ai, 3, memory_order_relaxed);
  int a3 = atomic_exchange_explicit(&ai, 20, memory_order_acq_rel);
  int a4 = atomic_load_explicit(&ai, memory_order_acquire);
  int expected = 20;
  int c1 = atomic_compare_exchange_strong(&ai, &expected, 30);
  int expected2 = 20;
  int c2 = atomic_compare_exchange_strong_explicit(&ai, &expected2, 40,
    memory_order_seq_cst, memory_order_acquire);
  int expected3 = 30;
  int c3 = atomic_compare_exchange_weak_explicit(&ai, &expected3, 50,
    memory_order_acq_rel, memory_order_relaxed);
  atomic_store_explicit(&ai, 7, memory_order_release);
  int a5 = atomic_load(&ai);

  _Atomic int direct = 10;
  int p1 = direct++;
  int p2 = ++direct;
  int p3 = direct--;
  int p4 = --direct;
  direct += 5;
  direct -= 2;
  direct *= 3;
  direct /= 4;
  direct %= 7;
  direct <<= 2;
  direct >>= 1;
  direct |= 8;
  direct &= 13;
  direct ^= 6;
  int direct_final = direct;

  atomic_uchar uc;
  atomic_init(&uc, 250);
  int uc_old = atomic_fetch_add(&uc, 10);
  int uc_new = atomic_load(&uc);

  atomic_schar sc;
  atomic_init(&sc, -50);
  int sc_old = atomic_fetch_sub(&sc, 20);
  int sc_new = atomic_load(&sc);

  atomic_ushort us;
  atomic_init(&us, 60000);
  int us_old = atomic_fetch_add(&us, 1000);
  int us_new = atomic_fetch_sub(&us, 100);

  atomic_long al;
  atomic_init(&al, 9000000000L);
  long al_old = atomic_fetch_add(&al, 1000000000L);
  long al_new = atomic_load(&al);

  atomic_ulong aul;
  atomic_init(&aul, 0);
  unsigned long u1 = atomic_fetch_or(&aul, 0xf0UL);
  unsigned long u2 = atomic_fetch_and(&aul, 0x3fUL);
  unsigned long u3 = atomic_fetch_xor(&aul, 0x0fUL);
  unsigned long u4 = atomic_load(&aul);

  atomic_bool ab;
  atomic_init(&ab, 0);
  int b1 = atomic_exchange(&ab, 1);
  int b2 = atomic_load(&ab);

  atomic_flag flag = ATOMIC_FLAG_INIT;
  int f1 = atomic_flag_test_and_set(&flag);
  int f2 = atomic_flag_test_and_set_explicit(&flag, memory_order_acquire);
  atomic_flag_clear_explicit(&flag, memory_order_release);
  int f3 = atomic_flag_test_and_set(&flag);
  atomic_flag_clear(&flag);
  atomic_thread_fence(memory_order_seq_cst);
  atomic_signal_fence(memory_order_seq_cst);

  _Atomic(int) alternate = 41;
  alternate++;
  int alt_old = atomic_fetch_add(&alternate, 4);
  int alt_new = atomic_load(&alternate);

  atomic_int slots[2];
  atomic_init(&slots[0], 4);
  atomic_init(&slots[1], 8);
  int slot_old = slots[0]++;
  slots[1] += 5;

  printf("%d %d %d %d\n", a1, a2, a3, a4);
  printf("%d %d %d %d %d\n", c1, expected, c2, expected2, c3);
  printf("%d %d %d %d %d\n", a5, expected3, p1, p2, p3);
  printf("%d %d %d %d %d\n", p4, direct_final, uc_old, uc_new, sc_old);
  printf("%d %d %d %ld %ld %ld\n", sc_new, us_old, us_new, al_old,
         al_new, (long)u1);
  printf("%lu %lu %lu %d %d %d %d %d\n", u2, u3, u4, b1, b2, f1, f2, f3);
  printf("%d %d %d %d %d\n", slot_old, atomic_load(&slots[0]),
         atomic_load(&slots[1]), atomic_is_lock_free(&ai),
         atomic_is_lock_free(&al));
  printf("%d %d %d\n", alt_old, alt_new, alternate);
  return 0;
}
