/*
 * SPDX-License-Identifier: CC0-1.0
 *
 * Written in 2026 by Janos Sonntag and dedicated to the public domain.
 *
 * A tone on the system's sound service -- PipeWire, WASAPI or Core Audio --
 * filled from the stream's own thread, with no window needed for it: the
 * window here only says what opened, pauses it and sets its volume. Where
 * there is no sound service, the null stream keeps the same time and plays
 * nothing.
 *
 * Shows: fnl_audio_open fnl_audio_info fnl_audio_latency_ns
 *        fnl_audio_set_paused fnl_audio_set_gain fnl_audio_gain
 *        fnl_audio_frames fnl_audio_close fnl_overlay_text fnl_poll_event
 */

#include <fenestal/fenestal.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct {
	uint32_t rate;
	double phase; /* the callback's alone, which never runs twice at once */
} Tone;

/* On the stream's thread, which must not wait: no lock, no allocation, no
 * file. `out` is NULL where nothing is heard -- the null stream, or a
 * service with no output left -- and the time passes all the same, which a
 * game's clock may follow. */
static void fill(void *user, void *out, uint32_t frames, uint32_t skipped)
{
	Tone *t = user;
	const double step = 2.0 * 3.14159265358979323846 * 440.0 / t->rate;
	/* Frames the service played as silence since the last call, which a
	 * tone's phase carries on through. */
	t->phase = fmod(t->phase + step * skipped, 2.0 * 3.14159265358979323846);
	float *s = out;
	for (uint32_t i = 0; i < frames; i++) {
		const float v = (float)(0.2 * sin(t->phase));
		t->phase += step;
		if (s) {
			s[2 * (size_t)i]     = v;
			s[2 * (size_t)i + 1] = v;
		}
	}
	t->phase = fmod(t->phase, 2.0 * 3.14159265358979323846);
}

typedef struct {
	FnlAudio *audio;
	bool paused;
} State;

static void on_overlay(void *ud, FnlApp *app, const FnlFrame *frame)
{
	State *s = ud;
	(void)frame;
	FnlEvent ev;
	while (fnl_poll_event(app, &ev)) {
		if (ev.type != FNL_EVENT_KEY || !ev.key.pressed || ev.key.repeat)
			continue;
		if (ev.key.key == FNL_KEY_ESCAPE || ev.key.key == FNL_KEY_Q) {
			fnl_quit(app);
		} else if (ev.key.key == FNL_KEY_SPACE) {
			s->paused = !s->paused;
			fnl_audio_set_paused(s->audio, s->paused);
		} else if (ev.key.key == FNL_KEY_UP || ev.key.key == FNL_KEY_DOWN) {
			/* A tenth a press, held to 0 and 1, which the stream reaches
			 * over its next period without a click. */
			float g = fnl_audio_gain(s->audio) +
					  (ev.key.key == FNL_KEY_UP ? 0.1f : -0.1f);
			g = g < 0.0f ? 0.0f : g > 1.0f ? 1.0f : g;
			fnl_audio_set_gain(s->audio, g);
		}
	}

	static const char *const names[] = { "auto", "PipeWire", "WASAPI",
										 "Core Audio", "no sound service" };
	FnlAudioInfo info;
	char line[160];
	if (fnl_audio_info(s->audio, &info)) {
		const unsigned nb = (unsigned)info.backend;
		const char *bname = nb < sizeof names / sizeof names[0] ? names[nb]
																: "another";
		snprintf(line, sizeof line,
				 "%s, %u Hz, %u frames a call, %.1f ms behind, %.1f s played",
				 bname, info.rate, info.period,
				 (double)fnl_audio_latency_ns(s->audio) / 1e6,
				 (double)fnl_audio_frames(s->audio) / info.rate);
	} else
		snprintf(line, sizeof line, "no stream");
	const FnlColor ink = { 0.95f, 0.95f, 0.90f, 1.0f };
	fnl_overlay_text(app, 16, 40, FNL_TEXT_UI, ink, line);
	fnl_overlay_text(app, 16, 64, FNL_TEXT_UI, ink,
					 s->paused ? "paused: space plays, q quits"
							   : "space pauses, q quits");
	snprintf(line, sizeof line, "volume %.0f %%: up and down set it",
			 (double)fnl_audio_gain(s->audio) * 100.0);
	fnl_overlay_text(app, 16, 88, FNL_TEXT_UI, ink, line);
	/* The figures move while nothing else does. */
	fnl_invalidate(app);
}

int main(void)
{
	static Tone tone = { 48000, 0.0 };
	FnlAudioDesc ad;
	memset(&ad, 0, sizeof ad);
	ad.size           = sizeof ad;
	ad.header_version = FNL_VERSION;
	ad.sample         = FNL_AUDIO_F32;
	ad.rate           = tone.rate;
	ad.channels       = 2;
	ad.fill           = fill;
	ad.user           = &tone;
	ad.name           = "audio example";

	State s;
	memset(&s, 0, sizeof s);
	FnlResult rc = fnl_audio_open(&ad, &s.audio);
	if (rc < 0) {
		fprintf(stderr, "fnl_audio_open: %s: %s\n", fnl_result_str(rc),
				fnl_last_error());
		return 1;
	}

	FnlInitDesc desc;
	memset(&desc, 0, sizeof desc);
	desc.size           = sizeof desc;
	desc.header_version = FNL_VERSION;
	desc.title          = "audio";
	desc.width_pt       = 520;
	desc.height_pt      = 160;
	desc.renderers      = FNL_RENDERERS_ANY;

	FnlApp *app;
	rc = fnl_init(&desc, &app);
	if (rc < 0) {
		fprintf(stderr, "fnl_init: %s: %s\n", fnl_result_str(rc),
				fnl_last_error());
		fnl_audio_close(s.audio);
		return 1;
	}
	FnlCallbacks cb;
	memset(&cb, 0, sizeof cb);
	cb.size       = sizeof cb;
	cb.ud         = &s;
	cb.on_overlay = on_overlay;
	rc = fnl_run(app, &cb);
	fnl_shutdown(app);
	/* Not from the fill: close waits for the stream's thread. */
	fnl_audio_close(s.audio);
	return rc < 0;
}
