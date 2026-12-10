#include <kernel/userspace.h>
#include <kernel/process.h>
#include <kernel/exec.h>
#include <kernel/elf.h>
#include <kernel/vfs.h>
#include <kernel/vmm.h>

int elf_check_header(Elf_Ehdr *header) {
	if (memcmp(header, ELFMAG, 4)) return 0;
	if (header->e_ident[EI_VERSION] != EV_CURRENT) return 0;
	if (header->e_ident[EI_DATA] != ELFDATA) return 0;
	if (header->e_ident[EI_CLASS] != ELFCLASS) return 0;
	if (header->e_machine != ELFMACHINE) return 0;

	return 1;
}

static int elf_push_long(void **stack, long value) {
	long *ptr = *stack;
	ptr--;
	if (user_copy_auto_to(ptr, &value) < 0) return -EFAULT;
	*stack = ptr;
	return 0;
}

static int elf_push_auxv(void **stack, int type, long value) {
	if (elf_push_long(stack, value) < 0) return -EFAULT;
	if (elf_push_long(stack, type) < 0) return -EFAULT;
	return 0;
}

static int elf_exact_read(vfs_fd_t *file, void *data, off_t offset, size_t size) {
	ssize_t r = vfs_read(file, data, offset, size);
	if (r < 0) return r;
	if ((size_t)r < size) return -ENOEXEC;
	return 0;
}

static int elf_load_segment(vfs_fd_t *file, Elf_Phdr *prog_header, uintptr_t base) {
	kassert(prog_header->p_type == PT_LOAD);
	if (prog_header->p_memsz == 0) return 0;

	// file size must be <= to virtual size
	if (prog_header->p_filesz > prog_header->p_memsz) {
		return -ENOEXEC;
	}

	// convert elf flags to paging flags
	long prot = MMU_FLAG_PRESENT | MMU_FLAG_USER;
	if (prog_header->p_flags & PF_R) {
		prot |= MMU_FLAG_READ;
	}
	if (prog_header->p_flags & PF_W) {
		prot |= MMU_FLAG_WRITE;
	}
	if (prog_header->p_flags & PF_X) {
		prot |= MMU_FLAG_EXEC;
	}

	if (prog_header->p_offset % PAGE_SIZE == prog_header->p_vaddr % PAGE_SIZE) {
		// we can use mmap

		// page align everything
		uintptr_t vaddr        = PAGE_ALIGN_DOWN(prog_header->p_vaddr + base);
		size_t vaddr_off       = prog_header->p_vaddr % PAGE_SIZE;
		off_t offset           = PAGE_ALIGN_DOWN(prog_header->p_offset);
		size_t filesz          = PAGE_ALIGN_UP(prog_header->p_filesz + vaddr_off);
		size_t memsz           = PAGE_ALIGN_UP(prog_header->p_memsz + vaddr_off);
		size_t filesz_remainer = 0;

		if (prog_header->p_memsz > prog_header->p_filesz && (prog_header->p_filesz + vaddr_off) % PAGE_SIZE != 0) {
			filesz_remainer = (prog_header->p_filesz + vaddr_off) % PAGE_SIZE;
		}

		vmm_seg_t *file_seg = NULL;
		vmm_seg_t *anon_seg = NULL;
		if (filesz > 0) {
			vmm_seg_t *seg = vmm_map(vaddr, filesz, MMU_FLAG_WRITE | MMU_FLAG_PRESENT, VMM_FLAG_PRIVATE, file, offset);
			if (IS_ERR(seg)) return PTR2ERR(seg);
			
			// zero the last page
			if (filesz_remainer > 0) {
				uintptr_t start_bss = vaddr + filesz - PAGE_SIZE + filesz_remainer;
				// UNSAFE
				if (user_memset((void *)start_bss, 0, PAGE_SIZE - filesz_remainer) < 0) return -EFAULT;
			}
			vmm_chprot(seg, prot);
		}
		if (memsz > filesz) {
			// we need to fill with anonymous mapping
			vaddr += filesz;
			anon_seg = vmm_map(vaddr, memsz - filesz, prot, VMM_FLAG_PRIVATE | VMM_FLAG_ANONYMOUS, NULL, 0);
			if (IS_ERR(anon_seg)) {
				vmm_unmap(file_seg);
				return PTR2ERR(anon_seg);
			}
		}
	} else {
		uintptr_t start = PAGE_ALIGN_DOWN(prog_header->p_vaddr) + base;
		uintptr_t end   = PAGE_ALIGN_UP(prog_header->p_vaddr + prog_header->p_memsz + base);

		vmm_seg_t *seg = vmm_map(start, end - start, MMU_FLAG_WRITE | MMU_FLAG_PRESENT, VMM_FLAG_PRIVATE | VMM_FLAG_ANONYMOUS, NULL, 0);
		if (IS_ERR(seg)) return PTR2ERR(seg);


		int ret = elf_exact_read(file, (void *)(prog_header->p_vaddr + base), prog_header->p_offset, prog_header->p_filesz);
		if (ret < 0) {
			vmm_unmap(seg);
			return ret;
		}

		// set the protection
		vmm_chprot(seg, prot);
	}
	return 0;
}

static int elf_enter(exec_t *exec, Elf_Ehdr *header, uintptr_t base, vfs_fd_t *interpret) {
	// map stack
	long stack_flags = MMU_FLAG_READ | MMU_FLAG_WRITE | MMU_FLAG_USER | MMU_FLAG_PRESENT;
	vmm_map(USER_STACK_BOTTOM, USER_STACK_SIZE, stack_flags, VMM_FLAG_ANONYMOUS | VMM_FLAG_PRIVATE, NULL, 0);

	// keep a one page guard between the executable and the heap
	get_current_proc()->heap_start += PAGE_SIZE;

	get_current_proc()->heap_end = get_current_proc()->heap_start;

	void *sp = (void *)USER_STACK_TOP;

	// restore envp strings
	for (int i = exec->envc - 1; i >= 0; i--) {
		size_t size = strlen(exec->envp[i]) + 1;
		char *str  = sp;
		str -= size;
		sp = str;
		user_copy_to(str, exec->envp[i], size);
	}

	// restore argv strings
	for (int i = exec->argc - 1; i >= 0; i--) {
		kdebugf("got %p\n", exec->argv[i]);
		size_t size = strlen(exec->argv[i]) + 1;
		char *str  = sp;
		str -= size;
		sp = str;
		user_copy_to(str, exec->argv[i], size);
	}


	// align stack on 16 bytes
	sp = (void *)((uintptr_t)sp & ~0xf);

	// calculate the amount of space taken by envp and argv
	// no need to calculate auxiliary or NULL pointer because
	// auxiliary is always aligned (multiple of 2 long)
	// the NULL of envp go with the NULL of argv
	// so always a multiple of 16 bytes
	// and then argc take 8
	if (((exec->argc + exec->envc) % 2) != 1) {
		// we must add a padding long so the stack is 16 byte aligned at the end
		if (elf_push_long(&sp, 0) < 0) return -EFAULT;
	}

	// push auxiliary vector
	if (elf_push_auxv(&sp, AT_NULL, 0) < 0)                  return -EFAULT;
	if (elf_push_auxv(&sp, AT_BASE, base) < 0)               return -EFAULT;
	if (elf_push_auxv(&sp, AT_UID, get_current_uid()) < 0)   return -EFAULT;
	if (elf_push_auxv(&sp, AT_EUID, get_current_euid()) < 0) return -EFAULT;
	if (elf_push_auxv(&sp, AT_GID, get_current_gid()) < 0)   return -EFAULT;
	if (elf_push_auxv(&sp, AT_EGID, get_current_egid()) < 0) return -EFAULT;

	int interpret_fd = 0;
	if (interpret) {
		interpret_fd = fd_add(vfs_dup(interpret), FD_CLOEXEC);
		if (interpret_fd < 0) {
			vfs_close(interpret);
			return interpret_fd;
		}
		if (elf_push_auxv(&sp, AT_EXECFD, interpret_fd) < 0) goto close_interpret;
	}

	// push envp
	uintptr_t ptr = USER_STACK_TOP;
	if (elf_push_long(&sp, 0) < 0) goto close_interpret;
	for (int i = exec->envc - 1; i >= 0; i--) {
		ptr -= strlen(exec->envp[i]) + 1;
		if (elf_push_long(&sp, ptr) < 0) goto close_interpret;
	}

	// push argv
	if (elf_push_long(&sp, 0) < 0) goto close_interpret;
	for (int i = exec->argc - 1; i >= 0; i--) {
		ptr -= strlen(exec->argv[i]) + 1;
		if (elf_push_long(&sp, ptr) < 0) goto close_interpret;
	}

	if (elf_push_long(&sp, exec->argc) < 0) {
close_interpret:
		if (interpret) {
			fd_get_and_remove(interpret_fd);
			vfs_close(interpret);
		}
		return -EFAULT;
	}

	// now jump into the program !!
	exec_prepare_registers(exec, sp, (void *)(header->e_entry + base));
	return 0;
}

static int elf_exec_file(exec_t *exec, vfs_fd_t *file, uintptr_t base, vfs_fd_t *interpret) {
	int ret = 0;

	// first read the header
	Elf_Ehdr header;
	ret = elf_exact_read(file, &header, 0, sizeof(header));
	if (ret < 0) return ret;

	// then verify it
	if (!elf_check_header(&header)) {
		return -ENOEXEC;
	}

	switch (header.e_type) {
	case ET_EXEC:
		// ET_EXEC files are not relocatable
		base = 0;
		break;
	case ET_DYN:
		break;
	default:
		return -ENOEXEC;
	}

	// it must have an entry point else it's a library
	if (!header.e_entry) {
		return -ELIBEXEC;
	}

	// set the heap start to 0 for future comparison
	get_current_proc()->heap_start = 0;

	// then iterate through each program header
	off_t offset = header.e_phoff;
	int committed = 0;
	for (size_t i = 0; i < header.e_phnum; i++) {
		Elf_Phdr prog_header;
		ret = elf_exact_read(file, &prog_header, offset, sizeof(prog_header));
		if (ret < 0) return ret;
		offset += header.e_phentsize;

		if (prog_header.p_type == PT_INTERP) {
			if (committed) {
				// the PT_INTERP must be the first
				kinfof("invalid PT_INTERP not before first PT_LOAD\n");
				return -ENOEXEC;
			}

			if (interpret) {
				// an interpreter cannot have an interpreter
				kinfof("elf interpreter with interpreter\n");
				return -ENOEXEC;
			}

			char interp_path[PATH_MAX];
			size_t size = prog_header.p_filesz;
			if (size >= PATH_MAX) size = PATH_MAX - 1;
			ret = elf_exact_read(file, interp_path, prog_header.p_offset, size);
			if (ret < 0) return ret;
			interp_path[size] = '\0';

			vfs_fd_t *interpreter = vfs_open(interp_path, O_RDONLY);
			if (IS_ERR(interpreter)) {
				ret = PTR2ERR(interpreter);
				return ret == -ENOENT ? -ELIBACC : ret;
			}

			ret = elf_exec_file(exec, interpreter, 0x100000000, file);
			vfs_close(interpreter);
			return ret;
		}
		// only load program headers with PT_LOAD
		if (prog_header.p_type != PT_LOAD) {
			kdebugf("ignored header of type %d\n", prog_header.p_type);
			continue;
		}

		if (!committed) {
			exec_commit(exec);
			committed = 1;
		}

		// make sure heap start is after the segment
		// so at the end the heap start is right after the end of executable
		if (get_current_proc()->heap_start < PAGE_ALIGN_UP(prog_header.p_vaddr + prog_header.p_memsz)) {
			get_current_proc()->heap_start = PAGE_ALIGN_UP(prog_header.p_vaddr + prog_header.p_memsz);
		}
	
		ret = elf_load_segment(file, &prog_header, base);
		if (ret < 0) return ret;
	}

	return elf_enter(exec, &header, base, interpret);
}

static int elf_check(exec_binfmt_t *binfmt, exec_t *exec, vfs_fd_t *file) {
	(void)binfmt;
	(void)exec;
	Elf_Ehdr header;
	ssize_t ret = vfs_read(file, &header, 0, sizeof(header));
	if (ret < 0) return ret;
	if ((size_t)ret < sizeof(header)) return 0;
	return elf_check_header(&header);
}

static int elf_exec(exec_binfmt_t *binfmt, exec_t *exec, vfs_fd_t *file) {
	(void)binfmt;
	return elf_exec_file(exec, file, 0x100000000, NULL);
}

static exec_binfmt_t elf_binfmt = {
	.name = "elf",
	.priority = 1,
	.check = elf_check,
	.exec = elf_exec,
};

void init_elf(void) {
	exec_binfmt_register(&elf_binfmt);
}
