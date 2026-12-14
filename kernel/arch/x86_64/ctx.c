#include <kernel/arch.h>
#include <kernel/mmu.h>
#include <kernel/module.h>
#include <kernel/print.h>
#include <kernel/sym.h>
#include <kernel/string.h>

extern uint64_t p_kernel_end[];

void arch_registers_dump(registers_t *registers, int level) {
	registers_t current_registers;
	if (!registers) {
		arch_registers_save(&current_registers);
		registers = &current_registers;
	}
    kprintf(level, "==================== REGISTERS DUMP ====================\n");
	kprintf(level, "rax : 0x%p\tr8  : 0x%p\n", registers->rax, registers->r8);
	kprintf(level, "rbx : 0x%p\tr9  : 0x%p\n", registers->rbx, registers->r9);
	kprintf(level, "rcx : 0x%p\tr10 : 0x%p\n", registers->rcx, registers->r10);
	kprintf(level, "rdx : 0x%p\tr11 : 0x%p\n", registers->rdx, registers->r11);
	kprintf(level, "rsi : 0x%p\tr12 : 0x%p\n", registers->rsi, registers->r12);
	kprintf(level, "rdi : 0x%p\tr13 : 0x%p\n", registers->rdi, registers->r13);
	kprintf(level, "rbp : 0x%p\tr14 : 0x%p\n", registers->rbp, registers->r14);
	kprintf(level, "rsp : 0x%p\tr15 : 0x%p\n", registers->rsp, registers->r15);
	kprintf(level, "================== SPECIAL REGISTERS ===================\n");
	kprintf(level, "cr2 : 0x%p\n", registers->cr2);
	kprintf(level, "rip : 0x%p\n", registers->rip);
	kprintf(level, "cs  : 0x%p\tss  : 0x%p\n", registers->cs, registers->ss);
	kprintf(level, "es  : 0x%p\tds  : 0x%p\n", registers->es, registers->ds);
	kprintf(level, "gs  : 0x%p\tfs  : 0x%p\n", registers->gs, registers->fs);
	kprintf(level, "========================= FLAG =========================\n");
	kprintf(level, "flags: 0x%lx\n", registers->flags);
}

static loaded_module_t *get_module(uintptr_t addr) {
	loaded_module_t *best = NULL;
	foreach (node, &loaded_mods) {
		loaded_module_t *module = container_of(node, loaded_module_t, node);
		if ((uintptr_t)module->meta->base > addr) break;
		best = module;
	}
	return best;
}

static const char *get_func_name(uintptr_t addr) {
	uintptr_t best_match = 0;
	const char *name     = "";
	for (size_t i = 0; i < symbols_count; i++) {
		if (symbols[i].value <= addr && symbols[i].value > best_match) {
			best_match = symbols[i].value;
			name       = symbols[i].name;
		}
	}

	// search in the sym list of modules and after kernel end
	if (addr > (uintptr_t)&p_kernel_end && exported_sym_list) {
		exported_sym *current = exported_sym_list;
		while (current) {
			if (current->value <= addr && current->value > best_match) {
				best_match = current->value;
				name       = current->name;
			}
			current = current->next;
		}
	}

	return name;
}

void arch_registers_stacktrace(registers_t *registers, int level) {
	kprintf(level, "====================== STACK TRACE =====================\n");
	kprintf(level, "most recent call\n");
	if (registers) kprintf(level, "<0x%lx> %s\n", registers->rip, get_func_name(registers->rip));
	uint64_t *rbp;
	if (registers) {
		rbp = (uint64_t *)registers->rbp;
	} else {
		asm("movq %%rbp, %0" : "=r"(rbp));
	}
	while (rbp && *rbp && *(rbp + 1)) {
		uintptr_t addr = *(rbp + 1);
		loaded_module_t *module = get_module(addr);
		if (module) {
			kprintf(level, "<%s+0x%lx> %s\n", module->meta->name, addr - (uintptr_t)module->meta->base, get_func_name(addr));
		} else {
			kprintf(level, "<0x%lx> %s\n", addr, get_func_name(addr));
		}
		rbp = (uint64_t *)(*rbp);
	}

	kprintf(level, "older call\n");
}

long arch_fault_get_prot(registers_t *fault) {
	if (fault->err_code & 0x10) return MMU_FLAG_EXEC;
	if (fault->err_code & 0x02) return MMU_FLAG_WRITE;
	return MMU_FLAG_READ;
}

void arch_registers_init(registers_t *registers, void *stack, void *start, int userspace) {
	// reset most registers
	memset(registers, 0, sizeof(registers_t));

	int flags    = userspace ? 0x202 : 0x002;
	int code_seg = userspace ? 0x1b  : 0x08;
	int data_seg = userspace ? 0x23  : 0x10;

	registers->flags = flags;
	registers->rsp   = (uintptr_t)stack;
	registers->rip   = (uintptr_t)start;
	registers->cs    = code_seg;
	registers->ss    = data_seg;
	registers->ds    = data_seg;
	registers->es    = data_seg;
	registers->gs    = data_seg;
	registers->fs    = data_seg;
}

int arch_registers_is_userspace(registers_t *registers) {
	return registers->cs == 0x1b;
}
