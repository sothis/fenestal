/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The scene's preparation (fnl_scene_prepare(), DESIGN *The scene
 * prepared off the render thread*): the caller's slow work -- a cold
 * driver's pipeline compile -- on a thread of the library's, the window
 * drawing a panel in the scene's place meanwhile. The render thread never
 * waits on the job but at a device's end, where the job's objects must be
 * made before the caller lets them go.
 */
#include "core/app.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* App::prep_permille before the job has said how far it is: the bar
 * sweeps rather than standing at an empty track. */
#define PREP_UNKNOWN UINT32_MAX

#define PREP_PANEL_W 420 /* the panel's least width, points, padding out */
#define PREP_PAD 20
#define PREP_GAP 12
#define PREP_BAR_H 8
#define PREP_SWEEP_S 1.6 /* one pass of the sweep, there and back */

/* The window whose job runs on this thread (app_device_ours()). */
static FNL_THREAD_LOCAL const App *prep_window;

/* The window whose on_gpu_created or on_record runs on this thread: the two
 * callbacks fnl_scene_prepare() is for. Its thread test alone also passes
 * on_gpu_lost, after the device's end has waited out any job, and the main
 * thread between runs: a job started there would outlive its device. */
static FNL_THREAD_LOCAL const App *device_cb;

const App *app_device_cb_enter(const App *a)
{
	const App *was = device_cb;
	device_cb      = a;
	return was;
}

void app_device_cb_leave(const App *was)
{
	device_cb = was;
}

bool app_in_device_cb(const App *a)
{
	return a && device_cb == a;
}

bool app_device_ours(const App *a)
{
	return a && (app_renderer_state_ours(a) || prep_window == a);
}

static void *prep_main(void *p)
{
	App *a      = p;
	prep_window = a;
	a->prep_why = a->prep_job(a->prep_ud, a);
	fnl_atomic_store_bool(&a->prep_done, true);
	return NULL;
}

bool fnl_scene_prepare(FnlApp *app, FnlPrepareFn job, void *ud,
					   const char *what)
{
	App *a = (App *)app;
	if (!a || !job || device_cb != a || !app_renderer_state_ours(a) ||
		a->prep_up)
		return false;
	snprintf(a->prep_what, sizeof a->prep_what, "%s",
			 what && what[0] ? what : "Preparing the scene");
	a->prep_job     = job;
	a->prep_ud      = ud;
	a->prep_why     = NULL;
	a->prep_started = now_seconds();
	fnl_atomic_store_u32(&a->prep_permille, PREP_UNKNOWN);
	fnl_atomic_store_bool(&a->prep_done, false);
	fnl_atomic_store_bool(&a->prep_stop, false);
	fnl_atomic_store_bool(&a->prep_live, true);
	if (!FNL_FAULT("prepare-thread") &&
		fnl_thread_start(&a->prep_thread, prep_main, a)) {
		a->prep_up = true;
		return true;
	}
	/* The work is the caller's either way; only the panel is lost. */
	fnl_log(FNL_LOG_WARN, "no thread for the scene's preparation: it runs "
						  "on the render thread, the window still meanwhile");
	const char *why = job(ud, a);
	fnl_atomic_store_bool(&a->prep_live, false);
	if (why)
		fnl_scene_failed(app, why);
	return true;
}

bool fnl_scene_prepare_progress(FnlApp *app, float done)
{
	App *a = (App *)app;
	if (!a)
		return false;
	/* NaN fails both tests and reads as nothing said. */
	if (done >= 0.0f && done <= 1.0f)
		fnl_atomic_store_u32(&a->prep_permille,
							 (uint32_t)lroundf(done * 1000.0f));
	else if (done > 1.0f)
		fnl_atomic_store_u32(&a->prep_permille, 1000u);
	return !fnl_atomic_load_bool(&a->prep_stop);
}

bool fnl_scene_preparing(const FnlApp *app)
{
	const App *a = (const App *)app;
	return a && fnl_atomic_load_bool(&a->prep_live);
}

/* The join, and what the job said, on the thread that may act on it: the
 * job's writes are the caller's from here, the join being the fence. */
static void prep_join(App *a, bool heed)
{
	fnl_thread_join(a->prep_thread);
	a->prep_up      = false;
	const char *why = a->prep_why;
	a->prep_why     = NULL;
	fnl_atomic_store_bool(&a->prep_live, false);
	if (heed && why)
		fnl_scene_failed((FnlApp *)a, why);
}

bool app_prepare_poll(App *a)
{
	if (a->prep_up && fnl_atomic_load_bool(&a->prep_done))
		prep_join(a, true);
	return a->prep_up;
}

void app_prepare_wait(App *a)
{
	if (!a->prep_up)
		return;
	/* What a job stopped short says is not heard: the device it was made
	 * for is going, and the next on_gpu_created starts again. */
	fnl_atomic_store_bool(&a->prep_stop, true);
	const double t0 = now_seconds();
	const bool done = fnl_atomic_load_bool(&a->prep_done);
	prep_join(a, false);
	if (!done)
		fnl_log(FNL_LOG_INFO, "the scene's preparation was waited out, %.0f ms",
				(now_seconds() - t0) * 1000.0);
}

FnlResult app_prepare_draw(App *a, int w, int h)
{
	if (!a->prep_up)
		return FNL_OK;
	const double now  = now_seconds();
	const uint32_t pm = fnl_atomic_load_u32(&a->prep_permille);
	const int pad = PREP_PAD, gap = PREP_GAP;
	const int uh  = text_height(TEXT_UI);
	char secs[32];
	snprintf(secs, sizeof secs, "%.0f s", floor(now - a->prep_started));

	/* Wide enough for the line it says, never narrower than PREP_PANEL_W,
	 * so a short word does not make a sliver; narrower than the window
	 * only where that is narrow. Centred over everything, the bar
	 * included, as the calibration's panel is. */
	int pw = text_width(a->prep_what, TEXT_UI) + 2 * pad;
	if (pw < PREP_PANEL_W)
		pw = PREP_PANEL_W;
	if (pw > w - 16)
		pw = w - 16;
	const int ph = 2 * pad + uh + gap + PREP_BAR_H + gap + uh;
	const int x = (w - pw) / 2, y = (h - ph) / 2;

	/* Over whatever on_overlay drew, its glyphs issued first. */
	overlay_flush_rects(a);
	overlay_flush_shapes(a);
	const FnlResult rc = text_end(a);

	const float *line = a->pal[COL_LINE_ON];
	overlay_rect(a, x, y, pw, ph, a->pal[COL_CTL_BOX]);
	overlay_rect(a, x, y, pw, 1, line);
	overlay_rect(a, x, y + ph - 1, pw, 1, line);
	overlay_rect(a, x, y, 1, ph, line);
	overlay_rect(a, x + pw - 1, y, 1, ph, line);

	int ty = y + pad;
	text_draw(a, x + pad, ty, TEXT_UI, a->pal[COL_ICON_ON], a->prep_what);
	ty += uh + gap;
	const int track = pw - 2 * pad;
	overlay_rect(a, x + pad, ty, track, PREP_BAR_H, a->pal[COL_CTL_DIM]);
	if (pm != PREP_UNKNOWN) {
		overlay_rect(a, x + pad, ty, (int)((int64_t)track * pm / 1000),
					 PREP_BAR_H, a->pal[COL_CTL_LIVE]);
	} else {
		/* A quarter of the track, there and back: moving says the window
		 * is alive, where a bar that stood would read as hung. */
		const int seg = track / 4;
		double ph01   = fmod(now - a->prep_started, PREP_SWEEP_S);
		ph01         /= PREP_SWEEP_S;
		ph01          = ph01 < 0.5 ? 2.0 * ph01 : 2.0 - 2.0 * ph01;
		const int off = (int)((track - seg) * ph01);
		overlay_rect(a, x + pad + off, ty, seg, PREP_BAR_H,
					 a->pal[COL_CTL_LIVE]);
	}
	ty += PREP_BAR_H + gap;
	text_draw(a, x + pad, ty, TEXT_UI, a->pal[COL_CTL_DIM], secs);
	return rc;
}
