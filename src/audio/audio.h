/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The audio stream (fenestal.h *audio*) as each backend shares it: the part
 * audio.c reads, and the entry each backend's file opens with. A backend
 * names no window server and no graphics API, and the window's code names
 * no backend of this directory: a stream is not a window's.
 *
 * Every backend opens its device in the program's layout -- stereo, quad,
 * 5.1 or 7.1, the channels in the order fenestal.h gives, which is
 * WAVEFORMATEXTENSIBLE's -- and in stereo for mono: one channel is made
 * into the first half of the buffer and spread over two in place
 * (audio_run()), so no system's own upmix -- which Core Audio's default
 * unit does to the left channel alone -- decides where it plays.
 */

#ifndef FNL_AUDIO_H
#define FNL_AUDIO_H

#include "core/app.h"

/* The most channels a device is opened with: 7.1. */
#define AUDIO_CHANNELS_MAX 8u

/* The least `size` a program's header may give one of the audio structs:
 * through its 1.2 field `last`, the release that brought them all. Not
 * sizeof, which grows with the struct: a 1.2 program on a later library
 * passes 1.2's, and the fields after it read as their defaults. */
#define AUDIO_SIZE_1_2(type, last) \
	(offsetof(type, last) + sizeof(((const type *)0)->last))

/* A `size` a program's header may give `type`: 1.2's or later, no larger
 * than this build's, and a whole number of fields. */
#define AUDIO_SIZE_OK(type, last, size)                                       \
	((size) >= AUDIO_SIZE_1_2(type, last) && (size) <= sizeof(type) &&     \
	 (size) % FNL_ALIGNOF(type) == 0)

/* Where each channel of a layout is, by its index in a frame. */
typedef enum {
	AUDIO_FL,
	AUDIO_FR,
	AUDIO_FC,
	AUDIO_LFE,
	AUDIO_BL,
	AUDIO_BR,
	AUDIO_SL,
	AUDIO_SR,
} AudioSpeaker;

/* The speakers of a device of `channels` -- 2, 4, 6 or 8 -- in its order
 * (audio.c). */
const AudioSpeaker *audio_layout(uint32_t channels);

struct FnlAudio {
	/* What the program was given back: its own channel count, the backend
	 * that opened and the period it opened with. */
	FnlAudioInfo info;
	FnlAudioFillFn fill;
	void *user;
	/* The stream's name in the mixer, cut on a character boundary. */
	char name[128];
	/* FnlAudioDesc::period: 0 for the system's own. */
	uint32_t want_period;
	/* The channels the device is opened with: the program's, or 2 for
	 * mono. */
	uint32_t device_channels;
	/* Written by the stream's thread, read anywhere. */
	FnlAtomicU64 latency_ns;
	FnlAtomicU64 frames;
	FnlAtomicBool paused;
	/* fnl_audio_set_paused()'s fade (audio_run()): the gain the stream's
	 * thread has reached, 1 playing and 0 paused, and `silent` once it is
	 * 0 and the stream is held, which fnl_audio_close() reads. */
	float pause_gain;
	FnlAtomicBool silent;
	/* fnl_audio_set_gain()'s factor, a float's bits, any thread's; and the
	 * gain the stream's thread has reached towards it (audio_run()). */
	FnlAtomicU32 gain_want;
	float gain;
	/* fnl_audio_close()'s fade: 0 none, 1 asked for, 2 the fade made
	 * (audio_run()), every frame after it silence. The fade is
	 * `fade_frames` long, of which `fade_done` are made: the stream's
	 * thread's alone. */
	FnlAtomicU32 closing;
	uint32_t fade_frames, fade_done;
	/* The watch (audio.c), for a service that stops calling while it has no
	 * device: the fill under way, the service's or the watch's -- one at a
	 * time, taken by whoever finds it 0 -- when the service last called, in
	 * ns, whether the watch made frames since, and until when the service's
	 * calls are dropped (FNL_FAULT=audio-service-quiet). NULL `watch` where
	 * the backend keeps its own time. */
	FnlAtomicU32 filling;
	FnlAtomicU64 served_ns;
	FnlAtomicU32 served_frames;
	/* Raised with a service fill, so the watch tells a turn it lost to
	 * one the service took from one the service gave up to silence. */
	FnlAtomicU32 served_fills;
	FnlAtomicBool covered;
	FnlAtomicU64 quiet_until_ns;
	struct AudioWatch *watch;
	/* FnlAudioDesc::device, copied, empty for the default; and its
	 * no_fallback, which a backend that cannot find the device reads. */
	char want_device[FNL_AUDIO_DEVICE_TEXT];
	bool strict;
	/* What fnl_audio_device() answers, under dev_lock, which a backend
	 * writes through audio_device_now(); and the moves it has counted. */
	FnlMutex dev_lock;
	FnlAudioDevice dev;
	FnlAtomicU32 dev_moves;
	/* The voices (mixer.c), NULL for a stream without them. */
	struct AudioMixer *mixer;
	/* The mixed output kept for fnl_audio_capture_start() (audio.c), under
	 * cap_lock; NULL when none, which `capturing` tells the stream's
	 * thread without the lock. */
	FnlMutex cap_lock;
	struct AudioCapture *cap;
	FnlAtomicBool capturing;
	/* Stops the backend's thread, waits for a call under way, and frees
	 * what the backend made -- not the stream itself, which audio.c
	 * frees. */
	void (*close)(FnlAudio *s);
	void *impl;
};

/* A float through a 32-bit atomic. */
static inline uint32_t float_bits(float f)
{
	uint32_t u;
	memcpy(&u, &f, sizeof u);
	return u;
}

static inline float bits_float(uint32_t u)
{
	float f;
	memcpy(&f, &u, sizeof f);
	return f;
}

/* The bytes of one sample of the stream's format. */
static inline size_t audio_sample_bytes(const FnlAudio *s)
{
	return s->info.sample == FNL_AUDIO_F32 ? sizeof(float) : sizeof(int16_t);
}

/* A device period: the program's `frames` into `out`, a buffer of
 * device_channels interleaved, or silence while paused; spread from
 * one channel to two where the program makes one. `out` NULL is the null
 * stream's, which makes nothing. The stream's clock moves on by `frames`
 * and `skipped`. On the backend's audio thread. */
void audio_run(FnlAudio *s, void *out, uint32_t frames, uint32_t skipped);

/* The same, from a service whose gaps the watch covers (PipeWire, Core
 * Audio): audio_run() unless the watch is in a fill of its own, when `out`
 * is made silence. A call after the watch made frames drops `skipped`,
 * which the watch counted. Real-time safe: a few atomics and the clock. */
void audio_serve(FnlAudio *s, void *out, uint32_t frames, uint32_t skipped);

/* The voices (fenestal.h *audio voices*), in mixer.c. mixer_create()
 * before the backend opens, since it calls from then on; mixer_destroy()
 * once it has closed, giving up every sound a voice holds. */
bool mixer_create(FnlAudio *s, uint32_t voices, uint32_t mixed,
				  uint32_t buses, uint32_t reserved, uint32_t rooms,
				  bool limit);
void mixer_destroy(FnlAudio *s);

/* A period of the stream's voices on its audio thread, from audio_run():
 * each mixed into `out` -- device_channels interleaved, in the
 * stream's sample format, over what is there -- or moved on without a
 * sample made where `out` is NULL. `skipped` frames are moved on first,
 * silent. Paused, what the voices were told is taken and nothing moves.
 * Real-time safe: no lock waited for, no allocation. */
void mixer_run(FnlAudio *s, void *out, uint32_t frames, uint32_t skipped,
			   bool paused);

/* Each backend's open: false, with one line through the log sink and
 * nothing left behind, where it cannot open here -- not this system's, no
 * runtime, no device. On success `close`, `impl`, info.period and the
 * latency are set and the device is calling audio_run() or, where its
 * gaps go uncounted, audio_serve(). */
bool audio_open_pipewire(FnlAudio *s);
bool audio_open_wasapi(FnlAudio *s);
bool audio_open_coreaudio(FnlAudio *s);
bool audio_open_null(FnlAudio *s);

/* The devices a backend lists (fnl_audio_devices()), gathered as each
 * backend finds them, in any order, into an array audio.c owns. */
typedef struct {
	FnlAudioDevice *item;
	uint32_t n, cap;
} AudioDeviceList;

/* One more device; false, adding nothing, where there is no memory for it.
 * `id` and `name` UTF-8, cut on a character's boundary to fit. */
bool audio_device_add(AudioDeviceList *list, const char *id, const char *name,
					  bool is_default, uint32_t channels, uint32_t rate);

/* `src` into `dst`, at most `cap` - 1 bytes, cut before a UTF-8
 * continuation byte so no character is split; NULL is empty. */
void audio_text_copy(char *dst, size_t cap, const char *src);

/* `n` samples of a float stream, each that is not a number, or infinite, made
 * silence: the sound service mixes what it is handed into every other
 * program's sound. What a program's own decoder wrote in `fill` may hold one,
 * and so may what the mixer made, gains each finite having a product that is
 * not; the limiter, too, reads an infinite peak as a gain of 0 and makes it
 * NaN. One test a sample, over a block still in the cache. */
void audio_finite(float *buf, size_t n);

/* The device the stream plays on now, as its backend learns it: counted a
 * move where it differs from one the stream played on before. Never from
 * within a fill, which must not wait on dev_lock. WASAPI's thread, which
 * fills and also opens the device, calls it between fills, at an open or a
 * move, where it waits at most on a reader's copy of the device's text. */
void audio_device_now(FnlAudio *s, const char *id, const char *name,
					  bool is_default, uint32_t channels, uint32_t rate);

/* Each backend's devices into `list`: false where it cannot say -- no
 * runtime, no service -- leaving the list as it was. */
bool audio_devices_pipewire(AudioDeviceList *list);
bool audio_devices_wasapi(AudioDeviceList *list);
bool audio_devices_coreaudio(AudioDeviceList *list);

#endif /* FNL_AUDIO_H */
