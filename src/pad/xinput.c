/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The pads on Windows: XInput's four slots, read on a thread of this file's.
 * XInput is the system's -- xinput1_4.dll, and xinput9_1_0.dll where that
 * is missing -- and is opened at run time all the same, as every runtime
 * here is (core/dynlib.h), so nothing joins the link line.
 *
 * XInput has no events: a slot is asked. A connected one every 4 ms, a wired
 * Xbox pad's own rate, so an edge reaches the caller no later than it would
 * from the pad; an empty one once a second, since asking an empty slot is
 * slow -- the system looks for a device each time -- and four of them every
 * turn would cost the connected one its rate. The packet number moving is
 * what says the pad did; one that has not moved is passed.
 *
 * Every XInput pad has the Xbox layout, so every one is mapped. XInput
 * gives no name, no vendor and no product, and no guide button through
 * XInputGetState (the documented call; the one that has it is unnamed and
 * by ordinal). Its raw state is its own: the fourteen button bits, from the
 * lowest, as raw buttons 0 to 13, and the sticks and triggers as raw axes 0
 * to 5, the sticks up positive as XInput has them and the triggers -1 at
 * rest, a range scaled as evdev.c scales one.
 */

#include "core/app.h"

#include "core/dynlib.h"
#include "pad/pad.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char PAD_SYS_NAME[] = "XInput";

#define XI_USERS   4
#define XI_BUTTONS 14
#define XI_AXES    6
/* Seconds between two asks of a connected slot, and of an empty one. */
#define POLL_LIVE  0.004
#define POLL_EMPTY 1.0

/* XInput's own structures, as <xinput.h> lays them out. Declared here and
 * not included: the Windows SDK spells the header Xinput.h, which a cross
 * build on a case-sensitive disk does not find, and it declares the calls
 * as imports of a library this file does not link. */
typedef struct {
	WORD wButtons;
	BYTE bLeftTrigger;
	BYTE bRightTrigger;
	SHORT sThumbLX;
	SHORT sThumbLY;
	SHORT sThumbRX;
	SHORT sThumbRY;
} XiGamepad;

typedef struct {
	DWORD dwPacketNumber;
	XiGamepad Gamepad;
} XiState;

typedef struct {
	WORD wLeftMotorSpeed;
	WORD wRightMotorSpeed;
} XiVibration;

_Static_assert(sizeof(XiGamepad) == 12, "XINPUT_GAMEPAD is 12 bytes");
_Static_assert(sizeof(XiState) == 16, "XINPUT_STATE is 16 bytes");
_Static_assert(sizeof(XiVibration) == 4, "XINPUT_VIBRATION is 4 bytes");

typedef DWORD(WINAPI *XiGetStateFn)(DWORD user, XiState *state);
typedef DWORD(WINAPI *XiSetStateFn)(DWORD user, XiVibration *vibration);

/* wButtons' bits, in their order, and the FnlPadButton of each; the index
 * is the raw button. 0x0400 and 0x0800 are not documented, and are left
 * out. */
static const struct {
	WORD mask;
	int mapped;
} XI_BUTTON[XI_BUTTONS] = {
	{ 0x0001, FNL_PAD_DPAD_UP },        { 0x0002, FNL_PAD_DPAD_DOWN },
	{ 0x0004, FNL_PAD_DPAD_LEFT },      { 0x0008, FNL_PAD_DPAD_RIGHT },
	{ 0x0010, FNL_PAD_START },          { 0x0020, FNL_PAD_BACK },
	{ 0x0040, FNL_PAD_LEFT_STICK },     { 0x0080, FNL_PAD_RIGHT_STICK },
	{ 0x0100, FNL_PAD_LEFT_SHOULDER },  { 0x0200, FNL_PAD_RIGHT_SHOULDER },
	{ 0x1000, FNL_PAD_SOUTH },          { 0x2000, FNL_PAD_EAST },
	{ 0x4000, FNL_PAD_WEST },           { 0x8000, FNL_PAD_NORTH },
};

typedef struct {
	/* pad.c's slot, -1 while XInput's is empty; and when the rumble
	 * playing is to stop, 0 for none. [XInput::lock], which rumble takes
	 * from the caller's thread. */
	int slot;
	double rumble_until;
	/* The reader's own. */
	DWORD packet;
	XiGamepad last;
	double look_at; /* an empty slot's next ask, now_seconds()'s clock */
} XiUser;

typedef struct {
	Pads *p;
	XiGetStateFn get;
	XiSetStateFn set; /* NULL where the library has none: no rumble */
	FnlThread thread;
	/* The stop, and each slot's pad.c slot and rumble; the wake is the
	 * stop's, and the thread's wait between turns. */
	FnlMutex lock;
	FnlCond wake;
	bool stop;
	XiUser user[XI_USERS];
} XInput;

/* Opened once for the process and kept (core/dynlib.h); main thread, as
 * pad_open() is. */
static struct {
	bool tried;
	XiGetStateFn get;
	XiSetStateFn set;
} xi_lib;

static bool xi_load(void)
{
	if (xi_lib.tried)
		return xi_lib.get != NULL;
	xi_lib.tried = true;
	static const char *const NAMES[] = { "xinput1_4.dll", "xinput9_1_0.dll",
										 NULL };
	char why[160];
	void *lib = fnl_lib_open_system(NAMES, why, sizeof why);
	if (lib) {
		xi_lib.get = (XiGetStateFn)fnl_lib_sym(lib, "XInputGetState");
		xi_lib.set = (XiSetStateFn)fnl_lib_sym(lib, "XInputSetState");
		if (!xi_lib.get)
			snprintf(why, sizeof why, "the library has no XInputGetState");
	}
	if (!xi_lib.get) {
		fnl_log(FNL_LOG_WARN, "pads: no XInput (%s)", why);
		return false;
	}
	return true;
}

/* ---- one report ---------------------------------------------------------- */

/* -1 to 1, 0 at 0 on both sides of a range one longer below than above. */
static float stick(SHORT v)
{
	return v < 0 ? (float)v / 32768.0f : (float)v / 32767.0f;
}

static float trigger(BYTE v)
{
	return (float)v / 255.0f;
}

/* What moved since the last report, or all of it for a pad just come.
 * FnlPadAxis counts down positive, XInput up, so the mapped Y is turned
 * over; the raw one is XInput's. A trigger's button is pad.c's, made from
 * its axis. */
static void report(XInput *x, XiUser *s, const XiGamepad *g, bool all)
{
	Pads *p            = x->p;
	const int slot     = s->slot;
	const WORD changed = all ? (WORD)0xffff
							 : (WORD)(g->wButtons ^ s->last.wButtons);
	for (int i = 0; i < XI_BUTTONS; i++)
		if (changed & XI_BUTTON[i].mask)
			pad_button(p, slot, XI_BUTTON[i].mapped, i,
					   (g->wButtons & XI_BUTTON[i].mask) != 0, -1.0);
	if (all || g->sThumbLX != s->last.sThumbLX)
		pad_axis(p, slot, FNL_PAD_LEFT_X, stick(g->sThumbLX), 0,
				 stick(g->sThumbLX), -1.0);
	if (all || g->sThumbLY != s->last.sThumbLY)
		pad_axis(p, slot, FNL_PAD_LEFT_Y, -stick(g->sThumbLY), 1,
				 stick(g->sThumbLY), -1.0);
	if (all || g->sThumbRX != s->last.sThumbRX)
		pad_axis(p, slot, FNL_PAD_RIGHT_X, stick(g->sThumbRX), 2,
				 stick(g->sThumbRX), -1.0);
	if (all || g->sThumbRY != s->last.sThumbRY)
		pad_axis(p, slot, FNL_PAD_RIGHT_Y, -stick(g->sThumbRY), 3,
				 stick(g->sThumbRY), -1.0);
	if (all || g->bLeftTrigger != s->last.bLeftTrigger)
		pad_axis(p, slot, FNL_PAD_LEFT_TRIGGER_AXIS,
				 trigger(g->bLeftTrigger), 4,
				 trigger(g->bLeftTrigger) * 2.0f - 1.0f, -1.0);
	if (all || g->bRightTrigger != s->last.bRightTrigger)
		pad_axis(p, slot, FNL_PAD_RIGHT_TRIGGER_AXIS,
				 trigger(g->bRightTrigger), 5,
				 trigger(g->bRightTrigger) * 2.0f - 1.0f, -1.0);
	s->last = *g;
}

/* ---- the slots ----------------------------------------------------------- */

/* A pad answered in an empty slot. pad_attach() refusing -- every slot of
 * pad.c's taken -- leaves it to be asked again in a second. */
static void came(XInput *x, int u, const XiState *st)
{
	XiUser *s = &x->user[u];
	char name[32];
	/* The slot's number as the pad's ring lights it, 1 to 4. */
	snprintf(name, sizeof name, "XInput pad %d", u + 1);
	/* The lock from before the slot is given, which posts the pad's
	 * arrival: a rumble asked for on that event finds the slot here. */
	fnl_mutex_lock(&x->lock);
	const int slot = pad_attach(x->p, name, 0, 0, true, XI_BUTTONS, XI_AXES);
	s->slot         = slot;
	s->rumble_until = 0.0;
	fnl_mutex_unlock(&x->lock);
	pad_attach_say(slot, name, 0, 0, true);
	if (slot < 0)
		return;
	/* Where it stands as it arrives: a stick held over, a button down. */
	memset(&s->last, 0, sizeof s->last);
	s->packet = st->dwPacketNumber;
	report(x, s, &st->Gamepad, true);
}

/* It stopped answering. A rumble left playing went with it. */
static void gone(XInput *x, int u)
{
	XiUser *s = &x->user[u];
	fnl_mutex_lock(&x->lock);
	const int slot  = s->slot;
	s->slot         = -1;
	s->rumble_until = 0.0;
	fnl_mutex_unlock(&x->lock);
	pad_detach(x->p, slot);
}

/* The rumble's end, where it is due: XInput plays a speed until told
 * another. Under the lock, so that a rumble the caller starts meanwhile is
 * not stopped by this one's end. */
static void rumble_due(XInput *x, XiUser *s, int u, double now)
{
	fnl_mutex_lock(&x->lock);
	if (s->rumble_until > 0.0 && now >= s->rumble_until) {
		XiVibration v = { 0, 0 };
		x->set((DWORD)u, &v);
		s->rumble_until = 0.0;
	}
	fnl_mutex_unlock(&x->lock);
}

/* One look at each slot that is due; how long until the next is. */
static double turn(XInput *x)
{
	double wait = POLL_EMPTY;
	for (int u = 0; u < XI_USERS; u++) {
		XiUser *s        = &x->user[u];
		const double now = now_seconds();
		if (s->slot < 0 && now < s->look_at) {
			if (s->look_at - now < wait)
				wait = s->look_at - now;
			continue;
		}
		XiState st;
		memset(&st, 0, sizeof st);
		if (x->get((DWORD)u, &st) != ERROR_SUCCESS) {
			if (s->slot >= 0)
				gone(x, u);
			s->look_at = now + POLL_EMPTY;
			continue;
		}
		if (s->slot < 0) {
			came(x, u, &st);
			if (s->slot < 0) {
				s->look_at = now + POLL_EMPTY;
				continue;
			}
		} else if (st.dwPacketNumber != s->packet) {
			s->packet = st.dwPacketNumber;
			report(x, s, &st.Gamepad, false);
		}
		if (x->set)
			rumble_due(x, s, u, now);
		wait = POLL_LIVE;
	}
	return wait;
}

/* ---- the thread ---------------------------------------------------------- */

static void *pad_thread(void *arg)
{
	XInput *x = arg;
	fnl_mutex_lock(&x->lock);
	while (!x->stop) {
		fnl_mutex_unlock(&x->lock);
		const double wait = turn(x);
		fnl_mutex_lock(&x->lock);
		/* The high-resolution wait of core/thread.h: Sleep() and a plain
		 * timed wait round 4 ms up to the scheduler's 15.6. A stop made
		 * since the test is not lost: the wake stays set until taken. */
		fnl_cond_wait_for(&x->wake, &x->lock, wait);
	}
	fnl_mutex_unlock(&x->lock);
	/* Let every pad go, a rumble stopped first: XInput would play it on
	 * after the program. */
	for (int u = 0; u < XI_USERS; u++)
		if (x->user[u].slot >= 0) {
			if (x->set) {
				XiVibration v = { 0, 0 };
				x->set((DWORD)u, &v);
			}
			gone(x, u);
		}
	return NULL;
}

bool pad_sys_open(Pads *p)
{
	if (!xi_load())
		return false;
	XInput *x = calloc(1, sizeof *x);
	if (!x) {
		fnl_log(FNL_LOG_WARN, "pads: out of memory");
		return false;
	}
	x->p   = p;
	x->get = xi_lib.get;
	x->set = xi_lib.set;
	for (int u = 0; u < XI_USERS; u++)
		x->user[u].slot = -1;
	fnl_mutex_init(&x->lock);
	fnl_cond_init(&x->wake);
	p->sys = x;
	if (!fnl_thread_start(&x->thread, pad_thread, x)) {
		fnl_log(FNL_LOG_WARN, "pads: the reader's thread would not start");
		p->sys = NULL;
		fnl_cond_destroy(&x->wake);
		fnl_mutex_destroy(&x->lock);
		free(x);
		return false;
	}
	return true;
}

void pad_sys_close(Pads *p)
{
	XInput *x = p->sys;
	if (!x)
		return;
	fnl_mutex_lock(&x->lock);
	x->stop = true;
	fnl_cond_signal(&x->wake);
	fnl_mutex_unlock(&x->lock);
	fnl_thread_join(x->thread);
	fnl_cond_destroy(&x->wake);
	fnl_mutex_destroy(&x->lock);
	p->sys = NULL;
	free(x);
}

/* The speeds now, and the end the thread's to keep: XInput has no
 * duration. Under the lock, as its end is (rumble_due()). */
bool pad_sys_rumble(Pads *p, int slot, float low, float high, uint32_t ms)
{
	XInput *x = p->sys;
	if (!x || !x->set || slot < 0)
		return false;
	const bool stop = ms == 0 || (low <= 0.0f && high <= 0.0f);
	XiVibration v   = { 0, 0 };
	if (!stop) {
		v.wLeftMotorSpeed  = (WORD)(low * 65535.0f + 0.5f);
		v.wRightMotorSpeed = (WORD)(high * 65535.0f + 0.5f);
	}
	bool ok = false;
	fnl_mutex_lock(&x->lock);
	for (int u = 0; u < XI_USERS; u++)
		if (x->user[u].slot == slot) {
			ok = x->set((DWORD)u, &v) == ERROR_SUCCESS;
			x->user[u].rumble_until =
				ok && !stop ? now_seconds() + (double)ms * 1e-3 : 0.0;
			break;
		}
	fnl_mutex_unlock(&x->lock);
	return ok;
}
