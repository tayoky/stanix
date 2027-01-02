#include <kernel/bus.h>
#include <kernel/devclass.h>
#include <kernel/kheap.h>
#include <kernel/zone.h>
#include <kernel/rwsem.h>
#include <errno.h>

static zone_t resources_zone;
static zone_t devnodes_zone;
static devnode_t *root_bus = NULL;
static list_t drivers ATTR_GUARDED_BY(&devnodes_lock);
rwsem_t devnodes_lock;
list_t devnodes;

void bus_set_root(devnode_t *bus) {
	root_bus = bus;
}

devnode_t *bus_get_root(void) {
	return root_bus;
}

static int device_constructor(zone_t *zone, void *ptr) {
	(void)zone;
	memset(ptr, 0, sizeof(devnode_t));
	return 0;
}

void init_bus(void) {
	rwsem_init(&devnodes_lock);
	zone_init(&resources_zone, sizeof(resource_t), "resources");
	zone_init(&devnodes_zone, sizeof(devnode_t), "devnodes");
	devnodes_zone.constructor = device_constructor;
	init_devclass();

	// create root dev
	root_bus = zone_alloc(&devnodes_zone);
	device_set_name(root_bus, "root", UNIT_ALLOCATE);
	list_append(&devnodes, &root_bus->list_node);
	bus_publish_child(NULL, root_bus);
}

static void device_attempt_attach_with(devnode_t *device, driver_t *driver) {
	if (device_has_attached_driver(device)) {
		
		// recurse
		
		foreach (node, &device->children) {
			devnode_t *child = container_of(node, devnode_t, node);
			device_attempt_attach_with(child, driver);
		}
	} else {
		// only try to attach if unattched if unattached
		mutex_acquire(&device->mutex);
		// recheck to avoid races
		if (!device_has_attached_driver(device)) {
			device_attach_driver(device, driver);
		}
		mutex_release(&device->mutex);
	}
}

static void driver_free_links(driver_t *driver) {
	while (!list_is_empty(&driver->bus_links)) {
		devclass_link_t *link = container_of(driver->bus_links.first, devclass_link_t, driver_node);
		list_remove(&driver->bus_links, &link->driver_node);
		devclass_remove_driver(link->devclass, link);
	}
}

int driver_register(driver_t *driver) {
	driver->devclass = devclass_get_or_create(driver->device_name);
	if (!driver->devclass) return -ENOMEM;
	rwsem_acquire_write(&devnodes_lock);
	for (const char **bus_name = driver->buses; bus_name && *bus_name; bus_name++) {
		devclass_t *devclass = devclass_get_or_create(*bus_name);
		if (!devclass) {
			driver_free_links(driver);
			rwsem_release_write(&devnodes_lock);
			return -ENOMEM;
		}
	}
	list_append(&drivers, &driver->node);
	// try this driver on already existing devnodes
	device_attempt_attach_with(root_bus, driver); 
	rwsem_release_write(&devnodes_lock);
	kinfof("registered driver %s\n", driver->name);
	return 0;
}

int driver_unregister(driver_t *driver) {
	rwsem_acquire_write(&devnodes_lock);
	driver_free_links(driver);
	list_remove(&drivers, &driver->node);
	rwsem_release_write(&devnodes_lock);
	return 0;
}

devnode_t *device_get(const char *name, int unit) {
	devclass_t *devclass = devclass_get(name);
	if (!devclass) return NULL;
	return devclass_get_device(devclass, unit);
}

static void device_print_name(devnode_t *devnode, char *buf, size_t size) {
	if (devnode->unit == UNIT_NONE) {
		snprintf(buf, size, "%s", devnode->devclass->name);
	} else {
		snprintf(buf, size, "%s%d", devnode->devclass->name, devnode->unit);
	}
}

static void device_generate_cached_name(devnode_t *devnode) {
	mutex_assert_acquired(&devnode->mutex);
	device_print_name(devnode, devnode->cached_name, sizeof(devnode->cached_name));
}

static int device_set_devclass(devnode_t *device, devclass_t *devclass, int unit) {
	mutex_assert_acquired(&device->mutex);
	if (device->devclass == devclass && (device->unit == unit || unit == UNIT_ALLOCATE)) {
		return 0;
	}
	int ret = devclass_add_device(devclass, device, unit);
	if (ret < 0) return ret;
	
	// remove old devclass
	if (device->devclass) {
		devclass_remove_device(device->devclass, device);
	}
	device->devclass = devclass;
	device->unit     = ret;
	device_generate_cached_name(device);
	return 0;
}

int bus_identify_driver(devnode_t *bus, driver_t *driver) {
	if (!driver->identify) return 0;
	return driver->identify(bus, driver);
}

int bus_identify_children(devnode_t *bus) {
	rwsem_acquire_write(&devnodes_lock);
	mutex_acquire(&bus->mutex);
	int ret = 0;
	// FIXME : race
	list_foreach (node, &bus->devclass->drivers) {
		devclass_link_t *link = container_of(node, devclass_link_t, devclass_node);
		ret = bus_identify_driver(bus, link->driver);
		if (ret < 0) break;
	}
	mutex_release(&bus->mutex);
	rwsem_release_write(&devnodes_lock);
	return ret;
}

devnode_t *bus_add_child(devnode_t *bus, void *properties, const char *name, int unit) {
	devnode_t *child = zone_alloc(&devnodes_zone);
	if (!child) return NULL;

	rwsem_acquire_write(&devnodes_lock);
	mutex_acquire(&child->mutex);
	child->parent     = bus;
	child->properties = properties;
	if (name) {
		kassert(unit != UNIT_NONE);
		child->devclass = devclass_get_or_create(name);
		if (!child->devclass) goto error;
		child->unit = devclass_add_device(child->devclass, child, unit);
		if (child->unit < 0) goto error;
		child->flags |= DEVNODE_FIXEDNAME;
		device_generate_cached_name(child);
	} else {
		child->unit = UNIT_NONE;
	}
	list_append(&bus->children, &child->node);
	list_append(&devnodes, &child->list_node);

	kinfof("added device %p(%s) child of %p(%s)\n", child, device_get_name(child), bus, device_get_name(bus));
	mutex_release(&child->mutex);
	rwsem_release_write(&devnodes_lock);

	return child;

error:
	mutex_release(&child->mutex);
	rwsem_release_write(&devnodes_lock);
	zone_free(&devnodes_zone, child);
	return NULL;
}

static void device_free_resource_descs(devnode_t *device) {
	list_node_t *node = device->resource_descs.first;
	while (node) {
		resource_desc_t *desc = container_of(node, resource_desc_t, node);
		node = node->next;
		bus_detach_resource_desc(device, desc);
		resource_desc_free(desc);
	}
}

int bus_delete_child(devnode_t *bus, devnode_t *child) {
	kassert(child->parent == bus);

	int ret = 0;
	rwsem_acquire_write(&devnodes_lock);

	// make sure all children are deleted
	ret = bus_delete_children(child);
	if (ret < 0) goto error;
	
	ret = device_detach_driver(child);
	if (ret < 0) goto error;

	device_free_resource_descs(child);
	if (child->devclass) {
		devclass_remove_device(child->devclass, child);
	}
	list_remove(&devnodes, &child->list_node);
	list_remove(&bus->children, &child->node);

	zone_free(&devnodes_zone, child);

error:
	rwsem_release_write(&devnodes_lock);
	return ret;
}

int bus_delete_children(devnode_t *bus) {
	int ret = 0;
	rwsem_acquire_write(&devnodes_lock);
	while (!list_is_empty(&bus->children)) {
		devnode_t *child = container_of(bus->children.first, devnode_t, node);
		ret = bus_delete_child(bus, child);
		if (ret < 0) break;
	}
	rwsem_release_write(&devnodes_lock);
	return ret;
}

void bus_publish_child(devnode_t *bus, devnode_t *child) {
	kassert(child->parent == bus);
	(void)bus;
	child->flags |= DEVNODE_PUBLISHED;
	device_attach_driver_auto(child);
}

static resource_t *__helper_bus_allocate_resource(devnode_t *bus, devnode_t *devnode, resource_request_t *request, int rid) {
	BUS_UPWARD_OP(bus, allocate_resource, devnode, request, rid);
	return ERR2PTR(-EINVAL);
}

resource_t *bus_allocate_resource(devnode_t *bus, devnode_t *devnode, resource_request_t *request, int rid) {
	// maybee we already have a resource for this rid
	resource_t *resource = device_get_resource(devnode, request->flags, rid);
	if (resource) {
		return resource;
	}

	// maybee we have a desc for this rid
	resource_desc_t *desc = device_get_resource_desc(devnode, request->flags, rid);
	int flags = request->flags;
	if (desc) {
		if (request->start == RESOURCE_ANY_START) {
			request->start = desc->request.start;
		}
		if (request->end == RESOURCE_ANY_END) {
			request->end = desc->request.end;
		}
		if (request->size == RESOURCE_ANY_SIZE) {
			request->size = desc->request.size;
		}
		if (request->align == RESOURCE_ANY_ALIGN) {
			request->align = desc->request.align;
		}
		if (request->bound == RESOURCE_ANY_BOUND) {
			request->bound = desc->request.bound;
		}
		request->flags |= desc->request.flags & ~RESOURCE_TYPE;
	} else if (rid != RID_NONE) {
		// no desc for this rid
		return ERR2PTR(-ENOENT);
	}
	request->flags &= ~RESOURCE_ACTIVE;
	resource = __helper_bus_allocate_resource(bus, devnode, request, rid);
	if (IS_ERR(resource)) {
		return resource;
	}
	kassert(resource->rid == rid);
	if (flags & RESOURCE_ACTIVE) {
		int ret = bus_activate_resource(bus, devnode, resource);
		if (ret < 0) {
			bus_release_resource(bus, devnode, resource);
			return ERR2PTR(ret);
		}
	}
	return resource;
}

int bus_release_resource(devnode_t *bus, devnode_t *devnode, resource_t *resource) {
	if (!resource || IS_ERR(resource)) return -EINVAL;
	if (resource->flags & RESOURCE_ACTIVE) {
		bus_deactivate_resource(bus, devnode, resource);
	}
	BUS_UPWARD_OP(bus, release_resource, devnode, resource);
	return 0;
}

static int driver_support_bus(driver_t *driver, devclass_t *bus_type) {
	for (const char **current = driver->buses; current && *current; current++) {
		if (!strcmp(*current, bus_type->name)) {
			return 1;
		}
	}
	return 0;
}

int device_probe_driver(devnode_t *device, driver_t *driver) {
	mutex_acquire(&device->mutex);
	if (!(device->flags & DEVNODE_PUBLISHED)) {
		mutex_release(&device->mutex);
		return -EINVAL;
	}
	if (device->flags & DEVNODE_FIXEDNAME) {
		// the driver must have a matching devclass
		if (device->devclass != driver->devclass) {
			goto notsup;
		}
	} else if (device->parent && !driver_support_bus(driver, device->parent->devclass)) {
		goto notsup;
	}
	if (!driver->attach) {
		goto notsup;
	}

	if (driver->probe) {
		if (!driver->probe(device)) goto notsup;
	} else {
		// the driver uses fixed name
		if (!(device->flags & DEVNODE_FIXEDNAME)) goto notsup;
	}
	mutex_release(&device->mutex);
	return 0;

notsup:
	mutex_release(&device->mutex);
	return -ENOTSUP;
}

int device_attach_driver(devnode_t *device, driver_t *driver) {
	int ret = 0;
	mutex_acquire(&device->mutex);
	if (!driver) {
		ret = -EINVAL;
		goto error;
	}

	// does the driver support the device ?
	if (device_probe_driver(device, driver) < 0) {
		ret = -ENOTSUP;
		goto error;
	}
	
	if (device_has_attached_driver(device)) {
		// a driver already control this device
		if (device->driver->priority >= driver->priority) {
			// the old driver is already better
			ret = -EBUSY;
			goto error;
		} else {
			// replace the old driver
			device_detach_driver(device);
		}
	}

	// setup a default name acording to the name specified on the driver
	ret = device_set_devclass(device, driver->devclass, UNIT_ALLOCATE);
	if (ret < 0) goto error;

	// the driver is compatible with the device
	device->private = NULL;
	if (driver->private_size) {
		// the driver want us to allocate it's private data
		device->private = kmalloc(driver->private_size);
		if (!device->private) {
			ret = -ENOMEM;
			goto error;
		}
		memset(device->private, 0, driver->private_size);
	}
	device->driver = driver;
	ret = driver->attach(device);
	if (ret < 0) {
		if (driver->private_size) {
			kfree(device->private);
		}
		device->driver = NULL;
	} else {
		kinfof("attached driver %s to device %p(%s)\n", driver->name, device, device_get_name(device));
	}
error:
	mutex_release(&device->mutex);
	return ret;
}

int device_attach_driver_auto(devnode_t *device) {
	driver_t *best = NULL;
	int best_priority = 0;
	mutex_acquire(&device->mutex);
	foreach (node, &drivers) {
		driver_t *driver = container_of(node, driver_t, node);
		if (driver->priority >= best_priority && device_probe_driver(device, driver) >= 0) {
			best = driver;
			best_priority = driver->priority;
		}
	}
	device_attach_driver(device, best);
	mutex_release(&device->mutex);
	return 0;
}

static const char *resource2str(resource_t *resource) {
	switch (resource->flags & RESOURCE_TYPE) {
	case RESOURCE_IRQ:
		return "IRQ";
	case RESOURCE_IOPORT:
		return "IOPORT";
	case RESOURCE_DMA:
		return "DMA";
	case RESOURCE_MEMORY:
		return "MEMORY";
	default:
		return "UNKNOW";
	}
}

static void device_release_resources(devnode_t *device) {
	list_node_t *node = device->resources.first;
	while (node) {
		resource_t *resource = container_of(node, resource_t, node);
		node = node->next;
		if (device->driver) {
			kwarningf("driver %s leaked resource %s rid=%d on device %p(%s)\n", device->driver->name, resource2str(resource), resource->rid, device, device_get_name(device));
		}
		device_release_resource(device, resource);
	}
}

int device_detach_driver(devnode_t *device) {
	mutex_acquire(&device->mutex);
	if (!device_has_attached_driver(device)) {
		return 0;
	}
	if (!device->driver->detach) {
		kwarningf("driver %s cannot be detached\n", device->driver->name);
		mutex_release(&device->mutex);
		return -ENOTSUP;
	}
	device->driver->detach(device);

	kinfof("detached driver %s from device %p(%s)\n", device->driver->name, device, device_get_name(device));

	// detach device
	if (device->device) {
		device->device->devnode = NULL;
		device->device = NULL;
	}

	// cleanup resources in case the driver forgot
	device_release_resources(device);

	if (device->driver->private_size) {
		kfree(device->private);
	}
	device->driver = NULL;
	mutex_release(&device->mutex);
	return 0;
}

int device_set_name(devnode_t *device, const char *name, int unit) {
	kassert(unit != UNIT_NONE);
	mutex_acquire(&device->mutex);
	devclass_t *devclass = devclass_get_or_create(name);
	if (!devclass) {
		mutex_release(&device->mutex);
		return -ENOMEM;
	}
	int ret = device_set_devclass(device, devclass, unit);
	mutex_release(&device->mutex);
	return ret;
}

char *device_get_dup_name(devnode_t *device) {
	mutex_acquire(&device->mutex);
	size_t len = strlen(device->devclass->name) + 16;
	char *name = kmalloc(len);
	if (name) device_print_name(device, name, len);
	mutex_release(&device->mutex);
	return name;
}
