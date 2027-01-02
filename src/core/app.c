/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The library's lifetime: bring up the window and the device, start the render
 * thread, pump the backend's events until the window closes, tear it down.
 *
 * None of it exits: every failure path unwinds to fnl_init(), which gives back
 * a code and leaves nothing half-built. The one #ifdef is about signals,
 * which are an operating system's rather than a window server's.
 *
 * Threading: the calling thread owns the backend's connection and input; the
 * render thread owns everything the graphics API has. They share only the
 * state guarded by App::lock (see app.h).
 */

#include "core/app.h"

#include <limits.h>
#include <signal.h>

/* ---- signals --------------------------------------------------------------
 *
 * Opt-in: a host with its own SIGINT handling would find this had replaced
 * it. What it buys is that a terminating signal becomes the ordinary shutdown
 * path, which releases a captured pointer.
 *
 * Everything the handler touches is allowed there: lock-free atomics (C11
 * restricts a handler to volatile sig_atomic_t and those) and a write() to
 * the wakeup fd. errno is put back because that write() can fail -- EAGAIN
 * on a saturated counter -- inside whatever call the signal interrupted.
 *
 * signal_busy counts the handlers between their load of signal_app and their
 * last use of it. A signal is delivered to any thread, so clearing the
 * pointer does not stop a handler that loaded it a moment before from
 * reaching the App after teardown frees it; teardown waits for the count to
 * fall to zero after the clear. Incremented before the load, so a handler
 * that has not been counted yet will load NULL. */
static FnlAtomicPtr signal_app;
static FnlAtomicU32 signal_busy;

static void on_terminate(int sig)
{
	(void)sig;
	const int saved_errno = errno;
	fnl_atomic_add_u32(&signal_busy, 1);
	App *a = fnl_atomic_load_ptr(&signal_app);
	if (a) {
		/* One window's close, and the host's: a terminating signal ends the
		 * program, not the window that installed the handler. */
		fnl_atomic_store_bool(&a->should_close, true);
		fnl_atomic_store_bool(&a->host->quit, true);
		app_wakeup(a);
	}
	fnl_atomic_add_u32(&signal_busy, UINT32_MAX);
	errno = saved_errno;
}

/* After signal_app is cleared: no handler entering from here on can reach an
 * App, and one already inside finishes in a few instructions. It cannot
 * deadlock against a handler on this thread, which runs to completion before
 * the loop resumes.
 *
 * Bounded, because a handler's thread can be stopped where it stands -- by a
 * debugger, or SIGSTOP -- and teardown must not hang on it for ever. A second
 * is millions of times what the handler takes; past it the wait is given up
 * with a line in the log, the one case in which the free that follows can
 * still race a handler. Sleeps rather than spins, so a handler on a thread
 * this one is starving still gets the core. */
static bool signal_handlers_drain(void)
{
	const double give_up = now_seconds() + 1.0;
	while (fnl_atomic_load_u32(&signal_busy) != 0) {
		if (now_seconds() > give_up) {
			fnl_log(FNL_LOG_WARN, "a signal handler is still running after "
								  "a second; tearing down regardless");
			return false;
		}
		fnl_sleep_seconds(1e-4);
	}
	return true;
}

/* Which signals are taken, and what they were taken from. File scope because
 * a disposition belongs to the process, not to an App. Windows has no
 * sigaction and no SIGHUP; its runtime's signal() covers the other two. */
#if defined(_WIN32)
static const int SIGS[] = { SIGINT, SIGTERM };
static void (*prev_sig[sizeof SIGS / sizeof SIGS[0]])(int);
#else
static const int SIGS[] = { SIGINT, SIGTERM, SIGHUP };
static struct sigaction prev_sig[sizeof SIGS / sizeof SIGS[0]];
#endif

/* Whether prev_sig holds the *host's* dispositions. There is one signal_app,
 * so a second app asking replaces the first, and this stops it saving
 * on_terminate over what has to be put back. [main] only. */
static bool signals_taken;

/* The one #ifdef in the core: signals are an operating system's, not a window
 * server's, so routing this through the backend table would put a windowing
 * name on something that has nothing to do with windows. */
static void install_signal_handlers(App *a)
{
	fnl_atomic_store_ptr(&signal_app, a);

	/* A signal the program was started ignoring -- nohup's SIGHUP, the
	 * SIGINT of a shell's `&` -- stays ignored: taking it would end a
	 * program its parent asked to survive it. Saved all the same, so the
	 * restore puts back what was there. */
	for (size_t i = 0; i < sizeof SIGS / sizeof SIGS[0]; i++) {
#if defined(_WIN32)
		void (*old)(int) = signal(SIGS[i], on_terminate);
		if (old == SIG_IGN)
			signal(SIGS[i], SIG_IGN);
		if (!signals_taken)
			prev_sig[i] = old;
#else
		struct sigaction old;
		if (sigaction(SIGS[i], NULL, &old) == 0 &&
			old.sa_handler == SIG_IGN) {
			if (!signals_taken)
				prev_sig[i] = old;
			continue;
		}
		struct sigaction sa = { .sa_handler = on_terminate };
		sigemptyset(&sa.sa_mask);
		sigaction(SIGS[i], &sa, signals_taken ? NULL : &prev_sig[i]);
#endif
	}
	signals_taken = true;
}

/* Given back at teardown: left installed, the handler finds signal_app null
 * and the process ignores its terminating signals for good. Before
 * signal_app is cleared, so the handler is never installed with nothing
 * behind it; one already entered is waited out by signal_handlers_drain(). */
static void restore_signal_handlers(void)
{
	if (!signals_taken)
		return;
	for (size_t i = 0; i < sizeof SIGS / sizeof SIGS[0]; i++) {
#if defined(_WIN32)
		/* SIG_ERR is what signal() answers when the install failed, and it is
		 * not a disposition to put back. */
		if (prev_sig[i] != SIG_ERR)
			signal(SIGS[i], prev_sig[i]);
#else
		sigaction(SIGS[i], &prev_sig[i], NULL);
#endif
	}
	signals_taken = false;
}

/* ---- the host ------------------------------------------------------------ */

/* The host's accessor. A window's host is where the process-wide state lives;
 * a window with no host is one whose creation failed before the host was
 * made. The field's home is App's, so a second window's host is the first's. */
Host *app_host(App *a)
{
	return a ? a->host : NULL;
}

/* The host's backend state. The core never names a backend's type, so this is
 * the pointer alone; the seam's host entries are what read it. */
struct BackendHostState *app_backend_host(App *a)
{
	return a && a->host ? a->host->backend_host : NULL;
}

/* Whether the host's signals are installed. The window's teardown asks this
 * before giving the process's dispositions back, so a second window's close
 * does not clear the first's registration. */
bool app_signals_installed(const App *a)
{
	return a && a->host && a->host->installed_signals;
}

/* ---- whose thread -------------------------------------------------------- */

/* Which of the library's threads this is (APP_THREAD_MAIN, APP_THREAD_RENDER)
 * and, when it is a render thread, the window it draws for. The window is the
 * one thing this thread-local holds that the enum alone did not: a host runs
 * one render thread per window, so "the render thread" no longer names a
 * window and app_render_window() answers with the one running here. The pump's
 * thread has no window of its own -- it serves every window on the host -- so
 * app_render_window() is NULL there, and a caller asking about a window it
 * holds is answered by identity instead (app_renderer_state_ours()). */
static FNL_THREAD_LOCAL AppThread this_thread;
static FNL_THREAD_LOCAL App *render_window;

void app_thread_set(AppThread t)
{
	this_thread = t;
	render_window = NULL;
}
AppThread app_thread(void)
{
	return this_thread;
}

App *app_render_window(void)
{
	return this_thread == APP_THREAD_RENDER ? render_window : NULL;
}

void app_render_window_set(App *a)
{
	render_window = a;
}

/* render_thread_started is read atomically: the getters that ask this may be
 * called from any thread, and the main thread sets the flag around
 * fnl_start() and fnl_stop(). */
bool app_renderer_state_ours(const App *a)
{
	if (this_thread == APP_THREAD_RENDER)
		/* This render thread's window -- the one whose loop set it. */
		return render_window == a;
	/* The main thread, before fnl_start() has started a render thread for this
	 * window and after fnl_stop() has joined it: no render thread draws it, so
	 * its state is this thread's. A window the main thread does not own has a
	 * render thread running it, which is not this one. */
	return this_thread == APP_THREAD_MAIN &&
		   !fnl_atomic_load_bool(&a->render_thread_started);
}

/* ---- teardown ------------------------------------------------------------ */

/* Ask the render thread to finish and wait for it. */
static void render_thread_stop(App *a)
{
	if (!fnl_atomic_load_bool(&a->render_thread_started))
		return;
	fnl_mutex_lock(&a->lock);
	a->quit = true;
	fnl_cond_signal(&a->cond);
	fnl_mutex_unlock(&a->lock);
	BACKEND(a)->thread_join(a, a->render_thread);
	fnl_atomic_store_bool(&a->render_thread_started, false);
	/* A move under way is waited for to its end: stopped halfway it would
	 * leave the GPU with no driver. */
	app_gpu_driver_join(a);
	if (a->lister_started) {
		fnl_thread_join(a->lister);
		a->lister_started = false;
	}
}

/* Every step is conditional, because this is also the failure path out of
 * fnl_init(): an app that got as far as a display but not as far as a device
 * comes through here with most of these still NULL. */
static void app_teardown(App *a)
{
	/* Before the renderer goes: its swapchain destroy asks whether the
	 * backend still needs a frame of its own on the output (KMS's
	 * kms_scanout_take()). */
	a->tearing_down = true;
	/* First, and it must stay first. A terminating signal arrives on any
	 * thread at any moment, and the handler follows signal_app into
	 * app_wakeup(), which reaches the backend's state -- freed by close()
	 * below. Only the app the handler reaches does this, and only the last
	 * window gives the dispositions back: with another window open the
	 * handler moves to it (below), so the program still ends on a signal.
	 * The flag is the host's, set once for the window that asked. */
	if (a->host && a->host->installed_signals &&
		fnl_atomic_load_ptr(&signal_app) == a) {
		/* The window the handler reaches is going. With another window on
		 * the host, the process's signals stay installed and follow the
		 * handler there: a program that closed the window which asked must
		 * still end on SIGINT, and a second window is not a new program.
		 * The App being left is drained first, as the restore below drains
		 * it, so no handler should still hold it when its backend state
		 * goes -- a handler stopped past the drain's one-second bound is
		 * the case that still can, the same accepted race the restore path
		 * has (signal_handlers_drain()). */
		App *next = NULL;
		for (App *w = a->host->windows; w && !next; w = w->next)
			if (w != a && w->backend_state)
				next = w;
		if (next) {
			fnl_atomic_store_ptr(&signal_app, next);
			(void)signal_handlers_drain();
		} else {
			restore_signal_handlers();
			fnl_atomic_store_ptr(&signal_app, NULL);
			/* Drained, no handler can reach this App again, and the
			 * backends' close() may shut the wakeup descriptor it would
			 * have written to; they keep it open while installed_signals
			 * says a handler might. Not drained -- one is stopped where it
			 * stands -- they still do. */
			if (signal_handlers_drain())
				a->host->installed_signals = false;
		}
	}

	render_thread_stop(a);
	/* After the join, which is the last frame that could hand the port a
	 * line or a picture; before the backend goes, which its wakeup reaches. */
	mcp_close(a);
	/* And the pads' thread, which posts into the queue whose lock goes
	 * below. */
	if (a->host)
		pad_window_gone(a->host, a);
	parts_close(a);

	/* The frame kept for a move's cover, which nothing paints from now:
	 * the render thread is joined and the window's thread is this one. */
	free(a->snap_px);
	a->snap_px    = NULL;
	a->snap_valid = false;
	glyph_atlas_free(a);

	/* The caller's images first: their GPU objects are the device's, and the
	 * call below is what destroys it (FnlRendererVtbl::image_free). The
	 * window's device is entered around them, for a renderer whose context
	 * is current on one thread at a time: without it a second window's would
	 * be destroyed in the survivor's. The leave precedes destroy_instance(),
	 * which frees the renderer state the leave reads. */
	if (a->renderer && a->renderer_ready)
		RENDERER(a)->thread_enter(a);
	/* A run that never delivered its last loss leaves the pixel scene's
	 * objects made: let go here, the queue drained, before the device they
	 * are made on. Then the pictures, which nothing draws from now. */
	if (pixels_gpu_live(a) && a->renderer && a->renderer_ready) {
		RENDERER(a)->wait_idle(a);
		pixels_gpu_lost(a);
	}
	pixels_close(a);
	app_images_free(a);

	/* Both seams, renderer first: the surface belongs to the graphics API and
	 * is built on an object the backend owns, so it has to go before the window
	 * it was made from. */
	if (a->renderer && a->renderer_ready) {
		/* The same teardown device-loss recovery uses, so the two cannot
		 * drift. The cache is worth keeping only if the device is still there
		 * to read it back from. */
		RENDERER(a)->destroy_device_objects(a, !a->device_lost);
		RENDERER(a)->destroy_surface(a);
		RENDERER(a)->thread_leave(a);
		RENDERER(a)->destroy_instance(a);
	}
	/* The window's own state goes here; the host's connection and pump stay
	 * open for the windows beside it and go when the last one does. */
	if (a->host->backend)
		BACKEND(a)->window_close(a);

	if (a->sync_ready) {
		fnl_cond_destroy(&a->cond);
		fnl_mutex_destroy(&a->lock);
		fnl_mutex_destroy(&a->ev_lock);
		fnl_mutex_destroy(&a->text_lock);
		a->sync_ready = false;
	}
	free(a->still_kept); /* a screenshot nobody took */
	a->still_kept = NULL;
	free(a->clip_in);
	free(a->clip_pending);
	free(a->clip_out);
	a->clip_in = a->clip_pending = a->clip_out = NULL;
	free(a->cursor_image);
	free(a->cursor_image_pending);
	a->cursor_image = a->cursor_image_pending = NULL;
	app_icon_unref(a->icon);
	app_icon_unref(a->icon_set);
	app_icon_unref(a->bar_icon);
	a->icon = a->icon_set = a->bar_icon = NULL;
}

/* A dispatch: what a wakeup *is* differs per backend. */
void app_wakeup(App *a)
{
	BACKEND(a)->wakeup(a);
}

void app_request_size_nudge(App *a)
{
	fnl_mutex_lock(&a->lock);
	a->req.nudge_size = true;
	fnl_mutex_unlock(&a->lock);
	app_wakeup(a);
}

/* How long a size asked for beside leaving fullscreen or maximized waits for
 * the server to say the state is left (App::size_owed): a configure is a
 * frame or two, and one that never comes is a refusal. */
#define SIZE_OWED_S 1.0

/* The size asked for, or owed: after the toggles, so that it is answered
 * against the state they leave. */
static void drain_size(App *a, const PendingReq *r)
{
	const double now = now_seconds();
	if ((r->fullscreen && !r->fullscreen_val) ||
		(r->maximized && !r->maximized_val))
		a->size_leave_at = now;
	const bool entering = (r->fullscreen && r->fullscreen_val) ||
						  (r->maximized && r->maximized_val);
	if (entering)
		a->size_leave_at = 0.0;
	/* A minimized window leaves nothing until it is back, whenever that is:
	 * the wait is timed from there (Win32's iconic_settle()). */
	const bool away = !BACKEND(a)->window_on_screen(a);
	const bool leaving =
		a->size_leave_at > 0.0 &&
		(away || now - a->size_leave_at <= SIZE_OWED_S);
	if (r->size || entering)
		a->size_owed = false;
	if (r->size && leaving && (a->is_fullscreen || a->is_maximized)) {
		a->size_owed    = true;
		a->size_owed_w  = r->size_w;
		a->size_owed_h  = r->size_h;
		a->size_owed_at = now;
		return;
	}
	if (r->size) {
		app_request_size(a, r->size_w, r->size_h);
		return;
	}
	if (!a->size_owed)
		return;
	/* The deadline first: a state left later is the user's, by the
	 * titlebar or the server, and no answer to this ask. */
	if (!away && now - a->size_owed_at > SIZE_OWED_S) {
		a->size_owed = false;
	} else if (!a->is_fullscreen && !a->is_maximized) {
		a->size_owed = false;
		app_request_size(a, a->size_owed_w, a->size_owed_h);
	}
}

/* How long FnlInitDesc::output_name waits for its output to be listed. */
#define START_OUTPUT_S 10.0

/* FnlInitDesc::output_name, asked for once the window lists that output:
 * the list arrives some turns after the window opens, and a name asked for
 * before it is one fnl_request_output() would drop. The publish wakes the
 * pump for it (app_publish_outputs()), so a backend that drains only when
 * woken (Win32, Cocoa) still comes here once the name can be found. */
static void start_output_spend(App *a)
{
	if (!a->start_output[0])
		return;
	const double now = now_seconds();
	if (a->start_output_at == 0.0)
		a->start_output_at = now;
	/* Given up at its time, before the list is read: a monitor of that
	 * name that comes later is no reason to move a window settled since. */
	if (now - a->start_output_at > START_OUTPUT_S) {
		fnl_log(FNL_LOG_WARN,
				"output_name: no output is called \"%s\"; the window "
				"stays where it opened",
				a->start_output);
		a->start_output[0] = '\0';
		fnl_atomic_store_bool(&a->start_output_owed, false);
		return;
	}
	char names[OUTPUTS_MAX][OUTPUT_NAME_MAX];
	int cur = -1;
	const int n = BACKEND(a)->outputs(a, names, OUTPUTS_MAX, &cur);
	for (int i = 0; i < n; i++) {
		if (strcmp(names[i], a->start_output) != 0)
			continue;
		if (i != cur)
			BACKEND(a)->set_output(a, a->start_output);
		a->start_output[0] = '\0';
		fnl_atomic_store_bool(&a->start_output_owed, false);
		return;
	}
}

/* Spend what the [any]-thread knobs recorded, on the pump's thread; see
 * App::req. The block is taken under one lock and released before anything
 * is spent: the backend calls below reach back into state this lock guards,
 * and holding it would put every knob's caller behind a compositor round
 * trip. */
void app_drain_requests(App *a)
{
	FNL_ASSERT_THREAD(APP_THREAD_MAIN);
	/* First: a binding the port's input sets off records a request, spent
	 * below on this same turn. */
	if (a->mcp)
		mcp_drain(a);
	fnl_mutex_lock(&a->lock);
	const PendingReq r = a->req;
	memset(&a->req, 0, sizeof a->req);
	char title[TITLE_MAX];
	if (r.title)
		memcpy(title, a->title, sizeof title);
	char *clip      = a->clip_pending;
	a->clip_pending = NULL;
	CursorImage *cursor_image = a->cursor_image_pending;
	a->cursor_image_pending   = NULL;
	AppIcon *icon = r.icon ? app_icon_ref(a->icon_set) : NULL;
	fnl_mutex_unlock(&a->lock);

	/* The toggles first: a size asked for beside a fullscreen or maximize
	 * request must be answered against the state after the toggle. */
	if (r.fullscreen)
		BACKEND(a)->set_fullscreen(a, r.fullscreen_val);
	if (r.maximized)
		BACKEND(a)->set_maximized(a, r.maximized_val);
	if (r.minimize)
		BACKEND(a)->minimize(a);
	if (r.bar)
		deco_apply_custom(a, r.bar_h, r.bar_min_w);
	drain_size(a, &r);
	/* Not beside a size: a new size is what the nudge is for, and the
	 * nudge's way back would be to the size before it. */
	if (r.nudge_size && !r.size)
		BACKEND(a)->nudge_size(a);
	/* The output before the mode: a mode is the output's, so one asked for
	 * beside a move is looked for on the output moved to. */
	if (r.output) {
		BACKEND(a)->set_output(a, r.output_name);
		/* The program's own choice outranks the one it opened with. */
		a->start_output[0] = '\0';
		fnl_atomic_store_bool(&a->start_output_owed, false);
	} else {
		start_output_spend(a);
	}
	if (r.mode)
		BACKEND(a)->set_mode(a, &r.mode_val);
	/* After the mode: the knobs say how a mode is shown, so the one just
	 * asked for is the one they apply to. */
	if (r.fit)
		BACKEND(a)->set_fit(a);
	if (r.release_ptr)
		BACKEND(a)->release_pointer(a);
	/* A caller's move or resize ends any double-click the titlebar was
	 * waiting on, as the library's own drag does (deco_drag): the press
	 * that started it was not a first click. Here, once, for every backend. */
	if (r.move || r.resize) {
		a->titlebar_armed         = false;
		a->last_titlebar_click_ms = 0;
	}
	/* The image and the shape are one decision, made once for both. */
	if (r.cursor_image) {
		free(a->cursor_image);
		a->cursor_image = cursor_image;
		a->cursor_image_gen++;
	}
	if (r.cursor)
		a->cursor = r.cursor_val;
	if (r.cursor_hidden)
		a->cursor_hidden = r.cursor_hidden_val;
	if (r.cursor || r.cursor_image || r.cursor_hidden)
		BACKEND(a)->cursor_changed(a);
	if (r.text_mode)
		BACKEND(a)->text_input_changed(a);
	if (r.title)
		BACKEND(a)->set_title(a, title);
	/* The pump's reference first, so a backend that makes its window again
	 * later tells the new one this icon. */
	if (r.icon) {
		app_icon_unref(a->icon);
		a->icon = icon;
		BACKEND(a)->set_icon(a);
	}
	/* The string changes hands here and is the pump's from now on. Before
	 * the request for one, so that copy-then-paste in one turn pastes what
	 * was copied. */
	if (clip) {
		free(a->clip_out);
		a->clip_out     = clip;
		a->clip_out_len = strlen(clip);
		BACKEND(a)->clipboard_set(a);
	}
	if (r.clip_get)
		BACKEND(a)->clipboard_request(a);
	/* Last: on Cocoa and Win32 either may run a modal loop, which drains
	 * the requests made meanwhile; anything applied after it from this
	 * turn's copy would put an older title, cursor or clipboard back. */
	if (r.move)
		BACKEND(a)->begin_move(a);
	if (r.resize)
		BACKEND(a)->begin_resize(a, r.resize_edge);
}

/* ---- the held set ---------------------------------------------------------
 *
 * One bit per FnlKey, for fnl_key_down(). FNL_KEY_UNKNOWN has none: it is
 * every key the table does not name. */
static bool key_tracked(FnlKey k)
{
	return k > FNL_KEY_UNKNOWN && (unsigned)k < 32u * KEY_HELD_WORDS;
}

/* Load and store rather than an atomic OR, which is sound because the input
 * thread is the only writer. */
static void key_held_set(App *a, FnlKey k, bool down)
{
	if (!key_tracked(k))
		return;
	FnlAtomicU32 *w    = &a->keys_held[(unsigned)k / 32u];
	const uint32_t bit = 1u << ((unsigned)k % 32u);
	const uint32_t cur = fnl_atomic_load_u32(w);
	fnl_atomic_store_u32(w, down ? (cur | bit) : (cur & ~bit));
}

static bool key_held_get(const App *a, FnlKey k)
{
	if (!key_tracked(k))
		return false;
	return (fnl_atomic_load_u32(&a->keys_held[(unsigned)k / 32u]) >>
			((unsigned)k % 32u)) &
		   1u;
}

/* The keys whose press a calibration held back (App::keys_quiet), the input
 * thread's alone. */
static void key_quiet_set(App *a, FnlKey k, bool quiet)
{
	if (!key_tracked(k))
		return;
	const uint32_t bit = 1u << ((unsigned)k % 32u);
	uint32_t *w        = &a->keys_quiet[(unsigned)k / 32u];
	*w                 = quiet ? *w | bit : *w & ~bit;
}

static bool key_quiet_get(const App *a, FnlKey k)
{
	return key_tracked(k) &&
		   ((a->keys_quiet[(unsigned)k / 32u] >> ((unsigned)k % 32u)) & 1u);
}

/* The keys whose press found text entry off (App::keys_typeless). A key the
 * table does not name has no bit, and its repeats are judged by the mode. */
static void key_typeless_set(App *a, FnlKey k, bool typeless)
{
	if (!key_tracked(k))
		return;
	const uint32_t bit = 1u << ((unsigned)k % 32u);
	uint32_t *w        = &a->keys_typeless[(unsigned)k / 32u];
	*w                 = typeless ? *w | bit : *w & ~bit;
}

static bool key_typeless_get(const App *a, FnlKey k)
{
	return key_tracked(k) && ((a->keys_typeless[(unsigned)k / 32u] >>
							   ((unsigned)k % 32u)) &
							  1u);
}

/* Tab or Shift+Tab: move the focus to the next or previous claim that asked
 * for the keyboard, wrapping at the ends, and post FNL_EVENT_CLAIM_FOCUS
 * saying where it landed. A claim that did not ask is
 * never the focus; Tab with none that did leaves the focus where it was.
 *
 * The focus is the library's to move and the caller's to draw: the event is
 * the only thing that changes, and the caller's focus ring is drawn from it
 * the same as every other rectangle. */
static void claim_focus_step(App *a, int dir)
{
	/* The published list, not the one on_overlay is building: that belongs to
	 * the render thread, and the pump is the one walking it. A focus on a
	 * claim that stopped being drawn is the caller's to redraw or drop, and
	 * the list the last frame published is what decides whether it is still
	 * reachable. */
	fnl_mutex_lock(&a->lock);
	const int n  = a->pub_claim_count;
	const int at = a->focus_claim;
	int next     = -1;
	for (int i = 1; i <= n && next < 0; i++) {
		const int cand = ((at < 0 ? (dir > 0 ? -1 : 0) : at) + dir * i + n) % n;
		if (a->pub_claim_focus[cand])
			next = cand;
	}
	fnl_mutex_unlock(&a->lock);

	/* Nothing to move to: the focus stays where it was, which may be on a
	 * claim that no longer asked for it -- the next frame's claims are what
	 * decides. */
	if (next < 0)
		return;
	a->focus_claim       = next;
	FnlEvent ev          = { .type = FNL_EVENT_CLAIM_FOCUS };
	ev.claim_focus.claim = next;
	app_event(a, &ev);
}

/* Flag a change the next frame has to carry rather than the next one the
 * compositor asks for (see App::want_urgent). The signal is what breaks the
 * render thread out of a pacing or late-latch wait to take it on. */
void app_mark_urgent(App *a)
{
	fnl_mutex_lock(&a->lock);
	a->want_urgent = true;
	fnl_cond_signal(&a->cond);
	fnl_mutex_unlock(&a->lock);
}

/* ---- publishing to the render thread --------------------------------------
 *
 * All from the pump thread, the only writer of the want_* block: a compare
 * may be made outside App::lock, and the store takes it because the render
 * thread latches the block whole. */

/* A size the caller asked for, as the window it means: the request names the
 * presentable area, so the titlebar is added. Refused while fullscreen or
 * maximized, which a window server cannot be relied on to decline itself --
 * and so always where the window is the output, which is maximized for its
 * whole life and whose size is a mode (set_mode). */
void app_request_size(App *a, int w_pt, int h_pt)
{
	if (w_pt <= 0 || h_pt <= 0 || a->is_fullscreen || a->is_maximized)
		return;
	/* The floor, here and once: X11 leaves it to the manager's size hints and
	 * Win32 grows the window back, but a floating Wayland window would
	 * publish whatever it was handed until the next configure, which may
	 * never come. */
	int min_w, min_h;
	deco_min_window(a, false, &min_w, &min_h);
	int w = w_pt, h = h_pt + deco_bar_h(a, false);
	if (w < min_w)
		w = min_w;
	if (h < min_h)
		h = min_h;
	BACKEND(a)->request_size(a, w, h);
}

/* The window's size and state as the window server last reported them, with
 * the serial of the configure the frame drawing them answers, if the server
 * keeps one. A flip of fullscreen or maximized is urgent here, for every
 * backend, as Wayland's configure marks it: the frame that shows the new
 * state is not one to pace. */
static void publish_size(App *a, int w_pt, int h_pt, int s120, bool has_serial,
						 uint32_t serial)
{
	fnl_mutex_lock(&a->lock);
	if (a->want_fullscreen != a->is_fullscreen ||
		a->want_maximized != a->is_maximized)
		a->want_urgent = true;
	a->want_w          = w_pt;
	a->want_h          = h_pt;
	a->want_scale120   = s120;
	a->want_fullscreen = a->is_fullscreen;
	a->want_maximized  = a->is_maximized;
	a->cfg_pending     = has_serial;
	if (has_serial)
		a->cfg_serial = serial;
	fnl_cond_signal(&a->cond);
	fnl_mutex_unlock(&a->lock);

	/* A size is a display fact, and one the last publish already said is
	 * not a new one: X11 republishes the same size on purpose, at every
	 * step of a window carried about, and a stamp moved for each would
	 * have the ranking derive its display and hash its list on every turn
	 * of the drag (app_publish_refresh()'s reason). */
	const bool moved = !a->configured || w_pt != a->cur_w || h_pt != a->cur_h;
	a->cur_w      = w_pt;
	a->cur_h      = h_pt;
	a->win_w      = w_pt;
	a->win_h      = h_pt;
	a->configured = true;
	if (moved)
		display_gen_bump(a);

	/* After cur_* and the scale, which the area is measured from. */
	app_reticle_clamp(a);
}

bool app_publish_scale(App *a, int s120)
{
	fnl_mutex_lock(&a->lock);
	const bool moved = a->want_scale120 != s120;
	if (moved) {
		a->want_scale120 = s120;
		fnl_cond_signal(&a->cond);
	}
	fnl_mutex_unlock(&a->lock);
	return moved;
}

/* "srgb", "linear", "pq": the environment's spelling, which the log and the
 * harness share. */
const char *app_color_key(FnlColorSpace space)
{
	switch (space) {
	case FNL_COLOR_EXTENDED_LINEAR: return "linear";
	case FNL_COLOR_PQ:              return "pq";
	default:                        return "srgb";
	}
}

bool app_color_is_hdr(FnlColorSpace space)
{
	return space == FNL_COLOR_EXTENDED_LINEAR || space == FNL_COLOR_PQ;
}

/* The space and the target's unit, under the lock. The peak is the display's
 * while an HDR space is in force and 1.0 while SDR is, so a caller tone-maps
 * for what the output will show. Said once per move, which is what the
 * harness reads to know what a program got. */
void app_publish_color(App *a, FnlColorSpace space, float sdr_scale)
{
	if (!(sdr_scale > 0.0f))
		sdr_scale = 1.0f;
	fnl_mutex_lock(&a->lock);
	const bool say         = !a->color_said || a->pub_color.space != space;
	a->color_said          = true;
	a->pub_color.space     = space;
	a->pub_color.sdr_scale = sdr_scale;
	a->pub_color.peak      = space == FNL_COLOR_SRGB ? 1.0f
													 : a->display_peak;
	if (!(a->pub_color.peak >= 1.0f))
		a->pub_color.peak = 1.0f;
	fnl_mutex_unlock(&a->lock);
	if (say)
		fnl_log(FNL_LOG_INFO, "colour: %s", app_color_key(space));
}

/* The display's headroom, which is the output's peak only while an HDR space
 * is in force: a screen that can show more than SDR white still shows an SDR
 * window at 1.0. */
void app_publish_peak(App *a, float peak)
{
	if (!(peak >= 1.0f))
		peak = 1.0f;
	fnl_mutex_lock(&a->lock);
	a->display_peak     = peak;
	a->display_peak_said = true;
	const bool moved = a->pub_color.space != FNL_COLOR_SRGB &&
					   a->pub_color.peak != peak;
	if (moved)
		a->pub_color.peak = peak;
	fnl_mutex_unlock(&a->lock);
	/* No event says so -- the frames carry it (FnlFrame::color) -- so a
	 * window at rest owes one. */
	if (moved)
		fnl_invalidate(a);
}

void app_output_hdr_unknown(FnlOutputHdr *h)
{
	memset(h, 0, sizeof *h);
	h->size     = sizeof *h;
	h->headroom = h->peak_nits = h->frame_nits = -1.0f;
	h->black_nits = h->white_nits = -1.0f;
	for (int i = 0; i < 2; i++)
		h->red[i] = h->green[i] = h->blue[i] = h->white[i] = -1.0f;
}

/* [App::lock] Taken whole, and counted where it is another. */
static bool output_hdr_take(App *a, const FnlOutputHdr *h)
{
	if (!memcmp(&a->pub_hdr, h, sizeof *h))
		return false;
	a->pub_hdr = *h;
	a->hdr_gen++;
	return true;
}

void app_publish_output_hdr(App *a, const FnlOutputHdr *h)
{
	/* A copy cleared first: the bytes are compared, padding and all. */
	FnlOutputHdr now;
	memset(&now, 0, sizeof now);
	now.size       = sizeof now;
	now.capable    = h->capable;
	now.enabled    = h->enabled;
	now.headroom   = h->headroom;
	now.peak_nits  = h->peak_nits;
	now.frame_nits = h->frame_nits;
	now.black_nits = h->black_nits;
	now.white_nits = h->white_nits;
	memcpy(now.red, h->red, sizeof now.red);
	memcpy(now.green, h->green, sizeof now.green);
	memcpy(now.blue, h->blue, sizeof now.blue);
	memcpy(now.white, h->white, sizeof now.white);
	fnl_mutex_lock(&a->lock);
	now.offered      = a->pub_hdr.offered;
	const bool moved = output_hdr_take(a, &now);
	fnl_mutex_unlock(&a->lock);
	/* The event is posted from a frame, which a window at rest owes. */
	if (moved)
		fnl_invalidate(a);
}

void app_publish_hdr_offered(App *a, bool offered)
{
	fnl_mutex_lock(&a->lock);
	FnlOutputHdr now = a->pub_hdr;
	now.offered      = offered;
	const bool moved = output_hdr_take(a, &now);
	fnl_mutex_unlock(&a->lock);
	if (moved)
		fnl_invalidate(a);
}

/* A figure for when nobody who knows the display has given one: a Vulkan
 * surface's PQ swapchain says nothing of the panel, so PEAK_ASSUMED it is
 * unless the backend, or the bridge on Windows, has already said what the
 * output is. */
void app_publish_peak_default(App *a, float peak)
{
	if (!(peak >= 1.0f))
		peak = 1.0f;
	fnl_mutex_lock(&a->lock);
	if (!a->display_peak_said) {
		a->display_peak = peak;
		if (a->pub_color.space != FNL_COLOR_SRGB)
			a->pub_color.peak = peak;
	}
	fnl_mutex_unlock(&a->lock);
}

void app_publish_size(App *a, int w_pt, int h_pt, int s120)
{
	publish_size(a, w_pt, h_pt, s120, false, 0);
}

void app_publish_size_serial(App *a, int w_pt, int h_pt, int s120,
							 uint32_t serial)
{
	publish_size(a, w_pt, h_pt, s120, true, serial);
}

void app_publish_hidden(App *a)
{
	fnl_mutex_lock(&a->lock);
	a->want_w = 0;
	a->want_h = 0;
	fnl_cond_signal(&a->cond);
	fnl_mutex_unlock(&a->lock);
}

void app_publish_focus(App *a, bool focused)
{
	fnl_mutex_lock(&a->lock);
	a->want_active = focused;
	fnl_mutex_unlock(&a->lock);
	app_mark_urgent(a);
}

/* After the held set has been cleared or seeded, so a caller that re-reads
 * fnl_key_down() from the event sees the set the focus change left.
 *
 * A titlebar press armed when the focus goes is disarmed here, for every
 * backend: whatever took the focus -- a popup, a manager's switcher -- may
 * also take the release, and the next motion would start a move the button
 * no longer holds. Not left to the pointer's leave, which a press on the bar
 * of a window losing focus beneath the pointer never sees. */
void app_post_focus(App *a, bool focused)
{
	if (!focused)
		deco_release(a);
	FnlEvent ev      = { .type = FNL_EVENT_FOCUS };
	ev.focus.focused = focused;
	app_event(a, &ev);
	a->has_focus = focused;
	pad_retarget(a->host);
}

/* Which output the window is on and how much room it has there, in logical
 * points. A NULL name leaves the one last published standing. */
void app_publish_output(App *a, const char *name, int w_pt, int h_pt)
{
	/* The compare under the lock the fields are written under: an [any]
	 * getter reads them there, and the fast path is not this thread's
	 * alone to take. */
	fnl_mutex_lock(&a->lock);
	if (a->want_out_w_pt == w_pt && a->want_out_h_pt == h_pt &&
		(!name || !strcmp(a->want_output, name))) {
		fnl_mutex_unlock(&a->lock);
		return;
	}
	a->want_out_w_pt = w_pt;
	a->want_out_h_pt = h_pt;
	if (name)
		snprintf(a->want_output, sizeof a->want_output, "%s", name);
	display_gen_bump(a); /* what output the window is on */
	fnl_cond_signal(&a->cond); /* for a loop at rest */
	fnl_mutex_unlock(&a->lock);
}

void app_publish_output_mode(App *a, const char *name, int mode_w, int mode_h)
{
	fnl_mutex_lock(&a->lock);
	a->want_out_mode_w = mode_w;
	a->want_out_mode_h = mode_h;
	if (name)
		snprintf(a->want_output, sizeof a->want_output, "%s", name);
	display_gen_bump(a); /* the output's own mode */
	fnl_cond_signal(&a->cond); /* for a loop at rest */
	fnl_mutex_unlock(&a->lock);
}

/* A backend that cannot say leaves it at zero, which keeps the spacing on
 * the period it measures. A rate the last publish already said moves
 * nothing: bumping the generation for it would wake a resting window and
 * re-derive the ranking's display and list hash for a fact that did not
 * change, which a forced output republish at every step of a drag does. */
void app_publish_refresh(App *a, unsigned int mhz)
{
	/* No display is driven at under a hertz or at two thousand, and the loop
	 * spaces its frames by this: a mode that says so, which a screen or a
	 * client of the window server's can, would have it sleep for minutes, or
	 * never. */
	if (mhz < 1000 || mhz > 2000000)
		mhz = 0;
	if (fnl_atomic_load_u32(&a->out_refresh_mhz) == mhz)
		return;
	fnl_atomic_store_u32(&a->out_refresh_mhz, mhz);
	/* The frame's copy, which the output event is diffed from, beside the
	 * size it latches under this lock. */
	fnl_mutex_lock(&a->lock);
	a->want_out_mhz = mhz;
	display_gen_bump(a); /* the refresh rate, which the name carries */
	fnl_cond_signal(&a->cond); /* for a loop at rest */
	fnl_mutex_unlock(&a->lock);
}

/* How wide the window's pixels are shown, 1 for square: fnl_pixel_aspect()'s
 * answer, which only KMS publishes. */
void app_publish_pixel_aspect(App *a, float par)
{
	if (!(par > 0.0f))
		par = 1.0f;
	fnl_mutex_lock(&a->lock);
	a->want_pixel_aspect = par;
	fnl_mutex_unlock(&a->lock);
}

/* A change is a frame owed as well: the output box reads this list, and
 * a move between two monitors of one size and scale changes nothing else
 * the frame compares (fnl_invalidate()'s bump, under the same lock). */
void app_publish_outputs(App *a, char (*names)[OUTPUT_NAME_MAX], int n,
						 int current)
{
	char kept[OUTPUTS_MAX][OUTPUT_NAME_MAX];
	int count = 0, cur = -1;
	for (int i = 0; i < n && count < OUTPUTS_MAX; i++) {
		if (!names[i][0])
			continue;
		if (i == current)
			cur = count;
		snprintf(kept[count++], OUTPUT_NAME_MAX, "%s", names[i]);
	}

	fnl_mutex_lock(&a->lock);
	bool names_same = a->out_count == count;
	for (int i = 0; names_same && i < count; i++)
		names_same = strcmp(a->out_names[i], kept[i]) == 0;
	const bool same = names_same && a->out_current == cur;
	if (!same) {
		if (!names_same)
			a->out_list_gen++; /* FNL_EVENT_OUTPUT_LIST */
		memcpy(a->out_names, kept, (size_t)count * sizeof kept[0]);
		a->out_count   = count;
		a->out_current = cur;
		display_gen_bump(a); /* the window server's outputs changed */
		a->want_user_gen++;
		fnl_cond_signal(&a->cond); /* for a loop at rest */
	}
	fnl_mutex_unlock(&a->lock);
	if (!names_same && fnl_atomic_load_bool(&a->start_output_owed))
		app_wakeup(a);
}

/* A backend that keeps its own list of outputs (KMS) says it changed, for
 * FNL_EVENT_OUTPUT_LIST: the names are the backend's to answer and the
 * generation is all core compares. */
void app_publish_outputs_changed(App *a)
{
	fnl_mutex_lock(&a->lock);
	a->out_list_gen++;
	display_gen_bump(a);
	fnl_cond_signal(&a->cond); /* for a loop at rest */
	fnl_mutex_unlock(&a->lock);
	if (fnl_atomic_load_bool(&a->start_output_owed))
		app_wakeup(a);
}

/* Each axis alone: the offset kept, then the far edge pulled in, then the
 * near one, so a window larger than the room starts at its top-left. */
static int place_axis(int at, int len, int from_at, int to_at, int to_len)
{
	int v = to_at + (at - from_at);
	if (v + len > to_at + to_len)
		v = to_at + to_len - len;
	if (v < to_at)
		v = to_at;
	return v;
}

void app_place_on_output(int x, int y, int w, int h, const FnlRect *from,
						 const FnlRect *to, int *nx, int *ny)
{
	*nx = place_axis(x, w, from->x, to->x, to->w);
	*ny = place_axis(y, h, from->y, to->y, to->h);
}

/* One writer, so a load and a store are the increment. The invalidation is
 * for a window that is not animating, whose loop would otherwise wait for
 * a reason to draw before it saw the count. */
void app_resumed(App *a)
{
	fnl_atomic_store_u32(&a->resumes, fnl_atomic_load_u32(&a->resumes) + 1);
	fnl_invalidate(a);
}

/* The backend's surface no longer describes the output -- KMS set another
 * mode -- and the render thread is to make it again. Counted as resumes is,
 * and before the size that goes with it is published: the render thread
 * asks for the count after each latch of the size (surface_remake_owed()),
 * so no swapchain of the new size is built on the old surface, which a
 * display surface refuses. Counted after, the publish's own signal woke
 * the render thread into that rebuild before the count moved. */
void app_surface_remake(App *a)
{
	fnl_atomic_store_u32(&a->surface_remakes,
						 fnl_atomic_load_u32(&a->surface_remakes) + 1);
	app_mark_urgent(a);
}

/* ---- the presentable area and the reticle ----------------------------------
 *
 * The area in pixels as the pump thread knows it: where it starts inside the
 * window, grab ring excluded, and how big it is. Any out-parameter may be
 * NULL.
 *
 * The size is content_px_for()'s, the one the frame draws: both edges are
 * rounded after the titlebar and the ring have moved them, and so is the
 * corner, less the ring's own rounded width: at a fractional scale
 * scale_pt(cy) alone lands a row from where the frame draws the edge
 * whenever the ring is there. deco_bar_h() and
 * never deco_client(): the calls take the band's *height*, and a flag
 * converts to 1 with nothing to warn of it. */
void app_content_px_rect(const App *a, int *x, int *y, int *w, int *h)
{
	const int s120 = want_s120(a);
	const int bar  = deco_bar_h(a, a->is_fullscreen);
	const int m    = deco_margin(a, a->is_fullscreen);
	int cx, cy, cw, ch, pw, ph;

	content_rect(a->cur_w, a->cur_h, bar, &cx, &cy, &cw, &ch);
	content_px_for(a->cur_w, a->cur_h, s120, m, bar, &pw, &ph);
	if (x)
		*x = scale_pt(cx + m, s120) - scale_pt(m, s120);
	if (y)
		*y = scale_pt(cy + m, s120) - scale_pt(m, s120);
	if (w)
		*w = pw;
	if (h)
		*h = ph;
}

/* The caller told whether the pointer is over the window, and where it
 * crossed, as the backend last said it (app_pointer_presence()). */
static void presence_tell(App *a)
{
	FnlEvent ev    = { .type = a->ptr_in ? FNL_EVENT_ENTER : FNL_EVENT_LEAVE };
	ev.presence.x  = a->ptr_in_x;
	ev.presence.y  = a->ptr_in_y;
	a->ptr_in_told = a->ptr_in;
	app_event(a, &ev);
}

/* Where the reticle is, and whether there is one, published only on a
 * change. Only a captured pointer has one: its position published the rest
 * of the time would re-record the frame for nothing. A capture beginning or
 * ending is answered at once where nothing invites a frame, and one ending
 * tells the crossing it held back. */
void app_reticle_publish(App *a)
{
	const int x   = (int)(a->cur_px + 0.5);
	const int y   = (int)(a->cur_py + 0.5);
	const bool on = a->pointer_captured;

	if (!on && a->ptr_in != a->ptr_in_told)
		presence_tell(a);
	if (!on && !a->want_captured)
		return;
	if (a->want_captured == on && a->want_cursor_x == x &&
		a->want_cursor_y == y)
		return;

	const bool flipped = a->want_captured != on;
	fnl_mutex_lock(&a->lock);
	a->want_captured = on;
	a->want_cursor_x = x;
	a->want_cursor_y = y;
	if (a->rest_waiting) /* for a loop at rest; a report a thousand a second */
		fnl_cond_signal(&a->cond);
	fnl_mutex_unlock(&a->lock);
	if (flipped && !BACKEND(a)->invites)
		app_mark_urgent(a);
}

/* Into the area's last pixel on every side and no further. The upper bound
 * first and zero last, so an area that measures to nothing leaves the reticle
 * at the origin rather than at -1. */
static void reticle_bound(App *a, int w, int h)
{
	if (a->cur_px > w - 1)
		a->cur_px = w - 1;
	if (a->cur_py > h - 1)
		a->cur_py = h - 1;
	if (a->cur_px < 0.0)
		a->cur_px = 0.0;
	if (a->cur_py < 0.0)
		a->cur_py = 0.0;
}

/* The reticle starts where the click that asked for the capture landed.
 * App::ptr_x/ptr_y are surface points, ring included. Not published: the
 * backend does that once the capture has actually been taken. */
void app_reticle_start(App *a)
{
	const int s120 = want_s120(a);
	const int m    = deco_margin(a, a->is_fullscreen);
	int cx, cy, cw, ch;

	app_content_px_rect(a, &cx, &cy, &cw, &ch);
	a->cur_px = pt_to_pxf(a->ptr_x - m, s120) - cx;
	a->cur_py = pt_to_pxf(a->ptr_y - m, s120) - cy;
	reticle_bound(a, cw, ch);
}

/* A captured pointer's movement, in pixels. */
void app_reticle_move(App *a, double dx_px, double dy_px)
{
	int cw, ch;
	app_content_px_rect(a, NULL, NULL, &cw, &ch);
	a->cur_px += dx_px;
	a->cur_py += dy_px;
	reticle_bound(a, cw, ch);
	app_reticle_publish(a);
}

/* The same place on a window of `by` times the pixels. Neither bounded nor
 * published: the area it is bounded by is the one about to be. */
void app_reticle_scale(App *a, double by)
{
	if (!a->pointer_captured)
		return;
	a->cur_px *= by;
	a->cur_py *= by;
}

/* For an area that changed under the reticle. Clamped and not re-centred:
 * cur_px/cur_py also decide where the desktop cursor is put back when the
 * capture ends. An area of nothing -- a minimize in passing -- moves
 * nothing. */
void app_reticle_clamp(App *a)
{
	int cw, ch;
	if (!a->pointer_captured)
		return;
	app_content_px_rect(a, NULL, NULL, &cw, &ch);
	if (cw < 1 || ch < 1)
		return;
	reticle_bound(a, cw, ch);
	app_reticle_publish(a);
}

/* ---- seam entries a backend may name rather than write ---------------------
 * See backend.h. */

/* Where nothing invites a frame. A window on screen is answered at once and
 * the present is the throttle. For one that is not, this *waits* before
 * saying so: the loop answers false by going straight round again. */
bool backend_frame_wait_shown(App *a, bool break_on_urgent)
{
	if (BACKEND(a)->window_on_screen(a))
		return true;
	app_park(a, break_on_urgent);
	return false;
}

void app_park(App *a, bool break_on_urgent)
{
	fnl_mutex_lock(&a->lock);
	if (!a->quit && !(break_on_urgent && a->want_urgent))
		fnl_cond_wait_for(&a->cond, &a->lock, FRAME_WAIT_S);
	fnl_mutex_unlock(&a->lock);
}

void backend_noop(App *a)
{
	(void)a;
}

void renderer_noop(App *a)
{
	(void)a;
}

const char *backend_noop_host(const App *a)
{
	(void)a;
	return "";
}

int backend_noop_gpu_drivers(const App *a, GpuDriver *out, int max)
{
	(void)a;
	(void)out;
	(void)max;
	return 0;
}

bool backend_noop_gpu_driver_set(const App *a, const GpuDriver *g,
								 const char *driver)
{
	(void)a;
	(void)g;
	(void)driver;
	return false;
}

bool backend_noop_gpu_driver_held(const App *a, const GpuDriver *g,
								  bool every_nvidia, char *what, size_t size)
{
	(void)a;
	(void)g;
	(void)every_nvidia;
	(void)what;
	(void)size;
	return false;
}

const char *backend_always_present(void)
{
	return NULL;
}

/* ---- choosing the backend -------------------------------------------------
 * DESIGN *One build per operating system*. */

#define BACKEND_ENTRY(key) &fnl_backend_##key,
static const FnlBackendVtbl *const BACKENDS[] = { FNL_BACKENDS(BACKEND_ENTRY) };
#undef BACKEND_ENTRY
#define BACKEND_COUNT (sizeof BACKENDS / sizeof BACKENDS[0])

/* "a: why; b: why", for the one line that says what was passed over. */
static void note_append(char *out, size_t size, const char *name,
						const char *why)
{
	const size_t at = strlen(out);
	if (at < size)
		snprintf(out + at, size - at, "%s%s: %s", at ? "; " : "", name, why);
}

/* A variable under the name it had before the backend and the renderer
 * were called so: refused, with the new name, rather than read or ignored
 * -- either would run something other than what the line asked for. */
static FnlResult refuse_old_name(const char *old, const char *now)
{
	const char *v = getenv(old);
	if (!v || !v[0])
		return FNL_OK;
	return fnl_fail(FNL_ERR_UNSUPPORTED, "%s is %s now: %s=%s", old, now, now,
					v);
}

/* A variable one backend reads, found set where another opened: said once,
 * since what it names is not what the window will type with. */
static void note_other_backends_vars(const FnlBackendVtbl *p)
{
	const char *v = getenv("FNL_KMS_LAYOUT");
	if (v && v[0] && p->id != BACKEND_KMS)
		fnl_log(FNL_LOG_INFO,
				"FNL_KMS_LAYOUT is KMS's alone; on %s the "
				"layout is the session's",
				p->name);
}

/* Open one backend's host and its first window. The host's open() makes the
 * connection and puts the connection's state in Host::backend_host; the
 * window's open() makes the window on it and puts the window's state in
 * App::backend_state. A backend with nothing process-wide names the same
 * function for both, or leaves window_open() to add nothing.
 *
 * A refusal of the window's open unwinds both: the window's close() first,
 * then the host's. A refusal of the host's own open is the backend's to
 * unwind where it is FNL_ERR_NO_DISPLAY (FnlBackendVtbl::host_open), and
 * app_teardown()'s otherwise. FNL_ERR_NO_DISPLAY says there is no window
 * server here and nothing else, so where the backend was chosen fnl_init()
 * steps to the next in the order; any other failure ends fnl_init(). */
static FnlResult backend_open_one(const FnlBackendVtbl *p, App *a)
{
	FnlResult rc = p->host_open(a);
	if (rc < 0)
		return rc;
	rc = p->window_open(a);
	if (rc < 0) {
		p->window_close(a);
		p->host_close(a);
		/* Both are closed, so the backend is cleared: app_teardown() and
		 * fnl_init()'s failure path close what is still open, and the
		 * seam promises a close safe on a partly-opened window, not one
		 * safe to call twice. */
		a->host->backend = NULL;
		return rc;
	}
	return FNL_OK;
}

FnlResult backend_choose_and_open(App *a)
{
	FNL_TRY(refuse_old_name("FNL_PLATFORM", "FNL_BACKEND"));
	/* Named: that one, or a refusal -- never a step down. A forced run that
	 * quietly ran another backend is a figure that lies. */
	const char *want = getenv("FNL_BACKEND");
	if (want && want[0]) {
		for (size_t i = 0; i < BACKEND_COUNT; i++)
			if (strcmp(BACKENDS[i]->key, want) == 0) {
				a->host->backend = BACKENDS[i];
				fnl_log(FNL_LOG_INFO, "backend: %s, named by FNL_BACKEND",
						BACKENDS[i]->name);
				note_other_backends_vars(BACKENDS[i]);
				return backend_open_one(BACKENDS[i], a);
			}
		char have[64] = "";
		for (size_t i = 0; i < BACKEND_COUNT; i++) {
			const size_t at = strlen(have);
			snprintf(have + at, sizeof have - at, "%s%s", i ? ", " : "",
					 BACKENDS[i]->key);
		}
		return fnl_fail(FNL_ERR_UNSUPPORTED,
						"FNL_BACKEND is '%s'; this build has %s", want, have);
	}

	/* Chosen: the first that is not absent, stepping past one that finds no
	 * window server. backend_open_one() is its own failure path, so what it
	 * built is gone before the next one starts. */
	char passed[512] = "";
	for (size_t i = 0; i < BACKEND_COUNT; i++) {
		const FnlBackendVtbl *p = BACKENDS[i];
		FNL_ASSERT(p->id != 0 && p->key && p->absent);
		const char *why = p->absent();
		if (why) {
			note_append(passed, sizeof passed, p->name, why);
			continue;
		}
		a->host->backend   = p;
		const FnlResult rc = FNL_FAULT("backend-no-display")
								 ? fnl_fail(FNL_ERR_NO_DISPLAY,
											"%s refused (FNL_FAULT)", p->name)
								 : backend_open_one(p, a);
		if (rc == FNL_OK) {
			fnl_log(FNL_LOG_INFO, "backend: %s%s%s", p->name,
					passed[0] ? "; passed over " : "", passed);
			note_other_backends_vars(p);
			return FNL_OK;
		}
		if (rc != FNL_ERR_NO_DISPLAY)
			return rc; /* app_teardown() closes it */
		note_append(passed, sizeof passed, p->name, fnl_last_error());
		a->host->backend = NULL;
	}
	return fnl_fail(FNL_ERR_NO_DISPLAY, "no backend here -- %s",
					passed[0] ? passed : "this build has none");
}

/* ---- the renderer ------------------------------------------------------ */

/* Every renderer this build has, in the order tried (renderer.h,
 * FNL_RENDERERS). */
#define RENDERER_ENTRY(key) &fnl_renderer_##key,
static const FnlRendererVtbl *const RENDERERS[] = { FNL_RENDERERS(
	RENDERER_ENTRY) };
#undef RENDERER_ENTRY
/* A test of it is a constant of the build, parenthesised where it decides
 * a branch: that is clang's mark for a constant on purpose, which
 * -Wunreachable-code otherwise reads as dead code. */
#define RENDERER_COUNT (sizeof RENDERERS / sizeof RENDERERS[0])
_Static_assert(RENDERER_COUNT <= GPU_SPAN_MAX,
			   "GPU_SPAN_MAX is below the renderers a build has");

/* The GPU list's parts, below with the rest of it. */
static int gpu_slot(App *a, const FnlRendererVtbl *r) FNL_REQUIRES(a->lock);
static void gpu_merge(App *a) FNL_REQUIRES(a->lock);

/* "d3d12, vulkan": what a refusal says the build has. */
static void renderer_keys(char *out, size_t size)
{
	out[0] = '\0';
	for (size_t i = 0; i < RENDERER_COUNT; i++) {
		const size_t at = strlen(out);
		if (at < size)
			snprintf(out + at, size - at, "%s%s", i ? ", " : "",
					 RENDERERS[i]->key);
	}
}

/* The renderers this caller may be handed, in the build's order, and what
 * named one where one was -- FNL_RENDERER, the environment's, which wins, or
 * FnlInitDesc::renderer. A caller that wrote one scene must never be handed
 * another API, so with neither `renderer` nor `renderers` a build of several
 * refuses rather than guessing. Asked twice, before open() and again after
 * it, and the same both times: it reads nothing that open() changes. */
static FnlResult renderer_candidates(const FnlInitDesc *d,
									 const FnlRendererVtbl *out[], size_t *n,
									 const char **named)
{
	char have[64];
	renderer_keys(have, sizeof have);
	*n     = 0;
	*named = NULL;
	FNL_TRY(refuse_old_name("FNL_GPU_API", "FNL_RENDERER"));

	uint32_t allowed;
	if (d->renderer != FNL_RENDERER_DEFAULT)
		/* Out of range is a renderer no build has, and not a shift past
		 * the word. */
		allowed =
			(unsigned)d->renderer < 32 ? FNL_RENDERER_BIT(d->renderer) : 0;
	else if (d->renderers)
		allowed = d->renderers;
	/* The library draws a pixel scene, on whichever renderer: there is no
	 * scene of the caller's to be handed the wrong API. */
	else if (d->pixel_scene)
		allowed = FNL_RENDERERS_ANY;
	else if ((RENDERER_COUNT == 1))
		allowed = FNL_RENDERER_BIT(RENDERERS[0]->api);
	else
		return fnl_fail(FNL_ERR_UNSUPPORTED,
						"this build has several renderers (%s); "
						"FnlInitDesc::renderers names those the program has "
						"a scene for, and FNL_RENDERERS_ANY says it has none",
						have);

	const char *want = getenv("FNL_RENDERER");
	if (want && want[0]) {
		const FnlRendererVtbl *g = NULL;
		for (size_t i = 0; i < RENDERER_COUNT; i++)
			if (strcmp(RENDERERS[i]->key, want) == 0)
				g = RENDERERS[i];
		if (!g)
			return fnl_fail(FNL_ERR_UNSUPPORTED,
							"FNL_RENDERER is '%s'; this build has %s", want,
							have);
		if (!(allowed & FNL_RENDERER_BIT(g->api)))
			return fnl_fail(FNL_ERR_UNSUPPORTED,
							"FNL_RENDERER is '%s', which this program has "
							"no scene for",
							want);
		out[(*n)++] = g;
		*named      = "FNL_RENDERER";
	} else {
		for (size_t i = 0; i < RENDERER_COUNT; i++)
			if (allowed & FNL_RENDERER_BIT(RENDERERS[i]->api))
				out[(*n)++] = RENDERERS[i];
		if (d->renderer != FNL_RENDERER_DEFAULT)
			*named = "FnlInitDesc::renderer";
	}
	if (*n == 0 && (RENDERER_COUNT == 1))
		return fnl_fail(FNL_ERR_UNSUPPORTED,
						"this build has the %s renderer, not the one "
						"asked for",
						RENDERERS[0]->name);
	if (*n == 0)
		return fnl_fail(FNL_ERR_UNSUPPORTED,
						"this build has %s, and none of them was asked for",
						have);
	/* Refused rather than degraded, and before open(), which takes the
	 * window server's caption away: a renderer that cannot draw the bar
	 * would open a window with neither. */
	for (size_t i = 0; i < *n; i++)
		if (!out[i]->draws_overlay)
			return fnl_fail(FNL_ERR_UNSUPPORTED,
							"the %s renderer cannot draw the overlay, and "
							"every window here wears a titlebar drawn "
							"from it",
							out[i]->name);
	return FNL_OK;
}

/* The choice is made once a host, from the descriptors of its windows: the
 * first window's FnlInitDesc and the FnlInitDesc a second window's
 * FnlWindowDesc implies (renderer FNL_RENDERER_DEFAULT, no scenes of its own).
 * FnlWindowDesc leaves the renderer to the host, so a second window adds no
 * candidates and the union is the first window's alone. */
FnlResult renderer_check_choice(const FnlInitDesc *d)
{
	const FnlRendererVtbl *cand[RENDERER_COUNT];
	size_t n;
	const char *named;
	return renderer_candidates(d, cand, &n, &named);
}

/* The renderer named, where one is, ahead of the choice that refuses: the
 * ranking reads it to open on that renderer's entries alone. */
static void renderer_named_set(App *a, const FnlInitDesc *d)
{
	const FnlRendererVtbl *cand[RENDERER_COUNT];
	size_t n;
	const char *named;
	a->renderer_named = FNL_RENDERER_DEFAULT;
	if (renderer_candidates(d, cand, &n, &named) == FNL_OK && named)
		a->renderer_named = cand[0]->api;
}

/* The size the backend configured, adopted before anything is built
 * that depends on it. */
static void adopt_size(App *a)
{
	fnl_mutex_lock(&a->lock);
	a->draw_w        = a->want_w;
	a->draw_h        = a->want_h;
	a->draw_scale120 = a->want_scale120;
	/* The grab ring belongs to this first build too: at zero the first frame
	 * would rebuild the swapchain it had just been handed, and the build
	 * would declare the surface opaque when it is not. */
	a->draw_margin = deco_margin(a, a->want_fullscreen);
	fnl_mutex_unlock(&a->lock);
}

/* App::renderer and the copy other threads read, together. A null is not
 * published: a reader keeps the table it had, which is never freed. */
static void renderer_set(App *a, const FnlRendererVtbl *g)
{
	a->renderer = g;
	if (g)
		fnl_atomic_store_ptr(&a->renderer_pub, (void *)g);
}

const FnlRendererVtbl *renderer_any(const App *a)
{
	return (const FnlRendererVtbl *)fnl_atomic_load_ptr(&a->renderer_pub);
}

const FnlRendererVtbl *renderer_of_api(FnlRenderer api)
{
	for (size_t i = 0; i < RENDERER_COUNT; i++)
		if (RENDERERS[i]->api == api)
			return RENDERERS[i];
	return NULL;
}

static char ascii_lower(char c)
{
	return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool has_part(const char *name, const char *part)
{
	for (; *name; name++) {
		size_t i = 0;
		while (part[i] && ascii_lower(name[i]) == ascii_lower(part[i]))
			i++;
		if (!part[i])
			return true;
	}
	return false;
}

bool app_name_has(const char *name, const char *part)
{
	if (has_part(name, part))
		return true;
	/* And with the vendors' marks left out, as app_gpu_short() leaves
	 * them: "Intel HD Graphics 630" names "Intel(R) HD Graphics 630". */
	char bare[GPU_NAME_MAX];
	size_t o = 0;
	for (size_t i = 0; name[i] && o + 1 < sizeof bare;) {
		if (strncmp(name + i, "(R)", 3) == 0) {
			i += 3;
		} else if (strncmp(name + i, "(TM)", 4) == 0) {
			i += 4;
		} else {
			bare[o++] = name[i++];
		}
	}
	bare[o] = '\0';
	return has_part(bare, part);
}

/* No entry returns FNL_ERR_DEVICE_LOST (fenestal.h): a device lost while a
 * renderer was being built is no device this build, and fnl_last_error()
 * still carries the renderer's own account of what happened. */
static FnlResult built_result(FnlResult rc)
{
	return rc == FNL_ERR_DEVICE_LOST ? FNL_ERR_NO_DEVICE : rc;
}

/* One renderer, built whole on the open window or not at all: a failure
 * tears down what it built, as app_teardown() would, and leaves App with no
 * renderer, so the next one starts from where this one did. */
static FnlResult renderer_build(App *a, const FnlRendererVtbl *g,
								bool may_fault)
{
	renderer_set(a, g);
	/* With the third of them, which says why the surface was given up: a
	 * renderer that went before it answered leaves it for the next loss. */
	a->device_lost = a->surface_lost = a->surface_remake = false;
	double t = now_seconds();
	FnlResult rc =
		may_fault && FNL_FAULT("renderer-refused")
			? fnl_fail(FNL_ERR_NO_DEVICE, "%s refused (FNL_FAULT)", g->name)
			: g->create_instance(a);
	a->build_ms[0] = (now_seconds() - t) * 1e3;
	if (rc < 0) {
		a->renderer = NULL;
		return built_result(rc);
	}
	a->renderer_ready = true;
	t                 = now_seconds();
	if ((rc = g->create_surface(a)) == FNL_OK) {
		a->build_ms[1] = (now_seconds() - t) * 1e3;
		adopt_size(a);
		a->record_gen  = 1; /* img_cmd_gen starts at 0, so everything records */
		t              = now_seconds();
		rc             = g->create_device_objects(a);
		a->build_ms[2] = (now_seconds() - t) * 1e3;
	}
	if (rc < 0) {
		g->destroy_device_objects(a, false);
		g->destroy_surface(a);
		g->destroy_instance(a);
		a->renderer_ready = false;
		a->renderer       = NULL;
	}
	return built_result(rc);
}

/* The renderer drawing, torn down as app_teardown() does. */
static void renderer_unbuild(App *a)
{
	if (!a->renderer || !a->renderer_ready)
		return;
	RENDERER(a)->destroy_device_objects(a, !a->device_lost);
	RENDERER(a)->destroy_surface(a);
	RENDERER(a)->destroy_instance(a);
	a->renderer_ready = false;
}

/* Built on the render thread, which then holds it: the build made it
 * current there already where a renderer has a current context, and
 * thread_enter() says so in that renderer's own terms. */
static FnlResult renderer_build_here(App *a, const FnlRendererVtbl *g)
{
	/* The frames go into a window no driver before has claimed
	 * (FnlBackendVtbl::present_window_renew), as at a move between two
	 * GPUs of one renderer. */
	BACKEND(a)->present_window_renew(a);
	const FnlResult rc = renderer_build(a, g, false);
	if (rc == FNL_OK) {
		g->thread_enter(a);
		/* Never the generation last shown, which the loop would take the
		 * new renderer's first frame for; and never zero. */
		a->record_gen = a->shown_gen + 1 ? a->shown_gen + 1 : 1;
	}
	return rc;
}

/* Whether the caller has a scene for `r`: one the list spans. */
static bool gpu_spanned(App *a, const FnlRendererVtbl *r)
{
	bool found = false;
	fnl_mutex_lock(&a->lock);
	for (int k = 0; k < a->gpu_span_n; k++)
		found |= a->gpu_span[k] == r;
	fnl_mutex_unlock(&a->lock);
	return found;
}

/* A move to another kernel driver drawn across (DESIGN *Drawn across the
 * move*): Vulkan built on the drivers that open nothing of the GPU moved --
 * Mesa's for Intel's and AMD's GPUs and its CPU rasteriser, every instance made
 * meanwhile of them alone (App::gpu_cross) -- shown to hold nothing of it, and
 * the move started on a thread of its own. Vulkan whichever renderer the move
 * lands on. True where all three are done; false with nothing built and the
 * choice as it was, the move then made with the frames paused, and every later
 * move with them, since what would not cross once will not the next time -- or
 * this one alone, for a caller with no Vulkan scene to draw across with. */
static bool renderer_cross(App *a, const GpuDriver *g)
{
	const FnlRendererVtbl *to = renderer_of_api(FNL_RENDERER_VULKAN);
	if (a->gpu_cross_off)
		return false;
	if (!to || !gpu_spanned(a, to)) {
		fnl_log(FNL_LOG_INFO, "GPU driver: the frames pause for this move, "
							  "with no Vulkan scene to draw across it with");
		return false;
	}
	memcpy(a->gpu_cross_want, a->gpu_want, sizeof a->gpu_cross_want);
	const int index = a->gpu_index;
	a->gpu_want[0]  = '\0';
	a->gpu_index    = 0;
	a->gpu_cross    = true;
	char held[768];
	if (FNL_FAULT("gpu-driver-uncrossed")) {
		fnl_log(FNL_LOG_INFO, "GPU driver: not drawn across the move "
							  "(FNL_FAULT)");
	} else if (renderer_build_here(a, to) < 0) {
		fnl_log(FNL_LOG_INFO,
				"GPU driver: nothing here to draw on across "
				"the move (%s)",
				fnl_last_error());
	} else {
		if (BACKEND(a)->gpu_driver_held(a, g, false, held, sizeof held)) {
			fnl_log(FNL_LOG_WARN,
					"GPU driver: the renderer drawn across "
					"the move holds %s, which the move needs let go",
					held);
		} else if (app_gpu_driver_start_move(a, g)) {
			fnl_log(FNL_LOG_INFO,
					"GPU driver: drawn on %s, built in %.0f "
					"ms, while %s moves to %s",
					a->gpu_name,
					a->build_ms[0] + a->build_ms[1] + a->build_ms[2], g->pci,
					g->other);
			return true;
		} else {
			fnl_log(FNL_LOG_WARN, "GPU driver: no thread for the move");
		}
		renderer_unbuild(a);
	}
	fnl_log(FNL_LOG_INFO, "GPU driver: the frames pause for this move and "
						  "every later one");
	a->gpu_cross_off = true;
	a->gpu_cross     = false;
	memcpy(a->gpu_want, a->gpu_cross_want, sizeof a->gpu_want);
	a->gpu_index = index;
	return false;
}

/* Whether something of NVIDIA's driver is still in the process, with no
 * renderer built and the listing joined, when nothing should be: a
 * library a caller loaded, or one of ours not closed. NVIDIA's userspace
 * loaded then holds the GPU on its module, and on nouveau leaves its
 * Vulkan driver here blind to the GPU after the move, a move that would
 * draw elsewhere and whose way back would be refused -- so the move is not
 * made, and none is offered again. */
static bool gpu_driver_leftover(App *a, const GpuDriver *g)
{
	char held[768];
	if (FNL_FAULT("gpu-driver-leftover"))
		snprintf(held, sizeof held, "(FNL_FAULT)");
	else if (!BACKEND(a)->gpu_driver_held(a, g, true, held, sizeof held))
		return false;
	fnl_log(FNL_LOG_WARN,
			"GPU driver: %s is open in this process with no "
			"renderer built, so %s stays on %s",
			held, g->pci, g->bound);
	app_gpu_drivers_pin(a, "NVIDIA's driver is held by something the "
						   "library did not open, or did not close");
	return true;
}

void renderer_swap(App *a)
{
	const FnlRendererVtbl *from = a->renderer;
	const FnlRendererVtbl *to   = a->renderer_next;
	a->renderer_next            = NULL;
	/* The listing ends first. One still running asks the renderer moved to
	 * for its GPUs, and Vulkan's entries are one table for the process that
	 * each instance made fills again (vk_load.c); with the moves offered it
	 * rewrites what the next turn reads, and the listing after it is
	 * started over this one's handle, which nothing would join then. A move
	 * made from the list finds it over; a scene that would not build, and
	 * goes to the renderer after, need not. */
	if (a->lister_started) {
		fnl_thread_join(a->lister);
		a->lister_started = false;
	}
	/* The gap's picture under the swapchain before it goes
	 * (FnlBackendVtbl::present_window_hold). */
	if (a->renderer && a->renderer_ready)
		BACKEND(a)->present_window_hold(a);
	renderer_unbuild(a);

	/* A move to another kernel driver is made here, where nothing of the
	 * renderer holds the GPU open: the instance is gone with the rest. Or
	 * drawn across, and then this is the swap onto the GPU moved, the move
	 * made already on its own thread (app_gpu_driver_poll()). */
	bool stayed = false;
	if (a->gpu_cross_landing) {
		/* The way back is the renderer the window was on before the move,
		 * whose choice gpu_back_* is, and not the one drawn across on. */
		a->gpu_cross_landing = false;
		from                 = a->gpu_cross_from;
		stayed               = !a->mover_moved;
	} else if (a->gpu_driver_next >= 0) {
		GpuDriver g;
		if (!app_gpu_driver_take(a, &g))
			stayed = true;
		else if (gpu_driver_leftover(a, &g))
			stayed = true;
		else if (renderer_cross(a, &g)) {
			a->gpu_cross_from = from;
			return;
		} else {
			stayed = !app_gpu_driver_make(a, &g);
		}
	}
	FnlResult rc;
	/* The GPUs listed again by the lister: after a move to another kernel
	 * driver, and after a GPU came or went (app_gpu_hotplug()). */
	const bool relist = a->gpu_driver_moved || a->gpu_hotplug_relist;
	/* Owed until it is done: a swap that stayed drops nothing, so the next
	 * one -- the move tried again, or the next successful swap -- clears
	 * what this turn could not. */
	const bool hotplug = !stayed && a->gpu_hotplug_relist;
	if (hotplug)
		a->gpu_hotplug_relist = false;
	if (stayed)
		rc = fnl_fail(FNL_ERR_NO_DEVICE, "the GPU did not move");
	else if (FNL_FAULT("renderer-move-refused"))
		rc = fnl_fail(FNL_ERR_NO_DEVICE, "%s refused (FNL_FAULT)", to->name);
	else
		rc = renderer_build_here(a, to);
	/* A GPU moved to another driver and then not drawn on -- its name
	 * matched nothing, and the pick took another -- is no move: the window
	 * goes back, and the GPU to the driver it left (below). */
	if (rc == FNL_OK && !app_gpu_driver_landed(a)) {
		rc = fnl_fail(FNL_ERR_NO_DEVICE,
					  "drawn on %s, not on the GPU "
					  "moved",
					  a->gpu_name);
		renderer_unbuild(a);
		app_gpu_driver_unseen(a);
	}
	if (rc == FNL_OK) {
		/* The host's one renderer is the one this window draws now: a
		 * window created after the move is built on it and not on the one
		 * this window left (DESIGN *A second window*). */
		fnl_atomic_store_ptr(&a->host->renderer, (void *)to);
		fnl_atomic_store_u32(&a->host->renderer_moving, 0);
		/* The new renderer numbers its presents afresh, so the window's
		 * serial chain does too (App::present_chain): X11's Present
		 * matching purges its ordinals on the change, as a swapchain's. */
		a->present_chain++;
		/* The other renderers' GPUs listed again once a GPU is on another
		 * driver, or a GPU came or went: what it is called, and who can
		 * draw on it, are the driver's. Not on the way back, where the
		 * list stands. */
		if (relist)
			a->gpu_others_listed = false;
		a->gpu_driver_moved = false;
		fnl_log(FNL_LOG_INFO,
				"rebuilt on %s, drawn with %s in %.0f ms "
				"(instance %.0f, surface %.0f, objects %.0f)",
				a->gpu_name, to->name,
				a->build_ms[0] + a->build_ms[1] + a->build_ms[2],
				a->build_ms[0], a->build_ms[1], a->build_ms[2]);
		return;
	}
	/* Back to the renderer before, on the GPU it drew on, in this turn:
	 * there is nothing of the one asked for to come back to. Marked as the
	 * way back, so that device_recover() goes back no further. A GPU moved
	 * to another driver for it goes back to its own first. There is one:
	 * a window without a renderer owes one (renderer_owed), and frame.c
	 * builds that before any swap. */
	FNL_ASSERT(from);
	fnl_log(FNL_LOG_WARN, "%s would not draw here (%s); back to %s", to->name,
			fnl_last_error(), from->name);
	app_gpu_driver_undo(a);
	/* A GPU that came or went is still to be listed, though the rebuild it
	 * owed has failed. */
	if (hotplug)
		a->gpu_others_listed = false;
	a->gpu_index = a->gpu_back_index;
	memcpy(a->gpu_want, a->gpu_back_want, sizeof a->gpu_want);
	a->gpu_switch_back = true;
	if (renderer_build_here(a, from) < 0) {
		a->renderer      = NULL;
		a->renderer_owed = from;
		/* Not over: each turn builds it again (renderer_owed_retry()), and
		 * a window created meanwhile would be built on what the host keeps
		 * of the renderer, which each try makes and frees. */
		return;
	}
	fnl_atomic_store_u32(&a->host->renderer_moving, 0);
}

bool renderer_owed_retry(App *a)
{
	const FnlRendererVtbl *g = a->renderer_owed;
	if (renderer_build_here(a, g) < 0) {
		a->renderer = NULL;
		return false;
	}
	a->renderer_owed = NULL;
	fnl_atomic_store_u32(&a->host->renderer_moving, 0);
	return true;
}

const FnlRendererVtbl *renderer_scene_next(App *a)
{
	if (a->renderer)
		a->scene_tried |= FNL_RENDERER_BIT(a->renderer->api);
	/* The program's word, and not App::renderer_named, which for a window
	 * after the first is the host's renderer whether named or not. */
	if (a->host->renderer_named != FNL_RENDERER_DEFAULT)
		return NULL;
	const uint32_t scenes = a->host->renderer_scenes;
	for (size_t i = 0; i < RENDERER_COUNT; i++) {
		const uint32_t bit = FNL_RENDERER_BIT(RENDERERS[i]->api);
		if (!(scenes & bit) || (a->scene_tried & bit) ||
			!RENDERERS[i]->draws_overlay)
			continue;
		a->scene_tried |= bit;
		return RENDERERS[i];
	}
	return NULL;
}

/* Recorded here and spent at the render loop's next turn (frame.c), where
 * nothing is half-recorded: from on_gpu_created that is before the first
 * frame, and the device pair is ended there as for a move. */
void app_scene_failed(App *a, const char *why)
{
	if (!a || !app_renderer_state_ours(a))
		return;
	/* Said once a failure: a scene that reports from on_record reports
	 * every frame the move waits out (scene_failed_owed()). */
	if (a->scene_failed)
		return;
	a->scene_failed = true;
	snprintf(a->scene_why, sizeof a->scene_why, "%s",
			 why && why[0] ? why : "no reason given");
	fnl_log(FNL_LOG_WARN, "the scene would not build on %s: %s",
			a->renderer ? a->renderer->name : "this renderer", a->scene_why);
}

/* The caller's, from the three callbacks alone; a prepare job's reason comes
 * through app_scene_failed() at the loop's turn, outside them. */
void fnl_scene_failed(FnlApp *app, const char *why)
{
	App *a = (App *)app;
	if (app_in_device_cb(a))
		app_scene_failed(a, why);
}

/* The renderers the caller has a scene for, whatever named the one to
 * start with: the one FnlInitDesc::renderer names, else
 * FnlInitDesc::renderers, else every one for a pixel scene, which the
 * library draws on all of them, else the build's only one -- the order
 * renderer_candidates() reads them in, since a caller that names one has
 * written that scene alone and ::renderers applies only where it names
 * none. FNL_RENDERER chooses the start and not the scenes, so the list
 * still spans every renderer here. */
static uint32_t renderer_scenes(const FnlInitDesc *d)
{
	if (d->renderer != FNL_RENDERER_DEFAULT)
		return (unsigned)d->renderer < 32 ? FNL_RENDERER_BIT(d->renderer) : 0;
	if (d->renderers)
		return d->renderers;
	if (d->pixel_scene)
		return FNL_RENDERERS_ANY;
	if ((RENDERER_COUNT == 1))
		return FNL_RENDERER_BIT(RENDERERS[0]->api);
	return 0;
}

/* Whether renderer `i` of the build is one the list spans: the caller has
 * a scene for it, and it draws the titlebar, as every one chosen must. */
static bool renderer_spanned(uint32_t scenes, size_t i)
{
	return (scenes & FNL_RENDERER_BIT(RENDERERS[i]->api)) &&
		   RENDERERS[i]->draws_overlay && RENDERERS[i]->list_gpus;
}

/* The list's renderers once one is built: that one first, whose part its
 * pick has published, then the others the caller has a scene for, in the
 * build's order, their parts empty until app_gpu_list_others(). */
static void gpu_span_set(App *a, uint32_t scenes)
{
	fnl_mutex_lock(&a->lock);
	(void)gpu_slot(a, a->renderer);
	int n = 1;
	for (size_t i = 0; i < RENDERER_COUNT && n < GPU_SPAN_MAX; i++)
		if (RENDERERS[i] != a->renderer && renderer_spanned(scenes, i)) {
			a->gpu_span[n]   = RENDERERS[i];
			a->gpu_part_n[n] = 0;
			n++;
		}
	a->gpu_span_n = n;
	gpu_merge(a);
	fnl_mutex_unlock(&a->lock);
}

/* A candidate that failed may have published its part; the next starts
 * the list again. */
static void gpu_span_clear(App *a)
{
	fnl_mutex_lock(&a->lock);
	a->gpu_span_n    = 0;
	a->gpu_part_n[0] = 0;
	a->gpu_part_cur  = -1;
	a->gpu_list_n    = 0;
	a->gpu_list_cur  = -1;
	fnl_atomic_store_u32(&a->gpu_count, 0);
	gpu_list_gen_bump(a);
	fnl_mutex_unlock(&a->lock);
}

/* Whether the GPU the renderer just built is drawing on is a software
 * rasteriser, by its pick's list. */
static bool gpu_in_use_soft(App *a)
{
	fnl_mutex_lock(&a->lock);
	const int cur = a->gpu_list_cur;
	const bool soft =
		cur >= 0 && a->gpu_list[cur].kind == FNL_GPU_KIND_SOFTWARE;
	fnl_mutex_unlock(&a->lock);
	return soft;
}

/* One listing at a time in the process: every window starts a lister after
 * its first frame (app_gpu_list_start()), and a Vulkan listing makes an
 * instance of its own and loads the process-wide entry table beside it
 * (vk_load.c), which a second listing in flight would reload under the
 * first. The lists are per window; only the listing is serialised. Static,
 * so it outlives every window and needs no init or destroy. Taken by the
 * lister (app_gpu_list_others()). */
static FnlMutex gpu_list_serial = FNL_MUTEX_STATIC;

/* What `r` lists -- timed and said where `timed`, since listing loads that
 * renderer's driver: what deciding among renderers would cost at startup,
 * said where it is paid instead. */
static int gpu_listed(App *a, const FnlRendererVtbl *r, GpuEntry *out,
					  bool timed)
{
	const double t0 = now_seconds();
	/* Cleared, so a field the renderer does not fill reads as none: a
	 * Direct3D 12 entry names no way through another API, and read off
	 * the stack it named garbage -- a ranking key no figure matched, and
	 * the calibration ran at every start. */
	memset(out, 0, GPU_LIST_MAX * sizeof *out);
	const int c = r->list_gpus(a, out, GPU_LIST_MAX);
	if (timed)
		fnl_log(FNL_LOG_INFO, "%s lists %d GPU%s here, in %.0f ms", r->name, c,
				c == 1 ? "" : "s", (now_seconds() - t0) * 1000.0);
	return c;
}

/* The first of cand[from..] that lists a GPU that is not software, with
 * its name in `name`; NULL where none does. */
static const FnlRendererVtbl *hardware_in(App *a, const FnlRendererVtbl **cand,
										  size_t from, size_t n, char *name,
										  size_t size)
{
	for (size_t j = from; j < n; j++) {
		if (!cand[j]->list_gpus)
			continue;
		GpuEntry list[GPU_LIST_MAX];
		const int c = gpu_listed(a, cand[j], list, false);
		for (int k = 0; k < c; k++)
			if (list[k].kind != FNL_GPU_KIND_SOFTWARE) {
				snprintf(name, size, "%s", list[k].name);
				return cand[j];
			}
	}
	return NULL;
}

/* The order's correction (DESIGN *The choice is an order*): a renderer
 * that built on a software rasteriser gives way to a later one that lists
 * hardware -- Direct3D 12 on WARP where Vulkan has the GPU. Asked
 * only then, so a machine whose first renderer found hardware lists
 * nothing at startup; and only where no GPU was named, which a software
 * one may be on purpose. Where the other will not build, the first is
 * built again. True with `*g` the renderer that stands. */
static bool renderer_correct(App *a, const FnlRendererVtbl **cand, size_t i,
							 size_t n, const FnlRendererVtbl **g)
{
	*g = cand[i];
	if (a->gpu_index > 0 || a->gpu_want[0] || !gpu_in_use_soft(a))
		return true;
	char soft[GPU_NAME_MAX], hard[GPU_NAME_MAX];
	snprintf(soft, sizeof soft, "%s", a->gpu_name);
	const FnlRendererVtbl *hw =
		hardware_in(a, cand, i + 1, n, hard, sizeof hard);
	if (!hw)
		return true;
	renderer_unbuild(a);
	gpu_span_clear(a);
	if (renderer_build(a, hw, true) == FNL_OK) {
		fnl_log(FNL_LOG_INFO,
				"%s would draw on software here (%s), and "
				"%s has hardware (%s)",
				cand[i]->name, soft, hw->name, hard);
		*g = hw;
		return true;
	}
	fnl_log(FNL_LOG_WARN,
			"%s has hardware here (%s) and would not draw "
			"(%s); %s draws on software",
			hw->name, hard, fnl_last_error(), cand[i]->name);
	gpu_span_clear(a);
	return renderer_build(a, cand[i], false) == FNL_OK;
}

/* Every candidate in order, on the window that is open, stepping past one
 * that fails on this machine -- no driver, no device, a device that will
 * not present -- since the next has a scene of the caller's too. Memory
 * running out is not this renderer's and would meet the next as well. The
 * window is kept: closing it and opening another shows a window that
 * vanishes. A named renderer is taken or refused. */
FnlResult renderer_choose_and_build(App *a, const FnlInitDesc *d)
{
	const FnlRendererVtbl *cand[RENDERER_COUNT];
	size_t n;
	const char *named;
	/* A host has one renderer: the first window's. A second window is built
	 * on it, and `d` describes this window alone -- it names no renderer, and
	 * a candidate list would still pick the host's, so skip the choice and go
	 * straight to building on the renderer the host already chose. The build
	 * fails only where the window cannot have the host's device (out of
	 * memory, a GPU gone), and there is no other to step to: every window on
	 * the host shares the one renderer, by DESIGN *A second window*. */
	/* A window created as a move lands would be built on the renderer the
	 * host is leaving: refused, for the caller to try again -- on the
	 * move's FNL_EVENT_GPU, or without one, since a move gone back from
	 * posts none. Asked before the renderer is loaded
	 * and not after: renderer_swap() publishes the new renderer and then
	 * clears the flag, so a load that finds the flag clear finds the new
	 * renderer -- in that order, and not in the other. */
	if (fnl_atomic_load_u32(&a->host->renderer_moving))
		return fnl_fail(FNL_ERR_NO_DEVICE,
						"a move to another GPU is being made; "
						"fnl_window_create() again once it is over");
	const FnlRendererVtbl *host_g =
		(const FnlRendererVtbl *)fnl_atomic_load_ptr(&a->host->renderer);
	if (host_g) {
		const FnlRendererVtbl *g = host_g;
		a->renderer_first        = g->api;
		a->renderer_named        = g->api;
		a->gpu_spans             = a->host->gpu_spans;
		FnlResult rc             = renderer_build(a, g, false);
		if (rc == FNL_OK)
			gpu_span_set(a, a->host->renderer_scenes);
		return rc;
	}
	FnlResult rc = renderer_candidates(d, cand, &n, &named);
	if (rc < 0)
		return rc;
	/* The ranked first entry's renderer tried first, where nothing named
	 * one (app_rank_start()). Moved down an entry at a time: a memmove
	 * into &cand[1] is, to gcc with one renderer, a write past the array,
	 * though `n` is then at most 1 and the loop never runs. */
	for (size_t i = 1; i < n && !named && a->renderer_first; i++)
		if (cand[i]->api == a->renderer_first) {
			const FnlRendererVtbl *g = cand[i];
			for (size_t k = i; k > 0; k--)
				cand[k] = cand[k - 1];
			cand[0] = g;
		}
	const uint32_t scenes = renderer_scenes(d);
	int spanned           = 0;
	for (size_t i = 0; i < RENDERER_COUNT; i++)
		spanned += renderer_spanned(scenes, i);
	a->gpu_spans      = spanned > 1;
	a->renderer_named = named ? cand[0]->api : FNL_RENDERER_DEFAULT;
	a->host->renderer_named = a->renderer_named;
	if (named) {
		fnl_log(FNL_LOG_INFO, "renderer: %s, named by %s", cand[0]->name,
				named);
		rc = renderer_build(a, cand[0], false);
		if (rc == FNL_OK) {
			gpu_span_set(a, scenes);
			/* The host's renderer, once the first window has chosen it: a
			 * second window is built on this one (see above). */
			fnl_atomic_store_ptr(&a->host->renderer, (void *)cand[0]);
			a->host->renderer_scenes = scenes;
			a->host->gpu_spans       = a->gpu_spans;
		}
		return rc;
	}
	char passed[512] = "";
	for (size_t i = 0; i < n; i++) {
		rc = renderer_build(a, cand[i], true);
		const FnlRendererVtbl *g;
		if (rc == FNL_OK && renderer_correct(a, cand, i, n, &g)) {
			fnl_log(FNL_LOG_INFO, "renderer: %s%s%s", g->name,
					passed[0] ? "; passed over " : "", passed);
			gpu_span_set(a, scenes);
			/* The host's renderer, for the windows that follow this one. */
			fnl_atomic_store_ptr(&a->host->renderer, (void *)g);
			a->host->renderer_scenes = scenes;
			a->host->gpu_spans       = a->gpu_spans;
			return FNL_OK;
		}
		if (rc == FNL_OK)
			rc = fnl_fail(FNL_ERR_NO_DEVICE, "%s would not build again",
						  cand[i]->name);
		gpu_span_clear(a);
		if (rc == FNL_ERR_OUT_OF_MEMORY)
			return rc;
		note_append(passed, sizeof passed, cand[i]->name, fnl_last_error());
	}
	return n == 1 ? rc
				  : fnl_fail(rc, "no renderer would draw here -- %s", passed);
}

void backend_noop_set_geometry(App *a, int w, int h, int margin)
{
	(void)a;
	(void)w;
	(void)h;
	(void)margin;
}

void backend_noop_ack_configure(App *a, uint32_t serial)
{
	(void)a;
	(void)serial;
}

void backend_noop_present_pixels(App *a, const void *px, int w, int h,
								 size_t pitch, FnlPixelFormat fmt)
{
	(void)a;
	(void)px;
	(void)w;
	(void)h;
	(void)pitch;
	(void)fmt;
}

bool backend_noop_apply_scale(App *a)
{
	(void)a;
	return false;
}

uint32_t backend_noop_buffer_granularity(const App *a, int s120)
{
	(void)a;
	(void)s120;
	return 1;
}

void backend_thread_join(App *a, FnlThread t)
{
	(void)a;
	fnl_thread_join(t);
}

int backend_noop_modes(const App *a, FnlMode *out, int max, int *current)
{
	(void)a;
	(void)out;
	(void)max;
	*current = -1;
	return 0;
}

int backend_noop_outputs(const App *a, char (*names)[OUTPUT_NAME_MAX], int max,
						 int *current)
{
	(void)a;
	(void)names;
	(void)max;
	*current = -1;
	return 0;
}

int backend_published_outputs_held(const App *a,
								   char (*names)[OUTPUT_NAME_MAX], int max,
								   int *current)
{
	const int n = a->out_count < max ? a->out_count : max;
	memcpy(names, a->out_names, (size_t)(n > 0 ? n : 0) * OUTPUT_NAME_MAX);
	*current = a->out_current < n ? a->out_current : -1;
	return n;
}

int backend_published_outputs(const App *a, char (*names)[OUTPUT_NAME_MAX],
							  int max, int *current)
{
	App *m = (App *)a; /* the lock is not const */
	fnl_mutex_lock(&m->lock);
	const int n = backend_published_outputs_held(m, names, max, current);
	fnl_mutex_unlock(&m->lock);
	return n;
}

void backend_noop_set_title(App *a, const char *utf8)
{
	(void)a;
	(void)utf8;
}

void backend_noop_pointer_warp(App *a, double x_pt, double y_pt)
{
	(void)a;
	(void)x_pt;
	(void)y_pt;
}

void backend_noop_set_mode(App *a, const FnlMode *mode)
{
	(void)a;
	(void)mode;
}

void backend_noop_set_output(App *a, const char *name)
{
	(void)a;
	(void)name;
}

FnlResult backend_noop_check_error(App *a)
{
	(void)a;
	return FNL_OK;
}

/* A backend whose host has nothing process-wide to make. Its one open() runs
 * as window_open(); the seam's host half is this. */
FnlResult backend_noop_host_open(App *a)
{
	(void)a;
	return FNL_OK;
}

void backend_noop_host_close(App *a)
{
	(void)a;
}

/* A backend whose window's open() is its host's: it makes no separate window
 * state. */
FnlResult backend_noop_window_open(App *a)
{
	(void)a;
	return FNL_OK;
}

void backend_noop_window_close(App *a)
{
	(void)a;
}

/* Seed the held set from a key that is *already* down as focus arrives,
 * without acting on it: replayed through app_key(), alt-tabbing in with
 * Escape held would close the window.
 *
 * No event either, so the frame a held-key readout needs is asked for here,
 * where the set moves. */
void app_key_seed(App *a, FnlKey k)
{
	if (!key_tracked(k) || key_held_get(a, k))
		return;
	key_held_set(a, k, true);
	fnl_invalidate(a);
}

/* For app_key_seed()'s reason: a keyboard that goes away takes the held keys
 * with it and nothing is posted to say so. */
void app_keys_clear(App *a)
{
	uint32_t held = 0;
	for (int i = 0; i < KEY_HELD_WORDS; i++) {
		held |= fnl_atomic_load_u32(&a->keys_held[i]);
		fnl_atomic_store_u32(&a->keys_held[i], 0);
		a->keys_quiet[i] = 0;
	}
	if (held)
		fnl_invalidate(a);
}

/* ---- text entry ---------------------------------------------------------- */

bool app_text_input(const App *a)
{
	return fnl_atomic_load_bool(&a->text_input);
}

/* A touch's pointer calls under no_touch_pointer: the library's bar acts on
 * them and the caller, who reads FNL_EVENT_TOUCH_*, is not told twice. */
static bool pointer_quiet(const App *a)
{
	return a->touch_driving && a->no_touch_pointer;
}

void app_pointer_from_touch(App *a, bool touch)
{
	a->touch_driving = touch;
}

void app_touch(App *a, FnlEventType type, int id, double x_pt, double y_pt,
			   float pressure)
{
	const bool down = type == FNL_EVENT_TOUCH_DOWN;
	const bool ends = type == FNL_EVENT_TOUCH_UP ||
					  type == FNL_EVENT_TOUCH_CANCEL;
	if (!down && !ends && type != FNL_EVENT_TOUCH_MOVE)
		return;
	/* The pointer's contact on the bar, a control or an edge is the
	 * library's: it moves the window or presses the button, and a caller
	 * reading touch would see a finger its own interface never had. The
	 * caller's claims and the presentable area are the caller's. Only the
	 * contact the backend makes the pointer -- its down inside
	 * app_pointer_from_touch() -- can be: another is no press of the bar's,
	 * and hidden it would be nobody's. */
	if (down && a->touch_driving && !a->pointer_captured) {
		Edge edge;
		const Zone z = deco_hit(a, x_pt, y_pt, &edge);
		a->touch_bar = z != ZONE_CONTENT && z != ZONE_CLIENT_ITEM;
		a->touch_bar_id = id;
	}
	if (a->touch_bar && id == a->touch_bar_id) {
		if (ends)
			a->touch_bar = false;
		return;
	}
	/* Held back by a calibration as a press is: a contact that went down
	 * inside one is none of the caller's to its end, and one from before it
	 * still ends. */
	const bool held = app_rank_holds_input(a);
	int quiet       = 0;
	while (quiet < a->touch_quiet_n && a->touch_quiet[quiet] != id)
		quiet++;
	if (quiet < a->touch_quiet_n) {
		if (type == FNL_EVENT_TOUCH_MOVE)
			return;
		a->touch_quiet[quiet] = a->touch_quiet[--a->touch_quiet_n];
		if (ends)
			return;
	}
	if (held && down && a->touch_quiet_n < TOUCH_QUIET_MAX)
		a->touch_quiet[a->touch_quiet_n++] = id;
	if (held && !ends)
		return;
	FnlEvent ev       = { .type = type };
	ev.touch.id       = id;
	ev.touch.x        = x_pt;
	ev.touch.y        = y_pt;
	ev.touch.pressure = pressure >= 0.0f && pressure <= 1.0f ? pressure
															 : 1.0f;
	app_event(a, &ev);
}

void app_pen(App *a, double x_pt, double y_pt, float pressure, float tilt_x,
			 float tilt_y, uint32_t flags)
{
	if (app_rank_holds_input(a) && !(a->pen_told & ~flags))
		return;
	a->pen_told = flags;
	FnlEvent ev     = { .type = FNL_EVENT_PEN };
	ev.pen.x        = x_pt;
	ev.pen.y        = y_pt;
	/* 0 off the surface, as the header has it, whatever the backend kept:
	 * X11 posts the last reading's pressure with the tip's release. */
	const bool down = (flags & FNL_PEN_TIP) != 0;
	const bool sane = pressure >= 0.0f && pressure <= 1.0f;
	ev.pen.pressure = down && sane ? pressure : 0.0f;
	ev.pen.tilt_x   = tilt_x >= -90.0f && tilt_x <= 90.0f ? tilt_x : 0.0f;
	ev.pen.tilt_y   = tilt_y >= -90.0f && tilt_y <= 90.0f ? tilt_y : 0.0f;
	ev.pen.flags    = flags;
	app_event(a, &ev);
}

void app_pointer_motion(App *a, double x_pt, double y_pt)
{
	if (a->pointer_captured || app_rank_holds_input(a))
		return;
	FnlEvent ev = { .type = FNL_EVENT_MOTION };
	ev.motion.x = x_pt;
	ev.motion.y = y_pt;
	if (!pointer_quiet(a))
		app_event(a, &ev);
}

/* See fnl_post(). The queue is a fixed ring under App::lock: a caller's
 * thread pushes, the render thread takes the lot and runs it outside the
 * lock, since a post may lock the App itself. Full is a false rather than a
 * drop, so the caller knows to try again. */
bool app_post(App *a, void (*fn)(void *ud), void *ud)
{
	bool ok = false;
	if (!a || !fn)
		return false;
	fnl_mutex_lock(&a->lock);
	if (a->post_n < APP_POST_MAX) {
		a->post[a->post_n].fn = fn;
		a->post[a->post_n].ud = ud;
		a->post_n++;
		ok = true;
	}
	fnl_mutex_unlock(&a->lock);
	if (ok)
		fnl_invalidate(a); /* a post is a reason to draw */
	return ok;
}

void app_post_drain(App *a)
{
	struct AppPost run[APP_POST_MAX];
	int n;
	fnl_mutex_lock(&a->lock);
	n = a->post_n;
	if (n)
		memcpy(run, a->post, (size_t)n * sizeof run[0]);
	a->post_n = 0;
	fnl_mutex_unlock(&a->lock);
	for (int i = 0; i < n; i++)
		run[i].fn(run[i].ud);
}

/* The pointer arriving at the window, and leaving it. A captured pointer has
 * no position to leave or arrive at, but the focus takes it away and brings
 * it back all the same, so what is said then is kept, and the caller is told
 * when the capture ends if it still stands (app_reticle_publish()): one that
 * ends after the pointer has gone would otherwise leave it over the window
 * for the caller's life. A calibration holds neither back: nothing in them
 * moves the window off the entry it measures, and an arrival dropped is one
 * nothing says later. The hover the bar keeps goes with the pointer, or a
 * button stays lit over a window it has left. */
void app_pointer_presence(App *a, bool entered, double x_pt, double y_pt)
{
	if (!pointer_quiet(a)) {
		a->ptr_in   = entered;
		a->ptr_in_x = x_pt;
		a->ptr_in_y = y_pt;
		/* A crossing a backend hears of twice, by two of its window
		 * server's ways of saying so, is told once. */
		if (!a->pointer_captured && a->ptr_in != a->ptr_in_told)
			presence_tell(a);
	}
	if (!entered) {
		deco_publish_hover(a, ZONE_CONTENT);
		/* And an open list's lit row, which is the controls' own hover. */
		ctl_motion(a, a->cur_w, -1, -1);
	}
}

/* [render] The present just made did not commit, by the graphics API's
 * word, so the backend's frame request is taken back -- unless the server
 * had answered that present already, which only the backend sees
 * (App::present_answered_anyway): then it was shown, and is counted, so
 * that the next frame does not draw under the same index. */
void app_frame_take_back(App *a)
{
	BACKEND(a)->frame_cancel(a);
	if (a->present_answered_anyway) {
		a->present_answered_anyway = false;
		a->presents++;
	}
}

/* Held back by a calibration as a position is: a capture taken before one
 * began goes on through it. */
void app_pointer_relative(App *a, double dx_pt, double dy_pt)
{
	if (app_rank_holds_input(a))
		return;
	FnlEvent ev    = { .type = FNL_EVENT_RELATIVE };
	ev.relative.dx = dx_pt;
	ev.relative.dy = dy_pt;
	app_event(a, &ev);
}

/* How deep in its run this press is: 1 for a lone press, 2 for the second
 * press of a double-click, and so on -- and 0 for a button the run table does
 * not carry, which is one this library has no FnlButton for. A press within
 * DECO_DBLCLICK_MS of the last one's and within DECO_DRAG_SLOP of it is the
 * next in the run; anything else starts a new one. The count is per button, so
 * a double-click of the left does not stretch a press of the right, and the
 * window's own titlebar keeps its own timing (App::last_titlebar_click_ms) --
 * this is the caller's, in FnlButtonEvent::clicks. The pump thread's, like the
 * rest of the pointer's state. */
static int event_button_clicks(App *a, FnlButton b, double x_pt, double y_pt,
							   uint32_t time_ms)
{
	if ((unsigned)b >= 3)
		return 0;
	/* The anonymous struct the App field declares: addressed by its member,
	 * not by a tag there is none of. */
	uint32_t *at = &a->click[(unsigned)b].at;
	int *run     = &a->click[(unsigned)b].run;
	double *x    = &a->click[(unsigned)b].x;
	double *y    = &a->click[(unsigned)b].y;
	/* The difference alone, as deco_press() takes it: the stamp wraps, and
	 * one that went back is a difference past any double-click. */
	if (*run > 0 && time_ms - *at <= DECO_DBLCLICK_MS &&
		fabs(x_pt - *x) <= DECO_DRAG_SLOP && fabs(y_pt - *y) <= DECO_DRAG_SLOP)
		(*run)++;
	else
		*run = 1;
	*at = time_ms;
	*x  = x_pt;
	*y  = y_pt;
	return *run;
}

void app_pointer_button(App *a, FnlButton b, bool pressed, double x_pt,
						double y_pt, uint32_t time_ms)
{
	/* A calibration's: a press would move the window off the GPU it
	 * measures. A release goes only for a press that went, before it --
	 * one whose press was held back would be noise to the caller, and is
	 * held back too where it comes after the calibration's end. */
	const uint32_t bit = (unsigned)b < 32 ? 1u << (unsigned)b : 0;
	const bool quiet   = (a->buttons_quiet & bit) != 0;
	if (app_rank_holds_input(a) && (pressed || !(a->buttons_down & bit))) {
		if (pressed)
			a->buttons_quiet |= bit & ~a->buttons_down;
		else
			a->buttons_quiet &= ~bit;
		return;
	}
	a->buttons_quiet &= ~bit;
	if (quiet && !pressed)
		return;
	if (pressed)
		a->buttons_down |= bit;
	else
		a->buttons_down &= ~bit;
	FnlEvent ev       = { .type = FNL_EVENT_BUTTON };
	ev.button.x       = x_pt;
	ev.button.y       = y_pt;
	ev.button.button  = b;
	ev.button.pressed = pressed;
	/* The click count, kept per button and only on a press: a press within
	 * DECO_DBLCLICK_MS of the last one's and within DECO_DRAG_SLOP of it is
	 * the next in the run, and anything else starts a new one. A release
	 * carries 0 -- a run is counted on its presses, not stretched by how
	 * long the button is held. */
	ev.button.clicks =
		pressed ? event_button_clicks(a, b, x_pt, y_pt, time_ms) : 0;
	if (!pointer_quiet(a))
		app_event(a, &ev);

	if (b != FNL_BUTTON_LEFT) {
		/* Any press puts an open drop-down away, not only a left one:
		 * deco_hit() routes every press to the controls while one is open
		 * (ctl_modal()), and deco_press() is the left button's alone -- a
		 * right or middle press would otherwise land under a list the
		 * library still treats as modal. It dismisses and does nothing
		 * else, where a left press on another box opens that one. */
		if (pressed) {
			ctl_dismiss(a);
			ctl_settle(a);
		}
		return;
	}
	if (pressed)
		deco_press(a, x_pt, y_pt, time_ms);
	else
		deco_release(a); /* it stayed a click */
}

void app_pointer_scroll(App *a, double x_pt, double y_pt, double dx, double dy)
{
	if (app_rank_holds_input(a))
		return;
	FnlEvent ev  = { .type = FNL_EVENT_SCROLL };
	ev.scroll.x  = x_pt;
	ev.scroll.y  = y_pt;
	ev.scroll.dx = dx;
	ev.scroll.dy = dy;
	app_event(a, &ev);
	/* The library's own controls take a wheel turn over them as a press is
	 * taken over them; the caller has had the event either way. */
	ctl_scroll(a, x_pt, y_pt, dy);
}

/* Under confirm_close the request is the program's to answer with
 * fnl_quit(); the event must then reach on_overlay, so the frame loop is
 * woken for a window at rest. */
void app_close_requested(App *a)
{
	FnlEvent ev = { .type = FNL_EVENT_CLOSE };
	if (a->confirm_close) {
		app_event(a, &ev);
		fnl_invalidate(a);
		return;
	}
	fnl_atomic_store_bool(&a->should_close, true);
	app_event(a, &ev);
	app_wakeup(a); /* the pump reads it between waits, as below */
}

/* A close no one may refuse: the session ending under the window. The pump
 * is woken for it, as fnl_quit() wakes it: a request some systems deliver
 * inside the pump's own wait -- a message sent and not posted on Win32, an
 * Apple event -- ends that wait with nothing. */
void app_close_forced(App *a)
{
	fnl_atomic_store_bool(&a->should_close, true);
	FnlEvent ev = { .type = FNL_EVENT_CLOSE };
	app_event(a, &ev);
	app_wakeup(a);
}

bool app_key_repeats(FnlKey k)
{
	switch (k) {
	case FNL_KEY_UNKNOWN:
	case FNL_KEY_LSHIFT:
	case FNL_KEY_RSHIFT:
	case FNL_KEY_LCTRL:
	case FNL_KEY_RCTRL:
	case FNL_KEY_LALT:
	case FNL_KEY_RALT:
	case FNL_KEY_LSUPER:
	case FNL_KEY_RSUPER:
	case FNL_KEY_CAPS_LOCK:
	case FNL_KEY_NUM_LOCK:
	case FNL_KEY_SCROLL_LOCK: return false;
	default: return true;
	}
}

bool app_key_repeat(App *a, FnlKey k)
{
	/* Nor of a key whose press a calibration held back, once it is over. */
	if (app_rank_holds_input(a) || key_quiet_get(a, k))
		return false;
	/* The spin box's own repeat: a held Backspace or arrow -- digits repeat
	 * as characters through app_text(). Nothing of the caller's was typed
	 * into, so no repeat event is owed. */
	const bool field = ctl_fps_editing(a);
	if (field && ctl_fps_key(a, k))
		return true;
	/* The mode is the next press's: W held to walk while a click opens the
	 * chat goes on walking, and writes nothing into it. */
	if (!app_text_input(a) || key_typeless_get(a, k))
		return field;
	/* A held modifier is held, not typed again: Win32 auto-repeats Shift and
	 * Ctrl, and X11 does whatever the server's per-key setting says, so the
	 * filter is here and not in the one backend that times its own. What the
	 * layout has on such a key is still the backend's to type. */
	if (!app_key_repeats(k))
		return true;
	/* Straight to the queue. app_key() is where the bindings are, and a
	 * repeat must reach none of them: the held set already has the key, and
	 * a held F11 is still one request for fullscreen. */
	FnlEvent ev    = { .type = FNL_EVENT_KEY };
	ev.key.key     = k;
	ev.key.pressed = true;
	ev.key.repeat  = true;
	app_event(a, &ev);
	return true;
}

void app_text(App *a, uint32_t cp)
{
	if (app_rank_holds_input(a))
		return;
	/* The titlebar's own field next: what an integer there is typed from,
	 * and the caller's text entry is not where it goes. It wants the
	 * character even with text entry off, which the gate below would drop. */
	if (ctl_fps_text(a, cp))
		return;
	if (!app_text_input(a))
		return;
	/* What a text field inserts, and nothing else. The C0 and C1 controls go
	 * because Enter, Tab, Backspace and Escape are keys, and Win32 would
	 * otherwise deliver each twice, the second time as a character. */
	if (cp < 0x20 || (cp >= 0x7f && cp < 0xa0) ||
		(cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff)
		return;

	FnlEvent ev       = { .type = FNL_EVENT_TEXT };
	ev.text.codepoint = cp;
	/* Terminated by hand rather than left to the initialiser, which promises
	 * zeroes for the union's first member and says nothing about the rest. */
	ev.text.utf8[utf8_encode(cp, ev.text.utf8)] = '\0';
	app_event(a, &ev);
}

/* Malformed input types nothing: a replacement character put into a caller's
 * field is worse than a character missing from it. A genuine U+FFFD is not
 * malformed and arrives. */
void app_text_utf8(App *a, const char *utf8)
{
	while (utf8 && *utf8) {
		uint32_t cp;
		bool ok;
		utf8 = utf8_decode(utf8, &cp, &ok);
		if (ok)
			app_text(a, cp);
	}
}

/* How much of a string fits in `size` bytes with its terminator, cut on a
 * character boundary. A continuation byte is never where a cut may fall. */
size_t utf8_fit(const char *s, size_t len, size_t size)
{
	if (size == 0)
		return 0;
	size_t n = len < size - 1 ? len : size - 1;
	while (n > 0 && n < len && ((unsigned char)s[n] & 0xc0) == 0x80)
		n--;
	return n;
}

void app_compose_set(App *a, const char *utf8)
{
	if (!utf8)
		utf8 = "";
	/* Mended as a paste is, and before the compare, which is with what was
	 * kept. */
	char text[sizeof a->compose];
	const size_t n = utf8_fit(utf8, strlen(utf8), sizeof text);
	memcpy(text, utf8, n);
	text[n] = '\0';
	text_mend(text);

	fnl_mutex_lock(&a->text_lock);
	const bool moved = strcmp(a->compose, text) != 0;
	if (moved)
		memcpy(a->compose, text, n + 1);
	fnl_mutex_unlock(&a->text_lock);
	if (!moved)
		return;

	FnlEvent ev       = { .type = FNL_EVENT_COMPOSE };
	ev.compose.length = (unsigned)n;
	app_event(a, &ev);
}

void app_clipboard_take(App *a, char *owned, size_t len)
{
	/* To the first terminator, if there is one inside: a C string is what
	 * the caller is handed, and some sources pad their answer. */
	if (owned) {
		const char *nul = memchr(owned, '\0', len);
		if (nul)
			len = (size_t)(nul - owned);
		owned[len] = '\0';
		text_mend(owned); /* another program's, and promised as UTF-8 */
	} else {
		len = 0; /* reported as an empty clipboard, which is honest */
	}

	fnl_mutex_lock(&a->text_lock);
	free(a->clip_in);
	a->clip_in     = owned;
	a->clip_in_len = len;
	fnl_mutex_unlock(&a->text_lock);

	FnlEvent ev         = { .type = FNL_EVENT_CLIPBOARD };
	ev.clipboard.length = len > 0xFFFFFFFFu ? 0xFFFFFFFFu : (unsigned)len;
	app_event(a, &ev);
}

void app_clipboard_deliver(App *a, const char *data, size_t len)
{
	if (!data)
		len = 0;
	char *copy = malloc(len + 1);
	if (!copy) {
		app_clipboard_take(a, NULL, 0);
		return;
	}
	if (len)
		memcpy(copy, data, len);
	app_clipboard_take(a, copy, len);
}

bool app_text_rect(const App *a, int *x, int *y, int *w, int *h)
{
	/* One lock for the four: fnl_set_text_rect_pt() stores them together,
	 * and a reader between two of its stores would take a rectangle made of
	 * two. The const is cast away for the lock, as api_state.c does. */
	App *m = (App *)a;
	fnl_mutex_lock(&m->text_lock);
	*x = (int)fnl_atomic_load_u32(&a->text_rect[0]);
	*y = (int)fnl_atomic_load_u32(&a->text_rect[1]);
	*w = (int)fnl_atomic_load_u32(&a->text_rect[2]);
	*h = (int)fnl_atomic_load_u32(&a->text_rect[3]);
	const bool set = fnl_atomic_load_bool(&a->text_rect_set);
	fnl_mutex_unlock(&m->text_lock);
	return set;
}

/* The public half of the two strings: a copy out, on the terms fenestal.h
 * gives. Here beside what writes them, so the lock has one file. */
static size_t text_copy_out(const char *src, size_t len, char *buf, size_t size)
{
	if (buf && size) {
		const size_t n = src ? utf8_fit(src, len, size) : 0;
		if (n)
			memcpy(buf, src, n);
		buf[n] = '\0';
	}
	return src ? len : 0;
}

static size_t text_fetch(const FnlApp *app, bool clipboard, char *buf,
						 size_t size)
{
	App *a = (App *)app;
	if (!a)
		return text_copy_out(NULL, 0, buf, size);
	fnl_mutex_lock(&a->text_lock);
	const char *src  = clipboard ? a->clip_in : a->compose;
	const size_t len = clipboard ? a->clip_in_len : strlen(a->compose);
	const size_t n   = text_copy_out(src, len, buf, size);
	fnl_mutex_unlock(&a->text_lock);
	return n;
}

size_t fnl_compose_text(const FnlApp *app, char *buf, size_t size)
{
	return text_fetch(app, false, buf, size);
}

size_t fnl_clipboard_text(const FnlApp *app, char *buf, size_t size)
{
	return text_fetch(app, true, buf, size);
}

/* Every binding this library has, in one place: a backend translates its own
 * codes into FnlKey and calls this, so the backends cannot drift over what a
 * key does. What a key does is the action it is bound to (FnlAction,
 * binding.c), which the caller may move or unbind; the event is posted
 * alongside the library acting, not instead of it, as it always was. */
bool app_key(App *a, FnlKey k, bool pressed)
{
	/* A calibration's, as a press of the pointer is (app_pointer_button()):
	 * no binding acts and nothing is posted. A release goes only for a key
	 * the caller was told went down, whenever it comes. */
	const bool quiet = key_quiet_get(a, k);
	if (app_rank_holds_input(a) && (pressed || !key_held_get(a, k))) {
		key_quiet_set(a, k, pressed && !key_held_get(a, k));
		return false;
	}
	key_quiet_set(a, k, false);
	if (quiet && !pressed)
		return false;
	/* The mode this press types under, read before its event goes: the
	 * render thread may have drained that and answered it with
	 * fnl_set_text_input() before this function is back. */
	const bool text = app_text_input(a);
	if (pressed)
		key_typeless_set(a, k, !text);
	FnlEvent ev    = { .type = FNL_EVENT_KEY };
	ev.key.key     = k;
	ev.key.pressed = pressed;
	/* A repeat never comes through here; see app_key_repeat(). */
	ev.key.repeat = false;

	key_held_set(a, k, pressed);

	/* Whether the titlebar's spin box holds the keyboard, read before the
	 * keys below can settle its edit: its Escape cancels the field and must
	 * not also close the window. */
	const bool field = pressed && ctl_fps_editing(a);
	if (field)
		ctl_fps_key(a, k);

	if (!pressed) {
		/* No binding acts on a release, but the caller still gets it: a chord
		 * or a press-and-hold of its own needs both edges. */
		app_event(a, &ev);
		return false;
	}

	/* Every action the key is bound to acts, in this order, so one key
	 * bound to two (the metrics panel moved onto F11) runs both. F1 is no
	 * action: it belongs to whatever panel a caller draws. */
	if (binding_acts(a, FNL_ACTION_METRICS, k, NULL))
		fnl_set_metrics_panel(a, !fnl_atomic_load_bool(&a->metrics_shown));

	/* The keyboard focus moves among the claims that asked for it
	 * (fnl_claim_focus()), backwards with Shift, and the event says where it
	 * landed. The library moves the focus; the caller draws the ring. A
	 * claim that did not ask is never the focus, and with no claim that did
	 * the focus stays where it was. */
	bool back = false;
	if (binding_acts(a, FNL_ACTION_FOCUS, k, &back))
		claim_focus_step(a, back ? -1 : 1);

	/* Not on Escape while a text field has the keyboard: Escape is how a
	 * field is cancelled. The event below still goes. */
	/* Under confirm_close the key asks, as the close button does. */
	if (binding_acts(a, FNL_ACTION_CLOSE, k, NULL) &&
		!(k == FNL_KEY_ESCAPE && (text || field)))
		a->confirm_close ? app_close_requested(a)
						 : fnl_atomic_store_bool(&a->should_close, true);

	/* The scene's animation clock, running from the first frame; stopped, a
	 * still window re-records nothing (see FnlDrawState::scene_time). */
	if (binding_acts(a, FNL_ACTION_SCENE_CLOCK, k, NULL))
		fnl_atomic_store_bool(&a->scene_motion,
							  !fnl_atomic_load_bool(&a->scene_motion));

	/* Release only. A capture starts by clicking into the presentable area
	 * and nothing the pointer does can end one, so the keyboard is the only
	 * way out -- but it is not a second way in. */
	if (binding_acts(a, FNL_ACTION_RELEASE_POINTER, k, NULL))
		BACKEND(a)->release_pointer(a);

	if (binding_acts(a, FNL_ACTION_FULLSCREEN, k, NULL))
		BACKEND(a)->set_fullscreen(a, !a->is_fullscreen);

	app_event(a, &ev);
	/* The field as the key left it: its Enter and its Escape settle it. */
	return text || ctl_fps_editing(a);
}

/* ---- public entry points ------------------------------------------------ */

/* The held set, as a question rather than a stream: for keys with a
 * duration. A press and release between two frames is an event in the queue
 * and nothing here. */
bool fnl_key_down(const FnlApp *app, FnlKey k)
{
	App *a = (App *)app;
	if (!a)
		return false;
	return key_held_get(a, k);
}

/* A code point that can stand on its own as a label: not a control
 * character, a space, or a combining mark with nothing under it. */
static bool label_shows(uint32_t c)
{
	return c > 0x20 && !(c >= 0x7f && c <= 0xa0) &&
		   !(c >= 0x300 && c <= 0x36f);
}

/* A key is a word of its own and the table is not written as one: a reader
 * on another thread may see some keys of the old layout beside some of the
 * new, for the frame that the change asks to be drawn again. */
void host_key_labels(Host *h, const uint32_t ucs[KEY_LABELS])
{
	const bool none = FNL_FAULT("no-key-labels");
	bool moved = false;
	for (int k = FNL_KEY_UNKNOWN + 1; k < KEY_LABELS; k++) {
		const uint32_t c = !none && label_shows(ucs[k]) ? ucs[k] : 0;
		if (fnl_atomic_load_u32(&h->key_label[k]) == c)
			continue;
		fnl_atomic_store_u32(&h->key_label[k], c);
		moved = true;
	}
	for (App *w = moved ? h->windows : NULL; w; w = w->next)
		fnl_invalidate(w);
}

bool fnl_key_label(const FnlApp *app, FnlKey key, char *dst, size_t cap)
{
	const App *a = (const App *)app;
	if (!dst || !cap)
		return false;
	dst[0] = '\0';
	if (!a || !key_tracked(key))
		return false;
	char u[4];
	const uint32_t c = fnl_atomic_load_u32(&a->host->key_label[key]);
	const size_t n   = c ? (size_t)utf8_encode(c, u) : 0;
	if (!n || n >= cap)
		return false;
	memcpy(dst, u, n);
	dst[n] = '\0';
	return true;
}

uint32_t fnl_version(void)
{
	return FNL_VERSION;
}

/* The App's, and with no window the build's where it has only one. */
FnlRenderer fnl_renderer(const App *a)
{
	const FnlRendererVtbl *r = a ? renderer_any(a) : NULL;
	if (r)
		return r->api;
	if ((RENDERER_COUNT == 1))
		return RENDERERS[0]->api;
	return FNL_RENDERER_DEFAULT;
}

const char *fnl_gpu_name(const App *a)
{
	/* The empty string with no window, matching fnl_output_name() and
	 * fnl_backend_name(); "(no device)" is the seam's answer for a window that
	 * exists but has no device yet, which is a different thing to say. */
	const FnlRendererVtbl *r = a ? renderer_any(a) : NULL;
	return r ? r->device_name(a) : "";
}

static void text_copy(char *dst, size_t cap, const char *utf8)
{
	size_t n = strlen(utf8);
	if (n > cap - 1) {
		n = cap - 1;
		/* Back to the start of the character the cut fell in: a byte
		 * 10xxxxxx continues one. */
		while (n > 0 && ((unsigned char)utf8[n] & 0xC0u) == 0x80u)
			n--;
	}
	memcpy(dst, utf8, n);
	dst[n] = '\0';
}

/* A title often has a file's or a page's name in it, and goes to programs that
 * list windows, some of them on a terminal; on macOS one that is not UTF-8 is
 * no title at all. */
void app_title_copy(char dst[TITLE_MAX], const char *utf8)
{
	text_copy(dst, TITLE_MAX, utf8 && utf8[0] ? utf8 : "Fenestal");
	text_one_line(dst, ' ');
}

void app_ident_copy(char dst[APP_IDENT_MAX], const char *utf8,
					const char *fallback)
{
	text_copy(dst, APP_IDENT_MAX, utf8 && utf8[0] ? utf8 : fallback);
	text_one_line(dst, ' ');
}

/* Whether `s` at `i` reads `word`. */
static bool at(const char *s, size_t i, const char *word)
{
	return strncmp(s + i, word, strlen(word)) == 0;
}

const char *app_gpu_short(char *out, size_t size, const char *name)
{
	size_t i = at(name, 0, "Mesa ") ? 5 : 0, o = 0;
	/* Up to the driver's detail, which is the first " (" -- or NVIDIA's
	 * "/PCIe/SSE2" behind NVIDIA's name, cut at "/PCI" and not at any
	 * slash, which a model name may have ("280/280X"). "(R)" and "(TM)"
	 * follow a word with no space, and are left out as they come. */
	while (name[i] && o + 1 < size) {
		if (at(name, i, " (") || at(name, i, "/PCI"))
			break;
		if (at(name, i, "(R)") || at(name, i, "(TM)")) {
			i += name[i + 1] == 'R' ? 3 : 4;
			continue;
		}
		out[o++] = name[i++];
	}
	while (o > 0 && out[o - 1] == ' ')
		o--;
	out[o] = '\0';
	/* A name that is nothing but detail, "(no device)", is kept whole. */
	return o ? out : name;
}

const char *fnl_gpu_short_name(const App *a)
{
	static FNL_THREAD_LOCAL char out[GPU_NAME_MAX];
	return app_gpu_short(out, sizeof out, fnl_gpu_name(a));
}

/* ---- the GPU list ----------------------------------------------------------
 *
 * One list over every renderer the caller has a scene for: the one the
 * window started with first, so that a number in FNL_GPU, which counts that
 * renderer's own list, counts this one; then the others in
 * the order fnl_init() tries them. The order is fixed for the window's
 * life where no ranking is kept (app_rank_sort() orders it by the display's
 * figures otherwise), so an index names the same GPU across a move to
 * another renderer, and across one to another kernel driver, whose entries
 * swap the GPU's rows to keep it so (app_gpu_driver_entries()). DESIGN
 * *Moving to another renderer*. */

/* `r`'s part of the list, taking slot 0 for the first renderer that
 * publishes. */
static int gpu_slot(App *a, const FnlRendererVtbl *r) FNL_REQUIRES(a->lock)
{
	for (int k = 0; k < a->gpu_span_n; k++)
		if (a->gpu_span[k] == r)
			return k;
	if (a->gpu_span_n == 0) {
		a->gpu_span[0] = r;
		a->gpu_span_n  = 1;
	}
	return 0;
}

/* gpu_list made again from the parts, the GPU in use being gpu_part_cur
 * of the renderer drawing; at most GPU_LIST_MAX, the rest left off. */
static void gpu_merge(App *a) FNL_REQUIRES(a->lock)
{
	/* The published one: the listing thread merges too. */
	const int k = gpu_slot(a, renderer_any(a));
	int m       = 0;
	/* A renderer's list_gpus sets a GPU's name, kind and renderer and no
	 * more; what it listed into may be a stack's, so driver_move, which
	 * makes an entry a move to another kernel driver, and the driver an
	 * entry draws on are zeroed here, where every part passes, and set by
	 * app_gpu_driver_entries() alone. */
	for (int j = 0; j < a->gpu_span_n; j++)
		for (int i = 0; i < a->gpu_part_n[j] && m < GPU_LIST_MAX; i++) {
			a->gpu_list[m]               = a->gpu_part[j][i];
			a->gpu_list[m].driver[0]     = '\0';
			a->gpu_list[m].slot          = j;
			a->gpu_list[m].local         = i;
			a->gpu_list[m++].driver_move = 0;
		}
	m += app_gpu_driver_entries(a, a->gpu_list, m, GPU_LIST_MAX);
	app_rank_sort(a, a->gpu_list, m);
	/* Found by where it came from: the moves and the ranking may have
	 * placed it anywhere. */
	int cur = -1;
	for (int i = 0; i < m && a->gpu_part_cur >= 0; i++)
		if (a->gpu_list[i].slot == k && a->gpu_list[i].local == a->gpu_part_cur)
			cur = i;
	a->gpu_list_n   = m;
	a->gpu_list_cur = cur;
	fnl_atomic_store_u32(&a->gpu_count, (uint32_t)m);
	gpu_list_gen_bump(a);
}

void app_gpu_list_merge(App *a)
{
	fnl_mutex_lock(&a->lock);
	gpu_merge(a);
	fnl_mutex_unlock(&a->lock);
}

/* No move to another kernel driver offered from now on, the list merged
 * again without it, and `why` said once, with the list after it: the move
 * entries gone, every entry behind one has a new number. */
void app_gpu_drivers_pin(App *a, const char *why)
{
	fnl_mutex_lock(&a->lock);
	const bool was        = a->gpu_drivers_pinned;
	a->gpu_drivers_pinned = true;
	gpu_merge(a);
	fnl_mutex_unlock(&a->lock);
	if (!was) {
		fnl_log(FNL_LOG_WARN, "GPU driver: no move offered from now on: %s",
				why);
		app_gpu_list_say(a);
	}
}

static void inventory_say(App *a, int k);

void app_gpu_list_publish(App *a, const GpuEntry *list, int n, int cur)
{
	if (n > GPU_LIST_MAX)
		n = GPU_LIST_MAX;
	if (cur >= n)
		cur = -1;
	fnl_mutex_lock(&a->lock);
	const int k = gpu_slot(a, a->renderer);
	for (int i = 0; i < n; i++)
		a->gpu_part[k][i] = list[i];
	a->gpu_part_n[k] = n;
	a->gpu_part_cur  = cur;
	gpu_merge(a);
	fnl_mutex_unlock(&a->lock);
	inventory_say(a, k);
}

/* What the inventory and the titlebar's list call a GPU of `k`. */
const char *app_gpu_kind_word(FnlGpuKind k)
{
	switch (k) {
	case FNL_GPU_KIND_INTEGRATED: return "integrated";
	case FNL_GPU_KIND_DISCRETE: return "discrete";
	case FNL_GPU_KIND_VIRTUAL: return "virtual";
	case FNL_GPU_KIND_SOFTWARE: return "software";
	default: return "hardware";
	}
}

/* "Vulkan" and "vulkan" for FNL_RENDERER_VULKAN, from the build's own
 * tables. */
const char *app_renderer_name(FnlRenderer r)
{
	const FnlRendererVtbl *g = renderer_of_api(r);
	return g ? g->name : "?";
}

const char *app_renderer_key(FnlRenderer r)
{
	const FnlRendererVtbl *g = renderer_of_api(r);
	return g ? g->key : "-";
}

void app_gpu_inventory(const App *a, int i, const char *name, const char *kind)
{
	/* Held until the list is merged (app_gpu_list_publish()), which is
	 * what numbers it: the moves and the ranking place a GPU anywhere. */
	App *m = (App *)a; /* the lock is not const */
	if (i < 0 || i >= GPU_LIST_MAX)
		return;
	if (i == 0)
		m->inv_n = 0;
	snprintf(m->inv_name[i], sizeof m->inv_name[i], "%s", name);
	snprintf(m->inv_kind[i], sizeof m->inv_kind[i], "%s", kind);
	if (i >= m->inv_n)
		m->inv_n = i + 1;
}

/* The list's number for GPU `i` of slot `k`'s part, from 1; 0 where the
 * list holds no such entry. */
static int gpu_number(const App *a, int k, int i) FNL_REQUIRES(a->lock)
{
	for (int j = 0; j < a->gpu_list_n; j++)
		if (a->gpu_list[j].slot == k && a->gpu_list[j].local == i)
			return j + 1;
	return 0;
}

/* The inventory held since the pick, said with the numbers the merged
 * list gives it. */
static void inventory_say(App *a, int k)
{
	int number[GPU_LIST_MAX];
	const int n = a->inv_n;
	fnl_mutex_lock(&a->lock);
	for (int i = 0; i < n; i++)
		number[i] = gpu_number(a, k, i);
	const bool spans = a->gpu_spans;
	fnl_mutex_unlock(&a->lock);
	for (int i = 0; i < n; i++) {
		if (spans)
			fnl_log(FNL_LOG_INFO, "GPU %d: %s (%s, %s)", number[i],
					a->inv_name[i], a->inv_kind[i], a->renderer->name);
		else
			fnl_log(FNL_LOG_INFO, "GPU %d: %s (%s)", number[i], a->inv_name[i],
					a->inv_kind[i]);
	}
	a->inv_n = 0;
}

/* ---- what a frame costs ----------------------------------------------------
 *
 * Apart from how often frames are drawn, which for a window that draws
 * only when something changed is all fnl_fps() can say. The CPU's half is
 * the render thread's CPU time from the end of its waits to the present's
 * return (app_frame_mark()); the GPU's is the renderers' timestamps. Both
 * are running means over the frames drawn, kept while nothing is.
 *
 * Published (cost_*_us) and not handed out as they move: the published pair
 * is in the draw state, so a change re-records the frame that shows it,
 * which a caller could not ask for itself -- on_overlay runs only once a
 * frame is being re-recorded. With the frame-rate window (FPS_WINDOW) while
 * frames are drawn, as fnl_fps() moves; at once where a figure was unknown,
 * after a start or a move to another GPU; and once more when the window has
 * come to rest, for the last frames' times, which the renderer reads only once
 * they are done (gpu_time_poll). That frame, drawn for the figures alone, does
 * not owe another (App::cost_counts), or a still window would draw five times a
 * second for good; nor are its times in the means, since it is drawn to show
 * them, and so is every frame the metrics panel draws at rest -- unless the
 * caller asks for exactly that while it shows them (fnl_set_cost_sampling()):
 * then a window at rest draws a frame every COST_WINDOW and each counts, so the
 * figures stay measured. Either is drawn with the window left at rest
 * (rest_owed()). */

uint64_t app_gpu_timed(App *a)
{
	a->gpu_timed                                            = true;
	a->gpu_uncounted[a->presents % GPU_UNCOUNTED].index     = a->presents;
	a->gpu_uncounted[a->presents % GPU_UNCOUNTED].uncounted = !a->cost_counts;
	return a->presents;
}

void app_gpu_time(App *a, double seconds, uint64_t index)
{
	if (!(seconds >= 0.0) || seconds > 4.0)
		return;
	const uint32_t us = (uint32_t)(seconds * 1e6 + 0.5);
	/* Every frame's, for the metrics panel's share of the GPU, which is
	 * what the window's frames take whatever they were drawn for. */
	a->met_gpu_s += seconds;
	/* A frame drawn only to show the figures is no frame of theirs to
	 * measure (App::cost_counts): its time stays out of the mean, and
	 * stays in the totals and its row, which account for every frame. */
	if (a->gpu_uncounted[index % GPU_UNCOUNTED].uncounted &&
		a->gpu_uncounted[index % GPU_UNCOUNTED].index == index) {
		if (a->counting) {
			a->st.gpu_us += us;
			a->st.gpu_samples++;
		}
	} else {
		/* Folded here and not in a slot the next sample would overwrite: a
		 * poll can hand over several finished frames at once -- after a
		 * park, a stall or a rest -- and a single slot dropped all but the
		 * last from the mean and from FnlFrameStats. */
		if (a->counting) {
			a->st.gpu_us += us;
			a->st.gpu_samples++;
		}
		const double s = us * 1e-6;
		a->gpu_cost = a->gpu_cost > 0.0 ? a->gpu_cost * 0.9 + s * 0.1 : s;
		a->gpu_sample_n++;
	}
	/* For the ring's row, once the turn publishes. A turn reads at most a
	 * swapchain's images, under GPU_LATE_MAX; one past it is dropped and
	 * the row goes out without, as an unread one does. */
	if (a->counting && a->gpu_late_n < GPU_LATE_MAX) {
		a->gpu_late[a->gpu_late_n].index = index;
		a->gpu_late[a->gpu_late_n].ms    = (float)(seconds * 1e3);
		a->gpu_late_n++;
	}
}

/* Whether a counted frame's sample has arrived since the last fold. Each is
 * folded where it is produced (app_gpu_time()), so this only says a publish
 * is owed. */
static bool cost_fold(App *a)
{
	if (a->gpu_sample_n == a->gpu_sample_seen)
		return false;
	a->gpu_sample_seen = a->gpu_sample_n;
	return true;
}

/* Every sample folded is a counted frame's -- one drawn only to show the
 * figures never reaches it (app_gpu_time()) -- so a fold owes a publish
 * whatever the frame being drawn now is: a counted frame's time read late,
 * after the window went to rest, is still published. */
void app_frame_cost(App *a)
{
	if (cost_fold(a) || a->cost_counts)
		a->cost_owed = true;
}

void app_cost_poll(App *a)
{
	RENDERER(a)->gpu_time_poll(a);
	if (cost_fold(a))
		a->cost_owed = true;
}

void app_cost_publish(App *a, double now, bool window)
{
	/* With the frame-rate window where it runs -- 0.333 s, so the figures
	 * move as the counter does; at rest without sampling it does not, and
	 * the time since the last publish stands in. */
	const bool due =
		window || (a->resting && !app_cost_sampling(a) &&
				   now - a->cost_published_at >= COST_WINDOW);
	const bool gpu_new = a->gpu_cost > 0.0 &&
						 fnl_atomic_load_u32(&a->cost_gpu_us) == COST_UNKNOWN;
	const double cpu = app_cpu_cost(a);
	const bool cpu_new =
		cpu > 0.0 && fnl_atomic_load_u32(&a->cost_cpu_us) == COST_UNKNOWN;
	const bool turn_new =
		a->turn_cost > 0.0 &&
		fnl_atomic_load_u32(&a->cost_turn_us) == COST_UNKNOWN;
	if (!gpu_new && !cpu_new && !turn_new && !(a->cost_owed && due))
		return;
	if (a->gpu_cost > 0.0) {
		fnl_atomic_store_u32(&a->cost_gpu_us,
							 (uint32_t)(a->gpu_cost * 1e6 + 0.5));
		a->cost_gpu_pubs++;
	}
	if (cpu > 0.0)
		fnl_atomic_store_u32(&a->cost_cpu_us, (uint32_t)(cpu * 1e6 + 0.5));
	if (a->turn_cost > 0.0)
		fnl_atomic_store_u32(&a->cost_turn_us,
							 (uint32_t)(a->turn_cost * 1e6 + 0.5));
	a->cost_published_at = now;
	a->cost_owed         = false;
}

/* A new device's figures are its own -- a GPU that takes the output and
 * one that copies onto it differ most in the CPU's -- so both means start
 * again, and say nothing until it has drawn. late_cost is the pacing's
 * and carries over a rebuild; wall_cost, the figure's, does not. */
void app_frame_cost_reset(App *a)
{
	a->gpu_cost = 0.0;
	/* Whatever was already folded went with the mean: nothing the old
	 * device produced is owed a publish as the new one's. */
	a->gpu_sample_seen = a->gpu_sample_n;
	fnl_atomic_store_u32(&a->cost_gpu_us, COST_UNKNOWN);
	a->met_gpu_at = 0.0; /* the panel's share, from this device's */
	a->cpu_cost   = 0.0;
	a->cpu_marked = false;
	a->wall_cost  = 0.0;
	a->wall_mark  = -1.0;
	fnl_atomic_store_u32(&a->cost_cpu_us, COST_UNKNOWN);
	a->turn_cost = 0.0;
	fnl_atomic_store_u32(&a->cost_turn_us, COST_UNKNOWN);
}

void app_frame_mark(App *a, FrameMark m)
{
	const bool cost = m != FRAME_MARK_PRESENT;
	const double cpu =
		cost || a->parts ? thread_cpu_seconds(&a->cpu_clock) : -1.0;
	/* The wall clock only where the thread's CPU time is not known, the
	 * one place it is read (app_cpu_cost()). */
	if (a->cpu_cost <= 0.0) {
		if (m == FRAME_MARK_REC) {
			a->wall_mark = now_seconds();
		} else if (m == FRAME_MARK_PRESENT && a->wall_mark >= 0.0) {
			const double s = now_seconds() - a->wall_mark;
			if (a->cost_counts)
				a->wall_cost =
					a->wall_cost > 0.0 ? a->wall_cost * 0.9 + s * 0.1 : s;
			a->wall_mark = -1.0;
		}
	}
	if (m == FRAME_MARK_REC) {
		a->cpu_mark   = cpu;
		a->cpu_marked = cpu >= 0.0;
	} else if (m == FRAME_MARK_PRESENTED && a->cpu_marked && cpu >= 0.0) {
		/* Not a frame drawn only to show the figures, as for the GPU's
		 * (app_gpu_time()). */
		const double s = cpu - a->cpu_mark;
		if (a->cost_counts)
			a->cpu_cost = a->cpu_cost > 0.0 ? a->cpu_cost * 0.9 + s * 0.1 : s;
		a->cpu_marked = false;
	}
	parts_mark(a, m, cpu);
}

double app_cpu_cost(const App *a)
{
	return a->cpu_cost > 0.0 ? a->cpu_cost : a->wall_cost;
}

static double cost_ms(const FnlAtomicU32 *v)
{
	const uint32_t us = fnl_atomic_load_u32(v);
	return us == COST_UNKNOWN ? -1.0 : us * 1e-3;
}

double fnl_frame_gpu_ms(const App *a)
{
	return a ? cost_ms(&a->cost_gpu_us) : -1.0;
}

double fnl_frame_cpu_ms(const App *a)
{
	return a ? cost_ms(&a->cost_cpu_us) : -1.0;
}

/* Each listed by its renderer's list_gpus() (gpu_listed()). On a thread of
 * its own (app_gpu_list_start()), so the renderer drawing reads the
 * published pointer. Then the whole list said, every entry with its
 * number: the parts joining may have moved the ones said at the pick (the
 * ranking orders across them), and the moves to another kernel driver are
 * said nowhere else -- `GPU 4: <GPU>, on nouveau (discrete, Vulkan)`. */
void app_gpu_list_others(App *a)
{
	fnl_mutex_lock(&gpu_list_serial);
	const FnlRendererVtbl *span[GPU_SPAN_MAX];
	fnl_mutex_lock(&a->lock);
	const int n = a->gpu_span_n;
	for (int k = 0; k < n; k++)
		span[k] = a->gpu_span[k];
	fnl_mutex_unlock(&a->lock);

	for (int k = 0; k < n; k++) {
		if (span[k] == renderer_any(a))
			continue;
		GpuEntry got[GPU_LIST_MAX];
		const int c = gpu_listed(a, span[k], got, true);
		fnl_mutex_lock(&a->lock);
		for (int i = 0; i < c; i++)
			a->gpu_part[k][i] = got[i];
		a->gpu_part_n[k] = c;
		gpu_merge(a);
		fnl_mutex_unlock(&a->lock);
	}

	app_gpu_list_say(a);
	fnl_mutex_unlock(&gpu_list_serial);
}

void app_gpu_list_say(App *a)
{
	GpuEntry list[GPU_LIST_MAX];
	fnl_mutex_lock(&a->lock);
	const int m = a->gpu_list_n;
	memcpy(list, a->gpu_list, (size_t)m * sizeof list[0]);
	fnl_mutex_unlock(&a->lock);
	for (int i = 0; i < m; i++)
		fnl_log(FNL_LOG_INFO, "GPU %d: %s (%s, %s)", i + 1, list[i].name,
				app_gpu_kind_word(list[i].kind),
				app_renderer_name(list[i].renderer));
}

static void *gpu_lister(void *arg)
{
	App *a = arg;
	app_gpu_list_others(a);
	fnl_atomic_store_bool(&a->lister_done, true);
	return NULL;
}

/* Off the render thread: listing loads drivers, which took up to 456 ms on the
 * laptops' Windows, a frame held that long just after the window opened; and a
 * driver loaded there may leave that thread's context to itself. Joined in
 * render_thread_stop(), before anything it reads is torn down. Where no thread
 * will start, listed here and the renderer entered again. */
void app_gpu_list_start(App *a)
{
	a->gpu_others_listed = true;
	fnl_atomic_store_bool(&a->lister_done, false);
	a->lister_started = fnl_thread_start(&a->lister, gpu_lister, a);
	if (!a->lister_started) {
		app_gpu_list_others(a);
		RENDERER(a)->thread_enter(a);
	}
}

bool app_gpu_entry_of(App *a, int i, const FnlRendererVtbl **r, int *local)
{
	bool found = false;
	fnl_mutex_lock(&a->lock);
	if (i >= 0 && i < a->gpu_list_n && a->gpu_list[i].slot >= 0 &&
		a->gpu_list[i].slot < a->gpu_span_n) {
		*r     = a->gpu_span[a->gpu_list[i].slot];
		*local = a->gpu_list[i].local;
		found  = true;
	}
	fnl_mutex_unlock(&a->lock);
	return found;
}

/* Exposed because the Ubuntu Font Licence requires every copy to carry both,
 * and a host that cannot get at the text cannot comply. */
extern const char ubuntu_copyright_txt[];
extern const char ubuntu_licence_txt[];

const char *fnl_font_notice(void)
{
	return ubuntu_copyright_txt;
}
const char *fnl_font_licence(void)
{
	return ubuntu_licence_txt;
}

/* Whether a caller's header may run against this library. Before 1.0 a
 * minor release may break the one before it (fenestal.h *stability*), so
 * the minor has to match as well as the major. From 1.0 the major must
 * match and the header's minor may not exceed the library's: a header from
 * 1.3 may name things 1.1 lacks, and a static, Windows or macOS build has no
 * symbol versions to say so. The patch is never compared. */
bool app_header_accepted(uint32_t header)
{
	const uint32_t major = header >> 16, minor = (header >> 8) & 0xff;
	if (major != FNL_VERSION_MAJOR)
		return false;
	return FNL_VERSION_MAJOR == 0 ? minor == FNL_VERSION_MINOR
								  : minor <= FNL_VERSION_MINOR;
}

/* The two fixtures that were descriptor fields, now diagnostics: a test that
 * wants a density this desktop does not have, or a late-latch delay pinned
 * rather than tuned, says so in the environment. The scale is read by
 * fnl_init() and fnl_window_create() alike, so a second window has the
 * first's; the delay by fnl_init(), and a later window takes its answer. A
 * value that is no number is a warning and no override, and a scale out of
 * range is held to it. */
static int env_scale120(void)
{
	const char *v = getenv("FNL_SCALE120");
	if (!v || !v[0])
		return 0;
	char *end;
	long n = strtol(v, &end, 10);
	if (*end || n < 1 || n > INT_MAX) {
		fnl_log(FNL_LOG_WARN, "FNL_SCALE120 is \"%s\", not a scale in 120ths; "
							  "ignored", v);
		return 0;
	}
	const int s = clamp_scale120((int)n);
	if (s != (int)n)
		fnl_log(FNL_LOG_WARN,
				"FNL_SCALE120 is %ld, which is outside %d to %d; using %d",
				n, SCALE120_MIN, SCALE120_MAX, s);
	return s;
}

/* A number of the environment's, "59.94" and all of it: not strtod()'s, whose
 * decimal point is the locale's, which a program that called setlocale() has
 * made a comma. */
static bool env_number(const char *v, double *out)
{
	double x = 0.0, scale = 0.1;
	bool any = false;
	for (; *v >= '0' && *v <= '9'; v++, any = true)
		x = x * 10.0 + (double)(*v - '0');
	if (*v == '.')
		for (v++; *v >= '0' && *v <= '9'; v++, any = true, scale *= 0.1)
			x += (double)(*v - '0') * scale;
	if (!any || *v)
		return false;
	*out = x;
	return true;
}

static double env_late_latch_s(void)
{
	const char *v = getenv("FNL_LATE_LATCH_MS");
	if (!v || !v[0])
		return 0.0;
	double ms = 0.0;
	if (!env_number(v, &ms) || !(ms > 0.0) || ms >= 1000.0) {
		fnl_log(FNL_LOG_WARN,
				"FNL_LATE_LATCH_MS is \"%s\", not a delay in milliseconds "
				"above 0 and under 1000; ignored", v);
		return 0.0;
	}
	return ms / 1e3;
}

/* Which device, from the caller and then from the environment. The caller
 * comes first because a program that chose a device has a reason the person
 * starting it may not know; FNL_GPU is for the program that chose nothing,
 * which is every one a harness has to put on a laptop's second GPU. */

/* FNL_GPU, where the descriptor named no device. A small number all the way
 * through is an index and anything else a name: no device is called "2", and
 * plenty are called "1050". A number below 1 is neither, and says so rather
 * than read as the automatic choice with nothing in the log. */
static void gpu_env_choice(App *a)
{
	const char *v = getenv("FNL_GPU");
	if (!v || !v[0])
		return;
	char *end;
	const long n = strtol(v, &end, 10);
	if (*end || n > 8)
		text_copy(a->gpu_want, sizeof a->gpu_want, v);
	else if (n >= 1)
		a->gpu_index = (int)n;
	else
		fnl_log(FNL_LOG_WARN,
				"FNL_GPU=%s is neither an index (1 to 8) nor a name; "
				"the choice is automatic",
				v);
}

static void gpu_choice(App *a, const FnlInitDesc *d)
{
	/* No GPU is in use until a renderer has picked one. */
	a->gpu_list_cur = -1;
	a->gpu_part_cur = -1;
	app_frame_cost_reset(a);
	fnl_atomic_store_u32(&a->cost_cpu_us, COST_UNKNOWN);
	a->cost_counts = true;
	a->gpu_index   = 0;
	a->gpu_want[0] = '\0';
	if (d->gpu_name && d->gpu_name[0]) {
		/* Cut on a character boundary, as every descriptor string is
		 * (fenestal.h *stability*). */
		text_copy(a->gpu_want, sizeof a->gpu_want, d->gpu_name);
		return;
	}
	gpu_env_choice(a);
}

/* The output's colour a program asks for: FnlInitDesc::want_color, then
 * FNL_COLOR in the environment, which names one and is held to it -- the way
 * FNL_RENDERER names a renderer. A space does not fail here: the renderer
 * resolves what its output offers and steps the request down, and only a
 * *named* space that cannot be had is a refusal (its own). */
static FnlResult color_request(App *a, const FnlInitDesc *d)
{
	a->want_color  = d->want_color;
	a->color_named = false;
	if ((int)a->want_color < 0 || a->want_color >= FNL_COLOR_COUNT)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"want_color is %d; FNL_COLOR_* names one of %d",
						(int)a->want_color, (int)FNL_COLOR_COUNT);
	fnl_atomic_store_u32(&a->host->want_color, (uint32_t)a->want_color);
	a->host->color_asked = (uint32_t)a->want_color;
	const char *v = getenv("FNL_COLOR");
	if (!v || !v[0])
		return FNL_OK;
	FnlColorSpace s;
	if (!strcmp(v, "srgb") || !strcmp(v, "sdr"))
		s = FNL_COLOR_SRGB;
	else if (!strcmp(v, "linear") || !strcmp(v, "scrgb"))
		s = FNL_COLOR_EXTENDED_LINEAR;
	else if (!strcmp(v, "pq") || !strcmp(v, "hdr10"))
		s = FNL_COLOR_PQ;
	else
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FNL_COLOR=%s is not srgb, linear or pq", v);
	a->want_color  = s;
	a->color_named = true;
	fnl_atomic_store_u32(&a->host->want_color, (uint32_t)s);
	a->host->color_asked = (uint32_t)s;
	return FNL_OK;
}

/* Whether a window presents with vsync until asked otherwise: off, unless
 * FNL_VSYNC names something but "0". */
static bool vsync_default(void)
{
	const char *vs = getenv("FNL_VSYNC");
	return vs && vs[0] && !(vs[0] == '0' && !vs[1]);
}

/* FNL_KMS_ASPECT, FNL_KMS_OVERSCAN and FNL_KMS_RATES, read as the window
 * is made: the
 * value of the word in `words` the variable names, else `dflt`. A word not
 * among them is said and the default kept -- a knob of one backend's is no
 * reason to refuse a window on another. */
static uint32_t env_word(const char *name, const char *const *words, int n,
						 uint32_t dflt)
{
	const char *v = getenv(name);
	if (!v || !v[0])
		return dflt;
	for (int i = 0; i < n; i++)
		if (!strcmp(v, words[i]))
			return (uint32_t)i;
	fnl_log(FNL_LOG_WARN, "%s=%s is none of the words it takes; the default "
			"stands", name, v);
	return dflt;
}

static const char *const ASPECT_WORDS[]   = { "squeeze", "native", "stretch" };
static const char *const OVERSCAN_WORDS[] = { "pc", "drop", "keep" };
static const char *const RATES_WORDS[]    = { "all", "native" };

static void fit_defaults(App *a)
{
	fnl_atomic_store_u32(&a->aspect_fit,
						 env_word("FNL_KMS_ASPECT", ASPECT_WORDS, 3,
								  FNL_ASPECT_SQUEEZE));
	fnl_atomic_store_u32(&a->overscan_fit,
						 env_word("FNL_KMS_OVERSCAN", OVERSCAN_WORDS, 3,
								  FNL_OVERSCAN_PC_TIMING));
	fnl_atomic_store_u32(&a->rates_fit,
						 env_word("FNL_KMS_RATES", RATES_WORDS, 2,
								  FNL_RATES_NATIVE));
	a->want_pixel_aspect = 1.0f;
}

/* The frame rate cap's figure in millihertz, which a frame drawn without
 * vsync keeps to: FRAME_CAP_HZ, or FNL_MAX_FPS in the environment, where 0
 * is no cap (for measuring). 0 here is no cap. A fraction is kept, since a
 * panel may run at 59.94; the titlebar's box rewrites it in whole hertz.
 * Held to fnl_set_max_fps()'s range, which no display is near. */
static uint64_t fps_cap_mhz(void)
{
	double hz       = FRAME_CAP_HZ;
	const char *cap = getenv("FNL_MAX_FPS");
	if (cap && cap[0]) {
		double got = 0.0;
		if (env_number(cap, &got) && got <= (double)UINT32_MAX)
			hz = got;
	}
	return hz > 0.0 ? (uint64_t)(hz * 1000.0 + 0.5) : 0;
}

/* What every window starts from, the first (fnl_init()) and each after it
 * (fnl_window_create()), in one place so the two cannot drift: vsync off
 * and the frame rate capped unless FNL_VSYNC and FNL_MAX_FPS say otherwise
 * (diagnostics read once, as FNL_ECHO_EVENTS is), the default sizes, the
 * scene's clock running until F2 stops it, the library's keys as the
 * descriptor binds them, the metrics panel hidden with none of its figures
 * known yet, the library's own titlebar, and no measurement taken. */
/* The descriptors' per-window fields both share: the keys, the close and
 * the output to open on. */
static void window_defaults(App *a, const FnlBinding *bindings, size_t count,
							bool no_diag, bool confirm_close,
							const char *output)
{
	/* No frame yet, so not on screen; zero would say it is. */
	fnl_atomic_store_u32(&a->pub_hidden, FNL_HIDDEN_UNKNOWN);
	fnl_atomic_store_bool(&a->vsync, vsync_default());
	fit_defaults(a);
	fnl_atomic_store_bool(&a->scene_motion, true);
	fnl_atomic_store_u64(&a->fps_cap_mhz, fps_cap_mhz());
	/* FNL_FREEZE_TIME: the scene's clock held for a capture or a check of
	 * a program with no call of its own; read by the JSON reader, whose
	 * decimal point is not the locale's. */
	fnl_atomic_store_u64(&a->scene_frozen, SCENE_TIME_RUNS);
	/* FNL_FRAME_TIME: the frame clock held at a time from the first frame
	 * on, for a render that does not follow the wall (the MCP `record`
	 * then steps it). */
	fnl_atomic_store_u64(&a->frame_pin, FRAME_PIN_LIVE);
	const char *pinned = dev_env("FNL_FRAME_TIME");
	if (pinned && *pinned) {
		double at;
		if (json_num(pinned, &at) && at == at)
			app_frame_pin_set(a, at);
		else
			fnl_log(FNL_LOG_WARN, "FNL_FRAME_TIME=%s: not seconds; the "
								  "frame clock runs", pinned);
	}
	const char *freeze = dev_env("FNL_FREEZE_TIME");
	double held;
	if (freeze && *freeze) {
		/* Stored as fnl_set_scene_time_frozen() stores it, without the
		 * invalidate it adds, which takes App::lock: not yet made here. */
		uint64_t bits;
		if (json_num(freeze, &held) && held >= 0.0) {
			memcpy(&bits, &held, sizeof bits);
			fnl_atomic_store_u64(&a->scene_frozen, bits);
		} else {
			fnl_log(FNL_LOG_WARN, "FNL_FREEZE_TIME=%s: not seconds; the "
								  "scene's clock runs", freeze);
		}
	}
	const char *hide_deco = dev_env("FNL_HIDE_DECOR");
	a->hide_deco = hide_deco && *hide_deco && hide_deco[0] != '0';
	fnl_atomic_store_u32(&a->veil_out_ms, VEIL_MS);
	fnl_atomic_store_u32(&a->veil_in_ms, VEIL_MS);
	binding_defaults(a);
	if (no_diag) {
		/* Stored, as the caller's are: fnl_set_binding() may invalidate,
		 * which takes App::lock, not yet made here. */
		const FnlBinding off[] = {
			{ .action = FNL_ACTION_METRICS, .key = FNL_KEY_UNKNOWN },
			{ .action = FNL_ACTION_SCENE_CLOCK, .key = FNL_KEY_UNKNOWN },
		};
		binding_apply(a, off, sizeof off / sizeof off[0]);
	}
	binding_apply(a, bindings, count);
	a->confirm_close = confirm_close;
	if (output && output[0]) {
		snprintf(a->start_output, sizeof a->start_output, "%s", output);
		fnl_atomic_store_bool(&a->start_output_owed, true);
	}
	a->met_cpu_pm = a->met_ram_mib = a->met_vram_mib = METRICS_UNKNOWN;
	a->met_gpu_pm = a->met_threads = METRICS_UNKNOWN;
	a->met_cpu_s  = -1.0;
	/* The port's own sample of the two, with nothing yet to measure a
	 * share from. */
	a->pp_cpu_s    = -1.0;
	a->wall_mark   = -1.0;
	a->focus_claim = -1;
	a->gpu_driver_next = -1; /* no move owed; 0 is an index */
	a->want_scale120 = a->draw_scale120 = a->applied_scale120 = 120;
	a->pub_color.sdr_scale = 1.0f;
	a->pub_color.peak      = 1.0f;
	a->display_peak        = 1.0f;
	app_output_hdr_unknown(&a->pub_hdr);
	a->pq_white = PQ_WHITE_NITS;
	/* The library's own bar until a caller replaces it. Zero would be a
	 * window with no titlebar band at all, a state this library does not
	 * have and every geometry site would then compute from. */
	a->deco_h = DECO_TITLEBAR_H;
	/* "No measurement", which the memset cannot express: zero is a
	 * legitimate reading for either. See App::present_block. */
	a->present_block = -1.0;
	a->late_held     = -1.0;
	/* The one figure every layout number is multiplied by, so it is held to
	 * app.h's range first: past it scale_pt() is a signed overflow. Clamped
	 * and said out loud rather than refused. */
	a->scale_override120 = env_scale120();
}

FnlResult fnl_init(const FnlInitDesc *desc, App **out)
{
	FnlResult rc;

	/* Each refusal recorded, as every one below is: the header sends a
	 * caller to fnl_last_error() for the reason. */
	if (!out)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT, "fnl_init(): out is NULL");
	*out = NULL;
	app_thread_set(APP_THREAD_MAIN);
	FNL_FAULT_INIT();
	if (!desc)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT, "fnl_init(): desc is NULL");
	/* A caller from the future is refused rather than read to the end of
	 * what this build knows. A smaller descriptor is an older caller, and
	 * everything past its end takes the default. */
	if (desc->size > sizeof *desc)
		return fnl_fail(FNL_ERR_VERSION_MISMATCH,
						"FnlInitDesc is %zu bytes; this build knows %zu",
						desc->size, sizeof *desc);
	/* Too small to carry the two fields every version of this struct has
	 * had, so there is nothing to read and nothing to default from. */
	if (desc->size < offsetof(FnlInitDesc, log))
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlInitDesc::size is %zu; pass sizeof "
						"(FnlInitDesc)",
						desc->size);
	/* And a whole number of fields: the copy below takes `size` bytes, so a
	 * size landing inside a field leaves it partly written -- the log
	 * callback, for one. Every sizeof is a multiple of its type's alignment
	 * and no member here is larger than its own, so the test is sufficient. */
	if (desc->size % FNL_ALIGNOF(FnlInitDesc) != 0)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlInitDesc::size is %zu, which is not a size this "
						"struct has ever had; pass sizeof (FnlInitDesc)",
						desc->size);
	/* Copied into a zeroed one of this build's size before any field is
	 * read: an older caller's descriptor stops short of the newer fields.
	 * The log sink goes in before the version is judged, so that a refusal
	 * -- of this very function -- is reported through the caller's sink. */
	FnlInitDesc d;
	memset(&d, 0, sizeof d);
	memcpy(&d, desc, desc->size);
	fnl_set_log_fn(d.log, d.log_ud);

	if (!app_header_accepted(d.header_version))
		return fnl_fail(FNL_ERR_VERSION_MISMATCH,
						"header is version %u.%u, library is %u.%u",
						d.header_version >> 16, (d.header_version >> 8) & 0xff,
						FNL_VERSION_MAJOR, FNL_VERSION_MINOR);
	/* Judged before anything is built, so a refusal has nothing to undo. */
	rc = binding_check(d.bindings, d.binding_count, "FnlInitDesc");
	if (rc < 0)
		return rc;

	/* The host first: it owns the process-wide state and the window
	 * registry, and the window's teardown asks it whether the signals are
	 * still installed. A failed allocation leaves nothing to unwind. */
	Host *h = fnl_aligned_alloc(FNL_ALIGNOF(Host), sizeof(Host));
	if (!h)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY, "out of memory for the host");
	memset(h, 0, sizeof(Host));
	fnl_mutex_init(&h->post_lock);
	/* The identity is a program's, so the host's; copied, as the title is,
	 * since the caller's strings may be locals. Inside a Flatpak the
	 * desktop file and the icons go by the application's ID, which
	 * flatpak sets in every sandbox, so a program that names none is that
	 * one: its window then finds both. */
	const char *flatpak = getenv("FLATPAK_ID");
	app_ident_copy(h->app_id, d.app_id,
				   flatpak && flatpak[0] ? flatpak : "fenestal");
	app_ident_copy(h->app_name, d.app_name, "Fenestal");
	h->app_id_given = d.app_id && d.app_id[0];
	if (d.mcp_socket) {
		snprintf(h->mcp_socket, sizeof h->mcp_socket, "%s", d.mcp_socket);
		h->mcp_socket_given = true;
	}
	h->renderer_setup = d.vulkan_setup;

	/* Aligned rather than plain malloc: App has FNL_ALIGNAS(64) members keeping
	 * what each thread writes on cache lines of its own, and malloc guarantees
	 * only max_align_t. See compiler.h for the wrapper. */
	App *a = fnl_aligned_alloc(FNL_ALIGNOF(App), sizeof(App));
	if (!a) {
		fnl_mutex_destroy(&h->post_lock);
		fnl_aligned_free(h);
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY, "out of memory for the app");
	}
	memset(a, 0, sizeof(App));
	a->host = h;
	h->windows = a;
	h->windows_tail = a;
	fnl_atomic_store_u32(&h->window_count, 1);

	window_defaults(a, d.bindings, d.binding_count, d.no_diagnostic_keys,
					d.confirm_close, d.output_name);
	a->no_touch_pointer = d.no_touch_pointer;
	a->late_latch = !d.no_late_latch;
	a->late_fixed = env_late_latch_s();
	gpu_choice(a, &d);
	if ((rc = color_request(a, &d)) < 0)
		goto fail;
	a->content_is_ui        = d.content_is_ui;
	/* The pixel scene makes its picture on the CPU where the device would:
	 * it offers the copy, as a program of pixels does. */
	a->scene_transfer       = d.scene_transfer || d.pixel_scene;
	a->rank_no_measure      = d.no_gpu_ranking;
	if (d.pixel_scene && !pixels_open(a)) {
		rc = fnl_fail(FNL_ERR_OUT_OF_MEMORY, "out of memory for the pixels");
		goto fail;
	}
	a->no_titlebar_controls = d.no_titlebar_controls;
	a->frame_times          = d.frame_times;
	parts_open(a);
	a->echo_events = d.echo_events || echo_wanted_by_env();

	/* Copied: the caller's string may be a local, and it is read long after
	 * fnl_init() has returned. Truncation is silent. */
	app_title_copy(a->title, d.title);

	/* Bounded like every point figure a caller hands over (see clamp_pt in
	 * app.h); at or below zero is the library's default. */
	a->init_w_pt = d.width_pt > 0 ? clamp_pt(d.width_pt) : 0;
	a->init_h_pt = d.height_pt > 0 ? clamp_pt(d.height_pt) : 0;
	/* A position only where `positioned` says so, so that 0/0 is a place
	 * the caller can name; bounded as every point figure is. */
	a->init_positioned = d.positioned;
	a->init_x_pt       = d.positioned ? clamp_pt(d.x_pt) : 0;
	a->init_y_pt       = d.positioned ? clamp_pt(d.y_pt) : 0;

	/* Which renderers this caller may be handed, checked before anything is
	 * built: one it has no scene for is refused rather than substituted.
	 * The backend is chosen at open() and the renderer on its window,
	 * below. */
	if ((rc = renderer_check_choice(&d)) < 0)
		goto fail;

	fnl_mutex_init(&a->lock);
	fnl_mutex_init(&a->ev_lock);
	fnl_mutex_init(&a->text_lock);
	/* Which clock the waits run on is the shim's business -- see thread.h. */
	fnl_cond_init(&a->cond);
	a->sync_ready = true;

	/* The clock every event and every frame is stamped against. Started
	 * before open(), which dispatches while it blocks on a round trip and so
	 * can queue events from inside it. */
	a->started_at = now_seconds();
	fnl_atomic_store_u32(&a->input_lat_us, COST_UNKNOWN);
	fnl_atomic_store_u32(&a->ss_pct, 100u);

	/* The first candidate renderer's loader and drivers, warmed on a thread
	 * while the window is made (FnlRendererVtbl::prewarm). The choice is
	 * asked quietly -- the build asks again, and says what it picks -- and
	 * a guess the ranking overrules costs a thread's work and nothing else. */
	const FnlRendererVtbl *warm[RENDERER_COUNT];
	const FnlRendererVtbl *warmed = NULL;
	{
		size_t wn;
		const char *wnamed;
		if (!fnl_atomic_load_ptr(&a->host->renderer) &&
			renderer_candidates(&d, warm, &wn, &wnamed) >= 0 && wn > 0 &&
			warm[0]->prewarm) {
			warmed = warm[0];
			warmed->prewarm();
		}
	}
	/* Before the window: the decoration layout measures the title while
	 * handling the very first configure. Unconditional -- the table is the
	 * library's, not whichever renderer draws text, and cell_for()
	 * dereferences it. After the warm-up is started and not before it: the
	 * decode is 5 ms of this thread and the loader scan runs beside it. */
	if ((rc = text_load_cells()) < 0) {
		if (warmed)
			warmed->prewarm_end();
		goto fail;
	}

	/* Measured here, on the one thread that exists, because both of them ask
	 * afterwards: the render thread draws the title and the input thread
	 * hit-tests around it (see deco_title_fits). */
	fnl_atomic_store_u32(&a->title_w, (uint32_t)text_width(a->title, TEXT_UI));

	rc = backend_choose_and_open(a);
	if (rc < 0) {
		if (warmed)
			warmed->prewarm_end();
		goto fail;
	}
	/* Recorded as well as done: the backends' teardown asks whether there is a
	 * handler that could still reach app_wakeup() before it decides whether
	 * its wakeup descriptors may be closed. See Host::installed_signals. */
	if (d.install_signal_handlers) {
		a->host->installed_signals = true;
		install_signal_handlers(a);
	}
	BACKEND(a)->update_scale(a);
	/* The atlas of the scale the renderer will most likely draw at, decoded
	 * while it is made (text_atlas_prefetch()). */
	text_atlas_prefetch(scale_index(a->want_scale120));

	/* Before any renderer: a GPU moved to another driver is a GPU every
	 * renderer then finds on it. */
	app_gpu_drivers_start(a);
	/* Before the pick, which a ranking may take an index from. */
	renderer_named_set(a, &d);
	app_rank_start(a);

	rc = renderer_choose_and_build(a, &d);
	/* Whatever the build did not take of the warm-up is let go. */
	if (warmed)
		warmed->prewarm_end();
	if (rc < 0)
		goto fail;

	/* The floor grew with the GPU list the build published: the GPU box
	 * joins the bar once a renderer has listed its GPUs (ctl_run_w()), and
	 * open() told the window server the floor without it. */
	BACKEND(a)->apply_size_bounds(a);

	/* The buffer's ceiling is the device's, so the scale is resolved against
	 * it only from here on (see clamp_device_scale120). The render thread
	 * rebuilds on its first turn if the answer moved. */
	BACKEND(a)->update_scale(a);

	/* The pads, whose thread posts to the window from now on; before the
	 * port, whose `pad` tool reads Host::pads from a thread of its own. */
	if (d.pads)
		pad_open(h, d.pads_in_background);
	/* Last, so that nothing it serves can find the window half built. */
	mcp_open(a, h->mcp_socket_given ? h->mcp_socket : NULL);

	*out = a;
	return FNL_OK;

fail:
	free(text_atlas_take(-1, 0)); /* a decode nobody will use is joined */
	app_teardown(a);
	/* The host goes with its last window: the first window never made it
	 * this far, so there is nothing else on it. host_close() takes the
	 * connection and pump while the app is still valid; a host that never
	 * opened finds nothing to close. */
	if (h->backend)
		h->backend->host_close(a);
	fnl_aligned_free(a);
	fnl_mutex_destroy(&h->post_lock);
	fnl_aligned_free(h);
	return rc;
}

/* Take a window off the host's registry and free it, after its teardown and
 * after its render thread has been joined. The host goes with its last window:
 * host_close() takes the connection and pump while the app is still valid (a
 * backend reads its own host state through it), then the host is freed. Called
 * by fnl_shutdown() alone: a window closed mid-run is stopped and left for the
 * caller, which still holds its app, to give back here -- freeing it inside
 * fnl_pump() would free the app that call was handed. */
static void app_window_unlink_and_free(App *a)
{
	Host *h = a->host;
	if (h) {
		App *prev = NULL;
		for (App *w = h->windows; w; prev = w, w = w->next)
			if (w == a) {
				if (prev)
					prev->next = w->next;
				else
					h->windows = w->next;
				if (h->windows_tail == w)
					h->windows_tail = prev;
				fnl_atomic_add_u32(&h->window_count, UINT32_MAX);
				break;
			}
	}

	const bool last = h && fnl_atomic_load_u32(&h->window_count) == 0;
	if (last)
		pad_close(h);
	/* The caller's watches leave the wait while it is still there, and
	 * a call still queued for the main thread is not run: what it would
	 * act on is going with the host. */
	if (last)
		app_watches_close(a);
	if (last && h->backend)
		h->backend->host_close(a);

	fnl_aligned_free(a);
	if (last) {
		fnl_mutex_destroy(&h->post_lock);
		fnl_aligned_free(h);
	}
}

void fnl_shutdown(App *a)
{
	if (!a)
		return;
	/* [main], as the header says: teardown frees the window and probably
	 * the host, which the pump's thread walks on every turn, so a worker
	 * doing it would race that walk. A render thread is refused by the same
	 * test -- joining a thread from itself never returns -- and that thread
	 * is only ever a callback's. A main-thread callback is refused by the
	 * two tests after it: the window a run is drawing (in_run), and any
	 * window of the host's while one of its callbacks is being delivered --
	 * a sibling fnl_start() has not reached yet has in_run false, and
	 * freeing it would leave the registry the caller is walking. Refused
	 * with a line rather than raced, hung or freed. */
	if (app_thread() != APP_THREAD_MAIN) {
		fnl_log(FNL_LOG_ERROR, "fnl_shutdown() must be called on the "
							   "thread that called fnl_init()");
		return;
	}
	if (a->in_run || a->host->in_callback) {
		fnl_log(FNL_LOG_ERROR, "fnl_shutdown() called from a callback; "
							   "it must be called after fnl_run() returns");
		return;
	}
	app_teardown(a);

	/* The window leaves the host's registry, and the host goes with its last
	 * window: a program with one window sees what it always has, and a program
	 * with several gives each back one at a time. */
	app_window_unlink_and_free(a);
}

/* A second window on the sibling's host. The backend seam is split: host_open()
 * makes the connection and pump, window_open() makes a window on it, and the
 * pump serves every window the host lists. The host's renderer is the first
 * window's (Host::renderer); this window is built on it, with a swapchain and a
 * render thread of its own and, but for Vulkan's, which is the host's, a device
 * of its own. It joins the registry already able to draw: fnl_start() starts
 * its render thread and fnl_pump() serves it, so a caller that creates a window
 * during a run sees its first frame on the next pump turn. A failure unwinds
 * the window and leaves the host and its other windows untouched. */
FnlResult fnl_window_create(App *sibling, const FnlWindowDesc *desc,
							const FnlCallbacks *cb, App **out)
{
	if (!out)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_window_create(): out is NULL");
	*out = NULL;
	if (!sibling)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_window_create(): sibling is NULL");
	if (!desc)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_window_create(): desc is NULL");
	/* The same tests fnl_init() makes of FnlInitDesc, for the same reasons: a
	 * size from the future is refused rather than read to the end of what
	 * this build knows, and a smaller one is an older caller, whose fields
	 * past its end take the default (the zeroed copy below). */
	if (desc->size > sizeof(FnlWindowDesc))
		return fnl_fail(FNL_ERR_VERSION_MISMATCH,
						"FnlWindowDesc is %zu bytes; this build knows %zu",
						desc->size, sizeof(FnlWindowDesc));
	/* Too small to carry the header every version of this struct has had,
	 * so there is nothing to read and nothing to default from. */
	if (desc->size < offsetof(FnlWindowDesc, title))
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlWindowDesc::size is %zu; pass sizeof "
						"(FnlWindowDesc)",
						desc->size);
	if (desc->size % FNL_ALIGNOF(FnlWindowDesc) != 0)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlWindowDesc's size is not a multiple of its "
						"alignment");
	/* The version check fnl_init() makes of FnlInitDesc, for the same
	 * reason (app_header_accepted()). */
	if (!app_header_accepted(desc->header_version))
		return fnl_fail(FNL_ERR_VERSION_MISMATCH,
						"header is version %u.%u, library is %u.%u",
						desc->header_version >> 16,
						(desc->header_version >> 8) & 0xff,
						FNL_VERSION_MAJOR, FNL_VERSION_MINOR);
	/* On the thread that called fnl_init(), as the door's comment says: the
	 * host's pump runs there, and a window opened from another thread would
	 * reach the connection the pump is serving. */
	Host *h = app_host(sibling);
	if (!h)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_window_create(): sibling has no host");
	if (app_thread() != APP_THREAD_MAIN)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_window_create() must be called on the "
						"thread that called fnl_init()");
	/* The outer device pair runs on this thread, so the thread test above
	 * does not refuse the door from one; this does, as the header says. */
	if (h->in_callback)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_window_create() called from a callback");

	/* The callbacks, before a window is opened: a bad size is the caller's
	 * mistake, and finding it here leaves nothing open to unwind and no
	 * device built for a window that is refused. They are copied into the
	 * window's own storage once there is one (below). */
	if (cb) {
		if (cb->size > sizeof *cb)
			return fnl_fail(FNL_ERR_VERSION_MISMATCH,
							"FnlCallbacks is %zu bytes; this build knows %zu",
							cb->size, sizeof *cb);
		if (cb->size < offsetof(FnlCallbacks, on_gpu_created))
			return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
							"FnlCallbacks::size is %zu; set it to sizeof "
							"(FnlCallbacks)",
							cb->size);
		if (cb->size % FNL_ALIGNOF(FnlCallbacks) != 0)
			return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
							"FnlCallbacks::size is %zu, which is not a "
							"size this struct has ever had; set it to sizeof "
							"(FnlCallbacks)",
							cb->size);
	}

	/* Copied into a zeroed one of this build's size before any field is
	 * read, as fnl_init() copies FnlInitDesc. A smaller descriptor copies
	 * the part it carries; the rest keeps the zeroed default. */
	FnlWindowDesc d;
	memset(&d, 0, sizeof d);
	memcpy(&d, desc, desc->size);
	const FnlResult brc =
		binding_check(d.bindings, d.binding_count, "FnlWindowDesc");
	if (brc < 0)
		return brc;

	/* Aligned for App's FNL_ALIGNAS(64) members, as fnl_init() allocates it;
	 * the host's is kept, so the registry's links are the only state shared. */
	App *a = fnl_aligned_alloc(FNL_ALIGNOF(App), sizeof(App));
	if (!a)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"out of memory for the window");
	memset(a, 0, sizeof(App));
	a->host = h;

	/* Seeded as fnl_init() seeds the first window (window_defaults()). */
	window_defaults(a, d.bindings, d.binding_count, d.no_diagnostic_keys,
					d.confirm_close, d.output_name);
	a->no_touch_pointer = d.no_touch_pointer;
	/* The colour is the host's, the one last asked for
	 * (fnl_request_color()): FnlWindowDesc has no field for it. */
	a->want_color  = (FnlColorSpace)fnl_atomic_load_u32(&h->want_color);
	a->color_named = h->windows ? h->windows->color_named : false;
	/* The first window's: FnlWindowDesc has no field for either, and the
	 * program-level ask (FnlInitDesc's no_late_latch, FNL_LATE_LATCH_MS) is
	 * the first window's. */
	a->late_latch = h->windows ? h->windows->late_latch : true;
	a->late_fixed = h->windows ? h->windows->late_fixed : 0.0;
	a->content_is_ui        = d.content_is_ui;
	a->scene_transfer       = d.scene_transfer || d.pixel_scene;
	a->no_titlebar_controls = d.no_titlebar_controls;
	a->frame_times          = d.frame_times;
	/* The ranking is the host's: this window reads what the first window's
	 * calibration kept -- the order is the program's -- and measures and
	 * writes nothing (DESIGN *A second window*). rank.c's app_rank_start()
	 * turns the flag into the mode that does exactly that. */
	a->rank_read_only = true;
	parts_open(a);
	/* FnlInitDesc::echo_events is the program's ask, and FnlWindowDesc has
	 * no flag of its own: a window after the first echoes as the others do. */
	a->echo_events = echo_wanted_by_env();
	for (const App *w = a->host->windows; w && !a->echo_events; w = w->next)
		a->echo_events = w != a && w->echo_events;

	/* The window's own GPU: FnlWindowDesc's, then FNL_GPU as fnl_init() reads
	 * it, an index into the host renderer's ranked list or a name. A window
	 * that names none takes the host's ranking's pick for its display. */
	a->gpu_list_cur = -1;
	a->gpu_part_cur = -1;
	a->gpu_index    = 0;
	a->gpu_want[0]  = '\0';
	if (d.gpu_name && d.gpu_name[0]) {
		/* On a character boundary, as every descriptor string is. */
		text_copy(a->gpu_want, sizeof a->gpu_want, d.gpu_name);
	} else {
		gpu_env_choice(a);
	}
	app_frame_cost_reset(a);
	fnl_atomic_store_u32(&a->cost_cpu_us, COST_UNKNOWN);
	a->cost_counts = true;

	app_title_copy(a->title, d.title);
	a->init_w_pt = d.width_pt > 0 ? clamp_pt(d.width_pt) : 0;
	a->init_h_pt = d.height_pt > 0 ? clamp_pt(d.height_pt) : 0;
	/* Where the caller asked for it, bounded as every point figure is, where
	 * `positioned` says so; otherwise the window server places it. A backend
	 * that places windows itself (Wayland) or is the output (KMS) ignores
	 * it; X11, Win32 and Cocoa honour it in their window_open(). */
	a->init_positioned = d.positioned;
	a->init_x_pt       = d.positioned ? clamp_pt(d.x_pt) : 0;
	a->init_y_pt       = d.positioned ? clamp_pt(d.y_pt) : 0;

	/* The title measured on this thread, as fnl_init() measures the first's:
	 * the render thread draws it and the pump's thread hit-tests around it. */
	fnl_mutex_init(&a->lock);
	fnl_mutex_init(&a->ev_lock);
	fnl_mutex_init(&a->text_lock);
	fnl_cond_init(&a->cond);
	a->sync_ready = true;
	fnl_atomic_store_u32(&a->title_w, (uint32_t)text_width(a->title, TEXT_UI));

	a->started_at = now_seconds();
	fnl_atomic_store_u32(&a->input_lat_us, COST_UNKNOWN);
	fnl_atomic_store_u32(&a->ss_pct, 100u);

	FnlResult rc;
	/* The window is opening, before it joins the host's registry: until the
	 * link at the end, a GPU move asked for on another window is kept for
	 * later (gpu_switch_owed()), since the device this one is built on may be
	 * the host's. Only this thread writes the counter; every window's render
	 * thread reads it. */
	fnl_atomic_add_u32(&h->opening, 1);
	if (d.pixel_scene && !pixels_open(a)) {
		rc = fnl_fail(FNL_ERR_OUT_OF_MEMORY, "out of memory for the pixels");
		goto fail;
	}
	/* The window's half of the backend only: the host's connection and pump
	 * are already up, so this joins a new window to them (x11_window_open()
	 * watches the new connection's fd on the host's epoll). */
	if ((rc = BACKEND(a)->window_open(a)) < 0)
		goto fail;
	/* The host's renderer, built on this window's surface and device. The
	 * host's renderer was chosen by the first window; a host that somehow has
	 * none (a first window whose renderer never settled) is a door that
	 * cannot open a second window yet, and says so. */
	if (!fnl_atomic_load_ptr(&h->renderer)) {
		rc = fnl_fail(FNL_ERR_UNSUPPORTED,
					  "the host has no renderer to draw a second window "
					  "on; fnl_init() opens the first");
		goto fail;
	}
	/* Before the build: the scale, the output and -- where a backend knows
	 * it -- the display's headroom, which is what the renderer resolves the
	 * output's colour from. */
	BACKEND(a)->update_scale(a);
	/* The host's ranking, read and opened on (rank.c's app_rank_start():
	 * rank_read_only makes it RANK_KEEP). Before the build, which takes the
	 * GPU from what open_on() named. The host's renderer is the one it may
	 * name a GPU of. */
	a->renderer_named =
		((const FnlRendererVtbl *)fnl_atomic_load_ptr(&h->renderer))->api;
	app_rank_start(a);
	const FnlInitDesc no_desc = { 0 };
	if ((rc = renderer_choose_and_build(a, &no_desc)) < 0)
		goto fail;
	BACKEND(a)->apply_size_bounds(a);
	BACKEND(a)->update_scale(a);

	/* The callbacks are this window's own, copied as fnl_start() copies the
	 * first's: a local's FnlCallbacks is read long after this returns. Their
	 * sizes were tested above, before anything was opened. */
	if (cb)
		memcpy(&a->cb, cb, cb->size);
	/* The outermost pair's on_gpu_created is fnl_start()'s, per window, as the
	 * first window's is; nothing is owed here. */
	a->cb_gpu_created = false;

	/* The window joins the registry. Its render thread is started by
	 * fnl_start() when the run begins, or by the host's pump if a window is
	 * created during a run (fnl_pump() starts any that are not running). The
	 * count first, so there is no turn where neither it nor `opening` says
	 * the host has more than one. */
	if (h->windows_tail)
		h->windows_tail->next = a;
	else
		h->windows = a;
	h->windows_tail = a;
	fnl_atomic_add_u32(&h->window_count, 1);
	fnl_atomic_add_u32(&h->opening, UINT32_MAX);

	/* Its own port, as the first window has one: the default path numbers
	 * it, so a client drives this window directly rather than reaching
	 * across from the first's (mcp_open()). Last, as the first's is, so
	 * nothing it serves finds the window half built. */
	mcp_open(a, h->mcp_socket_given ? h->mcp_socket : NULL);

	*out = a;
	return FNL_OK;

fail:
	app_teardown(a);
	/* The host keeps its other windows: a failed window_open() unwinds only
	 * this window's state (app_teardown() calls window_close()), and the
	 * host's connection and pump are left for the windows already on it. */
	fnl_atomic_add_u32(&h->opening, UINT32_MAX);
	fnl_aligned_free(a);
	return rc;
}

/* Null-tolerant, like every public entry point: a caller fnl_init() never
 * gave a handle gets nothing done rather than a fault. One past
 * fnl_shutdown() is freed memory, and the caller's fault. */
void fnl_quit(App *a)
{
	if (!a)
		return;
	fnl_atomic_store_bool(&a->should_close, true);
	app_wakeup(a);
}

/* A window with no render thread left is still the caller's to give back, so
 * the answer stays true until it does; it is the only way to learn of a close
 * the stopped render thread would have drained (fenestal.h). */
bool fnl_is_closing(const App *a)
{
	return a && fnl_atomic_load_bool(&a->should_close);
}

/* fnl_run() in three, which is what it is: fnl_start() takes the callbacks
 * and starts the render thread, fnl_pump() is one turn of the window server,
 * and fnl_stop() joins the render thread and lets the device go. A caller
 * with an event loop of its own -- a toolkit's, an engine's -- runs the three
 * around it; see fenestal.h. The three are the host's: each walks the host's
 * windows and does its phase for every one. */

/* The device pair, as far as the main thread delivers it: on_gpu_created at
 * a window's start and on_gpu_lost at its stop. Marked in Host::in_callback
 * so that a caller re-entering fnl_start(), fnl_pump(), fnl_stop() or
 * fnl_window_create() from one is refused -- they are [main] too, so the
 * thread test does not see the re-entry. The render thread's pairs are not
 * marked: the thread test refuses those. */
static void deliver_gpu_created(App *a)
{
	/* The pixel scene's objects before the caller's, as on the render
	 * thread (device_recover()). */
	pixels_gpu_created(a);
	if (!a->cb.on_gpu_created)
		return;
	const bool was        = a->host->in_callback;
	a->host->in_callback = true;
	const App *cb_was    = app_device_cb_enter(a);
	a->cb.on_gpu_created(a->cb.ud, a);
	app_device_cb_leave(cb_was);
	a->host->in_callback = was;
}

static void deliver_gpu_lost(App *a)
{
	/* The caller's job may be making objects on the device going. */
	app_prepare_wait(a);
	if (a->cb.on_gpu_lost) {
		const bool was        = a->host->in_callback;
		a->host->in_callback = true;
		a->cb.on_gpu_lost(a->cb.ud, a);
		a->host->in_callback = was;
	}
	pixels_gpu_lost(a);
}

/* The render thread and the device for one window, started from fnl_start()
 * for every window on the host. The window's callbacks are already in place
 * (fnl_start() copied the first's, fnl_window_create() each later one's), the
 * first on_gpu_created is delivered, the state the frame was built in is
 * settled, and the thread is started -- the per-window half of what
 * fnl_start() was before there was a host. It returns a negative result where
 * this window could not start, leaving the others it was called among
 * untouched. */
static FnlResult window_start(App *a)
{
	/* This window's own device, held by this thread for what the callbacks
	 * and the frame policy ask of it. Each window enters its own, for a
	 * renderer whose context is current on one thread at a time: a window
	 * created later built its own since the first's, and a caller's
	 * on_gpu_created would otherwise build one window's objects in the
	 * other's. No renderer here needs it (renderer.h). */
	if (a->renderer && a->renderer_ready)
		RENDERER(a)->thread_enter(a);
	app_aa_settle(a);
	a->in_run = true;
	/* A device that did not survive the enter is not handed to the caller:
	 * the loop's device_recover() makes one and delivers the first
	 * on_gpu_created itself, on the render thread, as it does after every
	 * later loss. Nor is a window
	 * still owed a renderer (a swap that failed both ways): its first
	 * on_gpu_created comes with renderer_owed_retry()'s build. */
	const bool created = a->renderer && a->renderer_ready &&
						 !RENDERER(a)->lost(a);
	if (created) {
		/* Set with or without a callback, so that a caller which registered
		 * only on_gpu_lost gets exactly one per loss. See
		 * App::cb_gpu_created. */
		a->cb_gpu_created = true;
		deliver_gpu_created(a);
	}

	/* Anything asked for between the window's creation and here, spent
	 * before the render thread can latch the state without it. */
	app_drain_requests(a);

	/* Handed to the render thread, which takes it at the top of its loop;
	 * taken back in fnl_stop(), after the join. See
	 * FnlRendererVtbl::thread_enter. A window owed a renderer has no
	 * context to hand or take. */
	if (a->renderer && a->renderer_ready)
		RENDERER(a)->thread_leave(a);
	/* An earlier run's fnl_stop() left the flag set; this run's thread
	 * would end on its first turn. And what that run recorded names objects
	 * its last on_gpu_lost destroyed, drawn by callbacks that may be others
	 * now: the first frame is recorded afresh, in a window where nothing
	 * moves too, and builds on none before it (run_gen). */
	fnl_mutex_lock(&a->lock);
	a->quit = false;
	a->want_user_gen++;
	fnl_mutex_unlock(&a->lock);
	a->run_gen++;
	if (!fnl_thread_start(&a->render_thread, render_loop, a)) {
		if (a->renderer && a->renderer_ready)
			RENDERER(a)->thread_enter(a);
		/* A job on_gpu_created started is joined first, whatever the
		 * program delivers below: the device goes with the window. */
		app_prepare_wait(a);
		/* Where on_gpu_created ran the pair is balanced here:
		 * fnl_shutdown() destroys the device objects and never calls back.
		 * A device lost before the run was never handed over, so there is
		 * nothing to take back. */
		if (created) {
			a->cb_gpu_created = false;
			if (a->cb.on_gpu_lost || pixels_gpu_live(a)) {
				FNL_ASSERT(a->renderer); /* created says so */
				RENDERER(a)->wait_idle(a);
				deliver_gpu_lost(a);
			}
		}
		a->in_run = false;
		return fnl_fail(FNL_ERR_SYSTEM, "could not start the render thread");
	}
	fnl_atomic_store_bool(&a->render_thread_started, true);
	return FNL_OK;
}

/* The teardown half, for one window, from fnl_stop(): the render thread
 * joined, the device drained and let go, the last on_gpu_lost delivered.
 * Idempotent. */
static void window_stop(App *a)
{
	if (!a->in_run)
		return;

	/* Joined here rather than left to fnl_shutdown, so that a caller which
	 * runs, inspects and only then shuts down is not reading state a live
	 * render thread is still writing. */
	render_thread_stop(a);
	/* For the last on_gpu_lost below and for the teardown, both of which
	 * are this thread's. None where a move to another renderer left one
	 * owed and unbuilt (renderer_swap()). */
	if (a->renderer && a->renderer_ready)
		RENDERER(a)->thread_enter(a);

	/* A job of fnl_scene_prepare()'s before the drain, whatever path
	 * follows: one still submitting would put work on the queue after it,
	 * and its objects are the device's, torn down next. Nothing where none
	 * runs. */
	app_prepare_wait(a);

	/* After the join *and* after the device has drained: the join says
	 * nothing about the queue, and a caller destroying its pipelines here
	 * would destroy objects a submitted command buffer is still executing
	 * (VUID-vkDestroyPipeline-pipeline-00765). Only where the caller still
	 * holds the device: an unrecovered loss has delivered its on_gpu_lost. */
	if (a->renderer && a->renderer_ready && a->cb_gpu_created) {
		RENDERER(a)->wait_idle(a);
		a->cb_gpu_created = false;
		deliver_gpu_lost(a);
	}

	a->in_run = false;
}

FnlResult fnl_start(App *a, const FnlCallbacks *cb)
{
	if (!a)
		return FNL_ERR_INVALID_ARGUMENT;
	/* The pump runs here, and everything the window server delivers is
	 * attributed to the thread fnl_init() ran on; another thread would pump
	 * a connection it did not open. */
	if (app_thread() != APP_THREAD_MAIN)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_start() must be called "
						"on the thread that called fnl_init()");
	/* The host's run is begun once: a nested fnl_start() -- from a callback
	 * of a window, or on a second window of a run already going -- is
	 * refused, since the render threads it would start are the run's. The
	 * outer on_gpu_created is on this thread, before `running` is set, so
	 * the callback flag is asked as well. */
	if (a->host->in_callback)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_start() called from a callback");
	if (a->host->running)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT, "fnl_start() called from a "
												  "callback of its own");

	/* Copied, not referenced: the render thread reads these every frame, and
	 * the caller's FnlCallbacks may be a local. The three size tests are
	 * fnl_init()'s, for its reasons. NULL is no callbacks and not the last
	 * run's: a second run would otherwise call the first's on_record with
	 * this run's ud. */
	FnlCallbacks c = { 0 };
	if (cb) {
		if (cb->size > sizeof *cb)
			return fnl_fail(FNL_ERR_VERSION_MISMATCH,
							"FnlCallbacks is %zu bytes; this build knows %zu",
							cb->size, sizeof *cb);
		if (cb->size < offsetof(FnlCallbacks, on_gpu_created))
			return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
							"FnlCallbacks::size is %zu; set it to sizeof "
							"(FnlCallbacks)",
							cb->size);
		if (cb->size % FNL_ALIGNOF(FnlCallbacks) != 0)
			return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
							"FnlCallbacks::size is %zu, which is not a size "
							"this struct has ever had; set it to sizeof "
							"(FnlCallbacks)",
							cb->size);
		/* Into the zeroed copy before it is the window's: a second run's
		 * smaller descriptor would otherwise leave the first run's pointers
		 * standing past its end, called with this run's ud. */
		memcpy(&c, cb, cb->size);
	}
	a->cb = c;

	/* Every window the host lists, each on its own render thread. A host with
	 * one window is what a caller with one window sees; a host with several
	 * starts them all under the one pump. A window created after this returns
	 * is started by the host's pump on its next turn (fnl_pump()). */
	Host *h = a->host;
	for (App *w = h->windows; w; w = w->next) {
		/* A window whose close was asked for is not started again: the
		 * caller is about to give it back, and a run would only stop it on
		 * its first turn (fnl_pump() skips the same windows). */
		if (fnl_atomic_load_bool(&w->should_close))
			continue;
		FnlResult rc = window_start(w);
		if (rc < 0) {
			/* This window would not start, and window_start() has undone
			 * what it had done; the ones before it did, and are stopped
			 * rather than left drawing a run that never began, for which
			 * the host is not marked running. */
			for (App *v = h->windows; v != w; v = v->next)
				window_stop(v);
			return rc;
		}
	}
	h->running = true;

	return FNL_OK;
}

/* One turn of the pump: exactly what fnl_run()'s loop does, for a caller that
 * has a loop of its own. FNL_SKIPPED once every window on the host is closing,
 * which is the cue to call fnl_stop(); a negative result is the backend's, and
 * fnl_run()'s loop stops on it as this caller's should. */
FnlResult fnl_pump(App *a, int timeout_ms)
{
	if (!a)
		return FNL_ERR_INVALID_ARGUMENT;
	if (app_thread() != APP_THREAD_MAIN)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_pump() must be called "
						"on the thread that called fnl_init()");
	/* The header forbids it from a callback: the outer device pair runs on
	 * this thread, and pumping from inside one would re-enter the turn. */
	if (a->host->in_callback)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_pump() called from a callback");
	/* The run is the host's: the caller's own loop pumps until every window on
	 * it has closed, and this turn is from inside the run fnl_start() began.
	 * Not `a->in_run`: `a` may be a window already closed while another on the
	 * host is still going. */
	if (!a->host->running)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT, "fnl_pump() outside "
												  "fnl_start() and fnl_stop()");
	/* The host's pump serves every window it lists; one closing is another's
	 * business still. A window whose close was asked for has its render thread
	 * joined here, so a caller that closes a window and pumps once more does
	 * not leave it drawing. Nothing is freed: the caller gave fnl_pump() an
	 * app, and freeing a window here -- least of all `a` itself -- would free
	 * memory it still holds. fnl_shutdown() on each is what frees them, and
	 * the host with its last. */
	Host *h = a->host;
	/* A scene that would build on no renderer here (fnl_scene_failed()): the
	 * window has closed, and the run ends with why, once. */
	for (App *w = h->windows; w; w = w->next)
		if (fnl_atomic_load_bool(&w->scene_dead)) {
			fnl_atomic_store_bool(&w->scene_dead, false);
			return fnl_fail(FNL_ERR_NO_DEVICE, "the scene would not build: %s",
							w->scene_why);
		}
	/* A terminating signal ends every window's run, not just the one that
	 * installed the handler. */
	if (fnl_atomic_load_bool(&h->quit))
		for (App *w = h->windows; w; w = w->next)
			fnl_atomic_store_bool(&w->should_close, true);
	for (App *w = h->windows; w; w = w->next)
		if (w->in_run && fnl_atomic_load_bool(&w->should_close))
			window_stop(w);
	/* A device lost may be every window's, as Vulkan's and Direct3D 12's
	 * are, and none is made again while a window still has objects on the
	 * old one. A window stopped has no render thread to let go of its own,
	 * and keeps them until the caller gives it back, which under fnl_run()
	 * is when the run is over: the ones still drawing would wait for it
	 * until then. */
	for (App *w = h->windows; w; w = w->next)
		if (!w->in_run && fnl_atomic_load_bool(&w->should_close) &&
			w->renderer && w->renderer_ready && RENDERER(w)->lost(w))
			RENDERER(w)->destroy_device_objects(w, false);
	/* Every window on the host is closing: the run is over, and this turn
	 * returns the cue without pumping -- there is no window server left to
	 * wait on, and blocking here is the single-window loop that used to
	 * return on should_close. The windows are the caller's to shut down. */
	bool open = false;
	for (App *w = h->windows; w; w = w->next)
		if (!fnl_atomic_load_bool(&w->should_close)) {
			open = true;
			break;
		}
	if (!open)
		return FNL_SKIPPED;
	/* A window created after fnl_start() returns is started here, so that it
	 * draws from this turn on rather than never (fnl_window_create() leaves
	 * it able to draw but not yet threaded). A window that has closed is not
	 * started again: it is still on the registry until fnl_shutdown(), and a
	 * restart would hand back a render thread the caller is about to give the
	 * window up from. */
	for (App *w = h->windows; w; w = w->next)
		if (!w->in_run && !fnl_atomic_load_bool(&w->should_close)) {
			FnlResult rc = window_start(w);
			if (rc < 0)
				return rc;
		}
	BACKEND(a)->pump(a, timeout_ms);
	/* Another colour asked for (fnl_request_color()) is every window's: one
	 * at rest is given the frame that takes it up. */
	const uint32_t color = fnl_atomic_load_u32(&h->want_color);
	if (color != h->color_asked) {
		h->color_asked = color;
		for (App *w = h->windows; w; w = w->next)
			fnl_invalidate(w);
	}
	/* The caller's own, on this thread, now the turn's own work is done:
	 * the descriptors the turn found ready, then the calls other threads
	 * queued for it (src/core/watch.c). Before the requests below, so a
	 * knob either turned is spent on this turn. */
	app_watch_dispatch(h);
	app_post_main_drain(h);
	/* After the pump rather than before it: a request made from the frame
	 * that was drawn while the pump blocked should be spent on the turn that
	 * wakes, not held for the one after. The pump's own host, and every
	 * window's requests on it, are drained here. */
	for (App *w = h->windows; w; w = w->next)
		if (!fnl_atomic_load_bool(&w->should_close))
			app_drain_requests(w);
	return BACKEND(a)->check_error(a);
}

/* What fnl_run() does after its loop: the render thread of every window on
 * the host joined and the device let go. Idempotent, since a caller's own
 * loop may end early. */
FnlResult fnl_stop(App *a)
{
	if (!a)
		return FNL_ERR_INVALID_ARGUMENT;
	/* [main], as the header says: it joins every window's render thread and
	 * stops the host's run, which the pump's thread owns. */
	if (app_thread() != APP_THREAD_MAIN)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_stop() must be called on the thread that "
						"called fnl_init()");
	/* From the outer device pair, on this thread, it would join a thread the
	 * callback's own frame is being drawn on, or stop the run out from under
	 * the loop that is delivering it. */
	if (a->host->in_callback)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_stop() called from a callback");
	/* Every window's, not only `a`'s: `a` may be one that has already closed
	 * while another on the host is still running, and stopping must join
	 * them all. window_stop() is idempotent, so a stopped window is a no-op. */
	Host *h = a->host;
	for (App *w = h->windows; w; w = w->next)
		window_stop(w);
	/* The run is over, so a later fnl_pump() is refused and a fnl_start()
	 * may begin a new one. Only after the joins: a window still drawing is a
	 * run still going. */
	h->running = false;
	return FNL_OK;
}

/* The three above, in a loop: what a program without a loop of its own
 * calls. */
FnlResult fnl_run(App *a, const FnlCallbacks *cb)
{
	FnlResult rc = fnl_start(a, cb);
	if (rc < 0)
		return rc;
	while ((rc = fnl_pump(a, -1)) == FNL_OK)
		;
	(void)fnl_stop(a);
	return rc == FNL_SKIPPED ? FNL_OK : rc;
}
