#include <kernel/module.h>
#include <module/ps2.h>

static const char *ps2_device_type_to_string(ps2_device_id_t *device_id, char *buf, size_t buf_size) {
	switch (*device_id[0]) {
	case -1: // -1 mean no byte
		return "Ancient AT keyboard";
	case 0x00:
		return "Standard PS/2 mouse";
	case 0x03:
		return "Mouse with scroll wheel";
	case 0x04:
		return "5-button mouse";
	case 0xAB:
		switch (*device_id[1]) {
		case 0x83:
		case 0xC1:
			return "MF2 keyboard";
		case 0x84:
			return "Short Keyboard";
		case 0x85:
			return "122-Key Host Connect(ed) Keyboard";
		case 0x86:
			return "122-key keyboards";
		default:
			snprintf(buf, buf_size, "unknown keyboard %hhx:%hhx", *device_id[0], *device_id[1]);
			return buf;
		}
		break;
	case 0xAC:
		switch (*device_id[1]) {
		case 0xA1:
			return "NCD Sun layout keyboard";
		default:
			goto unknown;
		}
	default:
unknown:
		snprintf(buf, buf_size, "unknown device : %hhx:%hhx", *device_id[0], *device_id[1]);
		return buf;
	}
}

int ps2_add_device(devnode_t *controller, ps2_dev_t *device) {
	device->controller = controller;
	if (ps2_send_command(device, PS2_DISABLE_SCANNING) != PS2_ACK) {
		// no or broken device
		return -ENODEV;
	}


	if (ps2_send_command(device, PS2_IDENTIFY) != PS2_ACK) {
		kwarningf("identify failed\n");
		return 0;
	}

	int c0 = ps2_read(device);
	int c1 = -1;
	if (c0 == 0xAB || c0 == 0xAC) {
		c1 = ps2_read(device);
	}

	device->device_id[0] = c0;
	device->device_id[1] = c1;

	char buf[256];
	kinfof("found device : %s\n", ps2_device_type_to_string(&device->device_id, buf, sizeof(buf)));


	bus_attach_child(controller, &device->devnode, NULL, UNIT_NOUNIT);
	return 0;
}

int ps2_reset(ps2_dev_t *device) {
	int ret = ps2_send_command(device, PS2_RESET);
	if (ret < 0)  return ret;
	if (ret != PS2_ACK) return -EIO;

	ret = ps2_read(device);
	if (ret < 0) return ret;
	if (ret != PS2_SELF_TEST_PASSED) return -EIO;

	// discard the id
	int c0 = ps2_read(device);
	if (c0 == 0xAB || c0 == 0xAC) {
		ps2_read(device);
	}
	return 0;
}

int libps2_init(int argc, char **argv) {
	(void)argc;
	(void)argv;
	EXPORT(ps2_add_device);
	EXPORT(ps2_reset);
	return 0;
}

int libps2_fini(void) {
	UNEXPORT(ps2_add_device);
	UNEXPORT(ps2_reset);
	return 0;
}

kmodule_t module_meta = {
	.magic = MODULE_MAGIC,
	.init = libps2_init,
	.fini = libps2_fini,
	.name = "ps2 utilities library",
	.author = "tayoky"
};
