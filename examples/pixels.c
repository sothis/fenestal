/*
 * SPDX-License-Identifier: CC0-1.0
 *
 * Written in 2026 by Janos Sonntag and dedicated to the public domain.
 *
 * A picture made on the CPU as the scene: 320 by 200 bytes through a
 * palette, as a game of another decade drew them, shown at a 4:3 shape on
 * any renderer with no shader of the program's -- `renderers` is left 0:
 * the library has this scene for each. The picture is handed over once a
 * frame from on_record, which then draws it; any thread may hand one over,
 * and the window draws the newest.
 *
 * Shows: fnl_pixels_present fnl_pixels_set_filter fnl_pixels_set_fit
 *        fnl_pixels_at fnl_content_origin_px fnl_content_size_px
 *        fnl_content_rect_pt fnl_poll_event fnl_overlay_text fnl_quit
 */

#include <fenestal/fenestal.h>

#include <stdio.h>
#include <string.h>

#define PIC_W 320
#define PIC_H 200

typedef struct {
	uint8_t pixels[PIC_W * PIC_H];
	FnlColor palette[256];
	bool palette_given; /* the library has it */
	uint32_t tick;      /* sixtieths of a second */
	FnlPictureFilter filter;
	FnlPictureFit fit;
	int at_x, at_y; /* the picture's pixel under the pointer, or -1 */
} State;

/* A ramp through four colours, so that a shifted index moves the bands. */
static void make_palette(FnlColor *pal)
{
	static const float stops[4][3] = {
		{ 0.05f, 0.05f, 0.20f }, { 0.10f, 0.60f, 0.90f },
		{ 1.00f, 0.90f, 0.40f }, { 0.80f, 0.20f, 0.30f },
	};
	for (int i = 0; i < 256; i++) {
		const int s = i / 64, n = (s + 1) % 4;
		const float t = (float)(i % 64) / 64.0f;
		float v[3];
		for (int c = 0; c < 3; c++)
			v[c] = stops[s][c] + (stops[n][c] - stops[s][c]) * t;
		pal[i] = (FnlColor){ v[0], v[1], v[2], 1.0f };
	}
}

/* Diagonal bands that move a step each sixtieth of a second, and a square
 * that follows the pointer: what a program of pixels draws is its own
 * business. */
static void draw(State *s)
{
	for (int y = 0; y < PIC_H; y++)
		for (int x = 0; x < PIC_W; x++)
			s->pixels[y * PIC_W + x] = (uint8_t)((x + y + s->tick) & 0xff);
	if (s->at_x >= 0)
		for (int y = s->at_y - 4; y <= s->at_y + 4; y++)
			for (int x = s->at_x - 4; x <= s->at_x + 4; x++)
				if (x >= 0 && y >= 0 && x < PIC_W && y < PIC_H)
					s->pixels[y * PIC_W + x] = 255;
}

/* Before the picture is taken: handed over here, it is the one this frame
 * draws. The input that moves it is drained first, for the same reason. */
static void on_record(void *ud, FnlApp *app, const FnlFrame *frame)
{
	State *s = ud;

	FnlEvent ev;
	while (fnl_poll_event(app, &ev)) {
		if (ev.type == FNL_EVENT_MOTION) {
			/* The window's point as the picture's own pixel, wherever the
			 * fit put the picture and however large. */
			double px, py;
			if (fnl_pixels_at(app, ev.motion.x, ev.motion.y, &px, &py)) {
				s->at_x = (int)px;
				s->at_y = (int)py;
			} else {
				s->at_x = s->at_y = -1;
			}
		}
		if (ev.type != FNL_EVENT_KEY || !ev.key.pressed || ev.key.repeat)
			continue;
		if (ev.key.key == FNL_KEY_ESCAPE || ev.key.key == FNL_KEY_Q)
			fnl_quit(app);
		else if (ev.key.key == FNL_KEY_F) {
			s->filter = (FnlPictureFilter)((s->filter + 1) %
										   FNL_PIXELS_FILTER_COUNT);
			fnl_pixels_set_filter(app, s->filter);
		} else if (ev.key.key == FNL_KEY_G) {
			s->fit = (FnlPictureFit)((s->fit + 1) % FNL_PIXELS_FIT_COUNT);
			/* 320x200 was made for a 4:3 monitor: its pixels are taller
			 * than they are wide. */
			fnl_pixels_set_fit(app, s->fit, 4.0f / 3.0f);
		}
	}

	/* By the clock and not by counting frames: a window is drawn at its
	 * display's rate, whatever that is. */
	s->tick = (uint32_t)(frame->time * 60.0);
	draw(s);
	FnlPicture pic;
	memset(&pic, 0, sizeof pic);
	pic.size    = sizeof pic;
	pic.pixels  = s->pixels;
	pic.width   = PIC_W;
	pic.height  = PIC_H;
	pic.format  = FNL_PIXELS_INDEXED8;
	/* The palette once is enough, once it was taken; NULL after keeps it. */
	pic.palette = s->palette_given ? NULL : s->palette;
	/* Copied here: the buffer is ours again on return. Handed over from
	 * on_record it asks for no frame -- this one draws it -- so the next
	 * frame, which makes the next picture, is asked for here. */
	if (fnl_pixels_present(app, &pic))
		s->palette_given = true;
	fnl_invalidate(app);
}

static void on_overlay(void *ud, FnlApp *app, const FnlFrame *frame)
{
	State *s = ud;
	(void)frame;
	static const char *const filters[] = { "sharp", "nearest", "linear" };
	static const char *const fits[] = { "aspect", "integer", "stretch" };
	char line[128];
	const unsigned fi = (unsigned)s->filter, it = (unsigned)s->fit;
	const char *fn = fi < sizeof filters / sizeof filters[0] ? filters[fi]
															 : "another";
	const char *tn = it < sizeof fits / sizeof fits[0] ? fits[it]
													   : "another";
	snprintf(line, sizeof line, "f: filter (%s)   g: fit (%s)   q: quit",
			 fn, tn);
	const FnlColor ink = { 1.0f, 1.0f, 1.0f, 1.0f };
	/* Placed in the content: the overlay's points are the window's, and its
	 * first ones are the titlebar's. */
	int cx, cy, cw, ch;
	fnl_content_rect_pt(app, &cx, &cy, &cw, &ch);
	fnl_overlay_text(app, cx + 12, cy + 12, FNL_TEXT_UI, ink, line);

	/* The area the picture is fitted into, in the window's pixels: what a
	 * capture of the window is measured in, the titlebar's edge where the
	 * frame drew it. */
	int ox, oy, ow, oh;
	fnl_content_origin_px(app, &ox, &oy);
	fnl_content_size_px(app, &ow, &oh);
	snprintf(line, sizeof line, "area %dx%d px at %d,%d", ow, oh, ox, oy);
	fnl_overlay_text(app, cx + 12, cy + 32, FNL_TEXT_UI, ink, line);
}

int main(void)
{
	FnlInitDesc desc;
	memset(&desc, 0, sizeof desc);
	desc.size           = sizeof desc;
	desc.header_version = FNL_VERSION;
	desc.title          = "pixels";
	desc.width_pt       = 960;
	desc.height_pt      = 720;
	desc.pixel_scene    = true;

	FnlApp *app;
	FnlResult rc = fnl_init(&desc, &app);
	if (rc < 0) {
		fprintf(stderr, "fnl_init: %s: %s\n", fnl_result_str(rc),
				fnl_last_error());
		return 1;
	}

	static State s;
	make_palette(s.palette);
	s.at_x = s.at_y = -1;
	fnl_pixels_set_fit(app, FNL_PIXELS_FIT_ASPECT, 4.0f / 3.0f);

	FnlCallbacks cb;
	memset(&cb, 0, sizeof cb);
	cb.size       = sizeof cb;
	cb.ud         = &s;
	cb.on_record  = on_record;
	cb.on_overlay = on_overlay;
	rc = fnl_run(app, &cb);
	if (rc < 0)
		fprintf(stderr, "fnl_run: %s: %s\n", fnl_result_str(rc),
				fnl_last_error());
	fnl_shutdown(app);
	return rc < 0;
}
