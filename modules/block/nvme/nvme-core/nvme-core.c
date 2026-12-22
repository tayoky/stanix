#include <kernel/module.h>
#include <kernel/assert.h>
#include <kernel/slab.h>
#include <module/nvme.h>

static slab_cache_t nvme_commands_slab;

static nvme_queue_t *nvme_device_create_queue(nvme_device_t *device, size_t index, size_t size) {
	kassert(device->controller);
	nvme_driver_t *nvme_driver = container_of(device->controller->driver, nvme_driver_t, driver);
	if (!nvme_driver->create_queue) return ERR2PTR(-ENOTSUP);
	nvme_queue_t *queue = nvme_driver->create_queue(device->controller, device, index, size);
	if (IS_ERR(queue)) return queue;
	list_append(&device->queues, &queue->node);
	return queue;
}

static void nvme_queue_free(nvme_queue_t *queue) {
	nvme_device_t *device = queue->device;
	kassert(device && device->controller);
	nvme_driver_t *nvme_driver = container_of(device->controller->driver, nvme_driver_t, driver);
	list_remove(&device->queues, &queue->node);
	if (!nvme_driver->free_queue) {
		kwarningf("free_queue operation unimplemented for driver '%s', leaking memory\n", nvme_driver->driver.name);
		return;
	}
	nvme_driver->free_queue(device->controller, queue);
}

static int nvme_submit_command(ioreq_t *ioreq) {
	nvme_command_t *nvme_command = container_of(ioreq, nvme_command_t, ioreq);
	nvme_queue_t *queue = nvme_command->queue;
	kassert(queue);
	nvme_device_t *device = queue->device;
	kassert(device && device->controller);
	nvme_driver_t *nvme_driver = container_of(device->controller->driver, nvme_driver_t, driver);
	if (!nvme_driver->submit_nvme_command) return -ENOTSUP;
	int ret = nvme_driver->submit_nvme_command(device->controller, queue, nvme_command);
	if (ret < 0) return ret;
	return 0;
}

static void nvme_free_command(ioreq_t *ioreq) {
	nvme_command_t *nvme_command = container_of(ioreq, nvme_command_t, ioreq);
	iobuf_destroy(&nvme_command->iobuf);
	slab_free(nvme_command);
}

static ioreq_ops_t nvme_command_ops = {
	.submit  = nvme_submit_command,
	.cleanup = nvme_free_command,
};

static nvme_command_t *nvme_queue_create_command(nvme_queue_t *queue, nvme_submission_entry_t *submission) {
	kassert(queue && queue->device && queue->device->controller);
	nvme_driver_t *nvme_driver = container_of(queue->device->controller->driver, nvme_driver_t, driver);
	if (!nvme_driver->submit_nvme_command) return NULL;
	nvme_command_t *command = slab_alloc(&nvme_commands_slab);
	if (!command) return NULL;
	memset(command, 0, sizeof(nvme_command_t));
	command->queue = queue;
	command->submission = *submission;
	command->ioreq.ops = &nvme_command_ops;
	return command;
}

static int nvme_device_init(nvme_device_t *device) {
	nvme_driver_t *nvme_driver = container_of(device->controller->driver, nvme_driver_t, driver);
	if (!nvme_driver->init_controller) return -ENOTSUP;
	return nvme_driver->init_controller(device->controller, device);
}

static void nvme_device_shutdown(nvme_device_t *device) {
	nvme_driver_t *nvme_driver = container_of(device->controller->driver, nvme_driver_t, driver);
	if (!nvme_driver->shutdown_controller) {
		kwarningf("shutdown_controller unimplemented for driver '%s'\n", nvme_driver->driver.name);
		return;
	}
	nvme_driver->shutdown_controller(device->controller, device);
}

void nvme_queue_init(nvme_queue_t *queue, nvme_device_t *device, size_t index, size_t size) {
	queue->device = device;
	queue->index  = index;
	queue->size   = size;
}

nvme_device_t *nvme_create_device(devnode_t *controller, nvme_version_t *version, nvme_cap_t *capabilities) {
	kinfof("NVMe device version %hhu.%hhu\n", version->major, version->minor);
	if (version->major != 1 || version->minor < 3) {
		kwarningf("unsupported NVMe version\n");
		return PTR2ERR(-ENOTSUP);
	}

	static int required_features = NVME_CAP_CSS_ADMIN | NVME_CAP_CSS_IO | NVME_CAP_CSS_NVME;
	if ((capabilities->css & required_features) != required_features) {
		kwarningf("the NVMe device does not support the required features");
		return ERR2PTR(-ENOTSUP);
	}

	nvme_device_t *device = kzalloc(sizeof(nvme_device_t));
	if (!device) return ERR2PTR(-ENOMEM);
	device->controller   = controller;
	device->version      = *version;
	device->capabilities = *capabilities;

	int ret = 0;
	device->admin_queue = nvme_device_create_queue(device, NVME_QUEUE_ADMIN, 32);
	if (IS_ERR(device->admin_queue)) {
		ret = PTR2ERR(device->admin_queue);
		goto free_device;
	}

	ret = nvme_device_init(device);
	if (ret < 0) goto free_admin_queue;
	bus_attach_child(controller, &device->devnode, "nvme", UNIT_NOUNIT);

	return device;
free_admin_queue:
	nvme_queue_free(device->admin_queue);
free_device:
	kfree(device);
	return ERR2PTR(ret);
}

void nvme_device_destroy(nvme_device_t *device) {
	nvme_device_shutdown(device);
	kfree(device);
}

int libnvme_init(int argc, char **argv) {
	(void)argc;
	(void)argv;
	slab_init(&nvme_commands_slab, sizeof(nvme_command_t), "nvme-commands");
	EXPORT(nvme_queue_init);
	EXPORT(nvme_create_device);
	EXPORT(nvme_device_destroy);
	return 0;
}

int libnvme_fini(void) {
	slab_destroy(&nvme_commands_slab);
	UNEXPORT(nvme_queue_init);
	UNEXPORT(nvme_create_device);
	UNEXPORT(nvme_device_destroy);
	return 0;
}

kmodule_t module_meta = {
	.magic       = MODULE_MAGIC,
	.init        = libnvme_init,
	.fini        = libnvme_fini,
	.author      = "tayoky",
	.name        = "libnvme",
	.description = "common NVMe utils",
	.license     = "GPL 3",
};
