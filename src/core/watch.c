/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The main thread's own loop: the calls another thread hands it
 * (fnl_post_main()) and the caller's descriptors in the pump's wait
 * (fnl_watch()). Both are the host's and both are run by fnl_pump() after
 * the backend's turn, on the thread that pumps; the wait itself is each
 * backend's (FnlBackendVtbl::watch_add), which reports what it found with
 * app_watch_ready().
 *
 * Run at the end of the turn rather than where the backend finds them:
 * the caller's function may take a watch away, make one or post again, and
 * none of that may happen while a backend is walking its wait's answer. The
 * end of the turn is also where the caller's own loop would have run them.
 */

#include "core/app.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* What a watch may ask for; ERROR and HANGUP are reported unasked, so asking
 * for them is taken and changes nothing. */
#define WATCH_ASKABLE (FNL_WATCH_READ | FNL_WATCH_WRITE)
#define WATCH_ALL                                                              \
	(FNL_WATCH_READ | FNL_WATCH_WRITE | FNL_WATCH_ERROR | FNL_WATCH_HANGUP)

/* ---- fnl_post_main() --------------------------------------------------- */

bool fnl_post_main(FnlApp *app, void (*fn)(void *ud), void *ud)
{
	App *a = (App *)app;
	if (!a || !a->host || !fn)
		return false;
	Host *h = a->host;
	bool ok = false;
	fnl_mutex_lock(&h->post_lock);
	if (h->main_post_n < APP_POST_MAX) {
		h->main_post[h->main_post_n].fn = fn;
		h->main_post[h->main_post_n].ud = ud;
		h->main_post_n++;
		ok = true;
	}
	fnl_mutex_unlock(&h->post_lock);
	/* The wake is the backend's, which every knob's request uses too: a
	 * pump blocked for ever returns, and one between turns finds it set. */
	if (ok && h->backend)
		h->backend->wakeup(a);
	return ok;
}

/* The lot, taken under the lock and run outside it: a call may post again,
 * and that post is the next turn's rather than this loop's, so a function
 * that reposts itself cannot hold the pump in one turn. */
void app_post_main_drain(Host *h)
{
	struct AppPost run[APP_POST_MAX];
	int n;
	fnl_mutex_lock(&h->post_lock);
	n = h->main_post_n;
	if (n)
		memcpy(run, h->main_post, (size_t)n * sizeof run[0]);
	h->main_post_n = 0;
	fnl_mutex_unlock(&h->post_lock);
	if (!n)
		return;
	const bool was  = h->in_callback;
	h->in_callback = true;
	for (int i = 0; i < n; i++)
		run[i].fn(run[i].ud);
	h->in_callback = was;
}

/* ---- fnl_watch() ------------------------------------------------------- */

/* A handle that can be one at all: a descriptor's number on POSIX, which
 * the backends' waits hold as an int, and on Windows neither NULL nor
 * INVALID_HANDLE_VALUE, the two a failed open hands back. */
static bool handle_valid(intptr_t handle)
{
#if defined(_WIN32)
	return handle != 0 && handle != -1;
#else
	return handle >= 0 && handle <= INT_MAX;
#endif
}

static FnlWatch *watch_find(Host *h, intptr_t handle)
{
	for (FnlWatch *w = h->watches; w; w = w->next)
		if (!w->dead && w->handle == handle)
			return w;
	return NULL;
}

FnlResult fnl_watch(FnlApp *app, intptr_t handle, uint32_t events,
					FnlWatchFn fn, void *ud, FnlWatch **out)
{
	App *a = (App *)app;
	if (out)
		*out = NULL;
	if (!a || !a->host || !out)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_watch(): no app, or nowhere to put the watch");
	/* The wait is the pump's, and the pump is the main thread's. */
	if (app_thread() != APP_THREAD_MAIN)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_watch() must be called on the thread that "
						"called fnl_init()");
	if (!fn)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT, "fnl_watch(): no function");
	if (events & ~(uint32_t)WATCH_ALL)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_watch(): events 0x%x name none this library "
						"knows",
						(unsigned)events);
	if (!handle_valid(handle))
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_watch(): %lld is no handle",
						(long long)handle);
	Host *h = a->host;
	/* Two watches on one descriptor would be one entry in an epoll set, and
	 * the second's readiness the first's: refused, not merged. */
	if (watch_find(h, handle))
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_watch(): %lld is watched already",
						(long long)handle);
	FnlWatch *w = calloc(1, sizeof *w);
	if (!w)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY, "out of memory for a watch");
	w->host   = h;
	w->handle = handle;
	w->events = events & WATCH_ASKABLE;
	w->fn     = fn;
	w->ud     = ud;
	if (!h->backend->watch_add(a, w)) {
		free(w);
		return FNL_ERR_SYSTEM; /* the backend said why */
	}
	/* At the head: a watch made inside a dispatch is not visited by the
	 * walk under way, whose readiness it was not part of. */
	w->next    = h->watches;
	h->watches = w;
	*out       = w;
	return FNL_OK;
}

bool fnl_watch_set(FnlWatch *w, uint32_t events)
{
	if (!w || w->dead)
		return false;
	if (app_thread() != APP_THREAD_MAIN) {
		fnl_log(FNL_LOG_ERROR, "fnl_watch_set() must be called on the "
							   "thread that called fnl_init()");
		return false;
	}
	if (events & ~(uint32_t)WATCH_ALL) {
		fnl_log(FNL_LOG_ERROR, "fnl_watch_set(): events 0x%x name none this "
							   "library knows",
				(unsigned)events);
		return false;
	}
	const uint32_t was = w->events;
	const uint32_t now = events & WATCH_ASKABLE;
	if (now == was)
		return true;
	w->events = now;
	if (!w->host->backend->watch_set(w->host->windows, w, was)) {
		w->events = was;
		return false;
	}
	return true;
}

static void watch_free_dead(Host *h)
{
	FnlWatch **at = &h->watches;
	while (*at) {
		FnlWatch *w = *at;
		if (w->dead) {
			*at = w->next;
			free(w);
		} else {
			at = &w->next;
		}
	}
	h->watch_dead = false;
}

void fnl_unwatch(FnlWatch *w)
{
	if (!w || w->dead)
		return;
	if (app_thread() != APP_THREAD_MAIN) {
		fnl_log(FNL_LOG_ERROR, "fnl_unwatch() must be called on the thread "
							   "that called fnl_init()");
		return;
	}
	Host *h = w->host;
	/* Out of the wait now, whatever the walk: the caller closes the
	 * descriptor next, and a number in an epoll set past its close is the
	 * set's to report under the next descriptor's name. */
	h->backend->watch_del(h->windows, w);
	w->dead = true;
	h->watch_dead = true;
	if (!h->watch_walking)
		watch_free_dead(h);
}

/* What the turn found on `handle`, kept for the dispatch. What was not asked
 * for is not kept, but ERROR and HANGUP always are; a handle no live watch
 * has is the backend's to make of. */
bool app_watch_ready(Host *h, intptr_t handle, uint32_t ready)
{
	FnlWatch *w = watch_find(h, handle);
	if (!w)
		return false;
	w->ready |= ready & (w->events | FNL_WATCH_ERROR | FNL_WATCH_HANGUP);
	return true;
}

/* Each watch the turn found ready, once, with what it found. A watch that
 * asks for nothing now -- set so by another's `fn` during this walk -- is
 * not called: it is out of the wait, and the readiness is from before. */
void app_watch_dispatch(Host *h)
{
	const bool was     = h->in_callback;
	h->in_callback    = true;
	h->watch_walking  = true;
	for (FnlWatch *w = h->watches; w; w = w->next) {
		const uint32_t ready = w->ready;
		w->ready             = 0;
		if (!ready || w->dead || !w->events)
			continue;
		w->fn(w->ud, w, ready & (w->events | FNL_WATCH_ERROR |
								 FNL_WATCH_HANGUP));
	}
	h->watch_walking = false;
	h->in_callback   = was;
	if (h->watch_dead)
		watch_free_dead(h);
}

/* The host is going: every watch out of the wait, while the backend's state
 * is still there to take it out of, and freed. `a` is the host's last
 * window. */
void app_watches_close(App *a)
{
	Host *h = a->host;
	while (h->watches) {
		FnlWatch *w = h->watches;
		h->watches  = w->next;
		if (!w->dead && h->backend)
			h->backend->watch_del(a, w);
		free(w);
	}
	h->watch_dead = false;
}
