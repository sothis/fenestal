/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The benchmark sweep: fenestal-testbed's own benchmark mode run in each
 * environment the harness drives, its records brought home, checked and
 * kept.
 *
 *     bench-sweep <target>... [--variant <v>] [--out <dir>]
 *                 [--sizes WxH[,WxH...]] [--] [--bench-<key>=<value> ...]
 *
 * Each environment's testbed is started as a round starts it -- staged and
 * begun on a bare machine, or through a laptop's agent (env.c) -- and told
 * `--bench-run --bench-quit --bench-emit` with whatever follows `--`: the
 * records come home on its stderr between their markers, which is the one
 * way home every environment has. Each is checked against
 * tools/bench/schema.json (benchcheck.c), written to the state directory's
 * `bench/` (or --out) with the run's commit added, and a line goes to the
 * ledger, so status shows the latest. bench_report.c makes the tables.
 *
 * With --sizes each environment runs once per area, a record each: the
 * window asked for it in points and, on KMS, as a display mode.
 *
 * With `--hands` the pointer is moved round a small circle over the window
 * through each measure the program announces, for the record's latency
 * rows: the program's own lines say when a measure begins and ends, read
 * as it is written (logtail.c). Everywhere but this desk, whose portal
 * reaches whatever is focused.
 */
#include <ctype.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "benchcheck.h"
#include "env.h"
#include "json.h"
#include "ledger.h"
#include "logtail.h"
#include "mcp_client.h"

#define MAX_PLACES 32
#define MAX_SIZES  16
#define MAX_PASSED 32
#define BEGIN "==== fenestal-bench/1 begin "
#define END   "==== fenestal-bench/1 end "

typedef struct {
	Env  *e;
	char  place[160];
} Place;

typedef struct {
	int w, h;
} Area;

static Place places[MAX_PLACES];
static int   nplaces;

static char root[1024];
static bool g_hands;

/* A kill or a closed terminal stops the sweep: the program up on the desk
 * or the machine is stopped before the exit, and the run it was in writes
 * no ledger line. */
static volatile sig_atomic_t g_sig;

static void on_signal(int n)
{
	g_sig = n;
}

static void catch_signals(void)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_signal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
}

static double mono(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void nap(double s)
{
	struct timespec ts;
	ts.tv_sec  = (time_t)s;
	ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
	nanosleep(&ts, NULL);
}

static void place_of(const Env *e, char *out, size_t n)
{
	if (!e->machine)
		snprintf(out, n, "%s", e->name);
	else if (e->device && *e->device)
		snprintf(out, n, "%s@%s:%s", e->name, e->machine, e->device);
	else
		snprintf(out, n, "%s@%s", e->name, e->machine);
}

/* Long enough for every run the arguments ask for, with room for the
 * windows to open and a GPU ranking to be measured first. */
static int timeout_for(char *const passed[], int np)
{
	int per     = 4 + 2 + 20 + 0;
	int repeats = 1;
	for (int i = 0; i < np; i++) {
		char        key[64];
		const char *eq = strchr(passed[i], '=');
		const size_t kl = eq ? (size_t)(eq - passed[i]) : strlen(passed[i]);
		snprintf(key, sizeof key, "%.*s", (int)(kl < 63 ? kl : 63),
				 passed[i]);
		const double v = eq ? atof(eq + 1) : 0;
		if (!strcmp(key, "--bench-repeats")) {
			repeats = (int)v;
		} else if (!strcmp(key, "--bench-settle-s")) {
			per += (int)v - 4;
		} else if (!strcmp(key, "--bench-warmup-s")) {
			per += (int)v - 2;
		} else if (!strcmp(key, "--bench-measure-s")) {
			per += (int)v - 20;
		} else if (!strcmp(key, "--bench-cooldown-s")) {
			per += (int)v - 0;
		}
	}
	if (repeats < 1)
		repeats = 1;
	return repeats * (per + 30) + 120;
}

/* The records in `log`, each the JSON between its two marker lines: the
 * program wrote them whole. */
static int records_of(const char *log, Str recs[], int max)
{
	int         n = 0;
	bool        in = false;
	Str         cur = { 0 };
	const char *p = log;
	while (p && *p) {
		const char  *nl = strchr(p, '\n');
		const size_t l  = nl ? (size_t)(nl - p) : strlen(p);
		if (l >= strlen(BEGIN) && !strncmp(p, BEGIN, strlen(BEGIN))) {
			in        = true;
			cur.n     = 0;
			if (cur.p)
				cur.p[0] = '\0';
		} else if (l >= strlen(END) && !strncmp(p, END, strlen(END))) {
			if (in && cur.n && n < max)
				str_add(&recs[n++], cur.p ? cur.p : "", cur.n);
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

/* The name a record is kept under: when it was taken, where, and what it
 * was called. */
static void record_path(const JVal *doc, const char *place, const char *out_dir,
						char *path, size_t n)
{
	const JVal *run = json_get(doc, "run");
	const JVal *when = json_get(run, "started_utc");
	const JVal *id   = json_get(run, "id");
	const JVal *host = json_get(json_get(doc, "machine"), "host");
	char stamp[32] = "00000000T000000Z", hostname[128] = "unknown", place_c[160];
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
	const bool  has_rate = num_at(doc, "metrics", "frame", "rate_fps", "value", &rate);
	const bool  has_low  = num_at(doc, "metrics", "frame", "low_1pct_fps", "value",
								  &low);
	char        r[32] = "-", p[32] = "-", l[32] = "-";
	if (has_rate)
		snprintf(r, sizeof r, "%.1f", rate);
	if (num_at(doc, "metrics", "frame", "interval_ms", "p99", &p99))
		snprintf(p, sizeof p, "%.2f", p99);
	if (has_low)
		snprintf(l, sizeof l, "%.0f", low);
	snprintf(out, n, "%s, %s fps, p99 %s ms, 1%% low %s", st, r, p, l);
}

static void mkdirs(const char *dir)
{
	char cmd[1400];
	snprintf(cmd, sizeof cmd, "mkdir -p '%s' 2>/dev/null", dir);
	if (system(cmd) != 0) {
		/* Not fatal: the write says why it is missing. */
	}
}

/* ---- the hands ---------------------------------------------------------- */

/* The bench's two lines around each measure (bench.c's drive()). */
#define MEASURING "bench: measuring, "
#define MEASURED  "bench: measured"
/* The pointer's motion: a circle this many pixels across, round once
 * a second, a step every HAND_STEP -- 100 Hz, a mouse's slowest report. */
#define HAND_RADIUS 40.0
#define HAND_STEP   0.01

typedef struct {
	Env   *e;
	double phase;
	bool   moving;
	bool   broken;
	double next; /* when the log is read next */
} BenchHands;

/* The pointer put over the window's middle at each measure's start, where
 * the harness must find it: a bare X server's, a laptop's and the Mac's.
 * weston and KMS put it there already. */
static void hands_aim(BenchHands *h)
{
	Env *e = h->e;
	if (e->kind != EK_X11_BARE && !e->agent)
		return;
	double w = 0, ht = 0;
	if (!env_window_pt(e, &w, &ht) || !env_move_to(e, w / 2, ht / 2))
		printf("  the hands found no window to aim at\n");
}

static void hands_line(void *ctx, const char *ln, double t)
{
	BenchHands *h = ctx;
	(void)t;
	if (!strncmp(ln, MEASURING, strlen(MEASURING))) {
		h->moving = true;
		hands_aim(h);
	} else if (!strncmp(ln, MEASURED, strlen(MEASURED))) {
		h->moving = false;
	}
}

/* One step: the lines read for the next measure, or motion along the
 * circle -- the difference of two points on it, so the pointer goes round
 * in place and never drifts off. The log is read every fifth of a second
 * and not at the step's 100 Hz: a machine's log is an ssh fetch. A motion
 * that fails ends the hands for this run and not the run. */
static void hands_step(BenchHands *h, LogTail *tail)
{
	if (h->broken) {
		nap(0.5);
		return;
	}
	const double now = mono();
	if (now >= h->next) {
		logtail_poll(tail, hands_line, h);
		h->next = now + 0.2;
	}
	if (!h->moving) {
		nap(0.05);
		return;
	}
	const double pi  = 3.14159265358979323846;
	const double nxt = h->phase + 2.0 * pi * HAND_STEP;
	const double dx  = HAND_RADIUS * (cos(nxt) - cos(h->phase));
	const double dy  = HAND_RADIUS * (sin(nxt) - sin(h->phase));
	h->phase = fmod(nxt, 2.0 * pi);
	if (!env_rel(h->e, dx, dy)) {
		printf("  the hands stopped\n");
		h->broken = true;
		return;
	}
	nap(HAND_STEP);
}

/* One run of one place at one area: started, waited for, its log read. The
 * reason it did not run, in `why`; `failed` for one that started and did
 * not end. */
static bool run_place(const Place *p, const char *variant,
					  char *const passed[], int np, const Area *size,
					  Str *log, char *why, size_t wn, bool *failed)
{
	Env *e = p->e;
	*failed = false;
	/* No hands here: the portal's go to whatever the desktop has focused,
	 * which a run that only measures does not check. */
	if (g_hands && (e->kind == EK_WAYLAND || e->kind == EK_X11)) {
		snprintf(why, wn, "--hands drives this desk's windows not at all");
		return false;
	}
	static char pargs[2048];
	char        outdir[1200];
	/* The program's own copy: the record kept is the one it emits, which
	 * this writes below. This desk's build/drive for a program here; for one
	 * on a machine a folder beside where it runs, since this desk's path is
	 * no place there -- a bare machine grows a stray tree, and the Mac cannot
	 * write it. */
	if (env_local(e)) {
		snprintf(outdir, sizeof outdir, "%s/build/drive/bench", root);
		mkdirs(outdir);
	} else {
		snprintf(outdir, sizeof outdir, "bench");
	}
	snprintf(pargs, sizeof pargs,
			 "--bench-run --bench-quit --bench-emit --bench-out=%.900s",
			 outdir);
	for (int i = 0; i < np && strlen(pargs) + strlen(passed[i]) + 2 <
									sizeof pargs; i++) {
		strcat(pargs, " ");
		strcat(pargs, passed[i]);
	}
	if (size && strlen(pargs) + 64 < sizeof pargs) {
		char words[64];
		snprintf(words, sizeof words,
				 " --bench-width-pt=%d --bench-height-pt=%d "
				 "--bench-mode=%dx%d",
				 size->w, size->h, size->w, size->h);
		strcat(pargs, words);
	}
	e->program    = NULL; /* the testbed */
	e->pargs      = pargs;
	e->penv       = NULL;
	e->need_hands = g_hands; /* a round's window found, its input held */
	if (!env_start(e, variant)) {
		snprintf(why, wn, "%s", env_skip(e));
		/* Launched and not come up is a run that failed, not a place that
		 * cannot run it. */
		*failed = env_start_failed(e);
		env_stop(e);
		return false;
	}
	const int    timeout = timeout_for(passed, np);
	const double end     = mono() + (double)timeout;
	BenchHands   h       = { .e = e };
	LogTail      tail    = { 0 };
	if (g_hands)
		logtail_open(&tail, e);
	double asked     = 0;
	bool   timed_out = true;
	while (mono() < end && !g_sig) {
		/* Whether it is still there, asked twice a second and not at
		 * every step. */
		if (mono() - asked >= 0.5) {
			if (!env_alive(e)) {
				timed_out = false;
				break;
			}
			asked = mono();
		}
		if (g_hands)
			hands_step(&h, &tail);
		else
			nap(0.5);
	}
	logtail_close(&tail);
	(void)env_log(e, log);
	/* Before the stop, which forgets the program: records and then an exit on
	 * a leak or a race is no run. Known for this desk's program alone. */
	int rc = 0;
	const bool known = !timed_out && env_exit_status(e, &rc);
	env_stop(e);
	if (known && rc != 0) {
		snprintf(why, wn, "the program exited %d", rc);
		*failed = true;
		return false;
	}
	if (g_sig) {
		snprintf(why, wn, "stopped");
		return false;
	}
	if (timed_out) {
		snprintf(why, wn, "no end within %d s", timeout);
		*failed = true;
		return false;
	}
	return true;
}

/* Whether a target word names this place, chosen as pace_sweep.c's are: the
 * whole place, the environment's name before its @, or a place whose
 * machine or device it names (the word and a ":" begin it). */
static bool target_is(const char *place, const char *t)
{
	if (!strcmp(t, place))
		return true;
	const char  *at = strchr(place, '@');
	const size_t base = at ? (size_t)(at - place) : strlen(place);
	if (strlen(t) == base && !strncmp(place, t, base))
		return true;
	const size_t tl = strlen(t);
	return tl < strlen(place) && !strncmp(place, t, tl) && place[tl] == ':';
}

int main(int argc, char **argv)
{
	catch_signals();
	const char *only[MAX_PLACES];
	int         nonly = 0;
	const char *variant = "release";
	const char *out_dir = NULL;
	const char *sizes_w = "";
	bool        hands   = false;
	char       *passed[MAX_PASSED];
	int         np = 0;

	/* With no argument too -- every environment, the default: the schema
	 * and the records' directory are found from here either way. */
	{
		char self[1024];
		const ssize_t sl = readlink("/proc/self/exe", self, sizeof self - 1);
		if (sl > 0) {
			self[sl]    = '\0';
			char *slash = strrchr(self, '/');
			if (slash) {
				*slash = '\0';
				snprintf(root, sizeof root, "%.900s/../../..", self);
			}
		}
	}
	int i = 1;
	for (; i < argc; i++) {
		if (!strcmp(argv[i], "--")) {
			for (int j = i + 1; j < argc && np < MAX_PASSED; j++)
				passed[np++] = argv[j];
			break;
		} else if (!strcmp(argv[i], "--variant") && i + 1 < argc)
			variant = argv[++i];
		else if (!strcmp(argv[i], "--out") && i + 1 < argc)
			out_dir = argv[++i];
		else if (!strcmp(argv[i], "--sizes") && i + 1 < argc)
			sizes_w = argv[++i];
		else if (!strcmp(argv[i], "--hands"))
			hands = true;
		else if (!strncmp(argv[i], "--", 2)) {
			fprintf(stderr, "bench-sweep: unknown option %s\n", argv[i]);
			return 2;
		} else if (nonly < MAX_PLACES)
			only[nonly++] = argv[i];
	}
	g_hands = hands;

	/* Where the records are kept: --out, or the state directory's bench/. */
	char state[600];
	if (!out_dir) {
		const char *s = getenv("XDG_STATE_HOME");
		const char *h = getenv("HOME");
		if (s && *s)
			snprintf(state, sizeof state, "%s/fenestal/bench", s);
		else if (h && *h)
			snprintf(state, sizeof state, "%.400s/.local/state/fenestal/"
										  "bench", h);
		else
			snprintf(state, sizeof state, ".");
		out_dir = state;
	}
	/* As keep() makes it: a sweep into a directory that is not there yet
	 * still keeps what it measured. */
	mkdirs(out_dir);

	/* The areas: one run and a record each. */
	Area sizes[MAX_SIZES];
	int  nsizes = 0;
	if (sizes_w && *sizes_w) {
		const char *p = sizes_w;
		while (*p && nsizes < MAX_SIZES) {
			while (*p == ',' || *p == ' ')
				p++;
			if (!*p)
				break;
			int w = 0, h = 0;
			if (sscanf(p, "%dx%d", &w, &h) == 2 && w > 0 && h > 0) {
				sizes[nsizes].w = w;
				sizes[nsizes].h = h;
				nsizes++;
			} else {
				fprintf(stderr, "bench-sweep: --sizes takes WxH, not %s\n",
						p);
				return 2;
			}
			p += strcspn(p, ", ");
		}
	}

	/* The places: every one a round would drive today. */
	Env *envs[64];
	const int n = env_select(NULL, envs, 64);
	for (int k = 0; k < n && k < 64 && nplaces < MAX_PLACES; k++) {
		char place[160];
		place_of(envs[k], place, sizeof place);
		bool want = nonly == 0;
		for (int j = 0; j < nonly && !want; j++) {
			want = target_is(place, only[j]);
		}
		if (!want)
			continue;
		Place *pl = &places[nplaces++];
		pl->e     = envs[k];
		snprintf(pl->place, sizeof pl->place, "%s", place);
	}
	if (nplaces == 0) {
		fprintf(stderr, "bench-sweep: no such target; there is");
		for (int k = 0; k < n && k < 64; k++) {
			char place[160];
			place_of(envs[k], place, sizeof place);
			fprintf(stderr, " %s", place);
		}
		fprintf(stderr, "\n");
		return 1;
	}

	char err[512] = "";
	char schema_path[1300];
	snprintf(schema_path, sizeof schema_path,
			 "%.900s/tools/bench/schema.json", root);
	BenchSchema *schema = benchcheck_load(schema_path, err, sizeof err);
	if (!schema) {
		fprintf(stderr, "bench-sweep: %s\n", err);
		return 2;
	}

	int bad = 0;
	for (int pi = 0; pi < nplaces && !g_sig; pi++) {
		Place *pl = &places[pi];
		for (int si = 0; si < (nsizes ? nsizes : 1) && !g_sig; si++) {
			const Area *size = nsizes ? &sizes[si] : NULL;
			if (size)
				printf("%s %dx%d:\n", pl->place, size->w, size->h);
			else
				printf("%s:\n", pl->place);
			fflush(stdout);
			Str  log = { 0 };
			char why[300] = "";
			bool failed   = false;
			/* The clock for the line the place prints when it is done:
			 * the run and the keeping of its records. */
			const double began = mono();
			if (!run_place(pl, variant, passed, np, size, &log, why,
						   sizeof why, &failed)) {
				if (g_sig) {
					str_free(&log);
					return 128 + (int)g_sig;
				}
				printf("  %s -- %s\n", failed ? "failed" : "skipped", why);
				Str ex = { 0 };
				if (failed) {
					str_addf(&ex, "\"status\": \"failed\", \"why\": \"%.200s\"",
							 why);
				} else {
					str_addf(&ex, "\"skipped\": \"%.200s\"", why);
				}
				if (pl->e->device && *pl->e->device)
					str_addf(&ex, ", \"asked\": \"%s\"", pl->e->device);
				char place[160];
				snprintf(place, sizeof place, "%s", pl->place);
				char *colon = strchr(place, ':');
				if (colon)
					*colon = '\0';
				if (env_validates(variant))
					str_adds(&ex, ", \"layer\": true");
				(void)ledger_append("bench", place, variant,
									ex.p ? ex.p : NULL);
				str_free(&ex);
				str_free(&log);
				if (failed)
					bad++;
				continue;
			}
			/* A record a repeat, and --bench-repeats goes to 100: room for
			 * them all, or the ones past it are measured and not kept. */
			Str recs[128];
			memset(recs, 0, sizeof recs);
			const int nrec =
				records_of(log.p ? log.p : "", recs, 128);
			str_free(&log);
			if (!nrec) {
				printf("  no record; see %s\n", "the log");
				bad++;
				char place[160];
				snprintf(place, sizeof place, "%s", pl->place);
				char *colon = strchr(place, ':');
				if (colon)
					*colon = '\0';
				/* Counted as a failure above, and recorded as one. */
				Str ex = { 0 };
				str_adds(&ex, "\"status\": \"failed\", \"why\": \"no record "
							  "came back\"");
				if (env_validates(variant))
					str_adds(&ex, ", \"layer\": true");
				(void)ledger_append("bench", place, variant,
									ex.p ? ex.p : NULL);
				str_free(&ex);
				continue;
			}
			/* The tree's commit, which the program cannot know. */
			char head[64] = "";
			bool dirty = false;
			{
				char cmd[1300], said[128];
				snprintf(cmd, sizeof cmd,
						 "git -C '%s' rev-parse --short HEAD 2>/dev/null",
						 root);
				FILE *g = popen(cmd, "r");
				if (g) {
					if (fgets(said, sizeof said, g)) {
						size_t l = strlen(said);
						while (l && (said[l - 1] == '\n' ||
									 said[l - 1] == '\r'))
							said[--l] = '\0';
						snprintf(head, sizeof head, "%.60s", said);
					}
					pclose(g);
				}
				char dcmd[1300];
				snprintf(dcmd, sizeof dcmd,
						 "git -C '%s' status --porcelain "
						 "--untracked-files=no 2>/dev/null",
						 root);
				FILE *d = popen(dcmd, "r");
				if (d) {
					char line[256];
					if (fgets(line, sizeof line, d))
						dirty = true;
					pclose(d);
				}
			}
			int kept_here = 0;
			for (int r = 0; r < nrec; r++) {
				JVal *doc = json_parse(recs[r].p ? recs[r].p : "", err,
									   sizeof err);
				if (!doc) {
					printf("  a record that does not parse: %s\n", err);
					bad++;
					continue;
				}
				JVal *run = json_get(doc, "run");
				if (head[0]) {
					json_set_str(run, "commit", head);
					json_set_bool(run, "dirty", dirty);
				} else {
					json_set_null(run, "commit");
					json_set_null(run, "dirty");
				}
				Str  problems = { 0 };
				bool ok       = benchcheck(schema, recs[r].p ? recs[r].p : "",
										   &problems, err, sizeof err);
				if (!ok) {
					printf("  a record that does not parse: %s\n", err);
					bad++;
					json_free(doc);
					str_free(&problems);
					continue;
				}
				if (problems.n) {
					const char *q = problems.p;
					printf("  a record that fails its check: %.*s\n",
						   (int)strcspn(q, "\n"), q);
					bad++;
					json_free(doc);
					str_free(&problems);
					continue;
				}
				str_free(&problems);
				char path[600];
				record_path(doc, pl->place, out_dir, path, sizeof path);
				Str text = { 0 };
				json_write(doc, 1, &text);
				FILE *f = fopen(path, "w");
				if (!f) {
					printf("  cannot write %s\n", path);
					bad++;
					json_free(doc);
					str_free(&text);
					continue;
				}
				fwrite(text.p ? text.p : "", 1, text.n, f);
				fclose(f);
				char said[300];
				summary(doc, said, sizeof said);
				printf("  %s -> %s\n", said, path);
				kept_here++;
				/* The ledger's line: what the record says, and where. */
				Str ex = { 0 };
				double v = 0;
				const JVal *plat = json_get(doc, "platform");
				const JVal *gpu  = json_get(plat, "gpu");
				const JVal *area = json_get(plat, "area_w_px");
				const JVal *areah = json_get(plat, "area_h_px");
				const JVal *series = json_get(run, "series");
				const JVal *status = json_get(run, "status");
				const JVal *opt    = json_get(doc, "options");
				const JVal *vsync  = json_get(opt, "vsync");
				if (pl->e->device && *pl->e->device)
					str_addf(&ex, "\"asked\": \"%s\", ", pl->e->device);
				if (pl->e->kind == EK_KMS_BARE && pl->e->device &&
					*pl->e->device)
					str_addf(&ex, "\"driver\": \"%s\", ", pl->e->device);
				if (gpu && gpu->kind == JSTR)
					str_addf(&ex, "\"device\": \"%s\", ", gpu->str);
				str_addf(&ex, "\"file\": \"%s\", ", path);
				if (status && status->kind == JSTR)
					str_addf(&ex, "\"status\": \"%s\", ", status->str);
				if (series && series->kind == JSTR)
					str_addf(&ex, "\"series\": \"%s\", ", series->str);
				if (area && areah && area->kind == JNUM &&
					areah->kind == JNUM)
					str_addf(&ex, "\"size\": \"%d x %d\", ",
							 (int)area->num, (int)areah->num);
				if (num_at(doc, "metrics", "frame", "rate_fps", "value", &v))
					str_addf(&ex, "\"rate_fps\": %.6g, ", v);
				else
					str_adds(&ex, "\"rate_fps\": null, ");
				if (num_at(doc, "metrics", "frame", "interval_ms", "p99", &v))
					str_addf(&ex, "\"p99_ms\": %.6g, ", v);
				else
					str_adds(&ex, "\"p99_ms\": null, ");
				str_addf(&ex, "\"vsync\": %s",
						 !vsync || (vsync->kind == JBOOL && vsync->b)
							 ? "true"
							 : "false");
				const bool complete =
					status && status->kind == JSTR &&
					!strcmp(status->str, "complete");
				char place[160];
				snprintf(place, sizeof place, "%s", pl->place);
				char *colon = strchr(place, ':');
				if (colon)
					*colon = '\0';
				if (env_validates(variant))
					str_adds(&ex, ", \"layer\": true");
				(void)ledger_append("bench", place, variant,
									ex.p ? ex.p : NULL);
				str_free(&ex);
				str_free(&text);
				json_free(doc);
				if (!complete)
					bad++;
			}
			printf("  %.0f s\n", mono() - began);
			fflush(stdout);
			for (int r = 0; r < nrec; r++)
				str_free(&recs[r]);
			(void)kept_here;

		}
	}
	benchcheck_free(schema);
	return bad ? 1 : 0;
}
