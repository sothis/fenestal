/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The Metal device: choosing it, its queue, the one pair of functions that
 * builds and tears down everything below it for startup and loss recovery
 * alike, the seam's table and the public interop.
 *
 * Where the Vulkan renderer has an instance, a device and a swapchain, this
 * one has a device and the window's CAMetalLayer, whose drawables are the
 * swapchain's images (target.m, surface_cocoa.m). DESIGN *One shader source*
 * has the conventions the shaders keep; the MSL is spirv-cross's, compiled
 * here at run time, since only Xcode has Metal's offline compiler.
 */

#include "core/app.h"

#include "renderer/metal/metal_internal.h"

/* ---- loss ---------------------------------------------------------------- */

bool mt_cb_lost(App *a, id<MTLCommandBuffer> cb)
{
	const char *why;
	if (cb.status == MTLCommandBufferStatusError) {
		if (cb.error.code == MTLCommandBufferErrorDeviceRemoved) {
			a->device_lost = true;
			return true;
		}
		why = cb.error.localizedDescription.UTF8String ?: "(no reason)";
	} else if (FNL_FAULT("metal-cb-failed")) {
		/* Asked after the real status, so a GPU truly removed still wins. */
		why = "FNL_FAULT";
	} else {
		MT(a)->cb_retried = false;
		return false;
	}
	/* Any other failure -- NotPermitted among them, which is a permission
	 * or background failure and not a GPU gone -- is that frame's, said
	 * once and drawn again. */
	if (!MT(a)->cb_failed_said)
		fnl_log(FNL_LOG_WARN, "a frame's command buffer failed: %s", why);
	MT(a)->cb_failed_said = true;
	/* It was shown all the same, a present going by the buffer's schedule,
	 * and a window at rest would keep it: one frame more, and not a second
	 * where that one fails too. */
	if (!MT(a)->cb_retried)
		a->present_retry = true;
	MT(a)->cb_retried = true;
	return false;
}

/* Metal has no question to ask a device about itself: a GPU taken away --
 * an eGPU unplugged -- shows as a command buffer that failed with
 * MTLCommandBufferErrorDeviceRemoved, which mt_cb_lost() reads as each
 * frame slot comes round. So this is the flag that left. */
bool mt_device_lost(App *a)
{
	return a->device_lost;
}

void mt_wait_idle(App *a)
{
	struct RendererState *g = MT(a);
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		id<MTLCommandBuffer> cb = g->slot_cb[i];
		if (cb && cb.status < MTLCommandBufferStatusCompleted)
			[cb waitUntilCompleted];
		g->slot_cb[i] = nil;
	}
}

/* Every MSL stage built for one device's overlay, kept by the source it came
 * from: the overlay asks for more stages than it has -- the fullscreen
 * vertex stage and the blit fragment are shared -- and a compile is tens
 * of milliseconds. The table is the device's, in RendererState, since a
 * second window's overlay compiles for its own device on its own render
 * thread; mt_functions_forget() empties it at the top, so a rebuild builds
 * again rather than handing back a function from the old device. */

void mt_functions_forget(App *a)
{
	struct RendererState *g = MT(a);
	for (int i = 0; i < MT_STAGE_MAX; i++) {
		g->fn_src[i] = NULL;
		g->fn[i]     = nil;
	}
	g->fn_n = 0;
}

/* One stage, from MSL text: its own library, since spirv-cross names every
 * entry main0, and nil with the compiler's words in `err`. Metal keeps what
 * it has compiled in the system's shader cache, so a second start costs a
 * lookup. A device's methods may be called from any thread. */
static id<MTLFunction> compile_stage(id<MTLDevice> device, const char *msl,
									 NSError **err)
{
	MTLCompileOptions *o = [[MTLCompileOptions alloc] init];
	o.languageVersion = MTLLanguageVersion2_1;
	id<MTLLibrary> lib = [device
		newLibraryWithSource:[NSString stringWithUTF8String:msl]
					 options:o
					   error:err];
	return [lib newFunctionWithName:@"main0"];
}

/* The distinct stages of `msl` not yet in the table, compiled side by side
 * -- a first launch has no shader cache, and each of them is tens of
 * milliseconds, on one core after another -- and put in the table. One that
 * fails is left for mt_function(), which compiles it again and says why. */
void mt_functions_warm(App *a, const char *const *msl, int n)
{
	struct RendererState *g = MT(a);
	const char *todo[MT_STAGE_MAX];
	int m = 0;
	for (int i = 0; i < n; i++) {
		bool seen = false;
		for (int k = 0; k < g->fn_n && !seen; k++)
			seen = g->fn_src[k] == msl[i];
		for (int k = 0; k < m && !seen; k++)
			seen = todo[k] == msl[i];
		if (!seen && m < MT_STAGE_MAX - g->fn_n)
			todo[m++] = msl[i];
	}
	if (m < 2)
		return;
	__strong id<MTLFunction> *made =
		(__strong id<MTLFunction> *)calloc((size_t)m, sizeof *made);
	if (!made)
		return;
	id<MTLDevice> device = g->device;
	const char *const *src = todo;
	dispatch_apply((size_t)m,
				   dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
				   ^(size_t i) {
					   NSError *err = nil;
					   made[i]      = compile_stage(device, src[i], &err);
				   });
	for (int i = 0; i < m; i++) {
		if (made[i]) {
			g->fn_src[g->fn_n] = todo[i];
			g->fn[g->fn_n++]   = made[i];
		}
		made[i] = nil;
	}
	free(made);
}

/* The function table is appended to by mt_functions_warm() and, where a warm
 * compile failed, by mt_function() itself -- which overlay.m's pipeline build
 * calls from dispatch_apply workers. One lock for the table, so a failed
 * warm cannot have several threads appending to it at once. */
static FnlMutex mt_fn_lock = FNL_MUTEX_STATIC;

id<MTLFunction> mt_function(App *a, const char *what, const char *msl)
{
	struct RendererState *g = MT(a);
	fnl_mutex_lock(&mt_fn_lock);
	for (int i = 0; i < g->fn_n; i++)
		if (g->fn_src[i] == msl) {
			id<MTLFunction> hit = g->fn[i];
			fnl_mutex_unlock(&mt_fn_lock);
			return hit;
		}

	NSError *err = nil;
	id<MTLFunction> fn = compile_stage(g->device, msl, &err);
	if (!fn) {
		fnl_log(FNL_LOG_ERROR, "the %s shader did not compile: %s", what,
				err.localizedDescription.UTF8String ?: "(no log)");
		fnl_mutex_unlock(&mt_fn_lock);
		return nil;
	}
	if (g->fn_n < MT_STAGE_MAX) {
		g->fn_src[g->fn_n] = msl;
		g->fn[g->fn_n++]   = fn;
	}
	fnl_mutex_unlock(&mt_fn_lock);
	return fn;
}

/* ---- the device ---------------------------------------------------------- */

/* `d` as the list and fnl_gpu_kind_at() name it. Unified memory is the
 * integrated GPU's, and Apple silicon's; a removable one is an eGPU,
 * discrete by its nature. Every other field zero: the entry is published
 * whole, and a stale field is a ranking key no figure matches. */
static void metal_entry(id<MTLDevice> d, GpuEntry *e)
{
	*e = (GpuEntry){ 0 };
	snprintf(e->name, sizeof e->name, "%s", d.name.UTF8String ?: "(unnamed)");
	text_one_line(e->name, '?');
	e->kind = d.removable ? FNL_GPU_KIND_DISCRETE
			: d.hasUnifiedMemory || d.lowPower ? FNL_GPU_KIND_INTEGRATED
											   : FNL_GPU_KIND_DISCRETE;
	e->renderer = FNL_RENDERER_METAL;
	e->direct   = true; /* its layer is the window's */
}

/* MTLCopyAllDevices() in its order, as choose_device() lists it: every
 * device draws into the window's layer, the one not driving its display by
 * a copy between GPUs. */
static int mt_list_gpus(App *a, GpuEntry *out, int max)
{
	(void)a;
	int n = 0;
	/* On a thread of the library's with no pool, and the names are
	 * autoreleased. */
	@autoreleasepool {
		for (id<MTLDevice> d in MTLCopyAllDevices())
			if (n < max)
				metal_entry(d, &out[n++]);
	}
	return n;
}

/* Every device Metal lists, as the Vulkan renderer lists its devices, and
 * the one to use: the name or the number the caller asked for (FNL_GPU),
 * else the one the window's display is
 * driven by -- the layer's preferred device, which costs no copy between
 * GPUs -- else the system's default. */
static id<MTLDevice> choose_device(App *a)
{
	NSArray<id<MTLDevice>> *all = MTLCopyAllDevices();
	id<MTLDevice> pick = nil;
	int n = 0;
	/* The same list, for fnl_gpu_count() and the titlebar: entry i is
	 * gpu_index i + 1. */
	static FNL_THREAD_LOCAL GpuEntry list[GPU_LIST_MAX];
	for (id<MTLDevice> d in all) {
		GpuEntry e;
		metal_entry(d, &e);
		if (n < GPU_LIST_MAX)
			list[n] = e;
		/* The kind as the list gives it, not lowPower's alone. */
		char kind[48];
		snprintf(kind, sizeof kind, "%s%s%s", app_gpu_kind_word(e.kind),
				 d.removable ? ", removable" : "",
				 d.headless ? ", headless" : "");
		app_gpu_inventory(a, n++, e.name, kind);
		const bool asked = (a->gpu_want[0] && app_name_has(e.name, a->gpu_want))
						|| (a->gpu_index > 0 && a->gpu_index == n);
		if (asked && !pick)
			pick = d;
	}
	if (!pick && (a->gpu_want[0] || a->gpu_index > 0))
		fnl_log(FNL_LOG_WARN, "no device is the GPU asked for; the "
				"display's is used");
	if (!pick)
		pick = MT(a)->layer.preferredDevice;
	if (!pick)
		pick = MTLCreateSystemDefaultDevice();
	int cur = -1, i = 0;
	for (id<MTLDevice> d in all) {
		if (d == pick)
			cur = i;
		i++;
	}
	/* The pick, for a ranked tie (GpuEntry::pick_rank): the layer's
	 * preferred device, or the system's default. */
	if (cur >= 0 && cur < GPU_LIST_MAX)
		list[cur].pick_rank = 1;
	app_gpu_list_publish(a, list, n, cur);
	return pick;
}

/* What FSAA multisamples at: the best of 4x and 2x the device takes; 1 when
 * it takes neither. One count serves the colour and the depth alike. */
static void choose_samples(App *a)
{
	int best = 1;
	for (int s = 4; s >= 2 && best == 1; s /= 2)
		if ([MT(a)->device supportsTextureSampleCount:(NSUInteger)s])
			best = s;
	if (FNL_FAULT("no-msaa"))
		best = 1;
	MT(a)->samples = best;
	fnl_atomic_store_u32(&a->msaa_samples, (uint32_t)best);
}

/* ---- the output's colour --------------------------------------------------
 *
 * Extended-range where the screen has headroom and the space was asked for:
 * RGBA16Float drawables in extended linear sRGB, whose own 1.0 is SDR white,
 * so the library's unit is the target's and sdr_scale is 1. The screen is
 * AppKit's and the render thread may not touch it, so the backend publishes
 * the headroom (app_publish_peak, at open and whenever the window's screen
 * changes) and this reads it back. The layer's colour space and EDR flag are
 * this file's, since the drawables and every pipeline are.
 */
static float screen_peak(App *a)
{
	fnl_mutex_lock(&a->lock);
	const float peak = a->display_peak;
	fnl_mutex_unlock(&a->lock);
	return peak;
}

/* A window that opened on a screen with no headroom is on one that has it, so
 * the space it asked for can be granted: the drawables and the pipelines are
 * SDR's, and are built again. Nothing is owed the other way -- a float layer
 * shows an SDR screen what it can show, at the peak the frames are told. */
bool mt_colour_moved(App *a)
{
	const bool offered = screen_peak(a) > 1.0f;
	app_publish_hdr_offered(a, offered);
	return !MT(a)->hdr && app_color_is_hdr(a->want_color) &&
		   !a->color_named && offered;
}

static FnlResult choose_colour(App *a)
{
	struct RendererState *g = MT(a);
	g->color_format = MT_COLOR_FORMAT;
	g->hdr          = false;
	g->layer.pixelFormat = g->color_format;
	g->layer.wantsExtendedDynamicRangeContent = NO;
	CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
	if (srgb) {
		g->layer.colorspace = srgb;
		CGColorSpaceRelease(srgb);
	}

	if (app_color_is_hdr(a->want_color) && screen_peak(a) > 1.0f) {
		g->hdr          = true;
		g->color_format = MTLPixelFormatRGBA16Float;
		g->layer.pixelFormat = g->color_format;
		CGColorSpaceRef ext =
			CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB);
		if (ext) {
			g->layer.colorspace = ext;
			CGColorSpaceRelease(ext);
		}
		/* EDR content is what the layer shows above SDR white; without the
		 * flag it clamps at 1.0 whatever the format. */
		g->layer.wantsExtendedDynamicRangeContent = YES;
	}
	app_publish_color(a, g->hdr ? FNL_COLOR_EXTENDED_LINEAR : FNL_COLOR_SRGB,
					  1.0f);
	/* A named space is taken or refused, as FNL_RENDERER's name is. */
	if (a->color_named &&
		(FnlColorSpace)(g->hdr ? FNL_COLOR_EXTENDED_LINEAR : FNL_COLOR_SRGB) !=
			a->want_color)
		return fnl_fail(FNL_ERR_UNSUPPORTED,
						"FNL_COLOR=%s was named, and this display presents %s",
						app_color_key(a->want_color),
						app_color_key(g->hdr ? FNL_COLOR_EXTENDED_LINEAR
											 : FNL_COLOR_SRGB));
	return FNL_OK;
}

/* ---- building and tearing down ------------------------------------------- */

/* Everything below the layer, in dependency order. As on Vulkan: no
 * unwinding on failure, since destroy_device_objects() is safe on any
 * prefix -- every object is nil until the call that made it succeeded. */
static FnlResult create_device_objects(App *a)
{
	struct RendererState *g = MT(a);
	@autoreleasepool {
		g->device = choose_device(a);
		if (!g->device)
			return fnl_fail(FNL_ERR_NO_DEVICE, "no Metal device");
		char name[GPU_NAME_MAX];
		snprintf(name, sizeof name, "%s",
				 g->device.name.UTF8String ?: "(unnamed)");
		fnl_mutex_lock(&a->lock);
		snprintf(a->gpu_name, sizeof a->gpu_name, "%s", name);
		fnl_mutex_unlock(&a->lock);
		fnl_log(FNL_LOG_INFO, "GPU in use: %s (Metal)", name);
		/* Metal's API validation (MTL_DEBUG_LAYER=1) hands out its own
		 * device class, a wrapper of the driver's: said, since a layer
		 * asked for by the environment that did not come up says so to
		 * nobody, and a checker round on the Mac looks for this line. */
		if ([NSStringFromClass([g->device class]) containsString:@"Debug"])
			fnl_log(FNL_LOG_INFO, "Metal: API validation is on");

		g->queue = [g->device newCommandQueue];
		if (!g->queue)
			return fnl_fail(FNL_ERR_NO_DEVICE, "newCommandQueue failed");

		/* The layer is the window's, and every device made for it is
		 * handed it again: one rebuilt after a loss may be another GPU. */
		/* In a transaction of their own, committed here: a rebuild runs on
		 * the render thread, which has no run loop to commit the implicit
		 * one, and every later transaction there would nest in it. */
		[CATransaction begin];
		[CATransaction setDisableActions:YES];
		g->layer.device = g->device;
		/* Before anything is built for it: the colour the drawables and
		 * every colour image are made in, and the layer that presents
		 * them. */
		const FnlResult colour = choose_colour(a);
		/* Not framebuffer-only: the snapshot a move takes blits the
		 * drawable's texture into a buffer (frame.m), which a
		 * framebuffer-only drawable refuses. */
		g->layer.framebufferOnly = NO;
		g->layer.maximumDrawableCount = MT_DRAWABLES;
		[CATransaction commit];
		FNL_TRY(colour);
		/* A build that fails with the layer given this device: what the
		 * next renderer in the list then draws on is a layer Metal had
		 * (DESIGN *One build per operating system*). */
		if (FNL_FAULT("metal-after-layer"))
			return fnl_fail(FNL_ERR_SYSTEM, "FNL_FAULT: after the layer");

		choose_samples(a);
		a->linear_target = true; /* every colour image is _SRGB or float, and
									 * holds linear light either way */
		/* The palette is converted for that blend space; until then every
		 * entry is zero, and the titlebar draws as transparent black. */
		app_palette_init(a);

		FNL_TRY(mt_create_overlay(a));
		FNL_TRY(mt_window_images(a));
	}
	return FNL_OK;
}

/* The reverse, and safe on a lost device: letting go of an object on one is
 * harmless. Drained there too: a removed device's command buffers end in
 * an error, which waitUntilCompleted returns at, so the wait is bounded.
 * `save_cache` has nothing to save: Metal keeps its own. */
static void destroy_device_objects(App *a, bool save_cache)
{
	(void)save_cache;
	struct RendererState *g = MT(a);
	if (g->device)
		mt_wait_idle(a);
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
		g->slot_cb[i] = nil;
	mt_destroy_overlay(a);
	mt_destroy_targets(a);
	mt_release_window_images(a);
	g->queue = nil;
	g->device = nil;

	/* Per-frame bookkeeping that named the objects just let go. */
	a->frame   = 0;
	a->resized = false;
	/* The scene image went too, and a recovery onto the same window size
	 * rebuilds nothing else, so the loop must be told nothing is asked
	 * for. */
	a->draw_scene_w = a->draw_scene_h = SCENE_NATIVE;
}

/* Rebuild everything below the layer, as Vulkan's recover_from_loss() does
 * and with its rule: every way out leaves a loss flag raised unless the
 * device is up. DESIGN *Device and surface loss*. */
static void recover_from_loss(App *a)
{
	const bool remake = a->surface_remake;
	a->surface_remake = false;
	/* A move to another GPU was said by the loop (gpu_switch_owed()), and
	 * has no driver reset behind it to wait out. */
	const bool quiet = remake || a->gpu_switching;
	if (!quiet)
		fnl_log(FNL_LOG_ERROR, "%s lost -- rebuilding",
				a->surface_lost ? "surface" : "device");

	/* The gap's picture under the swapchain before it goes
	 * (FnlBackendVtbl::present_window_hold). */
	BACKEND(a)->present_window_hold(a);
	destroy_device_objects(a, false);
	a->surface_lost = false;
	a->device_lost  = true;
	/* The swapchain went with the device: a move to another GPU presents
	 * into a window of its own, which a driver before has not claimed
	 * (FnlBackendVtbl::present_window_renew). */
	if (a->gpu_switching)
		BACKEND(a)->present_window_renew(a);

	if (!quiet)
		fnl_sleep_seconds(0.2);

	if (FNL_FAULT("recover-objects") || create_device_objects(a) < 0)
		return;

	a->record_gen++;
	a->device_lost = false;
	fnl_log(FNL_LOG_INFO, "rebuilt on %s", a->gpu_name);
}

/* ---- the renderer seam ------------------------------------------------------
 *
 * This file's half of renderer.h. */

/* The seam's first entry, so the renderer's state is born here, zeroed. Metal
 * has nothing above the device to make. */
static FnlResult mt_create_instance(App *a)
{
	FNL_ASSERT(!a->renderer_state);
	a->renderer_state = calloc(1, sizeof *a->renderer_state);
	if (!a->renderer_state)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY, "out of memory allocating "
						"the Metal renderer's state");
	return FNL_OK;
}

/* Every object let go before the free, which knows nothing of ARC: a
 * zeroing assignment of the whole struct releases each strong member. */
static void mt_destroy_instance(App *a)
{
	if (!a->renderer_state)
		return;
	*MT(a) = (struct RendererState){ 0 };
	free(a->renderer_state);
	a->renderer_state = NULL;
}

/* The surface is the window's layer, which the backend made with the
 * view; taking it is all there is to do. */
static FnlResult mt_create_surface(App *a)
{
	MT(a)->layer = mt_bridge_layer(a);
	if (!MT(a)->layer)
		return fnl_fail(FNL_ERR_SYSTEM, "the window has no Metal layer");
	return FNL_OK;
}

static void mt_destroy_surface(App *a)
{
	MT(a)->layer = nil;
}

/* The drawables and the window's depth at the size the frame policy
 * settled, and the present mode vsync asks for. False on a loss or a
 * failure the next turn asks again for (swapchain_adopt()). The
 * render thread has no pool outside the frame's, so this one lets go of
 * what the depth's descriptor and the transaction autorelease. */
static bool mt_recreate_swapchain(App *a)
{
	if (mt_device_lost(a))
		return false;
	bool ok;
	@autoreleasepool {
		ok = mt_window_images(a) >= 0;
	}
	return ok;
}

static bool mt_present_mode_matches(const App *a, bool vsync)
{
	return (int)fnl_atomic_load_u32(&a->present_mode) == (vsync ? 1 : 0);
}

/* displaySyncEnabled, which only vsync asks for. */
static bool mt_present_waits(const App *a)
{
	return fnl_atomic_load_u32(&a->present_mode) == 1u;
}

/* No hold on macOS until one is measured there, as for the backend's
 * (FnlBackendVtbl::display_waits). */
static int mt_shown_wait(App *a, int ahead, double timeout_s)
{
	(void)a;
	(void)ahead;
	(void)timeout_s;
	return -1;
}

/* Lost or not, as renderer.h asks of wait_idle before on_gpu_lost: a
 * removed device's buffers fail rather than hang (destroy_device_objects()). */
static void mt_seam_wait_idle(App *a)
{
	if (MT(a)->device)
		mt_wait_idle(a);
}

static bool mt_is_lost(const App *a)
{
	return a->device_lost || a->surface_lost;
}

/* No layer here names a display mode. */
static void mt_remake_surface(App *a)
{
	(void)a;
}

/* Back to SDR; the other way is the next frame's to find
 * (mt_colour_moved()). */
static void mt_recolour(App *a)
{
	if (MT(a)->hdr && !app_color_is_hdr(a->want_color))
		a->surface_lost = a->surface_remake = true;
}

static bool mt_occluded(App *a)
{
	return mt_bridge_occluded(a);
}

static int mt_max_samples(const App *a)
{
	return (int)fnl_atomic_load_u32(&a->msaa_samples);
}

/* What the device has allocated, which Metal keeps for this process's
 * device alone: the panel's GPU memory. */
static bool mt_gpu_memory(App *a, double *mib)
{
	if (!MT(a)->device)
		return false;
	*mib = (double)MT(a)->device.currentAllocatedSize / (1024.0 * 1024.0);
	return true;
}

static const char *mt_device_name(const App *app)
{
	/* A per-thread snapshot under App::lock, as the other renderers' are. */
	static FNL_THREAD_LOCAL char snap[GPU_NAME_MAX];
	App *a = (App *)app;
	fnl_mutex_lock(&a->lock);
	memcpy(snap, a->gpu_name, sizeof snap);
	fnl_mutex_unlock(&a->lock);
	snap[sizeof snap - 1] = '\0';
	return snap[0] ? snap : "(no device)";
}

static const char *mt_present_mode_name(const App *a)
{
	return fnl_atomic_load_u32(&a->present_mode) == 1u
			   ? "display sync (vsync)"
			   : "display sync off";
}

/* The seam's retiring: nothing waits on frames to be let go here -- an
 * image is released at once, its command buffers keeping it while they
 * run -- so a change is one frame, not the settle's three. */
static bool mt_retiring(const App *a)
{
	(void)a;
	return false;
}

const FnlRendererVtbl fnl_renderer_metal = {
	.name                  = "Metal",
	.api                   = FNL_RENDERER_METAL,
	.key                   = "metal",
	.draws_overlay         = true,
	.offscreen_scene       = true,
	.temporal_upscale      = true,
	.create_instance       = mt_create_instance,
	.destroy_instance      = mt_destroy_instance,
	.create_surface        = mt_create_surface,
	.destroy_surface       = mt_destroy_surface,
	.list_gpus             = mt_list_gpus,
	/* Any thread may use the device. */
	.thread_enter          = renderer_noop,
	.thread_leave          = renderer_noop,
	.create_device_objects = create_device_objects,
	.destroy_device_objects = destroy_device_objects,
	.recreate_swapchain    = mt_recreate_swapchain,
	.present_mode_matches  = mt_present_mode_matches,
	.present_waits         = mt_present_waits,
	.shown_wait            = mt_shown_wait,
	/* Nothing is retired: the command buffers keep what they name. */
	.retire_tick           = renderer_noop,
	.retiring              = mt_retiring,
	.scale_changed         = mt_text_set_scale,
	.set_scene_size        = mt_scene_set_size,
	.draw_frame            = mt_draw_frame,
	.wait_idle             = mt_seam_wait_idle,
	.lost                  = mt_is_lost,
	.recover               = recover_from_loss,
	.remake_surface        = mt_remake_surface,
	.recolour              = mt_recolour,
	.occluded              = mt_occluded,
	.max_samples           = mt_max_samples,
	.active_samples        = mt_active_samples,
	.gpu_time_poll         = mt_gpu_time_poll,
	.device_name           = mt_device_name,
	.gpu_memory            = mt_gpu_memory,
	.present_mode_name     = mt_present_mode_name,
	.overlay_flush_rects   = mt_overlay_flush_rects,
	.overlay_flush_shapes  = mt_overlay_flush_shapes,
	.image_supported       = mt_image_supported,
	.overlay_image         = mt_overlay_image,
	.image_free            = mt_image_free,
	.overlay_scissor       = mt_overlay_scissor,
	.text_end              = mt_text_end,
	.glyphs_upload         = mt_glyphs_upload,
	.overlay_cover         = mt_overlay_cover,
	.cover_release         = mt_cover_release,
	.still_prepare         = mt_still_prepare,
	.still_poll            = mt_still_poll,
	.still_free            = mt_still_free,
	.pixels_created        = mt_pixels_created,
	.pixels_lost           = mt_pixels_lost,
	.pixels_record         = mt_pixels_record,
};

/* ---- the public Metal interop -----------------------------------------------
 *
 * include/fenestal/fnl_metal.h.
 *
 * Each refuses an App that another renderer draws: a build may have several,
 * and every one's interop is exported. Both are the render thread's, since
 * both read App::renderer_state, which a move may free under any other
 * thread; the device's is a preparation job's too, which every move waits
 * for (app_device_ours()). */

bool fnl_metal_gpu(App *a, FnlMetalGpu *out)
{
	if (!a || !out || !app_device_ours(a) ||
		renderer_any(a) != &fnl_renderer_metal ||
		!a->renderer_state || !MT(a)->device)
		return false;
	out->device = MT(a)->device;
	out->queue  = MT(a)->queue;
	return true;
}

bool fnl_metal_scene_layout(App *a, FnlSceneTarget t,
							FnlMetalSceneLayout *out)
{
	if (!a || !out || !app_renderer_state_ours(a) ||
		renderer_any(a) != &fnl_renderer_metal || !a->renderer_state ||
		t < 0 || t >= FNL_TARGET_COUNT || t == FNL_TARGET_TRANSFER)
		return false;
	int samples = 1;
	if (t == FNL_TARGET_OFFSCREEN_MS) {
		samples = mt_max_samples(a);
		if (samples <= 1)
			return false;
	}
	*out = (FnlMetalSceneLayout){
		.samples      = samples,
		.color_format = (uint32_t)MT(a)->color_format,
		.depth_format = (uint32_t)MT_DEPTH_FORMAT,
	};
	return true;
}

bool fnl_metal_scene(App *a, FnlMetalScene *out)
{
	/* on_record's thread alone, tested first as fnl_vulkan_scene_cmd() is. */
	if (!a || !out || !app_renderer_state_ours(a) ||
		a->renderer != &fnl_renderer_metal ||
		!a->renderer_state || !MT(a)->scene_enc_now)
		return false;
	struct RendererState *g = MT(a);
	out->encoder        = g->scene_enc_now;
	out->command_buffer = g->scene_cb_now;
	out->x = g->scene_x_now;
	out->y = g->scene_y_now;
	out->w = g->scene_w_now;
	out->h = g->scene_h_now;
	return true;
}
