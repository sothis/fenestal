/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The ledger, written: one JSON object a run, kept beside the portal's
 * token. A round prints its totals and they are gone with the terminal; the
 * ledger is what stays: what was run
 * where, against which commit, and how many commits ago (status.c reads it
 * back). One writer, so a second instrument is not a second formatter of
 * the same line.
 *
 * Under $XDG_STATE_HOME and not under build/, for the reason the token is:
 * `rm -rf build` is how this tree is cleaned, and what a machine was last
 * seen doing is not a build artefact. FNL_DRIVE_LEDGER names another file,
 * and set to nothing switches the writing off.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(_WIN32)
/* Before windows.h, whose winsock2.h it must come first (mcp_client.h's). */
#include <winsock2.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "ledger.h"
#include "mcp_client.h"
#include "tree.h"

/* This program's own directory: GetModuleFileName on Windows, the
 * /proc link elsewhere. */
static bool self_dir(char *out, size_t n)
{
	char self[1024];
#if defined(_WIN32)
	if (!GetModuleFileNameA(NULL, self, sizeof self))
		return false;
#else
	const ssize_t sl = readlink("/proc/self/exe", self, sizeof self - 1);
	if (sl <= 0)
		return false;
	self[sl] = '\0';
#endif
	char *slash = strrchr(self, '/');
#if defined(_WIN32)
	if (!slash)
		slash = strrchr(self, '\\');
#endif
	if (!slash)
		return false;
	*slash = '\0';
	snprintf(out, n, "%.*s", (int)(n - 1), self);
	return true;
}

/* Whether the environment this run is in asked for the validation layer --
 * the library's way (FNL_VK_VALIDATION=1, which puts it in the library's own
 * instance alone) or the loader's (which puts it in every instance of the
 * process) -- and not whether the tree is a checker one. */
static bool layer(void)
{
	const char *v = getenv("FNL_VK_VALIDATION");
	if (v && !strcmp(v, "1"))
		return true;
	static const char *const KEYS[] = { "VK_LOADER_LAYERS_ENABLE",
										"VK_INSTANCE_LAYERS" };
	for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++) {
		const char *e = getenv(KEYS[i]);
		if (e && strstr(e, "validation"))
			return true;
	}
	return false;
}

/* The directory and those above it, by the system and not a shell, which a
 * space or a quote in the name would mislead. One that is there is no error, and
 * one that could not be made is the open's to say. */
static void make_dirs(char *dir)
{
	for (char *p = dir + 1;; p++) {
		if (*p != '/' && *p != '\0')
			continue;
		const char was = *p;
		*p = '\0';
#if defined(_WIN32)
		CreateDirectoryA(dir, NULL);
#else
		(void)mkdir(dir, 0777);
#endif
		if (!was)
			return;
		*p = was;
	}
}

/* `s` as a JSON string. */
static void put_json(FILE *f, const char *s)
{
	fputc('"', f);
	for (; *s; s++) {
		if (*s == '"' || *s == '\\')
			fprintf(f, "\\%c", *s);
		else if ((unsigned char)*s < 0x20)
			fprintf(f, "\\u%04x", (unsigned)(unsigned char)*s);
		else
			fputc(*s, f);
	}
	fputc('"', f);
}

void ledger_json(Str *out, const char *s)
{
	str_addc(out, '"');
	for (; *s; s++) {
		if (*s == '"' || *s == '\\') {
			str_addc(out, '\\');
			str_addc(out, *s);
		} else if ((unsigned char)*s < 0x20) {
			str_addf(out, "\\u%04x", (unsigned)(unsigned char)*s);
		} else {
			str_addc(out, *s);
		}
	}
	str_addc(out, '"');
}

bool ledger_append(const char *instrument, const char *env, const char *variant,
				   const char *extra)
{
	const char *off = getenv("FNL_DRIVE_LEDGER");
	if (off && !*off)
		return false;
	char        path[512];
	const char *state = getenv("XDG_STATE_HOME");
	if (off) {
		snprintf(path, sizeof path, "%s", off);
	} else {
		const char *home = getenv("HOME");
		if (state && *state)
			snprintf(path, sizeof path, "%.200s/fenestal/ledger.jsonl",
					 state);
		else if (home)
			snprintf(path, sizeof path, "%.200s/.local/state/fenestal/"
										"ledger.jsonl", home);
		else
			return false;
	}
	char dir[512];
	snprintf(dir, sizeof dir, "%.400s", path);
	char *slash = strrchr(dir, '/');
	if (slash) {
		*slash = '\0';
		make_dirs(dir);
	}
	/* The commit, and whether the tree had changes: asked of git in the
	 * tree this program was built in -- untracked files do not make a tree
	 * dirty -- and left out where git cannot say. */
	char commit[64] = "unknown";
	bool dirty      = false;
	{
		char self[900], root[1024], cmd[1300];
		root[0] = '\0';
		if (self_dir(self, sizeof self))
			snprintf(root, sizeof root, "%s" TREE_UP, self);
		Str o  = { 0 };
		int st = -1;
		if (root[0]) {
			/* popen() is the shell's on POSIX and cmd's on Windows: the
			 * quote that keeps a path whole is not the same one. */
#if defined(_WIN32)
			snprintf(cmd, sizeof cmd,
					 "git -C \"%s\" rev-parse --short HEAD 2>nul", root);
#else
			snprintf(cmd, sizeof cmd,
					 "git -C '%s' rev-parse --short HEAD 2>/dev/null", root);
#endif
			(void)sh_run(cmd, &o, &st);
		}
		/* The cwd's where this program is not under a tree, as before. */
		if (!o.p)
			(void)sh_run("git rev-parse --short HEAD 2>/dev/null", &o, &st);
		if (o.p) {
			size_t n = o.n;
			while (n && (o.p[n - 1] == '\n' || o.p[n - 1] == '\r'))
				o.p[--n] = '\0';
			if (n)
				snprintf(commit, sizeof commit, "%s", o.p);
		}
		str_free(&o);
		Str d = { 0 };
		if (root[0]) {
#if defined(_WIN32)
			snprintf(cmd, sizeof cmd,
					 "git -C \"%s\" status --porcelain --untracked-files=no "
					 "2>nul",
					 root);
#else
			snprintf(cmd, sizeof cmd,
					 "git -C '%s' status --porcelain --untracked-files=no "
					 "2>/dev/null",
					 root);
#endif
			if (sh_run(cmd, &d, &st) && d.p)
				dirty = d.n > 0;
		} else if (sh_run("git status --porcelain --untracked-files=no "
						  "2>/dev/null",
						  &d, &st) && d.p) {
			dirty = d.n > 0;
		}
		str_free(&d);
	}
	char when[32];
	time_t t = time(NULL);
	struct tm tmv;
#if defined(_WIN32)
	gmtime_s(&tmv, &t);
#else
	gmtime_r(&t, &tmv);
#endif
	strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", &tmv);

	/* "a+": the last byte is read, the new lines appended. */
	FILE *f = fopen(path, "a+");
	if (!f)
		return false;
	/* A line a killed run left half written would swallow this one: ended
	 * first, so only the torn line is lost. */
	if (fseek(f, 0, SEEK_END) == 0 && ftell(f) > 0) {
		const bool torn = fseek(f, -1, SEEK_END) == 0 && fgetc(f) != '\n';
		/* C wants a seek between a read and a write, and the Windows CRT
		 * refuses the write without one. */
		fseek(f, 0, SEEK_END);
		if (torn)
			fputc('\n', f);
	}
	fputs("{\"commit\": ", f);
	put_json(f, commit);
	fprintf(f, ", \"dirty\": %s, \"env\": ", dirty ? "true" : "false");
	put_json(f, env);
	fputs(", \"instrument\": ", f);
	put_json(f, instrument);
	/* An instrument that saw whether the layer was in the program says so in
	 * its own words, and that is the line's; this environment's is the
	 * guess for one that did not. */
	if (!extra || !strstr(extra, "\"layer\":"))
		fprintf(f, ", \"layer\": %s", layer() ? "true" : "false");
	if (extra && *extra)
		fprintf(f, ", %s", extra);
	fputs(", \"variant\": ", f);
	put_json(f, variant);
	fprintf(f, ", \"when\": \"%s\"}\n", when);
	fclose(f);
	return true;
}
