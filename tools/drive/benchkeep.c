/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A benchmark run's records kept: see benchkeep.h.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "benchcheck.h"
#include "benchkeep.h"
#include "json.h"
#include "ledger.h"
#include "mcp_client.h"

int bench_records(const char *log, Str recs[], int max)
{
	int         n  = 0;
	bool        in = false;
	Str         cur = { 0 };
	const char *p   = log;
	const size_t lb = strlen(BENCH_BEGIN), le = strlen(BENCH_END);
	while (p && *p) {
		const char  *nl = strchr(p, '\n');
		const size_t l  = nl ? (size_t)(nl - p) : strlen(p);
		if (l >= lb && !strncmp(p, BENCH_BEGIN, lb)) {
			in    = true;
			cur.n = 0;
			if (cur.p)
				cur.p[0] = '\0';
		} else if (l >= le && !strncmp(p, BENCH_END, le)) {
			if (in && cur.n) {
				if (n < max)
					str_add(&recs[n], cur.p ? cur.p : "", cur.n);
				n++;
			}
			in = false;
		} else if (in) {
			str_add(&cur, p, l);
			str_addc(&cur, '\n');
		}
		p = nl ? nl + 1 : p + l;
	}
	str_free(&cur);
	return n;
}

/* The first line `cmd` printed, its line end taken off; "" where it
 * printed none or could not be run (sh_run() runs nothing on Windows). */
static void first_line(const char *cmd, char *out, size_t n)
{
	Str o  = { 0 };
	int st = -1;
	out[0] = '\0';
	if (sh_run(cmd, &o, &st) && o.p && st == 0) {
		const size_t l = strcspn(o.p, "\r\n");
		snprintf(out, n, "%.*s", (int)(l < n ? l : n - 1), o.p);
	}
	str_free(&o);
}

void bench_commit(const char *root, char *head, size_t hn, bool *dirty)
{
	char cmd[1300], line[256];
	/* popen() is the shell's on POSIX and cmd's on Windows: the quote that
	 * keeps a path whole is not the same one. */
#if defined(_WIN32)
	snprintf(cmd, sizeof cmd,
			 "git -C \"%.1000s\" rev-parse --short HEAD 2>nul", root);
#else
	snprintf(cmd, sizeof cmd,
			 "git -C '%.1000s' rev-parse --short HEAD 2>/dev/null", root);
#endif
	first_line(cmd, head, hn);
#if defined(_WIN32)
	snprintf(cmd, sizeof cmd,
			 "git -C \"%.1000s\" status --porcelain --untracked-files=no "
			 "2>nul",
			 root);
#else
	snprintf(cmd, sizeof cmd,
			 "git -C '%.1000s' status --porcelain --untracked-files=no "
			 "2>/dev/null",
			 root);
#endif
	first_line(cmd, line, sizeof line);
	*dirty = line[0] != '\0';
}

/* The name a record is kept under: when it was taken, where, and what it
 * was called. */
static void record_path(const JVal *doc, const char *place,
						const char *out_dir, char *path, size_t n)
{
	const JVal *run  = json_get(doc, "run");
	const JVal *when = json_get(run, "started_utc");
	const JVal *id   = json_get(run, "id");
	const JVal *host = json_get(json_get(doc, "machine"), "host");
	char stamp[32] = "00000000T000000Z", hostname[128] = "unknown";
	char place_c[160];
	if (when && when->kind == JSTR) {
		/* The digits of the moment, then the Z of UTC. */
		size_t o = 0;
		for (const char *p = when->str; *p && o < 15; p++)
			if (*p != '-' && *p != ':')
				stamp[o++] = *p;
		stamp[o] = '\0';
		if (o < sizeof stamp - 2) {
			stamp[o]     = 'Z';
			stamp[o + 1] = '\0';
		}
	}
	if (host && host->kind == JSTR && host->str[0])
		snprintf(hostname, sizeof hostname, "%s", host->str);
	snprintf(place_c, sizeof place_c, "%s", place);
	char *at = strchr(place_c, '@');
	if (at)
		*at = '\0';
	for (char *p = place_c; *p; p++)
		if (*p == ':')
			*p = '-';
	const char *idstr = id && id->kind == JSTR ? id->str : "run";
	snprintf(path, n, "%.300s/bench-%s-%s-%.80s-%s.json", out_dir, stamp,
			 hostname, place_c, idstr);
}

/* A number at the end of a path through the document:
 * metrics.frame.rate_fps.value, say. False where it is not a number. */
static bool num_at(const JVal *doc, const char *a, const char *b,
				   const char *c, const char *d, double *v)
{
	const JVal *x = json_get(doc, a);
	if (b)
		x = json_get(x, b);
	if (c)
		x = json_get(x, c);
	if (d)
		x = json_get(x, d);
	if (!x || x->kind != JNUM)
		return false;
	*v = x->num;
	return true;
}

/* The record summed in a line. */
static void summary(const JVal *doc, char *out, size_t n)
{
	const JVal *run    = json_get(doc, "run");
	const JVal *status = json_get(run, "status");
	const char *st     = status && status->kind == JSTR ? status->str : "?";
	double      rate = 0, p99 = 0, low = 0;
	const bool  has_rate =
		num_at(doc, "metrics", "frame", "rate_fps", "value", &rate);
	const bool has_low =
		num_at(doc, "metrics", "frame", "low_1pct_fps", "value", &low);
	char r[32] = "-", p[32] = "-", l[32] = "-";
	if (has_rate)
		snprintf(r, sizeof r, "%.1f", rate);
	if (num_at(doc, "metrics", "frame", "interval_ms", "p99", &p99))
		snprintf(p, sizeof p, "%.2f", p99);
	if (has_low)
		snprintf(l, sizeof l, "%.0f", low);
	snprintf(out, n, "%s, %s fps, p99 %s ms, 1%% low %s", st, r, p, l);
}

/* What the ledger's line says of the record: the device, the file, its
 * status and series, the size, the rate, p99 and whether it waited for the
 * display. */
static void ledger_members(const JVal *doc, const char *path, Str *ex)
{
	const JVal *run    = json_get(doc, "run");
	const JVal *plat   = json_get(doc, "platform");
	const JVal *gpu    = json_get(plat, "gpu");
	const JVal *area   = json_get(plat, "area_w_px");
	const JVal *areah  = json_get(plat, "area_h_px");
	const JVal *series = json_get(run, "series");
	const JVal *status = json_get(run, "status");
	const JVal *vsync  = json_get(json_get(doc, "options"), "vsync");
	double      v      = 0;
	if (gpu && gpu->kind == JSTR) {
		str_adds(ex, "\"device\": ");
		ledger_json(ex, gpu->str);
		str_adds(ex, ", ");
	}
	str_adds(ex, "\"file\": ");
	ledger_json(ex, path);
	str_adds(ex, ", ");
	if (status && status->kind == JSTR) {
		str_adds(ex, "\"status\": ");
		ledger_json(ex, status->str);
		str_adds(ex, ", ");
	}
	if (series && series->kind == JSTR) {
		str_adds(ex, "\"series\": ");
		ledger_json(ex, series->str);
		str_adds(ex, ", ");
	}
	if (area && areah && area->kind == JNUM && areah->kind == JNUM)
		str_addf(ex, "\"size\": \"%d x %d\", ", (int)area->num,
				 (int)areah->num);
	if (num_at(doc, "metrics", "frame", "rate_fps", "value", &v))
		str_addf(ex, "\"rate_fps\": %.6g, ", v);
	else
		str_adds(ex, "\"rate_fps\": null, ");
	if (num_at(doc, "metrics", "frame", "interval_ms", "p99", &v))
		str_addf(ex, "\"p99_ms\": %.6g, ", v);
	else
		str_adds(ex, "\"p99_ms\": null, ");
	str_addf(ex, "\"vsync\": %s",
			 !vsync || (vsync->kind == JBOOL && vsync->b) ? "true"
														   : "false");
}

bool bench_keep(BenchSchema *schema, const char *text, const char *place,
				const char *out_dir, const char *head, bool dirty, Str *ex,
				BenchKept *k)
{
	char err[512] = "";
	memset(k, 0, sizeof *k);
	JVal *doc = json_parse(text, err, sizeof err);
	if (!doc) {
		snprintf(k->why, sizeof k->why, "a record that does not parse: %s",
				 err);
		return false;
	}
	JVal *run = json_get(doc, "run");
	if (head[0]) {
		json_set_str(run, "commit", head);
		json_set_bool(run, "dirty", dirty);
	} else {
		json_set_null(run, "commit");
		json_set_null(run, "dirty");
	}
	/* The record as the program emitted it is what the schema speaks of:
	 * the commit stamped above is ours, not the program's. */
	Str  problems = { 0 };
	bool ok       = benchcheck(schema, text, &problems, err, sizeof err);
	if (!ok || problems.n) {
		if (!ok)
			snprintf(k->why, sizeof k->why,
					 "a record that does not parse: %s", err);
		else
			snprintf(k->why, sizeof k->why,
					 "a record that fails its check: %.*s",
					 (int)strcspn(problems.p, "\n"), problems.p);
		str_free(&problems);
		json_free(doc);
		return false;
	}
	str_free(&problems);
	record_path(doc, place, out_dir, k->path, sizeof k->path);
	Str out = { 0 };
	json_write(doc, 1, &out);
	/* Binary: the record is the same bytes on Windows, where a text
	 * stream would end each line CRLF. */
	FILE *f     = fopen(k->path, "wb");
	bool  wrote = f && fwrite(out.p ? out.p : "", 1, out.n, f) == out.n;
	if (f && fclose(f) != 0)
		wrote = false;
	str_free(&out);
	if (!wrote) {
		snprintf(k->why, sizeof k->why, "cannot write %.580s", k->path);
		json_free(doc);
		return false;
	}
	summary(doc, k->said, sizeof k->said);
	const JVal *status = json_get(run, "status");
	k->complete = status && status->kind == JSTR &&
				  !strcmp(status->str, "complete");
	ledger_members(doc, k->path, ex);
	json_free(doc);
	return true;
}
