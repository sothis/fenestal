/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Each program of the macOS tree as an app bundle beside it, as a Mac's
 * downloads are.
 *
 *     macpack --into <tree> --version <v> [--icon <file.icns>]
 *             [--doc <file>]... [--vulkan] <program>...
 *     macpack --fetch              # this host's rcodesign: download, check
 *     macpack --status             # which signer, and where
 *
 * Each program becomes <tree>/<program>.app: the program, universal as
 * the tree's is, in Contents/MacOS; an Info.plist naming it
 * io.github.sothis.fenestal.<program>; the icon and the --doc files in
 * Contents/Resources. --vulkan puts MoltenVK in the next program's
 * Contents/Frameworks, where the library looks for it beside the
 * executable's own (src/renderer/vulkan/vk_load.c), with its licence in
 * Resources; a program with no Vulkan scene goes without it and lists the
 * Vulkan GPUs no less, stepping past a runtime that is not there.
 *
 * Signed ad hoc, inside out, MoltenVK first, since the bundle's seal
 * covers what it holds: by Apple's codesign where the host has it -- a
 * Mac, CI's among them -- and elsewhere by rcodesign (apple-codesign, a
 * static build for each Linux processor, pinned by SHA-256 and kept under
 * the state directory), which signs a bundle's Mach-O itself. That is no
 * Developer ID's signature: a bundle downloaded by a browser is still
 * quarantined and Gatekeeper asks before it opens. A host with neither
 * leaves the bundle unsealed and says so: the arm64 slice keeps the
 * signature ld64.lld gives it, which is all an Apple processor asks of a
 * program to run it. DESIGN *macOS app bundles*.
 *
 * The tree's own layout is not changed: the harness and the -dyn twins
 * take the programs beside the bundles as before.
 */
#include "fetchlib.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

/* ---- the pins ----------------------------------------------------------- */

#define RCODESIGN_RELEASE "0.29.0"
/* A format: its % is doubled. */
#define RCODESIGN_URL                                                      \
	"https://github.com/indygreg/apple-platform-rs/releases/download/"   \
	"apple-codesign%%2F" RCODESIGN_RELEASE "/apple-codesign-"            \
	RCODESIGN_RELEASE "-"

/* Each Linux host's static build: the release's tarball, and the program
 * in it, checked again before each use. */
typedef struct {
	const char *machine; /* uname -m */
	const char *triple;
	const char *tarball;
	const char *program;
} Signer;

static const Signer SIGNERS[] = {
	{ "x86_64", "x86_64-unknown-linux-musl",
	  "dbe85cedd8ee4217b64e9a0e4c2aef92ab8bcaaa41f20bde99781ff02e600002",
	  "dab9a7465f96aba3c81e793775510f745b91a46b6418e89f7317b5d8fc7bcea2" },
	{ "aarch64", "aarch64-unknown-linux-musl",
	  "4af92c87ddf52f5f2d1258a3b4e56c7dcb8f1b2468df744976c5f139e031961f",
	  "79e9d9a5e36df464f42d23da5ccb97f041b0ad3207e57c9dc0053198193441f5" },
};
#define SIGNER_COUNT (sizeof SIGNERS / sizeof SIGNERS[0])

#define APP_ID_PREFIX "io.github.sothis.fenestal."
/* cmake/macos-x86_64.cmake's CMAKE_OSX_DEPLOYMENT_TARGET: the two change
 * together. */
#define MIN_SYSTEM "13.0"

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
		fprintf(stderr, "macpack: a path longer than %zu bytes\n", size);
		exit(1);
	}
}

static const char *base_name(const char *path)
{
	const char *slash = strrchr(path, '/');
	return slash ? slash + 1 : path;
}

static void copy_or_die(const char *src, const char *dst)
{
	if (!fetch_copy(src, dst)) {
		fprintf(stderr, "macpack: %s to %s: cannot copy it\n", src, dst);
		exit(1);
	}
}

static void write_text(const char *path, const char *text)
{
	FILE *f  = fopen(path, "wb");
	bool  ok = f && fputs(text, f) >= 0;
	if (f && fclose(f) != 0)
		ok = false;
	if (!ok) {
		fprintf(stderr, "macpack: %s: cannot write it\n", path);
		exit(1);
	}
}

/* codesign on PATH, or NULL: a Mac's, which no other system has. */
static const char *codesign_path(void)
{
	static char found[4096];
	const char *path = getenv("PATH");
	while (path && *path) {
		const char  *colon = strchr(path, ':');
		const size_t l = colon ? (size_t)(colon - path) : strlen(path);
		if (l > 0 && l < sizeof found - 10) {
			memcpy(found, path, l);
			memcpy(found + l, "/codesign", 10);
			struct stat st;
			if (stat(found, &st) == 0 && S_ISREG(st.st_mode) &&
				(st.st_mode & 0111))
				return found;
		}
		path = colon ? colon + 1 : NULL;
	}
	return NULL;
}

/* This host's rcodesign build, or NULL where the release has none. */
static const Signer *host_signer(void)
{
#if defined(__linux__)
	struct utsname u;
	if (uname(&u) != 0)
		return NULL;
	for (size_t i = 0; i < SIGNER_COUNT; i++)
		if (!strcmp(u.machine, SIGNERS[i].machine) ||
			(!strcmp(u.machine, "arm64") &&
			 !strcmp(SIGNERS[i].machine, "aarch64")))
			return &SIGNERS[i];
#endif
	return NULL;
}

static void signer_path(const Signer *s, char *out, size_t size)
{
	char *home = fetch_state();
	pathf(out, size, "%s/rcodesign/%s/%s/rcodesign", home,
		  RCODESIGN_RELEASE, s->machine);
	free(home);
}

static bool sha256_is(const char *path, const char *want)
{
	char got[65];
	return fetch_isfile(path) && fetch_sha256(path, got) &&
		   !strcmp(got, want);
}

/* The release's tarball, checked, and the program out of it, checked:
 * true when it is in place. */
static bool take_signer(const Signer *s, const char *dir, const char *prog)
{
	char tarball[4352], url[512], member[256];
	pathf(tarball, sizeof tarball, "%s/apple-codesign.tar.gz", dir);
	pathf(url, sizeof url, RCODESIGN_URL "%s.tar.gz", s->triple);
	fprintf(stderr, "macpack: downloading %s\n", url);
	fflush(stderr);
	if (!fetch_download(url, tarball)) {
		fprintf(stderr, "macpack: %s: download failed\n", url);
		return false;
	}
	if (!sha256_is(tarball, s->tarball)) {
		unlink(tarball);
		fprintf(stderr, "macpack: %s is not the pinned %s; removed\n", url,
				s->tarball);
		return false;
	}
	pathf(member, sizeof member, "apple-codesign-" RCODESIGN_RELEASE
		  "-%s/rcodesign", s->triple);
	Tar *t     = fetch_tar_open(tarball, TAR_GZ);
	bool found = false;
	while (t && !found && fetch_tar_next(t)) {
		if (strcmp(fetch_tar_name(t), member) || !fetch_tar_isreg(t))
			continue;
		FILE *f = fopen(prog, "wb");
		found   = f && fetch_tar_to_file(t, f);
		if (f && fclose(f) != 0)
			found = false;
	}
	if (t)
		fetch_tar_close(t);
	unlink(tarball);
	chmod(prog, 0755);
	if (!found || !sha256_is(prog, s->program)) {
		unlink(prog);
		fprintf(stderr, "macpack: no pinned rcodesign in %s\n", url);
		return false;
	}
	return true;
}

static bool fetch_signer(const Signer *s)
{
	char prog[4096], dir[4096];
	signer_path(s, prog, sizeof prog);
	if (sha256_is(prog, s->program))
		return true;
	pathf(dir, sizeof dir, "%s", prog);
	*strrchr(dir, '/') = '\0';
	/* Asked again under the lock: another build may have been at it. */
	const int  lock = fetch_lock(dir);
	const bool ok   = sha256_is(prog, s->program) ||
					take_signer(s, dir, prog);
	if (lock >= 0)
		close(lock);
	return ok;
}

typedef struct {
	const char  *tree, *version, *icon;
	const char **docs;
	int          ndocs;
	const char  *codesign;  /* Apple's, on a Mac */
	char         rcodesign[4096]; /* or the pinned one, elsewhere */
} Pack;

static void sign_with(const char *what, const char *const *argv,
					  const char *path)
{
	const int status = fetch_run(argv);
	if (status != 0) {
		fprintf(stderr, "macpack: %s refused %s (%d)\n", what, path, status);
		exit(1);
	}
}

/* Ad hoc, the bundle last: its seal covers what it holds. rcodesign signs
 * the Mach-O inside a bundle itself, inside out. */
static void sign(const Pack *k, const char *app, const char *molten)
{
	if (k->codesign) {
		if (molten[0]) {
			const char *const argv[] = { k->codesign, "--force", "--sign",
										 "-", molten, NULL };
			sign_with("codesign", argv, molten);
		}
		const char *const argv[] = { k->codesign, "--force", "--sign", "-",
									 app, NULL };
		sign_with("codesign", argv, app);
	} else if (k->rcodesign[0]) {
		const char *const argv[] = { k->rcodesign, "sign", app, NULL };
		sign_with("rcodesign", argv, app);
	}
}

static void bundle(const Pack *k, const char *name, bool vulkan)
{
	char app[4096], dir[4352], p[4608];
	pathf(app, sizeof app, "%s/%s.app", k->tree, name);
	fetch_rm_rf(app);

	pathf(dir, sizeof dir, "%s/Contents/MacOS", app);
	fetch_mkdir_p(dir);
	pathf(p, sizeof p, "%s/%s", k->tree, name);
	char exe[4608];
	pathf(exe, sizeof exe, "%s/%s", dir, name);
	copy_or_die(p, exe);
	chmod(exe, 0755);

	pathf(dir, sizeof dir, "%s/Contents/Resources", app);
	fetch_mkdir_p(dir);
	for (int i = 0; i < k->ndocs; i++) {
		pathf(p, sizeof p, "%s/%s", dir, base_name(k->docs[i]));
		copy_or_die(k->docs[i], p);
	}
	char icon_key[256] = "";
	if (k->icon) {
		pathf(p, sizeof p, "%s/fenestal.icns", dir);
		copy_or_die(k->icon, p);
		pathf(icon_key, sizeof icon_key,
			  "    <key>CFBundleIconFile</key>\n"
			  "    <string>fenestal</string>\n");
	}

	char molten[4608] = "";
	if (vulkan) {
		pathf(p, sizeof p, "%s/MoltenVK-LICENSE.txt", k->tree);
		char lic[4608];
		pathf(lic, sizeof lic, "%s/MoltenVK-LICENSE.txt", dir);
		copy_or_die(p, lic);
		pathf(dir, sizeof dir, "%s/Contents/Frameworks", app);
		fetch_mkdir_p(dir);
		pathf(p, sizeof p, "%s/libMoltenVK.dylib", k->tree);
		pathf(molten, sizeof molten, "%s/libMoltenVK.dylib", dir);
		copy_or_die(p, molten);
	}

	char plist[4096];
	pathf(plist, sizeof plist,
		  "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
		  "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
		  "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
		  "<plist version=\"1.0\">\n"
		  "<dict>\n"
		  "    <key>CFBundleExecutable</key>\n"
		  "    <string>%s</string>\n"
		  "    <key>CFBundleIdentifier</key>\n"
		  "    <string>" APP_ID_PREFIX "%s</string>\n"
		  "    <key>CFBundleName</key>\n"
		  "    <string>%s</string>\n"
		  "%s"
		  "    <key>CFBundlePackageType</key>\n"
		  "    <string>APPL</string>\n"
		  "    <key>CFBundleInfoDictionaryVersion</key>\n"
		  "    <string>6.0</string>\n"
		  "    <key>CFBundleShortVersionString</key>\n"
		  "    <string>%s</string>\n"
		  "    <key>CFBundleVersion</key>\n"
		  "    <string>%s</string>\n"
		  "    <key>LSMinimumSystemVersion</key>\n"
		  "    <string>" MIN_SYSTEM "</string>\n"
		  "    <key>NSHighResolutionCapable</key>\n"
		  "    <true/>\n"
		  "</dict>\n"
		  "</plist>\n",
		  name, name, name, icon_key, k->version, k->version);
	pathf(p, sizeof p, "%s/Contents/Info.plist", app);
	write_text(p, plist);

	sign(k, app, molten);
	printf("macpack: %s%s\n", app,
		   k->codesign || k->rcodesign[0] ? ", signed ad hoc" : "");
}

static void usage(FILE *f)
{
	fprintf(f, "usage: macpack --into <tree> --version <v> "
			   "[--icon <file.icns>] [--doc <file>]... "
			   "[--vulkan] <program>...\n"
			   "       macpack --fetch | --status\n");
}

/* --fetch puts this host's rcodesign in place; --status says where it is. */
static int signer_command(bool fetch)
{
	const char   *codesign = codesign_path();
	const Signer *s        = host_signer();
	if (codesign)
		printf("macpack: signs with %s\n", codesign);
	if (!s) {
		if (!codesign)
			printf("macpack: no rcodesign for this host: bundles go "
				   "unsealed\n");
		return 0;
	}
	char prog[4096];
	signer_path(s, prog, sizeof prog);
	if (fetch && !fetch_signer(s))
		return 1;
	const bool ok = sha256_is(prog, s->program);
	printf("macpack: rcodesign " RCODESIGN_RELEASE ": %s%s\n", prog,
		   ok ? "" : " (not fetched)");
	return ok || !fetch ? 0 : 1;
}

int main(int argc, char **argv)
{
	Pack k = { 0 };
	/* At most one --doc an argument: no list longer than argc. */
	k.docs = calloc((size_t)argc, sizeof *k.docs);
	if (!k.docs)
		return 1;
	int nprog = 0;
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		const bool  more = i + 1 < argc;
		if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
			usage(stdout);
			free(k.docs);
			return 0;
		} else if (!strcmp(a, "--fetch") || !strcmp(a, "--status")) {
			free(k.docs);
			return signer_command(!strcmp(a, "--fetch"));
		} else if (!strcmp(a, "--into") && more) {
			k.tree = argv[++i];
		} else if (!strcmp(a, "--version") && more) {
			k.version = argv[++i];
		} else if (!strcmp(a, "--icon") && more) {
			k.icon = argv[++i];
		} else if (!strcmp(a, "--doc") && more) {
			k.docs[k.ndocs++] = argv[++i];
		} else if (!strcmp(a, "--vulkan") && more && argv[i + 1][0] != '-') {
			nprog++;
			i++;
		} else if (a[0] != '-') {
			nprog++;
		} else {
			usage(stderr);
			free(k.docs);
			return 2;
		}
	}
	if (!k.tree || !k.version || nprog == 0 || argv[argc - 1][0] == '-') {
		usage(stderr);
		free(k.docs);
		return 2;
	}
	/* Apple's where it is, the pinned one elsewhere; neither on a host the
	 * release has no build for, where the bundles go unsealed. */
	k.codesign      = codesign_path();
	const Signer *s = k.codesign ? NULL : host_signer();
	if (s) {
		if (!fetch_signer(s)) {
			free(k.docs);
			return 1;
		}
		signer_path(s, k.rcodesign, sizeof k.rcodesign);
	} else if (!k.codesign) {
		fprintf(stderr, "macpack: no codesign or rcodesign for this host, "
						"so the bundles are not sealed: their arm64 slices "
						"keep the linker's signature\n");
	}

	/* The programs in a second pass, each with the --vulkan before it. */
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (!strcmp(a, "--into") || !strcmp(a, "--version") ||
			!strcmp(a, "--icon") || !strcmp(a, "--doc")) {
			i++;
		} else if (!strcmp(a, "--vulkan")) {
			bundle(&k, argv[++i], true);
		} else {
			bundle(&k, a, false);
		}
	}
	free(k.docs);
	return 0;
}
