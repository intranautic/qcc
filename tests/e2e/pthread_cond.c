#include <pthread.h>
#include <stdio.h>

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int ready;
static int value;

static void *consumer(void *arg) {
  (void)arg;
  pthread_mutex_lock(&mutex);
  while (!ready)
    pthread_cond_wait(&cond, &mutex);
  int seen = value;
  pthread_mutex_unlock(&mutex);
  return (void *)(long)seen;
}

int main(void) {
  pthread_t thread;
  void *ret = 0;
  pthread_mutex_t dynamic;
  if (pthread_mutex_init(&dynamic, 0) != 0)
    return 1;
  pthread_mutex_lock(&dynamic);
  pthread_mutex_unlock(&dynamic);
  pthread_mutex_destroy(&dynamic);
  if (pthread_create(&thread, 0, consumer, 0) != 0)
    return 2;
  pthread_mutex_lock(&mutex);
  value = 123;
  ready = 1;
  pthread_cond_signal(&cond);
  pthread_mutex_unlock(&mutex);
  pthread_join(thread, &ret);
  printf("%ld %d\n", (long)ret, ready);
  return 0;
}
