/*
 * SPDX-License-Identifier: CC0-1.0
 *
 * Written in 2026 by Janos Sonntag and dedicated to the public domain.
 *
 * Sounds placed around a listener, on a stream with no fill of its own,
 * in stereo or -- named on the command line, `voices 6` or `voices 8` --
 * in quad, 5.1 or 7.1:
 *
 *   - a hum circling the listener on one voice, heard moving round and,
 *     with Doppler on, rising as it comes and falling as it goes; `o` puts
 *     a wall in its way (a low-pass filter), and its sound dulls with
 *     distance through the air;
 *   - a blip at a random place for each press of space, on any free voice
 *     of 64, with only 12 heard at once: hold space and the quietest go
 *     virtual, playing on unheard; each sends some of itself to the
 *     stream's reverb;
 *   - music, streamed: made here a little ahead of where it plays and
 *     queued, on a bus of its own that the blips' bus ducks.
 *
 * `h` hears it through the head model, for headphones, on a stereo stream.
 *
 * Shows: fnl_audio_sound_create fnl_audio_sound_release
 *        fnl_audio_sound_write fnl_audio_sound_queued fnl_audio_sound_end
 *        fnl_audio_voice_defaults fnl_audio_listener_defaults
 *        fnl_audio_bus_defaults fnl_audio_reverb_defaults
 *        fnl_audio_set_listener fnl_audio_set_bus fnl_audio_set_reverb
 *        fnl_audio_play fnl_audio_voice_set fnl_audio_voice_stop
 *        fnl_audio_voice_playing fnl_audio_voice_heard fnl_audio_open
 *        fnl_audio_close fnl_audio_play_at fnl_audio_voice_position
 */

#include <fenestal/fenestal.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RATE 48000
#define TAU 6.28318530717958647692
#define VOICES 64
#define MIXED 12
/* The buses: the master, the effects, the music. */
#define BUS_EFFECTS 1
#define BUS_MUSIC 2
/* The music's voice; the hum's is 0. */
#define MUSIC_VOICE 1
/* The hum's circle: its radius and a turn's seconds. */
#define ORBIT_RADIUS 4.0
#define ORBIT_SECONDS 6.0
/* The music: its queue, and how far ahead of it the example keeps. */
#define MUSIC_QUEUE (RATE / 2)
#define MUSIC_AHEAD (RATE / 4)
/* A note of the music, a sixteenth at 120 beats a minute. */
#define NOTE_FRAMES (RATE / 8)

/* One second of a low hum, its partials whole cycles of the second so the
 * loop has no seam. */
static FnlAudioSound *make_hum(void)
{
	static float samples[RATE];
	for (int i = 0; i < RATE; i++) {
		const double t = (double)i / RATE;
		samples[i] = (float)(0.25 * sin(TAU * 110.0 * t) +
							 0.12 * sin(TAU * 220.0 * t) +
							 0.06 * sin(TAU * 333.0 * t));
	}
	FnlAudioSoundDesc d;
	memset(&d, 0, sizeof d);
	d.size           = sizeof d;
	d.header_version = FNL_VERSION;
	d.sample         = FNL_AUDIO_F32;
	d.rate           = RATE;
	d.channels       = 1;
	d.data           = samples;
	d.frames         = RATE;
	FnlAudioSound *s = NULL;
	return fnl_audio_sound_create(&d, &s) < 0 ? NULL : s;
}

/* A 16-bit blip at 22050 Hz -- a rate of its own, which the voice
 * resamples: a falling chirp that dies away in 150 ms. */
static FnlAudioSound *make_blip(void)
{
	enum { BLIP_RATE = 22050, BLIP_FRAMES = BLIP_RATE * 15 / 100 };
	static int16_t samples[BLIP_FRAMES];
	double phase = 0.0;
	for (int i = 0; i < BLIP_FRAMES; i++) {
		const double t = (double)i / BLIP_FRAMES;
		phase += TAU * (1320.0 - 880.0 * t) / BLIP_RATE;
		samples[i] = (int16_t)(12000.0 * (1.0 - t) * (1.0 - t) * sin(phase));
	}
	FnlAudioSoundDesc d;
	memset(&d, 0, sizeof d);
	d.size           = sizeof d;
	d.header_version = FNL_VERSION;
	d.sample         = FNL_AUDIO_S16;
	d.rate           = BLIP_RATE;
	d.data           = samples; /* channels 0: one */
	d.frames         = BLIP_FRAMES;
	FnlAudioSound *s = NULL;
	return fnl_audio_sound_create(&d, &s) < 0 ? NULL : s;
}

/* The music's queue, stereo floats, which the example fills as it plays. */
static FnlAudioSound *make_music(void)
{
	FnlAudioSoundDesc d;
	memset(&d, 0, sizeof d);
	d.size           = sizeof d;
	d.header_version = FNL_VERSION;
	d.sample         = FNL_AUDIO_F32;
	d.rate           = RATE;
	d.channels       = 2;
	d.frames         = MUSIC_QUEUE;
	d.stream         = true;
	FnlAudioSound *s = NULL;
	return fnl_audio_sound_create(&d, &s) < 0 ? NULL : s;
}

typedef struct {
	FnlAudio *audio;
	FnlAudioSound *hum, *blip, *music;
	uint32_t hum_voice;
	bool doppler, hrtf, wall;
	uint64_t music_frame; /* the music's next frame to make */
} State;

static void set_listener(State *s)
{
	FnlAudioListener l;
	fnl_audio_listener_defaults(&l);
	l.doppler = s->doppler ? 1.0f : 0.0f;
	l.hrtf    = s->hrtf;
	fnl_audio_set_listener(s->audio, &l);
}

/* The hum where the circle has it at `time`, with the velocity it has
 * there, for the Doppler shift: a turn anticlockwise seen from above. */
static void hum_params(const State *s, FnlAudioVoiceParams *p, double time)
{
	const double w = TAU / ORBIT_SECONDS;
	const double a = w * time;
	fnl_audio_voice_defaults(p);
	p->positional     = true;
	p->loop           = true;
	p->priority       = 10; /* never taken for a blip */
	p->bus            = BUS_EFFECTS;
	p->air_absorption = 1.0f;
	p->lowpass        = s->wall ? 500.0f : 0.0f;
	p->lfe            = 0.5f;
	p->position = (FnlVec3){ (float)(ORBIT_RADIUS * cos(a)), 0.0f,
							 (float)(-ORBIT_RADIUS * sin(a)) };
	p->velocity = (FnlVec3){ (float)(-ORBIT_RADIUS * w * sin(a)), 0.0f,
							 (float)(-ORBIT_RADIUS * w * cos(a)) };
}

static void blip(State *s)
{
	FnlAudioVoiceParams p;
	fnl_audio_voice_defaults(&p);
	const double a = TAU * rand() / ((double)RAND_MAX + 1.0);
	const double r = 1.0 + 12.0 * rand() / ((double)RAND_MAX + 1.0);
	p.positional = true;
	p.position   = (FnlVec3){ (float)(r * cos(a)), 0.0f, (float)(r * sin(a)) };
	p.pitch      = 0.75f + 0.5f * (float)rand() / (float)RAND_MAX;
	p.bus        = BUS_EFFECTS;
	p.reverb     = 0.3f;
	/* Any voice playing nothing, else the quietest blip's. */
	(void)fnl_audio_play(s->audio, FNL_AUDIO_VOICE_ANY, s->blip, &p, NULL);
}

/* The music kept MUSIC_AHEAD in front of where it plays: an arpeggio of
 * soft notes, each made whole once it is due. On this thread alone, its
 * one writer. */
static void feed_music(State *s)
{
	static const double NOTES[8] = { 220.00, 261.63, 329.63, 392.00,
									 440.00, 392.00, 329.63, 261.63 };
	static float chunk[NOTE_FRAMES * 2];
	while (fnl_audio_sound_queued(s->music) + NOTE_FRAMES <= MUSIC_AHEAD) {
		const uint64_t note = s->music_frame / NOTE_FRAMES;
		const double f = NOTES[note % 8];
		for (int i = 0; i < NOTE_FRAMES; i++) {
			const double t = (double)i / RATE;
			const double env = exp(-6.0 * t);
			const float v = (float)(0.15 * env * sin(TAU * f * t));
			/* A little to the left on even notes, to the right on odd. */
			chunk[2 * (size_t)i]     = note % 2 ? 0.6f * v : v;
			chunk[2 * (size_t)i + 1] = note % 2 ? v : 0.6f * v;
		}
		if (fnl_audio_sound_write(s->music, chunk, NOTE_FRAMES) <
			NOTE_FRAMES)
			break; /* full: the rest of the note is not kept */
		s->music_frame += NOTE_FRAMES;
	}
}

static void on_overlay(void *ud, FnlApp *app, const FnlFrame *frame)
{
	State *s = ud;
	FnlEvent ev;
	while (fnl_poll_event(app, &ev)) {
		if (ev.type != FNL_EVENT_KEY || !ev.key.pressed)
			continue;
		if (ev.key.key == FNL_KEY_SPACE) {
			blip(s); /* repeats too, to fill the voices */
			continue;
		}
		if (ev.key.repeat)
			continue;
		if (ev.key.key == FNL_KEY_ESCAPE || ev.key.key == FNL_KEY_Q) {
			fnl_quit(app);
		} else if (ev.key.key == FNL_KEY_D) {
			s->doppler = !s->doppler;
			set_listener(s);
		} else if (ev.key.key == FNL_KEY_H) {
			s->hrtf = !s->hrtf;
			set_listener(s);
		} else if (ev.key.key == FNL_KEY_O) {
			s->wall = !s->wall;
		} else if (ev.key.key == FNL_KEY_S) {
			for (uint32_t v = 0; v < VOICES; v++)
				if (v != s->hum_voice && v != MUSIC_VOICE)
					fnl_audio_voice_stop(s->audio, v);
		}
	}
	feed_music(s);

	/* The hum moved to where it is now: the library glides it there over
	 * the stream's next period. */
	FnlAudioVoiceParams p;
	hum_params(s, &p, frame->time);
	fnl_audio_voice_set(s->audio, s->hum_voice, &p);

	int playing = 0, heard = 0;
	for (uint32_t v = 0; v < VOICES; v++) {
		playing += fnl_audio_voice_playing(s->audio, v);
		heard += fnl_audio_voice_heard(s->audio, v);
	}
	char line[200];
	snprintf(line, sizeof line,
			 "%d voices playing, %d heard; Doppler %s, head model %s, "
			 "wall %s",
			 playing, heard, s->doppler ? "on" : "off",
			 s->hrtf ? "on" : "off", s->wall ? "up" : "down");
	const FnlColor ink = { 0.95f, 0.95f, 0.90f, 1.0f };
	fnl_overlay_text(app, 16, 40, FNL_TEXT_UI, ink, line);
	fnl_overlay_text(app, 16, 64, FNL_TEXT_UI, ink,
					 "space: blips, s: stop them, d: Doppler, h: head, "
					 "o: wall, q: quit");
	/* A square lit for the first quarter of each note as it reaches the
	 * ear, not as it is made or mixed: the voice's place in the music,
	 * the device's latency already taken off. */
	double at;
	if (fnl_audio_voice_position(s->audio, MUSIC_VOICE, &at) && at >= 0.0 &&
		fmod(at, NOTE_FRAMES) < NOTE_FRAMES / 4) {
		const FnlColor beat = { 0.95f, 0.75f, 0.30f, 1.0f };
		fnl_overlay_rect(app, 16, 96, 24, 24, beat);
	}
	/* The hum moves while nothing else does. */
	fnl_invalidate(app);
}

/* The buses: the effects and the music into the master, the music ducked
 * while the effects play; and a middling room. */
static void set_mix(State *s)
{
	FnlAudioBusParams b;
	fnl_audio_bus_defaults(&b);
	fnl_audio_set_bus(s->audio, BUS_EFFECTS, &b);
	b.gain    = 0.8f;
	b.duck_by = BUS_EFFECTS;
	fnl_audio_set_bus(s->audio, BUS_MUSIC, &b);
	FnlAudioReverb r;
	fnl_audio_reverb_defaults(&r);
	r.room = 0.7f;
	fnl_audio_set_reverb(s->audio, &r);
}

int main(int argc, char **argv)
{
	State s;
	memset(&s, 0, sizeof s);
	s.doppler = true;

	FnlAudioDesc ad;
	memset(&ad, 0, sizeof ad);
	ad.size           = sizeof ad;
	ad.header_version = FNL_VERSION;
	ad.sample         = FNL_AUDIO_F32;
	ad.rate           = RATE;
	/* 2, 4, 6 or 8 on the command line; any other is refused by the
	 * open. */
	ad.channels = argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 10) : 2u;
	ad.voices         = VOICES; /* and no fill */
	ad.mixed          = MIXED;
	ad.buses          = 3;
	/* The hum's voice and the music's: a blip on FNL_AUDIO_VOICE_ANY takes
	 * neither, however many are asked for. */
	ad.reserved       = 2;
	ad.name           = "voices example";
	FnlResult rc = fnl_audio_open(&ad, &s.audio);
	if (rc < 0) {
		fprintf(stderr, "fnl_audio_open: %s: %s\n", fnl_result_str(rc),
				fnl_last_error());
		return 1;
	}
	s.hum   = make_hum();
	s.blip  = make_blip();
	s.music = make_music();
	if (!s.hum || !s.blip || !s.music) {
		fprintf(stderr, "fnl_audio_sound_create: %s\n", fnl_last_error());
		fnl_audio_sound_release(s.hum);
		fnl_audio_sound_release(s.blip);
		fnl_audio_sound_release(s.music);
		fnl_audio_close(s.audio);
		return 1;
	}
	set_listener(&s);
	set_mix(&s);
	/* The hum and the music start on one frame of the stream, a tenth of
	 * a second on: both calls land before it, in whichever periods. */
	const uint64_t start = fnl_audio_frames(s.audio) + RATE / 10;
	FnlAudioVoiceParams p;
	hum_params(&s, &p, 0.0);
	fnl_audio_play_at(s.audio, 0, s.hum, &p, start, &s.hum_voice);
	/* The voices hold what they play: the program's own reference can go
	 * now, and the sound is freed once nothing plays it. */
	fnl_audio_sound_release(s.hum);
	feed_music(&s);
	fnl_audio_voice_defaults(&p);
	p.bus      = BUS_MUSIC;
	p.priority = 20;
	fnl_audio_play_at(s.audio, MUSIC_VOICE, s.music, &p, start, NULL);

	FnlInitDesc desc;
	memset(&desc, 0, sizeof desc);
	desc.size           = sizeof desc;
	desc.header_version = FNL_VERSION;
	desc.title          = "voices";
	desc.width_pt       = 640;
	desc.height_pt      = 160;
	desc.renderers      = FNL_RENDERERS_ANY;

	FnlApp *app;
	rc = fnl_init(&desc, &app);
	if (rc < 0) {
		fprintf(stderr, "fnl_init: %s: %s\n", fnl_result_str(rc),
				fnl_last_error());
	} else {
		FnlCallbacks cb;
		memset(&cb, 0, sizeof cb);
		cb.size       = sizeof cb;
		cb.ud         = &s;
		cb.on_overlay = on_overlay;
		rc = fnl_run(app, &cb);
		fnl_shutdown(app);
	}
	/* No more music: its voice ends once the queue has played. */
	fnl_audio_sound_end(s.music);
	fnl_audio_close(s.audio);
	fnl_audio_sound_release(s.music);
	fnl_audio_sound_release(s.blip);
	return rc < 0;
}
