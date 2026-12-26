/*
 * SPDX-License-Identifier: CC0-1.0
 *
 * Written in 2026 by Janos Sonntag and dedicated to the public domain.
 *
 * The program's icon: one picture at several sizes, which the window server
 * shows and the library's titlebar draws before the title. I takes it away
 * and puts it back.
 *
 * Shows: fnl_set_icon fnl_poll_event fnl_overlay_text fnl_window_size_pt
 */

#include <fenestal/fenestal.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A disc with a ring cut into it, drawn for n pixels a side, its edges
 * covered by distance rather than stepped. Each size is drawn for itself
 * rather than scaled from one: the library takes the picture nearest each
 * place's size, and one drawn for it is pixel for pixel there. RGBA, the
 * alpha straight. */
static unsigned char *draw_icon(int n)
{
	unsigned char *px = calloc((size_t)n * (size_t)n, 4);
	if (!px)
		return NULL;
	const float c = n * 0.5f, r = n * 0.5f - 0.5f, ring = n * 0.28f;
	for (int y = 0; y < n; y++)
		for (int x = 0; x < n; x++) {
			const float dx = x + 0.5f - c, dy = y + 0.5f - c;
			const float d  = sqrtf(dx * dx + dy * dy);
			const float disc = fminf(fmaxf(r - d + 0.5f, 0.0f), 1.0f);
			const float cut  = fminf(fmaxf(n / 16.0f + 0.5f -
											   fabsf(d - ring),
										   0.0f),
									 1.0f);
			unsigned char *p = px + ((size_t)y * (size_t)n + (size_t)x) * 4u;
			p[0] = (unsigned char)(40 + cut * 200);
			p[1] = (unsigned char)(90 + cut * 120);
			p[2] = (unsigned char)(200 - cut * 150);
			p[3] = (unsigned char)(disc * 255.0f + 0.5f);
		}
	return px;
}

typedef struct {
	FnlIconImage set[4];
	int count;
	bool shown;
} State;

static void on_overlay(void *ud, FnlApp *app, const FnlFrame *frame)
{
	(void)frame;
	State *s = ud;
	FnlEvent ev;
	while (fnl_poll_event(app, &ev))
		if (ev.type == FNL_EVENT_KEY && ev.key.pressed && !ev.key.repeat &&
			ev.key.key == FNL_KEY_I) {
			s->shown = !s->shown;
			/* The set was copied when it was first given; it is kept here
			 * only to give it again. NULL takes the icon away. */
			fnl_set_icon(app, s->shown ? s->set : NULL, s->count);
		}
	int w_pt, h_pt;
	fnl_window_size_pt(app, &w_pt, &h_pt);
	const FnlColor ink = { 0.95f, 0.95f, 0.90f, 1.00f };
	fnl_overlay_text(app, 24, h_pt / 2, FNL_TEXT_LARGE, ink,
					 s->shown ? "I: take the icon away"
							  : "I: give the icon back");
}

int main(void)
{
	FnlInitDesc desc;
	memset(&desc, 0, sizeof desc);
	desc.size           = sizeof desc;
	desc.header_version = FNL_VERSION;
	desc.title          = "icon";
	desc.renderers      = FNL_RENDERERS_ANY;
	FnlApp *app;
	FnlResult rc = fnl_init(&desc, &app);
	if (rc < 0) {
		fprintf(stderr, "fnl_init: %s: %s\n", fnl_result_str(rc),
				fnl_last_error());
		return 1;
	}
	/* A still picture: the scene's clock, which runs from the first frame, is
	 * stopped, or the window would draw every frame and never rest. */
	fnl_set_scene_motion(app, false);

	/* The sizes a titlebar, a taskbar and a switcher want at 100% and
	 * 200%. Set after fnl_init(), from any thread; the copy is the
	 * library's. */
	static const int SIZES[] = { 16, 32, 48, 64 };
	State s = { .shown = true };
	for (int i = 0; i < 4; i++) {
		unsigned char *px = draw_icon(SIZES[i]);
		if (px)
			s.set[s.count++] = (FnlIconImage){ px, SIZES[i], SIZES[i] };
	}
	if (!fnl_set_icon(app, s.set, s.count))
		fprintf(stderr, "fnl_set_icon: refused\n");

	FnlCallbacks cb;
	memset(&cb, 0, sizeof cb);
	cb.size       = sizeof cb;
	cb.ud         = &s;
	cb.on_overlay = on_overlay;
	rc = fnl_run(app, &cb);
	fnl_shutdown(app);
	for (int i = 0; i < s.count; i++)
		free((void *)s.set[i].rgba);
	return rc < 0;
}
