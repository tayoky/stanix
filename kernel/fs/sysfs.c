#include <kernel/bus.h>
#include <kernel/cmdline.h>
#include <kernel/bootinfo.h>
#include <kernel/device.h>
#include <kernel/kheap.h>
#include <kernel/pmm.h>
#include <kernel/cache.h>
#include <kernel/print.h>
#include <kernel/zone.h>
#include <kernel/string.h>
#include <kernel/sysfs.h>
#include <kernel/vfs.h>
#include <errno.h>

static zone_t sysfs_inodes_zone;
static vfs_inode_ops_t sysfs_inode_ops;
static vfs_fd_ops_t sysfs_fd_ops;

#define INODE_ROOT             1
#define INODE_BLOCK_DIR        2
#define INODE_CHAR_DIR         3
#define INODE_DEVTREE          4
#define INODE_DEVNODE          5
#define INODE_DEVNODE_CHILDREN 6
#define INODE_DEVNODE_INFO     7
#define INODE_KERNEL_DIR       8
#define INODE_ZONE_DIR         9
#define INODE_ZONE             10
#define INODE_RMAN_DIR         11
#define INODE_RMAN             12
#define INODE_KCMDLINE         13
#define INODE_KERNEL_FILE      14
#define INODE_MEM              15

typedef struct static_entry {
	int type;
	int inode;
	const char *name;
} static_entry_t;

#define ENTRY(_type, _inode, _name) {.type = _type, .inode = _inode, .name = _name}

static static_entry_t root_entries[] = {
	ENTRY(S_IFDIR, INODE_BLOCK_DIR, "block"),
	ENTRY(S_IFDIR, INODE_CHAR_DIR, "char"),
	ENTRY(S_IFDIR, INODE_DEVTREE, "devtree"),
	ENTRY(S_IFDIR, INODE_KERNEL_DIR, "kernel"),
	ENTRY(S_IFREG, INODE_MEM, "mem"),
};

static static_entry_t devnode_entries[] = {
	ENTRY(S_IFDIR, INODE_DEVNODE_CHILDREN, "children"),
	ENTRY(S_IFREG, INODE_DEVNODE_INFO,  "info"),
};

static static_entry_t kernel_entries[] = {
	ENTRY(S_IFDIR, INODE_ZONE_DIR,    "zone"),
	ENTRY(S_IFDIR, INODE_RMAN_DIR,    "rman"),
	ENTRY(S_IFREG, INODE_KCMDLINE,    "cmdline"),
	ENTRY(S_IFREG, INODE_KERNEL_FILE, "file"),
};

static sysfs_inode_t *sysfs_new_inode(int type, void *ptr, mode_t mode) {
	sysfs_inode_t *inode = zone_alloc(&sysfs_inodes_zone);
	if (!inode) return NULL;
	memset(inode, 0, sizeof(sysfs_inode_t));
	inode->vnode.ref_count = 1;
	inode->vnode.nlink     = 1;
	inode->vnode.ops       = &sysfs_inode_ops;
	inode->vnode.mode      = mode;
	inode->type            = type;
	inode->ptr             = ptr;

	// allow execute perm only on directories/links
	if (S_ISDIR(inode->vnode.mode)) {
		inode->vnode.mode |= 0555;
	} else if (S_ISLNK(inode->vnode.mode)) {
		inode->vnode.mode |= 0777;
	} else {
		inode->vnode.mode |= 0444;
	}
	return inode;
}

static int sysfs_static_entries_readdir(static_entry_t *entries, size_t entries_count, unsigned long index, struct dirent *dirent) {
	if (index >= entries_count) {
		return -ENOENT;
	}

	strcpy(dirent->d_name, entries[index].name);
	dirent->d_ino = entries[index].inode;
	switch (entries[index].type) {
	case S_IFDIR:
		dirent->d_type = DT_DIR;
		break;
	case S_IFREG:
		dirent->d_type = DT_REG;
		break;
	default:
		dirent->d_type = DT_UNKNOWN;
		break;
	}

	return 0;
}

static sysfs_inode_t *sysfs_static_entries_lookup(static_entry_t *entries, size_t entries_count, const char *name, void *ptr) {
	for (size_t i = 0; i < entries_count; i++) {
		if (!strcmp(entries[i].name, name)) {
			return sysfs_new_inode(entries[i].inode, ptr, entries[i].type);
		}
	}
	return NULL;
}

static int sysfs_lookup(vfs_node_t *vnode, vfs_dentry_t *dentry) {
	sysfs_inode_t *inode       = container_of(vnode, sysfs_inode_t, vnode);
	sysfs_inode_t *child_inode = NULL;
	switch (inode->type) {
	case INODE_ROOT:
		child_inode = sysfs_static_entries_lookup(root_entries, arraylen(root_entries), dentry->name, NULL);
		break;
	case INODE_DEVTREE:
		foreach (node, &devnodes) {
			devnode_t *devnode = container_of(node, devnode_t, list_node);
			if (!strcmp(dentry->name, device_get_name(devnode))) {
				child_inode = sysfs_new_inode(INODE_DEVNODE, devnode, S_IFDIR);
				break;
			}
		}
		break;
	case INODE_DEVNODE:
		child_inode = sysfs_static_entries_lookup(devnode_entries, arraylen(devnode_entries), dentry->name, inode->ptr);
		break;
	case INODE_DEVNODE_CHILDREN:;
		devnode_t *devnode = inode->ptr;
		foreach (node, &devnode->children) {
			devnode_t *child = container_of(node, devnode_t, node);
			if (!child->name) continue;
			// TODO
		}
		break;
	case INODE_KERNEL_DIR:
		child_inode = sysfs_static_entries_lookup(kernel_entries, arraylen(kernel_entries), dentry->name, inode->ptr);
		break;
	case INODE_ZONE_DIR:
		mutex_acquire(&zones_list_lock);
		foreach (node, &zones_list) {
			zone_t *zone = container_of(node, zone_t, node);
			if (!strcmp(zone->name, dentry->name)) {
				child_inode = sysfs_new_inode(INODE_ZONE, zone, S_IFREG);
				break;
			}
		}
		mutex_release(&zones_list_lock);
		break;
	case INODE_RMAN_DIR:
		mutex_acquire(&rmans_list_lock);
		foreach (node, &rmans_list) {
			rman_t *rman = container_of(node, rman_t, node);
			if (!strcmp(rman->name, dentry->name)) {
				child_inode = sysfs_new_inode(INODE_RMAN, rman, S_IFREG);
				break;
			}
		}
		mutex_release(&rmans_list_lock);
		break;
	}
	if (child_inode) {
		child_inode->vnode.superblock = vnode->superblock;
		dentry->inode                 = &child_inode->vnode;
		return 0;
	}
	return -ENOENT;
}

static int sysfs_readdir(vfs_node_t *vnode, unsigned long index, struct dirent *dirent) {
	sysfs_inode_t *inode = container_of(vnode, sysfs_inode_t, vnode);
	if (index < 2) {
		if (index == 0) {
			strcpy(dirent->d_name, ".");
		} else {
			strcpy(dirent->d_name, "..");
		}
		dirent->d_ino  = inode->type;
		dirent->d_type = DT_DIR;
		return 0;
	}
	index -= 2;

	switch (inode->type) {
	case INODE_ROOT:
		return sysfs_static_entries_readdir(root_entries, arraylen(root_entries), index, dirent);
	case INODE_DEVTREE:
		foreach (node, &devnodes) {
			devnode_t *devnode = container_of(node, devnode_t, list_node);
			if (index == 0) {
				strcpy(dirent->d_name, device_get_name(devnode));
				dirent->d_type = DT_DIR;
				return 0;
			}
			index--;
		}
		return -ENOENT;
	case INODE_DEVNODE:
		return sysfs_static_entries_readdir(devnode_entries, arraylen(devnode_entries), index, dirent);
	case INODE_DEVNODE_CHILDREN:;
		devnode_t *devnode = inode->ptr;
		foreach (node, &devnode->children) {
			devnode_t *child = container_of(node, devnode_t, node);
			if (!child->name) continue;
			if (index == 0) {
				strcpy(dirent->d_name, child->name);
				dirent->d_type = DT_LNK;
				return 0;
			}
			index--;
		}
		return -ENOENT;
	case INODE_KERNEL_DIR:
		return sysfs_static_entries_readdir(kernel_entries, arraylen(kernel_entries), index, dirent);
	case INODE_ZONE_DIR:
		mutex_acquire(&zones_list_lock);
		foreach (node, &zones_list) {
			if (index != 0) {
				index--;
				continue;
			}
			zone_t *zone = container_of(node, zone_t, node);
			strcpy(dirent->d_name, zone->name);
			mutex_release(&zones_list_lock);
			dirent->d_type = DT_REG;
			return 0;
		}
		mutex_release(&zones_list_lock);
		return -ENOENT;
	case INODE_RMAN_DIR:
		mutex_acquire(&rmans_list_lock);
		foreach (node, &rmans_list) {
			if (index != 0) {
				index--;
				continue;
			}
			rman_t *rman = container_of(node, rman_t, node);
			strcpy(dirent->d_name, rman->name);
			mutex_release(&rmans_list_lock);
			dirent->d_type = DT_REG;
			return 0;
		}
		mutex_release(&rmans_list_lock);
		return -ENOENT;
	default:
		return -ENOSYS;
	}
}

static int sysfs_open(vfs_fd_t *fd) {
	fd->ops = &sysfs_fd_ops;
	return 0;
}

static void sysfs_cleanup(vfs_node_t *vnode) {
	sysfs_inode_t *inode = container_of(vnode, sysfs_inode_t, vnode);
	zone_free(&sysfs_inodes_zone, inode);
}

static ssize_t sysfs_read(vfs_fd_t *fd, void *buf, off_t offset, size_t count) {
	sysfs_inode_t *inode = container_of(fd->inode, sysfs_inode_t, vnode);
	char str[4096];
	switch (inode->type) {
	case INODE_ZONE:;
		zone_t *zone = inode->ptr;
		sprintf(str, "object size : %zu\n"
					 "slab size : %zu\n"
					 "free count : %zu\n"
					 "partial count : %zu\n"
					 "full count : %zu\n",
				zone->size, zone->slab_size, zone->slabs[ZONE_STATE_FREE].count,
				zone->slabs[ZONE_STATE_PARTIAL].count, zone->slabs[ZONE_STATE_FULL].count);
		break;
	case INODE_RMAN:;
		rman_t *rman = inode->ptr;
		char *ptr = str;
		foreach (node, &rman->segs) {
			rman_seg_t *seg = container_of(node, rman_seg_t, node);
			ptr += sprintf(ptr, "%lx-%lx ", seg->start, seg->start + seg->size);
			if (seg->devnode) {
				ptr += sprintf(ptr, "%s\n", device_get_name(seg->devnode));
			} else {
				ptr += sprintf(ptr, "[free]\n");
			}
		}
		break;
	case INODE_KCMDLINE:
		strcpy(str, kcmdline_get());
		break;
	case INODE_KERNEL_FILE:
		sprintf(str, "disk uuid : %s\n"
			         "part uuid : %s\n",
				bootinfo_get_disk_uuid(),
				bootinfo_get_part_uuid());
		break;
	case INODE_MEM:
		sprintf(str, "total pages count : %zu\n"
					 "usable pages count : %zu\n"
					 "used pages count : %zu\n"
					 "free pages count : %zu\n"
					 "private pages count : %zu\n"
					 "shared pages count : %zu\n"
					 "dirty pages count : %zu\n"
					 "zone pages count : %zu\n"
					 "zone evictable pages count : %zu\n",
				pmm_get_total_pages(),
				pmm_get_usable_pages() - zone_get_evictable_pages(),
				pmm_get_used_pages(),
				pmm_get_free_pages(),
				pmm_get_private_pages(),
				pmm_get_shared_pages(),
				cache_get_dirty_pages(),
				zone_get_used_pages(),
				zone_get_evictable_pages());
		break;
	default:
		return -ENOSYS;
	}

	if ((size_t)offset >= strlen(str)) return 0;
	if (offset + count > strlen(str)) count = strlen(str) - offset;
	memcpy(buf, str + offset, count);
	return count;
}

static vfs_inode_ops_t sysfs_inode_ops = {
	.lookup  = sysfs_lookup,
	.readdir = sysfs_readdir,
	.cleanup = sysfs_cleanup,
	.open    = sysfs_open,
};

static vfs_fd_ops_t sysfs_fd_ops = {
	.read = sysfs_read,
};

static int sysfs_mount(vfs_fd_t *source, const char *target, unsigned long flags, const void *data, vfs_superblock_t **out_superblock) {
	(void)source;
	(void)target;
	(void)flags;
	(void)data;

	vfs_superblock_t *superblock = kmalloc(sizeof(vfs_superblock_t));
	memset(superblock, 0, sizeof(vfs_superblock_t));
	sysfs_inode_t *root   = sysfs_new_inode(INODE_ROOT, NULL, S_IFDIR);
	root->vnode.ref_count = 1;
	superblock->root      = &root->vnode;
	superblock->flags  = VFS_SUPERBLOCK_NO_DCACHE;
	superblock->ref_count = 1;

	*out_superblock = superblock;
	return 0;
}

static vfs_filesystem_t sysfs_filesystem = {
	.name  = "sysfs",
	.mount = sysfs_mount,
};

void init_sysfs(void) {
	kstatusf("init sysfs ...");
	zone_init(&sysfs_inodes_zone, sizeof(sysfs_inode_t), "sysfs-nodes");
	vfs_register_fs(&sysfs_filesystem);
	kok();
}
