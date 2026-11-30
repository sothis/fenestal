/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A pacing sweep, in C: pace.py's matrix -- every environment that will run
 * here, told each rate of sizes to ask for, tabulated in one table.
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
 * Not yet this program's: the `border` row, where the harness itself holds
 * a window's corner -- a round's hands and the testbed's scene -- which
 * needs the window found and dragged, and owes its own cell.
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "env.h"
#include "ledger.h"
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
} Col;

static Col  cols[MAX_COL];
static int  ncols;
static bool g_draw;
static bool g_no_vsync;
static bool g_late_latch = true;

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

/* The column's title, as pace.py's: a laptop's from its `@`, the renderer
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

/* The GPU a program's own log says it is on, or "": ledger.py's device(),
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
 * this desk cannot measure: pace.py's RUN_FAILED. */
static bool failed_after_start(const char *why)
{
	static const char *const STARTED[] = {
		"exit ",          "no exit in ",     "no drive count in ",
		"frame lines ",   "no window from ", "the program on ",
	};
	for (size_t i = 0; i < sizeof STARTED / sizeof STARTED[0]; i++)
		if (!strncmp(why, STARTED[i], strlen(STARTED[i])))
			return true;
	return false;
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
		snprintf(pargs, sizeof pargs, "pace 0 %.0f --settle %.0f --draw",
				 seconds, settle);
	else
		snprintf(pargs, sizeof pargs, "pace %d %.0f --settle %.0f", rate,
				 seconds, settle);
	if (g_no_vsync && strlen(pargs) + 12 < sizeof pargs)
		strcat(pargs, " --no-vsync");
	if (!g_late_latch && strlen(pargs) + 17 < sizeof pargs)
		strcat(pargs, " --no-late-latch");
	/* A column measures the renderer and GPU it names: a ranked round
	 * would drop both and open on the ranking's first entry, and a KMS
	 * round on a driver draws on the GPU the driver was moved for. */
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
		c->failed = false;
		env_stop(e);
		return false;
	}
	/* The settle, then the window the CPU is sampled over, both inside the
	 * drive. */
	nap(settle + 1.0);
	Port *p = env_port(e);
	(void)mcp_call(p, "process", "{}"); /* the clock starts here */
	nap(window);
	const char *pr  = mcp_call(p, "process", "{}");
	const double cpu = json_num_at(pr, "cpu_pm", -1) / 10.0;
	/* The program drives for its seconds and ends itself; give it that.
	 * Asked once at the loop's end: a second ask would reap a child the
	 * first already had. */
	const double end = mono() + seconds + 30.0;
	bool alive = true;
	while (mono() < end && (alive = env_alive(e)))
		nap(0.1);
	Str log = { 0 };
	(void)env_log(e, &log);
	env_stop(e);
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

/* ---- the table ---------------------------------------------------------- */

/* The cells a column measured as ledger.py records them:
 * {"0": [fps, cpu], "draw": [...]}. */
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
	str_addc(s, '}');
}

int main(int argc, char **argv)
{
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
			const char *t   = only[k];
			const size_t tl = strlen(t);
			const char  *at = strchr(place, '@');
			const size_t base =
				at ? (size_t)(at - place) : strlen(place);
			want = strstr(place, t) != NULL ||
				   (tl <= base &&
					!strncmp(place, t, tl) &&
					(place[tl] == '\0' || place[tl] == '@' ||
					 place[tl] == ':')) ||
				   (tl <= base && !strncmp(place, t, base) && tl == base);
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

	printf("build/<target>/%s, %.0f s a cell, CPU over %.0f s of it%s%s\n",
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
	for (int r = 0; r < nrates; r++) {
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
			if (c->skipped) {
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
				if (c->failed)
					failed++;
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
		printf("%-8s", label);
		for (int i = 0; i < ncols; i++)
			printf(CELL, row[i]);
		printf("\n");
		fflush(stdout);
	}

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
		if (c->n) {
			if (!first)
				str_adds(&ex, ", ");
			str_adds(&ex, "\"cells\": ");
			cells_json(c, &ex);
			str_addf(&ex, ", \"late_latch\": %s, \"vsync\": %s",
					 g_late_latch ? "true" : "false",
					 g_no_vsync ? "false" : "true");
			if (c->device[0])
				str_addf(&ex, ", \"device\": \"%s\"", c->device);
			if (e->device && *e->device) {
				str_addf(&ex, ", \"asked\": \"%s\"", e->device);
				if (e->kind == EK_KMS_BARE)
					str_addf(&ex, ", \"driver\": \"%s\"", e->device);
			}
			const char *outv =
				e->kind == EK_KMS_BARE || e->kind == EK_X11_BARE ||
						e->kind == EK_WAYLAND_BARE
					? "FNL_DRIVE_BARE_OUTPUT"
					: e->machine ? "FNL_DRIVE_NATIVE_OUTPUT"
								 : "FNL_DRIVE_OUTPUT";
			const char *out = getenv(outv);
			if (out && *out)
				str_addf(&ex, ", \"output\": \"%s\"", out);
		}
		char place[160];
		snprintf(place, sizeof place, "%s", c->place);
		char *colon = strchr(place, ':');
		if (colon)
			*colon = '\0';
		(void)ledger_append("pace", place, variant, ex.p ? ex.p : NULL);
		str_free(&ex);
	}

	int shown = 0;
	for (int i = 0; i < ncols; i++)
		if (cols[i].skipped)
			shown++;
	if (shown) {
		printf("\n");
		for (int i = 0; i < ncols; i++) {
			if (!cols[i].skipped)
				continue;
			printf("%s: %s -- %s\n", cols[i].title,
				   cols[i].failed ? "FAILED after it started" : "skipped",
				   cols[i].why);
		}
	}
	if (border)
		printf("border: not measured yet -- the round's hands own that "
			   "row\n");
	return failed ? 1 : 0;
}
