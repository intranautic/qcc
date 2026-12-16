#ifndef QCC_ALLOC_H_
#define QCC_ALLOC_H_

#include <stddef.h>

/* Checked array allocations: return non-NULL zeroed/uninitialized storage and
 * report overflow or allocation failure as -1/NULL without invoking UB. */
int qcc_size_mul(size_t count, size_t size, size_t *out);
int qcc_size_add(size_t a, size_t b, size_t *out);
void *qcc_malloc_array(size_t count, size_t size);
void *qcc_calloc_array(size_t count, size_t size);
void *qcc_realloc_array(void *ptr, size_t count, size_t size);

#endif /* QCC_ALLOC_H_ */
