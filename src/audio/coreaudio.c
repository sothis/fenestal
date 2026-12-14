/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The audio stream on macOS: the default output unit, fed the program's
 * sample format, rate and layout -- stereo for mono -- each channel labelled
 * with its speaker, which the unit converts and maps for the device
 * and moves to whatever device the user makes the default. Core Audio calls
 * the render callback on its own real-time I/O thread, through
 * audio_serve(): with no output left it calls nothing, and audio.c's watch
 * keeps the stream's clock meanwhile.
 *
 * AudioToolbox and CoreAudio are opened at run time (core/dynlib.h) rather
 * than linked, as WASAPI's ole32 is: the frameworks a consumer links are
 * the window's (README *Consuming*), and a program that opens no stream
 * loads neither. Their headers give each entry's type.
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
	__typeof__(&AudioObjectAddPropertyListener) listen;
	__typeof__(&AudioObjectRemovePropertyListener) unlisten;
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
		CA_SYM(core, listen, "AudioObjectAddPropertyListener")
		CA_SYM(core, unlisten, "AudioObjectRemovePropertyListener")
#undef CA_SYM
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

typedef struct {
	FnlAudio *s;
	AudioComponentInstance unit;
	bool initialized, started, listening;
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

/* A device's latency, safety offset and I/O buffer in ns, and the I/O
 * buffer -- the frames each render is asked for -- in the stream's frames,
 * at the stream's rate rather than the device's. 0 for each where it will
 * not read. */
static void device_figures(AudioDeviceID dev, uint32_t stream_rate,
						   uint64_t *ns, uint32_t *period)
{
	*ns = 0;
	*period = 0;
	if (dev == kAudioObjectUnknown)
		return;
	Float64 rate = 0;
	const AudioObjectPropertyAddress addr = {
		kAudioDevicePropertyNominalSampleRate,
		kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
	};
	UInt32 size = sizeof rate;
	if (ca.object_get(dev, &addr, 0, NULL, &size, &rate) != noErr ||
		!(rate > 0))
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
	if (dev == kAudioObjectUnknown)
		return 0;
	Float64 rate = 0;
	AudioObjectPropertyAddress addr = { kAudioDevicePropertyNominalSampleRate,
										kAudioObjectPropertyScopeGlobal,
										kAudioObjectPropertyElementMain };
	UInt32 size = sizeof rate;
	if (ca.object_get(dev, &addr, 0, NULL, &size, &rate) != noErr ||
		!(rate > 0))
		return 0;
	double want = (double)frames * rate / stream_rate;
	AudioValueRange range = { 0, 0 };
	addr.mSelector = kAudioDevicePropertyBufferFrameSizeRange;
	addr.mScope = kAudioObjectPropertyScopeOutput;
	size = sizeof range;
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

static const AudioObjectPropertyAddress DEFAULT_OUTPUT = {
	kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal,
	kAudioObjectPropertyElementMain
};

/* The default output changed -- headphones in, a display's speakers
 * chosen -- and the unit with it: the latency is the new device's. On a
 * thread of Core Audio's, never the I/O thread. The period stays the one
 * the stream opened with, which fnl_audio_info() reads with no lock. */
static OSStatus default_changed(AudioObjectID obj, UInt32 n,
								const AudioObjectPropertyAddress *addrs,
								void *user)
{
	(void)obj, (void)n, (void)addrs;
	CaStream *c = user;
	uint64_t ns = 0;
	uint32_t period = 0;
	device_figures(default_output(), c->s->info.rate, &ns, &period);
	if (ns)
		fnl_atomic_store_u64(&c->s->latency_ns, ns);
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
	}
	if (data->mNumberBuffers > 0 && data->mBuffers[0].mData)
		audio_serve(s, data->mBuffers[0].mData, frames, skipped);
	return noErr;
}

static void ca_close(FnlAudio *s)
{
	CaStream *c = s->impl;
	/* First: the listener reads the stream, which is freed below. */
	if (c->listening)
		(void)ca.unlisten(kAudioObjectSystemObject, &DEFAULT_OUTPUT,
						  default_changed, c);
	if (c->started)
		ca.stop(c->unit);
	if (c->initialized)
		ca.uninitialize(c->unit);
	if (c->unit)
		ca.instance_dispose(c->unit);
	free(c);
	s->impl = NULL;
}

bool audio_open_coreaudio(FnlAudio *s)
{
	if (!ca_load())
		return false;
	if (default_output() == kAudioObjectUnknown) {
		fnl_log(FNL_LOG_WARN, "audio: Core Audio: no output device");
		return false;
	}
	CaStream *c = calloc(1, sizeof *c);
	if (!c)
		return false;
	c->s = s;
	s->impl = c;
	s->close = ca_close;
	s->info.backend = FNL_AUDIO_COREAUDIO;
	AudioComponentDescription desc = { kAudioUnitType_Output,
									   kAudioUnitSubType_DefaultOutput,
									   kAudioUnitManufacturer_Apple, 0, 0 };
	AudioComponent comp = ca.find_next(NULL, &desc);
	OSStatus st = comp ? ca.instance_new(comp, &c->unit) : -1;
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
	/* The period asked for, as the device's I/O buffer: a wish, which the
	 * device may hold to the least any of its clients asks. The buffer
	 * counts the device's frames, the period the stream's. */
	UInt32 want = 0;
	if (st == noErr && s->want_period) {
		want = device_frames(default_output(), s->want_period, s->info.rate);
		if (want)
			(void)ca.set_property(c->unit, kAudioDevicePropertyBufferFrameSize,
								  kAudioUnitScope_Global, 0, &want,
								  sizeof want);
	}
	/* A render is asked for no more than the unit's slice, whose default a
	 * long period can pass: every render would then fail. The device's
	 * frames or the stream's, whichever are more -- a slow stream on a fast
	 * device counts six device frames to one -- and twice that, for the
	 * converter's rounding. */
	if (st == noErr && s->want_period) {
		const UInt32 more = want > s->want_period ? want : s->want_period;
		const UInt32 need = more * 2u;
		UInt32 most = 0, size = sizeof most;
		if (ca.get_property(c->unit, kAudioUnitProperty_MaximumFramesPerSlice,
							kAudioUnitScope_Global, 0, &most, &size) == noErr &&
			most < need)
			(void)ca.set_property(c->unit,
								  kAudioUnitProperty_MaximumFramesPerSlice,
								  kAudioUnitScope_Global, 0, &need,
								  sizeof need);
	}
	if (st == noErr && (st = ca.initialize(c->unit)) == noErr)
		c->initialized = true;
	/* The period is the device's I/O buffer as the stream sees it, and not
	 * the unit's MaximumFramesPerSlice, which is a ceiling -- 4096 on some
	 * Macs -- that a render is seldom asked for. That ceiling only where the
	 * device will not say. */
	uint64_t ns = 0;
	uint32_t period = 0;
	if (st == noErr)
		device_figures(unit_device(c->unit), s->info.rate, &ns, &period);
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
	if (st == noErr)
		c->listening = ca.listen(kAudioObjectSystemObject, &DEFAULT_OUTPUT,
								 default_changed, c) == noErr;
	if (st != noErr) {
		fnl_log(FNL_LOG_WARN, "audio: Core Audio: error %d", (int)st);
		ca_close(s);
		return false;
	}
	return true;
}

#endif /* __APPLE__ */
