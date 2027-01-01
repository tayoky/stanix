#include <kernel/clock.h>
#include <kernel/rtc.h>
#include <kernel/zone.h>
#include <kernel/userspace.h>
#include <kernel/atomic.h>
#include <sys/clock.h>

static zone_t clock_devices_zone;
static spinlock_t clocks_lock;
static list_t clocks ATTR_GUARDED_BY(&clocks_lock);
static ATOMIC(clock_device_t*) main_clock;

static void clock_autoselect(void) ATTR_REQUIRE(&clocks_lock) {
	int best_priority = -1;
	clock_device_t *best_clock = NULL;
	foreach (node, &clocks) {
		clock_device_t *clock_device = container_of(node, clock_device_t, node);
		if (clock_device->priority > best_priority) {
			best_priority = clock_device->priority;
			best_clock = clock_device;
		}
	}
	atomic_store(&main_clock, best_clock);
}

static ssize_t clock_read(vfs_fd_t *fd, void *buffer, off_t offset, size_t size) {
	(void)offset;
	clock_device_t *clock_device = container_of(fd->private, clock_device_t, device);
	if (size != sizeof(struct timespec)) return -EINVAL;
	if (atomic_load(&clock_device->unplugged)) return -ENXIO;

	struct timespec time;
	int ret = clock_device_get_timespec(clock_device, &time);
	if (ret < 0) return ret;
	return safe_copy_auto_to(buffer, &time);
}

static ssize_t clock_write(vfs_fd_t *fd, const void *buffer, off_t offset, size_t size) {
	(void)fd;
	(void)buffer;
	(void)offset;
	(void)size;
	return -EINVAL;
}

static int clock_ioctl(vfs_fd_t *fd, long request, void *arg) {
	clock_device_t *clock_device = container_of(fd->private, clock_device_t, device);
	if (atomic_load(&clock_device->unplugged)) return -ENXIO;
	switch (request) {
	case CLOCK_GET_INFO:;
		clock_info_t info = {
			.frequency = clock_device->frequency,
			.priority  = clock_device->priority,
			.offset    = clock_device->offset,
		};
		return safe_copy_auto_to(arg, &info);
	case CLOCK_RECALIBRATE:
		if (get_current_euid() != EUID_ROOT) return -EPERM;
		return clock_device_calibrate(clock_device);
	case CLOCK_SELECT:
		if (get_current_euid() != EUID_ROOT) return -EPERM;
		spinlock_acquire(&clocks_lock);
		if (clock_device->unplugged) {
			spinlock_release(&clocks_lock);
			return -ENXIO;
		}
		atomic_store(&main_clock, clock_device);
		spinlock_release(&clocks_lock);
		return 0;
	case CLOCK_GET_TICK:;
		clock_tick_t tick = clock_device_get_tick(clock_device);
		if (tick == CLOCK_NO_TICK) {
			return -EIO;
		}
		return safe_copy_auto_to(arg, &tick);
	case CLOCK_GET_TIME:;
		struct timespec time;
		int ret = clock_device_get_timespec(clock_device, &time);
		if (ret < 0) return ret;
		return safe_copy_auto_to(arg, &time);
	default:
		if (clock_device->ops && clock_device->ops->ioctl) {
			return clock_device->ops->ioctl(clock_device, request, arg);
		} else {
			return -ENOTTY;
		}
	}
}

static vfs_fd_ops_t clock_ops = {
	.read  = clock_read,
	.write = clock_write,
	.ioctl = clock_ioctl,
};

static void clock_destroy(device_t *device) {
	clock_device_t *clock_device = container_of(device, clock_device_t, device);
	spinlock_acquire(&clocks_lock);
	atomic_store(&clock_device->unplugged, 1);
	list_remove(&clocks, &clock_device->node);
	if (clock_get_main() == clock_device) {
		clock_autoselect();
	}
	spinlock_release(&clocks_lock);
}

static void clock_cleanup(device_t *device) {
	clock_device_t *clock_device = container_of(device, clock_device_t, device);
	zone_free(&clock_devices_zone, clock_device);
}

clock_device_t *clock_device_allocate(void) {
	clock_device_t *clock_device = zone_alloc(&clock_devices_zone);
	if (!clock_device) return NULL;
	memset(clock_device, 0, sizeof(clock_device_t));
	return clock_device;
}

int clock_device_register(clock_device_t *clock_device, const char *fmt, dev_t number) {
	clock_device->device.type    = DEVICE_CHAR;
	clock_device->device.ops     = &clock_ops;
	clock_device->device.destroy = clock_destroy;
	clock_device->device.cleanup = clock_cleanup;

	int ret = clock_device_calibrate(clock_device);
	if (ret < 0) return ret;

	ret = device_register(&clock_device->device, fmt, number);
	if (ret < 0) return ret;
	spinlock_acquire(&clocks_lock);
	list_append(&clocks, &clock_device->node);
	clock_autoselect();
	spinlock_release(&clocks_lock);
	return 0;
}

int clock_device_calibrate(clock_device_t *clock_device) {
	if (atomic_load(&clock_device->unplugged)) return -ENXIO;
	if (!clock_device->ops || !clock_device->ops->calibrate) {
		return -ENOTSUP;
	}
	int ret = clock_device->ops->calibrate(clock_device);
	if (ret < 0) return ret;

	// calculate offset with rtc
	struct timespec real_time;
	ret = rtc_get_time(&real_time);
	if (ret < 0) return ret;
	struct timespec clock_time;
	ret = clock_device_get_timespec(clock_device, &clock_time);
	if (ret < 0) return ret;

	timespec_sub(&clock_device->offset, &real_time, &clock_time);
	return 0;
}

clock_device_t *clock_get_main(void) {
	return atomic_load(&main_clock);
}
