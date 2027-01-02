/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * What the X server says about a window. Nothing drives a window here; the
 * one request is _NET_ACTIVE_WINDOW, and SetInputFocus is never sent beside
 * it: the X server's answer would then be about a window no key reaches.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <xcb/xcb.h>

#include "x11q.h"

/* The atoms asked for, kept: each property read names one, and a round reads
 * the same few hundreds of times, each a round trip to the server. */
#define X11Q_ATOMS 32
struct X11q {
	xcb_connection_t *c;
	xcb_screen_t     *screen;
	xcb_window_t      root;
	struct {
		char       name[48];
		xcb_atom_t atom;
	} atoms[X11Q_ATOMS];
	int natoms;
};

/* A clock that does not step: every wait here is short, and time()'s second
 * is coarser than the waits it would end. */
static double mono(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void rest(double s)
{
	struct timespec ts;
	ts.tv_sec  = (time_t)s;
	ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
	nanosleep(&ts, NULL);
}

static xcb_atom_t atom(X11q *x, const char *name)
{
	for (int i = 0; i < x->natoms; i++)
		if (!strcmp(x->atoms[i].name, name))
			return x->atoms[i].atom;
	const xcb_intern_atom_reply_t *r = xcb_intern_atom_reply(
		x->c, xcb_intern_atom(x->c, 0, (uint16_t)strlen(name), name), NULL);
	if (!r)
		return XCB_ATOM_NONE;
	const xcb_atom_t a = r->atom;
	free((void *)r);
	/* An atom lives as long as the server, so one kept is never stale; a
	 * name too long for the slot is asked each time. */
	if (a != XCB_ATOM_NONE && x->natoms < X11Q_ATOMS &&
		strlen(name) < sizeof x->atoms[0].name) {
		snprintf(x->atoms[x->natoms].name, sizeof x->atoms[0].name, "%s",
				 name);
		x->atoms[x->natoms++].atom = a;
	}
	return a;
}

X11q *x11q_open_at(const char *at)
{
	xcb_connection_t *c = xcb_connect(at, NULL);
	if (!c || xcb_connection_has_error(c)) {
		if (c)
			xcb_disconnect(c);
		return NULL;
	}
	X11q *x = calloc(1, sizeof *x);
	if (!x) {
		xcb_disconnect(c);
		return NULL;
	}
	x->c      = c;
	x->screen = xcb_setup_roots_iterator(xcb_get_setup(c)).data;
	if (!x->screen) {
		x11q_close(x);
		return NULL;
	}
	x->root = x->screen->root;
	return x;
}

X11q *x11q_open(void)
{
	return x11q_open_at(NULL);
}

void x11q_close(X11q *x)
{
	if (!x)
		return;
	if (x->c)
		xcb_disconnect(x->c);
	free(x);
}

/* A property, as bytes; a CARDINAL and an ATOM are four bytes each, which
 * prop32() reads as such. */
static bool prop(X11q *x, uint32_t win, const char *name, unsigned char **out,
				 unsigned *n)
{
	*out = NULL;
	*n   = 0;
	const xcb_atom_t a = atom(x, name);
	if (a == XCB_ATOM_NONE)
		return false;
	xcb_get_property_reply_t *r = xcb_get_property_reply(
		x->c,
		xcb_get_property(x->c, 0, win, a, XCB_GET_PROPERTY_TYPE_ANY, 0,
						 65536L),
		NULL);
	if (!r)
		return false;
	const int len = xcb_get_property_value_length(r);
	if (len <= 0) {
		free(r);
		return false;
	}
	/* A NUL past the end: a string property need not carry its own. */
	unsigned char *p = malloc((size_t)len + 1);
	if (!p) {
		free(r);
		return false;
	}
	memcpy(p, xcb_get_property_value(r), (size_t)len);
	p[len] = '\0';
	*out = p;
	*n   = (unsigned)len;
	free(r);
	return true;
}

/* The property as CARDINALs, which is what a list of atom or number is. */
static int prop32(X11q *x, uint32_t win, const char *name, uint32_t *out,
				 int max)
{
	unsigned char *b = NULL;
	unsigned       n = 0;
	if (!prop(x, win, name, &b, &n))
		return 0;
	int count = (int)(n / 4);
	if (count > max)
		count = max;
	if (count)
		memcpy(out, b, (size_t)count * 4);
	free(b);
	return count;
}

/* A title: _NET_WM_NAME where the client published one, else WM_NAME. */
static bool title_of(X11q *x, uint32_t win, char *out, size_t n)
{
	unsigned char *b = NULL;
	unsigned       len = 0;
	if (prop(x, win, "_NET_WM_NAME", &b, &len) && len) {
		const size_t take = len < n - 1 ? len : n - 1;
		memcpy(out, b, take);
		out[take] = '\0';
		free(b);
		return true;
	}
	free(b);
	b = NULL;
	if (!prop(x, win, "WM_NAME", &b, &len) || !len) {
		free(b);
		return false;
	}
	const size_t take = len < n - 1 ? len : n - 1;
	memcpy(out, b, take);
	out[take] = '\0';
	free(b);
	return true;
}

static long net_wm_pid(X11q *x, uint32_t win)
{
	uint32_t v[1];
	return prop32(x, win, "_NET_WM_PID", v, 1) == 1 ? (long)v[0] : -1;
}

static bool geom(X11q *x, uint32_t win, int *x0, int *y0, unsigned *w,
				 unsigned *h)
{
	xcb_get_geometry_reply_t *g = xcb_get_geometry_reply(
		x->c, xcb_get_geometry(x->c, win), NULL);
	if (!g)
		return false;
	xcb_translate_coordinates_reply_t *t = xcb_translate_coordinates_reply(
		x->c, xcb_translate_coordinates(x->c, win, x->root, 0, 0), NULL);
	const unsigned gw = g->width, gh = g->height;
	free(g);
	if (!t)
		return false;
	if (x0)
		*x0 = t->dst_x;
	if (y0)
		*y0 = t->dst_y;
	if (w)
		*w = gw;
	if (h)
		*h = gh;
	free(t);
	return true;
}

bool x11q_geom(X11q *x, uint32_t win, int *x0, int *y0, unsigned *w,
			   unsigned *h)
{
	return geom(x, win, x0, y0, w, h);
}

/* Every window at or below `win` matching, in the tree's order; a match is
 * not searched into. */
static int collect(X11q *x, uint32_t win, const char *needle, long pid,
				   uint32_t *out, int max, int n)
{
	char title[512];
	if (title_of(x, win, title, sizeof title) &&
		(!needle || strstr(title, needle))) {
		unsigned w = 0, h = 0;
		if (geom(x, win, NULL, NULL, &w, &h) && w > 100 && h > 100 &&
			(pid < 0 || net_wm_pid(x, win) == pid)) {
			if (n < max)
				out[n] = win;
			return n + 1;
		}
	}
	xcb_query_tree_reply_t *t = xcb_query_tree_reply(
		x->c, xcb_query_tree(x->c, win), NULL);
	if (!t)
		return n;
	const int         kids = xcb_query_tree_children_length(t);
	xcb_window_t     *c    = xcb_query_tree_children(t);
	for (int i = 0; i < kids && n <= max; i++)
		n = collect(x, c[i], needle, pid, out, max, n);
	free(t);
	return n;
}

int x11q_windows(X11q *x, long pid, const char *title, double seconds,
				 uint32_t *out, int max)
{
	const double end = mono() + seconds;
	for (;;) {
		const int n = collect(x, x->root, title, pid, out, max, 0);
		if (n > 0 || mono() >= end)
			return n < max ? n : max;
		xcb_flush(x->c);
		rest(0.2);
	}
}

uint32_t x11q_find(X11q *x, long pid, const char *title, double seconds,
				   int pick)
{
	const double end = mono() + seconds;
	uint32_t     wins[64];
	for (;;) {
		const int n = collect(x, x->root, title, pid, wins, 64, 0);
		if (n > pick)
			return wins[pick];
		if (mono() >= end)
			return 0;
		xcb_flush(x->c);
		rest(0.2);
	}
}

bool x11q_pointer(X11q *x, int *px, int *py)
{
	xcb_query_pointer_reply_t *r = xcb_query_pointer_reply(
		x->c, xcb_query_pointer(x->c, x->root), NULL);
	if (!r)
		return false;
	*px = r->root_x;
	*py = r->root_y;
	free(r);
	return true;
}

bool x11q_root_size(X11q *x, unsigned *w, unsigned *h)
{
	*w = x->screen->width_in_pixels;
	*h = x->screen->height_in_pixels;
	return true;
}

static uint32_t active_window(X11q *x)
{
	uint32_t v[1] = { 0 };
	return prop32(x, x->root, "_NET_ACTIVE_WINDOW", v, 1) == 1 ? v[0] : 0;
}

static uint32_t input_focus(X11q *x)
{
	xcb_get_input_focus_reply_t *r = xcb_get_input_focus_reply(
		x->c, xcb_get_input_focus(x->c), NULL);
	if (!r)
		return XCB_NONE;
	const xcb_window_t w = r->focus;
	free(r);
	return w;
}

bool x11q_focused(X11q *x, uint32_t win)
{
	return input_focus(x) == win && active_window(x) == win;
}

/* `w` itself or a window inside it, by its parents. */
static bool within(X11q *x, xcb_window_t w, xcb_window_t win)
{
	for (int depth = 0; w != XCB_NONE && depth < 32; depth++) {
		if (w == win)
			return true;
		if (w == x->root)
			return false;
		xcb_query_tree_reply_t *t =
			xcb_query_tree_reply(x->c, xcb_query_tree(x->c, w), NULL);
		if (!t)
			return false;
		w = t->parent;
		free(t);
	}
	return false;
}

bool x11q_keys_to(X11q *x, uint32_t win)
{
	const xcb_window_t f = input_focus(x);
	if (f == XCB_NONE)
		return false;
	if (f != XCB_INPUT_FOCUS_POINTER_ROOT)
		return within(x, f, win);
	/* PointerRoot: the key goes to the window under the pointer, which a
	 * server with no manager starts with. */
	xcb_query_pointer_reply_t *r = xcb_query_pointer_reply(
		x->c, xcb_query_pointer(x->c, x->root), NULL);
	if (!r)
		return false;
	const xcb_window_t under = r->child;
	free(r);
	/* The pointer's top-level window is the window itself, or the frame a
	 * manager put round it. */
	return under != XCB_NONE &&
		   (within(x, under, win) || within(x, win, under));
}

bool x11q_focus(X11q *x, uint32_t win)
{
	xcb_client_message_event_t ev;
	memset(&ev, 0, sizeof ev);
	ev.response_type = XCB_CLIENT_MESSAGE;
	ev.format        = 32;
	ev.window        = win;
	ev.type          = atom(x, "_NET_ACTIVE_WINDOW");
	/* Source 2 is a pager's, which a manager is meant to honour. */
	ev.data.data32[0] = 2;
	ev.data.data32[1] = XCB_CURRENT_TIME;
	xcb_send_event(x->c, 0, x->root,
				   XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT |
					   XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
				   (const char *)&ev);
	xcb_flush(x->c);
	return true;
}

bool x11q_delete(X11q *x, uint32_t win)
{
	const xcb_atom_t proto = atom(x, "WM_PROTOCOLS");
	const xcb_atom_t del   = atom(x, "WM_DELETE_WINDOW");
	if (!proto || !del)
		return false;
	xcb_client_message_event_t ev;
	memset(&ev, 0, sizeof ev);
	ev.response_type  = XCB_CLIENT_MESSAGE;
	ev.format         = 32;
	ev.window         = win;
	ev.type           = proto;
	ev.data.data32[0] = del;
	ev.data.data32[1] = XCB_CURRENT_TIME;
	/* No mask: the event goes to the window's creator alone, as ICCCM has
	 * a manager send it. */
	xcb_send_event(x->c, 0, win, XCB_EVENT_MASK_NO_EVENT, (const char *)&ev);
	xcb_flush(x->c);
	return true;
}

bool x11q_focus_settled(X11q *x, uint32_t win, double seconds)
{
	const double end = mono() + seconds;
	double       asked = 0.0;
	for (;;) {
		if (x11q_focused(x, win))
			return true;
		const double now = mono();
		if (now >= end)
			return false;
		if (now - asked > 0.5) {
			x11q_focus(x, win);
			asked = now;
		}
		rest(0.03);
	}
}

bool x11q_minimized(X11q *x, uint32_t win)
{
	uint32_t v[32];
	const int n      = prop32(x, win, "_NET_WM_STATE", v, 32);
	const xcb_atom_t hidden = atom(x, "_NET_WM_STATE_HIDDEN");
	for (int i = 0; i < n; i++)
		if (v[i] == hidden)
			return true;
	return false;
}

bool x11q_work_area(X11q *x, int *x0, int *y0, unsigned *w, unsigned *h)
{
	uint32_t desk[1] = { 0 };
	const int d      = prop32(x, x->root, "_NET_CURRENT_DESKTOP", desk, 1);
	const uint32_t at = d == 1 ? desk[0] : 0;
	uint32_t v[64];
	const int n = prop32(x, x->root, "_NET_WORKAREA", v, 64);
	/* The desktop's number is any client's to set. */
	if (at >= 16 || n < (int)(at + 1) * 4)
		return false;
	*x0 = (int)v[at * 4];
	*y0 = (int)v[at * 4 + 1];
	*w  = v[at * 4 + 2];
	*h  = v[at * 4 + 3];
	return true;
}

bool x11q_reparented(X11q *x, uint32_t win, bool *framed, unsigned *fw,
					 unsigned *fh)
{
	xcb_query_tree_reply_t *t = xcb_query_tree_reply(
		x->c, xcb_query_tree(x->c, win), NULL);
	if (!t)
		return false;
	const xcb_window_t parent = t->parent;
	free(t);
	unsigned ww = 0, wh = 0;
	if (!geom(x, win, NULL, NULL, &ww, &wh))
		return false;
	if (parent == x->root) {
		*framed = false;
		*fw     = ww;
		*fh     = wh;
		return true;
	}
	unsigned pw = 0, ph = 0;
	if (!geom(x, parent, NULL, NULL, &pw, &ph))
		return false;
	*framed = !(pw == ww && ph == wh);
	*fw     = pw;
	*fh     = ph;
	return true;
}

bool x11q_frame_extents(X11q *x, uint32_t win, int out[4])
{
	uint32_t v[4] = { 0, 0, 0, 0 };
	if (prop32(x, win, "_NET_FRAME_EXTENTS", v, 4) != 4) {
		/* Not published is not "none": a caller that must tell them apart
		 * asks again. Zeros are what an unframed window publishes. */
		out[0] = out[1] = out[2] = out[3] = 0;
		return true;
	}
	for (int i = 0; i < 4; i++)
		out[i] = (int)v[i];
	return true;
}

bool x11q_wm_class(X11q *x, uint32_t win, char *instance, size_t n, char *cls,
				   size_t m)
{
	unsigned char *b = NULL;
	unsigned       len = 0;
	if (!prop(x, win, "WM_CLASS", &b, &len) || !len) {
		free(b);
		return false;
	}
	/* WM_CLASS is two NUL-terminated strings, the instance and the class. */
	const char *a = (const char *)b;
	size_t      la = 0;
	while (la < len && a[la])
		la++;
	snprintf(instance, n, "%s", a);
	const char *c = a + la + 1;
	if (la + 1 < len)
		snprintf(cls, m, "%s", c);
	else
		cls[0] = '\0';
	free(b);
	return instance[0] != '\0' || cls[0] != '\0';
}

bool x11q_title(X11q *x, uint32_t win, char *out, size_t n)
{
	return title_of(x, win, out, n);
}

bool x11q_row_of(X11q *x, uint32_t drawable, int x0, int y0, unsigned w,
				 unsigned char **row, unsigned *n, unsigned *stride)
{
	*row    = NULL;
	*n      = 0;
	*stride = 0;
	if (w == 0)
		return false;
	xcb_get_image_reply_t *r = xcb_get_image_reply(
		x->c,
		xcb_get_image(x->c, XCB_IMAGE_FORMAT_Z_PIXMAP, drawable,
					  (int16_t)x0, (int16_t)y0, (uint16_t)w, 1,
					  0xffffffff),
		NULL);
	if (!r)
		return false;
	const int len = xcb_get_image_data_length(r);
	if (len <= 0 || (unsigned)len < w) {
		free(r);
		return false;
	}
	unsigned char *p = malloc((size_t)len);
	if (!p) {
		free(r);
		return false;
	}
	memcpy(p, xcb_get_image_data(r), (size_t)len);
	*row    = p;
	*n      = w;
	*stride = (unsigned)len / w;
	free(r);
	return true;
}

uint32_t x11q_root(const X11q *x)
{
	return x->root;
}

bool x11q_move(X11q *x, uint32_t win, int nx, int ny)
{
	uint32_t v[2] = { (uint32_t)nx, (uint32_t)ny };
	xcb_configure_window(x->c, win,
						 XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, v);
	free(xcb_get_input_focus_reply(x->c, xcb_get_input_focus(x->c), NULL));
	return true;
}

bool x11q_warp(X11q *x, uint32_t win, int wx, int wy)
{
	xcb_warp_pointer(x->c, XCB_NONE, win, 0, 0, 0, 0, (int16_t)wx,
					 (int16_t)wy);
	free(xcb_get_input_focus_reply(x->c, xcb_get_input_focus(x->c), NULL));
	return true;
}

bool x11q_row(X11q *x, uint32_t win, unsigned y, unsigned char **row,
			  unsigned *w, unsigned *stride)
{
	unsigned ww = 0, hh = 0;
	if (!geom(x, win, NULL, NULL, &ww, &hh) || y >= hh)
		return false;
	return x11q_row_of(x, win, 0, (int)y, ww, row, w, stride);
}

bool x11q_keysyms(X11q *x, unsigned keycode, unsigned *lo, unsigned *hi)
{
	xcb_get_keyboard_mapping_reply_t *r = xcb_get_keyboard_mapping_reply(
		x->c, xcb_get_keyboard_mapping(x->c, (xcb_keycode_t)keycode, 1),
		NULL);
	if (!r)
		return false;
	const int w = r->keysyms_per_keycode;
	const xcb_keysym_t *syms = xcb_get_keyboard_mapping_keysyms(r);
	const bool ok = w >= 2;
	if (ok) {
		*lo = syms[0];
		*hi = syms[1];
	}
	free(r);
	return ok;
}

bool x11q_set_keysym(X11q *x, unsigned keycode, unsigned lo, unsigned hi)
{
	uint32_t syms[2] = { lo, hi };
	xcb_change_keyboard_mapping(x->c, 1, (xcb_keycode_t)keycode, 2, syms);
	/* Until the server reports the mapping it was given: the library is
	 * told by an event the server queues at the same moment, so it is
	 * ahead of any key pressed after this returns -- and a server that
	 * refused would otherwise answer a check with the old layout. */
	const double end = mono() + 2.0;
	unsigned     got[2] = { 0, 0 };
	while (mono() < end) {
		if (x11q_keysyms(x, keycode, &got[0], &got[1]) && got[0] == lo &&
			got[1] == hi)
			return true;
		rest(0.01);
	}
	return false;
}
