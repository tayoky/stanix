#include <kernel/limine.h>
#include <kernel/serial.h>
#include <kernel/kernel.h>
#include <kernel/asm.h>
#include <kernel/print.h>
#include <kernel/pmm.h>
#include <kernel/mmu.h>
#include <kernel/kheap.h>
#include <kernel/tmpfs.h>
#include <kernel/tarfs.h>
#include <kernel/device.h>
#include <kernel/framebuffer.h>
#include <kernel/fbcon.h>
#include <kernel/tty.h>
#include <kernel/irq.h>
#include <kernel/string.h>
#include <kernel/sys.h>
#include <kernel/exec.h>
#include <kernel/rtc.h>
#include <kernel/module.h>
#include <kernel/procfs.h>
#include <kernel/sysfs.h>
#include <kernel/socket.h>
#include <kernel/input.h>
#include <kernel/futex.h>
#include <kernel/signal.h>
#include <kernel/xarray.h>
#include <kernel/unix.h>
#include <kernel/poll.h>
#include <kernel/bus.h>
#include <kernel/vmm.h>
#include <kernel/acpi.h>
#include <kernel/bootinfo.h>
#include <kernel/process.h>
#include <kernel/block.h>
#include <kernel/workqueue.h>
#include <kernel/cmdline.h>
#include <kernel/fsthreads.h>
#include <kernel/elf.h>
#include <kernel/shebang.h>
#include <sys/time.h>

static kernel_table master_kernel_table;
kernel_table *kernel = &master_kernel_table;

static void print_license(void) {
	kinfof("the STANIX kernel\n");
	kinfof("Copyright (C) 2024 - 2026 Tayoky\n");
	kinfof("\n");
	kinfof("This program is free software: you can redistribute it and/or modify\n");
	kinfof("it under the terms of the GNU General Public License as published by\n");
	kinfof("the Free Software Foundation, either version 3 of the License, or\n");
	kinfof("(at your option) any later version.\n");
	kinfof("\n");
	kinfof("This program is distributed in the hope that it will be useful,\n");
	kinfof("but WITHOUT ANY WARRANTY; without even the implied warranty of\n");
	kinfof("MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the\n");
	kinfof("GNU General Public License for more details.\n");
}

static void spawn_init(void) {
	kstatusf("try spawn init...\n");

	// first get the path for the init program
	const char *init_path = kcmdline_get_option("--init");
	if (!init_path) init_path = "/bin/init";

	kinfof("try to exec %s\n", init_path);

	const char *arg[] = {
		init_path,
		kcmdline_get(),
		NULL
	};

	const char *env[] = {
		"KERNEL=stanix",
		NULL
	};

	// TODO : open the console instead
	fd_add(vfs_open("/dev/tty0", O_RDWR), 0);
	fd_add(vfs_open("/dev/tty0", O_RDWR), 0);
	fd_add(vfs_open("/dev/tty0", O_RDWR), 0);

	registers_t context;

	if (exec(&context, init_path, arg, env) < 0) {
		kfail();
		kinfof("cannot spawn %s\n", init_path);

		kinfof("halt because no init program can be executed\n");
		arch_halt();
	}
	arch_registers_load(&context);
}

// the generic entry point
void kmain(void) {
	kinfof("███████╗████████╗ █████╗ ███╗   ██╗██╗██╗  ██╗    \n");
	kinfof("██╔════╝╚══██╔══╝██╔══██╗████╗  ██║██║╚██╗██╔╝    \n");
	kinfof("███████╗   ██║   ███████║██╔██╗ ██║██║ ╚███╔╝     \n");
	kinfof("╚════██║   ██║   ██╔══██║██║╚██╗██║██║ ██╔██╗     \n");
	kinfof("███████║   ██║   ██║  ██║██║ ╚████║██║██╔╝ ██╗    \n");
	kinfof("╚══════╝   ╚═╝   ╚═╝  ╚═╝╚═╝  ╚═══╝╚═╝╚═╝  ╚═╝    \n");
	kinfof("                                                  \n");
	kinfof("██╗  ██╗███████╗██████╗ ███╗   ██╗███████╗██╗     \n");
	kinfof("██║ ██╔╝██╔════╝██╔══██╗████╗  ██║██╔════╝██║     \n");
	kinfof("█████╔╝ █████╗  ██████╔╝██╔██╗ ██║█████╗  ██║     \n");
	kinfof("██╔═██╗ ██╔══╝  ██╔══██╗██║╚██╗██║██╔══╝  ██║     \n");
	kinfof("██║  ██╗███████╗██║  ██║██║ ╚████║███████╗███████╗\n");
	kinfof("╚═╝  ╚═╝╚══════╝╚═╝  ╚═╝╚═╝  ╚═══╝╚══════╝╚══════╝\n");
	print_license();

	// memory failure during early boot is OOM
	pmm_set_flags(ALLOC_FLAG_OOM);

	init_bootinfo();
	init_pmm();
	kinfof("used pages: 0x%lx\n", pmm_get_used_pages());
	init_mmu();
	init_second_stage_pmm();
	init_kheap();
	init_xarray();
	init_acpi();
	init_resource();
	init_irq();
	init_vfs();
	init_tmpfs();
	mount_initrd();
	init_devices();
	init_mem_devices();
	init_liminefb();
	init_fbcon();
	init_sleep();
	init_poll();
	init_ptys();
	init_kout();
	init_vmm();
	init_cred();
	init_proc();
	init_signal();
	init_task();

	// init_task reset the flags	
	pmm_set_flags(ALLOC_FLAG_OOM);

	init_workqueue();
	init_bus();
	init_root_bus();
	init_rtc();
	init_timer();
	init_elf();
	init_shebang();
	init_mod();
	init_procfs();
	init_sysfs();
	init_sockets();
	init_unix_socket();
	init_block();
	init_input();
	init_futexes();
	init_fsthreads();

	// from now on, handle memory failure gracefully
	pmm_set_flags(0);
	

	kstatusf("finish init kernel\n");
	spawn_init();
}
