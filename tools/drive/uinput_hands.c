/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A keyboard, a mouse, a touchscreen and a gamepad that are not there, on a
 * bare machine, run there as root by the stress round. uinput devices, which
 * the kernel then offers like any others -- weston reads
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
 *     pad 1|0           the gamepad made, or removed with what it held
 *     padbtn CODE 0|1   a gamepad button, BTN_SOUTH 304 and on
 *     padaxis CODE V    a gamepad axis to V: a stick or the hat -1 to 1,
 *                       a trigger 0 to 1
 *     rumble            `ok PLAYS STOPS STRONG WEAK MS`: what the program
 *                       asked the gamepad to play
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
 *
 * The gamepad is a fourth, made at the first pad command as the
 * touchscreen is: the layout an Xbox 360 pad has under xpad, the kernel's
 * gamepad codes (Documentation/input/gamepad.rst), its triggers axes and
 * its d-pad a hat, which is what the library maps (src/pad/evdev.c); no
 * letter key, no BTN_LEFT, no BTN_TOUCH, so no window server and no KMS
 * backend takes it for a keyboard or a pointer. A value is the one the
 * library reports for the axis, so each range is the axis's maximum
 * mirrored: the sticks -32767 to 32767, which xpad starts at -32768, so
 * that 0 is a stick at rest exactly. It has FF_RUMBLE where the system's
 * uinput takes it, and then this process is the driver: the program's
 * upload is a request on the device's descriptor that blocks it until
 * answered (30 s on Linux), so the loop polls that descriptor beside stdin
 * rather than read stdin alone. What was played is kept for `rumble` to
 * say rather than printed as it comes: an unasked line would be read as
 * the answer to the next command.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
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

static bool abs_axis(int fd, unsigned code, int min, int max, int res)
{
	struct uinput_abs_setup as;
	memset(&as, 0, sizeof as);
	as.code               = (uint16_t)code;
	as.absinfo.minimum    = min;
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
		!abs_axis(fd, ABS_X, 0, TOUCH_MAX, TOUCH_RES) ||
		!abs_axis(fd, ABS_Y, 0, TOUCH_MAX, TOUCH_RES) ||
		!abs_axis(fd, ABS_MT_SLOT, 0, TOUCH_SLOTS - 1, 0) ||
		!abs_axis(fd, ABS_MT_TRACKING_ID, 0, 65535, 0) ||
		!abs_axis(fd, ABS_MT_POSITION_X, 0, TOUCH_MAX, TOUCH_RES) ||
		!abs_axis(fd, ABS_MT_POSITION_Y, 0, TOUCH_MAX, TOUCH_RES) ||
		!abs_axis(fd, ABS_MT_TOOL_TYPE, 0, MT_TOOL_MAX, 0))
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

/* ---- the gamepad --------------------------------------------------------- */

#define PAD_EFFECTS 16

static const int PAD_BUTTONS[] = {
	BTN_SOUTH, BTN_EAST,   BTN_NORTH, BTN_WEST,   BTN_TL,     BTN_TR,
	BTN_SELECT, BTN_START, BTN_MODE,  BTN_THUMBL, BTN_THUMBR,
};

/* Each range the axis's maximum mirrored, or from 0 for a trigger: the
 * library's value times the maximum is then the device's. */
static const struct {
	int code, min, max;
} PAD_AXES[] = {
	{ ABS_X, -32767, 32767 },  { ABS_Y, -32767, 32767 },
	{ ABS_RX, -32767, 32767 }, { ABS_RY, -32767, 32767 },
	{ ABS_Z, 0, 255 },         { ABS_RZ, 0, 255 },
	{ ABS_HAT0X, -1, 1 },      { ABS_HAT0Y, -1, 1 },
};

typedef struct {
	int fd; /* -1 until the first pad command */
	bool ff;
	/* The effects the program uploaded, by the id the kernel gave each. */
	struct {
		bool set;
		unsigned strong, weak, ms;
	} fx[PAD_EFFECTS];
	/* Plays and stops asked for so far, and the last effect played. */
	unsigned long plays, stops;
	unsigned strong, weak, ms;
} Pad;

static int gamepad(bool *ff)
{
	const char *name = "fenestal-drive gamepad";
	/* Read as well: the rumble requests come in on it. */
	const int fd = open("/dev/uinput", O_RDWR | O_NONBLOCK);
	*ff          = false;
	if (fd < 0) {
		fprintf(stderr, "uinput-hands: /dev/uinput: %s\n", strerror(errno));
		return -1;
	}
	if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0 ||
		ioctl(fd, UI_SET_EVBIT, EV_ABS) < 0)
		goto bad;
	for (size_t i = 0; i < sizeof PAD_BUTTONS / sizeof PAD_BUTTONS[0]; i++)
		if (ioctl(fd, UI_SET_KEYBIT, PAD_BUTTONS[i]) < 0)
			goto bad;
	for (size_t i = 0; i < sizeof PAD_AXES / sizeof PAD_AXES[0]; i++)
		if (!abs_axis(fd, (unsigned)PAD_AXES[i].code, PAD_AXES[i].min,
					  PAD_AXES[i].max, 0))
			goto bad;
	/* Rumble is the pad's extra: a uinput that refuses it makes a pad
	 * without, and `rumble` says so. Linux refuses a device with EV_FF and
	 * no effect slots, so the slots follow the bit. */
	const bool evff = ioctl(fd, UI_SET_EVBIT, EV_FF) >= 0;
	*ff             = evff && ioctl(fd, UI_SET_FFBIT, FF_RUMBLE) >= 0;
	if (!*ff)
		fprintf(stderr, "uinput-hands: the gamepad has no rumble: %s\n",
				strerror(errno));
	struct uinput_setup us;
	memset(&us, 0, sizeof us);
	us.id.bustype     = BUS_VIRTUAL;
	us.id.vendor      = 0xF3E5;
	us.id.product     = 0x0003;
	us.id.version     = 1;
	us.ff_effects_max = evff ? PAD_EFFECTS : 0;
	snprintf(us.name, sizeof us.name, "%s", name);
	if (ioctl(fd, UI_DEV_SETUP, &us) < 0 || ioctl(fd, UI_DEV_CREATE) < 0)
		goto bad;
	return fd;

bad:
	fprintf(stderr, "uinput-hands: setting up %s: %s\n", name,
			strerror(errno));
	close(fd);
	*ff = false;
	return -1;
}

static void pad_remove(Pad *p)
{
	if (p->fd >= 0) {
		ioctl(p->fd, UI_DEV_DESTROY);
		close(p->fd);
	}
	memset(p, 0, sizeof *p);
	p->fd = -1;
}

/* Answer what the program asked of the gamepad: an upload or an erase,
 * each a request the program's ioctl waits on, and a play or a stop, which
 * is only kept. */
static void pad_requests(Pad *p)
{
	struct input_event ev[16];
	for (;;) {
		const ssize_t n = p->fd < 0 ? -1 : read(p->fd, ev, sizeof ev);
		if (n <= 0)
			return;
		for (size_t i = 0; i < (size_t)n / sizeof ev[0]; i++) {
			const struct input_event *x = &ev[i];
			if (x->type == EV_UINPUT && x->code == UI_FF_UPLOAD) {
				struct uinput_ff_upload up;
				memset(&up, 0, sizeof up);
				up.request_id = (uint32_t)x->value;
				if (ioctl(p->fd, UI_BEGIN_FF_UPLOAD, &up) < 0)
					continue;
				const int id = up.effect.id;
				if (up.effect.type == FF_RUMBLE && id >= 0 &&
					id < PAD_EFFECTS) {
					p->fx[id].set    = true;
					p->fx[id].strong = up.effect.u.rumble.strong_magnitude;
					p->fx[id].weak   = up.effect.u.rumble.weak_magnitude;
					p->fx[id].ms     = up.effect.replay.length;
					up.retval        = 0;
				} else {
					up.retval = -EINVAL;
				}
				ioctl(p->fd, UI_END_FF_UPLOAD, &up);
			} else if (x->type == EV_UINPUT && x->code == UI_FF_ERASE) {
				struct uinput_ff_erase er;
				memset(&er, 0, sizeof er);
				er.request_id = (uint32_t)x->value;
				if (ioctl(p->fd, UI_BEGIN_FF_ERASE, &er) < 0)
					continue;
				if (er.effect_id < PAD_EFFECTS) /* unsigned on both */
					p->fx[er.effect_id].set = false;
				er.retval = 0;
				ioctl(p->fd, UI_END_FF_ERASE, &er);
			} else if (x->type == EV_FF && x->code < PAD_EFFECTS) {
				/* FF_GAIN and FF_AUTOCENTER are codes past the
				 * effects', and left alone. */
				if (x->value > 0 && p->fx[x->code].set) {
					p->plays++;
					p->strong = p->fx[x->code].strong;
					p->weak   = p->fx[x->code].weak;
					p->ms     = p->fx[x->code].ms;
				} else if (x->value == 0) {
					p->stops++;
				}
			}
		}
	}
}

/* The library's value for an axis as the device's: NaN is the stick at
 * rest, and anything past the ends is the end. */
static int pad_value(int min, int max, double v)
{
	const double lo = min < 0 ? -1.0 : 0.0;
	if (v != v)
		v = 0.0;
	v = v < lo ? lo : v > 1.0 ? 1.0 : v;
	const double x = v * max;
	return (int)(x < 0.0 ? x - 0.5 : x + 0.5);
}

/* A pad command, answered with NULL and `out` once done or with the reason
 * it was not. */
static const char *pad_command(Pad *p, const char *line, char *out, size_t n)
{
	char what[16] = "";
	double a = 0.0, b = 0.0;
	const int got = sscanf(line, "%15s %lf %lf", what, &a, &b);
	snprintf(out, n, "ok");
	if (!strcmp(what, "rumble")) {
		if (p->fd < 0)
			return "no gamepad";
		if (!p->ff)
			return "no rumble";
		pad_requests(p); /* a stop already written is counted */
		snprintf(out, n, "ok %lu %lu %u %u %u", p->plays, p->stops,
				 p->strong, p->weak, p->ms);
		return NULL;
	}
	const bool make = !strcmp(what, "pad");
	if (got < (make ? 2 : 3))
		return "usage";
	if (make && (int)a == 0) {
		pad_remove(p);
		return NULL;
	}
	if (p->fd < 0) {
		p->fd = gamepad(&p->ff);
		if (p->fd < 0)
			return "no gamepad";
		nap(SETTLE);
	}
	if (make)
		return NULL;
	const int code = (int)a;
	if (!strcmp(what, "padbtn")) {
		for (size_t i = 0; i < sizeof PAD_BUTTONS / sizeof PAD_BUTTONS[0]; i++)
			if (PAD_BUTTONS[i] == code) {
				one(p->fd, EV_KEY, (unsigned)code, b != 0.0);
				return NULL;
			}
		return "not a button the gamepad has";
	}
	for (size_t i = 0; i < sizeof PAD_AXES / sizeof PAD_AXES[0]; i++)
		if (PAD_AXES[i].code == code) {
			one(p->fd, EV_ABS, (unsigned)code,
				pad_value(PAD_AXES[i].min, PAD_AXES[i].max, b));
			return NULL;
		}
	return "not an axis the gamepad has";
}

/* ---- the commands -------------------------------------------------------- */

typedef struct {
	int kb, mouse;
	Touch touch;
	Pad pad;
} Devices;

static void say(const char *line)
{
	puts(line);
	fflush(stdout);
}

/* One command line, answered; false for `quit`. */
static bool run(Devices *d, const char *line)
{
	char   what[16] = "";
	double a = 0.0, b = 0.0;
	if (sscanf(line, "%15s", what) != 1)
		return true;
	if (!strcmp(what, "quit"))
		return false;
	if (!strcmp(what, "touch") || !strcmp(what, "lift") ||
		!strcmp(what, "palm")) {
		const char *err = touch_command(&d->touch, line);
		if (err)
			printf("err %s\n", err);
		else
			puts("ok");
		fflush(stdout);
		return true;
	}
	if (!strcmp(what, "pad") || !strcmp(what, "padbtn") ||
		!strcmp(what, "padaxis") || !strcmp(what, "rumble")) {
		char out[96];
		const char *err = pad_command(&d->pad, line, out, sizeof out);
		if (err)
			printf("err %s\n", err);
		else
			puts(out);
		fflush(stdout);
		return true;
	}
	/* The portal's protocol writes a motion as a decimal, so the
	 * numbers are read as doubles and handed on as whole counts. */
	if (sscanf(line, "%15s %lf %lf", what, &a, &b) < 2) {
		say("err usage");
		return true;
	}
	const int ai = (int)a, bi = (int)b;
	if (!strcmp(what, "key")) {
		one(d->kb, EV_KEY, (unsigned)ai, bi);
	} else if (!strcmp(what, "btn") || !strcmp(what, "button")) {
		one(d->mouse, EV_KEY, (unsigned)ai, bi);
	} else if (!strcmp(what, "rel") || !strcmp(what, "move")) {
		if (ai)
			one(d->mouse, EV_REL, REL_X, ai);
		if (bi)
			one(d->mouse, EV_REL, REL_Y, bi);
	} else if (!strcmp(what, "wheel")) {
		one(d->mouse, EV_REL, REL_WHEEL, ai);
	} else if (!strcmp(what, "scroll")) {
		/* The portal's spelling: an axis, 0 vertical and 1
		 * horizontal, then the detents. */
		one(d->mouse, EV_REL, ai ? REL_HWHEEL : REL_WHEEL, bi);
	} else {
		printf("err unknown %s\n", what);
		fflush(stdout);
		return true;
	}
	say("ok");
	return true;
}

int main(void)
{
	int keys[247];
	for (int i = 0; i < 247; i++)
		keys[i] = i + 1;
	Devices d;
	memset(&d, 0, sizeof d);
	d.kb = device("fenestal-drive keyboard", keys, 247, false, true);
	if (d.kb < 0)
		return 1;
	const int btns[3] = { BTN_LEFT, BTN_RIGHT, BTN_MIDDLE };
	d.mouse = device("fenestal-drive mouse", btns, 3, true, false);
	if (d.mouse < 0) {
		ioctl(d.kb, UI_DEV_DESTROY);
		close(d.kb);
		return 1;
	}
	nap(SETTLE);
	say("ready");

	d.touch.fd       = -1;
	d.touch.slot     = -1;
	d.touch.followed = -1;
	for (int s = 0; s < TOUCH_SLOTS; s++)
		d.touch.id[s] = -1;
	d.pad.fd = -1;

	/* stdin read by hand, not by stdio: a line stdio had buffered would
	 * wait behind a poll() that sees nothing more to read. */
	char   buf[1024];
	size_t have = 0;
	bool   on   = true;
	while (on) {
		struct pollfd pf[2] = {
			{ .fd = 0, .events = POLLIN },
			{ .fd = d.pad.fd, .events = POLLIN }, /* -1 is passed over */
		};
		if (poll(pf, 2, -1) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (pf[1].revents & POLLIN)
			pad_requests(&d.pad);
		if (!pf[0].revents)
			continue;
		const ssize_t n = read(0, buf + have, sizeof buf - 1 - have);
		if (n < 0 && (errno == EINTR || errno == EAGAIN))
			continue;
		if (n <= 0) {
			/* The last line, where it had no newline. */
			buf[have] = '\0';
			if (have)
				(void)run(&d, buf);
			break;
		}
		have += (size_t)n;
		char *s = buf, *nl;
		while (on && (nl = memchr(s, '\n', (size_t)(buf + have - s)))) {
			*nl = '\0';
			on  = run(&d, s);
			s   = nl + 1;
		}
		have -= (size_t)(s - buf);
		memmove(buf, s, have);
		if (have == sizeof buf - 1) {
			/* Longer than any command: dropped whole. */
			have = 0;
			say("err usage");
		}
	}
	/* A finger still down goes with its device: libinput cancels it, and
	 * the KMS backend releases what a removed device held. A button held
	 * on the pad likewise: the library detaches the pad. */
	pad_remove(&d.pad);
	if (d.touch.fd >= 0) {
		ioctl(d.touch.fd, UI_DEV_DESTROY);
		close(d.touch.fd);
	}
	ioctl(d.mouse, UI_DEV_DESTROY);
	ioctl(d.kb, UI_DEV_DESTROY);
	close(d.mouse);
	close(d.kb);
	return 0;
}
