#include <kernel/print.h>
#include <kernel/string.h>
#include <kernel/zone.h>
#include <kernel/kmem.h>
#include <kernel/mmu.h>
#include <kernel/config.h>
#include <kernel/atomic.h>
#include <kernel/mutex.h>
#include <stdbool.h>
#include <errno.h>

static_kassert(sizeof(zone_slab_t) % 16 == 0);

mutex_t zones_list_lock;
list_t zones_list;
static ATOMIC(ssize_t) zone_evictable_pages;
static ATOMIC(ssize_t) zone_used_pages;

static bool zone_slab_is_valid_object(zone_slab_t *slab, void *ptr) {
	zone_t *zone = slab->zone;
	if ((uintptr_t)ptr < (uintptr_t)slab + sizeof(zone_slab_t)) return false;
	if ((uintptr_t)ptr >= (uintptr_t)slab + zone->slab_size) return false;
	if (((uintptr_t)ptr - (uintptr_t)slab - sizeof(zone_slab_t)) % zone->size != 0) return false;
	return true;
}

static zone_slab_t *zone_get_slab(zone_t *zone, void *ptr) {
	return (zone_slab_t*)round_down(ptr, zone->slab_size);
}

static void zone_calculate_slab_size(zone_t *zone) {
	// for small object keep small zone size
	if (zone->size < 1024) {
		zone->slab_size = PAGE_SIZE;
		return;
	}

	size_t best_score = SIZE_MAX;
	int best_size = PAGE_SIZE * 64;
	for (int order = 0; order < 6; order++) {
		size_t size = PAGE_SIZE * (1U << order);
		size_t usable_size = size - sizeof(zone_slab_t);
		size_t objects_per_zone = usable_size / zone->size;
		if (objects_per_zone == 0) continue;
		size_t used_size = objects_per_zone * zone->size;
		size_t wasted_size = usable_size - used_size;

		// big sizes need really smaller wasted to be choosed
		// so we give a penalty based on order
		size_t penalty = 256 * (order - 1);
		size_t score = wasted_size + penalty;
		if (score <= best_score) {
			best_score = score;
			best_size = size;
		}
	}
	zone->slab_size = best_size;
}

static size_t zone_get_objects_per_slab(zone_t *zone) {
	size_t usable_size = zone->slab_size - sizeof(zone_slab_t);
	return usable_size / zone->size;
}

static zone_free_node_t *zone_slab_get_object_at(zone_slab_t *slab, size_t index) {
	return (zone_free_node_t *)((uintptr_t)slab + sizeof(zone_slab_t) + index * slab->zone->size);
}

static zone_slab_t *zone_new_slab(zone_t *zone, int flags) {
	zone_slab_t *slab = kmem_alloc_aligned_flags(zone->slab_size, zone->slab_size, flags);
	if (!zone) return NULL;
	atomic_fetch_add(&zone_used_pages, zone->slab_size / PAGE_SIZE);
	memset(slab, 0, sizeof(zone_slab_t));
	slab->zone = zone;
	slab->state = ZONE_STATE_FREE;

	// init the free list
	size_t objects_count = (zone->slab_size - sizeof(zone_slab_t)) / zone->size;
	for (size_t i=0; i < zone_get_objects_per_slab(zone); i++) {
		zone_free_node_t *current = zone_slab_get_object_at(slab, i);
		if (i == objects_count - 1) {
			// this is the last element
			current->next = NULL;
		} else {
			zone_free_node_t *next = zone_slab_get_object_at(slab, i + 1);
			current->next = next;
		}
	}
	slab->free = zone_slab_get_object_at(slab, 0);
	return slab;
}

static void zone_slab_free(zone_slab_t *slab) {
	zone_t *zone = slab->zone;
	kmem_free(slab, zone->slab_size);
	atomic_fetch_sub(&zone_used_pages, zone->slab_size / PAGE_SIZE);
}

static void zone_slab_mark_evictable(zone_slab_t *slab) {
	atomic_fetch_add(&zone_evictable_pages, slab->zone->slab_size / PAGE_SIZE);
}

static void zone_slab_mark_non_evictable(zone_slab_t *slab) {
	atomic_fetch_sub(&zone_evictable_pages, slab->zone->slab_size / PAGE_SIZE);
}

static zone_slab_list_t *zone_get_list(zone_t *zone, int state) {
	kassert(state < ZONE_STATES_COUNT);
	return &zone->slabs[state];
}

static bool zone_slab_list_is_empty(zone_slab_list_t *slab_list) {
	return list_is_empty(&slab_list->list);
}

static void zone_slab_remove_from_list(zone_slab_t *slab) {
	zone_slab_list_t *slab_list = zone_get_list(slab->zone, slab->state);
	list_remove(&slab_list->list, &slab->node);
	slab_list->count--;
	if (slab->state == ZONE_STATE_FREE) zone_slab_mark_non_evictable(slab);
}

static void zone_slab_add_to_list(zone_slab_t *slab, int state) {
	zone_slab_list_t *slab_list = zone_get_list(slab->zone, state);
	slab->state = state;
	list_prepend(&slab_list->list, &slab->node);
	slab_list->count++;
	if (slab->state == ZONE_STATE_FREE) zone_slab_mark_evictable(slab);
}

static void zone_slab_list_destroy(zone_slab_list_t *slab_list) {
	while (!zone_slab_list_is_empty(slab_list)) {
		zone_slab_t *slab = container_of(slab_list->list.first, zone_slab_t, node);
		zone_slab_remove_from_list(slab);
		zone_slab_free(slab);
	}
}

int zone_init(zone_t *zone, size_t size, const char *name) {
	// round size to multiple of 16
	if (size % 16 != 0) {
		size += 16 - (size % 16);
	}
	if (size > PAGE_SIZE - sizeof(zone_slab_t)) return -EINVAL;
	
	memset(zone, 0, sizeof(zone_t));
	zone->name = name;
	zone->size = size;
	zone_calculate_slab_size(zone);
	mutex_acquire(&zones_list_lock);
	list_append(&zones_list, &zone->node);
	kdebugf("initialized zone slab_size=%zu name='%s'\n", zone->slab_size, zone->name);
	mutex_release(&zones_list_lock);
	return 0;
}

void zone_destroy(zone_t *zone) {
	mutex_acquire(&zones_list_lock);
	// every object must be freed
	int irq_save = spinlock_acquire_irq(&zone->lock);
	kassert(zone_slab_list_is_empty(&zone->slabs[ZONE_STATE_PARTIAL]));
	kassert(zone_slab_list_is_empty(&zone->slabs[ZONE_STATE_FULL]));
	list_remove(&zones_list, &zone->node);
	spinlock_release_irq(&zone->lock, irq_save);
	mutex_release(&zones_list_lock);
	zone_slab_list_destroy(&zone->slabs[ZONE_STATE_FREE]);
}

void *zone_alloc_flags(zone_t *zone, int flags) {
	int irq_save = spinlock_acquire_irq(&zone->lock);
	zone_slab_t *slab = NULL;
	if (!zone_slab_list_is_empty(&zone->slabs[ZONE_STATE_PARTIAL])) {
		slab = container_of(zone->slabs[ZONE_STATE_PARTIAL].list.first, zone_slab_t, node);
	} else if (!zone_slab_list_is_empty(&zone->slabs[ZONE_STATE_FREE])) {
		slab = container_of(zone->slabs[ZONE_STATE_FREE].list.first, zone_slab_t, node);
		zone_slab_remove_from_list(slab);
		zone_slab_add_to_list(slab, ZONE_STATE_PARTIAL);
	} else {
		// we need to create a new slab
		spinlock_release_irq(&zone->lock, irq_save);
		slab = zone_new_slab(zone, flags);
		if (!slab) return NULL;
		irq_save = spinlock_acquire_irq(&zone->lock);
		zone_slab_add_to_list(slab, ZONE_STATE_PARTIAL);
	}

	zone_free_node_t *node = slab->free;
	kassert(zone_slab_is_valid_object(slab, node));
	slab->free = node->next;
	slab->allocated_count++;
	kassert(!node->next || zone_slab_is_valid_object(slab, node->next));

	if (!slab->free) {
		// the slab is full
		zone_slab_remove_from_list(slab);
		zone_slab_add_to_list(slab, ZONE_STATE_FULL);
	}
	spinlock_release_irq(&zone->lock, irq_save);
	
#ifdef ENABLE_POISON
	memset(node, 0xaa, zone->size);
#endif

	if (zone->constructor) {
		zone->constructor(zone, node);
	}

	return node;
}

void zone_free(zone_t *zone, void *ptr) {
	if (!ptr) return;
	zone_slab_t *slab = zone_get_slab(zone, ptr);
	kassert(slab->zone == zone);
	kassert(zone_slab_is_valid_object(slab, ptr));

	if (zone->destructor) {
		zone->destructor(zone, ptr);
	}

	int irq_save = spinlock_acquire_irq(&zone->lock);

#ifdef ENABLE_POISON
	memset(ptr, 0xdd, zone->size);
#endif

	// add the object to the list of free slot
	zone_free_node_t *node = ptr;
	node->next = slab->free;
	slab->free = node;
	kassert(!node->next || zone_slab_is_valid_object(slab, node->next));

	slab->allocated_count--;
	if (slab->allocated_count == 0) {
		zone_slab_remove_from_list(slab);
		zone_slab_add_to_list(slab, ZONE_STATE_FREE);
	} else if (slab->state == ZONE_STATE_FULL) {
		// it's not full anymore
		zone_slab_remove_from_list(slab);
		zone_slab_add_to_list(slab, ZONE_STATE_PARTIAL);
	}

	spinlock_release_irq(&zone->lock, irq_save);
}

size_t zone_evict(size_t to_evict) {
	mutex_acquire(&zones_list_lock);
	size_t evicted = 0;
	list_foreach (node, &zones_list) {
		if (evicted >= to_evict) break;
		zone_t *zone = container_of(node, zone_t, node);
		while (!zone_slab_list_is_empty(&zone->slabs[ZONE_STATE_FREE]) && evicted < to_evict) {
			zone_slab_t *slab = container_of(zone->slabs[ZONE_STATE_FREE].list.first, zone_slab_t, node);
			zone_slab_remove_from_list(slab);
			zone_slab_free(slab);
			evicted += zone->slab_size / PAGE_SIZE;
		}
	}
	mutex_release(&zones_list_lock);
	return evicted;
}

size_t zone_get_evictable_pages(void) {
	return atomic_load(&zone_evictable_pages);
}

size_t zone_get_used_pages(void) {
	return atomic_load(&zone_used_pages);
}

static void zone_free_node_debug(zone_free_node_t *node) {
	kdebugf("\tnode=%p node->next=%p\n", node, node->next);
}

static void zone_slab_debug(zone_slab_t *slab) {
	kdebugf("slab=%p phys=%p allocated_count=%zu\n", slab, mmu_virt2phys(slab), slab->allocated_count);
	for (zone_free_node_t *node = slab->free; node; node = node->next) {
		zone_free_node_debug(node);
	}
}

static void zone_slab_list_debug(zone_slab_list_t *slab_list, const char *name) {
	kdebugf("%s:\n", name);
	list_foreach (node, &slab_list->list) {
		zone_slab_t *slab = container_of(node, zone_slab_t, node);
		zone_slab_debug(slab);
	}
}

void zone_debug(zone_t *zone) {
	int irq_save = spinlock_acquire_irq(&zone->lock);
	kdebugf("zone='%s' size=%zu slab_size=%zu\n", zone->name, zone->size, zone->slab_size);
	zone_slab_list_debug(&zone->slabs[ZONE_STATE_FREE],    "free slabs");
	zone_slab_list_debug(&zone->slabs[ZONE_STATE_PARTIAL], "partial slabs");
	zone_slab_list_debug(&zone->slabs[ZONE_STATE_FULL],    "full slabs");
	spinlock_release_irq(&zone->lock, irq_save);
}

void zone_full_debug(void) {
	mutex_acquire(&zones_list_lock);
	list_foreach (node, &zones_list) {
		zone_t *zone = container_of(node, zone_t, node);
		zone_debug(zone);
	}
	mutex_release(&zones_list_lock);
}
