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

static void elf_push_long(void **stack, long value) {
	long *ptr = *stack;
	ptr--;
	*ptr   = value;
	*stack = ptr;
}

static void elf_push_auxv(void **stack, int type, long value) {
	elf_push_long(stack, value);
	elf_push_long(stack, type);
}

static int elf_exact_read(vfs_fd_t *file, void *data, off_t offset, size_t size) {
	ssize_t r = vfs_read(file, data, offset, size);
	if (r < 0) return ret;
	if (r < size) return -ENOEXEC;
	return 0;
}

static int elf_load_segment(vmm_t *space, Elf_Phdr *prog_header, uintptr_t base) {
	kassert(prog_header->p_type == PT_LOAD);
		
	if (prog_header->p_memsz) return 0;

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
				memset((void *)start_bss, 0, PAGE_SIZE - filesz_remainer);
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

		vmm_seg_t *seg = vmm_map(start, end - start, end - start, MMU_FLAG_WRITE | MMU_FLAG_PRESENT, VMM_FLAG_PRIVATE | VMM_FLAG_ANONYMOUS, NULL, 0);
		if (IS_ERR(seg)) return PTR2ERR(seg);


		int ret = elf_exact_read(file, (void *)(prog_header->p_vaddr + base), prog_header->p_offset, prog_header->p_filesz);
		if (ret < 0) {
			vmm_unmap(space, seg);
			return r;
		}

		// set the protection
		vmm_chprot(seg, prot);
	}
	return 0;
}

int elf_exec(vfs_fd_t *file, int argc, char **argv, int envc, char **envp, uintptr_t base, size_t depth, vfs_fd_t *interpret) {
	int ret = 0;

	// first read the header
	Elf_Ehdr header;
	ret = elf_exact_read(file, &header, 0, sizeof(header));
	if (ret < 0) {
error:
		vfs_close(file);
		return ret;
	}

	// then verify it
	if (!elf_check_header(&header)) {
		ret = -ENOEXEC;
		goto error;
	}

	switch (header.e_type) {
	case ET_EXEC:
		// ET_EXEC files are not relocatable
		base = 0;
		break;
	case ET_DYN:
		break;
	default:
		ret = -ENOEXEC;
		goto error;
	}

	// it must have an entry point else it's a library
	if (!header.e_entry) {
		ret = -ELIBEXEC;
		goto error;
	}

	if (depth == 0) {
		// save argv
		char **saved_argv = kmalloc((argc + 1) * sizeof(char *));
		for (int i = 0; i < argc; i++) {
			saved_argv[i] = strdup(argv[i]);
		}
		saved_argv[argc] = NULL; // last NULL entry at the end

		// save envp
		char **saved_envp = kmalloc((envc + 1) * sizeof(char *));
		for (int i = 0; i < envc; i++) {
			saved_envp[i] = strdup(envp[i]);
		}
		saved_envp[envc] = NULL; // last NULL entry at the end
		argv             = saved_argv;

	}

	// set the heap start to 0 for future comparison
	get_current_proc()->heap_start = 0;

	// then iterate through each program header
	off_t offset = header.e_phoff;
	for (size_t i = 0; i < header.e_phnum; i++) {
		Elf_Phdr prog_header;
		ssize_t r = elf_exact_read(file, &prog_header, offset, sizeof(prog_header));
		if (r < 0) {
			ret = r;
			goto error;
		}
		offset += header.e_phentsize;

		if (prog_header.p_type == PT_INTERP) {
			char interp[PATH_MAX];
			size_t size = prog_header.p_filesz;
			if (size >= PATH_MAX) size = PATH_MAX - 1;
			vfs_read(file, interp, prog_header.p_offset, size);
			interp[size] = '\0';

			if (interpret) {
				vfs_close(file);
			} else {
				interpret = file;
			}

			return elf_exec(interp, argc, argv, envc, envp, 0x100000000, depth + 1, interpret);
		}
		// only load program headers with PT_LOAD
		if (prog_header.p_type != PT_LOAD) {
			kdebugf("ignored header of type %d\n", prog_header.p_type);
			continue;
		}

		// make sure heap start is after the segment
		// so at the end the heap start is right after the end of executable
		if (get_current_proc()->heap_start < PAGE_ALIGN_UP(prog_header.p_vaddr + prog_header.p_memsz)) {
			get_current_proc()->heap_start = PAGE_ALIGN_UP(prog_header.p_vaddr + prog_header.p_memsz);
		}
	
		ret = elf_load_segment(file, &prog_header);
		if (ret < 0) {
			exec
		}
	}

	vfs_close(file);

	// map stack
	long stack_flags = MMU_FLAG_READ | MMU_FLAG_WRITE | MMU_FLAG_USER | MMU_FLAG_PRESENT;
	vmm_map(USER_STACK_BOTTOM, USER_STACK_SIZE, stack_flags, VMM_FLAG_ANONYMOUS | VMM_FLAG_PRIVATE, NULL, 0);

	// keep a one page guard between the executable and the heap
	get_current_proc()->heap_start += PAGE_SIZE;

	get_current_proc()->heap_end = get_current_proc()->heap_start;

	void *sp = (void *)USER_STACK_TOP;

	// restore envp strings
	for (int i = envc - 1; i >= 0; i--) {
		size_t len = strlen(envp[i]) + 1;
		char *str  = sp;
		str -= len;
		sp = str;
		strcpy(str, envp[i]);
	}

	// restore argv strings
	for (int i = argc - 1; i >= 0; i--) {
		size_t len = strlen(argv[i]) + 1;
		char *str  = sp;
		str -= len;
		sp = str;
		strcpy(str, argv[i]);
	}


	// align stack on 16 bytes
	sp = (void *)((uintptr_t)sp & ~0xf);

	// calculate the amount of space taken by envp and argv
	// no need to calculate auxiliary or NULL pointer because
	// auxiliary is always aligned (multiple of 2 long)
	// the NULL of envp go with the NULL of argv
	// so always a multiple of 16 bytes
	// and then argc take 8
	if (((argc + envc) % 2) != 1) {
		// we must add a padding long so the stack is 16 byte aligned at the end
		elf_push_long(&sp, 0);
	}

	// push auxiliary vector
	elf_push_auxv(&sp, AT_NULL, 0);
	elf_push_auxv(&sp, AT_BASE, base);
	elf_push_auxv(&sp, AT_UID, get_current_uid());
	elf_push_auxv(&sp, AT_EUID, get_current_euid());
	elf_push_auxv(&sp, AT_GID, get_current_gid());
	elf_push_auxv(&sp, AT_EGID, get_current_egid());

	if (interpret) {
		int fd = fd_add(interpret, FD_CLOEXEC);
		elf_push_auxv(&sp, AT_EXECFD, fd);
	}

	// push envp
	uintptr_t ptr = USER_STACK_TOP;
	elf_push_long(&sp, 0);
	for (int i = envc - 1; i >= 0; i--) {
		ptr -= strlen(envp[i]) + 1;
		kfree(envp[i]);
		elf_push_long(&sp, ptr);
	}
	kfree(envp);

	// push argv
	elf_push_long(&sp, 0);
	for (int i = argc - 1; i >= 0; i--) {
		ptr -= strlen(argv[i]) + 1;
		kfree(argv[i]);
		elf_push_long(&sp, ptr);
	}
	kfree(argv);

	elf_push_long(&sp, argc);

	// now jump into the program !!
	exec_prepare_registers(registers, sp, (void *)(header.e_entry + base);
	arch_registers_load(&context);
	return 0;
}

/**
 * @brief once this function is called, the process as commited to the exec and any exec error will cause a SIGBUS
 * @param file the file to exec
 */
void exec_commit(vfs_fd_t *file) {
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
	if (vfs_getattr(file->inode, &st) >= 0 && (st.st_mode & (S_ISUID | S_ISGID))) {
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
}

void exec_prepare_registers(registers_t *registers, void *sp, void *entry) {
	kdebugf("exec entry : %p\n", entry);

	// reset the fpu and tls to avoid leaking the old state
	preempt_disable();
	arch_fpu_init(&get_current_task()->context.fpu);
	if (task_get_current_flags() & TASK_FLAG_FPU) {
		atomic_fetch_and(&get_current_task()->flags, ~TASK_FLAG_FPU);
		arch_fpu_disable();
	}
	lpreempt_enable();
	get_current_task()->context.tls_base = 0;
	arch_set_tls(0);

	arch_registers_init(registers, sp, entry, 1);
}

static int exec_file(registers_t *registers, size_t depth, vfs_fd_t *file, const char **argv, const char **envp) {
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

	// save argv
	// UNSAFE
	char **saved_argv = kmalloc((argc + 1) * sizeof(char *));
	for (int i = 0; i < argc; i++) {
		saved_argv[i] = strdup(argv[i]);
	}
	saved_argv[argc] = NULL; // last NULL entry at the end

	// save envp
	// UNSAFE
	char **saved_envp = kmalloc((envc + 1) * sizeof(char *));
	for (int i = 0; i < envc; i++) {
		saved_envp[i] = strdup(envp[i]);
	}
	saved_envp[envc] = NULL; // last NULL entry at the end
	argv             = saved_argv;

	// TODO : copy argc and envp to kernel memory
	return elf_exec(path, argv, envp, 0x100000000, 0, NULL);
}

int exec_file(registers_t *registers, vfs_fd_t *file, const char **argv, const char **envp) {
	// setup new cmdline and exe path
	set_cmdline(argv[0]);
	vfs_dentry_release(get_current_proc()->exe);
	get_current_proc()->exe = vfs_dentry_ref(file->dentry);

	return exec_file_recur(registers, 0, file, argv, envp),
}

int exec(registers_t *registers, const char *path, const char **argv, const char **envp) {
	vfs_fd_t *file = vfs_open(path, O_RDONLY);
	if (IS_ERR(file)) return PTR2ERR(file);

	int ret = exec_file(registers, file, argc, argv, envc, envp);
	if (ret > 0) return ret;
	return 0;
}
