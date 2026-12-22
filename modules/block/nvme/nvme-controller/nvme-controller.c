#include <kernel/module.h>
#include <kernel/print.h>
#include <kernel/resource.h>
#include <kernel/workqueue.h>
#include <kernel/bus.h>
#include <kernel/slab.h>
#include <kernel/pmm.h>
#include <kernel/mmu.h>
#include <kernel/port.h>
#include <module/nvme.h>
#include <module/pci.h>
#include <limits.h>
#include <errno.h>

static slab_cache_t nvme_controller_queues_slab;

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

typedef struct nvme_controller_queue {
	nvme_queue_t queue;
	work_t work;
	uintptr_t submission_address;
	uintptr_t completion_address;
	nvme_submission_entry_t *submissions;
	nvme_completion_entry_t *completions;
	void *irq_handler;
} nvme_controller_queue_t;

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
} nvme_controller_t;

static void nvme_controller_irq_line_work(work_t *work) {
	nvme_controller_t *controller = container_of(work, nvme_controller_t, work);
	(void)controller;
}

static void nvme_controller_msi_work(work_t *work) {
	nvme_controller_queue_t *queue = container_of(work, nvme_controller_queue_t, work);
	nvme_controller_t *controller = queue->queue.device->controller->private;
	(void)controller;
}

static void nvme_controller_irq_line_irq(registers_t *registers, void *data) {
	(void)registers;
	nvme_controller_t *controller = data;
	work_queue(&controller->work);
}

static void nvme_controller_msi_irq(registers_t *registers, void *data) {
	(void)registers;
	nvme_controller_queue_t *queue = data;
	work_queue(&queue->work);
}

static volatile uint32_t *nvme_controller_submission_doorbell(nvme_controller_t *controller, size_t index) {
	return (volatile uint32_t *)((char*)controller->regs + 0x1000 + 2 * index * controller->dstrd);
}

static volatile uint32_t *nvme_controller_completion_doorbell(nvme_controller_t *controller, size_t index) {
	return (volatile uint32_t *)((char*)controller->regs + 0x1000 + (2 * index + 1) * controller->dstrd);
}

static uintptr_t nvme_controller_queue_buffer_order(nvme_controller_queue_t *queue, size_t entry_size) {
	int order = ORDER_SIZE1;
	while (ORDER2COUNT(order) * PAGE_SIZE < queue->queue.size * entry_size && order < ORDERS_COUNT) {
		order++;
	}
	return order;
}

static uintptr_t nvme_controller_queue_buffer_allocate(nvme_controller_queue_t *queue, size_t entry_size) {
	int order = nvme_controller_queue_buffer_order(queue, entry_size);
	if (order >= ORDERS_COUNT) return PAGE_INVALID;
	return pmm_allocate_pages(order);
}

static void  nvme_controller_queue_buffer_free(nvme_controller_queue_t *queue, size_t entry_size, uintptr_t address) {
	int order = nvme_controller_queue_buffer_order(queue, entry_size);
	kassert(order < ORDERS_COUNT);
	pmm_set_free_pages(address, order);
}

static nvme_controller_queue_t *nvme_controller_allocate_queue(nvme_controller_t *controller, nvme_device_t *device, size_t index, size_t size) {
	nvme_controller_queue_t *queue = slab_alloc(&nvme_controller_queues_slab);
	if (!queue) return NULL;
	nvme_queue_init(&queue->queue, device, index, size);
	work_init(&queue->work, nvme_controller_msi_work);

	queue->submission_address = nvme_controller_queue_buffer_allocate(queue, sizeof(nvme_submission_entry_t));
	if (queue->submission_address == PAGE_INVALID) {
		goto free_controller_queue;
	}
	queue->completion_address = nvme_controller_queue_buffer_allocate(queue, sizeof(nvme_completion_entry_t));
	if (queue->completion_address == PAGE_INVALID) {
		goto free_submission_queue;
	}

	if (controller->msi) {
		// on MSI we have one handler per queue
		queue->irq_handler = resource_register_indexed_handler(controller->msi, index, nvme_controller_msi_irq, queue);
		if (!queue->irq_handler) {
			nvme_controller_queue_buffer_free(queue, sizeof(nvme_completion_entry_t), queue->completion_address);
free_submission_queue:
			nvme_controller_queue_buffer_free(queue, sizeof(nvme_submission_entry_t), queue->submission_address);
free_controller_queue:
			slab_free(queue);
			return NULL;
		}
	}

	// TODO : use DMA system or somethìng
	queue->submissions = mmu_phys2virt(queue->submission_address);
	queue->completions = mmu_phys2virt(queue->completion_address);
	memset(queue->submissions, 0, queue->queue.size * sizeof(nvme_submission_entry_t));
	memset(queue->completions, 0, queue->queue.size * sizeof(nvme_completion_entry_t));
	return queue;
}

static nvme_queue_t *nvme_controller_create_queue(devnode_t *devnode, nvme_device_t *device, size_t index, size_t size) {
	nvme_controller_t *controller = devnode->private;
	nvme_controller_queue_t *queue = nvme_controller_allocate_queue(controller, device, index, size);
	if (!queue) return ERR2PTR(-ENOMEM);	
	if (index == NVME_QUEUE_ADMIN) {
		// those fields are 0 based
		controller->regs->admin_queue_attr.asqs = size - 1;
		controller->regs->admin_queue_attr.acqs = size - 1;
		controller->regs->admin_submission_queue = queue->submission_address;
		controller->regs->admin_completion_queue = queue->completion_address;
	}
	*nvme_controller_submission_doorbell(controller, index) = 0;
	*nvme_controller_completion_doorbell(controller, index) = 0;
	return &queue->queue;
}

static void nvme_controller_free_queue(devnode_t *devnode, nvme_queue_t *nvme_queue) {
	nvme_controller_t *controller = devnode->private;
	nvme_controller_queue_t *queue = container_of(nvme_queue, nvme_controller_queue_t, queue);
	if (controller->msi) {
		resource_unregister_indexed_handler(controller->msi,  queue->queue.index, queue->irq_handler);
	}
	nvme_controller_queue_buffer_free(queue, sizeof(nvme_submission_entry_t), queue->submission_address);
	nvme_controller_queue_buffer_free(queue, sizeof(nvme_completion_entry_t), queue->completion_address);
	slab_free(queue);
}

static int nvme_controller_wait_ready(nvme_controller_t *controller, int wanted) {
	// avoid inifite waiting on broken controllers
	for (size_t i = 0; i < 100000 && controller->regs->controller_status.rdy != wanted; i++) {
		io_wait();
	}
	if (controller->regs->controller_status.rdy != wanted) {
		kwarningf("timed out");
		return -ETIMEDOUT;
	}
	return 0;
}

static int nvme_controller_init(devnode_t *devnode, nvme_device_t *device) {
	(void)device;
	nvme_controller_t *controller = devnode->private;
	controller->regs->controller_configuration.en = 1;

	int ret = nvme_controller_wait_ready(controller, 1);
	if (ret < 0) {
		controller->regs->controller_configuration.en = 0;
		return ret;
	}
	return 0;
}

static void nvme_controller_shutdown(devnode_t *devnode, nvme_device_t *device) {
	(void)device;
	nvme_controller_t *controller = devnode->private;

	if (controller->regs->controller_configuration.en) {
		int ret = nvme_controller_wait_ready(controller, 1);
		if (ret < 0) return ret;
		controller->regs->controller_configuration.en = 0;
	}
	return nvme_controller_wait_ready(controller, 0);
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

	// reset
	controller->regs->controller_configuration.en = 0;
	ret = nvme_controller_wait_ready(controller, 0);
	if (ret < 0) goto unregister_handler;

	// setup the controller to sane values
	controller->regs->controller_configuration.mps = 0;

	controller->device = nvme_create_device(devnode, &version, &capabilities);
	if (IS_ERR(controller->device)) {
		ret = PTR2ERR(controller->device);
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
	.create_queue        = nvme_controller_create_queue,
	.free_queue          = nvme_controller_free_queue,
	.init_controller     = nvme_controller_init,
	.shutdown_controller = nvme_controller_shutdown,
};

int nvme_controller_init_module(int argc, char **argv) {
	(void)argc;
	(void)argv;
	slab_init(&nvme_controller_queues_slab, sizeof(nvme_controller_queue_t), "nvme-controller-queues");
	int ret = driver_register(&nvme_controller_driver.driver);
	if (ret < 0) {
		slab_destroy(&nvme_controller_queues_slab);
		return ret;
	}
	return 0;
}

int nvme_controller_fini(void) {
	int ret = driver_unregister(&nvme_controller_driver.driver);
	if (ret < 0) return ret;
	slab_destroy(&nvme_controller_queues_slab);
	return 0;
}

kmodule_t module_meta = {
	.magic = MODULE_MAGIC,
	.init = nvme_controller_init_module,
	.fini = nvme_controller_fini,
	.author = "tayoky",
	.name = "nvme-controller",
	.description = "driver for NVM Express Controller",
	.license = "GPL 3"
};
