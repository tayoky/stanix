#include <kernel/arch.h>
#include <kernel/input.h>
#include <kernel/kheap.h>
#include <kernel/module.h>
#include <kernel/print.h>
#include <kernel/ringbuf.h>
#include <kernel/string.h>
#include <kernel/time.h>
#include <kernel/bus.h>
#include <module/ps2.h>
#include <errno.h>
#include <input.h>
#include <poll.h>

#define PS2_KEYBOARD_SET_SCANCODE 0xF0

typedef struct ps2_kb {
	input_device_t *input_device;
	resource_t *irq_resource;
	void *handler_handle;
	int extended;
} ps2_kb_t;

static void ps2_kb_handler(registers_t *registers, void *data) {
	(void)registers;
	ps2_kb_t *keyboard = data;
	ps2_dev_t *ps2_dev = container_of(keyboard->input_device->device.devnode, ps2_dev_t, devnode);

	uint8_t scancode = ps2_read(ps2_dev);

	if (scancode == 0xE0) {
		keyboard->extended = 1;
		return;
	}

	int press = 1;
	if (scancode & 0x80) {
		scancode &= ~0x80;
		press = 0;
	}

	struct input_event event;
	memset(&event, 0, sizeof(struct input_event));
	gettime(CLOCK_MONOTONIC, &event.timestamp);
	event.ie_type = IE_KEY_EVENT;
	if (press) {
		event.ie_key.flags = IE_KEY_PRESS;
	} else {
		event.ie_key.flags = IE_KEY_RELEASE;
	}

	event.ie_key.scancode = keyboard->extended ? scancode + 0x80 : scancode;
	input_device_send_event(keyboard->input_device, &event);
	keyboard->extended = 0;
}

static int ps2_kb_set_scancode(ps2_dev_t *ps2_dev, int scancode) {
	if (ps2_send_command(ps2_dev, PS2_KEYBOARD_SET_SCANCODE) != PS2_ACK) goto error;
	if (ps2_send_command(ps2_dev, scancode) != PS2_ACK) goto error;
	return 0;

error:
	kdebugf("error while changing scancode\n");
	return -EIO;
}

static int ps2_kb_get_scancode(ps2_dev_t *ps2_dev) {
	if (ps2_send_command(ps2_dev, PS2_KEYBOARD_SET_SCANCODE) != PS2_ACK) goto error;
	if (ps2_send_command(ps2_dev, 0) != PS2_ACK) goto error;
	return ps2_read(ps2_dev);

error:
	kdebugf("error while reading scancode\n");
	return -EIO;
}

static int ps2_kb_probe(devnode_t *devnode) {
	ps2_dev_t *ps2_dev = container_of(devnode, ps2_dev_t, devnode);
	if (devnode->type != BUS_PS2) return 0;

	switch (ps2_dev->device_id[0]) {
	case 0xAB:
	case 0xAC:
	case -1:
		kdebugf("ps2 keyboard found\n");
		return 1;
	default:
		return 0;
	}
}

static int ps2_kb_attach(devnode_t *devnode) {
	ps2_dev_t *ps2_dev   = container_of(devnode, ps2_dev_t, devnode);
	ps2_kb_t *keyboard = devnode->private;

	// reset the device
	if (ps2_reset(ps2_dev) < 0) {
		kinfof("ps2 : keyboard reset failed\n");
		return -EIO;
	}

	// set scancode 2 and keep it if translation enabled
	if (ps2_kb_set_scancode(ps2_dev, 2) < 0) return -EIO;
	int scancode = ps2_kb_get_scancode(ps2_dev);
	if (scancode < 0) return -EIO;
	if (scancode == 0x41) {
		kdebugf("ps2 : using translation\n");
	} else {
		// translation not enabled so set scancode 1
		if (ps2_kb_set_scancode(ps2_dev, 1) < 0) return -EIO;

		// check it's actually using scancode 1
		int scancode = ps2_kb_get_scancode(ps2_dev);
		if (scancode < 0) return -EIO;
		if (scancode != 1) {
			kdebugf("ps2 : device do not support scancode set 1\n");
			return -ENOTSUP;
		}
	}

	if (ps2_send_command(ps2_dev, PS2_ENABLE_SCANNING) != PS2_ACK) {
		kdebugf("ps2 : error while enabling scanning\n");
		return -EIO;
	}

	keyboard->irq_resource = device_allocate_simple_resource(devnode, RESOURCE_IRQ, RID_ANY);
	if (IS_ERR(keyboard->irq_resource)) {
		return PTR2ERR(keyboard->irq_resource);
	}
	int ret = 0;
	keyboard->input_device = input_device_allocate();
	if (!keyboard->input_device) {
		ret = -ENOMEM;
		goto free_irq_resource;
	}

	keyboard->input_device->device.devnode = devnode;
	keyboard->input_device->class          = IE_CLASS_KEYBOARD;
	keyboard->input_device->subclass       = IE_SUBCLASS_PS2_KBD;
	keyboard->input_device->private        = keyboard;

	keyboard->handler_handle = resource_register_handler(keyboard->irq_resource, ps2_kb_handler, keyboard);
	if (!keyboard->handler_handle) {
		ret = -ENOMEM;
		goto free_input_device;
	}

	ret = input_device_register(keyboard->input_device);
	if (ret < 0) {
		resource_unregister_handler(keyboard->irq_resource, keyboard->handler_handle);
free_input_device:
		input_device_release(keyboard->input_device);
free_irq_resource:
		device_release_resource(devnode, keyboard->irq_resource);
		return ret;
	}

	kdebugf("ps2 keyboard successfully initialized\n");
	return 0;
}

static void ps2_kb_detach(devnode_t *devnode) {
	ps2_kb_t *keyboard = devnode->private;
	input_device_destroy(keyboard->input_device);
	
	resource_unregister_handler(keyboard->irq_resource, keyboard->handler_handle);
	device_release_resource(devnode, keyboard->irq_resource);
}

static driver_t ps2_kb_driver = {
	.name  = "ps2 keyboard",
	.device_name = "kb",
	.buses = BUSES("ps2"),
	.private_size = sizeof(ps2_kb_t),
	.probe  = ps2_kb_probe,
	.attach = ps2_kb_attach,
	.detach = ps2_kb_detach,
};

static int init_ps2_kb(int argc, char **argv) {
	(void)argc;
	(void)argv;
	driver_register(&ps2_kb_driver);
	return 0;
}

static int fini_ps2_kb() {
	driver_unregister(&ps2_kb_driver);
	return 0;
}

kmodule_t module_meta = {
	.magic       = MODULE_MAGIC,
	.init        = init_ps2_kb,
	.fini        = fini_ps2_kb,
	.name        = "ps2 keyboard",
	.description = "driver for ps2 keyboard",
	.author      = "tayoky",
	.license     = "GPL 3"
};
