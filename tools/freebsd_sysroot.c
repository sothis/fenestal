/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The FreeBSD sysroot the freebsd tree is cross-compiled against.
 *
 *     freebsd_sysroot --fetch    # download and unpack
 *     freebsd_sysroot --path     # where it is, for build.sh
 *     freebsd_sysroot --status   # which, or that it is not
 *
 * The FreeBSD tree is built on Linux by clang, as the macOS one is: the
 * base system's headers and libraries from the release's base.txz, and the
 * ports the build reads headers and pkg-config files from, fetched from
 * the release's own package repository. Everything is pinned, the base
 * tarball and the repository's index alike, and each package against the
 * hash the index gives it, so a download that does not match is refused
 * rather than unpacked. Kept under ~/.local/state/fenestal, which survives
 * `rm -rf build`.
 *
 * The base needs no unpacking of the whole tarball: only the directories a
 * compiler and a linker read are taken out of it. The xz and zstd streams
 * are decompressed by their own programs and read here, as the tar is.
 */
#include "fetchlib.h"
#include "json.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define VERSION "15.1"
#define ARCH "amd64"
#define ABI "FreeBSD:15:" ARCH

#define RELEASE "https://download.freebsd.org/releases/" ARCH "/" VERSION \
				"-RELEASE"
#define BASE "base.txz"
#define BASE_SHA256                                                        \
	"3768988b151c20f965679062b065c63a977d6bbb9f47fd83695ec2c40790c18f"
#define REPO "https://pkg.freebsd.org/" ABI "/release_1"
#define INDEX "packagesite.pkg"
#define INDEX_SHA256                                                       \
	"cfbd9c50689ffd3f70971634e85017ae5aa268ba8cac361014ad1cfdd955b9e2"

/* What the build reads: the window servers', the Vulkan headers' and the
 * DRM's, each a port's. PipeWire's the library never reads: a consumer
 * cross-built on this sysroot does, for its sound (hourglass opens
 * libpipewire with dlopen and needs only its headers), and without them it
 * would build with no sound where its native build has it. */
static const char *const PACKAGES[] = { "wayland", "libxcb", "libdrm",
										"vulkan-headers", "pipewire" };
/* Of the base tarball, the directories a compile and a link read. */
static const char *const BASE_PATHS[] = { "usr/include", "usr/lib", "lib",
										  "usr/libdata" };
/* A package added to PACKAGES wants a marker of its own here: a root fetched
 * before it is otherwise whole, and is fetched again only where one is
 * missing. */
static const char *const MARKERS[] = {
	"usr/include/sys/event.h", "usr/lib/crt1.o",
	"usr/lib/libc.so",         "usr/local/include/wayland-client.h",
	"usr/local/libdata/pkgconfig/xcb.pc",
	"usr/local/include/pipewire-0.3/pipewire/pipewire.h",
};

static char *home;
static char  root[4096], cache[4096];
/* Stands from a fetch's first unpacking to its last: the markers are there
 * before the last packages are, and a fetch that died between them left a root
 * that looks whole. A mark of the unfinished rather than of the finished, so
 * that a root with neither is still one. */
static char  fetching[4200];

static void paths(void)
{
	char *state = fetch_state();
	home        = malloc(4096);
	if (!home) {
		fprintf(stderr, "freebsd_sysroot: out of memory\n");
		exit(1);
	}
	snprintf(home, 4096, "%s/freebsd-sysroot/%s", state, VERSION);
	snprintf(root, sizeof root, "%s/root", home);
	snprintf(cache, sizeof cache, "%s/cache", home);
	snprintf(fetching, sizeof fetching, "%.4000s/fetching", home);
	free(state);
}

static bool ready(void)
{
	struct stat mark;
	if (lstat(fetching, &mark) == 0)
		return false;
	for (size_t i = 0; i < sizeof MARKERS / sizeof MARKERS[0]; i++) {
		char p[4200];
		struct stat st;
		snprintf(p, sizeof p, "%s/%s", root, MARKERS[i]);
		if (lstat(p, &st) != 0)
			return false;
	}
	return true;
}

/* `url` to `path` unless it is there whole: a download that does not match
 * its pin is refused. */
static void get(const char *url, const char *path, const char *sha)
{
	char got[65];
	if (fetch_isfile(path) && fetch_sha256(path, got) &&
		!strcmp(got, sha))
		return;
	fprintf(stderr, "freebsd_sysroot: downloading %s\n", url);
	fflush(stderr);
	if (!fetch_download(url, path)) {
		fprintf(stderr, "freebsd_sysroot: %s: download failed\n", url);
		exit(1);
	}
	if (!fetch_sha256(path, got)) {
		fprintf(stderr, "freebsd_sysroot: %s: cannot read it\n", path);
		exit(1);
	}
	if (strcmp(got, sha)) {
		unlink(path);
		fprintf(stderr,
				"freebsd_sysroot: %s has SHA-256 %s, not the pinned %s\n",
				url, got, sha);
		exit(1);
	}
}

static void dirname_of(const char *path, char *out, size_t on)
{
	snprintf(out, on, "%s", path);
	char *slash = strrchr(out, '/');
	if (!slash) {
		snprintf(out, on, ".");
		return;
	}
	*slash = '\0';
}

/* The lstrip("./") of a member's name. */
static const char *member_path(const char *name)
{
	const char *p = name;
	while (*p == '.' || *p == '/')
		p++;
	return p;
}

/* One member of an archive at its place under the sysroot: a file, a
 * directory, a hard link or a link. */
static void place(Tar *t)
{
	const char *name = fetch_tar_name(t);
	bool        under = false;
	char       *dest = fetch_dest(root, name, &under);
	char        dir[8300];
	if (!under || !dest) {
		fprintf(stderr, "freebsd_sysroot: %s names a path outside %s\n",
				name, root);
		exit(1);
	}
	dirname_of(dest, dir, sizeof dir);
	if (fetch_tar_islnk(t)) {
		bool  tunder = false;
		char *target = fetch_dest(root, fetch_tar_link(t), &tunder);
		fetch_mkdir_p(dir);
		unlink(dest);
		/* A link whose target is not there is written from the data the
		 * archive holds for it, and where it holds none is an error: an
		 * empty file in its place is found by a link step much later. */
		if (!tunder || !target || link(target, dest) != 0) {
			if (fetch_tar_size(t) == 0) {
				fprintf(stderr,
						"freebsd_sysroot: %s links to %s, which is not "
						"there\n",
						dest, fetch_tar_link(t));
				exit(1);
			}
			FILE *f = fopen(dest, "wb");
			bool  ok = f && fetch_tar_to_file(t, f);
			if (f) {
				fchmod(fileno(f), fetch_tar_mode(t));
				if (fclose(f) != 0)
					ok = false;
			}
			if (!ok) {
				fprintf(stderr, "freebsd_sysroot: %s: cannot write "
								"it\n",
						dest);
				exit(1);
			}
		}
		free(target);
	} else if (fetch_tar_issym(t)) {
		/* An absolute target would resolve on the host, outside the
		 * sysroot: rewritten relative to the sysroot's copy of it. */
		const char *ln = fetch_tar_link(t);
		char        target[8300];
		if (ln[0] == '/') {
			char full[8300];
			snprintf(full, sizeof full, "%s/%s", root, ln + 1);
			char *rel = fetch_relpath(dir, full);
			snprintf(target, sizeof target, "%s", rel);
			free(rel);
		} else {
			snprintf(target, sizeof target, "%s", ln);
		}
		fetch_mkdir_p(dir);
		unlink(dest);
		if (symlink(target, dest) != 0) {
			fprintf(stderr, "freebsd_sysroot: %s: cannot link it\n",
					dest);
			exit(1);
		}
	} else if (fetch_tar_isdir(t)) {
		fetch_mkdir_p(dest);
	} else {
		fetch_mkdir_p(dir);
		/* Unlinked first: a fetch again over a root keeps the archive's
		 * modes, base's 0444 among them, and a read-only file cannot be
		 * opened to write. */
		unlink(dest);
		FILE *f = fopen(dest, "wb");
		bool  ok = f && fetch_tar_to_file(t, f);
		if (f) {
			fchmod(fileno(f), fetch_tar_mode(t));
			if (fclose(f) != 0)
				ok = false;
		}
		if (!ok) {
			fprintf(stderr, "freebsd_sysroot: %s: cannot write it\n",
					dest);
			exit(1);
		}
	}
	free(dest);
}

static bool base_path(const char *name)
{
	const char *p = member_path(name);
	for (size_t i = 0; i < sizeof BASE_PATHS / sizeof BASE_PATHS[0]; i++) {
		const size_t l = strlen(BASE_PATHS[i]);
		if (!strncmp(p, BASE_PATHS[i], l) &&
			(p[l] == '\0' || p[l] == '/'))
			return true;
	}
	return false;
}

static void unpack_base(const char *archive)
{
	Tar *t = fetch_tar_open(archive, TAR_XZ);
	if (!t) {
		fprintf(stderr, "freebsd_sysroot: %s: cannot open it\n",
				archive);
		exit(1);
	}
	while (fetch_tar_next(t)) {
		const char *name = fetch_tar_name(t);
		if (!base_path(name))
			continue;
		if (!fetch_tar_isreg(t) && !fetch_tar_issym(t) &&
			!fetch_tar_islnk(t) && !fetch_tar_isdir(t))
			continue;
		place(t);
	}
	if (!fetch_tar_close(t)) {
		fprintf(stderr, "freebsd_sysroot: %s: cannot unpack it\n",
				archive);
		exit(1);
	}
}

static void unpack_package(const char *archive)
{
	Tar *t = fetch_tar_open(archive, TAR_ZST);
	if (!t) {
		fprintf(stderr, "freebsd_sysroot: %s: cannot open it\n",
				archive);
		exit(1);
	}
	while (fetch_tar_next(t)) {
		const char *name = fetch_tar_name(t);
		if (!fetch_tar_isreg(t))
			continue;
		if (*member_path(name) == '+')
			continue;
		place(t);
	}
	if (!fetch_tar_close(t)) {
		fprintf(stderr, "freebsd_sysroot: %s: cannot unpack it\n",
				archive);
		exit(1);
	}
}

/* The repository's index, read whole: each line a JSON object. */
static char *index_text(const char *archive)
{
	Tar *t = fetch_tar_open(archive, TAR_ZST);
	if (!t) {
		fprintf(stderr, "freebsd_sysroot: %s: cannot open it\n",
				archive);
		exit(1);
	}
	char *text = NULL;
	while (fetch_tar_next(t)) {
		if (strcmp(fetch_tar_name(t), "packagesite.yaml"))
			continue;
		const uint64_t sz = fetch_tar_size(t);
		text              = malloc((size_t)sz + 1);
		if (!text) {
			fprintf(stderr, "freebsd_sysroot: out of memory\n");
			exit(1);
		}
		size_t got = 0;
		while (got < sz) {
			const size_t r = fetch_tar_read(t, text + got,
											(size_t)sz - got);
			if (r == 0)
				break;
			got += r;
		}
		text[got] = '\0';
		break;
	}
	fetch_tar_close(t);
	if (!text) {
		fprintf(stderr, "freebsd_sysroot: the index has no "
						"packagesite.yaml\n");
		exit(1);
	}
	return text;
}

typedef struct {
	char  *name, *path, *sum, *version;
	char **deps;
	int    ndeps;
} Pkg;

/* A string of the index's, or none: the exit is the only answer an
 * allocation failure has here, and a name that might be NULL is one the
 * analyser has to follow through every lookup. */
static char *xstrdup(const char *s)
{
	char *c = strdup(s);
	if (!c) {
		fprintf(stderr, "freebsd_sysroot: out of memory\n");
		exit(1);
	}
	return c;
}

/* Each package on the heap, and the index's array pointing at it: a struct
 * copied into a growing array is a copy the analyser cannot follow, and
 * every string inside it then reads as leaked. */
static Pkg **known;
static int   nknown;

static int find_pkg_at(const char *name)
{
	for (int i = 0; i < nknown; i++)
		if (!strcmp(known[i]->name, name))
			return i;
	return -1;
}

static Pkg *find_pkg(const char *name)
{
	const int at = find_pkg_at(name);
	return at < 0 ? NULL : known[at];
}

static void read_index(const char *archive)
{
	char *text = index_text(archive);
	const char *p = text;
	while (*p) {
		const char *nl = strchr(p, '\n');
		const size_t l = nl ? (size_t)(nl - p) : strlen(p);
		if (l) {
			char  line[65536];
			char  err[256];
			JVal *d;
			if (l >= sizeof line) {
				fprintf(stderr, "freebsd_sysroot: the index is not "
								"readable: %s\n",
						"a line too long");
				exit(1);
			}
			memcpy(line, p, l);
			line[l] = '\0';
			d       = json_parse(line, err, sizeof err);
			if (!d) {
				fprintf(stderr, "freebsd_sysroot: the index is not "
								"readable: %s\n",
						err);
				exit(1);
			}
			JVal *name = json_get(d, "name");
			if (name && name->kind == JSTR && !find_pkg(name->str)) {
				Pkg *pk = calloc(1, sizeof *pk);
				if (!pk) {
					fprintf(stderr,
							"freebsd_sysroot: out of memory\n");
					exit(1);
				}
				pk->name = xstrdup(name->str);
				JVal *v;
				if ((v = json_get(d, "path")) && v->kind == JSTR)
					pk->path = xstrdup(v->str);
				if ((v = json_get(d, "sum")) && v->kind == JSTR)
					pk->sum = xstrdup(v->str);
				if ((v = json_get(d, "version")) &&
					v->kind == JSTR)
					pk->version = xstrdup(v->str);
				JVal *deps = json_get(d, "deps");
				if (deps && deps->kind == JOBJ) {
					pk->deps = malloc((size_t)deps->n *
									  sizeof *pk->deps);
					if (!pk->deps) {
						fprintf(stderr, "freebsd_sysroot: out "
										"of memory\n");
						exit(1);
					}
					for (int i = 0; i < deps->n; i++)
						pk->deps[i] = xstrdup(deps->keys[i]);
					pk->ndeps = deps->n;
				}
				Pkg **q = realloc(known, ((size_t)nknown + 1) *
											sizeof *known);
				if (!q) {
					fprintf(stderr,
							"freebsd_sysroot: out of memory\n");
					exit(1);
				}
				known           = q;
				known[nknown++] = pk;
			}
			json_free(d);
		}
		p = nl ? nl + 1 : p + l;
	}
	free(text);
}

static int pkg_cmp(const void *a, const void *b)
{
	const Pkg *x = *(Pkg *const *)a;
	const Pkg *y = *(Pkg *const *)b;
	return strcmp(x->name, y->name);
}

static void fetch(void)
{
	fetch_mkdir_p(cache);
	fetch_mkdir_p(root);
	char base[8300], index[8300];
	snprintf(base, sizeof base, "%s/%s", cache, BASE);
	snprintf(index, sizeof index, "%s/%s", cache, INDEX);
	{
		char url[8300];
		snprintf(url, sizeof url, "%s/%s", RELEASE, BASE);
		get(url, base, BASE_SHA256);
		snprintf(url, sizeof url, "%s/%s", REPO, INDEX);
		get(url, index, INDEX_SHA256);
	}
	FILE *mark = fopen(fetching, "wb");
	if (!mark) {
		fprintf(stderr, "freebsd_sysroot: %s: cannot write it\n", fetching);
		exit(1);
	}
	fclose(mark);
	unpack_base(base);
	read_index(index);

	/* The closure, from PACKAGES by name. */
	Pkg **seen = NULL;
	int   nseen = 0;
	{
		char **stack = malloc(sizeof *stack * 4096);
		int    sp = 0, scap = 4096;
		int   *done  = calloc((size_t)nknown, sizeof *done);
		if (!stack || !done) {
			fprintf(stderr, "freebsd_sysroot: out of memory\n");
			exit(1);
		}
		for (size_t i = 0; i < sizeof PACKAGES / sizeof PACKAGES[0];
			 i++)
			stack[sp++] = xstrdup(PACKAGES[i]);
		while (sp) {
			char *n = stack[--sp];
			const int at = find_pkg_at(n);
			if (at < 0) {
				fprintf(stderr,
						"freebsd_sysroot: the repository has no %s\n",
						n);
				exit(1);
			}
			Pkg *pk = known[at];
			if (done[at]) {
				free(n);
				continue;
			}
			done[at] = 1;
			free(n);
			seen = realloc(seen, ((size_t)nseen + 1) * sizeof *seen);
			if (!seen) {
				fprintf(stderr, "freebsd_sysroot: out of memory\n");
				exit(1);
			}
			seen[nseen++] = pk;
			for (int i = 0; i < pk->ndeps; i++) {
				if (sp == scap) {
					scap *= 2;
					stack = realloc(stack,
									(size_t)scap * sizeof *stack);
					if (!stack) {
						fprintf(stderr, "freebsd_sysroot: out "
										"of memory\n");
						exit(1);
					}
				}
				stack[sp++] = xstrdup(pk->deps[i]);
			}
		}
		free(stack);
		free(done);
	}
	if (nseen > 1)
		qsort(seen, (size_t)nseen, sizeof *seen, pkg_cmp);
	for (int i = 0; i < nseen; i++) {
		Pkg  *pk = seen[i];
		char  url[8300], archive[8300];
		const char *slash = pk->path ? strrchr(pk->path, '/') : NULL;
		snprintf(url, sizeof url, "%s/%s", REPO,
				 pk->path ? pk->path : "");
		snprintf(archive, sizeof archive, "%s/%s", cache,
				 slash ? slash + 1 : (pk->path ? pk->path : ""));
		get(url, archive, pk->sum ? pk->sum : "");
		fprintf(stderr, "freebsd_sysroot: %s %s\n", pk->name,
				pk->version ? pk->version : "");
		fflush(stderr);
		unpack_package(archive);
	}
	if (unlink(fetching) != 0 || !ready()) {
		fprintf(stderr,
				"freebsd_sysroot: %s is not whole after unpacking\n",
				root);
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
			printf("usage: freebsd_sysroot [-h] [--fetch] [--path] "
				   "[--status]\n");
			return 0;
		} else {
			fprintf(stderr,
					"usage: freebsd_sysroot [-h] [--fetch] [--path] "
					"[--status]\n"
					"freebsd_sysroot: error: unrecognized arguments: "
					"%s\n",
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
		printf("%s\n", root);
		return 0;
	}
	printf("FreeBSD %s %s: %s\n", VERSION, ABI,
		   ready() ? root : "not fetched -- --fetch");
	return ready() ? 0 : 1;
}
