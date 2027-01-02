/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The gamepads and joysticks: the slots, the events and the snapshot, the same
 * on every system. pad.h has the seam; each system's reader feeds it from a
 * thread of its own.
 *
 * Edges are events and axes a snapshot (DESIGN *Gamepads and joysticks*): an
 * edge lost is a press that never happened, and an axis at 1 kHz would fill
 * the queue with positions nobody reads between two frames. An edge is
 * posted only where the state moved, so a reader that reports a held button
 * again -- a hat's repeated report, a resync after the kernel dropped
 * events -- posts nothing.
 */

#include "core/app.h"

#include "pad/pad.h"

#include <stdlib.h>
#include <string.h>

/* A trigger is its button past PAD_TRIGGER_DOWN and lets go below
 * PAD_TRIGGER_UP, so one held at half way does not chatter. */
#define PAD_TRIGGER_DOWN 0.5f
#define PAD_TRIGGER_UP   0.4f

#define PAD_RUMBLE_MAX_MS 65535u /* fnl_pad_rumble()'s longest */

/* To `to`, the target for every event but a removal (pad_detach()). */
static void post_to(App *to, FnlEventType type, int slot, int control,
					float value, uint32_t flags, double age)
{
	if (!to)
		return;
	FnlEvent ev    = { .type = type };
	ev.pad.pad     = slot;
	ev.pad.control = control;
	ev.pad.value   = value;
	ev.pad.flags   = flags;
	app_event_any(to, &ev, age);
}

static void post(Pads *p, FnlEventType type, int slot, int control,
				 float value, uint32_t flags, double age) FNL_REQUIRES(p->lock)
{
	post_to(p->target, type, slot, control, value, flags, age);
}

/* `a`'s entry among the windows told, made where `make` and it has none;
 * NULL where it has none, or no memory for one -- that window then hears
 * the pad's arrival each time the events come back to it, and not its
 * going. */
static PadTold *pad_told(Pads *p, App *a, bool make) FNL_REQUIRES(p->lock)
{
	for (int i = 0; i < p->told_n; i++)
		if (p->told[i].window == a)
			return &p->told[i];
	if (!make)
		return NULL;
	if (p->told_n == p->told_cap) {
		const int cap = p->told_cap ? p->told_cap * 2 : 4;
		PadTold *grown = realloc(p->told, (size_t)cap * sizeof *grown);
		if (!grown)
			return NULL;
		p->told     = grown;
		p->told_cap = cap;
	}
	PadTold *t = &p->told[p->told_n++];
	t->window  = a;
	t->slots   = 0;
	return t;
}

/* The pad's arrival, to the target where it has not been told: a window
 * that gains the focus hears of the pads there already, a pad found before
 * the first focus included. */
static void tell(Pads *p, PadSlot *s, int slot) FNL_REQUIRES(p->lock)
{
	(void)s;
	if (!p->target)
		return;
	const uint32_t bit = 1u << (unsigned)slot;
	PadTold *t         = pad_told(p, p->target, true);
	if (t && (t->slots & bit))
		return;
	if (t)
		t->slots |= bit;
	post(p, FNL_EVENT_PAD_ADDED, slot, 0, 0.0f, 0, -1.0);
}

static PadSlot *live(Pads *p, int slot) FNL_REQUIRES(p->lock)
{
	if (slot < 0 || slot >= FNL_PAD_MAX || !p->slot[slot].connected)
		return NULL;
	return &p->slot[slot];
}

static void reported(PadSlot *s, double age)
{
	s->reported = now_seconds() - (age > 0.0 ? age : 0.0);
}

int pad_attach(Pads *p, const char *name, uint16_t vendor, uint16_t product,
			   bool mapped, int raw_buttons, int raw_axes)
{
	int slot = -1;
	fnl_mutex_lock(&p->lock);
	for (int i = 0; i < FNL_PAD_MAX; i++)
		if (!p->slot[i].connected) {
			slot = i;
			break;
		}
	if (slot >= 0) {
		PadSlot *s = &p->slot[slot];
		memset(s, 0, sizeof *s);
		s->connected = true;
		s->mapped    = mapped;
		s->vendor    = vendor;
		s->product   = product;
		const char *n = name && name[0] ? name : "pad";
		const size_t keep = utf8_fit(n, strlen(n), sizeof s->name);
		memcpy(s->name, n, keep);
		s->name[keep]       = '\0';
		text_one_line(s->name, ' '); /* the device's own string */
		s->raw_button_count = raw_buttons < 0 ? 0
							  : raw_buttons > 64 ? 64
												 : raw_buttons;
		s->raw_axis_count   = raw_axes < 0 ? 0
							  : raw_axes > FNL_PAD_RAW_AXES ? FNL_PAD_RAW_AXES
															: raw_axes;
		tell(p, s, slot);
	}
	fnl_mutex_unlock(&p->lock);
	return slot;
}

void pad_attach_say(int slot, const char *name, uint16_t vendor,
					uint16_t product, bool mapped)
{
	if (slot >= 0)
		fnl_log(FNL_LOG_INFO, "pad %d: %s (%04x:%04x, %s)", slot,
				name && name[0] ? name : "pad", vendor, product,
				mapped ? "mapped" : "a joystick");
	else
		fnl_log(FNL_LOG_WARN, "pad: no slot left for %s",
				name && name[0] ? name : "a pad");
}

/* The buttons `was` was told are down, let go to it: the events move off
 * it. */
static void release_told(PadSlot *s, int slot, App *was)
{
	for (int b = 0; b < 32; b++)
		if (s->told_down & (1u << (unsigned)b))
			post_to(was, FNL_EVENT_PAD_BUTTON, slot, b, 0.0f, 0, -1.0);
	for (int b = 0; b < 64; b++)
		if (s->told_raw_down & ((uint64_t)1 << (unsigned)b))
			post_to(was, FNL_EVENT_PAD_BUTTON, slot, b, 0.0f, FNL_PAD_RAW,
					-1.0);
	s->told_down     = 0;
	s->told_raw_down = 0;
}

void pad_detach(Pads *p, int slot)
{
	fnl_mutex_lock(&p->lock);
	PadSlot *s = live(p, slot);
	if (s) {
		/* What it held let go first, as when the events move off a window:
		 * a pad gone sends no release. */
		if (p->target)
			release_told(s, slot, p->target);
		/* To every window told it came, focused or not: each holds the pad
		 * as there. */
		memset(s, 0, sizeof *s);
		const uint32_t bit = 1u << (unsigned)slot;
		for (int i = 0; i < p->told_n; i++)
			if (p->told[i].slots & bit) {
				p->told[i].slots &= ~bit;
				post_to(p->told[i].window, FNL_EVENT_PAD_REMOVED, slot, 0,
						0.0f, 0, -1.0);
			}
	}
	fnl_mutex_unlock(&p->lock);
	if (s)
		fnl_log(FNL_LOG_INFO, "pad %d: gone", slot);
}

bool pad_slot_free(Pads *p)
{
	bool free_one = false;
	fnl_mutex_lock(&p->lock);
	for (int i = 0; i < FNL_PAD_MAX && !free_one; i++)
		free_one = !p->slot[i].connected;
	fnl_mutex_unlock(&p->lock);
	return free_one;
}

/* The mapped button's edge, where the state moves. A calibration holds a
 * press back as it does a key's (app_rank_holds_input()), and its release
 * with it, `told_down` having neither. The axes go on: one dropped would
 * leave the caller a stale value until the stick next moved. */
static void mapped_edge(Pads *p, PadSlot *s, int slot, int b, bool down,
						double age) FNL_REQUIRES(p->lock)
{
	if (b < 0 || b >= 32)
		return;
	const uint32_t bit = 1u << (unsigned)b;
	if (((s->buttons & bit) != 0) == down)
		return;
	s->buttons = down ? s->buttons | bit : s->buttons & ~bit;
	if (down ? !p->target || app_rank_holds_input(p->target)
			 : !(s->told_down & bit))
		return;
	s->told_down = down ? s->told_down | bit : s->told_down & ~bit;
	post(p, FNL_EVENT_PAD_BUTTON, slot, b, down ? 1.0f : 0.0f, 0, age);
}

/* A joystick's own button's edge, its state already moved: posted as
 * mapped_edge() posts. */
static void raw_edge(Pads *p, PadSlot *s, int slot, int raw, bool down,
					 double age) FNL_REQUIRES(p->lock)
{
	const uint64_t bit = (uint64_t)1 << (unsigned)raw;
	if (down ? !p->target || app_rank_holds_input(p->target)
			 : !(s->told_raw_down & bit))
		return;
	s->told_raw_down = down ? s->told_raw_down | bit : s->told_raw_down & ~bit;
	post(p, FNL_EVENT_PAD_BUTTON, slot, raw, down ? 1.0f : 0.0f, FNL_PAD_RAW,
		 age);
}

void pad_button(Pads *p, int slot, int mapped, int raw, bool down,
				double age)
{
	fnl_mutex_lock(&p->lock);
	PadSlot *s = live(p, slot);
	if (s) {
		reported(s, age);
		bool raw_moved = false;
		if (raw >= 0 && raw < 64) {
			const uint64_t bit = (uint64_t)1 << (unsigned)raw;
			raw_moved = ((s->raw_buttons & bit) != 0) != down;
			s->raw_buttons = down ? s->raw_buttons | bit
								  : s->raw_buttons & ~bit;
		}
		if (mapped >= 0)
			mapped_edge(p, s, slot, mapped, down, age);
		else if (raw_moved && mapped != PAD_RAW_ONLY)
			raw_edge(p, s, slot, raw, down, age);
	}
	fnl_mutex_unlock(&p->lock);
}

static float clamp1(float v, float lo)
{
	if (!(v >= lo)) /* NaN too */
		return v > 1.0f ? 1.0f : lo;
	return v > 1.0f ? 1.0f : v;
}

void pad_axis(Pads *p, int slot, int mapped, float value, int raw,
			  float raw_value, double age)
{
	fnl_mutex_lock(&p->lock);
	PadSlot *s = live(p, slot);
	if (s) {
		reported(s, age);
		if (raw >= 0 && raw < FNL_PAD_RAW_AXES)
			s->raw_axes[raw] = clamp1(raw_value, -1.0f);
		if (mapped == FNL_PAD_LEFT_TRIGGER_AXIS ||
			mapped == FNL_PAD_RIGHT_TRIGGER_AXIS) {
			const float v = clamp1(value, 0.0f);
			s->axes[mapped] = v;
			const int b = mapped == FNL_PAD_LEFT_TRIGGER_AXIS
							  ? FNL_PAD_LEFT_TRIGGER
							  : FNL_PAD_RIGHT_TRIGGER;
			const bool held = (s->buttons >> (unsigned)b) & 1u;
			if (!held && v > PAD_TRIGGER_DOWN)
				mapped_edge(p, s, slot, b, true, age);
			else if (held && v < PAD_TRIGGER_UP)
				mapped_edge(p, s, slot, b, false, age);
		} else if (mapped >= 0 && mapped < FNL_PAD_AXES) {
			s->axes[mapped] = clamp1(value, -1.0f);
		}
	}
	fnl_mutex_unlock(&p->lock);
}

/* ---- the host's ---------------------------------------------------------- */

/* The window with the focus, else with `background` the first, of those
 * not torn down: a window stays on the list from its teardown until
 * fnl_shutdown(). */
static App *target_for(const Host *h, const Pads *p)
{
	for (App *w = h->windows; w; w = w->next)
		if (!w->pad_gone && w->has_focus)
			return w;
	if (p->background)
		for (App *w = h->windows; w; w = w->next)
			if (!w->pad_gone)
				return w;
	return NULL;
}

void pad_retarget(Host *h)
{
	Pads *p = h ? h->pads : NULL;
	if (!p)
		return;
	App *t = target_for(h, p);
	fnl_mutex_lock(&p->lock);
	App *was  = p->target;
	p->target = t;
	for (int i = 0; i < FNL_PAD_MAX; i++) {
		if (!p->slot[i].connected)
			continue;
		if (was && was != t)
			release_told(&p->slot[i], i, was);
		tell(p, &p->slot[i], i);
	}
	fnl_mutex_unlock(&p->lock);
}

void pad_window_gone(Host *h, App *a)
{
	a->pad_gone = true;
	Pads *p     = h ? h->pads : NULL;
	if (!p)
		return;
	/* Its queue goes with its teardown: nothing is posted to it again. The
	 * target moves off it in the same locked section as the slots forget
	 * it -- between two, a pad attached on the reader's thread would be told
	 * this window, and its removal posted to a queue torn down. */
	App *t = target_for(h, p);
	fnl_mutex_lock(&p->lock);
	App *was  = p->target;
	p->target = t;
	PadTold *gone = pad_told(p, a, false);
	if (gone)
		*gone = p->told[--p->told_n];
	for (int i = 0; i < FNL_PAD_MAX; i++) {
		PadSlot *s = &p->slot[i];
		/* Nothing more to the window going: what it was told is down goes
		 * with its queue. */
		if (was == a) {
			s->told_down     = 0;
			s->told_raw_down = 0;
		} else if (was && was != t) {
			release_told(s, i, was);
		}
	}
	for (int i = 0; i < FNL_PAD_MAX; i++)
		if (p->slot[i].connected)
			tell(p, &p->slot[i], i);
	fnl_mutex_unlock(&p->lock);
}

void pad_open(Host *h, bool background)
{
	if (h->pads)
		return;
	Pads *p = calloc(1, sizeof *p);
	if (!p) {
		fnl_log(FNL_LOG_WARN, "pad: out of memory; no pads");
		return;
	}
	fnl_mutex_init(&p->lock);
	p->background = background;
	h->pads       = p;
	/* Before the reader starts: the pads there already are post their
	 * arrival as it finds them. */
	pad_retarget(h);
	if (!pad_sys_open(p)) {
		h->pads = NULL;
		fnl_mutex_destroy(&p->lock);
		free(p);
		return;
	}
	fnl_log(FNL_LOG_INFO, "pads: %s", PAD_SYS_NAME);
}

void pad_close(Host *h)
{
	Pads *p = h->pads;
	if (!p)
		return;
	pad_sys_close(p);
	h->pads = NULL;
	fnl_mutex_destroy(&p->lock);
	free(p->told);
	free(p);
}

/* ---- the API ------------------------------------------------------------- */

static Pads *pads_of(const FnlApp *app)
{
	const App *a = (const App *)app;
	return a && a->host ? a->host->pads : NULL;
}

bool fnl_pad_state(const FnlApp *app, int pad, FnlPadState *out)
{
	if (!out || out->size < sizeof out->size)
		return false;
	/* Filled whole here and copied as a prefix, for a caller built against
	 * a struct that ended sooner; the struct only ever grows at its end. */
	FnlPadState st;
	memset(&st, 0, sizeof st);
	const size_t n = out->size < sizeof st ? out->size : sizeof st;
	st.size        = n;
	bool ok        = false;
	Pads *p        = pads_of(app);
	if (p) {
		const App *a = (const App *)app;
		fnl_mutex_lock(&p->lock);
		const PadSlot *s = live(p, pad);
		if (s) {
			st.connected = true;
			st.mapped    = s->mapped;
			st.vendor    = s->vendor;
			st.product   = s->product;
			st.buttons   = s->buttons;
			memcpy(st.axes, s->axes, sizeof st.axes);
			st.raw_buttons = s->raw_buttons;
			memcpy(st.raw_axes, s->raw_axes, sizeof st.raw_axes);
			st.raw_button_count = s->raw_button_count;
			st.raw_axis_count   = s->raw_axis_count;
			st.time = s->reported > 0.0 ? s->reported - a->started_at : 0.0;
			ok      = true;
		}
		fnl_mutex_unlock(&p->lock);
	}
	memcpy(out, &st, n);
	return ok;
}

size_t fnl_pad_name(const FnlApp *app, int pad, char *buf, size_t cap)
{
	if (buf && cap)
		buf[0] = '\0';
	Pads *p = pads_of(app);
	if (!p)
		return 0;
	size_t len = 0;
	fnl_mutex_lock(&p->lock);
	const PadSlot *s = live(p, pad);
	if (s) {
		len = strlen(s->name);
		if (buf && cap) {
			const size_t keep = utf8_fit(s->name, len, cap);
			memcpy(buf, s->name, keep);
			buf[keep] = '\0';
		}
	}
	fnl_mutex_unlock(&p->lock);
	return len;
}

bool fnl_pad_rumble(FnlApp *app, int pad, float low, float high, uint32_t ms)
{
	Pads *p = pads_of(app);
	if (!p)
		return false;
	fnl_mutex_lock(&p->lock);
	const bool there = live(p, pad) != NULL;
	fnl_mutex_unlock(&p->lock);
	if (!there)
		return false;
	/* evdev's effect holds its length in 16 bits: the cap is every
	 * system's, so a long rumble ends at the same time on each. */
	const uint32_t len = ms > PAD_RUMBLE_MAX_MS ? PAD_RUMBLE_MAX_MS : ms;
	return pad_sys_rumble(p, pad, clamp1(low, 0.0f), clamp1(high, 0.0f), len);
}
