/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * What an X server can be asked about a window, for the harness. Nothing
 * here drives a window -- input is the portal's on this desk and uinput's on
 * a bare machine -- and the one request it makes of a manager, x11q_focus(),
 * is _NET_ACTIVE_WINDOW and never SetInputFocus (x11q.c says why).
 *
 * Core xcb and nothing beside it, linked by the tool and by no consumer of
 * the library: the library opens xcb at run time and this does not.
 */
#ifndef FNL_DRIVE_X11Q_H
#define FNL_DRIVE_X11Q_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct X11q X11q;

/* $DISPLAY, or NULL where there is no server. `at` names the display
 * instead (":90", a forwarded socket), for a server that is another
 * machine's. */
X11q *x11q_open(void);
X11q *x11q_open_at(const char *at);
void  x11q_close(X11q *x);

/* One toplevel of the process, by a text of its title, in the tree's order;
 * 0 where none appeared within `seconds`. `index` picks among several. */
uint32_t x11q_find(X11q *x, long pid, const char *title, double seconds,
				   int index);
/* Every toplevel of the process whose title holds `title`, up to `max`;
 * returns how many, waiting up to `seconds` for the first. */
int x11q_windows(X11q *x, long pid, const char *title, double seconds,
				 uint32_t *out, int max);

/* Absolute position and size on the root. */
bool x11q_geom(X11q *x, uint32_t win, int *x0, int *y0, unsigned *w,
			   unsigned *h);
bool x11q_pointer(X11q *x, int *px, int *py);
bool x11q_root_size(X11q *x, unsigned *w, unsigned *h);

/* Ask the manager to activate it, and whether keys go to it now: the
 * server's input focus and _NET_ACTIVE_WINDOW together. */
bool x11q_focus(X11q *x, uint32_t win);
/* The window asked to close as a window manager's close button asks: a
 * WM_PROTOCOLS message of WM_DELETE_WINDOW sent to its owner, which needs
 * no manager. */
bool x11q_delete(X11q *x, uint32_t win);
bool x11q_focus_settled(X11q *x, uint32_t win, double seconds);
bool x11q_focused(X11q *x, uint32_t win);
/* Whether a key typed now goes to `win`: the input focus in it, or
 * PointerRoot with the pointer over it -- what a server with no manager
 * has, where x11q_focused()'s _NET_ACTIVE_WINDOW is nobody's to set. */
bool x11q_keys_to(X11q *x, uint32_t win);

bool x11q_minimized(X11q *x, uint32_t win);
bool x11q_work_area(X11q *x, int *x0, int *y0, unsigned *w, unsigned *h);
/* Whether a frame was put round it, and what that did: `framed` is false
 * where the parent is still the root, or a frame of the client's own size. */
bool x11q_reparented(X11q *x, uint32_t win, bool *framed, unsigned *fw,
					 unsigned *fh);
bool x11q_frame_extents(X11q *x, uint32_t win, int out[4]);
bool x11q_wm_class(X11q *x, uint32_t win, char *instance, size_t n,
				   char *cls, size_t m);
bool x11q_title(X11q *x, uint32_t win, char *out, size_t n);

/* One row of the window's own pixels, ZPixmap, as the server leaves them
 * (four bytes a pixel at depth 24 and 32): malloc'd into `row`, with the
 * width and the stride of a pixel. False where it cannot be read. */
bool x11q_row(X11q *x, uint32_t win, unsigned y, unsigned char **row,
			  unsigned *w, unsigned *stride);

/* A row of any drawable -- the root, for the composited screen -- from
 * (x0, y0), `w` pixels wide. Under a compositor a window's own drawable can
 * be a frame behind what is on screen (XWayland presents through DRI3), so a
 * check that asks what a person sees reads the root. */
bool x11q_row_of(X11q *x, uint32_t drawable, int x0, int y0, unsigned w,
				 unsigned char **row, unsigned *n, unsigned *stride);
uint32_t x11q_root(const X11q *x);
/* A managed window is moved by asking the manager the ICCCM way; an
 * undecorated one this round found unreparented is a ConfigureWindow. */
bool x11q_move(X11q *x, uint32_t win, int nx, int ny);
/* The pointer put at a place on `win` (the root, for a screen point): core
 * protocol, and no XTEST, which this tree never sends to a desktop. */
bool x11q_warp(X11q *x, uint32_t win, int wx, int wy);

/* Two keysyms on one keycode, as ChangeKeyboardMapping is -- for a key made
 * a dead one for the length of a check. The caller puts them back, reading
 * the old pair first. */
bool x11q_keysyms(X11q *x, unsigned keycode, unsigned *lo, unsigned *hi);
bool x11q_set_keysym(X11q *x, unsigned keycode, unsigned lo, unsigned hi);

#endif /* FNL_DRIVE_X11Q_H */
