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
#include "benchkeep.h"
#include "env.h"
#include "json.h"
#include "ledger.h"
#include "logtail.h"
#include "mcp_client.h"
#include "tree.h"

#define MAX_PLACES 32
#define MAX_SIZES  16
#define MAX_PASSED 32
/* The longest command line agent_run() hands a Windows program whole: its
 * base64 is cut at 1200 bytes, 299 groups of four, three bytes each. */
#define AGENT_ARGS_MAX 897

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

/* What a run's length is made of, with the testbed's own defaults. */
enum { LEN_SETTLE, LEN_WARMUP, LEN_MEASURE, LEN_COOLDOWN, LEN_REPEATS, LENS };
static const struct {
	const char *key;
	int         def;
} LEN_OPTS[LENS] = {
	{ "settle-s", 4 },   { "warmup-s", 2 }, { "measure-s", 20 },
	{ "cooldown-s", 0 }, { "repeats", 1 },
};

/* The lengths a record to replay holds, put in `len`: the options its run
 * had, which the testbed reads out of the same file. False where the file
 * is none that can be read here. */
static bool replay_lengths(const char *path, double len[LENS])
{
	Str   text = { 0 };
	FILE *f    = fopen(path, "rb");
	if (!f)
		return false;
	char   buf[8192];
	size_t got;
	while ((got = fread(buf, 1, sizeof buf, f)) > 0)
		str_add(&text, buf, got);
	fclose(f);
	char        err[64];
	JVal       *doc  = json_parse(text.p ? text.p : "", err, sizeof err);
	const JVal *opts = json_get(doc, "options");
	const bool  is   = opts && opts->kind == JOBJ;
	for (int k = 0; is && k < LENS; k++) {
		const JVal *v = json_get(opts, LEN_OPTS[k].key);
		if (v && v->kind == JNUM)
			len[k] = v->num;
	}
	json_free(doc);
	str_free(&text);
	return is;
}

/* Long enough for every run the arguments ask for, with room for the
 * windows to open and a GPU ranking to be measured first. */
static int timeout_for(char *const passed[], int np)
{
	static const char PREFIX[] = "--bench-", REPLAY[] = "--bench-replay=";
	double len[LENS];
	for (int k = 0; k < LENS; k++)
		len[k] = LEN_OPTS[k].def;
	/* The replay first, wherever it was given, as the testbed takes it: the
	 * words win over it. */
	for (int i = 0; i < np; i++)
		if (!strncmp(passed[i], REPLAY, sizeof REPLAY - 1) &&
			!replay_lengths(passed[i] + sizeof REPLAY - 1, len))
			printf("  %s is no record that can be read here: the run is "
				   "given the time the other words ask for\n",
				   passed[i] + sizeof REPLAY - 1);
	for (int i = 0; i < np; i++) {
		const char *eq = strchr(passed[i], '=');
		if (!eq || strncmp(passed[i], PREFIX, sizeof PREFIX - 1) != 0)
			continue;
		const char  *key = passed[i] + sizeof PREFIX - 1;
		const size_t kl  = (size_t)(eq - key);
		for (int k = 0; k < LENS; k++)
			if (strlen(LEN_OPTS[k].key) == kl &&
				!strncmp(key, LEN_OPTS[k].key, kl))
				len[k] = atof(eq + 1);
	}
	double per = 30;
	for (int k = 0; k < LEN_REPEATS; k++)
		per += len[k] > 0 ? len[k] : 0;
	/* The most the testbed takes of each is an hour, and a hundred runs of
	 * that are inside an int. */
	const double all =
		(len[LEN_REPEATS] >= 1 ? len[LEN_REPEATS] : 1) * per + 120;
	return all < 1e8 ? (int)ceil(all) : (int)1e8;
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
	/* The program's words: kept for env.c, which holds the pointer while
	 * the program runs, and made again for the next place. */
	static Str pargs;
	char       outdir[1200];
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
	pargs.n = 0;
	str_addf(&pargs, "--bench-run --bench-quit --bench-emit --bench-out=%s",
			 outdir);
	for (int i = 0; i < np; i++) {
		str_addc(&pargs, ' ');
		str_adds(&pargs, passed[i]);
	}
	if (size)
		str_addf(&pargs,
				 " --bench-width-pt=%d --bench-height-pt=%d "
				 "--bench-mode=%dx%d",
				 size->w, size->h, size->w, size->h);
	/* A Windows program's command line goes to the agent as one base64
	 * word, which agent_run() cuts at 1200 bytes of it -- 897 of the line
	 * -- and says nothing; a run told less than it was asked is refused
	 * here instead. env.c says where it cuts a word of its own. */
	if ((e->kind == EK_WIN64_VULKAN || e->kind == EK_WIN64_D3D12) &&
		pargs.n > AGENT_ARGS_MAX) {
		snprintf(why, wn,
				 "the program's words are %d bytes, and a Windows "
				 "program is handed %d at most",
				 (int)pargs.n, AGENT_ARGS_MAX);
		*failed = true;
		return false;
	}
	e->program    = NULL; /* the testbed */
	e->pargs      = pargs.p ? pargs.p : "";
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
	 * a leak or a race is no run. But 2 is the testbed's own word for a
	 * run that was invalid or aborted, whose record says why: kept as any
	 * other, and counted as a failure. */
	int rc = 0;
	const bool known = !timed_out && env_exit_status(e, &rc);
	env_stop(e);
	if (known && rc != 0 && rc != 2) {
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
				snprintf(root, sizeof root, "%.900s" TREE_UP, self);
			}
		}
	}
	int i = 1;
	for (; i < argc; i++) {
		if (!strcmp(argv[i], "--")) {
			if (argc - i - 1 > MAX_PASSED) {
				fprintf(stderr, "bench-sweep: %d words at most go to the "
								"program\n", MAX_PASSED);
				return 2;
			}
			for (int j = i + 1; j < argc; j++)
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
				/* Escaped: a reason quotes what it names. */
				str_adds(&ex, failed ? "\"status\": \"failed\", \"why\": "
									 : "\"skipped\": ");
				ledger_json(&ex, why);
				if (pl->e->device && *pl->e->device) {
					str_adds(&ex, ", \"asked\": ");
					ledger_json(&ex, pl->e->device);
				}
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
			 * them all, and those past it, measured and not kept, said. */
			Str recs[128];
			memset(recs, 0, sizeof recs);
			const int emitted =
				bench_records(log.p ? log.p : "", recs, 128);
			const int nrec = emitted < 128 ? emitted : 128;
			str_free(&log);
			char place[160];
			snprintf(place, sizeof place, "%s", pl->place);
			char *colon = strchr(place, ':');
			if (colon)
				*colon = '\0';
			if (!nrec) {
				printf("  no record; see %s\n", "the log");
				bad++;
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
			if (emitted > nrec)
				printf("  %d records came back; the first %d are kept\n",
					   emitted, nrec);
			/* The tree's commit, which the program cannot know. */
			char head[64] = "";
			bool dirty    = false;
			bench_commit(root, head, sizeof head, &dirty);
			for (int r = 0; r < nrec; r++) {
				/* The ledger's line: where it ran and what it was asked
				 * for, then what the record says and where it is. */
				Str ex = { 0 };
				if (pl->e->device && *pl->e->device) {
					str_adds(&ex, "\"asked\": ");
					ledger_json(&ex, pl->e->device);
					str_adds(&ex, ", ");
				}
				/* The driver the GPU was on, as the record's name for it
				 * shows; the one asked for where that says nothing. */
				if (pl->e->kind == EK_KMS_BARE && pl->e->device &&
					*pl->e->device) {
					char        perr[64];
					JVal       *doc = json_parse(recs[r].p ? recs[r].p : "",
												 perr, sizeof perr);
					const JVal *gpu =
						json_get(json_get(doc, "platform"), "gpu");
					const char *on = env_kernel_driver(
						gpu && gpu->kind == JSTR ? gpu->str : NULL);
					str_adds(&ex, "\"driver\": ");
					ledger_json(&ex, on ? on : pl->e->device);
					str_adds(&ex, ", ");
					json_free(doc);
				}
				BenchKept k;
				if (!bench_keep(schema, recs[r].p ? recs[r].p : "",
								pl->place, out_dir, head, dirty, &ex, &k)) {
					printf("  %s\n", k.why);
					bad++;
					str_free(&ex);
					continue;
				}
				if (env_validates(variant))
					str_adds(&ex, ", \"layer\": true");
				(void)ledger_append("bench", place, variant, ex.p);
				str_free(&ex);
				if (!k.complete)
					bad++;
			}
			printf("  %.0f s\n", mono() - began);
			fflush(stdout);
			for (int r = 0; r < nrec; r++)
				str_free(&recs[r]);
		}
	}
	benchcheck_free(schema);
	/* A signal that came while records were being kept ended the loops too,
	 * with places left that did not run. */
	return g_sig ? 128 + (int)g_sig : bad ? 1 : 0;
}
