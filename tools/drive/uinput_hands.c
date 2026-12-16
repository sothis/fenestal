/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A keyboard and a mouse that are not there, on a bare machine, run there
 * as root by the stress round. Two uinput devices, which the kernel then
 * offers like any others -- weston reads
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
 *     touch SLOT X Y    a finger down in SLOT (0 to 9), or moved there
 *     lift SLOT         that finger up
 *     palm SLOT         that finger made a palm, still down
 *
 * The devices go when stdin closes. A new device is not found at once --
 * udev sets its group, inotify tells the KMS backend and libinput adds it
 * in weston -- so the first command waits a second after creation.
 *
 * The touchscreen is a third device, made at the first touch command and
 * waited for then: a round that touches nothing has no touchscreen for each
 * server to map onto an output. It is a direct multi-touch device, the
 * kernel's protocol B, as a laptop's panel is: each command one report,
 * with the single-touch axes and BTN_TOUCH following the oldest finger, as
 * the kernel's own drivers report them (input_mt_report_pointer_emulation),
 * for a reader of those alone -- the KMS backend. X and Y are fractions of
 * what the reader maps the device onto, 0 to 1 from the top left: which
 * output, or the whole layout, is the reader's own decision, and a round
 * places a finger by what the window reports back, as it aims the pointer.
 * A palm is libinput's cancel on a touchscreen (MT_TOOL_PALM), so it is how
 * a round reaches wl_touch.cancel, and the KMS backend reads the tool type
 * and cancels the contact as libinput does.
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
#include <stdint.h>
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

/* ---- the touchscreen ----------------------------------------------------- */

#define TOUCH_SLOTS 10
/* The axes run 0 to TOUCH_MAX; at TOUCH_RES units a millimetre that is a
 * panel 33 cm wide, a laptop's, so a reader that sizes a finger by the
 * resolution sees one of a plausible size. */
#define TOUCH_MAX 32767
#define TOUCH_RES 100

typedef struct {
	int fd; /* -1 until the first touch command */
	/* Each slot's tracking id, -1 where no finger is down; ids counted up as
	 * a kernel driver counts them, so a lifted finger's comes back only
	 * after 65536 more. */
	int id[TOUCH_SLOTS];
	int x[TOUCH_SLOTS], y[TOUCH_SLOTS];
	/* When each finger went down, for which is the oldest. */
	unsigned long since[TOUCH_SLOTS];
	unsigned long downs;
	int next_id;
	/* The slot the device last selected, and the finger the single-touch
	 * axes last followed: -1 for none. */
	int slot, followed;
} Touch;

/* One report in the making: what the command changed, then SYN_REPORT. */
typedef struct {
	struct input_event ev[16];
	int n;
} Report;

static void put(Report *r, unsigned type, unsigned code, int value)
{
	/* Nine at most, a new finger's with the single-touch half. */
	if (r->n >= (int)(sizeof r->ev / sizeof r->ev[0]))
		return;
	struct input_event *e = &r->ev[r->n++];
	memset(e, 0, sizeof *e);
	e->type  = (unsigned short)type;
	e->code  = (unsigned short)code;
	e->value = value;
}

static bool abs_axis(int fd, unsigned code, int max, int res)
{
	struct uinput_abs_setup as;
	memset(&as, 0, sizeof as);
	as.code               = (uint16_t)code;
	as.absinfo.maximum    = max;
	as.absinfo.resolution = res;
	return ioctl(fd, UI_SET_ABSBIT, code) >= 0 &&
		   ioctl(fd, UI_ABS_SETUP, &as) >= 0;
}

static int touchscreen(void)
{
	const char *name = "fenestal-drive touchscreen";
	const int fd     = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
	if (fd < 0) {
		fprintf(stderr, "uinput-hands: /dev/uinput: %s\n", strerror(errno));
		return -1;
	}
	/* INPUT_PROP_DIRECT is what makes it a screen and not a touchpad, to
	 * libinput and to the KMS backend's kind_of() alike. */
	if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0 ||
		ioctl(fd, UI_SET_KEYBIT, BTN_TOUCH) < 0 ||
		ioctl(fd, UI_SET_EVBIT, EV_ABS) < 0 ||
		ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_DIRECT) < 0 ||
		!abs_axis(fd, ABS_X, TOUCH_MAX, TOUCH_RES) ||
		!abs_axis(fd, ABS_Y, TOUCH_MAX, TOUCH_RES) ||
		!abs_axis(fd, ABS_MT_SLOT, TOUCH_SLOTS - 1, 0) ||
		!abs_axis(fd, ABS_MT_TRACKING_ID, 65535, 0) ||
		!abs_axis(fd, ABS_MT_POSITION_X, TOUCH_MAX, TOUCH_RES) ||
		!abs_axis(fd, ABS_MT_POSITION_Y, TOUCH_MAX, TOUCH_RES) ||
		!abs_axis(fd, ABS_MT_TOOL_TYPE, MT_TOOL_MAX, 0))
		goto bad;
	struct uinput_setup us;
	memset(&us, 0, sizeof us);
	us.id.bustype = BUS_VIRTUAL;
	us.id.vendor  = 0xF3E5;
	us.id.product = 0x0002;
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

/* The finger down longest, or -1 where none is: the one the single-touch
 * axes follow. */
static int oldest(const Touch *t)
{
	int best = -1;
	for (int s = 0; s < TOUCH_SLOTS; s++)
		if (t->id[s] >= 0 && (best < 0 || t->since[s] < t->since[best]))
			best = s;
	return best;
}

static void select_slot(Touch *t, Report *r, int s)
{
	if (t->slot != s)
		put(r, EV_ABS, ABS_MT_SLOT, s);
	t->slot = s;
}

/* The single-touch half of the report, after the multi-touch half: BTN_TOUCH
 * as the first finger goes down and the last comes up, and X and Y wherever
 * the oldest finger is -- the kernel drops a value that did not change. */
static void follow(Touch *t, Report *r)
{
	const int o = oldest(t);
	if (o >= 0) {
		put(r, EV_ABS, ABS_X, t->x[o]);
		put(r, EV_ABS, ABS_Y, t->y[o]);
	}
	if ((o >= 0) != (t->followed >= 0))
		put(r, EV_KEY, BTN_TOUCH, o >= 0);
	t->followed = o;
}

static int axis_of(double f)
{
	if (!(f > 0.0))
		return 0; /* NaN too */
	if (f >= 1.0)
		return TOUCH_MAX;
	return (int)(f * TOUCH_MAX + 0.5);
}

/* A touch command, answered with NULL once written or with the reason it
 * was not. */
static const char *touch_command(Touch *t, const char *line)
{
	char what[16] = "";
	int s         = -1;
	double fx = 0.0, fy = 0.0;
	const int got = sscanf(line, "%15s %d %lf %lf", what, &s, &fx, &fy);
	const bool to = !strcmp(what, "touch");
	if (got < (to ? 4 : 2))
		return "usage";
	if (s < 0 || s >= TOUCH_SLOTS)
		return "slot";
	if (!to && t->id[s] < 0)
		return "no finger in that slot";
	if (t->fd < 0) {
		t->fd = touchscreen();
		if (t->fd < 0)
			return "no touchscreen";
		nap(SETTLE);
	}

	Report r = { .n = 0 };
	select_slot(t, &r, s);
	if (to) {
		if (t->id[s] < 0) {
			t->id[s]    = t->next_id;
			t->next_id  = (t->next_id + 1) % 65536;
			t->since[s] = ++t->downs;
			put(&r, EV_ABS, ABS_MT_TRACKING_ID, t->id[s]);
			/* The slot keeps the last finger's tool: a palm's would
			 * otherwise come back with the next finger. */
			put(&r, EV_ABS, ABS_MT_TOOL_TYPE, MT_TOOL_FINGER);
		}
		t->x[s] = axis_of(fx);
		t->y[s] = axis_of(fy);
		put(&r, EV_ABS, ABS_MT_POSITION_X, t->x[s]);
		put(&r, EV_ABS, ABS_MT_POSITION_Y, t->y[s]);
	} else if (!strcmp(what, "lift")) {
		t->id[s] = -1;
		put(&r, EV_ABS, ABS_MT_TRACKING_ID, -1);
	} else {
		put(&r, EV_ABS, ABS_MT_TOOL_TYPE, MT_TOOL_PALM);
	}
	follow(t, &r);
	put(&r, EV_SYN, SYN_REPORT, 0);
	emit(t->fd, r.ev, r.n);
	return NULL;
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

	Touch touch = { .fd = -1, .slot = -1, .followed = -1 };
	for (int s = 0; s < TOUCH_SLOTS; s++)
		touch.id[s] = -1;

	char line[256];
	while (fgets(line, sizeof line, stdin)) {
		char   what[16] = "";
		double a = 0.0, b = 0.0;
		if (sscanf(line, "%15s", what) != 1)
			continue;
		if (!strcmp(what, "quit"))
			break;
		if (!strcmp(what, "touch") || !strcmp(what, "lift") ||
			!strcmp(what, "palm")) {
			const char *err = touch_command(&touch, line);
			if (err)
				printf("err %s\n", err);
			else
				puts("ok");
			fflush(stdout);
			continue;
		}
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
	/* A finger still down goes with its device: libinput cancels it, and
	 * the KMS backend releases what a removed device held. */
	if (touch.fd >= 0) {
		ioctl(touch.fd, UI_DEV_DESTROY);
		close(touch.fd);
	}
	ioctl(mouse, UI_DEV_DESTROY);
	ioctl(kb, UI_DEV_DESTROY);
	close(mouse);
	close(kb);
	return 0;
}
