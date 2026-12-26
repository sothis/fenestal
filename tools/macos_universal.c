/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Join the two macOS slices into the tree of universal binaries.
 *
 *     macos_universal [--variant release] [--out DIR] [--x86 DIR]
 *                     [--arm DIR] [--lipo PROGRAM]
 *
 * `build/macos/macos-x86_64/<variant>` and
 * `build/macos/macos-arm64/<variant>` are one architecture each, because
 * the archive is made from one module of bitcode (DESIGN *Cross-compiling
 * for macOS*). This copies the x86-64 slice to
 * `build/macos/macos-universal/<variant>` and replaces every library and
 * program with the two slices joined by lipo. The static archive is one
 * object in each: lipo joins the archives where it can, and otherwise the
 * member is joined and the archive remade.
 *
 * --x86 and --arm name the slices' trees in place of those, --out the
 * joined one. `lipo` is --lipo, else `FNL_LIPO`, else `llvm-lipo-21`,
 * `llvm-lipo` or `lipo`. A Mac's `codesign`, where it exists, signs each
 * joined file ad hoc, which Apple's processors require of all code.
 */
#include "fetchlib.h"

#include <dirent.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char root[8300];

static void root_of(const char *argv0)
{
	char self[8300];
	if (!realpath(argv0, self))
		snprintf(self, sizeof self, "%s", argv0);
	char *slash = strrchr(self, '/');
	for (int k = 0; k < 5 && slash; k++) {
		*slash = '\0';
		slash  = strrchr(self, '/');
	}
	snprintf(root, sizeof root, "%s", self);
}

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
static _Noreturn void die(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	exit(1);
}

/* The first of `names` on PATH, or NULL. */
static char *which_any(const char *const *names, int n)
{
	const char *path = getenv("PATH");
	if (!path)
		return NULL;
	for (int i = 0; i < n; i++) {
		const char *p = path;
		while (*p) {
			const char *colon = strchr(p, ':');
			const size_t l =
				colon ? (size_t)(colon - p) : strlen(p);
			char cand[8300];
			snprintf(cand, sizeof cand, "%.*s/%.255s", (int)l,
					 l ? p : ".", names[i]);
			struct stat st;
			if (stat(cand, &st) == 0 && S_ISREG(st.st_mode) &&
				access(cand, X_OK) == 0) {
				char *found = malloc(strlen(cand) + 1);
				if (!found)
					die("macos_universal: out of memory");
				strcpy(found, cand);
				return found;
			}
			p = colon ? colon + 1 : p + l;
		}
	}
	return NULL;
}

/* What a Mach-O file starts with: thin and fat, either byte order. */
static const unsigned char MACHO[8][4] = {
	{ 0xfe, 0xed, 0xfa, 0xce }, { 0xce, 0xfa, 0xed, 0xfe },
	{ 0xfe, 0xed, 0xfa, 0xcf }, { 0xcf, 0xfa, 0xed, 0xfe },
	{ 0xca, 0xfe, 0xba, 0xbe }, { 0xbe, 0xba, 0xfe, 0xca },
	{ 0xca, 0xfe, 0xba, 0xbf }, { 0xbf, 0xba, 0xfe, 0xca },
};

static bool is_macho(const char *path)
{
	unsigned char head[4];
	FILE         *f = fopen(path, "rb");
	if (!f)
		return false;
	const size_t got = fread(head, 1, 4, f);
	fclose(f);
	if (got < 4)
		return false;
	for (int i = 0; i < 8; i++)
		if (!memcmp(head, MACHO[i], 4))
			return true;
	return false;
}

static bool is_archive(const char *path)
{
	char   head[8];
	FILE  *f = fopen(path, "rb");
	if (!f)
		return false;
	const size_t got = fread(head, 1, 8, f);
	fclose(f);
	return got == 8 && !memcmp(head, "!<arch>\n", 8);
}

/* lipo -archs: its words, or none when it refuses. */
static int archs(const char *lipo, const char *path, char out[8][32])
{
	const char *argv[] = { lipo, "-archs", path, NULL };
	char       *text   = NULL;
	size_t      n      = 0;
	int         count  = 0;
	if (fetch_capture(argv, &text, &n) != 0) {
		free(text);
		return 0;
	}
	const char *p = text;
	while (*p && count < 8) {
		while (*p && (*p == ' ' || *p == '\t' || *p == '\n' ||
					  *p == '\r'))
			p++;
		const char *e = p;
		while (*e && !(*e == ' ' || *e == '\t' || *e == '\n' ||
					   *e == '\r'))
			e++;
		if (e > p) {
			snprintf(out[count++], 32, "%.*s", (int)(e - p), p);
		}
		p = e;
	}
	free(text);
	return count;
}

static bool has_both(char a[8][32], int n)
{
	bool x = false, r = false;
	for (int i = 0; i < n; i++) {
		if (!strcmp(a[i], "x86_64"))
			x = true;
		if (!strcmp(a[i], "arm64"))
			r = true;
	}
	return x && r;
}

/* One Mach-O file, thin in each slice, joined into the output. */
static bool merge_one(const char *lipo, const char *x86, const char *arm,
					  const char *out)
{
	char a[8][32];
	if (!is_archive(x86) && has_both(a, archs(lipo, x86, a))) {
		/* Already universal, as MoltenVK is: the x86-64 copy is the
		 * one to keep. */
		return fetch_copy(x86, out);
	}
	char tmp[8300];
	snprintf(tmp, sizeof tmp, "%.8200s.new", out);
	const char *argv[] = { lipo, "-create", x86, arm, "-output", tmp,
						   NULL };
	char       *said   = NULL;
	size_t      sn     = 0;
	const int   rc     = fetch_capture(argv, &said, &sn);
	free(said);
	if (rc != 0)
		return false;
	char got[8][32];
	if (!has_both(got, archs(lipo, tmp, got))) {
		unlink(tmp);
		return false;
	}
	return rename(tmp, out) == 0;
}

static int name_cmp(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

/* The directory's names, one slot each and sorted. Counted first and
 * filled in one go: an array that grows loses every name it held as far as
 * -fanalyzer can see, and the tree does not change under the tool. */
static int listdir(const char *dir, char ***names)
{
	DIR *d = opendir(dir);
	if (!d)
		return 0;
	int            n = 0;
	struct dirent *e;
	while ((e = readdir(d)) != NULL)
		if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
			n++;
	rewinddir(d);
	char **v = malloc(((size_t)n + 1) * sizeof *v);
	if (!v) {
		closedir(d);
		die("macos_universal: out of memory");
	}
	int at = 0;
	while (at < n && (e = readdir(d)) != NULL)
		if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
			v[at++] = strdup(e->d_name);
	closedir(d);
	if (at != n)
		die("macos_universal: %s changed while it was listed", dir);
	if (n > 1)
		qsort(v, (size_t)n, sizeof *v, name_cmp);
	*names = v;
	return n;
}

/* A static archive, by joining each member and remaking the archive. */
static bool merge_archive(const char *lipo, const char *ar, const char *x86,
						  const char *arm, const char *out)
{
	char tmpdir[] = "/tmp/macos-universal-XXXXXX";
	if (!mkdtemp(tmpdir))
		return false;
	char xdir[8300], adir[8300], fdir[8300];
	snprintf(xdir, sizeof xdir, "%s/x86", tmpdir);
	snprintf(adir, sizeof adir, "%s/arm", tmpdir);
	snprintf(fdir, sizeof fdir, "%s/fat", tmpdir);
	mkdir(xdir, 0777);
	mkdir(adir, 0777);
	mkdir(fdir, 0777);
	const char *archives[2] = { x86, arm };
	const char *theres[2]   = { xdir, adir };
	for (int i = 0; i < 2; i++) {
		const char *argv[] = { ar, "x", archives[i], NULL };
		if (fetch_run_in(theres[i], argv) != 0) {
			fetch_rm_rf(tmpdir);
			return false;
		}
	}
	char **xn = NULL, **an = NULL;
	const int nx = listdir(xdir, &xn);
	const int na = listdir(adir, &an);
	/* The members both archives hold, by name. */
	char **members = malloc((size_t)(nx < na ? nx : na) * sizeof *members);
	int    nm      = 0;
	if (!members)
		die("macos_universal: out of memory");
	for (int i = 0; i < nx; i++) {
		bool in = false;
		for (int k = 0; k < na; k++)
			if (!strcmp(xn[i], an[k]))
				in = true;
		if (!in)
			continue;
		if (!strcmp(xn[i], "__.SYMDEF") || !strcmp(xn[i], "SYMDEF") ||
			!strcmp(xn[i], "/") || !strcmp(xn[i], "//"))
			continue;
		char p[8300];
		struct stat st;
		snprintf(p, sizeof p, "%.8000s/%.255s", xdir, xn[i]);
		if (lstat(p, &st) != 0 || !S_ISREG(st.st_mode))
			continue;
		members[nm++] = xn[i];
	}
	bool ok = nm > 0;
	for (int i = 0; ok && i < nm; i++) {
		char a[8300], b[8300], c[8300];
		snprintf(a, sizeof a, "%.8000s/%.255s", xdir, members[i]);
		snprintf(b, sizeof b, "%.8000s/%.255s", adir, members[i]);
		snprintf(c, sizeof c, "%.8000s/%.255s", fdir, members[i]);
		ok = merge_one(lipo, a, b, c);
	}
	if (ok) {
		/* The archive is made at its destination: /tmp and the build
		 * tree need not be one filesystem. */
		char tmp_out[8300];
		snprintf(tmp_out, sizeof tmp_out, "%.8200s.new", out);
		char *argv[1024];
		int   k = 0;
		argv[k++] = (char *)ar;
		argv[k++] = (char *)"rcs";
		argv[k++] = tmp_out;
		if (nm > (int)(sizeof argv / sizeof argv[0]) - 4)
			die("macos_universal: more members than its list of %d holds",
				(int)(sizeof argv / sizeof argv[0]) - 4);
		for (int i = 0; i < nm; i++)
			argv[k++] = members[i];
		argv[k] = NULL;
		ok      = fetch_run_in(fdir, (const char *const *)argv) == 0 &&
			 rename(tmp_out, out) == 0;
	}
	free(members);
	for (int i = 0; i < nx; i++)
		free(xn[i]);
	for (int i = 0; i < na; i++)
		free(an[i]);
	free(xn);
	free(an);
	fetch_rm_rf(tmpdir);
	return ok;
}

static bool merge(const char *lipo, const char *ar, const char *x86,
				  const char *arm, const char *out)
{
	if (is_archive(x86)) {
		if (merge_one(lipo, x86, arm, out))
			return true;
		return merge_archive(lipo, ar, x86, arm, out);
	}
	return merge_one(lipo, x86, arm, out);
}

static void sign(const char *path)
{
	char *codesign = which_any((const char *const[]){ "codesign" }, 1);
	if (!codesign)
		return;
	const char *argv[] = { codesign, "--force", "--sign", "-", path,
						   NULL };
	char       *out    = NULL;
	size_t      n      = 0;
	if (fetch_capture(argv, &out, &n) != 0) {
		free(out);
		die("macos_universal: codesign refused %s", path);
	}
	free(out);
	free(codesign);
}

static void join(const char *lipo, const char *ar, const char *x86,
				 const char *arm, const char *outdir, char **names, int n)
{
	for (int i = 0; i < n; i++) {
		const char *name = names[i];
		char        there[8300], in[8300], out[8300];
		snprintf(there, sizeof there, "%.8000s/%.255s", arm, name);
		struct stat st;
		if (stat(there, &st) != 0)
			die("macos_universal: %s is not in %s", name, arm);
		snprintf(in, sizeof in, "%.8000s/%.255s", x86, name);
		snprintf(out, sizeof out, "%.8000s/%.255s", outdir, name);
		if (!merge(lipo, ar, in, there, out))
			die("macos_universal: cannot join %s", name);
		const size_t nl = strlen(name);
		if (nl < 2 || strcmp(name + nl - 2, ".a"))
			sign(out);
		char     a[8][32];
		const int na = archs(lipo, out, a);
		char     got[512] = "";
		size_t   at       = 0;
		for (int k = 0; k < na; k++) {
			const size_t rem = sizeof got - at;
			const int    m   = snprintf(got + at, rem, "%s%s",
									k ? " " : "", a[k]);
			/* snprintf's answer is what it wanted, not what it
			 * wrote: a truncated name must not move `at`. */
			if (m < 0 || (size_t)m >= rem)
				break;
			at += (size_t)m;
		}
		printf("macos_universal: %-24s %s\n", name,
			   na ? got : "archive");
	}
}

/* `path` made absolute: an archive taken apart into its members is read from
 * another directory (merge_archive()). */
static void whole_path(char *path, size_t size)
{
	char *full = realpath(path, NULL);
	if (!full)
		die("macos_universal: %s: cannot find it", path);
	snprintf(path, size, "%s", full);
	free(full);
}

int main(int argc, char **argv)
{
	root_of(argc > 0 ? argv[0] : "macos_universal");
	const char *variant = "release", *x86 = NULL, *arm = NULL,
			   *out = NULL, *lipo_arg = NULL;
	for (int i = 1; i < argc; i++) {
		const char *val = NULL;
		if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
			printf("usage: macos_universal [-h] [--variant V] "
				   "[--x86 DIR] [--arm DIR] [--out DIR] "
				   "[--lipo LIPO]\n");
			return 0;
		}
#define TAKE(opt)                                                          \
	(!strcmp(argv[i], opt) && i + 1 < argc ? (val = argv[++i])             \
	 : (!strncmp(argv[i], opt "=", strlen(opt) + 1)                        \
			? (val = argv[i] + strlen(opt) + 1)                        \
			: NULL))
		if (TAKE("--variant")) {
			variant = val;
		} else if (TAKE("--x86")) {
			x86 = val;
		} else if (TAKE("--arm")) {
			arm = val;
		} else if (TAKE("--out")) {
			out = val;
		} else if (TAKE("--lipo")) {
			lipo_arg = val;
		} else {
			fprintf(stderr,
					"macos_universal: error: unrecognized "
					"arguments: %s\n",
					argv[i]);
			return 2;
		}
#undef TAKE
	}

	char *lipo = NULL;
	if (lipo_arg) {
		lipo = strdup(lipo_arg);
	} else if (getenv("FNL_LIPO")) {
		lipo = strdup(getenv("FNL_LIPO"));
	} else {
		lipo = which_any((const char *const[]){ "llvm-lipo-21",
												"llvm-lipo", "lipo" },
						 3);
	}
	if (!lipo)
		die("macos_universal: no lipo (llvm-lipo-21, llvm-lipo, lipo)");
	char *ar = getenv("FNL_AR") ? strdup(getenv("FNL_AR"))
								: which_any((const char *const[]){
												"llvm-ar-21", "llvm-ar",
												"ar" },
											3);
	if (!ar)
		die("macos_universal: no ar (llvm-ar-21, llvm-ar, ar)");

	char xdir[8300], adir[8300];
	if (x86) {
		snprintf(xdir, sizeof xdir, "%s", x86);
	} else {
		snprintf(xdir, sizeof xdir, "%.8000s/build/macos/macos-x86_64/%.250s",
				 root, variant);
	}
	if (arm) {
		snprintf(adir, sizeof adir, "%s", arm);
	} else {
		snprintf(adir, sizeof adir, "%.8000s/build/macos/macos-arm64/%.250s",
				 root, variant);
	}
	char odir[8300];
	if (out) {
		snprintf(odir, sizeof odir, "%s", out);
	} else {
		snprintf(odir, sizeof odir,
				 "%.8000s/build/macos/macos-universal/%.250s", root, variant);
	}
	if (!fetch_isdir(xdir))
		die("macos_universal: no tree at %s", xdir);
	if (!fetch_isdir(adir))
		die("macos_universal: no tree at %s", adir);

	fetch_rm_rf(odir);
	/* The joined tree's own directory, and build/ above it after a clean
	 * sweep: the copy makes neither. */
	fetch_mkdir_p(odir);
	whole_path(xdir, sizeof xdir);
	whole_path(adir, sizeof adir);
	whole_path(odir, sizeof odir);
	if (!fetch_copytree(xdir, odir))
		die("macos_universal: cannot copy %s", xdir);

	/* What is joined: the tree's own files that are archives or Mach-O,
	 * and snippets/'s Mach-O. The tree of the joined copy is `root`'s
	 * out; the names are relative to it. */
	char   **names = NULL;
	int      nn    = 0;
	char   **top   = NULL;
	const int nt   = listdir(odir, &top);
	names          = malloc((size_t)(nt + 64) * sizeof *names);
	if (!names)
		die("macos_universal: out of memory");
	for (int i = 0; i < nt; i++) {
		char p[8300];
		struct stat st;
		snprintf(p, sizeof p, "%.8000s/%.255s", odir, top[i]);
		if (lstat(p, &st) != 0 || S_ISLNK(st.st_mode) ||
			!S_ISREG(st.st_mode))
			continue;
		const size_t l = strlen(top[i]);
		if ((l > 2 && !strcmp(top[i] + l - 2, ".a")) ||
			is_macho(p))
			names[nn++] = strdup(top[i]);
	}
	char snip[8300];
	snprintf(snip, sizeof snip, "%.8200s/snippets", odir);
	if (fetch_isdir(snip)) {
		char   **sn = NULL;
		const int nsn = listdir(snip, &sn);
		names = realloc(names, (size_t)(nn + (nsn > 0 ? nsn : 0) + 64) *
								   sizeof *names);
		if (!names)
			die("macos_universal: out of memory");
		for (int i = 0; i < nsn; i++) {
			char p[8300];
			struct stat st;
			snprintf(p, sizeof p, "%.8000s/%.255s", snip, sn[i]);
			if (lstat(p, &st) != 0 || S_ISLNK(st.st_mode) ||
				!S_ISREG(st.st_mode) || !is_macho(p))
				continue;
			char full[8300];
			snprintf(full, sizeof full, "snippets/%.255s", sn[i]);
			names[nn++] = strdup(full);
		}
		for (int i = 0; i < nsn; i++)
			free(sn[i]);
		free(sn);
	}
	for (int i = 0; i < nt; i++)
		free(top[i]);
	free(top);

	join(lipo, ar, xdir, adir, odir, names, nn);
	printf("macos_universal: %s\n", odir);
	return 0;
}
