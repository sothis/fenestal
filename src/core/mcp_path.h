/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Where the MCP port's sockets go, shared by the port (mcp.c) and the
 * bridge (tools/mcpbridge.c), which have to agree: a directory only this
 * user can change, so another local user can neither answer a client in our
 * place nor have a socket of theirs removed as stale. A runtime directory
 * is used where it is the user's own; a sticky shared one holds a per-user
 * directory instead.
 */

#ifndef FENESTAL_MCP_PATH_H
#define FENESTAL_MCP_PATH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(_WIN32)
#include <winsock2.h>
#include <afunix.h>
#include <windows.h>
#else
#include <errno.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

/* The sticky bit is XSI's, not POSIX's, so a strict feature set -- the
 * bridge pins one -- hides it. 01000, which every system this builds for
 * spells the same. */
#ifndef S_ISVTX
#define S_ISVTX 0x200
#endif
#endif

/* The longest directory this holds. A socket path must fit sun_path's 108
 * bytes, and the harness appends "/fenestal-<pid>" and ".sock" to one
 * before putting it in a 512-byte field: 200 is more than any of those can
 * use and short enough that the appends cannot be cut. */
#define MCP_PATH_MAX 200

static inline bool mcp_path_copy(char *out, size_t cap, const char *path)
{
	const int n = cap ? snprintf(out, cap, "%s", path) : -1;
	return n >= 0 && (size_t)n < cap;
}

#if !defined(_WIN32)

/* The base as it really is, where the system's realpath() is there: a
 * symlink is resolved once, rather than followed at each lookup, so
 * another user cannot redirect the path by replacing the link -- /tmp is
 * one on macOS. Linux's feature-test pin hides the call in the library
 * and its /tmp is a directory: a link is refused there, as it was. */
#if defined(__APPLE__) || defined(__FreeBSD__)
#define MCP_PATH_REALPATH 1
#else
#define MCP_PATH_REALPATH 0
#endif

static inline bool mcp_path_resolve(char *out, size_t cap, const char *path)
{
#if MCP_PATH_REALPATH
#ifdef PATH_MAX
	char real[PATH_MAX];
#else
	char real[4096];
#endif
	return realpath(path, real) != NULL && mcp_path_copy(out, cap, real);
#else
	struct stat st;
	return lstat(path, &st) == 0 && S_ISDIR(st.st_mode) &&
		   mcp_path_copy(out, cap, path);
#endif
}

#undef MCP_PATH_REALPATH

/* One user's directory: nobody else can create, remove or replace a name
 * in it. The owner test is the effective one, which is whose file a bind
 * makes. */
static inline bool mcp_path_private(const char *path)
{
	struct stat st;
	return lstat(path, &st) == 0 && S_ISDIR(st.st_mode) &&
		   st.st_uid == geteuid() &&
		   (st.st_mode & S_IRWXU) == S_IRWXU &&
		   (st.st_mode & (S_IWGRP | S_IWOTH)) == 0;
}

/* A directory every user may write but whose sticky bit keeps one user's
 * entries from another: /tmp, where a directory of our own is safe. */
static inline bool mcp_path_sticky(const char *path)
{
	struct stat st;
	return lstat(path, &st) == 0 && S_ISDIR(st.st_mode) &&
		   (st.st_mode & S_ISVTX) != 0 &&
		   (st.st_mode & (S_IWGRP | S_IWOTH)) != 0;
}

/* Make `base`/fenestal-<euid> ours alone, or take the one already there
 * where it is ours alone. Its name is predictable; its owner and mode are
 * what make that safe. */
static inline bool mcp_path_child(char *out, size_t cap, const char *base)
{
	char path[MCP_PATH_MAX];
	const int n = snprintf(path, sizeof path, "%s/fenestal-%u", base,
						   (unsigned)geteuid());
	if (n < 0 || (size_t)n >= sizeof path)
		return false;
	if (mkdir(path, S_IRWXU) != 0 && errno != EEXIST)
		return false;
	struct stat st;
	if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode) ||
		st.st_uid != geteuid() ||
		(st.st_mode & S_IRWXU) != S_IRWXU ||
		(st.st_mode & (S_IRWXG | S_IRWXO)) != 0)
		return false;
	return mcp_path_copy(out, cap, path);
}

#endif

#if defined(_WIN32)

/* The socket file at `path` for this user alone, as its mode says elsewhere,
 * asked ahead of the listen: connecting asks leave to write it, which every
 * user has of a file made in a shared folder that %TEMP% or an explicit path
 * may name. The owner's, the system's and the administrators'; a raised
 * program's file is owned by the administrators, so what is not raised stays
 * out of it. Opened as the reparse point it is, which nothing opens through.
 * False, with the error in `*err`, where it cannot be said -- Wine has no file
 * there to open -- and the directory's own list is what there is then. */
static inline bool mcp_path_own(const char *path, DWORD *err)
{
	typedef void (*AnyFn)(void);
	typedef BOOL(WINAPI * ReadFn)(LPCWSTR, DWORD, PSECURITY_DESCRIPTOR *,
								  PULONG);
	typedef BOOL(WINAPI * SetFn)(HANDLE, SECURITY_INFORMATION,
								 PSECURITY_DESCRIPTOR);
	*err        = ERROR_PROC_NOT_FOUND;
	HMODULE lib = LoadLibraryExW(L"advapi32.dll", NULL,
								 LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!lib)
		return false;
	ReadFn read = (ReadFn)(AnyFn)GetProcAddress(
		lib, "ConvertStringSecurityDescriptorToSecurityDescriptorW");
	SetFn set = (SetFn)(AnyFn)GetProcAddress(lib, "SetKernelObjectSecurity");
	PSECURITY_DESCRIPTOR sd = NULL;
	bool ok                 = false;
	if (read && set) {
		HANDLE h = CreateFileA(
			path, WRITE_DAC,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
			OPEN_EXISTING,
			FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
		ok = h != INVALID_HANDLE_VALUE &&
			 read(L"D:P(A;;FA;;;OW)(A;;FA;;;SY)(A;;FA;;;BA)", 1, &sd, NULL) &&
			 set(h, DACL_SECURITY_INFORMATION, sd);
		*err = ok ? 0 : GetLastError();
		if (h != INVALID_HANDLE_VALUE)
			CloseHandle(h);
		if (sd)
			LocalFree(sd);
	}
	FreeLibrary(lib);
	return ok;
}

/* Whether the program that listens at the other end of a connected AF_UNIX
 * socket is this user's, for a client: in a folder every user can write,
 * which %TEMP% may name, another's may have taken the name first. One whose
 * process will not be opened is not this user's; where the system has no such
 * question (Wine) the directory is what there is to go by. */
static inline bool mcp_peer_ours(SOCKET s)
{
	typedef void (*AnyFn)(void);
	typedef BOOL(WINAPI * OpenFn)(HANDLE, DWORD, PHANDLE);
	typedef BOOL(WINAPI * InfoFn)(HANDLE, TOKEN_INFORMATION_CLASS, LPVOID,
								  DWORD, PDWORD);
	typedef BOOL(WINAPI * SameFn)(PSID, PSID);
	ULONG pid = 0;
	DWORD n   = 0;
	if (WSAIoctl(s, SIO_AF_UNIX_GETPEERPID, NULL, 0, &pid, sizeof pid, &n,
				 NULL, NULL) != 0)
		return WSAGetLastError() == WSAEOPNOTSUPP;
	HMODULE lib = LoadLibraryExW(L"advapi32.dll", NULL,
								 LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!lib)
		return false;
	OpenFn token = (OpenFn)(AnyFn)GetProcAddress(lib, "OpenProcessToken");
	InfoFn info  = (InfoFn)(AnyFn)GetProcAddress(lib, "GetTokenInformation");
	SameFn same  = (SameFn)(AnyFn)GetProcAddress(lib, "EqualSid");
	union {
		TOKEN_USER u;
		BYTE b[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
	} user[2];
	const HANDLE peer = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
									(DWORD)pid);
	const HANDLE who[2] = { GetCurrentProcess(), peer };
	int got = 0;
	for (int i = 0; token && info && i < 2; i++) {
		HANDLE t;
		if (!who[i] || !token(who[i], TOKEN_QUERY, &t))
			break;
		got += info(t, TokenUser, &user[i], sizeof user[i], &n) ? 1 : 0;
		CloseHandle(t);
	}
	const bool ours =
		same && got == 2 && same(user[0].u.User.Sid, user[1].u.User.Sid);
	if (peer)
		CloseHandle(peer);
	FreeLibrary(lib);
	return ours;
}

#endif

/* The directory, `first` and `second` being the environment's two names
 * for one (XDG_RUNTIME_DIR and TMPDIR; TEMP and TMP on Windows). False
 * where no directory only this user can change could be had; `out` then
 * holds the last candidate for a message, and must not be used. Windows has
 * no such directory to fall back on with neither named: the one the program
 * was started in may be anybody's. */
static inline bool mcp_path_dir(char *out, size_t cap, const char *first,
								const char *second)
{
#if defined(_WIN32)
	const char *dir = first && *first ? first
					 : second && *second ? second : "";
	return mcp_path_copy(out, cap, dir) && *dir;
#else
	const char *bases[3];
	size_t n = 0;
	if (first && *first)
		bases[n++] = first;
	if (second && *second)
		bases[n++] = second;
	bases[n++] = "/tmp";
	for (size_t i = 0; i < n; i++) {
		char base[PATH_MAX];
		if (!mcp_path_resolve(base, sizeof base, bases[i]))
			continue;
		if (mcp_path_private(base) && mcp_path_copy(out, cap, base))
			return true;
		if (mcp_path_sticky(base) &&
			mcp_path_child(out, cap, base))
			return true;
	}
	if (cap)
		(void)snprintf(out, cap, "/tmp/fenestal-%u",
					   (unsigned)geteuid());
	return false;
#endif
}

#endif