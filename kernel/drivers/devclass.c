#include <kernel/zone.h>
#include <kernel/string.h>
#include <kernel/device.h>
#include <kernel/kheap.h>
#include <kernel/bus.h>
#include <kernel/devclass.h>

static rwsem_t devclasses_lock;
static list_t devclasses ATTR_GUARDED_BY(&devclasses_lock);
static zone_t devclasses_zone;

void init_devclass(void) {
	zone_init(&devclasses_zone, sizeof(devclass_t), "devclasses");
}

devclass_t *devclass_get(const char *name) {
	rwsem_acquire_read(&devclasses_lock);
	foreach(node, &devclasses) {
		devclass_t *devclass = container_of(node, devclass_t, node);
		if (!strcmp(devclass->name, name)) {
			rwsem_release_read(&devclasses_lock);
			return devclass;
		}
	}
	rwsem_release_read(&devclasses_lock);
	return NULL;
}

devclass_t *devclass_get_or_create(const char *name) {
	// fast path
	devclass_t *devclass = devclass_get(name);
	if (devclass) return devclass;


	rwsem_acquire_write(&devclasses_lock);

	// we need to recheck to avoid races
	devclass = devclass_get(name);
	if (devclass) goto finish;

	devclass = zone_alloc(&devclasses_zone);
	if (!devclass) goto finish;
	memset(devclass, 0, sizeof(devclass_t));
	devclass->name  = kstrdup(name);
	devclass->major = device_allocate_major();
	list_append(&devclasses, &devclass->node);

finish:
	rwsem_release_write(&devclasses_lock);
	return devclass;
}

devnode_t *devclass_get_device(devclass_t *devclass, int unit) {
	mutex_acquire(&devclass->lock);
	devnode_t *devnode = NULL;
	if (unit == UNIT_NONE) {
		// search any device (ignore unit)
		for (int i = 0; i < devclass->max_unit; i++) {
			devnode = devclass->devices[i];
			if (devnode) break;
		}
	} else if (unit >= 0 && unit < devclass->max_unit) {
		devnode = devclass->devices[unit];
	}
	mutex_acquire(&devclass->lock);
	return devnode;
}

static int devclass_grow_devices(devclass_t *devclass, int unit) {
	mutex_assert_acquired(&devclass->lock);

	// double the size until it fit
	int new_max = devclass->max_unit == 0 ? 1 : 2 * devclass->max_unit;
	while (unit >= new_max) {
		new_max *= 2;
	}
	devnode_t **new_devices = krealloc(devclass->devices, new_max * sizeof(devnode_t *));
	if (!new_devices) return -ENOMEM;
	memset(&new_devices[devclass->max_unit], 0, sizeof(devnode_t *) * (new_max - devclass->max_unit));
	devclass->devices  = new_devices;
	devclass->max_unit = new_max;
	return 0;
}

int devclass_add_device(devclass_t *devclass, devnode_t *devnode, int unit) {
	kassert(unit != UNIT_NONE);

	int ret = 0;
	mutex_acquire(&devclass->lock);

	if (unit == UNIT_ALLOCATE) {
		for (int i = 0; i < devclass->max_unit; i++) {
			if (!devclass->devices[i]) {
				// found
				unit = i;
				break;
			}
		}
		if (unit == UNIT_ALLOCATE) {
			// the whole array is occupied
			unit = devclass->max_unit;
		}
	}
	if (unit >= devclass->max_unit) {
		ret = devclass_grow_devices(devclass, unit);
		if (ret < 0) goto error;
	}
	if (devclass->devices) {
		// unit number busy
		ret = -EBUSY;
		goto error;
	}
	devclass->devices[unit] = devnode;
	ret = unit;

error:
	mutex_release(&devclass->lock);
	return ret;
}

void devclass_remove_device(devclass_t *devclass, devnode_t *devnode) {
	mutex_acquire(&devclass->lock);
	kassert(devnode->unit >= 0 && devnode->unit < devclass->max_unit);
	kassert(devclass->devices[devnode->unit] == devnode);
	devclass->devices[devnode->unit] = NULL;
	devnode->unit     = UNIT_NONE;
	devnode->devclass = NULL;
	mutex_release(&devclass->lock);
}

static int devclass_grow_drivers(devclass_t *devclass) {
	mutex_assert_acquired(&devclass->lock);

	// double the size until it fit
	size_t new_capacity = devclass->drivers_capacity == 0 ? 1 : 2 * devclass->drivers_capacity;
	
	driver_t **new_drivers = krealloc(devclass->drivers, new_capacity * sizeof(driver_t *));
	if (!new_drivers) return -ENOMEM;
	devclass->drivers          = new_drivers;
	devclass->drivers_capacity = new_capacity;
	return 0;
}

int devclass_add_driver(devclass_t *devclass, driver_t *driver) {
	int ret = 0;
	mutex_acquire(&devclass->lock);
	if (devclass->drivers_count >= devclass->drivers_capacity) {
		ret = devclass_grow_drivers(devclass);
		if (ret < 0) goto error;
	}

	devclass->drivers[devclass->drivers_count++] = driver;

error:
	mutex_release(&devclass->lock);
	return ret;
}

void devclass_remove_driver(devclass_t *devclass, driver_t *driver) {
	mutex_acquire(&devclass->lock);
	bool found = false;
	for (size_t i = 0; i < devclass->drivers_count; i++) {
		if (devclass->drivers[i] == driver) {
			if (i != devclass->drivers_count - 1) {
				// swap with last
				devclass->drivers[i] = devclass->drivers[devclass->drivers_count - 1];
			}
			devclass->drivers_count--;
			break;
		}
	}
	kassert(found);
	mutex_release(&devclass->lock);
}
