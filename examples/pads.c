/*
 * SPDX-License-Identifier: CC0-1.0
 *
 * Written in 2026 by Janos Sonntag and dedicated to the public domain.
 *
 * A gamepad moves a square, and a finger draws the trail it leaves. The
 * pad's buttons are events, an edge each, and its sticks a state read once
 * a frame: a stick at a pad's rate would be thousands of events nobody
 * reads between two frames. South (A on an Xbox pad, cross on a
 * PlayStation one) shakes the pad. A touchscreen's contacts are events too,
 * each its own stream by id; the first contact is also the pointer, which
 * this program does not want twice, so it says so.
 *
 * Shows: fnl_pad_state fnl_pad_name fnl_pad_rumble
 */

#include <fenestal/fenestal.h>

#include <stdio.h>
#include <string.h>

#define TRAIL 64

typedef struct {
	int pad;      /* the pad that moves the square, -1 for none */
	double x, y;  /* the square, in points */
	double trail[TRAIL][2];
	int trail_n;
	int finger;   /* the contact drawing the trail, -1 for none */
	double last;  /* the last frame's time, for the step */
} State;

/* A stick at rest reads a little off zero; under this, it is zero. */
static double dead(float v)
{
	return v > -0.15f && v < 0.15f ? 0.0 : (double)v;
}

static void on_overlay(void *ud, FnlApp *app, const FnlFrame *frame)
{
	State *s = ud;
	FnlEvent ev;
	while (fnl_poll_event(app, &ev)) {
		switch (ev.type) {
		case FNL_EVENT_PAD_ADDED: {
			char name[128];
			fnl_pad_name(app, ev.pad.pad, name, sizeof name);
			fprintf(stderr, "pad %d: %s\n", ev.pad.pad, name);
			/* A joystick has no south button or left stick to read here:
			 * its controls are its own, numbered (FNL_PAD_RAW). */
			FnlPadState st;
			memset(&st, 0, sizeof st);
			st.size = sizeof st;
			if (s->pad < 0 && fnl_pad_state(app, ev.pad.pad, &st) && st.mapped)
				s->pad = ev.pad.pad;
			break;
		}
		case FNL_EVENT_PAD_REMOVED:
			if (ev.pad.pad == s->pad)
				s->pad = -1;
			break;
		case FNL_EVENT_PAD_BUTTON:
			if (ev.pad.pad == s->pad && !(ev.pad.flags & FNL_PAD_RAW) &&
				ev.pad.control == FNL_PAD_SOUTH && ev.pad.value > 0.5f)
				fnl_pad_rumble(app, ev.pad.pad, 0.5f, 0.25f, 120);
			break;
		case FNL_EVENT_TOUCH_DOWN:
		case FNL_EVENT_TOUCH_MOVE:
			/* Where the first finger lands is the trail's first point. */
			if (ev.type == FNL_EVENT_TOUCH_DOWN && s->finger < 0) {
				s->finger  = ev.touch.id;
				s->trail_n = 0;
			}
			if (ev.touch.id == s->finger && s->trail_n < TRAIL) {
				s->trail[s->trail_n][0] = ev.touch.x;
				s->trail[s->trail_n][1] = ev.touch.y;
				s->trail_n++;
			}
			break;
		case FNL_EVENT_TOUCH_UP:
		case FNL_EVENT_TOUCH_CANCEL:
			/* A cancel is a contact the window lost -- the system took it
			 * for a gesture -- and the trail it drew is dropped. */
			if (ev.touch.id == s->finger) {
				s->finger = -1;
				if (ev.type == FNL_EVENT_TOUCH_CANCEL)
					s->trail_n = 0;
			}
			break;
		case FNL_EVENT_LOST:
			/* The queue overflowed, and the finger's lift may be among what
			 * it dropped: the next contact starts a trail of its own. */
			s->finger = -1;
			break;
		default: break;
		}
	}

	/* The stick, read for this frame: points a second at full tilt. */
	FnlPadState st;
	memset(&st, 0, sizeof st);
	st.size = sizeof st;
	if (s->pad >= 0 && fnl_pad_state(app, s->pad, &st)) {
		/* No longer than a slow frame's: the window may have rested since the
		 * last one, and the square is not to jump by that. */
		double dt = s->last > 0.0 ? frame->time - s->last : 0.0;
		if (dt > 0.1)
			dt = 0.1;
		const double speed = 400.0 * dt;
		s->x += speed * dead(st.axes[FNL_PAD_LEFT_X]);
		s->y += speed * dead(st.axes[FNL_PAD_LEFT_Y]);
	}
	s->last = frame->time;
	/* Moved by a stick, so drawn again whether or not an event came. */
	if (s->pad >= 0)
		fnl_invalidate(app);

	const FnlColor ink = { 0.9f, 0.9f, 0.9f, 1.0f };
	const FnlColor box = { 0.3f, 0.7f, 1.0f, 1.0f };
	fnl_overlay_rect(app, (int)s->x - 8, (int)s->y - 8, 16, 16, box);
	for (int i = 0; i < s->trail_n; i++)
		fnl_overlay_rect(app, (int)s->trail[i][0] - 2,
						 (int)s->trail[i][1] - 2, 4, 4, ink);
	fnl_overlay_text(app, 16, 48, FNL_TEXT_BODY, ink,
					 s->pad >= 0 ? "left stick moves, south shakes"
								 : "no gamepad");
}

int main(void)
{
	FnlInitDesc desc;
	memset(&desc, 0, sizeof desc);
	desc.size           = sizeof desc;
	desc.header_version = FNL_VERSION;
	desc.title          = "pads";
	desc.renderers      = FNL_RENDERERS_ANY;
	/* Off unless asked: a program with no use for a pad opens no device. */
	desc.pads = true;
	/* The touches alone: the first contact is not also a click. The
	 * library's titlebar still follows a finger. */
	desc.no_touch_pointer = true;

	FnlApp *app;
	if (fnl_init(&desc, &app) < 0)
		return 1;
	State s;
	memset(&s, 0, sizeof s);
	s.pad    = -1;
	s.finger = -1;
	s.x      = 200;
	s.y      = 200;

	FnlCallbacks cb;
	memset(&cb, 0, sizeof cb);
	cb.size            = sizeof cb;
	cb.ud              = &s;
	cb.on_overlay      = on_overlay;
	const FnlResult rc = fnl_run(app, &cb);
	fnl_shutdown(app);
	return rc < 0;
}
