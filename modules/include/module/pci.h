#ifndef MODULE_PCI_H
#define MODULE_PCI_H

#include <kernel/bus.h>
#include <stdint.h>

typedef struct pci_addr {
	uint8_t bus;
	uint8_t device;
	uint8_t function;
} pci_addr_t;

typedef struct pci_properties {
	pci_addr_t addr;
	uint16_t vendor_id;
	uint16_t device_id;
	uint8_t class;
	uint8_t subclass;
	uint8_t prog_if;
	uint8_t msi_offset;
	uint8_t msix_offset;
} pci_properties_t;

#define PCI_RID_BAR(n) (1 + (n))
#define PCI_RID_BAR0   PCI_RID_BAR(0)
#define PCI_RID_BAR1   PCI_RID_BAR(1)
#define PCI_RID_BAR2   PCI_RID_BAR(2)
#define PCI_RID_BAR3   PCI_RID_BAR(3)
#define PCI_RID_BAR4   PCI_RID_BAR(4)
#define PCI_RID_BAR5   PCI_RID_BAR(5)
#define PCI_RID_IRQ_LINE   10
#define PCI_RID_MSI        11
#define PCI_RID_MSIX(n)    (50 + (n))

#define PCI_INVALID_BAR ((uintptr_t)-1)

#define PCI_CONFIG_VENDOR_ID   0x00
#define PCI_CONFIG_DEVICE_ID   0x02
#define PCI_CONFIG_COMMAND     0x04
#define PCI_CONFIG_STATUS      0x06
#define PCI_CONFIG_PROG_IF     0x09
#define PCI_CONFIG_CLASS       0x0A
#define PCI_CONFIG_SUB_CLASS   0x0A
#define PCI_CONFIG_BASE_CLASS  0x0B
#define PCI_CONFIG_HEADER_TYPE 0x0E

#define PCI_CONFIG_HEADER_TYPE_DEVICE             0x00
#define PCI_CONFIG_HEADER_TYPE_PCI_PCI_BRIDGE     0x01
#define PCI_CONFIG_HEADER_TYPE_PCI_CARDBUS_BRIDGE 0x02
#define PCI_CONFIG_HEADER_TYPE_MASK               0x7f
#define PCI_CONFIG_HEADER_TYPE_MULTI_FUNCTION     0x80

#define PCI_COMMAND_IO_SPACE          (1U << 0)
#define PCI_COMMAND_MEMORY_SPACE      (1U << 1)
#define PCI_COMMAND_BUS_MASTER        (1U << 2)
#define PCI_COMMAND_SPECIAL_CYCLES    (1U << 3)
#define PCI_COMMAND_INVALIDATE_ENABLE (1U << 4)
#define PCI_COMMAND_VGA_PALETTE       (1U << 5)
#define PCI_COMMAND_PARTITY_ERROR_REP (1U << 6)
#define PCI_COMMAND_SERR_ENABLE       (1U << 8)
#define PCI_COMMAND_FAST_BACK_BACK    (1U << 9)
#define PCI_COMMAND_INTERRUPT_DISABLE (1U << 10)

#define PCI_STATUS_CAPABILITY_LIST (1U << 4)

// header type 0x0
#define PCI_CONFIG_BAR0         0x10
#define PCI_CONFIG_BAR1         0x14
#define PCI_CONFIG_BAR2         0x18
#define PCI_CONFIG_BAR3         0x20
#define PCI_CONFIG_BAR4         0x22
#define PCI_CONFIG_BAR5         0x24
#define PCI_CONFIG_BAR(x)       (PCI_CONFIG_BAR0 + 4 * (x))
#define PCI_CONFIG_CAPABILITIES 0x34
#define PCI_CONFIG_INT_LINE     0x3C
#define PCI_CONFIG_INT_PIN      0x3D

#define PCI_CONFIG_BAR_IO            (1U << 0)
#define PCI_CONFIG_BAR_IO_BASE       (~0x3ULL) 
#define PCI_CONFIG_BAR_PREFETCHABLE  (1U << 3)
#define PCI_CONFIG_BAR_MEMORY_TYPE   (3U << 1)
#define PCI_CONFIG_BAR_MEMORY_32BITS (0U << 1)
#define PCI_CONFIG_BAR_MEMORY_1MB    (1U << 1)
#define PCI_CONFIG_BAR_MEMORY_64BITS (2U << 1)
#define PCI_CONFIG_BAR_MEMORY_BASE   (~0xfULL)

// header type 0x01 (PCI to PCI bridge)
#define PCI_CONFIG_BUS_NUMBER 0x19

#define PCI_CAP_MSI                0x5
#define PCI_CAP_MSI_MSG_CONTROL    0x02
#define PCI_CAP_MSI_MSG_ADDR_LOW   0x04
#define PCI_CAP_MSI_MSG_ADDR_HIGH  0x08
#define PCI_CAP_MSI_MSG_DATA       0x0c
#define PCI_CAP_MSI_MASK           0x10
#define PCI_CAP_MSI_PENDING        0x14
#define PCI_CAP_MSI_MSG_CONTROL_ENABLE (1U << 0)
#define PCI_CAP_MSI_MSG_CONTROL_64BIT  (1U << 7)

#define PCI_CAP_MSIX 0x11

/**
 * @brief read a aligned dword from a pci device configuration space
 * @param addr the address of the device function
 * @param offset address to read (inside the configuration space) MUST BE ALIGNED
 * @return the dword read from the configuration space
 */
uint32_t pci_addr_config_read32(pci_addr_t *addr, uint8_t offset);

/**
 * @brief read a aligned word from a pci device configuration space
 * @param addr the address of the device function
 * @param offset address to read (inside the configuration space) MUST BE ALIGNED
 * @return the word read from the configuration space
 */
uint16_t pci_addr_config_read16(pci_addr_t *addr, uint8_t offset);

/**
 * @brief read a byte from a pci device configuration space
 * @param addr the address of the device function
 * @param offset address to read (inside the configuration space)
 * @return the byte read from the configuration space
 */
uint8_t pci_addr_config_read8(pci_addr_t *addr, uint8_t offset);


void pci_addr_config_write32(pci_addr_t *addr, uint8_t offset, uint32_t data);
void pci_addr_config_write16(pci_addr_t *addr, uint8_t offset, uint16_t data);
void pci_addr_config_write8(pci_addr_t *addr, uint8_t offset, uint8_t data);

bool pci_is_pci_device(devnode_t *devnode);

#endif
