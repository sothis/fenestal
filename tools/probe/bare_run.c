/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Run one Linux program on the bare X server's machine and print what it
 * says.
 *
 *     bare-run <exe> <seconds> [--kms | --weston]
 *              [--driver nouveau|nvidia] [--env NAME=VALUE]... [args...]
 *
 * The program is copied over, started on that server -- which is started
 * first if it is down -- and sent SIGTERM after <seconds>, or left to end
 * sooner by itself. Its output comes back here as it is written, standard
 * output and error both, and its exit code is this program's. The machine
 * is the first FNL_DRIVE_BARE names, or else the first bare-hosts line.
 *
 * --kms stops every server there instead and tells the program to open KMS,
 * as a KMS round does; --weston starts weston there instead of X, as a
 * weston round does, and gives the program its socket -- the way
 * tools/probe/heldpresent.c is run; --driver moves the machine's NVIDIA GPU
 * to that kernel driver first (tools/gpu_driver.c, as root) -- the way
 * tools/probe/drivermove.c is run.
 *
 * A tree another processor takes the place of there is swapped for that one
 * (bare.c's bare_tree_name): build/linux/linux-x86_64-v2/... names
 * linux-arm64's program on a Pi. The server started is X, so a Linux
 * program is told to open X11 (FNL_BACKEND=x11) unless --env names
 * another, as a round's would be; under --weston, Wayland.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bare.h"
#include "mcp_client.h"
#include "tree.h"

/* The run's environment, a variable a row: added, or replaced where the
 * later word is to win -- the machine's line over the server's own, a
 * --env over both. */
typedef struct {
	char key[128];
	char word[1024];
} Var;

static Var  vars[64];
static int  nvars;

static void var_put(const char *key, const char *word, bool force)
{
	for (int i = 0; i < nvars; i++) {
		if (!strcmp(vars[i].key, key)) {
			if (force)
				snprintf(vars[i].word, sizeof vars[i].word, "%s", word);
			return;
		}
	}
	if (nvars < 64) {
		snprintf(vars[nvars].key, sizeof vars[0].key, "%s", key);
		snprintf(vars[nvars].word, sizeof vars[0].word, "%s", word);
		nvars++;
	}
}

static bool var_has(const char *key)
{
	for (int i = 0; i < nvars; i++)
		if (!strcmp(vars[i].key, key))
			return true;
	return false;
}

/* A shell word for NAME=VALUE: the value single-quoted, each quote of its
 * own turned into the `'\''` a single-quoted string takes. */
static void var_word(char *out, size_t n, const char *key, const char *value)
{
	size_t at = 0;
	const int k = snprintf(out, n, "%s='", key);
	if (k < 0)
		return;
	at = (size_t)k < n ? (size_t)k : n - 1;
	for (const char *p = value; *p && at + 5 < n; p++) {
		if (*p == '\'') {
			memcpy(out + at, "'\\''", 4);
			at += 4;
		} else {
			out[at++] = *p;
		}
	}
	if (at + 2 < n) {
		out[at++] = '\'';
		out[at]   = '\0';
	} else if (n) {
		out[n - 1] = '\0';
	}
}

/* The machine's KEY=VALUE words, `KEY='VALUE' ` each, into the run's
 * environment with the server's own overridden. */
static void vars_machine(const char *machine, const char *name)
{
	char words[600];
	(void)machine;
	if (!bare_line_env(name, words, sizeof words))
		return;
	const char *p = words;
	while (*p) {
		while (*p == ' ')
			p++;
		if (!*p)
			break;
		/* A word ends at a blank outside its single quotes: the value is
		 * quoted whole, `FNL_GPU='HD Graphics 630'`, with a quote inside
		 * it as '\'' (bare_line_env()). */
		size_t l = 0;
		bool   q = false;
		for (; p[l] && (q || p[l] != ' '); l++)
			if (p[l] == '\'')
				q = !q;
		const char  *eq = memchr(p, '=', l);
		if (eq && (size_t)(eq - p) < sizeof vars[0].key) {
			char key[128], word[1024];
			snprintf(key, sizeof key, "%.*s", (int)(eq - p), p);
			snprintf(word, sizeof word, "%.*s", (int)l, p);
			var_put(key, word, true);
		}
		p += l;
	}
}

int main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr,
				"Run one Linux program on the bare X server's machine and\n"
				"print what it says.\n"
				"\n"
				"    bare-run <exe> <seconds> [--kms | --weston]\n"
				"             [--driver nouveau|nvidia] [--env NAME=VALUE]..."
				" [args...]\n");
		return 1;
	}
	char  exe[3000];
	char  seconds_w[64];
	char *args[32];
	int   nargs   = 0;
	bool  kms     = false, weston = false;
	bool  driver  = false;
	char  driver_name[64] = "";
	char  user[16][2][512];
	int   nuser = 0;

	snprintf(exe, sizeof exe, "%s", argv[1]);
	snprintf(seconds_w, sizeof seconds_w, "%s", argv[2]);
	int i = 3;
	while (i < argc && argv[i][0] == '-' &&
		   (!strcmp(argv[i], "--kms") || !strcmp(argv[i], "--weston") ||
			!strcmp(argv[i], "--driver") || !strcmp(argv[i], "--env"))) {
		if (!strcmp(argv[i], "--kms")) {
			kms = true;
			i++;
		} else if (!strcmp(argv[i], "--weston")) {
			weston = true;
			i++;
		} else if (!strcmp(argv[i], "--driver") && i + 1 < argc) {
			driver = true;
			snprintf(driver_name, sizeof driver_name, "%s", argv[i + 1]);
			i += 2;
		} else if (!strcmp(argv[i], "--env") && i + 1 < argc) {
			const char *eq = strchr(argv[i + 1], '=');
			if (eq && nuser < 16) {
				snprintf(user[nuser][0], sizeof user[0][0], "%.*s",
						 (int)(eq - argv[i + 1]), argv[i + 1]);
				snprintf(user[nuser][1], sizeof user[0][1], "%s",
						 eq + 1);
				nuser++;
			}
			i += 2;
		} else {
			break;
		}
	}
	for (; i < argc && nargs < 31; i++)
		args[nargs++] = argv[i];

	if (kms && weston) {
		fprintf(stderr, "--kms and --weston are two servers' ways; one "
						"of them\n");
		return 1;
	}
	if (driver && !kms) {
		fprintf(stderr, "--driver moves the kernel driver with the servers "
						"stopped: give --kms\n");
		return 1;
	}

	char machine[128];
	if (!bare_first(machine, sizeof machine)) {
		fprintf(stderr, "no machine is named: FNL_DRIVE_BARE, or "
						"round --setup <name> <user@address>\n");
		return 1;
	}
	char dest[256];
	if (!bare_dest(machine, dest, sizeof dest)) {
		fprintf(stderr, "bare-run: %s: no such machine\n", machine);
		return 1;
	}

	/* The tree and variant the program's directory names, and the tree the
	 * machine takes in their place. */
	char built[3000], tree[64], variant[64], prog[128];
	snprintf(built, sizeof built, "%s", exe);
	char *slash = strrchr(built, '/');
	if (!slash) {
		fprintf(stderr, "bare-run: %s: a path into "
						"build/<group>/<tree>/<variant>/\n", exe);
		return 1;
	}
	snprintf(prog, sizeof prog, "%s", slash + 1);
	*slash = '\0';
	slash  = strrchr(built, '/');
	if (!slash) {
		fprintf(stderr, "bare-run: %s: a path into "
						"build/<group>/<tree>/<variant>/\n", exe);
		return 1;
	}
	snprintf(variant, sizeof variant, "%s", slash + 1);
	*slash = '\0';
	slash  = strrchr(built, '/');
	if (!slash) {
		fprintf(stderr, "bare-run: %s: a path into "
						"build/<group>/<tree>/<variant>/\n", exe);
		return 1;
	}
	snprintf(tree, sizeof tree, "%s", slash + 1);
	*slash = '\0';
	slash  = strrchr(built, '/');
	if (!slash) {
		fprintf(stderr, "bare-run: %s: a path into "
						"build/<group>/<tree>/<variant>/\n", exe);
		return 1;
	}
	*slash = '\0'; /* .../build, which the machine's tree goes under */
	char mine[64];
	bare_tree_name(machine, tree, mine, sizeof mine);
	if (strcmp(mine, tree)) {
		char alt_exe[3000];
		snprintf(alt_exe, sizeof alt_exe, "%.2600s/%.*s/%.63s/%.63s/%.127s",
				 built, TREE_PATH(mine), variant, prog);
		if (access(alt_exe, X_OK) != 0) {
			fprintf(stderr, "no %s -- ./build.sh %s %s\n", alt_exe, mine,
					variant);
			return 1;
		}
		snprintf(exe, sizeof exe, "%s", alt_exe);
	}
	if (access(exe, X_OK) != 0) {
		fprintf(stderr, "bare-run: no %s\n", exe);
		return 1;
	}

	/* The servers: X brought up, weston started instead, or every one of
	 * them stopped for the display the program itself opens. */
	if (kms) {
		if (!bare_down(machine)) {
			fprintf(stderr, "bare-run: the servers were not stopped on "
							"%s\n", machine);
			return 1;
		}
		if (driver && !bare_driver_move(machine, driver_name)) {
			fprintf(stderr, "bare-run: the GPU was not moved on %s\n",
					machine);
			return 1;
		}
	} else if (weston) {
		if (!bare_weston(machine)) {
			fprintf(stderr, "bare-run: weston did not start on %s\n",
					machine);
			return 1;
		}
	} else if (!bare_up(machine)) {
		fprintf(stderr, "bare-run: the X server did not start on %s\n",
				machine);
		return 1;
	}

	char there[1600];
	if (!bare_send(machine, exe, mine, variant, there, sizeof there))
		return 1;

	/* The environment: what the server wants first, the machine's own
	 * words over it, a --env over both. */
	char home[600] = "";
	if (!bare_home(dest, home, sizeof home))
		return 1;
	if (!kms && !weston) {
		char w[1024];
		var_word(w, sizeof w, "DISPLAY", ":9");
		var_put("DISPLAY", w, true);
		char xa[1200];
		snprintf(xa, sizeof xa, "%s/fenestal-drive/xauth", home);
		var_word(w, sizeof w, "XAUTHORITY", xa);
		var_put("XAUTHORITY", w, true);
	} else if (weston) {
		char drv[900], run[900], disp[300];
		snprintf(drv, sizeof drv, "%s/fenestal-drive", home);
		if (bare_wayland_env(dest, drv, run, sizeof run, disp,
							 sizeof disp)) {
			char w[1024];
			var_word(w, sizeof w, "XDG_RUNTIME_DIR", run);
			var_put("XDG_RUNTIME_DIR", w, true);
			var_word(w, sizeof w, "WAYLAND_DISPLAY", disp);
			var_put("WAYLAND_DISPLAY", w, true);
		}
	}
	vars_machine(machine, machine);
	for (int k = 0; k < nuser; k++) {
		char w[1024];
		var_word(w, sizeof w, user[k][0], user[k][1]);
		var_put(user[k][0], w, true);
	}
	if (!var_has("FNL_BACKEND")) {
		char w[1024];
		var_word(w, sizeof w, "FNL_BACKEND",
				 kms ? "kms" : weston ? "wayland" : "x11");
		var_put("FNL_BACKEND", w, false);
	}
	{
		/* The staged runtimes come first, as a round's run has them. */
		char dir[1700];
		snprintf(dir, sizeof dir, "%s", there);
		char *s = strrchr(dir, '/');
		if (s)
			*s = '\0';
		char w[1200];
		var_word(w, sizeof w, "LD_LIBRARY_PATH", dir);
		var_put("LD_LIBRARY_PATH", w, true);
	}

	Str cmd = { 0 };
	str_adds(&cmd, "env");
	for (int k = 0; k < nvars; k++)
		str_addf(&cmd, " %s", vars[k].word);
	{
		char q[1400];
		/* A path quoted for the remote shell: the command is one string,
		 * and ssh hands it to the machine's own shell. */
		size_t at = 0;
		q[at++]   = '\'';
		for (const char *p = there; *p && at + 5 < sizeof q; p++) {
			if (*p == '\'') {
				memcpy(q + at, "'\\''", 4);
				at += 4;
			} else {
				q[at++] = *p;
			}
		}
		q[at++] = '\'';
		q[at]   = '\0';
		str_addf(&cmd, " %s", q);
	}
	for (int k = 0; k < nargs; k++) {
		char q[1024];
		size_t at = 0;
		q[at++]   = '\'';
		for (const char *p = args[k]; *p && at + 5 < sizeof q; p++) {
			if (*p == '\'') {
				memcpy(q + at, "'\\''", 4);
				at += 4;
			} else {
				q[at++] = *p;
			}
		}
		q[at++] = '\'';
		q[at]   = '\0';
		str_addf(&cmd, " %s", q);
	}

	const int status = bare_run_stream(machine, cmd.p ? cmd.p : "", prog,
									   atof(seconds_w));
	str_free(&cmd);
	return status < 0 ? 1 : status;
}
