#include <kernel/module.h>
#include <kernel/assert.h>
#include <kernel/zone.h>
#include <module/nvme.h>

static zone_t nvme_commands_zone;

static int nvme_submit_command(ioreq_t *ioreq) {
	nvme_command_t *command = container_of(ioreq, nvme_command_t, ioreq);
	devnode_t *devnode = command->devnode;
	nvme_driver_t *nvme_driver = container_of(devnode->parent->driver, nvme_driver_t, driver);
	if (!nvme_driver->submit_nvme_command) return -ENOTSUP;
	int ret = nvme_driver->submit_nvme_command(devnode->parent, devnode, command);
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

static nvme_command_t *nvme_create_command(devnode_t *devnode, nvme_submission_entry_t *submission, int flags) {
	kassert(devnode && devnode->parent);
	nvme_driver_t *nvme_driver = container_of(devnode->parent->driver, nvme_driver_t, driver);
	if (!nvme_driver->submit_nvme_command) return NULL;
	nvme_command_t *command = zone_alloc(&nvme_commands_zone);
	if (!command) return NULL;
	memset(command, 0, sizeof(nvme_command_t));
	command->devnode    = devnode;
	command->submission = *submission;
	command->flags      = flags;
	command->ioreq.ops  = &nvme_command_ops;
	return command;
}

devnode_t *nvme_create_device(devnode_t *controller, nvme_version_t *version, nvme_cap_t *capabilities) {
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

	nvme_properties_t *properties = kzalloc(sizeof(nvme_properties_t));
	if (!properties) return ERR2PTR(-ENOMEM);
	properties->version      = *version;
	properties->capabilities = *capabilities;

	devnode_t *child = bus_add_child(controller, properties, "nvme", UNIT_ALLOCATE);
	if (!child) {
		kfree(properties);
		return ERR2PTR(-ENOMEM);
	}

	return child;
}

void nvme_destroy_device(devnode_t *devnode) {
	nvme_properties_t *properties = devnode->properties;
	kfree(properties);
	devnode->properties = NULL;
}

int libnvme_init(int argc, char **argv) {
	(void)argc;
	(void)argv;
	zone_init(&nvme_commands_zone, sizeof(nvme_command_t), "nvme-commands");
	EXPORT(nvme_create_device);
	EXPORT(nvme_destroy_device);
	return 0;
}

int libnvme_fini(void) {
	zone_destroy(&nvme_commands_zone);
	UNEXPORT(nvme_create_device);
	UNEXPORT(nvme_destroy_device);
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
