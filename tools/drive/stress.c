/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * stress: the round over every environment.
 *
 * The outside half -- the window server's answers, the compositor's
 * picture, a hand that goes through it -- is here (env.[ch]); the library's
 * own checks are `round`'s, driven against the same window over its port
 * (`round --socket --keep-alive`), so the checks round already has are not
 * written a second time. One stress check says that round passed, and
 * its own count is folded into the total.
 *
 *   stress [--variant v] [--capture] [--quiet] [--validation auto|on|off]
 *          [--round <path>] [--list] [<env>...]
 *
 * An environment's name, and as much of `@machine:device` after it as
 * narrows it, selects it; no name selects every place this machine can
 * drive. A place that cannot run is a skip with the reason, not a failure.
 */
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "bare.h"
#include "env.h"
#include "harness.h"
#include "ledger.h"
#include "shot.h"
#include "tree.h"

#define AREA0_W 1280
#define AREA0_H 720
#define BAR_H 34
#define PAUSE 0.3
#define COPIED "fenestal-testbed-copied-this"

static const char *g_variant = "release";
static bool        g_capture;
/* A hand took the input back with the chord: the sweep stops after the
 * round it happened in. */
static bool        g_by_hand;
static const char *g_round_exe;
static char        g_dir[1024];
/* --validation's word, handed on to the library's round, or NULL. */
static const char *g_validation;
/* Environments whose program was started, or was launched and failed: the
 * rounds there were. None at all is neither a pass nor a finding. */
static int         g_rounds;

/* A terminating signal: the round in hand stops between two sections, its
 * program is ended and the desk put back, and the sweep ends with 128 and
 * the signal. Without it a kill leaves the layout, the remap, the program,
 * the forwards and the held input as they stood -- no atexit runs. The
 * library's round, a child, is sent the same. */
static volatile sig_atomic_t g_sig;
static volatile sig_atomic_t g_round_pid;

static void on_signal(int sig)
{
	g_sig = sig;
	if (g_round_pid > 0)
		kill((pid_t)g_round_pid, sig);
}

/* The first line of a program's log that is a checker's report or the
 * validation layer's, or NULL: what `log is clean` failed on. TSan's race
 * is a WARNING and UBSan's a runtime error, and neither changes the exit
 * status by itself, nor does Metal's API validation's `failed assertion`
 * where it is told to log. The table LeakSanitizer prints of the
 * suppressions it used names no sanitizer and is no report. */
static const char *log_complaint(const char *log)
{
	static const char *const REPORTS[] = {
		"ERROR: AddressSanitizer", "WARNING: ThreadSanitizer",
		"runtime error:",          "assertion failed",
		"LeakSanitizer",           "VUID-",
		"Validation Error",        "failed assertion",
	};
	const char *first = NULL;
	for (size_t i = 0; i < sizeof REPORTS / sizeof REPORTS[0]; i++) {
		const char *at = strstr(log, REPORTS[i]);
		if (at && (!first || at < first))
			first = at;
	}
	return first;
}

static double mono(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void nap(double s)
{
	struct timespec ts;
	ts.tv_sec  = (time_t)s;
	ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
	nanosleep(&ts, NULL);
}

static bool near1(double a, double b)
{
	return fabs(a - b) <= 1.5;
}

static State st_of(Env *e)
{
	g_port = env_port(e);
	State s;
	state_now(&s);
	return s;
}

/* How many of the units env_rect() and env_work_area() answer in are one
 * point, which is what the library's own sizes and the port's knob are in: a
 * server's pixels, but for a Mac's agent, which answers in points. */
static double server_per_pt(const Env *e, const State *s)
{
	if (e->agent && !agent_windows_p(e->agent))
		return 1.0;
	return s->scale120 > 0.0 ? s->scale120 / 120.0 : 1.0;
}

/* Whether the window is on the output `name`: 1, 0 on another, and -1 where
 * the port did not say, which is neither. */
static int output_on(Env *e, const char *name)
{
	const char *t  = mcp_call(env_port(e), "state", "{}");
	Str         v  = { 0 };
	int         on = -1;
	if (t && json_str_at(t, "output", &v) && v.p)
		on = output_name_is(v.p, strlen(v.p), name);
	str_free(&v);
	return on;
}

static bool output_named(Env *e, const char *name)
{
	return output_on(e, name) == 1;
}

/* The process's share of one core since the last call, in tenths of a per
 * cent: -1 where the system will not say. */
static int cpu_pm(Env *e)
{
	const char *t = mcp_call(env_port(e), "process", "{}");
	return t ? (int)json_num_at(t, "cpu_pm", -1) : -1;
}

/* Whether the window goes on presenting: its count of frames, asked until
 * it has moved by five. The state's fps is the last drawn frame's, and stays
 * where it was in a window that has stopped. */
static bool draws_on(Env *e, char *info, size_t n)
{
	const double end  = mono() + 6.0 * patience();
	double       was  = -1.0, more = 0.0;
	do {
		const char  *t   = mcp_call(env_port(e), "process", "{}");
		const double now = t ? json_num_at(t, "frames", -1) : -1.0;
		if (now >= 0.0 && was < 0.0)
			was = now;
		else if (now >= 0.0)
			more = now - was;
		if (more >= 5.0)
			break;
		nap(0.3);
	} while (mono() < end && env_alive(e));
	snprintf(info, n, "%.0f frames more", more);
	return env_alive(e) && more >= 5.0;
}

/* The library's own line for a state change, waited for: a transition that
 * never happens costs the timeout, and the check after it fails on the
 * state, as it should. */
static bool transition(Env *e, const char *key)
{
	long m = env_mark(e);
	env_tap(e, key);
	bool got = false;
	const double end = mono() + 4.0 * patience();
	while (mono() < end && !got) {
		env_events(e, 100, NULL);
		const char *since = env_since(e, m);
		if (strstr(since, "EV window"))
			got = true;
	}
	env_quiet(e, PAUSE * patience(), 2.0 * patience());
	return got;
}

/* The share of a row that is white, of the frame the library drew, in the
 * capture's pixels (the grab ring's margin, then window point times scale).
 * The row is the middle of a row of the testbed's picture's squares, an eighth
 * of the picture under the content's middle: the picture is a quarter of the
 * content high, four squares to a side, and its own middle is the border of two
 * rows of them, where the filter leaves no pixel white. */
static double shot_white(Env *e)
{
	State s = st_of(e);
	char  path[1200];
	snprintf(path, sizeof path, "%.900s/%.120s-shot.png", g_dir, env_name(e));
	if (!env_shot(e, path))
		return -1.0;
	Pic pic;
	if (!pic_load(path, &pic))
		return -1.0;
	const double sc = s.scale120 / 120.0;
	const int    y  = (int)(s.margin + (s.content_y + s.content_h / 2.0 +
									   s.content_h / 32.0) *
									  sc);
	const double share = pic_white_share(&pic, y);
	pic_free(&pic);
	return share;
}

/* ---- the compositor's titlebar, found by its colour ---------------------- */

/* The bar is authored at 0.16 linear, which is 41 in sRGB, and 31 when the
 * window is not focused; the run has to be as wide as this window, or
 * another window's dark strip answers. */
static bool bar_at(const Pic *pic, int want, int *row)
{
	for (int shade = 41; shade >= 31; shade -= 10)
		for (int y = 0; y < pic->h; y++) {
			const unsigned char *p =
				pic->p + (size_t)y * (size_t)pic->w * 3;
			int run = 0, best = 0;
			for (int x = 0; x < pic->w; x++) {
				const unsigned char *q = p + (size_t)x * 3;
				const bool match =
					abs((int)q[0] - shade) <= 2 &&
					abs((int)q[1] - shade) <= 2 &&
					abs((int)q[2] - shade) <= 6;
				run = match ? run + 1 : 0;
				if (run > best)
					best = run;
			}
			if (best >= want - 8 && best <= want + 8) {
				*row = y;
				return true;
			}
		}
	return false;
}

static int bar_shown(Env *e, bool *found)
{
	*found = false;
	if (!g_capture)
		return 0;
	char path[1200];
	snprintf(path, sizeof path, "%s/%s-bar.png", g_dir, env_name(e));
	if (!env_capture(e, path))
		return 0;
	Pic pic;
	if (!pic_load(path, &pic))
		return 0;
	g_port = env_port(e);
	State s;
	state_now(&s);
	const int want = (int)s.width - 2;
	int       row  = 0;
	*found         = want > 8 && bar_at(&pic, want, &row);
	pic_free(&pic);
	return 1;
}

static bool check_bar(Env *e, const char *what, bool present)
{
	bool found = false;
	if (!bar_shown(e, &found)) {
		check(what, false, "--capture is off or no picture");
		return false;
	}
	return check(what, found == present,
				 present ? "a run is the bar" : "no run is the bar");
}

/* ---- opening ------------------------------------------------------------- */

static void section_opening(Env *e)
{
	section("opening");
	check("the testbed started", env_alive(e), "");
	State s = st_of(e);
	const double end = mono() + 10.0 * patience();
	while (mono() < end && !(s.content_w > 100 && s.content_h > 100)) {
		nap(0.05);
		s = st_of(e);
	}
	check("events reach the harness", s.content_w > 100, s.raw);
	check("the window has a content rectangle",
		  s.content_w > 100 && s.content_h > 100, "size read");
	if (env_has(e, CAP_RESIZABLE)) {
		/* The default, or what of it the screen has room for: a window
		 * opens no larger than its monitor's work area. */
		double   ww = AREA0_W, hh = AREA0_H;
		int      wx = 0, wy = 0;
		unsigned wwid = 0, whid = 0;
		if (env_has(e, CAP_SERVER_RECT) &&
			env_work_area(e, &wx, &wy, &wwid, &whid)) {
			const double k = server_per_pt(e, &s);
			ww             = fmin(ww, (double)wwid / k);
			hh             = fmin(hh, (double)whid / k - BAR_H);
		}
		char info[96];
		snprintf(info, sizeof info, "%.0fx%.0f, %.0fx%.0f wanted",
				 s.content_w, s.content_h, ww, hh);
		check("opens at the default area",
			  near1(s.content_w, ww) && near1(s.content_h, hh), info);
	} else {
		check("opens at the size of its output",
			  near1(s.content_w, s.out_w) &&
				  near1(s.content_h, s.out_h - BAR_H),
			  "area");
	}
}

/* ---- where the window is, and what the manager made of it ---------------- */

static void section_geometry(Env *e)
{
	if (!env_has(e, CAP_SERVER_RECT))
		return;
	section("geometry");
	int      x = 0, y = 0;
	unsigned w = 0, h = 0;
	if (!env_rect(e, &x, &y, &w, &h)) {
		check("the server says where the window is", false, "not read");
		return;
	}
	check("the server says where the window is", w > 100 && h > 100,
		  "rect");
	Mon m;
	if (env_monitor(e, &m)) {
		const bool in = x + (int)w / 2 >= m.x &&
						x + (int)w / 2 < m.x + (int)m.w &&
						y + (int)h / 2 >= m.y &&
						y + (int)h / 2 < m.y + (int)m.h;
		check("the window is on a monitor", in, m.name);
	}
	int wx = 0, wy = 0;
	unsigned ww = 0, wh = 0;
	if (env_work_area(e, &wx, &wy, &ww, &wh))
		check("the window is inside the work area",
			  x >= wx && y >= wy && x + (int)w <= wx + (int)ww &&
				  y + (int)h <= wy + (int)wh,
			  "work area");
	if (env_has(e, CAP_WM_PROPS)) {
		int ext[4] = { 0, 0, 0, 0 };
		if (env_frame_extents(e, ext))
			check("no frame extents are published",
				  !ext[0] && !ext[1] && !ext[2] && !ext[3],
				  "none");
		else
			check("no frame extents are published", false, "not read");
		bool     framed = true;
		unsigned fw = 0, fh = 0;
		if (env_reparented(e, &framed, &fw, &fh))
			check("the manager drew no frame", !framed, "no frame");
		else
			check("the manager drew no frame", false, "not read");
		char inst[64] = "", cls[64] = "";
		if (env_wm_class(e, inst, sizeof inst, cls, sizeof cls))
			check("WM_CLASS is set",
				  !strcmp(inst, "fenestal") && !strcmp(cls, "Fenestal"),
				  cls);
		else
			check("WM_CLASS is set", false, "not read");
	}
}

/* ---- fullscreen ---------------------------------------------------------- */

static void section_fullscreen(Env *e)
{
	if (!env_has(e, CAP_RESIZABLE))
		return;
	section("fullscreen");
	State before = st_of(e);
	const double w0 = before.content_w, h0 = before.content_h;
	transition(e, "F11");
	State s = st_of(e);
	check("F11 goes fullscreen", s.fullscreen, "fs");
	/* The monitor's size where a monitor list is there to ask -- the only
	 * answer on this desk -- and otherwise the output the library names.
	 * The list is the X server's, in its units: the window's pixels where
	 * the window is that server's, and beside a Wayland window XWayland's,
	 * which are the monitor's points times the whole scale XWayland is run
	 * at (6144x3456 for a 4K panel at 125 % beside one at 100 %, GNOME
	 * running it at 2).
	 * So a window the list is not the server of is compared by its points
	 * at each whole multiple, and not by its pixels. */
	Mon        m;
	const bool xwayland = !env_has(e, CAP_SERVER_RECT);
	bool       on_one   = env_monitor(e, &m);
	if (xwayland) {
		/* No rectangle places such a window, and the compositor opened it
		 * where it liked: the library names its output, by the name
		 * XWayland's list has too. */
		Mon       mons[16];
		const int n = env_monitors(e, mons, 16);
		for (int i = 0; i < n; i++)
			if (output_named(e, mons[i].name)) {
				m      = mons[i];
				on_one = true;
			}
	}
	if (on_one && m.w > 100) {
		bool same = near1(s.width, (double)m.w) && near1(s.height, (double)m.h);
		for (int k = 1; xwayland && !same && k <= 4; k++)
			same = near1(s.content_w * k, (double)m.w) &&
				   near1(s.content_h * k, (double)m.h);
		char info[96];
		snprintf(info, sizeof info, "%.0fx%.0f px, %.0fx%.0f pt, list %ux%u",
				 s.width, s.height, s.content_w, s.content_h, m.w, m.h);
		check("fullscreen is the monitor's size", same, info);
	} else if (before.out_w > 100)
		check("fullscreen is the output's size",
			  near1(s.content_w, before.out_w) &&
				  near1(s.content_h, before.out_h),
			  "size");
	if (g_capture)
		check_bar(e, "no titlebar on screen while fullscreen", false);
	transition(e, "F11");
	s = st_of(e);
	check("F11 leaves fullscreen", !s.fullscreen, "fs");
	check("and the area comes back exactly",
		  near1(s.content_w, w0) && near1(s.content_h, h0), "area");
	if (g_capture)
		check_bar(e, "the titlebar is back after fullscreen", true);
	for (int i = 0; i < 3; i++) {
		/* Waited for, as the first pair is: a compositor animates a change
		 * of state, and a key inside the animation is its to drop. */
		transition(e, "F11");
		transition(e, "F11");
	}
	s = st_of(e);
	check("four fullscreen cycles do not drift",
		  near1(s.content_w, w0) && near1(s.content_h, h0), "area");
}

/* ---- a drag by the titlebar, and an edge that resizes -------------------- */

/* Press at one window point, carry the pointer by the delta and let go;
 * the pointer's own travel is the answer, so a bare server's acceleration is
 * measured and not assumed. A Windows agent carries it in the desktop's
 * pixels, which are window points times the scale: unscaled, a drag out at
 * 125% went 120 px and its way back, the window's travel in points, 96. A
 * Mac's are points already. */
static bool drag_at(Env *e, double x0, double y0, double x1, double y1,
					int steps, int *dx, int *dy)
{
	int ax = 0, ay = 0, bx = 0, by = 0;
	const bool physical = e->agent && agent_windows_p(e->agent);
	const double k = physical ? st_of(e).scale120 / 120.0 : 1.0;
	if (!env_move_to(e, x0, y0))
		return false;
	env_pointer(e, &ax, &ay);
	/* Let go whatever fails from here, a press that was only answered late
	 * included: a button left down holds the window server's drag through
	 * every section after this one. */
	if (!env_press(e, true)) {
		(void)env_press(e, false);
		return false;
	}
	nap(0.05);
	const double sx = (x1 - x0) * k / steps, sy = (y1 - y0) * k / steps;
	for (int i = 1; i <= steps; i++) {
		/* Round positions, not steps: the fractional pixels add up. */
		const double mx = physical ? round(i * sx) - round((i - 1) * sx) : sx;
		const double my = physical ? round(i * sy) - round((i - 1) * sy) : sy;
		if (!env_rel(e, mx, my)) {
			(void)env_press(e, false);
			return false;
		}
		nap(0.02);
	}
	nap(0.05);
	if (!env_press(e, false))
		return false;
	env_pointer(e, &bx, &by);
	if (dx)
		*dx = bx - ax;
	if (dy)
		*dy = by - ay;
	return true;
}

/* The titlebar's caption, left of the controls' run: a press on the run is
 * theirs and drags nothing. The figures are the library's own layout. */
static double caption_x(double w)
{
	const double FLOOR_W = 686, BAR_MARGIN = 10, BAR_GRAB = 6;
	const double BAR_TITLE_X = 120, OUTPUT_ROOM = 109;
	double       run_x = w - FLOOR_W + BAR_MARGIN + 1;
	if (w >= FLOOR_W + OUTPUT_ROOM)
		run_x -= OUTPUT_ROOM;
	const double mid = (BAR_GRAB + run_x) / 2;
	return mid < BAR_TITLE_X ? mid : BAR_TITLE_X;
}

/* The window's size asked through the port's knob, in window points, and
 * waited for. The knob is fnl_request_size_pt()'s, which sizes the area
 * under the titlebar: the bar the library draws is taken off first, read as
 * the window less its content, so the window comes out at `w` x `h`. */
static void set_size(Env *e, double w, double h)
{
	const State now = st_of(e);
	const double bar_w =
		now.content_w > 0 ? fmax(0.0, now.window_w - now.content_w) : 0.0;
	const double bar_h =
		now.content_h > 0 ? fmax(0.0, now.window_h - now.content_h) : 0.0;
	char args[96];
	snprintf(args, sizeof args, "{\"size\":{\"w\":%d,\"h\":%d}}",
			 (int)lround(w - bar_w), (int)lround(h - bar_h));
	ask(env_port(e), "window", "%s", args);
	const double end = mono() + 5.0 * patience();
	State        s   = st_of(e);
	while (mono() < end &&
		   (fabs(s.window_w - w) > 2.0 || fabs(s.window_h - h) > 2.0)) {
		nap(0.1);
		s = st_of(e);
	}
}

/* A drag whose pointer travel is aimed by the window's own place: the target
 * is a root point, and a bare server's pointer is warped there a step at a
 * time, so libinput's acceleration is not what the window's travel is
 * measured against. An X window's alone; elsewhere drag_at(), whose travel
 * the compositor maps. */
static bool drag_root(Env *e, double x0, double y0, int tx, int ty, int steps,
					  int *dx, int *dy)
{
	if (!e->x11 || !e->win || !e->remote)
		return false;
	if (!env_move_to(e, x0, y0))
		return false;
	int ax = 0, ay = 0;
	if (!env_pointer(e, &ax, &ay))
		return false;
	if (!env_press(e, true))
		return false;
	nap(0.05);
	for (int i = 1; i <= steps; i++) {
		int      wx = 0, wy = 0;
		unsigned ww = 0, wh = 0;
		if (!env_rect(e, &wx, &wy, &ww, &wh))
			break;
		const int cx = ax + (int)((double)(tx - ax) * i / steps);
		const int cy = ay + (int)((double)(ty - ay) * i / steps);
		if (!x11q_warp(e->x11, e->win, cx - wx, cy - wy))
			break;
		nap(0.03);
	}
	nap(0.05);
	if (!env_press(e, false))
		return false;
	int bx = 0, by = 0;
	env_pointer(e, &bx, &by);
	if (dx)
		*dx = bx - ax;
	if (dy)
		*dy = by - ay;
	return true;
}

/* The bottom-right corner carried by `d` on both axes and let go: a bare
 * server's pointer warped to the root point, a compositor's carried. */
static void corner_by(Env *e, bool warped, int d)
{
	State s = st_of(e);
	if (warped) {
		int      x = 0, y = 0;
		unsigned w = 0, h = 0;
		if (env_rect(e, &x, &y, &w, &h))
			(void)drag_root(e, s.window_w - 3, s.window_h - 3,
							x + (int)w - 3 + d, y + (int)h - 3 + d, 6, NULL,
							NULL);
	} else {
		(void)drag_at(e, s.window_w - 3, s.window_h - 3, s.window_w - 3 + d,
					  s.window_h - 3 + d, 6, NULL, NULL);
	}
}

/* Eight resizes back to back -- a swapchain rebuilt per configure is what
 * that stresses -- and then the window's own pixels: "alive" is also true of
 * a window showing a frame from three sizes ago, which leaves the rest of the
 * window black. The window's own pixels are the X server's to give. */
static void resize_fill(Env *e, bool warped)
{
	if (!env_has(e, CAP_READ_PIXELS))
		return;
	/* Ending on a growth, which is what an old frame does not cover: after
	 * a shrink every earlier one is as large as the window or larger. */
	for (int i = 0; i < 8; i++) {
		corner_by(e, warped, i % 2 ? 40 : -40);
		env_quiet(e, 0.15, 1.0);
	}
	env_quiet(e, PAUSE, 2.0 * patience());
	check("alive after eight resizes", env_alive(e), "");
	const State  s   = st_of(e);
	const double g   = s.scale120 / 120.0;
	const double blk = env_black_pct(e, (int)(BAR_H * g) + 2, (int)(40 * g));
	char         info[64];
	snprintf(info, sizeof info, "%.0f%% of what it grew by is black", blk);
	if (blk < 0.0)
		na("the frame fills the window after a resize",
		   "the window's pixels could not be read");
	else
		check("the frame fills the window after a resize", blk < 40.0, info);
}

static void section_drag(Env *e)
{
	if (!env_has(e, CAP_SERVER_RECT))
		return;
	section("drag");
	int      x0 = 0, y0 = 0;
	unsigned w0 = 0, h0 = 0;
	if (!env_rect_still(e, &x0, &y0, &w0, &h0)) {
		check("the titlebar drags the window", false, "no rect");
		return;
	}
	State        s = st_of(e);
	const double g = s.scale120 / 120.0;
	/* The caption, left of the controls' run. */
	const double cx = caption_x(s.window_w);
	int          pdx = 0, pdy = 0;
	env_focus(e);
	const int start_x = x0 + (int)(cx * g), start_y = y0 + (int)(17 * g);
	/* A bare X server's alone: a laptop's pointer is its agent's, whose
	 * relative motion is not libinput's. */
	const bool warped = e->remote && e->x11 != NULL;
	bool       dragged =
		warped ? drag_root(e, cx, 17, start_x + (int)(120 * g),
						   start_y + (int)(80 * g), 24, &pdx, &pdy)
			   : drag_at(e, cx, 17, cx + 120, 17 + 80, 24, &pdx, &pdy);
	if (!dragged) {
		check("the titlebar drags the window", false, "no hand");
		return;
	}
	env_quiet(e, PAUSE, 2.0);
	int      x1 = 0, y1 = 0;
	unsigned w1 = 0, h1 = 0;
	env_rect_still(e, &x1, &y1, &w1, &h1);
	const int wdx = x1 - x0, wdy = y1 - y0;
	char      info[128];
	snprintf(info, sizeof info, "window %+d,%+d pointer %+d,%+d", wdx, wdy,
			 pdx, pdy);
	/* This desk's portal moves land in the application on the next frame,
	 * and the X pointer behind it is read a beat later: the commanded delta
	 * is what the window got. A bare server's pointer is read at once, so
	 * its acceleration is measured instead. */
	const int cdx = (int)(120 * g), cdy = (int)(80 * g);
	const bool follows =
		e->remote ? (wdx || wdy) && abs(wdx - pdx) <= 12 &&
						abs(wdy - pdy) <= 12
				  : abs(wdx - cdx) <= 15 && abs(wdy - cdy) <= 15;
	check("the titlebar drags the window", follows, info);
	check("dragging does not resize", w1 == w0 && h1 == h0, info);
	/* Back where the pointer started its carry: a bare server warps there,
	 * a compositor's drag is carried back by what the window went. */
	if (warped)
		(void)drag_root(e, cx, 17, start_x, start_y, 24, NULL, NULL);
	else
		drag_at(e, cx, 17, cx - (double)wdx / g, 17 - (double)wdy / g, 24,
				NULL, NULL);
	env_quiet(e, PAUSE, 2.0);
	int      x2 = 0, y2 = 0;
	unsigned w2 = 0, h2 = 0;
	env_rect_still(e, &x2, &y2, &w2, &h2);
	snprintf(info, sizeof info, "%d,%d -> %d,%d", x0, y0, x2, y2);
	check("and back", abs(x2 - x0) <= 20 && abs(y2 - y0) <= 20, info);
	(void)w2;
	(void)h2;

	/* The bottom-right corner, held and carried out. A bare window has no
	 * manager's edge; this is the X11 one's own. */
	if (env_has(e, CAP_EDGE_RESIZE)) {
		unsigned ww = 0, hh = 0;
		int      wxr = 0, wyr = 0;
		env_rect(e, &wxr, &wyr, &ww, &hh);
		/* Room for the corner to move into: on a display the window fills,
		 * it has nowhere to go, so the window is taken in first -- the
		 * port's size knob. */
		State        sized = st_of(e);
		const double ow    = sized.window_w, oh = sized.window_h;
		bool         took  = false;
		int          wx = 0, wy = 0;
		unsigned     waw = 0, wah = 0;
		const double per = server_per_pt(e, &sized);
		if (env_work_area(e, &wx, &wy, &waw, &wah) &&
			(((double)ww + 200.0 * per > (double)waw) ||
			 ((double)hh + 150.0 * per > (double)wah))) {
			/* In points, as the knob takes them and the corner is carried. */
			double nw = fmin(800.0, (double)waw / per - 200.0);
			double nh = fmin(600.0, (double)wah / per - 150.0);
			if (nw < 686.0)
				nw = 686.0;
			if (nh < 200.0)
				nh = 200.0;
			set_size(e, nw, nh);
			took = true;
			env_rect_still(e, &wxr, &wyr, &ww, &hh);
		}
		State        corner = st_of(e);
		const double ex = corner.window_w - 3, ey = corner.window_h - 3;
		/* The corner's place on the screen before the drag: what the way
		 * back aims at, a bare server warping there. */
		const int cxr = wxr + (int)ww - 3, cyr = wyr + (int)hh - 3;
		int       gx = 0, gy = 0;
		const bool resized =
			warped ? drag_root(e, ex, ey, cxr + (int)(120 * g),
							   cyr + (int)(90 * g), 20, &gx, &gy)
				   : drag_at(e, ex, ey, ex + 120, ey + 90, 20, &gx, &gy);
		if (resized)
			env_quiet(e, PAUSE, 2.0);
		unsigned w3 = 0, h3 = 0;
		env_rect_still(e, NULL, NULL, &w3, &h3);
		const int grow_x = (int)w3 - (int)ww;
		const int grow_y = (int)h3 - (int)hh;
		snprintf(info, sizeof info, "grew %+d,%+d pointer %+d,%+d", grow_x,
				 grow_y, gx, gy);
		const int cex = (int)(120 * g), cey = (int)(90 * g);
		const bool grew = e->remote
							  ? grow_x > 10 && grow_y > 10 &&
									abs(grow_x - gx) <= 14 &&
									abs(grow_y - gy) <= 14
							  : abs(grow_x - cex) <= 20 &&
									abs(grow_y - cey) <= 20;
		check("the bottom-right edge resizes", grew, info);
		{
			/* The corner the window has now, in points, and back by what it
			 * grew in pixels. */
			State        s3 = st_of(e);
			const double sc = s3.scale120 / 120.0;
			if (warped)
				(void)drag_root(e, s3.window_w - 3, s3.window_h - 3, cxr,
								cyr, 20, NULL, NULL);
			else
				drag_at(e, s3.window_w - 3, s3.window_h - 3,
						s3.window_w - 3 - (double)grow_x / sc,
						s3.window_h - 3 - (double)grow_y / sc, 20, NULL,
						NULL);
		}
		env_quiet(e, PAUSE, 2.0);
		unsigned w4 = 0, h4 = 0;
		env_rect_still(e, NULL, NULL, &w4, &h4);
		check("and back from it",
			  abs((int)w4 - (int)ww) <= 20 && abs((int)h4 - (int)hh) <= 20,
			  "size");
		resize_fill(e, warped);
		if (took) {
			set_size(e, ow, oh);
			env_rect_still(e, NULL, NULL, &ww, &hh);
		}
	}
}

/* The window's size once it has stopped changing: half a second the same, or
 * five seconds (stretched) gone. */
static State size_quiet(Env *e)
{
	State        s     = st_of(e);
	const double end   = mono() + 5.0 * patience();
	double       since = mono();
	while (mono() < end && mono() - since < 0.5) {
		nap(0.1);
		const State t = st_of(e);
		if (!near1(t.window_w, s.window_w) || !near1(t.window_h, s.window_h))
			since = mono();
		s = t;
	}
	return s;
}

/* ---- the size floor ------------------------------------------------------ */

/* A size asked below the floor stops at it, and so does a hand that carries
 * the corner past it: the floor is the controls' run, which the library
 * keeps whole (DECO_MIN_W and the run beside it), and it is read here from
 * the first answer rather than kept as a figure the run's width changes. A
 * bare X server's drag moves in a step of its own (x11.c's
 * MANUAL_WIDTH_STEP), which is the drag's tolerance everywhere. */
static void section_floor(Env *e)
{
	if (!env_has(e, CAP_RESIZABLE))
		return;
	section("the size floor");
	const State  s0 = size_quiet(e);
	const double ow = s0.window_w, oh = s0.window_h;
	ask(env_port(e), "window", "{\"size\":{\"w\":200,\"h\":100}}");
	const State  f  = size_quiet(e);
	const double fw = f.window_w, fh = f.window_h;
	char         info[96];
	snprintf(info, sizeof info, "asked 200x100, got %.0fx%.0f", fw, fh);
	check("a size asked below the floor stops at it",
		  fw > 200.0 && fh > 100.0 && fw <= ow + 1.5, info);
	set_size(e, ow, oh);
	if (!env_has(e, CAP_EDGE_RESIZE) || !env_has(e, CAP_SERVER_RECT))
		return;
	/* The corner carried to the window's own left edge, inside the window,
	 * so that no screen has to have room for it. */
	State        s  = st_of(e);
	const double g  = s.scale120 / 120.0;
	const bool   warped = e->remote && e->x11 != NULL;
	int          x = 0, y = 0;
	unsigned     w = 0, h = 0;
	if (!env_rect(e, &x, &y, &w, &h)) {
		check("a hand stops at the floor", false, "no rect");
		return;
	}
	/* The corner the hand takes must be on a screen: a window as wide as
	 * its monitor, a few pixels off it after the drag section's way back
	 * (the Pi's 1024, at x 9, 2026-12-02), has it where no pointer goes.
	 * And in the work area, where there is one: a corner behind a taskbar
	 * is the taskbar's to press (schenker's at 125%, the window's bottom
	 * at 1043 of 1080, 2026-12-13). */
	Mon      m;
	int      ax = 0, ay = 0;
	unsigned aw = 0, ah = 0;
	if (env_monitor(e, &m) && m.w > 0 && m.h > 0) {
		int right = m.x + (int)m.w, bottom = m.y + (int)m.h;
		if (env_work_area(e, &ax, &ay, &aw, &ah) && aw > 0 && ah > 0) {
			if (ax + (int)aw < right)
				right = ax + (int)aw;
			if (ay + (int)ah < bottom)
				bottom = ay + (int)ah;
		}
		const int over_x = x + (int)w - right;
		const int over_y = y + (int)h - bottom;
		if ((over_x > 0 || over_y > 0) &&
			env_move_window_by(e, over_x > 0 ? -over_x : 0,
							   over_y > 0 ? -over_y : 0))
			(void)env_rect(e, &x, &y, &w, &h);
	}
	/* A compositor's carry is in its own units, which need not be points:
	 * carried past the left edge, as far again, the floor is met whatever
	 * they are. */
	if (warped)
		(void)drag_root(e, s.window_w - 3, s.window_h - 3,
						x + (int)(40 * g), y + (int)h - 3, 20, NULL, NULL);
	else
		(void)drag_at(e, s.window_w - 3, s.window_h - 3, -s.window_w / 2,
					  s.window_h - 3, 20, NULL, NULL);
	const State least = size_quiet(e);
	snprintf(info, sizeof info, "%.0f wide, the floor %.0f", least.window_w,
			 fw);
	check("a hand stops at the floor",
		  fabs(least.window_w - fw) <= 16.0 / g + 2.0, info);
	set_size(e, ow, oh);
	s = st_of(e);
	snprintf(info, sizeof info, "%.0fx%.0f, was %.0fx%.0f", s.window_w,
			 s.window_h, ow, oh);
	check("and the size comes back from it",
		  near1(s.window_w, ow) && near1(s.window_h, oh), info);
}

/* ---- the grab ring ------------------------------------------------------- */

/* The transparent margin outside the window, which is the Wayland backend's
 * resize edge (deco_margin()): a point in it is past the window's size in
 * window points. The corner held there and carried in, then back out by what
 * it shrank. Inward because a Wayland client is never told where its window
 * is, so nothing can ask for room beyond it: carried out, a corner weston
 * had placed 28 points above the panel's bottom grew by that and stopped,
 * the pointer at the edge (2026-12-06). Carried in, the hand goes no
 * further than the corner it pressed. The hand moves in window points
 * (env_drag()). */
static void section_ring(Env *e)
{
	if (!env_has(e, CAP_GRAB_RING) || !env_has(e, CAP_RESIZABLE))
		return;
	section("the grab ring");
	const State  s0 = size_quiet(e);
	const double g  = s0.scale120 / 120.0;
	const double in = s0.margin / g / 2.0;
	if (in < 1.0) {
		na("the corner of the grab ring resizes", "no ring around the window");
		return;
	}
	/* A compositor that imposed its own decorations draws its border where
	 * the ring is, and a press there is its own resize or nothing: sway on
	 * fpbox took one and not the next (2026-12-02). */
	{
		Str        gl  = { 0 };
		env_log(e, &gl);
		const bool ssd = gl.p &&
			strstr(gl.p, "the compositor imposed server-side decorations");
		str_free(&gl);
		if (ssd) {
			na("the corner of the grab ring resizes",
			   "the compositor's own border lies over the ring");
			return;
		}
	}
	const double x0 = s0.window_w + in, y0 = s0.window_h + in;
	if (!env_drag(e, x0, y0, x0 - 120, y0 - 90, 12)) {
		check("the corner of the grab ring resizes", false, "no hand");
		return;
	}
	const State  s1 = size_quiet(e);
	const double gx = s1.window_w - s0.window_w;
	const double gy = s1.window_h - s0.window_h;
	char         info[96];
	snprintf(info, sizeof info, "shrank %+.0f,%+.0f for -120,-90", gx, gy);
	check("the corner of the grab ring resizes", gx < -60.0 && gy < -40.0,
		  info);
	const double x1 = s1.window_w + in, y1 = s1.window_h + in;
	(void)env_drag(e, x1, y1, x1 - gx, y1 - gy, 12);
	const State s2 = size_quiet(e);
	snprintf(info, sizeof info, "%.0fx%.0f, was %.0fx%.0f", s2.window_w,
			 s2.window_h, s0.window_w, s0.window_h);
	check("and back from it",
		  fabs(s2.window_w - s0.window_w) <= 20.0 &&
			  fabs(s2.window_h - s0.window_h) <= 20.0,
		  info);
	/* Whatever the hand left, the size the sections after expect. */
	set_size(e, s0.window_w, s0.window_h);
}

/* ---- minimize, and the way back ------------------------------------------ */

static void section_minimize(Env *e)
{
	if (!env_has(e, CAP_UNMINIMIZE) || !env_has(e, CAP_SERVER_RECT))
		return;
	section("minimize");
	Ctl c[CTL_MAX];
	int  n = controls_get(env_port(e), c, CTL_MAX);
	const Ctl *min = ctl_by_name(c, n, "minimize");
	if (!min) {
		check("the minimize button minimizes", false, "no button");
		return;
	}
	g_port = env_port(e);
	(void)cpu_pm(e); /* the sample's start */
	click_ctl(env_port(e), min);
	const double end = mono() + 4.0 * patience();
	while (mono() < end && !env_minimized(e))
		nap(0.05);
	check("the minimize button minimizes", env_minimized(e), "hidden");
	/* A hidden window that has stopped drawing costs almost nothing; the
	 * frame rate is a presentation count and a minimized window on X11 may
	 * still be handed frames, so CPU is what says it stopped. */
	nap(2.0);
	double end2 = mono() + 5.0 * patience();
	int    cpu  = cpu_pm(e);
	while (mono() < end2 && cpu > 8) {
		nap(0.2);
		cpu = cpu_pm(e);
	}
	char cpuinfo[32];
	snprintf(cpuinfo, sizeof cpuinfo, "%.1f%% of a core", (double)cpu / 10.0);
	check("a minimized window draws nothing", cpu >= 0 && cpu <= 8, cpuinfo);
	if (env_unminimize(e)) {
		check("and it comes back when activated", !env_minimized(e),
			  "shown");
		char info[64];
		const bool drawn = draws_on(e, info, sizeof info);
		check("and draws again", drawn, info);
	} else {
		check("and it comes back when activated", false, "not back");
	}
}

/* ---- text entry, and the layouts it types through ------------------------ */

/* `needle` in the first `len` bytes of `p`, and not anywhere later. */
static bool line_has(const char *p, size_t len, const char *needle)
{
	const size_t n = strlen(needle);
	for (size_t i = 0; i + n <= len; i++)
		if (!memcmp(p + i, needle, n))
			return true;
	return false;
}

/* The characters typed since `mark`: each `text U+XXXX ...` echo line's
 * codepoint, in the order they arrived. */
static int typed_since(Env *e, long mark, unsigned *out, int max)
{
	const char *s = env_since(e, mark);
	int         n = 0;
	for (const char *p = s; *p;) {
		const char  *nl  = strchr(p, '\n');
		const size_t len = nl ? (size_t)(nl - p) : strlen(p);
		if (len > 11 && !strncmp(p, "EV text U+", 10)) {
			char        hex[8];
			size_t      k = 0;
			const char *h = p + 10;
			while (k < sizeof hex - 1 && h < p + len &&
				   ((*h >= '0' && *h <= '9') || (*h >= 'A' && *h <= 'F')))
				hex[k++] = *h++;
			hex[k] = '\0';
			if (k && n < max)
				out[n++] = (unsigned)strtoul(hex, NULL, 16);
		}
		p = nl ? nl + 1 : p + len;
	}
	return n;
}

/* A key that types, waited for by its text and then by a quiet echo: a quiet
 * spell alone ends before a slow machine's text arrives (fpbox's KMS copy
 * path, 2026-12-02: Shift's S read as the Space after it). */
static void typed_wait(Env *e, long mark)
{
	unsigned     got[8];
	const double end = mono() + 3.0 * patience();
	while (!typed_since(e, mark, got, 8) && mono() < end)
		env_events(e, 50, NULL);
	env_quiet(e, PAUSE * patience(), 2.0 * patience());
}

static const char *show_cps(const unsigned *cs, int n, char *buf, size_t cap)
{
	size_t at = 0;
	buf[0]    = '\0';
	for (int i = 0; i < n; i++) {
		const int w = snprintf(buf + at, at < cap ? cap - at : 0, "%sU+%04X",
							   i ? " " : "", cs[i]);
		if (w < 0 || (size_t)w >= (at < cap ? cap - at : 0))
			break;
		at += (size_t)w;
	}
	if (!n)
		snprintf(buf, cap, "none");
	return buf;
}

/* The first two lines that are a key or a text event: the key arrives before
 * what it typed. */
static bool key_then_text(Env *e, long mark)
{
	const char *s  = env_since(e, mark);
	int         n  = 0;
	bool        ok = false;
	for (const char *p = s; *p && n < 2;) {
		const char  *nl  = strchr(p, '\n');
		const size_t len = nl ? (size_t)(nl - p) : strlen(p);
		const bool   key = len >= 7 && !strncmp(p, "EV key ", 7);
		const bool   txt = len >= 8 && !strncmp(p, "EV text ", 8);
		if (key || txt) {
			if ((n == 0 && key) || (n == 1 && txt))
				ok = true;
			else
				ok = false;
			n++;
			if (n == 1 && !key)
				return false;
		}
		p = nl ? nl + 1 : p + len;
	}
	return n == 2 && ok;
}

/* The last composition's text at or before the end of the log: the string
 * `fnl_compose_text()` handed the port, or the empty string for a
 * composition that has ended. False where none was ever reported. */
static bool compose_last(Env *e, char *out, size_t n)
{
	const char *s    = env_since(e, 0);
	bool        seen = false;
	for (const char *p = s; *p;) {
		const char  *nl  = strchr(p, '\n');
		const size_t len = nl ? (size_t)(nl - p) : strlen(p);
		if (len > 12 && !strncmp(p, "EV compose ", 11)) {
			const char *q = p + 11;
			while (q < p + len && *q >= '0' && *q <= '9')
				q++;
			if (q < p + len && *q == ' ')
				q++;
			const char *bar = strstr(q, " | ");
			if (bar && bar > p + len)
				bar = NULL;
			const size_t take =
				bar ? (size_t)(bar - q) : (size_t)((p + len) - q);
			snprintf(out, n, "%.*s", (int)take, q);
			seen = true;
		}
		p = nl ? nl + 1 : p + len;
	}
	return seen;
}

static int compose_events(Env *e, long mark)
{
	const char *s = env_since(e, mark);
	int         n = 0;
	for (const char *p = s; *p;) {
		const char  *nl = strchr(p, '\n');
		const size_t len = nl ? (size_t)(nl - p) : strlen(p);
		if (len >= 11 && !strncmp(p, "EV compose ", 11))
			n++;
		p = nl ? nl + 1 : p + len;
	}
	return n;
}

static void type_key(Env *e, const char *key)
{
	env_tap(e, key);
	env_quiet(e, PAUSE * patience(), 3.0 * patience());
}

/* Modifier held, key tapped, modifier let go, whatever it typed drained. */
static void chord(Env *e, const char *mod, const char *key)
{
	env_key(e, mod, true);
	env_tap(e, key);
	env_key(e, mod, false);
	env_quiet(e, PAUSE * patience(), 3.0 * patience());
}

/* ---- the German layouts -------------------------------------------------- */

typedef struct {
	const char *m1, *k1; /* the first stroke's modifier, if any, and key */
	const char *m2, *k2; /* the second stroke, or k2 NULL */
	unsigned    want[2];
	int         nwant;
} KCase;

static const KCase DE_KEYS[] = {
	{ NULL, "Y", NULL, NULL, { 0x7A }, 1 },
	{ NULL, "Z", NULL, NULL, { 0x79 }, 1 },
	{ NULL, "Minus", NULL, NULL, { 0xDF }, 1 },
	{ NULL, "Semicolon", NULL, NULL, { 0xF6 }, 1 },
	{ NULL, "Apostrophe", NULL, NULL, { 0xE4 }, 1 },
	{ NULL, "LBracket", NULL, NULL, { 0xFC }, 1 },
	{ "LShift", "Semicolon", NULL, NULL, { 0xD6 }, 1 },
	{ NULL, "IntlBackslash", NULL, NULL, { 0x3C }, 1 },
	{ "LShift", "IntlBackslash", NULL, NULL, { 0x3E }, 1 },
	{ "RAlt", "IntlBackslash", NULL, NULL, { 0x7C }, 1 },
	{ "RAlt", "Q", NULL, NULL, { 0x40 }, 1 },
	{ "RAlt", "E", NULL, NULL, { 0x20AC }, 1 },
	{ "RAlt", "7", NULL, NULL, { 0x7B }, 1 },
	{ "RAlt", "Minus", NULL, NULL, { 0x5C }, 1 },
	{ "LShift", "3", NULL, NULL, { 0xA7 }, 1 },
	{ "LShift", "7", NULL, NULL, { 0x2F }, 1 },
	{ "LShift", "Grave", NULL, NULL, { 0xB0 }, 1 },
};

static const KCase DE_DEAD[] = {
	{ NULL, "Equal", NULL, "E", { 0xE9 }, 1 },
	{ "LShift", "Equal", NULL, "A", { 0xE0 }, 1 },
	{ NULL, "Grave", NULL, "O", { 0xF4 }, 1 },
	{ NULL, "Equal", NULL, "Space", { 0x27 }, 1 },
	{ NULL, "Equal", NULL, "Equal", { 0xB4 }, 1 },
	{ NULL, "Grave", NULL, "Grave", { 0x5E }, 1 },
	{ NULL, "Grave", NULL, "X", { 0x78 }, 1 },
};

/* Under Caps Lock, both layouts alike: a letter's capital, the sharp s's
 * over its question mark included, the small letter with Shift, and a digit
 * and its mark as they are. */
static const KCase DE_CAPS[] = {
	{ NULL, "Y", NULL, NULL, { 0x5A }, 1 },
	{ NULL, "Semicolon", NULL, NULL, { 0xD6 }, 1 },
	{ "LShift", "Semicolon", NULL, NULL, { 0xF6 }, 1 },
	{ NULL, "Minus", NULL, NULL, { 0x1E9E }, 1 },
	{ NULL, "3", NULL, NULL, { 0x33 }, 1 },
	{ "LShift", "3", NULL, NULL, { 0xA7 }, 1 },
};

/* The same keyboard with the accents as spacing characters: the acute and
 * grave key types them at once, and the circumflex key its sign. */
static const KCase DENODEAD_KEYS[] = {
	{ NULL, "Y", NULL, NULL, { 0x7A }, 1 },
	{ NULL, "Z", NULL, NULL, { 0x79 }, 1 },
	{ NULL, "Minus", NULL, NULL, { 0xDF }, 1 },
	{ NULL, "Semicolon", NULL, NULL, { 0xF6 }, 1 },
	{ NULL, "Apostrophe", NULL, NULL, { 0xE4 }, 1 },
	{ NULL, "LBracket", NULL, NULL, { 0xFC }, 1 },
	{ "LShift", "Semicolon", NULL, NULL, { 0xD6 }, 1 },
	{ NULL, "IntlBackslash", NULL, NULL, { 0x3C }, 1 },
	{ "LShift", "IntlBackslash", NULL, NULL, { 0x3E }, 1 },
	{ "RAlt", "IntlBackslash", NULL, NULL, { 0x7C }, 1 },
	{ "RAlt", "Q", NULL, NULL, { 0x40 }, 1 },
	{ "RAlt", "E", NULL, NULL, { 0x20AC }, 1 },
	{ "RAlt", "7", NULL, NULL, { 0x7B }, 1 },
	{ "RAlt", "Minus", NULL, NULL, { 0x5C }, 1 },
	{ "LShift", "3", NULL, NULL, { 0xA7 }, 1 },
	{ "LShift", "7", NULL, NULL, { 0x2F }, 1 },
	{ "LShift", "Grave", NULL, NULL, { 0xB0 }, 1 },
	{ NULL, "Grave", NULL, NULL, { 0x5E }, 1 },
	{ NULL, "Equal", NULL, NULL, { 0xB4 }, 1 },
	{ "LShift", "Equal", NULL, NULL, { 0x60 }, 1 },
	{ NULL, "Equal", NULL, "E", { 0xB4, 0x65 }, 2 },
};

/* One case typed under text entry, the characters it made. */
static bool case_typed(Env *e, const KCase *c, unsigned out[2], int *n)
{
	const long m = env_mark(e);
	if (c->m1)
		env_key(e, c->m1, true);
	env_tap(e, c->k1);
	if (c->m1)
		env_key(e, c->m1, false);
	env_quiet(e, PAUSE * patience(), 3.0 * patience());
	if (c->k2) {
		if (c->m2)
			env_key(e, c->m2, true);
		env_tap(e, c->k2);
		if (c->m2)
			env_key(e, c->m2, false);
		env_quiet(e, PAUSE * patience(), 3.0 * patience());
	}
	*n = typed_since(e, m, out, 2);
	return *n == c->nwant;
}

static const char *case_name(const KCase *c, char *buf, size_t n)
{
	if (c->k2)
		snprintf(buf, n, "%s%s%s %s%s%s", c->m1 ? c->m1 : "",
				 c->m1 ? "+" : "", c->k1, c->m2 ? c->m2 : "",
				 c->m2 ? "+" : "", c->k2);
	else
		snprintf(buf, n, "%s%s%s", c->m1 ? c->m1 : "",
				 c->m1 ? "+" : "", c->k1);
	return buf;
}

/* Every case of a table, those that typed anything else named in `info` with
 * what was wanted, and else how many there were. A dead key left held by a
 * failure is let go with Escape, which takes an accent back. */
static bool cases_typed(Env *e, const KCase *c, int count, char *info,
						size_t n)
{
	size_t at    = 0;
	int    wrong = 0;
	for (int i = 0; i < count && at < n; i++) {
		unsigned got[2];
		int      typed = 0;
		bool     ok    = case_typed(e, &c[i], got, &typed);
		for (int k = 0; ok && k < typed; k++)
			ok = got[k] == c[i].want[k];
		if (ok)
			continue;
		char name[64], want[24] = "";
		case_name(&c[i], name, sizeof name);
		show_cps(c[i].want, c[i].nwant, want, sizeof want);
		at += (size_t)snprintf(info + at, n - at,
							   "%s%s typed wrongly, wanted %s",
							   wrong++ ? "; " : "", name, want);
		env_tap(e, "Escape");
		env_quiet(e, PAUSE, 2.0);
	}
	if (!wrong)
		snprintf(info, n, "%d sequences", count);
	return !wrong;
}

#define CASES(t) (t), (int)(sizeof(t) / sizeof((t)[0]))

/* Every key of the table for the layout the window types through, under text
 * entry -- AltGr and the 102nd key's included -- and again under Caps Lock,
 * and the dead keys composed by the library's table. */
static void known_layout(Env *e)
{
	char layout[64], lvar[64], options[64];
	env_console_keyboard(e, layout, lvar, options);
	const bool german = !strcmp(layout, "de");
	const bool dead   = german && !lvar[0];
	if (!dead && !(german && !strcmp(lvar, "nodeadkeys"))) {
		na("the machine's layout types what its keys say",
		   "no table for the layout it has");
		return;
	}
	char label[160], title[240], info[2048];
	snprintf(label, sizeof label, "%s%s%s%s", layout, lvar[0] ? "(" : "",
			 lvar, lvar[0] ? ")" : "");
	snprintf(title, sizeof title, "the %s layout types what its keys say",
			 label);
	bool ok = dead ? cases_typed(e, CASES(DE_KEYS), info, sizeof info)
				   : cases_typed(e, CASES(DENODEAD_KEYS), info, sizeof info);
	check(title, ok, info);

	env_tap(e, "CapsLock");
	env_quiet(e, PAUSE * patience(), 2.0 * patience());
	ok = cases_typed(e, CASES(DE_CAPS), info, sizeof info);
	env_tap(e, "CapsLock");
	env_quiet(e, PAUSE * patience(), 2.0 * patience());
	check("and its capitals under Caps Lock", ok, info);

	if (!dead) {
		na("and its dead keys compose",
		   "the layout has no dead keys");
		return;
	}
	ok = cases_typed(e, CASES(DE_DEAD), info, sizeof info);
	check("and its dead keys compose", ok, info);
}

/* ---- the desk's own layout, switched through GNOME's settings ------------ */

/* German with its dead keys: the key right of the sharp s is a dead acute,
 * a dead grave with Shift, and E and U are where every Latin layout has
 * them. */
#define DESK_DEAD_LAYOUT "[('xkb', 'de')]"

static bool desk_layout_missing(char *why, size_t n)
{
	why[0] = '\0';
	const char *desk = getenv("XDG_CURRENT_DESKTOP");
	if (!desk || !strstr(desk, "GNOME")) {
		snprintf(why, n, "the desk's layout is switched through GNOME's "
						 "settings");
		return true;
	}
	Str  o  = { 0 };
	int  rc = -1;
	const bool has =
		sh_run("command -v gsettings >/dev/null 2>&1", &o, &rc) && rc == 0;
	str_free(&o);
	if (!has) {
		snprintf(why, n, "no gsettings to switch the desk's layout with");
		return true;
	}
	return false;
}

/* The desk's layouts, as gsettings holds them, and them put: malloc'd into
 * `was`. False where they could not be read, which is never switched
 * without the setting to put back. */
static bool gsettings_get(char **was)
{
	*was = NULL;
	Str  o  = { 0 };
	int  rc = -1;
	if (!sh_run("gsettings get org.gnome.desktop.input-sources sources", &o,
				&rc) ||
		rc != 0) {
		str_free(&o);
		return false;
	}
	while (o.n && (o.p[o.n - 1] == '\n' || o.p[o.n - 1] == '\r'))
		o.p[--o.n] = '\0';
	if (!o.n) {
		str_free(&o);
		return false;
	}
	*was = o.p;
	return true;
}

static bool gsettings_set(const char *value)
{
	char cmd[800];
	snprintf(cmd, sizeof cmd,
			 "gsettings set org.gnome.desktop.input-sources sources \"%s\"",
			 value);
	Str  o  = { 0 };
	int  rc = -1;
	const bool ok = sh_run(cmd, &o, &rc) && rc == 0;
	str_free(&o);
	return ok;
}

/* The user's own layouts, changed under them for the length of a few keys:
 * put back by the code after the checks, and at exit as well, for a round
 * that is killed between the two. */
static char g_desk_was[512];
static bool g_desk_owe;

static void desk_restore(void)
{
	if (g_desk_owe)
		(void)gsettings_set(g_desk_was);
	g_desk_owe = false;
}

static void desk_settle(const char *was)
{
	snprintf(g_desk_was, sizeof g_desk_was, "%s", was);
	g_desk_owe = true;
	atexit(desk_restore);
}

/* ---- the text-entry section ---------------------------------------------- */

static const char *UNBOUND(void)
{
	const char *v = getenv("FNL_NO_INPUT_METHOD");
	return v && strcmp(v, "0") && *v ? "1" : "";
}

static void section_text(Env *e)
{
	if (!env_has(e, CAP_KNOWN_LAYOUT) && !env_has(e, CAP_REMAP_KEY) &&
		!env_has(e, CAP_DEAD_LAYOUT) && !env_has(e, CAP_DESK_LAYOUT) &&
		!env_has(e, CAP_INPUT_METHOD) && !env_has(e, CAP_LAYOUT_GROUPS))
		return;
	section("text entry");
	g_port = env_port(e);
	char info[256];
	unsigned got[8];

	/* F3 is the testbed's switch for it. */
	env_tap(e, "F3");
	State t = st_of(e);
	const double end = mono() + 5.0 * patience();
	while (mono() < end && !t.text_input) {
		nap(0.1);
		t = st_of(e);
	}
	check("text entry is on", t.text_input, "");
	/* The F3's own key events drained, so the mark below starts at the key.
	 * S and not A: macOS delivers every synthesized key but virtual keycode
	 * 0, which is A's place on the board, and no event of it reaches an app
	 * (2026-11-30, schenker's Mac; the agent posts it and nothing arrives). */
	env_quiet(e, PAUSE, 2.0 * patience());

	long m = env_mark(e);
	env_tap(e, "S");
	typed_wait(e, m);
	int      nlow = typed_since(e, m, got, 8);
	unsigned low  = nlow ? got[0] : 0;
	check("a key types one character under text entry", nlow == 1,
		  show_cps(got, nlow, info, sizeof info));
	check("and the key arrives before what it typed", key_then_text(e, m), "");

	m = env_mark(e);
	env_key(e, "LShift", true);
	env_tap(e, "S");
	env_key(e, "LShift", false);
	typed_wait(e, m);
	int      nup = typed_since(e, m, got, 8);
	unsigned up  = nup ? got[0] : 0;
	const bool other = nlow == 1 && nup == 1 && up != low &&
					   ((low >= 'A' && low <= 'Z' ? low + 32 : low) ==
						(up >= 'A' && up <= 'Z' ? up + 32 : up));
	check("Shift types the other case of it", other, "");

	m = env_mark(e);
	env_tap(e, "Space");
	typed_wait(e, m);
	int nsp = typed_since(e, m, got, 8);
	check("Space types a space", nsp == 1 && got[0] == 0x20,
		  show_cps(got, nsp, info, sizeof info));

	m = env_mark(e);
	chord(e, "LCtrl", "S");
	int nctl = typed_since(e, m, got, 8);
	const char *since = env_since(e, m);
	int         nkeys = 0;
	for (const char *p = since; *p;) {
		const char  *nl = strchr(p, '\n');
		const size_t len = nl ? (size_t)(nl - p) : strlen(p);
		if (len >= 7 && !strncmp(p, "EV key ", 7))
			nkeys++;
		p = nl ? nl + 1 : p + len;
	}
	snprintf(info, sizeof info, "%d typed, %d key events", nctl, nkeys);
	check("a key under Ctrl types nothing", nctl == 0 && nkeys >= 4, info);

	/* A held key, which is three different mechanisms: the server's repeat
	 * on X11, the system's on Win32, and a timer of the backend's own on
	 * Wayland because a compositor sends none. */
	m = env_mark(e);
	env_key(e, "S", true);
	nap(e->slow ? 3.0 : 1.5);
	const bool released = env_key(e, "S", false);
	env_quiet(e, PAUSE * patience(), 2.0 * patience());
	since = env_since(e, m);
	int reps = 0, kev = 0;
	for (const char *p = since; *p;) {
		const char  *nl = strchr(p, '\n');
		const size_t len = nl ? (size_t)(nl - p) : strlen(p);
		if (len >= 7 && !strncmp(p, "EV key ", 7)) {
			kev++;
			if (line_has(p, len, " repeat"))
				reps++;
		}
		p = nl ? nl + 1 : p + len;
	}
	unsigned many[128];
	const int nheld = typed_since(e, m, many, 128);
	snprintf(info, sizeof info, "%d repeats, %d typed, %d key events",
			 reps, nheld, kev);
	check("a held key repeats, and types each time",
		  reps >= 3 && nheld == reps + 1 && released, info);

	m = env_mark(e);
	env_tap(e, "Escape");
	env_quiet(e, PAUSE * patience(), 2.0 * patience());
	since = env_since(e, m);
	int esc = 0;
	for (const char *p = since; *p;) {
		const char  *nl = strchr(p, '\n');
		const size_t len = nl ? (size_t)(nl - p) : strlen(p);
		if (len >= 7 && !strncmp(p, "EV key ", 7))
			esc++;
		p = nl ? nl + 1 : p + len;
	}
	check("Escape is only a key while text entry is on",
		  env_alive(e) && esc >= 2, "");

	/* ---- composing: remap-key ------------------------------------------ */

	if (env_has(e, CAP_REMAP_KEY)) {
		/* The library's own: an accent key held, then joined to the
		 * letter after it. No layout here has a dead key, so one is put on
		 * a spare keycode for the duration -- which also asks whether the
		 * environment notices its keymap being changed under it. */
		unsigned save_lo = 0, save_hi = 0;
		const bool had = env_keysyms(e, 97, &save_lo, &save_hi);
		if (!env_set_keysyms(e, 97, 0xFE51, 0xFE57) || !had) {
			check("a dead key types nothing and is reported as held", false,
				  "the keymap would not take a spare key");
		} else {
			char comp[128] = "";
			m              = env_mark(e);
			env_tap_code(e, 89);
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			int          ntyp = typed_since(e, m, got, 8);
			const bool   seen = compose_last(e, comp, sizeof comp);
			check("a dead key types nothing and is reported as held",
				  ntyp == 0 && seen && !strcmp(comp, "\xC2\xB4"),
				  comp);
			m = env_mark(e);
			type_key(e, "E");
			ntyp = typed_since(e, m, got, 8);
			check("and the letter after it arrives accented",
				  ntyp == 1 && got[0] == 0xE9,
				  show_cps(got, ntyp, info, sizeof info));
			compose_last(e, comp, sizeof comp);
			check("and the composition is over", !comp[0], comp);

			m = env_mark(e);
			env_key(e, "LShift", true);
			env_tap_code(e, 89);
			env_key(e, "LShift", false);
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			int nu = 0;
			type_key(e, "U");
			nu = typed_since(e, m, got, 8);
			check("Shift picks the dead key's other accent",
				  nu == 1 && got[0] == 0xFC,
				  show_cps(got, nu, info, sizeof info));

			m = env_mark(e);
			env_tap_code(e, 89);
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			type_key(e, "Space");
			int ns = typed_since(e, m, got, 8);
			check("a dead key and a space type an apostrophe",
				  ns == 1 && got[0] == 0x27,
				  show_cps(got, ns, info, sizeof info));

			m = env_mark(e);
			env_tap_code(e, 89);
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			env_tap_code(e, 89);
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			ns = typed_since(e, m, got, 8);
			check("and the dead key twice the accent itself",
				  ns == 1 && got[0] == 0xB4,
				  show_cps(got, ns, info, sizeof info));

			m = env_mark(e);
			env_tap_code(e, 89);
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			type_key(e, "X");
			int nx = typed_since(e, m, got, 8);
			check("a letter the accent does not go on arrives bare",
				  nx == 1 && (got[0] == 'x' || got[0] == 'X'),
				  show_cps(got, nx, info, sizeof info));
		}
		if (had)
			(void)env_set_keysyms(e, 97, save_lo, save_hi);
	}

	/* ---- composing: the laptops' own layout ---------------------------- */

	if (env_has(e, CAP_DEAD_LAYOUT)) {
		const char *dead_layout = agent_windows_p(e->agent)
								 ? "00020409"
								 : "com.apple.keylayout.USInternational-PC";
		char was[128] = "", hkl[128] = "";
		bool had   = false;
		m          = env_mark(e);
		env_tap(e, "Apostrophe");
		env_quiet(e, PAUSE * patience(), 2.0 * patience());
		int  plain_n = typed_since(e, m, got, 8);
		bool ready   = plain_n > 0 && env_layout_get(e, was, sizeof was);
		/* Loaded, it is taken away again whatever became of the switch;
		 * the agent does that only for a harness that went first. */
		bool loaded = false;
		if (plain_n <= 0) {
			na("a layout switched under the window is typed through",
			   "the desk's layout has a dead key there already");
			env_tap(e, "Space");
		} else if (!ready) {
			check("a layout switched under the window is typed through",
				  false, "the agent did not say the desk's layout");
		} else {
			loaded = env_layout_load(e, dead_layout, hkl, sizeof hkl, &had);
			ready  = loaded && env_layout_switch(e, hkl);
			if (!ready)
				check("a layout switched under the window is typed through",
					  false, "the layout would not be loaded or switched");
		}
		if (ready) {
			/* The keymap's arrival is echoed by nothing, so the key is
			 * asked until it has stopped typing. */
			double dl = mono() + 4.0 * patience();
			while (mono() < dl) {
				m = env_mark(e);
				env_tap(e, "Apostrophe");
				env_quiet(e, PAUSE * patience(), 2.0 * patience());
				if (typed_since(e, m, got, 8) == 0)
					break;
			}
			env_tap(e, "Space");
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			m = env_mark(e);
			env_tap(e, "Apostrophe");
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			int ndk = typed_since(e, m, got, 8);
			char comp[128] = "";
			compose_last(e, comp, sizeof comp);
			check("a layout switched under the window is typed through",
				  ndk == 0, comp);

			m = env_mark(e);
			type_key(e, "E");
			ndk = typed_since(e, m, got, 8);
			check("and the letter after a dead key arrives accented",
				  ndk == 1 && got[0] == 0xE9,
				  show_cps(got, ndk, info, sizeof info));

			m = env_mark(e);
			env_key(e, "LShift", true);
			env_tap(e, "Apostrophe");
			env_key(e, "LShift", false);
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			type_key(e, "U");
			ndk = typed_since(e, m, got, 8);
			/* The other accent the layout puts on the key: grave in the
			 * desk's German, and diaeresis on Windows' US-International,
			 * where Shift is the second dead key rather than the acute's
			 * other case. */
			check("Shift picks the dead key's other accent",
				  ndk == 1 && (got[0] == 0xF9 || got[0] == 0xFC),
				  show_cps(got, ndk, info, sizeof info));

			m = env_mark(e);
			env_tap(e, "Apostrophe");
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			type_key(e, "Space");
			ndk = typed_since(e, m, got, 8);
			check("a dead key and a space type one accent",
				  ndk == 1 && (got[0] == 0xB4 || got[0] == 0x27),
				  show_cps(got, ndk, info, sizeof info));

			m = env_mark(e);
			env_tap(e, "Apostrophe");
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			type_key(e, "X");
			ndk = typed_since(e, m, got, 8);
			check("a letter the accent does not go on arrives after it",
				  ndk == 2 && got[0] == 0x27 &&
					  (got[1] == 'x' || got[1] == 'X'),
				  show_cps(got, ndk, info, sizeof info));
		}
		if (loaded) {
			env_layout_switch(e, was);
			if (!had && strcmp(hkl, was))
				env_layout_drop(e, hkl);
		}
	}

	/* ---- composing: the desk's own layout ------------------------------ */

	if (env_has(e, CAP_DESK_LAYOUT)) {
		char why[200];
		char *was = NULL;
		if (desk_layout_missing(why, sizeof why)) {
			na("a dead key from the desk's own layout", why);
		} else {
			m = env_mark(e);
			env_tap(e, "Equal");
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			int      plain_n  = typed_since(e, m, got, 8);
			const unsigned plain_cp = plain_n ? got[0] : 0;
			if (!plain_n) {
				env_tap(e, "Space");
				na("a dead key from the desk's own layout",
				   "the desk's layout has a dead key there already");
			} else if (!gsettings_get(&was) ||
					   !gsettings_set(DESK_DEAD_LAYOUT)) {
				free(was);
				check("a dead key from the desk's own layout", false,
					  "the desk's layouts could not be switched, so they "
					  "are left as they are");
			} else {
				desk_settle(was);
				/* The keymap's arrival is echoed by nothing, so the key
				 * is asked until it has stopped typing. */
				double dl = mono() + 4.0 * patience();
				while (mono() < dl) {
					m = env_mark(e);
					env_tap(e, "Equal");
					env_quiet(e, PAUSE * patience(), 2.0 * patience());
					if (typed_since(e, m, got, 8) == 0)
						break;
				}
				env_tap(e, "Space");
				env_quiet(e, PAUSE * patience(), 2.0 * patience());
				m = env_mark(e);
				env_tap(e, "Equal");
				env_quiet(e, PAUSE * patience(), 2.0 * patience());
				int ndk = typed_since(e, m, got, 8);
				char comp[128] = "";
				compose_last(e, comp, sizeof comp);
				check("a layout switched on the desk has its dead key",
					  ndk == 0, comp);

				m = env_mark(e);
				type_key(e, "E");
				ndk = typed_since(e, m, got, 8);
				check("and the letter after it arrives accented",
					  ndk == 1 && got[0] == 0xE9,
					  show_cps(got, ndk, info, sizeof info));

				m = env_mark(e);
				env_key(e, "LShift", true);
				env_tap(e, "Equal");
				env_key(e, "LShift", false);
				env_quiet(e, PAUSE * patience(), 2.0 * patience());
				type_key(e, "U");
				ndk = typed_since(e, m, got, 8);
				check("Shift picks the dead key's other accent",
					  ndk == 1 && got[0] == 0xF9,
					  show_cps(got, ndk, info, sizeof info));

				m = env_mark(e);
				env_tap(e, "Equal");
				env_quiet(e, PAUSE * patience(), 2.0 * patience());
				type_key(e, "Space");
				ndk = typed_since(e, m, got, 8);
				check("a dead key and a space type an apostrophe",
					  ndk == 1 && got[0] == 0x27,
					  show_cps(got, ndk, info, sizeof info));
				if (env_has(e, CAP_INPUT_METHOD) && UNBOUND()[0]) {
					/* What is typed is the same either way. */
					Str lg = { 0 };
					check("and it is the library's composer that typed it",
						  env_log(e, &lg) && lg.p &&
							  strstr(lg.p, "input method left unbound"),
						  "by the program's log");
					str_free(&lg);
				}

				desk_restore();
				free(was);
				/* Not merely typing again: the switched layout's dead
				 * key types too, every second strike, with the accent. */
				double back = mono() + 4.0 * patience();
				while (mono() < back) {
					m = env_mark(e);
					env_tap(e, "Equal");
					env_quiet(e, PAUSE * patience(), 2.0 * patience());
					if (typed_since(e, m, got, 8) == plain_n)
						break;
				}
				m = env_mark(e);
				env_tap(e, "Equal");
				env_quiet(e, PAUSE * patience(), 2.0 * patience());
				int nb = typed_since(e, m, got, 8);
				check("and the key types as it did once the layout is back",
					  nb == plain_n && got[0] == plain_cp,
					  show_cps(got, nb, info, sizeof info));
			}
		}
	}

	/* ---- composing: the compositor's input method ---------------------- */

	if (env_has(e, CAP_INPUT_METHOD)) {
		/* Ctrl+Shift+U is the Unicode entry every IBus engine carries, and
		 * it is the one sequence that needs no particular layout: U, the
		 * hex digits, Space. */
		char comp[128] = "";
		m              = env_mark(e);
		env_key(e, "LCtrl", true);
		env_key(e, "LShift", true);
		env_tap(e, "U");
		env_key(e, "LShift", false);
		env_key(e, "LCtrl", false);
		const double im_end = mono() + 1.0;
		while (mono() < im_end && !compose_events(e, m))
			env_events(e, 50, NULL);
		if (!compose_events(e, m)) {
			env_tap(e, "Escape");
			env_quiet(e, PAUSE, 2.0);
			na("the input method composes a character",
			   UNBOUND()[0] ? "FNL_NO_INPUT_METHOD left it unbound"
							: "no input method answered Ctrl+Shift+U on "
							  "this desktop");
		} else {
			env_tap(e, "E");
			env_tap(e, "9");
			const double grow_end = mono() + 2.0 * patience();
			while (mono() < grow_end && compose_events(e, m) < 3)
				env_events(e, 50, NULL);
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			const int grown = compose_events(e, m);
			const int nty   = typed_since(e, m, got, 8);
			snprintf(info, sizeof info, "%d compositions, %d typed", grown,
					 nty);
			check("the input method reports what is being composed",
				  grown >= 3 && nty == 0, info);
			env_tap(e, "Space");
			const double done_end = mono() + 2.0 * patience();
			while (mono() < done_end && !typed_since(e, m, got, 8))
				env_events(e, 50, NULL);
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			const int ndk = typed_since(e, m, got, 8);
			check("the input method composes a character",
				  ndk == 1 && got[0] == 0xE9,
				  show_cps(got, ndk, info, sizeof info));
			compose_last(e, comp, sizeof comp);
			check("and its composition ends with the commit", !comp[0], comp);
			m = env_mark(e);
			type_key(e, "A");
			check("and plain keys type through the layout again",
				  typed_since(e, m, got, 8) == 1, "");
		}
	}

	/* ---- the layout of a machine that has a console -------------------- */

	if (env_has(e, CAP_KNOWN_LAYOUT))
		known_layout(e);

	if (env_has(e, CAP_LAYOUT_GROUPS)) {
		/* A group key, under text entry: the program started with the
		 * console's layout and a second group, Alt+Shift between them. The
		 * Y key typed in each, and the line the backend says at each
		 * switch. */
		Str  lg = { 0 };
		env_log(e, &lg);
		const char *named = NULL;
		if (lg.p)
			for (const char *p = lg.p; *p;) {
				const char *nl = strchr(p, '\n');
				if (!strncmp(p, "KMS: layout ", 12)) {
					named = p;
					break;
				}
				p = nl ? nl + 1 : p + strlen(p);
			}
		bool second_group = false;
		if (named) {
			/* `KMS: layout de,us grp:alt_shift_toggle, ...` */
			const char *comma = strchr(named, ',');
			second_group = comma && !strncmp(comma + 1, "us", 2) &&
						   (comma[3] == ' ' || comma[3] == ',');
		}
		str_free(&lg);
		if (!second_group) {
			na("a group key switches the layout",
			   "the program was given no second group: the console's "
			   "layout has more than one, or is us");
			na("and switches it back", "the same");
		} else {
			unsigned one[4];
			m = env_mark(e);
			env_tap(e, "Y");
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			int first = typed_since(e, m, one, 4);

			env_key(e, "LAlt", true);
			env_tap(e, "LShift");
			env_key(e, "LAlt", false);
			env_quiet(e, PAUSE * patience(), 2.0 * patience());

			m = env_mark(e);
			env_tap(e, "Y");
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			int      oth   = typed_since(e, m, got, 4);
			Str      gl    = { 0 };
			env_log(e, &gl);
			const bool said2 =
				gl.p && strstr(gl.p, "KMS: typing in group 2 of");
			str_free(&gl);
			char a[64], b[64];
			snprintf(info, sizeof info,
					 "Y typed %s, then after Alt+Shift %s",
					 show_cps(one, first, a, sizeof a),
					 show_cps(got, oth, b, sizeof b));
			check("a group key switches the layout",
				  oth == 1 && got[0] == 0x79 && said2, info);

			env_key(e, "LAlt", true);
			env_tap(e, "LShift");
			env_key(e, "LAlt", false);
			env_quiet(e, PAUSE * patience(), 2.0 * patience());

			m = env_mark(e);
			env_tap(e, "Y");
			env_quiet(e, PAUSE * patience(), 2.0 * patience());
			int      back = typed_since(e, m, got, 4);
			Str      gl2  = { 0 };
			env_log(e, &gl2);
			const bool said1 =
				gl2.p && strstr(gl2.p, "KMS: typing in group 1 of");
			str_free(&gl2);
			check("and switches it back",
				  back == first && got[0] == one[0] && said1, "");
		}
	}

	/* Off again: what the leaving section's Escape needs. Waited for, as
	 * on is: an S sent before the F3 is taken types (fpbox's KMS,
	 * 2026-12-02). */
	env_tap(e, "F3");
	{
		State        u    = st_of(e);
		const double uend = mono() + 5.0 * patience();
		while (mono() < uend && u.text_input) {
			nap(0.1);
			u = st_of(e);
		}
	}
	m = env_mark(e);
	type_key(e, "S");
	int ntyp = typed_since(e, m, got, 8);
	env_quiet(e, PAUSE, 2.0);
	const char *sincet = env_since(e, m);
	int         nkeyt  = 0;
	for (const char *p = sincet; *p;) {
		const char  *nl = strchr(p, '\n');
		const size_t len = nl ? (size_t)(nl - p) : strlen(p);
		if (len >= 7 && !strncmp(p, "EV key ", 7))
			nkeyt++;
		p = nl ? nl + 1 : p + len;
	}
	check("and nothing is typed once it is off", ntyp == 0 && nkeyt >= 2, "");
}

/* ---- a display mode, and an output, for the window that is its output ---- */

/* The program's log since a byte offset, the caller's to free, or NULL where
 * nothing has come: the waits below ask it many times a second, so a
 * machine's is fetched from there on and not whole. */
static char *log_after(Env *e, long at)
{
	Str s = { 0 };
	if (!env_log_from(e, at, &s))
		str_free(&s);
	return s.p;
}

/* An output event since `mark` whose last word is `name`: the library's own
 * line that the window has another output (`output <w> <h> pt <name>`) or a
 * list has changed (`outputs <n>`). */
static bool output_event_named(Env *e, long mark, const char *name)
{
	const char *s = env_since(e, mark);
	for (const char *p = s; *p;) {
		const char  *nl  = strchr(p, '\n');
		const size_t len = nl ? (size_t)(nl - p) : strlen(p);
		/* `EV output <w> <h> pt <name> | area ...` */
		if (len > 13 && !strncmp(p, "EV output ", 10)) {
			const char *pt   = p + 10;
			const char *bar  = memchr(p, '|', len);
			const char *stop = bar ? bar : p + len;
			while (pt + 4 <= stop && strncmp(pt, " pt ", 4))
				pt++;
			if (pt + 4 <= stop) {
				pt += 4;
				while (pt < stop && *pt == ' ')
					pt++;
				size_t n = (size_t)(stop - pt);
				while (n && pt[n - 1] == ' ')
					n--;
				if (output_name_is(pt, n, name))
					return true;
			}
		}
		p = nl ? nl + 1 : p + len;
	}
	return false;
}

/* A titlebar list opened, and the controls the port then lists, its rows
 * among them: they are aimed through the port's own rectangles -- the same
 * functions as the draw -- and not at fixed offsets. */
static int list_open(Env *e, const char *box, Ctl *c)
{
	const int  n = controls_get(env_port(e), c, CTL_MAX);
	const Ctl *b = ctl_by_name(c, n, box);
	if (!b)
		return 0;
	click_ctl(env_port(e), b);
	nap(0.6); /* not a double-click on the box */
	return controls_get(env_port(e), c, CTL_MAX);
}

/* The size list's row `row` clicked; false where it has none. */
static bool pick_size(Env *e, int row)
{
	Ctl       c[CTL_MAX];
	const int n = list_open(e, "size", c);
	for (int i = 0, k = 0; i < n; i++)
		if (!strcmp(c[i].name, "size_row") && k++ == row) {
			click_ctl(env_port(e), &c[i]);
			return true;
		}
	return false;
}

/* The output list opened and one of its rows clicked -- `home`'s, or with
 * `away` one the window is not on -- and the window's output waited for. An
 * output row's label is the output's name, and the one in force is ticked.
 * A name spelt as `home` is goes before one it only begins: a Mac calls two
 * monitors of one model "X" and "X (2)". */
static bool pick_output(Env *e, const char *home, bool away)
{
	Ctl        c[CTL_MAX];
	const int  n   = list_open(e, "output", c);
	const Ctl *row = NULL;
	for (int pass = 0; pass < 2 && !row; pass++)
		for (int i = 0; i < n && !row; i++) {
			if (strcmp(c[i].name, "output_row") != 0)
				continue;
			const char *said = c[i].label;
			if (away ? !c[i].on
					 : pass ? output_name_is(said, strlen(said), home)
							: !strcmp(said, home))
				row = &c[i];
		}
	if (!row)
		return false;
	click_ctl(env_port(e), row);
	const double end = mono() + 10.0 * patience();
	while (mono() < end) {
		env_events(e, 100, NULL);
		if (output_on(e, home) == (away ? 0 : 1))
			return true;
	}
	return false;
}

/* The mode a `KMS: <name> at <w>x<h>, ...` line names, waited for after a
 * pick. */
static bool log_mode(Env *e, long at, const char *home, int *w, int *h)
{
	char *s = log_after(e, at);
	bool  ok = false;
	if (s)
		for (const char *p = s; *p;) {
			const char *nl = strchr(p, '\n');
			char        needle[96];
			snprintf(needle, sizeof needle, "KMS: %s at ", home);
			if (!strncmp(p, needle, strlen(needle))) {
				int gw = 0, gh = 0;
				if (sscanf(p + strlen(needle), "%dx%d", &gw, &gh) == 2) {
					*w  = gw;
					*h  = gh;
					ok = true;
				}
			}
			p = nl ? nl + 1 : p + strlen(p);
		}
	free(s);
	return ok;
}

static bool log_wait(Env *e, long at, const char *needle, double seconds)
{
	const double end = mono() + seconds * patience();
	while (mono() < end) {
		char *s = log_after(e, at);
		const bool got = s && strstr(s, needle);
		free(s);
		if (got)
			return true;
		nap(0.1);
	}
	return false;
}

/* The window's output unplugged: the window moves to the other, and the
 * output plugged back is listed again without the window moving; then the
 * other unplugged, and it comes home. Each connector put back to what its
 * cable says whatever happens. */
static bool moved_to(Env *e, const char *name)
{
	const long   m = env_mark(e);
	const double end = mono() + 10.0 * patience();
	while (mono() < end) {
		env_events(e, 100, NULL);
		if (output_event_named(e, m, name))
			break;
	}
	nap(2.0 * patience());
	return output_named(e, name);
}

static void hotplug(Env *e, const char *home, const char *other,
					double area0w, double area0h)
{
	/* The force first, listened for: where the kernel sends nothing for it,
	 * nothing tells the program either, and the section is the kernel's to
	 * say so, not the library's. */
	if (!env_force_output_heard(e, home, "off", 1.5)) {
		env_force_output(e, home, "detect");
		na("an unplugged output sends the window to another",
		   "a forced unplug sends no hotplug uevent on this machine's "
		   "kernel, so nothing tells the program");
		na("and plugged back it is listed again, as the one it was",
		   "the same");
		na("without the window moving", "the same");
		na("the other unplugged, it comes home", "the same");
		return;
	}
	const bool moved = moved_to(e, other);
	char       info[96];
	State      st = st_of(e);
	snprintf(info, sizeof info, "%dx%d", (int)st.content_w, (int)st.content_h);
	check("an unplugged output sends the window to another",
		  moved && env_alive(e), info);
	const long lg = env_log_size(e);
	env_force_output(e, home, "detect");
	/* `again` is the library having found the place it had: without it the
	 * monitor is a new one, and what was asked of the old one is lost. */
	char needle[96];
	snprintf(needle, sizeof needle, "KMS: %s plugged in again", home);
	const bool back = log_wait(e, lg, needle, 10.0);
	check("and plugged back it is listed again, as the one it was", back, "");
	check("without the window moving", output_named(e, other), "");
	if (!env_force_output(e, other, "off")) {
		check("the other unplugged, it comes home", false,
			  "the connector could not be forced");
		(void)env_force_output(e, home, "detect");
		return;
	}
	const bool came = moved_to(e, home);
	st              = st_of(e);
	snprintf(info, sizeof info, "%dx%d", (int)st.content_w, (int)st.content_h);
	check("the other unplugged, it comes home",
		  came && near1(st.content_w, area0w) && near1(st.content_h, area0h),
		  info);
	/* Each put back whatever the one before did. */
	(void)env_force_output(e, home, "detect");
	(void)env_force_output(e, other, "detect");
	nap(2.0 * patience());
	check("and draws on after it all", draws_on(e, info, sizeof info), info);
}

static void section_modes(Env *e)
{
	if (!env_has(e, CAP_DISPLAY_MODES))
		return;
	section("display modes");
	g_port = env_port(e);
	Str  lg = { 0 };
	env_log(e, &lg);
	char home[64] = "", others[128] = "", info[160] = "";
	int  modes    = 0;
	bool found    = false;
	if (lg.p)
		for (const char *p = lg.p; *p;) {
			const char  *nl  = strchr(p, '\n');
			const size_t len = nl ? (size_t)(nl - p) : strlen(p);
			/* KMS: <out> on <node>, <w>x<h> at <hz> Hz, <n> modes on
			 * offer; other outputs: <list> */
			static const char *const PAT[2] = {
				" modes on offer; other outputs: ",
				" mode on offer; other outputs: ",
			};
			const char *at = NULL, *suffix = NULL;
			for (int i = 0; i < 2 && !at; i++) {
				const size_t pl = strlen(PAT[i]);
				for (size_t j = 0; j + pl <= len; j++)
					if (!memcmp(p + j, PAT[i], pl)) {
						at     = p + j;
						suffix = PAT[i];
						break;
					}
			}
			if (at && !strncmp(p, "KMS: ", 5)) {
				const char *sp = memchr(p + 5, ' ', len - 5);
				if (sp) {
					size_t k = (size_t)(sp - (p + 5));
					if (k >= sizeof home)
						k = sizeof home - 1;
					memcpy(home, p + 5, k);
					home[k] = '\0';
				}
				char   num[16] = "";
				size_t k       = 0;
				const char *q  = at;
				while (q > p && q[-1] >= '0' && q[-1] <= '9' && k < 15) {
					q--;
					k++;
				}
				if (k) {
					memcpy(num, q, k);
					num[k] = '\0';
					modes  = atoi(num);
				}
				const char *list = at + strlen(suffix);
				snprintf(others, sizeof others, "%.100s", list);
				/* The line's end, and not the log's: the copy runs to
				 * the next newline at most. */
				char *end = strpbrk(others, "\r\n");
				if (end)
					*end = '\0';
				found = true;
				break;
			}
			p = nl ? nl + 1 : p + len;
		}
	str_free(&lg);
	check("the open line names the modes and the outputs", found, home);
	if (!found)
		return;
	State  s     = st_of(e);
	double area0w = s.content_w, area0h = s.content_h;

	if (modes < 2) {
		na("a display mode picked from the titlebar", "one mode");
	} else {
		long before = env_log_size(e);
		if (!pick_size(e, 1)) {
			check("the second row sets that mode", false, "no list");
		} else {
			char needle[96];
			snprintf(needle, sizeof needle, "KMS: %s at", home);
			const bool set = log_wait(e, before, needle, 10.0);
			nap(2.0 * patience());
			int  mw = 0, mh = 0;
			(void)log_mode(e, before, home, &mw, &mh);
			char said[96];
			snprintf(said, sizeof said, "%dx%d", mw, mh);
			check("the second row sets that mode", set, said);
			check("and the window is still the output's",
				  output_named(e, home) && env_alive(e), home);

			before = env_log_size(e);
			if (!pick_size(e, 0)) {
				check("the first row sets the largest", false, "no list");
			} else {
				const bool set0 = log_wait(e, before, needle, 10.0);
				nap(2.0 * patience());
				int lw = 0, lh = 0;
				(void)log_mode(e, before, home, &lw, &lh);
				s = st_of(e);
				snprintf(said, sizeof said, "%dx%d for %dx%d",
						 (int)s.content_w, (int)s.content_h, lw, lh);
				check("the first row sets the largest",
					  set0 && near1(s.content_w, lw) &&
						  lh - s.content_h > 0 &&
						  lh - s.content_h <= BAR_H + 8,
					  said);
			}
		}
	}

	if (!*others || !strcmp(others, "none")) {
		na("the window moved to another output",
		   "one output connected");
		return;
	}
	const bool moved = pick_output(e, home, true);
	snprintf(info, sizeof info, "%.100s", others);
	check("the output list moves the window", moved, info);
	if (!moved)
		return;
	nap(2.0 * patience());
	const bool drawn = draws_on(e, info, sizeof info);
	check("and it is drawn there", drawn, info);
	const bool back = pick_output(e, home, false);
	nap(2.0 * patience());
	s = st_of(e);
	check("and goes back",
		  back && output_named(e, home) && near1(s.content_w, area0w) &&
			  near1(s.content_h, area0h),
		  home);
	char other[64];
	snprintf(other, sizeof other, "%.63s", others);
	char *comma = strchr(other, ',');
	if (comma)
		*comma = '\0';
	if (env_has(e, CAP_FORCED_HOTPLUG))
		hotplug(e, home, other, area0w, area0h);
	else
		na("the window leaves an output unplugged",
		   "nothing here can unplug one");
}

/* ---- another monitor ----------------------------------------------------- */

/* Until the library names `name` as the window's output, or `seconds`
 * (stretched) have passed. */
static bool on_output_within(Env *e, const char *name, double seconds)
{
	const double end = mono() + seconds * patience();
	while (mono() < end) {
		env_events(e, 100, NULL);
		if (output_named(e, name))
			return true;
	}
	return output_named(e, name);
}

/* The window taken to the other monitor by the window server and back: what
 * has to follow it is the output the library names and its size, the pair a
 * caller filters its size list against. */
static void monitors_moved(Env *e, const Mon *home, const Mon *other)
{
	/* Centre to centre, so the window is wholly on the far screen: which
	 * output a straddling window belongs to is the window server's say. */
	int      wx = home->x, wy = home->y;
	unsigned ww = home->w, wh = home->h;
	(void)env_rect(e, &wx, &wy, &ww, &wh);
	const int dx = other->x + (int)other->w / 2 - (wx + (int)ww / 2);
	const int dy = other->y + (int)other->h / 2 - (wy + (int)wh / 2);
	const State s0 = st_of(e);
	const long  m  = env_mark(e);
	if (!env_move_window_by(e, dx, dy)) {
		na("the window follows a move to another monitor",
		   "nothing outside the program places this window");
		return;
	}
	const bool there = on_output_within(e, other->name, 10.0);
	check("the window follows a move to another monitor", there, other->name);
	check("and FNL_EVENT_OUTPUT says so",
		  output_event_named(e, m, other->name), other->name);
	/* Inside the far screen and not still the near one's -- two monitors of
	 * one size cannot tell the figures apart, and the name is then the whole
	 * answer. A size in points is no larger than the monitor's pixels. */
	const State s    = st_of(e);
	const bool  same = other->w == home->w && other->h == home->h;
	char        info[128];
	snprintf(info, sizeof info, "%.0fx%.0f on %s %ux%u, was %.0fx%.0f",
			 s.out_w, s.out_h, other->name, other->w, other->h, s0.out_w,
			 s0.out_h);
	check("and the output's size follows with it",
		  s.out_w > 0 && s.out_w <= other->w + 1.0 && s.out_h > 0 &&
			  s.out_h <= other->h + 1.0 &&
			  (same || !near1(s.out_w, s0.out_w) ||
			   !near1(s.out_h, s0.out_h)),
		  info);
	(void)env_move_window_by(e, -dx, -dy);
	check("and both come back", on_output_within(e, home->name, 10.0),
		  home->name);
}

/* How many outputs the program's own list offers, and in `here` the one it
 * is on: what the titlebar's list holds, read where the harness can list no
 * monitors of its own -- a bare Wayland machine, whose compositor answers
 * nobody outside it. */
static int port_outputs(Env *e, char *here, size_t n)
{
	const char *t   = mcp_call(env_port(e), "state", "{}");
	Str         cur = { 0 };
	here[0]         = '\0';
	if (t && json_str_at(t, "output", &cur) && cur.p)
		snprintf(here, n, "%s", cur.p);
	str_free(&cur);
	const char *p = t ? strstr(t, "\"outputs\":[") : NULL;
	if (!p)
		return 0;
	p += strlen("\"outputs\":[");
	int k = 0;
	for (;;) {
		while (*p == ' ' || *p == ',')
			p++;
		if (*p != '"')
			return k;
		for (p++; *p && *p != '"'; p++)
			if (*p == '\\' && p[1])
				p++;
		if (!*p)
			return k;
		p++;
		k++;
	}
}

/* The other monitor by the window server, then, where the backend places a
 * window from the API, by the titlebar's output list. KMS's window is the
 * output and has its own (section_modes()). */
static void section_monitors(Env *e)
{
	if (!env_has(e, CAP_MULTI_OUTPUT))
		return;
	section("another monitor");
	g_port = env_port(e);
	Mon        mons[16], home = { 0 };
	const int  n      = env_monitors(e, mons, 16);
	const bool listed = n >= 2 && env_monitor(e, &home);
	const Mon *other  = NULL;
	for (int i = 0; listed && i < n && !other; i++)
		if (strcmp(mons[i].name, home.name) != 0)
			other = &mons[i];
	/* Where the window server gives no window's place, nothing outside the
	 * program moves one either -- a Wayland compositor's -- whatever its
	 * monitors are: round's own section moves the window there, as a
	 * fullscreen window's, by the program's output list. */
	if (!env_has(e, CAP_SERVER_RECT))
		na("the window follows a move to another monitor",
		   "the compositor places this window: round's output section "
		   "moves it");
	else if (!listed)
		na("the window follows a move to another monitor",
		   n < 2 ? "one monitor, or none the harness can list here"
				 : "the monitor it is on is not known");
	else if (!other)
		na("the window follows a move to another monitor",
		   "no second monitor to move to");
	else
		monitors_moved(e, &home, other);
	if (!env_has(e, CAP_OUTPUT_PICK))
		return;
	char here[64] = "";
	int  rows     = n;
	if (listed)
		snprintf(here, sizeof here, "%s", home.name);
	else
		rows = port_outputs(e, here, sizeof here);
	if (rows < 2 || !here[0]) {
		na("the output list moves the window",
		   "one output in the program's list");
		return;
	}
	const bool moved = pick_output(e, here, true);
	check("the output list moves the window", moved, here);
	if (!moved)
		return;
	nap(2.0 * patience());
	check("and the list puts it back", pick_output(e, here, false), here);
	nap(2.0 * patience());
}

/* ---- the wheel ----------------------------------------------------------- */

/* The notches the echo's scroll lines since `mark` add up to, each axis. */
static void notches_since(Env *e, long mark, double *dx, double *dy)
{
	*dx = *dy = 0.0;
	for (const char *p = env_since(e, mark); *p;) {
		const char *nl = strchr(p, '\n');
		double      x = 0.0, y = 0.0;
		if (sscanf(p, "EV scroll %lf %lf", &x, &y) == 2) {
			*dx += x;
			*dy += y;
		}
		p = nl ? nl + 1 : p + strlen(p);
	}
}

/* Two wheel steps over the content, counted in notches on every system
 * (fenestal.h), summed over however many events the window server split
 * them into. Which way a step goes is each way in's own convention (the
 * portal's, uinput's and the agents' differ), so the count is checked and
 * not the sign. */
static void section_wheel(Env *e)
{
	section("the wheel");
	g_port = env_port(e);
	const State s = st_of(e);
	if (!env_move_to(e, s.content_x + s.content_w / 2,
					 s.content_y + s.content_h / 2)) {
		check("two wheel steps arrive as two notches", false,
			  "the pointer does not follow the hand");
		return;
	}
	env_quiet(e, PAUSE, 2.0 * patience());
	const long m = env_mark(e);
	if (!env_scroll(e, 0, -2)) {
		check("two wheel steps arrive as two notches", false, "no wheel");
		return;
	}
	double       dx = 0.0, dy = 0.0;
	const double end = mono() + 3.0 * patience();
	while (mono() < end) {
		env_events(e, 100, NULL);
		notches_since(e, m, &dx, &dy);
		if (fabs(fabs(dy) - 2.0) < 0.01)
			break;
	}
	char info[64];
	snprintf(info, sizeof info, "dx %.2f dy %.2f for two steps", dx, dy);
	check("two wheel steps arrive as two notches",
		  fabs(fabs(dy) - 2.0) < 0.01 && fabs(dx) < 0.01, info);
}

/* ---- a second window ----------------------------------------------------- */

/* The last `scene view: <name>` line the testbed wrote after byte `at` of its
 * log, and how many there were. */
static int view_lines(Env *e, long at, char *last, size_t n)
{
	char *s = log_after(e, at);
	int   k = 0;
	if (n)
		last[0] = '\0';
	if (s)
		for (const char *p = s; *p;) {
			const char *nl = strchr(p, '\n');
			if (!strncmp(p, "scene view: ", 12)) {
				const size_t len =
					(nl ? (size_t)(nl - p) : strlen(p)) - 12;
				snprintf(last, n, "%.*s", (int)len, p + 12);
				k++;
			}
			p = nl ? nl + 1 : p + strlen(p);
		}
	free(s);
	return k;
}

static int windows_now(Env *e)
{
	return st_of(e).windows;
}

/* Until the program has `want` windows, or `seconds` (stretched). */
static bool windows_within(Env *e, int want, double seconds)
{
	const double end = mono() + seconds * patience();
	while (mono() < end) {
		if (windows_now(e) == want)
			return true;
		nap(0.1);
	}
	return windows_now(e) == want;
}

/* The testbed's second window, which F10 shows and hides and F12 changes the
 * picture of: own, mirror, join (testbed/main.c). The keys are the testbed's
 * own bindings and go in through the port, whatever window the window server
 * then has focused -- a new window takes the keyboard on most desktops, and
 * the round's hands type only into the first. What is checked is the
 * library's side of two windows on one host: the count, a picture on each
 * key and the first window drawing on once the second goes. */
static void section_second(Env *e)
{
	if (!env_has(e, CAP_SECOND_WINDOW))
		return;
	section("a second window");
	Port      *p  = env_port(e);
	const long lg = env_log_size(e);
	ask(p, "key", "{\"key\":\"F10\"}");
	const bool two = windows_within(e, 2, 6.0);
	if (!two) {
		/* A place with no room for one -- a KMS machine with one output --
		 * says why in the testbed's line, and that is no failure. */
		char *s   = log_after(e, lg);
		char *why = s ? strstr(s, "second window: ") : NULL;
		if (why && strncmp(why, "second window: shown", 20) != 0) {
			char *nl = strchr(why, '\n');
			if (nl)
				*nl = '\0';
			na("F10 opens a second window", why + 15);
			free(s);
			return;
		}
		free(s);
	}
	check("F10 opens a second window", two, "");
	if (!two)
		return;
	check("the program is alive with two windows", env_alive(e), "");
	/* F12 three times: through mirror and join and back to the view it
	 * started on, so a later round draws what it always did. */
	char first[32] = "", seen[3][32] = { "", "", "" };
	const int k0 = view_lines(e, lg, first, sizeof first);
	bool      all = k0 > 0;
	for (int i = 0; i < 3 && all; i++) {
		ask(p, "key", "{\"key\":\"F12\"}");
		const double end = mono() + 3.0 * patience();
		int          k   = k0 + i;
		while (mono() < end &&
			   (k = view_lines(e, lg, seen[i], sizeof seen[i])) <= k0 + i)
			nap(0.1);
		all = k > k0 + i;
	}
	char info[160];
	if (all) {
		snprintf(info, sizeof info, "%s, then %s, %s and %s", first, seen[0],
				 seen[1], seen[2]);
		const bool three = strcmp(first, seen[0]) && strcmp(seen[0], seen[1]) &&
						   strcmp(seen[1], first);
		check("F12 cycles the second window's three views", three, info);
		check("and comes back to the one it began on",
			  !strcmp(seen[2], first), info);
	} else {
		check("F12 cycles the second window's three views", false,
			  k0 ? "a press said no view" : "no view named at the show");
	}
	check("the program is alive after the views", env_alive(e), "");
	/* The window server's close on the second window: the testbed hides it
	 * as F10 does (its run() loop, fnl_is_closing()), and F10 brings it
	 * back. Told apart from the first by its title, which it keeps. */
	const int closed = env_close_titled(e, "Second window");
	if (closed < 0) {
		na("the window server's close hides the second window",
		   "nothing outside the program closes a window here");
	} else {
		const bool gone = closed > 0 && windows_within(e, 1, 6.0);
		check("the window server's close hides the second window", gone,
			  closed ? "" : "no window of that title was found");
		check("the program is alive after the close", env_alive(e), "");
		if (gone) {
			ask(p, "key", "{\"key\":\"F10\"}");
			check("and F10 shows it again", windows_within(e, 2, 6.0), "");
		}
	}
	/* F10's hide where the second window is up; where the close took it
	 * and F10 did not bring it back, the first's frames are still asked
	 * after below. */
	if (windows_now(e) == 2) {
		ask(p, "key", "{\"key\":\"F10\"}");
		check("F10 hides the second window", windows_within(e, 1, 6.0), "");
	}
	/* A host that lost its first window's renderer with the second's is
	 * still a live process: its frames are what is asked. */
	check("and the first draws on without it", draws_on(e, info, sizeof info),
		  info);
}

/* 640 KB from another program: past one X property and one pipe buffer, so
 * that the incremental paths carry it (DESIGN *The clipboard*), and past one
 * line of the agents' protocol. The echo's line has the length the event
 * carried, which is the whole of it or the paste was cut. Rows end in LF
 * alone, which every backend passes in as it is -- Win32 takes the CR off a
 * CRLF only -- so the count is the bytes put. */
#define LONG_PASTE (640u * 1024u)

static void long_paste(Env *e)
{
	char *text = malloc(LONG_PASTE + 1);
	if (!text) {
		check("a 640 KB paste arrives whole", false, "no memory here");
		return;
	}
	for (unsigned i = 0; i < LONG_PASTE; i++)
		text[i] = i % 64 == 63 ? '\n' : (char)('a' + (i / 64) % 26);
	text[LONG_PASTE] = '\0';
	const bool put   = env_clipboard_put(e, text);
	free(text);
	if (!put) {
		check("a 640 KB paste arrives whole", false, "not put");
		return;
	}
	nap(0.5);
	char want[48];
	snprintf(want, sizeof want, "EV clipboard %u ", LONG_PASTE);
	const long   m   = env_mark(e);
	env_tap(e, "F6");
	const double end = mono() + 15.0 * patience();
	bool         any = false, whole = false;
	while (mono() < end && !any) {
		env_events(e, 200, "EV clipboard");
		const char *s = env_since(e, m);
		any           = strstr(s, "EV clipboard") != NULL;
		whole         = strstr(s, want) != NULL;
	}
	char info[96];
	if (!any)
		snprintf(info, sizeof info, "no paste event");
	else {
		const char *s = strstr(env_since(e, m), "EV clipboard");
		snprintf(info, sizeof info, "%.40s", s);
		char *nl = strchr(info, '\n');
		if (nl)
			*nl = '\0';
	}
	check("a 640 KB paste arrives whole", whole, info);
	env_clipboard_done(e);
}

static void section_clipboard(Env *e)
{
	if (!env_has(e, CAP_CLIPBOARD))
		return;
	section("clipboard");
	if (!env_clipboard_ready(e)) {
		check("a copy reaches another program", false, "no xclip");
		return;
	}
	g_port = env_port(e);
	env_clipboard_done(e);
	env_tap(e, "F4");
	const double end = mono() + 2.0 * patience();
	char        *got = NULL;
	while (mono() < end) {
		got = env_clipboard_get(e);
		if (got && !strcmp(got, COPIED))
			break;
		free(got);
		got = NULL;
		nap(0.05);
	}
	check("a copy reaches another program", got && !strcmp(got, COPIED),
		  "the string");
	free(got);
	const bool put = env_clipboard_put(e, "fenestal-harness-pasted");
	nap(0.3);
	const long m = env_mark(e);
	env_tap(e, "F6");
	const double pend = mono() + 3.0 * patience();
	bool         arrived = false;
	/* The string and its length: a request is always answered, with an event
	 * that carries none where there was no text. */
	while (put && mono() < pend && !arrived) {
		env_events(e, 200, "EV clipboard");
		arrived = strstr(env_since(e, m),
						 "EV clipboard 23 fenestal-harness-pasted") != NULL;
	}
	check("a paste arrives from another program", arrived,
		  put ? "the string" : "the clipboard was not put");
	env_clipboard_done(e);
	long_paste(e);
}

/* ---- a finger on a touchscreen ------------------------------------------ */

static int count_of(const char *s, const char *needle)
{
	int n = 0;
	for (const char *p = s; p && (p = strstr(p, needle)); p += strlen(needle))
		n++;
	return n;
}

/* What the echo said since `m`, once `until` is in it and the window has
 * gone quiet after, or the wait is over. */
static const char *said_since(Env *e, long m, const char *until)
{
	const double end = mono() + 3.0 * patience();
	while (mono() < end && !strstr(env_since(e, m), until))
		env_events(e, 100, until);
	env_quiet(e, PAUSE, 2.0);
	return env_since(e, m);
}

/* The contact ids of every "EV touch down" in `s`, up to `max`. */
static int touch_ids(const char *s, int *ids, int max)
{
	int n = 0;
	for (const char *p = s; n < max && (p = strstr(p, "EV touch down "));) {
		p += strlen("EV touch down ");
		if (sscanf(p, "%d", &ids[n]) == 1)
			n++;
	}
	return n;
}

/* A finger, through the hands' touchscreen: the touches a program reads,
 * and the first contact as the pointer -- the bar's drag, its double tap,
 * a press that takes no pointer. DESIGN *Wayland*, *A touch is the
 * pointer*, and the plan's harness section (docs/input-devices-plan.md). */
static void section_touch(Env *e)
{
	if (!env_has(e, CAP_TOUCH))
		return;
	section("touch");
	char why[160];
	if (!env_touch_fit(e, why, sizeof why)) {
		check("a touch lands in the window", false, why);
		return;
	}
	check("a touch lands in the window", true, "");
	State        s  = st_of(e);
	const double cx = s.content_x + s.content_w / 2;
	const double cy = s.content_y + s.content_h / 2;
	char         info[160];

	long m = env_mark(e);
	env_touch(e, 0, cx, cy);
	nap(0.1);
	env_lift(e, 0);
	const char *t = said_since(e, m, "EV touch up");
	snprintf(info, sizeof info, "%d down, %d up, %d press, %d release",
			 count_of(t, "EV touch down "), count_of(t, "EV touch up "),
			 count_of(t, "EV button left press"),
			 count_of(t, "EV button left release"));
	check("a tap is one touch down and one touch up",
		  count_of(t, "EV touch down ") == 1 &&
			  count_of(t, "EV touch up ") == 1,
		  info);
	check("and the pointer's one press and one release",
		  count_of(t, "EV button left press") == 1 &&
			  count_of(t, "EV button left release") == 1,
		  info);
	check("a tap on the content takes no pointer", !strstr(t, "EV capture 1"),
		  "");
	nap(0.6);

	/* Two fingers: two contacts, and the second is not the pointer. */
	m = env_mark(e);
	env_touch(e, 0, cx - 80, cy);
	nap(0.1);
	env_touch(e, 1, cx + 80, cy);
	nap(0.1);
	env_touch(e, 1, cx + 120, cy + 20);
	nap(0.1);
	env_lift(e, 1);
	nap(0.1);
	env_lift(e, 0);
	t = said_since(e, m, "EV touch up");
	int ids[4];
	const int nid = touch_ids(t, ids, 4);
	snprintf(info, sizeof info, "%d down, %d move, %d up, %d press", nid,
			 count_of(t, "EV touch move "), count_of(t, "EV touch up "),
			 count_of(t, "EV button left press"));
	check("two fingers are two contacts",
		  nid == 2 && ids[0] != ids[1] && count_of(t, "EV touch up ") == 2,
		  info);
	check("the second finger moves as itself",
		  count_of(t, "EV touch move ") >= 1, info);
	check("and is not the pointer",
		  count_of(t, "EV button left press") == 1, info);
	nap(0.6);

	/* A palm: the server's cancel, which releases the pointer's press. */
	m = env_mark(e);
	env_touch(e, 0, cx, cy);
	nap(0.15);
	env_palm(e, 0);
	nap(0.3);
	env_lift(e, 0);
	t = said_since(e, m, "EV button left release");
	snprintf(info, sizeof info, "%d cancel, %d up, %d release",
			 count_of(t, "EV touch cancel "), count_of(t, "EV touch up "),
			 count_of(t, "EV button left release"));
	/* A cancel where the reader knows palms (libinput's compositors, KMS);
	 * an end of either kind where it may not (Xorg's driver), said which. */
	check("a palm ends the contact once",
		  count_of(t, "EV touch cancel ") + count_of(t, "EV touch up ") == 1,
		  info);
	check("and releases the pointer's press",
		  count_of(t, "EV button left release") == 1, info);
	nap(0.6);

	/* The bar is the library's: the pointer is told of the press, the
	 * program of no touch. */
	if (s.content_y < 20) {
		na("a touch on the titlebar is the library's", "no titlebar");
		return;
	}
	const double bx = caption_x(s.window_w), by = s.content_y / 2;
	m = env_mark(e);
	env_touch(e, 0, bx, by);
	nap(0.1);
	env_lift(e, 0);
	t = said_since(e, m, "EV button left release");
	snprintf(info, sizeof info, "%d touch down, %d press",
			 count_of(t, "EV touch down "),
			 count_of(t, "EV button left press"));
	check("a touch on the titlebar is the library's",
		  count_of(t, "EV touch down ") == 0 &&
			  count_of(t, "EV button left press") == 1,
		  info);
	nap(0.6);

	/* The bar dragged by a finger moves the window, and lets go: the
	 * press is released however the server took the move. Aimed by the
	 * fit, which is the screen's: the finger goes on 120,80 points from
	 * where it began, wherever the window has got to. */
	if (env_has(e, CAP_SERVER_RECT)) {
		int      x0 = 0, y0 = 0, x1 = 0, y1 = 0;
		unsigned w0 = 0, h0 = 0, w1 = 0, h1 = 0;
		const bool had = env_rect_still(e, &x0, &y0, &w0, &h0);
		m = env_mark(e);
		env_touch(e, 0, bx, by);
		nap(0.08);
		for (int i = 1; i <= 24; i++) {
			env_touch(e, 0, bx + 120.0 * i / 24, by + 80.0 * i / 24);
			nap(0.02);
		}
		env_lift(e, 0);
		t = said_since(e, m, "EV button left release");
		const int let_go = count_of(t, "EV button left release");
		env_rect_still(e, &x1, &y1, &w1, &h1);
		snprintf(info, sizeof info, "window %+d,%+d", x1 - x0, y1 - y0);
		check("a finger on the titlebar drags the window",
			  had && (x1 != x0 || y1 != y0), info);
		check("and the press is let go", let_go == 1, "");
		/* Back, the same way, so that the fit holds again. */
		env_touch(e, 0, bx + 120.0, by + 80.0);
		nap(0.08);
		for (int i = 23; i >= 0; i--) {
			env_touch(e, 0, bx + 120.0 * i / 24, by + 80.0 * i / 24);
			nap(0.02);
		}
		env_lift(e, 0);
		env_quiet(e, PAUSE, 2.0);
		nap(0.6);
	} else {
		na("a finger on the titlebar drags the window",
		   "the server does not say where the window is");
	}

	/* A double tap on the bar maximises, and another puts it back. Last:
	 * the window moves, and the fit with it. */
	if (!env_has(e, CAP_MAXIMIZE) || s.maximized || s.fullscreen) {
		na("a double tap on the titlebar maximises",
		   "no maximize here, or the window is already");
		return;
	}
	m = env_mark(e);
	for (int i = 0; i < 2; i++) {
		env_touch(e, 0, bx, by);
		nap(0.05);
		env_lift(e, 0);
		nap(0.1);
	}
	t = said_since(e, m, "max 1");
	const bool maxed = strstr(t, "EV window fs 0 max 1") != NULL;
	check("a double tap on the titlebar maximises", maxed, "");
	if (maxed) {
		/* Put back through the port's knob, which aims at nothing. */
		m = env_mark(e);
		(void)mcp_call(g_port, "window", "{\"maximized\":false}");
		(void)said_since(e, m, "max 0");
	}
}

/* ---- the gamepad ------------------------------------------------------- */

/* The hands' gamepad's buttons, by evdev code (linux/input.h, which this
 * file does not include: it builds where the window server is), and the
 * name the echo gives each. BTN_X, 307, is the left one and BTN_Y the top on
 * Linux, where a driver that says nothing else goes by its letters; on
 * FreeBSD each names its place (pad_press_name()). */
static const struct {
	int         code;
	const char *name;
} PAD_PRESSES[] = {
	{ 304, "south" },         { 305, "east" },
	{ 307, "west" },          { 308, "north" },
	{ 310, "left-shoulder" }, { 311, "right-shoulder" },
	{ 314, "back" },          { 315, "start" },
	{ 316, "guide" },         { 317, "left-stick" },
	{ 318, "right-stick" },
};

/* An axis set and put back, and the button the library makes of it. */
static const struct {
	int         code;
	double      v;
	const char *name;
} PAD_PULLS[] = {
	{ 16, -1.0, "dpad-left" },   { 16, 1.0, "dpad-right" }, /* ABS_HAT0X */
	{ 17, -1.0, "dpad-up" },     { 17, 1.0, "dpad-down" },  /* ABS_HAT0Y */
	{ 2, 1.0, "left-trigger" },  /* ABS_Z */
	{ 5, 1.0, "right-trigger" }, /* ABS_RZ */
};

/* The sticks as the testbed prints them at a button: its stderr's
 * "pad N: left X Y right X Y triggers L R" after byte `from`, the last such
 * line, waited for. */
static bool pad_sticks(Env *e, int slot, long from, double v[6])
{
	char want[32];
	snprintf(want, sizeof want, "pad %d: left ", slot);
	const double end = mono() + 3.0 * patience();
	for (;;) {
		char       *log  = log_after(e, from);
		const char *last = NULL;
		for (const char *p = log; p && (p = strstr(p, want));
			 p += strlen(want))
			last = p;
		const bool got =
			last && sscanf(last + strlen(want),
						   "%lf %lf right %lf %lf triggers %lf %lf", &v[0],
						   &v[1], &v[2], &v[3], &v[4], &v[5]) == 6;
		free(log);
		if (got)
			return true;
		if (mono() >= end)
			return false;
		nap(0.2);
	}
}

/* A button's press and release in the echo `t`: how many of the two came,
 * each that did not named in `missed`. */
static int pad_edges(const char *t, int slot, const char *name, char *missed,
					 size_t n)
{
	int got = 0;
	for (int down = 1; down >= 0; down--) {
		char want[96];
		snprintf(want, sizeof want, "EV pad button %d %s %s", slot, name,
				 down ? "press" : "release");
		const size_t at = strlen(missed);
		if (strstr(t, want))
			got++;
		else if (at + strlen(want) + 12 < n)
			snprintf(missed + at, n - at, "%s%s %s",
					 at ? ", " : "missing: ", name,
					 down ? "press" : "release");
	}
	return got;
}

/* What the program calls PAD_PRESSES[i]. */
static const char *pad_press_name(const Env *e, size_t i)
{
	const int code = PAD_PRESSES[i].code;
	if (e->freebsd && (code == 307 || code == 308))
		return code == 307 ? "north" : "west";
	return PAD_PRESSES[i].name;
}

/* The two edges of a control driven there and back since mark `m`, looked
 * for before the next is driven: two controls exchanged would pass a look at
 * all of them together. The release alone is waited for, and no silence
 * after it, which nothing here asks and seventeen controls would each pay. */
static int pad_driven(Env *e, int slot, const char *name, long m, char *missed,
					  size_t n)
{
	char want[96];
	snprintf(want, sizeof want, "EV pad button %d %s release", slot, name);
	const double end = mono() + 3.0 * patience();
	while (mono() < end && !strstr(env_since(e, m), want))
		env_events(e, 100, want);
	return pad_edges(env_since(e, m), slot, name, missed, n);
}

/* uinput-hands' gamepad, read by the library's own evdev reader
 * (src/pad/evdev.c) whatever the window server, which is the path no other
 * environment drives: found and announced, every mapped button's edges, the
 * hat as the d-pad and a trigger's axis as its button, the sticks where the
 * program reads them, the testbed's rumble at south as the device was
 * asked it, and the pad's going. A pad's events go to the window with the
 * focus (DESIGN *Gamepads and joysticks*), so the window is given it
 * first. */
static void section_pad(Env *e)
{
	if (!env_has(e, CAP_PAD))
		return;
	section("the gamepad");
	env_focus(e);
	(void)st_of(e);
	if (!json_bool_at(state_json(), "active", false)) {
		na("the gamepad", "the window has no focus, and a pad's events go "
						  "to the window with it");
		return;
	}
	char info[200];
	char want[96];

	long m = env_mark(e);
	if (!env_pad(e, true)) {
		check("the hands make a gamepad", false, "uinput-hands refused it");
		return;
	}
	const char *t    = said_since(e, m, "EV pad added");
	int         slot = -1;
	const char *at   = strstr(t, "EV pad added ");
	if (!at || sscanf(at, "EV pad added %d", &slot) != 1)
		slot = -1;
	check("the gamepad is found and announced",
		  slot >= 0 && strstr(at, "fenestal-drive gamepad"),
		  slot >= 0 ? "" : "no pad added: was the program given --pads?");
	if (slot < 0) {
		(void)env_pad(e, false);
		return;
	}

	/* Every mapped button, and none of them a key or a click: the window
	 * server and KMS leave the device to the pads. */
	const long all   = env_mark(e);
	int  edges       = 0;
	char missed[200] = "";
	for (size_t i = 0; i < sizeof PAD_PRESSES / sizeof PAD_PRESSES[0]; i++) {
		m = env_mark(e);
		env_pad_button(e, PAD_PRESSES[i].code, true);
		nap(0.03);
		env_pad_button(e, PAD_PRESSES[i].code, false);
		edges += pad_driven(e, slot, pad_press_name(e, i), m, missed,
							sizeof missed);
	}
	snprintf(want, sizeof want, "EV pad button %d right-stick release", slot);
	t = said_since(e, all, want);
	check("every mapped button's press and release arrive",
		  edges == 2 * (int)(sizeof PAD_PRESSES / sizeof PAD_PRESSES[0]),
		  missed);
	snprintf(info, sizeof info, "%d keys, %d clicks", count_of(t, "EV key "),
			 count_of(t, "EV button "));
	check("and none is a key or a click",
		  !strstr(t, "EV key ") && !strstr(t, "EV button "), info);

	/* The hat and the triggers: an axis is a button too. */
	edges     = 0;
	missed[0] = '\0';
	for (size_t i = 0; i < sizeof PAD_PULLS / sizeof PAD_PULLS[0]; i++) {
		m = env_mark(e);
		env_pad_axis(e, PAD_PULLS[i].code, PAD_PULLS[i].v);
		nap(0.03);
		env_pad_axis(e, PAD_PULLS[i].code, 0.0);
		edges += pad_driven(e, slot, PAD_PULLS[i].name, m, missed,
							sizeof missed);
	}
	check("the hat is the d-pad and a trigger pulled its button",
		  edges == 2 * (int)(sizeof PAD_PULLS / sizeof PAD_PULLS[0]),
		  missed);

	/* The sticks and a trigger held, read where the testbed prints them:
	 * at a button, which the left shoulder is. */
	static const struct {
		int    code;
		double v;
	} HELD[] = {
		{ 0, 0.5 }, { 1, -0.25 }, { 3, -1.0 }, { 4, 1.0 }, { 2, 0.0 },
		{ 5, 0.75 },
	};
	for (size_t i = 0; i < sizeof HELD / sizeof HELD[0]; i++)
		env_pad_axis(e, HELD[i].code, HELD[i].v);
	nap(0.1);
	const long from = env_log_size(e);
	env_pad_button(e, 310, true);
	nap(0.05);
	env_pad_button(e, 310, false);
	double     v[6] = { 0 };
	const bool seen = pad_sticks(e, slot, from, v);
	snprintf(info, sizeof info,
			 "left %.2f %.2f right %.2f %.2f triggers %.2f %.2f", v[0], v[1],
			 v[2], v[3], v[4], v[5]);
	check("the sticks and the triggers read as the device set them",
		  seen && fabs(v[0] - 0.5) < 0.02 && fabs(v[1] + 0.25) < 0.02 &&
			  fabs(v[2] + 1.0) < 0.02 && fabs(v[3] - 1.0) < 0.02 &&
			  fabs(v[4]) < 0.02 && fabs(v[5] - 0.75) < 0.02,
		  seen ? info : "the testbed printed no pad line");
	for (size_t i = 0; i < sizeof HELD / sizeof HELD[0]; i++)
		env_pad_axis(e, HELD[i].code, 0.0);
	(void)said_since(e, env_mark(e), "EV pad button");

	/* Rumble: the testbed shakes the pad at south, 0.6 and 0.3 for 150 ms
	 * (testbed/main.c pad_report()), and the hands keep what the device was
	 * asked. */
	HandsRumble r0, r1;
	if (!env_rumble(e, &r0)) {
		na("south rumbles the pad", "the hands' gamepad has no rumble here");
	} else {
		env_pad_button(e, 304, true);
		nap(0.05);
		env_pad_button(e, 304, false);
		bool         played = false;
		const double end    = mono() + 3.0 * patience();
		while (!played && mono() < end) {
			nap(0.1);
			played = env_rumble(e, &r1) && r1.plays > r0.plays;
		}
		snprintf(info, sizeof info, "%lu played, strong %u weak %u, %u ms",
				 played ? r1.plays - r0.plays : 0ul, played ? r1.strong : 0u,
				 played ? r1.weak : 0u, played ? r1.ms : 0u);
		check("south rumbles the pad as the program asked",
			  played && r1.strong >= 39320 && r1.strong <= 39322 &&
				  r1.weak >= 19660 && r1.weak <= 19662 && r1.ms == 150,
			  info);
	}

	m = env_mark(e);
	env_pad(e, false);
	snprintf(want, sizeof want, "EV pad removed %d", slot);
	t = said_since(e, m, want);
	check("and its going is said", strstr(t, want) != NULL, "");
}

/* ---- a picture in the overlay ------------------------------------------- */

static void section_picture(Env *e)
{
	section("picture");
	/* The frame the library read back, which every environment can give:
	 * the picture is the one overlay primitive whose state outlives its
	 * own draw. */
	const double drawn = shot_white(e);
	env_tap(e, "I");
	env_quiet(e, PAUSE, 2.0);
	const double gone = shot_white(e);
	env_tap(e, "I");
	env_quiet(e, PAUSE, 2.0);
	const double again = shot_white(e);
	char info[96];
	snprintf(info, sizeof info, "%.1f%% / %.1f%% / %.1f%% of the row white",
			 drawn * 100.0, gone * 100.0, again * 100.0);
	check("a picture in the overlay draws", drawn > 0.03, info);
	check("I takes it away", gone >= 0.0 && gone < 0.01, info);
	check("and it is made again after its destroy", again > 0.03, info);
}

/* ---- the pointer, where nothing but the library draws it ----------------- */

/* Two pictures with the pointer at either of two points, against one with it
 * off both: the arrow is what differs from the scene, and it is where the
 * library says the pointer is. The scene must not move between them, so its
 * clock is stopped for the pictures and started again after. */
static bool scene_moving(Env *e)
{
	Str lg = { 0 };
	bool moving = false;
	if (env_log(e, &lg) && lg.p)
		for (const char *p = lg.p; *p;) {
			const char *nl = strchr(p, '\n');
			if (!strncmp(p, "scene motion: on", 16))
				moving = true;
			else if (!strncmp(p, "scene motion: off", 17))
				moving = false;
			p = nl ? nl + 1 : p + strlen(p);
		}
	str_free(&lg);
	return moving;
}

/* The scene's clock where `on` asks, pressing F2 only where it is not: the
 * press makes no event of the caller's, so the log is what is waited for. */
static void scene_set(Env *e, bool on)
{
	if (scene_moving(e) == on)
		return;
	env_tap(e, "F2");
	const double end = mono() + 2.0 * patience();
	while (mono() < end && scene_moving(e) != on)
		nap(0.05);
}

/* One picture, and the RGB box a 12 by 19 arrow covers at each of two points
 * of it, as rows. */
#define ARROW_PX (12 * 19)
static bool shot_boxes(Env *e, const double at[2][2], double sc,
					   unsigned char out[2][ARROW_PX * 3])
{
	char path[1200];
	snprintf(path, sizeof path, "%s/%s-ptr.png", g_dir, env_name(e));
	if (!env_capture(e, path))
		return false;
	Pic pic;
	if (!pic_load(path, &pic))
		return false;
	for (int b = 0; b < 2; b++) {
		const int      x0 = (int)(at[b][0] * sc), y0 = (int)(at[b][1] * sc);
		unsigned char *o  = out[b];
		for (int y = y0; y < y0 + 19; y++)
			for (int x = x0; x < x0 + 12; x++, o += 3) {
				const unsigned char *q = NULL;
				if (x >= 0 && y >= 0 && x < pic.w && y < pic.h)
					q = pic.p +
						((size_t)y * (size_t)pic.w + (size_t)x) * 3;
				o[0] = q ? q[0] : 0;
				o[1] = q ? q[1] : 0;
				o[2] = q ? q[2] : 0;
			}
	}
	pic_free(&pic);
	return true;
}

static void section_drawn(Env *e)
{
	if (!env_has(e, CAP_DRAWN_POINTER))
		return;
	section("the drawn pointer");
	if (!g_capture) {
		na("the pointer is drawn where it is", "--capture is off");
		return;
	}
	g_port = env_port(e);
	State  s  = st_of(e);
	const double sc = s.scale120 / 120.0;
	const double y  = BAR_H + s.content_h / 2;
	const double ax = s.content_w / 3, bx = 2 * s.content_w / 3;
	const bool   moving = scene_moving(e);
	if (moving)
		scene_set(e, false);
	unsigned char base[2][ARROW_PX * 3], im[2][ARROW_PX * 3];
	bool          ok    = false;
	bool          moved = env_move_to(e, 4, BAR_H + 4);
	const double  spots[2][2] = { { ax, y }, { bx, y } };
	int           diff[2][2] = { { 0, 0 }, { 0, 0 } };
	if (moved) {
		env_quiet(e, PAUSE * patience(), 2.0 * patience());
		ok = shot_boxes(e, spots, sc, base);
	}
	for (int i = 0; i < 2 && ok; i++) {
		if (!env_move_to(e, spots[i][0], spots[i][1])) {
			moved = false;
			ok    = false;
			break;
		}
		env_quiet(e, PAUSE * patience(), 2.0 * patience());
		ok = shot_boxes(e, spots, sc, im);
		for (int b = 0; b < 2 && ok; b++)
			for (int k = 0; k < ARROW_PX; k++)
				diff[i][b] += memcmp(im[b] + k * 3, base[b] + k * 3, 3) != 0;
	}
	if (moving)
		scene_set(e, true);
	if (!ok) {
		/* A machine whose mouse device the backend did not take is no
		 * answer about the drawing: a skip with the reason, as a place
		 * that cannot do a thing is. */
		check("the pointer is drawn where it is", false,
			  moved ? "the capture came to nothing"
					: "the pointer does not follow the hand");
		return;
	}
	char info[128];
	snprintf(info, sizeof info,
			 "differs by %d/%d where the pointer is, %d/%d where it is not",
			 diff[0][0], diff[1][1], diff[1][0], diff[0][1]);
	check("the pointer is drawn where it is",
		  diff[0][0] >= 40 && diff[1][1] >= 40 && diff[1][0] < 12 &&
			  diff[0][1] < 12,
		  info);
}

/* ---- the library's round, over the same window --------------------------- */

static void run_round(Env *e)
{
	section("the library's round");
	char label[192];
	if (e->machine) {
		snprintf(label, sizeof label, "%s@%s%s%s", e->name, e->machine,
				 e->device && *e->device ? ":" : "",
				 e->device ? e->device : "");
	} else {
		snprintf(label, sizeof label, "%s", e->name);
	}
	char *argv[32];
	int   n = 0;
	argv[n++] = (char *)g_round_exe;
	char mcmd[2800] = "";
	if (e->bridge_set) {
		/* A laptop's: the command its connection made -- the Windows
		 * bridge through the agent's ssh, the Mac's through the held
		 * control connection. The Mac's log is fetched, as a bare
		 * machine's; the Windows one is the relay's local file. */
		if (e->remote_log[0])
			remote_log(e->dest, e->remote_log, e->log_path);
		argv[n++] = (char *)"--connect";
		argv[n++] = e->bridge;
	} else if (e->remote) {
		/* The port is another machine's: round reaches it through the same
		 * ssh bridge, and reads the log fetched here. */
		char dir[800];
		snprintf(dir, sizeof dir, "%s", e->there);
		char *slash = strrchr(dir, '/');
		if (slash)
			*slash = '\0';
		snprintf(mcmd, sizeof mcmd,
				 "ssh %s %.400s LD_LIBRARY_PATH='%.600s' "
				 "'%.600s/fenestal-mcp' %.400s",
				 ssh_opts(e->dest), e->dest, dir, dir, e->sock);
		remote_log(e->dest, e->remote_log, e->log_path);
		argv[n++] = (char *)"--connect";
		argv[n++] = mcmd;
	} else {
		argv[n++] = (char *)"--socket";
		argv[n++] = e->sock;
	}
	argv[n++] = (char *)"--log";
	argv[n++] = e->log_path;
	argv[n++] = (char *)"--keep-alive";
	argv[n++] = (char *)"--variant";
	argv[n++] = (char *)g_variant;
	argv[n++] = (char *)"--renderer";
	argv[n++] = (char *)e->renderer;
	argv[n++] = (char *)"--backend";
	argv[n++] = *e->backend ? (char *)e->backend : (char *)"none";
	argv[n++] = (char *)"--env";
	argv[n++] = label;
	/* A Mac's Vulkan round under a checker with no Khronos loader built has
	 * no layer to be in (env.c gives it none): the round is told, said here,
	 * rather than failing on it. Metal's own layer is the system's. */
	char ldir[1024];
	const bool no_loader = e->kind == EK_MACOS_VULKAN &&
						   env_validates(g_variant) &&
						   !bare_mac_loader_dir(ldir, sizeof ldir);
	if (no_loader) {
		printf("%-58s skip  no Khronos loader built for the Mac -- "
			   "tools/vulkan_macos.c --build\n",
			   "the validation layer is in the program");
		argv[n++] = (char *)"--validation";
		argv[n++] = (char *)"off";
	} else if (g_validation) {
		argv[n++] = (char *)"--validation";
		argv[n++] = (char *)g_validation;
	}
	/* The device the program was put on, and the kernel driver a KMS round's
	 * GPU was moved to, where it is named for one (env.c): the device is
	 * then the moved GPU, FNL_GPU=nvidia. */
	const bool driver = e->kind == EK_KMS_BARE && e->device &&
						(!strcmp(e->device, "nouveau") ||
						 !strcmp(e->device, "nvidia"));
	if (driver) {
		argv[n++] = (char *)"--gpu";
		argv[n++] = (char *)"nvidia";
		argv[n++] = (char *)"--kernel-driver";
		argv[n++] = (char *)e->device;
	} else if (e->device && *e->device) {
		argv[n++] = (char *)"--gpu";
		argv[n++] = (char *)e->device;
	}
	if (!env_has(e, CAP_MAXIMIZE))
		argv[n++] = (char *)"--no-maximize";
	argv[n]   = NULL;
	int pfd[2];
	if (pipe(pfd) != 0) {
		check("the library's round runs", false, "pipe");
		return;
	}
	const pid_t pid = fork();
	if (pid == 0) {
		dup2(pfd[1], 1);
		dup2(pfd[1], 2);
		close(pfd[0]);
		close(pfd[1]);
		execv(g_round_exe, argv);
		_exit(127);
	}
	close(pfd[1]);
	g_round_pid = pid;
	int  int_checks = 0, int_failed = 0;
	char line[1024];
	size_t len = 0;
	double fetched = now_s();
	for (;;) {
		/* A Mac's program writes its log where it runs, and the checks
		 * that read a line long after the start -- the faults' -- want
		 * the copy here renewed while the round waits. */
		if (e->remote_log[0]) {
			struct pollfd pf = { pfd[0], POLLIN, 0 };
			const int      pr = poll(&pf, 1, 200);
			if (pr == 0) {
				if (now_s() - fetched >= 1.0) {
					remote_log(e->dest, e->remote_log, e->log_path);
					fetched = now_s();
				}
				continue;
			}
			if (pr < 0) {
				if (errno == EINTR)
					continue;
				break;
			}
		}
		char buf[512];
		const ssize_t k = read(pfd[0], buf, sizeof buf);
		if (k <= 0)
			break;
		for (ssize_t i = 0; i < k; i++) {
			if (buf[i] != '\n') {
				if (len + 1 < sizeof line)
					line[len++] = buf[i];
				continue;
			}
			line[len] = '\0';
			len       = 0;
			fputs(line, stdout);
			fputc('\n', stdout);
			fflush(stdout);
			sscanf(line, "%d checks, %d failed", &int_checks,
				   &int_failed);
		}
	}
	close(pfd[0]);
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
	}
	g_round_pid = 0;
	const int rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	g_checks += int_checks;
	g_failed += int_failed;
	check("the library's round passed", rc == 0, rc == 0 ? "" : "failed");
}

/* ---- the way out --------------------------------------------------------- */

/* The last `n` lines of the program's log that are not the event echo's:
 * what a program that did not come up said. */
static void log_tail_print(Env *e, int n)
{
	Str log = { 0 };
	if (!env_log(e, &log) || !log.p) {
		str_free(&log);
		return;
	}
	/* The last n lines, kept as a ring: `seen` counts every line, and line
	 * k is slot k % n. */
	const char *lines[64];
	size_t      seen = 0;
	if (n > 64)
		n = 64;
	if (n <= 0) {
		str_free(&log);
		return;
	}
	for (char *p = log.p; *p;) {
		char *nl = strchr(p, '\n');
		if (nl)
			*nl = '\0';
		if (*p && strncmp(p, "EV ", 3) != 0)
			lines[seen++ % (size_t)n] = p;
		if (!nl)
			break;
		p = nl + 1;
	}
	const size_t have  = seen < (size_t)n ? seen : (size_t)n;
	const size_t first = seen - have;
	for (size_t i = 0; i < have; i++)
		printf("      %s\n", lines[(first + i) % (size_t)n]);
	str_free(&log);
}

/* After the library's round, which left the program running: it is asked to
 * end, and what it wrote is read whole. The exit is the checkers' half --
 * AddressSanitizer and LeakSanitizer end a program non-zero -- and the log
 * the rest: a race, a runtime error and the layer's word change no status. */
static void section_leaving(Env *e)
{
	section("leaving");
	int       rc    = -1;
	const double bound = 20.0 * g_patience;
	const int went  = env_end(e, bound, &rc);
	char      info[64] = "";
	if (went == 0)
		snprintf(info, sizeof info, "still there after %.0f s", bound);
	else if (went == 1 && rc > 0)
		snprintf(info, sizeof info, "exit %d", rc);
	/* A place with no way to ask is not asked: its program ends with its
	 * agent. One whose status is not this process's to read is judged on
	 * having gone. */
	if (went >= 0)
		check("the program ends when it is asked to", went == 1 && rc <= 0,
			  info);
	Str log = { 0 };
	const bool read = env_log(e, &log) && log.p;
	const char *bad = read ? log_complaint(log.p) : NULL;
	char        said[200] = "";
	if (bad)
		snprintf(said, sizeof said, "%.*s", (int)strcspn(bad, "\n"), bad);
	check("no checker's or layer's report in the log", read && !bad,
		  read ? said : "no log to read");
	str_free(&log);
}

/* ---- one environment ---------------------------------------------------- */

/* Whether this desk's environment names the validation layer by the
 * loader's own variables, which env.c hands every program it starts. */
static bool layer_named(void)
{
	static const char *const VARS[] = {
		"VK_LOADER_LAYERS_ENABLE", "VK_INSTANCE_LAYERS",
	};
	for (size_t i = 0; i < sizeof VARS / sizeof VARS[0]; i++) {
		const char *v = getenv(VARS[i]);
		if (v && strstr(v, "validation"))
			return true;
	}
	return false;
}

/* Stress's own line for an environment, beside the round's that it runs:
 * the window server's half counted, a program that did not start, or a place
 * skipped -- which the round's line, never written for those, cannot say.
 * Strings by the ledger's own quoting, so a reason is put in whole. */
static void stress_ledger(const char *label, int checks, int failed, int na,
						  const char *broke, const char *skip,
						  const char *device)
{
	Str ex = { 0 };
	if (skip) {
		str_adds(&ex, "\"skipped\": ");
		ledger_json(&ex, skip);
	} else {
		str_addf(&ex, "\"checks\": %d, \"failed\": %d, \"na\": %d", checks,
				 failed, na);
		if (broke) {
			str_adds(&ex, ", \"fails\": [");
			ledger_json(&ex, broke);
			str_adds(&ex, "]");
		}
		if (device && *device) {
			str_adds(&ex, ", \"device\": ");
			ledger_json(&ex, device);
		}
	}
	(void)ledger_append("stress", label, g_variant, ex.p ? ex.p : NULL);
	str_free(&ex);
}

static int one(Env *e)
{
	char label[192];
	if (e->machine)
		snprintf(label, sizeof label, "%s@%s%s%s", e->name, e->machine,
				 e->device && *e->device ? ":" : "",
				 e->device ? e->device : "");
	else
		snprintf(label, sizeof label, "%s", e->name);
	if (!g_quiet)
		printf("\n======== %s ========\n", label);
	/* A laptop's and the Mac's bridge is an ssh session over a master, whose
	 * first answer is a second or two behind; the port's waits stretch with
	 * this (patience()), so every other environment keeps the short one. */
	g_timeout_s = e->kind == EK_WIN64_VULKAN || e->kind == EK_WIN64_D3D12 ||
						  e->kind == EK_MACOS_METAL ||
						  e->kind == EK_MACOS_VULKAN
					  ? 15
					  : 5;
	/* The gamepad's section wants the program reading pads, which it does
	 * only where asked. */
	if (env_has(e, CAP_PAD) && !e->pargs)
		e->pargs = "--frame-times --pads";
	if (!env_start(e, g_variant)) {
		/* A program that was launched and did not come up -- it ended in
		 * fnl_init(), or its window never appeared -- is a failed round,
		 * said with what the program said; a place that cannot run here
		 * is a skip. */
		if (env_start_failed(e)) {
			g_rounds++;
			check("the program started", false, env_skip(e));
			log_tail_print(e, 12);
			printf("%-58s 1 checks, 1 failed\n", label);
			fflush(stdout);
			stress_ledger(label, 1, 1, 0, env_skip(e), NULL, NULL);
			env_stop(e);
			return 1;
		}
		printf("%-58s skip %s\n", label, env_skip(e));
		fflush(stdout);
		stress_ledger(label, 0, 0, 0, NULL, env_skip(e), NULL);
		env_stop(e);
		return 0;
	}
	g_rounds++;
	g_port     = env_port(e);
	g_patience = e->slow ? 3 : 1;
	const int checks0 = g_checks, failed0 = g_failed, na0 = g_na;
	/* The GPU it opened on, for the ledger: asked now, since the round may
	 * move it and ends the program. */
	char on[128] = "";
	{
		Str         v = { 0 };
		const char *t = mcp_call(g_port, "state", "{}");
		if (t && json_str_at(t, "gpu", &v) && v.p)
			snprintf(on, sizeof on, "%s", v.p);
		str_free(&v);
	}
	/* A round whose environment named the layer, where its variant does not
	 * put it there itself, runs under it or not at all: a loader that cannot
	 * load a layer tells nobody, and the round would pass as one with it.
	 * The program is asked whether it has the library loaded -- the agent's
	 * `module` on a laptop and the Mac, its maps elsewhere. */
	if (!env_validates(g_variant) && layer_named() &&
		!strcmp(e->renderer, "vulkan")) {
		const int in = env_has_module(e, "VkLayer_khronos_validation");
		if (in >= 0 &&
			!check("the layer the environment named is in the program",
				   in == 1,
				   in == 1 ? "loaded" : "it is not: the round stops")) {
			printf("%-58s %d checks, %d failed\n", label, g_checks - checks0,
				   g_failed - failed0);
			fflush(stdout);
			stress_ledger(label, g_checks - checks0, g_failed - failed0, 0,
						  "the layer the environment named is not in the "
						  "program", NULL, on);
			env_stop(e);
			return 1;
		}
	}
	/* Between two sections is where a terminating signal is honoured:
	 * the section in hand ends, and the rest are not begun. */
	static void (*const SECTIONS[])(Env *) = {
		section_opening,  section_geometry, section_fullscreen,
		section_drag,     section_floor,    section_ring,
		section_minimize, section_monitors, section_wheel,
		section_text,     section_modes,    section_clipboard,
		section_picture,  section_drawn,    section_second,
		section_touch,    section_pad,
	};
	for (size_t i = 0; i < sizeof SECTIONS / sizeof SECTIONS[0] && !g_sig; i++)
		SECTIONS[i](e);
	/* The port serves one client at a time: the library's round is the
	 * next, and this one has asked all it will. */
	env_port_close(e);
	if (!g_sig)
		run_round(e);
	if (!g_sig)
		section_leaving(e);
	const int c = g_checks - checks0, f = g_failed - failed0;
	printf("%-58s %d checks, %d failed\n", label, c, f);
	fflush(stdout);
	if (!g_sig)
		stress_ledger(label, c, f, g_na - na0, NULL, NULL, on);
	env_stop(e);
	if (env_held_by_hand(e)) {
		printf("input taken back by hand on %s: the sweep stops\n", label);
		g_by_hand = true;
	}
	return f;
}

int main(int argc, char **argv)
{
	const char *only[32];
	int         nonly = 0;
	char        own[1024];
	if (!getcwd(g_dir, sizeof g_dir))
		snprintf(g_dir, sizeof g_dir, "build/drive");
	/* A laptop's bridge is an ssh session over a master; the first answer
	 * there is a second or two behind this desk's. */
	g_timeout_s = 15;
	{
		char self[1024];
		const ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
		if (n > 0) {
			self[n]        = '\0';
			char *slash    = strrchr(self, '/');
			if (slash) {
				*slash = '\0';
				snprintf(own, sizeof own, "%s", self);
				snprintf(g_dir, sizeof g_dir, "%.900s" TREE_UP "/build/drive",
						 self);
			}
		}
	}
	static char round_buf[1100];
	snprintf(round_buf, sizeof round_buf, "%s/round", own);
	g_round_exe = round_buf;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--variant") && i + 1 < argc)
			g_variant = argv[++i];
		else if (!strcmp(argv[i], "--capture"))
			g_capture = true;
		else if (!strcmp(argv[i], "--quiet"))
			g_quiet = true;
		else if (!strcmp(argv[i], "--round") && i + 1 < argc)
			g_round_exe = argv[++i];
		else if (!strcmp(argv[i], "--validation") && i + 1 < argc) {
			g_validation = argv[++i];
			if (!env_validation(g_validation)) {
				fprintf(stderr, "stress: --validation is auto, on or off\n");
				return 2;
			}
		}
		else if (!strcmp(argv[i], "--list")) {
			Env *all[32];
			const int n = env_select(NULL, all, 32);
			for (int k = 0; k < n; k++) {
				if (all[k]->machine)
					printf("%s@%s%s%s\n", all[k]->name, all[k]->machine,
						   all[k]->device && *all[k]->device ? ":" : "",
						   all[k]->device ? all[k]->device : "");
				else
					printf("%s\n", all[k]->name);
			}
			return 0;
		} else if (!strncmp(argv[i], "--", 2)) {
			fprintf(stderr, "stress: unknown option %s\n", argv[i]);
			return 2;
		} else if (nonly < 32) {
			only[nonly++] = argv[i];
		}
	}
	char dir[1200];
	snprintf(dir, sizeof dir, "%s", g_dir);
	char mk[1300];
	snprintf(mk, sizeof mk, "mkdir -p '%s'", dir);
	if (system(mk) != 0) {
		/* Not fatal: the pictures and the log say why they are missing. */
	}
	/* Not restarted: a read that a signal interrupts returns, and the
	 * loop it is in looks at the flag. */
	{
		struct sigaction sa;
		memset(&sa, 0, sizeof sa);
		sa.sa_handler = on_signal;
		sigemptyset(&sa.sa_mask);
		sigaction(SIGINT, &sa, NULL);
		sigaction(SIGTERM, &sa, NULL);
		sigaction(SIGHUP, &sa, NULL);
	}
	int failed = 0, ran = 0;
	if (nonly == 0) {
		Env *all[32];
		const int n = env_select(NULL, all, 32);
		for (int k = 0; k < n && !g_sig; k++) {
			const int f = one(all[k]);
			failed += f;
			ran++;
			if (g_by_hand)
				break;
		}
	} else {
		for (int k = 0; k < nonly && !g_sig; k++) {
			Env *sel[16];
			const int n = env_select(only[k], sel, 16);
			if (n < 0)
				return 2;
			for (int j = 0; j < n && !g_sig; j++) {
				failed += one(sel[j]);
				ran++;
				if (g_by_hand)
					break;
			}
			if (g_by_hand)
				break;
		}
	}
	printf("\n%d environments, %d checks, %d failed\n", ran, g_checks,
		   g_failed);
	/* Ended by a signal: every environment was stopped as one() left it,
	 * and the desk is put back by the exit. */
	if (g_sig) {
		printf("stopped by signal %d\n", (int)g_sig);
		return 128 + (int)g_sig;
	}
	/* Nothing ran at all, which is neither a pass nor a finding: 77 is
	 * what automake and meson read as skipped. */
	if (!g_rounds)
		return 77;
	return failed ? 1 : 0;
}
