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
 * Every backend opens its device in stereo, whatever the program asked for:
 * one channel is made into the first half of the buffer and spread over two
 * in place (audio_run()), so no system's own upmix -- which Core Audio's
 * default unit does to the left channel alone -- decides where it plays.
 */

#ifndef FNL_AUDIO_H
#define FNL_AUDIO_H

#include "core/app.h"

/* The channels every device is opened with. */
#define AUDIO_DEVICE_CHANNELS 2u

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
	/* Written by the stream's thread, read anywhere. */
	FnlAtomicU64 latency_ns;
	FnlAtomicU64 frames;
	FnlAtomicBool paused;
	/* The watch (audio.c), for a service that stops calling while it has no
	 * device: the fill under way, the service's or the watch's -- one at a
	 * time, taken by whoever finds it 0 -- when the service last called, in
	 * ns, whether the watch made frames since, and until when the service's
	 * calls are dropped (FNL_FAULT=audio-service-quiet). NULL `watch` where
	 * the backend keeps its own time. */
	FnlAtomicU32 filling;
	FnlAtomicU64 served_ns;
	FnlAtomicU32 served_frames;
	FnlAtomicBool covered;
	FnlAtomicU64 quiet_until_ns;
	struct AudioWatch *watch;
	/* Stops the backend's thread, waits for a call under way, and frees
	 * what the backend made -- not the stream itself, which audio.c
	 * frees. */
	void (*close)(FnlAudio *s);
	void *impl;
};

/* The bytes of one sample of the stream's format. */
static inline size_t audio_sample_bytes(const FnlAudio *s)
{
	return s->info.sample == FNL_AUDIO_F32 ? sizeof(float) : sizeof(int16_t);
}

/* A device period: the program's `frames` into `out`, a buffer of
 * AUDIO_DEVICE_CHANNELS interleaved, or silence while paused; spread from
 * one channel to two where the program makes one. `out` NULL is the null
 * stream's, which makes nothing. The stream's clock moves on by `frames`
 * and `skipped`. On the backend's audio thread. */
void audio_run(FnlAudio *s, void *out, uint32_t frames, uint32_t skipped);

/* The same, from a service whose gaps the watch covers (PipeWire, Core
 * Audio): audio_run() unless the watch is in a fill of its own, when `out`
 * is made silence. A call after the watch made frames drops `skipped`,
 * which the watch counted. Real-time safe: a few atomics and the clock. */
void audio_serve(FnlAudio *s, void *out, uint32_t frames, uint32_t skipped);

/* Each backend's open: false, with one line through the log sink and
 * nothing left behind, where it cannot open here -- not this system's, no
 * runtime, no device. On success `close`, `impl`, info.period and the
 * latency are set and the device is calling audio_run() or, where its
 * gaps go uncounted, audio_serve(). */
bool audio_open_pipewire(FnlAudio *s);
bool audio_open_wasapi(FnlAudio *s);
bool audio_open_coreaudio(FnlAudio *s);
bool audio_open_null(FnlAudio *s);

#endif /* FNL_AUDIO_H */
