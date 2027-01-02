/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * What a monitor says of itself, and what its modes do beside showing it:
 * the EDID's blocks and the connector's mode list, with no ioctl in this
 * file so tools/fuzz/fuzz_edid.c can replay hostile bytes. kms_edid.h says
 * what is exported.
 */
#include "core/app.h"

#include "backend/kms/kms_edid.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Interlaced and doubled modes are left out of the list: a display surface
 * of one is a field or a half, and no window wants either. The preferred
 * mode is kept whatever it is where its size has no other. */
#define MODE_SKIPPED (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN)

unsigned int kms_refresh_off(const struct drm_mode_modeinfo *m,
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
bool kms_mode_same(const struct drm_mode_modeinfo *x,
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
bool kms_modes_read(KmsOutput *o, const struct drm_mode_modeinfo *in,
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
				kms_refresh_off(m, was_mhz) < kms_refresh_off(pref, was_mhz))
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
		if (!kms_frame_fits(m->hdisplay, m->vdisplay))
			continue;
		int at = -1;
		for (int j = 0; j < count; j++)
			if (kms_mode_same(&list[j], m)) {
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

/* Where a CTA-861 extension's data blocks end. Its byte 2 says: the detailed
 * timings' offset, 4 where there are no data blocks and 0 where there is
 * neither. 0, and an offset the block cannot hold, are taken as 4, no data
 * blocks, as the kernel reads them (cea_db_collection_size()): walked as
 * though the whole block held data blocks, its padding and its timings would
 * be read for an HDR or a video capability block. A block that runs past the
 * end is no block either (the walks' bound). */
int kms_cta_blocks_end(const unsigned char *x)
{
	return x[2] >= 4 && x[2] <= 127 ? x[2] : 4;
}

/* The HDR static metadata block of the EDID's CTA-861 extension, where it
 * has one: whether ST 2084 is among its EOTFs, and its desired-content peak
 * in cd/m² (0 where it names none). `light` is filled in whatever the
 * answer, with that block's other figures and the base block's
 * chromaticities. */
bool kms_edid_hdr_ok(const unsigned char *e, size_t n, unsigned *max_lum,
						KmsLight *light)
{
	*light = (KmsLight){ .frame = -1.0f, .black = -1.0f };
	for (int i = 0; i < 8; i++)
		light->xy[i / 2][i % 2] = -1.0f;
	if (n < 128 || e[0] != 0x00 || e[1] != 0xff || e[2] != 0xff ||
		e[3] != 0xff || e[4] != 0xff || e[5] != 0xff || e[6] != 0xff ||
		e[7] != 0x00)
		return false;
	light->read = true;
	/* The base block's chromaticities, ten bits each: the high eight in a
	 * byte of their own, the low two four to a byte before them. None is
	 * all zero. */
	for (int i = 0; i < 8; i++) {
		const unsigned lo = (e[25 + i / 4] >> (6 - 2 * (i % 4))) & 3u;
		const unsigned v  = ((unsigned)e[27 + i] << 2) | lo;
		if (v)
			light->xy[i / 2][i % 2] = (float)v / 1024.0f;
	}
	/* Every block the blob holds, not e[126]: an HDMI 2.1 sink with more
	 * than one extension says 1 there for older sources and the rest in its
	 * EEODB, which the kernel reads and hands over whole (edid_read()). */
	const int ext = (int)(n / 128u) - 1;
	for (int b = 1; b <= ext; b++) {
		const unsigned char *x = e + (size_t)b * 128u;
		if (x[0] != 0x02) /* a CTA-861 extension block */
			continue;
		const int dtd = kms_cta_blocks_end(x);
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
				/* The frame average alike, and the minimum as a part of
				 * the peak: peak * (p[5] / 255)^2 / 100. */
				if (len >= 5 && p[4])
					light->frame =
						(float)(50.0 * exp2((double)p[4] / 32.0));
				if (len >= 6 && p[3] && p[5])
					light->black = (float)(50.0 * exp2((double)p[3] / 32.0) *
										   (p[5] / 255.0) * (p[5] / 255.0) /
										   100.0);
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
void kms_edid_scan(const unsigned char *e, size_t n, KmsEdidScan *s)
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
	const int ext = (int)(n / 128u) - 1; /* as kms_edid_hdr_ok() walks */
	for (int b = 1; b <= ext; b++) {
		const unsigned char *x = e + (size_t)b * 128u;
		if (x[0] != 0x02)
			continue;
		cta           = true;
		const int dtd = kms_cta_blocks_end(x);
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
static bool edid_in_range(const KmsEdidScan *s,
						  const struct drm_mode_modeinfo *m)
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
 * blank lines beyond the reduced blank's own (kms_output_fit_probe()). */
#define KMS_TALL_PCT 85u

/* The output's modes as FnlAspect and FnlOverscan read them (KmsOutput's
 * masks): the shape of each against the preferred mode's, and on an HDMI
 * sink that overscans the TV timings, which of its modes are those and the
 * computer's timing for each. DisplayPort sinks are left alone: none here
 * overscans, and the EDID a DP monitor sends is often a TV's in part. */
void kms_output_fit_probe(KmsOutput *o, const unsigned char *edid,
							 size_t n, uint32_t type, bool vrr)
{
	o->shape_off = o->shape_far = 0;
	o->tv_timed = o->pc_ok = o->rate_off = 0;
	if (o->mode_count <= 0)
		return;
	const struct drm_mode_modeinfo *pm = &o->modes[o->mode_pref];
	KmsEdidScan s;
	kms_edid_scan(edid, n, &s);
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
		if (pw && ph) {
			const bool wide = mw * ph < mh * pw;
			const uint64_t gw =
				wide ? (mh * pw + ph / 2u) / ph : mw;
			const uint64_t gh =
				wide ? mh : (mw * ph + pw / 2u) / pw;
			if (gw != mw || gh != mh) {
				o->shape_off |= 1u << i;
				if (!kms_frame_fits(gw, gh))
					o->shape_far |= 1u << i;
			}
		}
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
