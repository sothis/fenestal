/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The KMS backend: one implementation of core/backend.h, for a
 * machine with no window server at all. The program takes one output of the
 * display whole -- DESIGN *KMS: no window server* -- and reads the kernel's
 * input devices itself.
 *
 * The window is the output's mode. Nothing can move it or minimize it, so it
 * is maximized from the first frame and stays so; its size is one of the
 * output's modes, chosen by set_mode, and set_output moves it to another
 * connected output of the card. Fullscreen is the one state left, and takes
 * the titlebar away. This file holds the DRM node, as master, and the
 * display is shown one of two ways: by Vulkan, lent a lease of the output
 * through VK_EXT_acquire_drm_display (surface_kms.c); by the copy
 * path, a frame drawn headless and its pixels put in a pair of dumb buffers
 * here (kms_present_pixels()), where no Vulkan device drives the output.
 *
 * Raw ioctls against the kernel's own headers, for the DRM node and for
 * evdev both: libdrm, libinput and libudev would each be an entry on a
 * consumer's link line. The layout is the one library-shaped thing this
 * backend needs, and it comes from xkeyboard-config's own files: the
 * console's names resolved through their rules and their symbols read by
 * keymap_rules.c, with nothing run and nothing linked.
 *
 * The keyboards are grabbed (EVIOCGRAB). A key that also reached the
 * console's tty would be typed into whatever is logged in there, and a grab
 * is the one way to keep it out that needs no tty of our own.
 */

#include "core/app.h"

#include "backend/kms/kms_state.h"
#include "backend/evdev_keys.h"
#include "backend/kms/kms_atomic.h"
#include "backend/kms/kms_driver.h"
#include "backend/loop.h"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#if defined(__linux__)
#include <sys/inotify.h>
#include <sys/socket.h>
#include <linux/kd.h>
#include <linux/netlink.h>
#else
#include <sys/consio.h>
#include <sys/socket.h>
#include <sys/un.h>
#endif

#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>

/* ---- the DRM node -------------------------------------------------------- */

/* The kernel's names for a connector type, as /sys/class/drm spells them:
 * what FNL_KMS_OUTPUT is matched against and what fnl_output_name() says. */
static const char *const CONNECTOR_NAMES[] = {
	[DRM_MODE_CONNECTOR_Unknown]     = "Unknown",
	[DRM_MODE_CONNECTOR_VGA]         = "VGA",
	[DRM_MODE_CONNECTOR_DVII]        = "DVI-I",
	[DRM_MODE_CONNECTOR_DVID]        = "DVI-D",
	[DRM_MODE_CONNECTOR_DVIA]        = "DVI-A",
	[DRM_MODE_CONNECTOR_Composite]   = "Composite",
	[DRM_MODE_CONNECTOR_SVIDEO]      = "SVIDEO",
	[DRM_MODE_CONNECTOR_LVDS]        = "LVDS",
	[DRM_MODE_CONNECTOR_Component]   = "Component",
	[DRM_MODE_CONNECTOR_9PinDIN]     = "DIN",
	[DRM_MODE_CONNECTOR_DisplayPort] = "DP",
	[DRM_MODE_CONNECTOR_HDMIA]       = "HDMI-A",
	[DRM_MODE_CONNECTOR_HDMIB]       = "HDMI-B",
	[DRM_MODE_CONNECTOR_TV]          = "TV",
	[DRM_MODE_CONNECTOR_eDP]         = "eDP",
	[DRM_MODE_CONNECTOR_VIRTUAL]     = "Virtual",
	[DRM_MODE_CONNECTOR_DSI]         = "DSI",
	[DRM_MODE_CONNECTOR_DPI]         = "DPI",
};
#define CONNECTOR_NAME_COUNT                                                   \
	(sizeof CONNECTOR_NAMES / sizeof CONNECTOR_NAMES[0])

/* How often the outputs and the input devices are looked at again where
 * nothing says they changed -- FreeBSD without devd, a Linux with no uevent
 * socket: the look is the connectors' signature, a few ioctls each with no
 * probe (connectors_sig()), and every changed one a probe, an EDID over DDC
 * at tens of milliseconds on the pump's thread. */
#define KMS_RESCAN_S 2.0

/* How long a refused selection is left alone before it is tried again: a
 * link still training or a CRTC busy a moment ago comes right, while a
 * refusal that is real costs one attempt a second rather than a blank
 * window for the window's life. */
#define KMS_SCAN_RETRY_S 1.0

/* What the copy path's scanout buffers have past the frame, at the least
 * (scan_make()): a page, which is more than any device importing one has
 * been seen to ask for beyond its bytes. */
#define KMS_SCAN_SPARE 4096u

/* A frame the copy path did not flip -- an output refused, busy or gone --
 * waits about a refresh before the next: the flip is that path's only
 * throttle, and without it the renderer copies flat out for nothing. Short
 * enough that a new selection is still taken at once. */
#define KMS_SCAN_SKIP_S 0.016

/* Cards looked at, card0 upwards. */
#define KMS_MAX_CARDS 8
/* Connectors on one card; a card with more has the rest ignored. */
#define KMS_MAX_CONNECTORS 32

static int drm_ioctl(int fd, unsigned long req, void *arg)
{
	int r;
	do
		r = ioctl(fd, req, arg);
	while (r < 0 && (errno == EINTR || errno == EAGAIN));
	return r;
}

static bool connector_internal(uint32_t type)
{
	return type == DRM_MODE_CONNECTOR_LVDS || type == DRM_MODE_CONNECTOR_eDP ||
		   type == DRM_MODE_CONNECTOR_DSI;
}

static void connector_name(uint32_t type, uint32_t type_id, char *out,
						   size_t size)
{
	const char *t = type < CONNECTOR_NAME_COUNT && CONNECTOR_NAMES[type]
						? CONNECTOR_NAMES[type]
						: "Unknown";
	snprintf(out, size, "%s-%u", t, type_id);
}

/* One connector, with its modes. `count_modes` zero makes the kernel probe
 * the output, which only a master may do, and which is an EDID read over
 * DDC for a monitor -- tens of milliseconds each; room for one mode, or a
 * non-master, is given what was last probed. `probe` asks for the first.
 * Asked twice, the second time with room, and again if a hotplug between
 * the two changed the count. A count of none is the answer: asked again
 * with no room, it would be a second probe. */
typedef struct {
	struct drm_mode_get_connector info;
	struct drm_mode_modeinfo *modes;
} Connector;

static bool connector_read(int fd, uint32_t id, Connector *c, bool probe)
{
	c->modes = NULL;
	for (int tries = 0; tries < 3; tries++) {
		struct drm_mode_modeinfo one;
		memset(&c->info, 0, sizeof c->info);
		c->info.connector_id = id;
		if (!probe) {
			c->info.count_modes = 1;
			c->info.modes_ptr   = kms_ptr(&one);
		}
		/* A probe that fails on a retry breaks to the free below: a
		 * return here would leave the last allocation to nobody. */
		if (drm_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c->info) < 0)
			break;
		const uint32_t n = c->info.count_modes;
		free(c->modes);
		c->modes = NULL;
		if (!n) {
			c->info.modes_ptr = 0;
			return true;
		}
		c->modes = calloc(n, sizeof *c->modes);
		if (!c->modes)
			return false;
		struct drm_mode_get_connector again = {
			.connector_id = id,
			.count_modes  = n,
			.modes_ptr    = kms_ptr(c->modes),
		};
		if (drm_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &again) < 0)
			break;
		if (again.count_modes == n) {
			c->info = again;
			return true;
		}
	}
	free(c->modes);
	c->modes = NULL;
	return false;
}

/* Interlaced and doubled modes are left out of the list: a display surface
 * of one is a field or a half, and no window wants either. The preferred
 * mode is kept whatever it is where its size has no other. */
#define MODE_SKIPPED (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN)

static unsigned int refresh_off(const struct drm_mode_modeinfo *m,
								unsigned int want)
{
	const unsigned int r = kms_refresh_mhz(m);
	return r > want ? r - want : want - r;
}

/* The order a list shows modes in: larger first, and of one size the faster
 * first. */
static bool mode_before(const struct drm_mode_modeinfo *x,
						const struct drm_mode_modeinfo *y)
{
	const uint32_t ax = (uint32_t)x->hdisplay * x->vdisplay;
	const uint32_t ay = (uint32_t)y->hdisplay * y->vdisplay;
	if (ax != ay)
		return ax > ay;
	if (x->hdisplay != y->hdisplay)
		return x->hdisplay > y->hdisplay;
	return kms_refresh_mhz(x) > kms_refresh_mhz(y);
}

/* Two modes a list would name alike: one size, one refresh to the
 * hundredth of a hertz, which is what it prints. */
static bool mode_same(const struct drm_mode_modeinfo *x,
					  const struct drm_mode_modeinfo *y)
{
	return x->hdisplay == y->hdisplay && x->vdisplay == y->vdisplay &&
		   (kms_refresh_mhz(x) + 5) / 10 == (kms_refresh_mhz(y) + 5) / 10;
}

/* The connector's modes as a list offers them: every one, larger first and
 * faster first within a size, but two it would name alike once and
 * interlaced and doubled ones not at all. The preferred mode is the one
 * the output opens at; an interlaced one -- a television's -- gives way to
 * a progressive one of its size, the refresh nearest, where there is one,
 * and is kept where there is not, since it is the one there is. The kernel
 * lists the preferred mode first for most outputs, but says so only by
 * flag. Past KMS_MAX_MODES the smallest go, never the preferred. */
static bool modes_read(KmsOutput *o, const struct drm_mode_modeinfo *in,
					   uint32_t n)
{
	const struct drm_mode_modeinfo *pref = &in[0];
	for (uint32_t i = 0; i < n; i++)
		if (in[i].type & DRM_MODE_TYPE_PREFERRED) {
			pref = &in[i];
			break;
		}
	if (pref->flags & MODE_SKIPPED) {
		const struct drm_mode_modeinfo *was = pref;
		const unsigned int was_mhz          = kms_refresh_mhz(was);
		for (uint32_t i = 0; i < n; i++) {
			const struct drm_mode_modeinfo *m = &in[i];
			if ((m->flags & MODE_SKIPPED) || m->hdisplay != was->hdisplay ||
				m->vdisplay != was->vdisplay)
				continue;
			if (pref == was ||
				refresh_off(m, was_mhz) < refresh_off(pref, was_mhz))
				pref = m;
		}
	}

	struct drm_mode_modeinfo *list = calloc(n, sizeof *list);
	if (!list)
		return false;
	int count = 0;
	for (uint32_t i = 0; i < n; i++) {
		const struct drm_mode_modeinfo *m = &in[i];
		if (m != pref && (m->flags & MODE_SKIPPED))
			continue;
		if (!m->hdisplay || !m->vdisplay)
			continue;
		int at = -1;
		for (int j = 0; j < count; j++)
			if (mode_same(&list[j], m)) {
				at = j;
				break;
			}
		/* Of two named alike the first stays, unless the second is the
		 * preferred one. */
		if (at < 0)
			list[count++] = *m;
		else if (m == pref)
			list[at] = *m;
	}
	/* In the list's order, by insertion: a few dozen at most. */
	for (int i = 1; i < count; i++) {
		const struct drm_mode_modeinfo m = list[i];
		int j                            = i;
		for (; j > 0 && mode_before(&m, &list[j - 1]); j--)
			list[j] = list[j - 1];
		list[j] = m;
	}
	int pref_at = -1;
	for (int i = 0; i < count && pref_at < 0; i++)
		if (memcmp(&list[i], pref, sizeof *pref) == 0)
			pref_at = i;
	/* The first KMS_MAX_MODES, and the preferred one in place of the last of
	 * them where it would not be among them. */
	o->mode_count = count < KMS_MAX_MODES ? count : KMS_MAX_MODES;
	for (int i = 0; i < o->mode_count; i++)
		o->modes[i] = list[i];
	o->mode_pref = pref_at < 0 ? 0 : pref_at;
	if (pref_at >= o->mode_count) {
		o->modes[o->mode_count - 1] = list[pref_at];
		o->mode_pref                = o->mode_count - 1;
	}
	free(list);
	return o->mode_count > 0;
}

/* The pump's own figures for a selection: the frame's size, which is the
 * window's, and the mode's own. */
static void mode_adopt(struct BackendState *p, int sel)
{
	const struct drm_mode_modeinfo *m = kms_sel_mode(p, sel);
	p->out_cur                        = KMS_SEL_OUT(sel);
	p->mode_cur                       = KMS_SEL_MODE(sel);
	p->disp_w                         = m->hdisplay;
	p->disp_h                         = m->vdisplay;
	p->refresh_mhz                    = kms_refresh_mhz(m);
	kms_sel_frame(p, sel, &p->mode_w, &p->mode_h);
}

/* The card's CRTCs into BackendHostState::crtc_ids, none where the kernel
 * will not list them. */
static void card_crtcs_read(struct BackendHostState *hs)
{
	struct drm_mode_card_res r;
	memset(&r, 0, sizeof r);
	r.count_crtcs = KMS_MAX_CRTCS;
	r.crtc_id_ptr = kms_ptr(hs->crtc_ids);
	hs->crtc_count = 0;
	if (drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_GETRESOURCES, &r) == 0)
		hs->crtc_count =
			r.count_crtcs < KMS_MAX_CRTCS ? r.count_crtcs : KMS_MAX_CRTCS;
}

/* The connectors of one card, at most KMS_MAX_CONNECTORS, and in `*all`,
 * where it is asked for, whether that was every one: a card of exactly
 * KMS_MAX_CONNECTORS has them all, and the count alone cannot say so. */
static int card_connectors(int fd, uint32_t ids[KMS_MAX_CONNECTORS],
						   bool *all)
{
	if (all)
		*all = false;
	struct drm_mode_card_res r;
	memset(&r, 0, sizeof r);
	if (drm_ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &r) < 0)
		return -1;
	uint32_t n = r.count_connectors;
	if (n > KMS_MAX_CONNECTORS)
		n = KMS_MAX_CONNECTORS;
	struct drm_mode_card_res again;
	memset(&again, 0, sizeof again);
	again.count_connectors = n;
	again.connector_id_ptr = kms_ptr(ids);
	if (drm_ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &again) < 0)
		return -1;
	/* The second answer's count is the card's own, written back whatever
	 * was asked: one that grew between the two is cut, and not all. */
	if (all)
		*all = again.count_connectors <= n;
	return (int)(again.count_connectors < n ? again.count_connectors : n);
}

#define KMS_MAX_ENCODERS 8

/* The connector's property ids this backend reads by name, resolved once when
 * the slot is read and never again: an id belongs to the connector object for
 * its life, so a hotplug on it does not invalidate one, and a slot the card
 * stops listing is never read. One GETPROPERTY per property here; every later
 * read by name -- the cursor's CRTC probe, the HDR statement, an output gone
 * dark -- is then one OBJ_GETPROPERTIES. */
static void output_props_read(int fd, KmsOutput *o)
{
	uint32_t ids[64];
	uint64_t vals[64];
	struct drm_mode_obj_get_properties gp = {
		.props_ptr       = kms_ptr(ids),
		.prop_values_ptr = kms_ptr(vals),
		.count_props     = 64,
		.obj_id          = o->connector_id,
		.obj_type        = DRM_MODE_OBJECT_CONNECTOR,
	};
	if (drm_ioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &gp) < 0)
		return;
	const uint32_t n = gp.count_props < 64 ? gp.count_props : 64;
	for (uint32_t i = 0; i < n; i++) {
		struct drm_mode_get_property prop = { .prop_id = ids[i] };
		if (drm_ioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &prop) < 0)
			continue;
		if (strcmp(prop.name, "CRTC_ID") == 0)
			o->prop[KMS_PROP_CRTC] = ids[i];
		else if (strcmp(prop.name, "DPMS") == 0)
			o->prop[KMS_PROP_DPMS] = ids[i];
		else if (strcmp(prop.name, "HDR_OUTPUT_METADATA") == 0)
			o->prop[KMS_PROP_HDR] = ids[i];
		else if (strcmp(prop.name, "EDID") == 0)
			o->prop[KMS_PROP_EDID] = ids[i];
		else if (strcmp(prop.name, "Colorspace") == 0)
			o->prop[KMS_PROP_COLORSPACE] = ids[i];
		else if (strcmp(prop.name, "max bpc") == 0)
			o->prop[KMS_PROP_MAX_BPC] = ids[i];
		else if (strcmp(prop.name, "vrr_capable") == 0)
			o->prop[KMS_PROP_VRR] = ids[i];
		else if (strcmp(prop.name, "link-status") == 0)
			o->prop[KMS_PROP_LINK] = ids[i];
	}
}

/* Whether connector property `which` (KMS_PROP_*) is set now: false where
 * the connector has none, or the read fails. Read live, as the value moves
 * with the monitor plugged in where the id does not. */
static bool connector_prop_on(int fd, const KmsOutput *o, int which)
{
	const uint32_t want = o->prop[which];
	uint32_t ids[64];
	uint64_t vals[64];
	struct drm_mode_obj_get_properties gp = {
		.props_ptr       = kms_ptr(ids),
		.prop_values_ptr = kms_ptr(vals),
		.count_props     = 64,
		.obj_id          = o->connector_id,
		.obj_type        = DRM_MODE_OBJECT_CONNECTOR,
	};
	if (!want || drm_ioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &gp) < 0)
		return false;
	const uint32_t n = gp.count_props < 64 ? gp.count_props : 64;
	for (uint32_t i = 0; i < n; i++)
		if (ids[i] == want)
			return vals[i] != 0;
	return false;
}

/* The CRTC driving a connector now, or 0: what lit it, the console or a mode
 * set since, Vulkan's included -- which picks its own CRTC for a display, so
 * the one read at open is a guess for any output not lit then. The cached
 * CRTC_ID is asked in one query, which an atomic commit sets and the encoder
 * path may leave stale or zero; a driver that keeps no property, or names
 * none, answers through the encoder it names. */
static uint32_t connector_live_crtc(int fd, const KmsOutput *o)
{
	const uint32_t want = o->prop[KMS_PROP_CRTC];
	uint32_t ids[64];
	uint64_t vals[64];
	struct drm_mode_obj_get_properties gp = {
		.props_ptr       = kms_ptr(ids),
		.prop_values_ptr = kms_ptr(vals),
		.count_props     = 64,
		.obj_id          = o->connector_id,
		.obj_type        = DRM_MODE_OBJECT_CONNECTOR,
	};
	if (want && drm_ioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &gp) == 0) {
		const uint32_t n = gp.count_props < 64 ? gp.count_props : 64;
		for (uint32_t i = 0; i < n; i++)
			if (ids[i] == want) {
				if (vals[i])
					return (uint32_t)vals[i];
				break; /* bound to no CRTC: the encoder answers */
			}
	}
	struct drm_mode_modeinfo one;
	struct drm_mode_get_connector c = {
		.connector_id = o->connector_id,
		.count_modes  = 1,
		.modes_ptr    = kms_ptr(&one),
	};
	if (drm_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0 || !c.encoder_id)
		return 0;
	struct drm_mode_get_encoder e = { .encoder_id = c.encoder_id };
	if (drm_ioctl(fd, DRM_IOCTL_MODE_GETENCODER, &e) < 0)
		return 0;
	return e.crtc_id;
}

/* The CRTC driving a connector: whatever lit the console, else the first an
 * encoder of the connector can use. The same choice a driver makes, which
 * keeps the CRTC that already drives a connector, so the cursor is on the
 * CRTC Vulkan flips as well as on the one the copy path sets. A connector
 * read with room for one mode is not probed again. */
static uint32_t connector_crtc(int fd, KmsOutput *o)
{
	const uint32_t live = connector_live_crtc(fd, o);
	if (live)
		return live;
	struct drm_mode_modeinfo one;
	uint32_t enc[KMS_MAX_ENCODERS];
	struct drm_mode_get_connector c = {
		.connector_id   = o->connector_id,
		.count_modes    = 1,
		.modes_ptr      = kms_ptr(&one),
		.count_encoders = KMS_MAX_ENCODERS,
		.encoders_ptr   = kms_ptr(enc),
	};
	if (drm_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0)
		return 0;
	uint32_t crtcs[KMS_MAX_CRTCS];
	struct drm_mode_card_res r;
	memset(&r, 0, sizeof r);
	r.count_crtcs = KMS_MAX_CRTCS;
	r.crtc_id_ptr = kms_ptr(crtcs);
	if (drm_ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &r) < 0)
		return 0;
	const uint32_t ncrtc =
		r.count_crtcs < KMS_MAX_CRTCS ? r.count_crtcs : KMS_MAX_CRTCS;
	/* All of the list or none of it: the kernel copies the encoders only
	 * where the room given holds every one, and writes the real count back
	 * either way. More than the room is none read, not the first few. */
	const uint32_t nenc =
		c.count_encoders <= KMS_MAX_ENCODERS ? c.count_encoders : 0;
	for (uint32_t i = 0; i < nenc; i++) {
		struct drm_mode_get_encoder e = { .encoder_id = enc[i] };
		if (drm_ioctl(fd, DRM_IOCTL_MODE_GETENCODER, &e) < 0)
			continue;
		for (uint32_t j = 0; j < ncrtc; j++)
			if (e.possible_crtcs & (1u << j))
				return crtcs[j];
	}
	return 0;
}

/* The CRTCs, by index into GETRESOURCES' list, that one of the connector's
 * encoders can be driven by; 0 where the kernel would not say. */
static uint32_t connector_possible_crtcs(int fd, const KmsOutput *o)
{
	struct drm_mode_modeinfo one;
	uint32_t enc[KMS_MAX_ENCODERS];
	struct drm_mode_get_connector c = {
		.connector_id   = o->connector_id,
		.count_modes    = 1,
		.modes_ptr      = kms_ptr(&one),
		.count_encoders = KMS_MAX_ENCODERS,
		.encoders_ptr   = kms_ptr(enc),
	};
	if (drm_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0)
		return 0;
	/* All of the list or none of it: the kernel copies the encoders only
	 * where the room given holds every one, and writes the real count back
	 * either way. More than the room is none read, not the first few. */
	const uint32_t nenc =
		c.count_encoders <= KMS_MAX_ENCODERS ? c.count_encoders : 0;
	uint32_t mask = 0;
	for (uint32_t i = 0; i < nenc; i++) {
		struct drm_mode_get_encoder e = { .encoder_id = enc[i] };
		if (drm_ioctl(fd, DRM_IOCTL_MODE_GETENCODER, &e) == 0)
			mask |= e.possible_crtcs;
	}
	return mask;
}

/* What this output's EDID says of it, into the slot: whether it can scan
 * out PQ, and its modes (defined with the other connector reads below). */
static void output_edid_probe(int fd, KmsOutput *o, uint32_t type);

/* What an output read is beside its modes: its properties, the CRTC that
 * drives it and what its EDID says -- some thirty ioctls and the EDID's
 * blob, which a rescan pays only for an output it keeps as new
 * (outputs_rescan()), not for every connected one it reads to compare. */
static void output_fill(int fd, KmsOutput *o, uint32_t type)
{
	output_props_read(fd, o);
	o->crtc_id = connector_crtc(fd, o);
	output_edid_probe(fd, o, type);
}

/* A connector as a slot: its name, its modes and its CRTC, probed afresh
 * where `probe`, and otherwise as the kernel last probed it -- unless that
 * says nothing: a state unknown, or connected with no modes, is probed all
 * the same. False when it is not connected or offers no mode it can be
 * shown at; `*type` is the connector's type for the open's ranking, and
 * `*read` whether the kernel answered at all: a failed read is not an
 * unplug, but a connector it no longer has (ENOENT, gone between the list
 * and the read) is. With `fill`, output_fill() as well. */
static bool output_read(int fd, uint32_t id, KmsOutput *o, uint32_t *type,
						bool *read, bool probe, bool fill)
{
	Connector c;
	errno    = 0; /* a read given up after its tries sets none */
	bool got = connector_read(fd, id, &c, probe);
	if (got && !probe &&
		(c.info.connection == 3 ||
		 (c.info.connection == 1 && !c.info.count_modes))) {
		free(c.modes);
		errno = 0;
		got   = connector_read(fd, id, &c, true);
	}
	*read = got || errno == ENOENT;
	if (!got)
		return false;
	bool ok = false;
	if (c.info.connection == 1 && c.info.count_modes > 0) {
		memset(o, 0, sizeof *o);
		connector_name(c.info.connector_type, c.info.connector_type_id, o->name,
					   sizeof o->name);
		o->connector_id = c.info.connector_id;
		*type           = c.info.connector_type;
		ok              = modes_read(o, c.modes, c.info.count_modes);
	}
	free(c.modes);
	if (ok && fill)
		output_fill(fd, o, *type);
	return ok;
}

/* The connected outputs of one card, into the state, and which the window
 * opens on: the connector FNL_KMS_OUTPUT names, or the first connected
 * panel, or the first connected anything. -1 when the card has none, or
 * none of that name.
 *
 * Read as the kernel last probed them, which it does at boot and at each
 * hotplug, and the one the window opens on probed afresh: a probe of every
 * connector was some 200 ms of the open with a second monitor lit, each an
 * EDID read, for a list the kernel already had. */
static int card_read_outputs(struct BackendHostState *hs, int fd,
							 const char *want)
{
	uint32_t ids[KMS_MAX_CONNECTORS];
	const int n = card_connectors(fd, ids, NULL);
	if (n <= 0)
		return -1;

	/* Filled once ranked, the one opened on by its probe alone: filled
	 * here as well, its properties, CRTC and EDID were read twice. */
	uint32_t types[KMS_MAX_OUTPUTS];
	int count = 0, best = -1, best_rank = 0;
	for (int i = 0; i < n && count < KMS_MAX_OUTPUTS; i++) {
		KmsOutput *o  = &hs->outputs[count];
		uint32_t type = 0;
		bool read;
		if (!output_read(fd, ids[i], o, &type, &read, false, false))
			continue;
		types[count] = type;
		const int rank = want ? (strcmp(o->name, want) == 0 ? 3 : 0)
						 : connector_internal(type) ? 2
													: 1;
		if (rank > best_rank) {
			best      = count;
			best_rank = rank;
		}
		count++;
	}
	for (int k = 0; best >= 0 && k < count; k++) /* none: card passed over */
		if (k != best)
			output_fill(fd, &hs->outputs[k], types[k]);
	/* Unplugged since it was last probed, it stays as read: the hotplug
	 * that says so is the rescan's. */
	if (best >= 0) {
		KmsOutput fresh;
		uint32_t type = 0;
		bool read;
		if (output_read(fd, hs->outputs[best].connector_id, &fresh, &type,
						&read, true, true))
			hs->outputs[best] = fresh;
		else
			output_fill(fd, &hs->outputs[best], types[best]);
	}
	fnl_atomic_store_u32(&hs->output_count, (uint32_t)count);
	return best;
}

/* What each output's CRTC shows as the open finds it -- the console, as a
 * rule -- and at which mode, kept to be given back at close
 * (crtcs_restore()). A framebuffer's id names it to every client of the
 * device, the kernel's own included, so the console's can be set from
 * here. One entry a CRTC, with every connector on it: a second connector
 * cloned onto one would be detached by a set naming the first alone. */
static void crtcs_save(struct BackendHostState *hs, int fd)
{
	hs->saved_count  = 0;
	const int count = (int)fnl_atomic_load_u32(&hs->output_count);
	for (int i = 0; i < count; i++) {
		struct drm_mode_crtc c = {
			.crtc_id = connector_live_crtc(fd, &hs->outputs[i]),
		};
		if (!c.crtc_id || drm_ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &c) < 0)
			continue;
		KmsCrtcSaved *seen = NULL;
		for (int j = 0; j < hs->saved_count && !seen; j++)
			if (hs->saved[j].crtc_id == c.crtc_id)
				seen = &hs->saved[j];
		if (seen) {
			if (seen->nconn < KMS_MAX_OUTPUTS)
				seen->conns[seen->nconn++] = hs->outputs[i].connector_id;
			continue;
		}
		KmsCrtcSaved *s = &hs->saved[hs->saved_count++];
		s->connector_id = hs->outputs[i].connector_id;
		s->conns[0]     = s->connector_id;
		s->nconn        = 1;
		s->crtc_id      = c.crtc_id;
		s->fb_id        = c.fb_id;
		s->mode_valid   = c.mode_valid != 0;
		s->mode         = c.mode;
	}
}

/* Whether the console's own state for `crtc` is a framebuffer and a mode the
 * windows close will put back: the plane can then be left as it stands. */
static bool crtc_restorable(const struct BackendState *p, uint32_t crtc)
{
	const struct BackendHostState *hs = p->host;
	for (int i = 0; i < hs->saved_count; i++)
		if (hs->saved[i].crtc_id == crtc)
			return hs->saved[i].fb_id != 0 && hs->saved[i].mode_valid;
	return false;
}

/* [main] At close, every CRTC the open found lit is set back to what it
 * showed, so the console is on screen at once and before this file's
 * framebuffers go, which are then on no plane (scan_free()); the kernel's
 * own restore at the last close then finds it done. The CRTC the window is
 * on is turned off instead where the open found it dark, or where the
 * console will not come back on it, and that restore lights it.
 *
 * The commits take the window's pointer off with them (KMS_COMMIT_*), and a
 * pointer taken so is said gone (cursor_dropped): taken off by a commit of
 * its own, at the focus's move, it was a vblank more of the exit on the
 * display path, whose cursor commits wait, and on the copy path it left the
 * CRTC busy and the restore a vblank behind it. At the window's close
 * (`wait` false) the commits also return before their vblank: nothing of
 * this program's follows them on the CRTCs, and the inputs and the card are
 * let go meanwhile (kms_host_close()). Waited for, and behind the pointer's
 * commit, the restore was 33 ms of schenker's exit and 31 of fpbox's. The
 * display path's waits: the driver's last flip is still pending as its
 * swapchain goes (kms_scanout_take()), and a commit that did not wait would
 * be refused for it and wait all the same (console_back()). */
static void crtcs_restore(struct BackendState *p, bool wait)
{
	struct BackendHostState *hs = p->host;
	const unsigned how =
		(wait ? KMS_COMMIT_WAIT : 0u) | KMS_COMMIT_NO_CURSOR;
	/* The CRTC whose cursor plane may show the window's pointer, until a
	 * commit below takes it; 0 where none does. KMS_GLYPH_UNSET may, as
	 * cursor_hide() reads it. */
	uint32_t ptr = p->glyph_shown != KMS_GLYPH_NONE ? p->cursor_on : 0;
	uint32_t lit =
		p->scan_sel >= 0
			? connector_live_crtc(hs->card_fd, kms_out(p, p->scan_sel))
			: 0;
	const uint32_t lit_conn =
		p->scan_sel >= 0 ? kms_out(p, p->scan_sel)->connector_id : 0;
	for (int i = 0; i < hs->saved_count; i++) {
		const KmsCrtcSaved *s    = &hs->saved[i];
		const bool shown         = s->fb_id && s->mode_valid;
		/* Back already: the display path gives the console back ahead of its
		 * swapchain (kms_scanout_take()), and this is asked again at the
		 * window's close, for a frame the driver flipped after that. The
		 * second time alone: a CRTC the open found may show the console and
		 * be off (kms_output_off()), which the first sets on. */
		struct drm_mode_crtc now = { .crtc_id = s->crtc_id };
		if (shown && p->console_given &&
			drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_GETCRTC, &now) == 0 &&
			now.mode_valid && now.fb_id == s->fb_id &&
			memcmp(&now.mode, &s->mode, sizeof s->mode) == 0) {
			if (s->crtc_id == lit)
				lit = 0;
			continue;
		}
		if (hs->atomic && !(shown && s->nconn > 1)) {
			/* Atomic where the card has it: the console's mode and frame on
			 * its CRTC, or the CRTC off. A failure falls through to the
			 * legacy set. The window's connector on another CRTC than the
			 * console's goes off it first, as console_put_back() does: moved
			 * alone, it would leave that CRTC lit with no connector, which
			 * the kernel refuses, and the legacy set would answer each time.
			 * One connector a set: a console cloned onto two is the legacy
			 * set's, which names them all. */
			if (shown && lit && lit != s->crtc_id &&
				lit_conn == s->connector_id &&
				kms_atomic_unbind(hs->atomic, lit, &s->connector_id, 1)) {
				if (lit == ptr && kms_atomic_cursor_at(hs->atomic, ptr))
					ptr = 0;
				lit = 0;
			}
			const bool ok = shown
				? kms_atomic_set(hs->atomic, s->connector_id, s->crtc_id,
								 &s->mode, s->fb_id, how)
				: kms_atomic_crtc_off(hs->atomic, s->crtc_id, how);
			if (ok) {
				if (s->crtc_id == lit)
					lit = 0;
				if (s->crtc_id == ptr && kms_atomic_cursor_at(hs->atomic, ptr))
					ptr = 0;
				continue;
			}
		}
		struct drm_mode_crtc set = {
			.set_connectors_ptr = kms_ptr((void *)s->conns),
			.count_connectors   = shown ? (uint32_t)s->nconn : 0,
			.crtc_id            = s->crtc_id,
			.fb_id              = shown ? s->fb_id : 0,
			.mode_valid         = shown ? 1 : 0,
			.mode               = s->mode,
		};
		if (drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_SETCRTC, &set) < 0) {
			fnl_log(FNL_LOG_WARN,
					"KMS: the console would not come back on "
					"connector %u (%s); off instead",
					s->connector_id, strerror(errno));
			struct drm_mode_crtc off = { .crtc_id = s->crtc_id };
			drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_SETCRTC, &off);
		}
		if (s->crtc_id == lit)
			lit = 0;
	}
	if (lit) {
		if (hs->atomic && kms_atomic_crtc_off(hs->atomic, lit, how)) {
			if (lit == ptr && kms_atomic_cursor_at(hs->atomic, ptr))
				ptr = 0;
		} else {
			struct drm_mode_crtc off = { .crtc_id = lit };
			drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_SETCRTC, &off);
		}
	}
	if (!ptr) {
		p->glyph_shown    = KMS_GLYPH_NONE;
		p->cursor_dropped = true;
	}
}

/* The primary node of the first card with an output to give, held open and
 * master. Master is taken by being the first to open a card nobody holds;
 * SET_MASTER is then a no-op that says so, and fails while an X server or a
 * compositor has it. */
static FnlResult open_output(struct BackendHostState *hs)
{
	const char *want = getenv("FNL_KMS_OUTPUT");
	if (want && !want[0])
		want = NULL;

	for (int card = 0; card < KMS_MAX_CARDS; card++) {
		char path[32];
		snprintf(path, sizeof path, "/dev/dri/card%d", card);
		const int fd = open(path, O_RDWR | O_CLOEXEC);
		if (fd < 0)
			continue;
		/* The atomic cap before the outputs are read: the kernel lists an
		 * atomic property -- CRTC_ID is one -- only to a client that asked,
		 * and connector_live_crtc() wants it, or every output's properties
		 * are read again once kms_atomic_enable() asks. A driver with no
		 * atomic refuses it, and nothing changes. */
		struct drm_set_client_cap cap = {
			.capability = DRM_CLIENT_CAP_ATOMIC,
			.value      = 1,
		};
		(void)drm_ioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &cap);
		const int first = card_read_outputs(hs, fd, want);
		if (first < 0) {
			close(fd);
			continue;
		}
		if (drm_ioctl(fd, DRM_IOCTL_SET_MASTER, NULL) < 0) {
			close(fd);
			return fnl_fail(FNL_ERR_NO_DISPLAY,
							"%s on %s is in another program's hands -- an X "
							"server or a compositor; this backend needs the "
							"display to itself",
							hs->outputs[first].name, path);
		}
		hs->card_fd    = fd;
		hs->card_index = card;
		card_crtcs_read(hs);
		/* The output the window opens on, kept where kms_window_open() reads
		 * it: the host's open runs before the window exists, so it cannot
		 * set the window's selection itself. */
		hs->first_output = first;
		crtcs_save(hs, fd);
		char others[KMS_MAX_OUTPUTS * 34] = "";
		const int count = (int)fnl_atomic_load_u32(&hs->output_count);
		const KmsOutput *fo = &hs->outputs[first];
		const struct drm_mode_modeinfo *fm = &fo->modes[fo->mode_pref];
		for (int i = 0; i < count; i++)
			if (i != first) {
				const size_t at = strlen(others);
				snprintf(others + at, sizeof others - at, "%s%s",
						 at ? ", " : "", hs->outputs[i].name);
			}
		fnl_log(FNL_LOG_INFO,
				"KMS: %s on %s, %dx%d at %u.%03u Hz, %d "
				"mode%s on offer; other outputs: %s",
				fo->name, path, fm->hdisplay, fm->vdisplay,
				kms_refresh_mhz(fm) / 1000, kms_refresh_mhz(fm) % 1000,
				fo->mode_count, fo->mode_count == 1 ? "" : "s",
				others[0] ? others : "none");
		return FNL_OK;
	}
	if (want)
		return fnl_fail(FNL_ERR_NO_DISPLAY,
						"no connected output named %s "
						"(FNL_KMS_OUTPUT) on any card",
						want);
	return fnl_fail(FNL_ERR_NO_DISPLAY,
					"no connected output on any card "
					"this user may open (/dev/dri/card*, group video)");
}

/* ---- the layout ------------------------------------------------------------
 *
 * There is nobody to hand over a keymap, so the console's own is built: the
 * names its configuration gives, resolved through xkeyboard-config's rules
 * and read from its symbols files (keymap_rules.c), which every machine
 * with a configured console has, where the tool that would compile them
 * is not installed by default. FNL_KMS_LAYOUT names a layout in their
 * place, for this backend alone: under a window server the layout is the
 * session's, and core answers the variable with one line there. */

/* What a key does to the modifier state, by the keysym on its first level:
 * this backend keeps the state itself (on a bare output nobody reports it),
 * so it reads the roles from the layout and not from the key's place. */
enum {
	ROLE_SHIFT  = 1 << 0,
	ROLE_CTRL   = 1 << 1,
	ROLE_ALT    = 1 << 2,
	ROLE_SUPER  = 1 << 3,
	ROLE_CAPS   = 1 << 4,
	ROLE_NUM    = 1 << 5,
	ROLE_LEVEL3 = 1 << 6,
};

#define KEYSYM_ISO_LEVEL3_SHIFT 0xfe03u

static uint8_t role_of_keysym(uint32_t k)
{
	switch (k) {
	case 0xffe1: case 0xffe2:            return ROLE_SHIFT;  /* Shift_L/R */
	case 0xffe3: case 0xffe4:            return ROLE_CTRL;   /* Control_L/R */
	case 0xffe5:                         return ROLE_CAPS;   /* Caps_Lock */
	case 0xffe6:                         return ROLE_CAPS;   /* Shift_Lock */
	case 0xffe7: case 0xffe8:            /* Meta_L/R */
	case 0xffe9: case 0xffea:            return ROLE_ALT;    /* Alt_L/R */
	case 0xffeb: case 0xffec:            return ROLE_SUPER;  /* Super_L/R */
	case 0xff7f:                         return ROLE_NUM;    /* Num_Lock */
	case KEYSYM_ISO_LEVEL3_SHIFT:        return ROLE_LEVEL3;
	default:                             return 0;
	}
}

/* The roles of every key in every group, indexed by evdev code (the keymap
 * is by X code, which is that plus 8). Built where the keymap is loaded and
 * not per key: the defaults are the keys' usual codes, for a keymap that
 * names none; a code the keymap gives a plain symbol keeps only what that
 * keysym says, so Caps Lock under ctrl:nocaps is Control, where one whose
 * plain level is NoSymbol keeps its usual code's role (grp:alt_shift_toggle's
 * <LALT> is [NoSymbol, ISO_Next_Group]). */
static void keymap_note_roles(struct BackendHostState *hs)
{
	static const struct { unsigned code; uint8_t role; } DEFAULT[] = {
		{ KEY_LEFTSHIFT, ROLE_SHIFT },  { KEY_RIGHTSHIFT, ROLE_SHIFT },
		{ KEY_LEFTCTRL, ROLE_CTRL },    { KEY_RIGHTCTRL, ROLE_CTRL },
		{ KEY_LEFTALT, ROLE_ALT },      { KEY_RIGHTALT, ROLE_ALT },
		{ KEY_LEFTMETA, ROLE_SUPER },   { KEY_RIGHTMETA, ROLE_SUPER },
		{ KEY_CAPSLOCK, ROLE_CAPS },    { KEY_NUMLOCK, ROLE_NUM },
	};
	for (unsigned g = 0; g < KEYMAP_GROUPS; g++)
		for (unsigned c = 0; c < KEYMAP_CODES; c++)
			hs->role[g][c] = 0;
	for (size_t i = 0; i < sizeof DEFAULT / sizeof DEFAULT[0]; i++)
		for (unsigned g = 0; g < KEYMAP_GROUPS; g++)
			hs->role[g][DEFAULT[i].code] = DEFAULT[i].role;
	for (unsigned code = 0; code + 8u < KEYMAP_CODES; code++) {
		const unsigned x = code + 8u;
		bool any = false;
		for (unsigned g = 0; g < KEYMAP_GROUPS; g++)
			for (unsigned l = 0; l < KEYMAP_LEVELS; l++)
				any = any || hs->keymap.sym[x][g][l];
		if (!any)
			continue;
		for (unsigned g = 0; g < KEYMAP_GROUPS; g++) {
			/* A group with nothing on the key takes the first group's, as
			 * typing does (keymap_lookup()). A level 0 the layout leaves
			 * NoSymbol says nothing about the key -- grp:alt_shift_toggle's
			 * <LALT> is [NoSymbol, ISO_Next_Group] -- so the usual role
			 * stands rather than being replaced by none. */
			bool empty = true;
			for (unsigned l = 0; l < KEYMAP_LEVELS; l++)
				empty = empty && !hs->keymap.sym[x][g][l];
			const uint32_t plain = hs->keymap.sym[x][empty ? 0 : g][0];
			if (plain)
				hs->role[g][code] = role_of_keysym(plain);
		}
	}
}

/* The role of an evdev code in the group typed in; 0 out of the table. */
static uint8_t key_role(const struct BackendHostState *hs, unsigned code)
{
	return code < KEYMAP_CODES ? hs->role[hs->group % KEYMAP_GROUPS][code]
							   : 0;
}

/* "de(nodeadkeys),us caps:none": the names as FNL_KMS_LAYOUT spells them,
 * for the log. The layouts and the variants are comma lists side by side. */
static void keymap_names_show(const KeymapNames *n, char *out, size_t size)
{
	const char *l = n->layout, *v = n->variant;
	size_t at = 0;
	out[0]    = '\0';
	while (*l && at + 1 < size) {
		const char *le = strchr(l, ','), *ve = *v ? strchr(v, ',') : NULL;
		const size_t ln = le ? (size_t)(le - l) : strlen(l);
		const size_t vn = ve ? (size_t)(ve - v) : strlen(v);
		snprintf(out + at, size - at, "%s%.*s%s%.*s%s", at ? "," : "", (int)ln,
				 l, vn ? "(" : "", (int)vn, v, vn ? ")" : "");
		at = strlen(out);
		l += le ? ln + 1 : ln;
		v += ve ? vn + 1 : vn;
	}
	if (n->options[0] && at + 1 < size)
		snprintf(out + at, size - at, " %s", n->options);
}

/* Each group's layout, "de" and "us(intl)", for the line a switch logs:
 * the comma lists side by side, as keymap_names_show() reads them. */
static void keymap_group_names(struct BackendHostState *hs,
							   const KeymapNames *n)
{
	const char *l = n->layout, *v = n->variant;
	memset(hs->group_name, 0, sizeof hs->group_name);
	for (unsigned g = 0; g < KEYMAP_GROUPS && *l; g++) {
		const char *le = strchr(l, ','), *ve = *v ? strchr(v, ',') : NULL;
		const size_t ln = le ? (size_t)(le - l) : strlen(l);
		const size_t vn = ve ? (size_t)(ve - v) : strlen(v);
		snprintf(hs->group_name[g], sizeof hs->group_name[g], "%.*s%s%.*s%s",
				 (int)ln, l, vn ? "(" : "", (int)vn, v, vn ? ")" : "");
		l += le ? ln + 1 : ln;
		v += ve ? vn + 1 : vn;
	}
}

static void keymap_load(struct BackendHostState *hs)
{
	KeymapNames names;
	const char *from = "the console's";
	const char *spec = getenv("FNL_KMS_LAYOUT");
	bool named       = spec && spec[0];
	if (named && !keymap_names_parse(&names, spec)) {
		fnl_log(FNL_LOG_WARN,
				"FNL_KMS_LAYOUT=%s is not <layout>[(<variant>)]"
				"[,<more>][ <options>]; the console's layout is used instead",
				spec);
		named = false;
	}
	if (named)
		from = "FNL_KMS_LAYOUT's";
	else if (!keymap_names_console(&names))
		from = "the default, with no console keyboard configured";

	char shown[256], detail[192];
	const char *why = NULL;
	keymap_names_show(&names, shown, sizeof shown);
	if (FNL_FAULT("kms-no-keymap"))
		why = "FNL_FAULT";
	else if (!keymap_load_names(&hs->keymap, &names, NULL, detail,
								sizeof detail))
		why = detail;
	if (why) {
		memset(&hs->keymap, 0, sizeof hs->keymap);
		fnl_log(FNL_LOG_WARN,
				"no keymap for layout %s: %s, so text entry "
				"will type nothing",
				shown, why);
	} else {
		fnl_log(FNL_LOG_INFO, "KMS: layout %s, %s%s%s", shown, from,
				detail[0] ? "; left out: " : "", detail);
	}
	keymap_note_roles(hs);
	keymap_group_names(hs, &names);
	hs->group  = 0;
	hs->groups = keymap_groups(&hs->keymap);
}

/* ---- the cursor ------------------------------------------------------------
 *
 * Nothing draws a pointer on a bare output, so this does, on the CRTC's
 * cursor plane: a buffer the kernel moves without a frame being drawn. Drawn
 * here from text, three shapes, because there is no theme to load one from;
 * the rest of FnlCursor is the arrow, which says less and nothing wrong. A
 * '#' is black, a '+' white, anything else clear. */

static const char *const GLYPH_ARROW[] = {
	"#           ", "##          ", "#+#         ", "#++#        ",
	"#+++#       ", "#++++#      ", "#+++++#     ", "#++++++#    ",
	"#+++++++#   ", "#++++++++#  ", "#+++++++++# ", "#++++++#####",
	"#+++#++#    ", "#++# #++#   ", "#+#  #++#   ", "##    #++#  ",
	"#     #++#  ", "       #++# ", "       ###  ",
};

static const char *const GLYPH_IBEAM[] = {
	"#### ####", "#++#+#++#", "####+####", "   #+#   ",
	"   #+#   ", "   #+#   ", "   #+#   ", "   #+#   ",
	"   #+#   ", "   #+#   ", "   #+#   ", "   #+#   ",
	"   #+#   ", "####+####", "#++#+#++#", "#### ####",
};

static const char *const GLYPH_CROSS[] = {
	"      #+#      ", "      #+#      ", "      #+#      ", "      #+#      ",
	"      #+#      ", "      #+#      ", "#######+#######", "+++++++++++++++",
	"#######+#######", "      #+#      ", "      #+#      ", "      #+#      ",
	"      #+#      ", "      #+#      ", "      #+#      ",
};

typedef struct {
	const char *const *rows;
	int count;
	int hot_x, hot_y;
} GlyphArt;

#define ART(g) (g), (int)(sizeof(g) / sizeof(g)[0])
static const GlyphArt GLYPHS[KMS_GLYPH_COUNT] = {
	[KMS_GLYPH_ARROW] = { ART(GLYPH_ARROW), 0, 0 },
	[KMS_GLYPH_IBEAM] = { ART(GLYPH_IBEAM), 4, 8 },
	[KMS_GLYPH_CROSS] = { ART(GLYPH_CROSS), 7, 7 },
};
#undef ART

/* fnl_set_cursor()'s shapes, as glyphs. */
static const KmsGlyph CALLER_GLYPHS[] = {
	[FNL_CURSOR_DEFAULT]     = KMS_GLYPH_ARROW,
	[FNL_CURSOR_TEXT]        = KMS_GLYPH_IBEAM,
	[FNL_CURSOR_POINTER]     = KMS_GLYPH_ARROW,
	[FNL_CURSOR_CROSSHAIR]   = KMS_GLYPH_CROSS,
	[FNL_CURSOR_MOVE]        = KMS_GLYPH_ARROW,
	[FNL_CURSOR_EW_RESIZE]   = KMS_GLYPH_ARROW,
	[FNL_CURSOR_NS_RESIZE]   = KMS_GLYPH_ARROW,
	[FNL_CURSOR_NOT_ALLOWED] = KMS_GLYPH_ARROW,
	[FNL_CURSOR_WAIT]        = KMS_GLYPH_ARROW,
};
_Static_assert(sizeof CALLER_GLYPHS / sizeof CALLER_GLYPHS[0] ==
				   FNL_CURSOR_WAIT + 1,
			   "a FnlCursor was appended without a glyph for it here");

/* Said once per output: a move to another CRTC asks afresh, since one
 * refusal at a move is the render thread's mode set having just switched
 * this one off. */
static void cursor_warn(struct BackendState *p, uint32_t crtc, const char *what)
{
	if (p->cursor_warned && p->cursor_warned_crtc == crtc)
		return;
	p->cursor_warned      = true;
	p->cursor_warned_crtc = crtc;
	fnl_log(FNL_LOG_WARN, "KMS: %s (%s), so the pointer is not shown", what,
			strerror(errno));
}

/* A dumb buffer the plane's size, mapped and cleared, for the caller to draw
 * into and hand to cursor_buffer_wrap(); NULL where the kernel gave none.
 * The plane's whole size whatever is drawn: the legacy ioctl takes the
 * sizes the driver names and no other on several drivers. */
static unsigned char *cursor_buffer_map(struct BackendState *p,
										struct drm_mode_create_dumb *cd)
{
	*cd = (struct drm_mode_create_dumb){
		.width  = p->cursor_w,
		.height = p->cursor_h,
		.bpp    = 32,
	};
	if (drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_CREATE_DUMB, cd) < 0)
		return NULL;
	struct drm_mode_map_dumb md = { .handle = cd->handle };
	unsigned char *px           = MAP_FAILED;
	if (drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_MAP_DUMB, &md) == 0)
		px = mmap(NULL, (size_t)cd->size, PROT_READ | PROT_WRITE, MAP_SHARED,
				  p->host->card_fd, (off_t)md.offset);
	if (px == MAP_FAILED) {
		struct drm_mode_destroy_dumb dd = { .handle = cd->handle };
		drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
		return NULL;
	}
	memset(px, 0, (size_t)cd->size);
	return px;
}

/* The drawn buffer unmapped, and the framebuffer an atomic commit names
 * made around it, ARGB8888 as a cursor plane takes. A driver without atomic
 * needs none -- the legacy cursor ioctl wraps the handle itself -- and a
 * refusal here leaves the buffer to that ioctl (*fb stays 0). */
static void cursor_buffer_wrap(struct BackendState *p, unsigned char *px,
							   const struct drm_mode_create_dumb *cd,
							   uint32_t *handle, uint32_t *fb)
{
	munmap(px, (size_t)cd->size);
	*handle = cd->handle;
	*fb     = 0;
	if (p->host->atomic) {
		struct drm_mode_fb_cmd2 f = {
			.width        = p->cursor_w,
			.height       = p->cursor_h,
			.pixel_format = DRM_FORMAT_ARGB8888,
			.handles      = { cd->handle },
			.pitches      = { cd->pitch },
		};
		if (drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_ADDFB2, &f) == 0)
			*fb = f.fb_id;
	}
}

/* Its framebuffer first: the buffer is what the framebuffer names. */
static void cursor_buffer_free(struct BackendState *p, uint32_t *handle,
							   uint32_t *fb)
{
	if (*fb) {
		uint32_t id = *fb;
		drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_RMFB, &id);
		*fb = 0;
	}
	if (*handle) {
		struct drm_mode_destroy_dumb dd = { .handle = *handle };
		drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
		*handle = 0;
	}
}

static bool glyph_make(struct BackendState *p, KmsGlyph g)
{
	const GlyphArt *art = &GLYPHS[g];
	if (!art->rows || FNL_FAULT("kms-no-cursor"))
		return false; /* KMS_GLYPH_IMAGE is image_make()'s */
	struct drm_mode_create_dumb cd;
	unsigned char *px = cursor_buffer_map(p, &cd);
	if (!px)
		return false;
	for (int y = 0; y < art->count && (uint32_t)y < cd.height; y++) {
		const char *row = art->rows[y];
		for (int x = 0; row[x] && (uint32_t)x < cd.width; x++) {
			const uint32_t v = row[x] == '#'   ? 0xff000000u
							   : row[x] == '+' ? 0xffffffffu
											   : 0u;
			memcpy(px + (size_t)y * cd.pitch + (size_t)x * 4u, &v, 4);
		}
	}
	cursor_buffer_wrap(p, px, &cd, &p->glyph_handle[g], &p->glyph_fb[g]);
	return true;
}

/* The glyph's hot spot inside its buffer. */
static int glyph_hot_x(const struct BackendState *p, KmsGlyph g)
{
	return g == KMS_GLYPH_IMAGE ? p->image_hot_x : GLYPHS[g].hot_x;
}

static int glyph_hot_y(const struct BackendState *p, KmsGlyph g)
{
	return g == KMS_GLYPH_IMAGE ? p->image_hot_y : GLYPHS[g].hot_y;
}

static void cursor_quiesce(struct BackendState *p);

/* App::cursor_image in KMS_GLYPH_IMAGE's buffer, made once per image. The
 * pixels go in as they are: CursorImage is premultiplied ARGB8888, which is
 * the cursor plane's format and the blend the kernel assumes for it, and a
 * bare output has no scale to apply, so the image is shown pixel for pixel,
 * as on X11 (fenestal.h).
 *
 * An image larger than the plane -- FNL_CURSOR_IMAGE_MAX is 256 and a driver
 * may give 64 -- is cropped to the plane: from the image's top left where
 * the hot spot falls inside that, else centred on it, rather than shown as the
 * shape: the call has already answered that images are shown here, and the
 * part of the picture at the hot spot is the part that aims. Said once.
 *
 * The buffer replaced is kept (image_old_*) until the plane shows this one;
 * see cursor_image_settle(). False where the kernel gave no buffer, and the
 * shape is shown instead. Pump thread; the mover is quiesced first, since
 * it may be committing the framebuffer about to be retired. */
static bool image_make(App *a)
{
	struct BackendState *p = a->backend_state;
	const CursorImage *img = a->cursor_image;
	if (p->glyph_handle[KMS_GLYPH_IMAGE] && p->image_gen == a->cursor_image_gen)
		return true;
	if (p->image_failed_gen == a->cursor_image_gen)
		return false;
	struct drm_mode_create_dumb cd;
	unsigned char *px = NULL;
	if (!FNL_FAULT("kms-no-cursor-image"))
		px = cursor_buffer_map(p, &cd);
	if (!px) {
		p->image_failed_gen = a->cursor_image_gen;
		fnl_log(FNL_LOG_WARN, "KMS: no buffer for the cursor image (%s); the "
							  "shape instead",
				strerror(errno));
		return false;
	}
	const int pw = (int)cd.width, ph = (int)cd.height;
	int ox = 0, oy = 0;
	if (img->w > pw)
		ox = img->hot_x < pw ? 0
			 : img->hot_x - pw / 2 > img->w - pw ? img->w - pw
												  : img->hot_x - pw / 2;
	if (img->h > ph)
		oy = img->hot_y < ph ? 0
			 : img->hot_y - ph / 2 > img->h - ph ? img->h - ph
												  : img->hot_y - ph / 2;
	if ((img->w > pw || img->h > ph) && !p->image_crop_said) {
		p->image_crop_said = true;
		fnl_log(FNL_LOG_INFO,
				"KMS: a %dx%d cursor image is cropped to the %dx%d cursor "
				"plane around its hot spot",
				img->w, img->h, pw, ph);
	}
	const int cw = img->w - ox < pw ? img->w - ox : pw;
	const int ch = img->h - oy < ph ? img->h - oy : ph;
	for (int y = 0; y < ch; y++)
		memcpy(px + (size_t)y * cd.pitch,
			   &img->px[(size_t)(y + oy) * (size_t)img->w + (size_t)ox],
			   (size_t)cw * 4u);

	cursor_quiesce(p);
	/* The current buffer may be on the plane: kept until another is. One
	 * already waiting means the current one never reached the plane (any
	 * show since would have let the waiting one go), so that one is freed
	 * now and the waiting one stays. */
	if (p->image_old_handle)
		cursor_buffer_free(p, &p->glyph_handle[KMS_GLYPH_IMAGE],
						   &p->glyph_fb[KMS_GLYPH_IMAGE]);
	else {
		p->image_old_handle = p->glyph_handle[KMS_GLYPH_IMAGE];
		p->image_old_fb     = p->glyph_fb[KMS_GLYPH_IMAGE];
	}
	cursor_buffer_wrap(p, px, &cd, &p->glyph_handle[KMS_GLYPH_IMAGE],
					   &p->glyph_fb[KMS_GLYPH_IMAGE]);
	p->image_gen   = a->cursor_image_gen;
	p->image_hot_x = img->hot_x - ox;
	p->image_hot_y = img->hot_y - oy;
	p->image_stale = p->glyph_shown == KMS_GLYPH_IMAGE;
	return true;
}

/* The plane has taken something else since an image was replaced: the
 * buffer that image was in is no longer scanned out, and goes. */
static void cursor_image_settle(struct BackendState *p)
{
	if (p->image_old_handle || p->image_old_fb)
		cursor_buffer_free(p, &p->image_old_handle, &p->image_old_fb);
}

/* Whether this window's cursor goes by atomic commits on `crtc`: the driver
 * took the capability, the CRTC has a cursor plane, and this window has not had
 * three cursor commits refused in a row. A cursor plane is a CRTC's, so a
 * window that moves to another output asks afresh. */
static bool cursor_atomic(const struct BackendState *p, uint32_t crtc)
{
	return p->host->atomic && !p->cursor_legacy &&
		   kms_atomic_cursor_at(p->host->atomic, crtc);
}

/* `g` (or nothing) on the CRTC's cursor plane through an atomic commit, its
 * hot spot at (x, y). False where the kernel refused it, and the legacy ioctl
 * then answers this one; three refused with nothing taken make the legacy
 * ioctl the window's on that CRTC, one line saying so. A refusal can be a
 * race -- the render thread's mode set switching the CRTC off between the
 * lit check and the commit -- so one is not the plane's last word. */
static bool cursor_atomic_send(struct BackendState *p, uint32_t crtc,
							   KmsGlyph g, int x, int y, bool wait)
{
	bool ok = g == KMS_GLYPH_NONE
				  ? kms_atomic_cursor_off(p->host->atomic, crtc, wait)
				  : kms_atomic_cursor_set(p->host->atomic, crtc,
										  p->glyph_fb[g], x, y, p->cursor_w,
										  p->cursor_h, wait);
	/* A commit the CRTC is busy for -- a flip or a cursor commit still
	 * pending there, until its vblank -- is no word about the plane, and
	 * a fast mouse meets three inside one frame: answered by the legacy
	 * ioctl this once, and not counted. */
	const bool busy = !ok && errno == EBUSY;
	/* The plane refusing, forced (DESIGN *Forcing the paths that never
	 * run*): three in a row and the legacy ioctl is the window's. */
	if (FNL_FAULT("kms-cursor-legacy"))
		ok = false;
	else if (busy)
		return false;
	if (ok)
		p->cursor_refused = 0;
	else if (++p->cursor_refused >= 3) {
		p->cursor_legacy = true;
		fnl_log(FNL_LOG_INFO,
				"KMS: the cursor plane took no atomic commit (%s); the "
				"legacy cursor ioctl is used",
				strerror(errno));
	}
	return ok;
}

/* After a switch the pump looks for the new output's CRTC this often and
 * this many times: the render thread's mode set is a frame or two away,
 * and a device rebuild on the display path some hundred milliseconds. */
#define CURSOR_RECHECK_MS 50
#define CURSOR_RECHECKS 100

/* The least time from one of the mover's moves to the next. The plane shows
 * the place it holds once a refresh, so at 60 Hz all but one of a 1 kHz
 * mouse's moves in a refresh are never seen, and each costs the mover
 * 60-80 us (elitebook): spaced so, the moves are some 480 a second whatever
 * the mouse's rate -- at 4 kHz the mover 4.7% of a core, against 29.3 with
 * a move a report -- and the place shown is a millisecond older, mean, and
 * two at most. One move a refresh, timed to the vblank, would cost less,
 * but needs a refresh clock per CRTC, has none to follow under a variable
 * refresh, and shows a whole frame late whenever its timer is. DESIGN *A
 * move a report*. */
#define CURSOR_MOVE_GAP_S 0.002

/* The cursor's moves, off the pump. A move can wait for the CRTC's flips: a
 * synchronous atomic commit always, and the legacy MOVE wherever the driver
 * will not make it asynchronously -- amdgpu, while the primary plane leaves
 * part of the CRTC uncovered: each MOVE then ran the whole atomic check and
 * took 33 ms on elitebook, against 0.05. The pump that sat in one read no
 * key and no button until it came back, and with an ioctl a report, a 1 kHz
 * mouse ran far ahead of the cursor. Only the *place* of an already-shown
 * shape goes this way; the thread sends the newest one it was handed, no
 * sooner than CURSOR_MOVE_GAP_S after the last, so moves coalesce to one a
 * gap where the driver keeps up and to one a frame where it does not.
 * Anything else that touches the plane -- a shape, a hide, the close --
 * calls cursor_quiesce() first, which drops a move not yet begun and waits
 * out one that has. */
static void *cursor_mover(void *arg)
{
	struct BackendState *p = arg;
	fnl_mutex_lock(&p->mv_lock);
	while (!p->mv_quit) {
		if (!p->mv_has) {
			/* Woken by every post that finds it here and by the stop, each
			 * under the lock it waits with: the bound wakes an idle thread
			 * for nothing, and is long. */
			p->mv_asleep = true;
			fnl_cond_wait_for(&p->mv_work, &p->mv_lock, 60.0);
			p->mv_asleep = false;
			continue;
		}
		/* The gap since the last move waited out, unwoken: the posts that
		 * arrive meanwhile only replace the place, and the newest goes. */
		const double gap =
			p->mv_sent_at + CURSOR_MOVE_GAP_S - now_seconds();
		if (gap > 0.0) {
			fnl_cond_wait_for(&p->mv_work, &p->mv_lock, gap);
			continue;
		}
		const uint32_t crtc = p->mv_crtc, fb = p->mv_fb;
		const uint32_t w = p->mv_w, h = p->mv_h;
		const int x = p->mv_x, y = p->mv_y;
		const bool legacy = p->mv_legacy;
		p->mv_has     = false;
		p->mv_busy    = true;
		p->mv_sent_at = now_seconds();
		fnl_mutex_unlock(&p->mv_lock);
		bool ok;
		if (legacy) {
			struct drm_mode_cursor mv = { .flags   = DRM_MODE_CURSOR_MOVE,
										  .crtc_id = crtc,
										  .x       = x,
										  .y       = y };
			ok = drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_CURSOR, &mv) == 0;
			if (!ok) {
				const int err = errno;
				fnl_atomic_store_u32(&p->mv_errno, (uint32_t)err);
				/* Busy is the CRTC's moment -- a mode set under way -- and
				 * no word about the ioctl: the shape is sent afresh, and
				 * MOVE stays the way. */
				if (err != EBUSY)
					fnl_atomic_store_bool(&p->mv_move_refused, true);
			}
		} else {
			ok = kms_atomic_cursor_set(p->host->atomic, crtc, fb, x, y, w, h,
									   true);
		}
		if (!ok)
			fnl_atomic_store_bool(&p->mv_failed, true);
		fnl_mutex_lock(&p->mv_lock);
		p->mv_busy = false;
		fnl_cond_signal(&p->mv_idle);
	}
	fnl_mutex_unlock(&p->mv_lock);
	return NULL;
}

/* No move of ours is pending or in flight when this returns. */
static void cursor_quiesce(struct BackendState *p)
{
	if (!p->mv_started)
		return;
	fnl_mutex_lock(&p->mv_lock);
	p->mv_has = false;
	while (p->mv_busy)
		fnl_cond_wait_for(&p->mv_idle, &p->mv_lock, 0.1);
	fnl_mutex_unlock(&p->mv_lock);
}

/* Hand the thread the place, to go by the MOVE ioctl where `legacy` and by
 * the synchronous commit otherwise; false where it cannot be started, and
 * the caller sends the move itself. */
static bool cursor_move_post(struct BackendState *p, uint32_t crtc,
							 KmsGlyph g, int x, int y, bool legacy)
{
	if (!p->mv_inited) {
		fnl_mutex_init(&p->mv_lock);
		fnl_cond_init(&p->mv_work);
		fnl_cond_init(&p->mv_idle);
		p->mv_inited = true;
	}
	if (!p->mv_started) {
		if (p->mv_unstartable)
			return false;
		p->mv_quit    = false;
		p->mv_started = fnl_thread_start(&p->mv_thread, cursor_mover, p);
		if (!p->mv_started) {
			p->mv_unstartable = true;
			fnl_log(FNL_LOG_WARN, "KMS: the cursor's thread would not "
								  "start; the pump sends its moves");
			return false;
		}
	}
	fnl_mutex_lock(&p->mv_lock);
	p->mv_crtc   = crtc;
	p->mv_fb     = p->glyph_fb[g];
	p->mv_w      = p->cursor_w;
	p->mv_h      = p->cursor_h;
	p->mv_x      = x;
	p->mv_y      = y;
	p->mv_legacy = legacy;
	p->mv_has    = true;
	/* Woken only from waiting for work: waiting out the gap, the thread
	 * wakes on its own and takes the newest, and in a move it looks again
	 * after -- a wake a report would be a futex call a report, the cost
	 * the gap is there to bound. */
	const bool wake = p->mv_asleep;
	fnl_mutex_unlock(&p->mv_lock);
	if (wake)
		fnl_cond_signal(&p->mv_work); /* after the unlock: no held-lock wake */
	return true;
}

static void cursor_mover_stop(struct BackendState *p)
{
	if (p->mv_started) {
		fnl_mutex_lock(&p->mv_lock);
		p->mv_quit = true;
		p->mv_has  = false;
		fnl_cond_signal(&p->mv_work);
		fnl_mutex_unlock(&p->mv_lock);
		fnl_thread_join(p->mv_thread);
		p->mv_started = false;
	}
	if (p->mv_inited) {
		fnl_cond_destroy(&p->mv_work);
		fnl_cond_destroy(&p->mv_idle);
		fnl_mutex_destroy(&p->mv_lock);
		p->mv_inited = false;
	}
}

/* Take the cursor off the CRTC it was last shown on, if it may show one:
 * KMS_GLYPH_UNSET there is a show that failed or a move refused, with the
 * glyph before still on the plane, frozen where it was -- one this skipped
 * would stay on an output the window has left, and over the framebuffer the
 * close removes. */
static void cursor_hide(struct BackendState *p, bool wait)
{
	cursor_quiesce(p);
	const uint32_t crtc = p->cursor_on;
	if (crtc && p->glyph_shown != KMS_GLYPH_NONE) {
		if (cursor_atomic(p, crtc) &&
			kms_atomic_cursor_off(p->host->atomic, crtc, wait))
			return;
		struct drm_mode_cursor c = { .flags   = DRM_MODE_CURSOR_BO,
									 .crtc_id = crtc };
		drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_CURSOR, &c);
	}
}

/* Whether `crtc` is lit: a mode on it and a framebuffer on its plane. A
 * cursor set on one that is off is refused (EINVAL on amdgpu), and the copy
 * path switches off the CRTC of an output it leaves where the console does
 * not come back on it (kms_output_off()), so coming back the open's guess
 * may be off until the render thread's mode set. */
static bool crtc_lit(int fd, uint32_t crtc)
{
	struct drm_mode_crtc c = { .crtc_id = crtc };
	return drm_ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &c) == 0 && c.mode_valid &&
		   c.fb_id;
}

/* The plane took `g` at the pointer: whatever buffer an image replaced is
 * scanned out no longer. */
static void cursor_shown(struct BackendState *p, KmsGlyph g, uint32_t crtc,
						 int px, int py)
{
	p->glyph_shown = g;
	p->cursor_on   = crtc;
	p->cursor_at_x = px;
	p->cursor_at_y = py;
	if (g == KMS_GLYPH_IMAGE)
		p->image_stale = false;
	cursor_image_settle(p);
}

/* Show `g` with its hot spot at the pointer, or nothing for KMS_GLYPH_NONE.
 * A shape and its place go in one commit, and only a move when it stands. An
 * output that refused a cursor once is not asked again: the plane is either
 * there or not, and the ioctl would otherwise fail on every motion. */
static void cursor_show(App *a, KmsGlyph g)
{
	struct BackendState *p = a->backend_state;
	if (p->cursor_dropped)
		return;
	/* One seat, one pointer: only the window the pointer is over shows one,
	 * and the pump now rechecks every window (its output may come back) rather
	 * than the one fnl_pump() was handed -- so a recheck for a window that is
	 * not the focus must show nothing, not an arrow on an output no pointer is
	 * on. focus_set() moves this from one window to the next. */
	if (p->host->focus != a)
		g = KMS_GLYPH_NONE;
	/* On the display path -- the window holds the display -- the commit is made
	 * synchronous, so none of ours is left pending for Mesa's own NONBLOCK
	 * page-flip commit to be refused on (kms_atomic_cursor_set()'s header). The
	 * copy path flips under this backend's lock, where the lag f035cb9 took
	 * out would come back, so there it stays NONBLOCK. */
	const bool wait = fnl_atomic_load_ptr(&p->host->display_owner) == a;
	/* The plane is placed in the mode's pixels and the pointer kept in the
	 * frame's, which differ where the frame is squeezed into the mode. The
	 * glyph itself is the monitor's to stretch, as the frame is. */
	const int px = p->mode_w > 0 ? (int)(p->ptr_x * p->disp_w / p->mode_w)
								 : (int)p->ptr_x;
	const int py = p->mode_h > 0 ? (int)(p->ptr_y * p->disp_h / p->mode_h)
								 : (int)p->ptr_y;
	/* A move the thread's commit was refused: the shape is sent afresh, by
	 * the synchronous path that counts refusals and falls back to the
	 * legacy ioctl. */
	if (p->mv_started && fnl_atomic_load_bool(&p->mv_failed)) {
		cursor_quiesce(p);
		fnl_atomic_store_bool(&p->mv_failed, false);
		p->glyph_shown = KMS_GLYPH_UNSET;
		if (fnl_atomic_load_bool(&p->mv_move_refused)) {
			fnl_atomic_store_bool(&p->mv_move_refused, false);
			p->cursor_move_refused = true;
			fnl_log(FNL_LOG_INFO,
					"KMS: the cursor would not move by the legacy ioctl (%s); "
					"its moves are atomic commits",
					strerror((int)fnl_atomic_load_u32(&p->mv_errno)));
		}
	}
	/* The CRTC driving the output now, asked of the kernel until there is
	 * one: after a switch the render thread sets the mode, and the display
	 * path's driver chooses the CRTC itself. Until then the open's guess,
	 * and a shape set afresh once the answer is another CRTC. The walk is a
	 * property query per connector on the thread that reads input, so a
	 * motion report makes it no more often than the recheck does. */
	if (!p->cursor_crtc) {
		const double now = now_seconds();
		if (now - p->cursor_probe_at >= (double)CURSOR_RECHECK_MS * 1e-3) {
			p->cursor_probe_at = now;
			p->cursor_crtc     = connector_live_crtc(
				p->host->card_fd, &p->host->outputs[p->out_cur]);
		}
	}
	/* The open's guess only while no other window holds an output: another
	 * window's mode set may have put that CRTC on its own output, and the
	 * pointer would be drawn there. The recheck finds this one's. */
	uint32_t crtc = p->cursor_crtc;
	if (!crtc && !(fnl_atomic_load_u32(&p->host->outputs_held) &
				  ~(1u << (unsigned)p->out_cur)))
		crtc = p->host->outputs[p->out_cur].crtc_id;
	if (!crtc) {
		if (!p->cursor_recheck) { /* asked again until one drives it */
			p->cursor_recheck    = CURSOR_RECHECKS;
			p->cursor_recheck_at = now_seconds();
		}
		return;
	}
	/* Refused on this output: not asked to show again per motion; another
	 * CRTC is another plane's to answer. A hide still runs: a pointer the
	 * output refused to show must still be taken off it. */
	if (p->cursor_warned && p->cursor_warned_crtc == crtc &&
		g != KMS_GLYPH_NONE)
		return;
	/* The CRTC's lit state, read once per CRTC and not per motion: a GETCRTC
	 * on every mouse move is a kernel ioctl that would block the pump behind
	 * the render thread's mode set. Re-checked when the CRTC is first known
	 * or changes (cursor_lit_for), and again by cursor_recheck() after a
	 * switch, when the render thread's mode set may have just lit it. */
	if (crtc != p->cursor_lit_for) {
		p->cursor_lit_for = crtc;
		p->cursor_lit     = crtc_lit(p->host->card_fd, crtc);
	}
	/* Another CRTC is another plane and another driver path: what the last
	 * one refused is asked of this one afresh (cursor_atomic()). */
	if (crtc != p->cursor_refused_for) {
		p->cursor_refused_for  = crtc;
		p->cursor_legacy       = false;
		p->cursor_refused      = 0;
		p->cursor_move_refused = false;
	}
	/* Nothing to send: answered before the ioctl below, which a pad's
	 * sub-pixel motion -- four reports in five move no whole pixel -- would
	 * otherwise pay for every time. */
	if (crtc != p->cursor_on) {
		cursor_hide(p, wait);
		/* Nothing of ours on any plane now: a CRTC kept here would be hidden
		 * again at every report until this one is lit, and another window's
		 * pointer may be on it by then. */
		p->glyph_shown = KMS_GLYPH_UNSET;
		p->cursor_on   = 0;
	}
	/* Nothing to show, and nothing of ours on a plane (cursor_on is set by
	 * a show that took alone): an "off" commit would change nothing, and on
	 * the copy path leave the CRTC busy for the frame's own flip. */
	if (g == KMS_GLYPH_NONE && !p->cursor_on) {
		p->glyph_shown = KMS_GLYPH_NONE;
		return;
	}
	/* The plane shows this glyph's buffer: an image replaced since is the
	 * same glyph in another buffer, which wants setting, not moving. */
	const bool same =
		g == p->glyph_shown && !(g == KMS_GLYPH_IMAGE && p->image_stale);
	if (same &&
		(g == KMS_GLYPH_NONE || (px == p->cursor_at_x && py == p->cursor_at_y)))
		return;
	/* Not yet lit: the recheck sets the shape once a CRTC drives the output,
	 * and a refusal from one that is off is not the output refusing a
	 * cursor, which would be taken as the last word (cursor_warn()). The
	 * lit state is cached per CRTC change (cursor_lit), so this is a flag
	 * test on the hot path, not a GETCRTC per motion. A hide goes through:
	 * the plane can be taken off a dark CRTC, and held back, the glyph would
	 * be back on it when it lights, the recheck seeing its CRTC unchanged. */
	if (!p->cursor_lit && g != KMS_GLYPH_NONE) {
		if (!p->cursor_recheck) {
			p->cursor_recheck    = CURSOR_RECHECKS;
			p->cursor_recheck_at = now_seconds();
		}
		return;
	}

	/* A move of a shape already on the plane, on either path: the legacy
	 * ioctl, MOVE alone, which leaves no commit pending. On the copy path the
	 * commit below is NONBLOCK and pends on the CRTC until its vblank, and a
	 * mouse's 1 kHz of them meets the frame's own flip, which is refused with
	 * EBUSY and its frame dropped. On the display path it is synchronous, and a
	 * synchronous commit waits for the CRTC's flip: the place the kernel is
	 * given is the one the pointer had at a vblank, up to a frame and a half
	 * old under steady motion, and it holds the CRTC's modeset lock while it
	 * waits, so Mesa's own NONBLOCK flip waits behind it. MOVE alone is the
	 * legacy cursor's fast path -- i915's `intel_legacy_cursor_update()`
	 * writes the plane under vblank evasion with no commit at all -- and the
	 * core completes its flip_done at once, which is what
	 * kms_atomic_cursor_set() cannot do while it waits for a vblank
	 * (07807f3: a commit of ours left pending is Mesa's flip refused, and a
	 * lost surface). Measured on schenker's eDP: the pointer's motion is
	 * 8.2 ms old, mean, against 17.2. A driver that refuses it says so once
	 * and the synchronous commit answers the moves.
	 *
	 * Sent by the mover, not here: MOVE is fast only where the driver takes
	 * it asynchronously, and where it does not it waits for the vblank, one
	 * a report, so the pump fell further behind the mouse with every frame
	 * (cursor_mover()). The thread coalesces; inline is only where it cannot
	 * be started. */
	if (g != KMS_GLYPH_NONE && same && crtc == p->cursor_on &&
		!p->cursor_move_refused &&
		cursor_move_post(p, crtc, g, px - glyph_hot_x(p, g),
						 py - glyph_hot_y(p, g), true)) {
		p->cursor_at_x = px;
		p->cursor_at_y = py;
		return;
	}
	if (g != KMS_GLYPH_NONE && same && crtc == p->cursor_on &&
		!p->cursor_move_refused) {
		struct drm_mode_cursor mv = {
			.flags   = DRM_MODE_CURSOR_MOVE,
			.crtc_id = crtc,
			.x       = px - glyph_hot_x(p, g),
			.y       = py - glyph_hot_y(p, g),
		};
		if (drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_CURSOR, &mv) == 0) {
			p->cursor_at_x = px;
			p->cursor_at_y = py;
			return;
		}
		if (errno != EBUSY) { /* busy: the mover's rule, above */
			p->cursor_move_refused = true;
			fnl_log(FNL_LOG_INFO,
					"KMS: the cursor would not move by the legacy ioctl (%s); "
					"its moves are atomic commits",
					strerror(errno));
		}
	}
	/* A move the legacy ioctl would not take goes to the thread: it sends the
	 * newest place, and its commit is the synchronous one the display path
	 * needs. The copy path's moves are this thread's, NONBLOCK, below. */
	if (wait && g != KMS_GLYPH_NONE && same &&
		crtc == p->cursor_on && p->glyph_fb[g] && cursor_atomic(p, crtc) &&
		cursor_move_post(p, crtc, g, px - glyph_hot_x(p, g),
						 py - glyph_hot_y(p, g), false)) {
		p->cursor_at_x = px;
		p->cursor_at_y = py;
		return;
	}
	cursor_quiesce(p);

	/* The glyph's buffer, made once per shape and shared by both paths. */
	if (g != KMS_GLYPH_NONE && !p->glyph_handle[g] && !glyph_make(p, g)) {
		cursor_warn(p, crtc, "no buffer for the cursor plane");
		/* The shape before taken off, as the line says: left, it would
		 * stay frozen where it was, since a refused output is not asked
		 * to show again. And the shape unknown, not the one that failed,
		 * or a later show at the same place would be taken as done. */
		cursor_hide(p, wait);
		p->glyph_shown = KMS_GLYPH_UNSET;
		return;
	}
	const int cx = g != KMS_GLYPH_NONE ? px - glyph_hot_x(p, g) : 0;
	const int cy = g != KMS_GLYPH_NONE ? py - glyph_hot_y(p, g) : 0;
	/* An atomic commit names the framebuffer around that buffer; a glyph the
	 * kernel would not wrap, or a plane that refused a commit, is the legacy
	 * ioctl's, which wraps the buffer itself. */
	if (cursor_atomic(p, crtc) && (g == KMS_GLYPH_NONE || p->glyph_fb[g]) &&
		cursor_atomic_send(p, crtc, g, cx, cy, wait)) {
		if (!p->cursor_atomic_said) {
			p->cursor_atomic_said = true;
			fnl_log(FNL_LOG_INFO, "KMS: the cursor plane on CRTC %u by "
								  "atomic commits", crtc);
		}
		cursor_shown(p, g, crtc, px, py);
		return;
	}

	struct drm_mode_cursor c = { .crtc_id = crtc };
	if (!same) {
		c.flags |= DRM_MODE_CURSOR_BO;
		if (g != KMS_GLYPH_NONE) {
			c.handle = p->glyph_handle[g];
			c.width  = p->cursor_w;
			c.height = p->cursor_h;
		}
	}
	if (g != KMS_GLYPH_NONE) {
		c.flags |= DRM_MODE_CURSOR_MOVE;
		c.x = cx;
		c.y = cy;
	}
	if (drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_CURSOR, &c) < 0) {
		cursor_warn(p, crtc, "the output took no cursor");
		cursor_hide(p, wait); /* as at a buffer not made, above */
		p->glyph_shown = KMS_GLYPH_UNSET;
		return;
	}
	cursor_shown(p, g, crtc, px, py);
}

/* The caller's shape, or its image where one is set and its buffer made;
 * the shape where it could not be (image_make() said so). */
static void cursor_update(App *a, Zone z, Edge edge)
{
	const DecoCursor c = deco_cursor(a, z, edge);
	KmsGlyph g         = c.kind == DECO_CURSOR_HIDDEN ? KMS_GLYPH_NONE
						 : c.kind == DECO_CURSOR_EDGE ? KMS_GLYPH_ARROW
													  : CALLER_GLYPHS[c.shape];
	if (c.kind == DECO_CURSOR_SHAPE && c.image && image_make(a))
		g = KMS_GLYPH_IMAGE;
	cursor_show(a, g);
}

/* fnl_set_cursor() moved the shape, or the pointer is new: the shape is
 * decided again where the pointer stands. */
static void kms_cursor_changed(App *a)
{
	Edge edge;
	const Zone z = deco_hit(a, a->ptr_x, a->ptr_y, &edge);
	cursor_update(a, z, edge);
}

static void cursor_init(struct BackendState *p)
{
	struct BackendHostState *hs = p->host;
	struct drm_get_cap w = { .capability = DRM_CAP_CURSOR_WIDTH };
	struct drm_get_cap h = { .capability = DRM_CAP_CURSOR_HEIGHT };
	p->cursor_w = drm_ioctl(hs->card_fd, DRM_IOCTL_GET_CAP, &w) == 0 && w.value
					  ? (uint32_t)w.value
					  : 64u;
	p->cursor_h = drm_ioctl(hs->card_fd, DRM_IOCTL_GET_CAP, &h) == 0 && h.value
					  ? (uint32_t)h.value
					  : 64u;
	p->glyph_shown = KMS_GLYPH_UNSET;
}

/* The window left an output for the current one: the cursor comes off the
 * CRTC it was on and is set afresh, on whichever drives the new output, at
 * the next show -- a CRTC has its own cursor plane. */
static void cursor_moved(App *a)
{
	struct BackendState *p = a->backend_state;
	cursor_hide(p, fnl_atomic_load_ptr(&p->host->display_owner) == a);
	p->cursor_crtc      = 0;
	p->cursor_on        = 0;
	p->glyph_shown      = KMS_GLYPH_UNSET;
	p->cursor_recheck    = CURSOR_RECHECKS;
	p->cursor_recheck_at = now_seconds();
	p->cursor_probe_at  = 0.0; /* the next motion asks at once */
	p->cursor_lit_for   = 0;
	/* Another output's plane answers for itself: a refusal here is asked
	 * afresh. */
	p->cursor_warned = false;
}

/* After a switch, a pump turn that nothing woke: until the kernel names
 * the CRTC driving the new output, the cursor waits on the open's guess --
 * and a pointer nobody moves would leave it there. Asked on the recheck's
 * 50 ms clock, not on pump turns: a caller pumping faster than that would
 * spend the budget before the render thread's mode set. */
static void cursor_recheck(App *a)
{
	struct BackendState *p = a->backend_state;
	struct BackendHostState *hs = p->host;
	if (p->cursor_recheck <= 0)
		return;
	const double now = now_seconds();
	if (now - p->cursor_recheck_at < (double)CURSOR_RECHECK_MS * 1e-3)
		return;
	p->cursor_recheck_at = now;
	p->cursor_recheck--;
	const uint32_t live =
		connector_live_crtc(hs->card_fd, &hs->outputs[p->out_cur]);
	if (!live)
		return;
	/* The render thread may have lit the CRTC since the last check: make the
	 * next cursor_show() read its lit state again. */
	p->cursor_lit_for = 0;
	if (live == p->cursor_on) {
		p->cursor_recheck = 0;
		return;
	}
	p->cursor_crtc = live;
	const int left = p->cursor_recheck;
	kms_cursor_changed(a);
	/* Done once the CRTC found is lit, or the show did not ask. One bound
	 * and still dark is looked at again on what is left of the budget, not
	 * on the fresh one cursor_show() arms where it finds none: armed afresh
	 * at every find, a CRTC that stayed dark had the kernel asked twenty
	 * times a second for as long as it did. A motion report arms it again. */
	p->cursor_recheck =
		p->cursor_lit_for != live || p->cursor_lit ? 0 : left;
}

static void cursor_free(struct BackendState *p)
{
	cursor_quiesce(p);
	cursor_mover_stop(p);
	if (p->host->card_fd < 0)
		return;
	/* Synchronous: the plane must have let the buffer go before the
	 * framebuffers below are removed. */
	cursor_hide(p, true);
	for (int g = 0; g < KMS_GLYPH_COUNT; g++)
		cursor_buffer_free(p, &p->glyph_handle[g], &p->glyph_fb[g]);
	cursor_image_settle(p);
}

/* ---- publishing ---------------------------------------------------------- */

/* 100%, or the caller's override: a bare output says how many millimetres it
 * is, and a television says it wrongly, so no density is guessed from it. */
static int kms_scale120(const App *a)
{
	return a->scale_override120 > 0 ? a->scale_override120 : 120;
}

/* Whether an output can be shown PQ, and the peak it is told and tone-mapped
 * to: its EDID's, or the 1000-nit master of one that names none. */
static bool output_shows_pq(const KmsOutput *o)
{
	return (fnl_atomic_load_u32(&o->hdr) & KMS_HDR_OK) != 0;
}

static unsigned output_peak(const KmsOutput *o)
{
	const unsigned lum = fnl_atomic_load_u32(&o->hdr) & ~KMS_HDR_OK;
	return lum ? lum : 1000u;
}

/* The window is the mode, so its size is said whenever anything is. */
static void publish_mode(App *a)
{
	struct BackendState *p = a->backend_state;
	const int s120         = kms_scale120(a);
	const int w = px_to_pt(p->mode_w, s120), h = px_to_pt(p->mode_h, s120);
	const KmsOutput *o = &p->host->outputs[p->out_cur];
	app_publish_size(a, w, h, s120);
	app_publish_refresh(a, p->refresh_mhz);
	app_publish_output(a, o->name, w, h);
	/* How wide the monitor shows a pixel, its stretch of the mode to the
	 * panel undone by nothing: 1 where the frame is squeezed or the mode is
	 * the panel's shape. */
	const struct drm_mode_modeinfo *pm = &o->modes[o->mode_pref];
	float par = 1.0f;
	if (p->mode_w == p->disp_w && p->mode_h == p->disp_h &&
		((o->shape_off >> p->mode_cur) & 1u) && p->disp_w > 0 &&
		pm->vdisplay > 0)
		par = (float)((double)pm->hdisplay * p->disp_h /
					  ((double)pm->vdisplay * p->disp_w));
	app_publish_pixel_aspect(a, par);
	/* The headroom is the output's, and moves with it: the EDID's peak in
	 * SDR-white units where it can show PQ, 1.0 where it cannot. Said here,
	 * where every adoption of a selection passes, rather than once at the
	 * window's open -- a move to an HDR output would otherwise keep the old
	 * output's figure, or the renderer's 1000-nit default. */
	app_publish_peak(a, output_shows_pq(o)
							? (float)output_peak(o) / 203.0f : 1.0f);
}

/* ---- the keyboard -------------------------------------------------------- */

/* A set of keys as EVIOCGKEY gives one: a bit each by evdev code. */
static bool key_bit(const uint8_t *bits, size_t size, unsigned code)
{
	return code < 8u * size && ((bits[code / 8] >> (code % 8)) & 1u) != 0;
}

static void key_bit_set(uint8_t *bits, size_t size, unsigned code, bool on)
{
	if (code >= 8u * size)
		return;
	if (on)
		bits[code / 8] |= (uint8_t)(1u << (code % 8));
	else
		bits[code / 8] &= (uint8_t)~(1u << (code % 8));
}

/* The window that has the keyboard and the pointer, or `a` before one does:
 * one seat, one pointer, and the window under the pointer is both the
 * pointer's and the keyboard's (DESIGN *A second window*). */
static App *kms_focus(App *a)
{
	App *f = app_backend_host(a)->focus;
	return f ? f : a;
}

/* The modifiers, worked out from the keys held and their roles in the group
 * typed in: on a bare output nobody reports them, and the locks are this
 * backend's own toggles. */
static KeyMods kb_mods(const struct BackendState *p)
{
	struct BackendHostState *hs = p->host;
	bool shift = false, ctrl = false, alt = false, super = false, l3 = false;
	for (unsigned i = 0; i < sizeof hs->down; i++) {
		if (!hs->down[i])
			continue;
		for (unsigned b = 0; b < 8; b++) {
			if (!((hs->down[i] >> b) & 1u))
				continue;
			const uint8_t r = key_role(hs, i * 8u + b);
			shift = shift || (r & ROLE_SHIFT);
			ctrl  = ctrl || (r & ROLE_CTRL);
			alt   = alt || (r & ROLE_ALT);
			super = super || (r & ROLE_SUPER);
			l3    = l3 || (r & ROLE_LEVEL3);
		}
	}
	return (KeyMods){
		.shift   = shift,
		.lock    = hs->caps_on,
		.num     = hs->num_on,
		.level3  = l3,
		.command = alt || ctrl || super,
		.group   = hs->group,
		.alt     = alt,
		.ctrl    = ctrl,
		.super   = super,
	};
}

/* A group key pressed under `mods`: the group it moves to, and a line saying
 * so. True when the key was one, which then locks nothing else --
 * grp:caps_toggle puts ISO_Next_Group where Caps Lock was. */
static bool group_switch(struct BackendState *p, unsigned code,
						 const KeyMods *mods)
{
	struct BackendHostState *hs = p->host;
	unsigned to;
	if (!keymap_group_key(&hs->keymap, code + 8u, mods, hs->groups, &to))
		return false;
	if (to != hs->group) {
		hs->group = to;
		fnl_log(FNL_LOG_INFO, "KMS: typing in group %u of %u, %s", to + 1,
				hs->groups, hs->group_name[to][0] ? hs->group_name[to] : "?");
	}
	return true;
}

static void key_type(App *a, unsigned code, bool repeat)
{
	struct BackendState *p = a->backend_state;
	struct BackendHostState *hs = p->host;
	const KeyMods mods     = kb_mods(p);
	const uint32_t was     = hs->compose.dead;
	const uint32_t c =
		keymap_type(&hs->keymap, &hs->compose, code + 8u, &mods, repeat);
	app_text(a, c);
	if (hs->compose.dead != was) {
		char shown[8];
		keymap_composing(&hs->compose, shown);
		app_compose_set(a, shown);
	}
}

/* No input method to enable, but a field that closed mid-accent must not
 * leave the accent for the next one: X11's and Wayland's rule, for the
 * same composer. The composer is the host's and the keyboard's window's:
 * another window closing its field holds no accent of its own. */
static void kms_text_input_changed(App *a)
{
	if (app_text_input(a) || kms_focus(a) != a)
		return;
	app_backend_host(a)->compose.dead = 0;
	app_compose_set(a, NULL);
}

/* The lock lights, on keyboard `fd`, or on every keyboard where it is -1:
 * the toggles are kept here, and a keyboard shows none of its own without
 * being told. */
static void leds_write_to(struct BackendHostState *hs, int fd)
{
	struct input_event ev[3];
	memset(ev, 0, sizeof ev);
	ev[0].type  = EV_LED;
	ev[0].code  = LED_CAPSL;
	ev[0].value = hs->caps_on;
	ev[1].type  = EV_LED;
	ev[1].code  = LED_NUML;
	ev[1].value = hs->num_on;
	ev[2].type  = EV_SYN;
	ev[2].code  = SYN_REPORT;
	for (int i = 0; i < hs->input_count; i++)
		if (hs->inputs[i].lights && (fd < 0 || hs->inputs[i].fd == fd)) {
			ssize_t n = write(hs->inputs[i].fd, ev, sizeof ev);
			(void)n; /* a read-only open has no lights */
		}
}

static void leds_write(struct BackendState *p)
{
	leds_write_to(p->host, -1);
}

/* Whether a keyboard beside `d` holds the key. */
static bool key_held_beside(const struct BackendHostState *hs,
							const KmsInput *d, unsigned code)
{
	for (int i = 0; i < hs->input_count; i++)
		if (&hs->inputs[i] != d &&
			key_bit(hs->inputs[i].keys, sizeof hs->inputs[i].keys, code))
			return true;
	return false;
}

/* The kernel repeats every held key itself, as value 2, modifiers too; a
 * repeat goes through app_key_repeat() where the layout says the key
 * repeats, and types again where that says it does. */
static void on_key(App *a, KmsInput *d, unsigned code, int value)
{
	a = kms_focus(a);
	struct BackendState *p = a->backend_state;
	struct BackendHostState *hs = p->host;
	const FnlKey k         = key_from_evdev(code);

	if (value == 2) {
		if (keymap_held_repeats(&hs->keymap, code + 8u, k) &&
			app_key_repeat(a, k))
			key_type(a, code, true);
		return;
	}
	const bool pressed = value != 0;
	/* One press until every keyboard has let the key go, as button_post()
	 * has the buttons and a compositor its seat: Shift held on two and
	 * released on one is still held. */
	key_bit_set(d->keys, sizeof d->keys, code, pressed);
	if (key_bit(hs->down, sizeof hs->down, code) ==
		(pressed || key_held_beside(hs, d, code)))
		return;
	/* What the key does, from the modifiers held before it, as XKB takes
	 * it: counted with its own, Left Alt under grp:alts_toggle (or Shift
	 * under shifts_toggle) would switch the group at every press. */
	if (pressed) {
		const KeyMods mods = kb_mods(p);
		const bool grouped = group_switch(p, code, &mods);
		/* By the keysym the press selects: under ctrl:nocaps the Caps Lock
		 * key is Control and toggles nothing, and Caps Lock is Shift's
		 * level of Escape under caps:escape_shifted_capslock. */
		const uint32_t sym =
			keymap_pressed_sym(&hs->keymap, code + 8u, &mods);
		const uint8_t role = sym ? role_of_keysym(sym) : key_role(hs, code);
		if (!grouped && (role & (ROLE_CAPS | ROLE_NUM))) {
			if (role & ROLE_CAPS)
				hs->caps_on = !hs->caps_on;
			else
				hs->num_on = !hs->num_on;
			leds_write(p);
		}
	}
	key_bit_set(hs->down, sizeof hs->down, code, pressed);

	/* Key first, text second: the order fenestal.h promises. */
	if (app_key(a, k, pressed))
		key_type(a, code, false);
}

/* The keys a keyboard says are down, into its own set: at its open, and
 * after the kernel dropped events and the state has to be read rather than
 * followed. Of that keyboard alone: the read empties its queue of the key
 * events still in it, a press typed meanwhile among them. */
static void keys_read(KmsInput *d)
{
	uint8_t bits[KEY_CNT / 8];
	memset(bits, 0, sizeof bits);
	if (ioctl(d->fd, EVIOCGKEY(sizeof bits), bits) < 0)
		return;
	/* Keys alone: a keyboard with a pointer in it -- a wireless pair's
	 * receiver -- has its buttons in the same bits, and those are the
	 * pointer's, held by KmsInput::buttons and never typed. */
	memcpy(d->keys, bits, sizeof d->keys);
}

/* And into the held set, without acting on them. */
static void keys_seed(App *a, const KmsInput *d)
{
	struct BackendHostState *hs = app_backend_host(a);
	for (unsigned code = 0; code < 8u * sizeof d->keys; code++)
		if (key_bit(d->keys, sizeof d->keys, code)) {
			key_bit_set(hs->down, sizeof hs->down, code, true);
			app_key_seed(a, key_from_evdev(code));
		}
}

/* The held set made afresh from what each keyboard there is holds: after
 * one dropped events, or went. A key held on another stays held -- Control
 * on a laptop's own while a USB keyboard is pulled -- where clearing the set
 * would let it go unseen. Into the focused window's, where typing goes.
 * Nothing is posted: app_keys_clear() and app_key_seed() only say what is
 * held. */
static void keys_reseed(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	memset(hs->down, 0, sizeof hs->down);
	App *t = kms_focus(a);
	app_keys_clear(t);
	for (int i = 0; i < hs->input_count; i++)
		keys_seed(t, &hs->inputs[i]);
}

/* ---- the pointer --------------------------------------------------------- */

static double clampd(double v, double lo, double hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

/* Where the pointer is now, said to the caller and to the titlebar -- by
 * the window that has it alone: one moved to another output, or set
 * another mode, while the pointer is on another window keeps the point for
 * when it comes back, and is sent no motion and lights no hover after the
 * leave it was sent (focus_set()). */
static void pointer_moved(App *a)
{
	struct BackendState *p = a->backend_state;
	const int s120         = want_s120(a);
	a->ptr_x               = px_to_ptf(p->ptr_x, s120);
	a->ptr_y               = px_to_ptf(p->ptr_y, s120);
	if (kms_focus(a) != a)
		return;
	app_pointer_motion(a, a->ptr_x, a->ptr_y);
	deco_drag(a, a->ptr_x, a->ptr_y);
	Edge edge;
	const Zone z = deco_pointer_at(a, a->ptr_x, a->ptr_y, &edge);
	cursor_update(a, z, edge);
}

/* A window whose output is gone is on no desktop the pointer moves over;
 * kms_window_on_screen() is below, the pump's answer. */
static bool kms_window_on_screen(const App *a);

/* Whether the pointer and the keyboard can reach window `w`: on screen, and
 * not closing -- a window whose close was asked for has its render thread
 * joined (fnl_pump()) and keeps its output and its last frame until
 * fnl_shutdown(), and moved onto, it would take keys nobody drains. */
static bool in_reach(const App *w)
{
	return kms_window_on_screen(w) && !fnl_atomic_load_bool(&w->should_close);
}

/* The desktop the windows make, laid left to right each at its output's
 * mode; a window whose output is gone is in none of it. */
static void desktop_size(App *a, double *w, double *h)
{
	double tw = 0.0, th = 0.0;
	for (App *o = a->host->windows; o; o = o->next) {
		const struct BackendState *q = o->backend_state;
		if (!q || !in_reach(o))
			continue;
		tw += q->mode_w;
		if (q->mode_h > th)
			th = q->mode_h;
	}
	*w = tw > 0.0 ? tw : 1.0;
	*h = th > 0.0 ? th : 1.0;
}

/* The window whose output holds the desktop point, and the point in that
 * output; the last window past the end. NULL where none is on screen. */
static App *desktop_win(App *a, double gx, double gy, double *lx, double *ly)
{
	App *last = NULL;
	double ox = 0.0;
	for (App *o = a->host->windows; o; o = o->next) {
		const struct BackendState *q = o->backend_state;
		if (!q || !in_reach(o))
			continue;
		if (gx < ox + q->mode_w) {
			*lx = gx - ox;
			*ly = gy;
			return o;
		}
		ox += q->mode_w;
		last = o;
	}
	if (!last)
		return NULL;
	*lx = last->backend_state->mode_w - 1.0;
	*ly = gy;
	return last;
}

/* Where window `win` begins on the desktop; false where it is on none of
 * it. */
static bool desktop_origin(App *a, const App *win, double *ox)
{
	double x = 0.0;
	for (App *o = a->host->windows; o; o = o->next) {
		const struct BackendState *q = o->backend_state;
		if (!q || !in_reach(o))
			continue;
		if (o == win) {
			*ox = x;
			return true;
		}
		x += q->mode_w;
	}
	return false;
}

/* The keyboard and pointer move to `win`: the old window's cursor comes off
 * and it is told it lost the focus, the new one the other way. */
static void focus_set(App *a, App *win)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (hs->focus == win)
		return;
	if (hs->focus) {
		cursor_show(hs->focus, KMS_GLYPH_NONE);
		/* What it holds is the host's, not either window's: the window
		 * that takes the focus is seeded below, so a key held across the
		 * move is released there and not left held here for good. The
		 * held accent is the host's too, and is dropped as X11's and
		 * Wayland's focus loss drops theirs: a dead key typed here must
		 * not compose the next window's first letter, nor stay shown on
		 * the window that lost the keyboard. */
		app_keys_clear(hs->focus);
		/* Its buttons too, where it loses the pointer mid-press -- only
		 * when its output goes, since a press otherwise holds the pointer
		 * there (pointer_route_sized()): the release would go to the next
		 * window, which never had the press, and this one keep it. */
		App *old            = hs->focus;
		const uint32_t ms   = (uint32_t)(now_seconds() * 1000.0);
		const uint32_t held = old->buttons_down;
		for (unsigned b = 0; b < 32u && (old->buttons_down >> b); b++)
			if ((old->buttons_down >> b) & 1u)
				app_pointer_button(old, (FnlButton)b, false, old->ptr_x,
								   old->ptr_y, ms);
		/* And off every device: one that held them would otherwise keep its
		 * press, and another's release of the same button on the next
		 * window be taken for that one's and not posted (button_post()).
		 * The first device's own release then finds nothing to end. */
		for (int i = 0; i < hs->input_count; i++)
			hs->inputs[i].buttons &= ~held;
		/* The pointer has left it, for the window beside it: with windows
		 * side by side the desktop has an outside to each, and the hover
		 * its bar keeps goes with the pointer (app_pointer_presence()). */
		app_pointer_presence(old, false, old->ptr_x, old->ptr_y);
		hs->compose.dead = 0;
		app_compose_set(hs->focus, NULL);
		app_publish_focus(hs->focus, false);
		app_post_focus(hs->focus, false);
	}
	hs->focus = win;
	if (win) {
		for (unsigned code = 0; code < 8u * sizeof hs->down; code++)
			if ((hs->down[code / 8] >> (code % 8)) & 1u)
				app_key_seed(win, key_from_evdev(code));
		/* The pointer first, as it left the other: it is what brings the
		 * keyboard. */
		const struct BackendState *q = win->backend_state;
		const int s120               = want_s120(win);
		win->ptr_x                   = px_to_ptf(q->ptr_x, s120);
		win->ptr_y                   = px_to_ptf(q->ptr_y, s120);
		app_pointer_presence(win, true, win->ptr_x, win->ptr_y);
		app_publish_focus(win, true);
		app_post_focus(win, true);
	}
}

/* The keyboard and pointer to a window on a desktop the pointer reaches,
 * other than `skip`: one whose output is gone would take the keys typed
 * before the pointer moves, and show no cursor anywhere. One off it where
 * there is no other, with `any`; otherwise the focus stays. The cursor
 * shown where that window last had it: focus_set() takes the old one off
 * and puts none on, which a motion otherwise does. */
static void focus_on_screen(App *a, App *skip, bool any)
{
	App *next = NULL, *off = NULL;
	for (App *w = a->host->windows; w && !next; w = w->next) {
		if (w == skip || !w->backend_state)
			continue;
		if (in_reach(w))
			next = w;
		else if (!off)
			off = w;
	}
	if (!next && !any)
		return;
	if (!next)
		next = off;
	focus_set(a, next);
	if (next && in_reach(next))
		kms_cursor_changed(next);
}

/* The pointer put where the desktop says, the window under it told, and the
 * focus followed; `a` is any window, to reach the host's list. The desktop's
 * size is passed where the caller has just measured it: pointer_to() scales
 * an absolute report by it, and walking the window list twice for one report
 * is work the list has already answered. */
static void pointer_route_sized(App *a, double tw, double th)
{
	struct BackendHostState *hs = app_backend_host(a);
	hs->gx = clampd(hs->gx, 0.0, tw - 1.0);
	hs->gy = clampd(hs->gy, 0.0, th - 1.0);
	/* A press keeps the pointer on its window until the last button is up,
	 * as a window server's implicit grab does: let the focus follow it
	 * mid-press and the next window takes a release it never saw pressed,
	 * while this one holds the button for good and drags the titlebar's
	 * control the press began (deco_press()) when the pointer comes back. */
	const App *held = hs->focus;
	double ox;
	if (held && held->buttons_down && held->backend_state &&
		desktop_origin(a, held, &ox)) {
		const struct BackendState *q = held->backend_state;
		hs->gx = clampd(hs->gx, ox, ox + q->mode_w - 1.0);
		hs->gy = clampd(hs->gy, 0.0, q->mode_h - 1.0);
	}
	double lx, ly;
	App *win = desktop_win(a, hs->gx, hs->gy, &lx, &ly);
	if (!win)
		return;
	struct BackendState *p = win->backend_state;
	const double x = clampd(lx, 0.0, p->mode_w - 1.0);
	const double y = clampd(ly, 0.0, p->mode_h - 1.0);
	/* Pushed against an edge -- the desktop's, or a press's window's -- the
	 * point stays: no motion to post, no cursor to move. */
	if (win == hs->focus && x == p->ptr_x && y == p->ptr_y)
		return;
	p->ptr_x = x;
	p->ptr_y = y;
	focus_set(a, win);
	pointer_moved(win);
}

static void pointer_route(App *a)
{
	double tw, th;
	desktop_size(a, &tw, &th);
	pointer_route_sized(a, tw, th);
}

/* A delta in pixels: the pointer moves, or a captured one reports it. */
static void pointer_by(App *a, double dx, double dy)
{
	struct BackendHostState *hs = app_backend_host(a);
	App *win                   = hs->focus ? hs->focus : a;
	struct BackendState *p     = win->backend_state;
	if (dx == 0.0 && dy == 0.0)
		return;
	if (p && p->captured) {
		const int s120 = want_s120(win);
		app_pointer_relative(win, px_to_ptf(dx, s120), px_to_ptf(dy, s120));
		if (p->captured)
			app_reticle_move(win, dx, dy);
		return;
	}
	/* From where the window that has the pointer says it is, not from the
	 * desktop point: that is where the last report left it, and the layout
	 * may have moved under it since -- the window put on another output,
	 * a window to its left given a narrower mode or closed -- or it may lie
	 * below a shorter output's last row, where the window's own point
	 * stopped. Taken from the desktop point, the pointer jumps there. */
	double ox;
	if (p && desktop_origin(a, win, &ox)) {
		hs->gx = ox + p->ptr_x;
		hs->gy = p->ptr_y;
	}
	hs->gx += dx;
	hs->gy += dy;
	pointer_route(a);
}

/* An absolute device's report, onto the desktop. The axes are the device's
 * to state, so every difference of them is taken as a double, where no pair
 * of ints can overflow it. */
static void pointer_to(App *a, KmsInput *d)
{
	struct BackendHostState *hs = app_backend_host(a);
	App *win                   = hs->focus ? hs->focus : a;
	struct BackendState *p     = win->backend_state;
	const double sx = d->x_max > d->x_min ? (double)d->x_max - d->x_min : 1;
	const double sy = d->y_max > d->y_min ? (double)d->y_max - d->y_min : 1;
	double tw, th;
	desktop_size(a, &tw, &th);
	if (p && p->captured) {
		/* Taken in the device's units, which last_x holds exactly: against
		 * a pixel position kept as an int, every report would lose up to a
		 * pixel on each axis, always the same way. At the desktop's scale,
		 * as an uncaptured pen moves: the tablet is the desktop's, and a
		 * stroke is as many pixels captured or not, where scaled to the
		 * window's output alone it would go further with two windows open
		 * than with one. A desktop with no window on it is the window's own
		 * output. */
		if (tw < 2.0 || th < 2.0) {
			tw = p->mode_w;
			th = p->mode_h;
		}
		const double kx = (tw - 1.0) / sx, ky = (th - 1.0) / sy;
		if (d->have_last)
			pointer_by(a, ((double)d->ax - d->last_x) * kx,
					   ((double)d->ay - d->last_y) * ky);
		d->last_x    = d->ax;
		d->last_y    = d->ay;
		d->have_last = true;
		return;
	}
	hs->gx = ((double)d->ax - d->x_min) * (tw - 1.0) / sx;
	hs->gy = ((double)d->ay - d->y_min) * (th - 1.0) / sy;
	pointer_route_sized(a, tw, th);
}

/* A millimetre of finger on a touchpad, in pixels, unaccelerated: a little
 * under half of a laptop's panel for the width of its pad. */
#define PAD_PX_PER_MM 8.0
/* A pad that gives no resolution is taken to be this wide. */
#define PAD_ASSUMED_MM 100.0

static double pad_scale(int res, int lo, int hi)
{
	if (res > 0)
		return PAD_PX_PER_MM / res;
	return hi > lo ? PAD_PX_PER_MM * PAD_ASSUMED_MM / ((double)hi - lo) : 1.0;
}

/* Everything the report so far has moved, applied: at its end, and ahead of
 * a button inside it, so a click lands where the motion before it went. */
static void report_motion(App *a, KmsInput *d)
{
	if ((d->kind & KMS_PAD) && (d->ax_new || d->ay_new)) {
		if (d->touching && d->have_last) {
			d->dx += ((double)d->ax - d->last_x) *
					 pad_scale(d->x_res, d->x_min, d->x_max);
			d->dy += ((double)d->ay - d->last_y) *
					 pad_scale(d->y_res, d->y_min, d->y_max);
		}
		d->last_x    = d->ax;
		d->last_y    = d->ay;
		d->have_last = d->touching;
	} else if ((d->kind & KMS_TABLET) && (d->ax_new || d->ay_new)) {
		pointer_to(a, d);
	}
	d->ax_new = d->ay_new = false;
	pointer_by(a, d->dx, d->dy);
	d->dx = d->dy = 0.0;
}

/* A button of device `d` pressed or let go, said to the window that has the
 * pointer only where it changes what that window holds: each device's state
 * is counted once (KmsInput::buttons), and a button another device still
 * holds is not released under it. */
static void button_post(App *a, KmsInput *d, FnlButton b, bool down,
						uint32_t ms)
{
	const uint32_t bit = 1u << (unsigned)b;
	if (down == ((d->buttons & bit) != 0))
		return;
	d->buttons ^= bit;
	struct BackendHostState *hs = app_backend_host(a);
	if (!down)
		for (int i = 0; i < hs->input_count; i++)
			if (&hs->inputs[i] != d && (hs->inputs[i].buttons & bit))
				return;
	App *win = kms_focus(a);
	if (down == ((win->buttons_down & bit) != 0))
		return;
	app_pointer_button(win, b, down, win->ptr_x, win->ptr_y, ms);
}

static void on_button(App *a, KmsInput *d, unsigned code, int value,
					  uint32_t ms)
{
	/* The kernel repeats a held button as it repeats a key, on a device
	 * that has EV_REP -- one node that is a keyboard and a pointer both: a
	 * repeat is no new press, nor a pad's finger set down again. */
	if (value == 2)
		return;
	FnlButton b;
	switch (code) {
	case BTN_LEFT: b = FNL_BUTTON_LEFT; break;
	case BTN_RIGHT: b = FNL_BUTTON_RIGHT; break;
	case BTN_MIDDLE: b = FNL_BUTTON_MIDDLE; break;
	/* A pen's barrel buttons, as a pen's are on every backend: the first
	 * is the right button, the second the middle one. */
	case BTN_STYLUS: b = FNL_BUTTON_RIGHT; break;
	case BTN_STYLUS2: b = FNL_BUTTON_MIDDLE; break;
	case BTN_TOUCH:
		/* A pad's finger, or a tablet's tip, which is a left press; a
		 * touchscreen's is a contact's (touch_event()). */
		if (d->kind & KMS_PAD) {
			d->touching  = value != 0;
			d->have_last = false;
			return;
		}
		/* A new contact lands where it lands: from the last one's point it
		 * is no motion, and captured it would move the view by the gap.
		 * And the press is held to the report's end (touch_flush()): the
		 * kernel's pointer emulation sends the touch ahead of its place,
		 * and delivered here it would press where the last contact was,
		 * in the window that one was over, and then drag to the finger. */
		if (d->kind & KMS_TABLET) {
			d->have_last   = false;
			d->touch_owed  = true;
			d->touch_value = value != 0;
			d->touch_ms    = ms;
			return;
		}
		b = FNL_BUTTON_LEFT;
		break;
	default: return;
	}
	/* A direct device's button held to the report's end, as its touch is:
	 * where the report puts the pointer is known only then -- a puck lifted
	 * out of reach with a button held sends the release in the report that
	 * puts both axes at 0, which its end takes back (KmsInput::tool_out),
	 * and routed here the release would land in the desktop's corner. */
	if (d->kind & KMS_TABLET) {
		const uint8_t bit = (uint8_t)(1u << b);
		d->btn_owed |= bit;
		d->btn_down  = value ? (uint8_t)(d->btn_down | bit)
							 : (uint8_t)(d->btn_down & ~bit);
		d->btn_ms    = ms;
		return;
	}
	report_motion(a, d);
	button_post(a, d, b, value != 0, ms);
}

/* At a report's end, after its motion: the touch and the buttons
 * on_button() held. */
static void touch_flush(App *a, KmsInput *d)
{
	if (d->touch_owed) {
		d->touch_owed = false;
		button_post(a, d, FNL_BUTTON_LEFT, d->touch_value, d->touch_ms);
	}
	for (unsigned b = 0; d->btn_owed; b++) {
		if (!((d->btn_owed >> b) & 1u))
			continue;
		d->btn_owed &= (uint8_t)~(1u << b);
		button_post(a, d, (FnlButton)b, (d->btn_down >> b) & 1u, d->btn_ms);
	}
}

/* The wheel's detents: positive is towards the user, which is down. */
static void on_wheel(App *a, KmsInput *d, double dx, double dy)
{
	report_motion(a, d);
	App *win = kms_focus(a);
	app_pointer_scroll(win, win->ptr_x, win->ptr_y, dx, dy);
}

/* ---- the devices --------------------------------------------------------- */

#define BITS_PER_LONG (8 * sizeof(unsigned long))
#define LONGS(n) (((n) + BITS_PER_LONG - 1) / BITS_PER_LONG)

static bool test_bit(const unsigned long *bits, unsigned i)
{
	return (bits[i / BITS_PER_LONG] >> (i % BITS_PER_LONG)) & 1ul;
}

/* What a device is, from what it says it can report. A keyboard has the
 * letters, so a lid switch or a power button is not one; a USB keyboard's
 * speaker keys come from a node of their own (the HID consumer page), as a
 * headset's do, and with no desktop nobody else answers them. A pen is asked
 * about first: a tablet's pen node can name BTN_TOOL_FINGER too, and is no
 * touchpad. A touchscreen is told from a tablet by INPUT_PROP_DIRECT, as
 * udev's input_id tells them; one with BTN_LEFT and no BTN_TOUCH, a
 * virtual machine's absolute mouse, stays a tablet. The bit sets are
 * EVIOCGBIT's, from the device or from sysfs (input_sysfs_kind()). */
static unsigned kind_of(const unsigned long *ev, const unsigned long *key,
						const unsigned long *rel, const unsigned long *axes,
						const unsigned long *prop)
{
	unsigned kind = 0;
	if (test_bit(ev, EV_KEY) && test_bit(key, KEY_A) && test_bit(key, KEY_Z) &&
		test_bit(key, KEY_SPACE))
		kind |= KMS_KEYBOARD;
	else if (test_bit(ev, EV_KEY) &&
			 (test_bit(key, KEY_MUTE) || test_bit(key, KEY_VOLUMEDOWN) ||
			  test_bit(key, KEY_VOLUMEUP)))
		kind |= KMS_KEYS;
	if (test_bit(ev, EV_REL) && test_bit(rel, REL_X) && test_bit(rel, REL_Y) &&
		test_bit(key, BTN_LEFT))
		kind |= KMS_MOUSE;
	if (test_bit(ev, EV_ABS) && test_bit(axes, ABS_X) &&
		test_bit(axes, ABS_Y)) {
		const bool direct = test_bit(prop, INPUT_PROP_DIRECT);
		if (test_bit(key, BTN_TOOL_PEN))
			kind |= KMS_TABLET | KMS_PEN;
		else if (test_bit(key, BTN_TOOL_FINGER) && !direct)
			kind |= KMS_PAD;
		else if (test_bit(key, BTN_TOUCH) && direct)
			kind |= KMS_TOUCH;
		else if (test_bit(key, BTN_LEFT) || test_bit(key, BTN_TOUCH))
			kind |= KMS_TABLET;
	}
	return kind;
}

static unsigned device_kind(int fd)
{
	unsigned long ev[LONGS(EV_CNT)], key[LONGS(KEY_CNT)], rel[LONGS(REL_CNT)],
		axes[LONGS(ABS_CNT)], prop[LONGS(INPUT_PROP_CNT)];
	memset(ev, 0, sizeof ev);
	memset(key, 0, sizeof key);
	memset(rel, 0, sizeof rel);
	memset(axes, 0, sizeof axes);
	memset(prop, 0, sizeof prop);
	if (ioctl(fd, EVIOCGBIT(0, sizeof ev), ev) < 0)
		return 0;
	ioctl(fd, EVIOCGBIT(EV_KEY, sizeof key), key);
	ioctl(fd, EVIOCGBIT(EV_REL, sizeof rel), rel);
	ioctl(fd, EVIOCGBIT(EV_ABS, sizeof axes), axes);
	ioctl(fd, EVIOCGPROP(sizeof prop), prop);
	unsigned kind = kind_of(ev, key, rel, axes, prop);
	/* A tablet is placed by its range, which sysfs does not say: one with
	 * none -- a device that names the axes and reports no extent, as some
	 * virtual ones do -- would put the pointer in one corner at every
	 * report, so it is no tablet, nor a touchscreen. */
	if (kind & (KMS_TABLET | KMS_TOUCH)) {
		struct input_absinfo x, y;
		if (ioctl(fd, EVIOCGABS(ABS_X), &x) < 0 ||
			ioctl(fd, EVIOCGABS(ABS_Y), &y) < 0 || x.maximum <= x.minimum ||
			y.maximum <= y.minimum)
			kind &= ~(unsigned)(KMS_TABLET | KMS_PEN | KMS_TOUCH);
	}
	return kind;
}

/* ---- touch and pen --------------------------------------------------------
 *
 * Every contact on a touchscreen is the caller's FNL_EVENT_TOUCH_*
 * (app_touch()), in the window it lands in, the screen mapped onto the
 * desktop as a tablet is (pointer_to()); and the first is also the pointer,
 * a left press where it lands and the pointer's motion while it moves, as
 * the X server and Windows make one for their clients. Protocol B's slots
 * are read, and the single-touch pair the kernel emulates beside them is
 * not: that follows the oldest finger, which is the next one down when the
 * first lifts, where the pointer ends with the first. A screen without
 * slots is one contact, slot 0, down while BTN_TOUCH is. A report's changes
 * are held to its SYN_REPORT (touch_sync()), so that a contact lands where
 * the report puts it, as touch_flush() holds a tablet's press.
 *
 * A pen is a tablet's pointer as it was, its tip a left press and its barrel
 * buttons the right and the middle (on_button()), with app_pen() beside them
 * at the report's end (pen_post()). */

/* An axis the device names, with its range and value; none where it names
 * no extent. */
static void axis_read(int fd, const unsigned long *axes, unsigned code,
					  KmsAxis *ax)
{
	struct input_absinfo i;
	memset(ax, 0, sizeof *ax);
	if (!test_bit(axes, code) || ioctl(fd, EVIOCGABS(code), &i) < 0 ||
		i.maximum <= i.minimum)
		return;
	ax->has   = true;
	ax->min   = i.minimum;
	ax->max   = i.maximum;
	ax->res   = i.resolution;
	ax->value = i.value;
}

/* `v` from 0 to 1 over the axis's range; `none` where there is no axis. */
static float axis_unit(const KmsAxis *ax, int v, float none)
{
	if (!ax->has)
		return none;
	return (float)clampd(((double)v - ax->min) / ((double)ax->max - ax->min),
						 0.0, 1.0);
}

/* A pen's tilt from upright, in degrees. The kernel gives ABS_TILT_X and
 * _Y a resolution in units per radian, as it gives the rotational axes
 * theirs (linux/input.h): hid-input converts a descriptor's degrees so.
 * That is read only where the range runs either side of 0, which is then
 * upright; any other range is taken to span -90 to 90, all the event can
 * say, for want of anything that says what its ends are. */
static float pen_tilt(const KmsAxis *ax)
{
	if (!ax->has)
		return 0.0f;
	double deg;
	if (ax->res > 0 && ax->min < 0 && ax->max > 0)
		deg = (double)ax->value / ax->res * (180.0 / 3.14159265358979323846);
	else
		deg = (((double)ax->value - ax->min) / ((double)ax->max - ax->min) *
				   2.0 -
			   1.0) *
			  90.0;
	return (float)clampd(deg, -90.0, 90.0);
}

static float touch_pressure(const KmsInput *d, const KmsTouch *t)
{
	return axis_unit(&d->pres, t->pressure, 1.0f);
}

/* Where a contact is on the desktop, in pixels, scaled as pointer_to()
 * scales a tablet's report. */
static void touch_at(const KmsInput *d, const KmsTouch *t, double tw,
					 double th, double *gx, double *gy)
{
	const double sx = d->x_max > d->x_min ? (double)d->x_max - d->x_min : 1;
	const double sy = d->y_max > d->y_min ? (double)d->y_max - d->y_min : 1;
	*gx = clampd(((double)t->x - d->x_min) * (tw - 1.0) / sx, 0.0, tw - 1.0);
	*gy = clampd(((double)t->y - d->y_min) * (th - 1.0) / sy, 0.0, th - 1.0);
}

/* The pointer calls a contact makes are a touch's (app_pointer_from_touch()),
 * on its window and on the one that had the pointer before it: the leave
 * that window is sent as the finger takes the pointer away is the touch's
 * too. */
static void touch_mark(App *w, App *f, bool on)
{
	app_pointer_from_touch(w, on);
	if (f != w)
		app_pointer_from_touch(f, on);
}

static bool touch_any_live(const struct BackendHostState *hs)
{
	for (int i = 0; i < hs->input_count; i++) {
		const KmsInput *d = &hs->inputs[i];
		if (d->kind & KMS_TOUCH)
			for (int s = 0; s < d->slots; s++)
				if (d->touch[s].state == KMS_TOUCH_LIVE)
					return true;
	}
	return false;
}

/* A live contact's end, said to its window: UP where it `lifted` in a window
 * still on the desktop, CANCEL otherwise; and the pointer's press released
 * where it was the pointer, at every end, so that a caller that saw the press
 * never holds a button nothing releases. The caller sets the state that
 * follows. `us` is the report's stamp, 0 where the end has none. */
static void touch_end(KmsInput *d, int s, bool lifted, uint32_t ms,
					  uint64_t us)
{
	KmsTouch *t = &d->touch[s];
	App *w      = t->win;
	t->win      = NULL;
	if (!w)
		return;
	double ox;
	const FnlEventType type = lifted && desktop_origin(w, w, &ox)
								  ? FNL_EVENT_TOUCH_UP
								  : FNL_EVENT_TOUCH_CANCEL;
	if (us)
		loop_input_us(w, us);
	else
		app_input_age(w, -1.0);
	app_touch(w, type, d->touch_base + s, t->x_pt, t->y_pt,
			  touch_pressure(d, t));
	if (!t->pointer)
		return;
	t->pointer = false;
	App *f     = kms_focus(w);
	touch_mark(w, f, true);
	button_post(w, d, FNL_BUTTON_LEFT, false, ms);
	touch_mark(w, f, false);
}

/* A new contact in slot `s`. A palm is none of the caller's from its start,
 * and nor is one where no window is on the desktop. */
static void touch_begin(App *a, KmsInput *d, int s, double tw, double th,
						uint32_t ms, uint64_t us)
{
	struct BackendHostState *hs = app_backend_host(a);
	KmsTouch *t                 = &d->touch[s];
	t->said_id                  = t->id;
	t->state                    = KMS_TOUCH_DEAD;
	if (d->mt_tool && t->tool == MT_TOOL_PALM)
		return;
	double gx, gy, lx, ly;
	touch_at(d, t, tw, th, &gx, &gy);
	App *w = desktop_win(a, gx, gy, &lx, &ly);
	if (!w)
		return;
	const struct BackendState *q = w->backend_state;
	const int s120               = want_s120(w);
	t->x_pt = px_to_ptf(clampd(lx, 0.0, q->mode_w - 1.0), s120);
	t->y_pt = px_to_ptf(clampd(ly, 0.0, q->mode_h - 1.0), s120);
	/* The first contact down anywhere is the pointer, unless the pointer
	 * is captured, by this window or by the one that has it -- a captured
	 * pointer takes no press, as deco_press() says, and the way out of a
	 * capture is the keyboard's -- or another device's button holds it on a
	 * window (pointer_route_sized()), where the finger's press would land
	 * in that window and not its own. */
	const struct BackendState *has =
		hs->focus ? hs->focus->backend_state : NULL;
	const bool pointer = !touch_any_live(hs) && !w->pointer_captured &&
						 !q->captured && !(has && has->captured) &&
						 !(hs->focus && hs->focus->buttons_down);
	t->state = KMS_TOUCH_LIVE;
	t->win   = w;
	/* Before the pointer's press: whether the contact is the bar's is
	 * asked of the bar as it was before the press changed it, and only of
	 * the contact that is the pointer, which the mark says. */
	loop_input_us(w, us);
	const bool was = w->touch_driving;
	app_pointer_from_touch(w, pointer);
	app_touch(w, FNL_EVENT_TOUCH_DOWN, d->touch_base + s, t->x_pt, t->y_pt,
			  touch_pressure(d, t));
	app_pointer_from_touch(w, was);
	if (!pointer)
		return;
	t->pointer = true;
	App *f     = kms_focus(a);
	touch_mark(w, f, true);
	hs->gx = gx;
	hs->gy = gy;
	pointer_route_sized(a, tw, th);
	button_post(w, d, FNL_BUTTON_LEFT, true, ms);
	touch_mark(w, f, false);
}

/* A live contact moved, in the window it landed in -- the pointer's press
 * holds the pointer there too (pointer_route_sized()) -- or cancelled
 * where that window has left the desktop: closing, or its output gone. */
static void touch_move(App *a, KmsInput *d, int s, double tw, double th,
					   uint32_t ms, uint64_t us)
{
	KmsTouch *t = &d->touch[s];
	App *w      = t->win;
	double ox, gx, gy;
	if (!w || !desktop_origin(a, w, &ox)) {
		touch_end(d, s, false, ms, us);
		t->state = KMS_TOUCH_DEAD;
		return;
	}
	touch_at(d, t, tw, th, &gx, &gy);
	const struct BackendState *q = w->backend_state;
	const int s120               = want_s120(w);
	t->x_pt = px_to_ptf(clampd(gx - ox, 0.0, q->mode_w - 1.0), s120);
	t->y_pt = px_to_ptf(clampd(gy, 0.0, q->mode_h - 1.0), s120);
	loop_input_us(w, us);
	app_touch(w, FNL_EVENT_TOUCH_MOVE, d->touch_base + s, t->x_pt, t->y_pt,
			  touch_pressure(d, t));
	/* A capture the caller took since the press: the pointer is the
	 * caller's view then, which a finger turns by nothing. */
	if (!t->pointer || q->captured)
		return;
	struct BackendHostState *hs = app_backend_host(a);
	App *f                      = kms_focus(a);
	touch_mark(w, f, true);
	hs->gx = gx;
	hs->gy = gy;
	pointer_route_sized(a, tw, th);
	touch_mark(w, f, false);
}

/* A report's end on a touchscreen: the contacts that ended first -- lifted,
 * a new tracking id in the slot, or made a palm (MT_TOOL_PALM, which is
 * cancelled as libinput cancels it) -- so that a finger that lands as
 * another lifts in the same report is the first contact down; then the
 * moves and the new contacts, in slot order. */
static void touch_sync(App *a, KmsInput *d, uint32_t ms, uint64_t us)
{
	double tw, th;
	desktop_size(a, &tw, &th);
	for (int s = 0; s < d->slots; s++) {
		KmsTouch *t = &d->touch[s];
		if (t->state != KMS_TOUCH_NONE && t->id != t->said_id) {
			if (t->state == KMS_TOUCH_LIVE)
				touch_end(d, s, true, ms, us);
			t->state = KMS_TOUCH_NONE;
		} else if (t->state == KMS_TOUCH_LIVE && d->mt_tool &&
				   t->tool == MT_TOOL_PALM) {
			touch_end(d, s, false, ms, us);
			t->state = KMS_TOUCH_DEAD;
		}
	}
	for (int s = 0; s < d->slots; s++) {
		KmsTouch *t = &d->touch[s];
		if (t->state == KMS_TOUCH_NONE && t->id >= 0)
			touch_begin(a, d, s, tw, th, ms, us);
		else if (t->state == KMS_TOUCH_LIVE && t->moved)
			touch_move(a, d, s, tw, th, ms, us);
		t->moved = false;
	}
}

/* Every live contact of `d`, or of it in window `only`, cancelled: the
 * device gone, or the window. A contact still down stays dead until its
 * tracking id ends. */
static void touches_cancel(KmsInput *d, const App *only)
{
	const uint32_t ms = (uint32_t)(now_seconds() * 1000.0);
	for (int s = 0; s < d->slots; s++) {
		KmsTouch *t = &d->touch[s];
		if (t->state != KMS_TOUCH_LIVE || (only && t->win != only))
			continue;
		touch_end(d, s, false, ms, 0);
		t->state = KMS_TOUCH_DEAD;
	}
}

/* The slots as the kernel has them (EVIOCGMTSLOTS, which Linux's evdev and
 * FreeBSD's both answer), and the slot its reports now address; nothing is
 * kept unless every read succeeds. */
static bool touch_slots_read(KmsInput *d)
{
	static const unsigned CODES[] = { ABS_MT_TRACKING_ID, ABS_MT_POSITION_X,
									  ABS_MT_POSITION_Y, ABS_MT_PRESSURE,
									  ABS_MT_TOOL_TYPE };
	enum { NCODES = sizeof CODES / sizeof CODES[0] };
	int32_t got[NCODES][1 + KMS_TOUCH_SLOTS];
	memset(got, 0, sizeof got);
	for (int c = 0; c < NCODES; c++) {
		if ((CODES[c] == ABS_MT_PRESSURE && !d->pres.has) ||
			(CODES[c] == ABS_MT_TOOL_TYPE && !d->mt_tool))
			continue;
		got[c][0] = (int32_t)CODES[c];
		if (ioctl(d->fd, EVIOCGMTSLOTS(sizeof got[c]), got[c]) < 0)
			return false;
	}
	struct input_absinfo sl;
	if (ioctl(d->fd, EVIOCGABS(ABS_MT_SLOT), &sl) < 0)
		return false;
	d->slot = sl.value;
	for (int s = 0; s < d->slots; s++) {
		KmsTouch *t = &d->touch[s];
		t->id       = got[0][1 + s] < 0 ? -1 : got[0][1 + s];
		t->x        = got[1][1 + s];
		t->y        = got[2][1 + s];
		t->pressure = got[3][1 + s];
		t->tool     = got[4][1 + s];
	}
	return true;
}

/* A touchscreen just opened: whether it has protocol B's slots, and its
 * ranges -- the slots' in place of the single-touch pair's -- and the
 * contacts already down, which are no one's: the caller never saw them
 * land. `axes` is the device's EV_ABS set. */
static void touch_open(struct BackendHostState *hs, KmsInput *d,
					   const unsigned long *axes)
{
	/* The first id no other screen's contacts start at. */
	for (int base = 0;; base += KMS_TOUCH_SLOTS) {
		bool used = false;
		for (int i = 0; i < hs->input_count && !used; i++)
			used = (hs->inputs[i].kind & KMS_TOUCH) &&
				   hs->inputs[i].touch_base == base;
		if (!used) {
			d->touch_base = base;
			break;
		}
	}
	for (int s = 0; s < KMS_TOUCH_SLOTS; s++)
		d->touch[s].id = d->touch[s].said_id = -1;
	KmsAxis mx, my;
	axis_read(d->fd, axes, ABS_MT_POSITION_X, &mx);
	axis_read(d->fd, axes, ABS_MT_POSITION_Y, &my);
	/* Not axis_read(): an ABS_MT_SLOT of 0 to 0 is one slot, where an
	 * axis would have no extent. */
	struct input_absinfo sl;
	memset(&sl, 0, sizeof sl);
	const bool slotted = test_bit(axes, ABS_MT_SLOT) &&
						 ioctl(d->fd, EVIOCGABS(ABS_MT_SLOT), &sl) == 0 &&
						 sl.maximum >= 0;
	d->mt = slotted && test_bit(axes, ABS_MT_TRACKING_ID) && mx.has && my.has;
	if (!d->mt) {
		d->slots = 1;
		axis_read(d->fd, axes, ABS_PRESSURE, &d->pres);
		d->touch[0].x        = d->ax;
		d->touch[0].y        = d->ay;
		d->touch[0].pressure = d->pres.value;
		return;
	}
	d->slots =
		sl.maximum < KMS_TOUCH_SLOTS ? sl.maximum + 1 : KMS_TOUCH_SLOTS;
	d->slot    = sl.value;
	d->mt_tool = test_bit(axes, ABS_MT_TOOL_TYPE);
	d->x_min   = mx.min;
	d->x_max   = mx.max;
	d->x_res   = mx.res;
	d->y_min   = my.min;
	d->y_max   = my.max;
	d->y_res   = my.res;
	axis_read(d->fd, axes, ABS_MT_PRESSURE, &d->pres);
	if (!touch_slots_read(d))
		return;
	for (int s = 0; s < d->slots; s++)
		if (d->touch[s].id >= 0) {
			d->touch[s].state   = KMS_TOUCH_DEAD;
			d->touch[s].said_id = d->touch[s].id;
		}
}

/* One event of a touchscreen's report, into its slots; false where it is
 * none of the touch's -- a key, where the screen is a keyboard too. The
 * finger counts (BTN_TOOL_*) say nothing the slots do not. */
static bool touch_event(KmsInput *d, const struct input_event *e)
{
	if (e->type == EV_KEY) {
		if (e->code < BTN_DIGI || e->code > BTN_TOOL_QUADTAP)
			return false;
		if (e->code == BTN_TOUCH && !d->mt && e->value != 2) {
			d->touch[0].id    = e->value ? 0 : -1;
			d->touch[0].moved = true;
		}
		return true;
	}
	if (e->type != EV_ABS)
		return false;
	if (!d->mt) {
		KmsTouch *t = &d->touch[0];
		if (e->code == ABS_X)
			t->x = e->value;
		else if (e->code == ABS_Y)
			t->y = e->value;
		else if (e->code == ABS_PRESSURE)
			t->pressure = e->value;
		else
			return true;
		t->moved = true;
		return true;
	}
	if (e->code == ABS_MT_SLOT) {
		d->slot = e->value;
		return true;
	}
	if (d->slot < 0 || d->slot >= d->slots)
		return true;
	KmsTouch *t = &d->touch[d->slot];
	switch (e->code) {
	case ABS_MT_TRACKING_ID: t->id = e->value < 0 ? -1 : e->value; break;
	case ABS_MT_POSITION_X:
		t->x     = e->value;
		t->moved = true;
		break;
	case ABS_MT_POSITION_Y:
		t->y     = e->value;
		t->moved = true;
		break;
	case ABS_MT_PRESSURE:
		t->pressure = e->value;
		t->moved    = true;
		break;
	case ABS_MT_TOOL_TYPE: t->tool = e->value; break;
	default: break;
	}
	return true;
}

/* A report the kernel dropped, which can hold a contact's start or its
 * end. A screen with slots has them read afresh (touch_slots_read()), and
 * touch_sync() then ends, moves and begins what changed as at any report.
 * Where that read fails, every contact of the device is cancelled and the
 * slots are left as they were: what they hold is unknown, so a contact
 * still down stays dead until its tracking id ends, and one that began in
 * the drop is never seen -- lost, where a guess could press where no finger
 * is. A screen without slots reads its BTN_TOUCH and its axes. */
static void touch_resync(KmsInput *d)
{
	if (d->mt) {
		if (!touch_slots_read(d))
			touches_cancel(d, NULL);
	} else {
		KmsTouch *t = &d->touch[0];
		uint8_t bits[(KEY_CNT + 7) / 8];
		memset(bits, 0, sizeof bits);
		if (ioctl(d->fd, EVIOCGKEY(sizeof bits), bits) < 0) {
			touches_cancel(d, NULL);
			return;
		}
		struct input_absinfo i;
		if (ioctl(d->fd, EVIOCGABS(ABS_X), &i) == 0)
			t->x = i.value;
		if (ioctl(d->fd, EVIOCGABS(ABS_Y), &i) == 0)
			t->y = i.value;
		if (d->pres.has && ioctl(d->fd, EVIOCGABS(ABS_PRESSURE), &i) == 0)
			t->pressure = i.value;
		t->id = key_bit(bits, sizeof bits, BTN_TOUCH) ? 0 : -1;
	}
	for (int s = 0; s < d->slots; s++)
		d->touch[s].moved = true;
}

/* A pen's flags as its keys leave them. In range while one of the pen's
 * tools is -- not the puck's or the lens's, which are a mouse, nor a
 * finger's -- and the tip and the barrels only then. */
static uint32_t pen_flags(const KmsInput *d)
{
	const unsigned rubber = 1u << (BTN_TOOL_RUBBER - BTN_TOOL_PEN);
	const unsigned others = 1u << (BTN_TOOL_FINGER - BTN_TOOL_PEN) |
							1u << (BTN_TOOL_MOUSE - BTN_TOOL_PEN) |
							1u << (BTN_TOOL_LENS - BTN_TOOL_PEN);
	if (!(d->pen_tools & ~others))
		return 0;
	uint32_t f = FNL_PEN_IN_RANGE | d->pen_keys;
	if (d->pen_tools & rubber)
		f |= FNL_PEN_ERASER;
	return f;
}

/* A pen's key, into its flags; its press, where it is one, goes through
 * on_button() as a tablet's does. */
static void pen_key(KmsInput *d, unsigned code, int value)
{
	if (value == 2)
		return;
	if (code >= BTN_TOOL_PEN && code <= BTN_TOOL_LENS) {
		const uint8_t bit = (uint8_t)(1u << (code - BTN_TOOL_PEN));
		d->pen_tools      = value ? (uint8_t)(d->pen_tools | bit)
								  : (uint8_t)(d->pen_tools & ~bit);
	} else {
		const uint32_t bit = code == BTN_TOUCH     ? FNL_PEN_TIP
							 : code == BTN_STYLUS  ? FNL_PEN_BARREL_1
							 : code == BTN_STYLUS2 ? FNL_PEN_BARREL_2
												   : 0u;
		if (!bit)
			return;
		d->pen_keys = value ? d->pen_keys | bit : d->pen_keys & ~bit;
	}
	d->pen_new = true;
}

static void pen_abs(KmsInput *d, unsigned code, int value)
{
	KmsAxis *ax = code == ABS_PRESSURE ? &d->pres
				  : code == ABS_TILT_X ? &d->tilt_x
				  : code == ABS_TILT_Y ? &d->tilt_y
									   : NULL;
	if (!ax || !ax->has)
		return;
	ax->value  = value;
	d->pen_new = true;
}

/* A pen's keys and readings as the kernel has them: at its open, where it
 * may be in range already and say so no more, and after a dropped report. */
static void pen_read(KmsInput *d)
{
	uint8_t bits[(KEY_CNT + 7) / 8];
	memset(bits, 0, sizeof bits);
	if (ioctl(d->fd, EVIOCGKEY(sizeof bits), bits) == 0) {
		d->pen_tools = 0;
		for (unsigned c = BTN_TOOL_PEN; c <= BTN_TOOL_LENS; c++)
			if (key_bit(bits, sizeof bits, c))
				d->pen_tools |= (uint8_t)(1u << (c - BTN_TOOL_PEN));
		d->pen_keys = 0;
		if (key_bit(bits, sizeof bits, BTN_TOUCH))
			d->pen_keys |= FNL_PEN_TIP;
		if (key_bit(bits, sizeof bits, BTN_STYLUS))
			d->pen_keys |= FNL_PEN_BARREL_1;
		if (key_bit(bits, sizeof bits, BTN_STYLUS2))
			d->pen_keys |= FNL_PEN_BARREL_2;
	}
	static const unsigned CODES[] = { ABS_PRESSURE, ABS_TILT_X, ABS_TILT_Y };
	for (size_t i = 0; i < sizeof CODES / sizeof CODES[0]; i++) {
		struct input_absinfo v;
		if (ioctl(d->fd, EVIOCGABS(CODES[i]), &v) == 0)
			pen_abs(d, CODES[i], v.value);
	}
	d->pen_new = true;
}

static void pen_open(KmsInput *d, const unsigned long *axes)
{
	axis_read(d->fd, axes, ABS_PRESSURE, &d->pres);
	axis_read(d->fd, axes, ABS_TILT_X, &d->tilt_x);
	axis_read(d->fd, axes, ABS_TILT_Y, &d->tilt_y);
	pen_read(d);
	d->pen_new = false; /* nothing to say until its first report */
}

/* A report's end on a pen, after its motion and its presses: its readings,
 * where the report changed one or moved it, at the pointer the report put
 * in place -- once more as it leaves range, and not again until it comes
 * back. The pressure is the tip's, 0 off the surface, whatever the axis
 * reads short of the tip's threshold. */
static void pen_post(App *a, KmsInput *d, bool moved, uint64_t us)
{
	const uint32_t f = pen_flags(d);
	if (!d->pen_new && !moved)
		return;
	d->pen_new = false;
	if (!(f & FNL_PEN_IN_RANGE) && !(d->pen_said & FNL_PEN_IN_RANGE))
		return;
	d->pen_said = f;
	App *w      = kms_focus(a);
	/* The focus followed the pointer to another output's window: the one
	 * the pen was over hears it leave, as a window server's would. And one
	 * the pen was never over hears of no leave. */
	const bool over = d->pen_win == w;
	if (d->pen_win && !over) {
		app_input_age(d->pen_win, -1.0);
		app_pen(d->pen_win, d->pen_win->ptr_x, d->pen_win->ptr_y, 0.0f,
				0.0f, 0.0f, 0u);
	}
	d->pen_win = (f & FNL_PEN_IN_RANGE) ? w : NULL;
	if (!d->pen_win && !over)
		return;
	const float pressure =
		(f & FNL_PEN_TIP) ? axis_unit(&d->pres, d->pres.value, 1.0f) : 0.0f;
	if (us)
		loop_input_us(w, us);
	else
		app_input_age(w, -1.0);
	app_pen(w, w->ptr_x, w->ptr_y, pressure, pen_tilt(&d->tilt_x),
			pen_tilt(&d->tilt_y), f);
}

/* A pen gone while in range leaves it, said once. */
static void pen_gone(App *a, KmsInput *d)
{
	if (!(d->pen_said & FNL_PEN_IN_RANGE))
		return;
	d->pen_tools = 0;
	d->pen_keys  = 0;
	d->pen_new   = true;
	pen_post(a, d, false, 0);
}

static KmsInput *input_by_fd(struct BackendHostState *hs, int fd)
{
	for (int i = 0; i < hs->input_count; i++)
		if (hs->inputs[i].fd == fd)
			return &hs->inputs[i];
	return NULL;
}

static bool input_open_already(const struct BackendState *p, const char *node)
{
	for (int i = 0; i < p->host->input_count; i++)
		if (!strcmp(p->host->inputs[i].node, node))
			return true;
	return false;
}

/* One of a device's capability sets as sysfs gives it (`file` under
 * /sys/class/input/<node>/device/), into `bits`: EVIOCGBIT's set, printed as
 * hex words of the kernel's long, most significant first, the zero words
 * above the highest set bit left out. False where it cannot be read. */
static bool sysfs_bits(const char *node, const char *file, unsigned long *bits,
					   size_t longs)
{
	char path[128];
	snprintf(path, sizeof path, "/sys/class/input/%s/device/%s", node, file);
	FILE *f = fopen(path, "r");
	if (!f)
		return false;
	char line[512] = "";
	const bool got = fgets(line, sizeof line, f) != NULL;
	fclose(f);
	if (!got || !strchr(line, '\n'))
		return false; /* nothing, or longer than any set this asks for */
	memset(bits, 0, longs * sizeof *bits);
	const char *end = line + strlen(line);
	size_t word     = 0;
	for (;;) {
		while (end > line &&
			   (end[-1] == '\n' || end[-1] == ' ' || end[-1] == '\t'))
			end--;
		if (end == line)
			return word > 0;
		const char *start = end;
		while (start > line && start[-1] != ' ' && start[-1] != '\t')
			start--;
		char buf[24];
		const size_t n = (size_t)(end - start);
		if (n == 0 || n >= sizeof buf)
			return false;
		memcpy(buf, start, n);
		buf[n] = '\0';
		char *stop = NULL;
		const unsigned long v = strtoul(buf, &stop, 16);
		if (stop != buf + n)
			return false;
		if (word < longs)
			bits[word] = v;
		else if (v)
			return false; /* a bit past what the set can hold */
		word++;
		end = start;
	}
}

/* What device_kind() would make of the node, asked of the kernel's own
 * record of it before the device is opened; -1 where that cannot be read,
 * and the node is opened as before. Opening a node loads its driver and
 * closing it unloads it: 4 to 8 ms each for the sound card's jack nodes on
 * schenker, and for the rfkill and Video Bus nodes on elitebook, which
 * report keys and are no keyboard. The words are the kernel's long, which
 * a 32-bit program on a 64-bit kernel would read in two halves: that one
 * opens every node. DESIGN *KMS opened every node of /dev/input*. */
static int input_sysfs_kind(const char *node)
{
	if (sizeof(unsigned long) != 8)
		return -1;
	unsigned long ev[LONGS(EV_CNT)], key[LONGS(KEY_CNT)], rel[LONGS(REL_CNT)],
		axes[LONGS(ABS_CNT)], prop[LONGS(INPUT_PROP_CNT)];
	if (!sysfs_bits(node, "capabilities/ev", ev, LONGS(EV_CNT)) ||
		!sysfs_bits(node, "capabilities/key", key, LONGS(KEY_CNT)) ||
		!sysfs_bits(node, "capabilities/rel", rel, LONGS(REL_CNT)) ||
		!sysfs_bits(node, "capabilities/abs", axes, LONGS(ABS_CNT)) ||
		!sysfs_bits(node, "properties", prop, LONGS(INPUT_PROP_CNT)))
		return -1;
	return (int)kind_of(ev, key, rel, axes, prop);
}

static int64_t node_ctime_ns(const struct stat *st)
{
	return (int64_t)st->st_ctim.tv_sec * 1000000000 + st->st_ctim.tv_nsec;
}

/* Whether `node`, as `st` finds it, is in `list`: not_inputs (opened before
 * and found to be nothing this backend reads) or grab_said. */
static bool node_seen(const KmsNodeSeen *list, int count, const char *node,
					  const struct stat *st)
{
	const int64_t ct = node_ctime_ns(st);
	for (int i = 0; i < count; i++)
		if (!strcmp(list[i].node, node) &&
			list[i].rdev == (uint64_t)st->st_rdev && list[i].ctime_ns == ct)
			return true;
	return false;
}

/* And kept in it, the oldest let go where the list (KMS_MAX_INPUTS) is
 * full. */
static void node_keep(KmsNodeSeen *list, int *count, const char *node,
					  const struct stat *st)
{
	if (*count == KMS_MAX_INPUTS) {
		memmove(&list[0], &list[1],
				sizeof list[0] * (size_t)(KMS_MAX_INPUTS - 1));
		(*count)--;
	}
	KmsNodeSeen *s = &list[(*count)++];
	snprintf(s->node, sizeof s->node, "%s", node);
	s->rdev     = (uint64_t)st->st_rdev;
	s->ctime_ns = node_ctime_ns(st);
}

/* A node of /dev/input, read if it is something this backend reads. Quiet on
 * failure: most nodes are not, and a new one is often not yet ours to open
 * until udev has set its group, which inotify reports as a second event. */
static void input_add(App *a, const char *node)
{
	struct BackendState *p = a->backend_state;
	struct BackendHostState *hs = p->host;
	if (strncmp(node, "event", 5) != 0 || input_open_already(p, node) ||
		input_sysfs_kind(node) == 0)
		return;
	char path[64];
	snprintf(path, sizeof path, "/dev/input/%s", node);
	struct stat st;
	const bool stated = stat(path, &st) == 0;
	if (stated && node_seen(hs->not_inputs, hs->not_input_count, node, &st))
		return;
	int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0 && errno == EACCES)
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return;
	const unsigned kind = device_kind(fd);
	if (!kind && stated)
		node_keep(hs->not_inputs, &hs->not_input_count, node, &st);
	if (!kind || hs->input_count >= KMS_MAX_INPUTS) {
		if (kind)
			fnl_log(FNL_LOG_WARN,
					"KMS: more than %d input devices; %s is "
					"not read",
					KMS_MAX_INPUTS, node);
		close(fd);
		return;
	}
	if ((kind & KMS_KEYBOARD) && ioctl(fd, EVIOCGRAB, 1) < 0) {
		const int e = errno;
		if (!stated ||
			!node_seen(hs->grab_said, hs->grab_said_count, node, &st)) {
			fnl_log(FNL_LOG_WARN, "KMS: %s is held by another program (%s)",
					node, strerror(e));
			if (stated)
				node_keep(hs->grab_said, &hs->grab_said_count, node, &st);
		}
		close(fd);
		return;
	}
	/* The clock a press's time is on, for the double-click: one that steps
	 * with the wall clock could make one out of two presses a day apart.
	 * And the one fnl_input_latency_ms() counts from (loop_input_us()). */
	int clk = CLOCK_MONOTONIC;
	ioctl(fd, EVIOCSCLOCKID, &clk);

	KmsInput *d = &hs->inputs[hs->input_count];
	memset(d, 0, sizeof *d);
	d->fd   = fd;
	d->kind = kind;
	snprintf(d->node, sizeof d->node, "%s", node);
	if (kind & (KMS_PAD | KMS_TABLET | KMS_TOUCH)) {
		struct input_absinfo x, y;
		memset(&x, 0, sizeof x);
		memset(&y, 0, sizeof y);
		ioctl(fd, EVIOCGABS(ABS_X), &x);
		ioctl(fd, EVIOCGABS(ABS_Y), &y);
		d->x_min = x.minimum;
		d->x_max = x.maximum;
		d->x_res = x.resolution;
		d->y_min = y.minimum;
		d->y_max = y.maximum;
		d->y_res = y.resolution;
		d->ax    = x.value;
		d->ay    = y.value;
		d->rep_ax = d->ax;
		d->rep_ay = d->ay;
	}
	if (kind & (KMS_TOUCH | KMS_PEN)) {
		unsigned long axes[LONGS(ABS_CNT)];
		memset(axes, 0, sizeof axes);
		ioctl(fd, EVIOCGBIT(EV_ABS, sizeof axes), axes);
		if (kind & KMS_TOUCH)
			touch_open(hs, d, axes);
		if (kind & KMS_PEN)
			pen_open(d, axes);
	}
	if (!loop_add(&hs->loop, fd)) {
		close(fd);
		return;
	}
	hs->input_count++;

	if (kind & KMS_KEYBOARD) {
		/* Longs, not bytes: test_bit() reads them a word at a time, and
		 * the array holds LED_CNT bits whatever the word size. */
		unsigned long leds[LONGS(LED_CNT)];
		memset(leds, 0, sizeof leds);
		/* Only one with lights of its own says what the locks are, or is
		 * told: a security key or a barcode reader is a keyboard too, and
		 * answers EVIOCGLED with every light off whatever the console's. */
		unsigned long evb[LONGS(EV_CNT)];
		memset(evb, 0, sizeof evb);
		const bool lights = ioctl(fd, EVIOCGBIT(0, sizeof evb), evb) >= 0 &&
							test_bit(evb, EV_LED);
		d->lights = lights;
		/* The locks as the first keyboard shows them, which is whatever
		 * the console left them at. */
		if (lights && !hs->leds_known &&
			ioctl(fd, EVIOCGLED(sizeof leds), leds) >= 0) {
			hs->caps_on    = test_bit(leds, LED_CAPSL);
			hs->num_on     = test_bit(leds, LED_NUML);
			hs->leds_known = true;
			hs->console_caps = hs->caps_on;
			hs->console_num  = hs->num_on;
		} else if (lights && hs->leds_known) {
			/* One plugged in later shows the console's locks, which the
			 * kernel set at its connect, and not these. */
			leds_write_to(hs, fd);
		}
	}
	if (kind & (KMS_KEYBOARD | KMS_KEYS)) {
		/* The focused window's held set, where typing goes -- not whatever
		 * window the pump was handed (the SYN_DROPPED path below does the
		 * same). */
		keys_read(d);
		keys_seed(kms_focus(a), d);
	}
}

/* Close one of the host's devices, then the next not yet taken, until there
 * are none: one of the threads inputs_close_begin() starts, or the
 * caller's own share. */
static void *input_closer(void *arg)
{
	struct BackendHostState *hs = arg;
	for (;;) {
		const uint32_t i = fnl_atomic_add_u32(&hs->close_next, 1);
		if (i >= (uint32_t)hs->input_count)
			return NULL;
		close(hs->inputs[i].fd);
	}
}

/* Every device closed, by up to INPUT_CLOSERS threads begun here and the
 * caller's own, which lets the card go meanwhile and then ends it
 * (inputs_close_end()). The kernel's release path is a probe of the device
 * it lets go (a mouse's and a touchpad's are 4 to 8 ms each on schenker, a
 * grabbed keyboard's 13 to 15), so a dozen of them one after another was
 * most of a window's exit; side by side it is a few of them a thread, beside
 * the card's last close, which is the kernel's own restore of the console
 * and a vblank. The pump has gone by the time this runs -- it is the thread
 * closing them -- so no wait on them is left behind. A thread that will not
 * start leaves the rest to the caller's. */
#define INPUT_CLOSERS 3
typedef struct {
	FnlThread th[INPUT_CLOSERS];
	bool      started[INPUT_CLOSERS];
} InputClosers;

static void inputs_close_begin(struct BackendHostState *hs, InputClosers *c)
{
	fnl_atomic_store_u32(&hs->close_next, 0);
	for (int i = 0; i < INPUT_CLOSERS; i++)
		c->started[i] = i < hs->input_count &&
						fnl_thread_start(&c->th[i], input_closer, hs);
}

static void inputs_close_end(struct BackendHostState *hs, InputClosers *c)
{
	input_closer(hs); /* the caller's share, and all of it alone if none */
	for (int i = 0; i < INPUT_CLOSERS; i++)
		if (c->started[i])
			fnl_thread_join(c->th[i]);
	hs->input_count = 0;
}

/* The pointer's buttons as the kernel has them, at the end of a report it
 * dropped, which can take a release with it: a button nobody can release is
 * a caller's press that never ends. Read by EVIOCGKEY, the same read
 * keys_read() makes for the keys, against what this device was counted as
 * holding (KmsInput::buttons) -- not the window's, which another device's
 * presses are in too. The kernel's state is ahead of the batch read, so a
 * press met again later in it is already counted and goes no further.
 * BTN_TOUCH is a left press on every device but a pad and a touchscreen,
 * as on_button() takes it: a tablet's pen has it in BTN_LEFT's place, and
 * its barrels in the right's and the middle's. A touchscreen's contacts are
 * touch_resync()'s, which reads its slots. And a pad's finger and an
 * absolute device's axes are read afresh: the reports dropped moved them,
 * and one that moves a single axis next would pair it with the other's
 * place before the drop, or a pad's delta span the whole gap. */
static bool buttons_resync(App *a, KmsInput *d)
{
	uint8_t bits[sizeof app_backend_host(a)->down];
	memset(bits, 0, sizeof bits);
	if (ioctl(d->fd, EVIOCGKEY(sizeof bits), bits) < 0)
		return false;
	static const struct {
		uint16_t code;
		FnlButton b;
	} BTN[] = { { BTN_LEFT, FNL_BUTTON_LEFT },
				{ BTN_RIGHT, FNL_BUTTON_RIGHT },
				{ BTN_MIDDLE, FNL_BUTTON_MIDDLE } };
	/* The place first, routed, and the buttons after it, as touch_flush()
	 * orders a contact: pressed from the place before the drop, a touch
	 * would land in the window the last contact was over, and the press
	 * would then hold the pointer there (pointer_route_sized()). A pad's
	 * place moves nothing: the drop cleared have_last. A tablet's is routed
	 * only with a press to come: a pen out of reach reads at the wacom
	 * driver's 0,0 (KmsInput::tool_out), and a hover is the next report's
	 * to place. */
	if (d->kind & KMS_PAD)
		d->touching = key_bit(bits, sizeof bits, BTN_TOUCH);
	if (d->kind & (KMS_PAD | KMS_TABLET)) {
		struct input_absinfo x, y;
		if (ioctl(d->fd, EVIOCGABS(ABS_X), &x) == 0)
			d->ax = x.value;
		if (ioctl(d->fd, EVIOCGABS(ABS_Y), &y) == 0)
			d->ay = y.value;
		const bool pressed = key_bit(bits, sizeof bits, BTN_TOUCH) ||
							 key_bit(bits, sizeof bits, BTN_LEFT) ||
							 key_bit(bits, sizeof bits, BTN_RIGHT) ||
							 key_bit(bits, sizeof bits, BTN_MIDDLE) ||
							 ((d->kind & KMS_PEN) &&
							  (key_bit(bits, sizeof bits, BTN_STYLUS) ||
							   key_bit(bits, sizeof bits, BTN_STYLUS2)));
		if ((d->kind & KMS_PAD) || pressed) {
			d->ax_new = d->ay_new = true;
			report_motion(a, d);
		}
		d->rep_ax = d->ax;
		d->rep_ay = d->ay;
	}
	const uint32_t ms = (uint32_t)(now_seconds() * 1000.0);
	for (size_t i = 0; i < sizeof BTN / sizeof BTN[0]; i++) {
		bool down = key_bit(bits, sizeof bits, BTN[i].code);
		/* BTN_TOUCH is a pen's tip here; a touchscreen's is its contacts,
		 * which touch_resync() reads, and a pad's is no press. */
		if (BTN[i].b == FNL_BUTTON_LEFT && !(d->kind & (KMS_PAD | KMS_TOUCH)))
			down = down || key_bit(bits, sizeof bits, BTN_TOUCH);
		if (BTN[i].b == FNL_BUTTON_RIGHT && (d->kind & KMS_PEN))
			down = down || key_bit(bits, sizeof bits, BTN_STYLUS);
		if (BTN[i].b == FNL_BUTTON_MIDDLE && (d->kind & KMS_PEN))
			down = down || key_bit(bits, sizeof bits, BTN_STYLUS2);
		button_post(a, d, BTN[i].b, down, ms);
	}
	return true;
}

/* A device gone: what it held is let go, as its keys are. */
static void buttons_release_all(App *a, KmsInput *d)
{
	const uint32_t ms = (uint32_t)(now_seconds() * 1000.0);
	for (unsigned b = 0; b < 32u && (d->buttons >> b); b++)
		if ((d->buttons >> b) & 1u)
			button_post(a, d, (FnlButton)b, false, ms);
}

/* A device that has gone. Its keys go with it, and the held set is made
 * afresh from the keyboards left (keys_reseed()), so a key held on another
 * stays held. Its buttons are released, every one it holds: a device gone
 * sends no release, so one it still held -- the kernel's state read as it
 * goes says so as often as not -- would be held for good. */
static void input_remove(App *a, KmsInput *d)
{
	struct BackendState *p = a->backend_state;
	const bool keyboard = (d->kind & (KMS_KEYBOARD | KMS_KEYS)) != 0;
	/* Its contacts cancelled and its pen out of range before its buttons
	 * go, so that the pointer's release is the contact's own. */
	if (d->kind & KMS_TOUCH)
		touches_cancel(d, NULL);
	if (d->kind & KMS_PEN)
		pen_gone(a, d);
	buttons_release_all(a, d);
	/* Out of the set before the close: epoll drops a closed descriptor by
	 * itself, poll() would report it as invalid for ever. */
	loop_del(&p->host->loop, d->fd);
	close(d->fd);
	*d = p->host->inputs[--p->host->input_count];
	if (keyboard)
		keys_reseed(a);
}

static void inputs_scan(App *a)
{
	DIR *dir = opendir("/dev/input");
	if (!dir)
		return;
	for (struct dirent *e; (e = readdir(dir)) != NULL;)
		input_add(a, e->d_name);
	closedir(dir);
}

#if defined(__linux__)
static void inputs_hotplug(App *a)
{
	struct BackendState *p = a->backend_state;
	_Alignas(struct inotify_event) char buf[4096];
	for (;;) {
		const ssize_t n = read(p->host->inotify_fd, buf, sizeof buf);
		if (n <= 0)
			return;
		const ssize_t head = (ssize_t)sizeof(struct inotify_event);
		for (ssize_t off = 0; off + head <= n;) {
			const struct inotify_event *e =
				(const struct inotify_event *)(const void *)(buf + off);
			/* An overflow lost events that named no one: every node is
			 * looked at, each one already read taken once. */
			if (e->mask & IN_Q_OVERFLOW)
				inputs_scan(a);
			else if (e->len)
				input_add(a, e->name);
			off += (ssize_t)(sizeof *e + e->len);
		}
	}
}
#endif

/* One batch from a device; false when it has gone. Level-triggered, so what
 * is left is read on the next turn. */
static bool input_read(App *a, KmsInput *d)
{
	struct input_event ev[64];
	const ssize_t n = read(d->fd, ev, sizeof ev);
	if (n < 0)
		return errno == EAGAIN || errno == EINTR;
	if (n == 0)
		return false;

	for (size_t i = 0; i < (size_t)n / sizeof ev[0]; i++) {
		const struct input_event *e = &ev[i];
		const uint64_t us = (uint64_t)e->input_event_sec * 1000000u +
							(uint64_t)e->input_event_usec;
		const uint32_t ms = (uint32_t)(us / 1000u);
		/* For fnl_input_latency_ms(), whatever this event turns out to
		 * hand in: a report's motion goes at its SYN_REPORT, on that
		 * stamp. Only an event that hands something in takes one -- a
		 * report's REL_X, REL_Y and ABS parts are overwritten by the next --
		 * since each is a clock read. */
		/* The window the input is delivered to, which is the focused one
		 * and not necessarily the pump's (kms_focus()): the age is the
		 * focused window's, as every other backend stamps the window it
		 * hands the event to. A contact's events, which go to the window
		 * it landed in, are stamped there again (touch_sync()). */
		if (e->type == EV_SYN || e->type == EV_KEY ||
			(e->type == EV_REL &&
			 (e->code == REL_WHEEL || e->code == REL_HWHEEL)))
			loop_input_us(kms_focus(a), us);
		if (e->type == EV_SYN) {
			if (e->code == SYN_DROPPED) {
				d->dropped = true;
			} else if (e->code == SYN_REPORT && d->dropped) {
				/* The motion is lost, and the keys and the buttons are
				 * read afresh: a release among the dropped events is
				 * one the caller would never see. What is still queued,
				 * here and in the kernel, is older than that state and
				 * in it already: replayed after, a press would come
				 * twice and a contact lift and land again. Dropped
				 * first, as libevdev drops it; bounded, for a device
				 * that never stops. */
				struct input_event stale[64];
				for (int k = 0;
					 k < 64 && read(d->fd, stale, sizeof stale) > 0; k++)
					;
				d->dropped = false;
				d->dx = d->dy = 0.0;
				d->have_last  = false;
				d->touch_owed = false; /* read afresh below, with the rest */
				d->btn_owed   = 0;
				d->tool_out   = false; /* its report is among those lost */
				if (d->kind & (KMS_KEYBOARD | KMS_KEYS)) {
					keys_read(d);
					keys_reseed(a);
				}
				if (d->kind & (KMS_MOUSE | KMS_PAD | KMS_TABLET))
					(void)buttons_resync(a, d);
				if (d->kind & KMS_PEN) {
					pen_read(d);
					pen_post(a, d, true, us);
				}
				if (d->kind & KMS_TOUCH) {
					touch_resync(d);
					touch_sync(a, d, ms, us);
				}
				return true; /* the rest of the batch is as stale */
			} else if (e->code == SYN_REPORT && (d->kind & KMS_TOUCH)) {
				touch_sync(a, d, ms, us);
				/* A touchscreen that reports relative motion as well
				 * moves the pointer by it at the same report: it is
				 * gathered as a mouse's is (REL_X, REL_Y below). */
				if (d->dx != 0.0 || d->dy != 0.0) {
					pointer_by(a, d->dx, d->dy);
					d->dx = d->dy = 0.0;
				}
			} else if (e->code == SYN_REPORT) {
				if (d->tool_out) {
					/* And no last point: the tool comes back where it
					 * will, which is no move from where it left, nor a
					 * captured view's turn by the gap. */
					d->tool_out  = false;
					d->have_last = false;
					d->ax        = d->rep_ax;
					d->ay        = d->rep_ay;
					d->ax_new = d->ay_new = false;
				}
				const bool moved = d->ax_new || d->ay_new;
				report_motion(a, d);
				touch_flush(a, d);
				if (d->kind & KMS_PEN)
					pen_post(a, d, moved, us);
				d->rep_ax = d->ax;
				d->rep_ay = d->ay;
			}
			continue;
		}
		if (d->dropped)
			continue;
		if ((d->kind & KMS_TOUCH) && touch_event(d, e))
			continue;
		switch (e->type) {
		case EV_KEY:
			if (d->kind & KMS_PEN)
				pen_key(d, e->code, e->value);
			if (e->code >= BTN_MOUSE && e->code < BTN_JOYSTICK)
				on_button(a, d, e->code, e->value, ms);
			else if (e->code == BTN_TOUCH)
				on_button(a, d, e->code, e->value, ms);
			else if ((d->kind & KMS_PEN) &&
					 (e->code == BTN_STYLUS || e->code == BTN_STYLUS2))
				on_button(a, d, e->code, e->value, ms);
			else if ((d->kind & KMS_PAD) &&
					 (e->code == BTN_TOOL_FINGER ||
					  e->code == BTN_TOOL_DOUBLETAP ||
					  e->code == BTN_TOOL_TRIPLETAP ||
					  e->code == BTN_TOOL_QUADTAP ||
					  e->code == BTN_TOOL_QUINTTAP))
				/* The fingers on a pad counted again: its emulated
				 * position follows the oldest contact, and jumps to
				 * another finger when that one lifts with the touch still
				 * down. No motion from the last point, as at a touch. */
				d->have_last = false;
			else if ((d->kind & KMS_TABLET) && e->value == 0 &&
					 e->code >= BTN_TOOL_PEN && e->code <= BTN_TOOL_LENS)
				/* A tool out of reach: that report's axes are not its
				 * place (KmsInput::tool_out). */
				d->tool_out = true;
			else if ((d->kind & (KMS_KEYBOARD | KMS_KEYS)) &&
					 e->code < BTN_MISC)
				on_key(a, d, e->code, e->value);
			break;
		case EV_REL:
			if (e->code == REL_X)
				d->dx += e->value;
			else if (e->code == REL_Y)
				d->dy += e->value;
			else if (e->code == REL_WHEEL)
				on_wheel(a, d, 0.0, -e->value);
			else if (e->code == REL_HWHEEL)
				on_wheel(a, d, e->value, 0.0);
			break;
		case EV_ABS:
			if (e->code == ABS_X) {
				d->ax     = e->value;
				d->ax_new = true;
			} else if (e->code == ABS_Y) {
				d->ay     = e->value;
				d->ay_new = true;
			} else if (d->kind & KMS_PEN) {
				pen_abs(d, e->code, e->value);
			}
			break;
		default: break;
		}
	}
	return true;
}

/* ---- the copy path --------------------------------------------------------
 *
 * Where no Vulkan device drives the output (lavapipe has no display), the
 * frame is drawn on a headless surface and its pixels come here: into the
 * one of the dumb buffers not on screen -- two, and a third where a frame
 * is held for the vblank behind a flip still pending (scan_third()) -- and
 * onto the screen by a page flip.
 * The mode is set by the first frame, so the console stays up until there
 * is something to replace it with, and set again by the first frame after
 * the pump hands over another selection (kms_sel_to_show()). Render
 * thread, all of it. */

/* How long a flip may take before it is taken as lost: several periods of
 * the slowest mode there is. And how long one is waited out before the
 * node is lent to a driver (events_drain()): longer, since a flip taken as
 * lost there is read by the driver and not by the next frame. */
#define FLIP_WAIT_MS 100
#define FLIP_DRAIN_MS 500
/* How long a flip may stay pending before its completion is taken for
 * lost. Not FLIP_WAIT_MS: amdgpu programs one commit at a time, so another
 * output's mode set -- a DisplayPort link trained, a second or more on the
 * iiyama -- holds this output's flip, which still lands. A buffer such a
 * flip leaves on the screen is written into only once it is lost: before,
 * the frame is dropped, since writing it is a tear (scan_spare()). */
#define FLIP_LOST_MS 3000
/* How long a mode set's completion is waited for (scan_set_fit()): a
 * DisplayPort link trained again, hundreds of milliseconds, with room. */
#define KMS_SET_WAIT_MS 3000

/* The kernel's colourimetry enum (drm_connector.h) for BT.2020 RGB, which a
 * PQ frame is in: DRM_MODE_COLORIMETRY_BT2020_CYCC is 8, BT2020_RGB 9, and
 * DEFAULT 0. RGB it must be: the frame is RGB, and 8 would tell the sink to
 * read it as constant-luminance YCbCr. */
#define KMS_COLORIMETRY_BT2020_RGB 9
/* CTA-861's codes for the metadata infoframe: the EOTF and the descriptor
 * type. The kernel's drm_mode.h names the structures only. */
#define KMS_EOTF_SMPTE_ST2084 0x02
#define KMS_STATIC_METADATA_TYPE1 0x01

/* BT.2020's primaries and D65 in the infoframe's units of 0.00002: what a
 * frame scanned out in PQ is mastered in. */
static const uint16_t HDR_PRIMARIES[4][2] = {
	{ 35400, 14600 }, /* red:   0.708, 0.292  */
	{ 8500, 39850 },  /* green: 0.170, 0.797  */
	{ 6550, 2300 },   /* blue:  0.131, 0.046  */
	{ 15635, 16450 }, /* D65:   0.3127, 0.3290 */
};

/* What the pair is made of: XRGB2101010 where the colour the renderer
 * published is PQ -- which is also the format its readback arrives in -- and
 * XRGB8888 otherwise. */
static uint32_t scan_fourcc(App *a)
{
	FnlOutputColor c;
	return fnl_output_color(a, &c) && c.space == FNL_COLOR_PQ
			   ? DRM_FORMAT_XRGB2101010
			   : DRM_FORMAT_XRGB8888;
}

/* A buffer of the frame's size -- the mode's, or wider or taller where the
 * plane squeezes it into the mode (kms_sel_frame()) -- into slot `i` of
 * `s`, in `fourcc`. The 8-bit one goes by the legacy add, which every
 * driver takes; the 10-bit one needs the fourcc, so it goes by ADDFB2. Made
 * at least KMS_SCAN_SPARE longer than the frame, in whole rows below it that
 * the framebuffer leaves out: a device that imports the buffer to write its
 * frames there (kms_scan_direct()) may ask for more memory than the frame's
 * bytes -- V3D asks 256 past a buffer's end -- and one that imports a
 * mapping of it takes whole pages. */
static bool scan_make(struct BackendState *p, KmsScan *s, int w, int h,
					  int i, uint32_t fourcc)
{
	const uint32_t row = (uint32_t)w * 4u;
	struct drm_mode_create_dumb cd = {
		.width  = (uint32_t)w,
		.height = (uint32_t)h + (KMS_SCAN_SPARE + row - 1u) / row,
		.bpp    = 32,
	};
	if (drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd) < 0)
		return false;
	s->handle[i]                = cd.handle;
	s->pitch                    = cd.pitch;
	s->size                     = (size_t)cd.size;
	s->w                        = w;
	s->h                        = h;
	if (i == 0 && (s->gen = ++p->scan_gens) == 0)
		s->gen = ++p->scan_gens;
	struct drm_mode_map_dumb md = { .handle = cd.handle };
	if (drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_MAP_DUMB, &md) < 0)
		return false;
	void *map = mmap(NULL, s->size, PROT_READ | PROT_WRITE, MAP_SHARED,
					 p->host->card_fd, (off_t)md.offset);
	if (map == MAP_FAILED)
		return false;
	s->map[i] = map;
	memset(map, 0, s->size);
	s->fourcc = fourcc;
	if (fourcc == DRM_FORMAT_XRGB2101010) {
		struct drm_mode_fb_cmd2 fb = {
			.width        = cd.width,
			.height       = (uint32_t)h,
			.pixel_format = fourcc,
			.handles      = { cd.handle },
			.pitches      = { cd.pitch },
		};
		if (drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_ADDFB2, &fb) < 0)
			return false;
		s->fb[i] = fb.fb_id;
		return true;
	}
	struct drm_mode_fb_cmd fb = {
		.width  = cd.width,
		.height = (uint32_t)h,
		.pitch  = cd.pitch,
		.bpp    = 32,
		.depth  = 24,
		.handle = cd.handle,
	};
	if (drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_ADDFB, &fb) < 0)
		return false;
	s->fb[i] = fb.fb_id;
	return true;
}

/* Whether `fb` is one of the pair's framebuffers, and whether the pair has
 * any buffer at all. */
static bool scan_has_fb(const KmsScan *s, uint32_t fb)
{
	for (int i = 0; i < KMS_SCAN_BUFS; i++)
		if (fb && s->fb[i] == fb)
			return true;
	return false;
}

static bool scan_empty(const KmsScan *s)
{
	for (int i = 0; i < KMS_SCAN_BUFS; i++)
		if (s->fb[i] || s->map[i])
			return false;
	return true;
}

/* Only of a pair no plane shows. The kernel removes a framebuffer that is
 * shown by disabling its plane, and where the driver refuses a CRTC with
 * no primary plane -- amdgpu -- by disabling the CRTC, which there fails
 * too: a WARNING with a stack in the journal each time (DESIGN *KMS: no
 * window server*). So a pair goes once another is set in its place
 * (scan_retire()), or its CRTC is given back or turned off
 * (kms_window_close()). */
static void scan_free_buf(struct BackendState *p, KmsScan *s, int i)
{
	if (s->fb[i]) {
		uint32_t fb = s->fb[i];
		drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_RMFB, &fb);
	}
	if (s->map[i])
		munmap(s->map[i], s->size);
	if (s->handle[i]) {
		struct drm_mode_destroy_dumb dd = { .handle = s->handle[i] };
		drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
	}
	s->fb[i] = s->handle[i] = 0;
	s->map[i]               = NULL;
}

static void scan_free(struct BackendState *p, KmsScan *s)
{
	for (int i = 0; i < KMS_SCAN_BUFS; i++)
		scan_free_buf(p, s, i);
	memset(s, 0, sizeof *s);
}

/* The CRTC whose plane scans out one of `s`'s buffers, or 0. An inactive
 * CRTC counts: DPMS off leaves the framebuffer on the plane, and the
 * kernel removing it there disables the CRTC, which amdgpu refuses. */
static uint32_t scan_shown_on(const struct BackendState *p, const KmsScan *s)
{
	struct BackendHostState *hs = p->host;
	if (scan_empty(s))
		return 0;
	const uint32_t *crtcs = hs->crtc_ids;
	const uint32_t n      = hs->crtc_count;
	for (uint32_t i = 0; i < n; i++) {
		struct drm_mode_crtc c = { .crtc_id = crtcs[i] };
		if (drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_GETCRTC, &c) == 0 &&
			scan_has_fb(s, c.fb_id))
			return crtcs[i];
	}
	return 0;
}

/* The parked pairs no CRTC shows any longer, freed; with `off`, at close,
 * every one, its CRTC turned off first where one still shows it -- a CRTC
 * crtcs_restore() had nothing to set back, lit since the open. */
static void scan_parked_tidy(struct BackendState *p, bool off)
{
	for (int i = 0; i < KMS_PARKED; i++) {
		KmsScan *s = &p->scan_parked[i];
		if (scan_empty(s))
			continue;
		const uint32_t crtc = scan_shown_on(p, s);
		if (crtc && !off)
			continue;
		if (crtc) {
			bool darkened = false;
			if (p->host->atomic)
				darkened = kms_atomic_crtc_off(p->host->atomic, crtc,
											   KMS_COMMIT_WAIT);
			if (!darkened) {
				struct drm_mode_crtc dark = { .crtc_id = crtc };
				drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_SETCRTC, &dark);
			}
		}
		scan_free(p, s);
	}
}

/* A pair let go: freed where no CRTC shows it, and parked where one still
 * does -- the frame kms_scanout_take() left on an output that then went
 * dark, which a take-back on another output at another size would
 * otherwise retire and remove (scan_free() says what that costs). */
static void scan_release(struct BackendState *p, KmsScan *s)
{
	scan_parked_tidy(p, false);
	if (scan_shown_on(p, s)) {
		for (int i = 0; i < KMS_PARKED; i++) {
			KmsScan *slot = &p->scan_parked[i];
			if (scan_empty(slot)) {
				*slot = *s;
				memset(s, 0, sizeof *s);
				return;
			}
		}
		fnl_log(FNL_LOG_WARN,
				"KMS: %d outputs dark with a frame of ours "
				"each; one is removed while shown",
				KMS_PARKED);
	}
	scan_free(p, s);
}

/* Before a frame of `w` by `h` (kms_sel_frame()): the pair stays while the
 * frame keeps its size, and a frame of that size sets the mode again from
 * it. Another
 * size's pair is made afresh and this one kept as scan_old until the new
 * one is on the plane -- unless an older pair waits there already, which
 * means nothing was set since and this one was never shown, so it goes. */
static void scan_retire(struct BackendState *p, int w, int h, bool force)
{
	if (!p->scan.map[0] || (!force && p->scan.w == w && p->scan.h == h))
		return;
	if (p->scan_old.map[0]) {
		scan_release(p, &p->scan);
	} else {
		p->scan_old = p->scan;
		memset(&p->scan, 0, sizeof p->scan);
	}
	p->scan_front = -1;
	p->scan_prev  = -1;
}

/* A page-flip completion, given to the window whose flip it is: the event's
 * user_data was the token that flip was made with (scan_flip()), so a
 * wait reading another window's event clears the right pending flip and
 * counts the right frame, and one given up on -- its window has flipped
 * again since, under a new token -- is no one's. The list walked is the
 * host's, under the lock, and not Host::windows: this runs on whichever
 * window's render thread read the event, and the registry is the main
 * thread's alone -- a window closing there takes its state, and its App,
 * away under the walk. A token no window of the list holds is nobody's
 * now -- the window has closed, or has flipped again -- and is dropped. */
static void flip_complete(App *a, const struct drm_event_vblank *v)
{
	const double mono           = (double)v->tv_sec + (double)v->tv_usec * 1e-6;
	struct BackendHostState *hs = a->backend_state->host;
	fnl_mutex_lock(&hs->flip_lock);
	for (struct BackendState *q = hs->flip_windows; q; q = q->flip_next) {
		if (q->flip_token != v->user_data)
			continue;
		/* One commit setting two CRTCs carries one token to both
		 * (set_join()); the kernel names the CRTC beside it. */
		if (v->crtc_id && q->flip_crtc && v->crtc_id != q->flip_crtc)
			continue;
		/* Nobody's now -- or, where the kernel names no CRTC (before
		 * DRM_CAP_CRTC_IN_VBLANK_EVENT), the joint commit's other window,
		 * whose event this one took first: looked on for that one. */
		if (!q->flip_pending)
			continue;
		q->flip_pending = false;
		/* Every flip waits for the vblank, so its stamp is the vblank's,
		 * which the hold counts the next from (scan_next_vblank()). */
		q->flip_vblank = mono;
		if (!q->flip_quiet)
			app_frame_shown(q->flip_app, q->flip_index, mono, true);
		q->flip_quiet = false;
		if (q->flip_app != a && q->flip_wake[1] >= 0) {
			const char b = 1;
			/* Full is fine: a byte unread already wakes it. */
			(void)!write(q->flip_wake[1], &b, 1);
		}
		break;
	}
	fnl_mutex_unlock(&hs->flip_lock);
}

/* The pending flip is not waited for after all: given up on, and the
 * completion still to come for it carries a token the next flip replaces,
 * so flip_complete() drops it where it would otherwise be taken for the
 * next flip's. Under the lock, so a completion another window's thread
 * reads at this moment is one decision with this one. */
static void flip_give_up(App *a)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = p->host;
	fnl_mutex_lock(&hs->flip_lock);
	p->flip_pending = false;
	fnl_mutex_unlock(&hs->flip_lock);
}

/* Wait up to `ms` for the pending flip's completion event; whether it came.
 * The node's events are this thread's alone only while no driver holds a
 * copy of the descriptor: one open file is one event queue, and Mesa's
 * display WSI reads it on a thread of its own for as long as it is lent
 * one (surface_kms.c). Nothing here flips while it is, and events_drain()
 * keeps the two from reading each other's. Between this library's windows
 * the queue is shared too, so a poll and the read it licenses are one
 * thread's (BackendHostState::ev_lock): a completion one window's read
 * takes away is routed to the other by flip_complete(), where a read begun
 * after that drain would block for an event no one still owes, and the
 * routing wakes this wait through the window's own socket pair
 * (flip_wake): taken between the look at the flag and the poll, it left the
 * card nothing to wake this thread with. */
static bool flip_wait(App *a, int ms)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = p->host;
	/* One deadline for the whole wait: another window's completions wake the
	 * poll, and a timeout restarted at each would never run out while that
	 * window flips faster than `ms`. */
	const double deadline = now_seconds() + ms / 1000.0;
	/* Set when another thread took our completion between the poll's wake and
	 * the lock: it routes it a moment later (flip_complete()), and the next
	 * poll must not sleep through that for a completion that is gone. */
	bool raced = false;
	for (;;) {
		fnl_mutex_lock(&hs->flip_lock);
		const bool pending = p->flip_pending;
		fnl_mutex_unlock(&hs->flip_lock);
		if (!pending)
			return true;
		struct pollfd pf = { .fd = hs->card_fd, .events = POLLIN };
		struct pollfd pw[2] = {
			{ .fd = hs->card_fd, .events = POLLIN },
			{ .fd = p->flip_wake[0], .events = POLLIN },
		};
		const nfds_t nw = p->flip_wake[0] >= 0 ? 2 : 1;
		const double left = deadline - now_seconds();
		/* Waited for with no lock held: ev_lock across this poll made every
		 * window's flip wait out the slowest output's vblank, a completion
		 * already queued for a faster one included. Past the deadline, still
		 * one look that does not wait: a completion already queued is read,
		 * which is all a wait of 0 ms asks. */
		int wait_ms = left > 0.0 ? (int)(left * 1000.0) + 1 : 0;
		if (raced && wait_ms > 1)
			wait_ms = 1;
		raced = false;
		const int r = poll(pw, nw, wait_ms);
		if (r < 0 && errno == EINTR)
			continue;
		if (r > 0 && nw == 2 && (pw[1].revents & POLLIN)) {
			/* Routed by another thread: the flag at the top says. */
			char drain[16];
			while (read(p->flip_wake[0], drain, sizeof drain) > 0)
				;
			if (!(pw[0].revents & POLLIN))
				continue;
		}
		if (r == 0 && wait_ms > 0 && left > 0.0 &&
			(int)(left * 1000.0) + 1 > wait_ms)
			continue; /* the short wait of a race: look at the flag again */
		if (r == 0) {
			/* Timed out: another window's thread may have read this
			 * window's completion while we polled -- the flag is the
			 * answer, not the poll. */
			fnl_mutex_lock(&hs->flip_lock);
			const bool owed = p->flip_pending;
			fnl_mutex_unlock(&hs->flip_lock);
			return !owed;
		}
		if (r < 0)
			return false;
		/* The read is the one thing the lock is for, and it is asked again
		 * under it without waiting: a completion another thread's read took
		 * while this one was polling is gone, and a read begun now would
		 * block for it. */
		_Alignas(struct drm_event) char buf[1024];
		ssize_t n = 0;
		fnl_mutex_lock(&hs->ev_lock);
		fnl_mutex_lock(&hs->flip_lock);
		const bool still = p->flip_pending;
		fnl_mutex_unlock(&hs->flip_lock);
		if (!still) {
			fnl_mutex_unlock(&hs->ev_lock);
			return true;
		}
		pf.revents = 0;
		const int again = poll(&pf, 1, 0);
		if (again > 0)
			n = read(hs->card_fd, buf, sizeof buf);
		fnl_mutex_unlock(&hs->ev_lock);
		if (again == 0) {
			raced = true; /* taken by another; the flag decides at the top */
			continue;
		}
		if (again < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return false;
		for (ssize_t off = 0; off + (ssize_t)sizeof(struct drm_event) <= n;) {
			const struct drm_event *e =
				(const struct drm_event *)(const void *)(buf + off);
			if (e->type == DRM_EVENT_FLIP_COMPLETE &&
				e->length >= sizeof(struct drm_event_vblank)) {
				/* When it reached the screen, by the kernel's stamp on
				 * CLOCK_MONOTONIC -- the frame clock's -- and which frame
				 * it was (flip_complete()). A mode set's first frame has
				 * no flip and no stamp. */
				const struct drm_event_vblank *v =
					(const struct drm_event_vblank *)(const void *)e;
				flip_complete(a, v);
			}
			if (e->length == 0)
				break;
			off += (ssize_t)e->length;
		}
	}
}

/* Read off every event the node holds now, waiting for none -- which holds
 * only where no other reads it: the descriptor blocks, and a driver's
 * thread that takes the event between the poll and the read leaves this
 * one waiting for the next (kms_present_window_renew()). What the
 * queue holds is nobody's at two points. Before the descriptor is lent to
 * a driver, once the pending flip is waited out: a flip of ours still
 * queued is read by Mesa's wait thread as one of its own images and its
 * user_data -- a token of ours, where the driver's is an image's address --
 * dereferenced: a segfault inside the driver. And after a mode set, which the
 * kernel completes only once every flip before it has: the driver's last,
 * in flight when the display was released and it stopped reading, is taken
 * off the queue here (flip_complete() would know it by its token, not ours). */
static void events_drain(App *a)
{
	struct BackendHostState *hs = a->backend_state->host;
	const int fd                = hs->card_fd;
	for (;;) {
		struct pollfd pf = { .fd = fd, .events = POLLIN };
		fnl_mutex_lock(&hs->ev_lock);
		const int r = poll(&pf, 1, 0);
		if (r <= 0) {
			fnl_mutex_unlock(&hs->ev_lock);
			if (r < 0 && errno == EINTR)
				continue;
			return;
		}
		_Alignas(struct drm_event) char buf[1024];
		const ssize_t n = read(fd, buf, sizeof buf);
		fnl_mutex_unlock(&hs->ev_lock);
		if (n <= 0)
			return;
		/* A completion is still a window's, and is routed rather than
		 * dropped: another window's mode set would otherwise leave its
		 * pending flip waiting out its bound (flip_complete()). */
		for (ssize_t off = 0; off + (ssize_t)sizeof(struct drm_event) <= n;) {
			const struct drm_event *e =
				(const struct drm_event *)(const void *)(buf + off);
			if (e->type == DRM_EVENT_FLIP_COMPLETE &&
				e->length >= sizeof(struct drm_event_vblank))
				flip_complete(
					a, (const struct drm_event_vblank *)(const void *)e);
			if (e->length == 0)
				break;
			off += (ssize_t)e->length;
		}
	}
}

static void scan_refuse(struct BackendState *p, const char *what)
{
	if (!p->scan_said) {
		fnl_log(FNL_LOG_WARN, "KMS: %s (%s), so no frame reaches %s", what,
				strerror(errno), kms_name(p, p->scan_sel));
		p->scan_said = true;
	}
	p->scan_failed    = true;
	p->scan_failed_at = now_seconds();
}

/* How long before the vblank begins a held frame is flipped at the latest:
 * the nonblocking commit's work is a kernel worker's turn away, and a flip
 * that reaches the hardware once the vblank has begun waits a refresh.
 * Measured on i915 with its own GPU's frames and NVIDIA's: 0.25 ms missed
 * one vblank in ten on schenker, 0.5 none on schenker or aspire, and this is
 * half that again for a busier machine. */
#define KMS_HOLD_MARGIN_S 0.00075

/* A step of the loop longer than this is a pause, not a rate: the next
 * frame flips at once, and the smoothing takes no part of it. */
#define KMS_HOLD_PAUSE_S 0.1

/* A held frame behind a flip still pending whose vblank cannot be said, or
 * has come with its completion still to be read: looked at again this soon,
 * which is a fraction of the margin. */
#define KMS_HOLD_RETRY_S 0.00025

/* A stamp of the last vblank older than this is extrapolated no further:
 * the mode's period and the display's clock part by a little each refresh,
 * and the kernel is asked instead. */
#define KMS_VBLANK_STALE_S 0.25

/* The vblank's estimate (scan_next_vblank()): how far it creeps forward at
 * each stamp, far more than a display's clock and the CPU's part by in a
 * refresh and a fraction of the margin, and how many refreshes on a stamp
 * still carries it. */
#define KMS_VB_CREEP_S 0.00005
#define KMS_VB_FOLD_REFRESHES 60.0
/* And how much later than the figure carried to it a stamp may come and
 * still be folded: twice FreeBSD's rounding to the millisecond, which the
 * earliest-of is there for. One later still is a figure seeded on another
 * lattice -- the timing or the CRTC before a set -- that the earliest-of
 * would otherwise keep, a creep a stamp from the truth: 166 refreshes to
 * make up half of one at 60 Hz, each held frame flipped that early. */
#define KMS_VB_RESEED_S 0.002

/* How much of the longest step of late a figure keeps at each step. */
#define KMS_HOLD_PEAK_KEEP 0.97

/* `last` and the peak, a sample folded in. The peak is the longest step of
 * late, let go of a little at each: a step guessed short is a frame a
 * refresh old shown in place of the newest, where one guessed long costs a
 * fraction of a step. Under the cap the longer of the last and a mean of
 * eight showed the old frame at one refresh in four on schenker's Intel GPU,
 * and this at one in eight, before the cap's own period (scan_skip()); a
 * peak kept for half a second instead copied so many frames more that
 * aspire's NVIDIA GPU drew 576 a second where this draws 888. */
static void hold_fold(double f[2], double sample)
{
	f[0] = sample;
	if (sample > KMS_HOLD_PAUSE_S)
		return;
	const double kept = f[1] * KMS_HOLD_PEAK_KEEP;
	f[1]              = sample > kept ? sample : kept;
}

/* The figure a prediction takes: the peak, or a pause just taken. */
static double hold_expect(const double f[2])
{
	return f[0] > f[1] ? f[0] : f[1];
}

/* When the next vblank begins after `now` on the copy path's CRTC, on the
 * frame clock, or 0 where it cannot be said. The kernel's stamp is the end
 * of a vblank, when the frame after it begins to scan out, while a flip is
 * taken at a vblank's start: the blanking is taken off a refresh after the
 * stamp. The stamp is the last flip's completion, or the kernel's count
 * where that is stale. */
static double scan_next_vblank(App *a, double now)
{
	struct BackendState *p               = a->backend_state;
	const struct drm_mode_modeinfo *m    = kms_sel_timing(p, p->scan_sel);
	const unsigned int mhz               = kms_refresh_mhz(m);
	if (!mhz || !p->scan_crtc)
		return 0.0;
	fnl_mutex_lock(&p->host->flip_lock);
	double stamp = p->flip_vblank;
	fnl_mutex_unlock(&p->host->flip_lock);
	if (stamp <= 0.0 || now - stamp > KMS_VBLANK_STALE_S) {
		struct drm_crtc_get_sequence q = { .crtc_id = p->scan_crtc };
		if (drm_ioctl(p->host->card_fd, DRM_IOCTL_CRTC_GET_SEQUENCE, &q) < 0 ||
			!q.active || q.sequence_ns <= 0)
			return 0.0;
		stamp = (double)q.sequence_ns * 1e-9;
		if (now - stamp > KMS_VBLANK_STALE_S)
			return 0.0; /* a counter that has stopped, not a refresh */
	}
	const double period = 1000.0 / (double)mhz;
	/* The stamps the earliest of: FreeBSD's come rounded up to the
	 * millisecond (drm-kmod 6.12, fpbox), which puts the vblank as much
	 * later than it is and the flip made at its margin past it. Each is
	 * carried to the newest by whole refreshes and crept forward a little,
	 * so that the figure follows a display whose clock runs slower than the
	 * CPU's; a stamp more than a second on starts it afresh. */
	/* Folded too where there is no figure -- a set just made clears it --
	 * though the stamp is the one folded last: a legacy set can return
	 * before a vblank of its own, and a figure left at 0 is a vblank on a
	 * lattice begun at the clock's zero. */
	if (stamp != p->vb_seen || p->vb_est <= 0.0) {
		p->vb_seen     = stamp;
		const double q = p->vb_est > 0.0 ? (stamp - p->vb_est) / period : -1.0;
		if (q < -0.5 || q > KMS_VB_FOLD_REFRESHES) {
			p->vb_est = stamp;
		} else {
			const double carried = p->vb_est +
								   (double)(long)(q + 0.5) * period +
								   KMS_VB_CREEP_S;
			/* Under half a period, or a fast display's rounding to the
			 * nearest refresh would never let it fire. */
			const double reseed = KMS_VB_RESEED_S < 0.4 * period
									  ? KMS_VB_RESEED_S
									  : 0.4 * period;
			p->vb_est = stamp < carried || stamp - carried > reseed
							? stamp
							: carried;
		}
	}
	stamp = p->vb_est;
	const double blank =
		m->clock && m->vtotal > m->vdisplay
			? (double)(m->vtotal - m->vdisplay) * (double)m->htotal /
				  ((double)m->clock * 1000.0)
			: 0.0;
	double vb = stamp + period - blank;
	if (vb <= now) {
		vb += period * (double)(1 + (long)((now - vb) / period));
	} else if (vb - period > now) {
		/* And back: asked of a time past (scan_vblank_for()), the count read
		 * now may stamp a vblank after it, and the first after `now` is
		 * earlier than that one's next. */
		vb -= period * (double)(long)((vb - now) / period);
		if (vb <= now)
			vb += period;
	}
	return vb;
}

/* Whether the held frame is still the one to show: nothing has set the mode,
 * retired the pair or flipped since it was held. */
static bool hold_live(const struct BackendState *p)
{
	return p->scan_held >= 0 && p->scan_front >= 0 &&
		   p->scan_held != p->scan_front && !p->scan_set_owed &&
		   !p->scan_failed && p->held_gen == p->scan.gen &&
		   p->scan.fb[p->scan_held];
}

static void hold_drop(App *a)
{
	a->backend_state->scan_held = -1;
	a->present_due_at           = 0.0;
}

static int scan_flip(App *a, int back, uint64_t index);

/* The refresh of the mode the pair is shown at, in seconds; 0 where it
 * cannot be said. */
static double scan_period(const struct BackendState *p)
{
	const unsigned int mhz = kms_refresh_mhz(kms_sel_timing(p, p->scan_sel));
	return mhz ? 1000.0 / (double)mhz : 0.0;
}

/* The pending flip waited out before the buffers or the mode change under
 * it, as long as it may still land (FLIP_LOST_MS): a buffer kept across the
 * change is otherwise written while it is on the screen. */
static void flip_settle(App *a)
{
	if (!flip_wait(a, FLIP_LOST_MS))
		flip_give_up(a);
}

/* Whether a flip is still pending, completions read without waiting: one
 * unanswered as long as one may still land (FLIP_LOST_MS) is given up on,
 * or a completion that never comes would hold every later frame back for
 * the window's life. */
static bool flip_pending_now(App *a)
{
	if (flip_wait(a, 0))
		return false;
	struct BackendState *p = a->backend_state;
	fnl_mutex_lock(&p->host->flip_lock);
	const bool lost = p->flip_pending && now_seconds() - p->flip_at >=
											 (double)FLIP_LOST_MS / 1000.0;
	fnl_mutex_unlock(&p->host->flip_lock);
	if (!lost)
		return true;
	flip_give_up(a);
	return false;
}

/* The vblank a frame done at `now` is for: the next, or where a flip is
 * still pending the one after that flip's. That flip's is the first after
 * it was made, which may have come with its completion still to be read --
 * fpbox's, half a millisecond after the vblank -- and the next is then this
 * frame's. 0 where none can be said. */
static double scan_vblank_for(App *a, double now, bool pending)
{
	struct BackendState *p = a->backend_state;
	const double vb        = scan_next_vblank(a, now);
	if (!pending || vb <= 0.0)
		return vb;
	fnl_mutex_lock(&p->host->flip_lock);
	const double at = p->flip_at;
	fnl_mutex_unlock(&p->host->flip_lock);
	const double after = scan_next_vblank(a, at) + scan_period(p);
	return after > vb ? after : vb;
}

/* When a frame held for vblank `vb` behind a pending flip is due. */
static double hold_due(double vb, double now)
{
	return vb > 0.0 && vb - KMS_HOLD_MARGIN_S > now ? vb - KMS_HOLD_MARGIN_S
												  : now + KMS_HOLD_RETRY_S;
}

/* A buffer of the pair the next frame may be written into: not the one
 * last flipped to, nor the one it took the place of while that flip is
 * pending, nor the held one; -1 where every buffer made is one of those. */
static int scan_spare(const struct BackendState *p, bool pending)
{
	for (int i = 0; i < KMS_SCAN_BUFS; i++)
		if (p->scan.fb[i] && i != p->scan_front &&
			!(pending && i == p->scan_prev) && i != p->scan_held)
			return i;
	return -1;
}

/* The pair's third buffer, where the hold is in force (scan_hold()). With
 * two, a frame the next vblank cannot take -- the last flip still pending,
 * or the held frame flipped in its place -- had no buffer to go into and
 * was dropped, and the frame after it began a frame's time late: fpbox's
 * lavapipe, 10.7 ms a frame, then showed a new frame at 257 vblanks of 360.
 * In a third it is the next vblank's but one. One that cannot be made
 * leaves the two, and is not asked for again for the pair. */
static void scan_third(struct BackendState *p)
{
	if (p->scan.fb[2] || p->scan_third_refused == p->scan.gen)
		return;
	if (!scan_make(p, &p->scan, p->scan.w, p->scan.h, 2, p->scan.fourcc)) {
		scan_free_buf(p, &p->scan, 2);
		p->scan_third_refused = p->scan.gen;
	}
}

/* Frame `back`, done, kept in its buffer rather than flipped. Without vsync
 * the flip still waits for the vblank -- an asynchronous one tears -- so a
 * frame flipped as soon as it is done is shown at the next vblank, and every
 * frame done meanwhile finds that flip pending: the one shown was the first
 * done after a vblank, a whole refresh old by the next. Held while the loop, at
 * the pace its last steps took, comes back for the next buffer before the
 * vblank's margin, and while a flip is still pending, which makes it the
 * vblank's after (`pending`): a later frame done in time takes its place,
 * and where the next is not this one is flipped then (scan_hold_slot()). A
 * loop that does not come back in time -- at rest, waiting on the cap or on
 * a frame -- shows it at the margin (kms_present_due()). Nothing waits: the
 * loop draws on at the rate it would have. DESIGN *Vsync off holds the
 * newest frame*. */
static bool scan_hold(App *a, int back, bool pending)
{
	struct BackendState *p = a->backend_state;
	if (fnl_atomic_load_bool(&a->vsync))
		return false;
	const double now  = now_seconds();
	const double lead = hold_expect(p->hold_lead);
	const double vb   = scan_vblank_for(a, now, pending);
	double due;
	if (pending)
		due = hold_due(vb, now);
	else if (vb > 0.0 && lead > 0.0 && now + lead + KMS_HOLD_MARGIN_S < vb)
		due = vb - KMS_HOLD_MARGIN_S;
	else
		return false;
	p->scan_held      = back;
	p->held_gen       = p->scan.gen;
	p->held_index     = a->presents;
	a->present_due_at = due;
	return true;
}

/* Whether the frame about to be drawn for vblank `vb` goes without its copy
 * into the scanout buffer: dropped, as one that finds no buffer is. Where
 * the next frame, at the pace a frame drawn so takes, still has the time for
 * its copy before the vblank's margin, this one would be written over unseen,
 * and the copy is most of a frame's cost: 3 ms of schenker's 4.5 on its Intel
 * GPU, a bus crossed on NVIDIA's. A guess wrong is that vblank shown no new
 * frame, unless a frame is held for it.
 *
 * Where none is, no flip is pending and `vb` is the next (`alone`), this
 * frame is what a guess wrong falls back on: copied where a frame after its
 * copy still has the time to take its place -- dropping it there showed no
 * new frame at 8 vblanks in 480 on schenker's Intel GPU and 12 on NVIDIA's
 * -- and dropped only where it would be the vblank's frame itself: copied,
 * it is one begun as much as two frames' time before its vblank, the Pi 4's
 * V3D, 12 ms a frame at 60 Hz, showing frames begun 20 ms before it so.
 *
 * A frame for the vblank after the next, or behind a flip still pending, has
 * every frame until its vblank to fall back on, and the first after the
 * flip's completion is the one copied for it. Copied into a buffer a third
 * makes free, it came straight after the copy that flip showed, and two
 * copies in a row put the loop more than a period behind the cap, which
 * restarts its schedule (frame_cap_wait()): schenker's Intel GPU drew 286
 * frames a second where its cap was 360, and 358 with two buffers. */
static bool scan_skip(App *a, double now, double vb, bool alone)
{
	struct BackendState *p = a->backend_state;
	const double work      = hold_expect(p->hold_work);
	double step            = work + hold_expect(p->hold_lead);
	/* A step without the copy is no longer than one with it: a peak taken
	 * from a pause, which no step without the copy comes after to let go of
	 * while the skip is refused for it, is cut to that. */
	double next = hold_expect(p->hold_skip);
	if (next <= 0.0 || next > step)
		next = step;
	/* Under the cap a step is the cap's period once the loop has caught
	 * up, and shorter while it catches up: the shorter is the one measured
	 * most, and the longer the one that comes when it matters. */
	const uint64_t cap = fnl_atomic_load_u64(&a->fps_cap_mhz);
	if (cap) {
		const double period = 1000.0 / (double)cap;
		next                = next > period ? next : period;
		step                = step > period ? step : period;
	}
	if (next <= 0.0 || work <= 0.0 ||
		now + next + work + KMS_HOLD_MARGIN_S >= vb)
		return false;
	if (alone && now + step + work + KMS_HOLD_MARGIN_S < vb)
		return false;
	p->hold_skipped = now;
	return true;
}

/* [render] A frame not shown owes another turn before the window rests, or
 * the one before it stays on the screen: the next turn, or, where the pair
 * or the mode was refused, the one that tries it again. */
static void scan_owe(App *a)
{
	if (a->backend_state->scan_failed)
		fnl_invalidate_in(a, (int)(KMS_SCAN_RETRY_S * 1000.0) + 1);
	else
		a->present_retry = true;
}

/* A frame whose flip found the CRTC busy (scan_flip()'s 0) -- a commit of
 * ours pending to its vblank, as the copy path's nonblocking cursor commits
 * are -- held again for the vblank after it: still the newest, and not
 * dropped for the frame before it to stay on. Without vsync alone, where
 * the hold is: with it scan_flip() has waited the refresh out already, and
 * the frame goes as one dropped. */
static void hold_again(App *a, int slot, uint64_t index)
{
	struct BackendState *p = a->backend_state;
	if (fnl_atomic_load_bool(&a->vsync))
		return;
	const double now  = now_seconds();
	const double vb   = scan_next_vblank(a, now);
	p->scan_held      = slot;
	p->held_gen       = p->scan.gen;
	p->held_index     = index;
	a->present_due_at = vb > 0.0 ? vb + KMS_HOLD_MARGIN_S
								 : now + KMS_SCAN_SKIP_S;
}

/* Where the hold is in force, the buffer the frame about to be drawn goes
 * into, or -1 where it goes without its copy. It is the next vblank's where
 * no flip is pending, and the one after's where one is. A held frame that
 * vblank would go without, this one not done in time, is flipped now, and
 * this one is the vblank's after; this one goes without its copy where a
 * later frame has the time to take its place at the vblank it can be done
 * by (scan_skip()); and otherwise
 * a held frame stays in its buffer and this one goes into another, to
 * fall back on where this one is late -- written over where there is no
 * other and this one makes the vblank, and kept where not, this one
 * dropped. */
static int scan_hold_slot(App *a, double now, bool pending)
{
	struct BackendState *p = a->backend_state;
	scan_third(p);
	const double work = hold_expect(p->hold_work);
	double vb         = scan_next_vblank(a, now);
	if (p->scan_held >= 0 && !pending && vb > 0.0 &&
		now + work + KMS_HOLD_MARGIN_S >= vb) {
		const int held = p->scan_held;
		const uint64_t index = p->held_index;
		hold_drop(a);
		if (scan_flip(a, held, index) == 0)
			hold_again(a, held, index);
		pending = p->scan_front == held;
	}
	if (pending)
		vb = scan_vblank_for(a, now, true);
	const double mine = vb > 0.0 && now + work + KMS_HOLD_MARGIN_S >= vb
							? vb + scan_period(p)
							: vb;
	const bool alone = mine == vb && p->scan_held < 0 && !pending;
	if (!a->present_final && mine > 0.0 && scan_skip(a, now, mine, alone))
		return -1;
	const int spare = scan_spare(p, pending);
	if (spare >= 0)
		return spare;
	if (p->scan_held >= 0 && vb > 0.0 &&
		now + work + KMS_HOLD_MARGIN_S < vb) {
		const int held = p->scan_held;
		hold_drop(a);
		return held;
	}
	return -1;
}

/* [render] The held frame's margin has come and no frame came to take its
 * place: flipped, unless the flip before it is still pending -- made late,
 * its vblank still to come -- when it is the vblank's after that. With vsync
 * switched on since it was held too: it is still that vblank's frame, and
 * the first frame drawn under vsync lets a hold still standing go
 * (kms_scan_begin()), so none is flipped after a newer one. */
static void kms_present_due(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!hold_live(p)) {
		/* Held for a pair since refused: dropped, and owed the turn that
		 * tries again, or a window at rest keeps the frame before it. */
		const bool lost = p->scan_held >= 0 && p->scan_failed;
		hold_drop(a);
		if (lost)
			scan_owe(a);
		return;
	}
	if (flip_pending_now(a)) {
		const double now  = now_seconds();
		const double vb   = scan_vblank_for(a, now, true);
		a->present_due_at = hold_due(vb, now);
		return;
	}
	const int slot = p->scan_held;
	hold_drop(a);
	const int shown = scan_flip(a, slot, p->held_index);
	if (shown == 0)
		hold_again(a, slot, p->held_index);
	if (shown <= 0 && a->present_due_at <= 0.0)
		scan_owe(a);
	if (shown == 0)
		return;
	p->hold_shown = 0.0;
}

/* The frame clock in milliseconds, wrapping, for a time two threads compare
 * by difference alone (BackendState::set_coming_ms). */
static uint32_t set_clock_ms(void)
{
	return (uint32_t)(uint64_t)(now_seconds() * 1000.0);
}

/* Under vsync, a flip this frame waits out, as a FIFO present would. Without
 * it nothing waits and nothing tears, as MAILBOX on a window server: the
 * flip is still the vblank's, and frames are held rather than flipped as
 * they come, so that the vblank shows the newest (scan_hold()). An
 * asynchronous flip, which amdgpu takes, tore with vsync off where every
 * window server's MAILBOX does not. DESIGN *Vsync off holds the newest
 * frame*.
 *
 * In two halves: kms_scan_begin() is the buffer the frame goes into, the
 * selection adopted, the pair made and the last flip waited out;
 * kms_scan_show() puts it on the screen. */
static int scan_begin_once(App *a)
{
	struct BackendState *p = a->backend_state;
	if (p->scan_failed) {
		/* A refusal -- the pair's, or a flip that found the CRTC busy --
		 * is not the window's for good. A mode asked for anew is tried,
		 * and so is one refused a while back: a link not yet trained or a
		 * CRTC busy a moment ago comes right, where latching the refusal
		 * leaves a black window no titlebar can be reached from. The
		 * reset that comes with another selection or a returned output
		 * tries it at once. */
		const int show        = kms_sel_to_show(p);
		const uint32_t resets = fnl_atomic_load_u32(&p->scan_resets);
		const bool anew       = show != p->scan_sel ||
						  resets != p->scan_resets_seen ||
						  now_seconds() - p->scan_failed_at >= KMS_SCAN_RETRY_S;
		if (!anew) {
			fnl_sleep_seconds(KMS_SCAN_SKIP_S);
			return -1;
		}
		p->scan_failed = false;
		/* A flip refused on a CRTC that has since been unbound would be
		 * refused again: the retry sets the mode. */
		p->scan_set_owed = true;
	}
	/* The pair is of the colour the renderer last published: a device that
	 * came back onto or off HDR leaves the other format's pair, retired as
	 * another size's is. The same frame then sets the mode again. */
	const uint32_t fourcc = scan_fourcc(a);
	if (p->scan.map[0] && p->scan.fourcc != fourcc) {
		flip_settle(a);
		scan_retire(p, 0, 0, true);
		p->scan_set_owed = true;
	}
	/* Another mode, or another output, or the mode shown otherwise
	 * (kms_set_fit(), a squeeze refused): the last flip waited in, an
	 * output left goes back to the console or dark, the buffers kept or
	 * retired by the new frame's size (scan_retire()), and the first frame
	 * sets the mode. */
	const int show        = kms_sel_to_show(p);
	const uint32_t resets = fnl_atomic_load_u32(&p->scan_resets);
	if (show != p->scan_sel || resets != p->scan_resets_seen) {
		p->scan_resets_seen = resets;
		flip_settle(a);
		const int was   = p->scan_sel;
		p->scan_sel     = show;
		if (was >= 0 && KMS_SEL_OUT(was) != KMS_SEL_OUT(show))
			kms_output_off(a, KMS_SEL_OUT(was), show, true);
		/* The display path's frame still on an output this move leaves
		 * (set_quiet): no pair of ours, so not given up above, and the
		 * driver's swapchain goes once the set below is made, which would
		 * take the output dark with it. */
		if (p->set_quiet && p->disp_out >= 0 &&
			p->disp_out != KMS_SEL_OUT(show))
			kms_output_off(a, p->disp_out, show, false);
		p->scan_set_owed = true;
	}
	/* Said before the frame is drawn, which is the time another window's
	 * set has to wait for this one and share its commit (set_join()). */
	if (p->scan_set_owed) {
		fnl_atomic_store_u32(&p->set_coming_ms, set_clock_ms());
		fnl_atomic_store_bool(&p->set_coming, true);
	}
	/* The pair at the frame's size: asked every frame, since a pair the
	 * driver's mode was taken back with is the mode's (scan_take_at()). */
	int fw, fh;
	kms_sel_frame(p, p->scan_sel, &fw, &fh);
	scan_retire(p, fw, fh, false);
	if (!p->scan.map[0]) {
		p->scan_front = -1;
		p->scan_prev  = -1;
		if (!scan_make(p, &p->scan, fw, fh, 0, fourcc) ||
			!scan_make(p, &p->scan, fw, fh, 1, fourcc)) {
			scan_free(p, &p->scan);
			/* A mode switched to whose buffers cannot be had is one that
			 * will not show; the last that did comes back next frame. */
			if ((int)fnl_atomic_load_u32(&p->sel_good) != p->scan_sel) {
				kms_sel_refused(a, p->scan_sel, false);
				return -1;
			}
			scan_refuse(p, "no scanout buffer");
			return -1;
		}
	}
	/* The loop's step from the last show to here, whether this frame is
	 * dropped or not: after a flip, every frame until the vblank is. */
	{
		const double t = now_seconds();
		if (p->hold_shown > 0.0)
			hold_fold(p->hold_lead, t - p->hold_shown);
		if (p->hold_skipped > 0.0)
			hold_fold(p->hold_skip, t - p->hold_skipped);
		p->hold_shown = p->hold_skipped = 0.0;
	}
	if (fnl_atomic_load_bool(&a->vsync)) {
		/* A flip late but not lost still shows the buffer before it, the
		 * one the spare would be: this frame is dropped instead. */
		if (!flip_wait(a, FLIP_WAIT_MS) && flip_pending_now(a))
			return -1;
		hold_drop(a);
		p->hold_begun = now_seconds();
		return scan_spare(p, false);
	}
	/* Without vsync nothing waits: the hold chooses (scan_hold_slot()). */
	const bool pending = flip_pending_now(a);
	if (p->scan_held >= 0 && !hold_live(p))
		hold_drop(a);
	/* But not for a frame whose show is a mode set: the vblanks the hold
	 * reckons with are the old timing's, on the CRTC the set may leave, and
	 * a frame it drops is the set made a refresh later, another window's
	 * set_join() waiting on it meanwhile (set_coming). Nor is its step one
	 * the next frame's should be measured by. The third buffer as the hold
	 * makes it, for a set that finds a flip still pending. */
	if (p->scan_set_owed || p->scan_front < 0) {
		hold_drop(a);
		p->hold_begun = 0.0;
		scan_third(p);
		return scan_spare(p, pending);
	}
	const double now = now_seconds();
	const int slot   = scan_hold_slot(a, now, pending);
	if (slot < 0) {
		/* A frame drawn without its copy: the step scan_skip() guesses. */
		/* With just two buffers the final copy may need the pending
		 * flip to free one. Do not spin on a lost completion. */
		if (a->present_final && flip_pending_now(a))
			(void)flip_wait(a, FLIP_WAIT_MS);
		p->hold_skipped = now;
		return -1;
	}
	p->hold_begun = now;
	return slot;
}

static void set_joins_wake(struct BackendHostState *hs)
	FNL_REQUIRES(hs->crtc_lock);

/* Whether another window's display is held by a driver lent the card's
 * descriptor (BackendHostState::display_lent): the event queue is then the
 * driver's too, and a flip or mode set of this window's would hand its
 * completion to the driver's thread, which takes the token for an image's
 * address (events_drain()), and could take the driver's own. The frame is
 * skipped instead, a KMS_SCAN_SKIP_S apart: that window lets the display go
 * at the remake a second window's open asks of it (force_copy), or its
 * close clears the owner, so the wait ends with its next frame. A lease is
 * a queue of its own and holds no one up. */
static bool display_lent_elsewhere(App *a)
{
	struct BackendHostState *hs = a->backend_state->host;
	if (!fnl_atomic_load_bool(&hs->display_lent))
		return false;
	const App *own = fnl_atomic_load_ptr(&hs->display_owner);
	if (!own || own == a)
		return false;
	fnl_sleep_seconds(KMS_SCAN_SKIP_S);
	return true;
}

/* No buffer this time is no set either: set_coming, said before the frame
 * was drawn, would keep every other window's set waiting its gather out
 * (set_join()) for one that may not come -- this window's output away, or
 * its pair not to be had. The next frame says it again where a set is still
 * owed. The flag goes without the lock, which another window's set holds
 * through its completion wait, as long as 3 s: taken only where a set is
 * gathering, whose wait lets it go. No wake is lost: a gatherer says so
 * (set_joining) before it looks at the flags, and this clears its flag
 * before it looks at set_joining, so one of the two sees the other. */
static int kms_scan_begin(App *a)
{
	struct BackendState *p = a->backend_state;
	const int back = display_lent_elsewhere(a) ? -1 : scan_begin_once(a);
	if (back < 0)
		scan_owe(a);
	if (back < 0 && fnl_atomic_load_bool(&p->set_coming)) {
		struct BackendHostState *hs = p->host;
		fnl_atomic_store_bool(&p->set_coming, false);
		if (fnl_atomic_load_u32(&hs->set_joining)) {
			fnl_mutex_lock(&hs->crtc_lock);
			set_joins_wake(hs);
			fnl_mutex_unlock(&hs->crtc_lock);
		}
	}
	return back;
}

/* The statement's owed properties written alone, each its own commit: the
 * legacy set, which carries none, and a connector the next set is not for.
 */
static void hdr_flush(struct BackendState *p)
{
	for (int i = 0; i < p->hdr_n; i++) {
		struct drm_mode_obj_set_property prop = {
			.obj_id   = p->hdr_conn,
			.obj_type = DRM_MODE_OBJECT_CONNECTOR,
			.prop_id  = p->hdr_props[i],
			.value    = p->hdr_vals[i],
		};
		if (drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_OBJ_SETPROPERTY,
					  &prop) < 0)
			fnl_log(FNL_LOG_DEBUG, "KMS: a colour statement's property "
					"was refused (%s)", strerror(errno));
	}
	p->hdr_n = 0;
}

/* One of the statement's properties of `connector`: owed to the set that
 * follows where `set_conn` is that connector and the card has atomic, and
 * written now otherwise. */
static void hdr_prop(struct BackendState *p, uint32_t connector,
					 uint32_t set_conn, uint32_t id, uint64_t value)
{
	if (!id || !connector)
		return;
	if (p->hdr_n && p->hdr_conn != connector)
		hdr_flush(p);
	p->hdr_conn = connector;
	int i = 0;
	while (i < p->hdr_n && p->hdr_props[i] != id)
		i++;
	if (i == KMS_SET_CONN_PROPS)
		return; /* three ids at most, one a property */
	p->hdr_props[i] = id;
	p->hdr_vals[i]  = value;
	if (i == p->hdr_n)
		p->hdr_n++;
	if (!p->host->atomic || connector != set_conn)
		hdr_flush(p);
}

/* The output told what is being shown in it: 10 bits a channel on the link,
 * BT.2020 RGB, and the static metadata a PQ frame carries. Set with the
 * mode that first shows a 10-bit pair -- in its commit where `set_conn`
 * is the connector the set is for (hdr_prop()) -- and `hdr_blob` is ours to
 * destroy.
 *
 * The peak in the metadata is the panel's own where its EDID names one, so
 * a compositor or a TV need not assume the 1000-nit master the renderer's
 * PQ encode is written against. */
static void scan_hdr_apply(App *a, int sel, uint32_t set_conn)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = p->host;
	const int fd                = hs->card_fd;
	const KmsOutput *o          = kms_out(p, sel);
	const uint32_t connector    = o->connector_id;
	hdr_prop(p, connector, set_conn, o->prop[KMS_PROP_MAX_BPC], 10);
	hdr_prop(p, connector, set_conn, o->prop[KMS_PROP_COLORSPACE],
			 KMS_COLORIMETRY_BT2020_RGB);

	const unsigned peak = output_peak(o);

	struct hdr_output_metadata md;
	memset(&md, 0, sizeof md);
	md.metadata_type = KMS_STATIC_METADATA_TYPE1;
	struct hdr_metadata_infoframe *h = &md.hdmi_metadata_type1;
	h->eotf          = KMS_EOTF_SMPTE_ST2084;
	h->metadata_type = KMS_STATIC_METADATA_TYPE1;
	for (int i = 0; i < 3; i++) {
		h->display_primaries[i].x = HDR_PRIMARIES[i][0];
		h->display_primaries[i].y = HDR_PRIMARIES[i][1];
	}
	h->white_point.x = HDR_PRIMARIES[3][0];
	h->white_point.y = HDR_PRIMARIES[3][1];
	h->max_display_mastering_luminance =
		(uint16_t)(peak > 65535u ? 65535u : peak);
	h->min_display_mastering_luminance = 1; /* 0.0001 cd/m² */
	h->max_cll = h->max_fall = 0;         /* not known from the frame */

	struct drm_mode_create_blob cb = {
		.data   = kms_ptr(&md),
		.length = sizeof md,
	};
	/* The old blob destroyed now, even where the set naming the new one is
	 * still to come: the connector holds a reference of its own. */
	if (p->hdr_blob) {
		struct drm_mode_destroy_blob db = { .blob_id = p->hdr_blob };
		drm_ioctl(fd, DRM_IOCTL_MODE_DESTROYPROPBLOB, &db);
		p->hdr_blob = 0;
	}
	if (drm_ioctl(fd, DRM_IOCTL_MODE_CREATEPROPBLOB, &cb) == 0) {
		p->hdr_blob = cb.blob_id;
		hdr_prop(p, connector, set_conn, o->prop[KMS_PROP_HDR], p->hdr_blob);
	} else {
		fnl_log(FNL_LOG_WARN, "KMS: the HDR metadata could not be made (%s)",
				strerror(errno));
	}
	p->hdr_set  = true;
	p->hdr_out  = KMS_SEL_OUT(sel);
	p->hdr_peak = peak;
	fnl_log(FNL_LOG_INFO, "KMS: %s scans out 10-bit PQ, %u cd/m²",
			kms_name(p, p->scan_sel), peak);
}

/* The output back to no colour statement, which an 8-bit pair wants: the
 * metadata pulled, the colourimetry default (max bpc is left for the link's
 * own good) -- in the set's commit where `set_conn` is that output's
 * connector, as scan_hdr_apply()'s, and written now otherwise (0 for no set
 * to come). */
static void scan_hdr_clear(App *a, uint32_t set_conn)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = p->host;
	const int fd                = hs->card_fd;
	const KmsOutput *o          = p->hdr_out >= 0 ? &hs->outputs[p->hdr_out]
												  : NULL;
	if (o) {
		hdr_prop(p, o->connector_id, set_conn, o->prop[KMS_PROP_COLORSPACE],
				 0); /* DRM_MODE_COLORIMETRY_DEFAULT */
		hdr_prop(p, o->connector_id, set_conn, o->prop[KMS_PROP_HDR], 0);
	}
	if (p->hdr_blob) {
		struct drm_mode_destroy_blob db = { .blob_id = p->hdr_blob };
		drm_ioctl(fd, DRM_IOCTL_MODE_DESTROYPROPBLOB, &db);
		p->hdr_blob = 0;
	}
	p->hdr_set = false;
	p->hdr_out = -1;
}

/* Whether there is a statement to clear for a window about to show plain
 * frames on output `out`: its own, or one another program left on the
 * connector -- a desktop in HDR on another VT -- which is then taken for
 * this window's. The kernel keeps it over a change of master, as it does a
 * CRTC's colour tables (kms_atomic.c), and neither the console's set nor
 * Mesa's display path takes it away. */
static bool hdr_found(struct BackendState *p, int out)
{
	if (!p->hdr_set &&
		connector_prop_on(p->host->card_fd, &p->host->outputs[out],
						  KMS_PROP_HDR)) {
		p->hdr_set = true;
		p->hdr_out = out;
	}
	return p->hdr_set;
}

void kms_output_plain(App *a, int out)
{
	struct BackendState *p = a->backend_state;
	if (!hdr_found(p, out))
		return;
	fnl_mutex_lock(&p->host->crtc_lock);
	scan_hdr_clear(a, 0);
	fnl_mutex_unlock(&p->host->crtc_lock);
}

/* A window's mode set waiting to share a commit (set_join()): its part,
 * whether its CRTC scans out that timing already and the frame it shows --
 * counted as shown at the completion where it does, as a lone set's is
 * (scan_set_fit()) -- and whether a commit has taken it and how that went. */
struct KmsSetJoin {
	struct BackendState *p;
	KmsSetPart           part;
	bool                 same;
	uint64_t             index;
	bool                 taken, ok;
};

/* [render] The CRTC the mode is set on, chosen when the set is made: what
 * drives the connector now -- the console's, the display path driver's, or
 * ours from before -- else a CRTC GETCRTC shows with no mode and no
 * framebuffer and that no other output of the card is driven by -- else the
 * open's guess where no other output is driven by it, a set on one that is
 * cloning the two onto a plane rather than refusing; and 0, a refused set,
 * where even that is busy. The caller holds BackendHostState::crtc_lock. */
static uint32_t scan_crtc_pick(const struct BackendState *p,
							   const KmsOutput *out)
{
	struct BackendHostState *hs = p->host;
	const uint32_t live         = connector_live_crtc(hs->card_fd, out);
	if (live)
		return live;
	const uint32_t *crtcs = hs->crtc_ids;
	const uint32_t n      = hs->crtc_count;
	if (!n)
		return out->crtc_id;
	uint32_t busy = 0;
	const uint32_t count = fnl_atomic_load_u32(&hs->output_count);
	for (uint32_t i = 0; i < count && i < KMS_MAX_OUTPUTS; i++) {
		if (hs->outputs[i].connector_id == out->connector_id)
			continue;
		const uint32_t c = connector_live_crtc(hs->card_fd, &hs->outputs[i]);
		for (uint32_t j = 0; c && j < n; j++)
			if (crtcs[j] == c)
				busy |= 1u << j;
	}
	/* And those another window has chosen and waits to set in a joint
	 * commit (set_join()), which lets the lock go while it gathers: dark
	 * still, they read as free, and both windows' parts would name one. */
	for (int k = 0; k < hs->set_join_n; k++) {
		if (hs->set_joins[k]->p == p)
			continue;
		for (uint32_t j = 0; j < n; j++)
			if (crtcs[j] == hs->set_joins[k]->part.crtc)
				busy |= 1u << j;
	}
	/* Only a CRTC one of the connector's encoders reaches: where the routing
	 * is fixed (vc4, older i915) any other is a set refused for good. */
	const uint32_t reach = connector_possible_crtcs(hs->card_fd, out);
	for (uint32_t j = 0; j < n; j++) {
		if ((busy & (1u << j)) || (reach && !(reach & (1u << j))))
			continue;
		struct drm_mode_crtc c = { .crtc_id = crtcs[j] };
		if (drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_GETCRTC, &c) == 0 &&
			!c.mode_valid && !c.fb_id)
			return crtcs[j];
	}
	/* The open's guess, but only where no other output is driven by it: a
	 * set on a CRTC another window's output is on would clone the two onto
	 * that one plane, or take it from the other window. */
	for (uint32_t j = 0; j < n; j++)
		if (crtcs[j] == out->crtc_id && !(busy & (1u << j)))
			return out->crtc_id;
	return 0;
}

/* [render] No CRTC but `keep` scans out one of `s`'s framebuffers: a mode set
 * on another CRTC leaves the one it used to be on lit with the same frame
 * (the display driver's, after kms_scanout_take()). The framebuffer test is
 * the guard: a CRTC this window set and another window has since taken shows
 * that window's framebuffer, not ours. Atomic where the table has the CRTC,
 * the legacy off otherwise. The caller holds crtc_lock. */
static void scan_dark_elsewhere(struct BackendState *p, const KmsScan *s,
								uint32_t keep)
{
	if (scan_empty(s))
		return;
	const uint32_t *crtcs = p->host->crtc_ids;
	const uint32_t n      = p->host->crtc_count;
	for (uint32_t i = 0; i < n; i++) {
		if (crtcs[i] == keep)
			continue;
		struct drm_mode_crtc c = { .crtc_id = crtcs[i] };
		if (drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_GETCRTC, &c) < 0 ||
			!scan_has_fb(s, c.fb_id))
			continue;
		bool darkened = p->host->atomic &&
						kms_atomic_crtc_off(p->host->atomic, crtcs[i],
										KMS_COMMIT_WAIT);
		if (!darkened) {
			struct drm_mode_crtc off = { .crtc_id = crtcs[i] };
			drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_SETCRTC, &off);
		}
	}
}

static void refused_set(FnlAtomicU32 *m, int bit);

/* [render] The driver would not squeeze the frame into selection `sel`'s
 * mode: the mode is shown stretched from now on, as FNL_ASPECT_STRETCH
 * shows it. The pair is made again at the mode's size (scan_resets), and
 * the pump told, which publishes that size (sel_refused_seen()). */
static void scan_fit_refused(App *a, int sel, const char *why)
{
	struct BackendState *p = a->backend_state;
	const int o = KMS_SEL_OUT(sel), m = KMS_SEL_MODE(sel);
	const struct drm_mode_modeinfo *mode = kms_sel_mode(p, sel);
	refused_set(&p->fit_refused[o], m);
	fnl_atomic_add_u32(&p->scan_resets, 1u);
	fnl_log(FNL_LOG_WARN, "KMS: %s would not squeeze %dx%d into %dx%d (%s); "
			"stretched to the panel instead", kms_name(p, sel), p->scan.w,
			p->scan.h, mode->hdisplay, mode->vdisplay, why);
	loop_wake(&p->host->wake);
}

/* [render] The driver would not set selection `sel`'s mode at the
 * computer's timing that FnlOverscan put in the TV timing's place: the TV
 * timing from now on. The size is the same, so nothing else moves. */
static void scan_pc_refused(App *a, int sel, const char *why)
{
	struct BackendState *p = a->backend_state;
	const int o = KMS_SEL_OUT(sel), m = KMS_SEL_MODE(sel);
	const struct drm_mode_modeinfo *mode = kms_sel_mode(p, sel);
	refused_set(&p->pc_refused[o], m);
	fnl_log(FNL_LOG_WARN, "KMS: %s would not take %dx%d at a computer's "
			"timing (%s); at the TV timing, which it may overscan",
			kms_name(p, sel), mode->hdisplay, mode->vdisplay, why);
}

/* [render] The atomic set of the selection shown, onto `crtc` with buffer
 * `back`: the mode at the timing FnlOverscan chose and the frame squeezed
 * into it where FnlAspect did (kms_sel_timing(), kms_sel_frame()); where the
 * driver refuses that, the computer's timing is dropped first, then the
 * squeeze, then both, and what was dropped is said and not asked again. A
 * CRTC busy with a commit in flight ends the walk (`*err` EBUSY): no
 * refusal is read from it. The caller holds crtc_lock.
 *
 * Each try is queued with an event (KMS_COMMIT_EVENT) and the one taken is
 * waited out here by its completion, as a flip is, so the card's commit
 * lock is held for the kernel's check alone: another window's flips go on
 * while this output's mode is set, which on DisplayPort includes training
 * the link. What the kernel itself serialises between two CRTCs it still
 * does -- amdgpu programs one commit at a time -- and the other window then
 * drops the frames that find its flip still pending, rather than waiting
 * here on the lock with its frame. */
/* How long a set waits for another window's set on its way to share its
 * commit (set_join()): three refreshes at 60 Hz, which a frame in flight
 * takes no more than. Seconds. */
#define KMS_SET_GATHER_S 0.05
/* How long a set said to be coming is believed: a frame between its begin
 * and its show takes less, a software rasteriser's at 4K included, and one
 * begun longer ago was abandoned (BackendState::set_coming_ms). Seconds. */
#define KMS_SET_COMING_S 1.0

_Static_assert(KMS_SET_JOIN_MAX <= KMS_SET_PARTS_MAX,
			   "a commit takes every set gathered");

/* Whether another window's set is on its way and not yet waiting here. */
static bool set_others_coming(struct BackendHostState *hs,
							  const struct BackendState *p)
	FNL_REQUIRES(hs->crtc_lock)
{
	bool coming = false;
	const uint32_t now = set_clock_ms();
	fnl_mutex_lock(&hs->flip_lock);
	for (const struct BackendState *q = hs->flip_windows; q && !coming;
		 q = q->flip_next) {
		if (q == p || !fnl_atomic_load_bool(&q->set_coming) ||
			(uint32_t)(now - fnl_atomic_load_u32(&q->set_coming_ms)) >
				(uint32_t)(KMS_SET_COMING_S * 1000.0))
			continue;
		bool here = false;
		for (int i = 0; i < hs->set_join_n; i++)
			here = here || hs->set_joins[i]->p == q;
		coming = !here;
	}
	fnl_mutex_unlock(&hs->flip_lock);
	return coming;
}

/* [render, crtc_lock held] A window waiting in set_join() told to look
 * again: one it waited for has stopped coming (set_coming), and a gather
 * otherwise runs out its KMS_SET_GATHER_S for a set that will not come. */
static void set_joins_wake(struct BackendHostState *hs)
	FNL_REQUIRES(hs->crtc_lock)
{
	for (int i = 0; i < hs->set_join_n; i++)
		fnl_cond_signal(&hs->set_joins[i]->p->set_wake);
}

/* [render, crtc_lock held] Another window's mode set coming at the same
 * time goes in this one's commit: two commits each hold the other output's
 * flips behind them on amdgpu, a hitch on both outputs where one commit is
 * one. Waited for up to KMS_SET_GATHER_S, the lock let go meanwhile so the
 * other can reach here; the thread whose wait ends first commits every set
 * gathered, and the others find theirs made. True where a commit of two or
 * more was made with this window's part in it, its completion published as
 * this window's pending flip; false for a set to be made alone -- nothing
 * else coming, or the joint commit refused, when each tries its own. */
static bool set_join(App *a, struct BackendHostState *hs,
					 const KmsSetPart *part, bool same)
	FNL_REQUIRES(hs->crtc_lock)
{
	struct BackendState *p = a->backend_state;
	/* Nor a part the commit could not carry: a CRTC the atomic table lacks
	 * fails kms_atomic_set_many() whole, after every window's gather. */
	if ((hs->set_join_n == 0 && !set_others_coming(hs, p)) ||
		hs->set_join_n >= KMS_SET_JOIN_MAX ||
		!kms_atomic_primary(hs->atomic, part->crtc))
		return false;
	struct KmsSetJoin me = {
		.p = p, .part = *part, .same = same, .index = a->presents
	};
	hs->set_joins[hs->set_join_n++] = &me;
	fnl_atomic_store_u32(&hs->set_joining, (uint32_t)hs->set_join_n);
	/* Each one waiting looks again: it may have been waiting for this. */
	for (int i = 0; i < hs->set_join_n - 1; i++)
		fnl_cond_signal(&hs->set_joins[i]->p->set_wake);
	const double until = now_seconds() + KMS_SET_GATHER_S;
	for (;;) {
		if (me.taken)
			return me.ok;
		const double left = until - now_seconds();
		if (left <= 0.0 || !set_others_coming(hs, p))
			break;
		(void)fnl_cond_wait_for(&p->set_wake, &hs->crtc_lock, left);
	}
	/* This thread's wait ended first: it commits every set gathered. */
	const int n = hs->set_join_n;
	struct KmsSetJoin *js[KMS_SET_JOIN_MAX];
	KmsSetPart parts[KMS_SET_JOIN_MAX];
	for (int i = 0; i < n; i++) {
		js[i]        = hs->set_joins[i];
		js[i]->taken = true;
		parts[i]     = js[i]->part;
	}
	hs->set_join_n = 0;
	fnl_atomic_store_u32(&hs->set_joining, 0);
	if (n < 2)
		return false;
	fnl_mutex_lock(&hs->flip_lock);
	const uint64_t token = ++hs->flip_token_last;
	for (int i = 0; i < n; i++) {
		struct BackendState *q = js[i]->p;
		q->flip_pending        = true;
		q->flip_quiet          = !js[i]->same;
		q->flip_index          = js[i]->index;
		q->flip_at             = now_seconds();
		q->flip_token          = token;
		q->flip_crtc           = js[i]->part.crtc;
	}
	fnl_mutex_unlock(&hs->flip_lock);
	const bool ok =
		kms_atomic_set_many(hs->atomic, parts, n, KMS_COMMIT_EVENT, token);
	const int err = errno;
	if (!ok) {
		fnl_mutex_lock(&hs->flip_lock);
		for (int i = 0; i < n; i++)
			js[i]->p->flip_pending = false;
		fnl_mutex_unlock(&hs->flip_lock);
	}
	for (int i = 0; i < n; i++) {
		js[i]->ok = ok;
		if (js[i]->p != p)
			fnl_cond_signal(&js[i]->p->set_wake);
	}
	if (ok)
		fnl_log(FNL_LOG_INFO, "KMS: %d outputs' modes set in one commit", n);
	else
		fnl_log(FNL_LOG_INFO, "KMS: %d outputs' modes refused in one commit "
				"(%s); each is set alone", n, strerror(err));
	return ok;
}

/* Whether two modes are one timing: the name and the type are not the
 * timing. Mesa's display path tells its modes apart so too
 * (wsi_display_mode_matches_drm()). */
static bool timing_eq(const struct drm_mode_modeinfo *o,
					  const struct drm_mode_modeinfo *m)
{
	return o->clock == m->clock && o->hdisplay == m->hdisplay &&
		   o->hsync_start == m->hsync_start && o->hsync_end == m->hsync_end &&
		   o->htotal == m->htotal && o->hskew == m->hskew &&
		   o->vdisplay == m->vdisplay && o->vsync_start == m->vsync_start &&
		   o->vsync_end == m->vsync_end && o->vtotal == m->vtotal &&
		   o->vscan == m->vscan && o->flags == m->flags;
}

/* [render] Whether `crtc` scans out `m`'s timing already: a set of it there
 * is no mode change but a frame's, which the driver shows at the next
 * vblank without the link retrained (amdgpu's stream found unchanged,
 * i915's fastset) -- the display path's mode taken over by the copy path,
 * traced on black returning at the next vblank. Its frame is then counted
 * as shown, as a flip's is; a set that changes the timing has the monitor
 * sync again and counts none. The name and the type are not the timing,
 * and a mode kept is not one shown: GETCRTC names the mode of a CRTC
 * enabled and switched off (ACTIVE 0, kms_atomic_crtc_off()), whose set is
 * a mode set as any, so the CRTC must be on as well where the kernel says
 * (GET_SEQUENCE's `active`; a driver with no vblank counter does not). */
static bool crtc_timing_same(int fd, uint32_t crtc,
							 const struct drm_mode_modeinfo *m)
{
	struct drm_mode_crtc c = { .crtc_id = crtc };
	if (drm_ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &c) < 0 || !c.mode_valid)
		return false;
	struct drm_crtc_get_sequence q = { .crtc_id = crtc };
	if (drm_ioctl(fd, DRM_IOCTL_CRTC_GET_SEQUENCE, &q) == 0 && !q.active)
		return false;
	return timing_eq(&c.mode, m);
}

/* [render] The vblank a blocking set returned at, on the frame clock: the
 * kernel's stamp of the CRTC's last, or now where it has none so recent. */
static double set_vblank(const struct BackendHostState *hs, uint32_t crtc)
{
	const double now = now_seconds();
	struct drm_crtc_get_sequence q = { .crtc_id = crtc };
	if (drm_ioctl(hs->card_fd, DRM_IOCTL_CRTC_GET_SEQUENCE, &q) < 0 ||
		!q.active || q.sequence_ns <= 0)
		return now;
	const double stamp = (double)q.sequence_ns * 1e-9;
	return stamp <= now && now - stamp < KMS_VBLANK_STALE_S ? stamp : now;
}

/* [render] A commit carrying the colour statement refused: the statement
 * written alone and the same try made again without it -- 1, which the
 * caller takes off its count of tries -- or 0 where none was carried. */
static int hdr_alone(struct BackendState *p, bool *with_hdr)
{
	if (!*with_hdr)
		return 0;
	*with_hdr = false;
	hdr_flush(p);
	return 1;
}

static bool scan_set_fit(App *a, struct BackendHostState *hs, uint32_t crtc,
						 int back, int *err) FNL_REQUIRES(hs->crtc_lock)
{
	struct BackendState *p = a->backend_state;
	const int sel                        = p->scan_sel;
	const struct drm_mode_modeinfo *mode = kms_sel_mode(p, sel);
	const struct drm_mode_modeinfo *pc   = kms_sel_timing(p, sel);
	const bool has_pc = pc != mode;
	const bool has_sq =
		p->scan.w != mode->hdisplay || p->scan.h != mode->vdisplay;
	const bool quiet = p->set_quiet;
	/* This window's own last flip, which a queued commit on its CRTC would
	 * find pending: the blocking set waited for it, and so does this. Still
	 * pending after it, the set is busy, as a commit would be told: one made
	 * anyway publishes its own token over that flip's, and a refusal clears
	 * the flag its completion is owed to (scan_flip()). */
	if (flip_pending_now(a) && !flip_wait(a, FLIP_WAIT_MS) &&
		flip_pending_now(a)) {
		*err = EBUSY;
		return false;
	}
	/* The colour statement owed to this connector, carried in the commit
	 * (hdr_prop()): a commit refused with it is tried once without, the
	 * statement written alone first, so that a property the driver will
	 * not take is not a timing or a squeeze refused. */
	bool with_hdr = p->hdr_n > 0 && p->hdr_conn == kms_connector(p, sel);
	/* Bit 0 drops the computer's timing, bit 1 the squeeze. */
	for (int drop = 0; drop < 4; drop++) {
		if (((drop & 1) && !has_pc) || ((drop & 2) && !has_sq))
			continue;
		const bool use_pc = has_pc && !(drop & 1);
		const bool use_sq = has_sq && !(drop & 2);
		if ((use_pc && FNL_FAULT("kms-pc-timing-refused")) ||
			(use_sq && FNL_FAULT("kms-fit-refused"))) {
			*err = EINVAL;
			continue;
		}
		KmsSetPart part = {
			.connector = kms_connector(p, sel),
			.crtc      = crtc,
			.fb        = p->scan.fb[back],
			.mode      = use_pc ? pc : mode,
			.src_w     = use_sq ? p->scan.w : mode->hdisplay,
			.src_h     = use_sq ? p->scan.h : mode->vdisplay,
		};
		if (with_hdr) {
			part.conn_n = p->hdr_n;
			memcpy(part.conn_props, p->hdr_props, sizeof part.conn_props);
			memcpy(part.conn_vals, p->hdr_vals, sizeof part.conn_vals);
		}
		/* A statement carried may be a mode set of its own, the timing
		 * kept or not. */
		const bool same = !with_hdr &&
						  crtc_timing_same(hs->card_fd, crtc, part.mode);
		/* The first try may share another window's commit; a retry, which
		 * drops part of what this window asked, is its own. A quiet set
		 * shares none: it waits on the ioctl, and no completion is owed. */
		if (quiet) {
			if (!kms_atomic_set_many(hs->atomic, &part, 1, KMS_COMMIT_WAIT,
									 0)) {
				*err = errno;
				if (*err == EBUSY)
					return false;
				drop -= hdr_alone(p, &with_hdr);
				continue;
			}
			*err = 0;
			const double vb = set_vblank(hs, crtc);
			fnl_mutex_lock(&hs->flip_lock);
			p->flip_vblank = vb;
			fnl_mutex_unlock(&hs->flip_lock);
			if (same)
				app_frame_shown(a, a->presents, vb, true);
		} else if (drop == 0 && set_join(a, hs, &part, same)) {
			*err = 0;
		} else {
			/* Published before the commit, as a flip's is (scan_flip()):
			 * its completion may be read by another window's thread before
			 * the ioctl returns. */
			fnl_mutex_lock(&hs->flip_lock);
			p->flip_pending = true;
			p->flip_quiet   = !same;
			p->flip_index   = a->presents;
			p->flip_at      = now_seconds();
			p->flip_crtc    = crtc;
			const uint64_t token = p->flip_token = ++hs->flip_token_last;
			fnl_mutex_unlock(&hs->flip_lock);
			const bool ok = kms_atomic_set_many(hs->atomic, &part, 1,
												KMS_COMMIT_EVENT, token);
			*err = ok ? 0 : errno;
			if (!ok) {
				flip_give_up(a); /* refused: no completion is owed */
				if (*err == EBUSY)
					return false;
				drop -= hdr_alone(p, &with_hdr);
				continue;
			}
		}
		if (with_hdr)
			p->hdr_n = 0; /* in the commit made */
		p->set_src_w = part.src_w;
		p->set_src_h = part.src_h;
		/* The set on screen before it is said to be, as the blocking
		 * commit's return said it: the round and the caller read the mode
		 * in force from what is published after this. A completion that
		 * never comes is given up on, and the set taken as made, which the
		 * kernel's acceptance of it already was. */
		const double t_set = now_seconds();
		if (quiet) {
			/* Returned at the vblank that showed it. */
		} else if (!flip_wait(a, KMS_SET_WAIT_MS)) {
			flip_give_up(a);
			fnl_log(FNL_LOG_WARN, "KMS: %s: the mode set's completion did "
					"not come in %d ms; taken as made",
					kms_name(p, sel), KMS_SET_WAIT_MS);
		} else if (now_seconds() - t_set > 0.5) {
			/* No frame is shown meanwhile, and nothing else says why. */
			fnl_log(FNL_LOG_INFO, "KMS: %s: the mode set took %.0f ms to "
					"complete", kms_name(p, sel),
					(now_seconds() - t_set) * 1000.0);
		}
		if (drop & 1)
			scan_pc_refused(a, sel, "the atomic commit");
		if (drop & 2)
			scan_fit_refused(a, sel, "the atomic commit");
		return true;
	}
	return false;
}

static void kms_scan_show(App *a, int back)
{
	struct BackendState *p            = a->backend_state;
	struct BackendHostState *hs       = p->host;
	if (back < 0 || back >= KMS_SCAN_BUFS || !p->scan.fb[back])
		return;
	const struct drm_mode_modeinfo *mode = kms_sel_mode(p, p->scan_sel);
	const KmsOutput *out                 = kms_out(p, p->scan_sel);
	if (p->scan_front < 0 || p->scan_set_owed) {
		/* What the frame is, said to the output before it is set: 10-bit
		 * PQ where the pair is, and back to nothing where it is not. The
		 * connector told is the one set, not one set once: a move to another
		 * output clears the old statement and tells the new, and one that
		 * goes 8-bit clears whichever connector was told. The connector set
		 * now takes it in the set's commit (hdr_prop()). */
		const bool pq = p->scan.fourcc == DRM_FORMAT_XRGB2101010;
		const uint32_t set_conn = out->connector_id;
		if (pq && (!p->hdr_set || p->hdr_out != KMS_SEL_OUT(p->scan_sel) ||
				   p->hdr_peak != output_peak(out))) {
			if (p->hdr_set)
				scan_hdr_clear(a, set_conn);
			scan_hdr_apply(a, p->scan_sel, set_conn);
		} else if (!pq && hdr_found(p, KMS_SEL_OUT(p->scan_sel))) {
			scan_hdr_clear(a, set_conn);
		}
		const bool good = (int)fnl_atomic_load_u32(&p->sel_good) == p->scan_sel;
		const bool forced = !good && FNL_FAULT("kms-mode-refused");
		/* The CRTC is chosen here and not at the open: the open's guess can
		 * be one another output is lit on, or one the display driver has
		 * since left showing this pair (kms_scanout_take()). Under the lock
		 * with the set, so a second window cannot choose the CRTC this one
		 * is about to bind. */
		fnl_mutex_lock(&hs->crtc_lock);
		const uint32_t crtc = scan_crtc_pick(p, out);
		bool set_ok      = false;
		int atomic_err   = 0;
		if (hs->atomic && !forced && crtc)
			set_ok = scan_set_fit(a, hs, crtc, back, &atomic_err);
		/* The legacy set where the card has no atomic, and where one it
		 * offered refused this commit: the same call the backend made before
		 * atomic, so a mode it will not take is refused by both. It scales
		 * nothing, so a squeeze is refused here (scan_fit_refused()); the
		 * computer's timing is asked first, as by the atomic set. */
		/* The window's own flip waited out first, as scan_set_fit() waits
		 * it for a card with atomic: a set made over it has the old pair's
		 * completion come after, its stamp the old timing's. */
		if (!set_ok && atomic_err != EBUSY && crtc && !forced &&
			flip_pending_now(a) && !flip_wait(a, FLIP_WAIT_MS) &&
			flip_pending_now(a))
			atomic_err = EBUSY;
		if (!set_ok && atomic_err != EBUSY && crtc && !forced) {
			/* The colour statement first, alone, and the tables another
			 * program left: SETCRTC carries neither. */
			hdr_flush(p);
			kms_colour_clear(hs->card_fd, crtc);
			const struct drm_mode_modeinfo *timing =
				kms_sel_timing(p, p->scan_sel);
			struct drm_mode_crtc set = {
				.set_connectors_ptr = kms_ptr((void *)&out->connector_id),
				.count_connectors   = 1,
				.crtc_id            = crtc,
				.fb_id              = p->scan.fb[back],
				.mode_valid         = 1,
				.mode               = *timing,
			};
			set_ok = !(timing != mode && FNL_FAULT("kms-pc-timing-refused")) &&
					 drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_SETCRTC, &set) == 0;
			if (!set_ok && timing != mode && errno != EBUSY) {
				set.mode = *mode;
				set_ok   = drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_SETCRTC,
									 &set) == 0;
				if (set_ok)
					scan_pc_refused(a, p->scan_sel, "the legacy set");
			}
			if (set_ok && (p->scan.w != mode->hdisplay ||
						   p->scan.h != mode->vdisplay))
				scan_fit_refused(a, p->scan_sel, "the legacy set scales "
								 "nothing");
			if (set_ok) {
				/* The plane takes the pair whole: SETCRTC scales nothing. */
				p->set_src_w = p->scan.w;
				p->set_src_h = p->scan.h;
				/* Returned at the vblank that showed it, as a quiet
				 * atomic set does: the stamp the hold reckons from is this
				 * timing's, not the last flip's at the one before. */
				const double vb = set_vblank(hs, crtc);
				fnl_mutex_lock(&hs->flip_lock);
				p->flip_vblank = vb;
				fnl_mutex_unlock(&hs->flip_lock);
			}
		}
		fnl_atomic_store_bool(&p->set_coming, false);
		set_joins_wake(hs);
		if (set_ok)
			p->set_quiet = false;
		if (!set_ok) {
			/* No CRTC free while another window gathers its set is the
			 * CRTC that one chose (scan_crtc_pick()), free again once its
			 * commit is made: busy too, not the mode refused. */
			const bool busy =
				!forced && (crtc ? atomic_err == EBUSY || errno == EBUSY
								 : hs->set_join_n > 0);
			if (!crtc)
				errno = EBUSY; /* for scan_refuse(), not a stale one */
			fnl_mutex_unlock(&hs->crtc_lock);
			/* A CRTC busy with a commit in flight is not a refusal, as at a
			 * flip's EBUSY: the frame is dropped and the next tries again,
			 * where a refusal here darkens the window for KMS_SCAN_RETRY_S.
			 */
			if (busy) {
				fnl_sleep_seconds(KMS_SCAN_SKIP_S);
				scan_owe(a);
				return;
			}
			if (!good) {
				/* A mode the output was switched to and will not take: the
				 * last that did comes back at the next frame. */
				kms_sel_refused(a, p->scan_sel, false);
				scan_owe(a);
				return;
			}
			scan_refuse(p, crtc ? "the mode would not set"
							: "no CRTC the output reaches is free");
			scan_owe(a);
			return;
		}
		p->scan_crtc = crtc;
		events_drain(a);
		/* Off the CRTC the pair was on if this set left it there, before
		 * the pair is released: a buffer no plane shows may go. */
		scan_dark_elsewhere(p, &p->scan, crtc);
		scan_dark_elsewhere(p, &p->scan_old, crtc);
		/* Off this plane now that this pair is on, and on no other's
		 * unless an output gone dark still shows it (scan_release()). */
		scan_release(p, &p->scan_old);
		fnl_mutex_unlock(&hs->crtc_lock);
		kms_sel_shown(a, p->scan_sel);
		p->scan_front     = back;
		p->scan_prev      = -1;
		p->vb_est         = 0.0;
		p->scan_set_owed  = false;
		p->hold_shown     = 0.0;
		return;
	}
	const double now = now_seconds();
	if (p->hold_begun > 0.0)
		hold_fold(p->hold_work, now - p->hold_begun);
	p->hold_begun = 0.0;
	/* A flip still pending is asked after only without vsync, where the hold
	 * is: with it the frame waited it out at its buffer. */
	const bool pending = !fnl_atomic_load_bool(&a->vsync) &&
						 flip_pending_now(a);
	/* A frame still held is older than this one, drawn into the third
	 * buffer meanwhile: let go, as a hold this one takes lets it go, or its
	 * margin would flip it after this one and the screen step back a frame.
	 */
	if (!scan_hold(a, back, pending)) {
		hold_drop(a);
		const int shown = scan_flip(a, back, a->presents);
		if (shown == 0)
			hold_again(a, back, a->presents);
		if (shown <= 0 && a->present_due_at <= 0.0)
			scan_owe(a);
	}
	p->hold_shown = now_seconds();
}

/* Frame `index`, in buffer `back`, flipped to at the next vblank, with vsync
 * or without: never asynchronously (scan_hold()). 1 where the flip went, 0
 * where the CRTC was busy and the frame was not shown, -1 where it was not
 * shown otherwise. */
static int scan_flip(App *a, int back, uint64_t index)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = p->host;
	const bool vsync            = fnl_atomic_load_bool(&a->vsync);
	const KmsOutput *out        = kms_out(p, p->scan_sel);
	const uint32_t crtc = p->scan_crtc ? p->scan_crtc : out->crtc_id;
	bool flipped      = false;
	int atomic_err    = 0;
	/* A flip of ours still in flight: a submit now is refused, and the
	 * refusal below clears the flag that flip's completion is owed to --
	 * which is then dropped as nobody's, and the next frame may be copied
	 * into the buffer still on screen. Vsync switched on between this
	 * frame's buffer and its show (kms_scan_show()) is what reaches here
	 * with one: waited out, as the frame would have waited. Only this
	 * thread sets the flag, so one not pending here stays so. */
	if (flip_pending_now(a)) {
		if (vsync)
			(void)flip_wait(a, FLIP_WAIT_MS);
		if (flip_pending_now(a))
			return 0;
	}
	/* Published before the flip is submitted: the kernel may deliver the
	 * completion at once, and another window's thread read it before this
	 * one returns from the ioctl -- one that found no pending flip would be
	 * dropped as nobody's, leaving this window's flag set with no event
	 * owed, which no later flip could clear. */
	fnl_mutex_lock(&hs->flip_lock);
	p->flip_index   = index;
	p->flip_pending = true;
	p->flip_quiet   = false;
	p->flip_at      = now_seconds();
	p->flip_crtc    = crtc;
	const uint64_t token = p->flip_token = ++hs->flip_token_last;
	fnl_mutex_unlock(&hs->flip_lock);
	if (hs->atomic) {
		flipped = kms_atomic_flip(hs->atomic, crtc, p->scan.fb[back], token);
		/* Kept: the legacy fallback below overwrites errno, and a CRTC
		 * busy a moment ago is the one answer this frame must not turn
		 * into a refusal. */
		if (!flipped)
			atomic_err = errno;
	}
	/* Not after a busy CRTC's EBUSY, as the mode set does not retry one:
	 * the legacy flip is the same commit on an atomic driver, and is
	 * refused for the same pending commit. */
	if (!flipped && atomic_err != EBUSY) {
		/* The legacy flip: a card with no atomic, and a CRTC the atomic
		 * table does not name (a driver whose CRTC has no primary plane to
		 * set a mode through), which the mode set above already fell back
		 * for. The token rides on it and comes back in its event
		 * (flip_complete()); the frame index is the window's own, kept until
		 * then. */
		struct drm_mode_crtc_page_flip flip = {
			.crtc_id   = crtc,
			.fb_id     = p->scan.fb[back],
			.flags     = DRM_MODE_PAGE_FLIP_EVENT,
			.user_data = token,
		};
		flipped =
			drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip) == 0;
	}
	if (!flipped) {
		/* Refused: the pending flip published above was never made. */
		fnl_mutex_lock(&hs->flip_lock);
		p->flip_pending = false;
		fnl_mutex_unlock(&hs->flip_lock);
		if (atomic_err)
			errno = atomic_err;
		/* A CRTC still busy -- the flip before it not yet complete, or a
		 * mode set in flight -- is not a refusal: this frame is dropped and
		 * the next one tries again. Told apart from a real refusal, a
		 * transient EBUSY would end every frame for the window's life. */
		if (errno == EBUSY) {
			/* Without vsync a frame that finds one pending is dropped and
			 * the next drawn at once, as the mode says; with it, the wait a
			 * flip would have made. */
			if (vsync)
				fnl_sleep_seconds(KMS_SCAN_SKIP_S);
			return 0;
		}
		/* A CRTC switched off under the window, or an output that has just
		 * left and whose window has not moved off yet, is not a refusal
		 * either: EINVAL with no mode on the CRTC, with a connector the
		 * kernel says is no longer connected (a forced unplug counts as
		 * gone only after its away time, and flips to it are refused
		 * meanwhile), with no connector bound, or with the scan's output
		 * away or in outputs_gone, is that. The pump moves the window off
		 * an output that left; one still there, its CRTC gone dark, has
		 * the mode set again by the next frame, or each would be refused
		 * as this one is. */
		const int e = errno;
		const int sout = KMS_SEL_OUT(p->scan_sel);
		bool away = false;
		if (e == EINVAL) {
			/* With room for a mode, as connector_live_crtc() asks: the
			 * state the hotplug left. With none, a master's read is a
			 * probe -- the monitor's EDID over DDC, tens of milliseconds --
			 * on the render thread, at every frame a flip is refused. */
			struct drm_mode_modeinfo one;
			struct drm_mode_get_connector gc = {
				.connector_id = hs->outputs[sout].connector_id,
				.count_modes  = 1,
				.modes_ptr    = kms_ptr(&one),
			};
			away =
				drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_GETCONNECTOR, &gc) == 0 &&
				gc.connection != 1; /* DRM_MODE_CONNECTED */
		}
		const uint32_t left = fnl_atomic_load_u32(&hs->outputs_away) |
							  fnl_atomic_load_u32(&hs->outputs_gone);
		away = away || ((left >> (unsigned)sout) & 1u);
		if (e == EINVAL &&
			(away || !crtc_lit(hs->card_fd, crtc) ||
			 !connector_live_crtc(hs->card_fd, &hs->outputs[sout]))) {
			if (!away)
				p->scan_set_owed = true;
			fnl_sleep_seconds(KMS_SCAN_SKIP_S);
			return -1;
		}
		scan_refuse(p, "the flip was refused");
		return -1;
	}
	/* The pending flip was published with its index and token before the
	 * submit (above), so the completion has nothing left to learn here. */
	p->scan_prev  = p->scan_front;
	p->scan_front = back;
	/* A frame reached the output: a refusal from here on is a new one. */
	p->scan_said = false;
	if (vsync) {
		/* Timed into App::present_idle: of the copy path's present this is
		 * the display's wait, and the copy before it is work (frame.c). */
		const double t0 = now_seconds();
		flip_wait(a, FLIP_WAIT_MS);
		a->present_idle += now_seconds() - t0;
	}
	return 1;
}

/* One row of a frame into a scanout buffer, `scan10`'s format. The frame's
 * 10-bit word is Vulkan's A2B10G10R10: R in bits 9:0, G 19:10 and B 29:20.
 * An 8-bit one is X in 31:24, R 23:16, G 15:8 and B 7:0 (XRGB8888). The
 * 10-bit scanout's own word is XRGB2101010, x 31:30, R 29:20, G 19:10 and B
 * 9:0 -- the opposite order -- so the two named channels must swap here.
 *
 * A loop a format rather than three tests a pixel: where the driver cannot
 * take a display (lavapipe on the Pi and the thinkpad) this copy is the
 * frame's whole CPU cost. The arithmetic is the general form's with the
 * format known: the 8-bit sources are a byte a channel, so their shifts by
 * two and back cancel. */
static void scan_row(unsigned char *dst, const unsigned char *src, int n,
					 FnlPixelFormat fmt, bool scan10)
{
	if (fmt == PIXELS_RGB10 && scan10) {
		for (int x = 0; x < n; x++) {
			uint32_t w;
			memcpy(&w, src + (size_t)x * 4u, sizeof w);
			const uint32_t o = ((w & 0x3ffu) << 20) | (w & 0xffc00u) |
							   ((w >> 20) & 0x3ffu);
			memcpy(dst + (size_t)x * 4u, &o, sizeof o);
		}
	} else if (fmt == PIXELS_RGB10) {
		for (int x = 0; x < n; x++) {
			uint32_t w;
			memcpy(&w, src + (size_t)x * 4u, sizeof w);
			const uint32_t o = (((w >> 20) & 0x3ffu) >> 2) |
							   ((((w >> 10) & 0x3ffu) >> 2) << 8) |
							   (((w & 0x3ffu) >> 2) << 16);
			memcpy(dst + (size_t)x * 4u, &o, sizeof o);
		}
	} else if (fmt == PIXELS_BGRA8 && scan10) {
		for (int x = 0; x < n; x++) {
			const unsigned char *px = src + (size_t)x * 4u;
			const uint32_t o        = ((uint32_t)px[2] << 22) |
						   ((uint32_t)px[1] << 12) | ((uint32_t)px[0] << 2);
			memcpy(dst + (size_t)x * 4u, &o, sizeof o);
		}
	} else if (fmt == PIXELS_BGRA8) {
		for (int x = 0; x < n; x++) {
			const unsigned char *px = src + (size_t)x * 4u;
			const uint32_t o        = (uint32_t)px[0] |
						   ((uint32_t)px[1] << 8) | ((uint32_t)px[2] << 16);
			memcpy(dst + (size_t)x * 4u, &o, sizeof o);
		}
	} else if (scan10) {
		for (int x = 0; x < n; x++) {
			const unsigned char *px = src + (size_t)x * 4u;
			const uint32_t o        = ((uint32_t)px[0] << 22) |
						   ((uint32_t)px[1] << 12) | ((uint32_t)px[2] << 2);
			memcpy(dst + (size_t)x * 4u, &o, sizeof o);
		}
	} else {
		/* RGBA8, the default. */
		for (int x = 0; x < n; x++) {
			const unsigned char *px = src + (size_t)x * 4u;
			const uint32_t o        = (uint32_t)px[2] |
						   ((uint32_t)px[1] << 8) | ((uint32_t)px[0] << 16);
			memcpy(dst + (size_t)x * 4u, &o, sizeof o);
		}
	}
}

static void kms_present_pixels(App *a, const void *px, int w, int h,
							   size_t pitch, FnlPixelFormat fmt)
{
	struct BackendState *p = a->backend_state;
	const int back         = kms_scan_begin(a);
	if (back < 0)
		return;
	/* The pair's own size, not the mode's: the frame is wider or taller
	 * than the mode where the plane squeezes it (kms_sel_frame()). */
	const int cw = w < p->scan.w ? w : p->scan.w;
	const int ch = h < p->scan.h ? h : p->scan.h;
	const unsigned char *src = px;
	const bool scan10        = p->scan.fourcc == DRM_FORMAT_XRGB2101010;
	/* The 8-bit order both sides usually are: the frame's BGRA8 and the
	 * scanout's XRGB8888 are the same four bytes in memory, the alpha's
	 * place taken by the X the display ignores, so a row is a copy. Per pixel
	 * it was a gather of three bytes and a shift apiece -- 2.1 million of
	 * them a frame at 1080p, some 2 to 4 ms of the copy path's present, which
	 * is most of what it costs (measured: 9.4 to 13.9 ms a frame there
	 * against the display path's 0.2). A whole frame is one call where the
	 * pitches agree, which they do for a mode-sized window. */
	if (fmt == PIXELS_BGRA8 && !scan10) {
		if ((size_t)cw * 4u == pitch && cw == (int)p->scan.w &&
			(size_t)cw * 4u == p->scan.pitch)
			memcpy(p->scan.map[back], src, (size_t)ch * pitch);
		else
			for (int y = 0; y < ch; y++)
				memcpy(p->scan.map[back] + (size_t)y * p->scan.pitch,
					   src + (size_t)y * pitch, (size_t)cw * 4u);
	} else {
		for (int y = 0; y < ch; y++) {
			unsigned char *dst =
				p->scan.map[back] + (size_t)y * p->scan.pitch;
			scan_row(dst, src + (size_t)y * pitch, cw, fmt, scan10);
		}
	}
	kms_scan_show(a, back);
}

int kms_scan_direct(App *a, KmsScanTarget *t)
{
	/* The format asked before the buffer: kms_scan_begin() acts -- it may
	 * flip a held frame or take its buffer -- and a frame it was asked for
	 * and then dropped here would lose that frame with it. The pair is of
	 * scan_fourcc()'s format once begun, whatever it was before, and that is
	 * the colour this thread published (app_publish_color()). */
	if (scan_fourcc(a) != DRM_FORMAT_XRGB8888)
		return -2;
	const int back = kms_scan_begin(a);
	if (back < 0)
		return -1;
	const struct BackendState *p = a->backend_state;
	t->gen   = p->scan.gen;
	t->pitch = p->scan.pitch;
	t->size  = p->scan.size;
	t->frame = (size_t)p->scan.pitch * (size_t)p->scan.h;
	t->w     = p->scan.w;
	t->h     = p->scan.h;
	t->modifier = DRM_FORMAT_MOD_LINEAR;
	return back;
}

int kms_scan_dmabuf(App *a, int slot)
{
	const struct BackendState *p = a->backend_state;
	if (slot < 0 || slot >= KMS_SCAN_BUFS || !p->scan.handle[slot])
		return -1;
	struct drm_prime_handle ph = {
		.handle = p->scan.handle[slot],
		.flags  = DRM_CLOEXEC | DRM_RDWR,
	};
	if (drm_ioctl(p->host->card_fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph) < 0)
		return -1;
	return ph.fd;
}

void *kms_scan_map(App *a, int slot)
{
	const struct BackendState *p = a->backend_state;
	if (slot < 0 || slot >= KMS_SCAN_BUFS || !p->scan.handle[slot])
		return NULL;
	struct drm_mode_map_dumb md = { .handle = p->scan.handle[slot] };
	if (drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_MAP_DUMB, &md) < 0)
		return NULL;
	void *map = mmap(NULL, p->scan.size, PROT_READ | PROT_WRITE, MAP_SHARED,
					 p->host->card_fd, (off_t)md.offset);
	return map == MAP_FAILED ? NULL : map;
}

void kms_scan_direct_show(App *a, int slot)
{
	kms_scan_show(a, slot);
}

/* ---- the display path's lease ---------------------------------------------
 *
 * The display path's driver is lent the output as a lease (DRM leases,
 * DRM_IOCTL_MODE_CREATE_LEASE) of its connector, the CRTC that drives it
 * and that CRTC's primary plane, rather than as a duplicate of this
 * backend's descriptor. A duplicate is the same open file, so the two
 * read one event queue: Mesa's thread, which reads its descriptor while the
 * display is held, took a completion of this backend's for its own and
 * RADV faulted (kms_present_window_renew()'s drain). A lessee is a file of
 * its own, whose events are its own. And it sees only what it was lent,
 * so the connectors the driver probes when it lists them -- each a full
 * detect and a read of the monitor's EDID -- are the output's alone. This
 * backend is the lessor and keeps every object: its commits on the leased
 * CRTC are taken as before (drm_lease.c holds every object for a master
 * with no lessor). The CRTC is the one the copy path would choose, which
 * is the one driving the connector where any is, so that the driver's own
 * choice among the CRTCs it can see (Mesa's wsi_display_select_crtc())
 * finds it. The lease ends when the driver closes the descriptor, at the
 * display's release. */
int kms_lease_make(App *a, int out)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = p->host;
	if (!hs->atomic || out < 0)
		return -1;
	const KmsOutput *o = &hs->outputs[out];
	fnl_mutex_lock(&hs->crtc_lock);
	const uint32_t crtc = scan_crtc_pick(p, o);
	fnl_mutex_unlock(&hs->crtc_lock);
	const uint32_t plane = crtc ? kms_atomic_primary(hs->atomic, crtc) : 0;
	if (!plane)
		return -1;
	p->lease_crtc = crtc;
	uint32_t objs[3] = { o->connector_id, crtc, plane };
	struct drm_mode_create_lease cl = {
		.object_ids   = kms_ptr(objs),
		.object_count = 3,
		/* O_CLOEXEC alone: the kernel refuses any flag but it and O_NONBLOCK,
		 * the lessee being read and written whatever is asked. */
		.flags        = O_CLOEXEC,
	};
	const bool fault = FNL_FAULT("kms-no-lease");
	if (fault ||
		drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_CREATE_LEASE, &cl) < 0) {
		if (!hs->lease_said)
			fnl_log(FNL_LOG_INFO, "KMS: %s will not be leased (%s); the "
					"display path's driver is lent the card's descriptor",
					o->name, fault ? "FNL_FAULT" : strerror(errno));
		hs->lease_said = true;
		return -1;
	}
	return (int)cl.fd;
}

/* The display path's driver flips onto a display it held across a stint of
 * the copy path with no mode set: its connector is still the one it lit
 * (Mesa's wsi_display_connector::active). So it is handed back only where
 * the output is on the CRTC it leased, at the timing of the selection it
 * showed -- not after a squeeze's or a computer's timing, which only the
 * copy path sets, nor after the console took the output meanwhile. */
bool kms_lease_shows(App *a, int sel)
{
	const struct BackendState *p      = a->backend_state;
	const struct BackendHostState *hs = p->host;
	const int out = KMS_SEL_OUT(sel), m = KMS_SEL_MODE(sel);
	if (out < 0 || out >= (int)fnl_atomic_load_u32(&hs->output_count))
		return false;
	const KmsOutput *o  = &hs->outputs[out];
	const uint32_t crtc = connector_live_crtc(hs->card_fd, o);
	if (!crtc || crtc != p->lease_crtc || m >= o->mode_count)
		return false;
	const struct drm_mode_modeinfo *mode = &o->modes[m];
	if (p->set_src_w && (p->set_src_w != mode->hdisplay ||
						 p->set_src_h != mode->vdisplay))
		return false; /* squeezed, which the plane still is */
	return crtc_timing_same(hs->card_fd, crtc, mode);
}

/* A mode's refresh as Mesa's display path gives it to Vulkan, in mHz
 * (wsi_display_mode_refresh()): from the timing, rounded, with no account of
 * interlace or a doubled scan, so 1080i60 is 30 Hz there, as 1080p30 is. */
static unsigned int vk_refresh_mhz(const struct drm_mode_modeinfo *m)
{
	const double total = (double)m->htotal * (double)m->vtotal *
						 (double)(m->vscan > 1 ? m->vscan : 1);
	if (total <= 0.0)
		return 0;
	const double hz = (double)m->clock * 1000.0 / total;
	return hz * 1000.0 + 0.5 < 4294967295.0
			   ? (unsigned int)(hz * 1000.0 + 0.5)
			   : 0u;
}

/* The display lists the connector's modes in the order its probe met them,
 * one of any repeated (wsi_display_get_mode()), which is the kernel's, the
 * interlaced among them: the kernel sorts 1080i60 before 1080p30, and a
 * refresh alike would choose the interlaced one for a progressive
 * selection. Read without a probe; the display's own read was one. */
int kms_vk_mode_rank(const App *a, int sel, unsigned int *vk_mhz)
{
	const struct BackendState *p         = a->backend_state;
	const struct drm_mode_modeinfo *want = kms_sel_mode(p, sel);
	*vk_mhz = vk_refresh_mhz(want);
	Connector c;
	if (!connector_read(p->host->card_fd, kms_connector(p, sel), &c, false))
		return -1;
	/* No list is no mode, whatever the count: connector_read() leaves none
	 * only for a count of 0, which the analyzer does not follow. */
	const uint32_t nm = c.modes ? c.info.count_modes : 0;
	int rank = -1, seen = 0;
	for (uint32_t i = 0; i < nm && rank < 0; i++) {
		const struct drm_mode_modeinfo *m = &c.modes[i];
		if (m->hdisplay != want->hdisplay || m->vdisplay != want->vdisplay ||
			vk_refresh_mhz(m) != *vk_mhz)
			continue;
		bool repeat = false;
		for (uint32_t j = 0; j < i && !repeat; j++)
			repeat = timing_eq(&c.modes[j], m);
		if (repeat)
			continue;
		if (timing_eq(m, want))
			rank = seen;
		seen++;
	}
	free(c.modes);
	return rank;
}

void kms_scan_quiet(App *a, bool on)
{
	a->backend_state->set_quiet = on;
}

bool kms_scan_quiet_owed(const App *a)
{
	return a->backend_state->set_quiet;
}

bool kms_display_hdr(const App *a, unsigned *max_lum)
{
	const struct BackendState *p = a->backend_state;
	const KmsOutput *o           = kms_out(p, kms_sel_to_show(p));
	const uint32_t hdr           = fnl_atomic_load_u32(&o->hdr);
	if (max_lum)
		*max_lum = hdr & ~KMS_HDR_OK;
	return (hdr & KMS_HDR_OK) != 0;
}

/* ---- the mode and the output -----------------------------------------------
 *
 * The window is a mode of an output, and the two are chosen together, as
 * one selection (KMS_SEL). The pump adopts it, hands it to the render
 * thread (sel_want), asks for the surface to be made again -- a display
 * surface names its mode and its display -- and only then publishes the
 * size; app_surface_remake() says why that order. A selection that would
 * not show is marked by the render thread, which goes back to the last that
 * did and wakes the pump to say so. DESIGN *KMS: no window server*. */

/* A bit set, or cleared, in a word the other thread does the other to: the
 * render thread alone sets and the pump alone clears, so whichever finds the
 * bit its way is the only one to change it, and an add of the bit carries
 * nowhere. */
static void refused_set(FnlAtomicU32 *m, int bit)
{
	if (!((fnl_atomic_load_u32(m) >> bit) & 1u))
		(void)fnl_atomic_add_u32(m, 1u << bit);
}

static void refused_clear(FnlAtomicU32 *m, int bit)
{
	if ((fnl_atomic_load_u32(m) >> bit) & 1u)
		(void)fnl_atomic_add_u32(m, 0u - (1u << bit));
}

/* [render] */
void kms_sel_refused(App *a, int sel, bool whole)
{
	struct BackendState *p = a->backend_state;
	if (whole)
		refused_set(&p->outputs_refused, KMS_SEL_OUT(sel));
	else
		refused_set(&p->modes_refused[KMS_SEL_OUT(sel)], KMS_SEL_MODE(sel));
	loop_wake(&p->host->wake);
}

void kms_sel_shown(App *a, int sel)
{
	fnl_atomic_store_u32(&a->backend_state->sel_good, (uint32_t)sel);
}

/* The longest EDID read: 256 blocks, the most a base block's count and
 * HF-EEODB's can name, at 128 bytes. */
#define KMS_EDID_MAX (256u * 128u)

static unsigned char *edid_blob(int fd, uint32_t blob, size_t *len);

/* The connector's EDID as its property blob holds it, in a block of its own
 * length the caller frees, `*len` long; NULL where there is none. Its length
 * and not a buffer's: the kernel copies a blob only into one of exactly its
 * length, so an EDID past a fixed buffer -- a DisplayID extension or
 * HF-EEODB's past eight blocks -- would read as none at all. */
static unsigned char *edid_read(int fd, const KmsOutput *o, size_t *len)
{
	*len = 0;
	const uint32_t want = o->prop[KMS_PROP_EDID];
	if (!want)
		return NULL;
	uint32_t ids[64];
	/* 64-bit, as the kernel writes them, whatever the word is here. */
	uint64_t values[64];
	struct drm_mode_obj_get_properties gp = {
		.props_ptr       = kms_ptr(ids),
		.prop_values_ptr = kms_ptr(values),
		.count_props     = 64,
		.obj_id          = o->connector_id,
		.obj_type        = DRM_MODE_OBJECT_CONNECTOR,
	};
	if (drm_ioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &gp) < 0)
		return NULL;
	const uint32_t n = gp.count_props < 64 ? gp.count_props : 64;
	uint32_t blob    = 0;
	for (uint32_t i = 0; i < n && !blob; i++)
		if (ids[i] == want)
			blob = (uint32_t)values[i];
	if (!blob)
		return NULL;
	return edid_blob(fd, blob, len);
}

/* Property blob `blob`, an EDID's, as edid_read() returns it. Asked twice:
 * first for the length, which the kernel writes back whatever was given,
 * then with a block of that length to copy into. */
static unsigned char *edid_blob(int fd, uint32_t blob, size_t *len)
{
	*len = 0;
	struct drm_mode_get_blob gb = { .blob_id = blob };
	if (drm_ioctl(fd, DRM_IOCTL_MODE_GETPROPBLOB, &gb) < 0 || gb.length == 0 ||
		gb.length > KMS_EDID_MAX)
		return NULL;
	const uint32_t got  = gb.length;
	unsigned char *edid = malloc(got);
	if (!edid)
		return NULL;
	gb.data = kms_ptr(edid);
	if (drm_ioctl(fd, DRM_IOCTL_MODE_GETPROPBLOB, &gb) < 0 ||
		gb.length != got) {
		free(edid);
		return NULL;
	}
	*len = got;
	return edid;
}

/* Where a CTA-861 extension's data blocks end. Its byte 2 says: the detailed
 * timings' offset, 4 where there are no data blocks and 0 where there is
 * neither. 0, and an offset the block cannot hold, are taken as 4, no data
 * blocks, as the kernel reads them (cea_db_collection_size()): walked as
 * though the whole block held data blocks, its padding and its timings would
 * be read for an HDR or a video capability block. A block that runs past the
 * end is no block either (the walks' bound). */
static int cta_blocks_end(const unsigned char *x)
{
	return x[2] >= 4 && x[2] <= 127 ? x[2] : 4;
}

/* The HDR static metadata block of the EDID's CTA-861 extension, where it
 * has one: whether ST 2084 is among its EOTFs, and its desired-content peak
 * in cd/m² (0 where it names none). */
static bool edid_hdr_ok(const unsigned char *e, size_t n, unsigned *max_lum)
{
	if (n < 128 || e[0] != 0x00 || e[1] != 0xff || e[2] != 0xff ||
		e[3] != 0xff || e[4] != 0xff || e[5] != 0xff || e[6] != 0xff ||
		e[7] != 0x00)
		return false;
	/* Every block the blob holds, not e[126]: an HDMI 2.1 sink with more
	 * than one extension says 1 there for older sources and the rest in its
	 * EEODB, which the kernel reads and hands over whole (edid_read()). */
	const int ext = (int)(n / 128u) - 1;
	for (int b = 1; b <= ext; b++) {
		const unsigned char *x = e + (size_t)b * 128u;
		if (x[0] != 0x02) /* a CTA-861 extension block */
			continue;
		const int dtd = cta_blocks_end(x);
		int i         = 4;
		while (i + 1 < dtd) {
			const int tag = x[i] >> 5, len = x[i] & 0x1f;
			const unsigned char *p = x + i + 1;
			if (i + 1 + len > dtd)
				break;
			if (tag == 7 && len >= 2 && p[0] == 0x06) {
				/* Extended tag 6, HDR static metadata: p[1]'s EOTF
				 * flags carry ST 2084 at bit 2, and p[3], where it is
				 * given, the desired content's peak, coded as
				 * 50 * 2^(p[3] / 32) cd/m². */
				if (!(p[1] & 0x04))
					return false;
				if (len >= 4 && p[3])
					*max_lum =
						(unsigned)(50.0 * exp2((double)p[3] / 32.0) + 0.5);
				return true;
			}
			i += 1 + len;
		}
	}
	return false;
}

/* ---- what a monitor does with a mode besides showing it ----------------- */

/* The progressive TV timings of CTA-861 a monitor that overscans shows
 * larger than its panel, by active and total size: a computer's mode of one
 * of these sizes has another total, and is not taken for one. */
static const struct {
	uint16_t w, h, htotal, vtotal;
} TV_TIMINGS[] = {
	/* VGA's 640x480 at 60 Hz is CTA-861's first video format to the pixel,
	 * and a monitor that knows it by its table takes it for video: the
	 * Samsung here overscans it at 60 and 59.94 Hz. */
	{  640,  480,  800,  525 },
	{  720,  480,  858,  525 }, /* 480p */
	{ 1440,  480, 1716,  525 },
	{  720,  576,  864,  625 }, /* 576p */
	{ 1440,  576, 1728,  625 },
	{ 1280,  720, 1650,  750 }, /* 720p at 60 and 30 Hz */
	{ 1280,  720, 1980,  750 }, /* at 50 */
	{ 1280,  720, 3300,  750 }, /* at 24 */
	{ 1280,  720, 3960,  750 }, /* at 25 */
	{ 1920, 1080, 2200, 1125 }, /* 1080p at 60 and 30 Hz */
	{ 1920, 1080, 2640, 1125 }, /* at 50 and 25 */
	{ 1920, 1080, 2750, 1125 }, /* at 24 */
	{ 3840, 2160, 4400, 2250 }, /* 2160p at 60 and 30 Hz */
	{ 3840, 2160, 5280, 2250 }, /* at 50 and 25 */
	{ 3840, 2160, 5500, 2250 }, /* at 24 */
	{ 4096, 2160, 4400, 2250 },
	{ 4096, 2160, 5280, 2250 },
	{ 4096, 2160, 5500, 2250 },
};

static bool tv_timing(const struct drm_mode_modeinfo *m)
{
	if (m->flags & MODE_SKIPPED)
		return false;
	for (size_t i = 0; i < sizeof TV_TIMINGS / sizeof TV_TIMINGS[0]; i++)
		if (m->hdisplay == TV_TIMINGS[i].w && m->vdisplay == TV_TIMINGS[i].h &&
			m->htotal == TV_TIMINGS[i].htotal &&
			m->vtotal == TV_TIMINGS[i].vtotal)
			return true;
	return false;
}

/* What the EDID says of scanning: whether a CTA-861 sink overscans the TV
 * timings -- its video capability block does not say it underscans them
 * (S_CE 2), or it has no such block, which is the Samsung SyncMaster's
 * case here -- and whether it shows a computer's timing unscaled, which it
 * does unless that block says it overscans those too (S_IT 1). And the
 * range-limits descriptor's bounds, zero where there is none. */
typedef struct {
	bool     tv_overscan, it_underscan;
	unsigned vmin, vmax, hmin, hmax; /* Hz, kHz */
	uint32_t clock_khz;
} EdidScan;

static void edid_scan(const unsigned char *e, size_t n, EdidScan *s)
{
	memset(s, 0, sizeof *s);
	if (n < 128 || e[0] != 0x00 || e[1] != 0xff || e[2] != 0xff ||
		e[3] != 0xff || e[4] != 0xff || e[5] != 0xff || e[6] != 0xff ||
		e[7] != 0x00)
		return;
	/* The range limits: a display descriptor of tag 0xfd. EDID 1.4's offset
	 * flags add 255 to a maximum (and with it to the minimum). */
	for (size_t d = 54; d + 18 <= 126; d += 18) {
		const unsigned char *x = e + d;
		if (x[0] || x[1] || x[2] || x[3] != 0xfd)
			continue;
		const unsigned f = x[4];
		s->vmin      = x[5] + ((f & 3u) == 3u ? 255u : 0u);
		s->vmax      = x[6] + ((f & 2u) ? 255u : 0u);
		s->hmin      = x[7] + ((f & 12u) == 12u ? 255u : 0u);
		s->hmax      = x[8] + ((f & 8u) ? 255u : 0u);
		s->clock_khz = (uint32_t)x[9] * 10000u;
		break;
	}
	bool cta = false, vcdb = false;
	unsigned s_ce = 0, s_it = 0;
	const int ext = (int)(n / 128u) - 1; /* as edid_hdr_ok() walks */
	for (int b = 1; b <= ext; b++) {
		const unsigned char *x = e + (size_t)b * 128u;
		if (x[0] != 0x02)
			continue;
		cta           = true;
		const int dtd = cta_blocks_end(x);
		int i         = 4;
		while (i + 1 < dtd) {
			const int tag = x[i] >> 5, len = x[i] & 0x1f;
			const unsigned char *p = x + i + 1;
			if (i + 1 + len > dtd)
				break;
			/* Extended tag 0, the video capability block: S_CE in bits
			 * 1:0, S_IT in 3:2 -- 1 always overscanned, 2 always
			 * underscanned, 3 either, 0 not said. */
			if (tag == 7 && len >= 2 && p[0] == 0x00) {
				vcdb = true;
				s_ce = p[1] & 3u;
				s_it = (p[1] >> 2) & 3u;
			}
			i += 1 + len;
		}
	}
	s->tv_overscan  = cta && (!vcdb || s_ce != 2u);
	s->it_underscan = !vcdb || s_it != 1u;
}

/* A computer's timing for TV timing `tv`'s size and refresh: VESA's
 * Coordinated Video Timings with reduced blanking, the first version's
 * blanking -- 160 pixels a line, at least 460 us a frame -- and its pixel
 * clock to the kilohertz, the second version's step, so the refresh is the
 * TV timing's to a millihertz or two. The frame is then given blank lines
 * until it has `lines_pct` percent of the TV timing's: a monitor knows a TV
 * signal by its line rate at its refresh, within a tolerance of its own,
 * and the reduced blank alone leaves the line rate a percent or two under
 * the TV timing's, inside it (DESIGN *KMS: no window server*). False for a
 * width CVT does not take, one that is no multiple of 8. */
static bool cvt_rb(const struct drm_mode_modeinfo *tv, unsigned lines_pct,
				   struct drm_mode_modeinfo *out)
{
	const unsigned w = tv->hdisplay, h = tv->vdisplay;
	const unsigned mhz = kms_refresh_mhz(tv);
	if (!w || !h || w % 8u || !mhz)
		return false;
	/* The vertical sync's width names the shape. */
	unsigned vsync = 10;
	if (w * 3u == h * 4u)
		vsync = 4;
	else if (w * 9u == h * 16u)
		vsync = 5;
	else if (w * 10u == h * 16u)
		vsync = 6;
	else if (w * 4u == h * 5u || w * 9u == h * 15u)
		vsync = 7;
	/* The blank in whole lines, the line's time estimated from the frame's
	 * less the blank; never less than the front porch of 3, the sync and a
	 * back porch of 6. */
	const double frame_us = 1e9 / (double)mhz;
	const double line_us  = (frame_us - 460.0) / (double)h;
	/* A blank of a frame's lines or more is no timing: refused before the
	 * conversion, which a line too short to count would overflow. */
	if (!(line_us > 0.0) || 460.0 / line_us >= (double)UINT16_MAX)
		return false;
	unsigned vbi = (unsigned)(460.0 / line_us) + 1u;
	if (vbi < 3u + vsync + 6u)
		vbi = 3u + vsync + 6u;
	const unsigned more = (unsigned)(((uint64_t)tv->vtotal * lines_pct +
									  50u) / 100u);
	if (h + vbi < more)
		vbi = more - h;
	const unsigned htotal = w + 160u, vtotal = h + vbi;
	const uint64_t clock =
		((uint64_t)htotal * vtotal * mhz + 500000u) / 1000000u;
	if (!clock || clock > UINT32_MAX || htotal > UINT16_MAX ||
		vtotal > UINT16_MAX)
		return false;
	memset(out, 0, sizeof *out);
	out->clock       = (uint32_t)clock;
	out->hdisplay    = (uint16_t)w;
	out->hsync_start = (uint16_t)(w + 48u);
	out->hsync_end   = (uint16_t)(w + 80u);
	out->htotal      = (uint16_t)htotal;
	out->vdisplay    = (uint16_t)h;
	out->vsync_start = (uint16_t)(h + 3u);
	out->vsync_end   = (uint16_t)(h + 3u + vsync);
	out->vtotal      = (uint16_t)vtotal;
	out->vrefresh    = (mhz + 500u) / 1000u;
	out->flags       = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_NVSYNC;
	out->type        = DRM_MODE_TYPE_USERDEF;
	snprintf(out->name, sizeof out->name, "%ux%u", w, h);
	return true;
}

/* Whether timing `m` is inside the EDID's range limits, a bound it does not
 * give passing: the refresh and the line rate within half a unit, the
 * clock at most the maximum. */
static bool edid_in_range(const EdidScan *s, const struct drm_mode_modeinfo *m)
{
	const unsigned mhz = kms_refresh_mhz(m);
	const double hz    = (double)mhz / 1000.0;
	const double khz   = m->htotal ? (double)m->clock / m->htotal : 0.0;
	if (s->vmax && (hz < s->vmin - 0.5 || hz > s->vmax + 0.5))
		return false;
	if (s->hmax && (khz < s->hmin - 0.5 || khz > s->hmax + 0.5))
		return false;
	return !s->clock_khz || m->clock <= s->clock_khz;
}

/* Whether timing `m` asks no more of the monitor than one of its own
 * modes does: a line rate and a pixel clock each no higher than the
 * highest it lists. The range limits are not always there, and not always
 * true where they are; a rate the monitor names is one it locks to. */
static bool listed_rates_cover(const KmsOutput *o,
							   const struct drm_mode_modeinfo *m)
{
	bool line = false, clock = false;
	for (int i = 0; i < o->mode_count && !(line && clock); i++) {
		const struct drm_mode_modeinfo *l = &o->modes[i];
		if (!l->htotal)
			continue;
		/* m->clock / m->htotal <= l->clock / l->htotal, in integers. */
		line  = line || (uint64_t)m->clock * l->htotal <=
							(uint64_t)l->clock * m->htotal;
		clock = clock || m->clock <= l->clock;
	}
	return line && clock;
}

/* A TV mode at least this share of the panel's height, in percent, gets no
 * blank lines beyond the reduced blank's own (output_fit_probe()). */
#define KMS_TALL_PCT 85u

/* The output's modes as FnlAspect and FnlOverscan read them (KmsOutput's
 * masks): the shape of each against the preferred mode's, and on an HDMI
 * sink that overscans the TV timings, which of its modes are those and the
 * computer's timing for each. DisplayPort sinks are left alone: none here
 * overscans, and the EDID a DP monitor sends is often a TV's in part. */
static void output_fit_probe(KmsOutput *o, const unsigned char *edid,
							 size_t n, uint32_t type, bool vrr)
{
	o->shape_off = o->tv_timed = o->pc_ok = o->rate_off = 0;
	if (o->mode_count <= 0)
		return;
	const struct drm_mode_modeinfo *pm = &o->modes[o->mode_pref];
	EdidScan s;
	edid_scan(edid, n, &s);
	/* The panel's own rates (FnlRates): the preferred mode's within 1 % --
	 * 59.94 Hz and 60.32 beside 59.95 are one panel rate, which a monitor
	 * locks to -- or, where the connector says the refresh may vary, the
	 * EDID's vertical range, which is the one the kernel varies it in. The
	 * Samsung here tears at 75 Hz on its 60 Hz panel; nothing it sends says
	 * so, and nothing a monitor sends says the panel follows a fixed rate
	 * other than this. */
	const unsigned pmhz = kms_refresh_mhz(pm);
	const bool ranged   = vrr && s.vmin && s.vmax;
	for (int i = 0; i < o->mode_count; i++) {
		const unsigned mhz = kms_refresh_mhz(&o->modes[i]);
		const bool off =
			ranged ? mhz + 500u < s.vmin * 1000u || mhz > s.vmax * 1000u + 500u
				   : (mhz > pmhz ? mhz - pmhz : pmhz - mhz) * 100u > pmhz;
		if (i != o->mode_pref && pmhz && off)
			o->rate_off |= 1u << i;
	}
	const bool hdmi = type == DRM_MODE_CONNECTOR_HDMIA ||
					  type == DRM_MODE_CONNECTOR_HDMIB;
	for (int i = 0; i < o->mode_count; i++) {
		if (i == o->mode_pref)
			continue;
		const struct drm_mode_modeinfo *m = &o->modes[i];
		/* Of another shape where the frame grown to the panel's would be
		 * another size, as kms_sel_frame() rounds it: 1366x768 on a 1080p
		 * panel is that panel's shape to the pixel. */
		const uint64_t mw = m->hdisplay, mh = m->vdisplay;
		const uint64_t pw = pm->hdisplay, ph = pm->vdisplay;
		if (pw && ph &&
			(mw * ph < mh * pw ? (mh * pw + ph / 2u) / ph != mw
							   : (mw * ph + pw / 2u) / pw != mh))
			o->shape_off |= 1u << i;
		if (!hdmi || !s.tv_overscan || !tv_timing(m))
			continue;
		o->tv_timed |= 1u << i;
		if (!s.it_underscan)
			continue;
		/* The most blank lines the monitor's limits allow: on the Samsung
		 * here 720p60 is shown as a computer's at 3 % more lines than the
		 * TV timing's, 576p50 at 6 % and 480p60 at 30 %, and none of
		 * them at the reduced blank alone. A mode nearly the panel's
		 * height takes the reduced blank and nothing more: 1080p60 on its
		 * 1200 lines was shown whole at 1111 lines in all and as noise at
		 * 1193 and 1294, each of which it called a computer's signal over
		 * DDC/CI, where 720p60 at 975, 130 %, is whole. One monitor's
		 * rule, from the one monitor here that overscans. */
		static const unsigned LINES_PCT[] = { 130, 115, 106, 103, 100 };
		static const unsigned TALL_PCT[]  = { 0 };
		const bool tall = (uint64_t)m->vdisplay * 100u >= ph * KMS_TALL_PCT;
		const unsigned *pct = tall ? TALL_PCT : LINES_PCT;
		const size_t npct   = tall ? sizeof TALL_PCT / sizeof TALL_PCT[0]
								   : sizeof LINES_PCT / sizeof LINES_PCT[0];
		for (size_t k = 0; k < npct; k++)
			if (cvt_rb(m, pct[k], &o->pc[i]) &&
				edid_in_range(&s, &o->pc[i]) &&
				listed_rates_cover(o, &o->pc[i])) {
				o->pc_ok |= 1u << i;
				break;
			}
	}
}

/* The EDID's identity, KmsOutput::edid_id: FNV-1a over its bytes, 0 for
 * none, and never 0 for one. */
static uint64_t edid_hash(const unsigned char *e, size_t n)
{
	if (!e || !n)
		return 0;
	uint64_t h = 0xcbf29ce484222325u;
	for (size_t i = 0; i < n; i++)
		h = (h ^ e[i]) * 0x100000001b3u;
	return h ? h : 1;
}

/* Whether this output can scan out PQ, as KmsOutput::hdr has it: its EDID
 * says so, and the connector has the HDR_OUTPUT_METADATA property to say
 * what is shown in it. */
static uint32_t output_hdr(const KmsOutput *o, const unsigned char *edid,
						   size_t n)
{
	unsigned peak = 0;
	if (!o->prop[KMS_PROP_HDR] || !edid_hdr_ok(edid, n, &peak))
		return 0;
	return KMS_HDR_OK | peak;
}

/* That, and what it does with its modes besides showing them
 * (output_fit_probe()). */
static void output_edid_probe(int fd, KmsOutput *o, uint32_t type)
{
	static const unsigned char NONE[128];
	size_t n                  = 0;
	unsigned char *read       = edid_read(fd, o, &n);
	const unsigned char *edid = read ? read : NONE;
	o->edid_id     = edid_hash(read, n);
	o->edid_blocks = (uint32_t)(n / 128u);
	fnl_atomic_store_u32(&o->hdr, output_hdr(o, edid, n));
	output_fit_probe(o, edid, n, type,
					 connector_prop_on(fd, o, KMS_PROP_VRR));
	free(read);
}

/* [main] A probed monitor with the modes slot `s` has, asked again what it
 * says of HDR: switched in its own menu, that is another EDID and need not
 * be other modes. True where the slot now says otherwise. The probe read the
 * EDID; this is the kernel's copy of it, three ioctls.
 *
 * One of fewer blocks than the slot has seen is believed where it still says
 * so KMS_AWAY_S on (hdr_short). A monitor waking gives an EDID whose
 * extension does not read, and the kernel takes that block out and puts the
 * count and the checksum right, so that it looks like the whole EDID of a
 * monitor with no HDR; one that drops a block with its HDR looks the same,
 * and goes on doing so. */
static bool output_hdr_look(struct BackendHostState *hs, int s, double now)
{
	KmsOutput *o        = &hs->outputs[s];
	const uint32_t bit  = 1u << s;
	const uint32_t was  = fnl_atomic_load_u32(&o->hdr);
	size_t n            = 0;
	unsigned char *edid = edid_read(hs->card_fd, o, &n);
	if (!edid)
		return false;
	const uint32_t blocks = (uint32_t)(n / 128u);
	const uint32_t says   = output_hdr(o, edid, n);
	const uint64_t id     = edid_hash(edid, n);
	free(edid);
	if (blocks < o->edid_blocks) {
		if (says == was) {
			hs->hdr_short &= ~bit;
			return false;
		}
		if (!(hs->hdr_short & bit)) {
			hs->hdr_short |= bit;
			hs->hdr_ask[s] = now + KMS_AWAY_S;
		}
		if (now < hs->hdr_ask[s])
			return false;
	}
	hs->hdr_short &= ~bit;
	o->edid_id     = id;
	o->edid_blocks = blocks;
	if (says == was)
		return false;
	fnl_atomic_store_u32(&o->hdr, says);
	if (says & KMS_HDR_OK)
		fnl_log(FNL_LOG_INFO, "KMS: %s takes HDR now, %u cd/m²", o->name,
				output_peak(o));
	else
		fnl_log(FNL_LOG_INFO, "KMS: %s takes no HDR now", o->name);
	return true;
}

/* Whether `crtc` scans out nothing or one of this window's pairs. The pump
 * gives an output up as soon as the window leaves it, and the render thread
 * darkens it a frame later; a CRTC another window has set its mode on in
 * between shows that window's framebuffer, and is not ours to unbind. The
 * caller holds crtc_lock. */
static bool scan_shows_ours(const struct BackendState *p, uint32_t crtc)
{
	struct drm_mode_crtc c = { .crtc_id = crtc };
	if (drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_GETCRTC, &c) < 0)
		return false;
	if (!c.fb_id)
		return true;
	const KmsScan *pairs[2 + KMS_PARKED] = { &p->scan, &p->scan_old };
	for (int i = 0; i < KMS_PARKED; i++)
		pairs[2 + i] = &p->scan_parked[i];
	for (int i = 0; i < 2 + KMS_PARKED; i++)
		if (scan_has_fb(pairs[i], c.fb_id))
			return true;
	return false;
}

/* The console the open found on output `out` (crtcs_save()), where it can
 * be put back as the window leaves that output: its framebuffer and mode,
 * on the CRTC that drives the output now, or -- on the copy path, which
 * chooses its CRTCs itself -- on one no other output holds. NULL where the
 * open found the output dark, or its CRTC is the one the window now shows
 * on. The display path keeps the connector on the CRTC it has: Mesa's WSI
 * takes the bound CRTC next time with the plane it chose the first
 * (kms_output_off()). */
static const KmsCrtcSaved *console_for(const struct BackendHostState *hs,
									   int out, uint32_t crtc, uint32_t keep,
									   bool unbind)
{
	for (int i = 0; i < hs->saved_count; i++) {
		const KmsCrtcSaved *s = &hs->saved[i];
		if (s->connector_id != hs->outputs[out].connector_id)
			continue;
		if (!s->fb_id || !s->mode_valid || s->crtc_id == keep)
			return NULL;
		if (s->crtc_id == crtc)
			return s;
		if (!unbind)
			return NULL;
		/* Nor one another window has chosen and waits to set (set_join()),
		 * dark still, as scan_crtc_pick() counts it. The caller holds
		 * crtc_lock, which the list is under. */
		for (int k = 0; k < hs->set_join_n; k++)
			if (hs->set_joins[k]->part.crtc == s->crtc_id)
				return NULL;
		const uint32_t n = fnl_atomic_load_u32(&hs->output_count);
		for (uint32_t j = 0; j < n && j < KMS_MAX_OUTPUTS; j++)
			if ((int)j != out && hs->outputs[j].connector_id &&
				connector_live_crtc(hs->card_fd, &hs->outputs[j]) ==
					s->crtc_id)
				return NULL;
		return s;
	}
	return NULL;
}

/* Whether the card has a CRTC for every output it lists: where it has
 * fewer, the console kept on an output left would hold the CRTC the output
 * now shown wants (scan_crtc_pick()). */
static bool crtcs_spare(const struct BackendHostState *hs)
{
	/* A slot is never given back, so each monitor seen has one: those gone
	 * want no CRTC. */
	const uint32_t n    = fnl_atomic_load_u32(&hs->output_count);
	const uint32_t gone = fnl_atomic_load_u32(&hs->outputs_gone);
	uint32_t live = 0;
	for (uint32_t s = 0; s < n && s < KMS_MAX_OUTPUTS; s++)
		live += !((gone >> s) & 1u);
	return hs->crtc_count == 0 || live <= hs->crtc_count;
}

/* [render] Put the console back on the output `s` had it on, off CRTC `crtc`
 * that the window drove it with and that `conns` are still on: false, with
 * nothing changed but that CRTC perhaps unbound, where the kernel would not.
 * The commit takes the cursor plane of the console's CRTC off, which shows the
 * window's pointer where that CRTC was the window's; the pump sets the pointer
 * on the CRTC it finds next. The output's connector alone, where the open
 * found a console cloned onto two (KmsCrtcSaved::conns): the other may be
 * another window's output now, which crtcs_restore(), the last window's, need
 * not mind. */
static bool console_put_back(struct BackendHostState *hs, const KmsCrtcSaved *s,
							 uint32_t crtc, const uint32_t *conns, int nconn)
{
	if (hs->atomic) {
		/* A connector moved off a CRTC that stays lit leaves it lit with no
		 * connector, which the kernel refuses: that CRTC goes first. */
		if (s->crtc_id != crtc &&
			!kms_atomic_unbind(hs->atomic, crtc, conns, nconn))
			return false;
		if (kms_atomic_set(hs->atomic, s->connector_id, s->crtc_id, &s->mode,
						   s->fb_id, KMS_COMMIT_WAIT | KMS_COMMIT_NO_CURSOR))
			return true;
	}
	/* The legacy set: the kernel's helper switches off a CRTC the connector
	 * leaves empty. */
	struct drm_mode_crtc set = {
		.set_connectors_ptr = kms_ptr((void *)&s->connector_id),
		.count_connectors   = 1,
		.crtc_id            = s->crtc_id,
		.fb_id              = s->fb_id,
		.mode_valid         = 1,
		.mode               = s->mode,
	};
	return drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_SETCRTC, &set) == 0;
}

/* [crtc_lock held] Every connector the kernel still has on `crtc`, into
 * `conns`, not only one output's: a commit that switches a CRTC off while
 * any connector is still on it is refused (EINVAL,
 * drm_atomic_helper_check_modeset), and Mesa's WSI leaves a connector bound
 * as the window takes another's mode. */
static int crtc_connectors(const struct BackendHostState *hs, uint32_t crtc,
						   uint32_t conns[KMS_MAX_OUTPUTS])
{
	int nconn = 0;
	const uint32_t nout = fnl_atomic_load_u32(&hs->output_count);
	for (uint32_t i = 0; i < nout && i < KMS_MAX_OUTPUTS; i++)
		if (hs->outputs[i].connector_id &&
			connector_live_crtc(hs->card_fd, &hs->outputs[i]) == crtc)
			conns[nconn++] = hs->outputs[i].connector_id;
	return nconn;
}

/* [crtc_lock held] The console back on output `out`, off `crtc`, where
 * console_for() finds it and the kernel takes it: said either way, and
 * false where the output is the caller's to darken. `conns` are the
 * connectors on `crtc` (crtc_connectors()), which a darkening after wants
 * as well, read once for both. */
static bool output_console_back(struct BackendHostState *hs, int out,
								uint32_t crtc, uint32_t keep, bool unbind,
								const uint32_t *conns, int nconn)
{
	const KmsCrtcSaved *con =
		FNL_FAULT("kms-console-back") || !crtcs_spare(hs)
			? NULL : console_for(hs, out, crtc, keep, unbind);
	if (con && console_put_back(hs, con, crtc, conns, nconn)) {
		fnl_log(FNL_LOG_INFO, "KMS: %s back to the console",
				hs->outputs[out].name);
		return true;
	}
	if (con)
		fnl_log(FNL_LOG_WARN, "KMS: the console would not come back on %s "
				"(%s); dark instead", hs->outputs[out].name, strerror(errno));
	return false;
}

/* [render] An output the window left shows the console again, as the open
 * found it, so the monitor keeps a picture and the console its place there
 * (console_for()); where the open found it dark, or the console will not
 * come back, the CRTC driving it goes dark, so the monitor says it has no
 * picture rather than holding the last frame, and the CRTC is free for the
 * output now shown. Neither where that output is driven by it already.
 * Asked of the kernel, not read from the open's guess: Vulkan's driver
 * picks the CRTC for a display it sets.
 *
 * `unbind`: the CRTC switched off, which also lets the connector go from it
 * -- the copy path's, which chooses its CRTCs itself. Otherwise the
 * connector's DPMS off: the CRTC inactive, no signal, and the connector
 * still bound to it. The display path wants that, since Vulkan's driver
 * takes a connector's bound CRTC next time and keeps the primary plane it
 * chose the first time: Mesa's wsi_display_select_plane() returns the one
 * it cached whatever CRTC it now has (26.2.4, and main), and a connector
 * left unbound got the first free CRTC beside the old one's plane, which
 * the kernel refuses ("Invalid CRTC for plane"), every swapchain after. */
void kms_output_off(App *a, int out, int shown, bool unbind)
{
	struct BackendState *p   = a->backend_state;
	struct BackendHostState *hs = p->host;
	fnl_mutex_lock(&hs->crtc_lock);
	/* The colour statement first, whatever is done with the CRTC: the
	 * console would be shown under it, and on the display path, which makes
	 * no set of the backend's to take it away, for the rest of the run --
	 * the window's own frames too, where the monitor changed on the one
	 * connector. */
	if (p->hdr_set && p->hdr_out == out)
		scan_hdr_clear(a, 0);
	const uint32_t crtc = connector_live_crtc(hs->card_fd, &hs->outputs[out]);
	const uint32_t keep =
		connector_live_crtc(hs->card_fd, kms_out(p, shown));
	if (!crtc || crtc == keep || (unbind && !scan_shows_ours(p, crtc))) {
		fnl_mutex_unlock(&hs->crtc_lock);
		return;
	}
	uint32_t conns[KMS_MAX_OUTPUTS];
	const int nconn = crtc_connectors(hs, crtc, conns);
	if (output_console_back(hs, out, crtc, keep, unbind, conns, nconn)) {
		fnl_mutex_unlock(&hs->crtc_lock);
		return;
	}
	int r;
	if (unbind) {
		if (hs->atomic &&
			kms_atomic_unbind(hs->atomic, crtc, conns, nconn))
			r = 0;
		else {
			struct drm_mode_crtc off = { .crtc_id = crtc };
			r = drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_SETCRTC, &off);
		}
	} else {
		struct drm_mode_obj_set_property dpms = {
			.value    = DRM_MODE_DPMS_OFF,
			.prop_id  = hs->outputs[out].prop[KMS_PROP_DPMS],
			.obj_id   = hs->outputs[out].connector_id,
			.obj_type = DRM_MODE_OBJECT_CONNECTOR,
		};
		r = dpms.prop_id
				? drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_OBJ_SETPROPERTY, &dpms)
				: -1;
	}
	fnl_mutex_unlock(&hs->crtc_lock);
	if (r < 0)
		fnl_log(FNL_LOG_WARN, "KMS: %s would not go dark (%s)",
				hs->outputs[out].name, strerror(errno));
	else
		fnl_log(FNL_LOG_INFO, "KMS: %s dark", hs->outputs[out].name);
}

/* The take-back buffer's picture: the last frame the move read back
 * (App::snap), where there is one, so the output freezes through the gap
 * instead of going dark -- rows to the mode's size, BGRA as the snapshot
 * always is, the rest black -- and black where there is none. Said to the
 * core (App::snap_shown), which lifts the cover again from it after a
 * loss during the lift. */
static void scan_fill(struct BackendState *p, int back,
					  const struct drm_mode_modeinfo *m, App *a)
{
	memset(p->scan.map[back], 0, p->scan.size);
	if (!a->snap_valid || !a->snap_px)
		return;
	const int cw       = a->snap_w < m->hdisplay ? a->snap_w : m->hdisplay;
	const int ch       = a->snap_h < m->vdisplay ? a->snap_h : m->vdisplay;
	const size_t pitch = (size_t)a->snap_w * 4u;
	const bool scan10  = p->scan.fourcc == DRM_FORMAT_XRGB2101010;
	for (int y = 0; y < ch; y++) {
		unsigned char *dst = p->scan.map[back] + (size_t)y * p->scan.pitch;
		const unsigned char *row = a->snap_px + (size_t)y * pitch;
		if (scan10)
			scan_row(dst, row, cw, PIXELS_BGRA8, true);
		else
			memcpy(dst, row, (size_t)cw * 4u);
	}
	fnl_mutex_lock(&a->lock);
	a->snap_shown = true;
	fnl_mutex_unlock(&a->lock);
}

/* Whether `a`'s close gives the console back: the last window's, and only one
 * that joined the host -- a CRTC restored while another window still shows on
 * the card would take that window's output with it. */
static bool gives_console_back(const App *a)
{
	bool joined = false;
	for (const App *w = a->host->windows; w && !joined; w = w->next)
		joined = w == a;
	return joined && app_backend_host((App *)a) &&
		   fnl_atomic_load_u32(&a->host->window_count) == 1;
}

/* [render, crtc_lock held] A frame of the backend's own on `crtc` at mode
 * `m`, selection `sel`'s: the pair kept or made at its size, the last frame
 * read back (scan_fill()), and set, atomically where the card has it. The
 * slot set, or -1 with a line saying why. */
static int scan_take_at(App *a, uint32_t connector, uint32_t crtc,
						const struct drm_mode_modeinfo *m, int sel)
{
	struct BackendState *p = a->backend_state;
	const int w = m->hdisplay, h = m->vdisplay;
	scan_retire(p, w, h, false);
	const uint32_t fourcc = scan_fourcc(a);
	if (!p->scan.map[0] && (!scan_make(p, &p->scan, w, h, 0, fourcc) ||
							!scan_make(p, &p->scan, w, h, 1, fourcc))) {
		scan_free(p, &p->scan);
		fnl_log(FNL_LOG_WARN, "KMS: no buffer to take %s back with at %dx%d "
							  "(%s)",
				kms_name(p, sel), m->hdisplay, m->vdisplay, strerror(errno));
		return -1;
	}
	const int back = p->scan_front == 0 ? 1 : 0;
	scan_fill(p, back, m, a);
	bool took = false;
	if (p->host->atomic)
		took = kms_atomic_set(p->host->atomic, connector, crtc, m,
							  p->scan.fb[back], KMS_COMMIT_WAIT);
	if (!took) {
		struct drm_mode_crtc set = {
			.set_connectors_ptr = kms_ptr((void *)&connector),
			.count_connectors   = 1,
			.crtc_id            = crtc,
			.fb_id              = p->scan.fb[back],
			.mode_valid         = 1,
			.mode               = *m,
		};
		took = drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_SETCRTC, &set) == 0;
	}
	if (!took) {
		fnl_log(FNL_LOG_WARN,
				"KMS: %s could not be taken back from the driver at %dx%d "
				"(%s)",
				kms_name(p, sel), m->hdisplay, m->vdisplay, strerror(errno));
		return -1;
	}
	return back;
}

/* [render, or main at teardown] The output taken back before the driver's
 * swapchain on it goes
 * (VkBridge::scanout_take): a frame of the backend's own -- the last one
 * the move read back, else black (scan_fill()) -- on the CRTC the driver
 * set and at the mode it set, so that the swapchain's framebuffers are on
 * no plane when the driver removes them (scan_free() says what removing a
 * shown one costs). The mode is read off the CRTC rather than taken from
 * the selection, unless the selection shown next is another mode (below):
 * only a mode equal to the one set makes the set a plane update and not a
 * mode set, and the driver's pick of the selection's size may differ from
 * the backend's in its timings. The copy path's next frame finds the pair
 * at its size and sets its own mode from it (scan_set_owed). */
void kms_scanout_take(App *a)
{
	struct BackendState *p = a->backend_state;
	const int sel = p->surf_sel >= 0 ? p->surf_sel : kms_sel_to_show(p);
	const uint32_t connector = kms_connector(p, sel);
	fnl_mutex_lock(&p->host->crtc_lock);
	struct drm_mode_crtc on  = {
		 .crtc_id = connector_live_crtc(p->host->card_fd, kms_out(p, sel)),
	};
	if (!on.crtc_id ||
		drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_GETCRTC, &on) < 0 ||
		!on.mode_valid || !on.fb_id) {
		fnl_mutex_unlock(&p->host->crtc_lock);
		return;
	}
	flip_wait(a, FLIP_WAIT_MS);
	flip_give_up(a);
	/* At the last window's teardown the console's own frame and mode are what
	 * the output gets, here rather than at kms_window_close(): either way the
	 * driver's framebuffer is on no plane when its swapchain goes, and a frame
	 * of the backend's own would be 32 ms of dumb buffers, their clearing and
	 * a blocking commit for a picture nobody sees. Not where the console had
	 * no framebuffer at open (a dark output), which wants one of ours. */
	if (a->tearing_down && crtc_restorable(p, on.crtc_id) &&
		gives_console_back(a)) {
		/* The restore takes the pointer too: the mover stops first, so that
		 * no move of its puts it back. */
		cursor_quiesce(p);
		cursor_mover_stop(p);
		crtcs_restore(p, true);
		p->console_given = true;
		events_drain(a);
		fnl_mutex_unlock(&p->host->crtc_lock);
		return;
	}
	/* The mode it is taken back at: the CRTC's, unless the selection shown
	 * next is another mode of this output. Mesa's display WSI page-flips
	 * onto a connector it has lit and sets a mode only where the flip is
	 * refused, and amdgpu takes a smaller framebuffer's flip: the new mode
	 * was never set, and the frame sat unscaled in the old one's top left
	 * (elitebook: 1920x1080 on its 1920x1200 panel, the bottom rows dark),
	 * where the copy path's own mode set showed it scaled -- the picture
	 * moved at every vsync toggle -- and amdgpu took no cursor move
	 * asynchronously while the plane left the CRTC part uncovered
	 * (cursor_mover()). Set here, the driver's flips land on it. Where the
	 * new mode is refused, the CRTC's. */
	const int next   = kms_sel_to_show(p);
	const bool other = KMS_SEL_OUT(next) == KMS_SEL_OUT(sel) &&
					   !mode_same(kms_sel_mode(p, next), &on.mode);
	int back         = -1, taken = sel;
	if (other) {
		back = scan_take_at(a, connector, on.crtc_id, kms_sel_mode(p, next),
							next);
		if (back >= 0)
			taken = next;
	}
	if (back < 0)
		back = scan_take_at(a, connector, on.crtc_id, &on.mode, sel);
	if (back < 0) {
		fnl_mutex_unlock(&p->host->crtc_lock);
		return;
	}
	events_drain(a);
	scan_release(p, &p->scan_old);
	fnl_mutex_unlock(&p->host->crtc_lock);
	/* The CRTC the driver left the pair on is this window's from now. */
	p->scan_crtc     = on.crtc_id;
	p->scan_front    = back;
	p->scan_prev     = -1;
	p->scan_sel      = taken;
	p->scan_set_owed = true;
}

/* [main] Output `now` is this window's from here and `was` is no longer: the
 * host's held set follows the selection, after the selection itself, so a
 * reader that sees the new one does not briefly hide the output moved to. */
static void outputs_hold(struct BackendHostState *hs, int was, int now)
{
	uint32_t m = fnl_atomic_load_u32(&hs->outputs_held);
	if (was >= 0 && was < KMS_MAX_OUTPUTS)
		m &= ~(1u << (unsigned)was);
	if (now >= 0 && now < KMS_MAX_OUTPUTS)
		m |= 1u << (unsigned)now;
	fnl_atomic_store_u32(&hs->outputs_held, m);
}

/* Adopted and handed over, the surface asked for again, the size
 * published; the pointer kept where it was on an output it stays on, and
 * put in the middle of one it moves to. */
static void windows_rehome(App *a, const App *except);

/* [main] Output `was` let go of by `a`'s move: a window waiting on an output
 * gone may take it. One gone is nobody's to take, and the window that
 * moves off one is the one rehoming (windows_rehome()), so this asks no
 * window twice. */
static void output_left(App *a, int was)
{
	const struct BackendState *p = a->backend_state;
	if (was < 0 || was == p->out_cur ||
		((fnl_atomic_load_u32(&p->host->outputs_gone) >> was) & 1u))
		return;
	windows_rehome(a, a);
}

static void sel_set(App *a, int sel)
{
	struct BackendState *p = a->backend_state;
	const int was          = p->out_cur;
	mode_adopt(p, sel);
	fnl_atomic_store_u32(&p->sel_want, (uint32_t)sel);
	outputs_hold(p->host, was, p->out_cur);
	app_surface_remake(a);
	output_left(a, was);
	if (p->out_cur != was) {
		p->ptr_x = p->mode_w / 2.0;
		p->ptr_y = p->mode_h / 2.0;
		cursor_moved(a);
	} else {
		p->ptr_x = clampd(p->ptr_x, 0.0, p->mode_w - 1.0);
		p->ptr_y = clampd(p->ptr_y, 0.0, p->mode_h - 1.0);
	}
	/* The timing said with the mode, since only the log tells a TV timing
	 * from the computer's one put in its place (FnlOverscan), and an
	 * overscan seen on the panel is matched to the mode by it. */
	char fit[128] = "";
	int  at      = 0;
	if (p->mode_w != p->disp_w || p->mode_h != p->disp_h)
		at = snprintf(fit, sizeof fit, ", drawn at %dx%d and squeezed into "
					  "it", p->mode_w, p->mode_h);
	const struct drm_mode_modeinfo *timing = kms_sel_timing(p, sel);
	if (at >= 0 && (size_t)at < sizeof fit && timing != kms_sel_mode(p, sel))
		(void)snprintf(fit + at, sizeof fit - (size_t)at, ", at a computer's "
					   "timing (%ux%u in all, %u kHz)",
					   (unsigned)timing->htotal, (unsigned)timing->vtotal,
					   (unsigned)timing->clock);
	fnl_log(FNL_LOG_INFO, "KMS: %s at %dx%d, %u.%03u Hz%s",
			p->host->outputs[p->out_cur].name, p->disp_w, p->disp_h,
			p->refresh_mhz / 1000, p->refresh_mhz % 1000, fit);
	publish_mode(a);
	pointer_moved(a);
}

static void outputs_rescan(App *a, const uint32_t *named, int nn);
static void output_pick(App *a, int o);

/* How often a window goes back to an output whose monitor left as it was lit,
 * for one move: a monitor that goes on leaving is one that will not show. */
#define KMS_DROP_TRIES 2

/* Whether the output at `o`, whose selection would not show, has a monitor that
 * left the bus as it was lit -- a sleeping one does as it wakes, with no mode
 * for the driver meanwhile -- rather than one that refuses the mode. Read
 * afresh: the uevent may be behind the render thread's answer. */
static bool output_dropped(App *a, int o)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (FNL_FAULT("kms-output-dropped"))
		return true;
	if (!((fnl_atomic_load_u32(&hs->outputs_away) >> o) & 1u))
		outputs_rescan(a, &hs->outputs[o].connector_id, 1);
	return ((fnl_atomic_load_u32(&hs->outputs_away) >> o) & 1u) ||
		   (hs->away_at[o] > 0.0 &&
			now_seconds() - hs->away_at[o] < KMS_AWAY_LIT_S &&
			!((fnl_atomic_load_u32(&hs->outputs_gone) >> o) & 1u));
}

static int sel_elsewhere(const struct BackendState *p, uint32_t skip);
static uint32_t held_by_others(const App *a, int own);

/* After a wake: the selection handed over would not show, and the render
 * thread has gone back to the last that did. Nothing is asked of it again;
 * the size is published to match what it already shows.
 *
 * Where it was a move to another output whose monitor left as it was lit, what
 * would not show is not the mode's fault: the marks are taken back, or the
 * window would keep off that mode for its life, and the move is owed until the
 * monitor is back (outputs_rescan()) -- or made again at once where it has
 * come back already. */
static void sel_refused_seen(App *a)
{
	struct BackendState *p = a->backend_state;
	struct BackendHostState *hs = p->host;
	const int now          = KMS_SEL(p->out_cur, p->mode_cur);
	if (!kms_sel_is_refused(p, now)) {
		/* The selection showed, but not squeezed (scan_fit_refused()): the
		 * window is the mode's size from here. */
		int fw, fh;
		kms_sel_frame(p, now, &fw, &fh);
		if (fw == p->mode_w && fh == p->mode_h)
			return;
		mode_adopt(p, now);
		p->ptr_x = clampd(p->ptr_x, 0.0, p->mode_w - 1.0);
		p->ptr_y = clampd(p->ptr_y, 0.0, p->mode_h - 1.0);
		publish_mode(a);
		pointer_moved(a);
		return;
	}
	const int was = p->out_cur, was_w = p->mode_w, was_h = p->mode_h;
	const int good = (int)fnl_atomic_load_u32(&p->sel_good);
	const bool dropped = KMS_SEL_OUT(good) != was &&
						 p->drop_tries < KMS_DROP_TRIES &&
						 output_dropped(a, was);
	/* The rescan may have moved the window itself. */
	if (p->out_cur != was)
		return;
	/* The last that showed, unless its output has gone or is away since,
	 * or another window has taken it -- a window moved off a gone output
	 * and refused where it went: adopted there, it would draw nothing until
	 * the next hotplug, or set its mode over the other window's. Another
	 * then, as the rescan's own move chooses, and a surface asked for it as
	 * sel_set() asks: the render thread fell back to the last that showed,
	 * and the display path rebuilds only when asked. The old one where there
	 * is none. */
	int to = good;
	/* Away counts only for an output the window had left: its own away
	 * keeps it, as the rescan keeps a window on an output away, and a mode
	 * refused on it is no reason to go. */
	const uint32_t away = fnl_atomic_load_u32(&hs->outputs_away);
	const uint32_t off  = fnl_atomic_load_u32(&hs->outputs_gone) |
						  (KMS_SEL_OUT(good) != was ? away : 0u) |
						  held_by_others(a, was);
	if ((off >> KMS_SEL_OUT(good)) & 1u) {
		const int alt = sel_elsewhere(p, off);
		if (alt >= 0)
			to = alt;
	}
	mode_adopt(p, to);
	fnl_atomic_store_u32(&p->sel_want, (uint32_t)to);
	outputs_hold(hs, was, p->out_cur);
	if (to != good)
		app_surface_remake(a);
	output_left(a, was);
	if (p->out_cur != was)
		cursor_moved(a);
	if (to != good && p->out_cur != was) {
		p->ptr_x = p->mode_w / 2.0;
		p->ptr_y = p->mode_h / 2.0;
	} else {
		p->ptr_x = clampd(p->ptr_x, 0.0, p->mode_w - 1.0);
		p->ptr_y = clampd(p->ptr_y, 0.0, p->mode_h - 1.0);
	}
	if (dropped)
		fnl_log(FNL_LOG_INFO,
				"KMS: %s left as it was lit; the window waits for it on %s at "
				"%dx%d",
				hs->outputs[was].name, hs->outputs[p->out_cur].name, p->mode_w,
				p->mode_h);
	else
		fnl_log(FNL_LOG_WARN,
				"KMS: %s would not show %dx%d; back to %s at "
				"%dx%d",
				hs->outputs[was].name, was_w, was_h,
				hs->outputs[p->out_cur].name, p->mode_w, p->mode_h);
	publish_mode(a);
	pointer_moved(a);
	if (!dropped)
		return;
	/* After sel_want, which no longer names them: cleared first, the render
	 * thread would go back to what it has just left. */
	p->drop_tries++;
	refused_clear(&p->outputs_refused, KMS_SEL_OUT(now));
	refused_clear(&p->modes_refused[KMS_SEL_OUT(now)], KMS_SEL_MODE(now));
	if (!((fnl_atomic_load_u32(&hs->outputs_away) >> was) & 1u)) {
		if (!((fnl_atomic_load_u32(&hs->outputs_gone) >> was) & 1u))
			output_pick(a, was);
	} else if (hs->away_owed < 0 || hs->away_owed_app == a) {
		/* Not over another window's; over its own, a later move replaces
		 * it, as kms_set_output() has it. */
		hs->away_owed     = was;
		hs->away_owed_app = a;
	} else {
		fnl_log(FNL_LOG_INFO,
				"KMS: another window waits for an output already; this one "
				"stays on %s when %s is back",
				hs->outputs[p->out_cur].name, hs->outputs[was].name);
	}
}

/* The mode of this size on the output the window is on, the refresh
 * nearest, of those not refused and not left out (kms_mode_hidden()); or
 * -1. */
static int mode_find(const struct BackendState *p, const FnlMode *want)
{
	const KmsOutput *o    = &p->host->outputs[p->out_cur];
	int best              = -1;
	unsigned int best_off = 0;
	for (int i = 0; i < o->mode_count; i++) {
		if (o->modes[i].hdisplay != want->w_px ||
			o->modes[i].vdisplay != want->h_px ||
			kms_sel_is_refused(p, KMS_SEL(p->out_cur, i)) ||
			kms_mode_hidden(p, p->out_cur, i))
			continue;
		const unsigned int off = refresh_off(&o->modes[i], want->refresh_mhz);
		if (best < 0 || off < best_off) {
			best     = i;
			best_off = off;
		}
	}
	return best;
}

static void kms_set_mode(App *a, const FnlMode *mode)
{
	struct BackendState *p = a->backend_state;
	const int i            = mode_find(p, mode);
	if (i >= 0 && i != p->mode_cur)
		sel_set(a, KMS_SEL(p->out_cur, i));
}

/* Output `o` at its preferred mode, or where that would not show its first
 * that would and the list offers. */
static void output_pick(App *a, int o)
{
	struct BackendState *p = a->backend_state;
	struct BackendHostState *hs = p->host;
	int m                  = hs->outputs[o].mode_pref;
	for (int i = 0; (kms_sel_is_refused(p, KMS_SEL(o, m)) ||
					 kms_mode_hidden(p, o, m)) &&
					i < hs->outputs[o].mode_count;
		 i++)
		m = i;
	if (!kms_sel_is_refused(p, KMS_SEL(o, m)) && !kms_mode_hidden(p, o, m))
		sel_set(a, KMS_SEL(o, m));
}

/* What the log says of each FnlAspect, FnlOverscan and FnlRates, by
 * value. */
static const char *const ASPECT_SAY[] = {
	"are drawn at the panel's shape and squeezed into the mode",
	"are left out",
	"are stretched by the monitor",
};
static const char *const OVERSCAN_SAY[] = {
	"set at a computer's timing",
	"left out",
	"set as they are",
};
static const char *const RATES_SAY[] = {
	"every refresh the monitor lists",
	"only the panel's own refresh",
};

/* FnlAspect, FnlOverscan or FnlRates changed: stored where both threads
 * read them, and
 * the mode shown again by them -- the preferred one where the mode shown has
 * left the list, and otherwise the same mode, where its frame or timing
 * moved: the copy path's pair made again (scan_resets) and the surface
 * asked for again, which takes the copy path where the mode now wants it
 * and leaves it where it no longer does (kms_sel_fit_copy()). */
static void kms_set_fit(App *a)
{
	struct BackendState *p = a->backend_state;
	const uint32_t as = fnl_atomic_load_u32(&a->aspect_fit);
	const uint32_t ov = fnl_atomic_load_u32(&a->overscan_fit);
	const uint32_t ra = fnl_atomic_load_u32(&a->rates_fit);
	if ((as == fnl_atomic_load_u32(&p->aspect) &&
		 ov == fnl_atomic_load_u32(&p->overscan) &&
		 ra == fnl_atomic_load_u32(&p->rates)) ||
		as > (uint32_t)FNL_ASPECT_STRETCH ||
		ov > (uint32_t)FNL_OVERSCAN_KEEP || ra > (uint32_t)FNL_RATES_NATIVE)
		return;
	const int sel = KMS_SEL(p->out_cur, p->mode_cur);
	int was_w, was_h;
	kms_sel_frame(p, sel, &was_w, &was_h);
	const struct drm_mode_modeinfo *was_timing = kms_sel_timing(p, sel);
	fnl_atomic_store_u32(&p->aspect, as);
	fnl_atomic_store_u32(&p->overscan, ov);
	fnl_atomic_store_u32(&p->rates, ra);
	fnl_log(FNL_LOG_INFO, "KMS: modes of another shape than the panel's %s; "
			"TV timings an HDMI monitor overscans are %s; offered: %s",
			ASPECT_SAY[as], OVERSCAN_SAY[ov], RATES_SAY[ra]);
	if (kms_mode_hidden(p, p->out_cur, p->mode_cur)) {
		output_pick(a, p->out_cur);
		return;
	}
	int w, h;
	kms_sel_frame(p, sel, &w, &h);
	if (w == was_w && h == was_h && kms_sel_timing(p, sel) == was_timing)
		return;
	fnl_atomic_add_u32(&p->scan_resets, 1u);
	sel_set(a, sel);
}

/* [any] The outputs other windows hold, a bit each, no two windows sharing one
 * (DESIGN *A second window*): the host's held set less `own`, the
 * asking window's output (-1 for a window that holds none yet). The set is
 * the host's, not the registry's: Host::windows is the main thread's to walk,
 * and the titlebar's lists are drawn on the render thread while
 * fnl_output_count() is [any]. */
static uint32_t held_by_others(const App *a, int own)
{
	const struct BackendHostState *hs = app_backend_host((App *)a);
	uint32_t held = fnl_atomic_load_u32(&hs->outputs_held);
	if (own >= 0 && own < KMS_MAX_OUTPUTS)
		held &= ~(1u << (unsigned)own);
	return held;
}

/* An output that is away has no monitor for the kernel to light, so the
 * move is owed until it is back (outputs_rescan()); a later request
 * replaces the one owed. */
static void kms_set_output(App *a, const char *name)
{
	struct BackendState *p = a->backend_state;
	const int count        = (int)fnl_atomic_load_u32(&p->host->output_count);
	const uint32_t gone    = fnl_atomic_load_u32(&p->host->outputs_gone);
	const uint32_t held    = held_by_others(a, p->out_cur);
	for (int o = 0; o < count; o++) {
		if (strcmp(p->host->outputs[o].name, name) != 0 || ((gone >> o) & 1u))
			continue;
		/* The output it is on is asked for: a move of its own that is owed
		 * is not wanted any longer. */
		if (o == p->out_cur) {
			if (p->host->away_owed_app == a) {
				fnl_log(FNL_LOG_INFO, "KMS: the window stays on %s",
						p->host->outputs[o].name);
				p->host->away_owed     = -1;
				p->host->away_owed_app = NULL;
			}
			return;
		}
		if ((held >> o) & 1u) {
			fnl_log(FNL_LOG_INFO,
					"KMS: %s is another window's; the window stays on %s",
					p->host->outputs[o].name,
					p->host->outputs[p->out_cur].name);
			return;
		}
		/* A request that names an output this window can act on replaces
		 * the move this window has owed; a refused one -- another window's
		 * output -- is not the owed window's to lose, and nor is one owed to
		 * another window, whichever window asked: the one owed slot holds
		 * the first, as sel_refused_seen() leaves it. */
		const bool mine = p->host->away_owed_app == a;
		if (mine) {
			p->host->away_owed     = -1;
			p->host->away_owed_app = NULL;
		}
		p->drop_tries = 0;
		if ((fnl_atomic_load_u32(&p->host->outputs_away) >> o) & 1u) {
			if (p->host->away_owed >= 0) {
				fnl_log(FNL_LOG_INFO,
						"KMS: %s is away, and another window waits for an "
						"output already; the window stays on %s",
						p->host->outputs[o].name,
						p->host->outputs[p->out_cur].name);
				return;
			}
			p->host->away_owed     = o;
			p->host->away_owed_app = a;
			fnl_log(FNL_LOG_INFO,
					"KMS: %s is away; the window goes there "
					"when it is back",
					p->host->outputs[o].name);
		} else {
			output_pick(a, o);
		}
		return;
	}
}

/* The lists, from what was read at open and the atomics: the output handed
 * over, which is the pump's own, and what would not show, which leaves the
 * lists, as do the modes the window's FnlAspect and FnlOverscan leave out.
 * A mode is listed at its own size, which is what fnl_request_mode() names
 * it by, whatever size the frame drawn in it is. */
static int kms_modes(const App *a, FnlMode *out, int max, int *current)
{
	const struct BackendState *p = a->backend_state;
	const int sel                = (int)fnl_atomic_load_u32(&p->sel_want);
	const KmsOutput *o           = kms_out(p, sel);
	int n                        = 0;
	*current                     = -1;
	for (int i = 0; i < o->mode_count && n < max; i++) {
		if (kms_sel_is_refused(p, KMS_SEL(KMS_SEL_OUT(sel), i)) ||
			(i != KMS_SEL_MODE(sel) && kms_mode_hidden(p, KMS_SEL_OUT(sel), i)))
			continue;
		if (i == KMS_SEL_MODE(sel))
			*current = n;
		out[n].w_px        = o->modes[i].hdisplay;
		out[n].h_px        = o->modes[i].vdisplay;
		out[n].refresh_mhz = kms_refresh_mhz(&o->modes[i]);
		n++;
	}
	return n;
}

static int kms_outputs(const App *a, char (*names)[OUTPUT_NAME_MAX], int max,
					   int *current)
{
	const struct BackendState *p = a->backend_state;
	const int now          = KMS_SEL_OUT(fnl_atomic_load_u32(&p->sel_want));
	const uint32_t refused = fnl_atomic_load_u32(&p->outputs_refused) |
							 fnl_atomic_load_u32(&p->host->outputs_gone);
	/* The outputs no other window holds, and this window's own. */
	const uint32_t held = held_by_others(a, now);
	const int count = (int)fnl_atomic_load_u32(&p->host->output_count);
	int n           = 0;
	*current        = -1;
	for (int o = 0; o < count && n < max; o++) {
		if ((refused >> o) & 1u)
			continue;
		if (o != now && ((held >> o) & 1u))
			continue;
		if (o == now)
			*current = n;
		snprintf(names[n], OUTPUT_NAME_MAX, "%s", p->host->outputs[o].name);
		n++;
	}
	return n;
}

/* ---- monitors, and GPUs, plugged and unplugged ------------------------------
 *
 * The kernel says a connector changed with a uevent -- "HOTPLUG=1" from the
 * card's DRM device -- on the netlink group anyone may read, which is what
 * udev itself listens to; read here, it needs no library. A uevent names the
 * connector that changed where one did (CONNECTOR=), and only that one and
 * the outputs away are probed -- tens of milliseconds for an HDMI EDID, on
 * the pump's thread -- the rest read as the kernel last probed them; a
 * uevent naming none probes every one (outputs_rescan()). */

#if !defined(__linux__)
static void devd_open(struct BackendHostState *hs);
#endif

#if defined(__linux__)
/* No uevent socket -- a namespace without netlink's kobject group, or a
 * bind refused: the card's connectors are looked at again every
 * KMS_RESCAN_S instead, as on FreeBSD without devd, by their signature
 * (outputs_changed()), which probes no monitor unless one changed. */
static void uevent_none(struct BackendHostState *hs)
{
	fnl_log(FNL_LOG_WARN, "KMS: no uevents (%s); the outputs are looked at "
			"again every %g s", strerror(errno), KMS_RESCAN_S);
	hs->rescan_due = now_seconds() + KMS_RESCAN_S;
}
#endif

static void uevent_open(struct BackendHostState *hs)
{
#if defined(__linux__)
	hs->uevent_fd = socket(AF_NETLINK,
							SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK,
							NETLINK_KOBJECT_UEVENT);
	if (hs->uevent_fd < 0) {
		uevent_none(hs);
		return;
	}
	struct sockaddr_nl at = { .nl_family = AF_NETLINK, .nl_groups = 1 };
	if (bind(hs->uevent_fd, (struct sockaddr *)&at, sizeof at) < 0 ||
		!loop_add(&hs->loop, hs->uevent_fd)) {
		const int err = errno;
		close(hs->uevent_fd);
		hs->uevent_fd = -1;
		errno = err;
		uevent_none(hs);
	}
#else
	/* No kobject uevent group here: devd's notices, or a rescan on
	 * rescan_due where it does not answer. */
	devd_open(hs);
#endif
}

#if defined(__linux__)
/* Whether a uevent is a hotplug of this card: its strings, NUL-separated
 * after the "action@path" header, carry SUBSYSTEM=drm, HOTPLUG=1 and the
 * card's DEVNAME. The host's, like the socket the pump reads it from.
 * `*connector` is the one connector it names (CONNECTOR=, sent where one
 * changed, drm_sysfs_connector_hotplug_event()), or 0 where it names none.
 * One that names a property (PROPERTY=, drm_sysfs_connector_property_event())
 * is not: that property changed -- content protection, a privacy screen --
 * and no monitor came or went, so nothing is probed for it.
 */
static bool uevent_is_ours(const struct BackendHostState *hs, const char *buf,
						   size_t n, uint32_t *connector)
{
	*connector = 0;
	char dev[24];
	snprintf(dev, sizeof dev, "DEVNAME=dri/card%d", hs->card_index);
	bool drm = false, hotplug = false, card = false, prop = false;
	for (size_t at = 0; at < n;) {
		const char *s    = buf + at;
		const size_t len = strnlen(s, n - at);
		drm |= strcmp(s, "SUBSYSTEM=drm") == 0;
		prop |= strncmp(s, "PROPERTY=", 9) == 0;
		hotplug |= strcmp(s, "HOTPLUG=1") == 0;
		card |= strcmp(s, dev) == 0;
		if (strncmp(s, "CONNECTOR=", 10) == 0) {
			char *end;
			const unsigned long id = strtoul(s + 10, &end, 10);
			if (end != s + 10 && !*end && id && id <= UINT32_MAX)
				*connector = (uint32_t)id;
		}
		at += len + 1;
	}
	return drm && hotplug && card && !prop;
}
#endif

#if !defined(__linux__)
/* FreeBSD has no uevent socket, nor inotify for /dev/input, but devd hands
 * every notice the kernel sends it to any program on its socket: DEVFS's
 * for each node made or removed, and drm-kmod's for a hotplug
 * (drm_sysfs_hotplug_event(): "system=DRM subsystem=CONNECTOR
 * type=HOTPLUG", naming no card, so the card's own are compared before a
 * probe). Where it answers, they take the place of the rescan on a
 * deadline; where it does not, or a system has no devd, the deadline
 * stands. */
#define DEVD_SOCKET "/var/run/devd.seqpacket.pipe"

static void devd_open(struct BackendHostState *hs)
{
	hs->devd_fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK,
						 0);
	struct sockaddr_un at = { .sun_family = AF_UNIX };
	snprintf(at.sun_path, sizeof at.sun_path, "%s", DEVD_SOCKET);
	if (hs->devd_fd < 0 ||
		connect(hs->devd_fd, (const struct sockaddr *)&at, sizeof at) < 0 ||
		!loop_add(&hs->loop, hs->devd_fd)) {
		fnl_log(FNL_LOG_INFO,
				"KMS: devd does not answer on " DEVD_SOCKET " (%s); "
				"monitors and input devices are looked at again every "
				"%.0f s",
				strerror(errno), KMS_RESCAN_S);
		if (hs->devd_fd >= 0)
			close(hs->devd_fd);
		hs->devd_fd = -1;
		return;
	}
	hs->rescan_due = 0.0;
	fnl_log(FNL_LOG_INFO,
			"KMS: devd says when monitors and input devices come and go");
}

/* Whether devd's notice `s` has the word `w`, or one beginning with it
 * where `prefix`: its words are separated by spaces, the first after its
 * '!'. */
static bool devd_word(const char *s, const char *w, bool prefix)
{
	const size_t n = strlen(w);
	for (const char *at = s; (at = strstr(at, w)) != NULL; at++)
		if ((at == s || at[-1] == ' ' || at[-1] == '!') &&
			(prefix || at[n] == ' ' || at[n] == '\n' || at[n] == '\0'))
			return true;
	return false;
}

static void outputs_changed(App *a);

/* [pump] Every notice devd has passed on, read, and one look at what they
 * touch. A node made under /dev/input is read at once and again a rescan's
 * period later, since devd's own rules may give it its group after the
 * notice (Linux's IN_ATTRIB); one removed is found by its read failing. A
 * card node made or removed is a GPU come or gone. devd gone, or having
 * dropped this client for reading too slowly, loses the notices since:
 * everything is looked at, and the deadline is back. */
static void devd_read(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	bool outputs = false, inputs = false, gpu = false;
	char buf[1024];
	for (;;) {
		const ssize_t got = recv(hs->devd_fd, buf, sizeof buf - 1, 0);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			break;
		if (got <= 0) {
			fnl_log(FNL_LOG_INFO,
					"KMS: devd's socket closed (%s); monitors and input "
					"devices are looked at again every %.0f s",
					got < 0 ? strerror(errno) : "end of file", KMS_RESCAN_S);
			loop_del(&hs->loop, hs->devd_fd);
			close(hs->devd_fd);
			hs->devd_fd    = -1;
			hs->rescan_due = now_seconds();
			return;
		}
		buf[got] = '\0';
		if (buf[0] != '!')
			continue;
		const bool made = devd_word(buf, "type=CREATE", false);
		if (devd_word(buf, "system=DRM", false) &&
			devd_word(buf, "subsystem=CONNECTOR", false) &&
			devd_word(buf, "type=HOTPLUG", false)) {
			outputs = true;
		} else if (devd_word(buf, "system=DEVFS", false) &&
				   devd_word(buf, "subsystem=CDEV", false) &&
				   (made || devd_word(buf, "type=DESTROY", false))) {
			inputs |= made && devd_word(buf, "cdev=input/", true);
			gpu |= devd_word(buf, "cdev=dri/card", true);
		}
	}
	if (outputs)
		outputs_changed(a);
	if (inputs) {
		for (App *w = a->host->windows; w; w = w->next)
			if (w->backend_state) {
				inputs_scan(w);
				break;
			}
		hs->rescan_due = now_seconds() + KMS_RESCAN_S;
	}
	if (gpu)
		for (App *w = a->host->windows; w; w = w->next)
			app_gpu_hotplug(w);
}
#endif

/* A slot that was this connector and saw these same modes, as the lists
 * name them -- a size and a refresh, and the same preferred: a monitor
 * plugged back in, whose slot can be live again without being written. Not
 * byte for byte: a probe after a hotplug can carry other type bits. */
static bool modes_alike(const KmsOutput *x, const KmsOutput *y)
{
	if (x->mode_count != y->mode_count || x->mode_pref != y->mode_pref)
		return false;
	for (int i = 0; i < x->mode_count; i++)
		if (!mode_same(&x->modes[i], &y->modes[i]))
			return false;
	return true;
}

/* Whether the monitor on slot `s`'s connector is the one the slot was read
 * from, its modes `o`'s: the same modes, or other modes from the same EDID
 * -- a link trained down after a failure offers fewer, and is no other
 * monitor. The EDID is read only where the modes differ, and a slot with no
 * EDID to compare is told by its modes alone. */
static bool same_monitor(int fd, const KmsOutput *s, const KmsOutput *o)
{
	if (modes_alike(s, o))
		return true;
	if (!s->edid_id)
		return false;
	size_t n            = 0;
	unsigned char *edid = edid_read(fd, s, &n);
	const uint64_t id   = edid_hash(edid, n);
	free(edid);
	return id == s->edid_id;
}

static int slot_held(const struct BackendState *p, const KmsOutput *o,
					 uint32_t gone)
{
	const int count = (int)fnl_atomic_load_u32(&p->host->output_count);
	for (int s = count - 1; s >= 0; s--) {
		const KmsOutput *h = &p->host->outputs[s];
		if (((gone >> s) & 1u) && h->connector_id == o->connector_id &&
			modes_alike(h, o))
			return s;
	}
	return -1;
}

/* The live slot that is this connector, or -1. */
static int slot_live(const struct BackendState *p, uint32_t connector_id,
					 uint32_t gone)
{
	struct BackendHostState *hs = p->host;
	const int count = (int)fnl_atomic_load_u32(&hs->output_count);
	for (int s = 0; s < count; s++)
		if (!((gone >> s) & 1u) && hs->outputs[s].connector_id == connector_id)
			return s;
	return -1;
}

/* Where the window goes when its output is gone: the first output not in
 * `skip` -- those gone, and those away -- nor refused, at its preferred
 * mode or else its first that is neither refused nor left out of the list
 * (kms_mode_hidden()), as output_pick() chooses; -1 when there is none. */
static int sel_elsewhere(const struct BackendState *p, uint32_t skip)
{
	const int count = (int)fnl_atomic_load_u32(&p->host->output_count);
	for (int o = 0; o < count; o++) {
		if ((skip >> o) & 1u)
			continue;
		int m = p->host->outputs[o].mode_pref;
		for (int i = 0; (kms_sel_is_refused(p, KMS_SEL(o, m)) ||
						 kms_mode_hidden(p, o, m)) &&
						i < p->host->outputs[o].mode_count;
			 i++)
			m = i;
		if (!kms_sel_is_refused(p, KMS_SEL(o, m)) &&
			!kms_mode_hidden(p, o, m))
			return KMS_SEL(o, m);
	}
	return -1;
}

/* The earliest time the pump has an output to ask after: one now away counts
 * as gone, or one in doubt over HDR is looked at again (output_hdr_look());
 * 0 with neither. The host's, not one window's: both sets change on the
 * pump's thread alone, for any output of the card. */
static double ask_next(const struct BackendHostState *hs)
{
	const uint32_t away = fnl_atomic_load_u32(&hs->outputs_away);
	double next         = 0.0;
	for (int s = 0; s < KMS_MAX_OUTPUTS; s++) {
		if (((away >> s) & 1u) && (next == 0.0 || hs->away_until[s] < next))
			next = hs->away_until[s];
		if (((hs->hdr_short >> s) & 1u) &&
			(next == 0.0 || hs->hdr_ask[s] < next))
			next = hs->hdr_ask[s];
	}
	return next;
}

/* Whether any window shows on output `out`: the shorter away time is a lit
 * output's, and a lit output is one a window is on -- whichever window, so the
 * pump asks the registry rather than the one it was handed. */
static bool output_lit(const App *a, int out)
{
	for (const App *w = a->host->windows; w; w = w->next) {
		const struct BackendState *q = w->backend_state;
		if (q && KMS_SEL_OUT(fnl_atomic_load_u32(&q->sel_want)) == out)
			return true;
	}
	return false;
}

/* The ids of the connector properties the signature reads by value, the
 * EDID's and the link's state: the kernel's own, one for every connector of
 * the card, so asked by name once (BackendHostState::sig_edid). */
static void sig_props(struct BackendHostState *hs, const uint32_t *ids,
					  uint32_t n)
{
	if (hs->sig_props_read)
		return;
	for (uint32_t k = 0; k < n; k++) {
		struct drm_mode_get_property prop = { .prop_id = ids[k] };
		if (drm_ioctl(hs->card_fd, DRM_IOCTL_MODE_GETPROPERTY, &prop) < 0)
			continue;
		if (strcmp(prop.name, "EDID") == 0)
			hs->sig_edid = ids[k];
		else if (strcmp(prop.name, "link-status") == 0)
			hs->sig_link = ids[k];
	}
	hs->sig_props_read = true;
}

/* The card's connectors as the kernel last detected them, hashed: each
 * one's connection and mode count, the bytes of its EDID and its link's
 * state. Read with room for a mode, which makes the kernel answer from its
 * state rather than probe the monitor (libdrm's
 * drmModeGetConnectorCurrent); its hotplug interrupts and the helper's
 * poll keep that state. The EDID by its bytes and not its blob's id, and no
 * other property: a probe of this program's gives the same EDID a new blob,
 * and its own commits move the rest -- CRTC_ID, DPMS, the colour statement
 * -- each of which would read as a change and probe every monitor for it.
 * So the signature read before a pass is the one kept, and a monitor that
 * comes or goes while the pass reads is a change at the next look. 0 where
 * the card will not list its connectors, which the caller reads as
 * changed. */
static uint64_t connectors_sig(struct BackendHostState *hs)
{
	const int fd = hs->card_fd;
	uint32_t ids[KMS_MAX_CONNECTORS];
	const int n = card_connectors(fd, ids, NULL);
	if (n < 0)
		return 0;
	uint64_t h = 1469598103934665603ull; /* FNV-1a */
#define SIG_MIX(v)                                                            \
	do {                                                                      \
		h ^= (uint64_t)(v);                                                   \
		h *= 1099511628211ull;                                                \
	} while (0)
	SIG_MIX(n);
	for (int i = 0; i < n; i++) {
		struct drm_mode_modeinfo mode;
		uint32_t prop_ids[96];
		uint64_t prop_vals[96];
		struct drm_mode_get_connector c = {
			.connector_id = ids[i],
			.count_modes  = 1,
			.modes_ptr    = kms_ptr(&mode),
		};
		SIG_MIX(ids[i]);
		if (drm_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0) {
			SIG_MIX(~0u);
			continue;
		}
		SIG_MIX(c.connection);
		SIG_MIX(c.count_modes);
		const uint32_t np = c.count_props;
		if (np == 0 || np > sizeof prop_ids / sizeof prop_ids[0])
			continue;
		struct drm_mode_get_connector cp = {
			.connector_id    = ids[i],
			.count_modes     = 1,
			.modes_ptr       = kms_ptr(&mode),
			.count_props     = np,
			.props_ptr       = kms_ptr(prop_ids),
			.prop_values_ptr = kms_ptr(prop_vals),
		};
		if (drm_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &cp) < 0 ||
			cp.count_props != np)
			continue;
		sig_props(hs, prop_ids, np);
		for (uint32_t k = 0; k < np; k++) {
			if (hs->sig_link && prop_ids[k] == hs->sig_link) {
				SIG_MIX(prop_vals[k]);
			} else if (hs->sig_edid && prop_ids[k] == hs->sig_edid) {
				size_t len          = 0;
				unsigned char *edid =
					prop_vals[k] ? edid_blob(fd, (uint32_t)prop_vals[k], &len)
								 : NULL;
				SIG_MIX(edid_hash(edid, len));
				free(edid);
			}
		}
	}
#undef SIG_MIX
	return h ? h : 1;
}

/* The outputs read afresh where their state moved since the last look:
 * each read is a probe of the monitor (BackendHostState::conn_sig). The
 * signature kept is the one read before the pass (connectors_sig()). */
static void outputs_changed(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	const uint64_t sig          = connectors_sig(hs);
	if (!sig || sig != hs->conn_sig) {
		outputs_rescan(a, NULL, -1);
		hs->conn_sig = sig;
	}
}

/* [main] Window `w`, whose output went, to the monitor on that connector now
 * -- a new slot for the one a failed link took, or another through a KVM
 * switch -- or else the first output neither gone, away nor another
 * window's. With none it waits, drawing nothing (kms_window_on_screen()),
 * and is asked again when an output comes and when a window closes and
 * frees one (windows_rehome()); `say` is whether to log the wait. */
static void window_rehome(App *w, uint32_t gone, uint32_t away, bool say)
{
	const struct BackendState *q      = w->backend_state;
	const struct BackendHostState *hs = q->host;
	const int out = KMS_SEL_OUT(fnl_atomic_load_u32(&q->sel_want));
	const uint32_t off = gone | away | held_by_others(w, out);
	const int again    = slot_live(q, hs->outputs[out].connector_id, gone);
	int to             = again >= 0 && !((off >> again) & 1u)
							 ? sel_elsewhere(q, ~(1u << again))
							 : -1;
	if (to < 0)
		to = sel_elsewhere(q, off);
	if (to >= 0)
		sel_set(w, to);
	else if (say)
		fnl_log(FNL_LOG_INFO,
				"KMS: the window on %s has no output to show on; it waits "
				"for one",
				hs->outputs[out].name);
}

/* [main] Every window but `except` that waits on an output gone, offered
 * the outputs again: one has been let go of. */
static void windows_rehome(App *a, const App *except)
{
	const struct BackendHostState *hs = app_backend_host(a);
	const uint32_t gone = fnl_atomic_load_u32(&hs->outputs_gone);
	const uint32_t away = fnl_atomic_load_u32(&hs->outputs_away);
	for (App *w = a->host->windows; w; w = w->next) {
		const struct BackendState *q = w->backend_state;
		if (w == except || !q)
			continue;
		const int out = KMS_SEL_OUT(fnl_atomic_load_u32(&q->sel_want));
		if ((gone >> out) & 1u)
			window_rehome(w, gone, away, false);
	}
}

/* The card's connectors read again, on a uevent and when an output has
 * been away its time. A slot whose monitor went is away first -- still
 * listed, the window still drawing there if it was -- and gone only once
 * it has been away KMS_AWAY_LIT_S, if the window was on it, or KMS_AWAY_S:
 * a monitor leaves the bus for a moment as it falls asleep and as it wakes.
 * One back with the modes it had is the output it was and was never
 * unplugged, its mode set again if the window is on it; and one that says
 * otherwise of HDR than it did, away or connected throughout, is that output
 * still, its window's surface made again (output_hdr_look()), at the end of
 * KMS_AWAY_S where its EDID is a shorter one than it gave. One with others
 * from the EDID it had -- a link trained down (same_monitor()) -- is that
 * monitor plugged in again at once, away or connected throughout, since the
 * slot's modes, which never change, are ones it no longer offers. One back
 * with others from another EDID is another monitor on that connector only
 * if it still answers so at the away time's end, a read gone wrong being no
 * monitor at all; and so is one read connected throughout with others, an
 * EDID changed with no unplug between, which is away first. A monitor that
 * came is a slot live again where it is the one the slot held, and a new
 * slot otherwise. The window leaves an output that went for the first that
 * is neither gone nor away; with none it stays and draws nothing
 * (kms_window_on_screen()), and the first output to come back has it.
 *
 * A read that probes the monitor is an EDID over DDC, 11 to 20 ms a
 * connected one, on the pump's thread: only the connectors `named` --
 * those a uevent names, CONNECTOR= -- and those of the slots away or in doubt
 * over HDR are probed, and the rest read as the kernel last probed them,
 * which no hotplug of theirs has changed since, or it would have named them.
 * `nn` is how many are named, and every one is probed where it is negative: a
 * uevent naming none, several changes or an older kernel. */
static void outputs_rescan(App *a, const uint32_t *named, int nn)
{
	struct BackendState *p = a->backend_state;
	struct BackendHostState *hs = p->host;
	uint32_t ids[KMS_MAX_CONNECTORS];
	/* One clock for the pass: a slot's away judged unexpired as its
	 * connector is read is not found expired by the look after every read,
	 * which makes it gone with no slot made for its monitor. */
	const double now = now_seconds();
	/* A list the kernel would not give is no connector read, but the away
	 * still run out below, or the pump would wake for them for ever. */
	bool listed_all = false;
	int n           = card_connectors(hs->card_fd, ids, &listed_all);
	if (n < 0)
		n = 0;
	uint32_t gone           = fnl_atomic_load_u32(&hs->outputs_gone);
	const uint32_t was_gone = gone;
	uint32_t away           = fnl_atomic_load_u32(&hs->outputs_away);
	/* Slots that left and came back with the modes they had: the CRTC may
	 * have gone dark with the monitor, as a gone output's has, so the
	 * window on one sets its mode again below. And those that say otherwise
	 * of HDR, whose window has its surface made again with it. */
	uint32_t revived = 0;
	bool came = false, back = false;
	/* Slots whose connector was read this pass. */
	uint32_t seen = 0;
	/* A connector the card no longer lists -- a DisplayPort MST sink's,
	 * which goes with its monitor -- is unplugged too, away or not; unless
	 * the list was cut at KMS_MAX_CONNECTORS, when not being on it says
	 * nothing. */
	const int count =
		listed_all ? (int)fnl_atomic_load_u32(&hs->output_count) : 0;
	for (int s = 0; s < count; s++) {
		bool listed = false;
		for (int i = 0; i < n && !listed; i++)
			listed = ids[i] == hs->outputs[s].connector_id;
		if (!listed && !((gone >> s) & 1u)) {
			gone |= 1u << s;
			fnl_log(FNL_LOG_INFO, "KMS: %s unplugged", hs->outputs[s].name);
		}
	}
	for (int i = 0; i < n; i++) {
		KmsOutput o;
		uint32_t type = 0;
		bool read;
		/* The modes alone: a slot already held is compared by them, and the
		 * rest of a read is paid for a new slot only, below. */
		int live   = slot_live(p, ids[i], gone);
		bool probe = nn < 0 ||
					 (live >= 0 && (((away | hs->hdr_short) >> live) & 1u));
		for (int k = 0; k < nn && !probe; k++)
			probe = named[k] == ids[i];
		const bool on =
			output_read(hs->card_fd, ids[i], &o, &type, &read, probe, false);
		if (!read)
			continue;
		if (live >= 0)
			seen |= 1u << live;
		const bool alike =
			live >= 0 && on && modes_alike(&hs->outputs[live], &o);
		if (alike && probe &&
			output_hdr_look(hs, live, now)) {
			revived |= 1u << live;
			back = true;
		}
		if (live >= 0 && on && ((away >> live) & 1u)) {
			const uint32_t bit   = 1u << live;
			const bool by_change = (hs->away_changed & bit) != 0;
			const bool same =
				alike || same_monitor(hs->card_fd, &hs->outputs[live], &o);
			/* Away, and back from another EDID: its time's end says, not a
			 * look before it -- a monitor waking can read its EDID wrong as
			 * one through a KVM switch can, and a second hotplug while the
			 * read is still wrong is no other monitor either. */
			if (!same && now < hs->away_until[live])
				continue;
			away &= ~bit;
			hs->away_changed &= ~bit;
			if (alike) {
				/* Connected throughout, where by change: its CRTC never
				 * went dark, and nothing is set again. Otherwise it is set
				 * again, and offered again where it was refused whole, for
				 * what it was then, as one plugged in again is (below). */
				if (!by_change) {
					revived |= bit;
					for (App *w = a->host->windows; w; w = w->next)
						if (w->backend_state)
							refused_clear(&w->backend_state->outputs_refused,
										  live);
				}
				back = true;
				continue;
			}
			/* The same monitor with other modes -- a link trained down -- is
			 * a monitor plugged in again now, its slot's list being one it
			 * no longer offers; another, once its time is up. */
			gone |= 1u << live;
			fnl_log(FNL_LOG_INFO, same ? "KMS: %s is back with other modes; "
										 "read as plugged in again"
									   : "KMS: %s unplugged",
					hs->outputs[live].name);
			live = -1;
		}
		/* A link that failed its training -- i915's DisplayPort, which says
		 * so by link-status and a hotplug naming the connector -- shows
		 * nothing until a mode set trains it again, and its monitor reads as
		 * the same (same_monitor()) with what the slower link carries. The
		 * modes alike, the window's is set again, as on an output back from
		 * away; others, the slot is unplugged now and the monitor taken as a
		 * new one with them, since the mode shown may be one gone. A set says
		 * GOOD (kms_atomic_set_many()), so a link that stays BAD is read so
		 * again only at its next hotplug. */
		if (live >= 0 && on && probe &&
			connector_prop_on(hs->card_fd, &hs->outputs[live], KMS_PROP_LINK)) {
			if (alike) {
				revived |= 1u << live;
				back = true;
				for (App *w = a->host->windows; w; w = w->next)
					if (w->backend_state)
						refused_clear(&w->backend_state->outputs_refused,
									  live);
				fnl_log(FNL_LOG_INFO,
						"KMS: %s's link failed; its mode is set again",
						hs->outputs[live].name);
				continue;
			}
			gone |= 1u << live;
			fnl_log(FNL_LOG_INFO,
					"KMS: %s's link failed, and offers other modes now; "
					"read as a monitor plugged in again",
					hs->outputs[live].name);
			live = -1;
		}
		/* Connected, with other modes from the EDID the slot was read from: the
		 * same monitor offering what its link now carries, plugged in again
		 * now as one back from away so is (above). */
		if (live >= 0 && on && !alike &&
			same_monitor(hs->card_fd, &hs->outputs[live], &o)) {
			gone |= 1u << live;
			fnl_log(FNL_LOG_INFO,
					"KMS: %s offers other modes now; read as plugged in again",
					hs->outputs[live].name);
			live = -1;
		}
		/* Connected, with modes not the slot's: its EDID changed with no
		 * unplug read between -- another monitor through a KVM switch, or
		 * the same one's own settings -- which the kernel says by a
		 * hotplug of its own. Away first, as one that left is: one read of
		 * the EDID gone wrong is not another monitor, and the look at the
		 * away time's end (above) settles it, the output as it was or
		 * another in a slot of its own. */
		const bool changed = live >= 0 && on && !alike;
		if (live >= 0 && (!on || changed)) {
			/* Read gone meanwhile, it is away as one that left is. */
			if (!on)
				hs->away_changed &= ~(1u << live);
			else if (!((away >> live) & 1u))
				hs->away_changed |= 1u << live;
			if (!((away >> live) & 1u)) {
				const double t    = now;
				const double wait =
					output_lit(a, live) ? KMS_AWAY_LIT_S : KMS_AWAY_S;
				away |= 1u << live;
				hs->away_at[live]    = t;
				hs->away_until[live] = t + wait;
				if (changed)
					fnl_log(FNL_LOG_INFO,
							"KMS: %s answers with other modes; another "
							"monitor if it still does in %g s",
							hs->outputs[live].name, wait);
				else if (!hs->away_said)
					fnl_log(FNL_LOG_INFO,
							"KMS: %s left; an output counts "
							"as unplugged once it has been away %g s, %g s "
							"if the window is on it, since a monitor leaves "
							"the bus as it sleeps and as it wakes",
							hs->outputs[live].name, KMS_AWAY_S, KMS_AWAY_LIT_S);
				if (!changed)
					hs->away_said = true;
			}
			continue;
		}
		if (live >= 0 || !on)
			continue;
		int s            = slot_held(p, &o, gone);
		const bool again = s >= 0;
		if (again) {
			gone &= ~(1u << s);
			(void)output_hdr_look(hs, s, now);
			/* The monitor it held, plugged in again: an output refused
			 * whole was refused for what it was then -- a display the
			 * driver did not yet list -- and is offered again. Its modes
			 * refused stay so: the monitor is the one that refused them. */
			for (App *w = a->host->windows; w; w = w->next)
				if (w->backend_state)
					refused_clear(&w->backend_state->outputs_refused, s);
		} else {
			s = (int)fnl_atomic_load_u32(&hs->output_count);
			if (s >= KMS_MAX_OUTPUTS) {
				if (!hs->slots_warned)
					fnl_log(FNL_LOG_WARN,
							"KMS: %s plugged in, and no "
							"slot is left for it: %d monitors have been "
							"seen",
							o.name, KMS_MAX_OUTPUTS);
				hs->slots_warned = true;
				continue;
			}
			output_fill(hs->card_fd, &o, type);
			hs->outputs[s] = o;
			fnl_atomic_store_u32(&hs->output_count, (uint32_t)s + 1);
		}
		came = true;
		fnl_log(FNL_LOG_INFO, "KMS: %s plugged in%s, %d mode%s",
				hs->outputs[s].name, again ? " again" : "",
				hs->outputs[s].mode_count,
				hs->outputs[s].mode_count == 1 ? "" : "s");
	}
	/* Away too long, or gone some other way meanwhile: unplugged -- but for
	 * one away for other modes whose connector was not read this pass, made
	 * gone with no read it would have no slot made for its monitor, which
	 * stayed connected and sends no hotplug: given another away's time, as
	 * one that left, whose next read settles it. */
	for (int s = 0; s < KMS_MAX_OUTPUTS; s++) {
		if (!((away >> s) & 1u))
			continue;
		if ((gone >> s) & 1u) {
			away &= ~(1u << s);
			hs->away_changed &= ~(1u << s);
		} else if (now >= hs->away_until[s] &&
				   ((hs->away_changed >> s) & 1u) && !((seen >> s) & 1u)) {
			hs->away_changed &= ~(1u << s);
			hs->away_until[s] = now + KMS_AWAY_S;
		} else if (now >= hs->away_until[s]) {
			away &= ~(1u << s);
			hs->away_changed &= ~(1u << s);
			gone |= 1u << s;
			fnl_log(FNL_LOG_INFO, "KMS: %s unplugged", hs->outputs[s].name);
		}
	}
	/* A doubt over HDR ends with its time, answered or not, or the pump
	 * would wake for it for ever; and with its output, which is looked at as
	 * it comes back. */
	for (int s = 0; s < KMS_MAX_OUTPUTS; s++)
		if ((((gone | away) >> s) & 1u) || now >= hs->hdr_ask[s])
			hs->hdr_short &= ~(1u << s);
	fnl_atomic_store_u32(&hs->outputs_away, away);
	/* A move owed to an output away: made now it is back, dropped if it is
	 * gone instead. The window that asked is the one it was owed to. */
	int owed = -1;
	if (hs->away_owed >= 0 && !((away >> hs->away_owed) & 1u)) {
		/* Back with other modes it is another slot, as a window's own
		 * output is followed to (window_rehome()). */
		if ((gone >> hs->away_owed) & 1u)
			owed = slot_live(p, hs->outputs[hs->away_owed].connector_id,
							 gone | away);
		else
			owed = hs->away_owed;
		if (owed < 0)
			fnl_log(FNL_LOG_INFO,
					"KMS: %s did not come back; the window "
					"stays where it is",
					hs->outputs[hs->away_owed].name);
		hs->away_owed = -1;
	}
	if (gone == was_gone && !came && owed < 0 && !back)
		return;
	fnl_atomic_store_u32(&hs->outputs_gone, gone);

	if (owed >= 0) {
		/* The window that asked is the one it was owed to; a window gone
		 * since takes the move with it rather than giving it to whichever
		 * window this pump was handed. */
		App *tw = hs->away_owed_app;
		bool live = false;
		for (App *w = a->host->windows; w && !live; w = w->next)
			live = w == tw && w->backend_state;
		if (live)
			output_pick(tw, owed);
	}
	/* While the ask is still owed its window stays with it (a window that
	 * closes drops both, kms_window_close()), or a rescan reached for
	 * another output would leave the move no one to give it to. */
	if (hs->away_owed < 0)
		hs->away_owed_app = NULL;

	/* Every window whose output went moves to one still on -- the first no
	 * other window holds -- and one whose output came back sets its mode
	 * again (its CRTC may have gone dark with the monitor). A window with
	 * nowhere to go draws nothing until an output comes
	 * (kms_window_on_screen()). */
	for (App *w = a->host->windows; w; w = w->next) {
		struct BackendState *q = w->backend_state;
		if (!q)
			continue;
		const int out = KMS_SEL_OUT(fnl_atomic_load_u32(&q->sel_want));
		if ((gone >> out) & 1u) {
			window_rehome(w, gone, away, true);
			continue;
		}
		if ((((was_gone | revived) >> out) & 1u) &&
			!((gone >> out) & 1u)) {
			(void)fnl_atomic_add_u32(&q->scan_resets, 1);
			app_surface_remake(w);
			cursor_moved(w);
			publish_mode(w);
		}
	}
	/* The keyboard's window left on no output -- nowhere else for it to
	 * go -- hands the keyboard and pointer to one that is on one, as a
	 * close does, rather than keep the keys until the pointer moves. */
	if (hs->focus && !in_reach(hs->focus))
		focus_on_screen(a, NULL, false);
	/* The lists changed under the titlebar -- every window's, since the
	 * outputs are the host's card's and each bar draws the same list. A
	 * monitor that came or went is FNL_EVENT_OUTPUT_LIST's; one that only
	 * came back from away is not. */
	const bool listed = gone != was_gone || came;
	for (App *w = a->host->windows; w; w = w->next) {
		if (listed)
			app_publish_outputs_changed(w);
		fnl_invalidate(w);
	}
}

/* ---- the console's own drawing ------------------------------------------
 *
 * The program's VT in graphics mode (KDSETMODE KD_GRAPHICS) while the card
 * is ours, as Xorg and weston put theirs: in text mode the console keeps
 * drawing -- its cursor blinks every 200 ms -- on the outputs the window
 * does not take, and on amdgpu each redraw is a commit of the card's that
 * held a vblank flip of the window's a refresh (black's RX 580, the console
 * on HDMI-A-1: 452 to 475 of 480 refreshes with a new frame, 480 in
 * graphics mode). The kernel lets a process set the mode of its own
 * controlling terminal, so this is a program started on the console's VT;
 * one started over ssh or by a service has none and changes nothing. A
 * VT left in graphics mode is a blank console, so the mode is the host's
 * close's to put back -- which SIGINT, SIGTERM and SIGHUP reach where the
 * caller asked for the library's handlers (FnlInitDesc::
 * install_signal_handlers, off by default), or its own handler where it has
 * one -- and else the handler's that ends the program (console_crash()): a
 * crash's, and a signal's whose default action ends the process. SIGKILL
 * leaves it, as it leaves Xorg's and weston's: only a process of its own
 * could watch for that. DESIGN *The console stops drawing*. */

/* The VT's descriptor, -1 for none: the crash handler's to read, which can
 * reach no App. One card a process, so one VT. sig_atomic_t rather than an
 * FnlAtomicU32, whose inline helper is compiled for the tree's -march
 * (CRASH_BASELINE). Written before the handlers go in and after they come
 * out, each a system call between it and any read. */
static volatile sig_atomic_t crash_vt = -1;

/* The process that set the mode, written with crash_vt. A child forked
 * without an exec inherits the handlers and the descriptor, and one that
 * dies of a signal -- a worker the program kills -- is not the program
 * ending: its handler puts nothing back. */
static pid_t crash_pid;

/* The signals that end the process, and what each was before ours: put back
 * by the handler before it hands the signal on, and by console_loud() where
 * ours is still the one installed. The first CRASH_FAULTS are a crash's,
 * taken whatever was there and handed on to it. The rest end the process by
 * their default action alone, and are taken only where that is still
 * theirs: a handler the program has is its own close's, and a signal it
 * ignores is one it was asked to survive. SIGTRAP and SIGSYS are among
 * those, since a handler for them -- a debugger's helper, a seccomp
 * emulation -- returns and the program runs on. */
static const int CRASH_SIGS[] = {
	SIGSEGV, SIGBUS,  SIGABRT, SIGILL,  SIGFPE,
	SIGHUP,  SIGINT,  SIGQUIT, SIGTERM, SIGPIPE, SIGALRM, SIGUSR1, SIGUSR2,
	SIGTRAP, SIGSYS,  SIGXCPU, SIGXFSZ, SIGVTALRM, SIGPROF,
	/* Linux's own that end a process by default: an O_ASYNC descriptor's,
	 * a UPS daemon's, the coprocessor's. FreeBSD ignores SIGIO and has no
	 * SIGPWR, and its SIGEMT ends one. The real-time signals end one too
	 * and are left out: SIGRTMIN is a call on glibc, not a constant this
	 * table can hold, and nothing sends one to a program not asking. */
#if defined(__linux__) && defined(SIGIO)
	SIGIO,
#endif
#if defined(__linux__) && defined(SIGPWR)
	SIGPWR,
#endif
#if defined(__linux__) && defined(SIGSTKFLT)
	SIGSTKFLT,
#endif
#if defined(SIGEMT)
	SIGEMT,
#endif
};
#define CRASH_FAULTS 5
#define CRASH_N (sizeof CRASH_SIGS / sizeof CRASH_SIGS[0])
static struct sigaction crash_prev[CRASH_N];
/* Ours as installed for each, to put back after a handler before it took a
 * fault and returned (console_crash()). */
static struct sigaction crash_ours[CRASH_N];
/* Whether the handler before ours has returned from this signal with its
 * disposition kept: a fault it recovers from, as a JIT's or a garbage
 * collector's handler does, and so a handler called before the console is
 * touched from then on. Set by the handler, cleared at the install. */
static volatile sig_atomic_t crash_recovers[CRASH_N];
/* Whether a handler set after ours was there at the close, which then
 * left it (crash_handlers_remove()): one that chains to the handler it
 * found calls ours, and ours, installed again over it, would call it back
 * without end. Its signal is not taken again -- ours is in its chain
 * already, and crash_prev still what was before ours. */
static bool crash_wrapped[CRASH_N];

/* The default disposition, static and so zeroed: SIG_DFL is 0 and an empty
 * mask no bits on both systems. */
static const struct sigaction crash_dfl;

/* The crash handler compiled for the processor's first level, whatever the
 * tree's -march: a SIGILL is often a binary built for more than the CPU it
 * runs on, and a handler with an instruction of that level in it faults
 * again, which the kernel ends with the default action before the console
 * is put back. At x86-64-v3 gcc 16 copied a struct sigaction with AVX
 * (vmovdqu on ymm), so nothing here is copied either. */
#if defined(__x86_64__) && defined(__GNUC__)
#define CRASH_BASELINE __attribute__((target("arch=x86-64")))
#else
#define CRASH_BASELINE
#endif

/* What was typed on a keyboard not grabbed let go (console_loud() says
 * why) -- where this process may: tcflush() on its controlling terminal
 * from a background job is answered with SIGTTOU, which stops the process
 * there with the VT in graphics mode and the keyboards grabbed, and the
 * flush is tried again at every SIGCONT. A VT that is not its controlling
 * terminal, where tcgetpgrp() fails, has no such test. Safe in a handler. */
CRASH_BASELINE static void vt_flush(int vt)
{
	const pid_t fg = tcgetpgrp(vt);
	if (fg < 0 || fg == getpgrp())
		(void)tcflush(vt, TCIFLUSH);
}

/* The console's mode, from a handler: the VT's descriptor read once, and
 * nothing done in a process that did not set it. */
CRASH_BASELINE static void crash_mode(int mode)
{
	const int vt = crash_vt;
	if (vt >= 0 && getpid() == crash_pid) {
		if (mode == KD_TEXT)
			vt_flush(vt);
		(void)ioctl(vt, KDSETMODE, mode);
	}
}

/* Text mode, then the signal handed on as though this were never in the
 * way: to the handler before ours, called with what the kernel gave -- a
 * sanitizer's report reads the faulting context from it -- or else to the
 * disposition before, by raising it anew: blocked while this runs, it is
 * delivered under that disposition as this returns, before a faulting
 * instruction runs again. Raised whether a fault or a process sent it,
 * since si_code does not tell them apart portably -- SI_USER is 0 on Linux
 * and 0x10001 on FreeBSD, where a test for a code at most 0 returned into
 * a kill(1)'s SIGSEGV and the program ran on. A termination signal's
 * disposition before was the default, so it takes the same path.
 *
 * A handler before ours that returns has either handed the signal on --
 * put another disposition in its place, the default most often, for the
 * fault to meet again -- or taken it: a JIT's guard page, a collector's
 * write barrier, after which the program runs on. Taken is its own
 * disposition still there as it returns, and then ours goes back in and
 * the console back to graphics mode, where text mode left it drawing over
 * a running program and the next crash with no handler of ours. Text mode
 * goes first all the same, as a handler may never return -- a sanitizer's
 * report ends in _exit(), as does many a program's own -- but not once
 * the handler has taken this signal: a runtime that faults by design
 * would switch the mode twice a fault, and its fatal faults end by
 * abort(), whose SIGABRT is ours, or by handing on, which this sees.
 * Every call here is a system call, safe in a handler. */
CRASH_BASELINE static void console_crash(int sig, siginfo_t *info, void *ctx)
{
	for (size_t i = 0; i < CRASH_N; i++) {
		if (CRASH_SIGS[i] != sig)
			continue;
		const struct sigaction *prev = &crash_prev[i];
		const bool handler =
			prev->sa_handler != SIG_DFL && prev->sa_handler != SIG_IGN;
		const bool first = !crash_recovers[i];
		if (!handler || first)
			crash_mode(KD_TEXT);
		/* A one-shot handler before ours is called as the kernel would
		 * call it, its disposition already the default, so one that
		 * raises the signal again ends the program rather than running
		 * twice. sa_handler and sa_sigaction share their storage on
		 * Linux and FreeBSD, so SIG_DFL and SIG_IGN read the same
		 * either way and are never called. */
		const bool once = (prev->sa_flags & SA_RESETHAND) != 0;
		(void)sigaction(sig, once ? &crash_dfl : prev, NULL);
		if (!handler) {
			(void)raise(sig);
			return;
		}
		if (prev->sa_flags & SA_SIGINFO)
			prev->sa_sigaction(sig, info, ctx);
		else
			prev->sa_handler(sig);
		/* Returned. Read, not copied: a local the kernel fills. Never taken
		 * where it is SIGABRT: abort() puts the default back and raises it
		 * again whatever the handler did, and graphics mode put back here
		 * would be the mode the process dies in. Nor once the console is
		 * given back (crash_vt -1): reached through a chain a handler
		 * installed after ours, this is a pass-through, and the handler
		 * before it is the one to leave in place. */
		struct sigaction now;
		if (!once && sig != SIGABRT && crash_vt >= 0 &&
			sigaction(sig, NULL, &now) == 0 &&
			now.sa_handler == prev->sa_handler) {
			crash_recovers[i] = 1;
			(void)sigaction(sig, &crash_ours[i], NULL);
			if (first)
				crash_mode(KD_GRAPHICS);
		} else if (!first) {
			crash_mode(KD_TEXT);
		}
		return;
	}
}

static void crash_handlers_install(void)
{
	struct sigaction sa = { 0 };
	sa.sa_sigaction     = console_crash;
	sigemptyset(&sa.sa_mask);
	for (size_t i = 0; i < CRASH_N; i++) {
		crash_recovers[i] = 0;
		struct sigaction cur;
		if (sigaction(CRASH_SIGS[i], NULL, &cur) != 0)
			continue;
		/* Ours already: a wrapper put it back, or never took it. */
		if ((cur.sa_flags & SA_SIGINFO) && cur.sa_sigaction == console_crash) {
			crash_wrapped[i] = false;
			continue;
		}
		/* Wrapped at the last close, and a handler still there: it may be
		 * the one whose chain reaches ours. Gone back to a default, the
		 * mark is spent, and the signal taken afresh. */
		if (crash_wrapped[i] &&
			((cur.sa_flags & SA_SIGINFO) ||
			 (cur.sa_handler != SIG_DFL && cur.sa_handler != SIG_IGN)))
			continue;
		crash_wrapped[i] = false;
		crash_prev[i]    = cur;
		if (i >= CRASH_FAULTS && ((crash_prev[i].sa_flags & SA_SIGINFO) ||
								  crash_prev[i].sa_handler != SIG_DFL)) {
			crash_ours[i] = crash_dfl; /* not taken */
			continue;
		}
		/* A stack overflowed is a SIGSEGV with no stack to run on, so
		 * ours runs where the handler before it ran: on the alternate
		 * stack a sanitizer or the caller set, by that handler's own
		 * flags. SA_ONSTACK is XSI's, which app.h's POSIX leaves out of
		 * glibc's headers, so it is carried over rather than named, and
		 * only the two that would change how ours runs are left out.
		 * With no handler before, an overflow ends as it would without
		 * ours. */
		sa.sa_flags = SA_SIGINFO |
					  (crash_prev[i].sa_flags & ~(SA_RESETHAND | SA_NODEFER));
		/* And with its mask: ours calls it directly, under the signals
		 * the kernel blocked for ours, and one that asked for others
		 * blocked while it ran would otherwise run without them. */
		sa.sa_mask    = crash_prev[i].sa_mask;
		crash_ours[i] = sa;
		(void)sigaction(CRASH_SIGS[i], &sa, NULL);
	}
}

/* Each disposition put back where ours is still the one installed: a
 * handler the caller set after ours is the caller's, and stays. */
static void crash_handlers_remove(void)
{
	for (size_t i = 0; i < CRASH_N; i++) {
		struct sigaction cur;
		if (sigaction(CRASH_SIGS[i], NULL, &cur) != 0)
			continue;
		if ((cur.sa_flags & SA_SIGINFO) && cur.sa_sigaction == console_crash)
			(void)sigaction(CRASH_SIGS[i], &crash_prev[i], NULL);
		else if (crash_ours[i].sa_sigaction == console_crash &&
				 ((cur.sa_flags & SA_SIGINFO) ||
				  (cur.sa_handler != SIG_DFL && cur.sa_handler != SIG_IGN)))
			crash_wrapped[i] = true;
	}
}

/* Text mode at the end of a process that never reached the host's close:
 * exit() from a callback, or a main that returns without fnl_shutdown().
 * The card closes with the process and the VT stays in graphics mode, which
 * the console draws nothing on and the kernel's automatic switching does not
 * leave (DESIGN *KMS: no window server*). Nothing once console_loud() has
 * forgotten the descriptor, nor in a child forked without an exec
 * (crash_mode()). A shared object's handler runs at its dlclose(), on glibc
 * and on FreeBSD alike, so none is left to call into unmapped code. */
static void console_at_exit(void)
{
	crash_mode(KD_TEXT);
}

/* Registered once a process: atexit() has no removal. */
static bool console_at_exit_set;

/* And at a sanitizer's report that ends the process without a signal or
 * exit() -- ASan's, and UBSan's beside it, end in an _exit() of their own.
 * Only in a tree built with one, which is a checker tree: the runtime keeps
 * one such callback a process and says nothing of one already set, so in a
 * caller's build this would take the place of the caller's. */
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define KMS_SANITIZED
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define KMS_SANITIZED
#endif
#endif
#ifdef KMS_SANITIZED
void __sanitizer_set_death_callback(void (*callback)(void));
#endif

static void console_quiet(struct BackendHostState *hs)
{
	const int fd = open("/dev/tty", O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (fd < 0)
		return; /* no controlling terminal */
	/* A pseudo-terminal answers KDGETMODE with an error, and a VT already
	 * in graphics mode is another program's to put back. The handlers go
	 * in first, so no crash finds the mode set and nobody to put it back. */
	int mode = -1;
	if (ioctl(fd, KDGETMODE, &mode) < 0 || mode != KD_TEXT) {
		close(fd);
		return;
	}
	crash_vt  = fd;
	crash_pid = getpid();
	crash_handlers_install();
	if (ioctl(fd, KDSETMODE, KD_GRAPHICS) < 0) {
		crash_handlers_remove();
		crash_vt = -1;
		close(fd);
		return;
	}
	hs->vt_fd = fd;
	if (!console_at_exit_set) {
		console_at_exit_set = atexit(console_at_exit) == 0;
#ifdef KMS_SANITIZED
		__sanitizer_set_death_callback(console_at_exit);
#endif
	}
	fnl_log(FNL_LOG_INFO, "KMS: the console's VT is in graphics mode until "
						  "the close");
}

static void console_loud(struct BackendHostState *hs)
{
	if (hs->vt_fd < 0)
		return;
	/* What was typed meanwhile on a keyboard not grabbed -- the account
	 * not in group input, or the moment between this mode and the grab --
	 * went to the VT, which nothing read and graphics mode hid: let go, and
	 * not run by the shell the program returns to as though typed there. */
	vt_flush(hs->vt_fd);
	if (ioctl(hs->vt_fd, KDSETMODE, KD_TEXT) < 0)
		fnl_log(FNL_LOG_WARN, "KMS: the console's VT would not go back to "
							  "text mode: %s",
				strerror(errno));
	/* The handlers out and the descriptor forgotten before it is closed:
	 * a crash after this has nothing to put back. */
	crash_handlers_remove();
	crash_vt = -1;
	close(hs->vt_fd);
	hs->vt_fd = -1;
}

/* ---- the seam ------------------------------------------------------------ */

/* The host's half: the card and its outputs, the event loop, the inputs and
 * the layout. One card a process -- SET_MASTER succeeds for one holder --
 * and one keyboard and pointer, so these are the host's; a window is a
 * selection of one of the card's outputs and its own scanout. A machine
 * this backend refuses (no output, a card in another program's hands) is a
 * display the caller steps past, so every failure here is FNL_ERR_NO_DISPLAY
 * up to a real error. */
static void kms_host_close(App *a);

static FnlResult kms_host_open(App *a)
{
	struct BackendHostState *hs = calloc(1, sizeof *hs);
	if (!hs)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"out of memory for the KMS host state");
	a->host->backend_host = hs;
	/* The modifier roles of the usual keys, before any layout is read: a
	 * keymap that fails to load keeps Shift, Ctrl, Alt and the locks. */
	keymap_note_roles(hs);
	loop_init(&hs->loop);
	hs->wake.fd = hs->wake.wfd = -1;
	hs->card_fd = hs->inotify_fd = hs->uevent_fd = hs->devd_fd = -1;
	hs->vt_fd                                   = -1;
	hs->away_owed                               = -1;
	fnl_mutex_init(&hs->flip_lock);
	fnl_mutex_init(&hs->crtc_lock);
	fnl_mutex_init(&hs->ev_lock);

	/* Every step conditional, and every failure unwinds through
	 * kms_host_close() here: a NO_DISPLAY refusal (no output, a card held by
	 * another program) makes fnl_init() step to the next backend without
	 * calling host_close() on this one. */
	FnlResult rc = loop_wake_create(&hs->wake);
	/* The card, and the outputs the open found on it: the window picks
	 * one of them next (kms_window_open). */
	if (rc == FNL_OK)
		rc = open_output(hs);
	if (rc < 0) {
		kms_host_close(a);
		return rc;
	}
	/* The card is ours: the console stops drawing. It stays on screen until
	 * the first frame replaces it, unchanging. */
	console_quiet(hs);
	/* The card's atomic state, where the driver offers it. NULL leaves every
	 * mode set, flip and darkening to the legacy ioctls, which is nouveau
	 * without nouveau.atomic=1 and any driver that never took atomic. */
	hs->atomic = kms_atomic_enable(hs->card_fd);
	if (hs->atomic) {
		fnl_log(FNL_LOG_INFO, "KMS: atomic commits on card%d",
				hs->card_index);
	}

#if defined(__linux__)
	hs->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (hs->inotify_fd < 0) {
		kms_host_close(a);
		return fnl_fail(FNL_ERR_SYSTEM, "inotify_init1() failed: %s",
						strerror(errno));
	}
	/* Watched before the scan, so a device that appears between the two is
	 * reported rather than missed; inputs_scan() takes each node once. */
	if (inotify_add_watch(hs->inotify_fd, "/dev/input",
						  IN_CREATE | IN_ATTRIB) < 0)
		fnl_log(FNL_LOG_WARN,
				"KMS: /dev/input is not watched (%s); a "
				"device plugged in later is not read",
				strerror(errno));
	rc = loop_create(&hs->loop, hs->inotify_fd, hs->wake.fd);
#else
	/* No inotify here: the set watches the wakeup, and /dev/input and the
	 * card's outputs are looked at again on a deadline. */
	hs->inotify_fd = -1;
	hs->rescan_due = now_seconds() + KMS_RESCAN_S;
	rc = loop_create(&hs->loop, -1, hs->wake.fd);
#endif
	if (rc < 0) {
		kms_host_close(a);
		return rc;
	}
	uevent_open(hs);

	keymap_load(hs);
	return FNL_OK;
}

/* The window's half: the selection it is, its cursor plane and its initial
 * figures. The host's card, inputs and event loop are already up. */
static FnlResult kms_window_open(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	/* A window is an output, and one card is a process's: a second window is
	 * a second output, never a second card, so it takes an output no other
	 * window holds; two windows on one output are refused for want of a way
	 * to show both (DESIGN *A second window*). */
	int out;
	if (a->host->windows == a) {
		out = hs->first_output;
	} else {
		const uint32_t held = held_by_others(a, -1);
		/* Away as well as gone: an output whose monitor is asleep is still
		 * listed, and opening a window on it shows nothing for as long as
		 * the away lasts. */
		const uint32_t gone =
			fnl_atomic_load_u32(&hs->outputs_gone) |
			fnl_atomic_load_u32(&hs->outputs_away);
		const int n         = (int)fnl_atomic_load_u32(&hs->output_count);
		out                 = -1;
		for (int o = 0; o < n && out < 0; o++)
			if (!((gone >> o) & 1u) && !((held >> o) & 1u))
				out = o;
		if (out < 0)
			return fnl_fail(FNL_ERR_UNSUPPORTED,
							"KMS: every output is another window's; a second "
							"window needs one free (DESIGN *A second window*)");
	}
	struct BackendState *p = calloc(1, sizeof *p);
	if (!p)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"out of memory for the KMS backend state");
	a->backend_state = p;
	p->host          = hs;
	p->flip_wake[0] = p->flip_wake[1] = -1;
	fnl_cond_init(&p->set_wake);
	{
		/* Close-on-exec as it is made, not by an fcntl() after: another
		 * window's thread may fork the driver's helper meanwhile
		 * (kms_driver.c), which would keep the pair open. A socket pair, as
		 * pipe2() is not declared here without _GNU_SOURCE. */
		int w[2];
		if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0,
					   w) == 0) {
			p->flip_wake[0] = w[0];
			p->flip_wake[1] = w[1];
		}
	}
	/* In the host's flip list from before its first frame: a completion is
	 * routed by the list, whichever window's thread reads it. */
	p->flip_app = a;
	fnl_mutex_lock(&hs->flip_lock);
	p->flip_next     = hs->flip_windows;
	hs->flip_windows = p;
	fnl_mutex_unlock(&hs->flip_lock);
	/* A second window means the direct-scanout display cannot be shared on
	 * the one device: the whole host draws by the copy path from here, and a
	 * window already showing lets its display go on its next build
	 * (surface_kms.c). Already on: the remakes are owed from the window that
	 * turned it on, and this one builds on the copy path anyway. */
	if (a->host->windows != a &&
		!fnl_atomic_load_bool(&hs->force_copy)) {
		fnl_atomic_store_bool(&hs->force_copy, true);
		p->force_copy_set = true;
		for (App *w = a->host->windows; w; w = w->next)
			app_surface_remake(w);
	}
	/* This window's selection: its output at the preferred mode, until a move
	 * says otherwise. */
	const int sel = KMS_SEL(out, hs->outputs[out].mode_pref);
	fnl_atomic_store_u32(&p->sel_want, (uint32_t)sel);
	fnl_atomic_store_u32(&p->sel_good, (uint32_t)sel);
	/* The host's held set: this window's output from here. */
	outputs_hold(hs, -1, out);
	p->disp_out = p->surf_sel = p->scan_sel = p->hdr_out = -1;
	p->scan_held = -1;
	p->scan_front = p->scan_prev = -1;
	/* The choices fnl_init() read from the environment, before the first
	 * adoption sizes the window by them. */
	fnl_atomic_store_u32(&p->aspect, fnl_atomic_load_u32(&a->aspect_fit));
	fnl_atomic_store_u32(&p->overscan, fnl_atomic_load_u32(&a->overscan_fit));
	fnl_atomic_store_u32(&p->rates, fnl_atomic_load_u32(&a->rates_fit));
	mode_adopt(p, sel);
	cursor_init(p);
	/* The cursor plane is the library's own, so an image is a buffer like a
	 * glyph's: shown wherever a glyph is, cropped to the plane where larger
	 * (image_make()). A buffer the kernel will not make is that image's
	 * answer, said in the log, and not a reason to say false for the next. */
	fnl_atomic_store_bool(&a->cursor_image_ok, true);
	/* The window is the output, and nothing will ever say otherwise. */
	a->is_maximized = true;
	publish_mode(a);

	/* The pointer in the middle of this window's output, and shown there if
	 * this window is the one the keyboard and pointer are with: the first
	 * window, or one the pointer has since come to (focus_set()). */
	p->ptr_x = p->mode_w / 2.0;
	p->ptr_y = p->mode_h / 2.0;
	a->ptr_x = px_to_ptf(p->ptr_x, want_s120(a));
	a->ptr_y = px_to_ptf(p->ptr_y, want_s120(a));
	if (!hs->focus) {
		hs->focus = a;
		hs->gx    = p->mode_w / 2.0;
		hs->gy    = p->mode_h / 2.0;
		kms_cursor_changed(a);
	}

	/* The devices, now that there is a window whose held set they seed: a
	 * key already down is seeded without acting on it. A second window finds
	 * them already open and grabbed. */
	inputs_scan(a);
	if (!hs->input_count)
		fnl_log(FNL_LOG_WARN, "KMS: no keyboard or pointer this user may "
							  "read (/dev/input/event*, group input)");

	/* The keyboard is the focused window's: the first has it, a second waits
	 * for the pointer to come to its output. */
	app_publish_focus(a, hs->focus == a);
	app_post_focus(a, hs->focus == a);
	return FNL_OK;
}

/* [main] The last window gives the console back, first of its close: the
 * pointer taken off in the same commit (crtcs_restore()), and the vblank not
 * waited for. Taken off alone, by the focus's move, the pointer's commit
 * left the CRTC busy and the restore a vblank behind it. Not earlier, as
 * the swapchain goes (VkBridge::scanout_take): the last frame's flip is
 * still pending there, and the restore waited for it -- 23 ms of the Pi's
 * exit and 11 of schenker's, the time the close no longer took. The mover
 * stops first, so that no move of its follows the restore onto the CRTC. */
static void console_back(App *a)
{
	struct BackendState *p = a->backend_state;
	cursor_quiesce(p);
	cursor_mover_stop(p);
	/* A pointer the restore's commit cannot take -- its CRTC has no cursor
	 * plane the atomic table knows, and the legacy ioctl put it there -- is
	 * taken off first, which leaves nothing pending (vc4's); after the
	 * restore it waited out the restore's vblank and one of its own. */
	const bool plane = p->host->atomic &&
					   kms_atomic_cursor_at(p->host->atomic, p->cursor_on);
	if (p->cursor_on && !plane) {
		cursor_hide(p, true);
		p->glyph_shown = KMS_GLYPH_NONE;
	}
	fnl_mutex_lock(&p->host->crtc_lock);
	flip_wait(a, FLIP_WAIT_MS);
	flip_give_up(a);
	crtcs_restore(p, false);
	fnl_mutex_unlock(&p->host->crtc_lock);
}

/* The window's close: its scanout and its part of the display's state. The
 * host's card, inputs and event loop stay for the windows beside it and go
 * in kms_host_close(). */
static void kms_window_close(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p)
		return;
	/* Whether this window ever joined the host's registry. A creation that
	 * fails after its output was taken has not, and must not give the
	 * console back over the windows that are still open. */
	bool joined = false;
	for (const App *w = a->host->windows; w && !joined; w = w->next)
		joined = w == a;
	/* The output it held is the host's no longer, joined or not. */
	outputs_hold(p->host, p->out_cur, -1);
	/* The output's colour statement goes with the window: left, it
	 * outlives this program on a connector the console or the next program
	 * now shows in. Before the console comes back, which would otherwise
	 * show under it and then wait out its own restore for the commits that
	 * take it away. clear() destroys the blob with it. */
	if (p->host->card_fd >= 0 && (p->hdr_set || p->hdr_blob || p->hdr_n)) {
		fnl_mutex_lock(&p->host->crtc_lock);
		if (p->hdr_set)
			scan_hdr_clear(a, 0);
		hdr_flush(p); /* owed to a set that will not come */
		if (p->hdr_blob) {
			struct drm_mode_destroy_blob db = { .blob_id = p->hdr_blob };
			drm_ioctl(p->host->card_fd, DRM_IOCTL_MODE_DESTROYPROPBLOB, &db);
			p->hdr_blob = 0;
		}
		fnl_mutex_unlock(&p->host->crtc_lock);
	}
	const bool console = p->host->card_fd >= 0 && gives_console_back(a);
	if (console)
		console_back(a);
	/* Its contacts cancelled, the pointer's press with them, while its
	 * state is still there to say so: a contact keeps the window it landed
	 * in, which must not outlive it. */
	for (int i = 0; i < p->host->input_count; i++) {
		if (p->host->inputs[i].kind & KMS_TOUCH)
			touches_cancel(&p->host->inputs[i], a);
		if (p->host->inputs[i].pen_win == a)
			p->host->inputs[i].pen_win = NULL;
	}
	/* The keyboard and pointer move to a window still open, before this
	 * one's cursor and state go. */
	if (p->host->focus == a)
		focus_on_screen(a, a, true);
	if (fnl_atomic_load_ptr(&p->host->display_owner) == a) {
		fnl_atomic_store_ptr(&p->host->display_owner, NULL);
		fnl_atomic_store_bool(&p->host->display_lent, false);
	}
	if (p->host->clip_owner == a)
		p->host->clip_owner = NULL;
	/* A move to another output asked for by this window goes with it: the
	 * rescan would otherwise give its address to a later window. */
	if (p->host->away_owed_app == a) {
		p->host->away_owed     = -1;
		p->host->away_owed_app = NULL;
	}
	cursor_free(p);
	if (p->host->card_fd >= 0) {
		/* The CRTC and scan ioctls below are the render thread's under
		 * crtc_lock (kms_scan_show(), kms_output_off()): a close on the
		 * main thread that runs them without it races another window's
		 * flip -- an RMFB or SETCRTC on a buffer that thread is mid-flip
		 * on. The lock is the outermost, as the order has it. */
		fnl_mutex_lock(&p->host->crtc_lock);
		if (!console) {
			flip_wait(a, FLIP_WAIT_MS);
			flip_give_up(a);
			/* A window closed beside others gives its output the console
			 * the open found there, as one that moves off it does
			 * (kms_output_off()): its buffers released under the plane
			 * would otherwise take the CRTC down with no picture. The
			 * last window's close gives back every output at once
			 * (console_back()). The output it last showed on, which a move not
			 * yet drawn leaves its buffers on, rather than the one it wants. */
			const int out =
				p->scan_sel >= 0 ? KMS_SEL_OUT(p->scan_sel) : p->out_cur;
			const uint32_t crtc =
				joined && out >= 0 && out < KMS_MAX_OUTPUTS &&
						p->host->outputs[out].connector_id
					? connector_live_crtc(p->host->card_fd,
										  &p->host->outputs[out])
					: 0;
			if (crtc && scan_shows_ours(p, crtc)) {
				uint32_t conns[KMS_MAX_OUTPUTS];
				const int nconn = crtc_connectors(p->host, crtc, conns);
				(void)output_console_back(p->host, out, crtc, 0, true, conns,
										  nconn);
			}
		}
		scan_release(p, &p->scan_old);
		scan_release(p, &p->scan);
		scan_parked_tidy(p, true);
		fnl_mutex_unlock(&p->host->crtc_lock);
	}
	/* A window that never joined the host is no second window: the host's
	 * next surface may take the display again. Nothing is remade: a window
	 * already presenting by copy stays so whatever it is rebuilt with (its
	 * surface keeps the path, DESIGN *A second window*), and one not yet
	 * moved has the remake kms_window_open() owed it, which now finds
	 * force_copy clear and keeps its display. */
	if (!joined && p->force_copy_set &&
		fnl_atomic_load_u32(&a->host->window_count) == 1)
		fnl_atomic_store_bool(&p->host->force_copy, false);
	/* A window waiting on an output gone may take the one let go of, now its
	 * console is back on it: asked before, its set would race this close's
	 * own on that CRTC. */
	if (joined && !console)
		windows_rehome(a, a);
	/* Out of the host's flip list under its lock, before the state is
	 * freed: a render thread routing a completion holds that lock while it
	 * reads the list. */
	fnl_mutex_lock(&p->host->flip_lock);
	for (struct BackendState **q = &p->host->flip_windows; *q;
		 q = &(*q)->flip_next)
		if (*q == p) {
			*q = p->flip_next;
			break;
		}
	fnl_mutex_unlock(&p->host->flip_lock);
	for (int i = 0; i < 2; i++)
		if (p->flip_wake[i] >= 0)
			close(p->flip_wake[i]);
	fnl_cond_destroy(&p->set_wake);
	free(p);
	a->backend_state = NULL;
}

/* Innermost first and every step conditional: the failure path out of
 * kms_host_open() as well. */
static void kms_host_close(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (!hs)
		return;
	/* The console is given back in kms_window_close(), the window's last
	 * look at the card while its selection still stands; here it draws
	 * again (console_loud()), onto the frame given back, and the card and
	 * the devices go, the devices on threads of their own while this one
	 * lets the card go (inputs_close_begin()). */
	console_loud(hs);
	/* The keyboards' lights back at the console's locks, while they are
	 * still open: left at these, they would say a lock the console does not
	 * have. */
	if (hs->leds_known &&
		(hs->caps_on != hs->console_caps || hs->num_on != hs->console_num)) {
		hs->caps_on = hs->console_caps;
		hs->num_on  = hs->console_num;
		leds_write_to(hs, -1);
	}
	InputClosers closers;
	inputs_close_begin(hs, &closers);
	kms_atomic_disable(hs->atomic);
	hs->atomic = NULL;
	if (hs->inotify_fd >= 0)
		close(hs->inotify_fd);
	if (hs->uevent_fd >= 0)
		close(hs->uevent_fd);
	if (hs->devd_fd >= 0)
		close(hs->devd_fd);
	if (hs->card_fd >= 0)
		close(hs->card_fd);
	inputs_close_end(hs, &closers);
	/* The two a signal handler may still be writing to: see wl_host_close(). */
	if (!app_signals_installed(a)) {
		loop_destroy(&hs->loop);
		loop_wake_destroy(&hs->wake);
	}
	fnl_mutex_destroy(&hs->flip_lock);
	fnl_mutex_destroy(&hs->crtc_lock);
	fnl_mutex_destroy(&hs->ev_lock);
	free(hs);
	a->host->backend_host = NULL;
}

/* ---- a move to another GPU --------------------------------------------------
 *
 * The renderer lets the display go and takes it again, or goes from it to
 * the copy path or back (surface_kms.c), and the display path sets the
 * output's CRTC its own way in between: so the copy path's next frame sets
 * its mode afresh rather than flipping onto a CRTC it no longer set. The
 * pointer needs nothing: its plane was measured whole after a move each
 * way (aspire's HD 530, i915), with nothing done for it. Render thread.
 *
 * And the node's event queue is handed over empty: the next renderer may
 * lend the descriptor to a driver that reads it (events_drain()), so a
 * flip of ours still pending is waited out first, longer than a frame
 * would. But from the display path, its swapchain set aside
 * (BackendState::set_quiet): its driver's thread reads the queue still, no
 * flip of ours is in it, and of two that go for its last completion one
 * waits in read() for good -- this thread, or theirs with the lock that
 * lets go of the display. The first set drains, its commit having waited
 * for that completion (kms_scan_show()). */
static void kms_present_window_renew(App *a)
{
	struct BackendState *p = a->backend_state;
	(void)fnl_atomic_add_u32(&p->scan_resets, 1);
	/* A frame held for the vblank is flipped now, while the CRTC is still
	 * the copy path's, and waited out with the rest below; never after
	 * this, when its time can come onto a CRTC the display path is setting.
	 * Dropped, that vblank showed no new frame wherever the display path's
	 * first could not be drawn by it either: a refresh missed at 19
	 * switches to vsync on in 78 on black. Behind a flip still pending it
	 * is the vblank's after that flip's, which shows a frame, and is
	 * dropped. */
	if (hold_live(p) && !flip_pending_now(a)) {
		const int slot = p->scan_held;
		hold_drop(a);
		scan_flip(a, slot, p->held_index);
	} else {
		hold_drop(a);
	}
	if (!flip_wait(a, FLIP_DRAIN_MS))
		fnl_log(FNL_LOG_WARN,
				"KMS: a flip's event did not come in %d ms; "
				"a driver lent the node may read it",
				FLIP_DRAIN_MS);
	if (!p->set_quiet)
		events_drain(a);
	/* The node is lent to a driver next, which may read a completion still
	 * owing. So the pending flip goes with the drain; the renew owes a
	 * mode set (scan_resets), whose path drains again, and a completion
	 * arriving after this names no pending flip and is dropped. */
	fnl_mutex_lock(&p->host->flip_lock);
	p->flip_pending = false;
	fnl_mutex_unlock(&p->host->flip_lock);
}

static void kms_pump(App *a, int timeout_ms)
{
	struct BackendHostState *hs = app_backend_host(a);
	LoopEvent evs[LOOP_EVENTS];
	/* The pump is the host's and serves every window on it, but `a` is only
	 * whichever window fnl_pump() was handed -- under fnl_run() always the
	 * first. Its per-window work (the cursor recheck after a switch, a refused
	 * selection adopted back) must therefore run for every window on the
	 * registry, not `a` alone, or a second window's cursor would never be
	 * re-placed on its CRTC and its refused mode or output never gone back
	 * from. The host is reached through app_backend_host(a): `a` may be a
	 * window already closed while another is still going (fnl_pump()'s own
	 * comment), and the host is shared. An output away is gone once its time is
	 * up, with or without another uevent to say so, and that clock is the
	 * host's. */
	/* A second window taken away frees the display (kms_window_close() clears
	 * the owner) for the host's next surface; the window that remains stays
	 * on the copy path (DESIGN *A second window*). The count falls in
	 * core, after the window's close, so the pump is what sees it; a window
	 * still opening keeps the path until it joins. Nothing is remade: the
	 * survivor's surface keeps the copy path through any rebuild, so one
	 * here would cost a swapchain and change nothing. */
	if (fnl_atomic_load_bool(&hs->force_copy) &&
		fnl_atomic_load_u32(&a->host->opening) == 0 &&
		fnl_atomic_load_u32(&a->host->window_count) == 1)
		fnl_atomic_store_bool(&hs->force_copy, false);

	/* The keyboard's window closing: its keys and pointer to one still open,
	 * at the first turn after the close was asked for (in_reach()). */
	if (hs->focus && fnl_atomic_load_bool(&hs->focus->should_close))
		focus_on_screen(a, NULL, false);

	const double ask_at = ask_next(hs);
	int wait_ms         = -1;
	for (App *w = a->host->windows; w; w = w->next) {
		const struct BackendState *q = w->backend_state;
		if (q && q->cursor_recheck > 0 &&
			(wait_ms < 0 || CURSOR_RECHECK_MS < wait_ms))
			wait_ms = CURSOR_RECHECK_MS;
	}
	const double rescan_at = hs->rescan_due > 0.0 ? hs->rescan_due : -1.0;
	const int ms = loop_wait_ms(ask_at > 0.0 ? ask_at : -1.0, rescan_at);
	if (ms >= 0 && (wait_ms < 0 || ms < wait_ms))
		wait_ms = ms;
	/* And by the caller's own bound, for a loop that is not fnl_run()'s
	 * (fnl_pump()). */
	if (timeout_ms >= 0 && (wait_ms < 0 || timeout_ms < wait_ms))
		wait_ms = timeout_ms;
	const int n = loop_wait(&hs->loop, evs, LOOP_EVENTS, wait_ms);
	for (App *w = a->host->windows; w; w = w->next) {
		struct BackendState *q = w->backend_state;
		if (q && q->cursor_recheck > 0)
			cursor_recheck(w);
	}
	/* Only those outputs' monitors asked: the time ran out, and nothing else
	 * said a connector changed. */
	if (ask_at > 0.0 && now_seconds() >= ask_at)
		outputs_rescan(a, NULL, 0);
	/* No uevent socket and no inotify: a monitor or a keyboard that came or
	 * went is found by looking again, on the pump's thread -- at this rate
	 * without devd, and once after a node it says was made with it. On
	 * Linux, where the uevent socket could not be had (uevent_none()), the
	 * outputs alone: inotify watches /dev/input. */
	if (hs->rescan_due > 0.0 && now_seconds() >= hs->rescan_due) {
		outputs_changed(a);
#if defined(__linux__)
		hs->rescan_due = now_seconds() + KMS_RESCAN_S;
#else
		for (App *w = a->host->windows; w; w = w->next)
			if (w->backend_state) {
				inputs_scan(w);
				break;
			}
		hs->rescan_due =
			hs->devd_fd >= 0 ? 0.0 : now_seconds() + KMS_RESCAN_S;
#endif
	}
	bool removed = false;
	for (int i = 0; i < n; i++) {
		const int fd = evs[i].fd;
		if (fd == hs->wake.fd) {
			loop_wake_drain(&hs->wake);
			/* The wake names no window: any window the render thread marked
			 * refused is the one to adopt back. */
			for (App *w = a->host->windows; w; w = w->next)
				if (w->backend_state)
					sel_refused_seen(w);
		}
#if defined(__linux__)
		else if (fd == hs->inotify_fd) {
			inputs_hotplug(a);
		} else if (fd == hs->uevent_fd) {
			/* Every uevent there is, drained; one rescan for any number of
			 * this card's. */
			char buf[4096];
			bool ours = false, gpu = false;
			/* The connectors they name, probed alone; every one where
			 * one of ours names none, or more than fit. */
			uint32_t named[8];
			int named_n = 0;
			for (;;) {
				const ssize_t got = recv(hs->uevent_fd, buf, sizeof buf - 1, 0);
				if (got < 0 && errno == ENOBUFS) {
					/* An overrun lost uevents nobody can read now: one of
					 * them may have been ours, or a GPU's. Those queued
					 * after it are read on, so the turn answers both once. */
					ours = gpu = true;
					named_n = -1;
					continue;
				}
				if (got <= 0)
					break;
				buf[got] = '\0';
				uint32_t conn = 0;
				if (uevent_is_ours(hs, buf, (size_t)got, &conn)) {
					ours = true;
					if (!conn || named_n >= (int)(sizeof named / sizeof *named))
						named_n = -1;
					else if (named_n >= 0)
						named[named_n++] = conn;
				}
				gpu |= loop_uevent_is_gpu(a, buf, (size_t)got);
			}
			/* Every window's, as the Wayland backend's: the GPU list
			 * is a window's, and each draws with the GPU that came
			 * or went. */
			if (gpu)
				for (App *w = a->host->windows; w; w = w->next)
					app_gpu_hotplug(w);
			if (ours)
				outputs_rescan(a, named, named_n);
		}
#else
		else if (fd == hs->devd_fd) {
			devd_read(a);
		}
#endif
		else {
			KmsInput *d = input_by_fd(hs, fd);
			if (d && !input_read(a, d)) {
				input_remove(a, d);
				removed = true;
			} else if (!d) {
				/* No device of ours: a caller's watch, which fnl_pump()
				 * dispatches. */
				(void)loop_watch_hit(a->host, &evs[i]);
			}
		}
	}
	/* A node gone and made again within one wait -- a device plugged out
	 * and back in, or a KVM switch's -- was announced before its old
	 * descriptor failed, and taken then for the device still open
	 * (input_open_already()): looked for again, now its name is free. */
	if (removed)
		inputs_scan(a);
}

static void kms_wakeup(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (hs && hs->wake.fd >= 0)
		loop_wake(&hs->wake);
}

/* fnl_watch()'s three, over the host's set (backend/loop.h). */
static bool kms_watch_add(App *a, FnlWatch *w)
{
	return loop_watch_add(&app_backend_host(a)->loop, w);
}

static bool kms_watch_set(App *a, FnlWatch *w, uint32_t was)
{
	return loop_watch_set(&app_backend_host(a)->loop, w, was);
}

static void kms_watch_del(App *a, FnlWatch *w)
{
	loop_watch_del(&app_backend_host(a)->loop, w);
}

/* The output is ours for as long as the program runs -- the keyboard is
 * grabbed, so nobody switches the console away from under it -- and for as
 * long as its monitor is plugged in: with it gone and none to move to, the
 * window draws nothing until one comes (outputs_rescan()). */
static bool kms_window_on_screen(const App *a)
{
	const struct BackendState *p = a->backend_state;
	const int out = KMS_SEL_OUT(fnl_atomic_load_u32(&p->sel_want));
	return !((fnl_atomic_load_u32(&p->host->outputs_gone) >> out) & 1u);
}

/* Nothing can change the size but a mode (set_mode), so the answer is the
 * size there is. */
static void kms_request_size(App *a, int w_pt, int h_pt)
{
	(void)w_pt;
	(void)h_pt;
	publish_mode(a);
}

/* Fullscreen is the titlebar going away; the output stays as it was. */
static void kms_set_fullscreen(App *a, bool on)
{
	if (on == a->is_fullscreen)
		return;
	a->is_fullscreen = on;
	publish_mode(a);
	app_mark_urgent(a);
}

/* Maximized is all there is, and the publish says so again. */
static void kms_set_maximized(App *a, bool on)
{
	(void)on;
	publish_mode(a);
}

static void kms_update_scale(App *a)
{
	publish_mode(a);
}

/* Nothing to move or size the window with, and nobody to hand a drag to. */
static void kms_begin_resize(App *a, Edge edge)
{
	(void)a;
	(void)edge;
}

static void kms_capture(App *a)
{
	struct BackendState *p = a->backend_state;
	if (p->captured)
		return;
	p->captured         = true;
	a->pointer_captured = true;
	for (int i = 0; i < p->host->input_count; i++)
		p->host->inputs[i].have_last = false;
	kms_cursor_changed(a);
	app_reticle_start(a);
	app_reticle_publish(a);
}

/* The desktop point follows the window's own: the host's names where the
 * pointer was last routed, and a relative report after a move that only the
 * window's point knew would put the pointer back there. */
static void host_point_follow(App *a)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = p->host;
	double ox = 0.0, tw, th;
	for (App *o = a->host->windows; o && o != a; o = o->next) {
		const struct BackendState *q = o->backend_state;
		if (q && in_reach(o))
			ox += q->mode_w;
	}
	desktop_size(a, &tw, &th);
	hs->gx = clampd(ox + p->ptr_x, 0.0, tw - 1.0);
	hs->gy = clampd(p->ptr_y, 0.0, th - 1.0);
}

/* The MCP port put the pointer here: the cursor plane, the desktop point,
 * the focus and the shape under it follow, as for a device's motion. The
 * port itself delivers the motion event and the titlebar's drag. A captured
 * pointer is the reticle's, and does not warp. */
static void kms_pointer_warp(App *a, double x_pt, double y_pt)
{
	struct BackendState *p = a->backend_state;
	if (p->captured)
		return;
	const int s120 = want_s120(a);
	p->ptr_x       = clampd(x_pt * s120 / 120.0, 0.0, p->mode_w - 1.0);
	p->ptr_y       = clampd(y_pt * s120 / 120.0, 0.0, p->mode_h - 1.0);
	a->ptr_x       = px_to_ptf(p->ptr_x, s120);
	a->ptr_y       = px_to_ptf(p->ptr_y, s120);
	host_point_follow(a);
	/* Into a window that had not the pointer: it has it now, and the
	 * keyboard with it, as a device's motion across would give them. */
	if (kms_focus(a) != a && in_reach(a))
		focus_set(a, a);
	kms_cursor_changed(a);
}

/* The pointer comes back where the reticle is. */
static void kms_release(App *a)
{
	struct BackendState *p      = a->backend_state;
	if (!p->captured)
		return;
	int cx, cy;
	app_content_px_rect(a, &cx, &cy, NULL, NULL);
	p->ptr_x            = clampd(cx + a->cur_px, 0.0, p->mode_w - 1.0);
	p->ptr_y            = clampd(cy + a->cur_py, 0.0, p->mode_h - 1.0);
	/* Captured motion kept only the window's position, so the host's still
	 * names where the capture began. */
	host_point_follow(a);
	p->captured         = false;
	a->pointer_captured = false;
	for (int i = 0; i < p->host->input_count; i++)
		p->host->inputs[i].have_last = false;
	pointer_moved(a);
	app_reticle_publish(a);
}

/* There is no other program to share a clipboard with, so it is this one's: a
 * paste is what a window of it copied last, or no text, and a window that
 * closes takes what it copied with it, as a Wayland client's does. */
static void kms_clipboard_set(App *a)
{
	app_backend_host(a)->clip_owner = a;
}

static void kms_clipboard_request(App *a)
{
	const App *from = app_backend_host(a)->clip_owner;
	const bool text = from && from->clip_out;
	app_clipboard_deliver(a, text ? from->clip_out : NULL,
						  text ? from->clip_out_len : 0);
}

static void kms_apply_size_bounds(App *a)
{
	(void)a;
}

/* Not chosen inside a session that has a window server, even one that
 * refused: the display is that server's, and a program that took the
 * console from under it -- where a dead server had let go of the DRM node
 * -- would be doing what nobody asked. Named, it is still tried
 * (FNL_BACKEND=kms). */
static const char *kms_absent(void)
{
	static const char *const SERVERS[] = {
		"WAYLAND_DISPLAY",
		"WAYLAND_SOCKET",
		"DISPLAY",
	};
	for (size_t i = 0; i < sizeof SERVERS / sizeof SERVERS[0]; i++) {
		const char *v = getenv(SERVERS[i]);
		if (v && v[0])
			return "a window server's session";
	}
	return NULL;
}

const FnlBackendVtbl fnl_backend_kms = {
	.name            = "KMS",
	.id              = BACKEND_KMS,
	.key             = "kms",
	.absent          = kms_absent,
	.host            = backend_noop_host,
#if defined(__linux__)
	.gpu_drivers     = gpu_driver_list,
	.gpu_driver_set  = gpu_driver_bind,
	.gpu_driver_held = gpu_driver_held,
#else
	/* The NVIDIA/nouveau move is Linux's: sysfs, systemd's socket and the
	 * module loader's tree. There is no move here, so no GPU is offered. */
	.gpu_drivers     = backend_noop_gpu_drivers,
	.gpu_driver_set  = backend_noop_gpu_driver_set,
	.gpu_driver_held = backend_noop_gpu_driver_held,
#endif
	/* No resize edges: there is nothing to resize. */
	.grab_ring = 0,
	/* The present is the throttle; a display swapchain flips on vblank. */
	.invites = false,
	/* The window is the mode: no minimize or maximize, and its size is the
	 * output's mode, chosen with set_mode and set_output. */
	.is_output            = true,
	/* The process's: the card and its outputs, the event loop, the inputs
	 * and the layout, made once; a window is a selection of one output and
	 * its own scanout on them. */
	.host_open            = kms_host_open,
	.host_close           = kms_host_close,
	.window_open          = kms_window_open,
	.window_close         = kms_window_close,
	.pump                 = kms_pump,
	.wakeup               = kms_wakeup,
	.thread_join          = backend_thread_join,
	.watch_add            = kms_watch_add,
	.watch_set            = kms_watch_set,
	.watch_del            = kms_watch_del,
	.check_error          = backend_noop_check_error,
	.flush                = backend_noop,
	.present_pixels       = kms_present_pixels,
	.set_geometry         = backend_noop_set_geometry,
	.ack_configure        = backend_noop_ack_configure,
	.frame_request        = backend_noop,
	.frame_cancel         = backend_noop,
	.present_window_renew = kms_present_window_renew,
	.present_window_hold  = backend_noop,
	.present_due          = kms_present_due,
	.frame_wait           = backend_frame_wait_shown,
	.window_on_screen     = kms_window_on_screen,
	.pointer_warp         = kms_pointer_warp,
	.apply_scale          = backend_noop_apply_scale,
	.request_size         = kms_request_size,
	.nudge_size           = backend_noop,
	.set_fullscreen       = kms_set_fullscreen,
	.set_maximized        = kms_set_maximized,
	.minimize             = backend_noop,
	.modes                = kms_modes,
	.outputs              = kms_outputs,
	.set_mode             = kms_set_mode,
	.set_output           = kms_set_output,
	.set_fit              = kms_set_fit,
	.begin_move           = backend_noop,
	.begin_resize         = kms_begin_resize,
	.apply_size_bounds    = kms_apply_size_bounds,
	.buffer_granularity   = backend_noop_buffer_granularity,
	.update_scale         = kms_update_scale,
	.capture_pointer      = kms_capture,
	.release_pointer      = kms_release,
	.cursor_changed       = kms_cursor_changed,
	.text_input_changed   = kms_text_input_changed,
	.clipboard_set        = kms_clipboard_set,
	.clipboard_request    = kms_clipboard_request,
	/* No window server to tell: the bar is the library's own. */
	.set_title = backend_noop_set_title,
	.set_icon  = backend_noop,
};
