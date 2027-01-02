/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Microsoft's DirectX shader compiler, for the Windows trees.
 *
 *     dxc --fetch     # download, check, unpack
 *     dxc --path      # the dxc to run, fetched first if need be
 *     dxc --status    # where it is, or that it is not
 *
 * Direct3D 12 loads DXIL, and only DXIL a validator has signed unless the
 * machine is in developer mode. Both releases carry the validator
 * (lib/libdxil.so, or bin/x64/dxil.dll), so what dxc compiles comes out
 * signed. No distribution packages it, so one release is fetched, pinned
 * by its archive's SHA-256 -- a download that does not match is refused --
 * and kept under ~/.local/state/fenestal, which survives `rm -rf build`.
 * The build runs it as a tool and links nothing of it.
 *
 * The Linux asset alone: this is a tool of a Linux host's tree, and fetchlib
 * downloads nothing on Windows, where a build names its own dxc by FNL_DXC.
 */
#include "fetchlib.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define VERSION "1.9.2609"
#define ARCHIVE "linux_dxc_2026_09_28.x86_x64.tar.gz"
#define SHA256                                                             \
	"96faadc7f5c282d2ffda49804beb4c3ee38127bc252b723234e3c5cdf7aa39a1"
#define URL                                                                \
	"https://github.com/microsoft/DirectXShaderCompiler/releases/"       \
	"download/v" VERSION "/" ARCHIVE

static char *home, *unpacked;
static char dxc_path[4096], validator[4096];

static void paths(void)
{
	char *state = fetch_state();
	home        = malloc(4096);
	if (!home) {
		fprintf(stderr, "dxc: out of memory\n");
		exit(1);
	}
	snprintf(home, 4096, "%s/dxc/%s", state, VERSION);
	unpacked = malloc(4096);
	if (!unpacked) {
		fprintf(stderr, "dxc: out of memory\n");
		exit(1);
	}
	snprintf(unpacked, 4096, "%s/x", home);
	snprintf(dxc_path, sizeof dxc_path, "%s/bin/dxc", unpacked);
	snprintf(validator, sizeof validator, "%s/lib/libdxil.so", unpacked);
	free(state);
}

static bool ready(void)
{
	return fetch_isfile(dxc_path) && fetch_isfile(validator);
}

static void mkdir_parents(const char *path)
{
	char buf[4096];
	snprintf(buf, sizeof buf, "%s", path);
	char *slash = strrchr(buf, '/');
	if (!slash)
		return;
	*slash = '\0';
	fetch_mkdir_p(buf);
}

static bool extract(const char *archive, const char *into)
{
	Tar *t = fetch_tar_open(archive, TAR_GZ);
	if (!t)
		return false;
	bool ok = true;
	while (fetch_tar_next(t)) {
		const char *name = fetch_tar_name(t);
		const char *p    = name;
		while (*p == '.' || *p == '/')
			p++;
		const char *slash = strchr(p, '/');
		const size_t first = slash ? (size_t)(slash - p) : strlen(p);
		const bool want = (first == 3 && !strncmp(p, "bin", 3)) ||
						  (first == 3 && !strncmp(p, "lib", 3));
		if (!want)
			continue;
		if (!fetch_tar_isreg(t) && !fetch_tar_isdir(t))
			continue;
		bool  under = false;
		char *dest  = fetch_dest_raw(into, name, &under);
		if (!under || !dest) {
			fprintf(stderr, "dxc: %s names a path outside %s\n",
					name, into);
			free(dest);
			ok = false;
			break;
		}
		if (fetch_tar_isdir(t)) {
			fetch_mkdir_p(dest);
			chmod(dest, fetch_tar_mode(t));
		} else {
			mkdir_parents(dest);
			unlink(dest);
			FILE *f = fopen(dest, "wb");
			if (!f) {
				ok = false;
			} else {
				if (!fetch_tar_to_file(t, f))
					ok = false;
				fchmod(fileno(f), fetch_tar_mode(t));
				if (fclose(f) != 0)
					ok = false;
			}
		}
		free(dest);
		if (!ok)
			break;
	}
	if (!fetch_tar_close(t))
		ok = false;
	return ok;
}

/* Unpacked beside its place and moved there whole: ready() and CMake's own
 * test ask only whether two files of it are there, which an unpack cut short
 * can have left truncated. */
static void fetch(void)
{
	char archive[4096];
	snprintf(archive, sizeof archive, "%s/%s", home, ARCHIVE);
	char got[65] = "";
	if (!fetch_isfile(archive) ||
		!fetch_sha256(archive, got) || strcmp(got, SHA256)) {
		fprintf(stderr, "dxc: downloading %s\n", URL);
		fflush(stderr);
		if (!fetch_download(URL, archive)) {
			fprintf(stderr, "dxc: %s: download failed\n", URL);
			exit(1);
		}
	}
	if (!fetch_sha256(archive, got)) {
		fprintf(stderr, "dxc: %s: cannot read it\n", archive);
		exit(1);
	}
	if (strcmp(got, SHA256)) {
		unlink(archive);
		fprintf(stderr,
				"dxc: %s has SHA-256 %s, not the pinned %s; removed\n",
				ARCHIVE, got, SHA256);
		exit(1);
	}
	char part[4096 + 8];
	snprintf(part, sizeof part, "%s.part", unpacked);
	fetch_rm_rf(part);
	fetch_mkdir_p(part);
	if (!extract(archive, part)) {
		fprintf(stderr, "dxc: %s: cannot unpack it\n", archive);
		fetch_rm_rf(part);
		exit(1);
	}
	fetch_rm_rf(unpacked);
	if (rename(part, unpacked) != 0) {
		fprintf(stderr, "dxc: cannot move %s to %s: %s\n", part, unpacked,
				strerror(errno));
		exit(1);
	}
}

int main(int argc, char **argv)
{
	paths();
	bool want_fetch = false, want_path = false;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--fetch")) {
			want_fetch = true;
		} else if (!strcmp(argv[i], "--path")) {
			want_path = true;
		} else if (!strcmp(argv[i], "--status")) {
			/* the default */
		} else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
			printf("usage: dxc [-h] [--fetch] [--path] [--status]\n");
			return 0;
		} else {
			fprintf(stderr,
					"usage: dxc [-h] [--fetch] [--path] [--status]\n"
					"dxc: error: unrecognized arguments: %s\n",
					argv[i]);
			return 2;
		}
	}
	if (want_fetch || (want_path && !ready())) {
		const int lock = fetch_lock(home);
		if (want_fetch || !ready())
			fetch();
		if (lock >= 0)
			close(lock);
	}
	if (want_path) {
		printf("%s\n", dxc_path);
		return 0;
	}
	printf("dxc %s: %s\n", VERSION,
		   ready() ? unpacked : "not fetched -- --fetch");
	return ready() ? 0 : 1;
}
