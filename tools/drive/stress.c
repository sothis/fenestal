/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * stress: the round over every environment, in C.
 *
 * The outside half -- the window server's answers, the compositor's
 * picture, a hand that goes through it -- is here (env.[ch]); the library's
 * own checks are `round`'s, driven against the same window over its port
 * (`round --socket --keep-alive`), so the 58 checks round already has are
 * not written a second time. One stress check says that round passed, and
 * its own count is folded into the total.
 *
 *   stress [--variant v] [--capture] [--quiet] [--list] [<env>...]
 *
 * An environment's name, and as much of `@machine:device` after it as
 * narrows it, selects it; no name selects every place this machine can
 * drive. A place that cannot run is a skip with the reason, not a failure.
 */
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "env.h"
#include "harness.h"
#include "shot.h"

#define AREA0_W 1280
#define AREA0_H 720
#define BAR_H 34
#define PAUSE 0.3
#define COPIED "fenestal-testbed-copied-this"

static const char *g_variant = "release";
static bool        g_capture;
static const char *g_round_exe;
static char        g_dir[1024];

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

/* The process's share of one core since the last call, in tenths of a per
 * cent: -1 where the system will not say. */
static int cpu_pm(Env *e)
{
	const char *t = mcp_call(env_port(e), "process", "{}");
	return t ? (int)json_num_at(t, "cpu_pm", -1) : -1;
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

/* The share of the middle row that is white, of the frame the library drew:
 * the same row x11_driver.scene_row() reads, in the capture's pixels (the
 * grab ring's margin, then window point times scale). */
static double shot_white(Env *e, int top)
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
	const int    y  = (int)(s.margin +
						 (double)(top + (int)(s.window_h - top) / 2) * sc);
	const double share = pic_white_share(&pic, y);
	pic_free(&pic);
	return share;
}

/* ---- the compositor's titlebar, found by its colour ---------------------- */

/* The bar is authored at 0.16 linear, which is 41 in sRGB, and 31 when the
 * window is not focused; the run has to be as wide as this window, or
 * another window's dark strip answers. stress.py's check_bar(). */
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
			if ((double)wwid < ww)
				ww = (double)wwid;
			if ((double)whid - BAR_H < hh)
				hh = (double)whid - BAR_H;
		}
		check("opens at the default area",
			  near1(s.content_w, ww) && near1(s.content_h, hh),
			  "area");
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
	 * answer on this desk -- and otherwise the output the library names. */
	Mon m;
	if (env_monitor(e, &m) && m.w > 100)
		check("fullscreen is the monitor's size",
			  near1(s.width, (double)m.w) && near1(s.height, (double)m.h),
			  "size");
	else if (before.out_w > 100)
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
 * measured and not assumed. */
static bool drag_at(Env *e, double x0, double y0, double x1, double y1,
					int steps, int *dx, int *dy)
{
	int ax = 0, ay = 0, bx = 0, by = 0;
	if (!env_move_to(e, x0, y0))
		return false;
	env_pointer(e, &ax, &ay);
	if (!env_press(e, true))
		return false;
	nap(0.05);
	for (int i = 1; i <= steps; i++) {
		if (!env_rel(e, (x1 - x0) / steps, (y1 - y0) / steps))
			return false;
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
 * theirs and drags nothing. environment.py's caption_x(), whose figures are
 * the library's own layout. */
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
 * waited for. */
static void set_size(Env *e, double w, double h)
{
	char args[96];
	snprintf(args, sizeof args, "{\"size\":{\"w\":%d,\"h\":%d}}", (int)w,
			 (int)h);
	ask(env_port(e), "window", "%s", args);
	const double end = mono() + 5.0 * patience();
	State        s   = st_of(e);
	while (mono() < end &&
		   (fabs(s.window_w - w) > 2.0 || fabs(s.window_h - h) > 2.0)) {
		nap(0.1);
		s = st_of(e);
	}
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
	if (!drag_at(e, cx, 17, cx + 120, 17 + 80, 24, &pdx, &pdy)) {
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
	/* Back by what the window itself went: a compositor's drag maps the
	 * pointer's travel to the window's its own way. */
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
		env_rect(e, NULL, NULL, &ww, &hh);
		/* Room for the corner to move into: on a display the window fills,
		 * it has nowhere to go, so the window is taken in first -- the
		 * port's size knob, as stress.py's make_room(). */
		State        sized = st_of(e);
		const double ow    = sized.window_w, oh = sized.window_h;
		bool         took  = false;
		int          wx = 0, wy = 0;
		unsigned     waw = 0, wah = 0;
		if (env_work_area(e, &wx, &wy, &waw, &wah) &&
			((double)ww + 200.0 > (double)waw ||
			 (double)hh + 150.0 > (double)wah)) {
			double nw = 800.0, nh = 600.0;
			if (nw > (double)waw - 200.0)
				nw = (double)waw - 200.0;
			if (nh > (double)wah - 150.0)
				nh = (double)wah - 150.0;
			if (nw < 686.0)
				nw = 686.0;
			if (nh < 200.0)
				nh = 200.0;
			set_size(e, nw, nh);
			took = true;
			env_rect_still(e, NULL, NULL, &ww, &hh);
		}
		State        corner = st_of(e);
		const double ex = corner.window_w - 3, ey = corner.window_h - 3;
		int          gx = 0, gy = 0;
		if (drag_at(e, ex, ey, ex + 120, ey + 90, 20, &gx, &gy))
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
			drag_at(e, s3.window_w - 3, s3.window_h - 3,
					s3.window_w - 3 - (double)grow_x / sc,
					s3.window_h - 3 - (double)grow_y / sc, 20, NULL, NULL);
		}
		env_quiet(e, PAUSE, 2.0);
		unsigned w4 = 0, h4 = 0;
		env_rect_still(e, NULL, NULL, &w4, &h4);
		check("and back from it",
			  abs((int)w4 - (int)ww) <= 20 && abs((int)h4 - (int)hh) <= 20,
			  "size");
		if (took) {
			set_size(e, ow, oh);
			env_rect_still(e, NULL, NULL, &ww, &hh);
		}
	}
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
	 * still be handed frames, so CPU is what says it stopped, as
	 * stress.py's AT_REST does. */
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
		double      end3 = mono() + 4.0 * patience();
		State       t    = st_of(e);
		while (mono() < end3 && t.fps < 5.0) {
			nap(0.1);
			t = st_of(e);
		}
		check("and draws again", t.fps >= 5.0, "fps");
	} else {
		check("and it comes back when activated", false, "not back");
	}
}

/* ---- the clipboard's other program -------------------------------------- */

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
	env_clipboard_put(e, "fenestal-harness-pasted");
	nap(0.3);
	const long m = env_mark(e);
	env_tap(e, "F6");
	const double pend = mono() + 3.0 * patience();
	bool         arrived = false;
	while (mono() < pend && !arrived) {
		env_events(e, 200, "EV clipboard");
		arrived = strstr(env_since(e, m), "EV clipboard") != NULL;
	}
	check("a paste arrives from another program", arrived, "the event");
	env_clipboard_done(e);
}

/* ---- a picture in the overlay ------------------------------------------- */

static void section_picture(Env *e)
{
	section("picture");
	/* The frame the library read back, which every environment can give:
	 * the picture is the one overlay primitive whose state outlives its
	 * own draw. */
	const double drawn = shot_white(e, 40);
	env_tap(e, "I");
	env_quiet(e, PAUSE, 2.0);
	const double gone = shot_white(e, 40);
	env_tap(e, "I");
	env_quiet(e, PAUSE, 2.0);
	const double again = shot_white(e, 40);
	char info[96];
	snprintf(info, sizeof info, "%.1f%% / %.1f%% / %.1f%% of the row white",
			 drawn * 100.0, gone * 100.0, again * 100.0);
	check("a picture in the overlay draws", drawn > 0.03, info);
	check("I takes it away", gone >= 0.0 && gone < 0.01, info);
	check("and it is made again after its destroy", again > 0.03, info);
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
	char *argv[18];
	int   n = 0;
	argv[n++] = (char *)g_round_exe;
	char mcmd[2300] = "";
	if (e->bridge_set) {
		/* A laptop's: the command its connection made -- the Windows
		 * bridge through the agent's ssh, the Mac's through the held
		 * control connection. The Mac's log is fetched, as a bare
		 * machine's; the Windows one is the relay's local file. */
		if (e->remote_log[0]) {
			char fetch[2500];
			snprintf(fetch, sizeof fetch,
					 "ssh -o BatchMode=yes %.400s 'cat %.240s' > '%.900s' "
					 "2>/dev/null",
					 e->dest, e->remote_log, e->log_path);
			if (system(fetch) != 0) {
				/* The checks that read the log say what is missing. */
			}
		}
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
				 "ssh -o BatchMode=yes %.400s LD_LIBRARY_PATH='%.600s' "
				 "'%.600s/fenestal-mcp' %.400s",
				 e->dest, dir, dir, e->sock);
		char fetch[2500];
		snprintf(fetch, sizeof fetch,
				 "ssh -o BatchMode=yes %.400s 'cat %.240s' > '%.900s' "
				 "2>/dev/null",
				 e->dest, e->remote_log, e->log_path);
		if (system(fetch) != 0) {
			/* The checks that read the log say what is missing. */
		}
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
	int  int_checks = 0, int_failed = 0;
	char line[1024];
	size_t len = 0;
	for (;;) {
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
	waitpid(pid, &status, 0);
	const int rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	g_checks += int_checks;
	g_failed += int_failed;
	check("the library's round passed", rc == 0, rc == 0 ? "" : "failed");
}

/* ---- one environment ---------------------------------------------------- */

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
	if (!env_start(e, g_variant)) {
		printf("%-58s skip %s\n", label, env_skip(e));
		fflush(stdout);
		env_stop(e);
		return 0;
	}
	g_port     = env_port(e);
	g_patience = e->slow ? 3 : 1;
	const int checks0 = g_checks, failed0 = g_failed;
	section_opening(e);
	section_geometry(e);
	section_fullscreen(e);
	section_drag(e);
	section_minimize(e);
	section_clipboard(e);
	section_picture(e);
	/* The port serves one client at a time: the library's round is the
	 * next, and this one has asked all it will. */
	env_port_close(e);
	run_round(e);
	const int c = g_checks - checks0, f = g_failed - failed0;
	printf("%-58s %d checks, %d failed\n", label, c, f);
	fflush(stdout);
	env_stop(e);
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
				snprintf(g_dir, sizeof g_dir, "%.900s/../../../build/drive",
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
	int failed = 0, ran = 0;
	if (nonly == 0) {
		Env *all[32];
		const int n = env_select(NULL, all, 32);
		for (int k = 0; k < n; k++) {
			const int f = one(all[k]);
			failed += f;
			ran++;
		}
	} else {
		for (int k = 0; k < nonly; k++) {
			Env *sel[16];
			const int n = env_select(only[k], sel, 16);
			if (n < 0)
				return 2;
			for (int j = 0; j < n; j++) {
				failed += one(sel[j]);
				ran++;
			}
		}
	}
	printf("\n%d environments, %d checks, %d failed\n", ran, g_checks,
		   g_failed);
	return failed ? 1 : 0;
}
