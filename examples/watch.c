/*
 * SPDX-License-Identifier: CC0-1.0
 *
 * Written in 2026 by Janos Sonntag and dedicated to the public domain.
 *
 * A descriptor of the program's own in the pump's wait, and calls handed to
 * the main thread from the others: no thread of the program's sits in a
 * read, and nothing the main thread owns is touched from another.
 *
 * A worker ticks down a pipe (a semaphore on Windows, where the wait takes
 * handles) and the main thread counts the ticks as the pump finds them.
 * Space pauses the count: the key is read on the render thread and the watch
 * is the main thread's, so the press is posted there. The worker's last act
 * is a post as well, which joins it and gives the descriptor back.
 *
 * Shows: fnl_watch fnl_watch_set fnl_unwatch fnl_post_main
 */

#include <fenestal/fenestal.h>

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#endif

enum { TICKS = 40 };

typedef struct {
	FnlApp *app;
	/* The main thread's: the watch, NULL once the stream has ended, and
	 * whether it is paused and the worker joined. */
	FnlWatch *watch;
	bool paused;
	bool joined;
	/* Written on the main thread or the worker, read on the render
	 * thread, which draws them. */
	_Atomic int ticks;
	_Atomic bool shown_paused;
	_Atomic bool finished;
	_Atomic bool stop; /* the window closed first: the worker ends early */
#ifdef _WIN32
	HANDLE sem;
	HANDLE thread;
#else
	int fds[2]; /* the pipe: read end watched, write end the worker's */
	pthread_t thread;
#endif
} State;

/* ---- the worker: the other side of the descriptor ------------------------ */

static void finished(void *ud);

static void worker_run(State *s)
{
	for (int i = 0; i < TICKS && !s->stop; i++) {
#ifdef _WIN32
		Sleep(250);
		ReleaseSemaphore(s->sem, 1, NULL);
#else
		const struct timespec quarter = { 0, 250000000 };
		nanosleep(&quarter, NULL);
		const char b = 1;
		if (write(s->fds[1], &b, 1) != 1)
			break;
#endif
	}
#ifndef _WIN32
	/* The reader sees the end of the stream once what is queued is read. */
	close(s->fds[1]);
#endif
	/* The join is the main thread's, as the thread is: posted, and posted
	 * again where sixteen calls are already queued -- unless the window has
	 * closed, after which nothing takes the queue and main() joins. */
	while (!s->stop && !fnl_post_main(s->app, finished, s)) {
#ifdef _WIN32
		Sleep(10);
#else
		const struct timespec brief = { 0, 10000000 };
		nanosleep(&brief, NULL);
#endif
	}
}

#ifdef _WIN32
static DWORD WINAPI worker_thread(LPVOID ud)
{
	worker_run(ud);
	return 0;
}
#else
static void *worker_thread(void *ud)
{
	worker_run(ud);
	return NULL;
}
#endif

/* ---- the main thread's side ---------------------------------------------- */

/* The descriptor gone from the wait, then closed: in that order, since a
 * number closed while it is still watched is the next descriptor's. */
static void stream_end(State *s)
{
	if (!s->watch)
		return;
	fnl_unwatch(s->watch);
	s->watch = NULL;
#ifdef _WIN32
	CloseHandle(s->sem);
#else
	close(s->fds[0]);
#endif
}

/* On the main thread, at the end of a pump turn that found a tick. One a
 * call: the readiness is level-triggered, so the rest come on the turns
 * after, and nothing here has to drain the pipe. */
static void on_tick(void *ud, FnlWatch *watch, uint32_t ready)
{
	State *s = ud;
	(void)watch;
#ifdef _WIN32
	/* On Windows the wait took one of the semaphore's count already. */
	(void)ready;
	s->ticks++;
#else
	if (ready & FNL_WATCH_READ) {
		char b;
		const ssize_t got = read(s->fds[0], &b, 1);
		if (got > 0) {
			s->ticks++;
			fnl_invalidate(s->app);
			return;
		}
		if (got < 0 && (errno == EAGAIN || errno == EINTR))
			return;
	}
	/* The end of the stream, or a hangup with nothing left to read. */
	stream_end(s);
#endif
	fnl_invalidate(s->app);
}

/* Posted from the render thread when Space is pressed. */
static void toggle_pause(void *ud)
{
	State *s = ud;
	if (!s->watch)
		return;
	/* Asking for nothing takes the descriptor out of the wait; the ticks
	 * queue in the pipe meanwhile and are counted once it is back. */
	if (fnl_watch_set(s->watch, s->paused ? FNL_WATCH_READ : 0)) {
		s->paused = !s->paused;
		s->shown_paused = s->paused;
		fnl_invalidate(s->app);
	}
}

static void join_worker(State *s)
{
	if (s->joined)
		return;
#ifdef _WIN32
	WaitForSingleObject(s->thread, INFINITE);
	CloseHandle(s->thread);
#else
	pthread_join(s->thread, NULL);
#endif
	s->joined = true;
}

/* Posted by the worker as it ends. */
static void finished(void *ud)
{
	State *s = ud;
	join_worker(s);
#ifdef _WIN32
	/* A semaphore has no end of its own to report: the post says there is
	 * no more, and what is left of the count is taken here: the pump takes
	 * one a turn, and the post may come before it has taken them all. */
	if (s->watch)
		while (WaitForSingleObject(s->sem, 0) == WAIT_OBJECT_0)
			s->ticks++;
	stream_end(s);
#endif
	s->finished = true;
	fnl_invalidate(s->app);
}

/* ---- the render thread's side -------------------------------------------- */

static void on_overlay(void *ud, FnlApp *app, const FnlFrame *frame)
{
	State *s = ud;
	(void)frame;
	FnlEvent ev;
	while (fnl_poll_event(app, &ev)) {
		if (ev.type == FNL_EVENT_KEY && ev.key.pressed && !ev.key.repeat &&
			ev.key.key == FNL_KEY_SPACE)
			(void)fnl_post_main(app, toggle_pause, s);
	}
	const FnlColor ink = { 0.9f, 0.9f, 0.9f, 1.0f };
	char line[96];
	snprintf(line, sizeof line, "%d of %d ticks%s%s", s->ticks, TICKS,
			 s->shown_paused ? "  paused" : "",
			 s->finished ? "  the worker has ended" : "  (Space pauses)");
	fnl_overlay_text(app, 16, 48, FNL_TEXT_BODY, ink, line);
}

int main(void)
{
	static State s;
	FnlInitDesc desc;
	memset(&desc, 0, sizeof desc);
	desc.size           = sizeof desc;
	desc.header_version = FNL_VERSION;
	desc.title          = "watch";
	desc.renderers      = FNL_RENDERERS_ANY;
	if (fnl_init(&desc, &s.app) < 0)
		return 1;
	/* A still picture: the scene's clock, which runs from the first frame, is
	 * stopped, or the window would draw every frame and never rest. */
	fnl_set_scene_motion(s.app, false);

	intptr_t handle;
#ifdef _WIN32
	s.sem  = CreateSemaphoreW(NULL, 0, TICKS, NULL);
	handle = (intptr_t)s.sem;
	if (!s.sem) {
		fnl_shutdown(s.app);
		return 1;
	}
#else
	/* Non-blocking, so a read the pump was wrong about returns at once. */
	if (pipe(s.fds) != 0) {
		fnl_shutdown(s.app);
		return 1;
	}
	/* Not inherited by anything the program starts: it would hold the
	 * writing end and write ticks of its own. */
	fcntl(s.fds[0], F_SETFD, FD_CLOEXEC);
	fcntl(s.fds[1], F_SETFD, FD_CLOEXEC);
	fcntl(s.fds[0], F_SETFL, fcntl(s.fds[0], F_GETFL) | O_NONBLOCK);
	handle = s.fds[0];
#endif
	if (fnl_watch(s.app, handle, FNL_WATCH_READ, on_tick, &s, &s.watch) <
		0) {
		fprintf(stderr, "fnl_watch: %s\n", fnl_last_error());
		fnl_shutdown(s.app);
		return 1;
	}

#ifdef _WIN32
	s.thread = CreateThread(NULL, 0, worker_thread, &s, 0, NULL);
	const bool started = s.thread != NULL;
#else
	const bool started =
		pthread_create(&s.thread, NULL, worker_thread, &s) == 0;
#endif
	if (!started)
		s.joined = true;

	FnlCallbacks cb;
	memset(&cb, 0, sizeof cb);
	cb.size       = sizeof cb;
	cb.ud         = &s;
	cb.on_overlay = on_overlay;
	const FnlResult rc = fnl_run(s.app, &cb);

	/* Closed before the worker was done: its last post is never run, so
	 * what it would have done is done here, once it has been told to stop
	 * and has. */
	s.stop = true;
	join_worker(&s);
	stream_end(&s);
#ifndef _WIN32
	if (!started)
		close(s.fds[1]);
#endif
	fnl_shutdown(s.app);
	return rc < 0;
}
