#include <kernel/module.h>
#include <kernel/print.h>
#include <kernel/resource.h>
#include <kernel/spinlock.h>
#include <kernel/workqueue.h>
#include <kernel/bus.h>
#include <kernel/zone.h>
#include <kernel/pmm.h>
#include <kernel/mmu.h>
#include <kernel/port.h>
#include <module/nvme.h>
#include <module/pci.h>
#include <stdbool.h>
#include <limits.h>
#include <errno.h>

static zone_t nvme_qpairs_zone;

typedef struct nvme_completion_entry {
	uint32_t data;
	uint32_t reserved;
	uint16_t submission_queue_head_ptr;
	uint16_t submission_queue_identifier;
	nvme_command_id_t command_id;
	uint16_t status;
} __attribute__((packed)) nvme_completion_entry_t;

#define NVME_COMPLETION_PHASE  0x01
#define NVME_COMPLETION_STATUS 0xfe

#define NVME_ENTRIES_PER_PRP (PAGE_SIZE / sizeof(uintptr_t))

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

/**
 * @brief track a command in \ref nvme_qpair
 */
typedef struct nvme_tracker {
	nvme_command_t *command;
	uintptr_t *pages;
	size_t pages_count;
	size_t prp2_depth;
	uintptr_t prp1;
	uintptr_t prp2;
} nvme_tracker_t;

typedef struct nvme_qpair {
	size_t size;
	uint16_t index;
	work_t work;
	nvme_queue_t submission;
	nvme_queue_t completion;
	nvme_submission_entry_t *submissions;
	nvme_completion_entry_t *completions;
	nvme_tracker_t *trackers;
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
	devnode_t *child;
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

static void nvme_free_prps(uintptr_t prp, size_t prp_depth) {
	uintptr_t current_prp = prp;
	for (size_t i = 0; i < prp_depth; i++) {
		uintptr_t *prp_content = mmu_phys2virt(current_prp);
		uintptr_t next_prp = prp_content[NVME_ENTRIES_PER_PRP - 1];

		pmm_release_page(current_prp);

		current_prp = next_prp;
	}
}

static void nvme_free_pages(uintptr_t *pages, size_t pages_count) {
	for (size_t i = 0; i < pages_count; i++) {
		pmm_release_page(pages[i]);
	}
	kfree(pages);
}

static void nvme_tracker_free_prps(nvme_tracker_t *tracker) {
	nvme_free_prps(tracker->prp2, tracker->prp2_depth);
}

static void nvme_tracker_free_pages(nvme_tracker_t *tracker) {
	nvme_free_pages(tracker->pages, tracker->pages_count);
}

static void nvme_qpair_scan(nvme_qpair_t *qpair) {
	list_t finished_commands;
	spinlock_acquire(&qpair->lock);

	while ((qpair->completions[qpair->completion.index].status & NVME_COMPLETION_PHASE) == qpair->phase) {
		nvme_command_t *command = qpair->trackers[qpair->completion.index].command;
		command->completion_data   = qpair->completions[qpair->completion.index].data;
		command->completion_status = (qpair->completions[qpair->completion.index].status & NVME_COMPLETION_STATUS) >> 1;
		
		nvme_tracker_free_prps(&qpair->trackers[qpair->completion.index]);
		nvme_tracker_free_pages(&qpair->trackers[qpair->completion.index]);
		list_append(&finished_commands, &command->node);

		qpair->completion.index = (qpair->completion.index + 1) % qpair->size;
		if (qpair->completion.index == 0) {
			// we did a full loop, so we need to change the phase
			qpair->phase ^= NVME_COMPLETION_PHASE;
		}
	}

	if (!list_is_empty(&finished_commands)) {
		*nvme_qpair_completion_doorbell(qpair) = qpair->completion.index;
	}
	spinlock_release(&qpair->lock);

	while (!list_is_empty(&finished_commands)) {
		nvme_command_t *command = container_of(finished_commands.first, nvme_command_t, node);
		list_remove(&finished_commands, &command->node);
		ioreq_finish(&command->ioreq, (command->completion_status & NVME_COMPLETION_STATUS) == 0 ? 0 : -EIO);
	}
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

static int nvme_tracker_prepare_prp_from_list(nvme_tracker_t *tracker, uintptr_t *pages, size_t pages_count, size_t offset) {
	kassert(offset % 4 == 0);
	if (pages_count <= 0) return 0;
	tracker->prp1 = pages[0] + offset;
	if (pages_count <= 1) return 0;

	tracker->prp2_depth = div_up(pages_count - 2, NVME_ENTRIES_PER_PRP - 1);

	uintptr_t *current = &tracker->prp2;

	for (size_t depth = 0; depth < tracker->prp2_depth; depth++) {
		uintptr_t prp = pmm_allocate_page();
		if (prp == PAGE_INVALID) {
			// free already allocated pages to avoid leaking
			nvme_free_prps(tracker->prp2, depth);
			return -ENOMEM;
		}

		*current = prp;

		uintptr_t *prp_content = mmu_phys2virt(prp);
		for (size_t i = 0; i < NVME_ENTRIES_PER_PRP - 1; i++) {
			prp_content[i - 1] = pages[depth * (NVME_ENTRIES_PER_PRP - 1) + i + 1];
		}
		current = &prp_content[NVME_ENTRIES_PER_PRP - 1];
	}

	*current = pages[pages_count - 1];
	return 0;
}

static int nvme_tracker_prepare_prp_from_continuous(nvme_tracker_t *tracker, iobuf_t *iobuf) {
	tracker->pages_count = PAGE_ALIGN_UP(iobuf->size) / PAGE_SIZE;
	tracker->pages       = kmalloc(tracker->pages_count * sizeof(uintptr_t));
	if (!tracker->pages) return -ENOMEM;
		
	// allocate our own pages
	for (size_t i = 0; i < tracker->pages_count; i++) {
		tracker->pages[i] = pmm_allocate_page();
		if (tracker->pages[i] == PAGE_INVALID) {
			nvme_free_pages(tracker->pages, i);
			return -ENOMEM;
		}
	}
	// TODO : copy data if we are writing
	return 0;
}

static int nvme_tracker_prepare_prp_from_iobuf(nvme_tracker_t *tracker, iobuf_t *iobuf) {
	switch (iobuf->type) {
	case IOBUF_TYPE_CONTINUOUS:
		return nvme_tracker_prepare_prp_from_continuous(tracker, iobuf);
	case IOBUF_TYPE_PAGES:
		tracker->pages       = NULL;
		tracker->pages_count = 0;
		return nvme_tracker_prepare_prp_from_list(tracker, iobuf->pages_list->pages, iobuf_get_pages_count(iobuf), iobuf->offset);
	default:
		return -ENOTSUP;
	}
}

static int nvme_qpair_submit_command(nvme_qpair_t *qpair, nvme_command_t *command) {
	nvme_tracker_t tracker = {0};
	int ret = nvme_tracker_prepare_prp_from_iobuf(&tracker, &command->iobuf);
	if (ret < 0) return ret;

	nvme_submission_entry_t submission = command->submission;
	submission.prp1 = tracker.prp1;
	submission.prp2 = tracker.prp2;
	
	// TODO : pending commands when queue is full
	spinlock_acquire(&qpair->lock);
	submission.command_id = qpair->submission.index;
	qpair->trackers[qpair->submission.index].command    = command;
	qpair->submissions[qpair->submission.index]         = submission;
	qpair->submission.index = (qpair->submission.index + 1) % qpair->size;
	*nvme_qpair_submission_doorbell(qpair) = qpair->submission.index;
	spinlock_release(&qpair->lock);
	return 0;
}

static nvme_qpair_t *nvme_controller_allocate_qpair(nvme_controller_t *controller, size_t index, size_t size) {
	nvme_qpair_t *qpair = zone_alloc(&nvme_qpairs_zone);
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

	qpair->trackers = kmalloc(sizeof(nvme_tracker_t) * qpair->size);
	if (!qpair->trackers) {
		goto free_completion_qpair;
	}

	if (controller->msi) {
		// on MSI we have one handler per qpair
		qpair->irq_handler = resource_register_indexed_handler(controller->msi, index, nvme_controller_msi_irq, qpair);
		if (!qpair->irq_handler) {
			kfree(qpair->trackers);
free_completion_qpair:
			nvme_qpair_free_queue(qpair, &qpair->completion, sizeof(nvme_completion_entry_t));
free_submission_qpair:
			nvme_qpair_free_queue(qpair, &qpair->submission, sizeof(nvme_submission_entry_t));
free_qpair:
			zone_free(&nvme_qpairs_zone, qpair);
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
	kfree(qpair->trackers);
	if (controller->msi) {
		resource_unregister_indexed_handler(controller->msi,  qpair->index, qpair->irq_handler);
	}
	nvme_qpair_free_queue(qpair, &qpair->submission, sizeof(nvme_submission_entry_t));
	nvme_qpair_free_queue(qpair, &qpair->completion, sizeof(nvme_completion_entry_t));
	zone_free(&nvme_qpairs_zone, qpair);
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

static int nvme_controller_submit_command(devnode_t *devnode, devnode_t *child, nvme_command_t *command) {
	nvme_controller_t *controller = devnode->private;
	kassert(child == controller->child);

	if (!(command->flags & NVME_CMD_ADMIN)) {
		// we currently only support admin commands
		return -ENOSYS;
	}

	return nvme_qpair_submit_command(controller->admin_qpair, command);
}

static int nvme_controller_probe(devnode_t *devnode) {
	pci_properties_t *properties = devnode->properties;
	if (properties->class == 1 && properties->subclass == 8) {
		kdebugf("found nvme controller on %d:%d:%d\n", properties->addr.bus, properties->addr.device, properties->addr.function);
		return 1;
	}
	return 0;
}

static int nvme_controller_attach(devnode_t *devnode) {
	pci_properties_t *properties = devnode->properties;

	// enable bus mastering and memory space
	uint16_t command = pci_addr_config_read16(&properties->addr, PCI_CONFIG_COMMAND);
	command |= PCI_COMMAND_BUS_MASTER | PCI_COMMAND_MEMORY_SPACE;
	command &= ~PCI_COMMAND_IO_SPACE;
	pci_addr_config_write16(&properties->addr, PCI_CONFIG_COMMAND, command);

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

	// submission entries are 64 = 2 ^ 6 bytes
	controller->regs->controller_configuration.iosqes = 6;
	
	// submission entries are 16 = 2 ^ 4 bytes
	controller->regs->controller_configuration.iocqes = 4;

	controller->admin_qpair = nvme_controller_create_qpair(controller, NVME_QUEUE_ADMIN, 16);
	if (IS_ERR(controller->admin_qpair)) {
		ret = PTR2ERR(controller->admin_qpair);
		goto unregister_handler;
	}

	ret = nvme_controller_enable(controller);
	if (ret < 0) goto free_admin_qpair;

	// TODO : call nvme_destroy_device in bus_child_deleted when we get it
	controller->child = nvme_create_device(devnode, &version, &capabilities);
	if (IS_ERR(controller->child)) {
		ret = PTR2ERR(controller->child);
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
	bus_publish_child(devnode, controller->child);
	return 0;
}

static void nvme_controller_detach(devnode_t *devnode) {
	nvme_controller_t *controller = devnode->private;
	bus_delete_children(devnode);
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
		.probe  = nvme_controller_probe,
		.attach = nvme_controller_attach,
		.detach = nvme_controller_detach,
		.private_size = sizeof(nvme_controller_t),
	},
	.submit_nvme_command = nvme_controller_submit_command,
};

int nvme_controller_init(int argc, char **argv) {
	(void)argc;
	(void)argv;
	zone_init(&nvme_qpairs_zone, sizeof(nvme_qpair_t), "nvme-qpairs");
	int ret = driver_register(&nvme_controller_driver.driver);
	if (ret < 0) {
		zone_destroy(&nvme_qpairs_zone);
		return ret;
	}
	return 0;
}

int nvme_controller_fini(void) {
	int ret = driver_unregister(&nvme_controller_driver.driver);
	if (ret < 0) return ret;
	zone_destroy(&nvme_qpairs_zone);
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
