#ifndef MODULE_NVME_H
#define MODULE_NVME_H

#include <kernel/ioreq.h>
#include <kernel/iobuf.h>
#include <kernel/bus.h>

#define NVME_ADMIN_CMD_CREATE_IO_SUBMISSION_QUEUE 0x01
#define NVME_ADMIN_CMD_CREATE_IO_COMPLETION_QUEUE 0x05
#define NVME_ADMIN_CMD_IDENTIFY 0x06
#define NVME_IO_CMD_WRITE    0x01
#define NVME_IO_CWD_READ     0x02

typedef uint32_t nvme_namespace_t;
typedef uint16_t nvme_command_id_t;

typedef struct nvme_version {
    uint8_t tertiary;
    uint8_t minor;
    uint16_t major;
} __attribute__((packed)) nvme_version_t;

// grabed from Ethereal
typedef struct nvme_cap {
    uint64_t mqes:16;               // Maximum queue entries supported
    uint64_t cqr:1;                 // Contiguous queues required
    uint64_t ams:2;                 // Arbitration mechanism supported
    uint64_t reserved:5;            // Rresreved
    uint64_t to:8;                  // Timeout
    uint64_t dstrd:4;               // Doorbell stride
    uint64_t nssrs:1;               // NVM subsystem reset supported
    uint64_t css:8;                 // Command sets supported
    uint64_t bps:1;                 // Boot partition support
    uint64_t cps:2;                 // Controller power scope
    uint64_t mpsmin:4;              // Memory page size minimum
    uint64_t mpsmax:4;              // Memory page size maximum
    uint64_t pmrs:1;                // Persistent memory region supported
    uint64_t cmbs:1;                // Controller memory buffer supported
    uint64_t nsss:1;                // NVM subsystem shutdown supported
    uint64_t crms:2;                // Controller ready modes supported
    uint64_t nsses:1;               // NVM subsystem shutdown enhancements supported
    uint64_t reserved2:2;           // Reserved
} __attribute__((packed)) nvme_cap_t;

#define NVME_CAP_CSS_NVME               (1U << 0)
#define NVME_CAP_CSS_IO                 (1U << 6)
#define NVME_CAP_CSS_ADMIN              (1U << 7)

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

typedef struct nvme_device {
	devnode_t devnode;
	list_t queues;
	nvme_version_t version;
	nvme_cap_t capabilities;
	devnode_t *controller;
} nvme_device_t;

typedef struct nvme_queue {
	list_node_t *node;
	nvme_device_t *device;
	size_t active_commands_count;
	list_t active_commands;
	list_t pending_commands;
	size_t size;
} nvme_queue_t;

typedef struct nvme_command {
	ioreq_t ioreq;
	iobuf_t iobuf;
	list_node_t node;
	nvme_submission_entry_t submission;
	nvme_completion_entry_t completion;
	nvme_queue_t *queue;
} nvme_command_t;

typedef struct nvme_driver {
	driver_t driver;
	int (*submit_nvme_command)(devnode_t *controller, nvme_queue_t *queue, nvme_command_t *command);
	nvme_queue_t *(*create_admin_queue)(devnode_t *controller, nvme_device_t *device, size_t size);
	nvme_queue_t *(*create_io_queue)(devnode_t *controller, nvme_device_t *device, size_t size);
	void (*free_queue)(devnode_t *controller, nvme_queue_t *queue);
} nvme_driver_t;

typedef struct nvme_device_driver {
	driver_t driver;
} nvme_device_driver_t;

nvme_queue_t *nvme_device_create_admin_queue(nvme_device_t *device, size_t size);
nvme_queue_t *nvme_device_create_io_queue(nvme_device_t *device, size_t size);
void nvme_queue_free(nvme_queue_t *queue);
nvme_command_t *nvme_queue_create_command(nvme_queue_t *queue, nvme_submission_entry_t *submission);
nvme_command_t *nvme_queue_get_command(nvme_queue_t *queue, nvme_command_id_t command_id);
void nvme_queue_init(nvme_queue_t *queue, nvme_device_t *device, size_t size);
nvme_device_t *nvme_create_device(devnode_t *controller, nvme_version_t *version, nvme_cap_t *capabilities);

#endif
