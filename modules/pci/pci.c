#include <kernel/bus.h>
#include <kernel/irq.h>
#include <kernel/devclass.h>
#include <kernel/kheap.h>
#include <kernel/module.h>
#include <kernel/port.h>
#include <kernel/print.h>
#include <kernel/string.h>
#include <module/pci.h>
#include <errno.h>
#include <stdint.h>

#define CONFIG_ADDRESS 0xCF8
#define CONFIG_DATA    0xCFC

/**
 * @brief take an pci address and offset and turn it into an conf addr
 * @param addr
 * @param offset
 * @return the configuration address
 */
static inline uint32_t addr2conf_addr(pci_addr_t *addr, uint8_t offset) {
	return (((uint32_t)addr->bus) << 16) | (((uint32_t)addr->device) << 11) | (((uint32_t)addr->function) << 8) | offset | ((uint32_t)0x80000000);
}

uint32_t pci_addr_config_read32(pci_addr_t *addr, uint8_t offset) {
	// check alignement
	kassert(offset % 4 == 0);

	uint32_t conf_addr = addr2conf_addr(addr, offset);
	out_long(CONFIG_ADDRESS, conf_addr);
	return in_long(CONFIG_DATA);
}

void pci_addr_config_write32(pci_addr_t *addr, uint8_t offset, uint32_t data) {
	// check alignement
	kassert(offset % 4 == 0);

	uint32_t conf_addr = addr2conf_addr(addr, offset);
	out_long(CONFIG_ADDRESS, conf_addr);
	out_long(CONFIG_DATA, data);
}

uint16_t pci_addr_config_read16(pci_addr_t *addr, uint8_t offset) {
	// check alignement
	kassert(offset % 2 == 0);

	uint32_t data = pci_addr_config_read32(addr, offset & ~3U);
	int shift     = (offset % 4) * 8;
	return (uint16_t)((data >> shift) & 0xffff);
}

void pci_addr_config_write16(pci_addr_t *addr, uint8_t offset, uint16_t data) {
	// check alignement
	kassert(offset % 2 == 0);

	uint32_t new_data = pci_addr_config_read32(addr, offset & ~3U);
	int shift         = (offset % 4) * 8;
	new_data &= ~(0xffffU << shift);
	new_data |= data << shift;
	pci_addr_config_write32(addr, offset & ~3U, new_data);
}

uint8_t pci_addr_config_read8(pci_addr_t *addr, uint8_t offset) {
	uint32_t data = pci_addr_config_read32(addr, offset & ~3U);
	int shift     = (offset % 4) * 8;
	return (uint8_t)((data >> shift) & 0xff);
}

void pci_addr_config_write8(pci_addr_t *addr, uint8_t offset, uint8_t data) {
	uint32_t new_data = pci_addr_config_read32(addr, offset & ~3U);
	int shift         = (offset % 4) * 8;
	new_data &= ~(0xffU << shift);
	new_data |= data << shift;
	pci_addr_config_write32(addr, offset & ~3U, new_data);
}

static uint64_t pci_read_bar(pci_properties_t *pci_properties, int bar) {
	uint64_t value = pci_addr_config_read32(&pci_properties->addr, PCI_CONFIG_BAR(bar));
	if (value & PCI_CONFIG_BAR_IO) return value;
	if ((value & PCI_CONFIG_BAR_MEMORY_64BITS)) {
		if (bar == 5) {
			// BAR5 cannot be 64 bits cause it's the last
			return 0;
		}
		value |= (uint64_t)pci_addr_config_read32(&pci_properties->addr, PCI_CONFIG_BAR(bar + 1)) << 32;
	}
	return value;
}

static void pci_write_bar(pci_properties_t *pci_properties, int bar, bool is_64bits, uint64_t bar_value) {
	pci_addr_config_write32(&pci_properties->addr, PCI_CONFIG_BAR(bar), bar_value);
	if (is_64bits) {
		pci_addr_config_write32(&pci_properties->addr, PCI_CONFIG_BAR(bar + 1), bar_value >> 32);
	}
}

static uintptr_t pci_bar_base(uint64_t bar_value) {
	if (bar_value & PCI_CONFIG_BAR_IO) {
		return bar_value & PCI_CONFIG_BAR_IO_BASE;
	} else {
		return bar_value & PCI_CONFIG_BAR_MEMORY_BASE;
	}
}

static uintptr_t pci_bar_resource_type(uint64_t bar_value) {
	if (bar_value & PCI_CONFIG_BAR_IO) {
		return RESOURCE_IOPORT;
	} else {
		return RESOURCE_MEMORY;
	}
}

static size_t pci_bar_limit(uint64_t bar_value) {
	if (bar_value & PCI_CONFIG_BAR_IO) {
		return UINT32_MAX;
	}
	switch (bar_value & PCI_CONFIG_BAR_MEMORY_TYPE) {
	case PCI_CONFIG_BAR_MEMORY_32BITS:
		return UINT32_MAX;
	case PCI_CONFIG_BAR_MEMORY_1MB:
		return 1U << 20;
	case PCI_CONFIG_BAR_MEMORY_64BITS:
		return UINT64_MAX;
	default:
		return 0;
	}
}

static size_t pci_bar_minimum_align(uint64_t bar_value) {
	if (bar_value & PCI_CONFIG_BAR_IO) {
		return 4;
	} else {
		return 16;
	}
}

static bool pci_bar_is_64bits(uint64_t bar_value) {
	if (bar_value & PCI_CONFIG_BAR_IO) return false;
	return (bar_value & PCI_CONFIG_BAR_MEMORY_TYPE) == PCI_CONFIG_BAR_MEMORY_64BITS;
}

static size_t pci_parse_bar(devnode_t *devnode, int bar) {
	pci_properties_t *properties = devnode->properties;
	uint64_t bar_value = pci_read_bar(properties, bar);
	bool is_64bits     = pci_bar_is_64bits(bar_value);

	size_t base = pci_bar_base(bar_value);
	if (base == 0) {
		// uninitalized BAR
		base = RESOURCE_ANY_START;
	}

	pci_write_bar(properties, bar, is_64bits, UINT64_MAX);
	uint64_t readback = pci_read_bar(properties, bar);
	readback = pci_bar_base(readback);

	// restore
	pci_addr_config_write32(&properties->addr, PCI_CONFIG_BAR(bar), bar_value);
	if (is_64bits) {
		pci_addr_config_write32(&properties->addr, PCI_CONFIG_BAR(bar + 1), bar_value >> 32);
	}


	if (readback == 0) {
		// unimplemented BAR
		goto finish;
	}

	size_t bar_size = (~readback) + 1;

	size_t end;
	if (base == RESOURCE_ANY_START) {
		end = pci_bar_limit(bar_value);
	} else {
		end = base + bar_size;
	}

	resource_request_t request = {
		.start = base,
		.end   = end,
		.size  = bar_size,
		.align = bar_size,
	};

	size_t minimum_align = pci_bar_minimum_align(bar_value);
	if (request.align < minimum_align) request.align = minimum_align;
	request.flags = pci_bar_resource_type(bar_value);
	
	bus_add_resource_desc(devnode, &request, PCI_RID_BAR(bar));
finish:
	return is_64bits ? 2 : 1;
}

static int pci_set_bar(devnode_t *devnode, int bar, resource_t *resource) {
	pci_properties_t *properties = devnode->properties;
	uint64_t bar_value = pci_read_bar(properties, bar);
	bool is_64bits     = pci_bar_is_64bits(bar_value);

	if ((resource->flags & RESOURCE_TYPE) != pci_bar_resource_type(bar_value)) {
		return -EINVAL;
	}

	// write the new BAR
	pci_write_bar(properties, bar, is_64bits, resource->start);
	return 0;
}

static void pci_set_irq_line(devnode_t *devnode, resource_t *resource) {
	pci_properties_t *properties = devnode->properties;
	irq_t *irq = resource_get_irq(resource, 0);
	pci_addr_config_write8(&properties->addr, PCI_CONFIG_INT_LINE, irq->hwirq);
}

static void pci_parse_msi(devnode_t *devnode) {
	pci_properties_t *properties = devnode->properties;
	// on startup disable msi and mask everything
	uint8_t message_control = pci_addr_config_read8(&properties->addr, properties->msi_offset + PCI_CAP_MSI_MSG_CONTROL);
	message_control &= ~PCI_CAP_MSI_MSG_CONTROL_ENABLE;
	message_control |= PCI_CAP_MSI_MSG_CONTROL_64BIT;
	pci_addr_config_write8(&properties->addr, properties->msi_offset + PCI_CAP_MSI_MSG_CONTROL, message_control);

	pci_addr_config_write32(&properties->addr, properties->msi_offset + PCI_CAP_MSI_MASK, 0xffffffff);

	uint8_t interrupts_count = 1U << ((message_control >> 1) & 0x7U);
	kinfof("found msi with %hhu interrupts\n", interrupts_count);
	resource_request_t request = {
		.start = IRQ_MSI_START,
		.end   = IRQ_MSI_END,
		.size  = interrupts_count,
		.align = interrupts_count,
		.flags = RESOURCE_IRQ,
	};
	bus_add_resource_desc(devnode, &request, PCI_RID_MSI);
}

static void pci_set_msi(devnode_t *devnode, resource_t *resource) {
	pci_properties_t *properties = devnode->properties;
	irq_t *irq = resource_get_irq(resource, 0);
	uintptr_t addr = irq_msi_get_address(irq);
	uint32_t data  = irq_msi_get_data(irq);
	pci_addr_config_write32(&properties->addr, properties->msi_offset + PCI_CAP_MSI_MSG_ADDR_LOW,  addr & 0xffffffff);
	pci_addr_config_write32(&properties->addr, properties->msi_offset + PCI_CAP_MSI_MSG_ADDR_HIGH, (addr >> 32) & 0xffffffff);
	pci_addr_config_write32(&properties->addr, properties->msi_offset + PCI_CAP_MSI_MSG_DATA, data);
}

static void pci_parse_capabilities(devnode_t *devnode) {
	pci_properties_t *properties = devnode->properties;

	// we have a capability list
	uint8_t current = pci_addr_config_read8(&properties->addr, PCI_CONFIG_CAPABILITIES) & ~3U;
	while (current) {
		uint8_t id = pci_addr_config_read8(&properties->addr, current);
		switch (id) {
		case PCI_CAP_MSI:
			if (properties->msi_offset) {
				// multiple msi capabilities ???
				// invalid
				kwarningf("multiple msi capabilities");
				return;
			}
			properties->msi_offset = current;
			break;
		}
		current = pci_addr_config_read8(&properties->addr, current + 1) & ~3U;
	}
	if (properties->msi_offset) {
		pci_parse_msi(devnode);
	}
}

static void pci_create_child(devnode_t *pci_bus, pci_addr_t *addr) {
	uint16_t vendor_id = pci_addr_config_read16(addr, PCI_CONFIG_VENDOR_ID);
	uint16_t device_id = pci_addr_config_read16(addr, PCI_CONFIG_DEVICE_ID);
	kdebugf("found %hhu:%hhu:%hhu vendor id : %hx device id : %hx\n", addr->bus, addr->device, addr->function, vendor_id, device_id);
	
	// setup the properties
	pci_properties_t *properties = kmalloc(sizeof(pci_properties_t));
	memset(properties, 0, sizeof(pci_properties_t));
	properties->device_id = device_id;
	properties->vendor_id = vendor_id;
	properties->class     = pci_addr_config_read8(addr, PCI_CONFIG_BASE_CLASS);
	properties->subclass  = pci_addr_config_read8(addr, PCI_CONFIG_SUB_CLASS);
	properties->prog_if   = pci_addr_config_read8(addr, PCI_CONFIG_PROG_IF);
	properties->addr      = *addr;
	
	devnode_t *child = bus_add_child(pci_bus, properties, NULL, UNIT_NONE);

	// resource discovery time
	for (int i = 0; i < 6;) {
		i += pci_parse_bar(child, i);
	}

	// parse capabilities before irq line
	// so that we take MSI over the irq line
	uint8_t status = pci_addr_config_read8(&properties->addr, PCI_CONFIG_STATUS);
	if (status & PCI_STATUS_CAPABILITY_LIST) {
		pci_parse_capabilities(child);
	}

	// discover irq line
	bus_add_size_resource_desc(child, 1, RESOURCE_IRQ, PCI_RID_IRQ_LINE);

	bus_publish_child(pci_bus, child);
}

static void pci_scan_bus(devnode_t *pci_bus, uint8_t bus);

static void pci_scan_function(devnode_t *pci_bus, pci_addr_t *addr) {
	pci_create_child(pci_bus, addr);
	uint8_t base_class = pci_addr_config_read8(addr, PCI_CONFIG_BASE_CLASS);
	uint8_t sub_class  = pci_addr_config_read8(addr, PCI_CONFIG_SUB_CLASS);
	uint8_t secondary_bus;

	// check for PCI to PCI bridge
	// TODO : move this to a separate driver
	if ((base_class == 0x6) && (sub_class == 0x4)) {
		secondary_bus = pci_addr_config_read8(addr, PCI_CONFIG_BUS_NUMBER);
		pci_scan_bus(pci_bus, secondary_bus);
	}
}

static void pci_scan_device(devnode_t *pci_bus, uint8_t bus, uint8_t device) {
	// read the vendor id of the device
	pci_addr_t device_addr = {bus, device, 0};
	uint16_t vendor_id = pci_addr_config_read16(&device_addr, PCI_CONFIG_VENDOR_ID);
	if (vendor_id == 0xffff) {
		// device doesn't exist
		return;
	}

	// now we know the device exist check every single function of the device
	pci_scan_function(pci_bus, &device_addr);
	// read the header type
	uint8_t header_type = pci_addr_config_read8(&device_addr, PCI_CONFIG_HEADER_TYPE);
	if (header_type & PCI_CONFIG_HEADER_TYPE_MULTI_FUNCTION) {
		// it's a multi-function device, so check remaining functions
		for (uint8_t function = 1; function < 8; function++) {
			pci_addr_t function_addr = {bus, device, function};
			if (pci_addr_config_read16(&function_addr, PCI_CONFIG_VENDOR_ID) != 0xffff) {
				pci_scan_function(pci_bus, &function_addr);
			}
		}
	}
}

static void pci_scan_bus(devnode_t *pci_bus, uint8_t bus) {
	for (uint8_t device = 0; device < 32; device++) {
		pci_scan_device(pci_bus, bus, device);
	}
}

static void pci_scan(devnode_t *pci_bus) {
	pci_scan_bus(pci_bus, 0);
}

static resource_t *pci_allocate_resource(devnode_t *pci_bus, devnode_t *devnode, resource_request_t *request, int rid) {
	// ask our parent for the resource
	resource_t *resource = bus_allocate_resource(pci_bus->parent, devnode, request, rid);
	if (IS_ERR(resource)) return resource;
	if (devnode->parent != pci_bus) return resource;

	switch (resource->flags & RESOURCE_TYPE) {
	case RESOURCE_IRQ:
		if (rid == PCI_RID_IRQ_LINE) {
			pci_set_irq_line(devnode, resource);
		} else if (rid == PCI_RID_MSI) {
			pci_set_msi(devnode, resource);
		}
		break;
	case RESOURCE_IOPORT:
	case RESOURCE_MEMORY:
		if (rid >= PCI_RID_BAR0 && rid <= PCI_RID_BAR5) {
			pci_set_bar(devnode, rid - PCI_RID_BAR0, resource);
		}
		break;
	}
	return resource;
}

static int pci_attach(devnode_t *devnode) {
	pci_scan(devnode);
	return 0;
}

static driver_t pci_driver = {
	.name              = "pci",
	.device_name       = "pci",
	.buses             = BUSES("root"),
	.attach            = pci_attach,
	.allocate_resource = pci_allocate_resource,
};

bool pci_is_pci_device(devnode_t *devnode) {
	if (!devnode->parent || !devnode->parent->devclass) return false;
	// verify the device is on a pci bus
	return devnode->parent->devclass == pci_driver.devclass;
}

int init_pci(int argc, char **argv) {
	(void)argc;
	(void)argv;

	driver_register(&pci_driver);

	// hardly add pci as child to root
	devnode_t *bus = bus_add_child(bus_get_root(), NULL, "pci", UNIT_ALLOCATE);
	bus_publish_child(bus_get_root(), bus);

	EXPORT(pci_addr_config_read32)
	EXPORT(pci_addr_config_read16)
	EXPORT(pci_addr_config_read8)
	EXPORT(pci_addr_config_write32)
	EXPORT(pci_addr_config_write16)
	EXPORT(pci_addr_config_write8)
	EXPORT(pci_is_pci_device)
	return 0;
}

int fini_pci() {
	driver_unregister(&pci_driver);
	UNEXPORT(pci_addr_config_read32)
	UNEXPORT(pci_addr_config_read16)
	UNEXPORT(pci_addr_config_read8)
	UNEXPORT(pci_addr_config_write32)
	UNEXPORT(pci_addr_config_write16)
	UNEXPORT(pci_addr_config_write8)
	UNEXPORT(pci_is_pci_device)
	return 0;
}

kmodule_t module_meta = {
	.magic       = MODULE_MAGIC,
	.init        = init_pci,
	.fini        = fini_pci,
	.name        = "pci",
	.author      = "tayoky",
	.description = "pci driver",
	.license     = "GPL 3",
};
