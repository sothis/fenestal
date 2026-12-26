/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The audio stream on macOS: the default output unit, fed the program's sample
 * format, rate and layout -- stereo for mono -- each channel labelled with
 * its speaker, which the unit converts and maps for the device and moves to
 * whatever device the user makes the default. A device the program named is
 * played by the HAL's output unit set to it instead, which this file moves
 * to the default while the device is gone, and back. Core Audio calls the
 * render callback on its own real-time I/O thread, through audio_serve():
 * with no output left it calls nothing, and audio.c's watch keeps the
 * stream's clock meanwhile.
 *
 * AudioToolbox, CoreAudio and CoreFoundation, for the devices' names, are
 * opened at run time (core/dynlib.h) rather than linked, as WASAPI's ole32
 * is: the frameworks a consumer links are the window's (README *Consuming*),
 * and a program that opens no stream loads none of them. Their headers give
 * each entry's type.
 */

#include "core/app.h"

#include "audio/audio.h"
#include "core/dynlib.h"

#if defined(__APPLE__)

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>

#define CA_TOOLBOX                                                             \
	"/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox"
#define CA_CORE "/System/Library/Frameworks/CoreAudio.framework/CoreAudio"
#define CA_CF                                                                  \
	"/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation"

static struct {
	__typeof__(&AudioComponentFindNext) find_next;
	__typeof__(&AudioComponentInstanceNew) instance_new;
	__typeof__(&AudioComponentInstanceDispose) instance_dispose;
	__typeof__(&AudioUnitSetProperty) set_property;
	__typeof__(&AudioUnitGetProperty) get_property;
	__typeof__(&AudioUnitInitialize) initialize;
	__typeof__(&AudioUnitUninitialize) uninitialize;
	__typeof__(&AudioOutputUnitStart) start;
	__typeof__(&AudioOutputUnitStop) stop;
	__typeof__(&AudioObjectGetPropertyData) object_get;
	__typeof__(&AudioObjectGetPropertyDataSize) object_size;
	__typeof__(&AudioObjectAddPropertyListener) listen;
	__typeof__(&AudioObjectRemovePropertyListener) unlisten;
	/* A device's name and UID, which come as CFStrings: NULL where
	 * CoreFoundation will not open, and the devices then have neither. */
	__typeof__(&CFStringGetCString) cf_string;
	__typeof__(&CFRelease) cf_release;
} ca;

static FnlMutex ca_once = FNL_MUTEX_STATIC;

static bool ca_load(void)
{
	static int loaded; /* 1 loaded, -1 refused */
	fnl_mutex_lock(&ca_once);
	if (!loaded) {
		loaded = -1;
		static const char *const TOOLBOX[] = { CA_TOOLBOX, NULL };
		static const char *const CORE[] = { CA_CORE, NULL };
		char why[256];
		void *tb = fnl_lib_open(TOOLBOX, why, sizeof why);
		void *core = tb ? fnl_lib_open(CORE, why, sizeof why) : NULL;
		bool ok = tb && core;
#define CA_SYM(lib, field, sym)                                                \
	if (ok && !(ca.field = (__typeof__(ca.field))fnl_lib_sym(lib, sym))) {     \
		snprintf(why, sizeof why, "no %s", sym);                               \
		ok = false;                                                            \
	}
		CA_SYM(tb, find_next, "AudioComponentFindNext")
		CA_SYM(tb, instance_new, "AudioComponentInstanceNew")
		CA_SYM(tb, instance_dispose, "AudioComponentInstanceDispose")
		CA_SYM(tb, set_property, "AudioUnitSetProperty")
		CA_SYM(tb, get_property, "AudioUnitGetProperty")
		CA_SYM(tb, initialize, "AudioUnitInitialize")
		CA_SYM(tb, uninitialize, "AudioUnitUninitialize")
		CA_SYM(tb, start, "AudioOutputUnitStart")
		CA_SYM(tb, stop, "AudioOutputUnitStop")
		CA_SYM(core, object_get, "AudioObjectGetPropertyData")
		CA_SYM(core, object_size, "AudioObjectGetPropertyDataSize")
		CA_SYM(core, listen, "AudioObjectAddPropertyListener")
		CA_SYM(core, unlisten, "AudioObjectRemovePropertyListener")
#undef CA_SYM
		static const char *const CF[] = { CA_CF, NULL };
		void *cf = ok ? fnl_lib_open(CF, NULL, 0) : NULL;
		if (cf) {
			ca.cf_string = (__typeof__(ca.cf_string))fnl_lib_sym(
				cf, "CFStringGetCString");
			ca.cf_release =
				(__typeof__(ca.cf_release))fnl_lib_sym(cf, "CFRelease");
			if (!ca.cf_release)
				ca.cf_string = NULL;
		}
		if (ok)
			loaded = 1;
		else
			fnl_log(FNL_LOG_WARN, "audio: Core Audio: %s", why);
	}
	const bool ok = loaded > 0;
	fnl_mutex_unlock(&ca_once);
	return ok;
}

/* audio.h's speakers as Core Audio's labels: the back pair its rear
 * surround, the side pair its surround, as in its 7.1 layouts. */
static const AudioChannelLabel CA_LABEL[AUDIO_CHANNELS_MAX] = {
	[AUDIO_FL] = kAudioChannelLabel_Left,
	[AUDIO_FR] = kAudioChannelLabel_Right,
	[AUDIO_FC] = kAudioChannelLabel_Center,
	[AUDIO_LFE] = kAudioChannelLabel_LFEScreen,
	[AUDIO_BL] = kAudioChannelLabel_RearSurroundLeft,
	[AUDIO_BR] = kAudioChannelLabel_RearSurroundRight,
	[AUDIO_SL] = kAudioChannelLabel_LeftSurround,
	[AUDIO_SR] = kAudioChannelLabel_RightSurround,
};

/* The unit told which speaker each of the stream's channels is, so it maps
 * them onto the device's. Where it will not take the layout, the channels
 * go to the device's in order, which a stereo stream does not mind; a line
 * says so for a surround one. */
static void set_layout(const FnlAudio *s, AudioComponentInstance unit)
{
	union {
		AudioChannelLayout layout;
		unsigned char bytes[sizeof(AudioChannelLayout) +
							AUDIO_CHANNELS_MAX *
								sizeof(AudioChannelDescription)];
	} u;
	memset(&u, 0, sizeof u);
	const uint32_t n = s->device_channels;
	const AudioSpeaker *layout = audio_layout(n);
	u.layout.mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
	u.layout.mNumberChannelDescriptions = n;
	/* Past the struct's declared one, through a pointer into the union,
	 * whose bytes have room for them. */
	AudioChannelDescription *desc =
		(AudioChannelDescription *)(void *)(u.bytes +
											offsetof(AudioChannelLayout,
													 mChannelDescriptions));
	for (uint32_t i = 0; i < n; i++)
		desc[i].mChannelLabel = CA_LABEL[layout[i]];
	const UInt32 size =
		(UInt32)(offsetof(AudioChannelLayout, mChannelDescriptions) +
				 n * sizeof(AudioChannelDescription));
	const OSStatus st =
		ca.set_property(unit, kAudioUnitProperty_AudioChannelLayout,
						kAudioUnitScope_Input, 0, &u.layout, size);
	if (st != noErr && n > 2)
		fnl_log(FNL_LOG_WARN, "audio: Core Audio: the %u-channel layout was "
							  "refused (%d); channels go to the device's in "
							  "order",
				n, (int)st);
}

typedef struct CaStreamTag {
	FnlAudio *s;
	AudioComponentInstance unit;
	bool initialized, started, listening;
	/* A device named: the unit is the HAL's, set to it, and to the
	 * default while it is gone (`fallen`), following that as the
	 * default unit would, until it is back. Both listeners' own, under
	 * `move`, since Core Audio calls them on threads of its choosing. */
	bool named, fallen, watching;
	FnlMutex move;
	/* What the listeners are handed in its place, and the live list they
	 * find it in by that (ca_listened()). */
	uintptr_t serial;
	struct CaStreamTag *next_live;
	/* The I/O thread's own, between one render and the next. */
	bool timed;       /* next_time holds */
	bool in_step;     /* the last call started where the one before ended */
	double next_time; /* the sample time the next call should start at */
} CaStream;

/* A property of a device's output scope, 0 where it will not read. */
static UInt32 device_u32(AudioDeviceID dev, AudioObjectPropertySelector sel)
{
	const AudioObjectPropertyAddress addr = {
		sel, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain
	};
	UInt32 v = 0, size = sizeof v;
	if (ca.object_get(dev, &addr, 0, NULL, &size, &v) != noErr)
		return 0;
	return v;
}

/* A device's frames a second, 0 where it will not read. */
static Float64 device_rate(AudioDeviceID dev)
{
	Float64 rate = 0;
	const AudioObjectPropertyAddress addr = {
		kAudioDevicePropertyNominalSampleRate,
		kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
	};
	UInt32 size = sizeof rate;
	if (dev == kAudioObjectUnknown ||
		ca.object_get(dev, &addr, 0, NULL, &size, &rate) != noErr ||
		!(rate > 0))
		return 0;
	return rate;
}

/* A device's latency, safety offset and I/O buffer in ns, and the I/O
 * buffer -- the frames each render is asked for -- in the stream's frames,
 * at the stream's rate rather than the device's. 0 for each where it will
 * not read. */
static void device_figures(AudioDeviceID dev, uint32_t stream_rate,
						   uint64_t *ns, uint32_t *period)
{
	*ns = 0;
	*period = 0;
	const Float64 rate = device_rate(dev);
	if (!(rate > 0))
		return;
	const UInt32 io = device_u32(dev, kAudioDevicePropertyBufferFrameSize);
	const UInt32 frames = device_u32(dev, kAudioDevicePropertyLatency) +
						  device_u32(dev, kAudioDevicePropertySafetyOffset) +
						  io;
	*ns = (uint64_t)((double)frames * 1e9 / rate);
	*period = (uint32_t)((double)io * stream_rate / rate + 0.5);
}

/* `frames` of a stream at `stream_rate` as the device's I/O buffer: at the
 * device's rate, within the range it takes. 0 where it will not say. */
static UInt32 device_frames(AudioDeviceID dev, uint32_t frames,
							uint32_t stream_rate)
{
	const Float64 rate = device_rate(dev);
	if (!(rate > 0))
		return 0;
	double want = (double)frames * rate / stream_rate;
	AudioValueRange range = { 0, 0 };
	const AudioObjectPropertyAddress addr = {
		kAudioDevicePropertyBufferFrameSizeRange,
		kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain
	};
	UInt32 size = sizeof range;
	if (ca.object_get(dev, &addr, 0, NULL, &size, &range) == noErr &&
		range.mMaximum >= range.mMinimum && range.mMinimum > 0) {
		want = want < range.mMinimum ? range.mMinimum : want;
		want = want > range.mMaximum ? range.mMaximum : want;
	}
	return (UInt32)(want + 0.5);
}

/* The device a stream would play on, or kAudioObjectUnknown. A Mac with no
 * output device -- a Hackintosh without its codec's driver -- still makes
 * the default output unit and starts it, and then never calls its render
 * callback: refused here instead, so the null stream is what the program
 * has, and the log says so. */
static AudioDeviceID default_output(void)
{
	AudioDeviceID dev = kAudioObjectUnknown;
	UInt32 size = sizeof dev;
	const AudioObjectPropertyAddress addr = {
		kAudioHardwarePropertyDefaultOutputDevice,
		kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
	};
	if (ca.object_get(kAudioObjectSystemObject, &addr, 0, NULL, &size,
					  &dev) != noErr)
		return kAudioObjectUnknown;
	return dev;
}

/* The device the unit plays on, or kAudioObjectUnknown. */
static AudioDeviceID unit_device(AudioComponentInstance unit)
{
	AudioDeviceID dev = kAudioObjectUnknown;
	UInt32 size = sizeof dev;
	if (ca.get_property(unit, kAudioOutputUnitProperty_CurrentDevice,
						kAudioUnitScope_Global, 0, &dev, &size) != noErr)
		return kAudioObjectUnknown;
	return dev;
}

/* A device's CFString property as UTF-8 into `out`, cut on a character's
 * boundary to fit; empty where it will not read. */
static void device_text(AudioDeviceID dev, AudioObjectPropertySelector sel,
						char *out, size_t cap)
{
	out[0] = '\0';
	if (!ca.cf_string)
		return;
	const AudioObjectPropertyAddress addr = {
		sel, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
	};
	CFStringRef str = NULL;
	UInt32 size = sizeof str;
	if (ca.object_get(dev, &addr, 0, NULL, &size, &str) != noErr || !str)
		return;
	char buf[4 * FNL_AUDIO_DEVICE_TEXT];
	if (!ca.cf_string(str, buf, sizeof buf, kCFStringEncodingUTF8))
		buf[0] = '\0';
	ca.cf_release(str);
	audio_text_copy(out, cap, buf);
}

/* A device's output channels, every stream's together: 0 for one that is
 * input alone, which is no output. */
static uint32_t device_outputs(AudioDeviceID dev)
{
	const AudioObjectPropertyAddress addr = {
		kAudioDevicePropertyStreamConfiguration,
		kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain
	};
	UInt32 size = 0;
	if (ca.object_size(dev, &addr, 0, NULL, &size) != noErr ||
		size < sizeof(AudioBufferList))
		return 0;
	AudioBufferList *list = malloc(size);
	uint32_t n = 0;
	if (list && ca.object_get(dev, &addr, 0, NULL, &size, list) == noErr &&
		size >= offsetof(AudioBufferList, mBuffers)) {
		/* No more buffers than the bytes it wrote hold. */
		const size_t room = (size - offsetof(AudioBufferList, mBuffers)) /
							sizeof(AudioBuffer);
		for (UInt32 i = 0; i < list->mNumberBuffers && i < room; i++)
			n += list->mBuffers[i].mNumberChannels;
	}
	free(list);
	return n;
}

/* Every device the system has, in a malloc'd array of `*n`; NULL where it
 * has none or will not say. */
static AudioDeviceID *all_devices(UInt32 *n)
{
	*n = 0;
	const AudioObjectPropertyAddress addr = {
		kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal,
		kAudioObjectPropertyElementMain
	};
	UInt32 size = 0;
	if (ca.object_size(kAudioObjectSystemObject, &addr, 0, NULL, &size) !=
			noErr ||
		size < sizeof(AudioDeviceID))
		return NULL;
	AudioDeviceID *dev = malloc(size);
	if (dev && ca.object_get(kAudioObjectSystemObject, &addr, 0, NULL, &size,
							 dev) == noErr) {
		*n = size / (UInt32)sizeof *dev;
		return dev;
	}
	free(dev);
	return NULL;
}

/* The output device whose UID is `uid`, or kAudioObjectUnknown: by UID,
 * which outlives the device's number, renumbered as it comes and goes. */
static AudioDeviceID find_output(const char *uid)
{
	UInt32 n = 0;
	AudioDeviceID *dev = all_devices(&n);
	AudioDeviceID found = kAudioObjectUnknown;
	for (UInt32 i = 0; i < n && found == kAudioObjectUnknown; i++) {
		char id[FNL_AUDIO_DEVICE_TEXT];
		device_text(dev[i], kAudioDevicePropertyDeviceUID, id, sizeof id);
		if (id[0] && !strcmp(id, uid) && device_outputs(dev[i]))
			found = dev[i];
	}
	free(dev);
	return found;
}

/* What fnl_audio_device() says, from the device the stream plays on. */
static void device_report(CaStream *c, AudioDeviceID dev)
{
	char id[FNL_AUDIO_DEVICE_TEXT], name[FNL_AUDIO_DEVICE_TEXT];
	device_text(dev, kAudioDevicePropertyDeviceUID, id, sizeof id);
	device_text(dev, kAudioObjectPropertyName, name, sizeof name);
	if (id[0])
		audio_device_now(c->s, id, name, dev == default_output(),
						 device_outputs(dev), (uint32_t)device_rate(dev));
}

/* The stream's latency from `dev`. The period stays the one the stream
 * opened with, which fnl_audio_info() reads with no lock. */
static void device_latency(CaStream *c, AudioDeviceID dev)
{
	uint64_t ns = 0;
	uint32_t period = 0;
	device_figures(dev, c->s->info.rate, &ns, &period);
	if (ns)
		fnl_atomic_store_u64(&c->s->latency_ns, ns);
}

/* The period asked of `dev`, as its I/O buffer: a wish, which the device
 * may hold to the least any of its clients asks. The buffer counts the
 * device's frames, the period the stream's. Then a render is asked for no
 * more than the unit's slice, whose default a long period can pass: every
 * render would then fail. The device's frames or the stream's, whichever
 * are more -- a slow stream on a fast device counts six device frames to
 * one -- and twice that, for the converter's rounding. With the unit not
 * initialised, at the open and at a move: the buffer is each device's own,
 * and the next device's rate may want a larger slice. */
static void unit_period(CaStream *c, AudioDeviceID dev)
{
	const FnlAudio *s = c->s;
	if (!s->want_period)
		return;
	const UInt32 want = device_frames(dev, s->want_period, s->info.rate);
	if (want)
		(void)ca.set_property(c->unit, kAudioDevicePropertyBufferFrameSize,
							  kAudioUnitScope_Global, 0, &want, sizeof want);
	const UInt32 more = want > s->want_period ? want : s->want_period;
	const UInt32 need = more * 2u;
	UInt32 most = 0, size = sizeof most;
	if (ca.get_property(c->unit, kAudioUnitProperty_MaximumFramesPerSlice,
						kAudioUnitScope_Global, 0, &most, &size) == noErr &&
		most < need)
		(void)ca.set_property(c->unit, kAudioUnitProperty_MaximumFramesPerSlice,
							  kAudioUnitScope_Global, 0, &need, sizeof need);
}

/* The same buffer asked of the default device the system moved the default
 * unit to: the unit goes on running, so its slice, which cannot be set then,
 * stays the open's, and a faster device is asked for no more of its own
 * frames than unit_period() would have made that slice for. */
static void default_period(CaStream *c, AudioDeviceID dev)
{
	const FnlAudio *s = c->s;
	UInt32 want =
		s->want_period ? device_frames(dev, s->want_period, s->info.rate) : 0;
	UInt32 most = 0, size = sizeof most;
	if (want &&
		ca.get_property(c->unit, kAudioUnitProperty_MaximumFramesPerSlice,
						kAudioUnitScope_Global, 0, &most, &size) == noErr &&
		most >= 2u && want > most / 2u)
		want = most / 2u;
	if (want)
		(void)ca.set_property(c->unit, kAudioDevicePropertyBufferFrameSize,
							  kAudioUnitScope_Global, 0, &want, sizeof want);
}

/* The HAL unit moved to `dev`, `move` held: stopped, which waits for the
 * render under way, set and started again. The render's timing begins
 * again with it, the new device's sample times being no continuation of
 * the old one's; the frames between are the watch's to count. */
static void unit_move(CaStream *c, AudioDeviceID dev) FNL_REQUIRES(c->move)
{
	/* A move that failed left the unit on the device and not started: it is
	 * tried again at the next word of a change. */
	if (dev == kAudioObjectUnknown ||
		(c->started && dev == unit_device(c->unit)))
		return;
	if (c->started)
		ca.stop(c->unit);
	if (c->initialized)
		ca.uninitialize(c->unit);
	c->started = c->initialized = false;
	c->timed = c->in_step = false;
	OSStatus st =
		ca.set_property(c->unit, kAudioOutputUnitProperty_CurrentDevice,
						kAudioUnitScope_Global, 0, &dev, sizeof dev);
	if (st == noErr)
		unit_period(c, dev);
	if (st == noErr && (st = ca.initialize(c->unit)) == noErr)
		c->initialized = true;
	if (st == noErr && (st = ca.start(c->unit)) == noErr)
		c->started = true;
	if (st != noErr) {
		fnl_log(FNL_LOG_WARN, "audio: Core Audio: the move to another device "
							  "failed (%d)",
				(int)st);
		return;
	}
	device_latency(c, dev);
	device_report(c, dev);
}

static const AudioObjectPropertyAddress DEFAULT_OUTPUT = {
	kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal,
	kAudioObjectPropertyElementMain
};

static const AudioObjectPropertyAddress DEVICES = {
	kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal,
	kAudioObjectPropertyElementMain
};

/* The streams a listener may still be called for. A listener is handed a
 * stream's serial, not the stream, and finds it here under `ca_live_lock`,
 * held for all the listener does: Core Audio's removal does not wait for a
 * call it has dispatched, so one may arrive after the stream is closed, and
 * then finds nothing. Listeners run seldom -- a device came or went -- so
 * one lock for every stream costs nothing. Taken before any stream's
 * `move`, never after. */
static FnlMutex ca_live_lock = FNL_MUTEX_STATIC;
static CaStream *ca_live;
static uintptr_t ca_serial;

/* The stream a listener was registered for, NULL where it has closed;
 * `ca_live_lock` held. */
static CaStream *ca_listened(void *user) FNL_REQUIRES(ca_live_lock)
{
	for (CaStream *c = ca_live; c; c = c->next_live)
		if (c->serial == (uintptr_t)user)
			return c;
	return NULL;
}

/* The default output changed -- headphones in, a display's speakers
 * chosen. The default unit moves with it on its own, and a HAL unit fallen
 * to the default is moved here; one on the device it was named stays.
 * On a thread of Core Audio's, never the I/O thread. */
static OSStatus default_changed(AudioObjectID obj, UInt32 n,
								const AudioObjectPropertyAddress *addrs,
								void *user)
{
	(void)obj, (void)n, (void)addrs;
	fnl_mutex_lock(&ca_live_lock);
	CaStream *c = ca_listened(user);
	if (!c) {
		fnl_mutex_unlock(&ca_live_lock);
		return noErr;
	}
	fnl_mutex_lock(&c->move);
	if (!c->named) {
		const AudioDeviceID dev = default_output();
		default_period(c, dev);
		device_latency(c, dev);
		device_report(c, dev);
	} else if (c->fallen) {
		unit_move(c, default_output());
	} else {
		/* Whether it is the default now. */
		device_report(c, unit_device(c->unit));
	}
	fnl_mutex_unlock(&c->move);
	fnl_mutex_unlock(&ca_live_lock);
	return noErr;
}

/* A device came or went: the one named, gone, leaves the stream on the
 * default, and back, has it again. A HAL unit whose device is gone is
 * never called again, so this is what keeps a named stream heard. */
static OSStatus devices_changed(AudioObjectID obj, UInt32 n,
								const AudioObjectPropertyAddress *addrs,
								void *user)
{
	(void)obj, (void)n, (void)addrs;
	fnl_mutex_lock(&ca_live_lock);
	CaStream *c = ca_listened(user);
	if (!c) {
		fnl_mutex_unlock(&ca_live_lock);
		return noErr;
	}
	fnl_mutex_lock(&c->move);
	const AudioDeviceID dev = find_output(c->s->want_device);
	if (!c->fallen && dev == kAudioObjectUnknown) {
		fnl_log(FNL_LOG_WARN, "audio: Core Audio: %s went away; the default "
							  "plays",
				c->s->want_device);
		c->fallen = true;
		unit_move(c, default_output());
	} else if (c->fallen && dev != kAudioObjectUnknown) {
		fnl_log(FNL_LOG_INFO, "audio: Core Audio: %s is back",
				c->s->want_device);
		c->fallen = false;
		unit_move(c, dev);
	} else if (dev != kAudioObjectUnknown) {
		/* Gone and back between two of these: the same device under the
		 * new number Core Audio gives one that returns. Nothing where the
		 * number is the unit's (unit_move()). */
		unit_move(c, dev);
	}
	fnl_mutex_unlock(&c->move);
	fnl_mutex_unlock(&ca_live_lock);
	return noErr;
}

static OSStatus render(void *user, AudioUnitRenderActionFlags *flags,
					   const AudioTimeStamp *stamp, UInt32 bus, UInt32 frames,
					   AudioBufferList *data)
{
	(void)flags, (void)bus;
	CaStream *c = user;
	FnlAudio *s = c->s;
	/* The render's sample time: a call starting later than the last one
	 * ended skipped the frames between. It counts the stream's frames where
	 * each call starts where the last ended; where it counts the device's
	 * at another rate, no call does, and nothing is counted. */
	uint32_t skipped = 0;
	if (stamp && (stamp->mFlags & kAudioTimeStampSampleTimeValid)) {
		const double d = stamp->mSampleTime - c->next_time;
		if (c->timed && c->in_step && d > 0.5 && d < (double)s->info.rate)
			skipped = (uint32_t)(d + 0.5);
		c->in_step = c->timed && d > -0.5 && d < 0.5;
		c->next_time = stamp->mSampleTime + frames;
		c->timed = true;
	} else {
		/* No sample time to compare: the next one that has it starts the
		 * count over rather than reading this call's frames as skipped. */
		c->timed = c->in_step = false;
	}
	if (data && data->mNumberBuffers > 0 && data->mBuffers[0].mData)
		audio_serve(s, data->mBuffers[0].mData, frames, skipped);
	return noErr;
}

static void ca_close(FnlAudio *s)
{
	CaStream *c = s->impl;
	/* First: the listeners read the stream, which is freed below. Out of
	 * the live list, under the lock a listener holds throughout, no call
	 * under way or still to come reaches it (ca_listened()). */
	if (c->listening)
		(void)ca.unlisten(kAudioObjectSystemObject, &DEFAULT_OUTPUT,
						  default_changed, (void *)c->serial);
	if (c->watching)
		(void)ca.unlisten(kAudioObjectSystemObject, &DEVICES, devices_changed,
						  (void *)c->serial);
	fnl_mutex_lock(&ca_live_lock);
	for (CaStream **at = &ca_live; *at; at = &(*at)->next_live)
		if (*at == c) {
			*at = c->next_live;
			break;
		}
	fnl_mutex_unlock(&ca_live_lock);
	if (c->started)
		ca.stop(c->unit);
	if (c->initialized)
		ca.uninitialize(c->unit);
	if (c->unit)
		ca.instance_dispose(c->unit);
	fnl_mutex_destroy(&c->move);
	free(c);
	s->impl = NULL;
}

bool audio_open_coreaudio(FnlAudio *s)
{
	if (!ca_load())
		return false;
	/* A device named is played on by the HAL's unit, set to it; one not
	 * there is the default unit's, or no stream where the program said
	 * no_fallback. A named stream whose device is away plays on the default
	 * and watches the list for it to come back. */
	const bool wanted = s->want_device[0] != '\0';
	AudioDeviceID named = kAudioObjectUnknown;
	bool missing = false;
	if (wanted) {
		named = find_output(s->want_device);
		if (named == kAudioObjectUnknown && s->strict) {
			fnl_log(FNL_LOG_WARN, "audio: Core Audio has no output %s",
					s->want_device);
			return false;
		}
		if (named == kAudioObjectUnknown) {
			fnl_log(FNL_LOG_WARN, "audio: Core Audio has no output %s; the "
								  "default plays",
					s->want_device);
			missing = true;
		}
	}
	const AudioDeviceID target =
		named != kAudioObjectUnknown ? named : default_output();
	if (target == kAudioObjectUnknown) {
		fnl_log(FNL_LOG_WARN, "audio: Core Audio: no output device");
		return false;
	}
	CaStream *c = calloc(1, sizeof *c);
	if (!c)
		return false;
	c->s = s;
	c->named = wanted;
	c->fallen = missing;
	fnl_mutex_init(&c->move);
	fnl_mutex_lock(&ca_live_lock);
	c->serial    = ++ca_serial;
	c->next_live = ca_live;
	ca_live      = c;
	fnl_mutex_unlock(&ca_live_lock);
	s->impl = c;
	s->close = ca_close;
	s->info.backend = FNL_AUDIO_COREAUDIO;
	AudioComponentDescription desc = {
		kAudioUnitType_Output,
		c->named ? kAudioUnitSubType_HALOutput
				 : kAudioUnitSubType_DefaultOutput,
		kAudioUnitManufacturer_Apple, 0, 0
	};
	AudioComponent comp = ca.find_next(NULL, &desc);
	OSStatus st = comp ? ca.instance_new(comp, &c->unit) : -1;
	if (st == noErr && c->named)
		st = ca.set_property(c->unit, kAudioOutputUnitProperty_CurrentDevice,
							 kAudioUnitScope_Global, 0, &target, sizeof target);
	const bool f32 = s->info.sample == FNL_AUDIO_F32;
	const UInt32 frame_bytes =
		(UInt32)(s->device_channels * audio_sample_bytes(s));
	const AudioStreamBasicDescription fmt = {
		.mSampleRate = s->info.rate,
		.mFormatID = kAudioFormatLinearPCM,
		.mFormatFlags = (f32 ? kLinearPCMFormatFlagIsFloat
							 : kLinearPCMFormatFlagIsSignedInteger) |
						kLinearPCMFormatFlagIsPacked,
		.mBytesPerPacket = frame_bytes,
		.mFramesPerPacket = 1,
		.mBytesPerFrame = frame_bytes,
		.mChannelsPerFrame = s->device_channels,
		.mBitsPerChannel = (UInt32)(audio_sample_bytes(s) * 8u),
	};
	if (st == noErr)
		st = ca.set_property(c->unit, kAudioUnitProperty_StreamFormat,
							 kAudioUnitScope_Input, 0, &fmt, sizeof fmt);
	if (st == noErr)
		set_layout(s, c->unit);
	const AURenderCallbackStruct cb = { render, c };
	if (st == noErr)
		st = ca.set_property(c->unit, kAudioUnitProperty_SetRenderCallback,
							 kAudioUnitScope_Input, 0, &cb, sizeof cb);
	if (st == noErr)
		unit_period(c, target);
	if (st == noErr && (st = ca.initialize(c->unit)) == noErr)
		c->initialized = true;
	/* The period is the device's I/O buffer as the stream sees it, and not
	 * the unit's MaximumFramesPerSlice, which is a ceiling -- 4096 on some
	 * Macs -- that a render is seldom asked for. That ceiling only where the
	 * device will not say. */
	uint64_t ns = 0;
	uint32_t period = 0;
	if (st == noErr)
		device_figures(target, s->info.rate, &ns, &period);
	if (st == noErr && !period) {
		UInt32 most = 0, size = sizeof most;
		(void)ca.get_property(c->unit, kAudioUnitProperty_MaximumFramesPerSlice,
							  kAudioUnitScope_Global, 0, &most, &size);
		period = most;
	}
	s->info.period = period ? period : 512u;
	fnl_atomic_store_u64(&s->latency_ns, ns);
	if (st == noErr && (st = ca.start(c->unit)) == noErr)
		c->started = true;
	if (st == noErr) {
		const AudioDeviceID playing = unit_device(c->unit);
		device_report(c, playing != kAudioObjectUnknown ? playing : target);
	}
	if (st == noErr)
		c->listening = ca.listen(kAudioObjectSystemObject, &DEFAULT_OUTPUT,
								 default_changed, (void *)c->serial) == noErr;
	if (st == noErr && c->named)
		c->watching = ca.listen(kAudioObjectSystemObject, &DEVICES,
								devices_changed, (void *)c->serial) == noErr;
	/* It may have come while the unit was opening, before the list was
	 * watched: find it again rather than play the default until the next
	 * change. */
	if (st == noErr) {
		fnl_mutex_lock(&c->move);
		if (c->fallen) {
			const AudioDeviceID back = find_output(s->want_device);
			if (back != kAudioObjectUnknown) {
				fnl_log(FNL_LOG_INFO, "audio: Core Audio: %s is back",
						s->want_device);
				c->fallen = false;
				unit_move(c, back);
			}
		}
		fnl_mutex_unlock(&c->move);
	}
	if (st != noErr) {
		fnl_log(FNL_LOG_WARN, "audio: Core Audio: error %d", (int)st);
		ca_close(s);
		return false;
	}
	return true;
}

/* The output devices, each with its UID, name, channels and rate: one
 * question to the HAL for each, no unit made. */
bool audio_devices_coreaudio(AudioDeviceList *list)
{
	if (!ca_load() || !ca.cf_string)
		return false;
	UInt32 n = 0;
	AudioDeviceID *dev = all_devices(&n);
	const AudioDeviceID def = default_output();
	bool ok = true;
	for (UInt32 i = 0; i < n && ok; i++) {
		const uint32_t channels = device_outputs(dev[i]);
		if (!channels)
			continue;
		char id[FNL_AUDIO_DEVICE_TEXT], name[FNL_AUDIO_DEVICE_TEXT];
		device_text(dev[i], kAudioDevicePropertyDeviceUID, id, sizeof id);
		device_text(dev[i], kAudioObjectPropertyName, name, sizeof name);
		if (id[0])
			ok = audio_device_add(list, id, name, dev[i] == def, channels,
								  (uint32_t)device_rate(dev[i]));
	}
	free(dev);
	return ok;
}

#endif /* __APPLE__ */
