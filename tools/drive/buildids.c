/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A bare machine's Vulkan drivers, layers and glvnd EGL vendors, their
 * ELF build ids, and whether each one's debug info is where a checker
 * looks for it: the half of the harness's debug-info pass that reads the
 * machine, staged and run there rather than shipped as a Python heredoc.
 *
 *     build-ids <file>     # the same, for one library, by hand
 *
 * With no argument, each library the machine's manifests name is read --
 * /usr/share/vulkan/icd.d, the explicit layers, /usr/share/glvnd's EGL
 * vendors, and libgallium*.so -- and a line each:
 *
 *     closed LIBGLX_nvidia.so.0
 *     info <build id> libvulkan_radeon.so have
 *
 * `have` and `miss` say whether /usr/lib/debug/.build-id/xx/rest.debug is
 * there; the harness prints what a checker lacks and fetches what is
 * missing from a debuginfod server, which needs no Python on the machine.
 */
#include <dirent.h>
#include <glob.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static const char *const CLOSED[] = { "libGLX_nvidia.", "libEGL_nvidia." };
static const char *const DIRS[] = { "/usr/lib", "/usr/lib/x86_64-linux-gnu",
									"/usr/lib/aarch64-linux-gnu" };
#define NDIRS (sizeof DIRS / sizeof DIRS[0])

/* A manifest's `"<key>": { ... "library_path": "..." }`: the first
 * library_path after the key's object opens. */
static bool library_path(const char *text, const char *key, char *out,
						 size_t n)
{
	char pat[64];
	snprintf(pat, sizeof pat, "\"%s\"", key);
	const char *p = strstr(text, pat);
	if (!p)
		return false;
	p += strlen(pat);
	while (*p && *p != ':')
		p++;
	const char *brace = strchr(p, '{');
	if (!brace)
		return false;
	const char *lp = strstr(brace, "\"library_path\"");
	if (!lp)
		return false;
	lp += strlen("\"library_path\"");
	while (*lp && *lp != ':')
		lp++;
	while (*lp == ':' || *lp == ' ' || *lp == '\t' || *lp == '\n' ||
		   *lp == '\r')
		lp++;
	if (*lp != '"')
		return false;
	lp++;
	const char *e = strchr(lp, '"');
	if (!e || (size_t)(e - lp) >= n)
		return false;
	memcpy(out, lp, (size_t)(e - lp));
	out[e - lp] = '\0';
	return true;
}

/* ---- the libraries ------------------------------------------------------- */

static char  *libs[512];
static size_t nlibs;

static void lib_add(const char *path)
{
	char real[4096];
	if (!realpath(path, real))
		return;
	struct stat st;
	if (stat(real, &st) != 0 || !S_ISREG(st.st_mode))
		return;
	for (size_t i = 0; i < nlibs; i++)
		if (!strcmp(libs[i], real))
			return;
	if (nlibs < sizeof libs / sizeof libs[0])
		libs[nlibs++] = strdup(real);
}

static void from_manifest(const char *pattern, const char *key)
{
	glob_t g;
	if (glob(pattern, 0, NULL, &g) != 0)
		return;
	for (size_t i = 0; i < g.gl_pathc; i++) {
		FILE *f = fopen(g.gl_pathv[i], "rb");
		if (!f)
			continue;
		char   buf[1 << 20];
		const size_t n = fread(buf, 1, sizeof buf - 1, f);
		fclose(f);
		buf[n] = '\0';
		char lp[4096];
		if (!library_path(buf, key, lp, sizeof lp))
			continue;
		lib_add(lp);
		for (size_t d = 0; d < NDIRS; d++) {
			char p[4300];
			snprintf(p, sizeof p, "%.4000s/%.200s", DIRS[d], lp);
			lib_add(p);
		}
	}
	globfree(&g);
}

static int by_name(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

/* ---- the build id -------------------------------------------------------- */

static bool build_id(const char *path, char *out, size_t n)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return false;
	size_t cap = 1 << 20, at = 0;
	char  *d   = malloc(cap);
	if (!d) {
		fclose(f);
		return false;
	}
	for (;;) {
		if (at + 65536 > cap) {
			cap *= 2;
			char *q = realloc(d, cap);
			if (!q) {
				free(d);
				fclose(f);
				return false;
			}
			d = q;
		}
		const size_t got = fread(d + at, 1, 65536, f);
		at += got;
		if (got < 65536)
			break;
	}
	fclose(f);
	/* The note's "GNU\0", and the header twelve bytes before it: namesz,
	 * descsz, type, little-endian. Type 3 is the build id, its name four
	 * bytes ("GNU\0"). */
	bool   ok = false;
	size_t i  = 0;
	while (i + 4 <= at) {
		size_t j = i;
		while (j + 4 <= at && memcmp(d + j, "GNU\0", 4) != 0)
			j++;
		if (j + 4 > at)
			break;
		i = j;
		if (i >= 12) {
			const unsigned char *h = (const unsigned char *)d + i - 12;
			const uint32_t namesz = (uint32_t)h[0] |
									(uint32_t)h[1] << 8 |
									(uint32_t)h[2] << 16 |
									(uint32_t)h[3] << 24;
			const uint32_t descsz = (uint32_t)h[4] |
									(uint32_t)h[5] << 8 |
									(uint32_t)h[6] << 16 |
									(uint32_t)h[7] << 24;
			const uint32_t typ = (uint32_t)h[8] | (uint32_t)h[9] << 8 |
								 (uint32_t)h[10] << 16 |
								 (uint32_t)h[11] << 24;
			if (typ == 3 && namesz == 4 && i + 4 + descsz <= at &&
				2 * (size_t)descsz + 1 <= n) {
				for (uint32_t k = 0; k < descsz; k++)
					snprintf(out + 2 * k, 3, "%02x",
							 (unsigned char)d[i + 4 + k]);
				ok = true;
				break;
			}
		}
		i++;
	}
	free(d);
	return ok;
}

static bool info_present(const char *bid)
{
	char p[256];
	snprintf(p, sizeof p, "/usr/lib/debug/.build-id/%c%c/%.96s.debug",
			 bid[0], bid[1], bid + 2);
	struct stat st;
	return stat(p, &st) == 0;
}

int main(int argc, char **argv)
{
	if (argc == 2) {
		char bid[96];
		if (build_id(argv[1], bid, sizeof bid))
			printf("%s\n", bid);
		return 0;
	}
	from_manifest("/usr/share/vulkan/icd.d/*.json", "ICD");
	from_manifest("/usr/share/vulkan/explicit_layer.d/*.json", "layer");
	from_manifest("/usr/share/glvnd/egl_vendor.d/*.json", "ICD");
	for (size_t d = 0; d < NDIRS; d++) {
		glob_t g;
		char   pat[4096];
		snprintf(pat, sizeof pat, "%s/libgallium*.so", DIRS[d]);
		if (glob(pat, 0, NULL, &g) != 0)
			continue;
		for (size_t i = 0; i < g.gl_pathc; i++)
			lib_add(g.gl_pathv[i]);
		globfree(&g);
	}
	qsort(libs, nlibs, sizeof libs[0], by_name);
	for (size_t i = 0; i < nlibs; i++) {
		const char *base = strrchr(libs[i], '/');
		base             = base ? base + 1 : libs[i];
		bool closed      = false;
		for (size_t c = 0; c < sizeof CLOSED / sizeof CLOSED[0]; c++)
			if (!strncmp(base, CLOSED[c], strlen(CLOSED[c])))
				closed = true;
		if (closed) {
			printf("closed %s\n", base);
			continue;
		}
		char bid[96];
		if (!build_id(libs[i], bid, sizeof bid))
			continue;
		printf("info %s %s %s\n", bid, base,
			   info_present(bid) ? "have" : "miss");
	}
	return 0;
}
