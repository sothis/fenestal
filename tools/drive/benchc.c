/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * bench: one environment's benchmark run, brought home.
 *
 *   bench [--variant v] [--backend x11|wayland] [--env name] [--out dir]
 *         [--schema path] [--label name] [--seconds s] [--]
 *         [--bench-<key>=<value> ...]
 *
 * The testbed's own benchmark mode does the measuring (DESIGN *Benchmarking*);
 * this starts it with --bench-emit, so each record arrives on stderr between
 * the two marker lines, and keeps the program's log in build/drive/. Each
 * record is then kept as bench-sweep keeps one (benchkeep.c): checked against
 * tools/bench/schema.json, stamped with the tree's commit, written where the
 * reports look for them (FNL_BENCH_OUT, --out, or the state directory's
 * bench/), and a line written to the ledger under --env (the backend's name
 * where none is given), as round's are. A record that fails its check is not
 * kept; the program's own copy of every record is in build/drive/bench.
 * Arguments after `--` go to the program as they are.
 *
 * Where bench_sweep.c drives every environment in turn, this is the one it is
 * run in: the cell, as pace and round are their own.
 */
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "benchcheck.h"
#include "benchkeep.h"
#include "ledger.h"
#include "tree.h"

/* The most records one run keeps: one a repeat, and --bench-repeats goes to
 * 100. */
#define MAX_RECORDS 128

/* The most words handed to the program after this program's own. */
#define MAX_PASSED 31

/* The record files' directory: FNL_BENCH_OUT, --out, or the state
 * directory's bench/. */
static void out_dir(char *path, size_t n, const char *given)
{
	if (given) {
		snprintf(path, n, "%s", given);
		return;
	}
	const char *env = getenv("FNL_BENCH_OUT");
	if (env && *env) {
		snprintf(path, n, "%s", env);
		return;
	}
	const char *state = getenv("XDG_STATE_HOME");
	const char *home  = getenv("HOME");
	if (state && *state)
		snprintf(path, n, "%.200s/fenestal/bench", state);
	else if (home)
		snprintf(path, n, "%.200s/.local/state/fenestal/bench", home);
	else
		snprintf(path, n, ".");
}

static bool read_text(const char *path, Str *out)
{
	FILE *f = fopen(path, "r");
	if (!f)
		return false;
	char   buf[8192];
	size_t got;
	while ((got = fread(buf, 1, sizeof buf, f)) > 0)
		str_add(out, buf, got);
	fclose(f);
	return true;
}

/* `key` and `val` as one word into `out`, or false, said, where it does not
 * fit: a word cut short is another word, and the program would be told
 * something else. */
static bool word(char *out, size_t n, const char *what, const char *key,
				 const char *val)
{
	const int len = snprintf(out, n, "%s%s", key, val);
	if (len < 0 || (size_t)len >= n) {
		fprintf(stderr, "bench: %s is longer than the %d bytes it is given "
						"to the program in\n", what, (int)n - 1);
		return false;
	}
	return true;
}

/* The ledger's line for a run that kept no record. */
static void ledger_failed(const char *env, const char *variant,
						  const char *why)
{
	Str ex = { 0 };
	str_adds(&ex, "\"status\": \"failed\", \"why\": ");
	ledger_json(&ex, why);
	(void)ledger_append("bench", env, variant, ex.p);
	str_free(&ex);
}

int main(int argc, char **argv)
{
	const char *variant  = "release";
	const char *backend  = "x11";
	const char *env_name = NULL;
	const char *label    = "";
	const char *out      = NULL;
	const char *schema_w = NULL;
	const char *seconds  = "20";
	char       *passthru[MAX_PASSED];
	int         np = 0;

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (!strcmp(a, "--")) {
			if (np + (argc - i - 1) > MAX_PASSED) {
				fprintf(stderr, "bench: %d words at most go to the "
								"program\n", MAX_PASSED);
				return 2;
			}
			for (int j = i + 1; j < argc; j++)
				passthru[np++] = argv[j];
			break;
		} else if (!strcmp(a, "--variant") && i + 1 < argc) {
			variant = argv[++i];
		} else if (!strcmp(a, "--backend") && i + 1 < argc) {
			backend = argv[++i];
		} else if (!strcmp(a, "--env") && i + 1 < argc) {
			env_name = argv[++i];
		} else if (!strcmp(a, "--out") && i + 1 < argc) {
			out = argv[++i];
		} else if (!strcmp(a, "--schema") && i + 1 < argc) {
			schema_w = argv[++i];
		} else if (!strcmp(a, "--label") && i + 1 < argc) {
			label = argv[++i];
		} else if (!strcmp(a, "--seconds") && i + 1 < argc) {
			seconds = argv[++i];
		} else if (!strncmp(a, "--bench-", 8)) {
			if (np >= MAX_PASSED) {
				fprintf(stderr, "bench: %d words at most go to the "
								"program\n", MAX_PASSED);
				return 2;
			}
			passthru[np++] = argv[i];
		} else {
			fprintf(stderr, "bench: %s is not an option (--variant, "
							"--backend, --env, --out, --schema, --label, "
							"--seconds, --, --bench-*)\n", a);
			return 2;
		}
	}
	const char *env = env_name ? env_name : backend;

	char self[1024], exe[1100];
	if (!pf_self_dir(self, sizeof self)) {
		fprintf(stderr, "bench: cannot find this program's directory\n");
		return 2;
	}
	snprintf(exe, sizeof exe, "%s%cfenestal-testbed" PF_SUFFIX, self, PF_SEP);

	/* The schema first: a run whose records cannot be checked would be
	 * measured for nothing kept. The tree's own where this program is in
	 * one, build/<group>/<tree>/<variant>/. */
	char schema_path[1300], err[512] = "";
	if (schema_w)
		snprintf(schema_path, sizeof schema_path, "%s", schema_w);
	else
		snprintf(schema_path, sizeof schema_path,
				 "%s" TREE_UP "/tools/bench/schema.json", self);
	BenchSchema *schema = benchcheck_load(schema_path, err, sizeof err);
	if (!schema) {
		fprintf(stderr, "bench: %s -- --schema names the tree's "
						"tools/bench/schema.json\n", err);
		return 2;
	}

	static char run_w[]  = "--bench-run";
	static char quit_w[] = "--bench-quit";
	static char emit_w[] = "--bench-emit";
	/* One token: the program's options take their value after an `=`. The
	 * program's own copy of each record goes beside its log, unchecked;
	 * the kept one is written below. After these, a word passed through
	 * still has the last say. */
	static const char own_dir[] = "build/drive/bench";
	char sec_val[64], out_w[64], label_w[300];
	if (!word(sec_val, sizeof sec_val, "--seconds",
			  "--bench-measure-s=", seconds) ||
		!word(label_w, sizeof label_w, "--label", "--bench-label=",
			  label) ||
		!word(out_w, sizeof out_w, "the records' directory",
			  "--bench-out=", own_dir)) {
		benchcheck_free(schema);
		return 2;
	}
	pf_mkdir_p(own_dir);
	char dir[512];
	out_dir(dir, sizeof dir, out);
	pf_mkdir_p(dir);

	char *argv_prog[8 + MAX_PASSED];
	int   an = 0;
	argv_prog[an++] = exe;
	argv_prog[an++] = run_w;
	argv_prog[an++] = quit_w;
	argv_prog[an++] = emit_w;
	argv_prog[an++] = sec_val;
	argv_prog[an++] = out_w;
	if (*label)
		argv_prog[an++] = label_w;
	for (int i = 0; i < np; i++)
		argv_prog[an++] = passthru[i];
	argv_prog[an] = NULL;

	/* The environment: the backend named, the port off (nothing here speaks
	 * it), the ranking left as the run asks -- every other word this
	 * program has, however many. */
	char env_off[] = "FNL_MCP=0";
	char env_backend[64];
	if (!word(env_backend, sizeof env_backend, "--backend", "FNL_BACKEND=",
			  backend)) {
		benchcheck_free(schema);
		return 2;
	}
	int ne_all = 0;
	while (environ[ne_all])
		ne_all++;
	char **envp = malloc(sizeof *envp * ((size_t)ne_all + 3));
	if (!envp) {
		fprintf(stderr, "bench: no memory\n");
		benchcheck_free(schema);
		return 2;
	}
	int ne = 0;
	for (char **e = environ; *e; e++) {
		if (!strncmp(*e, "FNL_MCP=", 8) || !strncmp(*e, "FNL_BACKEND=", 12))
			continue;
		envp[ne++] = *e;
	}
	envp[ne++] = env_off;
	envp[ne++] = env_backend;
	envp[ne]   = NULL;

	char log_path[512];
	snprintf(log_path, sizeof log_path, "build/drive/bench-%s-%s.log", backend,
			 variant);
	pf_mkdir_p("build/drive");

	Prog pr;
	memset(&pr, 0, sizeof pr);
	prog_start(&pr, argv_prog, envp, log_path);
	/* The program ends itself; this waits for it and takes its code. */
	pr.rc    = pf_proc_wait(pr.pid);
	pr.ended = true;
	free(envp);

	lines_read(&pr);
	Str log = { 0 };
	if (!read_text(log_path, &log))
		fprintf(stderr, "bench: no log at %s\n", log_path);
	Str recs[MAX_RECORDS];
	memset(recs, 0, sizeof recs);
	const int emitted = bench_records(log.p ? log.p : "", recs, MAX_RECORDS);
	str_free(&log);
	const int nrec = emitted < MAX_RECORDS ? emitted : MAX_RECORDS;
	int       bad  = 0;
	if (!emitted) {
		printf("no record: the program said none (rc %d)\n", pr.rc);
		ledger_failed(env, variant, "no record came back");
		bad = 1;
	} else if (pr.rc != 0 && pr.rc != 2) {
		/* A record and then a failed exit -- a sanitizer report at the
		 * end, a rejected shutdown -- is no successful run, however
		 * complete the record reads: none is kept, as the sweep keeps
		 * none. But 2 is the testbed's own word for a run that was
		 * invalid or aborted, whose record says why. */
		char why[64];
		snprintf(why, sizeof why, "the program exited %d", pr.rc);
		fprintf(stderr, "bench: %s; its %d record(s) are not kept\n", why,
				emitted);
		ledger_failed(env, variant, why);
		bad = 1;
	} else {
		if (emitted > nrec)
			fprintf(stderr, "bench: %d records came back; the first %d are "
							"kept\n", emitted, nrec);
		char head[64] = "";
		bool dirty    = false;
		char root[1100];
		snprintf(root, sizeof root, "%s" TREE_UP, self);
		bench_commit(root, head, sizeof head, &dirty);
		int kept = 0;
		for (int r = 0; r < nrec; r++) {
			Str       ex = { 0 };
			BenchKept k;
			if (!bench_keep(schema, recs[r].p ? recs[r].p : "", env, dir,
							head, dirty, &ex, &k)) {
				printf("%s\n", k.why);
				bad = 1;
				str_free(&ex);
				continue;
			}
			printf("%s -> %s\n", k.said, k.path);
			(void)ledger_append("bench", env, variant, ex.p);
			str_free(&ex);
			kept++;
			if (!k.complete)
				bad = 1;
		}
		printf("%d of %d record(s) kept\n", kept, emitted);
	}
	for (int r = 0; r < nrec; r++)
		str_free(&recs[r]);
	benchcheck_free(schema);
	return bad;
}
