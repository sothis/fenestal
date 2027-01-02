/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The platform a round's tool stands on: the socket, the process it starts,
 * its own directory and the log's. Every tool here is one program on both
 * systems, and only these differ -- Windows' names (closesocket,
 * TerminateProcess, WaitForSingleObject, GetModuleFileName), POSIX's
 * (close, kill/waitpid), and a program's own path, which each system has a
 * call for. `mcp_client.h` carries Sock and ProcId, which both systems spell
 * their own way.
 *
 * Static inline, so each tool that includes it gets the one copy it uses and
 * nothing is exported: these are not the library's, and the tools link
 * nothing.
 */
#ifndef FNL_DRIVE_PLATFORM_H
#define FNL_DRIVE_PLATFORM_H

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <afunix.h>
#include <windows.h>
#include <direct.h>
#else
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(__FreeBSD__)
#include <sys/types.h>
#include <sys/sysctl.h>
#endif
#endif

#include "mcp_client.h"

/* ---- a descriptor ------------------------------------------------------- */

static inline long pf_write(Sock fd, const void *p, size_t n)
{
#if defined(_WIN32)
	return (long)send(fd, (const char *)p, (int)n, 0);
#else
	return (long)write(fd, p, n);
#endif
}

static inline long pf_read(Sock fd, void *p, size_t n)
{
#if defined(_WIN32)
	return (long)recv(fd, (char *)p, (int)n, 0);
#else
	return (long)read(fd, p, n);
#endif
}

static inline void pf_close(Sock fd)
{
#if defined(_WIN32)
	closesocket(fd);
#else
	close(fd);
#endif
}

static inline bool pf_sock_bad(Sock s)
{
#if defined(_WIN32)
	return s == INVALID_SOCKET;
#else
	return s < 0;
#endif
}

/* One socket polled: a count of ready descriptors, or 0 on timeout. */
static inline int pf_poll(struct pollfd *pfd, int n, int ms)
{
#if defined(_WIN32)
	return WSAPoll(pfd, (ULONG)n, ms);
#else
	return poll(pfd, (nfds_t)n, ms);
#endif
}

/* ---- a process ---------------------------------------------------------- */

static inline void pf_proc_end(ProcId pid)
{
#if defined(_WIN32)
	HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)pid);
	if (h) {
		TerminateProcess(h, 1);
		CloseHandle(h);
	}
#else
	kill(pid, SIGTERM);
#endif
}

/* Wait for a program, and its exit status: a tool that runs one and reads
 * what it made wants the code as well as the wait. */
static inline int pf_proc_wait(ProcId pid)
{
#if defined(_WIN32)
	HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
						   FALSE, (DWORD)pid);
	if (!h)
		return -1;
	int code = -1;
	if (WaitForSingleObject(h, 120000) == WAIT_OBJECT_0) {
		DWORD c = 0;
		if (GetExitCodeProcess(h, &c))
			code = (int)c;
	}
	CloseHandle(h);
	return code;
#else
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

/* Whether a program this one started has ended, and its status. The ask that
 * finds it ended reaps it on POSIX: it is asked no more after that. Never of
 * a pid below 1, which waitpid() takes for a question about any child. */
static inline bool pf_proc_ended(ProcId pid, int *rc)
{
#if defined(_WIN32)
	HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
						   FALSE, (DWORD)pid);
	if (!h)
		return false;
	bool ended = false;
	if (WaitForSingleObject(h, 0) == WAIT_OBJECT_0) {
		DWORD code = 0;
		if (GetExitCodeProcess(h, &code) && rc)
			*rc = (int)code;
		ended = true;
	}
	CloseHandle(h);
	return ended;
#else
	int status = 0;
	if (waitpid(pid, &status, WNOHANG) != pid)
		return false;
	if (rc)
		*rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	return true;
#endif
}

/* ---- this program's own directory, and a directory it writes ------------ */

/* Each system names a running program its own way: macOS has no /proc, and
 * FreeBSD mounts none by default. */
static inline bool pf_self_dir(char *out, size_t n)
{
	char self[1024];
#if defined(_WIN32)
	const DWORD sl = GetModuleFileNameA(NULL, self, sizeof self);
	if (!sl || sl >= sizeof self)
		return false;
#elif defined(__APPLE__)
	uint32_t cap = sizeof self;
	if (_NSGetExecutablePath(self, &cap) != 0)
		return false;
#elif defined(__FreeBSD__)
	int    mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1 };
	size_t cap    = sizeof self;
	if (sysctl(mib, 4, self, &cap, NULL, 0) != 0 || !self[0])
		return false;
#else
	const ssize_t sl = readlink("/proc/self/exe", self, sizeof self - 1);
	if (sl <= 0)
		return false;
	self[sl] = '\0';
#endif
	char *slash = strrchr(self, '/');
#if defined(_WIN32)
	char *back = strrchr(self, '\\');
	if (!slash || (back && back > slash))
		slash = back;
#endif
	if (!slash)
		return false;
	*slash = '\0';
	/* A path cut short is another directory. */
	return (size_t)snprintf(out, n, "%s", self) < n;
}

/* Whether `s` is a directory as another machine may name it: absolute, and of
 * characters no shell reads as anything else. Such a name goes into commands
 * run on this desk as well as there, and into ssh's own arguments, where one
 * that begins with a dash is an option; what the machine answers is its
 * account's word, and this desk's keys are root on every machine. */
static inline bool pf_plain_path(const char *s)
{
	return *s == '/' &&
		   s[strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
					   "abcdefghijklmnopqrstuvwxyz0123456789/._+@-")] == '\0';
}

/* The separator this system joins a directory and a name with. */
#if defined(_WIN32)
#define PF_SEP '\\'
#define PF_SUFFIX ".exe"
#else
#define PF_SEP '/'
#define PF_SUFFIX ""
#endif

static inline bool pf_mkdir(const char *path)
{
#if defined(_WIN32)
	return _mkdir(path) == 0 || errno == EEXIST;
#else
	return mkdir(path, S_IRWXU) == 0 || errno == EEXIST;
#endif
}

/* Every directory on the way to `path`, as `mkdir -p` makes them: a state
 * directory's bench/ is two levels below the home, and one `mkdir` is not
 * enough. */
static inline void pf_mkdir_p(const char *path)
{
	char work[1024];
	snprintf(work, sizeof work, "%s", path);
	for (char *p = work + 1; *p; p++)
		if (*p == '/' || *p == '\\') {
			const char keep = *p;
			*p             = '\0';
			pf_mkdir(work);
			*p = keep;
		}
	pf_mkdir(work);
}

/* The directory part of a path, made: what a log's directory wants before
 * the file is written. */
static inline void pf_mkdir_of(const char *path)
{
	char  dir[1024];
	char *slash;
	snprintf(dir, sizeof dir, "%s", path);
	slash = strrchr(dir, PF_SEP);
	if (slash) {
		*slash = '\0';
		pf_mkdir_p(dir);
	}
}

/* Somebody else's text for a line of this program's: the control characters
 * a terminal would act on -- below a space, DEL, and U+0080 to U+009F,
 * which UTF-8 spells C2 80 to C2 9F -- become '?', and nothing else does.
 * A device's or a machine's name goes onto a terminal as it came otherwise. */
static inline const char *pf_shown(const char *text, char *out, size_t n)
{
	size_t at = 0;
	for (const char *p = text; *p && at + 1 < n; p++) {
		const unsigned char c = (unsigned char)*p;
		const unsigned char d = (unsigned char)p[1];
		if (c == 0xC2 && d >= 0x80 && d <= 0x9F) {
			out[at++] = '?';
			p++;
		} else if ((c < ' ' && c != '\n' && c != '\t') || c == 0x7F) {
			if (c != '\r')
				out[at++] = '?';
		} else {
			out[at++] = (char)c;
		}
	}
	if (n)
		out[at] = '\0';
	return out;
}

#endif /* FNL_DRIVE_PLATFORM_H */
