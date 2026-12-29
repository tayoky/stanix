#include <kernel/vpool.h>
#include <kernel/atomic.h>
#include <kernel/zone.h>
#include <stdbool.h>
#include <errno.h>

/// vpool is based on the famous vmem paper

#define VPOOL_BOOTSTRAP_SEGS_COUNT 16
#define VPOOL_RESERVED_SEGS_MIN 16
#define VPOOL_MAX_SEGS_PER_ALLOC 2

static bool vpool_initialized = false;
static zone_t vpool_segs_zone;
static spinlock_t vpool_reserved_segs_lock;
static vpool_seg_t vpool_segs_bootstrap[VPOOL_BOOTSTRAP_SEGS_COUNT];
static size_t vpool_segs_bootstrap_index ATTR_GUARDED_BY(&vpool_reserved_segs_lock);
static list_t vpool_reserved_segs ATTR_GUARDED_BY(&vpool_reserved_segs_lock);
size_t vpool_reserved_segs_count ATTR_GUARDED_BY(&vpool_reserved_segs_lock);
static ATOMIC(size_t) vpool_reserved_segs_wanted = VPOOL_RESERVED_SEGS_MIN;

static vpool_seg_t *vpool_seg_alloc(void) {
	spinlock_acquire(&vpool_reserved_segs_lock);
	if (vpool_segs_bootstrap_index < VPOOL_BOOTSTRAP_SEGS_COUNT) {
		// during bootstrap the zone allocator isn't ready
		// so we use a statically allocated pool
		vpool_seg_t *seg = &vpool_segs_bootstrap[vpool_segs_bootstrap_index++];
		spinlock_release(&vpool_reserved_segs_lock);
		return seg;
	} else if (vpool_initialized && vpool_reserved_segs_count > 0) {
		kassert(!list_is_empty(&vpool_reserved_segs));
		vpool_seg_t *seg = container_of(vpool_reserved_segs.first_node, vpool_seg_t, node);
		list_remove(&vpool_reserved_segs, &seg->node);
		vpool_reserved_segs_count--;
		spinlock_release(&vpool_reserved_segs_lock);
		return seg;
	} else {
		spinlock_release(&vpool_reserved_segs_lock);
		return NULL;
	}
}

static void vpool_seg_free(vpool_seg_t *seg) {
	// bootstrap segments cannot be freed and are lost forever
	if (seg >= vpool_segs_bootstrap && seg <= &vpool_segs_bootstrap[VPOOL_BOOTSTRAP_SEGS_COUNT - 1]) {
		return;
	}
	zone_free(&vpool_segs_zone, seg);
}

static void vpool_inc_reserved_segs_pool(size_t inc) {
	atomic_fetch_add(&vpool_reserved_segs_wanted, inc);
}

static void vpool_dec_reserved_segs_pool(size_t dec) {
	size_t old = atomic_fetch_sub(&vpool_reserved_segs_wanted, dec);
	(void)old;
	kassert(old - dec >= VPOOL_RESERVED_SEGS_MIN);
}

static void vpool_fill_reserved_segs_pool(int flags) {
	if (!vpool_initialized) return;
	if (flags & ALLOC_FLAG_RESERVE) {
		// break infinite recursion
		return;
	}

	spinlock_acquire(&vpool_reserved_segs_lock);
	size_t wanted_segs = atomic_load(&vpool_reserved_segs_wanted);
	kassert(wanted_segs >= VPOOL_RESERVED_SEGS_MIN);
	while (vpool_reserved_segs_count < wanted_segs) {
		spinlock_release(&vpool_reserved_segs_lock);
		// allocate with ALLOC_FLAG_RESERVE
		// to break the infinite loop between the zone and kmem(vpool)
		vpool_seg_t *seg = zone_alloc_flags(&vpool_segs_zone, flags | ALLOC_FLAG_RESERVE);
		// FIXME : make this fatal
		if (!seg) return;
		spinlock_acquire(&vpool_reserved_segs_lock);
		list_append(&vpool_reserved_segs, &seg->node);
		vpool_reserved_segs_count++;
	}
	spinlock_release(&vpool_reserved_segs_lock);
}

static list_t *vpool_get_freelist(vpool_t *vpool, size_t size) {
	spinlock_assert_acquired(&vpool->lock);
	for (size_t i = 0; i < VPOOL_FREELISTS_COUNT - 1; i++) {
		if (size < 1ULL << (i + 1)) {
			return &vpool->freelists[i];
		}
	}
	return &vpool->freelists[VPOOL_FREELISTS_COUNT - 1];
}

static void vpool_add_seg_to_freelist(vpool_t *vpool, vpool_seg_t *seg) {
	spinlock_assert_acquired(&vpool->lock);
	kassert(seg->type == VPOOL_SEG_FREE);
	list_t *freelist = vpool_get_freelist(vpool, seg->size);
	list_append(freelist, &seg->freelist_node);
}

static void vpool_remove_seg_from_freelist(vpool_t *vpool, vpool_seg_t *seg) {
	spinlock_assert_acquired(&vpool->lock);
	kassert(seg->type == VPOOL_SEG_FREE);
	list_t *freelist = vpool_get_freelist(vpool, seg->size);
	list_remove(freelist, &seg->freelist_node);
}

static size_t vpool_hash_base(uintptr_t base) {
	uintptr_t hash = base;
	hash = (hash ^ (hash >> 30)) * 0xBF58476D1CE4E5B9;
	hash = (hash ^ (hash >> 27)) * 0x94D049BB133111EB;
	return hash ^ (hash >> 31);
}

static list_t *vpool_get_hashmap_entry(vpool_t *vpool, uintptr_t base) {
	spinlock_assert_acquired(&vpool->lock);
	uintptr_t hash = vpool_hash_base(base);
	return &vpool->hashmap[hash % VPOOL_HASHMAP_SIZE];
}

static void vpool_add_seg_to_hashmap(vpool_t *vpool, vpool_seg_t *seg) {
	spinlock_assert_acquired(&vpool->lock);
	kassert(seg->type == VPOOL_SEG_ALLOCATED);
	
	list_t *hashmap_entry = vpool_get_hashmap_entry(vpool, seg->start);
	list_append(hashmap_entry, &seg->hashmap_node);
}

static void vpool_remove_seg_from_hashmap(vpool_t *vpool, vpool_seg_t *seg) {
	spinlock_assert_acquired(&vpool->lock);
	kassert(seg->type == VPOOL_SEG_ALLOCATED);
	
	list_t *hashmap_entry = vpool_get_hashmap_entry(vpool, seg->start);
	list_remove(hashmap_entry, &seg->hashmap_node);
}

static vpool_seg_t *vpool_allocated_seg_lookup(vpool_t *vpool, uintptr_t base) {
	spinlock_assert_acquired(&vpool->lock);

	list_t *hashmap_entry = vpool_get_hashmap_entry(vpool, base);
	list_foreach (node, hashmap_entry) {
		vpool_seg_t *seg = container_of(node, vpool_seg_t, hashmap_node);
		kassert(seg->type == VPOOL_SEG_ALLOCATED);
		if (seg->start == base) {
			return seg;
		}
	}
	return NULL;
}

#define VPOOL_SCORE_NONE ((size_t)-1)

static size_t vpool_fit_seg(vpool_t *vpool, vpool_seg_t *seg, size_t size, vpool_alloc_spec_t *spec, uintptr_t *start_ret, uintptr_t *end_ret) {
	if (seg->type != VPOOL_SEG_FREE) return VPOOL_SCORE_NONE;
	if (seg->size < size) return VPOOL_SCORE_NONE;

	uintptr_t start = seg->start;
	uintptr_t end   = seg->start + seg->size;
	if (spec) {
		if (end <= spec->start) return VPOOL_SCORE_NONE;
		if (spec->end && start >= spec->end) return VPOOL_SCORE_NONE;

		// if the segment is partially outside of limits, clip
		if (start < spec->start)          start = spec->start;
		if (spec->end && end > spec->end) end   = spec->end;

		if (spec->alignment) {
			kassert(spec->alignment % vpool->quantum == 0);
			kassert(spec->phase < spec->alignment);
			start = round_up(start - spec->phase, spec->alignment) + spec->phase;
		}
	
		if (spec->bound) {
			kassert(spec->bound % vpool->quantum == 0);
			kassert(size <= spec->bound);
			if (spec->alignment) {
				kassert(spec->bound > spec->alignment);
				kassert(spec->bound % spec->alignment == 0);
			}
			if (div_down(start, spec->bound) != div_down(end - 1, spec->bound)) {
				// we crossed the bound
				// so round above the bound
				start = round_up(start - spec->phase, spec->bound) + spec->phase;
			}
		}
	}

	if (start >= end) return VPOOL_SCORE_NONE;
	if (end - start < size) return VPOOL_SCORE_NONE;
	if (end - start > size) end = start + size;

	// check the segment has been allocated correctly
	kassert(start < end);
	kassert(end - start == size);
	if (spec) {
		kassert(start >= spec->start);
		if (spec->end) {
			kassert(end <= spec->end);
		}
		if (spec->alignment) {
			kassert(start % spec->alignment == spec->phase);
		}
		if (spec->bound) {
			kassert(div_down(start, spec->bound) == div_down(end - 1, spec->bound));
		}
	}

	if (start_ret) *start_ret = start;
	if (end_ret)   *end_ret   = end;

	// the score is the unused space
	// to punish fragmentation
	return seg->size - size;
}

/**
 * @note we expect the segment to not be in the freelist
 */
static vpool_seg_t *vpool_split_seg(vpool_t *vpool, vpool_seg_t *seg, uintptr_t cut) {
	spinlock_assert_acquired(&vpool->lock);
	kassert(seg->type == VPOOL_SEG_FREE);
	vpool_seg_t *new_seg = vpool_seg_alloc();
	if (!new_seg) return NULL;
	new_seg->type = seg->type;
	new_seg->start = cut;
	new_seg->size  = seg->size - (cut - seg->start);

	seg->size = cut - seg->start;

	list_add_after(&vpool->segments, &seg->node, &new_seg->node);
	vpool_add_seg_to_freelist(vpool, new_seg);
	return new_seg;
}

/**
 * @note we expect the segment to not be in the freelist
 */
static void vpool_merge_seg(vpool_t *vpool, vpool_seg_t *seg) {
	spinlock_assert_acquired(&vpool->lock);
	kassert(seg->type == VPOOL_SEG_FREE);

	// merge with prev
	if (seg->node.prev) {
		vpool_seg_t *prev_seg = container_of(seg->node.prev, vpool_seg_t, node);
		if (prev_seg->start + prev_seg->size == seg->start && prev_seg->type == VPOOL_SEG_FREE) {
			vpool_remove_seg_from_freelist(vpool, prev_seg);
			list_remove(&vpool->segments, &prev_seg->node);
			seg->start = prev_seg->start;
			seg->size += prev_seg->size;
			vpool_seg_free(prev_seg);
		}
	}

	// merge with next
	if (seg->node.next) {
		vpool_seg_t *next_seg = container_of(seg->node.next, vpool_seg_t, node);
		if (seg->start + seg->size == next_seg->start && next_seg->type == VPOOL_SEG_FREE) {
			vpool_remove_seg_from_freelist(vpool, next_seg);
			list_remove(&vpool->segments, &next_seg->node);
			seg->size += next_seg->size;
			vpool_seg_free(next_seg);
		}
	}
}

static uintptr_t vpool_do_alloc(vpool_t *vpool, vpool_seg_t *seg, uintptr_t start, uintptr_t end) {
	spinlock_assert_acquired(&vpool->lock);
	vpool_remove_seg_from_freelist(vpool, seg);
	if (start != seg->start) {
		vpool_seg_t *new_seg = vpool_split_seg(vpool, seg, start);
		if (!new_seg) goto error;
		vpool_remove_seg_from_freelist(vpool, new_seg);
		vpool_add_seg_to_freelist(vpool, seg);
		seg = new_seg;
	}
	if (end != seg->start + seg->size) {
		if (!vpool_split_seg(vpool, seg, end)) goto error;
	}
	seg->type = VPOOL_SEG_ALLOCATED;
	vpool_add_seg_to_hashmap(vpool, seg);
	vpool->cursor = seg;
	return start;

error:
	// merge in case we split, to avoid leaving fragmented free segments
	vpool_merge_seg(vpool, seg);
	vpool_add_seg_to_freelist(vpool, seg);
	return VPOOL_ALLOC_FAILED;
}

void vpool_init(vpool_t *vpool, const char *name, size_t quantum, size_t qcache_max) {
	memset(vpool, 0, sizeof(vpool_t));
	vpool->name       = name;
	vpool->quantum    = quantum ? quantum : 1;
	vpool->qcache_max = qcache_max;
}

void vpool_destroy(vpool_t *vpool) {
	spinlock_acquire(&vpool->lock);
	while (!list_is_empty(&vpool->segments)) {
		vpool_seg_t *seg = container_of(vpool->segments.first_node, vpool_seg_t, node);
		list_remove(&vpool->segments, &seg->node);
		vpool_seg_free(seg);
	}
	spinlock_release(&vpool->lock);
}

int vpool_add(vpool_t *vpool, uintptr_t start, uintptr_t end) {
	kassert(end >= start);
	kassert(start % vpool->quantum == 0);
	kassert(end   % vpool->quantum == 0);
	if (end == start) return 0;
	vpool_fill_reserved_segs_pool(0);
	vpool_seg_t *seg = vpool_seg_alloc();
	if (!seg) return -ENOMEM;
	seg->type = VPOOL_SEG_FREE;
	seg->start = start;
	seg->size  = end - start;
	spinlock_acquire(&vpool->lock);
	vpool_seg_t *prev = NULL;
	list_foreach (node, &vpool->segments) {
		vpool_seg_t *current = container_of(node, vpool_seg_t, node);
		if (current->start >= end) break;
		if (current->start + current->size > start) {
			// collision
			spinlock_release(&vpool->lock);
			vpool_seg_free(seg);
			return -EEXIST;
		}
		prev = current;
	}
	list_add_after(&vpool->segments, prev ? &prev->node : NULL, &seg->node);
	vpool_merge_seg(vpool, seg);
	vpool_add_seg_to_freelist(vpool, seg);
	spinlock_release(&vpool->lock);
	return 0;
}

static uintptr_t vpool_alloc_spec_next_fit(vpool_t *vpool, size_t size, vpool_alloc_spec_t *spec) {
	spinlock_assert_acquired(&vpool->lock);

	// from the cursor to the end
	list_range_foreach (node, &vpool->segments, vpool->cursor ? &vpool->cursor->node : NULL, NULL) {
		vpool_seg_t *seg = container_of(node, vpool_seg_t, node);
		uintptr_t start, end;
		if (vpool_fit_seg(vpool, seg, size, spec, &start, &end) == VPOOL_SCORE_NONE) {
			continue;
		}
		return vpool_do_alloc(vpool, seg, start, end);
	}

	// retry from the start to the cursor, making the search circular
	list_range_foreach (node, &vpool->segments, vpool->segments.first_node, vpool->cursor ? &vpool->cursor->node : NULL) {
		vpool_seg_t *seg = container_of(node, vpool_seg_t, node);
		uintptr_t start, end;
		if (vpool_fit_seg(vpool, seg, size, spec, &start, &end) == VPOOL_SCORE_NONE) {
			continue;
		}
		return vpool_do_alloc(vpool, seg, start, end);
	}
	return VPOOL_ALLOC_FAILED;
}

static uintptr_t vpool_alloc_spec_in_freelist(vpool_t *vpool, list_t *freelist, size_t size, vpool_alloc_spec_t *spec, int flags) {
	spinlock_assert_acquired(&vpool->lock);
	vpool_seg_t *best_seg = NULL;
	size_t best_score = VPOOL_SCORE_NONE;
	uintptr_t best_start = 0;
	uintptr_t best_end   = 0;
	list_foreach (node, freelist) {
		vpool_seg_t *seg = container_of(node, vpool_seg_t, freelist_node);
		uintptr_t start, end;
		size_t score = vpool_fit_seg(vpool, seg, size, spec, &start, &end);
		if (score >= best_score) continue;
		
		best_seg   = seg;
		best_score = score;
		best_start = start;
		best_end   = end;

		if (flags & ALLOC_FLAG_FAST_FIT) {
			// immediately allocate on the first fit
			break;
		}

		if (score == 0) {
			// we cannot find better
			break;
		}
	}

	if (!best_seg) return VPOOL_ALLOC_FAILED;
	return vpool_do_alloc(vpool, best_seg, best_start, best_end);
}

static uintptr_t vpool_raw_alloc_spec(vpool_t *vpool, size_t size, vpool_alloc_spec_t *spec, int flags) {
	spinlock_assert_acquired(&vpool->lock);
	kassert(size % vpool->quantum == 0);
	if (size == 0) return VPOOL_ALLOC_ZERO;
	if (flags & ALLOC_FLAG_NEXT_FIT) {
		return vpool_alloc_spec_next_fit(vpool, size, spec);
	}

	list_t *freelist = vpool_get_freelist(vpool, size);
	while (freelist < &vpool->freelists[VPOOL_FREELISTS_COUNT]) {
		uintptr_t ret = vpool_alloc_spec_in_freelist(vpool, freelist, size, spec, flags);
		if (ret != VPOOL_ALLOC_FAILED) return ret;
		freelist++;
	}
	return VPOOL_ALLOC_FAILED;
}

uintptr_t vpool_alloc_spec(vpool_t *vpool, size_t size, vpool_alloc_spec_t *spec, int flags) {
	// make sure we have enough segments for the allocation
	vpool_inc_reserved_segs_pool(VPOOL_MAX_SEGS_PER_ALLOC);
	vpool_fill_reserved_segs_pool(flags);

	spinlock_acquire(&vpool->lock);
	uintptr_t ret = vpool_raw_alloc_spec(vpool, size, spec, flags);
	spinlock_release(&vpool->lock);

	vpool_dec_reserved_segs_pool(VPOOL_MAX_SEGS_PER_ALLOC);
	return ret;
}

void vpool_free(vpool_t *vpool, uintptr_t base, size_t size) {
	if (base == VPOOL_ALLOC_ZERO) {
		kassert(size == 0);
		return;
	}
	kassert(size > 0);
	spinlock_acquire(&vpool->lock);
	vpool_seg_t *seg = vpool_allocated_seg_lookup(vpool, base);
	kassert(seg);
	vpool_remove_seg_from_hashmap(vpool, seg);
	seg->type = VPOOL_SEG_FREE;
	vpool_merge_seg(vpool, seg);
	vpool_add_seg_to_freelist(vpool, seg);
	spinlock_release(&vpool->lock);
}

static const char *vpool_seg_type_to_str(int type) {
	switch (type) {
	case VPOOL_SEG_ALLOCATED:
		return "allocated";
	case VPOOL_SEG_FREE:
		return "free";
	default:
		return "unknown";
	}
}

static void vpool_seg_debug(vpool_seg_t *seg) {
	kdebugf("segment %9s start=%zx size=%zx\n", vpool_seg_type_to_str(seg->type), seg->start, seg->size);
}

void vpool_debug(vpool_t *vpool) {
	spinlock_acquire(&vpool->lock);
	kdebugf("vpool '%s' dump\n", vpool->name);
	list_foreach (node, &vpool->segments) {
		vpool_seg_t *seg = container_of(node, vpool_seg_t, node);
		vpool_seg_debug(seg);
	}
	spinlock_release(&vpool->lock);
}

void init_vpool(void) {
	zone_init(&vpool_segs_zone, sizeof(vpool_seg_t), "vpool-segs");
	vpool_initialized = true;
	vpool_fill_reserved_segs_pool(0);
}
