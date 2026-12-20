#include <kernel/module.h>
#include <kernel/print.h>
#include <kernel/vfs.h>
#include <kernel/paging.h>
#include <kernel/mmio.h>
#include <module/nvme.h>
#include <module/pci.h>
#include <errno.h>

typedef uint16_t nvme_command_id_t;

typedef struct nvme_queue {
	uint64_t address;
	uint64_t size;
} __attribute__((packed)) nvme_queue_t;

typedef struct nvme_regs {
	uint64_t cap;
	uint32_t version;
	uint32_t interrupt_mask_set;
	uint32_t interrupt_mask_clear;
	uint32_t controller_configuration;
	uint32_t status;
	uint32_t admin_queue_attr;
	nvme_queue_t admin_submission_queue;
	nvme_queue_t admin_completion_queue;
} __attribute__((packed)) nvme_regs_t;

typedef struct nvme_submission_entry {
	uint8_t opcode;
	uint8_t flags;
	nvme_command_id_t command_id;
	nvme_namespace_t namespace;
	uint32_t reserved[2];
	uint64_t metadata_ptr;
	uint64_t data_ptr[2];
	uint32_t data[6];
} __attribute__((packed)) nvme_submission_entry_t;

typedef struct nvme_completion_entry {
	uint32_t data0;
	uint32_t reserved;
	uint16_t submission_queue_head_ptr;
	uint16_t submission_queue_identifier;
	nvme_command_id_t command_id;
	uint16_t status;
} __attribute__((packed)) nvme_completion_entry_t;

#define NVME_COMPLETION_PHASE  0x01
#define NVME_COMPLETION_STATUS 0xfe

typedef struct nvme_controller {
	resource_t *mmio;
	resource_t *irq;
	volatile nvme_regs_t *regs;
	void *irq_handler;
} nvme_controller_t;

static int nvme_controller_check(devnode_t *devnode) {
	pci_dev_t *pci_dev = container_of(devnode, pci_dev_t, devnode);
	if (pci_dev->class == 1 && pci_dev->subclass == 8) {
		kdebugf("nvme : find nvme disk on %d:%d:%d\n", pci_dev->bus, pci_dev->device, pci_dev->function);
		return 1;
	}
	return 0;
}

static int nvme_controller_probe(devnode_t *devnode) {
	return -ENOSYS;
}

static nvme_driver_t nvme_controller_driver = {
	.driver = {
		.name  = "NVMe controller",
		.device_name  = "nvme",
		.buses        = BUSES("pci"),
		.check = nvme_controller_check,
		.probe = nvme_controller_probe,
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
	.name = "nvme",
	.description = "driver for NVM Express Controller",
	.license = "GPL 3"
};
