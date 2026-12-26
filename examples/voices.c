/*
 * SPDX-License-Identifier: CC0-1.0
 *
 * Written in 2026 by Janos Sonntag and dedicated to the public domain.
 *
 * Sounds placed around a listener, on a stream with no fill of its own,
 * in stereo or -- named on the command line, `voices 6` or `voices 8` --
 * in quad, 5.1 or 7.1, on the system's default output or on the device a
 * second word names, from the list the example prints as it starts:
 *
 *   - a hum circling the listener on one voice, heard moving round and,
 *     with Doppler on, rising as it comes and falling as it goes; it is a
 *     horn, loudest where it points, which is where it goes; `o` puts a
 *     wall in its way, which dulls what reaches the ear straight and not
 *     what the room gives back; `p` glides its pitch up a fifth and down
 *     again, and `j` jumps it half a second on;
 *   - a blip thrown away from the listener for each press of space, on any
 *     free voice of 64 but no more than 24 at once, with only 12 heard:
 *     hold space and the quietest go virtual, playing on unheard; every
 *     blip in flight is moved each frame in one call, by the handle its
 *     play gave, which a voice taken for another blip no longer answers to;
 *     `r` sends the blips to a hall in place of the small room;
 *   - music, streamed: made here a little ahead of where it plays and
 *     queued, faded in as it starts, on a bus of its own that the blips'
 *     bus ducks.
 *
 * `h` hears it through the head model, for headphones, on a stereo stream;
 * `s` fades the blips out.
 *
 * Shows: fnl_audio_sound_create fnl_audio_sound_release
 *        fnl_audio_sound_write fnl_audio_sound_queued fnl_audio_sound_end
 *        fnl_audio_voice_defaults fnl_audio_listener_defaults
 *        fnl_audio_bus_defaults fnl_audio_reverb_defaults
 *        fnl_audio_set_listener fnl_audio_set_bus fnl_audio_set_reverb
 *        fnl_audio_set_room fnl_audio_play fnl_audio_voice_set
 *        fnl_audio_voices_set fnl_audio_voice_seek fnl_audio_voice_stop
 *        fnl_audio_voice_fade_out fnl_audio_voice_playing
 *        fnl_audio_voice_heard fnl_audio_voices_playing fnl_audio_open
 *        fnl_audio_close fnl_audio_play_at fnl_audio_voice_position
 *        fnl_audio_devices fnl_audio_device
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
/* The blips that play at once: a press past it takes the quietest's
 * voice. */
#define BLIPS_AT_ONCE 24
/* The buses: the master, the effects, the music. */
#define BUS_EFFECTS 1
#define BUS_MUSIC 2
/* The rooms: a small one and a hall. */
#define ROOM_SMALL 0
#define ROOM_HALL 1
/* The music's voice; the hum's is 0. */
#define HUM_VOICE 0
#define MUSIC_VOICE 1
/* The hum's circle: its radius and a turn's seconds. */
#define ORBIT_RADIUS 4.0
#define ORBIT_SECONDS 6.0
/* A blip's speed away from the listener, metres a second. */
#define BLIP_SPEED 20.0
/* The music: its queue, and how far ahead of it the example keeps. */
#define MUSIC_QUEUE (RATE / 2)
#define MUSIC_AHEAD (RATE / 4)
/* A note of the music, a sixteenth at 120 beats a minute. */
#define NOTE_FRAMES (RATE / 8)
/* The devices the example lists. */
#define DEVICES_SHOWN 16

/* A sound made, or why not, said at once: fnl_last_error()'s text is good
 * until the next Fenestal call on the thread. */
static FnlAudioSound *create(const FnlAudioSoundDesc *d, const char *name)
{
	FnlAudioSound *s = NULL;
	const FnlResult rc = fnl_audio_sound_create(d, &s);
	if (rc < 0) {
		fprintf(stderr, "the %s: %s: %s\n", name, fnl_result_str(rc),
				fnl_last_error());
		return NULL;
	}
	return s;
}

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
	return create(&d, "hum");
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
	d.max_voices     = BLIPS_AT_ONCE;
	return create(&d, "blip");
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
	return create(&d, "music");
}

/* A blip in flight: the handle its play gave, 0 for none, and where it
 * set off from, which way and when. */
typedef struct {
	uint32_t voice;
	FnlVec3 heading;
	float pitch;
	uint32_t room;
	double born;
} Blip;

typedef struct {
	FnlAudio *audio;
	FnlAudioSound *hum, *blip, *music;
	bool doppler, hrtf, wall, high, hall;
	uint64_t music_frame; /* the music's next frame to make */
	Blip blips[VOICES];   /* by voice */
} State;

static void set_listener(State *s)
{
	FnlAudioListener l;
	l.size = sizeof l;
	fnl_audio_listener_defaults(&l);
	l.doppler = s->doppler ? 1.0f : 0.0f;
	l.hrtf    = s->hrtf;
	fnl_audio_set_listener(s->audio, &l);
}

/* The hum where the circle has it at `time`, with the velocity it has
 * there, for the Doppler shift: a turn anticlockwise seen from above,
 * the horn pointing the way it goes. */
static void hum_params(const State *s, FnlAudioVoiceParams *p, double time)
{
	const double w = TAU / ORBIT_SECONDS;
	const double a = w * time;
	p->size = sizeof *p;
	fnl_audio_voice_defaults(p);
	p->positional     = true;
	p->loop           = true;
	p->priority       = 10; /* never taken for a blip */
	p->bus            = BUS_EFFECTS;
	p->air_absorption = 1.0f;
	p->reverb         = 0.2f;
	p->lfe            = 0.5f;
	p->position = (FnlVec3){ (float)(ORBIT_RADIUS * cos(a)), 0.0f,
							 (float)(-ORBIT_RADIUS * sin(a)) };
	p->velocity = (FnlVec3){ (float)(-ORBIT_RADIUS * w * sin(a)), 0.0f,
							 (float)(-ORBIT_RADIUS * w * cos(a)) };
	p->direction       = (FnlVec3){ (float)-sin(a), 0.0f, (float)-cos(a) };
	p->cone_inner      = 90.0f;
	p->cone_outer      = 240.0f;
	p->cone_outer_gain = 0.4f;
	/* The wall: what comes straight through it is quieter and duller;
	 * what the room gives back is not. */
	p->direct_gain    = s->wall ? 0.4f : 1.0f;
	p->direct_lowpass = s->wall ? 500.0f : 0.0f;
	/* A fifth up, or back, over three quarters of a second rather than
	 * the next period: the glide is the voice's, however often it is
	 * set. */
	p->pitch = s->high ? 1.5f : 1.0f;
	p->glide = 0.75f;
}

/* A blip's params at `time`: as far along its heading as its speed has
 * taken it. */
static void blip_params(const Blip *b, FnlAudioVoiceParams *p, double time)
{
	const float d = (float)(BLIP_SPEED * (time - b->born));
	p->size = sizeof *p;
	fnl_audio_voice_defaults(p);
	p->positional = true;
	p->position   = (FnlVec3){ b->heading.x * (1.0f + d), 0.0f,
							   b->heading.z * (1.0f + d) };
	p->velocity   = (FnlVec3){ b->heading.x * (float)BLIP_SPEED, 0.0f,
							   b->heading.z * (float)BLIP_SPEED };
	p->pitch      = b->pitch;
	p->bus        = BUS_EFFECTS;
	p->reverb     = 0.3f;
	p->room       = b->room;
}

static void blip(State *s, double time)
{
	const double a = TAU * rand() / ((double)RAND_MAX + 1.0);
	Blip b;
	b.voice   = 0;
	b.heading = (FnlVec3){ (float)cos(a), 0.0f, (float)sin(a) };
	b.pitch   = 0.75f + 0.5f * (float)rand() / (float)RAND_MAX;
	b.room    = s->hall ? ROOM_HALL : ROOM_SMALL;
	b.born    = time;
	FnlAudioVoiceParams p;
	blip_params(&b, &p, time);
	/* Any voice playing nothing, else the quietest blip's: the handle
	 * names this play, and the voice's index is where it is kept. */
	if (fnl_audio_play(s->audio, FNL_AUDIO_VOICE_ANY, s->blip, &p, &b.voice))
		s->blips[FNL_AUDIO_VOICE_INDEX(b.voice)] = b;
}

/* Every blip in flight moved, in one call: a handle whose voice has been
 * given to another play since is passed over. */
static void move_blips(State *s, double time)
{
	static uint32_t voices[VOICES];
	static FnlAudioVoiceParams params[VOICES];
	uint32_t n = 0;
	for (uint32_t v = 0; v < VOICES; v++)
		if (s->blips[v].voice) {
			voices[n] = s->blips[v].voice;
			blip_params(&s->blips[v], &params[n], time);
			n++;
		}
	(void)fnl_audio_voices_set(s->audio, n, voices, params);
}

/* The music kept MUSIC_AHEAD in front of where it plays: an arpeggio of
 * soft notes, each made whole once it is due. On this thread alone, its
 * one writer -- and from the overlay, which a minimised or covered window
 * is not asked for, so the music falls silent with it once the queue has
 * played and goes on after. One that is to play on is fed from a thread of
 * the program's own, as a decoder's is. */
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

static int bits(uint64_t w)
{
	int n = 0;
	for (; w; w &= w - 1)
		n++;
	return n;
}

static void on_overlay(void *ud, FnlApp *app, const FnlFrame *frame)
{
	State *s = ud;
	FnlEvent ev;
	while (fnl_poll_event(app, &ev)) {
		if (ev.type != FNL_EVENT_KEY || !ev.key.pressed)
			continue;
		if (ev.key.key == FNL_KEY_SPACE) {
			blip(s, frame->time); /* repeats too, to fill the voices */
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
		} else if (ev.key.key == FNL_KEY_P) {
			s->high = !s->high;
		} else if (ev.key.key == FNL_KEY_R) {
			s->hall = !s->hall;
		} else if (ev.key.key == FNL_KEY_J) {
			/* Not before it starts, a tenth of a second in. */
			double at;
			if (fnl_audio_voice_playing(s->audio, HUM_VOICE) &&
				fnl_audio_voice_position(s->audio, HUM_VOICE, &at) && at >= 0.0)
				fnl_audio_voice_seek(s->audio, HUM_VOICE, at + 0.5 * RATE);
		} else if (ev.key.key == FNL_KEY_S) {
			/* By handle: a voice already given to a later blip keeps it. */
			for (uint32_t v = 0; v < VOICES; v++)
				if (s->blips[v].voice)
					fnl_audio_voice_fade_out(s->audio, s->blips[v].voice,
											 0.4f);
		} else if (ev.key.key == FNL_KEY_X) {
			/* By number: whatever the voice plays now. */
			for (uint32_t v = MUSIC_VOICE + 1; v < VOICES; v++)
				fnl_audio_voice_stop(s->audio, v);
		}
	}
	feed_music(s);

	/* The hum moved to where it is now: the library glides it there over
	 * the stream's next period. */
	FnlAudioVoiceParams p;
	hum_params(s, &p, frame->time);
	fnl_audio_voice_set(s->audio, HUM_VOICE, &p);
	move_blips(s, frame->time);

	/* The voices as bits, one word for 64: a blip whose voice plays no
	 * more is forgotten. */
	uint64_t playing = 0, heard = 0;
	(void)fnl_audio_voices_playing(s->audio, &playing, &heard, 1);
	for (uint32_t v = 0; v < VOICES; v++)
		if (!((playing >> v) & 1u))
			s->blips[v].voice = 0;
	FnlAudioDevice dev;
	memset(&dev, 0, sizeof dev);
	dev.size = sizeof dev;
	const uint32_t moves = fnl_audio_device(s->audio, &dev);
	char line[200], where[320];
	snprintf(line, sizeof line,
			 "%d voices playing, %d heard; Doppler %s, head model %s, "
			 "wall %s, blips in the %s",
			 bits(playing), bits(heard), s->doppler ? "on" : "off",
			 s->hrtf ? "on" : "off", s->wall ? "up" : "down",
			 s->hall ? "hall" : "small room");
	/* The hum's own voice by number, as a voice kept for one sound is. */
	snprintf(where, sizeof where, "hum %s; on %s%s, moved %u times",
			 fnl_audio_voice_heard(s->audio, HUM_VOICE) ? "heard" : "unheard",
			 dev.name[0] ? dev.name : "no device the system names",
			 dev.is_default ? " (the default)" : "", moves);
	const FnlColor ink = { 0.95f, 0.95f, 0.90f, 1.0f };
	fnl_overlay_text(app, 16, 40, FNL_TEXT_UI, ink, line);
	fnl_overlay_text(app, 16, 64, FNL_TEXT_UI, ink, where);
	fnl_overlay_text(app, 16, 88, FNL_TEXT_UI, ink,
					 "space: blips, s: fade them, x: stop them, d: Doppler, "
					 "h: head, o: wall, p: pitch, j: jump, r: room, q: quit");
	/* A square lit for the first quarter of each note as it reaches the
	 * ear, not as it is made or mixed: the voice's place in the music,
	 * the device's latency already taken off. */
	double at;
	if (fnl_audio_voice_position(s->audio, MUSIC_VOICE, &at) && at >= 0.0 &&
		fmod(at, NOTE_FRAMES) < NOTE_FRAMES / 4) {
		const FnlColor beat = { 0.95f, 0.75f, 0.30f, 1.0f };
		fnl_overlay_rect(app, 16, 112, 24, 24, beat);
	}
	/* The hum moves while nothing else does. */
	fnl_invalidate(app);
}

/* The buses: the effects and the music into the master, the music ducked
 * while the effects play; a middling room, and a hall. */
static void set_mix(State *s)
{
	FnlAudioBusParams b;
	b.size = sizeof b;
	fnl_audio_bus_defaults(&b);
	fnl_audio_set_bus(s->audio, BUS_EFFECTS, &b);
	b.gain    = 0.8f;
	b.duck_by = BUS_EFFECTS;
	fnl_audio_set_bus(s->audio, BUS_MUSIC, &b);
	FnlAudioReverb r;
	r.size = sizeof r;
	fnl_audio_reverb_defaults(&r);
	r.room = 0.7f;
	fnl_audio_set_reverb(s->audio, &r); /* ROOM_SMALL */
	r.room    = 0.95f;
	r.damping = 0.2f;
	fnl_audio_set_room(s->audio, ROOM_HALL, &r);
}

/* The system's outputs, the default first and marked. */
static void list_devices(void)
{
	static FnlAudioDevice dev[DEVICES_SHOWN];
	dev[0].size = sizeof dev[0];
	const uint32_t n = fnl_audio_devices(FNL_AUDIO_AUTO, dev, DEVICES_SHOWN);
	for (uint32_t i = 0; i < n && i < DEVICES_SHOWN; i++)
		printf("%c %s\n  %s\n", dev[i].is_default ? '*' : ' ', dev[i].name,
			   dev[i].id);
	if (n > DEVICES_SHOWN)
		printf("  and %u more\n", n - DEVICES_SHOWN);
}

int main(int argc, char **argv)
{
	State s;
	memset(&s, 0, sizeof s);
	s.doppler = true;
	list_devices();

	FnlAudioDesc ad;
	memset(&ad, 0, sizeof ad);
	ad.size           = sizeof ad;
	ad.header_version = FNL_VERSION;
	ad.sample         = FNL_AUDIO_F32;
	ad.rate           = RATE;
	/* 1, 2, 4, 6 or 8 on the command line, 0 being 2; any other is refused
	 * by the open. */
	ad.channels = argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 10) : 2u;
	/* A device by its id, as listed; the default where it is not there. */
	ad.device         = argc > 2 ? argv[2] : NULL;
	ad.voices         = VOICES; /* and no fill */
	ad.mixed          = MIXED;
	ad.buses          = 3;
	ad.rooms          = 2;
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
	fnl_audio_play_at(s.audio, HUM_VOICE, s.hum, &p, start, NULL);
	/* The voices hold what they play: the program's own reference can go
	 * now, and the sound is freed once nothing plays it. */
	fnl_audio_sound_release(s.hum);
	feed_music(&s);
	p.size = sizeof p;
	fnl_audio_voice_defaults(&p);
	p.bus      = BUS_MUSIC;
	p.priority = 20;
	p.fade_in  = 2.0f;
	fnl_audio_play_at(s.audio, MUSIC_VOICE, s.music, &p, start, NULL);

	FnlInitDesc desc;
	memset(&desc, 0, sizeof desc);
	desc.size           = sizeof desc;
	desc.header_version = FNL_VERSION;
	desc.title          = "voices";
	desc.width_pt       = 720;
	desc.height_pt      = 180;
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
