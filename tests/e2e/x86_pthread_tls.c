#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>

_Thread_local int tls_value = 7;
__thread int gcc_tls = 1;
static _Thread_local int static_tls = 2;

static atomic_int total;
static atomic_long lsum;
static atomic_uint bits;
static atomic_uint andbits;
static atomic_int slots[4];
static atomic_flag spin = ATOMIC_FLAG_INIT;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int mutex_count;
static int spin_count;

static void *worker(void *arg) {
  int id = *(int *)arg;
  static _Thread_local int local_tls = 100;
  tls_value = id + 10;
  gcc_tls += id + 1;
  static_tls *= id + 1;
  local_tls += id;
  for (int i = 0; i < 200; i++) {
    atomic_fetch_add_explicit(&total, 1, memory_order_relaxed);
    atomic_fetch_sub(&lsum, 1L);
    atomic_fetch_or(&bits, 1u << id);
    atomic_fetch_and(&andbits, ~(1u << id));
    atomic_fetch_add(&slots[id], 1);
    pthread_mutex_lock(&lock);
    mutex_count++;
    pthread_mutex_unlock(&lock);
    while (atomic_flag_test_and_set_explicit(&spin, memory_order_acquire))
      ;
    spin_count++;
    atomic_flag_clear_explicit(&spin, memory_order_release);
    atomic_thread_fence(memory_order_seq_cst);
  }
  return (void *)(long)(tls_value + gcc_tls + static_tls + local_tls +
                        atomic_load(&slots[id]));
}

int main(void) {
  pthread_t threads[4];
  int ids[4] = {0, 1, 2, 3};
  long joined = 0;
  atomic_init(&total, 0);
  atomic_init(&lsum, 0);
  atomic_init(&bits, 0);
  atomic_init(&andbits, 0xffffffffu);
  for (int i = 0; i < 4; i++)
    atomic_init(&slots[i], 0);
  for (int i = 0; i < 4; i++) {
    if (pthread_create(&threads[i], 0, worker, &ids[i]) != 0)
      return 1;
  }
  for (int i = 0; i < 4; i++) {
    void *ret = 0;
    if (pthread_join(threads[i], &ret) != 0)
      return 2;
    joined += (long)ret;
  }
  int expected = 800;
  int cas_ok = atomic_compare_exchange_strong(&total, &expected, 900);
  int slot_sum = 0;
  for (int i = 0; i < 4; i++)
    slot_sum += atomic_load(&slots[i]);
  printf("%d %ld %u %u %d %d\n", atomic_load(&total),
         atomic_load(&lsum), atomic_load(&bits), atomic_load(&andbits),
         mutex_count, spin_count);
  printf("%ld %d %d %d %d %d %d\n", joined, cas_ok, expected, slot_sum,
         tls_value, gcc_tls, static_tls);
  return 0;
}
