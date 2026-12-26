/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Every layout and variant rules/evdev.lst names, read two ways, and each
 * key the two readings disagree on.
 *
 *     xkbdiff [--dump ./keymapdump] [--root /usr/share/X11/xkb]
 *             [--verbose] [layout[(variant)] ...]
 *
 * keymapdump (tools/probe/keymapdump.c, built by hand as its header says)
 * prints the keymap the KMS backend applies for a layout. This runs it on
 * the files, the way the backend reads them, and on the tool's text --
 * `xkbcli compile-keymap` where it is installed, else `setxkbmap -print`
 * through `xkbcomp -xkb`, which wants a DISPLAY -- and prints one line per
 * pair that differs, "de(nodeadkeys): 3 keys differ", by what a level types
 * or what it types under Caps Lock, with each under --verbose as
 * code/group/level, the files' keysym and capital against the tool's.
 * Named pairs alone when any are given. The last line counts the pairs either
 * side reads and those that differ, one that only one side reads among them;
 * the exit status is 1 when any does. The data root is XKB_CONFIG_ROOT, else
 * /usr/share/X11/xkb.
 *
 * A build tool this one runs and never links, by a subprocess's two pipes,
 * as keymapdump is; the comparisons are keymapdump's own table columns.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* A string grown as it is written into: a program's whole output. */
typedef struct {
	char  *p;
	size_t n, cap;
} Buf;

static void buf_add(Buf *b, const char *s, size_t n)
{
	if (b->n + n + 1 > b->cap) {
		size_t cap = b->cap ? b->cap : 4096;
		while (cap < b->n + n + 1)
			cap *= 2;
		char *q = realloc(b->p, cap);
		if (!q) {
			fprintf(stderr, "xkbdiff: out of memory\n");
			exit(1);
		}
		b->p   = q;
		b->cap = cap;
	}
	memcpy(b->p + b->n, s, n);
	b->n += n;
	b->p[b->n] = '\0';
}

static void buf_free(Buf *b)
{
	free(b->p);
	b->p = NULL;
	b->n = b->cap = 0;
}

/* `name` on PATH, as shutil.which() finds it: an executable file, or "". */
static bool which(const char *name, char *out, size_t n)
{
	const char *path = getenv("PATH");
	if (!path)
		path = "/usr/bin:/bin";
	while (*path) {
		const size_t l = strcspn(path, ":");
		snprintf(out, n, "%.*s/%s", (int)l, path, name);
		struct stat st;
		if (stat(out, &st) == 0 && S_ISREG(st.st_mode) &&
			access(out, X_OK) == 0)
			return true;
		path += l;
		if (*path == ':')
			path++;
	}
	out[0] = '\0';
	return false;
}

/* `argv` run with its standard output and error captured, `input` -- where
 * it is not NULL -- written to its standard input first, and the child
 * handed XKB_CONFIG_ROOT where `root` is not NULL. Returns false where the
 * program could not be started. */
static bool run_capture(char *const argv[], const char *input,
						const char *root, Buf *out, Buf *err, int *rc)
{
	out->n = out->cap = err->n = err->cap = 0;
	int outp[2], errp[2];
	if (pipe(outp) != 0)
		return false;
	if (pipe(errp) != 0) {
		close(outp[0]);
		close(outp[1]);
		return false;
	}
	/* The input goes through a file of its own: a compiled keymap can be
	 * more than a pipe holds, and one writer that never reads would wait
	 * on the child forever. */
	char tmp[64] = "";
	int  in      = -1;
	if (input) {
		snprintf(tmp, sizeof tmp, "/tmp/xkbdiff-XXXXXX");
		in = mkstemp(tmp);
		if (in < 0) {
			close(outp[0]);
			close(outp[1]);
			close(errp[0]);
			close(errp[1]);
			return false;
		}
		const size_t n = strlen(input);
		if (write(in, input, n) != (ssize_t)n) {
			close(in);
			unlink(tmp);
			close(outp[0]);
			close(outp[1]);
			close(errp[0]);
			close(errp[1]);
			return false;
		}
		lseek(in, 0, SEEK_SET);
	}
	const pid_t pid = fork();
	if (pid < 0) {
		if (in >= 0) {
			close(in);
			unlink(tmp);
		}
		close(outp[0]);
		close(outp[1]);
		close(errp[0]);
		close(errp[1]);
		return false;
	}
	if (pid == 0) {
		if (in >= 0)
			dup2(in, 0);
		else if ((in = open("/dev/null", O_RDONLY)) >= 0)
			dup2(in, 0);
		dup2(outp[1], 1);
		dup2(errp[1], 2);
		close(outp[0]);
		close(outp[1]);
		close(errp[0]);
		close(errp[1]);
		if (root)
			setenv("XKB_CONFIG_ROOT", root, 1);
		execvp(argv[0], argv);
		_exit(127);
	}
	close(outp[1]);
	close(errp[1]);
	char   buf[8192];
	bool   open_o = true, open_e = true;
	while (open_o || open_e) {
		fd_set set;
		FD_ZERO(&set);
		int max = 0;
		if (open_o) {
			FD_SET(outp[0], &set);
			if (outp[0] >= max)
				max = outp[0] + 1;
		}
		if (open_e) {
			FD_SET(errp[0], &set);
			if (errp[0] >= max)
				max = errp[0] + 1;
		}
		if (select(max, &set, NULL, NULL, NULL) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (open_o && FD_ISSET(outp[0], &set)) {
			const ssize_t got = read(outp[0], buf, sizeof buf);
			if (got > 0)
				buf_add(out, buf, (size_t)got);
			else
				open_o = false;
		}
		if (open_e && FD_ISSET(errp[0], &set)) {
			const ssize_t got = read(errp[0], buf, sizeof buf);
			if (got > 0)
				buf_add(err, buf, (size_t)got);
			else
				open_e = false;
		}
	}
	close(outp[0]);
	close(errp[0]);
	if (in >= 0) {
		close(in);
		if (tmp[0])
			unlink(tmp);
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	*rc = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
	if (!out->p)
		buf_add(out, "", 0);
	if (!err->p)
		buf_add(err, "", 0);
	return true;
}

typedef struct {
	char layout[64];
	char variant[64];
} Pair;

/* (layout, variant) for every layout the list names, and every variant of
 * one. */
static Pair *pairs(const char *lst, int *out)
{
	FILE *f = fopen(lst, "r");
	if (!f) {
		fprintf(stderr, "xkbdiff: %s: %s\n", lst, strerror(errno));
		exit(1);
	}
	Pair  *list = NULL;
	int    n = 0, cap = 0;
	char   section[64] = "";
	char   line[512];
	while (fgets(line, sizeof line, f)) {
		if (line[0] == '!') {
			/* Both edges, as str.strip() takes them: the file's sections
			 * are written "! layout". */
			const char *s = line + 1;
			while (*s == ' ' || *s == '\t')
				s++;
			snprintf(section, sizeof section, "%.63s", s);
			size_t l = strlen(section);
			while (l && (section[l - 1] == '\n' || section[l - 1] == '\r' ||
						 section[l - 1] == ' ' || section[l - 1] == '\t'))
				section[--l] = '\0';
			continue;
		}
		char *w[8];
		int   nw = 0;
		char *p  = line;
		while (*p && nw < 8) {
			while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
				p++;
			if (!*p)
				break;
			w[nw++] = p;
			while (*p && *p != ' ' && *p != '\t' && *p != '\n' &&
				   *p != '\r')
				p++;
			if (*p)
				*p++ = '\0';
		}
		bool add = false;
		Pair pr  = { "", "" };
		if (nw && !strcmp(section, "layout")) {
			snprintf(pr.layout, sizeof pr.layout, "%s", w[0]);
			add = true;
		} else if (nw > 1 && !strcmp(section, "variant")) {
			const size_t l = strlen(w[1]);
			if (l && w[1][l - 1] == ':') {
				/* The line is "<variant> <layout>: <description>": the
				 * variant first, the layout before the colon. */
				snprintf(pr.layout, sizeof pr.layout, "%.*s",
						 (int)(l - 1), w[1]);
				snprintf(pr.variant, sizeof pr.variant, "%s", w[0]);
				add = true;
			}
		}
		if (!add)
			continue;
		if (n == cap) {
			cap  = cap ? cap * 2 : 64;
			Pair *q = realloc(list, (size_t)cap * sizeof *q);
			if (!q) {
				fprintf(stderr, "xkbdiff: out of memory\n");
				exit(1);
			}
			list = q;
		}
		list[n++] = pr;
	}
	fclose(f);
	*out = n;
	return list;
}

/* What a keymapdump table says per key: the level's typed value, that under
 * Caps Lock, and its keysym, kept where a level types something. An index is
 * ((code * 4 + group) * 4 + level), which is the order the keys are sorted
 * in. */
typedef struct {
	unsigned typed[256 * 4 * 4];
	unsigned locked[256 * 4 * 4];
	unsigned sym[256 * 4 * 4];
} Table;

static bool level_differs(const Table *a, const Table *b, size_t k)
{
	return a->typed[k] != b->typed[k] || a->locked[k] != b->locked[k];
}

static void table_read(Table *t, const char *text)
{
	memset(t, 0, sizeof *t);
	const char *p = text;
	while (p && *p) {
		const char  *nl = strchr(p, '\n');
		const size_t l  = nl ? (size_t)(nl - p) : strlen(p);
		unsigned    code = 0, group = 0, level = 0, sym = 0, typed = 0;
		unsigned    locked = 0;
		int         used = 0;
		if (sscanf(p, "%u %u %u %x %x %x%n", &code, &group, &level, &sym,
				   &typed, &locked, &used) == 6 &&
			(size_t)used <= l && code < 256 && group < 4 && level < 4 &&
			typed) {
			const size_t i = ((size_t)code * 4 + group) * 4 + level;
			t->typed[i]     = typed;
			t->locked[i]    = locked;
			t->sym[i]       = sym;
		}
		p = nl ? nl + 1 : p + l;
	}
}

/* `b` with its line ends and edges' whitespace trimmed. */
static void one_line(char *out, size_t n, const Buf *b)
{
	size_t at = 0, end = b->p ? b->n : 0;
	while (end && (b->p[end - 1] == '\n' || b->p[end - 1] == '\r' ||
				   b->p[end - 1] == ' ' || b->p[end - 1] == '\t'))
		end--;
	while (at < end && (b->p[at] == ' ' || b->p[at] == '\t'))
		at++;
	snprintf(out, n, "%.*s", (int)(end - at), b->p + at);
}

static void usage(void)
{
	fprintf(stderr,
			"Every layout and variant rules/evdev.lst names, read two ways,\n"
			"and each key the two readings disagree on.\n"
			"\n"
			"    xkbdiff [--dump ./keymapdump] [--root /usr/share/X11/xkb]\n"
			"            [--verbose] [layout[(variant)] ...]\n"
			"\n"
			"keymapdump prints the keymap the KMS backend applies for a\n"
			"layout. This runs it on the files, the way the backend reads\n"
			"them, and on the tool's text -- `xkbcli compile-keymap` where it\n"
			"is installed, else `setxkbmap -print` through `xkbcomp -xkb`,\n"
			"which wants a DISPLAY -- and prints one line per pair that\n"
			"differs. Named pairs alone when any are given. The data root is\n"
			"XKB_CONFIG_ROOT, else /usr/share/X11/xkb.\n");
	exit(1);
}

int main(int argc, char **argv)
{
	const char *dump    = "./keymapdump";
	const char *root    = NULL;
	bool        verbose = false;
	Pair       *named   = NULL;
	int         nnamed  = 0;

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (!strcmp(a, "--dump") && i + 1 < argc) {
			dump = argv[++i];
		} else if (!strcmp(a, "--root") && i + 1 < argc) {
			root = argv[++i];
		} else if (!strcmp(a, "--verbose")) {
			verbose = true;
		} else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
			usage();
		} else {
			char *paren = strchr(a, '(');
			Pair  pr    = { "", "" };
			if (paren) {
				snprintf(pr.layout, sizeof pr.layout, "%.*s",
						 (int)(paren - a), a);
				snprintf(pr.variant, sizeof pr.variant, "%s", paren + 1);
				size_t l = strlen(pr.variant);
				if (l && pr.variant[l - 1] == ')')
					pr.variant[--l] = '\0';
			} else {
				snprintf(pr.layout, sizeof pr.layout, "%s", a);
			}
			Pair *q = realloc(named, (size_t)(nnamed + 1) * sizeof *q);
			if (!q) {
				fprintf(stderr, "xkbdiff: out of memory\n");
				return 1;
			}
			named            = q;
			named[nnamed++] = pr;
		}
	}
	if (!root)
		root = getenv("XKB_CONFIG_ROOT");
	if (!root || !*root)
		root = "/usr/share/X11/xkb";

	char xkbcli[600], setxk[600], xkbcomp[600];
	const bool have_cli   = which("xkbcli", xkbcli, sizeof xkbcli);
	const bool have_setx  = which("setxkbmap", setxk, sizeof setxk);
	const bool have_comp  = which("xkbcomp", xkbcomp, sizeof xkbcomp);
	if (!have_cli && !(have_setx && have_comp)) {
		fprintf(stderr, "xkbdiff: neither xkbcli nor setxkbmap with "
						"xkbcomp is installed; nothing to compare "
						"against\n");
		return 1;
	}

	Pair *todo   = named;
	int   ntodo  = nnamed;
	char  lst[1200];
	if (!ntodo) {
		snprintf(lst, sizeof lst, "%s/rules/evdev.lst", root);
		todo = pairs(lst, &ntodo);
	}

	int differ = 0, compared = 0, pairs = 0;
	for (int i = 0; i < ntodo; i++) {
		char label[160];
		if (todo[i].variant[0])
			snprintf(label, sizeof label, "%s(%s)", todo[i].layout,
					 todo[i].variant);
		else
			snprintf(label, sizeof label, "%s", todo[i].layout);

		Buf ours_o = { 0 }, ours_e = { 0 }, ref_o = { 0 }, ref_e = { 0 };
		Buf th_o = { 0 }, th_e = { 0 };
		int ours_rc = 0, ref_rc = 0, th_rc = 0;
		char *ours_argv[] = { (char *)dump, todo[i].layout,
							  todo[i].variant, NULL };
		run_capture(ours_argv, NULL, root, &ours_o, &ours_e, &ours_rc);

		/* The compiled keymap's text from the tool this machine has:
		 * xkbcli reading the same data root as keymapdump. */
		char *ref_argv[16];
		int   nra = 0;
		if (have_cli) {
			ref_argv[nra++] = xkbcli;
			ref_argv[nra++] = (char *)"compile-keymap";
			ref_argv[nra++] = (char *)"--layout";
			ref_argv[nra++] = todo[i].layout;
			if (todo[i].variant[0]) {
				ref_argv[nra++] = (char *)"--variant";
				ref_argv[nra++] = todo[i].variant;
			}
			ref_argv[nra] = NULL;
			run_capture(ref_argv, NULL, root, &ref_o, &ref_e, &ref_rc);
		} else {
			char *set_argv[16];
			int   nsa            = 0;
			set_argv[nsa++]      = setxk;
			set_argv[nsa++]      = (char *)"-print";
			set_argv[nsa++]      = (char *)"-rules";
			set_argv[nsa++]      = (char *)"evdev";
			set_argv[nsa++]      = (char *)"-model";
			set_argv[nsa++]      = (char *)"pc105";
			set_argv[nsa++]      = (char *)"-layout";
			set_argv[nsa++]      = todo[i].layout;
			if (todo[i].variant[0]) {
				set_argv[nsa++] = (char *)"-variant";
				set_argv[nsa++] = todo[i].variant;
			}
			set_argv[nsa] = NULL;
			Buf block_o = { 0 }, block_e = { 0 };
			int block_rc = 0;
			run_capture(set_argv, NULL, NULL, &block_o, &block_e,
						&block_rc);
			if (block_o.n) {
				char *comp_argv[] = { xkbcomp, (char *)"-xkb", (char *)"-",
								 (char *)"-", NULL };
				run_capture(comp_argv, block_o.p, NULL, &ref_o, &ref_e,
							&ref_rc);
			}
			buf_free(&block_o);
			buf_free(&block_e);
		}

		char *th_argv[] = { (char *)dump, (char *)"--text", NULL };
		run_capture(th_argv, ref_o.p ? ref_o.p : "", root, &th_o, &th_e,
					&th_rc);

		if (ours_rc && th_rc) {
			/* A layout the data lists and has no file for: neither
			 * reads it. */
			if (verbose)
				printf("%s: neither reads it\n", label);
		} else if (ours_rc || th_rc) {
			char oe[256], te[256];
			one_line(oe, sizeof oe, &ours_e);
			one_line(te, sizeof te, &th_e);
			printf("%s: files %s; tool %s\n", label,
				   oe[0] ? oe : "read",
				   te[0] ? te : (ref_o.n ? "read" : "no text"));
			pairs++;
			differ++;
		} else {
			Table a, b;
			pairs++;
			table_read(&a, ours_o.p ? ours_o.p : "");
			table_read(&b, th_o.p ? th_o.p : "");
			bool anya = false, anyb = false;
			for (size_t k = 0; k < 256 * 4 * 4; k++) {
				anya = anya || a.typed[k];
				anyb = anyb || b.typed[k];
			}
			if (!anya && !anyb) {
				/* Both readings name no character at all: a projection
				 * that returns nothing compares clean against itself, so
				 * this is a finding. */
				differ++;
				printf("%s: neither reading names a character\n",
					   label);
			} else {
				compared++;
				int keys = 0;
				for (size_t k = 0; k < 256 * 4 * 4; k++)
					if (level_differs(&a, &b, k))
						keys++;
				if (keys) {
					differ++;
					printf("%s: %d keys differ\n", label, keys);
					if (verbose)
						for (size_t k = 0; k < 256 * 4 * 4; k++)
							if (level_differs(&a, &b, k))
								printf("  %3d g%d l%d  files 0x%x, 0x%x "
									   "locked  tool 0x%x, 0x%x locked\n",
									   (int)(k / 16),
									   (int)((k / 4) % 4) + 1,
									   (int)(k % 4) + 1, a.sym[k],
									   a.locked[k], b.sym[k], b.locked[k]);
				}
			}
		}
		buf_free(&ours_o);
		buf_free(&ours_e);
		buf_free(&ref_o);
		buf_free(&ref_e);
		buf_free(&th_o);
		buf_free(&th_e);
	}
	free(named);
	if (todo != named)
		free(todo);
	if (!compared) {
		fprintf(stderr, "xkbdiff: no pair was compared\n");
		return 1;
	}
	printf("%d pairs, %d differ\n", pairs, differ);
	return differ ? 1 : 0;
}
