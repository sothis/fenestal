/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A pacing sweep: every environment that will run here, told each rate of
 * sizes to ask for, tabulated in one table.
 *
 *     pace-sweep                          # every environment, release
 *     pace-sweep x11-vulkan               # just that one
 *     pace-sweep --variant tsan           # under a checker
 *     pace-sweep --rates 0,15,60 --seconds 8
 *
 * The program is fenestal-dev's `pace` mode in each environment's place --
 * started, staged and reached as a round reaches it (env.c) -- and one cell
 * is one rate: the sizes a second it asks for, 0 the floor every other row
 * is read against, and `draw` one frame every turn with none asked. The
 * figures are what it presented a second, from the count it prints when it
 * stops, and the share of one core over the window inside the drive.
 *
 * One table across them all, because a pacing figure on one environment
 * alone reads as "this client is fast": an environment that paces
 * differently from its neighbours shows reading across a row and not down a
 * column. Each column leaves a line in the ledger, which status reads back.
 *
 * The `border` row is the one a round's hands make: the testbed started as
 * a round starts it, left to rest, and its bottom-right corner held and
 * carried in and out for `seconds` -- the rate the --frame-times lines
 * count under the press, the CPU over the whole gesture. A sweep with
 * --rates measures it only when asked (--border); a bare sweep has it, and
 * only with late latching and vsync as they are.
 */
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "env.h"
#include "ledger.h"
#include "logtail.h"
#include "mcp_client.h"

/* Zero is the floor every other row is read against; the display rate and
 * above are where the spacing binds, and the rates between are what an
 * interactive drag passes through. */
static const int DEFAULT_RATES[] = { 0, 5, 15, 30, 45, 60, 250 };
/* A table cell: as wide as the longest title, "d3d12@schenker:nvidia". */
#define CELL "%-23s"
#define MAX_COL        32
#define MAX_RATE       32
#define DRIVE_ROW      (-1)

typedef struct {
	Env  *e;
	char  place[160]; /* name@machine:device */
	char  title[160];
	char  why[256];   /* where the column stopped, or "" */
	bool  skipped;
	bool  failed;     /* it started and then failed, not a skip */
	char  device[200]; /* the GPU its program said it was on */
	/* What was measured: a row a rate, "draw" among them. */
	int    rate[MAX_RATE];
	double fps[MAX_RATE];
	double cpu[MAX_RATE];
	int    n;
	/* The border row's cell, where it was measured, and why not where it
	 * was not -- a column that measured its rates can still have no
	 * border, and that is said apart from a skip. */
	bool   has_border;
	double border_fps, border_cpu;
	bool   unheld; /* the border row stopped: see bwhy */
	bool   border_failed;
	char   bwhy[256];
} Col;

static Col  cols[MAX_COL];
static int  ncols;
static bool g_draw;
static bool g_no_vsync;
static bool g_late_latch = true;

/* A kill or a closed terminal stops the sweep: the program up on the desk
 * or the machine is stopped before the exit, and the columns not measured
 * write no ledger line. */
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

/* A wait a signal can cut short; false where it did. */
static bool settle_for(double seconds)
{
	const double end = mono() + seconds;
	while (mono() < end && !g_sig)
		nap(0.05);
	return !g_sig;
}

/* `needle` in `hay`'s first `n` bytes: memmem without a GNU-ism. */
static const char *find(const char *hay, size_t n, const char *needle)
{
	const size_t m = strlen(needle);
	if (!m || m > n)
		return NULL;
	for (size_t i = 0; i + m <= n; i++)
		if (!memcmp(hay + i, needle, m))
			return hay + i;
	return NULL;
}

/* The place as a round names it: the environment, the machine it is on and
 * the device or kernel driver the column is. */
static void place_of(const Env *e, char *out, size_t n)
{
	if (!e->machine)
		snprintf(out, n, "%s", e->name);
	else if (e->device && *e->device)
		snprintf(out, n, "%s@%s:%s", e->name, e->machine, e->device);
	else
		snprintf(out, n, "%s@%s", e->name, e->machine);
}

/* The column's title: a laptop's from its `@`, the renderer
 * ahead of it where it is not Vulkan's; a bare machine's named by the
 * server the round runs there. */
static void title_of(const Env *e, const char *place, char *out, size_t n)
{
	const char *at = strchr(place, '@');
	if (!at) {
		snprintf(out, n, "%s", place);
		return;
	}
	const char *pre = "";
	switch (e->kind) {
	case EK_WIN64_D3D12: pre = "d3d12"; break;
	case EK_MACOS_METAL: pre = "metal"; break;
	case EK_MACOS_VULKAN: pre = "vulkan"; break;
	case EK_X11_BARE: pre = "bare"; break;
	case EK_WAYLAND_BARE: pre = "weston"; break;
	case EK_KMS_BARE: pre = "kms"; break;
	default: break;
	}
	snprintf(out, n, "%s%s", pre, at);
}

/* The GPU a program's own log says it is on, or "": the log
 * read up to the first move to another GPU or the listing after the first
 * frame, whose lines are no longer the starting renderer's inventory. */
static void device_of(const char *log, char *out, size_t n)
{
	static char names[8][200];
	int         listed = 0;
	bool        gap    = false;
	out[0]             = '\0';
	const char *p      = log;
	while (p && *p) {
		const char  *nl = strchr(p, '\n');
		const size_t l  = nl ? (size_t)(nl - p) : strlen(p);
		const bool   moving = l > 10 && !strncmp(p, "moving to ", 10);
		const bool   list_here =
			p[0] && p[0] != ' ' && find(p, l, " lists ") &&
			find(p, l, " GPU") && find(p, l, " here");
		if ((moving || list_here) && (listed || moving))
			break;
		const char *use = find(p, l, "GPU in use: ");
		if (use) {
			const char *v  = use + strlen("GPU in use: ");
			size_t      vn = l - (size_t)(v - p);
			while (vn && (v[vn - 1] == ' ' || v[vn - 1] == '\r'))
				vn--;
			snprintf(out, n, "%.*s", (int)(vn < n ? vn : n - 1), v);
			return;
		}
		if (l > 6 && !strncmp(p, "GPU ", 4)) {
			/* "GPU 0: name (kind)": the name between the colon and the
			 * kind's parenthesis. */
			const char *colon = memchr(p, ':', l);
			const char *open  = colon
								   ? memchr(colon, '(', l - (size_t)(colon - p))
								   : NULL;
			if (colon && open) {
				if (gap)
					break;
				const char *a = colon + 1;
				while (a < open && *a == ' ')
					a++;
				const char *b = open;
				while (b > a && (b[-1] == ' ' || b[-1] == '\t'))
					b--;
				if (listed < 8) {
					snprintf(names[listed], sizeof names[0], "%.*s",
							 (int)(b - a), a);
					listed++;
				}
			}
		} else if (listed) {
			gap = true;
		}
		p = nl ? nl + 1 : p + l;
	}
	if (listed == 1)
		snprintf(out, n, "%s", names[0]);
}

/* The presents a second while the program drove, from the count it prints
 * when it stops: "pace: drive N frames, M presents, ... in T s". Not the
 * --frame-times lines, which a window resting between two sizes does not
 * print while it is driven. -1 where the log has no such line. */
static double drive_rate(const char *log)
{
	const char *p = log;
	while (p && *p) {
		const char  *nl = strchr(p, '\n');
		const size_t l  = nl ? (size_t)(nl - p) : strlen(p);
		if (l > 12 && !strncmp(p, "pace: drive ", 12)) {
			unsigned long long frames = 0, presents = 0;
			if (sscanf(p, "pace: drive %llu frames, %llu presents,",
					   &frames, &presents) == 2) {
				const char *in = find(p, l, " in ");
				double      secs = 0;
				if (in && sscanf(in + 4, "%lf s", &secs) == 1 &&
					secs > 0.0)
					return (double)presents / secs;
			}
		}
		p = nl ? nl + 1 : p + l;
	}
	return -1.0;
}

/* Whether `why` is a run that started and then failed, as against a place
 * this desk cannot measure: this file's reasons, and env.c's for a program
 * launched that did not come up. */
static bool failed_after_start(const char *why)
{
	static const char *const STARTED[] = {
		"exit ",          "no exit in ",     "no drive count in ",
		"frame lines ",   "no window from ", "the program on ",
		"the program exited ",
	};
	for (size_t i = 0; i < sizeof STARTED / sizeof STARTED[0]; i++)
		if (!strncmp(why, STARTED[i], strlen(STARTED[i])))
			return true;
	return env_reason_failed(why);
}

/* ---- a cell ------------------------------------------------------------- */

/* One rate: the program started in the environment's place as a round
 * starts it, the CPU sampled over the window inside the drive, its end
 * waited for, and the log read back. True where both figures were taken;
 * false with `why` said, `failed` telling a skip from a run that broke. */
static bool cell(Col *c, const char *variant, int rate, double seconds,
				 double settle, double window, double *fps_out,
				 double *cpu_out, bool *failed)
{
	Env *e = c->e;
	*failed = false;
	static char pargs[256], penv[200];
	if (rate == DRIVE_ROW)
		snprintf(pargs, sizeof pargs, "pace 0 %g --settle %g --draw",
				 seconds, settle);
	else
		snprintf(pargs, sizeof pargs, "pace %d %g --settle %g", rate,
				 seconds, settle);
	if (g_no_vsync && strlen(pargs) + 12 < sizeof pargs)
		strcat(pargs, " --no-vsync");
	if (!g_late_latch && strlen(pargs) + 17 < sizeof pargs)
		strcat(pargs, " --no-late-latch");
	/* A column measures the renderer and GPU it names: a ranked round
	 * would drop both and open on the ranking's first entry, and a KMS
	 * column on a driver draws on the GPU that has it. */
	if (e->kind == EK_KMS_BARE && e->device && *e->device)
		snprintf(penv, sizeof penv, "FNL_GPU_RANK=off FNL_GPU=nvidia");
	else if (e->machine && e->device && *e->device &&
			 (e->kind == EK_WIN64_VULKAN || e->kind == EK_WIN64_D3D12))
		snprintf(penv, sizeof penv, "FNL_GPU_RANK=off FNL_GPU=%s",
				 e->device);
	else
		snprintf(penv, sizeof penv, "FNL_GPU_RANK=off");
	e->program    = "fenestal-dev";
	e->pargs      = pargs;
	e->penv       = penv;
	e->need_hands = false;

	if (!env_start(e, variant)) {
		snprintf(c->why, sizeof c->why, "%s", env_skip(e));
		/* Launched and not come up is a cell that broke, not a place that
		 * cannot run it. */
		*failed = env_start_failed(e);
		env_stop(e);
		return false;
	}
	/* The settle, then the window the CPU is sampled over, both inside the
	 * drive. */
	if (!settle_for(settle + 1.0)) {
		env_stop(e);
		snprintf(c->why, sizeof c->why, "stopped");
		return false;
	}
	Port *p = env_port(e);
	(void)mcp_call(p, "process", "{}"); /* the clock starts here */
	if (!settle_for(window)) {
		env_stop(e);
		snprintf(c->why, sizeof c->why, "stopped");
		return false;
	}
	const char *pr  = mcp_call(p, "process", "{}");
	const double cpu = json_num_at(pr, "cpu_pm", -1) / 10.0;
	/* The program drives for its seconds and ends itself; give it that.
	 * Asked once at the loop's end: a second ask would reap a child the
	 * first already had. */
	const double end = mono() + seconds + 30.0;
	bool alive = true;
	while (mono() < end && !g_sig && (alive = env_alive(e)))
		nap(0.1);
	if (g_sig) {
		env_stop(e);
		snprintf(c->why, sizeof c->why, "stopped");
		return false;
	}
	Str log = { 0 };
	(void)env_log(e, &log);
	/* Before the stop, which forgets the program: one that printed its count
	 * and then exited on a leak or a race is no cell. Known for this desk's
	 * program, the one this process reaped. */
	int rc = 0;
	const bool known = !alive && env_exit_status(e, &rc);
	env_stop(e);
	if (known && rc != 0) {
		snprintf(c->why, sizeof c->why, "the program exited %d", rc);
		*failed = true;
		str_free(&log);
		return false;
	}
	if (alive) {
		snprintf(c->why, sizeof c->why, "no exit in %.0f s", seconds + 30.0);
		*failed = true;
		str_free(&log);
		return false;
	}
	const double fps = drive_rate(log.p ? log.p : "");
	if (fps < 0.0) {
		snprintf(c->why, sizeof c->why, "no drive count in %.200s",
				 e->log_path[0] ? e->log_path : "its log");
		*failed = true;
		str_free(&log);
		return false;
	}
	if (!c->device[0])
		device_of(log.p ? log.p : "", c->device, sizeof c->device);
	str_free(&log);
	*fps_out = fps;
	*cpu_out = cpu;
	return true;
}

/* ---- the border row ----------------------------------------------------- */

/* How far the corner is carried, in points, and in ten steps a leg at the
 * driver's pace: a third of a second each way. Inwards, so the window is
 * never larger than it opened and no leg runs off a screen the pointer is
 * clamped to -- which would shorten the leg back and walk the window away.
 * Seconds the window is left alone before the press: past the sixty presents
 * every estimator in frame.c waits for, twice over. */
#define BORDER_REACH_X (-200.0)
#define BORDER_REACH_Y (-150.0)
#define BORDER_STEPS   10
#define BORDER_REST    3.0

/* Frames drawn and the seconds they span, from the --frame-times lines that
 * arrived after `t0`. A line's stamp is the read that saw it, and the last
 * read is the one that follows the release. */
typedef struct {
	double t0, frames, last;
	bool   on, any;
} Frames;

/* The frames a --frame-times line says its window drew. A line of neither
 * shape -- "gpu idle n/m", a rest -- counts as nothing. */
static int frames_said(const char *ln)
{
	if (!strncmp(ln, "frame at rest: ", 15)) {
		int n = 0, used = 0;
		if (sscanf(ln + 15,
				   "%d drawn to show the figures, none for a change%n", &n,
				   &used) == 1 &&
			ln[15 + used] == '\0')
			return n;
		return 0;
	}
	const char *p = ln;
	while ((p = strstr(p, "gpu idle ")) != NULL) {
		p += strlen("gpu idle ");
		if (*p < '0' || *p > '9')
			continue;
		while (*p >= '0' && *p <= '9')
			p++;
		if (*p != '/') {
			p++;
			continue;
		}
		p++;
		if (*p < '0' || *p > '9')
			continue;
		return (int)strtol(p, NULL, 10);
	}
	return 0;
}

/* The lines kept as a frame line: the rest's, and a timed one's
 * that says its rate. Only these count, and only the last of them ends the
 * span. */
static bool frame_line_p(const char *ln)
{
	return (!strncmp(ln, "frame ", 6) && strstr(ln, " fps,")) ||
		   !strncmp(ln, "frame at rest: ", 15);
}

static void frames_line(void *ctx, const char *ln, double t)
{
	Frames *f = ctx;
	if (!f->on || t <= f->t0 || !frame_line_p(ln))
		return;
	f->frames += frames_said(ln);
	f->last = t;
	f->any  = true;
}

typedef struct {
	LogTail tail;
	Frames  fr;
	double  next; /* when the log is read next */
} BorderPoll;

/* The reading done between the gesture's steps, a tenth of a second or so
 * apart: a fetch from a machine is an ssh's, and a frame line comes every
 * half second. */
static bool border_tick(void *ctx)
{
	BorderPoll  *b   = ctx;
	const double now = mono();
	if (g_sig)
		return false;
	if (now < b->next)
		return true;
	logtail_poll(&b->tail, frames_line, &b->fr);
	b->next = now + 0.15;
	return true;
}

/* One environment's border cell: the testbed started as a round starts one
 * and left to rest, then a hand on its bottom-right corner for `seconds`.
 * The rate is the frames the --frame-times lines counted under the press
 * over the time they span; the CPU is over the whole gesture, the aim and
 * the release with it. */
static bool border_cell(Col *c, const char *variant, double seconds,
						double *fps_out, double *cpu_out)
{
	Env *e = c->e;
	if (!env_has(e, CAP_EDGE_RESIZE)) {
		snprintf(c->bwhy, sizeof c->bwhy, "no border the harness can drag");
		c->unheld        = true;
		c->border_failed = false;
		return false;
	}
	e->program    = NULL; /* the testbed */
	e->pargs      = NULL; /* --frame-times */
	e->penv       = NULL;
	e->need_hands = true;
	if (!env_start(e, variant)) {
		snprintf(c->bwhy, sizeof c->bwhy, "%s", env_skip(e));
		c->unheld        = true;
		c->border_failed = false;
		env_stop(e);
		return false;
	}
	if (!settle_for(BORDER_REST)) {
		snprintf(c->bwhy, sizeof c->bwhy, "stopped");
		c->unheld = true;
		env_stop(e);
		return false;
	}
	double w = 0, h = 0;
	if (!env_window_pt(e, &w, &h)) {
		snprintf(c->bwhy, sizeof c->bwhy, "no window from the program");
		c->unheld        = true;
		c->border_failed = true;
		env_stop(e);
		return false;
	}
	BorderPoll bp = { 0 };
	logtail_open(&bp.tail, e);
	/* What came before the press is drained and left out: the span is the
	 * gesture's. */
	logtail_poll(&bp.tail, frames_line, &bp.fr);
	Port *p = env_port(e);
	(void)mcp_call(p, "process", "{}"); /* the CPU's clock starts here */
	bp.fr.t0 = mono();
	bp.fr.on = true;
	const double t0 = bp.fr.t0;
	int legs = env_scrub(e, w - 2, h - 2, BORDER_REACH_X, BORDER_REACH_Y,
						 seconds, BORDER_STEPS, border_tick, &bp);
	if (g_sig) {
		snprintf(c->bwhy, sizeof c->bwhy, "stopped");
		c->unheld = true;
		logtail_close(&bp.tail);
		env_stop(e);
		return false;
	}
	/* The lines the release was followed by count: the span ends after the
	 * gesture has. */
	(void)border_tick(&bp);
	const char  *pr  = mcp_call(p, "process", "{}");
	const double cpu = json_num_at(pr, "cpu_pm", -1) / 10.0;
	Str log = { 0 };
	(void)env_log(e, &log);
	if (!c->device[0])
		device_of(log.p ? log.p : "", c->device, sizeof c->device);
	str_free(&log);
	env_stop(e);
	const double span = bp.fr.any ? bp.fr.last - t0 : 0.0;
	logtail_close(&bp.tail);
	/* Half the drag at least, or the figure is a few lines' and not the
	 * gesture's: a window that rests through most of a press is a finding,
	 * and says so here rather than as a rate. */
	if (legs <= 0 || span < seconds / 2.0) {
		snprintf(c->bwhy, sizeof c->bwhy,
				 "frame lines over %.1f s of a %.0f s drag", span, seconds);
		c->unheld        = true;
		c->border_failed = true;
		return false;
	}
	*fps_out = bp.fr.frames / span;
	*cpu_out = cpu;
	return true;
}

/* ---- the table ---------------------------------------------------------- */

/* The cells a column measured as the ledger has them:
 * {"0": [fps, cpu], "draw": [...], "border": [fps, cpu]}. */
static void cells_json(const Col *c, Str *s)
{
	str_addc(s, '{');
	for (int i = 0; i < c->n; i++) {
		if (i)
			str_adds(s, ", ");
		if (c->rate[i] == DRIVE_ROW)
			str_adds(s, "\"draw\": [");
		else
			str_addf(s, "\"%d\": [", c->rate[i]);
		str_addf(s, "%.1f, %.1f]", c->fps[i], c->cpu[i]);
	}
	if (c->has_border) {
		if (c->n)
			str_adds(s, ", ");
		str_addf(s, "\"border\": [%.1f, %.1f]", c->border_fps,
				 c->border_cpu);
	}
	str_addc(s, '}');
}

/* Whether a target word names this place: the whole place, the
 * environment's name before its @, or a place whose machine or device it
 * names (the word and a ":" begin it). */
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
	const char *only[MAX_COL];
	int         nonly = 0;
	const char *variant = "release";
	const char *rates_w = NULL;
	double      seconds = 12.0, settle = 4.0, window = 6.0;
	bool        border  = false;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--variant") && i + 1 < argc)
			variant = argv[++i];
		else if (!strcmp(argv[i], "--rates") && i + 1 < argc)
			rates_w = argv[++i];
		else if (!strcmp(argv[i], "--seconds") && i + 1 < argc)
			seconds = atof(argv[++i]);
		else if (!strcmp(argv[i], "--settle") && i + 1 < argc)
			settle = atof(argv[++i]);
		else if (!strcmp(argv[i], "--window") && i + 1 < argc)
			window = atof(argv[++i]);
		else if (!strcmp(argv[i], "--draw"))
			g_draw = true;
		else if (!strcmp(argv[i], "--no-vsync"))
			g_no_vsync = true;
		else if (!strcmp(argv[i], "--no-late-latch"))
			g_late_latch = false;
		else if (!strcmp(argv[i], "--border"))
			border = true;
		else if (!strncmp(argv[i], "--", 2)) {
			fprintf(stderr, "pace-sweep: unknown option %s\n", argv[i]);
			return 2;
		} else if (nonly < MAX_COL) {
			only[nonly++] = argv[i];
		}
	}
	/* The rows: a rate of sizes, and "draw" a frame every turn -- in a
	 * default sweep, with --draw, or alone where the frame rate is flat
	 * out (a rate row with vsync off rests between its sizes and reads as
	 * nothing). */
	int  rates[MAX_RATE];
	int  nrates = 0;
	const bool draw_row = g_draw || !rates_w || g_no_vsync;
	if (!g_no_vsync && rates_w) {
		const char *p = rates_w;
		while (*p && nrates < MAX_RATE - 1) {
			rates[nrates++] = atoi(p);
			p += strcspn(p, ",");
			if (*p == ',')
				p++;
		}
	} else if (!g_no_vsync) {
		for (size_t i = 0;
			 i < sizeof DEFAULT_RATES / sizeof DEFAULT_RATES[0] &&
			 nrates < MAX_RATE - 1;
			 i++)
			rates[nrates++] = DEFAULT_RATES[i];
	}
	if (draw_row && nrates < MAX_RATE - 1)
		rates[nrates++] = DRIVE_ROW;

	/* The columns: every place a round would drive today, chosen as a
	 * round's are -- an environment, and as much of @machine:device as
	 * narrows it. */
	Env *envs[64];
	const int n = env_select(NULL, envs, 64);
	for (int i = 0; i < n && i < 64 && ncols < MAX_COL; i++) {
		Env       *e    = envs[i];
		char       place[160];
		place_of(e, place, sizeof place);
		bool want = nonly == 0;
		for (int k = 0; k < nonly && !want; k++) {
			want = target_is(place, only[k]);
		}
		if (!want)
			continue;
		Col *c = &cols[ncols++];
		memset(c, 0, sizeof *c);
		c->e = e;
		snprintf(c->place, sizeof c->place, "%s", place);
		title_of(e, place, c->title, sizeof c->title);
	}
	if (ncols == 0) {
		fprintf(stderr, "pace-sweep: no such target; there is");
		for (int i = 0; i < n && i < 64; i++) {
			char place[160];
			place_of(envs[i], place, sizeof place);
			fprintf(stderr, " %s", place);
		}
		fprintf(stderr, "\n");
		return 1;
	}

	printf("build/<group>/<tree>/%s, %.0f s a cell, CPU over %.0f s of "
		   "it%s%s\n",
		   variant, seconds, window,
		   g_late_latch ? "" : ", late latching off",
		   g_no_vsync ? ", vsync off" : "");
	if (getenv("FNL_GPU"))
		printf("FNL_GPU=%s, which is then a laptop's one column\n",
			   getenv("FNL_GPU"));
	printf("\n");
	printf("%-8s", "rate");
	for (int i = 0; i < ncols; i++)
		printf(CELL, cols[i].title);
	printf("\n");

	int failed = 0;
	for (int r = 0; r < nrates && !g_sig; r++) {
		char label[16];
		if (rates[r] == DRIVE_ROW)
			snprintf(label, sizeof label, "draw");
		else if (rates[r] == 0)
			snprintf(label, sizeof label, "idle");
		else
			snprintf(label, sizeof label, "%d", rates[r]);
		/* The row measured first and printed whole: a cell starts a
		 * program, and the lines it and its machine say must not land in
		 * the middle of the table. */
		char row[MAX_COL][64];
		for (int i = 0; i < ncols; i++) {
			Col *c = &cols[i];
			/* Interrupted, too: the columns left would each be started
			 * on its machine and stopped again. */
			if (c->skipped || g_sig) {
				snprintf(row[i], sizeof row[i], "-");
				continue;
			}
			double fps = 0, cpu = 0;
			bool   broke = false;
			if (!cell(c, variant, rates[r], seconds, settle, window, &fps,
					  &cpu, &broke)) {
				/* Skipped for the whole sweep and not retried each
				 * rate: the reason does not change between them. */
				c->skipped = true;
				c->failed  = broke || failed_after_start(c->why);
				snprintf(row[i], sizeof row[i], "-");
				continue;
			}
			if (cpu < 0)
				snprintf(row[i], sizeof row[i], "%3.0f fps %5s%%", fps,
						 "?");
			else
				snprintf(row[i], sizeof row[i], "%3.0f fps %5.1f%%", fps,
						 cpu);
			/* The ledger's own figure, one decimal each. */
			if (c->n < MAX_RATE) {
				c->rate[c->n] = rates[r];
				c->fps[c->n]  = round(fps * 10.0) / 10.0;
				c->cpu[c->n]  = round(cpu * 10.0) / 10.0;
				c->n++;
			}
		}
		if (g_sig)
			return 128 + (int)g_sig;
		printf("%-8s", label);
		for (int i = 0; i < ncols; i++)
			printf(CELL, row[i]);
		printf("\n");
		fflush(stdout);
	}

	/* The border row: a sweep given --border or no --rates has it, and only
	 * with late latching and vsync as they are. A column that already
	 * stopped is not asked for it. */
	if (!g_sig && (border || !rates_w) && g_late_latch && !g_no_vsync) {
		char brow[MAX_COL][64];
		for (int i = 0; i < ncols; i++) {
			Col *c = &cols[i];
			if (c->skipped || g_sig) {
				snprintf(brow[i], sizeof brow[i], "-");
				continue;
			}
			double fps = 0, cpu = 0;
			if (!border_cell(c, variant, seconds, &fps, &cpu)) {
				snprintf(brow[i], sizeof brow[i], "-");
				continue;
			}
			c->has_border = true;
			c->border_fps = round(fps * 10.0) / 10.0;
			c->border_cpu = round(cpu * 10.0) / 10.0;
			if (cpu < 0)
				snprintf(brow[i], sizeof brow[i], "%3.0f fps %5s%%", fps,
						 "?");
			else
				snprintf(brow[i], sizeof brow[i], "%3.0f fps %5.1f%%", fps,
						 cpu);
		}
		printf("%-8s", "border");
		for (int i = 0; i < ncols; i++)
			printf(CELL, brow[i]);
		printf("\n");
		fflush(stdout);
	}

	if (g_sig)
		return 128 + (int)g_sig;

	/* A line a column, with what it got before it stopped if it stopped. */
	for (int i = 0; i < ncols; i++) {
		Col       *c = &cols[i];
		const Env *e = c->e;
		Str        ex = { 0 };
		bool       first = true;
		if (c->skipped) {
			str_addf(&ex, "\"skipped\": \"%.200s\"", c->why);
			first = false;
		}
		if (c->n || c->has_border) {
			if (!first)
				str_adds(&ex, ", ");
			str_adds(&ex, "\"cells\": ");
			cells_json(c, &ex);
			str_addf(&ex, ", \"late_latch\": %s, \"vsync\": %s",
					 g_late_latch ? "true" : "false",
					 g_no_vsync ? "false" : "true");
			if (c->device[0])
				str_addf(&ex, ", \"device\": \"%s\"", c->device);
			/* The monitor a round was pinned to, where one is: this desk's
			 * alone (env.c reads FNL_DRIVE_OUTPUT, and pins no window on
			 * another machine). */
			const bool here = !e->machine && e->kind != EK_KMS_BARE &&
							  e->kind != EK_X11_BARE &&
							  e->kind != EK_WAYLAND_BARE;
			const char *out = here ? getenv("FNL_DRIVE_OUTPUT") : NULL;
			if (out && *out)
				str_addf(&ex, ", \"output\": \"%s\"", out);
		}
		/* What the column asked for, measured or skipped: a skipped
		 * `:nouveau` column is that driver's, not the bare environment's. */
		if (e->device && *e->device) {
			str_addf(&ex, "%s\"asked\": \"%s\"", ex.n ? ", " : "", e->device);
			/* The driver the GPU was on, as its name shows it, where it was
			 * measured; the one asked for where it was not. */
			const char *on = env_kernel_driver(c->device);
			if (e->kind == EK_KMS_BARE)
				str_addf(&ex, ", \"driver\": \"%s\"", on ? on : e->device);
		}
		char place[160];
		snprintf(place, sizeof place, "%s", c->place);
		char *colon = strchr(place, ':');
		if (colon)
			*colon = '\0';
		/* The layer as the program was started with it (env_start()), where
		 * the ledger would read this program's own environment. */
		if (env_validates(variant))
			str_addf(&ex, "%s\"layer\": true", ex.n ? ", " : "");
		(void)ledger_append("pace", place, variant, ex.p ? ex.p : NULL);
		str_free(&ex);
	}

	/* A column whose program started and then failed -- exited, hung, said
	 * no rate -- is not a skip, and the sweep must not exit 0 for it: a
	 * crash and a machine that is not there are not the same answer. The
	 * border row's failure counts as the column's. */
	bool stopped = false;
	for (int i = 0; i < ncols; i++) {
		Col *c = &cols[i];
		if (c->skipped && c->failed)
			failed++;
		if (c->unheld && c->border_failed)
			failed++;
		if (c->skipped || c->unheld)
			stopped = true;
	}
	if (stopped) {
		printf("\n");
		for (int i = 0; i < ncols; i++)
			if (cols[i].skipped && !cols[i].failed)
				printf("%s: skipped -- %s\n", cols[i].title,
					   cols[i].why);
		for (int i = 0; i < ncols; i++)
			if (cols[i].unheld && !cols[i].border_failed)
				printf("%s: no border row -- %s\n", cols[i].title,
					   cols[i].bwhy);
		for (int i = 0; i < ncols; i++)
			if (cols[i].skipped && cols[i].failed)
				printf("%s: FAILED after it started -- %s\n",
					   cols[i].title, cols[i].why);
		for (int i = 0; i < ncols; i++)
			if (cols[i].unheld && cols[i].border_failed)
				printf("%s: FAILED after it started -- %s\n",
					   cols[i].title, cols[i].bwhy);
	}
	return failed ? 1 : 0;
}
