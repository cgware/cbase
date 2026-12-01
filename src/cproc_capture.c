#if defined(__linux__) && !defined(_GNU_SOURCE)
	#define _GNU_SOURCE
#endif

#include "cproc.h"

#include "cproc_output.h"
#include "platform.h"

#include <errno.h>
#include <fcntl.h>

#if defined(C_WIN)
	#include <io.h>
	#include <stdint.h>
	#include <stdlib.h>
	#include <string.h>
	#include <windows.h>

typedef HANDLE child_t;

static cerr_t command_line(const char *const argv[], char **line)
{
	size_t size = 0;
	for (size_t i = 0; argv[i]; i++) {
		size_t len = strlen(argv[i]);
		if (size > SIZE_MAX - 3 || len > (SIZE_MAX - size - 3) / 2) {
			return CERR_MEM;
		}
		size += 2 * len + 3;
	}
	*line = malloc(size);
	if (!*line) {
		return CERR_MEM;
	}

	char *dst = *line;
	for (size_t i = 0; argv[i]; i++) {
		if (i) {
			*dst++ = ' ';
		}
		*dst++		= '"';
		const char *src = argv[i];
		for (;;) {
			size_t slashes = strspn(src, "\\");
			src += slashes;
			// The CRT consumes backslash pairs before a quote, including the closing quote.
			if (*src == '"' || *src == '\0') {
				slashes *= 2;
			}
			memset(dst, '\\', slashes);
			dst += slashes;
			if (!*src) {
				break;
			}
			if (*src == '"') {
				*dst++ = '\\';
			}
			*dst++ = *src++;
		}
		*dst++ = '"';
	}
	*dst = '\0';
	return CERR_OK;
}

static cerr_t spawn_child(const char *const argv[], int out, int errout, child_t *child)
{
	char *line;
	cerr_t ret = command_line(argv, &line);
	if (ret != CERR_OK) {
		return ret;
	}

	STARTUPINFOEXA startup	    = {0};
	startup.StartupInfo.cb	    = sizeof(startup);
	startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	HANDLE handles[3]	    = {NULL, NULL, NULL};
	HANDLE process		    = GetCurrentProcess();
	HANDLE input		    = GetStdHandle(STD_INPUT_HANDLE);
	ret			    = CERR_DESC;
	if (!input || input == INVALID_HANDLE_VALUE) {
		SECURITY_ATTRIBUTES security = {sizeof(security), NULL, TRUE};
		handles[0] = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, 0, NULL);
		if (handles[0] == INVALID_HANDLE_VALUE) {
			goto done;
		}
	} else if (!DuplicateHandle(process, input, process, &handles[0], 0, TRUE, DUPLICATE_SAME_ACCESS)) {
		goto done;
	}
	if (!DuplicateHandle(process, (HANDLE)_get_osfhandle(out), process, &handles[1], 0, TRUE, DUPLICATE_SAME_ACCESS)) {
		goto done;
	}
	if (errout != out &&
	    !DuplicateHandle(process, (HANDLE)_get_osfhandle(errout), process, &handles[2], 0, TRUE, DUPLICATE_SAME_ACCESS)) {
		goto done;
	}
	startup.StartupInfo.hStdInput  = handles[0];
	startup.StartupInfo.hStdOutput = handles[1];
	startup.StartupInfo.hStdError  = handles[2] ? handles[2] : handles[1];

	SIZE_T bytes = 0;
	InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
	startup.lpAttributeList = malloc(bytes);
	if (!startup.lpAttributeList) {
		ret = CERR_MEM;
		goto done;
	}
	ret = CERR_UNKNOWN;
	if (InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes)) {
		if (UpdateProcThreadAttribute(startup.lpAttributeList,
					      0,
					      PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
					      handles,
					      (handles[2] ? 3 : 2) * sizeof(HANDLE),
					      NULL,
					      NULL)) {
			PROCESS_INFORMATION info = {0};
			if (CreateProcessA(
				    NULL, line, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT, NULL, NULL, &startup.StartupInfo, &info)) {
				CloseHandle(info.hThread);
				*child = info.hProcess;
				ret    = CERR_OK;
			} else {
				DWORD err = GetLastError();
				if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
					ret = CERR_NOT_FOUND;
				}
			}
		}
		DeleteProcThreadAttributeList(startup.lpAttributeList);
	}
	free(startup.lpAttributeList);
done:
	if (handles[2]) {
		CloseHandle(handles[2]);
	}
	if (handles[1]) {
		CloseHandle(handles[1]);
	}
	if (handles[0] && handles[0] != INVALID_HANDLE_VALUE) {
		CloseHandle(handles[0]);
	}
	free(line);
	return ret;
}

static cerr_t wait_child(child_t child, int *exit_code)
{
	DWORD code;
	int ok = WaitForSingleObject(child, INFINITE) == WAIT_OBJECT_0 && GetExitCodeProcess(child, &code);
	CloseHandle(child);
	if (!ok) {
		return CERR_UNKNOWN;
	}
	*exit_code = (int)code;
	return CERR_OK;
}

	#define capture_pipe(fds) _pipe(fds, 4096, _O_NOINHERIT | _O_BINARY)
	#define close_fd	  _close
	#define open_stream	  _fdopen
#else
	#include <spawn.h>
	#include <sys/wait.h>
	#include <unistd.h>

extern char **environ;
typedef pid_t child_t;

static cerr_t spawn_child(const char *const argv[], int out, int errout, child_t *child)
{
	posix_spawn_file_actions_t actions;
	int err = posix_spawn_file_actions_init(&actions);
	if (err == 0) {
		err = posix_spawn_file_actions_adddup2(&actions, out, STDOUT_FILENO);
		if (err == 0) {
			err = posix_spawn_file_actions_adddup2(&actions, errout, STDERR_FILENO);
		}
		if (err == 0) {
			err = posix_spawnp(child, argv[0], &actions, NULL, (char *const *)argv, environ);
		}
		posix_spawn_file_actions_destroy(&actions);
	}
	switch (err) {
	case 0: return CERR_OK;
	case ENOENT: return CERR_NOT_FOUND;
	case ENOMEM: return CERR_MEM;
	default: return CERR_UNKNOWN;
	}
}

static cerr_t wait_child(child_t child, int *exit_code)
{
	int status;
	pid_t pid;
	do {
		pid = waitpid(child, &status, 0);
	} while (pid < 0 && errno == EINTR);
	if (pid < 0) {
		return CERR_UNKNOWN;
	}
	if (WIFEXITED(status)) {
		*exit_code = WEXITSTATUS(status);
	} else if (WIFSIGNALED(status)) {
		*exit_code = 128 + WTERMSIG(status);
	} else {
		return CERR_UNKNOWN;
	}
	return CERR_OK;
}

	#define capture_pipe(fds) pipe2(fds, O_CLOEXEC)
	#define close_fd	  close
	#define open_stream	  fdopen
#endif

cerr_t cproc_run_capture(const char *const argv[], cproc_output_fn read_output, void *user, int *exit_code)
{
	if (exit_code == NULL) {
		return CERR_VAL;
	}
	*exit_code = -1;
	if (argv == NULL || argv[0] == NULL || !argv[0][0] || read_output == NULL) {
		return CERR_VAL;
	}

	int fds[2];
	if (capture_pipe(fds) < 0) {
		return CERR_DESC;
	}
	FILE *output = open_stream(fds[0], "rb");
	if (!output) {
		close_fd(fds[0]);
		close_fd(fds[1]);
		return CERR_DESC;
	}
	child_t child;
	cerr_t ret = spawn_child(argv, fds[1], fds[1], &child);
	close_fd(fds[1]);
	if (ret != CERR_OK) {
		fclose(output);
		return ret;
	}

	ret = read_output(output, user);
	char buf[4096];
	while (fread(buf, 1, sizeof(buf), output) > 0) {
	}
	int read_error = ferror(output);
	if ((fclose(output) || read_error) && ret == CERR_OK) {
		ret = CERR_DESC;
	}
	cerr_t waited = wait_child(child, exit_code);
	return ret == CERR_OK ? waited : ret;
}

cerr_t cproc_exec_shared(const char *token, const char *const argv[], int *exit_code)
{
	if (!exit_code) {
		return CERR_VAL;
	}
	*exit_code = -1;
	if (!token || !argv || !argv[0] || !argv[0][0]) {
		return CERR_VAL;
	}
	int fds[2];
	cerr_t err = cproc_output_connect(token, fds);
	if (err) {
		return err;
	}
#if defined(C_LINUX)
	// Replace the launcher so CTest sees signals and can cancel the actual test.
	for (int i = 0; i < 2; i++) {
		if (fds[i] <= STDERR_FILENO) {
			int copy = fcntl(fds[i], F_DUPFD_CLOEXEC, 3);
			close(fds[i]);
			fds[i] = copy;
		}
	}
	if (dup2(fds[0], STDOUT_FILENO) < 0 || dup2(fds[1], STDERR_FILENO) < 0) {
		err = CERR_DESC;
	}
	close(fds[0]);
	close(fds[1]);
	if (err) {
		return err;
	}
	execvp(argv[0], (char *const *)argv);
	return errno == ENOENT ? CERR_NOT_FOUND : CERR_UNKNOWN;
#else
	child_t child;
	err = spawn_child(argv, fds[0], fds[1], &child);
	close_fd(fds[0]);
	close_fd(fds[1]);
	return err ? err : wait_child(child, exit_code);
#endif
}
