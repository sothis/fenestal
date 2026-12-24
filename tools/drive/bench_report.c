/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Tables from fenestal-bench/1 records.
 *
 *     bench-report [<record or directory>...]
 *     bench-report --csv [...]
 *     bench-report --compare <a> <b>
 *     bench-report --fit [...]
 *     bench-report --html [--compare <a> <b>] [...]
 *
 * With no path, the records in the state directory the testbed writes them
 * to ($XDG_STATE_HOME/fenestal/bench, or ~/.local/state/fenestal/bench).
 *
 * A row is a series: the repeats of one start, which share `run.series`,
 * each a window of its own. Its figures are the mean over its complete runs
 * with the standard deviation beside it, and a series of one run says so --
 * one run indicates and several that agree measure, as docs/benchmarks.md
 * has it. Invalid and aborted runs are counted and left out of the figures.
 * Markdown by default, in docs/benchmarks.md's shape; --csv a line a run,
 * every metric a column.
 *
 * --compare takes two records, or two series by id, and sets each metric of
 * the second against the first, with the change in per cent. --fit reads
 * the records of each place at more than one presented size and fits a
 * frame's cost against the area: the milliseconds it costs at no pixels and
 * the milliseconds a megapixel adds, GPU and CPU each, with the standard
 * errors of both where the runs repeat.
 *
 * --html writes the same table, or the same comparison, as one HTML page
 * with nothing outside it, and under it the charts a record can draw, each
 * an inline SVG. Every record is checked first (benchcheck.c); one that
 * fails is named and left out.
 */
#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "benchcheck.h"
#include "json.h"
#include "mcp_client.h"
#include "tree.h"

typedef struct {
	JVal       *doc;
	const char *path;
	int         seq; /* the order it was read in, which the sort keeps */
} Rec;

/* Every record read, as many as there are: the array grows, so a pointer
 * into it is good until the next load_one(), and what is held across one
 * is an index. */
static Rec *docs;
static int  ndocs, docs_cap;

/* The room an array of `cap` takes to hold `need`, doubling from 16. */
static int grown_cap(int cap, int need)
{
	int c = cap ? cap : 16;
	while (c < need)
		c *= 2;
	return c;
}

/* The array `arr` of `cap` elements grown to hold `need`: `ok` false, with
 * both as they were, where memory ran out. A macro, the realloc() at each
 * site on its own typed pointer, and malloc() for an array not yet made:
 * -fanalyzer loses a heap pointer handed through a void *, and reads a
 * realloc() of NULL as a free of it, so two arrays' first growths were a
 * double free that is not there. */
#define GROW(arr, cap, need, ok)                                           \
	do {                                                                   \
		(ok) = true;                                                       \
		if ((need) > (cap)) {                                              \
			const int    grow_c_ = grown_cap((cap), (need));               \
			const size_t grow_n_ = sizeof *(arr) * (size_t)grow_c_;        \
			void        *grow_q_ = (arr) ? realloc((arr), grow_n_)         \
										 : malloc(grow_n_);                \
			if (grow_q_) {                                                 \
				(arr) = grow_q_;                                           \
				(cap) = grow_c_;                                           \
			} else {                                                       \
				(ok) = false;                                              \
			}                                                              \
		}                                                                  \
	} while (0)

/* ---- a record's values -------------------------------------------------- */

static double num_or_none(const JVal *v, bool *has)
{
	*has = v && v->kind == JNUM;
	return *has ? v->num : 0.0;
}

/* metric(doc, (group, name), part): the figure's value, or the named part
 * of its distribution; `part` NULL is "value". */
static double metric(const Rec *r, const char *group, const char *name,
					 const char *part, bool *has)
{
	const JVal *g = json_get(r->doc, "metrics");
	g             = json_get(g, group);
	return num_or_none(json_get(json_get(g, name), part ? part : "value"),
					   has);
}

static bool str_at(const JVal *obj, const char *key, const char **out)
{
	const JVal *v = json_get(obj, key);
	if (v && v->kind == JSTR) {
		*out = v->str;
		return true;
	}
	return false;
}

static double area_mp(const Rec *r, bool *has)
{
	const JVal *p = json_get(r->doc, "platform");
	bool        hw = false, hh = false;
	const double w = num_or_none(json_get(p, "area_w_px"), &hw);
	const double h = num_or_none(json_get(p, "area_h_px"), &hh);
	*has           = hw && hh && w != 0 && h != 0;
	return *has ? w * h / 1e6 : 0.0;
}

static void size_px(const Rec *r, char *out, size_t n, bool *has)
{
	const JVal *p  = json_get(r->doc, "platform");
	const JVal *wv = json_get(p, "area_w_px");
	const JVal *hv = json_get(p, "area_h_px");
	*has = wv && wv->kind == JNUM && hv && hv->kind == JNUM && wv->num &&
		   hv->num;
	if (*has)
		snprintf(out, n, "%dx%d", (int)wv->num, (int)hv->num);
	else
		out[0] = '\0';
}

static double mp_s(const Rec *r, bool *has)
{
	bool         hr = false, ha = false;
	const double rate = metric(r, "frame", "rate_fps", NULL, &hr);
	const double area = area_mp(r, &ha);
	*has = hr && ha && rate != 0 && area != 0;
	return *has ? rate * area : 0.0;
}

static double per_mp(const Rec *r, const char *name, bool *has)
{
	bool         hc = false, ha = false;
	const double cost = metric(r, "frame", name, "mean", &hc);
	const double area = area_mp(r, &ha);
	*has = hc && ha && cost != 0 && area != 0;
	return *has ? cost / area : 0.0;
}

/* The shortest text that reads back as `v`. */
static void num_text(double v, char *out, size_t n)
{
	if (v == floor(v) && fabs(v) < 9e15)
		snprintf(out, n, "%lld", (long long)v);
	else {
		for (int p = 1; p <= 17; p++) {
			snprintf(out, n, "%.*g", p, v);
			if (strtod(out, NULL) == v)
				break;
		}
		if (!strpbrk(out, ".eE"))
			strncat(out, ".0", n - strlen(out) - 1);
	}
}

/* A scalar as JSON spells it, a string without its quotes. */
static void scalar_str(Str *s, const JVal *v)
{
	if (!v) {
		str_adds(s, "null");
		return;
	}
	switch (v->kind) {
	case JNULL: str_adds(s, "null"); break;
	case JBOOL: str_adds(s, v->b ? "true" : "false"); break;
	case JNUM: {
		char t[64];
		num_text(v->num, t, sizeof t);
		str_adds(s, t);
		break;
	}
	case JSTR: str_adds(s, v->str); break;
	case JARR: str_adds(s, "[...]"); break;
	case JOBJ: str_adds(s, "{...}"); break;
	}
}

static bool truthy(const JVal *v)
{
	if (!v)
		return false;
	switch (v->kind) {
	case JNULL: return false;
	case JBOOL: return v->b;
	case JNUM: return v->num != 0;
	case JSTR: return v->str[0] != '\0';
	case JARR:
	case JOBJ: return v->n > 0;
	}
	return false;
}

static bool str_eq(const JVal *v, const char *s)
{
	return v && v->kind == JSTR && !strcmp(v->str, s);
}

/* ---- where a record was taken ------------------------------------------- */

/* place(): the host, the renderer and backend, and the GPU in the driver's
 * short name where it has one. */
static void place(const Rec *r, char *out, size_t n)
{
	const char *host = "?";
	str_at(json_get(r->doc, "machine"), "host", &host);
	const JVal *p     = json_get(r->doc, "platform");
	const char *rend = "";
	const char *back = "";
	const char *gpu  = "";
	str_at(p, "renderer", &rend);
	str_at(p, "backend", &back);
	if (!str_at(p, "gpu_short", &gpu))
		str_at(p, "gpu", &gpu);
	snprintf(out, n, "%s, %s on %s, %s", host, rend, back, gpu);
}

/* full_place(): the GPU as its driver names it, which tells NVK's from
 * NVIDIA's own where the short name does not. */
static void full_place(const Rec *r, char *out, size_t n)
{
	const char *host = "?";
	str_at(json_get(r->doc, "machine"), "host", &host);
	const JVal *p     = json_get(r->doc, "platform");
	const char *rend = "";
	const char *back = "";
	const char *gpu  = "";
	str_at(p, "renderer", &rend);
	str_at(p, "backend", &back);
	if (!str_at(p, "gpu", &gpu))
		str_at(p, "gpu_short", &gpu);
	snprintf(out, n, "%s, %s on %s, %s", host, rend, back, gpu);
}

/* conditions(): the run's options said where they differ from the default,
 * and its label first. */
static void conditions(const Rec *r, char *out, size_t n)
{
	static const char *const KEYS[] = {
		"vsync",         "redraw",       "scene-motion",
		"scene-motion-px", "scene-scale", "scale",
		"load-threads",  "load-duty",    "antialias",
		"late-latch",    "fullscreen",   "load-affinity",
		"load-priority", "process-affinity", "priority",
		"cost-sampling",
	};
	const JVal *o = json_get(r->doc, "options");
	Str         said = { 0 };
	for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++) {
		const JVal *v = json_get(o, KEYS[i]);
		if (!v)
			continue;
		Str word = { 0 };
		const char *k = KEYS[i];
		if (!strcmp(k, "vsync")) {
			if (!truthy(v))
				str_adds(&word, "vsync off");
		} else if (!strcmp(k, "redraw")) {
			if (!str_eq(v, "every-frame"))
				scalar_str(&word, v);
		} else if (!strcmp(k, "scene-motion")) {
			if (truthy(v))
				str_adds(&word, "moving");
		} else if (!strcmp(k, "load-threads")) {
			if (truthy(v)) {
				str_adds(&word, "load ");
				scalar_str(&word, v);
			}
		} else if (!strcmp(k, "antialias")) {
			if (!str_eq(v, "default"))
				scalar_str(&word, v);
		} else if (!strcmp(k, "late-latch")) {
			if (!str_eq(v, "auto")) {
				str_adds(&word, "latch ");
				scalar_str(&word, v);
				const JVal *ms = json_get(o, "late-latch-ms");
				if (str_eq(v, "fixed") && ms) {
					str_adds(&word, " ");
					scalar_str(&word, ms);
					str_adds(&word, " ms");
				}
			}
		} else if (!strcmp(k, "scene-motion-px")) {
			if (truthy(v)) {
				str_adds(&word, "by ");
				scalar_str(&word, v);
				str_adds(&word, " px");
			}
		} else if (!strcmp(k, "scene-scale")) {
			if (v->kind == JNUM && v->num != 1) {
				str_adds(&word, "scene /");
				scalar_str(&word, v);
			}
		} else if (!strcmp(k, "scale")) {
			if (!str_eq(v, "desktop")) {
				str_adds(&word, "scale ");
				scalar_str(&word, v);
			}
		} else if (!strcmp(k, "load-duty")) {
			/* A load's alone, and all of the slot unless said. */
			if (truthy(json_get(o, "load-threads")) && v->kind == JNUM &&
				v->num != 100) {
				str_adds(&word, "duty ");
				scalar_str(&word, v);
				str_adds(&word, "%");
			}
		} else if (!strcmp(k, "cost-sampling")) {
			if (!truthy(v))
				str_adds(&word, "no cost sampling");
		} else if (!strcmp(k, "fullscreen")) {
			if (truthy(v))
				str_adds(&word, "fullscreen");
		} else if (!strcmp(k, "load-affinity")) {
			if (truthy(v)) {
				str_adds(&word, "load on ");
				scalar_str(&word, v);
			}
		} else if (!strcmp(k, "load-priority")) {
			if (truthy(v)) {
				str_adds(&word, "load nice ");
				scalar_str(&word, v);
			}
		} else if (!strcmp(k, "process-affinity")) {
			if (truthy(v)) {
				str_adds(&word, "program on ");
				scalar_str(&word, v);
			}
		} else if (!strcmp(k, "priority")) {
			if (truthy(v)) {
				str_adds(&word, "nice ");
				scalar_str(&word, v);
			}
		}
		if (word.n) {
			if (said.n)
				str_adds(&said, ", ");
			str_adds(&said, word.p);
		}
		str_free(&word);
	}
	const char *label = "";
	str_at(json_get(r->doc, "run"), "label", &label);
	if (label[0]) {
		Str all = { 0 };
		str_adds(&all, label);
		if (said.n) {
			str_adds(&all, ", ");
			str_adds(&all, said.p);
		}
		snprintf(out, n, "%s", all.p);
		str_free(&all);
	} else {
		snprintf(out, n, "%s", said.n ? said.p : "defaults");
	}
	str_free(&said);
}

static bool complete(const Rec *r)
{
	const char *st = "";
	str_at(json_get(r->doc, "run"), "status", &st);
	return !strcmp(st, "complete");
}

static const char *run_series(const Rec *r)
{
	const char *s = "";
	str_at(json_get(r->doc, "run"), "series", &s);
	return s;
}

static const char *run_id(const Rec *r)
{
	const char *s = "";
	str_at(json_get(r->doc, "run"), "id", &s);
	return s;
}

static const char *started(const Rec *r)
{
	const char *s = "";
	str_at(json_get(r->doc, "run"), "started_utc", &s);
	return s;
}

/* Two of one moment in the order they were read: qsort() is not stable, so
 * the reading's order is the tie's key. */
static int by_started(const void *a, const void *b)
{
	const Rec *x = a, *y = b;
	const int  c = strcmp(started(x), started(y));
	return c ? c : (x->seq > y->seq) - (x->seq < y->seq);
}

/* The records by the moment they began, and two of one moment where they
 * were. */
static void sort_by_started(void)
{
	if (ndocs > 1)
		qsort(docs, (size_t)ndocs, sizeof docs[0], by_started);
}

/* ---- loading ------------------------------------------------------------ */

static void state_dir(char *out, size_t n)
{
	const char *s = getenv("XDG_STATE_HOME");
	const char *h = getenv("HOME");
	if (s && *s)
		snprintf(out, n, "%s/fenestal/bench", s);
	else if (h && *h)
		snprintf(out, n, "%.400s/.local/state/fenestal/bench", h);
	else
		snprintf(out, n, ".");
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

static BenchSchema *g_schema;

/* One record from `path`: parsed, checked, and kept where it is sound;
 * named on stderr where it is not. */
static void load_one(const char *path)
{
	bool room;
	GROW(docs, docs_cap, ndocs + 1, room);
	if (!room) {
		fprintf(stderr, "%s: no memory to hold it; left out\n", path);
		return;
	}
	Str text = { 0 };
	if (!read_text(path, &text)) {
		fprintf(stderr, "%s: cannot be read; left out\n", path);
		str_free(&text);
		return;
	}
	char err[512] = "";
	Str  found    = { 0 };
	if (!benchcheck(g_schema, text.p ? text.p : "", &found, err,
					sizeof err)) {
		fprintf(stderr, "%s: %s; left out\n", path, err);
		str_free(&text);
		return;
	}
	if (found.n) {
		fprintf(stderr, "%s: %.*s; left out\n", path,
				(int)strcspn(found.p, "\n"), found.p);
		str_free(&text);
		str_free(&found);
		return;
	}
	str_free(&found);
	JVal *doc = json_parse(text.p ? text.p : "", err, sizeof err);
	str_free(&text);
	if (!doc) {
		fprintf(stderr, "%s: %s; left out\n", path, err);
		return;
	}
	docs[ndocs].doc  = doc;
	docs[ndocs].path = strdup(path);
	docs[ndocs].seq  = ndocs;
	ndocs++;
}

/* One record of a folder, or of the paths given: a run already held, under
 * another name, is one run and not a repeat of it. */
static void load_new(const char *path)
{
	const int before = ndocs;
	load_one(path);
	if (ndocs == before)
		return;
	const char *id = run_id(&docs[before]);
	for (int i = 0; *id && i < before; i++)
		if (!strcmp(run_id(&docs[i]), id)) {
			json_free(docs[before].doc);
			free((char *)docs[before].path);
			ndocs = before;
			return;
		}
}

/* Every sound record under `paths`, oldest first. */
static void load_paths(char *const paths[], int npaths)
{
	char        dir_state[600];
	const char *defs[1];
	if (npaths == 0) {
		state_dir(dir_state, sizeof dir_state);
		defs[0] = dir_state;
		paths   = (char *const *)defs;
		npaths  = 1;
	}
	for (int i = 0; i < npaths; i++) {
		const char *p = paths[i];
		char        test[1400];
		snprintf(test, sizeof test, "[ -d '%s' ]", p);
		if (system(test) == 0) {
			char   lcmd[1400];
			char **names = NULL;
			int    nn = 0, ncap = 0;
			snprintf(lcmd, sizeof lcmd, "ls -1 '%s'", p);
			FILE *f = popen(lcmd, "r");
			if (f) {
				char line[1300];
				while (fgets(line, sizeof line, f)) {
					size_t l = strlen(line);
					while (l && (line[l - 1] == '\n' ||
								 line[l - 1] == '\r'))
						line[--l] = '\0';
					if (!l)
						continue;
					char *name = strdup(line);
					bool  room = false;
					if (name)
						GROW(names, ncap, nn + 1, room);
					if (!room) {
						fprintf(stderr, "%s: no memory for its names from "
										"%s on; those are left out\n",
								p, line);
						free(name);
						break;
					}
					names[nn++] = name;
				}
				pclose(f);
			}
			/* ls sorts; the names are the directory's. */
			for (int k = 0; k < nn; k++) {
				char full[1400];
				const size_t pl = strlen(p);
				snprintf(full, sizeof full, "%.900s%s%s", p,
						 pl && p[pl - 1] == '/' ? "" : "/", names[k]);
				const size_t fl = strlen(full);
				if (fl > 5 && !strcmp(full + fl - 5, ".json"))
					load_new(full);
				free(names[k]);
			}
			free(names);
		} else {
			load_new(p);
		}
	}
	sort_by_started();
}

/* ---- the mean and its spread -------------------------------------------- */

typedef struct {
	double v;
	bool   has;
} Num;

/* mean_sd(): the mean over the known values, their sample deviation (not
 * had for fewer than two) and how many there were. */
static void mean_sd(const Num *vals, int n, double *m, double *sd, int *k,
					bool *has_m, bool *has_sd)
{
	int    c   = 0;
	double sum = 0;
	for (int i = 0; i < n; i++)
		if (vals[i].has && isfinite(vals[i].v)) {
			c++;
			sum += vals[i].v;
		}
	*has_m  = c > 0;
	*has_sd = false;
	*m = *sd = 0;
	*k = c;
	if (!c)
		return;
	*m = sum / c;
	if (c < 2)
		return;
	double var = 0;
	for (int i = 0; i < n; i++)
		if (vals[i].has && isfinite(vals[i].v))
			var += (vals[i].v - *m) * (vals[i].v - *m);
	var /= (c - 1);
	*sd     = sqrt(var);
	*has_sd = true;
}

/* ---- the columns -------------------------------------------------------- */

typedef enum {
	COL_SIZE,
	COL_MP,
	COL_FPS,
	COL_MPS,
	COL_P50,
	COL_P99,
	COL_LOW,
	COL_GPU,
	COL_GPU_MP,
	COL_CPU,
	COL_CPU_MP,
	COL_CPU_PCT,
	COL_LATCH,
	COL_READ,
} ColKind;

static const struct {
	const char *title;
	ColKind     kind;
	const char *fmt;
} COLUMNS[] = {
	{ "size px", COL_SIZE, NULL },
	{ "MP", COL_MP, "%.2f" },
	{ "fps", COL_FPS, "%.1f" },
	{ "MP/s", COL_MPS, "%.0f" },
	{ "p50 ms", COL_P50, "%.2f" },
	{ "p99 ms", COL_P99, "%.2f" },
	{ "1% low", COL_LOW, "%.0f" },
	{ "GPU ms", COL_GPU, "%.2f" },
	{ "GPU ms/MP", COL_GPU_MP, "%.2f" },
	{ "CPU ms", COL_CPU, "%.2f" },
	{ "CPU ms/MP", COL_CPU_MP, "%.2f" },
	{ "CPU %", COL_CPU_PCT, "%.0f" },
	{ "latch→shown", COL_LATCH, "%.1f" },
	{ "read→shown", COL_READ, "%.1f" },
};
#define NCOLUMNS ((int)(sizeof COLUMNS / sizeof COLUMNS[0]))

static bool col_num(const Rec *r, ColKind k, double *v)
{
	bool has = false;
	switch (k) {
	case COL_MP: *v = area_mp(r, &has); break;
	case COL_FPS: *v = metric(r, "frame", "rate_fps", NULL, &has); break;
	case COL_MPS: *v = mp_s(r, &has); break;
	case COL_P50: *v = metric(r, "frame", "interval_ms", "p50", &has); break;
	case COL_P99: *v = metric(r, "frame", "interval_ms", "p99", &has); break;
	case COL_LOW: *v = metric(r, "frame", "low_1pct_fps", NULL, &has); break;
	case COL_GPU: *v = metric(r, "frame", "gpu_ms", "mean", &has); break;
	case COL_GPU_MP: *v = per_mp(r, "gpu_ms", &has); break;
	case COL_CPU: *v = metric(r, "frame", "cpu_ms", "mean", &has); break;
	case COL_CPU_MP: *v = per_mp(r, "cpu_ms", &has); break;
	case COL_CPU_PCT: *v = metric(r, "process", "cpu_pct", NULL, &has); break;
	case COL_LATCH:
		*v = metric(r, "frame", "latch_to_shown_ms", "p50", &has);
		break;
	case COL_READ:
		*v = metric(r, "input", "read_to_shown_ms", "p50", &has);
		break;
	case COL_SIZE: has = false; break;
	}
	return has;
}

/* ---- series and the table ----------------------------------------------- */

typedef struct {
	int first;
	int n;
} Series;

static Series *series_of;
static int     nseries, series_cap;

static void group_series(void)
{
	nseries = 0;
	for (int i = 0; i < ndocs; i++) {
		const char *s  = run_series(&docs[i]);
		int         at = -1;
		for (int k = 0; series_of && k < nseries && at < 0; k++)
			if (!strcmp(run_series(&docs[series_of[k].first]), s))
				at = k;
		bool room = false;
		if (at < 0)
			GROW(series_of, series_cap, nseries + 1, room);
		if (room) {
			at                  = nseries++;
			series_of[at].first = i;
			series_of[at].n     = 0;
		} else if (at < 0) {
			static bool said;
			if (!said)
				fprintf(stderr, "%s: no memory for the series; it and those "
								"after it are left out\n", s);
			said = true;
		}
		if (at >= 0)
			series_of[at].n++;
	}
}

/* The three widths a column's figures are said in, each a literal format:
 * the table has no runtime one. */
static void one_of(char *out, size_t n, const char *fmt, double a)
{
	if (!strcmp(fmt, "%.2f"))
		snprintf(out, n, "%.2f", a);
	else if (!strcmp(fmt, "%.1f"))
		snprintf(out, n, "%.1f", a);
	else
		snprintf(out, n, "%.0f", a);
}

static void two_of(char *out, size_t n, const char *fmt, double a, double b)
{
	if (!strcmp(fmt, "%.2f"))
		snprintf(out, n, "%.2f ± %.2f", a, b);
	else if (!strcmp(fmt, "%.1f"))
		snprintf(out, n, "%.1f ± %.1f", a, b);
	else
		snprintf(out, n, "%.0f ± %.0f", a, b);
}

/* One table row: 3 + NCOLUMNS cells of text. */
static void table_row(const Series *s, char cells[][400])
{
	const Rec *first  = &docs[s->first];
	const char *ser   = run_series(first);
	int        good_n = 0, bad = 0;
	for (int i = 0; i < ndocs; i++)
		if (!strcmp(run_series(&docs[i]), ser)) {
			if (complete(&docs[i]))
				good_n++;
			else
				bad++;
		}
	char where[400], under[400];
	place(first, where, sizeof where);
	conditions(first, under, sizeof under);
	char nn[64];
	snprintf(nn, sizeof nn, "%d", good_n);
	if (bad) {
		char more[32];
		snprintf(more, sizeof more, " (+%d not)", bad);
		strncat(nn, more, sizeof nn - strlen(nn) - 1);
	}
	if (good_n == 1)
		strncat(nn, ", indication", sizeof nn - strlen(nn) - 1);
	snprintf(cells[0], 400, "%s", where);
	snprintf(cells[1], 400, "%s", under);
	snprintf(cells[2], 400, "%s", nn);
	for (int k = 0; k < NCOLUMNS; k++) {
		char *cell = cells[3 + k];
		if (COLUMNS[k].kind == COL_SIZE) {
			/* A fact of the place: the first complete run's own. */
			bool has = false;
			char sz[64] = "";
			for (int i = 0; i < ndocs && !has; i++)
				if (!strcmp(run_series(&docs[i]), ser) &&
					complete(&docs[i]))
					size_px(&docs[i], sz, sizeof sz, &has);
			snprintf(cell, 400, "%s", has ? sz : "-");
			continue;
		}
		Num *vals = malloc(sizeof *vals * ((size_t)ndocs + 1));
		int  nv   = 0;
		for (int i = 0; vals && i < ndocs; i++)
			if (!strcmp(run_series(&docs[i]), ser) &&
				complete(&docs[i])) {
				vals[nv].has = col_num(&docs[i], COLUMNS[k].kind,
									   &vals[nv].v);
				nv++;
			}
		double m = 0, sd = 0;
		int    kn = 0;
		bool   hm = false, hs = false;
		mean_sd(vals, nv, &m, &sd, &kn, &hm, &hs);
		free(vals);
		if (!hm) {
			snprintf(cell, 400, "-");
		} else if (!hs) {
			one_of(cell, 400, COLUMNS[k].fmt, m);
		} else {
			two_of(cell, 400, COLUMNS[k].fmt, m, sd);
		}
	}
}

static void markdown(void)
{
	Str line = { 0 };
	str_adds(&line, "| where | run under | n |");
	for (int k = 0; k < NCOLUMNS; k++)
		str_addf(&line, " %s |", COLUMNS[k].title);
	printf("%s\n", line.p);
	str_free(&line);
	printf("|---|---|---|");
	for (int k = 0; k < NCOLUMNS; k++)
		printf("---|");
	printf("\n");
	for (int s = 0; s < nseries; s++) {
		char cells[3 + NCOLUMNS][400];
		table_row(&series_of[s], cells);
		printf("| ");
		for (int c = 0; c < 3 + NCOLUMNS; c++)
			printf("%s%s", cells[c], c + 1 < 3 + NCOLUMNS ? " | " : "");
		printf(" |\n");
	}
}

/* ---- --csv: a line a run ------------------------------------------------ */

typedef struct {
	char  name[320];
	char  value[400];
	bool  used;
} Col2;

/* One run's cells, as many as it has: one Row is held at a time and
 * emptied for the next (n = 0), its room kept. */
typedef struct {
	Col2 *cols;
	int   n, cap;
} Row;

static void row_put(Row *r, const char *name, const char *value)
{
	for (int i = 0; i < r->n; i++)
		if (!strcmp(r->cols[i].name, name)) {
			snprintf(r->cols[i].value, sizeof r->cols[i].value, "%s",
					 value);
			return;
		}
	bool room;
	GROW(r->cols, r->cap, r->n + 1, room);
	if (!room) {
		fprintf(stderr, "bench-report: no memory for the column %s; its "
						"cell is left empty\n", name);
		return;
	}
	snprintf(r->cols[r->n].name, sizeof r->cols[0].name, "%s", name);
	snprintf(r->cols[r->n].value, sizeof r->cols[0].value, "%s", value);
	r->n++;
}

/* A scalar as a CSV cell, and nothing for null. */
static void scalar_text(const JVal *v, char *out, size_t n)
{
	if (!v || v->kind == JNULL) {
		out[0] = '\0';
		return;
	}
	Str s = { 0 };
	scalar_str(&s, v);
	snprintf(out, n, "%.300s", s.p ? s.p : "");
	str_free(&s);
}

static void flat(const Rec *r, Row *row)
{
	const JVal *run  = json_get(r->doc, "run");
	const JVal *plat = json_get(r->doc, "platform");
	const JVal *mach = json_get(r->doc, "machine");
	char        v[400];
#define PUT(key, val)                                                         \
	do {                                                                      \
		scalar_text(val, v, sizeof v);                                        \
		row_put(row, key, v);                                                 \
	} while (0)
	PUT("id", json_get(run, "id"));
	PUT("series", json_get(run, "series"));
	PUT("started_utc", json_get(run, "started_utc"));
	PUT("status", json_get(run, "status"));
	PUT("host", json_get(mach, "host"));
	PUT("backend", json_get(plat, "backend"));
	PUT("renderer", json_get(plat, "renderer"));
	PUT("gpu", json_get(plat, "gpu"));
	PUT("present_mode", json_get(plat, "present_mode"));
	PUT("area_w_px", json_get(plat, "area_w_px"));
	PUT("area_h_px", json_get(plat, "area_h_px"));
	bool   has = false;
	double d   = area_mp(r, &has);
	if (has)
		num_text(d, v, sizeof v);
	else
		v[0] = '\0';
	row_put(row, "area_mp", v);
	has = false;
	d   = mp_s(r, &has);
	if (has)
		num_text(d, v, sizeof v);
	else
		v[0] = '\0';
	row_put(row, "mp_s", v);
	has = false;
	d   = per_mp(r, "gpu_ms", &has);
	if (has)
		num_text(d, v, sizeof v);
	else
		v[0] = '\0';
	row_put(row, "gpu_ms_per_mp", v);
	has = false;
	d   = per_mp(r, "cpu_ms", &has);
	if (has)
		num_text(d, v, sizeof v);
	else
		v[0] = '\0';
	row_put(row, "cpu_ms_per_mp", v);
	const JVal *opts = json_get(r->doc, "options");
	for (int i = 0; opts && opts->kind == JOBJ && i < opts->n; i++) {
		char key[320];
		snprintf(key, sizeof key, "option.%s", opts->keys[i]);
		PUT(key, opts->items[i]);
	}
	const JVal *metrics = json_get(r->doc, "metrics");
	for (int g = 0; metrics && metrics->kind == JOBJ && g < metrics->n; g++) {
		const JVal *grp = metrics->items[g];
		for (int m = 0; grp && grp->kind == JOBJ && m < grp->n; m++) {
			char        key[320];
			const JVal *mv = grp->items[m];
			snprintf(key, sizeof key, "%s.%s", metrics->keys[g],
					 grp->keys[m]);
			if (mv && mv->kind == JOBJ && json_get(mv, "value")) {
				PUT(key, json_get(mv, "value"));
			} else if (mv && mv->kind == JOBJ) {
				static const char *const PARTS[] = { "min",  "mean",
													 "p50",  "p95",
													 "p99",  "max" };
				for (size_t p = 0; p < 6; p++) {
					const JVal *pv = json_get(mv, PARTS[p]);
					if (pv) {
						char k2[340];
						snprintf(k2, sizeof k2, "%s.%s", key, PARTS[p]);
						PUT(k2, pv);
					}
				}
			}
		}
	}
#undef PUT
}

static void csv_field(const char *s)
{
	const bool need = strpbrk(s, ",\"\n\r") != NULL;
	if (!need) {
		fputs(s, stdout);
		return;
	}
	fputc('"', stdout);
	for (const char *p = s; *p; p++) {
		if (*p == '"')
			fputc('"', stdout);
		fputc(*p, stdout);
	}
	fputc('"', stdout);
}

/* Two passes over the records with one row held at a time: the columns are
 * every name any run has, which the first finds, and the second writes each
 * run under them -- a run's row flattened again rather than every run's
 * kept, which at 720 bytes a cell is most of a gigabyte for a few thousand
 * runs. */
static void write_csv(void)
{
	Row  row = { 0 };
	char (*names)[320] = NULL;
	int  nn = 0, ncap = 0;
	for (int i = 0; i < ndocs; i++) {
		row.n = 0;
		flat(&docs[i], &row);
		for (int k = 0; k < row.n; k++) {
			bool seen = false;
			for (int j = 0; j < nn && !seen; j++)
				seen = !strcmp(names[j], row.cols[k].name);
			if (seen)
				continue;
			bool room;
			GROW(names, ncap, nn + 1, room);
			if (!room) {
				fprintf(stderr, "bench-report: no memory for the column "
								"%s; it is left out\n", row.cols[k].name);
				continue;
			}
			memcpy(names[nn++], row.cols[k].name, sizeof names[0]);
		}
	}
	/* A CSV row ends CRLF (RFC 4180). */
	for (int j = 0; j < nn; j++) {
		csv_field(names[j]);
		if (j + 1 < nn)
			putchar(',');
		else
			fputs("\r\n", stdout);
	}
	for (int i = 0; i < ndocs; i++) {
		row.n = 0;
		flat(&docs[i], &row);
		for (int j = 0; j < nn; j++) {
			const char *val = "";
			for (int k = 0; k < row.n; k++)
				if (!strcmp(row.cols[k].name, names[j]))
					val = row.cols[k].value;
			csv_field(val);
			if (j + 1 < nn)
				putchar(',');
			else
				fputs("\r\n", stdout);
		}
	}
	free(row.cols);
	free(names);
}

/* ---- --compare ---------------------------------------------------------- */

/* The runs of A: a record's own path, or a series or run by id, as their
 * places in docs[] (`*out`, the caller's to free) -- the path's load grows
 * the array, which would leave a pointer taken before it dangling. */
static int pick(const char *key, int **out)
{
	int n = 0;
	/* One more than there are: the load below adds one at most. */
	*out = malloc(sizeof **out * ((size_t)ndocs + 1));
	if (!*out)
		return 0;
	/* A run named is taken as it is; of a series, the runs that ended whole,
	 * as the table and the fit have it. */
	int left = 0;
	for (int i = 0; i < ndocs; i++) {
		if (!strcmp(key, run_id(&docs[i])))
			(*out)[n++] = i;
		else if (!strcmp(key, run_series(&docs[i]))) {
			if (complete(&docs[i]))
				(*out)[n++] = i;
			else
				left++;
		}
	}
	if (left)
		fprintf(stderr, "%s: %d run%s not complete, left out\n", key, left,
				left == 1 ? "" : "s");
	if (n)
		return n;
	if (access(key, R_OK) == 0) {
		const int before = ndocs;
		load_one(key);
		if (ndocs > before)
			(*out)[n++] = before;
	}
	return n;
}

static double mean_of(Rec *const runs[], int n, const char *group,
					  const char *name, const char *part, bool *has)
{
	Num *vals = malloc(sizeof *vals * ((size_t)n + 1));
	for (int i = 0; vals && i < n; i++) {
		bool h  = false;
		vals[i].v   = metric(runs[i], group, name, part, &h);
		vals[i].has = h;
	}
	double m = 0, sd = 0;
	int    k = 0;
	bool   hm = false, hs = false;
	mean_sd(vals, vals ? n : 0, &m, &sd, &k, &hm, &hs);
	free(vals);
	*has = hm;
	return m;
}

static void side(const char *name, Rec *const runs[], int n, Str *out)
{
	char where[400], under[400];
	place(runs[0], where, sizeof where);
	conditions(runs[0], under, sizeof under);
	str_addf(out, "%s: %s, %s (%d run%s)", name, where, under, n,
			 n == 1 ? "" : "s");
}

static void compare(Rec *const ra[], int na, Rec *const rb[], int nb)
{
	Str a = { 0 }, b = { 0 };
	side("A", ra, na, &a);
	side("B", rb, nb, &b);
	printf("%s\n%s\n\n", a.p, b.p);
	str_free(&a);
	str_free(&b);
	printf("| metric | A | B | change |\n");
	printf("|---|---|---|---|\n");
	/* Each metric either side has, in the order first met. */
	static char names[1024][300];
	int         nn = 0;
	for (int d = 0; d < na + nb; d++) {
		Rec        *r  = d < na ? ra[d] : rb[d - na];
		const JVal *ms = json_get(r->doc, "metrics");
		for (int g = 0; ms && ms->kind == JOBJ && g < ms->n; g++) {
			const JVal *grp = ms->items[g];
			for (int m = 0; grp && grp->kind == JOBJ && m < grp->n; m++) {
				const JVal *mv = grp->items[m];
				if (!mv || mv->kind == JNULL)
					continue;
				char key[300];
				snprintf(key, sizeof key, "%s.%s", ms->keys[g],
						 grp->keys[m]);
				bool seen = false;
				for (int e = 0; e < nn && !seen; e++)
					seen = !strcmp(names[e], key);
				if (!seen && nn < 1024)
					snprintf(names[nn++], sizeof names[0], "%s", key);
			}
		}
	}
	for (int e = 0; e < nn; e++) {
		const char *dot   = strrchr(names[e], '.');
		char        group[200];
		snprintf(group, sizeof group, "%.*s", (int)(dot - names[e]),
				 names[e]);
		const char *name  = dot + 1;
		/* A figure kept as a distribution is compared by its mean. */
		const char *part  = NULL;
		for (int d = 0; d < na + nb && !part; d++) {
			Rec        *r  = d < na ? ra[d] : rb[d - na];
			const JVal *mv = json_get(json_get(json_get(r->doc, "metrics"),
											   group),
									  name);
			if (mv && mv->kind == JOBJ && !json_get(mv, "value"))
				part = "mean";
		}
		bool   ha = false, hb = false;
		double ma = mean_of(ra, na, group, name, part, &ha);
		double mb = mean_of(rb, nb, group, name, part, &hb);
		if (!ha && !hb)
			continue;
		char change[64] = "-";
		if (ha && hb && ma)
			snprintf(change, sizeof change, "%+.1f %%",
					 100.0 * (mb - ma) / fabs(ma));
		char aa[64] = "-", bb[64] = "-";
		if (ha)
			snprintf(aa, sizeof aa, "%.4g", ma);
		if (hb)
			snprintf(bb, sizeof bb, "%.4g", mb);
		printf("| %s%s | %s | %s | %s |\n", names[e],
			   part ? " (mean)" : "", aa, bb, change);
	}
}

/* ---- --fit -------------------------------------------------------------- */

/* The least-squares line through points every one of which is known, of
 * two distinct x at least: fit()'s. */
static bool fit_points(const double *px, const double *py, int np, double *a,
					   double *b, double *sea, double *seb, bool *has_se)
{
	double mx = 0, my = 0, sxx = 0, sxy = 0;
	for (int i = 0; i < np; i++) {
		mx += px[i];
		my += py[i];
	}
	mx /= np;
	my /= np;
	for (int i = 0; i < np; i++) {
		sxx += (px[i] - mx) * (px[i] - mx);
		sxy += (px[i] - mx) * (py[i] - my);
	}
	*b = sxy / sxx;
	*a = my - *b * mx;
	*has_se = false;
	if (np < 3)
		return true;
	double ssr = 0;
	for (int i = 0; i < np; i++)
		ssr += (py[i] - (*a + *b * px[i])) * (py[i] - (*a + *b * px[i]));
	const double s2 = ssr / (np - 2);
	*sea            = sqrt(s2 * (1.0 / np + mx * mx / sxx));
	*seb            = sqrt(s2 / sxx);
	*has_se         = true;
	return true;
}

/* A least-squares line y = a + b x: (a, b, se_a, se_b), no errors with
 * fewer than three points; false with fewer than two distinct x. */
static bool fit(double xs[], double ys[], int n, double *a, double *b,
				double *sea, double *seb, bool *has_se)
{
	double *px = malloc(sizeof *px * ((size_t)n + 1));
	double *py = malloc(sizeof *py * ((size_t)n + 1));
	int     np = 0;
	if (!px || !py) {
		free(px);
		free(py);
		return false;
	}
	for (int i = 0; i < n; i++)
		if (!isnan(xs[i]) && !isnan(ys[i])) {
			px[np]  = xs[i];
			py[np++] = ys[i];
		}
	int distinct = 0;
	for (int i = 0; i < np && distinct < 2; i++) {
		bool have = false;
		for (int k = 0; k < i && !have; k++)
			have = fabs(px[k] - px[i]) < 1e-9;
		if (!have)
			distinct++;
	}
	const bool ok = distinct >= 2 && fit_points(px, py, np, a, b, sea, seb,
												 has_se);
	free(px);
	free(py);
	return ok;
}

/* The options a fit does not make its key from. */
static bool fit_apart(const char *key)
{
	static const char *const APART[] = { "width-pt", "height-pt", "mode",
										 "label",    "out",       "notes" };
	for (size_t i = 0; i < sizeof APART / sizeof APART[0]; i++)
		if (!strcmp(APART[i], key))
			return true;
	return false;
}

/* A group's key: the full place and its options, sorted, less the apart. */
static void group_key(const Rec *r, char *out, size_t n)
{
	char place_s[400];
	full_place(r, place_s, sizeof place_s);
	const JVal *opts = json_get(r->doc, "options");
	/* The keys sorted; each "key=value". */
	char  keys[128][80];
	int   nk = 0;
	for (int i = 0; opts && opts->kind == JOBJ && i < opts->n; i++)
		if (!fit_apart(opts->keys[i]) && nk < 128)
			snprintf(keys[nk++], sizeof keys[0], "%s", opts->keys[i]);
	for (int i = 1; i < nk; i++)
		for (int k = i; k > 0 && strcmp(keys[k - 1], keys[k]) > 0; k--) {
			char t[80];
			memcpy(t, keys[k - 1], sizeof t);
			memcpy(keys[k - 1], keys[k], sizeof t);
			memcpy(keys[k], t, sizeof t);
		}
	Str s = { 0 };
	str_adds(&s, place_s);
	str_addc(&s, '|');
	for (int i = 0; i < nk; i++) {
		if (i)
			str_addc(&s, ',');
		str_adds(&s, keys[i]);
		str_addc(&s, '=');
		const JVal *v = json_get(opts, keys[i]);
		Str         kv = { 0 };
		scalar_str(&kv, v);
		str_adds(&s, kv.p ? kv.p : "");
		str_free(&kv);
	}
	snprintf(out, n, "%s", s.p ? s.p : "");
	str_free(&s);
}

static int by_double(const void *a, const void *b)
{
	const double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

static int by_place(const void *a, const void *b)
{
	return strcmp((const char *)a, (const char *)b);
}

static void fits_markdown(void)
{
	/* The complete runs, grouped by the place and its options: each run's
	 * key made once, a group named by its first run. As many groups as
	 * runs at most, and as many points in one. */
	const size_t n_all = (size_t)ndocs + 1;
	char (*key)[1400]  = malloc(sizeof *key * n_all);
	int    *first      = malloc(sizeof *first * n_all);
	double *xs         = malloc(sizeof *xs * n_all);
	double *gy         = malloc(sizeof *gy * n_all);
	double *cy         = malloc(sizeof *cy * n_all);
	double *uniq       = malloc(sizeof *uniq * n_all);
	char (*single)[400] = malloc(sizeof *single * n_all);
	if (!key || !first || !xs || !gy || !cy || !uniq || !single) {
		fprintf(stderr, "bench-report: no memory for the fit of %d "
						"records\n", ndocs);
		goto out;
	}
	int ngroups = 0;
	for (int i = 0; i < ndocs; i++) {
		if (!complete(&docs[i]))
			continue;
		group_key(&docs[i], key[i], sizeof key[0]);
		bool have = false;
		for (int g = 0; g < ngroups && !have; g++)
			have = !strcmp(key[first[g]], key[i]);
		if (!have)
			first[ngroups++] = i;
	}
	printf("| where | run under | sizes MP | GPU fixed ms | GPU ms/MP | "
		   "CPU fixed ms | CPU ms/MP |\n");
	printf("|---|---|---|---|---|---|---|\n");
	int nsing = 0;
	for (int g = 0; g < ngroups; g++) {
		char where[400], under[400];
		full_place(&docs[first[g]], where, sizeof where);
		conditions(&docs[first[g]], under, sizeof under);
		int n = 0;
		for (int i = first[g]; i < ndocs; i++) {
			if (!complete(&docs[i]) || strcmp(key[i], key[first[g]]))
				continue;
			bool hx = false, hg = false, hc = false;
			xs[n] = area_mp(&docs[i], &hx);
			gy[n] = metric(&docs[i], "frame", "gpu_ms", "mean", &hg);
			cy[n] = metric(&docs[i], "frame", "cpu_ms", "mean", &hc);
			if (!hx)
				xs[n] = (double)NAN;
			if (!hg)
				gy[n] = (double)NAN;
			if (!hc)
				cy[n] = (double)NAN;
			if (isnan(xs[n]))
				continue;
			n++;
		}
		/* Distinct areas, to the thousands. */
		int nu = 0;
		for (int i = 0; i < n; i++) {
			const double r3   = round(xs[i] * 1000.0) / 1000.0;
			bool         have = false;
			for (int k = 0; k < nu && !have; k++)
				have = fabs(uniq[k] - r3) < 1e-9;
			if (!have)
				uniq[nu++] = r3;
		}
		if (nu < 2) {
			snprintf(single[nsing++], sizeof single[0], "%.399s", where);
			continue;
		}
		qsort(uniq, (size_t)nu, sizeof uniq[0], by_double);
		double a = 0, b = 0, sea = 0, seb = 0;
		bool   hse = false;
		bool   ok  = fit(xs, gy, n, &a, &b, &sea, &seb, &hse);
		double ca = 0, cb = 0, csea = 0, cseb = 0;
		bool   chse = false;
		bool   cok  = fit(xs, cy, n, &ca, &cb, &csea, &cseb, &chse);
		Str    areas = { 0 };
		for (int i = 0; i < nu; i++) {
			if (i)
				str_adds(&areas, ", ");
			str_addf(&areas, "%.2f", uniq[i]);
		}
		char gc0[40] = "-", gc1[40] = "-", gc2[40] = "-", gc3[40] = "-";
		if (ok) {
			if (hse) {
				snprintf(gc0, sizeof gc0, "%.2f ± %.2f", a, sea);
				snprintf(gc1, sizeof gc1, "%.2f ± %.2f", b, seb);
			} else {
				snprintf(gc0, sizeof gc0, "%.2f", a);
				snprintf(gc1, sizeof gc1, "%.2f", b);
			}
		}
		if (cok) {
			if (chse) {
				snprintf(gc2, sizeof gc2, "%.2f ± %.2f", ca, csea);
				snprintf(gc3, sizeof gc3, "%.2f ± %.2f", cb, cseb);
			} else {
				snprintf(gc2, sizeof gc2, "%.2f", ca);
				snprintf(gc3, sizeof gc3, "%.2f", cb);
			}
		}
		printf("| %s | %s | %s | %s | %s | %s | %s |\n", where, under,
			   areas.p, gc0, gc1, gc2, gc3);
		str_free(&areas);
	}
	/* The places run at one size only, unique, in order, wrapped at 78. */
	qsort(single, (size_t)nsing, sizeof single[0], by_place);
	int ndistinct = 0;
	for (int i = 0; i < nsing; i++)
		if (!i || strcmp(single[i], single[ndistinct - 1]))
			memmove(single[ndistinct++], single[i], sizeof single[0]);
	if (ndistinct) {
		/* A blank line between the table and the note. */
		putchar('\n');
		Str line = { 0 };
		str_adds(&line, "one size, not fitted: ");
		for (int i = 0; i < ndistinct; i++) {
			if (i)
				str_adds(&line, ", ");
			str_adds(&line, single[i]);
		}
		const char *p   = line.p;
		int         col = 0;
		while (*p) {
			const char *sp = strchr(p, ' ');
			size_t      w  = sp ? (size_t)(sp - p) : strlen(p);
			if (col && col + 1 + (int)w > 78) {
				putchar('\n');
				col = 0;
			} else if (col) {
				putchar(' ');
				col++;
			}
			printf("%.*s", (int)w, p);
			col += (int)w;
			p += w;
			if (*p == ' ')
				p++;
		}
		putchar('\n');
		str_free(&line);
	}
out:
	free(key);
	free(first);
	free(xs);
	free(gy);
	free(cy);
	free(uniq);
	free(single);
}

/* ---- the report's own entry --------------------------------------------- */

/* ---- the page ----------------------------------------------------------- */

/*
 * The charts: one frame in the SVG's own units, the tail axis -log10(1 - p)
 * so the last per cent has a width of its own, and a line a run.
 */
#define CW 360
#define CH 214
#define ML 48
#define MR 12
#define MT 12
#define MB 38

static const struct {
	double      x;
	const char *text;
} TAIL_TICKS[] = {
	{ 0.0, "0" },
	{ 0.3010299956639812, "50" },
	{ 1.0, "90" },
	{ 2.0, "99" },
	{ 3.0, "99.9" },
	{ 4.0, "99.99" },
};

static const char *const LIGHT[] = {
	"bg", "surface", "ink", "ink2", "muted", "grid", "axis", "border",
	"c0", "c1",
};
static const char *const LIGHT_V[] = {
	"#f9f9f7", "#fcfcfb", "#0b0b0b", "#52514e", "#6f6d68", "#e1e0d9",
	"#c3c2b7", "rgba(11,11,11,0.10)", "#2a78d6", "#eb6834",
};
static const char *const DARK_V[] = {
	"#0d0d0d", "#1a1a19", "#f0efec", "#c3c2b7", "#9a9890", "#2c2c2a",
	"#4a4a46", "rgba(255,255,255,0.10)", "#3987e5", "#d95926",
};

static void esc_add(Str *s, const char *text)
{
	for (const char *p = text; *p; p++) {
		switch (*p) {
		case '&': str_adds(s, "&amp;"); break;
		case '<': str_adds(s, "&lt;"); break;
		case '>': str_adds(s, "&gt;"); break;
		case '"': str_adds(s, "&quot;"); break;
		case '\'': str_adds(s, "&#x27;"); break;
		default: str_addc(s, *p); break;
		}
	}
}

static void tokens_add(Str *s, const char *const *vals)
{
	for (int i = 0; i < 10; i++) {
		if (i)
			str_addc(s, ' ');
		str_addf(s, "--%s: %s;", LIGHT[i], vals[i]);
	}
}

static void css_add(Str *out)
{
	/* The template's words with the light's tokens and the dark's: %s in
	 * its three places, %% read as one. */
	static const char *const CSS =
		"\n:root { color-scheme: light; %s }\n"
		"@media (prefers-color-scheme: dark) {\n"
		"  :root:not([data-theme=\"light\"]) { color-scheme: dark; %s }\n"
		"}\n"
		":root[data-theme=\"dark\"] { color-scheme: dark; %s }\n"
		"body { margin: 0 auto; padding: 16px; max-width: 1180px;\n"
		"       background: var(--bg); color: var(--ink);\n"
		"       font: 14px/1.45 system-ui, -apple-system, \"Segoe UI\", "
		"sans-serif; }\n"
		"h1 { font-size: 20px; margin: 4px 0 4px; }\n"
		"h2 { font-size: 16px; margin: 32px 0 2px; }\n"
		"h3 { font-size: 14px; margin: 18px 0 8px; color: var(--ink2); }\n"
		"p { margin: 4px 0; }\n"
		".meta, .sub, .none { color: var(--ink2); font-size: 12.5px; }\n"
		".scroll { overflow-x: auto; margin: 12px 0; }\n"
		"table { border-collapse: collapse; font-variant-numeric: "
		"tabular-nums;\n        font-size: 13px; }\n"
		"th, td { padding: 4px 8px; border-bottom: 1px solid var(--border);\n"
		"         text-align: left; vertical-align: top; }\n"
		"th { color: var(--ink2); font-weight: 600; white-space: nowrap; }\n"
		"td.num { text-align: right; white-space: nowrap; }\n"
		"a { color: inherit; }\n"
		".charts { display: grid; gap: 12px;\n"
		"          grid-template-columns: repeat(auto-fill,\n"
		"                                        minmax(min(100%%, 330px), "
		"1fr)); }\n"
		"figure { margin: 0; padding: 8px 10px 6px; background: "
		"var(--surface);\n         border: 1px solid var(--border); "
		"border-radius: 8px; }\n"
		"figcaption { font-weight: 600; }\n"
		".legend { display: flex; flex-wrap: wrap; gap: 4px 14px;\n"
		"          font-size: 12.5px; color: var(--ink2); margin: 2px 0; }\n"
		".sw { display: inline-block; width: 14px; height: 3px; "
		"border-radius: 2px;\n      vertical-align: middle; margin-right: "
		"5px; }\n"
		".sw.c0 { background: var(--c0); } .sw.c1 { background: var(--c1); "
		"}\n"
		"svg { display: block; width: 100%%; height: auto; }\n"
		"svg text { fill: var(--muted); font-size: 10px; font-family: "
		"inherit; }\n"
		"svg .gl { stroke: var(--grid); stroke-width: 1; }\n"
		"svg .ax { stroke: var(--axis); stroke-width: 1; }\n"
		"svg .ref { stroke: var(--ink2); stroke-width: 1; "
		"stroke-dasharray: 4 3; }\n"
		"svg .ln { fill: none; stroke-width: 1.6; stroke-linejoin: round;\n"
		"          stroke-linecap: round; vector-effect: "
		"non-scaling-stroke; }\n"
		"svg .ln.c0 { stroke: var(--c0); } svg .ln.c1 { stroke: var(--c1); "
		"}\n"
		"svg .mk { stroke: var(--surface); stroke-width: 1.5; }\n"
		"svg .mk.c0 { fill: var(--c0); } svg .mk.c1 { fill: var(--c1); }\n"		;
	Str light = { 0 }, dark = { 0 };
	tokens_add(&light, LIGHT_V);
	tokens_add(&dark, DARK_V);
	int which = 0;
	for (const char *p = CSS; *p; p++) {
		if (p[0] == '%' && p[1] == 's') {
			str_adds(out, which == 0 ? light.p : dark.p);
			which++;
			p++;
		} else if (p[0] == '%' && p[1] == '%') {
			str_addc(out, '%');
			p++;
		} else {
			str_addc(out, *p);
		}
	}
	str_free(&light);
	str_free(&dark);
}

/* A figure to draw, or false: missing, not finite, or negative -- the
 * sentinel some writers put in an unread time -- is unknown, and unknown
 * is left out of a line, never drawn as zero. */
static bool known(const JVal *v, double *out)
{
	if (!v || v->kind != JNUM || !isfinite(v->num) || v->num < 0)
		return false;
	*out = v->num;
	return true;
}

typedef struct {
	double      x, y;
	bool        has; /* a break where false */
} Pt;

typedef struct {
	Pt  *p;
	int  n, cap;
} Pts;

static void pts_add(Pts *v, double x, double y, bool has)
{
	if (v->n == v->cap) {
		const int cap = v->cap ? v->cap * 2 : 1024;
		Pt       *p   = realloc(v->p, sizeof(Pt) * (size_t)cap);
		if (!p)
			return;
		v->p   = p;
		v->cap = cap;
	}
	v->p[v->n].x   = x;
	v->p[v->n].y   = y;
	v->p[v->n].has = has;
	v->n++;
}

/* A column of a {columns, rows} table, or false where it has none. */
static bool column(const JVal *table, const char *name, Num **out, int *n)
{
	*out = NULL;
	*n   = 0;
	if (!table || table->kind != JOBJ)
		return false;
	const JVal *cols = json_get(table, "columns");
	const JVal *rows = json_get(table, "rows");
	int         idx  = -1;
	for (int i = 0; cols && cols->kind == JARR && i < cols->n && idx < 0; i++)
		if (cols->items[i]->kind == JSTR &&
			!strcmp(cols->items[i]->str, name))
			idx = i;
	if (idx < 0 || !rows || rows->kind != JARR)
		return false;
	Num *vals = malloc(sizeof(Num) * ((size_t)rows->n + 1));
	if (!vals)
		return false;
	for (int i = 0; i < rows->n; i++) {
		const JVal *row = rows->items[i];
		const JVal *v   = row && row->kind == JARR && idx < row->n
							  ? row->items[idx]
							  : NULL;
		vals[i].has = known(v, &vals[i].v);
	}
	*out = vals;
	*n   = rows->n;
	return true;
}

/* ---- the chart's arithmetic -------------------------------------------- */

static int by_value(const void *a, const void *b)
{
	const double x = ((const Num *)a)->v, y = ((const Num *)b)->v;
	return (x > y) - (x < y);
}

/* Every frame's figure on the tail axis, thinned evenly along it. */
static void tail_frames(const Num *vals, int n, Pts *out)
{
	Num  *s = malloc(sizeof(Num) * ((size_t)n + 1));
	int   ns = 0;
	if (!s)
		return;
	for (int i = 0; i < n; i++)
		if (vals[i].has)
			s[ns++] = vals[i];
	/* Sorted: a run keeps tens of thousands of frames. Every value is
	 * finite (known()), so the order is total. */
	qsort(s, (size_t)ns, sizeof s[0], by_value);
	if (!ns) {
		free(s);
		return;
	}
	const int cap = 300;
	if (ns <= cap) {
		for (int i = 0; i < ns; i++)
			pts_add(out, log10((double)ns / (double)(ns - i)), s[i].v,
					true);
	} else {
		/* Evenly along the axis, each pick once: positions from the top. */
		int last = -1;
		for (int k = 0; k <= cap; k++) {
			const double t = log10((double)ns);
			int i = (int)(ns - (double)ns / pow(10.0, t * k / cap));
			if (i > ns - 1)
				i = ns - 1;
			if (i < 0)
				i = 0;
			if (i == last)
				continue;
			last = i;
			pts_add(out, log10((double)ns / (double)(ns - i)), s[i].v,
					true);
		}
	}
	free(s);
}

/* The most marks tail_summary() puts on a line. */
#define TAIL_MARKS 5

/* A distribution's figures on the tail axis, the mean left out as no
 * quantile; max at its own rank, which n gives. Each mark is named by the
 * key it was read from, so one that is unknown leaves the others' names
 * their own. How many there are. */
static int tail_summary(const JVal *d, Pt marks[TAIL_MARKS],
						const char *names[TAIL_MARKS])
{
	if (!d || d->kind != JOBJ || !json_get(d, "p50"))
		return 0;
	double n = 1;
	const JVal *nv = json_get(d, "n");
	if (nv && nv->kind == JNUM && nv->num)
		n = nv->num;
	struct {
		double      x;
		const char *key;
	} at[] = {
		{ 0.0, "min" },
		{ 0.3010299956639812, "p50" },
		{ 1.3010299956639812, "p95" },
		{ 2.0, "p99" },
		{ log10(n) > 2.0 ? log10(n) : 2.0, "max" },
	};
	_Static_assert(sizeof at / sizeof at[0] <= TAIL_MARKS,
				   "a mark for every figure");
	int got = 0;
	for (size_t i = 0; i < sizeof at / sizeof at[0]; i++) {
		double v = 0;
		if (known(json_get(d, at[i].key), &v)) {
			marks[got].x   = at[i].x;
			marks[got].y   = v;
			marks[got].has = true;
			names[got++]   = at[i].key;
		}
	}
	return got;
}

/* A long line's points cut to `cap`, each bucket's least and greatest kept
 * in their order, so a spike survives; a bucket with nothing known stays a
 * break. */
static void thin(const Pts *in, Pts *out, int cap)
{
	if (in->n <= cap) {
		for (int i = 0; i < in->n; i++)
			pts_add(out, in->p[i].x, in->p[i].y, in->p[i].has);
		return;
	}
	const int buckets = cap / 2;
	for (int b = 0; b < buckets; b++) {
		const int from = (int)((long)in->n * b / buckets);
		const int to   = (int)((long)in->n * (b + 1) / buckets);
		int       lo = -1, hi = -1;
		for (int i = from; i < to; i++) {
			if (!in->p[i].has)
				continue;
			if (lo < 0 || in->p[i].y < in->p[lo].y)
				lo = i;
			if (hi < 0 || in->p[i].y > in->p[hi].y)
				hi = i;
		}
		if (lo < 0) {
			pts_add(out, 0, 0, false);
			continue;
		}
		if (lo <= hi) {
			pts_add(out, in->p[lo].x, in->p[lo].y, true);
			if (hi != lo)
				pts_add(out, in->p[hi].x, in->p[hi].y, true);
		} else {
			pts_add(out, in->p[hi].x, in->p[hi].y, true);
			pts_add(out, in->p[lo].x, in->p[lo].y, true);
		}
	}
}

static double nice_step(double span, int want)
{
	const double raw = span / want;
	const double mag = pow(10, floor(log10(raw)));
	static const int M[] = { 1, 2, 5, 10 };
	for (int i = 0; i < 4; i++)
		if (raw <= M[i] * mag * (1 + 1e-9))
			return M[i] * mag;
	return 10 * mag;
}

/* Ticks from zero past `hi`, at a step of 1, 2 or 5 a decade. */
static int ticks_of(double hi, double *ticks, double *step)
{
	if (hi <= 0)
		hi = 1.0;
	*step  = nice_step(hi, 5);
	int count = (int)ceil(hi / *step - 1e-9);
	if (count < 1)
		count = 1;
	for (int i = 0; i <= count; i++)
		ticks[i] = i * *step;
	return count + 1;
}

static void tick_text(double v, double step, char *out, size_t n)
{
	int places = 0;
	if (step < 1) {
		places = (int)(-floor(log10(step)));
		if (places < 0)
			places = 0;
	}
	snprintf(out, n, "%.*f", places, v);
}

/* ---- one chart ---------------------------------------------------------- */

typedef struct {
	const char *cls;
	const char *tip;
	const Pts  *pts;   /* or NULL */
	const Pt   *marks; /* or NULL: (x, y) and a name each, as triples */
	const char *const *mark_names;
	int         nmarks;
} Line;

/* A chart's lines, a run each, and the slots each draws from, grown as the
 * runs are met: the runs are as many as the records. A grown array moves,
 * so a line is pointed at its slots by chart_lines() once every line is
 * made, and not while they are. */
typedef struct {
	Line        *line;
	Pts         *pts;
	Pt         (*mk)[TAIL_MARKS];
	const char *(*mname)[TAIL_MARKS];
	char       (*tip)[200];
	int          n, cap;
} Chart;

/* A new line's index, its slots empty; -1, said, where memory ran out. */
static int chart_add(Chart *c)
{
	if (c->n == c->cap) {
		const int cap = c->cap ? c->cap * 2 : 16;
		/* Each array to the new size before the count says so: one that
		 * fails leaves the others larger than used, never smaller. */
		void *p = realloc(c->line, sizeof *c->line * (size_t)cap);
		if (p)
			c->line = p;
		void *q = p ? realloc(c->pts, sizeof *c->pts * (size_t)cap) : NULL;
		if (q)
			c->pts = q;
		void *r = q ? realloc(c->mk, sizeof *c->mk * (size_t)cap) : NULL;
		if (r)
			c->mk = r;
		void *s = r ? realloc(c->mname, sizeof *c->mname * (size_t)cap)
					: NULL;
		if (s)
			c->mname = s;
		void *t = s ? realloc(c->tip, sizeof *c->tip * (size_t)cap) : NULL;
		if (!t) {
			fprintf(stderr, "bench-report: no memory for another line; "
							"the runs past %d are not drawn\n", c->n);
			return -1;
		}
		c->tip = t;
		c->cap = cap;
	}
	const int i = c->n++;
	memset(&c->line[i], 0, sizeof c->line[i]);
	memset(&c->pts[i], 0, sizeof c->pts[i]);
	c->tip[i][0] = '\0';
	return i;
}

/* Every line pointed at its own slots: its points where it has any, its
 * marks where it has them. */
static const Line *chart_lines(Chart *c)
{
	for (int i = 0; i < c->n; i++) {
		Line *l       = &c->line[i];
		l->pts        = c->pts[i].n ? &c->pts[i] : NULL;
		l->marks      = l->nmarks ? c->mk[i] : NULL;
		l->mark_names = l->nmarks ? c->mname[i] : NULL;
		l->tip        = c->tip[i];
	}
	return c->line;
}

static void chart_free(Chart *c)
{
	for (int i = 0; i < c->n; i++)
		free(c->pts[i].p);
	free(c->line);
	free(c->pts);
	free(c->mk);
	free(c->mname);
	free(c->tip);
	memset(c, 0, sizeof *c);
}

/* One element of a page, a newline from the one before. */
static void line_add(Str *s, const char *text)
{
	if (s->n)
		str_addc(s, '\n');
	str_adds(s, text);
}

/* A chart: its lines on one pair of axes, or false with nothing known.
 * `refs` are (y, text) lines across the plot. */
static bool chart_svg(const Line *lines, int nlines, const char *xkind,
					  const char *xcaption, const char *ycaption,
					  const double *refs, const char *const *ref_text,
					  int nrefs, Str *out)
{
	double xmax = -1, ymax = -1;
	for (int l = 0; l < nlines; l++) {
		for (int i = 0; lines[l].pts && i < lines[l].pts->n; i++)
			if (lines[l].pts->p[i].has) {
				if (lines[l].pts->p[i].x > xmax)
					xmax = lines[l].pts->p[i].x;
				if (lines[l].pts->p[i].y > ymax)
					ymax = lines[l].pts->p[i].y;
			}
		for (int i = 0; i < lines[l].nmarks; i++) {
			if (lines[l].marks[i].x > xmax)
				xmax = lines[l].marks[i].x;
			if (lines[l].marks[i].y > ymax)
				ymax = lines[l].marks[i].y;
		}
	}
	for (int r = 0; r < nrefs; r++)
		if (refs[r] > ymax)
			ymax = refs[r];
	if (xmax < 0 || ymax < 0)
		return false;

	double x1 = 0;
	double xt_x[8];
	char   xt_t[8][16];
	int    nxt = 0;
	if (!strcmp(xkind, "tail")) {
		x1 = xmax > 1.0 ? xmax : 1.0;
		for (size_t i = 0; i < sizeof TAIL_TICKS / sizeof TAIL_TICKS[0]; i++)
			if (TAIL_TICKS[i].x <= x1 + 1e-9) {
				xt_x[nxt] = TAIL_TICKS[i].x;
				snprintf(xt_t[nxt], sizeof xt_t[0], "%s",
						 TAIL_TICKS[i].text);
				nxt++;
			}
	} else {
		double xs[16], xstep = 1;
		const int nx = ticks_of(xmax, xs, &xstep);
		x1           = xs[nx - 1];
		for (int i = 0; i < nx && nxt < 8; i++) {
			xt_x[nxt] = xs[i];
			tick_text(xs[i], xstep, xt_t[nxt], sizeof xt_t[0]);
			nxt++;
		}
	}
	double ys[16], ystep = 1;
	const int ny = ticks_of(ymax, ys, &ystep);
	const double y1 = ys[ny - 1];
	const int    pw = CW - ML - MR, ph = CH - MT - MB;

	Str v = { 0 };
	{
		Str open = { 0 };
		str_addf(&open, "<svg viewBox=\"0 0 %d %d\" role=\"img\" aria-label=\"",
				 CW, CH);
		esc_add(&open, ycaption);
		str_adds(&open, " against ");
		esc_add(&open, xcaption);
		str_adds(&open, "\">");
		line_add(&v, open.p);
		str_free(&open);
	}
	for (int i = 0; i < ny; i++) {
		Str e = { 0 };
		str_addf(&e,
				 "<line class=\"%s\" x1=\"%d\" x2=\"%d\" y1=\"%.1f\" "
				 "y2=\"%.1f\"/>",
				 ys[i] == 0 ? "ax" : "gl", ML, CW - MR,
				 (double)(MT + ph) - ys[i] / y1 * ph,
				 (double)(MT + ph) - ys[i] / y1 * ph);
		line_add(&v, e.p);
		str_free(&e);
		char t[16];
		tick_text(ys[i], ystep, t, sizeof t);
		e.n = 0;
		str_addf(&e,
				 "<text x=\"%d\" y=\"%.1f\" text-anchor=\"end\" "
				 "dominant-baseline=\"middle\">%s</text>",
				 ML - 5, (double)(MT + ph) - ys[i] / y1 * ph, t);
		line_add(&v, e.p);
		str_free(&e);
	}
	for (int i = 0; i < nxt; i++) {
		Str e = { 0 };
		str_addf(&e,
				 "<line class=\"ax\" x1=\"%.1f\" x2=\"%.1f\" y1=\"%d\" "
				 "y2=\"%d\"/>",
				 (double)ML + xt_x[i] / x1 * pw,
				 (double)ML + xt_x[i] / x1 * pw, MT + ph, MT + ph + 4);
		line_add(&v, e.p);
		e.n = 0;
		str_addf(&e,
				 "<text x=\"%.1f\" y=\"%d\" text-anchor=\"middle\">%s</text>",
				 (double)ML + xt_x[i] / x1 * pw, MT + ph + 15, xt_t[i]);
		line_add(&v, e.p);
		str_free(&e);
	}
	{
		Str e = { 0 };
		str_addf(&e, "<text x=\"%.1f\" y=\"%d\" text-anchor=\"middle\">",
				 (double)ML + pw / 2.0, CH - 4);
		esc_add(&e, xcaption);
		str_adds(&e, "</text>");
		line_add(&v, e.p);
		str_free(&e);
		str_addf(&e,
				 "<text transform=\"translate(11 %.1f) rotate(-90)\" "
				 "text-anchor=\"middle\">",
				 (double)MT + ph / 2.0);
		esc_add(&e, ycaption);
		str_adds(&e, "</text>");
		line_add(&v, e.p);
		str_free(&e);
	}
	for (int r = 0; r < nrefs; r++) {
		const double y = (double)(MT + ph) - refs[r] / y1 * ph;
		Str          e = { 0 };
		str_addf(&e,
				 "<line class=\"ref\" x1=\"%d\" x2=\"%d\" y1=\"%.1f\" "
				 "y2=\"%.1f\"><title>",
				 ML, CW - MR, y, y);
		esc_add(&e, ref_text[r]);
		str_adds(&e, "</title></line>");
		line_add(&v, e.p);
		e.n = 0;
		str_addf(&e, "<text x=\"%d\" y=\"%.1f\" text-anchor=\"end\">",
				 CW - MR - 2, y - 4);
		esc_add(&e, ref_text[r]);
		str_adds(&e, "</text>");
		line_add(&v, e.p);
		str_free(&e);
	}
	for (int l = 0; l < nlines; l++) {
		const Line *ln = &lines[l];
		/* Each run of drawn points is a line; a lone one a circle. */
		if (ln->pts) {
			int i = 0;
			while (i < ln->pts->n) {
				if (!ln->pts->p[i].has) {
					i++;
					continue;
				}
				int j = i;
				while (j < ln->pts->n && ln->pts->p[j].has)
					j++;
				Str e = { 0 };
				if (j - i == 1) {
					str_addf(&e,
							 "<circle class=\"mk %s\" cx=\"%.1f\" "
							 "cy=\"%.1f\" r=\"3\"><title>",
							 ln->cls,
							 (double)ML + ln->pts->p[i].x / x1 * pw,
							 (double)(MT + ph) - ln->pts->p[i].y / y1 * ph);
					esc_add(&e, ln->tip);
					str_adds(&e, "</title></circle>");
				} else {
					str_addf(&e, "<path class=\"ln %s\" d=\"M", ln->cls);
					for (int k = i; k < j; k++)
						str_addf(&e, "%s%.1f %.1f",
								 k == i ? "" : " L",
								 (double)ML + ln->pts->p[k].x / x1 * pw,
								 (double)(MT + ph) -
									 ln->pts->p[k].y / y1 * ph);
					str_adds(&e, "\"><title>");
					esc_add(&e, ln->tip);
					str_adds(&e, "</title></path>");
				}
				line_add(&v, e.p);
				str_free(&e);
				i = j;
			}
		}
		if (ln->nmarks > 1) {
			Str e = { 0 };
			str_addf(&e, "<path class=\"ln %s\" d=\"M", ln->cls);
			for (int k = 0; k < ln->nmarks; k++)
				str_addf(&e, "%s%.1f %.1f", k == 0 ? "" : " L",
						 (double)ML + ln->marks[k].x / x1 * pw,
						 (double)(MT + ph) - ln->marks[k].y / y1 * ph);
			str_adds(&e, "\"><title>");
			esc_add(&e, ln->tip);
			str_adds(&e, "</title></path>");
			line_add(&v, e.p);
			str_free(&e);
		}
		for (int k = 0; k < ln->nmarks; k++) {
			Str e = { 0 };
			str_addf(&e,
					 "<circle class=\"mk %s\" cx=\"%.1f\" cy=\"%.1f\" "
					 "r=\"3.5\"><title>",
					 ln->cls, (double)ML + ln->marks[k].x / x1 * pw,
					 (double)(MT + ph) - ln->marks[k].y / y1 * ph);
			esc_add(&e, ln->tip);
			str_adds(&e, ", ");
			esc_add(&e, ln->mark_names ? ln->mark_names[k] : "");
			str_addf(&e, " %.3g ", ln->marks[k].y);
			esc_add(&e, ycaption);
			str_adds(&e, "</title></circle>");
			line_add(&v, e.p);
			str_free(&e);
		}
	}
	line_add(&v, "</svg>");
	str_adds(out, v.p);
	str_free(&v);
	return true;
}

/* ---- the figures -------------------------------------------------------- */

typedef struct {
	const char *name;
	const char *cls;
	Rec *const *runs;
	int         n;
} Side;

/* A chart with its title, and a legend where there are two sides. */
static void figure_add(Str *out, const char *title, const Str *svg,
					   const Side *sides, int nsides, const char *note)
{
	Str v = { 0 }, e = { 0 };
	line_add(&v, "<figure>");
	str_adds(&e, "<figcaption>");
	esc_add(&e, title);
	str_adds(&e, "</figcaption>");
	line_add(&v, e.p);
	e.n = 0;
	if (nsides > 1) {
		str_adds(&e, "<div class=\"legend\">");
		for (int i = 0; i < nsides; i++) {
			str_addf(&e, "<span><span class=\"sw %s\"></span>", sides[i].cls);
			esc_add(&e, sides[i].name);
			str_adds(&e, "</span>");
		}
		str_adds(&e, "</div>");
		line_add(&v, e.p);
		e.n = 0;
	}
	if (note && *note) {
		str_adds(&e, "<p class=\"sub\">");
		esc_add(&e, note);
		str_adds(&e, "</p>");
		line_add(&v, e.p);
		e.n = 0;
	}
	line_add(&v, svg ? svg->p
					 : "<p class=\"none\">unknown in every run drawn</p>");
	line_add(&v, "</figure>");
	str_free(&e);
	line_add(out, v.p);
	str_free(&v);
}

static void run_name(const char *name, const Rec *r, char *out, size_t n)
{
	const JVal *run  = json_get(r->doc, "run");
	const JVal *rep  = json_get(run, "repeat");
	const JVal *reps = json_get(run, "repeats_n");
	snprintf(out, n, "%s%srun %d of %d, %s", name, *name ? ", " : "",
			 (int)(rep && rep->kind == JNUM ? rep->num : 0) + 1,
			 (int)(reps && reps->kind == JNUM ? reps->num : 0), run_id(r));
}

/* The frame interval's distribution and, where the frames were kept, every
 * frame's own. */
static bool interval_chart(const Side *sides, int nsides, Str *svg)
{
	Chart       c = { 0 };
	bool        every = false, percentiles = false;
	double      refs[8];
	char        ref_text[8][40];
	const char *ref_p[8];
	int         nrefs = 0;
	for (int s = 0; s < nsides; s++)
		for (int i = 0; i < sides[s].n; i++) {
			const Rec *r    = sides[s].runs[i];
			Num       *vals = NULL;
			int        nv   = 0;
			(void)column(json_get(r->doc, "frames"), "interval_ms", &vals,
						 &nv);
			bool any = false;
			for (int k = 0; k < nv && !any; k++)
				any = vals[k].has;
			const int at = chart_add(&c);
			if (at < 0) {
				free(vals);
				continue;
			}
			c.line[at].cls = sides[s].cls;
			run_name(sides[s].name, r, c.tip[at], sizeof c.tip[0]);
			if (any) {
				tail_frames(vals, nv, &c.pts[at]);
				every = true;
			} else {
				const JVal *d = json_get(
					json_get(json_get(r->doc, "metrics"), "frame"),
					"interval_ms");
				c.line[at].nmarks = tail_summary(d, c.mk[at], c.mname[at]);
				if (!c.line[at].nmarks)
					c.n--;
				else
					percentiles = true;
			}
			free(vals);
		}
	for (int s = 0; s < nsides; s++)
		for (int i = 0; i < sides[s].n; i++) {
			const JVal *p = json_get(sides[s].runs[i]->doc, "platform");
			double      hz = 0;
			if (known(json_get(p, "refresh_hz"), &hz) && hz) {
				const double period = round(1000.0 / hz * 100.0) / 100.0;
				bool         have   = false;
				for (int k = 0; k < nrefs && !have; k++)
					have = refs[k] == period;
				if (!have && nrefs < 8) {
					refs[nrefs] = period;
					snprintf(ref_text[nrefs], sizeof ref_text[0],
							 "refresh %.2f ms", period);
					nrefs++;
				}
			}
		}
	/* The refs in order of their y. */
	for (int i = 1; i < nrefs; i++)
		for (int k = i; k > 0 && refs[k - 1] > refs[k]; k--) {
			const double t = refs[k - 1];
			refs[k - 1]     = refs[k];
			refs[k]         = t;
			char tt[40];
			memcpy(tt, ref_text[k - 1], sizeof tt);
			memcpy(ref_text[k - 1], ref_text[k], sizeof tt);
			memcpy(ref_text[k], tt, sizeof tt);
		}
	char note[128];
	if (every && percentiles)
		snprintf(note, sizeof note, "a line a run, from every frame and "
									"the record's percentiles");
	else
		snprintf(note, sizeof note, "a line a run, from %s",
				 every ? "every frame" : "the record's percentiles");
	Str v = { 0 };
	for (int k = 0; k < nrefs; k++)
		ref_p[k] = ref_text[k];
	const bool drawn = chart_svg(chart_lines(&c), c.n, "tail", "percentile",
								 "ms", refs, ref_p, nrefs, &v);
	figure_add(svg, "Frame interval", drawn ? &v : NULL, sides, nsides,
			   note);
	str_free(&v);
	chart_free(&c);
	return drawn;
}

/* Each interval in its order, where the frames were kept. */
static bool frame_time_chart(const Side *sides, int nsides, Str *svg)
{
	Chart c = { 0 };
	for (int s = 0; s < nsides; s++)
		for (int i = 0; i < sides[s].n; i++) {
			const Rec *r    = sides[s].runs[i];
			Num       *vals = NULL;
			int        nv   = 0;
			if (!column(json_get(r->doc, "frames"), "interval_ms", &vals,
						&nv))
				continue;
			bool any = false;
			for (int k = 0; k < nv && !any; k++)
				any = vals[k].has;
			const int at = any ? chart_add(&c) : -1;
			if (at < 0) {
				free(vals);
				continue;
			}
			Pts raw = { 0 };
			for (int k = 0; k < nv; k++)
				pts_add(&raw, (double)(k + 1), vals[k].v, vals[k].has);
			thin(&raw, &c.pts[at], 600);
			free(raw.p);
			c.line[at].cls = sides[s].cls;
			run_name(sides[s].name, r, c.tip[at], sizeof c.tip[0]);
			free(vals);
		}
	if (!c.n) {
		chart_free(&c);
		return false;
	}
	Str        v     = { 0 };
	const bool drawn = chart_svg(chart_lines(&c), c.n, "linear", "frame",
								 "ms", NULL, NULL, 0, &v);
	if (drawn)
		figure_add(svg, "Frame interval, frame by frame", &v, sides, nsides,
				   "a line a run");
	str_free(&v);
	chart_free(&c);
	return drawn;
}

/* The run's own series: the rate and the frame's two costs over time. */
static void series_charts(const Side *sides, int nsides, Str *svg)
{
	static const char *const COLS[] = { "rate_fps", "gpu_ms", "cpu_ms" };
	static const char *const TITLES[] = { "Frame rate", "GPU time a frame",
										  "CPU time a frame" };
	static const char *const UNITS[] = { "fps", "ms", "ms" };
	for (int col = 0; col < 3; col++) {
		Chart c = { 0 };
		for (int s = 0; s < nsides; s++)
			for (int i = 0; i < sides[s].n; i++) {
				const Rec  *r   = sides[s].runs[i];
				const JVal *tab = json_get(r->doc, "series");
				Num        *t = NULL, *v = NULL;
				int         nt = 0, nv2 = 0;
				const int   at = column(tab, "t_s", &t, &nt) &&
									   column(tab, COLS[col], &v, &nv2)
								   ? chart_add(&c)
								   : -1;
				if (at >= 0) {
					const int n = nt < nv2 ? nt : nv2;
					for (int k = 0; k < n; k++)
						pts_add(&c.pts[at], t[k].v, v[k].v,
								t[k].has && v[k].has);
					c.line[at].cls = sides[s].cls;
					run_name(sides[s].name, r, c.tip[at], sizeof c.tip[0]);
				}
				free(t);
				free(v);
			}
		Str v = { 0 };
		if (chart_svg(chart_lines(&c), c.n, "linear", "time, s", UNITS[col],
					  NULL, NULL, 0, &v))
			figure_add(svg, TITLES[col], &v, sides, nsides,
					   "a point an interval, a line a run");
		str_free(&v);
		chart_free(&c);
	}
}

/* The library's per-frame phases: a `library_frames` column each, or the
 * record's distribution of it where the rows were not kept. */
static bool phase_charts(const Side *sides, int nsides, Str *svg)
{
	static const char *const PHASES[][2] = {
		{ "pace", "Pace" },       { "acquire", "Acquire" },
		{ "present", "Present" }, { "draw", "Draw" },
		{ "gpu", "GPU" },
	};
	bool drawn = false;
	for (int p = 0; p < 5; p++) {
		Chart c = { 0 };
		for (int s = 0; s < nsides; s++)
			for (int i = 0; i < sides[s].n; i++) {
				const Rec *r = sides[s].runs[i];
				char       key[64];
				snprintf(key, sizeof key, "%s_ms", PHASES[p][0]);
				Num *vals = NULL;
				int  nv   = 0;
				bool any  = false;
				if (column(json_get(r->doc, "library_frames"), key, &vals,
						   &nv))
					for (int k = 0; k < nv && !any; k++)
						any = vals[k].has;
				const int at = chart_add(&c);
				if (at < 0) {
					free(vals);
					continue;
				}
				c.line[at].cls = sides[s].cls;
				run_name(sides[s].name, r, c.tip[at], sizeof c.tip[0]);
				if (any) {
					tail_frames(vals, nv, &c.pts[at]);
				} else {
					char mkey[80];
					snprintf(mkey, sizeof mkey, "frame_%s_ms",
							 PHASES[p][0]);
					const JVal *d = json_get(json_get(r->doc, "metrics"),
											 "library");
					c.line[at].nmarks = tail_summary(json_get(d, mkey),
													 c.mk[at], c.mname[at]);
					if (!c.line[at].nmarks)
						c.n--;
				}
				free(vals);
			}
		Str        v  = { 0 };
		const bool ok = chart_svg(chart_lines(&c), c.n, "tail",
								  "percentile", "ms", NULL, NULL, 0, &v);
		drawn         = drawn || ok;
		figure_add(svg, PHASES[p][1], ok ? &v : NULL, sides, nsides, "");
		str_free(&v);
		chart_free(&c);
	}
	return drawn;
}

/* Every chart the runs can draw, as HTML. */
static void charts_add(Str *body, const Side *sides, int nsides)
{
	Str block = { 0 }, f = { 0 };
	line_add(&block, "<div class=\"charts\">");
	interval_chart(sides, nsides, &f);
	if (f.n)
		line_add(&block, f.p);
	f.n = 0;
	f.p[0] = '\0';
	if (frame_time_chart(sides, nsides, &f))
		line_add(&block, f.p);
	f.n = 0;
	if (f.p)
		f.p[0] = '\0';
	series_charts(sides, nsides, &block);
	line_add(&block, "</div>");
	line_add(body, block.p);
	str_free(&f);
	str_free(&block);
	line_add(body, "<h3>The library's frame, by phase</h3>");
	Str phases = { 0 };
	if (phase_charts(sides, nsides, &phases)) {
		Str ph = { 0 };
		line_add(&ph, "<div class=\"charts\">");
		if (phases.n)
			line_add(&ph, phases.p);
		line_add(&ph, "</div>");
		line_add(body, ph.p);
		str_free(&ph);
	} else {
		line_add(body, "<p class=\"none\">not in these records</p>");
	}
	str_free(&phases);
}

/* ---- the page ----------------------------------------------------------- */

static void page_add(const char *title, const Str *body)
{
	Str v = { 0 };
	str_adds(&v, "<!doctype html>\n<html lang=\"en\">\n<head>\n"
				 "<meta charset=\"utf-8\">\n"
				 "<meta name=\"viewport\" content=\"width=device-width, "
				 "initial-scale=1\">\n<title>");
	esc_add(&v, title);
	str_adds(&v, "</title>\n<style>");
	css_add(&v);
	str_adds(&v, "</style>\n</head>\n<body>\n");
	str_adds(&v, body->p ? body->p : "");
	str_adds(&v, "\n</body>\n</html>\n");
	fputs(v.p ? v.p : "", stdout);
	str_free(&v);
}

/* A table: `rows` are (anchor or NULL, cells); the first `first_text`
 * columns are words and the rest figures. */
static void html_table_add(Str *out, const char *const *head, int nhead,
						   const char *const *anchors, char *cells,
						   int cell_stride, int nrows, int ncells,
						   int first_text)
{
	Str t = { 0 }, e = { 0 };
	str_adds(&e, "<div class=\"scroll\"><table>");
	line_add(&t, e.p);
	e.n = 0;
	str_adds(&e, "<thead><tr>");
	for (int i = 0; i < nhead; i++) {
		str_adds(&e, "<th>");
		esc_add(&e, head[i]);
		str_adds(&e, "</th>");
	}
	str_adds(&e, "</tr></thead>");
	line_add(&t, e.p);
	e.n    = 0;
	e.p[0] = '\0';
	line_add(&t, "<tbody>");
	for (int r = 0; r < nrows; r++) {
		str_adds(&e, "<tr>");
		for (int c = 0; c < ncells; c++) {
			Str text = { 0 };
			esc_add(&text, cells + ((size_t)r * (size_t)cell_stride +
									(size_t)c) * 400);
			if (c == 0 && anchors && anchors[r]) {
				str_addf(&e, "<td><a href=\"#%s\">%s</a></td>", anchors[r],
						 text.p);
			} else if (c < first_text) {
				str_addf(&e, "<td>%s</td>", text.p);
			} else {
				str_addf(&e, "<td class=\"num\">%s</td>", text.p);
			}
			str_free(&text);
		}
		str_adds(&e, "</tr>");
		line_add(&t, e.p);
		e.n = 0;
	}
	line_add(&t, "</tbody></table></div>");
	str_free(&e);
	line_add(out, t.p);
	str_free(&t);
}

static void span_of(const Rec *runs, int n, char *out, size_t on)
{
	if (!n) {
		out[0] = '\0';
		return;
	}
	/* The records are in the order they began. */
	const char *a = "", *b = "";
	str_at(json_get(runs[0].doc, "run"), "started_utc", &a);
	str_at(json_get(runs[n - 1].doc, "run"), "started_utc", &b);
	if (!strcmp(a, b))
		snprintf(out, on, "%s", a);
	else
		snprintf(out, on, "%s to %s", a, b);
}

static void invalid_reasons(const Rec *r, Str *out)
{
	const JVal *why = json_get(json_get(r->doc, "run"), "invalid_reasons");
	if (!why || why->kind != JARR || !why->n) {
		str_adds(out, "-");
		return;
	}
	for (int i = 0; i < why->n; i++) {
		if (i)
			str_adds(out, "; ");
		if (why->items[i]->kind == JSTR)
			str_adds(out, why->items[i]->str);
	}
}

static void html_report(Rec *const mine[], int n, Rec *const ra[], int na,
						Rec *const rb[], int nb, bool comparison)
{
	(void)mine;
	(void)n;
	Str body = { 0 };
	if (comparison) {
		line_add(&body, "<h1>fenestal-bench, A against B</h1>");
		{
			Str a = { 0 }, b = { 0 }, e = { 0 };
			side("A", ra, na, &a);
			side("B", rb, nb, &b);
			str_adds(&e, "<p class=\"meta\"><span class=\"sw c0\">"
						 "</span>");
			esc_add(&e, a.p);
			str_adds(&e, "</p>");
			line_add(&body, e.p);
			e.n     = 0;
			e.p[0]  = '\0';
			str_adds(&e, "<p class=\"meta\"><span class=\"sw c1\">"
						 "</span>");
			esc_add(&e, b.p);
			str_adds(&e, "</p>");
			line_add(&body, e.p);
			str_free(&e);
			str_free(&a);
			str_free(&b);
		}
		Side sides[2]   = { { "A", "c0", ra, na }, { "B", "c1", rb, nb } };
		static char cells[1024][4][400];
		int         nrows = 0;
		{
			static char names[1024][300];
			int         nn = 0;
			for (int d = 0; d < na + nb; d++) {
				Rec        *r  = d < na ? ra[d] : rb[d - na];
				const JVal *ms = json_get(r->doc, "metrics");
				for (int g = 0; ms && ms->kind == JOBJ && g < ms->n; g++) {
					const JVal *grp = ms->items[g];
					for (int m = 0; grp && grp->kind == JOBJ && m < grp->n;
						 m++) {
						const JVal *mv = grp->items[m];
						if (!mv || mv->kind == JNULL)
							continue;
						char key[300];
						snprintf(key, sizeof key, "%s.%s", ms->keys[g],
								 grp->keys[m]);
						bool seen = false;
						for (int e = 0; e < nn && !seen; e++)
							seen = !strcmp(names[e], key);
						if (!seen && nn < 1024)
							snprintf(names[nn++], sizeof names[0], "%s",
									 key);
					}
				}
			}
			for (int e = 0; e < nn && nrows < 1024; e++) {
				const char *dot = strrchr(names[e], '.');
				char        group[200];
				snprintf(group, sizeof group, "%.*s",
						 (int)(dot - names[e]), names[e]);
				const char *name = dot + 1;
				const char *part = NULL;
				for (int d = 0; d < na + nb && !part; d++) {
					Rec        *r  = d < na ? ra[d] : rb[d - na];
					const JVal *mv = json_get(
						json_get(json_get(r->doc, "metrics"), group), name);
					if (mv && mv->kind == JOBJ && !json_get(mv, "value"))
						part = "mean";
				}
				bool   ha = false, hb = false;
				double ma = mean_of(ra, na, group, name, part, &ha);
				double mb = mean_of(rb, nb, group, name, part, &hb);
				if (!ha && !hb)
					continue;
				char change[64] = "-";
				if (ha && hb && ma)
					snprintf(change, sizeof change, "%+.1f %%",
							 100.0 * (mb - ma) / fabs(ma));
				snprintf(cells[nrows][0], 400, "%.380s%s", names[e],
						 part ? " (mean)" : "");
				if (ha)
					snprintf(cells[nrows][1], 400, "%.4g", ma);
				else
					snprintf(cells[nrows][1], 400, "-");
				if (hb)
					snprintf(cells[nrows][2], 400, "%.4g", mb);
				else
					snprintf(cells[nrows][2], 400, "-");
				snprintf(cells[nrows][3], 400, "%s", change);
				nrows++;
			}
		}
		static const char *const head[] = { "metric", "A", "B", "change" };
		html_table_add(&body, head, 4, NULL, &cells[0][0][0], 4, nrows, 4,
					   1);
		charts_add(&body, sides, 2);
		page_add("fenestal-bench comparison", &body);
		str_free(&body);
		return;
	}
	/* The report: the table, then a section with charts a series. A
	 * series' row is 400 bytes a cell, as many rows as there are series. */
	group_series();
	const size_t rows_n = (size_t)nseries + 1;
	char (*rows_cells)[3 + 20][400] = calloc(rows_n, sizeof *rows_cells);
	char (*anchors)[40]             = calloc(rows_n, sizeof *anchors);
	const char **anchor_p           = calloc(rows_n, sizeof *anchor_p);
	Rec **good = malloc(sizeof *good * ((size_t)ndocs + 1));
	if (!rows_cells || !anchors || !anchor_p || !good) {
		fprintf(stderr, "bench-report: no memory for the page of %d "
						"series\n", nseries);
		free(rows_cells);
		free(anchors);
		free(anchor_p);
		free(good);
		str_free(&body);
		return;
	}
	for (int s = 0; s < nseries; s++) {
		table_row(&series_of[s], rows_cells[s]);
		snprintf(anchors[s], sizeof anchors[0], "s-%s",
				 run_series(&docs[series_of[s].first]));
		anchor_p[s] = anchors[s];
	}
	char span[200];
	span_of(docs, ndocs, span, sizeof span);
	line_add(&body, "<h1>fenestal-bench</h1>");
	{
		Str e = { 0 };
		str_adds(&e, "<p class=\"meta\">");
		str_addf(&e, "%d record%s in %d series, started ", ndocs,
				 ndocs == 1 ? "" : "s", nseries);
		esc_add(&e, span);
		str_adds(&e, ". A row is a series: the mean of its complete runs, ± "
					 "their standard deviation; one run is an "
					 "indication.</p>");
		line_add(&body, e.p);
		str_free(&e);
	}
	char head[3 + NCOLUMNS][400];
	snprintf(head[0], sizeof head[0], "where");
	snprintf(head[1], sizeof head[1], "run under");
	snprintf(head[2], sizeof head[2], "n");
	for (int k = 0; k < NCOLUMNS; k++)
		snprintf(head[3 + k], sizeof head[0], "%s", COLUMNS[k].title);
	const char *heads[3 + NCOLUMNS];
	for (int k = 0; k < 3 + NCOLUMNS; k++)
		heads[k] = head[k];
	html_table_add(&body, heads, 3 + NCOLUMNS, anchor_p,
				   &rows_cells[0][0][0], 3 + 20, nseries, 3 + NCOLUMNS, 4);
	for (int s = 0; s < nseries; s++) {
		const char *ser = run_series(&docs[series_of[s].first]);
		int         ng = 0;
		{
			Str e = { 0 };
			str_addf(&e, "<section id=\"s-%s\">", ser);
			line_add(&body, e.p);
			e.n    = 0;
			e.p[0] = '\0';
			str_adds(&e, "<h2>");
			esc_add(&e, rows_cells[s][0]);
			str_adds(&e, "</h2>");
			line_add(&body, e.p);
			e.n    = 0;
			e.p[0] = '\0';
			str_adds(&e, "<p class=\"sub\">");
			esc_add(&e, rows_cells[s][1]);
			str_adds(&e, "; n ");
			esc_add(&e, rows_cells[s][2]);
			str_adds(&e, "; series ");
			esc_add(&e, ser);
			str_adds(&e, "</p>");
			line_add(&body, e.p);
			str_free(&e);
		}
		for (int i = 0; i < ndocs; i++) {
			if (strcmp(run_series(&docs[i]), ser))
				continue;
			if (complete(&docs[i])) {
				good[ng++] = &docs[i];
				continue;
			}
			char rn[300];
			run_name("", &docs[i], rn, sizeof rn);
			Str why = { 0 }, e = { 0 };
			invalid_reasons(&docs[i], &why);
			const char *st = "";
			str_at(json_get(docs[i].doc, "run"), "status", &st);
			str_adds(&e, "<p class=\"sub\">");
			esc_add(&e, rn);
			str_adds(&e, ", ");
			esc_add(&e, st);
			str_adds(&e, ", left out: ");
			esc_add(&e, why.p);
			str_adds(&e, "</p>");
			line_add(&body, e.p);
			str_free(&e);
			str_free(&why);
		}
		if (ng) {
			Side one[1] = { { "", "c0", good, ng } };
			charts_add(&body, one, 1);
		} else {
			line_add(&body,
					 "<p class=\"none\">no complete run to draw</p>");
		}
		line_add(&body, "</section>");
	}
	page_add("fenestal-bench", &body);
	str_free(&body);
	free(rows_cells);
	free(anchors);
	free(anchor_p);
	free(good);
}

int main(int argc, char **argv)
{
	/* The paths are argv's own words, fewer than argc. */
	char **paths  = malloc(sizeof *paths * (size_t)argc);
	int    npaths = 0;
	bool   csv = false, html = false, fitting = false;
	if (!paths) {
		fprintf(stderr, "bench-report: no memory\n");
		return 2;
	}
	const char *cmp[2] = { NULL, NULL };
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--csv"))
			csv = true;
		else if (!strcmp(argv[i], "--html"))
			html = true;
		else if (!strcmp(argv[i], "--fit"))
			fitting = true;
		else if (!strcmp(argv[i], "--compare")) {
			if (i + 2 >= argc) {
				fprintf(stderr, "bench-report: --compare takes two\n");
				return 2;
			}
			cmp[0] = argv[++i];
			cmp[1] = argv[++i];
		} else if (argv[i][0] == '-' && argv[i][1]) {
			fprintf(stderr, "bench-report: unknown option %s\n", argv[i]);
			return 2;
		} else
			paths[npaths++] = argv[i];
	}
	if (csv && cmp[0]) {
		fprintf(stderr,
				"bench-report: --csv and --compare do not combine: --csv is "
				"a line a run, and --compare one table of two\n");
		return 2;
	}
	char self[1024], schema_path[1300], err[512] = "";
	const ssize_t sl = readlink("/proc/self/exe", self, sizeof self - 1);
	if (sl <= 0) {
		fprintf(stderr, "bench-report: cannot find this program's "
						"directory\n");
		return 2;
	}
	self[sl]    = '\0';
	char *slash = strrchr(self, '/');
	if (!slash) {
		fprintf(stderr, "bench-report: cannot find this program's "
						"directory\n");
		return 2;
	}
	*slash = '\0';
	snprintf(schema_path, sizeof schema_path,
			 "%.900s" TREE_UP "/tools/bench/schema.json", self);
	g_schema = benchcheck_load(schema_path, err, sizeof err);
	if (!g_schema) {
		fprintf(stderr, "bench-report: %s\n", err);
		return 2;
	}
	load_paths(paths, npaths);
	if (cmp[0]) {
		/* Both picked before either is taken as pointers: the second's
		 * load may move the records. */
		int      *ia = NULL, *ib = NULL;
		const int na = pick(cmp[0], &ia);
		const int nb = pick(cmp[1], &ib);
		Rec     **ra = malloc(sizeof *ra * ((size_t)na + 1));
		Rec     **rb = malloc(sizeof *rb * ((size_t)nb + 1));
		for (int k = 0; ra && k < na; k++)
			ra[k] = &docs[ia[k]];
		for (int k = 0; rb && k < nb; k++)
			rb[k] = &docs[ib[k]];
		free(ia);
		free(ib);
		if (!ra || !rb) {
			fprintf(stderr, "bench-report: no memory\n");
			return 2;
		}
		if (!na || !nb) {
			fprintf(stderr, "no record or series '%s'\n",
					na ? cmp[1] : cmp[0]);
			benchcheck_free(g_schema);
			return 1;
		}
		if (html) {
			html_report(NULL, 0, ra, na, rb, nb, true);
			benchcheck_free(g_schema);
			return 0;
		}
		compare(ra, na, rb, nb);
		benchcheck_free(g_schema);
		return 0;
	}
	if (!ndocs) {
		fprintf(stderr, "no records\n");
		benchcheck_free(g_schema);
		return 1;
	}
	group_series();
	if (fitting) {
		fits_markdown();
		benchcheck_free(g_schema);
		return 0;
	}
	if (csv) {
		write_csv();
		benchcheck_free(g_schema);
		return 0;
	}
	if (html) {
		html_report(NULL, 0, NULL, 0, NULL, 0, false);
		benchcheck_free(g_schema);
		return 0;
	}
	markdown();
	benchcheck_free(g_schema);
	return 0;
}
