/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * fenestal.h *the pixel scene*: a picture handed over from any thread, its
 * place in the scene, and its make on the CPU for a target filled by a copy
 * (core/pixels.h). What draws it on the GPU is each renderer's (its
 * pixels_* entries); this file names no graphics API.
 *
 * The CPU's make is shaders/pixels.frag's arithmetic, separated: a table of
 * source pixels and weights for each column of the picture's rectangle and
 * one for each row, each made once a frame. A row of the rectangle is the
 * weighted sum of a few source rows, each filtered across once and kept
 * while the rows that want it are made; a row whose weights are the row
 * above's -- most of them, scaled up -- is that row copied. The sum is in
 * float linear light and encoded by a table, so the copy matches the
 * shader's picture to within one 8-bit step. Of a frame's rows only those
 * whose source rows changed since the slot's buffer was made are made
 * again, which is what makes a software device's frame cheap.
 */

#include "core/app.h"

#include <math.h>

/* The most source pixels a scene pixel takes along one axis: a picture
 * shown smaller than a sixteenth of its size is averaged over its first
 * sixteen, as shaders/pixels.frag's MAX_SPAN is. */
#define PIX_TAPS 16
/* The encode table's steps over [0, 1] of linear light: fine enough that
 * the darkest sRGB steps, a few ten-thousandths apart, land on their own. */
#define PIX_ENC_BITS 14
#define PIX_ENC_N    (1 << PIX_ENC_BITS)

typedef struct {
	int first, n;
	float w[PIX_TAPS];
} PixTap;

struct Pixels {
	/* Serialises the programs' threads, and guards everything of theirs:
	 * `spare` and the palette last given. */
	FnlMutex present_lock;
	/* Guards `pending` and `fresh`; held for a swap of pointers alone. */
	FnlMutex swap_lock;
	/* Guards where the picture was last placed, for fnl_pixels_at(). */
	FnlMutex place_lock;

	PixFrame frames[3];
	PixFrame *spare;
	PixFrame *pending;
	PixFrame *cur; /* the render thread's */
	bool fresh;    /* pending is newer than cur */
	bool any;      /* cur holds a picture: the render thread's */

	float pal[256][4]; /* the last palette given, linear */
	uint64_t pal_hash;
	/* That palette as given: a program that hands the same one over with
	 * every picture is not decoded again each time. */
	FnlColor pal_given[256];
	bool pal_known;
	uint32_t serial;

	FnlAtomicU32 filter;
	/* The fit in the high word and the shape's bits in the low, one store,
	 * so that a frame never reads one knob's new value with the other's
	 * old. */
	FnlAtomicU64 fit_shape;

	bool placed;
	int scene_w, scene_h, src_w, src_h;
	PixRect pic;

	/* The renderer's objects for it are made (pixels_gpu_created()). */
	bool gpu_live;

	/* sRGB's decode of each byte, and the encode, linear to a byte. */
	float decode[256];
	uint8_t encode[PIX_ENC_N];

	/* The render thread's scratch for the CPU's make, grown as needed. */
	PixTap *xt, *yt;
	size_t xt_cap, yt_cap;
	float *acc;
	float *hrows; /* PIX_TAPS + 1 filtered source rows */
	int hrow_tag[PIX_TAPS + 1];
	size_t row_cap; /* floats in acc, and in each of the hrows */
	bool *changed; /* each source row */
	size_t changed_cap;
	bool *mark; /* each row of the rectangle */
	size_t mark_cap;
};

#define PIX(a) ((a)->pixels)

/* The window whose on_record this thread is inside (app_scene_record()):
 * a picture handed over from there is taken by the recording it is made
 * in, and asks for no frame of its own. */
static FNL_THREAD_LOCAL const App *pix_recording;
/* The same with a pixel scene or without. */
static FNL_THREAD_LOCAL const App *scene_recording;

static float srgb_decode(double c)
{
	if (!(c > 0.0))
		return 0.0f;
	return (float)(c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4));
}

static double srgb_encode(double c)
{
	return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}

/* A row's hash, what tells two rows apart: four lanes of a multiply and a
 * shift over 8-byte words, so that the multiplies overlap rather than wait
 * on each other -- the hash is on the presenting thread's path, a picture's
 * every byte a frame -- joined in order at the end. Each step is a
 * bijection of its lane given the word, so two rows that differ in one
 * word always hash apart. */
static uint64_t hash_mix(uint64_t h, uint64_t v)
{
	h = (h ^ v) * 0x9e3779b97f4a7c15ull;
	return h ^ (h >> 29);
}

static uint64_t hash_bytes(const void *p, size_t n)
{
	const uint8_t *b = p;
	uint64_t h0 = 0xcbf29ce484222325ull, h1 = 0x84222325cbf29ce4ull;
	uint64_t h2 = 0xc2b2ae3d27d4eb4full, h3 = 0x165667b19e3779f9ull;
	size_t i = 0;
	for (; i + 32 <= n; i += 32) {
		uint64_t v[4];
		memcpy(v, b + i, sizeof v);
		h0 = hash_mix(h0, v[0]);
		h1 = hash_mix(h1, v[1]);
		h2 = hash_mix(h2, v[2]);
		h3 = hash_mix(h3, v[3]);
	}
	uint64_t h = hash_mix(hash_mix(hash_mix(h0, h1), h2), h3);
	for (; i + 8 <= n; i += 8) {
		uint64_t v;
		memcpy(&v, b + i, sizeof v);
		h = hash_mix(h, v);
	}
	if (i < n) {
		uint64_t v = 0;
		memcpy(&v, b + i, n - i);
		h = hash_mix(h, v ^ ((uint64_t)(n - i) << 56));
	}
	return h;
}

bool pixels_open(App *a)
{
	struct Pixels *p = calloc(1, sizeof *p);
	if (!p)
		return false;
	fnl_mutex_init(&p->present_lock);
	fnl_mutex_init(&p->swap_lock);
	fnl_mutex_init(&p->place_lock);
	p->spare = &p->frames[0];
	p->pending = &p->frames[1];
	p->cur = &p->frames[2];
	for (int i = 0; i < 256; i++) {
		p->decode[i] = srgb_decode(i / 255.0);
		p->pal[i][3] = 1.0f;
	}
	p->pal_hash = hash_bytes(p->pal, sizeof p->pal);
	for (int i = 0; i < PIX_ENC_N; i++) {
		const double e = srgb_encode((double)i / (PIX_ENC_N - 1));
		p->encode[i] = (uint8_t)(e * 255.0 + 0.5);
	}
	fnl_atomic_store_u32(&p->filter, FNL_PIXELS_SHARP);
	fnl_atomic_store_u64(&p->fit_shape, (uint64_t)FNL_PIXELS_FIT_ASPECT << 32);
	PIX(a) = p;
	return true;
}

void pixels_close(App *a)
{
	struct Pixels *p = PIX(a);
	if (!p)
		return;
	for (int i = 0; i < 3; i++) {
		free(p->frames[i].data);
		free(p->frames[i].rows);
	}
	free(p->xt);
	free(p->yt);
	free(p->acc);
	free(p->hrows);
	free(p->changed);
	free(p->mark);
	fnl_mutex_destroy(&p->present_lock);
	fnl_mutex_destroy(&p->swap_lock);
	fnl_mutex_destroy(&p->place_lock);
	free(p);
	PIX(a) = NULL;
}

void pixels_gpu_created(App *a)
{
	if (!PIX(a) || !a->renderer)
		return;
	/* Each renderer's objects failing to be made: a black scene, which its
	 * pixels_record must still leave written where nothing else would. */
	if (FNL_FAULT("pixels-refused")) {
		fnl_log(FNL_LOG_WARN, "pixels: refused (FNL_FAULT); the picture is "
							  "black");
		return;
	}
	RENDERER(a)->pixels_created(a);
	PIX(a)->gpu_live = true;
}

void pixels_gpu_lost(App *a)
{
	if (!PIX(a) || !PIX(a)->gpu_live || !a->renderer)
		return;
	RENDERER(a)->pixels_lost(a);
	PIX(a)->gpu_live = false;
}

bool pixels_gpu_live(const App *a)
{
	return PIX(a) && PIX(a)->gpu_live;
}

/* ---- handing a picture over -------------------------------------------- */

/* Whether a palette is the one given last, colour by colour: a NaN is
 * never the same, and is decoded again, as any change is. */
static bool palette_same(const FnlColor *a, const FnlColor *b)
{
	for (int i = 0; i < 256; i++)
		if (a[i].r != b[i].r || a[i].g != b[i].g || a[i].b != b[i].b)
			return false;
	return true;
}

/* A frame's storage for `w` by `h` pixels of `bpp` bytes. */
static bool frame_reserve(PixFrame *f, int w, int h, size_t bpp)
{
	const size_t need = (size_t)w * (size_t)h * bpp;
	if (need > f->cap) {
		uint8_t *d = realloc(f->data, need);
		if (!d)
			return false;
		f->data = d;
		f->cap = need;
	}
	if ((size_t)h > f->rows_cap) {
		uint64_t *r = realloc(f->rows, (size_t)h * sizeof *r);
		if (!r)
			return false;
		f->rows = r;
		f->rows_cap = (size_t)h;
	}
	return true;
}

bool fnl_pixels_present(FnlApp *app, const FnlPicture *given)
{
	App *a = (App *)app;
	/* The sizes FnlPicture has had, 1.2's the first: a field added later
	 * reads as zero from a caller built before it. */
	if (!a || !PIX(a) || !given ||
		given->size < offsetof(FnlPicture, palette) + sizeof given->palette ||
		given->size > sizeof(FnlPicture) ||
		given->size % FNL_ALIGNOF(FnlPicture) != 0)
		return false;
	FnlPicture copy = { 0 };
	memcpy(&copy, given, given->size);
	const FnlPicture *pic = &copy;
	if (!pic->pixels)
		return false;
	if (pic->width < 1 || pic->height < 1 || pic->width > FNL_PIXELS_MAX ||
		pic->height > FNL_PIXELS_MAX ||
		(unsigned)pic->format >= FNL_PIXELS_FORMAT_COUNT)
		return false;
	const size_t bpp = pic->format == FNL_PIXELS_INDEXED8 ? 1 : 4;
	const size_t row = (size_t)pic->width * bpp;
	const size_t pitch = pic->pitch ? pic->pitch : row;
	if (pitch < row || (size_t)(pic->height - 1) > (SIZE_MAX - row) / pitch)
		return false;
	struct Pixels *p = PIX(a);

	fnl_mutex_lock(&p->present_lock);
	PixFrame *f = p->spare;
	if (!frame_reserve(f, pic->width, pic->height, bpp)) {
		fnl_mutex_unlock(&p->present_lock);
		return false;
	}
	const uint8_t *src = pic->pixels;
	for (int y = 0; y < pic->height; y++) {
		uint8_t *d = f->data + (size_t)y * row;
		memcpy(d, src + (size_t)y * pitch, row);
		f->rows[y] = hash_bytes(d, row);
	}
	if (pic->format == FNL_PIXELS_INDEXED8) {
		if (pic->palette &&
			!(p->pal_known && palette_same(p->pal_given, pic->palette))) {
			memcpy(p->pal_given, pic->palette, sizeof p->pal_given);
			p->pal_known = true;
			for (int i = 0; i < 256; i++) {
				p->pal[i][0] = srgb_decode((double)pic->palette[i].r);
				p->pal[i][1] = srgb_decode((double)pic->palette[i].g);
				p->pal[i][2] = srgb_decode((double)pic->palette[i].b);
				p->pal[i][3] = 1.0f;
			}
			p->pal_hash = hash_bytes(p->pal, sizeof p->pal);
		}
		memcpy(f->pal, p->pal, sizeof f->pal);
		f->pal_hash = p->pal_hash;
	} else {
		for (int i = 0; i < 256; i++) {
			f->pal[i][0] = f->pal[i][1] = f->pal[i][2] = p->decode[i];
			f->pal[i][3] = 1.0f;
		}
		f->pal_hash = 1;
	}
	f->w = pic->width;
	f->h = pic->height;
	f->fmt = pic->format;
	f->serial = ++p->serial;

	fnl_mutex_lock(&p->swap_lock);
	p->spare = p->pending;
	p->pending = f;
	p->fresh = true;
	fnl_mutex_unlock(&p->swap_lock);
	fnl_mutex_unlock(&p->present_lock);

	/* From the window's own on_record the frame being recorded takes the
	 * picture: a frame asked for would draw the same one again. The
	 * recordings kept for other images still hold an older one, and the
	 * generation moved here, on the render thread that owns it, before this
	 * recording is stamped with it, makes each of those record again when
	 * it is next drawn. */
	if (pix_recording == a)
		a->record_gen++;
	else
		fnl_invalidate(app);
	return true;
}

const PixFrame *pixels_take(App *a)
{
	struct Pixels *p = PIX(a);
	if (!p)
		return NULL;
	fnl_mutex_lock(&p->swap_lock);
	if (p->fresh) {
		PixFrame *t = p->cur;
		p->cur = p->pending;
		p->pending = t;
		p->fresh = false;
		p->any = true;
	}
	fnl_mutex_unlock(&p->swap_lock);
	return p->any ? p->cur : NULL;
}

/* ---- the knobs, and where the picture goes ----------------------------- */

void fnl_pixels_set_filter(FnlApp *app, FnlPictureFilter filter)
{
	App *a = (App *)app;
	if (!a || !PIX(a) || (unsigned)filter >= FNL_PIXELS_FILTER_COUNT)
		return;
	if (fnl_atomic_load_u32(&PIX(a)->filter) == (uint32_t)filter)
		return;
	fnl_atomic_store_u32(&PIX(a)->filter, (uint32_t)filter);
	fnl_invalidate(app);
}

void fnl_pixels_set_fit(FnlApp *app, FnlPictureFit fit, float shape)
{
	App *a = (App *)app;
	if (!a || !PIX(a) || (unsigned)fit >= FNL_PIXELS_FIT_COUNT ||
		!(shape >= 0.0f) || !(shape < 1e6f))
		return;
	uint32_t bits;
	memcpy(&bits, &shape, sizeof bits);
	const uint64_t v = (uint64_t)fit << 32 | bits;
	if (fnl_atomic_load_u64(&PIX(a)->fit_shape) == v)
		return;
	fnl_atomic_store_u64(&PIX(a)->fit_shape, v);
	fnl_invalidate(app);
}

FnlPictureFilter pixels_filter(const App *a)
{
	return PIX(a) ? (FnlPictureFilter)fnl_atomic_load_u32(&PIX(a)->filter)
				  : FNL_PIXELS_SHARP;
}

/* The largest rectangle `aspect` wide for each unit high that fits W by H,
 * to the nearest pixel: 4:3 as a float is a hair over it, and cut short a
 * 960-wide picture would be 719 high. The side fitted is at most the room
 * before the rounding, so it is after. */
static PixRect fit_aspect(int W, int H, double aspect)
{
	PixRect r = { 0, 0, W, H };
	if ((double)W >= (double)H * aspect)
		r.w = (int)((double)H * aspect + 0.5);
	else
		r.h = (int)((double)W / aspect + 0.5);
	if (r.w < 1)
		r.w = 1;
	if (r.h < 1)
		r.h = 1;
	return r;
}

PixRect pixels_place(App *a, int W, int H, const PixFrame *f)
{
	PixRect r = { 0, 0, W, H };
	struct Pixels *p = PIX(a);
	if (!p || !f || W < 1 || H < 1)
		return r;
	const uint64_t fs = fnl_atomic_load_u64(&p->fit_shape);
	const FnlPictureFit fit = (FnlPictureFit)(fs >> 32);
	const uint32_t bits = (uint32_t)fs;
	float shape;
	memcpy(&shape, &bits, sizeof shape);
	const double own = (double)f->w / (double)f->h;
	/* The picture's width over its height in the scene's pixels, which
	 * the monitor may show wider than they are high. */
	const double aspect =
		(shape > 0.0f ? (double)shape : own) / (double)fnl_pixel_aspect(a);
	if (fit == FNL_PIXELS_FIT_INTEGER) {
		/* A source pixel's width over its height, in scene pixels: 1 for
		 * square pixels, whose columns are then whole multiples too. */
		const double px = aspect / own;
		const bool square = fabs(px - 1.0) < 1e-6;
		int k = H / f->h;
		while (k >= 1) {
			const double w = square ? (double)f->w * k
									: floor((double)f->w * k * px + 0.5);
			if (w <= (double)W) {
				r.w = w < 1.0 ? 1 : (int)w;
				r.h = f->h * k;
				break;
			}
			k--;
		}
		if (k < 1)
			r = fit_aspect(W, H, aspect);
	} else if (fit == FNL_PIXELS_FIT_ASPECT) {
		r = fit_aspect(W, H, aspect);
	}
	/* Centred, the odd pixel of the bars going right or down. */
	r.x = (W - r.w) / 2;
	r.y = (H - r.h) / 2;
	fnl_mutex_lock(&p->place_lock);
	p->placed = true;
	p->scene_w = W;
	p->scene_h = H;
	p->src_w = f->w;
	p->src_h = f->h;
	p->pic = r;
	fnl_mutex_unlock(&p->place_lock);
	return r;
}

bool fnl_pixels_at(const FnlApp *app, double x_pt, double y_pt, double *px,
				   double *py)
{
	App *a = (App *)app;
	if (!a || !PIX(a))
		return false;
	struct Pixels *p = PIX(a);
	fnl_mutex_lock(&p->place_lock);
	const bool placed = p->placed;
	const int sw = p->scene_w, sh = p->scene_h;
	const int src_w = p->src_w, src_h = p->src_h;
	const PixRect pic = p->pic;
	fnl_mutex_unlock(&p->place_lock);
	if (!placed || pic.w < 1 || pic.h < 1)
		return false;
	int cx, cy, cw, ch;
	fnl_content_rect_pt(app, &cx, &cy, &cw, &ch);
	if (cw < 1 || ch < 1)
		return false;
	/* The scene's rectangle in the presentable area, as fractions of it: the
	 * whole area where the scene is drawn at the area's size, and where it is
	 * drawn offscreen at a size of another shape -- a size picked from the
	 * titlebar, fnl_set_scene_size_px() -- fitted, centred and its shape
	 * kept, as each renderer letterboxes it (scene_dst_rect()). */
	double fx = 0.0, fy = 0.0, fw = 1.0, fh = 1.0;
	int aw, ah;
	fnl_content_size_px(app, &aw, &ah);
	if (aw > 0 && ah > 0 && sw > 0 && sh > 0) {
		int dx, dy, dw, dh;
		scene_dst_rect(sw, sh, aw, ah, &dx, &dy, &dw, &dh);
		fx = (double)dx / aw;
		fy = (double)dy / ah;
		fw = (double)dw / aw;
		fh = (double)dh / ah;
	}
	const double sx = ((x_pt - cx) / cw - fx) / fw * sw;
	const double sy = ((y_pt - cy) / ch - fy) / fh * sh;
	const double x = (sx - pic.x) / pic.w * src_w;
	const double y = (sy - pic.y) / pic.h * src_h;
	if (px)
		*px = x;
	if (py)
		*py = y;
	return x >= 0.0 && y >= 0.0 && x < src_w && y < src_h;
}

PixPush pixels_push(App *a, const FnlFrame *f, const PixFrame *pf,
					bool target_linear)
{
	/* Placed in the pixels the window is shown from, not in the grid
	 * supersampling enlarges: a whole multiple there is one on the screen,
	 * and fnl_pixels_at() maps as the renderers letterbox. */
	const bool ss    = scene_supersampled(a);
	const int w      = ss ? a->scene_base.w : f->scene_w_px;
	const int h      = ss ? a->scene_base.h : f->scene_h_px;
	const PixRect r  = pixels_place(a, w, h, pf);
	const float kx   = (float)f->scene_w_px / (float)w;
	const float ky   = (float)f->scene_h_px / (float)h;
	const PixPush push = {
		{ (float)f->scene_w_px, (float)f->scene_h_px },
		{ (float)r.x * kx, (float)r.y * ky },
		{ (float)r.w * kx, (float)r.h * ky },
		{ (float)pf->w, (float)pf->h },
		f->color.sdr_scale > 0.0f ? f->color.sdr_scale : 1.0f,
		target_linear ? 0u : 1u,
		(uint32_t)pf->fmt,
		(uint32_t)pixels_filter(a),
	};
	return push;
}

size_t pixels_region_bytes(const PixFrame *f)
{
	const size_t px = (size_t)f->w * (size_t)f->h;
	const size_t data =
		f->fmt == FNL_PIXELS_INDEXED8 ? (px + 3u) & ~(size_t)3u : px * 4u;
	return PIX_PAL_BYTES + data;
}

static void region_fill(void *dst, const PixFrame *f)
{
	uint8_t *d = dst;
	const size_t px = (size_t)f->w * (size_t)f->h;
	const size_t bytes = f->fmt == FNL_PIXELS_INDEXED8 ? px : px * 4u;
	memcpy(d, f->pal, PIX_PAL_BYTES);
	memcpy(d + PIX_PAL_BYTES, f->data, bytes);
	/* The last word's unused bytes, which the shader never reads, made
	 * defined all the same. */
	const size_t pad = pixels_region_bytes(f) - PIX_PAL_BYTES - bytes;
	if (pad)
		memset(d + PIX_PAL_BYTES + bytes, 0, pad);
}

/* The region's memory is the GPU's to read -- write-combined, or across
 * the bus, or copied on by the renderer -- so a picture of which a few rows
 * changed writes those and not the rest: one span of rows, the first that
 * changed to the last, which for a game's frame is often all of them and
 * for an emulator's menu a few. The rows are told apart by the hashes made
 * when the picture was handed over. */
int pixels_region_update(void *dst, PixRegion *r, const PixFrame *f,
						 PixSpan out[2])
{
	if (r->have && r->serial == f->serial)
		return 0;
	const bool shaped =
		r->have && r->w == f->w && r->h == f->h && r->fmt == f->fmt;
	bool kept = (size_t)f->h <= r->rows_cap;
	if (!kept) {
		uint64_t *rows = realloc(r->rows, (size_t)f->h * sizeof *rows);
		if (rows) {
			r->rows = rows;
			r->rows_cap = (size_t)f->h;
			kept = true;
		}
	}
	int n = 0;
	if (!shaped) {
		region_fill(dst, f);
		out[n++] = (PixSpan){ 0, pixels_region_bytes(f) };
	} else {
		uint8_t *d = dst;
		if (r->pal_hash != f->pal_hash) {
			memcpy(d, f->pal, PIX_PAL_BYTES);
			out[n++] = (PixSpan){ 0, PIX_PAL_BYTES };
		}
		int lo = 0, hi = f->h - 1;
		while (lo <= hi && r->rows[lo] == f->rows[lo])
			lo++;
		while (hi >= lo && r->rows[hi] == f->rows[hi])
			hi--;
		if (lo <= hi) {
			const size_t row =
				(size_t)f->w * (f->fmt == FNL_PIXELS_INDEXED8 ? 1u : 4u);
			const size_t off = (size_t)lo * row;
			const size_t len = (size_t)(hi - lo + 1) * row;
			memcpy(d + PIX_PAL_BYTES + off, f->data + off, len);
			out[n++] = (PixSpan){ PIX_PAL_BYTES + off, len };
		}
	}
	/* Without room for the hashes the next picture writes all of it. */
	r->have = kept;
	r->serial = f->serial;
	r->w = f->w;
	r->h = f->h;
	r->fmt = f->fmt;
	r->pal_hash = f->pal_hash;
	if (kept)
		memcpy(r->rows, f->rows, (size_t)f->h * sizeof *r->rows);
	return n;
}

void pixels_region_free(PixRegion *r)
{
	free(r->rows);
	memset(r, 0, sizeof *r);
}

/* ---- the CPU's make ---------------------------------------------------- */

/* Each of `dn` scene pixels along an axis, `sn` source pixels across:
 * which source pixels it takes and their weights, as pixels.frag's three
 * filters take them. */
static void make_taps(PixTap *t, int dn, int sn, FnlPictureFilter filter)
{
	const double scale = (double)sn / (double)dn;
	for (int i = 0; i < dn; i++) {
		PixTap *k = &t[i];
		if (filter == FNL_PIXELS_NEAREST) {
			int s = (int)((i + 0.5) * scale);
			k->first = s < sn ? s : sn - 1;
			k->n = 1;
			k->w[0] = 1.0f;
		} else if (filter == FNL_PIXELS_LINEAR) {
			const double q = (i + 0.5) * scale - 0.5;
			int s = (int)floor(q);
			double frac = q - s;
			if (s < 0) {
				s = 0;
				frac = 0.0;
			}
			if (s >= sn - 1) {
				s = sn - 1;
				frac = 0.0;
			}
			k->first = s;
			k->n = frac > 0.0 ? 2 : 1;
			k->w[0] = (float)(1.0 - frac);
			k->w[1] = (float)frac;
		} else {
			const double lo = i * scale, hi = lo + scale;
			const int first = (int)floor(lo);
			int last = (int)ceil(hi) - 1;
			if (last > first + PIX_TAPS - 1)
				last = first + PIX_TAPS - 1;
			if (last > sn - 1)
				last = sn - 1;
			k->first = first;
			k->n = last - first + 1;
			/* Over the overlaps' sum rather than the scale: the same where
			 * every tap is taken, and still a mean where MAX_SPAN cut the
			 * span short, as the shader's is. */
			double cover[PIX_TAPS] = { 0 }, sum = 0.0;
			for (int s = first; s <= last; s++) {
				const double a = lo > s ? lo : s;
				const double b = hi < s + 1 ? hi : s + 1;
				cover[s - first] = b - a;
				sum += b - a;
			}
			for (int s = 0; s < k->n; s++)
				k->w[s] = (float)(sum > 0.0 ? cover[s] / sum : 1.0 / k->n);
		}
	}
}

static bool same_taps(const PixTap *a, const PixTap *b)
{
	return a->first == b->first && a->n == b->n &&
		   !memcmp(a->w, b->w, (size_t)a->n * sizeof a->w[0]);
}

/* The scratch for a rectangle `pw` by `ph` over `sh` source rows. */
static bool scratch(struct Pixels *p, int pw, int ph, int sh)
{
	if ((size_t)pw > p->xt_cap) {
		PixTap *t = realloc(p->xt, (size_t)pw * sizeof *t);
		if (!t)
			return false;
		p->xt = t;
		p->xt_cap = (size_t)pw;
	}
	if ((size_t)ph > p->yt_cap) {
		PixTap *t = realloc(p->yt, (size_t)ph * sizeof *t);
		if (!t)
			return false;
		p->yt = t;
		p->yt_cap = (size_t)ph;
	}
	const size_t row = (size_t)pw * 3u;
	if (row > p->row_cap) {
		float *acc = realloc(p->acc, row * sizeof *acc);
		if (!acc)
			return false;
		p->acc = acc;
		float *h = realloc(p->hrows, row * (PIX_TAPS + 1) * sizeof *h);
		if (!h)
			return false;
		p->hrows = h;
		p->row_cap = row;
	}
	if ((size_t)sh > p->changed_cap) {
		bool *c = realloc(p->changed, (size_t)sh * sizeof *c);
		if (!c)
			return false;
		p->changed = c;
		p->changed_cap = (size_t)sh;
	}
	if ((size_t)ph > p->mark_cap) {
		bool *m = realloc(p->mark, (size_t)ph * sizeof *m);
		if (!m)
			return false;
		p->mark = m;
		p->mark_cap = (size_t)ph;
	}
	return true;
}

/* Source row `sy` filtered across, in linear light, kept in the ring of
 * PIX_TAPS + 1 rows the rows being made reach into. */
static const float *hrow(struct Pixels *p, const PixFrame *f, int sy, int pw)
{
	const int slot = sy % (PIX_TAPS + 1);
	float *out = p->hrows + (size_t)slot * p->row_cap;
	if (p->hrow_tag[slot] == sy)
		return out;
	p->hrow_tag[slot] = sy;
	const size_t bpp = f->fmt == FNL_PIXELS_INDEXED8 ? 1u : 4u;
	const uint8_t *src = f->data + (size_t)sy * (size_t)f->w * bpp;
	for (int x = 0; x < pw; x++) {
		const PixTap *t = &p->xt[x];
		float r = 0.0f, g = 0.0f, b = 0.0f;
		for (int k = 0; k < t->n; k++) {
			const int sx = t->first + k;
			const float w = t->w[k];
			if (f->fmt == FNL_PIXELS_INDEXED8) {
				const float *c = f->pal[src[sx]];
				r += c[0] * w;
				g += c[1] * w;
				b += c[2] * w;
			} else {
				const uint8_t *c = src + (size_t)sx * 4u;
				r += f->pal[c[0]][0] * w;
				g += f->pal[c[1]][0] * w;
				b += f->pal[c[2]][0] * w;
			}
		}
		out[(size_t)x * 3] = r;
		out[(size_t)x * 3 + 1] = g;
		out[(size_t)x * 3 + 2] = b;
	}
	return out;
}

static uint32_t encode_px(const struct Pixels *p, const float *c, bool bgra)
{
	uint32_t v[3];
	for (int i = 0; i < 3; i++) {
		float x = c[i];
		x = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
		v[i] = p->encode[(int)(x * (PIX_ENC_N - 1) + 0.5f)];
	}
	return bgra ? 0xff000000u | v[0] << 16 | v[1] << 8 | v[2]
				: 0xff000000u | v[2] << 16 | v[1] << 8 | v[0];
}

/* The rectangle's rows `draw` marks (all where NULL) made into `dst`. */
static void draw_rows(struct Pixels *p, uint32_t *dst, int w, PixRect pic,
					  const PixFrame *f, const bool *draw, bool bgra)
{
	for (int i = 0; i <= PIX_TAPS; i++)
		p->hrow_tag[i] = -1;
	int last = -2;
	for (int i = 0; i < pic.h; i++) {
		if (draw && !draw[i])
			continue;
		uint32_t *out = dst + (size_t)(pic.y + i) * (size_t)w + pic.x;
		const PixTap *ty = &p->yt[i];
		if (last == i - 1 && same_taps(ty, &p->yt[i - 1])) {
			memcpy(out, out - w, (size_t)pic.w * sizeof *out);
			last = i;
			continue;
		}
		float *acc = p->acc;
		memset(acc, 0, (size_t)pic.w * 3u * sizeof *acc);
		for (int k = 0; k < ty->n; k++) {
			const float *h = hrow(p, f, ty->first + k, pic.w);
			const float wy = ty->w[k];
			for (int x = 0; x < pic.w * 3; x++)
				acc[x] += h[x] * wy;
		}
		for (int x = 0; x < pic.w; x++)
			out[x] = encode_px(p, acc + (size_t)x * 3, bgra);
		last = i;
	}
}

/* A slot's row hashes for `h` source rows. */
static bool slot_reserve(PixSoftSlot *s, int h)
{
	if ((size_t)h <= s->rows_cap)
		return true;
	uint64_t *r = realloc(s->rows, (size_t)h * sizeof *r);
	if (!r)
		return false;
	s->rows = r;
	s->rows_cap = (size_t)h;
	return true;
}

/* Black around the rectangle, which draw_rows() writes whole: the bars
 * alone, not the picture's pixels twice. */
static void bars_black(uint32_t *dst, int w, int h, PixRect pic)
{
	for (int y = 0; y < h; y++) {
		uint32_t *row = dst + (size_t)y * (size_t)w;
		if (y < pic.y || y >= pic.y + pic.h) {
			for (int x = 0; x < w; x++)
				row[x] = 0xff000000u;
			continue;
		}
		for (int x = 0; x < pic.x; x++)
			row[x] = 0xff000000u;
		for (int x = pic.x + pic.w; x < w; x++)
			row[x] = 0xff000000u;
	}
}

static int soft(App *a, PixSoftSlot *slot, uint32_t *dst, int w, int h,
				bool bgra, const PixFrame *f, PixRect pic,
				FnlPictureFilter filter, bool shader, PixRect *out, int max)
{
	struct Pixels *p = PIX(a);
	if (!p || max < 1 || !scratch(p, dst ? pic.w : 0, pic.h, f->h) ||
		!slot_reserve(slot, f->h)) {
		slot->valid = false;
		return -1;
	}
	const bool same =
		slot->valid && slot->scene_w == w && slot->scene_h == h &&
		!memcmp(&slot->pic, &pic, sizeof pic) && slot->filter == filter &&
		slot->fmt == f->fmt && slot->src_w == f->w && slot->src_h == f->h &&
		slot->pal_hash == f->pal_hash && (!dst || slot->bgra == bgra);
	int n = 0;
	if (!same) {
		if (dst) {
			make_taps(p->yt, pic.h, f->h, filter);
			make_taps(p->xt, pic.w, f->w, filter);
			bars_black(dst, w, h, pic);
			draw_rows(p, dst, w, pic, f, NULL, bgra);
		}
		out[0] = (PixRect){ 0, 0, w, h };
		n = 1;
	} else {
		bool any = false;
		for (int s = 0; s < f->h; s++) {
			p->changed[s] = f->rows[s] != slot->rows[s];
			any |= p->changed[s];
		}
		if (any) {
			make_taps(p->yt, pic.h, f->h, filter);
			/* A row of the rectangle is made again where a source row it
			 * takes changed: those rows marked, then made into bands. */
			bool *mark = p->mark;
			for (int i = 0; i < pic.h; i++) {
				const PixTap *t = &p->yt[i];
				mark[i] = false;
				for (int k = 0; k < t->n && !mark[i]; k++)
					mark[i] = p->changed[t->first + k];
				/* The shader rounds its tap boundaries in float. */
				if (shader && !mark[i]) {
					const int end = t->first + t->n;
					mark[i] = (t->first > 0 && p->changed[t->first - 1]) ||
							  (end < f->h && p->changed[end]);
				}
			}
			for (int i = 0; i < pic.h;) {
				if (!mark[i]) {
					i++;
					continue;
				}
				int j = i;
				while (j < pic.h && mark[j])
					j++;
				if (n < max) {
					out[n++] = (PixRect){ pic.x, pic.y + i, pic.w, j - i };
				} else {
					PixRect *r = &out[max - 1];
					r->h = pic.y + j - r->y;
				}
				i = j;
			}
			if (dst) {
				make_taps(p->xt, pic.w, f->w, filter);
				draw_rows(p, dst, w, pic, f, mark, bgra);
			}
		} else {
			return 0;
		}
	}
	slot->valid = true;
	slot->scene_w = w;
	slot->scene_h = h;
	slot->pic = pic;
	slot->filter = filter;
	slot->fmt = f->fmt;
	slot->src_w = f->w;
	slot->src_h = f->h;
	slot->pal_hash = f->pal_hash;
	if (dst)
		slot->bgra = bgra;
	memcpy(slot->rows, f->rows, (size_t)f->h * sizeof *slot->rows);
	return n;
}

int pixels_soft_draw(App *a, PixSoftSlot *slot, uint32_t *dst, int w, int h,
					 bool bgra, const PixFrame *f, PixRect *out, int max)
{
	const PixRect pic = pixels_place(a, w, h, f);
	return soft(a, slot, dst, w, h, bgra, f, pic, pixels_filter(a), false,
				out, max);
}

int pixels_changes(App *a, PixSoftSlot *was, int w, int h, const PixFrame *f,
				   PixRect pic, FnlPictureFilter filter, bool shader,
				   PixRect *out, int max)
{
	return soft(a, was, NULL, w, h, false, f, pic, filter, shader, out, max);
}

void pixels_slot_free(PixSoftSlot *s)
{
	free(s->rows);
	memset(s, 0, sizeof *s);
}

/* ---- the seam ---------------------------------------------------------- */

bool app_has_scene(const App *a)
{
	/* None while a job of fnl_scene_prepare()'s runs: the renderers then
	 * clear the scene's area and record nothing of the caller's, and
	 * draw_overlay() puts the panel there. */
	return (a->cb.on_record != NULL || PIX(a) != NULL) && !a->prep_up;
}

/* Under a pixel scene the caller's on_record, where it set one, runs first:
 * the frame's own moment to hand over the picture this frame then draws,
 * rather than the one after, as a picture handed over from on_overlay is.
 * What it records is drawn over. */
void app_scene_record(App *a, const FnlFrame *f)
{
	a->motion_recorded = false;
	if (a->cb.on_record) {
		const App *was       = pix_recording;
		const App *scene_was = scene_recording;
		pix_recording        = PIX(a) ? a : NULL;
		scene_recording      = a;
		const App *cb_was = app_device_cb_enter(a);
		a->cb.on_record(a->cb.ud, a, f);
		app_device_cb_leave(cb_was);
		pix_recording   = was;
		scene_recording = scene_was;
	}
	if (PIX(a))
		RENDERER(a)->pixels_record(a, f);
}

bool app_in_scene_record(const App *a)
{
	return a && scene_recording == a;
}

void app_scene_motion(App *a, const FnlDrawState *ds, float *x, float *y)
{
	*x = ds->motion_x;
	*y = ds->motion_y;
	if (!a->motion_recorded)
		return;
	fnl_mutex_lock(&a->lock);
	*x = a->want_motion_x * a->motion_sx;
	*y = a->want_motion_y * a->motion_sy;
	fnl_mutex_unlock(&a->lock);
}
