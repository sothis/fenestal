/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The event loop's plumbing: the descriptor set the pump blocks in, the
 * wakeup another thread or a signal handler writes, and how long a pump may
 * block while something is owed. What the backends with no character
 * delivery of their own share and none owns.
 *
 * The set is level-triggered on purpose: neither the Wayland nor the X11
 * backend's read drains its socket to EAGAIN, and a descriptor with data
 * still buffered must go on being reported. Linux's epoll and FreeBSD's
 * poll both are.
 *
 * Inline, so that this is a header a backend includes and not a source file
 * a build has to list. FreeBSD's poll() set lives in loop_bsd.c, which does
 * need listing.
 */

#ifndef FNL_LOOP_H
#define FNL_LOOP_H

#include "core/app.h"

#include <limits.h>

/* What a wait found on a descriptor. The four are Linux's EPOLLIN/OUT/ERR/
 * HUP as FreeBSD's poll reports them; a backend tests the ones it cares
 * about. */
typedef struct {
	int      fd;
	unsigned events;
} LoopEvent;

#define LOOP_IN  (1u << 0)
#define LOOP_OUT (1u << 1)
#define LOOP_ERR (1u << 2)
#define LOOP_HUP (1u << 3)

/* One fd's worth of readiness in the wait's answer; the caller's array is
 * at most LOOP_EVENTS. */
#define LOOP_EVENTS 16

typedef struct Loop Loop;

/* An eventfd, or a pipe where the system has none: the two ends are one
 * descriptor on Linux and two on FreeBSD, because there a pipe end cannot
 * write to itself. Written from signal handlers, so nothing here but
 * write() and read(). */
typedef struct {
	int fd;
	int wfd;
} LoopWake;

#if defined(__linux__)
#include "backend/loop_linux.h"
#elif defined(__FreeBSD__)
#include "backend/loop_bsd.h"
#else
#error "the event loop's plumbing is Linux's or FreeBSD's"
#endif

/* ---- the caller's descriptors (fnl_watch()) ---------------------------
 *
 * The seam's three watch entries over a Loop, which is all the three
 * backends with one need: a watch asking for nothing is out of the set,
 * since an error or a hangup would otherwise end every wait for it. Each
 * refusal is recorded, as the seam asks. */

static inline unsigned loop_watch_want(uint32_t events)
{
	return ((events & FNL_WATCH_READ) ? LOOP_IN : 0u) |
		   ((events & FNL_WATCH_WRITE) ? LOOP_OUT : 0u);
}

static inline bool loop_watch_refused(const FnlWatch *w)
{
	const int e = errno;
	/* The result is the caller's to read in fnl_last_error(). */
	const FnlResult rc =
		fnl_fail(FNL_ERR_SYSTEM, "descriptor %d cannot be watched: %s",
				 (int)w->handle, strerror(e));
	(void)rc;
	return false;
}

static inline bool loop_watch_add(Loop *l, const FnlWatch *w)
{
	if (!w->events)
		return true;
	return loop_watch_mask(l, (int)w->handle, loop_watch_want(w->events),
						   true) ||
		   loop_watch_refused(w);
}

static inline bool loop_watch_set(Loop *l, const FnlWatch *w, uint32_t was)
{
	if (!w->events) {
		if (was)
			loop_del(l, (int)w->handle);
		return true;
	}
	return loop_watch_mask(l, (int)w->handle, loop_watch_want(w->events),
						   !was) ||
		   loop_watch_refused(w);
}

static inline void loop_watch_del(Loop *l, const FnlWatch *w)
{
	if (w->events)
		loop_del(l, (int)w->handle);
}

/* What a wait found on a descriptor no backend's own, handed to the watch
 * that has it; false where none does. */
static inline bool loop_watch_hit(Host *h, const LoopEvent *ev)
{
	uint32_t ready = 0;
	if (ev->events & LOOP_IN)
		ready |= FNL_WATCH_READ;
	if (ev->events & LOOP_OUT)
		ready |= FNL_WATCH_WRITE;
	if (ev->events & LOOP_ERR)
		ready |= FNL_WATCH_ERROR;
	if (ev->events & LOOP_HUP)
		ready |= FNL_WATCH_HANGUP;
	return app_watch_ready(h, ev->fd, ready);
}

/* How long the pump may block, in epoll_wait/poll milliseconds: for ever
 * unless a deadline is owed, and then until the nearer of the two, rounded
 * up so the wait cannot end a fraction of a millisecond early and spin. A
 * negative deadline is none; zero or a past one is no wait at all. */
static inline int loop_wait_ms(double a, double b)
{
	double left = 0.0;
	bool any = false;
	if (a >= 0.0) {
		left = a - now_seconds();
		any  = true;
	}
	if (b >= 0.0) {
		const double other = b - now_seconds();
		if (!any || other < left)
			left = other;
		any = true;
	}
	if (!any)
		return -1;
	if (left <= 0.0)
		return 0;
	/* A deadline further off than an int can name -- a compositor's repeat
	 * delay is an int32 of milliseconds, up to 2.1e6 s -- is waited for an
	 * int's worth at a time: the conversion is not the wire's to
	 * overflow. */
	if (left >= 2147483.647) /* INT_MAX milliseconds, in seconds */
		return INT_MAX;
	return (int)(left * 1e3) + 1;
}

/* An input's stamp, on CLOCK_MONOTONIC in microseconds -- the clock the
 * compositors, the X server and evdev (EVIOCSCLOCKID) stamp input on, and
 * the one now_seconds() reads here -- as the age app_input_age() takes. A
 * stamp on another clock is an age past INPUT_AGE_MAX, or below zero, and
 * is taken for none. */
static inline void loop_input_us(App *a, uint64_t us)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	const uint64_t now =
		(uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
	app_input_age(a, now >= us ? (double)(now - us) * 1e-6 : -1.0);
}

/* Wayland's and the X server's: whole milliseconds of that clock, wrapping
 * in 32 bits, so the age is the difference in 32 bits. The stamp is the
 * millisecond the input fell in, so it is taken from that millisecond's
 * middle. */
static inline void loop_input_ms(App *a, uint32_t ms)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	const uint64_t now_us =
		(uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
	const int32_t d = (int32_t)((uint32_t)(now_us / 1000u) - ms);
	app_input_age(
		a, d < 0 ? -1.0 : d * 1e-3 + (double)(now_us % 1000u) * 1e-6 - 0.5e-3);
}

#endif /* FNL_LOOP_H */
