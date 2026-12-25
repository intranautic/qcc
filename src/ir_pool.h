#ifndef QCC_IR_POOL_H
#define QCC_IR_POOL_H

#include <stddef.h>
#include <stdint.h>

typedef struct IrPool IrPool;

/* Start with a null pool. Use the same sizeof(T) throughout its lifetime.
 * Objects are zeroed and stay at the same address until removed or freed. */
void *ir_pool_add(IrPool **p, size_t size, uint32_t *handle);
void *ir_pool_get(const IrPool *p, uint32_t handle);
void ir_pool_remove(IrPool *p, uint32_t handle);
void ir_pool_free(IrPool *p);

/* Dense storage order: removal moves the last entry into the hole. */
size_t ir_pool_count(const IrPool *p);
void *ir_pool_at(const IrPool *p, size_t index);

/* Snapshot construction: restore distinct nonzero IDs in any order.
 * Reserve raises the ID limit without allocating objects; returns 1 on success. */
void *ir_pool_restore(IrPool **p, size_t size, uint32_t handle);
uint32_t ir_pool_limit(const IrPool *p);
int ir_pool_reserve_ids(IrPool **p, size_t size, uint32_t high);

#endif
