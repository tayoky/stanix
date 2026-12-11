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

static rwsem_t binfmts_lock;
static list_t binfmts ATTR_GUARDED_BY(&binfmts_lock);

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

static exec_binfmt_t *exec_find_binfmt(exec_t *exec, vfs_fd_t *file) {
	rwsem_acquire_read(&binfmts_lock);
	exec_binfmt_t *best = NULL;
	int best_priority = 0;
	foreach (node, &binfmts) {
		exec_binfmt_t *binfmt = container_of(node, exec_binfmt_t, node);
		if (!binfmt->check || !binfmt->exec) continue;
		if (binfmt->priority <= best_priority) continue;
		int ret = binfmt->check(binfmt, exec, file);
		if (ret < 0) return ERR2PTR(ret);
		if (ret) {
			// match
			best = binfmt;
			best_priority = binfmt->priority;
		}
	}
	rwsem_release_read(&binfmts_lock);
	return best;
}

int exec_file_recur(exec_t *exec, vfs_fd_t *file) {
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

	exec_binfmt_t *binfmt = exec_find_binfmt(exec, file);
	if (IS_ERR(binfmt)) return PTR2ERR(binfmt);
	if (!binfmt) return -ENOEXEC;

	return binfmt->exec(binfmt, exec, file);
}

int exec_file_recur_argv(exec_t *exec, vfs_fd_t *file, const char *path, const char **argv, int argc) {
	const char *old_path = exec->path;
	const char **old_argv = exec->argv;
	int old_argc    = exec->argc;

	exec->path = path;
	exec->argv = argv;
	exec->argc = argc;

	int ret = exec_file_recur(exec, file);

	exec->path = old_path;
	exec->argv = old_argv;
	exec->argc = old_argc;
	return ret;
}

int exec_recur_argv(exec_t *exec, const char *path, const char **argv, int argc) {
	vfs_fd_t *file = vfs_open(path, O_RDONLY);
	if (IS_ERR(file)) return PTR2ERR(file);

	int ret = exec_file_recur_argv(exec, file, path, argv, argc);
	vfs_close(file);
	return ret;
}

int exec_file(registers_t *registers, vfs_fd_t *file, const char *path, const char **argv, const char **envp) {
	exec_t exec = {
		.registers = registers,
		.depth  = 0,
		.file   = file,
	};

	// save path
	// UNSAFE
	char *saved_path = kstrdup(path);
	if (!saved_path) return -ENOMEM;
	exec.path = saved_path;

	int ret = 0;

	// save argv
	for (size_t i = 0;; i++) {
		char *value;
		if (safe_copy_auto_from(&value, &argv[i]) < 0) {
			ret = -EFAULT;
			goto free_path;
		}
		if (!value) break;
		exec.argc++;
	}
	char **saved_argv = kzalloc((exec.argc + 1) * sizeof(char *));
	if (!saved_argv) {
		ret = -ENOMEM;
		goto free_path;
	}
	for (int i = 0; i < exec.argc; i++) {
		char *value;
		if (safe_copy_auto_from(&value, &argv[i]) < 0) {
			ret = -EFAULT;
			goto free_argv;
		}
		if (!value) {
			exec.argc = i;
			break;
		}

		// UNSAFE
		saved_argv[i] = kstrdup(value);
		if (!saved_argv[i]) {
			ret = -ENOMEM;
			goto free_argv;
		}
	}
	saved_argv[exec.argc] = NULL; // last NULL entry at the end
	exec.argv = (const char **)saved_argv;

	// save envp
	for (size_t i = 0;; i++) {
		char *value;
		if (safe_copy_auto_from(&value, &envp[i]) < 0) {
			ret = -EFAULT;
			goto free_argv;
		}
		if (!value) break;
		exec.envc++;
	}
	char **saved_envp = kzalloc((exec.envc + 1) * sizeof(char *));
	if (!saved_envp) {
		ret = -ENOMEM;
		goto free_argv;
	}
	for (int i = 0; envp[i]; i++) {
		char *value;
		if (safe_copy_auto_from(&value, &envp[i]) < 0) {
			ret = -EFAULT;
			goto free_envp;
		}
		if (!value) {
			exec.envc = i;
			break;
		}

		// UNSAFE
		saved_envp[i] = kstrdup(value);
		if (!saved_envp[i]) {
			ret = -ENOMEM;
			goto free_envp;
		}
	}
	saved_envp[exec.envc] = NULL; // last NULL entry at the end
	exec.envp = (const char **)saved_envp;
	
	ret = exec_file_recur(&exec, file);

free_envp:
	for (int i = 0; saved_envp[i]; i++) {
		kfree(saved_envp[i]);
	}
	kfree(saved_envp);

free_argv:
	for (int i = 0; saved_argv[i]; i++) {
		kfree(saved_argv[i]);
	}
	kfree(saved_argv);

free_path:
	kfree(saved_path);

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

	int ret = exec_file(registers, file, path, argv, envp);
	vfs_close(file);
	return ret;
}

int exec_binfmt_register(exec_binfmt_t *binfmt) {
	binfmt->ref_count = 0;

	rwsem_acquire_write(&binfmts_lock);
	foreach (node, &binfmts) {
		exec_binfmt_t *current = container_of(node, exec_binfmt_t, node);
		if (!strcmp(current->name, binfmt->name)) {
			kwarningf("tryied to reregister binfmt '%s'\n", binfmt->name);
			rwsem_release_write(&binfmts_lock);
			return -EEXIST;
		}
	}
	list_append(&binfmts, &binfmt->node);
	rwsem_release_write(&binfmts_lock);
	return 0;
}

int exec_binfmt_unregister(exec_binfmt_t *binfmt) {
	rwsem_acquire_write(&binfmts_lock);
	if (binfmt->ref_count > 0) {
		rwsem_release_write(&binfmts_lock);
		return -EBUSY;
	}
	list_remove(&binfmts, &binfmt->node);
	rwsem_release_write(&binfmts_lock);
	return 0;
}
