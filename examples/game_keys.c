/*
 * SPDX-License-Identifier: CC0-1.0
 *
 * Written in 2026 by Janos Sonntag and dedicated to the public domain.
 *
 * A game's window, whose keys are the game's: the library's own actions
 * move under Ctrl -- Ctrl+Q closes, Ctrl+F is fullscreen, Ctrl+M the
 * metrics panel -- and Escape, Tab and the F-keys reach the game alone.
 * The game drops the three chords' events itself, since the library posts
 * the key of every action it runs. It keeps time by itself as well: every
 * key press is put on the library's clock and said with how long ago it
 * went down when the game read it, the figure a game ticking at its own
 * rate schedules the key by. Its frame rate is its own option,
 * `--max-fps=<n>`, 0 for none, and `--no-metrics` unbinds the panel.
 *
 * Shows: fnl_time fnl_set_max_fps fnl_max_fps fnl_set_binding fnl_binding
 */

#include <fenestal/fenestal.h>

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Every action the library has, bound by the descriptor: three under
 * Ctrl, and three to nothing, so their keys are only keys. */
static const FnlBinding KEYS[] = {
	{ FNL_ACTION_CLOSE, FNL_KEY_Q, FNL_MOD_CTRL },
	{ FNL_ACTION_FULLSCREEN, FNL_KEY_F, FNL_MOD_CTRL },
	{ FNL_ACTION_METRICS, FNL_KEY_M, FNL_MOD_CTRL },
	{ FNL_ACTION_SCENE_CLOCK, FNL_KEY_UNKNOWN, 0 },
	{ FNL_ACTION_RELEASE_POINTER, FNL_KEY_UNKNOWN, 0 },
	{ FNL_ACTION_FOCUS, FNL_KEY_UNKNOWN, 0 },
};

/* Keys whose press was a chord of the library's, so their release is the
 * library's too, even when Ctrl went up first. FnlKey values are small. */
static bool chord_down[256];

/* The modifiers held as of the event being read, followed through the
 * queue in its order: fnl_key_down() answers for now, and by the time the
 * queue is drained a quick Ctrl+Q has let go of Ctrl. Left and right, one
 * bit apiece, so letting go of one keeps the other's. */
static uint32_t held;

static uint32_t mod_bits(FnlKey k)
{
	switch (k) {
	case FNL_KEY_LSHIFT: return 1u << 0;
	case FNL_KEY_RSHIFT: return 1u << 1;
	case FNL_KEY_LCTRL: return 1u << 2;
	case FNL_KEY_RCTRL: return 1u << 3;
	case FNL_KEY_LALT: return 1u << 4;
	case FNL_KEY_RALT: return 1u << 5;
	case FNL_KEY_LSUPER: return 1u << 6;
	case FNL_KEY_RSUPER: return 1u << 7;
	default: return 0;
	}
}

/* `held` as FNL_MOD_* bits, left or right alike. */
static uint32_t mods_held(void)
{
	return ((held & 0x03u) ? FNL_MOD_SHIFT : 0) |
		   ((held & 0x0cu) ? FNL_MOD_CTRL : 0) |
		   ((held & 0x30u) ? FNL_MOD_ALT : 0) |
		   ((held & 0xc0u) ? FNL_MOD_SUPER : 0);
}

/* Whether a press ran one of the library's chords: the bindings read back
 * from the library, so one changed at run time is followed. */
static bool is_chord(const FnlApp *app, FnlKey key)
{
	for (int act = 0; act < FNL_ACTION_COUNT; act++) {
		uint32_t mods;
		if (fnl_binding(app, (FnlAction)act, &mods) == key && mods &&
			mods == mods_held())
			return true;
	}
	return false;
}

static void on_overlay(void *ud, FnlApp *app, const FnlFrame *frame)
{
	(void)ud;
	(void)frame;
	FnlEvent ev;
	while (fnl_poll_event(app, &ev)) {
		/* Their releases go to whoever has the focus, or were among the
		 * events a full queue dropped. */
		if (ev.type == FNL_EVENT_LOST ||
			(ev.type == FNL_EVENT_FOCUS && !ev.focus.focused))
			held = 0;
		if (ev.type != FNL_EVENT_KEY || ev.key.repeat)
			continue;
		const uint32_t bit = mod_bits(ev.key.key);
		held = ev.key.pressed ? held | bit : held & ~bit;
		const unsigned k = (unsigned)ev.key.key;
		if (k < sizeof chord_down && ev.key.pressed)
			chord_down[k] = is_chord(app, ev.key.key);
		if (k < sizeof chord_down && chord_down[k]) {
			if (!ev.key.pressed)
				chord_down[k] = false;
			continue;
		}
		if (!ev.key.pressed)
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
	desc.bindings       = KEYS;
	desc.binding_count  = sizeof KEYS / sizeof KEYS[0];

	FnlApp *app;
	FnlResult rc = fnl_init(&desc, &app);
	if (rc < 0) {
		fprintf(stderr, "%s: %s\n", fnl_result_str(rc), fnl_last_error());
		return 1;
	}

	/* The program's own options over the library's defaults. */
	for (int i = 1; i < argc; i++) {
		if (!strncmp(argv[i], "--max-fps=", 10))
			fnl_set_max_fps(app, (uint32_t)strtoul(argv[i] + 10, NULL, 10));
		else if (!strcmp(argv[i], "--no-metrics") &&
				 !fnl_set_binding(app, FNL_ACTION_METRICS, FNL_KEY_UNKNOWN,
								  0))
			fprintf(stderr, "the panel kept its key\n");
	}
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
