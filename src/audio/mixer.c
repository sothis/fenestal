/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * fenestal.h *audio voices*: the sounds, the listener, the buses, the
 * reverb, and up to FNL_AUDIO_VOICES_MAX voices mixed into a stream on its
 * own audio thread.
 *
 * Two sides share each voice. The program's threads tell it what to play
 * (the control side, under the mixer's lock, which the audio thread never
 * takes); the audio thread plays it (the mixer side, which no other thread
 * touches). Between them is a slot per voice -- the latest play and the
 * latest parameters -- guarded by a flag taken by an atomic add from 0, as
 * the stream's own `filling` is (audio.c): the control side waits for it,
 * which is a copy's length at most; the audio thread only tries, and a
 * period that finds it held takes the change at the next. The listener,
 * the buses and the reverb each have a slot of the same kind.
 *
 * A sound is freed by whichever side of the program drops its last
 * reference, never by the audio thread. Each play the control side posts
 * holds a reference to its sound until the audio thread can no longer read
 * it: the play was overtaken in the slot before the audio thread took it,
 * or was taken and has since ended, been stopped or been cut by the next.
 * The audio thread says which play it may be reading (`reading`) and which
 * it took last (`taken`), and those two are all the control side needs to
 * know when to let go (reap()).
 *
 * A period on the audio thread (mixer_run()): the changes taken; every
 * voice playing aimed -- its gains to each channel, its step through its
 * sound, its filter, how loud it will be heard -- and ranked, the first
 * `mixed` of them mixed and the rest moved on unheard; then, a block of
 * MIX_BLOCK frames at a time, each voice mixed resampled, filtered and
 * placed into its bus, its reverb send summed, the reverb run, and the
 * buses folded into their parents from the last to the master, ducked and
 * at their gains, the master into the device's buffer. What is silent is
 * not run: a bus nothing plays into is not cleared or folded, and the
 * reverb stops once nothing is sent and its tail has died away.
 */

#include "core/app.h"

#include "audio/audio.h"

#include <float.h>
#include <math.h>

#define PI_F 3.14159265358979323846f

/* The frames mixed at a time: every buffer of the mixer's is this long. */
#define MIX_BLOCK 256u
/* A buffered sound's frames, its place being 32.32 fixed point that a step
 * of up to RATIO_MAX frames a frame must not carry past 64 bits. */
#define SOUND_FRAMES_MAX (1u << 30)
/* The frames a sound may move on in one frame of the stream: 16x pitch on a
 * 24x rate ratio, with the Doppler shift, held below this. */
#define RATIO_MAX 1024.0
/* What one stride of moving on unheard may add to a place: with RATIO_MAX,
 * 2^10 * 2^32 * 2^20 = 2^62, on a place below 2^62. */
#define SKIP_STRIDE (1u << 20)
#define PITCH_MAX 16.0f
#define DOPPLER_MAX 10.0f
/* The Doppler factor is held within two octaves either way, and each
 * velocity below the speed of sound, so a source passing through the
 * listener or faster than sound is a sweep and not a pole. */
#define DOPPLER_SHIFT_MAX 4.0f
#define DOPPLER_SPEED_FRACTION 0.9f
#define SPEED_OF_SOUND 343.3f
/* How many plays a voice's control side may hold a reference for: the one
 * the audio thread reads, the one in the slot, and one being posted. */
#define HELD_MAX 4u
/* Set in a published length where the sound loops (Slot::pub_len). */
#define PUB_LOOP (UINT64_C(1) << 63)
/* The stream's pauses a late fnl_audio_play_at() is told of: a few, since a
 * join names a frame a period or two back, not minutes. */
#define PAUSES_KEPT 8u
/* fnl_audio_voice_position()'s reader on a writer mid-publish: spins, then
 * naps, 10 ms in all, before it says it has no place. */
#define SEQ_SPINS 1000u
#define SEQ_NAPS 100u
#define SEQ_NAP_S 0.0001
/* A voice heard quieter than this, -80 dB, is not mixed. */
#define HEARD_LEAST 1e-4f
/* The filters: the cutoff a voice starts from, the least air absorption
 * takes it to, and the most of the stream's rate one is run at -- above
 * it, none is. */
#define CUTOFF_TOP 20000.0f
#define CUTOFF_AIR_LEAST 200.0f
#define CUTOFF_RATE_MOST 0.45f
/* The head model (Brown and Duda, "A structural model for binaural sound
 * synthesis", 1998): a head's radius, the shadow's least high-frequency
 * gain and the angle from the ear it falls to it at, and the cutoff a
 * source straight behind is dulled to. */
#define HEAD_RADIUS 0.0875f
#define SHADOW_ALPHA_MIN 0.1f
#define SHADOW_THETA_MIN (5.0f * PI_F / 6.0f)
#define CUTOFF_BEHIND 6000.0f
/* A voice's history for the ear further from it: a power of two above the
 * longest delay, which a head of any radius is held below. */
#define HISTORY 256u
#define DELAY_MOST 250.0f
/* Freeverb's tuning (Jezar at Dreampoint, public domain): eight combs and
 * four all-passes a side, their lengths at 44.1 kHz and the right side's
 * spread, and its scales of input, room, damping and return. */
#define REVERB_COMBS 8u
#define REVERB_PASSES 4u
#define REVERB_SPREAD 23u
#define REVERB_INPUT 0.015f
#define REVERB_ROOM_SCALE 0.28f
#define REVERB_ROOM_OFFSET 0.7f
#define REVERB_DAMP_SCALE 0.4f
#define REVERB_RETURN 3.0f
/* Below this a comb's state is 0: a tail decaying into denormals costs a
 * hundred times the cycles on x86. */
#define DENORMAL 1e-25f

static const uint32_t COMB_LENGTH[REVERB_COMBS] = { 1116, 1188, 1277, 1356,
													1422, 1491, 1557, 1617 };
static const uint32_t PASS_LENGTH[REVERB_PASSES] = { 556, 441, 341, 225 };

typedef struct AudioMixer AudioMixer;

struct FnlAudioSound {
	FnlAtomicU32 refs;
	uint32_t rate;
	uint32_t channels;
	/* A buffered sound's length, or a streamed one's queue. */
	uint32_t frames;
	bool stream;
	FnlAudioSample sample; /* what fnl_audio_sound_write() is given */
	/* A streamed sound's: whether a voice holds it (one at a time), the
	 * frames written and played, all time, and whether more will come. */
	FnlAtomicU32 claimed;
	FnlAtomicU64 written;
	FnlAtomicU64 played;
	FnlAtomicBool ended;
	/* frames * channels interleaved, after the struct in the same block. */
	float *data;
};

/* What the program last told a voice, shared through the flag. */
typedef struct {
	FnlAtomicU32 busy;
	/* Raised under `busy` with every change: the audio thread's look
	 * without taking the flag. */
	FnlAtomicU32 posted;
	/* Under `busy`. The play: a number per play, never 0, and its sound,
	 * NULL for a stop. Written by the control side alone, which reads it
	 * without the flag. */
	uint32_t play;
	FnlAudioSound *sound;
	FnlAudioVoiceParams params;
	/* The stream frame the play begins at, where `timed`
	 * (fnl_audio_play_at()); a play not timed begins at once. */
	uint64_t start;
	bool timed;
	/* The audio thread's answers: the play it took last, the play whose
	 * sound it may still read (0 for none), how loud it was last aimed (a
	 * float's bits) and whether it was mixed. */
	FnlAtomicU32 taken;
	FnlAtomicU32 reading;
	FnlAtomicU32 level;
	FnlAtomicBool heard;
	/* Where the play was at the first frame of the last period the audio
	 * thread moved it through (fnl_audio_voice_position()): published
	 * behind `pub_seq`, odd while written. `pub_play` the play it is of,
	 * 0 for none or a paused voice; `pub_base` its place in the sound and
	 * `pub_step` its frames of sound a frame of the stream, as doubles'
	 * bits; `pub_len` a buffered sound's length, PUB_LOOP set where it
	 * loops, 0 for a streamed one; `pub_since`
	 * the stream frames from the play's first frame to the period's, a
	 * double's bits, negative before it -- what tells a place behind a
	 * loop's seam from one not yet begun; `pub_ns` when the period was
	 * mixed, on now_seconds()'s clock. */
	FnlAtomicU32 pub_seq;
	FnlAtomicU32 pub_play;
	FnlAtomicU64 pub_base;
	FnlAtomicU64 pub_step;
	FnlAtomicU64 pub_len;
	FnlAtomicU64 pub_since;
	FnlAtomicU64 pub_ns;
} Slot;

/* The control side's own, under the lock: the plays it holds a sound for. */
typedef struct {
	uint32_t next_play;
	struct {
		uint32_t play;
		FnlAudioSound *sound;
	} held[HELD_MAX];
	uint32_t nheld;
} Control;

/* The audio thread's own. */
typedef struct {
	uint32_t seen; /* Slot::posted as last taken */
	uint32_t play; /* Slot::play as last taken */
	FnlAudioVoiceParams p;
	FnlAudioSound *sound; /* NULL: playing nothing */
	/* The place in a buffered sound, frames in 32.32; a streamed sound's
	 * fraction alone, its frames being the sound's `played`, counted for
	 * the place from `stream_from`, where this play took the queue up. */
	uint64_t at;
	uint64_t stream_from;
	bool stopping; /* fading out over this period */
	bool fresh;    /* started, and not yet mixed */
	/* fnl_audio_play_at()'s: the stream frame the play begins at, and
	 * whether it has yet to; in the period it begins, the frames of
	 * silence before it. */
	uint64_t start;
	bool waiting;
	uint32_t lead;
	/* The stream frame the play's first frame is on, once a period has
	 * placed it (`begun_known`). */
	uint64_t begun;
	bool begun_known;
	bool heard;    /* mixed in the last period */
	bool mix;      /* mixed in this one */
	bool leaving;  /* and fading out of the mix as it is */
	bool head;     /* through the head model, this period */
	bool was_head; /* and the last */
	bool cand;     /* playing and not paused away: ranked this period */
	/* This period's aim: the step, how loud, the reverb send reached and
	 * aimed at, and the gains from each of its channels to each of the
	 * device's, reached (g) and aimed at (t). */
	uint64_t step;
	float level;
	float send, send_to;
	float g[2][AUDIO_CHANNELS_MAX];
	float t[2][AUDIO_CHANNELS_MAX];
	/* The low-pass filter, a state-variable one (Simper's, which keeps
	 * steady as its cutoff moves): on, its coefficients, and each
	 * channel's two states. */
	bool filter;
	float fa1, fa2, fa3;
	float ic1[2], ic2[2];
	/* The head model: the history, where the next sample goes, each ear's
	 * delay in frames and shadow's alpha, reached and aimed at, each
	 * ear's filter state, and the gain to both. */
	float *history;
	uint32_t hpos;
	float delay[2], delay_to[2];
	float alpha[2], alpha_to[2];
	float sx1[2], sy1[2];
	float hgain, hgain_to;
} Voice;

/* A bus as the audio thread plays it. */
typedef struct {
	FnlAudioBusParams p;
	float gain;  /* reached, the duck and the mute in it */
	float duck;  /* 1 not ducked, down to p.duck_gain */
	float level; /* this period's peak so far, before its gain */
	float key;   /* the last period's, which ducks */
	/* What a voice on it is multiplied by on its way to the device, and to
	 * the reverb, whose return goes into the master: this period's. */
	float chain;
	float send_chain;
	float *buf; /* a block of the device's channels, interleaved */
	bool used;  /* `buf` written in this block: else it is not cleared */
} Bus;

typedef struct {
	float *buf;
	uint32_t len, i;
	float store;
} Comb;

typedef struct {
	float *buf;
	uint32_t len, i;
} Pass;

/* The listener as the audio thread uses it: a basis, not two vectors. */
typedef struct {
	float pos[3], vel[3];
	float right[3], up[3], ahead[3];
	float gain, doppler, speed;
	bool hrtf;
	/* The head's radius over the speed of sound: its delays' scale. */
	float head_s;
	/* The shadow's K tau: twice the rate by the radius over twice the
	 * speed of sound. */
	float ktau;
} Ear;

/* A speaker of the layout, for panning: its channel and its bearing. */
typedef struct {
	uint32_t channel;
	float az; /* radians, 0 ahead, positive right */
} Speaker;

struct AudioMixer {
	uint32_t count, mixed, nbus, channels;
	/* FnlAudioDesc::reserved: the voices FNL_AUDIO_VOICE_ANY passes over. */
	uint32_t reserved;
	float rate;
	/* The frames of the last period mixed, which the position's reader
	 * runs on no further than two of. */
	FnlAtomicU32 period_frames;
	/* The program asked for one channel, which the device plays on two:
	 * the voices are mixed the same into both. */
	bool mono;
	FnlMutex lock;
	Control *control; /* under lock */
	Slot *slot;
	FnlAtomicU32 ear_busy;
	FnlAtomicU32 ear_posted;
	FnlAudioListener listener; /* under ear_busy */
	FnlAtomicU32 bus_busy;
	FnlAtomicU32 bus_posted;
	FnlAudioBusParams *bus_params; /* under bus_busy */
	FnlAtomicU32 rev_busy;
	FnlAtomicU32 rev_posted;
	FnlAudioReverb reverb; /* under rev_busy */

	/* The audio thread's. */
	/* The stream's last pauses, as stream frames [from, to): a voice joining
	 * from a frame already past skips the frames since less those, in which
	 * the voices playing stood still. Older pauses than these are
	 * forgotten, and a join from before them runs that much ahead. */
	uint64_t pause_from[PAUSES_KEPT], pause_to[PAUSES_KEPT];
	uint32_t pauses;
	Voice *voice;
	/* The voices ranked this period; and every voice in the last
	 * period's ranking, the ones not ranked after, from which the next
	 * starts nearly sorted. */
	uint32_t *order;
	uint32_t *rank;
	Bus *bus;
	uint32_t ear_seen, bus_seen, rev_seen;
	Ear ear;
	/* The layout's speakers but the LFE, by bearing, for the pan between
	 * two; and the LFE's channel, or -1. */
	Speaker ring[AUDIO_CHANNELS_MAX];
	uint32_t nring;
	int lfe;
	/* The reverb: on; idle -- nothing sent, its tail died away -- and not
	 * run; the frames it has been silent for, and how many make it idle;
	 * Freeverb's figures, its filters, and the memory they share. */
	bool rev_on;
	bool rev_idle;
	uint32_t rev_quiet, rev_hold;
	size_t rev_floats;
	float rev_feedback, rev_damp1, rev_damp2, rev_wet1, rev_wet2;
	Comb comb[2][REVERB_COMBS];
	Pass pass[2][REVERB_PASSES];
	float *rev_memory;
	/* A block's working buffers. */
	float src[2][MIX_BLOCK];
	float rev_in[MIX_BLOCK];
	float rev_out[2][MIX_BLOCK];
	float block[MIX_BLOCK * AUDIO_CHANNELS_MAX];
};

/* ---- the flag ---------------------------------------------------------- */

static bool flag_try(FnlAtomicU32 *busy)
{
	if (fnl_atomic_add_u32(busy, 1) == 0)
		return true;
	fnl_atomic_add_u32(busy, UINT32_MAX);
	return false;
}

/* The control side's: the audio thread holds the flag for a copy, so a few
 * tries take it; past those it has been preempted, and this gives way. */
static void flag_take(FnlAtomicU32 *busy)
{
	for (unsigned n = 0; !flag_try(busy); n++)
		if (n >= 64)
			fnl_sleep_seconds(20e-6);
}

static void flag_give(FnlAtomicU32 *busy)
{
	fnl_atomic_add_u32(busy, UINT32_MAX);
}

/* A float through a 32-bit atomic. */
static uint32_t float_bits(float f)
{
	uint32_t u;
	memcpy(&u, &f, sizeof u);
	return u;
}

static float bits_float(uint32_t u)
{
	float f;
	memcpy(&f, &u, sizeof f);
	return f;
}

/* ---- sounds ------------------------------------------------------------ */

static void sound_ref(FnlAudioSound *sound)
{
	fnl_atomic_add_u32(&sound->refs, 1);
}

static void sound_unref(FnlAudioSound *sound)
{
	if (sound && fnl_atomic_add_u32(&sound->refs, UINT32_MAX) == 1)
		free(sound);
}

/* `n` samples of `sample`'s format as floats. */
static void samples_in(float *out, const void *in, size_t n,
					   FnlAudioSample sample)
{
	if (n == 0)
		return;
	if (sample == FNL_AUDIO_F32) {
		memcpy(out, in, n * sizeof(float));
	} else {
		const int16_t *s16 = in;
		for (size_t i = 0; i < n; i++)
			out[i] = (float)s16[i] * (1.0f / 32768.0f);
	}
}

FnlResult fnl_audio_sound_create(const FnlAudioSoundDesc *desc,
								 FnlAudioSound **out)
{
	if (!out)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_audio_sound_create(): out is NULL");
	*out = NULL;
	if (!desc)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_audio_sound_create(): desc is NULL");
	/* fnl_audio_open()'s three tests of a descriptor's size. */
	if (desc->size > sizeof *desc)
		return fnl_fail(FNL_ERR_VERSION_MISMATCH,
						"FnlAudioSoundDesc is %zu bytes; this build knows "
						"%zu",
						desc->size, sizeof *desc);
	if (desc->size < offsetof(FnlAudioSoundDesc, stream) + sizeof(bool) ||
		desc->size % FNL_ALIGNOF(FnlAudioSoundDesc) != 0)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlAudioSoundDesc::size is %zu; pass sizeof "
						"(FnlAudioSoundDesc)",
						desc->size);
	FnlAudioSoundDesc d;
	memset(&d, 0, sizeof d);
	memcpy(&d, desc, desc->size);
	if (!app_header_accepted(d.header_version))
		return fnl_fail(FNL_ERR_VERSION_MISMATCH,
						"header is version %u.%u, library is %u.%u",
						d.header_version >> 16, (d.header_version >> 8) & 0xff,
						FNL_VERSION_MAJOR, FNL_VERSION_MINOR);
	const uint32_t rate = d.rate ? d.rate : 48000u;
	const uint32_t channels = d.channels ? d.channels : 1u;
	if ((unsigned)d.sample >= FNL_AUDIO_SAMPLE_COUNT || rate < 8000u ||
		rate > 192000u || channels > 2u)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlAudioSoundDesc: format %d at %u Hz in %u "
						"channels is not a sound this takes",
						(int)d.sample, rate, channels);
	if ((!d.stream && !d.data) || d.frames == 0 ||
		d.frames > SOUND_FRAMES_MAX)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlAudioSoundDesc: %u frames%s; a sound is 1 to %u "
						"frames",
						d.frames, d.stream || d.data ? "" : " and no data",
						SOUND_FRAMES_MAX);

	const size_t samples = (size_t)d.frames * channels;
	FnlAudioSound *s = calloc(1, sizeof *s + samples * sizeof(float));
	if (!s)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"out of memory for a sound of %u frames", d.frames);
	fnl_atomic_store_u32(&s->refs, 1);
	s->rate = rate;
	s->channels = channels;
	s->frames = d.frames;
	s->stream = d.stream;
	s->sample = d.sample;
	s->data = (float *)(void *)(s + 1);
	if (!d.stream)
		samples_in(s->data, d.data, samples, d.sample);
	*out = s;
	return FNL_OK;
}

void fnl_audio_sound_release(FnlAudioSound *sound)
{
	sound_unref(sound);
}

uint32_t fnl_audio_sound_write(FnlAudioSound *sound, const void *data,
							   uint32_t frames)
{
	if (!sound || !sound->stream || !data ||
		fnl_atomic_load_bool(&sound->ended))
		return 0;
	/* The writer's own count, and the reader's, which only grows: the room
	 * read may be less than there is, never more. */
	const uint64_t w = fnl_atomic_load_u64(&sound->written);
	const uint64_t r = fnl_atomic_load_u64(&sound->played);
	const uint64_t room = sound->frames - (w - r);
	const uint32_t n = frames < room ? frames : (uint32_t)room;
	const size_t bytes =
		sound->sample == FNL_AUDIO_F32 ? sizeof(float) : sizeof(int16_t);
	/* In two runs where the queue wraps. */
	const uint32_t at = (uint32_t)(w % sound->frames);
	const uint32_t first = n < sound->frames - at ? n : sound->frames - at;
	samples_in(sound->data + (size_t)at * sound->channels, data,
			   (size_t)first * sound->channels, sound->sample);
	samples_in(sound->data,
			   (const unsigned char *)data +
				   (size_t)first * sound->channels * bytes,
			   (size_t)(n - first) * sound->channels, sound->sample);
	/* Published after the samples, which the reader reads below it. */
	fnl_atomic_store_u64(&sound->written, w + n);
	return n;
}

uint32_t fnl_audio_sound_queued(const FnlAudioSound *sound)
{
	if (!sound || !sound->stream)
		return 0;
	const uint64_t r = fnl_atomic_load_u64(&sound->played);
	const uint64_t w = fnl_atomic_load_u64(&sound->written);
	return w > r ? (uint32_t)(w - r) : 0;
}

void fnl_audio_sound_end(FnlAudioSound *sound)
{
	if (sound && sound->stream)
		fnl_atomic_store_bool(&sound->ended, true);
}

/* ---- parameters -------------------------------------------------------- */

void fnl_audio_voice_defaults(FnlAudioVoiceParams *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof *out);
	out->size = sizeof *out;
	out->gain = 1.0f;
	out->pitch = 1.0f;
	out->distance = FNL_AUDIO_DISTANCE_INVERSE;
	out->ref_distance = 1.0f;
	out->rolloff = 1.0f;
}

void fnl_audio_listener_defaults(FnlAudioListener *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof *out);
	out->size = sizeof *out;
	out->forward.z = -1.0f;
	out->up.y = 1.0f;
	out->gain = 1.0f;
}

void fnl_audio_bus_defaults(FnlAudioBusParams *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof *out);
	out->size = sizeof *out;
	out->gain = 1.0f;
	out->duck_by = FNL_AUDIO_BUS_NONE;
	out->duck_gain = 0.25f;
	out->duck_threshold = 0.05f;
	out->duck_attack = 0.01f;
	out->duck_release = 0.3f;
}

void fnl_audio_reverb_defaults(FnlAudioReverb *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof *out);
	out->size = sizeof *out;
	out->gain = 1.0f;
	out->room = 0.5f;
	out->damping = 0.5f;
	out->width = 1.0f;
}

static bool finite3(FnlVec3 v)
{
	return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

static bool between(float v, float lo, float hi)
{
	return isfinite(v) && v >= lo && v <= hi;
}

static bool at_least_0(float v)
{
	return isfinite(v) && v >= 0.0f;
}

/* `in` judged and copied whole into `out`, the defaults under what a
 * shorter, older struct leaves out. False for one out of range; the bus is
 * the caller's to judge, which knows how many there are. */
static bool params_read(const FnlAudioVoiceParams *in, FnlAudioVoiceParams *out)
{
	fnl_audio_voice_defaults(out);
	if (!in)
		return true;
	/* The struct came with 1.2, so 1.2's every field is the least. */
	if (in->size > sizeof *in ||
		in->size < offsetof(FnlAudioVoiceParams, lfe) + sizeof(float))
		return false;
	memcpy(out, in, in->size);
	out->size = sizeof *out;
	const FnlAudioVoiceParams *p = out;
	return at_least_0(p->gain) && p->pitch > 0.0f &&
		   between(p->pitch, 0.0f, PITCH_MAX) && between(p->pan, -1.0f, 1.0f) &&
		   finite3(p->position) && finite3(p->velocity) &&
		   (unsigned)p->distance < FNL_AUDIO_DISTANCE_COUNT &&
		   isfinite(p->ref_distance) && p->ref_distance > 0.0f &&
		   isfinite(p->max_distance) &&
		   (p->max_distance == 0.0f || p->max_distance >= p->ref_distance) &&
		   at_least_0(p->rolloff) && at_least_0(p->lowpass) &&
		   at_least_0(p->air_absorption) && between(p->reverb, 0.0f, 1.0f) &&
		   at_least_0(p->lfe);
}

static bool listener_read(const FnlAudioListener *in, FnlAudioListener *out)
{
	fnl_audio_listener_defaults(out);
	if (!in || in->size > sizeof *in ||
		in->size < offsetof(FnlAudioListener, head_radius) + sizeof(float))
		return false;
	memcpy(out, in, in->size);
	out->size = sizeof *out;
	const FnlAudioListener *l = out;
	return finite3(l->position) && finite3(l->velocity) &&
		   finite3(l->forward) && finite3(l->up) && at_least_0(l->gain) &&
		   between(l->doppler, 0.0f, DOPPLER_MAX) &&
		   at_least_0(l->speed_of_sound) && at_least_0(l->head_radius);
}

static bool bus_read(const FnlAudioBusParams *in, uint32_t bus, uint32_t nbus,
					 FnlAudioBusParams *out)
{
	fnl_audio_bus_defaults(out);
	if (!in || in->size > sizeof *in ||
		in->size < offsetof(FnlAudioBusParams, duck_release) + sizeof(float))
		return false;
	memcpy(out, in, in->size);
	out->size = sizeof *out;
	if (bus == 0)
		out->parent = 0;
	const FnlAudioBusParams *p = out;
	return (bus == 0 || p->parent < bus) && at_least_0(p->gain) &&
		   (p->duck_by == FNL_AUDIO_BUS_NONE ||
			(p->duck_by < nbus && p->duck_by != bus)) &&
		   between(p->duck_gain, 0.0f, 1.0f) &&
		   at_least_0(p->duck_threshold) && at_least_0(p->duck_attack) &&
		   at_least_0(p->duck_release);
}

static bool reverb_read(const FnlAudioReverb *in, FnlAudioReverb *out)
{
	fnl_audio_reverb_defaults(out);
	if (!in || in->size > sizeof *in ||
		in->size < offsetof(FnlAudioReverb, width) + sizeof(float))
		return false;
	memcpy(out, in, in->size);
	out->size = sizeof *out;
	return at_least_0(out->gain) && between(out->room, 0.0f, 1.0f) &&
		   between(out->damping, 0.0f, 1.0f) && between(out->width, 0.0f, 1.0f);
}

/* ---- vectors ----------------------------------------------------------- */

static void vec_in(float out[3], FnlVec3 v)
{
	out[0] = v.x;
	out[1] = v.y;
	out[2] = v.z;
}

static float dot3(const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void cross3(const float a[3], const float b[3], float out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

/* `v` made length 1; false, leaving it, where it is too short to have a
 * direction. */
static bool unit3(float v[3])
{
	const float n = sqrtf(dot3(v, v));
	if (!(n > 1e-12f) || !isfinite(n))
		return false;
	v[0] /= n;
	v[1] /= n;
	v[2] /= n;
	return true;
}

static float clampf(float v, float lo, float hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

/* ---- the listener, the reverb, the layout ------------------------------ */

static void ear_from(Ear *e, const FnlAudioListener *l, float rate)
{
	vec_in(e->pos, l->position);
	vec_in(e->vel, l->velocity);
	e->gain = l->gain;
	e->doppler = l->doppler;
	e->speed = l->speed_of_sound > 0.0f ? l->speed_of_sound : SPEED_OF_SOUND;
	e->hrtf = l->hrtf;
	const float radius = l->head_radius > 0.0f ? l->head_radius : HEAD_RADIUS;
	e->head_s = radius / e->speed;
	e->ktau = rate * radius / e->speed;
	/* Right is ahead across up; up is made square to the two again. */
	float up_in[3];
	vec_in(e->ahead, l->forward);
	vec_in(up_in, l->up);
	if (unit3(e->ahead)) {
		cross3(e->ahead, up_in, e->right);
		if (unit3(e->right)) {
			cross3(e->right, e->ahead, e->up);
			return;
		}
	}
	static const float ahead[3] = { 0.0f, 0.0f, -1.0f };
	static const float up[3] = { 0.0f, 1.0f, 0.0f };
	static const float right[3] = { 1.0f, 0.0f, 0.0f };
	memcpy(e->ahead, ahead, sizeof ahead);
	memcpy(e->up, up, sizeof up);
	memcpy(e->right, right, sizeof right);
}

/* Freeverb's figures from the program's. */
static void reverb_from(AudioMixer *m, const FnlAudioReverb *r)
{
	m->rev_on = r->gain > 0.0f;
	m->rev_feedback = r->room * REVERB_ROOM_SCALE + REVERB_ROOM_OFFSET;
	m->rev_damp1 = r->damping * REVERB_DAMP_SCALE;
	m->rev_damp2 = 1.0f - m->rev_damp1;
	const float wet = r->gain * REVERB_RETURN;
	m->rev_wet1 = wet * (r->width * 0.5f + 0.5f);
	m->rev_wet2 = wet * ((1.0f - r->width) * 0.5f);
}

/* The bearing of each speaker of a layout, in degrees: ITU's for 5.1 and
 * 7.1, a square for quad. */
static float speaker_degrees(AudioSpeaker sp, uint32_t channels)
{
	switch (sp) {
	case AUDIO_FL:
		return channels == 4 ? -45.0f : -30.0f;
	case AUDIO_FR:
		return channels == 4 ? 45.0f : 30.0f;
	case AUDIO_BL:
		return channels == 4 ? -135.0f : -150.0f;
	case AUDIO_BR:
		return channels == 4 ? 135.0f : 150.0f;
	case AUDIO_SL:
		return channels == 8 ? -90.0f : -110.0f;
	case AUDIO_SR:
		return channels == 8 ? 90.0f : 110.0f;
	default:
		return 0.0f;
	}
}

static void layout_from(AudioMixer *m)
{
	const AudioSpeaker *layout = audio_layout(m->channels);
	m->lfe = -1;
	m->nring = 0;
	for (uint32_t c = 0; c < m->channels; c++) {
		if (layout[c] == AUDIO_LFE) {
			m->lfe = (int)c;
			continue;
		}
		const Speaker sp = {
			c, speaker_degrees(layout[c], m->channels) * (PI_F / 180.0f)
		};
		/* By bearing, from behind on the left round to behind on the
		 * right. */
		uint32_t k = m->nring++;
		while (k > 0 && m->ring[k - 1].az > sp.az) {
			m->ring[k] = m->ring[k - 1];
			k--;
		}
		m->ring[k] = sp;
	}
}

/* ---- creating and ending ----------------------------------------------- */

void mixer_destroy(FnlAudio *s)
{
	AudioMixer *m = s->mixer;
	if (!m)
		return;
	if (m->control)
		for (uint32_t i = 0; i < m->count; i++)
			for (uint32_t k = 0; k < m->control[i].nheld; k++) {
				FnlAudioSound *snd = m->control[i].held[k].sound;
				if (snd->stream)
					fnl_atomic_add_u32(&snd->claimed, UINT32_MAX);
				sound_unref(snd);
			}
	if (m->voice)
		free(m->voice[0].history);
	if (m->bus)
		free(m->bus[0].buf);
	free(m->rev_memory);
	free(m->control);
	free(m->slot);
	free(m->voice);
	free(m->order);
	free(m->rank);
	free(m->bus);
	free(m->bus_params);
	fnl_mutex_destroy(&m->lock);
	free(m);
	s->mixer = NULL;
}

/* A reverb delay's length at the stream's rate. */
static uint32_t reverb_length(uint32_t at_44k, uint32_t side, float rate)
{
	return (uint32_t)((float)(at_44k + side * REVERB_SPREAD) * rate /
					  44100.0f) +
		   1;
}

bool mixer_create(FnlAudio *s, uint32_t voices, uint32_t mixed,
				  uint32_t buses, uint32_t reserved)
{
	AudioMixer *m = calloc(1, sizeof *m);
	if (!m)
		return false;
	fnl_mutex_init(&m->lock);
	s->mixer = m;
	m->count = voices;
	m->reserved = reserved;
	m->mixed = mixed;
	m->nbus = buses;
	m->channels = s->device_channels;
	m->rate = (float)s->info.rate;
	m->mono = s->info.channels == 1;
	m->control = calloc(voices, sizeof *m->control);
	m->slot = calloc(voices, sizeof *m->slot);
	m->voice = calloc(voices, sizeof *m->voice);
	m->order = calloc(voices, sizeof *m->order);
	m->rank = calloc(voices, sizeof *m->rank);
	m->bus = calloc(buses, sizeof *m->bus);
	m->bus_params = calloc(buses, sizeof *m->bus_params);
	float *history = calloc((size_t)voices * HISTORY, sizeof(float));
	float *bufs =
		calloc((size_t)buses * MIX_BLOCK * m->channels, sizeof(float));
	size_t rev_floats = 0;
	for (uint32_t side = 0; side < 2; side++) {
		for (uint32_t k = 0; k < REVERB_COMBS; k++)
			rev_floats += reverb_length(COMB_LENGTH[k], side, m->rate);
		for (uint32_t k = 0; k < REVERB_PASSES; k++)
			rev_floats += reverb_length(PASS_LENGTH[k], side, m->rate);
	}
	m->rev_memory = calloc(rev_floats, sizeof(float));
	/* Each block is freed through its first owner. */
	if (m->voice)
		m->voice[0].history = history;
	else
		free(history);
	if (m->bus)
		m->bus[0].buf = bufs;
	else
		free(bufs);
	if (!m->control || !m->slot || !m->voice || !m->order || !m->rank ||
		!m->bus ||
		!m->bus_params || !history || !bufs || !m->rev_memory) {
		mixer_destroy(s);
		return false;
	}
	for (uint32_t i = 0; i < voices; i++) {
		fnl_audio_voice_defaults(&m->slot[i].params);
		m->voice[i].history = history + (size_t)i * HISTORY;
		m->rank[i] = i;
	}
	for (uint32_t b = 0; b < buses; b++) {
		fnl_audio_bus_defaults(&m->bus_params[b]);
		m->bus[b].p = m->bus_params[b];
		m->bus[b].gain = 1.0f;
		m->bus[b].duck = 1.0f;
		m->bus[b].buf = bufs + (size_t)b * MIX_BLOCK * m->channels;
	}
	m->rev_floats = rev_floats;
	float *mem = m->rev_memory;
	for (uint32_t side = 0; side < 2; side++) {
		/* A sound sent is out of a side within its longest comb and its
		 * all-passes' sum: silence for twice that is the tail gone. */
		uint32_t comb_most = 0, pass_sum = 0;
		for (uint32_t k = 0; k < REVERB_COMBS; k++) {
			Comb *c = &m->comb[side][k];
			c->len = reverb_length(COMB_LENGTH[k], side, m->rate);
			c->buf = mem;
			mem += c->len;
			comb_most = c->len > comb_most ? c->len : comb_most;
		}
		for (uint32_t k = 0; k < REVERB_PASSES; k++) {
			Pass *p = &m->pass[side][k];
			p->len = reverb_length(PASS_LENGTH[k], side, m->rate);
			p->buf = mem;
			mem += p->len;
			pass_sum += p->len;
		}
		const uint32_t hold = 2 * (comb_most + pass_sum);
		m->rev_hold = hold > m->rev_hold ? hold : m->rev_hold;
	}
	m->rev_idle = true;
	fnl_audio_listener_defaults(&m->listener);
	ear_from(&m->ear, &m->listener, m->rate);
	fnl_audio_reverb_defaults(&m->reverb);
	reverb_from(m, &m->reverb);
	layout_from(m);
	return true;
}

/* ---- the audio thread: taking changes ---------------------------------- */

/* The reverb's memory emptied, and the reverb idle until something is sent
 * to it. */
static void reverb_clear(AudioMixer *m)
{
	memset(m->rev_memory, 0, m->rev_floats * sizeof(float));
	for (uint32_t side = 0; side < 2; side++)
		for (uint32_t k = 0; k < REVERB_COMBS; k++)
			m->comb[side][k].store = 0.0f;
	m->rev_idle = true;
	m->rev_quiet = 0;
}

/* What the program told the voices, the listener, the buses and the reverb
 * since the last period, taken where the flag is free; a change that finds
 * it held waits for the next. */
static void mixer_take(AudioMixer *m)
{
	if (fnl_atomic_load_u32(&m->ear_posted) != m->ear_seen &&
		flag_try(&m->ear_busy)) {
		m->ear_seen = fnl_atomic_load_u32(&m->ear_posted);
		ear_from(&m->ear, &m->listener, m->rate);
		flag_give(&m->ear_busy);
	}
	if (fnl_atomic_load_u32(&m->rev_posted) != m->rev_seen &&
		flag_try(&m->rev_busy)) {
		m->rev_seen = fnl_atomic_load_u32(&m->rev_posted);
		const bool was = m->rev_on;
		reverb_from(m, &m->reverb);
		flag_give(&m->rev_busy);
		/* Turned on again: from silence, not from the tail it was cut at.
		 * A memset of the order of 100 KiB, once. */
		if (m->rev_on && !was && !m->rev_idle)
			reverb_clear(m);
	}
	if (fnl_atomic_load_u32(&m->bus_posted) != m->bus_seen &&
		flag_try(&m->bus_busy)) {
		m->bus_seen = fnl_atomic_load_u32(&m->bus_posted);
		for (uint32_t b = 0; b < m->nbus; b++)
			m->bus[b].p = m->bus_params[b];
		flag_give(&m->bus_busy);
	}
	for (uint32_t i = 0; i < m->count; i++) {
		Slot *slot = &m->slot[i];
		Voice *v = &m->voice[i];
		if (fnl_atomic_load_u32(&slot->posted) == v->seen ||
			!flag_try(&slot->busy))
			continue;
		v->seen = fnl_atomic_load_u32(&slot->posted);
		v->p = slot->params;
		if (slot->play != v->play) {
			v->play = slot->play;
			if (slot->sound) {
				/* A cut: the sound before is not read again from here. A
				 * voice heard goes on being heard, from its new aim. */
				v->sound = slot->sound;
				v->at = 0;
				/* A streamed sound may have been played before, by this
				 * voice or another: its place is this play's, from 0. */
				v->stream_from =
					v->sound->stream
						? fnl_atomic_load_u64(&v->sound->played)
						: 0;
				v->stopping = false;
				v->fresh = true;
				v->start = slot->start;
				v->waiting = slot->timed;
				v->lead = 0;
				/* A play at once is placed by the period that takes it;
				 * a timed one is on its frame already. */
				v->begun = slot->start;
				v->begun_known = slot->timed;
				/* A timed play is silent until its frame: the sound it cut
				 * is not heard from here, so it enters afresh. */
				if (slot->timed && v->heard) {
					v->heard = false;
					fnl_atomic_store_bool(&slot->heard, false);
				}
				fnl_atomic_store_u32(&slot->reading, v->play);
			} else if (v->sound) {
				v->stopping = true;
			}
		}
		fnl_atomic_store_u32(&slot->taken, v->play);
		flag_give(&slot->busy);
	}
}

/* A voice done with its sound: after the last read of it. */
static void voice_end(AudioMixer *m, uint32_t i)
{
	Voice *v = &m->voice[i];
	v->sound = NULL;
	v->stopping = false;
	v->heard = false;
	v->mix = false;
	fnl_atomic_store_bool(&m->slot[i].heard, false);
	fnl_atomic_store_u32(&m->slot[i].reading, 0);
}

/* ---- the audio thread: aiming ------------------------------------------ */

/* Gain by distance, fenestal.h's FnlAudioDistance. */
static float attenuation(const FnlAudioVoiceParams *p, float d)
{
	const float ref = p->ref_distance;
	const float reach = p->max_distance > 0.0f ? p->max_distance : FLT_MAX;
	d = d < ref ? ref : d > reach ? reach : d;
	switch (p->distance) {
	case FNL_AUDIO_DISTANCE_INVERSE:
		return ref / (ref + p->rolloff * (d - ref));
	case FNL_AUDIO_DISTANCE_LINEAR: {
		if (!(reach > ref) || reach == FLT_MAX)
			return 1.0f;
		const float g = 1.0f - p->rolloff * (d - ref) / (reach - ref);
		return g > 0.0f ? g : 0.0f;
	}
	case FNL_AUDIO_DISTANCE_EXPONENTIAL:
		return powf(d / ref, -p->rolloff);
	default:
		return 1.0f;
	}
}

/* The pan between the two speakers either side of bearing `az`, at equal
 * power -- Pulkki's vector base, in the plane -- into `g`, a gain a
 * channel; within ref_distance spread towards every speaker by `spread`,
 * 0 to 1, at the same power. */
static void pan_ring(const AudioMixer *m, float az, float spread, float gain,
					 float *g)
{
	const uint32_t n = m->nring;
	uint32_t a = n - 1, b = 0; /* the pair across the back, by default */
	for (uint32_t k = 0; k + 1 < n; k++)
		if (az >= m->ring[k].az && az <= m->ring[k + 1].az) {
			a = k;
			b = k + 1;
			break;
		}
	const float px = sinf(az), py = cosf(az);
	const float ax = sinf(m->ring[a].az), ay = cosf(m->ring[a].az);
	const float bx = sinf(m->ring[b].az), by = cosf(m->ring[b].az);
	const float det = ax * by - ay * bx;
	float ga = 1.0f, gb = 0.0f;
	if (fabsf(det) > 1e-6f) {
		ga = fmaxf((px * by - py * bx) / det, 0.0f);
		gb = fmaxf((py * ax - px * ay) / det, 0.0f);
		const float norm = sqrtf(ga * ga + gb * gb);
		if (norm > 1e-6f) {
			ga /= norm;
			gb /= norm;
		}
	}
	for (uint32_t k = 0; k < n; k++) {
		const float p = k == a ? ga : k == b ? gb : 0.0f;
		g[m->ring[k].channel] =
			gain * sqrtf((1.0f - spread) * p * p + spread / (float)n);
	}
}

/* The head model's aim for a source `lat` to the right, -1 to 1: each
 * ear's delay -- the further one's Woodworth's, from the source's bearing
 * -- and its shadow's alpha, from the angle between the source and the
 * ear. */
static void head_aim(const AudioMixer *m, Voice *v, float lat, float gain)
{
	const Ear *e = &m->ear;
	const float theta = asinf(fabsf(lat));
	float itd = e->head_s * (theta + sinf(theta)) * m->rate;
	itd = itd < DELAY_MOST ? itd : DELAY_MOST;
	v->delay_to[0] = lat > 0.0f ? itd : 0.0f;
	v->delay_to[1] = lat < 0.0f ? itd : 0.0f;
	for (uint32_t ear = 0; ear < 2; ear++) {
		const float c = ear == 0 ? -lat : lat;
		const float angle = acosf(clampf(c, -1.0f, 1.0f));
		v->alpha_to[ear] = (1.0f + SHADOW_ALPHA_MIN / 2.0f) +
						   (1.0f - SHADOW_ALPHA_MIN / 2.0f) *
							   cosf(angle / SHADOW_THETA_MIN * PI_F);
	}
	/* Both ears at the level the equal-power pan gives straight ahead. */
	v->hgain_to = gain * 0.70710678f;
}

/* Where a voice's gains are to be by the end of this period, its step
 * through its sound, its filter and its reverb send, and how loud it will
 * be heard: its level, its bus's chain in it. */
static void voice_aim(AudioMixer *m, const FnlAudio *s, Voice *v)
{
	const FnlAudioVoiceParams *p = &v->p;
	const Ear *e = &m->ear;
	const Bus *bus = &m->bus[p->bus < m->nbus ? p->bus : 0];
	double ratio =
		(double)v->sound->rate / (double)s->info.rate * (double)p->pitch;
	float gain = p->gain * e->gain;
	float cutoff = p->lowpass > 0.0f ? p->lowpass : CUTOFF_TOP;
	const bool two = v->sound->channels == 2 && !p->positional;
	memset(v->t, 0, sizeof v->t);
	v->head = false;
	if (!p->positional) {
		/* A balance between the front two: the side panned away from
		 * turned down. */
		const float l = p->pan > 0.0f ? 1.0f - p->pan : 1.0f;
		const float r = p->pan < 0.0f ? 1.0f + p->pan : 1.0f;
		v->t[0][AUDIO_FL] = gain * l;
		v->t[two ? 1 : 0][AUDIO_FR] = gain * r;
	} else {
		/* The source from the listener, in the listener's terms -- x right,
		 * and ahead -- and in the space its velocities are in. */
		float rel[3], vel[3], x, ahead;
		vec_in(rel, p->position);
		vec_in(vel, p->velocity);
		if (p->relative) {
			x = rel[0];
			ahead = -rel[2];
		} else {
			rel[0] -= e->pos[0];
			rel[1] -= e->pos[1];
			rel[2] -= e->pos[2];
			x = dot3(rel, e->right);
			ahead = dot3(rel, e->ahead);
		}
		const float dist = sqrtf(dot3(rel, rel));
		gain *= attenuation(p, dist);
		/* Within ref_distance the source spreads towards every side, so
		 * one passing through the listener sweeps rather than jumps. */
		const float span = dist > p->ref_distance ? dist : p->ref_distance;
		const float lat = clampf(x / span, -1.0f, 1.0f);
		const float inside =
			dist < p->ref_distance ? 1.0f - dist / p->ref_distance : 0.0f;
		if (p->air_absorption > 0.0f) {
			const float over = fmaxf(dist / p->ref_distance - 1.0f, 0.0f);
			const float air =
				CUTOFF_TOP / (1.0f + p->air_absorption * over / 10.0f);
			cutoff = fminf(cutoff, fmaxf(air, CUTOFF_AIR_LEAST));
		}
		if (m->channels == 2 && !m->mono && e->hrtf) {
			v->head = true;
			head_aim(m, v, lat, gain);
			/* Behind is duller than ahead: the pinna's shadow, which two
			 * ears alone do not give. */
			if (ahead < 0.0f && dist > 1e-6f) {
				const float behind = (-ahead / dist) * (1.0f - inside);
				cutoff = fminf(cutoff, CUTOFF_TOP + (CUTOFF_BEHIND -
													 CUTOFF_TOP) *
														behind);
			}
		} else if (m->channels == 2) {
			/* Left to right by the sine of its bearing, at equal power. */
			const float theta = (lat + 1.0f) * (PI_F / 4.0f);
			v->t[0][AUDIO_FL] = gain * cosf(theta);
			v->t[0][AUDIO_FR] = gain * sinf(theta);
		} else {
			const float az = dist > 1e-6f ? atan2f(x, ahead) : 0.0f;
			pan_ring(m, az, inside, gain, v->t[0]);
		}
		if (e->doppler > 0.0f && dist > 1e-6f) {
			const float dir[3] = { rel[0] / dist, rel[1] / dist,
								   rel[2] / dist };
			/* Speeds towards each other along the line between: the
			 * listener's towards the source, the source's away. A relative
			 * source moves with the listener, whose own speed is then
			 * none of its. */
			const float lim = DOPPLER_SPEED_FRACTION * e->speed / e->doppler;
			const float vl =
				clampf(p->relative ? 0.0f : dot3(e->vel, dir), -lim, lim);
			const float vs = clampf(dot3(vel, dir), -lim, lim);
			const float shift = (e->speed + e->doppler * vl) /
								(e->speed + e->doppler * vs);
			ratio *= (double)clampf(shift, 1.0f / DOPPLER_SHIFT_MAX,
									DOPPLER_SHIFT_MAX);
		}
	}
	/* One channel asked for: each of the voice's the same into both, at
	 * the power it had over the two. */
	if (m->mono)
		for (uint32_t r = 0; r < 2; r++) {
			const float l = v->t[r][AUDIO_FL], rr = v->t[r][AUDIO_FR];
			const float g = sqrtf(0.5f * (l * l + rr * rr));
			v->t[r][AUDIO_FL] = v->t[r][AUDIO_FR] = g;
		}
	if (m->lfe >= 0 && p->lfe > 0.0f) {
		const float lfe = gain * p->lfe * (two ? 0.5f : 1.0f);
		v->t[0][m->lfe] = lfe;
		if (two)
			v->t[1][m->lfe] = lfe;
	}
	if (ratio > RATIO_MAX)
		ratio = RATIO_MAX;
	v->step = (uint64_t)(ratio * 4294967296.0);
	if (v->step == 0)
		v->step = 1;
	v->level = gain * bus->chain;
	v->send_to = p->reverb * gain * bus->send_chain;
	/* The filter: off at what the rate cannot carry. */
	const bool was = v->filter;
	v->filter = cutoff < CUTOFF_RATE_MOST * m->rate;
	if (v->filter) {
		const float k = 1.41421356f; /* a Q of 1/sqrt(2): no peak */
		const float g = tanf(PI_F * cutoff / m->rate);
		v->fa1 = 1.0f / (1.0f + g * (g + k));
		v->fa2 = g * v->fa1;
		v->fa3 = g * v->fa2;
		if (!was)
			v->ic1[0] = v->ic1[1] = v->ic2[0] = v->ic2[1] = 0.0f;
	}
}

/* Each bus's duck, from its key's peak over the last period, and its
 * chain to the device and to the reverb, from the master up: a parent is
 * numbered below its child, so is done first. */
static void buses_aim(AudioMixer *m, uint32_t frames)
{
	for (uint32_t b = 0; b < m->nbus; b++) {
		m->bus[b].key = m->bus[b].level;
		m->bus[b].level = 0.0f;
	}
	for (uint32_t b = 0; b < m->nbus; b++) {
		Bus *bus = &m->bus[b];
		const FnlAudioBusParams *p = &bus->p;
		if (p->duck_by < m->nbus) {
			const float key = m->bus[p->duck_by].key;
			const float want = key > p->duck_threshold ? p->duck_gain : 1.0f;
			const float time =
				want < bus->duck ? p->duck_attack : p->duck_release;
			const float k =
				time > 0.0f ? 1.0f - expf(-(float)frames / (time * m->rate))
							: 1.0f;
			bus->duck += (want - bus->duck) * k;
		} else {
			bus->duck = 1.0f;
		}
		const float own = p->muted ? 0.0f : p->gain * bus->duck;
		if (b == 0) {
			bus->chain = own;
			bus->send_chain = 1.0f;
		} else {
			bus->chain = own * m->bus[p->parent].chain;
			bus->send_chain = own * m->bus[p->parent].send_chain;
		}
	}
}

/* ---- the audio thread: making samples ---------------------------------- */

/* Up to `n` frames of a buffered sound, resampled into m->src -- one
 * channel where `mean`, else the sound's. The frames made: fewer where the
 * sound ended, `*ended` then set. */
static uint32_t render_buffer(AudioMixer *m, Voice *v, uint32_t from,
							  uint32_t n, bool mean, bool *ended)
{
	const FnlAudioSound *snd = v->sound;
	const float *d = snd->data;
	const uint32_t frames = snd->frames;
	const uint64_t len = (uint64_t)frames << 32;
	const bool loop = v->p.loop;
	uint64_t at = v->at;
	uint32_t i = from;
	for (; i < n; i++) {
		if (at >= len) {
			if (!loop)
				break;
			at %= len;
		}
		const uint32_t k = (uint32_t)(at >> 32);
		uint32_t k1 = k + 1;
		if (k1 >= frames)
			k1 = loop ? 0 : k;
		const float t = (float)(uint32_t)at * (1.0f / 4294967296.0f);
		if (snd->channels == 1) {
			m->src[0][i] = d[k] + (d[k1] - d[k]) * t;
		} else {
			const size_t a = 2 * (size_t)k, b = 2 * (size_t)k1;
			const float l = d[a] + (d[b] - d[a]) * t;
			const float r = d[a + 1] + (d[b + 1] - d[a + 1]) * t;
			if (mean) {
				m->src[0][i] = 0.5f * (l + r);
			} else {
				m->src[0][i] = l;
				m->src[1][i] = r;
			}
		}
		at += v->step;
	}
	v->at = at;
	if (!loop && at >= len)
		*ended = true;
	return i;
}

/* The same from a streamed sound's queue: a frame is made once the one
 * after it is there, for the interpolation, or the sound has ended. An
 * empty queue makes silence for the rest of the block, the voice waiting
 * where it is. */
static uint32_t render_stream(AudioMixer *m, Voice *v, uint32_t from,
							  uint32_t n, bool mean, bool *ended)
{
	FnlAudioSound *snd = v->sound;
	/* `ended` before `written`: a sound seen ended has every frame
	 * written. */
	const bool fin = fnl_atomic_load_bool(&snd->ended);
	const uint64_t w = fnl_atomic_load_u64(&snd->written);
	uint64_t r = fnl_atomic_load_u64(&snd->played);
	uint32_t frac = (uint32_t)v->at;
	const uint32_t cap = snd->frames;
	const float *d = snd->data;
	uint32_t i = from;
	for (; i < n; i++) {
		const uint64_t avail = w - r;
		if (avail == 0 || (avail == 1 && !fin)) {
			if (fin)
				break;
			for (; i < n; i++)
				m->src[0][i] = m->src[1][i] = 0.0f;
			break;
		}
		const uint32_t k = (uint32_t)(r % cap);
		const uint32_t k1 = avail > 1 ? (uint32_t)((r + 1) % cap) : k;
		const float t = (float)frac * (1.0f / 4294967296.0f);
		if (snd->channels == 1) {
			m->src[0][i] = d[k] + (d[k1] - d[k]) * t;
		} else {
			const size_t a = 2 * (size_t)k, b = 2 * (size_t)k1;
			const float l = d[a] + (d[b] - d[a]) * t;
			const float rr = d[a + 1] + (d[b + 1] - d[a + 1]) * t;
			if (mean) {
				m->src[0][i] = 0.5f * (l + rr);
			} else {
				m->src[0][i] = l;
				m->src[1][i] = rr;
			}
		}
		const uint64_t adv = (uint64_t)frac + v->step;
		frac = (uint32_t)adv;
		r += adv >> 32;
		if (r > w)
			r = w;
	}
	/* Published after the reads: the writer may use the room now. */
	fnl_atomic_store_u64(&snd->played, r);
	v->at = frac;
	if (fin && r >= w)
		*ended = true;
	return i;
}

/* `frames` frames of a voice passed over unheard. False where the sound
 * ended. */
static bool voice_skip(Voice *v, uint64_t frames)
{
	if (v->sound->stream) {
		FnlAudioSound *snd = v->sound;
		const bool fin = fnl_atomic_load_bool(&snd->ended);
		const uint64_t w = fnl_atomic_load_u64(&snd->written);
		uint64_t r = fnl_atomic_load_u64(&snd->played);
		uint64_t frac = (uint32_t)v->at;
		while (frames > 0 && r < w) {
			const uint64_t n = frames < SKIP_STRIDE ? frames : SKIP_STRIDE;
			const uint64_t adv = frac + v->step * n;
			frac = (uint32_t)adv;
			r += adv >> 32;
			frames -= n;
		}
		if (r > w)
			r = w;
		fnl_atomic_store_u64(&snd->played, r);
		v->at = frac;
		return !(fin && r >= w);
	}
	const uint64_t len = (uint64_t)v->sound->frames << 32;
	while (frames > 0) {
		const uint64_t n = frames < SKIP_STRIDE ? frames : SKIP_STRIDE;
		v->at += v->step * n;
		frames -= n;
		if (v->at >= len) {
			if (!v->p.loop)
				return false;
			v->at %= len;
		}
	}
	return true;
}

/* A voice's place in its sound, in the sound's frames: a buffered sound's
 * from its 32.32 place, a streamed one's from what it has played. */
static double voice_frames(const Voice *v)
{
	const double frac = (double)(uint32_t)v->at * (1.0 / 4294967296.0);
	if (v->sound->stream)
		return (double)(fnl_atomic_load_u64(&v->sound->played) -
						v->stream_from) +
			   frac;
	return (double)(v->at >> 32) + frac;
}

/* fnl_audio_voice_position()'s figures for voice `i`, behind its sequence:
 * odd while they are written, so a reader that sees it move reads again.
 * `play` 0 is no place to give. */
static void publish(AudioMixer *m, uint32_t i, uint32_t play, double base,
					double step, uint64_t len, double since, uint64_t ns)
{
	Slot *slot = &m->slot[i];
	/* Boehm's seqlock: the odd sequence, then a release fence, so a reader
	 * that sees a figure sees the odd one after it; the figures; a release
	 * fence again, so the even sequence comes after them. The one writer
	 * reads its own sequence. */
	const uint32_t seq = fnl_atomic_load_u32_relaxed(&slot->pub_seq);
	fnl_atomic_store_u32_relaxed(&slot->pub_seq, seq + 1);
	fnl_atomic_fence_release();
	uint64_t u;
	fnl_atomic_store_u32_relaxed(&slot->pub_play, play);
	memcpy(&u, &base, sizeof u);
	fnl_atomic_store_u64_relaxed(&slot->pub_base, u);
	memcpy(&u, &step, sizeof u);
	fnl_atomic_store_u64_relaxed(&slot->pub_step, u);
	fnl_atomic_store_u64_relaxed(&slot->pub_len, len);
	memcpy(&u, &since, sizeof u);
	fnl_atomic_store_u64_relaxed(&slot->pub_since, u);
	fnl_atomic_store_u64_relaxed(&slot->pub_ns, ns);
	fnl_atomic_fence_release();
	fnl_atomic_store_u32_relaxed(&slot->pub_seq, seq + 2);
}

/* A paused period of the stream's, `frames` from stream frame `from`: one
 * run on from the last is the same pause. */
static void pause_note(AudioMixer *m, uint64_t from, uint64_t frames)
{
	if (frames == 0)
		return;
	if (m->pauses > 0) {
		const uint32_t last = (m->pauses - 1) % PAUSES_KEPT;
		if (m->pause_to[last] == from) {
			m->pause_to[last] = from + frames;
			return;
		}
	}
	const uint32_t k = m->pauses % PAUSES_KEPT;
	m->pause_from[k] = from;
	m->pause_to[k] = from + frames;
	m->pauses++;
}

/* The stream frames in [from, to) the stream spent paused, of the pauses
 * kept. */
static uint64_t paused_since(const AudioMixer *m, uint64_t from, uint64_t to)
{
	uint64_t sum = 0;
	const uint32_t n = m->pauses < PAUSES_KEPT ? m->pauses : PAUSES_KEPT;
	for (uint32_t k = 0; k < n; k++) {
		const uint64_t a = m->pause_from[k] > from ? m->pause_from[k] : from;
		const uint64_t b = m->pause_to[k] < to ? m->pause_to[k] : to;
		if (b > a)
			sum += b - a;
	}
	return sum < to - from ? sum : to - from;
}

/* The low-pass filter over `n` frames of `nch` channels, in place. */
static void voice_filter(AudioMixer *m, Voice *v, uint32_t nch, uint32_t n)
{
	const float a1 = v->fa1, a2 = v->fa2, a3 = v->fa3;
	for (uint32_t c = 0; c < nch; c++) {
		float ic1 = v->ic1[c], ic2 = v->ic2[c];
		float *x = m->src[c];
		for (uint32_t i = 0; i < n; i++) {
			const float v3 = x[i] - ic2;
			const float v1 = a1 * ic1 + a2 * v3;
			const float v2 = ic2 + a2 * ic1 + a3 * v3;
			ic1 = 2.0f * v1 - ic1;
			ic2 = 2.0f * v2 - ic2;
			x[i] = v2;
		}
		v->ic1[c] = ic1;
		v->ic2[c] = ic2;
	}
}

/* `n` frames of a voice into `buf`, the device's channels interleaved, by
 * its gains -- or through the head model -- each gliding from where it was
 * to its aim over the period, of which this block starts at `off`. */
static void voice_place(AudioMixer *m, Voice *v, float *buf, uint32_t n,
						uint32_t nch, uint32_t off, float inv)
{
	const uint32_t ch = m->channels;
	const float at = (float)off;
	if (!v->head) {
		for (uint32_t r = 0; r < nch; r++) {
			const float *x = m->src[r];
			for (uint32_t c = 0; c < ch; c++) {
				const float d = (v->t[r][c] - v->g[r][c]) * inv;
				const float base = v->g[r][c] + d * at;
				if (base == 0.0f && d == 0.0f)
					continue;
				for (uint32_t i = 0; i < n; i++)
					buf[(size_t)i * ch + c] += x[i] * (base + d * (float)i);
			}
		}
		return;
	}
	/* The head model: each ear the source's history read at its delay,
	 * through its shadow -- a shelf, (1 + alpha s tau) / (1 + s tau),
	 * by the bilinear transform, its alpha taken at the block's start. */
	const float kt = m->ear.ktau;
	float b0[2], b1[2], a1[2], d0[2], dd[2];
	for (uint32_t e = 0; e < 2; e++) {
		const float alpha =
			v->alpha[e] + (v->alpha_to[e] - v->alpha[e]) * inv * at;
		b0[e] = (1.0f + alpha * kt) / (1.0f + kt);
		b1[e] = (1.0f - alpha * kt) / (1.0f + kt);
		a1[e] = (1.0f - kt) / (1.0f + kt);
		dd[e] = (v->delay_to[e] - v->delay[e]) * inv;
		d0[e] = v->delay[e] + dd[e] * at;
	}
	const float hd = (v->hgain_to - v->hgain) * inv;
	const float h0 = v->hgain + hd * at;
	const float *x = m->src[0];
	float *hist = v->history;
	const uint32_t mask = HISTORY - 1;
	for (uint32_t i = 0; i < n; i++) {
		hist[v->hpos & mask] = x[i];
		const float g = h0 + hd * (float)i;
		for (uint32_t e = 0; e < 2; e++) {
			const float dly = d0[e] + dd[e] * (float)i;
			const uint32_t whole = (uint32_t)dly;
			const float f = dly - (float)whole;
			const uint32_t at_i = v->hpos - whole;
			const float s = hist[at_i & mask] * (1.0f - f) +
							hist[(at_i - 1) & mask] * f;
			const float y = b0[e] * s + b1[e] * v->sx1[e] - a1[e] * v->sy1[e];
			v->sx1[e] = s;
			v->sy1[e] = y;
			buf[(size_t)i * 2 + e] += y * g;
		}
		v->hpos++;
	}
}

/* The reverb over the block's sends, into m->rev_out: the loudest sample
 * it made. */
static float reverb_run(AudioMixer *m, uint32_t n)
{
	float peak = 0.0f;
	for (uint32_t i = 0; i < n; i++) {
		const float in = m->rev_in[i] * REVERB_INPUT;
		float out[2] = { 0.0f, 0.0f };
		for (uint32_t side = 0; side < 2; side++) {
			for (uint32_t k = 0; k < REVERB_COMBS; k++) {
				Comb *c = &m->comb[side][k];
				const float y = c->buf[c->i];
				c->store = y * m->rev_damp2 + c->store * m->rev_damp1;
				if (fabsf(c->store) < DENORMAL)
					c->store = 0.0f;
				c->buf[c->i] = in + c->store * m->rev_feedback;
				c->i = c->i + 1 == c->len ? 0 : c->i + 1;
				out[side] += y;
			}
			for (uint32_t k = 0; k < REVERB_PASSES; k++) {
				Pass *p = &m->pass[side][k];
				const float b = p->buf[p->i];
				p->buf[p->i] = out[side] + b * 0.5f;
				p->i = p->i + 1 == p->len ? 0 : p->i + 1;
				out[side] = b - out[side];
			}
		}
		m->rev_out[0][i] = out[0] * m->rev_wet1 + out[1] * m->rev_wet2;
		m->rev_out[1][i] = out[1] * m->rev_wet1 + out[0] * m->rev_wet2;
		peak = fmaxf(peak, fmaxf(fabsf(out[0]), fabsf(out[1])));
	}
	return peak;
}

/* The reverb's return into the master: its left on every left speaker
 * but the centre, its right on every right one, at the same power. */
static void reverb_return(AudioMixer *m, float *buf, uint32_t n)
{
	const AudioSpeaker *layout = audio_layout(m->channels);
	const uint32_t ch = m->channels;
	const uint32_t pairs = ch == 8 ? 3 : ch >= 4 ? 2 : 1;
	const float g = 1.0f / sqrtf((float)pairs);
	for (uint32_t c = 0; c < ch; c++) {
		const AudioSpeaker sp = layout[c];
		const int side = sp == AUDIO_FL || sp == AUDIO_BL || sp == AUDIO_SL
							 ? 0
						 : sp == AUDIO_FR || sp == AUDIO_BR || sp == AUDIO_SR
							 ? 1
							 : -1;
		if (side < 0)
			continue;
		const float *r = m->rev_out[side];
		for (uint32_t i = 0; i < n; i++)
			buf[(size_t)i * ch + c] += r[i] * g;
	}
}

/* Bus `b`'s block of `samples`, cleared the first time it is asked for in
 * a block: a bus nothing plays into costs nothing. */
static float *bus_buf(AudioMixer *m, uint32_t b, size_t samples)
{
	Bus *bus = &m->bus[b];
	if (!bus->used) {
		memset(bus->buf, 0, samples * sizeof(float));
		bus->used = true;
	}
	return bus->buf;
}

/* The buses folded, the last first, each into its parent at its gain --
 * the master into `out` -- their peaks taken on the way for the ducks. */
static void buses_fold(AudioMixer *m, float *out, uint32_t n)
{
	const uint32_t ch = m->channels;
	const size_t samples = (size_t)n * ch;
	for (uint32_t b = m->nbus; b-- > 0;) {
		Bus *bus = &m->bus[b];
		const float want = bus->p.muted ? 0.0f : bus->p.gain * bus->duck;
		if (!bus->used) {
			bus->gain = want; /* silence: nothing to glide */
			continue;
		}
		const float *x = bus->buf;
		float peak = bus->level;
		for (size_t j = 0; j < samples; j++)
			peak = fmaxf(peak, fabsf(x[j]));
		bus->level = peak;
		const float d = (want - bus->gain) / (float)n;
		float *dst = b == 0 ? out : bus_buf(m, bus->p.parent, samples);
		for (uint32_t i = 0; i < n; i++) {
			const float g = bus->gain + d * (float)i;
			for (uint32_t c = 0; c < ch; c++)
				dst[(size_t)i * ch + c] += x[(size_t)i * ch + c] * g;
		}
		bus->gain = want;
	}
}

/* Which of two voices ranks first: the higher priority, then the louder. */
static bool ranks_before(const Voice *a, const Voice *b)
{
	if (a->p.priority != b->p.priority)
		return a->p.priority > b->p.priority;
	return a->level > b->level;
}

/* A voice joining the mix, or changing how it is placed: its filters and
 * history emptied, its gains from silence -- or from its aim where it has
 * just started, at its first frame. */
static void voice_enter(Voice *v)
{
	v->ic1[0] = v->ic1[1] = v->ic2[0] = v->ic2[1] = 0.0f;
	v->sx1[0] = v->sx1[1] = v->sy1[0] = v->sy1[1] = 0.0f;
	memset(v->history, 0, HISTORY * sizeof(float));
	memcpy(v->delay, v->delay_to, sizeof v->delay);
	memcpy(v->alpha, v->alpha_to, sizeof v->alpha);
	if (v->fresh) {
		memcpy(v->g, v->t, sizeof v->g);
		v->hgain = v->hgain_to;
		v->send = v->send_to;
	} else {
		memset(v->g, 0, sizeof v->g);
		v->hgain = 0.0f;
		v->send = 0.0f;
	}
}

/* The voices ranked this period, into m->order: those of m->rank that are
 * candidates, in last period's order -- nearly sorted, so the insertion
 * sort is near a pass -- sorted where more play than are mixed; m->rank
 * then the same, the rest after. The count ranked. */
static uint32_t voices_rank(AudioMixer *m)
{
	uint32_t nc = 0, nn = 0;
	for (uint32_t k = 0; k < m->count; k++) {
		const uint32_t i = m->rank[k];
		if (m->voice[i].cand)
			m->order[nc++] = i;
		else
			m->rank[nn++] = i; /* nn <= k: in place */
	}
	if (nc > m->mixed)
		for (uint32_t k = 1; k < nc; k++) {
			const uint32_t x = m->order[k];
			uint32_t j = k;
			while (j > 0 &&
				   ranks_before(&m->voice[x], &m->voice[m->order[j - 1]])) {
				m->order[j] = m->order[j - 1];
				j--;
			}
			m->order[j] = x;
		}
	memmove(m->rank + nc, m->rank, nn * sizeof *m->rank);
	memcpy(m->rank, m->order, nc * sizeof *m->rank);
	return nc;
}

/* One block of `n` frames, `off` into the period, of every voice mixed,
 * into `dst`, the device's channels as floats, over what is there. */
static void mix_block(AudioMixer *m, uint32_t ncand, float *dst, uint32_t n,
					  uint32_t off, float inv)
{
	const size_t samples = (size_t)n * m->channels;
	for (uint32_t b = 0; b < m->nbus; b++)
		m->bus[b].used = false;
	bool sent = false;
	for (uint32_t k = 0; k < ncand; k++) {
		const uint32_t i = m->order[k];
		Voice *v = &m->voice[i];
		if (!v->mix)
			continue;
		const bool mean = v->p.positional;
		const uint32_t nch = mean || v->sound->channels == 1 ? 1u : 2u;
		bool ended = false;
		/* fnl_audio_play_at()'s silence before the frame it begins on. */
		const uint32_t from = v->lead < n ? v->lead : n;
		v->lead -= from;
		for (uint32_t j = 0; j < from; j++)
			m->src[0][j] = m->src[1][j] = 0.0f;
		const uint32_t got = v->sound->stream
								 ? render_stream(m, v, from, n, mean, &ended)
								 : render_buffer(m, v, from, n, mean, &ended);
		if (v->filter)
			voice_filter(m, v, nch, got);
		float *buf = bus_buf(m, v->p.bus < m->nbus ? v->p.bus : 0, samples);
		voice_place(m, v, buf, got, nch, off, inv);
		/* The send, gliding as the gains do. */
		const float sd = (v->send_to - v->send) * inv;
		const float s0 = v->send + sd * (float)off;
		if (m->rev_on && (v->send > 0.0f || v->send_to > 0.0f) && got > 0) {
			if (!sent)
				memset(m->rev_in, 0, n * sizeof(float));
			sent = true;
			m->rev_idle = false;
			for (uint32_t j = 0; j < got; j++) {
				const float x = nch == 1 ? m->src[0][j]
										 : 0.5f * (m->src[0][j] + m->src[1][j]);
				m->rev_in[j] += x * (s0 + sd * (float)j);
			}
		}
		if (ended)
			voice_end(m, i);
	}
	if (m->rev_on && !m->rev_idle) {
		if (!sent)
			memset(m->rev_in, 0, n * sizeof(float));
		const float peak = reverb_run(m, n);
		reverb_return(m, bus_buf(m, 0, samples), n);
		/* Idle once nothing has been sent, and nothing heard of the tail
		 * at -120 dB, for longer than a sound takes through it. */
		if (sent || peak > 1e-6f) {
			m->rev_quiet = 0;
		} else {
			m->rev_quiet += n;
			if (m->rev_quiet >= m->rev_hold)
				m->rev_idle = true;
		}
	}
	buses_fold(m, dst, n);
}

void mixer_run(FnlAudio *s, void *out, uint32_t frames, uint32_t skipped,
			   bool paused)
{
	AudioMixer *m = s->mixer;
	mixer_take(m);
	if (paused) {
		pause_note(m, fnl_atomic_load_u64(&s->frames),
				   (uint64_t)frames + skipped);
		return;
	}
	fnl_atomic_store_u32(&m->period_frames, frames);
	buses_aim(m, frames);
	/* The stream frame this period's first is, past the frames skipped
	 * before it (audio_run() counts both after this), and when it was
	 * mixed, for fnl_audio_play_at() and fnl_audio_voice_position(). */
	const uint64_t first    = fnl_atomic_load_u64(&s->frames) + skipped;
	const uint64_t mixed_ns = (uint64_t)(now_seconds() * 1e9);

	/* Every voice playing, aimed and moved on past the skipped frames. A
	 * voice paused is not, but where it was heard it is mixed one more
	 * period, fading out. */
	for (uint32_t i = 0; i < m->count; i++) {
		Voice *v = &m->voice[i];
		v->mix = false;
		v->cand = false;
		if (!v->sound)
			continue;
		/* A fade nobody hears is no fade. */
		if (v->stopping && (v->p.paused || !v->heard || !out)) {
			voice_end(m, i);
			continue;
		}
		if (v->p.paused && !(v->heard && out)) {
			v->heard = false;
			fnl_atomic_store_bool(&m->slot[i].heard, false);
			publish(m, i, 0, 0.0, 0.0, 0, 0.0, mixed_ns);
			continue;
		}
		/* fnl_audio_play_at()'s, to begin past this period: it waits, and
		 * its place counts up to 0 at the frame it begins on. */
		if (v->waiting && v->start >= first + frames) {
			const double step = (double)v->p.pitch *
								(double)v->sound->rate / (double)m->rate;
			publish(m, i, v->play, -(double)(v->start - first) * step, step,
					0, -(double)(v->start - first), mixed_ns);
			continue;
		}
		voice_aim(m, s, v);
		fnl_atomic_store_u32(&m->slot[i].level, float_bits(v->level));
		/* One begun in this period is silent for its lead; one whose frame
		 * has gone -- the program named a frame already past, or frames
		 * were skipped over it -- joins its sound where it would be had it
		 * begun on time, so voices given one frame stay together. */
		uint64_t pass = skipped;
		if (v->waiting) {
			v->waiting = false;
			if (v->start >= first) {
				v->lead = (uint32_t)(v->start - first);
				pass    = 0;
			} else {
				pass = first - v->start - paused_since(m, v->start, first);
			}
		}
		/* A play at once begins on this period's first frame. */
		if (!v->begun_known) {
			v->begun       = first;
			v->begun_known = true;
		}
		/* Joined mid-sound: from silence, as a voice entering the mix,
		 * not at its aim, which only a first frame may start at. */
		if (pass > 0)
			v->fresh = false;
		if (pass > 0 && !voice_skip(v, pass)) {
			voice_end(m, i);
			continue;
		}
		const double step = (double)v->step * (1.0 / 4294967296.0);
		/* A streamed sound runs on no faster than its queue holds: one
		 * that runs dry this period stands where it ran out, not two
		 * periods on, snapping back. */
		double run_step = step;
		uint64_t len = 0;
		if (v->sound->stream) {
			const uint64_t queued =
				fnl_atomic_load_u64(&v->sound->written) -
				fnl_atomic_load_u64(&v->sound->played);
			if (frames > 0 && run_step > (double)queued / (double)frames)
				run_step = (double)queued / (double)frames;
		} else {
			len = (uint64_t)v->sound->frames | (v->p.loop ? PUB_LOOP : 0);
		}
		publish(m, i, v->play, voice_frames(v) - (double)v->lead * step,
				run_step, len, (double)first - (double)v->begun, mixed_ns);
		v->cand = true;
	}
	const uint32_t ncand = voices_rank(m);
	/* The first `mixed` that can be heard are mixed, with a voice on its
	 * way out -- stopped, paused or outranked -- faded; the rest move on. */
	bool any = false;
	for (uint32_t k = 0; k < ncand; k++) {
		const uint32_t i = m->order[k];
		Voice *v = &m->voice[i];
		const bool want =
			out && !v->p.paused &&
			(v->stopping || (k < m->mixed && v->level >= HEARD_LEAST));
		if (!want && !(v->heard && out)) {
			v->fresh = false;
			v->heard = false;
			fnl_atomic_store_bool(&m->slot[i].heard, false);
			const uint32_t lead = v->lead < frames ? v->lead : frames;
			v->lead = 0;
			if (!voice_skip(v, frames - lead))
				voice_end(m, i);
			continue;
		}
		v->mix = true;
		v->leaving = !want || v->stopping;
		if (v->leaving) {
			memset(v->t, 0, sizeof v->t);
			v->hgain_to = 0.0f;
			v->send_to = 0.0f;
		}
		if (!v->heard || v->head != v->was_head)
			voice_enter(v);
		v->fresh = false;
		any = true;
	}

	if (out && (any || (m->rev_on && !m->rev_idle)) && frames > 0) {
		const uint32_t ch = m->channels;
		const bool f32 = s->info.sample == FNL_AUDIO_F32;
		const float inv = 1.0f / (float)frames;
		for (uint32_t off = 0; off < frames; off += MIX_BLOCK) {
			const uint32_t n =
				frames - off < MIX_BLOCK ? frames - off : MIX_BLOCK;
			const size_t samples = (size_t)n * ch;
			const size_t base = (size_t)off * ch;
			if (f32) {
				mix_block(m, ncand, (float *)out + base, n, off, inv);
				continue;
			}
			/* A 16-bit stream through the mixer's own block: widened,
			 * mixed over, and narrowed again, rounded and held. */
			int16_t *o = (int16_t *)out + base;
			for (size_t j = 0; j < samples; j++)
				m->block[j] = (float)o[j] * (1.0f / 32768.0f);
			mix_block(m, ncand, m->block, n, off, inv);
			for (size_t j = 0; j < samples; j++) {
				/* Rounded, then held: a cast of a float out of range is
				 * undefined. */
				float x = m->block[j] * 32768.0f;
				x += x < 0.0f ? -0.5f : 0.5f;
				o[j] = (int16_t)clampf(x, -32768.0f, 32767.0f);
			}
		}
	}

	for (uint32_t k = 0; k < ncand; k++) {
		const uint32_t i = m->order[k];
		Voice *v = &m->voice[i];
		if (!v->mix || !v->sound)
			continue;
		memcpy(v->g, v->t, sizeof v->g);
		memcpy(v->delay, v->delay_to, sizeof v->delay);
		memcpy(v->alpha, v->alpha_to, sizeof v->alpha);
		v->hgain = v->hgain_to;
		v->send = v->send_to;
		v->was_head = v->head;
		if (v->stopping) {
			voice_end(m, i);
			continue;
		}
		v->heard = !v->leaving;
		fnl_atomic_store_bool(&m->slot[i].heard, v->heard);
	}
}

/* ---- the control side -------------------------------------------------- */

/* A play's hold on its sound given up: the reference, and a streamed
 * sound's claim. */
static void held_drop(FnlAudioSound *sound)
{
	if (sound->stream)
		fnl_atomic_add_u32(&sound->claimed, UINT32_MAX);
	sound_unref(sound);
}

/* The references a voice holds for plays the audio thread can no longer
 * read, given up: one not its latest that it is not reading, or its latest
 * once taken and done with. `taken` is read before `reading`, which the
 * audio thread stores in the other order on taking a play. */
static void reap(AudioMixer *m, uint32_t i) FNL_REQUIRES(m->lock)
{
	Slot *slot = &m->slot[i];
	Control *c = &m->control[i];
	if (c->nheld == 0)
		return;
	const uint32_t taken = fnl_atomic_load_u32(&slot->taken);
	const uint32_t reading = fnl_atomic_load_u32(&slot->reading);
	for (uint32_t k = 0; k < c->nheld;) {
		const uint32_t play = c->held[k].play;
		const bool latest = play == slot->play;
		if (play == reading || (latest && taken != play)) {
			k++;
			continue;
		}
		if (latest) {
			flag_take(&slot->busy);
			slot->sound = NULL;
			flag_give(&slot->busy);
		}
		held_drop(c->held[k].sound);
		c->held[k] = c->held[--c->nheld];
	}
}

static void reap_all(AudioMixer *m) FNL_REQUIRES(m->lock)
{
	for (uint32_t i = 0; i < m->count; i++)
		reap(m, i);
}

/* Whether a voice plays, as last told or as the audio thread plays it. */
static bool voice_busy(AudioMixer *m, uint32_t i) FNL_REQUIRES(m->lock)
{
	const Slot *slot = &m->slot[i];
	if (fnl_atomic_load_u32(&slot->taken) != slot->play)
		return slot->sound != NULL;
	return fnl_atomic_load_u32(&slot->reading) == slot->play;
}

/* A change into a voice's slot: a play of `sound` (NULL to stop) where
 * `play`, and the parameters where `p`. False where the voice holds as many
 * plays as it can, which reap() keeps from happening, or the sound is a
 * streamed one another voice holds. */
static bool post(AudioMixer *m, uint32_t i, bool play, FnlAudioSound *sound,
				 const FnlAudioVoiceParams *p, bool timed, uint64_t start)
	FNL_REQUIRES(m->lock)
{
	Slot *slot = &m->slot[i];
	Control *c = &m->control[i];
	reap(m, i);
	uint32_t n = 0;
	if (play) {
		if (sound && c->nheld >= HELD_MAX)
			return false;
		if (sound && sound->stream &&
			fnl_atomic_add_u32(&sound->claimed, 1) != 0) {
			fnl_atomic_add_u32(&sound->claimed, UINT32_MAX);
			return false;
		}
		n = ++c->next_play;
		if (n == 0)
			n = ++c->next_play;
		if (sound) {
			sound_ref(sound);
			c->held[c->nheld].play = n;
			c->held[c->nheld].sound = sound;
			c->nheld++;
		}
	}
	flag_take(&slot->busy);
	if (play) {
		slot->play = n;
		slot->sound = sound;
		slot->start = start;
		slot->timed = timed;
	}
	if (p)
		slot->params = *p;
	fnl_atomic_add_u32(&slot->posted, 1);
	flag_give(&slot->busy);
	/* A play overtaken before the audio thread took it is let go now. */
	reap(m, i);
	return true;
}

bool fnl_audio_set_listener(FnlAudio *audio, const FnlAudioListener *listener)
{
	FnlAudioListener l;
	if (!audio || !audio->mixer || !listener_read(listener, &l))
		return false;
	AudioMixer *m = audio->mixer;
	fnl_mutex_lock(&m->lock);
	flag_take(&m->ear_busy);
	m->listener = l;
	fnl_atomic_add_u32(&m->ear_posted, 1);
	flag_give(&m->ear_busy);
	fnl_mutex_unlock(&m->lock);
	return true;
}

bool fnl_audio_set_bus(FnlAudio *audio, uint32_t bus,
					   const FnlAudioBusParams *params)
{
	FnlAudioBusParams p;
	if (!audio || !audio->mixer || bus >= audio->mixer->nbus ||
		!bus_read(params, bus, audio->mixer->nbus, &p))
		return false;
	AudioMixer *m = audio->mixer;
	fnl_mutex_lock(&m->lock);
	flag_take(&m->bus_busy);
	m->bus_params[bus] = p;
	fnl_atomic_add_u32(&m->bus_posted, 1);
	flag_give(&m->bus_busy);
	fnl_mutex_unlock(&m->lock);
	return true;
}

bool fnl_audio_set_reverb(FnlAudio *audio, const FnlAudioReverb *reverb)
{
	FnlAudioReverb r;
	if (!audio || !audio->mixer || !reverb_read(reverb, &r))
		return false;
	AudioMixer *m = audio->mixer;
	fnl_mutex_lock(&m->lock);
	flag_take(&m->rev_busy);
	m->reverb = r;
	fnl_atomic_add_u32(&m->rev_posted, 1);
	flag_give(&m->rev_busy);
	fnl_mutex_unlock(&m->lock);
	return true;
}

/* FNL_AUDIO_VOICE_ANY's voice, past the reserved ones: the first silent
 * one; else the first playing nothing that is still fading out, whose fade
 * the play cuts; else the one of lowest priority no higher than
 * `priority`, the quietest among equals; m->count where there is none. */
static uint32_t voice_any(AudioMixer *m, int32_t priority)
	FNL_REQUIRES(m->lock)
{
	uint32_t best = m->count, fading = m->count;
	int32_t best_priority = 0;
	float best_level = 0.0f;
	for (uint32_t i = m->reserved; i < m->count; i++) {
		if (!voice_busy(m, i)) {
			if (fnl_atomic_load_u32(&m->slot[i].reading) == 0)
				return i;
			if (fading == m->count)
				fading = i;
			continue;
		}
		if (fading < m->count)
			continue; /* a free one is had: no play is taken */
		const int32_t pr = m->slot[i].params.priority;
		if (pr > priority)
			continue;
		const float level = bits_float(fnl_atomic_load_u32(&m->slot[i].level));
		if (best == m->count || pr < best_priority ||
			(pr == best_priority && level < best_level)) {
			best = i;
			best_priority = pr;
			best_level = level;
		}
	}
	return fading < m->count ? fading : best;
}

/* fnl_audio_play() and fnl_audio_play_at() alike: `timed` for a play on
 * the stream frame `start`, else at once. */
static bool play_on(FnlAudio *audio, uint32_t voice, FnlAudioSound *sound,
					const FnlAudioVoiceParams *params, bool timed,
					uint64_t start, uint32_t *voice_out);

bool fnl_audio_play(FnlAudio *audio, uint32_t voice, FnlAudioSound *sound,
					const FnlAudioVoiceParams *params, uint32_t *voice_out)
{
	return play_on(audio, voice, sound, params, false, 0, voice_out);
}

bool fnl_audio_play_at(FnlAudio *audio, uint32_t voice, FnlAudioSound *sound,
					   const FnlAudioVoiceParams *params, uint64_t start,
					   uint32_t *voice_out)
{
	return play_on(audio, voice, sound, params, true, start, voice_out);
}

static bool play_on(FnlAudio *audio, uint32_t voice, FnlAudioSound *sound,
					const FnlAudioVoiceParams *params, bool timed,
					uint64_t start, uint32_t *voice_out)
{
	FnlAudioVoiceParams p;
	if (!audio || !audio->mixer || !sound || !params_read(params, &p))
		return false;
	AudioMixer *m = audio->mixer;
	if ((voice != FNL_AUDIO_VOICE_ANY && voice >= m->count) ||
		p.bus >= m->nbus)
		return false;
	fnl_mutex_lock(&m->lock);
	reap_all(m);
	if (voice == FNL_AUDIO_VOICE_ANY)
		voice = voice_any(m, p.priority);
	const bool ok =
		voice < m->count && post(m, voice, true, sound, &p, timed, start);
	fnl_mutex_unlock(&m->lock);
	if (ok && voice_out)
		*voice_out = voice;
	return ok;
}

bool fnl_audio_voice_set(FnlAudio *audio, uint32_t voice,
						 const FnlAudioVoiceParams *params)
{
	FnlAudioVoiceParams p;
	if (!audio || !audio->mixer || voice >= audio->mixer->count || !params ||
		!params_read(params, &p) || p.bus >= audio->mixer->nbus)
		return false;
	AudioMixer *m = audio->mixer;
	fnl_mutex_lock(&m->lock);
	const bool ok = post(m, voice, false, NULL, &p, false, 0);
	fnl_mutex_unlock(&m->lock);
	return ok;
}

void fnl_audio_voice_stop(FnlAudio *audio, uint32_t voice)
{
	if (!audio || !audio->mixer || voice >= audio->mixer->count)
		return;
	AudioMixer *m = audio->mixer;
	fnl_mutex_lock(&m->lock);
	reap(m, voice);
	if (voice_busy(m, voice))
		(void)post(m, voice, true, NULL, NULL, false, 0);
	fnl_mutex_unlock(&m->lock);
}

bool fnl_audio_voice_playing(FnlAudio *audio, uint32_t voice)
{
	if (!audio || !audio->mixer || voice >= audio->mixer->count)
		return false;
	AudioMixer *m = audio->mixer;
	fnl_mutex_lock(&m->lock);
	reap(m, voice);
	const bool busy = voice_busy(m, voice);
	fnl_mutex_unlock(&m->lock);
	return busy;
}

bool fnl_audio_voice_heard(FnlAudio *audio, uint32_t voice)
{
	if (!audio || !audio->mixer || voice >= audio->mixer->count)
		return false;
	return fnl_atomic_load_bool(&audio->mixer->slot[voice].heard);
}

/* The figures publish() left, read while their sequence stood still, run
 * on from when their period was mixed to now less the stream's latency:
 * the frame the ear has now. No further than two periods on, which is a
 * stream paused or a device that stopped calling, not a voice that moved. */
bool fnl_audio_voice_position(FnlAudio *audio, uint32_t voice, double *frames)
{
	if (!audio || !audio->mixer || voice >= audio->mixer->count || !frames)
		return false;
	AudioMixer *m = audio->mixer;
	fnl_mutex_lock(&m->lock);
	reap(m, voice);
	const uint32_t want = m->slot[voice].play;
	const bool busy = voice_busy(m, voice);
	fnl_mutex_unlock(&m->lock);
	if (!busy)
		return false;
	Slot *slot = &m->slot[voice];
	uint32_t play = 0;
	double base = 0.0, step = 0.0;
	uint64_t len = 0, ns = 0;
	double since_first = 0.0;
	for (unsigned tries = 0;; tries++) {
		/* A writer caught mid-publish is a few stores from done, unless
		 * it was preempted -- the null stream's and the watch's threads
		 * are not real-time -- when spinning on would not see it finish. */
		if (tries >= SEQ_SPINS) {
			if (tries >= SEQ_SPINS + SEQ_NAPS)
				return false;
			fnl_sleep_seconds(SEQ_NAP_S);
		}
		/* publish()'s mirror: an acquire fence after the first read of
		 * the sequence, so the figures are the even one's or later, and
		 * another before the second, so a figure of a later publish shows
		 * as a sequence that moved. */
		const uint32_t seq = fnl_atomic_load_u32_relaxed(&slot->pub_seq);
		fnl_atomic_fence_acquire();
		if (seq & 1u)
			continue;
		play = fnl_atomic_load_u32_relaxed(&slot->pub_play);
		uint64_t u = fnl_atomic_load_u64_relaxed(&slot->pub_base);
		memcpy(&base, &u, sizeof base);
		u = fnl_atomic_load_u64_relaxed(&slot->pub_step);
		memcpy(&step, &u, sizeof step);
		len = fnl_atomic_load_u64_relaxed(&slot->pub_len);
		u = fnl_atomic_load_u64_relaxed(&slot->pub_since);
		memcpy(&since_first, &u, sizeof since_first);
		ns = fnl_atomic_load_u64_relaxed(&slot->pub_ns);
		fnl_atomic_fence_acquire();
		if (fnl_atomic_load_u32_relaxed(&slot->pub_seq) == seq)
			break;
	}
	/* Not yet taken by the audio thread, or paused. */
	if (play != want || play == 0)
		return false;
	const double rate  = (double)audio->info.rate;
	const double since = now_seconds() * 1e9 - (double)ns -
						 (double)fnl_atomic_load_u64(&audio->latency_ns);
	double run = since * rate * 1e-9;
	uint32_t period = fnl_atomic_load_u32(&m->period_frames);
	if (period < audio->info.period)
		period = audio->info.period;
	const double most = 2.0 * (double)period;
	if (run > most)
		run = most;
	double at = base + run * step;
	/* Begun, as the ear has it: a place behind 0 is then a loop's last
	 * frames before its seam, or, for a sound that does not loop, the
	 * first frame still on its way. Not begun, it is how far is left. */
	if (since_first + run >= 0.0) {
		const double n = (double)(len & ~PUB_LOOP);
		if ((len & PUB_LOOP) && n > 0.0) {
			at = fmod(at, n);
			if (at < 0.0)
				at += n;
		} else if (at < 0.0) {
			at = 0.0;
		} else if (n > 0.0 && at > n) {
			/* A buffered sound that does not loop ends at its length. */
			at = n;
		}
	}
	*frames = at;
	return true;
}
