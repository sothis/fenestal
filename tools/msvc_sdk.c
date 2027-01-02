/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The MSVC CRT and the Windows SDK the win64-msvc tree cross-compiles on
 * Linux against.
 *
 *     msvc_sdk --fetch     # download, check, splat
 *     msvc_sdk --path      # the root, fetched first if need be
 *     msvc_sdk --status    # which, or that it is not
 *
 * cl is Microsoft's; the same tree on a Linux machine is built by clang-cl
 * with lld, which needs the CRT's and the Windows SDK's headers and
 * libraries and nothing else of Visual Studio. Microsoft's licence reaches
 * them through their own installer only, so xwin -- pinned here by its
 * archive's SHA-256 -- reads their manifest and lays them out under
 * ~/.local/state/fenestal, which survives `rm -rf build`. The layout is
 * xwin's splat: crt/ and sdk/, which is what clang-cl's -vctoolsdir and
 * -winsdkdir name. The debug CRT is not redistributable and is not in it:
 * that tree links the release runtime in every configuration.
 */
#include "fetchlib.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define VERSION "0.10.0"
#define ARCHIVE "xwin-" VERSION "-x86_64-unknown-linux-musl.tar.gz"
#define SHA256                                                             \
	"d870eb4b2f390878af6da1ccd3cf321d22fcb72720984853b4be732ae597fc88"
#define URL                                                                \
	"https://github.com/Jake-Shadle/xwin/releases/download/" VERSION     \
	"/" ARCHIVE
/* Visual Studio 17's package manifest by its own bytes. xwin fetches it
 * without a check -- the sum Microsoft's channel file gives for it, which is
 * in its address, is not the file's -- and the sum of every package it then
 * takes is in it. So it is fetched here, against the sum the file has, and
 * left where xwin looks for a copy of its own; the channel file is ours and
 * names this one manifest. A newer one is a new name, address and sum. */
#define VSMAN_NAME                                                         \
	"da49c304df0fff4e75c20849171840a06840e845ce814104d709dfb5cd461668"
#define VSMAN_SHA256                                                       \
	"d1d8109899558618035724949673f69f8c1b5704f542a2e76f31d87e425d5710"
#define VSMAN_URL                                                          \
	"https://download.visualstudio.microsoft.com/download/pr/"           \
	"95995f57-8355-4ff5-8d90-a7e1669fb3b3/" VSMAN_NAME                   \
	"/VisualStudio.vsman"
#define CHANNEL                                                            \
	"{\"channelItems\":[{"                                               \
	"\"id\":\"Microsoft.VisualStudio.Manifests.VisualStudio\","          \
	"\"version\":\"17.14.37906.3\",\"type\":\"Manifest\",\"payloads\":["  \
	"{\"fileName\":\"VisualStudio.vsman\",\"sha256\":\"" VSMAN_NAME       \
	"\",\"size\":30447538,\"url\":\"" VSMAN_URL "\"}]}]}\n"

static char  *home;
static char   root[4096], cache[4096], xwin[4096];
static char   manifest_stamp[4096], tool_stamp[4096];
static const char *const MARKERS[] = {
	"crt/include/vcruntime.h",
	"sdk/include/um/windows.h",
	"sdk/include/ucrt/stdio.h",
	"crt/lib/x64/libcmt.lib",
	"sdk/lib/ucrt/x64/ucrt.lib",
	"sdk/lib/um/x64/d3d12.lib",
};

static void paths(void)
{
	char *state = fetch_state();
	home        = malloc(4096);
	if (!home) {
		fprintf(stderr, "msvc_sdk: out of memory\n");
		exit(1);
	}
	snprintf(home, 4096, "%s/msvc-sdk", state);
	snprintf(root, sizeof root, "%s/splat", home);
	snprintf(cache, sizeof cache, "%s/cache", home);
	snprintf(xwin, sizeof xwin, "%s/xwin", home);
	snprintf(manifest_stamp, sizeof manifest_stamp, "%s/manifest", home);
	snprintf(tool_stamp, sizeof tool_stamp, "%s/xwin.stamp", home);
	free(state);
}

/* The file's text, trimmed of white space at both ends; "" when it is not
 * there. */
static void stamp(const char *path, char *out, size_t on)
{
	out[0]      = '\0';
	size_t n    = 0;
	char  *text = fetch_read(path, &n);
	if (!text)
		return;
	size_t a = 0, b = n;
	while (a < b && (text[a] == ' ' || text[a] == '\t' ||
					 text[a] == '\n' || text[a] == '\r'))
		a++;
	while (b > a && (text[b - 1] == ' ' || text[b - 1] == '\t' ||
					 text[b - 1] == '\n' || text[b - 1] == '\r'))
		b--;
	size_t l = b - a;
	if (l >= on)
		l = on - 1;
	memcpy(out, text + a, l);
	out[l] = '\0';
	free(text);
}

static bool markers_ok(void)
{
	for (size_t i = 0; i < sizeof MARKERS / sizeof MARKERS[0]; i++) {
		char p[8192];
		snprintf(p, sizeof p, "%s/%s", root, MARKERS[i]);
		if (!fetch_isfile(p))
			return false;
	}
	return true;
}

static bool ready(void)
{
	char s[128];
	stamp(manifest_stamp, s, sizeof s);
	return !strcmp(s, VSMAN_SHA256) && markers_ok();
}

static bool write_file(const char *path, const char *text)
{
	FILE *f = fopen(path, "wb");
	if (!f)
		return false;
	fputs(text, f);
	return fclose(f) == 0;
}

/* `url` to `path` unless it is there whole: a download that does not match
 * its pin is refused. */
static void get(const char *url, const char *path, const char *sha)
{
	char got[65];
	if (fetch_isfile(path) && fetch_sha256(path, got) &&
		!strcmp(got, sha))
		return;
	fprintf(stderr, "msvc_sdk: downloading %s\n", url);
	fflush(stderr);
	if (!fetch_download(url, path)) {
		fprintf(stderr, "msvc_sdk: %s: download failed\n", url);
		exit(1);
	}
	if (!fetch_sha256(path, got)) {
		fprintf(stderr, "msvc_sdk: %s: cannot read it\n", path);
		exit(1);
	}
	if (strcmp(got, sha)) {
		unlink(path);
		fprintf(stderr, "msvc_sdk: %s has SHA-256 %s, not the pinned %s\n",
				url, got, sha);
		exit(1);
	}
}

/* The xwin binary and its licences, and nothing outside home. */
static void unpack(const char *archive)
{
	Tar *t = fetch_tar_open(archive, TAR_GZ);
	if (!t) {
		fprintf(stderr, "msvc_sdk: %s: %s\n", archive, "cannot open it");
		exit(1);
	}
	while (fetch_tar_next(t)) {
		if (!fetch_tar_isreg(t))
			continue;
		const char *name = fetch_tar_name(t);
		const char *base = strrchr(name, '/');
		base             = base ? base + 1 : name;
		if (strcmp(base, "xwin") && strncmp(base, "LICENSE", 7))
			continue;
		bool  under = false;
		char *dest  = fetch_dest_raw(home, base, &under);
		if (!under || !dest) {
			fprintf(stderr,
					"msvc_sdk: %s names a path outside %s\n", name,
					home);
			fetch_tar_close(t);
			exit(1);
		}
		unsigned mode = fetch_tar_mode(t);
		if (!strcmp(base, "xwin"))
			mode |= 0111;
		unlink(dest);
		FILE *f  = fopen(dest, "wb");
		bool  ok = f && fetch_tar_to_file(t, f);
		if (f) {
			fchmod(fileno(f), mode);
			if (fclose(f) != 0)
				ok = false;
		}
		free(dest);
		if (!ok) {
			fprintf(stderr, "msvc_sdk: %s: cannot unpack it\n",
					archive);
			fetch_tar_close(t);
			exit(1);
		}
	}
	if (!fetch_tar_close(t)) {
		fprintf(stderr, "msvc_sdk: %s: cannot unpack it\n", archive);
		exit(1);
	}
}

static void fetch(void)
{
	fetch_mkdir_p(home);
	fetch_mkdir_p(cache);
	char archive[8192];
	snprintf(archive, sizeof archive, "%s/%s", cache, ARCHIVE);
	get(URL, archive, SHA256);
	/* The archive's pin is the version's as well: a xwin unpacked from
	 * another one is unpacked again. */
	char tool[128];
	snprintf(tool, sizeof tool, "%s %s", VERSION, SHA256);
	char have[128];
	stamp(tool_stamp, have, sizeof have);
	if (!fetch_isfile(xwin) || strcmp(have, tool)) {
		unpack(archive);
		char line[160];
		snprintf(line, sizeof line, "%s\n", tool);
		write_file(tool_stamp, line);
	}
	char dir[8192], vsman[8192 + 128], channel[8192 + 64];
	snprintf(dir, sizeof dir, "%s/dl", cache);
	fetch_mkdir_p(dir);
	snprintf(vsman, sizeof vsman, "%s/pkg_manifest_" VSMAN_NAME ".vsman",
			 dir);
	get(VSMAN_URL, vsman, VSMAN_SHA256);
	snprintf(channel, sizeof channel, "%s/channel.json", home);
	if (!write_file(channel, CHANNEL)) {
		fprintf(stderr, "msvc_sdk: %s: cannot write it\n", channel);
		exit(1);
	}
	/* A splat of another manifest lays out other headers and libraries: it
	 * is cleared rather than written over. */
	stamp(manifest_stamp, have, sizeof have);
	if (strcmp(have, VSMAN_SHA256)) {
		fetch_rm_rf(root);
		unlink(manifest_stamp);
	}
	const char *argv[] = { xwin,          "--accept-license",
						   "--cache-dir", cache,
						   "--manifest",  channel,
						   "--arch",      "x86_64",
						   "--variant",   "desktop",
						   "splat",       "--output",
						   root,          "--preserve-ms-arch-notation",
						   NULL };
	fprintf(stderr, "msvc_sdk: splatting the CRT and the Windows SDK\n");
	fflush(stderr);
	const int rc = fetch_run(argv);
	if (rc != 0) {
		fprintf(stderr, "msvc_sdk: xwin splat failed (%d)\n", rc);
		exit(1);
	}
	if (!markers_ok()) {
		fprintf(stderr, "msvc_sdk: %s is not whole after splatting\n",
				root);
		exit(1);
	}
	write_file(manifest_stamp, VSMAN_SHA256 "\n");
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
			printf("usage: msvc_sdk [-h] [--fetch] [--path] "
				   "[--status]\n");
			return 0;
		} else {
			fprintf(stderr,
					"usage: msvc_sdk [-h] [--fetch] [--path] "
					"[--status]\n"
					"msvc_sdk: error: unrecognized arguments: %s\n",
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
	printf("xwin %s: %s\n", VERSION,
		   ready() ? root : "not fetched -- --fetch");
	return ready() ? 0 : 1;
}
