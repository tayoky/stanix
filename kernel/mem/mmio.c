#include <kernel/mmio.h>
#include <kernel/mmu.h>
#include <kernel/kmem.h>

volatile void *mmio_map(uintptr_t paddr, size_t size) {
	uintptr_t start = PAGE_ALIGN_DOWN(paddr);
	uintptr_t end   = PAGE_ALIGN_UP(paddr + size);
	void *vstart     = kmem_valloc(end - start);
	if (!vstart) return NULL;
	
	if (mmu_map_pages(mmu_get_addr_space(), (uintptr_t)vstart, start, end - start, MMU_FLAG_GLOBAL | MMU_FLAG_READ | MMU_FLAG_WRITE | MMU_FLAG_UNCACHED | MMU_FLAG_PRESENT) < 0) {
		kmem_vfree(vstart, end - start);
		return NULL;
	}
	return (char*)vstart + (paddr % PAGE_SIZE);
}

void mmio_unmap(volatile void *vaddr, size_t size) {
	uintptr_t vstart = PAGE_ALIGN_DOWN(vaddr);
	uintptr_t vend   = PAGE_ALIGN_UP((uintptr_t)vaddr + size);
	mmu_unmap_pages(mmu_get_addr_space(), vstart, vend - vstart);
	kmem_vfree((void*)vstart, vend - vstart);
}
