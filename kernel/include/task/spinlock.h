#ifndef KERNEL_SPINLOCK_H
#define KERNEL_SPINLOCK_H

// deadlock detection only work on non SMP

#include <kernel/config.h>
#ifdef ENABLE_SPINLOCK_DEBUG
#include <kernel/macro.h>
#include <kernel/panic.h>
#include <kernel/print.h>
#endif
#include <kernel/asm.h>
#include <kernel/assert.h>
#include <kernel/attributes.h>
#include <stdatomic.h>

typedef struct spinlock {
#ifdef ENABLE_SPINLOCK_DEBUG
	ATOMIC(const char *) lock;
#else
	atomic_flag lock;
#endif
} ATTR_CAPABILITY("spinlock") spinlock_t;

void preempt_enable(void);
void preempt_disable(void);
	
#ifdef ENABLE_SPINLOCK_DEBUG
static inline void __spinlock_raw_acquire(spinlock_t *lock, const char *line) ATTR_ACQUIRE(lock) {
	const char *owner = NULL;
	if (!atomic_compare_exchange_strong_explicit(&lock->lock, &owner, line, memory_order_acquire, memory_order_relaxed)) {
		kdebugf("deadlock on %s, lock acquired at %s\n", line, owner);
		panic("deadlock", NULL);
	}
}

static inline void __spinlock_acquire(spinlock_t *lock, const char *line) ATTR_ACQUIRE(lock) {
	preempt_disable();
    __spinlock_raw_acquire(lock, line);
}

static inline int __spinlock_acquire_irq(spinlock_t *lock, const char *line) ATTR_ACQUIRE(lock) {
	int irq_save = arch_save_and_disable_interrupt();
    __spinlock_raw_acquire(lock, line);
	return irq_save;
}

#define spinlock_raw_acquire(lock) __spinlock_raw_acquire(lock, __FILE__ ":" STRINGIFY(__LINE__))
#define spinlock_acquire(lock) __spinlock_acquire(lock, __FILE__ ":" STRINGIFY(__LINE__))
#define spinlock_acquire_irq(lock) __spinlock_acquire_irq(lock, __FILE__ ":" STRINGIFY(__LINE__))

static inline void spinlock_raw_release(spinlock_t *lock) ATTR_RELEASE(lock) {
	atomic_store_explicit(&lock->lock, NULL, memory_order_release);
}

#define spinlock_assert_acquired(_lock) kassert(atomic_load(&(_lock)->lock) && "spinlock acquired")
#else
static inline void spinlock_raw_acquire(spinlock_t *lock) ATTR_ACQUIRE(lock) {
	while (atomic_flag_test_and_set_explicit(&lock->lock, memory_order_acquire));
}

static inline void spinlock_acquire(spinlock_t *lock) ATTR_ACQUIRE(lock) {
	preempt_disable();
	spinlock_raw_acquire(lock);
}

static inline int spinlock_acquire_irq(spinlock_t *lock) ATTR_ACQUIRE(lock) {
	int irq_save = arch_save_and_disable_interrupt();
	spinlock_raw_acquire(lock);
	return irq_save;
}

static inline void spinlock_raw_release(spinlock_t *lock) ATTR_RELEASE(lock) {
	atomic_flag_clear_explicit(&lock->lock, memory_order_release);
}

#define spinlock_assert_acquired(_lock) kassert(atomic_flag_test_and_set(&(_lock)->lock) && "spinlock acquired")
#endif

static inline void spinlock_release(spinlock_t *lock) ATTR_RELEASE(lock) {
	spinlock_raw_release(lock);
	preempt_enable();
}

static inline void spinlock_release_irq(spinlock_t *lock, int irq_save) ATTR_RELEASE(lock) {
	spinlock_raw_release(lock);
	arch_restore_interrupt(irq_save);
}

#endif
