/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Each program of a Linux release tree packed three ways beside it: an
 * AppImage, a pelf AppBundle and a Flatpak bundle; and of a FreeBSD
 * release tree one way, as a pelf AppBundle.
 *
 *     linuxpack --fetch            # every pinned runtime: download, check
 *     linuxpack --status           # where they are, or that they are not
 *     linuxpack --into <tree> --version <v> --icons <hicolor dir>
 *               [--formats <list>] [--level <level>] [--doc <file>]...
 *               <program>...
 *
 * --formats is a comma-separated list of appimage, appbundle and flatpak,
 * all three when not given; each program becomes, in <tree>,
 * <program>-<arch>.AppImage, <program>-<arch>.sqfs.AppBundle and
 * <program>-<arch>.flatpak. The processor and the system are the
 * program's own, read from its ELF header, so the ARM tree's are made on
 * the x86-64 host that cross-compiles it, and the FreeBSD tree's on Linux:
 * nothing here runs the program or anything of its processor. --level
 * names the instruction set's level after the processor in those names
 * alone -- <program>-x86_64-v3.AppImage -- for the trees of one processor
 * that differ by the level they were compiled for: what the package says
 * inside, the Flatpak's arch among it, is the processor's. A FreeBSD
 * program takes the AppBundle alone: AppImage's runtime and Flatpak are
 * Linux's.
 *
 * pelf publishes no runtime for FreeBSD, so that one is built here from
 * pelf's own source, the pinned release fetched through Go's module proxy
 * and checked by its module sum, with five changes (PELF_FIXES), by a
 * pinned Go toolchain for the host; the result is checked by its SHA-256
 * as a downloaded runtime is, since a Go build with -trimpath is the same
 * bytes again, and kept. It is pelf's noEmbed edition, which carries no
 * squashfuse of its own and runs the system's -- FreeBSD's packages
 * fusefs-squashfuse and squashfs-tools.
 *
 * The AppImage and the AppBundle are one squashfs image of one AppDir
 * after two runtimes. AppImage's type2-runtime finds the image at the end
 * of its section headers, which is all appimagetool arranges. pelf's
 * runtime finds it the same way, and reads the bundle's identity from an
 * ELF section of MessagePack, .pbundle_runtime_info, which this tool adds
 * itself rather than by objcopy, the same for either processor, with
 * "AB\2" at byte 8, as pelf writes them (pelf.go,
 * createSelfExtractingArchive(), release 196). pelf publishes no runtime
 * of its own: each release's pelf binary carries its processor's in a
 * zstd tar, which is cut out of the pinned binary at a pinned offset and
 * checked by its own SHA-256. The Flatpak is flatpak's own build-finish,
 * build-export and build-bundle over a build directory written here in
 * build-init's place, which would want the SDK installed for the
 * processor; none of the three runs anything of the runtime's.
 *
 * Subprocesses, as every program this tree does not link is: mksquashfs,
 * b3sum for the AppBundle's hash, zstd for pelf's tar, and flatpak.
 * build.sh asks which the host has and names the formats it can make.
 *
 * Inside every one: the program; a desktop entry and the icon, every size
 * of the brand kit's hicolor tree (--icons, docs/brand/icon/linux/hicolor)
 * -- under the Flatpak's ID there, which the window's app id is inside
 * one (FLATPAK_ID, src/core/app.c), so the desktop finds it; and the --doc
 * files under share/doc/fenestal. The
 * AppDir's AppRun is a symlink to usr/bin/<program> so /proc/self/exe
 * still names the program (src/core/rank.c keys its GPU ranking on that
 * name). Nothing else is bundled: the programs link the C library alone
 * and open the Vulkan loader, libwayland-client and libxcb at run time,
 * which are the machine's -- or the Flatpak runtime's -- with the GPU's
 * driver. DESIGN *Linux packages*.
 */
#include "fetchlib.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

/* ---- the pins ----------------------------------------------------------- */

#define APPIMAGE_RELEASE "20251108"
#define APPIMAGE_URL                                                       \
	"https://github.com/AppImage/type2-runtime/releases/download/"       \
	APPIMAGE_RELEASE "/runtime-"

#define PELF_RELEASE "196"
#define PELF_URL                                                           \
	"https://github.com/xplshn/pelf/releases/download/" PELF_RELEASE      \
	"/pelf_"
/* The version pelf.go writes into every bundle it makes. */
#define PELF_VERSION "3.0"
#define PELF_MEMBER  "appbundle-runtime_squashfs"

#define FLATPAK_RUNTIME "org.freedesktop.Platform"
#define FLATPAK_SDK     "org.freedesktop.Sdk"
#define FLATPAK_BRANCH  "25.08"
#define FLATPAK_REPO    "https://dl.flathub.org/repo/flathub.flatpakrepo"
#define APP_ID_PREFIX   "io.github.sothis.fenestal."

typedef struct {
	const char *arch;      /* AppImage's, pelf's and flatpak's name; on
							* FreeBSD the system's and Go's */
	unsigned    machine;   /* ELF e_machine */
	const char *appimage;  /* runtime-<arch>'s SHA-256 */
	const char *pelf;      /* pelf_<arch>'s SHA-256 */
	size_t      pelf_tar;  /* where its zstd tar of tools starts */
	const char *appbundle; /* that tar's PELF_MEMBER's SHA-256, or the
							* runtime built here */
	bool        freebsd;   /* ELFOSABI_FREEBSD: the AppBundle alone */
} Arch;

static const Arch ARCHES[] = {
	{ "x86_64", 62,
	  "2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d",
	  "5e83684582b52b9503d845447fe0d54d71155baeeb015f22f7c199acda6d3dd4",
	  1846651,
	  "b4659056b60fa5548e6e91bc75606be60719e1ef64535854f820118de7c2cc75",
	  false },
	{ "aarch64", 183,
	  "00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444",
	  "d648266beabd371d68665d5e9c32309416d68156cfe770a08a336a070ea3ac91",
	  1654485,
	  "e3f77b80ad99d4fc2145d99973ff0232c9b82924760cc1aaaff42ef34d1c6781",
	  false },
	{ "amd64", 62, NULL, NULL, 0,
	  "fc743b24432dccade94b024f423f6ce3aa699eb1b0d2891e32ed523d6323734b",
	  true },
};
#define ARCH_COUNT (sizeof ARCHES / sizeof ARCHES[0])

/* The FreeBSD runtime's source: release 196's commit, as Go's module proxy
 * names it, and the sum Go's checksum database holds for it. */
#define PELF_MODULE "github.com/xplshn/pelf"
#define PELF_PSEUDO "v0.0.0-20260318213158-d3cb5c7be01a"
#define PELF_SUM    "h1:p+xXbfSdHb8jm7EIWi/8zQS1bsa2rAD17nojqbRDO3E="
#define PELF_FREEBSD_NAME "appbundle-runtime_noEmbed-freebsd"

/* And what builds it: Go's own release for each host that builds a
 * FreeBSD tree, by its SHA-256 from go.dev/dl. */
#define GO_VERSION "1.27.4"

typedef struct {
	const char *sysname, *machine; /* uname's */
	const char *name;              /* Go's */
	const char *sha;
} GoHost;

static const GoHost GO_HOSTS[] = {
	{ "Linux", "x86_64", "linux-amd64",
	  "7226736c2339719cda28fbf3a54d71aa63bcefe376e98cef00034268dab24840" },
	{ "Linux", "aarch64", "linux-arm64",
	  "3392582988a273a87ab5043ee1b2c9c17a2c3c00580bf9326c47a2e0aaaeac92" },
	{ "FreeBSD", "amd64", "freebsd-amd64",
	  "063e079bf195da4bc2a1f424be26f20a57d64e0b7cc951cab943e6341a4ec0d3" },
};
#define GO_HOST_COUNT (sizeof GO_HOSTS / sizeof GO_HOSTS[0])

/* pelf 196's noEmbed runtime as it must be to run on FreeBSD, each edit
 * an exact text found once:
 *  - the parsed .pbundle_runtime_info is cached in an extended attribute
 *    named user.RuntimeConfig, which pkg/xattr puts in the user namespace
 *    whole on a BSD, and ZFS on FreeBSD refuses such a name (EINVAL):
 *    a cache, so a failure to write it is no longer fatal;
 *  - an unmount was fusermount3's, which is Linux's; elsewhere it is the
 *    system call, which vfs.usermount lets the mounting user make;
 *  - squashfuse was told nodev, which FreeBSD's mount_fusefs refuses: its
 *    device files live on devfs alone;
 *  - a host without squashfuse or unsquashfs, with no copies of its own in
 *    the bundle, is told what to install rather than that a section is
 *    missing;
 *  - the pool the bundle is mounted or unpacked in, and run from, and
 *    looked in for the tools, is a directory of the run's own, which nobody
 *    else may write: one of a fixed name under /tmp is whoever's made it
 *    first, and so is what is then run from it.
 * Each is a defect upstream has yet to hear of (TODO.md). */
typedef struct {
	const char *file, *old, *new_text;
} Fix;

static const Fix PELF_FIXES[] = {
	{ "appbundle-runtime/appbundle-runtime.go",
	  "\tcfg := &RuntimeConfig{\n"
	  "\t\texeName:              \"\",\n"
	  "\t\tpoolDir:              filepath.Join(os.TempDir(), "
	  "\".pelfbundles\"),\n",
	  "\tpool, err := os.MkdirTemp(\"\", \".pelfbundles-\")\n"
	  "\tif err != nil {\n"
	  "\t\treturn nil, nil, fmt.Errorf(\"failed to create the pool: %w\", "
	  "err)\n"
	  "\t}\n"
	  "\tcfg := &RuntimeConfig{\n"
	  "\t\texeName:              \"\",\n"
	  "\t\tpoolDir:              pool,\n" },
	{ "appbundle-runtime/appbundle-runtime.go",
	  "\tif err := xattr.FSet(f.file, \"user.RuntimeConfig\", "
	  "[]byte(xattrData)); err != nil {\n"
	  "\t\treturn fmt.Errorf(\"failed to set xattr: %w\", err)\n"
	  "\t}\n",
	  "\t_ = xattr.FSet(f.file, \"user.RuntimeConfig\", "
	  "[]byte(xattrData))\n" },
	{ "appbundle-runtime/appbundle-runtime.go",
	  "func fuseUnmount(mountDir string) {\n",
	  "func fuseUnmount(mountDir string) {\n"
	  "\tif runtime.GOOS != \"linux\" {\n"
	  "\t\t_ = syscall.Unmount(mountDir, 0)\n"
	  "\t\treturn\n"
	  "\t}\n" },
	{ "appbundle-runtime/noEmbed.go",
	  "\t\"path/filepath\"\n\t\"strings\"\n",
	  "\t\"path/filepath\"\n\t\"runtime\"\n\t\"strings\"\n" },
	{ "appbundle-runtime/noEmbed.go",
	  "\t\t\t\t\"-o\", \"ro,nodev\",\n"
	  "\t\t\t\t\"-o\", \"uid=0,gid=0\",\n",
	  "\t\t\t\t\"-o\", T(runtime.GOOS == \"linux\", \"ro,nodev\", "
	  "\"ro\"),\n"
	  "\t\t\t\t\"-o\", \"uid=0,gid=0\",\n" },
	{ "appbundle-runtime/noEmbed.go",
	  "\tif missingCmd {\n"
	  "\t\tif err := os.MkdirAll(cfg.staticToolsDir, 0755); err != nil {\n",
	  "\tif missingCmd {\n"
	  "\t\tif ef, err := elf.NewFile(fh.file); err == nil && "
	  "ef.Section(\".pbundle_static_tools\") == nil {\n"
	  "\t\t\treturn nil, fmt.Errorf(\"this AppBundle needs %s on PATH%s\", "
	  "strings.Join(fs.Commands, \" and \"), T(runtime.GOOS == "
	  "\"freebsd\", \" (pkg install fusefs-squashfuse squashfs-tools)\", "
	  "\"\"))\n"
	  "\t\t}\n"
	  "\t\tif err := os.MkdirAll(cfg.staticToolsDir, 0755); err != nil {\n" },
};
#define PELF_FIX_COUNT (sizeof PELF_FIXES / sizeof PELF_FIXES[0])

enum { FMT_APPIMAGE = 1, FMT_APPBUNDLE = 2, FMT_FLATPAK = 4 };

/* ---- small things ------------------------------------------------------- */

static char *home;
/* Whether the caller named the packages' time: else each takes its own
 * program's. */
static bool caller_epoch;

static void oom(void)
{
	fprintf(stderr, "linuxpack: out of memory\n");
	exit(1);
}

/* A path made, or the tool stopped: one cut short would pack the wrong
 * file. */
__attribute__((format(printf, 3, 4)))
static void pathf(char *out, size_t size, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	const int n = vsnprintf(out, size, fmt, ap);
	va_end(ap);
	if (n < 0 || (size_t)n >= size) {
		fprintf(stderr, "linuxpack: a path longer than %zu bytes\n", size);
		exit(1);
	}
}

static void paths(void)
{
	home = fetch_state();
}

static void write_bytes(const char *path, const void *data, size_t n,
						mode_t mode)
{
	FILE *f  = fopen(path, "wb");
	/* An empty file is fwrite()'s nothing, with no buffer to hand it. */
	bool  ok = f && (n == 0 || fwrite(data, 1, n, f) == n);
	if (f && fclose(f) != 0)
		ok = false;
	if (!ok) {
		fprintf(stderr, "linuxpack: %s: cannot write it\n", path);
		exit(1);
	}
	chmod(path, mode);
}

static void write_text(const char *path, const char *text, mode_t mode)
{
	write_bytes(path, text, strlen(text), mode);
}

/* src's bytes appended to out. */
static bool append(FILE *out, const char *src)
{
	FILE *in = fopen(src, "rb");
	if (!in)
		return false;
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
	return ok;
}

static void copy_file(const char *src, const char *dst, mode_t mode)
{
	FILE *out = fopen(dst, "wb");
	bool  ok  = out && append(out, src);
	if (out && fclose(out) != 0)
		ok = false;
	if (!ok) {
		fprintf(stderr, "linuxpack: %s to %s: cannot copy it\n", src, dst);
		exit(1);
	}
	chmod(dst, mode);
}

static void link_to(const char *target, const char *path)
{
	if (symlink(target, path) != 0) {
		fprintf(stderr, "linuxpack: %s: %s\n", path, strerror(errno));
		exit(1);
	}
}

static const char *base_name(const char *path)
{
	const char *slash = strrchr(path, '/');
	return slash ? slash + 1 : path;
}

static void run_or_die(const char *what, const char *const *argv)
{
	const int status = fetch_run(argv);
	if (status != 0) {
		fprintf(stderr, "linuxpack: %s failed (%d)\n", what, status);
		exit(1);
	}
}

static bool sha256_is(const char *path, const char *want)
{
	char got[65];
	return fetch_isfile(path) && fetch_sha256(path, got) &&
		   !strcmp(got, want);
}

/* A grown buffer, for the MessagePack, the PNG and the ELF. */
typedef struct {
	unsigned char *p;
	size_t         n, cap;
} Buf;

static void put(Buf *b, const void *data, size_t n)
{
	/* Nothing to add, and no memcpy() from or to a buffer not made yet. */
	if (n == 0)
		return;
	if (n > b->cap - b->n) {
		size_t cap = b->cap ? b->cap : 4096;
		while (n > cap - b->n)
			cap *= 2;
		unsigned char *p = realloc(b->p, cap);
		if (!p)
			oom();
		b->p   = p;
		b->cap = cap;
	}
	memcpy(b->p + b->n, data, n);
	b->n += n;
}

static void put8(Buf *b, unsigned v)
{
	const unsigned char c = (unsigned char)v;
	put(b, &c, 1);
}

static uint64_t get_le(const unsigned char *p, int n)
{
	uint64_t v = 0;
	for (int i = n - 1; i >= 0; i--)
		v = (v << 8) | p[i];
	return v;
}

static void set_le(unsigned char *p, int n, uint64_t v)
{
	for (int i = 0; i < n; i++)
		p[i] = (unsigned char)(v >> (8 * i));
}

/* ---- the runtimes ------------------------------------------------------- */

static void appimage_runtime(const Arch *a, char *out, size_t size)
{
	pathf(out, size, "%s/appimage/%s/runtime-%s", home, APPIMAGE_RELEASE,
		  a->arch);
}

static void appbundle_runtime(const Arch *a, char *out, size_t size)
{
	pathf(out, size, "%s/pelf/%s/%s-%s", home, PELF_RELEASE,
		  a->freebsd ? PELF_FREEBSD_NAME : PELF_MEMBER, a->arch);
}

static void download_pinned(const char *url, const char *path,
							const char *sha)
{
	if (sha256_is(path, sha))
		return;
	fprintf(stderr, "linuxpack: downloading %s\n", url);
	fflush(stderr);
	if (!fetch_download(url, path)) {
		fprintf(stderr, "linuxpack: %s: download failed\n", url);
		exit(1);
	}
	char got[65];
	if (!fetch_sha256(path, got)) {
		fprintf(stderr, "linuxpack: %s: cannot read it\n", path);
		exit(1);
	}
	if (strcmp(got, sha)) {
		unlink(path);
		fprintf(stderr,
				"linuxpack: %s has SHA-256 %s, not the pinned %s; "
				"removed\n",
				url, got, sha);
		exit(1);
	}
}

static void fetch_appimage(const Arch *a)
{
	char path[4096], dir[4096], url[512];
	appimage_runtime(a, path, sizeof path);
	if (sha256_is(path, a->appimage))
		return;
	pathf(dir, sizeof dir, "%s/appimage/%s", home, APPIMAGE_RELEASE);
	fetch_mkdir_p(dir);
	pathf(url, sizeof url, APPIMAGE_URL "%s", a->arch);
	download_pinned(url, path, a->appimage);
}

/* The length of the zstd frame at p, walked by its block headers (RFC
 * 8878, 3.1.1), or 0 when n bytes hold no whole frame: the tar is
 * followed by the rest of the pelf binary, which zstd would read on into
 * and refuse. */
static size_t zstd_frame_length(const unsigned char *p, size_t n)
{
	if (n < 6 || get_le(p, 4) != 0xFD2FB528u)
		return 0;
	const unsigned fhd      = p[4];
	const unsigned fcs_flag = fhd >> 6, single = (fhd >> 5) & 1;
	const unsigned checksum = (fhd >> 2) & 1, did_flag = fhd & 3;
	static const size_t DID[4] = { 0, 1, 2, 4 };
	static const size_t FCS[4] = { 0, 2, 4, 8 };
	size_t at = 5 + (single ? 0 : 1) + DID[did_flag] +
				(fcs_flag == 0 && single ? 1 : FCS[fcs_flag]);
	for (;;) {
		if (at > n || n - at < 3)
			return 0;
		const uint64_t h    = get_le(p + at, 3);
		const unsigned type = (unsigned)((h >> 1) & 3);
		if (type == 3)
			return 0;
		const size_t body = type == 1 ? 1 : (size_t)(h >> 3);
		at += 3;
		if (body > n - at)
			return 0;
		at += body;
		if (h & 1)
			break;
	}
	if (checksum) {
		if (n - at < 4)
			return 0;
		at += 4;
	}
	return at;
}

/* The Go toolchain for this host, or the tool stopped: the FreeBSD runtime
 * has no other way to be made. */
static const GoHost *go_host(void)
{
	struct utsname u;
	if (uname(&u) == 0)
		for (size_t i = 0; i < GO_HOST_COUNT; i++)
			if (!strcmp(u.sysname, GO_HOSTS[i].sysname) &&
				!strcmp(u.machine, GO_HOSTS[i].machine))
				return &GO_HOSTS[i];
	fprintf(stderr,
			"linuxpack: no pinned Go toolchain for this host, so no "
			"FreeBSD AppBundle runtime\n");
	exit(1);
}

/* Go told everything that would make its build another's: the work
 * directory's caches, no environment file or workspace of the user's, the
 * pinned toolchain alone, and the target spelled out to its
 * microarchitecture level. GOPROXY and GOSUMDB stay the caller's, for a
 * mirror: the module sum is checked here either way. */
static void go_env(const char *work, const Arch *a)
{
	char p[4096];
	pathf(p, sizeof p, "%s/gopath", work);
	setenv("GOPATH", p, 1);
	pathf(p, sizeof p, "%s/gopath/pkg/mod", work);
	setenv("GOMODCACHE", p, 1);
	pathf(p, sizeof p, "%s/cache", work);
	setenv("GOCACHE", p, 1);
	unsetenv("GOROOT");
	setenv("GOENV", "off", 1);
	setenv("GOWORK", "off", 1);
	setenv("GOTOOLCHAIN", "local", 1);
	setenv("GO111MODULE", "on", 1);
	/* Writable, so the work directory can be removed. */
	setenv("GOFLAGS", "-modcacherw", 1);
	setenv("CGO_ENABLED", "0", 1);
	setenv("GOOS", "freebsd", 1);
	setenv("GOARCH", a->arch, 1);
	setenv("GOAMD64", "v1", 1);
}

/* PELF_FIXES on the copy of the source at src, each found exactly once or
 * the tool stopped: an upstream that moved has to be read again. */
static void fix_pelf(const char *src)
{
	for (size_t i = 0; i < PELF_FIX_COUNT; i++) {
		const Fix *f = &PELF_FIXES[i];
		char       path[4096];
		pathf(path, sizeof path, "%s/%s", src, f->file);
		size_t n;
		char  *text = fetch_read(path, &n);
		char  *at   = text ? strstr(text, f->old) : NULL;
		if (!at || strstr(at + 1, f->old)) {
			free(text);
			fprintf(stderr,
					"linuxpack: %s: edit %zu of PELF_FIXES does not find "
					"its text exactly once\n",
					path, i + 1);
			exit(1);
		}
		Buf out = { 0 };
		put(&out, text, (size_t)(at - text));
		put(&out, f->new_text, strlen(f->new_text));
		const size_t tail = (size_t)(at - text) + strlen(f->old);
		put(&out, text + tail, n - tail);
		free(text);
		/* The module cache's files are read-only, and so their copies. */
		unlink(path);
		write_bytes(path, out.p, out.n, 0644);
		free(out.p);
	}
}

/* The FreeBSD runtime, built (see the file's head) in a work directory
 * that is removed once the runtime is checked and kept: Go and the
 * source were the means, as the pelf binary is the Linux runtimes'
 * carrier. */
static void build_appbundle_freebsd(const Arch *a)
{
	char path[4096], dir[4096], work[4096], tgz[4096], url[512],
		go[4096], mod[4096], src[4096], part[4096];
	appbundle_runtime(a, path, sizeof path);
	if (sha256_is(path, a->appbundle))
		return;
	const GoHost *g = go_host();
	pathf(dir, sizeof dir, "%s/pelf/%s", home, PELF_RELEASE);
	pathf(work, sizeof work, "%s/freebsd-build", dir);
	fetch_rm_rf(work);
	fetch_mkdir_p(work);

	pathf(tgz, sizeof tgz, "%s/go%s.%s.tar.gz", work, GO_VERSION, g->name);
	pathf(url, sizeof url, "https://go.dev/dl/go%s.%s.tar.gz", GO_VERSION,
		  g->name);
	download_pinned(url, tgz, g->sha);
	const char *const untar[] = { "tar", "-xzf", tgz, "-C", work, NULL };
	run_or_die("tar of Go", untar);
	unlink(tgz);
	pathf(go, sizeof go, "%s/go/bin/go", work);
	go_env(work, a);

	fprintf(stderr, "linuxpack: building pelf %s's runtime for FreeBSD\n",
			PELF_RELEASE);
	fflush(stderr);
	const char *const dl[] = { go, "mod", "download", "-json",
							   PELF_MODULE "@" PELF_PSEUDO, NULL };
	char  *said   = NULL;
	size_t said_n = 0;
	if (fetch_capture_in(work, dl, &said, &said_n) != 0 || !said ||
		!strstr(said, "\"Sum\": \"" PELF_SUM "\"")) {
		free(said);
		fprintf(stderr,
				"linuxpack: " PELF_MODULE "@" PELF_PSEUDO
				": not fetched, or not the pinned sum " PELF_SUM "\n");
		exit(1);
	}
	free(said);
	pathf(mod, sizeof mod, "%s/gopath/pkg/mod/" PELF_MODULE "@" PELF_PSEUDO,
		  work);
	pathf(src, sizeof src, "%s/src", work);
	if (!fetch_copytree(mod, src)) {
		fprintf(stderr, "linuxpack: %s: cannot copy it\n", mod);
		exit(1);
	}
	fix_pelf(src);

	pathf(part, sizeof part, "%s.part", path);
	unlink(part);
	const char *const build[] = { go, "build", "-C", src, "-trimpath",
								  "-buildvcs=false",
								  "-ldflags=-s -w -buildid=", "-tags",
								  "noEmbed", "-o", part,
								  "./appbundle-runtime", NULL };
	run_or_die("go build of pelf's runtime", build);
	char got[65] = "unreadable";
	if (!fetch_sha256(part, got) || strcmp(got, a->appbundle) ||
		chmod(part, 0755) != 0 || rename(part, path) != 0) {
		unlink(part);
		fprintf(stderr,
				"linuxpack: pelf's FreeBSD runtime built with SHA-256 %s, "
				"not the pinned %s\n",
				got, a->appbundle);
		exit(1);
	}
	fetch_rm_rf(work);
}

static void fetch_appbundle(const Arch *a)
{
	char path[4096], dir[4096], url[512], bin[4096], tarzst[4096],
		part[4096];
	if (a->freebsd) {
		build_appbundle_freebsd(a);
		return;
	}
	appbundle_runtime(a, path, sizeof path);
	if (sha256_is(path, a->appbundle))
		return;
	pathf(dir, sizeof dir, "%s/pelf/%s", home, PELF_RELEASE);
	fetch_mkdir_p(dir);
	pathf(url, sizeof url, PELF_URL "%s", a->arch);
	pathf(bin, sizeof bin, "%s/pelf_%s", dir, a->arch);
	download_pinned(url, bin, a->pelf);

	size_t         n;
	unsigned char *p = (unsigned char *)fetch_read(bin, &n);
	if (!p) {
		fprintf(stderr, "linuxpack: %s: cannot read it\n", bin);
		exit(1);
	}
	const size_t len = a->pelf_tar < n ?
		zstd_frame_length(p + a->pelf_tar, n - a->pelf_tar) : 0;
	if (len == 0) {
		free(p);
		fprintf(stderr, "linuxpack: %s: no zstd frame at %zu\n", bin,
				a->pelf_tar);
		exit(1);
	}
	pathf(tarzst, sizeof tarzst, "%s/tools-%s.tar.zst", dir, a->arch);
	write_bytes(tarzst, p + a->pelf_tar, len, 0644);
	free(p);

	Tar *t = fetch_tar_open(tarzst, TAR_ZST);
	if (!t) {
		fprintf(stderr, "linuxpack: %s: cannot open it\n", tarzst);
		exit(1);
	}
	pathf(part, sizeof part, "%s.part", path);
	bool found = false, ok = true;
	while (fetch_tar_next(t)) {
		const char *name = fetch_tar_name(t);
		if (!strncmp(name, "./", 2))
			name += 2;
		if (strcmp(name, PELF_MEMBER) || !fetch_tar_isreg(t))
			continue;
		FILE *f = fopen(part, "wb");
		ok      = f && fetch_tar_to_file(t, f);
		if (f && fclose(f) != 0)
			ok = false;
		found = true;
		break;
	}
	fetch_tar_close(t);
	unlink(tarzst);
	if (!found || !ok || !sha256_is(part, a->appbundle) ||
		chmod(part, 0755) != 0 || rename(part, path) != 0) {
		unlink(part);
		fprintf(stderr,
				"linuxpack: %s: no %s in it with the pinned SHA-256 %s\n",
				bin, PELF_MEMBER, a->appbundle);
		exit(1);
	}
	/* The binary was a carrier; the runtime is kept. */
	unlink(bin);
}

/* A format's runtime by its fetcher, one build at a time over the directory
 * it is kept in: each asks first for one with the pinned sum. */
static void fetch_runtime(const char *kept, void (*fetch)(const Arch *),
						  const Arch *a)
{
	char dir[4096];
	pathf(dir, sizeof dir, "%s/%s", home, kept);
	const int lock = fetch_lock(dir);
	fetch(a);
	if (lock >= 0)
		close(lock);
}

/* The runtime for the program's processor and system, by its ELF header:
 * 64-bit, little-endian, EI_OSABI at byte 7 (9, FreeBSD's, which its
 * toolchain brands every executable with; Linux's are 0 or 3), e_machine
 * at byte 18. */
static const Arch *arch_of(const char *program)
{
	unsigned char h[20];
	FILE         *f = fopen(program, "rb");
	if (!f) {
		fprintf(stderr, "linuxpack: %s: %s\n", program, strerror(errno));
		exit(1);
	}
	const size_t got = fread(h, 1, sizeof h, f);
	fclose(f);
	if (got != sizeof h || memcmp(h, "\177ELF", 4) || h[4] != 2 ||
		h[5] != 1) {
		fprintf(stderr, "linuxpack: %s: not a 64-bit little-endian ELF\n",
				program);
		exit(1);
	}
	const unsigned machine = (unsigned)get_le(h + 18, 2);
	const bool     freebsd = h[7] == 9;
	for (size_t i = 0; i < ARCH_COUNT; i++)
		if (ARCHES[i].machine == machine && ARCHES[i].freebsd == freebsd)
			return &ARCHES[i];
	fprintf(stderr, "linuxpack: %s: no runtime for ELF machine %u on %s\n",
			program, machine, freebsd ? "FreeBSD" : "Linux");
	exit(1);
}

/* ---- the AppBundle's ELF section ---------------------------------------- */

static void mp_str(Buf *b, const char *s)
{
	const size_t n = strlen(s);
	if (n < 32) {
		put8(b, 0xa0 | (unsigned)n);
	} else if (n < 256) {
		put8(b, 0xd9);
		put8(b, (unsigned)n);
	} else {
		put8(b, 0xda);
		put8(b, (unsigned)((n >> 8) & 0xFF));
		put8(b, (unsigned)(n & 0xFF));
	}
	put(b, s, n);
}

/* pelf's RuntimeInfo, its fields in their order and of their types: the
 * runtime asserts each type it reads (appbundle-runtime.go,
 * readPlaceholdersAndMarkers()), MountOrExtract a uint8, which a positive
 * fixint decodes as. 3: mounted by FUSE, extracted where that fails or the
 * image is large, pelf's own default. */
static void runtime_info(Buf *b, const char *id, const char *hash)
{
	put8(b, 0x87);
	mp_str(b, "AppBundleID");
	mp_str(b, id);
	mp_str(b, "PelfVersion");
	mp_str(b, PELF_VERSION);
	mp_str(b, "HostInfo");
	mp_str(b, "fenestal tools/linuxpack.c");
	mp_str(b, "FilesystemType");
	mp_str(b, "squashfs");
	mp_str(b, "Hash");
	mp_str(b, hash);
	mp_str(b, "DisableRandomWorkDir");
	put8(b, 0xc2);
	mp_str(b, "MountOrExtract");
	put8(b, 3);
}

/* The runtime with one section more, as objcopy --add-section makes it:
 * the section's bytes and a longer .shstrtab after the old contents, then
 * the header table, moved, with an entry for each. The table becomes the
 * file's last bytes, which is where both runtimes look for the image. A
 * table that ended the file already is dropped from where it was; Go's
 * linker puts one right after the program headers instead, as the
 * FreeBSD runtime built here has it, and that copy stays where it is,
 * unreferenced, inside the segment that maps it. */
static bool add_section(Buf *out, const unsigned char *elf, size_t n,
						const char *name, const Buf *data)
{
	if (n < 64 || memcmp(elf, "\177ELF", 4) || elf[4] != 2 || elf[5] != 1)
		return false;
	const uint64_t shoff = get_le(elf + 0x28, 8);
	const uint64_t entsz = get_le(elf + 0x3A, 2);
	const uint64_t shnum = get_le(elf + 0x3C, 2);
	const uint64_t strnd = get_le(elf + 0x3E, 2);
	if (entsz != 64 || shnum == 0 || shnum >= 0xff00 || strnd >= shnum ||
		shoff > n || shnum > (n - shoff) / 64)
		return false;
	const bool           at_end = shoff + shnum * 64 == n;
	const unsigned char *strhdr = elf + shoff + strnd * 64;
	const uint64_t       stroff = get_le(strhdr + 24, 8);
	const uint64_t       strsz  = get_le(strhdr + 32, 8);
	if (stroff > n || strsz > n - stroff || strsz >= 0xffffffffu)
		return false;

	put(out, elf, at_end ? (size_t)shoff : n);
	const uint64_t at_data = out->n;
	put(out, data->p, data->n);
	const uint64_t at_str = out->n;
	put(out, elf + stroff, (size_t)strsz);
	put(out, name, strlen(name) + 1);
	const uint64_t new_strsz = out->n - at_str;
	while (out->n % 8)
		put8(out, 0);
	const uint64_t at_table = out->n;
	put(out, elf + shoff, (size_t)(shnum * 64));
	unsigned char *str = out->p + at_table + strnd * 64;
	set_le(str + 24, 8, at_str);
	set_le(str + 32, 8, new_strsz);

	unsigned char sh[64] = { 0 };
	set_le(sh + 0, 4, strsz);   /* sh_name */
	set_le(sh + 4, 4, 1);       /* SHT_PROGBITS */
	set_le(sh + 24, 8, at_data);
	set_le(sh + 32, 8, data->n);
	set_le(sh + 48, 8, 1);      /* sh_addralign */
	put(out, sh, sizeof sh);

	set_le(out->p + 0x28, 8, at_table);
	set_le(out->p + 0x3C, 2, shnum + 1);
	memcpy(out->p + 8, "AB\2", 3);
	return true;
}

/* ---- the packages ------------------------------------------------------- */

typedef struct {
	const char        *tree, *work, *name, *version;
	const char        *level; /* "" or "-v3", after the arch in names */
	const char *const *docs;
	int                ndocs;
	const Arch        *arch;
	char               program[4096], epoch[32];
	const char        *icons;
} Job;

static void copy_docs(const Job *j, const char *dir)
{
	if (j->ndocs == 0)
		return;
	fetch_mkdir_p(dir);
	for (int i = 0; i < j->ndocs; i++) {
		char dst[4096];
		pathf(dst, sizeof dst, "%s/%s", dir, base_name(j->docs[i]));
		copy_file(j->docs[i], dst, 0644);
	}
}

/* The runtime and the image after it, written whole or not at all. */
static void join(const char *out, const Buf *head, const char *image)
{
	char part[4096];
	pathf(part, sizeof part, "%s.part", out);
	FILE *f  = fopen(part, "wb");
	bool  ok = f && fwrite(head->p, 1, head->n, f) == head->n &&
			  append(f, image);
	if (f && fclose(f) != 0)
		ok = false;
	if (!ok || chmod(part, 0755) != 0 || rename(part, out) != 0) {
		unlink(part);
		fprintf(stderr, "linuxpack: %s: cannot write it\n", out);
		exit(1);
	}
	printf("linuxpack: %s\n", out);
}

/* Every size of the hicolor tree at icons, as dst's, under the name id:
 * flatpak exports only what carries the application's ID. */
static void export_icons(const char *icons, const char *dst, const char *id)
{
	DIR *d = opendir(icons);
	if (!d) {
		fprintf(stderr, "linuxpack: %s: %s\n", icons, strerror(errno));
		exit(1);
	}
	int            found = 0;
	struct dirent *e;
	while ((e = readdir(d))) {
		static const char *const EXT[] = { "png", "svg" };
		for (int k = 0; k < 2 && e->d_name[0] != '.'; k++) {
			char from[4096], to[4096], to_dir[4096];
			pathf(from, sizeof from, "%s/%s/apps/fenestal.%s", icons,
				  e->d_name, EXT[k]);
			if (!fetch_isfile(from))
				continue;
			pathf(to_dir, sizeof to_dir, "%s/%s/apps", dst, e->d_name);
			fetch_mkdir_p(to_dir);
			pathf(to, sizeof to, "%s/%s.%s", to_dir, id, EXT[k]);
			copy_file(from, to, 0644);
			found++;
		}
	}
	closedir(d);
	if (!found) {
		fprintf(stderr, "linuxpack: %s: no <size>/apps/fenestal icon\n",
				icons);
		exit(1);
	}
}

/* The AppDir both runtimes run, as one squashfs image: zstd at pelf's
 * level, which AppImage's runtime reads as well. */
static void squash(const Job *j, const char *sqfs)
{
	char dir[4096], p[4096], target[4096];
	pathf(dir, sizeof dir, "%s/%s.AppDir", j->work, j->name);
	fetch_rm_rf(dir);
	pathf(p, sizeof p, "%s/usr/bin", dir);
	fetch_mkdir_p(p);
	pathf(p, sizeof p, "%s/usr/bin/%s", dir, j->name);
	copy_file(j->program, p, 0755);
	pathf(p, sizeof p, "%s/AppRun", dir);
	pathf(target, sizeof target, "usr/bin/%s", j->name);
	link_to(target, p);

	char desktop[1024];
	snprintf(desktop, sizeof desktop,
			 "[Desktop Entry]\n"
			 "Type=Application\n"
			 "Name=%s\n"
			 "Comment=A program built on Fenestal\n"
			 "Exec=%s\n"
			 "Icon=fenestal\n"
			 "StartupWMClass=fenestal\n"
			 "Terminal=false\n"
			 "Categories=Development;\n"
			 "X-AppImage-Version=%s\n",
			 j->name, j->name, j->version);
	pathf(p, sizeof p, "%s/%s.desktop", dir, j->name);
	write_text(p, desktop, 0644);
	/* The theme for a desktop that installs the AppImage, and its 256
	 * pixels at the root, where AppImage's tools look. */
	pathf(p, sizeof p, "%s/usr/share/icons/hicolor", dir);
	export_icons(j->icons, p, "fenestal");
	char from[4096];
	pathf(from, sizeof from, "%s/256x256/apps/fenestal.png", j->icons);
	pathf(p, sizeof p, "%s/fenestal.png", dir);
	copy_file(from, p, 0644);
	pathf(p, sizeof p, "%s/.DirIcon", dir);
	link_to("fenestal.png", p);
	pathf(p, sizeof p, "%s/usr/share/doc/fenestal", dir);
	copy_docs(j, p);

	unlink(sqfs);
	const char *const sq[] = { "mksquashfs", dir, sqfs, "-root-owned",
							   "-noappend", "-no-xattrs", "-comp", "zstd",
							   "-Xcompression-level", "22", "-quiet",
							   "-no-progress", NULL };
	run_or_die("mksquashfs", sq);
	fetch_rm_rf(dir);
}

static void appimage(const Job *j, const char *sqfs)
{
	char rt[4096], out[4096];
	fetch_runtime("appimage", fetch_appimage, j->arch);
	appimage_runtime(j->arch, rt, sizeof rt);
	size_t n;
	char  *bytes = fetch_read(rt, &n);
	if (!bytes) {
		fprintf(stderr, "linuxpack: %s: cannot read it\n", rt);
		exit(1);
	}
	const Buf head = { (unsigned char *)bytes, n, n };
	pathf(out, sizeof out, "%s/%s-%s%s.AppImage", j->tree, j->name,
		  j->arch->arch, j->level);
	join(out, &head, sqfs);
	free(bytes);
}

static void appbundle(const Job *j, const char *sqfs)
{
	char rt[4096], out[4096], id[512];
	fetch_runtime("pelf", fetch_appbundle, j->arch);
	appbundle_runtime(j->arch, rt, sizeof rt);

	/* BLAKE3 of the image, as pelf hashes it; b3sum prints it first. */
	const char *const b3[] = { "b3sum", "--no-names", sqfs, NULL };
	char  *said = NULL;
	size_t said_n = 0;
	if (fetch_capture(b3, &said, &said_n) != 0 || said_n < 64 ||
		strspn(said, "0123456789abcdef") != 64) {
		free(said);
		fprintf(stderr, "linuxpack: b3sum %s failed\n", sqfs);
		exit(1);
	}
	said[64] = '\0';

	/* Type II of docs/appBundleID.md: name#repo:version. */
	pathf(id, sizeof id, "%s#sothis:%s", j->name, j->version);
	Buf info = { 0 };
	runtime_info(&info, id, said);
	free(said);

	size_t n;
	char  *bytes = fetch_read(rt, &n);
	if (!bytes) {
		fprintf(stderr, "linuxpack: %s: cannot read it\n", rt);
		exit(1);
	}
	Buf head = { 0 };
	if (!add_section(&head, (const unsigned char *)bytes, n,
					 ".pbundle_runtime_info", &info)) {
		fprintf(stderr,
				"linuxpack: %s: not an ELF whose section headers end it\n",
				rt);
		exit(1);
	}
	free(bytes);
	free(info.p);
	pathf(out, sizeof out, "%s/%s-%s%s.sqfs.AppBundle", j->tree, j->name,
		  j->arch->arch, j->level);
	join(out, &head, sqfs);
	free(head.p);
}

/* A build directory as build-init writes one -- metadata, files/ and
 * var/ -- for the program's processor, finished, exported into the work
 * repository and bundled with the runtime's repository named, so that
 * installing it fetches the runtime. Wayland with X11 behind it, the GPU's
 * nodes, and IPC, which X11's shared memory wants. */
static void flatpak(const Job *j)
{
	char dir[4096], p[4096], id[512], repo[4096], out[4096], part[4096];
	pathf(id, sizeof id, APP_ID_PREFIX "%s", j->name);
	pathf(dir, sizeof dir, "%s/%s.flatpak.d", j->work, j->name);
	pathf(repo, sizeof repo, "%s/flatpak-repo", j->work);
	fetch_rm_rf(dir);

	pathf(p, sizeof p, "%s/var", dir);
	fetch_mkdir_p(p);
	pathf(p, sizeof p, "%s/files/bin", dir);
	fetch_mkdir_p(p);
	pathf(p, sizeof p, "%s/files/bin/%s", dir, j->name);
	copy_file(j->program, p, 0755);
	pathf(p, sizeof p, "%s/files/share/applications", dir);
	fetch_mkdir_p(p);
	char desktop[1024];
	snprintf(desktop, sizeof desktop,
			 "[Desktop Entry]\n"
			 "Type=Application\n"
			 "Name=%s\n"
			 "Comment=A program built on Fenestal\n"
			 "Exec=%s\n"
			 "Icon=%s\n"
			 "Terminal=false\n"
			 "Categories=Development;\n",
			 j->name, j->name, id);
	pathf(p, sizeof p, "%s/files/share/applications/%s.desktop", dir, id);
	write_text(p, desktop, 0644);
	pathf(p, sizeof p, "%s/files/share/icons/hicolor", dir);
	export_icons(j->icons, p, id);
	pathf(p, sizeof p, "%s/files/share/doc/fenestal", dir);
	copy_docs(j, p);

	char metadata[1024];
	snprintf(metadata, sizeof metadata,
			 "[Application]\n"
			 "name=%s\n"
			 "runtime=" FLATPAK_RUNTIME "/%s/" FLATPAK_BRANCH "\n"
			 "sdk=" FLATPAK_SDK "/%s/" FLATPAK_BRANCH "\n",
			 id, j->arch->arch, j->arch->arch);
	pathf(p, sizeof p, "%s/metadata", dir);
	write_text(p, metadata, 0644);

	char command[600], timestamp[64], arch[64];
	pathf(command, sizeof command, "--command=%s", j->name);
	pathf(timestamp, sizeof timestamp, "--timestamp=@%s", j->epoch);
	pathf(arch, sizeof arch, "--arch=%s", j->arch->arch);
	/* The GPU's nodes and /dev/input, which the pads are read from and
	 * KMS's keyboard and pointer, and dri leaves out. Not --device=all: that
	 * is the cameras, the microphones and every raw USB node as well, for
	 * whatever gets to run inside. flatpak has `input` from 1.15.6, and an
	 * older one passes a word it does not know over, so there the user
	 * grants the devices at the run. */
	const char *const finish[] = { "flatpak", "build-finish", dir, command,
								   "--socket=wayland",
								   "--socket=fallback-x11",
								   "--share=ipc", "--device=dri",
								   "--device=input", NULL };
	run_or_die("flatpak build-finish", finish);
	/* The icon validator's sandbox is bubblewrap, which a container may
	 * not allow; the icons are the brand kit's, made by tools/mkbrand.c. */
	const char *const export[] = { "flatpak", "build-export",
								   "--disable-sandbox",
								   "--no-update-summary", timestamp, repo,
								   dir, "stable", NULL };
	run_or_die("flatpak build-export", export);
	pathf(out, sizeof out, "%s/%s-%s%s.flatpak", j->tree, j->name,
		  j->arch->arch, j->level);
	pathf(part, sizeof part, "%s.part", out);
	unlink(part);
	const char *const bundle[] = { "flatpak", "build-bundle", arch,
								   "--runtime-repo=" FLATPAK_REPO, repo,
								   part, id, "stable", NULL };
	run_or_die("flatpak build-bundle", bundle);
	if (rename(part, out) != 0) {
		unlink(part);
		fprintf(stderr, "linuxpack: %s: cannot write it\n", out);
		exit(1);
	}
	fetch_rm_rf(dir);
	printf("linuxpack: %s\n", out);
}

static void pack(Job *j, unsigned formats)
{
	pathf(j->program, sizeof j->program, "%s/%s", j->tree, j->name);
	j->arch = arch_of(j->program);
	if (j->arch->freebsd && (formats & (FMT_APPIMAGE | FMT_FLATPAK))) {
		fprintf(stderr,
				"linuxpack: %s: a FreeBSD program packs as an AppBundle "
				"alone (--formats appbundle)\n",
				j->program);
		exit(2);
	}

	/* The program's own time for every file, the images and the commit,
	 * unless the caller named one: the same program packs to the same
	 * bytes, but for the Flatpak delta's own time, which ostree takes from
	 * the clock. */
	struct stat st;
	const char *named = getenv("SOURCE_DATE_EPOCH");
	if (caller_epoch && named) {
		pathf(j->epoch, sizeof j->epoch, "%s", named);
	} else {
		if (stat(j->program, &st) != 0) {
			fprintf(stderr, "linuxpack: %s: %s\n", j->program,
					strerror(errno));
			exit(1);
		}
		pathf(j->epoch, sizeof j->epoch, "%lld", (long long)st.st_mtime);
		setenv("SOURCE_DATE_EPOCH", j->epoch, 1);
	}

	if (formats & (FMT_APPIMAGE | FMT_APPBUNDLE)) {
		char sqfs[4096];
		pathf(sqfs, sizeof sqfs, "%s/%s.squashfs", j->work, j->name);
		squash(j, sqfs);
		if (formats & FMT_APPIMAGE)
			appimage(j, sqfs);
		if (formats & FMT_APPBUNDLE)
			appbundle(j, sqfs);
		unlink(sqfs);
	}
	if (formats & FMT_FLATPAK)
		flatpak(j);
}

/* ---- the command line --------------------------------------------------- */

static void usage(FILE *f)
{
	fprintf(f, "usage: linuxpack [-h] [--fetch] [--status]\n"
			   "       linuxpack --into TREE --version V --icons HICOLOR\n"
			   "                 [--formats LIST] [--level LEVEL]\n"
			   "                 [--doc FILE]...\n"
			   "                 PROGRAM...\n");
}

static bool parse_formats(const char *s, unsigned *out)
{
	*out = 0;
	while (*s) {
		const size_t n = strcspn(s, ",");
		if (n == 8 && !strncmp(s, "appimage", n))
			*out |= FMT_APPIMAGE;
		else if (n == 9 && !strncmp(s, "appbundle", n))
			*out |= FMT_APPBUNDLE;
		else if (n == 7 && !strncmp(s, "flatpak", n))
			*out |= FMT_FLATPAK;
		else
			return false;
		s += n;
		if (*s == ',')
			s++;
	}
	return *out != 0;
}

/* The command line, its --doc files and programs gathered into the two
 * lists main() allocates, each room for every argument. */
static int run(int argc, char **argv, const char **docs, const char **progs)
{
	bool        want_fetch = false;
	const char *tree = NULL, *version = NULL, *icons = NULL;
	const char *level = NULL;
	unsigned    formats = FMT_APPIMAGE | FMT_APPBUNDLE | FMT_FLATPAK;
	int         ndocs = 0, nprogs = 0;
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (!strcmp(a, "--fetch")) {
			want_fetch = true;
		} else if (!strcmp(a, "--status")) {
			/* the default */
		} else if (!strcmp(a, "--into") || !strcmp(a, "--doc") ||
				   !strcmp(a, "--version") || !strcmp(a, "--formats") ||
				   !strcmp(a, "--icons") || !strcmp(a, "--level")) {
			if (i + 1 >= argc) {
				usage(stderr);
				fprintf(stderr,
						"linuxpack: error: argument %s: expected one "
						"argument\n",
						a);
				return 2;
			}
			const char *v = argv[++i];
			if (!strcmp(a, "--into")) {
				tree = v;
			} else if (!strcmp(a, "--doc")) {
				docs[ndocs++] = v;
			} else if (!strcmp(a, "--version")) {
				version = v;
			} else if (!strcmp(a, "--icons")) {
				icons = v;
			} else if (!strcmp(a, "--level")) {
				level = v;
			} else if (!parse_formats(v, &formats)) {
				usage(stderr);
				fprintf(stderr,
						"linuxpack: error: --formats %s: appimage, "
						"appbundle and flatpak, separated by commas\n",
						v);
				return 2;
			}
		} else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
			usage(stdout);
			return 0;
		} else if (a[0] == '-') {
			usage(stderr);
			fprintf(stderr,
					"linuxpack: error: unrecognized arguments: %s\n", a);
			return 2;
		} else {
			progs[nprogs++] = a;
		}
	}
	if (tree) {
		if (nprogs == 0 || !version || !icons) {
			usage(stderr);
			fprintf(stderr, "linuxpack: error: --into wants --version, "
							"--icons and a program\n");
			return 2;
		}
		char dash_level[64] = "";
		if (level && *level)
			pathf(dash_level, sizeof dash_level, "-%s", level);
		char work[4096];
		pathf(work, sizeof work, "%s/linuxpack-work", tree);
		fetch_rm_rf(work);
		fetch_mkdir_p(work);
		for (int i = 0; i < nprogs; i++) {
			Job j = { .tree    = tree,
					  .work    = work,
					  .name    = progs[i],
					  .version = version,
					  .docs    = docs,
					  .ndocs   = ndocs,
					  .icons   = icons,
					  .level   = dash_level };
			pack(&j, formats);
		}
		fetch_rm_rf(work);
		return 0;
	}
	if (nprogs > 0) {
		usage(stderr);
		fprintf(stderr, "linuxpack: error: programs want --into\n");
		return 2;
	}
	if (want_fetch) {
		for (size_t i = 0; i < ARCH_COUNT; i++) {
			if (!ARCHES[i].freebsd)
				fetch_runtime("appimage", fetch_appimage, &ARCHES[i]);
			fetch_runtime("pelf", fetch_appbundle, &ARCHES[i]);
		}
	}
	bool all = true;
	for (size_t i = 0; i < ARCH_COUNT; i++) {
		char       path[4096];
		const Arch *a = &ARCHES[i];
		bool        ok;
		if (!a->freebsd) {
			appimage_runtime(a, path, sizeof path);
			ok = sha256_is(path, a->appimage);
			printf("AppImage runtime %s %s: %s\n", APPIMAGE_RELEASE,
				   a->arch, ok ? path : "not fetched -- --fetch");
			all = all && ok;
		}
		appbundle_runtime(a, path, sizeof path);
		ok = sha256_is(path, a->appbundle);
		printf("pelf %s runtime %s%s: %s\n", PELF_RELEASE,
			   a->freebsd ? "freebsd-" : "", a->arch,
			   ok ? path :
			   a->freebsd ? "not built -- --fetch" : "not fetched -- --fetch");
		all = all && ok;
	}
	return all ? 0 : 1;
}

int main(int argc, char **argv)
{
	paths();
	caller_epoch       = getenv("SOURCE_DATE_EPOCH") != NULL;
	const char **docs  = calloc((size_t)argc, sizeof *docs);
	const char **progs = calloc((size_t)argc, sizeof *progs);
	if (!docs || !progs)
		oom();
	const int status = run(argc, argv, docs, progs);
	free(docs);
	free(progs);
	free(home);
	return status;
}
