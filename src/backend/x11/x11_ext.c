/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The X11 backend's extensions, encoded by hand, and what they are for: the
 * monitor list and the room a window has on it (RandR), the keyboard
 * (XKB), the counter a manager waits on before it shows a new size (SYNC),
 * when a frame reached the screen (Present, with the Generic Event
 * Extension its events need), and the touchscreen and the pen (XInput 2).
 *
 * None of them has a binding in core libxcb, so their requests are encoded
 * against xcbext.h, the interface those bindings are generated against.
 * Every one is *asked* and not assumed: a server without the extension, or
 * one that dislikes the encoding, answers a NULL that switches the feature
 * off and leaves the fallback in place.
 *
 * Requests are sent in one function and their replies taken in another, so a
 * caller can put several on the wire before it waits for any. Whatever is
 * sent must be taken, on every path: an uncollected reply is never freed.
 */

#include "core/app.h"

#include "backend/x11/x11_state.h"

#include <limits.h>
#include <string.h>

/* RandR's opcodes, and the RRSelectInput mask bits that mean a monitor
 * moved. */
#define RANDR_QUERY_VERSION   0
#define RANDR_SELECT_INPUT    4
#define RANDR_GET_MONITORS   42
#define RANDR_GET_CRTC_INFO  20
#define RANDR_GET_SCREEN_RESOURCES_CURRENT 25

#define RANDR_MODE_INTERLACE  0x0010u
#define RANDR_MODE_DOUBLESCAN 0x0020u
/* CRTCs asked about per read: more than a machine drives. */
#define CRTC_MAX 16

#define RANDR_NOTIFY_SCREEN_CHANGE 0x0001u
#define RANDR_NOTIFY_CRTC_CHANGE   0x0002u
#define RANDR_NOTIFY_OUTPUT_CHANGE 0x0004u

/* XKB's opcodes. */
#define XKB_USE_EXTENSION     0
#define XKB_SELECT_EVENTS     1
#define XKB_GET_STATE         4
#define XKB_GET_MAP           8
#define XKB_GET_NAMES        17
#define XKB_PER_CLIENT_FLAGS 21

/* The two events that mean the keymap is not what it was: a different
 * keyboard description altogether, and a change within the one in force. */
#define XKB_NEW_KEYBOARD_NOTIFY 0
#define XKB_MAP_NOTIFY          1
/* And the one that says another of its groups is active: selected for the
 * effective group alone, or every Shift would send one. */
#define XKB_STATE_NOTIFY        2
#define XKB_GROUP_STATE_MASK    (1u << 4)

/* SYNC's opcodes: just what _NET_WM_SYNC_REQUEST needs, a counter of our
 * own and setting it. */
#define SYNC_INITIALIZE       0
#define SYNC_CREATE_COUNTER   2
#define SYNC_SET_COUNTER      3
#define SYNC_QUERY_COUNTER    5
#define SYNC_DESTROY_COUNTER 6

/* The Generic Event Extension's and Present's: their versions, and the
 * completion of a present, selected on the window. A GenericEvent's core
 * type, which core xcb does not name. */
#define GE_QUERY_VERSION        0
#define PRESENT_QUERY_VERSION   0
#define PRESENT_SELECT_INPUT    3
#define PRESENT_COMPLETE_MASK   0x0002u
#define PRESENT_COMPLETE_NOTIFY 1
#define PRESENT_KIND_PIXMAP     0
#define PRESENT_MODE_SKIP       2
#define X11_GENERIC_EVENT       35

#define XKB_USE_CORE_KBD              0x0100
#define XKB_PCF_DETECTABLE_AUTOREPEAT 0x0001
#define XKB_KEY_NAMES_MASK            (1u << 9)
#define XKB_KEY_TYPES_MASK            (1u << 0)
#define XKB_KEY_SYMS_MASK             (1u << 1)

/* xcb_extension_t is mutable by design: libxcb caches the negotiated opcode in
 * global_id, so these cannot be const. */
static xcb_extension_t randr_ext = { "RANDR", 0 };
static xcb_extension_t xkb_ext   = { "XKEYBOARD", 0 };
static xcb_extension_t sync_ext  = { "SYNC", 0 };
static xcb_extension_t ge_ext    = { "Generic Event Extension", 0 };
static xcb_extension_t present_ext = { "Present", 0 };
static xcb_extension_t render_ext  = { "RENDER", 0 };
static xcb_extension_t xi_ext      = { "XInputExtension", 0 };

/* Asks whether the server has each without waiting for the answer, so it
 * arrives with whatever the caller collects next. */
void x11_ext_prefetch(struct BackendState *p)
{
	xcb_prefetch_extension_data(p->conn, &xkb_ext);
	xcb_prefetch_extension_data(p->conn, &randr_ext);
	xcb_prefetch_extension_data(p->conn, &sync_ext);
	xcb_prefetch_extension_data(p->conn, &ge_ext);
	xcb_prefetch_extension_data(p->conn, &present_ext);
	xcb_prefetch_extension_data(p->conn, &render_ext);
	xcb_prefetch_extension_data(p->conn, &xi_ext);
}

static bool ext_present(struct BackendState *p, xcb_extension_t *ext)
{
	const struct xcb_query_extension_reply_t *q =
		xcb_get_extension_data(p->conn, ext);
	return q && q->present;
}

/* Send one extension request; the sequence number to take its reply by, or 0
 * for a request that has none or was not sent.
 *
 * `payload` is everything after the four-byte header libxcb fills in, and its
 * length must be a multiple of four -- the assert at each call site is on the
 * payload struct.
 *
 * The two iovecs before the one handed over are libxcb's: xcbext.h says in as
 * many words that indices -1 and -2 of the array must be valid, which is why
 * this is a three-element array with the payload at the end. */
static unsigned int ext_send_flags(struct BackendState *p,
								   xcb_extension_t *ext, uint8_t opcode,
								   const void *payload, size_t bytes,
								   bool wants_reply, int flags)
{
	uint8_t buf[32];
	if (bytes + 4 > sizeof buf)
		return 0;
	memset(buf, 0, 4);              /* libxcb writes the opcodes and length */
	memcpy(buf + 4, payload, bytes);

	struct iovec vec[3];
	vec[2].iov_base = buf;
	vec[2].iov_len  = bytes + 4;

	const xcb_protocol_request_t req = {
		.count  = 1,
		.ext    = ext,
		.opcode = opcode,
		.isvoid = wants_reply ? 0u : 1u,
	};
	const unsigned int seq = xcb_send_request(p->conn, flags, vec + 2, &req);
	return wants_reply || (flags & XCB_REQUEST_CHECKED) ? seq : 0;
}

static unsigned int ext_send(struct BackendState *p, xcb_extension_t *ext,
							 uint8_t opcode, const void *payload,
							 size_t bytes, bool wants_reply)
{
	return ext_send_flags(p, ext, opcode, payload, bytes, wants_reply, 0);
}

/* The reply to ext_send(), which the caller frees. NULL on any error, which
 * is the answer. */
static void *ext_take(struct BackendState *p, unsigned int seq)
{
	if (!seq)
		return NULL;
	xcb_generic_error_t *err = NULL;
	void *reply = xcb_wait_for_reply(p->conn, seq, &err);
	free(err);
	return reply;
}

/* ---- RENDER ---------------------------------------------------------------
 *
 * fnl_set_cursor_image()'s picture as a cursor: an ARGB cursor is RENDER's
 * CreateCursor, made from a picture of a 32-bit pixmap, which core X has no
 * request for. Its format is looked up once, on the first image, so a
 * program that never sets one asks nothing. */
#define RENDER_QUERY_VERSION      0
#define RENDER_QUERY_PICT_FORMATS 1
#define RENDER_CREATE_PICTURE     4
#define RENDER_FREE_PICTURE       7
#define RENDER_CREATE_CURSOR      27

/* PICTFORMINFO as QueryPictFormats lays it out, after its 32-byte head. */
enum { PICTFORM_BYTES = 28 };

typedef struct {
	uint32_t cursor, picture;
	uint16_t x, y;
} RenderCreateCursor;
_Static_assert(sizeof(RenderCreateCursor) == 12,
			   "CreateCursor: cursor, source picture, hotspot");

bool x11_render_present(struct BackendState *p)
{
	return ext_present(p, &render_ext);
}

/* The direct a8r8g8b8 format, or 0 where the server has none or is older
 * than 0.5, the version that has CreateCursor. Both questions go out before
 * either answer is waited for. */
static uint32_t render_argb_format(struct BackendState *p)
{
	const uint32_t ver[2]      = { 0, 11 };
	const unsigned int ver_seq = ext_send(p, &render_ext, RENDER_QUERY_VERSION,
										  ver, sizeof ver, true);
	const unsigned int fmt_seq = ext_send(
		p, &render_ext, RENDER_QUERY_PICT_FORMATS, ver, 0, true);
	uint8_t *v = ext_take(p, ver_seq);
	uint8_t *f = ext_take(p, fmt_seq);
	uint32_t found = 0;
	uint32_t major = 0, minor = 0;
	if (v) {
		memcpy(&major, v + 8, 4);
		memcpy(&minor, v + 12, 4);
	}
	if (f && (major > 0 || minor >= 5)) {
		uint32_t words, count;
		memcpy(&words, f + 4, 4);
		memcpy(&count, f + 8, 4);
		/* The count is the server's: held to what the reply carries. */
		if (count > (size_t)words * 4u / PICTFORM_BYTES)
			count = 0;
		for (uint32_t i = 0; i < count && !found; i++) {
			const uint8_t *e = f + 32 + (size_t)i * PICTFORM_BYTES;
			uint16_t d[8];
			memcpy(d, e + 8, sizeof d);
			/* type Direct, depth 32; shift and mask per channel, red
			 * first and alpha last. */
			if (e[4] == 1 && e[5] == 32 && d[0] == 16 && d[1] == 0xff &&
				d[2] == 8 && d[3] == 0xff && d[4] == 0 && d[5] == 0xff &&
				d[6] == 24 && d[7] == 0xff)
				memcpy(&found, e, 4);
		}
	}
	free(v);
	free(f);
	return found;
}

/* The image as a cursor, or XCB_NONE where RENDER cannot make one. The
 * pixels go up in bands: a cursor at the largest size is more than one
 * request may carry on a server without BIG-REQUESTS. */
xcb_cursor_t x11_render_cursor(struct BackendState *p, const CursorImage *img)
{
	if (!p->render_asked) {
		p->render_asked = true;
		p->render_argb  = x11_render_present(p) &&
								 !FNL_FAULT("x11-no-cursor-image")
							 ? render_argb_format(p)
							 : 0;
		if (!p->render_argb)
			fnl_log(FNL_LOG_INFO, "X11: no RENDER cursor; a cursor image "
								  "is shown as the shape");
	}
	if (!p->render_argb)
		return XCB_NONE;

	const xcb_pixmap_t pix  = xcb_generate_id(p->conn);
	const xcb_gcontext_t gc = xcb_generate_id(p->conn);
	const uint32_t pic      = xcb_generate_id(p->conn);
	const xcb_cursor_t cur  = xcb_generate_id(p->conn);
	xcb_create_pixmap(p->conn, 32, pix, p->root, (uint16_t)img->w,
					  (uint16_t)img->h);
	xcb_create_gc(p->conn, gc, pix, 0, NULL);

	/* Z format is in the server's byte order, the words in the client's. */
	const bool swap =
		xcb_get_setup(p->conn)->image_byte_order != XCB_IMAGE_ORDER_LSB_FIRST;
	const int band = 16384 / img->w > 0 ? 16384 / img->w : 1;
	uint32_t *rows = malloc((size_t)img->w * (size_t)band * 4u);
	for (int y = 0; rows && y < img->h; y += band) {
		const int n      = img->h - y < band ? img->h - y : band;
		const size_t cnt = (size_t)img->w * (size_t)n;
		for (size_t i = 0; i < cnt; i++) {
			const uint32_t w = img->px[(size_t)y * (size_t)img->w + i];
			rows[i] = swap ? (w >> 24) | (w >> 8 & 0xff00u) |
								 (w << 8 & 0xff0000u) | (w << 24)
						   : w;
		}
		xcb_put_image(p->conn, XCB_IMAGE_FORMAT_Z_PIXMAP, pix, gc,
					  (uint16_t)img->w, (uint16_t)n, 0, (int16_t)y, 0, 32,
					  (uint32_t)(cnt * 4u), (const uint8_t *)rows);
	}
	bool drawn = rows != NULL;
	free(rows);
	xcb_free_gc(p->conn, gc);

	unsigned int created = 0;
	if (drawn) {
		const uint32_t mk[4] = { pic, pix, p->render_argb, 0 };
		ext_send(p, &render_ext, RENDER_CREATE_PICTURE, mk, sizeof mk, false);
		const RenderCreateCursor cc = { cur, pic, (uint16_t)img->hot_x,
										(uint16_t)img->hot_y };
		/* Checked, and answered: a server that refuses the cursor would
		 * otherwise be handed a resource that does not exist, and every
		 * ChangeWindowAttributes after it would error. One round trip,
		 * paid where an image is made, which is rare. */
		created = ext_send_flags(p, &render_ext, RENDER_CREATE_CURSOR,
								 &cc, sizeof cc, false, XCB_REQUEST_CHECKED);
		ext_send(p, &render_ext, RENDER_FREE_PICTURE, &pic, sizeof pic,
				 false);
	}
	xcb_free_pixmap(p->conn, pix);
	if (created) {
		const xcb_void_cookie_t ck = { created };
		xcb_generic_error_t *err   = xcb_request_check(p->conn, ck);
		if (err) {
			free(err);
			drawn = false;
		}
	}
	return drawn ? cur : XCB_NONE;
}

/* ---- SYNC -----------------------------------------------------------------
 *
 * _NET_WM_SYNC_REQUEST: a manager that resizes the window sends a value,
 * and waits to show the new size until the window's counter reaches it --
 * which this backend sets once the frame at that size has gone to the
 * server (x11.c, x11_flush()). An INT64 travels as its high word, signed,
 * then its low one. */
typedef struct {
	uint32_t counter;
	int32_t  hi;
	uint32_t lo;
} SyncCounterValue;
_Static_assert(sizeof(SyncCounterValue) == 12,
			   "CreateCounter and SetCounter: counter, INT64 value");

/* The counter, at open, or 0 without the extension. SyncInitialize first,
 * as the extension asks of a client; its reply says only the version and is
 * let go rather than waited for, so opening gains no round trip. The
 * extension's data was prefetched with the first batch, which has been
 * waited for by now. */
void x11_sync_open(struct BackendState *p)
{
	p->sync_counter = 0;
	if (!ext_present(p, &sync_ext))
		return;
	const struct { uint8_t major, minor, pad[2]; } init = { 3, 1, { 0, 0 } };
	_Static_assert(sizeof init == 4, "SyncInitialize: two versions, pad");
	const unsigned int seq = ext_send(p, &sync_ext, SYNC_INITIALIZE, &init,
									  sizeof init, true);
	if (seq)
		xcb_discard_reply(p->conn, seq);
	const uint32_t id = xcb_generate_id(p->conn);
	const SyncCounterValue cc = { id, 0, 0 };
	(void)ext_send(p, &sync_ext, SYNC_CREATE_COUNTER, &cc, sizeof cc, false);
	/* Confirmed before it is advertised, and behind the monitors' names so
	 * the confirmation adds no wait: a refused CreateCounter leaves an id
	 * the server knows nothing of, and the manager would wait on it for
	 * every resize. A BadCounter is the refusal -- there is no reply to
	 * read it in -- so a reply at all is the confirmation, and
	 * x11_ext_take() clears the counter when there is none. */
	/* The query names the counter and nothing else: SyncQueryCounter's
	 * request is its header and one CARD32 (sz_xSyncQueryCounterReq, 8
	 * bytes), where CreateCounter and SetCounter carry the value as well.
	 * Sent with the value struct the others take, the request was 16 bytes
	 * and the server answered BadLength -- the counter was never
	 * advertised, and no manager's resize waited for a frame. */
	const uint32_t q = id;
	p->sync_counter = id;
	p->sync_query   = ext_send(p, &sync_ext, SYNC_QUERY_COUNTER, &q, sizeof q,
							   true);
}

/* From the render thread, after a present: a write on the window's
 * connection, the crossing BackendState::conn allows. */
void x11_sync_set(struct BackendState *p, uint64_t value)
{
	if (!p->sync_counter)
		return;
	const SyncCounterValue sc = { p->sync_counter,
								  (int32_t)(uint32_t)(value >> 32),
								  (uint32_t)value };
	(void)ext_send(p, &sync_ext, SYNC_SET_COUNTER, &sc, sizeof sc, false);
}

/* ---- Present --------------------------------------------------------------
 *
 * The graphics API presents into the window on a connection of its own --
 * Mesa's X11 WSI by PresentPixmap -- and the server tells every
 * client that selected the window's completions about each, at the
 * display's microsecond (`ust`, CLOCK_MONOTONIC's on Linux, the frame
 * clock's) or as skipped for a later one. The serial is that connection's
 * and counts each swapchain's presents from 1, so a completion is the queued
 * frame of its number (BackendState::present_q, present_ord), and the oldest
 * for a presenter that counts otherwise. Both versions are asked first, as
 * Present and the Generic Event Extension ask of a client, and their replies
 * let go unwaited. */
void x11_present_open(struct BackendState *p)
{
	p->present_opcode = 0;
	if (!ext_present(p, &ge_ext) || !ext_present(p, &present_ext))
		return;
	const struct { uint16_t major, minor; } gev = { 1, 0 };
	_Static_assert(sizeof gev == 4, "GEQueryVersion: two CARD16");
	unsigned int seq = ext_send(p, &ge_ext, GE_QUERY_VERSION, &gev,
								sizeof gev, true);
	if (seq)
		xcb_discard_reply(p->conn, seq);
	const struct { uint32_t major, minor; } pv = { 1, 2 };
	_Static_assert(sizeof pv == 8, "PresentQueryVersion: two CARD32");
	seq = ext_send(p, &present_ext, PRESENT_QUERY_VERSION, &pv, sizeof pv,
				   true);
	if (seq)
		xcb_discard_reply(p->conn, seq);
	const struct { uint32_t eid, window, mask; } sel = {
		xcb_generate_id(p->conn), p->window, PRESENT_COMPLETE_MASK };
	_Static_assert(sizeof sel == 12, "PresentSelectInput: eid, window, mask");
	(void)ext_send(p, &present_ext, PRESENT_SELECT_INPUT, &sel, sizeof sel,
				   false);
	p->present_opcode =
		xcb_get_extension_data(p->conn, &present_ext)->major_opcode;
}

/* A completion of Present's, and the frame it answers stamped; true for any
 * event of Present's, which nothing else wants.
 *
 * The offsets are libxcb's in-memory layout, not the wire's. On the wire
 * xPresentCompleteNotify puts msc at 32, but libxcb appends the generic
 * event's body after the 36-byte xcb_generic_event_t (sizeof 36,
 * full_sequence at 32) and writes its synthesised full_sequence there -- so
 * every body field from byte 32 on lands 4 bytes further along. msc is
 * therefore at 36 in the buffer this reads: the generated
 * xcb_present_complete_notify_event_t is XCB_PACKED with full_sequence at
 * 32 and msc at 36. The fields in the 32-byte header -- evtype 8, kind 10,
 * mode 11, window 16, serial 20, ust 24 -- are unshifted. */
bool x11_present_event(App *a, const xcb_generic_event_t *ev)
{
	struct BackendState *p = a->backend_state;
	const uint8_t *b = (const uint8_t *)ev;
	if (!p->present_opcode ||
		(ev->response_type & (uint8_t)X11_EVENT_TYPE_MASK) !=
			X11_GENERIC_EVENT ||
		b[1] != p->present_opcode)
		return false;
	uint16_t evtype;
	uint32_t window, serial;
	uint64_t ust, msc;
	memcpy(&evtype, b + 8, sizeof evtype);
	memcpy(&window, b + 16, sizeof window);
	memcpy(&serial, b + 20, sizeof serial);
	memcpy(&ust, b + 24, sizeof ust);
	/* The body sits past the 32-byte generic header, and its length is the
	 * event's own (4-byte units). A completion is 40 bytes
	 * (presentproto.h's xPresentCompleteNotify): msc alone is past the
	 * header, so extra is 2, and libxcb lays msc down from byte 36 after
	 * its synthesised full_sequence -- 44 bytes in all. One shorter than
	 * that has no msc to read, and reading it would be past the allocation
	 * libxcb made. */
	uint32_t extra;
	memcpy(&extra, b + 4, sizeof extra);
	if (extra < 2)
		return true;
	memcpy(&msc, b + 36, sizeof msc);
	if (evtype != PRESENT_COMPLETE_NOTIFY || b[10] != PRESENT_KIND_PIXMAP ||
		window != p->window)
		return true;

	bool have = false;
	uint64_t index = 0;
	double pushed = 0.0;
	int dropped = 0;
	fnl_mutex_lock(&p->present_lock);
	/* The retired chain's late completion (BackendState::present_old_lo):
	 * only where the presenter's serials are known to be the numbers. */
	if (p->present_old_hi && p->present_by_serial) {
		if (serial >= p->present_old_lo && serial <= p->present_old_hi &&
			serial > p->present_old_last) {
			p->present_old_last = serial;
			fnl_mutex_unlock(&p->present_lock);
			if (p->present_log)
				fnl_log(FNL_LOG_INFO, "X11 present: completion serial %u "
						"is the retired chain's, and answers no frame",
						(unsigned)serial);
			return true;
		}
		p->present_old_lo = p->present_old_hi = 0;
	}
	/* The oldest queued frame of this serial's number, the frames ahead of
	 * it never sent (BackendState::present_ord); none of that number -- a
	 * presenter that counts otherwise -- is the oldest, in order. */
	bool found = false;
	for (int k = 0; k < p->present_n; k++)
		if (p->present_ord[(p->present_head + k) % X11_PRESENT_Q] ==
			serial) {
			dropped = k;
			found = true;
			break;
		}
	if (found)
		p->present_by_serial = true;
	p->present_head = (p->present_head + dropped) % X11_PRESENT_Q;
	p->present_n -= dropped;
	if (p->present_n > 0 && (found || !p->present_by_serial)) {
		index = p->present_q[p->present_head];
		pushed = p->present_at[p->present_head];
		p->present_head = (p->present_head + 1) % X11_PRESENT_Q;
		p->present_n--;
		p->present_answered = index + 1;
		have = true;
	}
	const int left = p->present_n;
	fnl_mutex_unlock(&p->present_lock);
	/* FNL_X11_PRESENT_LOG: which frame the serial was taken for, and how
	 * many queued ahead of it went unsent. */
	if (p->present_log)
		fnl_log(FNL_LOG_INFO, "X11 present: completion serial %u mode %u, "
				"taken for frame %llu, %.1f ms after its push, %d never "
				"sent, %d left",
				(unsigned)serial, (unsigned)b[11],
				have ? (unsigned long long)index : 0ULL,
				have ? (now_seconds() - pushed) * 1e3 : -1.0, dropped, left);
	if (!have)
		return true;
	fnl_atomic_store_bool(&p->present_live, true);
	x11_sync_answered(p, index);
	app_frame_answered(a, index);
	/* The period, as the server counts its refreshes: the stamps' step
	 * over the counter's, between two completions. Held to what a display
	 * runs at, 10 to 500 Hz; a server that fakes the counter for a window
	 * it does not show answers outside it. */
	if (p->present_msc && msc > p->present_msc && ust > p->present_ust) {
		const double per = (double)(ust - p->present_ust) * 1e-6 /
						   (double)(msc - p->present_msc);
		if (per >= 0.002 && per <= 0.1)
			p->present_period = per;
	}
	p->present_ust = ust;
	p->present_msc = msc;
	/* A stamp from before the frame was presented is not when it was
	 * shown: the server completed the present at once with the vertical
	 * blank before it -- XWayland's flip for a window resting between
	 * frames, measured 1 to 2 ms after the present. With vsync on the frame
	 * goes up at the first refresh after its present, so that is its stamp;
	 * with it off it tears on at once, and is stamped nothing, as a skip is.
	 * (Mesa's vblank_mode=0 under vsync is not known here, and takes the
	 * refresh's stamp.) */
	double shown = (double)ust * 1e-6;
	if (b[11] == PRESENT_MODE_SKIP)
		return true;
	if (shown < pushed) {
		double per = p->present_period;
		const uint32_t mhz = fnl_atomic_load_u32(&a->out_refresh_mhz);
		if (per <= 0.0 && mhz > 0)
			per = 1e3 / (double)mhz;
		if (!fnl_atomic_load_bool(&a->vsync) || per <= 0.0)
			return true;
		shown += ceil((pushed - shown) / per) * per;
	}
	app_frame_shown(a, index, shown, true);
	return true;
}

void x11_sync_close(struct BackendState *p)
{
	if (!p->sync_counter)
		return;
	const uint32_t id = p->sync_counter;
	(void)ext_send(p, &sync_ext, SYNC_DESTROY_COUNTER, &id, sizeof id, false);
	p->sync_counter = 0;
}

/* ---- XKB ------------------------------------------------------------------
 *
 * Detectable auto-repeat: the server stops synthesising a KeyRelease in front
 * of every repeated KeyPress, so a held key is one press and one release,
 * which is what fenestal.h promises. Where the server refuses, the filter in
 * x11_on_key() stands in.
 *
 * XkbUseExtension must precede the other two on the wire, not in time: the
 * server runs requests in order, so all three are sent together and a refused
 * UseExtension shows as its own answer. */
/* The keys' names, and nothing else of XkbGetNames: a key name is where a key
 * sits (<AC01> is the home row's first), whatever keycode the server gave it,
 * which is what FnlKey is. Sent after XkbUseExtension, as everything of XKB
 * must be. */
static unsigned int names_send(struct BackendState *p)
{
	struct { uint16_t device_spec, pad; uint32_t which; } req = {
		.device_spec = XKB_USE_CORE_KBD, .pad = 0,
		.which = XKB_KEY_NAMES_MASK,
	};
	_Static_assert(sizeof req == 8, "XkbGetNames payload is eight bytes");
	return ext_send(p, &xkb_ext, XKB_GET_NAMES, &req, sizeof req, true);
}

/* The reply: a 32-byte header, then four bytes a key from firstKey (byte
 * 18) for nKeys (byte 19). Only the key names were asked for, and a reply
 * that says it holds anything more is not read, since the lists come in a
 * fixed order and this knows the place of one. Bounded as division on the
 * reply's own length. Anything short of a whole answer leaves the keycodes
 * read as evdev's. */
static void names_take(struct BackendState *p, uint8_t *r)
{
	p->key_names_stale = false;
	if (!r)
		return;
	uint32_t units = 0, which = 0;
	memcpy(&units, r + 4, sizeof units);
	memcpy(&which, r + 8, sizeof which);
	const int first = r[18], count = r[19];
	if (which == XKB_KEY_NAMES_MASK && (uint32_t)count <= units)
		x11_keys_from_names(p, r + 32, first, count);
	free(r);
}

unsigned int x11_key_names_ask(struct BackendState *p)
{
	return p->have_xkb_events ? names_send(p) : 0;
}

void x11_key_names_take(struct BackendState *p, unsigned int seq)
{
	names_take(p, ext_take(p, seq));
}

/* The key types, and the keysyms of every key by group and level, and nothing
 * else of XkbGetMap. Sent after XkbUseExtension, as names_send() is. */
static unsigned int syms_send(struct BackendState *p)
{
	struct {
		uint16_t device_spec, full, partial;
		uint8_t  ranges[18];
	} req = {
		.device_spec = XKB_USE_CORE_KBD,
		.full        = XKB_KEY_TYPES_MASK | XKB_KEY_SYMS_MASK,
	};
	_Static_assert(sizeof req == 24, "XkbGetMap payload is 24 bytes");
	return ext_send(p, &xkb_ext, XKB_GET_MAP, &req, sizeof req, true);
}

/* A key type as XkbGetMap writes it: these many bytes, then as many for each
 * entry of its map and, where it keeps a modifier back, four for each of
 * those again. A mask of modifiers comes first in all three but the entry,
 * where one byte says whether it counts. */
enum { TYPE_HEAD = 8, TYPE_ENTRY = 8, TYPE_KEEPS = 4 };

/* The level a key type picks under `mods`, and in *left whether Caps Lock is
 * left over to make a capital of what the level holds: where the type does not
 * ask for it, or keeps it back. */
static unsigned type_level(const uint8_t *t, unsigned mods, bool *left)
{
	const uint8_t *map   = t + TYPE_HEAD;
	const size_t entries = t[5];
	*left = !(t[0] & XCB_MOD_MASK_LOCK);
	for (size_t i = 0; i < entries; i++) {
		const uint8_t *e = map + i * TYPE_ENTRY;
		if (!e[0] || e[1] != (mods & t[0]))
			continue;
		if (t[6] && (map[entries * TYPE_ENTRY + i * TYPE_KEEPS] &
					 XCB_MOD_MASK_LOCK))
			*left = true;
		return e[2];
	}
	return 0;
}

/* What Caps Lock does on each pair of a type's levels (keymap.h, KeyCaps).
 * AltGr is whichever modifier picks the third level by itself. */
static void type_caps(const uint8_t *t, uint8_t caps[KEYMAP_LEVELS / 2])
{
	const unsigned shift = XCB_MOD_MASK_SHIFT, lock = XCB_MOD_MASK_LOCK;
	unsigned held = 0, altgr = 0;
	for (size_t i = 0; i < t[5] && !altgr; i++) {
		const uint8_t *e = t + TYPE_HEAD + i * TYPE_ENTRY;
		if (e[0] && e[2] == 2 && !(e[1] & (shift | lock)))
			altgr = e[1];
	}
	for (unsigned pair = 0; pair < KEYMAP_LEVELS / 2; pair++) {
		unsigned c = KEY_CAPS_GIVEN;
		for (unsigned s = 0; s < 2; s++) {
			bool left;
			const unsigned level =
				type_level(t, held | lock | (s ? shift : 0), &left);
			/* A level past the ones kept is a capital's of its own, as the
			 * one German has for its sharp s: the first level's stands in. */
			const unsigned does =
				(level == pair * 2 + 1 ? KEY_CAPS_SECOND : 0) |
				(left || level >= KEYMAP_LEVELS ? KEY_CAPS_UPPER : 0);
			c |= does << (s ? KEY_CAPS_SHIFT : 0);
		}
		caps[pair] = (uint8_t)c;
		held       = altgr;
	}
}

/* The reply: a 40-byte header, the nTypes key types (byte 15), then for each
 * of nKeySyms keys (byte 20) from firstKeySym (byte 17) four type indices, one
 * a group, the groups' count in groupInfo's low nibble, their width in levels
 * and how many keysyms follow, a group after another. What a group holds past
 * its own levels is NoSymbol. The two lists are the only ones asked for, and
 * a reply that names another is not read. Bounded by the reply's own length
 * throughout; false leaves the table as the caller had it. */
static bool syms_take(struct BackendState *p, const uint8_t *r)
{
	enum { HEAD = 40, KEY = 8 };
	if (!r)
		return false;
	uint32_t units = 0;
	uint16_t present = 0;
	memcpy(&units, r + 4, sizeof units);
	memcpy(&present, r + 12, sizeof present);
	if (present != (XKB_KEY_TYPES_MASK | XKB_KEY_SYMS_MASK) ||
		units < (HEAD - 32) / 4)
		return false;
	const uint8_t *at = r + HEAD;
	size_t left       = (size_t)units * 4 - (HEAD - 32);

	uint8_t caps[256][KEYMAP_LEVELS / 2];
	const int types = r[15];
	for (int t = 0; t < types; t++) {
		if (left < TYPE_HEAD)
			return false;
		const size_t entry = at[6] ? TYPE_ENTRY + TYPE_KEEPS : TYPE_ENTRY;
		const size_t size  = TYPE_HEAD + at[5] * entry;
		if (size > left)
			return false;
		type_caps(at, caps[t]);
		at   += size;
		left -= size;
	}

	Keymap km = { 0 };
	const int first = r[17], count = r[20];
	for (int k = 0; k < count && first + k < KEYMAP_CODES; k++) {
		if (left < KEY)
			return false;
		const uint8_t *type = at;
		const int groups = at[4] & 0x0f, width = at[5];
		uint16_t syms    = 0;
		memcpy(&syms, at + 6, sizeof syms);
		at   += KEY;
		left -= KEY;
		if (syms > left / 4 || groups * width > syms)
			return false;
		for (int g = 0; g < groups && g < KEYMAP_GROUPS; g++) {
			for (int l = 0; l < width && l < KEYMAP_LEVELS; l++)
				memcpy(&km.sym[first + k][g][l],
					   at + (size_t)(g * width + l) * 4, 4);
			if (type[g] < types)
				memcpy(km.caps[first + k][g], caps[type[g]],
					   sizeof caps[0]);
		}
		at   += (size_t)syms * 4;
		left -= (size_t)syms * 4;
	}
	p->keymap = km;
	return true;
}

unsigned int x11_key_syms_ask(struct BackendState *p)
{
	/* Asked at open before the extension's own answer is in: a server that
	 * refuses it answers this with an error, which reads as no reply. */
	return ext_present(p, &xkb_ext) ? syms_send(p) : 0;
}

bool x11_key_syms_take(struct BackendState *p, unsigned int seq)
{
	uint8_t *r      = ext_take(p, seq);
	const bool good = syms_take(p, r);
	free(r);
	return good;
}

static void xkb_ask(struct BackendState *p, X11ExtAsk *ask)
{
	if (!ext_present(p, &xkb_ext))
		return;

	struct { uint16_t major, minor; } want = { 1, 0 };
	_Static_assert(sizeof want == 4, "XkbUseExtension payload is four bytes");
	ask->xkb_use = ext_send(p, &xkb_ext, XKB_USE_EXTENSION, &want,
							sizeof want, true);

	/* Not optional once XkbUseExtension has been sent: the server no longer
	 * sends this client the core MappingNotify. selectAll takes every detail
	 * of NewKeyboardNotify. MapNotify ignores selectAll and reports only the
	 * parts named by affectMap and map; with those at zero the event is
	 * "selected" and never sent. All eight components, since any of them can
	 * move what a key types. StateNotify's details, the effective group
	 * alone, follow the fixed part. */
	struct {
		uint16_t device_spec, affect_which, clear, select_all;
		uint16_t affect_map, map;
		uint16_t affect_state, state;
	} sel = {
		.device_spec  = XKB_USE_CORE_KBD,
		.affect_which = (1u << XKB_NEW_KEYBOARD_NOTIFY) |
						(1u << XKB_MAP_NOTIFY) | (1u << XKB_STATE_NOTIFY),
		.clear        = 0,
		.select_all   = (1u << XKB_NEW_KEYBOARD_NOTIFY) |
						(1u << XKB_MAP_NOTIFY),
		.affect_map   = 0xff,
		.map          = 0xff,
		.affect_state = XKB_GROUP_STATE_MASK,
		.state        = XKB_GROUP_STATE_MASK,
	};
	_Static_assert(sizeof sel == 16, "XkbSelectEvents payload is 16 bytes");
	(void)ext_send(p, &xkb_ext, XKB_SELECT_EVENTS, &sel, sizeof sel, false);

	struct {
		uint16_t device_spec, pad;
		uint32_t change, value, ctrls_to_change, auto_ctrls, auto_ctrls_values;
	} pcf = {
		.device_spec = XKB_USE_CORE_KBD,
		.pad = 0,
		.change = XKB_PCF_DETECTABLE_AUTOREPEAT,
		.value  = XKB_PCF_DETECTABLE_AUTOREPEAT,
		.ctrls_to_change = 0, .auto_ctrls = 0, .auto_ctrls_values = 0,
	};
	_Static_assert(sizeof pcf == 24, "XkbPerClientFlags payload is 24 bytes");
	ask->xkb_flags = ext_send(p, &xkb_ext, XKB_PER_CLIENT_FLAGS, &pcf,
							  sizeof pcf, true);
	ask->xkb_names = names_send(p);

	/* The group as it is now, after the select, so that no change falls
	 * between the two. */
	struct { uint16_t device_spec, pad; } now = { XKB_USE_CORE_KBD, 0 };
	_Static_assert(sizeof now == 4, "XkbGetState payload is four bytes");
	ask->xkb_state = ext_send(p, &xkb_ext, XKB_GET_STATE, &now, sizeof now,
							  true);
}

static void xkb_take(struct BackendState *p, const X11ExtAsk *ask)
{
	xcb_generic_reply_t *ur = ext_take(p, ask->xkb_use);
	uint8_t *r = ext_take(p, ask->xkb_flags);
	uint8_t *names = ext_take(p, ask->xkb_names);
	uint8_t *state = ext_take(p, ask->xkb_state);

	/* The reply's `supported` byte is where a generic reply's first pad byte
	 * is -- XKB uses it rather than adding a field. */
	const bool usable = ur && ur->pad0 != 0;
	free(ur);
	if (!usable) {
		free(r);
		free(names);
		free(state);
		return;
	}
	names_take(p, names);
	/* The effective group follows the generic reply's header and the four
	 * modifier bytes. No reply is the first group, until an event says. */
	p->group = state ? state[12] : 0;
	free(state);
	p->xkb_first_event = xcb_get_extension_data(p->conn, &xkb_ext)->first_event;
	p->have_xkb_events = true;

	if (!r)
		return;
	/* supported, value, autoCtrls, autoCtrlsValues follow the eight-byte
	 * generic reply header; the first says whether the server took the
	 * flag. */
	uint32_t supported = 0;
	memcpy(&supported, r + 8, sizeof supported);
	free(r);
	p->detectable_repeat = (supported & XKB_PCF_DETECTABLE_AUTOREPEAT) != 0;
	if (!p->detectable_repeat)
		fnl_log(FNL_LOG_WARN, "the server refused detectable auto-repeat; "
							  "held keys are filtered by keycode instead");
}

/* ---- RandR ----------------------------------------------------------------
 *
 * 1.5's GetMonitors is the whole reason the extension is here: one request
 * that answers where every monitor is and what it is called. An older server
 * reports a version this refuses, and the screen stands in.
 *
 * The version has to be negotiated before any other RandR request reaches
 * the server, which answers BadRequest otherwise. On the root, which every
 * RandR event for the screen is delivered through and which exists before
 * this client's window does. */
static unsigned int monitors_send(struct BackendState *p)
{
	struct { xcb_window_t window; uint8_t get_active, pad[3]; } req = {
		.window = p->root, .get_active = 1, .pad = { 0, 0, 0 },
	};
	_Static_assert(sizeof req == 8, "RRGetMonitors payload is eight bytes");
	return ext_send(p, &randr_ext, RANDR_GET_MONITORS, &req, sizeof req,
					true);
}

static void randr_ask(struct BackendState *p, X11ExtAsk *ask)
{
	if (!ext_present(p, &randr_ext))
		return;

	struct { uint32_t major, minor; } ver = { 1, 5 };
	_Static_assert(sizeof ver == 8, "RRQueryVersion payload is two CARD32s");
	ask->randr_version = ext_send(p, &randr_ext, RANDR_QUERY_VERSION, &ver,
								  sizeof ver, true);

	/* Screen, CRTC and output changes, so a monitor plugged in or a resolution
	 * changed re-reads the list. Selected ahead of the first read, so no
	 * change falls between the two. */
	struct { xcb_window_t window; uint16_t enable, pad; } sel = {
		.window = p->root,
		.enable = RANDR_NOTIFY_SCREEN_CHANGE | RANDR_NOTIFY_CRTC_CHANGE |
				  RANDR_NOTIFY_OUTPUT_CHANGE,
		.pad = 0,
	};
	_Static_assert(sizeof sel == 8, "RRSelectInput payload is eight bytes");
	(void)ext_send(p, &randr_ext, RANDR_SELECT_INPUT, &sel, sizeof sel,
				   false);

	ask->monitors = monitors_send(p);
}

static void randr_take(struct BackendState *p, const X11ExtAsk *ask)
{
	struct RandrVersionReply {
		uint8_t  response_type, pad0;
		uint16_t sequence;
		uint32_t length;
		uint32_t major, minor;
		uint8_t  pad1[16];
	};
	_Static_assert(sizeof(struct RandrVersionReply) == 32,
				   "RRQueryVersion reply is 32 bytes");

	struct RandrVersionReply *vr = ext_take(p, ask->randr_version);
	if (!vr)
		return;

	const bool ok = vr->major > 1 || (vr->major == 1 && vr->minor >= 5);
	free(vr);
	if (!ok) {
		fnl_log(FNL_LOG_INFO, "RandR is older than 1.5; the output is "
							  "reported as the whole screen");
		return;
	}
	p->have_randr = true;
	p->randr_first_event =
		xcb_get_extension_data(p->conn, &randr_ext)->first_event;
}

/* ---- XInput 2 -------------------------------------------------------------
 *
 * Touch and the pen. 2.2 is asked for, the version with touch: a server
 * with less answers less, and the window then has no touch of its own --
 * the server's pointer emulation of a finger, a left button, is what the
 * core events already read -- and a server without 2.0 has no pen either.
 *
 * The window selects XI_TouchBegin, _Update and _End for every master
 * device. That ends the server's pointer emulation of a touch on this
 * window (XI2proto *Pointer emulation from multitouch events*: an emulating
 * touch goes to a window as a touch where a client selected touch there,
 * and as a pointer event only where none did), so the first finger's
 * pointer is x11.c's to make. TouchOwnership is not selected: the window's
 * touch events then come only once it owns the touch, after every grab
 * above it has passed it on, and nothing comes after a selection to take
 * it back -- so TouchPendingEnd, which only a non-owner that selected
 * ownership is sent, never comes, and a TouchEnd is the finger lifting.
 *
 * A pen is a slave pointer with an "Abs Pressure" valuator and no touch
 * class, and its readings come from its own events: XI_Motion selected for
 * that slave's id alone. The mouse stays the core events' -- XI2 motion
 * selected for a *master* would replace the core events this backend reads
 * (an event delivered to a window as XI2 is not delivered there as core) --
 * and a slave's event is delivered before the master's and does not stop
 * it (XI2proto *Event processing for attached slave devices*), so the
 * master's core events still come, each after the slave's. Button presses
 * are not selected for the slave: one delivered would make an implicit grab
 * of the slave, and the tip and buttons are in every motion's button state
 * anyway (x11.c reads the core press beside it). */
#define XI_SELECT_EVENTS 46
#define XI_QUERY_VERSION 47
#define XI_QUERY_DEVICE  48

#define XI_ALL_DEVICES        0
#define XI_ALL_MASTER_DEVICES 1
#define XI_SLAVE_POINTER      3
#define XI_VALUATOR_CLASS     2
#define XI_TOUCH_CLASS        8
#define XI_DEPENDENT_TOUCH    2

#define XI_SLAVE_REMOVED   (1u << 3)
#define XI_SLAVE_DETACHED  (1u << 5)
#define XI_DEVICE_DISABLED (1u << 7)

/* In bytes: DEVICEINFO's head, a class's head, VALUATORCLASS whole,
 * HIERARCHYINFO, and a DeviceEvent's fixed part past the 32-byte header. */
enum {
	XI_DEVINFO   = 12,
	XI_CLASS     = 8,
	XI_VALUATOR  = 44,
	XI_HIERINFO  = 12,
	XI_DEV_FIXED = 48,
};

/* A generic event's body as libxcb lays it out: the wire's byte 32 is at
 * 36, after the full_sequence libxcb puts there (x11_present_event()). */
#define XI_BODY 36

/* Device ids seen by one XIQueryDevice, as a set: the server's are below
 * 256 (its MAXDEVICES is 40), and one that is not is never cleared. */
#define XI_IDS_SEEN 256

static double fp3232(const uint8_t *b)
{
	int32_t integral;
	uint32_t frac;
	memcpy(&integral, b, sizeof integral);
	memcpy(&frac, b + 4, sizeof frac);
	return (double)integral + (double)frac / 4294967296.0;
}

static double fp1616(const uint8_t *b)
{
	int32_t v;
	memcpy(&v, b, sizeof v);
	return (double)v / 65536.0;
}

/* The drivers make each end of a pen a device of its own and say which in
 * the name -- "Pen eraser" (wacom), "Eraser" (libinput), "xwayland-tablet
 * eraser:" -- and XIQueryDevice has no other word for it. */
static bool name_says_eraser(const uint8_t *name, size_t len)
{
	static const char word[] = "eraser";
	const size_t n = sizeof word - 1;
	for (size_t i = 0; i + n <= len; i++) {
		size_t k = 0;
		while (k < n && (name[i + k] | 0x20) == word[k])
			k++;
		if (k == n)
			return true;
	}
	return false;
}

static const X11Pen *pen_of(const struct BackendState *p, uint16_t id)
{
	for (int i = 0; i < p->pen_n; i++)
		if (p->pens[i].id == id)
			return &p->pens[i];
	return NULL;
}

bool x11_xi_is_pen(const struct BackendState *p, uint16_t id)
{
	return pen_of(p, id) != NULL;
}

bool x11_xi_indirect(const struct BackendState *p, uint16_t source)
{
	for (int i = 0; i < p->indirect_n; i++)
		if (p->indirect[i] == source)
			return true;
	return false;
}

/* One device's selection on the window, replacing what it had; no events
 * clears it (mask_len 0). The mask is a list of bytes, event T at bit T. */
static void xi_select(struct BackendState *p, uint16_t deviceid,
					  uint32_t events)
{
	struct {
		uint32_t window;
		uint16_t num_masks, pad;
		uint16_t deviceid, mask_len;
		uint8_t mask[4];
	} sel = {
		.window = p->window, .num_masks = 1, .pad = 0,
		.deviceid = deviceid, .mask_len = events ? 1u : 0u,
		.mask = { (uint8_t)events, (uint8_t)(events >> 8),
				  (uint8_t)(events >> 16), (uint8_t)(events >> 24) },
	};
	_Static_assert(sizeof sel == 16, "XISelectEvents: window, one mask");
	(void)ext_send(p, &xi_ext, XI_SELECT_EVENTS, &sel,
				   events ? sizeof sel : sizeof sel - 4, false);
}

/* The pens and the touchpads out of an XIQueryDevice reply, which this
 * frees; `seen` collects every id listed, where given. The walk is held to
 * the reply's own length -- every count against what is left, as division
 * -- and a device whose classes run past it is not taken. */
static void xi_devices_take(struct BackendState *p, uint8_t *r, uint8_t *seen)
{
	p->pen_n      = 0;
	p->indirect_n = 0;
	if (!r)
		return;
	uint32_t words;
	uint16_t n;
	memcpy(&words, r + 4, sizeof words);
	memcpy(&n, r + 8, sizeof n);
	const uint8_t *cur = r + 32;
	/* The length libxcb read the reply by, so the bytes are there. */
	size_t left = (size_t)words * 4;

	for (uint16_t d = 0; d < n; d++) {
		if (left < XI_DEVINFO)
			break;
		uint16_t id, use, num_classes, name_len;
		memcpy(&id, cur, sizeof id);
		memcpy(&use, cur + 2, sizeof use);
		memcpy(&num_classes, cur + 6, sizeof num_classes);
		memcpy(&name_len, cur + 8, sizeof name_len);
		const size_t name_pad = ((size_t)name_len + 3u) & ~(size_t)3u;
		if (name_pad > left - XI_DEVINFO)
			break;
		const uint8_t *name = cur + XI_DEVINFO;
		cur += XI_DEVINFO + name_pad;
		left -= XI_DEVINFO + name_pad;
		if (seen && id < XI_IDS_SEEN)
			seen[id / 8] |= (uint8_t)(1u << (id % 8));

		X11Pen pen = {
			.id = id, .eraser = name_says_eraser(name, name_len),
			.pressure = { -1, 0.0, 0.0 },
			.tilt_x = { -1, 0.0, 0.0 },
			.tilt_y = { -1, 0.0, 0.0 },
		};
		bool touch = false, dependent = false, whole = true;
		for (uint16_t c = 0; c < num_classes; c++) {
			if (left < XI_CLASS) {
				whole = false;
				break;
			}
			uint16_t type, len;
			memcpy(&type, cur, sizeof type);
			memcpy(&len, cur + 2, sizeof len);
			if (len < XI_CLASS / 4 || len > left / 4) {
				whole = false;
				break;
			}
			const size_t bytes = (size_t)len * 4;
			if (type == XI_VALUATOR_CLASS && bytes >= XI_VALUATOR) {
				uint16_t number;
				uint32_t label;
				memcpy(&number, cur + 6, sizeof number);
				memcpy(&label, cur + 8, sizeof label);
				const X11PenAxis axis = { number, fp3232(cur + 12),
										  fp3232(cur + 20) };
				/* An atom the interning did not get is None, as is an
				 * unlabelled valuator's, and the two are no match. */
				if (label != XCB_ATOM_NONE) {
					if (label == p->atom[FNL_ATOM_ABS_PRESSURE])
						pen.pressure = axis;
					else if (label == p->atom[FNL_ATOM_ABS_TILT_X])
						pen.tilt_x = axis;
					else if (label == p->atom[FNL_ATOM_ABS_TILT_Y])
						pen.tilt_y = axis;
				}
			} else if (type == XI_TOUCH_CLASS && bytes >= XI_CLASS) {
				touch     = true;
				dependent = cur[6] == XI_DEPENDENT_TOUCH;
			}
			cur += bytes;
			left -= bytes;
		}
		if (!whole)
			break;
		if (touch && dependent && p->indirect_n < X11_INDIRECT_MAX)
			p->indirect[p->indirect_n++] = id;
		if (use == XI_SLAVE_POINTER && !touch && pen.pressure.number >= 0 &&
			p->pen_n < X11_PEN_MAX)
			p->pens[p->pen_n++] = pen;
	}
	free(r);
}

/* Each pen's motion selected, and a pen that has stopped being one, and
 * is still there to say so of, cleared: a removed device's selection goes
 * with it, and naming one gone is a BadDevice. */
static void xi_pens_select(struct BackendState *p, const X11Pen *old,
						   int old_n, const uint8_t *seen)
{
	for (int i = 0; i < old_n; i++)
		if (!pen_of(p, old[i].id) && seen && old[i].id < XI_IDS_SEEN &&
			(seen[old[i].id / 8] & (1u << (old[i].id % 8))))
			xi_select(p, old[i].id, 0);
	for (int i = 0; i < p->pen_n; i++)
		xi_select(p, p->pens[i].id, 1u << X11_XI_MOTION);
}

/* The version, and the devices with it: XIQueryDevice is 2.0's, and goes
 * behind the version on the wire as the extension asks. Both are taken in
 * x11_ext_take(), with the opening's other answers. */
static void xi_ask(struct BackendState *p, X11ExtAsk *ask)
{
	if (!ext_present(p, &xi_ext))
		return;
	const struct { uint16_t major, minor; } ver = { 2, 2 };
	_Static_assert(sizeof ver == 4, "XIQueryVersion: two CARD16");
	ask->xi_version = ext_send(p, &xi_ext, XI_QUERY_VERSION, &ver,
							   sizeof ver, true);
	const struct { uint16_t deviceid, pad; } q = { XI_ALL_DEVICES, 0 };
	_Static_assert(sizeof q == 4, "XIQueryDevice: a device, pad");
	ask->xi_devices = ext_send(p, &xi_ext, XI_QUERY_DEVICE, &q, sizeof q,
							   true);
}

/* With the window made: the selections name it. */
static void xi_take(struct BackendState *p, const X11ExtAsk *ask)
{
	uint8_t *v = ext_take(p, ask->xi_version);
	uint8_t *d = ext_take(p, ask->xi_devices);
	uint16_t major = 0, minor = 0;
	if (v) {
		memcpy(&major, v + 8, sizeof major);
		memcpy(&minor, v + 10, sizeof minor);
	}
	free(v);
	p->xi_touch = major > 2 || (major == 2 && minor >= 2);
	if (major < 2)
		fnl_log(FNL_LOG_INFO, "X11: no XInput 2: a finger is the server's "
							  "left button and a pen a mouse");
	else if (!p->xi_touch)
		fnl_log(FNL_LOG_INFO,
				"X11: XInput %u.%u, not 2.2: a finger is the server's left "
				"button, and no touch",
				(unsigned)major, (unsigned)minor);
	if (major < 2) {
		free(d);
		return;
	}
	p->xi_opcode = xcb_get_extension_data(p->conn, &xi_ext)->major_opcode;
	xi_devices_take(p, d, NULL);
	/* Hierarchy events may only be selected for every device. */
	xi_select(p, XI_ALL_DEVICES, 1u << X11_XI_HIERARCHY);
	if (p->xi_touch)
		xi_select(p, XI_ALL_MASTER_DEVICES,
				  (1u << X11_XI_TOUCH_BEGIN) | (1u << X11_XI_TOUCH_UPDATE) |
					  (1u << X11_XI_TOUCH_END));
	xi_pens_select(p, NULL, 0, NULL);
}

/* After a hierarchy change: a device came, went or changed hands. A round
 * trip, on the pump's turn after the event, once for a burst of them. */
void x11_xi_rescan(struct BackendState *p)
{
	p->xi_stale = false;
	if (!p->xi_opcode)
		return;
	X11Pen old[X11_PEN_MAX];
	const int old_n = p->pen_n;
	memcpy(old, p->pens, sizeof old);
	uint8_t seen[XI_IDS_SEEN / 8] = { 0 };
	const struct { uint16_t deviceid, pad; } q = { XI_ALL_DEVICES, 0 };
	xi_devices_take(p,
					ext_take(p, ext_send(p, &xi_ext, XI_QUERY_DEVICE, &q,
										 sizeof q, true)),
					seen);
	xi_pens_select(p, old, old_n, seen);
}

/* A valuator's value as a pen's reading: pressure over its range, 0 to 1;
 * tilt as it is, since every driver that labels it sends degrees (wacom's
 * -64 to 63 at 57 a radian, libinput's and XWayland's as they come) and the
 * resolution is not filled in alike enough to convert by. */
static float pen_pressure(const X11PenAxis *ax, double v)
{
	double f = ax->max > ax->min ? (v - ax->min) / (ax->max - ax->min) : v;
	if (!(f >= 0.0))
		f = 0.0;
	return (float)(f > 1.0 ? 1.0 : f);
}

static float pen_tilt(double v)
{
	if (!(v >= -90.0))
		return v > 0.0 ? 90.0f : -90.0f;
	return (float)(v > 90.0 ? 90.0 : v);
}

/* The event's valuators, walked for the pen's three. `rest` is what the
 * event holds past the masks, in 4-byte units: each value is two, and one
 * past it ends the walk. */
static void pen_values(const X11Pen *pen, const uint8_t *mask,
					   uint16_t mask_words, const uint8_t *vals, size_t rest,
					   X11XiEvent *out)
{
	size_t k = 0;
	for (size_t byte = 0; byte < (size_t)mask_words * 4; byte++) {
		for (unsigned bit = 0; bit < 8; bit++) {
			if (!(mask[byte] >> bit & 1u))
				continue;
			if (k >= rest / 2)
				return;
			const long axis = (long)(byte * 8 + bit);
			const double v  = fp3232(vals + k * 8);
			k++;
			if (axis == pen->pressure.number) {
				out->pressure     = pen_pressure(&pen->pressure, v);
				out->has_pressure = true;
			} else if (axis == pen->tilt_x.number) {
				out->tilt_x     = pen_tilt(v);
				out->has_tilt_x = true;
			} else if (axis == pen->tilt_y.number) {
				out->tilt_y     = pen_tilt(v);
				out->has_tilt_y = true;
			}
		}
	}
}

bool x11_xi_event(struct BackendState *p, const xcb_generic_event_t *ev,
				  X11XiEvent *out)
{
	const uint8_t *b = (const uint8_t *)ev;
	if (!p->xi_opcode ||
		(ev->response_type & (uint8_t)X11_EVENT_TYPE_MASK) !=
			X11_GENERIC_EVENT ||
		b[1] != p->xi_opcode)
		return false;
	memset(out, 0, sizeof *out);
	/* The event's length past its 32-byte header, in 4-byte units: what
	 * libxcb read and laid down from XI_BODY on. */
	uint32_t words;
	uint16_t evtype;
	memcpy(&words, b + 4, sizeof words);
	memcpy(&evtype, b + 8, sizeof evtype);
	const uint8_t *body = b + XI_BODY;

	if (evtype == X11_XI_HIERARCHY) {
		p->xi_stale = true;
		uint16_t num;
		memcpy(&num, b + 20, sizeof num);
		if (num > words / (XI_HIERINFO / 4))
			num = 0;
		for (uint16_t i = 0; i < num; i++) {
			const uint8_t *info = body + (size_t)i * XI_HIERINFO;
			uint16_t id;
			uint32_t flags;
			memcpy(&id, info, sizeof id);
			memcpy(&flags, info + 8, sizeof flags);
			if (!(flags &
				  (XI_SLAVE_REMOVED | XI_SLAVE_DETACHED | XI_DEVICE_DISABLED)))
				continue;
			if (out->gone_n < X11_GONE_MAX)
				out->gone[out->gone_n++] = id;
			else
				out->gone_more = true;
		}
		out->evtype = X11_XI_HIERARCHY;
		return true;
	}
	if (evtype != X11_XI_MOTION &&
		(evtype < X11_XI_TOUCH_BEGIN || evtype > X11_XI_TOUCH_END))
		return true;
	if (words < XI_DEV_FIXED / 4)
		return true;

	uint16_t buttons_len, valuators_len;
	memcpy(&out->deviceid, b + 10, sizeof out->deviceid);
	memcpy(&out->time, b + 12, sizeof out->time);
	memcpy(&out->detail, b + 16, sizeof out->detail);
	memcpy(&out->event, b + 24, sizeof out->event);
	out->root_x  = fp1616(body);
	out->root_y  = fp1616(body + 4);
	out->event_x = fp1616(body + 8);
	out->event_y = fp1616(body + 12);
	memcpy(&buttons_len, body + 16, sizeof buttons_len);
	memcpy(&valuators_len, body + 18, sizeof valuators_len);
	memcpy(&out->sourceid, body + 20, sizeof out->sourceid);
	memcpy(&out->flags, body + 24, sizeof out->flags);

	/* Both masks held to what the event carries, before either is read. */
	size_t rest = words - XI_DEV_FIXED / 4;
	if (buttons_len > rest)
		return true;
	rest -= buttons_len;
	if (valuators_len > rest)
		return true;
	rest -= valuators_len;
	const uint8_t *btn = body + XI_DEV_FIXED;
	/* A list of bytes, button N at bit N; the first four are all that is
	 * read (the tip and two barrel buttons are 1 to 3). */
	for (size_t i = 0; i < 4 && i < (size_t)buttons_len * 4; i++)
		out->buttons |= (uint32_t)btn[i] << (8 * i);

	if (evtype == X11_XI_MOTION) {
		const X11Pen *pen = pen_of(p, out->deviceid);
		if (!pen)
			return true;
		out->pen    = true;
		out->eraser = pen->eraser;
		const uint8_t *mask = btn + (size_t)buttons_len * 4;
		pen_values(pen, mask, valuators_len,
				   mask + (size_t)valuators_len * 4, rest, out);
	}
	out->evtype = evtype;
	return true;
}

/* Everything of the extensions that opening a window wants, sent. Call
 * once the answer to x11_ext_prefetch() has arrived -- an extension's opcode
 * has to be known before a request to it can be encoded -- and take with
 * x11_ext_take(). */
X11ExtAsk x11_ext_ask(struct BackendState *p)
{
	X11ExtAsk ask = { 0, 0, 0, 0, 0, 0, 0, 0 };
	xkb_ask(p, &ask);
	randr_ask(p, &ask);
	xi_ask(p, &ask);
	return ask;
}

/* ---- outputs --------------------------------------------------------------
 *
 * What the core is told of an output is its room and its name. The room is
 * _NET_WORKAREA intersected with the monitor the window is on; the name is
 * the RandR monitor's, which is the connector. */

/* The monitor a window rectangle belongs to: the one its centre is in, and
 * otherwise the one it overlaps most, since the centre can sit in the gap
 * between two screens of different heights. -1 only when the list is empty. */
int x11_monitor_index_for(const struct BackendState *p,
						  int x, int y, int w, int h)
{
	const int cx = x + w / 2, cy = y + h / 2;
	int best = -1;
	long best_area = 0;

	for (int i = 0; i < p->monitor_count; i++) {
		const X11Monitor *m = &p->monitors[i];
		if (cx >= m->x && cx < m->x + m->w && cy >= m->y && cy < m->y + m->h)
			return i;

		int ox = (x + w < m->x + m->w ? x + w : m->x + m->w) -
				 (x > m->x ? x : m->x);
		int oy = (y + h < m->y + m->h ? y + h : m->y + m->h) -
				 (y > m->y ? y : m->y);
		if (ox <= 0 || oy <= 0)
			continue;
		long area = (long)ox * oy;
		if (area > best_area) {
			best_area = area;
			best = i;
		}
	}
	if (best < 0 && p->monitor_count > 0)
		best = 0;
	return best;
}

/* The whole screen as the one monitor there is: the fallback without RandR
 * 1.5 or for a reply that would not parse. With several monitors it is their
 * *bounding box*, which overstates the room by whatever lies between them. */
static void monitors_from_screen(struct BackendState *p)
{
	p->monitor_count = 1;
	p->monitors[0] = (X11Monitor){
		.x = 0, .y = 0,
		.w = p->screen->width_in_pixels,
		.h = p->screen->height_in_pixels,
	};
	snprintf(p->monitors[0].name, sizeof p->monitors[0].name, "Screen %d",
			 p->screen_num);
}

/* The monitor list out of an RRGetMonitors reply, which this frees; NULL is
 * no reply. A wrong reply is bounded: the walk stops at the reply's own
 * length and not at the server's n_monitors, both range checks are a division
 * on a remaining length, and anything that will not parse falls back to a
 * screen-sized monitor. */
static void monitors_parse(struct BackendState *p, uint8_t *reply)
{
	struct RandrMonitorsReply {
		uint8_t  response_type, pad0;
		uint16_t sequence;
		uint32_t length;
		uint32_t timestamp, n_monitors, n_outputs;
		uint8_t  pad1[12];
	};
	struct RandrMonitorInfo {
		uint32_t name;
		uint8_t  primary, automatic;
		uint16_t n_output;
		int16_t  x, y;
		uint16_t width, height;
		uint32_t mm_width, mm_height;
	};
	_Static_assert(sizeof(struct RandrMonitorsReply) == 32,
				   "RRGetMonitors reply header is 32 bytes");
	_Static_assert(sizeof(struct RandrMonitorInfo) == 24,
				   "RandR MONITORINFO is 24 bytes plus its output list");

	if (!reply) {
		monitors_from_screen(p);
		return;
	}

	struct RandrMonitorsReply head;
	memcpy(&head, reply, sizeof head);

	/* The reply's length counts four-byte units *after* the 32-byte header. */
	const uint8_t *cur = reply + sizeof head;
	const uint8_t *end = cur + (size_t)head.length * 4;

	/* Names are atoms, so each costs a GetAtomName: all sent, then all
	 * collected. A monitor may have none, and asking for None's name is a
	 * BadAtom in the event queue and a line in the log. */
	xcb_get_atom_name_cookie_t name_cookie[MAX_OUTPUTS] = { { 0 } };
	bool named[MAX_OUTPUTS];
	int n = 0;

	while (n < MAX_OUTPUTS &&
		   (size_t)(end - cur) >= sizeof(struct RandrMonitorInfo)) {
		struct RandrMonitorInfo mi;
		memcpy(&mi, cur, sizeof mi);

		const size_t left = (size_t)(end - cur) - sizeof mi;
		if ((size_t)mi.n_output > left / 4)
			break;                       /* a list longer than the reply */

		p->monitors[n] = (X11Monitor){
			.x = mi.x, .y = mi.y,
			.w = mi.width, .h = mi.height,
			.primary = mi.primary != 0,
		};
		named[n] = mi.name != XCB_ATOM_NONE;
		if (named[n])
			name_cookie[n] = xcb_get_atom_name(p->conn, mi.name);
		n++;

		cur += sizeof mi + (size_t)mi.n_output * 4;
	}
	free(reply);

	for (int i = 0; i < n; i++) {
		xcb_get_atom_name_reply_t *nr =
			named[i] ? xcb_get_atom_name_reply(p->conn, name_cookie[i], NULL)
					 : NULL;
		if (nr) {
			size_t len        = nr->name_len;
			const size_t room = x11_reply_room(nr, sizeof *nr);
			if (len > room)
				len = room;
			if (len > sizeof p->monitors[i].name - 1)
				len = sizeof p->monitors[i].name - 1;
			memcpy(p->monitors[i].name, xcb_get_atom_name_name(nr), len);
			p->monitors[i].name[len] = '\0';
			/* Any client names a monitor (RRSetMonitor), with any bytes. */
			text_one_line(p->monitors[i].name, '?');
			free(nr);
		} else {
			snprintf(p->monitors[i].name, sizeof p->monitors[i].name,
					 "Monitor %d", i);
		}
	}

	p->monitor_count = n;
	if (n == 0)
		monitors_from_screen(p);       /* a screen with no active monitor */
	/* Read on the pump's next turn and not here: this list is also the one
	 * opening waits for, and the refresh rates are two round trips more. */
	p->refresh_stale = p->have_randr;
}

/* Each monitor's refresh rate, from the mode its CRTC is showing.
 *
 * RRGetMonitors names no mode, so the screen's resources are asked for --
 * the CRTCs and every mode's timings -- and then each CRTC, all sent before
 * any is taken. A CRTC belongs to the monitor whose origin is its own,
 * which holds for every monitor RandR makes of one CRTC. The rate is the
 * mode's dot clock over its total size, doubled for an interlaced mode and
 * halved for a double-scanned one. Anything that will not parse leaves the
 * rate at zero, which the core reads as unknown; both reply walks are
 * bounded by the reply's own length, as division on what is left. */
void x11_refresh_read(struct BackendState *p)
{
	struct ResourcesReply {
		uint8_t  response_type, pad0;
		uint16_t sequence;
		uint32_t length;
		uint32_t timestamp, config_timestamp;
		uint16_t n_crtcs, n_outputs, n_modes, names_len;
		uint8_t  pad1[8];
	};
	struct ModeInfo {
		uint32_t id;
		uint16_t width, height;
		uint32_t dot_clock;
		uint16_t hsync_start, hsync_end, htotal, hskew;
		uint16_t vsync_start, vsync_end, vtotal, name_len;
		uint32_t flags;
	};
	struct CrtcInfoReply {
		uint8_t  response_type, status;
		uint16_t sequence;
		uint32_t length;
		uint32_t timestamp;
		int16_t  x, y;
		uint16_t width, height;
		uint32_t mode;
		uint16_t rotation, rotations, n_outputs, n_possible;
	};
	_Static_assert(sizeof(struct ResourcesReply) == 32,
				   "RRGetScreenResourcesCurrent reply header is 32 bytes");
	_Static_assert(sizeof(struct ModeInfo) == 32, "RandR MODEINFO is 32");
	_Static_assert(sizeof(struct CrtcInfoReply) == 32,
				   "RRGetCrtcInfo reply header is 32 bytes");

	p->refresh_stale = false;
	for (int i = 0; i < p->monitor_count; i++)
		p->monitors[i].refresh_mhz = 0;
	if (!p->have_randr || FNL_FAULT("x11-refresh"))
		return;

	struct { xcb_window_t window; } req = { p->root };
	_Static_assert(sizeof req == 4, "RRGetScreenResourcesCurrent: a window");
	uint8_t *res = ext_take(p, ext_send(p, &randr_ext,
										RANDR_GET_SCREEN_RESOURCES_CURRENT,
										&req, sizeof req, true));
	if (!res)
		return;

	struct ResourcesReply head;
	memcpy(&head, res, sizeof head);
	const size_t body = (size_t)head.length * 4;
	const uint8_t *crtcs = res + sizeof head;
	size_t ids = (size_t)head.n_crtcs + head.n_outputs;
	if (ids > body / 4 ||
		(size_t)head.n_modes > (body - ids * 4) / sizeof(struct ModeInfo)) {
		free(res);
		return;
	}
	const uint8_t *modes = crtcs + ids * 4;

	unsigned int seq[CRTC_MAX];
	const int n = head.n_crtcs < CRTC_MAX ? head.n_crtcs : CRTC_MAX;
	for (int i = 0; i < n; i++) {
		struct { uint32_t crtc, config_timestamp; } ci;
		memcpy(&ci.crtc, crtcs + (size_t)i * 4, 4);
		ci.config_timestamp = head.config_timestamp;
		_Static_assert(sizeof ci == 8, "RRGetCrtcInfo payload is eight");
		seq[i] = ext_send(p, &randr_ext, RANDR_GET_CRTC_INFO, &ci,
						  sizeof ci, true);
	}

	for (int i = 0; i < n; i++) {
		uint8_t *reply = ext_take(p, seq[i]);
		if (!reply)
			continue;
		struct CrtcInfoReply crtc;
		memcpy(&crtc, reply, sizeof crtc);
		free(reply);
		if (crtc.mode == 0)
			continue;                       /* switched off */

		for (uint16_t m = 0; m < head.n_modes; m++) {
			struct ModeInfo mi;
			memcpy(&mi, modes + (size_t)m * sizeof mi, sizeof mi);
			if (mi.id != crtc.mode || mi.htotal == 0 || mi.vtotal == 0)
				continue;
			uint64_t mhz = (uint64_t)mi.dot_clock * 1000u /
						   ((uint64_t)mi.htotal * mi.vtotal);
			if (mi.flags & RANDR_MODE_INTERLACE)
				mhz *= 2;
			if (mi.flags & RANDR_MODE_DOUBLESCAN)
				mhz /= 2;
			/* A rate past what the field holds is no mode a monitor shows:
			 * unknown, as for one that will not parse, and not a wrapped
			 * number or a ceiling the pacing would take for real. */
			if (mhz > UINT_MAX)
				break;
			for (int k = 0; k < p->monitor_count; k++)
				if (p->monitors[k].x == crtc.x &&
					p->monitors[k].y == crtc.y &&
					p->monitors[k].refresh_mhz == 0)
					p->monitors[k].refresh_mhz = (unsigned int)mhz;
			break;
		}
	}
	free(res);
}

/* The monitor list, asked for and taken apart, for a caller with something
 * else to send before it waits. 0 where there is no RandR to ask. */
unsigned int x11_monitors_ask(struct BackendState *p)
{
	return p->have_randr ? monitors_send(p) : 0;
}

void x11_monitors_take(struct BackendState *p, unsigned int seq)
{
	monitors_parse(p, ext_take(p, seq));
}

/* The answers to x11_ext_ask(): the keyboard's flag, whether RandR is new
 * enough, the first monitor list, and XInput's version and devices, whose
 * selections are made here. That list was asked for before the
 * version was known, so its reply is taken either way and used only where
 * the version allows. */
void x11_ext_take(struct BackendState *p, const X11ExtAsk *ask)
{
	xkb_take(p, ask);
	randr_take(p, ask);

	uint8_t *monitors = ext_take(p, ask->monitors);
	if (!p->have_randr) {
		free(monitors);
		monitors = NULL;
	}
	monitors_parse(p, monitors);
	xi_take(p, ask);

	/* The SYNC counter's confirmation, taken after the monitors' (its
	 * request went out before their names were asked for, so it is
	 * answered by now). A NULL is a BadCounter, and the counter goes. */
	if (p->sync_query) {
		void *q      = ext_take(p, p->sync_query);
		p->sync_query = 0;
		if (!q && p->sync_counter) {
			p->sync_counter = 0;
			fnl_log(FNL_LOG_INFO,
					"X11: the SYNC counter was refused; resizes are "
					"shown without waiting for a frame");
		}
		free(q);
	}
}

/* The most desktops' worth of _NET_WORKAREA that is read. The current desktop
 * is a root property any client may write, and it indexes the reply. */
#define DESKTOPS_MAX 64

/* The shell's free area, asked for: which desktop is current, and the areas
 * of them all. The first is needed only to pick a row out of the second, so
 * neither waits on the other. */
X11WorkAreaAsk x11_work_area_ask(struct BackendState *p)
{
	return (X11WorkAreaAsk){
		.desktop = xcb_get_property(p->conn, 0, p->root,
									p->atom[FNL_ATOM_NET_CURRENT_DESKTOP],
									XCB_ATOM_CARDINAL, 0, 1),
		.area    = xcb_get_property(p->conn, 0, p->root,
									p->atom[FNL_ATOM_NET_WORKAREA],
									XCB_ATOM_CARDINAL, 0,
									(DESKTOPS_MAX + 1) * 4),
	};
}

/* _NET_WORKAREA for the desktop that is current. Zeroed when the shell
 * publishes none, which is what a bare X server does and what leaves the
 * monitor's own rectangle standing as the room a window has. */
void x11_work_area_take(struct BackendState *p, X11WorkAreaAsk ask)
{
	p->work_w = p->work_h = 0;

	uint32_t desktop = 0;
	xcb_get_property_reply_t *d =
		xcb_get_property_reply(p->conn, ask.desktop, NULL);
	xcb_get_property_reply_t *r =
		xcb_get_property_reply(p->conn, ask.area, NULL);
	if (x11_prop_words(d) >= 1)
		memcpy(&desktop, xcb_get_property_value(d), sizeof desktop);
	free(d);
	/* 0xffffffff is EWMH's own "on every desktop", and anything past the
	 * desktops that exist is a property somebody else wrote. Either way the
	 * first rectangle is the honest guess. */
	if (desktop > DESKTOPS_MAX)
		desktop = 0;

	/* Four CARD32s per desktop. */
	if (x11_prop_words(r) >= (desktop + 1) * 4) {
		uint32_t v[4];
		memcpy(v, (const uint32_t *)xcb_get_property_value(r) + desktop * 4,
			   sizeof v);
		/* Bounded where it arrives. These are bare CARD32s on the *root*,
		 * which any client on the display may write, and they reach an
		 * addition in x11_monitor_room() and a multiplication in px_to_pt():
		 * a signed overflow in both for a value near the top of the type.
		 *
		 * Dropped rather than clamped: the zero left above is the no-shell
		 * case, which is handled, and a clamped work area would be a
		 * rectangle no shell reserved. */
		if (v[0] <= OVERLAY_COORD_MAX && v[1] <= OVERLAY_COORD_MAX &&
			v[2] <= OVERLAY_COORD_MAX && v[3] <= OVERLAY_COORD_MAX) {
			p->work_x = (int)v[0];
			p->work_y = (int)v[1];
			p->work_w = (int)v[2];
			p->work_h = (int)v[3];
		}
	}
	free(r);
}

/* One monitor's rectangle in pixels on the root -- the whole screen for a
 * negative index -- or, with `work`, the part of it the shell leaves free.
 * Intersected rather than substituted: _NET_WORKAREA describes the whole
 * desktop, so on a second monitor it is a rectangle this window is nowhere
 * near. A monitor it does not touch keeps its own. */
void x11_monitor_room(const struct BackendState *p, int idx, bool work,
					  int *x, int *y, int *w, int *h)
{
	if (idx >= 0) {
		*x = p->monitors[idx].x;
		*y = p->monitors[idx].y;
		*w = p->monitors[idx].w;
		*h = p->monitors[idx].h;
	} else {
		*x = *y = 0;
		*w = p->screen->width_in_pixels;
		*h = p->screen->height_in_pixels;
	}
	if (!work || p->work_w <= 0 || p->work_h <= 0)
		return;

	const int wx1 = p->work_x + p->work_w, wy1 = p->work_y + p->work_h;
	const int x0 = *x > p->work_x ? *x : p->work_x;
	const int y0 = *y > p->work_y ? *y : p->work_y;
	const int x1 = *x + *w < wx1 ? *x + *w : wx1;
	const int y1 = *y + *h < wy1 ? *y + *h : wy1;
	if (x1 > x0 && y1 > y0) {
		*x = x0;
		*y = y0;
		*w = x1 - x0;
		*h = y1 - y0;
	}
}

/* RandR's and XKB's events, numbered from whatever the server assigned;
 * true when `ev` was one. Both only mark what they made stale: each arrives
 * as a burst, and the re-read is a blocking round trip.
 *
 * Either RandR event means the screen layout moved. XKB has one number for
 * all of its events, and which it is rides in the second byte. */
bool x11_ext_event(struct BackendState *p, const xcb_generic_event_t *ev)
{
	const uint8_t type = ev->response_type & (uint8_t)X11_EVENT_TYPE_MASK;

	if (p->have_randr && type >= p->randr_first_event &&
		type <= p->randr_first_event + 1) {
		p->outputs_stale = true;
		return true;
	}
	if (p->have_xkb_events && type == p->xkb_first_event) {
		if (ev->pad0 == XKB_NEW_KEYBOARD_NOTIFY ||
			ev->pad0 == XKB_MAP_NOTIFY)
			p->keymap_stale = p->key_names_stale = true;
		else if (ev->pad0 == XKB_STATE_NOTIFY) {
			/* The effective group, after the time, the device and four
			 * bytes of modifiers. */
			p->group       = ((const uint8_t *)ev)[13];
			p->labels_owed = true;
		}
		return true;
	}
	return false;
}
