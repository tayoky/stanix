#include <kernel/kmem.h>
#include <kernel/page.h>
#include <kernel/vpool.h>
#include <kernel/config.h>
#include <kernel/mmu.h>

#define KMEM_CODE_MMU_FLAGS MMU_FLAG_PRESENT | MMU_FLAG_READ | MMU_FLAG_EXEC  | MMU_FLAG_GLOBAL
#define KMEM_DATA_MMU_FLAGS MMU_FLAG_PRESENT | MMU_FLAG_READ | MMU_FLAG_WRITE | MMU_FLAG_GLOBAL

static vpool_t kmem_vpool;

void init_kmem(void) {
	vpool_init(&kmem_vpool, "kmem", PAGE_SIZE, 4);
	vpool_add(&kmem_vpool, MEM_KMEM_START, MEM_KMEM_END);
}

// GCC's analyser completely freaks out on this function
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wanalyzer-malloc-leak"
void *kmem_valloc_flags(size_t size, int flags) {
	// TODO : communicate the flags
	if (size == 0) return NULL;
	uintptr_t ptr = vpool_alloc(&kmem_vpool, PAGE_ALIGN_UP(size), VPOOL_ALLOC_BEST_FIT);
	if (ptr == VPOOL_ALLOC_FAILED) return NULL;
	return (void*)ptr;
}
#pragma GCC diagnostic pop

void kmem_vfree(void *ptr, size_t size) {
	if (!ptr || size == 0) return;
	vpool_free(&kmem_vpool, (uintptr_t)ptr, PAGE_ALIGN_UP(size));
}

void *kmem_alloc_flags(size_t size, int flags) {
	size = PAGE_ALIGN_UP(size);
	void *ptr = kmem_valloc_flags(size, flags);
	if (!ptr) return NULL;

	if (mmu_allocate_and_map_pages(mmu_get_addr_space(), (uintptr_t)ptr, size, KMEM_DATA_MMU_FLAGS) < 0) {
		kmem_vfree(ptr, size);
		return NULL;
	}
#ifdef ENABLE_POISON
	memset(ptr, 0xaa, size);
#endif
	vpool_debug(&kmem_vpool);
	return ptr;
}

void kmem_free(void *ptr, size_t size) {
	if (!ptr || size == 0) return;
	size = PAGE_ALIGN_UP(size);
	mmu_unmap_and_release_pages(mmu_get_addr_space(), (uintptr_t)ptr, size);
	kmem_vfree(ptr, size);
}
