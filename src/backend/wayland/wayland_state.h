/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The Wayland backend's handles and the state only this window server has,
 * behind App::backend_state so that app.h includes no Wayland header. For
 * wayland.c and the Wayland-to-Vulkan bridge alone. What every backend has
 * stays in App.
 */

#ifndef FNL_WAYLAND_STATE_H
#define FNL_WAYLAND_STATE_H

/* First, ahead of every protocol header: it is what points their inline
 * requests at the library opened at run time. */
#include "backend/wayland/wl_dyn.h"

#include "xdg-shell-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "cursor-shape-v1-client-protocol.h"
#include "tablet-v2-client-protocol.h"
#include "pointer-warp-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "presentation-time-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "pointer-constraints-unstable-v1-client-protocol.h"
#include "relative-pointer-unstable-v1-client-protocol.h"
#include "text-input-unstable-v3-client-protocol.h"
#include "xdg-toplevel-icon-v1-client-protocol.h"
#include "color-management-v1-client-protocol.h"

#include "backend/clip_linux.h"
#include "backend/keymap.h"
#include "backend/loop.h"

#define WL_MAX_OUTPUTS 16

/* How many presentation globals a host outlives (BackendHostState::
 * presentation): a compositor that takes it away and offers it again is
 * rare, and one that does so without end is not followed. */
#define PRESENTATION_RETIRED_MAX 4

/* Frames whose presentation feedback is still to come: a compositor
 * answers one when it next shows something, a frame or two after the
 * commit, so a handful are ever pending. A frame finding none free goes
 * unstamped. */
#define WL_FEEDBACK_SLOTS 16

/* The icon sizes a compositor may ask for that are kept, and the most
 * buffers one icon is given: a set's square pictures and those sizes. */
#define WL_ICON_SIZES 8
#define WL_ICON_BUFS (FNL_ICON_IMAGES_MAX + WL_ICON_SIZES)

/* One frame's wp_presentation_feedback (wayland.c, feedback_request() and
 * feedback_take()): its proxy, the frame's FnlFrame::index, whether its
 * commit was taken back (frame_cancel), which leaves the feedback on the
 * next commit's frame, and whether the compositor said it was shown --
 * which, before a take-back, is a present refused and shown all the same
 * (surface_frame_cancel()). Under App::lock: made on the render thread,
 * answered on the main. */
typedef struct {
	struct wp_presentation_feedback *fb;
	App *a;
	uint64_t index;
	bool live, cancelled, shown;
} WlFeedback;

/* Not a wp_cursor_shape shape (those start at 1): no cursor at all, which is
 * what a captured pointer wants while the caller draws its own reticle. */
#define WL_CURSOR_HIDDEN 0xffffffffu
/* Nor this: fnl_set_cursor_image()'s picture, on BackendHostState's
 * cursor surface. */
#define WL_CURSOR_IMAGE 0xfffffffeu

/* The touch contacts followed at once: ten fingers. One more is the
 * caller's none of, and its up is ignored. */
#define WL_TOUCH_MAX 10

/* tablet-v2's objects followed at once: tools (a pen's tip and its eraser
 * are two, and a compositor may keep a tool for its life), tablets, pads,
 * and a pad's groups, rings and strips together -- the largest Wacom has
 * eight of those. Fixed slots rather than the heap: a heap pointer kept
 * through a listener's `void *` reads as a leak to -fanalyzer. One past a
 * count is destroyed as it arrives, and is nobody's. */
#define WL_TABLET_TOOLS 16
#define WL_TABLETS      4
#define WL_TABLET_PADS  4
#define WL_PAD_PARTS    16

/* A zwp_tablet_tool_v2 (wayland.c, *the pen*). The report is gathered
 * between frames and posted at the frame; the proximity it names is
 * `entering`, for the frame to act on. `held` is FnlPenFlags' TIP and
 * BARREL bits as the tool says them, `posted` as the window was told,
 * each pressed or released at the frame where the two differ. The
 * serials are the ones a move, a resize or a cursor wants: the
 * proximity's for set_cursor, a press's for xdg_toplevel.move. */
typedef struct {
	struct zwp_tablet_tool_v2 *tool;
	/* From the cursor-shape manager, where there is one; `shape` the one
	 * set under this proximity, 0 for none. */
	struct wp_cursor_shape_device_v1 *shape_device;
	uint32_t shape;
	App *win;      /* the window it is in proximity of */
	App *entering; /* a proximity_in's, until the frame */
	bool in_pending, out_pending, moved;
	bool eraser, has_pressure;
	uint32_t prox_serial, down_serial, barrel_serial[2];
	double sx, sy;         /* surface-local */
	double told_x, told_y; /* the last of them `win` was given */
	float pressure, tilt_x, tilt_y;
	uint32_t held, posted;
} WlTool;

/* A pad and what it offered, each a proxy the client must destroy when the
 * pad goes: its groups and their rings and strips. Nothing of them is
 * posted. */
typedef enum { WL_PAD_GROUP, WL_PAD_RING, WL_PAD_STRIP } WlPadPartKind;
typedef struct {
	struct zwp_tablet_pad_v2 *pad;
	struct {
		struct wl_proxy *proxy;
		WlPadPartKind kind;
	} parts[WL_PAD_PARTS];
	int part_n;
} WlPad;

typedef struct {
	struct wl_output *handle;
	uint32_t global; /* its name in the registry */
	int scale;
	int mode_w, mode_h;       /* current mode, in physical pixels */
	bool turned;              /* a quarter turn: the room is h by w */
	unsigned int refresh_mhz; /* and its rate; 0 where not said */
	char name[64];            /* connector, e.g. HDMI-1 */
	char model[64];           /* make and model from wl_output.geometry */
} WlOutput;

/* What the host owns, beside the windows: the one wl_display, its registry and
 * the globals bound from it, the one seat and its devices, the clipboard and
 * text-input managers, the layout, the outputs and the event loop. One display
 * a program -- a second would be a second client, with the clipboard and the
 * input method each made two -- and one seat, so these are the host's and a
 * window borrows them. The window's own -- its surface, its xdg objects, its
 * viewports, its frames -- is in BackendState.
 *
 * The seat's events name one window at a time and are routed to it here: the
 * keyboard and the pointer by the surface in their enter/leave (DESIGN *A
 * second window*), and the clipboard and the input method, which are one
 * program's, to the window with the focus. */
/* A copied string, held by the selection and by each reader still being sent
 * it: the window that copied may copy again, or close, meanwhile. Free where
 * `text` is NULL. */
typedef struct {
	char *text;
	size_t len;
	int refs;
} ClipText;

/* Another program being sent the selection, whose pipe was full before it had
 * it all: the rest goes as it makes room (clip_outs_run()). Free where `text`
 * is NULL. */
typedef struct {
	ClipText *text;
	size_t at; /* given so far */
	int fd;
	bool shared; /* the reader can change how the pipe is written to */
	bool ready;  /* the wait found room */
	double deadline;
	double end;
} ClipOut;
#define CLIP_OUT_MAX 8

struct BackendHostState {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct xdg_wm_base *wm_base;
	struct xdg_activation_v1 *activation;
	/* The launcher's XDG_ACTIVATION_TOKEN, spent on the first window: a token
	 * is good for one activation. */
	bool launch_token_spent;
	struct wl_subcompositor *subcompositor;
	struct wl_shm *shm;
	struct wl_seat *seat;
	/* The registry's names for the seat and the cursor-shape manager bound:
	 * a global_remove naming one takes down what was made from it, and the
	 * next of its kind is bound in its place (registry_remove()). */
	uint32_t seat_global, cursor_shape_global;
	struct wl_keyboard *keyboard;
	/* Between the keyboard's enter and its leave: the one FNL_EVENT_FOCUS
	 * owed when the keyboard goes with the capability, and no leave comes. */
	bool kb_focused;
	/* The window the seat's events go to: the one whose surface the keyboard
	 * entered, the one the pointer is inside, and the one the input method
	 * writes for (the focused one). NULL while focus or pointer is nowhere of
	 * ours. Written and read on the pump's thread alone. */
	App *kb_window;
	App *ptr_window;
	struct wl_pointer *pointer;
	/* The pointer frame's axis source (wl_pointer.axis_source), -1 where
	 * the frame named none. A wheel's notch is told twice at seat v5 -- a
	 * smooth axis value, and the whole-notch count of axis_discrete -- and
	 * a hi-res wheel sends the smooth parts before the count, so each is
	 * delivered as it comes and the count is delivered less what the
	 * parts already gave: `wheel_credit` is that, in notches, per axis
	 * (vertical, horizontal), stamped `wheel_credit_t` and let go of when
	 * no count follows within WHEEL_CREDIT_S (a smooth-only wheel).
	 * `axis_twin` is set by a count for the rest of its frame, whose axis
	 * event is that count's own. Pump thread. */
	int axis_source;
	double wheel_credit[2];
	double wheel_credit_t[2];
	bool axis_twin[2];
	/* The count axis_discrete gave, posted from its axis event instead:
	 * the count carries no time, and that event does. */
	double axis_notch[2];
	/* A cursor may only be set with the serial of an enter still in force:
	 * `pointer_serial`, while `pointer_inside`. */
	bool pointer_inside;
	uint32_t pointer_serial;
	/* The shape last set under this enter; 0 is none. */
	uint32_t current_shape;
	/* The mouse's own place on `ptr_window`, in surface points: a button
	 * and a wheel carry none, and App::ptr_x is a finger's or a pen's where
	 * one has been the pointer since (ptr_place()). And the buttons it holds
	 * there, by FnlButton's bit, let go for it where the compositor takes
	 * the pointer with one down (ptr_buttons_end()). Pump thread. */
	double mouse_x, mouse_y;
	uint32_t ptr_buttons;
	/* The touchscreen (DESIGN *Wayland*, *A touch is the pointer*): the
	 * contacts down, each with its window and where it last was in window
	 * points, for the up, which says no place; `touch_window` the window
	 * the first contact went down on as the pointer, NULL while none is or
	 * once it has been handed to the compositor, `touch_id` that
	 * contact's id and `touch_x`, `touch_y` its place in surface points,
	 * for its end. `touch_pressing` is set across the contact's press
	 * alone, which capture_pointer() then refuses. Pump thread. */
	struct wl_touch *touch;
	struct {
		int32_t id;
		App *win;
		double x, y;
	} touches[WL_TOUCH_MAX];
	int touch_n;
	App *touch_window;
	int32_t touch_id;
	double touch_x, touch_y;
	bool touch_pressing;
	/* Whether anything of wl_touch's came since its last frame: a frame
	 * with nothing before it is a cancel weston did not forward
	 * (touch_frame()), said once in the log. */
	bool touch_said, touch_bare_said;
	/* The pen (DESIGN *Wayland*, *A pen is the pointer*): tablet-v2's
	 * manager, bound once as the cursor-shape manager is and its registry
	 * name kept for the same reason, and the seat's tablet seat made from
	 * it (seat_extras()). A slot whose proxy is NULL is free; slots are
	 * never moved, so `pen` -- the tool that is the pointer, NULL while
	 * none is in proximity of a window of ours -- stays valid. Other tools
	 * in proximity at once post nothing. `pen_pressing` is set across that
	 * tool's presses, which capture_pointer() then refuses. Pump thread. */
	struct zwp_tablet_manager_v2 *tablet_manager;
	uint32_t tablet_manager_global;
	struct zwp_tablet_seat_v2 *tablet_seat;
	WlTool tools[WL_TABLET_TOOLS];
	struct zwp_tablet_v2 *tablets[WL_TABLETS];
	int tablet_n;
	WlPad pads[WL_TABLET_PADS];
	int pad_n;
	WlTool *pen;
	bool pen_pressing;
	struct wp_cursor_shape_manager_v1 *cursor_shape_manager;
	struct wp_cursor_shape_device_v1 *cursor_device;
	/* fnl_set_cursor_image()'s picture: a surface of the client's that
	 * wl_pointer.set_cursor puts under the pointer, one for the seat as the
	 * pointer is. Its buffer holds image `cursor_image_gen` of window
	 * `cursor_image_of`, and is made again when either moves. Pump thread. */
	struct wl_surface *cursor_surface;
	struct wp_viewport *cursor_viewport;
	struct wl_buffer *cursor_buffer;
	App *cursor_image_of;
	uint32_t cursor_image_gen;
	/* Its hotspot in the surface's points, for each set_cursor. */
	int cursor_hot_x, cursor_hot_y;
	struct zxdg_decoration_manager_v1 *decoration_manager;
	struct zwp_pointer_constraints_v1 *pointer_constraints;
	struct zwp_relative_pointer_manager_v1 *relative_manager;
	struct wp_viewporter *viewporter;
	/* Where the compositor has it (KWin does, weston does not): the MCP
	 * port's request for the pointer to be put somewhere in the window. */
	struct wp_pointer_warp_v1 *pointer_warp;
	/* Where the compositor has it (KWin does, GNOME does not): the window's
	 * own icon from pixels (fnl_set_icon()), and the sizes it asked for in
	 * icon_size events, taken as a set at each `done`. Pump thread. */
	struct xdg_toplevel_icon_manager_v1 *icon_manager;
	int icon_sizes[WL_ICON_SIZES], icon_size_n;
	int icon_sizes_next[WL_ICON_SIZES], icon_size_next_n;
	/* Where the compositor has it: what each window's output shows
	 * (wl_output_hdr.c), and whether it answers in figures rather than an
	 * ICC profile's file. */
	struct wp_color_manager_v1 *color_manager;
	bool color_parametric;
	/* Presentation time: bound, and its clock CLOCK_MONOTONIC, the frame
	 * clock's, which is the one a stamp is taken from as it comes. A
	 * struct wp_presentation *, atomic because the render thread asks it for
	 * feedback (feedback_request()) while the pump may swap it: a global the
	 * compositor takes away is retired, not destroyed, since a render
	 * thread may be inside a request on it, and the next one advertised is
	 * bound in its place -- PRESENTATION_RETIRED_MAX times, past which the
	 * window goes without. The retired go at teardown. */
	FnlAtomicPtr presentation;
	uint32_t presentation_global;
	struct wp_presentation *presentation_retired[PRESENTATION_RETIRED_MAX];
	int presentation_retired_n;
	bool presentation_mono;
	struct wp_fractional_scale_manager_v1 *fractional_manager;

	/* The windows the backend has open, newest first, the first window's
	 * included: the registry's, and one wl_window_open() is making before
	 * fnl_window_create() has linked it into Host::windows. An event that
	 * names a surface is answered from here. */
	App *open_list;

	/* The card's outputs and their modes, as the registry saw them. Which of
	 * them a window is on is the window's (BackendState::on_output): a
	 * surface per window straddles outputs of its own. */
	WlOutput outputs[WL_MAX_OUTPUTS];
	int output_count;

	/* The wakeup and the set, which watches it beside the display: Linux's
	 * eventfd and epoll, or FreeBSD's pipe and poll (backend/loop.h). */
	LoopWake wake;
	Loop     loop;
	/* The uevent socket (loop_uevent_open()), in the set beside the
	 * display: a GPU that came or went. -1 where the system has no such
	 * group, which is a hotplug nobody hears. */
	int uevent_fd;
	/* The display's descriptor is watched for room as well as for input:
	 * only while a flush has found the socket full (display_watch_out()). */
	bool display_out;

	/* The compositor's layout, and its modifiers as the union of depressed,
	 * latched and locked, which is what selects a level. One keyboard, so the
	 * layout is the host's even though what it types goes to the window. */
	Keymap keymap;
	uint32_t kb_mods;
	uint32_t kb_group;

	/* Key repeat is the client's on Wayland: a deadline the pump folds into
	 * its wait, armed while text entry is on and a repeating key is down.
	 * One keyboard, one repeat, which fires into the focused window. */
	double   repeat_due;    /* on now_seconds()'s clock */
	double   repeat_period; /* seconds between repeats */
	int32_t repeat_rate;    /* per second; 0 is off */
	int32_t repeat_delay;   /* milliseconds before the first */
	uint32_t repeat_key;    /* evdev code */
	bool repeat_armed;

	/* zwp_text_input_v3 is the seat's: one object, which entered one
	 * window's surface (ti_window, NULL while it is on none of ours),
	 * enabled while that window wants text (the window it was enabled for is
	 * ti_enabled_for). Its own enter and leave and not the keyboard's:
	 * mutter up to 47 takes the keyboard away first and then has the input
	 * method commit what it was composing, which is that window's still. The
	 * strings are one transaction, acted on at `done` for that window. Fixed
	 * buffers: a heap pointer stored through a listener's `void *` reads as
	 * a leak to -fanalyzer. */
	struct zwp_text_input_manager_v3 *ti_manager;
	struct zwp_text_input_v3 *ti;
	App *ti_window;
	bool ti_enabled;
	App *ti_enabled_for;
	bool ti_has_commit;
	char ti_commit[4096]; /* the wire's largest string */
	char ti_preedit[COMPOSE_MAX];

	/* The clipboard's manager and the one data device made from it: the
	 * selection is the seat's, so the offer is the program's. `clip_owner` is
	 * the window that set it and `clip_text` its string, and `clip_waiter` the
	 * window whose answer changes hands at clip_finish();
	 * BackendState::clip_waiting is each window that asked and has not been
	 * answered. `clip_marker` is a mime type nobody else offers, which marks
	 * our own selection come back.
	 *
	 * `clip_source` is what this program is offering. An offer is described
	 * one mime type at a time and only then named as the selection, so the one
	 * being described is kept apart from the one in force; `*_kind` indexes
	 * CLIP_MIME. clip_fd is a paste's pipe, in the set until end of file
	 * and -1 otherwise, `clip_kind` what it was asked for as, `clip_sel` which
	 * selection it was asked of, by `sel_gen`'s count of them, and `clip`
	 * what has arrived of it (clip_linux.h).
	 * `clip_sync` is outstanding from a set until the compositor has answered
	 * it, while `offer_sel` is still the selection before. */
	struct wl_data_device_manager *ddm;
	struct wl_data_device *dd;
	char clip_marker[48];
	App *clip_owner;
	App *clip_waiter;
	struct wl_data_source *clip_source;
	struct wl_callback *clip_sync;
	struct wl_data_offer *offer_new;
	struct wl_data_offer *offer_sel;
	int offer_new_kind;
	int offer_sel_kind;
	bool offer_new_ours;
	bool offer_sel_ours;
	int clip_fd;
	int clip_kind;
	uint32_t sel_gen;
	uint32_t clip_sel;
	ClipIn clip;
	/* The string of the selection that is ours, or NULL, and the readers of
	 * it, or of one before it, that have not had the whole. One string more
	 * than there are readers, so one is always free to be copied into. */
	ClipText *clip_text;
	ClipText clip_texts[CLIP_OUT_MAX + 1];
	ClipOut clip_outs[CLIP_OUT_MAX];
	bool clip_refused_said;
	/* The newest input serial: set_selection wants one from a real event. */
	uint32_t input_serial;
};

/* An image description's figures as the events give them: cd/m², and the
 * primaries as CIE x and y. Negative where none came. */
typedef struct {
	float max, white;               /* of the encoding, and its SDR white */
	float target_min, target_max;   /* of the output */
	float target_frame;
	float xy[4][2];                 /* the output's: red, green, blue, white */
} WlLight;

/* wl_output_hdr.c: what a window's output says of HDR. The manager's
 * listener, a window's feedback made with its surface and waited for as it
 * opens, and let go before it. Pump thread. */
void wl_color_manager_listen(struct BackendHostState *hs);
void wl_output_hdr_open(App *a);
void wl_output_hdr_settle(App *a);
void wl_output_hdr_close(struct BackendState *p);

/* [main], the pump's thread, unless tagged otherwise. */
struct BackendState {
	/* The host's display, seat and event loop, on which this window's
	 * surface, xdg objects and frames are made. */
	struct BackendHostState *host;
	/* The next entry in the host's open list (BackendHostState::open_list). */
	App *open_next;

	struct wp_viewport *viewport;
	struct wp_fractional_scale_v1 *fractional;
	struct wl_surface *surface;
	/* What the compositor would have this surface drawn for, which is its
	 * output's light (wl_output_hdr.c): the feedback for the window's life,
	 * and the description and its figures while they are being asked for.
	 * `color_said` gathers them until they are complete; `color_answered`
	 * is whether one round has ended, with an answer or without. */
	struct wp_color_management_surface_feedback_v1 *color_feedback;
	struct wp_image_description_v1 *color_desc;
	struct wp_image_description_info_v1 *color_info;
	WlLight color_said;
	bool color_answered;
	/* The outputs this surface has entered and not left, a set: it straddles
	 * outputs, and each window is on its own. Held by handle, not by the
	 * host's slot, which a departed output's removal renumbers. */
	struct wl_output *on_output[WL_MAX_OUTPUTS];
	int on_output_count;
	/* The one this window follows, for sharpness: the highest-scale output it
	 * is on. */
	struct wl_output *current_output;
	/* ---- where the frames go (wl_present_window_renew()) ---------------
	 * [render] `present` is what the renderer's bridge presents into:
	 * `surface` until the first move to another GPU, a subsurface over it
	 * from then on, made anew at each move, with its own viewport. The
	 * window's surface then shows `backing`, one transparent pixel its
	 * viewport stretches over it. `parent_dirty` is window state -- an
	 * ack, the geometry, the viewport -- waiting for the window's own
	 * commit, which follows the present (`presenting`, wl_flush()). */
	struct wl_surface *present;
	struct wl_subsurface *present_sub;
	struct wp_viewport *present_viewport;
	struct wl_buffer *backing;
	bool parent_dirty;
	bool presenting;
	/* A cursor-position hint, or a minimum size, went out since the last
	 * commit of the window's surface, which is where both latch: sent on
	 * the pump (wl_hint_flush(), wl_apply_size_bounds()), owed until the
	 * render thread's flush commits it. Where the frames go into the window's
	 * surface itself the present's commit is that commit, and only one sent
	 * after it is owed another (hint_gen). Atomic because the two sides are
	 * those threads. */
	FnlAtomicBool hint_dirty;
	/* How many such requests have been marshalled, bumped before
	 * hint_dirty and snapshotted by the render thread just before a
	 * present: one sent after that point may not have ridden on the
	 * present's commit, and wl_flush() commits the window's surface for it
	 * even where the frames are in that surface. The counter is both
	 * threads'; the snapshot is the render thread's. */
	FnlAtomicU32 hint_gen;
	uint32_t hint_present_gen;
	bool renew_refused;
	/* The subsurface the frames went into before the last renew, kept
	 * showing its last frame under the new one until the new one has shown
	 * a frame of its own, and dropped then (present_settle()); and
	 * `backing` owed to the window's surface on the same terms at the
	 * first renew, so its own last frame stays under the first subsurface
	 * meanwhile. [App::lock] `present_old_marked` says the outstanding
	 * frame callback is the new surface's, and `present_old_shown` that
	 * it was answered, which is the frame before it on screen. */
	struct wl_surface *present_old;
	struct wl_subsurface *present_old_sub;
	struct wp_viewport *present_old_viewport;
	bool backing_owed;
	bool present_old_marked;
	bool present_old_shown;
	struct xdg_surface *xdg_surface;
	struct xdg_toplevel *xdg_toplevel;
	struct xdg_activation_token_v1 *activation_token;
	struct zxdg_toplevel_decoration_v1 *decoration;
	/* The buffers of the icon last given (wl_set_icon()), kept until the
	 * next is up or the window goes: the protocol wants them alive while an
	 * icon naming them is, and wants them unwritten. Pump thread. */
	struct wl_buffer *icon_bufs[WL_ICON_BUFS];
	int icon_buf_n;

	/* Non-NULL while captured. Locked, not confined: a locked pointer reports
	 * relative motion, so the reticle can be placed. */
	struct zwp_locked_pointer_v1 *locked;
	struct zwp_relative_pointer_v1 *relative;
	/* Between the lock's `unlocked` and its next `locked`: the capture stands
	 * and the pointer is the desktop's. */
	bool lock_suspended;
	/* The image cursor_image_show() could get no buffer for, by its
	 * generation; 0 for none, which no image has. */
	uint32_t image_failed_gen;
	/* The accelerated delta stood in for a missing unaccelerated one, and
	 * the log has said so: once, since it is every motion after. */
	bool relative_accel_said;
	/* The cursor-position hint relative_motion() last asked for, and
	 * whether one is owed: motion arrives at the pointer's rate and the
	 * hint is latched once per commit, so wl_hint_flush() sends the last of
	 * a pump turn's. */
	bool   hint_owed;
	double hint_x, hint_y;
	/* A hint sent and not yet latched by a commit, which the render thread's
	 * flush clears, and one held back meanwhile, which it wakes the pump
	 * for: one hint a frame rather than one a socket read. Both threads',
	 * each storing before it loads the other's, so one of them sees it. */
	FnlAtomicBool hint_inflight;
	FnlAtomicBool hint_waiting;

	/* The last button *press*, which xdg_toplevel.move and .resize want; never
	 * `pointer_serial`, an enter's, which a compositor rejects. `left_serial`
	 * is preferred while `left_held`: a second button pressed during a
	 * titlebar drag must not replace it. */
	uint32_t button_serial;
	uint32_t left_serial;
	bool left_held;
	/* Set once server-side decorations have been complained about. */
	bool deco_ssd_warned;

	/* ---- the configure in the making -----------------------------------
	 * xdg_toplevel.configure's size and states, pending until
	 * xdg_surface.configure applies them. A size of 0 is "pick your own". */
	int32_t cfg_w, cfg_h;
	bool cfg_fullscreen, cfg_maximized, cfg_activated;
	/* The decoration mode last answered is server-side: part of the same
	 * sequence, and standing until the compositor answers another. */
	bool cfg_ssd;
	/* Fullscreen asked for and no configure since: an output asked for in
	 * the same turn is that request's (wl_set_output()). */
	bool fs_asked;
	/* A size the application asked for. The compositor answers with a
	 * configure echoing the size it still has, so the request stands against
	 * those, identified by req_from_* -- every one until the buffer of the
	 * new size has reached it, which sway sends more than one of to a slow
	 * client -- and the first configure of any other size spends it. Not
	 * "the next configure": mutter sends none in reply. req_w of 0 is none
	 * pending. */
	int req_w, req_h;
	int32_t req_from_w, req_from_h;
	/* The request the pending one replaced, 0 for none: a compositor that
	 * saw its buffer committed reports it after the newer request was made
	 * (sway on fpbox, 2026-12-02), and that configure stands for nothing. */
	int req_mid_w, req_mid_h;
	/* xdg_toplevel.configure_bounds, in points. 0 is not said: a pre-v4
	 * xdg_wm_base, or an explicit "unknown". */
	int bounds_w, bounds_h;

	/* ---- scale ---------------------------------------------------------
	 * wp_fractional_scale_v1's figure, in 120ths; 0 until it has said. */
	int preferred_scale120;
	/* [render] The viewport destination last set, in surface points. */
	int applied_vp_w, applied_vp_h;
	/* [render] The source rectangle last set on the window's viewport and
	 * on the frames' own, in buffer pixels from the corner: zero for none,
	 * the whole buffer (crop_apply()). */
	int src_w, src_h, present_src_w, present_src_h;

	/* Presentation feedback: asked on a commit and answered when the frame
	 * was shown, so per surface and so per window. */
	WlFeedback feedback[WL_FEEDBACK_SLOTS];
	int feedback_cur; /* -1: none */

	/* [App::lock] `frame_cb` is non-NULL while an invitation is outstanding,
	 * so at most one is; `frame_ready` is what the render thread waits on. */
	struct wl_callback *frame_cb;
	bool frame_ready;
	/* [App::lock] A callback asked of a subsurface since destroyed, which
	 * may never be answered. Destroyed by whichever thread takes it out of
	 * this slot under the lock: frame_done() if it is answered,
	 * present_drop() if a later orphan displaces it, close() if neither.
	 * frame_done() destroys only a callback it took from a slot, so a
	 * displaced one whose answer is being dispatched is not destroyed
	 * twice; libwayland keeps the proxy alive for an event in dispatch. */
	struct wl_callback *frame_cb_orphan;

	/* The held accent, where no input method holds it instead. */
	KeyCompose compose;

	/* Pump thread: this window has asked for the clipboard and not been
	 * answered. Every window with it set is answered by the one paste's
	 * finish (clip_finish()), or at once where our own selection answers. */
	bool clip_waiting;
};
/* wl_surface.set_buffer_scale arrived in wl_compositor v3. Without it -- and
 * without a viewport -- the only scale we can express is 1.0. */
static inline bool wl_can_set_buffer_scale(const struct BackendState *p)
{
	return p->surface && wl_surface_get_version(p->surface) >=
							 WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION;
}

#endif /* FNL_WAYLAND_STATE_H */
