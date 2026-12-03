/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Each program of a Linux release tree packed three ways beside it: an
 * AppImage, a pelf AppBundle and a Flatpak bundle.
 *
 *     linuxpack --fetch            # every pinned runtime: download, check
 *     linuxpack --status           # where they are, or that they are not
 *     linuxpack --into <tree> --version <v> [--formats <list>]
 *               [--doc <file>]... <program>...
 *
 * --formats is a comma-separated list of appimage, appbundle and flatpak,
 * all three when not given; each program becomes, in <tree>,
 * <program>-<arch>.AppImage, <program>-<arch>.sqfs.AppBundle and
 * <program>-<arch>.flatpak. The processor is the program's own, read from
 * its ELF header, so the ARM tree's are made on the x86-64 host that
 * cross-compiles it: nothing here runs the program or anything of its
 * processor.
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
 * Inside every one: the program; a desktop entry and an icon (a window,
 * drawn here as a PNG); and the --doc files under share/doc/fenestal. The
 * AppDir's AppRun is a symlink to usr/bin/<program> so /proc/self/exe
 * still names the program (src/core/rank.c keys its GPU ranking on that
 * name). Nothing else is bundled: the programs link the C library alone
 * and open the Vulkan loader, libwayland-client and libxcb at run time,
 * which are the machine's -- or the Flatpak runtime's -- with the GPU's
 * driver. DESIGN *Linux packages*.
 */
#include "fetchlib.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
	const char *arch;      /* AppImage's, pelf's and flatpak's name */
	unsigned    machine;   /* ELF e_machine */
	const char *appimage;  /* runtime-<arch>'s SHA-256 */
	const char *pelf;      /* pelf_<arch>'s SHA-256 */
	size_t      pelf_tar;  /* where its zstd tar of tools starts */
	const char *appbundle; /* that tar's PELF_MEMBER's SHA-256 */
} Arch;

static const Arch ARCHES[] = {
	{ "x86_64", 62,
	  "2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d",
	  "5e83684582b52b9503d845447fe0d54d71155baeeb015f22f7c199acda6d3dd4",
	  1846651,
	  "b4659056b60fa5548e6e91bc75606be60719e1ef64535854f820118de7c2cc75" },
	{ "aarch64", 183,
	  "00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444",
	  "d648266beabd371d68665d5e9c32309416d68156cfe770a08a336a070ea3ac91",
	  1654485,
	  "e3f77b80ad99d4fc2145d99973ff0232c9b82924760cc1aaaff42ef34d1c6781" },
};
#define ARCH_COUNT (sizeof ARCHES / sizeof ARCHES[0])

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
	bool  ok = f && fwrite(data, 1, n, f) == n;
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

static void put32be(Buf *b, uint32_t v)
{
	const unsigned char c[4] = { (unsigned char)(v >> 24),
								 (unsigned char)(v >> 16),
								 (unsigned char)(v >> 8), (unsigned char)v };
	put(b, c, 4);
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
	pathf(out, size, "%s/pelf/%s/%s-%s", home, PELF_RELEASE, PELF_MEMBER,
		  a->arch);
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

static void fetch_appbundle(const Arch *a)
{
	char path[4096], dir[4096], url[512], bin[4096], tarzst[4096],
		part[4096];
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

/* The runtime for the program's processor, by its ELF header: 64-bit,
 * little-endian, e_machine at byte 18. */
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
	for (size_t i = 0; i < ARCH_COUNT; i++)
		if (ARCHES[i].machine == machine)
			return &ARCHES[i];
	fprintf(stderr, "linuxpack: %s: no runtime for ELF machine %u\n",
			program, machine);
	exit(1);
}

/* ---- the icon ----------------------------------------------------------- */

static uint32_t crc32_of(const unsigned char *p, size_t n)
{
	static uint32_t table[256];
	if (!table[1]) {
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t c = i;
			for (int k = 0; k < 8; k++)
				c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			table[i] = c;
		}
	}
	uint32_t c = 0xFFFFFFFFu;
	for (size_t i = 0; i < n; i++)
		c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
	return c ^ 0xFFFFFFFFu;
}

static void png_chunk(Buf *png, const char *type, const Buf *data)
{
	Buf c = { 0 };
	put(&c, type, 4);
	if (data)
		put(&c, data->p, data->n);
	put32be(png, (uint32_t)(c.n - 4));
	put(png, c.p, c.n);
	put32be(png, crc32_of(c.p, c.n));
	free(c.p);
}

#define ICON 256

/* A window, the library's subject and its name's: a dark body, a lighter
 * titlebar with one red control, and a blue triangle for the scene. Drawn
 * at the pixel centres with no antialiasing, which at 256 pixels reads as
 * the same picture. */
static void icon_pixel(int x, int y, unsigned char rgba[4])
{
	const double px = x + 0.5, py = y + 0.5;
	memset(rgba, 0, 4);
	/* The rounded body: 16..240 by 32..224, corners of 12. */
	const double cx = px < 28.0 ? 28.0 : px > 228.0 ? 228.0 : px;
	const double cy = py < 44.0 ? 44.0 : py > 212.0 ? 212.0 : py;
	if (px < 16.0 || px > 240.0 || py < 32.0 || py > 224.0 ||
		(px - cx) * (px - cx) + (py - cy) * (py - cy) > 144.0)
		return;
	static const unsigned char BODY[4] = { 0x1e, 0x24, 0x30, 0xff };
	static const unsigned char BAR[4]  = { 0x3a, 0x4a, 0x66, 0xff };
	static const unsigned char DOT[4]  = { 0xe0, 0x6c, 0x5c, 0xff };
	static const unsigned char TRI[4]  = { 0x6a, 0xa0, 0xe0, 0xff };
	memcpy(rgba, py < 68.0 ? BAR : BODY, 4);
	if ((px - 214.0) * (px - 214.0) + (py - 50.0) * (py - 50.0) <= 49.0)
		memcpy(rgba, DOT, 4);
	/* (60,196), (128,96), (196,196): under both slopes, above the base. */
	if (py <= 196.0 && py >= 96.0 + (128.0 - px) * 100.0 / 68.0 &&
		py >= 96.0 + (px - 128.0) * 100.0 / 68.0)
		memcpy(rgba, TRI, 4);
}

/* The icon as a PNG: RGBA, its zlib stream made of stored blocks, which
 * needs no deflate -- 256 kB that the package's own compression takes
 * down to almost nothing. */
static void icon_png(Buf *png)
{
	Buf raw = { 0 };
	for (int y = 0; y < ICON; y++) {
		put8(&raw, 0);
		for (int x = 0; x < ICON; x++) {
			unsigned char rgba[4];
			icon_pixel(x, y, rgba);
			put(&raw, rgba, 4);
		}
	}
	Buf z = { 0 };
	put8(&z, 0x78);
	put8(&z, 0x01);
	uint32_t s1 = 1, s2 = 0;
	for (size_t i = 0; i < raw.n; i++) {
		s1 = (s1 + raw.p[i]) % 65521u;
		s2 = (s2 + s1) % 65521u;
	}
	for (size_t at = 0; at < raw.n;) {
		const size_t len = raw.n - at < 65535 ? raw.n - at : 65535;
		put8(&z, at + len == raw.n ? 1 : 0);
		put8(&z, (unsigned)(len & 0xFF));
		put8(&z, (unsigned)(len >> 8));
		put8(&z, (unsigned)(~len & 0xFF));
		put8(&z, (unsigned)((~len >> 8) & 0xFF));
		put(&z, raw.p + at, len);
		at += len;
	}
	put32be(&z, (s2 << 16) | s1);
	free(raw.p);

	static const unsigned char SIGNATURE[8] = { 0x89, 'P',  'N',  'G',
												0x0d, 0x0a, 0x1a, 0x0a };
	put(png, SIGNATURE, 8);
	Buf ihdr = { 0 };
	put32be(&ihdr, ICON);
	put32be(&ihdr, ICON);
	put8(&ihdr, 8); /* bits a channel */
	put8(&ihdr, 6); /* RGBA */
	put8(&ihdr, 0);
	put8(&ihdr, 0);
	put8(&ihdr, 0);
	png_chunk(png, "IHDR", &ihdr);
	png_chunk(png, "IDAT", &z);
	png_chunk(png, "IEND", NULL);
	free(ihdr.p);
	free(z.p);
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
 * the header table, moved, with an entry for each. The table stays the
 * file's last bytes, which is where both runtimes look for the image. */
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
		shoff > n || shnum > (n - shoff) / 64 || shoff + shnum * 64 != n)
		return false;
	const unsigned char *strhdr = elf + shoff + strnd * 64;
	const uint64_t       stroff = get_le(strhdr + 24, 8);
	const uint64_t       strsz  = get_le(strhdr + 32, 8);
	if (stroff > shoff || strsz > shoff - stroff || strsz >= 0xffffffffu)
		return false;

	put(out, elf, (size_t)shoff);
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
	const char *const *docs;
	int                ndocs;
	const Arch        *arch;
	char               program[4096], epoch[32];
	const Buf         *icon;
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
			 "Terminal=false\n"
			 "Categories=Development;\n"
			 "X-AppImage-Version=%s\n",
			 j->name, j->name, j->version);
	pathf(p, sizeof p, "%s/%s.desktop", dir, j->name);
	write_text(p, desktop, 0644);
	pathf(p, sizeof p, "%s/fenestal.png", dir);
	write_bytes(p, j->icon->p, j->icon->n, 0644);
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
	fetch_appimage(j->arch);
	appimage_runtime(j->arch, rt, sizeof rt);
	size_t n;
	char  *bytes = fetch_read(rt, &n);
	if (!bytes) {
		fprintf(stderr, "linuxpack: %s: cannot read it\n", rt);
		exit(1);
	}
	const Buf head = { (unsigned char *)bytes, n, n };
	pathf(out, sizeof out, "%s/%s-%s.AppImage", j->tree, j->name,
		  j->arch->arch);
	join(out, &head, sqfs);
	free(bytes);
}

static void appbundle(const Job *j, const char *sqfs)
{
	char rt[4096], out[4096], id[512];
	fetch_appbundle(j->arch);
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
	pathf(out, sizeof out, "%s/%s-%s.sqfs.AppBundle", j->tree, j->name,
		  j->arch->arch);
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
	pathf(p, sizeof p, "%s/files/share/icons/hicolor/%dx%d/apps", dir, ICON,
		  ICON);
	fetch_mkdir_p(p);
	pathf(p, sizeof p, "%s/files/share/icons/hicolor/%dx%d/apps/%s.png",
		  dir, ICON, ICON, id);
	write_bytes(p, j->icon->p, j->icon->n, 0644);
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
	/* --device=all, not dri: KMS reads the keyboard and pointer from
	 * /dev/input, which dri leaves out. input alone would do, but flatpak
	 * before 1.15.6 refuses it at build-finish, and CI's Ubuntu has 1.14. */
	const char *const finish[] = { "flatpak", "build-finish", dir, command,
								   "--socket=wayland",
								   "--socket=fallback-x11",
								   "--share=ipc", "--device=all", NULL };
	run_or_die("flatpak build-finish", finish);
	/* The icon validator's sandbox is bubblewrap, which a container may
	 * not allow; the icon is this tool's own. */
	const char *const export[] = { "flatpak", "build-export",
								   "--disable-sandbox",
								   "--no-update-summary", timestamp, repo,
								   dir, "stable", NULL };
	run_or_die("flatpak build-export", export);
	pathf(out, sizeof out, "%s/%s-%s.flatpak", j->tree, j->name,
		  j->arch->arch);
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
			   "       linuxpack --into TREE --version V [--formats LIST]\n"
			   "                 [--doc FILE]... PROGRAM...\n");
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
	const char *tree = NULL, *version = NULL;
	unsigned    formats = FMT_APPIMAGE | FMT_APPBUNDLE | FMT_FLATPAK;
	int         ndocs = 0, nprogs = 0;
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (!strcmp(a, "--fetch")) {
			want_fetch = true;
		} else if (!strcmp(a, "--status")) {
			/* the default */
		} else if (!strcmp(a, "--into") || !strcmp(a, "--doc") ||
				   !strcmp(a, "--version") || !strcmp(a, "--formats")) {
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
		if (nprogs == 0 || !version) {
			usage(stderr);
			fprintf(stderr, "linuxpack: error: --into wants --version and "
							"a program\n");
			return 2;
		}
		Buf icon = { 0 };
		icon_png(&icon);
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
					  .icon    = &icon };
			pack(&j, formats);
		}
		fetch_rm_rf(work);
		free(icon.p);
		return 0;
	}
	if (nprogs > 0) {
		usage(stderr);
		fprintf(stderr, "linuxpack: error: programs want --into\n");
		return 2;
	}
	if (want_fetch) {
		for (size_t i = 0; i < ARCH_COUNT; i++) {
			fetch_appimage(&ARCHES[i]);
			fetch_appbundle(&ARCHES[i]);
		}
	}
	bool all = true;
	for (size_t i = 0; i < ARCH_COUNT; i++) {
		char       path[4096];
		const Arch *a = &ARCHES[i];
		appimage_runtime(a, path, sizeof path);
		bool ok = sha256_is(path, a->appimage);
		printf("AppImage runtime %s %s: %s\n", APPIMAGE_RELEASE, a->arch,
			   ok ? path : "not fetched -- --fetch");
		all = all && ok;
		appbundle_runtime(a, path, sizeof path);
		ok = sha256_is(path, a->appbundle);
		printf("pelf %s runtime %s: %s\n", PELF_RELEASE, a->arch,
			   ok ? path : "not fetched -- --fetch");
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
