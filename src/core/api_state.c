/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The public knobs: what the window is doing, and what to ask it to do instead.
 *
 * ---- what "safe from any thread" means here -------------------------------
 *
 *   atomics       what both threads touch: the close flag, cost sampling,
 *                 the transition, text entry.
 *
 *   publish       everything else goes through App::lock. The scene size is a
 *                 pair rather than two atomics: a render thread that latched
 *                 a new width with an old height would allocate an image
 *                 nothing asked for.
 *
 *                 Everything describing the *window* comes back out of the
 *                 App::pub_* block the render thread fills once a frame. None
 *                 of it may be computed here from App::extent, draw_margin,
 *                 draw_scale120 or scene_extent: the render thread writes all
 *                 four, and reading them from another thread is undefined
 *                 rather than merely stale.
 *
 * The window-state bools follow the same rule: each is read from its
 * published copy under the lock the writers hold.
 */

#include "core/app.h"

/* ---- reading ------------------------------------------------------------- */

/* The four window states are the want_* copies every backend writes under
 * App::lock. Fullscreen is the state, not the request: on Wayland and X11 it
 * moves when the compositor or the window manager says so. */
bool fnl_is_fullscreen(const FnlApp *app)
{
	App *a = (App *)app;
	if (!a)
		return false;
	fnl_mutex_lock(&a->lock);
	const bool v = a->want_fullscreen;
	fnl_mutex_unlock(&a->lock);
	return v;
}

bool fnl_is_active(const FnlApp *app)
{
	App *a = (App *)app;
	if (!a)
		return false;
	fnl_mutex_lock(&a->lock);
	const bool v = a->want_active;
	fnl_mutex_unlock(&a->lock);
	return v;
}

/* Published by the render thread once a turn, off the same answer that
 * decides whether the window is parked; see App::pub_hidden. */
bool fnl_is_shown(const FnlApp *app)
{
	App *a = (App *)app;
	return a ? fnl_atomic_load_u32(&a->pub_hidden) == FNL_HIDDEN_NONE : false;
}

/* The same word, so the two never disagree about one turn. */
FnlHiddenReason fnl_hidden_reason(const FnlApp *app)
{
	App *a = (App *)app;
	return a ? (FnlHiddenReason)fnl_atomic_load_u32(&a->pub_hidden)
			 : FNL_HIDDEN_UNKNOWN;
}

bool fnl_is_maximized(const FnlApp *app)
{
	App *a = (App *)app;
	if (!a)
		return false;
	fnl_mutex_lock(&a->lock);
	const bool v = a->want_maximized;
	fnl_mutex_unlock(&a->lock);
	return v;
}

bool fnl_is_pointer_captured(const FnlApp *app)
{
	App *a = (App *)app;
	if (!a)
		return false;
	fnl_mutex_lock(&a->lock);
	const bool v = a->want_captured;
	fnl_mutex_unlock(&a->lock);
	return v;
}

/* The one reader outside the render thread, and the reason App::fps_display is
 * an atomic rather than a plain int. See the field's own note in app.h. */
int fnl_fps(const FnlApp *app)
{
	const App *a = (const App *)app;
	return a ? (int)fnl_atomic_load_u32(&a->fps_display) : 0;
}

/* 1 when the device offers nothing worth multisampling at, or the renderer
 * cannot multisample at all. */
int fnl_max_samples(const FnlApp *app)
{
	const App *a = (const App *)app;
	const FnlRendererVtbl *r = a ? renderer_any(a) : NULL;
	return r ? r->max_samples(a) : 1;
}

/* Whether there is anywhere to render the scene but the window itself. The
 * render scale, FSAA, MLAA and TAAU are one target between them, so this is
 * one question for all four; fnl_max_samples() covers FSAA and nothing else. */
bool fnl_offscreen_supported(const FnlApp *app)
{
	const App *a = (const App *)app;
	const FnlRendererVtbl *r = a ? renderer_any(a) : NULL;
	return r && r->offscreen_scene;
}

/* One mode, not two flags: MSAA and MLAA solve the same problem twice and the
 * frame only ever takes one answer. */
FnlAntialias fnl_antialias(const FnlApp *app)
{
	App *a = (App *)app;
	if (!a)
		return FNL_AA_NONE;
	fnl_mutex_lock(&a->lock);
	const FnlAntialias aa = a->want_aa;
	fnl_mutex_unlock(&a->lock);
	return app_aa_in_force(a, aa);
}

/* App::aa_refused, one word so that any thread reads an answer whole: the
 * mode refused in the low byte, the mode it answered for in the next, and
 * AA_OWED while the frame's mode or scene size has changed and the renderer
 * has not answered again. */
#define AA_ASKED_SHIFT 8u
#define AA_BYTE        0xffu
#define AA_OWED        0x10000u

FnlAntialias app_aa_in_force(const App *a, FnlAntialias aa)
{
	/* The last answer stands while the next is owed: a resize under a refused
	 * mode does not read as the mode back before the new size has said. */
	const uint32_t v = fnl_atomic_load_u32(&a->aa_refused);
	return aa != FNL_AA_NONE && (v & AA_BYTE) == (uint32_t)aa &&
				   (v >> AA_ASKED_SHIFT & AA_BYTE) == (uint32_t)aa
			   ? FNL_AA_NONE
			   : aa;
}

/* The state diff runs at the turn's top (app_publish_window()), before the
 * renderer builds a newly asked mode's images, so FNL_EVENT_ANTIALIAS waits
 * for this answer (events_post_state()); else the turn a mode is asked for
 * would report it and the next its refusal. */
void app_aa_refused(App *a, FnlAntialias refused)
{
	fnl_atomic_store_u32(&a->aa_refused,
						 (uint32_t)a->last_draw.aa << AA_ASKED_SHIFT |
							 (uint32_t)refused);
}

void app_aa_unanswered(App *a)
{
	const uint32_t v = fnl_atomic_load_u32(&a->aa_refused);
	fnl_atomic_store_u32(&a->aa_refused, v | AA_OWED);
}

bool app_aa_answered(const App *a, FnlAntialias aa)
{
	const uint32_t v = fnl_atomic_load_u32(&a->aa_refused);
	return !(v & AA_OWED) && (v >> AA_ASKED_SHIFT & AA_BYTE) == (uint32_t)aa;
}

/* What exists, not what was asked for. With nothing pinned, a pin larger
 * than the area, or a target the device refused, the scene is rendered at
 * the area's own size, so that is the answer rather than 0x0. */
void fnl_scene_size_px(const FnlApp *app, int *w, int *h)
{
	App *a = (App *)app;
	int sw = 0, sh = 0;
	if (a) {
		/* Published rather than read from App::scene_extent, which
		 * scene_set_size() writes on the render thread while this call is
		 * [any]. */
		fnl_mutex_lock(&a->lock);
		sw = a->pub_scene_w;
		sh = a->pub_scene_h;
		fnl_mutex_unlock(&a->lock);
	}
	if (sw > 0 && sh > 0) {
		if (w)
			*w = sw;
		if (h)
			*h = sh;
		return;
	}
	fnl_content_size_px(app, w, h);
}

void fnl_content_size_px(const FnlApp *app, int *w, int *h)
{
	App *a = (App *)app;
	int cw = 0, ch = 0;
	if (a) {
		fnl_mutex_lock(&a->lock);
		cw = a->pub_area_w_px;
		ch = a->pub_area_h_px;
		fnl_mutex_unlock(&a->lock);
	}
	if (w)
		*w = cw;
	if (h)
		*h = ch;
}

void fnl_content_origin_px(const FnlApp *app, int *x, int *y)
{
	App *a = (App *)app;
	int cx = 0, cy = 0;
	if (a) {
		fnl_mutex_lock(&a->lock);
		cx = a->pub_area_x_px;
		cy = a->pub_area_y_px;
		fnl_mutex_unlock(&a->lock);
	}
	if (x)
		*x = cx;
	if (y)
		*y = cy;
}

/* A call rather than a macro, so a caller cannot filter against a stale copy
 * of the library's figure. */
void fnl_min_content_size_pt(const FnlApp *app, int *w, int *h)
{
	(void)app;
	if (w)
		*w = CONTENT_MIN_W;
	if (h)
		*h = CONTENT_MIN_H;
}

/* The same area in logical points, origin included. content_rect() is the
 * decoration layout's own function, so this cannot drift from where the
 * titlebar actually leaves off. */
void fnl_content_rect_pt(const FnlApp *app, int *x, int *y, int *w, int *h)
{
	App *a = (App *)app;
	int cx = 0, cy = 0, cw = 0, ch = 0;
	if (a) {
		fnl_mutex_lock(&a->lock);
		cx = a->pub_cx;
		cy = a->pub_cy;
		cw = a->pub_cw;
		ch = a->pub_ch;
		fnl_mutex_unlock(&a->lock);
	}
	if (x)
		*x = cx;
	if (y)
		*y = cy;
	if (w)
		*w = cw;
	if (h)
		*h = ch;
}

/* How tall the band is for the window as it is: the caller's own under
 * fnl_titlebar_custom(), the library's otherwise, and none in fullscreen.
 * deco_bar_h() is the one definition, under the lock the render thread latches
 * the pair with. */
int fnl_titlebar_height(const FnlApp *app)
{
	App *a = (App *)app;
	if (!a)
		return 0;
	fnl_mutex_lock(&a->lock);
	const int h = deco_bar_h(a, a->want_fullscreen);
	fnl_mutex_unlock(&a->lock);
	return h;
}

bool fnl_titlebar_owned(const FnlApp *app)
{
	App *a = (App *)app;
	if (!a)
		return false;
	fnl_mutex_lock(&a->lock);
	const bool v = a->deco_custom;
	fnl_mutex_unlock(&a->lock);
	return v;
}

/* ---- writing ------------------------------------------------------------- */

/* Everything the caller draws that the library cannot see, as one counter.
 *
 * Under the lock, with the time asked for that it spends and the wait it may
 * have to end: a lost bump is a frame that never re-records. Signalled for a
 * loop at rest, where the next frame is not already coming; a hold it lands
 * in waits out what is left of itself (hold_wait()). */
void fnl_invalidate(FnlApp *app)
{
	App *a = (App *)app;
	if (!a)
		return;
	fnl_mutex_lock(&a->lock);
	a->want_user_gen++;
	/* A frame is coming now, so a time asked for is spent: fnl_invalidate_in()
	 * schedules the next one, and this is it. */
	a->want_draw_at = 0.0;
	/* Only the rest wait ends for this: the late-latch hold and the display
	 * wait ignore it, and a wake there is a futex (SetEvent on Windows,
	 * which stays set) and a turn of the render thread for nothing. A
	 * change landing just before the wait is seen by rest_wait()'s own
	 * look at user_gen. */
	if (a->rest_waiting)
		fnl_cond_signal(&a->cond);
	fnl_mutex_unlock(&a->lock);
}

/* The same, at a time rather than at once. Kept under the lock beside the
 * counter it spends, and never extends a time already pending: a caller that
 * asks again every frame gets one frame an interval, not one an interval from
 * the last ask.
 *
 * The render thread spends it (frame.c), which is where a prerequisite the
 * caller cannot see -- a swapchain to make, a device to build -- is answered
 * before its own frame anyway. */
void fnl_invalidate_in(FnlApp *app, int ms)
{
	App *a = (App *)app;
	if (!a)
		return;
	if (ms <= 0) {
		fnl_invalidate(app);
		return;
	}
	const double at = now_seconds() + (double)ms / 1000.0;
	fnl_mutex_lock(&a->lock);
	if (a->want_draw_at <= 0.0 || at < a->want_draw_at)
		a->want_draw_at = at;
	if (a->rest_waiting)             /* the one wait that re-plans */
		fnl_cond_signal(&a->cond);
	fnl_mutex_unlock(&a->lock);
}

/* ---- the knobs that reach the window server --------------------------------
 *
 * Each records a request under App::lock and wakes the pump with
 * app_wakeup(), which spends it on its own thread -- see App::req and
 * app_drain_requests().
 *
 * They cannot act where they are called. The backend calls behind them read
 * and write the pump's own unguarded state, and a lock here would not fix it:
 * destroying a Wayland proxy the pump may be dispatching an event to is a
 * use-after-free in libwayland, not a torn read. Forwarding is what lets the
 * block be [any], which it has to be -- an application answers its events in
 * on_overlay, on the render thread. */

bool fnl_post(FnlApp *app, void (*fn)(void *ud), void *ud)
{
	return app_post((App *)app, fn, ud);
}

/* The pacing changes with the ask, and the swapchain where the mode differs:
 * nothing else is needed, since the turn compares the mode it was built for
 * with the one asked for (swapchain_stale()). A frame is asked for only where
 * something moved, as fnl_set_cursor() and fnl_set_title() compare first: a
 * caller that says the same every frame would otherwise keep a window that
 * has nothing to draw from ever coming to rest. */
void fnl_set_vsync(FnlApp *app, bool on)
{
	App *a = (App *)app;
	if (!a)
		return;
	/* An edit open under vsync would be typing at a cap the display no
	 * longer paces by -- the spin box names the refresh instead -- and the
	 * cap it would have set is not the old setting vsync off comes back
	 * to. The edit is dropped, not committed. */
	bool moved = false;
	if (on && fnl_atomic_load_bool(&a->ctl_fps_focus)) {
		fnl_atomic_store_bool(&a->ctl_fps_focus, false);
		moved = true;
	}
	if (fnl_atomic_load_bool(&a->vsync) != on) {
		fnl_atomic_store_bool(&a->vsync, on);
		moved = true;
	}
	if (moved)
		fnl_invalidate(a);
}

bool fnl_vsync(const FnlApp *app)
{
	App *a = (App *)app;
	return a ? fnl_atomic_load_bool(&a->vsync) : false;
}

/* Millihertz in 64 bits, so every 32-bit figure fits; the render thread
 * takes it at its next frame (frame_cap_wait()). An edit open in the
 * titlebar's box would commit a figure of the person's over the caller's
 * later, so it is dropped, as fnl_set_vsync() drops it. */
void fnl_set_max_fps(FnlApp *app, uint32_t hz)
{
	App *a = (App *)app;
	if (!a)
		return;
	bool moved = false;
	if (fnl_atomic_load_bool(&a->ctl_fps_focus)) {
		fnl_atomic_store_bool(&a->ctl_fps_focus, false);
		moved = true;
	}
	const uint64_t mhz = (uint64_t)hz * 1000u;
	if (fnl_atomic_load_u64(&a->fps_cap_mhz) != mhz) {
		fnl_atomic_store_u64(&a->fps_cap_mhz, mhz);
		moved = true;
	}
	if (moved)
		fnl_invalidate(a);
}

uint32_t fnl_max_fps(const FnlApp *app)
{
	const App *a = (const App *)app;
	if (!a)
		return 0;
	/* Rounded, for a fraction FNL_MAX_FPS or the MCP port set; past
	 * UINT32_MAX nothing writes. */
	const uint64_t hz = (fnl_atomic_load_u64(&a->fps_cap_mhz) + 500) / 1000;
	return hz > UINT32_MAX ? UINT32_MAX : (uint32_t)hz;
}

void fnl_set_fullscreen(FnlApp *app, bool on)
{
	App *a = (App *)app;
	if (!a || !a->host->backend)
		return;
	fnl_mutex_lock(&a->lock);
	a->req.fullscreen     = true;
	a->req.fullscreen_val = on;
	fnl_mutex_unlock(&a->lock);
	app_wakeup(a);
}

void fnl_minimize(FnlApp *app)
{
	App *a = (App *)app;
	if (!a || !a->host->backend)
		return;
	fnl_mutex_lock(&a->lock);
	a->req.minimize = true;
	fnl_mutex_unlock(&a->lock);
	app_wakeup(a);
}

void fnl_set_maximized(FnlApp *app, bool on)
{
	App *a = (App *)app;
	if (!a || !a->host->backend)
		return;
	fnl_mutex_lock(&a->lock);
	a->req.maximized     = true;
	a->req.maximized_val = on;
	fnl_mutex_unlock(&a->lock);
	app_wakeup(a);
}

/* Both refuse rather than half-act: nothing to drag in fullscreen, no edge to
 * pull while maximized, and a captured pointer is not the user's to hand
 * over.
 *
 * Tested on the *published* copies, inside the critical section that records
 * the request: the is_* fields are the pump thread's and these calls are
 * [any], and a request must not be recorded against a window that stopped
 * qualifying between the guard and the store. */
bool fnl_begin_move(FnlApp *app)
{
	App *a = (App *)app;
	if (!a || !a->host->backend)
		return false;

	fnl_mutex_lock(&a->lock);
	const bool ok = !a->want_fullscreen && !a->want_captured;
	if (ok)
		a->req.move = true;
	fnl_mutex_unlock(&a->lock);

	if (!ok)
		return false;
	app_wakeup(a);
	return true;
}

bool fnl_begin_resize(FnlApp *app, FnlEdge edge)
{
	App *a = (App *)app;
	if (!a || !a->host->backend)
		return false;
	if (edge <= FNL_EDGE_NONE || edge > FNL_EDGE_BOTTOM_RIGHT)
		return false;

	fnl_mutex_lock(&a->lock);
	const bool ok =
		!a->want_fullscreen && !a->want_captured && !a->want_maximized;
	if (ok) {
		a->req.resize      = true;
		a->req.resize_edge = edge;
	}
	fnl_mutex_unlock(&a->lock);

	if (!ok)
		return false;
	app_wakeup(a);
	return true;
}

/* Read by the render loop every turn, at rest too: nothing to wake. */
void fnl_set_cost_sampling(FnlApp *app, bool on)
{
	App *a = (App *)app;
	if (a)
		fnl_atomic_store_bool(&a->cost_sampling, on);
}

unsigned fnl_output_refresh_mhz(const FnlApp *app)
{
	App *a = (App *)app;
	return a ? fnl_atomic_load_u32(&a->out_refresh_mhz) : 0;
}

void fnl_set_scene_motion(FnlApp *app, bool on)
{
	App *a = (App *)app;
	if (!a)
		return;
	/* A window at rest draws nothing until something wakes it, and the
	 * clock starting is a change it cannot see until it draws; an unchanged
	 * setting wakes nothing (fnl_set_vsync()). */
	if (fnl_atomic_load_bool(&a->scene_motion) == on)
		return;
	fnl_atomic_store_bool(&a->scene_motion, on);
	fnl_invalidate(app);
}

bool fnl_scene_motion(const FnlApp *app)
{
	App *a = (App *)app;
	return a && fnl_atomic_load_bool(&a->scene_motion);
}

void fnl_set_scene_motion_px(FnlApp *app, float dx_px, float dy_px)
{
	App *a = (App *)app;
	if (!a)
		return;

	/* A figure that is not finite is no motion: it is compared with `==` in
	 * the draw state (a NaN pair would never compare equal, and the window
	 * would never come to rest), and the TAAU resolve would reproject by
	 * it. The caller's own arithmetic is where a division by zero comes
	 * from, so it is turned aside here and not downstream. */
	if (!isfinite(dx_px))
		dx_px = 0.0f;
	if (!isfinite(dy_px))
		dy_px = 0.0f;
	/* Under the lock and as a pair, for the reason fnl_set_scene_size_px()
	 * gives: the two halves of a vector have to cross to the render thread
	 * together, and a reprojection pointed by half of one is worse than none.
	 * Signalled only for a change, and only into the rest wait, as
	 * fnl_invalidate() is: the vector reaches the draw state of a moving
	 * scene alone, whose loop is not at rest and latches it at its next
	 * turn, and a caller sets it every frame -- a wake into the late-latch
	 * hold or the display wait each time, for nothing.
	 *
	 * From on_record it is the frame being recorded's own, whose resolve
	 * comes after the callback (app_scene_motion()): the draw state latched
	 * the pair at the frame's top, before a caller working from FnlFrame
	 * could have known it. */
	if (app_in_scene_record(a))
		a->motion_recorded = true;
	fnl_mutex_lock(&a->lock);
	if (a->want_motion_x != dx_px || a->want_motion_y != dy_px) {
		a->want_motion_x = dx_px;
		a->want_motion_y = dy_px;
		if (a->rest_waiting)
			fnl_cond_signal(&a->cond);
	}
	fnl_mutex_unlock(&a->lock);
}

void fnl_set_frame_stats(FnlApp *app, bool on)
{
	App *a = (App *)app;
	if (!a)
		return;
	if (on)
		fnl_atomic_store_bool(&a->stats_ever, true);
	fnl_atomic_store_bool(&a->stats_on, on);
}

bool fnl_frame_stats(const FnlApp *app, FnlFrameStats *out)
{
	App *a = (App *)app;
	if (!a || !out || out->size < sizeof out->size ||
		!fnl_atomic_load_bool(&a->stats_ever))
		return false;
	FnlFrameStats st;
	fnl_mutex_lock(&a->lock);
	st = a->pub_st;
	fnl_mutex_unlock(&a->lock);
	/* A prefix, for a caller built against a struct that ended sooner;
	 * the struct only ever grows at its end. */
	const size_t n = out->size < sizeof st ? out->size : sizeof st;
	st.size = n;
	memcpy(out, &st, n);
	return true;
}

int fnl_frame_samples(FnlApp *app, FnlFrameSample *out, int max, size_t stride,
					  uint64_t *lost)
{
	App *a = (App *)app;
	if (lost)
		*lost = 0;
	if (!a || !out || max <= 0 || stride < sizeof out->index)
		return 0;
	/* A prefix of each, for a caller built against a shorter struct. */
	const size_t each = stride < sizeof *out ? stride : sizeof *out;
	const double now = now_seconds() - a->started_at;
	int n = 0;
	fnl_mutex_lock(&a->lock);
	while (n < max && a->ring_n > 0) {
		const uint32_t oldest =
			(a->ring_head + FRAME_RING - a->ring_n) % FRAME_RING;
		FnlFrameSample row = a->ring[oldest];
		/* Waiting for its GPU time while it is young, and the frames after
		 * it with it: the order is the order drawn (GPU_HOLD_FRAMES). */
		if (row.gpu_ms == GPU_PENDING) {
			if (!a->ring_done && a->ring_n <= GPU_HOLD_FRAMES &&
				now - row.time < GPU_HOLD_S)
				break;
			row.gpu_ms = -1.0f;
		}
		memcpy((char *)out + (size_t)n * stride, &row, each);
		a->ring_n--;
		n++;
	}
	if (lost) {
		*lost = a->ring_lost;
		a->ring_lost = 0;
	}
	fnl_mutex_unlock(&a->lock);
	return n;
}

void app_frame_shown(App *a, uint64_t index, double mono, bool vblank)
{
	fnl_mutex_lock(&a->lock);
	a->shown_total++;
	if (a->shown_last > 0.0 && mono - a->shown_last > a->shown_gap_max)
		a->shown_gap_max = mono - a->shown_last;
	a->shown_last = mono;
	if (!fnl_atomic_load_bool(&a->stats_on)) {
		fnl_mutex_unlock(&a->lock);
		return;
	}
	const FnlFrameShown s = { index, mono - a->started_at, vblank };
	a->shown[a->shown_head] = s;
	a->shown_head = (a->shown_head + 1) % FRAME_RING;
	if (a->shown_n < FRAME_RING)
		a->shown_n++;
	else
		a->shown_lost++;
	fnl_mutex_unlock(&a->lock);
}

void app_present_numbered(App *a, uint64_t index, uint32_t number, double at)
{
	const uint32_t cap = sizeof a->numbered / sizeof a->numbered[0];
	if (a->numbered_n) {
		const uint32_t last =
			a->numbered[(a->numbered_head + cap - 1) % cap].number;
		/* Signed, so a count that wraps still runs forward. */
		if ((int32_t)(number - last) <= 0) {
			a->numbered_n = 0;
			a->number_stamped = 0;
		}
	}
	a->numbered[a->numbered_head].number = number;
	a->numbered[a->numbered_head].index = index;
	a->numbered[a->numbered_head].at = at;
	a->numbered_head = (a->numbered_head + 1) % cap;
	if (a->numbered_n < cap)
		a->numbered_n++;
}

void app_present_number_shown(App *a, uint32_t number, double mono, bool vblank)
{
	if (number == a->number_stamped)
		return;
	const uint32_t cap = sizeof a->numbered / sizeof a->numbered[0];
	for (uint32_t i = 1; i <= a->numbered_n; i++) {
		const uint32_t k = (a->numbered_head + cap - i) % cap;
		if (a->numbered[k].number == number) {
			a->number_stamped = number;
			if (mono >= a->numbered[k].at)
				app_frame_shown(a, a->numbered[k].index, mono, vblank);
			return;
		}
	}
}

void app_frame_answered(App *a, uint64_t index)
{
	fnl_mutex_lock(&a->lock);
	fnl_atomic_store_u32(&a->frame_answered, (uint32_t)(index + 1));
	fnl_mutex_unlock(&a->lock);
	fnl_cond_signal(&a->cond); /* after the unlock: no wake into a held mutex */
}

int fnl_frame_shown(FnlApp *app, FnlFrameShown *out, int max, size_t stride,
					uint64_t *lost)
{
	App *a = (App *)app;
	if (lost)
		*lost = 0;
	if (!a || !out || max <= 0 || stride < sizeof out->index)
		return 0;
	const size_t each = stride < sizeof *out ? stride : sizeof *out;
	int n = 0;
	fnl_mutex_lock(&a->lock);
	while (n < max && a->shown_n > 0) {
		const uint32_t oldest =
			(a->shown_head + FRAME_RING - a->shown_n) % FRAME_RING;
		memcpy((char *)out + (size_t)n * stride, &a->shown[oldest], each);
		a->shown_n--;
		n++;
	}
	if (lost) {
		*lost = a->shown_lost;
		a->shown_lost = 0;
	}
	fnl_mutex_unlock(&a->lock);
	return n;
}

double fnl_time(const FnlApp *app)
{
	const App *a = (const App *)app;
	/* started_at is written once, before the window's threads start. */
	return a ? now_seconds() - a->started_at : 0.0;
}

void fnl_set_transition_ms(FnlApp *app, int ms)
{
	App *a = (App *)app;
	if (!a)
		return;
	/* Held to VEIL_MS_MAX: a dissolve is a fraction of a second, and a
	 * figure past a few is a move that never comes. Below zero is none.
	 * One figure for both of the veil's lengths; the fade down is only
	 * ever the fallback's (App::veil_black). */
	if (ms < 0)
		ms = 0;
	if (ms > VEIL_MS_MAX)
		ms = VEIL_MS_MAX;
	fnl_atomic_store_u32(&a->veil_out_ms, (uint32_t)ms);
	fnl_atomic_store_u32(&a->veil_in_ms, (uint32_t)ms);
}

/* What the mode `aa` comes to on the device drawing now. Every mode needs
 * the offscreen target; FSAA also needs a sample count worth having, and
 * TAAU a renderer that draws it. Any thread: both answers are atomics the
 * device build writes. */
static FnlAntialias aa_resolve(const App *a, FnlAntialias aa)
{
	const FnlRendererVtbl *r = renderer_any(a);
	const bool off = r && r->offscreen_scene;
	if (off && aa == FNL_AA_MSAA && r->max_samples(a) > 1)
		return FNL_AA_MSAA;
	/* Supersampling supersedes MLAA: the morph to find stair-steps in is
	 * gone once the scene is area-filtered down, so the mode is not in
	 * force while the render grid is larger than the scene image. The
	 * request is kept and returns when SS does (DESIGN *Supersampling*). */
	if (off && aa == FNL_AA_MLAA)
		return fnl_atomic_load_u32(&a->ss_pct) > (uint32_t)FNL_SS_PCT_MIN
				   ? FNL_AA_NONE
				   : FNL_AA_MLAA;
	if (off && aa == FNL_AA_TAAU && r->temporal_upscale)
		return FNL_AA_TAAU;
	return FNL_AA_NONE;
}

/* The mode in force, set under the lock. Signalled only for a change: the
 * wake is for a render thread parked on a window that is off screen, and
 * an unchanged mode gives it nothing to do. */
static void aa_force(App *a, FnlAntialias want) FNL_REQUIRES(a->lock);
static void aa_force(App *a, FnlAntialias want)
{
	if (a->want_aa != want) {
		a->want_aa = want;
		fnl_cond_signal(&a->cond);
	}
}

/* The request is kept and the mode in force is what the device makes of it,
 * so a caller that reads the value back gets the truth, and the request
 * still holds on the next device (app_aa_settle()). */
void fnl_set_antialias(FnlApp *app, FnlAntialias aa)
{
	App *a = (App *)app;
	if (!a)
		return;
	if (aa != FNL_AA_MSAA && aa != FNL_AA_MLAA && aa != FNL_AA_TAAU)
		aa = FNL_AA_NONE;
	/* Resolved under the lock as well as stored under it: the mode and the
	 * supersampling percent it settles against are then latched together by
	 * fnl_set_supersample(). */
	fnl_mutex_lock(&a->lock);
	a->aa_asked = aa;
	aa_force(a, aa_resolve(a, aa));
	fnl_mutex_unlock(&a->lock);
}

/* Resolved under the lock: a supersampling change and the request it
 * settles must not be read apart by the render thread. */
void app_aa_settle(App *a)
{
	fnl_mutex_lock(&a->lock);
	aa_force(a, aa_resolve(a, a->aa_asked));
	fnl_mutex_unlock(&a->lock);
}

/* Supersampling (DESIGN *Supersampling*): linear percent, held to
 * FNL_SS_PCT_MIN..FNL_SS_PCT_MAX, 100 off. Kept and resolved against the
 * device asking nothing of it beyond the offscreen target every mode already
 * needs; a device that cannot allocate the render target leaves the scene
 * at the base size and draws it as before. A change re-resolves the
 * antialiasing mode too, since SS supersedes MLAA. */
void fnl_set_supersample(FnlApp *app, int percent)
{
	App *a = (App *)app;
	if (!a)
		return;
	if (percent < FNL_SS_PCT_MIN)
		percent = FNL_SS_PCT_MIN;
	if (percent > FNL_SS_PCT_MAX)
		percent = FNL_SS_PCT_MAX;
	/* Stored and resolved under the lock so the render thread cannot latch
	 * the new percent beside the mode that went with the old one. */
	fnl_mutex_lock(&a->lock);
	if ((uint32_t)percent == fnl_atomic_load_u32(&a->ss_pct)) {
		fnl_mutex_unlock(&a->lock);
		return;
	}
	fnl_atomic_store_u32(&a->ss_pct, (uint32_t)percent);
	const FnlAntialias want = aa_resolve(a, a->aa_asked);
	if (a->want_aa != want)
		a->want_aa = want;
	fnl_cond_signal(&a->cond);
	fnl_mutex_unlock(&a->lock);
}

int fnl_supersample(const FnlApp *app)
{
	const App *a = (const App *)app;
	return a ? (int)fnl_atomic_load_u32(&a->ss_pct) : FNL_SS_PCT_MIN;
}

void fnl_release_pointer(FnlApp *app)
{
	App *a = (App *)app;
	if (!a || !a->host->backend)
		return;
	fnl_mutex_lock(&a->lock);
	a->req.release_ptr = true;
	fnl_mutex_unlock(&a->lock);
	app_wakeup(a);
}

/* Forwarded like the rest of the block: which shape is on screen is decided
 * by the backend's pointer path, which is the pump's. */
void fnl_set_cursor(FnlApp *app, FnlCursor shape)
{
	App *a = (App *)app;
	if (!a || !a->host->backend)
		return;
	/* One unsigned compare, so a negative value from a caller's own
	 * arithmetic is out of range rather than an index. */
	if ((unsigned)shape > (unsigned)FNL_CURSOR_WAIT)
		return;
	/* Compared before it is recorded: a caller sets this every frame, and
	 * each request is a wakeup of a pump that would find nothing to do. */
	fnl_mutex_lock(&a->lock);
	const bool moved = a->cursor_asked != shape;
	if (moved) {
		a->cursor_asked   = shape;
		a->req.cursor     = true;
		a->req.cursor_val = shape;
	}
	fnl_mutex_unlock(&a->lock);
	if (moved)
		app_wakeup(a);
}

/* Forwarded as the shape is: the pointer path is the pump's. */
void fnl_set_cursor_hidden(FnlApp *app, bool hidden)
{
	App *a = (App *)app;
	if (!a || !a->host->backend)
		return;
	fnl_mutex_lock(&a->lock);
	const bool moved = a->cursor_hidden_asked != hidden;
	if (moved) {
		a->cursor_hidden_asked     = hidden;
		a->req.cursor_hidden       = true;
		a->req.cursor_hidden_val   = hidden;
	}
	fnl_mutex_unlock(&a->lock);
	if (moved)
		app_wakeup(a);
}

/* A hash of the image and its figures, which is what the call compares: a
 * caller sets the image every frame, and keeping a second copy to compare
 * against would be a copy made per frame. FNV-1a; 0 is kept for "none". */
static uint64_t cursor_image_hash(const uint8_t *rgba, size_t bytes,
								  const int fig[5])
{
	uint64_t h = 0xcbf29ce484222325u;
	for (size_t i = 0; i < bytes; i++)
		h = (h ^ rgba[i]) * 0x100000001b3u;
	for (int i = 0; i < 5; i++)
		h = (h ^ (uint32_t)fig[i]) * 0x100000001b3u;
	return h ? h : 1;
}

/* Converted here, on the caller's thread, into what both window servers
 * take (CursorImage), so the pump only hands it over. Forwarded as the
 * shape is; the copy travels in App::cursor_image_pending, and a second
 * call before the drain replaces the first (latest wins). */
bool fnl_set_cursor_image(FnlApp *app, const uint8_t *rgba, int w, int h,
						  int hot_x, int hot_y, int scale120)
{
	App *a = (App *)app;
	if (!a || !a->host->backend)
		return false;
	if (!scale120)
		scale120 = 120;
	CursorImage *img = NULL;
	uint64_t key     = 0;
	if (rgba) {
		if (w < 1 || w > FNL_CURSOR_IMAGE_MAX || h < 1 ||
			h > FNL_CURSOR_IMAGE_MAX || hot_x < 0 || hot_x >= w ||
			hot_y < 0 || hot_y >= h || scale120 < 1 ||
			scale120 > 120 * 16)
			return false;
		const size_t n = (size_t)w * (size_t)h;
		const int fig[5] = { w, h, hot_x, hot_y, scale120 };
		key = cursor_image_hash(rgba, n * 4u, fig);
		fnl_mutex_lock(&a->lock);
		const bool same = a->cursor_image_asked == key;
		fnl_mutex_unlock(&a->lock);
		if (same)
			return fnl_atomic_load_bool(&a->cursor_image_ok);
		img = malloc(sizeof *img + n * sizeof img->px[0]);
		if (!img)
			return false;
		*img = (CursorImage){ w, h, hot_x, hot_y, scale120 };
		for (size_t i = 0; i < n; i++) {
			const uint8_t *s = rgba + i * 4u;
			const uint32_t al = s[3];
			uint32_t px = al << 24;
			for (int c = 0; c < 3; c++)
				px |= ((s[c] * al + 127u) / 255u) << (16 - 8 * c);
			img->px[i] = px;
		}
	}
	fnl_mutex_lock(&a->lock);
	const bool moved = a->cursor_image_asked != key;
	CursorImage *old = NULL;
	if (moved) {
		a->cursor_image_asked   = key;
		old                     = a->cursor_image_pending;
		a->cursor_image_pending = img;
		a->req.cursor_image     = true;
		img                     = NULL;
	}
	fnl_mutex_unlock(&a->lock);
	free(old);
	free(img); /* another thread asked for this one first */
	if (moved)
		app_wakeup(a);
	return !rgba || fnl_atomic_load_bool(&a->cursor_image_ok);
}

/* Stored and asked for under the lock; compared first, as fnl_set_cursor()
 * is, so a caller setting the same title every frame wakes nothing. Not
 * measured here: the width is the frame's, taken when it latches this
 * string (draw_state_update()), so the bar's layout and its text agree. */
void fnl_set_title(FnlApp *app, const char *utf8)
{
	App *a = (App *)app;
	if (!a || !a->host->backend)
		return;
	char t[TITLE_MAX];
	app_title_copy(t, utf8);
	fnl_mutex_lock(&a->lock);
	const bool moved = strcmp(a->title, t) != 0;
	if (moved) {
		memcpy(a->title, t, sizeof t);
		a->req.title = true;
	}
	fnl_mutex_unlock(&a->lock);
	if (moved)
		app_wakeup(a);
}

/* Text entry. Mostly a flag the pump reads per key from the atomic. The
 * request beside it is for a backend with an input method to enable, which
 * is a call on the pump's own objects. Compared first, as fnl_set_cursor()
 * is, so an unchanged mode does not wake the pump. */
void fnl_set_text_input(FnlApp *app, bool on)
{
	App *a = (App *)app;
	if (!a)
		return;
	fnl_mutex_lock(&a->lock);
	const bool moved = fnl_atomic_load_bool(&a->text_input) != on;
	if (moved) {
		fnl_atomic_store_bool(&a->text_input, on);
		if (a->host->backend)
			a->req.text_mode = true;
	}
	fnl_mutex_unlock(&a->lock);
	if (moved && a->host->backend)
		app_wakeup(a);
}

bool fnl_is_text_input(const FnlApp *app)
{
	const App *a = (const App *)app;
	return a && app_text_input(a);
}

void fnl_set_text_rect_pt(FnlApp *app, int x, int y, int w, int h)
{
	App *a = (App *)app;
	if (!a || !a->host->backend)
		return;
	/* Bounded like every point figure (clamp_pt): the backends add a margin
	 * and multiply by the scale in int. */
	const uint32_t v[4] = { (uint32_t)clamp_pt(x), (uint32_t)clamp_pt(y),
							(uint32_t)clamp_pt(w), (uint32_t)clamp_pt(h) };
	/* A caret is drawn every frame and this is the natural place to say
	 * where, so the unchanged case has to cost nothing -- no request, no
	 * wakeup of a pump that would find the same rectangle.
	 *
	 * The four go under App::text_lock, where app_text_rect() reads them:
	 * four separate atomics are a coherent rectangle only if no reader can
	 * stand between them and take half of one call and half of the next. */
	fnl_mutex_lock(&a->text_lock);
	bool moved = !fnl_atomic_load_bool(&a->text_rect_set);
	for (int i = 0; i < 4; i++)
		if (fnl_atomic_load_u32(&a->text_rect[i]) != v[i])
			moved = true;
	if (moved) {
		for (int i = 0; i < 4; i++)
			fnl_atomic_store_u32(&a->text_rect[i], v[i]);
		fnl_atomic_store_bool(&a->text_rect_set, true);
	}
	fnl_mutex_unlock(&a->text_lock);
	if (!moved)
		return;
	fnl_mutex_lock(&a->lock);
	a->req.text_mode = true;
	fnl_mutex_unlock(&a->lock);
	app_wakeup(a);
}

/* The clipboard's two requests. The string is copied here, on the caller's
 * thread, and handed to the pump by pointer: what is offered to the desktop
 * has to outlive this call by however long another program takes to ask. */
bool fnl_clipboard_set(FnlApp *app, const char *utf8)
{
	App *a = (App *)app;
	if (!a || !a->host->backend || !utf8)
		return false;
	const size_t n = strlen(utf8);
	char *copy = malloc(n + 1);
	if (!copy)
		return false;
	memcpy(copy, utf8, n + 1);
	/* Offered as UTF-8, and refused whole by macOS where it is not. */
	text_mend(copy);

	fnl_mutex_lock(&a->lock);
	/* Two before the pump came round: the newer one is the clipboard. */
	free(a->clip_pending);
	a->clip_pending = copy;
	fnl_mutex_unlock(&a->lock);
	app_wakeup(a);
	return true;
}

void fnl_clipboard_request(FnlApp *app)
{
	App *a = (App *)app;
	if (!a || !a->host->backend)
		return;
	fnl_mutex_lock(&a->lock);
	a->req.clip_get = true;
	fnl_mutex_unlock(&a->lock);
	app_wakeup(a);
}

void fnl_set_scene_size_px(FnlApp *app, int w_px, int h_px)
{
	App *a = (App *)app;
	if (!a)
		return;
	if (w_px < 0)
		w_px = 0;
	if (h_px < 0)
		h_px = 0;

	/* Under the lock and as a pair, for the reason at the top of this file:
	 * the two halves of a size have to cross to the render thread together,
	 * and with them that it is the caller's own and the budget's no longer.
	 * Signalled only for a change, as fnl_set_antialias() is. */
	fnl_mutex_lock(&a->lock);
	const bool budgeted = fnl_atomic_load_u32(&a->budget_us) != 0;
	fnl_atomic_store_u32(&a->budget_us, 0);
	if (budgeted || a->want_scene_w != w_px || a->want_scene_h != h_px) {
		a->want_scene_w = w_px;
		a->want_scene_h = h_px;
		fnl_cond_signal(&a->cond);
	}
	fnl_mutex_unlock(&a->lock);
}

/* ---- diagnostics --------------------------------------------------------- */

/* The output the surface is on: want_output, which is latched with the size
 * it belongs to.
 *
 * Copied under the lock into a per-thread slot, the shape fnl_last_error()
 * has. The backends rewrite want_output under App::lock and this call is
 * [any], so a pointer into that buffer could be read *unterminated*
 * mid-snprintf, not merely stale. */
const char *fnl_output_name(const FnlApp *app)
{
	static FNL_THREAD_LOCAL char snap[OUTPUT_NAME_MAX];
	App *a = (App *)app;
	if (!a)
		return "";
	fnl_mutex_lock(&a->lock);
	memcpy(snap, a->want_output, sizeof snap);
	fnl_mutex_unlock(&a->lock);
	snap[sizeof snap - 1] = '\0';
	return snap;
}

const char *fnl_present_mode(const FnlApp *app)
{
	const App *a = (const App *)app;
	const FnlRendererVtbl *r = a ? renderer_any(a) : NULL;
	return r ? r->present_mode_name(a) : "";
}

/* The two seams, named: which backend and which renderer drive the device
 * that fnl_gpu_name() names. Both are string literals off the dispatch
 * tables, so a caller may keep the pointer; the renderer's changes with a
 * move to another one. */
const char *fnl_backend_name(const FnlApp *app)
{
	const App *a = (const App *)app;
	return a && a->host->backend ? BACKEND(a)->name : "";
}

FnlBackend fnl_backend(const FnlApp *app)
{
	const App *a = (const App *)app;
	return a && a->host->backend ? (FnlBackend)BACKEND(a)->id
								 : FNL_BACKEND_DEFAULT;
}

const char *fnl_window_host(const FnlApp *app)
{
	const App *a = (const App *)app;
	return a && a->host->backend ? BACKEND(a)->host(a) : "";
}

const char *fnl_renderer_name(const FnlApp *app)
{
	const App *a = (const App *)app;
	const FnlRendererVtbl *r = a ? renderer_any(a) : NULL;
	return r ? r->name : "";
}

/* Under the lock and as a pair: a width from one monitor beside a height from
 * another is a box no screen has. */
void fnl_output_size_pt(const FnlApp *app, int *w, int *h)
{
	App *a = (App *)app;
	int ow = 0, oh = 0;
	if (a) {
		fnl_mutex_lock(&a->lock);
		ow = a->want_out_w_pt;
		oh = a->want_out_h_pt;
		fnl_mutex_unlock(&a->lock);
	}
	if (w)
		*w = ow;
	if (h)
		*h = oh;
}

/* The published scale, not scale120() directly: that reads App::draw_scale120,
 * which the render loop writes, and this call is [any]. See App::pub_*. */
int fnl_scale120(const FnlApp *app)
{
	App *a = (App *)app;
	if (!a)
		return 120;
	fnl_mutex_lock(&a->lock);
	const int s = a->pub_scale120 > 0 ? a->pub_scale120 : 120;
	fnl_mutex_unlock(&a->lock);
	return s;
}

/* The renderer's, under the lock: the space and the target's unit it last
 * resolved, and the peak a backend or renderer last knew. */
bool fnl_output_color(const FnlApp *app, FnlOutputColor *out)
{
	App *a = (App *)app;
	if (!a || !out)
		return false;
	fnl_mutex_lock(&a->lock);
	*out = a->pub_color;
	fnl_mutex_unlock(&a->lock);
	/* Seeded at fnl_init() and clamped by the publisher: a copy taken before
	 * either says 1.0 rather than zero. */
	if (!(out->sdr_scale > 0.0f))
		out->sdr_scale = 1.0f;
	if (!(out->peak >= 1.0f))
		out->peak = 1.0f;
	return true;
}

bool fnl_output_hdr(const FnlApp *app, FnlOutputHdr *out)
{
	App *a = (App *)app;
	if (!a || !out || out->size < sizeof out->size)
		return false;
	fnl_mutex_lock(&a->lock);
	FnlOutputHdr h = a->pub_hdr;
	/* FNL_COLOR's space is the one there is. */
	if (a->color_named && a->pub_color.space == FNL_COLOR_SRGB)
		h.offered = false;
	fnl_mutex_unlock(&a->lock);
	/* A prefix, as fnl_frame_stats() gives one. */
	const size_t n = out->size < sizeof h ? out->size : sizeof h;
	h.size = n;
	memcpy(out, &h, n);
	return true;
}

/* The host's, and one store for all its windows: each render thread takes it
 * at the top of its turn (colour_owed()), so a window whose device goes
 * because another's went first rebuilds for the same colour. */
void fnl_request_color(FnlApp *app, FnlColorSpace space)
{
	App *a = (App *)app;
	if (!a || (int)space < 0 || space >= FNL_COLOR_COUNT)
		return;
	if (a->color_named) {
		if (!fnl_atomic_load_bool(&a->host->color_refused_said)) {
			fnl_atomic_store_bool(&a->host->color_refused_said, true);
			fnl_log(FNL_LOG_INFO, "FNL_COLOR names the colour, so a request "
								  "for another is not taken");
		}
		return;
	}
	if (fnl_atomic_load_u32(&a->host->want_color) == (uint32_t)space)
		return;
	fnl_atomic_store_u32(&a->host->want_color, (uint32_t)space);
	/* This window's next frame, and by the pump every other's: the list of
	 * them is the main thread's. */
	fnl_invalidate(a);
	app_wakeup(a);
}

/* ---- display modes and outputs ---------------------------------------------
 *
 * Read through the seam each time rather than kept here: the lists are the
 * backend's, fixed at open but for which entry is current, and the getters
 * are [any] -- FnlBackendVtbl::modes says what makes that safe. */

int fnl_mode_count(const FnlApp *app)
{
	const App *a = (const App *)app;
	if (!a || !a->host->backend)
		return 0;
	FnlMode modes[OUTPUT_MODES_MAX];
	int cur;
	return BACKEND(a)->modes(a, modes, OUTPUT_MODES_MAX, &cur);
}

bool fnl_mode_get(const FnlApp *app, int i, FnlMode *mode)
{
	const App *a = (const App *)app;
	if (!a || !a->host->backend || !mode || i < 0)
		return false;
	FnlMode modes[OUTPUT_MODES_MAX];
	int cur;
	const int n = BACKEND(a)->modes(a, modes, OUTPUT_MODES_MAX, &cur);
	if (i >= n)
		return false;
	*mode = modes[i];
	return true;
}

bool fnl_mode_current(const FnlApp *app, FnlMode *mode)
{
	const App *a = (const App *)app;
	if (!a || !a->host->backend || !mode)
		return false;
	FnlMode modes[OUTPUT_MODES_MAX];
	int cur;
	const int n = BACKEND(a)->modes(a, modes, OUTPUT_MODES_MAX, &cur);
	if (cur < 0 || cur >= n)
		return false;
	*mode = modes[cur];
	return true;
}

void fnl_request_mode(FnlApp *app, const FnlMode *mode)
{
	App *a = (App *)app;
	if (!a || !a->host->backend || !mode || mode->w_px <= 0 || mode->h_px <= 0)
		return;
	fnl_mutex_lock(&a->lock);
	a->req.mode     = true;
	a->req.mode_val = *mode;
	fnl_mutex_unlock(&a->lock);
	app_wakeup(a);
}

/* Stored at once, so the getter answers what was asked; the request is what
 * the pump spends on the backend, which reads the stored value then. */
static void fit_request(App *a, FnlAtomicU32 *knob, uint32_t v)
{
	fnl_atomic_store_u32(knob, v);
	fnl_mutex_lock(&a->lock);
	a->req.fit = true;
	fnl_mutex_unlock(&a->lock);
	app_wakeup(a);
}

void fnl_set_aspect(FnlApp *app, FnlAspect how)
{
	App *a = (App *)app;
	if (!a || !a->host->backend || (unsigned)how > (unsigned)FNL_ASPECT_STRETCH)
		return;
	fit_request(a, &a->aspect_fit, (uint32_t)how);
}

FnlAspect fnl_aspect(const FnlApp *app)
{
	const App *a = (const App *)app;
	return a ? (FnlAspect)fnl_atomic_load_u32(&a->aspect_fit)
			 : FNL_ASPECT_SQUEEZE;
}

void fnl_set_overscan(FnlApp *app, FnlOverscan how)
{
	App *a = (App *)app;
	if (!a || !a->host->backend || (unsigned)how > (unsigned)FNL_OVERSCAN_KEEP)
		return;
	fit_request(a, &a->overscan_fit, (uint32_t)how);
}

FnlOverscan fnl_overscan(const FnlApp *app)
{
	const App *a = (const App *)app;
	return a ? (FnlOverscan)fnl_atomic_load_u32(&a->overscan_fit)
			 : FNL_OVERSCAN_PC_TIMING;
}

void fnl_set_rates(FnlApp *app, FnlRates which)
{
	App *a = (App *)app;
	if (!a || !a->host->backend ||
		(unsigned)which > (unsigned)FNL_RATES_NATIVE)
		return;
	fit_request(a, &a->rates_fit, (uint32_t)which);
}

FnlRates fnl_rates(const FnlApp *app)
{
	const App *a = (const App *)app;
	return a ? (FnlRates)fnl_atomic_load_u32(&a->rates_fit)
			 : FNL_RATES_NATIVE;
}

float fnl_pixel_aspect(const FnlApp *app)
{
	App *a = (App *)app;
	if (!a)
		return 1.0f;
	fnl_mutex_lock(&a->lock);
	const float par = a->want_pixel_aspect;
	fnl_mutex_unlock(&a->lock);
	return par > 0.0f ? par : 1.0f;
}

int fnl_output_count(const FnlApp *app)
{
	const App *a = (const App *)app;
	if (!a || !a->host->backend)
		return 0;
	char names[OUTPUTS_MAX][OUTPUT_NAME_MAX];
	int cur;
	return BACKEND(a)->outputs(a, names, OUTPUTS_MAX, &cur);
}

const char *fnl_output_name_at(const FnlApp *app, int i)
{
	static FNL_THREAD_LOCAL char snap[OUTPUT_NAME_MAX];
	const App *a = (const App *)app;
	snap[0] = '\0';
	if (!a || !a->host->backend || i < 0)
		return snap;
	char names[OUTPUTS_MAX][OUTPUT_NAME_MAX];
	int cur;
	if (i < BACKEND(a)->outputs(a, names, OUTPUTS_MAX, &cur))
		snprintf(snap, sizeof snap, "%s", names[i]);
	return snap;
}

void fnl_request_output(FnlApp *app, const char *name)
{
	App *a = (App *)app;
	if (!a || !a->host->backend || !name || !name[0])
		return;
	fnl_mutex_lock(&a->lock);
	a->req.output = true;
	snprintf(a->req.output_name, sizeof a->req.output_name, "%s", name);
	fnl_mutex_unlock(&a->lock);
	app_wakeup(a);
}

/* ---- the GPUs ---------------------------------------------------------------
 *
 * The list is the renderers' (app_gpu_list_publish(), app_gpu_list_others()),
 * read under App::lock like gpu_name; the request is the render loop's to
 * spend, since the move is a rebuild of the device, or of the renderer
 * (gpu_switch_owed() in src/core/frame.c). */

int fnl_gpu_count(const FnlApp *app)
{
	App *a = (App *)app;               /* the lock is not const */
	if (!a)
		return 0;
	fnl_mutex_lock(&a->lock);
	const int n = a->gpu_list_n;
	fnl_mutex_unlock(&a->lock);
	return n;
}

int fnl_gpu_current(const FnlApp *app)
{
	App *a = (App *)app;
	if (!a)
		return -1;
	fnl_mutex_lock(&a->lock);
	const int cur = a->gpu_list_cur;
	fnl_mutex_unlock(&a->lock);
	return cur;
}

const char *fnl_gpu_name_at(const FnlApp *app, int i)
{
	static FNL_THREAD_LOCAL char snap[GPU_NAME_MAX];
	App *a = (App *)app;
	snap[0] = '\0';
	if (!a || i < 0)
		return snap;
	fnl_mutex_lock(&a->lock);
	if (i < a->gpu_list_n)
		memcpy(snap, a->gpu_list[i].name, sizeof snap);
	fnl_mutex_unlock(&a->lock);
	return snap;
}

const char *fnl_gpu_via_at(const FnlApp *app, int i)
{
	(void)app;
	(void)i;
	return "";
}

const char *fnl_renderer_via(const FnlApp *app)
{
	(void)app;
	return "";
}

FnlGpuKind fnl_gpu_kind_at(const FnlApp *app, int i)
{
	App *a = (App *)app;
	if (!a || i < 0)
		return FNL_GPU_KIND_UNKNOWN;
	fnl_mutex_lock(&a->lock);
	const FnlGpuKind k =
		i < a->gpu_list_n ? a->gpu_list[i].kind : FNL_GPU_KIND_UNKNOWN;
	fnl_mutex_unlock(&a->lock);
	return k;
}

FnlRenderer fnl_gpu_renderer_at(const FnlApp *app, int i)
{
	App *a = (App *)app;
	if (!a || i < 0)
		return FNL_RENDERER_DEFAULT;
	fnl_mutex_lock(&a->lock);
	const FnlRenderer r =
		i < a->gpu_list_n ? a->gpu_list[i].renderer : FNL_RENDERER_DEFAULT;
	fnl_mutex_unlock(&a->lock);
	return r;
}

/* Recorded and the render thread woken, as fnl_invalidate() wakes it: the
 * loop spends the wish at the top of its next turn. */
void fnl_request_gpu(FnlApp *app, int i)
{
	App *a = (App *)app;
	if (!a || i < 0)
		return;
	fnl_mutex_lock(&a->lock);
	if (i < a->gpu_list_n && i != a->gpu_list_cur) {
		a->gpu_req = i + 1;
		a->gpu_req_entry = a->gpu_list[i];
		a->want_user_gen++;
		fnl_cond_signal(&a->cond);
	}
	fnl_mutex_unlock(&a->lock);
}

void fnl_request_size_pt(FnlApp *app, int w_pt, int h_pt)
{
	App *a = (App *)app;
	if (!a || !a->host->backend)
		return;
	/* Bounded before it is recorded (see clamp_pt in app.h). The backends
	 * already refuse the other end -- a request of zero or less is not a
	 * window -- so only the ceiling is applied here. */
	fnl_mutex_lock(&a->lock);
	a->req.size   = true;
	a->req.size_w = clamp_pt(w_pt);
	a->req.size_h = clamp_pt(h_pt);
	fnl_mutex_unlock(&a->lock);
	app_wakeup(a);
}

/* Spent by the render thread (scene_budget_step() in frame.c) as the cost
 * figures are published. Off, the scene is native again: the size the
 * budget chose was the library's, not the caller's. */
void fnl_set_scene_budget_ms(FnlApp *app, double ms)
{
	App *a = (App *)app;
	if (!a)
		return;
	/* Held to a microsecond and a thousand seconds: a NaN or a negative is
	 * off, as 0 is. */
	uint32_t us = 0;
	if (isfinite(ms) && ms > 0.0)
		us = ms >= 1e6 ? 1000000000u
			 : ms < 1e-3 ? 1u : (uint32_t)(ms * 1000.0);
	const uint32_t was = fnl_atomic_load_u32(&a->budget_us);
	if (us != 0 && was == 0) {
		fnl_atomic_add_u32(&a->budget_gen, 1);
		/* The titlebar's scaling box says a size is pinned: with the
		 * library sizing the scene none is, and ticking it again pins one
		 * and turns the budget off (fnl_set_scene_size_px()). */
		fnl_atomic_store_bool(&a->ctl_check[CTL_CHECK_SCALE], false);
	}
	if (us == 0 && was != 0)
		fnl_set_scene_size_px(app, 0, 0); /* which ends the budget */
	else
		fnl_atomic_store_u32(&a->budget_us, us);
	fnl_invalidate(app);
}

/* From the same two answers fnl_offscreen_supported() and fnl_max_samples()
 * give, so the mask cannot promise a target those deny. */
uint32_t fnl_scene_targets(const FnlApp *app)
{
	const App *a = (const App *)app;
	if (!a)
		return 0;
	uint32_t m = 1u << FNL_TARGET_DIRECT;
	if (fnl_offscreen_supported(app)) {
		m |= 1u << FNL_TARGET_OFFSCREEN;
		if (fnl_max_samples(app) > 1)
			m |= 1u << FNL_TARGET_OFFSCREEN_MS;
	}
	/* The copied scene is Vulkan's alone: Direct3D 12's and Metal's layout
	 * calls refuse it. */
	const FnlRendererVtbl *r = renderer_any(a);
	if (a->scene_transfer && r && r->api == FNL_RENDERER_VULKAN)
		m |= 1u << FNL_TARGET_TRANSFER;
	return m;
}

/* m (column-major, m[c * 4 + r]) times the column v. */
static void mat4_mul_vec(const double m[16], const double v[4], double out[4])
{
	for (int r = 0; r < 4; r++)
		out[r] = m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] +
				 m[12 + r] * v[3];
}

/* The inverse by cofactors, in doubles: a projection's entries span orders
 * of magnitude, and the motion is the small difference of two of its
 * products. False for a matrix with no inverse. */
static bool mat4_invert(const float in[16], double out[16])
{
	double m[16], inv[16];
	for (int i = 0; i < 16; i++)
		m[i] = (double)in[i];
	inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] -
			 m[9] * m[6] * m[15] + m[9] * m[7] * m[14] +
			 m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
	inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] +
			 m[8] * m[6] * m[15] - m[8] * m[7] * m[14] -
			 m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
	inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] -
			 m[8] * m[5] * m[15] + m[8] * m[7] * m[13] +
			 m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
	inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] +
			  m[8] * m[5] * m[14] - m[8] * m[6] * m[13] -
			  m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
	inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] +
			 m[9] * m[2] * m[15] - m[9] * m[3] * m[14] -
			 m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
	inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] -
			 m[8] * m[2] * m[15] + m[8] * m[3] * m[14] +
			 m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
	inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] +
			 m[8] * m[1] * m[15] - m[8] * m[3] * m[13] -
			 m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
	inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] -
			  m[8] * m[1] * m[14] + m[8] * m[2] * m[13] +
			  m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
	inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] -
			 m[5] * m[2] * m[15] + m[5] * m[3] * m[14] +
			 m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
	inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] +
			 m[4] * m[2] * m[15] - m[4] * m[3] * m[14] -
			 m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
	inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] -
			  m[4] * m[1] * m[15] + m[4] * m[3] * m[13] +
			  m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
	inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] +
			  m[4] * m[1] * m[14] - m[4] * m[2] * m[13] -
			  m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
	inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] +
			 m[5] * m[2] * m[11] - m[5] * m[3] * m[10] -
			 m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
	inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] -
			 m[4] * m[2] * m[11] + m[4] * m[3] * m[10] +
			 m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
	inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] +
			  m[4] * m[1] * m[11] - m[4] * m[3] * m[9] -
			  m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
	inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] -
			  m[4] * m[1] * m[10] + m[4] * m[2] * m[9] +
			  m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
	const double det =
		m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
	if (!isfinite(det) || fabs(det) < 1e-300)
		return false;
	for (int i = 0; i < 16; i++)
		out[i] = inv[i] / det;
	return true;
}

/* The direction the previous frame's centre looked along, as a point at
 * infinity -- the line through two depths of the centre's ray, unprojected,
 * with its w cancelled -- carried through the new matrix: where the far
 * picture that sat in the middle sits now. A point at infinity has no
 * depth, so reversed and infinite depth ranges do not matter, and the
 * camera's own travel is no part of it: what a turn moves, which is what
 * a whole picture's shift can stand for. */
void fnl_set_scene_motion_vp(FnlApp *app, const FnlFrame *frame,
							 const float prev_vp[16], const float vp[16],
							 bool clip_y_up)
{
	if (!app)
		return;
	float dx = 0.0f, dy = 0.0f;
	double inv[16];
	if (frame && prev_vp && vp && frame->scene_w_px > 0 &&
		frame->scene_h_px > 0 && mat4_invert(prev_vp, inv)) {
		const double c0[4] = { 0.0, 0.0, 0.25, 1.0 };
		const double c1[4] = { 0.0, 0.0, 0.75, 1.0 };
		double h0[4], h1[4], d[4], was[4], now[4], old[16], cur[16];
		mat4_mul_vec(inv, c0, h0);
		mat4_mul_vec(inv, c1, h1);
		for (int i = 0; i < 4; i++)
			d[i] = h1[i] * h0[3] - h0[i] * h1[3];
		d[3] = 0.0;
		for (int i = 0; i < 16; i++) {
			old[i] = (double)prev_vp[i];
			cur[i] = (double)vp[i];
		}
		/* Facing the way the camera looked, which the line has no sense
		 * of: the side the previous matrix puts in front. */
		mat4_mul_vec(old, d, was);
		if (was[3] < 0.0)
			for (int i = 0; i < 3; i++)
				d[i] = -d[i];
		mat4_mul_vec(cur, d, now);
		/* Behind the new camera, or a projection with no perspective,
		 * which has no point at infinity in view: no figure to give. */
		if (fabs(was[3]) > 0.0 && now[3] > 1e-12 * fabs(was[3])) {
			const double nx = now[0] / now[3];
			const double ny = (clip_y_up ? -now[1] : now[1]) / now[3];
			dx = (float)(nx * 0.5 * frame->scene_w_px);
			dy = (float)(ny * 0.5 * frame->scene_h_px);
		}
	}
	fnl_set_scene_motion_px(app, dx, dy);
}

void fnl_set_scene_time_frozen(FnlApp *app, double seconds)
{
	App *a = (App *)app;
	if (!a)
		return;
	uint64_t bits = SCENE_TIME_RUNS;
	if (isfinite(seconds) && seconds >= 0.0)
		memcpy(&bits, &seconds, sizeof bits);
	fnl_atomic_store_u64(&a->scene_frozen, bits);
	fnl_invalidate(app);
}
