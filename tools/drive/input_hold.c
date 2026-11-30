/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The machine's own keyboard, mouse and touchpad held away from it while a
 * round drives it: input_hold.py's serve, in C, run as root by ssh on this
 * desk and on a bare machine. A hand on the same machine -- a key, a nudge
 * of the mouse, a palm on the touchpad -- otherwise lands in the middle of
 * a round: a focus that moves, a drag that ends early, a check that fails
 * for the hand's reason and not the library's.
 *
 * Each device that is a hand's -- a keyboard (it has letters), a mouse
 * (relative motion and a button), a touchpad or screen (absolute motion and
 * a touch) -- is grabbed exclusively (EVIOCGRAB), so neither the compositor
 * nor the X server reads it. uinput's own devices are left alone (they are
 * virtual, and they are the harness's hands), as is anything else: a power
 * or lid button, a sound card's jack. Before the grab a key or button
 * still down is waited for, since the grab would swallow its release and
 * the compositor would keep it down.
 *
 * A grab goes with the descriptor, and so with this process, which ends
 * when its standard input does (the round's pipe, closed at the round's
 * end or by the harness's own end), after the time limit, or on
 * Ctrl+Alt+Escape -- Control, Alt and Escape held together -- which exits 3,
 * a hand that wants the machine and stops the sweep.
 *
 *     input-hold serve 1800        # by hand: stdin ends it
 */
#include <errno.h>
#include <fcntl.h>
#if defined(__FreeBSD__)
/* The same structs and ioctl names, the encodings FreeBSD's own macros
 * give them: EVIOCGRAB is _IOWINT there, IOC_VOID, where Linux's is
 * _IOW('E', 0x90, int). Its getters answer the number of bytes copied and
 * Linux's 0, so only a negative return is a failure on either. */
#include <dev/evdev/input.h>
#else
#include <linux/input.h>
#endif
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

/* Long past any round; a hold that outlives one has lost its harness. */
#define LIMIT 1800
/* How long a key or button still down is waited for before the grab. Its
 * release a moment after the round starts reaches the compositor this way;
 * after the grace the round goes on and the hold says a key was still
 * down. */
#define GRACE 1.5
/* KEY_CNT bits of held keys and buttons, as EVIOCGKEY reports them. */
#define KEY_BYTES ((KEY_CNT + 7) / 8)
#define MAX_DEV 64

typedef struct {
	int  fd;
	char name[256];
} Dev;

static Dev devs[MAX_DEV];
static int ndevs;

static double mono(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void nap(double s)
{
	struct timespec ts;
	ts.tv_sec  = (time_t)s;
	ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
	nanosleep(&ts, NULL);
}

static bool bitmap_bit(const unsigned char *buf, int bit)
{
	return (buf[bit / 8] >> (bit % 8)) & 1;
}

/* A sysfs capability bitmap, most significant word first: which of its
 * `nbits` bits are set. A file that will not open has nothing set. */
static void sysfs_bits(const char *path, bool *out, int nbits)
{
	memset(out, 0, sizeof(bool) * (size_t)nbits);
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	uint64_t words[16];
	int      nwords = 0;
	char     word[32];
	while (nwords < 16 && fscanf(f, "%31s", word) == 1)
		words[nwords++] = (uint64_t)strtoull(word, NULL, 16);
	fclose(f);
	for (int b = 0; b < nbits; b++) {
		const int i = nwords - 1 - b / 64;
		out[b] = i >= 0 && ((words[i] >> (b % 64)) & 1) != 0;
	}
}

static void sysfs_string(const char *path, char *out, size_t n)
{
	out[0] = '\0';
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	if (!fgets(out, (int)n, f))
		out[0] = '\0';
	fclose(f);
	size_t l = strlen(out);
	while (l && (out[l - 1] == '\n' || out[l - 1] == '\r' ||
				 out[l - 1] == ' '))
		out[--l] = '\0';
}

/* What the device at `path` is, if it is one to hold, in its own name:
 * NULL for a device to leave alone. Linux names the devices through sysfs,
 * whose `device` link leads to /devices/virtual/ for anything uinput or
 * the compositor makes -- the harness's or the desktop's, not a hand's;
 * FreeBSD has no sysfs, so the device is asked for its own capabilities
 * and BUS_VIRTUAL names uinput's there. */
static const char *wanted(int fd, const char *path, char *name, size_t n)
{
	const char *ev = strrchr(path, '/');
	ev             = ev ? ev + 1 : path;
	bool letters, rel, abs, left, touch;
	if (access("/sys/class/input", F_OK) == 0) {
		char dev[320], p[400];
		/* realpath's buffer is PATH_MAX's, which glibc's fortify checks by
		 * the declaration. */
		char real[4096];
		snprintf(dev, sizeof dev, "/sys/class/input/%.32s/device", ev);
		if (!realpath(dev, real) || strstr(real, "/virtual/"))
			return NULL;
		bool keys[KEY_CNT], rs[REL_CNT], as[ABS_CNT];
		snprintf(p, sizeof p, "%s/name", dev);
		sysfs_string(p, name, n);
		snprintf(p, sizeof p, "%s/capabilities/key", dev);
		sysfs_bits(p, keys, KEY_CNT);
		snprintf(p, sizeof p, "%s/capabilities/rel", dev);
		sysfs_bits(p, rs, REL_CNT);
		snprintf(p, sizeof p, "%s/capabilities/abs", dev);
		sysfs_bits(p, as, ABS_CNT);
		letters = keys[KEY_A];
		left    = keys[BTN_LEFT];
		touch   = keys[BTN_TOUCH];
		rel     = rs[REL_X];
		abs     = as[ABS_X];
	} else {
		struct input_id id;
		memset(&id, 0, sizeof id);
		if (ioctl(fd, EVIOCGID, &id) < 0 || id.bustype == BUS_VIRTUAL)
			return NULL;
		unsigned char buf[KEY_BYTES];
		memset(buf, 0, sizeof buf);
		if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof buf), buf) < 0)
			return NULL;
		letters = bitmap_bit(buf, KEY_A);
		left    = bitmap_bit(buf, BTN_LEFT);
		touch   = bitmap_bit(buf, BTN_TOUCH);
		memset(buf, 0, sizeof buf);
		rel = ioctl(fd, EVIOCGBIT(EV_REL, sizeof buf), buf) >= 0 &&
			  bitmap_bit(buf, REL_X);
		memset(buf, 0, sizeof buf);
		abs = ioctl(fd, EVIOCGBIT(EV_ABS, sizeof buf), buf) >= 0 &&
			  bitmap_bit(buf, ABS_X);
		memset(name, 0, n);
		if (ioctl(fd, EVIOCGNAME((int)n - 1), name) < 0)
			name[0] = '\0';
	}
	if (!name[0])
		snprintf(name, n, "%.200s", ev);
	if (letters || (rel && left) || (abs && touch))
		return name;
	return NULL;
}

static bool keys_down(void)
{
	unsigned char buf[KEY_BYTES];
	for (int i = 0; i < ndevs; i++) {
		memset(buf, 0, sizeof buf);
		if (ioctl(devs[i].fd, EVIOCGKEY(sizeof buf), buf) < 0)
			continue;
		for (int b = 0; b < KEY_CNT; b++)
			if (bitmap_bit(buf, b))
				return true;
	}
	return false;
}

static int by_name(const void *a, const void *b)
{
	return strcmp(((const char *const *)a)[0], ((const char *const *)b)[0]);
}

/* One pass of the device's events: what is down, and whether the chord
 * is. A device that went is closed and dropped from the hold. */
static void read_events(int i, bool *down)
{
	unsigned char buf[sizeof(struct input_event) * 64];
	const ssize_t n = read(devs[i].fd, buf, sizeof buf);
	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (n <= 0) {
		/* Unplugged, or gone: closed as well, or the grab would stay on
		 * a keyboard whose Ctrl+Alt+Escape nobody reads any more. */
		close(devs[i].fd);
		devs[i] = devs[--ndevs];
		return;
	}
	for (ssize_t off = 0;
		 off + (ssize_t)sizeof(struct input_event) <= n;
		 off += (ssize_t)sizeof(struct input_event)) {
		struct input_event ev;
		memcpy(&ev, buf + off, sizeof ev);
		if (ev.type != EV_KEY || ev.code >= KEY_CNT)
			continue;
		down[ev.code] = ev.value != 0;
	}
}

static int serve(int limit)
{
	for (int i = 0; i < 256 && ndevs < MAX_DEV; i++) {
		char path[64], name[256];
		snprintf(path, sizeof path, "/dev/input/event%d", i);
		const int fd = open(path, O_RDONLY | O_NONBLOCK);
		if (fd < 0)
			continue;
		/* Opened first: where there is no sysfs, the device is what is
		 * asked what it is. */
		if (!wanted(fd, path, name, sizeof name)) {
			close(fd);
			continue;
		}
		devs[ndevs].fd = fd;
		snprintf(devs[ndevs].name, sizeof devs[ndevs].name, "%s", name);
		ndevs++;
	}

	/* Read the devices' own state, before any of them is grabbed. */
	bool         settled = false;
	const double end     = mono() + GRACE;
	for (;;) {
		if (!keys_down()) {
			settled = true;
			break;
		}
		if (mono() >= end)
			break;
		nap(0.02);
	}

	int held = 0;
	for (int i = 0; i < ndevs; i++) {
		if (ioctl(devs[i].fd, EVIOCGRAB, 1) < 0) {
			close(devs[i].fd);
			continue;
		}
		devs[held++] = devs[i];
	}
	ndevs = held;
	const char *names[MAX_DEV];
	for (int i = 0; i < ndevs; i++)
		names[i] = devs[i].name;
	qsort(names, (size_t)ndevs, sizeof names[0], by_name);
	printf("held %d%s:", ndevs,
		   settled ? "" : " (keys were still down)");
	for (int i = 0; i < ndevs; i++)
		printf("%s%s", i ? "; " : " ", names[i]);
	printf("\n");
	fflush(stdout);

	bool         down[KEY_CNT];
	const double deadline = mono() + (double)limit;
	memset(down, 0, sizeof down);
	for (;;) {
		const double left = deadline - mono();
		if (left <= 0) {
			printf("released: the time limit\n");
			fflush(stdout);
			return 0;
		}
		struct pollfd pfd[1 + MAX_DEV];
		int           n = 0;
		pfd[n++] = (struct pollfd){ 0, POLLIN, 0 };
		for (int i = 0; i < ndevs; i++)
			pfd[n++] = (struct pollfd){ devs[i].fd, POLLIN, 0 };
		const int ms = left < 5.0 ? (int)(left * 1000.0) + 1 : 5000;
		const int r  = poll(pfd, (nfds_t)n, ms);
		if (r <= 0)
			continue;
		if (pfd[0].revents) {
			char buf[4096];
			const ssize_t k = read(0, buf, sizeof buf);
			if (k == 0) {
				printf("released: the round is over\n");
				fflush(stdout);
				return 0;
			}
		}
		for (int d = 1; d < n; d++) {
			if (!pfd[d].revents)
				continue;
			int k = -1;
			for (int j = 0; j < ndevs && k < 0; j++)
				if (devs[j].fd == pfd[d].fd)
					k = j;
			if (k >= 0)
				read_events(k, down);
		}
		if (down[KEY_ESC] &&
			(down[KEY_LEFTCTRL] || down[KEY_RIGHTCTRL]) &&
			(down[KEY_LEFTALT] || down[KEY_RIGHTALT])) {
			printf("released: by hand\n");
			fflush(stdout);
			return 3;
		}
	}
}

int main(int argc, char **argv)
{
	if (argc >= 2 && !strcmp(argv[1], "serve"))
		return serve(argc > 2 ? atoi(argv[2]) : LIMIT);
	printf("input-hold serve <seconds>: the machine's own devices held away "
		   "from it, as root\n");
	return 2;
}
