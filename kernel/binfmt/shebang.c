#include <kernel/shebang.h>
#include <kernel/kheap.h>
#include <kernel/exec.h>
#include <kernel/vfs.h>

static int shebang_check(exec_binfmt_t *binfmt, exec_t *exec, vfs_fd_t *file) {
	(void)binfmt;
	(void)exec;
	char sig[2];
	ssize_t ret = vfs_read(file, sig, 0, sizeof(sig));
	if (ret < 0) return ret;
	if (ret < 2) return 0;
	return !memcmp(sig, "#!", 2);
}

static int shebang_exec(exec_binfmt_t *binfmt, exec_t *exec, vfs_fd_t *file) {
	(void)binfmt;
	char shebang[LINE_MAX];
	ssize_t size = vfs_read(file, shebang, 0, sizeof(shebang));
	if (size < 0) return size;
	if (size < 2) return -ENOEXEC;
	
	char *newline = memchr(shebang, '\n', size);
	if (newline) {
		*newline = '\0';
	} else if ((size_t)size >= sizeof(shebang)) {
		kwarningf("shebang line too long\n");
		return -ENOEXEC;
	} else {
		shebang[size] = '\0';
	}

	char *interpreter = shebang + 2;
	while (*interpreter == ' ' || *interpreter == '\t') interpreter++;
	
	if (!*interpreter) {
		kwarningf("no interpreter on shebang line\n");
		return -ENOEXEC;
	}
	char *interpreter_end = interpreter;
	while (*interpreter_end && *interpreter_end != ' ' && *interpreter_end != '\t') interpreter_end++;
	
	// we can have an optional argument
	char *arg = interpreter_end;
	while (*arg == ' ' || *arg == '\t') arg++;
	char *arg_end = arg;
	while (*arg_end && *arg_end != ' ' && *arg_end != '\t') arg_end++;

	*interpreter_end = '\0';
	*arg_end = '\0';

	int argc = exec->argc > 0 ? exec->argc + 1 : 2;
	if (*arg) argc++;
	const char **argv = kmalloc(sizeof(char *) * (argc + 1));
	if (!argv) return -ENOMEM;

	// setup new args but replace argv[0] by the path
	size_t index = 0;
	argv[index++] = interpreter;
	if (*arg) argv[index++] = arg;
	argv[index++] = exec->path;
	if (exec->argc > 1) {
		memcpy(&argv[index], &exec->argv[1], sizeof(char*) * (exec->argc - 1));
		index += exec->argc - 1;
	}
	argv[index] = NULL;

	int ret = exec_recur_argv(exec, interpreter, argv, argc);

	kfree(argv);
	return ret;
}

static exec_binfmt_t shebang_binfmt = {
	.name = "shebang",
	.priority = 1,
	.check = shebang_check,
	.exec = shebang_exec,
};

void init_shebang(void) {
	exec_binfmt_register(&shebang_binfmt);
}
