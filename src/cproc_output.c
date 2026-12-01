#if defined(__linux__) && !defined(_GNU_SOURCE)
	#define _GNU_SOURCE
#endif

#include "cproc_output.h"
#include "cproc.h"
#include "platform.h"

#include <stdlib.h>
#include <string.h>

#if defined(C_LINUX)
	#include <errno.h>
	#include <fcntl.h>
	#include <pthread.h>
	#include <sys/socket.h>
	#include <sys/un.h>
	#include <unistd.h>

struct cproc_output_share_s {
	int listener;
	pthread_t thread;
	int streams[2];
};

static int same_user(int sock)
{
	struct ucred peer;
	socklen_t size = sizeof(peer);
	return getsockopt(sock, SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 && peer.uid == geteuid();
}

static void *serve_output(void *arg)
{
	cproc_output_share_t *share = arg;
	for (;;) {
		int peer = accept4(share->listener, NULL, NULL, SOCK_CLOEXEC);
		if (peer < 0) {
			if (errno == EINTR || errno == ECONNABORTED) {
				continue;
			}
			shutdown(share->listener, SHUT_RDWR);
			return NULL;
		}

		// Transfer the open file descriptions themselves, including pipe ends
		// and file offsets. The executable never writes to the broker socket.
		if (!same_user(peer)) {
			close(peer);
			continue;
		}
		union {
			struct cmsghdr align;
			char bytes[CMSG_SPACE(sizeof(share->streams))];
		} control	  = {0};
		char byte	  = 0;
		struct iovec data = {&byte, 1};
		struct msghdr msg = {
			.msg_iov = &data, .msg_iovlen = 1, .msg_control = control.bytes, .msg_controllen = sizeof(control.bytes)};
		struct cmsghdr *header = CMSG_FIRSTHDR(&msg);
		header->cmsg_level     = SOL_SOCKET;
		header->cmsg_type      = SCM_RIGHTS;
		header->cmsg_len       = CMSG_LEN(sizeof(share->streams));
		memcpy(CMSG_DATA(header), share->streams, sizeof(share->streams));
		while (sendmsg(peer, &msg, MSG_NOSIGNAL) < 0 && errno == EINTR) {
		}
		close(peer);
	}
}

cerr_t cproc_output_share(cproc_output_share_t **result, char *token, size_t size)
{
	if (!result || !token || !size) {
		return CERR_VAL;
	}
	*result			    = NULL;
	cproc_output_share_t *share = calloc(1, sizeof(*share));
	if (!share) {
		return CERR_MEM;
	}
	// Linux autobinds an abstract address. It disappears when the listener
	// closes, including on interruption. Authenticate both peers by uid.
	struct sockaddr_un addr = {.sun_family = AF_UNIX};
	socklen_t len		= sizeof(addr);
	share->streams[0]	= -1;
	share->streams[1]	= -1;
	share->listener		= -1;
	for (int i = 0; i < 2; i++) {
		share->streams[i] = fcntl(i ? STDERR_FILENO : STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
		if (share->streams[i] < 0 && errno == EBADF) {
			int nullfd = open("/dev/null", O_WRONLY | O_CLOEXEC);
			if (nullfd >= 0) {
				share->streams[i] = fcntl(nullfd, F_DUPFD_CLOEXEC, 3);
				close(nullfd);
			}
		}
		if (share->streams[i] < 0) {
			goto fail;
		}
	}
	share->listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (share->listener < 0 || bind(share->listener, (struct sockaddr *)&addr, offsetof(struct sockaddr_un, sun_path)) < 0 ||
	    getsockname(share->listener, (struct sockaddr *)&addr, &len) < 0 || listen(share->listener, SOMAXCONN) < 0) {
		goto fail;
	}
	size_t name_len = len - offsetof(struct sockaddr_un, sun_path) - 1;
	if (name_len >= size) {
		goto fail;
	}
	if (pthread_create(&share->thread, NULL, serve_output, share) == 0) {
		memcpy(token, addr.sun_path + 1, name_len);
		token[name_len] = '\0';
		*result		= share;
		return CERR_OK;
	}
fail:
	for (int i = 0; i < 2; i++) {
		if (share->streams[i] >= 0) {
			close(share->streams[i]);
		}
	}
	if (share->listener >= 0) {
		close(share->listener);
	}
	free(share);
	return CERR_DESC;
}

void cproc_output_unshare(cproc_output_share_t *share)
{
	if (share) {
		shutdown(share->listener, SHUT_RDWR);
		pthread_join(share->thread, NULL);
		close(share->listener);
		close(share->streams[0]);
		close(share->streams[1]);
		free(share);
	}
}

cerr_t cproc_output_connect(const char *token, int fds[2])
{
	struct sockaddr_un addr = {.sun_family = AF_UNIX};
	size_t len		= strlen(token);
	if (!len || len >= sizeof(addr.sun_path)) {
		return CERR_VAL;
	}
	memcpy(addr.sun_path + 1, token, len);
	int sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (sock < 0) {
		return CERR_DESC;
	}
	cerr_t ret = CERR_CONN;
	if (connect(sock, (struct sockaddr *)&addr, offsetof(struct sockaddr_un, sun_path) + 1 + len) == 0 && same_user(sock)) {
		union {
			struct cmsghdr align;
			char bytes[CMSG_SPACE(2 * sizeof(int))];
		} control;
		char byte;
		struct iovec data = {&byte, 1};
		struct msghdr msg = {
			.msg_iov = &data, .msg_iovlen = 1, .msg_control = control.bytes, .msg_controllen = sizeof(control.bytes)};
		ssize_t count;
		do {
			count = recvmsg(sock, &msg, MSG_CMSG_CLOEXEC);
		} while (count < 0 && errno == EINTR);
		if (count == 1) {
			struct cmsghdr *header = CMSG_FIRSTHDR(&msg);
			if (header && header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_RIGHTS) {
				size_t len = header->cmsg_len - CMSG_LEN(0);
				if (!(msg.msg_flags & MSG_CTRUNC) && len == 2 * sizeof(int)) {
					memcpy(fds, CMSG_DATA(header), len);
					ret = CERR_OK;
				} else {
					for (size_t i = 0; i < len / sizeof(int); i++) {
						int fd;
						memcpy(&fd, CMSG_DATA(header) + i * sizeof(fd), sizeof(fd));
						close(fd);
					}
				}
			}
		}
	}
	close(sock);
	return ret;
}

cerr_t cproc_executable_path(char *path, size_t size)
{
	if (!path || !size) {
		return CERR_VAL;
	}
	ssize_t len = readlink("/proc/self/exe", path, size);
	if (len < 0 || (size_t)len >= size) {
		return CERR_UNKNOWN;
	}
	path[len] = '\0';
	return CERR_OK;
}

#else
	#include <fcntl.h>
	#include <inttypes.h>
	#include <io.h>
	#include <windows.h>

struct cproc_output_share_s {
	HANDLE streams[2];
};

cerr_t cproc_output_share(cproc_output_share_t **result, char *token, size_t size)
{
	if (!result || !token || !size) {
		return CERR_VAL;
	}
	*result			    = NULL;
	cproc_output_share_t *share = calloc(1, sizeof(*share));
	if (!share) {
		return CERR_MEM;
	}
	unsigned int consoles = 0;
	HANDLE self	      = GetCurrentProcess();
	for (int i = 0; i < 2; i++) {
		HANDLE stream = GetStdHandle(i ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
		DWORD mode;
		if (GetConsoleMode(stream, &mode)) {
			consoles |= 1U << i;
		} else if (!stream || stream == INVALID_HANDLE_VALUE) {
			share->streams[i] =
				CreateFileA("NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
			if (share->streams[i] == INVALID_HANDLE_VALUE) {
				cproc_output_unshare(share);
				return CERR_DESC;
			}
		} else if (!DuplicateHandle(self, stream, self, &share->streams[i], 0, FALSE, DUPLICATE_SAME_ACCESS)) {
			cproc_output_unshare(share);
			return CERR_DESC;
		}
	}
	int len = snprintf(token,
			   size,
			   "%lu:%u:%" PRIxPTR ":%" PRIxPTR,
			   (unsigned long)GetCurrentProcessId(),
			   consoles,
			   (uintptr_t)share->streams[0],
			   (uintptr_t)share->streams[1]);
	if (len < 0 || (size_t)len >= size) {
		cproc_output_unshare(share);
		return CERR_VAL;
	}
	*result = share;
	return CERR_OK;
}

void cproc_output_unshare(cproc_output_share_t *share)
{
	if (share) {
		for (int i = 0; i < 2; i++) {
			if (share->streams[i] && share->streams[i] != INVALID_HANDLE_VALUE) {
				CloseHandle(share->streams[i]);
			}
		}
		free(share);
	}
}

// A launcher may already be attached to a different console. Reattach only
// in that case; file and pipe handles are duplicated independently below.
static int attach_output_console(DWORD owner)
{
	if (owner == GetCurrentProcessId() || AttachConsole(owner)) {
		return 1;
	}
	if (GetLastError() != ERROR_ACCESS_DENIED) {
		return 0;
	}
	DWORD local[16], *ids = local;
	DWORD cap   = sizeof(local) / sizeof(local[0]);
	DWORD count = GetConsoleProcessList(ids, cap);
	if (count > cap) {
		cap = count;
		ids = malloc((size_t)cap * sizeof(*ids));
		if (!ids) {
			return 0;
		}
		count = GetConsoleProcessList(ids, cap);
	}
	int attached = 0;
	for (DWORD i = 0; count <= cap && i < count; i++) {
		if (ids[i] == owner) {
			attached = 1;
			break;
		}
	}
	if (ids != local) {
		free(ids);
	}
	return attached || (FreeConsole() && AttachConsole(owner));
}

cerr_t cproc_output_connect(const char *token, int fds[2])
{
	unsigned long pid;
	unsigned int consoles;
	uintptr_t streams[2];
	char extra;
	if (sscanf_s(token,
		     "%lu:%u:%" SCNxPTR ":%" SCNxPTR "%c",
		     &pid,
		     &consoles,
		     &streams[0],
		     &streams[1],
		     &extra,
		     (unsigned int)sizeof(extra)) != 4 ||
	    consoles > 3) {
		return CERR_VAL;
	}
	HANDLE owner = OpenProcess(PROCESS_DUP_HANDLE, FALSE, pid);
	if (!owner) {
		return CERR_CONN;
	}
	if (consoles && !attach_output_console(pid)) {
		CloseHandle(owner);
		return CERR_DESC;
	}
	cerr_t ret = CERR_OK;
	for (int i = 0; i < 2; i++) {
		HANDLE handle;
		if (consoles & (1U << i)) {
			handle = CreateFileA(
				"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
			if (handle == INVALID_HANDLE_VALUE) {
				ret = CERR_DESC;
			}
		} else if (!DuplicateHandle(owner, (HANDLE)streams[i], GetCurrentProcess(), &handle, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
			ret = CERR_DESC;
		}
		if (!ret) {
			fds[i] = _open_osfhandle((intptr_t)handle, _O_WRONLY | _O_BINARY | _O_NOINHERIT);
			if (fds[i] < 0) {
				CloseHandle(handle);
				ret = CERR_DESC;
			}
		}
		if (ret) {
			if (i) {
				_close(fds[0]);
			}
			break;
		}
	}
	CloseHandle(owner);
	return ret;
}

cerr_t cproc_executable_path(char *path, size_t size)
{
	if (!path || !size || size > MAXDWORD) {
		return CERR_VAL;
	}
	DWORD len = GetModuleFileNameA(NULL, path, (DWORD)size);
	return len && len < size ? CERR_OK : CERR_UNKNOWN;
}
#endif
