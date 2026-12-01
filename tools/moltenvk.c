/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * MoltenVK, Vulkan on Metal, beside the programs of a macos tree --
 * moltenvk.py in C.
 *
 *     moltenvk --fetch          # download, check, unpack
 *     moltenvk --into <tree>    # and put it in a tree
 *     moltenvk --status         # where it is, or that it is not
 *
 * A Mac has no Vulkan of its own. MoltenVK implements it on Metal, with no
 * loader between: the library opens it from beside the program
 * (@executable_path, src/renderer/vulkan/vk_load.c). The one dylib beside
 * the programs is all there is to ship. One release, pinned by its
 * archive's SHA-256: a download that does not match is refused and
 * removed. Kept under ~/.local/state/fenestal, so it survives
 * `rm -rf build`; build.sh puts the dylib and its licence into every macos
 * tree with --into.
 */
#include "fetchlib.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define VERSION "1.4.2"
#define ARCHIVE "MoltenVK-macos.tar"
#define URL                                                                \
	"https://github.com/KhronosGroup/MoltenVK/releases/download/v"      \
	VERSION "/" ARCHIVE
#define SHA256                                                             \
	"f95765a6229cb7b915990a2890ce12ebe36a730b021545d3d52ae69ce4c4024e"

/* The dynamic library, universal, and the licence it travels under. */
#define DYLIB_MEMBER \
	"MoltenVK/MoltenVK/dynamic/dylib/macOS/libMoltenVK.dylib"
#define LICENCE_MEMBER "MoltenVK/LICENSE"

static char  *home, *unpacked;
static char   dylib[4096], licence[4096];

static void paths(void)
{
	char *state = fetch_state();
	home        = malloc(4096);
	unpacked    = malloc(4096);
	if (!home || !unpacked) {
		fprintf(stderr, "moltenvk: out of memory\n");
		exit(1);
	}
	snprintf(home, 4096, "%s/moltenvk/%s", state, VERSION);
	snprintf(unpacked, 4096, "%s/x", home);
	snprintf(dylib, sizeof dylib, "%s/%s", unpacked, DYLIB_MEMBER);
	snprintf(licence, sizeof licence, "%s/%s", unpacked, LICENCE_MEMBER);
	free(state);
}

static bool ready(void)
{
	return fetch_isfile(dylib) && fetch_isfile(licence);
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

/* The two members asked for by name, into a directory of their own: the
 * archive is data. */
static void extract(const char *archive)
{
	Tar *t = fetch_tar_open(archive, TAR_PLAIN);
	if (!t) {
		fprintf(stderr, "moltenvk: %s: cannot open it\n", archive);
		exit(1);
	}
	while (fetch_tar_next(t)) {
		const char *name = fetch_tar_name(t);
		if (strcmp(name, DYLIB_MEMBER) && strcmp(name, LICENCE_MEMBER))
			continue;
		if (!fetch_tar_isreg(t))
			continue;
		bool  under = false;
		char *dest  = fetch_dest_raw(unpacked, name, &under);
		if (!under || !dest) {
			fprintf(stderr,
					"moltenvk: %s names a path outside %s\n", name,
					unpacked);
			fetch_tar_close(t);
			exit(1);
		}
		mkdir_parents(dest);
		FILE *f = fopen(dest, "wb");
		if (!f || !fetch_tar_to_file(t, f)) {
			fprintf(stderr, "moltenvk: %s: cannot unpack it\n",
					archive);
			if (f)
				fclose(f);
			free(dest);
			fetch_tar_close(t);
			exit(1);
		}
		fclose(f);
		chmod(dest, fetch_tar_mode(t));
		free(dest);
	}
	if (!fetch_tar_close(t)) {
		fprintf(stderr, "moltenvk: %s: cannot unpack it\n", archive);
		exit(1);
	}
}

static void fetch(void)
{
	fetch_mkdir_p(unpacked);
	char archive[4096];
	snprintf(archive, sizeof archive, "%s/%s", home, ARCHIVE);
	char got[65] = "";
	if (!fetch_isfile(archive) ||
		!fetch_sha256(archive, got) || strcmp(got, SHA256)) {
		fprintf(stderr, "moltenvk: downloading %s\n", URL);
		fflush(stderr);
		if (!fetch_download(URL, archive)) {
			fprintf(stderr, "moltenvk: %s: download failed\n", URL);
			exit(1);
		}
	}
	if (!fetch_sha256(archive, got)) {
		fprintf(stderr, "moltenvk: %s: cannot read it\n", archive);
		exit(1);
	}
	if (strcmp(got, SHA256)) {
		unlink(archive);
		fprintf(stderr,
				"moltenvk: %s has SHA-256 %s, not the pinned %s; "
				"removed\n",
				ARCHIVE, got, SHA256);
		exit(1);
	}
	extract(archive);
	printf("MoltenVK %s: %s\n", VERSION, dylib);
}

/* A plain copy of the bytes, as shutil.copyfile: the mode is the new
 * file's own, not the source's. */
static bool copyfile(const char *src, const char *dst)
{
	FILE *in = fopen(src, "rb");
	if (!in)
		return false;
	FILE *out = fopen(dst, "wb");
	if (!out) {
		fclose(in);
		return false;
	}
	char buf[65536];
	bool ok = true;
	for (;;) {
		const size_t got = fread(buf, 1, sizeof buf, in);
		if (got > 0 && fwrite(buf, 1, got, out) != got) {
			ok = false;
			break;
		}
		if (got < sizeof buf) {
			if (ferror(in))
				ok = false;
			break;
		}
	}
	fclose(in);
	if (fclose(out) != 0)
		ok = false;
	return ok;
}

static void into(const char *tree)
{
	if (!ready())
		fetch();
	const char *srcs[2] = { dylib, licence };
	const char *names[2] = { "libMoltenVK.dylib",
							 "MoltenVK-LICENSE.txt" };
	for (int i = 0; i < 2; i++) {
		char dst[4096];
		snprintf(dst, sizeof dst, "%s/%s", tree, names[i]);
		char a[65], b[65];
		if (fetch_isfile(dst) && fetch_sha256(dst, a) &&
			fetch_sha256(srcs[i], b) && !strcmp(a, b))
			continue;
		if (!copyfile(srcs[i], dst)) {
			fprintf(stderr, "moltenvk: %s: cannot write it\n", dst);
			exit(1);
		}
	}
}

int main(int argc, char **argv)
{
	paths();
	bool        want_fetch = false;
	const char *into_tree  = NULL;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--fetch")) {
			want_fetch = true;
		} else if (!strcmp(argv[i], "--into")) {
			if (i + 1 >= argc) {
				fprintf(stderr,
						"moltenvk: error: argument --into: "
						"expected one argument\n");
				return 2;
			}
			into_tree = argv[++i];
		} else if (!strncmp(argv[i], "--into=", 7)) {
			into_tree = argv[i] + 7;
		} else if (!strcmp(argv[i], "--status")) {
			/* the default */
		} else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
			printf("usage: moltenvk [-h] [--fetch] [--into TREE] "
				   "[--status]\n");
			return 0;
		} else {
			fprintf(stderr,
					"usage: moltenvk [-h] [--fetch] [--into TREE] "
					"[--status]\n"
					"moltenvk: error: unrecognized arguments: %s\n",
					argv[i]);
			return 2;
		}
	}
	if (into_tree) {
		into(into_tree);
		return 0;
	}
	if (want_fetch) {
		fetch();
		return 0;
	}
	printf("MoltenVK %s: %s\n", VERSION,
		   ready() ? dylib : "not fetched -- --fetch");
	return ready() ? 0 : 1;
}
