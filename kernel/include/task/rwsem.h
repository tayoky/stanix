#ifndef KERNEL_RWSEM_H
#define KERNEL_RWSEM_H

#include <kernel/spinlock.h>
#include <kernel/scheduler.h>
#include <kernel/assert.h>
#include <kernel/attributes.h>
#include <kernel/sleep.h>

/**
 * @brief represent a read-write lock
 * @note you can acqurie another write/read inside a write but not a write inside a read
 */
typedef struct rwsem {
	spinlock_t lock;
	sleep_queue_t writer_queue;
	sleep_queue_t reader_queue;
	size_t waiting_writers_count ATTR_GUARDED_BY(&lock);
	size_t readers_count ATTR_GUARDED_BY(&lock);
	size_t lock_depth ATTR_GUARDED_BY(&lock);
	task_t *writer_active ATTR_GUARDED_BY(&lock);
} ATTR_REENTRANT_CAPABILITY ATTR_CAPABILITY("rwsem") rwsem_t;

void rwsem_init(rwsem_t *rwsem);
static inline void rwsem_destroy(rwsem_t *rwsem) {
	(void)rwsem;
}
int rwsem_acquire_read(rwsem_t *rwsem) ATTR_ACQUIRE_SHARED(rwsem);
int rwsem_release_read(rwsem_t *rwsem) ATTR_RELEASE_SHARED(rwsem);
int rwsem_acquire_write(rwsem_t *rwsem) ATTR_ACQUIRE(rwsem);
int rwsem_release_write(rwsem_t *rwsem) ATTR_RELEASE(rwsem);

#define rwsem_assert_write_acquired(rwsem) kassert((rwsem)->writer_active == get_current_task() && "rwsem acquired for write")

#endif
