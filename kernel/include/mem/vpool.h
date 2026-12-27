#ifndef KERNEL_VPOOL_H
#define KERNEL_VPOOL_H

#include <kernel/list.h>
#include <kernel/mutex.h>
#include <stddef.h>
#include <limits.h>

typedef struct vpool_seg {
	list_node_t node;
	union {
		list_node_t freelist_node;
		list_node_t hashmap_node;
	};
	uintptr_t start;
	size_t size;
	int type;
} vpool_seg_t;

#define VPOOL_SEG_ALLOCATED 1
#define VPOOL_SEG_FREE      2

#define VPOOL_FREELISTS_COUNT (sizeof(size_t) * CHAR_BIT)
#define VPOOL_HASHMAP_SIZE 32

typedef struct vpool {
	mutex_t lock;
	list_t segments;
	list_t freelists[VPOOL_FREELISTS_COUNT];
	list_t hashmap[VPOOL_HASHMAP_SIZE]; // TODO : dynamic hashmap
	vpool_seg_t *cursor;
	const char *name;
	size_t quantum;
	size_t qcache_max;
} vpool_t;

typedef struct vpool_alloc_spec {
	size_t alignment;
	size_t phase;     // must be less alignment
	size_t bound;     // must be a multiple of alignment
	size_t start;
	size_t end;
} vpool_alloc_spec_t;

#define VPOOL_ALLOC_FAST_FIT 1
#define VPOOL_ALLOC_BEST_FIT 2
#define VPOOL_ALLOC_NEXT_FIT 3

#define VPOOL_ALLOC_FAILED ((size_t)-1)
#define VPOOL_ALLOC_ZERO   ((size_t)-2) // returned for allocations of size 0

void vpool_init(vpool_t *vpool, const char *name, size_t quantum, size_t qcache_max);
void vpool_destroy(vpool_t *vpool);
int vpool_add(vpool_t *vpool, uintptr_t start, uintptr_t end);

uintptr_t vpool_alloc_spec(vpool_t *vpool, size_t size, vpool_alloc_spec_t *spec, int type);

static inline uintptr_t vpool_alloc(vpool_t *vpool, size_t size, int type) {
	return vpool_alloc_spec(vpool, size, NULL, type);
}

void vpool_free(vpool_t *vpool, uintptr_t base, size_t size);
void vpool_debug(vpool_t *vpool);

void init_vpool(void);
#endif
