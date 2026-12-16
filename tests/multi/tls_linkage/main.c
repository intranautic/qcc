#include <pthread.h>
#include <stdio.h>
#include "shared.h"

static _Thread_local int hidden_tls = 100;

static void *worker(void *arg) {
  int id = *(int *)arg;
  shared_tls += id;
  hidden_tls += id;
  return (void *)(long)(bump_tls(id) + hidden_tls);
}

int main(void) {
  pthread_t threads[2];
  int ids[2] = {2, 3};
  long sum = 0;
  for (int i = 0; i < 2; i++)
    pthread_create(&threads[i], 0, worker, &ids[i]);
  for (int i = 0; i < 2; i++) {
    void *ret = 0;
    pthread_join(threads[i], &ret);
    sum += (long)ret;
  }
  printf("%d %d %d %ld\n", shared_tls, hidden_tls, read_tls(), sum);
  return 0;
}
