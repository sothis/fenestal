/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The metrics panel (fnl_set_metrics_panel()): the library's own readout of
 * what it measures, on every renderer, shown and hidden by a key of the
 * caller's choosing (FNL_ACTION_METRICS, F5 until bound).
 *
 * The frame's figures are the draw state's -- fps, the two costs, what the
 * thread's turn costs in all (App::turn_cost, which the Max row is made
 * from: the span alone is the rate of a thread with nothing else to do) and
 * the input latency, which the frame loop already publishes for the public
 * getters. The process's are sampled here, on the render thread and only
 * while the panel is shown, the way each system keeps them: getrusage() and
 * /proc/self/statm on Linux, getrusage() and the process's kinfo on FreeBSD,
 * getrusage() and the task's basic info on
 * macOS, GetProcessTimes() and K32GetProcessMemoryInfo() -- kernel32's, so
 * the link line does not grow -- on Windows; and the GPU memory is the
 * renderer's (FnlRendererVtbl::gpu_memory). They are operating-system
 * questions and not a window server's, so they are answered here behind
 * #ifdefs rather than through the backend table, as signals are in app.c.
 *
 * The panel reads every figure from the draw state it is drawn for, so what
 * it shows is what the frame latched, and a figure that moves re-records
 * the frame as fps does. Shown, it keeps no frames drawn at rest beyond
 * the ones its own process figures move, and those are kept out of the
 * frame's figures (App::cost_counts): a panel that drew frames to measure
 * would be measuring itself. DESIGN *The metrics panel*.
 */

#include "core/app.h"

#include <stdio.h>
#include <string.h>

/* The least the CPU share is measured over: Windows keeps the process's CPU
 * time in the scheduler's 15.6 ms ticks, so over the sample's own half
 * second the share moves in steps of some 3 %, and over a second 1.6.
 * Elsewhere the time is exact and a sample's window is enough. */
#if defined(_WIN32)
#  include <windows.h>
#  include <psapi.h>
#  define MET_CPU_SPAN 1.0
#else
#  include <sys/resource.h>
#  include <time.h>
#  include <unistd.h>
#  if defined(__APPLE__)
#    include <mach/mach.h>
#  elif defined(__FreeBSD__)
#    include <sys/types.h>
#    include <sys/sysctl.h>
#    include <sys/user.h>
#  endif
#  define MET_CPU_SPAN 0.0
#endif

/* ---- this process ------------------------------------------------------- */

/* Seconds of CPU this process has used, and seconds of a clock that only
 * goes forward; false where the system will not say. */
static bool proc_times(double *cpu, double *wall)
{
#if defined(_WIN32)
	FILETIME created, ended, kernel, user;
	if (!GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel,
						 &user))
		return false;
	const ULONGLONG k = ((ULONGLONG)kernel.dwHighDateTime << 32) |
						kernel.dwLowDateTime;
	const ULONGLONG u = ((ULONGLONG)user.dwHighDateTime << 32) |
						user.dwLowDateTime;
	*cpu = (double)(k + u) * 1e-7;          /* 100 ns units */
#else
	struct rusage ru;
	if (getrusage(RUSAGE_SELF, &ru) != 0)
		return false;
	*cpu = (double)ru.ru_utime.tv_sec + (double)ru.ru_utime.tv_usec * 1e-6 +
		   (double)ru.ru_stime.tv_sec + (double)ru.ru_stime.tv_usec * 1e-6;
#endif
	*wall = now_seconds();
	return true;
}

/* The machine's online logical processors; at least one. */
static int proc_cores(void)
{
#if defined(_WIN32)
	const DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
	return n > 0 ? (int)n : 1;
#else
	const long n = sysconf(_SC_NPROCESSORS_ONLN);
	return n > 0 ? (int)n : 1;
#endif
}

/* The resident set, in MiB; negative where the system will not say. */
static double proc_rss_mib(void)
{
#if defined(_WIN32)
	PROCESS_MEMORY_COUNTERS pmc;
	if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc))
		return -1.0;
	return (double)pmc.WorkingSetSize / (1024.0 * 1024.0);
#elif defined(__APPLE__)
	mach_task_basic_info_data_t info;
	mach_msg_type_number_t n = MACH_TASK_BASIC_INFO_COUNT;
	if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
				  (task_info_t)&info, &n) != KERN_SUCCESS)
		return -1.0;
	return (double)info.resident_size / (1024.0 * 1024.0);
#elif defined(__FreeBSD__)
	struct kinfo_proc kp;
	size_t len = sizeof kp;
	int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, (int)getpid() };
	if (sysctl(mib, 4, &kp, &len, NULL, 0) != 0 || len != sizeof kp)
		return -1.0;
	const long page = sysconf(_SC_PAGESIZE);
	if (page <= 0)
		return -1.0;
	return (double)kp.ki_rssize * (double)page / (1024.0 * 1024.0);
#else
	FILE *f = fopen("/proc/self/statm", "r");
	if (!f)
		return -1.0;
	long size = 0, resident = 0;
	const int got = fscanf(f, "%ld %ld", &size, &resident);
	fclose(f);
	const long page = sysconf(_SC_PAGESIZE);
	if (got != 2 || page <= 0)
		return -1.0;
	return (double)resident * (double)page / (1024.0 * 1024.0);
#endif
}

/* ---- the threads the process runs of its own -----------------------------
 *
 * One count for the process, moved where each thread begins and ends: the
 * library's by its trampolines (thread.h), the program's by the two calls
 * below. A driver's threads are neither, so none is counted -- a Vulkan
 * device alone starts a dozen in a process that runs one of its own, and
 * the process's total would read as the program's. Counted rather than
 * asked of the system, so every system answers alike -- /proc's comm and a
 * thread's description name a driver's threads by conventions no two
 * systems keep the same. */
static FnlAtomicU32 threads_live;

void fnl_thread_count_started(void)
{
	fnl_atomic_add_u32(&threads_live, 1);
}

void fnl_thread_count_ended(void)
{
	/* One less than none: fnl_atomic_add_u32() wraps, and fnl_threads_live()
	 * reads a wrapped count as none. */
	fnl_atomic_add_u32(&threads_live, (uint32_t)-1);
}

unsigned fnl_threads_live(void)
{
	/* A program's end with no start before it has wrapped the count: read
	 * as none rather than four thousand million. */
	const uint32_t n = fnl_atomic_load_u32(&threads_live);
	return n > (uint32_t)INT32_MAX ? 0u : n;
}

void fnl_app_thread_started(void)
{
	fnl_thread_count_started();
}

void fnl_app_thread_ended(void)
{
	fnl_thread_count_ended();
}

/* The threads the process runs of its own: the library's and the
 * program's. */
static double proc_threads(void)
{
	return (double)fnl_threads_live();
}

/* A figure as the draw state carries it: whole units, METRICS_UNKNOWN for
 * none, and clamped below it so a real figure is never read as none. */
static uint32_t met_u32(double v)
{
	if (!(v >= 0.0))
		return METRICS_UNKNOWN;
	if (v >= (double)(METRICS_UNKNOWN - 1u))
		return METRICS_UNKNOWN - 1u;
	return (uint32_t)(v + 0.5);
}

void app_metrics_sample(App *a, double now)
{
	if (!fnl_atomic_load_bool(&a->metrics_shown) || !a->met_fits) {
		/* Hidden, or too large for the window to draw (App::met_fits).
		 * So a panel shown again measures its two shares from then, not
		 * over however long it was hidden, and shows dashes rather than
		 * the figures it was hidden with until its first sample: that is
		 * taken after the frame that shows it, where the window draws. */
		a->met_at = 0.0;
		a->met_cpu_s = -1.0;
		a->met_gpu_at = 0.0;
		a->met_cpu_pm = a->met_ram_mib = a->met_vram_mib = METRICS_UNKNOWN;
		a->met_gpu_pm = a->met_threads = METRICS_UNKNOWN;
		return;
	}
	if (a->met_at > 0.0 && now >= a->met_at &&
		now - a->met_at < METRICS_WINDOW)
		return;
	a->met_at = now;

	/* The share of the machine's cores since the last sample: spread over
	 * every core, so four threads each at 20 % of a core on four cores read
	 * 20 %, not 80 %. Unknown on the first, which has nothing to measure
	 * from, and on the one after a reading the system refused, which
	 * leaves none to measure from either. */
	double cpu, wall;
	if (proc_times(&cpu, &wall)) {
		const bool from = a->met_cpu_s >= 0.0 && wall > a->met_wall_s;
		if (!from || wall - a->met_wall_s >= MET_CPU_SPAN) {
			a->met_cpu_pm = from
				? met_u32(1000.0 * (cpu - a->met_cpu_s) /
						  ((wall - a->met_wall_s) * proc_cores()))
				: METRICS_UNKNOWN;
			a->met_cpu_s = cpu;
			a->met_wall_s = wall;
		}
	} else {
		a->met_cpu_pm = METRICS_UNKNOWN;
		a->met_cpu_s = -1.0;
	}

	/* The share of the GPU's time the window's frames took since the last
	 * sample, every frame read in it -- the ones drawn at rest only to
	 * show the figures too, which fnl_frame_gpu_ms() leaves out: those
	 * are what the window takes of the GPU at rest, and a share from the
	 * frame's figures (its GPU time by fnl_fps()) would stand at the last
	 * moving frames' however long the window rests. Unknown on the first,
	 * as the CPU's is, and after a move to another device
	 * (app_frame_cost_reset()). */
	a->met_gpu_pm = a->met_gpu_at > 0.0 && now > a->met_gpu_at
		? met_u32(1000.0 * (a->met_gpu_s - a->met_gpu_base) /
				  (now - a->met_gpu_at))
		: METRICS_UNKNOWN;
	a->met_gpu_base = a->met_gpu_s;
	a->met_gpu_at = now;
	a->met_ram_mib = met_u32(proc_rss_mib());
	a->met_threads = met_u32(proc_threads());
	double vram = -1.0;
	if (!RENDERER(a)->gpu_memory || !RENDERER(a)->gpu_memory(a, &vram))
		vram = -1.0;
	a->met_vram_mib = met_u32(vram);
}

/* The process's figures on demand, for a caller that asks without the panel:
 * what a round reading the port wants of them (the `process` tool): the
 * memory the panel's Process column shows, and the CPU as a share of one
 * core, where the panel spreads it over the machine's, as the tool has
 * always said it. Its own sample clock, so asking neither takes the
 * panel's figures away nor is taken away by it, and its own place to keep
 * the reading the share is measured from. The GPU memory is not
 * among them: that one is asked of the renderer, which the port's thread may
 * not reach (DESIGN *Moving to another renderer*). */
void app_process_sample(App *a, double now, uint32_t *cpu_pm, uint32_t *ram_mib)
{
	if (a->pp_at > 0.0 && now >= a->pp_at && now - a->pp_at < METRICS_WINDOW) {
		*cpu_pm   = a->pp_cpu_pm;
		*ram_mib  = a->pp_ram_mib;
		return;
	}
	a->pp_at = now;
	double cpu, wall;
	if (proc_times(&cpu, &wall)) {
		const bool from = a->pp_cpu_s >= 0.0 && wall > a->pp_wall_s;
		a->pp_cpu_pm    = from ? met_u32(1000.0 * (cpu - a->pp_cpu_s) /
										 (wall - a->pp_wall_s))
							   : METRICS_UNKNOWN;
		a->pp_cpu_s     = cpu;
		a->pp_wall_s    = wall;
	} else {
		a->pp_cpu_pm = METRICS_UNKNOWN;
		a->pp_cpu_s  = -1.0;
	}
	a->pp_ram_mib = met_u32(proc_rss_mib());
	*cpu_pm       = a->pp_cpu_pm;
	*ram_mib      = a->pp_ram_mib;
}

/* ---- the panel --------------------------------------------------------------
 *
 * The grid, in character cells of the monospaced body face: two columns of
 * MET_ROWS rows, each row a label, a figure right-aligned in a field of its
 * own and a unit, so a column's figures end on one edge whatever they read,
 * and every field as wide as the widest it can hold, so the panel does not
 * breathe as the figures move. */
#define MET_TITLE     "METRICS"
#define MET_FPS_MAX   99999
#define MET_FPS_TEXT  "99999 FPS"
#define MET_LABEL     6       /* "Input " */
#define MET_FIGURE    7       /* "9999.99", "99999.9", "9999999" */
#define MET_UNIT      4       /* " fps", " MiB" */
#define MET_CHIP_CELLS MET_FIGURE
#define MET_CHIP_PAD  6       /* a readout chip's padding, points */
#define MET_CHIP_H    16      /* and its height */
#define MET_UNIT_GAP  6       /* a chip's right edge to its unit */
#define MET_GUTTER    3
#define MET_ROWS      4
#define MET_PAD       16      /* the card's padding, points */
#define MET_MARGIN    16      /* from the presentable area's edges */
#define MET_HEAD_H    25      /* a column heading to its first row */
#define MET_RULE_Y    16      /* a heading's rule below its top */
#define MET_CORNER    18.0f   /* the card's corner radius */
#define MET_SHADOW    6       /* the card's shadow, points below it */
#define MET_FOOT_GAP  20      /* the captions' bottom to the footer's top */
#define MET_KEY_GAP   12      /* the footer chip to its text */

static int met_panel_w(void)
{
	const int adv = text_advance(TEXT_BODY);
	const int head = text_width(MET_TITLE, TEXT_BODY) + 2 * adv +
					 text_width(MET_FPS_TEXT, TEXT_LARGE);
	const int chip = MET_CHIP_CELLS * adv + 2 * MET_CHIP_PAD;
	const int column = MET_LABEL * adv + chip + MET_UNIT_GAP +
					   MET_UNIT * adv;
	const int grid = 2 * column + MET_GUTTER * adv;
	return (head > grid ? head : grid) + 2 * MET_PAD;
}

static int met_panel_h(void)
{
	/* The card's pad, the title's large line and gap, a column heading,
	 * the rows, the two captions, the footer's gap, its text and the
	 * bottom pad. */
	const int line = FONT_LINE_PT[TEXT_BODY];
	return MET_PAD + FONT_LINE_PT[TEXT_LARGE] + 8 + MET_HEAD_H +
		   MET_ROWS * line + 2 * line + MET_FOOT_GAP +
		   text_height(TEXT_BODY) + MET_PAD;
}

/* A figure right-aligned in MET_FIGURE cells, clamped to the largest that
 * fits there at its decimals (0 to 2), or a dash where there is none. */
static void met_format(char out[16], double v, int decimals)
{
	static const double TOP[] = { 9999999.0, 99999.9, 9999.99 };
	if (v < 0.0)
		snprintf(out, 16, "%*s", MET_FIGURE, "-");
	else
		snprintf(out, 16, "%*.*f", MET_FIGURE, decimals,
				 v > TOP[decimals] ? TOP[decimals] : v);
}

/* The panel redraws whenever anything in the frame moves, and its eight
 * figures are latched at METRICS_WINDOW -- so the same value is formatted
 * again on every frame that window spans, eight snprintfs apiece. Kept per
 * row instead, keyed on its label and unit, which are literals and unique
 * among the eight (the two "CPU" rows differ in their unit). Regenerated
 * only when the value or its decimals move. */
#define MET_FIG_ROWS 8

static const char *met_figure(const char *label, const char *unit, double v,
							  int decimals)
{
	static FNL_THREAD_LOCAL struct {
		const char *label, *unit;
		double      v;
		int         decimals;
		char        text[16];
	} memo[MET_FIG_ROWS];
	static FNL_THREAD_LOCAL int used;

	int slot = -1;
	for (int i = 0; i < used && slot < 0; i++)
		if (memo[i].label == label && memo[i].unit == unit)
			slot = i;
	if (slot < 0) {
		/* A row this table has not seen. Eight are drawn, so this is the
		 * first frame; past eight, the first slot is reused, which is a
		 * miss and nothing worse. */
		slot           = used < MET_FIG_ROWS ? used++ : 0;
		memo[slot].label = label;
		memo[slot].unit  = unit;
		memo[slot].v     = -1e300; /* forces the format below */
	}
	if (memo[slot].v != v || memo[slot].decimals != decimals) {
		met_format(memo[slot].text, v, decimals);
		memo[slot].v        = v;
		memo[slot].decimals = decimals;
	}
	return memo[slot].text;
}

/* One row of a column from its left edge: the label grey, the figure bright
 * -- in `fc`, which says something only for the frame's halves and the rate
 * -- and the unit dimmer; a figure not known is a dash as dim as its
 * unit. */
static void met_row(App *a, int x, int y, const char *label, double v,
					int decimals, const float *fc, const char *unit)
{
	const int adv    = text_advance(TEXT_BODY);
	const char *fig = met_figure(label, unit, v, decimals);
	const int chip_x = x + MET_LABEL * adv;
	const int chip_w = MET_CHIP_CELLS * adv + 2 * MET_CHIP_PAD;
	/* The readout in a frame of its own, as the help card's keys are: the
	 * label outside it, the figure and its unit inside. */
	overlay_rect_round(a, chip_x, y - 3, chip_w, MET_CHIP_H, 4.0f,
					   a->pal[COL_BAR_ON]);
	overlay_stroke(a, (float)chip_x + 2.0f, (float)y - 2.5f,
				   (float)(chip_x + chip_w) - 2.0f, (float)y - 2.5f, 1.0f,
				   a->pal[COL_LINE_OFF]);
	text_draw(a, x, y, TEXT_BODY, a->pal[COL_ICON_OFF], label);
	text_draw(a, chip_x + MET_CHIP_PAD, y, TEXT_BODY,
			  v < 0.0 ? a->pal[COL_CTL_DIM] : fc, fig);
	text_draw(a, chip_x + chip_w + MET_UNIT_GAP, y, TEXT_BODY,
			  a->pal[COL_CTL_DIM], unit);
}

/* A draw-state figure in its unit: microseconds as milliseconds, tenths
 * as whole ones; negative for none. */
static double met_value(uint32_t v, uint32_t unknown, double scale)
{
	return v == unknown ? -1.0 : (double)v * scale;
}

FnlResult app_metrics_draw(App *a, const FnlDrawState *ds, int w, int h)
{
	a->met_fits = false;
	if (!ds->metrics)
		return FNL_OK;
	const int pw = met_panel_w(), ph = met_panel_h();
	/* The presentable area's top right, under whatever bar there is; and
	 * nowhere where the window cannot hold it whole, its shadow included. */
	const int x = w - MET_MARGIN - pw, y = ds->bar_h + MET_MARGIN;
	if (x < MET_MARGIN || y + ph + MET_SHADOW > h - MET_MARGIN)
		return FNL_OK;
	a->met_fits = true;

	/* Everything appended so far issued first, so the card's background
	 * covers the caller's glyphs and strokes as well as its rectangles. */
	overlay_flush_rects(a);
	overlay_flush_shapes(a);
	const FnlResult rc = text_end(a);

	const int line = FONT_LINE_PT[TEXT_BODY];
	const int adv = text_advance(TEXT_BODY);
	const int chip_w = MET_CHIP_CELLS * adv + 2 * MET_CHIP_PAD;
	const int column = MET_LABEL * adv + chip_w + MET_UNIT_GAP +
					   MET_UNIT * adv;
	const float *amber = a->pal[COL_MET_HEAD];
	const float *edge = a->pal[COL_LINE_OFF];
	const float *ink = a->pal[COL_ICON_ON];
	const float *dim = a->pal[COL_CTL_DIM];

	/* The card: a shadow a step below it, a rounded panel the picture
	 * shows through, and the amber hairline the help card wears. */
	float shadow[4] = { 0.0f, 0.0f, 0.0f, 0.38f };
	float panel[4] = { a->pal[COL_CTL_BOX][0] * 0.6f,
					   a->pal[COL_CTL_BOX][1] * 0.6f,
					   a->pal[COL_CTL_BOX][2] * 0.6f, 0.94f };
	overlay_rect_round(a, x, y + MET_SHADOW, pw, ph, MET_CORNER, shadow);
	overlay_rect_round(a, x, y, pw, ph, MET_CORNER, panel);

	float amber_clear[4] = { amber[0], amber[1], amber[2], 0.0f };
	const int span = pw / 2 - 20;
	overlay_gradient(a, x + 20, y + 1, span, 2, 0.0f, amber_clear, amber);
	overlay_gradient(a, x + 20 + span, y + 1, span, 2, 0.0f, amber,
					 amber_clear);

	/* The title's mark and the column headings share the same column, so
	 * the card reads as one grid from the heading down. */
	const int left = x + MET_PAD;
	const int right = x + pw - MET_PAD - column;
	int ty = y + MET_PAD;
	overlay_rect_round(a, left, ty, 3, 22, 1.5f, amber);
	text_draw(a, left + 13,
			  ty + text_height(TEXT_LARGE) - text_height(TEXT_BODY),
			  TEXT_BODY, amber, MET_TITLE);

	int fps = ds->fps;
	if (fps < 0)
		fps = 0;
	if (fps > MET_FPS_MAX)
		fps = MET_FPS_MAX;
	char fps_text[16];
	snprintf(fps_text, sizeof fps_text, "%d FPS", fps);
	text_draw(a, x + pw - MET_PAD - text_width(fps_text, TEXT_LARGE), ty,
			  TEXT_LARGE, ink, fps_text);
	ty += FONT_LINE_PT[TEXT_LARGE] + 8;

	/* The two columns' headings: a mark, a name and a hairline, as the
	 * help card's sections are. */
	overlay_rect_round(a, left, ty + 2, 5, 5, 1.5f, amber);
	text_draw(a, left + 13, ty, TEXT_BODY, amber, "FRAME");
	overlay_stroke(a, (float)left, (float)ty + MET_RULE_Y + 0.5f,
				   (float)(left + column), (float)ty + MET_RULE_Y + 0.5f,
				   1.0f, edge);
	overlay_rect_round(a, right, ty + 2, 5, 5, 1.5f, amber);
	text_draw(a, right + 13, ty, TEXT_BODY, amber, "PROCESS");
	overlay_stroke(a, (float)right, (float)ty + MET_RULE_Y + 0.5f,
				   (float)(right + column), (float)ty + MET_RULE_Y + 0.5f,
				   1.0f, edge);
	ty += MET_HEAD_H;

	/* The column rule, dim enough to be structure rather than another
	 * line of the table. */
	float div[4] = { edge[0], edge[1], edge[2], 0.55f };
	const int dx = left + column + (MET_GUTTER * adv) / 2;
	overlay_stroke(a, (float)dx, (float)(ty - MET_HEAD_H - 2), (float)dx,
				   (float)(ty + MET_ROWS * line + 2), 1.0f, div);

	/* What a frame costs: the GPU's time on it and the render thread's,
	 * the slower red and the faster green; then the rate the thread allows,
	 * yellow, and how long input takes to reach the caller. The rate is
	 * made from what a frame costs the thread in all, turn included, where
	 * that is known: its span alone read 1.4 times what was drawn flat out
	 * (DESIGN *The metrics panel*). */
	const double gpu = met_value(ds->cost_gpu_us, COST_UNKNOWN, 1e-3);
	const double cpu = met_value(ds->cost_cpu_us, COST_UNKNOWN, 1e-3);
	const double turn = met_value(ds->cost_turn_us, COST_UNKNOWN, 1e-3);
	const bool both = gpu >= 0.0 && cpu >= 0.0;
	const bool gpu_slow = gpu >= cpu;
	const double thread = turn > cpu ? turn : cpu;
	const double slower = gpu > thread ? gpu : thread;
	const float *plain = a->pal[COL_ICON_ON];
	const float *slow = a->pal[COL_MET_SLOW], *fast = a->pal[COL_CTL_LIVE];
	met_row(a, left, ty, "GPU", gpu, 2,
			!both ? plain : gpu_slow ? slow : fast, "ms");
	met_row(a, left, ty + line, "CPU", cpu, 2,
			!both ? plain : gpu_slow ? fast : slow, "ms");
	met_row(a, left, ty + 2 * line, "Max",
			both && slower > 0.0 ? 1000.0 / slower : -1.0, 0,
			a->pal[COL_MET_RATE], "fps");
	met_row(a, left, ty + 3 * line, "Input",
			met_value(ds->input_lat_us, COST_UNKNOWN, 1e-3), 2, plain, "ms");

	/* What this process takes of the machine. The GPU row is the share of
	 * the GPU's time this program's frames take -- the GPU's time on the
	 * frames read over the sample's window by that window's length, so 100
	 * is the GPU busy with them throughout and other programs' work is not
	 * counted; a dash on a device that times no frame. */
	met_row(a, right, ty, "CPU",
			met_value(ds->met_cpu_pm, METRICS_UNKNOWN, 0.1), 1, plain, "%");
	met_row(a, right, ty + line, "RAM",
			met_value(ds->met_ram_mib, METRICS_UNKNOWN, 1.0), 0, plain,
			"MiB");
	met_row(a, right, ty + 2 * line, "GPU",
			gpu >= 0.0 ? met_value(ds->met_gpu_pm, METRICS_UNKNOWN, 0.1)
					   : -1.0, 1, plain, "%");
	met_row(a, right, ty + 3 * line, "VRAM",
			met_value(ds->met_vram_mib, METRICS_UNKNOWN, 1.0), 0, plain,
			"MiB");
	ty += MET_ROWS * line;

	/* How many threads the program and the library run, so the process's
	 * CPU share above has something to be read against; a driver's are
	 * left out, and the frame's rows are the render thread alone. */
	char threads[32];
	if (ds->met_threads == METRICS_UNKNOWN)
		snprintf(threads, sizeof threads, "threads: -");
	else
		snprintf(threads, sizeof threads, "threads: %u", ds->met_threads);
	text_draw(a, left, ty, TEXT_UI, dim, threads);
	ty += line;

	/* The GPU every GPU figure above is on, cut to the card's width. */
	char name[64];
	fnl_text_elide(name, sizeof name, fnl_gpu_short_name(a),
				   pw - 2 * MET_PAD, TEXT_UI);
	text_draw(a, left, ty, TEXT_UI, dim, name);
	ty += line;

	/* The footer: a rule, the key that closes the card and what it does,
	 * as the help card closes. */
	const int fy = ty + MET_FOOT_GAP;
	overlay_stroke(a, (float)left, (float)fy - 10.5f,
				   (float)(x + pw - MET_PAD), (float)fy - 10.5f, 1.0f,
				   edge);
	uint32_t mods;
	const FnlKey bound = fnl_binding(a, FNL_ACTION_METRICS, &mods);
	if (bound == FNL_KEY_UNKNOWN)
		return rc;
	char key[64];
	snprintf(key, sizeof key, "%s%s%s%s%s", mods & FNL_MOD_CTRL ? "Ctrl+" : "",
			 mods & FNL_MOD_ALT ? "Alt+" : "",
			 mods & FNL_MOD_SHIFT ? "Shift+" : "",
			 mods & FNL_MOD_SUPER ? "Super+" : "", fnl_key_name(bound));
	const int key_w = text_width(key, TEXT_BODY) + 2 * MET_CHIP_PAD;
	const char *hint = "hides this panel";
	const int room = pw - 2 * MET_PAD - key_w - MET_KEY_GAP;
	if (text_width(hint, TEXT_UI) > room)
		hint = "hides";
	const int gap = room - text_width(hint, TEXT_UI);
	const int chip_x = left + (gap > 0 ? gap / 2 : 0);
	overlay_rect_round(a, chip_x, fy - 3, key_w, MET_CHIP_H, 4.0f,
					   a->pal[COL_BAR_ON]);
	overlay_stroke(a, (float)chip_x + 2.0f, (float)fy - 2.5f,
				   (float)(chip_x + key_w) - 2.0f, (float)fy - 2.5f, 1.0f,
				   edge);
	text_draw(a, chip_x + MET_CHIP_PAD, fy, TEXT_BODY, ink, key);
	if (gap >= 0)
		text_draw(a, chip_x + key_w + MET_KEY_GAP, fy, TEXT_UI, dim, hint);
	return rc;
}

/* ---- the public knobs --------------------------------------------------- */

void fnl_set_metrics_panel(FnlApp *app, bool shown)
{
	App *a = (App *)app;
	if (!a)
		return;
	fnl_atomic_store_bool(&a->metrics_shown, shown);
	/* A window at rest draws nothing until something wakes it. */
	fnl_invalidate(app);
}

bool fnl_metrics_panel(const FnlApp *app)
{
	const App *a = (const App *)app;
	return a && fnl_atomic_load_bool(&a->metrics_shown);
}

/* The metrics action's binding with no modifier, so the key acts whatever
 * is held, as it always did. A value outside FnlKey -- a cast, or a key from
 * a newer header -- is refused there and leaves the binding as it was. */
void fnl_set_metrics_key(FnlApp *app, FnlKey key)
{
	(void)fnl_set_binding(app, FNL_ACTION_METRICS, key, 0);
}

FnlKey fnl_metrics_key(const FnlApp *app)
{
	return fnl_binding(app, FNL_ACTION_METRICS, NULL);
}
