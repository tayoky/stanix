#include <kernel/module.h>
#include <kernel/print.h>
#include <kernel/string.h>
#include <kernel/ringbuf.h>
#include <kernel/port.h>
#include <kernel/bus.h>
#include <kernel/irq.h>
#include <module/ps2.h>
#include <errno.h>

//driver for the 8042 ps2 controller
//work only on x86_64 computer

// TODO : use resource system
#define I8042_DATA    0x60
#define I8042_COMMAND 0x64
#define I8042_STATUS  0x64

// i8042 controller command

#define I8042_DISABLE_PORT1   0xAD
#define I8042_ENABLE_PORT1    0xAE
#define I8042_DISABLE_PORT2   0xA7
#define I8042_ENABLE_PORT2    0xA8
#define I8042_TEST_CONTROLLER 0xAA
#define I8042_TEST_PORT1      0xAB
#define I8042_TEST_PORT2      0xA9
#define I8042_READ_CCB        0x20
#define I8042_WRITE_CCB       0x60
#define I8042_SEND_PORT2      0xD4

#define I8042_CONTROLLER_TEST_SUCCEED 0x55
#define I8042_CONTROLLER_TEST_FAILED  0xFC
	
static bool no_translation = false;

typedef struct i8042 {
	devnode_t *childs[2];
	ps2_properties_t ports[2];
	bool have_ports[2];
} i8042_t;

// i8042 controller I/O

static int i8042_wait_output(void) {
	for (size_t i = 0; i < 100000; i++) {
		if (in_byte(I8042_STATUS) & 0x01) {
			return 0;
		}
		io_wait();
	}

	return -ETIMEDOUT;
}

static int i8042_wait_input(void) {
	for (size_t i = 0; i < 100000; i++) {
		if (!(in_byte(I8042_STATUS) & 0x02)) {
			return 0;
		}
		io_wait();
	}

	return -ETIMEDOUT;
}

static int i8042_send_command(uint8_t command) {
	int ret = i8042_wait_input();
	if (ret < 0) return ret;
	out_byte(I8042_COMMAND, command);
	return 0;
}

static int i8042_read(void) {
	int ret = i8042_wait_output();
	if (ret < 0) return ret;
	return in_byte(I8042_DATA);
}

static int i8042_write(uint8_t data) {
	int ret = i8042_wait_input();
	if (ret < 0) return ret;
	out_byte(I8042_DATA, data);
	return 0;
}

int i8042_read_ccb(uint8_t *ccb) {
	int ret = i8042_send_command(I8042_READ_CCB);
	if (ret < 0) return ret;
	ret = i8042_read();
	if (ret < 0) return ret;
	*ccb = (uint8_t)ret;
	return 0;
}

int i8042_write_ccb(uint8_t ccb) {
	int ret = i8042_send_command(I8042_WRITE_CCB);
	if (ret < 0) return ret;
	return i8042_write(ccb);
}

void i8042_flush(void) {
	while (in_byte(I8042_STATUS) & 1) in_byte(I8042_DATA);
}

// i8042 devices I/O

static int i8042_device_send(devnode_t *devnode, devnode_t *child, uint8_t data) {
	i8042_t *i8042 = devnode->private;
	if (child == i8042->childs[1]) {
		int ret = i8042_send_command(I8042_SEND_PORT2);
		if (ret < 0) return ret;
	}
	return i8042_write(data);
}

static int i8042_device_read(devnode_t *devnode, devnode_t *child) {
	(void)devnode;
	(void)child;
	// TODO : do some checking ??
	return i8042_read();
}

static int i8042_create_ps2_device(devnode_t *devnode, int port) {
	i8042_t *i8042 = devnode->private;
	ps2_properties_t *properties = &i8042->ports[port];
	devnode_t *child = bus_add_child(devnode, properties, NULL, UNIT_NONE);
	if (!child) return -ENOMEM;
	i8042->childs[port] = child;

	int ret = ps2_identify_device(child, properties);
	if (ret < 0) {
error:
		bus_delete_child(devnode, child);
		return ret;
	}

	// allocate irq
	hwirq_t hwirq = port == 0 ? 1 : 12;
	irq_t *irq = irq_get_from_hwirq(main_irq_chip, hwirq);
	kassert(irq);
	ret = bus_add_fixed_resource_desc(child, irq->hwirq, 1, RESOURCE_IRQ, PS2_RID_IRQ);
	if (ret < 0) goto error;

	bus_publish_child(devnode, child);
	return 0;
}

static int i8042_attach(devnode_t *devnode) {
	i8042_t *i8042 = devnode->private;
	i8042->have_ports[0] = true;
	i8042->have_ports[1] = false;

	// disable everything
	i8042_send_command(I8042_DISABLE_PORT1);
	i8042_send_command(I8042_DISABLE_PORT2);

	i8042_flush();

	// test the controller
	i8042_send_command(I8042_TEST_CONTROLLER);
	if (i8042_read() != I8042_CONTROLLER_TEST_SUCCEED) {
		kdebugf("ps2 : the 8042 ps2 controller didn't pass self test (broken controller ?)\n");
		return -ENODEV;
	}

	// try to check for port 2
	i8042_send_command(I8042_ENABLE_PORT2);
	uint8_t conf = 0;
	i8042_read_ccb(&conf);
	if (!(conf & (1 << 5))) {
		// there is a second port
		i8042->have_ports[1] = true;
	}
	i8042_send_command(I8042_DISABLE_PORT2);

	// test ports
	i8042_send_command(I8042_TEST_PORT1);
	if (i8042_read() != 0) {
		i8042->have_ports[0] = false;
		kdebugf("ps2 : the first ps2 port didn't pass test (broken controller ?)\n");
	}
	if (i8042->have_ports[1]) {
		i8042_send_command(I8042_TEST_PORT2);
		if (i8042_read() != 0) {
			i8042->have_ports[1] = false;
			kdebugf("ps2 : the second ps2 port didn't pass test (broken controller or non present aux port ?)\n");
		}
	}

	// if no port available just give up
	if (!(i8042->have_ports[0] || i8042->have_ports[1])) {
		kdebugf("ps2 : both ps2 ports are not available\n");
		return -ENODEV;
	}

	// setup the configuration byte
	i8042_read_ccb(&conf);

	// start by setting fields to 0
	conf &= ~1;
	conf &= ~2;
	conf &= ~0x40;

	// then activate irq
	if (i8042->have_ports[0]) {
		conf |= 1;
	}
	if (i8042->have_ports[1]) {
		conf |= 2;
	}

	// activate devices
	if (i8042->have_ports[0]) {
		i8042_send_command(I8042_ENABLE_PORT1);
	}
	if (i8042->have_ports[1]) {
		i8042_send_command(I8042_ENABLE_PORT2);
	}

	// now scan the device on each port
	for (int i = 0; i < 2; i++) {
		if (!i8042->have_ports[i]) continue;
		i8042_create_ps2_device(devnode, i);
	}

	// we now want to enable translation
	if (!no_translation) {
		conf |= 0x40;
	}

	// now write conf
	i8042_write_ccb(conf);

	kdebugf("ps2 : 8042 ps2 controller initialized\n");

	// NOTE : at this point scanning is disable
	// the driver specific to the device has to enable scanning itself

	return 0;
}

static ps2_driver_t i8042_driver = {
	.driver = {
		.name = "i8042",
		.device_name = "ps2",
		.attach = i8042_attach,
		.buses = BUSES("root"),
		.private_size = sizeof(i8042_t),
	},
	.send = i8042_device_send,
	.read = i8042_device_read,
};

static int init_i8042(int argc, char **argv) {
	no_translation = have_opt(argc, argv, "--no-translation");

	driver_register(&i8042_driver.driver);

	// hardly attach a i8042 bus to root
	devnode_t *controller = bus_add_child(bus_get_root(), NULL, "ps2", UNIT_ALLOCATE);
	bus_publish_child(bus_get_root(), controller);

	return 0;
}

static int fini_i8042() {
	driver_unregister(&i8042_driver.driver);
	return 0;
}

kmodule_t module_meta = {
	.magic = MODULE_MAGIC,
	.init = init_i8042,
	.fini = fini_i8042,
	.name = "i8042",
	.description ="i8042 controller driver",
	.author = "tayoky"
};
