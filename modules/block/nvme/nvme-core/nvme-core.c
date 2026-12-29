#include <kernel/module.h>
#include <kernel/assert.h>
#include <kernel/zone.h>
#include <module/nvme.h>

static zone_t nvme_commands_zone;

static int nvme_submit_command(ioreq_t *ioreq) {
	nvme_command_t *command = container_of(ioreq, nvme_command_t, ioreq);
	nvme_device_t *device = command->device;
	nvme_driver_t *nvme_driver = container_of(device->controller->driver, nvme_driver_t, driver);
	if (!nvme_driver->submit_nvme_command) return -ENOTSUP;
	int ret = nvme_driver->submit_nvme_command(device->controller, device, command);
	if (ret < 0) return ret;
	return 0;
}

static void nvme_free_command(ioreq_t *ioreq) {
	nvme_command_t *nvme_command = container_of(ioreq, nvme_command_t, ioreq);
	iobuf_destroy(&nvme_command->iobuf);
	zone_free(&nvme_commands_zone, nvme_command);
}

static ioreq_ops_t nvme_command_ops = {
	.submit  = nvme_submit_command,
	.cleanup = nvme_free_command,
};

static nvme_command_t *nvme_queue_create_command(nvme_device_t *device, nvme_submission_entry_t *submission, int flags) {
	kassert(device && device->controller);
	nvme_driver_t *nvme_driver = container_of(device->controller->driver, nvme_driver_t, driver);
	if (!nvme_driver->submit_nvme_command) return NULL;
	nvme_command_t *command = zone_alloc(&nvme_commands_zone);
	if (!command) return NULL;
	memset(command, 0, sizeof(nvme_command_t));
	command->device     = device;
	command->submission = *submission;
	command->flags      = flags;
	command->ioreq.ops  = &nvme_command_ops;
	return command;
}

nvme_device_t *nvme_create_device(devnode_t *controller, nvme_version_t *version, nvme_cap_t *capabilities) {
	kinfof("NVMe device version %hhu.%hhu\n", version->major, version->minor);
	if (version->major != 1 || version->minor < 3) {
		kwarningf("unsupported NVMe version\n");
		return ERR2PTR(-ENOTSUP);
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

	bus_attach_child(controller, &device->devnode, "nvme", UNIT_NOUNIT);

	return device;
}

void nvme_device_destroy(nvme_device_t *device) {
	bus_delete_child(device->controller, &device->devnode);
	kfree(device);
}

int libnvme_init(int argc, char **argv) {
	(void)argc;
	(void)argv;
	zone_init(&nvme_commands_zone, sizeof(nvme_command_t), "nvme-commands");
	EXPORT(nvme_create_device);
	EXPORT(nvme_device_destroy);
	return 0;
}

int libnvme_fini(void) {
	zone_destroy(&nvme_commands_zone);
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
