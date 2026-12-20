#include <kernel/module.h>
#include <kernel/print.h>
#include <kernel/vfs.h>
#include <kernel/paging.h>
#include <kernel/resource.h>
#include <kernel/bus.h>
#include <module/nvme.h>
#include <module/pci.h>
#include <errno.h>

typedef struct nvme_controller_queue {
	nvme_queue_t queue;
	uintptr_t address;
} __attribute__((packed)) nvme_controller_queue_t;

typedef struct nvme_regs {
	nvme_cap_t capabilities;
	nvme_version_t version;
	uint32_t interrupt_mask_set;
	uint32_t interrupt_mask_clear;
	uint32_t controller_configuration;
	uint32_t reserved;
	uint32_t controller_status;
	uint32_t admin_queue_attr;
	uint64_t admin_submission_queue;
	uint64_t admin_completion_queue;
} __attribute__((packed)) nvme_regs_t;

typedef struct nvme_controller {
	resource_t *mmio;
	resource_t *irq;
	volatile nvme_regs_t *regs;
	void *irq_handler;
} nvme_controller_t;

static int nvme_controller_check(devnode_t *devnode) {
	pci_dev_t *pci_dev = container_of(devnode, pci_dev_t, devnode);
	if (pci_dev->class == 1 && pci_dev->subclass == 8) {
		kdebugf("found nvme controller on %d:%d:%d\n", pci_dev->bus, pci_dev->device, pci_dev->function);
		return 1;
	}
	return 0;
}

static int nvme_controller_probe(devnode_t *devnode) {
	// TODO : enable bus mastering and stuff
	nvme_controller_t *controller = devnode->private;

	controller->mmio = device_allocate_simple_resource(devnode, RESOURCE_MEMORY | RESOURCE_ACTIVE, PCI_RID_BAR0);
	if (IS_ERR(controller->mmio)) {
		return PTR2ERR(controller->mmio);
	}
	controller->regs = resource_get_vaddr(controller->mmio);

	kinfof("NVMe controller version %hhu.%hhu\n", controller->regs->version.major, controller->regs->version.minor);
	return -ENOSYS;
}

static void nvme_controller_detach(devnode_t *devnode) {
	nvme_controller_t *controller = devnode->private;
	device_release_resource(devnode, controller->mmio);
}

static nvme_driver_t nvme_controller_driver = {
	.driver = {
		.name  = "NVMe controller",
		.device_name  = "nvme_controller",
		.buses        = BUSES("pci"),
		.check  = nvme_controller_check,
		.probe  = nvme_controller_probe,
		.detach = nvme_controller_detach,
		.private_size = sizeof(nvme_controller_t),
	}
};

int nvme_controller_init(int argc, char **argv) {
	(void)argc;
	(void)argv;

	return driver_register(&nvme_controller_driver.driver);
}

int nvme_controller_fini(void) {
	return driver_unregister(&nvme_controller_driver.driver);
}

kmodule_t module_meta = {
	.magic = MODULE_MAGIC,
	.init = nvme_controller_init,
	.fini = nvme_controller_fini,
	.author = "tayoky",
	.name = "nvme-controller",
	.description = "driver for NVM Express Controller",
	.license = "GPL 3"
};
