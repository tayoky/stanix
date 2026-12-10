#ifndef KERNEL_EXEC_H
#define KERNEL_EXEC_H

#include <kernel/list.h>
#include <kernel/arch.h>
#include <kernel/vfs.h>

typedef struct exec exec_t;
typedef struct exec_binfmt exec_binfmt_t;

struct exec {
	registers_t *registers;
	vfs_fd_t *file; // the original file
	int argc;
	int envc;
	const char **argv;
	const char **envp;
	const char *path;
	size_t depth;
	int committed;
};

struct exec_binfmt {
	list_node_t node;
	size_t ref_count;
	const char *name;
	int priority;
	int (*check)(exec_binfmt_t *binfmt, exec_t *exec, vfs_fd_t *file);
	int (*exec)(exec_binfmt_t *binfmt, exec_t *exec, vfs_fd_t *file);
};

/**
 * @brief once this function is called, the process as commited to the exec and any exec error will cause a SIGBUS
 * @param exec the exec context
 */
void exec_commit(exec_t *exec);
void exec_prepare_registers(exec_t *exec, void *sp, void *entry);
int exec_file_recur(exec_t *exec, vfs_fd_t *file);
int exec_file_recur_argv(exec_t *exec, vfs_fd_t *file, const char *path, const char **argv, int argc);
int exec_recur_argv(exec_t *exec, const char *path, const char **argv, int argc);
int exec_file(registers_t *registers, vfs_fd_t *file, const char *path, const char **argv, const char **envp);
int exec(registers_t *registers, const char *path, const char **argv, const char **envp);
int exec_binfmt_register(exec_binfmt_t *binfmt);
int exec_binfmt_unregister(exec_binfmt_t *binfmt);

#endif
