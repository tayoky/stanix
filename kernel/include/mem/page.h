#ifndef KERNEL_PAGE_H
#define KERNEL_PAGE_H

#include <limits.h> //to get PAGE_SIZE
#include <stdint.h>

#define PAGE_SHIFT  12

#define PAGE_ALIGN_DOWN(address) ((uintptr_t)(address)/PAGE_SIZE * PAGE_SIZE)
#define PAGE_ALIGN_UP(address)  (((uintptr_t)(address) + PAGE_SIZE -1)/PAGE_SIZE * PAGE_SIZE)
#define PAGE_DIV_UP(address)  (((uintptr_t)(address) + PAGE_SIZE -1)/PAGE_SIZE)


#define PAGE2PFN(page) (((uintptr_t)page) / PAGE_SIZE)
#define PFN2PAGE(pfn)  (((uintptr_t)pfn) * PAGE_SIZE)
#define PAGE_INVALID ((1UL << 54) - PAGE_SIZE)
#define PFN_INVALID PAGE2PFN(PAGE_INVALID)

#define KERNEL_STACK_SIZE (32 * 1024)
#define USER_STACK_SIZE 256 * PAGE_SIZE
#define USER_STACK_BOTTOM USER_STACK_TOP - USER_STACK_SIZE
#define USER_STACK_TOP 0x80000000000

// memory regions
#define MEM_USERSPACE_END 0x7FFFFFFFFFFFF
#define MEM_PAGES_START   0xfffff00000000000
#define MEM_KHEAP_START   0xfffffe8000000000
#define MEM_KERNEL_START  0xffffffff80000000
#define MEM_MODULE_START  0xffffffffa0000000
#define MEM_KMEM_START    0xffffffffb0000000
#define MEM_KMEM_END      0xfffffffff0000000

#endif
