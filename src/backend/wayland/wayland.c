/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The Wayland backend: registry, xdg-shell surface, outputs and scale,
 * keyboard, pointer, touchscreen, pen, input method, clipboard. Main (pump)
 * thread throughout, except the seam entries the render thread calls:
 * set_geometry, ack_configure, the three frame_* ones, apply_scale, flush
 * and present_window_renew.
 */

/* For pipe2() and memfd_create(), which glibc declares only under it. A
 * pipe made and then marked close-on-exec is inherited by a child forked in
 * between, and a paste whose write end a stranger holds never sees end of
 * file. glibc's spelling: FreeBSD's default environment exposes both, which
 * is why compiler.h leaves its POSIX pin off there. Asked for ahead of
 * app.h, whose own pin is the narrower one every other file builds under. */
#define _GNU_SOURCE

#include "core/app.h"

#include "backend/wayland/wayland_state.h"
#include "backend/evdev_keys.h"
#include "backend/evdev_input.h"

#include <inttypes.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>

/* mmap for a buffer's memory, and fstat for a copy's pipe. */
#include <sys/mman.h>
#include <sys/stat.h>

/* The clipboard's: a write to a pipe whose reader may have gone. */
#include <signal.h>
#include <pthread.h>

static void pointer_update(App *a);
static void outputs_changed(App *a);
static void kb_drop_held(App *a);
static void release_pointer_capture(App *a);
static void ti_apply(struct BackendHostState *hs);
static void activation_request(App *a);

/* The host behind a host-level listener's data. The connection, its registry,
 * the seat and its devices and the outputs are the host's, registered with the
 * Host rather than a window: one connection serves every window and outlives
 * each of them, so a listener's data must not be a window's App. */
static struct BackendHostState *hs_of(struct Host *h)
{
	return h ? h->backend_host : NULL;
}

/* The window that owns a surface: the seat's enter events name one, and what
 * they name is routed to that window's App. A window wl_window_open() is still
 * making is not in Host::windows yet -- fnl_window_create() links it after
 * window_open() returns -- so the host's own open list is what answers. */
static App *win_for_surface(struct BackendHostState *hs, struct wl_surface *s)
{
	if (!hs || !s)
		return NULL;
	for (App *w = hs->open_list; w; w = w->backend_state->open_next)
		if (w->backend_state->surface == s)
			return w;
	return NULL;
}

/* Every open window's, in the open list's order: the routing of an event that
 * belongs to them all, as an output's mode changing is. */
#define WL_FOR_EACH_WINDOW(hs, w)                                              \
	for (App *w = (hs)->open_list; w; w = w->backend_state->open_next)

static void wm_base_ping(void *data, struct xdg_wm_base *b, uint32_t serial)
{
	(void)data;
	xdg_wm_base_pong(b, serial);
}
static const struct xdg_wm_base_listener wm_base_listener = {
	.ping = wm_base_ping,
};

static WlOutput *output_info_for(struct BackendHostState *hs,
								 struct wl_output *o)
{
	/* The outputs are the host's, so an output event arriving during
	 * host_open -- before window_open has made a window -- still finds its
	 * slot. */
	if (!hs)
		return NULL;
	for (int i = 0; i < hs->output_count; i++)
		if (hs->outputs[i].handle == o)
			return &hs->outputs[i];
	return NULL;
}

/* [render] The frame's opaque part, on the surface the frames go into: the
 * window's own pixel behind a subsurface is transparent. */
static void present_opaque(App *a, int w, int h, int m)
{
	struct BackendState *p   = a->backend_state;
	struct wl_region *opaque = wl_compositor_create_region(p->host->compositor);
	if (!opaque)
		return; /* no memory: the surface is left unmarked */
	wl_region_add(opaque, m, m, w, h);
	wl_surface_set_opaque_region(p->present, opaque);
	wl_region_destroy(opaque);
}

/* [render] Window geometry is what the compositor positions and tiles by, so
 * the transparent grab ring is left out of it and of the opaque region. */
static void surface_set_geometry(App *a, int w, int h, int m)
{
	struct BackendState *p = a->backend_state;
	xdg_surface_set_window_geometry(p->xdg_surface, m, m, w, h);
	present_opaque(a, w, h, m);
	if (p->present != p->surface)
		p->parent_dirty = true;
}

/* The room a window has, in points: xdg_toplevel.configure_bounds where the
 * compositor gave one that fits the followed output, else that output's mode,
 * which overstates it by whatever the shell reserves. Bounds larger than the
 * mode are another output's work area: mutter sends the one its saved,
 * unmaximized place is on, which a window maximized onto another monitor
 * has left (the desk: 3773 pt of DP-1's for a window on HDMI-1's 1920).
 * Larger than rounding makes them, that is: the scale came rounded to a
 * 120th and the size it gives rounded again, so an output's own bounds can
 * be a few points past the mode over the scale -- a point on KWin at 150 %
 * of 2560, two on mutter 46 at 175 % of 1920. */
static void refresh_size_bounds(App *a)
{
	struct BackendState *p = a->backend_state;
	const WlOutput *cur =
		p->current_output ? output_info_for(p->host, p->current_output) : NULL;
	/* The followed output's rate, which the GPU ranking keys a display by
	 * (rank.c). Nothing is spaced by it where frames are invited; a loop
	 * at rest waits a period of it for a signal instead of a 60 Hz one. */
	app_publish_refresh(a, cur ? cur->refresh_mhz : 0);
	int mode_w = 0, mode_h = 0; /* the room, at the scale as it was sent */
	int fit_w = 0, fit_h = 0;   /* the most that rounds to that scale */
	if (cur && cur->mode_w > 0) {
		int os = p->preferred_scale120 > 0 ? p->preferred_scale120
				 : cur->scale > 0          ? cur->scale * 120
										   : 120;
		/* The mode is the panel's, before the output's transform: a
		 * monitor turned a quarter has its room the other way up. The
		 * mode published for the ranking stays the panel's. */
		const int mw = cur->turned ? cur->mode_h : cur->mode_w;
		const int mh = cur->turned ? cur->mode_w : cur->mode_h;
		mode_w       = mw * 120 / os;
		mode_h       = mh * 120 / os;
		fit_w        = mode_w;
		fit_h        = mode_h;
		if (os != 120) {
			fit_w = (mw * 240 + 2 * os - 2) / (2 * os - 1);
			fit_h = (mh * 240 + 2 * os - 2) / (2 * os - 1);
		}
	}
	const bool fits = p->bounds_w > 0 && p->bounds_h > 0 &&
					  (!mode_w || (p->bounds_w <= fit_w &&
								   p->bounds_h <= fit_h));
	if (fits) {
		a->out_w_pt = p->bounds_w;
		a->out_h_pt = p->bounds_h;
	} else if (mode_w) {
		a->out_w_pt = mode_w;
		a->out_h_pt = mode_h;
	}
	/* Here and not from a pointer event: none of what moves these is one. */
	app_publish_output(a, NULL, a->out_w_pt, a->out_h_pt);
}

/* Whether this surface has entered that output and not left it. */
static bool wl_on_output(const struct BackendState *p, struct wl_output *o)
{
	for (int i = 0; i < p->on_output_count; i++)
		if (p->on_output[i] == o)
			return true;
	return false;
}

/* A departed output's handle, out of a window's set: the surface never leaves
 * an output the compositor has removed, so the registry's removal is the
 * leave. */
static void wl_output_drop(struct BackendState *p, struct wl_output *o)
{
	for (int i = 0; i < p->on_output_count; i++) {
		if (p->on_output[i] != o)
			continue;
		p->on_output[i] = p->on_output[--p->on_output_count];
		break;
	}
	if (p->current_output == o) {
		/* Re-picked, from what is left -- and the bounds went with the
		 * output they described: nothing resends them for the one picked. */
		p->current_output = NULL;
		p->bounds_w = p->bounds_h = 0;
	}
}

/* Follow the highest-scale output the surface is on, so a window straddling
 * two stays sharp on either. On none at all -- minimized, another workspace
 * -- the last choice stands, which saves two swapchain rebuilds on the way
 * back. A tie keeps the output already followed: the grab ring lies outside
 * the window geometry, so a window maximized against a neighbour's edge
 * overhangs it by the ring and mutter enters the surface there too, and the
 * registry's first would then be "the output" of a window on the other
 * (the desk, 2026-12-01: 3840 pt reported for a window maximized on 1920). */
static void pick_current_output(App *a)
{
	/* Nothing to publish until the window exists: an output's events arrive
	 * during host_open, before window_open has made p, and the window's
	 * surface has entered none until it is made anyway. */
	if (!a->backend_state)
		return;
	struct BackendState *p = a->backend_state;
	struct wl_output *best = NULL;
	int best_scale         = 0;

	for (int i = 0; i < p->host->output_count; i++) {
		if (!wl_on_output(p, p->host->outputs[i].handle))
			continue;
		const bool kept = p->host->outputs[i].handle == p->current_output;
		if (!best || p->host->outputs[i].scale > best_scale ||
			(kept && p->host->outputs[i].scale == best_scale)) {
			best       = p->host->outputs[i].handle;
			best_scale = p->host->outputs[i].scale;
		}
	}
	/* Bounds describe the output they arrived for and are not resent when the
	 * window moves to another, so a *change* drops them and the mode stands
	 * in. Not the first enter: those are the bounds for the monitor it opened
	 * on. */
	if (best && p->current_output && best != p->current_output)
		p->bounds_w = p->bounds_h = 0;
	if (best)
		p->current_output = best;

	refresh_size_bounds(a);

	/* The followed output first, then the others the surface is on. An empty
	 * set leaves the last name standing, and its mode with it: the two are
	 * published together, since the GPU ranking names a display by the
	 * followed output's name and its own mode, never by the bounds above,
	 * which the compositor sends for wherever it reckons the window is --
	 * another output's, while the window straddles two (rank.c). */
	char names[sizeof a->want_output] = "";
	for (int pass = 0; pass < 2; pass++) {
		for (int i = 0; i < p->host->output_count; i++) {
			const WlOutput *oi = &p->host->outputs[i];
			bool followed      = oi->handle == p->current_output;
			if (!wl_on_output(p, oi->handle) || followed != (pass == 0))
				continue;
			size_t n = strlen(names);
			snprintf(names + n, sizeof names - n, "%s%s%s%s%s", n ? " + " : "",
					 oi->name, oi->model[0] ? " (" : "", oi->model,
					 oi->model[0] ? ")" : "");
		}
	}
	if (names[0]) {
		const WlOutput *cur = p->current_output
								  ? output_info_for(p->host, p->current_output)
								  : NULL;
		app_publish_output_mode(a, names, cur ? cur->mode_w : 0,
								cur ? cur->mode_h : 0);
	}

	/* Every output by its connector, the followed one current: what the
	 * titlebar's output box names, and follows as the window is dragged
	 * from one to another. An output that has not said its name (wl_output
	 * before v4) is left out, since nothing could ask for it. */
	char list[OUTPUTS_MAX][OUTPUT_NAME_MAX];
	const int n = p->host->output_count < OUTPUTS_MAX
					  ? p->host->output_count
					  : OUTPUTS_MAX;
	int at      = -1;
	for (int i = 0; i < n; i++) {
		snprintf(list[i], sizeof list[i], "%s", p->host->outputs[i].name);
		if (p->host->outputs[i].handle == p->current_output)
			at = i;
	}
	app_publish_outputs(a, list, n, at);
}

/* Two scales, kept apart so that an override changes the buffer and never the
 * window (DESIGN *Scale*):
 *
 *   compositor_scale120()   the density this desktop has
 *   window_scale120()       what the window's point geometry is sized against
 *   opening_scale120()      the same, before it has entered an output
 *   resolve_scale120()      what is rendered at; the override wins here only
 *   clamp_buffer_scale120() what the surface can express
 *   clamp_device_scale120() what the device will allocate */

/* Without a viewport the buffer scale is an integer, so fractions round up; a
 * pre-v3 wl_compositor has no set_buffer_scale at all and gets 1.0. */
static int clamp_buffer_scale120(const App *a, int s120)
{
	if (!a->backend_state->viewport) {
		if (!wl_can_set_buffer_scale(a->backend_state))
			s120 = 120;
		else if (s120 % 120)
			s120 = (s120 / 120 + 1) * 120;
	}
	return s120;
}

/* Unclamped: both callers clamp what they build from it, and its two inputs
 * are bounded where they arrive. */
static int compositor_scale120(App *a)
{
	/* The preferred scale and the window's fractional object are the window's;
	 * before one exists (host_open's roundtrips) the compositor's own default
	 * stands. */
	struct BackendState *p = a->backend_state;
	if (p && p->fractional && p->preferred_scale120 > 0)
		return p->preferred_scale120;
	if (p && p->current_output) {
		WlOutput *oi = output_info_for(p->host, p->current_output);
		if (oi && oi->scale > 0)
			return oi->scale * 120;
	}
	return 120;
}

/* The desktop's own scale, never the override. */
static int window_scale120(App *a)
{
	return clamp_buffer_scale120(a, compositor_scale120(a));
}

/* The scale the default opening size is divided by, at the first configure:
 * the compositor's word, which xdg-shell has it say ahead of that configure
 * (mutter answers for a surface on no output yet with its highest). Where it
 * said nothing, the highest of the outputs' own, which is the one a window
 * across two follows. The window has entered no output by then, so
 * compositor_scale120() alone would read 100% on such a compositor. */
static int opening_scale120(App *a)
{
	struct BackendState *p = a->backend_state;
	if (p->current_output || (p->fractional && p->preferred_scale120 > 0))
		return window_scale120(a);
	int best = 1;
	for (int i = 0; i < p->host->output_count; i++)
		if (p->host->outputs[i].scale > best)
			best = p->host->outputs[i].scale;
	return clamp_buffer_scale120(a, best * 120);
}

/* Cut the *scale* to one whose buffer fits the device's maxImageExtent, not
 * the extent: everything else lays out at the scale, and the two would then
 * describe different windows. */
static int clamp_device_scale120(const App *a, int s120)
{
	uint32_t mw = fnl_atomic_load_u32(&a->max_extent_w);
	uint32_t mh = fnl_atomic_load_u32(&a->max_extent_h);
	if (!mw || !mh)
		return s120; /* no device to ask yet; nothing to bound */

	/* The whole surface, grab ring included -- that is what is allocated. */
	const int m = deco_margin(a, a->is_fullscreen);
	int w = a->cur_w + 2 * m, h = a->cur_h + 2 * m;
	if (w < 1 || h < 1)
		return s120; /* nothing configured yet */

	/* The largest scale that fits on whichever axis binds first. Floor
	 * division, so scale_pt()'s rounding cannot carry it back over. */
	int sw  = (int)((long long)mw * 120 / w);
	int sh  = (int)((long long)mh * 120 / h);
	int cap = sw < sh ? sw : sh;
	if (cap >= s120)
		return s120;

	/* Without a viewport only whole scales are expressible, rounded down. 1.0
	 * is the floor: past that create_swapchain() clamps the extent. */
	if (!a->backend_state->viewport)
		return cap < 120 ? 120 : (cap / 120) * 120;
	return cap < SCALE120_MIN ? SCALE120_MIN : cap;
}

static int resolve_scale120(App *a)
{
	int s120 = clamp_buffer_scale120(a, a->scale_override120 > 0
											? a->scale_override120
											: compositor_scale120(a));
	return clamp_device_scale120(a, s120);
}

static void update_scale(App *a)
{
	/* The scale is the window's -- its surface's fractional object and its
	 * device's extent -- so before one exists (host_open's roundtrips) there
	 * is nothing to publish; window_open publishes it once the surface is
	 * made. */
	if (!a->backend_state)
		return;
	const int s120 = resolve_scale120(a);
	app_reticle_scale(a, (double)s120 / want_s120(a));
	if (app_publish_scale(a, s120))
		app_reticle_clamp(a);
}

static void outputs_changed(App *a)
{
	pick_current_output(a);
	update_scale(a);
}

static void output_geometry(void *data, struct wl_output *o, int32_t x,
							int32_t y, int32_t pw, int32_t ph, int32_t sub,
							const char *make, const char *model,
							int32_t transform)
{
	(void)x;
	(void)y;
	(void)pw;
	(void)ph;
	(void)sub;
	WlOutput *oi = output_info_for(hs_of(data), o);
	/* The odd transforms are the quarter turns, flipped or not. */
	if (oi)
		oi->turned = (transform & 1) != 0;
	if (oi && (make || model)) {
		snprintf(oi->model, sizeof oi->model, "%s%s%s", make ? make : "",
				 make && model ? " " : "", model ? model : "");
		text_one_line(oi->model, '?'); /* the monitor's own words */
	}
}

/* A size off the wire, or 0 for one outside OVERLAY_COORD_MAX. Each reaches a
 * multiplication or is published as the room a window has. Dropped, not
 * clamped: zero already means "no figure" to every reader, and what they fall
 * back to beats an invented size. */
static int wire_pt(int32_t v)
{
	return (v > 0 && v <= OVERLAY_COORD_MAX) ? v : 0;
}

/* A mode out of range leaves the output's last good one standing. */
static void output_mode(void *data, struct wl_output *o, uint32_t f, int32_t w,
						int32_t h, int32_t r)
{
	WlOutput *oi     = output_info_for(hs_of(data), o);
	const int mode_w = wire_pt(w), mode_h = wire_pt(h);
	if (oi && (f & WL_OUTPUT_MODE_CURRENT) && mode_w && mode_h) {
		oi->mode_w      = mode_w;
		oi->mode_h      = mode_h;
		oi->refresh_mhz = r > 0 ? (unsigned int)r : 0;
	}
}
/* Re-picked once per property burst: the mode and the name are events of their
 * own, and both feed what is published. The output is the host's, so every
 * window on it is told, not only whichever one the listener was made for. */
static void output_done(void *data, struct wl_output *o)
{
	(void)o;
	struct BackendHostState *hs = hs_of(data);
	if (!hs)
		return;
	WL_FOR_EACH_WINDOW(hs, w) outputs_changed(w);
}
/* Bounded on the way in: every point is multiplied by 120 times it. */
static void output_scale(void *data, struct wl_output *o, int32_t s)
{
	WlOutput *oi = output_info_for(hs_of(data), o);
	if (oi) {
		/* In whole steps, so the bound is applied before the multiply. */
		const int max = SCALE120_MAX / 120;
		oi->scale     = s < 1 ? 1 : s > max ? max : s;
	}
	struct BackendHostState *hs = hs_of(data);
	if (hs)
		WL_FOR_EACH_WINDOW(hs, w) outputs_changed(w);
}
static void output_name(void *data, struct wl_output *o, const char *name)
{
	WlOutput *oi = output_info_for(hs_of(data), o);
	if (oi && name) {
		snprintf(oi->name, sizeof oi->name, "%s", name);
		text_one_line(oi->name, '?');
	}
}
static void output_description(void *d, struct wl_output *o, const char *desc)
{
	(void)d;
	(void)o;
	(void)desc;
}
static const struct wl_output_listener output_listener = {
	.geometry    = output_geometry,
	.mode        = output_mode,
	.done        = output_done,
	.scale       = output_scale,
	.name        = output_name,
	.description = output_description,
};

/* ---- keyboard -------------------------------------------------------------
 * Keys are evdev codes and need no keymap (backend/evdev_keys.h). Text entry
 * does, and the keymap is read as it arrives: the descriptor is only good
 * now. */

/* The text, copied before any of it is read: the file is another program's,
 * and one that shortens it meanwhile makes a mapping of it a SIGBUS, one that
 * writes to it a token whose end is not where it was measured. By pread(),
 * since the offset may be shared with every other client. NULL with the
 * reason in `errno`, 0 for a file shorter than it says. */
static char *keymap_text(int fd, size_t size)
{
	char *text = malloc(size);
	if (!text)
		return NULL;
	for (size_t got = 0; got < size;) {
		const ssize_t n = pread(fd, text + got, size - got, (off_t)got);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			const int e = n < 0 ? errno : 0;
			free(text);
			errno = e;
			return NULL;
		}
		got += (size_t)n;
	}
	return text;
}

static void kb_keymap(void *d, struct wl_keyboard *kb, uint32_t fmt, int fd,
					  uint32_t size)
{
	(void)kb;
	struct BackendHostState *hs = hs_of(d);
	bool parsed                 = false;
	if (!hs) {
		close(fd);
		return;
	}

	if (fmt == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size > 0) {
		/* The parser's own limit, asked before the room is made. */
		char *text = NULL;
		if (size > XKB_BYTES_MAX)
			errno = EFBIG;
		else
			text = keymap_text(fd, size);
		if (!text)
			fnl_log(FNL_LOG_WARN,
					"the compositor's keymap could not be read (%s); text "
					"entry will type nothing",
					errno ? strerror(errno) : "it is shorter than it says");
		if (text) {
			/* Only a keymap that parsed is one to keep: a refusal
			 * leaves the file's to be cleared, as the log says. */
			parsed = keymap_parse_xkb(&hs->keymap, text, size);
			if (!parsed)
				fnl_log(FNL_LOG_WARN, "the compositor's keymap could not be "
									  "parsed; text entry will type nothing");
			free(text);
		}
	}
	/* The parser empties the map itself. A keymap it was never shown replaces
	 * the last one all the same. */
	if (!parsed)
		memset(&hs->keymap, 0, sizeof hs->keymap);
	close(fd);
	evdev_key_labels(d, &hs->keymap, hs->kb_group);
}

/* The core protocol's eight modifier bits, which an XKB keymap lists first and
 * in this order. That Mod2 is Num Lock and Mod5 AltGr is xkeyboard-config's
 * convention, not the wire's. */
#define KB_SHIFT 0x01u
#define KB_LOCK 0x02u
#define KB_CONTROL 0x04u
#define KB_MOD1 0x08u /* Alt */
#define KB_MOD2 0x10u /* Num Lock */
#define KB_MOD4 0x40u /* Super */
#define KB_MOD5 0x80u /* AltGr */

static KeyMods kb_mods(const struct BackendState *p)
{
	const uint32_t m = p->host->kb_mods;
	return (KeyMods){
		.shift   = (m & KB_SHIFT) != 0,
		.lock    = (m & KB_LOCK) != 0,
		.num     = (m & KB_MOD2) != 0,
		.level3  = (m & KB_MOD5) != 0,
		.command = (m & (KB_CONTROL | KB_MOD1 | KB_MOD4)) != 0,
		.group   = p->host->kb_group,
	};
}

/* For a wl_seat before version 4, which sends no repeat_info. */
#define REPEAT_RATE_DEFAULT 25   /* per second */
#define REPEAT_DELAY_DEFAULT 600 /* milliseconds */

static void key_repeat_stop(struct BackendHostState *hs)
{
	if (!hs->repeat_armed)
		return;
	hs->repeat_armed = false;
	hs->repeat_due   = 0.0;
}

static void key_repeat_start(struct BackendHostState *hs, uint32_t key)
{
	if (hs->repeat_rate <= 0)
		return;

	hs->repeat_period = 1.0 / (double)hs->repeat_rate;
	/* A compositor that asks for no delay gets one period of it. */
	const double delay = hs->repeat_delay > 0
							 ? (double)hs->repeat_delay * 1e-3
							 : hs->repeat_period;
	hs->repeat_key   = key;
	hs->repeat_due   = now_seconds() + delay;
	hs->repeat_armed = true;
}

/* An input method takes a dead key before it is delivered as a key, so an
 * accent that arrives here is the fallback composer's to hold. */
static void key_type(App *a, uint32_t key, bool repeat)
{
	struct BackendState *p = a->backend_state;
	const KeyMods mods     = kb_mods(p);
	const uint32_t held    = p->compose.dead;
	const uint32_t c =
		keymap_type(&p->host->keymap, &p->compose, key + 8u, &mods, repeat);
	app_text(a, c);
	/* Only on a change, and not with the input method writing for this window:
	 * it reports its own composition, and an empty string from here would wipe
	 * its candidate. */
	if (p->compose.dead != held && p->host->ti_enabled_for != a) {
		char shown[8];
		keymap_composing(&p->compose, shown);
		app_compose_set(a, shown);
	}
}

/* Called after the turn's dispatch, so a release that arrived beside the
 * deadline has already disarmed it. One repeat however many periods were
 * missed, and it goes to the window with the keyboard, which is the one that
 * started it. */
static void key_repeat_fire(struct BackendHostState *hs)
{
	if (!hs->repeat_armed)
		return;
	App *a = hs->kb_window;
	if (!a) {
		key_repeat_stop(hs);
		return;
	}
	/* The titlebar's spin box is a field of the library's own, and wants
	 * the character even with the caller's text entry off. */
	if (!app_text_input(a) && !ctl_fps_editing(a)) {
		key_repeat_stop(hs);
		return;
	}
	if (app_key_repeat(a, key_from_evdev(hs->repeat_key)))
		key_type(a, hs->repeat_key, true);
	/* From the deadline, not from now: a wake that lands late would stretch
	 * every period by its lateness. One repeat however late, as above. */
	const double now = now_seconds();
	hs->repeat_due += hs->repeat_period;
	if (hs->repeat_due < now)
		hs->repeat_due = now + hs->repeat_period;
}

/* The keys already down arrive with focus. Seeded, not replayed through
 * app_key(): a replay fires one-shot bindings, and Escape held across an
 * alt-tab would close the window. */
static void kb_enter(void *data, struct wl_keyboard *kb, uint32_t serial,
					 struct wl_surface *s, struct wl_array *keys)
{
	(void)kb;
	(void)serial;
	struct BackendHostState *hs = hs_of(data);
	App *a                      = win_for_surface(hs, s);
	if (!a)
		return;

	/* A leave that never came -- a surface unmapped, a compositor that sends
	 * the enter for one window straight after another's -- leaves the other
	 * window believing it still holds the key set. */
	if (hs->kb_window && hs->kb_window != a) {
		kb_drop_held(hs->kb_window);
		app_post_focus(hs->kb_window, false);
	}
	hs->kb_window = a;

	app_keys_clear(a);
	uint32_t *k;
	wl_array_for_each(k, keys) app_key_seed(a, key_from_evdev(*k));

	/* After the seeding, so fnl_key_down() is right when the event is read.
	 * The input method has an enter of its own (ti_enter()). */
	hs->kb_focused = true;
	app_post_focus(a, true);
}

/* The focus where the seat has no keyboard to enter a window with it: the
 * window the compositor shows as the active one has it, for a program that
 * waits for it and for the pads, whose events go by it. */
static void focus_by_active(App *a)
{
	const struct BackendState *p = a->backend_state;
	if (!p->host->keyboard && a->has_focus != p->cfg_activated)
		app_post_focus(a, p->cfg_activated);
}

/* The keyboard has gone, by focus or by capability, and no release will arrive
 * for what it held. */
static void kb_drop_held(App *a)
{
	struct BackendState *p = a->backend_state;
	app_keys_clear(a);
	key_repeat_stop(p->host);
	p->compose.dead = 0;
	if (p->host->ti_enabled_for != a)
		app_compose_set(a, NULL);
}

static void kb_leave(void *data, struct wl_keyboard *kb, uint32_t serial,
					 struct wl_surface *s)
{
	(void)kb;
	(void)serial;
	struct BackendHostState *hs = hs_of(data);
	App *a                      = win_for_surface(hs, s);
	if (!a)
		a = hs ? hs->kb_window : NULL;
	if (!a)
		return;
	/* A leave for a window that is not the one holding the keyboard has
	 * been answered by the enter that took it (kb_enter()); acting on it
	 * would drop the other window's focus and its repeat. */
	if (hs->kb_window && hs->kb_window != a)
		return;
	kb_drop_held(a);

	/* After the drop, for kb_enter()'s reason. The input method stays on
	 * this window until its own leave: what it was composing may be
	 * committed in between, and is this window's (ti_window). */
	hs->kb_focused = false;
	hs->kb_window  = NULL;
	app_post_focus(a, false);
}
static void kb_key(void *data, struct wl_keyboard *kb, uint32_t serial,
				   uint32_t time, uint32_t key, uint32_t state)
{
	(void)kb;
	struct BackendHostState *hs = hs_of(data);
	App *a                      = hs ? hs->kb_window : NULL;
	if (!a)
		return;
	struct BackendState *p = a->backend_state;
	const bool pressed     = state == WL_KEYBOARD_KEY_STATE_PRESSED;
	hs->input_serial       = serial;
	const FnlKey k         = key_from_evdev(key);
	loop_input_ms(a, time);

	/* A press of a key the caller already holds is the compositor repeating it
	 * -- no compositor measured does, and the timer at the end of this
	 * function is the library's own -- or a focus regain that resent one. It
	 * takes the repeat path, as X11's key handler does with a set of its own,
	 * so that no binding fires twice on one physical press. The held set is
	 * the library's, seeded by kb_enter() from the compositor's array. */
	if (pressed && k != FNL_KEY_UNKNOWN && fnl_key_down(a, k)) {
		if (app_key_repeat(a, k))
			key_type(a, key, true);
		return;
	}

	/* Key first, text second: the order fenestal.h promises. */
	const bool types = app_key(a, k, pressed);

	if (!pressed) {
		if (hs->repeat_armed && key == hs->repeat_key)
			key_repeat_stop(hs);
		return;
	}
	if (!types)
		return;

	key_type(a, key, false);
	/* The newest key takes the repeat over; a modifier does not. */
	if (keymap_held_repeats(&p->host->keymap, key + 8u, k))
		key_repeat_start(hs, key);
}
static void kb_modifiers(void *d, struct wl_keyboard *kb, uint32_t serial,
						 uint32_t dep, uint32_t lat, uint32_t lck, uint32_t grp)
{
	(void)kb;
	(void)serial;
	struct BackendHostState *hs = hs_of(d);
	if (!hs)
		return;
	hs->kb_mods = dep | lat | lck;
	if (hs->kb_group == grp)
		return;
	hs->kb_group = grp;
	evdev_key_labels(d, &hs->keymap, grp);
}
static void kb_repeat(void *d, struct wl_keyboard *kb, int32_t rate,
					  int32_t delay)
{
	(void)kb;
	struct BackendHostState *hs = hs_of(d);
	if (!hs)
		return;
	/* The compositor's figures, bounded: a rate past a thousand a second
	 * would have the pump fire a repeat every turn and never wait. */
	hs->repeat_rate  = rate > 1000 ? 1000 : rate;
	hs->repeat_delay = delay;
	if (rate <= 0)
		key_repeat_stop(hs);
}
static const struct wl_keyboard_listener keyboard_listener = {
	.keymap      = kb_keymap,
	.enter       = kb_enter,
	.leave       = kb_leave,
	.key         = kb_key,
	.modifiers   = kb_modifiers,
	.repeat_info = kb_repeat,
};

/* ---- pointer / decorations --------------------------------------------- */

/* Wayland's positions are surface space, grab ring included; everything drawn,
 * and every FnlEvent, is window space. */
static double win_pt(const App *a, double surface_pt)
{
	return surface_pt - deco_margin(a, a->is_fullscreen);
}

/* The directional cursor a resize edge wears. */
#define SHAPE(dir) WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_##dir##_RESIZE

static const uint32_t EDGE_SHAPES[EDGE_COUNT] = {
	[EDGE_NONE] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT,
	[EDGE_T]    = SHAPE(N),
	[EDGE_B]    = SHAPE(S),
	[EDGE_L]    = SHAPE(W),
	[EDGE_R]    = SHAPE(E),
	[EDGE_TL]   = SHAPE(NW),
	[EDGE_TR]   = SHAPE(NE),
	[EDGE_BL]   = SHAPE(SW),
	[EDGE_BR]   = SHAPE(SE),
};

#undef SHAPE

/* WL_CURSOR_HIDDEN is wl_pointer.set_cursor with a NULL surface: the shape
 * protocol has no way to say "none". */
static void set_cursor_shape(App *a, uint32_t shape)
{
	struct BackendState *p = a->backend_state;
	if (p->host->current_shape == shape)
		return;

	if (shape == WL_CURSOR_HIDDEN) {
		/* Only when the shape protocol can bring it back: core wl_pointer has
		 * no "the default again", so a hide without it is one-way. */
		if (!p->host->pointer || !p->host->cursor_device)
			return;
		p->host->current_shape = shape;
		wl_pointer_set_cursor(p->host->pointer, p->host->pointer_serial,
							  NULL, 0, 0);
		return;
	}
	if (!p->host->cursor_device)
		return;
	p->host->current_shape = shape;
	wp_cursor_shape_device_v1_set_shape(p->host->cursor_device,
										p->host->pointer_serial, shape);
}

/* fnl_set_cursor()'s shapes; the compositor draws them from the theme. */
#define SHAPE(name) WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_##name

static const uint32_t CALLER_SHAPES[] = {
	[FNL_CURSOR_DEFAULT]     = SHAPE(DEFAULT),
	[FNL_CURSOR_TEXT]        = SHAPE(TEXT),
	[FNL_CURSOR_POINTER]     = SHAPE(POINTER),
	[FNL_CURSOR_CROSSHAIR]   = SHAPE(CROSSHAIR),
	[FNL_CURSOR_MOVE]        = SHAPE(MOVE),
	[FNL_CURSOR_EW_RESIZE]   = SHAPE(EW_RESIZE),
	[FNL_CURSOR_NS_RESIZE]   = SHAPE(NS_RESIZE),
	[FNL_CURSOR_NOT_ALLOWED] = SHAPE(NOT_ALLOWED),
	[FNL_CURSOR_WAIT]        = SHAPE(WAIT),
};
_Static_assert(sizeof CALLER_SHAPES / sizeof CALLER_SHAPES[0] ==
				   FNL_CURSOR_WAIT + 1,
			   "a FnlCursor was appended without a shape for it here");

#undef SHAPE

/* The image's pixels in a buffer of their own. Written by write() rather
 * than through a mapping: the buffer is made once per image, and nothing is
 * drawn into it after. */
static struct wl_buffer *cursor_image_buffer(struct BackendHostState *hs,
											 const CursorImage *img)
{
	const size_t bytes = (size_t)img->w * (size_t)img->h * 4u;
	if (FNL_FAULT("wl-no-cursor-image"))
		return NULL;
	const int fd = memfd_create("fenestal-cursor", MFD_CLOEXEC);
	if (fd < 0)
		return NULL;
	struct wl_buffer *b = NULL;
	if (write(fd, img->px, bytes) == (ssize_t)bytes) {
		struct wl_shm_pool *pool =
			wl_shm_create_pool(hs->shm, fd, (int32_t)bytes);
		if (pool) {
			b = wl_shm_pool_create_buffer(pool, 0, img->w, img->h,
										  img->w * 4, WL_SHM_FORMAT_ARGB8888);
			wl_shm_pool_destroy(pool);
		}
	}
	close(fd);
	return b;
}

/* Put this window's image under the pointer: false where it cannot be, and
 * the shape is shown instead. Only with the shape protocol: wl_pointer has no
 * "the theme's cursor again", so an image set without it would stay over the
 * library's titlebar and edges, whose shapes come from that protocol.
 *
 * The scale goes to the compositor, so the image is the same size in points
 * on every output and sharp on the one it was drawn for: by the viewport's
 * destination where there is a viewporter, which takes any scale, and by
 * the buffer scale where not, which takes a whole one. */
static bool cursor_image_show(App *a)
{
	struct BackendHostState *hs = a->backend_state->host;
	const CursorImage *img      = a->cursor_image;
	if (!img || !hs->pointer || !hs->cursor_device || !hs->shm)
		return false;
	if (hs->current_shape == WL_CURSOR_IMAGE && hs->cursor_image_of == a &&
		hs->cursor_image_gen == a->cursor_image_gen)
		return true;

	if (!hs->cursor_surface) {
		hs->cursor_surface = wl_compositor_create_surface(hs->compositor);
		if (!hs->cursor_surface)
			return false;
		if (hs->viewporter)
			hs->cursor_viewport =
				wp_viewporter_get_viewport(hs->viewporter, hs->cursor_surface);
	}
	if (hs->cursor_image_of != a ||
		hs->cursor_image_gen != a->cursor_image_gen || !hs->cursor_buffer) {
		/* The answer is that image's: asked again at every motion it
		 * would be a line at every motion. */
		if (a->backend_state->image_failed_gen == a->cursor_image_gen)
			return false;
		struct wl_buffer *b = cursor_image_buffer(hs, img);
		if (!b) {
			a->backend_state->image_failed_gen = a->cursor_image_gen;
			fnl_log(FNL_LOG_WARN, "cursor image: no buffer for it; the "
								  "shape instead");
			return false;
		}
		const int s = img->scale120;
		wl_surface_attach(hs->cursor_surface, b, 0, 0);
		if (hs->cursor_viewport) {
			const int dw = (img->w * 120 + s / 2) / s;
			const int dh = (img->h * 120 + s / 2) / s;
			wp_viewport_set_destination(hs->cursor_viewport, dw > 0 ? dw : 1,
										dh > 0 ? dh : 1);
			hs->cursor_hot_x = (img->hot_x * 120 + s / 2) / s;
			hs->cursor_hot_y = (img->hot_y * 120 + s / 2) / s;
		} else {
			int bs = s % 120 == 0 ? s / 120 : 1;
			if (img->w % bs || img->h % bs ||
				wl_proxy_get_version((struct wl_proxy *)hs->cursor_surface) <
					WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION)
				bs = 1;
			wl_surface_set_buffer_scale(hs->cursor_surface, bs);
			hs->cursor_hot_x = img->hot_x / bs;
			hs->cursor_hot_y = img->hot_y / bs;
		}
		wl_surface_damage(hs->cursor_surface, 0, 0, INT32_MAX, INT32_MAX);
		wl_surface_commit(hs->cursor_surface);
		/* After the commit that replaced it: a buffer destroyed while it
		 * is still the surface's leaves the compositor's copy undefined. */
		if (hs->cursor_buffer)
			wl_buffer_destroy(hs->cursor_buffer);
		hs->cursor_buffer    = b;
		hs->cursor_image_of  = a;
		hs->cursor_image_gen = a->cursor_image_gen;
	}
	hs->current_shape = WL_CURSOR_IMAGE;
	wl_pointer_set_cursor(hs->pointer, hs->pointer_serial, hs->cursor_surface,
						  hs->cursor_hot_x, hs->cursor_hot_y);
	return true;
}

/* deco_cursor(), but for a capture the compositor has suspended: the pointer
 * over the window is the desktop's then, and is seen. */
static DecoCursor wl_deco_cursor(const App *a, Zone z, Edge edge)
{
	if (a->pointer_captured && a->backend_state->lock_suspended)
		return (DecoCursor){ .kind  = DECO_CURSOR_SHAPE,
							 .shape = FNL_CURSOR_DEFAULT };
	return deco_cursor(a, z, edge);
}

static void cursor_update(App *a, Zone z, Edge edge)
{
	const DecoCursor c = wl_deco_cursor(a, z, edge);
	if (c.kind == DECO_CURSOR_SHAPE && c.image && cursor_image_show(a))
		return;
	set_cursor_shape(a, c.kind == DECO_CURSOR_HIDDEN ? WL_CURSOR_HIDDEN
						: c.kind == DECO_CURSOR_EDGE ? EDGE_SHAPES[c.edge]
													 : CALLER_SHAPES[c.shape]);
}

/* A tablet tool's cursor over a zone of its window, as cursor_update() sets
 * the pointer's, under the tool's proximity serial. Only with its shape
 * device: without one the compositor's cursor stays, since a hide could not
 * be taken back. Never the caller's image, which is the shape instead: the
 * image's surface has the pointer's cursor role, and a surface takes one
 * role for life. */
static void tool_cursor(WlTool *t, Zone z, Edge edge)
{
	if (!t->shape_device || !t->win)
		return;
	const DecoCursor c   = wl_deco_cursor(t->win, z, edge);
	const uint32_t shape = c.kind == DECO_CURSOR_HIDDEN ? WL_CURSOR_HIDDEN
						   : c.kind == DECO_CURSOR_EDGE
							   ? EDGE_SHAPES[c.edge]
							   : CALLER_SHAPES[c.shape];
	if (t->shape == shape)
		return;
	t->shape = shape;
	if (shape == WL_CURSOR_HIDDEN)
		zwp_tablet_tool_v2_set_cursor(t->tool, t->prox_serial, NULL, 0, 0);
	else
		wp_cursor_shape_device_v1_set_shape(t->shape_device, t->prox_serial,
											shape);
}

/* The lock is PERSISTENT, so `unlocked` is a suspension the compositor ends
 * by itself; ending the capture there would make alt-tabbing away release
 * it. Until `locked` the pointer is the desktop's: seen over the window, and
 * its movement no turn of the caller's view (relative_motion()). */
static void lock_suspend(App *a, bool on)
{
	struct BackendHostState *hs = a->backend_state->host;
	a->backend_state->lock_suspended = on;
	if (hs->pointer_inside && hs->ptr_window == a)
		pointer_update(a);
}
static void locked_locked(void *d, struct zwp_locked_pointer_v1 *l)
{
	(void)l;
	lock_suspend(d, false);
}
static void locked_unlocked(void *d, struct zwp_locked_pointer_v1 *l)
{
	(void)l;
	lock_suspend(d, true);
}
static const struct zwp_locked_pointer_v1_listener locked_listener = {
	.locked   = locked_locked,
	.unlocked = locked_unlocked,
};

static void relative_motion(void *data, struct zwp_relative_pointer_v1 *rp,
							uint32_t hi, uint32_t lo, wl_fixed_t dx,
							wl_fixed_t dy, wl_fixed_t dxu, wl_fixed_t dyu)
{
	(void)rp;
	App *a = data;
	/* The relative pointer follows the pointer's focus and not the lock, so
	 * it goes on while the lock is suspended. */
	if (!a->pointer_captured || a->backend_state->lock_suspended)
		return;
	/* Microseconds, where wl_pointer's are milliseconds. */
	loop_input_us(a, (uint64_t)hi << 32 | lo);

	/* Unaccelerated, as Win32's raw input and KMS's evdev are: a camera
	 * turned by the mouse wants the hand's movement, not the desktop's curve
	 * for a pointer. Both deltas are in wl_pointer.motion's dimension, so
	 * points either way. A compositor with no unaccelerated figure for the
	 * device sends zeros beside a movement, and the accelerated one is then
	 * the only movement there is. */
	const int s120 = want_s120(a);
	double mx = wl_fixed_to_double(dxu), my = wl_fixed_to_double(dyu);
	if ((mx == 0.0 && my == 0.0 && (dx || dy)) ||
		FNL_FAULT("wl-accelerated-relative")) {
		mx = wl_fixed_to_double(dx);
		my = wl_fixed_to_double(dy);
		if (!a->backend_state->relative_accel_said) {
			a->backend_state->relative_accel_said = true;
			fnl_log(FNL_LOG_INFO, "relative motion: the compositor gives "
								  "no unaccelerated delta; accelerated "
								  "instead");
		}
	}
	app_pointer_relative(a, mx, my);

	/* Deltas arrive in logical points; the reticle lives in pixels. */
	app_reticle_move(a, pt_to_pxf(mx, s120), pt_to_pxf(my, s120));

	/* Where the desktop cursor reappears. Double-buffered, latched by the next
	 * wl_surface.commit: the value in force then is the last one sent before
	 * it, so the point is stored here and sent once a pump turn
	 * (wl_hint_flush()) -- a request per motion would be a thousand a
	 * second where the compositor reads one a frame. */
	int cx, cy;
	app_content_px_rect(a, &cx, &cy, NULL, NULL);
	const int m = deco_margin(a, a->is_fullscreen);
	a->backend_state->hint_x =
		px_to_ptf(cx + a->cur_px, s120) + (double)m;
	a->backend_state->hint_y =
		px_to_ptf(cy + a->cur_py, s120) + (double)m;
	a->backend_state->hint_owed = true;
}

/* The captured pointer's cursor-position hint, sent once for however many
 * motion reports a pump turn carried, and not again until the last one sent
 * has been latched (hint_inflight): a pump turn is a socket read, which at a
 * 1 kHz mouse is a thousand a second, and a commit latches one. Pump
 * thread. */
static void wl_hint_flush(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p || !p->hint_owed)
		return;
	if (p->locked && fnl_atomic_load_bool(&p->hint_inflight)) {
		fnl_atomic_store_bool(&p->hint_waiting, true);
		if (fnl_atomic_load_bool(&p->hint_inflight))
			return; /* wl_flush() wakes the pump once it is latched */
	}
	p->hint_owed = false;
	if (p->locked) {
		zwp_locked_pointer_v1_set_cursor_position_hint(
			p->locked, wl_fixed_from_double(p->hint_x),
			wl_fixed_from_double(p->hint_y));
		/* Latched only by a commit of the window's surface, which after a
		 * move is the render thread's flush: owed until then. The count
		 * first, so a flush that sees the flag set cannot read a count
		 * from before the request. */
		fnl_atomic_store_bool(&p->hint_inflight, true);
		fnl_atomic_add_u32(&p->hint_gen, 1);
		fnl_atomic_store_bool(&p->hint_dirty, true);
	}
}
static const struct zwp_relative_pointer_v1_listener relative_listener = {
	.relative_motion = relative_motion,
};

/* Lock the pointer and draw our own. PERSISTENT, so it re-arms after a focus
 * change; only F9 or exit ends it. */
static void capture_pointer(App *a)
{
	struct BackendState *p = a->backend_state;
	/* Both protocols or neither: a lock without zwp_relative_pointer_v1 is a
	 * hidden cursor and a reticle nothing can move. And not from a finger's
	 * press (touch_down()) or a pen's (tool_post()): neither has relative
	 * motion to give, and the lock would take the mouse, which nobody
	 * pressed. */
	if (a->pointer_captured || !p->host->pointer_constraints ||
		!p->host->relative_manager || !p->host->pointer ||
		p->host->touch_pressing || p->host->pen_pressing)
		return;

	/* No region: it says where the pointer must be for the lock to *engage*,
	 * not where it may go. The reticle is bounded in app_reticle_move().
	 * Both proxies are made before anything of the capture is: one that is
	 * not, from allocation, leaves nothing to capture with. */
	p->locked = zwp_pointer_constraints_v1_lock_pointer(
		p->host->pointer_constraints, p->surface, p->host->pointer, NULL,
		ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT);
	if (!p->locked)
		return;
	if (!p->relative) {
		p->relative = zwp_relative_pointer_manager_v1_get_relative_pointer(
			p->host->relative_manager, p->host->pointer);
		if (!p->relative) {
			zwp_locked_pointer_v1_destroy(p->locked);
			p->locked = NULL;
			return;
		}
		zwp_relative_pointer_v1_add_listener(p->relative, &relative_listener,
											 a);
	}

	app_reticle_start(a);
	p->lock_suspended = false;
	zwp_locked_pointer_v1_add_listener(p->locked, &locked_listener, a);

	a->pointer_captured = true;
	/* Only where the pointer is over this window: the enter serial in force
	 * is otherwise another window's, which would hide the cursor there.
	 * ptr_enter() hides it when the pointer arrives. */
	if (p->host->pointer_inside && p->host->ptr_window == a)
		set_cursor_shape(a, WL_CURSOR_HIDDEN);
	app_reticle_publish(a);
}

static void release_pointer_capture(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!a->pointer_captured)
		return;

	/* The hint is wl_hint_flush()'s and is not re-sent here: one owed for this
	 * lock can no longer apply, and sending it on another's object after a
	 * re-capture would be a stale place. */
	zwp_locked_pointer_v1_destroy(p->locked);
	p->locked = NULL;
	p->hint_owed = false;
	if (p->relative) {
		zwp_relative_pointer_v1_destroy(p->relative);
		p->relative = NULL;
	}
	a->pointer_captured = false;
	/* current_shape still says HIDDEN, and the shape is decided again only
	 * where the pointer is: over another window it is that window's, sent
	 * under that window's enter serial. */
	struct BackendHostState *hs = p->host;
	if (hs->pointer_inside && hs->ptr_window == a)
		pointer_update(a);
	app_reticle_publish(a);
}

static void pointer_update(App *a)
{
	Edge edge;
	const Zone z =
		deco_pointer_at(a, win_pt(a, a->ptr_x), win_pt(a, a->ptr_y), &edge);
	cursor_update(a, z, edge);
}

/* The MCP port asks (FNL_MCP_WARP=1) for the pointer to be put at a point of
 * the window: a request the compositor may honour -- when the pointer is in
 * the window, under the enter's serial, and the point is in the surface --
 * and that it answers with a motion like a hand's. A compositor without the
 * global (weston's) leaves the pointer where it is. A captured pointer is
 * the lock's. */
static void wl_pointer_warp(App *a, double x_pt, double y_pt)
{
	struct BackendHostState *hs = app_backend_host(a);
	struct BackendState *p      = a->backend_state;
	if (!hs->pointer_warp || !hs->pointer || !hs->pointer_inside ||
		hs->ptr_window != a || a->pointer_captured)
		return;
	const int m = deco_margin(a, a->is_fullscreen);
	wp_pointer_warp_v1_warp_pointer(hs->pointer_warp, p->surface, hs->pointer,
									wl_fixed_from_double(x_pt + m),
									wl_fixed_from_double(y_pt + m),
									hs->pointer_serial);
	wl_display_flush(hs->display);
}

/* Decide the shape again where the pointer already is. Only over the window
 * the pointer is in: the cursor is one seat's, and a window asking for another
 * shape while the pointer is elsewhere would wear it over the one it is in.
 * Elsewhere no enter serial is in force to send it under, and ptr_enter()
 * decides afresh. */
static void wl_cursor_changed(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	Edge edge;
	/* The pen's, where it is over this window: its cursor is its own, and
	 * a proximity serial is in force for it. */
	WlTool *t = hs->pen;
	if (t && t->win == a) {
		const Zone tz =
			deco_hit(a, win_pt(a, t->sx), win_pt(a, t->sy), &edge);
		tool_cursor(t, tz, edge);
	}
	if (!hs->pointer || !hs->pointer_inside || hs->ptr_window != a)
		return;
	/* Under the mouse, whose cursor it is, wherever a finger is. */
	const Zone z =
		deco_hit(a, win_pt(a, hs->mouse_x), win_pt(a, hs->mouse_y), &edge);
	cursor_update(a, z, edge);
}

/* The position, to the caller, in window points. On enter as well as on
 * motion, so a hover is live for a pointer that arrives and stops; not while
 * captured, when FNL_EVENT_RELATIVE carries the movement. */
static void post_motion(App *a)
{
	app_pointer_motion(a, win_pt(a, a->ptr_x), win_pt(a, a->ptr_y));
}

/* The pointer is the mouse again, where it is: a finger or a pen that has
 * been the pointer since its last motion left its own place in App::ptr_x,
 * and a button or a wheel carries none to put in it. */
static void ptr_place(const struct BackendHostState *hs, App *a)
{
	a->ptr_x = hs->mouse_x;
	a->ptr_y = hs->mouse_y;
}

/* The pointer gone from the window with buttons of the mouse's held on it:
 * a press keeps the pointer there, so what took it is a grab of the
 * compositor's -- its switcher, its lock screen -- and the release goes to
 * that. Let go here, as buttons_handed_over() lets them go for a move, or
 * the caller holds the button and no finger is the pointer (touch_down())
 * until it is next clicked. The mouse's alone: a finger's press and a pen's
 * are still theirs to end. */
static void ptr_buttons_end(struct BackendHostState *hs, App *a)
{
	const uint32_t held = hs->ptr_buttons;
	const double x = win_pt(a, hs->mouse_x), y = win_pt(a, hs->mouse_y);
	hs->ptr_buttons = 0;
	for (int b = FNL_BUTTON_LEFT; b <= FNL_BUTTON_RIGHT; b++)
		if (held & (1u << b))
			app_pointer_button(a, (FnlButton)b, false, x, y, 0);
}

static void ptr_enter(void *data, struct wl_pointer *wp, uint32_t serial,
					  struct wl_surface *s, wl_fixed_t sx, wl_fixed_t sy)
{
	(void)wp;
	struct BackendHostState *hs = hs_of(data);
	App *a                      = win_for_surface(hs, s);
	if (!a)
		return;
	struct BackendState *p = a->backend_state;
	/* A leave that never came for the window before: said as ptr_leave()
	 * says it, or that window's caller never hears the edge and its bar keeps
	 * the hover the pointer left. */
	if (hs->ptr_window && hs->ptr_window != a) {
		App *prev = hs->ptr_window;
		prev->backend_state->left_held = false;
		ptr_buttons_end(hs, prev);
		deco_release(prev);
		app_reticle_publish(prev);
		app_pointer_presence(prev, false, win_pt(prev, hs->mouse_x),
							 win_pt(prev, hs->mouse_y));
	}
	hs->ptr_window        = a;
	hs->pointer_serial    = serial;
	hs->ptr_buttons       = 0;
	hs->mouse_x           = wl_fixed_to_double(sx);
	hs->mouse_y           = wl_fixed_to_double(sy);
	ptr_place(hs, a);
	hs->current_shape     = 0; /* a cursor is set per enter, hidden included */
	hs->pointer_inside    = true;
	p->left_held          = false; /* a release elsewhere is never delivered */
	pointer_update(a);
	app_reticle_publish(a);
	/* An enter carries no time: the motion it posts counts from now. */
	app_input_age(a, -1.0);
	post_motion(a);
	/* In window points, as post_motion() posts it and fenestal.h promises: the
	 * surface's are the grab ring's points off. */
	app_pointer_presence(a, true, win_pt(a, a->ptr_x), win_pt(a, a->ptr_y));
}
static void ptr_leave(void *data, struct wl_pointer *p, uint32_t serial,
					  struct wl_surface *s)
{
	(void)p;
	(void)serial;
	struct BackendHostState *hs = hs_of(data);
	App *a                      = win_for_surface(hs, s);
	if (!a)
		a = hs ? hs->ptr_window : NULL;
	if (!a)
		return;
	/* A leave for a window that is not the pointer's has been answered by
	 * the enter that took it (ptr_enter()); acting on it would clear the
	 * other window's inside state and release its drag. */
	if (hs->ptr_window && hs->ptr_window != a)
		return;
	hs->current_shape  = 0;
	hs->pointer_inside = false;
	if (hs->ptr_window == a)
		hs->ptr_window = NULL;
	a->backend_state->left_held = false;
	ptr_buttons_end(hs, a);
	deco_release(a); /* the press is someone else's problem now */
	app_reticle_publish(a);
	app_pointer_presence(a, false, win_pt(a, hs->mouse_x),
						 win_pt(a, hs->mouse_y));
}
static void ptr_motion(void *data, struct wl_pointer *wp, uint32_t time,
					   wl_fixed_t sx, wl_fixed_t sy)
{
	(void)wp;
	struct BackendHostState *hs = hs_of(data);
	App *a                      = hs ? hs->ptr_window : NULL;
	if (!a)
		return;
	hs->mouse_x = wl_fixed_to_double(sx);
	hs->mouse_y = wl_fixed_to_double(sy);
	ptr_place(hs, a);
	loop_input_ms(a, time);
	post_motion(a);
	deco_drag(a, win_pt(a, a->ptr_x), win_pt(a, a->ptr_y));
	pointer_update(a);
	app_reticle_publish(a);
}
static void ptr_button(void *data, struct wl_pointer *wp, uint32_t serial,
					   uint32_t time, uint32_t button, uint32_t state)
{
	(void)wp;
	struct BackendHostState *hs = hs_of(data);
	App *a                      = hs ? hs->ptr_window : NULL;
	if (!a)
		return;
	struct BackendState *p = a->backend_state;
	hs->input_serial       = serial;

	/* The three buttons FnlButton names. Any other -- a side button -- is
	 * reported to nobody and acts on nothing: it is not a left click. */
	FnlButton b;
	switch (button) {
	case BTN_LEFT: b = FNL_BUTTON_LEFT; break;
	case BTN_RIGHT: b = FNL_BUTTON_RIGHT; break;
	case BTN_MIDDLE: b = FNL_BUTTON_MIDDLE; break;
	default: return;
	}
	const bool pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;

	/* The serials first: a press the library answers with a move, or a
	 * caller with fnl_begin_move(), starts the grab from them. */
	if (pressed)
		p->button_serial = serial;
	if (b == FNL_BUTTON_LEFT) {
		p->left_held = pressed;
		if (pressed)
			p->left_serial = serial;
	}
	/* Before the press: a move it starts lets go of what it finds held. */
	if (pressed)
		hs->ptr_buttons |= 1u << b;
	else
		hs->ptr_buttons &= ~(1u << b);
	ptr_place(hs, a);
	loop_input_ms(a, time);
	app_pointer_button(a, b, pressed, win_pt(a, a->ptr_x), win_pt(a, a->ptr_y),
					   time);
}
/* In notches, as fenestal.h gives and the other backends deliver: a smooth
 * axis's travel divided by WL_AXIS_PER_NOTCH -- the scale wl_pointer's axis
 * values are on, ten to a wheel's step on the compositors that send both, and
 * what GTK divides by -- and a wheel's count from axis_discrete less what its
 * smooth parts have already delivered (ptr_axis_discrete()). */
#define WL_AXIS_PER_NOTCH 10.0
/* How long a wheel's smooth parts wait for their count: past it they were a
 * smooth-only wheel's, and a count that comes later is a notch of its own. */
#define WHEEL_CREDIT_S 0.25

static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t ax,
					 wl_fixed_t v)
{
	(void)p;
	struct BackendHostState *hs = hs_of(d);
	App *a                      = hs ? hs->ptr_window : NULL;
	if (!a)
		return;
	const int i = ax == WL_POINTER_AXIS_HORIZONTAL_SCROLL ? 1 : 0;
	ptr_place(hs, a);
	loop_input_ms(a, t);
	if (hs->axis_twin[i]) {
		/* The count came in this frame's axis_discrete, which has no
		 * time of its own: it is posted here, where the stamp is, and
		 * not when the count arrived. */
		hs->axis_twin[i] = false;
		if (hs->axis_notch[i] > -1e-6 && hs->axis_notch[i] < 1e-6)
			return;
		app_pointer_scroll(a, win_pt(a, a->ptr_x), win_pt(a, a->ptr_y),
						   i ? hs->axis_notch[i] : 0.0,
						   i ? 0.0 : hs->axis_notch[i]);
		return;
	}
	const double notches = wl_fixed_to_double(v) / WL_AXIS_PER_NOTCH;
	if (hs->axis_source == WL_POINTER_AXIS_SOURCE_WHEEL) {
		/* A fresh run of parts starts the credit afresh, so one that was
		 * never claimed cannot swallow a later notch's count. */
		const double now = now_seconds();
		if (now - hs->wheel_credit_t[i] > WHEEL_CREDIT_S)
			hs->wheel_credit[i] = 0.0;
		hs->wheel_credit[i] += notches;
		hs->wheel_credit_t[i] = now;
	}
	app_pointer_scroll(a, win_pt(a, a->ptr_x), win_pt(a, a->ptr_y),
					   i ? notches : 0.0, i ? 0.0 : notches);
}
static void ptr_frame(void *d, struct wl_pointer *p)
{
	(void)p;
	struct BackendHostState *hs = hs_of(d);
	if (hs) {
		/* A count the protocol says its axis event follows: where it did
		 * not, the notch is posted here rather than lost, without a
		 * stamp, which is all a count has. */
		App *a = hs->ptr_window;
		for (int i = 0; a && i < 2; i++) {
			const double n = hs->axis_notch[i];
			if (!hs->axis_twin[i] || (n > -1e-6 && n < 1e-6))
				continue;
			ptr_place(hs, a);
			app_pointer_scroll(a, win_pt(a, a->ptr_x),
							   win_pt(a, a->ptr_y), i ? n : 0.0,
							   i ? 0.0 : n);
		}
		hs->axis_source  = -1;
		hs->axis_twin[0] = hs->axis_twin[1] = false;
		hs->axis_notch[0] = hs->axis_notch[1] = 0.0;
	}
}
static void ptr_axis_source(void *d, struct wl_pointer *p, uint32_t s)
{
	(void)p;
	struct BackendHostState *hs = hs_of(d);
	if (hs)
		hs->axis_source = (int)s;
}
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a)
{
	(void)d;
	(void)p;
	(void)t;
	(void)a;
}
static void ptr_axis_discrete(void *d, struct wl_pointer *p, uint32_t ax,
							  int32_t v)
{
	(void)p;
	struct BackendHostState *hs = hs_of(d);
	App *a                      = hs ? hs->ptr_window : NULL;
	if (!a)
		return;
	const int i      = ax == WL_POINTER_AXIS_HORIZONTAL_SCROLL ? 1 : 0;
	const double now = now_seconds();
	/* What the notch's smooth parts gave, if they came just before. */
	double given = now - hs->wheel_credit_t[i] <= WHEEL_CREDIT_S
					   ? hs->wheel_credit[i]
					   : 0.0;
	hs->wheel_credit[i] = 0.0;
	hs->axis_twin[i]    = true;
	hs->axis_notch[i]   = 0.0; /* suppressed below, and its axis skipped */
	/* Only travel the same way as the count was that notch's: a smooth part
	 * the other way was not, and taking it off would reverse or inflate the
	 * step. What is left is at most the count itself, and never the other
	 * way: a compositor with more travel to a notch than WL_AXIS_PER_NOTCH
	 * has given more than the count by the time it says it. */
	if ((given > 0.0) != (v > 0))
		given = 0.0;
	/* In double first: -INT32_MIN overflows an int. */
	const double vv   = (double)v;
	const double most = vv > 0.0 ? vv : -vv;
	if (given > most)
		given = most;
	else if (given < -most)
		given = -most;
	const double notches = (double)v - given;
	if (notches > -1e-6 && notches < 1e-6)
		return; /* the parts made the notch, to rounding */
	hs->axis_notch[i] = notches;
	/* Posted by the axis event that follows in this frame, which is the
	 * one carrying a time (ptr_axis()). */
}
/* Events of a later version than any object here is bound at, which a
 * compositor that keeps to the protocol never sends: libwayland looks at the
 * opcode alone, and one with no handler ends the program by abort(). Each
 * listener below has one for every event its interface can carry. */
#if defined(WL_POINTER_AXIS_VALUE120_SINCE_VERSION)
static void ptr_axis_value120(void *d, struct wl_pointer *p, uint32_t ax,
							  int32_t v)
{
	(void)d;
	(void)p;
	(void)ax;
	(void)v;
}
#endif
#if defined(WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION)
static void ptr_axis_direction(void *d, struct wl_pointer *p, uint32_t ax,
							   uint32_t dir)
{
	(void)d;
	(void)p;
	(void)ax;
	(void)dir;
}
#endif
static const struct wl_pointer_listener pointer_listener = {
	.enter         = ptr_enter,
	.leave         = ptr_leave,
	.motion        = ptr_motion,
	.button        = ptr_button,
	.axis          = ptr_axis,
	.frame         = ptr_frame,
	.axis_source   = ptr_axis_source,
	.axis_stop     = ptr_axis_stop,
	.axis_discrete = ptr_axis_discrete,
#if defined(WL_POINTER_AXIS_VALUE120_SINCE_VERSION)
	.axis_value120 = ptr_axis_value120,
#endif
#if defined(WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION)
	.axis_relative_direction = ptr_axis_direction,
#endif
};

static void release_keyboard(struct wl_keyboard *kb)
{
	if (wl_keyboard_get_version(kb) >= WL_KEYBOARD_RELEASE_SINCE_VERSION)
		wl_keyboard_release(kb);
	else
		wl_keyboard_destroy(kb);
}
static void release_pointer(struct wl_pointer *p)
{
	if (wl_pointer_get_version(p) >= WL_POINTER_RELEASE_SINCE_VERSION)
		wl_pointer_release(p);
	else
		wl_pointer_destroy(p);
}

/* ---- the touchscreen -------------------------------------------------------
 *
 * Every contact is the caller's FNL_EVENT_TOUCH_* (app_touch()), and the
 * first is also the pointer: a compositor makes no pointer of a touch, so it
 * is made one here, as the X server and Windows make it for their clients
 * and KMS reads it -- a left press where it lands, the pointer's motion while
 * it moves, the release where it lifts. The bar, its controls and the
 * caller's clicks then work under a finger as under the mouse;
 * FnlInitDesc::no_touch_pointer keeps those pointer events from the caller
 * and not from the bar. DESIGN *Wayland*, *A touch is the pointer*. */

/* Whether the mouse is inside this window: its enter and leave are then the
 * mouse's, and the contact says neither. */
static bool touch_mouse_inside(const struct BackendHostState *hs, const App *a)
{
	return hs->pointer_inside && hs->ptr_window == a;
}

static int touch_find(const struct BackendHostState *hs, int32_t id)
{
	for (int i = 0; i < hs->touch_n; i++)
		if (hs->touches[i].id == id)
			return i;
	return -1;
}

static void touch_forget(struct BackendHostState *hs, int i)
{
	hs->touches[i] = hs->touches[--hs->touch_n];
}

/* The pointer contact's end, however it ended -- lifted, cancelled, handed
 * to the compositor, or the capability gone. The release goes out for every
 * one, so a caller that saw the press never holds a button nothing
 * releases. Reached from inside the contact's own press as well
 * (touch_handed_over()), so the pointer's touch mark is put back as found. */
static void touch_end(struct BackendHostState *hs)
{
	App *a           = hs->touch_window;
	hs->touch_window = NULL;
	if (!a)
		return;
	const bool was = a->touch_driving;
	app_pointer_from_touch(a, true);
	a->backend_state->left_held = false;
	/* The contact's own place: App::ptr_x is the mouse's where that was
	 * used beside it. */
	const double x = win_pt(a, hs->touch_x), y = win_pt(a, hs->touch_y);
	app_pointer_button(a, FNL_BUTTON_LEFT, false, x, y, 0);
	if (!touch_mouse_inside(hs, a))
		app_pointer_presence(a, false, x, y);
	app_pointer_from_touch(a, was);
}

/* Contact i, cancelled to the caller; its press is touch_end()'s. */
static void touch_cancel_one(struct BackendHostState *hs, int i)
{
	App *w           = hs->touches[i].win;
	const int32_t id = hs->touches[i].id;
	const double x = hs->touches[i].x, y = hs->touches[i].y;
	touch_forget(hs, i);
	/* A cancel carries no time: it counts from now. */
	app_input_age(w, -1.0);
	app_touch(w, FNL_EVENT_TOUCH_CANCEL, id, x, y, 1.0f);
}

/* Every contact is the compositor's from here, or there is no device:
 * each is cancelled to the caller and the pointer's is released. */
static void touch_cancel_all(struct BackendHostState *hs)
{
	while (hs->touch_n > 0)
		touch_cancel_one(hs, hs->touch_n - 1);
	if (hs->touch_window) {
		app_input_age(hs->touch_window, -1.0);
		touch_end(hs);
	}
}

static void touch_down(void *data, struct wl_touch *t, uint32_t serial,
					   uint32_t time, struct wl_surface *s, int32_t id,
					   wl_fixed_t sx, wl_fixed_t sy)
{
	(void)t;
	struct BackendHostState *hs = hs_of(data);
	if (!hs)
		return;
	hs->touch_said = true;
	App *a         = win_for_surface(hs, s);
	if (!a)
		return;
	/* An id is unique among the contacts down, so a down for one still
	 * held says its end never came: weston forwards none of libinput's
	 * per-contact cancels (a palm's) and gives the id to the next finger.
	 * That contact is over, cancelled, and the new one is taken. */
	const int old = touch_find(hs, id);
	if (old >= 0) {
		const bool was_pointer = hs->touch_window == hs->touches[old].win &&
								 hs->touch_id == id;
		touch_cancel_one(hs, old);
		if (was_pointer)
			touch_end(hs);
	}
	if (hs->touch_n >= WL_TOUCH_MAX)
		return;
	const double sxd = wl_fixed_to_double(sx), syd = wl_fixed_to_double(sy);
	const double x = win_pt(a, sxd), y = win_pt(a, syd);
	/* The first contact down anywhere is the pointer, unless the pointer
	 * is captured -- a captured pointer takes no press, as deco_press()
	 * says, and the way out of a capture is the keyboard's, for a finger
	 * as for the mouse -- or a button another device holds is down on the
	 * window, whose drag the finger's press and lift would end. */
	const bool pointer = hs->touch_n == 0 && !hs->touch_window &&
						 !a->pointer_captured && !a->buttons_down;
	const int i       = hs->touch_n++;
	hs->touches[i].id  = id;
	hs->touches[i].win = a;
	hs->touches[i].x   = x;
	hs->touches[i].y   = y;
	hs->input_serial   = serial;
	loop_input_ms(a, time);
	/* Before the pointer's press: whether the contact is the bar's is
	 * asked of the bar as it was before the press changed it, and only of
	 * the contact that is the pointer, which the mark says. */
	app_pointer_from_touch(a, pointer);
	app_touch(a, FNL_EVENT_TOUCH_DOWN, id, x, y, 1.0f);
	app_pointer_from_touch(a, false);
	if (!pointer)
		return;
	struct BackendState *p = a->backend_state;
	hs->touch_window       = a;
	hs->touch_id           = id;
	/* A move or a resize this press starts is handed over with the down's
	 * serial, which xdg_toplevel.move takes as it takes a button's. */
	p->button_serial = serial;
	p->left_serial   = serial;
	p->left_held     = true;
	/* Where the pointer is, as far as the window knows: the mouse's next
	 * event puts its own back (ptr_place()). */
	a->ptr_x = hs->touch_x = sxd;
	a->ptr_y = hs->touch_y = syd;
	app_pointer_from_touch(a, true);
	if (!touch_mouse_inside(hs, a))
		app_pointer_presence(a, true, x, y);
	post_motion(a);
	hs->touch_pressing = true;
	app_pointer_button(a, FNL_BUTTON_LEFT, true, x, y, time);
	hs->touch_pressing = false;
	app_pointer_from_touch(a, false);
}
static void touch_up(void *data, struct wl_touch *t, uint32_t serial,
					 uint32_t time, int32_t id)
{
	(void)t;
	struct BackendHostState *hs = hs_of(data);
	if (hs)
		hs->touch_said = true;
	const int i = hs ? touch_find(hs, id) : -1;
	if (i < 0)
		return;
	App *a         = hs->touches[i].win;
	const double x = hs->touches[i].x, y = hs->touches[i].y;
	touch_forget(hs, i);
	hs->input_serial = serial;
	loop_input_ms(a, time);
	app_touch(a, FNL_EVENT_TOUCH_UP, id, x, y, 1.0f);
	if (hs->touch_window == a && id == hs->touch_id)
		touch_end(hs);
}
static void touch_motion(void *data, struct wl_touch *t, uint32_t time,
						 int32_t id, wl_fixed_t sx, wl_fixed_t sy)
{
	(void)t;
	struct BackendHostState *hs = hs_of(data);
	if (hs)
		hs->touch_said = true;
	const int i = hs ? touch_find(hs, id) : -1;
	if (i < 0)
		return;
	App *a           = hs->touches[i].win;
	const double sxd = wl_fixed_to_double(sx), syd = wl_fixed_to_double(sy);
	hs->touches[i].x = win_pt(a, sxd);
	hs->touches[i].y = win_pt(a, syd);
	loop_input_ms(a, time);
	app_touch(a, FNL_EVENT_TOUCH_MOVE, id, hs->touches[i].x,
			  hs->touches[i].y, 1.0f);
	if (hs->touch_window != a || id != hs->touch_id)
		return;
	a->ptr_x = hs->touch_x = sxd;
	a->ptr_y = hs->touch_y = syd;
	app_pointer_from_touch(a, true);
	post_motion(a);
	/* Past the slop on the bar this hands the contact to the compositor
	 * (touch_handed_over()), which ends it here. */
	deco_drag(a, win_pt(a, a->ptr_x), win_pt(a, a->ptr_y));
	app_pointer_from_touch(a, false);
}
/* The report's end. Each contact's event went as it came: a move coalesces
 * per contact in the queue, so nothing is gained by holding them here.
 * With nothing before it, a frame is a cancel the compositor did not
 * forward: weston 15 passes libinput's frame on and drops the cancel ahead
 * of it (libinput-device.c has no case for LIBINPUT_EVENT_TOUCH_CANCEL),
 * which is how a palm reaches the window, and nothing more of that contact
 * follows. libinput makes no frame without an event of its own, and
 * wlroots and mutter send one only to a client they sent an event to.
 * Which contact the cancel was is not said, so every one is cancelled, as
 * sway's wl_touch.cancel for a palm does; a finger still down then ends
 * early rather than a palm holding the pointer's press for good. */
static void touch_frame(void *data, struct wl_touch *t)
{
	(void)t;
	struct BackendHostState *hs = hs_of(data);
	if (!hs)
		return;
	const bool bare = !hs->touch_said;
	hs->touch_said  = false;
	if (bare && hs->touch_n > 0) {
		if (!hs->touch_bare_said) {
			hs->touch_bare_said = true;
			fnl_log(FNL_LOG_INFO, "Wayland: a touch frame with nothing in "
								  "it, read as a cancel the compositor "
								  "did not forward");
		}
		touch_cancel_all(hs);
	}
}
/* Every contact is the compositor's from here -- a gesture of its own, a
 * grab. FNL_FAULT=wl-touch-cancel-dropped drops it as weston does, so the
 * frame after reads as bare and cancels instead (touch_frame()). */
static void touch_cancel(void *data, struct wl_touch *t)
{
	(void)t;
	struct BackendHostState *hs = hs_of(data);
	if (!hs || FNL_FAULT("wl-touch-cancel-dropped"))
		return;
	hs->touch_said = true;
	touch_cancel_all(hs);
}
/* Version 6's, and the seat is bound at 5 (ptr_axis_value120() says why they
 * are here). */
#if defined(WL_TOUCH_SHAPE_SINCE_VERSION)
static void touch_shape(void *d, struct wl_touch *t, int32_t id,
						wl_fixed_t major, wl_fixed_t minor)
{
	(void)d;
	(void)t;
	(void)id;
	(void)major;
	(void)minor;
}
static void touch_orientation(void *d, struct wl_touch *t, int32_t id,
							  wl_fixed_t angle)
{
	(void)d;
	(void)t;
	(void)id;
	(void)angle;
}
#endif
static const struct wl_touch_listener touch_listener = {
	.down   = touch_down,
	.up     = touch_up,
	.motion = touch_motion,
	.frame  = touch_frame,
	.cancel = touch_cancel,
#if defined(WL_TOUCH_SHAPE_SINCE_VERSION)
	.shape       = touch_shape,
	.orientation = touch_orientation,
#endif
};

static void release_touch(struct wl_touch *t)
{
	if (wl_touch_get_version(t) >= WL_TOUCH_RELEASE_SINCE_VERSION)
		wl_touch_release(t);
	else
		wl_touch_destroy(t);
}
static void release_output(struct wl_output *o)
{
	if (wl_output_get_version(o) >= WL_OUTPUT_RELEASE_SINCE_VERSION)
		wl_output_release(o);
	else
		wl_output_destroy(o);
}

/* ---- the pen ---------------------------------------------------------------
 *
 * tablet-v2. A compositor sends a client that binds it no wl_pointer events
 * for a tablet's tools, so the pen is made the pointer here, as the touch
 * section makes the first contact one: an enter where the mouse is not
 * inside, its moves the pointer's motion, the tip a left press, the barrel's
 * first button a right and its second a middle, a leave when it goes out of
 * proximity -- each with FNL_EVENT_PEN beside it (app_pen()). Not inside
 * app_pointer_from_touch(): a pen is always the caller's pointer. A tool's
 * events are one report up to its frame, which posts them. The tablets and
 * the pads are followed only to be destroyed when they go; nothing of theirs
 * is posted. DESIGN *Wayland*, *A pen is the pointer*. */

/* The pointer's buttons a pen's FnlPenFlags are. */
static const struct {
	uint32_t flag;
	FnlButton button;
} PEN_BUTTONS[] = {
	{ FNL_PEN_TIP, FNL_BUTTON_LEFT },
	{ FNL_PEN_BARREL_1, FNL_BUTTON_RIGHT },
	{ FNL_PEN_BARREL_2, FNL_BUTTON_MIDDLE },
};
#define PEN_BUTTON_N (sizeof PEN_BUTTONS / sizeof PEN_BUTTONS[0])

static WlTool *tool_of(struct BackendHostState *hs,
					   const struct zwp_tablet_tool_v2 *tool)
{
	for (int i = 0; hs && tool && i < WL_TABLET_TOOLS; i++)
		if (hs->tools[i].tool == tool)
			return &hs->tools[i];
	return NULL;
}

/* The tip's pressure as FnlPenEvent has it: 0 off the surface, and 1 on it
 * for a tool with no pressure axis. A pressure off the surface is a hover's
 * and not the tip's: the protocol lets a compositor send one. */
static float tool_pressure(const WlTool *t)
{
	if (!(t->posted & FNL_PEN_TIP))
		return 0.0f;
	return t->has_pressure ? t->pressure : 1.0f;
}

static uint32_t tool_flags(const WlTool *t)
{
	return t->posted | (t->eraser ? (uint32_t)FNL_PEN_ERASER : 0u);
}

/* The tool is over a window of ours from here, and is the pointer unless
 * another tool already is. Its motion and cursor go out at the frame, where
 * the report's position is known. */
static void tool_in(struct BackendHostState *hs, WlTool *t, App *a)
{
	t->win   = a;
	t->shape = 0; /* a cursor is set per proximity, hidden included */
	if (!t->shape_device && hs->cursor_shape_manager)
		t->shape_device = wp_cursor_shape_manager_v1_get_tablet_tool_v2(
			hs->cursor_shape_manager, t->tool);
	if (hs->pen)
		return;
	hs->pen  = t;
	t->moved = true;
	a->ptr_x = t->told_x = t->sx;
	a->ptr_y = t->told_y = t->sy;
	if (!touch_mouse_inside(hs, a))
		app_pointer_presence(a, true, win_pt(a, t->sx), win_pt(a, t->sy));
}

/* The tool is over no window of ours from here -- out of proximity, over
 * another surface, or gone. What its window was told is held is released,
 * so a caller that saw a press never holds a button nothing releases; the
 * reading out of range follows, and the pointer leaves where the mouse is
 * not inside. */
static void tool_out(struct BackendHostState *hs, WlTool *t)
{
	App *a   = t->win;
	t->win   = NULL;
	t->shape = 0;
	if (!a || hs->pen != t)
		return;
	hs->pen = NULL;
	/* Where this window last had it: sx and sy may be another's already, in
	 * a frame that crosses from one to the other. */
	const double x = win_pt(a, t->told_x), y = win_pt(a, t->told_y);
	for (size_t i = 0; i < PEN_BUTTON_N; i++) {
		if (!(t->posted & PEN_BUTTONS[i].flag))
			continue;
		if (PEN_BUTTONS[i].flag == FNL_PEN_TIP)
			a->backend_state->left_held = false;
		app_pointer_button(a, PEN_BUTTONS[i].button, false, x, y, 0);
	}
	t->posted = 0;
	app_pen(a, x, y, 0.0f, t->tilt_x, t->tilt_y, tool_flags(t));
	if (!touch_mouse_inside(hs, a))
		app_pointer_presence(a, false, x, y);
}

/* A frame's report, to the window the tool is the pointer over: its move,
 * a press or a release for each button whose state changed, and the
 * reading beside them, after them so that it says what is held. */
static void tool_post(struct BackendHostState *hs, WlTool *t, uint32_t time)
{
	App *a = t->win;
	if (!a || hs->pen != t)
		return;
	struct BackendState *p = a->backend_state;
	const double x = win_pt(a, t->sx), y = win_pt(a, t->sy);
	if (t->moved) {
		/* Where the pointer is, as far as the window knows: the mouse's
		 * next event puts its own back (ptr_place()). */
		a->ptr_x = t->told_x = t->sx;
		a->ptr_y = t->told_y = t->sy;
		post_motion(a);
		deco_drag(a, x, y);
		Edge edge;
		const Zone z = deco_pointer_at(a, x, y, &edge);
		tool_cursor(t, z, edge);
	}
	for (size_t i = 0; i < PEN_BUTTON_N; i++) {
		const uint32_t f = PEN_BUTTONS[i].flag;
		if (!((t->held ^ t->posted) & f))
			continue;
		const bool pressed = (t->held & f) != 0;
		t->posted ^= f;
		/* The serials first, as ptr_button() sets them: a move or a resize
		 * this press starts is handed over with the tool's own, which
		 * xdg_toplevel.move takes as it takes a button's. */
		if (pressed)
			p->button_serial = f == FNL_PEN_TIP ? t->down_serial
							   : t->barrel_serial[f == FNL_PEN_BARREL_2];
		if (f == FNL_PEN_TIP) {
			p->left_held = pressed;
			if (pressed)
				p->left_serial = t->down_serial;
		}
		hs->pen_pressing = pressed;
		app_pointer_button(a, PEN_BUTTONS[i].button, pressed, x, y, time);
		hs->pen_pressing = false;
	}
	app_pen(a, x, y, tool_pressure(t), t->tilt_x, t->tilt_y,
			FNL_PEN_IN_RANGE | tool_flags(t));
}

/* The tool gone -- removed, or its tablet seat or manager -- ended as
 * leaving proximity ends it, then destroyed and its slot freed. */
static void tool_forget(struct BackendHostState *hs, WlTool *t)
{
	if (t->win) {
		/* Nothing of the compositor's says when: it counts from now. */
		app_input_age(t->win, -1.0);
		tool_out(hs, t);
	}
	if (t->shape_device)
		wp_cursor_shape_device_v1_destroy(t->shape_device);
	zwp_tablet_tool_v2_destroy(t->tool);
	*t = (WlTool){ .tool = NULL };
}

static void tool_type(void *data, struct zwp_tablet_tool_v2 *tool,
					  uint32_t type)
{
	WlTool *t = tool_of(hs_of(data), tool);
	if (t)
		t->eraser = type == ZWP_TABLET_TOOL_V2_TYPE_ERASER;
}
static void tool_hardware_serial(void *data, struct zwp_tablet_tool_v2 *tool,
								 uint32_t hi, uint32_t lo)
{
	(void)data;
	(void)tool;
	(void)hi;
	(void)lo;
}
static void tool_hardware_id(void *data, struct zwp_tablet_tool_v2 *tool,
							 uint32_t hi, uint32_t lo)
{
	(void)data;
	(void)tool;
	(void)hi;
	(void)lo;
}
/* Tilt needs no note of its own: 0 is what FnlPenEvent says for a tool
 * that never reports one. */
static void tool_capability(void *data, struct zwp_tablet_tool_v2 *tool,
							uint32_t cap)
{
	WlTool *t = tool_of(hs_of(data), tool);
	if (t && cap == ZWP_TABLET_TOOL_V2_CAPABILITY_PRESSURE)
		t->has_pressure = true;
}
static void tool_done(void *data, struct zwp_tablet_tool_v2 *tool)
{
	(void)data;
	(void)tool;
}
static void tool_removed(void *data, struct zwp_tablet_tool_v2 *tool)
{
	struct BackendHostState *hs = hs_of(data);
	WlTool *t                   = tool_of(hs, tool);
	if (t)
		tool_forget(hs, t);
}
static void tool_proximity_in(void *data, struct zwp_tablet_tool_v2 *tool,
							  uint32_t serial, struct zwp_tablet_v2 *tablet,
							  struct wl_surface *s)
{
	(void)tablet;
	struct BackendHostState *hs = hs_of(data);
	WlTool *t                   = tool_of(hs, tool);
	if (!t)
		return;
	/* An out earlier in this report was the surface it left, which the
	 * frame ends as it begins this one. */
	t->entering    = win_for_surface(hs, s);
	t->in_pending  = true;
	t->out_pending = false;
	t->prox_serial = serial;
}
/* Whatever was held is released before this in the same report, by the
 * protocol's word; held is cleared all the same, so that a compositor that
 * sends no release cannot leave a press for the next proximity. */
static void tool_proximity_out(void *data, struct zwp_tablet_tool_v2 *tool)
{
	WlTool *t = tool_of(hs_of(data), tool);
	if (t) {
		t->out_pending = true;
		t->held        = 0;
	}
}
static void tool_down(void *data, struct zwp_tablet_tool_v2 *tool,
					  uint32_t serial)
{
	struct BackendHostState *hs = hs_of(data);
	WlTool *t                   = tool_of(hs, tool);
	if (!t)
		return;
	t->held |= FNL_PEN_TIP;
	t->down_serial   = serial;
	hs->input_serial = serial;
}
static void tool_up(void *data, struct zwp_tablet_tool_v2 *tool)
{
	WlTool *t = tool_of(hs_of(data), tool);
	if (t)
		t->held &= ~(uint32_t)FNL_PEN_TIP;
}
static void tool_motion(void *data, struct zwp_tablet_tool_v2 *tool,
						wl_fixed_t sx, wl_fixed_t sy)
{
	WlTool *t = tool_of(hs_of(data), tool);
	if (!t)
		return;
	t->sx    = wl_fixed_to_double(sx);
	t->sy    = wl_fixed_to_double(sy);
	t->moved = true;
}
static void tool_pressure_ev(void *data, struct zwp_tablet_tool_v2 *tool,
							 uint32_t pressure)
{
	WlTool *t = tool_of(hs_of(data), tool);
	if (t)
		t->pressure = (float)pressure / 65535.0f;
}
static void tool_distance(void *data, struct zwp_tablet_tool_v2 *tool,
						  uint32_t distance)
{
	(void)data;
	(void)tool;
	(void)distance;
}
static void tool_tilt(void *data, struct zwp_tablet_tool_v2 *tool,
					  wl_fixed_t tx, wl_fixed_t ty)
{
	WlTool *t = tool_of(hs_of(data), tool);
	if (!t)
		return;
	t->tilt_x = (float)wl_fixed_to_double(tx);
	t->tilt_y = (float)wl_fixed_to_double(ty);
}
static void tool_rotation(void *data, struct zwp_tablet_tool_v2 *tool,
						  wl_fixed_t degrees)
{
	(void)data;
	(void)tool;
	(void)degrees;
}
static void tool_slider(void *data, struct zwp_tablet_tool_v2 *tool,
						int32_t position)
{
	(void)data;
	(void)tool;
	(void)position;
}
static void tool_wheel(void *data, struct zwp_tablet_tool_v2 *tool,
					   wl_fixed_t degrees, int32_t clicks)
{
	(void)data;
	(void)tool;
	(void)degrees;
	(void)clicks;
}
/* The barrel's buttons by the kernel's codes. BTN_STYLUS3 and anything else
 * have no FnlPenFlags and act on nothing, as a mouse's side button. */
static void tool_button(void *data, struct zwp_tablet_tool_v2 *tool,
						uint32_t serial, uint32_t button, uint32_t state)
{
	struct BackendHostState *hs = hs_of(data);
	WlTool *t                   = tool_of(hs, tool);
	const int i = button == BTN_STYLUS ? 0 : button == BTN_STYLUS2 ? 1 : -1;
	if (!t || i < 0)
		return;
	const uint32_t f = i ? FNL_PEN_BARREL_2 : FNL_PEN_BARREL_1;
	hs->input_serial = serial;
	if (state == ZWP_TABLET_TOOL_V2_BUTTON_STATE_PRESSED) {
		t->held |= f;
		t->barrel_serial[i] = serial;
	} else {
		t->held &= ~f;
	}
}
/* The report's end, posted in its order: a move to another surface ends
 * the tool over the one it left before it begins over the next, and an
 * out comes after the releases the protocol puts ahead of it. */
static void tool_frame(void *data, struct zwp_tablet_tool_v2 *tool,
					   uint32_t time)
{
	struct BackendHostState *hs = hs_of(data);
	WlTool *t                   = tool_of(hs, tool);
	if (!t)
		return;
	if (t->in_pending) {
		App *to       = t->entering;
		t->in_pending = false;
		t->entering   = NULL;
		if (t->win) {
			loop_input_ms(t->win, time);
			tool_out(hs, t);
		}
		if (to) {
			loop_input_ms(to, time);
			tool_in(hs, t, to);
		}
	}
	if (t->win) {
		loop_input_ms(t->win, time);
		tool_post(hs, t, time);
		if (t->out_pending)
			tool_out(hs, t);
	}
	t->out_pending = false;
	t->moved       = false;
}
static const struct zwp_tablet_tool_v2_listener tool_listener = {
	.type              = tool_type,
	.hardware_serial   = tool_hardware_serial,
	.hardware_id_wacom = tool_hardware_id,
	.capability        = tool_capability,
	.done              = tool_done,
	.removed           = tool_removed,
	.proximity_in      = tool_proximity_in,
	.proximity_out     = tool_proximity_out,
	.down              = tool_down,
	.up                = tool_up,
	.motion            = tool_motion,
	.pressure          = tool_pressure_ev,
	.distance          = tool_distance,
	.tilt              = tool_tilt,
	.rotation          = tool_rotation,
	.slider            = tool_slider,
	.wheel             = tool_wheel,
	.button            = tool_button,
	.frame             = tool_frame,
};

/* A tablet says only what it is, which nothing here asks; it is kept to be
 * destroyed when it goes. */
static void tablet_name(void *data, struct zwp_tablet_v2 *tb, const char *n)
{
	(void)data;
	(void)tb;
	(void)n;
}
static void tablet_id(void *data, struct zwp_tablet_v2 *tb, uint32_t vid,
					  uint32_t pid)
{
	(void)data;
	(void)tb;
	(void)vid;
	(void)pid;
}
static void tablet_path(void *data, struct zwp_tablet_v2 *tb, const char *p)
{
	(void)data;
	(void)tb;
	(void)p;
}
static void tablet_done(void *data, struct zwp_tablet_v2 *tb)
{
	(void)data;
	(void)tb;
}
static void tablet_removed(void *data, struct zwp_tablet_v2 *tb)
{
	struct BackendHostState *hs = hs_of(data);
	for (int i = 0; hs && i < hs->tablet_n; i++)
		if (hs->tablets[i] == tb) {
			hs->tablets[i] = hs->tablets[--hs->tablet_n];
			break;
		}
	zwp_tablet_v2_destroy(tb);
}
/* Version 2's, never sent to the version 1 bound. */
static void tablet_bustype(void *data, struct zwp_tablet_v2 *tb, uint32_t bus)
{
	(void)data;
	(void)tb;
	(void)bus;
}
static const struct zwp_tablet_v2_listener tablet_listener = {
	.name    = tablet_name,
	.id      = tablet_id,
	.path    = tablet_path,
	.done    = tablet_done,
	.removed = tablet_removed,
	.bustype = tablet_bustype,
};

static void pad_part_destroy(struct wl_proxy *proxy, WlPadPartKind kind)
{
	switch (kind) {
	case WL_PAD_GROUP:
		zwp_tablet_pad_group_v2_destroy(
			(struct zwp_tablet_pad_group_v2 *)proxy);
		break;
	case WL_PAD_RING:
		zwp_tablet_pad_ring_v2_destroy((struct zwp_tablet_pad_ring_v2 *)proxy);
		break;
	case WL_PAD_STRIP:
		zwp_tablet_pad_strip_v2_destroy(
			(struct zwp_tablet_pad_strip_v2 *)proxy);
		break;
	}
}

/* Kept on the pad that offered it, to go with the pad; a pad that is not
 * followed, or is full, has it destroyed at once. */
static void pad_part_add(WlPad *pad, struct wl_proxy *proxy,
						 WlPadPartKind kind)
{
	if (!pad || pad->part_n >= WL_PAD_PARTS) {
		pad_part_destroy(proxy, kind);
		return;
	}
	pad->parts[pad->part_n].proxy = proxy;
	pad->parts[pad->part_n].kind  = kind;
	pad->part_n++;
}

static WlPad *pad_of(struct BackendHostState *hs,
					 const struct zwp_tablet_pad_v2 *pad)
{
	for (int i = 0; hs && i < hs->pad_n; i++)
		if (hs->pads[i].pad == pad)
			return &hs->pads[i];
	return NULL;
}

static WlPad *pad_of_group(struct BackendHostState *hs,
						   const struct zwp_tablet_pad_group_v2 *g)
{
	for (int i = 0; hs && i < hs->pad_n; i++)
		for (int j = 0; j < hs->pads[i].part_n; j++)
			if (hs->pads[i].parts[j].kind == WL_PAD_GROUP &&
				hs->pads[i].parts[j].proxy == (const struct wl_proxy *)g)
				return &hs->pads[i];
	return NULL;
}

/* The pad gone: what it offered first, the rings and strips before the
 * groups they came from, as the protocol asks, and then the pad. */
static void pad_forget(struct BackendHostState *hs, int i)
{
	WlPad *pad = &hs->pads[i];
	while (pad->part_n > 0) {
		pad->part_n--;
		pad_part_destroy(pad->parts[pad->part_n].proxy,
						 pad->parts[pad->part_n].kind);
	}
	zwp_tablet_pad_v2_destroy(pad->pad);
	hs->pads[i] = hs->pads[--hs->pad_n];
}

static void group_buttons(void *data, struct zwp_tablet_pad_group_v2 *g,
						  struct wl_array *buttons)
{
	(void)data;
	(void)g;
	(void)buttons;
}
static void group_ring(void *data, struct zwp_tablet_pad_group_v2 *g,
					   struct zwp_tablet_pad_ring_v2 *ring)
{
	pad_part_add(pad_of_group(hs_of(data), g), (struct wl_proxy *)ring,
				 WL_PAD_RING);
}
static void group_strip(void *data, struct zwp_tablet_pad_group_v2 *g,
						struct zwp_tablet_pad_strip_v2 *strip)
{
	pad_part_add(pad_of_group(hs_of(data), g), (struct wl_proxy *)strip,
				 WL_PAD_STRIP);
}
static void group_modes(void *data, struct zwp_tablet_pad_group_v2 *g,
						uint32_t modes)
{
	(void)data;
	(void)g;
	(void)modes;
}
static void group_done(void *data, struct zwp_tablet_pad_group_v2 *g)
{
	(void)data;
	(void)g;
}
static void group_mode_switch(void *data, struct zwp_tablet_pad_group_v2 *g,
							  uint32_t time, uint32_t serial, uint32_t mode)
{
	(void)data;
	(void)g;
	(void)time;
	(void)serial;
	(void)mode;
}
/* Version 2's, never sent to the version 1 bound; destroyed should one
 * come, since it is the client's to destroy. */
static void group_dial(void *data, struct zwp_tablet_pad_group_v2 *g,
					   struct zwp_tablet_pad_dial_v2 *dial)
{
	(void)data;
	(void)g;
	zwp_tablet_pad_dial_v2_destroy(dial);
}
static const struct zwp_tablet_pad_group_v2_listener group_listener = {
	.buttons     = group_buttons,
	.ring        = group_ring,
	.strip       = group_strip,
	.modes       = group_modes,
	.done        = group_done,
	.mode_switch = group_mode_switch,
	.dial        = group_dial,
};

static void pad_group(void *data, struct zwp_tablet_pad_v2 *pad,
					  struct zwp_tablet_pad_group_v2 *g)
{
	WlPad *p = pad_of(hs_of(data), pad);
	if (!p || p->part_n >= WL_PAD_PARTS) {
		zwp_tablet_pad_group_v2_destroy(g);
		return;
	}
	/* Its rings and strips are told through it, and kept on this pad. */
	zwp_tablet_pad_group_v2_add_listener(g, &group_listener, data);
	pad_part_add(p, (struct wl_proxy *)g, WL_PAD_GROUP);
}
static void pad_path(void *data, struct zwp_tablet_pad_v2 *pad, const char *p)
{
	(void)data;
	(void)pad;
	(void)p;
}
static void pad_buttons(void *data, struct zwp_tablet_pad_v2 *pad, uint32_t n)
{
	(void)data;
	(void)pad;
	(void)n;
}
static void pad_done(void *data, struct zwp_tablet_pad_v2 *pad)
{
	(void)data;
	(void)pad;
}
static void pad_button(void *data, struct zwp_tablet_pad_v2 *pad,
					   uint32_t time, uint32_t button, uint32_t state)
{
	(void)data;
	(void)pad;
	(void)time;
	(void)button;
	(void)state;
}
static void pad_enter(void *data, struct zwp_tablet_pad_v2 *pad,
					  uint32_t serial, struct zwp_tablet_v2 *tablet,
					  struct wl_surface *s)
{
	(void)data;
	(void)pad;
	(void)serial;
	(void)tablet;
	(void)s;
}
static void pad_leave(void *data, struct zwp_tablet_pad_v2 *pad,
					  uint32_t serial, struct wl_surface *s)
{
	(void)data;
	(void)pad;
	(void)serial;
	(void)s;
}
static void pad_removed(void *data, struct zwp_tablet_pad_v2 *pad)
{
	struct BackendHostState *hs = hs_of(data);
	for (int i = 0; hs && i < hs->pad_n; i++)
		if (hs->pads[i].pad == pad) {
			pad_forget(hs, i);
			return;
		}
	zwp_tablet_pad_v2_destroy(pad);
}
static const struct zwp_tablet_pad_v2_listener pad_listener = {
	.group   = pad_group,
	.path    = pad_path,
	.buttons = pad_buttons,
	.done    = pad_done,
	.button  = pad_button,
	.enter   = pad_enter,
	.leave   = pad_leave,
	.removed = pad_removed,
};

/* Each object the tablet seat offers is the client's to destroy, followed
 * or not: one past its slots is destroyed as it arrives. */
static void tseat_tablet_added(void *data, struct zwp_tablet_seat_v2 *seat,
							   struct zwp_tablet_v2 *tb)
{
	(void)seat;
	struct BackendHostState *hs = hs_of(data);
	if (!hs || hs->tablet_n >= WL_TABLETS) {
		zwp_tablet_v2_destroy(tb);
		return;
	}
	hs->tablets[hs->tablet_n++] = tb;
	zwp_tablet_v2_add_listener(tb, &tablet_listener, data);
}
static void tseat_tool_added(void *data, struct zwp_tablet_seat_v2 *seat,
							 struct zwp_tablet_tool_v2 *tool)
{
	(void)seat;
	struct BackendHostState *hs = hs_of(data);
	WlTool *t                   = NULL;
	for (int i = 0; hs && !t && i < WL_TABLET_TOOLS; i++)
		if (!hs->tools[i].tool)
			t = &hs->tools[i];
	if (!t) {
		zwp_tablet_tool_v2_destroy(tool);
		return;
	}
	*t = (WlTool){ .tool = tool };
	zwp_tablet_tool_v2_add_listener(tool, &tool_listener, data);
}
static void tseat_pad_added(void *data, struct zwp_tablet_seat_v2 *seat,
							struct zwp_tablet_pad_v2 *pad)
{
	(void)seat;
	struct BackendHostState *hs = hs_of(data);
	if (!hs || hs->pad_n >= WL_TABLET_PADS) {
		zwp_tablet_pad_v2_destroy(pad);
		return;
	}
	hs->pads[hs->pad_n++] = (WlPad){ .pad = pad };
	zwp_tablet_pad_v2_add_listener(pad, &pad_listener, data);
}
static const struct zwp_tablet_seat_v2_listener tablet_seat_listener = {
	.tablet_added = tseat_tablet_added,
	.tool_added   = tseat_tool_added,
	.pad_added    = tseat_pad_added,
};

/* Everything tablet-v2 made, given back: the seat it was made for went, or
 * its manager, or the host closes. A tool over a window is ended first, as
 * leaving proximity ends it. What the tablet seat offered outlives it in
 * the protocol, so each goes on its own. */
static void tablets_drop(struct BackendHostState *hs)
{
	for (int i = 0; i < WL_TABLET_TOOLS; i++)
		if (hs->tools[i].tool)
			tool_forget(hs, &hs->tools[i]);
	while (hs->pad_n > 0)
		pad_forget(hs, hs->pad_n - 1);
	for (int i = 0; i < hs->tablet_n; i++)
		zwp_tablet_v2_destroy(hs->tablets[i]);
	hs->tablet_n = 0;
	if (hs->tablet_seat) {
		zwp_tablet_seat_v2_destroy(hs->tablet_seat);
		hs->tablet_seat = NULL;
	}
}

/* ---- the input method ------------------------------------------------------
 *
 * zwp_text_input_v3, for what keymap.c cannot do: Compose sequences and the
 * input methods a CJK layout is typed through. It never overlaps the key
 * path: a key it consumes is not delivered as wl_keyboard.key at all.
 * Enabled only while text entry is on *and* this surface has its focus --
 * left on for a game, it would be composing the movement keys. */

/* FNL_NO_INPUT_METHOD in the environment, set and not "0", leaves it
 * unbound, and text is then typed as it is on a compositor that has none:
 * through keymap.c's own composer. A diagnostic, as FNL_ECHO_EVENTS is --
 * the one way to type through that composer on a desktop whose compositor
 * always has an input method. */
static bool ti_refused(void)
{
	const char *v = getenv("FNL_NO_INPUT_METHOD");
	return v && v[0] && !(v[0] == '0' && !v[1]);
}

static void ti_drop(struct BackendHostState *hs)
{
	hs->ti_has_commit = false;
	hs->ti_commit[0] = hs->ti_preedit[0] = '\0';
}

/* Cut on a character boundary if it must be. NULL is the protocol's none. */
static void ti_keep(char *dst, size_t size, const char *text)
{
	const size_t len = text ? strlen(text) : 0;
	const size_t n   = text ? utf8_fit(text, len, size) : 0;
	if (n)
		memcpy(dst, text, n);
	dst[n] = '\0';
	/* Fixed buffers, for -fanalyzer's sake (CLAUDE.md), but not a silent
	 * cut: text-input-v3 sets no bound on the strings. */
	if (n < len)
		fnl_log(FNL_LOG_WARN,
				"the input method's text is %zu bytes; %zu were kept", len,
				n);
}

/* One text input, made from the seat: enabled while the window its focus is
 * on, by the compositor's word (ti_window), has asked for text. The window
 * it was enabled for is remembered, so the composition it held is wiped from
 * *that* window when it ends, whichever window ends it. */
static void ti_apply(struct BackendHostState *hs)
{
	if (!hs || !hs->ti)
		return;
	App *want     = hs->ti_window;
	const bool on = want && app_text_input(want);

	/* Another window's with no leave between: its composition ends with it,
	 * and the input is enabled again, which resets what was said for that one.
	 * Not for the caret's own moves, where the window is the same. */
	if (on && hs->ti_enabled && hs->ti_enabled_for &&
		hs->ti_enabled_for != want) {
		zwp_text_input_v3_disable(hs->ti);
		zwp_text_input_v3_commit(hs->ti);
		hs->ti_enabled = false;
		ti_drop(hs);
		app_compose_set(hs->ti_enabled_for, NULL);
		hs->ti_enabled_for = NULL;
	}
	if (on && !hs->ti_enabled) {
		/* enable resets everything said before it, so the content type goes
		 * with the first one and the rectangle goes every time. */
		zwp_text_input_v3_enable(hs->ti);
		zwp_text_input_v3_set_content_type(
			hs->ti, ZWP_TEXT_INPUT_V3_CONTENT_HINT_NONE,
			ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NORMAL);
		/* The fallback's held accent is the input method's business from
		 * here. On the way in only: this runs again for every caret move,
		 * and an accent the input method passed through must outlive
		 * those. */
		want->backend_state->compose.dead = 0;
	}
	if (on) {
		/* The caret in surface space: window points plus the grab ring. A
		 * caller that never said gets the window's corner. */
		int x, y, w, h;
		if (!app_text_rect(want, &x, &y, &w, &h)) {
			x = y = 0;
			w = h = 1;
		}
		const int m = deco_margin(want, want->is_fullscreen);
		zwp_text_input_v3_set_cursor_rectangle(hs->ti, x + m, y + m, w, h);
		zwp_text_input_v3_commit(hs->ti);
		hs->ti_enabled     = true;
		hs->ti_enabled_for = want;
	} else if (hs->ti_enabled) {
		zwp_text_input_v3_disable(hs->ti);
		zwp_text_input_v3_commit(hs->ti);
		hs->ti_enabled = false;
		ti_drop(hs);
		if (hs->ti_enabled_for)
			app_compose_set(hs->ti_enabled_for, NULL);
		hs->ti_enabled_for = NULL;
	}
}

static void ti_enter(void *data, struct zwp_text_input_v3 *ti,
					 struct wl_surface *s)
{
	(void)ti;
	struct BackendHostState *hs = hs_of(data);
	if (!hs)
		return;
	hs->ti_window = win_for_surface(hs, s);
	ti_apply(hs);
}
static void ti_leave(void *data, struct zwp_text_input_v3 *ti,
					 struct wl_surface *s)
{
	(void)ti;
	(void)s;
	struct BackendHostState *hs = hs_of(data);
	if (!hs)
		return;
	hs->ti_window = NULL;
	ti_apply(hs);
}
static void ti_preedit(void *data, struct zwp_text_input_v3 *ti,
					   const char *text, int32_t begin, int32_t end)
{
	(void)ti;
	(void)begin;
	(void)end;
	struct BackendHostState *hs = hs_of(data);
	if (!hs)
		return;
	ti_keep(hs->ti_preedit, sizeof hs->ti_preedit, text);
}
static void ti_commit_string(void *data, struct zwp_text_input_v3 *ti,
							 const char *text)
{
	(void)ti;
	struct BackendHostState *hs = hs_of(data);
	if (!hs)
		return;
	ti_keep(hs->ti_commit, sizeof hs->ti_commit, text);
	hs->ti_has_commit = text != NULL;
}
/* Never asked for: it deletes around a caret this client has not described,
 * since set_surrounding_text is never sent. */
static void ti_delete(void *data, struct zwp_text_input_v3 *ti, uint32_t before,
					  uint32_t after)
{
	(void)data;
	(void)ti;
	(void)before;
	(void)after;
}

/* In the protocol's order: the commit is typed, then the composition becomes
 * whatever this round said, which may be nothing. The transaction is the
 * window's it was enabled for, and goes nowhere if that window has gone. */
static void ti_done(void *data, struct zwp_text_input_v3 *ti, uint32_t serial)
{
	(void)ti;
	(void)serial;
	struct BackendHostState *hs = hs_of(data);
	if (!hs)
		return;
	/* One already on its way when composing was switched off. */
	if (!hs->ti_enabled) {
		ti_drop(hs);
		return;
	}
	App *a = hs->ti_enabled_for;
	if (!a) {
		ti_drop(hs);
		return;
	}
	if (hs->ti_has_commit)
		app_text_utf8(a, hs->ti_commit);
	app_compose_set(a, hs->ti_preedit);
	ti_drop(hs);
}
static const struct zwp_text_input_v3_listener text_input_listener = {
	.enter                   = ti_enter,
	.leave                   = ti_leave,
	.preedit_string          = ti_preedit,
	.commit_string           = ti_commit_string,
	.delete_surrounding_text = ti_delete,
	.done                    = ti_done,
};

static void wl_text_input_changed(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (!hs)
		return;
	ti_apply(hs);
	if (!app_text_input(a)) {
		a->backend_state->compose.dead = 0;
		app_compose_set(a, NULL);
	}
}

/* ---- the clipboard --------------------------------------------------------
 *
 * wl_data_device's selection, text only, and none of its drag and drop.
 * CLIP_MIME is in order of preference, best last.
 *
 * Offering is a promise to write the string down a pipe when asked, so it is
 * kept for as long as the offer stands (ClipText); asking reads a pipe. Both
 * pipes are in the set and take one write or one read a turn, because the
 * pump does not wait on other programs. */
static const char *const CLIP_MIME[] = { NULL, "text/plain", "UTF8_STRING",
										 "text/plain;charset=utf-8" };
#define CLIP_KINDS ((int)(sizeof CLIP_MIME / sizeof CLIP_MIME[0]))
#define CLIP_KIND_PLAIN 1 /* the one that does not say its encoding */
#define CLIP_CHUNK ((size_t)65536)

/* The paste's pipe out of the set and closed: at its end, or given
 * up. The owner then sees its write fail, which is how it learns. */
static void clip_close(struct BackendHostState *hs)
{
	if (hs->clip_fd >= 0) {
		loop_del(&hs->loop, hs->clip_fd);
		close(hs->clip_fd);
		hs->clip_fd = -1;
	}
}

/* A paste in flight given up unanswered: another answer is on its way. */
static void clip_drop(struct BackendHostState *hs)
{
	if (hs->clip_fd < 0)
		return;
	clip_close(hs);
	clip_in_free(&hs->clip);
	hs->clip_waiter = NULL;
}

/* The answer to every window that asked and was not answered while one paste
 * was coming. The buffer changes hands to one of them elsewhere; the rest get
 * a copy, because a request from a second window is that window's answer too
 * (fenestal.h: a request is always answered). */
static void clip_answer_all(struct BackendHostState *hs, const char *text,
							size_t len)
{
	for (App *w = hs->open_list; w; w = w->backend_state->open_next)
		if (w->backend_state->clip_waiting) {
			w->backend_state->clip_waiting = false;
			app_clipboard_deliver(w, text, len);
		}
}

/* Whether what arrived is UTF-8, which "text/plain" does not say: the STRING
 * of an X11 program is Latin-1, and mutter hands it on under that name byte
 * for byte. */
static bool clip_is_utf8(ClipIn *c)
{
	if (!c->buf)
		return true;
	c->buf[c->len]  = '\0'; /* in the room clip_in_room() keeps for it */
	const char *end = c->buf + c->len;
	for (const char *s = c->buf; s < end;) {
		uint32_t cp;
		bool ok;
		s = utf8_decode(s, &cp, &ok);
		if (!ok)
			return false;
	}
	return true;
}

/* `whole` is whether all of it arrived: a paste cut short may end inside a
 * character, and is reported as no text, as one in another encoding is --
 * what the caller is promised is UTF-8. The answer is every waiting
 * window's: the waiter's buffer changes hands, a copy to each other that
 * asked while it was coming. */
static void clip_finish(struct BackendHostState *hs, bool whole)
{
	clip_close(hs);
	if (!hs->clip_waiter) {
		clip_in_free(&hs->clip);
		clip_answer_all(hs, NULL, 0);
		return;
	}
	if (whole && hs->clip_kind == CLIP_KIND_PLAIN && !clip_is_utf8(&hs->clip)) {
		fnl_log(FNL_LOG_INFO, "the clipboard is offered as text/plain alone "
							  "and is not UTF-8; pasted as no text");
		whole = false;
	}
	for (App *w = hs->open_list; w; w = w->backend_state->open_next)
		if (w != hs->clip_waiter && w->backend_state->clip_waiting) {
			w->backend_state->clip_waiting = false;
			app_clipboard_deliver(w,
								  whole ? hs->clip.buf : NULL,
								  whole ? hs->clip.len : 0);
		}
	hs->clip_waiter->backend_state->clip_waiting = false;
	clip_in_finish(hs->clip_waiter, &hs->clip, whole);
	hs->clip_waiter = NULL;
}

/* One read a turn, straight into the buffer the answer is handed over in. The
 * set is level-triggered, so what this leaves brings the pump back; it
 * never loops on another program's descriptor, and -fanalyzer loses a buffer
 * grown inside a loop. */
static void clip_readable(struct BackendHostState *hs)
{
	if (!clip_in_room(&hs->clip, CLIP_CHUNK)) {
		clip_finish(hs, false);
		return;
	}
	const ssize_t n =
		read(hs->clip_fd, hs->clip.buf + hs->clip.len, CLIP_CHUNK);
	if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
		return;
	if (n > 0) {
		if (!clip_in_grew(&hs->clip, (size_t)n))
			clip_finish(hs, false);
		return;
	}
	clip_finish(hs, n == 0);
}

/* Any window may ask: the selection is the program's, and the answer is the
 * asking window's. */
static void wl_clipboard_request(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (!hs)
		return;
	/* This window's answer is owed from here, whichever way it comes: at
	 * once where our own selection answers, otherwise from the paste's
	 * finish (clip_finish()). A second window asking while one is in flight
	 * is answered then too, and does not replace the first. */
	a->backend_state->clip_waiting = true;
	/* Our own selection is answered from the string: asked for the long way,
	 * this pump would wait on a pipe only it can write to. So is one set and
	 * not yet answered, whose offer_sel is the one before (clip_sync). The
	 * string is the window's that set it, which need not be this one. Before
	 * the test for a paste in flight: that one is the owner before this
	 * selection was set, and its text is no answer to a request made since. It
	 * is dropped unanswered, as requests share one answer (fenestal.h) and
	 * this is it. */
	const ClipText *own = hs->clip_text;
	if (own && (hs->clip_sync || (hs->offer_sel && hs->offer_sel_ours))) {
		clip_drop(hs);
		/* Every window waiting for the paste given up is answered with the
		 * copy's string too: the question changed under it. */
		clip_answer_all(hs, own->text, own->len);
		return;
	}
	if (hs->clip_fd >= 0) {
		if (hs->clip_sel == hs->sel_gen)
			return; /* one already on its way answers every waiter */
		/* Of another selection than the one in force: another program has
		 * copied since, and a request made now is for that. */
		clip_drop(hs);
	}

	int fds[2];
	if (!hs->offer_sel || !hs->offer_sel_kind || pipe2(fds, O_CLOEXEC) < 0) {
		clip_answer_all(hs, NULL, 0);
		return;
	}
	/* Our end only: the write end is the owner's, and it expects to block. */
	fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);

	wl_data_offer_receive(hs->offer_sel, CLIP_MIME[hs->offer_sel_kind], fds[1]);
	/* Ours has to close, or end of file never comes. */
	close(fds[1]);

	if (!loop_add(&hs->loop, fds[0])) {
		close(fds[0]);
		clip_answer_all(hs, NULL, 0);
		return;
	}
	hs->clip_fd     = fds[0];
	hs->clip_kind   = hs->offer_sel_kind;
	hs->clip_sel    = hs->sel_gen;
	hs->clip_waiter = a;
	clip_in_begin(&hs->clip);
}

/* ---- a copy handed over ---------------------------------------------------
 *
 * The pipe is the reader's: it made it, may hold both ends, and keeps the
 * write end it gave away. Nothing of it can be relied on -- not that it stays
 * as it was set, nor that room seen is still there -- and a write that waits
 * on it would hold the pump for as long as the reader likes. */

static void clip_text_drop(ClipText *t)
{
	if (!t || --t->refs > 0)
		return;
	free(t->text);
	t->text = NULL;
	t->len  = 0;
}

/* The string the window has just copied, made the selection's. */
static void clip_text_take(struct BackendHostState *hs, App *a)
{
	clip_text_drop(hs->clip_text);
	hs->clip_text = NULL;
	for (int i = 0; i < CLIP_OUT_MAX + 1 && !hs->clip_text; i++)
		if (!hs->clip_texts[i].text)
			hs->clip_text = &hs->clip_texts[i];
	FNL_ASSERT(hs->clip_text);
	*hs->clip_text  = (ClipText){ a->clip_out, a->clip_out_len, 1 };
	a->clip_out     = NULL;
	a->clip_out_len = 0;
}

/* The reader's write end made one this program decides over, or -1 for what
 * is no pipe. O_NONBLOCK is not the descriptor's but the open file
 * description's, which the reader shares: cleared there between the fcntl()
 * and the write, the write sleeps. So the pipe is opened again, by the name
 * the kernel has for it, for a description of our own. `shared` where the
 * system gives none -- FreeBSD's /dev/fd only duplicates, and another
 * account's pipe cannot be opened -- and then clip_put() writes no more than
 * there was just room for. Anything else than a pipe is refused: a file may
 * be on a file system the reader serves itself, whose every call waits for
 * it. Takes `fd`. */
static int clip_own_end(int fd, bool *shared)
{
	*shared = true;
#if defined(F_GETPIPE_SZ)
	if (fcntl(fd, F_GETPIPE_SZ) < 0) {
		close(fd);
		return -1;
	}
	/* Only where the link says it has no path: by a path it is a FIFO, whose
	 * file system the open would ask. */
	char name[32], what[8] = "";
	snprintf(name, sizeof name, "/proc/self/fd/%d", fd);
	if (readlink(name, what, sizeof what - 1) > 0 &&
		strncmp(what, "pipe:", 5) == 0) {
		const int own = open(name, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
		if (own >= 0) {
			close(fd);
			*shared = false;
			return own;
		}
	}
#else
	struct stat st;
	if (fstat(fd, &st) < 0 || !S_ISFIFO(st.st_mode)) {
		close(fd);
		return -1;
	}
#endif
	return fd;
}

/* One write of what is left, which takes what the pipe has room for; false
 * once the reader has gone. That raises SIGPIPE, whose default ends the
 * process, so the signal is blocked for the write and collected before the
 * mask goes back -- which leaves the host's own handling of SIGPIPE alone. */
static bool clip_put(ClipOut *o)
{
	size_t n = o->text->len - o->at;
	if (o->shared) {
		/* A pipe that polls writable takes PIPE_BUF whole. */
		struct pollfd pf = { .fd = o->fd, .events = POLLOUT };
		if (poll(&pf, 1, 0) <= 0)
			return true;
		fcntl(o->fd, F_SETFL, fcntl(o->fd, F_GETFL) | O_NONBLOCK);
		if (n > PIPE_BUF)
			n = PIPE_BUF;
	}
	sigset_t only_pipe, before;
	sigemptyset(&only_pipe);
	sigaddset(&only_pipe, SIGPIPE);
	pthread_sigmask(SIG_BLOCK, &only_pipe, &before);

	const ssize_t w = write(o->fd, o->text->text + o->at, n);
	const int e     = errno;

	if (!sigismember(&before, SIGPIPE)) {
		const struct timespec now = { 0, 0 };
		sigtimedwait(&only_pipe, NULL, &now);
	}
	pthread_sigmask(SIG_SETMASK, &before, NULL);
	if (w < 0)
		return e == EINTR || e == EAGAIN || e == EWOULDBLOCK;
	o->at += (size_t)w;
	return true;
}

static void clip_out_end(struct BackendHostState *hs, ClipOut *o)
{
	/* Out of the set by hand: a description the reader shares outlives the
	 * close, and epoll would go on reporting it. */
	loop_del(&hs->loop, o->fd);
	close(o->fd);
	clip_text_drop(o->text);
	o->text = NULL;
}

/* A reader asks. Most strings fit in the pipe and are gone at once; what does
 * not waits in a slot for room. With none free the one nearest to being given
 * up is, so that readers that only hold on cannot keep others out. */
static void clip_hand_over(struct BackendHostState *hs, int fd)
{
	ClipOut o = { .text = hs->clip_text,
				  .end  = now_seconds() + CLIP_TOTAL_S };
	o.deadline = clip_next(o.end);
	o.fd       = clip_own_end(fd, &o.shared);
	if (o.fd < 0) {
		if (!hs->clip_refused_said) {
			hs->clip_refused_said = true;
			fnl_log(FNL_LOG_INFO, "a program asked for the clipboard by "
								  "something that is no pipe, and was given "
								  "nothing");
		}
		return;
	}
	if ((o.text->len > 0 && !clip_put(&o)) || o.at == o.text->len) {
		close(o.fd);
		return;
	}
	ClipOut *to = NULL;
	for (int i = 0; i < CLIP_OUT_MAX; i++) {
		ClipOut *s = &hs->clip_outs[i];
		if (!s->text) {
			to = s;
			break;
		}
		if (!to || s->deadline < to->deadline)
			to = s;
	}
	if (to->text)
		clip_out_end(hs, to);
	if (!loop_watch_mask(&hs->loop, o.fd, LOOP_OUT, true)) {
		close(o.fd);
		return;
	}
	o.text->refs++;
	*to = o;
}

/* Whether a wait's descriptor is a reader's, which then has room. */
static bool clip_out_hit(struct BackendHostState *hs, int fd)
{
	for (int i = 0; i < CLIP_OUT_MAX; i++)
		if (hs->clip_outs[i].text && hs->clip_outs[i].fd == fd) {
			hs->clip_outs[i].ready = true;
			return true;
		}
	return false;
}

/* One write to each reader with room, and each given up that has taken
 * nothing for a paste's own patience: what it took is then all it has. */
static void clip_outs_run(struct BackendHostState *hs)
{
	for (int i = 0; i < CLIP_OUT_MAX; i++) {
		ClipOut *o = &hs->clip_outs[i];
		if (!o->text)
			continue;
		if (o->ready) {
			const size_t was = o->at;
			o->ready         = false;
			if (!clip_put(o) || o->at == o->text->len) {
				clip_out_end(hs, o);
				continue;
			}
			if (o->at != was)
				o->deadline = clip_next(o->end);
		}
		if (now_seconds() >= o->deadline)
			clip_out_end(hs, o);
	}
}

/* When the next transfer is given up, either way; -1 for none. */
static double clip_due(const struct BackendHostState *hs)
{
	double due = hs->clip_fd >= 0 ? hs->clip.deadline : -1.0;
	for (int i = 0; i < CLIP_OUT_MAX; i++) {
		const ClipOut *o = &hs->clip_outs[i];
		if (o->text && (due < 0.0 || o->deadline < due))
			due = o->deadline;
	}
	return due;
}

static void source_target(void *d, struct wl_data_source *s, const char *mime)
{
	(void)d;
	(void)s;
	(void)mime;
}
/* The reader is another program. */
static void source_send(void *data, struct wl_data_source *s, const char *mime,
						int32_t fd)
{
	(void)s;
	(void)mime;
	struct BackendHostState *hs = hs_of(data);
	if (hs && hs->clip_text)
		clip_hand_over(hs, fd);
	else
		close(fd);
}
/* Somebody else copied, and this offer is over: its string goes with it, or
 * a password copied here would stay in memory for as long as the window. */
static void source_cancelled(void *data, struct wl_data_source *s)
{
	struct BackendHostState *hs = hs_of(data);
	if (hs && hs->clip_source == s) {
		hs->clip_source = NULL;
		hs->clip_owner  = NULL;
		clip_text_drop(hs->clip_text);
		hs->clip_text = NULL;
	}
	wl_data_source_destroy(s);
}
#if defined(WL_DATA_SOURCE_DND_DROP_PERFORMED_SINCE_VERSION)
static void source_dnd(void *d, struct wl_data_source *s)
{
	(void)d;
	(void)s;
}
static void source_action(void *d, struct wl_data_source *s, uint32_t action)
{
	(void)d;
	(void)s;
	(void)action;
}
#endif
static const struct wl_data_source_listener source_listener = {
	.target    = source_target,
	.send      = source_send,
	.cancelled = source_cancelled,
#if defined(WL_DATA_SOURCE_DND_DROP_PERFORMED_SINCE_VERSION)
	.dnd_drop_performed = source_dnd,
	.dnd_finished       = source_dnd,
	.action             = source_action,
#endif
};

/* The compositor has taken the set, and sent the selection event it caused
 * ahead of this: offer_sel is the selection in force again. */
static void clip_sync_done(void *data, struct wl_callback *cb, uint32_t t)
{
	(void)t;
	struct BackendHostState *hs = hs_of(data);
	if (hs)
		hs->clip_sync = NULL;
	wl_callback_destroy(cb);
}
static const struct wl_callback_listener clip_sync_listener = {
	.done = clip_sync_done,
};

static void wl_clipboard_set(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (!hs || !hs->ddm || !hs->dd)
		return;
	struct wl_data_source *src =
		wl_data_device_manager_create_data_source(hs->ddm);
	if (!src)
		return;
	wl_data_source_add_listener(src, &source_listener, a->host);
	for (int k = CLIP_KINDS - 1; k >= 1; k--)
		wl_data_source_offer(src, CLIP_MIME[k]);
	wl_data_source_offer(src, hs->clip_marker);
	wl_data_device_set_selection(hs->dd, src, hs->input_serial);
	/* A paste asked before the compositor has taken this -- a copy and a
	 * paste in one turn, which core promises pastes the copy -- would ask
	 * the owner before. Answered from the string until a sync says the
	 * set is taken, and no longer: having asked is not owning, and a set
	 * the compositor refuses leaves the selection where it was. One sync
	 * at a time; the one it replaces is destroyed unanswered. */
	if (hs->clip_sync)
		wl_callback_destroy(hs->clip_sync);
	hs->clip_sync = wl_display_sync(hs->display);
	if (hs->clip_sync)
		wl_callback_add_listener(hs->clip_sync, &clip_sync_listener, a->host);
	/* The one it replaces is destroyed here rather than left for its
	 * cancelled event, which is then never sent for it. */
	if (hs->clip_source)
		wl_data_source_destroy(hs->clip_source);
	hs->clip_source = src;
	hs->clip_owner  = a;
	clip_text_take(hs, a);
}

static void offer_mime(void *data, struct wl_data_offer *o, const char *mime)
{
	struct BackendHostState *hs = hs_of(data);
	if (!hs || o != hs->offer_new)
		return;
	if (!strcmp(mime, hs->clip_marker))
		hs->offer_new_ours = true;
	for (int k = 1; k < CLIP_KINDS; k++)
		if (k > hs->offer_new_kind && !strcmp(mime, CLIP_MIME[k]))
			hs->offer_new_kind = k;
}
#if defined(WL_DATA_OFFER_SOURCE_ACTIONS_SINCE_VERSION)
static void offer_action(void *d, struct wl_data_offer *o, uint32_t actions)
{
	(void)d;
	(void)o;
	(void)actions;
}
#endif
static const struct wl_data_offer_listener offer_listener = {
	.offer = offer_mime,
#if defined(WL_DATA_OFFER_SOURCE_ACTIONS_SINCE_VERSION)
	.source_actions = offer_action,
	.action         = offer_action,
#endif
};

static void dd_data_offer(void *data, struct wl_data_device *dd,
						  struct wl_data_offer *offer)
{
	(void)dd;
	struct BackendHostState *hs = hs_of(data);
	if (!hs)
		return;
	/* One that was described and then never named as anything. */
	if (hs->offer_new)
		wl_data_offer_destroy(hs->offer_new);
	hs->offer_new      = offer;
	hs->offer_new_kind = 0;
	hs->offer_new_ours = false;
	wl_data_offer_add_listener(offer, &offer_listener, data);
}
/* A drag's offer. Nothing is accepted, so it is let go at once. */
static void dd_enter(void *data, struct wl_data_device *dd, uint32_t serial,
					 struct wl_surface *s, wl_fixed_t x, wl_fixed_t y,
					 struct wl_data_offer *offer)
{
	(void)dd;
	(void)serial;
	(void)s;
	(void)x;
	(void)y;
	struct BackendHostState *hs = hs_of(data);
	/* One that is the selection too, which the protocol rules out and nothing
	 * enforces, is dd_selection()'s to let go. */
	if (!hs || !offer || offer == hs->offer_sel)
		return;
	if (hs->offer_new == offer)
		hs->offer_new = NULL;
	wl_data_offer_destroy(offer);
}
static void dd_leave(void *d, struct wl_data_device *dd)
{
	(void)d;
	(void)dd;
}
static void dd_motion(void *d, struct wl_data_device *dd, uint32_t t,
					  wl_fixed_t x, wl_fixed_t y)
{
	(void)d;
	(void)dd;
	(void)t;
	(void)x;
	(void)y;
}
static void dd_drop(void *d, struct wl_data_device *dd)
{
	(void)d;
	(void)dd;
}
static void dd_selection(void *data, struct wl_data_device *dd,
						 struct wl_data_offer *offer)
{
	(void)dd;
	struct BackendHostState *hs = hs_of(data);
	if (!hs)
		return;
	if (hs->offer_sel && hs->offer_sel != offer)
		wl_data_offer_destroy(hs->offer_sel);
	hs->sel_gen++;
	hs->offer_sel      = offer;
	hs->offer_sel_kind = 0;
	hs->offer_sel_ours = false;
	if (offer && offer == hs->offer_new) {
		hs->offer_sel_kind = hs->offer_new_kind;
		hs->offer_sel_ours = hs->offer_new_ours;
		hs->offer_new      = NULL;
	}
}
static const struct wl_data_device_listener data_device_listener = {
	.data_offer = dd_data_offer,
	.enter      = dd_enter,
	.leave      = dd_leave,
	.motion     = dd_motion,
	.drop       = dd_drop,
	.selection  = dd_selection,
};

/* The per-seat objects that need a seat and a manager both. Globals arrive in
 * no promised order, so this is asked after each -- from registry_global()
 * as the managers arrive, and from wl_window_open() once the seat's
 * capabilities have been read. */
static void seat_extras(struct Host *h)
{
	struct BackendHostState *hs = h ? h->backend_host : NULL;
	if (!hs || !hs->seat)
		return;
	/* A proxy the compositor would not make is left NULL: the next call --
	 * each global's arrival asks again -- tries once more, and there is
	 * nothing to add a listener to meanwhile. */
	if (hs->ddm && !hs->dd) {
		hs->dd = wl_data_device_manager_get_data_device(hs->ddm, hs->seat);
		if (hs->dd)
			wl_data_device_add_listener(hs->dd, &data_device_listener, h);
	}
	if (hs->ti_manager && !hs->ti) {
		hs->ti =
			zwp_text_input_manager_v3_get_text_input(hs->ti_manager, hs->seat);
		if (hs->ti)
			zwp_text_input_v3_add_listener(hs->ti, &text_input_listener, h);
	}
	if (hs->tablet_manager && !hs->tablet_seat) {
		hs->tablet_seat =
			zwp_tablet_manager_v2_get_tablet_seat(hs->tablet_manager, hs->seat);
		if (hs->tablet_seat)
			zwp_tablet_seat_v2_add_listener(hs->tablet_seat,
											&tablet_seat_listener, h);
	}
	/* The manager may arrive after the seat has reported its pointer, when
	 * seat_caps()' branch has already been passed. */
	if (hs->pointer && hs->cursor_shape_manager && !hs->cursor_device) {
		hs->cursor_device = wp_cursor_shape_manager_v1_get_pointer(
			hs->cursor_shape_manager, hs->pointer);
		/* A capture taken before this device existed asked for HIDDEN and
		 * was refused: the window the pointer is in decides again. */
		if (hs->cursor_device && hs->ptr_window)
			pointer_update(hs->ptr_window);
	}
}

static void seat_caps(void *data, struct wl_seat *seat, uint32_t caps)
{
	struct BackendHostState *hs = hs_of(data);
	if (!hs)
		return;
	bool has_kb = caps & WL_SEAT_CAPABILITY_KEYBOARD;
	if (has_kb && !hs->keyboard) {
		hs->keyboard = wl_seat_get_keyboard(seat);
		if (hs->keyboard) {
			wl_keyboard_add_listener(hs->keyboard, &keyboard_listener, data);
			/* Its enter says from here which window has the focus, and it
			 * need not be the active one (focus_by_active()). */
			WL_FOR_EACH_WINDOW(hs, w)
			{
				if (w->has_focus)
					app_post_focus(w, false);
			}
		}
	} else if (!has_kb && hs->keyboard) {
		release_keyboard(hs->keyboard);
		hs->keyboard = NULL;
		if (hs->kb_window)
			kb_drop_held(hs->kb_window);
		/* The leave that would have said so never comes for a released
		 * keyboard; once, since a keyboard that never entered had nothing to
		 * lose. */
		if (hs->kb_focused && hs->kb_window) {
			hs->kb_focused = false;
			app_post_focus(hs->kb_window, false);
		}
		hs->kb_window = NULL;
		WL_FOR_EACH_WINDOW(hs, w) focus_by_active(w);
	}
	bool has_ptr = caps & WL_SEAT_CAPABILITY_POINTER;
	if (has_ptr && !hs->pointer) {
		hs->pointer = wl_seat_get_pointer(seat);
		if (hs->pointer)
			wl_pointer_add_listener(hs->pointer, &pointer_listener, data);

		if (hs->pointer && hs->cursor_shape_manager)
			hs->cursor_device = wp_cursor_shape_manager_v1_get_pointer(
				hs->cursor_shape_manager, hs->pointer);
	} else if (!has_ptr && hs->pointer) {
		/* The lock and the relative pointer were made from this pointer, and
		 * must go before it does -- every window's, since one pointer served
		 * them all. The window the pointer was in is told it left, as
		 * ptr_leave() tells it: the compositor need not send a leave for a
		 * device it takes away, and a hover, a held bar or a drag would
		 * otherwise stay for the window's life. */
		App *in = hs->ptr_window;
		if (in) {
			hs->current_shape            = 0;
			in->backend_state->left_held = false;
			ptr_buttons_end(hs, in);
			deco_release(in);
			app_reticle_publish(in);
			app_pointer_presence(in, false, win_pt(in, hs->mouse_x),
								 win_pt(in, hs->mouse_y));
		}
		WL_FOR_EACH_WINDOW(hs, w) release_pointer_capture(w);
		if (hs->cursor_device) {
			wp_cursor_shape_device_v1_destroy(hs->cursor_device);
			hs->cursor_device = NULL;
		}
		release_pointer(hs->pointer);
		hs->pointer        = NULL;
		hs->pointer_inside = false;
		hs->ptr_window     = NULL;
	}
	bool has_touch = caps & WL_SEAT_CAPABILITY_TOUCH;
	if (has_touch && !hs->touch) {
		hs->touch = wl_seat_get_touch(seat);
		if (hs->touch)
			wl_touch_add_listener(hs->touch, &touch_listener, data);
	} else if (!has_touch && hs->touch) {
		/* No cancel need come for a device taken away: the contacts down
		 * on it are cancelled here, as a cancel would cancel them. */
		touch_cancel_all(hs);
		release_touch(hs->touch);
		hs->touch = NULL;
	}
}
static void seat_name(void *d, struct wl_seat *s, const char *n)
{
	(void)d;
	(void)s;
	(void)n;
}
static const struct wl_seat_listener seat_listener = {
	.capabilities = seat_caps,
	.name         = seat_name,
};

/* ---- when a frame reached the screen (fnl_frame_shown()) -----------------
 *
 * A wp_presentation_feedback asked for just before a present rides on the
 * commit it makes, as the frame callback does (surface_frame_request()),
 * and is answered on the main thread when the compositor showed that
 * commit -- or discarded it for a later one. The stamp is the compositor's,
 * kept only on CLOCK_MONOTONIC, the frame clock's. */

static void presentation_clock(void *data, struct wp_presentation *pr,
							   uint32_t clk)
{
	(void)pr;
	struct BackendHostState *hs = hs_of(data);
	if (hs)
		hs->presentation_mono = clk == CLOCK_MONOTONIC;
}

static const struct wp_presentation_listener presentation_listener = {
	.clock_id = presentation_clock,
};

/* The slot's frame, and the slot let go; false where the frame is not to
 * be stamped. */
static bool feedback_take(WlFeedback *f, uint64_t *index, bool shown)
{
	App *a = f->a;
	fnl_mutex_lock(&a->lock);
	const bool keep = f->live && !f->cancelled;
	f->shown        = keep && shown;
	*index          = f->index;
	if (f->fb)
		wp_presentation_feedback_destroy(f->fb);
	f->fb   = NULL;
	f->live = false;
	fnl_mutex_unlock(&a->lock);
	return keep;
}

static void feedback_sync_output(void *data,
								 struct wp_presentation_feedback *fb,
								 struct wl_output *o)
{
	(void)data;
	(void)fb;
	(void)o;
}

static void feedback_presented(void *data, struct wp_presentation_feedback *fb,
							   uint32_t sec_hi, uint32_t sec_lo, uint32_t nsec,
							   uint32_t refresh, uint32_t seq_hi,
							   uint32_t seq_lo, uint32_t flags)
{
	(void)fb;
	(void)refresh;
	(void)seq_hi;
	(void)seq_lo;
	WlFeedback *f = data;
	App *a        = f->a;
	uint64_t index;
	if (!feedback_take(f, &index, true) ||
		!app_backend_host(a)->presentation_mono)
		return;
	const double t =
		(double)(((uint64_t)sec_hi << 32) | sec_lo) + (double)nsec * 1e-9;
	app_frame_shown(a, index, t,
					(flags & WP_PRESENTATION_FEEDBACK_KIND_VSYNC) != 0);
}

static void feedback_discarded(void *data, struct wp_presentation_feedback *fb)
{
	(void)fb;
	uint64_t index;
	(void)feedback_take(data, &index, false);
}

static const struct wp_presentation_feedback_listener feedback_listener = {
	.sync_output = feedback_sync_output,
	.presented   = feedback_presented,
	.discarded   = feedback_discarded,
};

/* [render, under App::lock] This frame's feedback, where a caller counts
 * frames (fnl_set_frame_stats()) and a slot is free. */
static void feedback_request(App *a)
{
	struct BackendState *p = a->backend_state;
	p->feedback_cur        = -1;
	struct wp_presentation *pres =
		fnl_atomic_load_ptr(&p->host->presentation);
	if (!pres || !fnl_atomic_load_bool(&a->stats_on))
		return;
	for (int i = 0; i < WL_FEEDBACK_SLOTS; i++) {
		WlFeedback *f = &p->feedback[i];
		if (f->live)
			continue;
		f->fb = wp_presentation_feedback(pres, p->present);
		if (!f->fb)
			return;
		f->a         = a;
		f->index     = a->presents;
		f->live      = true;
		f->cancelled = false;
		f->shown     = false;
		wp_presentation_feedback_add_listener(f->fb, &feedback_listener, f);
		p->feedback_cur = i;
		return;
	}
}

/* The sizes the compositor would have an icon at, in surface points, as a
 * set: gathered until `done` and then taken whole, so a set sent again
 * replaces the last. Those past WL_ICON_SIZES are not kept. */
static void icon_size(void *data, struct xdg_toplevel_icon_manager_v1 *m,
					  int32_t size)
{
	(void)m;
	struct BackendHostState *hs = hs_of(data);
	if (hs && size > 0 && size <= FNL_ICON_IMAGE_MAX &&
		hs->icon_size_next_n < WL_ICON_SIZES)
		hs->icon_sizes_next[hs->icon_size_next_n++] = size;
}

static void icon_sizes_done(void *data,
							struct xdg_toplevel_icon_manager_v1 *m)
{
	(void)m;
	struct BackendHostState *hs = hs_of(data);
	if (!hs)
		return;
	memcpy(hs->icon_sizes, hs->icon_sizes_next, sizeof hs->icon_sizes);
	hs->icon_size_n      = hs->icon_size_next_n;
	hs->icon_size_next_n = 0;
}

static const struct xdg_toplevel_icon_manager_v1_listener icon_listener = {
	.icon_size = icon_size,
	.done      = icon_sizes_done,
};

/* Bind at the version written to, or the compositor's if that is older. */
#define IS(i) (!strcmp(iface, i##_interface.name))
#define BIND(i, max)                                                           \
	wl_registry_bind(r, name, &i##_interface, version < (max) ? version : (max))

static void registry_global(void *data, struct wl_registry *r, uint32_t name,
							const char *iface, uint32_t version)
{
	struct BackendHostState *hs = hs_of(data);
	if (!hs)
		return;
	/* One of each but the outputs, and the first: bound again over itself a
	 * global leaks a proxy every time it is advertised, and the render thread
	 * reads some of these pointers with no lock. */
	if (IS(wl_compositor) && !hs->compositor) {
		hs->compositor = BIND(wl_compositor, 4);
	} else if (IS(wl_subcompositor) && !hs->subcompositor) {
		hs->subcompositor = BIND(wl_subcompositor, 1);
	} else if (IS(wl_shm) && !hs->shm) {
		hs->shm = BIND(wl_shm, 1);
	} else if (IS(xdg_activation_v1) && !hs->activation) {
		hs->activation = BIND(xdg_activation_v1, 1);
	} else if (IS(xdg_wm_base) && !hs->wm_base) {
		/* v4 for xdg_toplevel.configure_bounds; nothing above that is used. */
		struct xdg_wm_base *wm = BIND(xdg_wm_base, 4);
		if (wm) {
			hs->wm_base = wm;
			xdg_wm_base_add_listener(wm, &wm_base_listener, data);
		}
	} else if (IS(wl_seat) && !hs->seat) {
		/* The first seat only, the one global of these a compositor may have
		 * several of. */
		struct wl_seat *seat = BIND(wl_seat, 5);
		if (seat) {
			hs->seat        = seat;
			hs->seat_global = name;
			wl_seat_add_listener(seat, &seat_listener, data);
		}
	} else if (IS(wp_cursor_shape_manager_v1) && !hs->cursor_shape_manager) {
		/* One at a time, as the seat: a second bound over the first would
		 * leave the device made from the first (seat_extras()). */
		hs->cursor_shape_manager = BIND(wp_cursor_shape_manager_v1, 1);
		if (hs->cursor_shape_manager)
			hs->cursor_shape_global = name;
	} else if (IS(zwp_tablet_manager_v2) && !hs->tablet_manager) {
		/* One at a time too: the tablet seat is the bound one's. Version 1:
		 * version 2 adds the bus type and the pad's dials, neither used. */
		hs->tablet_manager = BIND(zwp_tablet_manager_v2, 1);
		if (hs->tablet_manager)
			hs->tablet_manager_global = name;
	} else if (IS(zxdg_decoration_manager_v1) && !hs->decoration_manager) {
		hs->decoration_manager = BIND(zxdg_decoration_manager_v1, 1);
	} else if (IS(zwp_relative_pointer_manager_v1) && !hs->relative_manager) {
		hs->relative_manager = BIND(zwp_relative_pointer_manager_v1, 1);
	} else if (IS(zwp_pointer_constraints_v1) && !hs->pointer_constraints) {
		hs->pointer_constraints = BIND(zwp_pointer_constraints_v1, 1);
	} else if (IS(wp_pointer_warp_v1) && !hs->pointer_warp) {
		hs->pointer_warp = BIND(wp_pointer_warp_v1, 1);
	} else if (IS(xdg_toplevel_icon_manager_v1) && !hs->icon_manager) {
		hs->icon_manager = BIND(xdg_toplevel_icon_manager_v1, 1);
		if (hs->icon_manager)
			xdg_toplevel_icon_manager_v1_add_listener(hs->icon_manager,
													  &icon_listener, data);
	} else if (IS(wp_color_manager_v1) && !hs->color_manager) {
		/* Version 1, which every compositor with it has. */
		hs->color_manager = BIND(wp_color_manager_v1, 1);
		wl_color_manager_listen(hs);
	} else if (IS(wp_viewporter) && !hs->viewporter &&
			   !FNL_FAULT("no-viewporter")) {
		hs->viewporter = BIND(wp_viewporter, 1);
	} else if (IS(wp_presentation) && !fnl_atomic_load_ptr(&hs->presentation) &&
			   hs->presentation_retired_n < PRESENTATION_RETIRED_MAX) {
		struct wp_presentation *pres = BIND(wp_presentation, 1);
		if (pres) {
			/* The listener first: the clock comes after the bind, and the
			 * render thread may ask for feedback once the store is seen. */
			wp_presentation_add_listener(pres, &presentation_listener, data);
			hs->presentation_global = name;
			fnl_atomic_store_ptr(&hs->presentation, pres);
		}
	} else if (IS(wp_fractional_scale_manager_v1) && !hs->fractional_manager) {
		hs->fractional_manager = BIND(wp_fractional_scale_manager_v1, 1);
	} else if (IS(wl_output)) {
		if (hs->output_count < WL_MAX_OUTPUTS) {
			struct wl_output *o = BIND(wl_output, 4);
			if (o) {
				hs->outputs[hs->output_count] =
					(WlOutput){ .handle = o, .global = name };
				hs->output_count++;
				wl_output_add_listener(o, &output_listener, data);
			}
		}
	} else if (IS(wl_data_device_manager) && !hs->ddm) {
		/* v1 is the selection; everything later is drag and drop. */
		hs->ddm = BIND(wl_data_device_manager, 1);
	} else if (IS(zwp_text_input_manager_v3) && !hs->ti_manager &&
			   !ti_refused()) {
		hs->ti_manager = BIND(zwp_text_input_manager_v3, 1);
	}
	/* A manager that arrives after the first window opened makes its seat
	 * object here: wl_window_open() is never asked again, and without this
	 * the clipboard or the input method stays dead for the program's life. */
	seat_extras(data);
}

#undef IS
#undef BIND

/* The seat taken away: its keyboard and pointer as when its capabilities
 * go (seat_caps()), then what else was made from it -- the input method's
 * object, the clipboard's device, whose offers are the seat's selection,
 * and the tablet seat with its tools -- and the seat itself, so the next
 * one advertised is bound (registry_global()) and seat_extras() makes them
 * again from it. The protocol keeps the old objects valid and ignores their
 * requests: kept, the window would have no input for its life. */
static void seat_gone(struct Host *h)
{
	struct BackendHostState *hs = hs_of(h);
	seat_caps(h, hs->seat, 0);
	/* The object goes with what it entered, a composition ended first. */
	if (hs->ti) {
		hs->ti_window = NULL;
		ti_apply(hs);
		zwp_text_input_v3_destroy(hs->ti);
		hs->ti = NULL;
	}
	if (hs->offer_new)
		wl_data_offer_destroy(hs->offer_new);
	if (hs->offer_sel)
		wl_data_offer_destroy(hs->offer_sel);
	hs->offer_new      = hs->offer_sel = NULL;
	hs->offer_new_kind = hs->offer_sel_kind = 0;
	hs->offer_new_ours = hs->offer_sel_ours = false;
	if (hs->dd) {
		wl_data_device_destroy(hs->dd);
		hs->dd = NULL;
	}
	tablets_drop(hs);
	wl_seat_destroy(hs->seat);
	hs->seat        = NULL;
	hs->seat_global = 0;
	fnl_log(FNL_LOG_INFO, "the compositor took the seat away; the next one "
						  "it offers is bound");
}

static void registry_remove(void *d, struct wl_registry *r, uint32_t name)
{
	(void)r;
	struct BackendHostState *hs = hs_of(d);
	if (!hs)
		return;
	if (hs->seat && name == hs->seat_global) {
		seat_gone(d);
		return;
	}
	if (fnl_atomic_load_ptr(&hs->presentation) &&
		name == hs->presentation_global) {
		/* Retired, not destroyed: a render thread may be inside a feedback
		 * request on it (BackendHostState::presentation). Feedback asked of
		 * it answers nothing, and the frames it was asked for are counted
		 * as unreported, as on a compositor with none. */
		hs->presentation_retired[hs->presentation_retired_n++] =
			fnl_atomic_load_ptr(&hs->presentation);
		fnl_atomic_store_ptr(&hs->presentation, NULL);
		hs->presentation_global = 0;
		hs->presentation_mono   = false;
		return;
	}
	if (hs->cursor_shape_manager && name == hs->cursor_shape_global) {
		/* The device was made from the manager: both go, and the next
		 * manager's device is made by seat_extras() as it arrives. The
		 * shape set under this enter is set again through the new one. */
		if (hs->cursor_device) {
			wp_cursor_shape_device_v1_destroy(hs->cursor_device);
			hs->cursor_device = NULL;
		}
		/* The tools' too, made again at their next proximity; until then
		 * the compositor's cursor is theirs. */
		for (int i = 0; i < WL_TABLET_TOOLS; i++) {
			WlTool *t = &hs->tools[i];
			if (t->shape_device)
				wp_cursor_shape_device_v1_destroy(t->shape_device);
			t->shape_device = NULL;
			t->shape        = 0;
		}
		wp_cursor_shape_manager_v1_destroy(hs->cursor_shape_manager);
		hs->cursor_shape_manager = NULL;
		hs->cursor_shape_global  = 0;
		hs->current_shape        = 0;
		return;
	}
	if (hs->tablet_manager && name == hs->tablet_manager_global) {
		/* What was made from it goes with it, the pen ended first, and the
		 * next manager's tablet seat is made by seat_extras() as it
		 * arrives. */
		tablets_drop(hs);
		zwp_tablet_manager_v2_destroy(hs->tablet_manager);
		hs->tablet_manager        = NULL;
		hs->tablet_manager_global = 0;
		return;
	}
	for (int i = 0; i < hs->output_count; i++) {
		if (hs->outputs[i].global != name)
			continue;
		/* The output is every window's set, each by handle: cleared before
		 * the slot is compacted, so no window is left naming a departed
		 * output. */
		WL_FOR_EACH_WINDOW(hs, w)
			wl_output_drop(w->backend_state, hs->outputs[i].handle);
		release_output(hs->outputs[i].handle);
		hs->outputs[i] = hs->outputs[--hs->output_count];
		/* Unconditionally: the published names carry every output the surface
		 * is on, followed or not, and each window's set changed. */
		WL_FOR_EACH_WINDOW(hs, w) outputs_changed(w);
		break;
	}
}
static const struct wl_registry_listener registry_listener = {
	.global        = registry_global,
	.global_remove = registry_remove,
};

/* Maintains the set only. A leave must not clear the current output: a dragged
 * window leaves one while still on another. */
static void surface_on_output(App *a, struct wl_output *o, bool on)
{
	struct BackendState *p = a->backend_state;
	if (on) {
		if (wl_on_output(p, o))
			return;
		if (p->on_output_count < WL_MAX_OUTPUTS)
			p->on_output[p->on_output_count++] = o;
	} else {
		for (int i = 0; i < p->on_output_count; i++) {
			if (p->on_output[i] != o)
				continue;
			p->on_output[i] = p->on_output[--p->on_output_count];
			break;
		}
	}
	outputs_changed(a);
}
static void surface_enter(void *data, struct wl_surface *s, struct wl_output *o)
{
	(void)s;
	surface_on_output(data, o, true);
}
static void surface_leave(void *data, struct wl_surface *s, struct wl_output *o)
{
	(void)s;
	surface_on_output(data, o, false);
}
#if defined(WL_SURFACE_PREFERRED_BUFFER_SCALE_SINCE_VERSION)
static void surface_buffer_scale(void *d, struct wl_surface *s, int32_t scale)
{
	(void)d;
	(void)s;
	(void)scale;
}
static void surface_buffer_transform(void *d, struct wl_surface *s,
									 uint32_t transform)
{
	(void)d;
	(void)s;
	(void)transform;
}
#endif
static const struct wl_surface_listener surface_listener = {
	.enter = surface_enter,
	.leave = surface_leave,
#if defined(WL_SURFACE_PREFERRED_BUFFER_SCALE_SINCE_VERSION)
	.preferred_buffer_scale     = surface_buffer_scale,
	.preferred_buffer_transform = surface_buffer_transform,
#endif
};

static void fractional_preferred_scale(void *data,
									   struct wp_fractional_scale_v1 *f,
									   uint32_t scale)
{
	(void)f;
	App *a                 = data;
	struct BackendState *p = a->backend_state;
	/* Bounded on the way in. Zero is the compositor declining to say, and
	 * stays zero: both readers test for it. */
	if (scale == 0)
		p->preferred_scale120 = 0;
	else if (scale > (uint32_t)SCALE120_MAX)
		p->preferred_scale120 = SCALE120_MAX;
	else
		p->preferred_scale120 = clamp_scale120((int)scale);
	update_scale(a);
	/* The room in points is the mode over this scale, and a scale that
	 * changes without a configure_bounds after it would leave the published
	 * room at the old one. */
	refresh_size_bounds(a);
}
static const struct wp_fractional_scale_v1_listener fractional_listener = {
	.preferred_scale = fractional_preferred_scale,
};

/* Kept, not judged: the answer is part of the sequence xdg_surface.configure
 * closes, and the states that say whether there is a titlebar to double come
 * in that sequence too, after it on KWin. No ack of its own. */
static void decoration_configure(void *data,
								 struct zxdg_toplevel_decoration_v1 *d,
								 uint32_t mode)
{
	(void)d;
	App *a                 = data;
	struct BackendState *p = a->backend_state;
	p->cfg_ssd = mode != ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
}
static const struct zxdg_toplevel_decoration_v1_listener decoration_listener = {
	.configure = decoration_configure,
};

/* Not acked here: the commit after an ack_configure must carry a buffer of the
 * acked size, and the render thread is still drawing the previous one. Only
 * the size is latched; the render thread acks on the frame that commits it.
 * DESIGN *Configure handshake*. */
static void xdg_surface_configure(void *data, struct xdg_surface *xs,
								  uint32_t serial)
{
	App *a                 = data;
	struct BackendState *p = a->backend_state;
	(void)xs;

	a->configured = true;

	/* This configure's states become current here; the floating-size
	 * bookkeeping below reads them. */
	bool was_maximized  = a->is_maximized;
	bool was_fullscreen = a->is_fullscreen;
	a->is_fullscreen    = p->cfg_fullscreen;
	a->is_maximized     = p->cfg_maximized;
	p->fs_asked         = false;
	/* The answer "must be obeyed by the client", and a server-side one cannot
	 * be, so it is reported once. Not in fullscreen, where neither side draws
	 * a frame and KWin answers server-side to every window; one that stands
	 * on the way out is reported then. Outside it the answer is still no
	 * promise of a frame -- KWin gives it for a window its user took the
	 * frame off -- so the line says where the titlebar is doubled, not that
	 * it is. */
	if (p->cfg_ssd && deco_client(a->is_fullscreen) && !p->deco_ssd_warned) {
		p->deco_ssd_warned = true;
		fnl_log(FNL_LOG_WARN,
				"the compositor imposed server-side decorations; this backend "
				"only draws its own, so the titlebar is doubled where the "
				"compositor draws one");
	}
	/* The caret was reported in surface space, grab ring included, and the
	 * ring has just come or gone. */
	if (was_fullscreen != a->is_fullscreen && p->host->ti_enabled_for == a)
		ti_apply(p->host);

	/* Zero is "pick your own": the last floating size, then the opening one. */
	int def_w, def_h;
	deco_default_window_pt(a, opening_scale120(a), &def_w, &def_h);
	int w = p->cfg_w > 0 ? p->cfg_w : (a->win_w > 0 ? a->win_w : def_w);
	int h = p->cfg_h > 0 ? p->cfg_h : (a->win_h > 0 ? a->win_h : def_h);

	/* A request stands against the configures echoing the size it replaced,
	 * and is spent by the first that carries any other; see req_from_w in
	 * wayland_state.h. */
	if (p->req_w > 0 && !p->cfg_fullscreen && !p->cfg_maximized &&
		((p->cfg_w == p->req_from_w && p->cfg_h == p->req_from_h) ||
		 (p->req_mid_w > 0 && p->cfg_w == p->req_mid_w &&
		  p->cfg_h == p->req_mid_h))) {
		w = p->req_w;
		h = p->req_h;
	} else {
		p->req_w = p->req_h = 0;
	}

	/* The floor, enforced on arrival: xdg_toplevel_set_min_size() is a
	 * request, and a tiling compositor does not negotiate. Not while
	 * fullscreen or maximized, where a different buffer would not fit the
	 * output. */
	if (!a->is_fullscreen && !a->is_maximized) {
		int min_w, min_h;
		deco_min_window(a, false, &min_w, &min_h);
		if (w < min_w)
			w = min_w;
		if (h < min_h)
			h = min_h;
	}

	if (!a->is_fullscreen && !a->is_maximized) {
		a->win_w = w;
		a->win_h = h;
	}
	a->cur_w = w;
	a->cur_h = h;

	/* After cur_*: the device ceiling bounds this size times this scale.
	 * Published with the size in one locked update, so the render thread never
	 * pairs one configure's size with another's scale. */
	const int s120 = resolve_scale120(a);
	app_reticle_scale(a, (double)s120 / want_s120(a));

	fnl_mutex_lock(&a->lock);
	a->want_w        = w;
	a->want_h        = h;
	a->want_scale120 = s120;
	/* With the size, for the same reason. */
	if (was_fullscreen != a->is_fullscreen || was_maximized != a->is_maximized)
		a->want_urgent = true;
	a->want_fullscreen = p->cfg_fullscreen;
	a->want_active     = p->cfg_activated;
	a->want_maximized  = p->cfg_maximized;
	/* A newer configure supersedes an unanswered one: only the newest need be
	 * acked. */
	a->cfg_serial  = serial;
	a->cfg_pending = true;
	fnl_cond_signal(&a->cond);
	fnl_mutex_unlock(&a->lock);

	/* Any configure can shrink the area under the reticle. */
	app_reticle_clamp(a);
	focus_by_active(a);
}
static const struct xdg_surface_listener xdg_surface_listener = {
	.configure = xdg_surface_configure,
};

/* ---- frame pacing ---------------------------------------------------------
 *
 * wl_surface.frame is the throttle that survives a swapchain rebuild: FIFO
 * throttles against a swapchain's own history, and a drag-resize rebuilds on
 * every configure (DESIGN *Frame pacing and the off-screen skip*). One
 * callback is outstanding at a time: the render thread asks for the next as
 * it presents, and this thread hands it back when it fires. */

static void frame_done(void *data, struct wl_callback *cb, uint32_t time)
{
	(void)time;
	App *a                 = data;
	struct BackendState *p = a->backend_state;

	fnl_mutex_lock(&a->lock);
	a->frame_cb_at = now_seconds();
	/* Destroyed here only if taken from a slot here: one in neither was
	 * displaced, and present_drop() destroys it (frame_cb_orphan). */
	bool taken = false, wake = false;
	if (p->frame_cb == cb) {
		taken          = true;
		wake           = true;
		p->frame_cb    = NULL;
		p->frame_ready = true;
		/* The first callback asked of a surface made at a renew: the
		 * frame it rode is on screen, and what was kept under it may go
		 * (present_settle()). */
		if (p->present_old_marked)
			p->present_old_shown = true;
	}
	if (p->frame_cb_orphan == cb) {
		taken              = true;
		p->frame_cb_orphan = NULL;
	}
	fnl_mutex_unlock(&a->lock);
	/* After the unlock: the render thread this starts a frame on would wake
	 * into the mutex still held here and sleep again. */
	if (wake)
		fnl_cond_signal(&a->cond);
	if (taken)
		wl_callback_destroy(cb);
}

/* [render] The surface kept from before the last renew, gone; nothing
 * where there is none. */
static void present_old_drop(struct BackendState *p)
{
	if (!p->present_old)
		return;
	wp_viewport_destroy(p->present_old_viewport);
	wl_subsurface_destroy(p->present_old_sub);
	wl_surface_destroy(p->present_old);
	p->present_old_viewport = NULL;
	p->present_old_sub      = NULL;
	p->present_old          = NULL;
}

/* [render] Once the surface made at the last renew has shown a frame: the
 * one kept under it is dropped, and the window's own surface, where its
 * last frame was kept the same way at the first renew, takes the
 * transparent pixel it shows from then on, with the window's next commit
 * (wl_flush()). Before each frame request, which is where the render
 * thread next passes. */
static void present_settle(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->present_old && !p->backing_owed)
		return;
	fnl_mutex_lock(&a->lock);
	const bool shown = p->present_old_shown;
	if (shown)
		p->present_old_marked = p->present_old_shown = false;
	fnl_mutex_unlock(&a->lock);
	if (!shown)
		return;
	present_old_drop(p);
	if (p->backing_owed) {
		p->backing_owed = false;
		/* Only while the frames are not on the window's own surface: a
		 * move whose subsurface was not made leaves them there, and
		 * attaching the backing over them would blank the frame. */
		if (p->present != p->surface) {
			if (p->src_w > 0) {
				wp_viewport_set_source(p->viewport, wl_fixed_from_int(-1),
									   wl_fixed_from_int(-1),
									   wl_fixed_from_int(-1),
									   wl_fixed_from_int(-1));
				p->src_w = p->src_h = 0;
			}
			wl_surface_attach(p->surface, p->backing, 0, 0);
			wl_surface_damage(p->surface, 0, 0, INT32_MAX, INT32_MAX);
			wl_surface_set_opaque_region(p->surface, NULL);
			p->parent_dirty = true;
		}
	}
}
static const struct wl_callback_listener frame_listener = {
	.done = frame_done,
};

/* [render] Just before the present: the request rides on the commit
 * vkQueuePresentKHR makes.
 *
 * The listener is attached a statement after the callback exists, and a
 * `done` the main thread dispatched in between would be dropped. Left open:
 * closing it needs a wl_event_queue of the render thread's own, and the
 * compositor does not answer before it next composites. */
static void surface_frame_request(App *a)
{
	struct BackendState *p = a->backend_state;
	present_settle(a);
	fnl_mutex_lock(&a->lock);
	feedback_request(a);
	/* The hint requests marshalled by now ride on the commit this present
	 * makes; one marshalled after this point may not, and wl_flush()
	 * commits the window's surface for it when the count moved (hint_gen)
	 * -- a commit too many is an empty one. */
	p->hint_present_gen = fnl_atomic_load_u32(&p->hint_gen);
	if (!p->frame_cb) {
		p->frame_ready = false;
		p->frame_cb    = wl_surface_frame(p->present);
		/* No proxy: nothing is waited for, and surface_frame_wait() reads
		 * the null as no callback rather than blocking on none. */
		if (p->frame_cb)
			wl_callback_add_listener(p->frame_cb, &frame_listener, a);
		/* Asked of a surface made at a renew, whose first frame this is:
		 * answered, that frame is on screen (frame_done()). Without the
		 * callback only frame_done() could ever answer it, so nothing is
		 * marked. */
		if (p->frame_cb && (p->present_old || p->backing_owed))
			p->present_old_marked = true;
	}
	fnl_mutex_unlock(&a->lock);
	p->presenting = true;
}

/* [render] `break_on_urgent`: a configure into or out of fullscreen or
 * maximize makes the compositor hold its frame, and the invitation with it,
 * until it is answered with a buffer -- a stand-off only the timeout would
 * end. */
static bool surface_frame_wait(App *a, bool break_on_urgent)
{
	struct BackendState *p = a->backend_state;
	bool invited           = true;
	/* What is left, not what it started as: a wake that does not satisfy the
	 * predicate must not restart the timeout. */
	double left = FRAME_WAIT_S;

	fnl_mutex_lock(&a->lock);
	/* With no frame_cb outstanding there is nothing to wait for, which is what
	 * carries the first frame of all. */
	while (!p->frame_ready && p->frame_cb && !a->quit) {
		if (break_on_urgent && a->want_urgent)
			break; /* the compositor is waiting on us */
		const double t0 = now_seconds();
		if (!fnl_cond_wait_for(&a->cond, &a->lock, left)) {
			invited = false; /* nobody is watching */
			break;
		}
		left -= now_seconds() - t0;
		if (left <= 0.0) {
			/* Spent, but that is still frame_ready's to say: an invitation
			 * that landed on the wake that used the last of it is one. */
			invited = p->frame_ready;
			break;
		}
	}
	p->frame_ready = false;
	fnl_mutex_unlock(&a->lock);
	return invited;
}

/* [render] The present came back out of date without committing, so the
 * invitation just asked for is not coming before the next commit. Counted as
 * answered, or the next frame waits out the whole timeout. */
static void surface_frame_cancel(App *a)
{
	fnl_mutex_lock(&a->lock);
	/* The present never committed, so this frame's feedback rides on the
	 * next commit, another frame's: it stamps nothing. Unless the
	 * compositor said already that this frame was shown -- a present the
	 * driver refused and committed all the same, as NVIDIA's X11 one does
	 * -- and then it was, and is counted (app_frame_take_back()), so that
	 * the next frame does not draw under its index. Mesa's Wayland WSI
	 * refuses before it commits, and on NVIDIA's here no present was
	 * refused at all (aspire's weston, 2026-11-02). */
	struct BackendState *p = a->backend_state;
	if (p->feedback_cur >= 0) {
		WlFeedback *f = &p->feedback[p->feedback_cur];
		if (!f->live && f->shown && f->index == a->presents)
			a->present_answered_anyway = true;
		else
			f->cancelled = true;
	}
	p->feedback_cur               = -1;
	a->backend_state->frame_ready = true;
	fnl_cond_signal(&a->cond);
	fnl_mutex_unlock(&a->lock);
}

/* [render] A configure that landed while this frame was being drawn stays
 * pending: it wants a different size, and gets its own frame. */
static void surface_ack_configure(App *a, uint32_t serial)
{
	struct BackendState *p = a->backend_state;
	xdg_surface_ack_configure(p->xdg_surface, serial);
	if (p->present != p->surface)
		p->parent_dirty = true;

	fnl_mutex_lock(&a->lock);
	if (a->cfg_serial == serial)
		a->cfg_pending = false;
	fnl_mutex_unlock(&a->lock);
}

/* A size out of range becomes zero, xdg-shell's own "pick your own", each axis
 * on its own. */
static void xdg_toplevel_configure(void *data, struct xdg_toplevel *tl,
								   int32_t w, int32_t h,
								   struct wl_array *states)
{
	(void)tl;
	App *a                 = data;
	struct BackendState *p = a->backend_state;
	p->cfg_w               = wire_pt(w);
	p->cfg_h               = wire_pt(h);

	bool fs = false, mx = false, act = false;
	enum xdg_toplevel_state *st;
	wl_array_for_each(st, states)
	{
		if (*st == XDG_TOPLEVEL_STATE_FULLSCREEN)
			fs = true;
		if (*st == XDG_TOPLEVEL_STATE_MAXIMIZED)
			mx = true;
		if (*st == XDG_TOPLEVEL_STATE_ACTIVATED)
			act = true;
	}
	/* Pending, like the size: states become current when their configure is
	 * answered. Applied here they would reach the render thread ahead of the
	 * size. */
	p->cfg_fullscreen = fs;
	p->cfg_maximized  = mx;
	p->cfg_activated  = act;
}
static void xdg_toplevel_close(void *data, struct xdg_toplevel *tl)
{
	(void)tl;
	app_close_requested(data);
}
/* May change at any time. Zero, or a figure out of range, is no figure, and
 * the output's mode stands in. */
static void xdg_toplevel_configure_bounds(void *data, struct xdg_toplevel *t,
										  int32_t w, int32_t h)
{
	(void)t;
	App *a                     = data;
	a->backend_state->bounds_w = wire_pt(w);
	a->backend_state->bounds_h = wire_pt(h);
	refresh_size_bounds(a);
}
static void xdg_toplevel_wm_capabilities(void *d, struct xdg_toplevel *t,
										 struct wl_array *c)
{
	(void)d;
	(void)t;
	(void)c;
}
static const struct xdg_toplevel_listener xdg_toplevel_listener = {
	.configure        = xdg_toplevel_configure,
	.close            = xdg_toplevel_close,
	.configure_bounds = xdg_toplevel_configure_bounds,
	.wm_capabilities  = xdg_toplevel_wm_capabilities,
};

/* A window size the app picks for itself, in points. Nothing is sent: the next
 * commit carries a buffer of that size and no configure follows to correct it,
 * which is why app_request_size() has to refuse a fullscreen or maximized
 * window. */
static void request_window_size(App *a, int w, int h)
{
	struct BackendState *p = a->backend_state;
	/* Before cur_* is overwritten: the size the compositor still believes.
	 * A request already pending keeps its own from -- this window's cur_*
	 * is that request's, which no commit has shown yet, and the configure
	 * that answers this one echoes the size before both. */
	if (p->req_w == 0) {
		p->req_from_w = a->cur_w;
		p->req_from_h = a->cur_h;
		p->req_mid_w = p->req_mid_h = 0;
	} else {
		/* The request this one replaces, which a commit may already have
		 * shown: the compositor's configure of it is as stale as the echo. */
		p->req_mid_w = p->req_w;
		p->req_mid_h = p->req_h;
	}
	p->req_w = w;
	p->req_h = h;
	a->win_w      = w;
	a->win_h      = h;
	a->cur_w      = w;
	a->cur_h      = h;

	/* After cur_*: the device ceiling bounds this size times this scale.
	 * Published with the size in one locked update, as a configure's is,
	 * so the render thread never latches this size with the last one's
	 * scale. */
	const int s120 = resolve_scale120(a);
	fnl_mutex_lock(&a->lock);
	a->want_w        = w;
	a->want_h        = h;
	a->want_scale120 = s120;
	fnl_cond_signal(&a->cond);
	fnl_mutex_unlock(&a->lock);

	/* No configure follows a self-chosen size, so what one does to the
	 * captured reticle -- which may now sit outside the area -- is done
	 * here. */
	app_reticle_clamp(a);
}

/* No output is named: the compositor picks the one the window is mostly on,
 * and restores it there. current_output is chosen for sharpness and must not
 * decide this. */
static void wl_set_fullscreen(App *a, bool on)
{
	a->backend_state->fs_asked = on;
	if (on)
		xdg_toplevel_set_fullscreen(a->backend_state->xdg_toplevel, NULL);
	else
		xdg_toplevel_unset_fullscreen(a->backend_state->xdg_toplevel);
}

/* A Wayland client places no window: the one output it can name is the
 * one a fullscreen window fills. So a fullscreen window goes there, and
 * one that is not stays where it is, with a line saying so; the
 * titlebar's box is dim here (outputs_fullscreen_only), and this is
 * fnl_request_output()'s alone. Where the window comes back to on leaving
 * fullscreen is the compositor's to say. */
static void wl_set_output(App *a, const char *name)
{
	struct BackendState *p = a->backend_state;
	for (int i = 0; i < p->host->output_count; i++) {
		if (!p->host->outputs[i].name[0] ||
			strcmp(p->host->outputs[i].name, name) != 0)
			continue;
		/* Or asked to be, in the same turn and not yet answered: the
		 * request again, with the output, is the one that stands. */
		if (a->is_fullscreen || p->fs_asked)
			xdg_toplevel_set_fullscreen(p->xdg_toplevel,
										p->host->outputs[i].handle);
		else
			fnl_log(FNL_LOG_INFO,
					"the compositor places the window: only a "
					"fullscreen one moves to %s",
					name);
		return;
	}
}

static void wl_set_maximized(App *a, bool on)
{
	if (on)
		xdg_toplevel_set_maximized(a->backend_state->xdg_toplevel);
	else
		xdg_toplevel_unset_maximized(a->backend_state->xdg_toplevel);
}

static void wl_minimize(App *a)
{
	xdg_toplevel_set_minimized(a->backend_state->xdg_toplevel);
}

/* The optional globals left unbound, said once and only when there are any:
 * each has a fallback, and the log is how a run on a compositor that lacks
 * one knows the fallback is what it drove. Text input that
 * FNL_NO_INPUT_METHOD declined has a line of its own, which is how a round
 * knows whose composer typed. */
static void log_unbound_globals(struct BackendHostState *hs)
{
	const struct {
		bool bound;
		const char *name;
	} globals[] = {
		{ hs->cursor_shape_manager != NULL, "cursor-shape" },
		{ hs->decoration_manager != NULL, "xdg-decoration" },
		{ hs->relative_manager != NULL, "relative-pointer" },
		{ hs->pointer_constraints != NULL, "pointer-constraints" },
		{ hs->viewporter != NULL, "viewporter" },
		{ fnl_atomic_load_ptr(&hs->presentation) != NULL,
		  "presentation-time" },
		{ hs->fractional_manager != NULL, "fractional-scale" },
		{ hs->ddm != NULL, "data-device" },
		{ hs->ti_manager != NULL || ti_refused(), "text-input-v3" },
		{ hs->subcompositor != NULL, "subcompositor" },
		{ hs->shm != NULL, "shm" },
		{ hs->icon_manager != NULL, "xdg-toplevel-icon" },
		{ hs->tablet_manager != NULL, "tablet-v2" },
		{ hs->activation != NULL, "xdg-activation" },
		{ hs->color_manager != NULL, "color-management" },
	};
	char list[256] = "";
	size_t used    = 0;
	for (size_t i = 0; i < sizeof globals / sizeof globals[0]; i++) {
		if (globals[i].bound)
			continue;
		const int n = snprintf(list + used, sizeof list - used, "%s%s",
							   used ? ", " : "", globals[i].name);
		if (n > 0 && (size_t)n < sizeof list - used)
			used += (size_t)n;
	}
	if (used)
		fnl_log(FNL_LOG_INFO, "not bound, so their fallbacks are in use: %s",
				list);
	if (ti_refused())
		fnl_log(FNL_LOG_INFO, "input method left unbound by "
				"FNL_NO_INPUT_METHOD: text is composed here");
}

/* The host's connection: the display, its registry, and the globals bound from
 * it. One a program. The listeners fire here, before any window exists, so
 * they touch only host state (App::backend_state is NULL until window_open). */
static FNL_MUST_USE FnlResult connect_display(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	hs->display             = wl_display_connect(NULL);
	if (!hs->display)
		return fnl_fail(FNL_ERR_NO_DISPLAY,
						"no Wayland display (is WAYLAND_DISPLAY set?)");
	hs->registry = wl_display_get_registry(hs->display);
	if (!hs->registry)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"no proxy for the Wayland registry");
	wl_registry_add_listener(hs->registry, &registry_listener, a->host);
	/* Two roundtrips: the first delivers the globals, the second the events
	 * (seat caps, output scale) emitted when we bound them. A roundtrip that
	 * fails is a connection that went or a latched protocol error, and the
	 * proxies made on it answer NULL from here on -- a surface made from one
	 * is a null dereference at its first listener. */
	if (wl_display_roundtrip(hs->display) < 0 ||
		wl_display_roundtrip(hs->display) < 0)
		return fnl_fail(FNL_ERR_NO_DISPLAY,
						"the Wayland connection failed while the globals were "
						"arriving");

	if (!hs->compositor || !hs->wm_base)
		return fnl_fail(FNL_ERR_NO_DISPLAY,
						"compositor lacks wl_compositor / xdg_wm_base");
	log_unbound_globals(hs);
	return FNL_OK;
}

/* The token's answer: the compositor names the token to activate with, or
 * never answers. The surface is the new window's. The token is asked for
 * after the first configure, before the first frame's buffer maps the
 * surface: mutter from 47 and KWin from 6.5 hold the request until the map,
 * by their sources, and mutter 46 passes it over. */
static void activation_done(void *data, struct xdg_activation_token_v1 *token,
							const char *token_str)
{
	struct BackendState *p = data;
	struct BackendHostState *hs = p->host;
	if (hs && hs->activation && p->surface && token_str)
		xdg_activation_v1_activate(hs->activation, token_str, p->surface);
	xdg_activation_token_v1_destroy(token);
	if (p->activation_token == token)
		p->activation_token = NULL;
}

static const struct xdg_activation_token_v1_listener activation_listener = {
	.done = activation_done,
};

/* Ask the compositor to activate the new window. It decides, by whether the
 * token carries an action of the user's: a launcher's carries the click that
 * launched the program, and one of this program's own the last input of the
 * window that has the keyboard, which a second window is opened from. With
 * neither there is nothing to ask with: mutter refuses a token without a
 * seat always, and KWin while another window is active. A launch from the
 * background is the compositor's call, and a refused request is no error --
 * the window is shown and a click still focuses it. */
static void activation_request(App *a)
{
	struct BackendState *p = a->backend_state;
	struct BackendHostState *hs = p->host;
	if (!hs->activation || p->activation_token)
		return;
	/* A launcher that activates what it starts -- a desktop's menu, a
	 * terminal -- hands its token down in the environment. Left set, not
	 * unset: another thread may read the environment, and a token spent is
	 * refused, not harmful. And alone: KWin from 6.5 keeps one token for a
	 * window not yet mapped, the last it was given, so one of the window's
	 * own sent after it would put the launcher's out. */
	const char *launch = getenv("XDG_ACTIVATION_TOKEN");
	if (launch && launch[0] && !hs->launch_token_spent) {
		hs->launch_token_spent = true;
		xdg_activation_v1_activate(hs->activation, launch, p->surface);
		return;
	}
	const App *from = hs->kb_window;
	if (!from || !hs->seat)
		return;
	struct xdg_activation_token_v1 *token =
		xdg_activation_v1_get_activation_token(hs->activation);
	if (!token)
		return;
	p->activation_token = token;
	xdg_activation_token_v1_add_listener(token, &activation_listener, p);
	xdg_activation_token_v1_set_app_id(token, a->host->app_id);
	/* The surface that asks, not the one to activate. */
	xdg_activation_token_v1_set_surface(token, from->backend_state->surface);
	xdg_activation_token_v1_set_serial(token, hs->input_serial, hs->seat);
	xdg_activation_token_v1_commit(token);
}

/* The window's surface and its xdg objects, on the host's connection. */
static FNL_MUST_USE FnlResult create_window(App *a)
{
	struct BackendState *p = a->backend_state;
	struct BackendHostState *hs = p->host;

	p->surface = wl_compositor_create_surface(hs->compositor);
	if (!p->surface)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"no proxy for the window's Wayland surface");
	wl_surface_add_listener(p->surface, &surface_listener, a);
	p->present = p->surface;
	wl_output_hdr_open(a);

	if (hs->viewporter)
		p->viewport = wp_viewporter_get_viewport(hs->viewporter, p->surface);
	/* The globals cursor_image_show() needs, which are all bound by now. */
	fnl_atomic_store_bool(&a->cursor_image_ok,
						  hs->cursor_shape_manager && hs->shm);
	/* Before the render thread starts, which reads it. */
	a->buffer_crops = p->viewport != NULL;
	if (hs->fractional_manager && p->viewport) {
		p->fractional = wp_fractional_scale_manager_v1_get_fractional_scale(
			hs->fractional_manager, p->surface);
		if (!p->fractional)
			return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
							"no proxy for the fractional scale");
		wp_fractional_scale_v1_add_listener(p->fractional, &fractional_listener,
											a);
	}

	p->xdg_surface = xdg_wm_base_get_xdg_surface(hs->wm_base, p->surface);
	if (!p->xdg_surface)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"no proxy for the window's xdg_surface");
	xdg_surface_add_listener(p->xdg_surface, &xdg_surface_listener, a);
	p->xdg_toplevel = xdg_surface_get_toplevel(p->xdg_surface);
	if (!p->xdg_toplevel)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"no proxy for the window's xdg_toplevel");
	xdg_toplevel_add_listener(p->xdg_toplevel, &xdg_toplevel_listener, a);
	/* The string the titlebar draws, so the two cannot disagree. */
	xdg_toplevel_set_title(p->xdg_toplevel, a->title);
	/* A desktop file's name, which a title cannot be turned into: the
	 * program's own (FnlInitDesc::app_id). */
	xdg_toplevel_set_app_id(p->xdg_toplevel, a->host->app_id);
	/* The titlebar's own floor. A request, so enforced again on arrival. */
	int min_w, min_h;
	deco_min_window(a, false, &min_w, &min_h);
	xdg_toplevel_set_min_size(p->xdg_toplevel, min_w, min_h);

	/* Ask for client-side and listen: the compositor's answer is what counts.
	 * Without the extension xdg-shell's default is client-side. */
	if (hs->decoration_manager) {
		p->decoration = zxdg_decoration_manager_v1_get_toplevel_decoration(
			hs->decoration_manager, p->xdg_toplevel);
		if (!p->decoration)
			return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
							"no proxy for the titlebar decoration");
		zxdg_toplevel_decoration_v1_add_listener(p->decoration,
												 &decoration_listener, a);
		zxdg_toplevel_decoration_v1_set_mode(
			p->decoration, ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
	}

	/* No size yet: the first configure takes the opening one, the scale it
	 * is divided by having come by then (opening_scale120()). */
	wl_surface_commit(p->surface);
	while (!a->configured && wl_display_dispatch(hs->display) != -1)
		;
	if (!a->configured)
		return fnl_fail(FNL_ERR_NO_DISPLAY,
						"the compositor never configured the window");
	wl_output_hdr_settle(a);
	/* Configured, not yet mapped -- the first frame's buffer maps it: ask
	 * the compositor for the keyboard, best-effort. */
	activation_request(a);
	return FNL_OK;
}

/* ---- the backend seam ---------------------------------------------------- */

/* After create_window(), which opens the connection. The set is
 * level-triggered and has to be: wl_display_read_events() does one read, not a
 * drain to EAGAIN. Key repeat is a deadline the pump folds into its wait, not
 * a descriptor of its own. */
static FNL_MUST_USE FnlResult create_loop(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	FNL_TRY(loop_create(&hs->loop, wl_display_get_fd(hs->display),
						hs->wake.fd));
	/* A GPU that came or went: the same netlink group KMS reads, opened
	 * here so the window servers' backends hear a hotplug too. */
	FNL_TRY(loop_uevent_open(&hs->uevent_fd, &hs->loop));
	return FNL_OK;
}

/* Without a viewport the only scale expressible is the integer buffer scale,
 * and the buffer must be an exact multiple of it. With one, any size goes. */
static uint32_t wl_buffer_granularity(const App *a, int s120)
{
	if (a->backend_state->viewport || s120 <= 120)
		return 1;
	return (uint32_t)(s120 / 120);
}

/* [main] From the drain; the pump's turn flushes it. */
static void wl_set_title(App *a, const char *utf8)
{
	if (a->backend_state->xdg_toplevel)
		xdg_toplevel_set_title(a->backend_state->xdg_toplevel, utf8);
}

/* One picture of App::icon, s pixels a side, in a buffer of its own:
 * ARGB8888, premultiplied, as wl_shm has it. Written by write(), as the
 * cursor image's is, the buffer being made once and never drawn into. */
static struct wl_buffer *icon_buffer(struct BackendHostState *hs,
									 const AppIcon *ic, int s)
{
	const size_t n      = (size_t)s * (size_t)s;
	uint8_t *rgba       = malloc(n * 4u);
	uint32_t *px        = malloc(n * 4u);
	struct wl_buffer *b = NULL;
	const int fd =
		rgba && px ? memfd_create("fenestal-icon", MFD_CLOEXEC) : -1;
	if (fd >= 0) {
		app_icon_fit(ic, s, s, rgba);
		for (size_t i = 0; i < n; i++) {
			const uint8_t *c  = rgba + i * 4u;
			const uint32_t al = c[3];
			uint32_t v        = al << 24;
			for (int k = 0; k < 3; k++)
				v |= ((c[k] * al + 127u) / 255u) << (16 - 8 * k);
			px[i] = v;
		}
		if (write(fd, px, n * 4u) == (ssize_t)(n * 4u)) {
			struct wl_shm_pool *pool =
				wl_shm_create_pool(hs->shm, fd, (int32_t)(n * 4u));
			if (pool) {
				b = wl_shm_pool_create_buffer(pool, 0, s, s, s * 4,
											  WL_SHM_FORMAT_ARGB8888);
				wl_shm_pool_destroy(pool);
			}
		}
		close(fd);
	}
	free(px);
	free(rgba);
	return b;
}

/* [main] fnl_set_icon(), through xdg_toplevel_icon_v1, and nothing where
 * the compositor does not offer it: there the window's icon is the desktop
 * entry's that the app_id names. The protocol takes square buffers alone,
 * so a set's square pictures go as they are, each size the compositor asked
 * for as a fitted one beside them, and two sizes fitted where neither gave
 * one. The icon object goes once it is set, which keeps the window's icon;
 * its buffers are kept until the next.
 *
 * Double-buffered: it takes effect with the window surface's next commit,
 * which after a move only the render thread's flush makes. Counted as the
 * size bounds are (wl_apply_size_bounds()), and a frame asked for, since a
 * window at rest makes no commit of its own. */
static void wl_set_icon(App *a)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = p->host;
	if (!hs->icon_manager || !hs->shm || !p->xdg_toplevel)
		return;
	struct xdg_toplevel_icon_v1 *icon = NULL;
	struct wl_buffer *bufs[WL_ICON_BUFS];
	int n = 0;
	if (a->icon) {
		int sizes[WL_ICON_BUFS], ns = 0;
		for (int i = 0; i < a->icon->count; i++)
			if (a->icon->img[i].w == a->icon->img[i].h)
				sizes[ns++] = a->icon->img[i].w;
		for (int i = 0; i < hs->icon_size_n; i++) {
			int k = 0;
			while (k < ns && sizes[k] != hs->icon_sizes[i])
				k++;
			if (k == ns)
				sizes[ns++] = hs->icon_sizes[i];
		}
		if (ns == 0) {
			sizes[ns++] = 64;
			sizes[ns++] = 128;
		}
		icon = xdg_toplevel_icon_manager_v1_create_icon(hs->icon_manager);
		for (int i = 0; icon && i < ns; i++) {
			struct wl_buffer *b = icon_buffer(hs, a->icon, sizes[i]);
			if (!b)
				continue;
			xdg_toplevel_icon_v1_add_buffer(icon, b, 1);
			bufs[n++] = b;
		}
	}
	xdg_toplevel_icon_manager_v1_set_icon(hs->icon_manager, p->xdg_toplevel,
										  icon);
	if (icon)
		xdg_toplevel_icon_v1_destroy(icon);
	for (int i = 0; i < p->icon_buf_n; i++)
		wl_buffer_destroy(p->icon_bufs[i]);
	memcpy(p->icon_bufs, bufs, (size_t)n * sizeof bufs[0]);
	p->icon_buf_n = n;
	fnl_atomic_add_u32(&p->hint_gen, 1);
	fnl_atomic_store_bool(&p->hint_dirty, true);
	fnl_invalidate(a);
}

/* The host's half: the connection and its globals, the seat and its devices,
 * the event loop and the repeat timer. One a program. */
static void wl_host_close(App *a);

static FnlResult wl_host_open(App *a)
{
	/* Before anything is built, so that a machine without the library is
	 * refused as a session without a compositor is, with nothing shown, and
	 * fnl_init() steps down to the next backend. Host::backend_host stays
	 * NULL, which wl_host_close() takes for nothing to release. */
	const char *missing = wl_dyn_load();
	if (missing)
		return fnl_fail(FNL_ERR_NO_DISPLAY, "%s", missing);

	struct BackendHostState *hs = calloc(1, sizeof *hs);
	if (!hs)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"out of memory for the Wayland host state");
	a->host->backend_host = hs;
	/* Not the calloc's zero, which is stdin: wl_host_close() closes whatever
	 * is not negative. */
	loop_init(&hs->loop);
	hs->wake.fd = hs->wake.wfd = -1;
	hs->uevent_fd = -1;
	hs->clip_fd   = -1;
	hs->axis_source = -1; /* not the calloc's zero, which is WHEEL */
	/* By chance and not by pid, which is the same small number for every
	 * program in a sandbox of its own. The pid and the time where the system
	 * gives no chance. */
	uint64_t mark = 0;
	if (getentropy(&mark, sizeof mark) != 0)
		mark = (uint64_t)getpid() << 32 ^ (uint64_t)(now_seconds() * 1e6);
	snprintf(hs->clip_marker, sizeof hs->clip_marker,
			 "application/x-fenestal-owner-%016" PRIx64, mark);
	hs->repeat_rate  = REPEAT_RATE_DEFAULT;
	hs->repeat_delay = REPEAT_DELAY_DEFAULT;

	/* The wakeup first. Any failure from here unwinds through
	 * wl_host_close(), which copes with every prefix of what this builds --
	 * and must, because a NO_DISPLAY refusal makes fnl_init() step to the
	 * next backend without calling host_close() on this one. */
	FnlResult rc = loop_wake_create(&hs->wake);
	if (rc == FNL_OK)
		rc = connect_display(a);
	if (rc == FNL_OK)
		rc = create_loop(a);
	if (rc < 0) {
		wl_host_close(a);
		return rc;
	}
	return FNL_OK;
}

/* The window's half: its surface, its xdg objects and its frames, on the
 * host's connection. A second window is another of these on the same display
 * and seat; the seat's input is routed to it by the enter/leave its surface
 * gets (DESIGN *A second window*). */
static FnlResult wl_window_open(App *a)
{
	struct BackendState *p = calloc(1, sizeof *p);
	if (!p)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY, "out of memory for the "
											   "Wayland backend state");
	a->backend_state = p;
	p->host          = app_backend_host(a);
	p->feedback_cur  = -1;

	/* Open before fnl_window_create() links it into Host::windows, so the
	 * seat's events for its surface -- which arrive as soon as the window is
	 * mapped, inside create_window() -- find it (win_for_surface()). */
	p->open_next = a->host->backend_host->open_list;
	a->host->backend_host->open_list = a;

	/* The data device and the text input, once, when the first window asks:
	 * they are the seat's and their events are routed by the host
	 * (seat_extras()). */
	seat_extras(a->host);

	FnlResult rc = create_window(a);
	if (rc < 0) {
		/* Unwound by fnl_window_create() through window_close(); only the
		 * open list is this function's to give back, and window_close() takes
		 * it out. */
		return rc;
	}
	return FNL_OK;
}

static void wl_wakeup(App *a)
{
	/* Reachable from a signal handler at any point, and wl_host_close()
	 * leaves NULL behind. */
	if (a->backend_state)
		loop_wake(&app_backend_host(a)->wake);
}

/* A flush that found the socket full leaves what this thread buffered -- a
 * title, a size floor -- for the next wake, which may be a long way off; so
 * the display is watched for room until a flush gets through. Armed only
 * then: the set is level-triggered, and EPOLLOUT on a socket with room would
 * end every wait at once. A refused loop_mod leaves it as it was, and the
 * requests wait for the next wake as before. */
static void display_watch_out(struct BackendHostState *hs, bool on)
{
	if (hs->display_out == on)
		return;
	const int fd = wl_display_get_fd(hs->display);
	if (loop_mod(&hs->loop, fd, on))
		hs->display_out = on;
}

/* prepare_read/read_events is the form that lets the render thread call
 * wl_display_flush concurrently without losing a wakeup. */
static void wl_pump(App *a, int timeout_ms)
{
	struct BackendHostState *hs = app_backend_host(a);
	struct wl_display *d        = hs->display;

	/* prepare_read refuses while the queue holds events, and dispatch_pending
	 * stops draining once the display has latched an error: return without
	 * arming a read, and let the caller's error check end the loop. */
	bool dispatched = false;
	while (wl_display_prepare_read(d) != 0) {
		if (wl_display_dispatch_pending(d) < 0)
			return;
		dispatched = true;
	}
	display_watch_out(hs, wl_display_flush(d) < 0 && errno == EAGAIN);

	/* For ever, unless a paste's owner owes its next piece or a copy's reader
	 * the next of its room, a held key is repeating, or the caller's own loop
	 * asked to be back sooner (fnl_pump()). */
	const double repeat_at = hs->repeat_armed ? hs->repeat_due : -1.0;
	int wait_ms = loop_wait_ms(clip_due(hs), repeat_at);
	if (timeout_ms >= 0 && (wait_ms < 0 || timeout_ms < wait_ms))
		wait_ms = timeout_ms;
	/* Events another thread's read left in this queue -- the driver's
	 * window-system code reads the socket on the render thread -- were
	 * dispatched above, and the turn is theirs: it looks at the socket
	 * and returns, where a wait would hold a close among them, which
	 * wakes nobody from this thread, for whatever arrives next. */
	if (dispatched)
		wait_ms = 0;
	LoopEvent evs[LOOP_EVENTS];
	int n = loop_wait(&hs->loop, evs, LOOP_EVENTS, wait_ms);

	/* n < 0 (EINTR) leaves all of these clear, and the read is cancelled. */
	unsigned display_ev = 0;
	bool woken          = false;
	bool paste          = false;
	bool uevent         = false;
	for (int i = 0; i < n; i++) {
		if (evs[i].fd == hs->wake.fd)
			woken = true;
		else if (evs[i].fd == hs->clip_fd)
			paste = true;
		else if (evs[i].fd == hs->uevent_fd)
			uevent = true;
		/* What is not the display's may be a caller's watch, which
		 * fnl_pump() dispatches; anything else is taken for the display's. */
		else if (evs[i].fd == wl_display_get_fd(d) ||
				 (!clip_out_hit(hs, evs[i].fd) &&
				  !loop_watch_hit(a->host, &evs[i])))
			display_ev |= evs[i].events;
	}

	/* On hangup and error too: wl_display_read_events() then latches the
	 * display error, which ends the main loop. A bare cancel_read would leave
	 * the wait returning the same events for ever. Room alone (LOOP_OUT) is
	 * a cancel: the next turn's flush is what it was for. */
	if (display_ev & (LOOP_IN | LOOP_ERR | LOOP_HUP))
		wl_display_read_events(d);
	else
		wl_display_cancel_read(d); /* woken by the wakeup, or poll failed */

	if (woken)
		loop_wake_drain(&hs->wake);

	wl_display_dispatch_pending(d);

	/* The captured windows' cursor hints, one request for however many
	 * relative reports the dispatch carried. */
	for (App *w = a->host->windows; w; w = w->next)
		wl_hint_flush(w);

	/* After the dispatch: a release in this same turn has then stopped the
	 * repeat. The repeat is the focused window's, and one however many
	 * periods the turn was late by. */
	if (hs->repeat_armed && now_seconds() >= hs->repeat_due)
		key_repeat_fire(hs);
	/* Guarded again: a dispatch above may have finished or dropped it. */
	if (paste && hs->clip_fd >= 0)
		clip_readable(hs);
	if (hs->clip_fd >= 0 && clip_in_expired(&hs->clip))
		clip_finish(hs, false);
	clip_outs_run(hs);
	/* A GPU that came or went is every window's, and the drain is the shared
	 * one X11 uses. At pump time the host's open list and Host::windows hold
	 * the same windows: a window is linked only after its open succeeds. */
	if (uevent && hs->uevent_fd >= 0)
		loop_uevent_drain(a, hs->uevent_fd);
}

/* fnl_watch()'s three, over the host's set (backend/loop.h). */
static bool wl_watch_add(App *a, FnlWatch *w)
{
	return loop_watch_add(&app_backend_host(a)->loop, w);
}

static bool wl_watch_set(App *a, FnlWatch *w, uint32_t was)
{
	return loop_watch_set(&app_backend_host(a)->loop, w, was);
}

static void wl_watch_del(App *a, FnlWatch *w)
{
	loop_watch_del(&app_backend_host(a)->loop, w);
}

/* [render] Safe against the pump's prepare_read and dispatch. After the
 * present, where the frames go into a subsurface, the window's own state is
 * committed too: the frame is the subsurface's and already shown, so the
 * ack that answers it and the geometry that describes it follow it. */
static void wl_flush(App *a)
{
	struct BackendState *p = a->backend_state;
	if (p->presenting) {
		p->presenting = false;
		/* Onto the window's surface itself the present just committed it,
		 * and another commit would be an empty one a frame -- unless a hint
		 * was marshalled after the count was taken (hint_gen): it may not
		 * have ridden on the commit, and nothing else latches it. */
		const bool hint = fnl_atomic_load_bool(&p->hint_dirty);
		uint32_t hint_gen = 0;
		if (hint) {
			/* The flag down before the count is read: a request between the
			 * two is then in the count, and one after it leaves the flag up
			 * for the next flush. */
			fnl_atomic_store_bool(&p->hint_dirty, false);
			hint_gen = fnl_atomic_load_u32(&p->hint_gen);
		}
		if (p->parent_dirty ||
			(hint && (p->present != p->surface ||
					  hint_gen != p->hint_present_gen))) {
			p->parent_dirty = false;
			wl_surface_commit(p->surface);
		}
		/* The hint sent is latched now, and one held back for it goes. */
		if (hint) {
			fnl_atomic_store_bool(&p->hint_inflight, false);
			if (fnl_atomic_load_bool(&p->hint_waiting)) {
				fnl_atomic_store_bool(&p->hint_waiting, false);
				app_wakeup(a);
			}
		}
	}
	if (wl_display_flush(p->host->display) < 0 && errno == EAGAIN)
		/* No room on the socket: the pump's next turn flushes again and
		 * arms the out watch, so ask for one rather than leave the tail
		 * of this commit unread until some other event comes. */
		app_wakeup(a);
}

/* ---- a surface of their own for the frames -------------------------------
 *
 * A surface one GPU has presented into is not always one another can: on
 * GNOME Shell 50.1 a window moved from RADV or radeonsi to lavapipe keeps
 * the last hardware frame for the rest of its life -- every lavapipe frame
 * reported presented and none shown, and the way back to RADV not shown
 * either -- while lavapipe on a new window draws, and so does the same move
 * with Mesa's commit timing off (MESA_VK_WSI_DEBUG=nowlts). So from the
 * first move on the frames go into a subsurface, made anew at each move, as
 * Win32's go into a child window (FnlBackendVtbl::present_window_renew).
 *
 * The window's surface keeps everything else. Its buffer is one transparent
 * pixel stretched over the surface by its viewport, so the input, the
 * outputs it is on, the pointer lock and the fractional scale stay its, and
 * the subsurface takes no input. Desynchronized: the driver commits the
 * subsurface on its own, FIFO barriers and all, which a synchronized one
 * would hold for a commit of the window's. Without a viewporter the pixel
 * cannot cover the window, and the frames stay on the window's surface. */

/* One transparent pixel, ARGB8888 -- the format every compositor takes. */
static struct wl_buffer *backing_buffer(struct BackendState *p)
{
	const int fd = memfd_create("fenestal-backing", MFD_CLOEXEC);
	if (fd < 0)
		return NULL;
	struct wl_buffer *b = NULL;
	if (ftruncate(fd, 4) == 0) {
		struct wl_shm_pool *pool = wl_shm_create_pool(p->host->shm, fd, 4);
		if (pool) {
			b = wl_shm_pool_create_buffer(pool, 0, 1, 1, 4,
										  WL_SHM_FORMAT_ARGB8888);
			wl_shm_pool_destroy(pool);
		}
	}
	close(fd);
	return b;
}

/* The subsurface the frames went into, kept under the one made next with
 * the last frame it showed -- the compositor keeps a buffer its client
 * destroyed on screen, measured on GNOME (above) -- until that one has
 * shown a frame (present_settle()). Where it has shown none -- a second
 * renew in one move, a surface or a device that would not build and the
 * way back -- the one kept before it is still the last frame on screen,
 * and stays; the empty one goes. The window's own surface is named again.
 * A frame callback asked of the surface left is answered as if it had
 * come, or the next frame would wait it out; the proxy is left to
 * frame_done() and close(), and one left there before it is destroyed
 * here (BackendState::frame_cb_orphan). */
static void present_drop(App *a)
{
	struct BackendState *p = a->backend_state;
	if (p->present == p->surface)
		return;
	fnl_mutex_lock(&a->lock);
	/* The first renew keeps the window's own surface rather than one in
	 * present_old, and owes it the backing until this one has shown. */
	const bool unshown =
		(p->present_old || p->backing_owed) && !p->present_old_shown;
	struct wl_callback *displaced = NULL;
	if (p->frame_cb) {
		displaced          = p->frame_cb_orphan;
		p->frame_cb_orphan = p->frame_cb;
		p->frame_cb        = NULL;
		p->frame_ready     = true;
		fnl_cond_signal(&a->cond);
	}
	p->present_old_marked = p->present_old_shown = false;
	fnl_mutex_unlock(&a->lock);
	if (displaced)
		wl_callback_destroy(displaced);
	if (unshown) {
		wp_viewport_destroy(p->present_viewport);
		wl_subsurface_destroy(p->present_sub);
		wl_surface_destroy(p->present);
	} else {
		present_old_drop(p);
		p->present_old_viewport = p->present_viewport;
		p->present_old_sub      = p->present_sub;
		p->present_old          = p->present;
	}
	p->present_viewport = NULL;
	p->present_sub      = NULL;
	p->present          = p->surface;
}

/* [render] Between the old renderer's surface and the new one's. */
static void wl_present_window_renew(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->viewport || !p->host->subcompositor || !p->host->shm) {
		if (!p->renew_refused)
			fnl_log(FNL_LOG_INFO,
					"no %s here, so the frames of every GPU "
					"go into the window's own surface",
					!p->viewport        ? "viewporter"
					: !p->host->subcompositor ? "subcompositor"
										: "shm");
		p->renew_refused = true;
		return;
	}
	if (!p->backing) {
		p->backing = backing_buffer(p);
		if (!p->backing) {
			fnl_log(FNL_LOG_WARN,
					"no buffer for the window's own surface "
					"(%s), so the frames stay on it",
					strerror(errno));
			return;
		}
	}
	/* Attached once the first subsurface has shown a frame
	 * (present_settle()), not now: until then the window's own last frame
	 * stays on its surface, under that subsurface. Owed whenever the
	 * frames are still there -- a renew that failed before making its
	 * subsurface left them so, and this one brings the first. */
	if (p->present == p->surface)
		p->backing_owed = true;
	present_drop(a);

	struct wl_surface *s   = wl_compositor_create_surface(p->host->compositor);
	struct wl_region *none = wl_compositor_create_region(p->host->compositor);
	if (!s || !none) {
		/* No memory for the move's surface: the frames stay on the window's
		 * own, as where no subcompositor is bound, which present_drop() has
		 * just made the presenting one. */
		if (none)
			wl_region_destroy(none);
		if (s)
			wl_surface_destroy(s);
		fnl_log(FNL_LOG_WARN, "no proxy for the move's surface; the frames "
							  "stay on the window's own");
		return;
	}
	wl_surface_set_input_region(s, none);
	wl_region_destroy(none);
	p->present_sub =
		wl_subcompositor_get_subsurface(p->host->subcompositor, s, p->surface);
	p->present_viewport = NULL;
	if (p->present_sub)
		p->present_viewport =
			wp_viewporter_get_viewport(p->host->viewporter, s);
	if (!p->present_sub || !p->present_viewport) {
		if (p->present_sub)
			wl_subsurface_destroy(p->present_sub);
		p->present_sub = NULL;
		wl_surface_destroy(s);
		fnl_log(FNL_LOG_WARN, "no proxy for the move's subsurface; the frames "
							  "stay on the window's own");
		return;
	}
	wl_subsurface_set_desync(p->present_sub);
	p->present_src_w = p->present_src_h = 0;
	if (p->applied_vp_w > 0)
		wp_viewport_set_destination(p->present_viewport, p->applied_vp_w,
									p->applied_vp_h);
	p->present = s;
	if (a->applied_geo_w > 0)
		present_opaque(a, a->applied_geo_w, a->applied_geo_h, a->applied_geo_m);
	/* The subsurface joins the window with the window's next commit. */
	p->parent_dirty = false;
	wl_surface_commit(p->surface);
	wl_display_flush(p->host->display);
}

/* [render] The frames' surface shows the top-left `extent` of a buffer
 * larger than it (App::buffer), and the whole buffer otherwise. In buffer
 * pixels, which beside a viewport are the surface's with no buffer scale.
 * Sent just before the present, whose commit carries the buffer, so the
 * rectangle never meets a smaller one. The window's own surface, once it
 * shows the backing pixel instead, has its rectangle taken off with that
 * attach (present_settle()). */
static bool crop_apply(App *a)
{
	struct BackendState *p = a->backend_state;
	const bool own         = p->present == p->surface;
	struct wp_viewport *vp = own ? p->viewport : p->present_viewport;
	int *aw                = own ? &p->src_w : &p->present_src_w;
	int *ah                = own ? &p->src_h : &p->present_src_h;
	const int w            = a->buffer.w > 0 ? a->extent.w : 0;
	const int h            = a->buffer.w > 0 ? a->extent.h : 0;
	if (!vp || (w == *aw && h == *ah))
		return false;
	if (w > 0)
		wp_viewport_set_source(vp, 0, 0, wl_fixed_from_int(w),
							   wl_fixed_from_int(h));
	else
		wp_viewport_set_source(vp, wl_fixed_from_int(-1), wl_fixed_from_int(-1),
							   wl_fixed_from_int(-1), wl_fixed_from_int(-1));
	*aw = w;
	*ah = h;
	return true;
}

/* [render] Double-buffered either way: it takes effect with the commit that
 * carries the buffer it describes. */
static bool wl_apply_scale(App *a)
{
	struct BackendState *p = a->backend_state;
	/* A hint or an ack waits on the window surface's own commit, which a
	 * flush is what makes (wl_flush()): the answer must say "changed"
	 * although nothing of the surface's did. */
	const bool owed = p->parent_dirty ||
					  (p->present != p->surface &&
					   fnl_atomic_load_bool(&p->hint_dirty));
	if (p->viewport) {
		bool changed = crop_apply(a);
		/* Onto the *surface*: the window plus the grab ring. */
		int vw = a->draw_w + 2 * a->draw_margin;
		int vh = a->draw_h + 2 * a->draw_margin;
		if (vw == p->applied_vp_w && vh == p->applied_vp_h)
			return changed || owed;
		wp_viewport_set_destination(p->viewport, vw, vh);
		/* And the frames' own, where they have a surface of their own: the
		 * window's pixel and the frame cover the same surface. */
		if (p->present_viewport) {
			wp_viewport_set_destination(p->present_viewport, vw, vh);
			p->parent_dirty = true;
		}
		p->applied_vp_w = vw;
		p->applied_vp_h = vh;
		return true;
	}

	if (a->draw_scale120 == a->applied_scale120)
		return owed;
	/* clamp_buffer_scale120() made this a whole multiple of 120, and 120
	 * itself where there is no set_buffer_scale. */
	wl_surface_set_buffer_scale(p->surface, a->draw_scale120 / 120);
	a->applied_scale120 = a->draw_scale120;
	return true;
}

static FnlResult wl_check_error(App *a)
{
	struct BackendState *p = a->backend_state;
	int err                = wl_display_get_error(p->host->display);
	if (!err)
		return FNL_OK;

	uint32_t id                      = 0;
	const struct wl_interface *iface = NULL;
	uint32_t code = wl_display_get_protocol_error(p->host->display, &iface,
												&id);
	return fnl_fail(FNL_ERR_NO_DISPLAY,
					"wayland error %d: %s code %u on object %u", err,
					iface ? iface->name : "(none)", code, id);
}

/* The window's close: its surface, its xdg objects and its frames, given back
 * before the host's managers that made them go (wl_host_close). Innermost
 * first, and every step conditional: it is also the failure path out of
 * wl_window_open(). What the seat held for it is given back too: the focus,
 * the pointer and any paste it was waiting for would otherwise name a window
 * that is gone. */
static void wl_window_close(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p)
		return;

	struct BackendHostState *hs = p->host;

	/* Out of the host's open list first: nothing the events below dispatch may
	 * find it there and hand it work. */
	for (App **at = &hs->open_list; *at;
		 at = &(*at)->backend_state->open_next) {
		if (*at == a) {
			*at = p->open_next;
			break;
		}
	}
	p->open_next = NULL;

	release_pointer_capture(a);
	/* The host's transaction is the focused window's: dropping it while
	 * another window has the input method enabled would lose a commit that
	 * arrived in one pump turn and is applied in the next. The focused case
	 * drops it below. */
	if (hs->ti_enabled_for == a)
		ti_drop(hs);
	/* Nor does the input method's: disabled for it here. */
	if (hs->ti_window == a) {
		hs->ti_window = NULL;
		ti_apply(hs);
	}

	if (hs->kb_window == a) {
		/* No leave comes with a close: the repeat it may have armed
		 * would go to whichever window has the keyboard next. */
		key_repeat_stop(hs);
		hs->kb_window  = NULL;
		hs->kb_focused = false;
	}
	if (hs->ptr_window == a) {
		hs->ptr_window     = NULL;
		hs->pointer_inside = false; /* no enter is in force for a gone window */
	}
	/* A contact on a window going away: nothing is posted to it, and the
	 * rest of the contact is nobody's. */
	if (hs->touch_window == a)
		hs->touch_window = NULL;
	for (int i = hs->touch_n - 1; i >= 0; i--)
		if (hs->touches[i].win == a)
			touch_forget(hs, i);
	/* A tool over it likewise, until its next proximity names a window. */
	for (int i = 0; i < WL_TABLET_TOOLS; i++) {
		WlTool *t = &hs->tools[i];
		if (t->entering == a)
			t->entering = NULL;
		if (t->win != a)
			continue;
		t->win    = NULL;
		t->posted = 0;
		t->shape  = 0;
		if (hs->pen == t)
			hs->pen = NULL;
	}
	if (hs->cursor_image_of == a)
		hs->cursor_image_of = NULL;
	/* The selection is this program's, but the copy is this window's: the
	 * source goes, and the selection ends with it. The offer that was our
	 * selection is a proxy of this client's -- the compositor clears the
	 * selection, not the proxy -- so it is destroyed here as any other
	 * offer is; the selection(NULL) that says so may still be unread, and
	 * the slot is cleared so a paste asked now answers empty instead of
	 * calling into an object that is gone. */
	if (hs->clip_owner == a) {
		hs->clip_owner = NULL;
		clip_text_drop(hs->clip_text);
		hs->clip_text = NULL;
		if (hs->offer_sel_ours) {
			if (hs->offer_sel)
				wl_data_offer_destroy(hs->offer_sel);
			hs->offer_sel      = NULL;
			hs->offer_sel_kind = 0;
			hs->offer_sel_ours = false;
		}
		if (hs->clip_source) {
			wl_data_source_destroy(hs->clip_source);
			hs->clip_source = NULL;
		}
	}
	/* Its request goes with it; a paste it was the buffer's owner for is
	 * still the other waiters' answer, so another takes it over. With none,
	 * the transfer is given up as it was. */
	p->clip_waiting = false;
	if (hs->clip_waiter == a) {
		hs->clip_waiter = NULL;
		for (App *w = hs->open_list; w; w = w->backend_state->open_next)
			if (w->backend_state->clip_waiting) {
				hs->clip_waiter = w;
				break;
			}
		if (!hs->clip_waiter) {
			clip_close(hs);
			clip_in_free(&hs->clip);
		}
	}

	if (p->decoration)
		zxdg_toplevel_decoration_v1_destroy(p->decoration);
	wl_output_hdr_close(p);
	/* The frames' subsurfaces before the surface they are over. */
	present_old_drop(p);
	if (p->present && p->present != p->surface) {
		wp_viewport_destroy(p->present_viewport);
		wl_subsurface_destroy(p->present_sub);
		wl_surface_destroy(p->present);
	}
	if (p->frame_cb)
		wl_callback_destroy(p->frame_cb);
	if (p->frame_cb_orphan)
		wl_callback_destroy(p->frame_cb_orphan);
	if (p->backing)
		wl_buffer_destroy(p->backing);
	if (p->fractional)
		wp_fractional_scale_v1_destroy(p->fractional);
	if (p->viewport)
		wp_viewport_destroy(p->viewport);
	for (int i = 0; i < WL_FEEDBACK_SLOTS; i++)
		if (p->feedback[i].fb)
			wp_presentation_feedback_destroy(p->feedback[i].fb);
	if (p->activation_token) {
		xdg_activation_token_v1_destroy(p->activation_token);
		p->activation_token = NULL;
	}
	if (p->xdg_toplevel)
		xdg_toplevel_destroy(p->xdg_toplevel);
	for (int i = 0; i < p->icon_buf_n; i++)
		wl_buffer_destroy(p->icon_bufs[i]);
	if (p->xdg_surface)
		xdg_surface_destroy(p->xdg_surface);
	if (p->surface)
		wl_surface_destroy(p->surface);

	free(p);
	a->backend_state = NULL;
}

/* The host's close: the connection, its globals, the seat and its devices and
 * the event loop. Innermost first, and every step conditional: it is also the
 * failure path out of wl_host_open(). */
static void wl_host_close(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (!hs)
		return;

	/* The selection and the paste the seat held: a source's data is the host,
	 * so its listeners still run until it is destroyed here. */
	if (hs->clip_source)
		wl_data_source_destroy(hs->clip_source);
	if (hs->clip_sync)
		wl_callback_destroy(hs->clip_sync);
	if (hs->offer_new)
		wl_data_offer_destroy(hs->offer_new);
	if (hs->offer_sel)
		wl_data_offer_destroy(hs->offer_sel);
	if (hs->clip_fd >= 0)
		close(hs->clip_fd);
	clip_in_free(&hs->clip);
	for (int i = 0; i < CLIP_OUT_MAX; i++)
		if (hs->clip_outs[i].text)
			clip_out_end(hs, &hs->clip_outs[i]);
	clip_text_drop(hs->clip_text);

	/* Before the cursor-shape manager and the seat they were made with. No
	 * window is left for a tool to be over, so it posts nothing. */
	tablets_drop(hs);
	if (hs->tablet_manager)
		zwp_tablet_manager_v2_destroy(hs->tablet_manager);
	if (hs->ti)
		zwp_text_input_v3_destroy(hs->ti);
	if (hs->ti_manager)
		zwp_text_input_manager_v3_destroy(hs->ti_manager);
	if (hs->dd)
		wl_data_device_destroy(hs->dd);
	if (hs->ddm)
		wl_data_device_manager_destroy(hs->ddm);
	if (hs->decoration_manager)
		zxdg_decoration_manager_v1_destroy(hs->decoration_manager);
	if (hs->pointer_constraints)
		zwp_pointer_constraints_v1_destroy(hs->pointer_constraints);
	if (hs->relative_manager)
		zwp_relative_pointer_manager_v1_destroy(hs->relative_manager);
	if (hs->shm)
		wl_shm_destroy(hs->shm);
	if (hs->subcompositor)
		wl_subcompositor_destroy(hs->subcompositor);
	if (hs->fractional_manager)
		wp_fractional_scale_manager_v1_destroy(hs->fractional_manager);
	if (hs->viewporter)
		wp_viewporter_destroy(hs->viewporter);
	if (hs->pointer_warp)
		wp_pointer_warp_v1_destroy(hs->pointer_warp);
	if (hs->icon_manager)
		xdg_toplevel_icon_manager_v1_destroy(hs->icon_manager);
	if (hs->color_manager)
		wp_color_manager_v1_destroy(hs->color_manager);
	if (fnl_atomic_load_ptr(&hs->presentation))
		wp_presentation_destroy(fnl_atomic_load_ptr(&hs->presentation));
	for (int i = 0; i < hs->presentation_retired_n; i++)
		wp_presentation_destroy(hs->presentation_retired[i]);
	if (hs->cursor_device)
		wp_cursor_shape_device_v1_destroy(hs->cursor_device);
	if (hs->cursor_viewport)
		wp_viewport_destroy(hs->cursor_viewport);
	if (hs->cursor_surface)
		wl_surface_destroy(hs->cursor_surface);
	if (hs->cursor_buffer)
		wl_buffer_destroy(hs->cursor_buffer);
	if (hs->cursor_shape_manager)
		wp_cursor_shape_manager_v1_destroy(hs->cursor_shape_manager);
	if (hs->pointer)
		release_pointer(hs->pointer);
	if (hs->touch)
		release_touch(hs->touch);
	if (hs->keyboard)
		release_keyboard(hs->keyboard);
	if (hs->seat)
		wl_seat_destroy(hs->seat);
	for (int i = 0; i < hs->output_count; i++)
		release_output(hs->outputs[i].handle);
	if (hs->activation)
		xdg_activation_v1_destroy(hs->activation);
	if (hs->wm_base)
		xdg_wm_base_destroy(hs->wm_base);
	if (hs->compositor)
		wl_compositor_destroy(hs->compositor);
	if (hs->registry)
		wl_registry_destroy(hs->registry);
	if (hs->display)
		wl_display_disconnect(hs->display);

	/* The wakeup and the set's descriptors close unless a signal handler could
	 * still be on its way to them: one that loaded the App pointer on some
	 * other thread before teardown cleared it must not write() to a closed --
	 * or recycled -- descriptor number. app_teardown() waits every handler
	 * out and then clears the host's installed_signals; only a handler
	 * stopped where it stands, past the wait's bound, leaves the two open
	 * until exit. */
	if (!app_signals_installed(a)) {
		loop_destroy(&hs->loop);
		loop_wake_destroy(&hs->wake);
		if (hs->uevent_fd >= 0)
			close(hs->uevent_fd);
	}

	free(hs);
	a->host->backend_host = NULL;
}

/* A Wayland client is not told whether it is shown: the compositor stops
 * inviting frames, and surface_frame_wait() timing out is that fact arriving.
 * So this says yes. */
static bool wl_window_on_screen(const App *a)
{
	(void)a;
	return true;
}

/* xdg_toplevel has no state for minimized, and its suspended (version 6)
 * says the window is not repainted without saying why. Nor is a minimize this
 * client asked for an answer: a compositor may ignore it, and tells nobody of
 * the restore. */
static FnlHiddenReason wl_hidden_reason(const App *a)
{
	(void)a;
	return FNL_HIDDEN_UNKNOWN;
}

/* EDGE_NONE maps to the protocol's zero, "the compositor picks", which
 * wl_begin_resize() never passes. */
static const uint32_t WL_EDGE[EDGE_COUNT] = {
	[EDGE_NONE] = XDG_TOPLEVEL_RESIZE_EDGE_NONE,
	[EDGE_T]    = XDG_TOPLEVEL_RESIZE_EDGE_TOP,
	[EDGE_B]    = XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM,
	[EDGE_L]    = XDG_TOPLEVEL_RESIZE_EDGE_LEFT,
	[EDGE_R]    = XDG_TOPLEVEL_RESIZE_EDGE_RIGHT,
	[EDGE_TL]   = XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT,
	[EDGE_TR]   = XDG_TOPLEVEL_RESIZE_EDGE_TOP_RIGHT,
	[EDGE_BL]   = XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_LEFT,
	[EDGE_BR]   = XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT,
};

/* The serial of the press being handed over: the left button's while it is
 * held, and the last press of any button otherwise. A compositor checks the
 * serial against the press that began the pointer's grab, and a second button
 * pressed inside a titlebar press's drag slop must not replace it. */
static uint32_t grab_serial(const struct BackendState *p)
{
	return p->left_held ? p->left_serial : p->button_serial;
}

/* The pen's tip, where its down was the serial handed over: tablet-v2
 * promises the client no up while the compositor holds the grab, so the tip
 * is released now, as touch_end() releases a contact's press, and taken off
 * what is held as well as what was posted -- an up that comes later then
 * posts nothing, and the tool's next down is a press. */
static void pen_handed_over(struct BackendHostState *hs, App *a)
{
	WlTool *t              = hs->pen;
	struct BackendState *p = a->backend_state;
	if (!t || t->win != a || !(t->posted & FNL_PEN_TIP) || !p->left_held ||
		p->left_serial != t->down_serial)
		return;
	t->held &= ~(uint32_t)FNL_PEN_TIP;
	t->posted &= ~(uint32_t)FNL_PEN_TIP;
	p->left_held   = false;
	const double x = win_pt(a, t->sx), y = win_pt(a, t->sy);
	app_pointer_button(a, FNL_BUTTON_LEFT, false, x, y, 0);
	app_pen(a, x, y, 0.0f, t->tilt_x, t->tilt_y,
			FNL_PEN_IN_RANGE | tool_flags(t));
}

/* What is still held once the pen's and the touch's are let go -- the
 * mouse's press that started it, and any other: the compositor's grab takes
 * the release and sends the window none, so each is released now, as
 * Win32's on_capture_lost() does, or the caller holds the button, and no
 * finger is the pointer here (touch_down()), until it is next pressed. A
 * release the compositor does send later says so again. */
static void buttons_handed_over(App *a)
{
	a->backend_state->left_held         = false;
	a->backend_state->host->ptr_buttons = 0;
	const double x = win_pt(a, a->ptr_x), y = win_pt(a, a->ptr_y);
	for (int b = FNL_BUTTON_LEFT; b <= FNL_BUTTON_RIGHT; b++)
		if (a->buttons_down & (1u << b))
			app_pointer_button(a, (FnlButton)b, false, x, y, 0);
}

/* A contact down on the window that has just been handed a move or a resize
 * is the compositor's from here, and it need send no more of it -- no up,
 * no cancel -- so it is ended now, and what comes of it later is ignored.
 * Reached from inside the contact's own press (a resize edge, deco_press())
 * and motion (the bar's drag, deco_drag()), after the press is posted and
 * with nothing of the decoration's left to do, and from the pump's request
 * for fnl_begin_move() or fnl_begin_resize(), outside App::lock. */
static void touch_handed_over(App *a)
{
	struct BackendHostState *hs = a->backend_state->host;
	pen_handed_over(hs, a);
	if (hs->touch_window == a) {
		/* The contact is cancelled to the caller -- a content press it
		 * moved the window from with fnl_begin_move(); a contact on the
		 * bar is the library's, and app_touch() posts nothing of it. */
		const int i = touch_find(hs, hs->touch_id);
		if (i >= 0) {
			const double x = hs->touches[i].x, y = hs->touches[i].y;
			touch_forget(hs, i);
			app_touch(a, FNL_EVENT_TOUCH_CANCEL, hs->touch_id, x, y, 1.0f);
		}
		/* And the window's other contacts: the grab may take the device,
		 * their ups then the compositor's, and no cancel need come. An up
		 * that does come later finds no contact, as one never seen. */
		for (int j = hs->touch_n - 1; j >= 0; j--)
			if (hs->touches[j].win == a)
				touch_cancel_one(hs, j);
		touch_end(hs);
	}
	buttons_handed_over(a);
}

static void wl_begin_move(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->xdg_toplevel || !p->host->seat)
		return;
	xdg_toplevel_move(p->xdg_toplevel, p->host->seat, grab_serial(p));
	touch_handed_over(a);
}

static void wl_begin_resize(App *a, Edge edge)
{
	struct BackendState *p = a->backend_state;
	if (!p->xdg_toplevel || !p->host->seat || edge <= EDGE_NONE ||
		edge >= EDGE_COUNT)
		return;
	xdg_toplevel_resize(p->xdg_toplevel, p->host->seat, grab_serial(p),
						WL_EDGE[edge]);
	touch_handed_over(a);
}

/* Double-buffered: the render thread's next commit applies it, so there is
 * nothing to flush. */
static void wl_apply_size_bounds(App *a)
{
	if (!a->backend_state->xdg_toplevel)
		return;
	int min_w, min_h;
	deco_min_window(a, false, &min_w, &min_h);
	xdg_toplevel_set_min_size(a->backend_state->xdg_toplevel, min_w, min_h);
	/* Double-buffered on the window's surface, which after a move only the
	 * flush commits. Counted as wl_hint_flush() counts, for wl_flush()'s
	 * sake: a size set after a present's commit is committed again. */
	fnl_atomic_add_u32(&a->backend_state->hint_gen, 1);
	fnl_atomic_store_bool(&a->backend_state->hint_dirty, true);
}

/* A session with neither variable is not taken for a Wayland one, although
 * wl_display_connect(NULL) would try "wayland-0" all the same: that guess
 * reaches the desktop's compositor from an ssh session or a console, which
 * have no business opening a window on it unasked. Named, it is still
 * tried (FNL_BACKEND=wayland). */
static const char *wl_absent(void)
{
	const char *d = getenv("WAYLAND_DISPLAY");
	const char *s = getenv("WAYLAND_SOCKET");
	return (d && d[0]) || (s && s[0]) ? NULL : "no WAYLAND_DISPLAY";
}

const FnlBackendVtbl fnl_backend_wayland = {
	.name            = "Wayland",
	.id              = BACKEND_WAYLAND,
	.key             = "wayland",
	.absent          = wl_absent,
	.host            = backend_noop_host,
	.gpu_drivers     = backend_noop_gpu_drivers,
	.gpu_driver_set  = backend_noop_gpu_driver_set,
	.gpu_driver_held = backend_noop_gpu_driver_held,
	/* A Wayland client owns its resize edges, so the window carries a
	 * transparent ring outside its geometry to be grabbed by. */
	.grab_ring = DECO_GRAB,
	/* wl_surface.frame; surface_frame_wait() blocks on it. */
	.invites = true,
	/* xdg_toplevel.set_fullscreen names an output; nothing else does. */
	.outputs_fullscreen_only = true,
	/* The process's: the one wl_display and its globals, the seat and its
	 * devices, the event loop; a window is a surface and its xdg objects on
	 * them. */
	.host_open               = wl_host_open,
	.host_close              = wl_host_close,
	.window_open             = wl_window_open,
	.window_close            = wl_window_close,
	.pump                    = wl_pump,
	.wakeup                  = wl_wakeup,
	.thread_join             = backend_thread_join,
	.watch_add               = wl_watch_add,
	.watch_set               = wl_watch_set,
	.watch_del               = wl_watch_del,
	.check_error             = wl_check_error,
	.flush                   = wl_flush,
	.present_pixels          = backend_noop_present_pixels,
	.set_geometry            = surface_set_geometry,
	.ack_configure           = surface_ack_configure,
	.frame_request           = surface_frame_request,
	.frame_cancel            = surface_frame_cancel,
	.present_window_renew    = wl_present_window_renew,
	.present_window_hold     = backend_noop,
	.present_due             = backend_noop,
	.frame_wait              = surface_frame_wait,
	.window_on_screen        = wl_window_on_screen,
	.hidden_reason           = wl_hidden_reason,
	.pointer_warp         = wl_pointer_warp,
	.apply_scale             = wl_apply_scale,
	.request_size            = request_window_size,
	.nudge_size              = backend_noop,
	.set_fullscreen          = wl_set_fullscreen,
	.set_maximized           = wl_set_maximized,
	.minimize                = wl_minimize,
	.modes                   = backend_noop_modes,
	.outputs                 = backend_published_outputs,
	.set_mode                = backend_noop_set_mode,
	.set_output              = wl_set_output,
	.set_fit                 = backend_noop,
	.begin_move              = wl_begin_move,
	.begin_resize            = wl_begin_resize,
	.apply_size_bounds       = wl_apply_size_bounds,
	.buffer_granularity      = wl_buffer_granularity,
	.update_scale            = update_scale,
	.capture_pointer         = capture_pointer,
	.release_pointer         = release_pointer_capture,
	.cursor_changed          = wl_cursor_changed,
	.text_input_changed      = wl_text_input_changed,
	.clipboard_set           = wl_clipboard_set,
	.clipboard_request       = wl_clipboard_request,
	.set_title               = wl_set_title,
	.set_icon                = wl_set_icon,
};
