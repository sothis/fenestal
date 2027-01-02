/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The X11 backend: one implementation of core/backend.h. This file
 * is the window, the pointer, the event loop and the seam; the keyboard is
 * x11_keys.c, the clipboard x11_clipboard.c, the extensions x11_ext.c.
 *
 * Core xcb only -- DESIGN *X11: xcb, not Xlib* -- so the extensions it uses
 * are hand-encoded and the ICCCM structures laid out as arrays of CARD32.
 *
 * UNVERIFIED, and marked at its site: the auto-repeat filter on a server
 * that refuses detectable auto-repeat. The no-window-manager fallbacks are
 * driven by the harness's x11-vulkan-bare round (DESIGN *X11: xcb, not
 * Xlib*).
 *
 * The harness delivers one motion event per pump turn where a mouse delivers
 * a batch, so a green round says nothing about whatever on the pointer path
 * depends on how many events one turn collected. A change to on_motion()
 * wants a hand on a mouse as well as the round.
 */

#include "core/app.h"

#include <poll.h>

#include "backend/x11/x11_state.h"

/* How long a _NET_WM_SYNC_REQUEST waits for the ConfigureNotify that
 * follows it before its value goes out with the size the window has: one
 * that never comes is a size the window already has. The manager sends the
 * two together, so this is the bound and not the wait. */
#define SYNC_CONFIGURE_WAIT 0.05

/* How long a fullscreen request counts as in flight. A manager that refuses
 * or loses one must not make the next same-direction ask a no-op; real ones
 * answer in a frame or two. Seconds. */
#define FULLSCREEN_WAIT 0.5

/* How long a sync value kept for its frame's completion waits for it before
 * going anyway (x11_flush()). It was two periods at 60 Hz -- Vulkan's bound
 * for the same wait -- and measured too tight: over 145 completions on this
 * desk the latency is 16.4 ms at the median and 49.6 ms at its worst, with
 * 2.8% past 34 ms, and a value that runs out once logs a line the round calls
 * a failure and turns the shown-wait off until the next answer.
 *
 * A tenth of a second is above every completion measured and still bounds
 * what the manager waits for: past it the presenter is not answering, which
 * is what the fallback is for. FNL_X11_PRESENT_LOG=1 says the latency of each
 * one, so a machine that runs later can measure its own. */
#define SYNC_SHOWN_WAIT 0.100

/* ---- the atoms ------------------------------------------------------------
 *
 * One list: X11_ATOMS in x11_state.h. */
static const char *const ATOM_NAMES[FNL_ATOM_COUNT] = {
#define X11_ATOM_NAME(suffix, name) [FNL_ATOM_##suffix] = (name),
	X11_ATOMS(X11_ATOM_NAME)
#undef X11_ATOM_NAME
};

static void intern_atoms(struct BackendState *p)
{
	xcb_intern_atom_cookie_t cookie[FNL_ATOM_COUNT];

	/* Everything whose answer the second batch of requests is encoded from,
	 * in one round trip: the atoms, whether the extensions are there, and
	 * how long a request may be. The prefetch only queues the BIG-REQUESTS
	 * ask; no wait is in it. The replies are taken in the order they were
	 * sent, each one's arrival implying every request before it was
	 * answered. */
	x11_ext_prefetch(p);
	for (int i = 0; i < FNL_ATOM_COUNT; i++)
		cookie[i] = xcb_intern_atom(p->conn, 0, (uint16_t)strlen(ATOM_NAMES[i]),
									ATOM_NAMES[i]);
	xcb_prefetch_maximum_request_length(p->conn);
	for (int i = 0; i < FNL_ATOM_COUNT; i++) {
		xcb_intern_atom_reply_t *a =
			xcb_intern_atom_reply(p->conn, cookie[i], NULL);
		/* XCB_ATOM_NONE on failure; prop_get() refuses it. */
		p->atom[i] = a ? a->atom : XCB_ATOM_NONE;
		free(a);
	}
	/* And the figure the clipboard asks for later: taken once here, where
	 * the prefetch above has already queued it. */
	(void)xcb_get_maximum_request_length(p->conn);
}

/* One property, or NULL; the caller frees the reply. `words` is in units of the
 * format, which is 32 bits for every property this backend reads. */
static xcb_get_property_reply_t *prop_get(struct BackendState *p,
										  xcb_window_t win, xcb_atom_t prop,
										  xcb_atom_t type, uint32_t words)
{
	if (prop == XCB_ATOM_NONE)
		return NULL;
	xcb_get_property_cookie_t c =
		xcb_get_property(p->conn, 0, win, prop, type, 0, words);
	return xcb_get_property_reply(p->conn, c, NULL);
}

/* What a reply has past its first `head` bytes, by the length libxcb read it
 * by. A count inside it is only the server's word, and libxcb's accessors
 * pass most of them on unread: believed, it reads past the reply's end. */
size_t x11_reply_room(const void *reply, size_t head)
{
	uint32_t units;
	memcpy(&units, (const uint8_t *)reply + 4, sizeof units);
	const size_t have = 32u + (size_t)units * 4u;
	return have > head ? have - head : 0;
}

/* The bytes of a property's value that are there. */
size_t x11_prop_bytes(const xcb_get_property_reply_t *r)
{
	if (!r)
		return 0;
	const size_t said = (size_t)r->value_len * (r->format / 8u);
	const size_t room = x11_reply_room(r, sizeof *r);
	return said < room ? said : room;
}

/* How many 32-bit values a reply carries. A property of the wrong type comes
 * back with format 0 and no data, and every caller would index into it. */
uint32_t x11_prop_words(const xcb_get_property_reply_t *r)
{
	if (!r || r->format != 32)
		return 0;
	return (uint32_t)(x11_prop_bytes(r) / 4u);
}

/* ---- scale ----------------------------------------------------------------
 *
 * Xft.dpi on the root's RESOURCE_MANAGER, where 96 is 100%, and 100% where
 * there is none. Not derived from the monitor's physical size: a DPI computed
 * from millimetres is absurd on a television that reports 160x90 mm. */
#define RESOURCES_MAX 65536 /* bytes of it read */
static xcb_get_property_cookie_t resources_ask(struct BackendState *p)
{
	return xcb_get_property(p->conn, 0, p->root, XCB_ATOM_RESOURCE_MANAGER,
							XCB_ATOM_STRING, 0, RESOURCES_MAX / 4);
}

/* The scale in 120ths out of the answer to resources_ask(), or 0. */
static int scale_from_resource_manager(struct BackendState *p,
									   xcb_get_property_cookie_t cookie)
{
	/* One string of "name:\tvalue\n" lines: a substring search, not Xrm. */
	xcb_get_property_reply_t *r = xcb_get_property_reply(p->conn, cookie, NULL);
	if (!r)
		return 0;

	const char *db    = xcb_get_property_value(r);
	const size_t have = x11_prop_bytes(r);
	const int n       = have < RESOURCES_MAX ? (int)have : RESOURCES_MAX;
	int s120          = 0;

	for (int i = 0; i + 8 <= n; i++) {
		/* At the start of a line, and the whole name: "Xft.dpi" and not the
		 * tail of "Xcursor.Xft.dpi". */
		if ((i != 0 && db[i - 1] != '\n') || memcmp(db + i, "Xft.dpi", 7) != 0)
			continue;
		int j = i + 7;
		while (j < n && (db[j] == ':' || db[j] == ' ' || db[j] == '\t'))
			j++;
		int dpi = 0;
		while (j < n && db[j] >= '0' && db[j] <= '9' && dpi < 10000)
			dpi = dpi * 10 + (db[j++] - '0');
		if (dpi > 0)
			s120 = (dpi * 120 + 48) / 96;
		break;
	}
	free(r);

	/* Somebody else's file: a mistyped Xft.dpi of 9600 would ask for an
	 * eightyfold buffer. Refused rather than clamped, since 100% is a good
	 * answer to fall back on. */
	if (s120 && s120 != clamp_scale120(s120))
		s120 = 0;
	return s120;
}

static int x11_resolve_scale120(const App *a)
{
	if (a->scale_override120 > 0)
		return a->scale_override120;
	return a->backend_state->xft_scale120 > 0 ? a->backend_state->xft_scale120
											  : 120;
}

/* ---- publishing to the render thread ------------------------------------- */

/* Which monitor the window is on and the room it leaves. `force` republishes
 * for an unchanged monitor, which a scale change needs: the same rectangle in
 * different points. */
static void x11_publish_output(App *a, bool force)
{
	struct BackendState *p = a->backend_state;

	const int idx =
		x11_monitor_index_for(p, p->win_x, p->win_y, p->win_w, p->win_h);
	if (idx < 0)
		return;
	if (idx == p->published_monitor && !force)
		return;
	p->published_monitor = idx;

	const X11Monitor *m = &p->monitors[idx];
	int x, y, w, h;
	x11_monitor_room(p, idx, true, &x, &y, &w, &h);
	app_publish_refresh(a, m->refresh_mhz);

	const int s120 = want_s120(a);
	app_publish_output(a, m->name, px_to_pt(w, s120), px_to_pt(h, s120));

	/* The titlebar's output box follows the window from here: a re-read
	 * list comes through forced, and a move onto another monitor through
	 * the index. */
	char names[OUTPUTS_MAX][OUTPUT_NAME_MAX];
	const int n =
		p->monitor_count < OUTPUTS_MAX ? p->monitor_count : OUTPUTS_MAX;
	for (int i = 0; i < n; i++)
		snprintf(names[i], sizeof names[i], "%s", p->monitors[i].name);
	app_publish_outputs(a, names, n, idx);
}

/* The window's size and state, from this backend's own record rather than a
 * GetGeometry: ConfigureNotify describes what the window became, so the last of
 * a burst is the size it has. */
static void x11_publish_size(App *a)
{
	struct BackendState *p = a->backend_state;

	if (p->win_w <= 0 || p->win_h <= 0)
		return;

	const int s120 = x11_resolve_scale120(a);
	const int w_pt = px_to_pt(p->win_w, s120);
	const int h_pt = px_to_pt(p->win_h, s120);

	/* A sync request's value rides as the configure's serial: the loop then
	 * draws this size even at rest, and acks it (x11_ack_configure()). On
	 * every publish until the counter has been set to it, not only the
	 * first: the ConfigureNotify after a request can arrive a turn later,
	 * and a publish without a serial clears the pending one, which would
	 * leave the manager waiting out its own timeout on every step of a
	 * drag. */
	if (p->sync_asked && p->sync_lo == fnl_atomic_load_u32(&p->sync_set_lo))
		p->sync_asked = false;
	/* Not before the ConfigureNotify the request precedes: published with
	 * the size the window still has, a frame at rest would answer it, and
	 * the manager would show the new size over that frame. Until then the
	 * size goes out alone, and the publish is owed again, which the pump
	 * comes back for by the deadline (x11_pump()). */
	const bool owed = p->sync_asked && !p->sync_configured &&
					  now_seconds() < p->sync_deadline;
	if (p->sync_asked && !owed)
		app_publish_size_serial(a, w_pt, h_pt, s120, p->sync_lo);
	else
		app_publish_size(a, w_pt, h_pt, s120);
	if (owed)
		p->publish_pending = true;

	/* A capture re-centres on the middle of the window, and the middle has
	 * just moved. The grab itself needs nothing: confine_to names a window
	 * rather than a rectangle, so it follows the resize on its own. */
	if (p->captured && !p->grab_suspended) {
		p->warp_x       = p->win_w / 2;
		p->warp_y       = p->win_h / 2;
		p->warp_pending = true;
		xcb_warp_pointer(p->conn, XCB_NONE, p->window, 0, 0, 0, 0,
						 (int16_t)p->warp_x, (int16_t)p->warp_y);
		/* last_* is deliberately left alone: it has followed the window's
		 * origin and the server's pull of a pointer left outside
		 * (capture_follow()), so the next delta measured against it is
		 * still a real one. */
	}

	/* After the scale is published: the output is reported in points. */
	x11_publish_output(a, true);
}

/* What the handlers asked for, spent once a pump turn; see
 * BackendState::publish_pending. */
static void bring_on_screen(App *a, const char *was);
static void set_size_hints(App *a);
static void cursors_rebuild(App *a, int s120);
static void wm_state_settle(App *a);

/* StructureNotify on a window somebody else owns, any client's to select.
 * Never on this window or the root: a client has one mask a window, and
 * those two hold more than this, which it would replace -- the keys and the
 * pointer with the one, the desktop's changes with the other. */
static void watch_structure(struct BackendState *p, xcb_window_t w)
{
	if (w == XCB_NONE || w == p->window || w == p->root)
		return;
	const uint32_t mask = XCB_EVENT_MASK_STRUCTURE_NOTIFY;
	xcb_change_window_attributes(p->conn, w, XCB_CW_EVENT_MASK, &mask);
}

/* Whether the window the root names as the manager's, `child`, is one:
 * `named` is what it names in its turn, and has to be itself. Any client may
 * write either property, so neither may be the root or this window. */
static bool wm_is_ewmh(const struct BackendState *p, xcb_window_t child,
					   xcb_window_t named)
{
	return child != XCB_NONE && named == child && child != p->root &&
		   child != p->window;
}

/* The manager's window watched, so its end is heard as a DestroyNotify. */
static void wm_watch(struct BackendState *p, xcb_window_t w)
{
	p->wm_check = w;
	watch_structure(p, w);
}

/* The manager the window has now, after the open: the root's
 * _NET_SUPPORTING_WM_CHECK and the window it names naming itself. Two
 * round trips, on a manager's start or end alone. */
static void wm_check_read(App *a)
{
	struct BackendState *p = a->backend_state;
	xcb_get_property_reply_t *r = xcb_get_property_reply(
		p->conn,
		xcb_get_property(p->conn, 0, p->root,
						 p->atom[FNL_ATOM_NET_SUPPORTING_WM_CHECK],
						 XCB_ATOM_WINDOW, 0, 1),
		NULL);
	xcb_window_t child = XCB_NONE, named = XCB_NONE;
	if (x11_prop_words(r) >= 1)
		memcpy(&child, xcb_get_property_value(r), sizeof child);
	free(r);
	if (child != XCB_NONE) {
		r = xcb_get_property_reply(
			p->conn,
			xcb_get_property(p->conn, 0, child,
							 p->atom[FNL_ATOM_NET_SUPPORTING_WM_CHECK],
							 XCB_ATOM_WINDOW, 0, 1),
			NULL);
		if (x11_prop_words(r) >= 1)
			memcpy(&named, xcb_get_property_value(r), sizeof named);
		free(r);
	}
	const bool ewmh = wm_is_ewmh(p, child, named);
	if (ewmh && child == p->wm_check)
		return;
	if (ewmh != p->ewmh)
		fnl_log(FNL_LOG_INFO, "%s",
				ewmh ? "an EWMH window manager started; it moves and "
					   "resizes the window"
					 : "the EWMH window manager is gone; the titlebar "
					   "moves and resizes the window itself");
	/* The rectangle to leave fullscreen or maximized at is this file's to
	 * keep with no manager and the manager's with one: a window the manager
	 * left in either state goes back to where it last was without them. */
	if (ewmh)
		p->saved_valid = false;
	else if (p->ewmh && (a->is_fullscreen || a->is_maximized) &&
			 p->norm_valid) {
		p->saved_x     = p->norm_x;
		p->saved_y     = p->norm_y;
		p->saved_w     = p->norm_w;
		p->saved_h     = p->norm_h;
		p->saved_valid = true;
	}
	p->ewmh     = ewmh;
	p->fs_asked = false;
	wm_watch(p, ewmh ? child : XCB_NONE);
	p->publish_pending = true;
}

static void outputs_flush(App *a)
{
	struct BackendState *p = a->backend_state;
	/* The manager first: what follows is laid out on its paths or ours. */
	if (p->wm_stale) {
		p->wm_stale = false;
		wm_check_read(a);
	}
	wm_state_settle(a);
	/* The desktop's density, once for a burst of RESOURCE_MANAGER edits:
	 * reading it is a round trip through the server, and a theme change or a
	 * GTK program merging its resources sends several in a row. */
	if (p->scale_stale) {
		p->scale_stale = false;
		const int s    = scale_from_resource_manager(p, resources_ask(p));
		if (s != p->xft_scale120) {
			p->xft_scale120 = s;
			set_size_hints(a); /* the floor is in pixels */
			/* At the scale actually resolved, which a caller's override
			 * may not let the desktop's change: rebuilding at the raw
			 * one would cut every shape again for a scale that stands. */
			cursors_rebuild(a, x11_resolve_scale120(a));
			p->publish_pending = true;
		}
	}
	/* After a list is read, alone or as part of the re-read below. */
	if (p->refresh_stale && !p->outputs_stale) {
		x11_refresh_read(p);
		x11_publish_output(a, true);
	}
	if (!p->outputs_stale && !p->work_area_stale)
		return;
	/* The work area on both paths: a screen that changed moved the shell's
	 * panels with it. Both asked before either is taken. */
	const bool monitors       = p->outputs_stale;
	const unsigned int seq    = monitors ? x11_monitors_ask(p) : 0;
	const X11WorkAreaAsk area = x11_work_area_ask(p);
	/* The monitor the window is on, by name, before the list is another. */
	char was[sizeof p->monitors[0].name] = "";
	if (p->published_monitor >= 0 && p->published_monitor < p->monitor_count)
		memcpy(was, p->monitors[p->published_monitor].name, sizeof was);
	if (monitors)
		x11_monitors_take(p, seq);
	x11_work_area_take(p, area);
	p->outputs_stale = p->work_area_stale = false;
	if (p->refresh_stale)
		x11_refresh_read(p);
	if (monitors && !p->ewmh)
		bring_on_screen(a, was);
	x11_publish_output(a, true);
}

static void publish_flush(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->publish_pending)
		return;
	p->publish_pending = false;
	x11_publish_size(a);
}

/* ---- cursors --------------------------------------------------------------
 *
 * Cut from the core cursor font, lazily, because themed cursors need libXcursor
 * or libxcb-cursor on the link line. The font is what bounds FnlCursor: it has
 * corners and single-axis double arrows, no diagonal one. */
static const uint16_t CURSOR_GLYPH[X11_CURSOR_COUNT] = {
	[X11_CURSOR_DEFAULT]     = 68,  /* XC_left_ptr            */
	[X11_CURSOR_N]           = 138, /* XC_top_side            */
	[X11_CURSOR_S]           = 16,  /* XC_bottom_side         */
	[X11_CURSOR_W]           = 70,  /* XC_left_side           */
	[X11_CURSOR_E]           = 96,  /* XC_right_side          */
	[X11_CURSOR_NW]          = 134, /* XC_top_left_corner     */
	[X11_CURSOR_NE]          = 136, /* XC_top_right_corner    */
	[X11_CURSOR_SW]          = 12,  /* XC_bottom_left_corner  */
	[X11_CURSOR_SE]          = 14,  /* XC_bottom_right_corner */
	[X11_CURSOR_TEXT]        = 152, /* XC_xterm               */
	[X11_CURSOR_POINTER]     = 60,  /* XC_hand2               */
	[X11_CURSOR_CROSSHAIR]   = 34,  /* XC_crosshair           */
	[X11_CURSOR_MOVE]        = 52,  /* XC_fleur               */
	[X11_CURSOR_EW]          = 108, /* XC_sb_h_double_arrow   */
	[X11_CURSOR_NS]          = 116, /* XC_sb_v_double_arrow   */
	[X11_CURSOR_NOT_ALLOWED] = 0,   /* XC_X_cursor            */
	[X11_CURSOR_WAIT]        = 150, /* XC_watch               */
};

/* fnl_set_cursor()'s shapes, as rows of the table above. */
static const X11Cursor CALLER_CURSORS[] = {
	[FNL_CURSOR_DEFAULT]     = X11_CURSOR_DEFAULT,
	[FNL_CURSOR_TEXT]        = X11_CURSOR_TEXT,
	[FNL_CURSOR_POINTER]     = X11_CURSOR_POINTER,
	[FNL_CURSOR_CROSSHAIR]   = X11_CURSOR_CROSSHAIR,
	[FNL_CURSOR_MOVE]        = X11_CURSOR_MOVE,
	[FNL_CURSOR_EW_RESIZE]   = X11_CURSOR_EW,
	[FNL_CURSOR_NS_RESIZE]   = X11_CURSOR_NS,
	[FNL_CURSOR_NOT_ALLOWED] = X11_CURSOR_NOT_ALLOWED,
	[FNL_CURSOR_WAIT]        = X11_CURSOR_WAIT,
};
_Static_assert(sizeof CALLER_CURSORS / sizeof CALLER_CURSORS[0] ==
				   FNL_CURSOR_WAIT + 1,
			   "a FnlCursor was appended without a glyph for it here");

/* No cursor at all: a one-by-one bitmap with nothing set in it, which is the
 * only way to say it without XFixes. */
static xcb_cursor_t blank_cursor(struct BackendState *p)
{
	if (p->blank_cursor)
		return p->blank_cursor;

	xcb_pixmap_t pix  = xcb_generate_id(p->conn);
	xcb_gcontext_t gc = xcb_generate_id(p->conn);
	xcb_cursor_t cur  = xcb_generate_id(p->conn);

	xcb_create_pixmap(p->conn, 1, pix, p->root, 1, 1);
	/* A new pixmap's contents are undefined, and an undefined bit is a cursor
	 * that is sometimes a dot. */
	const uint32_t zero = 0;
	xcb_create_gc(p->conn, gc, pix, XCB_GC_FOREGROUND, &zero);
	const xcb_rectangle_t r = { 0, 0, 1, 1 };
	xcb_poly_fill_rectangle(p->conn, pix, gc, 1, &r);
	xcb_free_gc(p->conn, gc);

	xcb_create_cursor(p->conn, cur, pix, pix, 0, 0, 0, 0, 0, 0, 0, 0);
	xcb_free_pixmap(p->conn, pix);

	p->blank_cursor = cur;
	return cur;
}

static const char CURSOR_FONT[] = "cursor";
/* The largest cell taken of it, a side, in pixels. */
#define CURSOR_CELL_MAX 256

/* The font's glyph cell, asked once with the font: the largest glyph's
 * rightward reach, how far left one may reach (which the pen's zero would
 * clip), and the ascent that puts the baseline where the cell starts. False
 * where the server will not answer for the font. */
static bool cursor_cell(struct BackendState *p)
{
	if (p->cell_w > 0)
		return true;
	xcb_query_font_cookie_t ck = xcb_query_font(p->conn, p->cursor_font);
	xcb_generic_error_t *err   = NULL;
	xcb_query_font_reply_t *r  = xcb_query_font_reply(p->conn, ck, &err);
	/* Longer than the 32 bytes any reply has, if the server says so. */
	if (!r || err || x11_reply_room(r, 0) < sizeof *r) {
		free(r);
		free(err);
		return false;
	}
	const int left = r->min_bounds.left_side_bearing < 0
						 ? -r->min_bounds.left_side_bearing
						 : 0;
	int w = r->max_bounds.right_side_bearing + left;
	if (w <= 0)
		w = r->max_bounds.character_width;
	if (w <= 0)
		w = 1;
	int h = r->font_ascent + r->font_descent;
	if (h <= 0)
		h = r->max_bounds.ascent + r->max_bounds.descent;
	if (h <= 0)
		h = 1;
	/* A cursor is tens of pixels, and what the font says is scaled and
	 * walked here, on the pump: any client may put a font of this name ahead
	 * of the server's own. Past it, the glyph as the server has it. */
	if (w > CURSOR_CELL_MAX || h > CURSOR_CELL_MAX) {
		free(r);
		return false;
	}
	p->cell_left   = left;
	p->cell_ascent = r->font_ascent > 0 ? r->font_ascent : h;
	p->cell_w      = w;
	p->cell_h      = h;
	free(r);
	return true;
}

/* Both of the shape's glyphs -- the source and its mask, the font's own
 * layout -- drawn into one double-height depth-1 pixmap and read back in one
 * reply: `*sb` and `*mb`, a byte a row in their strides, the caller's to
 * free. The ImageText8 requests are unchecked: a GetImage reply is proof the
 * pixmap exists, and a refused put leaves a blank bitmap -- the fallback a
 * check would ask for, at a wait each. */
static bool cursor_glyph_pair(struct BackendState *p, xcb_pixmap_t pix,
							  xcb_gcontext_t gc, uint16_t glyph,
							  unsigned char **sb, int *sstride,
							  unsigned char **mb, int *mstride)
{
	const uint8_t a = (uint8_t)glyph, b = (uint8_t)(glyph + 1);
	xcb_image_text_8(p->conn, 1, pix, gc, (int16_t)p->cell_left,
					 (int16_t)p->cell_ascent, (const char *)&a);
	xcb_image_text_8(p->conn, 1, pix, gc, (int16_t)p->cell_left,
					 (int16_t)(p->cell_h + p->cell_ascent), (const char *)&b);

	xcb_generic_error_t *err = NULL;
	xcb_get_image_cookie_t gk = xcb_get_image(
		p->conn, XCB_IMAGE_FORMAT_Z_PIXMAP, pix, 0, 0, (uint16_t)p->cell_w,
		(uint16_t)(2 * p->cell_h), ~0u);
	xcb_get_image_reply_t *r = xcb_get_image_reply(p->conn, gk, &err);
	if (!r || err) {
		free(r);
		free(err);
		return false;
	}
	/* A depth-1 pixmap's scanline pad is the server's, 32 bits on every
	 * server measured; the reply's length says whether it was this one. A
	 * reply shorter than the cell -- not one a conforming server sends -- is
	 * no glyph at all. */
	const int len  = xcb_get_image_data_length(r);
	const int need = (p->cell_w + 7) / 8;
	const int rows = 2 * p->cell_h;
	int row        = rows > 0 ? len / rows : 0;
	if (row * rows != len || row < need) {
		free(r);
		return false;
	}
	unsigned char *out = malloc((size_t)row * (size_t)rows);
	if (!out) {
		free(r);
		return false;
	}
	memcpy(out, xcb_get_image_data(r), (size_t)row * (size_t)rows);
	free(r);
	*sb = malloc((size_t)row * (size_t)p->cell_h);
	*mb = malloc((size_t)row * (size_t)p->cell_h);
	if (!*sb || !*mb) {
		free(*sb);
		free(*mb);
		*sb = *mb = NULL;
		free(out);
		return false;
	}
	memcpy(*sb, out, (size_t)row * (size_t)p->cell_h);
	memcpy(*mb, out + (size_t)row * (size_t)p->cell_h,
		   (size_t)row * (size_t)p->cell_h);
	free(out);
	*sstride = *mstride = row;
	return true;
}

/* The server's bitmap format, from its setup: a row is scanline units of
 * `unit` bits, each unit's bytes in the image byte order and its pixels in
 * the bitmap bit order, and a row padded to `pad` bits. A depth-1 image both
 * ways -- a glyph read back, a cursor put -- is in this format. */
typedef struct BitFormat {
	int unit, pad;
	bool lsb_bits, lsb_bytes;
} BitFormat;

static BitFormat bit_format(xcb_connection_t *c)
{
	const xcb_setup_t *s = xcb_get_setup(c);
	BitFormat f = {
		.unit      = s->bitmap_format_scanline_unit,
		.pad       = s->bitmap_format_scanline_pad,
		.lsb_bits  = s->bitmap_format_bit_order == XCB_IMAGE_ORDER_LSB_FIRST,
		.lsb_bytes = s->image_byte_order == XCB_IMAGE_ORDER_LSB_FIRST,
	};
	/* The protocol allows 8, 16 and 32 for either; anything else is read
	 * as the one every server measured has. */
	if (f.unit != 8 && f.unit != 16 && f.unit != 32)
		f.unit = 32;
	if (f.pad != 8 && f.pad != 16 && f.pad != 32)
		f.pad = 32;
	return f;
}

/* Pixel `x` of a row: its byte, and the bit in that byte. */
static size_t bit_at(const BitFormat *f, int x, unsigned *bit)
{
	const int u    = x / f->unit, b = x % f->unit;
	const int sig  = f->lsb_bits ? b : f->unit - 1 - b; /* in the unit */
	const int nb   = f->unit / 8;
	const int byte = f->lsb_bytes ? sig / 8 : nb - 1 - sig / 8;
	*bit           = (unsigned)(sig % 8);
	return (size_t)u * (size_t)nb + (size_t)byte;
}

/* Nearest-neighbour, so a 2:1 cursor is the font's pixels doubled rather than
 * a filter's guess at them; `dw` by `dh`, the rows padded for PutImage. A
 * row's bytes are read in whole units, so the source stride is a unit's
 * multiple, as the server's pad is. */
static unsigned char *bitmap_scale(const BitFormat *f,
								   const unsigned char *bits, int stride, int w,
								   int h, int dw, int dh, int *dstride)
{
	const int ds       = ((dw + f->pad - 1) / f->pad) * (f->pad / 8);
	unsigned char *out = calloc((size_t)ds * (size_t)dh, 1);
	if (!out)
		return NULL;
	for (int y = 0; y < dh; y++) {
		const int sy = (int)((long)y * h / dh);
		const unsigned char *src = bits + (size_t)sy * (size_t)stride;
		for (int x = 0; x < dw; x++) {
			const int sx = (int)((long)x * w / dw);
			unsigned sb, db;
			const size_t si = bit_at(f, sx, &sb);
			if (si >= (size_t)stride || !((src[si] >> sb) & 1u))
				continue;
			const size_t di = bit_at(f, x, &db);
			if (di < (size_t)ds)
				out[(size_t)y * (size_t)ds + di] |= (unsigned char)(1u << db);
		}
	}
	*dstride = ds;
	return out;
}

/* One shape cut from the font and scaled to `s120`, or XCB_NONE where the
 * server would not render it. The hotspot is the glyph's origin, as a
 * CreateGlyphCursor's is, which 100% uses. */
static xcb_cursor_t cursor_scaled(struct BackendState *p, X11Cursor which,
								  int s120)
{
	const uint16_t glyph = CURSOR_GLYPH[which];
	if (!cursor_cell(p))
		return XCB_NONE;

	const int dw = ((p->cell_w * s120 + 60) / 120) > 0
					   ? (p->cell_w * s120 + 60) / 120
					   : 1;
	const int dh = ((p->cell_h * s120 + 60) / 120) > 0
					   ? (p->cell_h * s120 + 60) / 120
					   : 1;

	xcb_pixmap_t bp   = xcb_generate_id(p->conn);
	xcb_gcontext_t gc = xcb_generate_id(p->conn);
	bool ok           = false;
	unsigned char *sb = NULL, *mb = NULL, *ds = NULL, *dm = NULL;
	int sstride = 0, mstride = 0, dstride = 0, mds = 0;
	xcb_cursor_t cur = XCB_NONE;

	/* One pixmap, two rows of cells: the shape's glyph over its mask's. */
	xcb_create_pixmap(p->conn, 1, bp, p->root, (uint16_t)p->cell_w,
					  (uint16_t)(2 * p->cell_h));
	/* Foreground 1 and background 0 on a depth-1 pixmap: the glyph's coverage
	 * as bits, everything else clear. The mask glyph is the shape's own plus
	 * one, the cursor font's layout. Cleared first, with the two the other
	 * way round: a new pixmap's contents are undefined, and the text clears
	 * its glyph's own box alone. */
	const uint32_t gcvals[3] = { 0, 0, (uint32_t)p->cursor_font };
	xcb_create_gc(p->conn, gc, bp,
				  XCB_GC_FOREGROUND | XCB_GC_BACKGROUND | XCB_GC_FONT, gcvals);
	const xcb_rectangle_t cells = { 0, 0, (uint16_t)p->cell_w,
									(uint16_t)(2 * p->cell_h) };
	xcb_poly_fill_rectangle(p->conn, bp, gc, 1, &cells);
	const uint32_t one = 1;
	xcb_change_gc(p->conn, gc, XCB_GC_FOREGROUND, &one);

	if (!cursor_glyph_pair(p, bp, gc, glyph, &sb, &sstride, &mb, &mstride))
		goto out;
	const BitFormat bf = bit_format(p->conn);
	ds = bitmap_scale(&bf, sb, sstride, p->cell_w, p->cell_h, dw, dh, &dstride);
	dm = bitmap_scale(&bf, mb, mstride, p->cell_w, p->cell_h, dw, dh, &mds);
	if (!ds || !dm)
		goto out;

	/* The scaled bitmaps into pixmaps, which is what a cursor is made from.
	 * PutImage's XYBitmap rows are in the server's bitmap format
	 * (bit_format()). Checked rather than queued: a depth the server will not
	 * give them leaves the cursor one it would refuse to set. */
	const xcb_pixmap_t dsp = xcb_generate_id(p->conn);
	const xcb_pixmap_t dmp = xcb_generate_id(p->conn);
	xcb_create_pixmap(p->conn, 1, dsp, p->root, (uint16_t)dw, (uint16_t)dh);
	xcb_create_pixmap(p->conn, 1, dmp, p->root, (uint16_t)dw, (uint16_t)dh);
	/* Unchecked: the CreateCursor below is the check that matters -- a
	 * refused put leaves a blank bitmap it would refuse a pixmap for, and
	 * not the request that is its parent. */
	xcb_put_image(p->conn, XCB_IMAGE_FORMAT_XY_BITMAP, dsp, gc,
				  (uint16_t)dw, (uint16_t)dh, 0, 0, 0, 1, dstride * dh, ds);
	xcb_put_image(p->conn, XCB_IMAGE_FORMAT_XY_BITMAP, dmp, gc,
				  (uint16_t)dw, (uint16_t)dh, 0, 0, 0, 1, mds * dh, dm);
	cur = xcb_generate_id(p->conn);
	/* Where the cell's glyphs were drawn from, scaled, and inside the picture,
	 * or the server refuses the cursor. */
	int hx = (p->cell_left * dw + p->cell_w / 2) / p->cell_w;
	int hy = (p->cell_ascent * dh + p->cell_h / 2) / p->cell_h;
	hx     = hx < 0 ? 0 : hx < dw ? hx : dw - 1;
	hy     = hy < 0 ? 0 : hy < dh ? hy : dh - 1;
	xcb_generic_error_t *e3 = xcb_request_check(
		p->conn, xcb_create_cursor_checked(p->conn, cur, dsp, dmp, 0, 0, 0,
										   0xffff, 0xffff, 0xffff,
										   (uint16_t)hx, (uint16_t)hy));
	if (e3) {
		free(e3);
		cur = XCB_NONE;
	}
	xcb_free_pixmap(p->conn, dsp);
	xcb_free_pixmap(p->conn, dmp);
	ok = cur != XCB_NONE;
out:
	free(sb);
	free(mb);
	free(ds);
	free(dm);
	xcb_free_gc(p->conn, gc);
	xcb_free_pixmap(p->conn, bp);
	return ok ? cur : XCB_NONE;
}

/* A shape at the scale in force. The scale changes only when the desktop's
 * does, and the cached cursors are then the previous size; the one on the
 * window is freed under it, so cursors_rebuild() reapplies it. */
static xcb_cursor_t cursor_load(App *a, X11Cursor which, int s120)
{
	struct BackendState *p = a->backend_state;
	if (which < 0 || which >= X11_CURSOR_COUNT)
		return XCB_NONE;
	if (p->cursors[which] && p->cursor_scale120 == s120)
		return p->cursors[which];

	if (p->cursor_scale120 != s120) {
		for (int i = 0; i < X11_CURSOR_COUNT; i++) {
			if (p->cursors[i]) {
				xcb_free_cursor(p->conn, p->cursors[i]);
				p->cursors[i] = XCB_NONE;
			}
		}
		p->cursor_scale120 = s120;
	}

	if (!p->cursor_font) {
		p->cursor_font = xcb_generate_id(p->conn);
		xcb_open_font(p->conn, p->cursor_font,
					  (uint16_t)(sizeof CURSOR_FONT - 1), CURSOR_FONT);
	}

	/* At the font's own size the glyph cursor is the cursor: the server
	 * draws the same picture the readback would, scaled by nothing.
	 * OpenFont and CreateGlyphCursor are void requests flushed with the map,
	 * so opening and every shape on a 100% desktop cost no wait at all. */
	if (s120 == 120) {
		xcb_cursor_t cur = xcb_generate_id(p->conn);
		xcb_create_glyph_cursor(p->conn, cur, p->cursor_font, p->cursor_font,
								CURSOR_GLYPH[which],
								(uint16_t)(CURSOR_GLYPH[which] + 1), 0, 0, 0,
								0xffff, 0xffff, 0xffff);
		p->cursors[which] = cur;
		return cur;
	}

	xcb_cursor_t cur = cursor_scaled(p, which, s120);
	if (cur == XCB_NONE) {
		/* The font would not say what it holds: the glyph as the server gives
		 * it, at its one size. */
		cur = xcb_generate_id(p->conn);
		xcb_create_glyph_cursor(p->conn, cur, p->cursor_font, p->cursor_font,
								CURSOR_GLYPH[which],
								(uint16_t)(CURSOR_GLYPH[which] + 1), 0, 0, 0,
								0xffff, 0xffff, 0xffff);
	}
	p->cursors[which] = cur;
	return cur;
}

/* Compares first: a pointer crossing the presentable area would otherwise cost
 * a request per motion event. */
static void set_cursor(App *a, X11Cursor which)
{
	struct BackendState *p = a->backend_state;
	if (p->cursor_applied == which)
		return;
	p->cursor_applied = which;

	uint32_t cur;
	if (which == X11_CURSOR_NONE)
		cur = blank_cursor(p);
	else if (which == X11_CURSOR_IMAGE)
		cur = p->image_cursor;
	else
		cur = cursor_load(a, which, x11_resolve_scale120(a));
	xcb_change_window_attributes(p->conn, p->window, XCB_CW_CURSOR, &cur);
}

/* The desktop's scale moved after a cursor was cut: every cached one is the
 * old size, and the one the window holds is freed with them, so the shape it
 * asks for is cut again and put back. Nothing happens before the first cursor
 * was asked for, which keeps the lazy start. */
static void cursors_rebuild(App *a, int s120)
{
	struct BackendState *p = a->backend_state;
	if (p->cursor_scale120 == 0 || p->cursor_scale120 == s120)
		return;
	for (int i = 0; i < X11_CURSOR_COUNT; i++) {
		if (p->cursors[i]) {
			xcb_free_cursor(p->conn, p->cursors[i]);
			p->cursors[i] = XCB_NONE;
		}
	}
	p->cursor_scale120 = s120;
	const X11Cursor on = p->cursor_applied;
	/* "Not known", so the compare cannot skip: the window's cursor is gone
	 * whether or not the shape asked for changed. */
	p->cursor_applied = X11_CURSOR_UNKNOWN;
	set_cursor(a, on);
}

/* ---- the client titlebar --------------------------------------------------
 *
 * The layout and the hit test are the core's. A drag or an edge press is handed
 * to the manager as _NET_WM_MOVERESIZE, which buys its own drag, snap and edge
 * resistance. */

/* _NET_WM_MOVERESIZE's direction codes, which are the EWMH order: the eight
 * edges clockwise from the top-left, then MOVE. */
enum {
	MOVERESIZE_SIZE_TOPLEFT     = 0,
	MOVERESIZE_SIZE_TOP         = 1,
	MOVERESIZE_SIZE_TOPRIGHT    = 2,
	MOVERESIZE_SIZE_RIGHT       = 3,
	MOVERESIZE_SIZE_BOTTOMRIGHT = 4,
	MOVERESIZE_SIZE_BOTTOM      = 5,
	MOVERESIZE_SIZE_BOTTOMLEFT  = 6,
	MOVERESIZE_SIZE_LEFT        = 7,
	MOVERESIZE_MOVE             = 8,
	/* Of a drag asked for before its button was seen to be up. */
	MOVERESIZE_CANCEL           = 11,
};

/* An edge as both vocabularies spell it, side by side so the cursor cannot say
 * one thing while the drag does another. */
typedef struct {
	uint8_t moveresize;
	X11Cursor cursor;
} EdgeCodes;

static const EdgeCodes EDGE_CODES[EDGE_COUNT] = {
	{ MOVERESIZE_MOVE, X11_CURSOR_DEFAULT }, /* 0: not an edge */
	{ MOVERESIZE_SIZE_TOP, X11_CURSOR_N },
	{ MOVERESIZE_SIZE_BOTTOM, X11_CURSOR_S },
	{ MOVERESIZE_SIZE_LEFT, X11_CURSOR_W },
	{ MOVERESIZE_SIZE_RIGHT, X11_CURSOR_E },
	{ MOVERESIZE_SIZE_TOPLEFT, X11_CURSOR_NW },
	{ MOVERESIZE_SIZE_TOPRIGHT, X11_CURSOR_NE },
	{ MOVERESIZE_SIZE_BOTTOMLEFT, X11_CURSOR_SW },
	{ MOVERESIZE_SIZE_BOTTOMRIGHT, X11_CURSOR_SE },
};

/* Indexed by Edge, which is what begin_resize is handed. */
_Static_assert(sizeof EDGE_CODES / sizeof EDGE_CODES[0] == EDGE_COUNT,
			   "EDGE_CODES has drifted from Edge");

/* The caller's image as this window's cursor: false where RENDER cannot
 * make it, and the shape is shown instead. Made once per image; X11 scales
 * no cursor, so the pixels are shown as they are (fenestal.h). */
static bool cursor_image_show(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->image_cursor || p->image_cursor_gen != a->cursor_image_gen) {
		/* An image the server refused is not asked for again: the answer
		 * belongs to that image, and a new one is a new generation. */
		if (p->image_failed_gen == a->cursor_image_gen)
			return false;
		const xcb_cursor_t cur = x11_render_cursor(p, a->cursor_image);
		if (!cur) {
			/* No format is an answer for good; a failed copy is not. */
			if (!p->render_argb)
				fnl_atomic_store_bool(&a->cursor_image_ok, false);
			else
				p->image_failed_gen = a->cursor_image_gen;
			return false;
		}
		if (p->image_cursor)
			xcb_free_cursor(p->conn, p->image_cursor);
		p->image_cursor     = cur;
		p->image_cursor_gen = a->cursor_image_gen;
		/* The same X11Cursor with another cursor behind it. */
		if (p->cursor_applied == X11_CURSOR_IMAGE)
			p->cursor_applied = X11_CURSOR_UNKNOWN;
	}
	set_cursor(a, X11_CURSOR_IMAGE);
	return true;
}

static void cursor_update(App *a, Zone z, Edge edge)
{
	const DecoCursor c = deco_cursor(a, z, edge);
	if (c.kind == DECO_CURSOR_SHAPE && c.image && cursor_image_show(a))
		return;
	set_cursor(a, c.kind == DECO_CURSOR_HIDDEN ? X11_CURSOR_NONE
				  : c.kind == DECO_CURSOR_EDGE ? EDGE_CODES[c.edge].cursor
											   : CALLER_CURSORS[c.shape]);
}

/* ICCCM's and Motif's figures, for the structures laid out by hand below. */
#define ICCCM_INPUT_HINT (1u << 0)
#define ICCCM_STATE_HINT (1u << 1)
#define ICCCM_NORMAL_STATE 1u
#define ICCCM_ICONIC_STATE 3u

#define ICCCM_US_POSITION (1u << 0)
#define ICCCM_P_MIN_SIZE (1u << 4)
#define ICCCM_SIZE_HINTS_WORDS 18
#define ICCCM_SIZE_HINTS_X 1
#define ICCCM_SIZE_HINTS_Y 2
#define ICCCM_SIZE_HINTS_MIN_W 5
#define ICCCM_SIZE_HINTS_MIN_H 6

#define MWM_HINTS_DECORATIONS (1u << 1)

/* ---- window state ---------------------------------------------------------
 *
 * Asked for rather than set: the manager owns the answer and reports it through
 * _NET_WM_STATE, so nothing on the managed path writes App::is_fullscreen. With
 * no EWMH manager this backend does the arithmetic itself. */

/* A ClientMessage to the root under the mask ICCCM and EWMH both name, which
 * is what delivers it to the window manager. */
static void root_send(struct BackendState *p,
					  const xcb_client_message_event_t *ev)
{
	xcb_send_event(p->conn, 0, p->root,
				   XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY |
					   XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT,
				   (const char *)ev);
}

static void root_message(struct BackendState *p, xcb_atom_t type, uint32_t d0,
						 uint32_t d1, uint32_t d2, uint32_t d3, uint32_t d4)
{
	const xcb_client_message_event_t ev = {
		.response_type = XCB_CLIENT_MESSAGE,
		.format        = 32,
		.sequence      = 0,
		.window        = p->window,
		.type          = type,
		.data          = { .data32 = { d0, d1, d2, d3, d4 } },
	};
	root_send(p, &ev);
}

/* One _NET_WM_STATE change, as the client message EWMH specifies: action,
 * up to two atoms, and a source indication of 1 for a normal application. */
static void wm_state_set(struct BackendState *p, xcb_atom_t a1, xcb_atom_t a2,
						 bool on)
{
	root_message(p, p->atom[FNL_ATOM_NET_WM_STATE], on ? 1u : 0u, a1, a2, 1u,
				 0u);
}

/* ---- one size at a time, with no manager ----------------------------------
 *
 * With no manager this backend sizes its own window -- a step of a drag, a
 * caller's size, fullscreen -- and nothing waited for a frame at the last
 * size before the next: NVIDIA's own driver calls a swapchain out of date
 * as soon as the window has moved on, a rebuild there is 11 ms, and at
 * sixty sizes a second most never drew. tools/probe/wsidrag.c at 60: sizes
 * that reached the screen with a frame, 24 and 35 a second on aspire's and
 * schenker's NVIDIA GPUs; holding each size until a frame at the last had
 * been presented, 56 and 53, and Intel's 59 to 57 against 59. Win32's rule
 * (size_await()), and for the reason it has. A manager holds the window to
 * its sync request instead, so this is the unmanaged window's alone.
 *
 * Held for SIZE_HOLD_S at most, for a frame that is not owed -- a window
 * unmapped, or a device lost -- and the latest asked for applied then: the
 * ones between are never the window's. A move at the size the window has is
 * not held, unless a size is, which it then rides with. */
#define SIZE_HOLD_S 0.25

/* Whether the frame last presented is at the size last given, to within the
 * pixel the point round trip costs: the window's pixels go to the loop as
 * points (x11_publish_size()) and come back scaled, and off 100 % the two
 * roundings do not always return the same pixel -- 200 becomes 199 at 240
 * in 120ths, 202 becomes 203 at 180. Compared exactly, a drag at such a
 * scale never found its frame and fell back to SIZE_HOLD_S's four sizes a
 * second; a pixel either way is still a frame at the size asked for, which
 * is all this decides. */
static bool size_shown(const struct BackendState *p)
{
	const int dw = (int)fnl_atomic_load_u32(&p->shown_w) - p->given_w;
	const int dh = (int)fnl_atomic_load_u32(&p->shown_h) - p->given_h;
	return dw >= -1 && dw <= 1 && dh >= -1 && dh <= 1;
}

/* The protocol's sizes are 16 bits wide and its coordinates as many with a
 * sign: a side past this is taken as its low half, or as one no position in
 * the window can be told of. */
#define WIN_SIDE_MAX 32767

static int win_side(int v)
{
	return v < 1 ? 1 : v > WIN_SIDE_MAX ? WIN_SIDE_MAX : v;
}

static void size_apply(struct BackendState *p, uint16_t mask, int x, int y,
					   int w, int h)
{
	uint32_t v[4];
	int n = 0;
	if (mask & XCB_CONFIG_WINDOW_X)
		v[n++] = (uint32_t)x;
	if (mask & XCB_CONFIG_WINDOW_Y)
		v[n++] = (uint32_t)y;
	if (mask & XCB_CONFIG_WINDOW_WIDTH)
		v[n++] = (uint32_t)w;
	if (mask & XCB_CONFIG_WINDOW_HEIGHT)
		v[n++] = (uint32_t)h;
	xcb_configure_window(p->conn, p->window, mask, v);
	if (mask & XCB_CONFIG_WINDOW_WIDTH)
		p->given_w = w;
	if (mask & XCB_CONFIG_WINDOW_HEIGHT)
		p->given_h = h;
	if (mask & (XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT))
		p->given_at = now_seconds();
	p->held = false;
	/* Here and not at the present that woke the pump: the first present
	 * after a size is held may still be at the extent before the one
	 * given, and a flag it spent would leave the frame that is at it to
	 * wake nobody, and the size to wait out the hold. */
	fnl_atomic_store_bool(&p->held_wake, false);
}

/* Give the window this geometry now, or hold it. `mask` is ConfigureWindow's,
 * of X, Y, WIDTH and HEIGHT. */
static void size_give(struct BackendState *p, uint16_t mask, int x, int y,
					  int w, int h)
{
	const uint16_t size = XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT;
	if (!(mask & XCB_CONFIG_WINDOW_WIDTH))
		w = p->held ? p->held_w : p->given_w;
	if (!(mask & XCB_CONFIG_WINDOW_HEIGHT))
		h = p->held ? p->held_h : p->given_h;
	w = win_side(w);
	h = win_side(h);
	const bool resizes = (mask & size) && (w != p->given_w || h != p->given_h);
	const bool wait    = !p->ewmh && p->given_w > 0 &&
					  (p->held || (resizes && !size_shown(p))) &&
					  now_seconds() - p->given_at < SIZE_HOLD_S;
	if (!wait) {
		/* A geometry still held -- its hold run out, the pump not yet
		 * round to release it -- goes with this one: applied alone, a
		 * size would drop the position held with the last. The size is
		 * the held one already, where this request names none. */
		if (p->held) {
			if (!(mask & XCB_CONFIG_WINDOW_X) &&
				(p->held_mask & XCB_CONFIG_WINDOW_X))
				x = p->held_x;
			if (!(mask & XCB_CONFIG_WINDOW_Y) &&
				(p->held_mask & XCB_CONFIG_WINDOW_Y))
				y = p->held_y;
			mask = (uint16_t)(mask | p->held_mask);
		}
		size_apply(p, mask, x, y, w, h);
		return;
	}
	p->held_mask = (uint16_t)((p->held ? p->held_mask : 0) | mask | size);
	if (mask & XCB_CONFIG_WINDOW_X)
		p->held_x = x;
	if (mask & XCB_CONFIG_WINDOW_Y)
		p->held_y = y;
	p->held_w = w;
	p->held_h = h;
	p->held   = true;
	fnl_atomic_store_bool(&p->held_wake, true);
	/* Asked again after the flag: a frame shown between the test above and
	 * the store found the flag clear and woke nobody, and the pump may be
	 * about to wait the whole hold. */
	if (size_shown(p))
		size_apply(p, p->held_mask, p->held_x, p->held_y, p->held_w, p->held_h);
}

/* From each pump turn: the size held goes out once its turn has come. */
static void size_release(struct BackendState *p)
{
	if (p->held &&
		(size_shown(p) || now_seconds() - p->given_at >= SIZE_HOLD_S))
		size_apply(p, p->held_mask, p->held_x, p->held_y, p->held_w, p->held_h);
}

/* How long the pump may wait with a size held, or -1 with none. */
static int size_wait_ms(const struct BackendState *p)
{
	if (!p->held)
		return -1;
	const double left = p->given_at + SIZE_HOLD_S - now_seconds();
	return left > 0.0 ? (int)(left * 1e3) + 1 : 0;
}

static void window_move_resize(struct BackendState *p, int x, int y, int w,
							   int h)
{
	size_give(p,
			  XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
				  XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT,
			  x, y, w, h);
}

static void save_restore_rect(struct BackendState *p)
{
	if (p->saved_valid)
		return;
	p->saved_x     = p->win_x;
	p->saved_y     = p->win_y;
	p->saved_w     = p->win_w;
	p->saved_h     = p->win_h;
	p->saved_valid = true;
}

/* Fullscreen or maximize with no manager to ask: a size and a position.
 * One saved rectangle serves both, and it is the window with
 * neither on: so the geometry after a change is whichever state is still on,
 * fullscreen over maximized, and the rectangle is put back only when neither
 * is. Restoring it when one of two goes off is a maximized window that
 * leaves fullscreen at its restored size, still flagged maximized. */
static void unmanaged_state_set(App *a, bool *flag, bool on)
{
	struct BackendState *p = a->backend_state;

	*flag = on;
	if (a->is_fullscreen || a->is_maximized) {
		save_restore_rect(p);
		int x, y, w, h;
		const int idx =
			x11_monitor_index_for(p, p->win_x, p->win_y, p->win_w, p->win_h);
		/* Maximized takes the part of the monitor the shell leaves free. */
		x11_monitor_room(p, idx, !a->is_fullscreen, &x, &y, &w, &h);
		window_move_resize(p, x, y, w, h);
	} else if (p->saved_valid) {
		window_move_resize(p, p->saved_x, p->saved_y, p->saved_w, p->saved_h);
		p->saved_valid = false;
	}
	p->publish_pending = true;
	app_mark_urgent(a);
}

static bool on_some_monitor(const struct BackendState *p, int x, int y, int w,
							int h)
{
	for (int i = 0; i < p->monitor_count; i++) {
		const X11Monitor *m = &p->monitors[i];
		if (x < m->x + m->w && m->x < x + w && y < m->y + m->h && m->y < y + h)
			return true;
	}
	return false;
}

static void fit_into(int rx, int ry, int rw, int rh, int *x, int *y, int *w,
					 int *h)
{
	if (*w > rw)
		*w = rw;
	if (*h > rh)
		*h = rh;
	*x = rx + (rw - *w) / 2;
	*y = ry + (rh - *h) / 2;
}

/* With no manager, a window whose monitors changed; `was` is the name of the
 * one it was on. One fullscreen or maximized takes its monitor's rectangle
 * again, which a new mode has made another: the monitor by its name, since
 * the rectangle the window has is the old mode's, and its middle can lie in
 * a neighbour moved up beside the smaller one. And a window left on an
 * output that has gone -- switched off, which is what a desktop does with
 * one pulled out -- is on no screen at all, and nothing else will move it.
 * So this does what a manager would: onto the primary monitor (or the
 * first), centred in its room, no larger than it. Fullscreen and maximized
 * are the monitor's own rectangle again, on the new one. The rectangle saved
 * for leaving them is brought along either way, or leaving would put the
 * window back where nobody can see it. */
static void bring_on_screen(App *a, const char *was)
{
	struct BackendState *p = a->backend_state;
	if (p->monitor_count <= 0 || p->win_w <= 0 || p->win_h <= 0)
		return;
	const bool its = a->is_fullscreen || a->is_maximized;
	int on = -1;
	for (int i = 0; its && i < p->monitor_count && on < 0; i++)
		if (strcmp(p->monitors[i].name, was) == 0)
			on = i;
	if (on < 0 && on_some_monitor(p, p->win_x, p->win_y, p->win_w, p->win_h))
		on = x11_monitor_index_for(p, p->win_x, p->win_y, p->win_w, p->win_h);
	if (on >= 0) {
		if (!its)
			return;
		int x, y, w, h;
		x11_monitor_room(p, on, true, &x, &y, &w, &h);
		if (p->saved_valid && !on_some_monitor(p, p->saved_x, p->saved_y,
											   p->saved_w, p->saved_h))
			fit_into(x, y, w, h, &p->saved_x, &p->saved_y, &p->saved_w,
					 &p->saved_h);
		if (a->is_fullscreen)
			x11_monitor_room(p, on, false, &x, &y, &w, &h);
		if (x != p->win_x || y != p->win_y || w != p->win_w || h != p->win_h)
			window_move_resize(p, x, y, w, h);
		return;
	}

	int idx = 0;
	for (int i = 0; i < p->monitor_count; i++)
		if (p->monitors[i].primary) {
			idx = i;
			break;
		}
	int rx, ry, rw, rh;
	x11_monitor_room(p, idx, true, &rx, &ry, &rw, &rh);
	fnl_log(FNL_LOG_INFO, "the window was on no monitor; moved onto %s",
			p->monitors[idx].name);

	if (p->saved_valid)
		fit_into(rx, ry, rw, rh, &p->saved_x, &p->saved_y, &p->saved_w,
				 &p->saved_h);
	int x = p->win_x, y = p->win_y, w = p->win_w, h = p->win_h;
	if (a->is_fullscreen || a->is_maximized)
		x11_monitor_room(p, idx, !a->is_fullscreen, &x, &y, &w, &h);
	else
		fit_into(rx, ry, rw, rh, &x, &y, &w, &h);
	window_move_resize(p, x, y, w, h);
	/* Taken as done: with nobody to refuse it, the request is the outcome,
	 * and a second re-read of a RandR burst arriving before the
	 * ConfigureNotify must not find the window stranded again. */
	p->win_x           = x;
	p->win_y           = y;
	p->win_w           = w;
	p->win_h           = h;
	p->publish_pending = true;
	app_mark_urgent(a);
}

/* With no manager, the opening size fitted to the room there is. Nothing
 * else declines a size: a window asked for larger than its monitor opens
 * larger than it, the right-hand border and the bar's controls where no
 * pointer reaches -- the default 1280x720 on a 1024x768 output. So the
 * answer a manager would have given is given here, as win32_open() gives
 * it: the room's size at most, the floor's at least, and moved back inside
 * where it now overhangs. Before the map, so it is one window at one size;
 * only the opening size, since one asked for afterwards is the caller's to
 * have filtered. */
static void fit_opening(App *a, int s120)
{
	struct BackendState *p = a->backend_state;
	const int idx =
		x11_monitor_index_for(p, p->win_x, p->win_y, p->win_w, p->win_h);
	int rx, ry, rw, rh;
	x11_monitor_room(p, idx, true, &rx, &ry, &rw, &rh);
	int min_w, min_h;
	deco_min_window(a, false, &min_w, &min_h);
	min_w = scale_pt(min_w, s120);
	min_h = scale_pt(min_h, s120);

	int w = p->win_w < rw ? p->win_w : rw;
	int h = p->win_h < rh ? p->win_h : rh;
	if (w < min_w)
		w = min_w;
	if (h < min_h)
		h = min_h;
	int x = p->win_x, y = p->win_y;
	/* Inside the room the placement core already gives a window on a screen:
	 * the offset kept, then the far edge pulled in, then the near one (the
	 * one this window is on is its own there). */
	const FnlRect room = { rx, ry, rw, rh };
	app_place_on_output(p->win_x, p->win_y, w, h, &room, &room, &x, &y);
	if (x == p->win_x && y == p->win_y && w == p->win_w && h == p->win_h)
		return;
	window_move_resize(p, x, y, w, h);
	p->win_x = x;
	p->win_y = y;
	p->win_w = w;
	p->win_h = h;
}

/* With no manager, a maximized window taken by its bar at this place on the
 * root: out of the state first, as every manager has it, at the size it goes
 * back to and with the pointer as far along the bar as it was. Moved as it
 * is, the window would be neither where maximized is nor anything else, and
 * give no edge to size it by. win_* is written ahead, since the drag's next
 * step is measured in it. */
static void unmanaged_restore_at(App *a, int root_x)
{
	struct BackendState *p = a->backend_state;
	if (!a->is_maximized || a->is_fullscreen || !p->saved_valid ||
		p->win_w <= 0)
		return;
	const double along = (double)(root_x - p->win_x) / p->win_w;
	const int w = p->saved_w, h = p->saved_h;
	const int x = root_x - (int)lround(along * w), y = p->win_y;
	p->saved_x = x;
	p->saved_y = y;
	unmanaged_state_set(a, &a->is_maximized, false);
	p->win_x = x;
	p->win_y = y;
	p->win_w = w;
	p->win_h = h;
}

static void x11_set_fullscreen(App *a, bool on)
{
	struct BackendState *p = a->backend_state;

	if (p->ewmh) {
		/* The window's state moves only when the manager's property change
		 * comes back, so a request is compared with the one in flight where
		 * there is one: a reversal asked inside that round trip would
		 * otherwise look like a no-op and be dropped. */
		const bool pending =
			p->fs_asked && now_seconds() < p->fs_asked_until;
		const bool here = pending ? p->fs_asked_on : a->is_fullscreen;
		if (on == here)
			return;
		p->fs_asked       = true;
		p->fs_asked_on    = on;
		p->fs_asked_until = now_seconds() + FULLSCREEN_WAIT;
		wm_state_set(p, p->atom[FNL_ATOM_NET_WM_STATE_FULLSCREEN],
					 XCB_ATOM_NONE, on);
		/* The state is adopted when the manager's property change arrives;
		 * urgent, so the frame that answers waits for nothing else. */
		app_mark_urgent(a);
		return;
	}
	if (on == a->is_fullscreen)
		return;
	unmanaged_state_set(a, &a->is_fullscreen, on);
}

static void x11_set_maximized(App *a, bool on)
{
	struct BackendState *p = a->backend_state;

	if (p->ewmh) {
		wm_state_set(p, p->atom[FNL_ATOM_NET_WM_STATE_MAXIMIZED_VERT],
					 p->atom[FNL_ATOM_NET_WM_STATE_MAXIMIZED_HORZ], on);
		app_mark_urgent(a);
		return;
	}
	unmanaged_state_set(a, &a->is_maximized, on);
}

/* To the monitor of this name, keeping the window's size and state, where
 * app_place_on_output() puts it in that monitor's room.
 *
 * With no manager the geometry is this backend's to give, as
 * bring_on_screen() gives it: fullscreen and maximized are the new
 * monitor's rectangle, the one saved for leaving them comes along, and
 * the request is taken as done. With one, the window is placed by asking:
 * _NET_MOVERESIZE_WINDOW as a pager (source 2), whose request a manager
 * honours where it may place an application's own ConfigureRequest itself,
 * and at StaticGravity, so the position is the window's and not its
 * frame's, as win_x is. A fullscreen or maximized window is the manager's
 * to place: it leaves the state, is moved, and takes it again there --
 * messages the manager handles in the order sent. The change of monitor
 * comes back with the ConfigureNotify, which publishes it. */
static void x11_set_output(App *a, const char *name)
{
	struct BackendState *p = a->backend_state;
	int to                 = -1;
	for (int i = 0; i < p->monitor_count && to < 0; i++)
		if (strcmp(p->monitors[i].name, name) == 0)
			to = i;
	const int from =
		x11_monitor_index_for(p, p->win_x, p->win_y, p->win_w, p->win_h);
	if (to < 0 || to == from || p->win_w <= 0 || p->win_h <= 0)
		return;
	FnlRect fr, tr;
	x11_monitor_room(p, from, true, &fr.x, &fr.y, &fr.w, &fr.h);
	x11_monitor_room(p, to, true, &tr.x, &tr.y, &tr.w, &tr.h);

	if (!p->ewmh) {
		if (p->saved_valid)
			app_place_on_output(p->saved_x, p->saved_y, p->saved_w, p->saved_h,
								&fr, &tr, &p->saved_x, &p->saved_y);
		int x, y, w = p->win_w, h = p->win_h;
		if (a->is_fullscreen || a->is_maximized)
			x11_monitor_room(p, to, !a->is_fullscreen, &x, &y, &w, &h);
		else
			app_place_on_output(p->win_x, p->win_y, w, h, &fr, &tr, &x, &y);
		window_move_resize(p, x, y, w, h);
		p->win_x           = x;
		p->win_y           = y;
		p->win_w           = w;
		p->win_h           = h;
		p->publish_pending = true;
		app_mark_urgent(a);
		return;
	}

	const xcb_atom_t fs = p->atom[FNL_ATOM_NET_WM_STATE_FULLSCREEN];
	const xcb_atom_t mv = p->atom[FNL_ATOM_NET_WM_STATE_MAXIMIZED_VERT];
	const xcb_atom_t mh = p->atom[FNL_ATOM_NET_WM_STATE_MAXIMIZED_HORZ];
	const bool was_fs = a->is_fullscreen, was_max = a->is_maximized;
	if (was_fs)
		wm_state_set(p, fs, XCB_ATOM_NONE, false);
	if (was_max)
		wm_state_set(p, mv, mh, false);

	/* From the rectangle the window is put back to: fullscreen or
	 * maximized, win_* is the monitor's, which would land the restored
	 * window in the destination's corner. That rectangle is then the
	 * destination's, for a second move before the manager says. */
	const bool norm = (was_fs || was_max) && p->norm_valid;
	int x, y;
	app_place_on_output(norm ? p->norm_x : p->win_x,
						norm ? p->norm_y : p->win_y,
						norm ? p->norm_w : p->win_w,
						norm ? p->norm_h : p->win_h, &fr, &tr, &x, &y);
	if (norm) {
		p->norm_x = x;
		p->norm_y = y;
	}
	/* StaticGravity, x and y given, from a pager. */
	const uint32_t how =
		(uint32_t)XCB_GRAVITY_STATIC | (1u << 8) | (1u << 9) | (2u << 12);
	root_message(p, p->atom[FNL_ATOM_NET_MOVERESIZE_WINDOW], how, (uint32_t)x,
				 (uint32_t)y, 0u, 0u);

	if (was_max)
		wm_state_set(p, mv, mh, true);
	if (was_fs)
		wm_state_set(p, fs, XCB_ATOM_NONE, true);
	app_mark_urgent(a);
}

/* ICCCM's WM_CHANGE_STATE: there is no EWMH message for it, and unmapping the
 * window directly would leave nothing to bring it back. Without a manager this
 * does nothing, for the same reason. */
static void x11_minimize(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->ewmh)
		return;
	root_message(p, p->atom[FNL_ATOM_WM_CHANGE_STATE], ICCCM_ICONIC_STATE, 0u,
				 0u, 0u, 0u);
}

/* Hand an interactive move or resize to the window manager. The ungrab is
 * EWMH's instruction: the press established an automatic grab on this window,
 * and a manager that cannot take the pointer cannot run the drag. */
static void wm_moveresize(App *a, int root_x, int root_y, uint32_t direction,
						  uint8_t button)
{
	struct BackendState *p = a->backend_state;

	xcb_ungrab_pointer(p->conn, XCB_CURRENT_TIME);
	/* The last word is the source indication: a normal application. */
	root_message(p, p->atom[FNL_ATOM_NET_WM_MOVERESIZE], (uint32_t)root_x,
				 (uint32_t)root_y, direction, button, 1u);
	p->left_held = false;
	p->wm_drag   = true;

	/* The manager owns the pointer now, so no leave event is coming for the
	 * button that was lit under it. */
	deco_release(a);
	deco_publish_hover(a, ZONE_CONTENT);
	/* Nor any release: the manager's grab takes it. Each press posted is
	 * released here, as Win32's on_capture_lost() does, or the caller holds
	 * the button, and no finger is the pointer here (touch_begin()), until
	 * it is next pressed; the pen's buttons with it. */
	for (int b = FNL_BUTTON_LEFT; b <= FNL_BUTTON_RIGHT; b++)
		if (a->buttons_down & (1u << b))
			app_pointer_button(a, (FnlButton)b, false, a->ptr_x, a->ptr_y, 0);
	const uint32_t held = FNL_PEN_TIP | FNL_PEN_BARREL_1 | FNL_PEN_BARREL_2;
	if (p->pen_dev && (p->pen_flags & held)) {
		p->pen_flags &= ~held;
		app_pen(a, p->pen_x, p->pen_y, 0.0f, p->pen_tilt_x, p->pen_tilt_y,
				p->pen_flags);
	}
}

/* An 8-bit sRGB colour as a pixel of the root visual, or black where the
 * visual has no masks to place it by. */
static uint32_t rgb_pixel(const struct BackendState *p, const uint8_t rgb[3])
{
	xcb_depth_iterator_t di = xcb_screen_allowed_depths_iterator(p->screen);
	for (; di.rem; xcb_depth_next(&di)) {
		xcb_visualtype_iterator_t vi = xcb_depth_visuals_iterator(di.data);
		for (; vi.rem; xcb_visualtype_next(&vi)) {
			const xcb_visualtype_t *v = vi.data;
			if (v->visual_id != p->screen->root_visual)
				continue;
			if (v->_class != XCB_VISUAL_CLASS_TRUE_COLOR &&
				v->_class != XCB_VISUAL_CLASS_DIRECT_COLOR)
				return p->screen->black_pixel;
			const uint32_t mask[3] = { v->red_mask, v->green_mask,
									   v->blue_mask };
			uint32_t px            = 0;
			for (int i = 0; i < 3; i++) {
				if (!mask[i])
					continue;
				int shift = 0;
				while (!((mask[i] >> shift) & 1u))
					shift++;
				const uint32_t top = mask[i] >> shift;
				px |= ((rgb[i] * top + 127u) / 255u) << shift;
			}
			return px;
		}
	}
	return p->screen->black_pixel;
}

/* The window's background: what the server paints into a window the moment
 * it grows, and what shows there until a frame of the new size arrives --
 * one lavapipe frame, tens of milliseconds, on a server nobody composites.
 * Black alone was a black slab across the titlebar on every widening step.
 * A tile one pixel wide, the library's bar colour above and black below,
 * makes that slab the bar carried on and the letterbox black the frame
 * itself would leave. Remade when the bar, the focus or a taller window
 * than the tile asks; a bar the caller draws, or none, is black throughout. */
static void background_update(App *a)
{
	struct BackendState *p = a->backend_state;
	const int bar =
		deco_client(a->is_fullscreen) && !a->deco_custom
			? scale_pt(deco_bar_h(a, a->is_fullscreen), want_s120(a))
			: 0;
	const bool active = p->focus_in;
	if (p->bg_h >= p->win_h && bar == p->bg_bar &&
		(bar == 0 || active == p->bg_active))
		return;

	int h = p->screen->height_in_pixels;
	if (h < p->win_h)
		h = p->win_h;
	if (h < 1 || h > UINT16_MAX)
		return;

	const xcb_pixmap_t pm = xcb_generate_id(p->conn);
	xcb_create_pixmap(p->conn, p->screen->root_depth, pm, p->window, 1,
					  (uint16_t)h);
	const xcb_gcontext_t gc = xcb_generate_id(p->conn);
	uint32_t fg             = p->screen->black_pixel;
	xcb_create_gc(p->conn, gc, pm, XCB_GC_FOREGROUND, &fg);
	const xcb_rectangle_t all = { 0, 0, 1, (uint16_t)h };
	xcb_poly_fill_rectangle(p->conn, pm, gc, 1, &all);
	if (bar > 0) {
		uint8_t rgb[3];
		app_bar_srgb8(active, rgb);
		fg = rgb_pixel(p, rgb);
		xcb_change_gc(p->conn, gc, XCB_GC_FOREGROUND, &fg);
		const xcb_rectangle_t top = { 0, 0, 1, (uint16_t)(bar < h ? bar : h) };
		xcb_poly_fill_rectangle(p->conn, pm, gc, 1, &top);
	}
	xcb_free_gc(p->conn, gc);
	/* The window keeps its own reference: freed here, the tile lives as
	 * long as it is the background. */
	xcb_change_window_attributes(p->conn, p->window, XCB_CW_BACK_PIXMAP, &pm);
	xcb_free_pixmap(p->conn, pm);

	p->bg_bar    = bar;
	p->bg_h      = h;
	p->bg_active = active;
}

/* The width a resize run here moves in. With nobody compositing, a frame
 * drawn at the old width can land in a window already widened, and Mesa's
 * software present without MIT-SHM sends each row at the image's row pitch,
 * which lavapipe pads to 64 bytes: the padding is uninitialised memory, and
 * it showed as noise down the edge on every widening step. 16 pixels of
 * four bytes is a row with no padding, so only the server's black shows
 * until the next frame. Rounded on every device, since the backend does not
 * know which one draws; on a GPU it costs only a coarser drag. A size the
 * caller asks for is never rounded. */
#define MANUAL_WIDTH_STEP 16

static int manual_width(int w)
{
	return (w + MANUAL_WIDTH_STEP / 2) / MANUAL_WIDTH_STEP * MANUAL_WIDTH_STEP;
}

/* The same for a desktop with no EWMH manager: this backend moves its own
 * window on every motion event. And for a finger under one, which
 * _NET_WM_MOVERESIZE cannot follow (touch_drag_start()). */
static void manual_moveresize(App *a, int root_x, int root_y, uint32_t edge)
{
	struct BackendState *p = a->backend_state;
	int min_w_pt, min_h_pt;
	deco_min_window(a, a->is_fullscreen, &min_w_pt, &min_h_pt);
	const int s120  = want_s120(a);
	const int min_w = scale_pt(min_w_pt, s120);
	const int min_h = scale_pt(min_h_pt, s120);

	int x = p->win_x, y = p->win_y, w = p->win_w, h = p->win_h;

	if (edge == EDGE_NONE) { /* a move */
		x = root_x - p->drag_off_x;
		y = root_y - p->drag_off_y;
	} else {
		const bool T    = edge == EDGE_T || edge == EDGE_TL || edge == EDGE_TR;
		const bool B    = edge == EDGE_B || edge == EDGE_BL || edge == EDGE_BR;
		const bool L    = edge == EDGE_L || edge == EDGE_TL || edge == EDGE_BL;
		const bool R    = edge == EDGE_R || edge == EDGE_TR || edge == EDGE_BR;
		const int right = p->win_x + p->win_w;
		if (L)
			w = manual_width(right - root_x);
		if (R)
			w = manual_width(root_x - p->win_x);
		if (T) {
			h = p->win_y + p->win_h - root_y;
			y = root_y;
		}
		if (B) {
			h = root_y - p->win_y;
		}
		/* The floor, enforced here because there is no manager reading
		 * WM_NORMAL_HINTS, and kept to the step. Anchored: shrinking past it
		 * from a top or left edge must not walk the far edge away. */
		if (w < min_w)
			w = (min_w + MANUAL_WIDTH_STEP - 1) / MANUAL_WIDTH_STEP *
				MANUAL_WIDTH_STEP;
		if (L)
			x = right - w;
		if (h < min_h) {
			if (T)
				y -= min_h - h;
			h = min_h;
		}
	}
	if (p->ewmh) {
		/* A finger's drag under a manager (touch_drag_start()), placed as
		 * x11_set_output() places: StaticGravity, the window's own corner,
		 * and the source a direct action of the user's, which it is. */
		const uint32_t how =
			(uint32_t)XCB_GRAVITY_STATIC | (1u << 8) | (1u << 9) |
			(edge == EDGE_NONE ? 0u : (1u << 10) | (1u << 11)) | (2u << 12);
		root_message(p, p->atom[FNL_ATOM_NET_MOVERESIZE_WINDOW], how,
					 (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h);
		return;
	}
	window_move_resize(p, x, y, w, h);
}

/* ---- pointer capture ------------------------------------------------------
 *
 * A grab confined to the window; DESIGN *Pointer capture*. The warp keeps the
 * confined pointer off the edge and hands the cursor back where the reticle
 * was. It is not what the delta is measured against: see on_motion(). */
static bool grab_confined(struct BackendState *p)
{
	xcb_grab_pointer_reply_t *r = xcb_grab_pointer_reply(
		p->conn,
		xcb_grab_pointer(
			p->conn, 1 /* owner_events: we still get them */, p->window,
			XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE |
				XCB_EVENT_MASK_POINTER_MOTION,
			XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC, p->window,
			blank_cursor(p), XCB_CURRENT_TIME),
		NULL);
	const bool ok = r && r->status == XCB_GRAB_STATUS_SUCCESS;
	free(r);
	return ok;
}

static void x11_capture(App *a)
{
	struct BackendState *p = a->backend_state;
	if (p->captured)
		return;

	const int s120 = want_s120(a);

	if (!grab_confined(p)) {
		/* Somebody else holds the pointer -- a menu, or a manager running a
		 * drag -- and the click stays an ordinary one. */
		fnl_log(FNL_LOG_WARN, "the pointer could not be grabbed; it stays "
							  "uncaptured");
		return;
	}

	p->captured         = true;
	p->grab_suspended   = false;
	a->pointer_captured = true;
	p->warp_x           = p->win_w / 2;
	p->warp_y           = p->win_h / 2;
	p->cap_x            = p->win_x;
	p->cap_y            = p->win_y;
	/* Where the pointer is *now*, not where the warp below is about to put it:
	 * the first deltas are measured against this, and any motion event that
	 * beat the warp to us carries a position in the space the click was in. The
	 * warp's own event moves last_* to the middle when it arrives. */
	p->last_x       = (int)pt_to_pxf(a->ptr_x, s120);
	p->last_y       = (int)pt_to_pxf(a->ptr_y, s120);
	p->warp_pending = true;
	xcb_warp_pointer(p->conn, XCB_NONE, p->window, 0, 0, 0, 0,
					 (int16_t)p->warp_x, (int16_t)p->warp_y);
	set_cursor(a, X11_CURSOR_NONE);

	app_reticle_start(a);
	app_reticle_publish(a);
}

/* The grab goes with the focus and the capture does not, as Win32's clip and
 * Cocoa's detachment do: a confined pointer outlasting the focus is one the
 * user cannot take to the window they switched to. The reticle stays where
 * it was, and the window's cursor becomes an arrow, since the desktop's
 * pointer may now cross it unfocused. */
static void capture_suspend(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->captured || p->grab_suspended)
		return;
	xcb_ungrab_pointer(p->conn, XCB_CURRENT_TIME);
	p->grab_suspended = true;
	p->warp_pending   = false;
	set_cursor(a, X11_CURSOR_DEFAULT);
}

/* The grab again, with the focus back. Refused while another client holds
 * the pointer -- a manager's switcher still running at our focus-in -- and
 * then tried again at its keyboard ungrab and at the next motion over the
 * window (on_focus(), on_motion()). Each try is a round trip on the pump's
 * own thread, and a refusal can last a while, so any try within GRAB_RETRY_S
 * of a refusal waits: a motion burst pays twenty tries a second instead of
 * one an event. */
#define GRAB_RETRY_S 0.05
static void capture_resume(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->captured || !p->grab_suspended || !p->focus_in)
		return;
	if (p->grab_retry_at > 0.0 && now_seconds() < p->grab_retry_at)
		return;
	if (!grab_confined(p)) {
		p->grab_retry_at = now_seconds() + GRAB_RETRY_S;
		return;
	}
	p->grab_retry_at = 0.0;
	p->grab_suspended = false;

	/* Deltas from where the pointer is once grabbed: confine_to has already
	 * pulled one that was outside into the window, and that pull is no
	 * movement of the user's. A round trip, once per focus-in. */
	p->warp_x                    = p->win_w / 2;
	p->warp_y                    = p->win_h / 2;
	p->cap_x                     = p->win_x;
	p->cap_y                     = p->win_y;
	p->last_x                    = p->warp_x;
	p->last_y                    = p->warp_y;
	xcb_query_pointer_reply_t *q = xcb_query_pointer_reply(
		p->conn, xcb_query_pointer(p->conn, p->window), NULL);
	if (q && q->same_screen) {
		p->last_x = q->win_x;
		p->last_y = q->win_y;
	}
	free(q);
	p->warp_pending = true;
	xcb_warp_pointer(p->conn, XCB_NONE, p->window, 0, 0, 0, 0,
					 (int16_t)p->warp_x, (int16_t)p->warp_y);
	set_cursor(a, X11_CURSOR_NONE);
}

static void x11_release(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->captured)
		return;

	/* The desktop cursor comes back where the reticle is -- unless the grab
	 * went with the focus, when the pointer is the user's, somewhere else. */
	int cx, cy;
	const int s120 = want_s120(a);
	app_content_px_rect(a, &cx, &cy, NULL, NULL);
	const int x = cx + (int)(a->cur_px + 0.5);
	const int y = cy + (int)(a->cur_py + 0.5);
	if (!p->grab_suspended) {
		xcb_warp_pointer(p->conn, XCB_NONE, p->window, 0, 0, 0, 0, (int16_t)x,
						 (int16_t)y);
		xcb_ungrab_pointer(p->conn, XCB_CURRENT_TIME);
	}
	p->grab_suspended   = false;
	p->captured         = false;
	a->pointer_captured = false;
	/* The shape follows from the zone under the reticle, not an assumed arrow:
	 * that is the presentable area, where a caller's shape applies. */
	a->ptr_x = px_to_pt(x, s120);
	a->ptr_y = px_to_pt(y, s120);
	Edge edge;
	const Zone z = deco_hit(a, a->ptr_x, a->ptr_y, &edge);
	cursor_update(a, z, edge);

	app_reticle_publish(a);
}

/* The dead zone as a divisor on each axis: the middle half, leaving a quarter
 * of room for the events still in flight. Smaller warps more often; larger
 * risks the confined pointer stopping at the edge mid-flick. */
#define WARP_DEADZONE_DIV 4

/* Put the pointer back in the middle once it has left the dead zone.
 *
 * Flushed on the spot: the pump dispatches every queued event before it
 * flushes, so a warp left in the output buffer is one the pointer spends a
 * whole burst of motion travelling without. */
static void recentre_pointer(App *a, int x, int y)
{
	struct BackendState *p = a->backend_state;
	const int mx           = p->win_w / WARP_DEADZONE_DIV;
	const int my           = p->win_h / WARP_DEADZONE_DIV;
	const int rx = x - p->warp_x, ry = y - p->warp_y;

	/* Inside the dead zone clears the flag as well as declining to warp: a
	 * warp whose own event never came back -- a broken grab, a window that
	 * resized under it -- would otherwise leave the flag set for good and stop
	 * every later re-centring, which is the one failure worse than warping too
	 * often. Being back in the middle half is proof there is nothing owed. */
	if (rx >= -mx && rx <= mx && ry >= -my && ry <= my) {
		p->warp_pending = false;
		return;
	}
	if (p->warp_pending)
		return;

	p->warp_pending = true;
	xcb_warp_pointer(p->conn, XCB_NONE, p->window, 0, 0, 0, 0,
					 (int16_t)p->warp_x, (int16_t)p->warp_y);
	xcb_flush(p->conn);
}

/* ---- properties the window advertises ------------------------------------ */

/* The size floor, as ICCCM's WM_NORMAL_HINTS, which a manager honours *during*
 * the drag. In *pixels*, so it is written again whenever the scale changes --
 * see BackendState::hints_scale120. */
static void set_size_hints(App *a)
{
	struct BackendState *p = a->backend_state;
	int min_w, min_h;
	deco_min_window(a, false, &min_w, &min_h);
	/* Resolved, and not want_scale120: that is the scale last published,
	 * which is none before the first publish and the old one while a change
	 * of density waits for the end of the pump turn. */
	const int s120 = x11_resolve_scale120(a);

	uint32_t hints[ICCCM_SIZE_HINTS_WORDS] = { 0 };
	hints[0]                               = ICCCM_P_MIN_SIZE;
	/* A position the caller named is the user's by ICCCM's reading, which
	 * is what has a manager keep it instead of placing the window itself. */
	if (a->init_positioned) {
		hints[0] |= ICCCM_US_POSITION;
		hints[ICCCM_SIZE_HINTS_X] = (uint32_t)p->win_x;
		hints[ICCCM_SIZE_HINTS_Y] = (uint32_t)p->win_y;
	}
	hints[ICCCM_SIZE_HINTS_MIN_W]          = (uint32_t)scale_pt(min_w, s120);
	hints[ICCCM_SIZE_HINTS_MIN_H]          = (uint32_t)scale_pt(min_h, s120);
	p->hints_scale120                      = s120;

	xcb_change_property(p->conn, XCB_PROP_MODE_REPLACE, p->window,
						XCB_ATOM_WM_NORMAL_HINTS, XCB_ATOM_WM_SIZE_HINTS, 32,
						ICCCM_SIZE_HINTS_WORDS, hints);
}

/* Motif's decoration hint: five CARD32s -- flags, functions, decorations, input
 * mode, status -- and a decorations field of zero is the whole request. Only
 * ever cleared, so there is no state to restore. */
static void clear_motif_decorations(struct BackendState *p)
{
	const uint32_t hints[5] = { MWM_HINTS_DECORATIONS, 0, 0, 0, 0 };
	xcb_change_property(p->conn, XCB_PROP_MODE_REPLACE, p->window,
						p->atom[FNL_ATOM_MOTIF_WM_HINTS],
						p->atom[FNL_ATOM_MOTIF_WM_HINTS], 32, 5, hints);
}

/* Twice: _NET_WM_NAME is UTF-8, and WM_NAME is ICCCM's Latin-1, set to the
 * same bytes for a manager that reads only it. At open and from the drain;
 * the pump's turn flushes it. */
static void x11_set_title(App *a, const char *utf8)
{
	struct BackendState *p = a->backend_state;
	const size_t title_len = strlen(utf8);
	xcb_change_property(p->conn, XCB_PROP_MODE_REPLACE, p->window,
						p->atom[FNL_ATOM_NET_WM_NAME],
						p->atom[FNL_ATOM_UTF8_STRING], 8, (uint32_t)title_len,
						utf8);
	xcb_change_property(p->conn, XCB_PROP_MODE_REPLACE, p->window,
						XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8,
						(uint32_t)title_len, utf8);
}

/* The largest side of a picture _NET_WM_ICON carries: a manager shows a
 * taskbar's and a switcher's sizes, and the property is one request. */
#define X11_ICON_MAX 256

/* _NET_WM_ICON: the set's pictures up to X11_ICON_MAX a side, each as its
 * width, its height and its pixels, a CARDINAL each, 0xAARRGGBB with the
 * alpha straight. Smallest first, as the set is sorted, so where the server
 * takes less than the lot in one request the large ones are what is left
 * out; a set with none that small is given as one picture fitted to
 * X11_ICON_MAX. No icon deletes the property, and the manager shows what
 * it would have without one. At open, for a window made again, and from
 * the drain. */
static void x11_set_icon(App *a)
{
	struct BackendState *p = a->backend_state;
	const AppIcon *ic      = a->icon;
	if (!ic) {
		xcb_delete_property(p->conn, p->window,
							p->atom[FNL_ATOM_NET_WM_ICON]);
		return;
	}
	const size_t room =
		(size_t)xcb_get_maximum_request_length(p->conn) * 4u - 64u;
	AppIconImage one = { X11_ICON_MAX, X11_ICON_MAX, NULL };
	uint8_t *fit     = NULL;
	int n            = 0;
	size_t words     = 0;
	while (n < ic->count && ic->img[n].w <= X11_ICON_MAX &&
		   ic->img[n].h <= X11_ICON_MAX) {
		const size_t add = 2u + (size_t)ic->img[n].w * (size_t)ic->img[n].h;
		if ((words + add) * 4u > room)
			break;
		words += add;
		n++;
	}
	const AppIconImage *pics = ic->img;
	if (n == 0) {
		/* Halved until a request carries it: without BIG-REQUESTS the
		 * largest is a few bytes short of one, and a request too long ends
		 * the connection. */
		while (one.w > 1 && (2u + (size_t)one.w * (size_t)one.w) * 4u > room)
			one.w /= 2;
		one.h = one.w;
		fit   = malloc((size_t)one.w * (size_t)one.h * 4u);
		if (!fit)
			return;
		app_icon_fit(ic, one.w, one.h, fit);
		one.rgba = fit;
		pics     = &one;
		n        = 1;
		words    = 2u + (size_t)one.w * (size_t)one.h;
	}
	uint32_t *data = malloc(words * 4u);
	if (data) {
		uint32_t *o = data;
		for (int i = 0; i < n; i++) {
			const AppIconImage *m = &pics[i];
			*o++                  = (uint32_t)m->w;
			*o++                  = (uint32_t)m->h;
			for (size_t k = 0; k < (size_t)m->w * (size_t)m->h; k++) {
				const uint8_t *s = m->rgba + k * 4u;
				*o++ = (uint32_t)s[3] << 24 | (uint32_t)s[0] << 16 |
					   (uint32_t)s[1] << 8 | s[2];
			}
		}
		xcb_change_property(p->conn, XCB_PROP_MODE_REPLACE, p->window,
							p->atom[FNL_ATOM_NET_WM_ICON], XCB_ATOM_CARDINAL,
							32, (uint32_t)words, data);
	}
	free(data);
	free(fit);
}

static void set_window_properties(App *a)
{
	struct BackendState *p = a->backend_state;

	x11_set_title(a, a->title);
	if (a->icon)
		x11_set_icon(a);

	/* Instance and class, NUL-separated and NUL-terminated: what a manager
	 * matches an icon and a window rule against. The program's own
	 * (FnlInitDesc::app_id and ::app_name). */
	char wm_class[2 * APP_IDENT_MAX];
	const size_t id_n = strlen(a->host->app_id) + 1;
	const size_t name_n = strlen(a->host->app_name) + 1;
	memcpy(wm_class, a->host->app_id, id_n);
	memcpy(wm_class + id_n, a->host->app_name, name_n);
	xcb_change_property(p->conn, XCB_PROP_MODE_REPLACE, p->window,
						XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 8,
						(uint32_t)(id_n + name_n), wm_class);

	/* WM_DELETE_WINDOW makes the close button an event instead of a killed
	 * client; _NET_WM_PING keeps "not responding" off a busy window; and
	 * _NET_WM_SYNC_REQUEST, where the server has SYNC, has a manager show a
	 * new size only once the frame drawn at it has gone to the server --
	 * without it the window wears the new size with the old frame, stretched
	 * or edged in black, until the next one lands. */
	const xcb_atom_t protocols[3] = { p->atom[FNL_ATOM_WM_DELETE_WINDOW],
									  p->atom[FNL_ATOM_NET_WM_PING],
									  p->atom[FNL_ATOM_NET_WM_SYNC_REQUEST] };
	xcb_change_property(p->conn, XCB_PROP_MODE_REPLACE, p->window,
						p->atom[FNL_ATOM_WM_PROTOCOLS], XCB_ATOM_ATOM, 32,
						p->sync_counter ? 3 : 2, protocols);
	if (p->sync_counter)
		xcb_change_property(p->conn, XCB_PROP_MODE_REPLACE, p->window,
							p->atom[FNL_ATOM_NET_WM_SYNC_REQUEST_COUNTER],
							XCB_ATOM_CARDINAL, 32, 1, &p->sync_counter);

	/* EWMH: the pid is only meaningful beside WM_CLIENT_MACHINE. */
	const uint32_t pid = (uint32_t)getpid();
	xcb_change_property(p->conn, XCB_PROP_MODE_REPLACE, p->window,
						p->atom[FNL_ATOM_NET_WM_PID], XCB_ATOM_CARDINAL, 32, 1,
						&pid);
	char host[256];
	if (gethostname(host, sizeof host) == 0) {
		host[sizeof host - 1] = '\0';
		xcb_change_property(p->conn, XCB_PROP_MODE_REPLACE, p->window,
							XCB_ATOM_WM_CLIENT_MACHINE, XCB_ATOM_STRING, 8,
							(uint32_t)strlen(host), host);
	}

	/* An ordinary top-level window: taskbar button, alt-tab, snap. */
	const xcb_atom_t type = p->atom[FNL_ATOM_NET_WM_WINDOW_TYPE_NORMAL];
	xcb_change_property(p->conn, XCB_PROP_MODE_REPLACE, p->window,
						p->atom[FNL_ATOM_NET_WM_WINDOW_TYPE], XCB_ATOM_ATOM, 32,
						1, &type);

	/* WM_HINTS: nine CARD32s, of which three are written. Without InputHint a
	 * manager following ICCCM to the letter may never give this window the
	 * keyboard. */
	uint32_t wm_hints[9] = { 0 };
	wm_hints[0]          = ICCCM_INPUT_HINT | ICCCM_STATE_HINT;
	wm_hints[1]          = 1; /* input: yes            */
	wm_hints[2]          = ICCCM_NORMAL_STATE;
	xcb_change_property(p->conn, XCB_PROP_MODE_REPLACE, p->window,
						XCB_ATOM_WM_HINTS, XCB_ATOM_WM_HINTS, 32, 9, wm_hints);

	set_size_hints(a);

	clear_motif_decorations(p);
}

/* ---- reading the manager's answers --------------------------------------- */

/* What the frame loop is told of the window being shown, from the mapping
 * and the manager's word; true where it went out of sight or came back, and
 * not for a reason that arrived behind the unmap it explains.
 *
 * Only _NET_WM_STATE_HIDDEN says minimized, and not on a shaded window, which
 * a manager may call hidden as well (EWMH). An unmap alone does not: a manager
 * that unmaps the windows of the other desktops sends the same one, and may
 * give them ICCCM's IconicState too. */
static bool publish_hidden(struct BackendState *p)
{
	FnlHiddenReason why = FNL_HIDDEN_NONE;
	if (p->wm_hidden && !p->wm_shaded)
		why = FNL_HIDDEN_MINIMIZED;
	else if (p->wm_hidden || !p->mapped)
		why = FNL_HIDDEN_UNKNOWN;
	const uint32_t was = fnl_atomic_load_u32(&p->hidden);
	fnl_atomic_store_u32(&p->hidden, (uint32_t)why);
	return (was == FNL_HIDDEN_NONE) != (why == FNL_HIDDEN_NONE);
}

/* _NET_WM_STATE: fullscreen, maximize and "hidden by the manager". */
static void read_wm_state(App *a)
{
	struct BackendState *p = a->backend_state;

	bool fs = false, vert = false, horz = false, hidden = false;
	bool shaded = false;

	xcb_get_property_reply_t *r = prop_get(
		p, p->window, p->atom[FNL_ATOM_NET_WM_STATE], XCB_ATOM_ATOM, 64);
	const uint32_t n    = x11_prop_words(r);
	const xcb_atom_t *v = n ? xcb_get_property_value(r) : NULL;
	for (uint32_t i = 0; i < n; i++) {
		const xcb_atom_t at = v[i];
		if (at == p->atom[FNL_ATOM_NET_WM_STATE_FULLSCREEN])
			fs = true;
		if (at == p->atom[FNL_ATOM_NET_WM_STATE_MAXIMIZED_VERT])
			vert = true;
		if (at == p->atom[FNL_ATOM_NET_WM_STATE_MAXIMIZED_HORZ])
			horz = true;
		if (at == p->atom[FNL_ATOM_NET_WM_STATE_HIDDEN])
			hidden = true;
		if (at == p->atom[FNL_ATOM_NET_WM_STATE_SHADED])
			shaded = true;
	}
	free(r);
	p->wm_hidden     = hidden;
	p->wm_shaded     = shaded;
	const bool moved = publish_hidden(p);

	/* Both axes: a window maximized in one direction can still be dragged, and
	 * the titlebar's icon should still offer to make it bigger. */
	const bool mx = vert && horz;
	/* The manager has reached the state last asked of it, if it matches:
	 * the request is answered, whether or not anything else moved. */
	if (p->fs_asked && fs == p->fs_asked_on)
		p->fs_asked = false;
	if (fs == a->is_fullscreen && mx == a->is_maximized && !moved)
		return;

	a->is_fullscreen = fs;
	a->is_maximized  = mx;
	p->publish_pending = true;
	app_mark_urgent(a);
}

/* The read a run of _NET_WM_STATE notifies asked for (BackendState::
 * wm_state_stale), once. */
static void wm_state_settle(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->wm_state_stale)
		return;
	p->wm_state_stale = false;
	read_wm_state(a);
}

/* ---- the event handlers -------------------------------------------------- */

/* win_* kept as the window's restored rectangle while it is in neither
 * state (BackendState::norm_x). */
static void note_normal(App *a, struct BackendState *p)
{
	if (a->is_fullscreen || a->is_maximized)
		return;
	p->norm_x     = p->win_x;
	p->norm_y     = p->win_y;
	p->norm_w     = p->win_w;
	p->norm_h     = p->win_h;
	p->norm_valid = true;
}

/* The window's origin moved under a captured pointer -- into fullscreen, by
 * its left or top edge -- which is no movement of the pointer's: the landing
 * the next delta is measured from moves the other way. And a pointer the
 * window's new rectangle leaves outside is pulled back into it by the server,
 * confine_to's doing, with a motion event of its own behind the
 * ConfigureNotify: the landing goes where that puts it, or leaving
 * fullscreen would turn the view by the distance. Called with the event
 * alone, whatever wrote win_* ahead of it. */
static void capture_follow(struct BackendState *p)
{
	if (!p->captured || p->grab_suspended)
		return;
	p->last_x += p->cap_x - p->win_x;
	p->last_y += p->cap_y - p->win_y;
	p->cap_x = p->win_x;
	p->cap_y = p->win_y;
	if (p->last_x >= p->win_w)
		p->last_x = p->win_w - 1;
	if (p->last_y >= p->win_h)
		p->last_y = p->win_h - 1;
	if (p->last_x < 0)
		p->last_x = 0;
	if (p->last_y < 0)
		p->last_y = 0;
}

static void on_configure(App *a, const xcb_configure_notify_event_t *e,
						 bool synthetic)
{
	struct BackendState *p = a->backend_state;

	if (e->window == p->window) {
		/* A synthetic ConfigureNotify is the one ICCCM makes the manager send
		 * when it moves a window without resizing it, and its coordinates are
		 * root-relative by definition. A real one from a reparenting manager
		 * is relative to the frame, so it contributes the offset inside the
		 * frame and the frame's own configure contributes the rest. */
		if (synthetic) {
			p->win_x = e->x;
			p->win_y = e->y;
			/* The frame's corner follows, and with it how far its parent
			 * is from the root: an outer window of a nesting manager moved
			 * without the frame hearing of it. */
			if (p->parent != p->root && p->parent != XCB_NONE) {
				p->parent_x = e->x - p->child_x;
				p->parent_y = e->y - p->child_y;
				p->nest_x   = p->parent_x - p->parent_rel_x;
				p->nest_y   = p->parent_y - p->parent_rel_y;
			}
		} else {
			p->child_x = e->x;
			p->child_y = e->y;
			p->win_x   = p->parent_x + e->x;
			p->win_y   = p->parent_y + e->y;
		}
		/* Only the configure that moves the size answers a sync request: a
		 * move-only one before it would release the counter with a frame
		 * at the size the window still has, which is the artifact the
		 * handshake exists to prevent. */
		const bool resized =
			e->width != p->win_w || e->height != p->win_h;
		p->win_w = e->width;
		p->win_h = e->height;
		capture_follow(p);
		note_normal(a, p);
		if (resized) {
			p->sync_configured = true;
			p->publish_pending = true;
		} else {
			/* A move carries no size: republishing it would bump the
			 * display's generation -- which the ranking and every event
			 * diffed from it re-read -- and force the output and its list
			 * out, for each step of a drag. Only the output the window is
			 * on can have changed, as when its frame moves (below). No
			 * sync answer is lost: the request armed its own publish where
			 * it arrived, and x11_publish_size() re-arms it while owed. */
			x11_publish_output(a, false);
		}
		return;
	}

	if (e->window == p->parent && p->parent != p->root) {
		p->parent_rel_x = e->x + e->border_width;
		p->parent_rel_y = e->y + e->border_width;
		p->parent_x     = p->parent_rel_x + p->nest_x;
		p->parent_y     = p->parent_rel_y + p->nest_y;
		p->win_x        = p->parent_x + p->child_x;
		p->win_y        = p->parent_y + p->child_y;
		capture_follow(p);
		note_normal(a, p);
		/* Only the position moved, so only the output can have changed. Not
		 * the size, and therefore not the swapchain. */
		x11_publish_output(a, false);
	}
}

static void on_reparent(App *a, const xcb_reparent_notify_event_t *e)
{
	struct BackendState *p = a->backend_state;
	if (e->window != p->window)
		return;

	p->parent       = e->parent;
	p->parent_x     = p->parent_y = 0;
	p->parent_rel_x = p->parent_rel_y = 0;
	p->nest_x       = p->nest_y = 0;
	p->child_x      = e->x;
	p->child_y      = e->y;

	/* Watch the frame the manager just put around us, so its moves arrive as
	 * events rather than as a TranslateCoordinates round trip per drag step.
	 * StructureNotify on a window somebody else owns is allowed -- it is
	 * SubstructureRedirect that only one client may hold. */
	if (p->parent != p->root && p->parent != XCB_NONE) {
		watch_structure(p, p->parent);
		/* And where it is now, which no event will restate: in its parent,
		 * and on the root, which differ under a manager that nests. Both
		 * asked before either is taken, one wait. */
		const xcb_get_geometry_cookie_t gc =
			xcb_get_geometry(p->conn, p->parent);
		const xcb_translate_coordinates_cookie_t tc =
			xcb_translate_coordinates(p->conn, p->parent, p->root, 0, 0);
		xcb_get_geometry_reply_t *g = xcb_get_geometry_reply(p->conn, gc, NULL);
		xcb_translate_coordinates_reply_t *t =
			xcb_translate_coordinates_reply(p->conn, tc, NULL);
		if (g) {
			p->parent_rel_x = g->x + g->border_width;
			p->parent_rel_y = g->y + g->border_width;
		}
		p->parent_x = t ? t->dst_x : p->parent_rel_x;
		p->parent_y = t ? t->dst_y : p->parent_rel_y;
		if (g && t) {
			p->nest_x = p->parent_x - p->parent_rel_x;
			p->nest_y = p->parent_y - p->parent_rel_y;
		}
		free(g);
		free(t);
	}
	p->win_x = p->parent_x + p->child_x;
	p->win_y = p->parent_y + p->child_y;
	capture_follow(p);
	note_normal(a, p);
	p->publish_pending = true;
}

/* Every key held let go of, unheard: the releases go to another client. */
static void keys_drop(App *a)
{
	app_keys_clear(a);
	memset(a->backend_state->key_down, 0, sizeof a->backend_state->key_down);
}

/* A grab -- a manager's, a menu's -- moves the focus without the window
 * having gained or lost anything, and is filtered as a focus change, or a
 * titlebar would go grey at every Alt+Tab begun. The keys are not: what is
 * let go during another client's keyboard grab is the grabber's to hear, so
 * the keys held are dropped as it begins and read afresh as it ends.
 *
 * NotifyPointer is the keyboard reaching the window because the pointer is
 * in it, the focus being an ancestor's or PointerRoot. Under a manager it
 * is filtered too: the manager names the focused window, and a NotifyPointer
 * there is the pointer resting on a window while the focus is between two.
 * With none -- an X server's default focus is PointerRoot -- it is the only
 * word the window ever has that the keys are its. */
static void on_focus(App *a, const xcb_focus_in_event_t *e, bool in)
{
	struct BackendState *p = a->backend_state;
	/* A manager's keyboard grab ending with the focus ours: the pointer grab
	 * it refused at the focus-in can be had now. */
	if (in && e->mode == XCB_NOTIFY_MODE_UNGRAB)
		capture_resume(a);
	if (e->mode == XCB_NOTIFY_MODE_GRAB || e->mode == XCB_NOTIFY_MODE_UNGRAB) {
		if (e->detail != XCB_NOTIFY_DETAIL_POINTER) {
			if (!in)
				keys_drop(a);
			else if (p->focus_in) {
				app_keys_clear(a);
				x11_keys_seed(a);
			}
		}
		return;
	}
	if (e->detail == XCB_NOTIFY_DETAIL_POINTER && p->ewmh)
		return;

	if (in) {
		/* The keys already down, before the caller hears about the focus:
		 * fnl_key_down() should already answer by then. */
		app_keys_clear(a);
		x11_keys_seed(a);
	} else {
		/* Focus loss never delivers the matching releases: drop every held key
		 * so the character does not run off on its own. */
		keys_drop(a);
		/* And an accent waiting for its letter: the letter is somebody
		 * else's now. */
		a->backend_state->compose.dead = 0;
		app_compose_set(a, NULL);
		capture_suspend(a);
	}
	a->backend_state->focus_in = in;
	if (in)
		capture_resume(a);
	app_publish_focus(a, in);
	app_post_focus(a, in);
}

/* fnl_set_cursor() moved the shape. The cursor is an attribute of the window,
 * so this is right wherever the pointer is. Only the cursor is re-decided, not
 * the hover: relighting a button from a position the pointer has left is what
 * LeaveNotify exists to undo. */
static void x11_cursor_changed(App *a)
{
	/* A capture suspended with the focus elsewhere has the arrow up, and
	 * deco_cursor() would answer hidden for it. Its resume and its end each
	 * set the shape. */
	if (a->backend_state->captured && a->backend_state->grab_suspended)
		return;
	Edge edge;
	const Zone z = deco_hit(a, a->ptr_x, a->ptr_y, &edge);
	cursor_update(a, z, edge);
}

/* ---- the touchscreen -------------------------------------------------------
 *
 * XInput 2.2's touch (x11_ext.c). Every finger is the caller's
 * FNL_EVENT_TOUCH_* (app_touch()), and the first is also the pointer: the
 * window's touch selection ends the server's emulation of one for this
 * window, so it is made here as the server made it -- a left press where it
 * lands, the pointer's motion while it moves, the release where it lifts.
 * The bar, its controls and the caller's clicks work under a finger as
 * under the mouse; FnlInitDesc::no_touch_pointer keeps those pointer events
 * from the caller and not from the bar. DESIGN *Touch and pen*. */

static int touch_find(const struct BackendHostState *hs, const App *a,
					  uint32_t id)
{
	for (int i = 0; i < hs->touch_n; i++)
		if (hs->touches[i].win == a && hs->touches[i].id == id)
			return i;
	return -1;
}

static void touch_forget(struct BackendHostState *hs, int i)
{
	hs->touches[i] = hs->touches[--hs->touch_n];
}

/* The server's ids count up from 1 for the server's life: FnlTouchEvent's
 * is an int, and a contact's id need only be its own while it is down. */
static int touch_id_of(uint32_t id)
{
	return (int)(id & 0x7fffffffu);
}

/* The pointer contact's end, however it ended -- lifted, cancelled, or
 * taken for a move. The release goes out for every one, so a caller that
 * saw the press never holds a button nothing releases. Reached from inside
 * the contact's own press as well (touch_drag_start() from deco_press()),
 * so the pointer's touch mark is put back as found. */
static void touch_end(App *a)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = p->host;
	if (hs->touch_window != a)
		return;
	hs->touch_window = NULL;
	const bool was   = a->touch_driving;
	app_pointer_from_touch(a, true);
	app_pointer_button(a, FNL_BUTTON_LEFT, false, a->ptr_x, a->ptr_y, 0);
	if (!p->ptr_inside)
		app_pointer_presence(a, false, a->ptr_x, a->ptr_y);
	app_pointer_from_touch(a, was);
}

/* A finger's drag ends with the finger, and not a mouse's begun since. */
static void touch_drag_stop(struct BackendState *p)
{
	if (!p->drag_touch)
		return;
	p->manual_drag = 0;
	p->drag_touch  = false;
}

/* The window's contacts, or those of one device (`source` >= 0), are no
 * longer its: each is cancelled to the caller, a move a finger was running
 * stops, and the pointer's is released. */
static void touch_cancel(App *a, int source)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = p->host;
	for (int i = hs->touch_n - 1; i >= 0; i--) {
		const X11Touch c = hs->touches[i];
		if (c.win != a || (source >= 0 && c.source != source))
			continue;
		touch_forget(hs, i);
		if (c.library) {
			touch_drag_stop(p);
			continue;
		}
		/* A cancel carries no time: it counts from now. */
		app_input_age(a, -1.0);
		app_touch(a, FNL_EVENT_TOUCH_CANCEL, touch_id_of(c.id), c.x, c.y,
				  1.0f);
	}
	if (hs->touch_window == a && touch_find(hs, a, hs->touch_id) < 0) {
		app_input_age(a, -1.0);
		touch_end(a);
	}
}

/* A move or a resize started from the finger that is the pointer -- the
 * bar's drag (deco_drag()), an edge (deco_press()) or fnl_begin_move() --
 * which this backend runs itself, manager or none, a step per update of
 * the finger (manual_moveresize()); false where no finger is the pointer.
 *
 * _NET_WM_MOVERESIZE cannot follow a finger. The touch is this client's,
 * delivered as touch events and not as the pointer events the manager's
 * grab would read, and a grab made after a touch began takes none of it:
 * the windows a touch goes to are fixed at its TouchBegin, "new grabs ...
 * do not affect the window set" (XI2proto *Touch event delivery*). Handed
 * over, the window would stay where it is under a manager waiting for a
 * pointer that never moves. So the move is this backend's, as with no
 * manager -- told to one by _NET_MOVERESIZE_WINDOW -- and the contact is
 * the library's from here, cancelled to the caller as Wayland's is when the
 * compositor takes it. */
static bool touch_drag_start(App *a, Edge edge)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = p->host;
	if (hs->touch_window != a)
		return false;
	const int i = touch_find(hs, a, hs->touch_id);
	if (i < 0)
		return false;
	X11Touch *c    = &hs->touches[i];
	c->library     = true;
	if (!p->ewmh && edge == EDGE_NONE)
		unmanaged_restore_at(a, (int)lround(c->root_x));
	p->drag_off_x  = (int)lround(c->root_x) - p->win_x;
	p->drag_off_y  = (int)lround(c->root_y) - p->win_y;
	p->manual_drag = (int)edge + 1;
	p->drag_touch  = true;
	app_touch(a, FNL_EVENT_TOUCH_CANCEL, touch_id_of(c->id), c->x, c->y,
			  1.0f);
	touch_end(a);
	return true;
}

static void touch_begin(App *a, const X11XiEvent *xe)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = p->host;
	/* A touchpad's fingers are where its pointer is, not on the window,
	 * and are no contacts of the window's. */
	if (xe->event != p->window || x11_xi_indirect(p, xe->sourceid) ||
		touch_find(hs, a, xe->detail) >= 0 || hs->touch_n >= X11_TOUCH_MAX)
		return;
	const int s120 = want_s120(a);
	const double x = px_to_ptf(xe->event_x, s120);
	const double y = px_to_ptf(xe->event_y, s120);
	/* The first contact down anywhere is the pointer, unless the pointer
	 * is captured -- a captured pointer takes no press, as deco_press()
	 * says, and the way out of a capture is the keyboard's, for a finger
	 * as for the mouse -- or a button another device holds is down on the
	 * window, whose drag the finger's press and lift would end. */
	const bool pointer = hs->touch_n == 0 && !hs->touch_window &&
						 !a->pointer_captured && !a->buttons_down;
	hs->touches[hs->touch_n++] = (X11Touch){
		.id = xe->detail, .source = xe->sourceid, .win = a,
		.x = x, .y = y, .root_x = xe->root_x, .root_y = xe->root_y,
		.library = false,
	};
	loop_input_ms(a, xe->time);
	/* Before the pointer's press: whether the contact is the bar's is
	 * asked of the bar as it was before the press changed it, and only of
	 * the contact that is the pointer, which the mark says. */
	app_pointer_from_touch(a, pointer);
	app_touch(a, FNL_EVENT_TOUCH_DOWN, touch_id_of(xe->detail), x, y, 1.0f);
	app_pointer_from_touch(a, false);
	if (!pointer)
		return;
	hs->touch_window = a;
	hs->touch_id     = xe->detail;
	/* Where the pointer is, as far as the window knows: the mouse's next
	 * motion puts its own back. The root's is what a move starts from. */
	a->ptr_x      = x;
	a->ptr_y      = y;
	p->ptr_root_x = (int)lround(xe->root_x);
	p->ptr_root_y = (int)lround(xe->root_y);
	app_pointer_from_touch(a, true);
	if (!p->ptr_inside)
		app_pointer_presence(a, true, x, y);
	app_pointer_motion(a, x, y);
	app_pointer_button(a, FNL_BUTTON_LEFT, true, x, y, xe->time);
	app_pointer_from_touch(a, false);
}

/* TouchPendingEnd is sent only to a client that selected TouchOwnership
 * and does not own the touch, which this one never is (x11_ext.c); an
 * update that carried it would say no more updates come, and is dropped,
 * the end that follows it being the end. */
static void touch_update(App *a, const X11XiEvent *xe)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = p->host;
	const int i                 = touch_find(hs, a, xe->detail);
	if (i < 0 || (xe->flags & X11_XI_PENDING_END))
		return;
	X11Touch *c    = &hs->touches[i];
	const int s120 = want_s120(a);
	c->x           = px_to_ptf(xe->event_x, s120);
	c->y           = px_to_ptf(xe->event_y, s120);
	c->root_x      = xe->root_x;
	c->root_y      = xe->root_y;
	loop_input_ms(a, xe->time);
	if (c->library) {
		if (p->drag_touch && p->manual_drag)
			manual_moveresize(a, (int)lround(c->root_x),
							  (int)lround(c->root_y),
							  (uint32_t)(p->manual_drag - 1));
		return;
	}
	const double x = c->x, y = c->y;
	app_touch(a, FNL_EVENT_TOUCH_MOVE, touch_id_of(xe->detail), x, y, 1.0f);
	if (hs->touch_window != a || xe->detail != hs->touch_id)
		return;
	a->ptr_x      = x;
	a->ptr_y      = y;
	p->ptr_root_x = (int)lround(xe->root_x);
	p->ptr_root_y = (int)lround(xe->root_y);
	app_pointer_from_touch(a, true);
	app_pointer_motion(a, x, y);
	/* Past the slop on the bar this starts the move (touch_drag_start()),
	 * which ends the pointer here. */
	deco_drag(a, x, y);
	app_pointer_from_touch(a, false);
}

/* The finger lifted. Nothing comes after a selection to take an owned
 * touch away (x11_ext.c), so a TouchEnd is a lift and not a cancel. */
static void touch_lift(App *a, const X11XiEvent *xe)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = p->host;
	const int i                 = touch_find(hs, a, xe->detail);
	if (i < 0)
		return;
	const X11Touch c = hs->touches[i];
	touch_forget(hs, i);
	loop_input_ms(a, xe->time);
	if (c.library) {
		touch_drag_stop(p);
		return;
	}
	const int s120 = want_s120(a);
	app_touch(a, FNL_EVENT_TOUCH_UP, touch_id_of(xe->detail),
			  px_to_ptf(xe->event_x, s120), px_to_ptf(xe->event_y, s120),
			  1.0f);
	if (hs->touch_window == a && xe->detail == hs->touch_id)
		touch_end(a);
}

/* ---- the pen ----------------------------------------------------------------
 *
 * A pen is the pointer already: its slave moves the master, whose core
 * events this backend reads like a mouse's, with the buttons the driver
 * gives -- the tip 1, the barrel's 2 and 3, a middle and a right press.
 * What the core events lack is the pen's own reading, which its slave's
 * XI_Motion carries (x11_ext.c) and app_pen() posts beside the pointer's.
 *
 * XInput 2 has no proximity event (XI 1's ProximityOut is not selected
 * beside XI2's), so a pen leaves range here when the pointer is seen to be
 * another's: a core motion with no motion of the pen's ahead of it, the
 * pointer leaving the window, the pen's device gone. A pen lifted out of
 * range and left there is in range until one of those. */

static void pen_out(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->pen_dev)
		return;
	const uint32_t flags = p->pen_flags & FNL_PEN_ERASER;
	p->pen_dev           = 0;
	p->pen_flags         = 0;
	p->pen_moved         = false;
	app_pen(a, p->pen_x, p->pen_y, 0.0f, p->pen_tilt_x, p->pen_tilt_y,
			flags);
}

/* From every core motion that is not a capture's own warp: the slave's
 * event comes before the master's, so a motion with none of the pen's
 * since the last moved the pointer by some other device. */
static void pen_core_motion(App *a)
{
	struct BackendState *p = a->backend_state;
	if (p->pen_dev && !p->pen_moved)
		pen_out(a);
	p->pen_moved = false;
}

static void on_pen(App *a, const X11XiEvent *xe)
{
	struct BackendState *p = a->backend_state;
	if (xe->event != p->window)
		return;
	if (p->pen_dev && p->pen_dev != xe->deviceid)
		pen_out(a);
	if (!p->pen_dev) {
		p->pen_pressure = 0.0f;
		p->pen_tilt_x = p->pen_tilt_y = 0.0f;
	}
	p->pen_dev   = xe->deviceid;
	p->pen_moved = true;
	/* A valuator that did not change may be left out of the event. */
	if (xe->has_pressure)
		p->pen_pressure = xe->pressure;
	if (xe->has_tilt_x)
		p->pen_tilt_x = xe->tilt_x;
	if (xe->has_tilt_y)
		p->pen_tilt_y = xe->tilt_y;
	uint32_t flags = FNL_PEN_IN_RANGE;
	if (xe->eraser)
		flags |= FNL_PEN_ERASER;
	if (xe->buttons & (1u << 1))
		flags |= FNL_PEN_TIP;
	if (xe->buttons & (1u << 2))
		flags |= FNL_PEN_BARREL_1;
	if (xe->buttons & (1u << 3))
		flags |= FNL_PEN_BARREL_2;
	p->pen_flags   = flags;
	const int s120 = want_s120(a);
	p->pen_x       = px_to_ptf(xe->event_x, s120);
	p->pen_y       = px_to_ptf(xe->event_y, s120);
	loop_input_ms(a, xe->time);
	app_pen(a, p->pen_x, p->pen_y, p->pen_pressure, p->pen_tilt_x,
			p->pen_tilt_y, flags);
}

/* A core press or release while a pen is in range is the pen's: its
 * reading goes ahead of the pointer's button, with the button's flag
 * changed. Taken as the pen's on that word alone -- the press of a mouse
 * not moved since the pen was is read as the pen's too; the pen's next
 * motion, whose button state is its own, puts the flags right. */
static void pen_core_button(App *a, const xcb_button_press_event_t *e,
							bool pressed)
{
	struct BackendState *p = a->backend_state;
	if (!p->pen_dev)
		return;
	uint32_t bit;
	switch (e->detail) {
	case XCB_BUTTON_INDEX_1: bit = FNL_PEN_TIP; break;
	case XCB_BUTTON_INDEX_2: bit = FNL_PEN_BARREL_1; break;
	case XCB_BUTTON_INDEX_3: bit = FNL_PEN_BARREL_2; break;
	default: return;
	}
	p->pen_flags   = pressed ? p->pen_flags | bit : p->pen_flags & ~bit;
	const int s120 = want_s120(a);
	p->pen_x       = px_to_ptf(e->event_x, s120);
	p->pen_y       = px_to_ptf(e->event_y, s120);
	app_pen(a, p->pen_x, p->pen_y, p->pen_pressure, p->pen_tilt_x,
			p->pen_tilt_y, p->pen_flags);
}

/* An XInput event, taken apart by x11_xi_event(). */
static void on_xi(App *a, const X11XiEvent *xe)
{
	struct BackendState *p = a->backend_state;
	switch (xe->evtype) {
	case X11_XI_MOTION:
		if (xe->pen)
			on_pen(a, xe);
		break;
	case X11_XI_TOUCH_BEGIN: touch_begin(a, xe); break;
	case X11_XI_TOUCH_UPDATE: touch_update(a, xe); break;
	case X11_XI_TOUCH_END: touch_lift(a, xe); break;
	case X11_XI_HIERARCHY:
		/* What a device gone was doing is cancelled now; the pens are
		 * read again at the turn's end (x11_xi_rescan()). */
		for (int i = 0; i < xe->gone_n; i++) {
			touch_cancel(a, xe->gone[i]);
			if (p->pen_dev == xe->gone[i]) {
				app_input_age(a, -1.0);
				pen_out(a);
			}
		}
		/* More gone than the event could name: every contact, since one
		 * left down waits for an end the server will not send; the pen is
		 * the rescan's. */
		if (xe->gone_more)
			touch_cancel(a, -1);
		break;
	default: break;
	}
}

/* The pointer is at this pixel of the window, which a motion and an enter both
 * say. The event goes first, alongside whatever the library then does. */
static void pointer_at(App *a, int ex, int ey)
{
	const int s120 = want_s120(a);
	a->ptr_x       = px_to_ptf(ex, s120);
	a->ptr_y       = px_to_ptf(ey, s120);
	app_pointer_motion(a, a->ptr_x, a->ptr_y);
}

static void pointer_update(App *a, double x, double y)
{
	Edge edge;
	const Zone z = deco_pointer_at(a, x, y, &edge);
	cursor_update(a, z, edge);
}

static void on_motion(App *a, const xcb_motion_notify_event_t *e)
{
	struct BackendState *p = a->backend_state;

	/* Not from a capture's own warps, which are motion with no pen's ahead of
	 * it and say nothing of who moved the pointer. */
	if (!p->captured || p->grab_suspended)
		pen_core_motion(a);
	if (p->captured && p->grab_suspended) {
		/* Over the window unfocused, or focused with the grab refused: the
		 * desktop's pointer, no movement of the reticle's. */
		capture_resume(a);
		return;
	}
	if (p->captured) {
		/* Against the previous event's landing, never against the middle.
		 *
		 * A warp is a request, and the server runs it when it reaches it.
		 * Every motion event already on its way carries a position from
		 * before that happened, so measured from the middle each would
		 * re-count what the ones before it had reported: a turn that
		 * collected n of them moves the reticle (n+1)/2 times too far, and n
		 * is however many that turn happened to collect. Measured from the
		 * last landing the positions telescope, and the arithmetic does not
		 * care when the warp lands. DESIGN *Pointer capture*. */
		const int dx = e->event_x - p->last_x;
		const int dy = e->event_y - p->last_y;
		p->last_x    = e->event_x;
		p->last_y    = e->event_y;

		/* The warp's own event coming back: it lands exactly on the middle.
		 * Dropped, at the cost of a genuine motion that ends there. */
		if (e->event_x == p->warp_x && e->event_y == p->warp_y) {
			p->warp_pending = false;
			return;
		}
		if (dx == 0 && dy == 0)
			return;

		const int s120 = want_s120(a);
		/* Points, the space the positions a caller is given are in. */
		app_pointer_relative(a, px_to_ptf(dx, s120), px_to_ptf(dy, s120));

		/* Nothing below may run for a capture that has ended: re-centring
		 * would take the desktop cursor a release had just placed on the
		 * reticle and throw it back into the middle of the window. */
		if (!p->captured)
			return;

		app_reticle_move(a, dx, dy);

		recentre_pointer(a, e->event_x, e->event_y);
		return;
	}

	/* Before deco_drag(): x11_begin_move() reads where the pointer is. */
	p->ptr_root_x = e->root_x;
	p->ptr_root_y = e->root_y;
	pointer_at(a, e->event_x, e->event_y);

	deco_drag(a, a->ptr_x, a->ptr_y);

	/* With no window manager the drag is run here, one step per motion
	 * event. A finger's is its own (touch_update()). Only with the left
	 * button held, which a manager would judge by its grab: one asked for
	 * after a tap was over has no release coming to end it. */
	if (p->manual_drag && !p->drag_touch && !(e->state & XCB_BUTTON_MASK_1))
		p->manual_drag = 0;
	if (p->manual_drag && !p->drag_touch)
		manual_moveresize(a, e->root_x, e->root_y,
						  (uint32_t)(p->manual_drag - 1));

	pointer_update(a, a->ptr_x, a->ptr_y);
}

/* A crossing under a capture, which there is only while its grab is away
 * with the focus: kept, and what came of it told as the capture ends
 * (app_pointer_presence()). At the event's own place, App::ptr_x being where
 * the capture began. */
static void crossing_captured(App *a, const xcb_enter_notify_event_t *e,
							  bool entered)
{
	const int s120 = want_s120(a);
	if (a->backend_state->host->touch_window == a)
		return; /* the finger's own presence stands; see on_enter() */
	app_pointer_presence(a, entered, px_to_ptf(e->event_x, s120),
						 px_to_ptf(e->event_y, s120));
}

static void on_enter(App *a, const xcb_enter_notify_event_t *e)
{
	struct BackendState *p = a->backend_state;
	p->ptr_inside          = true;
	if (p->captured) {
		crossing_captured(a, e, true);
		return;
	}
	/* The manager may have set its own. */
	p->cursor_applied = X11_CURSOR_UNKNOWN;
	/* A finger that is the pointer holds the presence it said
	 * (touch_begin()), and this crossing may be its own: the server moves
	 * the sprite with an emulating touch whoever it is delivered to. */
	if (p->host->touch_window == a)
		return;
	/* A caller should hear where: a hover that waits for the pointer to move
	 * again is stale for one that enters and stops. */
	pointer_at(a, e->event_x, e->event_y);
	app_pointer_presence(a, true, a->ptr_x, a->ptr_y);
	pointer_update(a, a->ptr_x, a->ptr_y);
}

static void on_leave(App *a, const xcb_leave_notify_event_t *e)
{
	struct BackendState *p = a->backend_state;
	p->ptr_inside          = false;
	/* Another client took the pointer -- a manager's drag or menu, a
	 * locker -- and with it what a finger on the window was doing. The
	 * touch would still come (the windows it goes to are fixed at its
	 * begin), but to a window the user is no longer working in. A button's
	 * release is the other client's. */
	if (e->mode == XCB_NOTIFY_MODE_GRAB) {
		touch_cancel(a, -1);
		p->left_held = false;
	}
	/* A pen pressed keeps its stroke: the press grabbed the pointer, and its
	 * motion goes on coming here from outside. Not where a grab of another
	 * client's took it. */
	const uint32_t held = FNL_PEN_TIP | FNL_PEN_BARREL_1 | FNL_PEN_BARREL_2;
	if (p->pen_dev &&
		(e->mode == XCB_NOTIFY_MODE_GRAB || !(p->pen_flags & held))) {
		loop_input_ms(a, e->time);
		pen_out(a);
	}
	if (p->captured) {
		crossing_captured(a, e, false);
		return;
	}
	if (p->host->touch_window == a)
		return;
	deco_release(a); /* the press is someone else's now */
	app_pointer_presence(a, false, a->ptr_x, a->ptr_y);
}


/* X11 has no scroll axis: it has four more buttons. */
enum {
	WHEEL_UP    = 4,
	WHEEL_DOWN  = 5,
	WHEEL_LEFT  = 6,
	WHEEL_RIGHT = 7,
};

static void on_button(App *a, const xcb_button_press_event_t *e, bool pressed)
{
	struct BackendState *p = a->backend_state;
	const int s120         = want_s120(a);

	/* Before every early return below, because fnl_begin_move() is answered
	 * from a press and needs where that press was in root coordinates -- as
	 * do x11_begin_move() and x11_begin_resize() under deco_press(). */
	p->ptr_root_x = e->root_x;
	p->ptr_root_y = e->root_y;

	/* The wheel, turned back into a scroll event; the release that follows
	 * each click is dropped. One detent is 1.0 and positive is down: how far
	 * the wheel turned is not in the protocol. */
	if (e->detail >= WHEEL_UP && e->detail <= WHEEL_RIGHT) {
		if (!pressed)
			return;
		double dx = 0.0, dy = 0.0;
		switch (e->detail) {
		case WHEEL_UP: dy = -1.0; break;
		case WHEEL_DOWN: dy = 1.0; break;
		case WHEEL_LEFT: dx = -1.0; break;
		default: dx = 1.0; break;
		}
		/* The event's own position, as press and release use: while
		 * captured, ptr_x/y still hold where the capture began. */
		app_pointer_scroll(a, px_to_ptf(e->event_x, s120),
						   px_to_ptf(e->event_y, s120), dx, dy);
		return;
	}

	/* The three FnlButton names, and nothing for the rest: a side button
	 * reported as some other button would be a click nobody made. */
	FnlButton button;
	switch (e->detail) {
	case XCB_BUTTON_INDEX_1: button = FNL_BUTTON_LEFT; break;
	case XCB_BUTTON_INDEX_2: button = FNL_BUTTON_MIDDLE; break;
	case XCB_BUTTON_INDEX_3: button = FNL_BUTTON_RIGHT; break;
	default: return;
	}

	if (button == FNL_BUTTON_LEFT) {
		if (!pressed && p->wm_drag) {
			/* The release of a drag the manager was asked for, and it
			 * came here: the button was up before the manager had its
			 * grab. Told so, as EWMH asks, or it goes on dragging until
			 * the next click. The caller has had the release already
			 * (wm_moveresize()). */
			p->wm_drag = false;
			root_message(p, p->atom[FNL_ATOM_NET_WM_MOVERESIZE],
						 (uint32_t)e->root_x, (uint32_t)e->root_y,
						 MOVERESIZE_CANCEL, XCB_BUTTON_INDEX_1, 1u);
			return;
		}
		p->left_held = pressed;
		p->wm_drag   = false;
	}

	pen_core_button(a, e, pressed);
	app_pointer_button(a, button, pressed, px_to_ptf(e->event_x, s120),
					   px_to_ptf(e->event_y, s120), e->time);
	/* A drag this backend was running itself ends with the button; a
	 * finger's, with the finger. */
	if (button == FNL_BUTTON_LEFT && !pressed && !p->drag_touch)
		p->manual_drag = 0;
}

/* The two below name a window, and it has to be checked: this client watches
 * the manager's frame as well as its own (see on_reparent), and the frame is
 * mapped, unmapped and destroyed on its own schedule. */
static void on_map(App *a, const xcb_map_notify_event_t *e)
{
	struct BackendState *p = a->backend_state;
	if (e->window != p->window)
		return;
	p->mapped = true;
	/* Shown until the state is read again: one still held is from before. */
	p->wm_hidden = false;
	p->wm_shaded = false;
	(void)publish_hidden(p);
	/* The window exists at a size now, whether or not a ConfigureNotify came
	 * with it -- a manager that grants exactly what was asked for sends none.
	 * This is what ends the wait in x11_window_open(). */
	a->configured      = true;
	p->publish_pending = true;
}

static void on_unmap(App *a, const xcb_unmap_notify_event_t *e)
{
	struct BackendState *p = a->backend_state;
	if (e->window != p->window)
		return;
	/* Iconified, or on another workspace. The size is left alone: coming back
	 * should cost no swapchain rebuild. */
	p->mapped = false;
	(void)publish_hidden(p);
}

static void on_client_message(App *a, const xcb_client_message_event_t *e)
{
	struct BackendState *p = a->backend_state;

	if (e->type != p->atom[FNL_ATOM_WM_PROTOCOLS] || e->format != 32)
		return;

	if (e->data.data32[0] == p->atom[FNL_ATOM_WM_DELETE_WINDOW]) {
		app_close_requested(a);
		return;
	}

	/* The value the counter is to reach once the size that follows is
	 * drawn. Published with the size as the configure's serial once the
	 * ConfigureNotify after it has come, or SYNC_CONFIGURE_WAIT after it
	 * where none does -- a size the window already has -- or the manager
	 * would wait for a frame nothing asks for (x11_publish_size()). */
	if (e->data.data32[0] == p->atom[FNL_ATOM_NET_WM_SYNC_REQUEST]) {
		/* No counter to reach: one the server refused is advertised to
		 * nobody, and a stray request would leave an unanswerable
		 * configure waiting (x11_sync_open() confirms it). */
		if (!p->sync_counter)
			return;
		p->sync_lo = e->data.data32[2];
		fnl_atomic_store_u32(&p->sync_hi, e->data.data32[3]);
		/* Whatever was set last is not this request's answer, though it be
		 * the same number: openbox puts the counter back to 0 at each drag
		 * and asks for 1 again, and a request taken for answered leaves it
		 * waiting out its timers at the second step. Under the lock the
		 * release writes it under. */
		fnl_mutex_lock(&p->sync_lock);
		fnl_atomic_store_u32(&p->sync_set_lo, p->sync_lo - 1u);
		fnl_mutex_unlock(&p->sync_lock);
		p->sync_asked      = true;
		p->sync_configured = false;
		p->sync_deadline   = now_seconds() + SYNC_CONFIGURE_WAIT;
		p->publish_pending = true;
		return;
	}

	if (e->data.data32[0] == p->atom[FNL_ATOM_NET_WM_PING]) {
		/* Bounced back to the root with our window id left in place, as EWMH
		 * asks. */
		xcb_client_message_event_t reply = *e;
		reply.window                     = p->root;
		root_send(p, &reply);
	}
}

static void on_property(App *a, const xcb_property_notify_event_t *e)
{
	struct BackendState *p = a->backend_state;

	if (e->window == p->window) {
		if (e->atom == p->atom[FNL_ATOM_NET_WM_STATE])
			p->wm_state_stale = true;
		else
			x11_clip_property(a, e);
		return;
	}
	if (e->window != p->root)
		return;

	/* The desktop's density changed: everything laid out in points is a
	 * different number of pixels now. Read at the end of the pump, not here:
	 * it is a round trip, and none of the answer can be used before the
	 * turn's end anyway. */
	if (e->atom == XCB_ATOM_RESOURCE_MANAGER) {
		p->scale_stale = true;
		return;
	}
	if (e->atom == p->atom[FNL_ATOM_NET_WORKAREA] ||
		e->atom == p->atom[FNL_ATOM_NET_CURRENT_DESKTOP])
		p->work_area_stale = true;
	if (e->atom == p->atom[FNL_ATOM_NET_SUPPORTING_WM_CHECK])
		p->wm_stale = true;
}

/* One X error, which arrives long after the request that caused it. Capped:
 * see BackendState::errors_logged. */
#define X_ERRORS_LOGGED_MAX 8

static void on_error(App *a, const xcb_generic_error_t *e, const char *which)
{
	struct BackendState *p = a->backend_state;
	if (p->errors_logged >= X_ERRORS_LOGGED_MAX)
		return;
	if (++p->errors_logged == X_ERRORS_LOGGED_MAX) {
		fnl_log(FNL_LOG_WARN, "further X errors are not reported");
		return;
	}
	/* The two connections fail for unrelated reasons. */
	fnl_log(FNL_LOG_WARN,
			"X error %u on the %s connection, request %u.%u "
			"(resource %u)",
			(unsigned)e->error_code, which, (unsigned)e->major_code,
			(unsigned)e->minor_code, (unsigned)e->resource_id);
}

/* Whether an event another client sent is one that clients send: a manager's
 * and a clipboard owner's by ICCCM, a message, and the input a program that
 * types and clicks for its user has no other way to give one window. The
 * rest is the server's alone to say, and sent by anybody else it is a way to
 * have this window closed, hidden, or told who owns the clipboard. */
static bool sent_is_heard(uint8_t type)
{
	switch (type) {
	case XCB_CONFIGURE_NOTIFY:
	case XCB_CLIENT_MESSAGE:
	case XCB_SELECTION_NOTIFY:
	case XCB_KEY_PRESS:
	case XCB_KEY_RELEASE:
	case XCB_BUTTON_PRESS:
	case XCB_BUTTON_RELEASE:
	case XCB_MOTION_NOTIFY: return true;
	default: return false;
	}
}

static void dispatch(App *a, const xcb_generic_event_t *ev)
{
	/* The bit has to come off the type before any comparison. */
	const bool synthetic = (ev->response_type & X11_EVENT_SENT) != 0;
	const uint8_t type   = ev->response_type & (uint8_t)X11_EVENT_TYPE_MASK;
	if (synthetic && !sent_is_heard(type))
		return;

	/* Any event but another _NET_WM_STATE notify reads what the run before
	 * it asked for, ahead of its own handler. */
	struct BackendState *p = a->backend_state;
	if (p->wm_state_stale &&
		!(type == XCB_PROPERTY_NOTIFY &&
		  ((const xcb_property_notify_event_t *)ev)->window == p->window &&
		  ((const xcb_property_notify_event_t *)ev)->atom ==
			  p->atom[FNL_ATOM_NET_WM_STATE]))
		wm_state_settle(a);

	if (x11_present_event(a, ev) || x11_ext_event(p, ev))
		return;
	X11XiEvent xe;
	if (x11_xi_event(p, ev, &xe)) {
		on_xi(a, &xe);
		return;
	}

	switch (type) {
	case 0: on_error(a, (const xcb_generic_error_t *)ev, "window"); break;

	case XCB_CONFIGURE_NOTIFY:
		on_configure(a, (const xcb_configure_notify_event_t *)ev, synthetic);
		break;
	case XCB_REPARENT_NOTIFY:
		on_reparent(a, (const xcb_reparent_notify_event_t *)ev);
		break;
	case XCB_MAP_NOTIFY: on_map(a, (const xcb_map_notify_event_t *)ev); break;
	case XCB_UNMAP_NOTIFY:
		on_unmap(a, (const xcb_unmap_notify_event_t *)ev);
		break;
	case XCB_EXPOSE:
		/* A server nobody composites keeps no window's contents: what was
		 * covered comes back as the background, and a loop at rest would
		 * leave it so until something else moved. The last of a run asks
		 * for the frame; under a compositor these come with a map or a
		 * size alone, which draw anyway. */
		if (((const xcb_expose_event_t *)ev)->count == 0)
			fnl_invalidate(a);
		break;
	case XCB_DESTROY_NOTIFY: {
		/* Ours and not the frame's, or the window would close every time a
		 * manager reparented it back. The manager's own check window is the
		 * manager gone, which leaves the root's property standing: asked
		 * again at the turn's end, it names a window that is not there. */
		const xcb_window_t w = ((const xcb_destroy_notify_event_t *)ev)->window;
		if (w == a->backend_state->window)
			fnl_atomic_store_bool(&a->should_close, true);
		else if (w != XCB_NONE && w == a->backend_state->wm_check) {
			a->backend_state->wm_check = XCB_NONE;
			a->backend_state->wm_stale = true;
		}
		break;
	}

	/* Each input stamped with the server's time first, for
	 * fnl_input_latency_ms(). */
	case XCB_KEY_PRESS:
		loop_input_ms(a, ((const xcb_key_press_event_t *)ev)->time);
		x11_on_key(a, (const xcb_key_press_event_t *)ev, true);
		break;
	case XCB_KEY_RELEASE:
		loop_input_ms(a, ((const xcb_key_press_event_t *)ev)->time);
		x11_on_key(a, (const xcb_key_press_event_t *)ev, false);
		break;

	case XCB_BUTTON_PRESS:
		loop_input_ms(a, ((const xcb_button_press_event_t *)ev)->time);
		on_button(a, (const xcb_button_press_event_t *)ev, true);
		break;
	case XCB_BUTTON_RELEASE:
		loop_input_ms(a, ((const xcb_button_press_event_t *)ev)->time);
		on_button(a, (const xcb_button_press_event_t *)ev, false);
		break;
	case XCB_MOTION_NOTIFY:
		loop_input_ms(a, ((const xcb_motion_notify_event_t *)ev)->time);
		on_motion(a, (const xcb_motion_notify_event_t *)ev);
		break;
	case XCB_ENTER_NOTIFY:
		loop_input_ms(a, ((const xcb_enter_notify_event_t *)ev)->time);
		on_enter(a, (const xcb_enter_notify_event_t *)ev);
		break;
	case XCB_LEAVE_NOTIFY:
		on_leave(a, (const xcb_leave_notify_event_t *)ev);
		break;

	case XCB_FOCUS_IN:
		on_focus(a, (const xcb_focus_in_event_t *)ev, true);
		break;
	case XCB_FOCUS_OUT:
		on_focus(a, (const xcb_focus_in_event_t *)ev, false);
		break;
	case XCB_KEYMAP_NOTIFY:
		x11_keys_at_focus(a, (const xcb_keymap_notify_event_t *)ev);
		break;

	case XCB_CLIENT_MESSAGE:
		on_client_message(a, (const xcb_client_message_event_t *)ev);
		break;
	case XCB_PROPERTY_NOTIFY:
		on_property(a, (const xcb_property_notify_event_t *)ev);
		break;

	case XCB_SELECTION_REQUEST:
		x11_selection_request(a, (const xcb_selection_request_event_t *)ev);
		break;
	case XCB_SELECTION_NOTIFY:
		x11_selection_notify(a, (const xcb_selection_notify_event_t *)ev);
		break;
	case XCB_SELECTION_CLEAR:
		x11_selection_clear(a, (const xcb_selection_clear_event_t *)ev);
		break;

	case XCB_MAPPING_NOTIFY:
		/* Only a server without XKB sends this; x11_ext_event() takes the XKB
		 * form. FnlKey is positional and unaffected; what a key *types*
		 * changed, unless only the pointer's buttons were remapped. */
		if (((const xcb_mapping_notify_event_t *)ev)->request !=
			XCB_MAPPING_POINTER)
			a->backend_state->keymap_stale = true;
		break;

	default: break;
	}
}

/* ---- the event loop -------------------------------------------------------
 *
 * xcb decodes events into a queue of its own, so the socket can be empty while
 * there is still work: the queued pass comes before the wait, and the wait only
 * when it found nothing. The wait may be indefinite because nothing else reads
 * this connection -- see BackendState::conn. */

/* How long one window's events are taken for in a turn. Some cost a round
 * trip, in which another client can make more of them than it took, and a
 * loop that ran to empty would then never come to the other windows, a
 * deadline or a close. Far past what input alone comes to. */
#define DISPATCH_TURN_S 0.05

/* `*cut` is set where the time ran out with events left, which are first in
 * the next turn. */
static bool dispatch_queued(App *a, bool *cut)
{
	struct BackendState *p = a->backend_state;
	const double until     = now_seconds() + DISPATCH_TURN_S;
	xcb_generic_event_t *ev;
	bool any = false;

	while ((ev = xcb_poll_for_queued_event(p->conn))) {
		dispatch(a, ev);
		free(ev);
		any = true;
		if (now_seconds() >= until) {
			*cut = true;
			break;
		}
	}
	return any;
}

static void dispatch_read(App *a)
{
	struct BackendState *p = a->backend_state;
	const double until     = now_seconds() + DISPATCH_TURN_S;
	xcb_generic_event_t *ev;

	/* To empty, so nothing is left for a level-triggered set to report
	 * again; or for as long as a turn has, and what is left is in xcb's
	 * queue, which the next turn takes before it waits. */
	while ((ev = xcb_poll_for_event(p->conn))) {
		dispatch(a, ev);
		free(ev);
		if (now_seconds() >= until)
			break;
	}
}

/* Whatever the presentation engine's connection has decoded and nobody wants:
 * errors, worth a line, and Present events that missed the special queue a
 * destroyed swapchain unregistered. Undrained, the queue only grows.
 *
 * xcb_poll_for_queued_event and never xcb_poll_for_event: the queued form
 * cannot touch the socket, so this does not become a second reader of it. */
static void gfx_drain(App *a)
{
	struct BackendState *p = a->backend_state;
	xcb_generic_event_t *ev;

	if (!p->gfx)
		return;
	while ((ev = xcb_poll_for_queued_event(p->gfx))) {
		if ((ev->response_type & (uint8_t)X11_EVENT_TYPE_MASK) == 0)
			on_error(a, (const xcb_generic_error_t *)ev, "graphics");
		free(ev);
	}
}

/* Block until a window's connection, the wakeup or the uevent socket has
 * something, or the timeout runs out; negative waits indefinitely. Each ready
 * connection's events are dispatched to the window that owns it. */
static void wait_fds(App *a, int timeout_ms)
{
	Host *h                    = a->host;
	struct BackendHostState *hs = app_backend_host(a);
	LoopEvent evs[LOOP_EVENTS];

	const int n = loop_wait(&hs->loop, evs, LOOP_EVENTS, timeout_ms);
	for (int i = 0; i < n; i++) {
		if (evs[i].fd == hs->wake.fd)
			loop_wake_drain(&hs->wake);
		else if (evs[i].fd == hs->uevent_fd)
			loop_uevent_drain(a, hs->uevent_fd);
		else {
			bool conn = false;
			for (App *w = h->windows; w && !conn; w = w->next) {
				struct BackendState *p = w->backend_state;
				if (p && p->conn_watched && p->conn_fd == evs[i].fd) {
					dispatch_read(w);
					conn = true;
				}
			}
			/* No window's connection: a caller's watch, which
			 * fnl_pump() dispatches. */
			if (!conn)
				(void)loop_watch_hit(h, &evs[i]);
		}
	}
}

static int sync_await_ms(struct BackendState *p);
static void sync_await_expire(struct BackendState *p);

/* One turn over every window on the host. This is also where every request
 * made on the pump's thread is flushed -- before the wait, and at the end --
 * so a handler under dispatch() and a vtable entry spent by
 * app_drain_requests() queue theirs and leave it. recentre_pointer() cannot
 * wait, and says why, and x11_update_scale() and x11_pointer_warp(), which may
 * come outside a turn, flush for themselves. */
static void x11_pump(App *a, int timeout_ms)
{
	Host *h = a->host;

	/* Never block with a request unsent, and the flush ahead of the queued
	 * pass rather than between it and the wait: a flush that writes also
	 * reads what the socket holds into xcb's queue, where the wait would
	 * not see it. */
	for (App *w = h->windows; w; w = w->next)
		if (w->backend_state)
			xcb_flush(w->backend_state->conn);

	bool any = false;
	bool cut = false;
	bool refresh_owed = false;
	bool publish_owed = false;
	for (App *w = h->windows; w; w = w->next) {
		struct BackendState *p = w->backend_state;
		if (!p)
			continue;
		if (dispatch_queued(w, &cut))
			any = true;
		if (p->refresh_stale)
			refresh_owed = true;
		/* A publish owed is made by publish_flush() at the turn's end:
		 * nothing else wakes this turn, and a sync request whose
		 * deadline has passed stops bounding the wait below -- the
		 * serial would never be published on a quiet window.
		 * Not while a sync request's configure is still awaited: that
		 * publish is owed by the deadline, which bounds the wait below,
		 * and skipping the wait would spin the pump without reading the
		 * socket the configure is in. */
		const bool sync_owed = p->sync_asked && !p->sync_configured &&
							   now_seconds() < p->sync_deadline;
		if (p->publish_pending && !sync_owed)
			publish_owed = true;
	}
	/* Not with the refresh rates owed: they are read on the turn after the
	 * list, and a window that is left alone once open has no event to wake
	 * that turn -- an idle window would be spaced by no refresh at all. */
	if (!any && !refresh_owed && !publish_owed) {
		int ms = -1;
		for (App *w = h->windows; w; w = w->next) {
			struct BackendState *p = w->backend_state;
			if (!p)
				continue;
			/* For ever, unless a paste is owed: then only for as long as
			 * its owner is given to send the next piece. */
			int wms = loop_wait_ms(p->clip_waiting ? p->clip.deadline
												   : -1.0, -1.0);
			/* And back by a sync request's deadline, where its configure
			 * has not come: the publish that answers it is owed then. The
			 * deadline bounds the wait only while it is in force: once it
			 * has passed, the publish it was for has been made (and
			 * sync_asked left standing for a later configure), and a bound
			 * that is already past is a 0 ms wait on every turn for ever. */
			if (p->sync_asked && !p->sync_configured &&
				now_seconds() < p->sync_deadline) {
				const int sync_ms = loop_wait_ms(p->sync_deadline, -1.0);
				wms = wms < 0 || sync_ms < wms ? sync_ms : wms;
			}
			/* And by a size's hold, which a frame presented also ends. */
			const int held_ms = size_wait_ms(p);
			if (held_ms >= 0)
				wms = wms < 0 || held_ms < wms ? held_ms : wms;
			/* And by a sync value kept for its frame's completion. */
			const int await_ms = sync_await_ms(p);
			if (await_ms >= 0)
				wms = wms < 0 || await_ms < wms ? await_ms : wms;
			if (wms >= 0 && (ms < 0 || wms < ms))
				ms = wms;
		}
		/* And by the caller's own bound, for a loop that is not
		 * fnl_run()'s (fnl_pump()). */
		if (timeout_ms >= 0 && (ms < 0 || timeout_ms < ms))
			ms = timeout_ms;
		wait_fds(a, ms);
	} else if (cut) {
		/* A queue that outlasts its turn is there at every turn, and the
		 * wait would never be come to: what it hears is looked at here. */
		wait_fds(a, 0);
	}
	for (App *w = h->windows; w; w = w->next) {
		struct BackendState *p = w->backend_state;
		if (!p)
			continue;
		size_release(p);
		sync_await_expire(p);
		x11_clip_expire(w);
		/* The devices again after a hierarchy change, once for its burst;
		 * a pen in range that is no pen now has left it. */
		if (p->xi_stale) {
			x11_xi_rescan(p);
			if (p->pen_dev && !x11_xi_is_pen(p, p->pen_dev)) {
				app_input_age(w, -1.0);
				pen_out(w);
			}
		}
		/* One answer per turn, however many events asked for it. */
		outputs_flush(w);
		x11_key_labels_flush(w);
		publish_flush(w);
		background_update(w);
		gfx_drain(w);
		xcb_flush(p->conn);
	}
}

static void x11_wakeup(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (hs && hs->wake.fd >= 0)
		loop_wake(&hs->wake);
}

/* fnl_watch()'s three, over the host's set (backend/loop.h). */
static bool x11_watch_add(App *a, FnlWatch *w)
{
	return loop_watch_add(&app_backend_host(a)->loop, w);
}

static bool x11_watch_set(App *a, FnlWatch *w, uint32_t was)
{
	return loop_watch_set(&app_backend_host(a)->loop, w, was);
}

static void x11_watch_del(App *a, FnlWatch *w)
{
	loop_watch_del(&app_backend_host(a)->loop, w);
}

static FnlResult x11_check_error(App *a)
{
	/* Every window's two connections. A graphics connection that dropped is
	 * as fatal as its window's, and is otherwise reported only as whatever
	 * the next present returns. */
	const char *which = "window";
	int err           = 0;
	for (App *w = a->host->windows; w && !err; w = w->next) {
		struct BackendState *p = w->backend_state;
		if (!p)
			continue;
		err   = xcb_connection_has_error(p->conn);
		which = "window";
		if (!err && p->gfx && (err = xcb_connection_has_error(p->gfx)))
			which = "graphics";
	}
	if (!err)
		return FNL_OK;

	static const char *const WHY[] = {
		"",
		"socket, pipe or stream error",
		"an extension is not supported",
		"out of memory",
		"request longer than the server accepts",
		"the display string would not parse",
		"no such screen",
		"file-descriptor passing failed",
	};
	return fnl_fail(FNL_ERR_NO_DISPLAY, "the %s X connection failed: %s", which,
					err > 0 && err < (int)(sizeof WHY / sizeof WHY[0])
						? WHY[err]
						: "unknown error");
}

/* ---- the backend seam -----------------------------------------------------
 *
 * The pump, check_error() and the window's own close() walk the host's window
 * list and test each window's backend_state: core/backend.h has the rule on
 * which entries may arrive outside a window's open and close. */

/* [render] The frame answering a sync request is about to be presented:
 * the counter is owed, and set by the flush after the present
 * (x11_flush()), so the manager cannot see it before the frame. The present
 * goes out on the graphics connection and the counter on the window's, and
 * nothing orders two connections; after the present has been sent is the
 * nearest this side can come. */
static void x11_ack_configure(App *a, uint32_t serial)
{
	struct BackendState *p = a->backend_state;
	/* Answered, as Win32's and Wayland's acks say: left pending, every frame
	 * after this one would ack and wait again, and the loop would never
	 * rest. */
	fnl_mutex_lock(&a->lock);
	if (a->cfg_serial == serial)
		a->cfg_pending = false;
	fnl_mutex_unlock(&a->lock);
	fnl_mutex_lock(&p->sync_lock);
	p->sync_release = (uint64_t)fnl_atomic_load_u32(&p->sync_hi) << 32 | serial;
	p->sync_presents = a->presents;
	p->sync_due      = true;
	/* A value kept for an earlier frame is spent: this one goes with its
	 * own frame, and is the larger. */
	p->sync_await = false;
	fnl_mutex_unlock(&p->sync_lock);
}

/* The counter set to the value owed, if one is; whether it was, which off
 * the pump is a write that owes the pump a wake (BackendState::conn). */
static bool sync_release_owed(struct BackendState *p) FNL_REQUIRES(p->sync_lock)
{
	p->sync_await = false;
	if (!p->sync_due)
		return false;
	x11_sync_set(p, p->sync_release);
	fnl_atomic_store_u32(&p->sync_set_lo, (uint32_t)p->sync_release);
	p->sync_due = false;
	return true;
}

/* [main] Present answered frames up to this index: a value kept for one of
 * them goes now (x11_ext.c, under no lock). */
void x11_sync_answered(struct BackendState *p, uint64_t index)
{
	fnl_mutex_lock(&p->sync_lock);
	if (p->sync_await && index >= p->sync_await_index)
		sync_release_owed(p);
	fnl_mutex_unlock(&p->sync_lock);
}

/* [main] How long the pump may sleep before a kept value is due anyway;
 * negative for none kept. */
static int sync_await_ms(struct BackendState *p)
{
	fnl_mutex_lock(&p->sync_lock);
	const int ms = loop_wait_ms(
		p->sync_await ? p->sync_await_until : -1.0, -1.0);
	fnl_mutex_unlock(&p->sync_lock);
	return ms;
}

/* [main] A kept value whose completion has not come goes now, and the
 * window's presents are taken for unanswered until one is answered: a
 * presenter that is not Present's would otherwise hold every size its
 * bound. */
static void sync_await_expire(struct BackendState *p)
{
	bool ran_out  = false;
	uint64_t kept = 0;
	fnl_mutex_lock(&p->sync_lock);
	if (p->sync_await && now_seconds() >= p->sync_await_until) {
		kept = p->sync_await_index;
		sync_release_owed(p);
		ran_out = true;
	}
	fnl_mutex_unlock(&p->sync_lock);
	if (!ran_out)
		return;
	if (p->present_log) {
		fnl_mutex_lock(&p->present_lock);
		const int n           = p->present_n;
		const uint64_t oldest = n ? p->present_q[p->present_head] : 0;
		fnl_mutex_unlock(&p->present_lock);
		fnl_log(FNL_LOG_INFO,
				"X11 present: the value kept for frame %llu "
				"ran out, %d queued, the oldest %llu",
				(unsigned long long)kept, n, (unsigned long long)oldest);
	}
	fnl_atomic_store_bool(&p->present_live, false);
	if (!p->sync_await_said) {
		p->sync_await_said = true;
		fnl_log(FNL_LOG_INFO,
				"X11: a frame that answers a size was not "
				"answered by Present within %.0f ms; its "
				"sync value went without it",
				SYNC_SHOWN_WAIT * 1e3);
	}
}

/* [render] The frame about to be presented, queued for the Present
 * extension's completion that will say when it was shown (x11_ext.c):
 * what the frame loop's hold waits on, and the stamp where the caller
 * counts. */
static void x11_frame_request(App *a)
{
	struct BackendState *p = a->backend_state;
	p->present_pushed      = false;
	if (!p->present_opcode)
		return;
	/* A swapchain made again numbers its presents from 1, and the frames still
	 * queued belong to the one it replaced. Mesa drops the presents it had not
	 * sent with the swapchain it retires, and no completion comes for those;
	 * one it had sent may still complete, and which were is not known here.
	 * Keeping them would collide with the new chain's numbers --
	 * the new chain's first present would take the old chain's first entry,
	 * leaving its own queued for ever and the frame that answers a size never
	 * answered. Discarded here, before the new chain's first number is taken;
	 * a sync value kept for one of them goes with them. */
	bool purged        = false;
	uint64_t purged_hw = 0; /* the highest frame index discarded */
	fnl_mutex_lock(&p->present_lock);
	if (p->present_chain_seen != a->present_chain) {
		for (int k = 0; k < p->present_n; k++) {
			const int at = (p->present_head + k) % X11_PRESENT_Q;
			if (p->present_q[at] > purged_hw)
				purged_hw = p->present_q[at];
		}
		purged                = p->present_n > 0;
		p->present_old_hi     = purged ? p->present_ord_next : 0;
		p->present_old_lo =
			purged ? p->present_ord_next + 1u - (uint32_t)p->present_n : 0;
		p->present_old_last   = 0;
		p->present_head       = 0;
		p->present_n          = 0;
		p->present_chain_seen = a->present_chain;
		p->present_ord_next   = 0;
		/* A move to another renderer restarts the numbering under a
		 * presenter whose serials match no ordinal from now on, so the
		 * latch that made a mismatch a taken-back present goes with the
		 * queue. A same-renderer rebuild keeps it: Mesa's new swapchain
		 * counts from 1 too, but the retired chain's last sent presents
		 * still complete, and without the latch their old numbers would be
		 * answered as the oldest new frame's. */
		const FnlRendererVtbl *now = renderer_any(a);
		if (now != p->present_renderer) {
			p->present_by_serial = false;
			p->present_renderer  = now;
		}
	}
	if (p->present_n == X11_PRESENT_Q) {
		p->present_head = (p->present_head + 1) % X11_PRESENT_Q;
		p->present_n--;
	}
	const int at       = (p->present_head + p->present_n) % X11_PRESENT_Q;
	p->present_q[at]   = a->presents;
	p->present_at[at]  = now_seconds();
	p->present_ord[at] = ++p->present_ord_next;
	p->present_n++;
	const int queued = p->present_n;
	fnl_mutex_unlock(&p->present_lock);
	/* Sequentially, not nested: x11_flush() takes sync_lock and then
	 * present_lock, so the two must not cross here. Queued, not flushed --
	 * the pump's turn sends it, as x11_frame_cancel() leaves it. */
	if (purged) {
		bool sent = false;
		fnl_mutex_lock(&p->sync_lock);
		if (p->sync_await && purged_hw >= p->sync_await_index)
			sent = sync_release_owed(p);
		fnl_mutex_unlock(&p->sync_lock);
		if (sent)
			loop_wake(&p->host->wake);
		if (p->present_log)
			fnl_log(FNL_LOG_INFO,
					"X11 present: swapchain %u, %llu's queue discarded",
					(unsigned)a->present_chain, (unsigned long long)purged_hw);
	}
	p->present_index  = a->presents;
	p->present_pushed = true;
	if (p->present_log)
		fnl_log(FNL_LOG_INFO, "X11 present: frame %llu pushed, %d queued",
				(unsigned long long)a->presents, queued);
}

/* [render] The present it was for never went out: no completion comes. */
static void x11_frame_cancel(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->present_pushed)
		return;
	p->present_pushed = false;
	/* Answered already, on the main thread, before the present returned
	 * its refusal: the frame went up whatever the graphics API says --
	 * NVIDIA's driver says out of date of a present it shows -- and is
	 * counted (app_frame_take_back()), so its index is not drawn again and
	 * stamped twice. Completions come in order, so its entry is gone. */
	fnl_mutex_lock(&p->present_lock);
	const bool answered = p->present_answered > p->present_index;
	if (!answered && p->present_n > 0)
		p->present_n--;
	const int queued = p->present_n;
	fnl_mutex_unlock(&p->present_lock);
	if (answered) {
		a->present_answered_anyway = true;
		if (p->present_log)
			fnl_log(FNL_LOG_INFO,
					"X11 present: frame %llu refused, and "
					"answered already: counted as shown",
					(unsigned long long)p->present_index);
		return;
	}
	/* Nothing went to the server, so the presenter's count did not move. */
	if (p->present_ord_next > 0)
		p->present_ord_next--;
	if (p->present_log)
		fnl_log(FNL_LOG_INFO,
				"X11 present: frame %llu taken back, %d "
				"queued",
				(unsigned long long)p->present_index, queued);
	/* A value kept for this frame's completion would wait out its bound.
	 * Queued, not flushed: the pump's turn sends it. */
	bool sent = false;
	fnl_mutex_lock(&p->sync_lock);
	if (p->sync_await && p->sync_await_index == p->present_index)
		sent = sync_release_owed(p);
	fnl_mutex_unlock(&p->sync_lock);
	if (sent)
		loop_wake(&p->host->wake);
}

static void x11_flush(App *a)
{
	struct BackendState *p = a->backend_state;
	/* Only after a present since the ack: app_surface_sync() can flush between
	 * the two. Not while the renderer still waits for that present's frame to
	 * be shown (App::ack_held): x11_ack_release() is then the one that sets it.
	 * Where it does not wait -- Mesa's Vulkan present returns before the server
	 * has the frame -- the value is kept for Present's completion of this frame
	 * (x11_sync_answered()), which the pump's turn bounds, so the manager sees
	 * it only once the frame is shown (DESIGN *X11: xcb, not Xlib*). Not where
	 * the window's presents go unanswered (present_live). */
	bool kept = false, sent = false;
	fnl_mutex_lock(&p->sync_lock);
	if (a->presents > p->sync_presents && !fnl_atomic_load_bool(&a->ack_held) &&
		!p->sync_await) {
		if (p->sync_due && p->present_pushed &&
			fnl_atomic_load_bool(&p->present_live) &&
			!FNL_FAULT("x11-sync-at-swap")) {
			p->sync_await       = true;
			p->sync_await_index = p->present_index;
			p->sync_await_until = now_seconds() + SYNC_SHOWN_WAIT;
			/* Answered already, between the present and here. */
			fnl_mutex_lock(&p->present_lock);
			const bool answered = p->present_answered > p->present_index;
			fnl_mutex_unlock(&p->present_lock);
			if (answered)
				sent = sync_release_owed(p);
			else
				kept = true;
			if (p->present_log)
				fnl_log(FNL_LOG_INFO,
						"X11 present: frame %llu answers a "
						"size, its value %s",
						(unsigned long long)p->present_index,
						answered ? "sent, the frame answered already" : "kept");
		} else {
			sent = sync_release_owed(p);
		}
	}
	fnl_mutex_unlock(&p->sync_lock);
	/* The window's connection, from the render thread: the crossing
	 * BackendState::conn allows, with the wake after it that the crossing
	 * owes. The value is all this thread queues there, so nothing else is
	 * flushed. Where kept, the pump may be asleep with no deadline and
	 * takes the bound. */
	if (sent)
		xcb_flush(p->conn);
	if (kept || sent)
		loop_wake(&p->host->wake);
	/* The size the frame just presented was drawn at, for a size held
	 * behind it (size_give()), and the pump woken for that size. */
	if (a->presents != p->flush_presents) {
		p->flush_presents = a->presents;
		fnl_atomic_store_u32(&p->shown_w, (uint32_t)a->extent.w);
		fnl_atomic_store_u32(&p->shown_h, (uint32_t)a->extent.h);
		/* Every present while a size is held, until the pump lets it go
		 * (size_apply()). */
		if (fnl_atomic_load_bool(&p->held_wake))
			loop_wake(&p->host->wake);
	}
}

/* [renderer's waiter] The frame the value is owed for is on the screen.
 * The second thread that writes on the window's connection, as the render
 * thread's flush does: xcb takes a request and a flush from any thread, and
 * the request is built in a buffer of its own (x11_sync_set()). It wakes
 * the pump after, as every writer off the pump does (BackendState::conn). */
static void x11_ack_release(App *a)
{
	struct BackendState *p = a->backend_state;
	fnl_mutex_lock(&p->sync_lock);
	const bool sent = sync_release_owed(p);
	fnl_mutex_unlock(&p->sync_lock);
	if (!sent)
		return;
	xcb_flush(p->conn);
	loop_wake(&p->host->wake);
}

/* Mapped, and not hidden by the manager. Not "covered": no window server
 * answers that, and FnlRendererVtbl::occluded exists for it. An atomic read,
 * because asking the server is a round trip on the frame path. */
static bool x11_window_on_screen(const App *a)
{
	const struct BackendState *p = a->backend_state;
	return fnl_atomic_load_u32(&p->hidden) == FNL_HIDDEN_NONE;
}

static FnlHiddenReason x11_hidden_reason(const App *a)
{
	const struct BackendState *p = a->backend_state;
	return (FnlHiddenReason)fnl_atomic_load_u32(&p->hidden);
}

/* Xft.dpi is kept current by on_property(), so this resolves from what is
 * held and says only what has moved. Both of fnl_init()'s calls find the
 * scale the window was opened at, and cost nothing. */
static void x11_update_scale(App *a)
{
	struct BackendState *p = a->backend_state;
	const int s120         = x11_resolve_scale120(a);
	const bool moved       = app_publish_scale(a, s120);

	/* The floor is held by the manager in pixels, the output reported in
	 * points. */
	if (moved)
		x11_publish_output(a, true);
	if (p->hints_scale120 != s120) {
		set_size_hints(a);
		/* fnl_init() calls this ahead of the first pump turn, so the pump's
		 * flush is not there to rely on. */
		xcb_flush(p->conn);
	}
	/* After the publish, so the shape is cut at the scale the window now
	 * has; a no-op until a cursor has been asked for. */
	const int cursors_before = p->cursor_scale120;
	cursors_rebuild(a, s120);
	if (p->cursor_scale120 != cursors_before)
		xcb_flush(p->conn);
}

/* A manager may decline; the ConfigureNotify that follows a size that changed
 * is the answer, so nothing is kept against it. */
static void x11_request_size(App *a, int w_pt, int h_pt)
{
	struct BackendState *p = a->backend_state;
	const int s120         = want_s120(a);
	size_give(p, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, 0, 0,
			  scale_pt(w_pt, s120), scale_pt(h_pt, s120));
}

/* A pixel wider and straight back. A configure at the size the window has
 * is announced too, but does not free NVIDIA's swapchain; a size that
 * changes does (DESIGN *X11: xcb, not Xlib*). Whichever of the two sizes
 * the pump publishes, the window ends at its own. Not where a manager
 * holds it maximized or fullscreen: a configure there asks the manager to
 * let go of that state.
 *
 * The width is the server's, by a round trip, and not win_w: that is the
 * last ConfigureNotify's, and a configure still unanswered -- a step of a
 * drag, a caller's size, an earlier nudge's way back -- would be undone by
 * a way back to it. Asked at most once in eight rebuilds that drew
 * nothing, so the wait costs no frame. */
static void x11_nudge_size(App *a)
{
	struct BackendState *p = a->backend_state;
	if (p->ewmh && (a->is_maximized || a->is_fullscreen))
		return;
	xcb_get_geometry_reply_t *g = xcb_get_geometry_reply(
		p->conn, xcb_get_geometry(p->conn, p->window), NULL);
	if (!g)
		return;
	const uint32_t w = g->width;
	free(g);
	const uint32_t wider[1] = { w + 1 };
	const uint32_t back[1]  = { w };
	xcb_configure_window(p->conn, p->window, XCB_CONFIG_WINDOW_WIDTH, wider);
	xcb_configure_window(p->conn, p->window, XCB_CONFIG_WINDOW_WIDTH, back);
}

/* ---- open and close ------------------------------------------------------ */

/* The presentation engine's own connection; see BackendState::gfx. It is the
 * host's -- one renderer a program, so one presentation connection -- and
 * made with the first window, so a window closed and another opened reuses it.
 *
 * xcb_connect never returns NULL -- a failure is a connection with its error
 * set, which xcb_disconnect still accepts -- so x11_host_close() copes with
 * this having failed as readily as with it never having been called. */
static FNL_MUST_USE FnlResult create_gfx_connection(struct BackendHostState *hs)
{
	if (hs->gfx)
		return FNL_OK;
	/* The same display string as every window's, so the same screen; the
	 * number is not used. */
	int screen_num = 0;
	hs->gfx        = xcb_connect(NULL, &screen_num);
	if (xcb_connection_has_error(hs->gfx))
		return fnl_fail(FNL_ERR_NO_DISPLAY,
						"the second X connection, for the presentation "
						"engine, could not be opened");
	return FNL_OK;
}

/* The launcher's startup notification, for the first window: the id put on
 * the window before it maps (_NET_STARTUP_ID), which tells the manager
 * the window is the launch's, and the time at its end (the last "_TIME"
 * and the server's milliseconds, which launchers write), answered for the
 * activation -- the click that launched the program, which a request of the
 * window's own does not carry. XCB_CURRENT_TIME where there is none. Left
 * in the environment, as Wayland's token is: another thread may read it. */
static uint32_t launch_id(App *a)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = p->host;
	const char *id              = getenv("DESKTOP_STARTUP_ID");
	if (hs->launch_id_spent || !id || !id[0])
		return XCB_CURRENT_TIME;
	hs->launch_id_spent = true;
	const size_t len    = strlen(id);
	if (len > 1024)
		return XCB_CURRENT_TIME;
	xcb_change_property(p->conn, XCB_PROP_MODE_REPLACE, p->window,
						p->atom[FNL_ATOM_NET_STARTUP_ID],
						p->atom[FNL_ATOM_UTF8_STRING], 8, (uint32_t)len, id);
	/* The last, as GTK reads it: what comes before is the launcher's to
	 * name, and may hold the word too. */
	const char *t = NULL;
	for (const char *s = strstr(id, "_TIME"); s; s = strstr(s + 1, "_TIME"))
		t = s;
	if (!t)
		return XCB_CURRENT_TIME;
	uint32_t ms = 0;
	t += 5;
	if (*t < '0' || *t > '9')
		return XCB_CURRENT_TIME;
	for (; *t >= '0' && *t <= '9'; t++) {
		if (ms > (UINT32_MAX - 9u) / 10u)
			return XCB_CURRENT_TIME;
		ms = ms * 10u + (uint32_t)(*t - '0');
	}
	return ms;
}

/* Screen number `want` out of the connection's setup, or NULL. By the
 * setup's own length, which is what libxcb read it by: the counts inside it
 * are the server's word, and libxcb's iterators walk by them unread. The
 * screen's depths and visuals are all there, since rgb_pixel() walks them. */
static const xcb_screen_t *setup_screen(const xcb_setup_t *s, int want)
{
	const uint8_t *b   = (const uint8_t *)s;
	const size_t total = 8u + (size_t)s->length * 4u;
	size_t at          = sizeof *s;
	if (total < at)
		return NULL;
	/* The vendor's name, padded to a word, and the pixmap formats. */
	const size_t lists = (((size_t)s->vendor_len + 3u) & ~(size_t)3u) +
						 s->pixmap_formats_len * sizeof(xcb_format_t);
	if (lists > total - at)
		return NULL;
	at += lists;
	for (int i = 0; i < s->roots_len; i++) {
		if (total - at < sizeof(xcb_screen_t))
			return NULL;
		const xcb_screen_t *scr = (const void *)(b + at);
		at += sizeof *scr;
		for (int d = 0; d < scr->allowed_depths_len; d++) {
			if (total - at < sizeof(xcb_depth_t))
				return NULL;
			const xcb_depth_t *dp = (const void *)(b + at);
			at += sizeof *dp;
			if (dp->visuals_len > (total - at) / sizeof(xcb_visualtype_t))
				return NULL;
			at += dp->visuals_len * sizeof(xcb_visualtype_t);
		}
		if (i == want)
			return scr;
	}
	return NULL;
}

static FNL_MUST_USE FnlResult create_window_x11(App *a)
{
	struct BackendState *p = a->backend_state;

	p->conn = xcb_connect(NULL, &p->screen_num);
	if (xcb_connection_has_error(p->conn))
		return fnl_fail(FNL_ERR_NO_DISPLAY, "no X display (is DISPLAY set?)");

	/* The screen the display string named. */
	p->screen = setup_screen(xcb_get_setup(p->conn), p->screen_num);
	if (!p->screen)
		return fnl_fail(FNL_ERR_NO_DISPLAY, "the display has no screen %d",
						p->screen_num);

	p->root   = p->screen->root;
	p->parent = p->root;

	/* Opening costs three waits on the server, and the order below is what
	 * keeps it at three: every request whose inputs are known is sent before
	 * the first reply to any of them is taken. A reply taken early is a round
	 * trip of its own. */
	intern_atoms(p);

	/* The root's properties carry the density and the work area. PropertyChange
	 * on the root is shared, so this takes nothing from the manager. Selected
	 * before either is read, so no change falls between. */
	const uint32_t root_mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
	xcb_change_window_attributes(p->conn, p->root, XCB_CW_EVENT_MASK,
								 &root_mask);

	const X11ExtAsk ext_ask                   = x11_ext_ask(p);
	const X11KeymapAsk keymap_ask             = x11_keymap_ask(p);
	const xcb_get_property_cookie_t wm_cookie = xcb_get_property(
		p->conn, 0, p->root, p->atom[FNL_ATOM_NET_SUPPORTING_WM_CHECK],
		XCB_ATOM_WINDOW, 0, 1);
	const xcb_get_property_cookie_t resources_cookie = resources_ask(p);
	const X11WorkAreaAsk area_ask                    = x11_work_area_ask(p);

	/* _NET_SUPPORTING_WM_CHECK is EWMH's own answer to whether anybody is
	 * managing; everything asked of a manager has a manual path behind it.
	 * The root's names a window of the manager's, which must name itself
	 * the same way: a manager that died leaves the root's behind, naming a
	 * window gone (an error, no reply) or another client's since. Asked
	 * here and taken after the replies already owed, so the opening's
	 * waits stay three. */
	xcb_get_property_reply_t *wm =
		xcb_get_property_reply(p->conn, wm_cookie, NULL);
	xcb_window_t wm_child = XCB_NONE;
	if (x11_prop_words(wm) >= 1)
		memcpy(&wm_child, xcb_get_property_value(wm), sizeof wm_child);
	free(wm);
	xcb_get_property_cookie_t child_cookie = { 0 };
	if (wm_child != XCB_NONE)
		child_cookie = xcb_get_property(
			p->conn, 0, wm_child, p->atom[FNL_ATOM_NET_SUPPORTING_WM_CHECK],
			XCB_ATOM_WINDOW, 0, 1);

	p->xft_scale120 = scale_from_resource_manager(p, resources_cookie);
	x11_work_area_take(p, area_ask);
	x11_keymap_take(p, keymap_ask);

	p->ewmh = false;
	if (wm_child != XCB_NONE) {
		xcb_get_property_reply_t *own =
			xcb_get_property_reply(p->conn, child_cookie, NULL);
		xcb_window_t named = XCB_NONE;
		if (x11_prop_words(own) >= 1)
			memcpy(&named, xcb_get_property_value(own), sizeof named);
		free(own);
		p->ewmh = wm_is_ewmh(p, wm_child, named);
	}
	wm_watch(p, p->ewmh ? wm_child : XCB_NONE);
	if (!p->ewmh)
		fnl_log(FNL_LOG_WARN,
				"no EWMH window manager is running%s; the titlebar "
				"moves and resizes the window itself",
				wm_child != XCB_NONE ? " (the root names one that is gone)"
									 : "");

	/* Final before there is a window: no scale here depends on the monitor. */
	const int s120 = x11_resolve_scale120(a);
	int w_pt, h_pt;
	deco_default_window_pt(a, s120, &w_pt, &h_pt);
	p->win_w = win_side(scale_pt(w_pt, s120));
	p->win_h = win_side(scale_pt(h_pt, s120));
	/* Where it is made, too: with no window manager no ConfigureNotify
	 * says so, and fit_opening(), a drag and the output publish read it. */
	p->win_x = scale_pt(a->init_x_pt, s120);
	p->win_y = scale_pt(a->init_y_pt, s120);

	p->window = xcb_generate_id(p->conn);

	/* Black rather than nothing behind the window, and north-west bit gravity
	 * over it. Neither is cosmetic: a window with no background shows whatever
	 * was behind it until the first present, and one with no gravity has its
	 * contents discarded on every resize step. */
	const uint32_t values[3] = {
		p->screen->black_pixel,
		XCB_GRAVITY_NORTH_WEST,
		XCB_EVENT_MASK_KEY_PRESS | XCB_EVENT_MASK_KEY_RELEASE |
			XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE |
			XCB_EVENT_MASK_POINTER_MOTION | XCB_EVENT_MASK_ENTER_WINDOW |
			XCB_EVENT_MASK_LEAVE_WINDOW | XCB_EVENT_MASK_STRUCTURE_NOTIFY |
			XCB_EVENT_MASK_FOCUS_CHANGE | XCB_EVENT_MASK_PROPERTY_CHANGE |
			XCB_EVENT_MASK_KEYMAP_STATE | XCB_EVENT_MASK_EXPOSURE,
	};
	/* The position at the same scale as the size above: want_s120() is the
	 * frame's, still 120 here -- the backend's scale is published after this
	 * open -- and a caller's points would land at 100% on a 2x desktop. */
	xcb_create_window(
		p->conn, XCB_COPY_FROM_PARENT, p->window, p->root,
		(int16_t)p->win_x, (int16_t)p->win_y,
		(uint16_t)p->win_w, (uint16_t)p->win_h, 0,
		XCB_WINDOW_CLASS_INPUT_OUTPUT, p->screen->root_visual,
		XCB_CW_BACK_PIXEL | XCB_CW_BIT_GRAVITY | XCB_CW_EVENT_MASK, values);

	/* Before the properties, which advertise it; x11_ext_take() confirms
	 * the counter. */
	x11_sync_open(p);
	x11_present_open(p);
	/* At 100% the arrow is the font's own glyph and costs no wait. At another
	 * scale it is cut from the font, three round trips (cursor_scaled()),
	 * which wait for the pointer instead: until it enters, the window shows
	 * its parent's cursor, and the enter sets the shape (on_enter()). */
	if (x11_resolve_scale120(a) == 120)
		set_cursor(a, X11_CURSOR_DEFAULT);
	/* Whether RENDER is there, its reply prefetched with the rest; whether
	 * it makes a cursor is asked on the first image. */
	fnl_atomic_store_bool(&a->cursor_image_ok, x11_render_present(p));

	/* Last of the takes: reading the monitor list sends for the monitors'
	 * names, and that wait is the third. The properties follow it, so the
	 * SYNC counter is advertised only once it answered. */
	x11_ext_take(p, &ext_ask);
	x11_key_labels_flush(a);
	/* A position the caller named is from the primary output's corner
	 * (FnlInitDesc::x_pt), and the root's origin is not that where the
	 * desktop lays its monitors out around the primary. The monitors are
	 * known only now, and the window is not mapped yet, so it is moved
	 * here, before the hint below carries the place. */
	if (a->init_positioned && p->monitor_count > 0) {
		int idx = 0;
		for (int i = 0; i < p->monitor_count; i++)
			if (p->monitors[i].primary) {
				idx = i;
				break;
			}
		p->win_x += p->monitors[idx].x;
		p->win_y += p->monitors[idx].y;
		const uint32_t xy[2] = { (uint32_t)p->win_x, (uint32_t)p->win_y };
		xcb_configure_window(p->conn, p->window,
							 XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, xy);
	}
	set_window_properties(a);
	/* The monitors are known from here, and a manager answers for itself. */
	if (!p->ewmh)
		fit_opening(a, s120);

	const uint32_t launched = launch_id(a);
	xcb_map_window(p->conn, p->window);
	/* Ask the manager to focus the new window. Focus stealing prevention
	 * may refuse a launch that carries no user action -- the launcher's
	 * time is that action where one was handed down -- and there is no
	 * answer to the message either way. With no EWMH manager nothing would
	 * answer it, and the input focus is set once the window is mapped
	 * instead (wait_for_map()). */
	if (p->ewmh)
		root_message(p, p->atom[FNL_ATOM_NET_ACTIVE_WINDOW], 1u, launched,
					 0u, 0u, 0u);
	xcb_flush(p->conn);

	if (xcb_connection_has_error(p->conn))
		return fnl_fail(FNL_ERR_NO_DISPLAY,
						"the X connection failed while opening the window");
	return FNL_OK;
}

/* Block until the window is on screen. A manager can decline to map one, so the
 * wait is bounded, and a window never mapped goes ahead at the size it asked
 * for rather than hanging fnl_init(). */
#define MAP_WAIT_SECONDS 2.0

static void wait_for_map(App *a)
{
	struct BackendState *p = a->backend_state;
	const double deadline  = now_seconds() + MAP_WAIT_SECONDS;

	while (!a->configured && !xcb_connection_has_error(p->conn)) {
		/* What the handlers queued, sent before the wait, as the pump's
		 * turn does (x11_pump()). */
		xcb_flush(p->conn);
		bool cut = false;
		if (dispatch_queued(a, &cut) && !cut)
			continue;
		const double left = deadline - now_seconds();
		if (left <= 0.0)
			break;
		/* This window's connection alone: the host's set carries every
		 * window's, and a second window's open must not dispatch the first's
		 * events while it waits for its own map. */
		struct pollfd pfd = { .fd = xcb_get_file_descriptor(p->conn),
							  .events = POLLIN };
		if (poll(&pfd, 1, (int)(left * 1000.0) + 1) > 0)
			dispatch_read(a);
	}

	/* The focus where no EWMH manager was asked for it: SetInputFocus on a
	 * window not yet viewable is BadMatch, and a manager that is not EWMH
	 * (twm) maps the window on its own time, so only once it is mapped. */
	if (!p->ewmh && p->mapped) {
		xcb_set_input_focus(p->conn, XCB_INPUT_FOCUS_POINTER_ROOT, p->window,
							XCB_CURRENT_TIME);
		xcb_flush(p->conn);
	}

	if (!a->configured) {
		/* Not drawn until it is mapped, which on_map() hears whenever it
		 * comes: there is nothing on the screen to draw into. */
		fnl_log(FNL_LOG_WARN, "the window manager has not mapped the window; "
							  "going on at the size that was asked for");
		a->configured      = true;
		p->publish_pending = true;
	}

	/* Whatever state the manager mapped us in: it sets _NET_WM_STATE before the
	 * map, and that PropertyNotify may predate this client selecting for one.
	 */
	read_wm_state(a);
	publish_flush(a);
}

/* Add a descriptor to the host's set. The set is made before any window
 * connects, so the wakeup and the uevent socket go in here and each window's
 * connection joins as it opens. */
static FnlResult poll_watch(Loop *loop, int fd)
{
	if (!loop_add(loop, fd))
		return fnl_fail(FNL_ERR_SYSTEM, "poll set add failed: %s",
						strerror(errno));
	return FNL_OK;
}

/* The host's half: the event loop every window's connection joins. It owns no
 * connection itself -- each window connects on its own -- so this only makes
 * the descriptors the pump waits on. libxcb is loaded here, once, before any
 * window's open() needs it. */
static FnlResult x11_host_open(App *a)
{
	/* libxcb before the state: without it this is a display fnl_init()
	 * steps past, and x11_host_close(), which calls through what this fills,
	 * finds no state and returns. */
	const char *no_xcb = x11_xcb_load();
	if (no_xcb)
		return fnl_fail(FNL_ERR_NO_DISPLAY, "%s", no_xcb);

	struct BackendHostState *hs = calloc(1, sizeof *hs);
	if (!hs)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"out of memory for the X11 host state");
	a->host->backend_host = hs;
	/* Not left at the calloc's zero, which is stdin: x11_host_close() decides
	 * whether to close these, and "never made" has to be a value that is not
	 * somebody else's descriptor. */
	loop_init(&hs->loop);
	hs->wake.fd = hs->wake.wfd = -1;
	hs->uevent_fd = -1;

	/* The wakeup first: everything after this can fail, and x11_host_close()
	 * -- the failure path out of here -- is written to cope with any prefix. */
	FNL_TRY(loop_wake_create(&hs->wake));
	FNL_TRY(loop_create(&hs->loop, -1, hs->wake.fd));
	/* A GPU that came or went: the same netlink group KMS reads, opened
	 * here so the window servers' backends hear a hotplug too. */
	FNL_TRY(loop_uevent_open(&hs->uevent_fd, &hs->loop));
	return FNL_OK;
}

/* Innermost first, and every step conditional: this is also the failure path
 * out of x11_host_open(), so it runs against every prefix of what that
 * builds. */
static void x11_host_close(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (!hs)
		return;

	/* The presentation connection, the host's, with the last window. Every
	 * surface made on it was destroyed with its window (app_teardown()
	 * destroys the renderer's surface before the backend's window_close). */
	if (hs->gfx) {
		xcb_disconnect(hs->gfx);
		hs->gfx = NULL;
	}

	/* The wakeup and epoll descriptors, closed unless a signal handler could
	 * still reach them through app_wakeup(): app_teardown() clears the
	 * host's installed_signals once it has waited every handler out. */
	if (!app_signals_installed(a)) {
		loop_destroy(&hs->loop);
		loop_wake_destroy(&hs->wake);
		if (hs->uevent_fd >= 0)
			close(hs->uevent_fd);
	}
	loop_init(&hs->loop);
	hs->wake.fd = hs->wake.wfd = -1;
	hs->uevent_fd = -1;
	free(hs);
	a->host->backend_host = NULL;
}

/* The window's half: its own connection to the server and its window, and the
 * host's presentation connection borrowed. The host's event loop is already
 * up; this joins the window's connection to it. */
static FnlResult x11_window_open(App *a)
{
	struct BackendState *p = calloc(1, sizeof *p);
	if (!p)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"out of memory for the X11 backend state");
	a->backend_state = p;
	p->host         = app_backend_host(a);
	/* Not mapped yet; zero would say it is on screen. */
	fnl_atomic_store_u32(&p->hidden, FNL_HIDDEN_UNKNOWN);
	p->cursor_applied    = X11_CURSOR_UNKNOWN;
	p->published_monitor = -1;
	const char *plog     = dev_env("FNL_X11_PRESENT_LOG");
	p->present_log       = plog && strcmp(plog, "1") == 0;
	fnl_mutex_init(&p->sync_lock);
	fnl_mutex_init(&p->present_lock);

	FNL_TRY(create_window_x11(a));
	/* The host's presentation connection, made with the first window. */
	FNL_TRY(create_gfx_connection(p->host));
	p->gfx = p->host->gfx;
	const int conn_fd = xcb_get_file_descriptor(p->conn);
	FNL_TRY(poll_watch(&p->host->loop, conn_fd));
	p->conn_fd      = conn_fd;
	p->conn_watched = true;
	wait_for_map(a);
	/* The wait's other way out: the server went, or kills this client,
	 * before the map. That is no display, which fnl_init() steps past to the
	 * next backend; a manager that has not mapped the window yet is not, and
	 * on_map() hears of it when it does. */
	if (xcb_connection_has_error(p->conn))
		return fnl_fail(FNL_ERR_NO_DISPLAY,
						"the X11 connection failed while the window waited "
						"for its map");
	return FNL_OK;
}

/* Innermost first, and every step conditional: this is also the failure path
 * out of x11_window_open(), so it runs against every prefix of what that
 * builds. */
static void x11_window_close(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p)
		return;

	/* The graphics connection is the host's and stays with it: a window
	 * closed and another opened reuses it, and the surface made on it was
	 * destroyed before this (app_teardown() destroys the renderer's surface
	 * first). Only the borrow is dropped here. */
	p->gfx = NULL;

	/* A finger on a window going away: nothing is posted to it, as on
	 * Wayland, and the rest of the contact is nobody's. */
	struct BackendHostState *hs = p->host;
	if (hs) {
		if (hs->touch_window == a)
			hs->touch_window = NULL;
		for (int i = hs->touch_n - 1; i >= 0; i--)
			if (hs->touches[i].win == a)
				touch_forget(hs, i);
	}

	if (p->conn && !xcb_connection_has_error(p->conn)) {
		if (p->captured)
			xcb_ungrab_pointer(p->conn, XCB_CURRENT_TIME);
		for (int i = 0; i < X11_CURSOR_COUNT; i++)
			if (p->cursors[i])
				xcb_free_cursor(p->conn, p->cursors[i]);
		if (p->blank_cursor)
			xcb_free_cursor(p->conn, p->blank_cursor);
		if (p->image_cursor)
			xcb_free_cursor(p->conn, p->image_cursor);
		if (p->cursor_font)
			xcb_close_font(p->conn, p->cursor_font);
		x11_sync_close(p);
		if (p->window)
			xcb_destroy_window(p->conn, p->window);
		xcb_flush(p->conn);
	}
	/* Out of the set first: epoll drops a closed descriptor by itself,
	 * poll() would report it invalid for ever. By the descriptor as it was
	 * added: a connection in error answers -1 for its own. */
	if (p->conn_watched) {
		loop_del(&p->host->loop, p->conn_fd);
		p->conn_watched = false;
	}
	/* Frees the connection whether or not it is in error, and copes with a
	 * NULL -- which is what a failed xcb_connect leaves. */
	xcb_disconnect(p->conn);

	clip_in_free(&p->clip);
	fnl_mutex_destroy(&p->sync_lock);
	fnl_mutex_destroy(&p->present_lock);
	free(p);
	a->backend_state = NULL;
}

/* ---- the seam's move and resize -------------------------------------------
 *
 * From the pointer's last known root position, because _NET_WM_MOVERESIZE is
 * told where the drag started. No slop of their own: the caller has decided the
 * gesture is a drag. */
static void x11_begin_move(App *a)
{
	struct BackendState *p = a->backend_state;
	/* A finger's press is run here, manager or none (touch_drag_start()). */
	if (touch_drag_start(a, EDGE_NONE))
		return;
	/* The button came up before the request was reached -- a click over
	 * within one turn, a caller on another thread. A manager handed it now
	 * waits for a release that has been, with the window on the pointer
	 * until the next click. */
	if (!p->left_held)
		return;
	if (p->ewmh) {
		wm_moveresize(a, p->ptr_root_x, p->ptr_root_y, MOVERESIZE_MOVE,
					  XCB_BUTTON_INDEX_1);
	} else {
		/* Run by this backend, a ConfigureWindow per motion. */
		unmanaged_restore_at(a, p->ptr_root_x);
		p->drag_off_x  = p->ptr_root_x - p->win_x;
		p->drag_off_y  = p->ptr_root_y - p->win_y;
		p->manual_drag = EDGE_NONE + 1;
		p->drag_touch  = false;
	}
}

static void x11_begin_resize(App *a, Edge edge)
{
	struct BackendState *p = a->backend_state;
	if (edge <= EDGE_NONE || edge >= EDGE_COUNT)
		return;
	if (touch_drag_start(a, edge))
		return;
	if (!p->left_held) /* x11_begin_move()'s reason */
		return;
	if (p->ewmh)
		wm_moveresize(a, p->ptr_root_x, p->ptr_root_y,
					  EDGE_CODES[edge].moveresize, XCB_BUTTON_INDEX_1);
	else {
		p->manual_drag = (int)edge + 1;
		p->drag_touch  = false;
	}
}

/* The MCP port asks (FNL_MCP_WARP=1) for the real pointer to be put at a
 * point of the window. The server's motion event for it comes back through
 * pointer_at() like a hand's, which is what keeps ptr_root_x right for a
 * move that begins from here. A captured pointer is the reticle's. */
static void x11_pointer_warp(App *a, double x_pt, double y_pt)
{
	struct BackendState *p = a->backend_state;
	if (p->captured)
		return;
	const int s120 = want_s120(a);
	xcb_warp_pointer(p->conn, XCB_NONE, p->window, 0, 0, 0, 0,
					 (int16_t)lround(pt_to_pxf(x_pt, s120)),
					 (int16_t)lround(pt_to_pxf(y_pt, s120)));
	xcb_flush(p->conn);
}

/* The manager holds the floor, so one that moved is restated. */
static void x11_apply_size_bounds(App *a)
{
	set_size_hints(a);
}

/* xcb_connect(NULL) reads DISPLAY and has nothing to go on without it. */
static const char *x11_absent(void)
{
	const char *d = getenv("DISPLAY");
	return d && d[0] ? NULL : "no DISPLAY";
}

const FnlBackendVtbl fnl_backend_x11 = {
	.name            = "X11",
	.id              = BACKEND_X11,
	.key             = "x11",
	.absent          = x11_absent,
	.host            = backend_noop_host,
	.gpu_drivers     = backend_noop_gpu_drivers,
	.gpu_driver_set  = backend_noop_gpu_driver_set,
	.gpu_driver_held = backend_noop_gpu_driver_held,
	/* No ring: an X11 window has no separation between what it presents and
	 * what the manager positions, so the resize edges are an inner DECO_GRAB
	 * margin the hit test answers for. */
	.grab_ring = 0,
	/* No invitation to draw: the present is the throttle. See
	 * src/core/frame.c for the late-latch signal that replaces it. */
	.invites              = false,
	.display_waits        = true,
	.ack_when_shown       = true,
	.host_open            = x11_host_open,
	.host_close           = x11_host_close,
	.window_open          = x11_window_open,
	.window_close         = x11_window_close,
	.pump                 = x11_pump,
	.wakeup               = x11_wakeup,
	.thread_join          = backend_thread_join,
	.watch_add            = x11_watch_add,
	.watch_set            = x11_watch_set,
	.watch_del            = x11_watch_del,
	.check_error          = x11_check_error,
	.flush                = x11_flush,
	.present_pixels       = backend_noop_present_pixels,
	.set_geometry         = backend_noop_set_geometry,
	.ack_configure        = x11_ack_configure,
	.ack_release          = x11_ack_release,
	.frame_request        = x11_frame_request,
	.frame_cancel         = x11_frame_cancel,
	.present_window_renew = backend_noop,
	.present_window_hold  = backend_noop,
	.present_due          = backend_noop,
	.frame_wait           = backend_frame_wait_shown,
	.window_on_screen     = x11_window_on_screen,
	.hidden_reason        = x11_hidden_reason,
	.pointer_warp         = x11_pointer_warp,
	.apply_scale          = backend_noop_apply_scale,
	.request_size         = x11_request_size,
	.nudge_size           = x11_nudge_size,
	.set_fullscreen       = x11_set_fullscreen,
	.set_maximized        = x11_set_maximized,
	.minimize             = x11_minimize,
	.modes                = backend_noop_modes,
	.outputs              = backend_published_outputs,
	.set_mode             = backend_noop_set_mode,
	.set_output           = x11_set_output,
	.set_fit              = backend_noop,
	.begin_move           = x11_begin_move,
	.begin_resize         = x11_begin_resize,
	.apply_size_bounds    = x11_apply_size_bounds,
	.buffer_granularity   = backend_noop_buffer_granularity,
	.update_scale         = x11_update_scale,
	.capture_pointer      = x11_capture,
	.release_pointer      = x11_release,
	.cursor_changed       = x11_cursor_changed,
	.text_input_changed   = x11_text_input_changed,
	.clipboard_set        = x11_clipboard_set,
	.clipboard_request    = x11_clipboard_request,
	.set_title            = x11_set_title,
	.set_icon             = x11_set_icon,
};
