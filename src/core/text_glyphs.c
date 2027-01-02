/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The program's own pictures of characters (fnl_glyphs_add()): the store,
 * the picture picked for a size and a scale, and its resampling. Which of
 * them a window has in its atlas is glyph_atlas.c's.
 *
 * The process's and not a window's, because fnl_text_width() is: it takes no
 * window, and a string has one width. Any thread adds, removes and measures,
 * so everything here is under one lock, held for a lookup or for one
 * picture's resampling and never for an allocation or a copy of the
 * caller's.
 *
 * Its own file, with text_measure.c, so that the text fuzz harness links the
 * two and nothing else.
 */

#include "core/app.h"

#include <math.h>

/* A picture. The advance is kept in the unit a layout is made in, and the
 * scale it was drawn for forgotten there: the measures ask every scale. */
typedef struct GlyphPic {
	struct GlyphPic *next; /* the same character's others */
	size_t           bytes; /* this block, as it counts to the limit */
	uint32_t         serial; /* which picture this is; never 0 */
	int32_t          adv; /* GLYPH_ADV_ONE to the logical point */
	int16_t          scale120;
	int16_t          w, h;
	int16_t          left, top; /* y down from the baseline, as GlyphCell's */
	uint8_t          size; /* a TextSize */
	uint8_t          per; /* samples a pixel across: 1 or 3 */
	unsigned char    cov[];
} GlyphPic;

/* Two levels, 256 characters to a page: a lookup is two reads, nothing is
 * ever moved to make room under the lock, and a range is let go by walking
 * it. The whole of Unicode's ideographs are some 370 pages of 2 KiB. */
#define PAGE_CPS 256u
#define PAGES (0x110000u / PAGE_CPS)

static FnlMutex     glyph_lock = FNL_MUTEX_STATIC;
static GlyphPic   **glyph_page[PAGES];
static size_t       glyph_bytes;
static uint32_t     glyph_serial_next;
/* Read without the lock, by everything that draws or measures text: a
 * program that gave none pays this one load, and the generation tells a
 * width kept, or a cell in an atlas, that it may be out of date. */
static FnlAtomicU32 glyph_count;
static FnlAtomicU32 glyph_generation;

bool glyphs_any(void)
{
	return fnl_atomic_load_u32(&glyph_count) != 0;
}

uint32_t glyphs_gen(void)
{
	return fnl_atomic_load_u32(&glyph_generation);
}

static bool scalar_drawable(uint32_t cp)
{
	/* No control character: they end a line or are nothing to draw, and a
	 * layout already has its meaning for them. */
	return cp >= 0x20 && !(cp >= 0x7f && cp <= 0x9f) && cp <= 0x10ffff &&
		   !(cp >= 0xd800 && cp <= 0xdfff);
}

/* What is wrong with a picture, or NULL. Everything a size is computed from
 * is bounded here, so that the arithmetic after it cannot wrap. */
static const char *glyph_fault(const FnlGlyph *g)
{
	if (!scalar_drawable(g->codepoint))
		return "is no character that is drawn";
	if ((int)g->size < 0 || (int)g->size >= (int)TEXT_SIZE_COUNT)
		return "has a size there is none of";
	if (g->scale120 < SCALE120_MIN || g->scale120 > SCALE120_MAX)
		return "has a scale out of range";
	if (g->format != FNL_GLYPH_A8 && g->format != FNL_GLYPH_LCD8)
		return "has a format there is none of";
	if (g->w < 0 || g->h < 0 || g->w > FNL_GLYPH_SIDE_MAX ||
		g->h > FNL_GLYPH_SIDE_MAX || (g->w == 0) != (g->h == 0))
		return "has a side out of range";
	if (g->left < -FNL_GLYPH_SIDE_MAX || g->left > FNL_GLYPH_SIDE_MAX ||
		g->top < -2 * FNL_GLYPH_SIDE_MAX || g->top > 2 * FNL_GLYPH_SIDE_MAX)
		return "is placed too far from its pen";
	/* Refuses a NaN as well, which is in no range. */
	if (!(g->advance >= 0.0f && g->advance <= 4.0f * FNL_GLYPH_SIDE_MAX))
		return "has an advance out of range";
	if (g->w > 0 && !g->coverage)
		return "has no coverage";
	const int row = g->w * (g->format == FNL_GLYPH_LCD8 ? 3 : 1);
	if (g->stride != 0 && g->stride < row)
		return "has a stride shorter than a row";
	return NULL;
}

/* The library's copy, the rows packed. */
static GlyphPic *pic_make(const FnlGlyph *g)
{
	const int per    = g->format == FNL_GLYPH_LCD8 ? 3 : 1;
	const size_t row = (size_t)g->w * (size_t)per;
	const size_t n   = sizeof(GlyphPic) + row * (size_t)g->h;
	GlyphPic *p      = malloc(n);
	if (!p)
		return NULL;
	p->next     = NULL;
	p->bytes    = n;
	p->serial   = 0;
	p->adv      = (int32_t)lrintf(g->advance * 120.0f / (float)g->scale120 *
								  (float)GLYPH_ADV_ONE);
	p->scale120 = (int16_t)g->scale120;
	p->w        = (int16_t)g->w;
	p->h        = (int16_t)g->h;
	p->left     = (int16_t)g->left;
	p->top      = (int16_t)-g->top;
	p->size     = (uint8_t)g->size;
	p->per      = (uint8_t)per;
	const size_t step = g->stride ? (size_t)g->stride : row;
	for (int y = 0; y < g->h; y++)
		memcpy(p->cov + (size_t)y * row, g->coverage + (size_t)y * step, row);
	return p;
}

/* One picture into the store. The one it replaces, or the whole page of
 * pointers not wanted after all, comes back to be freed outside the lock.
 * False where the pictures would pass the limit. */
static bool pic_put(uint32_t cp, GlyphPic *p, GlyphPic ***page,
					GlyphPic **old) FNL_REQUIRES(glyph_lock)
{
	GlyphPic ***at = &glyph_page[cp / PAGE_CPS];
	GlyphPic **pp  = NULL;
	if (*at) {
		pp = &(*at)[cp % PAGE_CPS];
		while (*pp &&
			   ((*pp)->size != p->size || (*pp)->scale120 != p->scale120))
			pp = &(*pp)->next;
	}
	const size_t was = pp && *pp ? (*pp)->bytes : 0;
	if (p->bytes > FNL_GLYPHS_BYTES_MAX - (glyph_bytes - was))
		return false;
	if (!pp) {
		*at   = *page;
		*page = NULL;
		pp    = &(*at)[cp % PAGE_CPS];
	}
	glyph_bytes += p->bytes - was;
	/* Wrapped after four thousand million pictures, past the 0 that is none:
	 * a cell in an atlas would have to have been kept since. */
	if (++glyph_serial_next == 0)
		glyph_serial_next = 1;
	p->serial = glyph_serial_next;
	if (*pp) {
		*old    = *pp;
		p->next = (*pp)->next;
	} else
		fnl_atomic_add_u32(&glyph_count, 1);
	*pp = p;
	return true;
}

int fnl_glyphs_add(const FnlGlyph *glyphs, int count)
{
	if (!glyphs || count <= 0)
		return 0;
	int n = 0;
	bool changed = false;
	for (; n < count; n++) {
		const FnlGlyph *g = &glyphs[n];
		const char *wrong = glyph_fault(g);
		if (wrong) {
			fnl_log(FNL_LOG_ERROR, "fnl_glyphs_add(): picture %d, U+%04X, %s",
					n, (unsigned)g->codepoint, wrong);
			break;
		}
		if (text_baked(g->codepoint))
			continue;

		/* The copy and a page that may be wanted are made before the lock is
		 * taken, a picture at a time: the render thread waits for one
		 * pointer to be set and not for a program's five thousand. */
		GlyphPic *p = pic_make(g);
		fnl_mutex_lock(&glyph_lock);
		const bool paged = glyph_page[g->codepoint / PAGE_CPS] != NULL;
		fnl_mutex_unlock(&glyph_lock);
		GlyphPic **page = paged ? NULL : calloc(PAGE_CPS, sizeof *page);
		if (!p || (!paged && !page)) {
			fnl_log(FNL_LOG_ERROR, "fnl_glyphs_add(): out of memory at "
					"picture %d", n);
			free(p);
			free(page);
			break;
		}
		GlyphPic *old = NULL;
		fnl_mutex_lock(&glyph_lock);
		/* A page is never taken away, so one seen above is still there. */
		const bool put = pic_put(g->codepoint, p, &page, &old);
		fnl_mutex_unlock(&glyph_lock);
		free(page);
		free(old);
		if (!put) {
			free(p);
			fnl_log(FNL_LOG_WARN, "fnl_glyphs_add(): the pictures given hold "
					"%d MiB, the most they may; picture %d is not taken",
					FNL_GLYPHS_BYTES_MAX >> 20, n);
			break;
		}
		changed = true;
	}
	/* Once for the call, after the last of them: whatever was measured or
	 * drawn between is looked at again. */
	if (changed)
		fnl_atomic_add_u32(&glyph_generation, 1);
	return n;
}

void fnl_glyphs_remove(uint32_t first, uint32_t last)
{
	if (last > 0x10ffff)
		last = 0x10ffff;
	if (first > last || !glyphs_any())
		return;
	GlyphPic *gone = NULL;
	uint32_t n     = 0;
	for (uint32_t pg = first / PAGE_CPS; pg <= last / PAGE_CPS; pg++) {
		/* The lock a page at a time, for the reason above. */
		fnl_mutex_lock(&glyph_lock);
		GlyphPic **page = glyph_page[pg];
		for (uint32_t i = 0; page && i < PAGE_CPS; i++) {
			const uint32_t cp = pg * PAGE_CPS + i;
			if (cp < first || cp > last)
				continue;
			while (page[i]) {
				GlyphPic *p = page[i];
				page[i]     = p->next;
				p->next     = gone;
				gone        = p;
				glyph_bytes -= p->bytes;
				fnl_atomic_add_u32(&glyph_count, UINT32_MAX);
				n++;
			}
		}
		fnl_mutex_unlock(&glyph_lock);
	}
	while (gone) {
		GlyphPic *p = gone;
		gone        = p->next;
		free(p);
	}
	if (n)
		fnl_atomic_add_u32(&glyph_generation, 1);
}

/* ---- asking for one ------------------------------------------------------ */

static const GlyphPic *pics_of(uint32_t cp) FNL_REQUIRES(glyph_lock)
{
	GlyphPic **page = cp <= 0x10ffff ? glyph_page[cp / PAGE_CPS] : NULL;
	return page ? page[cp % PAGE_CPS] : NULL;
}

/* How many pixels tall a capital is beside a picture, in 120ths: the one
 * figure a size and a scale come to, and what pictures are compared by. */
static int cap120(TextSize sz, int s120)
{
	return text_height(sz) * s120;
}

/* The widest of the pictures given for the size, or, where the size has
 * none, of all of them, brought to its height. */
static int32_t adv_of(const GlyphPic *p, TextSize sz) FNL_REQUIRES(glyph_lock)
{
	int32_t own = -1, other = 0;
	for (; p; p = p->next) {
		if (p->size == (uint8_t)sz)
			own = p->adv > own ? p->adv : own;
		else {
			const int32_t v =
				(int32_t)((int64_t)p->adv * text_height(sz) /
						  text_height((TextSize)p->size));
			other = v > other ? v : other;
		}
	}
	return own >= 0 ? own : other;
}

/* The picture for a size at a scale: the one made for it, else the smallest
 * that is larger, since taking pixels together keeps a stroke where making
 * them up blurs it, else the largest. Of two equally tall the size's own. */
static const GlyphPic *pic_pick(const GlyphPic *p, TextSize sz, int s120)
	FNL_REQUIRES(glyph_lock)
{
	const int want       = cap120(sz, s120);
	const GlyphPic *best = NULL;
	int bh               = 0;
	for (; p; p = p->next) {
		const int h = cap120((TextSize)p->size, p->scale120);
		const bool better =
			!best || (bh >= want ? h >= want && h < bh : h > bh) ||
			(h == bh && p->size == (uint8_t)sz);
		if (better) {
			best = p;
			bh   = h;
		}
	}
	return best;
}

uint32_t glyph_look(uint32_t cp, TextSize sz, int s120, int32_t *adv)
{
	fnl_mutex_lock(&glyph_lock);
	const GlyphPic *p     = pics_of(cp);
	const uint32_t serial = p ? pic_pick(p, sz, s120)->serial : 0;
	if (p)
		*adv = adv_of(p, sz);
	fnl_mutex_unlock(&glyph_lock);
	return serial;
}

bool glyph_advance(uint32_t cp, TextSize sz, int32_t *adv)
{
	fnl_mutex_lock(&glyph_lock);
	const GlyphPic *p = pics_of(cp);
	if (p)
		*adv = adv_of(p, sz);
	fnl_mutex_unlock(&glyph_lock);
	return p != NULL;
}

/* ---- resampling ---------------------------------------------------------- */

/* The source samples one destination sample covers, and how far each. A
 * destination finer than the source looks at one source sample's width
 * around its middle, which is a linear interpolation; a coarser one at its
 * own, which is the mean of what it covers. */
typedef struct {
	int   lo, hi; /* hi past the last */
	float a, b;   /* the interval's ends, in source samples */
} Span;

static Span span_of(float a, float b, int n)
{
	if (b - a < 1.0f) {
		const float mid = (a + b) * 0.5f;
		a = mid - 0.5f;
		b = mid + 0.5f;
	}
	Span s = { (int)floorf(a), (int)ceilf(b), a, b };
	if (s.lo < 0)
		s.lo = 0;
	if (s.hi > n)
		s.hi = n;
	return s;
}

static float span_weight(const Span *s, int j)
{
	const float lo = s->a > (float)j ? s->a : (float)j;
	const float hi = s->b < (float)(j + 1) ? s->b : (float)(j + 1);
	return hi > lo ? (hi - lo) / (s->b - s->a) : 0.0f;
}

bool glyph_render(uint32_t cp, TextSize sz, int s120, GlyphCell *cl,
				  unsigned char *out)
{
	fnl_mutex_lock(&glyph_lock);
	const GlyphPic *p = pics_of(cp);
	if (p)
		p = pic_pick(p, sz, s120);
	if (!p) {
		fnl_mutex_unlock(&glyph_lock);
		return false;
	}

	memset(cl, 0, sizeof *cl);
	const int from = cap120((TextSize)p->size, p->scale120);
	const int to   = cap120(sz, s120);
	const int per  = p->per;
	bool ok        = true;
	if (p->w == 0) {
		/* A space. */
	} else if (from == to) {
		cl->w    = p->w;
		cl->h    = p->h;
		cl->left = p->left;
		cl->top  = p->top;
		/* Texel for texel, a pixel of one sample repeated for its three
		 * emitters: grey text, which is what one sample says. */
		const size_t n = out ? (size_t)p->w * (size_t)p->h : 0;
		if (per == 3 && n)
			memcpy(out, p->cov, n * 3);
		else
			for (size_t i = 0; i < n; i++)
				out[3 * i] = out[3 * i + 1] = out[3 * i + 2] = p->cov[i];
	} else {
		const float f = (float)to / (float)from;
		/* The whole pixels the scaled picture reaches into. The hair keeps a
		 * product that is whole, but for its last bit, off the next one. */
		const float hair = 1.0f / 1024.0f;
		const int x0 = (int)floorf((float)p->left * f + hair);
		const int x1 = (int)ceilf((float)(p->left + p->w) * f - hair);
		const int y0 = (int)floorf((float)p->top * f + hair);
		const int y1 = (int)ceilf((float)(p->top + p->h) * f - hair);
		const int w = x1 > x0 ? x1 - x0 : 1, h = y1 > y0 ? y1 - y0 : 1;
		ok = w <= FNL_GLYPH_SIDE_MAX && h <= FNL_GLYPH_SIDE_MAX;
		if (ok) {
			cl->w    = (int16_t)w;
			cl->h    = (int16_t)h;
			cl->left = (int16_t)x0;
			cl->top  = (int16_t)y0;
		}
		const int sw = p->w * per;
		for (int y = 0; out && ok && y < h; y++) {
			const Span v = span_of((float)(y0 + y) / f - (float)p->top,
								   (float)(y0 + y + 1) / f - (float)p->top,
								   p->h);
			/* Cleared whole, past the `sw` a span can reach: the Clang
			 * Static Analyzer does not follow span_of()'s bound. */
			float line[3 * FNL_GLYPH_SIDE_MAX] = { 0 };
			for (int r = v.lo; r < v.hi; r++) {
				const float k = span_weight(&v, r);
				const unsigned char *src = p->cov + (size_t)r * (size_t)sw;
				for (int j = 0; j < sw; j++)
					line[j] += k * (float)src[j];
			}
			unsigned char *dst = out + (size_t)y * (size_t)w * 3;
			for (int i = 0; i < w * per; i++) {
				const float off = (float)(p->left * per);
				const Span u =
					span_of((float)(x0 * per + i) / f - off,
							(float)(x0 * per + i + 1) / f - off, sw);
				float sum = 0.5f;
				for (int j = u.lo; j < u.hi; j++)
					sum += span_weight(&u, j) * line[j];
				const unsigned char c =
					(unsigned char)(sum < 255.0f ? sum : 255.0f);
				if (per == 3)
					dst[i] = c;
				else
					dst[3 * i] = dst[3 * i + 1] = dst[3 * i + 2] = c;
			}
		}
	}
	fnl_mutex_unlock(&glyph_lock);
	return ok;
}
