/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * What was last run where, and how long ago: the ledger, read back. Each
 * instrument writes a line a run (ledger.c), and this is the table those
 * lines make: a block for each environment and device, and under it the
 * latest run of each kind, the commit it ran at and how many commits the
 * tree has moved since. A row nobody has run is printed as `never`, which
 * is the point of the table.
 *
 *     status                 # everything
 *     status native          # environments with that in
 *     status --stale 5       # only what is that far behind
 *
 * Reads only. The lines are one JSON object each (tools/drive/ledger.c
 * says what is in one), written to $XDG_STATE_HOME/fenestal/ledger.jsonl
 * unless FNL_DRIVE_LEDGER names another file.
 */
#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "env.h"
#include "mcp_client.h"
#include "tree.h"

#define MAX_OWED 64
#define MAX_BLOCK 256
#define MAX_FILTER 32

/* The suffix an environment's `@machine:<suffix>` name may carry that is a
 * kernel driver and not a GPU: a KMS round's, which the ledger keeps in
 * `driver`. */
static const char *const GPU_DRIVERS[] = { "nouveau", "nvidia" };
/* The environments pace_sweep.c has a column for: a sweep round is owed
 * there. */
static const char *const PACED[] = {
	"win64-vulkan-native", "win64-d3d12-native", "macos-metal-native",
	"macos-vulkan-native", "x11-vulkan-bare",  "wayland-vulkan-bare",
	"kms-vulkan-bare",
};
/* The instruments the round's own row is satisfied by: a round through the
 * port is the same round as the stress harness's. */
static const char *const ROUNDS[] = { "stress", "round" };

/* ---- the line ------------------------------------------------------------ */

/* One ledger line, as much of it as the table reads. */
typedef struct {
	char when[32];
	char commit[48];
	char instrument[48];
	char env[256];
	char variant[80];
	bool has_layer, layer;
	bool has_dirty, dirty;
	char skipped[600];
	bool has_skip;
	int  checks, failed;
	char fails[12][200];
	int  nfails;
	char device[128];
	char driver[64];
	char asked[64]; /* the device a sweep's column named */
	char output[64];
	bool has_late, late_latch;
	bool has_vsync, vsync;
	char bstatus[64];
	bool has_bstatus;
	bool border_failed; /* a pace line whose border row broke */
	double rate, p99;
	bool has_rate, has_p99;
	bool has_cells;
	struct {
		char   key[24];
		double fps;
		double cpu;
	} cells[34]; /* pace_sweep.c's most rates, the drawing and the border */
	int ncells;
} Line;

/* A JSON key copy: the string unescaped as far as a name or a reason
 * holds. */
static bool jstr(const char **p, char *out, size_t n)
{
	const char *s = *p;
	if (*s != '"')
		return false;
	s++;
	size_t o = 0;
	while (*s && *s != '"') {
		char c = *s++;
		if (c == '\\') {
			switch (*s) {
			case 'n': c = '\n'; s++; break;
			case 't': c = '\t'; s++; break;
			case 'r': c = '\r'; s++; break;
			case 'b': c = '\b'; s++; break;
			case 'f': c = '\f'; s++; break;
			case '"': c = '"'; s++; break;
			case '\\': c = '\\'; s++; break;
			case '/': c = '/'; s++; break;
			case 'u': {
				if (!s[1] || !s[2] || !s[3] || !s[4])
					return false;
				char hex[5] = { s[1], s[2], s[3], s[4], 0 };
				const unsigned v = (unsigned)strtoul(hex, NULL, 16);
				s += 5;
				if (v < 0x80) {
					c = (char)v;
					break;
				}
				if (v < 0x800) {
					if (o + 2 < n) {
						out[o++] = (char)(0xC0 | (v >> 6));
						out[o++] = (char)(0x80 | (v & 0x3F));
					}
				} else if (o + 3 < n) {
					out[o++] = (char)(0xE0 | (v >> 12));
					out[o++] = (char)(0x80 | ((v >> 6) & 0x3F));
					out[o++] = (char)(0x80 | (v & 0x3F));
				}
				continue;
			}
			default: return false;
			}
		}
		if (o + 1 < n)
			out[o++] = c;
	}
	if (*s != '"')
		return false;
	out[o] = '\0';
	*p     = s + 1;
	return true;
}

/* A value this table has no use for, stepped over: a string, a number, a
 * literal, or an array or object of them. */
static bool jskip(const char **p)
{
	const char *s = *p;
	if (*s == '"') {
		char        nothing[8];
		const char *q = s;
		if (!jstr(&q, nothing, sizeof nothing))
			return false;
		*p = q;
		return true;
	}
	if (*s == '[' || *s == '{') {
		const char open = *s, close = open == '[' ? ']' : '}';
		s++;
		for (;;) {
			while (*s == ' ' || *s == '\t' || *s == '\n' ||
				   *s == '\r')
				s++;
			if (*s == close) {
				*p = s + 1;
				return true;
			}
			if (!jskip(&s))
				return false;
			if (open == '{') {
				while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
					s++;
				if (*s++ != ':')
					return false;
				while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
					s++;
				if (!jskip(&s))
					return false;
			}
			while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
				s++;
			if (*s == ',')
				s++;
			else if (*s != close)
				return false;
		}
	}
	while (*s && *s != ',' && *s != '}' && *s != ']' &&
		   *s != ' ' && *s != '\t')
		s++;
	if (s == *p)
		return false;
	*p = s;
	return true;
}

static bool jnum(const char **p, double *v)
{
	const char *s = *p;
	char        buf[64];
	size_t      o = 0;
	while (*s && o + 1 < sizeof buf &&
		   (isdigit((unsigned char)*s) || *s == '-' || *s == '+' || *s == '.' ||
			*s == 'e' || *s == 'E'))
		buf[o++] = *s++;
	buf[o] = '\0';
	if (!o)
		return false;
	char *end = NULL;
	*v        = strtod(buf, &end);
	if (end == buf)
		return false;
	*p = s;
	return true;
}

static bool jbool(const char **p, bool *v)
{
	if (!strncmp(*p, "true", 4)) {
		*v  = true;
		*p += 4;
		return true;
	}
	if (!strncmp(*p, "false", 5)) {
		*v  = false;
		*p += 5;
		return true;
	}
	return false;
}

/* A reason read into the lines said under the row, after `lead`. */
static bool jreason(const char **p, Line *l, const char *lead)
{
	char one[200];
	if (!jstr(p, one, sizeof one))
		return false;
	if (l->nfails < 12)
		snprintf(l->fails[l->nfails++], sizeof l->fails[0], "%s%.180s", lead,
				 one);
	return true;
}

/* The `cells` object: each key's [fps, cpu], a figure not known null. */
static bool jcells(const char **p, Line *l)
{
	const char *s = *p;
	if (*s != '{')
		return false;
	s++;
	for (;;) {
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '}') {
			*p = s + 1;
			return true;
		}
		char key[24];
		if (!jstr(&s, key, sizeof key))
			return false;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s != ':')
			return false;
		s++;
		while (*s == ' ' || *s == '\t')
			s++;
		double v[2] = { 0, 0 };
		int    nv   = 0;
		if (*s == '[') {
			s++;
			for (;;) {
				while (*s == ' ')
					s++;
				if (*s == ']') {
					s++;
					break;
				}
				double *to = &v[nv < 2 ? nv : 1];
				if (!strncmp(s, "null", 4)) {
					*to = -1;
					s  += 4;
				} else if (!jnum(&s, to)) {
					return false;
				}
				nv++;
				while (*s == ' ')
					s++;
				if (*s == ',')
					s++;
			}
		} else if (!jskip(&s)) {
			return false;
		}
		if (l->ncells < (int)(sizeof l->cells / sizeof l->cells[0])) {
			snprintf(l->cells[l->ncells].key, sizeof l->cells[0].key,
					 "%s", key);
			l->cells[l->ncells].fps = v[0];
			l->cells[l->ncells].cpu = v[1];
			l->ncells++;
		}
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == ',') {
			s++;
			continue;
		}
		if (*s == '}') {
			*p = s + 1;
			return true;
		}
		return false;
	}
}

/* One line, parsed: false for a line a killed run left half written. */
static bool parse(const char *text, Line *l)
{
	memset(l, 0, sizeof *l);
	const char *s = text;
	while (*s == ' ' || *s == '\t')
		s++;
	if (*s != '{')
		return false;
	s++;
	for (;;) {
		while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
			s++;
		if (*s == '}') {
			s++;
			return true;
		}
		char key[48];
		if (!jstr(&s, key, sizeof key))
			return false;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s != ':')
			return false;
		s++;
		while (*s == ' ' || *s == '\t')
			s++;
		if (!strcmp(key, "when"))
			(void)jstr(&s, l->when, sizeof l->when);
		else if (!strcmp(key, "commit"))
			(void)jstr(&s, l->commit, sizeof l->commit);
		else if (!strcmp(key, "instrument"))
			(void)jstr(&s, l->instrument, sizeof l->instrument);
		else if (!strcmp(key, "env"))
			(void)jstr(&s, l->env, sizeof l->env);
		else if (!strcmp(key, "variant"))
			(void)jstr(&s, l->variant, sizeof l->variant);
		else if (!strcmp(key, "layer")) {
			l->has_layer = jbool(&s, &l->layer);
		} else if (!strcmp(key, "dirty")) {
			l->has_dirty = jbool(&s, &l->dirty);
		} else if (!strcmp(key, "skipped")) {
			l->has_skip = jstr(&s, l->skipped, sizeof l->skipped);
		} else if (!strcmp(key, "checks")) {
			double v = 0;
			if (jnum(&s, &v))
				l->checks = (int)v;
		} else if (!strcmp(key, "failed")) {
			double v = 0;
			if (jnum(&s, &v))
				l->failed = (int)v;
		} else if (!strcmp(key, "fails")) {
			const char *q = s;
			if (*q != '[')
				return false;
			q++;
			for (;;) {
				while (*q == ' ' || *q == '\t')
					q++;
				if (*q == ']') {
					q++;
					break;
				}
				char one[200];
				if (!jstr(&q, one, sizeof one))
					return false;
				if (l->nfails < 12)
					snprintf(l->fails[l->nfails++], sizeof l->fails[0],
							 "%s", one);
				while (*q == ' ')
					q++;
				if (*q == ',')
					q++;
			}
			s = q;
		} else if (!strcmp(key, "device"))
			(void)jstr(&s, l->device, sizeof l->device);
		else if (!strcmp(key, "driver"))
			(void)jstr(&s, l->driver, sizeof l->driver);
		else if (!strcmp(key, "asked"))
			(void)jstr(&s, l->asked, sizeof l->asked);
		else if (!strcmp(key, "output"))
			(void)jstr(&s, l->output, sizeof l->output);
		else if (!strcmp(key, "late_latch")) {
			l->has_late = jbool(&s, &l->late_latch);
		} else if (!strcmp(key, "vsync")) {
			l->has_vsync = jbool(&s, &l->vsync);
		} else if (!strcmp(key, "status"))
			l->has_bstatus = jstr(&s, l->bstatus, sizeof l->bstatus);
		else if (!strcmp(key, "why")) {
			(void)jreason(&s, l, "");
		} else if (!strcmp(key, "border_failed")) {
			l->border_failed = jreason(&s, l, "the border row: ");
		} else if (!strcmp(key, "rate_fps")) {
			if (!strncmp(s, "null", 4)) {
				s += 4;
			} else {
				l->has_rate = jnum(&s, &l->rate);
			}
		} else if (!strcmp(key, "p99_ms")) {
			if (!strncmp(s, "null", 4)) {
				s += 4;
			} else {
				l->has_p99 = jnum(&s, &l->p99);
			}
		} else if (!strcmp(key, "cells")) {
			l->has_cells = jcells(&s, l);
		} else if (!jskip(&s)) {
			return false;
		}
		while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
			s++;
		if (*s == ',') {
			s++;
			continue;
		}
		if (*s == '}') {
			s++;
			return true;
		}
		return false;
	}
}

/* ---- the ledger ---------------------------------------------------------- */

static char ledger_path[600];

static void ledger_path_set(void)
{
	const char *off = getenv("FNL_DRIVE_LEDGER");
	if (off) {
		snprintf(ledger_path, sizeof ledger_path, "%s", off);
		return;
	}
	const char *state = getenv("XDG_STATE_HOME");
	const char *home  = getenv("HOME");
	if (state && *state)
		snprintf(ledger_path, sizeof ledger_path,
				 "%.200s/fenestal/ledger.jsonl", state);
	else if (home)
		snprintf(ledger_path, sizeof ledger_path,
				 "%.200s/.local/state/fenestal/ledger.jsonl", home);
	else
		ledger_path[0] = '\0';
}

/* One round's name without the device it asked for, or the kernel driver it
 * bound: each is a field of its own. */
static void place(const char *name, char *out, size_t n)
{
	const char *colon = strchr(name, ':');
	const size_t l    = colon ? (size_t)(colon - name) : strlen(name);
	snprintf(out, n, "%.*s", (int)(l < n ? l : n - 1), name);
}

/* ---- the blocks ---------------------------------------------------------- */

typedef struct {
	char dev[128];
	char drv[64];
} Pair;

typedef struct {
	Line line;
	char dev[128];
	char drv[64];
	char inst[48];
	char how[96];
} Row;

/* The latest a device of the place was skipped, or all of it where neither
 * is named. */
typedef struct {
	Pair of;
	char when[32];
	char why[600];
} Skip;

typedef struct {
	char  name[256];
	Pair  devs[16];
	int   ndev;
	Skip  skips[8];
	int   nskips;
	Row  *rows;
	int   nrows, cap;
} Block;

static Block blocks[MAX_BLOCK];
static int   nblocks;

static Block *block_of(const char *env)
{
	for (int i = 0; i < nblocks; i++)
		if (!strcmp(blocks[i].name, env))
			return &blocks[i];
	if (nblocks >= MAX_BLOCK)
		return NULL;
	Block *b = &blocks[nblocks++];
	memset(b, 0, sizeof *b);
	snprintf(b->name, sizeof b->name, "%.255s", env);
	return b;
}

/* What a row is: one way of running one instrument. */
static void kind_of(const Line *l, char *inst, size_t in, char *how, size_t hn)
{
	snprintf(inst, in, "%s", l->instrument);
	snprintf(how, hn, "%s", l->variant);
	size_t at = strlen(how);
	if (l->has_layer && l->layer)
		snprintf(how + at, (at < hn ? hn - at : 0), "+validation");
	at = strlen(how);
	if (l->has_late && !l->late_latch)
		snprintf(how + at, (at < hn ? hn - at : 0), ", no late latch");
	at = strlen(how);
	if (l->has_vsync && !l->vsync)
		snprintf(how + at, (at < hn ? hn - at : 0), ", vsync off");
	at = strlen(how);
	if (l->output[0])
		snprintf(how + at, (at < hn ? hn - at : 0), " on %s", l->output);
}

static bool is_gpu_driver(const char *s)
{
	for (size_t i = 0; i < sizeof GPU_DRIVERS / sizeof GPU_DRIVERS[0]; i++)
		if (!strcmp(GPU_DRIVERS[i], s))
			return true;
	return false;
}

/* Whether `part` is in the device's name, as the library matches one by any
 * part of it, case aside. */
static bool in_name(const char *dev, const char *part)
{
	const size_t n = strlen(part);
	for (const char *p = dev;; p++) {
		if (!strncasecmp(p, part, n))
			return true;
		if (!*p)
			return false;
	}
}

/* The device and kernel driver a line is about: its own fields, and the word
 * after the `:` of its place, which a sweep keeps in `asked` -- a driver for
 * a KMS round, and part of a GPU's name for the rest. */
static void pair_of(const Line *l, Pair *out)
{
	memset(out, 0, sizeof *out);
	snprintf(out->dev, sizeof out->dev, "%s", l->device);
	snprintf(out->drv, sizeof out->drv, "%s", l->driver);
	const char *colon = strchr(l->env, ':');
	const char *word  = colon ? colon + 1 : l->asked;
	if (!strncmp(l->env, "kms-", 4) && is_gpu_driver(word)) {
		if (!out->drv[0])
			snprintf(out->drv, sizeof out->drv, "%s", word);
	} else if (word[0] && !out->dev[0]) {
		snprintf(out->dev, sizeof out->dev, "%s", word);
	}
}

static bool is_paced(const char *name)
{
	for (size_t i = 0; i < sizeof PACED / sizeof PACED[0]; i++)
		if (!strcmp(PACED[i], name))
			return true;
	return false;
}

static bool is_round(const char *inst)
{
	for (size_t i = 0; i < sizeof ROUNDS / sizeof ROUNDS[0]; i++)
		if (!strcmp(ROUNDS[i], inst))
			return true;
	return false;
}

/* ---- what an environment is owed ---------------------------------------- */

typedef struct {
	char name[96];
	bool paced;
	Pair asked[8];
	int  nasked;
} Owed;

static Owed owed[MAX_OWED];
static int  nowed;

static bool local_kind(EnvKind k)
{
	return k == EK_WAYLAND || k == EK_X11;
}

/* The environments a bare round would drive today, and what each is owed: a
 * round and, where pace_sweep.c has a column, a sweep, on every device a
 * laptop has been written with and every kernel driver a bare machine
 * names. */
static void owed_read(void)
{
	Env *envs[128];
	const int n = env_select(NULL, envs, 128);
	for (int i = 0; i < n && i < 128; i++) {
		const Env *e = envs[i];
		const bool local = local_kind(e->kind);
		if (!local && !e->machine)
			continue; /* an environment with no machine named */
		/* The place is the environment and the machine, as a ledger
		 * line's `env` has them: round.c's label is `name@machine`. */
		char place_name[160];
		if (local || !e->machine)
			snprintf(place_name, sizeof place_name, "%s", e->name);
		else
			snprintf(place_name, sizeof place_name, "%s@%s", e->name,
					 e->machine);
		Owed *o = NULL;
		for (int k = 0; k < nowed && !o; k++)
			if (!strcmp(owed[k].name, place_name))
				o = &owed[k];
		if (!o && nowed < MAX_OWED) {
			o = &owed[nowed++];
			memset(o, 0, sizeof *o);
			snprintf(o->name, sizeof o->name, "%.95s", place_name);
		}
		if (!o)
			continue;
		o->paced = o->paced || local || is_paced(e->name);
		if (local || !e->device || !e->device[0])
			continue;
		char drv[64] = "", dev[128] = "";
		if (e->kind == EK_KMS_BARE) {
			/* A KMS round on a driver is recorded for the GPU that has
			 * it, unless FNL_GPU names one. */
			const char *g = getenv("FNL_GPU");
			snprintf(drv, sizeof drv, "%s", e->device);
			if (!g || !*g)
				snprintf(dev, sizeof dev, "nvidia");
		} else {
			snprintf(dev, sizeof dev, "%s", e->device);
		}
		bool have = false;
		for (int k = 0; k < o->nasked && !have; k++)
			have = !strcmp(o->asked[k].dev, dev) &&
				   !strcmp(o->asked[k].drv, drv);
		if (!have && o->nasked < 8) {
			snprintf(o->asked[o->nasked].dev, sizeof o->asked[0].dev, "%s",
					 dev);
			snprintf(o->asked[o->nasked].drv, sizeof o->asked[0].drv, "%s",
					 drv);
			o->nasked++;
		}
	}
	for (int i = 0; i < n; i++)
		free(envs[i]);
}

/* ---- git --------------------------------------------------------------- */

typedef struct {
	char commit[48];
	int  behind; /* -1 where git could not say */
} Age;

static Age  ages[256];
static int  nages;
static char git_root[1024];

/* A command's output, trimmed; "" where it could not run. */
static void run_capture(const char *cmd, char *out, size_t n)
{
	out[0] = '\0';
	FILE *f = popen(cmd, "r");
	if (!f)
		return;
	char buf[1024];
	size_t got = 0;
	while (got + 1 < n && fgets(buf, sizeof buf, f)) {
		const size_t l = strlen(buf);
		const size_t k = l < n - 1 - got ? l : n - 1 - got;
		memcpy(out + got, buf, k);
		got += k;
	}
	pclose(f);
	out[got] = '\0';
	size_t l = strlen(out);
	while (l && (out[l - 1] == '\n' || out[l - 1] == '\r' ||
				 out[l - 1] == ' '))
		out[--l] = '\0';
}

/* How many commits HEAD is past another, asked of git once each; -1 for a
 * commit git does not have. */
static int behind(const char *commit)
{
	for (int i = 0; i < nages; i++)
		if (!strcmp(ages[i].commit, commit))
			return ages[i].behind;
	int n = -1;
	if (commit[0] && git_root[0]) {
		char cmd[1300], out[128];
		snprintf(cmd, sizeof cmd, "git -C '%s' rev-list --count %.40s..HEAD "
								  "2>/dev/null",
				 git_root, commit);
		run_capture(cmd, out, sizeof out);
		if (out[0] && strspn(out, "0123456789") == strlen(out))
			n = atoi(out);
	}
	if (nages < 256) {
		snprintf(ages[nages].commit, sizeof ages[0].commit, "%s", commit);
		ages[nages].behind = n;
		nages++;
	}
	return n;
}

/* ---- the result -------------------------------------------------------- */

static void result_of(const Line *l, char *out, size_t n)
{
	/* A benchmark line says its own ratio: `ok` and the figures it read. */
	if (!strcmp(l->instrument, "bench") && l->has_bstatus) {
		char rate[32], p99[32];
		if (l->has_rate)
			snprintf(rate, sizeof rate, "%.1f", l->rate);
		else
			snprintf(rate, sizeof rate, "-");
		if (l->has_p99)
			snprintf(p99, sizeof p99, "%.2f", l->p99);
		else
			snprintf(p99, sizeof p99, "-");
		snprintf(out, n, "%s, %s fps, p99 %s ms", l->bstatus, rate, p99);
		return;
	}
	if (l->has_cells) {
		bool idle = false, border = false, draw = false;
		double idle_fps = 0, draw_fps = 0;
		int    rates = 0;
		for (int i = 0; i < l->ncells; i++) {
			const char *k = l->cells[i].key;
			if (!strcmp(k, "0")) {
				idle     = true;
				idle_fps = l->cells[i].fps;
			} else if (!strcmp(k, "border")) {
				border = true;
			} else if (!strcmp(k, "draw")) {
				draw     = true;
				draw_fps = l->cells[i].fps;
			} else {
				rates++;
			}
		}
		char said[200];
		snprintf(said, sizeof said, "%d rate%s%s", rates,
				 rates == 1 ? "" : "s", border ? ", border" : "");
		if (idle)
			snprintf(out, n, "idle %.0f fps, %s", idle_fps, said);
		else
			snprintf(out, n, "%s", said);
		size_t at = strlen(out);
		if (draw)
			snprintf(out + at, (at < n ? n - at : 0), ", drawing %.0f fps",
					 draw_fps);
		at = strlen(out);
		if (l->has_skip)
			snprintf(out + at, (at < n ? n - at : 0), ", then stopped");
		else if (l->has_bstatus)
			snprintf(out + at, (at < n ? n - at : 0), ", then FAILED");
		at = strlen(out);
		if (l->border_failed)
			snprintf(out + at, (at < n ? n - at : 0), ", border FAILED");
		return;
	}
	/* A sweep's column that broke before it measured anything. */
	if (l->has_bstatus || l->border_failed) {
		snprintf(out, n, "FAILED");
		return;
	}
	if (l->failed)
		snprintf(out, n, "%d checks, %d FAILED", l->checks, l->failed);
	else
		snprintf(out, n, "%d checks, none failed", l->checks);
}

/* ---- the table --------------------------------------------------------- */

/* `text` in a column `width` wide, padded on the right: and whole where it
 * is longer, which a rounded name or a bench's ratio is. */
static void padded(char *out, size_t n, const char *text, int width)
{
	const int lim = (int)(n > 1 ? n - 1 : 1);
	if (strlen(text) < (size_t)width)
		snprintf(out, n, "%-*.*s", width, lim, text);
	else
		snprintf(out, n, "%.*s", lim, text);
}

static int by_row(const void *a, const void *b)
{
	const Row *x = a, *y = b;
	const int  c = strcmp(x->inst, y->inst);
	return c ? c : strcmp(x->how, y->how);
}

/* One GPU under two spellings made one: a line with no device, or with the
 * part of the name it was asked for by, is the one device of the place and
 * driver whose name holds that. Where two hold it, it stays by itself. */
static void devices_fold(Block *b)
{
	for (bool again = true; again;) {
		again = false;
		for (int i = 0; i < b->ndev && !again; i++) {
			int into = -1, n = 0;
			for (int k = 0; k < b->ndev; k++)
				if (k != i && !strcmp(b->devs[k].drv, b->devs[i].drv) &&
					strcmp(b->devs[k].dev, b->devs[i].dev) != 0 &&
					in_name(b->devs[k].dev, b->devs[i].dev)) {
					into = k;
					n++;
				}
			if (n != 1)
				continue;
			const Pair from = b->devs[i], to = b->devs[into];
			for (int k = 0; k < b->nrows; k++) {
				Row *r = &b->rows[k];
				if (strcmp(r->dev, from.dev) || strcmp(r->drv, from.drv))
					continue;
				Row *same = NULL;
				for (int j = 0; j < b->nrows && !same; j++)
					if (!strcmp(b->rows[j].inst, r->inst) &&
						!strcmp(b->rows[j].how, r->how) &&
						!strcmp(b->rows[j].dev, to.dev) &&
						!strcmp(b->rows[j].drv, to.drv))
						same = &b->rows[j];
				if (!same) {
					snprintf(r->dev, sizeof r->dev, "%s", to.dev);
					continue;
				}
				/* The later of the two, the other gone. */
				if (strcmp(r->line.when, same->line.when) > 0)
					same->line = r->line;
				b->rows[k--] = b->rows[--b->nrows];
			}
			memmove(&b->devs[i], &b->devs[i + 1],
					(size_t)(b->ndev - i - 1) * sizeof b->devs[0]);
			b->ndev--;
			again = true;
		}
	}
}

static void skip_note(Block *b, const Line *l, const Pair *of)
{
	Skip *s = NULL;
	for (int k = 0; k < b->nskips && !s; k++)
		if (!strcmp(b->skips[k].of.dev, of->dev) &&
			!strcmp(b->skips[k].of.drv, of->drv))
			s = &b->skips[k];
	if (!s) {
		if (b->nskips >= (int)(sizeof b->skips / sizeof b->skips[0]))
			return;
		s = &b->skips[b->nskips++];
	}
	s->of = *of;
	snprintf(s->when, sizeof s->when, "%s", l->when);
	snprintf(s->why, sizeof s->why, "%s", l->skipped);
}

/* The latest skip that is this device's or the whole place's. */
static const Skip *skip_of(const Block *b, const char *dev, const char *drv)
{
	const Skip *best = NULL;
	for (int k = 0; k < b->nskips; k++) {
		const Skip *s = &b->skips[k];
		if ((s->of.drv[0] && strcmp(s->of.drv, drv) != 0) ||
			!in_name(dev, s->of.dev))
			continue;
		if (!best || strcmp(s->when, best->when) > 0)
			best = s;
	}
	return best;
}

static bool row_matches(const Row *r, const char *dev, const char *drv)
{
	return !strcmp(r->dev, dev) && !strcmp(r->drv, drv);
}

/* The names the table is printed in: what is owed, in the matrix's order,
 * then the ledger's own, sorted. */
static int names_of(char names[][256], int max)
{
	int n = 0;
	for (int i = 0; i < nowed && n < max; i++)
		snprintf(names[n++], 256, "%.255s", owed[i].name);
	for (int i = 0; i < nblocks; i++) {
		bool have = false;
		for (int k = 0; k < n && !have; k++)
			have = !strcmp(names[k], blocks[i].name);
		if (!have && n < max)
			snprintf(names[n++], 256, "%.255s", blocks[i].name);
	}
	/* The ledger's own in name order; the owed ones keep the matrix's. */
	for (int i = nowed; i < n; i++)
		for (int k = i + 1; k < n; k++)
			if (strcmp(names[k], names[i]) < 0) {
				char t[256];
				memcpy(t, names[i], sizeof t);
				memcpy(names[i], names[k], sizeof t);
				memcpy(names[k], t, sizeof t);
			}
	return n;
}

int main(int argc, char **argv)
{
	const char *filters[MAX_FILTER];
	int         nfilters = 0;
	int         stale    = -1;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--stale") && i + 1 < argc)
			stale = atoi(argv[++i]);
		else if (!strncmp(argv[i], "--", 2)) {
			fprintf(stderr, "status: unknown option %s\n", argv[i]);
			return 2;
		} else if (nfilters < MAX_FILTER) {
			filters[nfilters++] = argv[i];
		}
	}

	ledger_path_set();
	{
		char own[1024];
		const ssize_t got = readlink("/proc/self/exe", own, sizeof own - 1);
		if (got <= 0)
			own[0] = '\0';
		else {
			own[got]    = '\0';
			char *slash = strrchr(own, '/');
			if (slash)
				*slash = '\0';
		}
		if (own[0])
			snprintf(git_root, sizeof git_root, "%.900s" TREE_UP, own);
	}

	owed_read();

	/* Every line, and what each says: the latest of each kind in each
	 * block, and the latest skip of each environment. */
	bool any = false;
	if (ledger_path[0]) {
		FILE *f = fopen(ledger_path, "r");
		if (f) {
			char   buf[16384];
			Line   l;
			char   env[256];
			while (fgets(buf, sizeof buf, f)) {
				if (!parse(buf, &l))
					continue;
				any = true;
				place(l.env, env, sizeof env);
				Pair of;
				pair_of(&l, &of);
				const char *dev = of.dev, *drv = of.drv;
				Block      *b   = block_of(env);
				if (!b)
					continue;
				if (l.has_skip && !l.has_cells) {
					skip_note(b, &l, &of);
					continue;
				}
				bool seen = false;
				for (int k = 0; k < b->ndev && !seen; k++)
					seen = !strcmp(b->devs[k].dev, dev) &&
						   !strcmp(b->devs[k].drv, drv);
				if (!seen && b->ndev < 16) {
					snprintf(b->devs[b->ndev].dev, sizeof b->devs[0].dev,
							 "%s", dev);
					snprintf(b->devs[b->ndev].drv, sizeof b->devs[0].drv,
							 "%s", drv);
					b->ndev++;
				}
				char inst[48], how[96];
				kind_of(&l, inst, sizeof inst, how, sizeof how);
				Row *found = NULL;
				for (int k = 0; k < b->nrows && !found; k++)
					if (!strcmp(b->rows[k].inst, inst) &&
						!strcmp(b->rows[k].how, how) &&
						row_matches(&b->rows[k], dev, drv))
						found = &b->rows[k];
				if (!found) {
					if (b->nrows == b->cap) {
						const int  cap = b->cap ? b->cap * 2 : 8;
						Row       *nr  = realloc(b->rows,
												 (size_t)cap * sizeof *nr);
						if (!nr)
							continue;
						b->rows = nr;
						b->cap  = cap;
					}
					found = &b->rows[b->nrows++];
				}
				found->line = l;
				snprintf(found->dev, sizeof found->dev, "%s", dev);
				snprintf(found->drv, sizeof found->drv, "%s", drv);
				snprintf(found->inst, sizeof found->inst, "%s", inst);
				snprintf(found->how, sizeof found->how, "%s", how);
			}
			fclose(f);
		}
	}
	for (int i = 0; i < nblocks; i++)
		devices_fold(&blocks[i]);

	char names[MAX_BLOCK][256];
	const int nnames = names_of(names, MAX_BLOCK);
	int shown = 0;
	for (int ni = 0; ni < nnames; ni++) {
		const char *env = names[ni];
		bool want = nfilters == 0;
		for (int k = 0; k < nfilters && !want; k++)
			want = strstr(env, filters[k]) != NULL;
		if (!want)
			continue;
		Block *b = block_of(env);
		const Owed *o = NULL;
		for (int k = 0; k < nowed && !o; k++)
			if (!strcmp(owed[k].name, env))
				o = &owed[k];
		bool in_owed = o != NULL;
		Pair slots[24];
		int  nslots = 0;
		if (b)
			for (int k = 0; k < b->ndev; k++)
				slots[nslots++] = b->devs[k];
		if (o) {
			for (int k = 0; k < o->nasked && nslots < 24; k++) {
				bool met = false;
				for (int j = 0; j < nslots && !met; j++) {
					met = in_name(slots[j].dev, o->asked[k].dev) &&
						  !strcmp(slots[j].drv, o->asked[k].drv);
				}
				if (!met)
					slots[nslots++] = o->asked[k];
			}
		}
		if (nslots == 0) {
			slots[0].dev[0] = '\0';
			slots[0].drv[0] = '\0';
			nslots           = 1;
		}
		for (int si = 0; si < nslots; si++) {
			const char  *dev = slots[si].dev;
			const char  *drv = slots[si].drv;
			Row          rows[32];
			int          nrows = 0;
			for (int k = 0; b && k < b->nrows; k++)
				if (row_matches(&b->rows[k], dev, drv) && nrows < 32)
					rows[nrows++] = b->rows[k];
			if (in_owed && (dev[0] || drv[0] || nslots == 1)) {
				bool have_round = false, have_pace = false;
				for (int k = 0; k < nrows; k++) {
					if (is_round(rows[k].inst) &&
						!strcmp(rows[k].how, "release"))
						have_round = true;
					if (!strcmp(rows[k].inst, "pace") &&
						!strcmp(rows[k].how, "release"))
						have_pace = true;
				}
				if (!have_round && nrows < 32) {
					Row *r = &rows[nrows++];
					memset(r, 0, sizeof *r);
					snprintf(r->inst, sizeof r->inst, "stress");
					snprintf(r->how, sizeof r->how, "release");
					snprintf(r->dev, sizeof r->dev, "%.127s", dev);
					snprintf(r->drv, sizeof r->drv, "%.63s", drv);
					r->line.instrument[0] = '!'; /* a row never run */
				}
				if (o->paced && !have_pace && nrows < 32) {
					Row *r = &rows[nrows++];
					memset(r, 0, sizeof *r);
					snprintf(r->inst, sizeof r->inst, "pace");
					snprintf(r->how, sizeof r->how, "release");
					snprintf(r->dev, sizeof r->dev, "%.127s", dev);
					snprintf(r->drv, sizeof r->drv, "%.63s", drv);
					r->line.instrument[0] = '!';
				}
			}
			qsort(rows, (size_t)nrows, sizeof rows[0], by_row);
			/* What will be printed, the never rows first classed: an
			 * empty table prints no header. */
			char out[64][720];
			int  nout = 0;
			for (int k = 0; k < nrows && nout < 64; k++) {
				if (rows[k].line.instrument[0] == '!') {
					snprintf(out[nout++], sizeof out[0], "  %-8s %-20s "
							 "never", rows[k].inst, rows[k].how);
					continue;
				}
				const Line *l = &rows[k].line;
				const int   n = behind(l->commit);
				if (stale >= 0 && n >= 0 && n < stale)
					continue;
				char said[700], res[256], respad[300], instpad[80];
				char howpad[200], com[64], age[32];
				result_of(l, res, sizeof res);
				padded(instpad, sizeof instpad, rows[k].inst, 8);
				padded(howpad, sizeof howpad, rows[k].how, 20);
				padded(respad, sizeof respad, res, 24);
				snprintf(com, sizeof com, "%s%s", l->commit,
						 l->dirty ? "+" : "");
				if (n < 0)
					snprintf(age, sizeof age, "?");
				else if (n == 0)
					snprintf(age, sizeof age, "HEAD");
				else
					snprintf(age, sizeof age, "%d behind", n);
				snprintf(said, sizeof said,
						 "  %s %s %s %-9.9s %-10.10s %.10s", instpad, howpad,
						 respad, com, age, l->when);
				snprintf(out[nout++], sizeof out[0], "%s", said);
				for (int j = 0; j < l->nfails && nout < 64; j++) {
					snprintf(out[nout++], sizeof out[0], "  %-8s   %s", "",
							 l->fails[j]);
				}
			}
			if (nout == 0)
				continue;
			printf("%s", env);
			if (dev[0])
				printf("  --  %s", dev);
			if (drv[0])
				printf(", on %s", drv);
			printf("\n");
			for (int k = 0; k < nout; k++)
				printf("%s\n", out[k]);
			const Skip *sk = b ? skip_of(b, dev, drv) : NULL;
			if (sk) {
				/* The block's newest row, this slot's alone: a skip is
				 * news only where it is later than the figures here. */
				char newest[32] = "";
				for (int k = 0; k < nrows; k++)
					if (rows[k].line.instrument[0] != '!' &&
						strcmp(rows[k].line.when, newest) > 0)
						snprintf(newest, sizeof newest, "%.31s",
								 rows[k].line.when);
				if (strcmp(sk->when, newest) > 0)
					printf("  last tried %.10s, skipped -- %s\n", sk->when,
						   sk->why);
			}
			printf("\n");
			shown++;
		}
	}
	if (!shown) {
		if (any)
			printf("nothing to show\n");
		else
			printf("nothing to show -- no round has written to %s yet\n",
				   ledger_path[0] ? ledger_path : "(no ledger)");
	}
	return 0;
}
