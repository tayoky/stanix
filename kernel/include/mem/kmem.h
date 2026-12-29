#ifndef KERNEL_KMEM_H
#define KERNEL_KMEM_H

#include <kernel/attributes.h>
#include <kernel/allocflags.h>
#include <stddef.h>

/**
 * @brief free virtual memory previously allocated by \ref kmem_valloc
 * @param ptr the virtual memory block to free
 * @param size the size of the block to free
 */
void kmem_vfree(void *ptr, size_t size);

/**
 * @param allocate aligned non backed virtual memory
 * @param size the amount of virtual memory to allocate
 * @param align the required aligment
 * @param flags allocations flags to allocate with
 * @return a pointer to the virtual memory on success or NULL
 */
ATTR_MUST_USE ATTR_MALLOC(kmem_vfree, 1) ATTR_ALLOC_SIZE(1) void *kmem_valloc_aligned_flags(size_t size, size_t align, int flags);

/**
 * @param allocate non backed virtual memory
 * @param size the amount of virtual memory to allocate
 * @param flags allocations flags to allocate with
 * @return a pointer to the virtual memory on success or NULL
 */
ATTR_MUST_USE ATTR_MALLOC(kmem_vfree, 1) ATTR_ALLOC_SIZE(1) static inline void *kmem_valloc_flags(size_t size, int flags) {
	return kmem_valloc_aligned_flags(size, 0, flags);
}

/**
 * @param allocate non backed virtual memory
 * @param size the amount of virtual memory to allocate
 * @return a pointer to the virtual memory on success or NULL
 */
ATTR_MUST_USE ATTR_MALLOC(kmem_vfree, 1) ATTR_ALLOC_SIZE(1) static inline void *kmem_valloc(size_t size) {
	return kmem_valloc_flags(size, 0);
}

/**
 * @brief free  memory previously allocated by \ref kmem_alloc
 * @param ptr the  memory block to free
 * @param size the size of the block to free
 */
void kmem_free(void *ptr, size_t size);

/**
 * @param allocate aligned backed virtual memory
 * @param size the amount of memory to allocate
 * @param align the required aligment
 * @param flags allocations flags to allocate with
 * @return a pointer to the memory on success or NULL
 */
ATTR_MUST_USE ATTR_MALLOC(kmem_free, 1) ATTR_ALLOC_SIZE(1) void *kmem_alloc_aligned_flags(size_t size, size_t align, int flags);

/**
 * @param allocate backed virtual memory
 * @param size the amount of memory to allocate
 * @param flags allocations flags to allocate with
 * @return a pointer to the memory on success or NULL
 */
ATTR_MUST_USE ATTR_MALLOC(kmem_free, 1) ATTR_ALLOC_SIZE(1) static inline void *kmem_alloc_flags(size_t size, int flags) {
	return kmem_alloc_aligned_flags(size, 0, flags);
}

/**
 * @param allocate backed virtual memory
 * @param size the amount of memory to allocate
 * @return a pointer to the memory on success or NULL
 */
ATTR_MUST_USE ATTR_MALLOC(kmem_free, 1) ATTR_ALLOC_SIZE(1) static inline void *kmem_alloc(size_t size) {
	return kmem_alloc_flags(size, 0);
}

void init_kmem(void);

#endif
