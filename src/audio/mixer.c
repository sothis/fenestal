/*
 * SPDX-License-Identifier: MIT
 * SPDX-FileComment: The reverb's tuning figures are Freeverb's, Jezar at
 * Dreampoint's, in the public domain; see THIRD_PARTY_NOTICES.md.
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * fenestal.h *audio voices*: the sounds, the listener, the buses, the
 * rooms, and up to FNL_AUDIO_VOICES_MAX voices mixed into a stream on its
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
 * the buses and the rooms each have a slot of the same kind.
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
 * Neither side walks every voice. The voices are in groups of GROUP, each
 * with two counters: one the control side raises with a change it posts to
 * a voice of the group, the other the audio thread with a change of what it
 * answers for one -- a play taken, a sound let go -- so each side looks
 * only at the groups the other has touched since it last looked. The audio
 * thread keeps the voices playing in a list of its own (`live`).
 *
 * A period on the audio thread (mixer_run()): the changes taken; every
 * voice playing measured -- its step through its sound and how loud it
 * will be heard -- and ranked, the first `mixed` of them aimed -- its gains
 * to each channel, its filter -- and mixed, and the rest moved on unheard;
 * then, a block of
 * MIX_BLOCK frames at a time, each voice mixed resampled, filtered and
 * placed into its bus, its sends to the rooms summed, each room's reverb
 * run, and the buses folded into their parents from the last to the
 * master, ducked and at their gains, the master into the device's buffer,
 * over which the limiter runs. What is silent is not run: a bus nothing
 * plays into is not cleared or folded, and a room's reverb stops once
 * nothing is sent to it and its tail has died away.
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
 * 24x rate ratio, with the Doppler shift -- at most 4x along with it -- held
 * below this. */
#define RATIO_MAX 2048.0
/* What one stride of moving on unheard may add to a place: with RATIO_MAX,
 * 2^11 * 2^32 * 2^20 = 2^63, which a place below 2^62 keeps within 64
 * bits. */
#define SKIP_STRIDE (1u << 20)
#define PITCH_MAX 16.0f
#define DOPPLER_MAX 10.0f
/* The largest coordinate the distance arithmetic sees: squared and summed
 * in float, 1e18 leaves room below FLT_MAX, where a finite position passed
 * would otherwise overflow to an infinity or a NaN. */
#define COORD_MAX 1.0e18f
/* The Doppler factor is held within two octaves either way, and each
 * velocity below the speed of sound, so a source passing through the
 * listener or faster than sound is a sweep and not a pole. */
#define DOPPLER_SHIFT_MAX 4.0f
#define DOPPLER_SPEED_FRACTION 0.9f
#define SPEED_OF_SOUND 343.3f
/* How many plays a voice's control side may hold a reference for: the one
 * the audio thread reads, the one in the slot, and one being posted -- three,
 * and a fourth to spare, so a play is refused (post()) only where the audio
 * thread has answered for none of them in that time. */
#define HELD_MAX 4u
/* The voices a group's counters stand for (the top of this file): the
 * control side's look for a sound to let go and the audio thread's for a
 * change are then a pass over FNL_AUDIO_VOICES_MAX / GROUP counters, not
 * over every voice. */
#define GROUP 64u
#define GROUPS_MAX (FNL_AUDIO_VOICES_MAX / GROUP)
_Static_assert(FNL_AUDIO_VOICES_MAX % GROUP == 0,
			   "the voices are a whole number of groups");
/* What the control side knows of a voice as of its last reap(): playing
 * nothing; playing nothing but still fading out, which a new play would
 * cut; or playing. */
enum { VOICE_IDLE = 0, VOICE_FADING = 1, VOICE_BUSY = 2 };
/* A handle (fenestal.h *audio voices*): the voice's number in its low
 * VOICE_BITS, and above them what GEN_MASK leaves of its play's number, the
 * generation. A play number whose generation is 0 or GEN_MASK is never issued,
 * so a bare number is told from a handle and FNL_AUDIO_VOICE_ANY from both. */
#define VOICE_BITS 12u
#define GEN_MASK 0xfffffu
_Static_assert(FNL_AUDIO_VOICES_MAX == 1u << VOICE_BITS,
			   "a handle's number is the voices' every number");
_Static_assert(FNL_AUDIO_VOICE_INDEX(UINT32_MAX) == FNL_AUDIO_VOICES_MAX - 1,
			   "FNL_AUDIO_VOICE_INDEX() is VOICE_BITS wide");
/* A voice heard in the last period ranks as this much louder, 2 dB: two
 * sources about as loud as each other then do not change places each
 * period, each a fade out and a fade in. */
#define HEARD_FAVOUR 1.2589254f
/* The limiter: the peak it holds the output to, and the seconds its gain
 * takes to come back by 1/e of the way. */
#define LIMIT_CEILING 1.0f
#define LIMIT_RELEASE_S 0.1f
/* A published length (Slot::pub_len): the end the place runs to, in the
 * sound's frames; where it loops, PUB_LOOP set and the loop's start above
 * the end; PUB_WRAPPED once it has come round the loop at least once, so
 * a place behind the loop's start is its tail and not the intro. */
#define PUB_LOOP (UINT64_C(1) << 63)
#define PUB_WRAPPED (UINT64_C(1) << 62)
#define PUB_FRAMES 0x7fffffffu
#define PUB_FROM_SHIFT 31u
_Static_assert(SOUND_FRAMES_MAX <= PUB_FRAMES,
			   "a sound's every frame fits a published length");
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
/* What a room takes as a send: past it, a sample is not one (reverb_run()). */
#define REVERB_IN_MOST 1.0e6f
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
	/* The samples' format, as given and as kept: 16-bit ones are read as
	 * they are mixed, in half the memory. */
	FnlAudioSample sample;
	uint32_t max_voices; /* FnlAudioSoundDesc::max_voices */
	/* A streamed sound's: whether a voice holds it (one at a time), the
	 * frames written and played, all time, and whether more will come. */
	FnlAtomicU32 claimed;
	FnlAtomicU64 written;
	FnlAtomicU64 played;
	FnlAtomicBool ended;
	/* frames * channels interleaved, in `sample`'s format, after the struct
	 * in the same block. */
	void *data;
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
	/* fnl_audio_voice_seek()'s place, 32.32 in the sound's frames, and
	 * fnl_audio_voice_fade_out()'s seconds, each for the play its `_play`
	 * names, 0 for none: cleared by the audio thread as it takes them, and
	 * read by it alone. */
	uint32_t seek_play;
	uint64_t seek_at;
	uint32_t fade_play;
	float fade_s;
	/* The seconds the gain and the pitch glide over, each of the change that
	 * moved it: a later change that leaves it as it was may come before the
	 * audio thread has taken the first. And a play's own two, which a change
	 * in the same period glides from. */
	float gain_glide, pitch_glide;
	float play_gain, play_pitch;
	/* The audio thread's answers: the play it took last, the play whose
	 * sound it may still read (0 for none), and whether it was mixed. */
	FnlAtomicU32 taken;
	FnlAtomicU32 reading;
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
	/* The latest play was FNL_AUDIO_VOICE_ANY's: counted against its
	 * sound's max_voices. */
	bool by_any;
} Control;

/* A low-pass filter of a voice's, a state-variable one (Simper's, which
 * keeps steady as the cutoff moves): its coefficients, each channel's two
 * states, and how much of what goes through it is the filter's, reached and
 * aimed at -- one that comes on or goes off is mixed in or out over the
 * period, so neither is a step. `starts`: come on, and not yet run. */
typedef struct {
	float a[3];
	float s1[2], s2[2];
	float wet, wet_to;
	bool starts;
} Lowpass;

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
	/* A buffered sound's loop, 32.32, as the params name it and the sound
	 * holds it: from loop_from up to loop_to, which is above it; and
	 * whether the place has come round it. */
	uint64_t loop_from, loop_to;
	bool wrapped;
	bool stopping; /* fading out over this period */
	bool fresh;    /* started, and not yet mixed */
	bool sought;   /* moved to a place of its own, */
	bool resumed;  /* or paused till now: and not yet mixed */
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
	bool mean;     /* as the mean of its channels, this period */
	bool was_mean; /* and at the last one's end */
	bool listed;   /* in AudioMixer::live */
	bool top;      /* among the first `mixed`, while they are ranked */
	/* What the voice plays at, gliding: its gain and pitch towards the
	 * params', and its envelope -- fade_in's from 0, fade_out's to 0 --
	 * each over the frames left, moved on as a period is measured. A
	 * voice whose envelope has reached 0 by fade_out (`env_stop`) stops. */
	float vgain, vgain_to;
	uint32_t vgain_left;
	float vpitch, vpitch_to;
	uint32_t vpitch_left;
	float env, env_to;
	uint32_t env_left;
	bool env_stop;
	/* This period's measure (voice_measure()): the step, how loud with
	 * and without its buses, and a positional voice's place from the
	 * listener -- along its right, ahead, and how far -- which voice_aim()
	 * places it by. */
	uint64_t step;
	float level;
	float gain;
	float x, ahead, dist;
	/* This period's aim: the two sends -- the voice's own and its bus's --
	 * reached and aimed at, and the room each is to; the gains from each of
	 * its channels to each of the device's, reached (g) and aimed at (t);
	 * and the bus they are for. */
	float send[2], send_to[2];
	uint32_t send_room[2];
	float g[2][AUDIO_CHANNELS_MAX];
	float t[2][AUDIO_CHANNELS_MAX];
	uint32_t bus;
	/* The low-pass filters: the first on all of the voice, the second on
	 * its direct sound alone, after the sends are taken. */
	Lowpass lp[2];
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

/* A room: its reverb, Freeverb, as the audio thread runs it -- on; idle,
 * nothing sent and its tail died away, and not run; the frames it has been
 * silent for; Freeverb's figures, its return's reached and aimed at, and its
 * filters, in the mixer's memory -- and this block's sends to it, `sent`
 * once written. */
typedef struct {
	bool on;
	bool idle;
	uint32_t quiet;
	float feedback, damp1, damp2;
	float wet1, wet2, wet1_to, wet2_to;
	Comb comb[2][REVERB_COMBS];
	Pass pass[2][REVERB_PASSES];
	float *memory;
	bool sent;
	float in[MIX_BLOCK];
} Room;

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
	float sx, sy; /* its bearing's sine and cosine, fixed for the layout */
} Speaker;

struct AudioMixer {
	uint32_t count, mixed, nbus, nrooms, channels;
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
	/* Under lock, a byte and a word a voice so that a look for one to take
	 * reads a few cache lines: what reap() last found (VOICE_IDLE and the
	 * rest), and the priority last posted. */
	uint8_t *state;
	int32_t *priority;
	/* Under lock: the sound a voice plays where FNL_AUDIO_VOICE_ANY gave it
	 * the play and reap() last found it playing, else NULL -- what a
	 * sound's max_voices is counted from. */
	FnlAudioSound **sound_of;
	/* How loud each voice was last measured, a float's bits: the audio
	 * thread's, which the control side takes the quietest by. */
	FnlAtomicU32 *level;
	/* The groups' counters (the top of this file): the control side's
	 * changes posted and the audio thread's answers, each raised by the
	 * one side, and what the other last took of them. */
	FnlAtomicU32 grp_posted[GROUPS_MAX];
	FnlAtomicU32 grp_answered[GROUPS_MAX];
	uint32_t grp_reaped[GROUPS_MAX]; /* under lock */
	uint32_t grp_taken[GROUPS_MAX];  /* the audio thread's */
	Slot *slot;
	FnlAtomicU32 ear_busy;
	FnlAtomicU32 ear_posted;
	FnlAudioListener listener; /* under ear_busy */
	FnlAtomicU32 bus_busy;
	FnlAtomicU32 bus_posted;
	FnlAudioBusParams *bus_params; /* under bus_busy */
	FnlAtomicU32 rev_busy;
	FnlAtomicU32 rev_posted;
	FnlAudioReverb reverb[FNL_AUDIO_ROOMS_MAX]; /* under rev_busy */

	/* The audio thread's. */
	/* Whether this stream pause's voices have been marked unheard and
	 * paused, once per pause. */
	bool pause_cleared;
	/* The stream's last pauses, as stream frames [from, to): a voice joining
	 * from a frame already past skips the frames since less those, in which
	 * the voices playing stood still. Older pauses than these are
	 * forgotten, and a join from before them runs that much ahead. */
	uint64_t pause_from[PAUSES_KEPT], pause_to[PAUSES_KEPT];
	uint32_t pauses;
	Voice *voice;
	/* The voices with a sound, in no order: only these are looked at in a
	 * period, a voice joining as its play is taken and leaving at the end
	 * of the period its sound ended in. */
	uint32_t *live;
	uint32_t nlive;
	/* The voices ranked this period, the first `mixed` first; and the
	 * selection that finds those, `mixed` long. */
	uint32_t *order;
	uint32_t *heap;
	Bus *bus;
	uint32_t ear_seen, bus_seen, rev_seen;
	Ear ear;
	/* The layout's speakers but the LFE, by bearing, for the pan between
	 * two; and the LFE's channel, or -1. */
	Speaker ring[AUDIO_CHANNELS_MAX];
	uint32_t nring;
	int lfe;
	/* The rooms; how many silent frames make one idle; the floats of
	 * memory each takes, and the memory they share. */
	Room room[FNL_AUDIO_ROOMS_MAX];
	uint32_t rev_hold;
	size_t rev_floats;
	float *rev_memory;
	/* The limiter: on; its gain, reached; and its release, the factor on
	 * what the gain is below 1 that a frame leaves. */
	bool limit;
	float lim_gain;
	float lim_release;
	/* A block's working buffers. */
	float src[2][MIX_BLOCK];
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

/* The bytes of one sample of `sample`'s format. */
static size_t sample_size(FnlAudioSample sample)
{
	return sample == FNL_AUDIO_F32 ? sizeof(float) : sizeof(int16_t);
}

/* Sample `k` of a sound's samples as a float: `f` where they are floats
 * (`fl`), else `h`, the same memory as 16-bit ones. The format is a flag and
 * not a null `f`: a pointer tested for null reads to the analyzer as one
 * that may be, and `h` with it. A branch the mixer's loops take the same
 * way every sample, which costs less than a loop for each format, and less
 * than a sound kept as floats costs in memory. */
static inline float sample_at(bool fl, const float *f, const int16_t *h,
							  size_t k)
{
	return fl ? f[k] : (float)h[k] * (1.0f / 32768.0f);
}

/* The most a sample of a sound may be, 18 dB over full scale: a decoder's own
 * overshoot is a little past 1, and what is far past it would come through
 * the limiter at full scale however low its voice and its bus are set. */
#define SAMPLE_MOST 8.0f

/* A sound's floats as the mixer may meet them. They are often a downloaded
 * file's, whose format holds any bit pattern: no number, or an infinity, is
 * silence, and so is a denormal, which would cost the audio thread a hundred
 * times what a sample does. On the program's thread, once, where the samples
 * are copied. */
static void samples_settle(FnlAudioSample sample, void *data, size_t n)
{
	if (sample != FNL_AUDIO_F32)
		return;
	float *f = data;
	for (size_t i = 0; i < n; i++) {
		const float a = fabsf(f[i]);
		if (!(a >= DENORMAL && a <= FLT_MAX))
			f[i] = 0.0f;
		else if (a > SAMPLE_MOST)
			f[i] = f[i] < 0.0f ? -SAMPLE_MOST : SAMPLE_MOST;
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
	if (!AUDIO_SIZE_OK(FnlAudioSoundDesc, max_voices, desc->size))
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
	FnlAudioSound *s = calloc(1, sizeof *s + samples * sample_size(d.sample));
	if (!s)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"out of memory for a sound of %u frames", d.frames);
	fnl_atomic_store_u32(&s->refs, 1);
	s->rate = rate;
	s->channels = channels;
	s->frames = d.frames;
	s->stream = d.stream;
	s->sample = d.sample;
	s->max_voices = d.max_voices;
	s->data = s + 1;
	if (!d.stream) {
		memcpy(s->data, d.data, samples * sample_size(d.sample));
		samples_settle(d.sample, s->data, samples);
	}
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
	const size_t frame = sample_size(sound->sample) * sound->channels;
	/* In two runs where the queue wraps. */
	const uint32_t at = (uint32_t)(w % sound->frames);
	const uint32_t first = n < sound->frames - at ? n : sound->frames - at;
	unsigned char *q = sound->data;
	if (first > 0) {
		unsigned char *to = q + (size_t)at * frame;
		memcpy(to, data, (size_t)first * frame);
		samples_settle(sound->sample, to, (size_t)first * sound->channels);
	}
	if (n > first) {
		memcpy(q, (const unsigned char *)data + (size_t)first * frame,
			   (size_t)(n - first) * frame);
		samples_settle(sound->sample, q,
					   (size_t)(n - first) * sound->channels);
	}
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

static void voice_defaults(FnlAudioVoiceParams *out)
{
	memset(out, 0, sizeof *out);
	out->size = sizeof *out;
	out->gain = 1.0f;
	out->pitch = 1.0f;
	out->distance = FNL_AUDIO_DISTANCE_INVERSE;
	out->ref_distance = 1.0f;
	out->rolloff = 1.0f;
	out->cone_inner = 360.0f;
	out->cone_outer = 360.0f;
	out->direct_gain = 1.0f;
}

static void listener_defaults(FnlAudioListener *out)
{
	memset(out, 0, sizeof *out);
	out->size = sizeof *out;
	out->forward.z = -1.0f;
	out->up.y = 1.0f;
	out->gain = 1.0f;
}

static void bus_defaults(FnlAudioBusParams *out)
{
	memset(out, 0, sizeof *out);
	out->size = sizeof *out;
	out->gain = 1.0f;
	out->duck_by = FNL_AUDIO_BUS_NONE;
	out->duck_gain = 0.25f;
	out->duck_threshold = 0.05f;
	out->duck_attack = 0.01f;
	out->duck_release = 0.3f;
}

static void reverb_defaults(FnlAudioReverb *out)
{
	memset(out, 0, sizeof *out);
	out->size = sizeof *out;
	out->gain = 1.0f;
	out->room = 0.5f;
	out->damping = 0.5f;
	out->width = 1.0f;
}

/* `full`, `n` bytes of the library's struct, into `out` as far as the `size`
 * the caller set, with `size` then what was written: as fnl_pad_state()
 * fills. Never this library's own sizeof alone, which grows in a later 1.y
 * and would write past an older caller's struct. Nothing where `size` cannot
 * even hold itself. Each struct opens with its size_t `size`. */
static void defaults_out(void *out, void *full, size_t n)
{
	size_t want;
	memcpy(&want, out, sizeof want);
	if (want < sizeof want)
		return;
	if (want < n)
		n = want;
	memcpy(full, &n, sizeof n);
	memcpy(out, full, n);
}

void fnl_audio_voice_defaults(FnlAudioVoiceParams *out)
{
	if (!out)
		return;
	FnlAudioVoiceParams d;
	voice_defaults(&d);
	defaults_out(out, &d, sizeof d);
}

void fnl_audio_listener_defaults(FnlAudioListener *out)
{
	if (!out)
		return;
	FnlAudioListener d;
	listener_defaults(&d);
	defaults_out(out, &d, sizeof d);
}

void fnl_audio_bus_defaults(FnlAudioBusParams *out)
{
	if (!out)
		return;
	FnlAudioBusParams d;
	bus_defaults(&d);
	defaults_out(out, &d, sizeof d);
}

void fnl_audio_reverb_defaults(FnlAudioReverb *out)
{
	if (!out)
		return;
	FnlAudioReverb d;
	reverb_defaults(&d);
	defaults_out(out, &d, sizeof d);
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
	voice_defaults(out);
	if (!in)
		return true;
	if (!AUDIO_SIZE_OK(FnlAudioVoiceParams, room, in->size))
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
		   at_least_0(p->lfe) &&
		   (p->loop_end == 0 || p->loop_start < p->loop_end) &&
		   at_least_0(p->glide) && at_least_0(p->fade_in) &&
		   finite3(p->direction) && between(p->cone_inner, 0.0f, 360.0f) &&
		   between(p->cone_outer, p->cone_inner, 360.0f) &&
		   between(p->cone_outer_gain, 0.0f, 1.0f) &&
		   between(p->spread, 0.0f, 1.0f) && at_least_0(p->direct_gain) &&
		   at_least_0(p->direct_lowpass);
}

static bool listener_read(const FnlAudioListener *in, FnlAudioListener *out)
{
	listener_defaults(out);
	if (!in || !AUDIO_SIZE_OK(FnlAudioListener, head_radius, in->size))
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
					 uint32_t nrooms, FnlAudioBusParams *out)
{
	bus_defaults(out);
	if (!in || !AUDIO_SIZE_OK(FnlAudioBusParams, room, in->size))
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
		   at_least_0(p->duck_release) && between(p->reverb, 0.0f, 1.0f) &&
		   p->room < nrooms;
}

static bool reverb_read(const FnlAudioReverb *in, FnlAudioReverb *out)
{
	reverb_defaults(out);
	if (!in || !AUDIO_SIZE_OK(FnlAudioReverb, width, in->size))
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

/* `peak`, or the size of `x` where that is more; a NaN is not. For a loop
 * over samples: fmaxf() is a call into libm on x86-64. */
static inline float peak_of(float peak, float x)
{
	const float v = fabsf(x);
	return v > peak ? v : peak;
}

/* ---- the listener, the reverb, the layout ------------------------------ */

static void ear_from(Ear *e, const FnlAudioListener *l, float rate)
{
	vec_in(e->pos, l->position);
	vec_in(e->vel, l->velocity);
	for (uint32_t k = 0; k < 3; k++)
		e->vel[k] = clampf(e->vel[k], -COORD_MAX, COORD_MAX);
	e->gain = l->gain;
	e->doppler = l->doppler;
	e->speed = l->speed_of_sound > 0.0f ? l->speed_of_sound : SPEED_OF_SOUND;
	e->hrtf = l->hrtf;
	const float radius = l->head_radius > 0.0f ? l->head_radius : HEAD_RADIUS;
	/* Brown and Duda's shelf has tau = a / 2c, and the bilinear transform's
	 * K is 2 rate tau: the rate by the radius over the speed of sound. Both
	 * held finite for a radius or a speed at the ends of float. */
	double hs = (double)radius / (double)e->speed;
	if (hs > 1.0e6)
		hs = 1.0e6;
	double kt = (double)rate * hs;
	if (kt > 1.0e6)
		kt = 1.0e6;
	e->head_s = (float)hs;
	e->ktau = (float)kt;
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

/* A room's return at its aim: at a period's end, and where nothing is heard
 * of it yet. */
static void reverb_there(Room *room)
{
	room->wet1 = room->wet1_to;
	room->wet2 = room->wet2_to;
}

/* A room's Freeverb figures from the program's. A room that comes on is at
 * its return from the first. */
static void reverb_from(Room *room, const FnlAudioReverb *r)
{
	const bool was = room->on;
	room->on = r->gain > 0.0f;
	room->feedback = r->room * REVERB_ROOM_SCALE + REVERB_ROOM_OFFSET;
	room->damp1 = r->damping * REVERB_DAMP_SCALE;
	room->damp2 = 1.0f - room->damp1;
	const float wet = r->gain * REVERB_RETURN;
	room->wet1_to = wet * (r->width * 0.5f + 0.5f);
	room->wet2_to = wet * ((1.0f - r->width) * 0.5f);
	if (!was)
		reverb_there(room);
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
		const float az =
			speaker_degrees(layout[c], m->channels) * (PI_F / 180.0f);
		const Speaker sp = { c, az, sinf(az), cosf(az) };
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
	free(m->state);
	free(m->priority);
	free(m->sound_of);
	free(m->level);
	free(m->slot);
	free(m->voice);
	free(m->live);
	free(m->order);
	free(m->heap);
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
				  uint32_t buses, uint32_t reserved, uint32_t rooms,
				  bool limit)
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
	m->nrooms = rooms;
	m->channels = s->device_channels;
	m->rate = (float)s->info.rate;
	m->mono = s->info.channels == 1;
	m->limit = limit;
	m->lim_gain = 1.0f;
	m->lim_release = expf(-1.0f / (LIMIT_RELEASE_S * m->rate));
	m->control = calloc(voices, sizeof *m->control);
	m->state = calloc(voices, sizeof *m->state);
	m->priority = calloc(voices, sizeof *m->priority);
	m->sound_of = calloc(voices, sizeof *m->sound_of);
	m->level = calloc(voices, sizeof *m->level);
	m->slot = calloc(voices, sizeof *m->slot);
	m->voice = calloc(voices, sizeof *m->voice);
	m->live = calloc(voices, sizeof *m->live);
	m->order = calloc(voices, sizeof *m->order);
	m->heap = calloc(mixed, sizeof *m->heap);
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
	m->rev_memory = calloc(rev_floats * rooms, sizeof(float));
	/* Each block is freed through its first owner. */
	if (m->voice)
		m->voice[0].history = history;
	else
		free(history);
	if (m->bus)
		m->bus[0].buf = bufs;
	else
		free(bufs);
	if (!m->control || !m->state || !m->priority || !m->sound_of ||
		!m->level || !m->slot || !m->voice || !m->live || !m->order ||
		!m->heap || !m->bus || !m->bus_params || !history || !bufs ||
		!m->rev_memory) {
		mixer_destroy(s);
		return false;
	}
	for (uint32_t i = 0; i < voices; i++) {
		voice_defaults(&m->slot[i].params);
		m->voice[i].history = history + (size_t)i * HISTORY;
	}
	for (uint32_t b = 0; b < buses; b++) {
		bus_defaults(&m->bus_params[b]);
		m->bus[b].p = m->bus_params[b];
		m->bus[b].gain = 1.0f;
		m->bus[b].duck = 1.0f;
		m->bus[b].buf = bufs + (size_t)b * MIX_BLOCK * m->channels;
	}
	m->rev_floats = rev_floats;
	float *mem = m->rev_memory;
	for (uint32_t r = 0; r < rooms; r++) {
		Room *room = &m->room[r];
		room->memory = mem;
		for (uint32_t side = 0; side < 2; side++) {
			/* A sound sent is out of a side within its longest comb and
			 * its all-passes' sum: silence for twice that is the tail
			 * gone. */
			uint32_t comb_most = 0, pass_sum = 0;
			for (uint32_t k = 0; k < REVERB_COMBS; k++) {
				Comb *c = &room->comb[side][k];
				c->len = reverb_length(COMB_LENGTH[k], side, m->rate);
				c->buf = mem;
				mem += c->len;
				comb_most = c->len > comb_most ? c->len : comb_most;
			}
			for (uint32_t k = 0; k < REVERB_PASSES; k++) {
				Pass *p = &room->pass[side][k];
				p->len = reverb_length(PASS_LENGTH[k], side, m->rate);
				p->buf = mem;
				mem += p->len;
				pass_sum += p->len;
			}
			const uint32_t hold = 2 * (comb_most + pass_sum);
			m->rev_hold = hold > m->rev_hold ? hold : m->rev_hold;
		}
		room->idle = true;
		reverb_defaults(&m->reverb[r]);
		reverb_from(room, &m->reverb[r]);
	}
	listener_defaults(&m->listener);
	ear_from(&m->ear, &m->listener, m->rate);
	layout_from(m);
	return true;
}

/* ---- the audio thread: taking changes ---------------------------------- */

/* A room's memory emptied, and its reverb idle until something is sent to
 * it. */
static void reverb_clear(AudioMixer *m, Room *room)
{
	memset(room->memory, 0, m->rev_floats * sizeof(float));
	for (uint32_t side = 0; side < 2; side++)
		for (uint32_t k = 0; k < REVERB_COMBS; k++)
			room->comb[side][k].store = 0.0f;
	room->idle = true;
	room->quiet = 0;
}

/* Seconds as frames of the stream, held below what 32 bits count. */
static uint32_t frames_of(const AudioMixer *m, float seconds)
{
	const double f = (double)seconds * (double)m->rate;
	return f < 4e9 ? (uint32_t)f : 4000000000u;
}

/* A buffered sound's loop, as the params name it, held within the sound:
 * an end past it is its end, and a start not below the end its first
 * frame. */
static void voice_loop(Voice *v)
{
	if (!v->sound || v->sound->stream)
		return;
	const uint32_t frames = v->sound->frames;
	const uint32_t end =
		v->p.loop_end && v->p.loop_end < frames ? v->p.loop_end : frames;
	const uint32_t from = v->p.loop_start < end ? v->p.loop_start : 0;
	v->loop_from = (uint64_t)from << 32;
	v->loop_to = (uint64_t)end << 32;
}

/* A voice's parameters taken from its slot: for a new play, its gain and
 * pitch as they are and its fade in begun; then a gain or pitch that moved
 * glides to where it is now, over the `glide` of the change that moved it,
 * and one that did not keeps any glide under way. */
static void voice_params(AudioMixer *m, Voice *v, const Slot *slot, bool play)
{
	const FnlAudioVoiceParams *np = &slot->params;
	if (play) {
		v->vgain = v->vgain_to = slot->play_gain;
		v->vpitch = v->vpitch_to = slot->play_pitch;
		v->vgain_left = v->vpitch_left = 0;
		v->env_to = 1.0f;
		v->env_left = frames_of(m, np->fade_in);
		v->env = v->env_left ? 0.0f : 1.0f;
		v->env_stop = false;
	}
	if (np->gain != (play ? slot->play_gain : v->p.gain)) {
		v->vgain_to = np->gain;
		v->vgain_left = frames_of(m, slot->gain_glide);
	}
	if (np->pitch != (play ? slot->play_pitch : v->p.pitch)) {
		v->vpitch_to = np->pitch;
		v->vpitch_left = frames_of(m, slot->pitch_glide);
	}
	if (v->p.paused)
		v->resumed = true;
	v->p = *np;
	voice_loop(v);
}

/* Voice `i`'s change, where its flag is free: false where it is held, for
 * the next period. */
static bool voice_take(AudioMixer *m, uint32_t i)
{
	Slot *slot = &m->slot[i];
	Voice *v = &m->voice[i];
	if (!flag_try(&slot->busy))
		return false;
	v->seen = fnl_atomic_load_u32(&slot->posted);
	bool play = false;
	if (slot->play != v->play) {
		v->play = slot->play;
		if (slot->sound) {
			/* A cut: the sound before is not read again from here. */
			play = true;
			v->sound = slot->sound;
			/* A streamed sound may have been played before, by this
			 * voice or another: its place is this play's, from 0. */
			v->stream_from =
				v->sound->stream
					? fnl_atomic_load_u64(&v->sound->played)
					: 0;
			const uint32_t off =
				v->sound->stream ? 0
				: slot->params.offset < SOUND_FRAMES_MAX
					? slot->params.offset
					: SOUND_FRAMES_MAX;
			v->at = (uint64_t)off << 32;
			v->wrapped = false;
			v->stopping = false;
			v->start = slot->start;
			v->waiting = slot->timed;
			v->lead = 0;
			/* A play at once is placed by the period that takes it;
			 * a timed one is on its frame already. */
			v->begun = slot->start;
			v->begun_known = slot->timed;
			/* A new sound enters afresh: the mix gives it its first aim
			 * (a cut not faded) or fades it in from silence (an offset or
			 * a fade), and its filters and head history start empty. A
			 * timed play likewise is unheard until its frame, so a stop or
			 * pause in the wait ends it at once. */
			v->heard = false;
			fnl_atomic_store_bool(&slot->heard, false);
			/* The loudest until it is measured, which a paused stream puts
			 * off (level_to_take()); one that starts paused is no louder
			 * than what it cut. */
			if (!slot->params.paused)
				fnl_atomic_store_u32_relaxed(&m->level[i],
											 float_bits(FLT_MAX));
			fnl_atomic_store_u32(&slot->reading, v->play);
			if (!v->listed) {
				v->listed = true;
				m->live[m->nlive++] = i;
			}
		} else if (v->sound) {
			v->stopping = true;
		}
	}
	voice_params(m, v, slot, play);
	/* At its aim from its first frame only where it starts there, at its
	 * gain: one starting part way, or fading in, starts from silence. */
	if (play)
		v->fresh = v->at == 0 && v->env == 1.0f;
	if (slot->seek_play != 0) {
		if (slot->seek_play == v->play && v->sound && !v->sound->stream) {
			v->at = slot->seek_at;
			v->wrapped = false;
			v->fresh = false;
			v->sought = true;
			/* Heard from its new place as a voice entering the mix. */
			if (v->heard) {
				v->heard = false;
				fnl_atomic_store_bool(&slot->heard, false);
			}
		}
		slot->seek_play = 0;
	}
	if (slot->fade_play != 0) {
		if (slot->fade_play == v->play && v->sound) {
			v->env_to = 0.0f;
			v->env_left = frames_of(m, slot->fade_s);
			v->env_stop = true;
			if (v->env_left == 0)
				v->stopping = true;
		}
		slot->fade_play = 0;
	}
	fnl_atomic_store_u32(&slot->taken, v->play);
	flag_give(&slot->busy);
	return true;
}

/* What the program told the voices, the listener, the buses and the rooms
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
		/* One count for both loops: the second reads what the first wrote. */
		const uint32_t nrooms = m->nrooms;
		bool was[FNL_AUDIO_ROOMS_MAX];
		for (uint32_t r = 0; r < nrooms; r++) {
			was[r] = m->room[r].on;
			reverb_from(&m->room[r], &m->reverb[r]);
		}
		flag_give(&m->rev_busy);
		/* Turned on again: from silence, not from the tail it was cut at.
		 * A memset of the order of 100 KiB, once. */
		for (uint32_t r = 0; r < nrooms; r++)
			if (m->room[r].on && !was[r] && !m->room[r].idle)
				reverb_clear(m, &m->room[r]);
	}
	if (fnl_atomic_load_u32(&m->bus_posted) != m->bus_seen &&
		flag_try(&m->bus_busy)) {
		m->bus_seen = fnl_atomic_load_u32(&m->bus_posted);
		for (uint32_t b = 0; b < m->nbus; b++)
			m->bus[b].p = m->bus_params[b];
		flag_give(&m->bus_busy);
	}
	/* A group's count read before its voices: a change posted after the
	 * read raises it past what is kept, and is looked for next period. So
	 * is one whose flag was held. */
	for (uint32_t g = 0; g * GROUP < m->count; g++) {
		const uint32_t posted = fnl_atomic_load_u32(&m->grp_posted[g]);
		if (posted == m->grp_taken[g])
			continue;
		const uint32_t end =
			m->count - g * GROUP < GROUP ? m->count : (g + 1) * GROUP;
		bool all = true, any = false;
		for (uint32_t i = g * GROUP; i < end; i++) {
			if (fnl_atomic_load_u32(&m->slot[i].posted) == m->voice[i].seen)
				continue;
			if (voice_take(m, i))
				any = true;
			else
				all = false;
		}
		if (all)
			m->grp_taken[g] = posted;
		/* After the answers stored: reap_all()'s word to look. */
		if (any)
			fnl_atomic_add_u32(&m->grp_answered[g], 1);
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
	/* After `reading`: the sound may be let go (reap_all()). The voice
	 * leaves the list at the end of the period, which is walking it. */
	fnl_atomic_add_u32(&m->grp_answered[i / GROUP], 1);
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
	const float ax = m->ring[a].sx, ay = m->ring[a].sy;
	const float bx = m->ring[b].sx, by = m->ring[b].sy;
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
		/* Brown and Duda's alpha, its least at 150 degrees from the ear and
		 * rising again towards 180: the bright spot behind a sphere, where
		 * the waves round both sides meet, which the model keeps. */
		v->alpha_to[ear] = (1.0f + SHADOW_ALPHA_MIN / 2.0f) +
						   (1.0f - SHADOW_ALPHA_MIN / 2.0f) *
							   cosf(angle / SHADOW_THETA_MIN * PI_F);
	}
	/* Both ears at the level the equal-power pan gives straight ahead. */
	v->hgain_to = gain * 0.70710678f;
}

/* `*at` moved on towards `to`, a straight line over the `*left` frames
 * left, by `frames` of them. */
static void glide_on(float *at, float to, uint32_t *left, uint32_t frames)
{
	if (*left <= frames) {
		*at = to;
		*left = 0;
		return;
	}
	*at += (to - *at) * ((float)frames / (float)*left);
	*left -= frames;
}

/* A cone's gain for a listener `off` degrees across from the source's
 * axis -- twice the angle off it -- OpenAL's: 1 within the inner cone, the
 * outer gain beyond the outer, and a straight line between. */
static float cone_gain(const FnlAudioVoiceParams *p, float off)
{
	if (off <= p->cone_inner)
		return 1.0f;
	if (off >= p->cone_outer || !(p->cone_outer > p->cone_inner))
		return p->cone_outer_gain;
	return 1.0f + (p->cone_outer_gain - 1.0f) * (off - p->cone_inner) /
					  (p->cone_outer - p->cone_inner);
}

/* The bus voice `v` plays into. */
static uint32_t voice_bus(const AudioMixer *m, const Voice *v)
{
	return v->p.bus < m->nbus ? v->p.bus : 0;
}

/* How loud a voice will be heard this period -- its gain, its envelope, its
 * distance, its cone and its buses' chain in it -- and its step through its
 * sound, the Doppler shift in it: all that ranks it, and all a voice moved
 * on unheard needs. Its glides move on by `frames` -- those of the period it
 * plays in, and those that passed for it before -- first. A
 * positional voice's place from the listener is kept for voice_aim(). A
 * square root and a few multiplies -- an arc cosine more for a cone -- so
 * every voice playing can have it, however few are mixed. */
static void voice_measure(AudioMixer *m, const FnlAudio *s, Voice *v,
						  uint32_t frames)
{
	const FnlAudioVoiceParams *p = &v->p;
	const Ear *e = &m->ear;
	const Bus *bus = &m->bus[voice_bus(m, v)];
	glide_on(&v->vgain, v->vgain_to, &v->vgain_left, frames);
	glide_on(&v->vpitch, v->vpitch_to, &v->vpitch_left, frames);
	glide_on(&v->env, v->env_to, &v->env_left, frames);
	/* fnl_audio_voice_fade_out()'s fade done: the stop, from silence. */
	if (v->env_stop && v->env_left == 0)
		v->stopping = true;
	double ratio =
		(double)v->sound->rate / (double)s->info.rate * (double)v->vpitch;
	float gain = v->vgain * v->env * e->gain;
	v->x = v->ahead = v->dist = 0.0f;
	if (p->positional) {
		/* The source from the listener, in the listener's terms -- x right,
		 * and ahead -- and in the space its velocities are in. */
		float rel[3], vel[3], x, ahead;
		vec_in(rel, p->position);
		vec_in(vel, p->velocity);
		if (!p->relative) {
			rel[0] -= e->pos[0];
			rel[1] -= e->pos[1];
			rel[2] -= e->pos[2];
		}
		for (uint32_t k = 0; k < 3; k++) {
			rel[k] = clampf(rel[k], -COORD_MAX, COORD_MAX);
			vel[k] = clampf(vel[k], -COORD_MAX, COORD_MAX);
		}
		if (p->relative) {
			x = rel[0];
			ahead = -rel[2];
		} else {
			x = dot3(rel, e->right);
			ahead = dot3(rel, e->ahead);
		}
		const float dist = sqrtf(dot3(rel, rel));
		gain *= attenuation(p, dist);
		v->x = x;
		v->ahead = ahead;
		v->dist = dist;
		/* The cone, by the angle between its axis and the way to the
		 * listener, -rel, in the space both are in. */
		float axis[3];
		vec_in(axis, p->direction);
		if (p->cone_inner < 360.0f && dist > 1e-6f && unit3(axis)) {
			const float c = clampf(-dot3(axis, rel) / dist, -1.0f, 1.0f);
			gain *= cone_gain(p, 2.0f * acosf(c) * (180.0f / PI_F));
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
			if (isfinite(shift))
				ratio *= (double)clampf(shift, 1.0f / DOPPLER_SHIFT_MAX,
										DOPPLER_SHIFT_MAX);
		}
	}
	if (ratio > RATIO_MAX)
		ratio = RATIO_MAX;
	v->step = (uint64_t)(ratio * 4294967296.0);
	if (v->step == 0)
		v->step = 1;
	v->gain = gain;
	/* Heard by the louder of its direct sound and what it sends to a room,
	 * which an obstruction leaves. */
	const float send = fminf(p->reverb + bus->p.reverb, 1.0f);
	v->level = gain * bus->chain * fmaxf(p->direct_gain, send);
}

/* A low-pass aimed for the period: at `cutoff`, or going off at none or at
 * one the rate cannot carry, as it last was while it does. */
static void filter_aim(const AudioMixer *m, Lowpass *f, float cutoff)
{
	if (!(cutoff > 0.0f) || cutoff >= CUTOFF_RATE_MOST * m->rate) {
		f->wet_to = 0.0f;
		return;
	}
	const float k = 1.41421356f; /* a Q of 1/sqrt(2): no peak */
	const float g = tanf(PI_F * cutoff / m->rate);
	f->a[0] = 1.0f / (1.0f + g * (g + k));
	f->a[1] = g * f->a[0];
	f->a[2] = g * f->a[1];
	f->wet_to = 1.0f;
	if (f->wet == 0.0f)
		f->starts = true;
}

/* Send `k` aimed at `amount` into room `room`: a send moved to another
 * room starts there from silence, the one it left stopping where it was,
 * which a reverb's diffusion makes no click of. */
static void send_aim(AudioMixer *m, Voice *v, uint32_t k, uint32_t room,
					 float amount)
{
	room = room < m->nrooms ? room : 0;
	if (room != v->send_room[k]) {
		v->send_room[k] = room;
		v->send[k] = 0.0f;
	}
	v->send_to[k] = amount;
}

/* Where a voice measured this period is to be placed by its end: its gains
 * to each channel, or the head model's aim, its filters and its sends.
 * Only for a voice mixed this period, since this is the trigonometry and
 * the filters' tangents. */
static void voice_aim(AudioMixer *m, Voice *v)
{
	const FnlAudioVoiceParams *p = &v->p;
	const Ear *e = &m->ear;
	const Bus *bus = &m->bus[voice_bus(m, v)];
	/* The direct sound's: the sends go by the voice's gain alone. */
	const float gain = v->gain * p->direct_gain;
	/* No filter asked for yet; a cutoff is laid on top only where one is. */
	float cutoff = p->lowpass > 0.0f ? p->lowpass : FLT_MAX;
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
		const float x = v->x, ahead = v->ahead, dist = v->dist;
		/* Within ref_distance the source spreads towards every side, so
		 * one passing through the listener sweeps rather than jumps; a
		 * source with a spread of its own is that wide at least. */
		const float span = dist > p->ref_distance ? dist : p->ref_distance;
		const float lat =
			clampf(x / span, -1.0f, 1.0f) * (1.0f - p->spread);
		const float inside = fmaxf(
			dist < p->ref_distance ? 1.0f - dist / p->ref_distance : 0.0f,
			p->spread);
		/* The air's dulling past ref_distance alone: within it the cutoff
		 * would be CUTOFF_TOP, under the rate's most at 48 kHz, a filter
		 * run on every near voice for nothing heard. */
		const float over = dist / p->ref_distance - 1.0f;
		if (p->air_absorption > 0.0f && over > 0.0f) {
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
				if (behind > 0.0f)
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
	send_aim(m, v, 0, p->room, p->reverb * v->gain * bus->send_chain);
	send_aim(m, v, 1, bus->p.room, bus->p.reverb * v->gain * bus->send_chain);
	filter_aim(m, &v->lp[0], cutoff);
	filter_aim(m, &v->lp[1], p->direct_lowpass);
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

/* A place at or past a loop's end, taken round to where it is within the
 * loop. */
static uint64_t loop_wrap(const Voice *v, uint64_t at)
{
	return v->loop_from + (at - v->loop_to) % (v->loop_to - v->loop_from);
}

/* Up to `n` frames of a buffered sound, resampled into m->src -- one
 * channel where `mean`, else the sound's. The frames made: fewer where the
 * sound ended, `*ended` then set. A looping voice plays on to its loop's
 * end and from its start again, and reads the start as the frame after
 * the end, for the interpolation. */
static uint32_t render_buffer(AudioMixer *m, Voice *v, uint32_t from,
							  uint32_t n, bool mean, bool *ended)
{
	const FnlAudioSound *snd = v->sound;
	const bool fl = snd->sample == FNL_AUDIO_F32;
	const float *f = snd->data;
	const int16_t *h = snd->data;
	const bool loop = v->p.loop;
	const uint64_t len = loop ? v->loop_to : (uint64_t)snd->frames << 32;
	const uint32_t last = (uint32_t)(len >> 32);
	const uint32_t back = loop ? (uint32_t)(v->loop_from >> 32) : 0;
	uint64_t at = v->at;
	uint32_t i = from;
	for (; i < n; i++) {
		if (at >= len) {
			if (!loop)
				break;
			at = loop_wrap(v, at);
			v->wrapped = true;
		}
		const uint32_t k = (uint32_t)(at >> 32);
		uint32_t k1 = k + 1;
		if (k1 >= last)
			k1 = loop ? back : k;
		const float t = (float)(uint32_t)at * (1.0f / 4294967296.0f);
		if (snd->channels == 1) {
			const float a = sample_at(fl, f, h, k);
			const float b = sample_at(fl, f, h, k1);
			m->src[0][i] = a + (b - a) * t;
		} else {
			const size_t ka = 2 * (size_t)k, kb = 2 * (size_t)k1;
			const float la = sample_at(fl, f, h, ka);
			const float lb = sample_at(fl, f, h, kb);
			const float ra = sample_at(fl, f, h, ka + 1);
			const float rb = sample_at(fl, f, h, kb + 1);
			const float l = la + (lb - la) * t;
			const float r = ra + (rb - ra) * t;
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
	/* The ring index follows `r` by addition, a division only where it
	 * wraps or the step leaps a queue shorter than itself. */
	uint32_t k = (uint32_t)(r % cap);
	const bool fl = snd->sample == FNL_AUDIO_F32;
	const float *f = snd->data;
	const int16_t *h = snd->data;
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
		const uint32_t k1 =
			avail > 1 ? (k + 1 == cap ? 0 : k + 1) : k;
		const float t = (float)frac * (1.0f / 4294967296.0f);
		if (snd->channels == 1) {
			const float a = sample_at(fl, f, h, k);
			const float b = sample_at(fl, f, h, k1);
			m->src[0][i] = a + (b - a) * t;
		} else {
			const size_t ka = 2 * (size_t)k, kb = 2 * (size_t)k1;
			const float la = sample_at(fl, f, h, ka);
			const float lb = sample_at(fl, f, h, kb);
			const float ra = sample_at(fl, f, h, ka + 1);
			const float rb = sample_at(fl, f, h, kb + 1);
			const float l = la + (lb - la) * t;
			const float rr = ra + (rb - ra) * t;
			if (mean) {
				m->src[0][i] = 0.5f * (l + rr);
			} else {
				m->src[0][i] = l;
				m->src[1][i] = rr;
			}
		}
		const uint64_t adv = (uint64_t)frac + v->step;
		const uint32_t q = (uint32_t)(adv >> 32);
		frac = (uint32_t)adv;
		r += q;
		k += q;
		if (k >= cap)
			k = q < cap ? k - cap : (uint32_t)((uint64_t)k % cap);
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
	const bool loop = v->p.loop;
	const uint64_t len =
		loop ? v->loop_to : (uint64_t)v->sound->frames << 32;
	while (frames > 0) {
		const uint64_t n = frames < SKIP_STRIDE ? frames : SKIP_STRIDE;
		v->at += v->step * n;
		frames -= n;
		if (v->at >= len) {
			if (!loop)
				return false;
			v->at = loop_wrap(v, v->at);
			v->wrapped = true;
		}
	}
	/* A place past the end, by a seek or an offset, with nothing to
	 * skip: ended all the same. */
	return loop || v->at < len;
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

/* What a filter keeps of a state from one block to the next. One decaying in
 * silence settles among the denormals, as a comb's does, and costs as much;
 * one that is no number would make every block after it none, and the stream
 * silent for as long as the voice is heard. */
static inline float state_kept(float x)
{
	const float a = fabsf(x);
	return a >= DENORMAL && a <= FLT_MAX ? x : 0.0f;
}

/* A low-pass filter over `n` frames of `nch` channels of m->src, in place,
 * of a block that starts at `off` in the period: nothing where it is off.
 * One that has just come on starts settled on its input -- from empty it
 * would take a millisecond to rise to it. */
static void voice_filter(AudioMixer *m, Lowpass *f, uint32_t nch, uint32_t n,
						 uint32_t off, float inv)
{
	if (n == 0 || (f->wet == 0.0f && f->wet_to == 0.0f))
		return;
	const float a1 = f->a[0], a2 = f->a[1], a3 = f->a[2];
	const float d = (f->wet_to - f->wet) * inv;
	const float wet = f->wet + d * (float)off;
	const bool all = wet == 1.0f && d == 0.0f;
	for (uint32_t c = 0; c < nch; c++) {
		float *x = m->src[c];
		float ic1 = f->starts ? 0.0f : f->s1[c];
		float ic2 = f->starts ? x[0] : f->s2[c];
		for (uint32_t i = 0; i < n; i++) {
			const float v3 = x[i] - ic2;
			const float v1 = a1 * ic1 + a2 * v3;
			const float v2 = ic2 + a2 * ic1 + a3 * v3;
			ic1 = 2.0f * v1 - ic1;
			ic2 = 2.0f * v2 - ic2;
			x[i] = all ? v2 : x[i] + (v2 - x[i]) * (wet + d * (float)i);
		}
		f->s1[c] = state_kept(ic1);
		f->s2[c] = state_kept(ic2);
	}
	f->starts = false;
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
	for (uint32_t e = 0; e < 2; e++) {
		v->sx1[e] = state_kept(v->sx1[e]);
		v->sy1[e] = state_kept(v->sy1[e]);
	}
}

/* A room's reverb over the block's sends to it, which starts at `off` in the
 * period, into m->rev_out: the loudest sample it made. */
static float reverb_run(AudioMixer *m, Room *room, uint32_t n, uint32_t off,
						float inv)
{
	const float d1 = (room->wet1_to - room->wet1) * inv;
	const float d2 = (room->wet2_to - room->wet2) * inv;
	float peak = 0.0f;
	for (uint32_t i = 0; i < n; i++) {
		/* A send that is not a sample -- NaN, or past any level a sound
		 * reaches -- is silence here: kept, it would stay in the all-passes'
		 * memory for the room's life. */
		const float x = room->in[i];
		const bool sample = x > -REVERB_IN_MOST && x < REVERB_IN_MOST;
		const float in = (sample ? x : 0.0f) * REVERB_INPUT;
		float out[2] = { 0.0f, 0.0f };
		for (uint32_t side = 0; side < 2; side++) {
			for (uint32_t k = 0; k < REVERB_COMBS; k++) {
				Comb *c = &room->comb[side][k];
				const float y = c->buf[c->i];
				c->store = y * room->damp2 + c->store * room->damp1;
				if (fabsf(c->store) < DENORMAL)
					c->store = 0.0f;
				c->buf[c->i] = in + c->store * room->feedback;
				c->i = c->i + 1 == c->len ? 0 : c->i + 1;
				out[side] += y;
			}
			for (uint32_t k = 0; k < REVERB_PASSES; k++) {
				Pass *p = &room->pass[side][k];
				const float b = p->buf[p->i];
				p->buf[p->i] = out[side] + b * 0.5f;
				p->i = p->i + 1 == p->len ? 0 : p->i + 1;
				out[side] = b - out[side];
			}
		}
		const float w1 = room->wet1 + d1 * (float)(off + i);
		const float w2 = room->wet2 + d2 * (float)(off + i);
		m->rev_out[0][i] = out[0] * w1 + out[1] * w2;
		m->rev_out[1][i] = out[1] * w1 + out[0] * w2;
		peak = peak_of(peak_of(peak, out[0]), out[1]);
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
		/* One channel asked for is the same on both speakers, as each
		 * voice is (voice_aim()): the two sides' mean, whatever the
		 * room's width. */
		if (m->mono) {
			const float *l = m->rev_out[0], *r = m->rev_out[1];
			for (uint32_t i = 0; i < n; i++)
				buf[(size_t)i * ch + c] += 0.5f * (l[i] + r[i]) * g;
			continue;
		}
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
		/* The peak goes up with the fold, before its own gain: one read
		 * of the block for both. */
		float peak = bus->level;
		const float d = (want - bus->gain) / (float)n;
		float *dst = b == 0 ? out : bus_buf(m, bus->p.parent, samples);
		for (uint32_t i = 0; i < n; i++) {
			const float g = bus->gain + d * (float)i;
			for (uint32_t c = 0; c < ch; c++) {
				const size_t j = (size_t)i * ch + c;
				const float v = x[j];
				peak = peak_of(peak, v);
				dst[j] += v * g;
			}
		}
		bus->level = peak;
		bus->gain = want;
	}
}

/* Which of voices `a` and `b` ranks first: one loud enough to be mixed at
 * all, or voices of a high priority out of earshot would hold the places of
 * those that can be heard; then the higher priority, then the
 * louder -- a voice heard last period HEARD_FAVOUR louder than it is --
 * then the one heard last period, then the lower number: an order with no
 * ties, so which voices are mixed does not hang on the order they were
 * looked at in, and a voice heard keeps its place against an equal, or one
 * a little louder, that is not. */
static bool ranks_before(const AudioMixer *m, uint32_t a, uint32_t b)
{
	const Voice *va = &m->voice[a], *vb = &m->voice[b];
	const bool ha = va->level >= HEARD_LEAST, hb = vb->level >= HEARD_LEAST;
	if (ha != hb)
		return ha;
	if (va->p.priority != vb->p.priority)
		return va->p.priority > vb->p.priority;
	const float la = va->heard ? va->level * HEARD_FAVOUR : va->level;
	const float lb = vb->heard ? vb->level * HEARD_FAVOUR : vb->level;
	if (la != lb)
		return la > lb;
	if (va->heard != vb->heard)
		return va->heard;
	return a < b;
}

/* A voice joining the mix, or changing how it is placed, in a period of
 * `frames`: its filters and history emptied, its gains from silence -- or
 * from its aim where it has just started, at its first frame. */
static void voice_enter(const AudioMixer *m, Voice *v, uint32_t frames)
{
	v->bus = voice_bus(m, v);
	v->mean = v->p.positional;
	for (uint32_t k = 0; k < 2; k++) {
		Lowpass *f = &v->lp[k];
		f->s1[0] = f->s1[1] = f->s2[0] = f->s2[1] = 0.0f;
		f->wet = f->wet_to;
		f->starts = false;
	}
	v->sx1[0] = v->sx1[1] = v->sy1[0] = v->sy1[1] = 0.0f;
	/* Read through the head model alone, which a voice turning to it
	 * enters again by. */
	if (v->head)
		memset(v->history, 0, HISTORY * sizeof(float));
	memcpy(v->delay, v->delay_to, sizeof v->delay);
	memcpy(v->alpha, v->alpha_to, sizeof v->alpha);
	/* One that begins part way into the period is at silence there: the line
	 * to its aim drawn back to the period's first frame. */
	const float k = v->fresh ? 1.0f
					: v->lead < frames
						? -(float)v->lead / (float)(frames - v->lead)
						: 0.0f;
	for (uint32_t r = 0; r < 2; r++) {
		for (uint32_t c = 0; c < AUDIO_CHANNELS_MAX; c++)
			v->g[r][c] = v->t[r][c] * k;
		v->send[r] = v->send_to[r] * k;
	}
	v->hgain = v->hgain_to * k;
}

/* A voice heard on from the last period, its gains reached put in this
 * one's terms where those changed under it, so that its first frame is as
 * loud as the last one's end. */
static void voice_carry(const AudioMixer *m, Voice *v)
{
	/* Another bus, whose gain comes after the voice's: as loud by it as by
	 * the last. A voice leaving goes by the bus it was heard on -- one moved
	 * to a muted bus among them. */
	const uint32_t b = voice_bus(m, v);
	if (b != v->bus && !v->leaving) {
		const float to = m->bus[b].chain;
		const float k = to > 0.0f ? m->bus[v->bus].chain / to : 0.0f;
		for (uint32_t r = 0; r < 2; r++)
			for (uint32_t c = 0; c < AUDIO_CHANNELS_MAX; c++)
				v->g[r][c] *= k;
		v->hgain *= k;
		v->bus = b;
	}
	/* A two-channel sound turned positional, or back, on speakers: one set
	 * of gains on the mean of its channels, against one each. The mean is
	 * half of each, so the period that turns mixes them apart, to the mean's
	 * gains halved or from them (voice_there()). */
	v->mean = v->p.positional;
	if (v->mean == v->was_mean || v->sound->channels != 2 || v->head)
		return;
	float (*one)[AUDIO_CHANNELS_MAX] = v->mean ? v->t : v->g;
	for (uint32_t c = 0; c < AUDIO_CHANNELS_MAX; c++)
		one[0][c] = one[1][c] = 0.5f * one[0][c];
	if (!v->mean)
		for (uint32_t k = 0; k < 2; k++) {
			v->lp[k].s1[1] = v->lp[k].s1[0];
			v->lp[k].s2[1] = v->lp[k].s2[0];
		}
	v->mean = false;
}

/* A voice mixed to the period's end: what it glided to, reached. */
static void voice_there(Voice *v)
{
	memcpy(v->g, v->t, sizeof v->g);
	memcpy(v->delay, v->delay_to, sizeof v->delay);
	memcpy(v->alpha, v->alpha_to, sizeof v->alpha);
	v->hgain = v->hgain_to;
	memcpy(v->send, v->send_to, sizeof v->send);
	v->lp[0].wet = v->lp[0].wet_to;
	v->lp[1].wet = v->lp[1].wet_to;
	v->was_head = v->head;
	v->was_mean = v->p.positional;
	/* voice_carry()'s turn to the mean, done. */
	if (v->was_mean && !v->mean) {
		for (uint32_t c = 0; c < AUDIO_CHANNELS_MAX; c++) {
			v->g[0][c] *= 2.0f;
			v->g[1][c] = 0.0f;
		}
		for (uint32_t k = 0; k < 2; k++) {
			Lowpass *f = &v->lp[k];
			f->s1[0] = 0.5f * (f->s1[0] + f->s1[1]);
			f->s2[0] = 0.5f * (f->s2[0] + f->s2[1]);
		}
	}
}

/* The `nc` voices ranked this period, in m->order, put the first `mixed` of
 * them first, in no order among themselves, where more play than are
 * mixed: a heap of the best `mixed` so far, its root the one that ranks
 * last among them, which each voice after either replaces or does not.
 * n log `mixed` at the worst, whatever moved since the last period, where
 * a sort from the last period's order is n squared at its worst, and a
 * period of thousands of moving voices reaches it. */
static void voices_rank(AudioMixer *m, uint32_t nc)
{
	const uint32_t want = m->mixed;
	if (nc <= want)
		return;
	uint32_t *h = m->heap;
	for (uint32_t k = 0; k < nc; k++) {
		const uint32_t x = m->order[k];
		uint32_t j;
		if (k < want) {
			/* Up while the parent ranks before it. */
			for (j = k; j > 0 && ranks_before(m, h[(j - 1) / 2], x);
				 j = (j - 1) / 2)
				h[j] = h[(j - 1) / 2];
			h[j] = x;
			continue;
		}
		if (!ranks_before(m, x, h[0]))
			continue;
		/* Down from the root, past every child that ranks after it. */
		for (j = 0;;) {
			uint32_t c = 2 * j + 1;
			if (c >= want)
				break;
			if (c + 1 < want && ranks_before(m, h[c], h[c + 1]))
				c++;
			if (!ranks_before(m, x, h[c]))
				break;
			h[j] = h[c];
			j = c;
		}
		h[j] = x;
	}
	/* The rest after the chosen, in the order they were in. */
	for (uint32_t k = 0; k < want; k++)
		m->voice[h[k]].top = true;
	uint32_t n = 0;
	for (uint32_t k = 0; k < nc; k++)
		if (!m->voice[m->order[k]].top)
			m->order[n++] = m->order[k];
	memmove(m->order + want, m->order, n * sizeof *m->order);
	for (uint32_t k = 0; k < want; k++) {
		m->order[k] = h[k];
		m->voice[h[k]].top = false;
	}
}

/* Whether a room's reverb runs this block: on, and not idle. */
static bool rooms_live(const AudioMixer *m)
{
	for (uint32_t r = 0; r < m->nrooms; r++)
		if (m->room[r].on && !m->room[r].idle)
			return true;
	return false;
}

/* One block of `n` frames, `off` into the period, of every voice mixed,
 * into `dst`, the device's channels as floats, over what is there. */
static void mix_block(AudioMixer *m, uint32_t ncand, float *dst, uint32_t n,
					  uint32_t off, float inv)
{
	const size_t samples = (size_t)n * m->channels;
	for (uint32_t b = 0; b < m->nbus; b++)
		m->bus[b].used = false;
	for (uint32_t r = 0; r < m->nrooms; r++)
		m->room[r].sent = false;
	for (uint32_t k = 0; k < ncand; k++) {
		const uint32_t i = m->order[k];
		Voice *v = &m->voice[i];
		if (!v->mix)
			continue;
		const bool mean = v->mean;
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
		voice_filter(m, &v->lp[0], nch, got, off, inv);
		/* The sends, gliding as the gains do, before the direct sound's
		 * own filter. */
		for (uint32_t s = 0; s < 2 && got > 0; s++) {
			Room *room = &m->room[v->send_room[s]];
			if (!room->on || !(v->send[s] > 0.0f || v->send_to[s] > 0.0f))
				continue;
			const float sd = (v->send_to[s] - v->send[s]) * inv;
			const float s0 = v->send[s] + sd * (float)off;
			if (!room->sent)
				memset(room->in, 0, n * sizeof(float));
			room->sent = true;
			room->idle = false;
			for (uint32_t j = 0; j < got; j++) {
				const float x = nch == 1 ? m->src[0][j]
										 : 0.5f * (m->src[0][j] + m->src[1][j]);
				room->in[j] += x * (s0 + sd * (float)j);
			}
		}
		voice_filter(m, &v->lp[1], nch, got, off, inv);
		float *buf = bus_buf(m, v->bus, samples);
		voice_place(m, v, buf, got, nch, off, inv);
		if (ended)
			voice_end(m, i);
	}
	for (uint32_t r = 0; r < m->nrooms; r++) {
		Room *room = &m->room[r];
		if (!room->on || room->idle)
			continue;
		if (!room->sent)
			memset(room->in, 0, n * sizeof(float));
		const float peak = reverb_run(m, room, n, off, inv);
		reverb_return(m, bus_buf(m, 0, samples), n);
		/* Idle once nothing has been sent, and nothing heard of the tail
		 * at -120 dB, for longer than a sound takes through it. */
		if (room->sent || peak > 1e-6f) {
			room->quiet = 0;
		} else {
			room->quiet += n;
			if (room->quiet >= m->rev_hold)
				room->idle = true;
		}
	}
	buses_fold(m, dst, n);
}

/* The limiter over `n` frames of the device's channels: each frame's peak
 * held to the ceiling by a gain that falls to it at once and comes back
 * over LIMIT_RELEASE_S. No look-ahead, so no latency: the frame that
 * passes the ceiling is the one turned down, which a sound that loud
 * cannot hear as a click. */
static void limit_block(AudioMixer *m, float *buf, uint32_t n)
{
	const uint32_t ch = m->channels;
	const float rel = m->lim_release;
	float g = m->lim_gain;
	for (uint32_t i = 0; i < n; i++) {
		float *x = buf + (size_t)i * ch;
		float peak = 0.0f;
		for (uint32_t c = 0; c < ch; c++)
			peak = peak_of(peak, x[c]);
		g = 1.0f - (1.0f - g) * rel;
		if (peak * g > LIMIT_CEILING)
			g = LIMIT_CEILING / peak;
		if (g < 1.0f)
			for (uint32_t c = 0; c < ch; c++)
				x[c] *= g;
	}
	/* Back where nothing it does can be heard: the next period with
	 * nothing loud skips it. */
	m->lim_gain = g > 0.99999f ? 1.0f : g;
}

void mixer_run(FnlAudio *s, void *out, uint32_t frames, uint32_t skipped,
			   bool paused)
{
	AudioMixer *m = s->mixer;
	mixer_take(m);
	if (paused) {
		/* Voices stand still and are heard by nothing: a voice last mixed
		 * is no longer heard, and its place is read as paused, beside
		 * the stream's own pause's frames. Once per pause, since nothing
		 * mixes while it lasts. */
		if (!m->pause_cleared) {
			m->pause_cleared = true;
			for (uint32_t l = 0; l < m->nlive; l++) {
				const uint32_t i = m->live[l];
				Voice *v = &m->voice[i];
				if (v->heard) {
					v->heard = false;
					fnl_atomic_store_bool(&m->slot[i].heard, false);
				}
				if (fnl_atomic_load_u32_relaxed(&m->slot[i].pub_play) != 0)
					publish(m, i, 0, 0.0, 0.0, 0, 0.0, 0);
			}
		}
		pause_note(m, fnl_atomic_load_u64(&s->frames),
				   (uint64_t)frames + skipped);
		return;
	}
	m->pause_cleared = false;
	fnl_atomic_store_u32(&m->period_frames, frames);
	buses_aim(m, frames);
	/* The stream frame this period's first is, past the frames skipped
	 * before it (audio_run() counts both after this), and when it was
	 * mixed, for fnl_audio_play_at() and fnl_audio_voice_position(). */
	const uint64_t first    = fnl_atomic_load_u64(&s->frames) + skipped;
	const uint64_t mixed_ns = (uint64_t)(now_seconds() * 1e9);

	/* Every voice playing, measured and moved on past the skipped frames,
	 * and ranked. A voice paused is not, but where it was heard it is mixed
	 * one more period, fading out. */
	uint32_t ncand = 0;
	for (uint32_t l = 0; l < m->nlive; l++) {
		const uint32_t i = m->live[l];
		Voice *v = &m->voice[i];
		v->mix = false;
		if (!v->sound)
			continue;
		/* A stop with a fade, asked of a voice paused or not begun, ends it
		 * here: the fade would hold the voice, or begin it to fade it. */
		if (v->env_stop && !v->heard &&
			(v->p.paused || (v->waiting && v->start >= first + frames)))
			v->stopping = true;
		/* A fade nobody hears is no fade. */
		if (v->stopping && !(v->heard && out)) {
			voice_end(m, i);
			continue;
		}
		if (v->p.paused && !(v->heard && out)) {
			if (v->heard) {
				v->heard = false;
				fnl_atomic_store_bool(&m->slot[i].heard, false);
			}
			if (fnl_atomic_load_u32_relaxed(&m->slot[i].pub_play) != 0)
				publish(m, i, 0, 0.0, 0.0, 0, 0.0, 0);
			continue;
		}
		/* fnl_audio_play_at()'s, to begin past this period: it waits, and
		 * its place counts up to 0 at the frame it begins on. */
		if (v->waiting && v->start >= first + frames) {
			const double step = (double)v->vpitch *
								(double)v->sound->rate / (double)m->rate;
			publish(m, i, v->play,
					voice_frames(v) - (double)(v->start - first) * step, step,
					0, -(double)(v->start - first), mixed_ns);
			/* A play the program timed is not the quietest to take. */
			fnl_atomic_store_u32_relaxed(&m->level[i], float_bits(FLT_MAX));
			continue;
		}
		/* What was skipped before a play was taken is not the play's: one
		 * at once begins on this period's first frame. So does one paused
		 * till now go on, and one sought from the place asked. */
		uint64_t pass = v->begun_known && !v->resumed ? skipped : 0;
		/* One begun in this period is silent for its lead; one whose frame
		 * has gone -- the program named a frame already past, or frames
		 * were skipped over it -- joins its sound where it would be had it
		 * begun on time, so voices given one frame stay together. */
		if (v->waiting) {
			v->waiting = false;
			pass       = 0;
			if (v->start >= first)
				v->lead = (uint32_t)(v->start - first);
			else
				pass = first - v->start - paused_since(m, v->start, first);
		}
		const uint64_t moved = pass + (frames - v->lead);
		voice_measure(m, s, v, moved < UINT32_MAX ? (uint32_t)moved
												  : UINT32_MAX);
		if (v->sought)
			pass = 0;
		v->resumed = v->sought = false;
		/* Its fade out done unheard: nothing left to fade. */
		if (v->stopping && !(v->heard && out)) {
			voice_end(m, i);
			continue;
		}
		fnl_atomic_store_u32_relaxed(&m->level[i], float_bits(v->level));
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
		} else if (v->p.loop) {
			len = (v->loop_to >> 32) |
				  ((v->loop_from >> 32) << PUB_FROM_SHIFT) | PUB_LOOP |
				  (v->wrapped ? PUB_WRAPPED : 0);
		} else {
			len = v->sound->frames;
		}
		publish(m, i, v->play, voice_frames(v) - (double)v->lead * step,
				run_step, len, (double)first - (double)v->begun, mixed_ns);
		m->order[ncand++] = i;
	}
	voices_rank(m, ncand);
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
			if (v->heard) {
				v->heard = false;
				fnl_atomic_store_bool(&m->slot[i].heard, false);
			}
			const uint32_t lead = v->lead < frames ? v->lead : frames;
			v->lead = 0;
			if (!voice_skip(v, frames - lead))
				voice_end(m, i);
			continue;
		}
		v->mix = true;
		voice_aim(m, v);
		v->leaving = !want || v->stopping;
		if (v->leaving) {
			memset(v->t, 0, sizeof v->t);
			v->hgain_to = 0.0f;
			v->send_to[0] = v->send_to[1] = 0.0f;
		}
		if (!v->heard || v->head != v->was_head)
			voice_enter(m, v, frames);
		else
			voice_carry(m, v);
		v->fresh = false;
		any = true;
	}

	/* The voices and the rooms mixed over what the program made, and the
	 * limiter over the whole -- over a float stream's every period, since
	 * `fill` alone may pass full scale there, and over a 16-bit one's
	 * while anything is mixed or its gain is still coming back. */
	const bool f32 = s->info.sample == FNL_AUDIO_F32;
	const bool mixing = any || rooms_live(m);
	const bool limit = m->limit && (f32 || mixing || m->lim_gain < 1.0f);
	if (out && (mixing || limit) && frames > 0) {
		const uint32_t ch = m->channels;
		const float inv = 1.0f / (float)frames;
		for (uint32_t off = 0; off < frames; off += MIX_BLOCK) {
			const uint32_t n =
				frames - off < MIX_BLOCK ? frames - off : MIX_BLOCK;
			const size_t samples = (size_t)n * ch;
			const size_t base = (size_t)off * ch;
			if (f32) {
				float *o = (float *)out + base;
				if (mixing) {
					mix_block(m, ncand, o, n, off, inv);
					audio_finite(o, samples);
				}
				if (limit)
					limit_block(m, o, n);
				continue;
			}
			/* A 16-bit stream through the mixer's own block: widened,
			 * mixed over, and narrowed again, rounded and held. */
			int16_t *o = (int16_t *)out + base;
			for (size_t j = 0; j < samples; j++)
				m->block[j] = (float)o[j] * (1.0f / 32768.0f);
			if (mixing) {
				mix_block(m, ncand, m->block, n, off, inv);
				audio_finite(m->block, samples);
			}
			if (limit)
				limit_block(m, m->block, n);
			for (size_t j = 0; j < samples; j++) {
				/* Rounded, then held: a cast of a float out of range is
				 * undefined, and a NaN -- gains finite each whose product
				 * is not -- is out of every range and passes clampf(), so
				 * it is silence. */
				float x = m->block[j] * 32768.0f;
				x += x < 0.0f ? -0.5f : 0.5f;
				o[j] = isnan(x) ? 0 : (int16_t)clampf(x, -32768.0f, 32767.0f);
			}
		}
	}

	for (uint32_t k = 0; k < ncand; k++) {
		const uint32_t i = m->order[k];
		Voice *v = &m->voice[i];
		if (!v->mix || !v->sound)
			continue;
		voice_there(v);
		if (v->stopping) {
			voice_end(m, i);
			continue;
		}
		const bool was_heard = v->heard;
		v->heard = !v->leaving;
		if (was_heard != v->heard)
			fnl_atomic_store_bool(&m->slot[i].heard, v->heard);
	}

	for (uint32_t r = 0; r < m->nrooms; r++)
		reverb_there(&m->room[r]);

	/* The voices whose sound ended this period leave the list, the rest
	 * kept in their order. */
	uint32_t kept = 0;
	for (uint32_t l = 0; l < m->nlive; l++) {
		const uint32_t i = m->live[l];
		if (m->voice[i].sound)
			m->live[kept++] = i;
		else
			m->voice[i].listed = false;
	}
	m->nlive = kept;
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

/* Whether a voice plays, as last told or as the audio thread plays it.
 * Play 0 is none: a voice never played has taken it and reads it. */
static bool voice_busy(AudioMixer *m, uint32_t i) FNL_REQUIRES(m->lock)
{
	const Slot *slot = &m->slot[i];
	if (fnl_atomic_load_u32(&slot->taken) != slot->play)
		return slot->sound != NULL;
	return slot->play != 0 &&
		   fnl_atomic_load_u32(&slot->reading) == slot->play;
}

/* The references a voice holds for plays the audio thread can no longer
 * read, given up: one not its latest that it is not reading, or its latest
 * once taken and done with. `taken` is read before `reading`, which the
 * audio thread stores in the other order on taking a play. */
static void reap(AudioMixer *m, uint32_t i) FNL_REQUIRES(m->lock)
{
	Slot *slot = &m->slot[i];
	Control *c = &m->control[i];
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
	/* What voice_any() and sound_any() read, as of now. */
	const bool busy = voice_busy(m, i);
	m->state[i] = busy ? VOICE_BUSY
				  : fnl_atomic_load_u32(&slot->reading) != 0 ? VOICE_FADING
															  : VOICE_IDLE;
	m->sound_of[i] = busy && c->by_any ? slot->sound : NULL;
}

/* reap() for each voice of a group the audio thread has answered for since
 * the last look: a hold it let go of can only be one it answered for, since
 * the control side reaps what it changes itself as it posts. The count is
 * read before the voices, so an answer after the read is looked at next
 * time. */
static void reap_all(AudioMixer *m) FNL_REQUIRES(m->lock)
{
	for (uint32_t g = 0; g * GROUP < m->count; g++) {
		const uint32_t answered = fnl_atomic_load_u32(&m->grp_answered[g]);
		if (answered == m->grp_reaped[g])
			continue;
		m->grp_reaped[g] = answered;
		const uint32_t end =
			m->count - g * GROUP < GROUP ? m->count : (g + 1) * GROUP;
		for (uint32_t i = g * GROUP; i < end; i++)
			reap(m, i);
	}
}

/* `voice`, a voice's number or a play's handle, as voice `*i` of the
 * stream's, its holds reaped: false where it names none -- out of range,
 * FNL_AUDIO_VOICE_ANY, or a handle whose play is no longer the voice's
 * latest or has stopped playing. */
static bool voice_named(AudioMixer *m, uint32_t voice, uint32_t *i)
	FNL_REQUIRES(m->lock)
{
	const uint32_t n = FNL_AUDIO_VOICE_INDEX(voice);
	const uint32_t gen = voice >> VOICE_BITS;
	if (voice == FNL_AUDIO_VOICE_ANY || n >= m->count)
		return false;
	reap(m, n);
	*i = n;
	return gen == 0 ||
		   ((m->slot[n].play & GEN_MASK) == gen && voice_busy(m, n));
}

/* The slot's flag taken for a change, and given back with the counts that
 * tell the audio thread to look raised: the voice's, under the flag, and
 * then its group's (mixer_take()). */
static Slot *slot_open(AudioMixer *m, uint32_t i)
{
	flag_take(&m->slot[i].busy);
	return &m->slot[i];
}

static void slot_close(AudioMixer *m, uint32_t i)
{
	fnl_atomic_add_u32(&m->slot[i].posted, 1);
	flag_give(&m->slot[i].busy);
	fnl_atomic_add_u32(&m->grp_posted[i / GROUP], 1);
}

/* The next play's number for a voice: never one whose generation -- the
 * part a handle carries -- is 0, which is a bare number's, or GEN_MASK,
 * which is FNL_AUDIO_VOICE_ANY's; so never 0 either. */
static uint32_t play_next(Control *c)
{
	uint32_t n;
	do
		n = ++c->next_play;
	while ((n & GEN_MASK) == 0 || (n & GEN_MASK) == GEN_MASK);
	return n;
}

/* Whether voice `c`'s control side still holds `sound`. */
static bool held_has(const Control *c, const FnlAudioSound *sound)
{
	for (uint32_t k = 0; k < c->nheld; k++)
		if (c->held[k].sound == sound)
			return true;
	return false;
}

/* A change into a voice's slot: a play of `sound` (NULL to stop) where
 * `play`, and the parameters where `p`; the play's number into `*number`
 * where it is not NULL. False where the voice holds as many plays as it
 * can, which reap() keeps from happening, or the sound is a streamed one
 * another voice holds. */
static bool post(AudioMixer *m, uint32_t i, bool play, FnlAudioSound *sound,
				 const FnlAudioVoiceParams *p, bool timed, uint64_t start,
				 uint32_t *number) FNL_REQUIRES(m->lock)
{
	Control *c = &m->control[i];
	reap(m, i);
	uint32_t n = 0;
	if (play) {
		if (sound && c->nheld >= HELD_MAX)
			return false;
		if (sound && sound->stream) {
			/* The same voice may start its streamed sound again; another
			 * one still reading it is looked for after a pass over the
			 * voices the audio thread has answered for since, so a claim
			 * whose play ended is let go rather than refused. */
			bool own = held_has(c, sound);
			bool got = false;
			if (own) {
				fnl_atomic_add_u32(&sound->claimed, 1);
				got = true;
			} else if (fnl_atomic_add_u32(&sound->claimed, 1) == 0) {
				got = true;
			} else {
				fnl_atomic_add_u32(&sound->claimed, UINT32_MAX);
				reap_all(m);
				own = held_has(c, sound);
				if (own) {
					fnl_atomic_add_u32(&sound->claimed, 1);
					got = true;
				} else if (fnl_atomic_add_u32(&sound->claimed, 1) == 0) {
					got = true;
				} else {
					fnl_atomic_add_u32(&sound->claimed, UINT32_MAX);
				}
			}
			if (!got)
				return false;
		}
		n = play_next(c);
		if (sound) {
			sound_ref(sound);
			c->held[c->nheld].play = n;
			c->held[c->nheld].sound = sound;
			c->nheld++;
		}
	}
	Slot *slot = slot_open(m, i);
	if (play) {
		slot->play = n;
		slot->sound = sound;
		slot->start = start;
		slot->timed = timed;
	}
	if (p) {
		const uint32_t offset = slot->params.offset;
		const float fade_in   = slot->params.fade_in;
		if (play) {
			slot->play_gain  = p->gain;
			slot->play_pitch = p->pitch;
		}
		if (p->gain != slot->params.gain)
			slot->gain_glide = p->glide;
		if (p->pitch != slot->params.pitch)
			slot->pitch_glide = p->glide;
		slot->params = *p;
		/* The two that are fnl_audio_play()'s alone: a set that comes
		 * before the audio thread has taken the play keeps the play's. */
		if (!play && fnl_atomic_load_u32(&slot->taken) != slot->play) {
			slot->params.offset  = offset;
			slot->params.fade_in = fade_in;
		}
		m->priority[i] = p->priority;
	}
	slot_close(m, i);
	/* A play overtaken before the audio thread took it is let go now. */
	reap(m, i);
	if (number)
		*number = n;
	return true;
}

/* A voice's parameters judged against the stream's buses and rooms. */
static bool params_fit(const AudioMixer *m, const FnlAudioVoiceParams *p)
{
	return p->bus < m->nbus && p->room < m->nrooms;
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
		!bus_read(params, bus, audio->mixer->nbus, audio->mixer->nrooms, &p))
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

bool fnl_audio_set_room(FnlAudio *audio, uint32_t room,
						const FnlAudioReverb *reverb)
{
	FnlAudioReverb r;
	if (!audio || !audio->mixer || room >= audio->mixer->nrooms ||
		!reverb_read(reverb, &r))
		return false;
	AudioMixer *m = audio->mixer;
	fnl_mutex_lock(&m->lock);
	flag_take(&m->rev_busy);
	m->reverb[room] = r;
	fnl_atomic_add_u32(&m->rev_posted, 1);
	flag_give(&m->rev_busy);
	fnl_mutex_unlock(&m->lock);
	return true;
}

bool fnl_audio_set_reverb(FnlAudio *audio, const FnlAudioReverb *reverb)
{
	return fnl_audio_set_room(audio, 0, reverb);
}

/* The level a voice is taken by: as the audio thread last measured it, or
 * the loudest where a play posted to it is not taken yet, whose level is
 * still the sound it cuts -- several plays in one period would each take
 * the same voice, and only the last be heard. */
static float level_to_take(AudioMixer *m, uint32_t i)
	FNL_REQUIRES(m->lock)
{
	if (fnl_atomic_load_u32(&m->slot[i].taken) != m->slot[i].play)
		return FLT_MAX;
	return bits_float(fnl_atomic_load_u32_relaxed(&m->level[i]));
}

/* FNL_AUDIO_VOICE_ANY's voice, past the reserved ones: the first silent
 * one; else the first playing nothing that is still fading out, whose fade
 * the play cuts; else the one of lowest priority no higher than
 * `priority`, the quietest among equals; m->count where there is none. By
 * what reap() last found, which reap_all() has just brought up to date:
 * the first two a search of a byte a voice, the last a pass over a word
 * and a level a voice, which only a stream with every voice busy makes. */
static uint32_t voice_any(AudioMixer *m, int32_t priority)
	FNL_REQUIRES(m->lock)
{
	const uint32_t from = m->reserved, n = m->count - m->reserved;
	if (n == 0)
		return m->count;
	const uint8_t *idle = memchr(m->state + from, VOICE_IDLE, n);
	if (idle)
		return (uint32_t)(idle - m->state);
	const uint8_t *fading = memchr(m->state + from, VOICE_FADING, n);
	if (fading)
		return (uint32_t)(fading - m->state);
	uint32_t best = m->count;
	int32_t best_priority = 0;
	float best_level = 0.0f;
	for (uint32_t i = from; i < m->count; i++) {
		const int32_t pr = m->priority[i];
		if (pr > priority)
			continue;
		const float level = level_to_take(m, i);
		if (best == m->count || pr < best_priority ||
			(pr == best_priority && level < best_level)) {
			best = i;
			best_priority = pr;
			best_level = level;
		}
	}
	return best;
}

/* FNL_AUDIO_VOICE_ANY's voice for a sound with a max_voices: voice_any()'s
 * while fewer than that many voices it gave the sound play it; else the
 * quietest of those of priority no higher than `priority`, or m->count. A
 * pass over a pointer a voice, for a sound that asked for a limit. */
static uint32_t sound_any(AudioMixer *m, const FnlAudioSound *sound,
						  int32_t priority) FNL_REQUIRES(m->lock)
{
	uint32_t playing = 0, best = m->count;
	float best_level = 0.0f;
	for (uint32_t i = m->reserved; i < m->count; i++) {
		if (m->sound_of[i] != sound)
			continue;
		playing++;
		if (m->priority[i] > priority)
			continue;
		const float level = level_to_take(m, i);
		if (best == m->count || level < best_level) {
			best = i;
			best_level = level;
		}
	}
	return playing < sound->max_voices ? voice_any(m, priority) : best;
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
	if (!audio || !audio->mixer || !sound || !params_read(params, &p) ||
		!params_fit(audio->mixer, &p))
		return false;
	AudioMixer *m = audio->mixer;
	const bool any = voice == FNL_AUDIO_VOICE_ANY;
	uint32_t i = m->count, n = 0;
	fnl_mutex_lock(&m->lock);
	/* Every play, numbered or not, lets go of the released sounds the
	 * voices have finished with, as the header has it. */
	reap_all(m);
	if (any) {
		i = sound->max_voices ? sound_any(m, sound, p.priority)
							  : voice_any(m, p.priority);
	} else if (!voice_named(m, voice, &i)) {
		i = m->count;
	}
	bool ok = false;
	if (i < m->count) {
		/* Before the post, whose last reap() reads it. */
		Control *c = &m->control[i];
		const bool was = c->by_any;
		c->by_any = any;
		ok = post(m, i, true, sound, &p, timed, start, &n);
		if (!ok) {
			c->by_any = was;
			reap(m, i);
		}
	}
	fnl_mutex_unlock(&m->lock);
	if (ok && voice_out)
		*voice_out = i | ((n & GEN_MASK) << VOICE_BITS);
	return ok;
}

bool fnl_audio_voice_set(FnlAudio *audio, uint32_t voice,
						 const FnlAudioVoiceParams *params)
{
	FnlAudioVoiceParams p;
	if (!audio || !audio->mixer || !params || !params_read(params, &p) ||
		!params_fit(audio->mixer, &p))
		return false;
	AudioMixer *m = audio->mixer;
	uint32_t i;
	fnl_mutex_lock(&m->lock);
	const bool ok = voice_named(m, voice, &i) &&
					post(m, i, false, NULL, &p, false, 0, NULL);
	fnl_mutex_unlock(&m->lock);
	return ok;
}

uint32_t fnl_audio_voices_set(FnlAudio *audio, uint32_t count,
							  const uint32_t *voices,
							  const FnlAudioVoiceParams *params)
{
	if (!audio || !audio->mixer || count == 0 || !voices || !params)
		return 0;
	/* The program's own header's stride, which each entry must also say
	 * it is: params_read() judges what the size allows. No program's is
	 * longer than this library's, whose header fnl_audio_open() would
	 * refuse, and a size past it -- one never set -- would walk off the
	 * array. */
	const size_t stride = params->size;
	if (stride == 0 || stride > sizeof(FnlAudioVoiceParams) ||
		stride % FNL_ALIGNOF(FnlAudioVoiceParams) != 0)
		return 0;
	AudioMixer *m = audio->mixer;
	const unsigned char *at = (const unsigned char *)params;
	uint32_t set = 0;
	fnl_mutex_lock(&m->lock);
	for (uint32_t k = 0; k < count; k++, at += stride) {
		const FnlAudioVoiceParams *in = (const void *)at;
		FnlAudioVoiceParams p;
		uint32_t i;
		if (in->size != stride || !params_read(in, &p) ||
			!params_fit(m, &p) || !voice_named(m, voices[k], &i) ||
			!post(m, i, false, NULL, &p, false, 0, NULL))
			continue;
		set++;
	}
	fnl_mutex_unlock(&m->lock);
	return set;
}

bool fnl_audio_voice_seek(FnlAudio *audio, uint32_t voice, double frame)
{
	if (!audio || !audio->mixer || !isfinite(frame) || frame < 0.0)
		return false;
	/* Past every sound's end is past this one's: held there, so the place
	 * fits its 32.32. */
	if (frame > (double)SOUND_FRAMES_MAX)
		frame = (double)SOUND_FRAMES_MAX;
	AudioMixer *m = audio->mixer;
	uint32_t i;
	bool ok = false;
	fnl_mutex_lock(&m->lock);
	if (voice_named(m, voice, &i) && voice_busy(m, i) &&
		!m->slot[i].sound->stream) {
		Slot *slot = slot_open(m, i);
		slot->seek_play = slot->play;
		slot->seek_at = (uint64_t)(frame * 4294967296.0);
		slot_close(m, i);
		ok = true;
	}
	fnl_mutex_unlock(&m->lock);
	return ok;
}

void fnl_audio_voice_stop(FnlAudio *audio, uint32_t voice)
{
	if (!audio || !audio->mixer)
		return;
	AudioMixer *m = audio->mixer;
	uint32_t i;
	fnl_mutex_lock(&m->lock);
	if (voice_named(m, voice, &i) && voice_busy(m, i))
		(void)post(m, i, true, NULL, NULL, false, 0, NULL);
	fnl_mutex_unlock(&m->lock);
}

void fnl_audio_voice_fade_out(FnlAudio *audio, uint32_t voice, float seconds)
{
	if (!audio || !audio->mixer || !isfinite(seconds) || seconds < 0.0f)
		return;
	AudioMixer *m = audio->mixer;
	uint32_t i;
	fnl_mutex_lock(&m->lock);
	if (voice_named(m, voice, &i) && voice_busy(m, i)) {
		Slot *slot = slot_open(m, i);
		slot->fade_play = slot->play;
		slot->fade_s = seconds;
		slot_close(m, i);
	}
	fnl_mutex_unlock(&m->lock);
}

bool fnl_audio_voice_playing(FnlAudio *audio, uint32_t voice)
{
	if (!audio || !audio->mixer)
		return false;
	AudioMixer *m = audio->mixer;
	uint32_t i;
	fnl_mutex_lock(&m->lock);
	const bool busy = voice_named(m, voice, &i) && voice_busy(m, i);
	fnl_mutex_unlock(&m->lock);
	return busy;
}

bool fnl_audio_voice_heard(FnlAudio *audio, uint32_t voice)
{
	if (!audio || !audio->mixer)
		return false;
	AudioMixer *m = audio->mixer;
	/* A bare number is the audio thread's answer alone, with no lock; a
	 * handle is judged under it first. */
	if (voice >> VOICE_BITS == 0)
		return voice < m->count &&
			   fnl_atomic_load_bool(&m->slot[voice].heard);
	uint32_t i;
	fnl_mutex_lock(&m->lock);
	/* Until the audio thread has taken the play the answer is of the one it
	 * cut: voice_take() clears it, and then says whose voice it is. */
	const bool heard =
		voice_named(m, voice, &i) &&
		fnl_atomic_load_u32(&m->slot[i].taken) == m->slot[i].play &&
		fnl_atomic_load_bool(&m->slot[i].heard);
	fnl_mutex_unlock(&m->lock);
	return heard;
}

uint32_t fnl_audio_voices_playing(FnlAudio *audio, uint64_t *playing,
								  uint64_t *heard, uint32_t words)
{
	if (playing)
		memset(playing, 0, (size_t)words * sizeof *playing);
	if (heard)
		memset(heard, 0, (size_t)words * sizeof *heard);
	if (!audio || !audio->mixer)
		return 0;
	AudioMixer *m = audio->mixer;
	const uint64_t bits = (uint64_t)words * 64u;
	const uint32_t shown = bits < m->count ? (uint32_t)bits : m->count;
	uint32_t count = 0;
	fnl_mutex_lock(&m->lock);
	reap_all(m);
	/* What reap() found: every voice the control side posted to or the
	 * audio thread answered for since has been reaped. */
	for (uint32_t i = 0; i < m->count; i++) {
		if (m->state[i] != VOICE_BUSY)
			continue;
		count++;
		if (playing && i < shown)
			playing[i / 64] |= UINT64_C(1) << (i % 64);
	}
	if (heard)
		for (uint32_t i = 0; i < shown; i++)
			if (fnl_atomic_load_u32_relaxed(&m->slot[i].heard) != 0)
				heard[i / 64] |= UINT64_C(1) << (i % 64);
	fnl_mutex_unlock(&m->lock);
	return count;
}

/* The figures publish() left, read while their sequence stood still, run
 * on from when their period was mixed to now less the stream's latency:
 * the frame the ear has now. No further than two periods on, which is a
 * stream paused or a device that stopped calling, not a voice that moved. */
bool fnl_audio_voice_position(FnlAudio *audio, uint32_t voice, double *frames)
{
	if (!audio || !audio->mixer || !frames)
		return false;
	AudioMixer *m = audio->mixer;
	uint32_t i = 0, want = 0;
	bool busy = false;
	fnl_mutex_lock(&m->lock);
	if (voice_named(m, voice, &i) && voice_busy(m, i)) {
		busy = true;
		want = m->slot[i].play;
	}
	fnl_mutex_unlock(&m->lock);
	if (!busy)
		return false;
	Slot *slot = &m->slot[i];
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
	/* Begun, as the ear has it: a place behind the loop's start, once the
	 * place has come round it, is then the loop's last frames before its
	 * seam, and one behind 0, for a sound that does not loop or has yet
	 * to come round, the first frame still on its way. Not begun, it is
	 * how far is left. */
	if (since_first + run >= 0.0) {
		const double n = (double)(len & PUB_FRAMES);
		const double from = (double)((len >> PUB_FROM_SHIFT) & PUB_FRAMES);
		if ((len & PUB_LOOP) && n > from &&
			(at >= n || ((len & PUB_WRAPPED) && at < from))) {
			at = from + fmod(at - from, n - from);
			if (at < from)
				at += n - from;
		} else if (at < 0.0) {
			at = 0.0;
		} else if (!(len & PUB_LOOP) && n > 0.0 && at > n) {
			/* A buffered sound that does not loop ends at its length. */
			at = n;
		}
	}
	*frames = at;
	return true;
}
