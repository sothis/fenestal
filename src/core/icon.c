/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The program's icon: fnl_set_icon()'s set, the one picture of it each place
 * wants, and the library's titlebar's drawing of it.
 *
 * The set is copied once, by the call, and never written again; the pump and
 * the render thread each take a reference rather than a copy (AppIcon), and
 * make what they need of it -- a window server's icon, an overlay image --
 * outside App::lock. Every place picks and scales its picture through
 * app_icon_fit(), so that a set drawn for the sizes that matter is shown
 * pixel for pixel wherever one of them is what is wanted, and alike
 * everywhere it is not. DESIGN *The programs' icons*.
 */

#include "core/app.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

AppIcon *app_icon_ref(AppIcon *ic)
{
	if (ic)
		fnl_atomic_add_u32(&ic->refs, 1u);
	return ic;
}

void app_icon_unref(AppIcon *ic)
{
	if (ic && fnl_atomic_add_u32(&ic->refs, UINT32_MAX) == 1u)
		free(ic);
}

/* FNV-1a over the pictures and their sizes, which is what the call compares:
 * a caller may set the icon every frame, and a second copy to compare
 * against would be a copy made per frame. 0 is kept for "none". */
static uint64_t icon_hash(const FnlIconImage *images, int count)
{
	uint64_t h = 0xcbf29ce484222325u;
	for (int i = 0; i < count; i++) {
		const uint32_t fig[2] = { (uint32_t)images[i].w,
								  (uint32_t)images[i].h };
		for (int k = 0; k < 2; k++)
			h = (h ^ fig[k]) * 0x100000001b3u;
		const size_t n = (size_t)images[i].w * (size_t)images[i].h * 4u;
		for (size_t b = 0; b < n; b++)
			h = (h ^ images[i].rgba[b]) * 0x100000001b3u;
	}
	return h ? h : 1;
}

/* Checked, hashed and copied on the caller's thread; forwarded as the title
 * is, the pump told by App::req and the render thread finding a new
 * App::icon_set at its next latch. */
bool fnl_set_icon(FnlApp *app, const FnlIconImage *images, int count)
{
	App *a = (App *)app;
	if (!a || !a->host->backend)
		return false;
	if (!images)
		count = 0;
	if (count < 0 || count > FNL_ICON_IMAGES_MAX)
		return false;
	size_t bytes = 0;
	for (int i = 0; i < count; i++) {
		const FnlIconImage *m = &images[i];
		if (!m->rgba || m->w < 1 || m->w > FNL_ICON_IMAGE_MAX || m->h < 1 ||
			m->h > FNL_ICON_IMAGE_MAX)
			return false;
		bytes += (size_t)m->w * (size_t)m->h * 4u;
	}
	const uint64_t key = count ? icon_hash(images, count) : 0;
	fnl_mutex_lock(&a->lock);
	const bool same = a->icon_asked == key;
	fnl_mutex_unlock(&a->lock);
	if (same)
		return true;

	AppIcon *ic = NULL;
	if (count) {
		ic = malloc(sizeof *ic + bytes);
		if (!ic)
			return false;
		memset(ic, 0, sizeof *ic);
		fnl_atomic_store_u32(&ic->refs, 1u);
		ic->count = count;
		/* Smallest first, by area, so the first that is large enough is
		 * the one app_icon_fit() takes; an insertion, there being sixteen
		 * at most. */
		int order[FNL_ICON_IMAGES_MAX];
		for (int i = 0; i < count; i++) {
			const long area = (long)images[i].w * images[i].h;
			int at          = i;
			while (at > 0 && (long)images[order[at - 1]].w *
									 images[order[at - 1]].h >
								 area) {
				order[at] = order[at - 1];
				at--;
			}
			order[at] = i;
		}
		uint8_t *px = ic->px;
		for (int i = 0; i < count; i++) {
			const FnlIconImage *m = &images[order[i]];
			const size_t n        = (size_t)m->w * (size_t)m->h * 4u;
			memcpy(px, m->rgba, n);
			ic->img[i] = (AppIconImage){ m->w, m->h, px };
			px += n;
		}
	}

	fnl_mutex_lock(&a->lock);
	const bool moved = a->icon_asked != key;
	AppIcon *old     = NULL;
	if (moved) {
		a->icon_asked = key;
		if (ic) {
			if (++a->icon_gens == 0)
				a->icon_gens = 1;
			ic->gen = a->icon_gens;
		}
		old         = a->icon_set;
		a->icon_set = ic;
		a->req.icon = true;
		ic          = NULL;
	}
	fnl_mutex_unlock(&a->lock);
	app_icon_unref(old);
	app_icon_unref(ic); /* another thread set this one first */
	if (moved)
		app_wakeup(a);
	return true;
}

/* The source pixels destination pixel `i` of `d` covers, of `s`: [lo, hi)
 * in source units. */
static void icon_span(int i, int s, int d, double *lo, double *hi)
{
	*lo = (double)i * s / d;
	*hi = (double)(i + 1) * s / d;
}

/* Area averaging, with the colour weighted by alpha so that a transparent
 * pixel's colour does not bleed into the edge: what the pictures are drawn
 * against is unknown, and the edge must be the same over any of it. In the
 * stored sRGB values rather than linear light -- the pictures are small and
 * mostly flat, and a set drawn for the size wanted is copied, not scaled. A
 * picture made larger takes each source pixel's share of the target's, which
 * is a nearest pick with its seams blended. */
static void icon_scale(const AppIconImage *src, int dw, int dh, uint8_t *out,
					   int stride)
{
	for (int y = 0; y < dh; y++) {
		double ylo, yhi;
		icon_span(y, src->h, dh, &ylo, &yhi);
		for (int x = 0; x < dw; x++) {
			double xlo, xhi;
			icon_span(x, src->w, dw, &xlo, &xhi);
			double acc[4] = { 0, 0, 0, 0 };
			for (int sy = (int)ylo; sy < src->h && sy < yhi; sy++) {
				const double wy = fmin(yhi, sy + 1.0) - fmax(ylo, (double)sy);
				for (int sx = (int)xlo; sx < src->w && sx < xhi; sx++) {
					const double wx =
						fmin(xhi, sx + 1.0) - fmax(xlo, (double)sx);
					const size_t at = (size_t)sy * (size_t)src->w + (size_t)sx;
					const uint8_t *p = src->rgba + at * 4u;
					const double wa = wx * wy * p[3];
					acc[0] += wa * p[0];
					acc[1] += wa * p[1];
					acc[2] += wa * p[2];
					acc[3] += wa;
				}
			}
			const double area = (xhi - xlo) * (yhi - ylo);
			uint8_t *o =
				out + (size_t)y * (size_t)stride + (size_t)x * 4u;
			if (acc[3] <= 0.0) {
				memset(o, 0, 4);
				continue;
			}
			for (int c = 0; c < 3; c++)
				o[c] = (uint8_t)fmin(acc[c] / acc[3] + 0.5, 255.0);
			o[3] = (uint8_t)fmin(acc[3] / area + 0.5, 255.0);
		}
	}
}

void app_icon_fit(const AppIcon *ic, int w, int h, uint8_t *out)
{
	memset(out, 0, (size_t)w * (size_t)h * 4u);
	if (!ic || ic->count < 1)
		return;
	/* The smallest that need not be made larger: one side at least the
	 * box's, the scale to fit it being the smaller of the two. */
	const AppIconImage *src = &ic->img[ic->count - 1];
	for (int i = 0; i < ic->count; i++)
		if (ic->img[i].w >= w || ic->img[i].h >= h) {
			src = &ic->img[i];
			break;
		}
	/* Fitted inside the box with its proportions, and centred. */
	int dw = w, dh = h;
	if ((long)src->w * h > (long)src->h * w)
		dh = (int)(((long)src->h * w + src->w / 2) / src->w);
	else
		dw = (int)(((long)src->w * h + src->h / 2) / src->h);
	dw = dw < 1 ? 1 : dw;
	dh = dh < 1 ? 1 : dh;
	uint8_t *at = out + ((size_t)((h - dh) / 2) * (size_t)w +
						 (size_t)((w - dw) / 2)) *
							4u;
	if (dw == src->w && dh == src->h) {
		for (int y = 0; y < dh; y++)
			memcpy(at + (size_t)y * (size_t)w * 4u,
				   src->rgba + (size_t)y * (size_t)src->w * 4u,
				   (size_t)dw * 4u);
		return;
	}
	icon_scale(src, dw, dh, at, w * 4);
}

/* The render thread's, from draw_decorations(), inside the overlay. The
 * image is made at the pixels the rectangle covers this frame -- the same
 * rounding fnl_overlay_image() puts it through -- so that it is drawn pixel
 * for pixel, and made again when those move: a new scale, a new set. A
 * device loss or a move to another renderer needs nothing here: the image
 * is on App::images and uploaded again with the caller's. */
void deco_icon_draw(App *a, const FnlDrawState *ds, int x, int y)
{
	if (!a->bar_icon || a->bar_icon->gen != ds->icon)
		return;
	const int s120 = scale120(a);
	const int pw   = surf_pt(a, x + DECO_ICON, s120) - surf_pt(a, x, s120);
	const int ph   = surf_pt(a, y + DECO_ICON, s120) - surf_pt(a, y, s120);
	if (pw < 1 || ph < 1)
		return;
	if (a->bar_icon_img &&
		(a->bar_icon_gen != ds->icon || a->bar_icon_w != pw ||
		 a->bar_icon_h != ph)) {
		fnl_image_destroy(a->bar_icon_img);
		a->bar_icon_img = NULL;
	}
	if (!a->bar_icon_img) {
		uint8_t *px = malloc((size_t)pw * (size_t)ph * 4u);
		if (!px)
			return;
		app_icon_fit(a->bar_icon, pw, ph, px);
		a->bar_icon_img = fnl_image_create(a, pw, ph, FNL_IMAGE_RGBA8, px);
		free(px);
		if (!a->bar_icon_img)
			return;
		a->bar_icon_gen = ds->icon;
		a->bar_icon_w   = pw;
		a->bar_icon_h   = ph;
	}
	fnl_overlay_image(a, x, y, DECO_ICON, DECO_ICON, a->bar_icon_img);
}
