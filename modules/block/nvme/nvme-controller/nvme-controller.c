#include <kernel/module.h>
#include <kernel/print.h>
#include <kernel/resource.h>
#include <kernel/spinlock.h>
#include <kernel/workqueue.h>
#include <kernel/bus.h>
#include <kernel/slab.h>
#include <kernel/pmm.h>
#include <kernel/mmu.h>
#include <kernel/port.h>
#include <module/nvme.h>
#include <module/pci.h>
#include <stdbool.h>
#include <limits.h>
#include <errno.h>

static slab_cache_t nvme_qpairs_slab;

// taken from Ethereal
typedef struct nvme_cc {
    uint32_t en:1;                  // Enable
    uint32_t reserved:3;            // Reserved
    uint32_t css:3;                 // I/O command set selected
    uint32_t mps:4;                 // Memory page size
    uint32_t ams:3;                 // Arbitration mechanism selected
    uint32_t shn:2;                 // Shutdown notification
    uint32_t iosqes:4;              // I/O submission queue entry
    uint32_t iocqes:4;              // I/O comlpetion queue entry size
    uint32_t crime:1;               // Controller ready independent of media enable
    uint32_t reserved2:7;           // Reserved
} __attribute__((packed)) nvme_cc_t;

typedef struct nvme_csts {
    uint32_t rdy:1;                 // Ready
    uint32_t cfs:1;                 // Controller fatal status
    uint32_t shst:2;                // Shutdown status
    uint32_t nssro:1;               // NVM shutdown reset occurred
    uint32_t pp:1;                  // Processing paused
    uint32_t st:1;                  // Shutdown type        
    uint32_t reserved:25;           // Reserved
} __attribute__((packed)) nvme_csts_t;

typedef struct nvme_aqa {
	uint16_t asqs;
	uint16_t acqs;
} __attribute__((packed)) nvme_aqa_t;

typedef struct nvme_controller nvme_controller_t;

typedef struct nvme_queue {
	uintptr_t address;
	size_t index;
} nvme_queue_t;

typedef struct nvme_qpair {
	size_t size;
	uint16_t index;
	work_t work;
	nvme_queue_t submission;
	nvme_queue_t completion;
	nvme_submission_entry_t *submissions;
	nvme_completion_entry_t *completions;
	nvme_command_t **commands;
	nvme_controller_t *controller;
	void *irq_handler;
	int phase;
	spinlock_t lock;
} nvme_qpair_t;

typedef struct nvme_regs {
	nvme_cap_t capabilities;
	nvme_version_t version;
	uint32_t interrupt_mask_set;
	uint32_t interrupt_mask_clear;
	nvme_cc_t controller_configuration;
	uint32_t reserved;
	nvme_csts_t controller_status;
	nvme_aqa_t admin_queue_attr;
	uint64_t admin_submission_queue;
	uint64_t admin_completion_queue;
} __attribute__((packed)) nvme_regs_t;

typedef struct nvme_controller {
	work_t work;
	resource_t *mmio;
	resource_t *irq_line;
	resource_t *msi;
	nvme_device_t *device;
	volatile nvme_regs_t *regs;
	void *irq_handler;
	size_t dstrd;
	nvme_qpair_t *admin_qpair;
} nvme_controller_t;

static volatile uint32_t *nvme_qpair_submission_doorbell(nvme_qpair_t *qpair) {
	return (volatile uint32_t *)((char*)qpair->controller->regs + 0x1000 + 2 * qpair->index * qpair->controller->dstrd);
}

static volatile uint32_t *nvme_qpair_completion_doorbell(nvme_qpair_t *qpair) {
	return (volatile uint32_t *)((char*)qpair->controller->regs + 0x1000 + (2 * qpair->index + 1) * qpair->controller->dstrd);
}

static void nvme_qpair_scan(nvme_qpair_t *qpair) {
	spinlock_acquire(&qpair->lock);
	bool need_doorbell_update = false;
	while ((qpair->completions[qpair->completion.index].status & NVME_COMPLETION_PHASE) == qpair->phase) {
		nvme_command_t *command = qpair->commands[qpair->completion.index];
		command->completion = qpair->completions[qpair->completion.index];
		ioreq_finish(&command->ioreq, (command->completion.status & NVME_COMPLETION_STATUS) == 0 ? 0 : -EIO);

		qpair->completion.index = (qpair->completion.index + 1) % qpair->size;
		if (qpair->completion.index == 0) {
			// we did a full loop, so we need to change the phase
			qpair->phase ^= NVME_COMPLETION_PHASE;
		}
		need_doorbell_update = true;
	}
	if (need_doorbell_update) {
		*nvme_qpair_completion_doorbell(qpair) = qpair->completion.index;
	}
	spinlock_release(&qpair->lock);
}

static void nvme_controller_irq_line_work(work_t *work) {
	nvme_controller_t *controller = container_of(work, nvme_controller_t, work);
	// TODO : scan I/O queues
	nvme_qpair_scan(controller->admin_qpair);
}

static void nvme_controller_msi_work(work_t *work) {
	nvme_qpair_t *qpair = container_of(work, nvme_qpair_t, work);
	nvme_qpair_scan(qpair);
}

static void nvme_controller_irq_line_irq(registers_t *registers, void *data) {
	(void)registers;
	nvme_controller_t *controller = data;
	work_queue(&controller->work);
}

static void nvme_controller_msi_irq(registers_t *registers, void *data) {
	(void)registers;
	nvme_qpair_t *qpair = data;
	work_queue(&qpair->work);
}

static uintptr_t nvme_qpair_order(nvme_qpair_t *qpair, size_t entry_size) {
	int order = ORDER_SIZE1;
	while (ORDER2COUNT(order) * PAGE_SIZE < qpair->size * entry_size && order < ORDERS_COUNT) {
		order++;
	}
	return order;
}

static bool nvme_qpair_allocate_queue(nvme_qpair_t *qpair, nvme_queue_t *queue, size_t entry_size) {
	int order = nvme_qpair_order(qpair, entry_size);
	if (order >= ORDERS_COUNT) return false;
	queue->address = pmm_allocate_pages(order);
	if (queue->address == PAGE_INVALID) return false;
	queue->index = 0;
	return true;
}

static void nvme_qpair_free_queue(nvme_qpair_t *qpair, nvme_queue_t *queue, size_t entry_size) {
	int order = nvme_qpair_order(qpair, entry_size);
	kassert(order < ORDERS_COUNT);
	pmm_set_free_pages(queue->address, order);
}

static int nvme_qpair_submit_command(nvme_qpair_t *qpair, nvme_command_t *command) {
	// TODO : pending commands when queue is full
	spinlock_acquire(&qpair->lock);
	nvme_submission_entry_t submission = command->submission;
	submission.command_id = qpair->submission.index;
	qpair->commands[qpair->submission.index]    = command;
	qpair->submissions[qpair->submission.index] = submission;
	qpair->submission.index = (qpair->submission.index + 1) % qpair->size;
	*nvme_qpair_submission_doorbell(qpair) = qpair->submission.index;
	spinlock_release(&qpair->lock);
	return 0;
}

static nvme_qpair_t *nvme_controller_allocate_qpair(nvme_controller_t *controller, size_t index, size_t size) {
	nvme_qpair_t *qpair = slab_alloc(&nvme_qpairs_slab);
	if (!qpair) return NULL;
	qpair->controller = controller;
	qpair->index      = index;
	qpair->size       = size;
	qpair->phase      = NVME_COMPLETION_PHASE;
	work_init(&qpair->work, nvme_controller_msi_work);

	if (!nvme_qpair_allocate_queue(qpair, &qpair->submission, sizeof(nvme_submission_entry_t))) {
		goto free_qpair;
	}
	if (!nvme_qpair_allocate_queue(qpair, &qpair->completion, sizeof(nvme_completion_entry_t))) {
		goto free_submission_qpair;
	}

	qpair->commands = kmalloc(sizeof(nvme_command_t) * qpair->size);
	if (!qpair->commands) {
		goto free_completion_qpair;
	}

	if (controller->msi) {
		// on MSI we have one handler per qpair
		qpair->irq_handler = resource_register_indexed_handler(controller->msi, index, nvme_controller_msi_irq, qpair);
		if (!qpair->irq_handler) {
			kfree(qpair->commands);
free_completion_qpair:
			nvme_qpair_free_queue(qpair, &qpair->completion, sizeof(nvme_completion_entry_t));
free_submission_qpair:
			nvme_qpair_free_queue(qpair, &qpair->submission, sizeof(nvme_submission_entry_t));
free_qpair:
			slab_free(qpair);
			return NULL;
		}
	}

	// TODO : use DMA system or somethìng
	qpair->submissions = mmu_phys2virt(qpair->submission.address);
	qpair->completions = mmu_phys2virt(qpair->completion.address);
	memset(qpair->submissions, 0, qpair->size * sizeof(nvme_submission_entry_t));
	memset(qpair->completions, 0, qpair->size * sizeof(nvme_completion_entry_t));
	return qpair;
}

static nvme_qpair_t *nvme_controller_create_qpair(nvme_controller_t *controller, size_t index, size_t size) {
	nvme_qpair_t *qpair = nvme_controller_allocate_qpair(controller, index, size);
	if (!qpair) return ERR2PTR(-ENOMEM);	
	if (index == NVME_QUEUE_ADMIN) {
		// those fields are 0 based
		controller->regs->admin_queue_attr.asqs = size - 1;
		controller->regs->admin_queue_attr.acqs = size - 1;
		controller->regs->admin_submission_queue = qpair->submission.address;
		controller->regs->admin_completion_queue = qpair->completion.address;
	}
	*nvme_qpair_submission_doorbell(qpair) = 0;
	*nvme_qpair_completion_doorbell(qpair) = 0;
	return qpair;
}

static void nvme_controller_free_qpair(nvme_controller_t *controller, nvme_qpair_t *qpair) {
	kfree(qpair->commands);
	if (controller->msi) {
		resource_unregister_indexed_handler(controller->msi,  qpair->index, qpair->irq_handler);
	}
	nvme_qpair_free_queue(qpair, &qpair->submission, sizeof(nvme_submission_entry_t));
	nvme_qpair_free_queue(qpair, &qpair->completion, sizeof(nvme_completion_entry_t));
	slab_free(qpair);
}

static int nvme_controller_wait_ready(nvme_controller_t *controller, int wanted) {
	// avoid inifite waiting on broken controllers
	for (size_t i = 0; i < 100000 && controller->regs->controller_status.rdy != wanted; i++) {
		io_wait();
	}
	if (controller->regs->controller_status.rdy != wanted) {
		kwarningf("timed out waiting for ready to be %d\n", wanted);
		return -ETIMEDOUT;
	}
	return 0;
}

static int nvme_controller_enable(nvme_controller_t *controller) {
	if (!controller->regs->controller_configuration.en) {
		return nvme_controller_wait_ready(controller, 0);
		controller->regs->controller_configuration.en = 1;
	}
	return nvme_controller_wait_ready(controller, 1);
}

static int nvme_controller_disable(nvme_controller_t *controller) {
	if (controller->regs->controller_configuration.en) {
		int ret = nvme_controller_wait_ready(controller, 1);
		if (ret < 0) return ret;
		controller->regs->controller_configuration.en = 0;
	}
	return nvme_controller_wait_ready(controller, 0);
}

static int nvme_controller_submit_command(devnode_t *devnode, nvme_device_t *device, nvme_command_t *command) {
	(void)device;
	nvme_controller_t *controller = devnode->private;

	if (!(command->flags & NVME_CMD_ADMIN)) {
		// we currently only support admin commands
		return -ENOSYS;
	}

	return nvme_qpair_submit_command(controller->admin_qpair, command);
}

static int nvme_controller_check(devnode_t *devnode) {
	pci_dev_t *pci_dev = container_of(devnode, pci_dev_t, devnode);
	if (pci_dev->class == 1 && pci_dev->subclass == 8) {
		kdebugf("found nvme controller on %d:%d:%d\n", pci_dev->bus, pci_dev->device, pci_dev->function);
		return 1;
	}
	return 0;
}

static int nvme_controller_probe(devnode_t *devnode) {
	pci_dev_t *pci_dev = container_of(devnode, pci_dev_t, devnode);

	// enable bus mastering and memory space
	uint16_t command = pci_config_read16(pci_dev->bus, pci_dev->device, pci_dev->function, PCI_CONFIG_COMMAND);
	command |= PCI_COMMAND_BUS_MASTER | PCI_COMMAND_MEMORY_SPACE;
	command &= ~PCI_COMMAND_IO_SPACE;
	pci_config_write16(pci_dev->bus, pci_dev->device, pci_dev->function, PCI_CONFIG_COMMAND, command);

	nvme_controller_t *controller = devnode->private;
	work_init(&controller->work, nvme_controller_irq_line_work);

	controller->mmio = device_allocate_simple_resource(devnode, RESOURCE_MEMORY | RESOURCE_ACTIVE, PCI_RID_BAR0);
	if (IS_ERR(controller->mmio)) {
		return PTR2ERR(controller->mmio);
	}
	controller->regs = resource_get_vaddr(controller->mmio);
	
	int ret = 0;
	controller->msi = device_allocate_simple_resource(devnode, RESOURCE_IRQ | RESOURCE_ACTIVE, PCI_RID_MSI);
	if (IS_ERR(controller->msi)) {
		// fallback to pci line
		controller->msi = NULL;
		controller->irq_line = device_allocate_simple_resource(devnode, RESOURCE_IRQ | RESOURCE_ACTIVE, PCI_RID_IRQ_LINE);
		if (IS_ERR(controller->irq_line)) {
			ret = PTR2ERR(controller->irq_line);
			goto free_mmio_resource;
		}

		controller->irq_handler = resource_register_handler(controller->irq_line, nvme_controller_irq_line_irq, controller);
		if (!controller->irq_handler) {
			ret = -ENOMEM;
			goto free_irq_resource;
		}
	}

	nvme_version_t version      = controller->regs->version;
	nvme_cap_t     capabilities = controller->regs->capabilities;

	controller->dstrd = 1U << (2 + capabilities.dstrd);

	// reset to sane values
	ret = nvme_controller_disable(controller);
	if (ret < 0) goto unregister_handler;
	controller->regs->controller_configuration.mps = 0;

	controller->admin_qpair = nvme_controller_create_qpair(controller, NVME_QUEUE_ADMIN, 16);
	if (IS_ERR(controller->admin_qpair)) {
		ret = PTR2ERR(controller->admin_qpair);
		goto unregister_handler;
	}

	ret = nvme_controller_enable(controller);
	if (ret < 0) goto free_admin_qpair;

	controller->device = nvme_create_device(devnode, &version, &capabilities);
	if (IS_ERR(controller->device)) {
		ret = PTR2ERR(controller->device);
free_admin_qpair:
		nvme_controller_free_qpair(controller, controller->admin_qpair);
unregister_handler:
		if (controller->irq_line) resource_unregister_handler(controller->irq_line, controller->irq_handler);
free_irq_resource:
		if (controller->msi) {
			device_release_resource(devnode, controller->msi);
		} else {
			device_release_resource(devnode, controller->irq_line);
		}
free_mmio_resource:
		device_release_resource(devnode, controller->mmio);
		return ret;
	}
	return 0;
}

static void nvme_controller_detach(devnode_t *devnode) {
	nvme_controller_t *controller = devnode->private;
	nvme_device_destroy(controller->device);
	nvme_controller_free_qpair(controller, controller->admin_qpair);
	if (controller->msi) {
		device_release_resource(devnode, controller->msi);
	} else {
		resource_unregister_handler(controller->irq_line, controller->irq_handler);
		device_release_resource(devnode, controller->irq_line);
	}
	device_release_resource(devnode, controller->mmio);
}

static nvme_driver_t nvme_controller_driver = {
	.driver = {
		.name         = "NVMe controller",
		.device_name  = "nvme_controller",
		.buses        = BUSES("pci"),
		.check  = nvme_controller_check,
		.probe  = nvme_controller_probe,
		.detach = nvme_controller_detach,
		.private_size = sizeof(nvme_controller_t),
	},
	.submit_nvme_command = nvme_controller_submit_command,
};

int nvme_controller_init(int argc, char **argv) {
	(void)argc;
	(void)argv;
	slab_init(&nvme_qpairs_slab, sizeof(nvme_qpair_t), "nvme-qpairs");
	int ret = driver_register(&nvme_controller_driver.driver);
	if (ret < 0) {
		slab_destroy(&nvme_qpairs_slab);
		return ret;
	}
	return 0;
}

int nvme_controller_fini(void) {
	int ret = driver_unregister(&nvme_controller_driver.driver);
	if (ret < 0) return ret;
	slab_destroy(&nvme_qpairs_slab);
	return 0;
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
