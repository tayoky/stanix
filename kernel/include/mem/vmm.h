#ifndef KERNEL_VMM_H
#define KERNEL_VMM_H

#include <kernel/spinlock.h>
#include <kernel/rwsem.h>
#include <kernel/mutex.h>
#include <kernel/avltree.h>
#include <kernel/attributes.h>
#include <kernel/mmu.h>
#include <stdint.h>
#include <stddef.h>

struct vfs_fd;
struct process;

typedef struct vmm_ops vmm_ops_t;
typedef struct vmm_seg vmm_seg_t;
typedef struct vmm_space vmm_space_t;

struct vmm_ops {
	void (*dup)(vmm_seg_t *seg);
	void (*destroy)(vmm_seg_t *seg);
	int (*can_mprotect)(vmm_seg_t *seg, long prot);
	int (*can_split)(vmm_seg_t *seg, uintptr_t cut);
	int (*msync)(vmm_seg_t *seg, uintptr_t start, uintptr_t end, int flags);
	int (*fault)(vmm_seg_t *seg, uintptr_t addr, long prot);
	int (*preload)(vmm_seg_t *seg, uintptr_t addr, size_t size);

	// if VMM_FLAG_IO is not set, is expected to return a new ref to the page
	uintptr_t (*get_page)(vmm_seg_t *seg, uintptr_t addr);
};

// return values for fault ops
#define VMM_FAULT_NOT_HANDLED 0
#define VMM_FAULT_SUCCED      1
#define VMM_FAULT_FAILED     -1

struct vmm_seg {
	avltree_node_t node;  // protected by the space lock
	mutex_t lock;
	vmm_space_t *space; // constant
	uintptr_t start   ATTR_GUARDED_BY(&lock); // and write proctected by the space lock
	uintptr_t end     ATTR_GUARDED_BY(&lock); // and write proctected by the space lock
	long prot         ATTR_GUARDED_BY(&lock);
	long flags;        // constant
	struct vfs_fd *fd; // constant
	void *private_data;
	vmm_ops_t *ops;    // constant
	off_t offset;      // constant
	uintptr_t last_fault_page ATTR_GUARDED_BY(&lock);
	size_t last_fault_size    ATTR_GUARDED_BY(&lock);
	size_t last_fault_counter ATTR_GUARDED_BY(&lock);
};

#define VMM_FLAG_ANONYMOUS 0x01
#define VMM_FLAG_PRIVATE   0x02
#define VMM_FLAG_SHARED    0x04
#define VMM_FLAG_IO        0x08
#define VMM_SIZE(seg) ((seg)->end - (seg)->start)
#define VMM_FLAG_SYNC  0x1
#define VMM_FLAG_ASYNC 0x2

struct vmm_space {
	mmu_space_t addrspace;
	rwsem_t lock;
	avltree_t segs      ATTR_GUARDED_BY(&lock);
	size_t total_size   ATTR_GUARDED_BY(&lock);
	size_t peak_size    ATTR_GUARDED_BY(&lock);
	size_t private_size ATTR_GUARDED_BY(&lock);
	size_t shared_size  ATTR_GUARDED_BY(&lock);
	size_t file_size    ATTR_GUARDED_BY(&lock);
	size_t anon_size    ATTR_GUARDED_BY(&lock);
	atomic_size_t page_faults;
};

// TODO : make this configurable
#define VMM_DEFAULT_FAULT_SIZE 2 * PAGE_SIZE
#define VMM_MAX_FAULT_SIZE 64 * PAGE_SIZE

/**
 * @brief report a seg fault to vmm_seg
 * @param addr the faulting address
 * @param prot the type of fault
 * @return 1 if the fault is handled or 0 if not
 */
int vmm_fault_report(uintptr_t addr, int prot);

/**
 * @brief initalize a new vmm address space
 * @param space the address space to initalize
 */
void vmm_init_space(vmm_space_t *space);

/**
 * @brief destroy a vmm address space
 * @param space the address space to destroy
 */
void vmm_destroy_space(vmm_space_t *space);


/**
 * @brief get the current address space
 * @return the current address space
 */
vmm_space_t *vmm_get_current_space(void);

/**
 * @brief lookup the segment at the specified address in a vmm space
 * @param space the address space to lookup in
 * @param addr the virtual address to lookup
 * @return the segment at this address or NULL if no segment is present
 */
vmm_seg_t *vmm_space_lookup(vmm_space_t *space, uintptr_t addr);

/**
 * @brief mmap memory and create a segment for it into a specfied address space
 */
vmm_seg_t *vmm_space_map(vmm_space_t *space, uintptr_t address, size_t size, long prot, int flags, struct vfs_fd *fd, off_t offset);

/**
 * @brief mmap memory and create a segment for it
 */
static inline vmm_seg_t *vmm_map(uintptr_t address, size_t size, long prot, int flags, struct vfs_fd *fd, off_t offset) {
	return vmm_space_map(vmm_get_current_space(), address, size, prot, flags, fd, offset);
}

/**
 * @brief clone a vmm address space from the parent to the child
 * @param parent the parent address space to clone from
 * @param child the child address space to clone to
 */
int vmm_clone(vmm_space_t *parent, vmm_space_t *child);

/**
 * @brief unmap a segment in a specified address space
 * @param space the address space in which the segment is
 * @param seg the segment to unmap
 */
void vmm_space_unmap(vmm_space_t *space, vmm_seg_t *seg);

/**
 * @brief unmap a segment
 * @param seg the segment to unmap
 */
static inline void vmm_unmap(vmm_seg_t *seg) {
	vmm_space_unmap(vmm_get_current_space(), seg);
}

/**
 * @brief unmap all segment in a range, spliting them if necessary in a specifed address space
 * @param space the address space in which the range is
 * @param start the start of the range
 * @param end the end of the range
 * @return 0 on success or error code on failure
 */
int vmm_space_unmap_range(vmm_space_t *space, uintptr_t start, uintptr_t end);

/**
 * @brief unmap all segment in a range, spliting them if necessary
 * @param start the start of the range
 * @param end the end of the range
 * @return 0 on success or error code on failure
 */
static inline int vmm_unmap_range(uintptr_t start, uintptr_t end) {
	return vmm_space_unmap_range(vmm_get_current_space(), start, end);
}

/**
 * @brief unmap all segments in a specified address space
 * @param space the address space in which to unmap segments
 */
void vmm_space_unmap_all(vmm_space_t *space);

/**
 * @brief unmap all segments
 */
static inline void vmm_unmap_all(void) {
	vmm_space_unmap_all(vmm_get_current_space());
}

/**
 * @brief unmap all segments and reset a specified address space
 * @param space the address space to reset
 */
void vmm_space_reset(vmm_space_t *space);

/**
 * @brief unmap all segments and reset a specified address space
 */
static inline void vmm_reset(void) {
	vmm_space_reset(vmm_get_current_space());
}

/**
 * @brief change the protections flags of a segment in a specfied address space
 * @param space the address space in which the segment is
 * @param seg the segment to change the protection of
 * @param prot the new protection flags
 * @return 0 on success or error code on failure
 */
int vmm_space_chprot(vmm_space_t *space, vmm_seg_t *seg, long prot);

/**
 * @brief change the protections flags of a segment
 * @param seg the segment to change the protection of
 * @param prot the new protection flags
 * @return 0 on success or error code on failure
 */
static inline int vmm_chprot(vmm_seg_t *seg, long prot) {
	return vmm_space_chprot(vmm_get_current_space(), seg, prot);
}

/**
 * @brief change the protections flags of segments in a range, spliting them if necessary in a specfied address space
 * @param space the address space in which the segment is
 * @param start the start of the range
 * @param end the end of the range
 * @param prot the new protection flags
 * @return 0 on success or error code on failure
 */
int vmm_space_chprot_range(vmm_space_t *space, uintptr_t start, uintptr_t end, long prot);

/**
 * @brief change the protections flags of segments in a range, spliting them if necessary
 * @param start the start of the range
 * @param end the end of the range
 * @param prot the new protection flags
 * @return 0 on success or error code on failure
 */
static inline int vmm_chprot_range(uintptr_t start, uintptr_t end, long prot) {
	return vmm_space_chprot_range(vmm_get_current_space(), start, end, prot);
}

/**
 * @brief split a segment in a specfied address space
 * @param space the address space in which the segment is
 * @param seg the segment to split
 * @param cur where to split (must be in the segment's bounds)
 * @param out_seg return a pointer to the newly created sgement (after the current one)
 * @return 0 on success or error code on failure
 */
int vmm_space_split(vmm_space_t *space, vmm_seg_t *seg, uintptr_t cut, vmm_seg_t **out_seg);

/**
 * @brief split a segment in the current address space
 * @param seg the segment to split
 * @param cur where to split (must be in the segment's bounds)
 * @param out_seg return a pointer to the newly created sgement (after the current one)
 * @return 0 on success or error code on failure
 */
static inline int vmm_split(vmm_seg_t *seg, uintptr_t cut, vmm_seg_t **out_seg) {
	return vmm_space_split(vmm_get_current_space(), seg, cut, out_seg);
}

/**
 * @brief flush a segment in a specfied address space to the disk/device
 * @param space the address space in which the segment is
 * @param seg the segment to flush
 * @param start the start of the region to flush (must be in the segment's bounds)
 * @param end the end of the region to flush (must be in the segment's bounds)
 * @param flags the flags to flush with
 * @return 0 on success or error code on failure
 */
int vmm_space_sync(vmm_space_t *space, vmm_seg_t *seg, uintptr_t start, uintptr_t end, int flags);

/**
 * @brief flush a segment to the disk/device
 * @param seg the segment to flush
 * @param start the start of the region to flush (must be in the segment's bounds)
 * @param end the end of the region to flush (must be in the segment's bounds)
 * @param flags the flags to flush with
 * @return 0 on success or error code on failure
 */
static inline int vmm_sync(vmm_seg_t *seg, uintptr_t start, uintptr_t end, int flags) {
	return vmm_space_sync(vmm_get_current_space(), seg, start, end, flags);
}

/**
 * @brief flush segments in a spcefied address space in a range to the disk/device
 * @param start the start of the range
 * @param end the end of the range
 * @param flags the flags to flush with
 * @return 0 on success or error code on failure
 */
int vmm_space_sync_range(vmm_space_t *space, uintptr_t start, uintptr_t end, int flags);

/**
 * @brief flush segments in a range to the disk/device
 * @param start the start of the range
 * @param end the end of the range
 * @param flags the flags to flush with
 * @return 0 on success or error code on failure
 */
static inline int vmm_sync_range(uintptr_t start, uintptr_t end, int flags) {
	return vmm_space_sync_range(vmm_get_current_space(), start, end, flags);
}

void init_vmm(void);

#endif
