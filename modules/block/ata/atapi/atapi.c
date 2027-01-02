#include <kernel/userspace.h>
#include <kernel/module.h>
#include <kernel/block.h>
#include <kernel/kheap.h>
#include <kernel/bus.h>
#include <module/scsi.h>
#include <module/ata.h>

#define ATAPI_SIG 0xeb140101

typedef struct atapi_disk {
	ata_common_ident_t common_ident;
	size_t packet_length;
	scsi_properties_t properties;
	devnode_t *child;
} atapi_disk_t;

static int atapi_probe(devnode_t *devnode) {
	ata_properties_t *properties = devnode->properties;
	return properties->signature == ATAPI_SIG;
}

static int atapi_attach(devnode_t *devnode) {
	atapi_disk_t *disk = devnode->private;

	ata_ident_t ident;
	ata_command_t *identify = ata_create_command(devnode);
	if (!identify) return -ENOMEM;
	identify->regs.command = ATA_CMD_IDENTIFY_PACKET;
	identify->flags        = ATA_CMD_READ_BUF;
	iobuf_init_continuous(&identify->iobuf, &ident, sizeof(ident));

	int ret = ioreq_submit_sync(&identify->ioreq);
	if (ret < 0) return ret;

	ata_parse_common_ident(&disk->common_ident, &ident);

	// which size is a packet?
	switch (ident.flags & ATA_IDENT_FLAG_PACKET_SIZE) {
	case ATA_IDENT_FLAG_PACKET_SIZE_12BYTE:
		disk->packet_length = 12;
		break;
	case ATA_IDENT_FLAG_PACKET_SIZE_16BYTE:
		disk->packet_length = 16;
		break;
	default:
		kwarningf("unknow packet size\n");
		return -ENOTSUP;
	}

	// spawn SCSI
	disk->child = bus_add_child(devnode, &disk->properties, NULL, UNIT_NONE);
	if (!disk->child) return -ENOMEM;
	ret = scsi_identify_device(disk->child, &disk->properties);
	if (ret < 0) {
		bus_delete_child(devnode, disk->child);
		return ret;
	}
	bus_publish_child(devnode, disk->child);
	return 0;
}

static void atapi_detach(devnode_t *devnode) {
	bus_delete_children(devnode);
}

static void atapi_command_finish(ioreq_t *ioreq, void *data) {
	// bubble up
	ioreq_finish(data, ioreq->ret);
}

static int atapi_submit_scsi_command(devnode_t *devnode, devnode_t *child, scsi_command_t *command) {
	atapi_disk_t *disk = devnode->private;
	kassert(child == disk->child);

	if (command->data_length > disk->packet_length) {
		// the command is too big
		return -EOPNOTSUPP;
	}

	// package the scsi command inside a PACKET ata command
	ata_command_t *ata_command = ata_create_command(devnode);
	if (!ata_command) return -ENOMEM;

	ata_command->regs.command  = ATA_CMD_PACKET;
	ata_command->regs.features = 0; // PIO mode
	ata_command->flags   = ATA_CMD_PACKET_PROTOCOL | ATA_CMD_SEND_LBA28 | ATA_CMD_SEND_FEATURES;
	// set the maximum bytes count
	ata_command->regs.lba1 = (uint8_t)(command->iobuf.size >> 0);
	ata_command->regs.lba2 = (uint8_t)(command->iobuf.size >> 8);

	memcpy(&ata_command->packet, &command->data, sizeof(ata_command->packet));
	ata_command->packet_length  = disk->packet_length;
	iobuf_dup(&ata_command->iobuf, &command->iobuf);
	if (command->flags & SCSI_CMD_READ_BUF) {
		ata_command->flags |= ATA_CMD_READ_BUF;
	} else if (command->flags & SCSI_CMD_WRITE_BUF) {
		ata_command->flags |= ATA_CMD_WRITE_BUF;
	}

	ioreq_set_callback(&ata_command->ioreq, atapi_command_finish, command);

	return ioreq_submit(&ata_command->ioreq);
}

static scsi_driver_t atapi_driver = {
	.driver = {
		.name = "ATAPI disk",
		.device_name = "scsi_bus",
		.buses = ATA_BUSES,
		.private_size = sizeof(atapi_disk_t),
		.probe  = atapi_probe,
		.attach = atapi_attach,
		.detach = atapi_detach,
	},
	.submit_scsi_command = atapi_submit_scsi_command,
};

static int atapi_init(int argc, char **argv) {
	(void)argc;
	(void)argv;
	return driver_register(&atapi_driver.driver);
}

static int atapi_fini(void) {
	return driver_unregister(&atapi_driver.driver);
}

kmodule_t module_meta = {
	.magic       = MODULE_MAGIC,
	.init        = atapi_init,
	.fini        = atapi_fini,
	.author      = "tayoky",
	.name        = "atapi",
	.description = "ATAPI disk driver",
	.license     = "GPL 3",
};
