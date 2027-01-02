/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The environment of a process with more privilege than its caller, where
 * the system has no one call for it, and the library's cache files. See
 * core/env.h.
 */

#include "core/app.h"

#include "core/env.h"

#include <errno.h>

#if defined(_WIN32)
#include "core/dynlib.h"

#include <direct.h>
#include <process.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#if defined(_WIN32)

/* A token the consent prompt raised has an unraised one beside it, of the
 * same user's other programs; one with no such twin -- the prompt turned
 * off, the built-in administrator, a service -- has nobody below it to be
 * told apart from. Asked of advapi32 at run time, which a consumer's link
 * line does not have; one that cannot be asked is not taken for plain. Once:
 * a token keeps its kind.
 *
 * Not TokenUIAccess, a program's leave to send input to raised ones: Wine
 * answers yes to it for every program. */
bool env_privileged(void)
{
	enum { UNASKED, PLAIN, RAISED };
	static FnlAtomicU32 kind;
	uint32_t k = fnl_atomic_load_u32(&kind);
	if (k != UNASKED)
		return k == RAISED;

	static const char *const NAMES[] = { "advapi32.dll", NULL };
	typedef BOOL(WINAPI * OpenFn)(HANDLE, DWORD, PHANDLE);
	typedef BOOL(WINAPI * InfoFn)(HANDLE, TOKEN_INFORMATION_CLASS, LPVOID,
								  DWORD, PDWORD);
	k = RAISED;
	void *lib   = fnl_lib_open_system(NAMES, NULL, 0);
	OpenFn open = lib ? (OpenFn)fnl_lib_sym(lib, "OpenProcessToken") : NULL;
	InfoFn info = lib ? (InfoFn)fnl_lib_sym(lib, "GetTokenInformation") : NULL;
	HANDLE token;
	if (open && info && open(GetCurrentProcess(), TOKEN_QUERY, &token)) {
		TOKEN_ELEVATION_TYPE type = TokenElevationTypeDefault;
		DWORD n                   = 0;
		if (info(token, TokenElevationType, &type, sizeof type, &n) &&
			type != TokenElevationTypeFull)
			k = PLAIN;
		CloseHandle(token);
	}
	fnl_atomic_store_u32(&kind, k);
	return k == RAISED;
}

#endif

#if !defined(FNL_NO_DEV_TOOLS)
const char *dev_env(const char *name)
{
	return env_get(name);
}
#endif

/* ---- the cache directory ------------------------------------------------- */

#define CACHE_SUB "fenestal"

/* What goes behind a file's name while it is written: the process's number
 * keeps two programs' apart, and the count two windows' of one. */
static bool tmp_name(char *out, size_t size, const char *name)
{
	static FnlAtomicU32 made;
#if defined(_WIN32)
	const long pid = (long)_getpid();
#else
	const long pid = (long)getpid();
#endif
	const int n = snprintf(out, size, "%s.%ld-%u.new", name, pid,
						   (unsigned)fnl_atomic_add_u32(&made, 1));
	if (n > 0 && (size_t)n < size)
		return true;
	errno = ENAMETOOLONG;
	return false;
}

#if defined(_WIN32)

/* `name` in the directory, which is made where `make`. */
static bool cache_name(const char *name, char *out, size_t size, bool make)
{
	const char *base = env_get("LOCALAPPDATA");
	errno            = ENOENT;
	if (!base || !base[0])
		return false;
	const int d = snprintf(out, size, "%s\\" CACHE_SUB, base);
	if (d < 0 || (size_t)d >= size) {
		errno = ENAMETOOLONG;
		return false;
	}
	if (make && _mkdir(out) != 0 && errno != EEXIST)
		return false;
	const int n = snprintf(out + d, size - (size_t)d, "\\%s", name);
	if (n > 0 && (size_t)n < size - (size_t)d)
		return true;
	errno = ENAMETOOLONG;
	return false;
}

bool env_cache_path(const char *name, char *out, size_t size)
{
	return cache_name(name, out, size, true);
}

FILE *env_cache_open(const char *name)
{
	char path[1024];
	return cache_name(name, path, sizeof path, false) ? fopen(path, "rb")
													  : NULL;
}

bool env_cache_create(EnvCacheNew *n, const char *name)
{
	n->f = NULL;
	if (cache_name(name, n->path, sizeof n->path, true) &&
		tmp_name(n->tmp, sizeof n->tmp, n->path))
		n->f = fopen(n->tmp, "wb");
	return n->f != NULL;
}

#else

/* The user's cache directory, by its name. */
static bool cache_base(char *out, size_t size)
{
	const char *dir = NULL, *sub = "";
#if !defined(__APPLE__)
	/* A relative one is none, as the XDG specification has it. */
	dir = env_get("XDG_CACHE_HOME");
	if (dir && dir[0] != '/')
		dir = NULL;
#endif
	if (!dir) {
		dir   = env_get("HOME");
		errno = ENOENT;
		if (!dir || dir[0] != '/')
			return false;
		/* Root with its user's home kept: nothing of root's goes there. What
		 * is in it, a link to a directory of root's as well, is the user's
		 * to put there; and a directory of root's would be one that user's
		 * own programs have no way into. */
		struct stat st;
		if (geteuid() == 0 && (stat(dir, &st) != 0 || st.st_uid != 0)) {
			errno = EPERM;
			return false;
		}
#if defined(__APPLE__)
		sub = "/Library/Caches";
#else
		sub = "/.cache";
#endif
	}
	const int n = snprintf(out, size, "%s%s", dir, sub);
	if (n > 0 && (size_t)n < size)
		return true;
	errno = ENAMETOOLONG;
	return false;
}

/* Whether the open directory is this user's and no other can write it. A
 * group that can is let be: a umask of 002 with a group of one's own is
 * common, and that group has one member. */
static bool dir_ours(int fd)
{
	struct stat st;
	if (fstat(fd, &st) != 0)
		return false;
	if (st.st_uid == geteuid() && !(st.st_mode & S_IWOTH))
		return true;
	errno = EPERM;
	return false;
}

/* The library's directory, open, or -1; where `make`, made if it is not
 * there, and the user's own before it, which the XDG specification has a
 * writer do. That one may be a link, a cache kept on another disk; the
 * library's in it may not. */
static int cache_dir(bool make)
{
	char base[768];
	if (!cache_base(base, sizeof base))
		return -1;
	const int how = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
	int up        = open(base, how);
	if (up < 0 && errno == ENOENT && make && mkdir(base, 0700) == 0)
		up = open(base, how);
	if (up < 0)
		return -1;
	int in = -1;
	if (dir_ours(up)) {
		if (make)
			(void)mkdirat(up, CACHE_SUB, 0700);
		in = openat(up, CACHE_SUB, how | O_NOFOLLOW);
	}
	int e = errno;
	close(up);
	if (in >= 0 && !dir_ours(in)) {
		e = errno;
		close(in);
		in = -1;
	}
	errno = e;
	return in;
}

bool env_cache_path(const char *name, char *out, size_t size)
{
	const int dir = cache_dir(true);
	if (dir < 0)
		return false;
	close(dir);
	char base[768];
	if (!cache_base(base, sizeof base))
		return false;
	const int n = snprintf(out, size, "%s/" CACHE_SUB "/%s", base, name);
	return n > 0 && (size_t)n < size;
}

/* Non-blocking, so that a FIFO by that name is refused and not waited on. */
FILE *env_cache_open(const char *name)
{
	const int dir = cache_dir(false);
	if (dir < 0)
		return NULL;
	const int fd = openat(dir, name,
						  O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	int e        = errno;
	close(dir);
	if (fd < 0) {
		errno = e;
		return NULL;
	}
	struct stat st;
	FILE *f = NULL;
	if (fstat(fd, &st) != 0)
		e = errno;
	else if (!S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
			 (st.st_mode & S_IWOTH))
		e = EPERM;
	else if (!(f = fdopen(fd, "rb")))
		e = errno;
	if (!f) {
		close(fd);
		errno = e;
	}
	return f;
}

/* Never a file that is there, nor what a link there names: the name can be
 * worked out. One a process of this number left when it died is removed. */
bool env_cache_create(EnvCacheNew *n, const char *name)
{
	n->f          = NULL;
	const int len = snprintf(n->name, sizeof n->name, "%s", name);
	if (len < 0 || (size_t)len >= sizeof n->name) {
		errno = ENAMETOOLONG;
		return false;
	}
	if (!tmp_name(n->tmp, sizeof n->tmp, name))
		return false;
	n->dir = cache_dir(true);
	if (n->dir < 0)
		return false;
	const int how = O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW;
	int fd        = openat(n->dir, n->tmp, how, S_IRUSR | S_IWUSR);
	if (fd < 0 && errno == EEXIST && unlinkat(n->dir, n->tmp, 0) == 0)
		fd = openat(n->dir, n->tmp, how, S_IRUSR | S_IWUSR);
	n->f = fd >= 0 ? fdopen(fd, "wb") : NULL;
	if (!n->f) {
		const int e = errno;
		if (fd >= 0) {
			close(fd);
			(void)unlinkat(n->dir, n->tmp, 0);
		}
		close(n->dir);
		n->dir = -1;
		errno  = e;
	}
	return n->f != NULL;
}

#endif

bool env_cache_commit(EnvCacheNew *n)
{
	/* A write that failed midway -- a full disk -- sets the stream's error
	 * and may leave fclose() nothing to fail on: moved, the short file would
	 * stand for the whole one. It need not have left an errno either, and
	 * the callers log it. */
	int e = ferror(n->f) ? (errno ? errno : EIO) : 0;
	if (fclose(n->f) != 0 && !e)
		e = errno ? errno : EIO;
	n->f = NULL;
#if defined(_WIN32)
	/* Windows' rename will not replace a file; POSIX's replaces it in one
	 * step, which a remove first would give up. */
	if (!e)
		(void)remove(n->path);
	if (!e && rename(n->tmp, n->path) != 0)
		e = errno;
	if (e)
		(void)remove(n->tmp);
#else
	if (!e && renameat(n->dir, n->tmp, n->dir, n->name) != 0)
		e = errno;
	if (e)
		(void)unlinkat(n->dir, n->tmp, 0);
	close(n->dir);
	n->dir = -1;
#endif
	if (e)
		errno = e;
	return !e;
}
