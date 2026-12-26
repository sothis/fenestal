/*
 * SPDX-License-Identifier: CC0-1.0
 *
 * Written in 2026 by Janos Sonntag and dedicated to the public domain.
 *
 * The display mode and the output: on KMS the window is a whole monitor in
 * one of its modes, and these choose both. Under a window server the mode
 * list is empty and Up and Down do nothing -- the server sizes the window
 * there -- and the outputs are its monitors.
 *
 * Up and Down step through the modes of the monitor the window is on; Tab
 * moves the window to the next monitor. A cycles what a mode of another
 * shape than the panel's does -- squeezed, left out, stretched -- and O
 * what a TV timing an HDMI monitor overscans does, and R whether only the
 * panel's own refresh is offered. The list is printed when it changes,
 * which is what FNL_EVENT_OUTPUT, FNL_EVENT_OUTPUT_LIST and
 * FNL_EVENT_RESIZE say, and after A, O and R: what one of those makes of the
 * list is no event where the mode shown stays in it.
 *
 * Shows: fnl_mode_count fnl_mode_get fnl_mode_current fnl_request_mode
 *        fnl_output_count fnl_output_name_at fnl_request_output
 *        fnl_set_aspect fnl_aspect fnl_set_overscan fnl_overscan
 *        fnl_set_rates fnl_rates fnl_pixel_aspect fnl_set_scene_motion
 *        fnl_invalidate_in
 */

#include <fenestal/fenestal.h>

#include <stdio.h>
#include <string.h>

/* How long the list is given after A, O or R before it is printed: the
 * main thread's next turn takes the choice, which is milliseconds off. */
#define TAKEN_S 0.1

typedef struct {
	double due; /* when to print it for one of the three, or 0 */
} State;

/* The mode one step along the list from the one in force: the list is
 * largest first, so Down is smaller. */
static void step_mode(FnlApp *app, int by)
{
	FnlMode now, m;
	if (!fnl_mode_current(app, &now))
		return;
	const int n = fnl_mode_count(app);
	for (int i = 0; i < n; i++) {
		if (!fnl_mode_get(app, i, &m) || m.w_px != now.w_px ||
			m.h_px != now.h_px || m.refresh_mhz != now.refresh_mhz)
			continue;
		if (i + by >= 0 && i + by < n && fnl_mode_get(app, i + by, &m))
			fnl_request_mode(app, &m);
		return;
	}
}

/* The output after the one the window is on, round to the first. The
 * window's output is the list's own name for it, but on Wayland, where it is
 * the connector and then the model in brackets. The whole name first, over
 * all of the list: on macOS the second monitor of a model is the first's
 * name and " (2)", which the shorter match alone would take for the first. */
static void next_output(FnlApp *app)
{
	const int n = fnl_output_count(app);
	/* Copied: the name is valid only until the next call on this thread. */
	char on[160];
	snprintf(on, sizeof on, "%s", fnl_output_name(app));
	int at = -1;
	for (int i = 0; i < n && at < 0; i++)
		if (on[0] && strcmp(on, fnl_output_name_at(app, i)) == 0)
			at = i;
	for (int i = 0; i < n && at < 0; i++) {
		const char *name = fnl_output_name_at(app, i);
		const size_t len = strlen(name);
		if (len > 0 && strncmp(on, name, len) == 0 && on[len] == ' ')
			at = i;
	}
	if (at >= 0)
		fnl_request_output(app, fnl_output_name_at(app, (at + 1) % n));
}

static void print_list(FnlApp *app)
{
	static const char *const ASPECT[]   = { "squeeze", "native", "stretch" };
	static const char *const OVERSCAN[] = { "pc timing", "drop", "keep" };
	FnlMode now = { 0, 0, 0 }, m;
	fnl_mode_current(app, &now);
	/* A pixel shown wider than tall, under FNL_ASPECT_STRETCH: a scene that
	 * wants circles round divides its horizontal extent by this. */
	printf("aspect %s, overscan %s, rates %s, pixels %.3f wide\n",
		   ASPECT[fnl_aspect(app) % 3], OVERSCAN[fnl_overscan(app) % 3],
		   fnl_rates(app) == FNL_RATES_NATIVE ? "native" : "all",
		   (double)fnl_pixel_aspect(app));
	printf("on %s, %d outputs:", fnl_output_name(app),
		   fnl_output_count(app));
	for (int i = 0; i < fnl_output_count(app); i++)
		printf(" %s", fnl_output_name_at(app, i));
	printf("\n");
	for (int i = 0; fnl_mode_get(app, i, &m); i++)
		printf("  %c %dx%d @ %u.%03u Hz\n",
			   m.w_px == now.w_px && m.h_px == now.h_px &&
					   m.refresh_mhz == now.refresh_mhz ? '*' : ' ',
			   m.w_px, m.h_px, m.refresh_mhz / 1000, m.refresh_mhz % 1000);
}

static void on_overlay(void *ud, FnlApp *app, const FnlFrame *frame)
{
	State *s   = ud;
	bool print = false;
	FnlEvent ev;
	while (fnl_poll_event(app, &ev)) {
		if (ev.type == FNL_EVENT_OUTPUT || ev.type == FNL_EVENT_RESIZE ||
			ev.type == FNL_EVENT_OUTPUT_LIST)
			print = true;
		if (ev.type != FNL_EVENT_KEY || !ev.key.pressed || ev.key.repeat)
			continue;
		const FnlKey k = ev.key.key;
		if (k == FNL_KEY_UP)
			step_mode(app, -1);
		else if (k == FNL_KEY_DOWN)
			step_mode(app, 1);
		else if (k == FNL_KEY_TAB)
			next_output(app);
		else if (k == FNL_KEY_A)
			fnl_set_aspect(app, (FnlAspect)((fnl_aspect(app) + 1) % 3));
		else if (k == FNL_KEY_O)
			fnl_set_overscan(app,
							 (FnlOverscan)((fnl_overscan(app) + 1) % 3));
		else if (k == FNL_KEY_R)
			fnl_set_rates(app, fnl_rates(app) == FNL_RATES_ALL
								   ? FNL_RATES_NATIVE
								   : FNL_RATES_ALL);
		if (k == FNL_KEY_A || k == FNL_KEY_O || k == FNL_KEY_R)
			s->due = frame->time + TAKEN_S;
	}
	if (s->due > 0.0 && frame->time >= s->due) {
		s->due = 0.0;
		print  = true;
	}
	/* The window draws nothing while nothing changes, so the frame that
	 * prints it is asked for. */
	if (s->due > 0.0)
		fnl_invalidate_in(app, (int)(TAKEN_S * 1e3));
	if (print)
		print_list(app);
}

int main(void)
{
	FnlInitDesc desc;
	memset(&desc, 0, sizeof desc);
	desc.size = sizeof desc;
	desc.header_version = FNL_VERSION;
	desc.title = "display modes";
	/* No scene of its own, so any renderer the build has will do. */
	desc.renderers = FNL_RENDERERS_ANY;

	FnlApp *app;
	if (fnl_init(&desc, &app) < 0)
		return 1;
	/* A still picture: the scene's clock, which runs from the first frame, is
	 * stopped, or the window would draw every frame and never rest. */
	fnl_set_scene_motion(app, false);
	State s = { 0.0 };
	FnlCallbacks cb;
	memset(&cb, 0, sizeof cb);
	cb.size = sizeof cb;
	cb.ud = &s;
	cb.on_overlay = on_overlay;
	const FnlResult rc = fnl_run(app, &cb);
	fnl_shutdown(app);
	return rc < 0;
}
