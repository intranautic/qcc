#include "qcc/alloc.h"

#include <stdlib.h>

#define QCC_SIZE_MAX ((size_t)-1)

int qcc_size_mul(size_t count, size_t size, size_t *out) {
  if (!out)
    return -1;
  if (count != 0 && size > QCC_SIZE_MAX / count)
    return -1;
  *out = count * size;
  return 0;
}

int qcc_size_add(size_t a, size_t b, size_t *out) {
  if (!out)
    return -1;
  if (b > QCC_SIZE_MAX - a)
    return -1;
  *out = a + b;
  return 0;
}

void *qcc_malloc_array(size_t count, size_t size) {
  size_t bytes;
  if (qcc_size_mul(count, size, &bytes) != 0)
    return NULL;
  return malloc(bytes ? bytes : 1);
}

void *qcc_calloc_array(size_t count, size_t size) {
  size_t bytes;
  if (qcc_size_mul(count, size, &bytes) != 0)
    return NULL;
  return calloc(bytes ? bytes : 1, 1);
}

void *qcc_realloc_array(void *ptr, size_t count, size_t size) {
  size_t bytes;
  if (qcc_size_mul(count, size, &bytes) != 0)
    return NULL;
  return realloc(ptr, bytes ? bytes : 1);
}
