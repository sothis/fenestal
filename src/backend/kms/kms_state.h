/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The KMS backend's state, behind App::backend_state: no window server, so
 * this is the display's DRM node, the one output a window has whole, and the
 * evdev devices it reads itself. For kms.c, kms_driver.c and the bridge
 * onto KMS, Vulkan's, alone.
 */

#ifndef FNL_KMS_STATE_H
#define FNL_KMS_STATE_H

#include "backend/evdev_input.h" /* the keys' ABI: KEY_CNT, and the types
								 * kms.c reads reports with */
#include "backend/keymap.h"
#include "backend/kms/kms_atomic.h" /* KMS_SET_CONN_PROPS */
#include "backend/loop.h"

#include <drm/drm_mode.h>

struct KmsAtomic;

/* Modes an output is offered at: a monitor lists twenty or thirty, many of
 * them one size at several rates. Past this many the smallest go. 32 is
 * also the width of an output's refused set. */
#define KMS_MAX_MODES 32
/* Slots for the card's outputs: one each connected at open, and one more
 * for each monitor plugged in after it that is not the one a slot already
 * held -- a slot is never written again once published, but for what it says
 * of HDR (KmsOutput::hdr), so both threads may read it without a lock
 * (outputs_rescan()). The width of the refused and gone sets. */
#define KMS_MAX_OUTPUTS 32
/* The most of a card's CRTCs read: the bit masks that name them are
 * indices into this list. */
#define KMS_MAX_CRTCS 16
/* Connectors on one card; a card with more has the rest ignored. */
#define KMS_MAX_CONNECTORS 32
/* Pairs held aside while a dark output's plane shows one: one an output
 * the window has left, so as many as outputs at most, and four is more
 * than a card has been seen to light at once. */
#define KMS_PARKED 4
/* The most mode sets one commit gathers (set_join()), as many as
 * KMS_SET_PARTS_MAX in kms_atomic.h. */
#define KMS_SET_JOIN_MAX 4
/* How long an output may be gone before it counts as unplugged, since a
 * monitor leaves the bus for a moment as it falls asleep and as it wakes,
 * which the kernel reports as an unplug and a plug. One left dark: black's
 * Samsung on HDMI-A-1, from 18.6 s after its last frame, is gone 2.4 s in
 * every 16.7 s for as long as it stays dark; twice that, so a slower
 * monitor's gap is covered too, and a cable pulled from a dark output
 * leaves the list that late, which is all it costs. The one the window is
 * on is lit and does not sleep, but wakes: black's iiyama on DP-3, lit
 * again after a minute dark, is gone 0.8 s from 3.7 s after and then
 * connected with no modes for 0.26 s more; over twice that, and a window
 * whose monitor is unplugged waits that long to move. */
#define KMS_AWAY_S     5.0
#define KMS_AWAY_LIT_S 2.5

/* The longest side, and the most pixels, of a frame made for an output: past
 * 16K, 15360x8640, the largest a display has. A display names its own modes,
 * and a USB one the card's limits too. */
#define KMS_SIDE_MAX 16384u
#define KMS_AREA_MAX ((uint64_t)16384u * 8704u)
static inline bool kms_frame_fits(uint64_t w, uint64_t h)
{
	return w <= KMS_SIDE_MAX && h <= KMS_SIDE_MAX &&
		   w * h <= KMS_AREA_MAX;
}

_Static_assert(KMS_MAX_MODES <= OUTPUT_MODES_MAX,
			   "the seam's mode lists are read through a buffer that size");

/* The connector properties this backend reads by name, as ids resolved once
 * when the slot is read (output_props_read()) and never written again: an id
 * is the connector object's for its life, a hotplug does not make a new one,
 * and a slot the card stops listing is never read. */
enum {
	KMS_PROP_CRTC,       /* CRTC_ID: what drives it now */
	KMS_PROP_DPMS,       /* DPMS: an output left dark */
	KMS_PROP_HDR,        /* HDR_OUTPUT_METADATA: the PQ statement's blob */
	KMS_PROP_EDID,       /* EDID: the blob output_edid_probe() reads */
	KMS_PROP_COLORSPACE, /* Colorspace: BT.2020 RGB for a PQ frame */
	KMS_PROP_MAX_BPC,    /* max bpc: 10 for a 10-bit pair */
	KMS_PROP_VRR,        /* vrr_capable: a panel that follows the rate */
	KMS_PROP_LINK,       /* link-status: BAD where a link failed its training */
	KMS_PROP_COUNT
};

/* KmsOutput::hdr's word: PQ can be shown, over the peak. */
#define KMS_HDR_OK 0x80000000u

/* What an EDID says of a panel's light: the brightest of a whole frame and
 * the darkest, in cd/m², and the red, green, blue and white points as CIE x
 * and y. Negative where it gives none. `read` is whether there was an EDID
 * to ask at all. */
typedef struct {
	bool  read;
	float frame, black;
	float xy[4][2];
} KmsLight;

/* One connected output of the card, read at open: the connector, the CRTC
 * the copy path sets its modes on -- the one that lit the console, else the
 * first an encoder of it can use -- and its modes, largest first and
 * fastest first within a size (modes_read()). Only a guess for an output
 * not lit at open, where Vulkan's driver chooses for itself, so what drives
 * an output now is asked of the kernel (connector_live_crtc()). `prop` is
 * that asking's cheap half. */
typedef struct {
	uint32_t     connector_id, crtc_id;
	uint32_t     prop[KMS_PROP_COUNT];
	char         name[32];          /* the kernel's name, "HDMI-A-1" */
	struct drm_mode_modeinfo modes[KMS_MAX_MODES];
	int          mode_count, mode_pref;
	/* What it says of HDR: KMS_HDR_OK where its EDID's HDR static metadata
	 * block says PQ and the connector has the HDR_OUTPUT_METADATA property,
	 * which is what the copy path scans out in 10-bit when a program asks
	 * for PQ, and below that bit the block's desired content peak in cd/m²,
	 * 0 where it names none. [any], and the one thing of a published slot
	 * the pump writes again: HDR is switched in the monitor's own menu, its
	 * modes kept (output_hdr_look()). */
	FnlAtomicU32 hdr;
	/* The rest of what the EDID says of the panel's light, read and written
	 * with that word but the pump's alone (publish_light()). */
	KmsLight     light;
	/* The EDID's bytes hashed (FNV-1a), 0 where it gave none: which monitor
	 * this is where its modes no longer say -- a link trained down offers
	 * fewer from the same EDID (outputs_rescan()). And how many blocks it
	 * had, which says whether a later one is all there. The pump's. */
	uint64_t     edid_id;
	uint32_t     edid_blocks;
	/* What a mode does on this monitor beside being set (output_fit_probe(),
	 * with the modes), a bit each by mode index: `shape_off`, the modes of
	 * another shape than the preferred one's, which the monitor stretches
	 * (FnlAspect); `tv_timed`, the TV timings an HDMI sink that does not
	 * say it underscans them overscans (FnlOverscan); and `pc_ok`, those of
	 * them whose computer timing, in `pc`, is inside the range the EDID
	 * declares; and `rate_off`, those at a refresh not the panel's own
	 * (FnlRates). The preferred mode is in none of them. `shape_far` is
	 * those whose grown frame would be past KMS_SIDE_MAX or KMS_AREA_MAX:
	 * shown as they are rather than made to allocate a frame nothing holds. */
	uint32_t     shape_off, shape_far, tv_timed, pc_ok, rate_off;
	struct drm_mode_modeinfo pc[KMS_MAX_MODES];
} KmsOutput;

/* The dumb buffers of one mode's size, two and a third where the hold wants
 * one (scan_third()), still called a pair: the copy path's scanout, and the
 * backend's own frame on an output a driver let go (kms_scanout_take()).
 * Shown one while another is written. */
#define KMS_SCAN_BUFS 3
typedef struct {
	uint32_t      handle[KMS_SCAN_BUFS], fb[KMS_SCAN_BUFS];
	unsigned char *map[KMS_SCAN_BUFS];
	size_t        size;
	uint32_t      pitch;
	/* DRM's fourcc of every buffer of the pair: XRGB8888, or XRGB2101010
	 * where the frame is a 10-bit PQ one (scan_fourcc()). */
	uint32_t      fourcc;
	int           w, h;
	/* Which pair this is, never 0 and never another of the window's: what
	 * a device that imported its buffers keys them by (kms_scan_direct()),
	 * a pair kept for another size travelling with its own. */
	uint32_t      gen;
} KmsScan;

/* A CRTC as the open found it -- what it showed, the console as a rule,
 * and at which mode -- set back at close before this file's framebuffers
 * go (crtcs_restore()). `conns` is every connector the open found on it,
 * `connector_id` first: a console cloned onto two outputs of one CRTC. */
typedef struct {
	uint32_t connector_id, crtc_id, fb_id;
	uint32_t conns[KMS_MAX_OUTPUTS];
	int      nconn;
	bool     mode_valid;
	struct drm_mode_modeinfo mode;
} KmsCrtcSaved;

/* A selection: an output and one of its modes, as one word, so the two
 * threads never read the one without the other. */
#define KMS_SEL(o, m)   ((int)((unsigned)(o) << 8 | (unsigned)(m)))
#define KMS_SEL_OUT(s)  ((int)((unsigned)(s) >> 8))
#define KMS_SEL_MODE(s) ((int)((unsigned)(s) & 0xffu))

/* Devices read at once. A laptop has five or six -- the keyboard, the pad,
 * the lid and power buttons, which are dropped at open -- and the harness
 * adds two. */
#define KMS_MAX_INPUTS 32

/* What a device is to this backend; one device can be more than one. */
enum {
	KMS_KEYBOARD = 1u << 0,
	KMS_MOUSE    = 1u << 1,     /* relative motion */
	KMS_PAD      = 1u << 2,     /* a touchpad: absolute, read as relative */
	KMS_TABLET   = 1u << 3,     /* absolute, mapped onto the output */
	KMS_PEN      = 1u << 4,     /* a tablet with a pen (BTN_TOOL_PEN) */
	KMS_TOUCH    = 1u << 5,     /* a touchscreen: direct, with BTN_TOUCH */
	KMS_KEYS     = 1u << 6,     /* the speaker keys, and no letters */
};

/* A touchscreen's contacts read at once, protocol B's slots by index: ten
 * fingers. A slot past them is not read, and its contact is never seen. */
#define KMS_TOUCH_SLOTS 10

/* A contact as the caller has it (KmsTouch::state): none; posted down and
 * not yet ended; or still down on the device and no longer the caller's --
 * a palm, a window gone, a contact already down when the device was
 * opened -- whose events are dropped until its tracking id ends. */
enum { KMS_TOUCH_NONE, KMS_TOUCH_LIVE, KMS_TOUCH_DEAD };

/* One slot of a touchscreen. The device's half is what its reports leave
 * there, kept across contacts: the kernel sends only what changed, so a new
 * contact where the last one lifted sends no position at all. */
typedef struct {
	int      id;                /* the tracking id, -1 for no contact */
	int      x, y, pressure, tool;
	bool     moved;             /* x, y or pressure since the last report */
	/* The caller's half: KMS_TOUCH_*, the tracking id that state is for
	 * (a new id in the slot is another contact), whether the contact is
	 * also the pointer, and the window it landed in and its place there in
	 * points, as last posted. */
	uint8_t  state;
	bool     pointer;
	int      said_id;
	App     *win;
	double   x_pt, y_pt;
} KmsTouch;

/* An axis beside the two a device is placed by, from EVIOCGABS, and its
 * value as the reports leave it. */
typedef struct {
	bool     has;
	int      min, max, res, value;
} KmsAxis;

typedef struct {
	int      fd;
	unsigned kind;
	char     node[16];          /* "event7", which is what inotify names */
	/* The axes of an absolute device, from EVIOCGABS: a multi-touch
	 * screen's are its slots' (ABS_MT_POSITION_X and _Y), not the
	 * single-touch pair the kernel emulates beside them. */
	int      x_min, x_max, y_min, y_max;
	int      x_res, y_res;      /* units per millimetre, 0 for unknown */
	/* Pressure: a pen's ABS_PRESSURE, a touchscreen's ABS_MT_PRESSURE or,
	 * with no slots, its ABS_PRESSURE. A pen's tilt. */
	KmsAxis  pres, tilt_x, tilt_y;
	/* A touchscreen (KMS_TOUCH): whether it reports protocol B's slots
	 * (`mt`) and their tool type, how many of them are read, the one its
	 * reports now address, and the first FnlTouchEvent id of its own, so
	 * that two screens' contacts in one window are never one id. Without
	 * slots its one contact is slot 0, down while BTN_TOUCH is. */
	bool     mt, mt_tool;
	int      slots, slot, touch_base;
	KmsTouch touch[KMS_TOUCH_SLOTS];
	/* A pen (KMS_PEN): the tools in range, a bit each from BTN_TOOL_PEN
	 * to BTN_TOOL_LENS; FNL_PEN_TIP and the barrels, held; the flags last
	 * posted; and whether the report changed a reading. `pen_win` is the
	 * window told the pen is in range, NULL for none: told it left when the
	 * readings go to another (pen_post()) or the window closes. */
	uint8_t  pen_tools;
	uint32_t pen_keys, pen_said;
	bool     pen_new;
	App     *pen_win;
	/* Between two SYN_REPORTs: the motion that report carries, and for an
	 * absolute device the axes it moved. */
	double   dx, dy;
	int      ax, ay;
	bool     ax_new, ay_new;
	/* A tablet's tool leaving proximity in this report, and the axes the
	 * report before it left: the kernel's wacom driver puts both axes at 0
	 * in the report the pen leaves in, which is no place the pen was. */
	bool     tool_out;
	int      rep_ax, rep_ay;
	/* A pad's finger, or a captured tablet's report: where it was at the
	 * last, in the device's units, while there is one. */
	bool     touching, have_last;
	/* A direct device's BTN_TOUCH, held to its report's end so that the
	 * press goes where the report put the pointer (touch_flush()), and its
	 * buttons with it, a bit each by FnlButton: `btn_owed` those changed
	 * in the report, `btn_down` which of them are down. */
	bool     touch_owed, touch_value;
	uint32_t touch_ms;
	uint8_t  btn_owed, btn_down;
	uint32_t btn_ms;
	int      last_x, last_y;
	/* SYN_DROPPED: everything to the next SYN_REPORT is a partial report. */
	bool     dropped;
	/* The buttons this device holds down, a bit each by FnlButton: what a
	 * press, a release, a resync and the device's removal are counted
	 * against, so that one device's drop or unplug releases its own
	 * presses and not another's, and a press already counted -- read by
	 * the resync and then met again in the same batch, or the kernel's
	 * repeat of a held button -- is not posted twice. */
	uint32_t buttons;
	/* And its keys, a bit each by evdev code, for the same reasons: a key
	 * held on two keyboards is one press until both let go (on_key()), and
	 * one going away leaves what the others hold (keys_reseed()). */
	uint8_t  keys[BTN_MISC / 8];
	/* A keyboard with lights of its own (EV_LED), the only kind told the
	 * locks (leds_write_to()). */
	bool     lights;
} KmsInput;

/* A /dev/input node as it was found: its name, device number and change
 * time, so that one made anew under the same name is another. */
typedef struct {
	char     node[16];
	uint64_t rdev;
	int64_t  ctime_ns;
} KmsNodeSeen;

/* The cursor's shapes; see kms.c. KMS_GLYPH_IMAGE is fnl_set_cursor_image()'s
 * picture, a buffer like the others' but made again for each image. */
typedef enum {
	KMS_GLYPH_ARROW, KMS_GLYPH_IBEAM, KMS_GLYPH_CROSS, KMS_GLYPH_IMAGE,
	KMS_GLYPH_COUNT,
	KMS_GLYPH_NONE = KMS_GLYPH_COUNT,
	KMS_GLYPH_UNSET
} KmsGlyph;

/* What the host owns, beside the windows: the card and the outputs the open
 * found on it, the kernel sockets (uevent, inotify), the one event loop, and
 * the one input set with the layout read from the console. One card is a
 * process's -- DRM_IOCTL_SET_MASTER succeeds for one holder -- and one
 * keyboard and pointer are the seat's, so these belong to the host and a
 * window borrows them. The window's own -- its selection, its cursor plane,
 * its scanout -- is in BackendState. See DESIGN *A second window*. */
struct BackendHostState {
	/* The card and its outputs, read at open, and a slot more for each monitor
	 * plugged in after (outputs_rescan()). [any] after that: the bridge reads
	 * them on the render thread while building a surface, and a slot published
	 * is not written again but for KmsOutput::hdr. card_fd is master, and what
	 * the bridge
	 * lends Vulkan is a lease of the window's output made on it
	 * (kms_lease_make()), or where none is made a dup of it. */
	int          card_fd, card_index;
	/* The program's own VT, put in graphics mode while the card is ours,
	 * or -1 (console_quiet()). */
	int          vt_fd;
	KmsOutput    outputs[KMS_MAX_OUTPUTS];
	/* The card's atomic state -- the CRTCs, their primary planes and the
	 * properties a commit names -- where the driver took the atomic client
	 * capability, and NULL where it did not, so every mode set, flip and
	 * darkening then goes by the legacy ioctls (kms_atomic.c). One card a
	 * process, so it lives as long as the host. */
	struct KmsAtomic *atomic;
	/* How many slots are published: [any], written by the pump alone and
	 * only after the slot it counts is filled. outputs_gone is the slots
	 * whose monitor is unplugged, a bit each, likewise. */
	FnlAtomicU32 output_count;
	FnlAtomicU32 outputs_gone;
	/* Every CRTC the open found lit, read once there and given back at
	 * close. */
	KmsCrtcSaved saved[KMS_MAX_OUTPUTS];
	int          saved_count;
	/* The kernel's uevents, for a monitor plugged or unplugged; -1 where the
	 * socket would not open, and outputs are then those of the open. */
	int          uevent_fd;
	bool         slots_warned;
	/* [render] A lease refused, said once (kms_lease_make()). */
	bool         lease_said;
	/* Outputs whose monitor left within KMS_AWAY_S, or KMS_AWAY_LIT_S for
	 * the one the window was on, a bit each: still listed and not gone,
	 * each with the time on now_seconds()'s clock at which it is
	 * (outputs_rescan()). An output asked for while away is `away_owed`,
	 * -1 for none, and the window moves there when it is back. */
	FnlAtomicU32 outputs_away;
	double       away_until[KMS_MAX_OUTPUTS];
	double       away_at[KMS_MAX_OUTPUTS]; /* when each last left, 0: never */
	/* Of those, the ones away for answering with other modes while still
	 * connected, a bit each, the pump's alone: settled only at their time's
	 * end, and back with their own modes not set again, since nothing went
	 * dark. */
	uint32_t     away_changed;
	/* Outputs whose monitor gave a shorter EDID than it had, which says
	 * otherwise of HDR, a bit each, and when each is asked again: a setting
	 * says so still, and a monitor waking no longer (output_hdr_look()). The
	 * pump's alone. */
	uint32_t     hdr_short;
	double       hdr_ask[KMS_MAX_OUTPUTS];
	int          away_owed;
	App         *away_owed_app;  /* the window that asked for it */
	bool         away_said;

	/* The displays asked what they are, on a thread of its own: a probe
	 * lasts as long as the display takes to answer, which is a hostile or
	 * a broken one's to choose, and the pump's input would wait with it.
	 * `probe_ids` is written before the thread starts and read by it alone
	 * then; `probe_done` is the thread's last write before it wakes the
	 * pump, which joins it and runs outputs_rescan() on the kernel's
	 * answer. A request while one runs is merged in the owed fields. The
	 * pump's alone, but for those two. */
	FnlThread    probe_thread;
	bool         probe_started;
	FnlAtomicBool probe_done;
	uint32_t     probe_ids[KMS_MAX_CONNECTORS];
	int          probe_n;
	uint32_t     probe_named[8];
	int          probe_nn;
	bool         probe_owed;
	uint32_t     owed_named[8];
	int          owed_nn;

	LoopWake     wake;
	Loop         loop;
	/* /dev/input's watch where the system has inotify; -1 where it has
	 * none, and the inputs are then rescanned on rescan_due. */
	int          inotify_fd;
	/* devd's socket, where the system has no inotify (FreeBSD): its
	 * notices of nodes made and of DRM's hotplugs say when to look again
	 * (devd_read()). -1 where devd would not answer, or has gone. */
	int          devd_fd;
	/* The next rescan of outputs and inputs, on now_seconds()'s clock:
	 * FreeBSD has no netlink uevent and no inotify, so a monitor or a
	 * keyboard that comes or goes is found by looking again -- every
	 * KMS_RESCAN_S without devd, and with it once after a node is made --
	 * and so are the outputs on a Linux whose uevent socket could not be
	 * had (uevent_none()). 0 for none owed. */
	double       rescan_due;
	/* The connectors' state as it was read before the last full rescan,
	 * hashed without a probe (connectors_sig()): a look that finds it the
	 * same reads no connector afresh, where each read is a probe of the
	 * monitor -- DDC on the bus -- on the thread that reads input. 0 for
	 * none. `sig_edid` and `sig_link` are the ids of the two properties it
	 * reads by value, asked once (`sig_props_read`). */
	uint64_t     conn_sig;
	uint32_t     sig_edid, sig_link;
	bool         sig_props_read;
	/* The /dev/input nodes opened and found to be nothing this backend
	 * reads, each with its device number and change time, so a rescan does
	 * not open them again; a node made anew under the same name has another
	 * change time. One refused for its permissions is not kept: its group
	 * may yet be set. */
	KmsNodeSeen  not_inputs[KMS_MAX_INPUTS];
	int          not_input_count;
	/* And the keyboards whose grab was refused, as they were when it was
	 * said: each is tried again at every scan, since the program holding
	 * it may let it go, and said once. */
	KmsNodeSeen  grab_said[KMS_MAX_INPUTS];
	int          grab_said_count;

	/* The output the host's open ranked first, the one a window opens on
	 * until a move says otherwise: the host's open runs before any window
	 * exists, so it cannot set the window's selection itself. */
	int          first_output;

	/* The window that has the keyboard and the pointer, and the pointer in
	 * the desktop the windows make -- laid left to right, each at its
	 * output's mode. One seat, one pointer: the window under the pointer is
	 * the one the keyboard goes to (DESIGN *A second window*), and a window
	 * whose output is gone is in none of it. The pump's thread owns these.
	 * `focus` is NULL with no window open, and stays on a window off the
	 * desktop where no other is on it (focus_on_screen()). */
	App    *focus;
	double  gx, gy;

	/* [main] The window whose App::clip_out a paste is, or NULL. */
	App    *clip_owner;

	/* The window the Vulkan display path has taken an output for, or NULL:
	 * the direct-scanout display is one window's at a time, since a second
	 * acquire of a display on the one descriptor is Mesa's to get wrong (it
	 * caches a plane per connector) and has faulted anv. A window that finds
	 * it taken draws by the copy path instead (surface_kms.c). */
	FnlAtomicPtr display_owner;
	/* Whether display_owner's driver holds a duplicate of card_fd rather
	 * than a lease (display_lend() in surface_kms.c): one open file, one
	 * event queue, which the driver's thread reads. Another window's copy
	 * path neither flips nor sets a mode while it does (kms_scan_begin()). */
	FnlAtomicBool display_lent;

	/* A second window exists, so the direct-scanout display cannot be shared:
	 * every window draws by the copy path and the backend flips its frames
	 * (kms_window_open(), and surface_kms.c letting a held display go). */
	FnlAtomicBool force_copy;

	/* The page-flip bookkeeping's. One event queue on the node is read by
	 * whichever window's render thread comes to it, so flip_complete() may
	 * clear the flag a window's own thread is waiting on; this holds each
	 * window's flip_pending, flip_index and flip_token between
	 * the store and the use, and makes the give-up and the completion that
	 * was late for it one decision. */
	FnlMutex flip_lock;
	/* The last token a flip was submitted with (BackendState::flip_token),
	 * under flip_lock. Never zero once taken. */
	uint64_t flip_token_last;

	/* The windows whose flips this host routes (BackendState::flip_next):
	 * the event names a window by its token (flip_token), and the walk is a
	 * render thread's, where Host::windows -- the main thread's alone --
	 * could be freed under it. Linked at a window's open and unlinked at
	 * its close, under flip_lock, before its state is freed. */
	struct BackendState *flip_windows;

	/* The node's event queue, and the poll-and-read that takes events off
	 * it: two windows' render threads wait on the one descriptor, and a
	 * completion one thread's read takes is routed by flip_complete() to
	 * whichever window it names -- but a read begun after another thread
	 * has drained the queue blocks on the blocking descriptor with nothing
	 * left to wake it. So a poll and the read it licenses are one thread's
	 * at a time. crtc_lock holds before this one, and this one before
	 * flip_lock. */
	FnlMutex ev_lock;

	/* The mode sets' one hand: a CRTC is chosen (scan_crtc_pick()) and set
	 * under this, so a second window cannot choose the CRTC this one is
	 * about to bind, nor darken one it has just bound. Holds before
	 * flip_lock and KmsAtomic::lock, never after either. */
	FnlMutex crtc_lock;
	/* The mode sets waiting to go in one commit (set_join()), each on the
	 * stack of the thread whose set it is, which waits under crtc_lock
	 * until a commit has taken it. Under crtc_lock. */
	struct KmsSetJoin *set_joins[KMS_SET_JOIN_MAX];
	int                set_join_n;
	/* set_join_n as it was last written, for a look without the lock: a
	 * frame given up wakes the gatherers only where there are some
	 * (kms_scan_begin()). */
	FnlAtomicU32       set_joining;
	/* The card's CRTCs as GETRESOURCES lists them, read once as the card is
	 * taken: a card's CRTCs are fixed for its life, where its connectors
	 * are not. Written before any window opens and read only after. */
	uint32_t crtc_ids[KMS_MAX_CRTCS];
	uint32_t crtc_count;
	/* The outputs the windows hold, a bit each: each window's sel_want,
	 * kept by the main thread when a selection is adopted and at a window's
	 * open and close. Every thread reads it -- the titlebar's lists are
	 * drawn on the render thread, and fnl_output_count() and
	 * fnl_output_name_at() are [any] -- where Host::windows is the main
	 * thread's alone to walk. */
	FnlAtomicU32 outputs_held;

	KmsInput     inputs[KMS_MAX_INPUTS];
	int          input_count;
	/* The next of them to close at the host's close, shared by the threads
	 * that close them side by side (inputs_close_begin()): the release of
	 * a device is a probe of its own, and they were 44 to 48 ms in series
	 * for this laptop's twelve. */
	FnlAtomicU32 close_next;

	/* The layout, and the keys down by evdev code: the modifiers are worked
	 * out from these, since nobody sends them. KEY_MAX is 0x2ff. Every
	 * keyboard's keys together (KmsInput::keys), one seat's, so these are
	 * the host's even though what they type goes to the window that has the
	 * keyboard. */
	Keymap       keymap;
	KeyCompose   compose;
	uint8_t      down[KEY_CNT / 8]; /* a bit a key, by evdev code */
	bool         caps_on, num_on, leds_known;
	/* The locks as the console had them, read with leds_known: its keyboard
	 * handler saw none of the toggles here, the keys being grabbed, and is
	 * what types once the program ends, so its lights are put back at the
	 * close. */
	bool         console_caps, console_num;
	/* The modifier role of each key (kms.c's ROLE_*), by evdev code, in each
	 * group: the layout's keysyms say which key is Shift, Caps Lock, AltGr
	 * and so on, group by group ("us,de" puts ISO_Level3_Shift in the
	 * second alone). Built with the keymap. */
	uint8_t      role[KEYMAP_GROUPS][KEYMAP_CODES];
	/* The group typed in, of the groups the layout fills, kept here as the
	 * locks are: a layout of "de,us" is two, switched by its group keys
	 * (keymap_group_key()). And each group's layout as the log names it. */
	unsigned     group, groups;
	char         group_name[KEYMAP_GROUPS][48];
};

/* [main], the pump's thread, unless tagged otherwise. */
struct BackendState {
	/* The host's card, outputs, event loop and inputs, which this window's
	 * selection and scanout are drawn on. */
	struct BackendHostState *host;

	/* Whether this window's open turned the host's copy path on: a creation
	 * that fails before the window joins the registry gives it back, so the
	 * windows already open are left as they were (kms_window_close()). */
	bool force_copy_set;

	/* Bumped by the pump when the output the window is on comes back, and by
	 * the render thread at a move to another GPU: the copy path's next frame
	 * sets the mode afresh (scan_resets_seen). An atomic add: with a load
	 * and a store, a bump the frame read between another's two halves is
	 * stored over, and that reset is lost. */
	FnlAtomicU32 scan_resets;

	/* The selection the window is, and its frame's figures: what is
	 * published, what the pointer is bounded by -- the mode's size, or the
	 * panel's shape grown from it where the frame is squeezed into the mode
	 * (kms_sel_frame()). disp_w and disp_h are the mode's own, which the
	 * cursor plane is placed in. */
	int          out_cur, mode_cur;
	int          mode_w, mode_h;    /* pixels */
	int          disp_w, disp_h;    /* pixels */
	unsigned int refresh_mhz;

	/* [any] The window's FnlAspect, FnlOverscan and FnlRates as the pump
	 * last spent them (kms_set_fit()): what the render thread sets a mode
	 * by, so it is the pump's copy and not App's, which a caller may store
	 * between the pump publishing a size and the render thread making the
	 * pair. */
	FnlAtomicU32 aspect, overscan, rates;
	/* [render writes] The modes, a bit each by output, whose squeeze or
	 * whose computer timing the driver refused (scan_set_fit()): shown as
	 * FNL_ASPECT_STRETCH and at the TV timing from then on. The squeeze's
	 * wakes the pump, which publishes the mode's size (sel_refused_seen()). */
	FnlAtomicU32 fit_refused[KMS_MAX_OUTPUTS];
	FnlAtomicU32 pc_refused[KMS_MAX_OUTPUTS];

	/* Between the two threads, a selection handed over and its answer. The
	 * pump writes sel_want, what the render thread is to put on screen; the
	 * render thread writes the rest -- the last selection that showed, the
	 * modes that would not, a bit each, and the outputs that would not --
	 * and wakes the pump, which then goes back to the one that did
	 * (sel_refused_seen()). One writer each, but for a mark the pump takes
	 * back where the monitor had left (refused_clear()). */
	FnlAtomicU32 sel_want;
	FnlAtomicU32 sel_good;
	FnlAtomicU32 modes_refused[KMS_MAX_OUTPUTS];
	FnlAtomicU32 outputs_refused;
	/* [main] How often the move asked for last has come back because its
	 * monitor left as it was lit (KMS_DROP_TRIES), and the look at the
	 * output's monitor while a probe thread answers it (output_dropped()). */
	int          drop_tries;
	bool         drop_waiting, drop_recheck;
	/* [render] The output whose display the bridge holds (-1 for none yet),
	 * the selection the display surface was last made for (-1), and the
	 * presents there had been then: no present since, on two surfaces
	 * running, is how a mode that would not show is told when the surface
	 * is made again. */
	int          disp_out;
	int          surf_sel;
	uint64_t     surf_presents;
	int          surf_unshown;      /* surfaces running for it, none shown */
	/* [render] The CRTC leased with the output last (kms_lease_make()). */
	uint32_t     lease_crtc;
	/* [render] The primary plane's source the copy path's last set gave it,
	 * 0 before one: a squeezed set leaves a source smaller than the mode,
	 * which a display handed back would flip its full frames into
	 * (kms_lease_shows()). */
	int          set_src_w, set_src_h;

	/* The pointer, in pixels of the output. */
	double       ptr_x, ptr_y;
	bool         captured;

	/* The cursor plane: one dumb buffer per glyph, made when first shown,
	 * and the framebuffer an atomic commit puts it on the cursor plane
	 * through (the legacy cursor ioctl took the handle and wrapped it
	 * itself). */
	uint32_t     cursor_w, cursor_h;
	uint32_t     glyph_handle[KMS_GLYPH_COUNT];
	uint32_t     glyph_fb[KMS_GLYPH_COUNT];
	KmsGlyph     glyph_shown;
	/* The console's restore took the pointer off with it at the window's
	 * close (crtcs_restore()): nothing shows or hides one after. */
	bool         cursor_dropped;
	/* KMS_GLYPH_IMAGE's: the App::cursor_image_gen its buffer was made
	 * from, and the one whose buffer could not be made (not asked again);
	 * its hot spot inside the plane, which a crop moves; and whether the
	 * plane still shows the image before it. The buffer it replaced waits
	 * in image_old_* until the plane shows another: removing a framebuffer
	 * a plane is scanning out switches the plane off. */
	uint32_t     image_gen, image_failed_gen;
	int          image_hot_x, image_hot_y;
	bool         image_stale, image_crop_said;
	uint32_t     image_old_handle, image_old_fb;
	/* The CRTC driving the output now, as the kernel says, 0 until it says
	 * one; the CRTC the cursor was last set on; and how many more times to
	 * look for the first, after a switch (cursor_recheck()). The recheck
	 * counts on CURSOR_RECHECK_MS's clock rather than on pump turns, so a
	 * caller pumping fast does not spend the budget before the mode set;
	 * cursor_probe_at is the same bound on the lookup a motion report
	 * makes while no CRTC is known. */
	uint32_t     cursor_crtc, cursor_on;
	int          cursor_recheck;
	double       cursor_recheck_at, cursor_probe_at;
	int          cursor_at_x, cursor_at_y;
	/* Whether the cursor was refused, and the CRTC it was refused on: the
	 * refusal is that output's -- a move to another asks it afresh -- and
	 * one at a move is the render thread's mode set having just switched
	 * this one off, not the output's last word. */
	bool         cursor_warned;
	uint32_t     cursor_warned_crtc;
	/* Whether the CRTC the cursor drives is lit (a mode and a framebuffer on
	 * its plane). Checked once when the CRTC is known or rechecked, not per
	 * motion: a GETCRTC on every mouse move is a kernel ioctl that would
	 * block the pump behind the render thread's mode set. */
	bool         cursor_lit;
	/* The CRTC cursor_lit was read for: 0 until one is, so a change of CRTC
	 * re-reads it, and cursor_recheck() zeroes it to force the re-read. */
	uint32_t     cursor_lit_for;
	/* Whether the cursor is the legacy ioctl's: set once an atomic cursor
	 * commit was refused again and again, and it stays there while the
	 * cursor is on that CRTC. */
	bool         cursor_legacy;
	/* Commits refused one after another with nothing taken: a refusal at a
	 * move is a CRTC the render thread had switched off a moment before, and
	 * one is no reason to give the plane up for good. */
	int          cursor_refused;
	/* The CRTC cursor_legacy, cursor_refused and cursor_move_refused were
	 * found on, 0 before one: another starts them afresh. */
	uint32_t     cursor_refused_for;
	/* The one line naming the atomic cursor plane, said at the first shape. */
	bool         cursor_atomic_said;
	/* The cursor's moves, sent by a thread of their own (kms.c's
	 * cursor_mover()): a move the driver makes wait for a vblank -- a
	 * synchronous commit always, the legacy MOVE where the driver will not
	 * take it asynchronously -- sits out a frame, and the pump that waited on
	 * it read no key meanwhile, and fell a frame further behind a 1 kHz mouse
	 * with every report. The pump posts the newest place and goes on, so moves
	 * coalesce; every commit that is not a move quiesces the thread first, so
	 * the two are never in flight together. `mv_legacy` is how the move goes
	 * (the MOVE ioctl, or the synchronous atomic commit). `mv_failed` is the
	 * thread's refusal, said to the pump, which sends the shape afresh;
	 * `mv_move_refused` says it was the MOVE ioctl's, with `mv_errno`.
	 * `mv_sent_at` is when the last move went, which spaces the next
	 * (CURSOR_MOVE_GAP_S); `mv_asleep` that the thread waits for work, the
	 * only wait a post has to wake it from. */
	FnlThread    mv_thread;
	FnlMutex     mv_lock;
	FnlCond      mv_work, mv_idle;
	bool         mv_inited, mv_started, mv_has, mv_busy, mv_quit;
	/* The thread could not be started: the moves are sent inline for the
	 * window's life, not a thread asked for at every motion report. */
	bool         mv_unstartable;
	bool         mv_legacy, mv_asleep;
	double       mv_sent_at;
	bool         cursor_move_refused;
	uint32_t     mv_crtc, mv_fb, mv_w, mv_h;
	int          mv_x, mv_y;
	FnlAtomicBool mv_failed, mv_move_refused;
	FnlAtomicU32 mv_errno;

	/* [render] The copy path's scanout buffers
	 * (RendererState::present_copy): made at the first frame, shown one
	 * while another is written, and swapped by a page flip. `scan_set_owed`
	 * says the next frame sets the mode whichever is on the plane, and
	 * `scan_sel` is the selection they are the size of, -1 before the
	 * first. `scan_old` is the pair of the size before, held until the new
	 * one is on the plane: no framebuffer is removed while a plane shows it
	 * (scan_free()). */
	int          scan_sel;
	uint32_t     scan_resets_seen;
	/* [render] The CRTC the copy path's mode was last set on, 0 before the
	 * first set: the flips go there, and a set made on another darkens the
	 * CRTC left scanning out the retired pair. Written and read by the
	 * render thread alone. */
	uint32_t     scan_crtc;
	/* [render] The last KmsScan::gen given. */
	uint32_t     scan_gens;

	KmsScan      scan, scan_old;
	/* Pairs let go while a CRTC still showed one: an output gone dark keeps
	 * the backend's frame on its plane (kms_output_off(), DPMS). Freed once
	 * nothing shows them, and at close (scan_release()). */
	KmsScan      scan_parked[KMS_PARKED];
	/* `scan_front` is the buffer last set or flipped to, -1 for none, and
	 * `scan_prev` the one that flip took the place of, on the plane until it
	 * completes, -1 where none is. */
	int          scan_front, scan_prev;
	bool         scan_set_owed, flip_pending, scan_failed;
	/* [render] The display driver's swapchain is set aside and still on the
	 * output, and the descriptor lent it still read by its thread: the next
	 * mode set takes the output from its frame by a commit that waits for
	 * its vblank and asks for no event, which that thread would read as one
	 * of its own (kms_scan_quiet()). Cleared once a set is made. */
	bool         set_quiet;
	/* The console was given back already, ahead of the swapchain
	 * (kms_scanout_take()). */
	bool         console_given;
	/* When scan_failed last gave up, and whether the refusal was already
	 * said: a retry after KMS_SCAN_RETRY_S is made silently, and the line is
	 * said again only once a frame has reached the output since. */
	double       scan_failed_at;
	bool         scan_said;
	/* The HDR_OUTPUT_METADATA blob the 10-bit pair's output was given, 0
	 * where none was, and whether the connector's HDR properties are set
	 * for it (scan_hdr_apply(), cleared when an 8-bit pair is shown). */
	uint32_t     hdr_blob;
	/* The output slot it was attached to, while hdr_set, -1 for none: a
	 * move to another output clears that one and tells the new one, rather
	 * than taking the old statement for this connector's. A slot, because
	 * the statement's property ids are the slot's cache. */
	int          hdr_out;
	bool         hdr_set;
	/* The peak it named, in cd/m²: made again where the output's moves. */
	unsigned     hdr_peak;
	/* The statement's properties owed to the next atomic set of connector
	 * `hdr_conn` (scan_hdr_apply(), scan_hdr_clear()), which carries them
	 * in its commit (KmsSetPart::conn_props): set alone, each is a commit
	 * of its own and a mode set where the driver makes one of them. Written
	 * alone where the set is legacy (hdr_flush()). */
	uint32_t     hdr_conn;
	uint32_t     hdr_props[KMS_SET_CONN_PROPS];
	uint64_t     hdr_vals[KMS_SET_CONN_PROPS];
	int          hdr_n;
	/* The pending flip: whether one is in flight, the frame it carries, when
	 * it was submitted (a wait without vsync gives a completion that never
	 * comes up once it is older than a vsync wait), and the token the flip
	 * was submitted with.
	 * All under BackendHostState::flip_lock: the event's user_data is the
	 * token (scan_flip()), taken fresh from the host's counter at each
	 * submit, so whichever thread reads the completion clears the right
	 * window's flag -- and a completion given up on (flip_give_up()) names
	 * a token no window holds any more, and is dropped, never taken for the
	 * next flip's. */
	uint64_t     flip_index;
	double       flip_at;
	uint64_t     flip_token;
	/* The pending completion is a mode set's (scan_set_fit()) that changes
	 * the timing, which the monitor syncs to again: its vblank is kept, and
	 * no frame is reported shown by it (crtc_timing_same()). */
	bool         flip_quiet;
	/* This window in the host's flip list, and the App a completion is
	 * reported to: the routing is a render thread's, so it walks the host's
	 * list under flip_lock rather than Host::windows (kms_window_open()
	 * links it, kms_window_close() unlinks it before the state is freed). */
	struct BackendState *flip_next;
	App                 *flip_app;
	/* A socket pair, non-blocking, polled beside the card in flip_wait() and
	 * written by flip_complete() when another window's thread routes this
	 * window's completion: that thread read the event off the card, so the
	 * card no longer wakes this one, which slept to its deadline -- 100 ms
	 * gaps, and half rates at vsync, with two windows on one card. -1 where
	 * the pair could not be made, and the card alone is polled. */
	int                  flip_wake[2];
	/* The CRTC the pending flip or set is on: one commit can set two CRTCs
	 * under one token (set_join()), and each CRTC's completion is its own
	 * window's. Under flip_lock, with the token. */
	uint32_t             flip_crtc;
	/* [any] A mode set is owed and this window's thread is on its way to it
	 * (kms_scan_begin()), so another window's set may wait for it and go in
	 * the same commit (set_join()); cleared once its set is made or
	 * refused. `set_coming_ms` is when it was said, on the frame clock in
	 * milliseconds (wrapping): a frame begun and never shown -- a failed
	 * present, a lost device, a window stopped -- says it for no set, and one
	 * said too long ago is not waited for (set_others_coming()). */
	FnlAtomicBool        set_coming;
	FnlAtomicU32         set_coming_ms;
	/* What set_join() waits on, under the host's crtc_lock: one waiter, this
	 * window's render thread, as FnlCond takes on every system. */
	FnlCond              set_wake;
	/* [render] Without vsync, a frame done well before the vblank is held in
	 * the back buffer rather than flipped, so that the one flipped is the
	 * newest that makes the vblank (scan_hold()). `scan_held` is the buffer
	 * it is in, -1 for none, of the pair `held_gen`, and `held_index` its
	 * frame.
	 * The loop's steps, each the last and the peak ([0] and [1], hold_fold()):
	 * `hold_lead` from a show to the next frame's buffer, `hold_work` from
	 * that to its show, and `hold_skip` from a frame's buffer not given --
	 * a frame drawn without its copy (scan_skip()) -- to the next one's;
	 * `hold_shown`, `hold_begun` and `hold_skipped` when the last of each
	 * began, 0 where the next is not measured. */
	int          scan_held;
	uint32_t     held_gen;
	/* The pair whose third buffer could not be made (scan_third()), 0 for
	 * none. */
	uint32_t     scan_third_refused;
	uint64_t     held_index;
	double       hold_lead[2], hold_work[2], hold_skip[2];
	double       hold_shown, hold_begun, hold_skipped;
	/* The kernel's stamp of the last vblank a flip completed at, on the
	 * frame clock; under BackendHostState::flip_lock, as flip_complete()
	 * writes it on whichever thread reads the event. `vb_est` is the end of
	 * a vblank as the stamps have it, the earliest of them carried forward
	 * by whole refreshes, and `vb_seen` the last stamp folded into it
	 * (scan_next_vblank()). Render thread. */
	double       flip_vblank;
	double       vb_est, vb_seen;
};

/* The refresh in millihertz, from the timings rather than the rounded
 * vrefresh: 60.01 Hz and 59.94 Hz are both "60" there. */
static inline unsigned int kms_refresh_mhz(const struct drm_mode_modeinfo *m)
{
	const uint64_t total = (uint64_t)m->htotal * m->vtotal;
	if (!total) {
		const uint64_t v = (uint64_t)m->vrefresh * 1000u;
		return v > 0xffffffffu ? 0u : (unsigned int)v;
	}
	uint64_t mhz = (uint64_t)m->clock * 1000000u / total;
	if (m->flags & DRM_MODE_FLAG_INTERLACE)
		mhz *= 2;
	if (m->flags & DRM_MODE_FLAG_DBLSCAN)
		mhz /= 2;
	if (m->vscan > 1)
		mhz /= m->vscan;
	/* A mode past any rate is no rate: 0, unknown, as X11's read leaves
	 * one it cannot use, rather than a wrapped figure the pacing believes. */
	return mhz > 0xffffffffu ? 0u : (unsigned int)mhz;
}

/* The output and the mode a selection names. */
static inline const KmsOutput *kms_out(const struct BackendState *p,
									   int sel)
{
	return &p->host->outputs[KMS_SEL_OUT(sel)];
}

static inline const struct drm_mode_modeinfo *
kms_sel_mode(const struct BackendState *p, int sel)
{
	return &p->host->outputs[KMS_SEL_OUT(sel)].modes[KMS_SEL_MODE(sel)];
}

/* Whether the window shows selection `sel` squeezed: FNL_ASPECT_SQUEEZE, a
 * mode of another shape than the panel's, and a driver that has not
 * refused it. */
static inline bool kms_sel_squeezed(const struct BackendState *p, int sel)
{
	const int o = KMS_SEL_OUT(sel), m = KMS_SEL_MODE(sel);
	return fnl_atomic_load_u32(&p->aspect) == (uint32_t)FNL_ASPECT_SQUEEZE &&
		   ((p->host->outputs[o].shape_off >> m) & 1u) &&
		   !((p->host->outputs[o].shape_far >> m) & 1u) &&
		   !((fnl_atomic_load_u32(&p->fit_refused[o]) >> m) & 1u);
}

/* The frame's size for selection `sel`, in pixels: the mode's, or where the
 * frame is squeezed, the panel's shape -- its preferred mode's -- grown
 * from it along one edge, never shrunk: 1365x768 for 1024x768 on a 16:9
 * panel, whose monitor stretches the mode back out by as much as the plane
 * squeezed the frame in. */
static inline void kms_sel_frame(const struct BackendState *p, int sel,
								 int *w, int *h)
{
	const struct drm_mode_modeinfo *m = kms_sel_mode(p, sel);
	*w = m->hdisplay;
	*h = m->vdisplay;
	if (!kms_sel_squeezed(p, sel))
		return;
	const KmsOutput *o = kms_out(p, sel);
	const uint64_t pw  = o->modes[o->mode_pref].hdisplay;
	const uint64_t ph  = o->modes[o->mode_pref].vdisplay;
	if (!pw || !ph)
		return;
	if ((uint64_t)*w * ph < (uint64_t)*h * pw)
		*w = (int)(((uint64_t)*h * pw + ph / 2u) / ph);
	else
		*h = (int)(((uint64_t)*w * ph + pw / 2u) / pw);
}

/* The timing selection `sel` is set at: the computer's in the TV timing's
 * place where FNL_OVERSCAN_PC_TIMING asks, the output overscans the TV one
 * and the driver has not refused it; the mode itself otherwise. Its size is
 * the mode's either way, and its refresh within a millihertz or two. */
static inline const struct drm_mode_modeinfo *
kms_sel_timing(const struct BackendState *p, int sel)
{
	const int o = KMS_SEL_OUT(sel), m = KMS_SEL_MODE(sel);
	const KmsOutput *out = &p->host->outputs[o];
	if (fnl_atomic_load_u32(&p->overscan) ==
			(uint32_t)FNL_OVERSCAN_PC_TIMING &&
		((out->pc_ok >> m) & 1u) &&
		!((fnl_atomic_load_u32(&p->pc_refused[o]) >> m) & 1u))
		return &out->pc[m];
	return &out->modes[m];
}

/* Whether selection `sel` wants the copy path whatever vsync asks: a frame
 * squeezed into the mode, or a timing not the connector's own, neither of
 * which a display surface can ask the kernel for. */
static inline bool kms_sel_fit_copy(const struct BackendState *p, int sel)
{
	return kms_sel_squeezed(p, sel) ||
		   kms_sel_timing(p, sel) != kms_sel_mode(p, sel);
}

/* Whether the window's choices leave mode `m` of output `o` out of the list
 * (FNL_ASPECT_NATIVE, FNL_OVERSCAN_DROP, FNL_RATES_NATIVE); never the
 * preferred mode, which no mask has. */
static inline bool kms_mode_hidden(const struct BackendState *p, int o,
								   int m)
{
	const KmsOutput *out = &p->host->outputs[o];
	return (fnl_atomic_load_u32(&p->aspect) ==
				(uint32_t)FNL_ASPECT_NATIVE &&
			((out->shape_off >> m) & 1u)) ||
		   (fnl_atomic_load_u32(&p->overscan) ==
				(uint32_t)FNL_OVERSCAN_DROP &&
			((out->tv_timed >> m) & 1u)) ||
		   (fnl_atomic_load_u32(&p->rates) == (uint32_t)FNL_RATES_NATIVE &&
			((out->rate_off >> m) & 1u));
}

/* A selection's size in pixels and refresh in millihertz, its connector and
 * its output's name: what the bridge needs of one, so that it names none of
 * DRM's types itself. */
static inline void kms_mode_size(const struct BackendState *p, int sel,
								 int *w, int *h, unsigned int *mhz)
{
	const struct drm_mode_modeinfo *m = kms_sel_mode(p, sel);
	*w = m->hdisplay;
	*h = m->vdisplay;
	*mhz = kms_refresh_mhz(m);
}

static inline uint32_t kms_connector(const struct BackendState *p, int sel)
{
	return kms_out(p, sel)->connector_id;
}

static inline const char *kms_name(const struct BackendState *p, int sel)
{
	return kms_out(p, sel)->name;
}

/* Whether a selection would not show: its output, or its mode on it. */
static inline bool kms_sel_is_refused(const struct BackendState *p, int sel)
{
	const int o = KMS_SEL_OUT(sel), m = KMS_SEL_MODE(sel);
	return ((fnl_atomic_load_u32(&p->outputs_refused) >> o) & 1u) ||
		   ((fnl_atomic_load_u32(&p->modes_refused[o]) >> m) & 1u);
}

/* [render] What to put on screen: the selection handed over, unless it
 * would not show, and then the last that did, until the pump hands that
 * over. */
static inline int kms_sel_to_show(const struct BackendState *p)
{
	const int want = (int)fnl_atomic_load_u32(&p->sel_want);
	return kms_sel_is_refused(p, want)
			   ? (int)fnl_atomic_load_u32(&p->sel_good) : want;
}

/* [render] In kms.c. A selection would not show -- its mode, or with
 * `whole` its output -- or did; and an output left behind, which shows the
 * console again or goes dark, unless the selection now shown has its CRTC. */
void kms_sel_refused(App *a, int sel, bool whole);
void kms_sel_shown(App *a, int sel);
void kms_output_off(App *a, int out, int shown, bool unbind);
/* [render] No colour statement on output `out`, which the display path is
 * about to show plain frames on: it makes none and takes none away. */
void kms_output_plain(App *a, int out);
void kms_scanout_take(App *a);
/* [render] A lease of output `out` for a display path's driver, in place of
 * a duplicate of the card's descriptor; the lessee's descriptor, or -1. */
int  kms_lease_make(App *a, int out);
/* [render] Whether selection `sel`'s output is still driven by the CRTC
 * leased with it last, at that selection's own timing. */
bool kms_lease_shows(App *a, int sel);
/* [render] Where selection `sel`'s mode stands among those a Vulkan display
 * lists alike -- its size, and the refresh `*vk_mhz` Vulkan gives it, which
 * counts no interlace -- in the kernel's order, which the display keeps;
 * -1 where the connector does not list it. */
int  kms_vk_mode_rank(const App *a, int sel, unsigned int *vk_mhz);
/* [render] The display driver's frame left on the output for the copy
 * path's first frame to replace by a quiet set (BackendState::set_quiet),
 * and whether that set is still owed. */
void kms_scan_quiet(App *a, bool on);
bool kms_scan_quiet_owed(const App *a);

/* Whether the output the copy path will scan out can take HDR, and the light
 * it says it has: the EDID's HDR static metadata block and the connector's
 * HDR_OUTPUT_METADATA property, as KmsOutput::hdr has them. `max_lum` is
 * cd/m², 0 where the EDID names none. */
bool kms_display_hdr(const App *a, unsigned *max_lum);

/* The copy path's frame written by the device into the scanout buffer it is
 * shown from, in place of a readback the CPU copies there
 * (FnlBackendVtbl::present_pixels): the buffer's pair and its layout --
 * `size` the buffer's bytes, which an import takes whole, `frame` the
 * frame's rows of them, which a copy writes, and `modifier` the format
 * modifier of its one plane, a dumb buffer's linear. */
typedef struct {
	uint32_t gen, pitch;
	size_t   size, frame;
	int      w, h;
	uint64_t modifier;
} KmsScanTarget;

/* [render] In kms.c. The buffer the next frame goes into, as
 * present_pixels() would choose it -- the pair made, the selection adopted,
 * the last flip waited out -- and nothing written: its slot, -1 where the
 * frame is to be dropped, as present_pixels() drops one, and -2 where the
 * pair is not XRGB8888, which a frame of BGRA8 is copied into unchanged and
 * no other is. kms_scan_dmabuf() is a slot's buffer as a dma-buf, the
 * caller's to close, or -1, and kms_scan_map() a mapping of it of the
 * caller's own, KmsScanTarget::size long and the caller's to unmap, or NULL:
 * either keeps the buffer while the caller holds it, after the backend has
 * let it go. kms_scan_direct_show() flips the slot once the device has
 * written it. */
int   kms_scan_direct(App *a, KmsScanTarget *t);
int   kms_scan_dmabuf(App *a, int slot);
void *kms_scan_map(App *a, int slot);
void  kms_scan_direct_show(App *a, int slot);

#endif /* FNL_KMS_STATE_H */
