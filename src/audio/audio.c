/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * fenestal.h *audio*: the descriptor judged, the backend chosen -- the
 * system's own, or the one named -- the null stream where it will not
 * open, and what every stream shares.
 *
 * The null stream is a thread that asks for a period on the monotonic
 * clock -- the one asked for, 1 ms at least, else 10 ms -- as a device
 * would, and has no buffer: nothing hears it, so its frames are counted
 * and not made. A program that keeps its time by the frames it is asked
 * for runs on it as on a device; one that wants to know says no_fallback.
 */

#include "core/app.h"

#include "audio/audio.h"

#include <float.h>
#include <math.h>

/* The null stream's period: 10 ms, as a desktop mixer's quantum. */
#define NULL_PERIOD_S 0.010
/* The shortest it takes: a millisecond, a thousand wakes a second, where a
 * period of a frame would be a thread that never sleeps. */
#define NULL_PERIOD_MIN_S 0.001
/* Behind by this many periods -- a stopped process, a suspend -- the null
 * stream starts again from now rather than calling to catch up. */
#define NULL_STALL_PERIODS 10
/* The most fnl_audio_close() waits past the fade's two periods for the
 * device to say it played it, and then for the fade to be heard. */
#define CLOSE_FADE_WAIT_S 0.1
/* The fade no shorter than this, whatever the device asks for at a time. */
#define CLOSE_FADE_LEAST_S 0.005

static const char *const BACKEND_NAMES[FNL_AUDIO_BACKEND_COUNT] = {
	"auto", "PipeWire", "WASAPI", "Core Audio", "null",
};

const AudioSpeaker *audio_layout(uint32_t channels)
{
	static const AudioSpeaker STEREO[] = { AUDIO_FL, AUDIO_FR };
	static const AudioSpeaker QUAD[] = { AUDIO_FL, AUDIO_FR, AUDIO_BL,
										 AUDIO_BR };
	static const AudioSpeaker FIVE[] = { AUDIO_FL,	AUDIO_FR, AUDIO_FC,
										 AUDIO_LFE, AUDIO_SL, AUDIO_SR };
	static const AudioSpeaker SEVEN[] = { AUDIO_FL, AUDIO_FR, AUDIO_FC,
										  AUDIO_LFE, AUDIO_BL, AUDIO_BR,
										  AUDIO_SL, AUDIO_SR };
	switch (channels) {
	case 4:
		return QUAD;
	case 6:
		return FIVE;
	case 8:
		return SEVEN;
	default:
		return STEREO;
	}
}

/* One channel made at the start of `out`, spread to two from the end back,
 * so that no sample is overwritten before it is read: a loop for each
 * sample width, since a copy of a width known only at run time is a call
 * a sample on the audio thread. */
static void spread_mono(void *out, uint32_t frames, size_t bytes)
{
	/* Each through its own type, as the program wrote it. */
	if (bytes == sizeof(float)) {
		float *b = out;
		for (uint32_t i = frames; i-- > 0;)
			b[2 * (size_t)i] = b[2 * (size_t)i + 1] = b[i];
	} else {
		int16_t *b = out;
		for (uint32_t i = frames; i-- > 0;)
			b[2 * (size_t)i] = b[2 * (size_t)i + 1] = b[i];
	}
}

/* The frames fnl_audio_set_paused()'s fade and fnl_audio_close()'s take:
 * a period, and no fewer than CLOSE_FADE_LEAST_S. */
static uint32_t fade_length(const FnlAudio *s)
{
	const uint32_t least =
		(uint32_t)((double)s->info.rate * CLOSE_FADE_LEAST_S);
	const uint32_t n = s->info.period > least ? s->info.period : least;
	return n ? n : 1;
}

/* `out` faded on from where the fade stands to silence, or made silence
 * where the fade is done: a stream cut where it stands clicks. The fade is
 * frames counted across calls, as long as a period and no shorter than
 * CLOSE_FADE_LEAST_S, since a device may ask for a handful at a time. True
 * once it is done. */
static bool fade_out(FnlAudio *s, void *out, uint32_t frames)
{
	if (s->fade_frames == 0)
		s->fade_frames = fade_length(s);
	const uint32_t ch = s->device_channels;
	const float inv = 1.0f / (float)s->fade_frames;
	for (uint32_t i = 0; i < frames && out; i++) {
		const uint32_t at = s->fade_done + i;
		const float g =
			at < s->fade_frames ? 1.0f - (float)(at + 1) * inv : 0.0f;
		for (uint32_t c = 0; c < ch; c++) {
			const size_t k = (size_t)i * ch + c;
			if (s->info.sample == FNL_AUDIO_F32)
				((float *)out)[k] *= g;
			else
				((int16_t *)out)[k] = (int16_t)((float)((int16_t *)out)[k] * g);
		}
	}
	const uint32_t left = s->fade_frames - s->fade_done;
	s->fade_done += frames < left ? frames : left;
	return s->fade_done >= s->fade_frames;
}

/* `g` a step towards `to`, not past it. */
static float step_to(float g, float to, float step)
{
	return to > g ? fminf(g + step, to) : fmaxf(g - step, to);
}

/* `out` at the pause's gain, moving towards `pause_to`, 0 or 1, times the
 * stream's own (fnl_audio_set_gain()), moving towards `gain_to`: each a
 * step a frame, as a whole swing takes fade_length(), since either changed
 * where it stands clicks. One pass for both, and none for a stream at 1
 * and 1, or held silent. */
static void level_apply(FnlAudio *s, void *out, uint32_t frames,
						float pause_to, float gain_to)
{
	float p = s->pause_gain, v = s->gain;
	if (p == pause_to && v == gain_to && (p * v == 1.0f || p == 0.0f))
		return;
	const float step = 1.0f / (float)fade_length(s);
	const uint32_t ch = s->device_channels;
	for (uint32_t i = 0; i < frames; i++) {
		p = step_to(p, pause_to, step);
		v = step_to(v, gain_to, step);
		const float g = p * v;
		for (uint32_t c = 0; c < ch; c++) {
			const size_t k = (size_t)i * ch + c;
			if (s->info.sample == FNL_AUDIO_F32)
				((float *)out)[k] *= g;
			else
				((int16_t *)out)[k] = (int16_t)((float)((int16_t *)out)[k] * g);
		}
	}
	s->pause_gain = p;
	s->gain = v;
}

/* ---- the capture (fnl_audio_capture_start()) ----------------------------
 *
 * Kept a second a block, each allocated as the one before it fills: a buffer
 * that doubled would copy the whole take on the thread that must be back
 * within the period. The lock is taken there only while a capture runs
 * (FnlAudio::capturing), and held elsewhere for a pointer's exchange. */

typedef struct CapBlock {
	struct CapBlock *next;
	float s[];
} CapBlock;

typedef struct AudioCapture {
	char     *path;
	CapBlock *head, *tail;
	uint32_t  used;       /* frames in the last block, of `rate` */
	uint64_t  frames;     /* in all of them */
	uint32_t  channels, rate;
	uint64_t  first;      /* the stream frame of the first */
	const char *full;     /* why nothing more is kept, or NULL */
} AudioCapture;

/* The frames a WAV's 32-bit sizes can count, past its 36 bytes of header. */
static uint64_t wav_most(uint32_t channels)
{
	return (UINT32_MAX - 36u) / (4u * (uint64_t)channels);
}

/* Room for the frame after the last, or NULL with `full` said. */
static float *capture_room(AudioCapture *c)
{
	if (!c->tail || c->used == c->rate) {
		CapBlock *b = NULL;
		if (c->frames >= wav_most(c->channels))
			c->full = "a WAV holds no more";
		else if (!(b = malloc(sizeof *b + (size_t)c->rate * c->channels *
												sizeof(float))))
			c->full = "out of memory";
		if (!b)
			return NULL;
		b->next = NULL;
		if (c->tail)
			c->tail->next = b;
		else
			c->head = b;
		c->tail = b;
		c->used = 0;
	}
	return c->tail->s + (size_t)c->used * c->channels;
}

/* `frames` more of `out`, or of silence where it is NULL. */
static void capture_put(AudioCapture *c, const FnlAudio *s, const void *out,
						uint32_t frames)
{
	const uint32_t ch   = c->channels;
	const bool f32      = s->info.sample == FNL_AUDIO_F32;
	const uint64_t most = wav_most(ch);
	for (uint32_t done = 0; done < frames && !c->full;) {
		float *dst = capture_room(c);
		if (!dst)
			return;
		uint32_t n = c->rate - c->used;
		if (n > frames - done)
			n = frames - done;
		if (n > most - c->frames)
			n = (uint32_t)(most - c->frames);
		const size_t at = (size_t)done * ch, count = (size_t)n * ch;
		if (!out)
			memset(dst, 0, count * sizeof *dst);
		else if (f32)
			memcpy(dst, (const float *)out + at, count * sizeof *dst);
		else
			for (size_t i = 0; i < count; i++)
				dst[i] = (float)((const int16_t *)out)[at + i] *
						 (1.0f / 32768.0f);
		c->used   += n;
		c->frames += n;
		done      += n;
		if (c->frames == most)
			c->full = "a WAV holds no more";
	}
}

/* Every frame the stream counts, so that a sample's place in the file is its
 * frame on the stream's clock: those skipped, and a period nothing was made
 * for, are silence. */
static void capture_append(FnlAudio *s, const void *out, uint32_t frames,
						   uint32_t skipped)
{
	if (!fnl_atomic_load_bool(&s->capturing))
		return;
	fnl_mutex_lock(&s->cap_lock);
	AudioCapture *c = s->cap;
	if (c && frames + skipped > 0) {
		if (!c->frames)
			c->first = fnl_atomic_load_u64(&s->frames);
		capture_put(c, s, NULL, skipped);
		capture_put(c, s, out, frames);
	}
	fnl_mutex_unlock(&s->cap_lock);
}

static void capture_free(AudioCapture *c)
{
	if (!c)
		return;
	for (CapBlock *b = c->head, *next; b; b = next) {
		next = b->next;
		free(b);
	}
	free(c->path);
	free(c);
}

bool fnl_audio_capture_start(FnlAudio *audio, const char *wav_path)
{
	FnlAudio *s = audio;
	if (!s || !wav_path || !wav_path[0])
		return false;
	AudioCapture *c = calloc(1, sizeof *c);
	if (!c)
		return false;
	const size_t len = strlen(wav_path) + 1;
	c->path = malloc(len);
	if (!c->path) {
		free(c);
		return false;
	}
	memcpy(c->path, wav_path, len);
	c->channels = s->device_channels;
	c->rate     = s->info.rate;
	c->first    = fnl_atomic_load_u64(&s->frames);
	fnl_mutex_lock(&s->cap_lock);
	const bool taken = s->cap != NULL;
	if (!taken) {
		s->cap = c;
		fnl_atomic_store_bool(&s->capturing, true);
	}
	fnl_mutex_unlock(&s->cap_lock);
	if (taken)
		capture_free(c);
	return !taken;
}

static bool wav_le32(FILE *f, uint32_t v)
{
	const unsigned char b[4] = { (unsigned char)v, (unsigned char)(v >> 8),
								 (unsigned char)(v >> 16),
								 (unsigned char)(v >> 24) };
	return fwrite(b, 1, 4, f) == 4;
}

static bool wav_le16(FILE *f, uint16_t v)
{
	const unsigned char b[2] = { (unsigned char)v, (unsigned char)(v >> 8) };
	return fwrite(b, 1, 2, f) == 2;
}

static bool wav_write(FILE *f, const AudioCapture *c)
{
	const uint32_t data = (uint32_t)(c->frames * c->channels * 4u);
	bool ok = fwrite("RIFF", 1, 4, f) == 4 && wav_le32(f, 36u + data) &&
			  fwrite("WAVEfmt ", 1, 8, f) == 8 && wav_le32(f, 16) &&
			  wav_le16(f, 3) && /* IEEE float */
			  wav_le16(f, (uint16_t)c->channels) && wav_le32(f, c->rate) &&
			  wav_le32(f, c->rate * c->channels * 4u) &&
			  wav_le16(f, (uint16_t)(c->channels * 4u)) && wav_le16(f, 32) &&
			  fwrite("data", 1, 4, f) == 4 && wav_le32(f, data);
	for (const CapBlock *b = c->head; ok && b; b = b->next) {
		const size_t n = (size_t)(b->next ? c->rate : c->used) * c->channels;
		ok = fwrite(b->s, sizeof *b->s, n, f) == n;
	}
	return ok;
}

int64_t fnl_audio_capture_stop(FnlAudio *audio)
{
	FnlAudio *s = audio;
	if (!s)
		return -1;
	fnl_mutex_lock(&s->cap_lock);
	AudioCapture *c = s->cap;
	s->cap = NULL;
	fnl_atomic_store_bool(&s->capturing, false);
	fnl_mutex_unlock(&s->cap_lock);
	if (!c)
		return -1;
	int64_t frames = -1;
	FILE *f = app_fopen(c->path, "wb");
	if (f) {
		const bool wrote = wav_write(f, c);
		if (fclose(f) == 0 && wrote)
			frames = (int64_t)c->frames;
	}
	if (c->full)
		fnl_log(FNL_LOG_WARN, "audio: the capture ended early, after %.1f s: "
							  "%s", (double)c->frames / (double)c->rate,
				c->full);
	capture_free(c);
	return frames;
}

uint64_t fnl_audio_capture_first_frame(const FnlAudio *audio)
{
	const FnlAudio *s = audio;
	if (!s)
		return 0;
	fnl_mutex_lock((FnlMutex *)&s->cap_lock);
	const AudioCapture *c = s->cap;
	const uint64_t first = c ? c->first : 0;
	fnl_mutex_unlock((FnlMutex *)&s->cap_lock);
	return first;
}

void audio_finite(float *buf, size_t n)
{
	for (size_t j = 0; j < n; j++)
		if (!(fabsf(buf[j]) <= FLT_MAX))
			buf[j] = 0.0f;
}

void audio_run(FnlAudio *s, void *out, uint32_t frames, uint32_t skipped)
{
	/* Paused, the stream fades out first, and is held -- no fill, the
	 * voices standing still -- once it is silent; unpaused, it fades in
	 * from there. Nobody hears the null stream, and nothing has been heard
	 * before the first period: those go to where they are told at once. */
	const float to = fnl_atomic_load_bool(&s->paused) ? 0.0f : 1.0f;
	const float gain_to = bits_float(fnl_atomic_load_u32(&s->gain_want));
	if (!out || fnl_atomic_load_u64(&s->frames) == 0) {
		s->pause_gain = to;
		s->gain = gain_to;
	}
	const bool paused = to == 0.0f && s->pause_gain == 0.0f;
	fnl_atomic_store_bool(&s->silent, paused);
	if (out) {
		const size_t bytes = audio_sample_bytes(s);
		if (paused || !s->fill) {
			memset(out, 0, (size_t)frames * s->device_channels * bytes);
		} else {
			s->fill(s->user, out, frames, skipped);
			if (s->info.sample == FNL_AUDIO_F32)
				audio_finite(out, (size_t)frames * s->info.channels);
			if (s->info.channels == 1)
				spread_mono(out, frames, bytes);
		}
	} else if (!paused && s->fill) {
		s->fill(s->user, NULL, frames, skipped);
	}
	/* The voices over what the program made, in the device's channels. */
	if (s->mixer)
		mixer_run(s, out, frames, skipped, paused);
	/* The pause's fade and the stream's gain over the whole, after the
	 * voices' limiter: a gain is 1 at most, so nothing it leaves passes
	 * full scale. */
	if (out)
		level_apply(s, out, frames, to, gain_to);
	/* fnl_audio_close()'s fade, over everything: the period after the ask
	 * ramps to silence, and the ones after are silence. */
	const uint32_t closing = fnl_atomic_load_u32(&s->closing);
	if (closing == 2 && out)
		memset(out, 0,
			   (size_t)frames * s->device_channels * audio_sample_bytes(s));
	else if (closing == 1 && fade_out(s, out, frames))
		fnl_atomic_store_u32(&s->closing, 2);
	capture_append(s, out, frames, skipped);
	/* One writer at a time -- the stream's thread, or the service's and the
	 * watch's taking turns by `filling` -- so a load and a store make the
	 * sum. */
	fnl_atomic_store_u64(&s->frames, fnl_atomic_load_u64(&s->frames) +
										 frames + skipped);
}

/* ---- the null stream --------------------------------------------------- */

typedef struct {
	FnlThread thread;
	FnlMutex lock;
	FnlCond cond;
	bool stop;
} NullStream;

static void *null_run(void *arg)
{
	FnlAudio *s = arg;
	NullStream *n = s->impl;
	const double period = (double)s->info.period / (double)s->info.rate;
	double deadline = now_seconds();
	fnl_mutex_lock(&n->lock);
	while (!n->stop) {
		fnl_mutex_unlock(&n->lock);
		audio_run(s, NULL, s->info.period, 0);
		fnl_mutex_lock(&n->lock);
		deadline += period;
		double now = now_seconds();
		if (deadline + NULL_STALL_PERIODS * period < now)
			deadline = now;
		while (!n->stop && deadline > now &&
			   fnl_cond_wait_for(&n->cond, &n->lock, deadline - now))
			now = now_seconds();
	}
	fnl_mutex_unlock(&n->lock);
	return NULL;
}

static void null_close(FnlAudio *s)
{
	NullStream *n = s->impl;
	fnl_mutex_lock(&n->lock);
	n->stop = true;
	fnl_cond_signal(&n->cond);
	fnl_mutex_unlock(&n->lock);
	fnl_thread_join(n->thread);
	fnl_cond_destroy(&n->cond);
	fnl_mutex_destroy(&n->lock);
	free(n);
	s->impl = NULL;
}

bool audio_open_null(FnlAudio *s)
{
	NullStream *n = calloc(1, sizeof *n);
	if (!n)
		return false;
	s->impl = n;
	s->close = null_close;
	s->info.backend = FNL_AUDIO_NULL;
	/* The period asked for, as a device would take it -- no shorter than
	 * NULL_PERIOD_MIN_S, as no device's is -- else 10 ms. */
	const uint32_t least =
		(uint32_t)((double)s->info.rate * NULL_PERIOD_MIN_S + 0.5);
	s->info.period =
		s->want_period
			? (s->want_period > least ? s->want_period : least)
			: (uint32_t)((double)s->info.rate * NULL_PERIOD_S + 0.5);
	fnl_atomic_store_u64(&s->latency_ns, (uint64_t)s->info.period *
											 1000000000u / s->info.rate);
	fnl_mutex_init(&n->lock);
	fnl_cond_init(&n->cond);
	if (!fnl_thread_start(&n->thread, null_run, s)) {
		fnl_cond_destroy(&n->cond);
		fnl_mutex_destroy(&n->lock);
		free(n);
		s->impl = NULL;
		return false;
	}
	return true;
}

/* ---- the watch --------------------------------------------------------- */

/* A service quiet for this long has nothing to play on: a few periods of any
 * device's. A stream that has never been called is given longer, since a
 * service may take a moment to start one. */
#define WATCH_QUIET_S 0.25
#define WATCH_FIRST_S 1.0
/* How long FNL_FAULT=audio-service-quiet drops the service's calls: long
 * enough for the watch to take over, short enough to see it hand back. */
#define WATCH_FAULT_S 2.0

struct AudioWatch {
	FnlThread thread;
	FnlMutex lock;
	FnlCond cond;
	bool stop; /* under lock */
};

static uint64_t now_ns(void)
{
	return (uint64_t)(now_seconds() * 1e9);
}

void audio_serve(FnlAudio *s, void *out, uint32_t frames, uint32_t skipped)
{
	const uint64_t now = now_ns();
	const size_t bytes =
		(size_t)frames * s->device_channels * audio_sample_bytes(s);
	if (now < fnl_atomic_load_u64(&s->quiet_until_ns)) {
		if (out)
			memset(out, 0, bytes);
		return;
	}
	fnl_atomic_store_u32(&s->served_frames, frames);
	fnl_atomic_store_u64(&s->served_ns, now);
	/* Never waited for: a fill of the watch's is a call's length, and this
	 * period is then silence rather than late. A turn not taken is handed
	 * back at once, so the other side never finds it held for a memset. */
	const bool mine = fnl_atomic_add_u32(&s->filling, 1) == 0;
	if (mine) {
		/* Under the turn, so the watch can tell a fill it lost to this
		 * one from a period this call gave up to silence. */
		fnl_atomic_add_u32(&s->served_fills, 1);
		if (fnl_atomic_load_bool(&s->covered)) {
			fnl_atomic_store_bool(&s->covered, false);
			skipped = 0;
		}
		audio_run(s, out, frames, skipped);
	}
	fnl_atomic_add_u32(&s->filling, UINT32_MAX);
	if (!mine && out)
		memset(out, 0, bytes);
}

/* The stream's clock kept while the service calls nothing -- PipeWire or
 * Core Audio with no output left at all, or a service that died -- as the
 * null stream keeps it, from the time the calls stopped, and handed back
 * when they start again. Waits on its condition otherwise, woken only to
 * look again when the service could next have fallen quiet. */
static void *watch_run(void *arg)
{
	FnlAudio *s = arg;
	struct AudioWatch *w = s->watch;
	const double rate = (double)s->info.rate;
	/* PipeWire's period is the one the program wished for, which may be a
	 * frame: no shorter here than the null stream's. */
	const uint32_t least = (uint32_t)(NULL_PERIOD_MIN_S * rate + 0.5);
	const uint32_t own =
		s->info.period ? s->info.period : (uint32_t)(NULL_PERIOD_S * rate);
	const uint32_t frames = own > least ? own : least;
	const double period   = (double)frames / rate;
	const char *const name = BACKEND_NAMES[s->info.backend];
	const double quiet =
		4.0 * period > WATCH_QUIET_S ? 4.0 * period : WATCH_QUIET_S;
	const double opened = now_seconds();
	double deadline = 0.0; /* the next period while covering, else 0 */
	fnl_mutex_lock(&w->lock);
	while (!w->stop) {
		const double now = now_seconds();
		const uint32_t fills = fnl_atomic_load_u32(&s->served_fills);
		const uint64_t ns = fnl_atomic_load_u64(&s->served_ns);
		const double last = ns ? (double)ns * 1e-9 : opened;
		const double due = ns ? last + quiet : opened + WATCH_FIRST_S;
		if (now < due) {
			if (deadline > 0.0)
				fnl_log(FNL_LOG_INFO, "audio: %s calls again", name);
			deadline = 0.0;
			(void)fnl_cond_wait_for(&w->cond, &w->lock, due - now);
			continue;
		}
		uint32_t skipped = 0;
		if (deadline <= 0.0) {
			fnl_log(FNL_LOG_WARN, "audio: %s has called nothing for %.0f ms; "
								  "the stream's clock goes on without it",
					name, (now - last) * 1e3);
			/* The time since the last call, less the period that call
			 * filled, or since the open, is time the clock has not
			 * counted -- a second or more of it a suspend, from which the
			 * clock starts again at now, as the null stream's does. */
			const uint32_t filled = fnl_atomic_load_u32(&s->served_frames);
			const double gap = now - last - (ns ? (double)filled / rate : 0.0);
			if (gap > 0.0 && gap < (ns ? 1.0 : WATCH_FIRST_S + 1.0))
				skipped = (uint32_t)(gap * rate);
			deadline = now;
		}
		fnl_mutex_unlock(&w->lock);
		/* A service fill may have come between the count read above and the
		 * turn taken here: the service's frames stand for the period, and this
		 * one is passed over. A service call that found this turn held
		 * made silence and advanced no frame, so this fill is the period's
		 * one -- and the service's next call, finding `served_ns` fresh,
		 * ends the covering. */
		if (fnl_atomic_add_u32(&s->filling, 1) == 0) {
			if (fnl_atomic_load_u32(&s->served_fills) == fills) {
				audio_run(s, NULL, frames, skipped);
				fnl_atomic_store_bool(&s->covered, true);
			}
		}
		fnl_atomic_add_u32(&s->filling, UINT32_MAX);
		fnl_mutex_lock(&w->lock);
		deadline += period;
		const double after = now_seconds();
		if (deadline + NULL_STALL_PERIODS * period < after)
			deadline = after;
		if (deadline > after && !w->stop)
			(void)fnl_cond_wait_for(&w->cond, &w->lock, deadline - after);
	}
	fnl_mutex_unlock(&w->lock);
	return NULL;
}

/* The watch over a stream that has just opened on a service that leaves
 * its gaps uncounted. Without a thread for it, the stream is as before:
 * one line, and a gap that stops the clock. */
static void watch_start(FnlAudio *s)
{
	struct AudioWatch *w = calloc(1, sizeof *w);
	if (!w) {
		fnl_log(FNL_LOG_WARN, "audio: out of memory for the watch; a gap "
							  "in the service stops the stream's clock");
		return;
	}
	fnl_mutex_init(&w->lock);
	fnl_cond_init(&w->cond);
	s->watch = w;
	if (!fnl_thread_start(&w->thread, watch_run, s)) {
		fnl_log(FNL_LOG_WARN, "audio: no thread for the watch; a gap in "
							  "the service stops the stream's clock");
		fnl_cond_destroy(&w->cond);
		fnl_mutex_destroy(&w->lock);
		free(w);
		s->watch = NULL;
	}
}

static void watch_stop(FnlAudio *s)
{
	struct AudioWatch *w = s->watch;
	if (!w)
		return;
	fnl_mutex_lock(&w->lock);
	w->stop = true;
	fnl_cond_signal(&w->cond);
	fnl_mutex_unlock(&w->lock);
	fnl_thread_join(w->thread);
	fnl_cond_destroy(&w->cond);
	fnl_mutex_destroy(&w->lock);
	free(w);
	s->watch = NULL;
}

/* ---- choosing ---------------------------------------------------------- */

/* The system's own backend, which AUTO opens. */
#if defined(_WIN32)
#define AUDIO_SYSTEM FNL_AUDIO_WASAPI
#define AUDIO_HAVE_WASAPI 1
#elif defined(__APPLE__)
#define AUDIO_SYSTEM FNL_AUDIO_COREAUDIO
#define AUDIO_HAVE_COREAUDIO 1
#else
#define AUDIO_SYSTEM FNL_AUDIO_PIPEWIRE
#define AUDIO_HAVE_PIPEWIRE 1
#endif

/* One backend, or false where this system has none of that name: each
 * backend's file is compiled on its own system alone. */
static bool open_backend(FnlAudio *s, FnlAudioBackend b)
{
	switch (b) {
#if defined(AUDIO_HAVE_PIPEWIRE)
	case FNL_AUDIO_PIPEWIRE:
		return audio_open_pipewire(s);
#elif defined(AUDIO_HAVE_WASAPI)
	case FNL_AUDIO_WASAPI:
		return audio_open_wasapi(s);
#else
	case FNL_AUDIO_COREAUDIO:
		return audio_open_coreaudio(s);
#endif
	case FNL_AUDIO_NULL:
		return audio_open_null(s);
	default:
		fnl_log(FNL_LOG_WARN, "audio: %s is not this system's",
				BACKEND_NAMES[b]);
		return false;
	}
}

void audio_text_copy(char *dst, size_t cap, const char *src)
{
	if (!src)
		src = "";
	size_t n = strlen(src);
	if (n >= cap) {
		n = cap - 1;
		while (n > 0 && ((unsigned char)src[n] & 0xc0u) == 0x80u)
			n--;
	}
	memcpy(dst, src, n);
	dst[n] = '\0';
}

FnlResult fnl_audio_open(const FnlAudioDesc *desc, FnlAudio **out)
{
	if (!out)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_audio_open(): out is NULL");
	*out = NULL;
	if (!desc)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"fnl_audio_open(): desc is NULL");
	/* fnl_init()'s three tests of a descriptor's size, for its reasons. */
	if (desc->size > sizeof *desc)
		return fnl_fail(FNL_ERR_VERSION_MISMATCH,
						"FnlAudioDesc is %zu bytes; this build knows %zu",
						desc->size, sizeof *desc);
	if (!AUDIO_SIZE_OK(FnlAudioDesc, device, desc->size))
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlAudioDesc::size is %zu; pass sizeof "
						"(FnlAudioDesc)",
						desc->size);
	FnlAudioDesc d;
	memset(&d, 0, sizeof d);
	memcpy(&d, desc, desc->size);
	if (!app_header_accepted(d.header_version))
		return fnl_fail(FNL_ERR_VERSION_MISMATCH,
						"header is version %u.%u, library is %u.%u",
						d.header_version >> 16, (d.header_version >> 8) & 0xff,
						FNL_VERSION_MAJOR, FNL_VERSION_MINOR);
	if (d.voices > FNL_AUDIO_VOICES_MAX || d.mixed > d.voices ||
		d.buses > FNL_AUDIO_BUSES_MAX)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlAudioDesc: %u voices, %u mixed, %u buses; a stream "
						"has up to %u voices, as many mixed, and %u buses",
						d.voices, d.mixed, d.buses,
						(unsigned)FNL_AUDIO_VOICES_MAX,
						(unsigned)FNL_AUDIO_BUSES_MAX);
	if (d.rooms > FNL_AUDIO_ROOMS_MAX)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlAudioDesc: %u rooms; a stream has up to %u",
						d.rooms, (unsigned)FNL_AUDIO_ROOMS_MAX);
	/* Longer than any device's id, so no device there is: as one that is
	 * not there, the default or, where no_fallback, no stream. */
	if (d.device && strlen(d.device) >= FNL_AUDIO_DEVICE_TEXT) {
		if (d.no_fallback)
			return fnl_fail(FNL_ERR_UNSUPPORTED,
							"audio: FnlAudioDesc::device is longer than any "
							"device's id");
		fnl_log(FNL_LOG_WARN, "audio: FnlAudioDesc::device is longer than "
							  "any device's id; the default plays");
		d.device = NULL;
	}
	if (d.reserved > d.voices)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlAudioDesc: %u voices reserved of %u",
						d.reserved, d.voices);
	if (!d.fill && d.voices == 0)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlAudioDesc::fill is NULL and there are no voices");
	if ((unsigned)d.backend >= FNL_AUDIO_BACKEND_COUNT ||
		(unsigned)d.sample >= FNL_AUDIO_SAMPLE_COUNT)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlAudioDesc: no backend %d or sample format %d",
						(int)d.backend, (int)d.sample);
	const uint32_t rate = d.rate ? d.rate : 48000u;
	const uint32_t channels = d.channels ? d.channels : 2u;
	if (rate < 8000u || rate > 192000u || channels > AUDIO_CHANNELS_MAX ||
		(channels > 2u && channels % 2u != 0))
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlAudioDesc: %u Hz in %u channels is not a stream "
						"this takes",
						rate, channels);

	FnlAudio *s = calloc(1, sizeof *s);
	if (!s)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY, "out of memory for audio");
	s->info.sample = d.sample;
	s->info.rate = rate;
	s->info.channels = channels;
	s->device_channels = channels == 1 ? 2u : channels;
	s->fill = d.fill;
	s->user = d.user;
	/* A period of more than a second is no device's, and the backends'
	 * arithmetic is in 32 bits of frames. */
	s->want_period = d.period < rate ? d.period : rate;
	audio_text_copy(s->name, sizeof s->name,
					d.name && d.name[0] ? d.name : "Fenestal");
	audio_text_copy(s->want_device, sizeof s->want_device, d.device);
	s->strict = d.no_fallback;
	s->pause_gain = 1.0f;
	s->gain = 1.0f;
	fnl_atomic_store_u32(&s->gain_want, float_bits(1.0f));
	fnl_mutex_init(&s->dev_lock);
	fnl_mutex_init(&s->cap_lock);
	s->cap = NULL;
	/* Before the backend, which calls from its open on. */
	if (d.voices > 0 &&
		!mixer_create(s, d.voices, d.mixed ? d.mixed : d.voices,
					  d.buses ? d.buses : 1u, d.reserved,
					  d.rooms ? d.rooms : 1u, !d.no_limiter)) {
		fnl_mutex_destroy(&s->cap_lock);
		fnl_mutex_destroy(&s->dev_lock);
		free(s);
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY, "out of memory for audio");
	}

	const FnlAudioBackend want =
		d.backend == FNL_AUDIO_AUTO ? AUDIO_SYSTEM : d.backend;
	/* The site is read once fnl_init() has armed it: the stream needs no
	 * window, and arming it here would race a first fnl_init(). */
	bool ok = (want == FNL_AUDIO_NULL || !FNL_FAULT("no-audio-service")) &&
			   open_backend(s, want);
	if (!ok && want != FNL_AUDIO_NULL) {
		if (d.no_fallback) {
			mixer_destroy(s);
			fnl_mutex_destroy(&s->cap_lock);
			fnl_mutex_destroy(&s->dev_lock);
			free(s);
			return fnl_fail(FNL_ERR_UNSUPPORTED,
							"audio: %s would not open", BACKEND_NAMES[want]);
		}
		fnl_log(FNL_LOG_WARN,
				"audio: %s would not open; the sound is dropped",
				BACKEND_NAMES[want]);
		ok = audio_open_null(s);
	}
	if (!ok) {
		mixer_destroy(s);
		fnl_mutex_destroy(&s->cap_lock);
		fnl_mutex_destroy(&s->dev_lock);
		free(s);
		return fnl_fail(FNL_ERR_SYSTEM, "audio: no thread for the stream");
	}
	fnl_log(FNL_LOG_INFO, "audio: %s, %u Hz, %u channel%s, %u frames a "
						  "period, %u voices",
			BACKEND_NAMES[s->info.backend], s->info.rate, s->info.channels,
			s->info.channels == 1 ? "" : "s", s->info.period, d.voices);
	/* The services that call nothing while they have no device, and leave
	 * the gap uncounted; WASAPI's thread and the null stream keep their own
	 * time. */
	if (s->info.backend == FNL_AUDIO_PIPEWIRE ||
		s->info.backend == FNL_AUDIO_COREAUDIO) {
		if (FNL_FAULT("audio-service-quiet"))
			fnl_atomic_store_u64(&s->quiet_until_ns,
								 now_ns() + (uint64_t)(WATCH_FAULT_S * 1e9));
		watch_start(s);
	}
	*out = s;
	return FNL_OK;
}

void fnl_audio_close(FnlAudio *audio)
{
	if (!audio)
		return;
	/* Out without a click: a stream heard is faded over its next period --
	 * one paused and still fading out as well -- and closed once that
	 * period has had the device's latency to be heard, so what the device
	 * drops at its close is silence. Bounded, since a device that has
	 * stopped calling would never answer. */
	if (!fnl_atomic_load_bool(&audio->silent) &&
		audio->info.backend != FNL_AUDIO_NULL) {
		double period = (double)audio->info.period / (double)audio->info.rate;
		if (period < CLOSE_FADE_LEAST_S)
			period = CLOSE_FADE_LEAST_S;
		const double until = now_seconds() + 2.0 * period + CLOSE_FADE_WAIT_S;
		fnl_atomic_store_u32(&audio->closing, 1);
		while (fnl_atomic_load_u32(&audio->closing) != 2 &&
			   now_seconds() < until)
			fnl_sleep_seconds(0.001);
		if (fnl_atomic_load_u32(&audio->closing) == 2) {
			double heard =
				(double)fnl_atomic_load_u64(&audio->latency_ns) * 1e-9;
			if (heard > CLOSE_FADE_WAIT_S)
				heard = CLOSE_FADE_WAIT_S;
			fnl_sleep_seconds(heard);
		}
	}
	/* The watch first: with the service closed it would take the stream's
	 * silence for a gap. */
	watch_stop(audio);
	audio->close(audio);
	/* Nothing calls now: what the voices hold can be given up. */
	mixer_destroy(audio);
	capture_free(audio->cap);
	fnl_mutex_destroy(&audio->cap_lock);
	fnl_mutex_destroy(&audio->dev_lock);
	free(audio);
}

bool fnl_audio_info(const FnlAudio *audio, FnlAudioInfo *out)
{
	if (!audio || !out)
		return false;
	*out = audio->info;
	return true;
}

uint64_t fnl_audio_latency_ns(const FnlAudio *audio)
{
	return audio ? fnl_atomic_load_u64(&audio->latency_ns) : 0;
}

void fnl_audio_set_paused(FnlAudio *audio, bool paused)
{
	if (audio)
		fnl_atomic_store_bool(&audio->paused, paused);
}

bool fnl_audio_set_gain(FnlAudio *audio, float gain)
{
	if (!audio || !(gain >= 0.0f && gain <= 1.0f))
		return false;
	fnl_atomic_store_u32(&audio->gain_want, float_bits(gain));
	return true;
}

float fnl_audio_gain(const FnlAudio *audio)
{
	return audio ? bits_float(fnl_atomic_load_u32(&audio->gain_want)) : 0.0f;
}

uint64_t fnl_audio_frames(const FnlAudio *audio)
{
	return audio ? fnl_atomic_load_u64(&audio->frames) : 0;
}

/* ---- devices ----------------------------------------------------------- */

bool audio_device_add(AudioDeviceList *list, const char *id, const char *name,
					  bool is_default, uint32_t channels, uint32_t rate)
{
	if (list->n == list->cap) {
		const uint32_t cap = list->cap ? list->cap * 2 : 8;
		FnlAudioDevice *grown = realloc(list->item, cap * sizeof *grown);
		if (!grown)
			return false;
		list->item = grown;
		list->cap = cap;
	}
	FnlAudioDevice *d = &list->item[list->n++];
	memset(d, 0, sizeof *d);
	d->size = sizeof *d;
	audio_text_copy(d->id, sizeof d->id, id);
	audio_text_copy(d->name, sizeof d->name, name);
	/* A name is whatever the device, or a program that made one, says. The
	 * id is left as it is: the service is asked for the device by it. */
	text_one_line(d->name, '?');
	d->is_default = is_default;
	d->channels = channels;
	d->rate = rate;
	return true;
}

void audio_device_now(FnlAudio *s, const char *id, const char *name,
					  bool is_default, uint32_t channels, uint32_t rate)
{
	char was[FNL_AUDIO_DEVICE_TEXT];
	fnl_mutex_lock(&s->dev_lock);
	memcpy(was, s->dev.id, sizeof was);
	memset(&s->dev, 0, sizeof s->dev);
	s->dev.size = sizeof s->dev;
	audio_text_copy(s->dev.id, sizeof s->dev.id, id);
	audio_text_copy(s->dev.name, sizeof s->dev.name, name);
	text_one_line(s->dev.name, '?'); /* as audio_device_add()'s */
	s->dev.is_default = is_default;
	s->dev.channels = channels;
	s->dev.rate = rate;
	/* A first device, or the same one learnt again, is no move. */
	const bool moved = was[0] && strcmp(was, s->dev.id) != 0;
	fnl_mutex_unlock(&s->dev_lock);
	if (moved) {
		fnl_atomic_add_u32(&s->dev_moves, 1);
		fnl_log(FNL_LOG_INFO, "audio: on %s", name && name[0] ? name : id);
	}
}

/* `d` into the program's `out`, whose entries are `stride` bytes: its own
 * header's, the fields it knows, the rest zero. Each entry's `size` is left
 * the stride, not what was written, so an array handed back again is read
 * with the same stride. */
static void device_out(FnlAudioDevice *out, size_t stride,
					   const FnlAudioDevice *d)
{
	const size_t n = stride < sizeof *d ? stride : sizeof *d;
	memset(out, 0, stride);
	memcpy(out, d, n);
	out->size = stride;
}

/* The FnlAudioDevice a program's header may have: 1.2's or later, a
 * later one larger than this build's taking the fields it knows. */
static bool device_stride_ok(size_t size)
{
	return size >= AUDIO_SIZE_1_2(FnlAudioDevice, rate) &&
		   size % FNL_ALIGNOF(FnlAudioDevice) == 0;
}

uint32_t fnl_audio_devices(FnlAudioBackend backend, FnlAudioDevice *out,
						   uint32_t count)
{
	if (count > 0 && (!out || !device_stride_ok(out->size)))
		return 0;
	const FnlAudioBackend b =
		backend == FNL_AUDIO_AUTO ? AUDIO_SYSTEM : backend;
	AudioDeviceList list = { NULL, 0, 0 };
	bool ok = false;
	switch (b) {
#if defined(AUDIO_HAVE_PIPEWIRE)
	case FNL_AUDIO_PIPEWIRE:
		ok = audio_devices_pipewire(&list);
		break;
#elif defined(AUDIO_HAVE_WASAPI)
	case FNL_AUDIO_WASAPI:
		ok = audio_devices_wasapi(&list);
		break;
#else
	case FNL_AUDIO_COREAUDIO:
		ok = audio_devices_coreaudio(&list);
		break;
#endif
	default:
		break;
	}
	if (!ok) {
		free(list.item);
		return 0;
	}
	/* The default first, the rest in the system's order. */
	for (uint32_t k = 1; k < list.n; k++)
		if (list.item[k].is_default) {
			const FnlAudioDevice d = list.item[k];
			memmove(list.item + 1, list.item, k * sizeof d);
			list.item[0] = d;
			break;
		}
	const size_t stride = count > 0 ? out->size : 0;
	unsigned char *at = (unsigned char *)out;
	for (uint32_t k = 0; k < list.n && k < count; k++, at += stride)
		device_out((FnlAudioDevice *)(void *)at, stride, &list.item[k]);
	const uint32_t n = list.n;
	free(list.item);
	return n;
}

uint32_t fnl_audio_device(FnlAudio *audio, FnlAudioDevice *out)
{
	if (!audio || (out && !device_stride_ok(out->size)))
		return 0;
	if (out) {
		const size_t stride = out->size;
		fnl_mutex_lock(&audio->dev_lock);
		const FnlAudioDevice d = audio->dev;
		fnl_mutex_unlock(&audio->dev_lock);
		device_out(out, stride, &d);
		/* An empty one where the stream has learnt none. */
		if (!d.size)
			out->size = stride;
	}
	return fnl_atomic_load_u32(&audio->dev_moves);
}
