/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The brand kit, docs/brand, made again from nothing but the vendored
 * fonts.
 *
 *     mkbrand <fonts-dir> <out-dir>        # fonts/ubuntu docs/brand
 *
 * Run by hand when the kit changes, as mkkeysyms is; its output is
 * tracked, and the builds take the icons from it (the Windows programs'
 * resource, the macOS bundles' .icns, the Linux packages' hicolor PNGs,
 * and icon/c/fenestal-icon.h, the pixels the testbed hands
 * fnl_set_icon()), so no build needs HarfBuzz, libpng or a rasteriser.
 *
 * Every picture is written here as SVG, its type turned to outlines:
 * HarfBuzz shapes each run (kerning and ligatures, as the face asks) and
 * draws each glyph, so no font is needed to use a file. The PNGs are
 * rsvg-convert's, run as a program, as every program this tree does not
 * link is; the .ico and .icns are written here around its PNGs.
 *
 * The faces are Ubuntu Sans and Ubuntu Sans Mono, Regular and Medium, the
 * releases the overlay's bake is made from (fonts/ubuntu/COPYRIGHT.txt).
 * The geometry -- the mark on its 52-unit body, the hand-fitted small
 * icons, the pictograms on a 48-unit grid -- is the kit's (BRAND.md).
 */
#include "fetchlib.h"

#include <hb.h>
#include <png.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---- the palette -------------------------------------------------------- */

#define COBALT  "#2B45E0" /* the frame: the primary colour */
#define ORANGE  "#FF8A3D" /* the scene: the caller's part, once a picture */
#define NAVY    "#121A4A" /* dark ground; body text on light */
#define WHITE   "#FFFFFF"
#define MIST    "#EEF1FF" /* light ground */
#define MUTED_L "#545C8C" /* secondary text on white or mist */
#define MUTED_D "#A6AEE0" /* secondary text on navy */
#define NAVY2   "#1C2660" /* a raised surface on navy */
#define LINE_D  "#2E3A80" /* a hairline on navy */

/* ---- small things ------------------------------------------------------- */

static const char *out_dir;

static void die(const char *fmt, ...)
	__attribute__((format(printf, 1, 2), noreturn));
static void die(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fputs("mkbrand: ", stderr);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	exit(1);
}

typedef struct {
	char  *p;
	size_t n, cap;
} Buf;

static void bput(Buf *b, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));
/* Room for more bytes and the NUL that keeps a buffer a string. */
static void grow(Buf *b, size_t more)
{
	if (b->cap - b->n > more)
		return;
	size_t cap = b->cap ? b->cap * 2 : 4096;
	while (cap - b->n <= more)
		cap *= 2;
	char *p = realloc(b->p, cap);
	if (!p)
		die("out of memory");
	b->p   = p;
	b->cap = cap;
}

static void bput(Buf *b, const char *fmt, ...)
{
	for (;;) {
		va_list ap;
		va_start(ap, fmt);
		const size_t room = b->cap - b->n;
		const int    k    = vsnprintf(b->p ? b->p + b->n : NULL, room, fmt, ap);
		va_end(ap);
		if (k < 0)
			die("a format failed");
		if ((size_t)k < room) {
			b->n += (size_t)k;
			return;
		}
		grow(b, (size_t)k);
	}
}

/* Bytes as they are: a PNG's or an icon file's, NULs and all. */
static void bmem(Buf *b, const void *d, size_t len)
{
	grow(b, len);
	if (len)
		memcpy(b->p + b->n, d, len);
	b->n += len;
	b->p[b->n] = '\0';
}

static void bcat(Buf *b, const Buf *s)
{
	bmem(b, s->p, s->n);
}

static const char *bstr(Buf *b)
{
	if (!b->p)
		bput(b, "%s", "");
	return b->p;
}

static void bfree(Buf *b)
{
	free(b->p);
	*b = (Buf){ 0 };
}

/* A number as SVG takes it: three decimals at most, no trailing zeros and
 * no "-0". From a ring, so one printf takes as many as it has room for. */
static const char *n(double v)
{
	static char ring[96][32];
	static int  at;
	char       *s = ring[at];
	at            = (at + 1) % 96;
	if (fabs(v) < 0.0005)
		v = 0;
	snprintf(s, sizeof ring[0], "%.3f", v);
	char *e = s + strlen(s) - 1;
	while (*e == '0')
		*e-- = '\0';
	if (*e == '.')
		*e = '\0';
	return s;
}

static void path_of(char *out, size_t size, const char *rel)
{
	const int k = snprintf(out, size, "%s/%s", out_dir, rel);
	if (k < 0 || (size_t)k >= size)
		die("%s: path too long", rel);
}

/* The file at rel under the output, its directory made first. */
static void write_file(const char *rel, const void *data, size_t len)
{
	char p[4096], dir[4096];
	path_of(p, sizeof p, rel);
	snprintf(dir, sizeof dir, "%s", p);
	char *slash = strrchr(dir, '/');
	if (slash) {
		*slash = '\0';
		fetch_mkdir_p(dir);
	}
	FILE *f  = fopen(p, "wb");
	bool  ok = f && fwrite(data, 1, len, f) == len;
	if (f && fclose(f) != 0)
		ok = false;
	if (!ok)
		die("%s: cannot write it", p);
}

static void write_buf(const char *rel, Buf *b)
{
	write_file(rel, bstr(b), b->n);
}

/* rsvg-convert: the SVG at svg_rel as a PNG at png_rel, width pixels wide
 * or at its own size for 0. */
static void rsvg(const char *svg_rel, const char *png_rel, int width)
{
	char in[4096], out[4096], w[16], dir[4096];
	path_of(in, sizeof in, svg_rel);
	path_of(out, sizeof out, png_rel);
	snprintf(dir, sizeof dir, "%s", out);
	*strrchr(dir, '/') = '\0';
	fetch_mkdir_p(dir);
	snprintf(w, sizeof w, "%d", width);
	const char *with[]    = { "rsvg-convert", "-w", w, "-o", out, in, NULL };
	const char *without[] = { "rsvg-convert", "-o", out, in, NULL };
	const int   status    = fetch_run(width > 0 ? with : without);
	if (status != 0)
		die("rsvg-convert failed on %s (%d)", in, status);
}

/* An SVG that is never kept: a PNG's source alone. */
static void render(Buf *svg, const char *png_rel, int width)
{
	char      tmp[512];
	const int k = snprintf(tmp, sizeof tmp, "%s.tmp.svg", png_rel);
	if (k < 0 || (size_t)k >= sizeof tmp)
		die("%s: path too long", png_rel);
	write_buf(tmp, svg);
	rsvg(tmp, png_rel, width);
	char p[4096];
	path_of(p, sizeof p, tmp);
	unlink(p);
}

/* The SVG document: w by h, on bg where bg is given. */
static void svg_doc(Buf *out, double w, double h, const Buf *body,
					const char *bg)
{
	bput(out,
		 "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%s\" "
		 "height=\"%s\" viewBox=\"0 0 %s %s\">",
		 n(w), n(h), n(w), n(h));
	if (bg)
		bput(out, "<rect width=\"%s\" height=\"%s\" fill=\"%s\"/>", n(w),
			 n(h), bg);
	bcat(out, body);
	bput(out, "</svg>");
}

/* ---- the type ----------------------------------------------------------- */

typedef enum { SANS, SANS_MEDIUM, MONO, MONO_MEDIUM, FACE_COUNT } Face;

static const char *const FACE_FILE[FACE_COUNT] = {
	"UbuntuSans-Regular.ttf",
	"UbuntuSans-Medium.ttf",
	"UbuntuSansMono-Regular.ttf",
	"UbuntuSansMono-Medium.ttf",
};

static hb_font_t *fonts[FACE_COUNT];
static unsigned   upem[FACE_COUNT];
static hb_draw_funcs_t *pen;

static void load_fonts(const char *dir)
{
	for (int i = 0; i < FACE_COUNT; i++) {
		char p[4096];
		snprintf(p, sizeof p, "%s/%s", dir, FACE_FILE[i]);
		if (!fetch_isfile(p))
			die("%s: no such face", p);
		hb_blob_t *blob = hb_blob_create_from_file(p);
		hb_face_t *face = hb_face_create(blob, 0);
		hb_blob_destroy(blob);
		upem[i]  = hb_face_get_upem(face);
		fonts[i] = hb_font_create(face);
		hb_face_destroy(face);
		hb_font_set_scale(fonts[i], (int)upem[i], (int)upem[i]);
	}
}

/* Where a glyph's outline goes: the path, scaled and flipped into the
 * picture's y-down space. */
typedef struct {
	Buf   *d;
	double s, x, y;
} Pen;

#define PX(p, v) n((p)->x + (double)(v) * (p)->s)
#define PY(p, v) n((p)->y - (double)(v) * (p)->s)

static void pen_move(hb_draw_funcs_t *f, void *data, hb_draw_state_t *st,
					 float x, float y, void *u)
{
	(void)f, (void)st, (void)u;
	Pen *p = data;
	bput(p->d, "M%s %s", PX(p, x), PY(p, y));
}

static void pen_line(hb_draw_funcs_t *f, void *data, hb_draw_state_t *st,
					 float x, float y, void *u)
{
	(void)f, (void)st, (void)u;
	Pen *p = data;
	bput(p->d, "L%s %s", PX(p, x), PY(p, y));
}

static void pen_quad(hb_draw_funcs_t *f, void *data, hb_draw_state_t *st,
					 float cx, float cy, float x, float y, void *u)
{
	(void)f, (void)st, (void)u;
	Pen *p = data;
	bput(p->d, "Q%s %s %s %s", PX(p, cx), PY(p, cy), PX(p, x), PY(p, y));
}

static void pen_cubic(hb_draw_funcs_t *f, void *data, hb_draw_state_t *st,
					  float c1x, float c1y, float c2x, float c2y, float x,
					  float y, void *u)
{
	(void)f, (void)st, (void)u;
	Pen *p = data;
	bput(p->d, "C%s %s %s %s %s %s", PX(p, c1x), PY(p, c1y), PX(p, c2x),
		 PY(p, c2y), PX(p, x), PY(p, y));
}

static void pen_close(hb_draw_funcs_t *f, void *data, hb_draw_state_t *st,
					  void *u)
{
	(void)f, (void)st, (void)u;
	Pen *p = data;
	bput(p->d, "Z");
}

static void make_pen(void)
{
	pen = hb_draw_funcs_create();
	hb_draw_funcs_set_move_to_func(pen, pen_move, NULL, NULL);
	hb_draw_funcs_set_line_to_func(pen, pen_line, NULL, NULL);
	hb_draw_funcs_set_quadratic_to_func(pen, pen_quad, NULL, NULL);
	hb_draw_funcs_set_cubic_to_func(pen, pen_cubic, NULL, NULL);
	hb_draw_funcs_set_close_path_func(pen, pen_close, NULL, NULL);
	hb_draw_funcs_make_immutable(pen);
}

typedef enum { START, MIDDLE, END } Anchor;

/* The run as one path's data appended to d, its baseline at y and its
 * anchor at x; tracking is in ems, between glyphs only. The width, in the
 * picture's units. */
static double text_path(Buf *d, const char *text, Face face, double size,
						double x, double y, double tracking, Anchor anchor)
{
	hb_buffer_t *b = hb_buffer_create();
	hb_buffer_add_utf8(b, text, -1, 0, -1);
	hb_buffer_guess_segment_properties(b);
	hb_shape(fonts[face], b, NULL, 0);
	unsigned                   count;
	const hb_glyph_info_t     *info = hb_buffer_get_glyph_infos(b, &count);
	const hb_glyph_position_t *pos  = hb_buffer_get_glyph_positions(b, NULL);

	const double s   = size / upem[face];
	double       adv = 0;
	for (unsigned i = 0; i < count; i++)
		adv += pos[i].x_advance + (i + 1 < count ? tracking * upem[face] : 0);
	const double width = adv * s;
	const double ox    = x - (anchor == END      ? width
							  : anchor == MIDDLE ? width / 2
												 : 0);
	double at = 0;
	for (unsigned i = 0; i < count; i++) {
		Pen p = { d, s, ox + (at + pos[i].x_offset) * s,
				  y - pos[i].y_offset * s };
#if HB_VERSION_ATLEAST(11, 2, 0)
		hb_font_draw_glyph_or_fail(fonts[face], info[i].codepoint, pen, &p);
#else
		hb_font_draw_glyph(fonts[face], info[i].codepoint, pen, &p);
#endif
		at += pos[i].x_advance + (i + 1 < count ? tracking * upem[face] : 0);
	}
	hb_buffer_destroy(b);
	return width;
}

/* A run as a filled path element, appended to out; its width. */
static double text(Buf *out, const char *s, Face face, double size, double x,
				   double y, const char *fill, double tracking, Anchor anchor)
{
	Buf          d = { 0 };
	const double w = text_path(&d, s, face, size, x, y, tracking, anchor);
	bput(out, "<path d=\"%s\" fill=\"%s\"/>", bstr(&d), fill);
	bfree(&d);
	return w;
}

static double text_width(const char *s, Face face, double size,
						 double tracking)
{
	Buf          d = { 0 };
	const double w = text_path(&d, s, face, size, 0, 0, tracking, START);
	bfree(&d);
	return w;
}

/* ---- the mark ------------------------------------------------------------ */

/* A rounded rectangle's path data. */
static void rr(Buf *d, double x, double y, double w, double h, double r)
{
	bput(d,
		 "M%s,%s H%s A%s,%s 0 0 1 %s,%s V%s A%s,%s 0 0 1 %s,%s H%s "
		 "A%s,%s 0 0 1 %s,%s V%s A%s,%s 0 0 1 %s,%s Z",
		 n(x + r), n(y), n(x + w - r), n(r), n(r), n(x + w), n(y + r),
		 n(y + h - r), n(r), n(r), n(x + w - r), n(y + h), n(x + r), n(r),
		 n(r), n(x), n(y + h - r), n(y + r), n(r), n(r), n(x + r), n(y));
}

static void rr_fill(Buf *out, double x, double y, double w, double h,
					double r, const char *fill)
{
	bput(out, "<path d=\"");
	rr(out, x, y, w, h, r);
	bput(out, "\" fill=\"%s\"/>", fill);
}

/* The mark filling a size-by-size box exactly: a rounded frame (the
 * library) around a window cut out of it, and a smaller rounded square
 * (the scene) in the window's lower right, on a 52-unit body. A one-colour
 * mark keeps the scene apart from the frame with a gap. */
static void mark(Buf *out, double x, double y, double size, const char *frame,
				 const char *scene)
{
	const double u   = size / 52;
	const bool   gap = !strcmp(frame, scene);
	bput(out, "<path d=\"");
	rr(out, x, y, 52 * u, 52 * u, 15 * u);
	bput(out, " ");
	rr(out, x + 9 * u, y + 9 * u, 34 * u, 34 * u, 7 * u);
	bput(out, "\" fill=\"%s\" fill-rule=\"evenodd\"/>", frame);
	if (gap)
		rr_fill(out, x + 21 * u, y + 21 * u, 18.5 * u, 18.5 * u, 4 * u, scene);
	else
		rr_fill(out, x + 21 * u, y + 21 * u, 22 * u, 22 * u, 5 * u, scene);
}

/* ---- logos --------------------------------------------------------------- */

#define WORD_FACE     SANS_MEDIUM
#define WORD_TRACKING (-0.01)

typedef struct {
	const char *name, *frame, *scene, *word;
} Way;

static const Way WAYS[] = {
	{ "color", COBALT, ORANGE, COBALT },
	{ "color-on-dark", WHITE, ORANGE, WHITE },
	{ "navy", NAVY, ORANGE, NAVY },
	{ "mono-cobalt", COBALT, COBALT, COBALT },
	{ "mono-navy", NAVY, NAVY, NAVY },
	{ "mono-white", WHITE, WHITE, WHITE },
};
#define WAY_COUNT (sizeof WAYS / sizeof WAYS[0])

/* The mark and the wordmark beside it, the mark 1.25 type sizes tall. */
static void lockup_h(Buf *out, const Way *w, double fs, double *W, double *H)
{
	const double m = fs * 1.25, gap = fs * 0.36;
	mark(out, 0, 0, m, w->frame, w->scene);
	const double tw = text(out, "fenestal", WORD_FACE, fs, m + gap,
						   fs * 0.995, w->word, WORD_TRACKING, START);
	*W = m + gap + tw;
	*H = m;
}

/* The mark over the wordmark, both centred. */
static void lockup_v(Buf *out, const Way *w, double fs, double *W, double *H)
{
	const double ww   = text_width("fenestal", WORD_FACE, fs, WORD_TRACKING);
	const double m    = fs * 1.6;
	const double wide = ww > m ? ww : m;
	const double base = m + fs * 0.34 + fs * 0.74;
	mark(out, (wide - m) / 2, 0, m, w->frame, w->scene);
	text(out, "fenestal", WORD_FACE, fs, (wide - ww) / 2, base, w->word,
		 WORD_TRACKING, START);
	*W = wide;
	*H = base + fs * 0.02;
}

static void wordmark_only(Buf *out, const Way *w, double fs, double *W,
						  double *H)
{
	*W = text(out, "fenestal", WORD_FACE, fs, 0, fs * 0.742, w->word,
			  WORD_TRACKING, START);
	*H = fs * 0.742 + fs * 0.02;
}

static void emit_logo(const char *name, const Way *w, Buf *body, double W,
					  double H, int png1, int png2)
{
	char W0[32], H0[32];
	snprintf(W0, sizeof W0, "%.0f", W);
	snprintf(H0, sizeof H0, "%.0f", H);
	Buf svg = { 0 };
	bput(&svg,
		 "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %.2f "
		 "%.2f\" width=\"%s\" height=\"%s\">",
		 W, H, W0, H0);
	bcat(&svg, body);
	bput(&svg, "</svg>");
	char rel[512], png[512];
	snprintf(rel, sizeof rel, "logo/%s-%s.svg", name, w->name);
	write_buf(rel, &svg);
	snprintf(png, sizeof png, "logo/png/%s-%s-%d.png", name, w->name, png1);
	rsvg(rel, png, png1);
	snprintf(png, sizeof png, "logo/png/%s-%s-%d.png", name, w->name, png2);
	rsvg(rel, png, png2);
	bfree(&svg);
}

static void logos(void)
{
	for (size_t i = 0; i < WAY_COUNT; i++) {
		const Way *w = &WAYS[i];
		Buf        b = { 0 };
		double     W, H;
		mark(&b, 0, 0, 512, w->frame, w->scene);
		emit_logo("fenestal-mark", w, &b, 512, 512, 256, 1024);
		bfree(&b);
		lockup_h(&b, w, 200, &W, &H);
		emit_logo("fenestal-logo-horizontal", w, &b, W, H, 800, 2400);
		bfree(&b);
		lockup_v(&b, w, 200, &W, &H);
		emit_logo("fenestal-logo-stacked", w, &b, W, H, 600, 1800);
		bfree(&b);
		wordmark_only(&b, w, 200, &W, &H);
		emit_logo("fenestal-wordmark", w, &b, W, H, 800, 2400);
		bfree(&b);
	}
}

/* ---- icons --------------------------------------------------------------- */

/* The small sizes fitted to the pixel grid by hand: the frame's radius,
 * the window's inset and radius, where the scene starts and its radius. */
typedef struct {
	int    size;
	double r, inset, hole_r, scene, scene_r;
} Hint;

static const Hint HINTS[] = {
	{ 16, 4, 3, 2, 7, 1.5 },
	{ 24, 7, 4, 3, 10, 2 },
	{ 32, 9, 6, 4, 13, 3 },
	{ 48, 14, 8, 6, 19, 4 },
};

/* The app icon at N pixels, the window white: hand-fitted where there is
 * a hint and the margin is the default (negative), else the mark's
 * geometry inside the margin. */
static void icon_body(Buf *b, int N, double margin)
{
	for (size_t i = 0; margin < 0 && i < sizeof HINTS / sizeof HINTS[0];
		 i++) {
		const Hint *h = &HINTS[i];
		if (h->size != N)
			continue;
		const double in = h->inset;
		rr_fill(b, 0, 0, N, N, h->r, COBALT);
		rr_fill(b, in, in, N - 2 * in, N - 2 * in, h->hole_r, WHITE);
		rr_fill(b, h->scene, h->scene, N - in - h->scene, N - in - h->scene,
				h->scene_r, ORANGE);
		return;
	}
	const double m = margin < 0 ? N / 16.0 : margin;
	const double u = (N - 2 * m) / 52;
	rr_fill(b, m, m, 52 * u, 52 * u, 15 * u, COBALT);
	rr_fill(b, m + 9 * u, m + 9 * u, 34 * u, 34 * u, 7 * u, WHITE);
	rr_fill(b, m + 21 * u, m + 21 * u, 22 * u, 22 * u, 5 * u, ORANGE);
}

static void icon_svg(Buf *out, int N, double margin)
{
	Buf body = { 0 };
	icon_body(&body, N, margin);
	svg_doc(out, N, N, &body, NULL);
	bfree(&body);
}

/* A PNG's bytes and its width, from its IHDR. */
static char *read_png(const char *rel, size_t *len, unsigned *w)
{
	char p[4096];
	path_of(p, sizeof p, rel);
	char *d = fetch_read(p, len);
	if (!d || *len < 24 || memcmp(d, "\x89PNG\r\n\x1a\n", 8))
		die("%s: not a PNG", p);
	const unsigned char *u = (const unsigned char *)d + 16;
	*w = (unsigned)u[0] << 24 | (unsigned)u[1] << 16 | (unsigned)u[2] << 8 |
		 u[3];
	return d;
}

static void put_le(Buf *b, uint32_t v, int bytes)
{
	for (int i = 0; i < bytes; i++) {
		const unsigned char c = (unsigned char)(v >> (8 * i));
		bmem(b, &c, 1);
	}
}

static void put_be(Buf *b, uint32_t v)
{
	for (int i = 3; i >= 0; i--) {
		const unsigned char c = (unsigned char)(v >> (8 * i));
		bmem(b, &c, 1);
	}
}

/* A Windows icon of the PNGs given, each an entry stored as PNG, which
 * Windows Vista and every later system reads at any size. */
static void write_ico(const char *rel, const char *const *pngs, int count)
{
	char    *data[16];
	size_t   len[16];
	unsigned w[16];
	Buf      b = { 0 };
	put_le(&b, 0, 2);
	put_le(&b, 1, 2);
	put_le(&b, (uint32_t)count, 2);
	uint32_t at = 6 + 16 * (uint32_t)count;
	for (int i = 0; i < count; i++) {
		data[i] = read_png(pngs[i], &len[i], &w[i]);
		put_le(&b, w[i] >= 256 ? 0 : w[i], 1);
		put_le(&b, w[i] >= 256 ? 0 : w[i], 1);
		put_le(&b, 0, 1);
		put_le(&b, 0, 1);
		put_le(&b, 1, 2);
		put_le(&b, 32, 2);
		put_le(&b, (uint32_t)len[i], 4);
		put_le(&b, at, 4);
		at += (uint32_t)len[i];
	}
	for (int i = 0; i < count; i++) {
		bmem(&b, data[i], len[i]);
		free(data[i]);
	}
	write_buf(rel, &b);
	bfree(&b);
}

/* Apple's icon types that hold a PNG, by pixel width: the 1x and the 2x
 * of each point size, which is why most widths are two. */
typedef struct {
	const char *type;
	unsigned    width;
} IcnsType;

static const IcnsType ICNS[] = {
	{ "icp4", 16 },	  { "icp5", 32 },  { "icp6", 64 },	{ "ic07", 128 },
	{ "ic08", 256 },  { "ic09", 512 }, { "ic10", 1024 }, { "ic11", 32 },
	{ "ic12", 64 },	  { "ic13", 256 }, { "ic14", 512 },
};

static void write_icns(const char *rel, const char *const *pngs, int count)
{
	Buf entries = { 0 };
	for (size_t t = 0; t < sizeof ICNS / sizeof ICNS[0]; t++) {
		for (int i = 0; i < count; i++) {
			size_t   len;
			unsigned w;
			char    *d = read_png(pngs[i], &len, &w);
			if (w == ICNS[t].width) {
				bput(&entries, "%s", ICNS[t].type);
				put_be(&entries, (uint32_t)len + 8);
				bmem(&entries, d, len);
			}
			free(d);
		}
	}
	Buf b = { 0 };
	bput(&b, "icns");
	put_be(&b, (uint32_t)entries.n + 8);
	bcat(&b, &entries);
	write_buf(rel, &b);
	bfree(&b);
	bfree(&entries);
}

static void copy_rel(const char *from, const char *to)
{
	char a[4096], z[4096], dir[4096];
	path_of(a, sizeof a, from);
	path_of(z, sizeof z, to);
	snprintf(dir, sizeof dir, "%s", z);
	*strrchr(dir, '/') = '\0';
	fetch_mkdir_p(dir);
	if (!fetch_copy(a, z))
		die("%s to %s: cannot copy it", a, z);
}

/* The app icon's PNGs as pixels a program hands fnl_set_icon(), for the
 * programs this tree builds, which have no PNG decoder: a C header, each
 * size a run-length list of {count, 0xAARRGGBB} with the alpha straight,
 * since the pictures are mostly flat. Decoded by libpng from the files
 * written above, so the pixels are the kit's PNGs' exactly. To 256: the
 * titlebar, a taskbar and a switcher want no more, and a Mac's Dock
 * takes the bundle's .icns where there is one. */
static void icon_header(void)
{
	static const int SIZES[] = { 16, 24, 32, 48, 64, 128, 256 };
	enum { N = sizeof SIZES / sizeof SIZES[0] };
	Buf h = { 0 };
	bput(&h, "/*\n"
			 " * SPDX-License-Identifier: MIT\n"
			 " *\n"
			 " * Copyright (c) 2026 Janos Sonntag\n"
			 " *\n"
			 " * The brand kit's app icon (icon/app/fenestal-icon-<n>.png) as "
			 "pixels,\n"
			 " * for fnl_set_icon(). Generated by tools/mkbrand.c: regenerate, "
			 "do not\n"
			 " * edit. Each size is runs of one pixel, {count, 0xAARRGGBB},\n"
			 " * the alpha straight and the colour sRGB, rows top first.\n"
			 " */\n"
			 "#ifndef FENESTAL_ICON_H\n"
			 "#define FENESTAL_ICON_H\n\n"
			 "#include <stdint.h>\n\n");
	int runs[N];
	for (int s = 0; s < N; s++) {
		char rel[128], p[4096];
		snprintf(rel, sizeof rel, "icon/app/fenestal-icon-%d.png", SIZES[s]);
		path_of(p, sizeof p, rel);
		size_t len = 0;
		char *d    = fetch_read(p, &len);
		if (!d)
			die("%s: cannot read it", p);
		png_image im;
		memset(&im, 0, sizeof im);
		im.version = PNG_IMAGE_VERSION;
		if (!png_image_begin_read_from_memory(&im, d, len))
			die("%s: %s", p, im.message);
		im.format = PNG_FORMAT_RGBA;
		if ((int)im.width != SIZES[s] || (int)im.height != SIZES[s])
			die("%s: %ux%u", p, im.width, im.height);
		unsigned char *px = malloc(PNG_IMAGE_SIZE(im));
		if (!px || !png_image_finish_read(&im, NULL, px, 0, NULL))
			die("%s: %s", p, im.message);
		bput(&h, "static const uint32_t FENESTAL_ICON_%d[][2] = {", SIZES[s]);
		const size_t n = (size_t)SIZES[s] * (size_t)SIZES[s];
		runs[s]        = 0;
		for (size_t i = 0; i < n;) {
			const unsigned char *c = px + i * 4u;
			size_t k               = 1;
			while (i + k < n && !memcmp(px + (i + k) * 4u, c, 4))
				k++;
			const unsigned v = (unsigned)c[3] << 24 | (unsigned)c[0] << 16 |
							   (unsigned)c[1] << 8 | c[2];
			bput(&h, "%s{%zu,0x%08x},", runs[s] % 3 ? " " : "\n\t", k, v);
			runs[s]++;
			i += k;
		}
		bput(&h, "\n};\n\n");
		free(px);
		free(d);
	}
	bput(&h, "/* The sizes, smallest first. */\n"
			 "static const struct {\n"
			 "\tint size, runs;\n"
			 "\tconst uint32_t (*run)[2];\n"
			 "} FENESTAL_ICON[] = {\n");
	for (int s = 0; s < N; s++)
		bput(&h, "\t{ %d, %d, FENESTAL_ICON_%d },\n", SIZES[s], runs[s],
			 SIZES[s]);
	bput(&h, "};\n\n#endif\n");
	write_buf("icon/c/fenestal-icon.h", &h);
	bfree(&h);
}

static void icons(void)
{
	static const int APP[] = { 16, 24, 32, 48, 64, 128, 256, 512, 1024 };
	char             rel[512];
	for (size_t i = 0; i < sizeof APP / sizeof APP[0]; i++) {
		Buf s = { 0 };
		icon_svg(&s, APP[i], -1);
		snprintf(rel, sizeof rel, "icon/app/fenestal-icon-%d.png", APP[i]);
		render(&s, rel, 0);
		bfree(&s);
	}
	Buf s = { 0 };
	icon_svg(&s, 1024, -1);
	write_buf("icon/app/fenestal-icon.svg", &s);
	bfree(&s);

	/* Windows: every size the shell asks for, the small ones hand-fitted. */
	static const char *const WIN[] = {
		"icon/app/fenestal-icon-16.png",  "icon/app/fenestal-icon-24.png",
		"icon/app/fenestal-icon-32.png",  "icon/app/fenestal-icon-48.png",
		"icon/app/fenestal-icon-64.png",  "icon/app/fenestal-icon-128.png",
		"icon/app/fenestal-icon-256.png",
	};
	write_ico("icon/windows/fenestal.ico", WIN, 7);

	/* macOS: Apple's grid, an 824-unit body in 1024 with a soft shadow,
	 * and the .icns of it at every size Apple names. */
	const double u   = 824.0 / 52;
	Buf          mac = { 0 };
	bput(&mac,
		 "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"1024\" "
		 "height=\"1024\" viewBox=\"0 0 1024 1024\"><defs><filter id=\"s\" "
		 "x=\"-20%%\" y=\"-20%%\" width=\"140%%\" height=\"140%%\">"
		 "<feDropShadow dx=\"0\" dy=\"12\" stdDeviation=\"14\" "
		 "flood-color=\"#000\" flood-opacity=\"0.28\"/></filter></defs>"
		 "<path d=\"");
	rr(&mac, 100, 100, 824, 824, 185);
	bput(&mac, "\" fill=\"" COBALT "\" filter=\"url(#s)\"/>");
	rr_fill(&mac, 100 + 9 * u, 100 + 9 * u, 34 * u, 34 * u, 7 * u, WHITE);
	rr_fill(&mac, 100 + 21 * u, 100 + 21 * u, 22 * u, 22 * u, 5 * u, ORANGE);
	bput(&mac, "</svg>");
	write_buf("icon/macos/fenestal-macos.svg", &mac);
	bfree(&mac);
	rsvg("icon/macos/fenestal-macos.svg", "icon/macos/fenestal-macos-1024.png",
		 1024);
	static const int MAC[] = { 16, 32, 64, 128, 256, 512 };
	const char      *pngs[7];
	char             names[6][64];
	for (int i = 0; i < 6; i++) {
		snprintf(names[i], sizeof names[i], "icon/macos/.icns-%d.png", MAC[i]);
		rsvg("icon/macos/fenestal-macos.svg", names[i], MAC[i]);
		pngs[i] = names[i];
	}
	pngs[6] = "icon/macos/fenestal-macos-1024.png";
	write_icns("icon/macos/fenestal.icns", pngs, 7);
	for (int i = 0; i < 6; i++) {
		char p[4096];
		path_of(p, sizeof p, names[i]);
		unlink(p);
	}

	/* Linux: the hicolor theme's sizes, and the AppDir's root icon. */
	for (size_t i = 0; i + 1 < sizeof APP / sizeof APP[0]; i++) {
		char from[128], to[128];
		snprintf(from, sizeof from, "icon/app/fenestal-icon-%d.png", APP[i]);
		snprintf(to, sizeof to, "icon/linux/hicolor/%dx%d/apps/fenestal.png",
				 APP[i], APP[i]);
		copy_rel(from, to);
	}
	copy_rel("icon/app/fenestal-icon.svg",
			 "icon/linux/hicolor/scalable/apps/fenestal.svg");
	copy_rel("icon/app/fenestal-icon-256.png", "icon/linux/fenestal.png");

	/* The web's. */
	static const char *const FAV[] = {
		"icon/app/fenestal-icon-16.png",
		"icon/app/fenestal-icon-32.png",
		"icon/app/fenestal-icon-48.png",
	};
	write_ico("icon/web/favicon.ico", FAV, 3);
	icon_svg(&s, 64, 0);
	write_buf("icon/web/favicon.svg", &s);
	bfree(&s);
	Buf body = { 0 };
	bput(&body, "<rect width=\"180\" height=\"180\" fill=\"" COBALT "\"/>");
	rr_fill(&body, 36, 36, 108, 108, 22, WHITE);
	rr_fill(&body, 84, 84, 60, 60, 14, ORANGE);
	svg_doc(&s, 180, 180, &body, NULL);
	render(&s, "icon/web/apple-touch-icon.png", 0);
	bfree(&s);
	bfree(&body);
	icon_svg(&s, 192, -1);
	render(&s, "icon/web/icon-192.png", 0);
	bfree(&s);
	icon_svg(&s, 512, -1);
	render(&s, "icon/web/icon-512.png", 0);
	bfree(&s);
	bput(&body, "<rect width=\"512\" height=\"512\" fill=\"" COBALT "\"/>");
	rr_fill(&body, 128, 128, 256, 256, 52, WHITE);
	rr_fill(&body, 240, 240, 144, 144, 34, ORANGE);
	svg_doc(&s, 512, 512, &body, NULL);
	render(&s, "icon/web/icon-maskable-512.png", 0);
	bfree(&s);
	bfree(&body);
	bput(&s,
		 "{\n"
		 "  \"name\": \"Fenestal\",\n"
		 "  \"short_name\": \"Fenestal\",\n"
		 "  \"icons\": [\n"
		 "    {\n"
		 "      \"src\": \"icon-192.png\",\n"
		 "      \"sizes\": \"192x192\",\n"
		 "      \"type\": \"image/png\"\n"
		 "    },\n"
		 "    {\n"
		 "      \"src\": \"icon-512.png\",\n"
		 "      \"sizes\": \"512x512\",\n"
		 "      \"type\": \"image/png\"\n"
		 "    },\n"
		 "    {\n"
		 "      \"src\": \"icon-maskable-512.png\",\n"
		 "      \"sizes\": \"512x512\",\n"
		 "      \"type\": \"image/png\",\n"
		 "      \"purpose\": \"maskable\"\n"
		 "    }\n"
		 "  ],\n"
		 "  \"theme_color\": \"" COBALT "\",\n"
		 "  \"background_color\": \"" WHITE "\",\n"
		 "  \"display\": \"standalone\"\n"
		 "}");
	write_buf("icon/web/site.webmanifest", &s);
	bfree(&s);
}

/* ---- pictograms ---------------------------------------------------------- */

/* Drawn on a 48-unit grid with 3-unit rounded strokes, in four inks named
 * by token and painted per theme: INK the line, AMB the one accent, MUL
 * a muted second line, BG the ground a shape cuts out of. */
#define SW 3.0

static void P(Buf *b, const char *d, const char *c, double w)
{
	bput(b,
		 "<path d=\"%s\" fill=\"none\" stroke=\"%s\" stroke-width=\"%s\" "
		 "stroke-linecap=\"round\" stroke-linejoin=\"round\"/>",
		 d, c, n(w));
}

static void F(Buf *b, const char *d, const char *c)
{
	bput(b, "<path d=\"%s\" fill=\"%s\"/>", d, c);
}

static double min3(double a, double b, double c)
{
	const double m = a < b ? a : b;
	return m < c ? m : c;
}

static void Rf(Buf *b, double x, double y, double w, double h, const char *c)
{
	bput(b,
		 "<rect x=\"%s\" y=\"%s\" width=\"%s\" height=\"%s\" rx=\"%s\" "
		 "fill=\"%s\"/>",
		 n(x), n(y), n(w), n(h), n(min3(2.5, w / 2, h / 2)), c);
}

static void Rs(Buf *b, double x, double y, double w, double h, const char *c,
			   double sw)
{
	const double rx = w / 4 < 5 ? w / 4 : 5;
	bput(b,
		 "<rect x=\"%s\" y=\"%s\" width=\"%s\" height=\"%s\" rx=\"%s\" "
		 "fill=\"none\" stroke=\"%s\" stroke-width=\"%s\"/>",
		 n(x), n(y), n(w), n(h), n(rx), c, n(sw));
}

/* A window: a rounded outline and its titlebar, filled, with rounded top
 * corners; on a ground of fill where one is given. */
static void Win(Buf *b, double x, double y, double w, double h, double tb,
				const char *c, const char *tbc, double r, const char *fill)
{
	if (fill)
		bput(b,
			 "<rect x=\"%s\" y=\"%s\" width=\"%s\" height=\"%s\" rx=\"%s\" "
			 "fill=\"%s\"/>",
			 n(x + 1.5), n(y + 1.5), n(w - 3), n(h - 3), n(r - 1.5), fill);
	bput(b,
		 "<path d=\"M%s,%s V%s A%s,%s 0 0 1 %s,%s H%s A%s,%s 0 0 1 %s,%s "
		 "V%s Z\" fill=\"%s\"/>",
		 n(x), n(y + tb), n(y + r), n(r), n(r), n(x + r), n(y), n(x + w - r),
		 n(r), n(r), n(x + w), n(y + r), n(y + tb), tbc ? tbc : c);
	bput(b,
		 "<rect x=\"%s\" y=\"%s\" width=\"%s\" height=\"%s\" rx=\"%s\" "
		 "fill=\"none\" stroke=\"%s\" stroke-width=\"3\"/>",
		 n(x + 1.5), n(y + 1.5), n(w - 3), n(h - 3), n(r - 1.5), c);
}

#define INK "INK"
#define AMB "AMB"
#define MUL "MUL"
#define BG  "BG"

static void picto(Buf *b, int which)
{
	char d[64];
	switch (which) {
	case 0: /* window: the library's frame with its titlebar */
		Win(b, 6, 6, 36, 36, 10, INK, NULL, 6, NULL);
		bput(b, "<circle cx=\"31.5\" cy=\"11\" r=\"1.6\" fill=\"BG\"/>"
				"<circle cx=\"36.5\" cy=\"11\" r=\"1.6\" fill=\"BG\"/>");
		break;
	case 1: /* backends: four windows of the build, one chosen */
		Win(b, 4, 7, 19, 16, 6, INK, NULL, 4, NULL);
		Win(b, 25, 7, 19, 16, 6, INK, NULL, 4, NULL);
		Win(b, 4, 25, 19, 16, 6, INK, NULL, 4, NULL);
		Win(b, 25, 25, 19, 16, 6, AMB, NULL, 4, NULL);
		break;
	case 2: /* the renderer's GPU */
		Rs(b, 13.5, 13.5, 21, 21, INK, SW);
		Rf(b, 19, 19, 10, 10, AMB);
		for (int x = 19; x <= 29; x += 5) {
			snprintf(d, sizeof d, "M%d,6 V10", x);
			P(b, d, INK, SW);
			snprintf(d, sizeof d, "M%d,38 V42", x);
			P(b, d, INK, SW);
			snprintf(d, sizeof d, "M6,%d H10", x);
			P(b, d, INK, SW);
			snprintf(d, sizeof d, "M38,%d H42", x);
			P(b, d, INK, SW);
		}
		break;
	case 3: /* swapchain: images in rotation */
		Rs(b, 18, 6, 24, 18, MUL, 2);
		Rf(b, 12, 12, 26, 20, BG);
		Rs(b, 13, 13, 24, 18, MUL, 2);
		Win(b, 5, 19, 28, 23, 8, INK, AMB, 6, BG);
		break;
	case 4: /* render thread: a thread with frames, the current one amber */
		P(b, "M4,24 H44", INK, SW);
		for (int x = 10; x <= 40; x += 10) {
			snprintf(d, sizeof d, "M%d,18 V30", x);
			P(b, d, INK, SW);
		}
		Rf(b, 21.5, 20, 7, 8, AMB);
		break;
	case 5: /* frame pacing: evenly spaced presents */
		for (int x = 8; x <= 35; x += 9)
			Rf(b, x, 14, 4, 20, x == 26 ? AMB : INK);
		P(b, "M4,40 H44", MUL, 2);
		break;
	case 6: /* late latch: input sampled as late as the frame allows */
		P(b, "M6,30 H42", INK, SW);
		P(b, "M6,24 V36", INK, SW);
		P(b, "M42,24 V36", INK, SW);
		F(b, "M34,12 L40,12 L37,20 Z", AMB);
		P(b, "M37,20 V30", AMB, 2);
		break;
	case 7: /* text overlay: lines of text over the scene */
		Rs(b, 7.5, 7.5, 33, 33, INK, SW);
		Rf(b, 13, 14, 16, 3, INK);
		Rf(b, 13, 21, 22, 3, INK);
		Rf(b, 13, 28, 12, 3, INK);
		Rf(b, 27, 27, 3, 9, AMB);
		break;
	case 8: /* your scene: the stack, your row in the middle */
		Rf(b, 14, 5, 28, 5, INK);
		Rf(b, 14, 13, 28, 5, INK);
		Rf(b, 14, 21, 28, 6, AMB);
		Rf(b, 14, 30, 28, 5, INK);
		Rf(b, 14, 38, 28, 5, INK);
		P(b, "M5,20 L10,24 L5,28", AMB, 2.5);
		break;
	case 9: /* antialiasing: stairs against the edge */
		F(b, "M6,42 V36 H12 V30 H18 V24 H24 V18 H30 V12 H36 V6 H42 V42 Z",
		  INK);
		P(b, "M6,36 L36,6", AMB, 2.5);
		break;
	case 10: /* device-loss recovery */
		P(b, "M37,15 A15,15 0 1 0 39,27", INK, SW);
		F(b, "M32,8 L41,8 L41,17 Z", INK);
		Rf(b, 19, 19, 10, 10, AMB);
		break;
	case 11: /* bare display (KMS): the window is the whole output */
		Rf(b, 5, 7, 38, 26, AMB);
		Rs(b, 5.5, 7.5, 37, 25, INK, SW);
		P(b, "M24,33 V40", INK, SW);
		P(b, "M16,41.5 H32", INK, SW);
		break;
	case 12: /* agent: the port an agent drives the window through */
		Win(b, 6, 6, 36, 36, 9, INK, NULL, 6, NULL);
		P(b, "M16,30 L22,24 L16,18", AMB, 3);
		Rf(b, 25, 29, 8, 3, INK);
		break;
	case 13: /* a move to another GPU */
		Rs(b, 4.5, 16.5, 13, 13, INK, SW);
		Rf(b, 8, 20, 6, 6, INK);
		Rs(b, 31, 17, 12, 12, MUL, 2);
		Rf(b, 34, 20, 6, 6, MUL);
		P(b, "M21,23 H25", AMB, SW);
		F(b, "M24,18 L30,23 L24,28 Z", AMB);
		break;
	case 14: /* one build per operating system */
		Rf(b, 10, 6, 28, 8, INK);
		Rf(b, 10, 20, 28, 8, AMB);
		Rf(b, 10, 34, 28, 8, INK);
		P(b, "M6,10 V38", MUL, 2);
		P(b, "M42,10 V38", MUL, 2);
		break;
	case 15: /* the portable C11 header */
		F(b, "M10,6 H30 L38,14 V42 H10 Z", "none");
		P(b, "M11.5,7.5 H29.5 L36.5,14.5 V40.5 H11.5 Z", INK, SW);
		Rf(b, 17, 22, 14, 3, INK);
		Rf(b, 17, 28, 14, 3, INK);
		Rf(b, 17, 34, 8, 3, AMB);
		break;
	}
}

static const char *const PICTOS[] = {
	"window",		"backends",	  "gpu",		  "swapchain",
	"render-thread", "frame-pacing", "late-latch",   "overlay",
	"your-scene",	  "antialiasing", "recovery",	  "bare-display",
	"agent",		  "gpu-move",	  "one-build",	  "header",
};
#define PICTO_COUNT (int)(sizeof PICTOS / sizeof PICTOS[0])

typedef struct {
	const char *name, *ink, *amb, *mul, *bg;
} Theme;

static const Theme THEMES[] = {
	{ "cobalt", COBALT, ORANGE, "#A3B0F5", WHITE },
	{ "navy", NAVY, ORANGE, "#9AA1C6", WHITE },
	{ "white", WHITE, ORANGE, "#5D6AB8", NAVY },
};

/* The tokens painted: each "TOKEN" in quotes replaced by its colour. */
static void paint(Buf *out, const Buf *in, const Theme *t)
{
	static const char *const TOK[] = { "\"INK\"", "\"AMB\"", "\"MUL\"",
									   "\"BG\"" };
	const char *col[] = { t->ink, t->amb, t->mul, t->bg };
	const char *s     = in->p ? in->p : "";
	while (*s) {
		int k = -1;
		for (int i = 0; i < 4 && k < 0; i++)
			if (!strncmp(s, TOK[i], strlen(TOK[i])))
				k = i;
		if (k >= 0) {
			bput(out, "\"%s\"", col[k]);
			s += strlen(TOK[k]);
		} else {
			bmem(out, s++, 1);
		}
	}
}

static void pictograms(void)
{
	for (size_t t = 0; t < sizeof THEMES / sizeof THEMES[0]; t++) {
		for (int i = 0; i < PICTO_COUNT; i++) {
			Buf raw = { 0 }, body = { 0 }, s = { 0 };
			picto(&raw, i);
			paint(&body, &raw, &THEMES[t]);
			svg_doc(&s, 48, 48, &body, NULL);
			char rel[256], png[256];
			snprintf(rel, sizeof rel, "icon/pictograms/%s/%s.svg",
					 THEMES[t].name, PICTOS[i]);
			snprintf(png, sizeof png, "icon/pictograms/%s/png/%s-192.png",
					 THEMES[t].name, PICTOS[i]);
			write_buf(rel, &s);
			rsvg(rel, png, 192);
			bfree(&raw);
			bfree(&body);
			bfree(&s);
		}
	}
}

/* ---- marketing ----------------------------------------------------------- */

#define REPO "github.com/sothis/fenestal"

/* The mark h tall at (x, y) with the wordmark beside it; its width. */
static double lockup(Buf *out, double x, double y, double h, bool dark)
{
	const double fs = h / 1.25;
	const char  *c  = dark ? WHITE : COBALT;
	mark(out, x, y, h, c, ORANGE);
	const double w = text(out, "fenestal", WORD_FACE, fs, x + h + fs * 0.36,
						  y + fs * 0.995, c, WORD_TRACKING, START);
	return h + fs * 0.36 + w;
}

static double lockup_width(double h)
{
	Buf          b = { 0 };
	const double w = lockup(&b, 0, 0, h, true);
	bfree(&b);
	return w;
}

/* Runs of one line in turns of face, a mono run a little smaller so its
 * x-height meets the sans's. */
typedef struct {
	const char *s;
	Face        face;
} Run;

static void runs(Buf *out, const Run *r, int count, double size, double x,
				 double y, const char *fill)
{
	for (int i = 0; i < count; i++) {
		const bool mono = r[i].face == MONO || r[i].face == MONO_MEDIUM;
		x += text(out, r[i].s, r[i].face, size * (mono ? 0.94 : 1), x, y,
				  fill, 0, START);
	}
}

typedef struct {
	const char *name, *detail, *count;
} Row;

static const Row ROWS[] = {
	{ "backend", "window, input, outputs, scale, timing, wake-up",
	  "5 backends" },
	{ "renderer", "device, swapchain, targets, loss recovery",
	  "3 renderers" },
	{ "frame", "pacing, late latch, render scale, AA modes", "1 policy" },
	{ "your scene", "a command buffer, inside a pass, viewport set",
	  "per graphics API" },
	{ "overlay", "text, rectangles, strokes, client decorations",
	  "platform-agnostic" },
};

/* The library's layers as rows, the caller's in orange with an arrow. */
static void stack(Buf *out, double x, double y, double w, double rh,
				  double gap, bool dark, bool detail, double fs)
{
	const double r      = rh * 0.28;
	const char  *fill   = dark ? NAVY2 : WHITE;
	const char  *line   = dark ? LINE_D : "#CDD4F6";
	const char  *name_c = dark ? WHITE : NAVY;
	const char  *det_c  = dark ? MUTED_D : MUTED_L;
	for (size_t i = 0; i < sizeof ROWS / sizeof ROWS[0]; i++) {
		const double ry   = y + (double)i * (rh + gap);
		const bool   mine = !strcmp(ROWS[i].name, "your scene");
		if (mine) {
			rr_fill(out, x, ry, w, rh, r, ORANGE);
			const double cx = x - rh * 0.55, cy = ry + rh / 2, c = rh * 0.2;
			/* A tenth of a unit: the chevron's points as it was drawn. */
			bput(out,
				 "<path d=\"M%.1f,%.1f L%.1f,%.1f L%.1f,%.1f\" fill=\"none\" "
				 "stroke=\"" ORANGE "\" stroke-width=\"%.1f\" "
				 "stroke-linecap=\"round\" stroke-linejoin=\"round\"/>",
				 cx - c * 0.6, cy - c, cx + c * 0.5, cy, cx - c * 0.6, cy + c,
				 rh * 0.09);
		} else {
			bput(out, "<path d=\"");
			rr(out, x + 0.75, ry + 0.75, w - 1.5, rh - 1.5, r);
			bput(out, "\" fill=\"%s\" stroke=\"%s\" stroke-width=\"1.5\"/>",
				 fill, line);
		}
		const double base = ry + rh / 2 + fs * 0.36;
		text(out, ROWS[i].name, MONO_MEDIUM, fs, x + rh * 0.42, base,
			 mine ? NAVY : name_c, 0, START);
		if (detail)
			text(out, ROWS[i].detail, MONO, fs * 0.82,
				 x + rh * 0.42 + fs * 7.2, base, mine ? NAVY : det_c, 0,
				 START);
		text(out, ROWS[i].count, MONO, fs * 0.82, x + w - rh * 0.42, base,
			 mine ? NAVY : det_c, 0, END);
	}
}

/* The marketing picture: its SVG and its PNG at its size, and at twice
 * where asked. */
static void doc(const char *name, double W, double H, const Buf *body,
				const char *bg, bool x2)
{
	Buf s = { 0 };
	svg_doc(&s, W, H, body, bg);
	char rel[256], png[256];
	snprintf(rel, sizeof rel, "marketing/%s.svg", name);
	write_buf(rel, &s);
	snprintf(png, sizeof png, "marketing/%s.png", name);
	rsvg(rel, png, (int)W);
	if (x2) {
		snprintf(png, sizeof png, "marketing/%s@2x.png", name);
		rsvg(rel, png, (int)W * 2);
	}
	bfree(&s);
}

/* The bodies the overview takes again. */
static Buf social_body, layer_light_body;

static void marketing(void)
{
	/* The GitHub social preview: the window itself, off the corner. */
	Buf *b = &social_body;
	mark(b, 790, 170, 580, COBALT, ORANGE);
	text(b, "fenestal", WORD_FACE, 66, 80, 148, WHITE, WORD_TRACKING, START);
	text(b, "A window around", SANS_MEDIUM, 60, 80, 292, WHITE, -0.01, START);
	text(b, "your scene.", SANS_MEDIUM, 60, 80, 362, WHITE, -0.01, START);
	text(b, "Portable C11. Five backends, three renderers,", SANS, 24, 80, 438,
		 MUTED_D, 0, START);
	text(b, "one frame policy. The scene is yours.", SANS, 24, 80, 472,
		 MUTED_D, 0, START);
	text(b, REPO, MONO, 20, 80, 566, MUTED_D, 0, START);
	doc("github-social-preview-1280x640", 1280, 640, b, NAVY, true);

	/* The README banners, dark and light. */
	for (int dark = 1; dark >= 0; dark--) {
		Buf         c   = { 0 };
		const char *sub = dark ? MUTED_D : MUTED_L;
		lockup(&c, 72, 76, 96, dark);
		text(&c, "A portable C11 library: a window, a device, a swapchain,",
			 SANS, 22, 72, 236, sub, 0, START);
		text(&c,
			 "a render thread and a text overlay, around a scene that is "
			 "yours.",
			 SANS, 22, 72, 268, sub, 0, START);
		stack(&c, 840, 42, 368, 40, 9, dark, false, 15);
		doc(dark ? "readme-banner-dark-1280x320"
				 : "readme-banner-light-1280x320",
			1280, 320, &c, dark ? NAVY : WHITE, true);
		bfree(&c);
	}

	/* The social header, cobalt, centred clear of an avatar's corner. */
	Buf c = { 0 };
	lockup(&c, (1500 - lockup_width(96)) / 2, 110, 96, true);
	text(&c, "A window around your scene.", SANS, 40, 750, 300, WHITE, 0,
		 MIDDLE);
	text(&c, "Wayland, X11, KMS, Win32, Cocoa. Vulkan, Direct3D 12, Metal.",
		 MONO, 20, 750, 356, "#D3DAFF", 0, MIDDLE);
	doc("social-header-1500x500", 1500, 500, &c, COBALT, false);
	bfree(&c);

	/* The release card. */
	mark(&c, 790, 230, 500, COBALT, ORANGE);
	lockup(&c, 80, 72, 60, true);
	text(&c, "1.0", SANS_MEDIUM, 210, 70, 370, WHITE, -0.03, START);
	text(&c, "A program built against 1.x builds and runs", SANS, 28, 80, 452,
		 WHITE, 0, START);
	text(&c, "against every later 1.y, at the source and the binary.", SANS,
		 28, 80, 492, WHITE, 0, START);
	static const char *const FACTS[][2] = {
		{ "ABI", "FENESTAL_1_0" },
		{ "Headers", "C11, C++11 to C++20" },
		{ "Licence", "MIT" },
	};
	for (int i = 0; i < 3; i++) {
		const double x = 80 + i * 250;
		text(&c, FACTS[i][0], SANS_MEDIUM, 17, x, 566, ORANGE, 0, START);
		text(&c, FACTS[i][1], MONO, 20, x, 596, WHITE, 0, START);
	}
	doc("release-card-1.0-1200x675", 1200, 675, &c, NAVY, true);
	bfree(&c);

	/* What the library owns, dark and light. */
	for (int dark = 1; dark >= 0; dark--) {
		Buf        *d   = dark ? &c : &layer_light_body;
		const char *fg  = dark ? WHITE : NAVY;
		const char *sub = dark ? MUTED_D : MUTED_L;
		lockup(d, 120, 84, 52, dark);
		text(d, "The library owns the frame.", SANS_MEDIUM, 56, 120, 236, fg,
			 -0.01, START);
		const Run line[] = {
			{ "It stops at one place: ", SANS },
			{ "on_record", MONO },
			{ ", where you record the scene.", SANS },
		};
		runs(d, line, 3, 24, 120, 286, sub);
		stack(d, 170, 360, 1310, 76, 18, dark, true, 24);
		doc(dark ? "layer-stack-dark-1600x900" : "layer-stack-light-1600x900",
			1600, 900, d, dark ? NAVY : MIST, false);
		if (dark)
			bfree(&c);
	}

	/* The platforms. */
	lockup(&c, 120, 84, 52, true);
	text(&c, "One build per operating system.", SANS_MEDIUM, 56, 120, 236,
		 WHITE, -0.01, START);
	text(&c,
		 "Every backend and renderer the system has; the program opens the "
		 "first that works.",
		 SANS, 24, 120, 286, MUTED_D, 0, START);
	static const struct {
		const char *os, *backends[3], *renderers[2];
	} OSES[] = {
		{ "Linux", { "Wayland", "X11", "KMS" }, { "Vulkan", NULL } },
		{ "FreeBSD", { "Wayland", "X11", "KMS" }, { "Vulkan", NULL } },
		{ "Windows", { "Win32", NULL, NULL }, { "Direct3D 12", "Vulkan" } },
		{ "macOS", { "Cocoa", NULL, NULL }, { "Metal", "Vulkan (MoltenVK)" } },
	};
	const double cw = 320, gx = 24, x0 = 120, y0 = 360, ch = 440;
	for (int i = 0; i < 4; i++) {
		const double x = x0 + i * (cw + gx);
		rr_fill(&c, x, y0, cw, ch, 22, COBALT);
		rr_fill(&c, x + 10, y0 + 76, cw - 20, ch - 86, 14, NAVY2);
		text(&c, OSES[i].os, SANS_MEDIUM, 30, x + 30, y0 + 50, WHITE, 0,
			 START);
		text(&c, "Backends", SANS_MEDIUM, 17, x + 30, y0 + 124, ORANGE, 0,
			 START);
		for (int j = 0; j < 3 && OSES[i].backends[j]; j++)
			text(&c, OSES[i].backends[j], MONO, 22, x + 30, y0 + 160 + j * 34,
				 WHITE, 0, START);
		text(&c, "Renderers", SANS_MEDIUM, 17, x + 30, y0 + 300, ORANGE, 0,
			 START);
		for (int j = 0; j < 2 && OSES[i].renderers[j]; j++)
			text(&c, OSES[i].renderers[j], MONO, 22, x + 30,
				 y0 + 336 + j * 34, WHITE, 0, START);
	}
	doc("platforms-1600x900", 1600, 900, &c, NAVY, false);
	bfree(&c);

	/* The stickers: transparent, with a white die-cut border. */
	const double u = 1000.0 / 52;
	rr_fill(&c, 40, 40, 1120, 1120, 330, WHITE);
	rr_fill(&c, 100, 100, 1000, 1000, 15 * u, COBALT);
	rr_fill(&c, 100 + 9 * u, 100 + 9 * u, 34 * u, 34 * u, 7 * u, WHITE);
	rr_fill(&c, 100 + 21 * u, 100 + 21 * u, 22 * u, 22 * u, 5 * u, ORANGE);
	doc("sticker-mark-1200", 1200, 1200, &c, NULL, false);
	bfree(&c);
	const double W2 = lockup_width(200) + 240;
	rr_fill(&c, 20, 20, W2 - 40, 400, 200, WHITE);
	rr_fill(&c, 50, 50, W2 - 100, 340, 170, NAVY);
	lockup(&c, 120, 120, 200, true);
	doc("sticker-lockup", (int)W2, 440, &c, NULL, false);
	bfree(&c);
}

/* ---- the overview -------------------------------------------------------- */

/* One sheet of the kit: the two lockups, the palette, the app icon at
 * each size with the pictograms, and the social preview and the layer
 * stack, each taken again from what made it. */
static void nest(Buf *out, double x, double y, double w, double h,
				 double vw, double vh, const Buf *body, const char *bg)
{
	bput(out,
		 "<svg x=\"%s\" y=\"%s\" width=\"%s\" height=\"%s\" viewBox=\"0 0 "
		 "%s %s\">",
		 n(x), n(y), n(w), n(h), n(vw), n(vh));
	if (bg)
		bput(out, "<rect width=\"%s\" height=\"%s\" fill=\"%s\"/>", n(vw),
			 n(vh), bg);
	bcat(out, body);
	bput(out, "</svg>");
}

static void overview(void)
{
	Buf o = { 0 };

	/* The lockups, on white and on navy. */
	bput(&o, "<rect width=\"800\" height=\"300\" fill=\"" WHITE "\"/>");
	bput(&o, "<rect x=\"800\" width=\"800\" height=\"300\" fill=\"" NAVY
			 "\"/>");
	/* The sheet's wordmark is set untracked, as it was drawn: a figure
	 * that shows the face, where the logo files show the lockup. */
	for (int i = 0; i < 2; i++) {
		const double x = i * 800 + 146, fs = 96;
		mark(&o, x, 90, 120, WAYS[i].frame, WAYS[i].scene);
		text(&o, "fenestal", WORD_FACE, fs, x + 120 + fs * 0.36,
			 90 + fs * 0.995, WAYS[i].word, 0, START);
	}

	/* The palette, each swatch as wide as its share of the kit: shares of
	 * 10.6 across the sheet, and the edges where they fall. */
	static const struct {
		const char *name, *hex, *ink;
		double      share;
	} SWATCH[] = {
		{ "Cobalt", COBALT, WHITE, 4 }, { "Navy", NAVY, WHITE, 3 },
		{ "Orange", ORANGE, NAVY, 1.4 }, { "Mist", MIST, NAVY, 1.2 },
		{ "White", WHITE, NAVY, 1 },
	};
	double x = 0;
	for (int i = 0; i < 5; i++) {
		const double w = 1600 * SWATCH[i].share / 10.6;
		bput(&o,
			 "<rect x=\"%s\" y=\"300\" width=\"%s\" height=\"149.1\" "
			 "fill=\"%s\"/>",
			 n(x), n(w), SWATCH[i].hex);
		text(&o, SWATCH[i].name, SANS_MEDIUM, 22, x + 24, 360, SWATCH[i].ink,
			 0, START);
		text(&o, SWATCH[i].hex, MONO, 18, x + 24, 390, SWATCH[i].ink, 0,
			 START);
		x += w;
	}

	/* The app icon at each size, hand-fitted where it is, and the
	 * pictograms, on the sheet's mist. */
	static const struct {
		int    size;
		double cx;
	} SIZES[] = { { 16, 88 },  { 24, 156 },	 { 32, 232 }, { 48, 320 },
				  { 64, 424 }, { 128, 568 }, { 256, 808 } };
	for (int i = 0; i < 7; i++) {
		const int N = SIZES[i].size;
		bput(&o, "<g transform=\"translate(%s,%s)\">",
			 n(SIZES[i].cx - N / 2.0), n(600 - N / 2.0));
		icon_body(&o, N, -1);
		bput(&o, "</g>");
		char label[8];
		snprintf(label, sizeof label, "%d", N);
		text(&o, label, MONO, 14, SIZES[i].cx, 740, MUTED_L, 0, MIDDLE);
	}
	for (int i = 0; i < PICTO_COUNT; i++) {
		Buf raw = { 0 };
		picto(&raw, i);
		bput(&o, "<g transform=\"translate(%s,%s)\">", n(1010 + (i % 8) * 70),
			 n(i < 8 ? 505 : 605));
		paint(&o, &raw, &THEMES[0]);
		bput(&o, "</g>");
		bfree(&raw);
	}

	/* The social preview, centred in its quarter, and the layer stack,
	 * which fills its own. */
	bput(&o, "<rect y=\"750\" width=\"800\" height=\"450\" fill=\"" NAVY
			 "\"/>");
	nest(&o, 0, 775, 800, 400, 1280, 640, &social_body, NAVY);
	nest(&o, 800, 750, 800, 450, 1600, 900, &layer_light_body, MIST);

	Buf s = { 0 };
	svg_doc(&s, 1600, 1200, &o, MIST);
	render(&s, "fenestal-brand-overview.png", 0);
	bfree(&s);
	bfree(&o);
}

int main(int argc, char **argv)
{
	if (argc != 3) {
		fprintf(stderr, "usage: mkbrand <fonts-dir> <out-dir>\n");
		return 2;
	}
	out_dir = argv[2];
	if (!fetch_isdir(out_dir))
		die("%s: no such directory", out_dir);
	load_fonts(argv[1]);
	make_pen();
	logos();
	icons();
	icon_header();
	pictograms();
	marketing();
	overview();
	bfree(&social_body);
	bfree(&layer_light_body);
	for (int i = 0; i < FACE_COUNT; i++)
		hb_font_destroy(fonts[i]);
	hb_draw_funcs_destroy(pen);
	printf("mkbrand: %s made\n", out_dir);
	return 0;
}
