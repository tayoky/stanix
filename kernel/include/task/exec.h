#ifndef KERNEL_EXEC_H
#define KERNEL_EXEC_H

#include <kernel/arch.h>
#include <kernel/vfs.h>

typedef struct exec {
	registers_t *registers;
	vfs_fd_t *file; // the original file
	int argc;
	int envc;
	char **argv;
	char **envp;
	size_t depth;
	int committed;
} exec_t;

/**
 * @brief once this function is called, the process as commited to the exec and any exec error will cause a SIGBUS
 * @param exec the exec context
 */
void exec_commit(exec_t *exec);
void exec_prepare_registers(exec_t *exec, void *sp, void *entry);
int exec_file(registers_t *registers, vfs_fd_t *file, const char **argv, const char **envp);
int exec(registers_t *registers, const char *path, const char **argv, const char **envp);

#endif
