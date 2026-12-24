/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * What the frame is drawn into: the layer's drawables and the window's
 * depth at App::extent, and the scene's targets at the scene's own size.
 *
 * Nothing replaced here waits for the queue: a command buffer keeps every
 * texture it names alive until it has run, so the old image is let go and
 * the frame still drawing from it is undisturbed -- the drain Direct3D 12's
 * target.c makes, and Vulkan's scene_set_size(), is Metal's to do.
 */

#include "core/app.h"

#include "renderer/metal/metal_internal.h"

/* A 2D image in the GPU's own memory: a colour the scene renders into and
 * the window samples, or a depth nothing samples. `samples` above 1 makes it
 * multisampled. Nil on a refusal. */
static id<MTLTexture> make_image(App *a, MTLPixelFormat fmt, int w, int h,
								 int samples, bool sampled)
{
	/* Past the limit Metal asserts rather than returning nil, and a
	 * supersampled scene can be. */
	if (w > MT_MAX_EXTENT || h > MT_MAX_EXTENT)
		return nil;
	MTLTextureDescriptor *d = [MTLTextureDescriptor
		texture2DDescriptorWithPixelFormat:fmt
									 width:(NSUInteger)w
									height:(NSUInteger)h
								 mipmapped:NO];
	if (samples > 1) {
		d.textureType = MTLTextureType2DMultisample;
		d.sampleCount = (NSUInteger)samples;
	}
	d.storageMode = MTLStorageModePrivate;
	d.usage = MTLTextureUsageRenderTarget |
			  (sampled ? MTLTextureUsageShaderRead : 0);
	return [MT(a)->device newTextureWithDescriptor:d];
}

/* ---- the window's images ------------------------------------------------- */

void mt_release_window_images(App *a)
{
	MT(a)->window_depth = nil;
}

/* The layer's drawables at the size the frame policy settled, and the
 * window's depth beside them; and the present mode vsync asks for, taken
 * here because this is the rebuild the loop asks for when it changes, as
 * Vulkan's swapchain is.
 *
 * The drawable size is the layer's to keep, set on the render thread inside
 * a transaction of its own with the implicit animation off: the main
 * thread's transaction would otherwise carry it at its own commit, and
 * animate it. A drawable already handed out keeps its own size. */
FnlResult mt_window_images(App *a)
{
	struct RendererState *g = MT(a);
	fnl_atomic_store_u32(&a->max_extent_w, MT_MAX_EXTENT);
	fnl_atomic_store_u32(&a->max_extent_h, MT_MAX_EXTENT);
	const Extent e = app_buffer_extent(a, (Extent){ 1, 1 },
									   (Extent){ MT_MAX_EXTENT,
												 MT_MAX_EXTENT });
	const bool vsync = fnl_atomic_load_bool(&a->vsync);
	const bool resized = e.w != a->extent.w || e.h != a->extent.h ||
						 !g->window_depth;
	/* The depth first: the layer's drawable size is the only state changed
	 * before it, and a failure there must leave the layer and `a->extent`
	 * agreeing rather than the size moved and the depth not. */
	if (resized) {
		g->window_depth = make_image(a, MT_DEPTH_FORMAT, e.w, e.h, 1, false);
		if (!g->window_depth) {
			/* An allocation that failed is not a device gone: raising the
			 * loss would rebuild the device and ask for the same depth for
			 * ever. The build fails, the loop paces its retry, and a
			 * transient shortage recovers. */
			return fnl_fail(FNL_ERR_OUT_OF_MEMORY, "could not make the "
							"window's %dx%d depth", e.w, e.h);
		}
		a->extent = e;
	}
	if (resized || vsync != g->display_sync) {
		[CATransaction begin];
		[CATransaction setDisableActions:YES];
		if (resized)
			g->layer.drawableSize = CGSizeMake(e.w, e.h);
		g->layer.displaySyncEnabled = vsync;
		[CATransaction commit];
	}
	g->display_sync = vsync;
	fnl_atomic_store_u32(&a->present_mode, vsync ? 1u : 0u);
	return FNL_OK;
}

/* ---- the scene's targets ------------------------------------------------- */

static void destroy_scene_target(App *a)
{
	struct RendererState *g = MT(a);
	g->scene = (MtTarget){ nil, nil };
	g->scene_ms = (MtTarget){ nil, nil };
	g->ss = (MtTarget){ nil, nil };
	g->mlaa = nil;
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		g->taau_hist[i] = nil;
		g->taau_depth[i] = nil;
		g->taau_hist_ok[i] = false;
	}
	g->scene_ms_refused = false;
	g->mlaa_refused = false;
	g->taau_refused = false;
	a->scene_extent = (Extent){ 0, 0 };
	a->scene_base = (Extent){ 0, 0 };
}

/* As Vulkan's scene_ensure_aa(): only what a mode asks for, once it does,
 * and a refusal remembered. The multisampled pair is drawn into and
 * resolved from, never sampled; MLAA's output is sampled by the window. */
bool mt_scene_ensure_aa(App *a, bool want_ms, bool want_mlaa, bool want_taau)
{
	struct RendererState *g = MT(a);
	if (!g->scene.color)
		return false;
	const int rw = a->scene_extent.w, rh = a->scene_extent.h;
	const int w = a->scene_base.w, h = a->scene_base.h;
	bool built = false;
	if (want_ms && g->samples > 1 && !g->scene_ms.color &&
		!g->scene_ms_refused) {
		/* At the render grid: under supersampling it resolves into `ss`,
		 * which the SSAA pass then filters down into the base image. */
		if (!FNL_FAULT("scene-ms")) {
			g->scene_ms.color = make_image(a, MT(a)->color_format, rw, rh,
										   g->samples, false);
			g->scene_ms.depth = make_image(a, MT_DEPTH_FORMAT, rw, rh,
										   g->samples, false);
		}
		if (g->scene_ms.color && g->scene_ms.depth) {
			built = true;
		} else {
			g->scene_ms = (MtTarget){ nil, nil };
			g->scene_ms_refused = true;
			fnl_log(FNL_LOG_WARN,
					"no room for a %dx%d %dx multisampled scene target; "
					"FSAA is off at this size", rw, rh, g->samples);
		}
	}
	if (want_mlaa && !g->mlaa && !g->mlaa_refused) {
		if (!FNL_FAULT("scene-mlaa"))
			g->mlaa = make_image(a, MT(a)->color_format, w, h, 1, true);
		if (g->mlaa) {
			built = true;
		} else {
			g->mlaa_refused = true;
			fnl_log(FNL_LOG_WARN,
					"no room for a %dx%d filtered scene image; "
					"MLAA is off at this size", w, h);
		}
	}
	if (want_taau && !g->taau_hist[0] && !g->taau_refused) {
		bool all = false;
		if (!FNL_FAULT("scene-taau")) {
			all = true;
			for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
				g->taau_hist[i] = make_image(a, MT(a)->color_format, w, h, 1,
											 true);
				g->taau_depth[i] = make_image(a, MT_TAAU_DEPTH_FORMAT, w, h,
											  1, true);
				all = all && g->taau_hist[i] != nil &&
					  g->taau_depth[i] != nil;
			}
		}
		if (all) {
			built = true;
		} else {
			for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
				g->taau_hist[i]  = nil;
				g->taau_depth[i] = nil;
			}
			g->taau_refused = true;
			fnl_log(FNL_LOG_WARN,
					"no room for the resolved scene images; TAAU is off at "
					"this size");
		}
	}
	/* The mode asked of this size that has no images, for fnl_antialias()
	 * and FNL_EVENT_ANTIALIAS to read: drawn as no antialiasing. */
	app_aa_refused(a, want_ms && g->scene_ms_refused ? FNL_AA_MSAA
				   : want_mlaa && g->mlaa_refused ? FNL_AA_MLAA
				   : want_taau && g->taau_refused ? FNL_AA_TAAU
												: FNL_AA_NONE);
	return built;
}

/* As Vulkan's scene_set_size(): a refusal leaves no target and says so,
 * and the loop draws the scene at the window's own resolution. `base` is
 * the scene image everything downstream reads, `render` the supersampled
 * grid it is rendered into. */
void mt_scene_set_size(App *a, int base_w, int base_h, int render_w,
					   int render_h)
{
	struct RendererState *g = MT(a);
	if (!g->device)
		return;
	if (base_w < 0)
		base_w = 0;
	if (base_h < 0)
		base_h = 0;
	if (base_w == 0 || base_h == 0) {
		base_w = base_h = 0;
		render_w = render_h = 0;
	}
	if (base_w == a->scene_base.w && base_h == a->scene_base.h &&
		render_w == a->scene_extent.w && render_h == a->scene_extent.h)
		return;
	destroy_scene_target(a);
	if (base_w <= 0 || base_h <= 0)
		return;
	const bool ss = render_w != base_w || render_h != base_h;
	/* The descriptors are autoreleased, and the render thread has no
	 * pool of its own between frames. */
	if (!FNL_FAULT("scene-target")) {
		@autoreleasepool {
			g->scene.color = make_image(a, MT(a)->color_format, base_w,
										base_h, 1, true);
			/* Sampled: FNL_AA_TAAU compares against this image, and only
			 * MTLTextureUsageShaderRead lets it. Under supersampling the
			 * base image has no depth -- the render grid's depth is tested
			 * and dropped -- and the mode compares no depth there. */
			if (!ss)
				g->scene.depth = make_image(a, MT_DEPTH_FORMAT, base_w,
											base_h, 1, true);
			if (ss) {
				g->ss.color = make_image(a, MT(a)->color_format, render_w,
										 render_h, 1, true);
				g->ss.depth = make_image(a, MT_DEPTH_FORMAT, render_w,
										 render_h, 1, false);
			}
		}
	}
	if (!g->scene.color || (!ss && !g->scene.depth) ||
		(ss && (!g->ss.color || !g->ss.depth))) {
		destroy_scene_target(a);
		fnl_log(FNL_LOG_WARN,
				ss ? "no room for a %dx%d supersampled scene target; "
					 "supersampling is off at this size"
				   : "no room for a %dx%d scene target; drawing the scene at "
					 "the window's own resolution", render_w, render_h);
		return;
	}
	a->scene_base = (Extent){ base_w, base_h };
	a->scene_extent = (Extent){ render_w, render_h };
}

void mt_destroy_targets(App *a)
{
	destroy_scene_target(a);
}
