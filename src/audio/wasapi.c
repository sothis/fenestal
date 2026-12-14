/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The audio stream on Windows: WASAPI in shared mode on the default render
 * device, in the program's sample format, rate and layout -- stereo for
 * mono -- described by WAVEFORMATEXTENSIBLE's channel mask, which the
 * engine converts and remaps for the device (AUTOCONVERTPCM),
 * event-driven. The stream runs on a thread of the library's, registered
 * with the Multimedia Class Scheduler as "Pro Audio", which needs no
 * rights; each event fills the buffer to two periods, not to its end,
 * every frame queued being one more frame of latency. A program that asks
 * for a period below the engine's default of about 10 ms gets one where
 * Windows 10's IAudioClient3 and the device's driver offer it, at the
 * engine's own rate and channels, and the default otherwise.
 *
 * ole32 and avrt are opened at run time (core/dynlib.h) rather than linked:
 * the link line a consumer inherits is the window's (README *Consuming*),
 * and a program that opens no stream loads neither. The interfaces'
 * identifiers are defined here rather than through initguid.h, which the
 * SDKs handle differently.
 *
 * The default device going away -- headphones pulled, a USB card unplugged
 * -- invalidates the client. The thread then counts the stream's frames on
 * the clock as the null stream does, and opens the new default device every
 * half second until one opens.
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

typedef HRESULT(WINAPI *CoInitializeExFn)(LPVOID, DWORD);
typedef void(WINAPI *CoUninitializeFn)(void);
typedef HRESULT(WINAPI *CoCreateInstanceFn)(REFCLSID, LPUNKNOWN, DWORD,
											REFIID, LPVOID *);
typedef void(WINAPI *CoTaskMemFreeFn)(LPVOID);
typedef HANDLE(WINAPI *AvSetFn)(LPCWSTR, LPDWORD);
typedef BOOL(WINAPI *AvRevertFn)(HANDLE);

static struct {
	CoInitializeExFn co_init;
	CoUninitializeFn co_uninit;
	CoCreateInstanceFn co_create;
	CoTaskMemFreeFn co_free; /* NULL: no short period, which needs it */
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
		void *ole = fnl_lib_open(OLE, why, sizeof why);
		if (ole) {
			wa.co_init = (CoInitializeExFn)fnl_lib_sym(ole, "CoInitializeEx");
			wa.co_uninit =
				(CoUninitializeFn)fnl_lib_sym(ole, "CoUninitialize");
			wa.co_create =
				(CoCreateInstanceFn)fnl_lib_sym(ole, "CoCreateInstance");
			wa.co_free = (CoTaskMemFreeFn)fnl_lib_sym(ole, "CoTaskMemFree");
		}
		void *avrt = fnl_lib_open(AVRT, NULL, 0);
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

typedef struct {
	FnlAudio *s;
	FnlThread thread;
	HANDLE wake;   /* the device's event, and close's */
	HANDLE opened; /* set once the first open has an answer */
	FnlAtomicBool stop;
	bool ok;       /* the first open's answer */
} WaStream;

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

static bool device_open(WaStream *w, WaDevice *d)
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
		hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(d->enumerator, eRender,
														 eConsole, &d->device);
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
	if (FAILED(hr)) {
		fnl_log(FNL_LOG_WARN, "audio: WASAPI: error 0x%08lx",
				(unsigned long)hr);
		device_release(d);
		return false;
	}
	if (!period) {
		REFERENCE_TIME t = 0;
		IAudioClient_GetDevicePeriod(d->client, &t, NULL);
		period = (UINT32)((uint64_t)t * s->info.rate / 10000000u);
	}
	if (!period)
		period = d->frames / 2u;
	const UINT32 most = period > s->want_period ? period : s->want_period;
	d->target = most <= d->frames / 2u ? most * 2u : d->frames;
	d->dry_at = 0.0;
	/* The first device's period alone is what the stream opened with:
	 * fnl_audio_info() reads it from any thread with no lock once the open
	 * has returned, so a device opened later leaves it be. */
	if (!s->info.period)
		s->info.period = period;
	fnl_atomic_store_u64(&s->latency_ns, device_latency_ns(s, d));
	hr = IAudioClient_Start(d->client);
	if (FAILED(hr)) {
		fnl_log(FNL_LOG_WARN, "audio: WASAPI: error 0x%08lx",
				(unsigned long)hr);
		device_release(d);
		return false;
	}
	if (short_rc > 0)
		fnl_log(FNL_LOG_INFO, "audio: WASAPI: a %u-frame engine period",
				(unsigned)period);
	return true;
}

/* The buffer filled to its target. An empty buffer found after it ran dry
 * was an underrun: the engine played silence for the time between, and
 * those frames are reported skipped. False where the device is gone. */
static bool top_up(WaStream *w, WaDevice *d)
{
	FnlAudio *s = w->s;
	UINT32 padding = 0;
	HRESULT hr = IAudioClient_GetCurrentPadding(d->client, &padding);
	if (FAILED(hr))
		return hr != AUDCLNT_E_DEVICE_INVALIDATED;
	const UINT32 n = d->target > padding ? d->target - padding : 0;
	BYTE *data = NULL;
	if (n == 0)
		return true;
	hr = IAudioRenderClient_GetBuffer(d->render, n, &data);
	if (FAILED(hr))
		return hr != AUDCLNT_E_DEVICE_INVALIDATED;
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
 * for WA_REOPEN_S, as the null stream keeps it. */
static void count_without(WaStream *w)
{
	FnlAudio *s = w->s;
	const uint32_t period = s->info.period ? s->info.period
										   : s->info.rate / 100u;
	const double step = (double)period / s->info.rate;
	const double until = now_seconds() + WA_REOPEN_S;
	double at = now_seconds();
	while (!fnl_atomic_load_bool(&w->stop) && at < until) {
		audio_run(s, NULL, period, 0);
		at += step;
		const double now = now_seconds();
		if (at > now)
			WaitForSingleObject(w->wake, (DWORD)((at - now) * 1e3) + 1u);
	}
}

static void *wa_run(void *arg)
{
	WaStream *w = arg;
	DWORD task = 0;
	HANDLE mmcss = wa.av_set ? wa.av_set(L"Pro Audio", &task) : NULL;
	const bool com = SUCCEEDED(wa.co_init(NULL, COINIT_MULTITHREADED));
	WaDevice d = { 0 };
	w->ok = com && device_open(w, &d);
	SetEvent(w->opened);
	bool live = w->ok;
	while (w->ok && !fnl_atomic_load_bool(&w->stop)) {
		if (!live) {
			count_without(w);
			if (!fnl_atomic_load_bool(&w->stop) && device_open(w, &d)) {
				fnl_log(FNL_LOG_INFO, "audio: WASAPI: on the default "
									  "device again");
				live = true;
			}
			continue;
		}
		/* A wait that ran out tops up too: that is how a device which
		 * stopped signalling is found gone. */
		WaitForSingleObject(w->wake, WA_WAIT_MS);
		if (fnl_atomic_load_bool(&w->stop))
			break;
		if (!top_up(w, &d)) {
			fnl_log(FNL_LOG_WARN, "audio: WASAPI: the device went away");
			device_release(&d);
			live = false;
		}
	}
	if (d.client)
		IAudioClient_Stop(d.client);
	device_release(&d);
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

#endif /* _WIN32 */
