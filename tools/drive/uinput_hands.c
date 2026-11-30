/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A keyboard and a mouse that are not there, on a bare machine:
 * uinput_hands.py in C, run there as root by the stress round. Two uinput
 * devices, which the kernel then offers like any others -- weston reads
 * them through libinput and the KMS backend through evdev itself -- so what
 * is driven is the whole path a hand takes.
 *
 * One command a line on stdin, each answered `ok` once written, and `ready`
 * once the devices exist:
 *
 *     key CODE 0|1      an evdev key code, up or down
 *     btn CODE 0|1      BTN_LEFT 272 and on
 *     rel DX DY         relative motion, whole counts
 *     wheel N           detents, positive away from the user
 *
 * The devices go when stdin closes. A new device is not found at once --
 * udev sets its group, inotify tells the KMS backend and libinput adds it
 * in weston -- so the first command waits a second after creation.
 */
#include <errno.h>
#include <fcntl.h>
#if defined(__FreeBSD__)
/* The same structs and ioctl names, the encodings FreeBSD's own macros
 * give them: _IO and _IOWINT are IOC_VOID there, and the bit setters take
 * their int by value, as Linux's _IOW('U', 100, int) does. */
#include <dev/evdev/input.h>
#include <dev/evdev/uinput.h>
#else
#include <linux/input.h>
#include <linux/uinput.h>
#endif
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define SETTLE 1.0

static void nap(double s)
{
	struct timespec ts;
	ts.tv_sec  = (time_t)s;
	ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
	nanosleep(&ts, NULL);
}

static int device(const char *name, const int *keys, int nkeys, bool rel,
				  bool repeat)
{
	const int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
	if (fd < 0) {
		fprintf(stderr, "uinput-hands: /dev/uinput: %s\n", strerror(errno));
		return -1;
	}
	if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0)
		goto bad;
	for (int i = 0; i < nkeys; i++)
		if (ioctl(fd, UI_SET_KEYBIT, keys[i]) < 0)
			goto bad;
	if (rel) {
		if (ioctl(fd, UI_SET_EVBIT, EV_REL) < 0 ||
			ioctl(fd, UI_SET_RELBIT, REL_X) < 0 ||
			ioctl(fd, UI_SET_RELBIT, REL_Y) < 0 ||
			ioctl(fd, UI_SET_RELBIT, REL_WHEEL) < 0 ||
			ioctl(fd, UI_SET_RELBIT, REL_HWHEEL) < 0)
			goto bad;
	}
	if (repeat && ioctl(fd, UI_SET_EVBIT, EV_REP) < 0)
		goto bad;
	struct uinput_setup us;
	memset(&us, 0, sizeof us);
	us.id.bustype = BUS_VIRTUAL;
	us.id.vendor  = 0xF3E5;
	us.id.product = 0x0001;
	us.id.version = 1;
	snprintf(us.name, sizeof us.name, "%s", name);
	if (ioctl(fd, UI_DEV_SETUP, &us) < 0 || ioctl(fd, UI_DEV_CREATE) < 0)
		goto bad;
	return fd;

bad:
	fprintf(stderr, "uinput-hands: setting up %s: %s\n", name,
			strerror(errno));
	close(fd);
	return -1;
}

static void emit(int fd, const struct input_event *ev, int n)
{
	if (write(fd, ev, (size_t)n * sizeof *ev) !=
		(ssize_t)((size_t)n * sizeof *ev))
		fprintf(stderr, "uinput-hands: write: %s\n", strerror(errno));
}

static void one(int fd, unsigned type, unsigned code, int value)
{
	struct input_event ev[2];
	memset(ev, 0, sizeof ev);
	ev[0].type  = (unsigned short)type;
	ev[0].code  = (unsigned short)code;
	ev[0].value = value;
	ev[1].type  = EV_SYN;
	ev[1].code  = SYN_REPORT;
	emit(fd, ev, 2);
}

int main(void)
{
	int keys[247];
	for (int i = 0; i < 247; i++)
		keys[i] = i + 1;
	const int kb = device("fenestal-drive keyboard", keys, 247, false, true);
	if (kb < 0)
		return 1;
	const int btns[3] = { BTN_LEFT, BTN_RIGHT, BTN_MIDDLE };
	const int mouse   = device("fenestal-drive mouse", btns, 3, true, false);
	if (mouse < 0) {
		ioctl(kb, UI_DEV_DESTROY);
		close(kb);
		return 1;
	}
	nap(SETTLE);
	puts("ready");
	fflush(stdout);

	char line[256];
	while (fgets(line, sizeof line, stdin)) {
		char   what[16] = "";
		double a = 0.0, b = 0.0;
		if (sscanf(line, "%15s", what) != 1)
			continue;
		if (!strcmp(what, "quit"))
			break;
		/* The portal's protocol writes a motion as a decimal, so the
		 * numbers are read as doubles and handed on as whole counts. */
		if (sscanf(line, "%15s %lf %lf", what, &a, &b) < 2) {
			puts("err usage");
			fflush(stdout);
			continue;
		}
		const int ai = (int)a, bi = (int)b;
		if (!strcmp(what, "key")) {
			one(kb, EV_KEY, (unsigned)ai, bi);
		} else if (!strcmp(what, "btn") || !strcmp(what, "button")) {
			one(mouse, EV_KEY, (unsigned)ai, bi);
		} else if (!strcmp(what, "rel") || !strcmp(what, "move")) {
			if (ai)
				one(mouse, EV_REL, REL_X, ai);
			if (bi)
				one(mouse, EV_REL, REL_Y, bi);
		} else if (!strcmp(what, "wheel")) {
			one(mouse, EV_REL, REL_WHEEL, ai);
		} else if (!strcmp(what, "scroll")) {
			/* The portal's spelling: an axis, 0 vertical and 1
			 * horizontal, then the detents. */
			one(mouse, EV_REL, ai ? REL_HWHEEL : REL_WHEEL, bi);
		} else {
			printf("err unknown %s\n", what);
			fflush(stdout);
			continue;
		}
		puts("ok");
		fflush(stdout);
	}
	ioctl(mouse, UI_DEV_DESTROY);
	ioctl(kb, UI_DEV_DESTROY);
	close(mouse);
	close(kb);
	return 0;
}
