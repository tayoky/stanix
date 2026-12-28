#ifndef KERNEL_SLAB_H
#define KERNEL_SLAB_H

#include <kernel/attributes.h>
#include <kernel/spinlock.h>
#include <kernel/list.h>
#include <stddef.h>

struct slab_cache;

typedef struct slab_free_node {
    struct slab_free_node *next;
} slab_free_node_t;

typedef struct slab {
    list_node_t node;
    struct slab_cache *cache;
    slab_free_node_t *free;
    size_t allocated_count;
    int state;
} slab_t;

#define SLAB_FREE    0
#define SLAB_PARTIAL 1
#define SLAB_FULL    2

typedef struct slab_cache {
    list_node_t node;
    int (*constructor)(struct slab_cache*,void *);
    int (*destructor)(struct slab_cache*,void *);
    void *(*evict)(struct slab_cache*);
    const char *name;
    list_t free;
    list_t partial;
    list_t full;
    spinlock_t lock;
    size_t slab_size;
    size_t size;
	size_t reserve;
	size_t free_objects;
} slab_cache_t;

/**
 * @brief initialize and register a slab cache
 * @param slab_cache teh slab cache to initalize
 * @param size size of an object in the cache
 * @param name the name of the slab cache (that show up in /sys/kernel/slab/)
 */
int slab_init(slab_cache_t *slab_cache, size_t size, const char *name);

/**
 * @brief destroy and unregister a slab cache
 * @param slab_cache the slab cache to destroy
 */
void slab_destroy(slab_cache_t *slab_cache);

/**
 * @brief get the list of all registered slab caches
 * @return the list of all registered slab caches
 */
list_t *slab_get_list(void);

void slab_reserve(slab_cache_t *slab_cache, size_t objects_count);

void slab_free(void *ptr);
ATTR_MUST_USE ATTR_MALLOC(slab_free, 1) void *slab_alloc_flags(slab_cache_t *slab_cache, int flags);

ATTR_MUST_USE ATTR_MALLOC(slab_free, 1) static inline void *slab_alloc(slab_cache_t *slab_cache){
	return slab_alloc_flags(slab_cache, 0);
}

#endif
