/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Whose word the environment is, and the files kept in the directory it
 * names. A process may run with more privilege than whoever started it, and
 * what a variable then names -- a file to read or to write, a socket to
 * open, a layer to load -- is picked by the one without the privilege.
 *
 * In a header, for keymap_rules.c: the layout's verifier and its fuzz
 * harness link that file without the rest of core.
 */

#ifndef FNL_ENV_H
#define FNL_ENV_H

#include "core/compiler.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(__linux__)
#include <sys/auxv.h>
#elif !defined(_WIN32)
#include <unistd.h>
#endif

/* Whether this process has more privilege than its caller. By its file --
 * setuid, setgid, a file capability -- which Linux's auxiliary vector says,
 * as secure_getenv() reads it, and FreeBSD and macOS have issetugid() for;
 * on Windows by the consent prompt, where a program is raised with the
 * environment of its user's registry, which needs no consent to write. */
#if defined(_WIN32)
bool env_privileged(void); /* env.c */
#else
static inline bool env_privileged(void)
{
#if defined(__linux__)
	return getauxval(AT_SECURE) != 0;
#elif defined(__APPLE__) || defined(__FreeBSD__)
	return issetugid() != 0;
#else
	return false;
#endif
}
#endif

/* getenv(), and NULL in such a process: for a variable that names a file, a
 * directory or a socket, has something loaded or printed, or changes the
 * machine. One that only chooses among what the program has -- a backend, a
 * GPU, a rate -- is read with getenv(). */
static inline const char *env_get(const char *name)
{
	return env_privileged() ? NULL : getenv(name);
}

/* ---- the library's files in the user's cache directory ----- env.c ------
 *
 * The GPU ranking (rank.c) and the Vulkan pipeline cache (pipeline.c). What
 * is read back steers the program and is handed to a driver, and both go by
 * names anybody can work out: so each is this user's or is passed over,
 * which is also what a program run as root with its user's HOME kept finds.
 * They are in a directory `fenestal` there, which is asked whose it is once it
 * is open and is then held, each name in it taken from it: a path looked up
 * again leads wherever a link put there since does, and for root any
 * directory of the system is its own. Windows has no owner to ask here, and
 * its directory is the user's own. errno says why where one of them fails. */

/* The longest name of a file there, its terminator included. */
#define ENV_CACHE_NAME_MAX 160

/* Where the file `name` goes, for the log, its directory made; false where
 * there is none to be had. */
bool env_cache_path(const char *name, char *out, size_t size);
/* The file, open to be read as bytes, or NULL. */
FILE *env_cache_open(const char *name);

/* A file to take its place, written by `f`. */
typedef struct {
	FILE *f;
#if defined(_WIN32)
	char path[1024], tmp[1100];
#else
	int dir; /* held until the move */
	char name[ENV_CACHE_NAME_MAX], tmp[ENV_CACHE_NAME_MAX + 48];
#endif
} EnvCacheNew;

/* One made beside it under a name of this call's own, and then closed and
 * moved over it, so that a reader finds the old file or the new one and never
 * part of either. Every one created is committed: a file that does not get
 * there is removed by it. */
bool env_cache_create(EnvCacheNew *n, const char *name);
bool env_cache_commit(EnvCacheNew *n);

#endif /* FNL_ENV_H */
