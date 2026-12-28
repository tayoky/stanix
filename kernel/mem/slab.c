#include <kernel/print.h>
#include <kernel/string.h>
#include <kernel/slab.h>
#include <kernel/pmm.h>
#include <kernel/kmem.h>
#include <kernel/mmu.h>
#include <kernel/config.h>
#include <stdbool.h>
#include <errno.h>

static_kassert(sizeof(slab_t) % 16 == 0);

static bool slab_is_valid_object(slab_t *slab, void *ptr) {
	slab_cache_t *slab_cache = slab->cache;
	if ((uintptr_t)ptr < (uintptr_t)slab + sizeof(slab_t)) return false;
	if ((uintptr_t)ptr >= (uintptr_t)slab + slab_cache->slab_size) return false;
	if (((uintptr_t)ptr - (uintptr_t)slab - sizeof(slab_t)) % slab_cache->size != 0) return false;
	return true;
}

static list_t slabs_list;

static void slab_calculate_slab_size(slab_cache_t *slab_cache) {
	// for small object keep small slab size
	if (slab_cache->size < 1024) {
		slab_cache->slab_size = PAGE_SIZE;
		return;
	}

	size_t best_score = SIZE_MAX;
	int best_size = PAGE_SIZE * 64;
	for (int order = 0; order < 6; order++) {
		size_t size = PAGE_SIZE * (1U << order);
		size_t usable_size = size - sizeof(slab_t);
		size_t objects_per_slab = usable_size / slab_cache->size;
		if (objects_per_slab == 0) continue;
		size_t used_size = objects_per_slab * slab_cache->size;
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
	slab_cache->slab_size = best_size;
}
int slab_init(slab_cache_t *slab_cache, size_t size, const char *name) {
	// round size to multiple of 16
	if (size % 16 != 0) {
		size += 16 - (size % 16);
	}
	if (size > PAGE_SIZE - sizeof(slab_t)) return -EINVAL;
	
	memset(slab_cache, 0, sizeof(slab_cache_t));
	slab_cache->name = name;
	slab_cache->size = size;
	slab_calculate_slab_size(slab_cache);
	list_append(&slabs_list, &slab_cache->node);
	kdebugf("initialized slab slab_size=%zu name='%s'\n", slab_cache->slab_size, name);
	return 0;
}

void slab_destroy(slab_cache_t *slab_cache) {
	// TODO : free every slab
	list_remove(&slabs_list, &slab_cache->node);
}

list_t *slab_get_list(void) {
	return &slabs_list;
}

static size_t slab_get_objects_per_slab(slab_cache_t *slab_cache) {
	size_t usable_size = slab_cache->slab_size - sizeof(slab_t);
	return usable_size / slab_cache->size;
}

static slab_free_node_t *slab_get_object_at(slab_cache_t *slab_cache, slab_t *slab, size_t index) {
	return (slab_free_node_t *)((uintptr_t)slab + sizeof(slab_t) + index * slab_cache->size);
}

static slab_t *new_slab(slab_cache_t *slab_cache, int flags) {
	slab_t *slab = kmem_alloc_flags(slab_cache->slab_size, flags);
	if (!slab) return NULL;
	memset(slab, 0, sizeof(slab_t));
	slab->cache = slab_cache;
	slab->state = SLAB_FREE;
	for (size_t offset = 0; offset < slab_cache->slab_size; offset += PAGE_SIZE) {
		uintptr_t page = mmu_virt2phys((char*)slab + offset);
		pmm_page_info(page)->private = slab;
	}

	// init the free list
	size_t objects_count = (slab_cache->slab_size - sizeof(slab_t)) / slab_cache->size;
	for (size_t i=0; i < slab_get_objects_per_slab(slab_cache); i++) {
		slab_free_node_t *current = slab_get_object_at(slab_cache, slab, i);
		if (i == objects_count - 1) {
			// this is the last element
			current->next = NULL;
		} else {
			slab_free_node_t *next = slab_get_object_at(slab_cache, slab, i + 1);
			current->next = next;
		}
	}
	slab->free = slab_get_object_at(slab_cache, slab, 0);
	return slab;
}

static void *slab_evict(slab_cache_t *slab_cache) {
	if (!slab_cache->evict) return NULL;
	void *data = slab_cache->evict(slab_cache);
	if (!data) return NULL;
	if (slab_cache->destructor) slab_cache->destructor(slab_cache, data);
	return data;
}

static void free_slab(slab_t *slab) {
	spinlock_assert_acquired(&slab->cache->lock);
	kmem_free(slab, slab->cache->slab_size);
}

void *slab_alloc_flags(slab_cache_t *slab_cache, int flags) {
	int irq_save = spinlock_acquire_irq(&slab_cache->lock);
	slab_t *slab;
	if (list_is_empty(&slab_cache->partial)) {
		// we have no partial slab
		// take a free slab and move it into partial
		if (list_is_empty(&slab_cache->free)) {
			// we need to create a new slab
			// FIXME : cannot call new_slab with lock acquired
			slab = new_slab(slab_cache, flags);
			if (!slab) {
				// FIXME : maybee we should release later
				spinlock_release_irq(&slab_cache->lock, irq_save);
				// mayee we can evict ?
				void *data = slab_evict(slab_cache);
				if (!data) return NULL;
				if (slab_cache->constructor) {
					slab_cache->constructor(slab_cache, data);
				}
				return data;
			}
		} else {
			slab = container_of(slab_cache->free.first_node, slab_t, node);
			list_remove(&slab_cache->free, &slab->node);
		}

		// move the slab in partial list
		slab->state = SLAB_PARTIAL;
		list_add_after(&slab_cache->partial, NULL, &slab->node);
	} else {
		slab = container_of(slab_cache->partial.first_node, slab_t, node);
	}

	slab_free_node_t *node = slab->free;
	kdebugf("allocate node=%p node->next=%p slab=%p cache='%s'\n", node, node->next, slab, slab_cache->name);
	kassert(slab_is_valid_object(slab, node));
	slab->free = node->next;
	slab->allocated_count++;
	kassert(!node->next || slab_is_valid_object(slab, node->next));

	if (!slab->free) {
		// the slab is full
		slab->state = SLAB_FULL;
		list_remove(&slab_cache->partial, &slab->node);
		list_append(&slab_cache->full, &slab->node);
	}
	spinlock_release_irq(&slab_cache->lock, irq_save);
	
#ifdef ENABLE_POISON
	memset(node, 0xaa, slab_cache->size);
#endif

	if (slab_cache->constructor) {
		slab_cache->constructor(slab_cache, node);
	}

	return node;
}

void slab_free(void *ptr) {
	if (!ptr) return;
	uintptr_t page = PAGE_ALIGN_DOWN(mmu_virt2phys(ptr));
	slab_t *slab = pmm_page_info(page)->private;
	slab_cache_t *slab_cache = slab->cache;
	kassert(slab_is_valid_object(slab, ptr));

	if (slab_cache->destructor) {
		slab_cache->destructor(slab_cache, ptr);
	}

	int irq_save = spinlock_acquire_irq(&slab_cache->lock);

#ifdef ENABLE_POISON
	memset(ptr, 0xdd, slab_cache->size);
#endif

	// add the object to the list of free slot
	slab_free_node_t *node = ptr;
	node->next = slab->free;
	slab->free = node;
	kdebugf("freeing  node=%p node->next=%p slab=%p cache='%s'\n", node, node->next, slab, slab_cache->name);
	kassert(!node->next || slab_is_valid_object(slab, node->next));

	slab->allocated_count--;
	if (slab->allocated_count == 0) {
		slab->state = SLAB_FREE;
		list_remove(&slab_cache->partial, &slab->node);
		// TODO : maybee we shouldn't free now ???
		free_slab(slab);
	} else if (slab->state == SLAB_FULL) {
		// it's not full anymore
		slab->state = SLAB_PARTIAL;
		list_remove(&slab_cache->full, &slab->node);
		list_add_after(&slab_cache->partial, NULL, &slab->node);
	}

	spinlock_release_irq(&slab_cache->lock, irq_save);
}
