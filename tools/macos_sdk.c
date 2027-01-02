/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The macOS SDK the macos tree is cross-compiled against.
 *
 *     macos_sdk --fetch [HOST]   # copy it from a Mac, by ssh
 *     macos_sdk --path           # where it is, for build.sh
 *     macos_sdk --status         # which, or that it is not
 *
 * The macOS tree is built here, as the Windows ones are, by clang and
 * ld64.lld against Apple's SDK: the headers and the .tbd stubs of the
 * system's libraries and frameworks, no code. Apple ships it with the
 * Command Line Tools, which only run on a Mac, so it is copied once from
 * one -- the machine that runs the programs, by default (the first that
 * FNL_DRIVE_MAC names, else schenker-mac) -- and kept under
 * ~/.local/state/fenestal, which survives `rm -rf build`.
 *
 * One version, pinned: the SDK the tree is known to build against. A Mac
 * whose tools carry another is refused rather than copied, and a new SDK
 * is a new VERSION here, in the commit that builds against it.
 */
#include "fetchlib.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define VERSION "26.5"
#define NAME "MacOSX" VERSION ".sdk"
/* Where the Command Line Tools put it. */
#define REMOTE "/Library/Developer/CommandLineTools/SDKs"

static char *home;
static char  sdk[4096];

static void paths(void)
{
	char *state = fetch_state();
	home        = malloc(4096);
	if (!home) {
		fprintf(stderr, "macos_sdk: out of memory\n");
		exit(1);
	}
	snprintf(home, 4096, "%s/macos-sdk", state);
	snprintf(sdk, sizeof sdk, "%s/%s", home, NAME);
	free(state);
}

/* SDKSettings.json's "Version", as json.load(...).get("Version") reads it;
 * false where there is no SDK there or the file is not one. */
static bool version(const char *dir, char *out, size_t on)
{
	char path[4096];
	snprintf(path, sizeof path, "%s/SDKSettings.json", dir);
	size_t n    = 0;
	char  *text = fetch_read(path, &n);
	if (!text)
		return false;
	bool        ok = false;
	const char *p  = strstr(text, "\"Version\"");
	if (p) {
		p += 9;
		while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
			p++;
		if (*p == ':')
			p++;
		while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
			p++;
		if (*p == '"') {
			p++;
			const char *e = strchr(p, '"');
			if (e) {
				snprintf(out, on, "%.*s", (int)(e - p), p);
				ok = true;
			}
		}
	}
	free(text);
	return ok;
}

static bool ready(void)
{
	char v[64];
	return version(sdk, v, sizeof v) && !strcmp(v, VERSION);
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

/* The SDK from `host`, a name ssh knows, as a tar stream into a directory
 * of its own, renamed into place once it is whole. */
static void fetch(const char *host)
{
	fetch_mkdir_p(home);
	char part[8192];
	snprintf(part, sizeof part, "%s.part", sdk);
	fetch_rm_rf(part);
	mkdir(part, 0777);
	fprintf(stderr, "macos_sdk: copying %s from %s\n", NAME, host);
	fflush(stderr);
	char remote[1024];
	snprintf(remote, sizeof remote,
			 "COPYFILE_DISABLE=1 tar --no-fflags --no-xattrs "
			 "--no-mac-metadata -C %s -cf - %s",
			 REMOTE, NAME);
	const char *argv[] = { "ssh", "-o", "BatchMode=yes", host, remote,
						   NULL };
	Tar *t = fetch_tar_open_cmd(argv);
	bool ok = t != NULL;
	while (ok && fetch_tar_next(t)) {
		const char *name = fetch_tar_name(t);
		bool        under = false;
		char       *dest = fetch_dest_raw(part, name, &under);
		if (!under || !dest) {
			fprintf(stderr, "macos_sdk: %s names a path outside %s\n",
					name, part);
			free(dest);
			ok = false;
			break;
		}
		if (fetch_tar_isdir(t)) {
			fetch_mkdir_p(dest);
			chmod(dest, fetch_tar_mode(t));
		} else if (fetch_tar_issym(t)) {
			mkdir_parents(dest);
			unlink(dest);
			if (symlink(fetch_tar_link(t), dest) != 0)
				ok = false;
		} else if (fetch_tar_islnk(t)) {
			bool        tunder = false;
			char       *target =
				fetch_dest_raw(part, fetch_tar_link(t), &tunder);
			mkdir_parents(dest);
			unlink(dest);
			if (!tunder || !target || link(target, dest) != 0)
				ok = false;
			free(target);
		} else if (fetch_tar_isreg(t)) {
			mkdir_parents(dest);
			unlink(dest);
			FILE *f = fopen(dest, "wb");
			if (!f || !fetch_tar_to_file(t, f))
				ok = false;
			if (f && fclose(f) != 0)
				ok = false;
			if (ok)
				chmod(dest, fetch_tar_mode(t));
		}
		free(dest);
	}
	if (t && !fetch_tar_close(t))
		ok = false;
	if (!ok) {
		fetch_rm_rf(part);
		fprintf(stderr,
				"macos_sdk: %s has no %s/%s, or the copy failed\n",
				host, REMOTE, NAME);
		exit(1);
	}
	char built[8256];
	snprintf(built, sizeof built, "%s/%s", part, NAME);
	char v[64] = "";
	if (!version(built, v, sizeof v) || strcmp(v, VERSION)) {
		fetch_rm_rf(part);
		fprintf(stderr,
				"macos_sdk: the copy says it is %s, not the pinned "
				"%s\n",
				v[0] ? v : "nothing", VERSION);
		exit(1);
	}
	fetch_rm_rf(sdk);
	if (rename(built, sdk) != 0) {
		fetch_rm_rf(part);
		fprintf(stderr, "macos_sdk: %s: cannot rename it into place\n",
				sdk);
		exit(1);
	}
	rmdir(part);
	printf("macOS SDK %s: %s\n", VERSION, sdk);
}

int main(int argc, char **argv)
{
	paths();
	bool        fetching = false, want_path = false;
	const char *host = "";
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--fetch")) {
			fetching = true;
			if (i + 1 < argc && argv[i + 1][0] != '-')
				host = argv[++i];
		} else if (!strncmp(argv[i], "--fetch=", 8)) {
			fetching = true;
			host     = argv[i] + 8;
		} else if (!strcmp(argv[i], "--path")) {
			want_path = true;
		} else if (!strcmp(argv[i], "--status")) {
			/* the default */
		} else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
			printf("usage: macos_sdk [-h] [--fetch [HOST]] [--path] "
				   "[--status]\n");
			return 0;
		} else {
			fprintf(stderr,
					"usage: macos_sdk [-h] [--fetch [HOST]] [--path] "
					"[--status]\n"
					"macos_sdk: error: unrecognized arguments: %s\n",
					argv[i]);
			return 2;
		}
	}
	if (fetching) {
		if (!*host || host[0] == '-') {
			/* The first of the Macs a round drives: the harness reads the
			 * variable as a list (tools/drive/agent.c). */
			static char first[256];
			const char *env = getenv("FNL_DRIVE_MAC");
			env             = env ? env + strspn(env, ", \t\r\n") : "";
			snprintf(first, sizeof first, "%.*s",
					 (int)strcspn(env, ", \t\r\n"), env);
			host = *first ? first : "schenker-mac";
		}
		const int lock = fetch_lock(home);
		fetch(host);
		if (lock >= 0)
			close(lock);
		return 0;
	}
	if (want_path) {
		if (!ready()) {
			fprintf(stderr,
					"macos_sdk: no macOS SDK %s here; macos_sdk "
					"--fetch\n",
					VERSION);
			return 1;
		}
		printf("%s\n", sdk);
		return 0;
	}
	printf("macOS SDK %s: %s\n", VERSION,
		   ready() ? sdk : "not here -- --fetch");
	return ready() ? 0 : 1;
}
