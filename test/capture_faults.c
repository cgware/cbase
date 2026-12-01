#if defined(__linux__) && !defined(_GNU_SOURCE)
	#define _GNU_SOURCE
#endif

#include "cproc.h"
#include "platform.h"

#ifdef C_LINUX
	#include <dlfcn.h>
	#include <errno.h>
	#include <signal.h>
	#include <spawn.h>
	#include <stdlib.h>
	#include <string.h>
	#include <sys/wait.h>
	#include <unistd.h>

// Only the Linux test executable interposes these libc calls. Fail one call
// on the test thread, and forward all other calls to libc.
static _Thread_local enum {
	FAULT_NONE,
	FAULT_FDOPEN,
	FAULT_SPAWN,
	FAULT_WAIT_STATUS,
} fault;

static void next_function(const char *name, void *function, size_t size)
{
	void *symbol = dlsym(RTLD_NEXT, name);
	if (!symbol || size != sizeof(symbol)) {
		fprintf(stderr, "Cannot resolve libc %s\n", name);
		abort();
	}
	memcpy(function, &symbol, size);
}

FILE *fdopen(int fd, const char *mode)
{
	if (fault == FAULT_FDOPEN) {
		fault = FAULT_NONE;
		errno = ENOMEM;
		return NULL;
	}
	FILE *(*next)(int, const char *);
	next_function("fdopen", &next, sizeof(next));
	return next(fd, mode);
}

int posix_spawnp(pid_t *pid, const char *file, const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attr, char *const argv[],
		 char *const envp[])
{
	if (fault == FAULT_SPAWN) {
		fault = FAULT_NONE;
		return ENOMEM;
	}
	int (*next)(pid_t *, const char *, const posix_spawn_file_actions_t *, const posix_spawnattr_t *, char *const[], char *const[]);
	next_function("posix_spawnp", &next, sizeof(next));
	return next(pid, file, actions, attr, argv, envp);
}

pid_t waitpid(pid_t pid, int *status, int options)
{
	pid_t (*next)(pid_t, int *, int);
	next_function("waitpid", &next, sizeof(next));
	pid_t waited = next(pid, status, options);
	if (fault == FAULT_WAIT_STATUS && waited > 0 && status) {
		// Reap the real child first, then simulate the stopped status that
		// Linux can also report for a traced child.
		fault	= FAULT_NONE;
		*status = (SIGSTOP << 8) | 0x7f;
	}
	return waited;
}

static cerr_t count_callbacks(FILE *output, void *user)
{
	(void)output;
	(*(int *)user)++;
	return CERR_OK;
}

static int check_failure(cerr_t expected, int expected_callbacks)
{
	const char *args[] = {"/bin/true", NULL};
	int called	   = 0;
	int code	   = 0;
	cerr_t err	   = cproc_run_capture(args, count_callbacks, &called, &code);
	int failed	   = fault != FAULT_NONE || err != expected || code != -1 || called != expected_callbacks;
	fault		   = FAULT_NONE;
	return failed;
}

int t_capture_fdopen_failure(void)
{
	int before[2], after[2];
	if (pipe(before)) {
		return 1;
	}
	close(before[0]);
	close(before[1]);

	fault	   = FAULT_FDOPEN;
	int failed = check_failure(CERR_DESC, 0);
	// A new pipe must be able to reuse both descriptor slots.
	if (pipe(after)) {
		return 1;
	}
	failed |= before[0] != after[0] || before[1] != after[1];
	close(after[0]);
	close(after[1]);
	return failed;
}

int t_capture_spawn_nomem(void)
{
	fault = FAULT_SPAWN;
	return check_failure(CERR_MEM, 0);
}

int t_capture_unexpected_status(void)
{
	fault = FAULT_WAIT_STATUS;
	return check_failure(CERR_UNKNOWN, 1);
}
#endif
