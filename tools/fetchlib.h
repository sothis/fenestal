/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * What the fetch tools share: the XDG state directory the pinned archives
 * live under, a download through the first downloader the host has, the
 * archive's SHA-256, a tar stream read member by member, and the paths a
 * member may land at. tools/dxc.c, msvc_sdk.c, freebsd_sysroot.c,
 * moltenvk.c and macos_sdk.c are the scripts' work with these.
 *
 * Downloads are a subprocess -- curl, wget or fetch -- as every library
 * that is not the system's would be: the tree adds no link-line entry for
 * one. Decompression is gzip, xz or zstd's own program for the same
 * reason, and the tar reader is here rather than a tar subprocess's because
 * the members' places and modes are the tool's to decide.
 */
#ifndef FNL_FETCHLIB_H
#define FNL_FETCHLIB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

/* $XDG_STATE_HOME or ~/.local/state, then /fenestal: malloc'ed. */
char *fetch_state(void);

void fetch_mkdir_p(const char *path);
/* rm -rf: what is there, and nothing said when it is not. */
void fetch_rm_rf(const char *path);
bool fetch_isfile(const char *path);
bool fetch_isdir(const char *path);
/* The file's bytes, malloc'ed; NULL when it is not there. */
char *fetch_read(const char *path, size_t *n);

/* The archive's SHA-256, lowercase hex, or false when it cannot be read. */
bool fetch_sha256(const char *path, char out[65]);

/* `url` into `path`, through `path.part`: curl, wget or fetch, whichever
 * the host has. False when it did not arrive. */
bool fetch_download(const char *url, const char *path);

/* `dir`, made, and this process alone at work in it until the descriptor is
 * closed or the process ends: two builds want the same thing at once and would
 * share its `.part`, so the second waits here, and then asks again whether it
 * is there. -1 where the file system keeps no locks, and both go on. */
int fetch_lock(const char *dir);

/* argv, its stdio the caller's, waited: its status, or 127 for an exec
 * that failed. The _in forms run it in `cwd`. */
int fetch_run(const char *const *argv);
int fetch_run_in(const char *cwd, const char *const *argv);
/* argv's stdout, and its status. */
int fetch_capture(const char *const *argv, char **out, size_t *outn);
int fetch_capture_in(const char *cwd, const char *const *argv, char **out,
					 size_t *outn);

/* A tar archive, by path and its compression, or by the command whose
 * stdout is one (ssh's, for macos_sdk.c). */
typedef enum {
	TAR_PLAIN,
	TAR_GZ,
	TAR_XZ,
	TAR_ZST,
} TarComp;

typedef struct Tar Tar;

Tar *fetch_tar_open(const char *path, TarComp comp);
Tar *fetch_tar_open_cmd(const char *const *argv);
/* The next header: false at the end or on a broken archive. */
bool fetch_tar_next(Tar *t);
const char *fetch_tar_name(const Tar *t);
const char *fetch_tar_link(const Tar *t);
/* '0' or '\0' a file, '5' a directory, '2' a symlink, '1' a hard link;
 * every other letter as itself. */
char     fetch_tar_type(const Tar *t);
unsigned fetch_tar_mode(const Tar *t);
uint64_t fetch_tar_size(const Tar *t);
bool     fetch_tar_isreg(const Tar *t);
bool     fetch_tar_isdir(const Tar *t);
bool     fetch_tar_issym(const Tar *t);
bool     fetch_tar_islnk(const Tar *t);
/* The current member's data, or as much as fits; the rest is skipped by
 * fetch_tar_next(). */
size_t fetch_tar_read(Tar *t, void *buf, size_t n);
bool   fetch_tar_to_file(Tar *t, FILE *f);
/* The stream ended, and the program behind it waited: false where either
 * failed. */
bool fetch_tar_close(Tar *t);

/* `root` joined with a member's name as os.path.realpath(os.path.join(root,
 * name.lstrip("./").lstrip("/"))) has it, refused when that is outside
 * `root` -- an archive is data. malloc'ed; NULL when refused, with `*ok`
 * false; the caller frees. */
char *fetch_dest(const char *root, const char *name, bool *ok);
/* The same where the archive's own extractor is what reads it (tar's
 * strips a leading '/', and nothing else): a name beginning with '.' keeps
 * it. */
char *fetch_dest_raw(const char *root, const char *name, bool *ok);

/* Path of `path` relative to `base`, as os.path.relpath. */
char *fetch_relpath(const char *base, const char *path);

/* A file copied whole, its mode and times with it. */
bool fetch_copy(const char *src, const char *dst);
/* A directory tree copied, symlinks as links. */
bool fetch_copytree(const char *src, const char *dst);

#endif /* FNL_FETCHLIB_H */
