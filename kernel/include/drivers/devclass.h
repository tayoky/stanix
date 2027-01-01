#ifndef KERNEL_DEVCLASS_H
#define KERNEL_DEVCLASS_H

#include <kernel/list.h>
#include <kernel/mutex.h>

struct devnode;
struct driver;

typedef struct devclass {
	mutex_t lock;
	list_node_t node;
	const char *name;
	int max_unit ATTR_GUARDED_BY(&lock);
	int major;
	size_t drivers_capacity ATTR_GUARDED_BY(&lock);
	size_t drivers_count ATTR_GUARDED_BY(&lock);
	struct devnode **devices ATTR_GUARDED_BY(&lock);
	struct driver  **drivers ATTR_GUARDED_BY(&lock);
} devclass_t;

/**
 * @brief get a devclass by name
 * @param name the name of the devclass
 * @return the devclass if it exist or NULL
 */
devclass_t *devclass_get(const char *name);

devclass_t *devclass_get_or_create(const char *name);
struct devnode *devclass_get_device(devclass_t *devclass, int unit);
int devclass_add_device(devclass_t *devclass, struct devnode *devnode, int unit);
void devclass_remove_device(devclass_t *devclass, struct devnode *devnode);
int devclass_add_driver(devclass_t *devclass, struct driver *driver);
void devclass_remove_driver(devclass_t *devclass, struct driver *driver);
void init_devclass(void);

#define UNIT_NONE   -1
#define UNIT_ALLOCATE -2

#endif
