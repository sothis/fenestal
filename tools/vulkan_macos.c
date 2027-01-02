/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The Vulkan loader and Khronos' validation layer, built here for x86-64
 * macOS, for a checker round on the Mac.
 *
 *     vulkan_macos --build       # fetch, check, build
 *     vulkan_macos --status      # where it is, or that it is not
 *     vulkan_macos --files       # what goes beside a program
 *
 * A Mac has MoltenVK and nothing in front of it: Khronos builds no loader
 * for one and Homebrew no longer does for an Intel Mac, and without a
 * loader there are no layers. These go beside the program for a checker
 * round alone -- the harness copies them -- and never into a tree. Built by
 * the macos tree's toolchain from one Vulkan SDK release's sources, each
 * archive pinned by its SHA-256. The sources and the build are kept under
 * ~/.local/state/fenestal, and survive `rm -rf build`.
 */
#include "fetchlib.h"
#include "json.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char root[4096];

static void root_of(const char *argv0)
{
	char self[4096];
	if (!realpath(argv0, self))
		snprintf(self, sizeof self, "%s", argv0);
	char *slash = strrchr(self, '/');
	for (int k = 0; k < 5 && slash; k++) {
		*slash = '\0';
		slash  = strrchr(self, '/');
	}
	snprintf(root, sizeof root, "%s", self);
}

#define SDK_TAG "vulkan-sdk-1.4.363.0"
#define GH "https://github.com/KhronosGroup/%s/archive/%s.tar.gz"

/* name, ref, SHA-256 of GitHub's archive. */
static const struct {
	const char *name, *ref, *sha;
} SOURCES[] = {
	{ "Vulkan-Headers", SDK_TAG,
	  "4a078be12bef21cfebc09d878b77a63cff9d68f899254a0b00d0e37ef73e7f7e" },
	{ "Vulkan-Loader", SDK_TAG,
	  "941eff558fc74f248745fb7df367640cf89a8457f216dae498a74ae14b6ba6f7" },
	{ "Vulkan-ValidationLayers", SDK_TAG,
	  "36720627913a591ae8ffc0f24b3c04f98af65242c9b7215d1944a85ff5b70e00" },
	{ "Vulkan-Utility-Libraries", "d498a40c2e1fa6ce49667e8aaa4472c0db623cda",
	  "84c35444280800fdfde09e947edc0a5a41afad73af712b75314af9ba8066a08b" },
	{ "SPIRV-Headers", "496543121ce6419f23d6fa5d7194ba66c36212d2",
	  "a9bb9c48713245eacf97cc539b6f1d45405a92d8813f8b82e635f0a085ee9898" },
	{ "SPIRV-Tools", "ef96ed763b43b59b33b31b362f09a02b729fa1c9",
	  "82c62146083fd558735a3171cf97cfc47903ca7d368482e87f94bd44883c0f00" },
};
#define SOURCES_N (sizeof SOURCES / sizeof SOURCES[0])

static char *home;
static char  src[4096], build_dir[4096], prefix[4096], out[4096];

#define LOADER "libvulkan.1.dylib"
#define LAYER "libVkLayer_khronos_validation.dylib"
#define LAYER_JSON "VkLayer_khronos_validation.json"
#define ICD_JSON "MoltenVK_icd.json"
#define LICENCE "Vulkan-LICENSE.txt"

static const char *const FILES[] = { LOADER, LAYER, LAYER_JSON, ICD_JSON,
									 LICENCE };

static void paths(void)
{
	char *state = fetch_state();
	home        = malloc(4096);
	if (!home) {
		fprintf(stderr, "vulkan_macos: out of memory\n");
		exit(1);
	}
	snprintf(home, 4096, "%s/vulkan-macos/1.4.363.0", state);
	snprintf(src, sizeof src, "%s/src", home);
	snprintf(build_dir, sizeof build_dir, "%s/b", home);
	snprintf(prefix, sizeof prefix, "%s/prefix", home);
	snprintf(out, sizeof out, "%s/out", home);
	free(state);
}

static bool ready(void)
{
	for (size_t i = 0; i < sizeof FILES / sizeof FILES[0]; i++) {
		char p[8300];
		snprintf(p, sizeof p, "%s/%s", out, FILES[i]);
		if (!fetch_isfile(p))
			return false;
	}
	return true;
}

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
static void die(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	exit(1);
}

/* tools/macos_sdk.c --path's answer, without the tool: the pinned SDK
 * under the state directory, or a stop. */
static void sdk_path(char *outp, size_t on)
{
	char *state = fetch_state();
	char  dir[4200], file[8300];
	snprintf(dir, sizeof dir, "%s/macos-sdk/MacOSX26.5.sdk", state);
	snprintf(file, sizeof file, "%s/SDKSettings.json", dir);
	size_t n    = 0;
	char  *text = fetch_read(file, &n);
	bool   ok   = false;
	if (text) {
		ok = strstr(text, "\"Version\"") != NULL;
		free(text);
	}
	if (!ok)
		die("vulkan_macos: macos_sdk: no macOS SDK 26.5 here; "
			"macos_sdk --fetch");
	snprintf(outp, on, "%s", dir);
	free(state);
}

static void mkdir_parents(const char *path)
{
	char buf[8300];
	snprintf(buf, sizeof buf, "%s", path);
	char *slash = strrchr(buf, '/');
	if (!slash)
		return;
	*slash = '\0';
	fetch_mkdir_p(buf);
}

/* One GitHub archive, its sha checked, extracted with one directory
 * stripped. */
static void fetch_one(size_t i)
{
	char archive[8300];
	snprintf(archive, sizeof archive, "%s/%s.tar.gz", src, SOURCES[i].name);
	char got[65] = "";
	if (!fetch_isfile(archive) ||
		!fetch_sha256(archive, got) || strcmp(got, SOURCES[i].sha)) {
		fprintf(stderr, "vulkan_macos: downloading %s\n",
				SOURCES[i].name);
		fflush(stderr);
		char url[8300];
		snprintf(url, sizeof url, GH, SOURCES[i].name, SOURCES[i].ref);
		if (!fetch_download(url, archive))
			die("vulkan_macos: %s: download failed", url);
	}
	if (!fetch_sha256(archive, got) || strcmp(got, SOURCES[i].sha)) {
		unlink(archive);
		die("vulkan_macos: %s has SHA-256 %s, not the pinned %s; "
			"removed",
			SOURCES[i].name, got, SOURCES[i].sha);
	}
	char tree[8300];
	snprintf(tree, sizeof tree, "%s/%s", src, SOURCES[i].name);
	fetch_rm_rf(tree);
	fetch_mkdir_p(tree);
	Tar *t = fetch_tar_open(archive, TAR_GZ);
	if (!t)
		die("vulkan_macos: %s: cannot open it", archive);
	while (fetch_tar_next(t)) {
		const char *name = fetch_tar_name(t);
		const char *slash = strchr(name, '/');
		if (!slash)
			continue;
		const char *inner = slash + 1;
		bool        under = false;
		char       *dest = fetch_dest_raw(tree, inner, &under);
		if (!under || !dest) {
			die("vulkan_macos: %s names a path outside %s", name,
				tree);
		}
		if (fetch_tar_isdir(t)) {
			fetch_mkdir_p(dest);
		} else if (fetch_tar_issym(t)) {
			mkdir_parents(dest);
			unlink(dest);
			if (symlink(fetch_tar_link(t), dest) != 0)
				die("vulkan_macos: %s: cannot link it", dest);
		} else if (fetch_tar_isreg(t)) {
			mkdir_parents(dest);
			unlink(dest);
			FILE *f = fopen(dest, "wb");
			bool  ok = f && fetch_tar_to_file(t, f);
			if (f) {
				fchmod(fileno(f), fetch_tar_mode(t));
				if (fclose(f) != 0)
					ok = false;
			}
			if (!ok)
				die("vulkan_macos: %s: cannot unpack it",
					archive);
		}
		free(dest);
	}
	if (!fetch_tar_close(t))
		die("vulkan_macos: %s: cannot unpack it", archive);
}

/* One project configured by the tree's macOS toolchain, which finds what was
 * made before it in `prefix`, built, and installed there where asked. */
static void cmake_one(const char *name, const char *const *defs, int ndefs,
					  const char *const *targets, int ntargets,
					  bool install)
{
	char sdk[4200];
	sdk_path(sdk, sizeof sdk);
	char chain[8300];
	snprintf(chain, sizeof chain, "%s/toolchain.cmake", home);
	FILE *f = fopen(chain, "w");
	if (!f)
		die("vulkan_macos: %s: cannot write it", chain);
	fprintf(f, "include(%s/cmake/macos-x86_64.cmake)\n"
			   "list(APPEND CMAKE_FIND_ROOT_PATH %s)\n",
			root, prefix);
	fclose(f);
	setenv("FNL_MACOS_SDK", sdk, 1);
	char srcd[8300], bld[8300];
	snprintf(srcd, sizeof srcd, "%s/%s", src, name);
	snprintf(bld, sizeof bld, "%s/%s", build_dir, name);
	const char *argv[64];
	int   k = 0;
	argv[k++] = "cmake";
	argv[k++] = "-S";
	argv[k++] = srcd;
	argv[k++] = "-B";
	argv[k++] = bld;
	char a[8400];
	snprintf(a, sizeof a, "-DCMAKE_TOOLCHAIN_FILE=%s", chain);
	argv[k++] = a;
	char b[8400];
	snprintf(b, sizeof b, "-DFNL_MACOS_SDK=%s", sdk);
	argv[k++] = b;
	argv[k++] = "-DCMAKE_BUILD_TYPE=Release";
	char c[8400];
	snprintf(c, sizeof c, "-DCMAKE_INSTALL_PREFIX=%s", prefix);
	argv[k++] = c;
	char d[8400];
	snprintf(d, sizeof d, "-DCMAKE_PREFIX_PATH=%s", prefix);
	argv[k++] = d;
	for (int i = 0; i < ndefs; i++)
		argv[k++] = defs[i];
	argv[k] = NULL;
	if (fetch_run((const char *const *)argv) != 0)
		die("vulkan_macos: cmake %s failed", name);
	char jobs[16];
	snprintf(jobs, sizeof jobs, "%ld",
			 sysconf(_SC_NPROCESSORS_ONLN) > 0
				 ? sysconf(_SC_NPROCESSORS_ONLN)
				 : 4);
	const int nt = ntargets ? ntargets : 1;
	for (int i = 0; i < nt; i++) {
		k        = 0;
		argv[k++] = "cmake";
		argv[k++] = "--build";
		argv[k++] = bld;
		argv[k++] = "-j";
		argv[k++] = jobs;
		if (ntargets) {
			argv[k++] = "--target";
			argv[k++] = targets[i];
		}
		argv[k] = NULL;
		if (fetch_run((const char *const *)argv) != 0)
			die("vulkan_macos: building %s failed", name);
	}
	if (install) {
		const char *ins[] = { "cmake", "--install", bld, NULL };
		char       *said  = NULL;
		size_t      sn    = 0;
		const int   rc    = fetch_capture(ins, &said, &sn);
		free(said);
		if (rc != 0)
			die("vulkan_macos: installing %s failed", name);
	}
}

static void copy_file(const char *from, const char *to)
{
	if (!fetch_copy(from, to))
		die("vulkan_macos: %s: cannot copy it", from);
}

static void write_whole(const char *path, const char *text, size_t n)
{
	FILE *f  = fopen(path, "wb");
	bool  ok = f && fwrite(text, 1, n, f) == n;
	if (f && fclose(f) != 0)
		ok = false;
	if (!ok)
		die("vulkan_macos: %s: cannot write it", path);
}

static void build(void)
{
	fetch_mkdir_p(src);
	for (size_t i = 0; i < SOURCES_N; i++)
		fetch_one(i);
	fetch_rm_rf(build_dir);
	fetch_rm_rf(prefix);
	cmake_one("Vulkan-Headers", NULL, 0, NULL, 0, true);
	{
		const char *defs[] = { "-DBUILD_TESTS=OFF" };
		const char *tg[]   = { "vulkan" };
		cmake_one("Vulkan-Loader", defs, 1, tg, 1, false);
	}
	{
		const char *defs[] = { "-DSPIRV_HEADERS_ENABLE_TESTS=OFF" };
		cmake_one("SPIRV-Headers", defs, 1, NULL, 0, true);
	}
	{
		const char *defs[] = { "-DBUILD_TESTS=OFF",
							   "-DUPDATE_DEPS=OFF" };
		cmake_one("Vulkan-Utility-Libraries", defs, 2, NULL, 0, true);
	}
	{
		char     headers[8300];
		snprintf(headers, sizeof headers, "-DSPIRV-Headers_SOURCE_DIR=%s/"
										  "SPIRV-Headers",
				 src);
		const char *defs[] = { headers, "-DSPIRV_SKIP_TESTS=ON",
							   "-DSPIRV_SKIP_EXECUTABLES=ON",
							   "-DSPIRV_WERROR=OFF",
							   "-DBUILD_SHARED_LIBS=OFF" };
		cmake_one("SPIRV-Tools", defs, 5, NULL, 0, true);
	}
	char layer_bld[8300];
	snprintf(layer_bld, sizeof layer_bld, "%s/Vulkan-ValidationLayers",
			 build_dir);
	{
		const char *defs[] = { "-DBUILD_TESTS=OFF",
							   "-DUPDATE_DEPS=OFF",
							   "-DBUILD_WERROR=OFF" };
		cmake_one("Vulkan-ValidationLayers", defs, 3, NULL, 0, false);
	}
	fetch_rm_rf(out);
	fetch_mkdir_p(out);
	char loader_bld[8300];
	snprintf(loader_bld, sizeof loader_bld, "%s/Vulkan-Loader",
			 build_dir);
	{
		char from[8300], to[8300];
		snprintf(from, sizeof from, "%.8200s/loader/%s", loader_bld, LOADER);
		snprintf(to, sizeof to, "%s/%s", out, LOADER);
		copy_file(from, to);
		snprintf(from, sizeof from, "%.8200s/layers/%s", layer_bld, LAYER);
		snprintf(to, sizeof to, "%s/%s", out, LAYER);
		copy_file(from, to);
	}
	/* The layer's manifest names its library beside it, as here. */
	{
		char from[8300], to[8300];
		snprintf(from, sizeof from, "%.8200s/layers/%s", layer_bld,
				 LAYER_JSON);
		snprintf(to, sizeof to, "%s/%s", out, LAYER_JSON);
		size_t n    = 0;
		char  *text = fetch_read(from, &n);
		if (!text)
			die("vulkan_macos: %s: cannot read it", from);
		char  err[256];
		JVal *doc = json_parse(text, err, sizeof err);
		if (!doc)
			die("vulkan_macos: %s: %s", from, err);
		if (!json_set_str(json_get(doc, "layer"), "library_path",
						  "./" LAYER))
			die("vulkan_macos: %s: cannot set it", from);
		Str said = { 0 };
		json_write(doc, 4, &said);
		if (said.n && said.p[said.n - 1] == '\n')
			said.n--;
		write_whole(to, said.p, said.n);
		free(said.p);
		json_free(doc);
		free(text);
	}
	{
		const char *icd =
			"{\"file_format_version\": \"1.0.0\", "
			"\"ICD\": {\"library_path\": \"./libMoltenVK.dylib\", "
			"\"api_version\": \"1.4.0\", "
			"\"is_portability_driver\": true}}";
		char  err[256];
		JVal *doc = json_parse(icd, err, sizeof err);
		if (!doc)
			die("vulkan_macos: %s", err);
		Str said = { 0 };
		json_write(doc, 4, &said);
		if (said.n && said.p[said.n - 1] == '\n')
			said.n--;
		char path[8300];
		snprintf(path, sizeof path, "%s/%s", out, ICD_JSON);
		write_whole(path, said.p, said.n);
		free(said.p);
		json_free(doc);
	}
	{
		char from[8300], to[8300];
		snprintf(from, sizeof from, "%s/Vulkan-Loader/LICENSE.txt", src);
		snprintf(to, sizeof to, "%s/%s", out, LICENCE);
		copy_file(from, to);
	}
	printf("Vulkan loader and validation layer (%s): %s\n", SDK_TAG, out);
}

int main(int argc, char **argv)
{
	root_of(argc > 0 ? argv[0] : "vulkan_macos");
	paths();
	bool want_build = false, want_files = false;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--build")) {
			want_build = true;
		} else if (!strcmp(argv[i], "--files")) {
			want_files = true;
		} else if (!strcmp(argv[i], "--status")) {
			/* the default */
		} else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
			printf("usage: vulkan_macos [-h] [--build] [--files] "
				   "[--status]\n");
			return 0;
		} else {
			fprintf(stderr,
					"usage: vulkan_macos [-h] [--build] [--files] "
					"[--status]\n"
					"vulkan_macos: error: unrecognized arguments: "
					"%s\n",
					argv[i]);
			return 2;
		}
	}
	if (want_build) {
		build();
		return 0;
	}
	if (want_files) {
		if (!ready())
			die("vulkan_macos: not built -- --build");
		for (size_t i = 0; i < sizeof FILES / sizeof FILES[0]; i++)
			printf("%s/%s\n", out, FILES[i]);
		return 0;
	}
	printf("%s for macOS: %s\n", SDK_TAG,
		   ready() ? out : "not built -- --build");
	return ready() ? 0 : 1;
}
