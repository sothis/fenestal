/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The audio stream on PipeWire (Linux, FreeBSD): libpipewire-0.3 opened at
 * run time (core/dynlib.h), so a machine without it runs on the null
 * stream. One playback stream in the program's sample format, rate and
 * layout -- stereo for mono -- with each channel's position, which
 * PipeWire converts and remaps for the device; its process callback
 * runs on PipeWire's real-time data thread (PW_STREAM_FLAG_RT_PROCESS) and
 * fills the buffer through audio_serve(): with no device left the graph
 * calls nothing, and audio.c's watch keeps the stream's clock meanwhile.
 *
 * No PipeWire header is included: what of its ABI the stream uses is
 * declared here, as the X11 backend encodes the requests it needs, so that
 * a tree builds where the headers are not installed -- the FreeBSD sysroot,
 * the ARM cross tree. Every struct here is one the library allocates and
 * this file reads, or one it reads by a size it is told (pw_time), and the
 * declarations stop at the last field read. The values are PipeWire 1.6's
 * headers', unchanged since 0.3.50, the first release with
 * pw_stream_get_time_n() and pw_time::buffered.
 *
 * The format is an SPA pod, built here word by word in the layout
 * spa_format_audio_raw_build() makes: an object of type Format and id
 * EnumFormat, with the media type, subtype, sample format, rate, channel
 * count and positions as properties, each value padded to 8 bytes.
 */

#include "core/app.h"

#include "audio/audio.h"
#include "core/dynlib.h"

#if !defined(_WIN32) && !defined(__APPLE__)

/* ---- PipeWire's ABI, as far as this file uses it ----------------------- */

struct pw_thread_loop;
struct pw_loop;
struct pw_properties;
struct pw_stream;
struct spa_dict;

struct spa_pod {
	uint32_t size;
	uint32_t type;
};

struct spa_chunk {
	uint32_t offset;
	uint32_t size;
	int32_t stride;
	int32_t flags;
};

struct spa_data {
	uint32_t type;
	uint32_t flags;
	int64_t fd;
	uint32_t mapoffset;
	uint32_t maxsize;
	void *data;
	struct spa_chunk *chunk;
};

struct spa_buffer {
	uint32_t n_metas;
	uint32_t n_datas;
	void *metas;
	struct spa_data *datas;
};

struct pw_buffer {
	struct spa_buffer *buffer;
	void *user_data;
	uint64_t size;
	uint64_t requested;
};

struct pw_time {
	int64_t now;
	struct {
		uint32_t num, denom;
	} rate;
	uint64_t ticks;
	int64_t delay;
	uint64_t queued;
	uint64_t buffered;
};

/* enum pw_stream_state */
#define PW_STATE_ERROR     (-1)
#define PW_STATE_UNCONNECTED 0
#define PW_STATE_PAUSED    2
#define PW_STATE_STREAMING 3

#define PW_DIRECTION_OUTPUT 1u
#define PW_ID_ANY           0xffffffffu
/* AUTOCONNECT | MAP_BUFFERS | RT_PROCESS */
#define PW_STREAM_FLAGS ((1u << 0) | (1u << 2) | (1u << 4))

/* struct pw_stream_events at version 2: eleven entries after the version,
 * of which two are set. */
#define PW_VERSION_STREAM_EVENTS 2u
struct pw_stream_events {
	uint32_t version;
	void (*destroy)(void *data);
	void (*state_changed)(void *data, int old, int state, const char *error);
	void (*control_info)(void *data, uint32_t id, const void *control);
	void (*io_changed)(void *data, uint32_t id, void *area, uint32_t size);
	void (*param_changed)(void *data, uint32_t id, const struct spa_pod *p);
	void (*add_buffer)(void *data, struct pw_buffer *buffer);
	void (*remove_buffer)(void *data, struct pw_buffer *buffer);
	void (*process)(void *data);
	void (*drained)(void *data);
	void (*command)(void *data, const void *command);
	void (*trigger_done)(void *data);
};

/* SPA's types and ids for the format pod. */
#define SPA_TYPE_ID            3u
#define SPA_TYPE_INT           4u
#define SPA_TYPE_ARRAY         13u
#define SPA_TYPE_OBJECT        15u
#define SPA_TYPE_OBJECT_FORMAT 0x40003u
#define SPA_PARAM_ENUM_FORMAT  3u
#define SPA_FORMAT_MEDIA_TYPE    1u
#define SPA_FORMAT_MEDIA_SUBTYPE 2u
#define SPA_FORMAT_AUDIO_FORMAT   0x10001u
#define SPA_FORMAT_AUDIO_RATE     0x10003u
#define SPA_FORMAT_AUDIO_CHANNELS 0x10004u
#define SPA_FORMAT_AUDIO_POSITION 0x10005u
#define SPA_MEDIA_TYPE_AUDIO   1u
#define SPA_MEDIA_SUBTYPE_RAW  1u
/* Little-endian, as every target of this library is. */
#define SPA_AUDIO_FORMAT_S16_LE 259u
#define SPA_AUDIO_FORMAT_F32_LE 283u
#define SPA_AUDIO_CHANNEL_FL   3u
#define SPA_AUDIO_CHANNEL_FR   4u
#define SPA_AUDIO_CHANNEL_FC   5u
#define SPA_AUDIO_CHANNEL_LFE  6u
#define SPA_AUDIO_CHANNEL_SL   7u
#define SPA_AUDIO_CHANNEL_SR   8u
#define SPA_AUDIO_CHANNEL_RL   12u
#define SPA_AUDIO_CHANNEL_RR   13u

/* audio.h's speakers as SPA's channels: its back pair is SPA's rear. */
static const uint32_t SPA_POSITION[AUDIO_CHANNELS_MAX] = {
	[AUDIO_FL] = SPA_AUDIO_CHANNEL_FL, [AUDIO_FR] = SPA_AUDIO_CHANNEL_FR,
	[AUDIO_FC] = SPA_AUDIO_CHANNEL_FC, [AUDIO_LFE] = SPA_AUDIO_CHANNEL_LFE,
	[AUDIO_BL] = SPA_AUDIO_CHANNEL_RL, [AUDIO_BR] = SPA_AUDIO_CHANNEL_RR,
	[AUDIO_SL] = SPA_AUDIO_CHANNEL_SL, [AUDIO_SR] = SPA_AUDIO_CHANNEL_SR,
};

/* ---- the library, opened once ------------------------------------------ */

static struct {
	void (*init)(int *argc, char ***argv);
	struct pw_thread_loop *(*loop_new)(const char *name,
									   const struct spa_dict *props);
	void (*loop_destroy)(struct pw_thread_loop *loop);
	int (*loop_start)(struct pw_thread_loop *loop);
	void (*loop_stop)(struct pw_thread_loop *loop);
	void (*loop_lock)(struct pw_thread_loop *loop);
	void (*loop_unlock)(struct pw_thread_loop *loop);
	int (*loop_timed_wait)(struct pw_thread_loop *loop, int wait_max_sec);
	void (*loop_signal)(struct pw_thread_loop *loop, bool wait_for_accept);
	struct pw_loop *(*loop_get_loop)(struct pw_thread_loop *loop);
	struct pw_properties *(*properties_new)(const char *key, ...);
	struct pw_stream *(*stream_new_simple)(struct pw_loop *loop,
										   const char *name,
										   struct pw_properties *props,
										   const struct pw_stream_events *ev,
										   void *data);
	void (*stream_destroy)(struct pw_stream *stream);
	int (*stream_connect)(struct pw_stream *stream, uint32_t direction,
						  uint32_t target_id, uint32_t flags,
						  const struct spa_pod **params, uint32_t n_params);
	struct pw_buffer *(*dequeue)(struct pw_stream *stream);
	int (*queue)(struct pw_stream *stream, struct pw_buffer *buffer);
	int (*get_time_n)(struct pw_stream *stream, struct pw_time *time,
					  size_t size);
} pw;

static FnlMutex pw_once = FNL_MUTEX_STATIC;

/* The library and every entry, once per process: 1 loaded, -1 refused. */
static bool pw_load(void)
{
	static int loaded;
	fnl_mutex_lock(&pw_once);
	if (loaded) {
		const bool ok = loaded > 0;
		fnl_mutex_unlock(&pw_once);
		return ok;
	}
	loaded = -1;
	static const char *const NAMES[] = { "libpipewire-0.3.so.0", NULL };
	char why[256];
	void *lib = fnl_lib_open(NAMES, why, sizeof why);
	if (!lib) {
		fnl_log(FNL_LOG_WARN, "audio: PipeWire: %s", why);
		fnl_mutex_unlock(&pw_once);
		return false;
	}
	/* FreeBSD's library exports pw_init as pipewire_init, its libc having
	 * a pw_init of its own, which a lookup through the library's handle
	 * would find among its dependencies: the library's name first. */
	FnlLibFn init = fnl_lib_sym(lib, "pipewire_init");
	if (!init)
		init = fnl_lib_sym(lib, "pw_init");
	pw.init = (void (*)(int *, char ***))init;
	/* Each entry cast to its own pointer's type, as wl_dyn.c does. */
#define PW_SYM(field, sym)                                                     \
	if (!(pw.field = (__typeof__(pw.field))fnl_lib_sym(lib, sym))) {           \
		fnl_log(FNL_LOG_WARN, "audio: PipeWire has no %s", sym);               \
		fnl_mutex_unlock(&pw_once);                                            \
		return false;                                                          \
	}
	PW_SYM(loop_new, "pw_thread_loop_new")
	PW_SYM(loop_destroy, "pw_thread_loop_destroy")
	PW_SYM(loop_start, "pw_thread_loop_start")
	PW_SYM(loop_stop, "pw_thread_loop_stop")
	PW_SYM(loop_lock, "pw_thread_loop_lock")
	PW_SYM(loop_unlock, "pw_thread_loop_unlock")
	PW_SYM(loop_timed_wait, "pw_thread_loop_timed_wait")
	PW_SYM(loop_signal, "pw_thread_loop_signal")
	PW_SYM(loop_get_loop, "pw_thread_loop_get_loop")
	PW_SYM(properties_new, "pw_properties_new")
	PW_SYM(stream_new_simple, "pw_stream_new_simple")
	PW_SYM(stream_destroy, "pw_stream_destroy")
	PW_SYM(stream_connect, "pw_stream_connect")
	PW_SYM(dequeue, "pw_stream_dequeue_buffer")
	PW_SYM(queue, "pw_stream_queue_buffer")
	PW_SYM(get_time_n, "pw_stream_get_time_n")
#undef PW_SYM
	if (!pw.init) {
		fnl_log(FNL_LOG_WARN, "audio: PipeWire has no pw_init");
		fnl_mutex_unlock(&pw_once);
		return false;
	}
	pw.init(NULL, NULL);
	loaded = 1;
	fnl_mutex_unlock(&pw_once);
	return true;
}

/* ---- the stream -------------------------------------------------------- */

typedef struct {
	FnlAudio *s;
	struct pw_thread_loop *loop;
	struct pw_stream *stream;
	struct pw_stream_events events;
	FnlAtomicU32 state; /* the stream's, as on_state publishes it, + 1 */
	bool loop_running;
	/* The data thread's own, between one process call and the next. */
	bool timed;
	uint64_t last_ticks;
	uint32_t last_frames;
} PwStream;

static int pw_state(const PwStream *p)
{
	return (int)fnl_atomic_load_u32(&p->state) - 1;
}

static void on_state(void *data, int old, int state, const char *error)
{
	(void)old;
	PwStream *p = data;
	fnl_atomic_store_u32(&p->state, (uint32_t)(state + 1));
	if (state == PW_STATE_ERROR)
		fnl_log(FNL_LOG_WARN, "audio: PipeWire: %s",
				error ? error : "the stream failed");
	pw.loop_signal(p->loop, false);
}

static void on_process(void *data)
{
	PwStream *p = data;
	FnlAudio *s = p->s;
	struct pw_time t;
	memset(&t, 0, sizeof t);
	const bool timed = pw.get_time_n(p->stream, &t, sizeof t) == 0 &&
					   t.rate.denom != 0;
	struct pw_buffer *b = pw.dequeue(p->stream);
	if (!b)
		return;
	struct spa_data *d = &b->buffer->datas[0];
	if (!d->data) {
		pw.queue(p->stream, b);
		return;
	}
	const uint32_t stride =
		(uint32_t)(audio_sample_bytes(s) * s->device_channels);
	/* What the graph asks for this cycle, else the period: never the
	 * buffer's whole size, which can be many cycles of it, each one queued
	 * ahead of the device as latency. */
	uint32_t frames = d->maxsize / stride;
	const uint64_t want = b->requested ? b->requested : s->info.period;
	if (want && want < frames)
		frames = (uint32_t)want;
	/* The graph's position moves on by the last cycle's length, which the
	 * last call filled; a cycle the stream missed moves it on by more --
	 * half a cycle or more -- and those frames are skipped. The graph's
	 * rate may not be the stream's: it resamples. */
	uint32_t skipped = 0;
	if (timed) {
		if (p->timed && t.ticks > p->last_ticks) {
			const uint64_t adv =
				((t.ticks - p->last_ticks) * t.rate.num * s->info.rate +
				 t.rate.denom / 2) /
				t.rate.denom;
			if (adv > p->last_frames + p->last_frames / 2u &&
				adv - p->last_frames < s->info.rate)
				skipped = (uint32_t)(adv - p->last_frames);
		}
		p->last_ticks = t.ticks;
	}
	p->timed = timed;
	p->last_frames = frames;
	audio_serve(s, d->data, frames, skipped);
	d->chunk->offset = 0;
	d->chunk->stride = (int32_t)stride;
	d->chunk->size = frames * stride;
	/* pw_time.queued sums the caller's sizes, not the chunks' bytes. */
	b->size = frames;
	if (timed) {
		/* The delay to the device, in t.rate's units, and what waits in
		 * the stream and its converter, in the stream's frames. */
		uint64_t ns = 0;
		if (t.delay > 0)
			ns = (uint64_t)t.delay * 1000000000u * t.rate.num / t.rate.denom;
		ns += (t.queued + t.buffered + frames) * 1000000000u / s->info.rate;
		fnl_atomic_store_u64(&s->latency_ns, ns);
	}
	pw.queue(p->stream, b);
}

static void pw_close(FnlAudio *s)
{
	PwStream *p = s->impl;
	if (p->loop_running)
		pw.loop_stop(p->loop);
	if (p->stream)
		pw.stream_destroy(p->stream);
	if (p->loop)
		pw.loop_destroy(p->loop);
	free(p);
	s->impl = NULL;
}

bool audio_open_pipewire(FnlAudio *s)
{
	if (!pw_load())
		return false;
	PwStream *p = calloc(1, sizeof *p);
	if (!p)
		return false;
	p->s = s;
	s->impl = p;
	s->close = pw_close;
	s->info.backend = FNL_AUDIO_PIPEWIRE;
	/* PipeWire's default quantum, scaled to the stream's rate, where the
	 * program names none: the graph runs at it unless a client asks for
	 * less, so it is the period the stream sees. */
	s->info.period = s->want_period
						 ? s->want_period
						 : (uint32_t)(1024ull * s->info.rate / 48000u);
	fnl_atomic_store_u32(&p->state, (uint32_t)(PW_STATE_UNCONNECTED + 1));
	p->events.version = PW_VERSION_STREAM_EVENTS;
	p->events.state_changed = on_state;
	p->events.process = on_process;

	p->loop = pw.loop_new("fenestal-audio", NULL);
	if (!p->loop) {
		pw_close(s);
		return false;
	}
	/* node.latency asks the graph for the period, in the stream's frames.
	 * node.rate offers the stream's rate to the graph, which switches to it
	 * only where the user's allowed rates name it and no other stream holds
	 * the graph at its own:
	 * then the stream is not resampled, which saves the resampler's delay;
	 * otherwise it is resampled as any client's. */
	char latency[32], rate[16];
	snprintf(latency, sizeof latency, "%u/%u", s->info.period, s->info.rate);
	snprintf(rate, sizeof rate, "1/%u", s->info.rate);
	struct pw_properties *props = pw.properties_new(
		"media.type", "Audio", "media.category", "Playback", "media.role",
		"Game", "application.name", s->name, "node.name", s->name,
		"node.latency", latency, "node.rate", rate, (const char *)NULL);
	p->stream = pw.stream_new_simple(pw.loop_get_loop(p->loop), s->name,
									 props, &p->events, p);
	if (!p->stream) {
		pw_close(s);
		return false;
	}
	const uint32_t format = s->info.sample == FNL_AUDIO_F32
								? SPA_AUDIO_FORMAT_F32_LE
								: SPA_AUDIO_FORMAT_S16_LE;
	/* The object's header, then six properties: key, flags, and a pod of
	 * size and type whose value is padded to 8 bytes. The last is an array
	 * of the channels' positions -- its child pod's header, then an id
	 * each -- whose length, an even number of words, needs no padding. */
	const uint32_t n = s->device_channels;
	const AudioSpeaker *layout = audio_layout(n);
	uint32_t pod[40 + AUDIO_CHANNELS_MAX] = {
		152 + 4 * n, SPA_TYPE_OBJECT, SPA_TYPE_OBJECT_FORMAT,
		SPA_PARAM_ENUM_FORMAT,
		SPA_FORMAT_MEDIA_TYPE, 0, 4, SPA_TYPE_ID, SPA_MEDIA_TYPE_AUDIO, 0,
		SPA_FORMAT_MEDIA_SUBTYPE, 0, 4, SPA_TYPE_ID, SPA_MEDIA_SUBTYPE_RAW, 0,
		SPA_FORMAT_AUDIO_FORMAT, 0, 4, SPA_TYPE_ID, format, 0,
		SPA_FORMAT_AUDIO_RATE, 0, 4, SPA_TYPE_INT, s->info.rate, 0,
		SPA_FORMAT_AUDIO_CHANNELS, 0, 4, SPA_TYPE_INT, n, 0,
		SPA_FORMAT_AUDIO_POSITION, 0, 8 + 4 * n, SPA_TYPE_ARRAY, 4,
		SPA_TYPE_ID,
	};
	_Static_assert(sizeof pod == 4 * (40 + AUDIO_CHANNELS_MAX),
				   "the format pod's size, at its most channels");
	for (uint32_t i = 0; i < n; i++)
		pod[40 + i] = SPA_POSITION[layout[i]];
	const struct spa_pod *params[1] = { (const struct spa_pod *)(const void *)
											pod };
	fnl_atomic_store_u64(&s->latency_ns, (uint64_t)s->info.period *
											 1000000000u / s->info.rate);
	pw.loop_lock(p->loop);
	int rc = pw.stream_connect(p->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
							   PW_STREAM_FLAGS, params, 1);
	if (rc >= 0)
		rc = pw.loop_start(p->loop);
	if (rc >= 0)
		p->loop_running = true;
	/* Connected, or refused -- no PipeWire daemon -- within 2 s. */
	int state = pw_state(p);
	while (rc >= 0 && state != PW_STATE_PAUSED &&
		   state != PW_STATE_STREAMING && state != PW_STATE_ERROR) {
		if (pw.loop_timed_wait(p->loop, 2) != 0)
			break;
		state = pw_state(p);
	}
	state = pw_state(p);
	const bool ok = rc >= 0 && (state == PW_STATE_PAUSED ||
								state == PW_STATE_STREAMING);
	pw.loop_unlock(p->loop);
	if (!ok) {
		fnl_log(FNL_LOG_WARN, "audio: PipeWire: the stream did not connect");
		pw_close(s);
		return false;
	}
	return true;
}

#endif /* PipeWire's systems */
