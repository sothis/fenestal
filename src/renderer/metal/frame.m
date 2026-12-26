/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The Metal half of the frame: the scene, the window's image, the overlay
 * over it, and the present.
 *
 * Recorded afresh every frame, as Direct3D 12 is (fenestal.h
 * *on_record*, DESIGN *Recording*): a command buffer is used once, so there
 * is no record_gen test here. Whether a turn draws at all is the frame
 * policy's, as with every renderer.
 *
 * Every image has row 0 at the top and a viewport's y counts down, so the
 * viewports and scissors are the Vulkan renderer's numbers as they stand.
 *
 * A frame is one autorelease pool: a drawable and every object a command
 * buffer hands back are autoreleased, and the render thread has no run loop
 * to drain them.
 */

#include "core/app.h"

#include "renderer/metal/metal_internal.h"

static const MTLClearColor BLACK = { 0.0, 0.0, 0.0, 1.0 };

/* The one span Metal's GPU time is reported as, here and not in each of the
 * two functions that report a sample: parts_gpu() keeps its sums by the
 * array's identity, and a copy per call site would start them over. */
static const char *const GPU_SPAN_NAMES[] = { "span" };

/* ---- what this frame's scene is drawn into --------------------------------
 * Asked of the objects, as on Vulkan: mt_scene_set_size() and
 * mt_scene_ensure_aa() give up rather than fail. */

static bool scene_offscreen(const App *a, const FnlDrawState *ds)
{
	return ds->scene_w > 0 && MT(a)->scene.color &&
		   a->scene_extent.w == ds->scene_w &&
		   a->scene_extent.h == ds->scene_h;
}

static bool scene_msaa(const App *a, const FnlDrawState *ds)
{
	return ds->aa == FNL_AA_MSAA && MT(a)->scene_ms.color;
}

/* MLAA straight into the window's image when the scene is already the size
 * it lands at; through an image of its own when it is then scaled. */
static bool scene_mlaa_direct(const App *a, const FnlDrawState *ds)
{
	return ds->aa == FNL_AA_MLAA && scene_offscreen(a, ds) &&
		   scene_at_area(a, ds);
}

static bool scene_mlaa(const App *a, const FnlDrawState *ds)
{
	return ds->aa == FNL_AA_MLAA && MT(a)->mlaa && !scene_mlaa_direct(a, ds);
}

/* TAAU in force: the mode asked for, the offscreen path under it, and the
 * resolve built -- the device may have refused the images it needs. */
static bool scene_taau(const App *a, const FnlDrawState *ds)
{
	return ds->aa == FNL_AA_TAAU && scene_offscreen(a, ds) &&
		   MT(a)->taau_hist[0] != nil;
}

/* The supersample resolve straight into the window's image, as MLAA's filter
 * is and for its reason, where it is the last over the scene: TAAU's resolve
 * reads the image it would otherwise write. */
static bool scene_ss_direct(const App *a, const FnlDrawState *ds)
{
	return scene_supersampled(a) && scene_offscreen(a, ds) &&
		   ds->aa != FNL_AA_MLAA && !scene_taau(a, ds) &&
		   scene_at_area(a, ds);
}

int mt_active_samples(const App *a, const FnlDrawState *ds)
{
	return scene_msaa(a, ds) ? (int)fnl_atomic_load_u32(&a->msaa_samples)
							 : 1;
}

/* ---- passes -------------------------------------------------------------- */

static void set_rect(id<MTLRenderCommandEncoder> enc, int x, int y, int w,
					 int h)
{
	[enc setViewport:(MTLViewport){ x, y, w, h, 0.0, 1.0 }];
	[enc setScissorRect:(MTLScissorRect){ (NSUInteger)x, (NSUInteger)y,
										  (NSUInteger)w, (NSUInteger)h }];
}

/* A pass over `color`, cleared to opaque black and its depth to far -- what
 * a Vulkan pass's load-op clear leaves -- with the viewport and scissor on
 * the whole of it. `resolve`, where there is one, takes the samples as the
 * pass ends, averaged in linear light since both formats are _sRGB, as
 * Vulkan's resolve attachment does. A depth that only matches the
 * pipelines' format is cleared and dropped. */
static id<MTLRenderCommandEncoder> begin_pass(App *a, id<MTLCommandBuffer> cb,
											  id<MTLTexture> color,
											  id<MTLTexture> resolve,
											  id<MTLTexture> depth,
											  bool keep_depth, bool clear_depth,
											  bool clear_color)
{
	MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor
									   renderPassDescriptor];
	rp.colorAttachments[0].texture = color;
	/* Not cleared where a covering triangle writes every pixel (MLAA's and
	 * TAAU's images): a clear is bandwidth for nothing. */
	rp.colorAttachments[0].loadAction = clear_color ? MTLLoadActionClear
													: MTLLoadActionDontCare;
	rp.colorAttachments[0].clearColor = BLACK;
	if (resolve) {
		rp.colorAttachments[0].resolveTexture = resolve;
		rp.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
	} else {
		rp.colorAttachments[0].storeAction = MTLStoreActionStore;
	}
	/* A pass with `depth` nil binds none, which is what the resolve needs:
	 * it samples the scene's depth and may not also attach it. The load and
	 * store actions go with it, or the descriptor is inconsistent. */
	if (depth) {
		rp.depthAttachment.texture     = depth;
		/* Not cleared where nothing reads it: the window's depth under an
		 * offscreen scene is attached for the pipelines' format and tested
		 * Always (ds_off), so a clear is bandwidth on an immediate-mode GPU
		 * for nothing. */
		rp.depthAttachment.loadAction  = clear_depth ? MTLLoadActionClear
													 : MTLLoadActionDontCare;
		rp.depthAttachment.clearDepth  = 1.0;
		rp.depthAttachment.storeAction = keep_depth ? MTLStoreActionStore
													: MTLStoreActionDontCare;
	}
	id<MTLRenderCommandEncoder> enc =
		[cb renderCommandEncoderWithDescriptor:rp];
	if (enc) {
		mt_own_state(a, enc);
		set_rect(enc, 0, 0, (int)color.width, (int)color.height);
	}
	return enc;
}

/* TAAU's resolve: its colour and, beside it, the depth the next frame
 * compares against, both written in full by the covering triangle -- no
 * clear -- and no depth attachment, since the resolve samples the scene's. */
static id<MTLRenderCommandEncoder> begin_resolve(App *a,
												 id<MTLCommandBuffer> cb,
												 id<MTLTexture> color,
												 id<MTLTexture> depth_out)
{
	MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor
									   renderPassDescriptor];
	rp.colorAttachments[0].texture     = color;
	rp.colorAttachments[0].loadAction  = MTLLoadActionDontCare;
	rp.colorAttachments[0].storeAction = MTLStoreActionStore;
	rp.colorAttachments[1].texture     = depth_out;
	rp.colorAttachments[1].loadAction  = MTLLoadActionDontCare;
	rp.colorAttachments[1].storeAction = MTLStoreActionStore;
	id<MTLRenderCommandEncoder> enc =
		[cb renderCommandEncoderWithDescriptor:rp];
	if (enc) {
		mt_own_state(a, enc);
		set_rect(enc, 0, 0, (int)color.width, (int)color.height);
	}
	return enc;
}

/* The seam: the encoder, its target bound and cleared, the viewport on the
 * rectangle, and what is drawn the caller's -- stashed for
 * fnl_metal_scene(), as Vulkan stashes its command buffer. */
static void record_scene(App *a, const FnlDrawState *ds,
						 id<MTLCommandBuffer> cb,
						 id<MTLRenderCommandEncoder> enc, FnlSceneTarget t,
						 int x, int y, int w, int h)
{
	if (!app_has_scene(a))
		return;
	int ax, ay, aw, ah;
	content_px(a, ds, &ax, &ay, &aw, &ah);
	FnlFrame f = {
		.index      = a->presents,
		.time       = app_frame_time(a),
		.area_w_px  = aw,
		.area_h_px  = ah,
		.scene_w_px = w,
		.scene_h_px = h,
		.target     = t,
		.samples    = t == FNL_TARGET_OFFSCREEN_MS
						  ? (int)fnl_atomic_load_u32(&a->msaa_samples) : 1,
		.scene_time = ds->scene_time,
		/* The same offset the TAAU pass is handed: only the caller can put
		 * it in its projection, and a frame without it gathers one sample. */
		.jitter_x = ds->jitter_x,
		.jitter_y = ds->jitter_y,
		/* The colour this frame's target holds; see FnlOutputColor. */
		.color = a->draw_color,
		.slot       = a->record_slot,
		.slot_count = a->record_slots,
		.encode_srgb = !a->linear_target,
	};
	struct RendererState *g = MT(a);
	g->scene_enc_now = enc;
	g->scene_cb_now  = cb;
	g->scene_x_now = x;
	g->scene_y_now = y;
	g->scene_w_now = w;
	g->scene_h_now = h;
	app_scene_record(a, &f);
	g->scene_enc_now = nil;
	g->scene_cb_now  = nil;
}

/* The render grid's image, area-filtered down in linear light over the
 * rectangle set: the base image's, or in the window's the area's, which is
 * then its size. A state for each, since only the window's pass has a
 * depth. */
static void ss_resolve(App *a, id<MTLRenderCommandEncoder> enc,
					   id<MTLRenderPipelineState> pso)
{
	const SsaaPush pc = { .dst = { (float)a->scene_base.w,
								   (float)a->scene_base.h, 0.0f, 0.0f } };
	mt_fetch_push(a, enc, pso, MT(a)->ss.color, &pc);
}

/* The offscreen scene: rendered at its own resolution, resolved where it was
 * multisampled, and filtered into MLAA's image where it is then scaled. The
 * filter's pass takes the scene's depth only so that the one MLAA pipeline
 * matches it as it matches the window's. False is a pass Metal would not
 * open. */
static bool scene_pass(App *a, const FnlDrawState *ds,
					   id<MTLCommandBuffer> cb)
{
	struct RendererState *g = MT(a);
	const bool ss = scene_supersampled(a);
	const bool ms = scene_msaa(a, ds);
	const int rw = a->scene_extent.w, rh = a->scene_extent.h;
	/* The depth is stored when the resolve will sample it -- FNL_AA_TAAU
	 * compares against it (mt_fetch2 takes it at unit 2), and a DontCare
	 * store leaves it undefined for that read. The mode is exclusive of
	 * multisampling, so this is the single-sample branch's depth. Under
	 * supersampling the render grid's depth is never read. */
	const bool keep = scene_taau(a, ds) && !ss;
	id<MTLRenderCommandEncoder> enc =
		ms ? begin_pass(a, cb, g->scene_ms.color,
						ss ? g->ss.color : g->scene.color, g->scene_ms.depth,
						false, true, true)
		   : begin_pass(a, cb, ss ? g->ss.color : g->scene.color, nil,
						ss ? g->ss.depth : g->scene.depth, keep, true, true);
	if (!enc)
		return false;
	record_scene(a, ds, cb, enc,
				 ms ? FNL_TARGET_OFFSCREEN_MS : FNL_TARGET_OFFSCREEN, 0, 0,
				 rw, rh);
	[enc endEncoding];

	if (ss && !scene_ss_direct(a, ds)) {
		/* The render grid's image, area-filtered down into the base image
		 * in linear light; the pass writes every pixel, so no clear. */
		enc = begin_pass(a, cb, g->scene.color, nil, nil, false, false,
						 false);
		if (!enc)
			return false;
		ss_resolve(a, enc, g->pso_ssaa);
		[enc endEncoding];
	}

	if (scene_mlaa(a, ds)) {
		enc = begin_pass(a, cb, g->mlaa, nil,
						 ss ? g->ss.depth : g->scene.depth, false, false,
						 false);
		if (!enc)
			return false;
		mt_fetch(a, enc, g->pso_mlaa, g->scene.color);
		[enc endEncoding];
	}

	/* The resolve, into this slot's image, mixing in the other slot's: the
	 * frame before's result. The history is mixed in only where this frame
	 * follows the one that wrote it: App::presents moved by one and that
	 * image has been written, or nothing has moved since
	 * (app_taau_follows()), so a dropped present and a rebuilt device read
	 * as no history. */
	if (scene_taau(a, ds)) {
		/* No depth attachment: the resolve samples the scene's depth at unit
		 * 2, and a pass may not both attach and sample one texture. */
		enc = begin_resolve(a, cb, g->taau_hist[a->frame],
							g->taau_depth[a->frame]);
		if (!enc)
			return false;
		const bool prev = app_taau_follows(a, g->taau_present,
									   g->taau_hist_ok[a->frame ^ 1u]);
		const TaauPush pc =
			app_taau_push(a, ds, prev, g->scene.depth != nil);
		/* Under supersampling the base image has no depth of its own; the
		 * colour stands in at the depth's unit and the comparison is off. */
		id<MTLTexture> depth = g->scene.depth ? g->scene.depth
											  : g->scene.color;
		mt_fetch2(a, enc, g->pso_taau, g->scene.color,
				  g->taau_hist[a->frame ^ 1u], depth,
				  g->taau_depth[a->frame ^ 1u], &pc);
		[enc endEncoding];

		/* The other slot's image is the older frame's: a turn that fails before
		 * its resolve must not leave it to be read as the one before. */
		g->taau_hist_ok[a->frame]      = true;
		g->taau_hist_ok[a->frame ^ 1u] = false;
		g->taau_present                = app_frame_seq(a);
	}
	return true;
}

/* The scene onto the window's image, under the overlay: drawn straight in at
 * the area's own resolution, or the image it was rendered into fetched
 * across the letterboxed rectangle that keeps its aspect. */
static void draw_scene(App *a, const FnlDrawState *ds,
					   id<MTLCommandBuffer> cb,
					   id<MTLRenderCommandEncoder> enc)
{
	struct RendererState *g = MT(a);
	int ax, ay, aw, ah;
	content_px(a, ds, &ax, &ay, &aw, &ah);
	if (aw < 1 || ah < 1)
		return;

	int dx = 0, dy = 0, dw = aw, dh = ah;
	const bool offscreen = scene_offscreen(a, ds);
	if (offscreen)
		scene_dst_rect(a->scene_base.w, a->scene_base.h, aw, ah, &dx, &dy,
					   &dw, &dh);
	set_rect(enc, ax + dx, ay + dy, dw, dh);

	if (!offscreen) {
		record_scene(a, ds, cb, enc, FNL_TARGET_DIRECT, ax + dx, ay + dy, dw,
					 dh);
		return;
	}
	if (scene_ss_direct(a, ds))
		ss_resolve(a, enc, g->pso_ssaa_win);
	else if (scene_mlaa_direct(a, ds))
		mt_fetch(a, enc, g->pso_mlaa, g->scene.color);
	else
		mt_fetch(a, enc, g->pso_blit,
				 scene_mlaa(a, ds) ? g->mlaa
								   : scene_taau(a, ds) ? g->taau_hist[a->frame]
														 : g->scene.color);
}

/* Everything drawn this frame into `target`, the drawable's texture. False
 * is a frame to bail out of: a pass would not open, or the overlay could
 * not be drawn. */
static bool draw(App *a, const FnlDrawState *ds, uint32_t slot,
				 id<MTLCommandBuffer> cb, id<MTLTexture> target)
{
	struct RendererState *g = MT(a);
	/* The frame slot, whose buffer wait_slot() has seen complete: every
	 * frame is encoded anew. */
	a->record_slot  = slot;
	a->record_slots = MAX_FRAMES_IN_FLIGHT;
	if (scene_offscreen(a, ds) && !scene_pass(a, ds, cb))
		return false;

	id<MTLRenderCommandEncoder> enc =
		begin_pass(a, cb, target, nil, g->window_depth, false,
					   !scene_offscreen(a, ds), true);
	if (!enc)
		return false;
	draw_scene(a, ds, cb, enc);

	/* The overlay over the whole image, in a state of the library's own:
	 * on_record may have left anything set. */
	mt_own_state(a, enc);
	set_rect(enc, 0, 0, a->extent.w, a->extent.h);
	g->enc = enc;
	const FnlResult orc = draw_overlay(a, ds, slot);
	g->enc = nil;
	[enc endEncoding];
	return orc >= 0;
}

/* ---- when a frame reached the screen ---------------------------------------
 *
 * A drawable says when it was shown in a handler on a thread of Metal's,
 * which can run after the window and its App are gone: so the handler
 * reaches no App. It writes into this box, which the blocks keep alive, and
 * the render thread takes what is there once a frame and hands it to
 * app_frame_shown(). The box's lock is its own and never held with
 * App::lock. */

#define SHOWN_BOX_N 32

@interface FnlShownBox : NSObject
- (void)put:(uint64_t)index at:(double)mono;
- (int)take:(uint64_t *)index at:(double *)mono max:(int)max;
@end

@implementation FnlShownBox {
	NSLock  *lock_;
	uint64_t index_[SHOWN_BOX_N];
	double   mono_[SHOWN_BOX_N];
	int      n_;
}

- (instancetype)init
{
	if ((self = [super init]))
		lock_ = [[NSLock alloc] init];
	return self;
}

/* Full is a frame dropped: the render thread takes every frame. */
- (void)put:(uint64_t)index at:(double)mono
{
	[lock_ lock];
	if (n_ < SHOWN_BOX_N) {
		index_[n_] = index;
		mono_[n_] = mono;
		n_++;
	}
	[lock_ unlock];
}

- (int)take:(uint64_t *)index at:(double *)mono max:(int)max
{
	[lock_ lock];
	const int n = n_ < max ? n_ : max;
	for (int i = 0; i < n; i++) {
		index[i] = index_[i];
		mono[i] = mono_[i];
	}
	for (int i = n; i < n_; i++) {
		index_[i - n] = index_[i];
		mono_[i - n] = mono_[i];
	}
	n_ -= n;
	[lock_ unlock];
	return n;
}
@end

/* The drawable about to be presented as frame `index`: its presented time
 * put in the box. That time is CACurrentMediaTime()'s clock, which stops
 * while the machine sleeps and CLOCK_MONOTONIC does not, so it is moved
 * onto now_seconds()'s by the two read together in the handler. 0 is a
 * drawable that was never shown. */
static void shown_watch(App *a, id<MTLDrawable> drawable, uint64_t index)
{
	struct RendererState *g = MT(a);
	if (!g->shown_box)
		g->shown_box = [[FnlShownBox alloc] init];
	FnlShownBox *box = g->shown_box;
	if (@available(macOS 10.15.4, *)) {
		[drawable addPresentedHandler:^(id<MTLDrawable> d) {
			const CFTimeInterval t = d.presentedTime;
			if (t > 0.0)
				[box put:index at:t + (now_seconds() - CACurrentMediaTime())];
		}];
	}
}

/* What the handlers have put in the box since the last frame. */
static void shown_take(App *a)
{
	FnlShownBox *box = MT(a)->shown_box;
	if (!box)
		return;
	uint64_t index[SHOWN_BOX_N];
	double mono[SHOWN_BOX_N];
	const int n = [box take:index at:mono max:SHOWN_BOX_N];
	for (int i = 0; i < n; i++)
		app_frame_shown(a, index[i], mono[i], true);
}

/* ---- the frame ----------------------------------------------------------- */

/* Wait until the GPU has finished the frame that last used this slot, whose
 * arenas are about to be written again. False on a loss. */
static bool wait_slot(App *a, uint32_t slot)
{
	struct RendererState *g = MT(a);
	id<MTLCommandBuffer> cb = g->slot_cb[slot];
	if (!cb)
		return true;
	if (cb.status >= MTLCommandBufferStatusCompleted) {
		if (a->timing)
			a->fc_idle++;
	} else {
		[cb waitUntilCompleted];
	}
	g->slot_cb[slot] = nil;
	/* The GPU's time on that frame, which the buffer keeps once it is done
	 * (fnl_frame_gpu_ms()): read here, on this thread, and not by a
	 * completion handler, which could run after the App is gone. */
	if (cb.status == MTLCommandBufferStatusCompleted &&
		!g->slot_untimed[slot] && cb.GPUEndTime > cb.GPUStartTime) {
		const double s = cb.GPUEndTime - cb.GPUStartTime;
		app_gpu_time(a, s, g->slot_index[slot]);
		parts_gpu(a, GPU_SPAN_NAMES, &s, 1);
	}
	return !mt_cb_lost(a, cb);
}

/* Every slot whose buffer has finished: its time read, and the slot let go
 * as wait_slot() would. One that failed too, and at rest above all: no frame
 * follows there to find it in wait_slot(), and what it left on the screen, or
 * a GPU that went with it, would stand until the window next changed. */
void mt_gpu_time_poll(App *a)
{
	struct RendererState *g = MT(a);
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		id<MTLCommandBuffer> cb = g->slot_cb[i];
		if (!cb || cb.status < MTLCommandBufferStatusCompleted)
			continue;
		g->slot_cb[i] = nil;
		(void)mt_cb_lost(a, cb);
		if (cb.status == MTLCommandBufferStatusCompleted &&
			!g->slot_untimed[i] && cb.GPUEndTime > cb.GPUStartTime) {
			const double s = cb.GPUEndTime - cb.GPUStartTime;
			app_gpu_time(a, s, g->slot_index[i]);
			parts_gpu(a, GPU_SPAN_NAMES, &s, 1);
		}
	}
}

/* The drawable's texture blitted into a shared buffer at the end of the
 * command buffer, for the snapshot a move takes (App::snap_owed): BGRA,
 * the drawable's order, row 0 the top, `*w` by `*h`. The buffer is made
 * for the largest extent yet; one a command buffer still copies into is
 * kept alive by it, so the old is simply let go. Nil where no buffer or
 * encoder is to be had. Needs a layer that is not framebuffer-only
 * (device.m). */
static id<MTLBuffer> snapshot_encode(App *a, id<MTLCommandBuffer> cb,
									 id<MTLTexture> tex, NSUInteger *w_out,
									 NSUInteger *h_out)
{
	struct RendererState *g = MT(a);
	/* No larger than the texture: drawableSize and the extent are set
	 * together (mt_window_images()), and a copy past the texture's edge
	 * would be a read out of bounds where they ever were not. */
	const NSUInteger w = MIN((NSUInteger)a->extent.w, tex.width);
	const NSUInteger h = MIN((NSUInteger)a->extent.h, tex.height);
	if (w == 0 || h == 0)
		return nil;
	*w_out = w;
	*h_out = h;
	const NSUInteger pitch = w * 4, need = pitch * h;
	if (!g->snap_buf || g->snap_buf.length < need)
		g->snap_buf =
			[g->device newBufferWithLength:need
								   options:MTLResourceStorageModeShared];
	if (!g->snap_buf)
		return nil;
	id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
	if (!blit)
		return nil;
	[blit copyFromTexture:tex
			  sourceSlice:0
			  sourceLevel:0
			 sourceOrigin:MTLOriginMake(0, 0, 0)
			   sourceSize:MTLSizeMake(w, h, 1)
				 toBuffer:g->snap_buf
		destinationOffset:0
   destinationBytesPerRow:pitch
 destinationBytesPerImage:need];
	[blit endEncoding];
	return g->snap_buf;
}

bool mt_draw_frame(App *a, uint32_t frame, const FnlDrawState *ds,
				   uint32_t cfg_serial, bool cfg_pending)
{
	struct RendererState *g = MT(a);
	const double t_enter = a->timing ? now_seconds() : 0.0;
	a->present_block = -1.0;
	a->present_untimed = false;

	/* Built again as for a surface, at the top of the next turn. */
	if (mt_colour_moved(a)) {
		a->surface_lost = a->surface_remake = true;
		return false;
	}

	/* MAX_FRAMES_IN_FLIGHT slots, one a turn: the frame index is the slot,
	 * and the overlay's arenas are the slot's. */
	const uint32_t slot = frame % MAX_FRAMES_IN_FLIGHT;

	@autoreleasepool {
		const double t_fence = now_seconds();
		if (!wait_slot(a, slot) || mt_device_lost(a))
			return false;

		/* The layer's throttle, as Vulkan's acquire is: nextDrawable blocks
		 * until one of its drawables is free, which under display sync is
		 * the display taking a frame. Not a device wait, so not in
		 * device_block; added to the present's, as an acquire's is. A
		 * drawable that does not come in the layer's second is a window
		 * the display is not taking frames for: nothing is drawn, and the
		 * loop comes round. */
		const double t_acq = now_seconds();
		a->device_block = t_acq - t_fence;
		id<CAMetalDrawable> drawable = [g->layer nextDrawable];
		const double t_ready = now_seconds();
		const double acq_block = t_ready - t_acq;
		if (a->timing)
			a->fc_wait = t_ready - t_enter;
		if (!drawable) {
			if (!g->drawable_late)
				fnl_log(FNL_LOG_INFO, "the layer gave no drawable; frames "
						"wait for one");
			g->drawable_late = true;
			return false;
		}
		g->drawable_late = false;

		/* The half of the offscreen target this frame's antialiasing wants,
		 * built the first time a frame wants it. */
		if (!scene_offscreen(a, ds))
			app_aa_refused(a, ds->aa); /* no target: no mode drawn */
		else
			(void)mt_scene_ensure_aa(a, ds->aa == FNL_AA_MSAA,
									 ds->aa == FNL_AA_MLAA &&
										 !scene_mlaa_direct(a, ds),
									 ds->aa == FNL_AA_TAAU);

		const double t_rec = now_seconds();
		app_frame_mark(a, FRAME_MARK_REC);
		id<MTLCommandBuffer> cb = [g->queue commandBuffer];
		if (!cb)
			return false;
		cb.label = @"fenestal frame";
		if (!draw(a, ds, slot, cb, drawable.texture)) {
			/* Committed all the same, with nothing presented: the slot is
			 * fenced by it as a finished frame's is, and its time, a part
			 * of a frame, is no frame's. */
			[cb commit];
			g->slot_cb[slot] = cb;
			g->slot_untimed[slot] = true;
			return false;
		}
		if (a->timing)
			a->fc_record = now_seconds() - t_rec;
		/* The frame read back for the snapshot a move takes: blitted at
		 * the end of this command buffer and waited for below, the one
		 * stall a move costs here. */
		id<MTLBuffer> snap = nil;
		NSUInteger snap_w = 0, snap_h = 0;
		if (a->snap_owed) {
			/* The drawable is half floats under HDR and the buffer holds
			 * 8-bit rows: the veil is a fade through black instead. */
			snap = g->hdr ? nil
						  : snapshot_encode(a, cb, drawable.texture, &snap_w,
											&snap_h);
			if (!snap)
				app_snapshot_decline(a);
		}

		/* What rides on the present is requested immediately before it, as
		 * on Vulkan (app_surface_sync()). */
		app_surface_sync(a, cfg_serial, cfg_pending);
		BACKEND(a)->frame_request(a);

		const double t_present = now_seconds();
		app_frame_mark(a, FRAME_MARK_PRESENT);
		a->late_cost = a->late_cost > 0.0
					 ? a->late_cost * 0.9 + (t_present - t_rec) * 0.1
					 : t_present - t_rec;
		if (a->timing)
			a->fc_submit = (t_present - t_rec) - a->fc_record;

		/* Drained whatever the setting: app_frame_shown() drops what it
		 * is handed while stats are off, and entries kept until they are
		 * on again would be reported as new frames then. */
		shown_take(a);
		if (a->counting)
			shown_watch(a, drawable, a->presents);
		[cb presentDrawable:drawable];
		[cb commit];
		g->slot_cb[slot] = cb;
		g->slot_untimed[slot] = snap != nil;
		if (!snap)
			g->slot_index[slot] = app_gpu_timed(a);
		a->present_calls++;
		a->presents++;
		const double t_presented = now_seconds();
		app_frame_mark(a, FRAME_MARK_PRESENTED);
		if (a->timing)
			a->fc_present = t_presented - t_present;
		/* Both halves of the throttle, added; the present itself only
		 * queues. */
		a->present_block = acq_block + (t_presented - t_present);
		if (snap) {
			[cb waitUntilCompleted];
			if (cb.status == MTLCommandBufferStatusCompleted)
				app_snapshot_set(a, snap.contents, (int)snap_w,
								 (int)snap_h, (size_t)snap_w * 4u, true);
			else
				app_snapshot_decline(a);
		}
		BACKEND(a)->flush(a);
	}

	if (FNL_FAULT("device-lost"))
		a->device_lost = true;
	if (FNL_FAULT("surface-lost"))
		a->surface_lost = true;

	/* Drawn and handed over, whatever the present made of it. */
	return true;
}
