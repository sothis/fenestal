/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Everything about the X11 backend that no other file may see: its state, and
 * what its files ask of one another. The backend's own files include it, and
 * the X11-to-Vulkan bridge, which reads the connection and the window.
 *
 * xcb and not Xlib, and core xcb only: DESIGN *X11: xcb, not Xlib* has the
 * argument. What that costs is written down in x11_ext.c, where it is paid.
 * libxcb itself is opened at run time, and reached through xcb_dyn.h.
 */

#ifndef FNL_X11_STATE_H
#define FNL_X11_STATE_H

#include "backend/x11/xcb_dyn.h"

#include "backend/clip_linux.h"
#include "backend/keymap.h"
#include "backend/loop.h"

/* An event's type, and the bit above it that says another client sent it
 * rather than the server. */
#define X11_EVENT_SENT 0x80
#define X11_EVENT_TYPE_MASK 0x7f

/* The atoms this backend interns: one list, each row the enum's suffix and
 * the name the server knows it by, expanded into the enum here and into the
 * names table in x11.c. Two lists bound by a count would let a swapped pair
 * compile and intern the wrong atom under a name. The names are not derivable
 * from the suffixes, so both are written.
 *
 * Every request is sent before any reply is collected, so the list costs one
 * round trip rather than one apiece.
 *
 * Only the ones the protocol does not predefine are here. WM_NAME, WM_CLASS,
 * WM_NORMAL_HINTS, WM_HINTS, WM_CLIENT_MACHINE, RESOURCE_MANAGER, STRING,
 * CARDINAL and ATOM all have fixed values in <xcb/xproto.h> and are used from
 * there. */
#define X11_ATOMS(X)                                                           \
	X(WM_PROTOCOLS, "WM_PROTOCOLS")                                            \
	X(WM_DELETE_WINDOW, "WM_DELETE_WINDOW")                                    \
	X(WM_CHANGE_STATE, "WM_CHANGE_STATE")                                      \
	X(NET_WM_PING, "_NET_WM_PING")                                             \
	X(NET_WM_SYNC_REQUEST, "_NET_WM_SYNC_REQUEST")                             \
	X(NET_WM_SYNC_REQUEST_COUNTER, "_NET_WM_SYNC_REQUEST_COUNTER")             \
	X(NET_WM_PID, "_NET_WM_PID")                                               \
	X(NET_WM_NAME, "_NET_WM_NAME")                                             \
	X(NET_WM_ICON, "_NET_WM_ICON")                                             \
	X(UTF8_STRING, "UTF8_STRING")                                              \
	X(NET_WM_STATE, "_NET_WM_STATE")                                           \
	X(NET_ACTIVE_WINDOW, "_NET_ACTIVE_WINDOW")                                 \
	X(NET_STARTUP_ID, "_NET_STARTUP_ID")                                       \
	X(NET_WM_STATE_FULLSCREEN, "_NET_WM_STATE_FULLSCREEN")                     \
	X(NET_WM_STATE_MAXIMIZED_VERT, "_NET_WM_STATE_MAXIMIZED_VERT")             \
	X(NET_WM_STATE_MAXIMIZED_HORZ, "_NET_WM_STATE_MAXIMIZED_HORZ")             \
	X(NET_WM_STATE_HIDDEN, "_NET_WM_STATE_HIDDEN")                             \
	X(NET_WM_STATE_SHADED, "_NET_WM_STATE_SHADED")                             \
	X(NET_WM_MOVERESIZE, "_NET_WM_MOVERESIZE")                                 \
	X(NET_MOVERESIZE_WINDOW, "_NET_MOVERESIZE_WINDOW")                         \
	X(NET_WM_WINDOW_TYPE, "_NET_WM_WINDOW_TYPE")                               \
	X(NET_WM_WINDOW_TYPE_NORMAL, "_NET_WM_WINDOW_TYPE_NORMAL")                 \
	X(MOTIF_WM_HINTS, "_MOTIF_WM_HINTS")                                       \
	X(NET_WORKAREA, "_NET_WORKAREA")                                           \
	X(NET_CURRENT_DESKTOP, "_NET_CURRENT_DESKTOP")                             \
	X(NET_SUPPORTING_WM_CHECK, "_NET_SUPPORTING_WM_CHECK")                     \
	X(CLIPBOARD, "CLIPBOARD")                                                  \
	X(TARGETS, "TARGETS")                                                      \
	X(INCR, "INCR")                                                            \
	X(TEXT_PLAIN_UTF8, "text/plain;charset=utf-8")                             \
	X(FNL_PASTE, "FNL_PASTE")                                                  \
	X(FNL_PASTE2, "FNL_PASTE2")                                                \
	X(FNL_PASTE3, "FNL_PASTE3")                                                \
	X(FNL_PASTE4, "FNL_PASTE4")                                                \
	X(FNL_STAMP, "FNL_STAMP")                                                  \
	X(ABS_PRESSURE, "Abs Pressure")                                            \
	X(ABS_TILT_X, "Abs Tilt X")                                                \
	X(ABS_TILT_Y, "Abs Tilt Y")

enum {
#define X11_ATOM_ENUM(suffix, name) FNL_ATOM_##suffix,
	X11_ATOMS(X11_ATOM_ENUM)
#undef X11_ATOM_ENUM
		FNL_ATOM_COUNT
};

/* Every cursor the window ever shows: the arrow, the eight resize edges and
 * the eight more fnl_set_cursor() offers. */
typedef enum {
	X11_CURSOR_DEFAULT,
	X11_CURSOR_N,
	X11_CURSOR_S,
	X11_CURSOR_W,
	X11_CURSOR_E,
	X11_CURSOR_NW,
	X11_CURSOR_NE,
	X11_CURSOR_SW,
	X11_CURSOR_SE,
	X11_CURSOR_TEXT,
	X11_CURSOR_POINTER,
	X11_CURSOR_CROSSHAIR,
	X11_CURSOR_MOVE,
	X11_CURSOR_EW,
	X11_CURSOR_NS,
	X11_CURSOR_NOT_ALLOWED,
	X11_CURSOR_WAIT,
	X11_CURSOR_COUNT,
	/* Not a cursor: asks for none at all, which is what a captured pointer
	 * wants while the caller draws its own. */
	X11_CURSOR_NONE = -1,
	/* Not a cursor either: what the window wears is not known, so whatever
	 * is asked for next is sent. "None" must not compare equal to it. */
	X11_CURSOR_UNKNOWN = -2,
	/* fnl_set_cursor_image()'s picture, BackendState::image_cursor. */
	X11_CURSOR_IMAGE = -3
} X11Cursor;

/* One RandR monitor. The list is this backend's: the core is told the room
 * the window's leaves and its name, through app_publish_output(), and the
 * names, through app_publish_outputs(). */
typedef struct {
	int x, y, w, h; /* on the root, in pixels                        */
	char name[64];  /* the connector, e.g. HDMI-1                    */
	unsigned int refresh_mhz; /* its CRTC's mode; 0 until read, or unknown  */
	bool primary; /* RandR's primary, where one is set             */
} X11Monitor;

/* ---- XInput 2 (x11_ext.c) ---------------------------------------------------
 *
 * Touch and the pen, the one part of the input this backend reads from an
 * extension; the mouse and the keyboard stay core events (DESIGN *Touch
 * and pen*). */

/* The XI2 event types and flags read here (XI2.h's numbers, which core xcb
 * does not have). */
#define X11_XI_MOTION       6
#define X11_XI_HIERARCHY    11
#define X11_XI_TOUCH_BEGIN  18
#define X11_XI_TOUCH_UPDATE 19
#define X11_XI_TOUCH_END    20
#define X11_XI_PENDING_END  (1u << 16)

/* Pens and touchpads remembered, at most; the contacts down at once, over
 * every window; the devices one hierarchy event can say are gone. */
#define X11_PEN_MAX      8
#define X11_INDIRECT_MAX 8
#define X11_TOUCH_MAX    16
#define X11_GONE_MAX     8

/* One of a pen's valuators: its number in the device's events, -1 where the
 * pen has none, and its range. */
typedef struct {
	int number;
	double min, max;
} X11PenAxis;

/* A slave pointer with an "Abs Pressure" valuator and no touch class. */
typedef struct {
	uint16_t id;
	bool eraser; /* its name says so: the drivers make one device an end */
	X11PenAxis pressure, tilt_x, tilt_y;
} X11Pen;

/* One XI2 event, taken apart by x11_xi_event(): positions in pixels, the
 * window's and the root's; a pen's readings where the event is a pen's and
 * carries them, normalised (pressure 0 to 1, tilt in degrees). */
typedef struct {
	uint16_t evtype; /* 0: nothing to act on */
	uint16_t deviceid, sourceid;
	uint32_t time, detail, flags;
	xcb_window_t event;
	double root_x, root_y, event_x, event_y;
	uint32_t buttons; /* the device's buttons 0 to 31, as before the event */
	bool pen, eraser;
	bool has_pressure, has_tilt_x, has_tilt_y;
	float pressure, tilt_x, tilt_y;
	/* XI_HierarchyChanged: the slaves removed, detached or disabled, and
	 * whether there were more than X11_GONE_MAX of them (`gone_more`):
	 * every contact is then cancelled, not only the ones named. */
	int gone_n;
	uint16_t gone[X11_GONE_MAX];
	bool gone_more;
} X11XiEvent;

/* A finger down: its window, the device it came from, where it is (points
 * in the window, pixels on the root), and whether it is the library's --
 * a move or a resize this backend runs (touch_drag_start()), cancelled to
 * the caller. */
typedef struct {
	uint32_t id;
	uint16_t source;
	App *win;
	double x, y;
	double root_x, root_y;
	bool library;
} X11Touch;

/* Frames presented and not yet answered by the Present extension, at most:
 * a server that answers none -- a driver that presents some other way --
 * lets the oldest go. */
#define X11_PRESENT_Q 16

/* The host's own half: the event loop that serves every window's connection.
 * One wait set, one wakeup to wake it and one uevent socket, made once when
 * the first window opens and held until the last window goes. A window's
 * *event* connection (BackendState::conn) is its own, so the host owns no
 * connection to the pump -- only the set that waits on all of them. It does
 * own the graphics connection (BackendState::gfx), which no pump reads: one
 * renderer a program, so one presentation connection, and every window's
 * Vulkan surface is made on it. */
struct BackendHostState {
	/* The wakeup any thread can wake the pump with, and the set watching it
	 * beside every window's connection. */
	LoopWake wake;
	Loop     loop;
	/* The uevent socket (loop_uevent_open()), in the set: a GPU that came
	 * or went. -1 where the system has no such group. */
	int uevent_fd;
	/* The presentation engine's connection, the host's, made with the first
	 * window and let go with the last (BackendState::gfx borrows it). One
	 * for every window because the renderer is: a window closed and another
	 * opened reuses it rather than destroying a connection the Vulkan WSI
	 * keyed state on and letting the next connect at its address -- which is
	 * what made Mesa's X11 WSI issue requests against the dead connection's
	 * resources (XFixes regions, and once a 38 GiB allocation). NULL until
	 * the first window opens. */
	xcb_connection_t *gfx;
	/* Every finger down, on every window, and the one that is the pointer
	 * (touch_window, touch_id; NULL for none): the first down when no other
	 * was, the host's as on Wayland, so that a second window's finger is
	 * not a second pointer. */
	X11Touch touches[X11_TOUCH_MAX];
	int touch_n;
	App *touch_window;
	uint32_t touch_id;
	/* The launcher's DESKTOP_STARTUP_ID, spent on the first window
	 * (launch_id()): a launch is one window's. */
	bool launch_id_spent;
};

struct BackendState {
	/* The host's event loop, which this window's connection is added to. */
	struct BackendHostState *host;

	/* Two connections to the one server, and which is which is load-bearing.
	 * `conn` is the window's: the main thread creates the window on it and is
	 * the only thread that ever reads it. `gfx` is the host's (borrowed here,
	 * BackendHostState::gfx) and is handed to VK_KHR_xcb_surface: it belongs
	 * to the presentation engine, which blocks in it once a frame from the
	 * render thread. Shared with `conn`, that blocking read would move the
	 * pump's events out of the socket into xcb's decoded queue, and the
	 * pump's set would sleep on input it had already been handed; the split
	 * is what lets that wait be indefinite. It is not shared *between
	 * windows*: no pump reads it, the renderer is one a program, and every
	 * window's surface is made on the one connection.
	 *
	 * The rule is about readers, and a write may cross with one duty: libxcb
	 * polls for input while it waits to send, moving what has arrived into
	 * the decoded queue, so whoever writes on `conn` off the pump -- the
	 * sync counter, from x11_flush() on the render thread, x11_ack_release()
	 * on the renderer's waiter, x11_frame_cancel() and x11_frame_request(),
	 * whose two values the pump's flush sends -- wakes the pump
	 * afterwards (loop_wake()), and the pump's own flush comes ahead of its
	 * queued pass, never between that and the wait. Resource ids are
	 * the server's rather than a connection's, so `gfx` presents into a
	 * `window` it did not create. DESIGN *Frame pacing and the off-screen
	 * skip* has the measurement. */
	xcb_connection_t *conn;
	/* conn's descriptor as the host's loop was given it, while it is in
	 * the set: asked of libxcb again, a connection in error answers -1,
	 * and a poll() list would keep the one it has for ever. */
	int  conn_fd;
	bool conn_watched;
	xcb_connection_t *gfx;
	const xcb_screen_t *screen;
	int screen_num;
	xcb_window_t root;
	xcb_window_t window;

	xcb_atom_t atom[FNL_ATOM_COUNT];

	/* The cursor font and what has been cut from it so far: each is a
	 * server-side object that costs a request, so none is made unasked. The
	 * font's glyphs are fixed-size, so each is rendered once and scaled to
	 * the scale in force (DESIGN *Scale*): `cursor_scale120` is the scale the
	 * cached cursors were made at, 0 before any was. `cell_w`, `cell_h`,
	 * `cell_ascent` and `cell_left` are the font's largest glyph, asked with
	 * the font and kept. */
	xcb_font_t cursor_font;
	xcb_cursor_t cursors[X11_CURSOR_COUNT];
	xcb_cursor_t blank_cursor;
	int cursor_scale120;
	int cell_w, cell_h, cell_ascent, cell_left;
	/* What is on the window now, so that a motion event that does not change
	 * the answer costs no request. */
	X11Cursor cursor_applied;
	/* fnl_set_cursor_image()'s picture as a cursor, made from App image
	 * `image_cursor_gen`; XCB_NONE before one is. RENDER's a8r8g8b8 format,
	 * asked on the first image (`render_asked`), 0 where there is none. */
	xcb_cursor_t image_cursor;
	uint32_t image_cursor_gen;
	/* The generation the server refused to make a cursor of: asked once,
	 * and not again for that image. */
	uint32_t image_failed_gen;
	bool render_asked;
	uint32_t render_argb;

	/* ---- extensions ----------------------------------------------------
	 * Any being absent is a degradation rather than a failure, so each is a
	 * flag and every use is guarded. See x11_ext.c. */
	bool have_randr;
	uint8_t randr_first_event;
	bool detectable_repeat;
	/* XKB's own events are selected and this is where they are numbered
	 * from; false and unused where the extension would not start. */
	bool have_xkb_events;
	uint8_t xkb_first_event;
	/* Which FnlKey each keycode is, read off XKB's key names (<AC01>, <UP>)
	 * where the server gives them, so a keymap that is not evdev's still
	 * names keys by position. Without them, evdev plus 8; see
	 * x11_keys.c. Stale like keymap_stale, and read again as that is: at
	 * the end of the turn, or by a key before it. */
	uint8_t key_of[256];
	bool key_names;
	bool key_names_stale;

	/* An EWMH window manager is running (_NET_SUPPORTING_WM_CHECK is set,
	 * on the root and on the window it names). Without one this backend
	 * moves and sizes the window itself. Followed for the window's life:
	 * wm_check is the manager's window, watched for its DestroyNotify,
	 * which is the manager gone; a new one sets the root's property again
	 * (wm_stale). XCB_NONE where there is none. */
	bool ewmh;
	xcb_window_t wm_check;
	/* The fullscreen state last asked of an EWMH manager, and whether one
	 * is in flight: the window's own moves only when the property change
	 * comes back, and a request that reverses one still in flight must not
	 * compare equal to a state it has not reached yet. */
	bool fs_asked, fs_asked_on;
	double fs_asked_until;

	/* _NET_WM_SYNC_REQUEST (x11_ext.c). The counter, or 0 without the SYNC
	 * extension. The value the manager last asked for: its low word, and
	 * that one has come and not yet been set, on the main thread; its high
	 * word in an atomic, since the render thread reads it in
	 * ack_configure(), and the low word last set, which the render thread
	 * writes. And the render thread's own: the value to set and that it is
	 * owed, set by ack_configure() and spent by the flush after a present --
	 * `presents` is App::presents at the ack, so the flush before the
	 * present, which app_surface_sync() can make, does not spend it; nor
	 * does a present that failed, after which the loop rebuilds and presents
	 * again, where a counter set would show the manager the old frame. */
	uint32_t sync_counter;
	/* The SyncQueryCounter that confirms the counter was made, taken in
	 * x11_ext_take() behind the monitors' names (x11_sync_open()). */
	unsigned int sync_query;
	uint32_t sync_lo;
	bool sync_asked;
	/* Whether the ConfigureNotify after the request has come, and until
	 * when it is waited for before the value goes out with the size the
	 * window has (x11_publish_size()). Main thread. */
	bool sync_configured;
	double sync_deadline;
	FnlAtomicU32 sync_hi;
	FnlAtomicU32 sync_set_lo;
	/* The three below are the renderer's waiter's too, which releases the
	 * value once its frame is shown (x11_ack_release()), so they are taken
	 * under sync_lock. */
	FnlMutex sync_lock;
	uint64_t sync_release;
	uint64_t sync_presents;
	bool sync_due;
	/* The value owed, kept until Present's completion of the frame that
	 * answers it (x11_flush()), where the renderer does not wait for that
	 * frame itself: sync_await_index is the frame's, and the value goes
	 * anyway at sync_await_until. Under sync_lock; sync_await_said is the
	 * main thread's, whether the one line about a wait run out is said. */
	bool sync_await;
	uint64_t sync_await_index;
	double sync_await_until;
	bool sync_await_said;

	/* The Present extension's completions, which say when each frame the
	 * graphics API presented reached the screen (fnl_frame_shown(),
	 * x11_ext.c): present_opcode is its major opcode, 0 without it. The
	 * frames presented and not yet answered, oldest first, by index --
	 * pushed by the render thread's frame_request() and taken back by its
	 * frame_cancel(), answered on the main thread -- under present_lock,
	 * with when each was pushed, just ahead of its present; present_pushed
	 * is the render thread's, whether this frame pushed. */
	uint8_t present_opcode;
	FnlMutex present_lock;
	uint64_t present_q[X11_PRESENT_Q];
	double present_at[X11_PRESENT_Q];
	/* Each queued frame's number among the presents of its chain
	 * (App::present_chain), counted as the presenter counts its serial:
	 * Mesa's X11 WSI numbers each swapchain's PresentPixmap requests from
	 * 1. A completion is the oldest queued frame of its serial's number,
	 * and every frame queued before that one was never sent -- Mesa drops
	 * the presents still in its queue with the swapchain it retires --
	 * since the server answers a window's presents in order. present_ord
	 * is under present_lock; present_ord_next and present_chain_seen are
	 * the render thread's. */
	uint32_t present_ord[X11_PRESENT_Q];
	uint32_t present_ord_next;
	uint32_t present_chain_seen;
	/* The retired chain's numbers still unanswered when its queue was
	 * purged, present_old_lo to present_old_hi (0 for none), and the last
	 * of them a completion was dropped for. The server answers a window's
	 * presents in order, so every completion of the retired chain comes
	 * before the new one's: one in the range, above the last dropped, is
	 * the old chain's and answers no frame, and the first that is not ends
	 * the range. Wrong only where the old chain's presents were never sent
	 * and the new chain's first numbers fall in its range, which leaves a
	 * frame unanswered and the next one's completion covering it -- where
	 * taking the old one's answer for a new frame lets the sync value or
	 * the display hold go a present early. Under present_lock. */
	uint32_t present_old_lo, present_old_hi, present_old_last;
	/* The presenter the chain seen was begun by (renderer_any() at the
	 * purge), so a latch below is cleared on a move to another renderer and
	 * not on a same-renderer rebuild. Under present_lock. */
	const FnlRendererVtbl *present_renderer;
	/* [main and render; under present_lock] Whether a completion's serial
	 * has matched a queued frame's number: then one that matches none
	 * answers a present taken back -- NVIDIA's driver shows a frame whose
	 * present it said was out of date -- and is no frame of the queue's,
	 * where before any match it is the oldest, the presenter counting
	 * otherwise. */
	bool present_by_serial;
	int present_head, present_n;
	bool present_pushed;
	/* present_index is the render thread's, the index this frame pushed;
	 * present_answered is the last index answered plus one, under
	 * present_lock; and present_live says this window's presents are
	 * answered at all: a presenter that is not Present's -- Mesa's
	 * software one by PutImage -- answers none, and a wait for one that
	 * runs out clears it until a completion comes again. */
	uint64_t present_index;
	uint64_t present_answered;
	FnlAtomicBool present_live;
	/* FNL_X11_PRESENT_LOG=1, read at open: a line for each frame pushed,
	 * answered or taken back, each value kept for its frame and each wait
	 * for one run out -- a diagnostic for which completion answers which
	 * frame, the queue being matched by the presenter's serial
	 * (x11_present_event()). */
	bool present_log;
	/* [main] The last completion's stamp and counter (ust in µs, msc in
	 * refreshes), and the refresh period the two give between completions,
	 * 0 until two have: what a stamp from before its present is moved on
	 * by (x11_present_event()). */
	uint64_t present_ust, present_msc;
	double present_period;

	/* ---- XInput 2 --------------------------------------------------------
	 * xi_opcode is the extension's major opcode, 0 without version 2;
	 * xi_touch that the server took 2.2 and the window's touch is selected.
	 * The pens, selected for one by one, and the touch devices that are
	 * not on the screen (DependentTouch: a touchpad's fingers are not
	 * where the window is), read by XIQueryDevice at open and again after
	 * a hierarchy change (xi_stale). */
	uint8_t xi_opcode;
	bool xi_touch;
	bool xi_stale;
	X11Pen pens[X11_PEN_MAX];
	int pen_n;
	uint16_t indirect[X11_INDIRECT_MAX];
	int indirect_n;
	/* The pen in range, by device id (0 for none), and what it last said.
	 * pen_moved: a motion of the pen's has come since the last core motion
	 * -- the master's next core event follows the slave's own, so a core
	 * motion with none before it moved the pointer by another device, and
	 * the pen has gone (pen_core_motion()). */
	uint16_t pen_dev;
	bool pen_moved;
	uint32_t pen_flags;
	float pen_pressure, pen_tilt_x, pen_tilt_y;
	double pen_x, pen_y;
	/* The server's EnterNotify and LeaveNotify, whoever moved the pointer:
	 * whether a finger's enter and leave are said by the touch. */
	bool ptr_inside;
	/* manual_drag is a finger's (touch_drag_start()): the mouse's motion
	 * and release leave it alone. */
	bool drag_touch;

	/* ---- the window, in pixels on the root -----------------------------
	 * The position is tracked rather than asked for. A reparenting manager
	 * puts the client inside a frame, so a non-synthetic ConfigureNotify is
	 * relative to that frame, and TranslateCoordinates would be a round trip
	 * per step of a drag. The frame is watched instead, and the two added. */
	int win_x, win_y;
	int win_w, win_h;
	/* The same, as last seen neither fullscreen nor maximized: where the
	 * manager puts the window back, which an output move under EWMH must
	 * place (x11_set_output()) -- win_* is the monitor's then. A rectangle
	 * caught mid-transition is the monitor's, which is no worse. */
	int norm_x, norm_y, norm_w, norm_h;
	bool norm_valid;

	/* One size at a time, with no manager (size_give()): the size this
	 * backend last gave the window, in pixels, and when; and the geometry
	 * asked for since, held until a frame at that size has been presented
	 * or SIZE_HOLD_S has gone by -- the request's mask, and its values.
	 * Main thread. shown_w and shown_h are the extent of the frame last
	 * presented, from the render thread's flush, which wakes the pump
	 * after each while held_wake asks it to; flush_presents is that
	 * thread's own. Compared with the pixels given, to within the point
	 * round trip's pixel (size_shown()). */
	int given_w, given_h;
	double given_at;
	bool held;
	uint16_t held_mask;
	int held_x, held_y, held_w, held_h;
	FnlAtomicU32 shown_w, shown_h;
	FnlAtomicBool held_wake;
	uint64_t flush_presents;
	xcb_window_t parent; /* the frame, or the root             */
	/* The frame's inside corner on the root; where it is in its own parent,
	 * as its ConfigureNotify says (corner plus border); and the difference,
	 * which is not 0 under a manager that nests its frames -- the frame's
	 * parent being one of the manager's windows and not the root. The
	 * difference moves when an outer window does, which no event on the
	 * frame says and ICCCM's synthetic ConfigureNotify does. */
	int parent_x, parent_y;
	int parent_rel_x, parent_rel_y;
	int nest_x, nest_y;
	int child_x, child_y; /* us, inside the frame          */

	bool mapped;
	/* _NET_WM_STATE_HIDDEN and _NET_WM_STATE_SHADED as last read. */
	bool wm_hidden, wm_shaded;
	/* Why a frame has nowhere to go (FnlHiddenReason), FNL_HIDDEN_NONE where
	 * it has. The main thread writes it from Map/UnmapNotify and
	 * _NET_WM_STATE (publish_hidden()); the render thread reads it every
	 * turn through window_on_screen. An atomic rather than App::lock because
	 * it is one word that nothing else has to agree with. */
	FnlAtomicU32 hidden;

	/* What the event handlers asked for, spent once at the end of the pump.
	 * Events arrive in bursts, and answering each would cost a swapchain
	 * rebuild or a blocking round trip for an answer about to be replaced. */
	bool publish_pending; /* the size or a toplevel state  */
	bool outputs_stale;   /* the monitor list              */
	bool work_area_stale; /* _NET_WORKAREA or the desktop  */
	bool refresh_stale;   /* the monitors' refresh rates   */
	bool scale_stale;     /* Xft.dpi in DIST's resources   */
	bool wm_stale;        /* _NET_SUPPORTING_WM_CHECK      */
	/* _NET_WM_STATE on the window: read before the next event that is not
	 * another of its notifies, so a run of them is one round trip and every
	 * other handler sees the state as a read per notify would have shown it
	 * (wm_state_settle()). */
	bool wm_state_stale;

	/* ---- pointer capture ------------------------------------------------
	 * A grab that confines the pointer to the window, plus a warp back to the
	 * middle once it is running out of room. The delta is the difference
	 * from last_*, never from the middle: see on_motion(). */
	bool captured;
	/* The capture stands and the grab does not: lifted with the focus, and
	 * taken again when it comes back (capture_resume()). The pointer is the
	 * desktop's meanwhile -- no warp, no delta. */
	bool grab_suspended;
	/* When the next refused grab may be tried again (capture_resume()): a
	 * refusal from another client's grab costs a round trip, and a motion
	 * event must not pay one each. Seconds, 0.0 for now. */
	double grab_retry_at;
	int warp_x, warp_y; /* the middle, in window pixels */
	int last_x, last_y; /* the previous motion's landing */
	/* The window's place on the root as last_* is measured in it. Apart from
	 * win_x and win_y, which a request writes ahead of the event that says
	 * the window has moved (capture_follow()). */
	int cap_x, cap_y;
	/* A warp has been sent and its own motion event has not come back: stops
	 * the events still in flight from asking for the same warp again. */
	bool warp_pending;

	/* The pointer's last position in root coordinates, the space
	 * _NET_WM_MOVERESIZE is told a drag started in. Recorded on every motion
	 * and press: a begin_move arrives with no event in hand to read it from. */
	int ptr_root_x, ptr_root_y;
	/* A move or resize this backend is running itself, there being no manager
	 * to hand it to: the edge index plus one, so that zero is "not dragging"
	 * and there is no second flag to disagree with. */
	int manual_drag;
	/* Where in the window the press landed, which is what keeps a move from
	 * jumping to put the pointer at the corner. */
	int drag_off_x, drag_off_y;
	/* The left button is down by the server's own events: App::buttons_down
	 * has a press of the MCP port's too, which no manager can run a drag
	 * from. And the manager was asked for a drag, whose release has not been
	 * heard here since: it is the manager's where its grab came in time, and
	 * where it comes here the manager is told (on_button()). */
	bool left_held;
	bool wm_drag;

	/* What the window's background tile was last made for, and the focus
	 * it is coloured by; see background_update(). bg_h is 0 until there is
	 * one. */
	int bg_bar, bg_h;
	bool bg_active;
	bool focus_in;

	/* Which keycodes are down, one bit each, and the keycode and timestamp
	 * of the last release: what catches an auto-repeat on a server that
	 * refused XKB's detectable form. See x11_on_key(). */
	uint8_t key_down[32];
	xcb_keycode_t repeat_kc;
	xcb_timestamp_t repeat_time;
	/* What was down at the last focus-in itself, from the KeymapNotify behind
	 * it, and the query the seed was read by: a press between the two is in
	 * the seed and has its event still to come. `seed_stage` 1 waits for the
	 * notify, 2 has it, 0 is past the query. See x11_on_key(). */
	uint8_t key_at_focus[32];
	uint32_t seed_seq;
	int seed_stage;

	/* ---- text entry ----------------------------------------------------
	 * The server's keysym table, and which bits of a key event's state
	 * select within it. Shift, Lock and Control have fixed bits; the three
	 * here are assigned per server and found by x11_keymap_take(). Zero is a
	 * layout without one, and a mask that matches nothing. */
	Keymap keymap;
	/* The server said the layout changed and it has not been read since.
	 * Read once at the end of the turn, for the labels, or by a key that
	 * types before it, and not by the event. */
	bool keymap_stale;
	/* The group in force, as the server last said it, for the labels alone:
	 * a key brings its own in its state. And whether the labels are owed,
	 * the keymap or the group being another (x11_key_labels_flush()). */
	uint8_t group;
	bool labels_owed;
	uint16_t mod_num;
	uint16_t mod_level3;
	uint16_t mod_switch;
	/* The table is the core one, of a server without XKB: the second layout
	 * is then read off mod_switch, which with XKB is in the state's group
	 * bits already (key_mods()). */
	bool keymap_core;
	/* The accent a dead key is holding for the next letter. */
	KeyCompose compose;

	/* ---- clipboard -----------------------------------------------------
	 * A paste in flight. `clip_waiting` from the request until the answer
	 * has been handed to the core; `clip_incr` while that answer is
	 * arriving in pieces, which collect in `clip`. */
	bool clip_waiting;
	bool clip_incr;
	/* The transfer has outgrown what is kept, or was not text: it is read
	 * to its end for the owner's sake and then reported as no text. */
	bool clip_over;
	/* ConvertSelection has gone, stamped with `clip_time`, a server time
	 * read off FNL_STAMP. The owner's answer carries that time back
	 * (ICCCM), which tells it from a late answer to a request given up. */
	bool clip_asked;
	xcb_timestamp_t clip_time;
	/* The selection's owner as ConvertSelection went: another one since has
	 * copied something else, and this answer is not that. */
	xcb_window_t clip_from;
	/* Which of FNL_PASTE..FNL_PASTE4 the answer is asked for on: advanced
	 * each time a request is given up, so that what its owner still sends
	 * lands where the next request does not read. Four, not two: an owner
	 * given up on keeps watching its property, and two give-ups would
	 * bring the next request back onto the first one's; advanced modulo
	 * four. */
	uint8_t clip_alt;
	/* FNL_STAMP writes, counted as they go and as they come back: they
	 * come back in the order written, so the count names the stamp. Only
	 * the latest of each purpose acts -- the paste's, while one waits
	 * unasked, and the ownership's, while `clip_owning` -- and a stamp
	 * superseded acts as neither: a paste given up or asked again before
	 * its own came back would otherwise ask at a time from before this
	 * window took the selection. Pump. */
	uint32_t clip_stamps_sent;
	uint32_t clip_stamps_back;
	uint32_t clip_stamp_paste;
	uint32_t clip_stamp_own;
	bool clip_owning;
	/* When this window last took the selection, a server time, which tells
	 * that ownership's end from an earlier one's (x11_selection_clear());
	 * 0 where it was taken at CurrentTime. */
	xcb_timestamp_t clip_own_time;
	/* No FNL_STAMP to write, and the log has said so (clip_stamp()). */
	bool clip_unstamped_said;
	/* A copy was made while a paste was on its way: the next request asks
	 * again, of this window, rather than share the older answer
	 * (x11_clipboard_request(), as Wayland's wl_clipboard_request()). Pump. */
	bool clip_copied;
	/* What has arrived, and when the wait for the next word is given up. */
	ClipIn clip;

	/* ---- outputs --------------------------------------------------------
	 * The RandR monitor list, and the work area the shell leaves free. */
	X11Monitor monitors[MAX_OUTPUTS];
	int monitor_count;
	int work_x, work_y, work_w, work_h;
	/* Which monitor was last published, so a drag that stays on one screen
	 * costs a comparison and nothing else. */
	int published_monitor;

	/* Where a fullscreen or maximized window came from, for the case where
	 * there is no window manager to remember it. Pixels on the root. */
	int saved_x, saved_y, saved_w, saved_h;
	bool saved_valid;

	/* Xft.dpi out of the root's RESOURCE_MANAGER, in 120ths, or 0 when the
	 * desktop does not publish one. Re-read when that property changes. */
	int xft_scale120;
	/* The scale WM_NORMAL_HINTS was last written at, or 0 before the first.
	 * The manager holds the floor in pixels, so a different scale in force
	 * is what says to write it again. */
	int hints_scale120;

	/* How many X errors have been reported. Capped, because a mistake on the
	 * pointer path would otherwise write one line per motion event. */
	int errors_logged;
};

/* ---- what the backend's files ask of one another ---------------------------
 *
 * All of it on the pump's thread, as everything that reads `conn` is.
 *
 * An "ask" sends and an X11*Ask is what was sent; the matching "take" waits
 * for it. Split so that a caller can ask for several things before it waits
 * for the first. Every ask is taken, on every path, or its reply is never
 * freed. */

/* Sequence numbers, 0 for a request that was not sent. */
typedef struct {
	unsigned int xkb_use, xkb_flags, xkb_names, xkb_state;
	unsigned int randr_version, monitors;
	unsigned int xi_version, xi_devices;
} X11ExtAsk;

typedef struct {
	xcb_get_property_cookie_t desktop, area;
} X11WorkAreaAsk;

typedef struct {
	bool sent;
	xcb_get_keyboard_mapping_cookie_t map;
	xcb_get_modifier_mapping_cookie_t mod;
	unsigned int syms;
} X11KeymapAsk;

/* x11.c */
size_t x11_reply_room(const void *reply, size_t head);
size_t x11_prop_bytes(const xcb_get_property_reply_t *r);
uint32_t x11_prop_words(const xcb_get_property_reply_t *r);

/* x11_ext.c: RandR, XKB and XInput, the monitor list and the work area. */
void x11_ext_prefetch(struct BackendState *p);
void x11_sync_open(struct BackendState *p);
void x11_sync_set(struct BackendState *p, uint64_t value);
void x11_sync_close(struct BackendState *p);
void x11_present_open(struct BackendState *p);
bool x11_render_present(struct BackendState *p);
xcb_cursor_t x11_render_cursor(struct BackendState *p, const CursorImage *img);
bool x11_present_event(App *a, const xcb_generic_event_t *ev);
/* x11.c: a sync value kept for a frame Present has now answered. */
void x11_sync_answered(struct BackendState *p, uint64_t index);
X11ExtAsk x11_ext_ask(struct BackendState *p);
void x11_ext_take(struct BackendState *p, const X11ExtAsk *ask);
unsigned int x11_key_names_ask(struct BackendState *p);
void x11_key_names_take(struct BackendState *p, unsigned int seq);
/* The keysyms by group and level into BackendState::keymap; false where the
 * server has no XKB to answer, with the table left as it was. */
unsigned int x11_key_syms_ask(struct BackendState *p);
bool x11_key_syms_take(struct BackendState *p, unsigned int seq);
bool x11_ext_event(struct BackendState *p, const xcb_generic_event_t *ev);
unsigned int x11_monitors_ask(struct BackendState *p);
void x11_monitors_take(struct BackendState *p, unsigned int seq);
void x11_refresh_read(struct BackendState *p);
X11WorkAreaAsk x11_work_area_ask(struct BackendState *p);
void x11_work_area_take(struct BackendState *p, X11WorkAreaAsk ask);
int x11_monitor_index_for(const struct BackendState *p, int x, int y, int w,
						  int h);
void x11_monitor_room(const struct BackendState *p, int idx, bool work, int *x,
					  int *y, int *w, int *h);
/* XInput 2: an event taken apart (true when `ev` was XInput's, whatever it
 * said), the devices read again, and whether a touch's device is one whose
 * fingers are not on the screen. */
bool x11_xi_event(struct BackendState *p, const xcb_generic_event_t *ev,
				  X11XiEvent *out);
void x11_xi_rescan(struct BackendState *p);
bool x11_xi_indirect(const struct BackendState *p, uint16_t source);
bool x11_xi_is_pen(const struct BackendState *p, uint16_t id);

/* x11_keys.c: which key an event names, and what it types. */
X11KeymapAsk x11_keymap_ask(struct BackendState *p);
void x11_keymap_take(struct BackendState *p, X11KeymapAsk ask);
void x11_key_labels_flush(App *a);
void x11_keys_seed(App *a);
void x11_keys_at_focus(App *a, const xcb_keymap_notify_event_t *e);
void x11_keys_from_names(struct BackendState *p, const uint8_t *names,
						 int first, int count);
void x11_on_key(App *a, const xcb_key_press_event_t *e, bool pressed);
void x11_text_input_changed(App *a);

/* x11_clipboard.c */
void x11_clipboard_set(App *a);
void x11_clipboard_request(App *a);
void x11_selection_request(App *a, const xcb_selection_request_event_t *e);
void x11_selection_notify(App *a, const xcb_selection_notify_event_t *e);
void x11_selection_clear(App *a, const xcb_selection_clear_event_t *e);
void x11_clip_property(App *a, const xcb_property_notify_event_t *e);
void x11_clip_expire(App *a);

#endif /* FNL_X11_STATE_H */
