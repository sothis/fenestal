/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The audio stream on Windows: WASAPI in shared mode on the render device
 * the program named, or the default for the console, in the program's
 * sample format, rate and layout -- stereo for mono -- described by
 * WAVEFORMATEXTENSIBLE's channel mask, which the engine converts and remaps
 * for the device (AUTOCONVERTPCM), event-driven. The stream runs on a thread
 * of the library's, registered with the Multimedia Class Scheduler as "Pro
 * Audio", which needs no rights; each event fills the buffer to two periods,
 * not to its end, every frame queued being one more frame of latency. A
 * program that asks for a period below the engine's default of about 10 ms
 * gets one where Windows 10's IAudioClient3 and the device's driver offer
 * it, at the engine's own rate and channels, and the default otherwise.
 *
 * ole32 and avrt are opened at run time (core/dynlib.h) rather than linked:
 * the link line a consumer inherits is the window's (README *Consuming*),
 * and a program that opens no stream loads neither. The interfaces'
 * identifiers are defined here rather than through initguid.h, which the
 * SDKs handle differently.
 *
 * A stream on the default moves with it: the endpoint notifications
 * (IMMNotificationClient) wake its thread, which opens the new default.
 * The device going away -- headphones pulled, a USB card unplugged --
 * invalidates the client. The thread then counts the stream's frames on
 * the clock as the null stream does, and opens a device every half second
 * until one opens: the one named while it is there, else the default.
 */

#define COBJMACROS

#include "core/app.h"

#include "audio/audio.h"
#include "core/dynlib.h"

#if defined(_WIN32)

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>

/* WAVEFORMATEXTENSIBLE's sub-formats, KSDATAFORMAT_SUBTYPE_PCM and _IEEE_FLOAT,
 * defined here for the reason the interfaces' are. */
static const GUID SUBTYPE_PCM = {
	0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b,
								  0x71 }
};
static const GUID SUBTYPE_FLOAT = {
	0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b,
								  0x71 }
};
/* ksmedia.h's SPEAKER_* bits for audio.h's speakers, whose order -- the
 * bits' own -- is the order the channels are interleaved in. */
static const DWORD SPEAKER_BIT[AUDIO_CHANNELS_MAX] = {
	[AUDIO_FL] = 0x1,	[AUDIO_FR] = 0x2,	[AUDIO_FC] = 0x4,
	[AUDIO_LFE] = 0x8,	[AUDIO_BL] = 0x10,	[AUDIO_BR] = 0x20,
	[AUDIO_SL] = 0x200, [AUDIO_SR] = 0x400,
};

/* The buffer asked for where the program names no period: 20 ms, in
 * REFERENCE_TIME's 100 ns. */
#define WA_BUFFER_DEFAULT 200000
/* How long a wait on the device's event is let run: a device that signals
 * nothing for that long is asked whether it is still there. */
#define WA_WAIT_MS 200
/* Between attempts at a device after the last one went away. */
#define WA_REOPEN_S 0.5

static const GUID CLSID_ENUMERATOR = {
	0xbcde0395, 0xe52f, 0x467c, { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69,
								  0x2e }
};
static const GUID IID_ENUMERATOR = {
	0xa95664d2, 0x9614, 0x4f35, { 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17,
								  0xe6 }
};
static const GUID IID_CLIENT = {
	0x1cb9ad4c, 0xdbfa, 0x4c32, { 0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03,
								  0xb2 }
};
static const GUID IID_RENDER = {
	0xf294acfc, 0x3146, 0x4483, { 0xa7, 0xbf, 0xad, 0xdc, 0xa7, 0xc2, 0x60,
								  0xe2 }
};
static const GUID IID_CLIENT3 = {
	0x7ed4ee07, 0x8e67, 0x4cd4, { 0x8c, 0x1a, 0x2b, 0x7a, 0x59, 0x87, 0xad,
								  0x42 }
};
static const GUID IID_UNKNOWN = {
	0x00000000, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
								  0x46 }
};
static const GUID IID_NOTIFY = {
	0x7991eec9, 0x7e89, 0x4d85, { 0x83, 0x90, 0x6c, 0x70, 0x3c, 0xec, 0x60,
								  0xc0 }
};
/* functiondiscoverykeys_devpkey.h's and mmdeviceapi.h's keys: a device's
 * name for a person, and the engine's format for it. */
static const PROPERTYKEY KEY_FRIENDLY_NAME = {
	{ 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50,
									0xe0 } },
	14
};
static const PROPERTYKEY KEY_DEVICE_FORMAT = {
	{ 0xf19f064d, 0x082c, 0x4e27, { 0xbc, 0x73, 0x68, 0x82, 0xa1, 0xbb, 0x8e,
									0x4c } },
	0
};

typedef HRESULT(WINAPI *CoInitializeExFn)(LPVOID, DWORD);
typedef void(WINAPI *CoUninitializeFn)(void);
typedef HRESULT(WINAPI *CoCreateInstanceFn)(REFCLSID, LPUNKNOWN, DWORD,
											REFIID, LPVOID *);
typedef void(WINAPI *CoTaskMemFreeFn)(LPVOID);
typedef HRESULT(WINAPI *PropVariantClearFn)(PROPVARIANT *);
typedef HANDLE(WINAPI *AvSetFn)(LPCWSTR, LPDWORD);
typedef BOOL(WINAPI *AvRevertFn)(HANDLE);

static struct {
	CoInitializeExFn co_init;
	CoUninitializeFn co_uninit;
	CoCreateInstanceFn co_create;
	CoTaskMemFreeFn co_free; /* NULL: no short period, which needs it */
	/* NULL: no device's name or format, which need it. */
	PropVariantClearFn prop_clear;
	AvSetFn av_set;     /* NULL where avrt will not load: no priority */
	AvRevertFn av_revert;
} wa;

static FnlMutex wa_once = FNL_MUTEX_STATIC;

static bool wa_load(void)
{
	static int loaded; /* 1 loaded, -1 refused */
	fnl_mutex_lock(&wa_once);
	if (!loaded) {
		loaded = -1;
		static const char *const OLE[] = { "ole32.dll", NULL };
		static const char *const AVRT[] = { "avrt.dll", NULL };
		char why[256];
		void *ole = fnl_lib_open_system(OLE, why, sizeof why);
		if (ole) {
			wa.co_init = (CoInitializeExFn)fnl_lib_sym(ole, "CoInitializeEx");
			wa.co_uninit =
				(CoUninitializeFn)fnl_lib_sym(ole, "CoUninitialize");
			wa.co_create =
				(CoCreateInstanceFn)fnl_lib_sym(ole, "CoCreateInstance");
			wa.co_free = (CoTaskMemFreeFn)fnl_lib_sym(ole, "CoTaskMemFree");
			wa.prop_clear =
				(PropVariantClearFn)fnl_lib_sym(ole, "PropVariantClear");
		}
		void *avrt = fnl_lib_open_system(AVRT, NULL, 0);
		if (avrt) {
			wa.av_set =
				(AvSetFn)fnl_lib_sym(avrt, "AvSetMmThreadCharacteristicsW");
			wa.av_revert = (AvRevertFn)fnl_lib_sym(
				avrt, "AvRevertMmThreadCharacteristics");
			if (!wa.av_set || !wa.av_revert)
				wa.av_set = NULL;
		}
		if (wa.co_init && wa.co_uninit && wa.co_create)
			loaded = 1;
		else
			fnl_log(FNL_LOG_WARN, "audio: WASAPI: %s",
					ole ? "ole32 lacks an entry" : why);
	}
	const bool ok = loaded > 0;
	fnl_mutex_unlock(&wa_once);
	return ok;
}

typedef struct {
	IMMDeviceEnumerator *enumerator;
	IMMDevice *device;
	IAudioClient *client;
	IAudioRenderClient *render;
	UINT32 frames; /* the buffer's */
	/* What each event fills the buffer to: two of the larger of the
	 * engine's period and the program's -- one playing, one filled -- and
	 * never the whole buffer, which the engine may make larger than asked,
	 * every frame of it latency. */
	UINT32 target;
	REFERENCE_TIME latency;
	double dry_at; /* when what the buffer held runs out; 0 before */
} WaDevice;

typedef struct WaStream WaStream;

/* Told of the default device's changes (IMMNotificationClient): an object
 * of the library's, inside the stream and as long-lived, so it counts no
 * references. */
typedef struct {
	IMMNotificationClient iface;
	WaStream *w;
} WaNotify;

struct WaStream {
	FnlAudio *s;
	FnlThread thread;
	HANDLE wake;   /* the device's event, and close's */
	HANDLE opened; /* set once the first open has an answer */
	FnlAtomicBool stop;
	bool ok;       /* the first open's answer */
	/* The stream thread's: on the default rather than a device named,
	 * which a change of the default moves; the first open done; and the
	 * named device's absence said once. */
	bool on_default;
	bool opened_once;
	bool warned;
	/* The device named is there but would not open (device_open()): the
	 * pick passes it by for the one open that follows; and that said once. */
	bool pass_named, refused_said;
	/* What the open failed with, said: the tries after it are two a second
	 * for as long as there is no device. */
	bool failed_said;
	/* When what the clock has counted runs out, handed to the next device
	 * opened (device_take()): its first fill counts the time between as
	 * skipped, so the clock keeps the wall's across the move. Handed back by
	 * one that would not play. */
	double dry_carry;
	/* The same while there is no device, for count_without() to count from:
	 * when the device lost ran dry -- the loss is seen at a wait's end, and
	 * the time between is the clock's too -- and then the end of the last
	 * period counted. */
	double gone_at;
	/* The default changed, from a thread of the system's. */
	FnlAtomicBool moved;
	/* What the notifications are registered with, for the stream's life. */
	IMMDeviceEnumerator *watcher;
	WaNotify notify;
	bool registered;
};

static HRESULT STDMETHODCALLTYPE notify_query(IMMNotificationClient *self,
											  REFIID riid, void **out)
{
	if (!memcmp(riid, &IID_UNKNOWN, sizeof(GUID)) ||
		!memcmp(riid, &IID_NOTIFY, sizeof(GUID))) {
		*out = self;
		return S_OK;
	}
	*out = NULL;
	return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE notify_ref(IMMNotificationClient *self)
{
	(void)self;
	return 1;
}

static void wide_utf8(LPCWSTR in, char *out, size_t cap);

/* A device turned on: the one named, back, which a stream fallen to the
 * default is woken to move to. Another one turning on is nothing to it --
 * woken, a stream on the default would reopen the default, a gap in the
 * sound for nothing -- and a stream with none named has nothing to look
 * for. */
static HRESULT STDMETHODCALLTYPE notify_state(IMMNotificationClient *self,
											  LPCWSTR id, DWORD state)
{
	WaStream *w = ((WaNotify *)(void *)self)->w;
	if (state != DEVICE_STATE_ACTIVE || !w->s->want_device[0])
		return S_OK;
	char got[FNL_AUDIO_DEVICE_TEXT];
	wide_utf8(id, got, sizeof got);
	if (!strcmp(got, w->s->want_device)) {
		fnl_atomic_store_bool(&w->moved, true);
		SetEvent(w->wake);
	}
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE notify_device(IMMNotificationClient *self,
											   LPCWSTR id)
{
	(void)self, (void)id;
	return S_OK;
}

/* The default render device for the console changed: the stream thread
 * is woken to move, where it is on the default. Called on a thread of the
 * system's, which must not wait. */
static HRESULT STDMETHODCALLTYPE notify_default(IMMNotificationClient *self,
												EDataFlow flow, ERole role,
												LPCWSTR id)
{
	(void)id;
	WaStream *w = ((WaNotify *)(void *)self)->w;
	if (flow == eRender && role == eConsole) {
		fnl_atomic_store_bool(&w->moved, true);
		SetEvent(w->wake);
	}
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE notify_property(IMMNotificationClient *self,
												 LPCWSTR id,
												 const PROPERTYKEY key)
{
	(void)self, (void)id, (void)key;
	return S_OK;
}

static const IMMNotificationClientVtbl NOTIFY_VTBL = {
	.QueryInterface = notify_query,
	.AddRef = notify_ref,
	.Release = notify_ref,
	.OnDeviceStateChanged = notify_state,
	.OnDeviceAdded = notify_device,
	.OnDeviceRemoved = notify_device,
	.OnDefaultDeviceChanged = notify_default,
	.OnPropertyValueChanged = notify_property,
};

/* A wide string as UTF-8 into `out`, cut on a character's boundary to
 * fit; empty where it will not convert. */
static void wide_utf8(LPCWSTR in, char *out, size_t cap)
{
	char buf[4 * FNL_AUDIO_DEVICE_TEXT];
	if (!in ||
		WideCharToMultiByte(CP_UTF8, 0, in, -1, buf, (int)sizeof buf, NULL,
							NULL) <= 0)
		buf[0] = '\0';
	audio_text_copy(out, cap, buf);
}

/* A device's id, its name for a person and the engine's format for it, as
 * FnlAudioDevice has them: empty, or 0, for what will not read. */
static void device_describe(IMMDevice *dev, char *id, char *name,
							uint32_t *channels, uint32_t *rate)
{
	id[0] = name[0] = '\0';
	*channels = *rate = 0;
	LPWSTR wid = NULL;
	if (SUCCEEDED(IMMDevice_GetId(dev, &wid)) && wid) {
		wide_utf8(wid, id, FNL_AUDIO_DEVICE_TEXT);
		if (wa.co_free)
			wa.co_free(wid);
	}
	IPropertyStore *store = NULL;
	if (!wa.prop_clear ||
		FAILED(IMMDevice_OpenPropertyStore(dev, STGM_READ, &store)) || !store)
		return;
	PROPVARIANT v;
	memset(&v, 0, sizeof v);
	if (SUCCEEDED(IPropertyStore_GetValue(store, &KEY_FRIENDLY_NAME, &v)) &&
		v.vt == VT_LPWSTR)
		wide_utf8(v.pwszVal, name, FNL_AUDIO_DEVICE_TEXT);
	wa.prop_clear(&v);
	memset(&v, 0, sizeof v);
	WAVEFORMATEX fmt;
	if (SUCCEEDED(IPropertyStore_GetValue(store, &KEY_DEVICE_FORMAT, &v)) &&
		v.vt == VT_BLOB && v.blob.pBlobData && v.blob.cbSize >= sizeof fmt) {
		memcpy(&fmt, v.blob.pBlobData, sizeof fmt);
		*channels = fmt.nChannels;
		*rate = fmt.nSamplesPerSec;
	}
	wa.prop_clear(&v);
	IPropertyStore_Release(store);
}

/* Whether the device `id` names is the default render device for the
 * console. */
static bool device_is_default(IMMDeviceEnumerator *e, const char *id)
{
	IMMDevice *def = NULL;
	if (FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(e, eRender,
														   eConsole, &def)) ||
		!def)
		return false;
	char did[FNL_AUDIO_DEVICE_TEXT], name[FNL_AUDIO_DEVICE_TEXT];
	uint32_t ch, rate;
	device_describe(def, did, name, &ch, &rate);
	IMMDevice_Release(def);
	return did[0] && !strcmp(did, id);
}

static void device_release(WaDevice *d)
{
	if (d->render)
		IAudioRenderClient_Release(d->render);
	if (d->client)
		IAudioClient_Release(d->client);
	if (d->device)
		IMMDevice_Release(d->device);
	if (d->enumerator)
		IMMDeviceEnumerator_Release(d->enumerator);
	memset(d, 0, sizeof *d);
}

static uint64_t device_latency_ns(const FnlAudio *s, const WaDevice *d)
{
	return (uint64_t)d->latency * 100u +
		   (uint64_t)d->target * 1000000000u / s->info.rate;
}

/* A shared-mode period below the engine's default, where the program asks
 * for one and the device's driver offers it (IAudioClient3, Windows 10):
 * the client initialised at it, its frames in `*period`, and 1. 0 where it
 * is not tried -- no period asked below the default, a stream the engine
 * resamples, which it does at its default period alone, or no interface --
 * and -1 where the client refused it, which is then not used again. */
static int init_short(const FnlAudio *s, IAudioClient *client,
					  const WAVEFORMATEX *wfx, UINT32 *period)
{
	if (!s->want_period || !wa.co_free || FNL_FAULT("wasapi-no-short-period"))
		return 0;
	WAVEFORMATEX *mix = NULL;
	if (FAILED(IAudioClient_GetMixFormat(client, &mix)) || !mix)
		return 0;
	/* The engine's rate and channel count: a stream it converts it runs
	 * at its default period alone. */
	const bool same = mix->nSamplesPerSec == s->info.rate &&
					  mix->nChannels == s->device_channels;
	wa.co_free(mix);
	IAudioClient3 *c3 = NULL;
	if (!same || FAILED(IAudioClient_QueryInterface(client, &IID_CLIENT3,
													(void **)&c3)))
		return 0;
	UINT32 def = 0, unit = 0, lo = 0, hi = 0, want = 0;
	if (SUCCEEDED(IAudioClient3_GetSharedModeEnginePeriod(c3, wfx, &def,
														  &unit, &lo, &hi)) &&
		unit) {
		/* The engine's periods are whole multiples of its unit. */
		want = (s->want_period + unit - 1) / unit * unit;
		want = want < lo ? lo : want > hi ? hi : want;
	}
	int rc = 0;
	if (want && want < def) {
		rc = SUCCEEDED(IAudioClient3_InitializeSharedAudioStream(
				 c3, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, want, wfx, NULL))
				 ? 1
				 : -1;
		/* Another client may hold the engine at a period of its own, which
		 * is then the one this stream runs at. */
		WAVEFORMATEX *now = NULL;
		UINT32 cur = 0;
		if (rc > 0 && SUCCEEDED(IAudioClient3_GetCurrentSharedModeEnginePeriod(
						  c3, &now, &cur)) &&
			now)
			wa.co_free(now);
		*period = cur ? cur : want;
	}
	IAudioClient3_Release(c3);
	return rc;
}

/* The device to open into d->device: the one named, while it is there and
 * active, else the default -- or, on the first open, no device where the
 * program said no_fallback. */
static HRESULT device_pick(WaStream *w, WaDevice *d)
{
	const FnlAudio *s = w->s;
	w->on_default = true;
	if (s->want_device[0] && !w->pass_named) {
		WCHAR id[FNL_AUDIO_DEVICE_TEXT];
		DWORD state = 0;
		if (MultiByteToWideChar(CP_UTF8, 0, s->want_device, -1, id,
								FNL_AUDIO_DEVICE_TEXT) > 0 &&
			SUCCEEDED(IMMDeviceEnumerator_GetDevice(d->enumerator, id,
													&d->device))) {
			if (SUCCEEDED(IMMDevice_GetState(d->device, &state)) &&
				state == DEVICE_STATE_ACTIVE) {
				w->on_default = false;
				return S_OK;
			}
			IMMDevice_Release(d->device);
			d->device = NULL;
		}
		if (s->strict && !w->opened_once) {
			fnl_log(FNL_LOG_WARN, "audio: WASAPI has no output %s",
					s->want_device);
			return E_FAIL;
		}
		if (!w->warned)
			fnl_log(FNL_LOG_WARN, "audio: WASAPI has no output %s; the "
								  "default plays",
					s->want_device);
		w->warned = true;
	}
	return IMMDeviceEnumerator_GetDefaultAudioEndpoint(d->enumerator, eRender,
														eConsole, &d->device);
}

/* What fnl_audio_device() says, from the device just opened. */
static void device_report(WaStream *w, WaDevice *d)
{
	char id[FNL_AUDIO_DEVICE_TEXT], name[FNL_AUDIO_DEVICE_TEXT];
	uint32_t channels, rate;
	device_describe(d->device, id, name, &channels, &rate);
	if (id[0])
		audio_device_now(w->s, id, name,
						 device_is_default(d->enumerator, id), channels,
						 rate);
}

static bool top_up(WaStream *w, WaDevice *d);

/* An open that failed with `hr`: said once, and what it had let go. */
static bool open_failed(WaStream *w, WaDevice *d, HRESULT hr)
{
	if (!w->failed_said)
		fnl_log(FNL_LOG_WARN, "audio: WASAPI: error 0x%08lx",
				(unsigned long)hr);
	device_release(d);
	return false;
}

static bool device_open_one(WaStream *w, WaDevice *d)
{
	FnlAudio *s = w->s;
	const bool f32 = s->info.sample == FNL_AUDIO_F32;
	/* Extensible, whose mask says which speaker each channel is: a plain
	 * WAVEFORMATEX says nothing past two. */
	WAVEFORMATEXTENSIBLE ext;
	memset(&ext, 0, sizeof ext);
	WAVEFORMATEX *const fmt = &ext.Format;
	fmt->wFormatTag = WAVE_FORMAT_EXTENSIBLE;
	fmt->nChannels = (WORD)s->device_channels;
	fmt->nSamplesPerSec = s->info.rate;
	fmt->wBitsPerSample = (WORD)(audio_sample_bytes(s) * 8u);
	fmt->nBlockAlign = (WORD)(s->device_channels * audio_sample_bytes(s));
	fmt->nAvgBytesPerSec = s->info.rate * fmt->nBlockAlign;
	fmt->cbSize = (WORD)(sizeof ext - sizeof ext.Format);
	ext.Samples.wValidBitsPerSample = fmt->wBitsPerSample;
	const AudioSpeaker *layout = audio_layout(s->device_channels);
	for (uint32_t i = 0; i < s->device_channels; i++)
		ext.dwChannelMask |= SPEAKER_BIT[layout[i]];
	ext.SubFormat = f32 ? SUBTYPE_FLOAT : SUBTYPE_PCM;
	/* Two periods of buffer where the program names one, so that a period
	 * can be filled while the other plays; the engine takes no less than
	 * its own. */
	const REFERENCE_TIME buffer =
		s->want_period ? (REFERENCE_TIME)s->want_period * 2 * 10000000 /
							 (REFERENCE_TIME)s->info.rate
					   : WA_BUFFER_DEFAULT;
	HRESULT hr = wa.co_create(&CLSID_ENUMERATOR, NULL, CLSCTX_ALL,
							  &IID_ENUMERATOR, (void **)&d->enumerator);
	if (SUCCEEDED(hr))
		hr = device_pick(w, d);
	if (SUCCEEDED(hr))
		hr = IMMDevice_Activate(d->device, &IID_CLIENT, CLSCTX_ALL, NULL,
								(void **)&d->client);
	/* The engine's period in frames: the short one where it took, else
	 * its default, read once the client is up. */
	UINT32 period = 0;
	const int short_rc =
		SUCCEEDED(hr) ? init_short(s, d->client, fmt, &period) : 0;
	if (short_rc < 0) {
		/* A client whose initialisation failed is not tried again. */
		IAudioClient_Release(d->client);
		d->client = NULL;
		period    = 0;
		hr = IMMDevice_Activate(d->device, &IID_CLIENT, CLSCTX_ALL, NULL,
								(void **)&d->client);
	}
	const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
						AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
						AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
	if (SUCCEEDED(hr) && short_rc <= 0)
		hr = IAudioClient_Initialize(d->client, AUDCLNT_SHAREMODE_SHARED,
									 flags, buffer, 0, fmt, NULL);
	if (SUCCEEDED(hr))
		hr = IAudioClient_GetBufferSize(d->client, &d->frames);
	if (SUCCEEDED(hr))
		hr = IAudioClient_GetStreamLatency(d->client, &d->latency);
	if (SUCCEEDED(hr))
		hr = IAudioClient_GetService(d->client, &IID_RENDER,
									 (void **)&d->render);
	if (SUCCEEDED(hr))
		hr = IAudioClient_SetEventHandle(d->client, w->wake);
	if (FAILED(hr))
		return open_failed(w, d, hr);
	if (!period) {
		REFERENCE_TIME t = 0, least = 0;
		IAudioClient_GetDevicePeriod(d->client, &t, &least);
		period = (UINT32)((uint64_t)t * s->info.rate / 10000000u);
	}
	if (!period)
		period = d->frames / 2u;
	const UINT32 most = period > s->want_period ? period : s->want_period;
	d->target = most <= d->frames / 2u ? most * 2u : d->frames;
	d->dry_at = w->dry_carry;
	w->dry_carry = 0.0;
	/* The first device's period alone is what the stream opened with:
	 * fnl_audio_info() reads it from any thread with no lock once the open
	 * has returned, so a device opened later leaves it be. */
	if (!s->info.period)
		s->info.period = period;
	fnl_atomic_store_u64(&s->latency_ns, device_latency_ns(s, d));
	/* Filled before it starts, as the engine wants: started empty, it
	 * plays its first period as silence, and the first fill is a period
	 * late. A buffer that will not fill is a device already gone. */
	if (!top_up(w, d)) {
		if (!w->failed_said)
			fnl_log(FNL_LOG_WARN, "audio: WASAPI: the device would not fill");
		w->dry_carry = d->dry_at;
		device_release(d);
		return false;
	}
	hr = IAudioClient_Start(d->client);
	if (FAILED(hr)) {
		w->dry_carry = d->dry_at;
		return open_failed(w, d, hr);
	}
	if (short_rc > 0)
		fnl_log(FNL_LOG_INFO, "audio: WASAPI: a %u-frame engine period",
				(unsigned)period);
	w->opened_once = true;
	device_report(w, d);
	return true;
}

/* The device the pick gives, and where that is the one named and it will
 * not open -- another program holds it exclusively, its driver refuses the
 * format -- the default in its place, as for a device not there; the next
 * move of the default tries the named one again: a device held is still
 * active, so no change of its state says when it is let go. Not where the
 * program said no_fallback and nothing has played. */
static bool device_open(WaStream *w, WaDevice *d)
{
	/* As the pick leaves it, and true where the open failed before there
	 * was one: then there is no named device to pass by. */
	w->on_default = true;
	if (device_open_one(w, d))
		return true;
	if (w->on_default || (w->s->strict && !w->opened_once))
		return false;
	if (!w->refused_said)
		fnl_log(FNL_LOG_WARN, "audio: WASAPI: %s would not open; the "
							  "default plays",
				w->s->want_device);
	w->refused_said = true;
	w->pass_named = true;
	const bool ok = device_open_one(w, d);
	w->pass_named = false;
	return ok;
}

/* The stream's next device, after one lost or left: the clock has counted
 * up to `from`, 0 where that is not known, and goes on from there on this
 * device or, where there is none, in count_without(). */
static bool device_take(WaStream *w, WaDevice *d, double from)
{
	w->dry_carry    = from;
	const bool live = device_open(w, d);
	w->gone_at      = live ? 0.0 : w->dry_carry;
	w->dry_carry    = 0.0;
	w->failed_said  = !live;
	return live;
}

/* The buffer filled to its target. An empty buffer found after it ran dry
 * was an underrun: the engine played silence for the time between, and
 * those frames are reported skipped. False where the device is gone. */
static bool top_up(WaStream *w, WaDevice *d)
{
	FnlAudio *s = w->s;
	UINT32 padding = 0;
	/* Any failure leaves the device unusable -- gone, or the engine shut
	 * down -- so the caller releases it and looks for one again, rather
	 * than standing with a stream that never fills. */
	HRESULT hr = IAudioClient_GetCurrentPadding(d->client, &padding);
	if (FAILED(hr))
		return false;
	const UINT32 n = d->target > padding ? d->target - padding : 0;
	BYTE *data = NULL;
	if (n == 0)
		return true;
	hr = IAudioRenderClient_GetBuffer(d->render, n, &data);
	if (FAILED(hr))
		return false;
	const double now = now_seconds();
	uint32_t skipped = 0;
	if (padding == 0 && d->dry_at > 0.0 && now > d->dry_at &&
		now - d->dry_at < 1.0)
		skipped = (uint32_t)((now - d->dry_at) * s->info.rate);
	d->dry_at = now + (double)(padding + n) / s->info.rate;
	audio_run(s, data, n, skipped);
	IAudioRenderClient_ReleaseBuffer(d->render, n, 0);
	fnl_atomic_store_u64(&s->latency_ns, device_latency_ns(s, d));
	return true;
}

/* No device: the stream's clock kept for the program, a period at a time,
 * for WA_REOPEN_S, as the null stream keeps it -- from where it has been
 * counted to (WaStream::gone_at), where that was under a second ago or is to
 * come, its frames being counted already. */
static void count_without(WaStream *w)
{
	FnlAudio *s = w->s;
	const uint32_t period = s->info.period ? s->info.period
										   : s->info.rate / 100u;
	const double step = (double)period / s->info.rate;
	const double now0 = now_seconds();
	const double until = now0 + WA_REOPEN_S;
	double at = now0;
	if (w->gone_at > 0.0 && now0 - w->gone_at < 1.0)
		at = w->gone_at;
	while (!fnl_atomic_load_bool(&w->stop) && at < until) {
		const double now = now_seconds();
		if (at > now) {
			/* A wake that is not the stop -- a device notification --
			 * only looks at the clock again; it must not add a period
			 * before its time. */
			const double left = at - now;
			const DWORD ms = left < 3600.0 ? (DWORD)(left * 1e3) + 1u : 1u;
			WaitForSingleObject(w->wake, ms);
			continue;
		}
		audio_run(s, NULL, period, 0);
		at += step;
	}
	w->gone_at = at;
}

static void *wa_run(void *arg)
{
	WaStream *w = arg;
	DWORD task = 0;
	HANDLE mmcss = wa.av_set ? wa.av_set(L"Pro Audio", &task) : NULL;
	const bool com = SUCCEEDED(wa.co_init(NULL, COINIT_MULTITHREADED));
	/* Told when the default changes, on an enumerator of the stream's
	 * own: without it the stream stays where it is until its device
	 * goes. */
	w->notify.iface.lpVtbl = (IMMNotificationClientVtbl *)&NOTIFY_VTBL;
	w->notify.w = w;
	if (com && SUCCEEDED(wa.co_create(&CLSID_ENUMERATOR, NULL, CLSCTX_ALL,
									  &IID_ENUMERATOR,
									  (void **)&w->watcher)))
		w->registered =
			SUCCEEDED(IMMDeviceEnumerator_RegisterEndpointNotificationCallback(
				w->watcher, &w->notify.iface));
	WaDevice d = { 0 };
	w->ok = com && device_open(w, &d);
	SetEvent(w->opened);
	bool live = w->ok;
	while (w->ok && !fnl_atomic_load_bool(&w->stop)) {
		if (!live) {
			count_without(w);
			/* What a notification said while there was no device, the
			 * open below answers: kept, it would reopen at once the
			 * device just opened. */
			fnl_atomic_store_bool(&w->moved, false);
			if (!fnl_atomic_load_bool(&w->stop))
				live = device_take(w, &d, w->gone_at);
			if (live)
				fnl_log(FNL_LOG_INFO, "audio: WASAPI: on a device again");
			continue;
		}
		/* A wait that ran out tops up too: that is how a device which
		 * stopped signalling is found gone. */
		WaitForSingleObject(w->wake, WA_WAIT_MS);
		if (fnl_atomic_load_bool(&w->stop))
			break;
		/* The default moved, or a device came on, and the stream with it
		 * where it plays on the default: the device named, where that is
		 * what came back, else the new default, opened at once, and the
		 * clock kept, as a device gone keeps it, where it will not open. */
		if (fnl_atomic_load_bool(&w->moved)) {
			fnl_atomic_store_bool(&w->moved, false);
			if (w->on_default) {
				const double dry = d.dry_at;
				IAudioClient_Stop(d.client);
				device_release(&d);
				live = device_take(w, &d, dry);
				if (!live)
					fnl_log(FNL_LOG_WARN, "audio: WASAPI: the new default "
										  "would not open");
				continue;
			}
			/* On the device named, which stays: what fnl_audio_device()
			 * says of it, whether it is the default now among them. */
			device_report(w, &d);
		}
		if (!top_up(w, &d)) {
			fnl_log(FNL_LOG_WARN, "audio: WASAPI: the device went away");
			w->gone_at = d.dry_at;
			device_release(&d);
			live = false;
		}
	}
	if (d.client)
		IAudioClient_Stop(d.client);
	device_release(&d);
	/* Unregistered before the stream that holds the object is freed: the
	 * call returns once no notification is under way. */
	if (w->registered)
		IMMDeviceEnumerator_UnregisterEndpointNotificationCallback(
			w->watcher, &w->notify.iface);
	if (w->watcher)
		IMMDeviceEnumerator_Release(w->watcher);
	if (com)
		wa.co_uninit();
	if (mmcss)
		wa.av_revert(mmcss);
	return NULL;
}

static void wa_free(WaStream *w)
{
	if (w->opened)
		CloseHandle(w->opened);
	if (w->wake)
		CloseHandle(w->wake);
	free(w);
}

static void wa_close(FnlAudio *s)
{
	WaStream *w = s->impl;
	fnl_atomic_store_bool(&w->stop, true);
	SetEvent(w->wake);
	fnl_thread_join(w->thread);
	wa_free(w);
	s->impl = NULL;
}

bool audio_open_wasapi(FnlAudio *s)
{
	if (!wa_load())
		return false;
	WaStream *w = calloc(1, sizeof *w);
	if (!w)
		return false;
	w->s = s;
	w->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
	w->opened = CreateEventW(NULL, TRUE, FALSE, NULL);
	s->info.backend = FNL_AUDIO_WASAPI;
	if (!w->wake || !w->opened ||
		!fnl_thread_start(&w->thread, wa_run, w)) {
		wa_free(w);
		return false;
	}
	s->impl = w;
	s->close = wa_close;
	WaitForSingleObject(w->opened, INFINITE);
	if (!w->ok) {
		wa_close(s);
		return false;
	}
	return true;
}

/* fnl_audio_devices()'s list, made on a thread of its own: COM is then
 * the library's to start in the apartment it wants, whatever the
 * caller's thread has started already. */
typedef struct {
	AudioDeviceList *list;
	bool ok;
} WaList;

static void *wa_list_run(void *arg)
{
	WaList *l = arg;
	if (FAILED(wa.co_init(NULL, COINIT_MULTITHREADED)))
		return NULL;
	IMMDeviceEnumerator *e = NULL;
	IMMDeviceCollection *all = NULL;
	UINT n = 0;
	if (SUCCEEDED(wa.co_create(&CLSID_ENUMERATOR, NULL, CLSCTX_ALL,
							   &IID_ENUMERATOR, (void **)&e)) &&
		SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(
			e, eRender, DEVICE_STATE_ACTIVE, &all)) &&
		SUCCEEDED(IMMDeviceCollection_GetCount(all, &n))) {
		char def[FNL_AUDIO_DEVICE_TEXT] = "";
		IMMDevice *dd = NULL;
		uint32_t ch, rate;
		if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(
				e, eRender, eConsole, &dd)) &&
			dd) {
			char name[FNL_AUDIO_DEVICE_TEXT];
			device_describe(dd, def, name, &ch, &rate);
			IMMDevice_Release(dd);
		}
		l->ok = true;
		for (UINT i = 0; i < n && l->ok; i++) {
			IMMDevice *dev = NULL;
			if (FAILED(IMMDeviceCollection_Item(all, i, &dev)) || !dev)
				continue;
			char id[FNL_AUDIO_DEVICE_TEXT], name[FNL_AUDIO_DEVICE_TEXT];
			device_describe(dev, id, name, &ch, &rate);
			IMMDevice_Release(dev);
			if (id[0])
				l->ok = audio_device_add(l->list, id, name,
										 def[0] && !strcmp(id, def), ch, rate);
		}
	}
	if (all)
		IMMDeviceCollection_Release(all);
	if (e)
		IMMDeviceEnumerator_Release(e);
	wa.co_uninit();
	return NULL;
}

bool audio_devices_wasapi(AudioDeviceList *list)
{
	if (!wa_load())
		return false;
	WaList l = { list, false };
	FnlThread t;
	if (!fnl_thread_start(&t, wa_list_run, &l))
		return false;
	fnl_thread_join(t);
	return l.ok;
}

#endif /* _WIN32 */
