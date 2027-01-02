/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The pads on Linux and FreeBSD: every /dev/input/event* node that is a
 * joystick, read on a thread of this file's with poll(). No libudev, as KMS
 * has none: the nodes are scanned and asked by ioctl, and new ones are heard
 * of by inotify on Linux and by a rescan every two seconds on FreeBSD, which
 * has no inotify and whose devd socket is KMS's to read.
 *
 * A pad whose driver reports the kernel's gamepad layout -- BTN_SOUTH and a
 * stick or a hat (Documentation/input/gamepad.rst), which xpad,
 * hid-playstation, hid-sony and hid-nintendo all do, and FreeBSD's xb360gp
 * and ps4dshock -- is mapped by the codes alone, but for the two on the left
 * and at the top: that layout names them by place, as the drivers of Sony's
 * and Nintendo's pads and FreeBSD's all report them, and Linux's others go
 * by the letters BTN_X and BTN_Y, which are its north and west and an Xbox
 * pad's west and north (Dev::lettered). Anything else is a joystick: its
 * buttons from BTN_JOYSTICK up and then BTN_MISC up, its axes in code order,
 * as SDL numbers them.
 *
 * Permission is the system's: logind gives the seat's user its joysticks
 * (udev's uaccess), the KMS account is in group `input`, and a node the user
 * cannot open is passed over. The node is opened for writing
 * where it can be, which is what rumble wants, and for reading where not.
 */

#include "core/app.h"

#include "backend/evdev_input.h"
#include "pad/pad.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/inotify.h>
#endif

const char PAD_SYS_NAME[] = "evdev";

#define EVDEV_DIR    "/dev/input"
#define EVDEV_DEVS   FNL_PAD_MAX
/* FreeBSD's rescan, and Linux's where inotify would not start. */
#define RESCAN_MS    2000
#define LONG_BITS    (sizeof(unsigned long) * 8)
#define NLONGS(n)    (((n) + LONG_BITS - 1) / LONG_BITS)
#define NO_INDEX     0xff

static bool bit_set(const unsigned long *bits, unsigned n)
{
	return (bits[n / LONG_BITS] >> (n % LONG_BITS)) & 1ul;
}

typedef struct {
	int fd; /* -1 for a free entry */
	int slot;
	char node[32];
	bool mapped;
	/* BTN_X and BTN_Y are its letters' and not the layout's places. */
	bool lettered;
	/* Rumble: the node was opened for writing and has FF_RUMBLE, and no
	 * upload to it has failed; the effect uploaded, -1 before the first; and
	 * the latest asked for, which rumble_thread() has yet to make. */
	bool ff;
	int ff_id;
	bool owed;
	float low, high;
	uint32_t ms;
	/* Which device this entry is, where another may have taken it. */
	uint32_t serial;
	/* The triggers are axes (ABS_Z, ABS_RZ) rather than buttons alone. */
	bool trigger_axes;
	/* Each key code's raw index and each axis's, NO_INDEX for none. */
	uint8_t raw_key[KEY_CNT];
	uint8_t raw_abs[ABS_CNT];
	int min[ABS_CNT], max[ABS_CNT];
	/* A SYN_DROPPED is owed its resync at the next SYN_REPORT. */
	bool dropped;
} Dev;

/* A device by its USB ids, as SDL's lists name one. */
typedef struct {
	uint16_t vendor, product;
} PadId;

#define PAD_IDS_MAX 64

typedef struct {
	Pads *p;
	FnlThread thread;
	bool started;
	/* SDL_GAMECONTROLLER_IGNORE_DEVICES, or with `except` the
	 * _EXCEPT list: read once at the open (pad_ids_read()). */
	PadId ids[PAD_IDS_MAX];
	int ids_n;
	bool except;
	int stop[2];
	int notify;
	/* A pad found while every slot was taken: looked for again when one
	 * goes, which nothing in /dev/input would otherwise say. */
	bool refused;
	/* The devices' descriptors and their rumble, which the caller's thread
	 * asks for and rumble_thread() makes: the reader takes it to add and to
	 * drop one. Nothing that waits for a device is called under it. */
	FnlMutex lock;
	Dev dev[EVDEV_DEVS];
	uint32_t made; /* Dev::serial's */
	/* Started at the first rumble, `lock`'s. */
	FnlThread rumbler;
	FnlCond rumble_cond;
	bool rumbling, rumble_stop;
} Evdev;

/* ---- the mapping --------------------------------------------------------- */

static int mapped_button(int code)
{
	switch (code) {
	case BTN_SOUTH: return FNL_PAD_SOUTH;
	case BTN_EAST: return FNL_PAD_EAST;
	case BTN_NORTH: return FNL_PAD_NORTH;
	case BTN_WEST: return FNL_PAD_WEST;
	case BTN_TL: return FNL_PAD_LEFT_SHOULDER;
	case BTN_TR: return FNL_PAD_RIGHT_SHOULDER;
	case BTN_SELECT: return FNL_PAD_BACK;
	case BTN_START: return FNL_PAD_START;
	case BTN_MODE: return FNL_PAD_GUIDE;
	case BTN_THUMBL: return FNL_PAD_LEFT_STICK;
	case BTN_THUMBR: return FNL_PAD_RIGHT_STICK;
	case BTN_DPAD_UP: return FNL_PAD_DPAD_UP;
	case BTN_DPAD_DOWN: return FNL_PAD_DPAD_DOWN;
	case BTN_DPAD_LEFT: return FNL_PAD_DPAD_LEFT;
	case BTN_DPAD_RIGHT: return FNL_PAD_DPAD_RIGHT;
	case BTN_TL2: return FNL_PAD_LEFT_TRIGGER;
	case BTN_TR2: return FNL_PAD_RIGHT_TRIGGER;
	default: return -1;
	}
}

static int mapped_axis(int code)
{
	switch (code) {
	case ABS_X: return FNL_PAD_LEFT_X;
	case ABS_Y: return FNL_PAD_LEFT_Y;
	case ABS_RX: return FNL_PAD_RIGHT_X;
	case ABS_RY: return FNL_PAD_RIGHT_Y;
	case ABS_Z: return FNL_PAD_LEFT_TRIGGER_AXIS;
	case ABS_RZ: return FNL_PAD_RIGHT_TRIGGER_AXIS;
	default: return -1;
	}
}

/* A hat by its range as well as its code: hid-steam reports a trackpad's
 * place on the hats' codes, whose d-pad is keys, and a thumb at rest there
 * would hold a direction. */
static bool is_hat(const Dev *d, int code)
{
	return code >= ABS_HAT0X && code <= ABS_HAT3Y && d->min[code] >= -1 &&
		   d->max[code] <= 1;
}

/* -1 to 1 across the axis's range; a hat is its value. In double before
 * the subtraction: a device may report a range as wide as int's, whose
 * width int does not hold. */
static float scaled(const Dev *d, int code, int v)
{
	if (is_hat(d, code))
		return v < 0 ? -1.0f : v > 0 ? 1.0f : 0.0f;
	if (d->max[code] <= d->min[code])
		return 0.0f;
	const double lo = d->min[code], hi = d->max[code];
	return (float)(((double)v - lo) / (hi - lo) * 2.0 - 1.0);
}

/* ---- one event ----------------------------------------------------------- */

static void on_key(Evdev *e, Dev *d, int code, bool down, double age)
{
	if (code < 0 || code >= KEY_CNT)
		return;
	const int raw = d->raw_key[code] == NO_INDEX ? -1 : d->raw_key[code];
	if (raw < 0)
		return;
	int m = d->mapped ? mapped_button(code) : -1;
	if (d->lettered && m == FNL_PAD_NORTH)
		m = FNL_PAD_WEST;
	else if (d->lettered && m == FNL_PAD_WEST)
		m = FNL_PAD_NORTH;
	/* A mapped trigger that is an axis as well is the axis's button: two
	 * sources for one edge would each undo the other's. Its raw bit is
	 * still the device's. */
	if (d->trigger_axes && (code == BTN_TL2 || code == BTN_TR2)) {
		pad_button(e->p, d->slot, PAD_RAW_ONLY, raw, down, age);
		return;
	}
	pad_button(e->p, d->slot, m, raw, down, age);
	if (m == FNL_PAD_LEFT_TRIGGER || m == FNL_PAD_RIGHT_TRIGGER)
		pad_axis(e->p, d->slot,
				 m == FNL_PAD_LEFT_TRIGGER ? FNL_PAD_LEFT_TRIGGER_AXIS
										   : FNL_PAD_RIGHT_TRIGGER_AXIS,
				 down ? 1.0f : 0.0f, -1, 0.0f, age);
}

static void on_abs(Evdev *e, Dev *d, int code, int v, double age)
{
	if (code < 0 || code >= ABS_CNT)
		return;
	const int raw   = d->raw_abs[code] == NO_INDEX ? -1 : d->raw_abs[code];
	const float rv  = scaled(d, code, v);
	if (d->mapped && (code == ABS_HAT0X || code == ABS_HAT0Y) &&
		is_hat(d, code)) {
		/* The d-pad, where the driver reports it as a hat (xpad). */
		const int neg = code == ABS_HAT0X ? FNL_PAD_DPAD_LEFT
										  : FNL_PAD_DPAD_UP;
		const int pos = code == ABS_HAT0X ? FNL_PAD_DPAD_RIGHT
										  : FNL_PAD_DPAD_DOWN;
		pad_button(e->p, d->slot, neg, -1, rv < 0.0f, age);
		pad_button(e->p, d->slot, pos, -1, rv > 0.0f, age);
		pad_axis(e->p, d->slot, -1, 0.0f, raw, rv, age);
		return;
	}
	const int m = d->mapped ? mapped_axis(code) : -1;
	float mv    = rv;
	if (m == FNL_PAD_LEFT_TRIGGER_AXIS || m == FNL_PAD_RIGHT_TRIGGER_AXIS)
		mv = (rv + 1.0f) * 0.5f;
	if (m >= 0 || raw >= 0)
		pad_axis(e->p, d->slot, m, mv, raw, rv, age);
}

/* After a SYN_DROPPED: the keys and the axes read afresh, an edge posted
 * for each that moved -- a release among the dropped events is one the
 * caller would otherwise never see. */
static void resync(Evdev *e, Dev *d)
{
	unsigned long keys[NLONGS(KEY_CNT)];
	memset(keys, 0, sizeof keys);
	if (ioctl(d->fd, EVIOCGKEY(sizeof keys), keys) >= 0)
		for (int c = 0; c < KEY_CNT; c++)
			if (d->raw_key[c] != NO_INDEX)
				on_key(e, d, c, bit_set(keys, (unsigned)c), -1.0);
	for (int c = 0; c < ABS_CNT; c++)
		if (d->raw_abs[c] != NO_INDEX) {
			struct input_absinfo ai;
			if (ioctl(d->fd, EVIOCGABS(c), &ai) >= 0)
				on_abs(e, d, c, ai.value, -1.0);
		}
}

static double age_of(const struct input_event *ev)
{
	const double stamp = (double)ev->input_event_sec +
						 (double)ev->input_event_usec * 1e-6;
	const double age = now_seconds() - stamp;
	return age >= 0.0 && age <= INPUT_AGE_MAX ? age : -1.0;
}

/* Drain one device. False where it has gone. */
static bool dev_read(Evdev *e, Dev *d)
{
	struct input_event ev[64];
	for (;;) {
		const ssize_t n = read(d->fd, ev, sizeof ev);
		if (n < 0)
			return errno == EAGAIN || errno == EINTR;
		if (n == 0)
			return false;
		for (size_t i = 0; i < (size_t)n / sizeof ev[0]; i++) {
			const struct input_event *x = &ev[i];
			if (x->type == EV_SYN) {
				if (x->code == SYN_DROPPED)
					d->dropped = true;
				else if (x->code == SYN_REPORT && d->dropped) {
					/* What is still queued is older than the state
					 * resync() reads, and in it: dropped first, as
					 * libevdev drops it, or a held button would come
					 * back as a release and a press. */
					for (int k = 0;
						 k < 64 && read(d->fd, ev, sizeof ev) > 0; k++)
						;
					d->dropped = false;
					resync(e, d);
					return true;
				}
				continue;
			}
			if (d->dropped)
				continue;
			if (x->type == EV_KEY && x->value != 2) /* 2 is autorepeat */
				on_key(e, d, x->code, x->value != 0, age_of(x));
			else if (x->type == EV_ABS)
				on_abs(e, d, x->code, x->value, age_of(x));
		}
		if ((size_t)n < sizeof ev)
			return true;
	}
}

/* ---- the devices --------------------------------------------------------- */

/* Steam Input opens a pad's HID device itself and offers a virtual Xbox
 * pad in its place, and tells the games it starts which real ones to pass
 * by SDL's two variables: a comma-separated list of hexadecimal
 * `0xVVVV/0xPPPP` pairs, every device but the listed ones passed where
 * the _EXCEPT list is set. Read as SDL reads them, since Steam writes
 * them for SDL; SDL's `@file` form is not read, Steam not using it. A
 * pair that does not parse ends the list. */
static int pad_ids_parse(Evdev *e, const char *s)
{
	e->ids_n = 0;
	while (s && *s && e->ids_n < PAD_IDS_MAX) {
		char *end;
		const unsigned long v = strtoul(s, &end, 16);
		if (end == s || *end != '/')
			break;
		s = end + 1;
		const unsigned long pr = strtoul(s, &end, 16);
		if (end == s || v > 0xffff || pr > 0xffff)
			break;
		e->ids[e->ids_n].vendor  = (uint16_t)v;
		e->ids[e->ids_n].product = (uint16_t)pr;
		e->ids_n++;
		s = end;
		while (*s == ',' || *s == ' ')
			s++;
	}
	return e->ids_n;
}

/* An _EXCEPT list that names no pair -- empty after all, the `@file` form, a
 * slip -- is no list, as SDL takes it, and the ignore list applies: kept, it
 * would pass every pad and leave the program none. */
static void pad_ids_read(Evdev *e)
{
	const char *only = getenv("SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT");
	e->except = only && *only && pad_ids_parse(e, only) > 0;
	if (!e->except)
		(void)pad_ids_parse(e, getenv("SDL_GAMECONTROLLER_IGNORE_DEVICES"));
}

static bool pad_id_passed(const Evdev *e, uint16_t vendor, uint16_t product)
{
	bool listed = false;
	for (int i = 0; i < e->ids_n && !listed; i++)
		listed = e->ids[i].vendor == vendor && e->ids[i].product == product;
	return e->except ? !listed : listed;
}

static Dev *dev_by_node(Evdev *e, const char *node)
{
	for (int i = 0; i < EVDEV_DEVS; i++)
		if (e->dev[i].fd >= 0 && !strcmp(e->dev[i].node, node))
			return &e->dev[i];
	return NULL;
}

static void dev_close(Evdev *e, Dev *d)
{
	const int slot = d->slot;
	fnl_mutex_lock(&e->lock);
	const int fd = d->fd;
	d->fd        = -1;
	d->owed      = false;
	fnl_mutex_unlock(&e->lock);
	pad_detach(e->p, slot);
	/* Last, and not under the lock: the driver stops what is playing before
	 * it lets the device go, and may wait for the device to do it. */
	close(fd);
}

/* Look at one node: a joystick is opened and attached, anything else left
 * alone. */
static void dev_try(Evdev *e, const char *node)
{
	if (strncmp(node, "event", 5) != 0 || dev_by_node(e, node))
		return;
	Dev *d = NULL;
	for (int i = 0; i < EVDEV_DEVS; i++)
		if (e->dev[i].fd < 0) {
			d = &e->dev[i];
			break;
		}
	/* A Dev a slot: every one taken is every slot taken, and the node is
	 * refused as pad_attach() would refuse it, to be tried once one frees. */
	if (!d) {
		e->refused = true;
		return;
	}
	char path[64];
	snprintf(path, sizeof path, EVDEV_DIR "/%s", node);
	bool writable = true;
	int fd        = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		writable = false;
		fd       = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	}
	if (fd < 0)
		return;

	unsigned long ev_bits[NLONGS(EV_CNT)], key_bits[NLONGS(KEY_CNT)],
		abs_bits[NLONGS(ABS_CNT)], ff_bits[NLONGS(FF_CNT)];
	memset(ev_bits, 0, sizeof ev_bits);
	memset(key_bits, 0, sizeof key_bits);
	memset(abs_bits, 0, sizeof abs_bits);
	memset(ff_bits, 0, sizeof ff_bits);
	if (ioctl(fd, EVIOCGBIT(0, sizeof ev_bits), ev_bits) < 0 ||
		!bit_set(ev_bits, EV_KEY) || !bit_set(ev_bits, EV_ABS)) {
		close(fd);
		return;
	}
	ioctl(fd, EVIOCGBIT(EV_KEY, sizeof key_bits), key_bits);
	ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs_bits), abs_bits);
	/* A joystick's or a gamepad's buttons, which a mouse, a touchscreen
	 * and a tablet have none of; and a stick or a hat, a right stick alone
	 * being the right Joy-Con's. A pad's motion sensors are a node of their
	 * own with no buttons, and are passed. */
	bool buttons = false;
	for (unsigned c = BTN_JOYSTICK; c < BTN_DIGI; c++)
		if (bit_set(key_bits, c))
			buttons = true;
	const bool stick = bit_set(abs_bits, ABS_X) || bit_set(abs_bits, ABS_RX) ||
					   bit_set(abs_bits, ABS_HAT0X);
	/* A tablet's pad -- a Wacom's ExpressKeys past ten are BTN_A and on,
	 * beside an ABS_X -- carries BTN_STYLUS for old readers, and a pen,
	 * a touchscreen or a touchpad their tools: none is a pad. */
	const bool tablet = bit_set(key_bits, BTN_STYLUS) ||
						bit_set(key_bits, BTN_TOOL_PEN) ||
						bit_set(key_bits, BTN_TOOL_FINGER) ||
						bit_set(key_bits, BTN_TOUCH);
	/* A node with a keyboard's letters is a keyboard first, as KMS's
	 * kind_of() reads one -- the two rules must agree: KMS grabs such a
	 * node (EVIOCGRAB), which would leave a pad here that never moves, and
	 * a window server types with it. A pad with a few keys of its own (an
	 * arcade stick's, xpad's KEY_RECORD) is a pad, its keys raw buttons. */
	const bool letters = bit_set(key_bits, KEY_A) &&
						 bit_set(key_bits, KEY_Z) &&
						 bit_set(key_bits, KEY_SPACE);
	struct input_id id;
	memset(&id, 0, sizeof id);
	ioctl(fd, EVIOCGID, &id);
	if (!buttons || !stick || tablet || letters ||
		pad_id_passed(e, id.vendor, id.product)) {
		close(fd);
		return;
	}

	/* Built aside and published whole under the lock: rumble reads the
	 * entry from the caller's thread, and a half-made one has a descriptor
	 * of 0. */
	Dev nd;
	memset(&nd, 0, sizeof nd);
	Dev *const b = &nd;
	b->fd     = -1;
	b->ff_id  = -1;
	/* Mapped where the driver follows the kernel's gamepad layout
	 * (gamepad.rst): xpad, hid-playstation, hid-nintendo. hid-generic
	 * numbers a HID gamepad's buttons from BTN_GAMEPAD whatever they are,
	 * so one with three or more has BTN_C, which that layout has not, and
	 * a DirectInput pad's right stick is Z and RZ with no RX and RY:
	 * either is a joystick, its controls as the device numbers them,
	 * rather than a layout read wrong. Not BTN_Z: hid-nintendo gives it
	 * the Capture button. A hat serves where there is no left stick, as on
	 * the Switch's NES, SNES and Mega Drive pads. */
	const bool zrz    = bit_set(abs_bits, ABS_Z) && bit_set(abs_bits, ABS_RZ);
	const bool rstick = bit_set(abs_bits, ABS_RX) && bit_set(abs_bits, ABS_RY);
	const bool lstick = bit_set(abs_bits, ABS_X) && bit_set(abs_bits, ABS_Y);
	const bool hat    = bit_set(abs_bits, ABS_HAT0X) &&
					 bit_set(abs_bits, ABS_HAT0Y);
	b->mapped = bit_set(key_bits, BTN_SOUTH) && bit_set(key_bits, BTN_EAST) &&
				!bit_set(key_bits, BTN_C) && (lstick || hat) &&
				(!zrz || rstick);
#if defined(__linux__)
	/* xpad's, hid-steam's and what copies them. A driver that names the
	 * place says so by the version's top bit -- hid-playstation, hid-sony
	 * and hid-nintendo, which serve other makers' pads too, those ones'
	 * twins on xpad naming the letter -- all but hid-wiimote, which its
	 * vendor tells. FreeBSD's drivers name the place, every one. */
	b->lettered = b->mapped && !(id.version & 0x8000) &&
				  id.vendor != 0x054c && id.vendor != 0x057e;
#endif
	b->trigger_axes = b->mapped && zrz;
	memset(b->raw_key, NO_INDEX, sizeof b->raw_key);
	memset(b->raw_abs, NO_INDEX, sizeof b->raw_abs);
	int nb = 0, na = 0;
	for (unsigned c = BTN_JOYSTICK; c < KEY_CNT && nb < 64; c++)
		if (bit_set(key_bits, c))
			b->raw_key[c] = (uint8_t)nb++;
	for (unsigned c = BTN_MISC; c < BTN_JOYSTICK && nb < 64; c++)
		if (bit_set(key_bits, c))
			b->raw_key[c] = (uint8_t)nb++;
	/* The keys a pad has of its own come last, so the buttons keep the
	 * indices they had on a pad without any. */
	for (unsigned c = KEY_ESC; c < BTN_MISC && nb < 64; c++)
		if (bit_set(key_bits, c))
			b->raw_key[c] = (uint8_t)nb++;
	for (unsigned c = 0; c < ABS_CNT && na < FNL_PAD_RAW_AXES; c++) {
		/* The multi-touch codes are a touchpad's on the pad, not axes. */
		if (!bit_set(abs_bits, c) || (c >= ABS_MT_SLOT && c <= ABS_MT_TOOL_Y))
			continue;
		struct input_absinfo ai;
		if (ioctl(fd, EVIOCGABS(c), &ai) < 0)
			continue;
		b->min[c]     = ai.minimum;
		b->max[c]     = ai.maximum;
		b->raw_abs[c] = (uint8_t)na++;
	}
	if (writable && bit_set(ev_bits, EV_FF) &&
		ioctl(fd, EVIOCGBIT(EV_FF, sizeof ff_bits), ff_bits) >= 0)
		b->ff = bit_set(ff_bits, FF_RUMBLE);

	/* The stamps on fnl_time()'s clock, for input_age. */
	int clk = CLOCK_MONOTONIC;
	ioctl(fd, EVIOCSCLOCKID, &clk);

	char name[128] = "";
	ioctl(fd, EVIOCGNAME(sizeof name - 1), name);
	name[sizeof name - 1] = '\0';

	/* The lock from before the slot is given, which posts the pad's
	 * arrival: a rumble asked for on that event finds the entry here. */
	snprintf(b->node, sizeof b->node, "%s", node);
	fnl_mutex_lock(&e->lock);
	const int slot = pad_attach(e->p, name, id.vendor, id.product, b->mapped,
								nb, na);
	b->slot = slot;
	if (slot >= 0) {
		b->serial = ++e->made;
		*d        = nd;
		d->fd     = fd;
	}
	fnl_mutex_unlock(&e->lock);
	pad_attach_say(slot, name, id.vendor, id.product, b->mapped);
	if (slot < 0) {
		e->refused = true;
		close(fd);
		return;
	}
	/* Where it stands as it arrives: a stick held over, a button down. */
	resync(e, d);
}

static void rescan(Evdev *e)
{
	DIR *dir = opendir(EVDEV_DIR);
	if (!dir)
		return;
	struct dirent *ent;
	while ((ent = readdir(dir)) != NULL)
		dev_try(e, ent->d_name);
	closedir(dir);
}

/* ---- the thread ---------------------------------------------------------- */

static void *pad_thread(void *arg)
{
	Evdev *e = arg;
	rescan(e);
	/* With no notification, a deadline: a timeout of the poll alone would
	 * rescan only after two seconds in which no pad said anything, which
	 * in play is never. */
	double next_scan = now_seconds() + RESCAN_MS / 1000.0;
	for (;;) {
		struct pollfd pf[2 + EVDEV_DEVS];
		Dev *of[2 + EVDEV_DEVS];
		nfds_t n = 0;
		pf[n].fd     = e->stop[0];
		pf[n].events = POLLIN;
		of[n++]      = NULL;
		if (e->notify >= 0) {
			pf[n].fd     = e->notify;
			pf[n].events = POLLIN;
			of[n++]      = NULL;
		}
		for (int i = 0; i < EVDEV_DEVS; i++)
			if (e->dev[i].fd >= 0) {
				pf[n].fd     = e->dev[i].fd;
				pf[n].events = POLLIN;
				of[n++]      = &e->dev[i];
			}
		int wait_ms = -1;
		if (e->notify < 0) {
			const double left = next_scan - now_seconds();
			wait_ms = left <= 0.0 ? 0 : (int)(left * 1000.0) + 1;
		}
		const int r = poll(pf, n, wait_ms);
		/* A failed poll() writes no revents, and pf's are left from before
		 * or never set: an interrupted one is only asked again. */
		if (r < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (pf[0].revents)
			break;
		/* The devices first: one that hung up is closed before a rescan,
		 * which would otherwise take its node, given again to the pad that
		 * came back, for the dead entry and pass the new one over. */
		for (nfds_t i = 0; i < n; i++)
			if (of[i] && pf[i].revents) {
				const bool gone = (pf[i].revents & (POLLERR | POLLHUP |
													POLLNVAL)) != 0;
				if (gone || !dev_read(e, of[i]))
					dev_close(e, of[i]);
			}
		/* After every one that hung up is closed, for that reason. */
		if (e->refused && pad_slot_free(e->p)) {
			e->refused = false;
			rescan(e);
		}
		if (e->notify >= 0 && pf[1].revents) {
			char buf[4096];
			while (read(e->notify, buf, sizeof buf) > 0) {
			}
			rescan(e);
		}
		if (e->notify < 0 && now_seconds() >= next_scan) {
			rescan(e);
			next_scan = now_seconds() + RESCAN_MS / 1000.0;
		}
	}
	for (int i = 0; i < EVDEV_DEVS; i++)
		if (e->dev[i].fd >= 0)
			dev_close(e, &e->dev[i]);
	return NULL;
}

bool pad_sys_open(Pads *p)
{
	Evdev *e = calloc(1, sizeof *e);
	if (!e) {
		fnl_log(FNL_LOG_WARN, "pads: out of memory");
		return false;
	}
	e->p      = p;
	e->notify = -1;
	pad_ids_read(e);
	for (int i = 0; i < EVDEV_DEVS; i++)
		e->dev[i].fd = -1;
	if (pipe(e->stop) != 0) {
		fnl_log(FNL_LOG_WARN, "pads: no pipe: %s", strerror(errno));
		free(e);
		return false;
	}
	for (int i = 0; i < 2; i++)
		fcntl(e->stop[i], F_SETFD, FD_CLOEXEC);
#if defined(__linux__)
	/* A node is made before its permissions are set, and the ACL that lets
	 * the user open it arrives as an attribute change: both rescan. */
	e->notify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (e->notify >= 0 &&
		inotify_add_watch(e->notify, EVDEV_DIR, IN_CREATE | IN_ATTRIB) < 0) {
		close(e->notify);
		e->notify = -1;
	}
#endif
	fnl_mutex_init(&e->lock);
	fnl_cond_init(&e->rumble_cond);
	p->sys = e;
	if (!fnl_thread_start(&e->thread, pad_thread, e)) {
		fnl_log(FNL_LOG_WARN, "pads: the reader's thread would not start");
		p->sys = NULL;
		fnl_cond_destroy(&e->rumble_cond);
		fnl_mutex_destroy(&e->lock);
		if (e->notify >= 0)
			close(e->notify);
		close(e->stop[0]);
		close(e->stop[1]);
		free(e);
		return false;
	}
	e->started = true;
	return true;
}

void pad_sys_close(Pads *p)
{
	Evdev *e = p->sys;
	if (!e)
		return;
	const char b = 1;
	while (write(e->stop[1], &b, 1) < 0 && errno == EINTR) {
	}
	/* The reader first: it drops every device, and with them what is owed.
	 * The rumble's may be waiting for one that does not answer, as the
	 * process's own end would. */
	if (e->started)
		fnl_thread_join(e->thread);
	fnl_mutex_lock(&e->lock);
	e->rumble_stop = true;
	const bool rumbling = e->rumbling;
	fnl_cond_signal(&e->rumble_cond);
	fnl_mutex_unlock(&e->lock);
	if (rumbling)
		fnl_thread_join(e->rumbler);
	fnl_cond_destroy(&e->rumble_cond);
	fnl_mutex_destroy(&e->lock);
	if (e->notify >= 0)
		close(e->notify);
	close(e->stop[0]);
	close(e->stop[1]);
	p->sys = NULL;
	free(e);
}

/* ---- rumble -------------------------------------------------------------- */

/* One rumble on `fd`, its effect `id` rewritten, or made where it is -1:
 * false where the device would not take it. */
static bool rumble_make(int fd, int *id, float low, float high, uint32_t ms)
{
	struct input_event play;
	memset(&play, 0, sizeof play);
	play.type = EV_FF;
	if (ms == 0 || (low <= 0.0f && high <= 0.0f)) {
		/* Stopped, where anything was playing. */
		if (*id < 0)
			return true;
		play.code = (uint16_t)*id;
	} else {
		struct ff_effect fx;
		memset(&fx, 0, sizeof fx);
		fx.type                      = FF_RUMBLE;
		fx.id                        = (int16_t)*id;
		fx.replay.length             = ms > 0xffff ? 0xffff : (uint16_t)ms;
		fx.u.rumble.strong_magnitude = (uint16_t)(low * 65535.0f);
		fx.u.rumble.weak_magnitude   = (uint16_t)(high * 65535.0f);
		if (ioctl(fd, EVIOCSFF, &fx) < 0)
			return false;
		*id        = fx.id;
		play.code  = (uint16_t)fx.id;
		play.value = 1;
	}
	return write(fd, &play, sizeof play) == (ssize_t)sizeof play;
}

/* What the callers asked for, made here: a driver's upload may wait for the
 * device, seconds a request and minutes in all for one that stops answering,
 * and the caller is most often the thread that draws. On a descriptor of its
 * own, the lock let go, so the reader may drop the device meanwhile. */
static void *rumble_thread(void *arg)
{
	Evdev *e = arg;
	fnl_mutex_lock(&e->lock);
	for (;;) {
		Dev *d = NULL;
		for (int i = 0; i < EVDEV_DEVS && !d; i++)
			if (e->dev[i].fd >= 0 && e->dev[i].owed)
				d = &e->dev[i];
		if (!d) {
			if (e->rumble_stop)
				break;
			(void)fnl_cond_wait_for(&e->rumble_cond, &e->lock, 3600.0);
			continue;
		}
		d->owed               = false;
		const float low       = d->low;
		const float high      = d->high;
		const uint32_t ms     = d->ms;
		const uint32_t serial = d->serial;
		int id                = d->ff_id;
		const int fd          = fcntl(d->fd, F_DUPFD_CLOEXEC, 0);
		if (fd < 0)
			continue;
		fnl_mutex_unlock(&e->lock);
		const bool ok = rumble_make(fd, &id, low, high, ms);
		const int why = errno;
		close(fd);
		fnl_mutex_lock(&e->lock);
		if (d->fd < 0 || d->serial != serial)
			continue; /* gone meanwhile, its effect with it */
		d->ff_id = id;
		if (!ok) {
			/* One refusal is the answer for as long as it is plugged in:
			 * asked again at every call, each might wait as long. */
			d->ff          = false;
			const int slot = d->slot;
			fnl_mutex_unlock(&e->lock);
			fnl_log(FNL_LOG_WARN, "pad %d: would not rumble: %s", slot,
					strerror(why));
			fnl_mutex_lock(&e->lock);
		}
	}
	fnl_mutex_unlock(&e->lock);
	return NULL;
}

bool pad_sys_rumble(Pads *p, int slot, float low, float high, uint32_t ms)
{
	Evdev *e = p->sys;
	if (!e)
		return false;
	bool ok = false;
	fnl_mutex_lock(&e->lock);
	Dev *d = NULL;
	for (int i = 0; i < EVDEV_DEVS; i++)
		if (e->dev[i].fd >= 0 && e->dev[i].slot == slot)
			d = &e->dev[i];
	if (d && d->ff) {
		if (!e->rumbling)
			e->rumbling = fnl_thread_start(&e->rumbler, rumble_thread, e);
		if (e->rumbling) {
			/* In the place of one not made yet: a call replaces the last. */
			d->low  = low;
			d->high = high;
			d->ms   = ms;
			d->owed = true;
			fnl_cond_signal(&e->rumble_cond);
			ok = true;
		}
	}
	fnl_mutex_unlock(&e->lock);
	return ok;
}
