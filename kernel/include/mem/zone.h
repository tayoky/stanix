#ifndef KERNEL_SLAB_H
#define KERNEL_SLAB_H

#include <kernel/attributes.h>
#include <kernel/spinlock.h>
#include <kernel/mutex.h>
#include <kernel/list.h>
#include <stddef.h>

typedef struct zone_free_node zone_free_node_t;
typedef struct zone_slab zone_slab_t;
typedef struct zone_slab_list zone_slab_list_t;
typedef struct zone zone_t;

struct zone_free_node {
	zone_free_node_t *next;
};

struct zone_slab {
	list_node_t node;
	zone_t *zone;
	zone_free_node_t *free;
	size_t allocated_count;
	int state;
};

#define ZONE_STATE_FREE    0
#define ZONE_STATE_PARTIAL 1
#define ZONE_STATE_FULL    2
#define ZONE_STATES_COUNT  3

struct zone_slab_list {
	list_t list;
	size_t count;
};

struct zone {
	list_node_t node;
	int (*constructor)(zone_t *, void *);
	int (*destructor)(zone_t *, void *);
	void *(*evict)(zone_t *);
	const char *name;
	zone_slab_list_t slabs[ZONE_STATES_COUNT];
	size_t slab_size;
	size_t size;
	spinlock_t lock;
};

/**
 * @brief initialize and register a zone
 * @param zone the zone to initalize
 * @param size size of an object in the zone
 * @param name the name of the zone (that show up in /sys/kernel/zone/)
 */
int zone_init(zone_t *zone, size_t size, const char *name);

/**
 * @brief destroy and unregister a zone
 * @param zone the zone to destroy
 */
void zone_destroy(zone_t *zone);

/**
 * @brief free an object preciously allocated with \ref zone_alloc_flags or \ref zone_alloc
 * @param zone the zone the object comes from
 * @param ptr the object to free
 */
void zone_free(zone_t *zone, void *ptr);

/**
 * @brief allocate an object from a zone
 * @param zone the zone to allocate object from
 * @param flags allocation flags to allocate with
 * @return a pointer to the object on success or NULL on error
 */
ATTR_MUST_USE ATTR_MALLOC(zone_free, 2) void *zone_alloc_flags(zone_t *zone, int flags);

/**
 * @brief allocate an object from a zone
 * @param zone the zone to allocate object from
 * @return a pointer to the object on success or NULL on error
 */
ATTR_MUST_USE ATTR_MALLOC(zone_free, 2) static inline void *zone_alloc(zone_t *zone){
	return zone_alloc_flags(zone, 0);
}

/**
 * @brief try to evict unused zone pages
 */
size_t zone_evict(size_t to_evict);

size_t zone_get_evictable_pages(void);
size_t zone_get_used_pages(void);

void zone_debug(zone_t *zone);
void zone_full_debug(void);

extern mutex_t zones_list_lock;;
extern list_t zones_list ATTR_GUARDED_BY(&zones_list_lock);

#endif
