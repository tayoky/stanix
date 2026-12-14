#include <kernel/device.h>
#include <kernel/earlycon.h>
#include <kernel/kernel.h>
#include <kernel/print.h>
#include <kernel/serial.h>
#include <kernel/cmdline.h>
#include <kernel/string.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

static vfs_fd_t **kouts;
static size_t kouts_count;

void kout_buf(const char *buf, size_t size) {
	// when kout is not ready just output trought serial
	if (!kouts) {
		earlycon_output_all(buf, size);
		return;
	}
	for (size_t i = 0; i < kouts_count; i++) {
		vfs_write(kouts[i], buf, 0, size);
	}
}

void kout_vformat(const char *fmt, va_list args) {
	char buf[512];
	vsnprintf(buf, sizeof(buf), fmt, args);
	kout_buf(buf, strlen(buf));
}

void kout_format(const char *fmt, ...) {
	va_list args;
	va_start(args, fmt);
	kout_vformat(fmt, args);
	va_end(args);
}

void kok(void) {
	kout_format("[" COLOR_GREEN " OK " COLOR_RESET "]\n");
}

void kfail(void) {
	kout_format("[" COLOR_RED "FAIL" COLOR_RESET "]\n");
}

static const char *get_string(int level) {
	switch (level) {
	case KOUT_DEBUG:
		return "[" COLOR_BLUE "debug" COLOR_RESET "]";
	case KOUT_INFO:
		return "[" COLOR_YELLOW "infos" COLOR_RESET "]";
	case KOUT_STATUS:
		return "[" COLOR_YELLOW "status" COLOR_RESET "]";
	case KOUT_WARNING:
		return "[" COLOR_YELLOW " warn " COLOR_RESET "]";
	case KOUT_ERROR:
		return "[" COLOR_RED "error" COLOR_RESET "]";
	case KOUT_FATAL:
		return "[" COLOR_RED "fatal" COLOR_RESET "]";
	default:
		return "[" COLOR_BLUE "?????" COLOR_RESET "]";
	}
}

void __kprintf(const char *filename, long line, int level, const char *fmt, ...) {
	va_list args;
	va_start(args, fmt);
	char buf[512];
	vsnprintf(buf, sizeof(buf), fmt, args);
	kout_format("%s %s:%ld %s", get_string(level), filename, line, buf);
	va_end(args);
}

void init_kout(void) {
	kstatusf("init kout... ");
	const char *kout_option = kcmdline_get_option("--kout");
	char *dup               = kstrdup(kout_option);

	static vfs_fd_t *new_kouts[8];
	size_t new_kouts_count = 0;
	char *ptr;
	char *kout = strtok_r(dup, ",", &ptr);
	while (kout && new_kouts_count < arraylen(kouts)) {
		device_t *device = device_from_name(kout);
		if (!device) {
			kwarningf("could not find device '%s'\n", kout);
			continue;
		}
		vfs_fd_t *fd = device_open(device, O_WRONLY);
		device_release(device);
		if (IS_ERR(fd)) {
			kwarningf("could not open device '%s'\n", kout);
			continue;
		}
		new_kouts[new_kouts_count++] = fd;

		kout = strtok_r(NULL, ",", &ptr);
	}

	// now actually use it
	kouts       = new_kouts;
	kouts_count = new_kouts_count;

	kok();
	kinfof("found %ld kouts\n", kouts_count);
}
