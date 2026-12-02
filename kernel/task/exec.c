#include <kernel/exec.h>
#include <kernel/kernel.h>
#include <kernel/print.h>
#include <kernel/process.h>
#include <kernel/string.h>
#include <kernel/sys.h>
#include <kernel/userspace.h>
#include <kernel/arch.h>
#include <kernel/vmm.h>
#include <kernel/elf.h>
#include <errno.h>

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

// TODO : move into binfmt/elf.c and make a modular exec system
static int elf_exec(exec_t *exec, vfs_fd_t *file, uintptr_t base, vfs_fd_t *interpret) {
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

			ret = elf_exec(exec, interpreter, 0x100000000, file);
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

void exec_commit(exec_t *exec) {
	exec->committed = 1;
	// TODO : kill others threads
	
	vmm_unmap_all();

	// close fds with CLOEXEC flags
	xarray_acquire_read(&get_current_proc()->fd_table);
	xarray_foreach (index, value, &get_current_proc()->fd_table) {
		long flags;
		vfs_fd_t *fd = fd_value2fd(value, &flags);
		if (flags & FD_CLOEXEC) {
			fd_get_and_remove(index);
			xarray_release_read(&get_current_proc()->fd_table);
			vfs_close(fd);
			xarray_acquire_read(&get_current_proc()->fd_table);
		}
	}
	xarray_release_read(&get_current_proc()->fd_table);
	
	// reset signal handling of handled signals
	spinlock_acquire(&get_current_proc()->proc_lock);
	for (size_t i = 0; i < arraylen(get_current_proc()->sig_handlers); i++) {
		if (get_current_proc()->sig_handlers[i].sa_handler != SIG_IGN) {
			get_current_proc()->sig_handlers[i].sa_handler = SIG_DFL;
		}
	}
	spinlock_release(&get_current_proc()->proc_lock);

	// check setuid/setgid bi
	struct stat st;
	if (vfs_getattr(exec->file->inode, &st) >= 0 && (st.st_mode & (S_ISUID | S_ISGID))) {
		spinlock_acquire(&get_current_proc()->proc_lock);
		cred_t *new_cred = cred_dup(get_current_cred());
		if (st.st_mode & S_ISUID) {
			new_cred->suid = get_current_cred()->euid;
			new_cred->euid = st.st_uid;
		}
		if (st.st_mode & S_ISGID) {
			new_cred->sgid = get_current_cred()->egid;
			new_cred->egid = st.st_gid;
		}
		set_current_cred(new_cred);
		spinlock_release(&get_current_proc()->proc_lock);
	}

	// setup new cmdline and exe path
	set_cmdline(exec->argv[0]);
	vfs_dentry_release(get_current_proc()->exe);
	get_current_proc()->exe = vfs_dentry_ref(exec->file->dentry);
}

void exec_prepare_registers(exec_t *exec, void *sp, void *entry) {
	// we must commit before preparing
	kassert(exec->committed);

	kdebugf("exec entry : %p\n", entry);

	// reset the fpu and tls to avoid leaking the old state
	preempt_disable();
	arch_fpu_init(&get_current_task()->context.fpu);
	if (task_get_current_flags() & TASK_FLAG_FPU) {
		atomic_fetch_and(&get_current_task()->flags, ~TASK_FLAG_FPU);
		arch_fpu_disable();
	}
	preempt_enable();
	get_current_task()->context.tls_base = 0;
	arch_set_tls(0);

	arch_registers_init(exec->registers, sp, entry, 1);
}

static int exec_file_recur(exec_t *exec, vfs_fd_t *file) {
	if (exec->depth++ > 8) {
		// prevent stack overflow
		return -ELOOP;
	}

	if (!file->inode) {
		return -EINVAL;
	}
	if (!(vfs_perm(file->inode) & PERM_EXECUTE)) {
		return -EACCES;
	}

	kassert(file->dentry);
	if (file->dentry->mount_point->flags & MS_NOEXEC) {
		return -EACCES;
	}

	return elf_exec(exec, file, 0x100000000, NULL);
}

int exec_file(registers_t *registers, vfs_fd_t *file, const char **argv, const char **envp) {
	exec_t exec = {
		.registers = registers,
		.depth  = 0,
		.file   = file,
	};

	// save argv
	for (size_t i = 0;; i++) {
		char *value;
		if (safe_copy_auto_from(&value, &argv[i]) < 0) return -EFAULT;
		if (!value) break;
		exec.argc++;
	}
	exec.argv = kmalloc((exec.argc + 1) * sizeof(char *));
	for (int i = 0; i < exec.argc; i++) {
		char *value;
		if (safe_copy_auto_from(&value, &argv[i]) < 0) return -EFAULT;
		if (!value) {
			exec.argc = i;
			break;
		}

		// UNSAFE
		exec.argv[i] = strdup(value);
	}
	exec.argv[exec.argc] = NULL; // last NULL entry at the end

	// save envp
	for (size_t i = 0;; i++) {
		char *value;
		if (safe_copy_auto_from(&value, &envp[i]) < 0) return -EFAULT;
		if (!value) break;
		exec.envc++;
	}
	exec.envp = kmalloc((exec.envc + 1) * sizeof(char *));
	for (int i = 0; envp[i]; i++) {
		char *value;
		if (safe_copy_auto_from(&value, &envp[i]) < 0) return -EFAULT;
		if (!value) {
			exec.envc = i;
			break;
		}

		// UNSAFE
		exec.envp[i] = strdup(value);
	}
	exec.envp[exec.envc] = NULL; // last NULL entry at the end
	
	int ret = exec_file_recur(&exec, file);

	for (int i = 0; exec.argv[i]; i++) {
		kfree(exec.argv[i]);
	}
	kfree(exec.argv);
	for (int i = 0; exec.envp[i]; i++) {
		kfree(exec.envp[i]);
	}
	kfree(exec.envp);

	if (ret < 0 && exec.committed) {
		// we are already committed we cannot return
		kinfof("exec error after commiting\n");
		proc_sigexit(SIGBUS);
	}
	return ret;
}

int exec(registers_t *registers, const char *path, const char **argv, const char **envp) {
	vfs_fd_t *file = vfs_open(path, O_RDONLY);
	if (IS_ERR(file)) return PTR2ERR(file);

	int ret = exec_file(registers, file, argv, envp);
	vfs_close(file);
	return ret;
}
