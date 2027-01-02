/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Run a tree's own checks on a bare machine: verifykeymap and the fuzz
 * harnesses, which a native build runs as it builds and a cross build
 * cannot.
 *
 *     bare-checks [build/<group>/<tree>/<variant>] [machine]
 *
 * The tree is build/linux/linux-arm64/release by default, and the machine
 * the first FNL_DRIVE_BARE names, or else the first bare-hosts line. A
 * tree another processor takes the place of there is swapped for that one,
 * as in a round (bare.c's bare_tree_name). The commands are the tree's own
 * generated/checks.txt, written by CMake with the arguments and counts the
 * build runs them with; the corpus goes with them, under the directory they
 * are run from.
 *
 * A check fails when it exits with anything but 0, or when a checker in it
 * says so -- UBSan's `runtime error:` among them, which reports and goes
 * on: the build's runs exit 0 past one, so this is the stricter reading.
 * The reason to run them on another processor at all is what differs there:
 * plain `char` is unsigned on 64-bit ARM, and the layout's parser reads
 * text a byte at a time. Each run is a ledger line (instrument `checks`).
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bare.h"
#include "ledger.h"
#include "mcp_client.h"
#include "tree.h"

#define MAX_CMDS 32
#define MAX_WORD 8
#define MAX_LINES 2048
#define WORD_LEN 256

/* What a checker prints that is a failure whatever the exit code says. */
static const char *const SAID[] = {
	"runtime error:",
	"ERROR: AddressSanitizer",
	"ERROR: LeakSanitizer",
	"WARNING: ThreadSanitizer",
};

static bool said_in(const char *out)
{
	for (size_t i = 0; i < sizeof SAID / sizeof SAID[0]; i++)
		if (strstr(out, SAID[i]))
			return true;
	return false;
}

static void dir_of(const char *path, char *out, size_t n)
{
	snprintf(out, n, "%s", path);
	char *slash = strrchr(out, '/');
	if (slash)
		*slash = '\0';
}

/* The command's words, one line of checks.txt. False where the line is
 * empty or wider than this program reads. */
static bool line_words(const char *line, char words[][WORD_LEN], int max,
					   int *n)
{
	*n = 0;
	const char *p = line;
	while (*p) {
		while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
			p++;
		if (!*p)
			break;
		const size_t l = strcspn(p, " \t\n\r");
		if (*n >= max || l >= WORD_LEN)
			return false;
		snprintf(words[(*n)++], WORD_LEN, "%.*s", (int)l, p);
		p += l;
	}
	return *n > 0;
}

/* A string quoted for the machine's shell. */
static void shq(char *out, size_t n, const char *s)
{
	size_t at = 0;
	if (at + 1 < n)
		out[at++] = '\'';
	for (; *s && at + 5 < n; s++) {
		if (*s == '\'') {
			memcpy(out + at, "'\\''", 4);
			at += 4;
		} else {
			out[at++] = *s;
		}
	}
	if (at + 1 < n)
		out[at++] = '\'';
	out[at] = '\0';
}

int main(int argc, char **argv)
{
	char root[1024] = "";
	{
		char self[1024];
		const ssize_t l = readlink("/proc/self/exe", self, sizeof self - 1);
		if (l > 0) {
			/* build/<group>/<tree>/<variant>/<program>: five levels up
			 * is the checkout. */
			self[l] = '\0';
			char *slash = strrchr(self, '/');
			for (int k = 0; k < 5 && slash; k++) {
				*slash = '\0';
				slash  = strrchr(self, '/');
			}
			snprintf(root, sizeof root, "%s", self);
		}
	}
	char built[1200];
	if (argc > 1)
		snprintf(built, sizeof built, "%s", argv[1]);
	else
		snprintf(built, sizeof built, "%s/build/linux/linux-arm64/release",
				 root);
	char machine[128];
	if (argc > 2)
		snprintf(machine, sizeof machine, "%s", argv[2]);
	else if (!bare_first(machine, sizeof machine)) {
		fprintf(stderr, "no machine is named: FNL_DRIVE_BARE, or "
						"round --setup <name> <user@address>\n");
		return 1;
	}
	char dest[256];
	if (!bare_dest(machine, dest, sizeof dest)) {
		fprintf(stderr, "bare-checks: %s: no such machine\n", machine);
		return 1;
	}
	char arch[64] = "";
	(void)bare_arch(dest, arch, sizeof arch);

	/* The tree and variant, and the machine's tree in their place. */
	char variant[64], tree[64];
	{
		char *slash = strrchr(built, '/');
		if (!slash) {
			fprintf(stderr, "bare-checks: %s: a path into "
							"build/<group>/<tree>/<variant>\n", built);
			return 1;
		}
		snprintf(variant, sizeof variant, "%s", slash + 1);
		*slash = '\0';
		slash  = strrchr(built, '/');
		if (!slash) {
			fprintf(stderr, "bare-checks: %s: a path into "
							"build/<group>/<tree>/<variant>\n", built);
			return 1;
		}
		snprintf(tree, sizeof tree, "%s", slash + 1);
		*slash = '\0';
		/* .../build, which the machine's tree and its group go under */
		slash = strrchr(built, '/');
		if (!slash) {
			fprintf(stderr, "bare-checks: %s: a path into "
							"build/<group>/<tree>/<variant>\n", built);
			return 1;
		}
		*slash = '\0';
	}
	char mine[64];
	bare_tree_name(machine, tree, mine, sizeof mine);
	char dir[1400];
	snprintf(dir, sizeof dir, "%s/%.*s/%s/%s", built, TREE_PATH(mine),
			 variant);
	char listed[1600];
	snprintf(listed, sizeof listed, "%s/generated/checks.txt", dir);
	FILE *f = fopen(listed, "r");
	if (!f) {
		fprintf(stderr, "no %s -- ./build.sh %s %s\n", listed, mine,
				variant);
		return 1;
	}
	/* Zeroed, and each slot cleared before its line: a command's end is
	 * its first empty word, and words the stack or a refused line left
	 * would run as arguments. */
	static char cmds[MAX_CMDS][MAX_WORD][WORD_LEN];
	int   ncmds = 0;
	char  line[1024];
	while (fgets(line, sizeof line, f) && ncmds < MAX_CMDS) {
		int n = 0;
		memset(cmds[ncmds], 0, sizeof cmds[ncmds]);
		if (line_words(line, cmds[ncmds], MAX_WORD, &n))
			ncmds++;
		else if (line[strspn(line, " \t\r\n")])
			fprintf(stderr,
					"not run: a line of %s with more than %d words, or a "
					"word of %d bytes or more: %.200s",
					listed, MAX_WORD, WORD_LEN, line);
		/* The rest of a line longer than the buffer is no line of its own. */
		if (!strchr(line, '\n') && !feof(f)) {
			int ch;
			while ((ch = fgetc(f)) != EOF && ch != '\n')
				;
		}
	}
	if (ncmds < MAX_CMDS)
		memset(cmds[ncmds], 0, sizeof cmds[ncmds]);
	fclose(f);
	printf("%s, %s: %s/%s, %d checks\n", machine, arch, mine, variant,
		   ncmds);
	fflush(stdout);

	/* Each command's program copied over, into one directory of its own
	 * for the checks: "<tree>-checks", beside the variant. */
	char there[1200] = "";
	for (int c = 0; c < ncmds; c++) {
		char local[2500];
		snprintf(local, sizeof local, "%.1300s/%.255s", dir, cmds[c][0]);
		char label[96];
		snprintf(label, sizeof label, "%s-checks", mine);
		if (!bare_send(machine, local, label, variant, there,
					   sizeof there)) {
			fprintf(stderr, "bare-checks: %s was not sent\n", cmds[c][0]);
			return 1;
		}
	}
	char where[1200];
	dir_of(there, where, sizeof where);

	/* The corpus, beside them. */
	char corpus[1200];
	snprintf(corpus, sizeof corpus, "%s/tools/fuzz/corpus", root);
	char quoted[1400], qwhere[1400], target[1800], qtarget[2000];
	shq(quoted, sizeof quoted, corpus);
	shq(qwhere, sizeof qwhere, where);
	snprintf(target, sizeof target, "%.500s:%s/", dest, where);
	shq(qtarget, sizeof qtarget, target);
	char cmd[3600];
	snprintf(cmd, sizeof cmd,
			 "scp -q -r -o BatchMode=yes -o ConnectTimeout=5 %s %s",
			 quoted, qtarget);
	Str  out = { 0 };
	int  rc  = -1;
	if (!sh_run(cmd, &out, &rc) || rc != 0) {
		fprintf(stderr, "copying the corpus: %s\n", out.p ? out.p : "");
		str_free(&out);
		return 1;
	}
	str_free(&out);

	/* The checkers' known reports and, where a runtime was sent, the
	 * library path they are in: what a round gives the testbed there. */
	char envword[3800];
	snprintf(envword, sizeof envword,
			 "LSAN_OPTIONS='suppressions=%s/lsan.supp' "
			 "TSAN_OPTIONS='suppressions=%s/tsan.supp' "
			 "LD_LIBRARY_PATH='%s'", where, where, where);

	int failed = 0;
	for (int c = 0; c < ncmds; c++) {
		char words[1024] = "";
		char joined[1024] = "";
		for (int w = 0; w < MAX_WORD && cmds[c][w][0]; w++) {
			char q[700];
			if (w == 0) {
				char prog[400];
				snprintf(prog, sizeof prog, "./%.300s", cmds[c][w]);
				shq(q, sizeof q, prog);
			} else {
				shq(q, sizeof q, cmds[c][w]);
			}
			snprintf(words + strlen(words), sizeof words - strlen(words),
					 " %s", q);
			snprintf(joined + strlen(joined),
					 sizeof joined - strlen(joined), "%s%.200s",
					 w ? " " : "", cmds[c][w]);
		}
		char run[7200];
		snprintf(run, sizeof run,
				 "cd %s && timeout 1800 env %s%s 2>&1", qwhere, envword,
				 words);
		char *said = NULL;
		rc         = -1;
		(void)bare_sh_for(dest, run, 1800 + SSH_BOUND_S, &said, &rc);
		const bool ok = rc == 0 && said && !said_in(said);
		/* The last line said, or "(nothing)": the output stripped of its
		 * whitespace, split into lines. */
		const char *lines[MAX_LINES];
		int         nlines = 0;
		if (said) {
			char *p = said;
			while (*p && nlines < MAX_LINES) {
				while (*p == ' ' || *p == '\t' || *p == '\n' ||
					   *p == '\r')
					p++;
				if (!*p)
					break;
				lines[nlines++] = p;
				while (*p && *p != '\n')
					p++;
				if (*p)
					*p++ = '\0';
			}
		}
		char shown[41];
		snprintf(shown, sizeof shown, "%.40s", joined);
		printf("%-40s %s  %s\n", shown, ok ? "ok  " : "FAIL",
			   nlines ? lines[nlines - 1] : "(nothing)");
		fflush(stdout);
		if (!ok) {
			failed++;
			for (int k = nlines > 30 ? nlines - 30 : 0; k < nlines; k++)
				printf("    %s\n", lines[k]);
		}
		free(said);
	}
	if (failed)
		printf("%d checks, %d failed\n", ncmds, failed);
	else
		printf("%d checks, none failed\n", ncmds);
	fflush(stdout);

	Str ex = { 0 };
	str_addf(&ex, "\"checks\": %d, \"failed\": %d, \"tree\": \"%s\"", ncmds,
			 failed, mine);
	char envname[200];
	snprintf(envname, sizeof envname, "checks-bare@%s", machine);
	(void)ledger_append("checks", envname, variant, ex.p);
	str_free(&ex);
	return failed ? 1 : 0;
}
