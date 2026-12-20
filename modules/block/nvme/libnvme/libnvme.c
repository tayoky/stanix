#include <kernel/module.h>
#include <kernel/assert.h>
#include <kernel/slab.h>
#include <module/nvme.h>

static slab_cache_t nvme_commands_slab;

nvme_queue_t *nvme_device_create_admin_queue(nvme_device_t *device, size_t size) {
	kassert(device->controller);
	nvme_driver_t *nvme_driver = container_of(device->controller->driver, nvme_driver_t, driver);
	if (!nvme_driver->create_admin_queue) return ERR2PTR(-ENOTSUP);
	return nvme_driver->create_admin_queue(device->controller, device, size);
}

nvme_queue_t *nvme_device_create_io_queue(nvme_device_t *device, size_t size) {
	kassert(device->controller);
	nvme_driver_t *nvme_driver = container_of(device->controller->driver, nvme_driver_t, driver);
	if (!nvme_driver->create_io_queue) return ERR2PTR(-ENOTSUP);
	return nvme_driver->create_io_queue(device->controller, device, size);
}

void nvme_queue_free(nvme_queue_t *queue) {
	nvme_device_t *device = queue->device;
	kassert(device && device->controller);
	nvme_driver_t *nvme_driver = container_of(device->controller->driver, nvme_driver_t, driver);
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
	// TODO : put submissions in pending
	int ret = nvme_driver->submit_nvme_command(device->controller, queue, nvme_command);
	if (ret < 0) return ret;
	list_append(&queue->active_commands, &nvme_command->node);
	return 0;
}

static void nvme_finish_command(ioreq_t *ioreq) {
	// TODO : submit pending submissions ??
	nvme_command_t *nvme_command = container_of(ioreq, nvme_command_t, ioreq);
	nvme_queue_t *queue = nvme_command->queue;
	kassert(queue);
	list_remove(&queue->active_commands, &nvme_command->node);
}

static void nvme_free_command(ioreq_t *ioreq) {
	nvme_command_t *nvme_command = container_of(ioreq, nvme_command_t, ioreq);
	iobuf_destroy(&nvme_command->iobuf);
	slab_free(nvme_command);
}

static ioreq_ops_t nvme_command_ops = {
	.submit  = nvme_submit_command,
	.finish  = nvme_finish_command,
	.cleanup = nvme_free_command,
};

nvme_command_t *nvme_queue_create_command(nvme_queue_t *queue, nvme_submission_entry_t *submission) {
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

nvme_command_t *nvme_queue_get_command(nvme_queue_t *queue, nvme_command_id_t command_id) {
	foreach (node, &queue->active_commands) {
		nvme_command_t *command = container_of(node, nvme_command_t, node);
		if (command->submission.command_id == command_id) return command;
	}
	foreach (node, &queue->pending_commands) {
		nvme_command_t *command = container_of(node, nvme_command_t, node);
		if (command->submission.command_id == command_id) return command;
	}
	return NULL;
}

void nvme_queue_init(nvme_queue_t *queue, nvme_device_t *device, size_t size) {
	list_init(&queue->active_commands);
	list_init(&queue->pending_commands);
	queue->active_commands_count = 0;
	queue->device = device;
	queue->size   = size;
}

nvme_device_t *nvme_create_device(devnode_t *controller, nvme_version_t *version, nvme_cap_t *capabilities) {
	nvme_device_t *device = kmalloc(sizeof(nvme_device_t));
	if (!device) return NULL;
	memset(device, 0, sizeof(nvme_device_t));
	device->controller   = controller;
	device->version      = *version;
	device->capabilities = *capabilities;
	bus_attach_child(controller, &device->devnode, NULL, UNIT_NOUNIT);
	return device;
}

int libnvme_init(int argc, char **argv) {
	(void)argc;
	(void)argv;
	slab_init(&nvme_commands_slab, sizeof(nvme_command_t), "nvme-commands");
	EXPORT(nvme_device_create_admin_queue);
	EXPORT(nvme_device_create_io_queue);
	EXPORT(nvme_queue_free);
	EXPORT(nvme_queue_create_command);
	EXPORT(nvme_queue_get_command);
	EXPORT(nvme_queue_init);
	EXPORT(nvme_create_device);
	return 0;
}

int libnvme_fini(void) {
	slab_destroy(&nvme_commands_slab);
	UNEXPORT(nvme_device_create_admin_queue);
	UNEXPORT(nvme_device_create_io_queue);
	UNEXPORT(nvme_queue_free);
	UNEXPORT(nvme_queue_create_command);
	UNEXPORT(nvme_queue_get_command);
	UNEXPORT(nvme_queue_init);
	UNEXPORT(nvme_create_device);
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
