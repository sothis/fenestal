/*
 * SPDX-License-Identifier: CC0-1.0
 *
 * Written in 2026 by Janos Sonntag and dedicated to the public domain.
 *
 * A game's window, which keeps time by itself: every key press is put on
 * the library's clock and said with how long ago it went down when the
 * game read it -- the figure a game ticking at its own rate schedules the
 * key by. Its frame rate is its own option, `--max-fps=<n>`, 0 for none.
 *
 * Shows: fnl_time fnl_set_max_fps fnl_max_fps
 */

#include <fenestal/fenestal.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void on_overlay(void *ud, FnlApp *app, const FnlFrame *frame)
{
	(void)ud;
	(void)frame;
	FnlEvent ev;
	while (fnl_poll_event(app, &ev)) {
		if (ev.type != FNL_EVENT_KEY || !ev.key.pressed || ev.key.repeat)
			continue;
		/* When the key went down, and now, on the same clock: their
		 * difference is the key's age, whatever the frame rate. */
		const double down = ev.time - (double)ev.input_age;
		fprintf(stderr, "%s went down at %.4f s, %.1f ms ago\n",
				fnl_key_name(ev.key.key), down,
				(fnl_time(app) - down) * 1e3);
	}
}

int main(int argc, char **argv)
{
	FnlInitDesc desc;
	memset(&desc, 0, sizeof desc);
	desc.size           = sizeof desc;
	desc.header_version = FNL_VERSION;
	desc.title          = "game keys";
	desc.renderers      = FNL_RENDERERS_ANY;

	FnlApp *app;
	FnlResult rc = fnl_init(&desc, &app);
	if (rc < 0) {
		fprintf(stderr, "%s: %s\n", fnl_result_str(rc), fnl_last_error());
		return 1;
	}

	/* The program's own option over the library's default, 360. */
	for (int i = 1; i < argc; i++)
		if (!strncmp(argv[i], "--max-fps=", 10))
			fnl_set_max_fps(app, (uint32_t)strtoul(argv[i] + 10, NULL, 10));
	fprintf(stderr, "frames capped at %u a second (0: none)\n",
			(unsigned)fnl_max_fps(app));

	FnlCallbacks cb;
	memset(&cb, 0, sizeof cb);
	cb.size       = sizeof cb;
	cb.on_overlay = on_overlay;
	rc = fnl_run(app, &cb);
	fnl_shutdown(app);
	return rc < 0;
}
