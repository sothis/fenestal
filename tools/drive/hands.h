/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The way a round puts a hand on a machine: through the compositor's portal
 * on a desktop, by evdev codes under the name the echo gives each key. What
 * a bare machine's uinput devices add is another backend of this, not
 * another seam -- a check presses "A" and asks what came back, never how it
 * was made to.
 *
 * A portal session is held open for the round (portal --serve): aiming the
 * pointer is a closed loop on the program's own report, so one key is one
 * press and one release, and a session for each would cost the round more
 * than the input.
 */
#ifndef FNL_DRIVE_HANDS_H
#define FNL_DRIVE_HANDS_H

#include <stdbool.h>

typedef struct Hands Hands;

/* The portal at `exe` (beside the tool, in the tree), its session started
 * and the grant read from the state directory; NULL where there is none,
 * with the reason on stderr. */
Hands *hands_portal(const char *exe);
/* A command that speaks the same protocol on its standard input and output
 * and prints `ready` when it can take commands: the portal, or uinput-hands
 * on a bare machine over ssh. NULL where it would not start. */
Hands *hands_command(char *const argv[]);
void   hands_close(Hands *h);

bool hands_move(Hands *h, double dx, double dy);
bool hands_button(Hands *h, int code, bool down);
bool hands_key(Hands *h, int evdev, bool down);
bool hands_scroll(Hands *h, int axis, int steps);
/* Down and up: `hold` seconds between, and the reply of each. */
bool hands_tap_key(Hands *h, int evdev, double hold);
/* A touchscreen's finger in `slot` (0 to 9), down or moved to (fx, fy) --
 * fractions, 0 to 1 from the top left, of whatever the reader maps the
 * device onto -- lifted, or made a palm, which a reader that knows one
 * cancels. uinput-hands has a touchscreen and the portal none: false there,
 * with the reply on stderr. */
bool hands_touch(Hands *h, int slot, double fx, double fy);
bool hands_lift(Hands *h, int slot);
bool hands_palm(Hands *h, int slot);
/* uinput-hands' gamepad, the kernel's gamepad codes as xpad reports them;
 * the portal has none (false). Made by `hands_pad(h, true)` or by the first
 * button or axis, a second after which the reader has found it; removed,
 * with whatever it held, by `hands_pad(h, false)`. A button is its evdev
 * code (BTN_SOUTH 304 ...); an axis is set to the value the library
 * reports for it, a stick or the hat -1 to 1 and a trigger 0 to 1. */
bool hands_pad(Hands *h, bool on);
bool hands_pad_button(Hands *h, int code, bool down);
bool hands_pad_axis(Hands *h, int code, double v);
/* What the program asked the gamepad to rumble: effects started and
 * stopped so far, and the last started one's magnitudes (0 to 65535) and
 * length in milliseconds. False where there is no gamepad or its system's
 * uinput takes no rumble. */
typedef struct {
	unsigned long plays, stops;
	unsigned strong, weak, ms;
} HandsRumble;
bool hands_rumble(Hands *h, HandsRumble *r);
/* A key by the echo's name (Escape, A, LShift, IntlBackslash, ...): its
 * evdev code, or -1 where the name is not one a keyboard has. */
int hands_evdev(const char *name);
/* The name a key echo prints, by evdev code (for a table check), or "". */
const char *hands_name(int evdev);

#endif /* FNL_DRIVE_HANDS_H */
