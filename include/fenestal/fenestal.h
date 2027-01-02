/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Fenestal -- a window, a device, a frame loop and a text overlay, wrapped
 * around a scene that is yours.
 *
 * ---- scope ----------------------------------------------------------------
 *
 *   - a window, created with the app: fnl_init() gives you the host and its
 *     first window at once, and fnl_window_create() is the door to another on
 *     the same host. The app is the window's handle, and the host -- the
 *     connection, the pump, the signal handlers and the GPU ranking -- is the
 *     program's; fnl_run() and fnl_pump() are the host's, and everything a
 *     window does goes through the app. A host runs one render thread per
 *     window under its one pump; a window closed during a run is joined by the
 *     pump and freed by fnl_shutdown().
 *   - events are queued and you drain them, rather than being called back.
 *     One stream carries both what the user did and what the library did
 *     about it, so the two arrive in an order you can rely on. See
 *     fnl_poll_event().
 *   - Wayland, X11, Win32 and Cocoa (macOS) -- and on Linux and FreeBSD a bare
 *     display with no window server at all (KMS), where the window is the
 *     output --
 *     drawn with Vulkan, Direct3D 12 or Metal.
 *   - the window wears this library's own titlebar, or one you draw in its
 *     place with fnl_titlebar_custom() -- never the window manager's frame,
 *     and never none. Fullscreen drops the bar for as long as it lasts.
 *
 * Nothing below calls exit().
 *
 * ---- stability ------------------------------------------------------------
 *
 * This is the 1.2 header. Before 1.0 a minor release (0.9 to 0.10) could
 * rename, change or remove anything, and CHANGELOG.md says what moved then.
 * From 1.0 the promise is this, at the source and at the binary, for the
 * 64-bit systems the library is built for:
 *
 *   - a program built against 1.x builds and runs against every later 1.y.
 *     fnl_init() accepts a header whose minor is not above the library's, and
 *     the shared object's symbols are versioned by the release that added
 *     them, so a program built against 1.3 is refused by a 1.2 loader and not
 *     at its first call. The patch is never compared.
 *   - nothing declared here is removed or changed in meaning within a major.
 *     A function that is replaced is marked FNL_DEPRECATED, which warns, in a
 *     release before the major that removes it (written after `FNL_API` and
 *     before the return type).
 *   - an enum's values are kept and new values are appended. An event type,
 *     key or cursor you do not recognise is from a newer library: ignore it.
 *     The *_COUNT members are counts, not values, and grow when one is added.
 *     The names fnl_key_name() returns, and fnl_key_from_name() accepts, are
 *     stable: a program may keep them in a config file.
 *   - a struct you pass in grows at its end, and its `size` field is how an
 *     older caller is told apart: FnlInitDesc, FnlWindowDesc, FnlCallbacks
 *     and the interop FnlVulkanSetup, and FnlFrameStats, which has `size`
 *     too; and from 1.2 FnlPicture, FnlAudioDesc, FnlAudioSoundDesc,
 *     FnlAudioVoiceParams, FnlAudioListener, FnlAudioBusParams and
 *     FnlAudioReverb, and FnlPadState and FnlAudioDevice, which the library
 *     fills as far as the `size` the caller set. FnlFrameSample and
 *     FnlFrameShown grow by their `stride`. A field is only ever *appended*:
 *     what lies in the tail padding of a struct is not a field, since an
 *     older caller leaves it indeterminate, and the ABI check refuses a field
 *     placed there.
 *   - a struct the library fills into your storage and that has neither
 *     `size` nor `stride` is frozen: FnlEvent, FnlMode, FnlOutputColor,
 *     FnlOverlayCounts, FnlColor, FnlAudioInfo and the interop Fnl*Gpu,
 *     *SceneLayout and *Scene structs. FnlIconImage, FnlBinding and FnlGlyph
 *     are frozen too, since an array of them is passed in. A new kind of
 *     event does not grow
 *     FnlEvent: its payload fits the union, or is fetched by length and a
 *     getter, as the composition and the clipboard are. FnlFrame is the
 *     library's own, handed to your callbacks by pointer, and may be
 *     appended to.
 *   - a descriptor's strings (title, gpu_name, app_id, app_name) are copied
 *     and cut where they are longer than the library keeps, on a character
 *     boundary.
 *
 * What stays outside the promise: the text the diagnostics print
 * (echo_events, frame_times, the log lines), which is for people and the
 * harness and not for parsing, and the MCP port's own tools and their
 * replies, which are for an agent -- the program's tools, the calls that
 * add them and FnlInitDesc::mcp_socket are inside it; and the FNL_*
 * environment variables that are diagnostics -- FNL_BACKEND, FNL_RENDERER,
 * FNL_COLOR and FNL_GPU (a choice made from outside a program) are
 * contract; FNL_VSYNC, FNL_MAX_FPS, FNL_ECHO_EVENTS, FNL_MCP, FNL_GPU_RANK,
 * FNL_GPU_DRIVER, FNL_KMS_LAYOUT, FNL_SCALE120, FNL_LATE_LATCH_MS,
 * FNL_VK_VALIDATION, FNL_NO_INPUT_METHOD and every other are test and
 * tuning fixtures that may change meaning or go in any release. A library
 * built with -DFNL_DEV_TOOLS=OFF has no MCP port, its calls answering as for
 * a window without one, and reads none of the variables that are there for
 * developing a program (README *Environment variables*).
 *
 * What 1.0 is not: touch, pen and gamepad input, which 1.2 adds;
 * always-on-top, opacity and attention requests; a runtime move or a
 * minimum and maximum size of the window; clipboard images, rich text and
 * drag and drop (plain text is in); popups and dialogs; 32-bit targets;
 * fonts other than the baked faces -- no font file is read, and what 1.3
 * adds is pictures of characters the program drew itself
 * (fnl_glyphs_add()); a log sink or a colour of a window's
 * own (the sink is the process's, the colour a host's);
 * a per-pixel motion input to FNL_AA_TAAU (the one vector is the contract);
 * and the Vulkan, Direct3D 12 and Metal capabilities beyond what each interop
 * header says. They are not promised and may be added in a 1.x. HDR
 * (FNL_COLOR_EXTENDED_LINEAR, FNL_COLOR_PQ) is experimental until the
 * semantics have been seen on panels: its API is stable, what a given
 * output does with it is not promised.
 *
 * ---- thread affinity ------------------------------------------------------
 *
 *   [main]     the thread that called fnl_init.
 *   [any]      safe from any thread.
 *   [overlay]  only from inside the on_overlay callback, on the thread that
 *              runs it. The overlay calls are these; outside that callback
 *              they draw nothing rather than misbehave. The image calls
 *              (fnl_image_*) are the exception: on_gpu_created and a
 *              fnl_post() run on that thread too, and an image is made,
 *              asked about or destroyed there.
 *   [render]   only from inside a device callback -- on_gpu_created,
 *              on_record or on_record_window, and on_overlay where the
 *              function's text names it -- on the thread that runs it, which
 *              for the first on_gpu_created is the one that called
 *              fnl_run(). Outside them it does nothing.
 *
 * The library owns a render thread of its own once fnl_run() is called -- one
 * per window. It is not yours to start, stop or join. What runs on it that
 * you write is on_record, on_record_window, on_overlay, every device callback
 * after the first on_gpu_created, and what fnl_post() was given.
 *
 * A window's callbacks run on the thread that runs that window's frame, and
 * every callback is handed the window's app. Two windows' callbacks are two
 * threads: a host with N windows has N render threads, and each app's own
 * state is its own. What is shared -- the connection, the pump, the signal
 * handlers, the ranking -- is the host's and is touched only from the thread
 * that pumps it.
 */

#ifndef FENESTAL_H
#define FENESTAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Hidden by default (-fvisibility=hidden), exported by name. A static build
 * must define FNL_STATIC so that the Windows import attribute is not applied
 * to a symbol that lives in the same image. */
#if defined(_WIN32) && !defined(FNL_STATIC)
#ifdef FNL_BUILD
#define FNL_API __declspec(dllexport)
#else
#define FNL_API __declspec(dllimport)
#endif
#elif defined(FNL_BUILD)
#define FNL_API __attribute__((visibility("default")))
#else
#define FNL_API
#endif

/* A compile-time assertion, in whichever spelling the including language has:
 * a bare _Static_assert would make this header unusable from C++. */
#ifdef __cplusplus
#define FNL_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define FNL_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

#define FNL_VERSION_MAJOR 1
#define FNL_VERSION_MINOR 2
#define FNL_VERSION_PATCH 0
#define FNL_VERSION                                                            \
	((FNL_VERSION_MAJOR << 16) | (FNL_VERSION_MINOR << 8) | FNL_VERSION_PATCH)

/* A declaration that still works and is going away: it warns where it is
 * used, with the message naming its replacement. */
#if defined(__cplusplus) && __cplusplus >= 201402L
#define FNL_DEPRECATED(msg) [[deprecated(msg)]]
#elif defined(__GNUC__) || defined(__clang__)
#define FNL_DEPRECATED(msg) __attribute__((deprecated(msg)))
#else
#define FNL_DEPRECATED(msg)
#endif

/* The library that actually loaded, which a shared build lets differ from the
 * header that was compiled against. fnl_init compares them. */
FNL_API uint32_t fnl_version(void); /* [any] */

/* ---- results -------------------------------------------------------------
 * Negative is failure and zero is success, so `if (r < 0)` is the test and a
 * non-zero success can be added later without breaking a caller. */
typedef enum {
	FNL_OK      = 0,
	FNL_SKIPPED = 1, /* nothing to do; not an error */

	FNL_ERR_UNSUPPORTED      = -1,
	FNL_ERR_NO_DISPLAY       = -2, /* no compositor / no window server */
	FNL_ERR_NO_DEVICE        = -3, /* no GPU that can present here */
	FNL_ERR_OUT_OF_MEMORY    = -4,
	FNL_ERR_DEVICE_LOST      = -5, /* internal: no entry point returns it;
	                                  the device is rebuilt and
	                                  on_gpu_lost / on_gpu_created say so.
	                                  Reserved, value pinned */
	FNL_ERR_INVALID_ARGUMENT = -6,
	FNL_ERR_VERSION_MISMATCH = -7,
	FNL_ERR_SYSTEM           = -8, /* refused; see fnl_last_error */
} FnlResult;

typedef enum {
	FNL_LOG_ERROR = 0,
	FNL_LOG_WARN  = 1,
	FNL_LOG_INFO  = 2,
	FNL_LOG_DEBUG = 3
} FnlLogLevel;

/* One of the library's own titlebar controls, for
 * FnlInitDesc::no_titlebar_controls. The antialiasing modes -- FSAA, MLAA
 * and TAAU, and none -- are one drop-down and one bit: they are the choice of
 * how the scene is sampled, and exclude each other. The vsync checkbox has a
 * bit of its own, and the frame-rate spin box another: a program
 * that leaves the other controls out by name has to name these too, or pass
 * FNL_TITLEBAR_ALL. The spin box types an integer, 0 for no cap, takes a
 * wheel notch as a step, and names the display's refresh in its place while
 * vsync is on. */
#define FNL_TITLEBAR_ANTIALIAS (1u << 0) /* the antialiasing drop-down */
#define FNL_TITLEBAR_SCALE (1u << 1)     /* the render-scale checkbox  */
#define FNL_TITLEBAR_OUTPUT (1u << 2)    /* the output box             */
#define FNL_TITLEBAR_GPU (1u << 3)       /* the GPU box                */
#define FNL_TITLEBAR_MODE (1u << 4)      /* the size or mode drop-down */
#define FNL_TITLEBAR_VSYNC (1u << 5)     /* the vsync checkbox         */
#define FNL_TITLEBAR_FPS (1u << 6)       /* the frame-rate spin box    */
#define FNL_TITLEBAR_ALL (0xffffffffu)

/* A result's name, a string literal the library owns for its life. It leaves
 * fnl_last_error()'s text as it was, so a caller may print both in one call
 * -- `fprintf(stderr, "%s: %s", fnl_result_str(rc), fnl_last_error())` -- in
 * either order C evaluates the arguments. */
FNL_API const char *fnl_result_str(FnlResult r); /* [any] */
/* The last failure on this thread, in full. Thread-local, and valid until the
 * next Fenestal call on the same thread. */
FNL_API const char *fnl_last_error(void); /* [any] */
/* The same text, copied into your own buffer, where the one above is valid
 * only until the next Fenestal call on this thread -- one call too few to log
 * it after anything else. Returns the length the text would have, terminator
 * not counted, as snprintf does: the bytes written where it fits, and the
 * would-be length where it was cut. A `cap` of 0 writes nothing and returns
 * the length. */
FNL_API size_t fnl_error_copy(char *dst, size_t cap); /* [any] */

/* One line, no trailing newline, no ownership. Called from any thread the
 * library owns, the render thread included. */
typedef void (*FnlLogFn)(void *ud, FnlLogLevel lvl, const char *msg);

/* Drop lines below this before they reach the sink: FNL_LOG_WARN silences the
 * INFO lines a release build does not want, without every caller filtering
 * them. FNL_LOG_DEBUG, the default, is everything; FNL_LOG_ERROR alone is
 * what went wrong. Two of the diagnostics, frame_times and the GPU list,
 * print at INFO; echo_events writes to stderr, past the sink and this level
 * alike. */
FNL_API void fnl_set_log_level(FnlLogLevel lvl); /* [any] */
/* The log sink (FnlInitDesc::log) and this level are the process's, one of
 * each: a second fnl_init() on another host re-points them for the first
 * as well, and fnl_window_create() takes neither. */

/* Which renderer draws: Vulkan, Direct3D 12 (Windows) or Metal (macOS). A build
 * has one or several -- every one its system has -- and the caller says which
 * it has a scene for, in FnlInitDesc::renderer (that one) or ::renderers (any
 * of these). Asking for one this build does not have is FNL_ERR_UNSUPPORTED
 * rather than a fallback; fnl_renderer() reports which it is, and the matching
 * interop header is fnl_vulkan.h, fnl_d3d12.h or fnl_metal.h. */
typedef enum {
	FNL_RENDERER_DEFAULT = 0,
	FNL_RENDERER_VULKAN  = 1,
	FNL_RENDERER_D3D12   = 2,
	FNL_RENDERER_METAL   = 3
} FnlRenderer;

/* A renderer's bit in FnlInitDesc::renderers. ANY is every renderer, for a
 * caller that draws no scene of its own -- the overlay alone -- and so has
 * no API to name. */
#define FNL_RENDERER_BIT(g) (1u << (unsigned)(g))
#define FNL_RENDERERS_ANY 0xffffffffu

/* Which window server the program is on, from fnl_backend(). Where one
 * matters to a caller -- KMS, where the window is the output, or Wayland,
 * where the compositor places the window -- compare this and not the name
 * fnl_backend_name() prints. The values are pinned for FnlKey's reason. */
typedef enum {
	FNL_BACKEND_DEFAULT = 0, /* no window yet, or none this build knows */
	FNL_BACKEND_WAYLAND = 1,
	FNL_BACKEND_X11     = 2,
	FNL_BACKEND_KMS     = 3,
	FNL_BACKEND_WIN32   = 4,
	FNL_BACKEND_COCOA   = 5
} FnlBackend;

/* ---- colour --------------------------------------------------------------
 *
 * The colour of the window's pixels: the transfer function and primaries the
 * output encodes, and how far above SDR white it goes.
 *
 * The *scene* writes linear light in every one of the three: an sRGB target
 * encodes it in hardware as it is written, a floating-point one holds it as
 * it is, and the library encodes for PQ -- converting sRGB's primaries to
 * BT.2020's on the way -- in the pass that presents. So a shader that authors
 * light has only to write linear values; what changes under HDR is how far
 * above 1.0 they may go (FnlOutputColor::peak). The library's own overlay and
 * titlebar are SDR content and are drawn at SDR white.
 *
 * The values are pinned for FnlKey's reason; append only. */
typedef enum {
	FNL_COLOR_SRGB            = 0, /* sRGB primaries and transfer; SDR        */
	/* Linear light over sRGB primaries, above 1.0 allowed: what a system
	 * that maps linear light itself takes (scRGB, macOS's extended range). */
	FNL_COLOR_EXTENDED_LINEAR = 1,
	/* BT.2020 primaries, ST 2084 (PQ). The library encodes. */
	FNL_COLOR_PQ              = 2,
	FNL_COLOR_COUNT                /* a count; grows if a space is added */
} FnlColorSpace;

/* What a frame's target holds, and how far above SDR white the output can
 * go. FnlFrame reports it once a frame; fnl_output_color() and
 * FNL_EVENT_COLOR answer the same thing outside one.
 *
 * Light is authored relative to **SDR white**, the 1.0 a colour picker's
 * sRGB white is. `sdr_scale` is that value in the target's own unit: 1.0
 * wherever the target's white *is* SDR white, and sdr white / 80 on a scRGB
 * swapchain, whose 1.0 is 80 nits. Multiply linear light by it before
 * writing. `peak` is the output's brightest, in the same units of SDR white
 * -- 1.0 on an SDR output -- so a scene tone-maps to it or lets what is
 * above clip. */
typedef struct {
	FnlColorSpace space;
	float         sdr_scale;
	float         peak;
} FnlOutputColor;

/* A question about the system the system may not answer. Since 1.3. */
typedef enum {
	FNL_ANSWER_UNKNOWN = 0,
	FNL_ANSWER_NO      = 1,
	FNL_ANSWER_YES     = 2,
} FnlAnswer;

/* What the output the window is on can show, and what the system has it
 * doing -- read by fnl_output_hdr(), whether or not the window is drawn in
 * HDR. Every figure is the system's own: one it does not give is negative,
 * and never a guess in its place. Which system gives which is in DESIGN
 * (*What an output says of HDR*).
 *
 * Append-only and read by prefix: set `size` before the call. Since 1.3. */
typedef struct {
	size_t    size;    /* sizeof(FnlOutputHdr), set by the caller */
	FnlAnswer capable; /* the output can show HDR, on or off */
	FnlAnswer enabled; /* and does so now: HDR is on in the system */
	/* An HDR space asked for now would be granted
	 * (fnl_request_color()). Not the same as `enabled`: a Wayland
	 * compositor takes HDR frames for an SDR output and maps them down. */
	bool  offered;
	/* How many times SDR white the output's brightest is, as
	 * FnlOutputColor::peak counts it; 1.0 where HDR is off. */
	float headroom;
	/* In cd/m²: the brightest a small part of the screen gets, the
	 * brightest all of it does at once, black, and the white the desktop
	 * shows SDR at, which is the user's setting. */
	float peak_nits;
	float frame_nits;
	float black_nits;
	float white_nits;
	/* The primaries and the white point, as CIE 1931 x and y. */
	float red[2], green[2], blue[2], white[2];
} FnlOutputHdr;

typedef struct FnlApp FnlApp;

/* Declared in fnl_vulkan.h; FnlInitDesc::vulkan_setup points at one. */
struct FnlVulkanSetup;
/* Declared with fnl_set_binding() below; FnlInitDesc::bindings and
 * FnlWindowDesc::bindings point at an array of them. */
struct FnlBinding;

typedef struct {
	size_t size;             /* sizeof(FnlInitDesc) -- see the note below */
	uint32_t header_version; /* pass FNL_VERSION */

	/* NULL: one line to stderr. The process's, and every window's: it and
	 * `log_ud` stay good until the last window is shut down and the last
	 * sound stream closed, and past that for as long as fnl_init() may be
	 * called again, which says through them why it refused. */
	FnlLogFn log;
	void *log_ud;

	const char *title;       /* UTF-8; NULL for the default */
	/* The presentable area; 0 for the default, 1280x720 pixels. */
	int width_pt, height_pt;

	/* Install handlers for SIGINT/SIGTERM/SIGHUP, so that a captured pointer
	 * can never outlive the process. Off by default: a library that takes
	 * them unasked has stolen its host's shutdown. One the program was
	 * started ignoring (nohup's SIGHUP, a shell's `&`) stays ignored. */
	bool install_signal_handlers;

	/* Which graphics API: that one, or FNL_ERR_UNSUPPORTED. DEFAULT is
	 * whatever ::renderers below allows, and with that zero too, the build's
	 * own renderer where it has one -- a build of several refuses, since a
	 * caller that wrote one scene must not be handed another API. */
	FnlRenderer renderer;

	/* Hold a frame's state until most of the display period it will sit
	 * through has already passed, so what reaches the screen is that much
	 * newer. On unless disabled, and self-tuning unless pinned: a fixed
	 * delay is the diagnostic FNL_LATE_LATCH_MS in the environment, in
	 * milliseconds. The self-tuned delay differs between window servers and
	 * is expected to. */
	bool no_late_latch;

	/* Which GPU, on a machine that has more than one, by name: any part of
	 * the device's name as the startup log prints it, letter case aside --
	 * "intel", "1050". NULL or empty is no choice, and the pick is
	 * automatic: the highest-ranked device that can present to this window,
	 * discrete ahead of integrated, except Mesa's NVK on an NVIDIA GPU older
	 * than Turing, which runs at its boot clocks there and ranks after
	 * integrated. A name no device carries warns and falls back to
	 * automatic, so read back fnl_gpu_name().
	 *
	 * A number is not a descriptor field: FNL_GPU in the environment is read
	 * where no name is given, as an index (1 to 8) or else as a name, which
	 * steers a program that has no option for it. The index is one-based over
	 * the devices that can present, in the order the driver enumerates them
	 * -- Windows', on a hybrid laptop, follows what the *executable* asks of
	 * them (NvOptimusEnablement), so GPU 1 of one program is GPU 2 of the
	 * next -- or, once a ranking has figures for the display, over the ranked
	 * list's. The library logs that numbering at startup, a line per device,
	 * and fnl_gpu_count() and fnl_gpu_name_at() read the list back once there
	 * is a window (*choosing the GPU*). The numbering is the driver's and
	 * moves: a number is for a test that knows the machine, a name is the
	 * way to choose.
	 *
	 * On the KMS backend either may name a GPU that does not drive the
	 * display -- a laptop's NVIDIA GPU beside the Intel one with the panel.
	 * Its frames are then read back and copied onto the display, a few
	 * milliseconds a frame more than the display's own GPU takes.
	 *
	 * On the KMS backend FNL_GPU_DRIVER in the environment offers a move
	 * of an NVIDIA GPU between nouveau and NVIDIA's own kernel driver with
	 * the window open: an entry more in the list for each renderer,
	 * "<GPU>, on <driver>", which fnl_request_gpu() takes, the window then
	 * drawn on the GPU with that entry's renderer (fnl_gpu_renderer_at()).
	 * "nouveau" or "nvidia" also binds that one before the first
	 * frame, and "switch" keeps the one it is on -- though a GPU on
	 * nouveau whose NVIDIA module is not loaded yet is moved there and
	 * back once, before the window opens, to load it. The move is a root
	 * helper's, asked through a socket or through sudo (DESIGN *Another
	 * kernel driver, with the window open*). Under a window server, which
	 * may hold the GPU itself, it is refused with a line.
	 *
	 * The GPU list is ranked by each entry's measured frame rate on each
	 * display and mode, kept in the user's cache directory per program and
	 * backend: a GPU or display taken away keeps its figures, and the list
	 * is ordered by the window's display's where it has any.
	 *
	 * Nothing is measured unless the caller asks: FNL_GPU_RANK=calibrate,
	 * or the GPU box's last row, which measures every entry and says so with
	 * the time left, taking no input meanwhile, some 4 s an entry at most. A
	 * window whose display has no figure yet opens on the best elsewhere, or
	 * on the automatic pick where none is kept. The list
	 * is ordered by the window's display's figures, best first, and a window
	 * that names no GPU opens on its first entry; an index in FNL_GPU then
	 * counts that list, a name as before, and each still stands once a
	 * calibration ends: the window goes to that entry of the list, or back
	 * to the GPU named, where one asking for nothing goes to the first.
	 * FNL_GPU_RANK in the environment: calibrate measures again; keep uses a
	 * ranking and never measures; order orders the list and moves nothing;
	 * off reads none (DESIGN *Ranked by measured frame rate*). */
	const char *gpu_name;

	/* Report where each frame's wall clock went, a line each half second,
	 * through the log sink: the pacing throttle, the wait on the device, the
	 * recording, the submit and the present. A diagnostic, off by default.
	 * `wait` is the CPU sitting out work the GPU has already been given, so a
	 * frame that is slow *on the GPU* is slow there and nowhere else. The
	 * same figures as totals to read and subtract: fnl_frame_stats(). */
	bool frame_times;

	/* Print every event fnl_poll_event() returns, one line each on stderr,
	 * with the window's state stamped on the end:
	 *
	 *     EV motion 530.0 454.0 | area 1280x720 fs 0 max 0 cap 0 scale 120
	 *                             out HDMI-1 3840x2160
	 *
	 * (one line). For a test harness driving the window from outside.
	 * Setting FNL_ECHO_EVENTS=1 in the environment does the same for a
	 * program with no line for it. A diagnostic: the format is the harness's
	 * in tools/drive and is not a stable interface. */
	bool echo_events;

	/* The renderers the caller has a scene for, as FNL_RENDERER_BIT()s, where
	 * `renderer` is DEFAULT. fnl_init() tries those this build has in its own
	 * order -- on Windows Direct3D 12, Vulkan; on macOS Metal, Vulkan;
	 * on Linux Vulkan -- and steps past one that fails on this machine to
	 * the next, on the same window. fnl_renderer() says
	 * which it took, from on_gpu_created on. FNL_RENDERER in the
	 * environment ("vulkan", "d3d12", "metal") names one of them
	 * instead, which is taken or fails. */
	uint32_t renderers;

	/* The presentable area is the caller's own interface -- controls drawn
	 * with the overlay, a scene behind them or none at all -- so every press
	 * in it arrives as an FNL_EVENT_BUTTON and no click takes the pointer.
	 *
	 * What fnl_claim() buys for a panel, for a window that is nothing but
	 * panels: one flag in place of claiming the whole area again every frame
	 * and releasing the capture that a press landing on a stale claim took.
	 * The library's own titlebar, a bar of the caller's and the resize edges
	 * are unchanged -- those presses are decided before this is read. */
	bool content_is_ui;

	/* Controls of the library's own titlebar to leave out, as
	 * FNL_TITLEBAR_* bits; 0, the default, draws them all. A program with
	 * settings of its own has no use for an FSAA checkbox in its titlebar,
	 * and one that replaced the bar (fnl_titlebar_custom()) has none of
	 * them whatever this says -- but its own bar is not this bar's.
	 *
	 * Nothing else changes: the buttons, the drag strip and the resize
	 * edges are the window's and stay. A control left out is left out of
	 * the floor the library asks for, too. */
	uint32_t no_titlebar_controls;

	/* Read no GPU ranking, wherever FNL_GPU_RANK is unset: the list is not
	 * ordered by figures kept for the display and the window opens on the
	 * automatic pick (see gpu_name above). Nothing is measured either way
	 * unless the caller asks.
	 *
	 * For a program a person starts to use rather than to watch: the
	 * calibration is the testbed's and the harness's. FNL_GPU_RANK in the
	 * environment still decides where it is set. */
	bool no_gpu_ranking;

	/* The colour to present in: FNL_COLOR_SRGB (0, the default, SDR) or the
	 * HDR space asked for. A request and not a setting: a renderer takes the
	 * space named where its output offers it, another HDR space where that is
	 * the one the output has, and SDR where it has none of them -- and
	 * FnlFrame::color says what it got. FNL_COLOR in the environment
	 * ("srgb", "linear", "pq") names one instead, which is taken or fails,
	 * as FNL_RENDERER does. A window of a second window's descriptor has
	 * none: the colour is the host's, one device presenting them all.
	 * fnl_request_color() asks for another later. */
	FnlColorSpace want_color;

	/* The program's identity to the desktop, UTF-8 and copied, so a taskbar
	 * and a launcher can tell it from every other program built on this
	 * library. app_id is the reverse-DNS name the desktop file carries
	 * (Wayland's app id, the first half of X11's WM_CLASS, Win32's
	 * AppUserModelID); app_name is the name to show (X11's second WM_CLASS
	 * string, Vulkan's pApplicationName). NULL or empty is "fenestal" and
	 * "Fenestal" -- app_id inside a Flatpak is the sandbox's FLATPAK_ID,
	 * which names its desktop file and icons. Each is cut at 127 bytes, on
	 * a character boundary, and a control character or a byte that is no
	 * UTF-8 becomes a space. Cocoa
	 * and KMS have no such identity at run time and ignore both. A second
	 * window has the host's: FnlWindowDesc has none. */
	const char *app_id;
	const char *app_name;

	/* Where the first window opens, in points from the primary output's
	 * corner, when `positioned` is set: 0/0 is then a position like any
	 * other, and not "let the window server place it". X11, Win32 and Cocoa
	 * honour it; Wayland, where the compositor places windows, and KMS,
	 * where the window is the output, ignore it. */
	int x_pt, y_pt;
	bool positioned;

	/* What the scene needs of Vulkan beyond what the library itself
	 * enables: extensions, core features, a feature chain, an API version.
	 * NULL asks for nothing. Read when the instance and the device are
	 * built, on every build of them -- a device loss rebuilds -- so the
	 * structure and everything it points at must outlive the host. Used
	 * only where the renderer is Vulkan; see fnl_vulkan.h. */
	const struct FnlVulkanSetup *vulkan_setup;

	/* The library's own keys (FnlAction), bound otherwise than by default:
	 * each entry binds its action as fnl_set_binding() would, a later entry
	 * for the same action winning, and an action no entry names keeps its
	 * default. NULL and 0 change nothing. An entry the library cannot take
	 * -- an action, a key or a modifier bit it does not have -- refuses the
	 * descriptor with FNL_ERR_INVALID_ARGUMENT. Read during the call and not
	 * kept. Since 1.1. */
	const struct FnlBinding *bindings;
	size_t binding_count;

	/* The MCP port (see *the MCP port*), in FNL_MCP's words: "1" for the
	 * default socket, numbered for each window after the first, a path
	 * with a '/' or '\' in it for that socket, "tcp:<port>" for
	 * 127.0.0.1's port (since 1.2; 0 any free one), "0" for none. NULL leaves
	 * the choice to FNL_MCP; a value here is the program's own, and the
	 * environment does not override it -- "0" forbids the port. A process
	 * with more privilege than its caller -- given by its file (setuid,
	 * setgid, a file capability), or on Windows by the consent prompt --
	 * ignores FNL_MCP, and on Windows has no default socket either: "1"
	 * would put it where the user's every other program reaches it. Every
	 * window of the program opens its port by this, so a path suits a
	 * program of one window: a second says the path is taken. Copied.
	 * Since 1.1. */
	const char *mcp_socket;

	/* The scene can be handed over as pixels: a picture the program makes
	 * on the CPU, copied into the window's image rather than drawn. Where
	 * this is set and the window is drawn by Vulkan on a software device
	 * (lavapipe, which rasterises on the CPU), the library asks for the
	 * scene as FNL_TARGET_TRANSFER whenever it would otherwise ask for
	 * FNL_TARGET_DIRECT in SDR: the window's pass then loads the copy where
	 * it would have cleared the window and run the scene's shader over
	 * every pixel, and clears no depth, which on such a device are the
	 * frame's largest costs. A hardware GPU, another renderer, a render
	 * scale, antialiasing and HDR keep the targets they have, so a program
	 * that sets this still builds its pipelines for those (fnl_vulkan.h,
	 * fnl_vulkan_scene_image()). Since 1.2. */
	bool scene_transfer;

	/* The scene is a picture of the program's pixels, which the library
	 * draws (*the pixel scene*), and fnl_pixels_present() hands it each
	 * picture. The library has that scene for every renderer, so `renderers`
	 * may be left 0 here. It implies scene_transfer, the library making the
	 * picture on the CPU where the device would. Since 1.2. */
	bool pixel_scene;

	/* A close asked for by the window server -- its close button, Alt+F4,
	 * the Dock's Quit -- or by FNL_ACTION_CLOSE is a question, not a close:
	 * FNL_EVENT_CLOSE arrives and the window stays open until the program
	 * calls fnl_quit(), so a game can ask "leave?" or save first. Off, the
	 * default, the request closes the window as it always has, the event
	 * beside it -- but for the key, which closes with no event, as it did
	 * before 1.2. fnl_quit() always closes, and so do a signal the library
	 * handles (install_signal_handlers) and the end of the user's session
	 * (a logout or a shutdown, on Windows and macOS), which asks nobody:
	 * its event finds fnl_is_closing() true already, where a question's
	 * finds it false.
	 * A minimized window draws nothing to ask in: on Windows and macOS one
	 * closed from outside is brought back first, and elsewhere the event
	 * waits until the window is shown again. FNL_ACTION_CLOSE is Escape
	 * until bound otherwise, so a program that reads Escape itself gets the
	 * question as well as the key: fnl_set_binding() it to nothing.
	 * Since 1.2. */
	bool confirm_close;

	/* The library's diagnostic keys bound to nothing: F5's metrics panel
	 * (FNL_ACTION_METRICS) and F2's scene clock (FNL_ACTION_SCENE_CLOCK),
	 * which a program a person plays should not let one stumble on. An
	 * entry in `bindings` for either still binds it; fnl_set_binding()
	 * later does too. The window's own keys -- fullscreen, close, the
	 * pointer let go, the focus -- are left as they are. Since 1.2. */
	bool no_diagnostic_keys;

	/* The output the window opens on, by the name fnl_output_name_at()
	 * gives it ("DP-1", "DISPLAY2"); NULL or empty is the window server's
	 * choice. The name is kept until the window knows its outputs, which
	 * is some frames after fnl_init() on most window servers, and then
	 * asked for once as fnl_request_output() asks -- so under Wayland it
	 * moves only a window that is also fullscreen. A name no output has
	 * within ten seconds is given up with a line through the log sink.
	 * Copied. Since 1.2. */
	const char *output_name;

	/* A touchscreen's first contact is not also the pointer for the caller:
	 * no FNL_EVENT_BUTTON, _MOTION, _ENTER or _LEAVE is made from it, and
	 * the program reads FNL_EVENT_TOUCH_* alone. The library's titlebar
	 * follows the finger either way. Off, the default, a program written for
	 * a mouse works under a finger as it stands. A pen is the pointer
	 * whatever this says. Since 1.2. */
	bool no_touch_pointer;

	/* Read gamepads and joysticks (*gamepads and joysticks*), for every
	 * window of the program; and with pads_in_background, deliver their
	 * events while no window of it has the focus, which a game played
	 * beside another program's window wants and a game in the background
	 * should not. Since 1.2. */
	bool pads;
	bool pads_in_background;
} FnlInitDesc;

/* Every descriptor's first field is its own sizeof, which is the ABI story
 * for the shared build: a caller compiled against an older header passes a
 * smaller struct, and the library reads only the fields that existed then and
 * defaults the rest. A size larger than this build's is
 * FNL_ERR_VERSION_MISMATCH; one smaller than a field the struct must have,
 * or not a multiple of its alignment, is FNL_ERR_INVALID_ARGUMENT. */

/* ---- a second window ------------------------------------------------------
 *
 * fnl_init() gives you the host and its first window together. A second window
 * on the same host is fnl_window_create(), which takes this -- the per-window
 * half of FnlInitDesc. The host's half (the log sink, the signal handlers, the
 * renderer list, the GPU ranking) is the first window's and stays the host's;
 * it is not repeated here.
 *
 * The first window's descriptor is FnlInitDesc, so a program that opens one
 * window fills that and nothing else. A program that opens two fills an
 * FnlInitDesc for the first and one of these for each after it. */
typedef struct {
	size_t size;             /* sizeof(FnlWindowDesc) -- see the note above */
	uint32_t header_version; /* pass FNL_VERSION */

	const char *title; /* UTF-8; NULL for the default */
	/* The presentable area; 0 for the default, 1280x720 pixels. */
	int width_pt, height_pt;

	/* A position on the desktop, in points from the primary output's corner,
	 * where `positioned` below is set; otherwise the window server places
	 * the window. X11, Win32 and Cocoa honour it; a window server that
	 * places windows itself (Wayland) or that is the output (KMS) leaves it
	 * to the desktop, which is where those put a window anyway. */
	int x_pt, y_pt;

	/* Which GPU this window opens on, by name, as FnlInitDesc::gpu_name
	 * (FNL_GPU in the environment is read as it is there). A second window
	 * naming no GPU takes the host's ranking for its display, and where none
	 * is kept its own automatic pick. Where the renderer keeps one device
	 * for every window (Vulkan), the GPU is the host's: a name naming
	 * another is not used, and the log says so. */
	const char *gpu_name;

	/* The window's own settings, as FnlInitDesc's: the presentable area is
	 * the caller's interface (content_is_ui), the titlebar controls to leave
	 * out (no_titlebar_controls) and the frame times. The renderer, its
	 * list, the surface scale (FNL_SCALE120), the colour and the program's
	 * identity are the host's -- one graphics API a program -- and the
	 * callbacks are this window's, given to the door rather than here. */
	bool content_is_ui;
	uint32_t no_titlebar_controls;
	bool frame_times;

	/* x_pt and y_pt are a position, 0/0 included. Appended last: a field
	 * placed in what was tail padding is an ABI change, not an addition
	 * (see *stability*). */
	bool positioned;

	/* This window's own keys, as FnlInitDesc::bindings binds the first
	 * window's: bindings are a window's, and a second window starts from
	 * the defaults, not from the first's. A pointer first, so that the
	 * field begins past the old end rather than in its tail padding. Since
	 * 1.1. */
	const struct FnlBinding *bindings;
	size_t binding_count;

	/* The scene can be handed over as pixels, as FnlInitDesc::scene_transfer
	 * offers it for the first window. Since 1.2. */
	bool scene_transfer;

	/* The scene is the program's pixels, as FnlInitDesc::pixel_scene makes
	 * it for the first window. Since 1.2. */
	bool pixel_scene;

	/* As FnlInitDesc's three of these names, for this window. Since 1.2. */
	bool confirm_close;
	bool no_diagnostic_keys;
	const char *output_name;

	/* As FnlInitDesc::no_touch_pointer, for this window. Pads are the
	 * program's, and the first window's descriptor says whether there are
	 * any. Since 1.2. */
	bool no_touch_pointer;
} FnlWindowDesc;

/* ---- the frame -----------------------------------------------------------
 *
 * Where the scene is drawn, which decides what a pipeline must be compatible
 * with. A pipeline belongs to the render pass it was built against, and to
 * its sample count, so content that can be scaled or multisampled needs one
 * per target. Build all three at on_gpu_created time and index them by what
 * FnlFrame reports.
 *
 * Which one a frame uses is the library's to decide, from the render scale and
 * the antialiasing mode. FNL_TARGET_TRANSFER is no pass at all: the window's
 * own image, outside any pass, which the scene fills by copying its pixels
 * in. A window is asked for it only where the program offers it
 * (FnlInitDesc::scene_transfer) and the device would draw the scene on the
 * CPU anyway; it has no pipeline to build, and the renderer's header says
 * what to record (fnl_vulkan_scene_image()). Since 1.2. */
typedef enum {
	FNL_TARGET_DIRECT       = 0, /* the swapchain, single-sampled */
	FNL_TARGET_OFFSCREEN    = 1, /* an image the frame then scales onto it */
	FNL_TARGET_OFFSCREEN_MS = 2, /* multisampled, resolved into that image */
	FNL_TARGET_TRANSFER     = 3, /* the swapchain, filled by a copy */
	FNL_TARGET_COUNT             /* a count; grows if a target is added */
} FnlSceneTarget;

/* What on_record, on_record_window and on_overlay are drawing for. `index`
 * and `time` are the frame this recording is made for, and a renderer that
 * keeps its recordings shows one on later frames too: neither is a clock the
 * picture follows. Anything that moves goes by scene_time, or by
 * fnl_invalidate().
 *
 * `target` names the pass the callback records into. It is
 * FNL_TARGET_OFFSCREEN under FNL_AA_MLAA, FNL_AA_TAAU and
 * fnl_set_supersample() at the window's own size as well: the scene is drawn
 * into an image, and the filter or the fetch after it is what writes the
 * window. */
typedef struct {
	uint64_t index; /* presents, all time */
	double time;    /* seconds since the window opened */

	int area_w_px, area_h_px; /* the presentable area */
	/* What the scene is being rendered at: the render grid, not the image
	 * it resolves into. Equal to the area under FNL_TARGET_DIRECT; smaller
	 * when a render scale is pinned, larger than the base image when
	 * supersampling is on (fnl_set_supersample()). */
	int scene_w_px, scene_h_px;

	FnlSceneTarget target;
	int samples; /* what FSAA actually got, or 1 */

	/* Seconds into the scene's animation, or 0 while motion is off. Use this
	 * rather than `time` for anything that moves: a change in it is a reason
	 * to record the frame, so frozen at zero a still window records
	 * nothing. A float, whose steps grow with the time: 8 ms after 18 hours
	 * and 31 ms after 73, where a 60 Hz frame repeats the one before it. A
	 * program left running that long restarts it, off and on
	 * (fnl_set_scene_motion()), or keeps a clock of its own and calls
	 * fnl_invalidate(). */
	float scene_time;
	/* The subpixel offset this frame's scene is to be rasterised at, in
	 * pixels of the scene, for a temporal accumulation to gather its samples
	 * from: shift every vertex by `2 * jitter_x / scene_w_px` in clip-space
	 * x, multiplied by its w so the perspective divide keeps it --
	 * `clip.x += (2 * jitter_x / scene_w_px) * clip.w`, and the same on y
	 * (the demos fold it into the projection's z column, which multiplies
	 * z, and w is -z there). A constant added to clip.x instead is divided
	 * away in proportion to depth. Zero unless FNL_AA_TAAU is in force and
	 * the scene is moving, or stopped within the last few frames, which are
	 * drawn on so that what then stands is antialiased; a caller that draws
	 * without it loses the accumulation and nothing else. */
	float jitter_x, jitter_y;

	/* The colour of the target this frame draws into: what its values mean,
	 * and how far above SDR white the output can show. The scene is linear
	 * light in every space; multiply by color.sdr_scale and tone-map to
	 * color.peak. See FnlOutputColor. */
	FnlOutputColor color;

	/* The recording slot this frame is recorded for, below `slot_count`.
	 * Memory the scene writes each frame and the GPU reads -- a mapped
	 * buffer a draw sources -- wants a copy a slot, written in on_record
	 * for that slot alone: the library calls on_record for a slot only once
	 * every submission that recorded it before has finished, so the copy is
	 * the caller's to write. Under Vulkan a slot is a swapchain image, and
	 * the image's recording is kept and submitted again while nothing calls
	 * for a new one, its copy read each time; under Direct3D 12 and Metal it
	 * is a frame in flight, recorded anew every frame. on_record_window and
	 * on_overlay are handed the same pair, and what one of them writes for
	 * its draws is safe on the same terms. `slot_count` changes when the
	 * swapchain is rebuilt, up or down, and a frame still in flight may read
	 * a copy past the new count, so keep every copy until on_gpu_lost. Since
	 * 1.1. */
	uint32_t slot;
	uint32_t slot_count;

	/* Whether what the scene writes is stored as written, with no encode
	 * after it, so a scene that composites in linear light encodes sRGB on
	 * output itself: an SDR window whose format has no _SRGB view. False
	 * where the target encodes on write or keeps linear light (an _SRGB
	 * format, or HDR's float one). True under FNL_TARGET_TRANSFER whatever
	 * the window's format: its bytes are copied as they are stored
	 * (fnl_vulkan.h). What the scene's colour space says, FnlFrame::color,
	 * it reads either way. Since 1.2. */
	bool encode_srgb;
} FnlFrame;

/* Antialiasing. The values are pinned for FnlKey's reason; what refuses the
 * three modes is with fnl_set_antialias() further down. */
typedef enum {
	FNL_AA_NONE = 0,
	FNL_AA_MSAA = 1, /* deprecated: multisampling (geometry coverage)  */
	FNL_AA_MLAA = 2, /* deprecated: a post-process over the scene     */
	/* Temporal upscaling: every frame is rendered at a subpixel offset
	 * (FnlFrame::jitter_x) and resolved into the window's image with the
	 * frames before it, which is what recovers detail a bilinear stretch of a
	 * small scene throws away. Needs the scene to move to gather samples; a
	 * still scene keeps the image it converged on. Every renderer a build
	 * has draws it, and one that has not leaves fnl_antialias() at
	 * FNL_AA_NONE. */
	FNL_AA_TAAU = 3,
} FnlAntialias;

/* ---- input ----------------------------------------------------------------
 *
 * A key by physical *position*, not by what it prints: W is the forward key on
 * a QWERTY keyboard and the same physical key on AZERTY, where it prints Z.
 * Text entry wants the opposite, and has an event of its own that applies the
 * layout: FNL_EVENT_TEXT, under fnl_set_text_input() further down.
 *
 * So every name below is a place, spelled as what a US keyboard prints there:
 * FNL_KEY_Q is the key right of Tab whatever the layout makes of it, and
 * FNL_KEY_INTL_BACKSLASH is the one between left Shift and Z that a US board
 * does not have at all. The list is the 104-key board plus that one; F13 and
 * up, the Japanese and Korean extras, and media keys other than the three
 * speaker keys at the end of the list arrive as FNL_KEY_UNKNOWN.
 *
 * The keypad is places as well: FNL_KEY_KP_4 is that key whether Num Lock
 * makes it a 4 or a left arrow. And Shift is the person's: while keypad
 * keys go down and up under a held Shift, with Num Lock on or off, the
 * caller hears no Shift release or press the system makes up round them
 * (Windows does, so that Shift turns Num Lock's digits back into
 * arrows), and no keyboard's fake shift (the E0 2A and E0 AA a PS/2 board
 * sends round its navigation keys) arrives as a Shift. Since 1.1.
 *
 * The values are pinned, because a caller stores them in its own config and
 * links against a shared object it did not compile. New keys are added at the
 * end; none is ever inserted or renumbered. */
typedef enum {
	FNL_KEY_UNKNOWN        = 0,
	FNL_KEY_W              = 1,
	FNL_KEY_A              = 2,
	FNL_KEY_S              = 3,
	FNL_KEY_D              = 4,
	FNL_KEY_UP             = 5,
	FNL_KEY_DOWN           = 6,
	FNL_KEY_LEFT           = 7,
	FNL_KEY_RIGHT          = 8,
	FNL_KEY_LSHIFT         = 9,
	FNL_KEY_RSHIFT         = 10,
	FNL_KEY_ESCAPE         = 11,
	FNL_KEY_F1             = 12,
	FNL_KEY_F2             = 13,
	FNL_KEY_F9             = 14,
	FNL_KEY_F10            = 15,
	FNL_KEY_F11            = 16,
	FNL_KEY_B              = 17,
	FNL_KEY_C              = 18,
	FNL_KEY_E              = 19,
	FNL_KEY_F              = 20,
	FNL_KEY_G              = 21,
	FNL_KEY_H              = 22,
	FNL_KEY_I              = 23,
	FNL_KEY_J              = 24,
	FNL_KEY_K              = 25,
	FNL_KEY_L              = 26,
	FNL_KEY_M              = 27,
	FNL_KEY_N              = 28,
	FNL_KEY_O              = 29,
	FNL_KEY_P              = 30,
	FNL_KEY_Q              = 31,
	FNL_KEY_R              = 32,
	FNL_KEY_T              = 33,
	FNL_KEY_U              = 34,
	FNL_KEY_V              = 35,
	FNL_KEY_X              = 36,
	FNL_KEY_Y              = 37,
	FNL_KEY_Z              = 38,
	FNL_KEY_0              = 39, /* the digit row, not the keypad */
	FNL_KEY_1              = 40,
	FNL_KEY_2              = 41,
	FNL_KEY_3              = 42,
	FNL_KEY_4              = 43,
	FNL_KEY_5              = 44,
	FNL_KEY_6              = 45,
	FNL_KEY_7              = 46,
	FNL_KEY_8              = 47,
	FNL_KEY_9              = 48,
	FNL_KEY_F3             = 49,
	FNL_KEY_F4             = 50,
	FNL_KEY_F5             = 51,
	FNL_KEY_F6             = 52,
	FNL_KEY_F7             = 53,
	FNL_KEY_F8             = 54,
	FNL_KEY_F12            = 55,
	FNL_KEY_SPACE          = 56,
	FNL_KEY_ENTER          = 57,
	FNL_KEY_TAB            = 58,
	FNL_KEY_BACKSPACE      = 59,
	FNL_KEY_MINUS          = 60,
	FNL_KEY_EQUAL          = 61,
	FNL_KEY_LBRACKET       = 62,
	FNL_KEY_RBRACKET       = 63,
	FNL_KEY_BACKSLASH      = 64,
	FNL_KEY_SEMICOLON      = 65,
	FNL_KEY_APOSTROPHE     = 66,
	FNL_KEY_GRAVE          = 67, /* left of 1 */
	FNL_KEY_COMMA          = 68,
	FNL_KEY_PERIOD         = 69,
	FNL_KEY_SLASH          = 70,
	FNL_KEY_INTL_BACKSLASH = 71, /* between left Shift and Z */
	FNL_KEY_LCTRL          = 72,
	FNL_KEY_RCTRL          = 73,
	FNL_KEY_LALT           = 74,
	FNL_KEY_RALT           = 75,
	FNL_KEY_LSUPER         = 76, /* the Windows or Command key */
	FNL_KEY_RSUPER         = 77,
	FNL_KEY_MENU           = 78, /* the context-menu key */
	FNL_KEY_INSERT         = 79,
	FNL_KEY_DELETE         = 80,
	FNL_KEY_HOME           = 81,
	FNL_KEY_END            = 82,
	FNL_KEY_PAGE_UP        = 83,
	FNL_KEY_PAGE_DOWN      = 84,
	FNL_KEY_CAPS_LOCK      = 85,
	FNL_KEY_NUM_LOCK       = 86,
	FNL_KEY_SCROLL_LOCK    = 87,
	FNL_KEY_PRINT_SCREEN   = 88,
	FNL_KEY_PAUSE          = 89,
	FNL_KEY_KP_0           = 90, /* the keypad, whatever Num Lock says */
	FNL_KEY_KP_1           = 91,
	FNL_KEY_KP_2           = 92,
	FNL_KEY_KP_3           = 93,
	FNL_KEY_KP_4           = 94,
	FNL_KEY_KP_5           = 95,
	FNL_KEY_KP_6           = 96,
	FNL_KEY_KP_7           = 97,
	FNL_KEY_KP_8           = 98,
	FNL_KEY_KP_9           = 99,
	FNL_KEY_KP_DECIMAL     = 100,
	FNL_KEY_KP_DIVIDE      = 101,
	FNL_KEY_KP_MULTIPLY    = 102,
	FNL_KEY_KP_SUBTRACT    = 103,
	FNL_KEY_KP_ADD         = 104,
	FNL_KEY_KP_ENTER       = 105,

	/* The speakers: a machine with no desktop has nobody else to answer for
	 * them. Named wherever the backend hears them -- the evdev key codes
	 * KMS, Wayland and X11 share; Win32's E0 scancodes; and Cocoa's
	 * system-defined media-key events, which are not keyDown but are read
	 * all the same. */
	FNL_KEY_VOLUME_DOWN = 106,
	FNL_KEY_VOLUME_UP   = 107,
	FNL_KEY_MUTE        = 108,
} FnlKey;

typedef enum {
	FNL_BUTTON_LEFT   = 0,
	FNL_BUTTON_MIDDLE = 1,
	FNL_BUTTON_RIGHT  = 2,
} FnlButton;

/* Two groups on one queue. *Input* is something the user did, delivered in the
 * order it happened. *Notification* is something the library did that you can
 * see, posted after it took effect.
 *
 * Numbered, appended to and never renumbered, for the reason FnlKey gives.
 * A type you do not recognise is one from a newer library than your header:
 * ignore it. Nothing here is ever removed. */
typedef enum {
	/* ---- input ---- */
	FNL_EVENT_KEY      = 0, /* ev.key    */
	FNL_EVENT_BUTTON   = 1, /* ev.button */
	FNL_EVENT_MOTION   = 2, /* ev.motion -- where the pointer is */
	FNL_EVENT_RELATIVE = 3, /* ev.relative -- how far, while captured */
	FNL_EVENT_SCROLL   = 4, /* ev.scroll */
	FNL_EVENT_FOCUS    = 5, /* ev.focus  */
	FNL_EVENT_CLOSE    = 6, /* the window was asked to close -- under
							 * confirm_close a question fnl_quit() answers */

	/* ---- what the library did ----
	 *
	 * Each is posted once, after the fact, and only when the value actually
	 * moved -- these are edges, not a per-frame report -- so an application
	 * never has to poll a getter to notice. */
	FNL_EVENT_RESIZE     = 7,  /* ev.resize    -- the presentable area */
	FNL_EVENT_SCALE      = 8,  /* ev.scale     -- surface scale */
	FNL_EVENT_WINDOW     = 9,  /* ev.window    -- fullscreen/maximized */
	FNL_EVENT_ANTIALIAS  = 10, /* ev.antialias -- the mode, or off */
	FNL_EVENT_SCENE_SIZE = 11, /* ev.scene     -- the scene target's size */
	FNL_EVENT_CAPTURE    = 12, /* ev.capture   -- taken, or let go */

	/* The queue overflowed and this many events were dropped. Posted once,
	 * in their place, so a gap in the stream is something you are told about
	 * rather than something you infer. See fnl_poll_event(). What a gap
	 * held may have ended in it -- a button's release, a contact's
	 * TOUCH_UP or TOUCH_CANCEL -- so a program that tracks those lets them
	 * all go here, as at a focus leave. What nothing else would say again is
	 * told after it all the same: a pad that came or went, a clipboard's
	 * answer, images gone with a device. */
	FNL_EVENT_LOST = 13, /* ev.lost */

	/* Input again, and down here because the list is append-only: what a key
	 * typed, once the layout has had its say. Delivered only while text entry
	 * is on -- see fnl_set_text_input(). */
	FNL_EVENT_TEXT = 14, /* ev.text */
	/* The text being composed changed: an input method's candidate, or the
	 * accent a dead key is holding. Not typed yet and may never be -- read it
	 * with fnl_compose_text() and draw it as provisional. */
	FNL_EVENT_COMPOSE = 15, /* ev.compose */
	/* What fnl_clipboard_request() asked for has arrived. Read it with
	 * fnl_clipboard_text(). */
	FNL_EVENT_CLIPBOARD = 16, /* ev.clipboard */
	/* A notification, on the terms of the ones above: the window is on
	 * another output now, or its output changed size or, since 1.1, refresh
	 * rate (fnl_output_refresh_mhz()). Read the name with fnl_output_name().
	 * Since 0.9. */
	FNL_EVENT_OUTPUT = 17, /* ev.output */
	/* A notification, on the same terms: the window is drawn on another GPU
	 * -- fnl_request_gpu(), or a rebuild after a loss that landed
	 * elsewhere -- or the list grew, by the other renderers' GPUs listed
	 * after the first frame. Read the list again (fnl_gpu_count()). After
	 * a move it follows the dissolve (fnl_set_transition_ms()). Since
	 * 0.9. */
	FNL_EVENT_GPU = 18, /* ev.gpu */

	/* Input again, and appended here for the reason the list is append-only:
	 * the pointer arriving at the window and leaving it. Where it is: at the
	 * edge it crossed, which for a drag that leaves is where the button is
	 * held. A captured pointer has no position to arrive at or leave from:
	 * one the focus took away meanwhile is told once the capture ends.
	 * KMS posts them as the pointer goes from one window's output to the
	 * next, and a window alone on the display has no outside to leave. */
	FNL_EVENT_ENTER = 19, /* ev.presence */
	FNL_EVENT_LEAVE = 20, /* ev.presence */

	/* A caller's image is not drawable until the device that replaced the
	 * lost one is up: fnl_image_valid() answers false between the two, and
	 * this says the gap opened, so a caller that keeps a picture across a
	 * loss can redraw rather than poll. The gap closes when the device is
	 * back -- fnl_image_valid() answers true again -- and FNL_EVENT_GPU is
	 * posted where the GPU itself changed; a rebuild on the same one posts
	 * no GPU event. Since 0.9. */
	FNL_EVENT_IMAGE_LOST = 21, /* ev.image_lost */

	/* The keyboard focus moved to another of the caller's claims: Tab or
	 * Shift+Tab, among the claims that asked for the keyboard. The focus is
	 * the library's to move and the caller's to draw: a focus ring is the
	 * caller's rectangle, the same as every other it draws. Since 0.9. */
	FNL_EVENT_CLAIM_FOCUS = 22, /* ev.claim_focus */

	/* A notification, on the same terms: the window's output presents in
	 * another colour space -- it moved to an output of another kind, the
	 * device was rebuilt onto one, or fnl_request_color() was granted -- so
	 * a scene's tone mapping is for another brightness and another reach.
	 * Read it with fnl_output_color(); the frames' FnlFrame::color is the
	 * live answer, this the edge. Since 0.9. */
	FNL_EVENT_COLOR = 23, /* ev.color */

	/* A notification, on the same terms: a monitor was plugged in or out, so
	 * the list fnl_output_count() and fnl_output_name_at() read has other
	 * entries now. Not posted when the window merely moves to another
	 * output of the same list (FNL_EVENT_OUTPUT). Since 0.9. */
	FNL_EVENT_OUTPUT_LIST = 24, /* ev.output_list */

	/* Input: a finger on a touchscreen, one event a contact a change, in
	 * window points as the pointer's are. A contact's DOWN is followed by
	 * its MOVEs and then by exactly one UP or CANCEL, and its id is its own
	 * until then (a lifted finger's id may come again). CANCEL is a contact
	 * the window no longer has -- the window server took it for a gesture
	 * or a move, the focus went, the device went -- and is never a lift:
	 * act on UP alone. MOVE coalesces per contact, as motion does. The first
	 * contact is also the pointer, a left press where it lands, unless
	 * FnlInitDesc::no_touch_pointer says not; the library's own titlebar
	 * follows it either way. One that lands on that titlebar, on a control
	 * in it or on a resize edge is the library's from its DOWN to its UP,
	 * and none of these is posted for it. Since 1.2. */
	FNL_EVENT_TOUCH_DOWN   = 25, /* ev.touch */
	FNL_EVENT_TOUCH_MOVE   = 26, /* ev.touch */
	FNL_EVENT_TOUCH_UP     = 27, /* ev.touch */
	FNL_EVENT_TOUCH_CANCEL = 28, /* ev.touch */

	/* Input: a pen's readings -- pressure, tilt, its tip and buttons --
	 * beside the pointer events the same pen makes: a pen is a pointer
	 * too, its tip a left press, its first barrel button a right press and
	 * its second a middle one, so a program that reads the mouse works with
	 * it as it stands. The system makes those presses where it has its own:
	 * on X11 the pen drivers make the first barrel button a middle press and
	 * the second a right one, on Windows the barrel is a right press with
	 * the tip down and names no second, and on macOS the tablet's driver
	 * says. The flags name the buttons alike everywhere. Coalesces as motion
	 * does. Since 1.2. */
	FNL_EVENT_PEN = 29, /* ev.pen */

	/* Input: a gamepad or joystick joined or left the program, in the slot
	 * `ev.pad.pad` names, which it keeps while it is connected (*gamepads
	 * and joysticks*, below). Only with FnlInitDesc::pads. Since 1.2. */
	FNL_EVENT_PAD_ADDED   = 30, /* ev.pad */
	FNL_EVENT_PAD_REMOVED = 31, /* ev.pad */
	/* Input: a pad's button went down or came up -- an FnlPadButton where
	 * the pad is mapped, or the joystick's own button where FNL_PAD_RAW is
	 * set. Every edge, never coalesced; the axes are read, not queued
	 * (fnl_pad_state()). Since 1.2. */
	FNL_EVENT_PAD_BUTTON = 32, /* ev.pad */

	/* What fnl_screenshot_request() asked for is there, or is not to be
	 * had. Read it with fnl_screenshot_take(). Since 1.3. */
	FNL_EVENT_SCREENSHOT = 33, /* ev.screenshot */

	/* A notification, on the same terms: what fnl_output_hdr() answers is
	 * another -- the window moved to an output of another kind, or HDR was
	 * switched on or off in the desktop's settings. No payload; ask again.
	 * It says nothing of the colour in force, which is FNL_EVENT_COLOR's.
	 * Since 1.3. */
	FNL_EVENT_OUTPUT_HDR = 34,
} FnlEventType;

/* Each event's own fields, one struct a kind, named so that FnlEvent's union
 * holds members and declares no type: C++ forbids a type declared inside an
 * anonymous union, which clang++ says under -pedantic and g++ does not.
 * Read through the event -- ev.key.pressed -- as ever; the names are there
 * for a caller that hands one kind of event on by itself. */
typedef struct {
	FnlKey key;
	bool pressed;
	/* An auto-repeat rather than a fresh press. Always false unless text
	 * entry is on. Under fnl_set_text_input() a held key comes round again
	 * as a press with this set and no release between, at the system's own
	 * repeat rate, where the window server says which press is a repeat --
	 * XKB's detectable autorepeat lets X11 say so. Where it cannot, the
	 * server sends a release and a press with the same timestamp: the
	 * release reaches the caller as a release, the press is read as the
	 * repeat it is, and the pair costs one spurious release a repeat
	 * interval, on which no binding acts. The library's own bindings never
	 * act on a repeat; a caller that toggles on a press should test this
	 * whenever it also takes text. */
	bool repeat;
} FnlKeyEvent;

typedef struct {
	double x, y;
	FnlButton button;
	bool pressed;
	/* How many presses of this button this is in the run it belongs to: 1 for
	 * a lone press, 2 for the second press of a double-click, and so on while
	 * the presses keep coming within the library's double-click time (400 ms)
	 * of each other. Only ever set on a press; 0 on a release. The library
	 * counts it for every button, not only the titlebar's, so a caller's
	 * double-click needs no clock of its own -- and a press that lands too far
	 * from the last one, or too long after it, starts the count again. */
	int clicks;
} FnlButtonEvent;

typedef struct {
	double x, y;
} FnlMotionEvent;
/* How far a captured pointer moved, in window points. Unaccelerated -- the
 * hand's movement, what a camera turned by the mouse wants -- on Wayland
 * (the relative pointer's unaccelerated delta, or its accelerated one where
 * the compositor has none), Win32 (raw input) and KMS (evdev); the
 * device's counts, so how far a hand's movement goes follows the mouse's
 * resolution. Accelerated, the desktop pointer's own movement, on X11,
 * whose core protocol reports positions alone (raw motion is XInput 2's,
 * and the library does not ask for it), and on macOS, whose events carry
 * the cursor's deltas. */
typedef struct {
	double dx, dy;
} FnlRelativeEvent;

/* At the pointer, in window points, and by how far in *notches*: one click
 * of a wheel is 1.0 on every backend, and a smooth source such as a
 * touchpad arrives in fractions of one. Positive is down and to the
 * right. */
typedef struct {
	double x, y, dx, dy;
} FnlScrollEvent;

/* Where the pointer crossed the window's edge, in window points: the
 * FNL_EVENT_ENTER and FNL_EVENT_LEAVE pair. A hover a caller keeps from
 * motion alone outlives the pointer without it. */
typedef struct {
	double x, y;
} FnlPresenceEvent;

/* The keyboard focus arrived or left. A leave delivers no release for what is
 * still held: fnl_key_down() clears the keys, but a button press, and the drag
 * a caller is tracking from it, are never released either -- so drop them
 * here, along with anything else the window no longer owns. */
typedef struct {
	bool focused;
} FnlFocusEvent;

/* The presentable area, in logical points and in pixels -- the pair
 * fnl_content_rect_pt() and fnl_content_size_px() report, so a layout can be
 * rebuilt from this without asking again. */
typedef struct {
	int w_pt, h_pt, w_px, h_px;
} FnlResizeEvent;

/* The surface scale in 120ths: 120 is 100%, 180 is 150%. */
typedef struct {
	int scale120;
} FnlScaleEvent;

typedef struct {
	bool fullscreen, maximized;
} FnlWindowEvent;
typedef struct {
	/* The images are not drawable until the device is back: fnl_image_valid()
	 * says when, and FNL_EVENT_GPU only if another device is picked. */
	bool lost;
} FnlImageLostEvent;
typedef struct {
	/* The claim's index, in the order the last frame made its claims. The
	 * focus moves and is never taken away: where the claim that has it is
	 * no longer made, no event says so, and the ring is the caller's to
	 * drop. */
	int claim;
} FnlClaimFocusEvent;
typedef struct {
	FnlAntialias aa;
} FnlAntialiasEvent;

/* The scene target's size in pixels: the render-scale pin where one is set,
 * and otherwise the size the target is built at -- the presentable area's,
 * with an offscreen mode on -- times the supersampling percent where that is
 * on (fnl_set_supersample()), which is what the scene is drawn at; and 0 by 0
 * where it is drawn straight into the window. */
typedef struct {
	int w_px, h_px;
} FnlSceneEvent;

typedef struct {
	bool captured;
} FnlCaptureEvent;

/* The output's colour, as the last frame reported it. */
typedef struct {
	FnlOutputColor color;
} FnlColorEvent;

/* How many events were dropped where this one sits. */
typedef struct {
	unsigned count;
} FnlLostEvent;

/* One code point, both ways round: as a number, for a caller that filters
 * or maps what is typed, and as UTF-8 with its terminator, for one that
 * appends it to a string and wants to do nothing else. Never a control
 * character -- Enter, Tab, Backspace and Escape are keys and arrive as
 * FNL_EVENT_KEY. */
typedef struct {
	uint32_t codepoint;
	char utf8[8];
} FnlTextEvent;

/* The composition's and the clipboard's: a length and not the text, because
 * a clipboard has no upper bound, a composition may be a paragraph (4095
 * bytes of it are kept, cut at a character's start) and an event is a fixed
 * size -- the bytes the getter had when the event was posted, terminator not
 * counted, which is the room to give its copy. The getter answers with the
 * text as it stands now, and a newer composition may have replaced this one
 * before the event is drained: ask with a NULL buffer for the length, or size
 * generously and use the length the getter returns where it is below the size
 * given: from there up the text was cut, and the length is not that of what
 * is in the buffer. Zero is a composition that ended, or a clipboard with no
 * text in it. */
typedef struct {
	unsigned length;
} FnlLengthEvent;

/* A screenshot's size in pixels, or 0 by 0 where no frame can be read back
 * here. */
typedef struct {
	int w_px, h_px;
} FnlScreenshotEvent;

/* The output's size in logical points, as fnl_output_size_pt() reports
 * it. */
typedef struct {
	int w_pt, h_pt;
} FnlOutputEvent;

/* The outputs the window server lists, as fnl_output_count() reports
 * them. */
typedef struct {
	int count;
} FnlOutputListEvent;

/* The GPU now in use, as an index into fnl_gpu_count()'s list, and the
 * renderer drawing on it. */
typedef struct {
	int index;
	FnlRenderer renderer;
} FnlGpuEvent;

/* A contact on a touchscreen: its id, where it is in window points, and how
 * hard it presses, 0 to 1 -- 1 where the device does not say, and always
 * on Wayland and X11, whose touch events carry none. On UP the place is
 * where it lifted; on CANCEL, where it was last. */
typedef struct {
	int id;
	double x, y;
	float pressure;
} FnlTouchEvent;

/* FnlPenEvent::flags. */
typedef enum {
	FNL_PEN_IN_RANGE = 1u << 0, /* near enough to the surface to be read */
	FNL_PEN_TIP      = 1u << 1, /* touching it */
	FNL_PEN_BARREL_1 = 1u << 2, /* the first button on the barrel held */
	FNL_PEN_BARREL_2 = 1u << 3, /* the second */
	FNL_PEN_ERASER   = 1u << 4, /* the other end, where the pen has one */
} FnlPenFlags;

/* A pen: where it is in window points, the tip's pressure 0 to 1 (0 off
 * the surface), its tilt from upright in degrees, -90 to 90 each way,
 * positive to the right and down the window, which on a desk is towards the
 * hand (0 where the device does not say), and FnlPenFlags. A pen leaving
 * range, or hovering off the window, is one event without FNL_PEN_IN_RANGE
 * -- on X11, which has no proximity event, at the pointer's next motion that
 * is not the pen's, its leaving the window or the device going. */
typedef struct {
	double x, y;
	float pressure;
	float tilt_x, tilt_y;
	uint32_t flags;
} FnlPenEvent;

/* FnlPadEvent::flags. */
typedef enum {
	/* `control` is the joystick's own button, numbered as the device has
	 * them, not an FnlPadButton: a button the mapping does not name, or
	 * any button of a pad that is not mapped. */
	FNL_PAD_RAW = 1u << 0,
} FnlPadFlags;

/* A gamepad or joystick: the slot it is in (0 to FNL_PAD_MAX - 1), and for
 * FNL_EVENT_PAD_BUTTON the button and 1 or 0 for down or up. */
typedef struct {
	int pad;
	int control;
	float value;
	uint32_t flags;
} FnlPadEvent;

/* Pointer positions are in *logical points*, with the origin at the window's
 * top-left -- the same space the overlay draws in, so a hit test compares
 * against the rectangle it drew without converting anything.
 *
 * FNL_EVENT_MOTION stops while the pointer is captured and FNL_EVENT_RELATIVE
 * takes over: a captured pointer has no position to report. There is no
 * warp; the application owns where its reticle is and moves it by these
 * deltas. */
typedef struct {
	FnlEventType type;
	/* How long before `time` the oldest input this event carries happened,
	 * in seconds, so `time - input_age` is when: by the device's own stamp
	 * where the library shares its clock, and 0 where it does not, the
	 * input then counted from when the library read it -- what
	 * fnl_input_latency_ms() counts. A coalesced motion carries every
	 * movement since the last. 0 for what no hand did: a notification,
	 * text, a key's repeat. In what was the padding after `type`, so the
	 * struct is the size it was. Since 0.9. */
	float input_age;
	double time; /* the same clock FnlFrame::time is on */
	union {
		FnlKeyEvent key;
		FnlButtonEvent button;
		FnlMotionEvent motion;
		FnlRelativeEvent relative;
		FnlScrollEvent scroll;
		FnlFocusEvent focus;
		FnlResizeEvent resize;
		FnlScaleEvent scale;
		FnlWindowEvent window;
		FnlAntialiasEvent antialias;
		FnlSceneEvent scene;
		FnlCaptureEvent capture;
		FnlLostEvent lost;
		FnlTextEvent text;
		FnlLengthEvent compose;
		FnlLengthEvent clipboard;
		FnlOutputEvent output;
		FnlGpuEvent gpu;
		FnlPresenceEvent presence;
		FnlImageLostEvent image_lost;
		FnlClaimFocusEvent claim_focus;
		FnlColorEvent color;
		FnlOutputListEvent output_list;
		FnlTouchEvent touch;
		FnlPenEvent pen;
		FnlPadEvent pad;
		FnlScreenshotEvent screenshot;
	};
} FnlEvent;

/* The library fills this struct into storage the *caller* declared, so its
 * size is a contract between two separately compiled objects, and from 1.0 it
 * does not change. A new kind of event takes a payload that fits the union
 * as it stands, or has the payload fetched by length and a getter, as the
 * composition and the clipboard have. Before 1.0 a union member may be added
 * with the ABI baseline (tools/abi/) and FNL_VERSION_MINOR. */
FNL_STATIC_ASSERT(sizeof(FnlEvent) == 48 || sizeof(FnlEvent) == 40,
				  "FnlEvent changed size -- that is an ABI break; see the note "
				  "above, then update this assertion deliberately");

/* What a caller plugs into the frame. There is no input callback: input is a
 * queue you drain -- see fnl_poll_event().
 *
 * on_gpu_created / on_gpu_lost bracket everything that belongs to the device.
 * They are called once at startup and again around every device loss, and
 * nothing built in the first is valid after the second. They strictly
 * alternate: on_gpu_lost arrives once for a loss however many attempts the
 * rebuild takes, and on_gpu_created only when there is a device to hand back,
 * so a handler need not be idempotent. The outermost pair -- the first
 * on_gpu_created and, on an ordinary close, the last on_gpu_lost -- runs on
 * the thread that called fnl_run(); every pair in between runs on the render
 * thread. A device lost before the run begins is not handed over: the first
 * on_gpu_created then comes from the recovery, on the render thread, as every
 * later pair does.
 *
 * on_record is the seam. It runs on the render thread with the scene's pass
 * already begun and the viewport set, and what it records is the scene. Get
 * what to record into from the matching interop header -- fnl_vulkan.h --
 * which is also where the layout to build pipelines against comes from.
 *
 * It runs whenever the frame is recorded: at least each time something it
 * could draw from has moved -- the window's state, FnlFrame's sizes, target
 * and scene_time, an fnl_invalidate(), a waiting event -- and how much more
 * often is the renderer's. One that keeps its recordings submits
 * them again while nothing moves, and records once for each image it
 * presents from after something does; one that cannot keep a recording calls
 * on_record for every frame it shows. The interop header says which. So
 * draw what your state says, move anything by elapsed time rather than per
 * call, and never count calls.
 *
 * on_overlay is where the overlay calls belong, and the only callback that
 * may make them: the scene may be drawn into an offscreen target, while the
 * overlay is always drawn onto the window afterwards, in a different render
 * pass. It runs on the render thread, after on_record and after the library's
 * own titlebar, with the frame the scene was drawn for -- in the same
 * recording, so as often as on_record and on the same terms.
 *
 * on_record_window is on_record's twin for an interface the program draws
 * with pipelines of its own: it records into the window itself, once the
 * scene is there -- scaled, resolved, antialiased -- and under the titlebar
 * and everything on_overlay draws. What it draws has the window's pixels
 * whatever the scene is rendered at, and no filter, no resolve and no jitter
 * touches it. It is optional: left NULL, a frame is what it is without it.
 * Since 1.3.
 *
 * The command buffer, list or encoder and the rectangle come from the calls
 * on_record has them from (fnl_vulkan_scene_cmd() and
 * fnl_vulkan_scene_rect(), fnl_d3d12_scene(), fnl_metal_scene()), the
 * viewport and scissor are set to the presentable area, and what is recorded
 * stays inside it. The pass is FNL_TARGET_DIRECT's and so is what a pipeline
 * for it is built against, in on_gpu_created with the scene's and gone with
 * them at on_gpu_lost: a pipeline a scene has for that target draws here as
 * it is. FnlFrame::target says FNL_TARGET_DIRECT, `samples` is 1, the scene's
 * size is the area's and the jitter 0, whatever on_record was told.
 *
 * What is there already is the frame: blend over it, and do not clear it.
 * Colour is as on_record has it (FnlFrame::color, FnlFrame::encode_srgb):
 * linear light with SDR white at color.sdr_scale, which blends in linear
 * light, HDR's encoding coming after; but where encode_srgb is true, which
 * is encoded values that blend as such. The window's alpha is its opacity on
 * the desktop, so leave it at 1 -- a pipeline that blends keeps the
 * destination's. The pass has a depth attachment, since FNL_TARGET_DIRECT's
 * scene may want one, and what is in it here is not said: test and write
 * none, or clear it first.
 *
 * It runs in the recording on_record runs in, after it, so as often and on
 * the same terms -- where the renderer keeps its recordings, the interface
 * moves with what makes a frame be recorded, and fnl_invalidate() asks for
 * one -- and not while fnl_scene_prepare()'s job does, which may be building
 * its pipelines. A program with no on_record may have it: it then draws over
 * black. What it drew is in a screenshot as the overlay is.
 *
 * There is never more than one thread inside one window's callbacks. Two
 * windows' callbacks are two threads, so what they share is the caller's to
 * synchronise (see the note on threads at the top). Any of them may use the
 * knobs and fnl_poll_event(); none may call fnl_run() or fnl_shutdown().
 *
 * The two device callbacks are strictly alternating: on_gpu_created on the
 * thread that called fnl_run() for the outermost pair and on the render
 * thread for every pair in between (see above). on_gpu_created is where
 * fnl_image_create() belongs after a loss: the device a caller's images were
 * uploaded to is gone, and the library re-uploads a surviving image on the
 * first draw after this returns. */
typedef struct {
	size_t size;
	void *ud;

	void (*on_gpu_created)(void *ud, FnlApp *app);
	void (*on_gpu_lost)(void *ud, FnlApp *app);
	void (*on_record)(void *ud, FnlApp *app, const FnlFrame *frame);
	void (*on_overlay)(void *ud, FnlApp *app, const FnlFrame *frame);
	/* The program's own drawing over the finished scene, at the window's
	 * resolution; see above. Since 1.3. */
	void (*on_record_window)(void *ud, FnlApp *app, const FnlFrame *frame);
} FnlCallbacks;

/* The scene cannot be built on this renderer: a pipeline the driver will
 * not compile, a feature or a format the device lacks, memory it will not
 * give. Called from on_gpu_created -- or from on_record, where the scene
 * builds what it draws with lazily -- with `why`, one line, copied and
 * logged. The window does not draw a frame with a scene that is not
 * there: before its next one the device pair is ended (on_gpu_lost) and
 * the window moves to the next renderer the program has a scene for
 * (FnlInitDesc::renderers), in the build's order, one tried each time,
 * as fnl_init() steps past a renderer whose device will not open.
 * on_gpu_created then runs on the new one.
 *
 * Where none is left -- one renderer, every one tried, or a renderer
 * named, by FnlInitDesc::renderer or FNL_RENDERER, which draws with that
 * one or fails, or a second window open on the same device, whose scene
 * a move would take with it -- the window closes and fnl_run() (fnl_pump())
 * returns FNL_ERR_NO_DEVICE, fnl_last_error() saying why; fnl_run() then
 * ends the run, every window with it. In on_gpu_created, on_record or
 * on_record_window alone, on whichever thread runs it -- the main thread's
 * on_gpu_created before the render thread starts included; anywhere else it
 * does nothing.
 * Since 1.2. */
FNL_API void fnl_scene_failed(FnlApp *app, const char *why); /* [render] */

/* A job of fnl_scene_prepare(), run on a thread of the library's: NULL
 * where the scene is ready, or why it is not, one line, which the library
 * hands to fnl_scene_failed() on the render thread before the next frame
 * -- a string that lives at least until then. Since 1.2. */
typedef const char *(*FnlPrepareFn)(void *ud, FnlApp *app);

/* Work that would hold the frame for seconds -- the driver compiling the
 * scene's pipelines the first time, with no cache yet, a table baked -- run on
 * a thread of the library's while the window goes on drawing, so a window that
 * would have stood still, or not shown at all, says what it is doing. From
 * on_gpu_created, or from on_record or on_record_window for what a frame found
 * missing. Until `job` returns neither of those two is called and the scene's
 * area is cleared, with the library's panel over it: `what` (one line, copied;
 * NULL for the library's own words), the seconds since it began and a bar,
 * filled by fnl_scene_prepare_progress() or sweeping where the job does not
 * say. on_overlay is called as ever, so input is drained and the caller's own
 * drawing goes over the cleared area -- and under the panel, which stands in
 * the window's middle.
 *
 * The job may create objects on the device -- shader modules, pipelines,
 * pipeline states, buffers: what Vulkan, Direct3D 12 and Metal let any
 * thread make -- and upload through the renderer's queue, and may call the
 * [any] functions and the device's interop: fnl_vulkan_gpu(),
 * fnl_d3d12_gpu(), fnl_metal_gpu() and fnl_vulkan_queue_submit(), which
 * answer on the job's thread as on the render thread (Since 1.2); it waits
 * on a submit by a fence of its own, since fnl_vulkan_queue_wait_idle()
 * holds the queue the window presents on. A target's layout is read before
 * the call and taken through `ud`, and the frame's calls
 * (fnl_vulkan_scene_cmd() and the rest) and fnl_scene_failed() are not the
 * job's. The library waits for the job before every
 * on_gpu_lost, so the device it builds on outlives it, and the frame after
 * it returned sees everything it wrote -- on_record sharing nothing with it
 * meanwhile. One at a time: false, starting nothing, where one runs
 * already, or from anywhere but those callbacks. Where no thread can
 * be started the job runs here, before the return, as a call of the
 * caller's own would. Since 1.2. */
FNL_API bool fnl_scene_prepare(FnlApp *app, FnlPrepareFn job, void *ud,
							   const char *what); /* [render] */
/* From the job: how far it has come, 0 to 1, for the panel's bar. False
 * where the library asks the job to stop -- the window closing, or its
 * device going, which the library is waiting on the job for -- and a job
 * of many pieces then returns at once; what it returns is not used. Since
 * 1.2. */
FNL_API bool fnl_scene_prepare_progress(FnlApp *app, float done); /* [any] */
/* Whether a job of fnl_scene_prepare() is running, or has returned and
 * the frame that takes it up is still to come. Since 1.2. */
FNL_API bool fnl_scene_preparing(const FnlApp *app); /* [any] */

/* The host and its first window. The connection, the pump, the signal
 * handlers and the GPU ranking are the host's and are made once; the window
 * is the app fnl_init() hands back. A second window on the same host is
 * fnl_window_create().
 *
 * The first call makes its calling thread the library's main thread, so call
 * it once, before any other call. On macOS it must be the process's main
 * thread, AppKit's; a call from another is FNL_ERR_INVALID_ARGUMENT. */
FNL_API FnlResult fnl_init(const FnlInitDesc *desc, FnlApp **out); /* [main] */

/* A second window on `sibling`'s host. Returns the window's app in `*out`, or
 * a negative result and nothing open -- the sibling is untouched. The host is
 * the sibling's: the connection, the pump and the GPU ranking are shared, and
 * each window's frames are drawn on its own render thread under the one pump.
 *
 * A window's callbacks are given here, as the first window's are given to
 * fnl_run(): pass NULL for a window with none, where the library's titlebar
 * is all that is drawn. A negative result leaves nothing open.
 *
 * While a move to another GPU is being made it is refused with a line: the
 * renderer the new window would be built on is the one the move is leaving.
 * Try again once FNL_EVENT_GPU has come, or a moment later without it: a
 * move gone back from posts none. A move asked for with fnl_request_gpu()
 * and not yet begun is dropped by the window that opens, with a line.
 *
 * The window is open on return and draws from the next pump turn: before
 * fnl_run() its first frame comes when the run starts, and during a run as
 * soon as the host pumps again. The same [main] thread as fnl_init(), and
 * never from a callback. One renderer a program, so a second window is drawn
 * on the renderer the first chose; a `FnlWindowDesc` names no renderer. A
 * window that names no GPU takes the host's ranking for its display, and the
 * ranking file is the host's -- a second window does not write it (DESIGN *A
 * second window*).
 *
 * The limits are the contract: one renderer for the host; no move to another
 * GPU while two windows are open, and no window created during a move; one
 * pipeline cache; the colour, the surface scale (FNL_SCALE120), the log sink
 * and the program's identity are the host's, so FnlWindowDesc has none of
 * them; and a window is given no position change after it is open. */
FNL_API FnlResult fnl_window_create(FnlApp *sibling,
									const FnlWindowDesc *desc,
									const FnlCallbacks *cb,
									FnlApp **out); /* [main] */

/* After the run has returned, or for a window fnl_pump() stopped while
 * another on the host kept the run going: either way the window's render
 * thread is joined. Called from a callback it logs a line and does nothing,
 * rather than wait for the render thread from the render thread or free an
 * app the run still uses.
 *
 * One window's, once there are several: the window's surface, device and
 * render thread go, and the host's connection and pump go with the last one,
 * which is given back after fnl_stop(). A window the run is still drawing is
 * refused. */
FNL_API void fnl_shutdown(FnlApp *app); /* [main] */

/* Pump the host on this thread and every window's frame loop on one of the
 * library's own, until the last window closes: fnl_quit() closes one.
 * Returns FNL_OK on an ordinary close.
 *
 * The pump is the host's and dispatches to every window on it; the callbacks
 * are `app`'s, in place of any it had. Every other window keeps the ones
 * fnl_window_create() was given for it, and the run covers it too. On the
 * thread that called fnl_init(), or FNL_ERR_INVALID_ARGUMENT. */
FNL_API FnlResult fnl_run(FnlApp *app, const FnlCallbacks *cb); /* [main] */

/* fnl_run() in three, for a caller that has an event loop of its own -- a
 * toolkit's, an engine's, a program that already pumps something:
 *
 *     if (fnl_start(app, &cb) < 0) ...
 *     while (my_loop_runs() && fnl_pump(app, 100) == FNL_OK)
 *         ;
 *     fnl_stop(app);
 *
 * is what fnl_run() does, and the three are its three phases.
 *
 * fnl_start() takes the callbacks and starts the render thread, so frames may
 * be drawn while the caller's loop is still setting itself up. fnl_pump() is
 * one turn of the window server -- it blocks until the backend has something
 * to hand over -- and answers FNL_SKIPPED once every window on the host is
 * closing, which is the cue to stop. A window that has closed is torn down
 * (its render thread joined, its frames ended) but not freed: it is still the
 * caller's to give back with fnl_shutdown(), which is also where the host goes
 * with its last. fnl_stop() joins the render threads and lets the devices go;
 * it is idempotent, so a loop that ended early may still call it.
 *
 * A negative result from fnl_pump() is the backend's, and fnl_run()'s own
 * loop stops on it as a caller's should. What a caller must not do is leave
 * its loop without pumping for long: the window server's events are delivered
 * by fnl_pump() and nothing else reads them.
 *
 * All three are [main] -- the thread that called fnl_init() -- and none may
 * be called from a callback. They are the host's: fnl_start() starts every
 * window's render thread, fnl_pump() is one turn of the host and dispatches
 * to every window on it, and fnl_stop() joins every window's. A host with one
 * window is the case a caller with one window sees. */
FNL_API FnlResult fnl_start(FnlApp *app, const FnlCallbacks *cb); /* [main] */
/* One turn, and the block it takes is bounded by `timeout_ms`: -1 waits for
 * as long as the window server takes, 0 does not wait at all. A caller with
 * timers of its own passes theirs, so its loop keeps its cadence; the
 * backend's own deadlines still cut the wait short, and a wakeup from another
 * thread (fnl_quit(), a knob) ends it at once. */
FNL_API FnlResult fnl_pump(FnlApp *app, int timeout_ms); /* [main] */
FNL_API FnlResult fnl_stop(FnlApp *app);                 /* [main] */

/* Close this window. The run ends when the last window on the host has
 * closed, so a program with one window sees what it always has: the loop ends
 * here. A program with several closes them one at a time. */
FNL_API void fnl_quit(FnlApp *app); /* [any]  */

/* Whether a close has been asked for this window: by the window server -- its
 * close button, Alt+F4, the Dock -- or by fnl_quit(). The pump's next turn
 * stops it -- its render thread joined, its last on_gpu_lost delivered -- and
 * it draws nothing after; it is still the caller's to give back with
 * fnl_shutdown(). The run goes on while another window on the host has not
 * asked to close. Under FnlInitDesc::confirm_close the window server's
 * request is a question, and this is false until fnl_quit() answers it.
 *
 * A caller with one window needs nothing of this: its loop ends there. One
 * with several asks this of each window, since the close is not a fact the
 * event queue can be relied on to deliver -- FNL_EVENT_CLOSE is read on the
 * window's render thread, which is the thread the close stops. */
FNL_API bool fnl_is_closing(const FnlApp *app); /* [any] */

/* ---- the main thread's own loop -------------------------------------------
 *
 * The pump is a wait, and two things besides the window server end it: a
 * call another thread hands the main thread, and a descriptor of the
 * caller's own coming ready. Both run on the main thread, after the window
 * server's events and before fnl_pump() returns, so what they touch is the
 * main thread's as everything between two turns is -- no lock of the
 * caller's own. fnl_run() runs them as fnl_pump() does; neither runs while
 * no turn is being taken, nor while a window is being dragged or resized on
 * Windows or macOS, where the system's own loop is the one waiting.
 *
 * They are callbacks: fnl_start(), fnl_pump(), fnl_stop(),
 * fnl_window_create() and fnl_shutdown() are refused from inside one, and
 * everything else [main] or [any] may be called. */

/* Run `fn(ud)` on the main thread -- the one that called fnl_init() -- at the
 * end of the pump's next turn, waking the pump if it is waiting.
 *
 * fnl_post()'s twin for the other thread: a worker's reply reaches what
 * the main thread owns -- a watch to take away, a file descriptor to close,
 * a [main] knob -- where fnl_post() reaches what the callbacks draw. It runs
 * as a callback (above), so a window is not created from it. The calls run
 * in the order they were posted.
 *
 * False when the queue is full (sixteen at a time): nothing is dropped
 * silently, and the caller posts again later. A call still queued when the
 * host's last window is shut down is not run, and the queue goes with the
 * host: every thread that posts has stopped before that fnl_shutdown().
 * Safe from [any] thread; `fn` may post again. Since 1.2. */
FNL_API bool fnl_post_main(FnlApp *app, void (*fn)(void *ud),
						   void *ud); /* [any] */

/* A descriptor in the pump's wait, made by fnl_watch(). */
typedef struct FnlWatch FnlWatch;

/* What fnl_watch() asks for, and what its `fn` is told. */
typedef enum {
	FNL_WATCH_READ   = 1u << 0, /* readable; on Windows, signalled        */
	FNL_WATCH_WRITE  = 1u << 1, /* room to write; refused on Windows      */
	FNL_WATCH_ERROR  = 1u << 2, /* reported, never asked for              */
	FNL_WATCH_HANGUP = 1u << 3, /* reported, never asked for: the peer
								 * closed, or the descriptor is not one   */
} FnlWatchFlags;

/* `watch` is the one fnl_watch() made, so `fn` may take itself away. */
typedef void (*FnlWatchFn)(void *ud, FnlWatch *watch, uint32_t ready);

/* A descriptor of the caller's own in the pump's wait: a socket, a pipe, a
 * child's output, an inotify or a device, each of which would otherwise want
 * a thread of its own to sit in a read, or a loop that pumps with a timeout
 * and polls it. `fn` is called on the main thread at the end of a turn that
 * found it ready, with what it found.
 *
 * `handle` is a file descriptor on Linux, FreeBSD and macOS, and on Windows
 * a waitable HANDLE -- an event, a process, a thread, a semaphore, a waitable
 * timer -- cast to intptr_t. A Windows socket is waited on through the event
 * WSAEventSelect() ties to it, which is that handle, since MsgWait* waits on
 * handles alone; there READ is its only event (it means "signalled"), and
 * at most 63 handles are watched at once, the system's limit less the
 * message queue.
 *
 * The readiness is level-triggered: a descriptor still readable after `fn`
 * is reported again on the next turn, so `fn` need not drain it to EAGAIN,
 * and one that is never read keeps the pump turning. ERROR and HANGUP come
 * whatever was asked, as poll() reports them, and go on coming until the
 * watch is taken away; asking for no events at all takes the descriptor out
 * of the wait until events are asked for again (fnl_watch_set()). On
 * macOS, whose run loop reports readable and writable alone, neither comes:
 * a peer's close reads as READ, as read() returning 0 says, and a
 * descriptor that is not one is never reported. On Windows the wait is a
 * wait: an auto-reset event or a semaphore reported ready has been taken by
 * it, as WaitForSingleObject() would take it.
 *
 * One watch a descriptor; a second on the same one is refused. The watch is
 * the host's, not the window's: it outlives the window it was asked through
 * and is taken away with the host, after which its pointer is no longer
 * valid. **Take it away before closing the descriptor**: a number closed
 * under a watch is the next descriptor's, which may be the library's own.
 *
 * FNL_ERR_INVALID_ARGUMENT for a handle that cannot be one, no `fn`, an
 * event this header does not name, a handle already watched or another
 * thread; FNL_ERR_OUT_OF_MEMORY; FNL_ERR_SYSTEM where the wait refused it
 * -- a descriptor that is not open, on Linux, whose epoll asks at once --
 * with why in fnl_last_error(). Since 1.2. */
FNL_API FnlResult fnl_watch(FnlApp *app, intptr_t handle, uint32_t events,
							FnlWatchFn fn, void *ud,
							FnlWatch **out); /* [main] */

/* What the watch asks for from now on: a socket that has queued output asks
 * for WRITE until it has written it, since a socket with room is ready on
 * every turn. False, with the watch as it was, where the wait refused it.
 * Since 1.2. */
FNL_API bool fnl_watch_set(FnlWatch *watch, uint32_t events); /* [main] */

/* Take the watch away: `fn` is not called again, not even for a readiness
 * this turn has already found, and the descriptor is the caller's to close.
 * Safe from inside any watch's `fn`, its own included. NULL is nothing.
 * Since 1.2. */
FNL_API void fnl_unwatch(FnlWatch *watch); /* [main] */

/* ---- the event queue ------------------------------------------------------
 *
 * Take the next event, or return false when there are none left. Drain it in a
 * loop; what you do not take stays queued.
 *
 *     FnlEvent ev;
 *     while (fnl_poll_event(app, &ev)) {
 *         switch (ev.type) {
 *         case FNL_EVENT_KEY:       ...
 *         case FNL_EVENT_ANTIALIAS: ...
 *         default: break;           // a newer library may add types
 *         }
 *     }
 *
 * **Drain it every frame**, from on_overlay: a waiting event is itself a
 * reason to record the frame, so it runs whenever there is something to
 * take, and it is the turn in which you draw what the input changed. The
 * queue holds a few hundred events; an application that stops draining is
 * told what it lost, through FNL_EVENT_LOST.
 *
 * A program whose input moves its *scene* drains at the top of on_record as
 * well: on_record runs before on_overlay, so a camera turned by
 * FNL_EVENT_RELATIVE in on_overlay is drawn a frame late. Both run on the same
 * thread, and testbed is written that way. Either callback being
 * registered is enough for a waiting event to bring a frame.
 *
 * Order is the order things happened, with one exception: a notification is
 * posted where the library noticed the change, which for anything measured
 * per frame is the top of the next frame. So a click on a titlebar control
 * arrives before the FNL_EVENT_ANTIALIAS it caused, and may arrive a frame
 * before it.
 *
 * Motion is coalesced. FNL_EVENT_MOTION collapses to the newest position and
 * consecutive FNL_EVENT_RELATIVE sum their deltas, so a 1000 Hz mouse cannot
 * flood a 60 Hz drain. A pen's FNL_EVENT_PEN collapses into the last one
 * with the same flags, and a contact's FNL_EVENT_TOUCH_MOVE into its own
 * last, each searched back past positions alone -- motion, pen readings and
 * other contacts' moves -- so a press, a lift or a change of flags is never
 * crossed. Every other type is kept whole.
 *
 * [any] thread, but drain from one: two threads draining it each get some of
 * the events. */
FNL_API bool fnl_poll_event(FnlApp *app, FnlEvent *out); /* [any] */

/* ---- gamepads and joysticks ------------------------------------------------
 *
 * Off unless FnlInitDesc::pads asks: a program that has no use for a pad
 * opens no device. With it on, every gamepad and joystick the system lets the
 * program read takes a slot, 0 to FNL_PAD_MAX - 1, which it keeps until it
 * goes, one found while every slot is taken the next to free;
 * FNL_EVENT_PAD_ADDED and _REMOVED say when. Pads are the program's,
 * not a window's: their events go to the queue of the window that has the
 * focus, and to none while no window of the program has it unless
 * FnlInitDesc::pads_in_background says so (then to the first window's). A
 * window the events move to hears of the pads there already, once, and
 * every window that heard of a pad hears of its going (but for one the
 * library had no memory to note, which may hear of it again). The
 * snapshot below answers from any window, focused or not.
 *
 * A *gamepad* is a pad the library maps onto one layout, FnlPadButton and
 * FnlPadAxis: the kernel's own layout on Linux and FreeBSD (the drivers for
 * Xbox, PlayStation and Switch pads report it), XInput on Windows,
 * GameController on macOS. Anything else -- a flight stick, a wheel, a pad
 * whose driver does not map it -- is a *joystick*: its buttons and axes as the
 * device numbers them, in FnlPadState's raw fields and FNL_PAD_RAW events.
 * There is no mapping database.
 *
 * Buttons are events, every edge; axes are read, once a frame, with
 * fnl_pad_state(). A window the events move off is told each button it saw
 * pressed let go, as a window losing the focus is of its keys, and a press
 * made while no window has the events is no event, nor is its release. A
 * dead zone is the caller's: the values are the device's, scaled, and a
 * stick at rest reads a little off zero.
 *
 * Where each system has it: evdev on Linux and FreeBSD (the program's user
 * must be able to open /dev/input/event*: logind gives a desktop session's
 * user its joysticks, and under KMS the account is in group `input`), XInput
 * on Windows (four pads, all mapped: a joystick that is not XInput's is not
 * seen there), GameController on macOS (mapped pads alone; while the
 * program is not the active one the system sends it nothing
 * unless pads_in_background, so fnl_pad_state() reads as the pad was when
 * it lost the focus). */

/* The slots. */
#define FNL_PAD_MAX 8

/* The mapped layout's buttons. Pinned: appended to, never renumbered, for
 * FnlKey's reason. Named by where they are, not what they are printed with:
 * SOUTH is an Xbox pad's A, a PlayStation pad's cross and a Switch pad's B. */
typedef enum {
	FNL_PAD_SOUTH          = 0,
	FNL_PAD_EAST           = 1,
	FNL_PAD_WEST           = 2,
	FNL_PAD_NORTH          = 3,
	FNL_PAD_LEFT_SHOULDER  = 4,
	FNL_PAD_RIGHT_SHOULDER = 5,
	FNL_PAD_BACK           = 6, /* Select, Share, View, Minus */
	FNL_PAD_START          = 7, /* Options, Menu, Plus */
	FNL_PAD_GUIDE          = 8, /* the vendor's own: Xbox, PS, Home */
	FNL_PAD_LEFT_STICK     = 9, /* the stick pressed in */
	FNL_PAD_RIGHT_STICK    = 10,
	FNL_PAD_DPAD_UP        = 11,
	FNL_PAD_DPAD_DOWN      = 12,
	FNL_PAD_DPAD_LEFT      = 13,
	FNL_PAD_DPAD_RIGHT     = 14,
	/* The triggers pressed past half way, as buttons, beside their axes. */
	FNL_PAD_LEFT_TRIGGER   = 15,
	FNL_PAD_RIGHT_TRIGGER  = 16,
} FnlPadButton;

/* The mapped layout's axes: the sticks -1 to 1, right and down positive;
 * the triggers 0 to 1. Pinned as FnlPadButton is. */
typedef enum {
	FNL_PAD_LEFT_X             = 0,
	FNL_PAD_LEFT_Y             = 1,
	FNL_PAD_RIGHT_X            = 2,
	FNL_PAD_RIGHT_Y            = 3,
	FNL_PAD_LEFT_TRIGGER_AXIS  = 4,
	FNL_PAD_RIGHT_TRIGGER_AXIS = 5,
} FnlPadAxis;

/* How many a pad's state holds of each. */
#define FNL_PAD_AXES     16
#define FNL_PAD_RAW_AXES 16

/* One pad as it stands: fnl_pad_state() fills it. Set `size` to
 * sizeof(FnlPadState) first; the struct grows at its end, as a descriptor
 * does. */
typedef struct {
	size_t size;
	bool connected;
	/* Its buttons and axes are FnlPadButton's and FnlPadAxis's. */
	bool mapped;
	/* The USB or Bluetooth ids, 0 where the system does not say. */
	uint16_t vendor, product;
	/* FnlPadButton bits held, `1u << FNL_PAD_SOUTH` and on; and each
	 * FnlPadAxis, 0 for a pad that is not mapped. */
	uint32_t buttons;
	float axes[FNL_PAD_AXES];
	/* The device's own: its buttons held, by its numbering (bit n its
	 * button n, the first 64), and its axes -1 to 1 (a hat is two of
	 * them, -1, 0 or 1). */
	uint64_t raw_buttons;
	float raw_axes[FNL_PAD_RAW_AXES];
	int raw_button_count, raw_axis_count;
	/* When the device last reported, in fnl_time()'s seconds. */
	double time;
} FnlPadState;

/* The pad in slot `pad`, into *out, whose `size` the caller has set: as
 * much of the struct as that covers, and `size` set to what was written, as
 * fnl_frame_stats() fills its own. False with every field after `size`
 * cleared where no pad is in the slot or pads are off. Cheap: once a frame
 * for each slot is what it is for. Since 1.2. */
FNL_API bool fnl_pad_state(const FnlApp *app, int pad,
						   FnlPadState *out); /* [any] */

/* The pad's name, as the device gives it ("Xbox Wireless Controller") but
 * with a space for each control character and each byte that is no UTF-8,
 * copied into buf and cut on a character boundary; the full length is
 * returned, 0 for an empty slot. Since 1.2. */
FNL_API size_t fnl_pad_name(const FnlApp *app, int pad, char *buf,
							size_t cap); /* [any] */

/* Shake the pad: its two motors, the heavy low one and the light high one,
 * 0 to 1, for `ms` milliseconds (0 stops them; at most 65535, a little
 * over a minute, which a longer one is cut to). A call replaces the last.
 * False where the pad has no motors, the system will not let the program
 * drive them, or the slot is empty -- and always on macOS, whose reader
 * drives no motor. On Windows a pad without motors answers true: XInput
 * takes the call and does not say. On Linux and FreeBSD the pad is asked on
 * a thread of the library's, so a pad that refuses answers false from the
 * next call on. Since 1.2. */
FNL_API bool fnl_pad_rumble(FnlApp *app, int pad, float low, float high,
							uint32_t ms); /* [any] */

/* The device's name, one line of UTF-8 with a question mark for each control
 * character and each byte that is no UTF-8. A per-thread snapshot, on the
 * same terms as fnl_output_name() below: valid until the next call on that
 * thread. It is not fixed for the window's life -- device-loss recovery may
 * land on a different device. "" with no window, and "(no device)" with a
 * window whose renderer has not yet picked one; the name stays the last
 * device's while a lost one is replaced. */
FNL_API const char *fnl_gpu_name(const FnlApp *app); /* [any] */

/* The same name made short enough for a title: the vendor's "(R)" and
 * "(TM)", Mesa's "Mesa " in front and the driver's detail behind left out
 * -- "Mesa Intel(R) HD Graphics 530 (SKL GT2)" is "Intel HD Graphics 530",
 * "llvmpipe (LLVM 21.1.8, 256 bits)" is "llvmpipe", and "NVIDIA GeForce
 * GTX 1050 Ti/PCIe/SSE2" is "NVIDIA GeForce GTX 1050 Ti". For
 * showing; fnl_gpu_name() is the one to match against. A per-thread
 * snapshot, on fnl_gpu_name()'s terms. */
FNL_API const char *fnl_gpu_short_name(const FnlApp *app); /* [any] */
/* Which renderer this window is drawn with, for a caller deciding which
 * interop header to reach for. With no window, or a window whose renderer is
 * not built yet, the build's renderer where it has one and DEFAULT where it
 * has several: from on_gpu_created on it is the one drawing. */
FNL_API FnlRenderer fnl_renderer(const FnlApp *app); /* [any] */

/* ---- choosing the GPU ------------------------------------------------------
 *
 * The GPUs this window can be drawn on -- hardware, and a software
 * rasteriser where one is installed (lavapipe, WARP) -- by every renderer
 * the program has a scene for (FnlInitDesc::renderers): first those of the
 * renderer the window started with, in the order it lists them, which is
 * the order an index in FNL_GPU counts from 1;
 * then each other renderer's, in the order fnl_init() tries them. Here
 * they count from 0. The window's own renderer lists at startup; the
 * others are listed once, after the first frame, which loads their
 * drivers. The list is taken again at every rebuild, so it can change
 * across one -- and on KMS when a GPU is plugged in or out with the window
 * open, which is a rebuild -- and FNL_EVENT_GPU says when to read it
 * again. Where a ranking
 * by measured frame rate is kept (FNL_GPU_RANK, see gpu_name) the list is
 * ordered by it instead, the measured entries first, best first.
 *
 * fnl_request_gpu() moves the window onto another GPU of the list without
 * closing it: the device is rebuilt there as after a loss, on_gpu_lost and
 * on_gpu_created run in between, and FNL_EVENT_GPU arrives once frames are
 * drawn on it. A GPU of another renderer moves the window to that renderer
 * too, the one drawing torn down and the other built on the same window,
 * so on_gpu_created asks fnl_renderer() which scene to build. A GPU that
 * will not build is gone back from, with one line through the log sink.
 * An index past the list, or the GPU in use, does nothing. The choice
 * holds for later rebuilds as an index in FNL_GPU does. While a second window is open
 * no move is made -- the device is every window's, and a move would rebuild
 * it under the other's scene -- so the request is dropped, with one line
 * through the log sink. Since 0.9. */
typedef enum {
	FNL_GPU_KIND_UNKNOWN    = 0, /* hardware the API does not describe */
	FNL_GPU_KIND_INTEGRATED = 1, /* shares the CPU's memory */
	FNL_GPU_KIND_DISCRETE   = 2, /* memory of its own */
	FNL_GPU_KIND_VIRTUAL    = 3, /* a virtual machine's */
	FNL_GPU_KIND_SOFTWARE   = 4, /* a rasteriser on the CPU */
} FnlGpuKind;

/* How many GPUs the list has (0 with no window or no device yet), and which
 * is in use (-1 in those cases). A second window drawn on the host's device
 * (Vulkan) lists the same GPUs as the first -- the GPU is the host's, and a
 * move is refused while both are open. */
FNL_API int fnl_gpu_count(const FnlApp *app);   /* [any] */
FNL_API int fnl_gpu_current(const FnlApp *app); /* [any] */
/* An entry's name, as fnl_gpu_name() gives the one in use, and "" past the
 * end: a per-thread snapshot on fnl_gpu_name()'s terms. And its kind,
 * FNL_GPU_KIND_UNKNOWN past the end. */
FNL_API const char *fnl_gpu_name_at(const FnlApp *app, int i); /* [any] */
FNL_API FnlGpuKind fnl_gpu_kind_at(const FnlApp *app, int i);  /* [any] */
/* The renderer that draws on entry `i`, FNL_RENDERER_DEFAULT past the
 * end. Since 0.9. */
FNL_API FnlRenderer fnl_gpu_renderer_at(const FnlApp *app, int i); /* [any] */
/* What entry `i`'s frames reach the window through where that is another
 * graphics API's swapchain. Since 1.0 no renderer presents another way, so
 * this is "" for every entry and past the end; it is kept for the 1.x ABI.
 * Since 0.9. */
FNL_API const char *fnl_gpu_via_at(const FnlApp *app, int i); /* [any] */
/* Draw on entry `i` from the next frame on, through the dissolve
 * fnl_set_transition_ms() sets across a move. */
FNL_API void fnl_request_gpu(FnlApp *app, int i); /* [any] */

/* The notice and the licence the baked glyph coverage travels under: Fenestal
 * Glyphs Sans and Mono, renamed Modified Versions of Ubuntu Sans and Ubuntu
 * Sans Mono, which the notice names. The Ubuntu Font Licence requires every
 * copy to carry both, which in a library means every binary a host ships.
 * Both point at static storage and are valid before fnl_init(). */
FNL_API const char *fnl_font_notice(void);  /* [any] */
FNL_API const char *fnl_font_licence(void); /* [any] */

/* ---- the overlay ----------------------------------------------------------
 *
 * Three primitives -- solid rectangles, antialiased strokes and text -- for
 * drawing over the scene: a heads-up display, a debug readout, a menu. All of
 * it is 2D, in *logical points* with the origin at the window's top-left, so a
 * layout written once is the same size on a 200% display as on a 100% one.
 *
 * Call these only from on_overlay, and only on the thread it runs on -- not
 * from on_record, which is a different render pass whenever the scene is drawn
 * offscreen. Outside that they draw nothing.
 *
 * Each kind is collected into its own stream and issued as ONE draw for the
 * whole frame, whatever order the calls came in: rectangles first, then
 * strokes, then text. That reordering is only legal under an invariant, and
 * it is yours to keep:
 *
 *     EVERY FILLED RECTANGLE IS A BACKGROUND.
 *
 * Nothing solid may be painted over a stroke or a glyph. Break it and the
 * rectangle lands *under* the thing it was meant to cover -- silently, with no
 * error anywhere and nothing in a validation layer to catch it.
 *
 * fnl_overlay_flush() is the escape hatch for rectangles and strokes: it
 * issues everything appended so far, so a rectangle or a stroke drawn after
 * it is strictly on top of them. Glyphs are not flushed -- text is one draw
 * for the whole frame, issued last -- so no rectangle or stroke can be made
 * to sit over a glyph.
 */

/* Straight (non-premultiplied) RGBA, authored in *sRGB* -- the numbers a colour
 * picker gives. Fenestal converts to whatever space the surface blends in,
 * which is not something a caller can determine or should have to. Alpha is
 * linear in both encodings and is passed through -- and passed through is not
 * blended: a filled rectangle writes its colour, alpha included, over what is
 * under it (DESIGN *Recording*). A colour with alpha below one is therefore a
 * hole in the window, not a wash; draw a panel a step from the colour behind
 * it where a wash was meant. */
typedef struct {
	float r, g, b, a;
} FnlColor;

/* The three baked faces: two monospaced sizes and one proportional. Baked, not
 * scalable -- each is rasterised and grid-fitted at the exact pixel sizes the
 * supported display scales land on -- which is why this is an enum of three
 * rather than a size in points.
 *
 * Every size draws every code point the bundled Ubuntu faces carry, whichever
 * of the three a string is set at. A code point neither face carries -- CJK,
 * emoji, arrows, say -- is drawn with the picture the program gave for it
 * (fnl_glyphs_add()), and as U+FFFD, the replacement character, where it gave
 * none. */
typedef enum {
	FNL_TEXT_BODY  = 0, /* monospaced; the workhorse */
	FNL_TEXT_LARGE = 1, /* monospaced; a readout to read across a room */
	FNL_TEXT_UI    = 2, /* proportional; chrome that is prose, not data */
	FNL_TEXT_SIZE_COUNT /* a count; grows if a face is added */
} FnlTextSize;

/* Metrics, in logical points, safe from [any] thread.
 *
 * fnl_text_width() returns the width to *reserve* -- what no supported display
 * scale would draw the string wider than -- and not a measurement of what
 * will be drawn; there is no call that gives one.
 *
 * fnl_text_advance() is a per-face cell step and so answers 0 for the
 * proportional size, which has an advance per glyph instead. */
FNL_API int fnl_text_width(const char *utf8, FnlTextSize sz); /* [any] */

/* The name of a key as the diagnostics print it -- "F5", "VolumeUp",
 * "KPEnter" -- for a help line or a binding a caller reads back, and the
 * reverse for a config file: case is ignored, and "unknown" is what an
 * unrecognised name parses to, so the two round-trip. Static storage, [any]. */
FNL_API const char *fnl_key_name(FnlKey key);       /* [any] */
FNL_API FnlKey fnl_key_from_name(const char *name); /* [any] */

/* What is printed on a key under the keyboard layout in force, for a prompt
 * or a list of bindings: FnlKey and fnl_key_name() name a place by its US
 * key, and FNL_KEY_Y is "Z" on a German keyboard, FNL_KEY_Q "A" on a French
 * one. UTF-8 and terminated, into `dst` of `cap` bytes; 8 hold any label.
 *
 * The label is the one character the key types with nothing held, and its
 * capital where Shift makes that of it, as a key is engraved: "Q", but "1",
 * and on a French digit row "&". It is the active layout's where several are
 * set up. A dead key is the accent by itself ("^"), and a keypad key what
 * it types with Num Lock on, so "4" is FNL_KEY_4 and FNL_KEY_KP_4 both.
 *
 * False, and `dst` empty, for a key that prints nothing -- Escape, F1, the
 * arrows, Shift, and Space, Enter and Tab, whose characters cannot be seen --
 * for FNL_KEY_UNKNOWN, for a `cap` too small, and for every key while the
 * layout is not known: a caller shows fnl_key_name()'s answer then.
 *
 * A change of layout has no event. It asks for a frame of every window, as
 * fnl_invalidate() does, so a label asked for in on_overlay is never stale;
 * the call reads one word and may be made for every label in every frame.
 * On Wayland the compositor says which of several layouts is active only to
 * the window with the keyboard, and on Windows the layout is the window's
 * own: without the focus the answer is the last one known. Since 1.3. */
FNL_API bool fnl_key_label(const FnlApp *app, FnlKey key, char *dst,
						   size_t cap); /* [any] */

FNL_API int fnl_text_line(FnlTextSize sz);    /* baseline to baseline [any] */
FNL_API int fnl_text_height(FnlTextSize sz);  /* cap height           [any] */
FNL_API int fnl_text_advance(FnlTextSize sz); /* one cell; mono only  [any] */

/* Fit one line of `src` into `max_w` logical points at `sz`, in `dst`, a buffer
 * of `cap` bytes: the string itself where it fits, else cut at a code point
 * boundary and ended in "...", else "" where not even that fits. Everything
 * from a '\n' or '\r' on is dropped, so a layout that reserves one line gets
 * one. `dst` may be `src`.
 *
 * For text in a column of a fixed width, which fnl_overlay_clip() cannot bound:
 * glyphs are one draw for the whole frame, so what does not fit is elided
 * rather than clipped. Reads the same tables fnl_text_width() does, and where
 * that answers a reserve width so does this. Safe from [any] thread. */
FNL_API void fnl_text_elide(char *dst, size_t cap, const char *src, int max_w,
							FnlTextSize sz); /* [any] */

/* Wrap `src` into `dst` (cap bytes, terminator included) at `max_w` points,
 * with '\n' between the lines, and answer how many lines it came to. Draw
 * `dst` one line per call, cut at each '\n': a line break is not a glyph, so
 * a buffer drawn whole sets U+FFFD between the lines. A break falls at a
 * space where it can and inside a word where the word is longer than the
 * line; the spaces a break swallows are dropped, and a '\n' or '\r' in the
 * source ends a line where it stands -- a run of them is still one break and
 * no empty line. Text that does not fit in `dst` stops
 * there, so a buffer too small is a shorter panel rather than a wrap that
 * never ends. With pictures of a program's own in use (fnl_glyphs_add()) a
 * line also breaks between two Chinese, Japanese or Korean characters, which
 * are written without spaces, and not ahead of a closing bracket or a full
 * stop.
 *
 * The sibling of fnl_text_elide(): one line cut to a width, or several lines
 * fitted into it. Both read the same tables and are safe from [any] thread. */
FNL_API int fnl_text_wrap(char *dst, size_t cap, const char *src, int max_w,
						  FnlTextSize sz); /* [any] */

/* ---- characters the baked faces lack ---------------------------------------
 *
 * Pictures of single characters, drawn by the program ahead of time or by a
 * rasteriser of its own, which the library then sets in every string as it
 * sets its own: the overlay's text calls, the titlebar, and every measure
 * above. No font file is read and nothing is rasterised here.
 *
 *     FnlGlyph g = { .codepoint = 0x4f60, .size = FNL_TEXT_BODY,
 *                    .scale120 = 120, .w = 14, .h = 14, .left = 0, .top = 12,
 *                    .advance = 14.0f, .coverage = px };
 *     fnl_glyphs_add(&g, 1);
 *
 * They are the process's, as the baked faces are, and not a window's: every
 * window draws them, on every renderer and after a lost device, and they may
 * be given before fnl_init() and stay past fnl_shutdown(). */

/* What a byte of FnlGlyph::coverage is: how much of its area the character
 * covers, 0 none and 255 all of it. Not a colour and not a gamma-encoded
 * level: what FreeType, DirectWrite, Core Text or stb_truetype puts out as an
 * 8-bit alpha is this. */
typedef enum {
	FNL_GLYPH_A8 = 0,      /* one byte a pixel */
	FNL_GLYPH_LCD8 = 1,    /* three bytes a pixel, its red, green and blue
							* emitters from left to right, as the baked faces
							* are: FreeType's FT_RENDER_MODE_LCD */
	FNL_GLYPH_FORMAT_COUNT /* a count; grows if a format is added */
} FnlGlyphFormat;

/* The most pixels a picture has a side, and the memory all of them may take
 * together: a picture's bytes and some 48 more. 5000 of 28 x 28 pixels are
 * 4 MiB. */
#define FNL_GLYPH_SIDE_MAX 256
#define FNL_GLYPHS_BYTES_MAX (64 * 1024 * 1024)

/* One picture of one character. `size` and `scale120` say what it was drawn
 * for: a character whose capital beside it is fnl_text_height(size) *
 * scale120 / 120 pixels high. An em of 1.4 times that sits well beside the
 * baked faces: 14 pixels for FNL_TEXT_BODY at 120.
 *
 * Frozen, as FnlIconImage is and for its reason: fnl_glyphs_add() takes an
 * array of them. */
typedef struct {
	uint32_t       codepoint;
	FnlTextSize    size;
	int            scale120; /* fnl_scale120()'s unit: 240 at 200% */
	FnlGlyphFormat format;
	int            w, h;     /* pixels; 0 x 0 for a space */
	int            left;     /* pixels from the pen to the first column */
	int            top;      /* rows from the baseline up to the top edge of
							  * the first row: FreeType's bitmap_top */
	float          advance;  /* pixels the pen moves on */
	int            stride;   /* bytes from a row to the next; 0 is packed */
	const uint8_t *coverage; /* h rows, top first */
} FnlGlyph;

/* Take `count` pictures, copied before this returns, and answer how many were
 * taken, from the first: `count`, unless one is out of range -- a surrogate,
 * a control character, a side past FNL_GLYPH_SIDE_MAX, a scale outside 60 to
 * 960 -- or there is no room for it, which the log says and which ends the
 * call there.
 *
 * A character is drawn with the picture made for its size at the window's
 * scale, pixel for pixel. Where there is none it is resampled from the
 * nearest one larger, whichever size that was given for, else from the
 * largest: one picture a character is enough to be read everywhere, and one
 * for each size and scale the program is shown at is as sharp as the baked
 * text. The same character, size and scale again replaces the picture. A
 * character the baked faces carry keeps theirs, and its picture is not kept.
 *
 * In FNL_TEXT_UI the pen moves on by the advance. In the monospaced sizes it
 * moves whole columns, so that columns still line up: the advance rounded up,
 * less than a quarter of a column let go -- two for a Chinese character, as a
 * terminal has it. Where a character's pictures have different advances the
 * widest counts at every scale, so that a layout does not depend on the
 * window's.
 *
 * Safe from [any] thread, at any time, a frame being drawn included: only the
 * characters a window shows are uploaded, with the frame that first shows
 * them. A window at rest shows new ones with its next frame, so follow this
 * with fnl_invalidate(). The first picture ever given costs each window the
 * room for them -- 6 MiB on the device and up to as much in the process --
 * made beside the frames that go on: characters are missing from two or
 * three of those, and from none where the first was given before fnl_run().
 * Since 1.3. */
FNL_API int fnl_glyphs_add(const FnlGlyph *glyphs, int count); /* [any] */

/* Let go of every picture of the characters `first` to `last`, both included,
 * at every size and scale: they are U+FFFD again. 0 to 0x10ffff is all of
 * them. As safe, and as quick, as adding them. Since 1.3. */
FNL_API void fnl_glyphs_remove(uint32_t first, uint32_t last); /* [any] */

/* Which end of the rectangle a line of text is placed against: LEFT keeps
 * `x` as the pen's start, RIGHT makes `x + w` the string's right edge, and
 * CENTER centres the string on `x + w / 2`. Placement only -- the library's
 * glyphs are one draw for the frame and are not clipped, so a line wider than
 * `w` runs past it rather than being cut (fnl_text_elide() is what fits one
 * to a width). Appended to, never inserted; grows if a placement is added. */
typedef enum {
	FNL_TEXT_ALIGN_LEFT   = 0,
	FNL_TEXT_ALIGN_RIGHT  = 1,
	FNL_TEXT_ALIGN_CENTER = 2,
} FnlTextAlign;

/* Place one line of `utf8` inside the rectangle `x, y, w` (logical points, the
 * same space every fnl_overlay_* call is in) at `sz` and colour `c`, with
 * `y` still the top of the glyph box and `w` ignored where it is <= 0.
 *
 * What it buys over fnl_overlay_text() is the ends: a column of figures that
 * has to line up on its right edge, or a caption centred on a card, is a
 * subtraction at every call site otherwise -- and the subtraction is wrong
 * the moment the string changes. The measurement is fnl_text_width()'s, so a
 * string the library has already measured costs nothing.
 *
 * [overlay]. */
FNL_API void fnl_overlay_text_in(FnlApp *app, int x, int y, int w,
								 FnlTextAlign align, FnlTextSize sz, FnlColor c,
								 const char *utf8); /* [overlay] */

/* `y` is the top of the glyph box, not the baseline, so a line of text and a
 * rectangle behind it take the same y. */
FNL_API void fnl_overlay_text(FnlApp *app, int x, int y, FnlTextSize sz,
							  FnlColor c, const char *utf8); /* [overlay] */

/* Opaque, like every filled rectangle: the colour replaces what is under it
 * and its alpha goes to the surface's alpha channel rather than blending (see
 * FnlColor). The rectangles are drawn first whatever the call order, so one is
 * a background and anything that must sit on it is a stroke or text. */
FNL_API void fnl_overlay_rect(FnlApp *app, int x, int y, int w, int h,
							  FnlColor c); /* [overlay] */

/* The same rectangle, blended over what is under it instead of replacing it.
 *
 * A filled rectangle's colour is written, alpha included, so a colour with
 * alpha below one is a hole in the window rather than a wash (see FnlColor).
 * This is the wash: the colour is composited over what is already there,
 * the same factors the strokes blend with, so a dim band under a meter or a
 * step of a panel behind a row is one call.
 *
 * It is drawn with the strokes -- the shape pipeline's box form -- so a
 * caller who wants a soft panel under a border draws both and needs no
 * second pipeline for either. The filled rectangles are a stream of their
 * own, drawn before the shapes, so a wash lands over every filled rectangle
 * whatever order they were appended in, without a flush; among the shapes
 * and the strokes it keeps the order it was appended in.
 *
 * [overlay]. */
FNL_API void fnl_overlay_rect_blend(FnlApp *app, int x, int y, int w, int h,
									FnlColor c); /* [overlay] */

/* A filled rectangle with rounded corners, `radius` points of them: a panel,
 * a chip, a button's face. Clamped to half the shorter side, so a radius past
 * that is a disc on a square and nothing asks for a corner that folds. */
FNL_API void fnl_overlay_rect_round(FnlApp *app, int x, int y, int w, int h,
									float radius, FnlColor c); /* [overlay] */

/* A filled disc of radius `r` at `(cx, cy)`, in points rather than pixels, so
 * a knob or a lamp sits where the geometry puts it rather than on the pixel
 * grid: the edge is antialiased and the interior is opaque. */
FNL_API void fnl_overlay_circle(FnlApp *app, float cx, float cy, float r,
								FnlColor c); /* [overlay] */

/* A linear gradient across the rectangle, from `c` at the start to `c2` at
 * the end, `angle` degrees clockwise from the rectangle's own x axis -- 0
 * left to right, 90 top to bottom. Both ends are held: past them the nearer
 * colour stands, so a gradient is a ramp and not a wrap.
 *
 * The rectangle is not clipped: the gradient fills it, and a shape outside it
 * is not drawn.
 *
 * [overlay]. */
FNL_API void fnl_overlay_gradient(FnlApp *app, int x, int y, int w, int h,
								  float angle, FnlColor c,
								  FnlColor c2); /* [overlay] */

/* A picture to draw: pixels the library copies, keeps and uploads again
 * itself. A logo, an icon, cover art -- the overlay draws text, rectangles
 * and strokes, and nothing else, so an app with a picture had to draw it from
 * strokes or not at all.
 *
 * The copy is the point. `pixels` is read once, in fnl_image_create(), so the
 * caller may free its own buffer on return; the library keeps what it read
 * and hands it to the GPU again after a device loss, a move to another GPU or
 * another renderer (on_gpu_created), which is what makes an image survive
 * everything a window survives here. What it costs is the memory: w * h * 4
 * bytes an image, in the process, for as long as it lives.
 *
 * The render thread's alone -- [overlay]: inside on_overlay, on_gpu_created,
 * or a fnl_post() -- and that is what makes it cheap: the renderer uploads on
 * the first draw after either, with no lock between a worker and the device.
 * A worker that loaded the pixels posts them (fnl_post()) and creates the
 * image there.
 *
 * A picture larger than the device's textures go -- 16384 pixels a side on
 * most -- is not drawn, and says so in the log once. Nor is one past the
 * 1024 a window may have drawn and not destroyed, until one of those is.
 *
 * fnl_image_destroy() frees the copy and the GPU object; an image not
 * destroyed is freed at fnl_shutdown(). Either way the pointer then names no
 * image: fnl_image_valid() says so, a draw of it draws nothing and destroying
 * it again does nothing, until images made much later are given its place, so
 * drop it all the same. fnl_image_supported() is whether the
 * renderer drawing now can: a renderer that cannot refuses, rather than
 * drawing nothing. */
typedef struct FnlImage FnlImage;

typedef enum {
	FNL_IMAGE_RGBA8 = 0,   /* four bytes a pixel, not premultiplied */
	FNL_IMAGE_FORMAT_COUNT /* a count; grows if a format is added */
} FnlImageFormat;

FNL_API bool fnl_image_supported(const FnlApp *app); /* [overlay] */

/* Whether `img` is one the renderer drawing now can draw: true from the
 * moment fnl_image_create() returns it until fnl_image_destroy(), for the
 * window that made it, false between the loss of a device and the first
 * frame drawn on the device that replaced it -- the interval
 * on_gpu_lost/on_gpu_created brackets. An image another window made is
 * false: it names another device's objects, and fnl_overlay_image() draws
 * nothing for it.
 *
 * The library keeps an image's pixels and re-uploads them after a loss, a
 * move to another GPU or another renderer (on_gpu_created), so an image
 * survives everything a window survives here. What this answers is whether
 * it is drawable *now*: a caller that gates a draw on it can skip a frame
 * rather than wait for the notification, and a caller that keeps a picture
 * across a loss can tell the moment it may draw it again.
 *
 * [overlay]: inside on_overlay, on_gpu_created, or a fnl_post(). */
FNL_API bool fnl_image_valid(const FnlApp *app,
							 const FnlImage *img); /* [overlay] */

/* An image of `w` x `h` pixels in `fmt`, copied before this returns: its
 * rows from the top down, with no padding between them. `pixels` holds
 * w * h * 4 bytes, and that is how many are read: a size that comes from a
 * file is the caller's to check against the buffer, multiplied as size_t.
 * NULL for a size of nothing, for a format this library does not have, off
 * the window's own thread, and where the renderer drawing now draws no
 * image (fnl_image_supported()). */
FNL_API FnlImage *fnl_image_create(FnlApp *app, int w, int h,
								   FnlImageFormat fmt,
								   const void *pixels); /* [overlay] */
FNL_API void fnl_image_destroy(FnlImage *img);          /* [overlay] */
/* Draw it into this rectangle of the window, scaled to fit it: one image,
 * whole, however the rectangle differs from its own size. */
FNL_API void fnl_overlay_image(FnlApp *app, int x, int y, int w, int h,
							   const FnlImage *img); /* [overlay] */

/* Draw a part of it, `src_w` by `src_h` of the image's own pixels from
 * (`src_x`, `src_y`), into this rectangle, times `tint`: many pictures out of
 * one image, an atlas, each in the colour and at the opacity its call names.
 * A white tint with an alpha of 1 is the picture as it is, and a white
 * picture is a mask the tint colours; the tint's alpha multiplies the
 * picture's.
 *
 * It is drawn in call order, as fnl_overlay_image() is: over the pictures,
 * rectangles and strokes appended before it and under those after it, with
 * the frame's text over them all. The part is filtered by itself, so
 * pictures that touch in the atlas do not run into each other and need no
 * border. Each call is a draw of its own, about half a microsecond of the
 * CPU, and there is no ceiling on them.
 *
 * Nothing is drawn for a part that is empty or not wholly inside the image.
 * An image does not change once it is made, so what does change often -- a
 * minimap -- is best an image of its own, small to make again. Since 1.3.
 *
 * [overlay]. */
FNL_API void fnl_overlay_image_part(FnlApp *app, int x, int y, int w, int h,
									const FnlImage *img, int src_x, int src_y,
									int src_w, int src_h,
									FnlColor tint); /* [overlay] */

/* A stroke of `width` points, with round caps and analytic antialiasing.
 * Coordinates are floats because a stroke is geometry rather than a cell. */
FNL_API void fnl_overlay_stroke(FnlApp *app, float x0, float y0, float x1,
								float y1, float width,
								FnlColor c); /* [overlay] */

/* Two arms meeting at (x1,y1), as ONE primitive rather than two strokes: two
 * antialiased strokes blend over each other where they meet and leave a
 * visibly bright pixel on the corner. One primitive computes the join's
 * coverage once. */
FNL_API void fnl_overlay_elbow(FnlApp *app, float x0, float y0, float x1,
							   float y1, float x2, float y2, float width,
							   FnlColor c); /* [overlay] */

/* A closed rectangle outline, from two opposite corners. Its own primitive for
 * the elbow's reason carried further: four joins is one more than a bend can
 * carry. */
FNL_API void fnl_overlay_box(FnlApp *app, float x0, float y0, float x1,
							 float y1, float width, FnlColor c); /* [overlay] */

/* Issue the rectangles and strokes appended so far, so that a rectangle or
 * stroke that follows draws strictly on top of them: the escape hatch from
 * the invariant above. Glyphs are not flushed -- text is one draw for the
 * whole frame, issued last. */
FNL_API void fnl_overlay_flush(FnlApp *app); /* [overlay] */

/* Confine subsequent rectangles, strokes and pictures to a rectangle, in
 * logical points; under one wholly outside the window none of them is drawn.
 * Passing w or h <= 0 restores the whole window. Everything appended before
 * the call is issued first, so it is drawn unclipped.
 *
 * **Text is not clipped by this**: glyphs are ONE draw for the whole frame, so
 * no clip can apply to some of them. The frame takes the clip back when
 * on_overlay returns, issuing what was appended under it first, so a clip
 * never reaches the frame's text and cannot outlive your callback. Where text
 * has to stay inside something, bound what you draw instead. */
FNL_API void fnl_overlay_clip(FnlApp *app, int x, int y, int w,
							  int h); /* [overlay] */

/* What the frame being recorded has appended so far, against the ceiling each
 * kind has. An append past its ceiling draws nothing and says nothing, so a
 * caller spending one rectangle a cell can find out from here that the frame
 * has stopped taking them, rather than from a panel that is missing.
 *
 * The counts are this frame's, so they are [overlay]'s: inside on_overlay
 * they answer for what has been appended up to the call; anywhere else they
 * are all zero. */
typedef struct {
	int rects, rects_max;     /* filled rectangles, and OVERLAY_MAX_RECTS  */
	/* Every shape: strokes, elbows, washes, rounded rectangles, circles and
	 * gradients. And OVERLAY_MAX_SHAPES. */
	int strokes, strokes_max;
	int glyphs, glyphs_max;   /* glyphs, and TEXT_MAX_GLYPHS                */
} FnlOverlayCounts;

FNL_API void fnl_overlay_counts(const FnlApp *app,
								FnlOverlayCounts *out); /* [overlay] */

/* The window's size in logical points, titlebar included -- the coordinate
 * space every fnl_overlay_* call above is in. Not an [overlay] call: safe
 * from [any] thread, and it answers with the size as of the last frame that
 * was drawn. */
FNL_API void fnl_window_size_pt(const FnlApp *app, int *w_pt,
								int *h_pt); /* [any] */

/* Tell the library that what your callbacks draw has changed.
 *
 * The frame re-records only when something the library can see has moved --
 * the window resized, the titlebar's focus changed, the scene's clock
 * advanced, an event is queued -- and otherwise draws nothing: the window
 * keeps what it shows until one of those, or this, says it has changed. It
 * cannot see your state: a panel you opened, a checkbox you ticked. Without
 * this the window goes on showing the frame recorded before the click.
 *
 * Cheap and idempotent: several calls between two frames cost one re-record.
 * Safe from [any] thread. Called from inside on_overlay it means "the frame
 * after this one differs from this one". */
FNL_API void fnl_invalidate(FnlApp *app); /* [any] */

/* Run `fn(ud)` on the render thread at the start of the next frame, before
 * on_record and on_overlay, and draw that frame.
 *
 * The way for a worker thread to reach what the callbacks read: the state
 * they touch is the render thread's, and a post is how the other threads hand
 * it over without a lock of the caller's own -- a pool, a decoder, a
 * service's reply. A post made while a frame is being drawn runs on the next
 * one.
 *
 * False when the queue is full (sixteen at a time): nothing is dropped
 * silently, and the caller posts again later. A post still queued when the
 * window's run stops is not run, but where the window is run again, whose
 * first frame runs it: what `ud` points at is the caller's to free, once
 * its posting threads have stopped. Safe from [any] thread; `fn` runs on
 * the render thread and may call anything a callback may, its own
 * fnl_post() included. */
FNL_API bool fnl_post(FnlApp *app, void (*fn)(void *ud), void *ud); /* [any] */

/* The same frame, but drawn no sooner than `ms` milliseconds from now.
 *
 * For what changes on its own -- a progress bar, a meter, a countdown -- where
 * fnl_invalidate() would ask for a frame per display refresh: the window keeps
 * drawing itself at the rate asked for, and the caller needs no clock thread
 * of its own (fnl_invalidate() is the wake it would otherwise call). A
 * pending time is not extended, and an earlier one replaces a later: the
 * next frame comes at the first opportunity at or after the soonest time
 * asked for.
 *
 * Called from on_overlay it schedules the frame *after* this one, which is
 * how a window that must keep refreshing asks for its own next turn.
 * fnl_invalidate() spends it at once. It says nothing while the scene's clock
 * runs, which asks for every frame and is on by default: a window that wants
 * its own rate stops it (fnl_set_scene_motion()). Cheap and idempotent, and
 * ms <= 0 is fnl_invalidate(). Safe from [any] thread. */
FNL_API void fnl_invalidate_in(FnlApp *app, int ms); /* [any] */

/* ---- controls in the titlebar ---------------------------------------------
 *
 * Reserve a run of the library's titlebar for controls of your own, and get
 * back where to draw them. The run is laid out right-to-left from just left of
 * the library's buttons; `want_w` is the width wanted, in logical points, and
 * the height and position are the library's. Pass a `want_w` of 0 to give the
 * strip back.
 *
 * False is "there was no room": the run would have overlapped the window
 * title, and the title wins. Draw nothing and hit-test nothing then -- the
 * rectangle is left untouched. Also false with no window, in fullscreen, and
 * once fnl_titlebar_custom() has taken the bar away.
 *
 * Safe from [any] thread. The rectangle is computed from the window width and
 * `want_w` and nothing else, so a draw and a hit test get the same one; across
 * two threads they can be a frame apart on the width while the window is
 * being resized.
 *
 * Calling it also tells the library not to treat that rectangle as titlebar,
 * so a press on your control does not start a window drag. */
FNL_API bool fnl_titlebar_reserve(FnlApp *app, int want_w, int *x, int *y,
								  int *w, int *h); /* [any] */

/* ---- replacing the titlebar -----------------------------------------------
 *
 * fnl_titlebar_reserve() above lends you a run of the library's bar. This
 * takes the bar instead: the library stops drawing one, you draw whatever you
 * like across the top `height_pt` points of the window, and the geometry
 * follows -- the presentable area starts below your bar and
 * fnl_content_rect_pt() reports it. Call it with a height of 0 to give the bar
 * back.
 *
 * The library keeps the *behaviour*: a press on your bar still drags the
 * window through the window server's own move, with its snap and
 * double-click-to-maximize, the resize edges still work, and the drag still
 * waits out the slop that stops a plain click from moving the window.
 *
 * `min_width_pt` is the width the window refuses to go below, or 0 for none:
 * the library cannot measure your controls, so this is their only
 * protection. The height floor is always your bar's height.
 *
 * [any], and normally called once before fnl_run(). It records a request the
 * pump spends on its next turn, so the bar changes hands on the frame after
 * the call, not inside it. False means the request was not recorded -- there
 * is no window -- and never that the window server declined. */
FNL_API bool fnl_titlebar_custom(FnlApp *app, int height_pt,
								 int min_width_pt); /* [any] */

/* How tall the titlebar band is, in window points: 0 in fullscreen, the
 * library's own DECO height or the caller's under fnl_titlebar_custom(). The
 * same figure fnl_content_rect_pt() starts the presentable area below, without
 * having to infer it from that call's y. */
FNL_API int fnl_titlebar_height(const FnlApp *app); /* [any] */

/* Whether the band is the caller's (fnl_titlebar_custom()) rather than the
 * library's own, so a caller that draws across the top of the window knows
 * whether anything of the library's is drawn there too. */
FNL_API bool fnl_titlebar_owned(const FnlApp *app); /* [any] */

/* Claim a rectangle of your titlebar as yours, so a press there reaches you
 * as an ordinary event instead of starting a window drag. Everything in the
 * bar you do not claim is drag strip.
 *
 * Coordinates are window points, the same space you drew in. Call it from
 * on_overlay, beside the drawing it describes, and call it again every frame:
 * the list is rebuilt per frame, so a control that stops being drawn stops
 * being claimed in the same frame and can never be clicked where it is no
 * longer shown.
 *
 * Returns false if the bar is not yours, if this is not on_overlay, or once
 * more than 64 rectangles have been claimed in one frame, counting
 * fnl_claim()'s below -- the extra is dropped, with one line through the log
 * sink. Group your controls into a few rectangles rather than claiming each
 * glyph.
 *
 * The buttons are yours too. There is no minimize, maximize, fullscreen or
 * close in a bar the library did not draw, so draw your own and act on them
 * with fnl_minimize(), fnl_set_maximized(), fnl_set_fullscreen() and
 * fnl_quit(). */
FNL_API bool fnl_titlebar_claim(FnlApp *app, int x, int y, int w,
								int h); /* [overlay] */

/* Claim a rectangle of the window as yours, anywhere in it: a panel of your
 * own drawn over the scene, whose presses are ordinary events and do not
 * capture the pointer. Everything you do not claim in the presentable area
 * is still the scene's, where a click captures as it always did.
 *
 * The same rules as fnl_titlebar_claim(), whose list this shares: window
 * points, from on_overlay, again every frame, and false outside on_overlay
 * or past 64 rectangles in one frame. It works under any titlebar and in
 * fullscreen. Over the library's own bar it does nothing -- the bar's
 * buttons, controls and drag are not yours to take -- and in a bar of your
 * own it is fnl_titlebar_claim(). The resize edges win over a claim at the
 * window's border, and a captured pointer claims nothing until it is
 * released.
 *
 * The pointer's shape over a claim is yours, fnl_set_cursor()'s. */
FNL_API bool fnl_claim(FnlApp *app, int x, int y, int w, int h); /* [overlay] */

/* Claim a rectangle that also asks for the keyboard, on fnl_claim()'s terms
 * and with one addition: Tab or Shift+Tab moves the focus among the claims
 * that asked for it -- the first, or the last from Shift+Tab, where none has
 * it yet -- the key is delivered as any other is, and FNL_EVENT_CLAIM_FOCUS
 * says where the focus landed; the caller draws the ring, the same as every
 * other rectangle. A claim that did not ask is never the focus. The claim is
 * an ordinary one for the pointer too (fnl_claim_at() answers for it), so
 * this once is all a caller needs. */
FNL_API bool fnl_claim_focus(FnlApp *app, int x, int y, int w,
							 int h); /* [overlay] */

/* Which of the claims the point is in, counting from 0 in the order this
 * frame's fnl_claim() and fnl_titlebar_claim() calls were made, or -1 for
 * none -- and -1 before the first frame, when there are none.
 *
 * A caller that claims each control as it draws it can key its own hit test
 * on this, the list the press routing reads, rather than keeping a second
 * copy of every rectangle; the index names the control drawn in that order,
 * and claims are rebuilt every frame, so it moves with them. It answers for
 * the rectangles alone: a point the library keeps for itself -- its own
 * titlebar, a resize edge, or anything under a captured pointer -- is no
 * claim's however far a rectangle reaches, and a caller whose claims span
 * those filters with fnl_content_rect_pt() and fnl_is_pointer_captured().
 *
 * Window points, as the claims are. [any] thread, and the answer is the last
 * frame's. */
FNL_API int fnl_claim_at(const FnlApp *app, double x_pt,
						 double y_pt); /* [any] */

/* The eight resize edges, for fnl_begin_resize(). */
typedef enum {
	FNL_EDGE_NONE         = 0,
	FNL_EDGE_TOP          = 1,
	FNL_EDGE_BOTTOM       = 2,
	FNL_EDGE_LEFT         = 3,
	FNL_EDGE_RIGHT        = 4,
	FNL_EDGE_TOP_LEFT     = 5,
	FNL_EDGE_TOP_RIGHT    = 6,
	FNL_EDGE_BOTTOM_LEFT  = 7,
	FNL_EDGE_BOTTOM_RIGHT = 8,
} FnlEdge;

/* Hand the pointer to the window server and let it move or resize the window,
 * exactly as a press on the library's own titlebar does. For a caller that
 * wants to decide for itself; fnl_titlebar_claim() is the easier path and
 * gets the drag slop and the double-click for nothing.
 *
 * Call them from the left button's press, or a finger's, while it is still
 * down: the request is spent on the pump's next turn and the grab starts from
 * the press the window server last saw, so it does nothing once the button is
 * up, and on Wayland alone does another button's press start one. Both return
 * false with no window, in fullscreen, and while the pointer is captured;
 * fnl_begin_resize() also returns false while maximized. */
FNL_API bool fnl_begin_move(FnlApp *app);                 /* [any] */
FNL_API bool fnl_begin_resize(FnlApp *app, FnlEdge edge); /* [any] */

/* ---- the knobs ------------------------------------------------------------
 *
 * What the window is doing, and what to ask it to do instead. All of them are
 * safe from [any] thread.
 *
 * The setters that reach the window server -- fnl_set_fullscreen(),
 * fnl_set_maximized(), fnl_minimize(), fnl_request_size_pt(),
 * fnl_release_pointer(), fnl_begin_move(), fnl_begin_resize() and
 * fnl_titlebar_custom() -- record a request the event pump spends on its next
 * turn. The change lands after the call returns, and the FNL_EVENT_* that
 * reports it a frame later still.
 *
 * None of them can fail: asking for fullscreen on a compositor that refuses
 * it, or a scene size the device cannot allocate, leaves the window as it
 * was. Read the value back if it matters.
 */

FNL_API bool fnl_is_fullscreen(const FnlApp *app); /* [any] */
/* Whether the window has the keyboard focus. */
FNL_API bool fnl_is_active(const FnlApp *app); /* [any] */
/* Whether the window is on screen: shown, and not covered or minimized. The
 * library parks a covered window (draws nothing, waits for it to come back)
 * and this is how a caller hears it, rather than inferring it from frames
 * that stop; fnl_hidden_reason() says why. As of the last frame that was
 * built. */
FNL_API bool fnl_is_shown(const FnlApp *app);            /* [any] */
FNL_API bool fnl_is_maximized(const FnlApp *app);        /* [any] */
FNL_API bool fnl_is_pointer_captured(const FnlApp *app); /* [any] */

/* Why the window is not on screen, as fnl_hidden_reason() answers. */
typedef enum {
	/* It is on screen, as fnl_is_shown() has it. */
	FNL_HIDDEN_NONE = 0,
	/* Not on screen, and the system does not say why, or it is neither of
	 * the two below. */
	FNL_HIDDEN_UNKNOWN = 1,
	/* Minimized: the user or the program put it away. */
	FNL_HIDDEN_MINIMIZED = 2,
	/* Open, with nothing of it to be seen: behind other windows, on another
	 * desktop, or the session locked. No system says which of those. */
	FNL_HIDDEN_COVERED = 3,
} FnlHiddenReason;

/* Why the window is not on screen: FNL_HIDDEN_NONE exactly where
 * fnl_is_shown() is true, and never a guess. Wayland tells a client no
 * reason, so there it is FNL_HIDDEN_UNKNOWN; X11 and Windows tell a
 * minimize, and macOS a minimize and a cover. On Windows a cover is told
 * only if DXGI reports one to Direct3D 12, which its documentation rules out
 * for the swapchains that API has: do not count on it. A window a system
 * does not call covered is drawn on and is shown. FNL_HIDDEN_UNKNOWN before
 * the first frame and for NULL. A value a newer library may add is to be
 * taken as FNL_HIDDEN_UNKNOWN. Since 1.3. */
FNL_API FnlHiddenReason fnl_hidden_reason(const FnlApp *app); /* [any] */

/* The best sample count FSAA (deprecated) can use on this device, or 1 when
 * it offers none worth having. */
FNL_API int fnl_max_samples(const FnlApp *app); /* [any] */
/* Whether the scene can be rendered anywhere but straight into the window --
 * the one target the render scale, FSAA, MLAA and TAAU are all built on. Where
 * it is false, fnl_set_antialias() and fnl_set_scene_size_px() are both no-ops
 * and a control for either should be drawn dim. */
FNL_API bool fnl_offscreen_supported(const FnlApp *app); /* [any] */
/* The targets (FnlSceneTarget) this window's scene may be asked to record
 * into on the GPU it has now, one bit each, 1u << target: what to build
 * pipelines for in on_gpu_created, so the frame that first asks for one --
 * an antialiasing mode or a scene size chosen mid-run -- finds it ready
 * rather than compiling it there. FNL_TARGET_DIRECT always;
 * FNL_TARGET_OFFSCREEN where fnl_offscreen_supported();
 * FNL_TARGET_OFFSCREEN_MS where fnl_max_samples() is above 1 as well;
 * FNL_TARGET_TRANSFER on Vulkan where the program offers the copy
 * (FnlInitDesc::scene_transfer) -- may, not will: the device decides that
 * one. 0 for NULL. Since 1.2. */
FNL_API uint32_t fnl_scene_targets(const FnlApp *app); /* [any] */
FNL_API FnlAntialias fnl_antialias(const FnlApp *app);   /* [any] */

/* Presents per second, not loop turns, read over the last second and moved
 * every 333 ms: the rate over three windows of the loop's own, so a figure
 * read three times a second does not step by one window's worth of frames.
 * A window drawing nothing
 * because nothing has changed keeps the rate it last drew at -- unless
 * fnl_set_cost_sampling() is on, when the count goes on through the rest
 * and reads the rate of the frames sampling draws. */
FNL_API int fnl_fps(const FnlApp *app); /* [any] */

/* What drawing one frame costs, apart from how often a frame is drawn,
 * which for a window that draws only when something changed is all
 * fnl_fps() can say: the GPU's time on a frame, from its first command to
 * the last that draws it, read from the renderer's timestamps -- KMS's
 * copy path's readback in it, which every frame there costs, and a
 * snapshot's copy not; and the render thread's CPU time on it, from the
 * end of its waits for the device and the display to the return of the
 * call that hands the frame over -- what the present does on that thread
 * in it (KMS's copy path copies the frame there), a wait that blocks left
 * out; or, where the system does not say a thread's CPU time, the wall
 * clock over recording and submitting it. Running
 * means over the frames drawn, in milliseconds -- a frame a window at rest
 * draws only to show them left out, unless fnl_set_cost_sampling() is on
 * -- kept while nothing is drawn and started again
 * on a device that was rebuilt; -1 before there is one, and the GPU's
 * where the device cannot time it. The larger of the two bounds the rate
 * the window could be drawn at, as the metrics panel's Max row counts it --
 * which is the render thread's rate including the work of its turn around
 * the frame, and not these two figures' larger alone, that having read 1.4
 * times what was drawn flat out.
 * Refreshed with fnl_fps()'s window -- three times a second while frames
 * are drawn -- and once more when the window comes to rest; like
 * fnl_fps()'s, a change re-records the frame, so a caller drawing them
 * needs no fnl_invalidate().
 * Since 0.9. */
FNL_API double fnl_frame_gpu_ms(const FnlApp *app); /* [any] */
FNL_API double fnl_frame_cpu_ms(const FnlApp *app); /* [any] */

/* How long an input takes to reach the caller: from when the key, the
 * button, the wheel or the pointer moved -- by the window server's own
 * stamp on it, or the device's, where the library shares its clock, and
 * from when the library read it where not -- to when fnl_poll_event()
 * hands it over. The mean over the inputs handed over since it was last
 * refreshed -- a third of a second while frames are drawn, and a fifth at
 * rest -- in milliseconds, kept while none are; -1 before the first. A
 * motion that coalesced counts each movement in it, and a repeat, a
 * character typed or a notification none. Refreshed as fnl_frame_gpu_ms()
 * is, and like it a change re-records the frame. Since 0.9. */
FNL_API double fnl_input_latency_ms(const FnlApp *app); /* [any] */

/* Keep the two figures above, and fnl_fps(), measured while nothing
 * changes. On, a window at rest draws one frame five times a second -- the
 * recording it has, or the overlay again where the figures moved -- and the
 * three are refreshed together with it, so a readout of them stays live;
 * off, the default, a window at rest draws nothing and the figures stay the
 * last drawn frame's. For a caller while it shows them, and turned off when
 * it stops. Since 0.9. */
FNL_API void fnl_set_cost_sampling(FnlApp *app, bool on); /* [any] */

/* The scene's animation clock, which F2 also switches: on, the default,
 * scene_time runs from zero and every frame records again; off, it stops at
 * zero and a still window records nothing (FnlFrame::scene_time). The GPU
 * ranking's measure runs the clock while it measures whatever this says,
 * and leaves the setting alone: fnl_scene_motion() reads what was last
 * set, by a call or F2, during a measure as well. Since 0.9. */
FNL_API void fnl_set_scene_motion(FnlApp *app, bool on); /* [any] */
FNL_API bool fnl_scene_motion(const FnlApp *app);        /* [any] */

/* The scene's clock held at `seconds`: FnlFrame::scene_time is that while
 * motion is on, every frame, so a capture or a check sees one picture
 * every run however late it lands. A negative or a NaN lets the clock run
 * again from where it would have been. FnlFrame::time and fnl_time() are
 * not held: they are the clock events are stamped on (FNL_FRAME_TIME in the
 * environment holds the first as well, for a render off the wall's clock).
 * The motion switch still decides whether the scene moves at all, and under
 * FNL_AA_TAAU the jitter still steps, so a held frame gathers to its settled
 * picture.
 * FNL_FREEZE_TIME=<seconds> in the environment holds it from the window's
 * start. Since 1.2. */
FNL_API void fnl_set_scene_time_frozen(FnlApp *app,
									   double seconds); /* [any] */

/* How far the scene moved since the frame before it, in pixels of the
 * scene (FnlFrame::scene_w_px, the render grid; the resolve scales it down
 * to the base image while supersampling): what only the caller knows, since
 * the library never sees a camera. Zero, the default, is a still scene.
 * Under FNL_AA_TAAU the resolve reads the frame before it where the picture
 * was rather than at the same pixel, so moving content is gathered instead
 * of dropped by the neighbourhood clip (FnlFrame::jitter_x is the other
 * half of this). Set it every frame the scene moves -- from on_record it is
 * that frame's own, from anywhere else the next one's -- and back to (0, 0)
 * when it stops: a stale vector reprojects a picture that has already
 * settled. A component that is not finite -- a NaN from the caller's own
 * arithmetic, say -- is taken as zero. Under any other mode the pair is
 * ignored. Since 0.9. */
FNL_API void fnl_set_scene_motion_px(FnlApp *app, float dx_px,
									 float dy_px); /* [any] */
/* fnl_set_scene_motion_px() worked out from the camera: the view-projection
 * matrix the frame before was drawn with and this frame's, each 16 floats
 * column by column (m[column * 4 + row]), clip space's depth either 0..1 or
 * -1..1, reversed or infinite. The motion is where the middle of the
 * previous picture, taken as far away, is now, in pixels of `frame`'s
 * scene (FnlFrame::scene_w_px): a camera's turn, which is most of what a
 * whole picture's shift can stand for; its travel, which moves near things
 * more than far ones, is not in it. `clip_y_up` for a clip space whose y
 * points up -- Direct3D's and Metal's own -- and false for Vulkan's, and
 * for a scene that shares one matrix through a y flip. Zero, as a still
 * scene, for a NULL argument, a matrix with no inverse, a projection
 * without perspective, or a turn that puts that middle behind the camera.
 * On a still camera, call it with one matrix twice. Both without the
 * jitter (FnlFrame::jitter_x): a jitter that differs from frame to frame
 * would be read as motion. Since 1.2. */
FNL_API void fnl_set_scene_motion_vp(FnlApp *app, const FnlFrame *frame,
									 const float prev_vp[16],
									 const float vp[16],
									 bool clip_y_up); /* [any] */

/* The metrics panel: the library's own readout of what it measures, drawn
 * over everything else at the presentable area's top right, on every
 * renderer. The frame rate in its header, over the second fnl_fps()
 * counts; under it what a frame costs -- fnl_frame_gpu_ms(),
 * fnl_frame_cpu_ms(), the rate the render thread allows and
 * fnl_input_latency_ms() -- and what this process takes of the machine:
 * its CPU, over all the machine's cores, its resident memory, the GPU
 * memory it holds on the GPU drawing, and the share of that GPU's time its
 * frames take; under them how many threads the program and the library
 * run, and the GPU's name. A figure the system will not say is a dash.
 *
 * The rate is the render thread's, from what all of a frame's turn costs
 * the thread and not the fragment of it the two rows above span, so flat
 * out it is what is drawn rather than a figure 1.4 times that; under a
 * display's own rate it stays the thread's, above what the display allows.
 * The process's CPU is a share of the whole machine, not of one core: four
 * threads each at 20 % of a core on four cores read 20 %, not 80 %. The
 * frame's rows are the render thread's alone.
 *
 * The threads figure is the library's own threads and the program's, the
 * latter noted with fnl_app_thread_started() and fnl_app_thread_ended(). A
 * graphics driver's threads are not the program's and are left out, so the
 * dozen a Vulkan device starts do not read as its own.
 *
 * Hidden until shown, and shown it keeps nothing measured at rest: a
 * window at rest draws a frame only where the process's figures move, at
 * most twice a second, and that frame is not one the frame's figures
 * measure, so they stay the last drawn frames' as with the panel hidden.
 * fnl_set_cost_sampling() keeps them live, and the panel's frames then
 * count. Hidden it costs nothing. It gives way where the window is too
 * small to hold it, and it is drawn over the caller's own overlay, so a
 * caller with a panel at the top right moves its own while this is shown.
 * Since 0.9. */
FNL_API void fnl_set_metrics_panel(FnlApp *app, bool shown); /* [any] */
FNL_API bool fnl_metrics_panel(const FnlApp *app);           /* [any] */

/* The program's own threads, for the panel's "threads" figure above: the
 * program notes each thread once as it begins and once as it ends, from the
 * thread itself or where it starts and joins it. The program's main thread
 * -- which nothing starts, and which ends with the process -- is noted once.
 * The library counts its own, so noting the library's here counts them
 * twice; an end with no start reads as none. The calls are cheap and safe
 * from any thread. Since 1.2. */
FNL_API void fnl_app_thread_started(void); /* [any] */
FNL_API void fnl_app_thread_ended(void);   /* [any] */

/* The key that shows and hides the panel above: FNL_KEY_F5 until set, and
 * FNL_KEY_UNKNOWN for none, which leaves fnl_set_metrics_panel() the only
 * way. A value that is not an FnlKey is ignored, leaving the key as it
 * was. A binding of the library's like F2: it acts on a press, the event
 * still reaches the caller, and it acts with text entry on too, so a key
 * that types is a poor choice for a program that takes text. It is the
 * binding of FNL_ACTION_METRICS (below), set with no modifier and read back
 * without the modifiers fnl_set_binding() may have given it. Since 0.9. */
FNL_API void fnl_set_metrics_key(FnlApp *app, FnlKey key); /* [any] */
FNL_API FnlKey fnl_metrics_key(const FnlApp *app);         /* [any] */

/* ---- the library's own keys ------------------------------------------------
 *
 * What the library does by itself when a key goes down, as actions, each
 * bound to a key. The defaults are the keys it has always used, and a
 * program that binds nothing keeps them:
 *
 *   FNL_ACTION_CLOSE            Escape  the window closes, with no event,
 *                                       or under confirm_close asks with
 *                                       FNL_EVENT_CLOSE, as its titlebar's
 *                                       close button does
 *   FNL_ACTION_FULLSCREEN       F11     fullscreen on and off
 *   FNL_ACTION_METRICS          F5      the metrics panel shown and hidden
 *   FNL_ACTION_SCENE_CLOCK      F2      the scene's clock stopped and
 *                                       started (fnl_set_scene_motion())
 *   FNL_ACTION_RELEASE_POINTER  F9      a captured pointer let go
 *   FNL_ACTION_FOCUS            Tab     the keyboard focus to the next
 *                                       claim that asked for it
 *                                       (fnl_claim_focus()), with Shift
 *                                       to the one before
 *
 * A binding is a key and a set of modifiers, FNL_MOD_* bits, left or right
 * alike. With none it acts whatever is held, as each default does; with
 * some it acts when exactly those are held and no other modifier is: Ctrl+Q
 * is not Ctrl+Shift+Q. The focus takes Shift as its direction, so
 * Ctrl+Tab bound to it moves forward and Ctrl+Shift+Tab back, unless Shift
 * is one of its own modifiers. FNL_KEY_UNKNOWN binds an action to nothing.
 * One key may run several actions; each acts once.
 *
 * An action acts on a press, never on a repeat or a release, and the key's
 * event still reaches the caller: a program that keeps a key for itself
 * binds the action elsewhere or to nothing, and one that moves an action to
 * a chord drops that chord's events itself where they mean nothing else to
 * it. Escape does not close while text entry is on or the titlebar's spin
 * box has the keyboard, since Escape cancels a field; every other binding
 * acts then too, so a key that types is a poor choice where text is taken.
 *
 * The values are pinned, as FnlKey's are. */
typedef enum {
	FNL_ACTION_CLOSE           = 0,
	FNL_ACTION_FULLSCREEN      = 1,
	FNL_ACTION_METRICS         = 2,
	FNL_ACTION_SCENE_CLOCK     = 3,
	FNL_ACTION_RELEASE_POINTER = 4,
	FNL_ACTION_FOCUS           = 5,
	FNL_ACTION_COUNT                /* a count; grows if an action is added */
} FnlAction;

#define FNL_MOD_SHIFT (1u << 0) /* either Shift */
#define FNL_MOD_CTRL  (1u << 1) /* either Ctrl */
#define FNL_MOD_ALT   (1u << 2) /* either Alt, AltGr included */
#define FNL_MOD_SUPER (1u << 3) /* either Windows or Command key */

/* One action's binding, for the descriptors' arrays. Frozen, as
 * FnlIconImage is: an array of them is passed in. */
typedef struct FnlBinding {
	FnlAction action;
	FnlKey key;    /* FNL_KEY_UNKNOWN: bound to nothing */
	uint32_t mods; /* FNL_MOD_* bits; 0 acts whatever is held */
} FnlBinding;

/* Binds `action` to `key` held with exactly the modifiers `mods`, or with
 * any when `mods` is 0, from the next press on; FNL_KEY_UNKNOWN unbinds it.
 * False, and nothing changed, for an action, a key or a modifier bit the
 * library does not have. fnl_set_metrics_key() is this for
 * FNL_ACTION_METRICS with no modifier. Since 1.1. */
FNL_API bool fnl_set_binding(FnlApp *app, FnlAction action, FnlKey key,
							 uint32_t mods); /* [any] */

/* The key `action` is bound to, FNL_KEY_UNKNOWN for none or for an action
 * the library does not have, and through `mods`, where not NULL, its
 * modifiers. Since 1.1. */
FNL_API FnlKey fnl_binding(const FnlApp *app, FnlAction action,
						   uint32_t *mods); /* [any] */

/* Where the frame loop's time went, as totals a caller reads twice and
 * subtracts: the instrument, where --frame-times' line is the diagnostic.
 * Counted at the same places, from the first fnl_set_frame_stats(app,
 * true) on, and never reset; nothing is counted while it is off, which is
 * the default. Times are microseconds. `fence` and `acquire` are the two
 * halves of the wait before recording: on the device for a frame slot, and
 * for the image; `draw` is the renderer's whole frame, the four phases
 * after `pace` and what lies between them. `gpu` sums the GPU timestamps'
 * frames (fnl_frame_gpu_ms()), as many as `gpu_samples` says. `cycles` and
 * `missed` are the display's cycles and those a frame missed, where the
 * window server invites frames (Wayland) and 0 elsewhere. `period_ms` and
 * `hold_ms` are now's: the display period learnt, 0 while none is, and the
 * late latch's hold. */
typedef struct {
	size_t size;       /* sizeof(FnlFrameStats), set by the caller */
	uint64_t frames;   /* the renderer was asked to draw */
	uint64_t presents; /* and handed one to the display */
	uint64_t pace_us, fence_us, acquire_us;
	uint64_t record_us, submit_us, present_us;
	uint64_t rebuild_us, draw_us;
	uint64_t gpu_us, gpu_samples;
	uint64_t gpu_idle; /* frames whose slot the GPU had finished */
	uint64_t cycles, missed;
	uint64_t rebuilds; /* swapchains made */
	double period_ms, hold_ms;
} FnlFrameStats;

/* Start (or stop) counting FnlFrameStats, and keeping FnlFrameSample.
 * Since 0.9. */
FNL_API void fnl_set_frame_stats(FnlApp *app, bool on); /* [any] */
/* The totals so far, as many bytes of them as `out->size` says, so a caller
 * built against a shorter struct reads its prefix. False with no window, a
 * `size` too small for the field itself, or before counting was ever on.
 * Published once a frame, so up to a frame behind. Since 0.9. */
FNL_API bool fnl_frame_stats(const FnlApp *app, FnlFrameStats *out); /* [any] */

/* One drawn frame, as the totals above count it: its phases in
 * milliseconds, the presents before it (FnlFrame::index), and when its
 * state was latched, in seconds since the window opened (FnlFrame::time's
 * clock). `rebuild` is a swapchain made or retired, or a scene target
 * rebuilt, in its turn. `gpu_ms`
 * is the GPU's time on the frame by the renderer's timestamps, which are
 * read frames after it was drawn; -1 where none was read. */
typedef struct {
	uint64_t index;
	double time;
	float pace_ms, fence_ms, acquire_ms;
	float record_ms, submit_ms, present_ms;
	float rebuild_ms, draw_ms;
	bool presented; /* handed to the display, not only drawn */
	float gpu_ms;
} FnlFrameSample;

/* The frames drawn since the last call, while fnl_set_frame_stats() is on:
 * up to `max` of them into `out`, oldest first, each `stride` bytes after
 * the one before -- sizeof(FnlFrameSample), which lets a caller built
 * against a shorter struct read its prefix. Returns how many. A presented
 * frame the GPU timed waits for its time, eight frames or a quarter of a
 * second at most, and holds back the ones after it, so the order stays the
 * order drawn; once the window's loop has ended every frame is handed over.
 * The library keeps the last 1024; a caller that drains less often loses the
 * oldest, and `lost`, where not NULL, says how many since the last call.
 * Since 0.9. */
FNL_API int fnl_frame_samples(FnlApp *app, FnlFrameSample *out, int max,
							  size_t stride, uint64_t *lost); /* [any] */

/* A frame on the screen: which (FnlFrame::index) and when it got there, by
 * the display's own stamp, on FnlFrame::time's clock -- where the window
 * server or the driver says. KMS does for the frames it flips itself, the
 * copy path's, and for Vulkan's own display path, whose flips
 * the driver makes, where the driver says when (VK_EXT_present_timing).
 * Wayland by wp_presentation, X11 by the Present extension, Win32 by
 * DXGI's frame statistics, Direct3D 12's -- the last frame shown when the
 * next is presented, so at a rate past the display's not every frame --
 * and macOS by each drawable's presented time, Metal's own or MoltenVK's
 * (VK_GOOGLE_display_timing). `vblank` is a flip at the vertical blank,
 * where false is one that tore. */
typedef struct {
	uint64_t index;
	double time;
	bool vblank;
} FnlFrameShown;

/* The frames shown since the last call, while fnl_set_frame_stats() is
 * on, as fnl_frame_samples() hands its frames over: up to `max`, oldest
 * first, `stride` bytes apart, the last 1024 kept and `lost` the rest.
 * Joined on `index` with FnlFrameSample and FnlFrame, a frame's age when
 * shown; with FnlEvent::time, which is when the library read the input,
 * how long from that read to the screen; and with FnlEvent::input_age,
 * from the input itself. Since 0.9. */
FNL_API int fnl_frame_shown(FnlApp *app, FnlFrameShown *out, int max,
							size_t stride, uint64_t *lost); /* [any] */

/* Now, on the clock every stamp above is on -- FnlFrame::time,
 * FnlEvent::time and FnlFrameShown::time: seconds since the window opened,
 * monotonic, the same on every thread. The stamps arrive with events and
 * frames, after the fact; this reads the clock when the caller chooses,
 * which is what ties a clock of its own to the library's -- a game that
 * keeps time by itself reads both together once, and from then on knows
 * when a key went down (`time - input_age`) or a frame reached the screen
 * in its own time. 0 with no window. Since 1.1. */
FNL_API double fnl_time(const FnlApp *app); /* [any] */

/* How the window crosses a move to another GPU, renderer or kernel driver
 * (fnl_request_gpu()). The last frame on the device before is read back
 * and shown through the gap wherever the window server or the bare display
 * lets the library say what shows, and the first frames on the new device
 * dissolve from it over `ms`. Where no frame can be read back the window
 * fades to black over `ms` ahead of the move and up again after it, so the
 * gap, which every window server and the bare display fill with black or
 * with nothing, reads as the dark between two halves of one fade.
 * FNL_EVENT_GPU follows the dissolve. 250 until set, and held to 0 to
 * 5000; 0 is the cut, which is what a harness reading the frame right
 * after a move wants: the last frame is still read back for the gap, and
 * never drawn over the new device's. A window that is not on screen gets
 * no dissolve. A resize, a fullscreen toggle and a loss get none: the
 * first two are the window server's to animate and the frames stay
 * continuous, and a loss leaves nothing to read back. Since 0.9. */
FNL_API void fnl_set_transition_ms(FnlApp *app, int ms); /* [any] */

/* What the scene is actually being rendered at, in pixels: the render grid,
 * equal to the presentable area unless a scene size was pinned below or
 * supersampling enlarges it. The image it resolves into is the base size,
 * the area at native scale. */
FNL_API void fnl_scene_size_px(const FnlApp *app, int *w_px,
							   int *h_px); /* [any] */

/* The presentable area -- the region a scene draws into, which is the window
 * minus any titlebar the library is drawing.
 *
 * Two calls because two questions. The size in *pixels* is what to compare a
 * scene resolution against. The rectangle in *logical points* is where to draw
 * over it, and its origin is how an overlay finds the top of the content
 * without knowing whether there is a titlebar above it or how tall it is. */
FNL_API void fnl_content_size_px(const FnlApp *app, int *w_px,
								 int *h_px); /* [any] */
FNL_API void fnl_content_rect_pt(const FnlApp *app, int *x, int *y, int *w,
								 int *h); /* [any] */

/* Where the presentable area starts in pixels: its corner's offset from the
 * window's own, the grab ring some backends put round a window excluded, as
 * the last frame built drew it. With fnl_content_size_px(), the area's
 * rectangle in the window's pixels -- what a capture of the window is
 * measured in. Not fnl_content_rect_pt()'s origin times the scale: at a
 * fractional scale the titlebar's edge falls between two pixels, and which
 * one it is drawn on depends on the ring the window has, as a window
 * server's own measure would. Since 1.2. */
FNL_API void fnl_content_origin_px(const FnlApp *app, int *x_px,
								   int *y_px); /* [any] */

/* The smallest presentable area worth *offering*, in logical points: what to
 * filter a resolution menu or a list of presets against. It does not change
 * over a window's life.
 *
 * Advisory. It is not the size the window refuses to go below, which is
 * smaller: the library's floor is the titlebar it draws, with its buttons
 * and its controls on screen. Anything laid out inside the presentable area
 * should give way rather than assume this much room -- the area can be one
 * point tall. */
FNL_API void fnl_min_content_size_pt(const FnlApp *app, int *w_pt,
									 int *h_pt); /* [any] */

/* Fullscreen on the output the window is on, or back to the size it had
 * there. Asked for, as the two states below are: fnl_is_fullscreen() and
 * FNL_EVENT_WINDOW say what came of it. On KMS, whose window is the output
 * either way, it is the titlebar that goes. */
FNL_API void fnl_set_fullscreen(FnlApp *app, bool on); /* [any] */
/* The other two window states, which the library's own titlebar buttons drive
 * and which a replacement titlebar needs to drive for itself. Asked for, not
 * set: a window server may answer with something else or with nothing, and
 * what happened comes back through fnl_is_maximized() and the state events.
 *
 * There is no fnl_unminimize() to match, and no window server here offers one
 * -- a minimized window is restored by the desktop, not by itself. */
FNL_API void fnl_minimize(FnlApp *app);               /* [any] */
FNL_API void fnl_set_maximized(FnlApp *app, bool on); /* [any] */

/* Antialiasing. Each mode is built on the offscreen scene target, so where
 * fnl_offscreen_supported() is false, asking leaves the window at
 * FNL_AA_NONE. fnl_max_samples() is FSAA's further condition, and TAAU wants
 * a renderer that draws it -- which every renderer a build has does: a mode
 * the one drawing has not got is FNL_AA_NONE too. A control for a mode should
 * be drawn dim rather than left to fail quietly.
 *
 * FNL_AA_MSAA (FSAA) and FNL_AA_MLAA are deprecated for new code: they stay
 * in 1.x for compatibility, but the recommended antialiasing is FNL_AA_TAAU
 * (with the caller applying FnlFrame::jitter_x/y to its projection) and,
 * optionally, fnl_set_supersample() for spatial supersampling.
 *
 * The request is kept across devices, and fnl_antialias() reports what the
 * device drawing now makes of it: a move to a GPU that cannot draw FSAA
 * reads FNL_AA_NONE there, with an FNL_EVENT_ANTIALIAS, and a move back to
 * one that can draws it again, with another. A mode the device has no room
 * for at the scene's size reads FNL_AA_NONE the same way, and comes back at
 * a size it fits. A value that is not an FnlAntialias is taken as
 * FNL_AA_NONE, which turns antialiasing off. While supersampling is on
 * (fnl_supersample() above 100), FNL_AA_MLAA is not in force: fnl_antialias()
 * reads FNL_AA_NONE, the request is kept, and MLAA returns when supersampling
 * goes back to 100. The other modes stack with supersampling -- see
 * fnl_set_supersample().  New code should choose FNL_AA_TAAU with optional
 * supersampling; FNL_AA_MSAA and FNL_AA_MLAA are deprecated. */
FNL_API void fnl_set_antialias(FnlApp *app, FnlAntialias aa); /* [any] */

/* Supersampling: render the scene larger than its image and filter it back
 * down, so edges, shader aliasing and fine detail are antialiased at the
 * source rather than after the fact. `percent` is linear -- 150 renders at
 * 150% each way, 2.25 times the pixels, and 200 at twice each way -- and
 * multiplies whatever base size the scene has: the area, a size pinned with
 * fnl_set_scene_size_px(), or the one fnl_set_scene_budget_ms() chooses. An
 * antialiasing mode chooses none, TAAU included: it is given one of those.
 * Held to 100..400, where 100 is off; the aspect ratio is kept, the two axes
 * rounded apart by less than a pixel.
 *
 * Needs the offscreen target, as every antialiasing mode does: where
 * fnl_offscreen_supported() is false, or the device has no room for the
 * larger target, the scene is drawn at its base size and
 * fnl_scene_size_px() reports that size. The request is kept, and tried
 * again at the next size and on the next device.
 * FnlFrame::scene_w_px is the render grid the scene is drawn at, and
 * FnlFrame::area_w_px the presentable area it is filtered down to.
 *
 * It stacks with the antialiasing modes: underneath FSAA (which multisamples
 * at the render grid) and TAAU (whose jitter is in render-grid pixels), over
 * nothing, and in place of MLAA, which is not in force while it is on
 * (DESIGN *Supersampling*). The overlay and the client titlebar are never
 * supersampled: they are drawn at the window's own pixels. Since 1.3. */
FNL_API void fnl_set_supersample(FnlApp *app, int percent); /* [any] */
/* The supersampling percent asked for: 100 when off. What the device built
 * is fnl_scene_size_px()'s answer, which is the base size where the larger
 * target was refused. Since 1.3. */
FNL_API int fnl_supersample(const FnlApp *app); /* [any] */

/* The pointer's shape over what the caller draws. Values are pinned for
 * FnlKey's reason. The list is what every backend can show, which is why
 * there are no diagonal resizes in it. */
typedef enum {
	FNL_CURSOR_DEFAULT     = 0, /* the arrow */
	FNL_CURSOR_TEXT        = 1, /* an I-beam: text can be selected */
	FNL_CURSOR_POINTER     = 2, /* a hand: this can be pressed */
	FNL_CURSOR_CROSSHAIR   = 3,
	FNL_CURSOR_MOVE        = 4, /* this can be dragged any way */
	FNL_CURSOR_EW_RESIZE   = 5, /* a divider that moves left and right */
	FNL_CURSOR_NS_RESIZE   = 6, /* one that moves up and down */
	FNL_CURSOR_NOT_ALLOWED = 7,
	FNL_CURSOR_WAIT        = 8,
} FnlCursor;

/* Choose that shape. It is state, not a region: it stays until the next call,
 * so a caller with a text field sets FNL_CURSOR_TEXT when FNL_EVENT_MOTION
 * enters the field and FNL_CURSOR_DEFAULT when it leaves.
 *
 * It applies over what the caller draws: the presentable area, a titlebar of
 * its own, and the run of the library's bar that fnl_titlebar_reserve() gave
 * it. Elsewhere the shape is the library's: its own titlebar and controls
 * show the arrow, the resize edges show their direction, and a captured
 * pointer shows nothing. None of those forgets the choice.
 *
 * There is no FNL_CURSOR_NONE: fnl_set_cursor_hidden() hides the pointer over
 * the caller's own area, and a capture hides it everywhere. An unknown value
 * is ignored. On Wayland the shape is a request the compositor draws from the
 * user's theme, and one without wp_cursor_shape_v1 leaves the cursor as it
 * found it. */
FNL_API void fnl_set_cursor(FnlApp *app, FnlCursor shape); /* [any] */

/* Hide the pointer over what the caller draws -- the same area
 * fnl_set_cursor()'s shape covers, on every backend -- as a fullscreen game
 * does, without a capture's grab of the pointer. The library's titlebar, its
 * resize edges and a capture keep their cursor. The shape and the image stay
 * set, and `hidden` false shows them again. On Wayland it wants
 * wp_cursor_shape_v1, as fnl_set_cursor() does: core wl_pointer cannot bring
 * the theme's pointer back, so without it the pointer stays shown. Since
 * 1.2. */
FNL_API void fnl_set_cursor_hidden(FnlApp *app, bool hidden); /* [any] */

/* The largest side fnl_set_cursor_image() takes, in pixels. */
#define FNL_CURSOR_IMAGE_MAX 256

/* The pointer as an image of the caller's, shown where fnl_set_cursor()'s
 * shape would be and in its place: over what the caller draws, and nowhere
 * else -- the library's titlebar, its resize edges and a capture keep theirs,
 * as they do over a shape. The window server draws it as it draws its own
 * cursor, so it follows the hand with no frame of delay.
 *
 * `rgba` is w * h pixels, four bytes each in that order, rows top first and
 * packed, alpha straight (not premultiplied) and the colour sRGB; the call
 * copies it, so the storage is the caller's again on return. (hot_x, hot_y)
 * is the pixel of it that is the pointer's position. Each side is 1 to
 * FNL_CURSOR_IMAGE_MAX pixels, and the hotspot inside them.
 *
 * `scale120` is how many of the image's pixels make a point, in 120ths as
 * fnl_scale120() is: 120 for an image drawn for 100%, 240 for one drawn at
 * twice the size for 200%; 0 is 120. On Wayland the compositor is told, and
 * on Cocoa AppKit, and the image is w * 120 / scale120 points wide at any
 * scale, sharp where scale120 is the output's. X11, KMS and Win32 have no
 * scale for a cursor and show the image pixel for pixel, so there the
 * caller passes the image it made for fnl_scale120(). KMS's cursor plane
 * is the driver's size, 64 pixels a side on some: a larger image is cropped
 * to it around the hotspot, and the log says so once.
 *
 * NULL puts the shape back, and returns true. The image is state as the
 * shape is, and stays until the next call; the same image again is
 * compared against the last -- a pass over its pixels -- and sets nothing
 * new, so a caller may set it every frame it changes and skip the call on
 * one it does not. A call with a size, a hotspot or a scale out of range
 * (above 16 times) is ignored and returns false.
 *
 * True when the image was taken and the backend shows images: Wayland with
 * wp_cursor_shape_v1 (which is what brings the shape back over the library's
 * own parts), X11 with RENDER, and Win32, Cocoa and KMS. Elsewhere -- a
 * Wayland or X11 server without those -- it returns false and the pointer
 * keeps fnl_set_cursor()'s shape, which a caller sets beside the image for
 * that reason; so it does, with a line in the log, for an image the system
 * would make no cursor of. Known once the window is open. */
FNL_API bool fnl_set_cursor_image(FnlApp *app, const uint8_t *rgba, int w,
								  int h, int hot_x, int hot_y,
								  int scale120); /* [any] */

/* The window's title, which FnlInitDesc::title set at fnl_init(): the
 * window server's and the library's own titlebar's. UTF-8; NULL or empty
 * puts "Fenestal" back, and past 127 bytes it is cut at a character's
 * start; a control character, or a byte that is no UTF-8, becomes a space.
 * Asked for, as the knobs above are: the window server is told on the pump's
 * next turn and the bar on the next frame. */
FNL_API void fnl_set_title(FnlApp *app, const char *utf8); /* [any] */

/* The largest side of one of fnl_set_icon()'s images, in pixels, and the
 * most images one call takes. */
#define FNL_ICON_IMAGE_MAX 1024
#define FNL_ICON_IMAGES_MAX 16

/* One picture of the program's icon: `rgba` is w * h pixels, four bytes
 * each in that order, rows top first and packed, alpha straight (not
 * premultiplied) and the colour sRGB, as fnl_set_cursor_image()'s are.
 * Frozen, as the structs the library fills are: fnl_set_icon() takes an
 * array of them, and an array has no `size` to tell an older caller's
 * stride by. */
typedef struct {
	const uint8_t *rgba;
	int w, h;
} FnlIconImage;

/* The program's icon, as one picture at several sizes: the window server's
 * -- the taskbar, the task switcher, the window list -- and the library's
 * own titlebar's, which draws it at its left end, before the title, where
 * the window wears that bar and on KMS too, where nothing else would show
 * it. A caller's own bar (fnl_titlebar_custom()) draws its own. It is
 * this window's, as the title is: one made with fnl_window_create() is
 * given its own.
 *
 * `images` is `count` pictures of the one icon, each side 1 to
 * FNL_ICON_IMAGE_MAX pixels, at most FNL_ICON_IMAGES_MAX of them, in any
 * order. Each place takes the one that fits it best -- the smallest at
 * least as large as it wants, or the largest -- and scales it to its size,
 * so a set drawn for the sizes that matter (16, 24, 32, 48 and a large
 * one) is drawn pixel for pixel at the scales those are for. The call
 * copies them, so the storage is the caller's again on return.
 *
 * Where each goes: Win32 takes the big and the small icon for the window
 * (WM_SETICON); X11 the whole set as _NET_WM_ICON, up to 256 pixels a
 * side; Wayland the square ones through xdg_toplevel_icon_v1 where the
 * compositor offers it, and nothing otherwise, its icon being the desktop
 * entry's that app_id names; Cocoa the application's, in the Dock, since
 * a Mac has no icon of a window's own; and KMS the titlebar's alone.
 *
 * NULL or a count of 0 takes the icon away: the titlebar draws none, and
 * the window server shows what it showed before the first call -- the
 * executable's or the bundle's own, or the desktop entry's. The icon is
 * state, as the title is, and the same set again is compared against the
 * last and sets nothing new. False, and nothing changed, for a size or a
 * count out of range or no memory for the copy; true when the icon was
 * taken, whether or not the window server shows one. Since 1.1. */
FNL_API bool fnl_set_icon(FnlApp *app, const FnlIconImage *images,
						  int count); /* [any] */

/* Let the pointer go. There is no call that *takes* it: a capture begins with
 * the user clicking into the presentable area. */
FNL_API void fnl_release_pointer(FnlApp *app); /* [any] */

/* Render the scene at a fixed size and scale the result over the window -- what
 * a game calls a render scale. (0, 0) is native: the scene is drawn straight
 * into the window at its own resolution.
 *
 * A size larger than the presentable area on either axis is ignored rather than
 * fitted, because fitting means either distorting the aspect or picking a size
 * nobody chose. Needs the offscreen target, so fnl_offscreen_supported() is how
 * to tell before offering the control. A call turns fnl_set_scene_budget_ms()
 * off: the size is the caller's again. Supersampling multiplies this size as
 * it does the area's: a pin is the image the scene resolves into, and the
 * render grid is that image's size times fnl_supersample()'s percent. */
FNL_API void fnl_set_scene_size_px(FnlApp *app, int w_px, int h_px); /* [any] */

/* The scene sized by the library, to a GPU time a frame: from `ms` on, the
 * scene's size follows fnl_frame_gpu_ms() -- smaller where frames cost more
 * than `ms`, back up towards the presentable area's own where they cost
 * well under it -- as fnl_set_scene_size_px() would size it, for a GPU too
 * slow for the window it draws. Each way the same fraction, of 0.17 at the
 * least, and the whole area once it is near it. A change restarts what
 * TAAU has gathered, so the size moves reluctantly: down at once where a
 * frame is near half again over, else after two readings of the figure
 * over the budget; up after two seconds under it. Read the size chosen in
 * FnlFrame::scene_w_px, which supersampling multiplies.
 *
 * 0, a negative or a NaN turns it off, and the scene is native again.
 * fnl_set_scene_size_px() turns it off too, its size the caller's, as
 * does the titlebar's scaling checkbox, which a budget unticks and a tick
 * pins the size again by. Off by default. A budget is the
 * GPU's time and not the display's: under a 60 Hz display's 16.7 ms, 9 to
 * 10 leaves room for the frames that cost more than the mean. Needs the
 * offscreen target, as a scene size does, and a GPU that times its frames:
 * where fnl_frame_gpu_ms() has no figure the scene stays as it is. Since
 * 1.2. */
FNL_API void fnl_set_scene_budget_ms(FnlApp *app, double ms); /* [any] */

/* Two diagnostics, for a caller drawing a status readout. Both can change
 * between calls -- a window dragged to another monitor changes the first,
 * and a move to another GPU or renderer the second -- and either may be an
 * empty string before there is a window or a device to ask.
 *
 * fnl_output_name() hands back a per-thread snapshot, valid until the next
 * call *on that thread*; FNL_EVENT_OUTPUT says when it would answer
 * differently. On Wayland it is the connector and then the monitor's make
 * and model in brackets, and for a window across two monitors both, joined
 * by " + ": a name to show. The one to save, to compare and to ask for is
 * fnl_output_name_at()'s, which every other backend gives here as well.
 * Every such name is one line of UTF-8, with a question mark for each
 * control character and each byte that is no UTF-8.
 * fnl_present_mode() is the renderer's own name for what it resolved to
 * ("FIFO", "sync interval 1 (vsync)"), not a normalised enum. A name does not
 * say whether presents are in step with the display: on Wayland vsync on and
 * off both present `MAILBOX` where the surface offers it, so read fnl_vsync()
 * for that.
 *
 * A window presents without vsync until asked otherwise: FNL_VSYNC=1 in the
 * environment starts it vsynced, a diagnostic as FNL_ECHO_EVENTS is, read as
 * the window is made, and fnl_set_vsync() changes it later. Off asks for the
 * fastest present the surface offers -- MAILBOX, then IMMEDIATE, under Vulkan;
 * a swap or sync interval of 0 elsewhere -- and may still be paced by the
 * refresh where nothing else is on offer (DESIGN *Vsync and present modes*).
 * The frames of a window without vsync are capped at 360 a second;
 * fnl_set_max_fps() sets another figure, 0 for none, FNL_MAX_FPS names one as
 * the window is made, and the library's own titlebar carries a spin box that
 * changes it at run time (*The titlebar controls* in DESIGN). */
FNL_API const char *fnl_output_name(const FnlApp *app);  /* [any] */
FNL_API const char *fnl_present_mode(const FnlApp *app); /* [any] */

/* Whether the window presents in step with the display, off unless asked on
 * -- by FNL_VSYNC=1 in the environment, or by this. On is FIFO, whose
 * present waits for the display, except where the window server invites
 * frames: there the invitation is the throttle and the present is MAILBOX,
 * which does not tear, so a compositor's FIFO barrier is not a second
 * throttle (DESIGN *Vsync and present modes*). A change lands at the next
 * frame, which builds the swapchain again where the mode differs -- a
 * tearing mode's is not the vsynced one's -- though where Wayland offers
 * `MAILBOX`, on and off are both `MAILBOX` and nothing is rebuilt.
 * Under KMS the two are two ways to the screen: off draws offscreen and
 * flips each frame as it comes, at the rate the cap allows, and on hands the
 * frames to the display's own driver, so a change makes the surface again
 * and costs a mode set (DESIGN *So vsync off takes the copy path*).
 * fnl_present_mode() says what the renderer resolved to, and
 * fnl_frame_samples() what the pacing then cost. */
FNL_API void fnl_set_vsync(FnlApp *app, bool on); /* [any] */
FNL_API bool fnl_vsync(const FnlApp *app);        /* [any] */

/* The cap on the frames of a window without vsync, in frames a second:
 * 360 until set, or what FNL_MAX_FPS named, and 0 for none. Any 32-bit
 * figure is kept exactly; one the GPU cannot reach means frames as fast as
 * it draws them. Vsync on paces by the display instead and leaves the cap
 * for when it goes off again. This is the figure the titlebar's spin box
 * shows and edits; a program that sets its own leaves the box out
 * (FNL_TITLEBAR_FPS) or lets the person change it. An edit open in the box
 * is dropped. The getter rounds a fraction FNL_MAX_FPS named, such as
 * 59.94, to whole frames a second. Since 1.1. */
FNL_API void fnl_set_max_fps(FnlApp *app, uint32_t hz); /* [any] */
FNL_API uint32_t fnl_max_fps(const FnlApp *app);        /* [any] */

/* Which backend and which renderer this program is running on -- together,
 * its platform. The backend is "Wayland", "X11", "Win32", "Cocoa" or "KMS"
 * -- a bare display, no window server -- and the renderer is the name of
 * what fnl_renderer() answers: "Vulkan", "Direct3D 12" or
 * "Metal". A Linux build has Wayland, X11 and KMS, and fnl_init() opens
 * the first the session has -- Wayland where WAYLAND_DISPLAY is set, X11
 * where DISPLAY is, KMS where neither is -- or the one FNL_BACKEND names
 * in the environment ("wayland", "x11", "kms"), which it opens or fails.
 * For showing rather than branching on: fnl_backend() is the value for
 * that. fnl_gpu_name() is the *device*. The backend's name does not change over
 * a window's life; the renderer's does with a move to another renderer's GPU,
 * and each name is a constant, so the pointer keeps. Empty before there is a
 * window. */
FNL_API const char *fnl_backend_name(const FnlApp *app); /* [any] */
/* The same backend as a value, to branch on: FNL_BACKEND_DEFAULT with no
 * window. Fixed for the window's life. */
FNL_API FnlBackend fnl_backend(const FnlApp *app); /* [any] */

/* What the backend above is itself running on, where that is not the
 * machine. Every backend this library drives is the system's own, so this
 * has been empty since wine stopped being a target: it is kept for the 1.x
 * ABI. The pointer keeps. */
FNL_API const char *fnl_window_host(const FnlApp *app);   /* [any] */
FNL_API const char *fnl_renderer_name(const FnlApp *app); /* [any] */
/* What the renderer's frames reach the window through, as fnl_gpu_via_at()
 * says it for the entry in use. Since 1.0 no renderer presents another
 * way, so this is always ""; it is kept for the 1.x ABI. Since 0.9. */
FNL_API const char *fnl_renderer_via(const FnlApp *app); /* [any] */
/* The output the window is on, in logical points -- what a size-picker has to
 * filter against, since a window larger than its monitor is one the compositor
 * will clamp and never show whole. Zeroed when no output is known yet. */
FNL_API void fnl_output_size_pt(const FnlApp *app, int *w_pt,
								int *h_pt); /* [any] */

/* That output's refresh rate in millihertz, as the window server says it
 * -- 60000 for 60 Hz, 59951 for what most panels call 60; on Win32 the
 * display configuration's signal -- and 0 where it says nothing. What the
 * frame loop spaces frames on until it has measured the period itself.
 * Since 0.9. */
FNL_API unsigned fnl_output_refresh_mhz(const FnlApp *app); /* [any] */

/* ---- display modes and outputs --------------------------------------------
 *
 * On KMS there is no window server: the window is the whole of one output,
 * in one of that output's display modes, and these choose both. Everywhere
 * else a window server sizes the window -- the mode count is 0, the mode
 * getters return false, and fnl_request_mode() does nothing;
 * fnl_request_size_pt() is the knob there, and on KMS it is the one that
 * does nothing. The outputs are every backend's: under a window server they
 * are its monitors, and fnl_request_output() moves the window to one.
 * Since 0.9.
 *
 * A mode is named by value, not by index, so a request still means what it
 * meant if the list changed in between: the list is the output the window
 * is on, and moving to another output gives another. Requests are spent on
 * the pump's next turn, like the knobs above; a mode the output will not
 * show is gone back from, with one line through the log sink, and leaves
 * the list. The window fills the output in the new mode, titlebar and all
 * -- at the panel's shape rather than the mode's where FnlAspect below says
 * so -- and the change arrives as FNL_EVENT_RESIZE where the size moved and
 * as FNL_EVENT_OUTPUT where the output or its refresh did. Where the GPU
 * drives the display itself, either one rebuilds the device as a lost
 * surface does: on_gpu_lost and on_gpu_created run. */
typedef struct {
	int w_px, h_px;
	unsigned int refresh_mhz; /* millihertz: 59940 is 59.94 Hz */
} FnlMode;

/* The modes of the output the window is on, largest first and, within a
 * size, fastest first; fnl_mode_get() copies one out, and false past the
 * end. fnl_mode_current() is the one in force. */
FNL_API int fnl_mode_count(const FnlApp *app);                      /* [any] */
FNL_API bool fnl_mode_get(const FnlApp *app, int i, FnlMode *mode); /* [any] */
FNL_API bool fnl_mode_current(const FnlApp *app, FnlMode *mode);    /* [any] */
/* Set this mode: its size exactly, and of those the refresh nearest. A size
 * the output does not have does nothing. */
FNL_API void fnl_request_mode(FnlApp *app, const FnlMode *mode); /* [any] */

/* The outputs the window can be moved to, the one it is on among them, a
 * monitor plugged in or out with the window open joining or leaving the
 * list. On KMS they are the kernel's names ("eDP-1", "HDMI-A-1") for those
 * connected on the GPU that drives the window, which leaves one that went.
 * Under a window server they are its monitors, by its names for them: the
 * connector on Wayland and X11 ("DP-1"), the GDI device on Win32
 * ("DISPLAY2"), AppKit's name on macOS, with " (2)" after a second of one
 * model. fnl_output_name_at() is a per-thread snapshot, as
 * fnl_output_name() is, and "" past the end.
 * fnl_request_output() moves the window there; a name not in the list, or
 * the output the window is on, does nothing. On KMS the window takes that
 * output's preferred mode. Under a window server it keeps its size and
 * state -- maximized or fullscreen there as here -- at the same offset into
 * the monitor's work area, pulled inside it. Wayland moves only a
 * fullscreen window, its clients placing nothing, and the Mac does not move
 * one: each says so through the log sink. The move arrives as
 * FNL_EVENT_OUTPUT, as one by the user does. */
FNL_API int fnl_output_count(const FnlApp *app);                  /* [any] */
FNL_API const char *fnl_output_name_at(const FnlApp *app, int i); /* [any] */
FNL_API void fnl_request_output(FnlApp *app, const char *name);   /* [any] */

/* ---- a mode the panel shows otherwise than it is drawn ---------------------
 *
 * KMS sets the mode it is asked for, and the monitor then decides how the
 * picture fills its panel. Two of its habits change the picture's shape:
 *
 * - A mode whose shape is not the panel's -- 1280x1024 or 800x600 on a 16:9
 *   panel, anything but 1920x1200 on a 16:10 one -- is stretched to fill it,
 *   so a circle drawn round comes out an ellipse. The panel's shape is read
 *   as its preferred mode's, the one its pixels are square at.
 * - An HDMI monitor whose EDID does not say it underscans shows the TV
 *   timings -- 1080p, 720p, 576p and 480p as television sets them --
 *   overscanned, a few percent larger than the panel, the edges cut off.
 *
 * And a third habit changes its motion: a monitor whose panel runs at one
 * rate converts a mode of another -- 75 Hz into its 60 -- dropping or
 * repeating frames, or tearing mid-picture where its scaler switches
 * frames as they come. Nothing a monitor sends says which it does.
 *
 * FnlAspect chooses what the library does about the first, FnlOverscan about
 * the second and FnlRates about the third. All three are KMS's alone: under
 * a window server the window server owns the modes, the calls do nothing
 * and fnl_pixel_aspect() is 1. They are spent on the pump's next turn, as
 * fnl_request_mode() is, and the window takes the result as a resize where
 * the size moved (FNL_EVENT_RESIZE); FNL_KMS_ASPECT, FNL_KMS_OVERSCAN and
 * FNL_KMS_RATES in the environment ("squeeze", "native", "stretch"; "pc",
 * "drop", "keep"; "all", "native") choose them for a program that makes no
 * call, read as the window is made.
 * Since 1.1. */
typedef enum {
	/* The default. Where the mode's shape is not the panel's, the window
	 * takes the panel's shape -- 1365x768 in a 1024x768 mode on a 16:9 panel,
	 * one edge grown and never one shrunk -- and the display's plane scaler
	 * squeezes each frame into the mode, which the monitor's stretch then
	 * undoes: the whole panel, and square pixels. Such a mode is drawn by the
	 * copy path, vsync or not, since only the library's own scanout can ask
	 * the plane to scale. Where the driver refuses the scaled plane, the mode
	 * is shown as FNL_ASPECT_STRETCH shows it, with one line through the log
	 * sink. Wrong for a monitor set to show a mode 1:1 or with bars. */
	FNL_ASPECT_SQUEEZE = 0,
	/* Offer only the modes of the panel's shape, the preferred one always:
	 * nothing is stretched, and fewer modes are on offer. */
	FNL_ASPECT_NATIVE = 1,
	/* Set the mode as it is and leave its shape to the monitor. A caller can
	 * still draw square: fnl_pixel_aspect() says how wide each pixel is
	 * shown. */
	FNL_ASPECT_STRETCH = 2,
} FnlAspect;

typedef enum {
	/* The default. On such a monitor a TV timing is set as a computer's: the
	 * same size and refresh in the VESA reduced-blanking timing (CVT-RB),
	 * which monitors show as computer input, unscaled by overscan. Kept as
	 * the TV timing where the computed one is outside the range the EDID
	 * declares, and where the driver refuses it (one line through the log
	 * sink). Such a mode is drawn by the copy path, vsync or not: the
	 * display's own driver sets the timings it lists and no other. */
	FNL_OVERSCAN_PC_TIMING = 0,
	/* Offer none of the TV-timed modes on such a monitor, the preferred one
	 * always. */
	FNL_OVERSCAN_DROP = 1,
	/* Set the TV timings as they are. */
	FNL_OVERSCAN_KEEP = 2,
} FnlOverscan;

typedef enum {
	/* Offer every refresh the monitor lists: many panels run at the rate
	 * they are sent, where another rate is a real choice, and a converted
	 * one is then the user's to make. */
	FNL_RATES_ALL = 0,
	/* The default. Offer only the modes whose refresh is the panel's own,
	 * the preferred one always: within 1% of the preferred mode's refresh,
	 * or on a monitor whose connector says it can vary its refresh
	 * (vrr_capable) inside the vertical range its EDID declares, where the
	 * panel follows the rate. No mode offered is one a panel converts. */
	FNL_RATES_NATIVE = 1,
} FnlRates;

/* Choose what a mode of another shape than the panel's does; see FnlAspect.
 * A value out of range does nothing. */
FNL_API void fnl_set_aspect(FnlApp *app, FnlAspect how); /* [any] */
/* The choice in force: the last set, else the environment's, else
 * FNL_ASPECT_SQUEEZE. */
FNL_API FnlAspect fnl_aspect(const FnlApp *app); /* [any] */
/* Choose what a TV timing does on a monitor that overscans it; see
 * FnlOverscan. A value out of range does nothing. */
FNL_API void fnl_set_overscan(FnlApp *app, FnlOverscan how); /* [any] */
/* The choice in force, as fnl_aspect() says its own. */
FNL_API FnlOverscan fnl_overscan(const FnlApp *app); /* [any] */
/* Choose which refreshes are offered; see FnlRates. A value out of range
 * does nothing. */
FNL_API void fnl_set_rates(FnlApp *app, FnlRates which); /* [any] */
/* The choice in force, as fnl_aspect() says its own: else
 * FNL_RATES_NATIVE. */
FNL_API FnlRates fnl_rates(const FnlApp *app); /* [any] */
/* How wide one of the window's pixels is shown, its height being 1: 1.0
 * where the panel shows the frame as drawn, 1.333 where a 1024x768 mode is
 * stretched over a 16:9 panel. A scene that wants circles round under
 * FNL_ASPECT_STRETCH divides its horizontal extent by this. Moves with the
 * window's size, so read it at FNL_EVENT_RESIZE and FNL_EVENT_OUTPUT. 1.0
 * with no window and under a window server. */
FNL_API float fnl_pixel_aspect(const FnlApp *app); /* [any] */

/* The surface scale in 120ths: 120 is 100%, 180 is 150%. It is whatever the
 * desktop asks for: the fractional-scale protocol on Wayland, the window's own
 * DPI on Win32, the Xft.dpi resource on X11, the backing scale on macOS
 * (120 or 240). 120ths rather than a float
 * because they are exact, and every layout figure is derived from the scale
 * by integer arithmetic. */
FNL_API int fnl_scale120(const FnlApp *app); /* [any] */

/* The colour the window is presented in, and how far above SDR white the
 * output can show -- the frames' FnlFrame::color, for a thread that is not
 * drawing one. False with no window, writing nothing. */
FNL_API bool fnl_output_color(const FnlApp *app,
							  FnlOutputColor *out); /* [any] */

/* What the output the window is on can show, as many bytes of it as
 * `out->size` says: whether HDR is possible there, whether it is on, how
 * bright, how dark, and which colours. It moves with the window and with the
 * desktop's settings, which FNL_EVENT_OUTPUT_HDR says. False with no window
 * or a `size` too small for the field itself, writing nothing. Since 1.3. */
FNL_API bool fnl_output_hdr(const FnlApp *app, FnlOutputHdr *out); /* [any] */

/* Ask for another colour to present in while the program runs, on
 * FnlInitDesc::want_color's terms: an HDR space is granted where the window's
 * output offers it, or the other HDR space where that is the one it has, and
 * is SDR otherwise; FNL_COLOR_SRGB goes back to SDR. The colour is the
 * host's, so every window on it is asked. Where the answer is another than
 * the one in force the device is built again, as after a lost surface:
 * on_gpu_lost and on_gpu_created run, FNL_EVENT_COLOR follows, and
 * fnl_output_color() says what was granted. Where it is the same nothing
 * is rebuilt. The request stands: a window that asked for HDR and got SDR
 * takes it up on an output that has it.
 *
 * Does nothing for a value out of range, or where FNL_COLOR in the
 * environment names the colour, which says so once through the log sink.
 * Since 1.3. */
FNL_API void fnl_request_color(FnlApp *app, FnlColorSpace space); /* [any] */

/* Ask for a presentable area of this size, in logical points. The window comes
 * out taller by whatever titlebar the library is drawing.
 *
 * A request, not a setting: a compositor may answer with a different size or
 * ignore it entirely, and a maximized or fullscreen window will certainly
 * ignore it. Read the size back from the next frame rather than assuming.
 * On KMS the window is its output's mode, and fnl_request_mode() is how to
 * change that; this does nothing there. */
FNL_API void fnl_request_size_pt(FnlApp *app, int w_pt, int h_pt); /* [any] */

/* The held keys, as a set. Safe from [any] thread and cheap enough to ask
 * every frame. Asked per key and answered per key: FNL_KEY_W held says
 * nothing about FNL_KEY_UP.
 *
 * Focus arriving seeds the set from the keys that are *already* down, and
 * focus leaving clears it, because the matching releases are never
 * delivered. */
FNL_API bool fnl_key_down(const FnlApp *app, FnlKey k); /* [any] */

/* ---- text entry -----------------------------------------------------------
 *
 * Switch text entry on or off. Off is how a window starts, and off costs
 * nothing: no key is put through the layout and the event stream is the
 * positional one described at FnlKey.
 *
 * On, three things change, and all three are what a text field needs:
 *
 *   FNL_EVENT_TEXT   each character a key press types, under the layout,
 *                    Shift, Caps Lock, Num Lock and AltGr the user has -- so
 *                    the key FNL_KEY_Q names types "a" on an AZERTY board. It
 *                    arrives after the FNL_EVENT_KEY for the same press. A
 *                    press with Ctrl, Alt or Super down types nothing: that
 *                    is a shortcut, and the key event is how to read it. On
 *                    macOS Alt is Option, which is that system's AltGr on
 *                    either side, and a press with it types what the layout
 *                    has there.
 *   repeats          a held key repeats, as FNL_EVENT_KEY with `repeat` set
 *                    and as the text it types again.
 *   Escape           stops closing the window and is only a key, so that a
 *                    field can use it to cancel. The other actions
 *                    (FnlAction), and the close action bound to any other
 *                    key, are left alone.
 *
 * It is a mode because repeats and a live Escape are wrong for a game and
 * right for a text field, and only the caller knows which it is showing. Turn
 * it on when a field takes focus and off when it gives it up.
 *
 * ---- composing -------------------------------------------------------------
 *
 * Some text is typed in more than one step: an accent and then the letter it
 * goes on, or a run of keys an input method turns into something else. What
 * has been typed towards it and not yet settled is the *composition*. It
 * arrives as FNL_EVENT_COMPOSE and is read with fnl_compose_text(); when it
 * settles, the result arrives as ordinary FNL_EVENT_TEXT and the composition
 * goes back to empty. A text field draws it at the caret, marked as
 * provisional, and inserts nothing until the text events come.
 *
 * Who composes depends on where this is running, and the event stream is the
 * same either way:
 *
 *   Wayland   the compositor's input method, through the text-input protocol:
 *             dead keys, Compose and CJK entry, with the composition reported.
 *             Where a compositor has none, the library composes dead keys
 *             itself, as on X11 -- and where FNL_NO_INPUT_METHOD is set in
 *             the environment, which leaves the compositor's unbound. A
 *             diagnostic, as FNL_ECHO_EVENTS is.
 *   X11       the library, for dead keys only: an accent key and the letter
 *             after it become one character, from a table generated out of
 *             Unicode's own decompositions. No Compose key, no input method.
 *   Win32     the system. Dead keys and an input method's result arrive as
 *             text; a composition in progress is reported as
 *             FNL_EVENT_COMPOSE for the caller to draw, and the system's
 *             own composition window is kept hidden where imm32 loads. The
 *             system draws it only where imm32 does not.
 *   Cocoa     the system's input method, through NSTextInputClient: dead
 *             keys, the accent menu's keys and CJK entry, with the
 *             composition -- AppKit's marked text -- reported.
 *   KMS       the library, as on X11, through the layout the console is
 *             configured with (XKBLAYOUT and the rest, in
 *             /etc/default/keyboard or /etc/vconsole.conf), read from
 *             xkeyboard-config's own files, or the one FNL_KMS_LAYOUT in
 *             the environment names, as "de(nodeadkeys)". Without the
 *             files, keys arrive and text entry types nothing.
 *
 * One thing to expect where an input method is composing: a key it takes for
 * itself is not delivered as a press, and its release may still be. A caller
 * pairing presses with releases should ignore a release it saw no press for.
 * On macOS the key a composition begins with is delivered all the same, and
 * the ones after it are not.
 *
 * [any]. It is a flag the pump reads as each key arrives, so it applies from
 * the next key press on and never to one already delivered -- which is why a
 * key that *opens* a field does not also type into it, nor, held down,
 * repeat into it. */
FNL_API void fnl_set_text_input(FnlApp *app, bool on); /* [any] */
FNL_API bool fnl_is_text_input(const FnlApp *app);     /* [any] */

/* The composition, as UTF-8. Copies at most `size` bytes including the
 * terminator, never splitting a character, and returns the length of the
 * whole thing -- so a return of `size` or more says the buffer was short.
 * Empty when nothing is being composed. `buf` may be NULL with a size of 0,
 * to ask only how long it is. */
FNL_API size_t fnl_compose_text(const FnlApp *app, char *buf,
								size_t size); /* [any] */

/* Where the caret is, in window points: the rectangle an input method puts
 * its candidate list beside. Only a hint and only used where there is such a
 * list, but a field that does not say gets its candidates at the window's
 * corner. Call it when the caret moves. */
FNL_API void fnl_set_text_rect_pt(FnlApp *app, int x, int y, int w,
								  int h); /* [any] */

/* ---- the clipboard --------------------------------------------------------
 *
 * Plain text, as UTF-8, and nothing else: no images, no rich text, no
 * drag and drop.
 *
 * Lines end in LF both ways. Windows' clipboard holds CRLF, and the library
 * turns one into the other at its edge there; elsewhere the text is what the
 * program holding it gave, which by convention is LF already. A lone CR is
 * passed through as it came.
 *
 * fnl_clipboard_set() puts a copy of the string on the desktop's clipboard.
 * What is offered is UTF-8: each byte that is no UTF-8 becomes a question
 * mark, and line breaks and tabs are kept. False only for no window, no
 * memory or a NULL string. On a bare display
 * (KMS) there is no other program to share one with, and a paste is what
 * a window of this program copied last.
 *
 * Reading is a request and an answer, because on Wayland and X11 the text
 * is in another program and has to be asked for:
 * fnl_clipboard_request() asks, FNL_EVENT_CLIPBOARD says the answer is in --
 * always, with a length of zero when the clipboard held no text -- and
 * fnl_clipboard_text() hands it over, on fnl_compose_text()'s terms: a
 * return of `size` or more says the buffer was short and the text was cut.
 * What it returns is the last answer received and stays until the next one.
 *
 * The answer is to the question, not to each asking of it: requests made
 * before one has been answered share that answer and its one event. On
 * Wayland and X11 the program holding the text is given three seconds of
 * silence, renewed by each piece, with a minute for the whole; one that
 * stops, or sends more than 64 MiB, is answered for with an empty clipboard
 * rather than with part of one. On Windows and macOS the system may hold
 * their promise from another program: Windows reads it on a thread of its
 * own and answers no text after three seconds; macOS asks AppKit with its
 * wait shortened to ten seconds. A paste is UTF-8: each byte that is no
 * UTF-8 becomes a question mark. The event travels in the queue like any
 * other, but one
 * dropped in an overflow is not lost with the rest: it is delivered after
 * FNL_EVENT_LOST, once the queue has been drained.
 *
 * Both act on the pump's next turn, like the other knobs that reach the
 * window server. Call them in answer to a key press: Wayland lets a client
 * touch the clipboard only while it has the keyboard, and only on the
 * strength of an input event it was actually sent. */
FNL_API bool fnl_clipboard_set(FnlApp *app, const char *utf8); /* [any] */
FNL_API void fnl_clipboard_request(FnlApp *app);               /* [any] */
FNL_API size_t fnl_clipboard_text(const FnlApp *app, char *buf,
								  size_t size); /* [any] */

/* ---- a screenshot ---------------------------------------------------------
 *
 * A finished frame as pixels: the scene, scaled and antialiased as the
 * window shows it, with what on_overlay drew over it.
 *
 * It is a request and an answer, as the clipboard is, because the GPU is
 * still drawing the frame when the call that asks returns.
 * fnl_screenshot_request() asks for a frame drawn after the call,
 * FNL_EVENT_SCREENSHOT says two or three frames later that it is there, with
 * its size, and fnl_screenshot_take() hands it over. No frame waits for it:
 * the one that is copied is presented like any other, with the copy at its
 * end for the GPU to make, and the conversion is the taking thread's.
 *
 * The pixels are four bytes each, R, G, B and A in that order, A always 255;
 * rows run from the top down with nothing between them. They are sRGB --
 * its primaries and its transfer -- whatever the window presents in
 * (fnl_output_color()): an SDR window's are the bytes it shows, and of an
 * HDR one 1.0, SDR white, is 255 and what is brighter or outside sRGB's
 * primaries is clipped.
 *
 * What is in it is the program's area, the one FnlFrame::area_w_px and
 * area_h_px measure: no titlebar in a window. What the library draws *over*
 * that area is in it as it is on the screen: the window outline, a point
 * wide along the left, right and bottom edge; the metrics panel; an open
 * drop-down. A fullscreen window has no outline. The pointer never is, not
 * as a shape and not as fnl_set_cursor_image()'s: the window server draws it
 * and not the frame. A pointer the program draws itself is.
 *
 * A window at rest draws a frame for the request, and one for the event as
 * for any. One that is minimised,
 * covered or otherwise not shown draws none, and is answered when it is
 * shown again (fnl_is_shown()); so is one between two GPUs, by the first
 * frame that is all the new one's. A window destroyed first is not answered.
 *
 * The answer always comes otherwise, with a size of 0 by 0 where the frame
 * cannot be read back: a surface that lets nothing copy from its images, or
 * no memory for it. Requests made before one is answered share the answer
 * and its one event, which is delivered after FNL_EVENT_LOST where the
 * queue overflowed, as the clipboard's is.
 *
 * fnl_screenshot_take() returns the bytes the picture needs, `*w_px * 4 *
 * *h_px`, and its size through the pointers, either of which may be NULL.
 * With `size` bytes at `rgba` enough for it, it copies the picture and the
 * library lets its own go: a second call returns 0, as one with no picture
 * there does. With too few, or a NULL buffer, nothing is copied and the
 * picture stays, until it is taken or the next request's frame replaces it.
 * It is some milliseconds' work at 4K, and best done off the render thread;
 * two threads asking at once get it once. Since 1.3. */
FNL_API void fnl_screenshot_request(FnlApp *app); /* [any] */
FNL_API size_t fnl_screenshot_take(FnlApp *app, void *rgba, size_t size,
								   int *w_px, int *h_px); /* [any] */

/* ---- the MCP port ---------------------------------------------------------
 *
 * A Model Context Protocol server inside the program, one per window on a
 * local socket, so that an agent drives the window from inside the process:
 * its state, the events the program polled, keys, text, the pointer, and
 * the frame as the GPU drew it. FNL_MCP or FnlInitDesc::mcp_socket opens
 * it; README *Driving it from an agent* has how to connect. A library built
 * with -DFNL_DEV_TOOLS=OFF has none to open.
 *
 * The library's tools reach what the library knows. What only the program
 * knows -- a game's state, a level to load, a frame of its own to show --
 * it adds as tools of its own, which the port lists after the library's
 * and calls like them. A tool has a name of letters, digits, '_' and '-'
 * (31 bytes at most, and no name the library's tools have), a description
 * for the agent, and its arguments' JSON Schema, a JSON object (NULL is
 * {"type":"object"}, which takes any arguments). The strings are copied.
 *
 * The handler runs on the port's thread, one call at a time, with no lock
 * of the library's held: what it reads of the program's own it reads under
 * the program's lock, and of the library's it may call any [any] function,
 * and no [main] one. `args` is the call's arguments object as JSON text,
 * NUL-terminated and valid until the handler returns. It answers with
 * fnl_mcp_reply_text() and fnl_mcp_reply_image(), as many as it likes, in
 * the order the agent sees them, on the `reply` it was handed and on no
 * other, before it returns; and it returns false for a call that failed,
 * which the agent is told is one. A handler that blocks holds up the port
 * and nothing else -- the window keeps drawing and pumping -- until the
 * window is destroyed, which waits for it to return.
 *
 * fnl_mcp_add_tool() returns false where the window has no port, where the
 * name or the schema is not one it takes or the name is already a tool's,
 * where the window has 32 of the program's tools, and where memory runs
 * out. Tools are a window's, as its port is; they go with the window.
 * fnl_mcp_socket() is the socket's path, as the log says it --
 * `tcp:127.0.0.1:<port>` for a TCP port, which fenestal-mcp takes as it
 * is -- and NULL where the window has no port: the string is the window's
 * until it is destroyed. */
typedef struct FnlMcpReply FnlMcpReply;
typedef bool (*FnlMcpToolFn)(void *user, FnlApp *app, const char *args,
							 FnlMcpReply *reply);

/* Adds a tool of the program's to the window's port, `fn` called with
 * `user` when an agent calls it. False, and nothing added, on the terms
 * above. Since 1.1. */
FNL_API bool fnl_mcp_add_tool(FnlApp *app, const char *name,
							  const char *description,
							  const char *input_schema, FnlMcpToolFn fn,
							  void *user); /* [any] */

/* The socket the window's port listens on -- a path, or
 * `tcp:127.0.0.1:<port>` -- NULL for none. Since 1.1. */
FNL_API const char *fnl_mcp_socket(const FnlApp *app); /* [any] */

/* A text item, UTF-8, at the end of the reply; NULL is an empty one. From
 * the handler, on the reply it was handed. Since 1.1. */
FNL_API void fnl_mcp_reply_text(FnlMcpReply *reply,
								const char *utf8); /* [any] */

/* An image item at the end of the reply: a PNG of `width` x `height`
 * pixels of RGBA8, rows `pitch` bytes apart, the alpha dropped. False, and
 * nothing added, where either side is under 1 or over 8192, `pitch` is
 * short of a row, or memory runs out. From the handler, on the reply it
 * was handed. Since 1.1. */
FNL_API bool fnl_mcp_reply_image(FnlMcpReply *reply, const void *rgba,
								 int width, int height,
								 size_t pitch); /* [any] */

/* A handler's own arguments, read from its `args` (or from any JSON
 * object's text): the value of `key` at the object's top level, as a
 * number, a boolean, or a string decoded into `out`, NUL-terminated, in
 * `cap` bytes. False, `out` left as it was, where the key is absent, its
 * value is of another type, a number is not finite, a string carries a NUL
 * or does not fit, or a pointer is NULL; so an optional argument is a
 * default in `out` and a call whose answer is ignored. With no parser of
 * the program's own. Since 1.2. */
FNL_API bool fnl_mcp_arg_number(const char *args, const char *key,
								double *out); /* [any] */
FNL_API bool fnl_mcp_arg_bool(const char *args, const char *key,
							  bool *out); /* [any] */
FNL_API bool fnl_mcp_arg_string(const char *args, const char *key, char *out,
								size_t cap); /* [any] */

/* ---- the pixel scene ------------------------------------------------------
 *
 * A program that makes its picture on the CPU -- an emulator's frame, a
 * software renderer's, a game drawn into a byte a pixel -- hands it over
 * and the library draws it as the scene, on every renderer, with no
 * shader, pipeline or interop header of the program's. FnlInitDesc::
 * pixel_scene (FnlWindowDesc's for a later window) makes a window's scene
 * the pixels, and on_record_window and on_overlay draw over the picture as
 * over any scene. on_record is optional there and runs first, before the
 * picture is taken: a picture handed over from it is the one that frame
 * draws, where one handed over from the other two is drawn by the frame
 * after. Anything it records is drawn over -- and one that records reads
 * FnlFrame::target: on a software device it is FNL_TARGET_TRANSFER, with no
 * pass begun.
 *
 * The picture is placed in the scene by the fit, filtered by the filter,
 * and black around it:
 *
 *   FNL_PIXELS_FIT_ASPECT   the largest rectangle of the picture's shape
 *                           that fits, centred. The default.
 *   FNL_PIXELS_FIT_INTEGER  the picture's rows each shown a whole number
 *                           of times, as many as fit -- each column too,
 *                           where its pixels are square -- centred; where
 *                           even one time does not fit, as ASPECT.
 *   FNL_PIXELS_FIT_STRETCH  the whole scene, whatever its shape.
 *
 *   FNL_PIXELS_SHARP    each pixel of the scene the mean, in linear light,
 *                       of the picture's pixels it covers: at a whole scale
 *                       exactly the nearest, and otherwise blended along the
 *                       picture's pixel edges alone. The default.
 *   FNL_PIXELS_NEAREST  the picture's pixel under each scene pixel's centre.
 *   FNL_PIXELS_LINEAR   bilinear, in linear light.
 *
 * The shape is the picture's width over its height as it is meant to be
 * seen -- 4/3 for a 320x200 picture made for a 4:3 monitor -- or 0 for
 * square pixels, its own width over its height. fnl_pixel_aspect() is
 * taken into account with it, so the shape is right on a KMS mode the
 * monitor stretches.
 *
 * Each picture is copied when it is handed over, from any thread, and the
 * window draws the newest each frame: a program that makes pictures faster
 * than the window shows them loses the ones in between, and one that makes
 * none keeps the last on screen. A picture handed over asks for a frame, as
 * fnl_invalidate() does -- but for one handed over from the window's own
 * on_record, which the frame being recorded draws: a program that animates
 * from there asks for the next frame itself.
 *
 * Where Vulkan draws on a software device (lavapipe), the picture is made
 * on the CPU and copied into the window (FnlInitDesc::scene_transfer), and
 * of each frame only the rows whose picture rows changed are made again --
 * and copied, where the window's image keeps what was copied before (KMS's
 * copy path); elsewhere the whole picture is. Since 1.2. */
typedef enum {
	/* A byte a pixel, an index into the palette. */
	FNL_PIXELS_INDEXED8 = 0,
	/* Four bytes a pixel, R, G, B and A in that order, sRGB-encoded as a
	 * colour picker gives them; A is not read. */
	FNL_PIXELS_RGBA8 = 1,
	FNL_PIXELS_FORMAT_COUNT /* a count; grows if a format is added */
} FnlPictureFormat;

typedef enum {
	FNL_PIXELS_SHARP   = 0,
	FNL_PIXELS_NEAREST = 1,
	FNL_PIXELS_LINEAR  = 2,
	FNL_PIXELS_FILTER_COUNT /* a count; grows if a filter is added */
} FnlPictureFilter;

typedef enum {
	FNL_PIXELS_FIT_ASPECT  = 0,
	FNL_PIXELS_FIT_INTEGER = 1,
	FNL_PIXELS_FIT_STRETCH = 2,
	FNL_PIXELS_FIT_COUNT /* a count; grows if a fit is added */
} FnlPictureFit;

/* The largest picture, on either side. */
#define FNL_PIXELS_MAX 4096

/* One picture, read during fnl_pixels_present() and not kept. */
typedef struct {
	size_t size; /* sizeof(FnlPicture) */
	/* `height` rows of `width` pixels, each row `pitch` bytes after the one
	 * before; a pitch of 0 is the row's own length. */
	const void *pixels;
	int width, height;
	size_t pitch;
	FnlPictureFormat format;
	/* FNL_PIXELS_INDEXED8's 256 colours, as FnlColor is authored (sRGB,
	 * alpha not read). NULL keeps the palette last given, black before
	 * one is; unread for FNL_PIXELS_RGBA8. Each entry is taken in float, so
	 * a palette made in linear light and encoded again keeps its
	 * precision. */
	const FnlColor *palette;
} FnlPicture;

/* Hands the window its next picture. False, and nothing taken, where the
 * window has no pixel scene, `pixels` is NULL, a side is under 1 or over
 * FNL_PIXELS_MAX, the format is not one of the above, `pitch` is short of a
 * row or the span overflows size_t, `size` is not a size FnlPicture has
 * had, or memory runs out. */
FNL_API bool fnl_pixels_present(FnlApp *app,
								const FnlPicture *picture); /* [any] */

/* How the picture is filtered, and how it is placed: see above. A value
 * out of range, or a shape below 0, a million or more or not a number,
 * does nothing. From the next frame. */
FNL_API void fnl_pixels_set_filter(FnlApp *app,
								   FnlPictureFilter filter); /* [any] */
FNL_API void fnl_pixels_set_fit(FnlApp *app, FnlPictureFit fit,
								float shape); /* [any] */

/* Where a point of the window -- an FNL_EVENT_MOTION's or a button's x and
 * y -- falls in the picture as last drawn, in the picture's own pixels,
 * fractions included: (0.5, 0.5) is the middle of its first pixel. True
 * where the point is inside the picture. False, writing nothing, before a
 * picture has been drawn; otherwise the position is written either way, so
 * a drag carried outside still has one. */
FNL_API bool fnl_pixels_at(const FnlApp *app, double x_pt, double y_pt,
						   double *px, double *py); /* [any] */

/* ---- audio ----------------------------------------------------------------
 *
 * One output stream: interleaved samples at a rate, pulled from the
 * program by a callback on the system's audio thread, raised as the system
 * raises such threads -- PipeWire's real-time data thread on Linux and
 * FreeBSD, a thread of the library's registered with the Multimedia Class
 * Scheduler as "Pro Audio" under WASAPI, Core Audio's own I/O thread on
 * macOS. Each takes the format it is given and converts it for the device
 * in the system's mixer, so the stream is opened at the rate the program
 * makes and never fails for want of the device's.
 *
 * A stream is not a window's: it needs no FnlApp and no fnl_init(), and a
 * program may open several. Every runtime is opened at run time as the
 * window's are -- libpipewire-0.3, ole32 and avrt, AudioToolbox -- so a
 * machine without one runs the program, on the null stream: a clock of the
 * library's that asks for a period -- the one asked for, 1 ms at least,
 * else 10 ms -- as a device would, and drops what it is given. A program
 * whose time follows its audio keeps running on it as with a device.
 *
 * A stream plays on the system's default output, and moves with it as the
 * user changes it, unless FnlAudioDesc::device names one of
 * fnl_audio_devices()'s; fnl_audio_device() says which it plays on, and
 * how many times it has moved.
 *
 * The callback fills `frames` frames of the stream's channels into `out`,
 * in the stream's sample format, and must not block: no lock another
 * thread holds for long, no allocation, no file. It fills every one: `out`
 * holds whatever was left in it, and silence is written as zeroes. How many
 * they are is the system's to say, call by call, and FnlAudioInfo::period is
 * no bound on it. `out` is NULL on the null
 * stream, whose frames nobody hears: they are passed over and not made. So
 * it is on any system while the stream has no device to play on -- PipeWire
 * or Core Audio with no output left at all, WASAPI between a device gone
 * and the next -- and the system calls nothing: the library then calls
 * from a thread of its own at the same pace, so the stream's clock goes
 * on, until the system calls again. A sound service that ends altogether
 * -- PipeWire restarted -- is connected to again, a try a second, the
 * clock running meanwhile, and the stream plays on where it comes back.
 * A callback that writes tests `out` first, on every system. Two calls
 * never overlap. `skipped` is how many frames the device played since the
 * call before without a call having filled them -- a cycle the system woke
 * too late for -- where the system says so, else 0: a program that keeps
 * its own clock by the frames it made adds them. It runs from
 * fnl_audio_open() on until fnl_audio_close() returns, which waits for a
 * call under way; never close the stream from inside it. Since 1.2. */
typedef struct FnlAudio FnlAudio;

typedef enum {
	/* The system's own: WASAPI on Windows, Core Audio on macOS, PipeWire
	 * on Linux and FreeBSD. */
	FNL_AUDIO_AUTO      = 0,
	FNL_AUDIO_PIPEWIRE  = 1,
	FNL_AUDIO_WASAPI    = 2,
	FNL_AUDIO_COREAUDIO = 3,
	/* No device: the clock described above. */
	FNL_AUDIO_NULL = 4,
	FNL_AUDIO_BACKEND_COUNT /* a count; grows if a backend is added */
} FnlAudioBackend;

typedef enum {
	FNL_AUDIO_S16 = 0, /* int16_t */
	/* float, -1 to 1. A sound's samples are held to -8 and 8, and one that
	 * is not a number, or infinite, is silence, there and in a stream. */
	FNL_AUDIO_F32 = 1,
	FNL_AUDIO_SAMPLE_COUNT /* a count; grows if a format is added */
} FnlAudioSample;

typedef void (*FnlAudioFillFn)(void *user, void *out, uint32_t frames,
							   uint32_t skipped);

typedef struct {
	size_t size;             /* sizeof(FnlAudioDesc) */
	uint32_t header_version; /* pass FNL_VERSION */
	/* FNL_AUDIO_AUTO, or one by name: one this system does not have is
	 * as one that cannot open, the null stream in its place, or no stream
	 * where no_fallback. */
	FnlAudioBackend backend;
	FnlAudioSample sample;
	/* Frames a second, 8000 to 192000; 0 is 48000. */
	uint32_t rate;
	/* 1, 2, 4, 6 or 8, interleaved in this order; 0 is 2.
	 *   1  mono, played on both of a stereo device
	 *   2  stereo: FL FR
	 *   4  quad: FL FR BL BR
	 *   6  5.1: FL FR FC LFE SL SR
	 *   8  7.1: FL FR FC LFE BL BR SL SR
	 * -- front, centre, low-frequency, back and side, left and right. The
	 * system's mixer fits the layout to the device's speakers, folding
	 * surround down to stereo on a stereo one. */
	uint32_t channels;
	/* The frames a call is asked for, as a wish: 0 is the system's own
	 * period, and FnlAudioInfo says what was opened. Shorter is less
	 * latency and more wakes; below about 10 ms WASAPI has it only where
	 * the driver offers short periods and `rate` is the mixer's own. The
	 * stream queues no more than two periods ahead of the device. */
	uint32_t period;
	FnlAudioFillFn fill;
	void *user;
	/* The stream's name in the system's mixer, UTF-8 and copied; NULL or
	 * empty is "Fenestal". */
	const char *name;
	/* A backend that cannot be opened, or a `device` that is not there,
	 * fails fnl_audio_open() with FNL_ERR_UNSUPPORTED, rather than opening
	 * the null stream or the default device in its place with a line
	 * through the log sink. */
	bool no_fallback;
	/* The stream's voices (*audio voices* below), 0 to
	 * FNL_AUDIO_VOICES_MAX: each mixed over what `fill` made, or over
	 * silence where `fill` is NULL, which a stream with voices may leave
	 * it. 0 is none, and `fill` then is needed. */
	uint32_t voices;
	/* How many of them are heard at once, at most: the rest play on
	 * unheard, as virtual voices (*audio voices*). 0 is all of them. */
	uint32_t mixed;
	/* The stream's buses, 1 to FNL_AUDIO_BUSES_MAX: the master, 0, and the
	 * groups that feed it. 0 is 1. */
	uint32_t buses;
	/* The first `reserved` voices are the program's to name: a play on
	 * FNL_AUDIO_VOICE_ANY never takes one, so voices kept for the music or a
	 * narration sit beside a pool the library hands out. 0 to `voices`;
	 * 0 reserves none. Since 1.2. */
	uint32_t reserved;
	/* A stream with voices holds what it plays -- `fill`'s and the voices'
	 * together -- under full scale: a limiter turns the whole down at once
	 * where a frame would pass it and lets it back up over a tenth of a
	 * second, where the device would clip it. True leaves it as mixed.
	 * Since 1.2. */
	bool no_limiter;
	/* The stream's rooms (*audio voices* below), each a reverb, 1 to
	 * FNL_AUDIO_ROOMS_MAX; 0 is 1. Since 1.2. */
	uint32_t rooms;
	/* The device to play on, by its FnlAudioDevice::id, UTF-8 and copied;
	 * NULL or empty is the system's default, followed as it changes. One
	 * that is not there plays on the default, with a line through the log
	 * sink, or fails the open where no_fallback is set -- and on WASAPI so
	 * does one there that will not open, another program holding it
	 * exclusively, until the default moves. Since 1.2. */
	const char *device;
} FnlAudioDesc;

/* What a stream was opened with. */
typedef struct {
	FnlAudioBackend backend; /* never AUTO: the one that opened */
	FnlAudioSample sample;
	uint32_t rate;
	uint32_t channels;
	/* The frames a call is asked for, as opened: what the system was asked
	 * for, and no bound. A call's own `frames` may be fewer or more --
	 * WASAPI's first asks for two periods or more, PipeWire's graph runs at
	 * the quantum its clients agree on or any one of them forces, and Core
	 * Audio has a slice of its own -- so a buffer of the program's is gone
	 * over in pieces and never sized by this alone. */
	uint32_t period;
} FnlAudioInfo;

/* Opens a stream and starts it: `fill` is called from before this returns.
 * FNL_ERR_INVALID_ARGUMENT for a descriptor out of range, or with neither
 * `fill` nor voices, FNL_ERR_UNSUPPORTED where no_fallback is set and the
 * device would not open, FNL_ERR_VERSION_MISMATCH for a descriptor or a
 * header newer than the library, FNL_ERR_OUT_OF_MEMORY and FNL_ERR_SYSTEM
 * for the rest. */
FNL_API FnlResult fnl_audio_open(const FnlAudioDesc *desc,
								 FnlAudio **out); /* [any] */
/* Stops the stream, waiting for a call under way, and frees it. NULL does
 * nothing. Never from the stream's own callback. A stream that is playing
 * is faded to silence over a period (5 ms at the least) first, and closed
 * once that fade has had the device's latency to be heard -- a few tens of
 * milliseconds, a fifth of a second at most past two periods, where the
 * device stops answering -- so the close does not click; a paused one
 * whose own fade is done, or the null backend's, closes at once. Closed
 * while it looks for a sound service that went away, it may first wait out
 * the attempt under way, a few seconds at most. A capture still running is
 * dropped, no file written: stop it first. */
FNL_API void fnl_audio_close(FnlAudio *audio); /* [any] */
/* False, writing nothing, for NULL. */
FNL_API bool fnl_audio_info(const FnlAudio *audio,
							FnlAudioInfo *out); /* [any] */
/* How long a frame takes from the call that filled it to being heard, in
 * nanoseconds, as the system last reported it: the time between a picture
 * shown and the sound that goes with it, to schedule one against the other.
 * 0 for NULL. */
FNL_API uint64_t fnl_audio_latency_ns(const FnlAudio *audio); /* [any] */
/* Paused, the stream is faded to silence over its next period -- 5 ms at
 * the least, as fnl_audio_close() fades -- and from then the callback is
 * not called, the voices stand still and silence is played; the frames
 * still count. Unpaused, it fades in again the same way. The null stream,
 * which nobody hears, pauses and unpauses at once. */
FNL_API void fnl_audio_set_paused(FnlAudio *audio, bool paused); /* [any] */
/* The stream's volume: a factor, 0 to 1, on everything it plays -- what
 * `fill` made and the voices together, after the limiter -- where a bus's
 * gain (fnl_audio_set_bus()) reaches the voices alone. 1, the default,
 * leaves the stream as made. A new gain is reached at the pace a pause
 * fades, a whole swing from 0 to 1 over a period and 5 ms at the least, so
 * a volume key does not click; the null stream, which nobody hears, takes
 * it at once. False, changing
 * nothing, for NULL or a gain out of range (not a number among them). The
 * program's own volume, not the system's mixer's, which the person sets
 * apart from it. Since 1.2. */
FNL_API bool fnl_audio_set_gain(FnlAudio *audio, float gain); /* [any] */
/* The gain last set, 1 before any; 0 for NULL. Since 1.2. */
FNL_API float fnl_audio_gain(const FnlAudio *audio); /* [any] */
/* The frames the stream has played since it opened, skipped and paused ones
 * included: the stream's own clock, at its rate. */
FNL_API uint64_t fnl_audio_frames(const FnlAudio *audio); /* [any] */
/* Keep the stream's mixed output -- everything it plays, after the limiter
 * and its gain -- in memory from now until fnl_audio_capture_stop(), which
 * writes it as a 32-bit float WAV at `wav_path` (UTF-8) and returns the
 * frames kept, or -1 where none was running or the file could not be
 * written. Every frame the stream counts is kept, as silence where nothing
 * was made -- skipped frames, a device gone, the null stream -- up to the
 * 4 GiB a WAV holds, three hours of stereo; a second of it at a time is
 * allocated on the stream's thread. The first frame kept is
 * fnl_audio_capture_first_frame() on the stream's clock. A stream already
 * capturing is refused. Since 1.3. */
FNL_API bool fnl_audio_capture_start(FnlAudio *audio, const char *wav_path); /* [any] */
FNL_API int64_t fnl_audio_capture_stop(FnlAudio *audio); /* [any] */
/* The stream frame the capture's first sample is, 0 where none. Since 1.3. */
FNL_API uint64_t fnl_audio_capture_first_frame(const FnlAudio *audio); /* [any] */

/* The bytes of FnlAudioDevice's text, its terminating 0 included. */
#define FNL_AUDIO_DEVICE_TEXT 256

/* An output device, as fnl_audio_devices() and fnl_audio_device() give it.
 * Since 1.2. */
typedef struct {
	size_t size; /* sizeof(FnlAudioDevice): the caller sets it */
	/* What FnlAudioDesc::device names it by, UTF-8, the backend's own and
	 * kept across runs: PipeWire's node name, WASAPI's endpoint id, Core
	 * Audio's device UID. Empty where the device is not known. */
	char id[FNL_AUDIO_DEVICE_TEXT];
	/* Its name for a person, UTF-8: what the system's sound settings show,
	 * with a question mark for each byte that is no text -- a control
	 * character, or no UTF-8. Either is cut on a character's boundary where
	 * it is longer. */
	char name[FNL_AUDIO_DEVICE_TEXT];
	/* The system's default output, as it is now. */
	bool is_default;
	/* Its own channels and frames a second where the system says, else
	 * 0: what the system's mixer converts a stream to. */
	uint32_t channels;
	uint32_t rate;
} FnlAudioDevice;

/* The output devices `backend` has -- FNL_AUDIO_AUTO for the system's own
 * -- into `out`, at most `count`, the default first: each
 * `out[0].size` bytes after the last, so an array of the program's own
 * header's FnlAudioDevice, its `size` set in the first; each entry written
 * keeps that `size`, a field this library lacks left 0. How many there
 * are, which may be more than `count`; 0 where it has none, cannot say, or
 * is not this system's, and for the null backend. `out` may be NULL where
 * `count` is 0, to count them. It asks the system each time: a few
 * milliseconds, for a settings screen, not for a frame. */
FNL_API uint32_t fnl_audio_devices(FnlAudioBackend backend,
								   FnlAudioDevice *out,
								   uint32_t count); /* [any] */
/* The device the stream plays on now, into `out`, which may be NULL; empty
 * where the backend cannot say, and on the null stream. Returns how many
 * times the stream has moved to another device since it opened -- the
 * default changed, which a stream not named a device follows, or its
 * device gone and the default taken -- which a program reads now and again
 * to hear of a move. 0, writing nothing, for NULL. On PipeWire it is the
 * device named while that is there, else the default: a stream the session
 * manager or the person moved to another output reads as on the default. */
FNL_API uint32_t fnl_audio_device(FnlAudio *audio,
								  FnlAudioDevice *out); /* [any] */

/* ---- audio voices ---------------------------------------------------------
 *
 * Up to FNL_AUDIO_VOICES_MAX sounds at once on one stream, each on a voice
 * of its own, placed in space around a listener or panned, filtered, sent
 * to a room's reverb and gathered into buses, and mixed by the library on
 * the stream's own thread -- over what `fill` made, where the stream has
 * one -- so a game's sound needs no mixer of its own and no call of its own
 * on the audio thread.
 *
 * A sound is samples the library copies once (fnl_audio_sound_create()),
 * at a rate of its own and kept in its own format -- 16-bit samples in
 * half a float's room -- which each voice plays at the stream's rate,
 * resampled; one sound may play on any number of voices and streams at
 * once, or on no more than its `max_voices` of a stream's. A streamed
 * sound is a queue instead, which the program keeps fed
 * (fnl_audio_sound_write()) -- music, speech, a decoder's output -- and
 * which plays on one voice at a time. Releasing a sound is safe at any
 * time: a voice still playing it keeps it until it stops.
 *
 * A voice is told what to play and how from any thread -- fnl_audio_play()
 * starts a sound from its first frame, fnl_audio_voice_set() changes how
 * it plays and keeps its place, fnl_audio_voice_seek() moves its place --
 * and the stream's thread takes the latest at the start of its next
 * period, never waiting for the thread that told it: what two calls say
 * between periods is one change, the later. Gains and place glide over the
 * period that takes them, so a source moved every frame moves without a
 * click, or over the seconds a change asks for (`glide`, `fade_in`). A
 * voice stopped fades out over that period, or over the seconds
 * fnl_audio_voice_fade_out() is given. A looping voice may loop a part of
 * its sound (`loop_start`, `loop_end`), after an intro.
 *
 * A voice is named by its number, 0 to the stream's voices less one, which
 * names whatever it plays; or by the handle fnl_audio_play() writes to
 * `voice_out` -- the number, FNL_AUDIO_VOICE_INDEX(), with the play's
 * generation above it -- which names that play alone. Once the voice has
 * gone on to another play, or been stopped, the play's handle names
 * nothing, and a call given it does what it does for a voice out of range:
 * so a handle kept for a sound that FNL_AUDIO_VOICE_ANY has since given
 * its voice to never moves or stops the sound that took it. A voice's
 * generations come round again after about a million plays on it.
 *
 * Virtual voices. A stream may have more voices than it mixes (`mixed`):
 * each period the voices playing that can be heard at all are ranked by
 * priority, then by how loud they would be heard -- a voice heard in the
 * period before counted 2 dB louder, so two sources of about the same level
 * do not change places each period, fading in and out -- and the first
 * `mixed` are mixed; the
 * rest move on through their sounds unheard, a distance and a counter,
 * and are heard again from where they have got to once they rank high
 * enough. A voice playing nothing costs nothing in a period, so a stream
 * may keep thousands for its world's sources and mix the few dozen that
 * matter. A voice too quiet to hear is never mixed. A voice that leaves
 * the mix fades out over a period, and one that joins it fades in.
 * fnl_audio_play() on FNL_AUDIO_VOICE_ANY with every voice busy takes the
 * one of lowest priority, the quietest among equals, where that priority
 * is no higher than the new play's.
 *
 * Buses. Each voice plays into a bus (FnlAudioVoiceParams::bus); each bus
 * but the master, 0, plays into one numbered below it, with a gain of its
 * own and a mute -- music, effects, speech, the interface -- and may be
 * ducked: turned down while another bus is heard above a level, as music
 * under speech, and may send every voice on it to a room
 * (fnl_audio_set_bus()).
 *
 * Space is right-handed, the listener's by default looking down -z with +y
 * up, in units of the program's: the distances below, the speed of sound
 * and the head's radius are in the same. A positional voice is heard by
 * its direction, by its distance through the model asked for, by the way
 * it faces where it has a cone, and, where the listener asks for Doppler,
 * at a pitch raised or lowered by how fast it and the listener close or
 * part. On a stereo stream it is heard left and right at equal power --
 * straight ahead 0.71 in each channel, to one side 1 in that one -- or,
 * where the listener asks for `hrtf`, through a model of a head for
 * headphones: the far ear later and duller, a source behind duller than
 * one ahead. On a quad, 5.1 or 7.1 stream it is panned between the two
 * speakers either side of it, at equal power; the LFE channel has only
 * what a voice sends it (`lfe`). A source with `spread` is heard wider,
 * towards every side. On a mono stream each voice is heard at the power
 * its pan would give it, by distance alone. A two-channel sound placed in
 * space is heard as its two channels' mean.
 *
 * Effects. Each voice has a low-pass filter (`lowpass`) for a source behind
 * a wall or under water, and one that closes with distance
 * (`air_absorption`), both on all of it; a gain and a low-pass on its
 * direct sound alone (`direct_gain`, `direct_lowpass`), for something
 * between it and the listener in one room; and a send (`reverb`) to one of
 * the stream's rooms (`room`), each a reverb whose return is mixed into the
 * master bus (fnl_audio_set_room()).
 *
 * The voices hold their place while the stream is paused, and move on
 * through the frames of a null stream, which nobody hears, and through
 * `skipped` ones, so a sound ends when it would have been heard to. Since
 * 1.2. */

/* The most voices a stream has: 2^12, the bits of a handle's number. */
#define FNL_AUDIO_VOICES_MAX 4096

/* fnl_audio_play()'s voice: the first that is playing nothing -- a silent
 * one before one still fading out -- else one taken from a play of
 * priority no higher. Never a handle. */
#define FNL_AUDIO_VOICE_ANY 0xffffffffu

/* A voice's number from its number or a play's handle. */
#define FNL_AUDIO_VOICE_INDEX(voice) ((uint32_t)(voice) & 0xfffu)

/* The most buses a stream has, the master included. */
#define FNL_AUDIO_BUSES_MAX 16

/* FnlAudioBusParams::duck_by: none. */
#define FNL_AUDIO_BUS_NONE 0xffffffffu

/* The most rooms a stream has: FnlAudioDesc::rooms. */
#define FNL_AUDIO_ROOMS_MAX 4

typedef struct FnlAudioSound FnlAudioSound;

/* A point or a direction in the voices' space. */
typedef struct {
	float x, y, z;
} FnlVec3;

typedef struct {
	size_t size;             /* sizeof(FnlAudioSoundDesc) */
	uint32_t header_version; /* pass FNL_VERSION */
	/* The samples' format: `data`'s, or what fnl_audio_sound_write() is
	 * given for a streamed sound. */
	FnlAudioSample sample;
	/* Frames a second, 8000 to 192000; 0 is 48000. */
	uint32_t rate;
	/* 1 or 2, interleaved; 0 is 1. */
	uint32_t channels;
	/* `frames` frames, 1 to 2^30, copied before fnl_audio_sound_create()
	 * returns. NULL for a streamed sound. */
	const void *data;
	uint32_t frames;
	/* A queue the program fills, `frames` frames long, rather than samples
	 * given now: fnl_audio_sound_write(). */
	bool stream;
	/* The most voices of one stream that play it at once by
	 * FNL_AUDIO_VOICE_ANY: a play past that takes the voice of its own
	 * quietest play of priority no higher, or fails where there is none --
	 * eight footsteps, not eighty. A voice named by number is the
	 * program's and is not counted against it. 0 is no limit. Since 1.2. */
	uint32_t max_voices;
} FnlAudioSoundDesc;

/* A sound, holding one reference the program releases.
 * FNL_ERR_INVALID_ARGUMENT for a descriptor out of range or without frames,
 * FNL_ERR_VERSION_MISMATCH for one of a newer header than the library
 * takes, FNL_ERR_OUT_OF_MEMORY where there is no room for the copy. */
FNL_API FnlResult fnl_audio_sound_create(const FnlAudioSoundDesc *desc,
										 FnlAudioSound **out); /* [any] */
/* The program's reference given up: the sound is freed once no voice holds
 * it, which a voice that played it to its end or was stopped gives up at the
 * stream's next fnl_audio_play() that it takes, at the next call that
 * names that voice, or as the stream closes. NULL does nothing. */
FNL_API void fnl_audio_sound_release(FnlAudioSound *sound); /* [any] */

/* Up to `frames` frames of a streamed sound's, in its format and channels,
 * queued behind those before: how many were taken, fewer where the queue
 * is full -- the rest are the program's to give again once it has played
 * some (fnl_audio_sound_queued()). 0 for a sound not streamed, or ended.
 * One thread at a time; any thread. */
FNL_API uint32_t fnl_audio_sound_write(FnlAudioSound *sound, const void *data,
									   uint32_t frames); /* [any] */
/* The frames written to a streamed sound and not yet played: how far ahead
 * the program is. A voice that finds the queue empty plays silence and
 * waits for more, still playing. 0 for a sound not streamed. */
FNL_API uint32_t fnl_audio_sound_queued(const FnlAudioSound *sound); /* [any] */
/* No more frames will come: the voice playing a streamed sound ends once it
 * has played what is queued. Nothing for a sound not streamed. */
FNL_API void fnl_audio_sound_end(FnlAudioSound *sound); /* [any] */

/* How a positional voice's gain falls with its distance d from the
 * listener, d held between ref_distance and max_distance -- OpenAL's
 * clamped models, the gain 1 at ref_distance:
 *   INVERSE      ref / (ref + rolloff (d - ref))
 *   LINEAR       1 - rolloff (d - ref) / (max - ref), not below 0; 1 where
 *                max_distance is 0, which has no max to fall to
 *   EXPONENTIAL  (d / ref) ^ -rolloff
 *   NONE         1 */
typedef enum {
	FNL_AUDIO_DISTANCE_INVERSE     = 0,
	FNL_AUDIO_DISTANCE_LINEAR      = 1,
	FNL_AUDIO_DISTANCE_EXPONENTIAL = 2,
	FNL_AUDIO_DISTANCE_NONE        = 3,
	FNL_AUDIO_DISTANCE_COUNT /* a count; grows if a model is added */
} FnlAudioDistance;

/* How a voice plays. fnl_audio_voice_defaults() fills it: gain and pitch 1,
 * centred, not positional, INVERSE from 1 with rolloff 1 and no maximum,
 * priority 0 on the master bus, no filter, no reverb, no LFE, not looped
 * (a loop asked for is the whole sound), no glide, no fade, no cone (both
 * 360), no spread, the direct sound at 1 and unfiltered, room 0. */
typedef struct {
	size_t size; /* sizeof(FnlAudioVoiceParams) */
	/* A factor on the samples, 0 or more: 1 is as made. */
	float gain;
	/* The speed it plays at, above 0 and up to 16: 2 is an octave up and
	 * twice as short. */
	float pitch;
	/* From its loop's end on to its loop's start -- its last frame and its
	 * first unless `loop_start` and `loop_end` say -- until stopped. Not
	 * for a streamed sound, which plays what it is given. */
	bool loop;
	/* Silent until set false again, held where it is: a voice heard fades
	 * out over a period first, and fades in again after. */
	bool paused;
	/* Placed at `position` around the listener, rather than panned. */
	bool positional;
	/* `position` and `velocity` are the listener's own -- +x right, +y up,
	 * -z ahead -- and move with it: a sound of the player's own. */
	bool relative;
	/* Not positional: -1 left to 1 right, 0 centred, as a balance -- the
	 * side away from it turned down, the other kept at 1 -- between the
	 * front two speakers. */
	float pan;
	/* Positional: where it is and how fast it moves, units a second. */
	FnlVec3 position;
	FnlVec3 velocity;
	FnlAudioDistance distance;
	/* Above 0: the distance heard at `gain`, and nearer than which a voice
	 * is louder no more and spreads towards every side. */
	float ref_distance;
	/* At least ref_distance: the distance beyond which it is quieter no
	 * more. 0 is none. */
	float max_distance;
	/* 0 or more: how fast the gain falls past ref_distance. */
	float rolloff;
	/* Which voices are heard when more play than are mixed, and which is
	 * taken for a new play: the higher first. Any value. */
	int32_t priority;
	/* The bus it plays into, below the stream's buses. */
	uint32_t bus;
	/* A low-pass filter's cutoff in Hz, above 0 -- 500 a wall between, 2000
	 * a closed door -- at 12 dB an octave. 0 is none. */
	float lowpass;
	/* Positional: the air's dulling with distance, 0 or more, 0 none. At 1
	 * the cutoff is 20 kHz / (1 + (d / ref_distance - 1) / 10): 10.5 kHz at
	 * ten times ref_distance, 1.8 kHz at a hundred, and never below 200 Hz. */
	float air_absorption;
	/* 0 to 1: how much of it is sent to its room's reverb (`room`), after
	 * its gain, distance and buses. */
	float reverb;
	/* 0 or more: how much of it is sent to the LFE channel of a 5.1 or 7.1
	 * stream, after its gain, distance and direct_gain. */
	float lfe;
	/* A looping voice's loop, in the sound's frames: it plays from where
	 * it starts to loop_end, then from loop_start to loop_end until
	 * stopped -- an intro, then the loop. loop_end 0 is the sound's end,
	 * and one past it is held there; loop_start is below loop_end. Since
	 * 1.2. */
	uint32_t loop_start;
	uint32_t loop_end;
	/* fnl_audio_play()'s, a buffered sound's: the frame it starts from, 0 its
	 * first -- one past its end ends it at once, or is taken round its loop
	 * -- heard from silence, fading in over the period, since a sound cut
	 * into mid-way clicks. fnl_audio_voice_set() leaves it unread. Since
	 * 1.2. */
	uint32_t offset;
	/* 0 or more: the seconds over which a change of `gain` or `pitch` that
	 * this call makes glides, rather than over the stream's next period.
	 * A call that leaves both as they were leaves a glide under way going.
	 * Since 1.2. */
	float glide;
	/* 0 or more, fnl_audio_play()'s: the seconds the play fades in over,
	 * from silence to `gain`. Since 1.2. */
	float fade_in;
	/* Positional: the way it faces, in the space `position` is in, and its
	 * cone about that way, OpenAL's: heard at its gain within cone_inner
	 * degrees across, at cone_outer_gain beyond cone_outer degrees, and
	 * between the two in between. A direction of 0, or both cones 360,
	 * is none: heard alike all round. Cones 0 to 360, the inner no wider
	 * than the outer; cone_outer_gain 0 to 1. Since 1.2. */
	FnlVec3 direction;
	float cone_inner;
	float cone_outer;
	float cone_outer_gain;
	/* Positional, 0 to 1: how wide the source is heard -- 0 a point, 1 all
	 * round the listener -- a crowd, a river, rain. Since 1.2. */
	float spread;
	/* The direct sound's own, the reverb's send left as it is: a factor
	 * on it, 0 or more, and a low-pass filter's cutoff in Hz, 0 none --
	 * for something between the source and the listener in one room, an
	 * obstruction, where `gain` and `lowpass` are an occlusion, on all of
	 * it. Since 1.2. */
	float direct_gain;
	float direct_lowpass;
	/* The room its `reverb` is sent to, below the stream's rooms. Since
	 * 1.2. */
	uint32_t room;
} FnlAudioVoiceParams;

/* Where the voices are heard from. fnl_audio_listener_defaults() fills it:
 * at the origin, still, looking down -z with +y up, gain 1, no Doppler, no
 * head model, a head 0.0875 across from its centre to an ear. */
typedef struct {
	size_t size; /* sizeof(FnlAudioListener) */
	FnlVec3 position;
	FnlVec3 velocity;
	/* Which way it looks, and which way is up: neither need be of length
	 * 1, nor exactly at right angles. Either 0, or the two in line, is the
	 * default for both. */
	FnlVec3 forward;
	FnlVec3 up;
	/* A factor on every voice, 0 or more. */
	float gain;
	/* 0 is none; 1 is the shift sound has at speed_of_sound, more is
	 * stronger. Up to 10. */
	float doppler;
	/* In units a second; 0 is 343.3, a metre's units. */
	float speed_of_sound;
	/* On a stereo stream, heard through a model of a head -- for
	 * headphones -- rather than panned: a spherical head's delay and
	 * shadow at each ear (Brown and Duda's), and a source behind made
	 * duller. Nothing on other layouts. */
	bool hrtf;
	/* The head's radius, in the space's units: 0 is 0.0875, a metre's. */
	float head_radius;
} FnlAudioListener;

/* How a bus plays. fnl_audio_bus_defaults() fills it: into the master,
 * gain 1, not muted, ducked by none, to a quarter in 10 ms and back in
 * 300 ms above a level of 0.05, sending to no room. */
typedef struct {
	size_t size; /* sizeof(FnlAudioBusParams) */
	/* The bus it plays into, numbered below it. The master's is not
	 * read. */
	uint32_t parent;
	/* A factor on all it plays, 0 or more. */
	float gain;
	/* Silent, its voices playing on. */
	bool muted;
	/* The bus whose sound turns this one down while its peak is above
	 * duck_threshold, or FNL_AUDIO_BUS_NONE. */
	uint32_t duck_by;
	/* 0 to 1: the gain while ducked. */
	float duck_gain;
	/* 0 or more: the peak, before duck_by's own gain, that ducks. */
	float duck_threshold;
	/* 0 or more: the seconds to turn down, and to come back. */
	float duck_attack;
	float duck_release;
	/* 0 to 1: how much of each voice playing into this bus -- not a child
	 * bus's -- is sent to `room`'s reverb, besides the voice's own send:
	 * every footstep in a cave to the cave. Since 1.2. */
	float reverb;
	/* The room it sends to, below the stream's rooms. Since 1.2. */
	uint32_t room;
} FnlAudioBusParams;

/* A room's reverb, which a voice sends to by its `reverb` and `room`.
 * fnl_audio_reverb_defaults() fills it: gain 1, a middling room, half
 * damped, full width. */
typedef struct {
	size_t size; /* sizeof(FnlAudioReverb) */
	/* 0 or more: the return's level; 0 turns the reverb off. */
	float gain;
	/* 0 to 1: a small room to a hall, its tail short to long. */
	float room;
	/* 0 to 1: how fast its high frequencies die. */
	float damping;
	/* 0 to 1: mono to fully wide. */
	float width;
} FnlAudioReverb;

/* `out` filled with the defaults above: the start of a voice's parameters,
 * to change what differs. Set `out->size` to sizeof(FnlAudioVoiceParams)
 * first: as much of the struct as that covers is written, and `size` set to
 * what was, as fnl_pad_state() fills, so a later library whose struct has
 * grown writes no further than the caller's. NULL, or a `size` too small to
 * hold itself, does nothing. */
FNL_API void fnl_audio_voice_defaults(FnlAudioVoiceParams *out); /* [any] */
/* As fnl_audio_voice_defaults(), for a listener. */
FNL_API void fnl_audio_listener_defaults(FnlAudioListener *out); /* [any] */
/* As fnl_audio_voice_defaults(), for a bus. */
FNL_API void fnl_audio_bus_defaults(FnlAudioBusParams *out); /* [any] */
/* As fnl_audio_voice_defaults(), for a room's reverb. */
FNL_API void fnl_audio_reverb_defaults(FnlAudioReverb *out); /* [any] */

/* Where the stream's voices are heard from, from its next period. False,
 * changing nothing, for a stream without voices or a listener out of range
 * (a value not finite among them). */
FNL_API bool fnl_audio_set_listener(FnlAudio *audio,
									const FnlAudioListener *listener); /* [any] */
/* How `bus` plays, from the stream's next period. False, changing nothing,
 * for a stream without voices, a bus out of range, or params out of range:
 * a parent not below the bus, a bus ducked by itself, a room the stream
 * has not. */
FNL_API bool fnl_audio_set_bus(FnlAudio *audio, uint32_t bus,
							   const FnlAudioBusParams *params); /* [any] */
/* Room 0's reverb: fnl_audio_set_room() on 0. */
FNL_API bool fnl_audio_set_reverb(FnlAudio *audio,
								  const FnlAudioReverb *reverb); /* [any] */
/* Room `room`'s reverb, from the stream's next period: a hall the voices
 * in it send to, beside a cave others send to, a voice crossing from one
 * to the other sending less to the one and more to the other as it goes,
 * on two voices or by moving its `room` at the door. False, changing
 * nothing, for a stream without voices, a room out of range or a reverb
 * out of range. Since 1.2. */
FNL_API bool fnl_audio_set_room(FnlAudio *audio, uint32_t room,
								const FnlAudioReverb *reverb); /* [any] */

/* Plays `sound` on `voice` from its first frame, cutting what the voice was
 * playing, with `params` -- NULL for fnl_audio_voice_defaults()'. `voice`
 * is a voice's number or a play's handle (*audio voices*), the play it
 * names then cut only while it is the voice's; or FNL_AUDIO_VOICE_ANY
 * (above). The new play's handle is written to `voice_out`, which may be
 * NULL. False, changing nothing, for a voice out of range or a handle
 * that names nothing, no voice to be had -- the sound's `max_voices`
 * among them -- no sound, params out of range, or a streamed sound another
 * voice holds. */
FNL_API bool fnl_audio_play(FnlAudio *audio, uint32_t voice,
							FnlAudioSound *sound,
							const FnlAudioVoiceParams *params,
							uint32_t *voice_out); /* [any] */
/* As fnl_audio_play(), the sound's first frame played at stream frame
 * `frame`, on fnl_audio_frames()'s clock, to the frame: the voice is
 * silent and unheard until then, and playing (fnl_audio_voice_playing())
 * from the call on. Voices given one frame start together, whatever
 * period each call lands in, which is how two layers of one piece stay in
 * step. A frame already past joins the sound where it would be had it
 * started on that frame, less the frames the stream was paused since,
 * fading in, so a second voice started late still lines up with the
 * first; 0 is the stream's first frame like any other. A voice heard
 * before is cut at the call and silent until the frame. A frame from
 * fnl_audio_frames() and a period or two on gives the call time to land.
 * False on fnl_audio_play()'s terms. Since 1.2. */
FNL_API bool fnl_audio_play_at(FnlAudio *audio, uint32_t voice,
							   FnlAudioSound *sound,
							   const FnlAudioVoiceParams *params,
							   uint64_t frame,
							   uint32_t *voice_out); /* [any] */
/* How `voice` plays from the stream's next period, its place in its sound
 * kept: a source moved, a loop let end, a voice paused. False, changing
 * nothing, for a voice out of range or a handle that names nothing, or
 * params NULL or out of range. A voice playing nothing keeps them for
 * nothing: the next fnl_audio_play() brings its own. */
FNL_API bool fnl_audio_voice_set(FnlAudio *audio, uint32_t voice,
								 const FnlAudioVoiceParams *params); /* [any] */
/* fnl_audio_voice_set() for `count` voices at once, under one lock: what a
 * world of moving sources does each frame. `voices[i]` is told `p[i]`, the
 * params each `p[0].size` bytes after the last, as the program's own header
 * lays an array of them out. How many were set: a voice refused, on
 * fnl_audio_voice_set()'s terms, is passed over and the rest are set.
 * Since 1.2. */
FNL_API uint32_t fnl_audio_voices_set(FnlAudio *audio, uint32_t count,
									  const uint32_t *voices,
									  const FnlAudioVoiceParams *p); /* [any] */
/* Moves `voice`'s place in its sound to `frame`, in the sound's own frames,
 * from the stream's next period: a frame past its end ends it, one past a
 * loop's end is taken round the loop. A voice heard fades in from its new
 * place over that period. False for a voice out of range or a handle that
 * names nothing, a voice playing nothing or a streamed sound, or a frame
 * below 0 or not finite. Since 1.2. */
FNL_API bool fnl_audio_voice_seek(FnlAudio *audio, uint32_t voice,
								  double frame); /* [any] */
/* Stops `voice`, fading it over the stream's next period. A voice out of
 * range, a handle that names nothing, or a voice playing nothing, does
 * nothing. */
FNL_API void fnl_audio_voice_stop(FnlAudio *audio, uint32_t voice); /* [any] */
/* Stops `voice` once it has faded to silence over `seconds`, or over the
 * stream's next period where `seconds` is shorter than it, playing on as
 * it fades, moved and changed as any voice, and still playing until it
 * ends; a later fnl_audio_play() on it cuts the fade. What
 * fnl_audio_voice_stop() does nothing for, this does nothing for, and for
 * `seconds` below 0 or not finite. Since 1.2. */
FNL_API void fnl_audio_voice_fade_out(FnlAudio *audio, uint32_t voice,
									  float seconds); /* [any] */
/* Whether `voice` plays a sound, paused, virtual or not, as last told or
 * as the stream last played it: true from fnl_audio_play() until the sound
 * ends or is stopped. False for a voice out of range or a handle that
 * names nothing. */
FNL_API bool fnl_audio_voice_playing(FnlAudio *audio,
									 uint32_t voice); /* [any] */
/* Whether `voice` was mixed in the stream's last period: playing, not
 * paused, and not virtual. False for a voice out of range or a handle
 * that names nothing. */
FNL_API bool fnl_audio_voice_heard(FnlAudio *audio,
								   uint32_t voice); /* [any] */
/* fnl_audio_voice_playing() and fnl_audio_voice_heard() for every voice,
 * under one lock, as bits -- voice i the bit (i % 64) of word i / 64 --
 * into `playing` and `heard`, either of which may be NULL, each `words`
 * long: what a program reads each frame to find the voices that ended
 * since the last, against the words it read then. Voices past `words`
 * are left out, and words past the voices are cleared. How many voices
 * play. Since 1.2. */
FNL_API uint32_t fnl_audio_voices_playing(FnlAudio *audio, uint64_t *playing,
										  uint64_t *heard,
										  uint32_t words); /* [any] */
/* Where `voice` is in its sound as the ear has it now: the sound's frame
 * reaching the listener at this moment, fractional and in the sound's own
 * frames -- its rate, not the stream's -- a looping sound's within its loop,
 * one that does not loop held at its end, a streamed sound's counted from where
 * this play took its queue up, into `frames`. The stream's last period run on
 * by the time since it was mixed, at the voice's pitch, less
 * fnl_audio_latency_ns(): what a picture keeps time with, a beat or a lip, with
 * no clock of the program's own. Where the sound has yet to be heard -- a
 * fnl_audio_play_at() still to come, or the latency still to pass -- it is
 * below the frame it starts from by as much as it has yet to go: negative, for
 * a play from the sound's first. A streamed sound whose queue runs dry stands
 * where it ran out. False, writing nothing, where the voice plays nothing --
 * from the period its sound ends in, though its last frames may still be on
 * their way to the ear -- is paused, or its stream is, or has not had a period
 * since the play. A pause is read here once its fade, a period, is done. Since
 * 1.2. */
FNL_API bool fnl_audio_voice_position(FnlAudio *audio, uint32_t voice,
									  double *frames); /* [any] */

#ifdef __cplusplus
}
#endif

#endif /* FENESTAL_H */
