#ifndef KERNEL_DEVCLASS_H
#define KERNEL_DEVCLASS_H

#include <kernel/list.h>
#include <kernel/mutex.h>

struct devnode;
struct driver;
typedef struct devclass devclass_t;
typedef struct devclass_link devclass_link_t;

struct devclass {
	mutex_t lock;
	list_node_t node;
	list_t drivers ATTR_GUARDED_BY(&lock);
	const char *name;
	int max_unit ATTR_GUARDED_BY(&lock);
	int major;
	struct devnode **devices ATTR_GUARDED_BY(&lock);
};

struct devclass_link {
	list_node_t driver_node;
	list_node_t devclass_node;
	struct driver *driver;
	devclass_t *devclass;
};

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
devclass_link_t *devclass_add_driver(devclass_t *devclass, struct driver *driver);
void devclass_remove_driver(devclass_t *devclass, devclass_link_t *link);
void init_devclass(void);

#define UNIT_NONE   -1
#define UNIT_ALLOCATE -2

#endif
