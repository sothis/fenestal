/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * fenestal-mcp: stdin and stdout to the MCP port's socket (src/core/mcp.c),
 * for a client that starts a command -- an MCP client's `command` -- on a
 * machine with no socat, which is Windows. It is socat - UNIX-CONNECT:<path>
 * and nothing more, except for the path:
 *
 *   fenestal-mcp [<path> | tcp:<port>]
 *   fenestal-mcp --dir
 *
 * `--dir` prints the directory the port puts its sockets in, which the
 * harnesses read rather than keeping a second copy of the rule. With no
 * path, the newest fenestal-*.sock owned by the caller in the
 * directory the port makes them in -- a runtime directory of the user's,
 * or a private fenestal-<uid> below a shared one (%TEMP% on Windows) --
 * that something answers on, which is the one program running with
 * FNL_MCP=1 there. `tcp:<port>` is 127.0.0.1's port, as FNL_MCP=tcp:<port>
 * opens it. A line is a message in both directions, so bytes are passed as
 * they come.
 */

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <afunix.h>
#include <windows.h>
typedef SOCKET Sock;
#define SOCK_NONE INVALID_SOCKET
#else
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/un.h>
#include <unistd.h>
typedef int Sock;
#define SOCK_NONE (-1)
#endif

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/core/mcp_path.h"

static void sock_drop(Sock s)
{
#if defined(_WIN32)
	closesocket(s);
#else
	close(s);
#endif
}

/* `prefix` at the head of `s`, in any case: the length matched, or 0. */
static size_t head_is(const char *s, const char *prefix)
{
	size_t n = 0;
	for (; prefix[n]; n++) {
		char c = s[n];
		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
		if (c != prefix[n])
			return 0;
	}
	return n;
}

/* A port in decimal, after `tcp:` -- and the loopback's name, which the
 * port reports itself by (`tcp:127.0.0.1:N`), taken too. */
static Sock dial_tcp(const char *w)
{
	size_t host = head_is(w, "127.0.0.1:");
	if (!host)
		host = head_is(w, "localhost:");
	w += host;
	long port = 0;
	for (const char *p = w; *p; p++) {
		if (*p < '0' || *p > '9')
			return SOCK_NONE;
		port = port * 10 + (*p - '0');
		if (port > 65535)
			return SOCK_NONE;
	}
	if (!*w || port == 0)
		return SOCK_NONE;
	struct sockaddr_in in;
	memset(&in, 0, sizeof in);
	in.sin_family      = AF_INET;
	in.sin_port        = htons((unsigned short)port);
	/* 127.0.0.1 as a number: INADDR_LOOPBACK is a BSD name that strict
	 * POSIX hides on FreeBSD and macOS. */
	in.sin_addr.s_addr = htonl(0x7f000001u);
	const Sock s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == SOCK_NONE)
		return SOCK_NONE;
	if (connect(s, (const struct sockaddr *)&in, sizeof in) != 0) {
		sock_drop(s);
		return SOCK_NONE;
	}
	/* A line at a time, each waited on: not held for an acknowledgement. */
	int one = 1;
	(void)setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one,
					 sizeof one);
	return s;
}

/* A path's listener is this user's program or nothing: one named by hand may
 * be in a directory others write, where another user's answers in its place,
 * and what it answers an agent acts on. Not lstat: a link of the user's own
 * is as good a name, and whose the socket at its end is what counts. Root's
 * is let by, who needs no such trick. */
static Sock dial(const char *path)
{
	if (head_is(path, "tcp:"))
		return dial_tcp(path + 4);
#if !defined(_WIN32)
	struct stat st;
	if (stat(path, &st) != 0)
		return SOCK_NONE;
	if (st.st_uid != geteuid() && st.st_uid != 0) {
		fprintf(stderr, "fenestal-mcp: %s is another user's\n", path);
		return SOCK_NONE;
	}
#endif
	struct sockaddr_un a;
	memset(&a, 0, sizeof a);
	a.sun_family = AF_UNIX;
	if (strlen(path) >= sizeof a.sun_path)
		return SOCK_NONE;
	strcpy(a.sun_path, path);
	const Sock s = socket(AF_UNIX, SOCK_STREAM, 0);
	if (s == SOCK_NONE)
		return SOCK_NONE;
	if (connect(s, (const struct sockaddr *)&a, sizeof a) != 0) {
		sock_drop(s);
		return SOCK_NONE;
	}
#if defined(_WIN32)
	if (!mcp_peer_ours(s)) {
		fprintf(stderr, "fenestal-mcp: what answers on %s is not known for "
						"this user's\n", path);
		sock_drop(s);
		return SOCK_NONE;
	}
#endif
	return s;
}

/* A socket found in the directory, and when it was last written. */
typedef struct {
	char path[512];
	unsigned long long when;
	bool tried;
} Cand;
/* shortcut: the first 64 found are the ones considered, dead programs' left
 * sockets beyond that are not looked at; raise it if a directory ever holds
 * more live ones. */
#define CAND_MAX 64

/* The newest fenestal-*.sock of this user's that answers, connected; the
 * path in `out`. The candidates are listed first and dialled newest first,
 * so no socket is held across a turn of the directory loop: that is also
 * the shape -fanalyzer can follow, which read a socket kept in `best`
 * through the loop as a second connect on one descriptor. */
static Sock find(char *out, size_t cap)
{
#if defined(_WIN32)
	static const char SEP = '\\';
	const char *first = getenv("TEMP");
	const char *second = getenv("TMP");
#else
	static const char SEP = '/';
	const char *first = getenv("XDG_RUNTIME_DIR");
	const char *second = getenv("TMPDIR");
#endif
	char dir[MCP_PATH_MAX];
	if (!mcp_path_dir(dir, sizeof dir, first, second))
		return SOCK_NONE;

	Cand c[CAND_MAX];
	int n = 0;
	char path[512];
#if defined(_WIN32)
	WIN32_FIND_DATAA fd;
	snprintf(path, sizeof path, "%s%cfenestal-*.sock", dir, SEP);
	HANDLE h = FindFirstFileA(path, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return SOCK_NONE;
	do {
		if (n == CAND_MAX)
			break;
		snprintf(c[n].path, sizeof c[n].path, "%s%c%s", dir, SEP,
				 fd.cFileName);
		c[n].when = ((unsigned long long)fd.ftLastWriteTime.dwHighDateTime
					 << 32) |
					fd.ftLastWriteTime.dwLowDateTime;
		c[n++].tried = false;
	} while (FindNextFileA(h, &fd));
	FindClose(h);
#else
	DIR *d = opendir(dir);
	if (!d)
		return SOCK_NONE;
	for (struct dirent *e; n < CAND_MAX && (e = readdir(d));) {
		struct stat st;
		if (strncmp(e->d_name, "fenestal-", 9) != 0 ||
			!strstr(e->d_name, ".sock"))
			continue;
		snprintf(path, sizeof path, "%s%c%s", dir, SEP, e->d_name);
		/* Another user's socket is not this user's program, whatever
		 * its name and age say: lstat, so a symlink is not followed to
		 * one either. */
		if (lstat(path, &st) != 0 || !S_ISSOCK(st.st_mode) ||
			st.st_uid != geteuid())
			continue;
		snprintf(c[n].path, sizeof c[n].path, "%s", path);
		c[n].when  = (unsigned long long)st.st_mtime;
		c[n].tried = false;
		n++;
	}
	closedir(d);
#endif
	for (int round = 0; round < n; round++) {
		int at = -1;
		for (int i = 0; i < n; i++)
			if (!c[i].tried && (at < 0 || c[i].when > c[at].when))
				at = i;
		if (at < 0)
			break;
		c[at].tried   = true;
		const Sock s = dial(c[at].path);
		if (s != SOCK_NONE) {
			snprintf(out, cap, "%s", c[at].path);
			return s;
		}
	}
	return SOCK_NONE;
}

#if defined(_WIN32)

/* stdin to the socket on a thread of its own, the socket to stdout here:
 * Windows has no poll for a pipe. */
static DWORD WINAPI up(void *arg)
{
	const Sock s = *(const Sock *)arg;
	char buf[4096];
	DWORD n;
	while (ReadFile(GetStdHandle(STD_INPUT_HANDLE), buf, sizeof buf, &n, NULL) &&
		   n) {
		for (DWORD off = 0; off < n;) {
			const int w = send(s, buf + off, (int)(n - off), 0);
			if (w <= 0)
				return 0;
			off += (DWORD)w;
		}
	}
	shutdown(s, SD_SEND);
	return 0;
}

static int pump(Sock s)
{
	HANDLE t = CreateThread(NULL, 0, up, &s, 0, NULL);
	char buf[4096];
	int n;
	while ((n = recv(s, buf, sizeof buf, 0)) > 0) {
		DWORD done = 0;
		for (DWORD off = 0; off < (DWORD)n; off += done)
			if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), buf + off,
						   (DWORD)n - off, &done, NULL))
				return 1;
	}
	(void)t;
	return 0;
}

#else

static int pump(Sock s)
{
	struct pollfd pf[2] = { { .fd = 0, .events = POLLIN },
							{ .fd = s, .events = POLLIN } };
	char buf[4096];
	bool in_open = true;
	for (;;) {
		pf[0].fd = in_open ? 0 : -1;
		if (poll(pf, 2, -1) < 0)
			return 1;
		if (pf[0].revents) {
			const ssize_t n = read(0, buf, sizeof buf);
			if (n <= 0) {
				/* The client is done: what it asked is still answered. */
				shutdown(s, SHUT_WR);
				in_open = false;
			}
			for (ssize_t off = 0; n > 0 && off < n;) {
				const ssize_t w = write(s, buf + off, (size_t)(n - off));
				if (w <= 0)
					return 1;
				off += w;
			}
		}
		if (pf[1].revents) {
			const ssize_t n = read(s, buf, sizeof buf);
			if (n <= 0)
				return 0;
			for (ssize_t off = 0; off < n;) {
				const ssize_t w = write(1, buf + off, (size_t)(n - off));
				if (w <= 0)
					return 1;
				off += w;
			}
		}
	}
}

#endif

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--dir")) {
#if defined(_WIN32)
		const char *first = getenv("TEMP");
		const char *second = getenv("TMP");
#else
		const char *first = getenv("XDG_RUNTIME_DIR");
		const char *second = getenv("TMPDIR");
#endif
		char dir[MCP_PATH_MAX];
		if (!mcp_path_dir(dir, sizeof dir, first, second)) {
			fprintf(stderr, "fenestal-mcp: no private socket directory\n");
			return 1;
		}
		puts(dir);
		return 0;
	}
	if (argc > 2 || (argc == 2 && argv[1][0] == '-')) {
		fprintf(stderr, "usage: fenestal-mcp "
						"[--dir | <socket path> | tcp:<port>]\n");
		return 2;
	}
#if defined(_WIN32)
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
		fprintf(stderr, "fenestal-mcp: no sockets\n");
		return 1;
	}
#endif
	char found[512] = "";
	const Sock s = argc == 2 ? dial(argv[1]) : find(found, sizeof found);
	if (s == SOCK_NONE) {
		fprintf(stderr,
				argc == 2 ? "fenestal-mcp: nothing answers on %s\n"
						  : "fenestal-mcp: no program with FNL_MCP=1 is "
							"listening%s\n",
				argc == 2 ? argv[1] : "");
		return 1;
	}
	return pump(s);
}
