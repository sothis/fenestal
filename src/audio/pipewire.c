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
#include "core/env.h"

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

/* The registry and the "default" metadata, for the devices: the objects'
 * interfaces, each a table of methods behind a struct spa_interface at the
 * start of the proxy, as spa/utils/hook.h's spa_interface_call() reads
 * them, and the hooks a listener is kept by. */
struct pw_context;
struct pw_core;
struct pw_registry;
struct pw_proxy;

struct spa_list {
	struct spa_list *next, *prev;
};

struct spa_callbacks {
	const void *funcs;
	void *data;
};

struct spa_interface {
	const char *type;
	uint32_t version;
	struct spa_callbacks cb;
};

struct spa_hook {
	struct spa_list link;
	struct spa_callbacks cb;
	void (*removed)(struct spa_hook *hook);
	void *priv;
};

struct spa_dict_item {
	const char *key;
	const char *value;
};

struct spa_dict {
	uint32_t flags;
	uint32_t n_items;
	const struct spa_dict_item *items;
};

/* Version 0 of the core's events: the entries to remove_mem, of which done
 * is set. */
struct pw_core_events {
	uint32_t version;
	void (*info)(void *data, const void *info);
	void (*done)(void *data, uint32_t id, int seq);
	void (*ping)(void *data, uint32_t id, int seq);
	void (*error)(void *data, uint32_t id, int seq, int res,
				  const char *message);
	void (*remove_id)(void *data, uint32_t id);
	void (*bound_id)(void *data, uint32_t id, uint32_t global_id);
	void (*add_mem)(void *data, uint32_t id, uint32_t type, int fd,
					uint32_t flags);
	void (*remove_mem)(void *data, uint32_t id);
};

struct pw_core_methods {
	uint32_t version;
	int (*add_listener)(void *object, struct spa_hook *listener,
						const struct pw_core_events *events, void *data);
	int (*hello)(void *object, uint32_t version);
	int (*sync)(void *object, uint32_t id, int seq);
	int (*pong)(void *object, uint32_t id, int seq);
	int (*error)(void *object, uint32_t id, int seq, int res,
				 const char *message);
	struct pw_registry *(*get_registry)(void *object, uint32_t version,
										size_t user_data_size);
};

struct pw_registry_events {
	uint32_t version;
	void (*global)(void *data, uint32_t id, uint32_t permissions,
				   const char *type, uint32_t version,
				   const struct spa_dict *props);
	void (*global_remove)(void *data, uint32_t id);
};

struct pw_registry_methods {
	uint32_t version;
	int (*add_listener)(void *object, struct spa_hook *listener,
						const struct pw_registry_events *events, void *data);
	void *(*bind)(void *object, uint32_t id, const char *type,
				  uint32_t version, size_t user_data_size);
};

struct pw_metadata_events {
	uint32_t version;
	int (*property)(void *data, uint32_t subject, const char *key,
					const char *type, const char *value);
};

struct pw_metadata_methods {
	uint32_t version;
	int (*add_listener)(void *object, struct spa_hook *listener,
						const struct pw_metadata_events *events, void *data);
};

#define PW_ID_CORE 0u
#define PW_VERSION_REGISTRY 3u
#define PW_VERSION_METADATA 3u
#define PW_TYPE_NODE "PipeWire:Interface:Node"
#define PW_TYPE_METADATA "PipeWire:Interface:Metadata"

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
	/* The devices', which a PipeWire without one of them lists none of
	 * and plays on its default: `devices` where it has them all. */
	struct pw_context *(*context_new)(struct pw_loop *loop,
									  struct pw_properties *props,
									  size_t user_data_size);
	void (*context_destroy)(struct pw_context *context);
	struct pw_core *(*context_connect)(struct pw_context *context,
									   struct pw_properties *props,
									   size_t user_data_size);
	int (*core_disconnect)(struct pw_core *core);
	void (*proxy_destroy)(struct pw_proxy *proxy);
	struct pw_core *(*stream_get_core)(struct pw_stream *stream);
	bool devices;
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
	/* The library loads its plugins and modules from the directories the
	 * environment names, and reads the configuration naming them from the
	 * home directory, with getenv() whoever started the process: in one with
	 * more privilege than its caller that is the caller's code, so there is
	 * no sound there. */
	if (env_privileged()) {
		fnl_log(FNL_LOG_WARN, "audio: PipeWire: not opened in a process with "
				"more privilege than its caller, whose environment names "
				"what the library loads");
		fnl_mutex_unlock(&pw_once);
		return false;
	}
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
#define PW_OPT(field, sym)                                                     \
	pw.field = (__typeof__(pw.field))fnl_lib_sym(lib, sym);
	PW_OPT(context_new, "pw_context_new")
	PW_OPT(context_destroy, "pw_context_destroy")
	PW_OPT(context_connect, "pw_context_connect")
	PW_OPT(core_disconnect, "pw_core_disconnect")
	PW_OPT(proxy_destroy, "pw_proxy_destroy")
	PW_OPT(stream_get_core, "pw_stream_get_core")
#undef PW_OPT
	pw.devices = pw.context_new && pw.context_destroy && pw.context_connect &&
				 pw.core_disconnect && pw.proxy_destroy && pw.stream_get_core;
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

/* ---- the devices ------------------------------------------------------- */

/* An output: an Audio/Sink node, by its global id, its node.name -- the
 * id a program names it by, kept across runs -- and its description. */
typedef struct {
	uint32_t id;
	char name[FNL_AUDIO_DEVICE_TEXT];
	char desc[FNL_AUDIO_DEVICE_TEXT];
} PwSink;

/* The outputs and the default one, as a core's registry and its "default"
 * metadata tell them, on that core's loop: for a list, a core of its own,
 * and for a stream, the stream's, reporting each change to it. */
typedef struct {
	struct pw_thread_loop *loop;
	struct pw_core *core;
	struct pw_registry *registry;
	struct pw_proxy *metadata;
	uint32_t metadata_id;
	struct spa_hook core_hook, registry_hook, metadata_hook;
	struct pw_core_events core_events;
	struct pw_registry_events registry_events;
	struct pw_metadata_events metadata_events;
	PwSink *sink;
	uint32_t nsink, cap;
	/* default.audio.sink's node.name. */
	char deflt[FNL_AUDIO_DEVICE_TEXT];
	int pending;
	bool done;
	/* Whether the stream asked for its named sink (target.object): a sink
	 * that was not there at the open was left to the default, and a node
	 * of that name appearing later is not where the stream plays. */
	bool follow_named;
	FnlAudio *s; /* NULL for a list */
} PwWatch;

/* An interface's methods, `T` its table's type: spa_interface_call()'s
 * lookup. */
#define PW_METHODS(T, obj)                                                     \
	((const struct T *)((const struct spa_interface *)(const void *)(obj))   \
		 ->cb.funcs)
#define PW_OBJECT(obj)                                                         \
	(((const struct spa_interface *)(const void *)(obj))->cb.data)

static const char *dict_get(const struct spa_dict *d, const char *key)
{
	for (uint32_t i = 0; d && i < d->n_items; i++)
		if (d->items[i].key && !strcmp(d->items[i].key, key))
			return d->items[i].value;
	return NULL;
}

/* spa_hook_remove(): out of the list it is in, where it is in one. */
static void hook_remove(struct spa_hook *h)
{
	if (h->link.prev) {
		h->link.prev->next = h->link.next;
		h->link.next->prev = h->link.prev;
		h->link.next = h->link.prev = NULL;
	}
	if (h->removed)
		h->removed(h);
}

/* The node.name in default.audio.sink's value, `{"name":"..."}`: a node
 * name holds no quote, so the first one after the key's ends it. */
static void json_name(const char *v, char *out, size_t cap)
{
	out[0] = '\0';
	const char *k = v ? strstr(v, "\"name\"") : NULL;
	k = k ? strchr(k + 6, ':') : NULL;
	k = k ? strchr(k, '"') : NULL;
	const char *e = k ? strchr(k + 1, '"') : NULL;
	if (!e)
		return;
	char name[FNL_AUDIO_DEVICE_TEXT];
	size_t n = (size_t)(e - k - 1);
	if (n >= sizeof name)
		return; /* longer than any id this reports */
	memcpy(name, k + 1, n);
	name[n] = '\0';
	audio_text_copy(out, cap, name);
}

static const PwSink *watch_find(const PwWatch *w, const char *name)
{
	for (uint32_t i = 0; name[0] && i < w->nsink; i++)
		if (!strcmp(w->sink[i].name, name))
			return &w->sink[i];
	return NULL;
}

/* The stream's device as the watch has it now: the one it named while
 * that is there, else the default, which the session manager moves a
 * stream to. Nothing until the default is known. */
static void watch_report(PwWatch *w)
{
	if (!w->s)
		return;
	const PwSink *k = w->follow_named
						  ? watch_find(w, w->s->want_device)
						  : NULL;
	if (!k)
		k = watch_find(w, w->deflt);
	if (k)
		audio_device_now(w->s, k->name, k->desc,
						 !strcmp(k->name, w->deflt), 0, 0);
}

static int on_metadata_property(void *data, uint32_t subject, const char *key,
								const char *type, const char *value)
{
	(void)type;
	PwWatch *w = data;
	if (subject != PW_ID_CORE)
		return 0;
	/* A NULL key clears every property. */
	if (!key || !strcmp(key, "default.audio.sink")) {
		json_name(key ? value : NULL, w->deflt, sizeof w->deflt);
		watch_report(w);
	}
	return 0;
}

/* Whether a node name is text a terminal and the service can take: UTF-8,
 * with no control character. The id is handed back to open the device and is
 * never altered, so one that is not text is left out of the list instead. */
static bool node_name_ok(const char *s)
{
	char cut[FNL_AUDIO_DEVICE_TEXT];
	audio_text_copy(cut, sizeof cut, s);
	/* Cut short is left out too: the id must be the service's own. */
	if (strcmp(cut, s) != 0)
		return false;
	text_mend(cut);
	if (strcmp(cut, s) != 0)
		return false;
	for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
		if (*p < 0x20 || *p == 0x7F)
			return false;
		if (p[0] == 0xC2 && p[1] >= 0x80 && p[1] <= 0x9F)
			return false;
	}
	return true;
}

static void on_global(void *data, uint32_t id, uint32_t permissions,
					  const char *type, uint32_t version,
					  const struct spa_dict *props)
{
	(void)permissions, (void)version;
	PwWatch *w = data;
	if (!type)
		return;
	if (!strcmp(type, PW_TYPE_NODE)) {
		const char *cls = dict_get(props, "media.class");
		const char *name = dict_get(props, "node.name");
		if (!cls || strcmp(cls, "Audio/Sink") != 0 || !name ||
			!node_name_ok(name))
			return;
		if (w->nsink == w->cap) {
			const uint32_t cap = w->cap ? w->cap * 2 : 8;
			PwSink *grown = realloc(w->sink, cap * sizeof *grown);
			if (!grown)
				return;
			w->sink = grown;
			w->cap = cap;
		}
		PwSink *k = &w->sink[w->nsink++];
		const char *desc = dict_get(props, "node.description");
		if (!desc)
			desc = dict_get(props, "node.nick");
		k->id = id;
		audio_text_copy(k->name, sizeof k->name, name);
		audio_text_copy(k->desc, sizeof k->desc, desc ? desc : name);
		text_one_line(k->desc, '?');
		watch_report(w);
		return;
	}
	const char *mname = dict_get(props, "metadata.name");
	if (!strcmp(type, PW_TYPE_METADATA) && !w->metadata && mname &&
		!strcmp(mname, "default")) {
		w->metadata = PW_METHODS(pw_registry_methods, w->registry)
						  ->bind(PW_OBJECT(w->registry), id, type,
								 PW_VERSION_METADATA, 0);
		if (!w->metadata)
			return;
		w->metadata_id = id;
		w->metadata_events.version = 0;
		w->metadata_events.property = on_metadata_property;
		PW_METHODS(pw_metadata_methods, w->metadata)
			->add_listener(PW_OBJECT(w->metadata), &w->metadata_hook,
						   &w->metadata_events, w);
	}
}

static void on_global_remove(void *data, uint32_t id)
{
	PwWatch *w = data;
	for (uint32_t i = 0; i < w->nsink; i++)
		if (w->sink[i].id == id) {
			w->sink[i] = w->sink[--w->nsink];
			watch_report(w);
			return;
		}
	/* The default metadata went (the session manager restarted): bind the
	 * one that replaces it as it appears. */
	if (w->metadata && id == w->metadata_id) {
		hook_remove(&w->metadata_hook);
		pw.proxy_destroy(w->metadata);
		w->metadata = NULL;
		w->metadata_id = 0;
		w->deflt[0] = '\0';
		watch_report(w);
	}
}

static void on_core_done(void *data, uint32_t id, int seq)
{
	PwWatch *w = data;
	if (id == PW_ID_CORE && seq == w->pending) {
		w->done = true;
		pw.loop_signal(w->loop, false);
	}
}

/* The stream's core is going. A server may remove it, and PipeWire then says
 * the stream is unconnected and frees the core at the end of that dispatch,
 * taking off the listeners it put there and not the watch's. Under the loop's
 * lock, as every one of its callbacks is. */
static void watch_core_gone(PwWatch *w)
{
	if (w->core)
		hook_remove(&w->core_hook);
	w->core = NULL;
}

/* A round trip to the server, the loop's lock held: every event of what
 * was asked before it has then come. False where about 2 s pass first, or the
 * core goes. By the clock, since any change of the stream's state ends a wait
 * and the server makes those. */
static bool watch_sync(PwWatch *w)
{
	if (!w->core)
		return false;
	w->done = false;
	w->pending = PW_METHODS(pw_core_methods, w->core)
					 ->sync(PW_OBJECT(w->core), PW_ID_CORE, 0);
	const double until = now_seconds() + 2.0;
	while (!w->done && w->core && now_seconds() < until)
		(void)pw.loop_timed_wait(w->loop, 1);
	return w->done && w->core;
}

/* The watch begun on `core`, the loop's lock held, and brought up to date:
 * one round trip for the globals -- the metadata bound as it comes -- and
 * one for the metadata's properties. False where the server does not
 * answer, its hooks still on: the caller ends it (watch_end()) either way. */
static bool watch_begin(PwWatch *w, struct pw_thread_loop *loop,
						struct pw_core *core, FnlAudio *s, bool follow_named)
{
	memset(w, 0, sizeof *w);
	w->loop = loop;
	w->core = core;
	w->s = s;
	w->follow_named = follow_named;
	w->core_events.version = 0;
	w->core_events.done = on_core_done;
	PW_METHODS(pw_core_methods, core)
		->add_listener(PW_OBJECT(core), &w->core_hook, &w->core_events, w);
	w->registry = PW_METHODS(pw_core_methods, core)
					  ->get_registry(PW_OBJECT(core), PW_VERSION_REGISTRY, 0);
	if (!w->registry) {
		hook_remove(&w->core_hook);
		return false;
	}
	w->registry_events.version = 0;
	w->registry_events.global = on_global;
	w->registry_events.global_remove = on_global_remove;
	PW_METHODS(pw_registry_methods, w->registry)
		->add_listener(PW_OBJECT(w->registry), &w->registry_hook,
					   &w->registry_events, w);
	if (!watch_sync(w))
		return false;
	return watch_sync(w);
}

/* Every listener off and every proxy of the watch's destroyed, the loop
 * stopped or its lock held. */
static void watch_end(PwWatch *w)
{
	if (w->metadata) {
		hook_remove(&w->metadata_hook);
		pw.proxy_destroy(w->metadata);
	}
	if (w->registry) {
		hook_remove(&w->registry_hook);
		pw.proxy_destroy((struct pw_proxy *)(void *)w->registry);
	}
	if (w->core)
		hook_remove(&w->core_hook);
	free(w->sink);
	memset(w, 0, sizeof *w);
}

/* The outputs, on a connection of their own: a few milliseconds, two
 * round trips to the server. */
bool audio_devices_pipewire(AudioDeviceList *list)
{
	if (!pw_load() || !pw.devices)
		return false;
	struct pw_thread_loop *loop = pw.loop_new("fenestal-devices", NULL);
	if (!loop)
		return false;
	bool ok = false;
	if (pw.loop_start(loop) >= 0) {
		pw.loop_lock(loop);
		struct pw_context *ctx =
			pw.context_new(pw.loop_get_loop(loop), NULL, 0);
		struct pw_core *core = ctx ? pw.context_connect(ctx, NULL, 0) : NULL;
		PwWatch *w = core ? calloc(1, sizeof *w) : NULL;
		if (w && watch_begin(w, loop, core, NULL, false)) {
			ok = true;
			for (uint32_t i = 0; i < w->nsink && ok; i++)
				ok = audio_device_add(list, w->sink[i].name, w->sink[i].desc,
									  !strcmp(w->sink[i].name, w->deflt), 0,
									  0);
		}
		if (w)
			watch_end(w);
		free(w);
		if (core)
			pw.core_disconnect(core);
		if (ctx)
			pw.context_destroy(ctx);
		pw.loop_unlock(loop);
		pw.loop_stop(loop);
	}
	pw.loop_destroy(loop);
	return ok;
}

/* ---- the stream -------------------------------------------------------- */

typedef struct {
	FnlAudio *s;
	struct pw_thread_loop *loop;
	struct pw_stream *stream;
	struct pw_stream_events events;
	FnlAtomicU32 state; /* the stream's, as on_state publishes it, + 1 */
	bool loop_running;
	/* The stream's device, watched on its core: the loop's. */
	PwWatch watch;
	bool watching;
	/* The data thread's own, between one process call and the next. */
	bool timed;
	uint64_t last_ticks;
	uint32_t last_frames;
	/* What each connection is made from (pw_connect()): the open's, kept
	 * for the next. `target` is the stream's want_device, or NULL. */
	char latency[32], rate[16];
	const char *target;
	uint32_t pod[40 + AUDIO_CHANNELS_MAX];
	/* The connection made again after the service went (again_run()):
	 * `live` while one stands, `lost` once it has gone, `stop` at the
	 * close; under again_lock, which no PipeWire call is made under. */
	FnlThread again;
	bool again_started;
	FnlMutex again_lock;
	FnlCond again_cond;
	bool live, lost, stop;
	/* now_seconds() when a connection last stood, and the wait after it
	 * went, again_lock's: a stream that fails soon after it stands is not
	 * made again sooner than `again_wait` after, which grows (again_run()). */
	double stood_at, again_wait;
} PwStream;

/* How long the stream waits between tries to connect again: a restarted
 * service is up in well under a second, and a try is two round trips. */
#define PW_AGAIN_S 1.0
/* A connection that went sooner than PW_STOOD_S after it stood doubles the
 * wait before the next, to PW_AGAIN_MAX_S. */
#define PW_STOOD_S     10.0
#define PW_AGAIN_MAX_S 30.0

static int pw_state(const PwStream *p)
{
	return (int)fnl_atomic_load_u32(&p->state) - 1;
}

/* The connection has gone -- the service restarted, or ended -- and the
 * stream is made again, on again_run()'s thread: nothing of the stream may
 * be destroyed on the loop's own. */
static void pw_lost(PwStream *p)
{
	fnl_mutex_lock(&p->again_lock);
	if (p->live) {
		p->lost = true;
		fnl_cond_signal(&p->again_cond);
	}
	fnl_mutex_unlock(&p->again_lock);
}

/* A connection made stands from here: `live`, under the lock, and a loss
 * that came while it was not yet -- during the watch's round trips, which
 * run the loop's callbacks, or since -- is read off the state and not
 * missed. */
static void pw_stands(PwStream *p) FNL_REQUIRES(p->again_lock)
{
	p->live     = true;
	p->stood_at = now_seconds();
	const int state = pw_state(p);
	if (state == PW_STATE_ERROR || state == PW_STATE_UNCONNECTED)
		p->lost = true;
}

static void on_state(void *data, int old, int state, const char *error)
{
	PwStream *p = data;
	fnl_atomic_store_u32(&p->state, (uint32_t)(state + 1));
	if (state == PW_STATE_ERROR)
		fnl_log(FNL_LOG_WARN, "audio: PipeWire: %s",
				error ? error : "the stream failed");
	/* Whatever `watching` says: the watch may be half begun. */
	if (state == PW_STATE_UNCONNECTED)
		watch_core_gone(&p->watch);
	pw.loop_signal(p->loop, false);
	if (state != old &&
		(state == PW_STATE_ERROR || state == PW_STATE_UNCONNECTED))
		pw_lost(p);
}

static void on_process(void *data)
{
	PwStream *p = data;
	FnlAudio *s = p->s;
	if (FNL_FAULT("audio-pipewire-lost"))
		pw_lost(p);
	struct pw_time t;
	memset(&t, 0, sizeof t);
	const bool timed = pw.get_time_n(p->stream, &t, sizeof t) == 0 &&
					   t.rate.denom != 0;
	struct pw_buffer *b = pw.dequeue(p->stream);
	if (!b)
		return;
	if (!b->buffer || b->buffer->n_datas == 0 || !b->buffer->datas) {
		pw.queue(p->stream, b);
		return;
	}
	struct spa_data *d = &b->buffer->datas[0];
	if (!d->data || !d->chunk) {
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

/* What a connection made, let go: the loop stopped first, so no callback
 * of its is under way, then the watch, before the stream takes the core it
 * is on with it. */
static void pw_teardown(PwStream *p)
{
	if (p->loop_running)
		pw.loop_stop(p->loop);
	p->loop_running = false;
	if (p->watching)
		watch_end(&p->watch);
	p->watching = false;
	if (p->stream)
		pw.stream_destroy(p->stream);
	p->stream = NULL;
	if (p->loop)
		pw.loop_destroy(p->loop);
	p->loop = NULL;
}

/* A connection to the service, the stream on it, and the watch of its
 * device: true once the stream is paused or streaming, within about 2 s. What
 * it made where it fails is pw_teardown()'s. */
static bool pw_connect(PwStream *p)
{
	FnlAudio *s = p->s;
	fnl_atomic_store_u32(&p->state, (uint32_t)(PW_STATE_UNCONNECTED + 1));
	p->timed = false;
	p->loop = pw.loop_new("fenestal-audio", NULL);
	if (!p->loop)
		return false;
	/* The target last: a NULL key ends the list without it. */
	struct pw_properties *props = pw.properties_new(
		"media.type", "Audio", "media.category", "Playback", "media.role",
		"Game", "application.name", s->name, "node.name", s->name,
		"node.latency", p->latency, "node.rate", p->rate,
		p->target ? "target.object" : (const char *)NULL, p->target,
		(const char *)NULL);
	p->stream = pw.stream_new_simple(pw.loop_get_loop(p->loop), s->name,
									 props, &p->events, p);
	if (!p->stream)
		return false;
	const struct spa_pod *params[1] = { (const struct spa_pod *)(const void *)
											p->pod };
	pw.loop_lock(p->loop);
	int rc = pw.stream_connect(p->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
							   PW_STREAM_FLAGS, params, 1);
	if (rc >= 0)
		rc = pw.loop_start(p->loop);
	if (rc >= 0)
		p->loop_running = true;
	/* Connected, or refused -- no PipeWire daemon -- by the clock, as
	 * watch_sync() is. */
	int state = pw_state(p);
	const double until = now_seconds() + 2.0;
	while (rc >= 0 && state != PW_STATE_PAUSED &&
		   state != PW_STATE_STREAMING && state != PW_STATE_ERROR &&
		   now_seconds() < until) {
		(void)pw.loop_timed_wait(p->loop, 1);
		state = pw_state(p);
	}
	state = pw_state(p);
	const bool ok = rc >= 0 && (state == PW_STATE_PAUSED ||
								state == PW_STATE_STREAMING);
	/* Which output it plays on, and each move after: the stream's own
	 * core's registry and metadata, on its loop. Without them the stream
	 * plays as well and says no device. */
	struct pw_core *core =
		ok && pw.devices ? pw.stream_get_core(p->stream) : NULL;
	if (core) {
		p->watching =
			watch_begin(&p->watch, p->loop, core, s, p->target != NULL);
		if (!p->watching)
			watch_end(&p->watch);
	}
	pw.loop_unlock(p->loop);
	return ok;
}

/* The connection made again once it has gone, a try every PW_AGAIN_S until
 * one stands or the stream closes. Meanwhile the service calls nothing, and
 * the watch keeps the stream's clock (audio.c); the device the new
 * connection plays on is reported as at the open. */
static void *again_run(void *arg)
{
	PwStream *p = arg;
	fnl_mutex_lock(&p->again_lock);
	while (!p->stop) {
		if (!p->lost) {
			(void)fnl_cond_wait_for(&p->again_cond, &p->again_lock, 3600.0);
			continue;
		}
		p->live = false;
		p->lost = false;
		/* A connection that failed soon after it stood -- refused at the
		 * link, say -- is not made again at once, and again, for ever,
		 * logging each: the wait doubles while they keep failing so, and
		 * after one that stood it is PW_AGAIN_S again. */
		const double since = now_seconds() - p->stood_at;
		double wait        = PW_AGAIN_S;
		if (since < PW_STOOD_S && p->again_wait > 0.0)
			wait = p->again_wait * 2.0 < PW_AGAIN_MAX_S ? p->again_wait * 2.0
													  : PW_AGAIN_MAX_S;
		p->again_wait = wait;
		if (since < wait)
			(void)fnl_cond_wait_for(&p->again_cond, &p->again_lock,
									wait - since);
		if (p->stop)
			break;
		fnl_mutex_unlock(&p->again_lock);
		fnl_log(FNL_LOG_WARN, "audio: PipeWire: the connection went; "
							  "connecting again");
		pw_teardown(p);
		bool ok = pw_connect(p);
		fnl_mutex_lock(&p->again_lock);
		while (!ok && !p->stop) {
			(void)fnl_cond_wait_for(&p->again_cond, &p->again_lock,
									PW_AGAIN_S);
			if (p->stop)
				break;
			fnl_mutex_unlock(&p->again_lock);
			pw_teardown(p);
			ok = pw_connect(p);
			fnl_mutex_lock(&p->again_lock);
		}
		if (ok) {
			pw_stands(p);
			fnl_mutex_unlock(&p->again_lock);
			fnl_log(FNL_LOG_INFO, "audio: PipeWire: connected again");
			fnl_mutex_lock(&p->again_lock);
		}
	}
	fnl_mutex_unlock(&p->again_lock);
	return NULL;
}

static void pw_close(FnlAudio *s)
{
	PwStream *p = s->impl;
	/* The reconnection first: it makes and lets go of what follows. */
	if (p->again_started) {
		fnl_mutex_lock(&p->again_lock);
		p->stop = true;
		fnl_cond_signal(&p->again_cond);
		fnl_mutex_unlock(&p->again_lock);
		fnl_thread_join(p->again);
	}
	pw_teardown(p);
	fnl_cond_destroy(&p->again_cond);
	fnl_mutex_destroy(&p->again_lock);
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
	fnl_mutex_init(&p->again_lock);
	fnl_cond_init(&p->again_cond);
	s->impl = p;
	s->close = pw_close;
	s->info.backend = FNL_AUDIO_PIPEWIRE;
	/* PipeWire's default quantum, scaled to the stream's rate, where the
	 * program names none: the graph runs at it unless a client asks for
	 * less, so it is the period the stream sees. */
	s->info.period = s->want_period
						 ? s->want_period
						 : (uint32_t)(1024ull * s->info.rate / 48000u);
	p->events.version = PW_VERSION_STREAM_EVENTS;
	p->events.state_changed = on_state;
	p->events.process = on_process;

	/* node.latency asks the graph for the period, in the stream's frames.
	 * node.rate offers the stream's rate to the graph, which switches to it
	 * only where the user's allowed rates name it and no other stream holds
	 * the graph at its own:
	 * then the stream is not resampled, which saves the resampler's delay;
	 * otherwise it is resampled as any client's. */
	snprintf(p->latency, sizeof p->latency, "%u/%u", s->info.period,
			 s->info.rate);
	snprintf(p->rate, sizeof p->rate, "1/%u", s->info.rate);
	/* A device named goes by target.object, its node.name, which the
	 * session manager links the stream to, and moves it from to the
	 * default where it goes away. One not there now is the default from
	 * the start, or no stream where the program said no_fallback; where
	 * the list cannot be had, the name is passed on as it is. */
	p->target = s->want_device[0] ? s->want_device : NULL;
	if (p->target) {
		AudioDeviceList list = { NULL, 0, 0 };
		bool there = true;
		if (audio_devices_pipewire(&list)) {
			there = false;
			for (uint32_t i = 0; i < list.n && !there; i++)
				there = !strcmp(list.item[i].id, p->target);
		}
		free(list.item);
		if (!there && s->strict) {
			fnl_log(FNL_LOG_WARN, "audio: PipeWire has no output %s",
					p->target);
			pw_close(s);
			return false;
		}
		if (!there) {
			fnl_log(FNL_LOG_WARN, "audio: PipeWire has no output %s; the "
								  "default plays",
					p->target);
			p->target = NULL;
		}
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
	const uint32_t head[40] = {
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
	_Static_assert(sizeof p->pod == 4 * (40 + AUDIO_CHANNELS_MAX),
				   "the format pod's size, at its most channels");
	memcpy(p->pod, head, sizeof head);
	for (uint32_t i = 0; i < n; i++)
		p->pod[40 + i] = SPA_POSITION[layout[i]];
	fnl_atomic_store_u64(&s->latency_ns, (uint64_t)s->info.period *
											 1000000000u / s->info.rate);
	if (!pw_connect(p)) {
		fnl_log(FNL_LOG_WARN, "audio: PipeWire: the stream did not connect");
		pw_close(s);
		return false;
	}
	/* Without the thread the stream is as it was: silent from the service's
	 * end until the program opens it again. */
	fnl_mutex_lock(&p->again_lock);
	pw_stands(p);
	fnl_mutex_unlock(&p->again_lock);
	p->again_started = fnl_thread_start(&p->again, again_run, p);
	if (!p->again_started)
		fnl_log(FNL_LOG_WARN, "audio: PipeWire: no thread to connect again "
							  "with; a restart of the service ends the "
							  "stream's sound");
	return true;
}

#endif /* PipeWire's systems */
