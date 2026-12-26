/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The backend seam: everything the core asks of a window server. One of two
 * dispatch tables; see DESIGN *Two dispatch tables*.
 *
 * The core never asks for a native handle or for where the window is on
 * screen: Wayland cannot answer either, and a seam entry one backend cannot
 * fill is one to renegotiate. The pointer is moved for the MCP port alone
 * (pointer_warp), where the window server lets a client move it.
 *
 * Every entry takes the App; the window's own state hangs off it as
 * App::backend_state, and the host's as Host::backend_host. The seam splits
 * along the same line the core does: a host opens the connection and runs
 * the one pump, and a window opens on that connection. The entries that are
 * the host's are marked so in the comment on each; the rest are one window's.
 *
 * ---- when an entry can be called -------------------------------------------
 *
 * Every entry except window_close(), host_close() and wakeup() runs only
 * between a successful host_open() and window_open() and the start of
 * window_close(), so a backend does not test App::backend_state or its window
 * there. The two closes are also the failed-open path out of fnl_init(), and
 * wakeup() may arrive from a signal handler or from another thread at any
 * moment, window_close() included; those three test.
 *
 * Which thread: the pump's, except the entries the frame makes -- frame_wait,
 * frame_request, frame_cancel, window_on_screen, set_geometry, ack_configure,
 * apply_scale, present_pixels, present_window_renew, present_window_hold,
 * present_due and flush are the render thread's, which has been joined
 * before window_close(), and buffer_granularity is asked by whichever thread
 * is building a swapchain. The pump asks window_on_screen as well
 * (app_drain_requests(), of a size owed to a minimized window), so it answers
 * from what either may read. update_scale is called twice from fnl_init() as
 * well, ahead of the first pump turn, so a backend that queues requests
 * flushes for itself there.
 */

#ifndef FNL_BACKEND_H
#define FNL_BACKEND_H

/* Included from app.h, which has App and FnlResult by this point. */

/* Which backend a table is, for what has one half per backend beside the
 * table: a renderer's bridges. From 1, so that a table which never said is
 * caught where the backend is chosen rather than taken for Wayland. */
typedef enum {
	BACKEND_WAYLAND = 1, BACKEND_X11, BACKEND_KMS, BACKEND_WIN32,
	BACKEND_COCOA
} BackendId;

/* fnl_backend() answers with BackendId's value as FnlBackend. */
FNL_STATIC_ASSERT((int)BACKEND_WAYLAND == (int)FNL_BACKEND_WAYLAND &&
				   (int)BACKEND_X11 == (int)FNL_BACKEND_X11 &&
				   (int)BACKEND_KMS == (int)FNL_BACKEND_KMS &&
				   (int)BACKEND_WIN32 == (int)FNL_BACKEND_WIN32 &&
				   (int)BACKEND_COCOA == (int)FNL_BACKEND_COCOA,
				  "FnlBackend and BackendId must agree");

/* What a frame's pixels are, for FnlBackendVtbl::present_pixels -- the copy
 * path's, where the backend scans out what the renderer read back. The two
 * 8-bit orders are a byte a channel; PIXELS_RGB10 is one 32-bit word a
 * pixel, R in bits 9:0, G 19:10, B 29:20 and the two above ignored, which is
 * Vulkan's A2B10G10R10_UNORM_PACK32: the 10-bit PQ frame an HDR output scans
 * out. DRM's XRGB2101010 names the same three channels in the opposite
 * order (R 29:20, B 9:0), so a backend that scans it out swaps them --
 * kms.c's scan_row(). */
typedef enum {
	PIXELS_BGRA8 = 0,
	PIXELS_RGBA8 = 1,
	PIXELS_RGB10 = 2,
} FnlPixelFormat;

typedef struct FnlBackendVtbl {
	/* As it goes on screen: "Wayland", "X11", "Win32", "Cocoa", "KMS". */
	const char *name;
	BackendId id;
	/* As FNL_BACKEND spells it, at configure and in the environment:
	 * "wayland", "x11", "kms", "win32", "cocoa". */
	const char *key;

	/* Why this session has none of this backend, as it goes in the log --
	 * "no WAYLAND_DISPLAY" -- or NULL where it may. Read from the
	 * environment alone, before open(), and only where the backend is
	 * chosen rather than named: a session with no reason to have one is
	 * not made to try. backend_always_present() where the system has one
	 * backend and nothing to choose. */
	const char *(*absent)(void);

	/* What stands between this backend and a window server of its own, as
	 * it goes on screen, or "" for nothing: a string literal. Asked and not
	 * a field beside `name`, because it is only known once the process is
	 * running. Callable at any time and from any thread, so it reads
	 * nothing of App::backend_state. */
	const char *(*host)(const App *a);

	/* The GPUs here that can be moved to another kernel driver, into `out`,
	 * at most `max`, and how many; and the move, `g` onto `driver`, true
	 * once it is bound and its device nodes are there. An NVIDIA GPU
	 * between nouveau and NVIDIA's own module, through a root helper
	 * (src/backend/kms/kms_driver.c): KMS's alone, the one backend whose
	 * program nothing else shares the GPU with; the others name the
	 * no-ops. Nothing is listed where the card the backend scans out on
	 * is an NVIDIA GPU's: it holds that card for the window's life.
	 * Each may wait on a program, so neither is the pump's: they are asked
	 * by fnl_init() after open(), by the render thread at a move with
	 * nothing of the renderer built, and by the move's own thread, and
	 * read of App::backend_state only what open() set and nothing writes
	 * again. DESIGN *Another kernel driver, with the window open*. */
	int (*gpu_drivers)(const App *a, GpuDriver *out, int max);
	bool (*gpu_driver_set)(const App *a, const GpuDriver *g,
						   const char *driver);
	/* Whether this process holds `g` open as its driver counts a hold --
	 * a descriptor on the GPU's own nodes, and on NVIDIA's module any
	 * /dev/nvidia* -- with the first such path in `what`: asked of the
	 * renderer drawn across a move, which must hold none of it (DESIGN
	 * *Drawn across the move*). With `every_nvidia`, any /dev/nvidia*
	 * whatever `g` is bound to: asked before the move, with no renderer
	 * built, when nothing of NVIDIA's driver may be left in the process.
	 * From any thread. */
	bool (*gpu_driver_held)(const App *a, const GpuDriver *g,
							bool every_nvidia, char *what, size_t size);

	/* The transparent margin a client-decorated window carries outside its
	 * geometry, in logical points, or 0 where the window server draws its own
	 * resize edges. In force only while there is a titlebar; deco_margin()
	 * is the reader. */
	int grab_ring;

	/* Whether frame_wait() blocks until the server asks for a frame,
	 * timestamped into App::frame_cb_at, or returns at once and leaves the
	 * present as the only throttle. Picks the late-latch signal in
	 * src/core/frame.c.
	 *
	 * Declared, never divined from `App::frame_cb_at > 0.0`: only an
	 * inviting backend writes that field, so the test reads as a permanent
	 * zero everywhere else and nothing fails. */
	bool invites;

	/* Whether the frame loop holds each frame, ahead of its latch, until the
	 * window server says the frame before it is on the screen
	 * (app_frame_answered()): where the present is the only throttle and
	 * the graphics API keeps frames waiting ahead of the screen. X11's,
	 * from the Present extension's completions: Mesa's Vulkan WSI kept
	 * three there, 54 ms from a frame's latch to the screen. Not Win32's
	 * until it is measured. Declared, for invites' reason. */
	bool display_waits;

	/* A configure's ack must not reach the window server before the frame
	 * that answers it is on the screen: X11's _NET_WM_SYNC_REQUEST, whose
	 * counter the manager waits on and the flush after the present sets.
	 * A graphics API whose present only queues the frame for a thread of
	 * the driver's own waits for it to be shown first, where it can tell
	 * (VK_KHR_present_wait), and only on the frame that acks. */
	bool ack_when_shown;

	/* Whether the window is the output itself, as on KMS: it can be neither
	 * minimized nor maximized and restored, so the titlebar offers neither
	 * (deco_button_rects()), and its size is the output's display mode,
	 * chosen with set_mode and set_output rather than asked for with
	 * request_size. Declared, for invites' reason. */
	bool is_output;

	/* Whether set_output can move the window only while it is fullscreen:
	 * Wayland, whose clients place nothing and can only name the output a
	 * fullscreen window fills. The titlebar's output box is drawn dim and
	 * inert there, since the bar is never shown in fullscreen. */
	bool outputs_fullscreen_only;

	/* ---- lifetime ------------------------------------------------------
	 *
	 * The host's two and the window's two. host_open() connects to the
	 * window server and puts what the connection owns in Host::backend_host;
	 * window_open() makes a window on that connection and puts what the
	 * window owns in App::backend_state. X11's windows connect each on its
	 * own, so there it is window_open() that finds no server. */

	/* Connect, bind the globals, and put the connection's own state in
	 * Host::backend_host. Everything this allocates is released by
	 * host_close(), which must be safe on a partly-opened host because this
	 * is also the failure path out of fnl_init().
	 *
	 * FNL_ERR_NO_DISPLAY says there is no window server here to speak to,
	 * and only that: where the backend was chosen, fnl_init() opens the next
	 * in the order and never calls this backend's host_close(), so what this
	 * connected before returning it, it has closed itself. It is never
	 * returned for a failure the next backend would meet as well -- memory, a
	 * descriptor -- which ends fnl_init() instead, and whose host is closed
	 * by app_teardown(). */
	FNL_MUST_USE FnlResult (*host_open)(App *a);
	void (*host_close)(App *a);

	/* Create a window on the host's connection, and block until the server
	 * has configured it. Everything this allocates is released by
	 * window_close(), which must be safe on a partly-opened window because
	 * this is also the failure path out of fnl_window_create(). The host's
	 * connection stays open across it. FNL_ERR_NO_DISPLAY is stepped past
	 * from here as from host_open(), once both are closed. */
	FNL_MUST_USE FnlResult (*window_open)(App *a);
	void (*window_close)(App *a);

	/* ---- the event loop, the host's ------------------------------------
	 *
	 * One pump serves every window on the host: it blocks on the one
	 * connection and dispatches what arrives to the window it belongs to. */

	/* One turn: block until something arrives, then dispatch it. `timeout_ms`
	 * bounds the block -- -1 for as long as it takes, 0 to not wait at all --
	 * and is min'd into whatever the backend's own deadlines already ask for,
	 * so a caller's own loop (fnl_pump()) keeps its cadence. */
	void (*pump)(App *a, int timeout_ms);
	/* Break a blocked pump() from another thread. */
	void (*wakeup)(App *a);
	/* Wait for one of the library's own threads to end, where the one that
	 * waits may be the window's and the one waited for inside a graphics
	 * driver. On Win32 a call that makes, presents, acquires from or destroys
	 * a swapchain may send the window a message and come back once its thread
	 * has answered it (the Vulkan specification says which, at
	 * VkWin32SurfaceCreateInfoKHR), so a plain join could wait for ever;
	 * elsewhere it is backend_thread_join(), which is one. */
	void (*thread_join)(App *a, FnlThread t);
	/* Non-zero once the connection has failed, with the reason recorded. The
	 * loop ends on it. */
	FNL_MUST_USE FnlResult (*check_error)(App *a);

	/* A caller's descriptor in the pump's wait (fnl_watch()), the host's.
	 * watch_add() puts `w->handle` in for `w->events`, watch_set() changes
	 * that from `was`, and watch_del() takes it out; a watch asking for no
	 * events is out of the wait, since an error or a hangup would otherwise
	 * end every wait for a watch that asked for nothing. A refusal records
	 * why (fnl_fail) and changes nothing. The pump reports what it found
	 * with app_watch_ready(), and only after the backend's own descriptors
	 * have been matched: a number the caller closed under its watch may
	 * since have become one of them. Pump thread; `a` is any window on the
	 * host, perhaps one already closed. */
	FNL_MUST_USE bool (*watch_add)(App *a, struct FnlWatch *w);
	FNL_MUST_USE bool (*watch_set)(App *a, struct FnlWatch *w, uint32_t was);
	void (*watch_del)(App *a, struct FnlWatch *w);

	/* ---- what the render thread sends ----------------------------------
	 * Immediately around the present, which is what carries them to the
	 * server. */

	/* The window geometry and opaque region for the buffer about to be
	 * committed. Sent with that buffer rather than from the configure
	 * handler, which would describe a size the surface does not have yet. */
	void (*set_geometry)(App *a, int w, int h, int margin);
	/* Answer the configure this buffer is the answer to. */
	void (*ack_configure)(App *a, uint32_t serial);
	/* Ask to be told when the next frame is wanted, and take that request
	 * back when the present it was riding on never committed -- or, where
	 * the server had answered that present already, say so in
	 * App::present_answered_anyway and keep it; renderers call it through
	 * app_frame_take_back(). */
	void (*frame_request)(App *a);
	void (*frame_cancel)(App *a);
	/* Block until the server invites another frame, or until the wait times
	 * out. False on timeout, which the loop reads as "the window is not on
	 * screen" -- but see TRANSITION_GRACE in src/core/frame.c. */
	bool (*frame_wait)(App *a, bool break_on_urgent);

	/* Is there anywhere for a frame to go? False means minimized, hidden or
	 * otherwise not shown. Cheap and non-blocking: the frame asks every turn.
	 * A backend that can only answer by waiting for an invitation says true
	 * and answers through frame_wait(). A window that is mapped but fully
	 * covered is not this entry's to report; see
	 * FnlRendererVtbl::occluded. */
	bool (*window_on_screen)(const App *a);

	/* A pointer put at (x_pt, y_pt) in the window, window points, by a caller
	 * that is not the window server: the MCP port. A backend that keeps a
	 * pointer of its own -- KMS, which draws the cursor -- moves it there, so
	 * that what is on screen is where the program acts; a window server
	 * that lets a client move its pointer is asked to, and where none
	 * does this is backend_noop_pointer_warp. Pump thread. */
	void (*pointer_warp)(App *a, double x_pt, double y_pt);

	/* A frame's pixels, for a backend that shows them itself: the copy
	 * path, where no device can present to the output and the frame is
	 * drawn on a headless surface (RendererState::present_copy). Called once
	 * the device has finished the frame, right after its present; `px` is
	 * good until this returns. 32-bit pixels, rows `pitch` bytes apart, in
	 * the order `fmt` names -- the 10-bit one only where the backend said it
	 * could scan out HDR. Under vsync this waits until they are on screen,
	 * which makes it the throttle the swapchain's present is everywhere
	 * else. Everywhere else it is backend_noop_present_pixels, and never
	 * called. */
	void (*present_pixels)(App *a, const void *px, int w, int h,
						   size_t pitch, FnlPixelFormat fmt);

	/* A native window of its own for the renderer to present into, made
	 * anew at a move to another GPU (fnl_request_gpu()): called by the
	 * renderer's recovery between the old surface's teardown and the new
	 * one's, on the render thread. A driver can claim a window for good --
	 * on Win32 a pixel format, which a window takes once: aspire's Intel
	 * Vulkan driver sets one, and NVIDIA's swapchain on that window is then
	 * VK_ERROR_NATIVE_WINDOW_IN_USE_KHR for the window's life; or a window
	 * server can keep a surface's last frame for good, as GNOME Shell does
	 * once lavapipe draws where a hardware GPU did. Win32's is a child
	 * window filling the client area and Wayland's a subsurface covering
	 * the surface, each made at the first move and made again at each one
	 * after; backend_noop where neither has been seen. */
	void (*present_window_renew)(App *a);
	/* The window the frames go into, about to lose its swapchain -- a
	 * move, a loss, a swap of renderer -- told while the swapchain is
	 * still up, on the render thread, by every renderer's recovery and by
	 * the swap. Where the window server shows what was last painted under
	 * a window whose swapchain has gone, the backend paints the gap's
	 * picture there first: the frame read back (App::snap), else black --
	 * the same picture as the frame on screen, or the fallback the veil
	 * makes of the gap, never one from an earlier move. Win32's; backend_noop
	 * where the window server keeps the last frame or fills the gap itself
	 * (DESIGN *The veil*). */
	void (*present_window_hold)(App *a);
	/* A frame held back to be shown at the last moment that still makes its
	 * refresh, its moment come (App::present_due_at) and no later frame drawn
	 * to take its place: shown now. The loop calls it at a turn's top and
	 * from its waits, none of which sleeps past the time, and clears the time
	 * first. KMS's, where the copy path keeps the newest frame without vsync
	 * (scan_hold()); backend_noop wherever nothing sets the time. */
	void (*present_due)(App *a);

	/* Send whatever has been queued onto the wire now, without waiting for
	 * the next commit: the ack and the frame request must ride out with the
	 * present, and a state change made by a frame whose acquire timed out
	 * must not wait for the next one. A no-op where requests are not
	 * queued. While App::ack_held, the ack it would release is kept. */
	void (*flush)(App *a);
	/* [any thread] The frame that acks the last configure is on the screen:
	 * release the ack now, which flush() kept while App::ack_held. From the
	 * renderer's thread that waited for the frame, so the render thread
	 * goes on drawing meanwhile. Where ack_when_shown; NULL elsewhere. */
	void (*ack_release)(App *a);

	/* ---- window state --------------------------------------------------
	 * Asked for, not set: a server may answer with something else, or with
	 * nothing, and what actually happened comes back as a configure. */

	/* Ask for a *window* of this size, in logical points: the titlebar is
	 * already in the height, and the sizes are positive. The backend
	 * publishes the size it asked for where no answer will follow, and
	 * corrects itself when the answer differs.
	 *
	 * Reached only through app_request_size(), which refuses while the
	 * window is fullscreen or maximized -- fnl_request_size_pt() promises that,
	 * and a window server cannot be relied on to decline by itself. */
	void (*request_size)(App *a, int w_pt, int h_pt);
	/* Have the window server announce the window's size anew, the window
	 * ending at the size it has: the render thread asks when every
	 * swapchain made at that size is out of date at once (frame.c,
	 * swap_stale_note()). backend_noop where that has not been seen. */
	void (*nudge_size)(App *a);
	void (*set_fullscreen)(App *a, bool on);
	void (*set_maximized)(App *a, bool on);
	void (*minimize)(App *a);

	/* ---- the output's modes, where is_output, and the outputs -----------
	 * Modes are KMS's alone: elsewhere the list answers 0 and set_mode does
	 * nothing (backend_noop_*). The outputs are every backend's: KMS lists
	 * its card's, and a window server's backend publishes its monitors
	 * (app_publish_outputs()) and answers from that copy
	 * (backend_published_outputs()). The lists are asked from any thread --
	 * the titlebar's are drawn on the render thread and hit-tested on the
	 * pump's, and the public getters are [any] -- so they read nothing that
	 * changes after open() but atomics, or App::lock's copy.
	 *
	 * modes: the modes of the output the window is on, at most `max`, in the
	 * order a list shows them; `*current` is the index of the one in force,
	 * or -1. outputs: the outputs the window can be on, their names into
	 * `names`, at most `max`; `*current` likewise. */
	int (*modes)(const App *a, FnlMode *out, int max, int *current);
	int (*outputs)(const App *a, char (*names)[OUTPUT_NAME_MAX], int max,
				   int *current);
	/* Set the mode of this size, the refresh nearest, on the output the
	 * window is on; or move the window to the output of this name -- on
	 * KMS at its preferred mode, under a window server at the window's
	 * size and state, where app_place_on_output() puts it. Neither
	 * answers: what happened comes back as a publish, like a configure. */
	void (*set_mode)(App *a, const FnlMode *mode);
	void (*set_output)(App *a, const char *name);
	/* FnlAspect, FnlOverscan or FnlRates changed (App::aspect_fit,
	 * overscan_fit, rates_fit): the
	 * window shows its mode again as they now say. KMS's alone: backend_noop
	 * elsewhere, where the window server owns the modes. */
	void (*set_fit)(App *a);

	/* Hand the pointer over and let the window server move or resize the
	 * window from the press currently held; see fnl_begin_move(). The edge
	 * is this library's own spelling, mapped by each backend, and EDGE_NONE
	 * is rejected rather than guessed at. Also what the library's own
	 * titlebar and resize edges call, from deco_drag() and deco_press(), so
	 * a backend keeps what it needs of the held press -- a serial, a root
	 * position -- as each button event arrives. */
	void (*begin_move)(App *a);
	void (*begin_resize)(App *a, Edge edge);

	/* Re-apply the size floor after it moved. Called when a caller replaces
	 * the titlebar, and once after the renderer's first GPU list, which
	 * puts the GPU box in the bar: the two things that change
	 * deco_min_window() after open(). */
	void (*apply_size_bounds)(App *a);

	/* ---- scale --------------------------------------------------------- */

	/* Re-resolve the surface scale from the outputs, the compositor's
	 * preference, the override and whatever ceiling the device reported.
	 * Idempotent; called whenever any of those may have moved. */
	void (*update_scale)(App *a);

	/* Tell the server how many logical points the buffer covers, and return
	 * whether anything had to be said. The frame's size is already latched,
	 * so it compares against what was last applied. */
	bool (*apply_scale)(App *a);

	/* The multiple a presentable buffer's width and height must each be a
	 * whole number of, at this scale, or 1 when the backend has no such
	 * rule. Wayland without wp_viewporter has one: the buffer must be an
	 * exact multiple of the integer scale or the attach is rejected. */
	uint32_t (*buffer_granularity)(const App *a, int s120);

	/* ---- pointer ------------------------------------------------------- */

	/* Take and release the pointer. Captured, it stops moving and reports
	 * relative motion; where the reticle goes is the application's. A click
	 * into the presentable area calls capture_pointer from deco_press().
	 * The backend sets App::pointer_captured and says app_reticle_start()
	 * and app_reticle_publish(). */
	void (*capture_pointer)(App *a);
	void (*release_pointer)(App *a);

	/* App::cursor changed -- show it, if the pointer is somewhere it
	 * applies. A notification and not a setter: the backend's pointer path
	 * picks between it, a resize edge and nothing on every motion, and this
	 * asks for that decision once more. See deco_cursor_is_callers(). */
	void (*cursor_changed)(App *a);

	/* ---- text ---------------------------------------------------------- */

	/* Text entry was switched, or the caret moved. The mode itself is read
	 * per key from App::text_input; this is for a window server that has to
	 * be asked to compose. A no-op where there is nobody to ask. */
	void (*text_input_changed)(App *a);

	/* App::clip_out is what this window now offers; take the selection. */
	void (*clipboard_set)(App *a);
	/* Fetch the clipboard's text and hand it to app_clipboard_deliver(),
	 * now or when it arrives -- but always, even when there is none. */
	void (*clipboard_request)(App *a);

	/* ---- the title ------------------------------------------------------ */

	/* fnl_set_title(), from app_drain_requests(): tell the window server
	 * `utf8`, a copy the drain took under App::lock. The library's own bar
	 * draws the frame's copy and needs nothing from here. */
	void (*set_title)(App *a, const char *utf8);
	/* fnl_set_icon(), from app_drain_requests(): tell the window server
	 * App::icon, the pump's reference, NULL for none -- which puts back what
	 * it showed before the first one. Each picture it wants is made through
	 * app_icon_fit(), so every system chooses alike. A backend that makes
	 * its window again tells the new one App::icon itself. backend_noop
	 * where there is nobody to tell (KMS): the library's bar draws the
	 * frame's copy and needs nothing from here. */
	void (*set_icon)(App *a);
} FnlBackendVtbl;

/* The backends this build has, in the order fnl_init() tries them: DESIGN
 * *One build per operating system*. Windows and macOS have one each, by the
 * test CMake picks their sources with -- if(WIN32) there and _WIN32 here,
 * if(APPLE) and __APPLE__ likewise. A Linux build has those of Wayland, X11
 * and KMS that FNL_BACKEND gave it, each a -DFNL_HAVE_<NAME> beside its
 * sources, so a backend listed and not built is an undefined reference at
 * the link, and a build that defines none fails to compile the core's empty
 * list.
 *
 * FNL_BACKENDS(X) is X(key) for each, in order: the core's list and every
 * renderer's bridges are made from it, and cannot disagree on the set or on the
 * order. */
#if defined(_WIN32)
#  define FNL_BACKENDS(X) X(win32)
#elif defined(__APPLE__)
#  define FNL_BACKENDS(X) X(cocoa)
#else
#  if defined(FNL_HAVE_WAYLAND)
#    define FNL_WITH_WAYLAND(X) X(wayland)
#  else
#    define FNL_WITH_WAYLAND(X)
#  endif
#  if defined(FNL_HAVE_X11)
#    define FNL_WITH_X11(X) X(x11)
#  else
#    define FNL_WITH_X11(X)
#  endif
#  if defined(FNL_HAVE_KMS)
#    define FNL_WITH_KMS(X) X(kms)
#  else
#    define FNL_WITH_KMS(X)
#  endif
/* Wayland ahead of X11, which on a Wayland desktop is XWayland, a second
 * server between the window and the compositor; KMS last, and only where
 * neither window server is in the environment (kms.c, kms_absent()). */
#  define FNL_BACKENDS(X) FNL_WITH_WAYLAND(X) FNL_WITH_X11(X) FNL_WITH_KMS(X)
#endif

extern const FnlBackendVtbl fnl_backend_wayland;
extern const FnlBackendVtbl fnl_backend_x11;
extern const FnlBackendVtbl fnl_backend_kms;
extern const FnlBackendVtbl fnl_backend_win32;
extern const FnlBackendVtbl fnl_backend_cocoa;

/* Open a backend: the one FNL_BACKEND names in the environment, or else
 * the first in the order that is not absent and does not refuse with
 * FNL_ERR_NO_DISPLAY. Sets Host::backend. In app.c. */
FNL_MUST_USE FnlResult backend_choose_and_open(App *a);

/* The host's backend. The vtable is the program's -- one backend a process --
 * so it lives on the host and a window reaches it through its host. */
#define BACKEND(a) ((a)->host->backend)

/* ---- entries a backend may name rather than write --------------------------
 * In src/core/app.c. For a window server that has nothing to do there;
 * named in the backend's own table rather than left out, which designated
 * initialisers compile as a NULL entry.
 *
 * backend_noop serves every `void (*)(App *)` entry: frame_request,
 * frame_cancel, flush, text_input_changed, present_window_renew,
 * present_window_hold, present_due, set_icon. backend_frame_wait_shown is
 * frame_wait where nothing invites a frame: it answers from the backend's own
 * window_on_screen, and waits out FRAME_WAIT_S before saying no. */
void     backend_noop(App *a);
const char *backend_noop_host(const App *a);
int      backend_noop_gpu_drivers(const App *a, GpuDriver *out, int max);
bool     backend_noop_gpu_driver_set(const App *a, const GpuDriver *g,
									 const char *driver);
bool     backend_noop_gpu_driver_held(const App *a, const GpuDriver *g,
									  bool every_nvidia, char *what,
									  size_t size);
void     backend_noop_set_geometry(App *a, int w, int h, int margin);
void     backend_noop_ack_configure(App *a, uint32_t serial);
void     backend_noop_present_pixels(App *a, const void *px, int w, int h,
									 size_t pitch, FnlPixelFormat fmt);
bool     backend_noop_apply_scale(App *a);
uint32_t backend_noop_buffer_granularity(const App *a, int s120);
int      backend_noop_modes(const App *a, FnlMode *out, int max,
							int *current);
int      backend_noop_outputs(const App *a, char (*names)[OUTPUT_NAME_MAX],
							  int max, int *current);
void     backend_noop_set_mode(App *a, const FnlMode *mode);
void     backend_noop_set_output(App *a, const char *name);
/* FnlBackendVtbl::outputs for a window server's backend: the list it last
 * gave app_publish_outputs(), read under App::lock. */
int      backend_published_outputs(const App *a,
								   char (*names)[OUTPUT_NAME_MAX], int max,
								   int *current);
void     backend_noop_set_title(App *a, const char *utf8);
void     backend_noop_pointer_warp(App *a, double x_pt, double y_pt);
/* thread_join where no driver asks anything of the window's thread. */
void     backend_thread_join(App *a, FnlThread t);
FNL_MUST_USE FnlResult backend_noop_check_error(App *a);
bool     backend_frame_wait_shown(App *a, bool break_on_urgent);
/* absent() where there is nothing to choose: NULL. */
const char *backend_always_present(void);

/* host_open()/host_close() and window_open()/window_close() where a backend
 * has nothing process-wide or nothing per-window to do. */
FNL_MUST_USE FnlResult backend_noop_host_open(App *a);
void     backend_noop_host_close(App *a);
FNL_MUST_USE FnlResult backend_noop_window_open(App *a);
void     backend_noop_window_close(App *a);

#endif /* FNL_BACKEND_H */
