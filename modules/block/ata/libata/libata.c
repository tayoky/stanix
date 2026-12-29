#include <kernel/module.h>
#include <kernel/kheap.h>
#include <kernel/zone.h>
#include <kernel/bus.h>
#include <module/ata.h>

static zone_t ata_commands_zone;

static void ata2str(char *dest, const char *atastr, size_t size) {
	for (size_t i=0; i<size; i+=2) {
		dest[i + 1] = atastr[i];
		dest[i]     = atastr[i + 1];
	}
	for (size_t i=size-1; i>0; i--) {
		if (dest[i] != ' ') {
			break;
		}
		dest[i] = '\0';
	}
	// always null terminate just in case
	dest[size] = '\0';
}

void ata_parse_common_ident(ata_common_ident_t *common_ident, ata_ident_t *ident) {
	ata2str(common_ident->model,    ident->model,    sizeof(ident->model));
	ata2str(common_ident->firmware, ident->firmware, sizeof(ident->firmware));
	ata2str(common_ident->serial,   ident->serial,   sizeof(ident->serial));
	common_ident->command_sets = ident->command_sets;
}

static int ata_submit_command(ioreq_t *ioreq) {
	ata_command_t *ata_command = container_of(ioreq, ata_command_t, ioreq);
	ata_driver_t *ata_driver = container_of(ata_command->device->channel->driver, ata_driver_t, driver);
	kdebugf("send ");
	ata_print_command(ata_command);
	kout_format("\n");
	return ata_driver->submit_ata_command(ata_command->device->channel, ata_command->device, ata_command);
}

static void ata_free_command(ioreq_t *ioreq) {
	ata_command_t *ata_command = container_of(ioreq, ata_command_t, ioreq);
	iobuf_destroy(&ata_command->iobuf);
	zone_free(&ata_commands_zone, ata_command);
}

static ioreq_ops_t ata_command_ops = {
	.submit  = ata_submit_command,
	.cleanup = ata_free_command,
};

ata_command_t *ata_create_command(ata_device_t *device) {
	ata_driver_t *ata_driver = container_of(device->channel->driver, ata_driver_t, driver);
	if (!ata_driver->submit_ata_command) return NULL;
	ata_command_t *command = zone_alloc(&ata_commands_zone);
	if (!command) return NULL;
	memset(command, 0, sizeof(ata_command_t));
	command->device = device;
	command->ioreq.ops = &ata_command_ops;
	return command;
}

ata_command_t *ata_create_lba48_command(ata_device_t *device, uint8_t opcode, size_t lba, uint16_t sectors_count) {
	ata_command_t *command = ata_create_command(device);
	if (!command) return NULL;
	command->regs.device |= ATA_DRV_SELECT_LBA;
	command->regs.lba0 = (uint8_t)(lba >> 0);
	command->regs.lba1 = (uint8_t)(lba >> 8);
	command->regs.lba2 = (uint8_t)(lba >> 16);
	command->regs.lba3 = (uint8_t)(lba >> 24);
	command->regs.lba4 = (uint8_t)(lba >> 32);
	command->regs.lba5 = (uint8_t)(lba >> 40);
	command->regs.sectors_count0 = (uint8_t)(sectors_count >> 0);
	command->regs.sectors_count1 = (uint8_t)(sectors_count >> 8);
	command->regs.command = opcode;
	command->flags |= ATA_CMD_SEND_LBA48;
	return command;
}

ata_command_t *ata_create_lba28_command(ata_device_t *device, uint8_t opcode, size_t lba, uint8_t sectors_count) {
	ata_command_t *command = ata_create_command(device);
	if (!command) return NULL;
	command->regs.device |= ATA_DRV_SELECT_LBA | ((lba >> 24) & 0xf0);
	command->regs.lba0 = (uint8_t)(lba >> 0);
	command->regs.lba1 = (uint8_t)(lba >> 8);
	command->regs.lba2 = (uint8_t)(lba >> 16);
	command->regs.sectors_count0 = (uint8_t)(sectors_count >> 0);
	command->regs.command = opcode;
	command->flags |= ATA_CMD_SEND_LBA28;
	return command;
}

static const char *ata_opcode2str(uint8_t command) {
#define COMMAND(opcode) case ATA_CMD_ ## opcode: return #opcode;
	switch (command) {
	COMMAND(READ_PIO)
	COMMAND(READ_PIO_EXT)
	COMMAND(READ_DMA)
	COMMAND(READ_DMA_EXT)
	COMMAND(WRITE_PIO)
	COMMAND(WRITE_PIO_EXT)
	COMMAND(WRITE_DMA)
	COMMAND(WRITE_DMA_EXT)
	COMMAND(CACHE_FLUSH)
	COMMAND(CACHE_FLUSH_EXT)
	COMMAND(PACKET)
	COMMAND(IDENTIFY_PACKET)
	COMMAND(IDENTIFY)
	default:
		return "UNKNOWN";
	}
#undef COMMAND
}

void ata_print_command(ata_command_t *command) {
	kout_format("ATA command ");
	kout_format("opcode=%02hhx(%s) ", command->regs.command, ata_opcode2str(command->regs.command));
	kout_format("lba=%02hhx%02hhx%02hhx%02hhx%02hhx%02hhx ",
			command->regs.lba5, command->regs.lba4, command->regs.lba3,
			command->regs.lba2, command->regs.lba1, command->regs.lba0);
	kout_format("sectors_count=%02hhx%02hhx ", command->regs.sectors_count1, command->regs.sectors_count0);
	kout_format("flags=%02hhx(", command->flags);
	int prev = 0;
#define FLAG(x) \
	if (command->flags & ATA_CMD_ ## x) {\
		if (prev) kout_format(", "); \
		prev = 1; \
		kout_format(#x);\
	}
	FLAG(SEND_LBA28)
	FLAG(SEND_LBA48)
	FLAG(SEND_FEATURES)
	FLAG(READ_BUF)
	FLAG(WRITE_BUF)
	FLAG(PACKET_PROTOCOL)
#undef FLAG
	kout_format(")");
}

int libata_init(int argc, char **argv) {
	(void)argc;
	(void)argv;
	zone_init(&ata_commands_zone, sizeof(ata_command_t), "ata-commands");
	EXPORT(ata_create_command);
	EXPORT(ata_create_lba28_command);
	EXPORT(ata_create_lba48_command);
	EXPORT(ata_parse_common_ident);
	EXPORT(ata_print_command);
	return 0;
}

int libata_fini(void) {
	zone_destroy(&ata_commands_zone);
	UNEXPORT(ata_create_command);
	UNEXPORT(ata_create_lba28_command);
	UNEXPORT(ata_create_lba48_command);
	UNEXPORT(ata_parse_common_ident);
	UNEXPORT(ata_print_command);
	return 0;
}

kmodule_t module_meta = {
	.magic       = MODULE_MAGIC,
	.init        = libata_init,
	.fini        = libata_fini,
	.author      = "tayoky",
	.name        = "libata",
	.description = "common ATA utils",
	.license     = "GPL 3",
};
