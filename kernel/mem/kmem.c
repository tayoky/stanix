#include <kernel/kmem.h>
#include <kernel/page.h>
#include <kernel/vpool.h>
#include <kernel/mmu.h>

static vpool_t kmem_vpool;

void init_kmem(void) {
	vpool_init(&kmem_vpool, "kmem", PAGE_SIZE, 4);
	// TODO : vpool_add
}

void *kmem_valloc_flags(size_t size, int flags) {
	// TODO : communicate the flags
	uintptr_t ptr = vpool_alloc(&kmem_vpool, PAGE_ALIGN_UP(size), VPOOL_ALLOC_BEST_FIT);
	if (ptr == VMEM_ALLOC_FAILED) return NULL;
	return (void*)ptr;
}

void kmem_vfree(void *ptr, size_t size) {
	if (!ptr || size == 0) return;
	vpool_free(&kmem_vpool, (uintptr_t)ptr, PAGE_ALIGN_UP(size));
}

void *kmem_alloc_flags(size_t size, int flags) {
	size = PAGE_ALIGN_UP(size);
	void *ptr = kmem_valloc_flags(size, flags);
	if (!ptr) return NULL;

	if (mmu_allocate_and_map_pages(mmu_get_addr_space(), (uintptr_t)ptr, size) < 0) {
		kmem_vfree(ptr, size);
		return NULL;
	}
#ifdef ENABLE_POISON
	memset(ptr, 0xaa, size);
#endif;
	return ptr;
}

void kmem_free(void *ptr, size_t size) {
	if (!ptr || size == 0) return;
	size = PAGE_ALIGN_UP(size);
	mmu_unmap_and_release_pages(mmu_get_addr_space(), (uintptr_t)ptr, size);
	kmem_vfree(ptr, size);
}
