#include <kernel/arch.h>
#include <kernel/kernel.h>
#include <kernel/module.h>
#include <kernel/panic.h>
#include <kernel/print.h>
#include <kernel/earlycon.h>
#include <kernel/scheduler.h>
#include <kernel/atomic.h>
#include <kernel/sym.h>

static ATOMIC(int) panic_count = 0;

ATTR_NORETURN void panic(const char *error, registers_t *fault) {
	arch_disable_interrupt();
	if (atomic_fetch_add(&panic_count, 1) > 0) {
		earlycon_output_str("\nkernel panic panicked\n");
		arch_halt();
	}
	pid_t tid           = 0;
	uintptr_t stack_top = 0;
	if (get_current_task()) {
		tid       = get_current_task()->tid;
		stack_top = KSTACK_TOP(get_current_task()->kernel_stack);
	}
	kfatalf(COLOR_RED "================= ERROR : KERNEL PANIC =================\n");
	kfatalf("error : %s\n", error);
	if (fault) kfatalf("code : 0x%lx\n", fault->err_code);
	kfatalf("========================= INFO =========================\n");
	kfatalf("tid : %ld\tstack top : 0x%p\n", tid, stack_top);

	if (fault) {
		arch_registers_dump(fault, KOUT_FATAL);
	} else {
		kfatalf("==================== REGISTERS DUMP ====================\n");
		kfatalf("unavailable\n");
	}
	arch_registers_stacktrace(fault, KOUT_FATAL);

	kfatalf(COLOR_RESET);
	arch_halt();
	__builtin_unreachable();
}
