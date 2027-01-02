/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The program's own characters (text_glyphs.c) in a window's glyph atlas:
 * the rows below the baked ones, filled as characters are first drawn and
 * used again from the least recently drawn when they are full.
 *
 * The same texture as the baked glyphs' and not one of their own, so that a
 * string of both is the one draw it always was: call order inside it, the
 * order against rectangles and strokes, the shader and its push are all the
 * baked text's. DESIGN *Characters of the program's own*.
 *
 * All of it is the render thread's, on the window's own App.
 */

#include "core/app.h"

/* A shelf is a run of rows filled from the left with cells no taller than
 * it. Heights go up in steps, so that a script's characters, a row or two
 * apart, share shelves. */
#define SHELF_STEP 4
#define SHELVES (GLYPH_ROWS / SHELF_STEP)

typedef struct {
	int      y, h; /* rows, from the first below the bake */
	int      x; /* texels filled */
	int      clean; /* of those, uploaded */
	uint32_t gen; /* counts the times it was emptied */
	uint32_t used; /* the recording that last drew from it */
} Shelf;

/* A character at a size, as this window's scale has it. Open addressing; a
 * slot is never emptied but with all of them, and is out of date where its
 * shelf has been emptied since (`shelf_gen`) or the program has changed the
 * picture (`serial`, asked again under a new `seen`). */
typedef struct {
	uint32_t  key; /* the code point and the size, never 0 */
	uint32_t  serial;
	uint32_t  seen; /* the generation the serial was asked under */
	uint32_t  shelf_gen;
	int       shelf; /* -1 for a character with no ink */
	int32_t   adv;
	GlyphCell cell;
} Slot;

/* A power of two, and more than twice what one frame can draw: past
 * SLOTS_FULL a recording begins from nothing, so that each has room for
 * TEXT_MAX_GLYPHS new ones. A character with no ink, or outside the window,
 * takes a slot and is none of those, and a frame may have more of them than
 * there are slots: glyph_place() keeps the last one free, for every search to
 * end at. */
#define SLOTS 16384u
#define SLOTS_FULL (SLOTS - SLOTS / 8u - TEXT_MAX_GLYPHS)

struct GlyphAtlas {
	unsigned char *px; /* the rows as the texture has them */
	int            w; /* texels */
	int            y0; /* the bake's rows, ahead of them in the texture */
	int            s120; /* the scale the cells are for */
	Shelf          shelf[SHELVES];
	int            shelves;
	int            rows; /* of GLYPH_ROWS, given to a shelf */
	Slot           slot[SLOTS];
	uint32_t       slots;
	uint32_t       rec; /* this recording; never 0 */
	bool           full; /* something found no room in it */
	bool           bare; /* nothing was in the rows when it began */
	bool           over; /* one that began so was full too */
	bool           afresh; /* begin the next from nothing */
	bool           said; /* the line about that */
	FnlRect        up[SHELVES];
	unsigned char  cell[GLYPH_CELL_BYTES];
};

/* Everything out of the rows, which keep their pixels: nothing is drawn from
 * a place nothing names. */
static void empty(App *a)
{
	GlyphAtlas *g = a->glyphs;
	memset(g->slot, 0, sizeof g->slot);
	g->slots   = 0;
	g->shelves = 0;
	g->rows    = 0;
	g->bare    = true;
	g->afresh  = false;
	g->s120    = scale120(a);
	/* A recording kept for another image of the swapchain names places that
	 * are about to be others'. */
	a->record_gen++;
}

int glyph_rows_wanted(const App *a)
{
	return glyphs_any() && !a->glyph_refused ? GLYPH_ROWS : 0;
}

void glyph_atlas_gone(App *a)
{
	/* And the index text_draw() tests before appending a glyph, so a scale
	 * change whose upload fails appends nothing against a destroyed view. */
	a->font_si    = -1;
	a->glyph_rows = 0;
}

void glyph_atlas_refused(App *a, const char *why)
{
	a->glyph_refused = true;
	fnl_log(FNL_LOG_WARN, "the program's own characters are drawn as U+FFFD: "
			"%s", why);
}

void glyph_atlas_made(App *a, int si, int w, int h, int rows)
{
	a->font_si      = si;
	a->font_atlas_w = w;
	a->font_atlas_h = h + rows;
	a->glyph_rows   = rows;
	if (!rows)
		return;
	/* Kept from one atlas to the next, which are all one width. */
	GlyphAtlas *g = a->glyphs;
	if (!g) {
		g = calloc(1, sizeof *g);
		if (g)
			g->px = calloc(GLYPH_ROWS, (size_t)w);
		if (!g || !g->px) {
			free(g);
			glyph_atlas_refused(a, "out of memory");
			return;
		}
		g->w      = w;
		a->glyphs = g;
	}
	g->y0 = h;
	empty(a);
}

void glyph_atlas_free(App *a)
{
	if (a->glyphs)
		free(a->glyphs->px);
	free(a->glyphs);
	a->glyphs = NULL;
}

void glyph_atlas_turn(App *a)
{
	const uint32_t gen = glyphs_gen();
	if (gen != a->glyph_gen) {
		a->glyph_gen = gen;
		a->record_gen++;
		/* The title may be written in them, and the hit test beside it reads
		 * how wide it is. */
		fnl_atomic_store_u32(&a->title_w,
							 (uint32_t)text_width(a->last_draw.title, TEXT_UI));
	}
	if (a->glyph_rows || a->font_si < 0 || !glyph_rows_wanted(a))
		return;

	/* The first of them, in a program that had none when this atlas was
	 * made: it is made again with the rows. The bake for it is decoded on
	 * the prefetch's thread, 17 to 45 ms, while frames go on without the
	 * characters -- or is waited for here where nothing has been shown yet,
	 * when a missing character is worse than a later first frame. */
	if (a->presents && !text_atlas_ready(a->font_si)) {
		a->record_gen++;
		fnl_invalidate(a);
		return;
	}
	if (!a->presents)
		text_atlas_prefetch(a->font_si);
	if (RENDERER(a)->scale_changed(a, scale120(a)) < 0)
		fnl_log(FNL_LOG_WARN, "no glyph atlas after making room for the "
				"program's own characters; text is not drawn until a scale "
				"change loads one");
	free(text_atlas_take(-1, 0));
	a->record_gen++;
}

void glyph_atlas_begin(App *a)
{
	GlyphAtlas *g = a->glyphs;
	if (!g || !a->glyph_rows)
		return;
	if (++g->rec == 0)
		g->rec = 1;
	g->full = false;
	/* The scale as well as the atlas: past the ends of the ladder one atlas
	 * serves every scale, and these cells are made for exactly one. */
	if (g->afresh || g->slots > SLOTS_FULL || g->s120 != scale120(a))
		empty(a);
}

/* A place for w texels by h rows, its shelf's index or -1. */
static int shelf_find(App *a, int w, int h)
{
	GlyphAtlas *g = a->glyphs;
	const int sh  = (h + SHELF_STEP - 1) / SHELF_STEP * SHELF_STEP;
	int fit = -1, old = -1;
	for (int i = 0; i < g->shelves; i++) {
		const Shelf *s = &g->shelf[i];
		if (s->h < sh)
			continue;
		if (g->w - s->x >= w && (fit < 0 || s->h < g->shelf[fit].h))
			fit = i;
		/* The longest undrawn, and of those the lowest. Age and not the
		 * recording's number, which wraps. */
		if (s->used != g->rec) {
			const uint32_t age = g->rec - s->used;
			const uint32_t was = old < 0 ? 0 : g->rec - g->shelf[old].used;
			if (old < 0 || age > was || (age == was && s->h < g->shelf[old].h))
				old = i;
		}
	}
	/* A shelf of the height, else a new one while there are rows, else a
	 * taller one's waste, else the oldest. */
	if (fit >= 0 && g->shelf[fit].h == sh)
		return fit;
	if (sh <= GLYPH_ROWS - g->rows && !FNL_FAULT("glyph-atlas-full")) {
		Shelf *s = &g->shelf[g->shelves];
		s->y     = g->rows;
		s->h     = sh;
		s->x     = 0;
		s->clean = 0;
		s->gen++;
		g->rows += sh;
		return g->shelves++;
	}
	if (fit >= 0)
		return fit;
	if (old >= 0) {
		Shelf *s = &g->shelf[old];
		s->x     = 0;
		s->clean = 0;
		s->gen++;
		a->record_gen++; /* as in empty() */
	}
	return old;
}

/* The slot of a key, or the free one where it goes. */
static Slot *slot_of(GlyphAtlas *g, uint32_t key)
{
	uint32_t i = key * 0x9e3779b1u >> 18;
	while (g->slot[i % SLOTS].key && g->slot[i % SLOTS].key != key)
		i++;
	return &g->slot[i % SLOTS];
}

GlyphFound glyph_place(App *a, uint32_t cp, TextSize sz, int x, int y,
					   GlyphCell *cl, int32_t *adv)
{
	GlyphAtlas *g = a->glyphs;
	if (!g || !a->glyph_rows || a->glyph_refused) {
		if (!glyph_advance(cp, sz, adv))
			return GLYPH_NONE;
		if (a->glyph_refused)
			return GLYPH_REFUSED;
		memset(cl, 0, sizeof *cl); /* the room is glyph_atlas_turn()'s */
		return GLYPH_DRAWN;
	}

	const uint32_t gen = glyphs_gen();
	Slot *s = slot_of(g, (cp << 2 | (uint32_t)sz) + 1);
	if (s->key && s->seen == gen &&
		(s->shelf < 0 || g->shelf[s->shelf].gen == s->shelf_gen)) {
		/* Drawn before and nothing changed: no lock, no look. */
		if (s->shelf >= 0)
			g->shelf[s->shelf].used = g->rec;
		*cl  = s->cell;
		*adv = s->adv;
		return GLYPH_DRAWN;
	}

	const uint32_t serial = glyph_look(cp, sz, g->s120, adv);
	if (!serial)
		return GLYPH_NONE;
	if (s->key && s->serial == serial &&
		(s->shelf < 0 || g->shelf[s->shelf].gen == s->shelf_gen)) {
		/* Another character's change. */
		s->seen = gen;
		s->adv  = *adv;
		if (s->shelf >= 0)
			g->shelf[s->shelf].used = g->rec;
		*cl = s->cell;
		return GLYPH_DRAWN;
	}

	/* One outside the window takes no room from those in it: a long line that
	 * runs out of it, a stranger's perhaps, has more characters than the
	 * atlas. Sides of at most FNL_GLYPH_SIDE_MAX, so the sums hold. */
	if (!glyph_render(cp, sz, g->s120, cl, NULL))
		return GLYPH_REFUSED;
	if (x + cl->left >= (int)a->extent.w || y + cl->top >= (int)a->extent.h ||
		x + cl->left + cl->w <= 0 || y + cl->top + cl->h <= 0) {
		memset(cl, 0, sizeof *cl);
		return GLYPH_DRAWN;
	}

	/* Once one has found no room the rest of the frame's are not tried, or
	 * each would be resampled at every frame for nothing. The last free slot
	 * is not room: without it slot_of() would search for ever. */
	if (!s->key && g->slots >= SLOTS - 1)
		g->full = true;
	if (g->full || !glyph_render(cp, sz, g->s120, cl, g->cell))
		return GLYPH_REFUSED;
	int at = -1;
	if (cl->w > 0) {
		/* A texel's worth of pixel and a row between two cells: a cell whose
		 * quad is not on whole pixels may read past its edge. */
		const int w = 3 * cl->w, h = cl->h;
		at = shelf_find(a, w + 3, h + 1);
		if (at < 0) {
			g->full = true;
			return GLYPH_REFUSED;
		}
		Shelf *sh = &g->shelf[at];
		cl->x     = (int16_t)sh->x;
		cl->y     = (int16_t)(g->y0 + sh->y);
		for (int r = 0; r < sh->h; r++) {
			unsigned char *row =
				g->px + (size_t)(sh->y + r) * (size_t)g->w + sh->x;
			if (r < h)
				memcpy(row, g->cell + (size_t)r * (size_t)w, (size_t)w);
			memset(row + (r < h ? w : 0), 0, (size_t)(r < h ? 3 : w + 3));
		}
		sh->x += w + 3;
		sh->used     = g->rec;
		s->shelf_gen = sh->gen;
	}
	if (!s->key) {
		s->key = (cp << 2 | (uint32_t)sz) + 1;
		g->slots++;
	}
	s->serial = serial;
	s->seen   = gen;
	s->shelf  = at;
	s->adv    = *adv;
	s->cell   = *cl;
	return GLYPH_DRAWN;
}

void glyph_atlas_end(App *a)
{
	GlyphAtlas *g = a->glyphs;
	if (!g || !a->glyph_rows || a->glyph_refused)
		return;
	/* Whether a frame draws more than the rows hold is told by a recording
	 * that had them to itself, and by any that found room. */
	if (g->bare || !g->full)
		g->over = g->full;
	g->bare = false;
	int n = 0;
	for (int i = 0; i < g->shelves; i++) {
		Shelf *s = &g->shelf[i];
		if (s->x > s->clean)
			g->up[n++] = (FnlRect){ s->clean, s->y, s->x - s->clean, s->h };
		s->clean = s->x;
	}
	if (n && (FNL_FAULT("glyph-atlas-upload") ||
			  !RENDERER(a)->glyphs_upload(a, g->px, g->w, g->y0, g->up, n))) {
		/* This frame draws what the texture has there; from the next they
		 * are replacement characters, until an atlas is made again. */
		glyph_atlas_refused(a, "the device did not take them");
		fnl_invalidate(a);
		return;
	}
	if (!g->full)
		return;
	/* No room for one that was drawn. A shelf is not emptied under the frame
	 * that draws from it, and a page of text draws a few characters from
	 * each while most of what they hold is the pages' before it: the next
	 * recording begins from nothing and has the room. Not where the last to
	 * begin so had none either, or every frame would be resampled whole for
	 * the same answer -- but for a shelf this one left alone, of a height
	 * nothing asks for any more. */
	bool again = !g->over;
	for (int i = 0; !again && i < g->shelves; i++)
		again = g->shelf[i].used != g->rec;
	if (again) {
		g->afresh = true;
		fnl_invalidate(a);
		return;
	}
	if (!g->said)
		fnl_log(FNL_LOG_WARN, "more of the program's own characters in one "
				"frame than the glyph atlas has room for; the rest are drawn "
				"as U+FFFD");
	g->said = true;
}
