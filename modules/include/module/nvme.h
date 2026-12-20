#ifndef MODULE_NVME_H
#define MODULE_NVME_H

#include <kernel/ioreq.h>
#include <kernel/iobuf.h>
#include <kernel/bus.h>

typedef struct nvme_command {
	ioreq_t ioreq;
	iobuf_t iobuf;
	uint8_t flags;
	uint8_t opcode;
} nvme_command_t;

#define ATA_CMD_FUSED 0x1

typedef uint32_t nvme_namespace_t;

typedef struct nvme_device {
	devnode_t devnode;
	list_t pending_commands;
	devnode_t *controller;
	nvme_namespace_t namespace;
} nvme_device_t;

typedef struct nvme_driver {
	driver_t driver;
	int (*submit_nvme_command)(devnode_t *channel, nvme_device_t *device, nvme_command_t *command);
} nvme_driver_t;

#endif