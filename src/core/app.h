/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Shared state and the interface each translation unit exposes to the others.
 * Include this first in every .c file.
 *
 * Nothing backend- or renderer-specific reaches this file: what it includes
 * is libc and the two shims. Each backend and each renderer keeps its own
 * state behind an opaque pointer (App::backend_state,
 * App::renderer_state).
 */

#ifndef APP_H
#define APP_H

#include "core/compiler.h" /* also pins _POSIX_C_SOURCE; must precede libc */
#include "core/thread.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

/* The backend's own state, defined by whichever one was compiled in and
 * opaque to everything else -- src/backend/<p>/<p>_state.h. The pointer is
 * App::backend_state.
 *
 * The window's half of a backend's state is there; the host's -- the
 * connection, its one pump and what the connection owns -- is beside it as
 * struct BackendHostState, reached as Host::backend_host. A backend that owns
 * nothing of its own at the host leaves the pointer NULL. */
struct BackendState;
struct BackendHostState;
/* The same for the graphics API: src/renderer/<g>/<g>_state.h,
 * App::renderer_state. */
struct RendererState;

/* ---- errors ----------------------------------------------------------------
 * Two tiers, and neither ends the process. The unrecoverable -- no window, no
 * GPU, no memory -- records what broke and returns a negative FnlResult, and
 * the caller unwinds. Anything degradable returns bool or NULL and puts one
 * line through the log callback.
 *
 * FNL_SKIPPED is the one non-zero success: an acquire that timed out, or a
 * frame for a window that is not on screen. It must not be logged as an
 * error -- an occluded window produces one every tenth of a second. */
#include "fenestal/fenestal.h"

/* Defined further down; the two dispatch tables name it first. */
typedef struct FnlApp App;
/* The process-wide half of the split; defined below App. */
typedef struct Host Host;

/* Record a failure and return the code, so a caller can write
 * `return fnl_fail(FNL_ERR_SYSTEM, "...")` and have both happen at once. */
FNL_MUST_USE FnlResult fnl_fail(FnlResult code, const char *fmt, ...)
	FNL_PRINTF(2, 3);
/* The same, recorded and not logged: a refusal said once already, asked
 * again -- the GPU listing and the renderer each open the Vulkan loader --
 * whose reason the caller still wants for its own line. */
FNL_MUST_USE FnlResult fnl_fail_quiet(FnlResult code, const char *fmt, ...)
	FNL_PRINTF(2, 3);
/* Both return the code they are given, which the Clang Static Analyzer
 * cannot see from another file: without this it walks paths on which a
 * failure came back as success. Its tree alone (build.sh's analyzer on
 * win64-clang-ucrt); the call is the same one. */
#if defined(__clang_analyzer__)
#define fnl_fail(code, ...) ((void)fnl_fail(code, __VA_ARGS__), (code))
#define fnl_fail_quiet(code, ...) \
	((void)fnl_fail_quiet(code, __VA_ARGS__), (code))
#endif
/* One line, for the degradable tier. Goes to the log callback, or to stderr
 * when none is set. Nothing in the tree writes to stderr directly. */
void fnl_log(FnlLogLevel lvl, const char *fmt, ...) FNL_PRINTF(2, 3);
void fnl_set_log_fn(FnlLogFn fn, void *ud);
/* The warnings and errors logged so far, kept for a driver inside the
 * program: text alone cannot tell a warning from a notice, and the port
 * answers with the level the sink was handed. `i` counts back from the newest
 * and returns false past what is kept -- fewer than the count, which is every
 * one ever written. */
unsigned long fnl_log_warn_count(void);
bool fnl_log_warn_line(unsigned i, FnlLogLevel *lvl, char *dst, size_t cap);

/* An invariant the code relies on and no caller input can break. Off under
 * NDEBUG, so in every optimised tree; in a Debug tree a failure is one line
 * through the log sink and then abort() -- the one exception to "nothing ends
 * the process", taken because a broken invariant is a bug in this library
 * and the sanitizers print their stack on abort. Not for input validation:
 * what a caller or a peer can get wrong is answered by the two error tiers,
 * in every build. Not callable from a signal handler. */
FNL_NORETURN void fnl_assert_fail(const char *expr, const char *file, int line,
								  const char *func);
#ifdef NDEBUG
#define FNL_ASSERT(cond) ((void)0)
#else
#define FNL_ASSERT(cond)                                                       \
	((cond) ? (void)0 : fnl_assert_fail(#cond, __FILE__, __LINE__, __func__))
#endif

/* Which of the library's threads this is: the one that called fnl_init(),
 * which pumps the window server, or the render thread. Anything else -- the
 * reaper, a caller's own -- is OTHER. Thread-local, so asking is never a
 * race; set once at the top of each thread. FNL_ASSERT_THREAD is for the
 * library's own paths: a caller on the wrong thread is answered by the
 * public entry point, in every build, and never reaches one of these. */
typedef enum { APP_THREAD_OTHER, APP_THREAD_MAIN, APP_THREAD_RENDER } AppThread;
void app_thread_set(AppThread t); /* app.c */
AppThread app_thread(void);
#define FNL_ASSERT_THREAD(t) FNL_ASSERT(app_thread() == (t))
/* The window this render thread draws for, or NULL on any other thread. A
 * host runs one render thread per window, so a renderer that must recover
 * which window it is on -- the frame recorders that reach the App through a
 * pointer a callback was handed -- finds it here rather than in the enum.
 * APP_THREAD_RENDER alone does not name a window; this does. */
App *app_render_window(void); /* app.c */
void app_render_window_set(App *a); /* app.c, by render_loop() */
/* Whether this thread may read App::renderer_state: the render thread, or
 * the main thread while there is none -- before fnl_run() starts it, which
 * is the first on_gpu_created's, and after it is joined, the last
 * on_gpu_lost's. Asked by the interop getters a caller may call from
 * anywhere; the library's own paths assert the thread instead. */
bool app_renderer_state_ours(const App *a); /* app.c */
/* Whether this thread may use the window's device: where
 * app_renderer_state_ours() says so, and on the thread of the window's
 * fnl_scene_prepare() job, which every end of the device waits for. Asked
 * by the getters whose every answer lives from on_gpu_created to
 * on_gpu_lost -- the device and the queue's submits -- and by none that reads
 * what the render thread may rewrite meanwhile: a target's layout, whose
 * format a surface rebuild rewrites before it declares the device lost, or
 * the frame's. */
bool app_device_ours(const App *a); /* prepare.c */
/* Whether a descriptor's header_version is one this library takes: the same
 * major, and a minor not above its own. Every descriptor with the field asks
 * it -- FnlInitDesc, FnlWindowDesc, FnlAudioDesc. */
bool app_header_accepted(uint32_t header); /* app.c */

/* ---- the host --------------------------------------------------------------
 * An App's host, which owns the process-wide state and the window registry.
 * A window's host is reached through app_host(), so the field's home can move
 * without touching every reader. */
Host *app_host(App *a); /* app.c */
/* The backend's state for the host -- the connection and its one pump -- as
 * the backend's own type, or NULL where the host owns nothing of its own. A
 * window's backend's code reads it through its own BackendState's host link;
 * the core reaches it only through the seam's host entries. */
struct BackendHostState *app_backend_host(App *a); /* app.c */
/* The window that installed the signal handlers, or NULL. The host's, so a
 * second window's teardown does not tear down the first's registration. */
bool app_signals_installed(const App *a); /* app.c */

/* A recovery or fallback path made to run by name, from FNL_FAULT in the
 * environment (core/fault.c has the grammar and the list of sites). Debug
 * trees only: under NDEBUG a site is the constant false and compiles away.
 * A new site is a name in fault.c's SITES and a row in DESIGN *Forcing the
 * paths that never run*. */
/* FNL_SELFTEST(name) is the same for a deliberate bug a backend or a
 * renderer commits itself, where only it can (fault.c's list): whether
 * FNL_SELFTEST names it. */
#ifdef NDEBUG
#define FNL_FAULT(name) false
#define FNL_FAULT_INIT() ((void)0)
#define FNL_SELFTEST(name) false
#else
void fault_init(void); /* fault.c */
bool fault_hit(const char *name);
/* The FNL_FAULT grammar, armed while the program runs (the MCP port's
 * `fault`); a name with '-' before it is disarmed. False where a name in it
 * is no site. Any thread. */
bool fault_arm(const char *spec);
bool fault_selftest(const char *name);
#define FNL_FAULT(name) fault_hit(name)
#define FNL_FAULT_INIT() fault_init()
#define FNL_SELFTEST(name) fault_selftest(name)
#endif

/* A variable of the environment that is there for whoever develops a program
 * and not for whoever runs it. A build without the development tools
 * (-DFNL_DEV_TOOLS=OFF, DESIGN *Building*) reads none of them, and the
 * constant folds their names out of an optimised tree; nor does a process
 * with more privilege than its caller (core/env.h), whose clock, log and
 * typed text these reach. A variable a program's user may need, or the
 * testbed sets for one of its flags, is read with getenv(). */
#if defined(FNL_NO_DEV_TOOLS)
static inline const char *dev_env(const char *name)
{
	(void)name;
	return NULL;
}
#else
const char *dev_env(const char *name); /* env.c */
#endif

/* Propagate a failure out of the current function. Early return rather than a
 * goto: almost every failure is answered by the caller tearing the whole
 * device down (see destroy_device_objects), so there is nothing half-built to
 * unwind past. A function that does own something uses `goto fail`. */
#define FNL_TRY(expr)                                                          \
	do {                                                                       \
		FnlResult fnl_try_r_ = (expr);                                         \
		if (fnl_try_r_ < 0)                                                    \
			return fnl_try_r_;                                                 \
	} while (0)

/* The presentable area the window starts with, in pixels -- everything under
 * the titlebar, not the window, which comes out taller by that titlebar. */
#define DEFAULT_AREA_W 1280
#define DEFAULT_AREA_H 720

#define MAX_FRAMES_IN_FLIGHT 2
/* App::ink's boxes at most: the window's border, its titlebar and a few
 * more before they merge. */
#define INK_BOXES 16
#define MAX_OUTPUTS 16

/* How long a wait for the server's invitation to draw may last: an occluded
 * or minimized surface stops being invited, and the render thread must not
 * park behind an invitation that is never coming. */
#define FRAME_WAIT_S 0.1 /* seconds */

/* ---- text metrics ---------------------------------------------------------
 * A closed set of sizes: an atlas is baked for each at every surface scale,
 * and tools/mkfont emits their metrics into font_metrics.h. TEXT_BODY and
 * TEXT_LARGE are the monospaced face; TEXT_UI is the proportional one. See
 * DESIGN *Text*.
 *
 * The type is the public one and the short names are its values, so nothing
 * converts between the two. */
typedef FnlTextSize TextSize;
#define TEXT_BODY FNL_TEXT_BODY
#define TEXT_LARGE FNL_TEXT_LARGE
#define TEXT_UI FNL_TEXT_UI
#define TEXT_SIZE_COUNT FNL_TEXT_SIZE_COUNT

#include "font_metrics.h"

_Static_assert(FONT_SIZE_COUNT == TEXT_SIZE_COUNT,
			   "mkfont baked a different number of text sizes than app.h has");

/* Pen step per glyph, logical points, for a monospaced size; 0 for TEXT_UI,
 * which has an advance per glyph. text_width() measures either. */
static inline int text_advance(TextSize sz)
{
	return FONT_ADV_PT[sz];
}
static inline bool text_is_mono(TextSize sz)
{
	return FONT_SIZE_MONO[sz] != 0;
}
/* Cap height, logical points: what text is centred in a box by. */
static inline int text_height(TextSize sz)
{
	return FONT_CAP_PT[sz];
}

/* ---- client-side decorations ----------------------------------------------
 * In logical points, DECO_DBLCLICK_MS apart; scale_pt() converts to physical
 * pixels. */
#define DECO_TITLEBAR_H 34
#define DECO_TITLE_X 12 /* where the title text starts */
/* The program's icon (fnl_set_icon()), square, at the bar's left end and
 * centred in its height, the title after it by DECO_ICON_GAP. 16 points, so
 * at 100% it is the 16-pixel picture a set is drawn for, pixel for pixel. */
#define DECO_ICON 16
#define DECO_ICON_X 10
#define DECO_ICON_GAP 8
/* How deep a resize edge is: a transparent margin *outside* the window
 * geometry where the backend asks for a grab ring
 * (FnlBackendVtbl::grab_ring), and the same depth hit-tested as an inner
 * margin where it does not. */
#define DECO_GRAB 6
#define DECO_BTN_W 28
#define DECO_BTN_H 20
#define DECO_BTN_GAP 6
#define DECO_BTN_MARGIN 10
#define DECO_DBLCLICK_MS 400
/* How far the pointer must travel with the button held before a press on the
 * titlebar becomes a window move rather than a click. */
#define DECO_DRAG_SLOP 4

/* The wider gap that sets fullscreen apart from minimize/maximize/close. */
#define DECO_BTN_GROUP_GAP 12

/* The whole button strip including the margin outside it: the arithmetic
 * deco_button_rects() walks, as one number. */
#define DECO_BTN_STRIP_W                                                       \
	(DECO_BTN_MARGIN + 4 * DECO_BTN_W + 2 * DECO_BTN_GAP + DECO_BTN_GROUP_GAP)

/* The smallest presentable area worth *offering*, in logical points: what
 * fnl_min_content_size_pt() reports. Advisory; the size the window refuses to
 * go below is deco_min_window()'s. */
#define CONTENT_MIN_W 700
#define CONTENT_MIN_H 480

/* ---- the hard floor -------------------------------------------------------
 * The smallest window whose button strip still shows, in logical points of
 * window geometry -- the grab ring outside it does not count. The width is
 * one point above where deco_button_rects() hides the strip (`w -
 * DECO_BTN_STRIP_W <= DECO_BTN_MARGIN`); the height is the bar. The floor
 * enforced is deco_min_window()'s, which adds the controls' run to this
 * width; see DESIGN *The size floor*. */
#define DECO_MIN_W (DECO_BTN_STRIP_W + DECO_BTN_MARGIN + 1)
#define DECO_MIN_H DECO_TITLEBAR_H

_Static_assert(DECO_MIN_W > DECO_BTN_STRIP_W + DECO_BTN_MARGIN,
			   "DECO_MIN_W is below the width where the button strip vanishes");
_Static_assert(DECO_MIN_H == DECO_TITLEBAR_H,
			   "DECO_MIN_H is not the titlebar's height -- the floor exists to "
			   "keep the bar drawable and grabbable, and nothing else");
_Static_assert(CONTENT_MIN_W >= DECO_MIN_W &&
				   CONTENT_MIN_H + DECO_TITLEBAR_H >= DECO_MIN_H,
			   "CONTENT_MIN_* is below the hard floor, so "
			   "fnl_min_content_size_pt would offer sizes the window will "
			   "not take");

/* ZONE_BUTTON_* stay contiguous and in this order: deco_button_rects() and the
 * hit test both index them as ZONE_BUTTON_MIN + i. */
typedef enum {
	ZONE_CONTENT,
	ZONE_TITLEBAR,
	ZONE_BUTTON_MIN,
	ZONE_BUTTON_MAX,
	ZONE_BUTTON_FULL,
	ZONE_BUTTON_CLOSE,
	ZONE_RESIZE,
	/* The caller's: the run it reserved with fnl_titlebar_reserve(), or a
	 * rectangle it claimed with fnl_titlebar_claim() or fnl_claim(). It
	 * exists so that a press there is not taken for a window drag, nor in
	 * the presentable area for a capture. */
	ZONE_CLIENT_ITEM,
	/* One of the library's own titlebar controls, or a row of an open
	 * drop-down's list. */
	ZONE_CONTROL,
} Zone;

/* The eight resize edges plus "none"; each backend maps them to its server's
 * vocabulary at exactly one place. The type is the public FnlEdge and the
 * short names are its values; EDGE_COUNT is what a backend sizes its table
 * by. */
typedef FnlEdge Edge;
#define EDGE_NONE FNL_EDGE_NONE
#define EDGE_T FNL_EDGE_TOP
#define EDGE_B FNL_EDGE_BOTTOM
#define EDGE_L FNL_EDGE_LEFT
#define EDGE_R FNL_EDGE_RIGHT
#define EDGE_TL FNL_EDGE_TOP_LEFT
#define EDGE_TR FNL_EDGE_TOP_RIGHT
#define EDGE_BL FNL_EDGE_BOTTOM_LEFT
#define EDGE_BR FNL_EDGE_BOTTOM_RIGHT
#define EDGE_COUNT ((Edge)(FNL_EDGE_BOTTOM_RIGHT + 1))

/* ---- the library's titlebar controls ---------------------------------------
 * Two checkboxes (vsync, the scaling pin), the frame-rate spin box and the
 * antialiasing, output, GPU and size drop-downs, in src/core/controls.c. The
 * indices are here because App carries their state. */
enum {
	CTL_CHECK_VSYNC = 0,
	CTL_CHECK_SCALE,
	CTL_CHECK_COUNT
};

/* ---- the caller's run of the titlebar -------------------------------------
 * How tall a control in the titlebar is -- the buttons' height, since a
 * caller's controls line up with them -- and how much clear space the title
 * keeps to its right before the run is refused (see deco_reserved_rect). */
#define DECO_ITEM_H DECO_BTN_H
#define DECO_TITLE_GAP 8

/* A size in pixels. */
typedef struct {
	int w, h;
} Extent;

/* How many events the queue holds before it starts reporting losses. Sized
 * against the drain rather than the input rate: the contract is one drain a
 * frame, and motion coalesces. Here because App carries the ring inline. */
#define EVENT_QUEUE_MAX 256

/* The inputs one queued event carries, for fnl_input_latency_ms(); see
 * App::ev_born. */
typedef struct {
	double sum, oldest;
	uint32_t n, stamped;
	/* A pen reading whose flags are not the last queued one's: a press, a
	 * lift or a leaving, which no other stream's position steps past. */
	bool edge;
} EvBorn;

/* An origin and a size: physical pixels in the overlay's interface, window
 * points in the titlebar claims. Prefixed because macOS's MacTypes.h, which
 * every AppKit and Metal header brings in, declares a Rect of its own. */
typedef struct {
	int x, y, w, h;
} FnlRect;

/* The status line's list of outputs. One constant because the published copy
 * and the latched one are memcpy'd into each other, each sized by its own
 * sizeof -- two numbers that drifted apart would read past the shorter. */
#define OUTPUT_NAME_MAX 160
/* The most contacts any backend follows at once. */
#define TOUCH_QUIET_MAX 16

/* The most modes and outputs the public getters and the titlebar's lists
 * read at once; FnlBackendVtbl::modes and ::outputs give at most these. */
#define OUTPUT_MODES_MAX 64
#define OUTPUTS_MAX 8

/* An image the caller made (fnl_image_create()): the library's copy of its
 * pixels and whatever the renderer has made of them. The copy is the point --
 * a device rebuilt, a move to another GPU or another renderer, uploads it
 * again from here. The render thread's throughout -- [overlay] in
 * fenestal.h -- so none of it takes a lock: `gpu` is the renderer's object,
 * NULL until it has one for the device in hand, and freed by the renderer
 * (FnlRendererVtbl::image_free). A destroyed one's block stays what it is,
 * with no `app` (image_block() in api_overlay.c). */
struct FnlImage {
	struct FnlImage *next; /* the app's list of them, or the dead's */
	App *app;
	int w, h;
	FnlImageFormat fmt;
	void *pixels; /* the library's copy, w * h * 4 bytes */
	void *gpu;    /* the renderer's object, or NULL */
	bool refused; /* said once that it would not upload */
};

/* One draw of an image: where, which part of it, and times what. The part in
 * uv with half a texel each way beside it, and the tint as the target holds a
 * colour, are what shaders/image.* take, worked out once for every renderer. */
typedef struct {
	float rect[4]; /* the rectangle: x, y, w, h -- pixels */
	float src[4];  /* the part: x, y, w, h -- uv          */
	float edge[2]; /* half a texel -- uv                  */
	float tint[4]; /* in the target's units               */
} ImageDraw;

/* The image would not upload: tried again at the next recording, since room
 * may come back, and said once, since a moving scene records every frame. */
static inline void image_refused(FnlImage *img)
{
	if (!img->refused)
		fnl_log(FNL_LOG_WARN, "the %dx%d image would not upload; it is "
							  "not drawn", img->w, img->h);
	img->refused = true;
}

/* One call a caller queued with fnl_post(), and how many are taken at once.
 * File scope rather than nested in App, where a declaration declares a type
 * and no member. */
struct AppPost {
	void (*fn)(void *ud);
	void *ud;
};
enum { APP_POST_MAX = 16 };

/* A caller's descriptor in the pump's wait (fnl_watch()): the host's, on its
 * list, and the main thread's alone -- made, changed, taken away and
 * dispatched there. The backend puts `handle` in its wait (watch_add) and a
 * turn that finds it ready ORs what it found into `ready`
 * (app_watch_ready()); fnl_pump() then spends it (app_watch_dispatch()). */
struct FnlWatch {
	Host *host;
	struct FnlWatch *next;
	intptr_t handle;
	uint32_t events; /* FnlWatchFlags asked; 0 is out of the wait  */
	uint32_t ready;  /* found by the turn, not yet dispatched       */
	FnlWatchFn fn;
	void *ud;
	/* Taken away inside a dispatch, which is walking the list: out of the
	 * backend's wait at once, freed once the walk is over. */
	bool dead;
	/* The backend's own object for it, where it has one (Cocoa's
	 * CFFileDescriptor and its run-loop source). */
	void *backend;
	void *backend_source;
};

/* fnl_set_cursor_image()'s picture as the window servers take it: each
 * pixel one native word, 0xAARRGGBB with the colour premultiplied, which is
 * wl_shm's ARGB8888 and RENDER's a8r8g8b8 alike. Made by the call, on the
 * caller's thread, so the pump converts nothing. */
typedef struct {
	int w, h, hot_x, hot_y, scale120;
	uint32_t px[];
} CursorImage;

/* fnl_set_icon()'s set, copied by the call and never written again, so
 * the pump and the render thread each hold it by a reference rather than a
 * copy of their own: App::icon_set holds one, and so do the pump's
 * App::icon and the render thread's App::bar_icon. The pictures are the
 * caller's bytes, RGBA with straight alpha, sorted by area, smallest first,
 * which is the order app_icon_fit() looks in. `gen` is the set's own,
 * never 0, and is what FnlDrawState::icon carries. */
typedef struct {
	int w, h;
	const uint8_t *rgba;
} AppIconImage;
typedef struct {
	FnlAtomicU32 refs;
	uint32_t gen;
	int count;
	AppIconImage img[FNL_ICON_IMAGES_MAX];
	uint8_t px[];
} AppIcon;

/* What the [any]-thread knobs have asked the pump to do; see App::req. */
typedef struct {
	bool fullscreen, fullscreen_val;
	bool maximized, maximized_val;
	bool minimize;
	bool release_ptr;
	bool size;
	int size_w, size_h;
	bool mode;
	FnlMode mode_val;
	bool output;
	char output_name[OUTPUT_NAME_MAX];
	bool move;
	bool resize;
	Edge resize_edge;
	bool bar;
	int bar_h, bar_min_w;
	bool cursor;
	FnlCursor cursor_val;
	bool cursor_hidden;
	bool cursor_hidden_val;
	bool cursor_image; /* App::cursor_image_pending, NULL included */
	bool text_mode;
	bool clip_get;
	bool nudge_size; /* the render thread's; app_request_size_nudge() */
	bool title;      /* App::title, which the drain copies under the lock */
	bool icon;       /* App::icon_set, which the drain takes a reference to */
	bool fit;        /* App::aspect_fit or overscan_fit, stored already */
} PendingReq;

/* How many drawn frames fnl_frame_samples() keeps unread: seventeen
 * seconds at 60 Hz, a second at 1000 frames a second -- a caller drains
 * once a frame or once a second, and either keeps up. fenestal.h states
 * the number. */
#define FRAME_RING 1024
_Static_assert(FRAME_RING == 1024,
			   "fenestal.h states this number at fnl_frame_samples()");

/* How long a presented frame the GPU timed waits in that ring for its time
 * (FnlFrameSample::gpu_ms), and holds back the frames after it: as many
 * frames drawn after it, or as long since it was latched, whichever comes
 * first. The renderers read a time when the frame's slot or image is
 * waited for again, or by the poll once its fence has passed, which is
 * two or three frames later; a frame still unread past either is handed
 * over without. GPU_LATE_MAX is how many times read in one turn the
 * render thread keeps for the next publish. fenestal.h states the two
 * holds. */
#define GPU_HOLD_FRAMES 8
#define GPU_HOLD_S 0.25
#define GPU_LATE_MAX 16
/* How many frames' word on whether their GPU time counts is kept
 * (App::gpu_uncounted): well past OVERLAY_MAX_IMAGES, the most frames a
 * renderer has in flight, each read by the time its slot or image is
 * drawn into again. */
#define GPU_UNCOUNTED 32
/* FnlFrameSample::gpu_ms while the frame waits for it; -1 is "none read". */
#define GPU_PENDING (-2.0f)

/* How many rectangles a caller may claim in one frame, fnl_claim() and
 * fnl_titlebar_claim() together. A fixed array because claims are appended
 * from on_overlay, where an allocation is a stall; a claim past it is
 * dropped with one line through the log sink. 64 because a panel of
 * options claims a row each, where a titlebar claimed a few groups. */
#define CLAIMS_MAX 64
_Static_assert(CLAIMS_MAX == 64,
			   "fenestal.h states this number at fnl_claim() and "
			   "fnl_titlebar_claim()");

/* A scene size of zero: the scene is drawn straight into the window and no
 * offscreen image exists. See DESIGN *Render scale*. */
#define SCENE_NATIVE 0

/* The window's title, with its terminator: fenestal.h states 127 bytes at
 * fnl_set_title(). */
#define TITLE_MAX 128

/* The composition kept, with its terminator: fenestal.h states 4095 bytes at
 * FnlLengthEvent. The largest string Wayland's wire carries, so nothing is
 * cut there; a sentence of kana not yet converted passes 255. */
#define COMPOSE_MAX 4096

/* Copy a title into `dst`, "Fenestal" for NULL or empty, cut at a character's
 * start rather than inside one where it is longer than TITLE_MAX - 1. */
void app_title_copy(char dst[TITLE_MAX], const char *utf8); /* app.c */
/* The program's identity to the desktop (FnlInitDesc::app_id, ::app_name),
 * kept in the host: the same copy and the same cut as the title's, with the
 * library's own name where the caller gave none. */
#define APP_IDENT_MAX 128
void app_ident_copy(char dst[APP_IDENT_MAX], const char *utf8,
					const char *fallback); /* app.c */

/* The device's name, one constant for the same reason: it is copied into a
 * per-thread snapshot. At least what any graphics API reports; each
 * renderer asserts its own figure against it. */
#define GPU_NAME_MAX 256
/* A part of a device's name a caller asks for one by (gpu_name, FNL_GPU),
 * with its terminator. */
#define GPU_WANT_MAX 64

/* One GPU the renderer can draw this window on, as fnl_gpu_count()'s list
 * and the titlebar's GPU box show it. The renderer is the one that lists it:
 * a list spans every renderer the caller has a scene for. At most
 * GPU_LIST_MAX: a fixed array, since the titlebar reads it from the hit
 * test, where an allocation is a stall. */
#define GPU_LIST_MAX 8
/* The renderers one list may span: every one a build has, which is two on
 * each system (DESIGN *One build per operating system*). */
#define GPU_SPAN_MAX 4
/* A kernel driver's name as tools/gpu_driver.c spells it, "nouveau" or
 * "nvidia", with its terminator; and a PCI address, "0000:01:00.0". */
#define GPU_DRIVER_NAME_MAX 16
#define GPU_PCI_MAX 16
typedef struct {
	char name[GPU_NAME_MAX];
	FnlGpuKind kind;
	FnlRenderer renderer;
	/* 0 for a GPU. Otherwise the entry is a move of a GPU to another
	 * kernel driver (FNL_GPU_DRIVER), drawn on after it with `renderer`,
	 * and this is its place in App::gpu_drivers plus one:
	 * src/core/drivers.c. */
	int driver_move;
	/* While moves are offered, the kernel driver an entry of the GPU that
	 * can move draws on -- the one bound, or a move's -- which the
	 * titlebar's GPU box names; "" for every other entry. Set by
	 * gpu_merge() alone, as driver_move is. */
	char driver[GPU_DRIVER_NAME_MAX];
	/* Where in the parts the entry came from: App::gpu_span's slot and
	 * its place in that renderer's own list, -1 for a move. The list is
	 * not the parts end to end once a move has swapped the GPU's rows
	 * (app_gpu_driver_entries()), so a row is mapped back by these and
	 * never by counting. Set by gpu_merge(). */
	int slot, local;
	/* Whether its frames reach the window without a copy: true for every
	 * GPU that presents to the window's own surface, false for one whose
	 * frames are drawn offscreen and copied onto the output -- KMS's copy
	 * path, which a GPU that cannot take the window's display falls to
	 * (DESIGN *Ranked by measured frame rate*). Set by the renderer that
	 * lists it. */
	bool direct;
	/* The renderer's own order among the GPUs it listed, higher first:
	 * the rank its pick takes them in (Vulkan's device_type_rank() with
	 * the pre-Turing NVK demotion, DXGI's preference, Metal's chosen
	 * device), 0 where it lists no order. A ranked tie is broken by it,
	 * and only between two entries of one renderer, whose ranks are one
	 * scale (app_rank_sort()). Set by the renderer that lists it. */
	int pick_rank;
	/* Its measured frame rate where a ranking has one (src/core/rank.c),
	 * 0 where none; set by gpu_merge(). */
	float fps;
} GpuEntry;

/* A ranked entry as src/core/rank.c keys it, "<renderer key>|<GPU>" with
 * the kernel driver after the GPU where the list names one ("vulkan|NVIDIA
 * GeForce GTX 1050 Ti on nvidia"), with its terminator; the most figures
 * a ranking keeps, every entry of a list on each of eight displays; and
 * one figure, for an entry on a display, 0 where it would not draw. */
#define RANK_ID_MAX 112
#define RANK_MAX (GPU_LIST_MAX * 8)
/* A display as figures are kept for it, the output and its mode: "HDMI-A-1
 * 3840x2160@30", with its terminator. */
#define RANK_DISPLAY_MAX (OUTPUT_NAME_MAX + 32)
typedef struct {
	char display[RANK_DISPLAY_MAX];
	char id[RANK_ID_MAX];
	double fps;
	/* Whether the entry's frames reached that display by a copy
	 * (GpuEntry::direct false when it was measured): what orders it after
	 * every direct one, as the list does, before there is a list. */
	bool copied;
} RankRow;
/* A GPU that can be moved to another kernel driver with the window open,
 * as FnlBackendVtbl::gpu_drivers lists it: its address, the driver bound
 * ("none" for none), the one it can be moved to, and whether that one's
 * module is loaded. At most GPU_DRIVERS_MAX, which is one more than any
 * machine measured has. */
#define GPU_DRIVERS_MAX 2
typedef struct {
	char pci[GPU_PCI_MAX];
	char bound[GPU_DRIVER_NAME_MAX];
	char other[GPU_DRIVER_NAME_MAX];
	bool other_loaded;
} GpuDriver;

/* src/core/drivers.c: DESIGN *Another kernel driver, with the window
 * open*. FNL_GPU_DRIVER read and acted on, from fnl_init() once the window
 * is open and before a renderer is built; the list's entries for the
 * moves, appended to the `n` GPUs of `list` by gpu_merge(), and how many,
 * the GPU's other entries given the driver they draw on; the move an
 * entry asks for, onto `renderer`, owed to the next recovery
 * (gpu_switch_owed()); the move owed taken into `g`, from renderer_swap()
 * with nothing of the renderer built, false where there is none; and that
 * move made there, true where the GPU is on the new driver -- or started
 * on a thread of its own, true where it has (DESIGN *Drawn across the
 * move*), whose end the render thread looks for each turn and then owes
 * the swap onto the moved GPU (app_gpu_driver_poll()). The thread joined
 * at the render thread's end, the move waited for to its own.
 */
void app_gpu_drivers_start(App *a);                /* drivers.c */
void app_gpu_drivers_pin(App *a, const char *why); /* app.c */
/* The list made again from the parts as they are, for what the moves
 * offered depend on and the parts do not. */
void app_gpu_list_merge(App *a); /* app.c */
/* The whole list said, every entry with its number, the moves included:
 * once the other renderers are listed, and when the ranking orders it
 * again for another display -- what a harness clicks by. */
void app_gpu_list_say(App *a); /* app.c */
int app_gpu_driver_entries(App *a, GpuEntry *list, int n,
						   int max); /* drivers.c */
void app_gpu_driver_owe(App *a, int move, const char *name,
						FnlRenderer renderer);              /* drivers.c */
bool app_gpu_driver_take(App *a, GpuDriver *g);             /* drivers.c */
bool app_gpu_driver_make(App *a, const GpuDriver *g);       /* drivers.c */
bool app_gpu_driver_start_move(App *a, const GpuDriver *g); /* drivers.c */
void app_gpu_driver_poll(App *a);                           /* drivers.c */
void app_gpu_driver_join(App *a);                           /* drivers.c */
/* After the build that follows a move: whether it draws on the GPU moved,
 * and the move undone -- the GPU back on the driver it left -- where it
 * does not or the build failed. Both nothing where no move was made. */
bool app_gpu_driver_landed(App *a); /* drivers.c */
void app_gpu_driver_undo(App *a);   /* drivers.c */
/* A landing that found no GPU of the moved one's name, the GPU on the
 * driver asked for: every later move there with that renderer would miss
 * the same way, so that one is offered no more -- the driver's other
 * renderers still are, each a userspace of its own. */
void app_gpu_driver_unseen(App *a); /* drivers.c */
/* The GPU that can move bound to `driver` before any renderer is built,
 * where a move is offered and it is on the other: what a ranked entry on
 * that driver opens on (app_rank_start()). */
void app_gpu_driver_prefer(App *a, const char *driver); /* drivers.c */
/* Whether a move is offered, and then the GPU's drivers into `g`: what a
 * ranked key naming a driver needs before this run can make it. */
bool app_gpu_driver_offered(App *a, GpuDriver *g); /* drivers.c */
/* The kernel driver a GPU's part of a key ends in -- " on nouveau",
 * " on nvidia", as app_gpu_entry_id() writes them -- or NULL. */
const char *app_gpu_driver_of(const char *name); /* drivers.c */
/* A GPU came or went -- a dock, an external GPU -- as a backend heard it
 * (on any thread): the list made again from every renderer at the render
 * loop's next quiet turn, by a rebuild on the GPU in use that lists the
 * others first (app_gpu_hotplug_poll(), from the render loop). And
 * whether a device path is of the GPU a move to another kernel driver
 * takes away and brings back, whose card comes and goes with each move,
 * which is no hotplug: the move lists again itself. Untested: no GPU
 * here can be plugged (DESIGN *Ranked by measured frame rate*). */
void app_gpu_hotplug(App *a);                                /* drivers.c */
void app_gpu_hotplug_poll(App *a);                           /* drivers.c */
bool app_gpu_driver_owns(const App *a, const char *devpath); /* drivers.c */

/* src/core/rank.c: DESIGN *Ranked by measured frame rate*. FNL_GPU_RANK
 * read and the ranking loaded, from fnl_init() before a renderer is built,
 * where an index asked for is moved to the ranked list; an entry's key
 * into `out`, under App::lock; `list`'s `n` entries ordered by the
 * ranking, measured first, and given their figures, from gpu_merge() under
 * App::lock; and on the render thread each turn, the calibration and the
 * move to the ranked entry asked for, once the list is whole. */
void app_rank_start(App *a); /* rank.c */
void app_gpu_entry_id(const App *a, const GpuEntry *e, char *out,
					  size_t size);                      /* rank.c */
void app_rank_sort(const App *a, GpuEntry *list, int n); /* rank.c */
void app_rank_tick(App *a);                              /* rank.c */
/* Whether a calibration holds the window's input -- every press, motion,
 * scroll and character dropped, a release let through so nothing stays
 * held -- on any thread; and the calibration's panel over everything the
 * frame drew, from draw_overlay() on the render thread. */
bool app_rank_holds_input(const App *a); /* rank.c */
/* Whether the GPU box offers a calibration, and one asked for there: every
 * entry on this display measured again now, and the figures of every other
 * display connected dropped, to be measured when the window is there -- a
 * monitor swapped on a cable at the mode it had keeps its key. Any
 * thread. */
bool app_rank_recalibrates(const App *a);                   /* rank.c */
void app_rank_recalibrate(App *a);                          /* rank.c */
FNL_MUST_USE FnlResult app_rank_draw(App *a, int w, int h); /* rank.c */

/* fnl_scene_prepare()'s job, on the render thread: whether one is still to
 * be taken up, after joining it where it has returned and handing what it
 * said to fnl_scene_failed() (once a turn, before the draw state is made);
 * its thread asked to stop and joined, before every on_gpu_lost; and its
 * panel, from draw_overlay(). */
bool app_prepare_poll(App *a);                                 /* prepare.c */
void app_prepare_wait(App *a);                                 /* prepare.c */
/* Around on_gpu_created, on_record and on_record_window, which alone may
 * start a job: the window marked on this thread, and the one it replaced
 * given back. */
const App *app_device_cb_enter(const App *a);                  /* prepare.c */
void app_device_cb_leave(const App *was);                      /* prepare.c */
/* Whether one of `a`'s three runs on this thread now. */
bool app_in_device_cb(const App *a);                           /* prepare.c */
/* fnl_scene_failed() without its test for the callbacks: a prepare job's
 * reason, joined at the loop's turn. Render thread. */
void app_scene_failed(App *a, const char *why);                /* app.c */
FNL_MUST_USE FnlResult app_prepare_draw(App *a, int w, int h); /* prepare.c */

/* renderer.h's, which comes later, named for the prototypes below. */
typedef struct FnlRendererVtbl FnlRendererVtbl;

/* What a renderer's pick found: `n` GPUs, the one in use `cur`, in that
 * renderer's own count, which App::gpu_list places after the GPUs of the
 * renderers before it. Under App::lock. */
void app_gpu_list_publish(App *a, const GpuEntry *list, int n,
						  int cur); /* app.c */
/* One line of a pick's inventory, `GPU n: <name> (<kind>)`, GPU `i` of
 * the renderer's own list: held, and said by app_gpu_list_publish() with
 * the number the merged list gives it, naming the renderer beside the kind
 * where the list spans more than one. */
void app_gpu_inventory(const App *a, int i, const char *name,
					   const char *kind); /* app.c */
/* A drawn frame's time on the GPU, from its first command to its last, as
 * a renderer read it back from its timestamps: folded into the mean on the
 * render thread as it is handed over (app_gpu_time()), after each frame and
 * by app_cost_poll() every turn, which asks the renderer for the times of
 * frames since finished. app_cost_publish() puts the two means where
 * fnl_frame_gpu_ms() and the draw state read them, at its own pace; see
 * src/core/app.c. And the reset that starts the GPU's mean again on a
 * device that was rebuilt. */
#define COST_UNKNOWN 0xffffffffu
/* App::scene_frozen's word for a clock that runs: a NaN's bits, which no
 * time held is. */
#define SCENE_TIME_RUNS UINT64_MAX
/* App::frame_pin's word for a frame clock that runs: the same NaN's bits. */
#define FRAME_PIN_LIVE UINT64_MAX
/* How often a sampling window at rest draws one (fnl_set_cost_sampling()),
 * and how often the figures are published while a window at rest is not
 * drawing. While frames are drawn the publishing rides the frame-rate
 * window (FPS_WINDOW in frame.c), so the three figures move together.
 * Seconds. */
#define COST_WINDOW 0.2
/* How many of the frame-rate windows the rate is read over: a second of
 * them, three. */
#define FPS_SPAN 3

/* fnl_set_transition_ms()'s default and ceiling: how long the first frames
 * after a move dissolve from the last frame before it, and, where no frame
 * could be read back, how long the veil takes to come down to black ahead
 * of the move and to lift after it. Milliseconds. Short enough not to read
 * as a delay, long enough to read as a fade; past the ceiling a figure is a
 * move that never comes. */
#define VEIL_MS 250
#define VEIL_MS_MAX 5000

/* What fnl_input_latency_ms() takes a window server's or a device's stamp
 * on an input to be (app_input_age()). An age past INPUT_AGE_MAX is a clock
 * the library does not share, and the input counts from when the pump read
 * it; one below zero by no more than INPUT_AGE_SLACK is the stamp's own
 * rounding, and reads as zero. A stamp is the input's that the backend
 * hands in next, within INPUT_STAMP_FRESH -- one handler's work, so that an
 * input with no stamp of its own never takes another's. Seconds. */
#define INPUT_AGE_MAX 1.0
#define INPUT_AGE_SLACK 0.002
#define INPUT_STAMP_FRESH 0.002
/* The GPU's time on a frame, by the renderer that timed it: the frame
 * being drawn says so with app_gpu_timed(), which returns its index
 * (FnlFrame::index), and the renderer hands that back with the time once
 * it reads it, frames later. Render thread. */
uint64_t app_gpu_timed(App *a);                            /* app.c */
void app_gpu_time(App *a, double seconds, uint64_t index); /* app.c */
void app_frame_cost(App *a);                               /* app.c */
void app_cost_poll(App *a);                                /* app.c */
void app_cost_publish(App *a, double now, bool window);    /* app.c */
void app_frame_cost_reset(App *a);                         /* app.c */

/* Where a frame's CPU time is read, by every renderer, on the render
 * thread: the CPU half of the cost (fnl_frame_cpu_ms()) is the render
 * thread's CPU time from the end of its waits to the return of the call
 * that hands the frame over, so the present's own work is in it and a
 * wait that blocks, inside the recording or the present, is not (DESIGN
 * *What a frame costs, compared*). FRAME_MARK_REC again where the frame
 * waited after its first starts the span there. The same marks feed
 * FNL_COST_PARTS. app_cpu_cost() is the figure the cost publishes and the
 * ranking samples: that mean, or the wall clock over late_cost's span
 * where the thread's CPU time is not known (App::wall_cost). */
typedef enum FrameMark {
	FRAME_MARK_REC,       /* past the frame's waits: where late_cost starts */
	FRAME_MARK_PRESENT,   /* the call that hands the frame over, entered */
	FRAME_MARK_PRESENTED, /* and returned from */
} FrameMark;
void app_frame_mark(App *a, FrameMark m); /* app.c */
double app_cpu_cost(const App *a);        /* app.c */

/* FNL_COST_PARTS=1 beside --frame-times: what a frame's two cost figures
 * are made of, a line or three after each frame line -- the render
 * thread's CPU time over the spans the line gives in wall time, the GPU's
 * span in the parts a renderer stamps, and on Linux each thread's CPU per
 * frame. Kept from docs/comparable-frame-costs.md's Phase 0 to answer why
 * an entry ranks where it does. App::parts is NULL when off, and every
 * entry then returns at once. Render thread, but for parts_open() and
 * parts_close(). parts_mark() is app_frame_mark()'s, with the thread's CPU
 * time it read (negative where not known, or not read). */
#define PARTS_GPU_MAX 8
void parts_open(App *a);                          /* parts.c */
void parts_close(App *a);                         /* parts.c */
void parts_mark(App *a, FrameMark m, double cpu); /* parts.c */
/* One GPU sample cut into `n` parts, the first the whole span; `names` is
 * static and the renderer's, and a new one starts the sums again. */
void parts_gpu(App *a, const char *const *names, const double *seconds,
			   int n);  /* parts.c */
void parts_log(App *a); /* parts.c */
/* One period sample, its five parts (held, display, device, present, cost),
 * and whether the estimator took it: what the frame line's `period` is made
 * of, and every part of it (DISPLAY_AHEAD's server wait included). */
void parts_period(App *a, const double s[5], bool taken); /* parts.c */
void parts_reset(App *a);                                 /* parts.c */

/* The other renderers' GPUs, listed once and placed in App::gpu_list: the
 * listing, and the thread the render thread starts it on after the first
 * frame. */
void app_gpu_list_others(App *a); /* app.c */
void app_gpu_list_start(App *a);  /* app.c */
/* "discrete", "software", "hardware" for an unknown kind: the word the
 * inventory and the titlebar's list give a kind. And a renderer's name,
 * "Vulkan", and key, "vulkan", from the build's tables. */
const char *app_gpu_kind_word(FnlGpuKind k);  /* app.c */
const char *app_renderer_name(FnlRenderer r); /* app.c */
const char *app_renderer_key(FnlRenderer r);  /* app.c */
/* Where App::gpu_list's entry `i` comes from: the renderer (gpu_span's)
 * and its own 0-based index there; false past the end. Takes App::lock. */
bool app_gpu_entry_of(App *a, int i, const FnlRendererVtbl **r,
					  int *local); /* app.c */
/* `name` cut short enough for a title, as fnl_gpu_short_name() cuts the
 * name of the one in use: into `out`, or `name` itself where nothing would
 * be left. */
const char *app_gpu_short(char *out, size_t size, const char *name); /* app.c */
/* Whether `part` is somewhere in `name`, ASCII letter case aside: how every
 * renderer's pick reads FnlInitDesc::gpu_name and FNL_GPU, and how a move
 * to another kernel driver finds the GPU moved by the name it keeps. The
 * drivers spell the names, and nobody types "Intel(R)": a name matches
 * with the vendors' marks in it or left out. */
bool app_name_has(const char *name, const char *part); /* app.c */

/* Where the veil is (App::veil_phase, veil_step() in frame.c): the last frame
 * before a move the library makes is read back, stands through the rebuild and
 * dissolves over the first frames after it; where none could be read back
 * (App::veil_black) the window fades to black, stands so and lifts. The black
 * below is that fallback's. DESIGN *The veil*. */
typedef enum {
	VEIL_NONE,  /* nothing drawn */
	VEIL_SNAP,  /* the next frame drawn reads itself back */
	VEIL_OUT,   /* coming down to black ahead of a move */
	VEIL_HELD,  /* black; the move is made once a frame of it is shown */
	VEIL_ARMED, /* black on the rebuilt device until its first present */
	VEIL_IN,    /* lifting after it */
} VeilPhase;

/* Everything the command-buffer recording depends on: the render thread
 * re-records only when this changes (see src/core/frame.c).
 *
 * Three kinds of thing belong here: what the library draws (the titlebar's
 * own inputs), what it knows and draws (the outputs, the reticle, the metrics
 * panel's figures), and what the frame is drawn from (the scene's size and
 * antialiasing, its time, the veil). Everything a caller *can* observe is
 * covered by `user_gen`, which fnl_invalidate() bumps.
 *
 * Prefixed because <windows.h> declares DrawState. */
typedef struct {
	bool is_fullscreen;
	bool is_active;        /* the window has the keyboard focus */
	bool is_maximized;     /* picks the restore icon over the maximize one */
	bool pointer_captured; /* locked; the caller draws its own cursor */
	/* Whether the caller paints the bar this frame. Latched beside bar_h:
	 * fnl_titlebar_custom() changes both, and the pair has to cross to the
	 * render thread together. */
	bool custom_bar;
	/* The reticle, in *pixels of the presentable area* -- App::cur_px's unit,
	 * not logical points. Here only so that a moved reticle re-records. */
	int cursor_x, cursor_y;
	/* The outputs the surface is on, the one being followed first. */
	char output[OUTPUT_NAME_MAX];
	/* The title the bar shows, latched so the render thread draws its own
	 * copy and fnl_set_title() re-records the bar. */
	char title[TITLE_MAX];
	/* The program's icon the bar draws: AppIcon::gen of App::bar_icon, or 0
	 * for none, so a new set re-records the bar. */
	uint32_t icon;
	Zone hovered_button; /* ZONE_BUTTON_*, or ZONE_CONTENT for none */
	/* The titlebar band this frame is laid out against, in logical points, or
	 * 0 in fullscreen. Latched with the size. */
	int bar_h;
	int out_w_pt, out_h_pt; /* the output, in logical points */
	/* The output's refresh in millihertz: a change of it alone is an
	 * FNL_EVENT_OUTPUT, and re-records a bar whose spin box names it. */
	unsigned out_mhz;
	/* What fnl_fps() reports. It must stay here: a caller can compare the
	 * reading against the one it drew only inside on_overlay, which runs only
	 * when the frame is already being re-recorded. Moves with the window's
	 * frames, and at rest only while fnl_set_cost_sampling() is on, in the
	 * same turn as the two below, so the three cost one re-record. */
	int fps;
	/* What fnl_frame_gpu_ms() and fnl_frame_cpu_ms() report, in
	 * microseconds, for fps's reason. Published once with each frame-rate
	 * window (FPS_WINDOW) while frames are drawn, and once more when the
	 * window comes to rest
	 * (app_cost_publish()), so they cost no more re-records than fps. */
	uint32_t cost_gpu_us, cost_cpu_us;
	/* What one frame costs the render thread in all, in microseconds: its
	 * CPU time over a window, outside the frame's own span too, by the
	 * presents in it (App::turn_cost). The metrics panel's rate the thread
	 * allows is made from it; COST_UNKNOWN where the thread's CPU time is
	 * not known. Published with the two above. */
	uint32_t cost_turn_us;
	/* What fnl_input_latency_ms() reports, in microseconds, for fps's
	 * reason, and published with the two above (events_latency_publish()). */
	uint32_t input_lat_us;
	/* The metrics panel shown (fnl_set_metrics_panel()), and the process's
	 * figures it shows, as App::met_* has them: CPU in tenths of a percent
	 * of the machine's cores, the two memories in MiB, the GPU's time its
	 * frames took in tenths of a percent, and the threads the process
	 * runs of its own, each METRICS_UNKNOWN where the system will not
	 * say. Moved at most once a METRICS_WINDOW, and only while the panel
	 * is shown, so they cost no more re-records than fps. */
	bool metrics;
	uint32_t met_cpu_pm, met_ram_mib, met_vram_mib, met_gpu_pm, met_threads;
	/* The scene's own resolution in pixels, or SCENE_NATIVE. Here because
	 * the letterbox rectangle and the fetch that fills it are recorded, not
	 * pushed. */
	int scene_w, scene_h;
	/* The antialiasing mode in force (App::want_aa): the one asked for, as
	 * far as the device drawing can take it -- unlike the pair above, not
	 * read back from what was built. */
	FnlAntialias aa;
	/* Seconds into the scene's animation, or 0 while motion is off. Being in
	 * here is what re-records a moving scene. */
	float scene_time;
	/* This frame's subpixel offset in pixels of the scene
	 * (FNL_AA_TAAU; see FnlFrame::jitter_x). Advanced only while the scene
	 * moves, which is the gate scene_time has and for the same reason: a
	 * jitter that moved on a still frame would be a draw state that always
	 * differs, and a window that never rests. */
	float jitter_x, jitter_y;
	/* The scene's motion since the frame before it, in pixels of the scene
	 * (fnl_set_scene_motion_px()), which FNL_AA_TAAU's resolve reprojects the
	 * history by. Zero unless that mode is in force, as the jitter is and for
	 * the same reason: a vector the resolve does not read would still be a
	 * draw state that differs, and a caller that moves its scene under
	 * another mode would have a window that never rests. */
	float motion_x, motion_y;
	/* The veil over a move to another GPU, renderer or kernel driver: 0
	 * for none, 1 for black, in steps of 1/255 so that each step of a fade
	 * is one re-record and a veil that stands is none (veil_step() in
	 * frame.c, drawn by draw_veil() in draw.c). */
	float veil;
	/* Bumped by fnl_invalidate(): everything on_record and on_overlay draw
	 * from that the library cannot see. */
	uint32_t user_gen;
	/* A job of fnl_scene_prepare()'s still to be taken up (App::prep_up):
	 * no scene, the panel in its place. Here so that the frame the job
	 * ends before is re-recorded, with the scene, however still it is. */
	bool preparing;
} FnlDrawState;

/* Compared field by field rather than with memcmp: the struct has padding
 * bytes that are never written. A field left out of fnl_draw_state_eq() is an
 * overlay that stops refreshing when that field alone changes, so the size is
 * pinned and adding a field fails the build here. Update the comparison,
 * then the number. */
_Static_assert(sizeof(FnlDrawState) == 416,
			   "FnlDrawState changed -- keep "
			   "fnl_draw_state_eq() in step, then update this size");

static inline bool fnl_draw_state_eq(const FnlDrawState *x,
									 const FnlDrawState *y)
{
	return x->is_fullscreen == y->is_fullscreen &&
		   x->is_active == y->is_active && x->is_maximized == y->is_maximized &&
		   x->pointer_captured == y->pointer_captured &&
		   x->custom_bar == y->custom_bar && x->cursor_x == y->cursor_x &&
		   x->cursor_y == y->cursor_y && !strcmp(x->output, y->output) &&
		   !strcmp(x->title, y->title) &&
		   x->icon == y->icon &&
		   x->hovered_button == y->hovered_button && x->bar_h == y->bar_h &&
		   x->out_w_pt == y->out_w_pt && x->out_h_pt == y->out_h_pt &&
		   x->out_mhz == y->out_mhz &&
		   x->fps == y->fps && x->cost_gpu_us == y->cost_gpu_us &&
		   x->cost_cpu_us == y->cost_cpu_us &&
		   x->cost_turn_us == y->cost_turn_us &&
		   x->input_lat_us == y->input_lat_us && x->metrics == y->metrics &&
		   x->met_cpu_pm == y->met_cpu_pm && x->met_ram_mib == y->met_ram_mib &&
		   x->met_vram_mib == y->met_vram_mib &&
		   x->met_gpu_pm == y->met_gpu_pm &&
		   x->met_threads == y->met_threads && x->scene_w == y->scene_w &&
		   x->scene_h == y->scene_h && x->aa == y->aa &&
		   x->scene_time == y->scene_time && x->veil == y->veil &&
		   x->jitter_x == y->jitter_x && x->jitter_y == y->jitter_y &&
		   x->motion_x == y->motion_x && x->motion_y == y->motion_y &&
		   x->user_gen == y->user_gen && x->preparing == y->preparing;
}

/* How much of the frame before a temporal accumulation (FNL_AA_TAAU) keeps:
 * high enough to gather eight subpixel samples within a few frames, low enough
 * that the shader's neighbourhood clip has the last word on anything that
 * moved. */
#define TAAU_HISTORY 0.85f

/* The most frames a second a window draws with vsync off, until FNL_MAX_FPS
 * or the titlebar's spin box names another figure (0: none). With vsync on
 * the display paces the loop. */
#define FRAME_CAP_HZ 360.0

/* How far a history sample may be from this frame in eye depth, either way
 * and relative to it, before FNL_AA_TAAU takes it for something else's -- an
 * outline between the two -- and holds it to what this frame shows
 * (TaauPush::jitter.w). Zero where the renderer has no depth to compare. */
#define TAAU_DEPTH_REJECT 0.02f

/* FNL_AA_TAAU's `Push` block (shaders/taau.frag): the subpixel offset this
 * frame's scene was rasterised at, in the scene image's pixels, the weight the
 * history is mixed in at, the depth comparison's threshold, and one scene
 * texel in normalised units. Here rather than in a
 * renderer's header because every one draws it, and each binds the same bytes:
 * std430 push constants on Vulkan, a cbuffer on
 * Direct3D 12 and `constant Push&` on Metal. Two vec4s so every one of those
 * puts the same field at the same offset, which the asserts pin. */
typedef struct {
	float jitter[4]; /* xy: offset in scene pixels, z: history weight, w:
					  * TAAU_DEPTH_REJECT, or 0 with no depth */
	float texel[4];  /* xy: 1 / the scene's extent, zw: its motion in pixels */
} TaauPush;

_Static_assert(sizeof(TaauPush) == 32, "TaauPush must match taau.frag");
_Static_assert(offsetof(TaauPush, texel) == 16, "TaauPush layout drifted");

/* The supersample resolve's `Push` block (shaders/ssaa.frag): the
 * destination's extent in pixels, which is what tells the shader the ratio
 * between the image it reads and the one it writes. One vec4, at offset 0
 * on every renderer (DESIGN *Supersampling*). */
typedef struct {
	float dst[4]; /* xy: the destination's extent */
} SsaaPush;

_Static_assert(sizeof(SsaaPush) == 16, "SsaaPush must match ssaa.frag");

/* What fnl_set_supersample() holds its percent to: 100 is off, and 400 the
 * most any scene is enlarged each way, the shader's tap bound. A grid past
 * the device's largest image is refused by the renderer at its size (DESIGN
 * *Supersampling*). */
#define FNL_SS_PCT_MIN 100
#define FNL_SS_PCT_MAX 400

/* Whether a temporal accumulation may mix its history in this frame: the
 * frame slot's history has been written, and this frame's scene is the scene
 * that history holds. The present before this one wrote it in the ordinary
 * case, and nothing has moved since in the other -- a still window redrawing
 * for the figures, where starting the accumulation over would throw away the
 * image it had converged on. Renderers hold the two numbers; the rule is one
 * function, in frame.c, so it reads the same on all three. */
bool app_taau_follows(const App *a, uint64_t last, bool written);
/* The resolve's push block, the same on all three: `prev` is the rule's
 * answer, and `depth` whether the scene's depth can be read. */
TaauPush app_taau_push(App *a, const FnlDrawState *ds, bool prev, bool depth);
/* What a renderer keeps of the frame that wrote the history, for `last`: one
 * more at the next present, and further on where the window went unseen
 * between. */
uint64_t app_frame_seq(const App *a);

/* The metrics panel (fnl_set_metrics_panel()). The process's figures -- CPU,
 * resident memory, GPU memory, the GPU's share -- sampled on the render thread
 * while the panel is shown, at most once a METRICS_WINDOW, into App::met_*,
 * which the draw state latches: after the present where the window draws, and
 * before the draw state only at rest, where no hold is run (the render loop in
 * frame.c); and the panel itself, from draw_overlay() after the caller's
 * drawing, from the draw state's figures. */
#define METRICS_WINDOW 0.5          /* seconds between process samples */
#define METRICS_UNKNOWN 0xffffffffu /* a figure the system will not say */
void app_metrics_sample(App *a, double now); /* metrics.c */
void app_process_sample(App *a, double now, uint32_t *cpu_pm,
						uint32_t *ram_mib); /* metrics.c */
FNL_MUST_USE FnlResult app_metrics_draw(App *a, const FnlDrawState *ds, int w,
										int h); /* metrics.c */

/* The antialiasing mode the caller asked for, worked out again for the
 * device just built: from each on_gpu_created's site, ahead of the
 * callback, so the caller reads the mode the new device can draw. Any
 * thread. */
void app_aa_settle(App *a); /* api_state.c */
/* [render] The renderer's answer for the mode this frame draws (last_draw.aa):
 * the mode it could not build its images for at this size, FNL_AA_NONE for
 * none. From each renderer's scene_ensure_aa(), and from its frame where there
 * is no scene target at all, which draws no mode. */
void app_aa_refused(App *a, FnlAntialias refused); /* api_state.c */
/* [render] The frame's mode or scene size changed: the renderer has not
 * answered for it yet. The last answer stands for app_aa_in_force(). */
void app_aa_unanswered(App *a);
/* [render] Whether the renderer has answered for `aa` since it last changed. */
bool app_aa_answered(const App *a, FnlAntialias aa);
/* `aa` as it is drawn: FNL_AA_NONE where it is the mode refused. [any] */
FnlAntialias app_aa_in_force(const App *a, FnlAntialias aa);

/* fnl_key_down()'s set: one bit per FnlKey, in words because the atomics shim
 * has no wider type. Sized past the enum, so appending a key is not also an
 * edit here until the assert says so. */
#define KEY_HELD_WORDS 4
_Static_assert(FNL_KEY_MUTE < 32 * KEY_HELD_WORDS,
			   "FnlKey has outgrown the held set -- raise KEY_HELD_WORDS");
/* The entries of a table by FnlKey, sized as the held set is. */
#define KEY_LABELS (32 * KEY_HELD_WORDS)

/* ---- the overlay's three primitives ---------------------------------------
 * Solid rectangles, antialiased strokes and glyphs. Each is one instance in a
 * per-image vertex buffer, and each *kind* is one draw for the whole frame --
 * legal because every filled rectangle is a *background*; see DESIGN
 * *Recording*.
 *
 * Each struct must match the `layout(location=...) in` block of its vertex
 * shader; the asserts pin every offset padding could move. */

/* One solid rectangle. Written, not blended. */
typedef struct {
	float rect[4];  /* x, y, w, h -- physical pixels                     */
	float color[4]; /* straight RGBA, already converted for the surface  */
} RectInstance;

_Static_assert(sizeof(RectInstance) == 32, "RectInstance must match rect.vert");
_Static_assert(offsetof(RectInstance, color) == 16,
			   "RectInstance layout drifted");

/* One stroke: a capsule from p0 to p1, or two meeting at p1 and ending at p2.
 * The fragment shader takes the nearer of the two (see shaders/shape.frag).
 * The kind picks what p0..p1 mean beyond the stroke: a filled box, a rounded
 * box, or a gradient -- one primitive each, all in the one stream. A disc is
 * the rounded box at a corner radius of half its side. */
typedef struct {
	float p0[2], p1[2]; /* spine, physical pixels                          */
	float p2[2];        /* second arm's end; == p1 for a plain line        */
	float half_w;       /* half the stroke width, or the corner radius      */
	float feather;      /* coverage ramp half-width, pixels                */
	float color[4];
	float color2[4]; /* the gradient's second colour, or color's copy     */
	/* The kind is one float the shader reads through a vec4 (shape.vert binds
	 * it that way, so the run below is what keeps that fetch inside the
	 * instance and not past its end). Never read: the padding is the stride. */
	float shape_kind; /* ShapeKind                                        */
	float pad[3];
} ShapeInstance;

/* What ShapeInstance::shape_kind says an instance is. Appended to, never
 * renumbered: the shader reads the number and a compiled caller holds it. */
typedef enum {
	SHAPE_STROKE   = 0, /* the capsule, elbow and box the titlebar is made of */
	SHAPE_FILL     = 1, /* a filled box, blended (fnl_overlay_rect_blend)    */
	SHAPE_ROUND    = 2, /* a filled box with rounded corners, or a disc      */
	SHAPE_GRADIENT = 3  /* a two-colour linear gradient                      */
} ShapeKind;

/* 80, not 68: the kind is bound as a vec4 (four floats from its offset), so
 * the last instance would otherwise be fetched twelve bytes past the arena. */
_Static_assert(sizeof(ShapeInstance) == 80,
			   "ShapeInstance must match shape.vert");
_Static_assert(offsetof(ShapeInstance, p2) == 16,
			   "ShapeInstance layout drifted");
_Static_assert(offsetof(ShapeInstance, color) == 32,
			   "ShapeInstance layout drifted");
_Static_assert(offsetof(ShapeInstance, color2) == 48,
			   "ShapeInstance layout drifted");
_Static_assert(offsetof(ShapeInstance, shape_kind) == 64,
			   "ShapeInstance layout drifted");

/* How far past its points an instance draws, in pixels: shape.vert's `pad`,
 * which the two must agree on. A stroke reaches its half-width; a filled
 * box's radius is its corners', inside the box, and a gradient's half_w is an
 * angle. All but the gradient, whose box is the whole of it, fall off over
 * the feather and are given a pixel more. */
static inline float shape_reach(float kind, float half_w, float feather)
{
	if (kind == (float)SHAPE_GRADIENT)
		return 0.0f;
	return (kind == (float)SHAPE_STROKE ? half_w : 0.0f) + feather + 1.0f;
}

typedef struct {
	float rect[4];  /* x, y, w, h -- physical pixels                     */
	float uv[4];    /* u0, v0, u1, v1 -- normalised atlas coordinates    */
	float color[4]; /* straight RGBA, already converted for the surface  */
} GlyphInstance;

_Static_assert(sizeof(GlyphInstance) == 48,
			   "GlyphInstance must match text.vert");
_Static_assert(offsetof(GlyphInstance, uv) == 16,
			   "GlyphInstance layout drifted");
_Static_assert(offsetof(GlyphInstance, color) == 32,
			   "GlyphInstance layout drifted");

/* Swapchain images the instance buffers, and every per-image array of the
 * swapchain, are sized for. Each image records its own command buffer and so
 * needs its own instance data. The buffers are device-scoped, not
 * swapchain-scoped: a rebuild keeps the old command buffers alive until they
 * are provably idle.
 *
 * create_swapchain() refuses an image count above this rather than letting the
 * index wrap, which would put two frames in flight on one buffer. */
#define OVERLAY_MAX_IMAGES 8
_Static_assert(GPU_UNCOUNTED > 2 * OVERLAY_MAX_IMAGES,
			   "a GPU time is read within the frames in flight, and its "
			   "frame's word in App::gpu_uncounted must outlast them");

/* Ceilings per frame. An append past one draws nothing and reports nothing,
 * so they are sized for a caller: the library's own bar spends about 800
 * glyphs, thirty rectangles and twenty strokes. Rectangles get the room they
 * do because a caller spends one per panel, row and cell. The eight images
 * come to 2.1 MiB of host-visible memory, in two allocations. */
#define TEXT_MAX_GLYPHS 4096
#define OVERLAY_MAX_RECTS 1024
#define OVERLAY_MAX_SHAPES 512

/* The two non-text streams share one allocation per image: rectangles from
 * offset 0, strokes from OVERLAY_SHAPE_OFF. src/core/overlay.c appends and
 * the renderer draws, so both read the offset here. */
#define OVERLAY_SHAPE_OFF ((size_t)OVERLAY_MAX_RECTS * sizeof(RectInstance))
#define OVERLAY_ARENA_BYTES                                                    \
	(OVERLAY_SHAPE_OFF + (size_t)OVERLAY_MAX_SHAPES * sizeof(ShapeInstance))
#define TEXT_ARENA_BYTES ((size_t)TEXT_MAX_GLYPHS * sizeof(GlyphInstance))
/* The strokes are cast in place out of the mapped arena, so their offset has
 * to keep a ShapeInstance aligned; the mapping itself is (Vulkan's
 * minMemoryMapAlignment is at least 64). */
_Static_assert(OVERLAY_SHAPE_OFF % FNL_ALIGNOF(ShapeInstance) == 0,
			   "the stroke run must start ShapeInstance-aligned");

/* How far from the origin a logical-point figure a caller chose may be. Not a
 * limit on what may be drawn, but the bound that keeps scale_pt()'s
 * multiplication from wrapping: 2^19 points times the largest scale fits an
 * int. Every figure a caller hands over in points takes it through
 * clamp_pt(), and src/core/overlay.c bounds how far the text pen may walk,
 * which no clamp on a coordinate reaches. */
#define OVERLAY_COORD_MAX (1 << 19)

/* ---- the scale, bounded ----------------------------------------------------
 * The range a surface scale may take, in 120ths, wherever one arrives from
 * outside: FNL_SCALE120 in the environment, Xft.dpi on X11, the
 * compositor's preference on Wayland, the window's DPI on Win32, the
 * backing scale on the Mac. Every writer takes this bound.
 *
 * The ceiling is --scale's own 8.0 (DESIGN *Scale*). The floor is 60 rather
 * than 120 because the library itself may arrive there:
 * clamp_device_scale120() cuts a scale to fit the device's largest buffer. */
#define SCALE120_MIN 60
#define SCALE120_MAX 960

/* ---- the titlebar's palette ------------------------------------------------
 * Authored in sRGB and converted once into App::pal when the surface format
 * is known: an _SRGB swapchain encodes on write, so the values are linearised
 * first, and UNORM takes them as-is. Only what the library paints; a
 * caller's colours are converted per call by api_overlay.c. */
typedef enum {
	COL_BAR_ON, /* titlebar, focused / unfocused                    */
	COL_BAR_OFF,
	COL_LINE_ON, /* window outline and button hover                  */
	COL_LINE_OFF,
	COL_ICON_ON, /* button icons, focused / unfocused                */
	COL_ICON_OFF,
	COL_CLOSE,      /* hover behind the close button                    */
	COL_CTL_BOX,    /* a control's own background                       */
	COL_CTL_DIM,    /* a control that cannot act, or an unfocused bar   */
	COL_CTL_LIVE,   /* a tick, and the row already picked               */
	COL_CTL_HILITE, /* the list row under the pointer                   */
	COL_MET_HEAD,   /* the metrics panel's headings                     */
	COL_MET_SLOW,   /* the slower half of a frame's cost                */
	COL_MET_RATE,   /* the rate the slower half allows                  */
	COL_COUNT
} OverlayColor;

/* One baked glyph's place and offset, all integers, so that the quad lands on
 * the whole pixels FreeType computed the coverage for.
 *
 * Two units: the atlas is three texels wide per pixel, so `x` indexes texels,
 * `w` counts pixels, and the cell occupies 3*w texels starting at x.
 * Everything else is pixels or rows. */
typedef struct {
	int16_t x, y;      /* cell origin: x in TEXELS, y in rows          */
	int16_t w, h;      /* cell size:   w in PIXELS, h in rows          */
	int16_t left, top; /* from the pen on the baseline, y down, pixels */
	int16_t adv;       /* pen step to the next glyph, PIXELS           */
} GlyphCell;

/* The layout is a contract between three programs: tools/mkfont writes the
 * blob as seven int16 in this order, tools/verifyfont reads it back through
 * its own copy of this declaration, and text_load_cells() decodes the bytes
 * into an array of these. The order is pinned as well as the size. */
_Static_assert(sizeof(GlyphCell) == 14, "the blob is 7 int16 per cell");
_Static_assert(offsetof(GlyphCell, x) == 0 && offsetof(GlyphCell, y) == 2 &&
				   offsetof(GlyphCell, w) == 4 && offsetof(GlyphCell, h) == 6 &&
				   offsetof(GlyphCell, left) == 8 &&
				   offsetof(GlyphCell, top) == 10 &&
				   offsetof(GlyphCell, adv) == 12,
			   "GlyphCell's field order is the baked blob's -- move one and "
			   "tools/mkfont's emitter and tools/verifyfont's copy move too");

/* The two seams. After FnlDrawState, which the renderer table names; before
 * App, which holds a pointer to each. */
#include "core/backend.h"
#include "core/renderer.h"
/* The pixel scene's, which the renderers' entries for it read. */
#include "core/pixels.h"

/* ---- the host and the window ----------------------------------------------
 *
 * What a program has rather than what a window has. The connection to the
 * window server and its one pump, the signal dispositions, the log level and
 * the GPU ranking are the program's: there is one of each a process, and every
 * window on the host shares them. A window is an App; the host is the Host its
 * App::host points at. See DESIGN *A second window*.
 *
 * A host owns its windows. The first is made by fnl_init() and the rest by
 * fnl_window_create(); the host outlives each of them and goes when the last
 * one does. The seam is split: host_open() makes the connection and the pump
 * and puts them in Host::backend_host, window_open() makes a window on that
 * connection and puts what the window owns in App::backend_state. The backend's
 * state is thus the window's, and the connection's its host's. */
struct Host {
	/* The program's identity as the desktop is told it: FnlInitDesc::app_id
	 * and ::app_name, or "fenestal" and "Fenestal". Set by fnl_init() and
	 * never written again, so every window and every renderer's device reads
	 * them without a lock. `app_id_given` is whether the caller named one, for
	 * the backend that has nothing to say unless it did (Win32). */
	char app_id[APP_IDENT_MAX];
	char app_name[APP_IDENT_MAX];
	bool app_id_given;
	/* FnlInitDesc::mcp_socket, for every window's port; a word longer than
	 * this is longer than any socket path, and mcp_open() says so. Set by
	 * fnl_init() and never written again. */
	char mcp_socket[512];
	bool mcp_socket_given;

	/* The backend the host's windows are on. Set once, by
	 * backend_choose_and_open(); a window reads it through BACKEND(). */
	const FnlBackendVtbl *backend;

	/* The backend's own state for the host: the connection, its one pump and
	 * what the connection owns -- on X11 the pump alone, each window having
	 * a connection of its own. Allocated by backend->host_open() and freed
	 * by host_close(); a window's BackendState points back at it through its
	 * host, and reaches the connection through Host::backend_host. NULL for a
	 * backend that owns nothing process-wide. */
	struct BackendHostState *backend_host;

	/* The caller's descriptors in the pump's wait (fnl_watch()), newest
	 * first. Main thread alone. `watch_walking` is a dispatch under way,
	 * during which a watch taken away is marked dead rather than freed, and
	 * `watch_dead` says one was. */
	struct FnlWatch *watches;
	bool watch_walking;
	bool watch_dead;

	/* The calls fnl_post_main() queued, for the main thread at the end of a
	 * pump turn (app_post_main_drain()): any thread pushes under
	 * `post_lock`, the main thread takes the lot and runs it outside it,
	 * since a call may post again. The lock is the host's own, not a
	 * window's App::lock: the host outlives every window but its last. */
	FnlMutex post_lock;
	struct AppPost main_post[APP_POST_MAX];
	int main_post_n;

	/* What each key prints under the layout in force, by FnlKey: a code
	 * point, 0 for nothing (host_key_labels()). The host's, as the keyboard
	 * is. The main thread writes, fnl_key_label() reads on any. */
	FnlAtomicU32 key_label[KEY_LABELS];

	/* The gamepads and joysticks (src/pad/), NULL unless
	 * FnlInitDesc::pads asked for them: the program's, opened with the
	 * first window and closed with the last. Written on the main thread
	 * alone, before any window could hand a caller's thread the app. */
	struct Pads *pads;

	/* Whether the process's terminating signals are installed for this host.
	 * Installed once, for the window that asked at its creation; the handler
	 * closes that window. A second window does not install them again --
	 * which is the row DESIGN's table names, and the reason this is here
	 * rather than in the window. */
	bool installed_signals;

	/* A terminating signal asked the whole program to stop. The handler
	 * cannot walk the window list, which the main thread may be changing, so
	 * it sets this and wakes the pump; fnl_pump() then asks every window to
	 * close, since a signal meant for the process ends it and not one of its
	 * windows (a second window would otherwise keep the run alive). */
	FnlAtomicBool quit;

	/* Whether fnl_start() has begun a run on this host and fnl_stop() not yet
	 * ended it. The run is the host's, not a window's: fnl_pump() is refused
	 * outside it and answers FNL_SKIPPED from within it once every window has
	 * closed, so a caller's loop that pumped the window ending does not need
	 * fnl_stop() before it stops. Written and read on the main thread alone
	 * (the three calls are [main]), as App::in_run is for the window. */
	bool running;
	/* A main-thread callback is running: the outermost on_gpu_created or
	 * on_gpu_lost, which run on this thread rather than a render thread.
	 * fnl_start(), fnl_pump(), fnl_stop() and fnl_window_create() are [main]
	 * too, so the thread test does not refuse them from inside one -- this
	 * does, as the header says they may not be called from a callback.
	 * Main-thread alone. */
	bool in_callback;

	/* The windows on this host, in the order they were made. A host with no
	 * windows left goes. The count is atomic because every window's render
	 * thread reads it, to know whether the device it draws on is shared
	 * (frame.c's gpu_switch_owed(), surface_kms.c's display path); only the
	 * main thread writes it. */
	struct FnlApp *windows;
	struct FnlApp *windows_tail;
	FnlAtomicU32 window_count;
	/* A window fnl_window_create() is opening, before it joins the list:
	 * the link is the last of its build, and the GPU move guard
	 * (frame.c's gpu_switch_owed()) asks this as well as the count -- a move
	 * spent then would rebuild the device under the window being built.
	 * Main thread writes, every render thread reads. */
	FnlAtomicU32 opening;
	/* A move to another GPU is landing: decided by the render thread
	 * (gpu_switch_owed()) and not yet published or reverted, by
	 * renderer_swap() -- or renderer_owed_retry() after one that failed both
	 * ways -- or, where the renderer stays, device_recover(). A
	 * window created in the interval would read the renderer or the device
	 * the host is leaving, so fnl_window_create() is refused until
	 * it clears -- which the move's FNL_EVENT_GPU says where it landed, and
	 * nothing does where it was gone back from. */
	FnlAtomicU32 renderer_moving;
	/* The colour asked for last, an FnlColorSpace: FnlInitDesc::want_color,
	 * then fnl_request_color()'s, by any thread. Every window's, one device
	 * presenting them all; App::want_color is what a window was built for.
	 * `color_asked` is the last the pump woke every window for, the main
	 * thread's; and whether a request refused for FNL_COLOR was said. */
	FnlAtomicU32 want_color;
	uint32_t color_asked;
	FnlAtomicBool color_refused_said;

	/* ---- the one renderer -------------------------------------------
	 * A program has one graphics API, so the first window chooses the
	 * renderer and every window after it is built on that one (DESIGN *A
	 * second window*: "the renderer and its list are the host's"). It is
	 * null until the first window's renderer_choose_and_build() settles on
	 * one; a second window's build reads it rather than choosing again.
	 * And it follows the windows: a move to a GPU of another renderer
	 * publishes the one moved to (renderer_swap()), so a window created
	 * after the move is built on that one and not on the one the host
	 * left. Atomic because the move is the render thread's and the create
	 * the main thread's; loaded, never held. */
	FnlAtomicPtr renderer;
	/* The renderers the first window had a scene for (renderer_scenes() of
	 * its FnlInitDesc), the set its GPU list spans. A second window's scene
	 * is drawn on the host's renderer, so it inherits the set rather than
	 * naming one; FnlWindowDesc leaves the renderer to the host. */
	uint32_t renderer_scenes;
	/* The renderer FNL_RENDERER or FnlInitDesc::renderer named, for every
	 * window: a scene that fails on a named one has no other to go to
	 * (renderer_scene_next()). FNL_RENDERER_DEFAULT where none was. Set as
	 * the first window chooses, before any render thread. */
	FnlRenderer renderer_named;
	/* Whether the listed GPUs span more than one renderer (renderer_spans),
	 * as renderer_choose_and_build() computed it for the first window. */
	bool gpu_spans;
	/* The first window's ranking came out RANK_OFF (no_gpu_ranking, or
	 * FNL_GPU_RANK=off): a window opened later reads none either, rather
	 * than take up a file the program's first window was told to leave
	 * alone. Set by rank.c's app_rank_start() for the first window. */
	bool rank_off;
	/* The renderer's own state for the host, where it has one that is the
	 * host's rather than a window's: Vulkan's VkInstance, VkDevice and queue
	 * are one for every window on it, and a second window is a second
	 * swapchain and surface on that device rather than a device of its own.
	 * Allocated by the renderer's create_instance() for the first window and
	 * freed by destroy_instance() for the last; opaque, in the renderer's
	 * state header, and no file outside src/renderer/<g>/ reads it. */
	void *renderer_host;

	/* What the scene asked of its renderer beyond the library's own, as the
	 * caller's descriptor carried it (FnlInitDesc::vulkan_setup): an opaque
	 * pointer the caller keeps alive for the host's life, and read only by
	 * the renderer it is for. Core never looks inside. */
	const void *renderer_setup;
};

/* Whether another window is on the host, or is being opened on it: what a
 * move asks before it rebuilds the device they share, and again once it has
 * raised renderer_moving. `opening` first, since fnl_window_create() counts
 * its window before it lowers that: a reader that finds none opening finds
 * the one that was in the count. */
static inline bool host_shared(const Host *h)
{
	return fnl_atomic_load_u32(&h->opening) > 0 ||
		   fnl_atomic_load_u32(&h->window_count) > 1;
}

/* Tagged `FnlApp` and typedef'd `App`: `FnlApp` is what the installed header
 * declares and never defines, `App` the spelling used inside. */
struct FnlApp {

	/* ---- the host ------------------------------------------------------
	 * The program's, shared with every window on it: the connection, the
	 * one pump, the signal dispositions, the log level and the GPU ranking.
	 * A window reaches it here and nowhere else. Set once at creation. */
	Host *host;
	/* The next window on the host, or NULL for the last. The host's list;
	 * written only by fnl_window_create() and fnl_shutdown(). */
	struct FnlApp *next;

	/* ---- set once -----------------------------------------------------
	 * Written by fnl_init() or fnl_run() before the render thread exists,
	 * and only read after, by either thread. */

	/* The backend's own state for this window: the window handle, its
	 * surface, its geometry and its clipboard. Allocated by
	 * backend->window_open() and freed by window_close(). The connection to
	 * the server and the event loop are the host's, in Host::backend_host --
	 * but for X11, where each window has a connection of its own, here. */
	struct BackendState *backend_state;

	/* The exception to "set once": a move to another renderer's GPU
	 * writes it, on the render thread (renderer_swap()), which alone reads
	 * it while it runs. Any other thread reads renderer_pub
	 * (renderer_any()). */
	const FnlRendererVtbl *renderer;

	/* Allocated by renderer->create_instance() and freed by destroy_instance().
	 * Everything only the graphics API needs -- its device, swapchain,
	 * pipelines and targets -- is there, and nothing outside src/renderer/<g>/
	 * reads it. */
	struct RendererState *renderer_state;

	/* FNL_SCALE120, in 120ths, or 0 for the backend's own preference. */
	int scale_override120;
	/* FnlInitDesc::want_color, the space asked for, and whether FNL_COLOR
	 * named it: a named space is taken or the window fails, an unnamed one
	 * is a preference the renderer may step past (fnl_init()). The render
	 * thread's once it runs, which takes Host::want_color into it
	 * (colour_owed()); `color_named` is never written again. */
	FnlColorSpace want_color;
	bool color_named;
	/* --gpu=, one-based into the list of devices that can present, or 0 for
	 * the automatic ranking. */
	int gpu_index;
	/* Or by name: a part of the device's, empty for none. Wins over the
	 * index. */
	char gpu_want[GPU_WANT_MAX];

	/* The caller's callbacks, copied by fnl_run(). */
	FnlCallbacks cb;
	/* When the window opened, so FnlFrame::time and FnlEvent::time start near
	 * zero. Set in fnl_init() immediately before the backend's open(),
	 * which can already queue events. */
	double started_at;

	/* The window's title, from FnlInitDesc at fnl_init and fnl_set_title()
	 * after it, written under App::lock; the frame latches its own copy
	 * (FnlDrawState::title) and the pump's drain another. title_w is what
	 * the *latched* copy measures to in logical points: taken at fnl_init
	 * and by the render thread when the latched title changes, an atomic
	 * because the hit test reads it too (see deco_title_fits). */
	char title[TITLE_MAX];
	FnlAtomicU32 title_w;
	/* Whether the latched frame's bar draws the program's icon before the
	 * title (FnlDrawState::icon), written beside title_w and read by the
	 * hit test with it: where the title starts (deco_title_x()). */
	FnlAtomicBool title_icon;
	/* The presentable area asked for at fnl_init, in logical points, or 0 for
	 * the library's own default. */
	int init_w_pt, init_h_pt;
	/* Where the caller asked for the window, in points from the primary
	 * output's corner, valid where init_positioned is set -- 0/0 is then a
	 * position, and not "let the window server place it". From
	 * FnlInitDesc and FnlWindowDesc alike. Read once by the backend's
	 * window_open(); a window server that places windows itself (Wayland)
	 * or that is the output (KMS) ignores it. */
	int init_x_pt, init_y_pt;
	bool init_positioned;

	/* FnlInitDesc::echo_events, or FNL_ECHO_EVENTS in the environment. */
	bool echo_events;
	/* The MCP port (mcp.c), from FnlInitDesc::mcp_socket or, where that
	 * is NULL, FNL_MCP; NULL for none. Set by fnl_init() before any thread
	 * of the window's exists and cleared in its teardown after the render
	 * thread is joined. */
	struct Mcp *mcp;
	/* FnlInitDesc::content_is_ui: the presentable area is the caller's own
	 * interface, so a press in it is the caller's event and takes no pointer
	 * (deco_hit()). Read by the pump alone; written once at fnl_init. */
	bool content_is_ui;
	/* FnlInitDesc::scene_transfer (FnlWindowDesc's for a second window): the
	 * scene can be copied in as pixels, FNL_TARGET_TRANSFER, which a
	 * renderer asks for where its device draws on the CPU. Written once at
	 * fnl_init, before the render thread exists; read by it. */
	bool scene_transfer;
	/* FnlInitDesc::pixel_scene (FnlWindowDesc's): the picture the program
	 * hands over, where it goes and its make on the CPU (core/pixels.c);
	 * NULL for a scene of the caller's own. Made at fnl_init, freed in the
	 * teardown. */
	struct Pixels *pixels;
	/* FnlInitDesc::confirm_close (FnlWindowDesc's): a close request posts
	 * FNL_EVENT_CLOSE and leaves should_close to fnl_quit(). Written once
	 * at fnl_init, read by the pump (app_close_requested()). */
	bool confirm_close;
	/* FnlInitDesc::output_name, owed until the window knows an output of
	 * that name (start_output_spend()): the pump's alone, written at
	 * fnl_init before it runs. `start_output_at` is when the pump first
	 * looked, for the deadline; 0 until it has. */
	char start_output[OUTPUT_NAME_MAX];
	double start_output_at;
	/* fnl_scene_failed(): the caller's scene would not build on this
	 * renderer, why, and the renderers tried for it (FNL_RENDERER_BIT()s),
	 * so a move that fails back to one tried does not try it again. The
	 * render thread's, and the main thread's while it delivers the first
	 * on_gpu_created (there is no render thread then). `scene_dead` is set
	 * once none is left, with `scene_why` written before it, for
	 * fnl_pump() to answer with, and `scene_gone` with it, the render
	 * thread's own, which keeps it from drawing until the window stops. */
	bool scene_failed;
	bool scene_gone;
	uint32_t scene_tried;
	char scene_why[256];
	FnlAtomicBool scene_dead;
	/* fnl_scene_prepare() (prepare.c): the caller's job on a thread of the
	 * library's. `prep_up` is the render thread's, the main thread's while
	 * it delivers the first on_gpu_created: a thread there is to join.
	 * `prep_live` is fnl_scene_preparing()'s, set before the thread starts
	 * and cleared once it is joined; `prep_done` the job's, set as it
	 * returns; `prep_stop` asks it to stop; `prep_permille` is its progress,
	 * PREP_UNKNOWN until it says. The rest are written before the thread
	 * starts, `prep_why` by the job, and read after the join. */
	bool prep_up;
	FnlThread prep_thread;
	FnlAtomicBool prep_live, prep_done, prep_stop;
	FnlAtomicU32 prep_permille;
	FnlPrepareFn prep_job;
	void *prep_ud;
	const char *prep_why;
	double prep_started;
	char prep_what[96];
	/* fnl_set_scene_budget_ms(), in microseconds, 0 for none: set from any
	 * thread, the scene sized to it by the render thread
	 * (scene_budget_step() in frame.c), whose own the rest are -- on, the
	 * scale, the area it was taken for, the readings over and under the
	 * budget in a row, the last reading taken -- by app_cost_publish()'s
	 * count of the GPU figures it published (`cost_gpu_pubs`), since one
	 * reading may repeat the last -- and when the next may be. */
	FnlAtomicU32 budget_us;
	/* Counted up each time the budget is turned on, so a step that never
	 * saw it off starts again from the native size all the same. */
	FnlAtomicU32 budget_gen;
	uint32_t bud_gen;
	bool bud_on;
	float bud_scale;
	int bud_w, bud_h;
	int bud_over, bud_under;
	uint32_t bud_last_pub, cost_gpu_pubs;
	double bud_settle_at;
	/* Whether start_output is still owed, for the publish (any thread) to
	 * wake the pump by: the name itself is the pump's alone. */
	FnlAtomicBool start_output_owed;
	/* ---- pump thread ---------------------------------------------------
	 * The thread that called fnl_init() and runs fnl_run(): it owns the
	 * window server. Nothing here is read by the render thread except where
	 * a field says which lock carries it across. */
	FNL_ALIGNAS(64) bool pointer_captured;
	/* Where the reticle is, in pixels of the presentable area. Kept here
	 * rather than derived from the pointer, which does not move while the
	 * pointer is captured. */
	double cur_px, cur_py;

	/* The shape fnl_set_cursor() last asked for: the call records into
	 * App::req and the drain stores it here, so the backends' pointer paths
	 * read it without a lock. */
	FnlCursor cursor;
	/* fnl_set_cursor_hidden()'s, the pump's copy likewise: no pointer over
	 * the caller's own area, the shape above kept for its return. */
	bool cursor_hidden;
	/* fnl_set_cursor_image()'s, the pump's own as `cursor` is: NULL for the
	 * shape. `cursor_image_gen` counts the images taken, so a backend that
	 * keeps a server-side copy can tell its copy is of an older one. */
	CursorImage *cursor_image;
	uint32_t cursor_image_gen;
	/* The program's icon as the window server was last told it, the pump's
	 * reference (AppIcon); NULL for none. Set by the drain before it calls
	 * FnlBackendVtbl::set_icon, and what a backend that makes its window
	 * again tells the new one. */
	AppIcon *icon;
	double ptr_x, ptr_y;
	/* Whether the pointer is over the window, as the backend last said it
	 * and with where it crossed, and as the caller was last told: apart only
	 * where a capture held a crossing back (app_pointer_presence()). */
	double ptr_in_x, ptr_in_y;
	bool ptr_in, ptr_in_told;
	uint32_t last_titlebar_click_ms;
	/* The click count app_pointer_button() reports in FnlButtonEvent::clicks:
	 * one per button, the last press's stamp and how deep in its run it was,
	 * so a double-click needs no clock of the caller's. A press within
	 * DECO_DBLCLICK_MS of the last one's and within DECO_DRAG_SLOP of it is the
	 * next in the run; anything else starts a new one. The pump thread's, like
	 * the rest of the pointer's state. */
	struct {
		uint32_t at;
		int run;
		double x, y;
	} click[3];
	/* Touch, the pump thread's as the pointer is. FnlInitDesc::no_touch_pointer
	 * (FnlWindowDesc's); `touch_driving` while a backend's pointer calls are
	 * a touch's (app_pointer_from_touch()), which under no_touch_pointer post
	 * nothing, and at a down says the contact is the pointer's; and the
	 * contact the library's bar took at its press, whose events are not the
	 * caller's (touch_bar, touch_bar_id). */
	bool no_touch_pointer;
	bool touch_driving;
	bool touch_bar;
	int touch_bar_id;
	/* The contacts that went down inside a calibration, which the caller
	 * hears nothing of until they end (app_touch()). */
	int touch_quiet[TOUCH_QUIET_MAX];
	int touch_quiet_n;
	/* The keyboard focus as app_post_focus() last said it, for the pads
	 * (pad_retarget()), and whether the window has been torn down and is no
	 * target any longer (pad_window_gone()). The main thread's. */
	bool has_focus;
	bool pad_gone;
	/* The claim that has the keyboard focus, by the index of the last
	 * published list (fnl_claim_focus()), or -1 for none. The pump thread's
	 * alone: Tab and Shift+Tab move it against the published list
	 * (claim_focus_step()), and the render thread neither writes nor reads
	 * it. */
	int focus_claim;

	/* A press on the titlebar that has not yet travelled DECO_DRAG_SLOP, so
	 * it is still either a click or the start of a move. */
	bool titlebar_armed;
	double titlebar_press_x, titlebar_press_y;

	bool configured;

	/* Current toplevel states, as of the configure that applied them. The
	 * render thread draws from FnlDrawState::is_fullscreen instead, which is
	 * latched with the size it belongs to. */
	bool is_fullscreen;
	bool is_maximized;
	int win_w, win_h;
	int cur_w, cur_h;

	/* What a window has to fit inside to be shown whole, in logical points --
	 * what a caller's size list has to be filtered against. See
	 * refresh_size_bounds. */
	int out_w_pt, out_h_pt;

	/* The titlebar, whoever draws it: its height in logical points, and who
	 * paints it -- DECO_TITLEBAR_H and false for the library's own bar,
	 * until fnl_titlebar_custom() replaces both. Written only here, by
	 * deco_apply_custom() under App::lock; the render thread latches the
	 * pair into FnlDrawState under the same lock.
	 *
	 * deco_min_w is the width floor a custom bar asked for, or 0. */
	int deco_h;
	int deco_min_w;
	bool deco_custom;
	/* FnlInitDesc::no_titlebar_controls: the library's own bar controls the
	 * caller left out, read by controls.c wherever one is laid out, drawn or
	 * hit-tested. Written once at fnl_init. */
	uint32_t no_titlebar_controls;

	/* What this window is offering the desktop's clipboard, or NULL. The
	 * pump's own from the moment it takes it out of clip_pending: serving it
	 * to another program may happen at any time after. A backend may take the
	 * string for itself, and frees it when another program has copied. */
	char *clip_out;
	size_t clip_out_len;

	/* The input the backend hands in next, as app_input_age() or
	 * app_input_ages() stamped it: when each was made, on FnlEvent::time's
	 * clock, and when the stamp was taken, on now_seconds()'s; 0 for
	 * none. */
	EvBorn in_born;
	double in_stamped_at;

	/* Set once create_instance() has succeeded, so teardown -- which is
	 * also fnl_init()'s failure path -- knows whether there is a renderer
	 * to unwind. */
	bool renderer_ready;
	/* Whether the render thread has been started, and whether the three
	 * mutexes and the condition variable have been made, so that teardown --
	 * which is also fnl_init()'s failure path -- knows whether there is
	 * anything to join or destroy. */
	/* Atomic: the interop getters that ask app_renderer_state_ours() may be
	 * called from any thread, while the main thread sets this around
	 * fnl_start() and fnl_stop(). */
	FnlAtomicBool render_thread_started;
	bool sync_ready;
	FnlThread render_thread;

	/* ---- render thread -------------------------------------------------
	 * The frame policy (src/core/frame.c), the overlay's streams and the
	 * renderer. The main thread writes these only before fnl_run()
	 * starts the render thread and after it has joined it. */
	FNL_ALIGNAS(64) uint32_t frame;
	bool resized;
	/* When a toplevel state change was last answered; see TRANSITION_GRACE. */
	double transition_at;

	uint64_t presents; /* successful presents, all time */
	/* The recording slot the frame being recorded is for, and how many
	 * there are: FnlFrame::slot and slot_count, which every FnlFrame built
	 * takes from here. The renderer sets both before it records -- Vulkan's
	 * swapchain image and image count, Direct3D 12's and Metal's frame slot
	 * and MAX_FRAMES_IN_FLIGHT -- each a slot whose last submission it has
	 * waited out. Render thread. */
	uint32_t record_slot, record_slots;
	/* The recording being made fills the scene by a copy (FNL_TARGET_TRANSFER)
	 * rather than drawing it: what FnlFrame::target says to on_overlay as
	 * well as to on_record. Set by the renderer before it records, false
	 * where it never offers that target. Render thread. */
	bool record_transfer;
	/* Times the render loop turned without a frame because the window was not
	 * seen: what makes `presents` alone no measure of whether the frame before
	 * this one was the one before (app_frame_seq()). */
	uint64_t unseen_turns;
	/* Presents made, whatever they returned, raised by the renderer
	 * once the call is back: what a backend's ack that must follow the
	 * present compares against, since app_surface_sync() can flush before
	 * it and a present that failed must release the ack too. Render
	 * thread. */
	uint64_t present_calls;
	/* The frame that acks a configure has been presented and is waited for
	 * until shown on a thread of the renderer's, which calls
	 * FnlBackendVtbl::ack_release when it is; the backend's flush keeps
	 * the ack meanwhile. Set by the render thread, cleared by that one. */
	FnlAtomicBool ack_held;
	double latch_time; /* when this frame took its state */
	/* How long the last frame's *presentation engine* made the CPU wait, in
	 * seconds. Negative when the last turn did not reach a present, or when
	 * the renderer cannot measure it, which leaves late latching inert there.
	 * It is the late-latch signal where the window server does not invite
	 * frames; see src/core/frame.c.
	 *
	 * Vulkan adds the acquire's block to the present call's. A wait on the
	 * device's own fences must *not* be counted: that is the GPU being
	 * behind, and a delay that spent it would push the next submit later
	 * still. */
	double present_block;
	/* How much of that block was the display's own wait, where the present
	 * does its work on this thread -- the copy path's: the flip's wait for
	 * the vblank is display block, and the fence wait and the copy before it
	 * are work that no hold makes shorter, so the late-latch controller is
	 * told them apart (frame_present()). Zero where nothing measured it.
	 * Render thread. */
	double present_idle;
	/* When a frame the backend holds back must be shown, in now_seconds()'s
	 * base, 0 for none (FnlBackendVtbl::present_due): set by the backend from
	 * its present, spent by the loop, and slept past by none of the loop's
	 * waits. Render thread. */
	double present_due_at;
	/* A frame that did not reach the screen as it was drawn owes another
	 * before the window rests, or what stands there is not the last one: a
	 * copy skipped (KMS), a command buffer that failed though its drawable was
	 * shown (Metal). Not a new recording. present_final is that frame drawn
	 * for nothing else, which is not skipped in its turn. */
	bool present_retry;
	bool present_final;
	/* The frame loop's hold on the queue ahead of the screen
	 * (FnlBackendVtbl::display_waits, frame.c): how long this turn's wait
	 * took, which the period estimate counts; how many frames may wait,
	 * and the misses that put it back up; when the last wait came back and
	 * after which present; and when the deeper queue is let go again.
	 * Render thread. */
	double display_block;
	/* The index and one of the last frame the window server answered for,
	 * shown or skipped (app_frame_answered(), the main thread's), 0 for
	 * none; and whether the hold stopped waiting for an answer that did not
	 * come, and what had come then. */
	FnlAtomicU32 frame_answered;
	bool display_unanswered;
	uint32_t display_unanswered_at;
	int display_ahead;
	int display_misses;
	double display_last;
	uint64_t display_last_presents;
	double display_retry_at, display_retry_gap;
	/* Whether this device's present can never be measured: a software
	 * device's waits for its own rasteriser, not the display, so the
	 * renderer leaves present_block negative for good. Set by the renderer
	 * each frame where it resets present_block, from what it already
	 * knows of the device; read by the spacing, for which "no period yet"
	 * means "space every turn" here and "let the swapchain throttle"
	 * everywhere else (pace_period()). Render thread. */
	bool present_untimed;
	/* And how long it waited on the device's fences in the same turn. No
	 * spare time, so never part of the figure above; but part of the
	 * *period*, because a driver may hold a FIFO swapchain to the display
	 * there and block in neither the acquire nor the present. Read only on
	 * a turn whose present_block is a measurement. */
	double device_block;
	/* The part of it that is the copy path's readback, made after the present
	 * and no wait ahead of the acquire: kept out of the line's fence. */
	double device_copy;

	/* Late latching: waiting out most of the display period before taking the
	 * frame's state. All policy; see src/core/frame.c and DESIGN *Late
	 * latching*. */
	bool late_latch;
	double late_fixed;
	double late_delay;
	double late_period;
	double late_ceiling;
	double late_prev_disp;
	/* The invitation this turn read, and the one standing when the loop
	 * last woke from rest: the invitations of a rest and of the frames it
	 * draws for the figures are no gap of the pacing's, so after a wake the
	 * first invitation newer than the floor is a baseline for the probe and
	 * for inst_sample(), and not a sample. 0 when there is no floor.
	 * Render thread. */
	double late_cb_turn;
	double late_cb_floor;
	int late_cooldown;
	int late_short;
	int late_recent;
	double late_cost;
	/* The render thread's CPU time over a frame, the running mean in
	 * seconds (app_frame_mark()), 0 until known; the reading at the
	 * frame's FRAME_MARK_REC, and whether it was taken; and the clock, whose
	 * rate is state on Windows. Render thread. */
	double cpu_cost;
	double cpu_mark;
	bool cpu_marked;
	FnlCpuClock cpu_clock;
	/* Where the thread's CPU time is not known: the wall clock over the
	 * same span, FRAME_MARK_REC to FRAME_MARK_PRESENT, as late_cost has it
	 * but over the frames that count (App::cost_counts) alone -- late_cost
	 * is the pacing's and takes every frame. The running mean in seconds,
	 * 0 until known, and the clock at the frame's FRAME_MARK_REC, negative
	 * where none was taken. Render thread. */
	double wall_cost;
	double wall_mark;
	/* The GPU's running mean over drawn frames, in seconds, on the render
	 * thread; 0 until the device in use has given one. Each sample is folded
	 * in where it is produced (app_gpu_time()), because one poll may hand
	 * over several finished frames at once -- after a park, a stall or a
	 * rest -- and gpu_sample_n counts them; gpu_sample_seen is the last a
	 * publish has accounted for. */
	double gpu_cost;
	uint32_t gpu_sample_n;
	uint32_t gpu_sample_seen;
	/* When the two figures were last published (cost_*_us), whether frames
	 * drawn since have moved them, and whether the frames being drawn now
	 * count: not while the window draws only to show the figures, or each
	 * such frame would owe the next (app_cost_publish()) and be in the
	 * means it shows (app_gpu_time(), app_frame_mark()). Render thread. */
	double cost_published_at;
	/* When fnl_input_latency_ms()'s figure was last published
	 * (events_latency_publish()). Render thread. */
	double lat_published_at;
	bool cost_owed;
	bool cost_counts;
	/* When a frame was last drawn, which a sampling window at rest draws
	 * the next one a COST_WINDOW after. Render thread. */
	double cost_sampled_at;
	int late_stable;
	/* What the hold this turn cost, or negative when the turn took none and
	 * its timings say nothing about spare time: a rebuild, a tearing frame,
	 * an uninvited one. A measurement only together with present_block. */
	double late_held;
	/* What a turn costs with nothing held -- hold, block and cost summed a
	 * turn and averaged over those whose hold was zero -- how many have been
	 * measured, and the same over the held ones. The measured controller
	 * reads the second against the first; see late_latch_slack(). Where
	 * frames are invited, late_turn is the invitations' gaps averaged, read
	 * against late_period; see late_latch_feedback(). Seconds. */
	double late_base;
	int late_base_n;
	double late_turn;
	/* Frames left to ignore after a swapchain rebuild, whose empty queue
	 * reads as a period with no slack in it. See LATE_SLACK_SETTLE. */
	int late_settle;

	/* The display period as this loop measures it, when the last rebuild turn
	 * was let through, and when the last vsynced turn was. Zero until enough
	 * throttled frames have gone by to have measured one. A turn is spaced
	 * from rebuild_at, and from pace_at where that is later and the rebuild no
	 * older than PACE_HOLDOVER. Read only where the backend does not invite;
	 * see disp_period_sample() and pace_space() in src/core/frame.c. */
	double disp_period;
	/* The period a new window is spaced by until it has settled: the run of
	 * early samples that agree, how many there are, and whether disp_period
	 * is still that run's and not yet a settled window's -- or another
	 * display's, the refresh having moved since (period_moved()). See
	 * disp_period_early(). */
	double disp_try;
	int disp_try_n;
	bool disp_early;
	/* An estimate under PACE_UNTHROTTLED of the refresh, put right: the
	 * run of samples it drops that agree (disp_long, its mean, and how
	 * many), and the probe that lets samples come while the spacing holds
	 * every turn -- turns of a burst left, turns to the next, and the gap.
	 * Render thread's. See disp_period_sample() and period_probe(). */
	double disp_long;
	int disp_long_n;
	int probe_left, probe_wait, probe_gap;
	/* App::resumes as the render thread last acted on it; see
	 * frame_resumed(). */
	uint32_t resumes_seen;
	/* App::surface_remakes, likewise; see render_loop(). */
	uint32_t surface_remakes_seen;
	/* A move to another GPU under way (gpu_switch_owed()): the rebuild it
	 * raised is not a loss and is not said as one. gpu_switch_back is the
	 * move back to the GPU before, after the new one would not build, and
	 * gpu_back_* the choice that GPU was made by. */
	bool gpu_switching;
	bool gpu_switch_back;
	int gpu_back_index;
	char gpu_back_want[GPU_WANT_MAX];
	/* A move to another renderer's GPU owed (gpu_switch_owed()), which the
	 * next recovery makes as a swap (renderer_swap()); and the renderer a
	 * swap and its way back both failed to build, tried again each turn
	 * until it builds (renderer_owed_retry()). Render thread's. */
	const FnlRendererVtbl *renderer_next;
	const FnlRendererVtbl *renderer_owed;
	/* The other renderers' GPUs are being or have been listed, and the
	 * thread that lists them (app_gpu_list_start()), joined with the
	 * render thread. Listed again once a move to another kernel driver
	 * has landed, never while one runs: what the GPU is called, and which
	 * renderers can draw on it, is its driver's (renderer_swap()). */
	bool gpu_others_listed;
	bool lister_started;
	/* The lister's last write, done listing: lister_started stays until
	 * the thread is joined. */
	FnlAtomicBool lister_done;
	FnlThread lister;
	/* The GPUs that can be moved to another kernel driver (FNL_GPU_DRIVER,
	 * src/core/drivers.c): listed by fnl_init() and again after each move,
	 * under App::lock, which gpu_merge() reads them under on any thread.
	 * gpu_drivers_on is whether a move is offered at all -- FNL_GPU_DRIVER
	 * set, and one GPU here that can move -- written once before the
	 * render thread starts; gpu_driver_next the move owed to
	 * renderer_swap(), an index into gpu_drivers or -1, the render
	 * thread's, and gpu_driver_to the renderer it lands on, the render
	 * thread's too. gpu_drivers_pinned, under App::lock, once something of
	 * NVIDIA's driver was found in the process where nothing should be
	 * (gpu_driver_leftover(), app.c): no move is offered after it. And
	 * under App::lock, the moves a landing found no GPU for, by driver
	 * and renderer (app_gpu_driver_unseen()), each offered no more; and
	 * the name the GPU that can move goes by on either driver, which
	 * gpu_merge() writes for the GPU box's rows of it; and the driver it
	 * was on when the list first offered a move, whose rows stay where
	 * the renderers list the GPU for the window's life. */
	GpuDriver gpu_drivers[GPU_DRIVERS_MAX];
	int gpu_drivers_n;
	bool gpu_drivers_on;
	bool gpu_drivers_pinned;
	int gpu_driver_next;
	const FnlRendererVtbl *gpu_driver_to;
	/* The place in the list of the GPU in use as the last FNL_EVENT_GPU
	 * saw it: a ranking that orders the list again for another display
	 * moves it, which is a list to read again (events_post_state()). */
	int ev_last_gpu_cur;
	/* The GPU hotplugs heard (app_gpu_hotplug()), counted by any thread,
	 * and the rebuild they owe the render thread, which lists every
	 * renderer before it builds (renderer_swap()). A count and not a flag:
	 * the render thread spends the hotplugs up to the one its wait began
	 * at (gpu_hotplug_seen_gen, gpu_hotplug_done), so one heard during
	 * the wait starts it again and one heard after it is owed a rebuild
	 * of its own -- a flag cleared after the wait would spend it unwaited
	 * for. */
	FnlAtomicU32 gpu_hotplug_gen;
	uint32_t gpu_hotplug_seen_gen, gpu_hotplug_done;
	bool gpu_hotplug_relist;
	/* The poll is bringing the veil down for its rebuild, which is what
	 * lets it lift that veil if the rebuild is then deferred. */
	bool gpu_hotplug_veiled;
	double gpu_hotplug_seen; /* render thread's, 0: none */
	/* The renderer fnl_init() tries first where nothing named one: the
	 * ranked first entry's (app_rank_start()), FNL_RENDERER_DEFAULT for
	 * the build's order. Main thread's, before the render thread. */
	FnlRenderer renderer_first;
	/* The renderer FNL_RENDERER or FnlInitDesc::renderer named, which the
	 * window draws with or fails: the ranking's move then counts that
	 * renderer's entries alone (rank.c). FNL_RENDERER_DEFAULT where none
	 * was named. A window after the first has the host's renderer here,
	 * named or not. Main thread's, before the render thread. */
	FnlRenderer renderer_named;
	struct {
		char driver[GPU_DRIVER_NAME_MAX];
		FnlRenderer renderer;
	} gpu_driver_unseen[GPU_DRIVERS_MAX * GPU_SPAN_MAX];
	int gpu_driver_unseen_n;
	char gpu_driver_gpu[GPU_NAME_MAX];
	char gpu_driver_home[GPU_DRIVER_NAME_MAX];
	/* The ranking (src/core/rank.c): rank, the figures kept, read by
	 * gpu_merge() under App::lock and written under it; rank_file the file
	 * they are kept in, by its name in the cache directory (core/env.h),
	 * and rank_path where that is, for the log, "" where FNL_GPU_RANK is
	 * off or there is nowhere to keep them;
	 * rank_target the ranked entry to move to once the list is whole,
	 * from 1, 0 for none -- the first where nothing was named; rank_land
	 * an entry's key to move back to instead, "" for none, where the
	 * caller named a GPU (rank.c's aim()); rank_asked_name and
	 * rank_asked_index what the caller asked for at fnl_init(), kept
	 * because a move spends App::gpu_want and App::gpu_index. The render
	 * thread's from the first frame on, with the calibration's state. */
	RankRow rank[RANK_MAX];
	int rank_n;
	char rank_file[128];
	char rank_path[1024];
	int rank_target;
	char rank_land[RANK_ID_MAX];
	bool rank_asked_name;
	int rank_asked_index;
	/* FNL_GPU_RANK as rank.c's RANK_*; whether what is missing is to be
	 * asked again (rank.c's check_missing()), and whether =calibrate has
	 * had its one measure of everything; and the display and the list
	 * that were last asked about, the list by its keys' hash. */
	int rank_mode;
	/* FnlInitDesc::no_gpu_ranking: what FNL_GPU_RANK unset means off, and what
	 * a kept ranking is still read for -- the order is used, nothing is
	 * measured (rank.c's app_rank_start()). */
	bool rank_no_measure;
	/* A window fnl_window_create() opened: it reads the ranking the host's
	 * first window keeps -- the figures are the program's -- opens on its
	 * first entry, and measures and writes nothing, which is rank.c's
	 * RANK_KEEP. A calibration moves the window between GPUs, which a host
	 * of several cannot do. */
	bool rank_read_only;
	bool rank_dirty;
	bool rank_forced;
	/* The displays a recalibration from the GPU box dropped the figures of
	 * and did not measure, by name: the window is not on them, or left one
	 * with entries unmeasured (rank.c's cut_short()). Each is measured when
	 * the window is next there, whatever the mode, as the box's row says
	 * (check_missing()). Render thread's. */
	char rank_owed[OUTPUTS_MAX][OUTPUT_NAME_MAX];
	int rank_owed_n;
	char rank_display[RANK_DISPLAY_MAX];
	unsigned long rank_list_hash;
	/* The display stamp the last derivation was made at
	 * (App::display_gen), with rank_list_gen_seen for the GPU list's, so a
	 * turn that changed neither skips display_now() and list_hash()
	 * entirely (app_rank_tick()). */
	uint32_t rank_gen_seen;
	/* The GPU list's stamp the last derivation was made at
	 * (App::gpu_list_gen): a list that gained or lost an entry with no
	 * display fact -- a hotplug, a relist -- derives again, so a GPU new to
	 * it is measured (check_missing()). */
	uint32_t rank_list_gen_seen;
	/* What the window was last seen on and at what size, and since when:
	 * a display is measured, and the window moved to its first entry, only
	 * once it has stayed on one output, unmoved and not straddling another,
	 * for RANK_QUIET (rank.c's quiet()). */
	char rank_seen[RANK_DISPLAY_MAX];
	int rank_seen_w, rank_seen_h;
	double rank_seen_at;
	struct {
		int state; /* rank.c's CAL_* */
		int i, n;  /* the entry measured, of n */
		/* The panel's width, padding out, worked out in plan() where the ids
		 * are set -- the one moment the widest line is known. The draw used it
		 * to measure every entry again on every frame of the calibration. 0
		 * before a plan, which the draw reads as CAL_PANEL_W. */
		int panel_w;
		char ids[GPU_LIST_MAX * 2][RANK_ID_MAX];
		double fps[GPU_LIST_MAX * 2];
		double at;                /* when the state was entered */
		double started, entry_at; /* the calibration's, the entry's */
		/* The presents last seen, and when a frame was last presented:
		 * only a turn that presented one may take a figure or advance a
		 * span, and a window that presents none for CAL_LIMIT ends the
		 * calibration rather than holding its input (app_rank_tick()). */
		uint64_t seen_presents;
		double drew_at;
		/* Which group each entry is of -- 0 on the driver the GPU is on,
		 * 1 a move's or after one -- and what each group's entries took,
		 * which the time left is reckoned from. */
		unsigned char group[GPU_LIST_MAX * 2];
		double dur_sum[2];
		int dur_k[2];
		double gpu_sum, cpu_sum;
		int gpu_k, cpu_k;
		/* The figure watched in CAL_BIN spans while the entry settles and
		 * is sampled (rank.c's bin_tick()): this span's sums and when it
		 * began; the last span's figure and its GPU and CPU seconds; and
		 * the running mean's figure at the last span. */
		double bin_gpu, bin_cpu;
		int bin_gk, bin_ck;
		double bin_at, bin_last, span_gpu, span_cpu, mean_last;
		char back[RANK_ID_MAX];         /* the entry in use before it */
		char display[RANK_DISPLAY_MAX]; /* where it measures */
	} cal;
	/* A calibration under way, which holds the window's input
	 * (app_rank_holds_input()): the render thread writes it, the input
	 * thread reads it. */
	FnlAtomicBool calibrating;
	/* A calibration asked for from the GPU box (app_rank_recalibrate()),
	 * the input thread's, which the render thread spends. */
	FnlAtomicBool rank_recal_owed;
	/* The buttons whose press was posted, by FnlButton bit: a release
	 * during a calibration goes for those alone. The input thread's. */
	uint32_t buttons_down;
	/* The buttons, by the same bit, and the keys, a bit each as in
	 * keys_held, whose press a calibration held back: their repeats and
	 * their release are held back too, whichever side of its end they fall
	 * on (app_pointer_button(), app_key()). The input thread's. */
	uint32_t buttons_quiet;
	uint32_t keys_quiet[KEY_HELD_WORDS];
	/* The keys whose last press found text entry off: neither it nor its
	 * repeats type, however soon the caller turns the mode on (app_key(),
	 * app_key_repeat()). Read of a held key alone, so a release leaves its
	 * bit. The input thread's. */
	uint32_t keys_typeless[KEY_HELD_WORDS];
	/* The FnlPenFlags of the last pen reading posted: one during a
	 * calibration goes where it clears one of them -- the tip lifted, the
	 * pen out of range. The input thread's. */
	uint32_t pen_told;
	/* A pick's inventory lines, held until its list is merged, which is
	 * what numbers them (inventory_say()). The thread picking. */
	char inv_name[GPU_LIST_MAX][GPU_NAME_MAX];
	char inv_kind[GPU_LIST_MAX][32];
	int inv_n;
	/* The move made and not yet seen to land (app_gpu_driver_landed()):
	 * the GPU, the driver it left as `bound` and the one it is on as
	 * `other`. Render thread's. */
	GpuDriver gpu_driver_made;
	bool gpu_driver_moved;
	/* A move drawn across (DESIGN *Drawn across the move*): the renderer
	 * built on drivers that open nothing of the GPU moved while the move
	 * runs on a thread of its own (renderer_cross()). gpu_cross from that
	 * build until the move has ended, which every Vulkan instance made
	 * meanwhile reads (make_instance()); gpu_cross_off once a cross would
	 * not build or held the GPU anyway, for the process's life;
	 * gpu_cross_want the moved GPU's name, drawn on after it;
	 * gpu_cross_landing the swap onto it owed, which makes no move of its
	 * own (app_gpu_driver_poll()); and gpu_cross_from the renderer the
	 * window was on before the move, whose choice gpu_back_* is, and so
	 * the way back where the landing fails -- not the one drawn across
	 * on. The thread, `mover`, makes `mover_move` and writes
	 * gpu_driver_made, gpu_driver_moved and mover_moved, which the render
	 * thread reads once it has joined it; mover_done is its last write.
	 * Render thread's otherwise. */
	bool gpu_cross;
	bool gpu_cross_off;
	bool gpu_cross_landing;
	char gpu_cross_want[GPU_WANT_MAX];
	const FnlRendererVtbl *gpu_cross_from;
	/* What the last build's three steps took, in milliseconds -- the
	 * instance, the surface, the device objects -- said with a swap, where
	 * a move's pause is whichever of them the driver is slow at
	 * (renderer_build()). The thread building. */
	double build_ms[3];
	bool mover_started;
	FnlThread mover;
	GpuDriver mover_move;
	bool mover_moved;
	FnlAtomicBool mover_done;
	double rebuild_at;
	double pace_at;
	/* Whether this turn went through pace_space(), which is whether a
	 * rebuild it makes dates from pace_at. */
	bool pace_ran;
	/* A swapchain made by a recovery (device_recover()) and `presents` then:
	 * the first turn pace_space() sees after it goes unspaced while nothing
	 * has been presented to it. */
	bool pace_fresh;
	uint64_t pace_fresh_presents;

	/* A period estimate and a missed-cycle count for --frame-times, which
	 * reports them as `miss n/m`. Kept independently of late_period, which
	 * exists only where and while the probe runs. See inst_sample(). */
	double inst_period;
	double inst_prev;
	int inst_miss;
	int inst_frames;

	/* Bumped whenever the frame must be recorded again, and the draw state
	 * the last recording was made from. records_stale asks for that bump
	 * after the frame it happened in: a caller image destroyed inside a
	 * recording cannot bump it any earlier, or the recording that still
	 * names the image would be stamped with the new generation. */
	uint32_t record_gen;
	bool records_stale;
	FnlDrawState last_draw;
	/* Which run of the window this is, moved before its render thread starts
	 * (window_start()) and read by that thread alone. The callbacks may be
	 * others from one run to the next, so what a renderer keeps of a frame
	 * for the one after it is kept within a run. */
	uint32_t run_gen;
	/* The loop at rest (rest_owed() in src/core/frame.c): whether the last
	 * turn drew nothing, record_gen as the last submitted frame left it, and
	 * how many frames are still drawn after the last change before a turn
	 * may draw none. */
	bool resting;
	uint32_t shown_gen;
	int rest_settle;

	/* The last-reported copy of everything events_post_state() diffs
	 * against. src/core/events.c owns it. */
	bool ev_state_seeded;
	int ev_last_w_pt, ev_last_h_pt;
	int ev_last_w_px, ev_last_h_px;
	int ev_last_scale120;
	/* The output's colour as last reported, by space and by the target's
	 * unit: a peak that moves with the display's headroom is not a new
	 * space, and frames carry it either way. */
	int ev_last_color_space;
	float ev_last_sdr_scale;
	uint32_t ev_last_hdr_gen;
	int ev_last_scene_w, ev_last_scene_h;
	FnlAntialias ev_last_aa;
	bool ev_last_fullscreen, ev_last_maximized;
	bool ev_last_captured;
	char ev_last_output[OUTPUT_NAME_MAX];
	int ev_last_out_w_pt, ev_last_out_h_pt;
	unsigned ev_last_out_mhz;
	uint32_t ev_last_out_list_gen;
	/* The GPU in use as last reported, by name and renderer: not by
	 * index, which the list can change around it, and not by how often it
	 * changed, which a move and its way back count twice. */
	char ev_last_gpu[GPU_NAME_MAX];
	FnlRenderer ev_last_gpu_renderer;
	/* And the list's length, which grows once the other renderers' GPUs
	 * are listed (app_gpu_list_others()). */
	int ev_last_gpu_n;

	/* When the scene's clock started, so the first moving frame begins at
	 * zero however long the window has been up. */
	double scene_motion_t0;
	/* fnl_set_scene_time_frozen() and FNL_FREEZE_TIME: the seconds the scene's
	 * clock stands at while it runs, as a double's bits, SCENE_TIME_RUNS
	 * where it is not held. Any thread sets it; the render thread reads it
	 * where it latches scene_time. */
	FnlAtomicU64 scene_frozen;
	/* A frame clock held at a time, as a double's bits (FRAME_PIN_LIVE
	 * where it runs): FnlFrame::time and the scene's clock both read it
	 * while set. FNL_FRAME_TIME at start and the MCP port's `capture` and
	 * `record` set it, for a picture that does not depend on the wall's
	 * time. Any thread sets it; the render thread reads it. */
	FnlAtomicU64 frame_pin;
	/* Where FNL_AA_TAAU's subpixel sequence stands, the frames it runs on
	 * for over a scene now still, and whether the mode was in force a turn
	 * ago (draw_state_update() in frame.c). Render thread's. */
	uint32_t jitter_n;
	int      taau_settle;
	bool     taau_on;
	/* The frame (app_frame_seq()) before which no temporal history is
	 * mixed (app_taau_follows()): set where the antialiasing mode changes,
	 * from the mode last latched. Render thread's. */
	uint64_t     taau_void;
	FnlAntialias taau_aa;
	/* The veil (veil_step() in frame.c): its phase, when that phase
	 * began, and App::presents when the frame at full veil was latched or
	 * the lift armed, so the phase after each waits for a present of it.
	 * Render thread's. */
	VeilPhase veil_phase;
	double veil_t0;
	uint64_t veil_presents;
	/* The veil VEIL_SNAP draws: where a lift stood when a move was asked
	 * for during it, held for the frame read back; 0 from no veil. */
	float veil_snap;
	/* The frame read back ahead of a move (app_snapshot_set()): rows of
	 * snap_w * 4 bytes, the top row first, BGRA whatever the renderer's
	 * order. The device built after the move draws it over its first
	 * frames (the cover, FnlRendererVtbl::overlay_cover), and the KMS and
	 * Win32 backends show it through the gap. snap_owed asks the renderer for
	 * one on the next frame it draws, snap_fresh says that frame gave it,
	 * snap_gen counts every one set, so a renderer knows the one it
	 * uploaded; veil_black is a transition with none, down to black and
	 * up from it. The block lives for the one move it was read for, let go
	 * when the next is asked for and when the lift ends (snapshot_drop()
	 * in frame.c), so no later gap shows it. Render thread's, the block
	 * and its size under App::lock as well for the Win32 window thread,
	 * which paints from them. */
	unsigned char *snap_px;
	int snap_w, snap_h;
	bool snap_valid;
	bool snap_owed;
	bool snap_fresh;
	uint32_t snap_gen;
	bool veil_black;
	/* A backend showed the snapshot whole through a gap since the last
	 * rebuild -- the KMS take-back, the Win32 erase or hold -- which a loss
	 * during the lift answers by lifting again from it (device_recover()).
	 * [App::lock] */
	bool snap_shown;
	/* The screenshot (readback.c). `still` is its StillPhase, changed under
	 * App::lock and read without it by the render thread, whose changes all
	 * but one are; `still_want` a request no turn has taken up yet.
	 * still_px is the frame's first pixel, still_w by still_h of them in
	 * rows of still_pitch bytes, in the renderer's own mapped buffer -- which
	 * still_held says there is, the render thread's -- or, once the device
	 * that filled it has gone, in still_kept. still_scale is SDR white in
	 * the frame's unit (FnlOutputColor::sdr_scale), and in a PQ frame's
	 * nits still_white. [App::lock] */
	FnlAtomicU32 still;
	FnlAtomicBool still_want;
	bool still_held;
	const unsigned char *still_px;
	unsigned char *still_kept;
	size_t still_pitch;
	FnlPixelFormat still_fmt;
	int still_w, still_h;
	float still_scale, still_white;
	double fps_last_t;
	/* When the last --frame-times line was written, or its sums started
	 * again (FRAME_TIMES_WINDOW in frame.c). Render thread. */
	double fc_last_t;
	/* `presents` at the start of the window being measured: the rate counts
	 * presents, not loop turns. */
	uint64_t fps_presents;
	/* The frame rate is read over the last FPS_SPAN windows, not the one
	 * that closed: a window of a third of a second holds twenty frames at
	 * 60 Hz, and one more or less is 3 fps. The window's closes, oldest
	 * first, as (time,
	 * presents); the first is where the span restarted (fps_restart()).
	 * Render thread. */
	struct {
		double   t;
		uint64_t presents;
	} fps_pt[FPS_SPAN + 1];
	int fps_pt_n;
	/* The render thread's CPU seconds at the last close of the window, or
	 * negative where there is none to measure from, and the mean it makes
	 * of the CPU a frame takes (cost_turn_us's), seconds, 0 for none.
	 * Render thread. */
	double turn_cpu_t0, turn_cost;

	/* --frame-times: the phases that partition the loop between two
	 * consecutive turns. See DESIGN *Where the time actually goes*.
	 *
	 *   pace     the loop's own throttle
	 *   wait     blocked before recording, which the line splits in two:
	 *            fence    on the device's fences (App::device_block): the
	 *                     GPU behind
	 *            acquire  the rest: the swapchain's image or its frame-
	 *                     latency object, a presentation engine behind
	 *   record   building the command buffer; zero on a cached recording
	 *   submit   handing it to the queue
	 *   present  the present call itself
	 *
	 * The loop writes `pace` and the fence share, the renderer the rest.
	 * Summed over the reporting window, not smoothed. */
	bool frame_times;
	/* Whether this turn times its phases: --frame-times, or a caller's
	 * fnl_set_frame_stats(). The render thread's, set at the top of each
	 * turn; every site that reads the clock for either reads this. */
	bool timing;
	bool counting; /* and stats_on, for this turn */
	/* fnl_set_frame_stats(): whether to count, and whether ever counted
	 * (the getter's false before). `st` is the render thread's running
	 * totals, `pub_st` their copy under App::lock, once a frame. */
	FnlAtomicBool stats_on, stats_ever;
	FnlFrameStats st, pub_st;
	/* The last FRAME_RING drawn frames for fnl_frame_samples(), under
	 * App::lock: `ring_head` is where the next goes, `ring_n` how many are
	 * waiting, `ring_lost` how many were overwritten unread since the last
	 * drain. Pushed with the totals' publish, once a drawn frame. */
	FnlFrameSample ring[FRAME_RING];
	uint32_t ring_head, ring_n;
	uint64_t ring_lost;
	/* The loop has ended, so no frame waits for its GPU time any more
	 * (GPU_HOLD_FRAMES); cleared as the next starts. Under App::lock. */
	bool ring_done;
	/* The GPU times read this turn for the frames in the ring, folded in
	 * at the publish: the render thread's (app_gpu_time()). `gpu_timed`
	 * is whether the frame being drawn was timed (app_gpu_timed()). */
	struct {
		uint64_t index;
		float ms;
	} gpu_late[GPU_LATE_MAX];
	uint32_t gpu_late_n;
	bool gpu_timed;
	/* Which timed frames stay out of the GPU's mean (App::cost_counts
	 * false as they were drawn), in slot index % GPU_UNCOUNTED: the index
	 * and the word, compared whole, so a slot a later frame took or none
	 * wrote says "counts", as does an index no frame was timed at. Said
	 * when the frame is timed, since its time is read frames later, when
	 * cost_counts may say otherwise. Render thread. */
	struct {
		uint64_t index;
		bool uncounted;
	} gpu_uncounted[GPU_UNCOUNTED];
	/* The same for fnl_frame_shown(), from any thread the backend hears
	 * its display on (app_frame_shown()). */
	FnlFrameShown shown[FRAME_RING];
	uint32_t shown_head, shown_n;
	uint64_t shown_lost;
	/* Every frame shown, frame statistics on or off, and the longest step
	 * between two since the MCP port last asked (tool_process()): the
	 * pacing a client can read without turning the statistics on. */
	uint64_t shown_total;
	double   shown_last, shown_gap_max;
	/* The presents a swapchain numbered, newest at numbered_head - 1, and
	 * the number last stamped (app_present_numbered()). Render thread. */
	struct {
		uint32_t number;
		uint64_t index;
		double at;
	} numbered[16];
	uint32_t numbered_head, numbered_n;
	uint32_t number_stamped;
	double fc_wait, fc_record; /* this frame */
	double fc_submit, fc_present;
	double fc_pace_sum, fc_wait_sum; /* the window */
	double fc_fence_sum;
	double fc_record_sum, fc_submit_sum, fc_present_sum;
	double fc_draw_sum, fc_rebuild_sum;
	int fc_frames;
	/* Of those frames, how many found the device already finished when they
	 * began to wait on it -- what tells a busy GPU from a slow presentation
	 * engine, which `wait` alone cannot. */
	int fc_idle;
	/* FNL_COST_PARTS's sums (src/core/parts.c), NULL when off. Set before
	 * the render thread starts and freed after it is joined. */
	struct PartsState *parts;

	/* What the frame being drawn latched: the window's size in points and
	 * its scale in 120ths. */
	int draw_w, draw_h;
	int draw_scale120;
	/* The colour it latched with them, which the frame reports and the
	 * overlay's colour conversion reads. Render thread. */
	FnlOutputColor draw_color;
	/* The scene resolution this frame's objects were last *asked* for, in
	 * pixels, or SCENE_NATIVE. The request and not the answer: a device that
	 * refuses the target leaves scene_extent zero while this stays, which
	 * stops the render loop asking again on every frame. What exists is
	 * always scene_extent. */
	int draw_scene_w, draw_scene_h;
	/* The base (resolve-destination) size the frame's objects were last
	 * asked for, beside the render grid above: an SS change that kept the
	 * total render size the same still rebuilds the targets, and this is
	 * what says so. Render thread. */
	int draw_scene_base_w, draw_scene_base_h;
	/* The grab ring in effect for the frame being drawn, in points (see
	 * deco_margin). The swapchain is this much bigger than the window on
	 * every side, and window coordinates are offset by it. */
	int draw_margin;
	/* FNL_HIDE_DECOR: no titlebar, controls or outline is drawn, so a
	 * capture holds the presentable area alone. Geometry, the grab ring and
	 * hit tests are as before. */
	bool hide_deco;
	int applied_scale120;
	/* The window geometry and opaque region last committed, sent with the
	 * buffer they describe. */
	int applied_geo_w, applied_geo_h, applied_geo_m;
	/* The state of the configure last acked: what the compositor holds the
	 * geometry against until the next ack (app_surface_sync). */
	bool acked_fullscreen, acked_maximized;

	/* The claims this frame's on_overlay has made so far: filled by
	 * fnl_claim() and fnl_titlebar_claim(), swapped into pub_claims under
	 * App::lock when the callback returns, and cleared at the top of each
	 * frame's overlay. */
	FnlRect claims[CLAIMS_MAX];
	/* Which of those claims asked for the keyboard (fnl_claim_focus()), by
	 * the same index. A claim that did not is never the focus, and the focus
	 * that lands on one is the library's to move and the caller's to draw.
	 * Cleared with the list, or a claim that asked last frame would still be
	 * reachable this one. */
	bool claim_focus[CLAIMS_MAX];
	int claim_count;
	bool claim_overflow_warned;

	/* Whether on_gpu_created has been delivered and not yet answered by
	 * on_gpu_lost. It keeps the two strictly alternating when a recovery
	 * fails and the loss flag stays set. Render thread after fnl_run()
	 * starts it, main thread before and after -- every site is either side
	 * of the join. A device lost before the run was not handed over: the
	 * flag is set by the recovery's delivery, on the render thread
	 * (window_start()). */
	bool cb_gpu_created;
	/* Whether fnl_run() is on the main thread's stack, which alone writes
	 * and reads it. The outermost on_gpu_created and on_gpu_lost run
	 * there, so it is this and not the thread that refuses fnl_shutdown()
	 * and fnl_run() from either. */
	bool in_run;
	/* This window is being given back (app_teardown()): a backend that would
	 * put a frame of its own on an output only to have the console restored
	 * over it the same moment can leave the output as it stands. Set on the
	 * main thread before the renderer and the backend go. */
	bool tearing_down;

	/* ---- what every renderer has ------------------------------------ */

	/* Set when a call reports that what this frame was built on is gone:
	 * raised inside a frame and acted on at the top of the next one, where
	 * nothing is half-recorded (see recover_from_loss). The two differ only
	 * in whether the surface is replaced as well. */
	bool device_lost;
	bool surface_lost;
	/* Raised with surface_lost when the surface is replaced because the
	 * backend asked (FnlRendererVtbl::remake_surface), because the window
	 * is to be drawn in another colour, or because its PQ swapchain was
	 * refused, and not because it went: the same rebuild, said as what it is
	 * and not as an error. */
	bool surface_remake;

	/* The swapchain's size, and the scene's -- zero when the scene is drawn
	 * straight into the window. Both in pixels. `extent` is what a frame
	 * draws, from the image's top-left corner. */
	Extent extent;
	/* The render grid and the image it resolves into: equal unless
	 * supersampling is on, when scene_extent is the larger render target
	 * and scene_base the size of the scene image everything downstream --
	 * MLAA, TAAU, the fetch -- reads. Both zero when the scene is drawn
	 * straight into the window. Written by the renderer. */
	Extent scene_extent;
	Extent scene_base;
	/* Where the window shows the top-left `extent` of a larger image, the
	 * image's size, and zero where the image is `extent`: kept across the
	 * sizes of a drag and made again when the window outgrows it (DESIGN
	 * *A swapchain larger than the window*). Written by the renderer.
	 * The backend reads it where it crops, and the frame loop's settle
	 * reads it either way; both on the render thread. `buffer_crops`,
	 * set by the backend at open and not changed, is Wayland's viewport.
	 * A renderer also writes `buffer` where Win32's DXGI shows a buffer
	 * from its corner, and where an X11 Vulkan swapchain presents one to one
	 * from its corner. */
	Extent buffer;
	bool buffer_crops;
	/* When the size, scale or margin last changed (swapchain_adopt()), and
	 * whether the rebuild that makes a larger image the window's own size
	 * has been asked since: once a size, so an image that cannot be made
	 * so is not asked for every frame. Render thread. */
	double size_at;
	bool buffer_settled;

	/* True when the target holds linear light, which is what the palette's
	 * conversion, the overlay's push constants and the text shader turn on --
	 * whether the hardware encodes on write, as it does for an _SRGB target,
	 * or the values are float and stay as written. False on an 8-bit UNORM
	 * target, where the shader encodes and the palette passes through. */
	bool linear_target;

	/* The overlay palette, converted once for that blend space. */
	float pal[COL_COUNT][4];

	/* ---- the overlay's instance streams ------------------------------
	 * Written by src/core/overlay.c, which names no graphics API. The
	 * renderer supplies the pointers, each of them memory the CPU may write
	 * while the device reads what was submitted last.
	 *
	 * `*_map` is null whenever there is nothing to append into, and every
	 * appender checks it: drawing before a device exists, or after one is
	 * lost, is a no-op.
	 *
	 * `*_count` is what has been appended this frame, `*_drawn` what has
	 * already been issued. A flush draws the difference and moves drawn up to
	 * count. */

	/* Whether a recording is open, i.e. whether ovl_img and text_img name an
	 * arena it is safe to write. Set by overlay_begin() and cleared by
	 * overlay_end(). Every appender is gated on it: outside a recording the
	 * two still name the image the *previous* recording used, whose command
	 * buffer may be executing. */
	bool overlay_open;

	/* The boxes of pixels the recording's overlay draws on, x0, y0
	 * inclusive and x1, y1 exclusive, ink_n of them: every appender adds
	 * what it draws, before any scissor narrows that, to a box that holds
	 * it already, a new one, or once there are INK_BOXES the one it grows
	 * least. Reset by overlay_begin(). Read once the recording is done by a
	 * renderer that keeps what is under the overlay from frame to frame
	 * (the Vulkan renderer's FNL_TARGET_TRANSFER), to know what it no
	 * longer does. */
	int ink[INK_BOXES][4];
	int ink_n;

	/* Whether fnl_overlay_clip() has narrowed the scissor and not put it
	 * back. A clip is command state and would reach every later draw of the
	 * frame, so draw_overlay() takes it back when on_overlay returns. */
	bool overlay_clipped;
	/* Whether the clip in force lies wholly off the image, so that nothing
	 * under it can show: every appender a clip reaches refuses while it is
	 * set. A flag and not a scissor of no size, which each renderer would
	 * have to be trusted with. Taken back where the clip is. */
	bool overlay_void;

	int font_si; /* baked scale index, or -1 */
	int font_atlas_w, font_atlas_h;
	/* The program's own characters (glyph_atlas.c): the atlas's last rows,
	 * which `font_atlas_h` counts, or 0; what is in them, NULL until some
	 * are; whether the room was refused for this atlas; and the generation
	 * the last turn saw. */
	int glyph_rows;
	struct GlyphAtlas *glyphs;
	bool     glyph_refused;
	uint32_t glyph_gen;

	GlyphInstance *text_map[OVERLAY_MAX_IMAGES];
	uint32_t text_count; /* glyphs appended this recording */
	uint32_t text_drawn; /* of those, issued by text_end() */
	uint32_t text_img;   /* which buffer that is going into */

	unsigned char *ovl_map[OVERLAY_MAX_IMAGES];
	uint32_t rect_count, rect_drawn;
	uint32_t shape_count, shape_drawn;
	uint32_t ovl_img;
	/* Debug: fnl_overlay_rect() was handed an alpha below one, which it
	 * writes as a hole and not a wash, and has said so once. */
	bool ovl_alpha_said;

	/* ---- shared: under App::lock -------------------------------------- */
	FNL_ALIGNAS(64) FnlMutex lock;
	/* Whether the render thread is inside rest_wait()'s wait: written under
	 * `lock`, so a publisher that holds it can tell a signal has a taker.
	 * The per-motion publishes (reticle, hover) signal only then; the late-
	 * latch hold and every other wait on `cond` ignore them anyway, and each
	 * was a futex wake and a context switch per report. */
	bool rest_waiting;
	FnlCond cond;
	int want_w, want_h;
	int want_scale120;
	/* The colour the renderer resolved for this window, and how far above
	 * SDR white its output can go: written under the lock by the renderer
	 * when it builds the swapchain (app_publish_color), and its peak again
	 * by a backend that learns the display's headroom (app_publish_peak,
	 * Cocoa's screen). The render thread latches it once a frame. */
	FnlOutputColor pub_color;
	/* The cd/m² SDR white is encoded at in a PQ frame: PQ_WHITE_NITS, but
	 * where PQ is shown as it stands and the desktop's white is another,
	 * which is Windows. The render thread's. */
	float pq_white;
	/* What the output says of itself (fnl_output_hdr()), under the lock
	 * likewise and whole each time: the backend's to publish, or a
	 * renderer's where the system is asked through its API. `offered`
	 * alone is the renderer's everywhere (app_publish_hdr_offered()).
	 * Zeroed is all unknown but the figures, which app_output_hdr_unknown()
	 * sets at the window's birth. */
	FnlOutputHdr pub_hdr;
	uint32_t hdr_gen; /* counts the changes, for the event's diff */
	/* The display's own headroom above SDR white, 1.0 where none is known:
	 * the capability, published by whoever can ask the system. pub_color's
	 * peak is this while an HDR space is in force and 1.0 while SDR is. */
	float display_peak;
	/* Whether the colour has been said in the log yet: the first publish is
	 * always a line, since SDR is the zeroed state and "srgb" moving to
	 * "srgb" is not a move. */
	bool color_said;
	/* Whether the headroom above was given by somebody who knows the
	 * display, rather than defaulted; app_publish_peak_default() fills in
	 * only when it was not. */
	bool display_peak_said;
	bool quit;
	/* An event has been posted since the render thread last came to rest:
	 * set without App::lock by every post (an input burst must not queue
	 * there per event), cleared by rest_wait() under the lock, which then
	 * draws rather than waits -- so a post between the turn's event check
	 * and the wait is not a wake lost for a display period. The first post
	 * of a batch, the one that finds it clear, takes the lock and signals;
	 * the rest of the batch only set it. */
	FnlAtomicBool ev_wake;
	Zone hovered_button;

	/* The newest configure the compositor has sent, and whether it is still
	 * unanswered. The ack is deferred to the frame that actually commits a
	 * buffer of that size (see surface_ack_configure), so the compositor's
	 * resize handshake stays in step with what is on screen. */
	uint32_t cfg_serial;
	bool cfg_pending;
	/* Latched by the render thread together with want_w/want_h, so a frame's
	 * decoration state always matches the size it is drawn at. */
	bool want_fullscreen;
	bool want_active; /* has the keyboard focus */
	bool want_maximized;
	/* Names of the outputs the surface currently covers, the one whose scale
	 * is being followed first. Published for the status line. */
	char want_output[OUTPUT_NAME_MAX];
	int want_out_w_pt, want_out_h_pt;
	/* The output's refresh in millihertz and how wide the window's pixels are
	 * shown, published under this lock beside the size (app_publish_refresh(),
	 * app_publish_pixel_aspect()) so a frame latches all three together and
	 * one change is one FNL_EVENT_OUTPUT. */
	unsigned want_out_mhz;
	float want_pixel_aspect;
	/* The followed output's own mode in pixels, where the backend knows it
	 * apart from the room above -- Wayland, whose room is the compositor's
	 * bounds for the window, which may be another output's -- and 0 by 0
	 * where not. Published with the name (app_publish_output_mode()), so
	 * the two are never read a pair apart; what rank.c names a display
	 * by. */
	int want_out_mode_w, want_out_mode_h;
	/* A window server's monitors and the one the window is on, as its
	 * backend last published them (app_publish_outputs()); what
	 * backend_published_outputs() answers. KMS keeps its own. */
	char out_names[OUTPUTS_MAX][OUTPUT_NAME_MAX];
	int out_count, out_current;
	/* Bumped, under the lock, when the *names* in that list change -- not
	 * when the window merely moves between them, which is
	 * FNL_EVENT_OUTPUT's. events_post_state() diffs it into
	 * FNL_EVENT_OUTPUT_LIST. */
	uint32_t out_list_gen;
	bool want_captured;
	int want_cursor_x, want_cursor_y;
	/* The scene size fnl_set_scene_size_px() asked for. The render thread
	 * turns the pair into draw_scene_* once it knows the area it has to fit
	 * (see scene_pin_applies). Under the lock rather than two atomics: a
	 * width latched with a stale height is an image nobody asked for. Not
	 * the budget's size, which the render thread makes from the area it
	 * latched and bud_scale; the pair is put to 0 as the budget begins. */
	int want_scene_w, want_scene_h;
	/* The scene's motion since the frame before it, in pixels of the scene, as
	 * fnl_set_scene_motion_px() set it. Under the lock and as a pair, for the
	 * reason above: a vector latched with half of another is a reprojection
	 * that points the wrong way. */
	float want_motion_x, want_motion_y;
	/* The render thread's: what takes that pair to pixels of the base image
	 * for this frame, zero where no resolve reads it, and whether the
	 * frame's own on_record gave it -- app_scene_motion() then answers with
	 * it, the draw state having latched the one before. */
	float motion_sx, motion_sy;
	bool motion_recorded;
	/* Bumped by fnl_invalidate(), latched into FnlDrawState::user_gen. Under
	 * the lock with want_draw_at, which a bump spends, and rest_waiting,
	 * which says whether to signal: a lost bump is a stale frame. */
	uint32_t want_user_gen;
	/* Bumped by every publish that can change the display the window is on:
	 * a size, a mode, an output, or a refresh rate. What app_rank_tick() reads
	 * instead of re-deriving the display through the backend every turn, so a
	 * mode switch that keeps the size moves it too. Atomic and not under the
	 * lock: the publishes are the pump's and the backend's, the tick is the
	 * render thread's, and app_publish_refresh() takes no lock to sit in
	 * (display_gen_bump()). */
	FnlAtomicU32 display_gen;
	/* The GPU list's stamp, for a change no display fact carries: bumped by
	 * every merge of the list (gpu_merge(), gpu_span_clear()). Atomic for
	 * display_gen's reason -- the listing thread merges -- and read by the
	 * tick as the second half of its gate (gpu_list_gen_bump()). */
	FnlAtomicU32 gpu_list_gen;
	/* The images the caller made, newest first (fnl_image_create()). The
	 * render thread's list, walked at fnl_shutdown() for what is left. */
	struct FnlImage *images;
	/* The bar's picture of the program's icon: App::bar_icon, the render
	 * thread's reference to App::icon_set, latched by latch_take(), and the
	 * image made from the set bar_icon_gen names at bar_icon_w by
	 * bar_icon_h pixels, on the list above as a caller's would be, so a
	 * device loss or a move to another renderer uploads it again with the
	 * rest. NULL where there is no icon, or the renderer draws no image. */
	AppIcon *bar_icon;
	struct FnlImage *bar_icon_img;
	uint32_t bar_icon_gen;
	int bar_icon_w, bar_icon_h;

	/* The posts fnl_post() queued: run by app_post_drain() at the top of a
	 * turn, on the render thread, so a worker's state reaches the callbacks
	 * without a lock of the caller's. Under App::lock, the caller's threads
	 * writing and the render thread taking the lot. */
	struct AppPost post[APP_POST_MAX];
	int post_n;

	/* fnl_invalidate_in(): when the next frame may be drawn even though
	 * nothing moved, in now_seconds()'s base, or 0 for none. Under the lock
	 * with the counter it spends -- the render thread takes it at the top of a
	 * turn (src/core/frame.c) and rest_wait() does not wait past it. */
	double want_draw_at;
	/* The antialiasing mode the caller asked for (fnl_set_antialias()),
	 * and the one in force: aa_asked as far as the device drawing now can
	 * take it, worked out again at every device build (app_aa_settle()),
	 * so a move to a GPU without FSAA drops it and a move back puts it
	 * back. want_aa is what the frame latches, and what fnl_antialias()
	 * reports unless the renderer refused it at this size: aa_refused is
	 * that mode (FNL_AA_NONE for none), written by the render thread as it
	 * builds the mode's images (app_aa_refused()), beside the mode it
	 * answered for and whether that answer is still owed (AA_* in
	 * api_state.c). A refusal is the size's, so want_aa is kept and a size
	 * that fits draws the mode again. */
	FnlAntialias aa_asked;
	FnlAntialias want_aa;
	FnlAtomicU32 aa_refused;
	/* Supersampling (fnl_set_supersample()): the linear percent the render
	 * grid is enlarged by, 100 for off, held as FNL_SS_PCT_MIN to
	 * FNL_SS_PCT_MAX. Atomic for fnl_supersample() [any] and aa_resolve();
	 * written under the lock together with the antialias mode it settles. */
	FnlAtomicU32 ss_pct;
	/* A change that has to be answered by the next frame rather than by the
	 * next invitation to draw: a configure that changed the toplevel's states,
	 * a surface to be made again, and, where nothing invites frames, the
	 * focus, a hover or a capture. Cleared by the render thread as it takes the
	 * change on; such a frame is never paced -- see frame.c. */
	bool want_urgent;

	/* When the last invitation to draw arrived, and 0 until the first one
	 * ever does: a compositor that sends none cannot be told apart from one
	 * that has stopped, so until then the render thread keeps drawing (see
	 * frame.c). Written only by a backend that invites. */
	double frame_cb_at;

	/* ---- the window as an [any]-thread caller sees it ----------------------
	 * The [any] getters may not read the fields their answers derive from:
	 * App::extent, draw_scale120 and draw_margin are the render thread's and
	 * is_fullscreen is the pump's. So the render thread computes the lot once
	 * a frame and publishes it here under App::lock. What comes back
	 * describes the frame that was last *built*, and is consistent with
	 * itself.
	 *
	 * Points, except the four named _px. */
	int pub_win_w, pub_win_h;
	/* Whether the window is on screen -- shown, and neither covered nor
	 * minimized -- as of the frame the rest of these describe, and why not
	 * (FnlHiddenReason, FNL_HIDDEN_NONE on screen). The render thread parks
	 * a covered window and draws nothing, so a caller cannot tell that from
	 * frames that stop: fnl_is_shown() and fnl_hidden_reason() read this. */
	FnlAtomicU32 pub_hidden;
	int pub_cx, pub_cy, pub_cw, pub_ch;
	int pub_area_w_px, pub_area_h_px;
	/* The area's corner from the window's, the ring excluded, in pixels as
	 * the frame drew it (fnl_content_origin_px()). */
	int pub_area_x_px, pub_area_y_px;
	int pub_scene_w, pub_scene_h;
	int pub_scale120;
	/* The output the window is on, in logical points. Published because the
	 * titlebar controls filter their size list against it from *both*
	 * threads, and the two have to filter to the same list. */
	int pub_out_w_pt, pub_out_h_pt;
	bool pub_csd;
	/* The titlebar band the published figures were measured against, in
	 * points -- 0 in fullscreen. */
	int pub_bar_h;
	/* App::presents as the frame these describe left it, for the MCP port's
	 * `process` tool: the counter itself is the render thread's, and the
	 * port reads it from a thread of its own. Written in latch_take() under
	 * this lock, so the reader takes the lock it was published under. */
	uint64_t pub_presents;

	/* What the caller claimed, in a bar of its own or in the presentable
	 * area, published for the input thread's hit test (deco_claim_at() in
	 * decor.c). Swapped in under the lock each frame from the list
	 * on_overlay declared, so a control is hit-testable exactly where the
	 * frame that declared it drew it. */
	FnlRect pub_claims[CLAIMS_MAX];
	/* Which of the published claims asked for the keyboard, and the count
	 * they were published with: the pump's Tab walk (claim_focus_step())
	 * tests these against the list the render thread published last frame. */
	bool pub_claim_focus[CLAIMS_MAX];
	int pub_claim_count;
	/* The same count, atomic for the input path: a motion over the content
	 * asks whether anything was claimed, and a window that claims nothing
	 * -- the common case -- must not take the lock to be told so. Written
	 * with pub_claims, under the same lock (draw.c). */
	FnlAtomicU32 pub_claim_any;

	/* ---- what the pump has been asked to do ------------------------------
	 * The knobs that reach into the window server do not act where they are
	 * called: they record here and app_drain_requests() spends them on the
	 * pump's thread, which is what makes them [any]. Each flag is *latest
	 * wins*, not a queue. */
	PendingReq req;
	/* A size asked for beside a request to leave fullscreen or maximized,
	 * where the state flips only as the server answers (Wayland, X11 under
	 * a manager) and app_request_size() would read the old one: kept until
	 * a drain finds the state left, or SIZE_OWED_S after the ask, and dropped
	 * by another size or a request to enter either state. "Beside" is
	 * within SIZE_OWED_S of the leave (size_leave_at), the same drain or a
	 * later one. Pump thread. */
	bool   size_owed;
	int    size_owed_w, size_owed_h;
	double size_owed_at, size_leave_at;
	/* The last shape fnl_set_cursor() was given, under the same lock. Not
	 * App::cursor, which is the pump's copy and one drain behind. */
	FnlCursor cursor_asked;
	/* The last state fnl_set_cursor_hidden() was given, under the same
	 * lock, the pump's copy one drain behind. */
	bool cursor_hidden_asked;
	/* The image fnl_set_cursor_image() was last given, as a hash of its
	 * pixels and figures (0 for none), and the copy on its way to the pump,
	 * which the drain takes as App::cursor_image. */
	uint64_t cursor_image_asked;
	CursorImage *cursor_image_pending;
	/* The set fnl_set_icon() was last given, as a hash of its pictures (0
	 * for none), and the set itself, App's reference, which the drain and the
	 * frame's latch each take one of their own to. `icon_gens` numbers the
	 * sets (AppIcon::gen). */
	uint64_t icon_asked;
	AppIcon *icon_set;
	uint32_t icon_gens;
	/* What fnl_clipboard_set() was given, on its way to the pump, which
	 * takes it as clip_out when it drains the request. */
	char *clip_pending;

	/* The device's name, written by pick_device() -- on the main thread at
	 * startup and on the *render* thread when loss recovery re-picks a
	 * device. fnl_gpu_name() is [any], so it hands back a copy taken under
	 * App::lock, never a pointer into this buffer: a longer name written
	 * over a shorter one is unterminated for an interval. */
	char gpu_name[GPU_NAME_MAX];
	/* The GPUs the renderer found when it last picked one, how many, and the
	 * one in use, -1 before there is any (app_gpu_list_publish()). All
	 * written by the renderer's pick, on the thread that builds the device.
	 * gpu_req is fnl_request_gpu()'s wish, the index plus one and 0 for
	 * none, and gpu_req_entry the entry it named then, spent by the render
	 * loop (gpu_switch_owed()): the list may grow before it is, as the
	 * other renderers' GPUs are listed, and the entry is found again. */
	GpuEntry gpu_list[GPU_LIST_MAX];
	int gpu_list_n;
	int gpu_list_cur;
	int gpu_req;
	GpuEntry gpu_req_entry;
	/* The list as the renderers it spans gave it: gpu_span[0] the one the
	 * window started with, then each other the caller has a scene for, in
	 * the order fnl_init() tries them; gpu_part[k] the GPUs gpu_span[k]
	 * lists, its own pick's for the one drawing and list_gpus()'s for the
	 * rest. gpu_list is their run end to end, then the moves to another
	 * kernel driver, each of which may trade places with its renderer's
	 * row of the GPU (GpuEntry::slot, app_gpu_driver_entries()). The
	 * others' parts are empty until they are listed, once, after the first
	 * frame
	 * (app_gpu_list_others()). gpu_part_cur is the GPU in use in the part
	 * of the renderer drawing; gpu_spans whether the caller has a scene
	 * for more than one, known before the first build, which the
	 * inventory lines say. */
	const FnlRendererVtbl *gpu_span[GPU_SPAN_MAX];
	int gpu_span_n;
	GpuEntry gpu_part[GPU_SPAN_MAX][GPU_LIST_MAX];
	int gpu_part_n[GPU_SPAN_MAX];
	int gpu_part_cur;
	bool gpu_spans;

	/* ---- shared: atomics -----------------------------------------------
	 * Guarded by nothing but compiler.h's shim. Grouped by who stores: the
	 * pump, a caller on any thread, the render thread.
	 *
	 * No cache line of their own, and none between the groups: each is read
	 * by the thread that does not store it, so a boundary would move the
	 * sharing rather than remove it, and the stores are per key, per
	 * rebuild or once a COST_WINDOW -- titlebar_reserved apart, which the
	 * pump's hit test reads anyway. gpu_name above, written once per
	 * device, keeps them clear of the busy fields under App::lock. */

	/* Every held key, a bit per FnlKey. Stored by the pump only, which is
	 * what lets a set bit be a load and a store rather than an atomic OR. */
	FnlAtomicU32 keys_held[KEY_HELD_WORDS];

	/* The titlebar controls, owned by src/core/controls.c. The pump writes
	 * them from a press and the render thread reads them to draw;
	 * fnl_invalidate() carries the "something moved" edge.
	 *
	 * ctl_pin_* is the size the drop-down last picked, in pixels of the
	 * presentable area. It survives the checkbox being unticked, so
	 * re-ticking it spends the same size. ctl_check is the scaling box's
	 * tick; the vsync box's entry is unused, since it shows the knob
	 * itself (ctl_ticked()). */
	FnlAtomicBool ctl_check[CTL_CHECK_COUNT];
	FnlAtomicU32 ctl_pin_w, ctl_pin_h;
	/* Which drop-down is open: none, the size box, the output box or the
	 * GPU box or the antialiasing box (CTL_SHUT, CTL_OPEN_SIZE,
	 * CTL_OPEN_OUTPUT, CTL_OPEN_GPU, CTL_OPEN_AA in controls.c). */
	FnlAtomicU32 ctl_combo_open;
	/* The row under the pointer, plus one, so that zero is "none". */
	FnlAtomicU32 ctl_combo_hover1;
	/* The open list as the last frame drew it, for the hover alone
	 * (controls.c's ctl_motion()): which list and at what window width, 0
	 * where none is drawn; its left edge and width; its top and its rows --
	 * each pair 16 bits a half. Written by the render thread, the key last.
	 * A press builds the rows to act on (ctl_popup_hit()). */
	FnlAtomicU32 ctl_pop_key, ctl_pop_xw, ctl_pop_yn;
	/* The frame-rate spin box: the digits being typed while it has the
	 * keyboard, whether the next digit starts a new number (the field is
	 * fresh when it is focused), and whether it has the keyboard at all.
	 * The pump writes them from the input it routes; the frame draws from
	 * them. The cap itself is `fps_cap_mhz`, which the box leaves alone
	 * while vsync is on: the display names the refresh then, and the cap
	 * is what turning vsync off comes back to. */
	FnlAtomicU32 ctl_fps_edit;
	FnlAtomicBool ctl_fps_focus, ctl_fps_fresh;
	/* A smooth wheel's notches not yet summed to a whole one, which steps
	 * the box (ctl_scroll()). The pump's alone, as the scroll events are. */
	double ctl_fps_wheel;

	/* The refresh rate of the monitor the window is on, in millihertz, as
	 * its window server reports the mode; zero where it reports none. The
	 * pump writes it and the render thread's spacing reads it: a measured
	 * period shorter than one refresh is a loop nothing throttles (see
	 * pace_period() in frame.c). */
	FnlAtomicU32 out_refresh_mhz;

	/* Set by the pump when the window is asked to close, and by
	 * fnl_quit(). */
	FnlAtomicBool should_close;

	/* How wide a run of the titlebar the caller has asked for, in logical
	 * points; 0 for none. Stored by fnl_titlebar_reserve() and read by the
	 * pump's hit test; the rectangle is recomputed on both sides from this
	 * and the window width. */
	FnlAtomicU32 titlebar_reserved;
	/* Off unless FNL_VSYNC says otherwise at fnl_init(); fnl_set_vsync()
	 * and the titlebar's box store it after, which is why it is atomic. */
	FnlAtomicBool vsync;
	/* FnlAspect, FnlOverscan and FnlRates in force: the environment's at
	 * fnl_init(), then fnl_set_aspect(), fnl_set_overscan() and
	 * fnl_set_rates()'s, which also record a request (PendingReq::fit) the
	 * pump spends on the backend. */
	FnlAtomicU32 aspect_fit, overscan_fit, rates_fit;
	/* The frame rate cap, in millihertz, for a frame drawn without vsync;
	 * 0 for none. fnl_init() sets it from the environment, and
	 * fnl_set_max_fps() and the titlebar's spin box change it live; the
	 * render thread reads it and keeps `cap_at`, when the last such frame
	 * was let go (frame_cap_wait()).
	 * Millihertz rather than a period so the box's whole number and
	 * FNL_MAX_FPS's fraction name the same figure, and 64 bits so that
	 * fnl_set_max_fps() keeps every 32-bit figure in hertz exactly. */
	FnlAtomicU64 fps_cap_mhz;
	double cap_at;
	/* fnl_set_cost_sampling()'s: a window at rest draws a frame every
	 * COST_WINDOW, to keep the cost figures measured. And the MCP port's own
	 * (`state`'s `live`), a switch apart so that a client going leaves the
	 * program's as it was. Read together (app_cost_sampling()). */
	FnlAtomicBool cost_sampling;
	FnlAtomicBool cost_sampling_mcp;
	/* fnl_set_metrics_panel()'s. */
	FnlAtomicBool metrics_shown;
	/* What each FnlAction is bound to, one word apiece: the key in the low
	 * half, the FNL_MOD_* mask in the high (binding.c). Set from the
	 * descriptor and by fnl_set_binding() from any thread, read by
	 * app_key() on the pump. */
	FnlAtomicU32 bindings[FNL_ACTION_COUNT];
	/* The process's figures the panel shows, as the draw state takes them
	 * (METRICS_UNKNOWN where none; met_threads is the live count in
	 * metrics.c); when the last sample was taken, 0 before the first; and
	 * what the two shares are measured from: the process's CPU seconds
	 * and a monotonic clock at the last sample,
	 * met_cpu_s negative where there is none, and the GPU's seconds on
	 * every frame read so far (app_gpu_time(), counted or not) and the
	 * clock at the last sample, met_gpu_at 0 where there is none.
	 * Render thread's. */
	uint32_t met_cpu_pm, met_ram_mib, met_vram_mib, met_gpu_pm, met_threads;
	double met_at, met_cpu_s, met_wall_s;
	/* Whether the last frame drew the panel: one shown that the window
	 * cannot hold whole is not drawn, and is not sampled either -- the
	 * process's figures, read a second for nobody (app_metrics_sample()).
	 * Render thread's. */
	bool met_fits;
	/* The process's CPU, of one core, and memory, asked for by something
	 * other than the panel -- the MCP port's `process` tool -- with a clock
	 * of their own, so one does not take the other's reading
	 * (app_process_sample()). The MCP port's thread alone, which is the one
	 * that asks: nothing else reads or writes them, and asking them of a
	 * syscall needs no turn of the pump. */
	uint32_t pp_cpu_pm, pp_ram_mib;
	double   pp_at, pp_cpu_s, pp_wall_s;
	double met_gpu_s, met_gpu_base, met_gpu_at;
	/* fnl_set_transition_ms()'s: how long the veil takes to come down
	 * ahead of a move and to lift after it, in milliseconds; 0 is none
	 * that way. VEIL_MS until a caller says, and one figure for both. */
	FnlAtomicU32 veil_out_ms, veil_in_ms;
	/* fnl_set_text_input(); read by the pump as each key arrives. */
	FnlAtomicBool text_input;
	/* Whether the backend shows fnl_set_cursor_image()'s picture: written by
	 * the pump when it learns, read by the call on any thread. */
	FnlAtomicBool cursor_image_ok;
	/* fnl_set_text_rect_pt(), as four words and a flag saying they were ever
	 * written. Read and written under text_lock, all four at once: a
	 * rectangle made of two calls would put somebody else's popup nowhere
	 * the caret has been. */
	FnlAtomicU32 text_rect[4];
	FnlAtomicBool text_rect_set;
	/* Whether the scene's animation clock runs. On by default; stopped by
	 * F2, a still window re-records nothing (see FnlDrawState::scene_time). */
	FnlAtomicBool scene_motion;

	/* The largest buffer this device will allocate for the surface, or zero
	 * until there is a device to ask. It bounds the *scale* rather than the
	 * buffer (see clamp_device_scale120). The render thread republishes it on
	 * every rebuild and the pump reads it; a reader one build stale resolves
	 * the scale the way it did a moment ago. */
	FnlAtomicU32 max_extent_w, max_extent_h;

	/* What FSAA multisamples at, as a renderer-specific sample count: the best
	 * the device will give for both colour and depth, or the one-sample
	 * value when it will give neither. Written on the main thread before the
	 * render thread exists, and by the render thread when loss recovery
	 * re-picks a device; read by the pump. */
	FnlAtomicU32 msaa_samples;
	/* App::gpu_list_n again, for the titlebar's run: its width is the
	 * floor's, and deco_min_window() is read with App::lock already held
	 * (ctl_env()). Written with the list (app_gpu_list_publish()). */
	FnlAtomicU32 gpu_count;
	/* App::renderer, for any thread but the render thread: stored where
	 * that is written, before the render thread starts and by it at a
	 * move to another renderer (renderer_any()). */
	FnlAtomicPtr renderer_pub;

	/* The mode the swapchain that exists was built with, in the renderer's
	 * own terms: the renderer sets it on the render thread at every
	 * rebuild while fnl_present_mode() reads it from [any], through
	 * FnlRendererVtbl::present_mode_name. On Vulkan it is a
	 * VkPresentModeKHR (vk_present_mode()); on Direct3D 12 and
	 * Metal the swap interval vsync asks for, 1 waiting for the vertical
	 * blank and 0 not. Core never reads it as
	 * either: it goes back to the renderer through present_mode_name and
	 * present_mode_matches, and one renderer's value means nothing to
	 * another's. */
	FnlAtomicU32 present_mode;
	/* Presents per second, as fnl_fps() reports it from [any]; the render
	 * thread recomputes it once an FPS_WINDOW (frame.c). */
	FnlAtomicU32 fps_display;
	/* What a drawn frame costs, in microseconds, as fnl_frame_gpu_ms() and
	 * fnl_frame_cpu_ms() report it from [any] and the draw state latches
	 * it; COST_UNKNOWN before there is a figure. Written when published
	 * (app_cost_publish()), not at every frame. The GPU's raw sample is a
	 * renderer's, counted, so the render thread folds each into the mean
	 * once (app_frame_cost(), app_cost_poll()). */
	/* Whether the Vulkan instance was made with Khronos' validation layer
	 * (FNL_VK_VALIDATION=1, device.c): the renderer's fact, published where
	 * the MCP port can read it from its own thread, a checker round having
	 * proved the layer loaded from the process's mappings until now. */
	FnlAtomicBool vk_layer;
	FnlAtomicU32 cost_gpu_us;
	FnlAtomicU32 cost_cpu_us;
	FnlAtomicU32 cost_turn_us;
	/* What fnl_input_latency_ms() reports, in microseconds, and the draw
	 * state latches; COST_UNKNOWN before an input has reached the caller.
	 * Written when published, as the two above are. */
	FnlAtomicU32 input_lat_us;
	/* How many times the machine has come back from a sleep, counted on the
	 * pump thread (app_resumed()) and read by the render thread against
	 * resumes_seen. */
	FnlAtomicU32 resumes;
	/* How many times the backend has asked for its surface to be made
	 * again (app_surface_remake()), against surface_remakes_seen. */
	FnlAtomicU32 surface_remakes;
	/* [render] Set by a backend's frame_cancel() that found the present
	 * it is told to take back answered already by the server -- shown,
	 * though the graphics API said it was refused (NVIDIA's out-of-date
	 * present on X11) -- and spent by app_frame_take_back(). */
	bool present_answered_anyway;
	/* [render] Bumped each time the graphics API starts numbering its
	 * presents afresh -- a Vulkan swapchain made (swapchain_make()) -- for
	 * a backend that ties a server's answer to its frame by that number
	 * (X11's Present, x11_frame_request()). */
	uint32_t present_chain;

	/* ---- the event queue -----------------------------------------------
	 * A ring and its own mutex. src/core/events.c owns both; nothing else
	 * may touch these.
	 *
	 * ev_lock is deliberately not App::lock, which is held across the
	 * frame's whole latch: an input burst must not wait behind the render
	 * thread's turn.
	 *
	 * The lock and the indices start a cache line of their own, ahead of the
	 * ring: the pump takes the lock per event, and the atomics before it are
	 * stored by the render thread. */
	FNL_ALIGNAS(64) FnlMutex ev_lock;
	int ev_head, ev_tail;
	unsigned ev_lost;
	/* A clipboard answer's event was dropped with the rest of a gap: the
	 * text is kept (clip_in), so the event is owed and delivered once the
	 * ring is drained, after FNL_EVENT_LOST. */
	bool ev_clip_owed;
	/* FNL_EVENT_IMAGE_LOST likewise: one, however many were dropped. */
	bool ev_image_owed;
	/* FNL_EVENT_SCREENSHOT likewise, as it was posted. */
	bool ev_still_owed;
	FnlScreenshotEvent ev_still;
	/* And the pads that came or went in a gap, a bit a slot: nothing else
	 * says so again (pads_owed_next()). */
	uint32_t ev_pads_come, ev_pads_gone;
	FnlEvent ev_ring[EVENT_QUEUE_MAX];
	/* Each slot's inputs as fnl_input_latency_ms() counts them: how many
	 * the event carries -- more than one where motion coalesced, none for
	 * a notification or a repeat -- how many of those by a stamp of the
	 * server's or the device's, the sum of when each was made and the
	 * oldest, on FnlEvent::time's clock. And what handing them over has
	 * added up since the figure was last published: the latencies' sum,
	 * the longest, how many and how many stamped. */
	EvBorn ev_born[EVENT_QUEUE_MAX];
	/* The flags of the last pen reading queued, for EvBorn::edge. */
	uint32_t ev_pen_last;
	double lat_sum, lat_worst;
	uint32_t lat_n, lat_stamped;

	/* ---- shared: under text_lock ---------------------------------------
	 * The strings too long for an event, and the lock that is theirs alone:
	 * a paste of a megabyte should sit behind neither App::lock nor ev_lock.
	 * Taken at typing rate at most, so it is not given a line of its own.
	 *
	 *   compose   the composition, as last reported
	 *   clip_in   the last answer a clipboard request got */
	FnlMutex text_lock;
	char compose[COMPOSE_MAX];
	char *clip_in;
	size_t clip_in_len;
};

/* ---- inline helpers --------------------------------------------------------
 * The pure ones first; those that read an App say whose fields they read. */

/* Whether the renderer has a render grid larger than the scene image it
 * resolves into: both extents non-zero and unequal. The renderer writes the
 * pair; every reader on the render thread uses this. */
static inline bool scene_supersampled(const App *a)
{
	return a->scene_extent.w > 0 &&
		   (a->scene_extent.w != a->scene_base.w ||
			a->scene_extent.h != a->scene_base.h);
}

/* A logical-point figure, held inside OVERLAY_COORD_MAX. Clamped rather than
 * refused: everything past the framebuffer is clipped away anyway. */
static inline int clamp_pt(int v)
{
	if (v > OVERLAY_COORD_MAX)
		return OVERLAY_COORD_MAX;
	if (v < -OVERLAY_COORD_MAX)
		return -OVERLAY_COORD_MAX;
	return v;
}

/* A surface scale, held inside SCALE120_MIN..SCALE120_MAX. */
static inline int clamp_scale120(int s120)
{
	if (s120 < SCALE120_MIN)
		return SCALE120_MIN;
	if (s120 > SCALE120_MAX)
		return SCALE120_MAX;
	return s120;
}

/* The display stamp moved on: a publish changed the size, the mode, the
 * output, the refresh rate or the outputs' list, so app_rank_tick() derives
 * the display again on its next turn instead of keeping the one it has. Atomic
 * because the two sides are on different threads -- see App::display_gen. */
static inline void display_gen_bump(App *a)
{
	/* After the facts are written, never before: a tick that sees the stamp
	 * move and reads the old facts records them as the new display's. An
	 * add, since a backend's thread and the pump both publish. */
	fnl_atomic_add_u32(&a->display_gen, 1u);
}

/* The GPU list changed: an entry joined or left, or the list was ordered
 * again, with no display fact to say so. app_rank_tick()'s other gate. */
static inline void gpu_list_gen_bump(App *a)
{
	fnl_atomic_add_u32(&a->gpu_list_gen, 1u);
}

/* The window a presentable area of this many pixels needs, in logical points.
 * A window that has never been configured is sized through these. The height
 * takes the titlebar in force: a caller that replaced the bar before opening
 * chose its own, and opening at the library's would resize the window on the
 * first frame. */
static inline int res_window_w_pt(int px, int s120)
{
	return (px * 120 + s120 - 1) / s120;
}

static inline int res_window_h_pt(int px, int s120, int bar_h)
{
	return (px * 120 + s120 - 1) / s120 + bar_h;
}

/* The presentable area: everything the window has below the titlebar, which is
 * what a scene renders into, in window points. There is no border on the
 * other three sides. Takes the bar's height rather than a "has a bar" flag --
 * 0 in fullscreen, the caller's own under fnl_titlebar_custom() -- and every
 * caller gets it from deco_bar_h(). */
static inline void content_rect(int win_w, int win_h, int bar_h, int *x, int *y,
								int *w, int *h)
{
	*x = 0;
	*y = bar_h > 0 ? bar_h : 0;
	*w = win_w;
	*h = win_h - *y;
	if (*w < 1)
		*w = 1;
	if (*h < 1)
		*h = 1;
}

/* Whether this window is wearing a client titlebar. Takes the flag rather
 * than an App because the render thread asks about the state it latched with
 * the frame's size, not about what the pump has since been told. */
static inline bool deco_client(bool fullscreen)
{
	return !fullscreen;
}

/* How tall the titlebar band is for this frame, in logical points, or 0 in
 * fullscreen. What every geometry site wants: DECO_TITLEBAR_H is the answer
 * only for the library's own bar.
 *
 * Like the two below it, this reads the deco_* trio: the pump's to read
 * freely, and any other thread's only under App::lock. */
static inline int deco_bar_h(const App *a, bool fullscreen)
{
	return deco_client(fullscreen) ? a->deco_h : 0;
}

/* Is the pointer's shape here the caller's to choose? Over what the caller
 * draws: the presentable area, a run or a claim of its own in the bar, and
 * the whole of a bar it replaced. One definition for every backend. */
static inline bool deco_cursor_is_callers(const App *a, Zone z)
{
	return z == ZONE_CONTENT || z == ZONE_CLIENT_ITEM ||
		   (z == ZONE_TITLEBAR && a->deco_custom);
}

/* The hard floor for a particular window, in logical points of window
 * geometry: the one size that is enforced. Fullscreen has none -- one point,
 * because a zero-sized window is a swapchain nobody can build. The library's
 * bar keeps its buttons and its controls; a custom bar's floor is its own
 * height and the width its caller asked for. Out of line because the
 * controls' width is controls.c's. */
void deco_min_window(const App *a, bool fullscreen, int *w, int *h);

/* The transparent grab ring in effect, in points: only while there is a
 * titlebar, and only on a backend with no resize border of its own (see
 * FnlBackendVtbl::grab_ring). */
static inline int deco_margin(const App *a, bool fullscreen)
{
	return deco_client(fullscreen) ? BACKEND(a)->grab_ring : 0;
}

/* Surface scale as 120ths (Wayland's fractional-scale unit): 120 = 100%.
 * Render thread: it is the scale of the frame being drawn. */
static inline int scale120(const App *a)
{
	return a->draw_scale120 > 0 ? a->draw_scale120 : 120;
}

/* Logical point -> physical pixel, the nearest. Floored, where C's division
 * cuts toward nought: a point left of the window's edge would land a pixel
 * right of its own, and a picture over the edge come out a pixel narrow. */
static inline int scale_pt(int v, int s120)
{
	const int n = v * s120 + 60;
	return (n >= 0 ? n : n - 119) / 120;
}

/* The presentable area in physical pixels, for a window of this size at this
 * scale with this grab ring. Rounded through the same scale_pt() the drawing
 * uses, so the number the swapchain is built for and the number the overlay
 * lays out against cannot disagree by a pixel. */
static inline void content_px_for(int w_pt, int h_pt, int s120, int m,
								  int bar_h, int *pw, int *ph)
{
	int cx, cy, cw, ch;
	content_rect(w_pt, h_pt, bar_h, &cx, &cy, &cw, &ch);
	*pw = scale_pt(cx + cw + m, s120) - scale_pt(cx + m, s120);
	*ph = scale_pt(cy + ch + m, s120) - scale_pt(cy + m, s120);
}

/* Window-space logical point -> physical pixel in the buffer, which the
 * transparent grab ring offsets. Every drawing helper goes through this, so
 * the decorations and overlay stay written in window coordinates. Render
 * thread. */
static inline int surf_pt(const App *a, int v, int s120)
{
	return scale_pt(v + a->draw_margin, s120);
}

/* ---- the pump thread's units ----------------------------------------------
 * Pixels from a window server become logical points here, so the rounding is
 * in one place: a window asked for 1280 points at 150% is 2000 pixels, and
 * 2000 pixels reported back must not come out as 1279 points and provoke a
 * resize. scale_pt() above is the other direction. */

/* The scale the pump thread converts against. want_scale120 is written by
 * that thread alone, and is the only figure that is current at the moment an
 * event is being turned into points. */
static inline int want_s120(const App *a)
{
	return a->want_scale120 > 0 ? a->want_scale120 : 120;
}

static inline int px_to_pt(int px, int s120)
{
	return (px * 120 + s120 / 2) / s120;
}

/* Unrounded, for a pointer position or a delta. */
static inline double px_to_ptf(double px, int s120)
{
	return px * 120.0 / s120;
}

static inline double pt_to_pxf(double pt, int s120)
{
	return pt * s120 / 120.0;
}

/* The window to open at, in logical points: FnlInitDesc's presentable area
 * where the caller gave one -- so the titlebar is added back on -- and
 * DEFAULT_AREA_W/H at this density otherwise, raised to the floor. Raised
 * here and not left to the window server: X11 states the floor only as a
 * hint for a manager's drag, and with no manager a window opened under it
 * stays there, its controls dropped. A default width, which past 186% is
 * under the floor the GPU box makes once the GPUs are listed, is the offered
 * minimum instead: the box joins after the window is open. Pump thread. */
static inline void deco_default_window_pt(const App *a, int s120, int *w,
										  int *h)
{
	const int bar = deco_bar_h(a, false);
	*w =
		a->init_w_pt > 0 ? a->init_w_pt : res_window_w_pt(DEFAULT_AREA_W, s120);
	*h = a->init_h_pt > 0 ? a->init_h_pt + bar
						  : res_window_h_pt(DEFAULT_AREA_H, s120, bar);
	int min_w, min_h;
	deco_min_window(a, false, &min_w, &min_h);
	if (a->init_w_pt <= 0 && !a->deco_custom && min_w < CONTENT_MIN_W &&
		!(a->no_titlebar_controls & FNL_TITLEBAR_GPU))
		min_w = CONTENT_MIN_W;
	if (*w < min_w)
		*w = min_w;
	if (*h < min_h)
		*h = min_h;
}

/* What the pointer wears over a zone. The order is the precedence: a capture
 * hides it whatever is underneath, a resize edge says which way it resizes,
 * and only then is it the caller's -- over what the caller draws, and the
 * arrow over what the library does. A backend maps the answer through its
 * own tables. Pump thread only: it reads App::pointer_captured and
 * App::cursor. */
typedef enum {
	DECO_CURSOR_HIDDEN,
	DECO_CURSOR_EDGE,
	DECO_CURSOR_SHAPE
} DecoCursorKind;

typedef struct {
	DecoCursorKind kind;
	Edge edge;       /* DECO_CURSOR_EDGE  */
	FnlCursor shape; /* DECO_CURSOR_SHAPE */
	/* DECO_CURSOR_SHAPE, and App::cursor_image is set: a backend that shows
	 * images shows it, and one that does not shows `shape`. */
	bool image;
} DecoCursor;

static inline DecoCursor deco_cursor(const App *a, Zone z, Edge edge)
{
	DecoCursor c = { DECO_CURSOR_SHAPE, EDGE_NONE, FNL_CURSOR_DEFAULT, false };
	if (a->pointer_captured)
		c.kind = DECO_CURSOR_HIDDEN;
	else if (z == ZONE_RESIZE) {
		c.kind = DECO_CURSOR_EDGE;
		c.edge = edge;
	} else if (deco_cursor_is_callers(a, z)) {
		if (a->cursor_hidden)
			c.kind = DECO_CURSOR_HIDDEN;
		else {
			c.shape = a->cursor;
			c.image = a->cursor_image != NULL;
		}
	}
	return c;
}

/* The sRGB transfer function, for a colour authored in sRGB and blended on a
 * surface that encodes on write. Alpha is linear in both and never goes
 * through it. */
static inline float srgb_to_linear(float c)
{
	return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

/* ---- app.c -----------------------------------------------------------------
 * What the backends call into. [main], on the pump's thread, except
 * app_wakeup(). */

/* One key event, already translated. The backend calls this and the library's
 * own bindings live behind it, so every backend inherits them by translating
 * its codes.
 *
 * True for a press that types: the caller's text entry was on as it came, or
 * the titlebar's own field has the keyboard. A backend applies the layout on
 * that answer and never on app_text_input() asked afterwards: the render
 * thread has the event by then, and one that opens a field on it would find
 * the key typed into the field. */
bool app_key(App *a, FnlKey k, bool pressed);
/* A key that is already down as focus arrives: the held set only, no binding
 * and no event. Asks for a frame when the set moved, since nothing else says
 * it did. Every backend seeds through this; see app.c. */
void app_key_seed(App *a, FnlKey k);
/* Focus has gone, or the keyboard has: nothing is held any more. The releases
 * are never delivered, so every backend says it here; a frame is asked for
 * when anything was held. */
void app_keys_clear(App *a);
/* A held key coming round again. An event and nothing else -- no binding acts
 * on a repeat -- and only while text entry is on, so a backend may call this
 * for every repeat it sees without asking first. True where the repeat types,
 * as app_key() has it: a key held since before text entry went on does not. */
bool app_key_repeat(App *a, FnlKey k);
/* The window was asked to close -- by the window server or by the library's
 * own close button. The caller is told (FNL_EVENT_CLOSE); the run ends,
 * unless FnlInitDesc::confirm_close leaves the answer to fnl_quit(). Pump
 * thread; the pump re-reads the flag, so there is no wakeup. */
void app_close_requested(App *a);
/* As app_close_requested(), whatever confirm_close says: for a session
 * that is ending, which waits on nothing. */
void app_close_forced(App *a);

/* ---- pointer input, as every backend delivers it -------------------------
 * Window points, after the backend has done what is its own: converted the
 * coordinates, and kept whatever serial or root position a move or resize
 * will be started from. The event is posted first and the library acts
 * second, so a caller sees what the window was told before what it did. */
/* Where the pointer is. Nothing while captured: a captured pointer has no
 * position to report, and FNL_EVENT_RELATIVE carries it. */
void app_pointer_motion(App *a, double x_pt, double y_pt);
/* The pointer arrived at the window or left it (FNL_EVENT_ENTER/LEAVE). A
 * backend that has an outside calls it; KMS, whose window is the display,
 * only as the pointer crosses from one window's output to another's. */
void app_pointer_presence(App *a, bool entered, double x_pt, double y_pt);
/* Queue a call for the render thread (fnl_post()), and run the queued ones:
 * app.c, the second called once a turn from src/core/frame.c. */
bool app_post(App *a, void (*fn)(void *ud), void *ud);
void app_post_drain(App *a);
/* The main thread's two (src/core/watch.c): the calls fnl_post_main()
 * queued, and the watches a turn found ready, each run by fnl_pump() after
 * the backend's turn. A backend's turn reports a ready handle with
 * app_watch_ready(), false where the handle is no watch of the host's; and
 * the host's teardown takes every watch out of the wait before host_close()
 * (app_watches_close()). */
void app_post_main_drain(Host *h);
bool app_watch_ready(Host *h, intptr_t handle, uint32_t ready);
void app_watch_dispatch(Host *h);
void app_watches_close(App *a);
/* How far a captured pointer moved, in window points. The event only: the
 * reticle is the backend's to move, in its own units (app_reticle_move()). */
void app_pointer_relative(App *a, double dx_pt, double dy_pt);
/* A button. Left is the library's too: a press goes to deco_press() and a
 * release to deco_release(). */
void app_pointer_button(App *a, FnlButton b, bool pressed, double x_pt,
						double y_pt, uint32_t time_ms);
/* A scroll at the pointer, in notches (fenestal.h). */
void app_pointer_scroll(App *a, double x_pt, double y_pt, double dx, double dy);
/* Whether a held key repeats at all: false for the modifiers and the locks,
 * which are held to be held. app_key_repeat() drops the rest; a backend that
 * times its own repeats (Wayland) asks before arming the timer. */
bool app_key_repeats(FnlKey k);
/* The label of a key that types `c`, and `up` with Shift, `capital` being
 * c's capital as the backend's own case table has it: the capital only where
 * it is the one Shift types, since the French 2 has an e acute under a 2 and
 * is not engraved with a capital one. Turkish pairs its two i's its own way,
 * and Greek's final sigma has a key beside sigma's, which its capital would
 * name twice. Inline for keymap.c, as utf8_encode() is. */
static inline uint32_t key_label_case(uint32_t c, uint32_t up,
									  uint32_t capital)
{
	if (c == 0x3c2)
		return c;
	if ((c == 'i' && up == 0x130) || (c == 0x131 && up == 'I'))
		return up;
	return up == capital ? up : c;
}
/* What every key prints, by FnlKey, as code points and 0 for nothing: for
 * fnl_key_label(). A backend calls it with the whole table once it knows the
 * layout and whenever that or the active group changes; the same table again
 * costs the comparison. What cannot be shown as a label is dropped here, so
 * a backend passes what its layout says. */
void host_key_labels(Host *h, const uint32_t ucs[KEY_LABELS]);
/* One code point the layout made of a key press. Dropped unless text entry is
 * on, and dropped if it is not something a text field would insert; both
 * tests are here so that no two backends can disagree about either. */
void app_text(App *a, uint32_t codepoint);

/* ---- touch and pen, as every backend delivers them -----------------------
 * Window points, as the pointer's are. A touchscreen's first contact is also
 * the pointer, which the backend drives itself -- it keeps the serials a move
 * wants -- around app_pointer_from_touch(); each contact's own events go
 * through app_touch(). A pen is the pointer too, through the pointer calls,
 * with app_pen() beside each for its readings. Pump thread, all three. */
/* A contact's event: FNL_EVENT_TOUCH_DOWN, _MOVE, _UP or _CANCEL, the
 * backend saying each contact's down once and its up or cancel once. A
 * first contact that lands on the library's bar, a control or an edge is
 * the library's, and none of its events is posted. */
void app_touch(App *a, FnlEventType type, int id, double x_pt, double y_pt,
			   float pressure);
/* The pointer calls that follow, until this is called with false, are a
 * touch's: under FnlInitDesc::no_touch_pointer they post nothing, and the
 * library's bar still acts on them. */
void app_pointer_from_touch(App *a, bool touch);
/* A pen's reading, FnlPenEvent's fields and FnlPenFlags. */
void app_pen(App *a, double x_pt, double y_pt, float pressure, float tilt_x,
			 float tilt_y, uint32_t flags);

/* ---- pad/pad.c: the gamepads and joysticks, as core sees them -------------
 * The program's (Host::pads). Main thread, all four. */
/* Open them for the host, FnlInitDesc::pads; a system with none, or one
 * that will not open, is a line through the log sink and no pads. */
void pad_open(Host *h, bool background);
/* Close them, with the host's last window. */
void pad_close(Host *h);
/* Which window their events go to, after a focus changed: the focused one,
 * or with `background` the first, or none. */
void pad_retarget(Host *h);
/* A window is going: its events go elsewhere from here, and none of the
 * pads' threads holds it after this returns. */
void pad_window_gone(Host *h, App *a);
/* Whether text entry is on. What a backend asks of what no key brings: an
 * input method to enable, a composition to keep, a repeat's timer to let run
 * on. Whether a key types is app_key()'s answer, given before the caller has
 * heard of it. */
bool app_text_input(const App *a);
/* A whole string of committed text, one FNL_EVENT_TEXT per code point. What an
 * input method hands over; a malformed sequence, over-long forms included,
 * types nothing. */
void app_text_utf8(App *a, const char *utf8);
/* The composition is now this -- NULL or empty for none. Posts
 * FNL_EVENT_COMPOSE when it differs from what was last reported, and only
 * then, so a backend may say it as often as it is told. */
void app_compose_set(App *a, const char *utf8);
/* The clipboard's answer, from the pump: `len` bytes that need not be
 * terminated, or NULL and 0 for no text. Always posts FNL_EVENT_CLIPBOARD,
 * because a request that is never answered is a paste that hangs. */
void app_clipboard_deliver(App *a, const char *data, size_t len);
/* The same, for an answer already on the heap: `owned` is malloc'd with room
 * for `len` bytes *and a terminator*, and is the core's from here. NULL is no
 * text. */
void app_clipboard_take(App *a, char *owned, size_t len);
/* Where the caret is, in window points; false when the caller never said. */
bool app_text_rect(const App *a, int *x, int *y, int *w, int *h);
/* Spend whatever the [any]-thread knobs asked for, on the pump's own thread.
 * Called once per turn from fnl_run(); see App::req. */
void app_drain_requests(App *a);
/* backend_published_outputs() for a caller that holds App::lock already
 * and reads more under it (the titlebar's draw, controls.c). Here and not
 * in backend.h: the annotation names a field of App, complete only now. */
int backend_published_outputs_held(const App *a,
								   char (*names)[OUTPUT_NAME_MAX], int max,
								   int *current) FNL_REQUIRES(a->lock);
/* A change that must be answered by the next frame rather than by the next
 * invitation to draw. Core because every backend raises it. */
void app_mark_urgent(App *a);
/* Wake the event loop from another thread, through the backend table
 * (FnlBackendVtbl::wakeup; what a wakeup *is* is the backend's). */
void app_wakeup(App *a);
/* [any] Ask the pump for FnlBackendVtbl::nudge_size on its next turn. */
void app_request_size_nudge(App *a);

/* What a backend publishes to the render thread. All [main], from the pump:
 * see the note above them in app.c. */

/* fnl_request_size_pt() and its internal callers, gated and with the titlebar
 * added; FnlBackendVtbl::request_size is handed the window. */
void app_request_size(App *a, int w_pt, int h_pt);
/* The window's size, scale and state after a resize that has already
 * happened, with cur_*, win_* and the reticle brought into line. Not for a
 * server whose configure has to be acknowledged. */
void app_publish_size(App *a, int w_pt, int h_pt, int s120);
/* The same, with a configure serial the frame that draws this size answers
 * (FnlBackendVtbl::ack_configure): published under the one lock with the
 * size, so the render thread never latches one without the other. */
void app_publish_size_serial(App *a, int w_pt, int h_pt, int s120,
							 uint32_t serial);
/* A window minimized: no size, which is how the frame loop is told to idle.
 * cur_* and win_* keep the last good one, so restoring costs one
 * configure. */
void app_publish_hidden(App *a);
/* A surface scale that may have moved, published for the render thread and
 * signalled, so a late-latch wait gives way to it. True if it moved. */
bool app_publish_scale(App *a, int s120);
/* The colour the window is presented in: the space the renderer resolved and
 * the multiple of SDR white the target's 1.0 is. Written when it builds the
 * swapchain; logs "colour: <key>" once and at each move. The peak comes with
 * it, from the display's headroom as last published. */
void app_publish_color(App *a, FnlColorSpace space, float sdr_scale);
/* How many times SDR white the output can show (1.0 on an SDR one): from a
 * backend that knows the display, or a renderer that asked the system. */
void app_publish_peak(App *a, float peak);
/* The same, only where nobody who knows the display has said: a surface's
 * colour space describes no panel, and KMS's EDID does. */
void app_publish_peak_default(App *a, float peak);
/* BT.2408's graphics white, in cd/m²: where SDR white is in a PQ frame that
 * nothing says otherwise of -- a compositor maps it to the user's setting,
 * and a bare output shows it as it is. */
#define PQ_WHITE_NITS 203.0f
/* The peak told where nobody knows the output's: a 1000-nit master's. */
#define PEAK_ASSUMED (1000.0f / PQ_WHITE_NITS)
/* What the output says of itself (fnl_output_hdr()): every field but
 * `offered`, which stays as the renderer has it, from whoever asks the
 * system. app_output_hdr_unknown() is where a report starts, so that what is
 * not said stays unknown. */
void app_output_hdr_unknown(FnlOutputHdr *h);
void app_publish_output_hdr(App *a, const FnlOutputHdr *h);
/* Whether an HDR space asked for now would be granted: the renderer's. */
void app_publish_hdr_offered(App *a, bool offered);
/* FNL_COLOR's spelling of a space -- "srgb", "linear", "pq" -- and whether it
 * asks for more than SDR. */
const char *app_color_key(FnlColorSpace space);
bool app_color_is_hdr(FnlColorSpace space);
/* Whether the window has the keyboard, for the titlebar's palette. */
void app_publish_focus(App *a, bool focused);
/* FNL_EVENT_FOCUS, after the held set has been cleared or seeded; a loss
 * also disarms a titlebar press (deco_release()). */
void app_post_focus(App *a, bool focused);
/* The output's name and the room it has in points; NULL keeps the name. */
void app_publish_output(App *a, const char *name, int w_pt, int h_pt);
/* The output's name and its own mode in pixels, under one lock, for a
 * backend whose room is not the output's own (Wayland's bounds). */
void app_publish_output_mode(App *a, const char *name, int mode_w, int mode_h);
/* The refresh rate of the window's monitor in millihertz, 0 for unknown. */
void app_publish_refresh(App *a, unsigned int mhz);
void app_publish_pixel_aspect(App *a, float par);
/* A window server's monitors, by the names fnl_output_name_at() gives, and
 * the one the window is on (-1 for none known), for the titlebar's output
 * box and the public list. From the pump, whenever either changes: a
 * monitor plugged in or out, or the window moved onto another -- by the
 * titlebar, by fnl_request_output() or by the window server itself. A list
 * with nothing new costs a comparison. Names that are empty are left out,
 * since nothing could ask for them. */
void app_publish_outputs(App *a, char (*names)[OUTPUT_NAME_MAX], int n,
						 int current);
/* A backend that keeps its own list says it changed: FNL_EVENT_OUTPUT_LIST. */
void app_publish_outputs_changed(App *a); /* app.c */
/* Where a window at x, y of size w by h, in the room `from` of the output
 * it is on, goes in the room `to` of another: at the same offset from the
 * room's top-left, pulled back inside where it would overhang, and at the
 * room's top-left on an axis where the window is larger than the room. One
 * rule for every backend that places a window; coordinates are the
 * backend's own, y down. */
void app_place_on_output(int x, int y, int w, int h, const FnlRect *from,
						 const FnlRect *to, int *nx, int *ny);
/* The machine came back from a sleep: the frame rebuilds its swapchain and
 * learns its hold again. From the pump thread. */
void app_resumed(App *a);
/* The backend's surface must be made again before the next frame; from the
 * pump thread, ahead of publishing the size that goes with it. */
void app_surface_remake(App *a);
/* The presentable area in pixels, from the pump thread's own state; any
 * out-parameter may be NULL. */
void app_content_px_rect(const App *a, int *x, int *y, int *w, int *h);
/* The captured pointer's reticle, App::cur_px/cur_py: put it where the click
 * landed, move it by a delta in pixels, keep it inside an area that changed,
 * and publish it -- and App::pointer_captured -- when either moved. Move and
 * clamp publish for themselves.
 *
 * app_reticle_scale() keeps its place where the density moved and the
 * window's pixels with it, to `by` times as many: Wayland's and Cocoa's
 * windows are so many points, Win32's is resized to the monitor's. Said
 * ahead of the publish, whose clamp bounds it. Not X11's to say, where a
 * scale leaves the window the pixels it had. */
void app_reticle_start(App *a);
void app_reticle_move(App *a, double dx_px, double dy_px);
void app_reticle_scale(App *a, double by);
void app_reticle_clamp(App *a);
void app_reticle_publish(App *a);
/* Wait FRAME_WAIT_S for anything that could bring a window back -- a quit,
 * or with `break_on_urgent` an urgent request -- before the loop goes round
 * again: the park of a window nobody can see. Render thread. */
void app_park(App *a, bool break_on_urgent);

/* ---- events.c and echo.c ------------------------------------------------ */

/* Queue one event for the application, stamping its time. Every input path in
 * every backend goes through this; see src/core/events.c. Main thread. */
void app_event(App *a, FnlEvent *ev);
/* The library's own notification, queued from the render thread: the same
 * queue, with no input stamping (frame.c's device_recover()). */
void app_event_post(App *a, FnlEvent *ev);
/* An input from a thread of its own (the pads'), stamped `age` seconds
 * before now, negative for none. Any thread; the caller keeps `a` alive. */
void app_event_any(App *a, FnlEvent *ev, double age);
/* How long ago the input the backend is about to hand in was made, by the
 * window server's or the device's own stamp on it: the start of what
 * fnl_input_latency_ms() measures, for the next counted event app_event()
 * queues within INPUT_STAMP_FRESH. Negative, or past INPUT_AGE_MAX, is no
 * stamp, and that input counts from when the pump read it. Pump thread. */
void app_input_age(App *a, double age);
/* The same for an event that stands for several inputs -- a Win32
 * WM_MOUSEMOVE for every movement since the last -- by their ages summed,
 * the oldest and how many; each is counted. Taken by one event only.
 * Pump thread. */
void app_input_ages(App *a, double sum, double oldest, uint32_t n);
/* fnl_input_latency_ms()'s figure, from what fnl_poll_event() has handed
 * over since the last: with the cost figures' window (`window`), at once
 * where there was none, and at rest after a COST_WINDOW. Render thread. */
void events_latency_publish(App *a, double now, bool window);
/* Diff the frame's published figures against what was last reported and post
 * one notification per change. Called from app_publish_window(), which is the
 * one place every such change is visible; see src/core/events.c. */
void events_post_state(App *a, const FnlDrawState *ds, int area_w_pt,
					   int area_h_pt, int area_w_px, int area_h_px);
/* Whether anything is queued for the application. Asked once a turn by the
 * frame policy, which records a frame for it: on_overlay is where a caller
 * drains, and on_overlay runs only from a re-record. See events.c. */
bool events_pending(App *a);
/* One line on stderr for an event fnl_poll_event() is about to return, and
 * whether the environment asked for that. See src/core/echo.c. */
void echo_event(const App *a, const FnlEvent *ev);
bool echo_wanted_by_env(void);
/* Whether `k` is one of FnlKey's values other than FNL_KEY_UNKNOWN, by
 * echo.c's KEY_NAMES, which tools/check-tables.c holds to every key: the
 * range check for a key a caller hands in, which no list here has to
 * follow the enum for. Any thread. */
bool echo_key_known(FnlKey k);
/* An FnlPadButton's word in the echo, "unknown" past the table. */
const char *echo_pad_button_name(int b);

/* ---- binding.c ------------------------------------------------------------
 * The library's own keys as actions. binding_defaults() seeds a new window
 * with them; binding_check() judges a descriptor's array before anything is
 * built, naming the struct in its refusal, and binding_apply() then takes it.
 * binding_acts() is app_key()'s question of a press, on the pump, and says
 * through `back` (where not NULL) whether a focus step goes backwards. */
void binding_defaults(App *a);
FNL_MUST_USE FnlResult binding_check(const FnlBinding *b, size_t n,
									 const char *desc);
void binding_apply(App *a, const FnlBinding *b, size_t n);
bool binding_acts(const App *a, FnlAction action, FnlKey k, bool *back);

/* ---- mcp.c and json.c ---------------------------------------------------
 * The MCP port: a Model Context Protocol server on a local socket, for an
 * agent that drives the window from inside -- see src/core/mcp.c and DESIGN
 * *Driven from inside*. A build without the development tools has
 * mcp_none.c in mcp.c's place, so what is declared here is defined twice. */

/* Opened as each window is built where `asked` (Host::mcp_socket), or
 * where that is NULL and FNL_MCP, asks for it: the program's word wins,
 * and "0" from it forbids the port. Closed in the window's teardown.
 * Main thread. */
void mcp_open(App *a, const char *asked);
void mcp_close(App *a);
/* The input the port asked for, handed to the pump's own entry points.
 * Main thread, from app_drain_requests(). */
void mcp_drain(App *a);
/* An echoed line (echo.c), `n` bytes and a newline, for the port's events.
 * The polling thread. */
void mcp_event_line(const App *a, const char *line, size_t n);
/* Whether a client is attached: the echo builds nothing for a port none is
 * reading, whose ring the next accept clears (mcp.c). */
bool mcp_attached(const App *a);
/* The frame read back (App::snap_owed), or none, for a capture the port is
 * waiting on. Render thread. */
void mcp_frame(const App *a, const void *px, int w, int h, size_t pitch,
			   bool bgra);
void mcp_frame_declined(const App *a);
/* The events waiting in the queue, for the port's `text`, which paces what it
 * types to the queue's room. Any thread. */
int app_events_pending(App *a);

/* One JSON text in memory, NUL-terminated (json.c). A value is a pointer
 * into it. json_skip() is past one value and its white space, json_get() an
 * object's member, NULL for either where the text says otherwise; the three
 * after decode a value and say whether it was one. */
const char *json_skip(const char *p);
const char *json_get(const char *obj, const char *key);
bool json_str(const char *v, char *dst, size_t cap);
bool json_num(const char *v, double *out);
bool json_bool(const char *v, bool *out);
/* The elements of the array at `arr`, each handed to `fn` NUL-terminated at
 * its end -- the text is written there and put back -- and how many there
 * were, -1 where `arr` is no array. */
int json_each(char *arr, void (*fn)(void *ud, const char *elem), void *ud);
/* The array of strings at `v` decoded into rows of `cap` bytes of `dst`, at
 * most `max` of them: how many, max + 1 where there are more, and -1 where
 * `v` is no array or an element is no string that fits its row. */
int json_strs(const char *v, char *dst, size_t cap, int max);

/* ---- api_overlay.c ------------------------------------------------------ */

/* Put a caller's titlebar in force, on the pump's thread: the height and floor
 * under the lock, then the two backend calls that follow from them. What
 * fnl_titlebar_custom() records a request for. */
void deco_apply_custom(App *a, int height_pt, int min_width_pt);

/* Nothing of a backend's is declared here: every implementation is
 * static and reached through FnlBackendVtbl, so a call added to src/core/
 * cannot compile against one backend and fail to link against the others. */

/* ---- decor.c: the client titlebar's layout --------------------------------
 * All in window points, all pure arithmetic on the constants above plus the
 * title's measured width. Both threads call the first three -- the render
 * thread to draw, the input thread to hit-test -- and they agree because they
 * compute the same function of the same two numbers rather than sharing an
 * answer. */
void deco_button_rects(const App *a, int w, int *min_x, int *max_x, int *full_x,
					   int *close_x, int *by, bool *visible);
/* The caller's run of the titlebar: right-to-left from the library's buttons,
 * granted only while it clears the title. */
void deco_reserved_rect(const App *a, int w, int want_w, int *x, int *y,
						int *rw, int *rh, bool *visible);
/* Whether the title clears the controls at this width, or the button strip
 * where the controls are not shown. A caller's run hides itself to stay off
 * the title; the buttons and the controls do not, so past a point the title
 * is what has to give way. */
bool deco_title_fits(const App *a, int w);
/* Where the title starts in the library's bar, after the program's icon
 * where the latched frame draws one (App::title_icon), and whether the icon
 * clears the controls, or the buttons, at this width. */
int deco_title_x(const App *a);
bool deco_icon_fits(const App *a, int w);
/* The whole hit test, shared by every backend: a point in window points --
 * unrounded, origin at the window's top-left, so the grab ring is outside 0
 * and the size -- to the zone it lands in and, for ZONE_RESIZE, the edge. */
/* A frame reached the screen (fnl_frame_shown()): its FnlFrame::index and
 * the display's stamp in seconds of CLOCK_MONOTONIC, now_seconds()'s
 * clock. Any thread; kept only while the caller counts. api_state.c. */
void app_frame_shown(App *a, uint64_t index, double mono, bool vblank);
void app_frame_take_back(App *a); /* app.c */
/* [render] The frame the backend holds, shown where its time has come
 * (FnlBackendVtbl::present_due, App::present_due_at): from the frame loop's
 * waits, and from a renderer's wait for a frame that may run past it.
 * frame.c. */
void app_present_due(App *a);
/* The same for a swapchain that numbers its presents and says when a
 * number was shown -- DXGI's present count and frame statistics, which
 * tell only the last shown, and Vulkan's present ids with
 * VK_EXT_present_timing, which tell each: the renderer names each
 * present's number as it makes it, with the frame's index, and a number
 * shown with its stamp; a number shown again stamps nothing, and a number
 * going backwards is a new swapchain, whose numbers start again. The last
 * sixteen are kept. `at` is when the present was begun, and a stamp from
 * before it is not when the frame was shown and stamps nothing: WARP in a
 * Windows 11 guest reported frames shown minutes before they were drawn.
 * Render thread. api_state.c. */
void app_present_numbered(App *a, uint64_t index, uint32_t number, double at);
void app_present_number_shown(App *a, uint32_t number, double mono,
							  bool vblank);
/* The window server has answered for the frame with this FnlFrame::index,
 * shown or skipped: what the frame loop's hold waits on
 * (FnlBackendVtbl::display_waits). Main thread. api_state.c. */
void app_frame_answered(App *a, uint64_t index);

Zone deco_hit(App *a, double px, double py, Edge *edge);
/* Which of the last frame's claims holds this window point, counting from 0
 * in the order they were made, or -1. See fnl_claim_at(). */
int deco_claim_at(App *a, int x, int y);
/* The pointer is at this point: deco_hit(), plus the hover and the open
 * list's row. deco_publish_hover() alone is for a pointer that has left. */
Zone deco_pointer_at(App *a, double px, double py, Edge *edge);
void deco_publish_hover(App *a, Zone z);
/* The left button's bindings, acted on through FnlBackendVtbl. A backend
 * posts its FNL_EVENT_BUTTON first, then says press or release; and says
 * every uncaptured motion to deco_drag(), which starts the window move once
 * a held titlebar press has travelled DECO_DRAG_SLOP. */
void deco_press(App *a, double px, double py, uint32_t time_ms);
void deco_release(App *a);
void deco_drag(App *a, double px, double py);

/* ---- controls.c: the library's own titlebar controls -----------------------
 * All in window points. Both threads call the layout half, for
 * deco_reserved_rect()'s reason. */
/* The run's width as the floor holds it, and at window width w, which has
 * the output box beside it where there is room (ctl_output_in()). */
int ctl_run_w(const App *a);
int ctl_run_w_at(const App *a, int w);
/* Where the run starts at window width w, or -1 where the buttons beside it
 * are hidden or it would cross the bar's left margin. It does not give way
 * to the title, and deco_min_window() holds it, so -1 is a window a
 * compositor let below its floor. */
int ctl_run_x(const App *a, int w);
void ctl_draw(App *a, const FnlDrawState *ds, int win_w, int area_w,
			  int area_h);
/* The drop-down's open list, drawn from the *end* of the frame rather than
 * with the box it belongs to: it floats over everything, and over is an
 * append order here. What issuing the glyphs before it said. */
FNL_MUST_USE FnlResult ctl_draw_popup(App *a, const FnlDrawState *ds,
									  int win_w);
/* Which control is at a point inside the bar: -1, a checkbox index,
 * CTL_CHECK_COUNT for the size box, one past it for the output box, two
 * past it for the GPU box, three for the antialiasing box, four for the
 * frame-rate spin box. */
int ctl_hit(const App *a, int win_w, int x, int y);
/* One control, window button or row of the open drop-down, for
 * ctl_describe(): its name, rectangle in window points, whether it acts, and
 * a checkbox's tick (-1 for none) or a row's pick. The spin box's number is
 * its label. */
typedef struct {
	const char *name;
	int x, y, w, h;
	bool enabled;
	int on;
	/* A row of a drop-down, or the spin box's number: an output's name or a
	 * GPU's row whole, as a round reads its figure there (controls.c asserts
	 * the room). */
	char label[OUTPUT_NAME_MAX];
} CtlInfo;
int ctl_describe(const App *a, int win_w, CtlInfo *out, int max);
/* Which row of the open drop-down is at a point *anywhere in the window*, or
 * -1. Asked by deco_press() and ctl_motion(), and made modal by deco_hit()
 * ahead of the resize and content tests, because an open list floats over
 * the window and has to be hit where it is drawn. */
int ctl_popup_hit(const App *a, int win_w, int x, int y);
/* Whether the controls are holding the pointer: true while a drop-down is
 * open and the library's bar it drops from is shown, and then *every* press
 * belongs to them wherever it lands -- the one that picks a row, and the one
 * anywhere else that puts the list away, which is consumed rather than also
 * acting on what is under it. A press on a drop-down's own box opens, shuts
 * or swaps the list instead (ctl_press()). */
bool ctl_modal(const App *a);
void ctl_press(App *a, int win_w, int x, int y, int row) FNL_NONNULL;
/* Put an open list away and act on nothing: a right or middle press, which
 * is not the controls' to open or swap with (app_pointer_button()). */
void ctl_dismiss(App *a);
/* The spin box's edit committed by a press elsewhere: deco_press() for
 * every zone but the controls', whose ctl_press() does it, and a press of
 * another button. */
void ctl_settle(App *a);
void ctl_motion(App *a, int win_w, int x, int y);

/* The frame-rate spin box's keyboard, routed from app_key() and app_text():
 * the field cannot be a caller's, since the cap is the library's, and it
 * types on every backend whether or not the caller asked for text entry.
 * ctl_fps_editing() is whether it holds the keyboard now; ctl_fps_text()
 * hands it a typed character and ctl_fps_key() an editing key, each
 * answering whether it took it. */
bool ctl_fps_editing(const App *a);
bool ctl_fps_text(App *a, uint32_t cp);
bool ctl_fps_key(App *a, FnlKey k);
/* A wheel turn at a point, from app_pointer_scroll(): over the spin box it
 * steps the cap (or the edit it is typing), a notch a step. The event still
 * goes to the caller, as every scroll does. */
void ctl_scroll(App *a, double x_pt, double y_pt, double dy);

/* ---- text_measure.c -------------------------------------------------------
 * The portable half of the text. Safe from any thread: the cell table is
 * written once, before any thread exists, and read-only after. */

/* Decode the baked glyph table. Must run before anything measures or draws
 * text, and before any thread starts. */
FNL_MUST_USE FnlResult text_load_cells(void);
/* Decode the atlas baked for scale index `si` on a thread of its own, ahead
 * of the renderer that wants it ([main], once the backend has opened).
 * text_atlas_take() joins it and hands over the decoded bytes -- `bytes`
 * long, malloc'd, the caller's -- or null where nothing was started, it
 * failed, or it was for another scale, and the caller decodes as before.
 * One take settles the slot, and a take with nothing started is free, so a
 * failed init calls it too. text_measure.c. */
void text_atlas_prefetch(int si);
/* Whether a take for `si` would find the bytes ready, the decode started by
 * the first ask: true as well where there is nothing to wait for, the slot
 * being another scale's or the thread not to be had. */
bool text_atlas_ready(int si);
unsigned char *text_atlas_take(int si, size_t bytes);
/* The width to *reserve* for a string, in logical points: what no baked scale
 * would draw it wider than. It never reads the scale in force, so both
 * threads get the same answer. There is deliberately no measure in pixels;
 * see the foot of text_measure.c. */
int text_width(const char *s, TextSize sz);
/* Fit one line of `s` into max_w points in `dst` (cap bytes, terminator
 * included): unchanged where it fits, else cut on a code point boundary and
 * ended in "...", else "" where not even that fits. See fnl_text_elide(). */
void text_elide(char *dst, size_t cap, const char *src, int max_w, TextSize sz);
/* Wrap `src` into `dst` at max_w points, breaking at spaces where it can and
 * inside a word where it must, and returning the lines written. See
 * fnl_text_wrap(). */
int text_wrap(char *dst, size_t cap, const char *src, int max_w, TextSize sz);
/* The widest prefix of `s` (at most `n` bytes, on a code point boundary, and
 * no further than a line break) that fits max_w points: what a wrapper needs
 * and text_width() cannot do, its string being terminated. */
size_t text_prefix_fit(const char *s, size_t n, int max_w, TextSize sz);
/* Which baked atlas is nearest this surface scale. */
int scale_index(int s120);
/* Decode one UTF-8 code point, returning the next position. utf8_decode()
 * says whether the sequence was well formed; utf8_next() is the same walk for
 * drawing, where malformed input is simply U+FFFD. */
const char *utf8_decode(const char *s, uint32_t *out, bool *ok);
const char *utf8_next(const char *s, uint32_t *out);
/* Somebody else's text made fit for a line that is read as one -- a log's,
 * the event echo's: a newline in it would begin a line that says anything,
 * and a terminal acts on an escape. `with` goes in the place of each control
 * character, C1's two bytes included, and of each byte that is no UTF-8,
 * 0x9b being an escape of its own to a terminal of eight bits. In place. */
void text_one_line(char *s, char with);
/* Each byte that belongs to no UTF-8 character made a question mark, in
 * place and to the same length, line breaks and all else kept: for text that
 * is promised to be UTF-8 and is somebody else's, whose reader may rest the
 * bounds of its own decoder on that. */
void text_mend(char *s);
/* How much of `len` bytes fits in `size` with a terminator, cut on a
 * character boundary. app.c. */
size_t utf8_fit(const char *s, size_t len, size_t size);

/* The other direction: the bytes written, with no terminator, or 0 for what
 * is not a code point -- a surrogate, or past U+10FFFF. Inline because
 * src/backend/keymap.c encodes too and is linked into tools/verifykeymap
 * without src/core. */
static inline int utf8_encode(uint32_t cp, char out[4])
{
	if (cp < 0x80) {
		out[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = (char)(0xc0 | (cp >> 6));
		out[1] = (char)(0x80 | (cp & 0x3f));
		return 2;
	}
	if (cp >= 0xd800 && cp <= 0xdfff)
		return 0;
	if (cp < 0x10000) {
		out[0] = (char)(0xe0 | (cp >> 12));
		out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
		out[2] = (char)(0x80 | (cp & 0x3f));
		return 3;
	}
	if (cp > 0x10ffff)
		return 0;
	out[0] = (char)(0xf0 | (cp >> 18));
	out[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
	out[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
	out[3] = (char)(0x80 | (cp & 0x3f));
	return 4;
}
/* One row of the cell table -- this scale and size, indexed by glyph -- and
 * the cell for a code point in it, or NULL when neither it nor U+FFFD was
 * baked. */
const GlyphCell *cell_row(int si, TextSize sz);
const GlyphCell *cell_for(const GlyphCell *row, uint32_t cp);
/* Whether the scale in force is off the end of the baked ladder, so the
 * atlas nearest it is being stretched rather than matched. */
bool text_resampled(const App *a);

/* Whether a baked face carries the code point. */
bool text_baked(uint32_t cp);
/* The columns a monospaced size gives a character: 1, but for the program's
 * own, whose advance text_adv_columns() rounds to whole ones. */
int text_columns(uint32_t cp, TextSize sz);
int text_adv_columns(TextSize sz, int32_t adv);

/* ---- text_glyphs.c --------------------------------------------------------
 * The program's own pictures of characters (fnl_glyphs_add()), the
 * process's. Any thread, under a lock of the store's own. */

/* An advance's unit: a point is this many, so that a sum of them does not
 * drift where a rounded pixel would. */
#define GLYPH_ADV_ONE 1024
/* Whether there are any, and a figure that changes with every change of
 * them: one atomic load each, which is all that text without them pays. */
bool     glyphs_any(void);
uint32_t glyphs_gen(void);
/* The advance of `cp` at a size, the same at every scale; false where no
 * picture was given. */
bool glyph_advance(uint32_t cp, TextSize sz, int32_t *adv);
/* The same, and which picture a scale would be drawn from: a number no other
 * picture has, or 0 for none. */
uint32_t glyph_look(uint32_t cp, TextSize sz, int s120, int32_t *adv);
/* That picture, for exactly this scale, in the atlas's own form: three
 * texels to the pixel, into `out` of GLYPH_CELL_BYTES, its rows packed.
 * `cl` is given its size and offsets, and no place; they are all that is
 * worked out where `out` is NULL. False where there is none, or it would
 * pass FNL_GLYPH_SIDE_MAX. */
#define GLYPH_CELL_BYTES                                                       \
	((size_t)3 * FNL_GLYPH_SIDE_MAX * FNL_GLYPH_SIDE_MAX)
bool glyph_render(uint32_t cp, TextSize sz, int s120, GlyphCell *cl,
				  unsigned char *out);

/* ---- glyph_atlas.c --------------------------------------------------------
 * Those a window shows, in the rows its atlas has below the baked ones. All
 * of it the render thread's. DESIGN *Characters of the program's own*. */

typedef struct GlyphAtlas GlyphAtlas;

/* The rows below the bake: with the tallest, 1759 at 2.0, still inside the
 * 4096 every Vulkan device takes. */
#define GLYPH_ROWS 2048
/* For the renderer's atlas build: the rows to make room for now -- 0 for a
 * program without characters of its own, and where they were refused -- and
 * the atlas made, `h` rows of bake and `rows` after them, or let go. A build
 * that fails with the rows is tried again without (glyph_atlas_refused()). */
int  glyph_rows_wanted(const App *a);
void glyph_atlas_made(App *a, int si, int w, int h, int rows);
void glyph_atlas_gone(App *a);
void glyph_atlas_refused(App *a, const char *why);
/* Once a turn, ahead of the draw state: the room made where it is owed, and
 * everything recorded again where the characters changed. */
void glyph_atlas_turn(App *a);
/* Around a recording: what has to be started afresh, and what the recording
 * was the first to use handed to the renderer. */
void glyph_atlas_begin(App *a);
void glyph_atlas_end(App *a);
void glyph_atlas_free(App *a);
/* The program's character for the pen, which is at `x`, `y` in the window's
 * pixels: its advance, and its cell in the atlas -- empty for a space, for
 * one whose room is still being made and for one that lies outside the
 * window, which is given no room. GLYPH_NONE where the program gave none,
 * and GLYPH_REFUSED, its advance alone set, where there is no room for it:
 * both draw U+FFFD. */
typedef enum { GLYPH_NONE, GLYPH_REFUSED, GLYPH_DRAWN } GlyphFound;
GlyphFound glyph_place(App *a, uint32_t cp, TextSize sz, int x, int y,
					   GlyphCell *cl, int32_t *adv);

/* ---- drawing the text -----------------------------------------------------
 * Coordinates and sizes are in logical points; strings are UTF-8. BODY and
 * LARGE are baked for every code point the faces carry; UI is baked for a
 * declared set and borrows the rest from BODY (SIZE_RANGES in
 * tools/mkfont.c). A code point no bundled face carries draws U+FFFD. See
 * DESIGN *Text*.
 *
 * Drawing is deferred: text_draw() appends to the frame's glyph buffer and
 * text_end() issues what was appended since it last did, in one draw: once
 * at the end of the frame, and before anything that must cover the glyphs
 * appended so far, as the rectangles' flush is. `color` is already
 * converted for the surface: an entry of App::pal, or a caller's colour
 * through api_overlay.c. All three are in src/core/overlay.c, and
 * text_end() hands on to the running renderer's. */
void text_begin(App *a, uint32_t img);
void text_draw(App *a, int x, int y, TextSize sz, const float color[4],
			   const char *s);
FNL_MUST_USE FnlResult text_end(App *a);

/* ---- overlay.c --------------------------------------------------------------
 * Rectangles and strokes, batched as text is: append, then one draw per kind.
 * Coordinates and widths are in logical points; `color` is as for text. The
 * two flushes and overlay_scissor() hand on to the running renderer's. */
void app_palette_init(App *a);
/* The library's titlebar fill, focused or not, as 8-bit sRGB: for a window
 * server that paints a window's background before any frame can. */
void app_bar_srgb8(bool active, uint8_t rgb[3]);
/* Open and close a recording's three arenas. Everything between them may
 * append; everything outside them is refused rather than written into an image
 * that is no longer this frame's -- see App::overlay_open. */
void overlay_begin(App *a, uint32_t img);
void overlay_end(App *a);
/* A box of pixels, x0, y0 to x1, y1, into App::ink, rounded outward and
 * kept on the image. */
void overlay_ink(App *a, float x0, float y0, float x1, float y1);
/* A logical-point rectangle as a framebuffer-clipped pixel rectangle. False
 * when nothing of it is left. */
bool overlay_clip(const App *a, int x, int y, int w, int h, FnlRect *out);
/* A logical-point rectangle, clipped to the framebuffer. Solid: the pipeline
 * does not blend, so this writes exactly what it is given. */
void overlay_rect(App *a, int x, int y, int w, int h, const float color[4]);
/* The shape stream's box form, so these four blend and are one draw with the
 * strokes: a rectangle washed over what is under it (a colour with alpha is a
 * wash and not the hole an opaque write leaves, DESIGN *Recording*), the same
 * with rounded corners of `radius` points, a filled disc at a centre a hand
 * put between pixels, and a two-colour linear gradient across a rectangle,
 * `angle` degrees clockwise from its own x axis. */
void overlay_rect_blend(App *a, int x, int y, int w, int h,
						const float color[4]);
void overlay_rect_round(App *a, int x, int y, int w, int h, float radius,
						const float color[4]);
void overlay_circle(App *a, float cx, float cy, float r, const float color[4]);
void overlay_gradient(App *a, int x, int y, int w, int h, float angle,
					  const float color[4], const float color2[4]);
/* Four of them: a one-point outline just inside the rectangle. */
void overlay_frame(App *a, int x, int y, int w, int h, const float color[4]);
void overlay_stroke(App *a, float x0, float y0, float x1, float y1, float width,
					const float color[4]);
/* Two segments meeting at (x1,y1), as *one* stroke. Two arms drawn
 * separately blend their antialiased fringes over each other at the join,
 * which leaves a brighter pixel on its inner diagonal. */
void overlay_elbow(App *a, float x0, float y0, float x1, float y1, float x2,
				   float y2, float width, const float color[4]);
/* A hollow rectangle through the opposite corners (x0,y0) and (x1,y1), as one
 * stroke, for overlay_elbow()'s reason: four corners are four joins. */
void overlay_box(App *a, float x0, float y0, float x1, float y1, float width,
				 const float color[4]);
/* Draw everything appended since the last flush of that kind, into whatever
 * the running renderer is recording into. A second flush picks up where the
 * first stopped rather than redrawing or rebinding anything. */
void overlay_flush_rects(App *a);
void overlay_flush_shapes(App *a);
/* The images the caller made: created and destroyed on the render thread
 * (api_overlay.c), freed here at the end. */
void app_images_free(App *a);

/* ---- icon.c ---------------------------------------------------------------
 * fnl_set_icon()'s set (AppIcon). A reference is taken and given back on
 * any thread; the last one frees it. NULL is no icon, for both. */
AppIcon *app_icon_ref(AppIcon *ic);
void app_icon_unref(AppIcon *ic);
/* The picture of `ic` for a box w by h pixels, written to `out` as w * h
 * RGBA pixels with straight alpha: the smallest picture that need not be
 * made larger -- one side at least the box's -- or the largest, scaled by
 * area to fit it and centred, the rest transparent. What every backend and
 * the bar make their own of, so that each place chooses alike. */
void app_icon_fit(const AppIcon *ic, int w, int h, uint8_t *out);
/* The bar's icon, drawn at (x, y) in points DECO_ICON a side, its image
 * made again where the scale moved (render thread, inside the overlay). */
void deco_icon_draw(App *a, const FnlDrawState *ds, int x, int y);

/* Restrict what the *next* flush touches to this rectangle, or to the whole
 * framebuffer when it is NULL. fnl_overlay_clip()'s, and the veil's. */
void overlay_scissor(App *a, const FnlRect *r);

/* ---- draw.c ---------------------------------------------------------------
 * What the library draws for itself, and the geometry both the drawing and
 * the renderer's recording place things by. Render thread. */
int logical_w(const App *a);
int logical_h(const App *a);
/* Recompute the pub_* block from what the render thread has just built, and
 * publish it under App::lock. Called once a frame, after the rebuild that
 * settles App::extent and before the frame is recorded, so on_overlay is
 * answered with this frame's figures. */
void app_publish_window(App *a, const FnlDrawState *ds);

void content_px(const App *a, const FnlDrawState *ds, int *x, int *y, int *w,
				int *h);
/* What every renderer sizes the same way: the window's buffer, under the
 * renderer's own limits (a zero `max` axis is no limit), and where a scene
 * rendered smaller lands in the area. See draw.c. */
Extent app_buffer_extent(App *a, Extent min, Extent max);
Extent app_buffer_room(const App *a, Extent e, Extent max);
bool app_buffer_room_fits(const App *a, Extent e, Extent room);
/* Whether the window's size has stood long enough for images its own size
 * (App::size_at). */
bool app_buffer_at_rest(const App *a);
void scene_dst_rect(int scene_w, int scene_h, int area_w, int area_h, int *x,
					int *y, int *w, int *h);
bool scene_at_area(const App *a, const FnlDrawState *ds);

/* The whole overlay in one call, in the order the flush invariant requires.
 * The renderer sets where the drawing lands before calling and clears it
 * after. */
FNL_MUST_USE FnlResult draw_overlay(App *a, const FnlDrawState *ds,
									uint32_t img);

/* frame.c -- the frame policy, shared by every renderer. */
void *render_loop(void *arg);
/* [render] Whether a move the library is about to make may be made now:
 * at once with no veil asked for, else once the veil has come down and a
 * frame of it has been presented. Starts the fade where none is under
 * way, and the caller asks again each turn until it answers yes. Takes
 * App::lock, so never asked with it held. */
bool app_veil_gate(App *a);
/* [render] The veil back up for a move the gate let through and that is not
 * made after all, from the level its fade had reached. */
void app_veil_lift(App *a);
/* [render] The renderer's answer to App::snap_owed: `px` the frame it just
 * drew, `pitch` bytes a row, `bgra` its byte order, copied and kept as
 * App::snap, BGRA; or a decline, where no frame can be read back here. */
void app_snapshot_set(App *a, const void *px, int w, int h, size_t pitch,
					  bool bgra);
void app_snapshot_decline(App *a);

/* readback.c -- a screenshot (fnl_screenshot_request()). A frame is asked
 * for, copied by the device in the submit that draws it, seen to be there by
 * a later turn, and copied out by the thread that takes it. */
typedef enum {
	STILL_NONE  = 0,
	STILL_OWED  = 1, /* the next frame drawn copies itself */
	STILL_DRAWN = 2, /* submitted, and the device not known to be done */
	STILL_READY = 3, /* App::still_px is it */
	STILL_TAKEN = 4, /* a caller's thread is reading App::still_px */
} StillPhase;
/* [render] Once a turn, ahead of its wait: the buffer a frame will copy
 * itself into is made there, where the time is spare, and not between the
 * latch and the present. */
void app_still_turn(App *a);
/* [render] The renderer's side, in draw_frame(): whether this frame is to
 * copy itself, what of the window's image, and either that it was submitted
 * with the copy in it or that no copy can be had. */
bool app_still_owed(const App *a);
FnlRect app_still_rect(const App *a, const FnlDrawState *ds);
void app_still_drawn(App *a, const FnlRect *r);
void app_still_decline(App *a);
/* [render] FnlRendererVtbl::still_poll's answer, the device done: `px` is
 * the rectangle's first pixel, the renderer's until still_free() or
 * app_still_detach(). */
void app_still_ready(App *a, const void *px, size_t pitch, FnlPixelFormat fmt);
/* The renderer's buffer is about to go with its device: a frame in it is
 * kept, one on its way asked for again. On the thread tearing down. */
void app_still_detach(App *a);
/* [render] What the window server is told about the buffer about to be
 * committed: its geometry, its scale and, when `cfg_pending`, the ack of the
 * configure it answers. Called by the renderer immediately before the
 * present and nowhere else: the geometry and scale are double-buffered, so
 * sent any earlier they ride whatever commit comes first -- an older frame's,
 * under the older configure. */
void app_surface_sync(App *a, uint32_t cfg_serial, bool cfg_pending);

/* The frame clock: App::frame_pin held at a time, or the wall's own seconds
 * since App::started_at where it runs. A held clock is what the MCP port's
 * `record` steps a frame at a time, and what a capture at a named time asks
 * for. */
static inline bool app_frame_pinned(const App *a, double *seconds)
{
	const uint64_t u = fnl_atomic_load_u64(&a->frame_pin);
	if (u == FRAME_PIN_LIVE)
		return false;
	double d;
	memcpy(&d, &u, sizeof d);
	if (d != d)
		return false;
	*seconds = d;
	return true;
}

static inline void app_frame_pin_set(App *a, double seconds)
{
	uint64_t u;
	memcpy(&u, &seconds, sizeof u);
	fnl_atomic_store_u64(&a->frame_pin, seconds == seconds ? u : FRAME_PIN_LIVE);
}

static inline void app_frame_pin_clear(App *a)
{
	fnl_atomic_store_u64(&a->frame_pin, FRAME_PIN_LIVE);
}

static inline double app_frame_time(const App *a)
{
	double d;
	return app_frame_pinned(a, &d) ? d : now_seconds() - a->started_at;
}

/* Whether a window at rest keeps its cost figures measured, for the program
 * or for a client of the MCP port. */
static inline bool app_cost_sampling(const App *a)
{
	return fnl_atomic_load_bool(&a->cost_sampling) ||
		   fnl_atomic_load_bool(&a->cost_sampling_mcp);
}

/* fopen() of a path in UTF-8, which every string at the API and the MCP port
 * is and the C runtime's narrow paths on Windows are not. */
static inline FILE *app_fopen(const char *path, const char *mode)
{
#if defined(_WIN32)
	wchar_t wpath[1024], wmode[8];
	if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wpath,
							 (int)(sizeof wpath / sizeof wpath[0])) ||
		!MultiByteToWideChar(CP_UTF8, 0, mode, -1, wmode,
							 (int)(sizeof wmode / sizeof wmode[0])))
		return NULL;
	return _wfopen(wpath, wmode);
#else
	return fopen(path, mode);
#endif
}

#endif /* APP_H */
