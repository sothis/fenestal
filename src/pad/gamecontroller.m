/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The pads on macOS: GameController's controllers with the extended gamepad
 * profile, read through its value-changed handler on a serial queue of this
 * file's -- the reader's thread pad.h asks for -- rather than on the main
 * queue, GameController's default, which runs only when the window's pump
 * does and would hold a pad's report until it next ran. Connections are
 * heard of on the main thread, where pad_sys_open() and pad_sys_close() run
 * too, so the table of controllers is the main thread's and the handler
 * queue owns nothing but each link's `live`.
 *
 * The framework is opened at run time and its class reached by name, so the
 * link line stays AppKit, QuartzCore and Metal (CLAUDE.md *Invariants*).
 * Its header is imported for the instance types alone: a message to an
 * instance makes no link reference, while a class named in a message
 * (`[GCController controllers]`) or the notification names' extern
 * constants would each be an undefined symbol the link must answer. So the
 * class is a Class looked up by name and the names are literals, which are
 * the constants' values.
 *
 * Only mapped pads: a controller GameController gives no extended profile
 * -- a flight stick, a wheel, the Siri Remote's micro gamepad -- is passed
 * over, the stick and the wheel being IOKit HID's, which this reader does
 * not open. GameController names no vendor or product, so both are 0, and
 * no element of its own index, so nothing is raw. Its profile's timestamp
 * is on no clock it names ("not relative to any specific point in time"),
 * so a report carries no age and counts from when it is read.
 *
 * A controller's handler and its handler queue are one per controller, and
 * the process's: a caller that sets its own on the same controller and this
 * reader take it from each other.
 */

#include "core/app.h"

#include "core/dynlib.h"
#include "pad/pad.h"

#import <Foundation/Foundation.h>
#import <GameController/GameController.h>

const char PAD_SYS_NAME[] = "GameController";

#define GC_PATH                                                                \
	"/System/Library/Frameworks/GameController.framework/GameController"

/* One attached controller. The handler block holds it, and it the
 * controller, until the handler is cleared. */
@interface FnlPadLink : NSObject
{
@public
	GCController *controller;
	Pads *p;
	int slot;
	/* Whether the handler may still report: cleared on the handler queue
	 * before the slot is let go, so a report GameController had already
	 * queued finds it false rather than a slot that is another pad's. The
	 * handler queue's, but for its first value, set before the handler. */
	bool live;
	bool lettered; /* pad_lettered() */
}
@end

@implementation FnlPadLink
@end

@interface FnlPadReader : NSObject
{
@public
	Pads *p;
	Class gc;
	dispatch_queue_t queue;
	/* Each slot's link, nil where the slot is not this reader's. Main
	 * thread. */
	FnlPadLink *link[FNL_PAD_MAX];
	/* The two observers, removed at close; a notification already queued
	 * for the main queue still runs after that, and finds `closing`. */
	id on_connect, on_disconnect;
	bool closing;
	/* A controller was refused for want of a slot: the next one to go lets
	 * the controllers still unlinked try again, GameController saying
	 * nothing more of one already connected. Main thread. */
	bool refused;
	/* GCController.shouldMonitorBackgroundEvents as it was, where this
	 * reader set it: the setting is the process's, put back at close. */
	bool background_set, background_was;
}
@end

@implementation FnlPadReader
@end

/* ---- the reports, on the handler queue ----------------------------------- */

static void button(Pads *p, int slot, int b, GCControllerButtonInput *in)
{
	/* An element the profile has as optional and this pad has not. */
	if (in)
		pad_button(p, slot, b, -1, in.pressed, -1.0);
}

static void axis(Pads *p, int slot, int a, float v)
{
	pad_axis(p, slot, a, v, -1, 0.0f, -1.0);
}

/* Every element, whichever one changed: pad.c posts an edge only where the
 * state moved, and one report of the whole pad is what keeps a press lost
 * between two handlers from standing for ever. The triggers are axes alone,
 * pad.c making their buttons of them; GameController's y is up, the
 * library's down. */
static void report(Pads *p, int s, GCExtendedGamepad *g, bool lettered)
{
	button(p, s, FNL_PAD_SOUTH, lettered ? g.buttonB : g.buttonA);
	button(p, s, FNL_PAD_EAST, lettered ? g.buttonA : g.buttonB);
	button(p, s, FNL_PAD_WEST, lettered ? g.buttonY : g.buttonX);
	button(p, s, FNL_PAD_NORTH, lettered ? g.buttonX : g.buttonY);
	button(p, s, FNL_PAD_LEFT_SHOULDER, g.leftShoulder);
	button(p, s, FNL_PAD_RIGHT_SHOULDER, g.rightShoulder);
	button(p, s, FNL_PAD_BACK, g.buttonOptions);
	button(p, s, FNL_PAD_START, g.buttonMenu);
	button(p, s, FNL_PAD_GUIDE, g.buttonHome);
	button(p, s, FNL_PAD_LEFT_STICK, g.leftThumbstickButton);
	button(p, s, FNL_PAD_RIGHT_STICK, g.rightThumbstickButton);
	GCControllerDirectionPad *d = g.dpad;
	button(p, s, FNL_PAD_DPAD_UP, d.up);
	button(p, s, FNL_PAD_DPAD_DOWN, d.down);
	button(p, s, FNL_PAD_DPAD_LEFT, d.left);
	button(p, s, FNL_PAD_DPAD_RIGHT, d.right);
	axis(p, s, FNL_PAD_LEFT_X, g.leftThumbstick.xAxis.value);
	axis(p, s, FNL_PAD_LEFT_Y, -g.leftThumbstick.yAxis.value);
	axis(p, s, FNL_PAD_RIGHT_X, g.rightThumbstick.xAxis.value);
	axis(p, s, FNL_PAD_RIGHT_Y, -g.rightThumbstick.yAxis.value);
	axis(p, s, FNL_PAD_LEFT_TRIGGER_AXIS, g.leftTrigger.value);
	axis(p, s, FNL_PAD_RIGHT_TRIGGER_AXIS, g.rightTrigger.value);
}

/* ---- the controllers, on the main thread --------------------------------- */

/* Whether GameController names this pad's face buttons by their letters: a
 * Nintendo pad's, whose A is on the right and X at the top, where the
 * profile draws every pad's A at the bottom. Told by the product category,
 * the pair of Joy-Cons under both spellings other programs match. DESIGN
 * *Gamepads and joysticks*: no such pad is here. */
static bool pad_lettered(GCController *c)
{
	NSString *kind = c.productCategory;
	return [kind isEqualToString:@"Switch Pro Controller"] ||
		   [kind isEqualToString:@"Nintendo Switch Joy-Con (L/R)"] ||
		   [kind isEqualToString:@"Nintendo Switch JoyCon (L/R)"];
}

static void attach(FnlPadReader *r, GCController *c)
{
	if (r->closing || !c)
		return;
	for (int i = 0; i < FNL_PAD_MAX; i++)
		if (r->link[i] && r->link[i]->controller == c)
			return;
	/* Held to the end of the function: ARC may let a string go after its last
	 * use, which the C string borrowed from it would outlive. */
	NS_VALID_UNTIL_END_OF_SCOPE NSString *vendor = c.vendorName;
	const char *name = vendor.UTF8String;
	GCExtendedGamepad *g = c.extendedGamepad;
	if (!g) {
		fnl_log(FNL_LOG_INFO, "pad: %s has no gamepad profile; passed over",
				name ? name : "a controller");
		return;
	}
	FnlPadLink *l = [[FnlPadLink alloc] init];
	if (!l) {
		fnl_log(FNL_LOG_WARN, "pad: out of memory for %s",
				name ? name : "a controller");
		return;
	}
	const int slot = pad_attach(r->p, name, 0, 0, true, 0, 0);
	pad_attach_say(slot, name, 0, 0, true);
	if (slot < 0) {
		r->refused = true;
		return;
	}
	l->controller = c;
	l->p          = r->p;
	l->slot       = slot;
	l->live       = true;
	l->lettered   = pad_lettered(c);
	r->link[slot] = l;
	c.handlerQueue = r->queue;
	g.valueChangedHandler = ^(GCExtendedGamepad *gp, GCControllerElement *el) {
		(void)el;
		if (l->live)
			report(l->p, l->slot, gp, l->lettered);
	};
	/* Where it stands as it arrives, on the queue the reports take: a stick
	 * held over, a button down. */
	dispatch_async(r->queue, ^{
		if (l->live)
			report(l->p, l->slot, g, l->lettered);
	});
}

/* The handler cleared first, then a turn of the handler queue, so nothing
 * of GameController's reaches pad.c for this slot once it is let go. The
 * queue's blocks take pad.c's lock and the events' and wait on nothing of
 * the main thread's, so the wait cannot close a circle. */
static void detach(FnlPadReader *r, int slot)
{
	FnlPadLink *l = r->link[slot];
	if (!l)
		return;
	GCController *c = l->controller;
	c.extendedGamepad.valueChangedHandler = nil;
	c.handlerQueue = dispatch_get_main_queue();
	dispatch_sync(r->queue, ^{
		l->live = false;
	});
	r->link[slot] = nil;
	pad_detach(r->p, slot);
}

static void gone(FnlPadReader *r, GCController *c)
{
	bool freed = false;
	for (int i = 0; i < FNL_PAD_MAX; i++)
		if (r->link[i] && r->link[i]->controller == c) {
			detach(r, i);
			freed = true;
		}
	if (!freed || !r->refused)
		return;
	/* attach() passes over one already linked, and sets `refused` again
	 * where a slot is still wanting. The one going may still be listed. */
	r->refused = false;
	NSArray *now = [r->gc controllers];
	for (id o in now)
		if (o != c && [o isKindOfClass:r->gc])
			attach(r, o);
}

/* ---- pad.h's ------------------------------------------------------------- */

bool pad_sys_open(Pads *p)
{
	static const char *const NAMES[] = { GC_PATH, NULL };
	char why[256];
	/* Never closed (core/dynlib.h); a framework that has registered its
	 * classes with the runtime would not unload anyway. */
	if (!fnl_lib_open(NAMES, why, sizeof why)) {
		fnl_log(FNL_LOG_WARN, "pads: GameController: %s", why);
		return false;
	}
	Class gc = NSClassFromString(@"GCController");
	if (!gc) {
		fnl_log(FNL_LOG_WARN, "pads: GameController has no GCController");
		return false;
	}
	FnlPadReader *r = [[FnlPadReader alloc] init];
	if (!r) {
		fnl_log(FNL_LOG_WARN, "pads: out of memory");
		return false;
	}
	r->p     = p;
	r->gc    = gc;
	r->queue = dispatch_queue_create("fenestal.pads", DISPATCH_QUEUE_SERIAL);
	if (!r->queue) {
		fnl_log(FNL_LOG_WARN, "pads: no dispatch queue");
		return false;
	}
	/* Out of the foreground GameController sends nothing unless told to;
	 * only where the caller asked for the pads there (pad.h's Pads::
	 * background), since the setting is the whole process's. */
	if (p->background) {
		r->background_was = [gc shouldMonitorBackgroundEvents];
		r->background_set = true;
		[gc setShouldMonitorBackgroundEvents:YES];
	}
	/* On the main queue whatever thread posts them, which is where the
	 * table is kept. */
	NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
	NSOperationQueue *mq     = NSOperationQueue.mainQueue;
	r->on_connect = [nc
		addObserverForName:@"GCControllerDidConnectNotification"
					object:nil
					 queue:mq
				usingBlock:^(NSNotification *n) {
					if ([n.object isKindOfClass:r->gc])
						attach(r, n.object);
				}];
	r->on_disconnect = [nc
		addObserverForName:@"GCControllerDidDisconnectNotification"
					object:nil
					 queue:mq
				usingBlock:^(NSNotification *n) {
					if (!r->closing && [n.object isKindOfClass:r->gc])
						gone(r, n.object);
				}];
	/* After the observers, so none is missed between the two; one both
	 * name is attached once. */
	NSArray *now = [gc controllers];
	for (id c in now)
		if ([c isKindOfClass:gc])
			attach(r, c);
	p->sys = (void *)CFBridgingRetain(r);
	return true;
}

void pad_sys_close(Pads *p)
{
	if (!p->sys)
		return;
	FnlPadReader *r = CFBridgingRelease(p->sys);
	p->sys          = NULL;
	NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
	[nc removeObserver:r->on_connect];
	[nc removeObserver:r->on_disconnect];
	r->on_connect    = nil;
	r->on_disconnect = nil;
	r->closing       = true;
	for (int i = 0; i < FNL_PAD_MAX; i++)
		detach(r, i);
	if (r->background_set)
		[r->gc setShouldMonitorBackgroundEvents:r->background_was];
}

/* GameController's rumble is GCDeviceHaptics, which hands out a Core
 * Haptics engine per motor: a second framework to open at run time and a
 * pattern player to keep per pad, for two motors' strengths. Left out, so a
 * pad here has no rumble and says so (fenestal.h: false where the device
 * has none). */
bool pad_sys_rumble(Pads *p, int slot, float low, float high, uint32_t ms)
{
	(void)p;
	(void)slot;
	(void)low;
	(void)high;
	(void)ms;
	return false;
}
