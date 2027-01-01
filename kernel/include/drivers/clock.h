#ifndef KERNEL_CLOCK_H
#define KERNEL_CLOCK_H

#include <kernel/list.h>
#include <kernel/device.h>
#include <kernel/time.h>
#include <errno.h>

typedef struct clock_ops clock_ops_t;
typedef struct clock_device clock_device_t;
typedef uint64_t clock_tick_t;

#define CLOCK_NO_TICK ((clock_tick_t)-1)

struct clock_ops {
	int (*calibrate)(clock_device_t *clock_device);
	clock_tick_t (*get_tick)(clock_device_t *clock_device);
	int (*ioctl)(clock_device_t *clock_device, long req, void *arg);
	void (*cleanup)(clock_device_t *clock_device);
};

struct clock_device {
	device_t device;
	list_node_t node;
	clock_ops_t *ops;
	size_t frequency;
	struct timespec offset;
	ATOMIC(int) unplugged; // write protected by clocks_lock
	int priority;
};

clock_device_t *clock_device_allocate(void);
int clock_device_register(clock_device_t *clock_device, const char *fmt, dev_t number);
int clock_device_calibrate(clock_device_t *clock_device);
clock_tick_t clock_device_get_tick(clock_device_t *clock_device) {
	if (clock_device->ops && clock_device->ops->get_tick) {
		return clock_device->ops->get_tick(clock_device);
	} else {
		return CLOCK_NO_TICK;
	}
}

int clock_device_get_timespec(clock_device_t *clock_device, struct timespec *time) {
	clock_tick_t tick = clock_device_get_tick(clock_device);
	if (tick == CLOCK_NO_TICK) return -EIO;
	time->tv_sec = tick / clock_device->frequency;
	tick %= clock_device->frequency;
	time->tv_nsec = tick * NSEC_PER_SEC / clock_device->frequency;
	return 0;
}

int clock_device_get_realtime(clock_device_t *clock_device, struct timespec *time) {
	struct timespec monotonic;
	int ret = clock_device_get_timespec(clock_device, &monotonic);
	timespec_add(time, &monotonic, &clock_device->offset);
	return 0;
}

clock_device_t *clock_get_main(void);
#endif
