#if defined(__linux__) && !defined(_GNU_SOURCE)
	#define _GNU_SOURCE
#endif

#include "cerr.h"
#include "cfs.h"
#include "cproc.h"
#include "csock.h"
#include "cspinlock.h"
#include "cterm.h"
#include "ctime.h"
#include "dst.h"
#include "mem_stats.h"
#include "platform.h"
#include "print.h"
#include "type.h"
#include "wdst.h"
#include "wprint.h"

#include <inttypes.h>
#include <time.h>
#include <wchar.h>
#ifdef C_LINUX
	#include <fcntl.h>
	#include <signal.h>
	#include <stdlib.h>
	#include <sys/resource.h>
	#include <unistd.h>
#else
	#include <fcntl.h>
	#include <io.h>
	#include <windows.h>
#endif

#define EXPECT(_act, _exp)                                                                                                                 \
	do {                                                                                                                               \
		uintptr_t _actual = (uintptr_t)(_act);                                                                                     \
		uintptr_t _expect = (uintptr_t)(_exp);                                                                                     \
		if (_actual != _expect) {                                                                                                  \
			printf("\033[31m%s:%d: %" PRIXPTR " != %" PRIXPTR "\033[0m\n", __FILE__, __LINE__, _actual, _expect);              \
			ret = 1;                                                                                                           \
		}                                                                                                                          \
	} while (0)

#define TEST_DIR  "t_cfs_tmp"
#define TEST_FILE "t_cfs_file.txt"

static size_t cstrlen(const char *cstr)
{
	size_t len = 0;
	while (*cstr++) {
		len++;
	}
	return len;
}

static int cstreq(const char *a, const char *b)
{
	if (!a || !b) {
		return a == b;
	}
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return *a == *b;
}

static void t_alarm(int sig)
{
	(void)sig;
}

static int t_set_alarm(u32 ms)
{
	if (cproc_setalarm(t_alarm)) {
		return 1;
	}
	return c_timer(ms);
}

static int t_fill_socket(void *sock)
{
	int flags;
	if (csock_get_flags(sock, &flags) != CERR_OK || csock_set_flags(sock, flags | 04000) != CERR_OK) {
		return 1;
	}

	u8 buf[4096] = {0};
	for (;;) {
		cerr_t err = csock_write(sock, buf, sizeof(buf), NULL);
		if (err == CERR_OK) {
			continue;
		}
		if (err == CERR_AGAIN) {
			break;
		}
		if (err != CERR_INTERRUPT) {
			csock_set_flags(sock, flags);
			return 1;
		}
	}

	if (csock_set_flags(sock, flags) != CERR_OK) {
		return 1;
	}

	return 0;
}

static int t_mem_stats()
{
	int ret = 0;

	const mem_stats_t *stats;
	mem_stats_t tmp = {0};

	stats = mem_stats_get();

	mem_stats_set(NULL);
	mem_stats_alloc(1);
	EXPECT(tmp.mem, 0);
	mem_stats_realloc(1, 2);
	EXPECT(tmp.mem, 0);
	mem_stats_free(2);
	EXPECT(tmp.mem, 0);

	EXPECT(mem_stats_set(&tmp) == stats, 1);
	mem_stats_alloc(1);
	EXPECT(tmp.mem, 1);
	mem_stats_realloc(1, 2);
	EXPECT(tmp.mem, 2);
	mem_stats_free(2);
	EXPECT(tmp.mem, 0);

	mem_stats_set((mem_stats_t *)stats);

	return ret;
}

static int t_mem_stats_scope_enter(void)
{
	mem_stats_t parent = {0};
	mem_stats_scope_t outer, paused;
	mem_stats_scope_enter(&outer, &parent);
	mem_stats_alloc(3);

	mem_stats_scope_enter(&paused, NULL);
	mem_stats_alloc(5);
	int ret = mem_stats_get() != NULL || parent.mem != 3 || parent.allocs != 1;

	mem_stats_scope_leave(&paused);
	mem_stats_scope_leave(&outer);
	return ret;
}

static int t_mem_stats_scope_leave(void)
{
	mem_stats_t base = {0}, parent = {0}, child = {0};
	const mem_stats_t *previous = mem_stats_set(&base);
	mem_stats_scope_t outer, inner;
	mem_stats_scope_enter(&outer, &parent);
	mem_stats_scope_enter(&inner, &child);
	mem_stats_alloc(2);

	mem_stats_scope_leave(&inner);
	int ret = mem_stats_get() != &parent;
	mem_stats_alloc(3);

	mem_stats_scope_leave(&outer);
	ret |= mem_stats_get() != &base;
	mem_stats_alloc(5);
	ret |= child.mem != 2 || parent.mem != 3 || base.mem != 5;

	mem_stats_set((mem_stats_t *)previous);
	return ret;
}

static int t_mem_stats_set_scoped(void)
{
	const mem_stats_t *previous = mem_stats_get();
	mem_stats_t original = {0}, replacement = {0};
	mem_stats_scope_t scope;
	mem_stats_scope_enter(&scope, &original);
	mem_stats_alloc(2);

	int ret = mem_stats_set(&replacement) != &original;
	mem_stats_alloc(3);
	ret |= original.mem != 2 || replacement.mem != 3;

	mem_stats_scope_leave(&scope);
	return ret || mem_stats_get() != previous;
}

static int t_cerr()
{
	int ret = 0;

	cerr_str(CERR_UNKNOWN + 1);

	return ret;
}

static int t_cproc()
{
	int ret		   = 0;
	char hostname[256] = {0};
	const char *env	   = "CBASE_TEST_ENV_8B1E0D7243D44783";
	const char *system_ok;
	const char *system_fail;
	const char *lib_name;
	const char *sym_name;
	int alarm_ret;
	void *lib  = NULL;
	void *main = NULL;
	void *sym  = NULL;

#ifdef C_WIN
	system_ok   = "cmd /c exit 0";
	system_fail = "cmd /c exit 1";
	lib_name    = "kernel32.dll";
	sym_name    = "GetCurrentProcessId";
	alarm_ret   = 1;
#else
	system_ok   = "true";
	system_fail = "false";
	lib_name    = "libc.so.6";
	sym_name    = "getpid";
	alarm_ret   = 0;
#endif

	EXPECT(cproc_system(system_ok), 0);
	EXPECT(cproc_system(system_fail), 1);
	EXPECT(cproc_getpid() > 0, 1);
	EXPECT(cproc_gethostname(hostname, sizeof(hostname)), 0);
	EXPECT(cstrlen(hostname) > 0, 1);
	EXPECT(cproc_setalarm(t_alarm), alarm_ret);
	EXPECT(cproc_getenv("CBASE_TEST_ENV_DOES_NOT_EXIST_8B1E0D7243D44783"), NULL);
	EXPECT(cproc_dlopen(lib_name, NULL), 1);
	EXPECT(cproc_dlmain(NULL), 1);
	EXPECT(cproc_dlmain(&main), 0);
	EXPECT(main != NULL, 1);
	EXPECT(cproc_dlopen(lib_name, &lib), 0);
	EXPECT(lib != NULL, 1);
	EXPECT(cproc_dlsym(NULL, sym_name, &sym), 1);
	EXPECT(cproc_dlsym(lib, sym_name, NULL), 1);
	EXPECT(cproc_dlsym(lib, "CBASE_TEST_SYMBOL_DOES_NOT_EXIST_8B1E0D7243D44783", &sym), 1);
	EXPECT(sym, NULL);
	EXPECT(cproc_dlsym(lib, sym_name, &sym), 0);
	EXPECT(sym != NULL, 1);
	EXPECT(cproc_dlclose(NULL), 1);
	EXPECT(cproc_dlclose(lib), 0);

	EXPECT(cproc_unsetenv(env), 0);
	EXPECT(cproc_getenv(env), NULL);
	EXPECT(cproc_setenv(env, "one", 0), 0);
	EXPECT(cstreq(cproc_getenv(env), "one"), 1);
	EXPECT(cproc_setenv(env, "two", 0), 0);
	EXPECT(cstreq(cproc_getenv(env), "one"), 1);
	EXPECT(cproc_setenv(env, "two", 1), 0);
	EXPECT(cstreq(cproc_getenv(env), "two"), 1);
	EXPECT(cproc_unsetenv(env), 0);
	EXPECT(cproc_getenv(env), NULL);

	return ret;
}

static cerr_t t_capture_output(FILE *output, void *user)
{
	char buf[256];
	size_t n = fread(buf, 1, sizeof(buf) - 1, output);
	buf[n]	 = '\0';
	return !ferror(output) && cstreq(buf, user) ? CERR_OK : CERR_STATE;
}

static int t_output_owner(const char *self)
{
	cproc_output_share_t *share = NULL;
	char token[CPROC_OUTPUT_TOKEN_SIZE];
	if (cproc_output_share(&share, token, sizeof(token))) {
		return 1;
	}
	int code;
	const char *missing[] = {self, "--output-launch", token, "cbase-no-such-program-8B1E0D7243D44783", NULL};
	cerr_t err	      = cproc_run_capture(missing, t_capture_output, "", &code);
	int failed	      = err || code != 127;
#ifdef C_LINUX
	const char *closed[] = {self, "--output-closed", token, "cbase-no-such-program-8B1E0D7243D44783", NULL};
	err		     = cproc_run_capture(closed, t_capture_output, "", &code);
	failed |= err || code != 127;
#endif
	const char *launcher[] = {self, "--output-launch", token, self, "--capture-args", "two words", NULL};
	err		       = cproc_run_capture(launcher, t_capture_output, "", &code);
	cproc_output_unshare(share);
	return failed || err ? 1 : code;
}

static int t_cproc_shared_output(void)
{
	int ret = 0, code;
	char path[32768], short_buf[1];
	EXPECT(cproc_executable_path(NULL, sizeof(path)), CERR_VAL);
	EXPECT(cproc_executable_path(path, 0), CERR_VAL);
	EXPECT(cproc_executable_path(short_buf, sizeof(short_buf)) != CERR_OK, 1);
	EXPECT(cproc_executable_path(path, sizeof(path)), CERR_OK);
	if (ret) {
		return ret;
	}

	const char *owner[] = {path, "--output-owner", NULL};
	EXPECT(cproc_run_capture(owner, t_capture_output, "out\nerr\032\n<two words>\n", &code), CERR_OK);
	EXPECT(code, 23);

	cproc_output_share_t *share = NULL;
	EXPECT(cproc_output_share(NULL, short_buf, sizeof(short_buf)), CERR_VAL);
	EXPECT(cproc_output_share(&share, NULL, 0), CERR_VAL);
	EXPECT(cproc_output_share(&share, short_buf, sizeof(short_buf)) != CERR_OK, 1);
	EXPECT(share == NULL, 1);
	cproc_output_unshare(NULL);
	EXPECT(cproc_exec_shared(NULL, owner, &code), CERR_VAL);
	EXPECT(cproc_exec_shared("", owner, &code), CERR_VAL);
	EXPECT(cproc_exec_shared("", NULL, &code), CERR_VAL);
	EXPECT(cproc_exec_shared("", owner, NULL), CERR_VAL);
	EXPECT(code, -1);
	return ret;
}

#ifdef C_LINUX
static int t_output_fd_limit(const char *token, rlim_t slots, cerr_t expected)
{
	struct rlimit saved;
	if (getrlimit(RLIMIT_NOFILE, &saved)) {
		return 1;
	}
	struct rlimit limit = saved;
	limit.rlim_cur	    = slots;
	if (setrlimit(RLIMIT_NOFILE, &limit)) {
		return 1;
	}
	int code;
	const char *args[] = {"/bin/false", NULL};
	cerr_t err	   = cproc_exec_shared(token, args, &code);
	int failed	   = err != expected || code != -1;
	// All slots must be reusable, including any partially received rights.
	for (int i = 0; i < (int)slots; i++) {
		int fd = open("/dev/null", O_RDONLY);
		failed |= fd != i;
	}
	for (int i = 0; i < (int)slots; i++) {
		close(i);
	}
	return setrlimit(RLIMIT_NOFILE, &saved) || failed;
}

static int t_output_nomem(void)
{
	char token[CPROC_OUTPUT_TOKEN_SIZE];
	cproc_output_share_t *share = NULL;
	struct rlimit saved;
	if (getrlimit(RLIMIT_AS, &saved)) {
		return 1;
	}
	// Prevent heap growth in this subprocess, then drain any mapped heap.
	struct rlimit limit = saved;
	limit.rlim_cur	    = 0;
	if (setrlimit(RLIMIT_AS, &limit)) {
		return 1;
	}
	void **blocks = NULL;
	for (size_t size = 256; size >= sizeof(void *); size /= 2) {
		void **block;
		while ((block = calloc(1, size))) {
			*block = blocks;
			blocks = block;
		}
	}
	cerr_t err = cproc_output_share(&share, token, sizeof(token));
	int failed = err != CERR_MEM || share != NULL;
	cproc_output_unshare(share);
	while (blocks) {
		void **next = *blocks;
		free(blocks);
		blocks = next;
	}
	return setrlimit(RLIMIT_AS, &saved) || failed;
}

static int t_output_listener_limit(void)
{
	char token[CPROC_OUTPUT_TOKEN_SIZE];
	cproc_output_share_t *share = NULL;
	struct rlimit saved;
	if (getrlimit(RLIMIT_NOFILE, &saved)) {
		return 1;
	}
	// Leave room for the two stream copies but no listening socket.
	int fds[2];
	if (dup2(STDOUT_FILENO, STDIN_FILENO) < 0 || pipe(fds)) {
		return 1;
	}
	struct rlimit limit = saved;
	limit.rlim_cur	    = (rlim_t)fds[1] + 1;
	close(fds[0]);
	close(fds[1]);
	if (setrlimit(RLIMIT_NOFILE, &limit)) {
		return 1;
	}
	cerr_t err = cproc_output_share(&share, token, sizeof(token));
	int failed = err != CERR_DESC || share != NULL;
	cproc_output_unshare(share);
	if (pipe(fds)) {
		failed = 1;
	} else {
		close(fds[0]);
		close(fds[1]);
	}
	return setrlimit(RLIMIT_NOFILE, &saved) || failed;
}
#endif

static cerr_t t_capture_stop(FILE *output, void *user)
{
	(void)output;
	(void)user;
	return CERR_STATE;
}

static int t_cproc_capture(const char *self)
{
	int ret = 0;
	int code;
	const char *args[] = {self, "--capture-args", "", "two words", "a\\\"b", "C:\\trailing slash\\", "$x & (y);", NULL};
	char expected[]	   = "out\nerr\032\n<>\n<two words>\n<a\\\"b>\n<C:\\trailing slash\\>\n<$x & (y);>\n";
	EXPECT(cproc_run_capture(args, t_capture_output, expected, &code), CERR_OK);
	EXPECT(code, 23);

	const char *large[] = {self, "--capture-large", NULL};
	EXPECT(cproc_run_capture(large, t_capture_stop, NULL, &code), CERR_STATE);
	EXPECT(code, 0);

	const char *missing[] = {"cbase-no-such-program-8B1E0D7243D44783", NULL};
	EXPECT(cproc_run_capture(missing, t_capture_stop, NULL, &code), CERR_NOT_FOUND);
	EXPECT(code, -1);
	EXPECT(cproc_run_capture(NULL, t_capture_stop, NULL, &code), CERR_VAL);
	EXPECT(cproc_run_capture(args, NULL, NULL, &code), CERR_VAL);
	EXPECT(cproc_run_capture(args, t_capture_stop, NULL, NULL), CERR_VAL);
	return ret;
}

#ifdef C_LINUX
int t_capture_fdopen_failure(void);
int t_capture_spawn_nomem(void);
int t_capture_unexpected_status(void);
int t_output_peer_failures(const char *self);
int t_output_thread_failure(void);

static int t_output_owner_limits(const char *self)
{
	int ret		     = 0, code;
	const char *closed[] = {self, "--output-muted", NULL};
	EXPECT(cproc_run_capture(closed, t_capture_output, "", &code), CERR_OK);
	EXPECT(code, 23);
	const char *setup[] = {self, "--output-setup-limits", NULL};
	EXPECT(cproc_run_capture(setup, t_capture_output, "", &code), CERR_OK);
	EXPECT(code, 0);

	char token[CPROC_OUTPUT_TOKEN_SIZE];
	cproc_output_share_t *share = NULL;
	if (cproc_output_share(&share, token, sizeof(token))) {
		return 1;
	}
	const char *limited[] = {self, "--output-fd-limits", token, NULL};
	EXPECT(cproc_run_capture(limited, t_capture_output, "", &code), CERR_OK);
	EXPECT(code, 0);
	cproc_output_unshare(share);
	return ret;
}

static int t_capture_spawn_errors()
{
	int ret = 0;
	int code;
	const char *directory[] = {"/", NULL};
	EXPECT(cproc_run_capture(directory, t_capture_stop, NULL, &code), CERR_UNKNOWN);
	EXPECT(code, -1);

	const char *signaled[] = {"/bin/sh", "-c", "kill -KILL $$", NULL};
	EXPECT(cproc_run_capture(signaled, t_capture_output, "", &code), CERR_OK);
	EXPECT(code, 128 + SIGKILL);
	return ret;
}

static int t_capture_no_descriptors()
{
	struct rlimit saved;
	if (getrlimit(RLIMIT_NOFILE, &saved)) {
		return 1;
	}
	struct rlimit limit = saved;
	limit.rlim_cur	    = 0;
	if (setrlimit(RLIMIT_NOFILE, &limit)) {
		return 1;
	}
	const char *args[] = {"/bin/true", NULL};
	int code;
	cerr_t err = cproc_run_capture(args, t_capture_output, "", &code);
	char token[CPROC_OUTPUT_TOKEN_SIZE];
	cproc_output_share_t *share = NULL;
	cerr_t share_err	    = cproc_output_share(&share, token, sizeof(token));
	cerr_t launch_err	    = cproc_exec_shared("unavailable", args, &code);
	int ret			    = 0;
	EXPECT(setrlimit(RLIMIT_NOFILE, &saved), 0);
	EXPECT(share_err, CERR_DESC);
	EXPECT(share == NULL, 1);
	EXPECT(launch_err, CERR_DESC);
	EXPECT(err, CERR_DESC);
	EXPECT(code, -1);
	return ret;
}

static int t_capture_no_wait_status()
{
	struct sigaction saved;
	struct sigaction ignore = {.sa_handler = SIG_IGN};
	sigemptyset(&ignore.sa_mask);
	if (sigaction(SIGCHLD, &ignore, &saved)) {
		return 1;
	}
	const char *args[] = {"/bin/true", NULL};
	int code;
	cerr_t err = cproc_run_capture(args, t_capture_output, "", &code);
	int ret	   = 0;
	EXPECT(sigaction(SIGCHLD, &saved, NULL), 0);
	EXPECT(err, CERR_UNKNOWN);
	EXPECT(code, -1);
	return ret;
}

static cerr_t t_capture_stream_error(FILE *output, void *user)
{
	(void)user;
	// A write to the read-only pipe sets its stdio error indicator.
	return fputc('x', output) == EOF && ferror(output) ? CERR_OK : CERR_STATE;
}

static int t_capture_read_error()
{
	int ret = 0;
	int code;
	const char *args[] = {"/bin/true", NULL};
	EXPECT(cproc_run_capture(args, t_capture_stream_error, NULL, &code), CERR_DESC);
	EXPECT(code, 0);
	return ret;
}
#endif

static int t_cfs_open_private()
{
	int ret	    = 0;
	void *file  = NULL;
	void *other = NULL;
	EXPECT(cfs_open_private(TEST_FILE, NULL, &file), CERR_VAL);
	EXPECT(cfs_open_private(TEST_FILE, "w+bxN", &file), CERR_VAL);
	EXPECT(cfs_open_private(TEST_FILE, "w+x", &file), CERR_OK);
	if (!file) {
		return 1;
	}
#ifdef C_WIN
	DWORD flags = 0;
	EXPECT(GetHandleInformation((HANDLE)_get_osfhandle(_fileno(file)), &flags), 1);
	EXPECT(flags & HANDLE_FLAG_INHERIT, 0);
#else
	int flags   = fcntl(fileno(file), F_GETFD);
	EXPECT(flags >= 0 && (flags & FD_CLOEXEC), 1);
#endif
	EXPECT(cfs_write(file, "a", 1), CERR_OK);
	EXPECT(cfs_open_private(TEST_FILE, "w+x", &other), CERR_EXIST);
	EXPECT(cfs_close(file), CERR_OK);
	EXPECT(cfs_open_private(TEST_FILE, "r", &file), CERR_OK);
	char ch = 0;
	EXPECT(cfs_read(file, &ch, 1), CERR_OK);
	EXPECT(ch, 'a');
	EXPECT(cfs_close(file), CERR_OK);
	EXPECT(cfs_rmfile(TEST_FILE), CERR_OK);
	return ret;
}

static int t_cfs_stream()
{
	int ret	   = 0;
	FILE *file = tmpfile();
	if (!file) {
		return 1;
	}

	fpos_t start;
	EXPECT(cfs_getpos(NULL, &start), CERR_VAL);
	EXPECT(cfs_getpos(file, NULL), CERR_VAL);
	EXPECT(cfs_getpos(file, &start), CERR_OK);
	EXPECT(cfs_setpos(file, NULL), CERR_VAL);
	EXPECT(cfs_flush(NULL), CERR_VAL);
	EXPECT(cfs_seek_end(NULL), CERR_VAL);

	EXPECT(dputs(DST_FILE(file), STRV("abc")), 3);
	EXPECT(dputf(DST_FILE(file), "%d", 42), 2);
	EXPECT(dputf(DST_FILE(NULL), "%d", 1), 0);
	EXPECT(dputs(DST_FILE(NULL), STRV("a")), 0);
	EXPECT(cfs_flush(file), CERR_OK);
	EXPECT(cfs_setpos(file, &start), CERR_OK);
	EXPECT(cfs_write(file, "x", 1), CERR_OK);
	EXPECT(cfs_seek_end(file), CERR_OK);
	EXPECT(cfs_write(file, "!", 1), CERR_OK);
	EXPECT(cfs_setpos(file, &start), CERR_OK);
	char buf[7] = {0};
	EXPECT(cfs_read(file, buf, 6), CERR_OK);
	EXPECT(cstreq(buf, "xbc42!"), 1);
	EXPECT(cfs_close(file), CERR_OK);
	return ret;
}

static int t_cfs()
{
	int ret = 0;

	void *file;
	size_t size;
	char buf[256] = {0};

	EXPECT(cfs_rmdir(NULL), CERR_VAL);
	EXPECT(cfs_rmdir(""), CERR_NOT_FOUND);
	EXPECT(cfs_rmdir(TEST_DIR), CERR_NOT_FOUND);
	EXPECT(cfs_rmdir(TEST_DIR "/" TEST_DIR), CERR_NOT_FOUND);

	EXPECT(cfs_rmfile(NULL), CERR_VAL);
	EXPECT(cfs_rmfile(""), CERR_NOT_FOUND);
	EXPECT(cfs_rmfile(TEST_FILE), CERR_NOT_FOUND);
	EXPECT(cfs_rmfile(TEST_DIR "/" TEST_FILE), CERR_NOT_FOUND);

	EXPECT(cfs_open(NULL, "r", &file), CERR_VAL);
	EXPECT(cfs_open("", "r", &file), CERR_NOT_FOUND);
	EXPECT(cfs_open(TEST_DIR "/" TEST_FILE, NULL, &file), CERR_VAL);
	EXPECT(cfs_open(TEST_DIR "/" TEST_FILE, "f", &file), CERR_VAL);
	EXPECT(cfs_open(TEST_DIR "/" TEST_FILE, "r", NULL), CERR_VAL);
	EXPECT(cfs_open(TEST_FILE, "r", &file), CERR_NOT_FOUND);
	EXPECT(cfs_open(TEST_DIR "/" TEST_FILE, "r", &file), CERR_NOT_FOUND);

	EXPECT(cfs_isdir(NULL), 0);
	EXPECT(cfs_isdir(""), 0);
	EXPECT(cfs_isdir(TEST_DIR "/" TEST_DIR), 0);
	EXPECT(cfs_isdir(TEST_DIR), 0);

	EXPECT(cfs_mkfile(NULL), CERR_VAL);
	EXPECT(cfs_mkfile(""), CERR_NOT_FOUND);
	EXPECT(cfs_mkfile(TEST_DIR "/" TEST_FILE), CERR_NOT_FOUND);

	EXPECT(cfs_mkdir(NULL), CERR_VAL);
	EXPECT(cfs_mkdir(""), CERR_NOT_FOUND);
	EXPECT(cfs_mkdir(TEST_DIR "/" TEST_DIR), CERR_NOT_FOUND);
	EXPECT(cfs_mkdir(TEST_DIR), CERR_OK);
	EXPECT(cfs_mkdir(TEST_DIR), CERR_EXIST);
	EXPECT(cfs_isdir(TEST_DIR), 1);

	EXPECT(cfs_open(TEST_DIR, "r", &file), CERR_TYPE);
	EXPECT(cfs_open(TEST_DIR, "w", &file), CERR_TYPE);

	EXPECT(cfs_isfile(NULL), 0);
	EXPECT(cfs_isfile(""), 0);
	EXPECT(cfs_isfile(TEST_DIR), 0);
	EXPECT(cfs_isfile(TEST_DIR "/" TEST_FILE), 0);
	EXPECT(cfs_mkfile(TEST_DIR), CERR_TYPE);
	EXPECT(cfs_mkfile(TEST_DIR "/" TEST_FILE), CERR_OK);
	EXPECT(cfs_mkfile(TEST_DIR "/" TEST_FILE), CERR_EXIST);
	EXPECT(cfs_isfile(TEST_DIR "/" TEST_FILE), 1);

	EXPECT(cfs_mkdir(TEST_DIR "/" TEST_FILE "/" TEST_DIR), CERR_NOT_FOUND);
	EXPECT(cfs_mkfile(TEST_DIR "/" TEST_FILE "/" TEST_FILE), CERR_NOT_FOUND);

	EXPECT(cfs_open(TEST_DIR "/" TEST_FILE "/" TEST_DIR, "w", &file), CERR_NOT_FOUND);
	EXPECT(cfs_open(TEST_DIR "/" TEST_FILE, "w", &file), CERR_OK);
	EXPECT(cfs_read(file, buf, 1), CERR_DESC);
	EXPECT(cfs_write(NULL, "a", 1), CERR_VAL);
	EXPECT(cfs_write(file, NULL, 1), CERR_VAL);
	EXPECT(cfs_write(file, "a", 1), CERR_OK);

	EXPECT(cfs_close(NULL), CERR_VAL);
	EXPECT(cfs_close(file), CERR_OK);

	EXPECT(cfs_open(TEST_DIR "/" TEST_FILE, "r", &file), CERR_OK);

	EXPECT(cfs_du(NULL, &size), CERR_VAL);
	EXPECT(cfs_du(file, NULL), CERR_VAL);
	EXPECT(cfs_du(file, &size), CERR_OK);
	EXPECT(size, 1);

	EXPECT(cfs_write(file, "a", 1), CERR_DESC);
	EXPECT(cfs_read(NULL, buf, 1), CERR_VAL);
	EXPECT(cfs_read(file, NULL, 1), CERR_VAL);
	EXPECT(cfs_read(file, buf, 0), CERR_OK);
	EXPECT(cfs_read(file, buf, 1), CERR_OK);
	EXPECT(buf[0], 'a');

	EXPECT(cfs_close(file), CERR_OK);

	EXPECT(cfs_rmdir(TEST_DIR), CERR_NOT_EMPTY);
	EXPECT(cfs_rmdir(TEST_DIR "/" TEST_FILE), CERR_NOT_FOUND);
	EXPECT(cfs_rmfile(TEST_DIR "/" TEST_FILE), CERR_OK);
	EXPECT(cfs_rmfile(TEST_DIR), CERR_NOT_FOUND);
	EXPECT(cfs_rmdir(TEST_DIR), CERR_OK);

	EXPECT(cfs_getcwd(NULL, 1), CERR_VAL);
	EXPECT(cfs_getcwd(buf, 0), CERR_VAL);
	EXPECT(cfs_getcwd(buf, 1), CERR_MEM);
	EXPECT(cfs_getcwd(buf, sizeof(buf)), CERR_OK);
#ifdef C_WIN
	EXPECT(cfs_unlink(TEST_FILE), CERR_UNSUPPORTED);
#endif

	return ret;
}

static int t_cfs_path_root_len(void)
{
	int ret = 0;

	EXPECT(cfs_path_root_len(STRV_NULL), 0);
	EXPECT(cfs_path_root_len(STRV("")), 0);
	EXPECT(cfs_path_root_len(STRV("pkg/lib")), 0);
	EXPECT(cfs_path_root_len(STRV("/pkg")), 1);
	EXPECT(cfs_path_root_len(STRV("C:/pkg")), 3);
	EXPECT(cfs_path_root_len(STRV("z:\\pkg")), 3);
	EXPECT(cfs_path_root_len(STRV("C:pkg")), 0);
	EXPECT(cfs_path_root_len(STRV("1:/pkg")), 0);
#ifdef C_WIN
	EXPECT(cfs_path_root_len(STRV("\\\\host\\share")), sizeof("\\\\host\\share") - 1);
#endif

	return ret;
}

static int t_cfs_path_resolve(void)
{
	int ret = 0;
	char out[C_MAX_PATH];

	EXPECT(cfs_path_resolve(STRV_NULL, STRV("child"), out, sizeof(out)), CERR_VAL);
	EXPECT(cfs_path_resolve(STRV_NULL, STRV("/dir/../file"), out, sizeof(out)), CERR_OK);
	EXPECT(cstreq(out, C_PATH_SEP "file"), 1);

	return ret;
}

static int t_cfs_resolve(void)
{
	int ret = 0;
	char out[C_MAX_PATH], cwd[C_MAX_PATH];

	EXPECT(cfs_resolve(STRV_NULL, STRV("."), NULL, sizeof(out)), CERR_VAL);
	EXPECT(cfs_resolve(STRV_NULL, STRV("."), out, 0), CERR_VAL);
	EXPECT(cfs_resolve(STRVN(NULL, 1), STRV("."), out, sizeof(out)), CERR_VAL);
	EXPECT(cfs_resolve(STRV_NULL, STRVN(NULL, 1), out, sizeof(out)), CERR_VAL);
	EXPECT(cfs_resolve(STRV("relative"), STRV("child"), out, sizeof(out)), CERR_VAL);
	EXPECT(cfs_resolve(STRV_NULL, STRV("."), out, 1), CERR_MEM);
	EXPECT(cfs_getcwd(cwd, sizeof(cwd)), CERR_OK);
	EXPECT(cfs_resolve(STRV_NULL, STRV("."), out, sizeof(out)), CERR_OK);
	EXPECT(cstreq(out, cwd), 1);

	EXPECT(cfs_resolve(STRV("/work/lib/./pkg/.."), STRV("../inc//api"), out, sizeof(out)), CERR_OK);
	EXPECT(cstreq(out, C_PATH_SEP "work" C_PATH_SEP "inc" C_PATH_SEP "api"), 1);
	EXPECT(cfs_resolve(STRV("/ignored"), STRV("C:/a/../../b"), out, sizeof(out)), CERR_OK);
	EXPECT(cstreq(out, "C:" C_PATH_SEP "b"), 1);
	EXPECT(cfs_resolve(STRV("/x"), STRV("../../"), out, sizeof(out)), CERR_OK);
	EXPECT(cstreq(out, C_PATH_SEP), 1);

	EXPECT(cfs_resolve(STRV("/"), STRV_NULL, out, 1), CERR_MEM);
	EXPECT(cfs_resolve(STRV("/abc"), STRV_NULL, out, 4), CERR_MEM);
	EXPECT(cfs_resolve(STRV("/a"), STRV("b"), out, 4), CERR_MEM);
	EXPECT(cfs_resolve(STRV("/a"), STRV("b"), out, 5), CERR_OK);
	EXPECT(cstreq(out, C_PATH_SEP "a" C_PATH_SEP "b"), 1);
#ifdef C_WIN
	EXPECT(cfs_resolve(STRV_NULL, STRV("//host/share/dir/../.."), out, sizeof(out)), CERR_OK);
	EXPECT(cstreq(out, "\\\\host\\share"), 1);
	EXPECT(cfs_resolve(STRV("//host/share"), STRV("dir/../../file"), out, sizeof(out)), CERR_OK);
	EXPECT(cstreq(out, "\\\\host\\share\\file"), 1);
	EXPECT(cfs_resolve(STRV_NULL, STRV("//host/share/dir/../../../file"), out, sizeof(out)), CERR_OK);
	EXPECT(cstreq(out, "\\\\host\\share\\file"), 1);
#endif
	return ret;
}

#ifdef C_LINUX
static int t_cfs_write_failure()
{
	int ret	   = 0;
	void *file = NULL;
	char buffer[256];

	EXPECT(cfs_open("/dev/full", "wb", &file), CERR_OK);
	if (!file) {
		return 1;
	}
	EXPECT(setvbuf(file, buffer, _IOFBF, sizeof(buffer)), 0);
	EXPECT(fputc('x', file), 'x');
	EXPECT(cfs_flush(file), CERR_UNKNOWN);
	EXPECT(cfs_flush(file), CERR_UNKNOWN);
	EXPECT(fputc('y', file), 'y');
	EXPECT(cfs_close(file), CERR_UNKNOWN);
	return ret;
}

static int t_cfs_nonseekable()
{
	int ret = 0;
	int fds[2];
	EXPECT(pipe(fds), 0);
	char path[64];
	snprintf(path, sizeof(path), "/proc/self/fd/%d", fds[0]);
	void *file;
	EXPECT(cfs_open(path, "rb", &file), CERR_OK);
	size_t size = 0;
	EXPECT(cfs_du(file, &size), CERR_DESC);
	EXPECT(cfs_close(file), CERR_OK);
	close(fds[0]);
	close(fds[1]);
	return ret;
}

static int t_cfs_seek(void *cookie, off64_t *offset, int whence)
{
	(void)cookie;
	if (whence == SEEK_SET) {
		return -1;
	}
	*offset = 0;
	return 0;
}

static int t_cfs_seek_reset_failure()
{
	int ret			 = 0;
	cookie_io_functions_t io = {.seek = t_cfs_seek};
	FILE *file		 = fopencookie(NULL, "r", io);
	if (file == NULL) {
		return 1;
	}
	size_t size = 0;
	EXPECT(cfs_du(file, &size), CERR_DESC);
	fclose(file);
	return ret;
}
#endif

static int t_cfs_ls()
{
	int ret = 0;

	char buf[256] = {0};
	void *it;

	EXPECT(cfs_lsdir_begin(NULL, &it, buf, sizeof(buf)), CERR_VAL);
	EXPECT(cfs_lsdir_begin("", &it, buf, sizeof(buf)), CERR_NOT_FOUND);
	EXPECT(cfs_lsdir_begin(TEST_DIR, NULL, buf, sizeof(buf)), CERR_VAL);
	EXPECT(cfs_lsdir_begin(TEST_DIR, &it, NULL, sizeof(buf)), CERR_VAL);
	EXPECT(cfs_lsdir_begin(TEST_DIR, &it, buf, sizeof(buf)), CERR_NOT_FOUND);
	EXPECT(cfs_lsdir_begin(TEST_DIR "/" TEST_DIR, &it, buf, sizeof(buf)), CERR_NOT_FOUND);

	EXPECT(cfs_lsfile_begin(NULL, &it, buf, sizeof(buf)), CERR_VAL);
	EXPECT(cfs_lsfile_begin("", &it, buf, sizeof(buf)), CERR_NOT_FOUND);
	EXPECT(cfs_lsfile_begin(TEST_DIR, NULL, buf, sizeof(buf)), CERR_VAL);
	EXPECT(cfs_lsfile_begin(TEST_DIR, &it, NULL, sizeof(buf)), CERR_VAL);
	EXPECT(cfs_lsfile_begin(TEST_DIR, &it, buf, sizeof(buf)), CERR_NOT_FOUND);
	EXPECT(cfs_lsfile_begin(TEST_DIR "/" TEST_DIR, &it, buf, sizeof(buf)), CERR_NOT_FOUND);

	cfs_mkdir(TEST_DIR);

	EXPECT(cfs_lsdir_begin(TEST_DIR, &it, buf, sizeof(buf)), CERR_END);
	EXPECT(cfs_lsdir_end(NULL), CERR_VAL);
	EXPECT(cfs_lsdir_end(&it), CERR_OK);

	EXPECT(cfs_lsfile_begin(TEST_DIR, &it, buf, sizeof(buf)), CERR_END);
	EXPECT(cfs_lsfile_end(NULL), CERR_VAL);
	EXPECT(cfs_lsfile_end(&it), CERR_OK);

	cfs_mkfile(TEST_DIR "/file0");
	cfs_mkfile(TEST_DIR "/file1");
	cfs_mkfile(TEST_DIR "/file2");

	EXPECT(cfs_lsdir_begin(TEST_DIR "/file0", &it, buf, sizeof(buf)), CERR_TYPE);
	EXPECT(cfs_lsdir_begin(TEST_DIR, &it, buf, sizeof(buf)), CERR_END);
	EXPECT(cfs_lsdir_end(&it), CERR_OK);

	cfs_mkdir(TEST_DIR "/dir0");
	cfs_mkdir(TEST_DIR "/dir1");
	cfs_mkdir(TEST_DIR "/dir2");

	EXPECT(cfs_lsdir_begin(TEST_DIR, &it, buf, sizeof(buf)), CERR_OK);
	EXPECT(cfs_lsdir_next(NULL, buf, sizeof(buf)), CERR_VAL);
	EXPECT(cfs_lsdir_next(&it, NULL, sizeof(buf)), CERR_VAL);
	EXPECT(cfs_lsdir_next(&it, buf, 0), CERR_MEM);
	EXPECT(cfs_lsdir_next(&it, buf, sizeof(buf)), CERR_OK);
	EXPECT(cfs_lsdir_next(&it, buf, sizeof(buf)), CERR_END);
	EXPECT(cfs_lsdir_end(&it), CERR_OK);

	int dirs = 0;
	cerr_t i;
	cfs_lsdir_foreach(i, TEST_DIR, &it, buf, sizeof(buf))
	{
		dirs++;
	}
	EXPECT(dirs, 3);

	EXPECT(cfs_lsfile_begin(TEST_DIR "/file0", &it, buf, sizeof(buf)), CERR_TYPE);
	EXPECT(cfs_lsfile_begin(TEST_DIR, &it, buf, sizeof(buf)), CERR_OK);
	EXPECT(cfs_lsfile_next(NULL, buf, sizeof(buf)), CERR_VAL);
	EXPECT(cfs_lsfile_next(&it, NULL, sizeof(buf)), CERR_VAL);
	EXPECT(cfs_lsfile_next(&it, buf, 0), CERR_MEM);
	EXPECT(cfs_lsfile_next(&it, buf, sizeof(buf)), CERR_OK);
	EXPECT(cfs_lsfile_next(&it, buf, sizeof(buf)), CERR_END);
	EXPECT(cfs_lsfile_end(&it), CERR_OK);

	int files = 0;
	cfs_lsfile_foreach(i, TEST_DIR, &it, buf, sizeof(buf))
	{
		files++;
	}
	EXPECT(files, 3);

	cfs_rmfile(TEST_DIR "/file0");
	cfs_rmfile(TEST_DIR "/file1");
	cfs_rmfile(TEST_DIR "/file2");

	EXPECT(cfs_lsfile_begin(TEST_DIR, &it, buf, sizeof(buf)), CERR_END);
	EXPECT(cfs_lsfile_end(&it), CERR_OK);

	cfs_rmdir(TEST_DIR "/dir0");
	cfs_rmdir(TEST_DIR "/dir1");
	cfs_rmdir(TEST_DIR "/dir2");

	cfs_rmdir(TEST_DIR);

	return ret;
}

static int t_csock()
{
	int ret = 0;

#if defined(C_LINUX)
	void *server, *client, *peer, *other, *refused_server, *refused_client, *bad;
	char path[108];
	char refused_path[108];
	u8 buf[8] = {0};
	size_t n;
	int flags;

	bad = (void *)-1;

	c_sprintf(path, sizeof(path), 0, "/tmp/cbase_%ld.sock", (long)cproc_getpid());
	c_sprintf(refused_path, sizeof(refused_path), 0, "/tmp/cbase_refused_%ld.sock", (long)cproc_getpid());
	cfs_unlink(path);
	cfs_unlink(refused_path);

	EXPECT(csock_open(-1, -1, -1, NULL), CERR_VAL);
	EXPECT(csock_open(-1, -1, -1, &server), CERR_VAL);
	EXPECT(csock_open(CSOCK_FAMILY_UNIX, -1, -1, &server), CERR_VAL);
	EXPECT(csock_open(CSOCK_FAMILY_UNIX, CSOCK_TYPE_STREAM, -1, &server), CERR_PROTO);
	EXPECT(csock_open(CSOCK_FAMILY_UNIX, CSOCK_TYPE_STREAM, 0, &server), CERR_OK);
	EXPECT(csock_open(CSOCK_FAMILY_UNIX, CSOCK_TYPE_STREAM, 0, &client), CERR_OK);
	EXPECT(csock_open(CSOCK_FAMILY_UNIX, CSOCK_TYPE_STREAM, 0, &other), CERR_OK);
	EXPECT(csock_accept(other, &peer), CERR_STATE);
	EXPECT(csock_read(other, buf, 1, &n), CERR_STATE);
	EXPECT(csock_write(other, buf, 1, &n), CERR_CONN);
	EXPECT(csock_close(other), CERR_OK);

	EXPECT(csock_bind(server, -1, NULL, 0), CERR_VAL);
	EXPECT(csock_bind(server, -1, "", 0), CERR_VAL);
	EXPECT(csock_bind(server, CSOCK_FAMILY_UNIX, path, sizeof(path) + 1), CERR_VAL);
	EXPECT(csock_bind(bad, CSOCK_FAMILY_UNIX, path, cstrlen(path) + 1), CERR_DESC);
	EXPECT(csock_bind(server, CSOCK_FAMILY_UNIX, path, cstrlen(path) + 1), CERR_OK);
	EXPECT(csock_open(CSOCK_FAMILY_UNIX, CSOCK_TYPE_STREAM, 0, &other), CERR_OK);
	EXPECT(csock_bind(other, CSOCK_FAMILY_UNIX, path, cstrlen(path) + 1), CERR_EXIST);
	EXPECT(csock_close(other), CERR_OK);

	EXPECT(csock_listen(NULL, 0), CERR_VAL);
	EXPECT(csock_listen(bad, 1), CERR_DESC);
	EXPECT(csock_listen(server, 1), CERR_OK);
	EXPECT(csock_read(server, buf, 1, &n), CERR_STATE);
	EXPECT(csock_get_flags(server, &flags), CERR_OK);
	EXPECT(csock_set_flags(server, flags | 04000), CERR_OK);
	EXPECT(csock_accept(server, &peer), CERR_AGAIN);
	EXPECT(csock_set_flags(server, flags), CERR_OK);

	EXPECT(csock_connect(client, -1, NULL, 0), CERR_VAL);
	EXPECT(csock_connect(client, -1, "", 0), CERR_VAL);
	EXPECT(csock_connect(client, CSOCK_FAMILY_UNIX, path, sizeof(path) + 1), CERR_VAL);
	EXPECT(csock_connect(bad, CSOCK_FAMILY_UNIX, path, cstrlen(path) + 1), CERR_DESC);
	EXPECT(csock_open(CSOCK_FAMILY_UNIX, CSOCK_TYPE_STREAM, 0, &refused_client), CERR_OK);
	EXPECT(csock_connect(refused_client, CSOCK_FAMILY_UNIX, refused_path, cstrlen(refused_path) + 1), CERR_NOT_FOUND);
	EXPECT(csock_close(refused_client), CERR_OK);
	EXPECT(csock_open(CSOCK_FAMILY_UNIX, CSOCK_TYPE_STREAM, 0, &refused_server), CERR_OK);
	EXPECT(csock_bind(refused_server, CSOCK_FAMILY_UNIX, refused_path, cstrlen(refused_path) + 1), CERR_OK);
	EXPECT(csock_close(refused_server), CERR_OK);
	EXPECT(csock_open(CSOCK_FAMILY_UNIX, CSOCK_TYPE_STREAM, 0, &refused_client), CERR_OK);
	EXPECT(csock_connect(refused_client, CSOCK_FAMILY_UNIX, refused_path, cstrlen(refused_path) + 1), CERR_CONN);
	EXPECT(csock_close(refused_client), CERR_OK);
	cfs_unlink(refused_path);
	EXPECT(csock_connect(client, CSOCK_FAMILY_UNIX, path, cstrlen(path) + 1), CERR_OK);

	EXPECT(csock_accept(NULL, NULL), CERR_VAL);
	EXPECT(csock_accept(bad, &peer), CERR_DESC);
	EXPECT(csock_accept(server, &peer), CERR_OK);

	EXPECT(csock_write(NULL, NULL, 0, NULL), CERR_VAL);
	EXPECT(csock_write(bad, buf, 1, &n), CERR_DESC);
	buf[0] = 0x12;
	n      = 0;
	EXPECT(csock_write(client, buf, 1, &n), CERR_OK);
	EXPECT(n, 1);

	EXPECT(csock_read(NULL, NULL, 0, NULL), CERR_VAL);
	EXPECT(csock_read(bad, buf, 1, &n), CERR_DESC);
	buf[0] = 0;
	n      = 0;
	EXPECT(csock_read(peer, buf, 1, &n), CERR_OK);
	EXPECT(n, 1);
	EXPECT(buf[0], 0x12);

	EXPECT(t_set_alarm(1), 0);
	EXPECT(csock_read(peer, buf, 1, &n), CERR_INTERRUPT);

	csock_get_flags(peer, &flags);
	EXPECT(flags >= 0, 1);
	EXPECT(csock_set_flags(peer, flags | 04000), CERR_OK);
	EXPECT(csock_read(peer, buf, 1, &n), CERR_AGAIN);
	EXPECT(csock_set_flags(peer, flags), CERR_OK);

	EXPECT(csock_setopt(NULL, CSOCK_OPT_SNDBUF, NULL, 0), CERR_VAL);
	int size = 4096;
	EXPECT(csock_setopt(client, CSOCK_OPT_SNDBUF, NULL, sizeof(size)), CERR_VAL);
	EXPECT(csock_setopt(bad, -1, &size, sizeof(size)), CERR_VAL);
	EXPECT(csock_setopt(bad, CSOCK_OPT_SNDBUF, &size, sizeof(size)), CERR_DESC);
	EXPECT(csock_setopt(client, CSOCK_OPT_SNDBUF, &size, sizeof(size)), CERR_OK);

	EXPECT(csock_get_flags(NULL, NULL), CERR_VAL);
	EXPECT(csock_get_flags(bad, &flags), CERR_DESC);

	EXPECT(csock_set_flags(NULL, 0), CERR_VAL);
	EXPECT(csock_set_flags(bad, 0), CERR_DESC);

	EXPECT(t_fill_socket(client), 0);
	EXPECT(t_set_alarm(1), 0);
	EXPECT(csock_write(client, buf, 1, &n), CERR_INTERRUPT);

	EXPECT(csock_close(NULL), CERR_VAL);
	EXPECT(csock_close(bad), CERR_DESC);
	EXPECT(csock_close(peer), CERR_OK);
	EXPECT(csock_close(client), CERR_OK);
	EXPECT(csock_close(server), CERR_OK);
	cfs_unlink(path);

#else
	void *sock = (void *)1;
	void *peer;
	int flags = 0;
	int size  = 4096;
	u8 buf[1] = {0};
	size_t n;

	EXPECT(csock_open(CSOCK_FAMILY_UNIX, CSOCK_TYPE_STREAM, 0, NULL), CERR_VAL);
	EXPECT(csock_open(CSOCK_FAMILY_UNIX, CSOCK_TYPE_STREAM, 0, &sock), CERR_UNSUPPORTED);
	EXPECT(csock_close(NULL), CERR_VAL);
	EXPECT(csock_close(sock), CERR_UNSUPPORTED);
	EXPECT(csock_setopt(NULL, CSOCK_OPT_SNDBUF, &size, sizeof(size)), CERR_VAL);
	EXPECT(csock_setopt(sock, CSOCK_OPT_SNDBUF, NULL, sizeof(size)), CERR_VAL);
	EXPECT(csock_setopt(sock, CSOCK_OPT_SNDBUF, &size, sizeof(size)), CERR_UNSUPPORTED);
	EXPECT(csock_get_flags(NULL, &flags), CERR_VAL);
	EXPECT(csock_get_flags(sock, NULL), CERR_VAL);
	EXPECT(csock_get_flags(sock, &flags), CERR_UNSUPPORTED);
	EXPECT(csock_set_flags(NULL, flags), CERR_VAL);
	EXPECT(csock_set_flags(sock, flags), CERR_UNSUPPORTED);
	EXPECT(csock_bind(NULL, CSOCK_FAMILY_UNIX, "sock", 5), CERR_VAL);
	EXPECT(csock_bind(sock, CSOCK_FAMILY_UNIX, NULL, 5), CERR_VAL);
	EXPECT(csock_bind(sock, CSOCK_FAMILY_UNIX, "sock", 5), CERR_UNSUPPORTED);
	EXPECT(csock_listen(NULL, 1), CERR_VAL);
	EXPECT(csock_listen(sock, 1), CERR_UNSUPPORTED);
	EXPECT(csock_connect(NULL, CSOCK_FAMILY_UNIX, "sock", 5), CERR_VAL);
	EXPECT(csock_connect(sock, CSOCK_FAMILY_UNIX, NULL, 5), CERR_VAL);
	EXPECT(csock_connect(sock, CSOCK_FAMILY_UNIX, "sock", 5), CERR_UNSUPPORTED);
	EXPECT(csock_accept(NULL, &peer), CERR_VAL);
	EXPECT(csock_accept(sock, NULL), CERR_VAL);
	EXPECT(csock_accept(sock, &peer), CERR_UNSUPPORTED);
	EXPECT(csock_write(NULL, buf, sizeof(buf), &n), CERR_VAL);
	EXPECT(csock_write(sock, NULL, sizeof(buf), &n), CERR_VAL);
	EXPECT(csock_write(sock, buf, sizeof(buf), &n), CERR_UNSUPPORTED);
	EXPECT(csock_read(NULL, buf, sizeof(buf), &n), CERR_VAL);
	EXPECT(csock_read(sock, NULL, sizeof(buf), &n), CERR_VAL);
	EXPECT(csock_read(sock, buf, sizeof(buf), &n), CERR_UNSUPPORTED);
#endif

	return ret;
}

static int t_ctime_monotonic()
{
	int ret = 0;
	double start;
	double end;

	EXPECT(c_time_monotonic(NULL), 1);
	EXPECT(c_time_monotonic(&start), 0);
	EXPECT(c_sleep(1), 0);
	EXPECT(c_time_monotonic(&end), 0);
	EXPECT(start >= 0.0, 1);
	EXPECT(end >= start, 1);

	return ret;
}

static int t_ctime_sleep()
{
	int ret = 0;

	u64 start, end;

	start = c_time();

	c_sleep(1000);
#ifdef C_WIN
	EXPECT(c_timer(1), 1);
#endif

	end = c_time();

	u64 eps = end - start - 1000;

	EXPECT(eps < 162, 1);

	return ret;
}

static int t_ctime_format_utc()
{
	int ret = 0;

	char buf[CTIME_BUF_SIZE] = {0};

	EXPECT(c_time_format_utc(buf, sizeof(buf), c_time()), 0);

	EXPECT(buf[4], '-');
	EXPECT(buf[7], '-');
	EXPECT(buf[10], ' ');
	EXPECT(buf[13], ':');
	EXPECT(buf[16], ':');
	EXPECT(buf[19], '.');
	EXPECT(c_time_format_utc(buf, sizeof(buf), 7), 0);
	EXPECT(cstreq(buf, "1970-01-01 00:00:00.007"), 1);
	EXPECT(c_time_format_utc(buf, sizeof(buf), 1007), 0);
	EXPECT(cstreq(buf, "1970-01-01 00:00:01.007"), 1);
	EXPECT(c_time_format_utc(buf, sizeof(buf), 951782400000ULL), 0);
	EXPECT(cstreq(buf, "2000-02-29 00:00:00.000"), 1);
	EXPECT(c_time_format_utc(buf, sizeof(buf), 2147483648000ULL), 0);
	EXPECT(cstreq(buf, "2038-01-19 03:14:08.000"), 1);
	EXPECT(c_time_format_utc(buf, sizeof(buf), 253402300799999ULL), 0);
	EXPECT(cstreq(buf, "9999-12-31 23:59:59.999"), 1);
	EXPECT(c_time_format_utc(buf, sizeof(buf) - 1, 7), 1);
	EXPECT(c_time_format_utc(NULL, sizeof(buf), 7), 1);
	EXPECT(c_time_format_utc(buf, sizeof(buf), UINT64_MAX), 1);
	EXPECT(c_time_format_utc(buf, sizeof(buf), 253402300800000ULL), 1);
	EXPECT(c_term_color(NULL), 0);
#ifdef C_LINUX
	EXPECT(c_term_color(stdout), isatty(STDOUT_FILENO) != 0);
	EXPECT(c_term_color(stderr), isatty(STDERR_FILENO) != 0);
#else
	EXPECT(c_term_color(stdout) == 0 || c_term_color(stdout) == 1, 1);
#endif

	return ret;
}

static int t_cspinlock()
{
	int ret		 = 0;
	cspinlock_t lock = CSPINLOCK_INIT;
	EXPECT(lock.state, 0);
	cspinlock_lock(&lock);
	EXPECT(lock.state, 1);
	cspinlock_unlock(&lock);
	EXPECT(lock.state, 0);
	return ret;
}

static int t_dst()
{
	int ret	    = 0;
	char buf[3] = {0};

	EXPECT(dputs(DST_NONE(), STRV_NULL), 0);
	EXPECT(dputf(DST_NONE(), NULL), 0);

	EXPECT(dputs(DST_BUF(buf), STRV_NULL), 0);
	EXPECT(dputs(DST_BUF(buf), STRV("a")), 1);
	EXPECT(buf[0], 'a');
	EXPECT(dputs(DST_BUF(buf), STRV("bb")), 2);
	EXPECT(dputs(DST_BUF(buf), STRV("ccc")), 0);

	EXPECT(dputf(DST_BUF(buf), NULL), 0);
	EXPECT(dputf(DST_BUF(buf), "d"), 1);
	EXPECT(buf[0], 'd');
	EXPECT(dputf(DST_BUF(buf), "ee"), 2);
	EXPECT(dputf(DST_BUF(buf), "fff"), 0);

	return ret;
}

static int t_print()
{
	int ret		  = 0;
	int count	  = 0;
	char small_buf[1] = {0};
	char buf[128]	  = {0};
#ifdef C_LINUX
	wchar_t bad_wstr[2] = {(wchar_t)0xD800, 0};
#endif

	EXPECT(c_printf(NULL), -1);

	EXPECT(c_sprintf(NULL, 0, 0, ""), 0);
	EXPECT(c_sprintf(small_buf, sizeof(small_buf), 0, ""), 0);
	EXPECT(c_sprintf(small_buf, sizeof(small_buf), 0, "%"), -1);
	EXPECT(c_sprintf(small_buf, sizeof(small_buf), 0, "%n", &count), -1);
	EXPECT(c_sprintv(NULL, 0, 0, NULL, NULL), -1);
	EXPECT(c_sprintf(buf, sizeof(buf), 0, "%%"), 1);
	EXPECT(c_sprintf(buf, sizeof(buf), 0, "%*d", 3, 1), 3);
	EXPECT(c_sprintf(buf, sizeof(buf), 0, "%05d", 1), 5);
	EXPECT(cstreq(buf, "00001"), 1);
	EXPECT(c_sprintf(buf, sizeof(buf), 0, "%3d", 1), 3);
	EXPECT(cstreq(buf, "  1"), 1);
	EXPECT(c_sprintf(buf, sizeof(buf), 0, "%.2d", 1), 2);
	EXPECT(c_sprintf(buf, sizeof(buf), 0, "%.*d", 2, 1), 2);
	EXPECT(c_sprintf(buf, sizeof(buf), 0, "%hhd", 1), 1);
	EXPECT(c_sprintf(buf, sizeof(buf), 0, "%lld", 1LL), 1);
#ifdef C_WIN
	EXPECT(c_sprintf(buf, sizeof(buf), 0, "%I64d", 1LL), 1);
#else
	EXPECT(c_sprintf(buf, sizeof(buf), 0, "%I64d", 1), 64);
#endif
	EXPECT(c_sprintf(small_buf, sizeof(small_buf), 0, "%q"), -1);
#ifdef C_LINUX
	EXPECT(c_sprintf(buf, sizeof(buf), 0, "%ls", bad_wstr) < 0, 1);
#endif

	return ret;
}

static int t_wdst()
{
	int ret	       = 0;
	wchar_t buf[2] = {0};

	EXPECT(wdputs(WDST_NONE(), WSTRV_NULL), 0);
	EXPECT(wdputf(WDST_NONE(), NULL), 0);

	EXPECT(wdputs(WDST_BUF(buf), WSTRV_NULL), 0);
	EXPECT(wdputs(WDST_BUF(buf), WSTRV(L"a")), 1);
	EXPECT(buf[0], L'a');
	EXPECT(wdputs(WDST_BUF(buf), WSTRV(L"bb")), 0);
	EXPECT(wdputs(WDST_BUF(buf), WSTRV(L"ccc")), 0);

	EXPECT(wdputf(WDST_BUF(buf), NULL), 0);
	EXPECT(wdputf(WDST_BUF(buf), L"d"), 1);
	EXPECT(buf[0], 'd');
#ifdef C_LINUX
	EXPECT(wdputf(WDST_BUF(buf), L"ee"), 0);
	EXPECT(wdputf(WDST_BUF(buf), L"fff"), 0);
#endif

	return ret;
}

static int t_wprint()
{
	int ret	       = 0;
	wchar_t buf[1] = {0};

	EXPECT(c_wprintf(NULL), -1);

	EXPECT(c_swprintf(buf, sizeof(buf), 0, L""), 0);
	EXPECT(c_swprintv(NULL, 0, 0, NULL, NULL), -1);

	return ret;
}

static int t_char()
{
	int ret = 0;
	wdst_t wdst = WDST_STD();
	if (wdst.begin == NULL || wdst.end == NULL) {
		return 1;
	}

	EXPECT(dputs(DST_STD(), STRV("┌─┬─┐")), 5 * 3);
	wdst.begin(wdst);
	EXPECT(wdputs(wdst, WSTRV(L"\u250C\u2500\u252C\u2500\u2510")), 5);
	wdst.end(wdst);
	c_printf("\n");

	EXPECT(dputf(DST_STD(), "├─┼─┤"), 5 * 3);
	wdst.begin(wdst);
	EXPECT(wdputf(wdst, L"\u251C\u2500\u253C\u2500\u2524"), 5);
	wdst.end(wdst);
	c_printf("\n");

	EXPECT(dputf(DST_STD(), "└─┴─┘"), 5 * 3);
	wdst.begin(wdst);
	EXPECT(wdputf(wdst, L"\u2514\u2500\u2534\u2500\u2518"), 5);
	wdst.end(wdst);
	c_printf("\n");

	return ret;
}

static int t_type()
{
	int ret = 0;

	EXPECT(sizeof(S8_MIN), 1);
	EXPECT(sizeof(S8_MAX), 1);
	EXPECT(sizeof(U8_MIN), 1);
	EXPECT(sizeof(U8_MAX), 1);
	EXPECT(sizeof(S16_MIN), 2);
	EXPECT(sizeof(S16_MAX), 2);
	EXPECT(sizeof(U16_MIN), 2);
	EXPECT(sizeof(U16_MAX), 2);
	EXPECT(sizeof(S32_MIN), 4);
	EXPECT(sizeof(S32_MAX), 4);
	EXPECT(sizeof(U32_MIN), 4);
	EXPECT(sizeof(U32_MAX), 4);
	EXPECT(sizeof(S64_MIN), 8);
	EXPECT(sizeof(S64_MAX), 8);
	EXPECT(sizeof(U64_MIN), 8);
	EXPECT(sizeof(U64_MAX), 8);

	return ret;
}

int main(int argc, char **argv)
{
	if (argc == 2 && cstreq(argv[1], "--output-owner")) {
		return t_output_owner(argv[0]);
	}
#ifdef C_LINUX
	if (argc == 2 && cstreq(argv[1], "--output-muted")) {
		close(STDOUT_FILENO);
		close(STDERR_FILENO);
		return t_output_owner(argv[0]);
	}
	if (argc == 2 && cstreq(argv[1], "--output-setup-limits")) {
		return t_output_nomem() || t_output_listener_limit();
	}
	if (argc == 3 && cstreq(argv[1], "--output-fd-limits")) {
		close(STDIN_FILENO);
		close(STDOUT_FILENO);
		close(STDERR_FILENO);
		return t_output_fd_limit(argv[2], 2, CERR_CONN) || t_output_fd_limit(argv[2], 3, CERR_DESC);
	}
	if (argc == 4 && cstreq(argv[1], "--output-closed")) {
		close(STDIN_FILENO);
		close(STDOUT_FILENO);
		close(STDERR_FILENO);
		argv[1] = "--output-launch";
	}
#endif
	if (argc >= 4 && cstreq(argv[1], "--output-launch")) {
		int code;
		cerr_t err = cproc_exec_shared(argv[2], (const char *const *)(argv + 3), &code);
		return err == CERR_NOT_FOUND ? 127 : err ? 1 : code;
	}
	if (argc > 1 && cstreq(argv[1], "--capture-args")) {
#ifdef C_WIN
		_setmode(_fileno(stdout), _O_BINARY);
		_setmode(_fileno(stderr), _O_BINARY);
#endif
		puts("out");
		fflush(stdout);
		fputs("err\032\n", stderr);
		fflush(stderr);
		for (int i = 2; i < argc; i++) {
			printf("<%s>\n", argv[i]);
		}
		return 23;
	}
	if (argc > 1 && cstreq(argv[1], "--capture-large")) {
		char buf[4096] = {0};
		for (int i = 0; i < 64; i++) {
			if (fwrite(buf, 1, sizeof(buf), stdout) != sizeof(buf)) {
				return 1;
			}
		}
		return 0;
	}

	int ret = 0;

	c_print_init();

	EXPECT(t_mem_stats(), 0);
	EXPECT(t_mem_stats_scope_enter(), 0);
	EXPECT(t_mem_stats_scope_leave(), 0);
	EXPECT(t_mem_stats_set_scoped(), 0);
	EXPECT(t_cerr(), 0);
	EXPECT(t_cproc(), 0);
	EXPECT(t_cproc_capture(argv[0]), 0);
	EXPECT(t_cproc_shared_output(), 0);
	EXPECT(t_cfs_stream(), 0);
	EXPECT(t_cfs_open_private(), 0);
	EXPECT(t_cfs(), 0);
	EXPECT(t_cfs_path_root_len(), 0);
	EXPECT(t_cfs_path_resolve(), 0);
	EXPECT(t_cfs_resolve(), 0);
#ifdef C_LINUX
	EXPECT(t_output_owner_limits(argv[0]), 0);
	EXPECT(t_output_thread_failure(), 0);
	EXPECT(t_output_peer_failures(argv[0]), 0);
	EXPECT(t_capture_spawn_errors(), 0);
	EXPECT(t_capture_fdopen_failure(), 0);
	EXPECT(t_capture_spawn_nomem(), 0);
	EXPECT(t_capture_unexpected_status(), 0);
	EXPECT(t_capture_no_descriptors(), 0);
	EXPECT(t_capture_no_wait_status(), 0);
	EXPECT(t_capture_read_error(), 0);
	EXPECT(t_cfs_write_failure(), 0);
	EXPECT(t_cfs_nonseekable(), 0);
	EXPECT(t_cfs_seek_reset_failure(), 0);
#endif
	EXPECT(t_cfs_ls(), 0);
	EXPECT(t_csock(), 0);
	EXPECT(t_ctime_monotonic(), 0);
	EXPECT(t_ctime_sleep(), 0);
	EXPECT(t_ctime_format_utc(), 0);
	EXPECT(t_cspinlock(), 0);
	EXPECT(t_dst(), 0);
	EXPECT(t_print(), 0);
	EXPECT(t_wdst(), 0);
	EXPECT(t_wprint(), 0);
	EXPECT(t_char(), 0);
	EXPECT(t_type(), 0);

	return ret;
}
