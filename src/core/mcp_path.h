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

#if !defined(_WIN32)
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

/* The directory, `first` and `second` being the environment's two names
 * for one (XDG_RUNTIME_DIR and TMPDIR; TEMP and TMP on Windows). False
 * where no directory only this user can change could be had; `out` then
 * holds the last candidate for a message, and must not be used. */
static inline bool mcp_path_dir(char *out, size_t cap, const char *first,
								const char *second)
{
#if defined(_WIN32)
	const char *dir = first && *first ? first
					 : second && *second ? second : ".";
	return mcp_path_copy(out, cap, dir);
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