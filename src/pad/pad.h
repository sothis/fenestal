/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The gamepads and joysticks (fenestal.h *gamepads and joysticks*) as each
 * system's reader shares them: the slots pad.c keeps, and the calls a reader
 * makes as its devices come, report and go. A reader names no window server
 * and no graphics API, and the window's code names no reader: the pads are
 * the program's, not a window's (DESIGN *Gamepads and joysticks*).
 *
 * A reader runs a thread of its own, so a pad reaches the caller when it
 * reports and not when the window server next has something to say. Every
 * call below takes the subsystem's lock and may be made from that thread;
 * pad.c posts the events to the window Pads::target names under the same
 * lock, which pad_window_gone() takes before a window is freed.
 */

#ifndef FNL_PAD_H
#define FNL_PAD_H

#include "core/app.h"

/* One slot. pad.c's, under Pads::lock. */
typedef struct {
	bool connected;
	bool mapped;
	uint16_t vendor, product;
	char name[128];
	uint32_t buttons;
	float axes[FNL_PAD_AXES];
	uint64_t raw_buttons;
	float raw_axes[FNL_PAD_RAW_AXES];
	int raw_button_count, raw_axis_count;
	/* When it last reported, now_seconds()'s clock; 0 before. */
	double reported;
	/* The buttons the target was told are down, mapped and raw: let go to it
	 * where the events move off it (pad_retarget()), as a window losing the
	 * focus is told its keys go up, and a release that window was never told
	 * the press of is not posted. */
	uint32_t told_down;
	uint64_t told_raw_down;
} PadSlot;

/* A window told of pads, and which (a bit a slot): each is told a pad went
 * as it was told it came, whichever has the events then. */
typedef struct {
	App *window;
	uint32_t slots;
} PadTold;

struct Pads {
	FnlMutex lock;
	PadSlot slot[FNL_PAD_MAX];
	/* The window the events go to, NULL for none (pad_retarget()). */
	App *target;
	/* FnlInitDesc::pads_in_background. */
	bool background;
	/* The windows told of a pad that is there (pad_told()), none twice; a
	 * window leaves at its teardown (pad_window_gone()). */
	PadTold *told;
	int told_n, told_cap;
	/* The reader's own state. */
	void *sys;
};
typedef struct Pads Pads;

/* ---- the reader's, one per system (evdev.c, xinput.c, gamecontroller.m) -- */

/* Start reading: find the pads there are, report them, and keep reading on
 * a thread of the reader's until pad_sys_close(). False, with a line through
 * the log sink, where the system has no pads to give. */
bool pad_sys_open(Pads *p);
/* Stop the thread and let every device go. No call into pad.c is made after
 * it returns. */
void pad_sys_close(Pads *p);
/* fnl_pad_rumble(), on the caller's thread: `low` and `high` 0 to 1, `ms`
 * 0 to stop. */
bool pad_sys_rumble(Pads *p, int slot, float low, float high, uint32_t ms);
/* The name of the reader, for the open's line. */
extern const char PAD_SYS_NAME[];

/* ---- pad.c's, for the reader --------------------------------------------- */

/* A device came: the slot it takes, or -1 where all are taken.
 * `raw_buttons` and `raw_axes` are how many of each it has, held to the
 * state's arrays. FNL_EVENT_PAD_ADDED is posted, so a reader that keeps
 * what a rumble needs under a lock of its own takes that lock first and
 * lets it go once the slot is written there: the caller may shake the pad
 * on the event. The line that says it is pad_attach_say()'s, after that
 * lock, which the log sink may be asking for. */
int pad_attach(Pads *p, const char *name, uint16_t vendor, uint16_t product,
			   bool mapped, int raw_buttons, int raw_axes);
void pad_attach_say(int slot, const char *name, uint16_t vendor,
					uint16_t product, bool mapped);
/* It went: FNL_EVENT_PAD_REMOVED, and the slot is free. */
void pad_detach(Pads *p, int slot);
/* Whether a slot is free: a device refused for want of one may be tried
 * again. */
bool pad_slot_free(Pads *p);
/* A button's edge: the mapped one (an FnlPadButton, or -1 where the mapping
 * names none) and the device's own index (-1 where there is none). The
 * event is the mapped button's where there is one, else the raw one with
 * FNL_PAD_RAW. PAD_RAW_ONLY for `mapped` keeps the raw state and posts
 * nothing: a button whose edge another control makes (a trigger that is an
 * axis too). `age` is how long ago the device made it, negative where it
 * does not say. */
#define PAD_RAW_ONLY (-2)
void pad_button(Pads *p, int slot, int mapped, int raw, bool down,
				double age);
/* An axis: the mapped one (an FnlPadAxis, or -1) at `value`, and the
 * device's own index (or -1) at `raw_value`, -1 to 1. A trigger past half
 * way is also its FnlPadButton, edge and all. */
void pad_axis(Pads *p, int slot, int mapped, float value, int raw,
			  float raw_value, double age);

#endif /* FNL_PAD_H */
