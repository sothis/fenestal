/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The Vulkan half of the frame: command-buffer recording, submit and present.
 * What goes in the scene's pass is the caller's (see on_record); what goes
 * over it is the client titlebar and whatever the caller appends through the
 * public overlay.
 *
 * Recording is generation-gated: a command buffer is re-recorded only when
 * record_gen has moved since it was. DESIGN *Recording*.
 */

#include "core/app.h"

#include "renderer/vulkan/vk_internal.h"

/* Finite, so the render thread re-checks a->quit instead of parking forever in
 * vkAcquireNextImageKHR when the compositor stops releasing images (occluded
 * or minimized under FIFO). */
#define ACQUIRE_TIMEOUT_NS 100000000ull   /* 100 ms */

/* On a display surface -- KMS, the window the output and the GPU driving it
 * -- Mesa's WSI before 26.2.6 reports an acquire that times out as a lost
 * surface, and breaks the swapchain: wsi_display_acquire_next_image()
 * tests its timed wait's C11 result against ETIMEDOUT, and
 * u_cnd_monotonic_timedwait() answers thrd_timedout (fixed by e102ea9f).
 * The bound stays while a Mesa before it is installed. The first presents at
 * a mode wait out its mode set, some 140 ms for schenker's HDMI monitor at
 * 3840x2160, so at 100 ms every arrival on it was a device rebuild. Long
 * enough to outlast a mode set, and still a bound for a display that
 * stops. DESIGN *KMS: no window server*. */
#define ACQUIRE_TIMEOUT_DISPLAY_NS 2000000000ull   /* 2 s */

/* How long the frame that acks a configure waits to be shown before the ack
 * goes anyway (FnlBackendVtbl::ack_when_shown): two periods at 60 Hz. */
#define ACK_SHOWN_WAIT_NS 34000000ull     /* 34 ms */

/* ---- the scene ------------------------------------------------------------
 *
 * Drawn straight into the window, or rendered into an image of its own and
 * stretched back over it (DESIGN *Render scale*).
 *
 * Whether the offscreen path is live is asked of the objects, not of the draw
 * state: scene_set_size() gives up rather than failing, so a frame can be
 * asked for a scene size whose image was never built. */
static bool scene_offscreen(const App *a, const FnlDrawState *ds)
{
	return ds->scene_w > 0 && VK(a)->scene.image != VK_NULL_HANDLE &&
		   a->scene_extent.w == ds->scene_w && a->scene_extent.h == ds->scene_h;
}

/* FSAA, likewise asked of what was built: the device may offer no sample
 * count, or the multisampled pair may have been refused. */
static bool scene_msaa(const App *a, const FnlDrawState *ds)
{
	return ds->aa == FNL_AA_MSAA && VK(a)->scene_ms_fb != VK_NULL_HANDLE;
}

/* MLAA reads the scene image, so it needs the offscreen path under it, and it
 * runs in one of two places. When the scene is already the size of the
 * rectangle it lands on, the filter writes straight into the window's pass
 * (scene_at_area()). */
static bool scene_mlaa_direct(const App *a, const FnlDrawState *ds)
{
	return ds->aa == FNL_AA_MLAA && scene_offscreen(a, ds) &&
		   scene_at_area(a, ds);
}

/* Otherwise -- a scene pinned smaller than its area -- the filter has a pass
 * of its own ahead of the fetch that scales the result. Asked of the
 * framebuffer, which is built on first use and may have been refused. */
static bool scene_mlaa(const App *a, const FnlDrawState *ds)
{
	return ds->aa == FNL_AA_MLAA && VK(a)->mlaa_fb != VK_NULL_HANDLE &&
		   !scene_mlaa_direct(a, ds);
}

/* TAAU in force: the mode asked for, the offscreen path under it, and the
 * resolve built -- the device may have refused the images it needs. */
static bool scene_taau(const App *a, const FnlDrawState *ds)
{
	return ds->aa == FNL_AA_TAAU && scene_offscreen(a, ds) &&
		   VK(a)->taau_fb[0] != VK_NULL_HANDLE;
}

/* The supersample resolve straight into the window's pass, as MLAA's filter
 * is and for its reason, where it is the last over the scene: TAAU's resolve
 * reads the image it would otherwise write. */
static bool scene_ss_direct(const App *a, const FnlDrawState *ds)
{
	return scene_supersampled(a) && scene_offscreen(a, ds) &&
		   ds->aa != FNL_AA_MLAA && !scene_taau(a, ds) &&
		   scene_at_area(a, ds);
}

/* Whether this frame's resolve may mix the frame before it in: the other
 * slot's image, which that frame's pass wrote. One function for the pass
 * that bakes the answer into a push constant and for the cache that decides
 * whether a recording made with it still serves, so the two cannot
 * disagree. */
static bool taau_follows(const App *a)
{
	return app_taau_follows(a, VK(a)->taau_present,
							VK(a)->taau_hist_ok[a->frame ^ 1u]);
}

/* FNL_TARGET_TRANSFER in force: what would otherwise be FNL_TARGET_DIRECT --
 * no offscreen scene, no antialiasing -- where the program offered the copy
 * and the loading pass and the images' TRANSFER_DST were made for it, which
 * is on a software device in SDR alone (create_render_pass()). There a copy
 * of the scene's pixels is the queue thread's memcpy, where drawing them is
 * a fragment shader and an sRGB encode a pixel on the rasteriser's threads,
 * after a clear of the colour and of the depth. */
static bool scene_transfer(const App *a, const FnlDrawState *ds)
{
	return VK(a)->render_pass_load != VK_NULL_HANDLE && VK(a)->xfer_usage &&
		   ds->aa == FNL_AA_NONE && !scene_offscreen(a, ds) &&
		   app_has_scene(a);
}

/* The seam: the pass is begun, the viewport is set, and what goes in the
 * command buffer is the caller's. The buffer is stashed rather than passed,
 * because the public callback takes no Vulkan type; fnl_vulkan_scene_cmd()
 * reads it back, and only while it is set. So is the rectangle (x, y, w, h)
 * the viewport was set to, for fnl_vulkan_scene_rect(): under
 * FNL_TARGET_DIRECT it starts at the content's origin, past the titlebar
 * and the ring, and vkCmdClearAttachments takes no viewport. */
static void record_scene_draws(App *a, VkCommandBuffer cb,
							   const FnlDrawState *ds, FnlSceneTarget t, int x,
							   int y, int w, int h)
{
	if (!app_has_scene(a))
		return;

	/* Both sizes are reported: screen-space layout needs the area, rasterising
	 * the scene, and they differ when a render scale is pinned. */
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
		.samples    = t == FNL_TARGET_OFFSCREEN_MS ? (int)scene_samples(a) : 1,
		.scene_time = ds->scene_time,
		/* The same offset the TAAU pass is handed: only the caller can put
		 * it in its projection, and a frame without it gathers one sample. */
		.jitter_x = ds->jitter_x,
		.jitter_y = ds->jitter_y,
		/* The colour this frame's target holds; see FnlOutputColor. */
		.color = a->draw_color,
		.slot       = a->record_slot,
		.slot_count = a->record_slots,
		/* The copy stores the bytes as written, whatever the window's
		 * format: what goes in is encoded already. */
		.encode_srgb = t == FNL_TARGET_TRANSFER || !a->linear_target,
	};

	VK(a)->scene_cb  = cb;
	VK(a)->scene_tgt = t;
	const VkRect2D rect = { .offset = { x, y },
							.extent = { (uint32_t)w, (uint32_t)h } };
	VK(a)->scene_rect = rect;
	app_scene_record(a, &f);
	VK(a)->scene_cb = VK_NULL_HANDLE;
}

static VkExtent2D win_vk_extent(const App *a)
{
	const VkExtent2D e = { (uint32_t)a->extent.w, (uint32_t)a->extent.h };
	return e;
}

/* One conversion, so VkExtent2D stays out of a field the shared frame policy
 * also reads. The render grid is what the scene pass covers; the base image
 * is what every pass after it reads and writes. */
static VkExtent2D scene_vk_extent(const App *a)
{
	const VkExtent2D e = { (uint32_t)a->scene_extent.w,
						   (uint32_t)a->scene_extent.h };
	return e;
}

static VkExtent2D base_vk_extent(const App *a)
{
	const VkExtent2D e = { (uint32_t)a->scene_base.w,
						   (uint32_t)a->scene_base.h };
	return e;
}

/* Viewport and scissor over the whole of a target of extent `e`. */
static void set_full_viewport(VkCommandBuffer cb, VkExtent2D e)
{
	VkViewport vp = { 0.0f, 0.0f, (float)e.width, (float)e.height, 0.0f, 1.0f };
	VkRect2D sc = { .offset = { 0, 0 }, .extent = e };
	vkCmdSetViewport(cb, 0, 1, &vp);
	vkCmdSetScissor(cb, 0, 1, &sc);
}

static void record_scene_pass(App *a, VkCommandBuffer cb,
							  const FnlDrawState *ds)
{
	const bool ms = scene_msaa(a, ds);
	const bool ss = scene_supersampled(a);
	const VkExtent2D render = scene_vk_extent(a);

	/* Three clear values when multisampling: the resolve target is an
	 * attachment too, and the count must cover it though its value goes
	 * unread. */
	VkClearValue clears[3] = {
		{ .color = { .float32 = { 0.0f, 0.0f, 0.0f, 1.0f } } },
		{ .depthStencil = { 1.0f, 0 } },
		{ .color = { .float32 = { 0.0f, 0.0f, 0.0f, 1.0f } } },
	};
	/* The storing pass only where TAAU's resolve reads the depth: the
	 * predicate is the same one that records the resolve, so the depth's
	 * final layout is the one its barrier expects. Under supersampling
	 * the render grid's depth is never read, so it is always the lazy
	 * pass. */
	const VkRenderPass pass =
		ms ? VK(a)->scene_pass_ms
		   : scene_taau(a, ds) && !ss ? VK(a)->scene_pass
									  : VK(a)->scene_pass_lazy;
	VkRenderPassBeginInfo rp = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
		.renderPass = pass,
		.framebuffer = ms ? VK(a)->scene_ms_fb
						  : ss ? VK(a)->ss_fb : VK(a)->scene_fb,
		.renderArea.extent = render,
		.clearValueCount = ms ? 3u : 2u,
		.pClearValues = clears,
	};
	vkCmdBeginRenderPass(cb, &rp, VK_SUBPASS_CONTENTS_INLINE);

	set_full_viewport(cb, render);

	const FnlSceneTarget t =
		ms ? FNL_TARGET_OFFSCREEN_MS : FNL_TARGET_OFFSCREEN;
	record_scene_draws(a, cb, ds, t, 0, 0, a->scene_extent.w,
					   a->scene_extent.h);

	vkCmdEndRenderPass(cb);
}

/* The supersampled render grid filtered down in linear light
 * (shaders/ssaa.frag), over the viewport set: the base image's, or in the
 * window's pass the area's, which is then its size. */
static void draw_ss_resolve(App *a, VkCommandBuffer cb, VkPipeline pipeline)
{
	const SsaaPush pc = { .dst = { (float)a->scene_base.w,
								   (float)a->scene_base.h, 0.0f, 0.0f } };
	vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
	vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
							VK(a)->ssaa_layout, 0, 1, &VK(a)->blit_set_ss, 0,
							NULL);
	vkCmdPushConstants(cb, VK(a)->ssaa_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
					   sizeof pc, &pc);
	vkCmdDraw(cb, 3, 1, 0, 0);
}

/* That, into the scene image: the pass TAAU and the fetch read the scene
 * through afterwards. It writes every pixel of the base image, so it needs
 * no clear and has no depth of its own. */
static void record_ss_pass(App *a, VkCommandBuffer cb)
{
	const VkExtent2D base = base_vk_extent(a);
	VkRenderPassBeginInfo rp = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
		.renderPass = VK(a)->post_pass,
		.framebuffer = VK(a)->ssaa_fb,
		.renderArea.extent = base,
	};
	vkCmdBeginRenderPass(cb, &rp, VK_SUBPASS_CONTENTS_INLINE);

	set_full_viewport(cb, base);
	draw_ss_resolve(a, cb, VK(a)->ssaa_pipeline);

	vkCmdEndRenderPass(cb);
}

/* MLAA ahead of a scaling fetch: a pass that reads the scene image and writes
 * the filter's own, at the scene's resolution because the stair-steps it looks
 * for are in the scene's pixel grid, not the upscaled one. */
static void record_mlaa_pass(App *a, VkCommandBuffer cb)
{
	const VkExtent2D base = base_vk_extent(a);
	VkRenderPassBeginInfo rp = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
		.renderPass = VK(a)->post_pass,
		.framebuffer = VK(a)->mlaa_fb,
		.renderArea.extent = base,
	};
	vkCmdBeginRenderPass(cb, &rp, VK_SUBPASS_CONTENTS_INLINE);

	set_full_viewport(cb, base);

	vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
					  VK(a)->mlaa_pipeline);
	/* The set the fetch uses to read the unfiltered scene: same view, same
	 * sampler, same binding. */
	vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
							VK(a)->blit_layout, 0, 1, &VK(a)->blit_set_scene, 0,
							NULL);
	vkCmdDraw(cb, 3, 1, 0, 0);

	vkCmdEndRenderPass(cb);
}

/* The scene resolved against the frame before it: a pass of its own ahead of
 * the fetch that puts the result on the window, as MLAA's is, and at the
 * scene's resolution for the same reason -- the samples the jitter gathers are
 * in the scene's own pixel grid.
 *
 * Two resolve images, one a frame slot: the pass writes this slot's and reads
 * the other's, which is the frame before's result, and the fetch reads the one
 * written. There is no copy into a history. A pass's external dependency
 * orders the write after every earlier read of the image (the fetch and the
 * next frame's resolve both sample it) and the read after the earlier write,
 * across submissions, as the queue's order carries them.
 *
 * The history is mixed in only where this frame follows the one that wrote it:
 * App::presents moved by exactly one, and that slot's image has been written.
 * A rest, a pause, a dropped present and a rebuilt device all read as no
 * history, and no history is the picture the fetch would have drawn. */
static void record_taau_pass(App *a, VkCommandBuffer cb, const FnlDrawState *ds)
{
	const bool prev = taau_follows(a);
	const VkExtent2D base = base_vk_extent(a);
	VkRenderPassBeginInfo rp = {
		.sType             = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
		.renderPass        = VK(a)->taau_pass,
		.framebuffer       = VK(a)->taau_fb[a->frame],
		.renderArea.extent = base,
	};
	vkCmdBeginRenderPass(cb, &rp, VK_SUBPASS_CONTENTS_INLINE);

	set_full_viewport(cb, base);

	const TaauPush pc =
		app_taau_push(a, ds, prev, VK(a)->scene_depth_resident);
	vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
					  VK(a)->taau_pipeline);
	vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
							VK(a)->taau_layout, 0, 1,
							&VK(a)->taau_set[a->frame], 0, NULL);
	vkCmdPushConstants(cb, VK(a)->taau_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
					   sizeof pc, &pc);
	vkCmdDraw(cb, 3, 1, 0, 0);

	vkCmdEndRenderPass(cb);

	/* The resolve read the depth, and the next frame's scene pass writes
	 * it; nothing orders those two but this. The pass left the image in
	 * the read-only layout its descriptor names, and it goes back to the
	 * attachment layout the clear and the writes expect. */
	if (VK(a)->scene_depth.image != VK_NULL_HANDLE &&
		VK(a)->scene_depth_resident) {
		const VkImageMemoryBarrier back = {
			.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
			.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
			.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
			.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.image = VK(a)->scene_depth.image,
			.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 },
			.srcAccessMask    = VK_ACCESS_SHADER_READ_BIT,
			.dstAccessMask    = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
		};
		vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
							 VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
							 VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
							 0, 0, NULL, 0, NULL, 1, &back);
	}

	VK(a)->taau_hist_ok[a->frame] = true;
	VK(a)->taau_present           = app_frame_seq(a);
}

/* The content rectangle as far as it lies on the window's image, empty at its
 * corner where it does not: a copy, unlike a viewport, may not reach past
 * the image, and the window's extent can trail its content's for a frame of
 * a resize. */
static void content_on_image(App *a, const FnlDrawState *ds, int *x, int *y,
							 int *w, int *h)
{
	int ax, ay, aw, ah;
	content_px(a, ds, &ax, &ay, &aw, &ah);
	const int fw = a->extent.w, fh = a->extent.h;
	const int x0 = ax < 0 ? 0 : ax > fw ? fw : ax;
	const int y0 = ay < 0 ? 0 : ay > fh ? fh : ay;
	int x1 = aw > 0 ? ax + aw : x0, y1 = ah > 0 ? ay + ah : y0;
	x1 = x1 < x0 ? x0 : x1 > fw ? fw : x1;
	y1 = y1 < y0 ? y0 : y1 > fh ? fh : y1;
	*x = x0;
	*y = y0;
	*w = x1 - x0;
	*h = y1 - y0;
}

/* The scene as a copy (FNL_TARGET_TRANSFER), outside the window's pass and
 * before it: the image taken into TRANSFER_DST, the caller's copies into the
 * content rectangle, and the image handed on to the loading pass in the
 * attachment layout. The first barrier's source is the colour output, where
 * the submit waits for the acquire, so the transition is ordered behind it
 * as a clearing pass's would be, and the transfer, where this image's last
 * readback or copy out read it.
 *
 * Its old contents are kept where `kept` says the content rectangle still
 * holds what the copies of the image's last recording left there, but
 * where its overlay drew after them, and the rectangle is the same: the
 * caller is told (fnl_vulkan_scene_image(), fnl_vulkan_scene_lost()) and
 * may copy only what changed and what was lost. Otherwise they are not:
 * every pixel is written by the copy or cleared by the pass. Returns
 * whether they were kept, which decides what the overlay may leave out of
 * the recording (record_command_buffer()). */
static bool record_scene_transfer(App *a, VkCommandBuffer cb,
								  const FnlDrawState *ds, uint32_t img,
								  bool kept)
{
	int ax, ay, aw, ah;
	content_on_image(a, ds, &ax, &ay, &aw, &ah);
	const VkRect2D r = { { ax, ay }, { (uint32_t)aw, (uint32_t)ah } };
	const VkRect2D was = VK(a)->xfer_rect[img];
	kept = kept && VK(a)->present_copy && was.offset.x == r.offset.x &&
		   was.offset.y == r.offset.y && was.extent.width == r.extent.width &&
		   was.extent.height == r.extent.height;
	VK(a)->xfer_rect[img] = r;
	VkImageMemoryBarrier in = {
		.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
		.srcAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		.dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT,
		/* Where the frame before left it (record_copy_out()). */
		.oldLayout = kept ? vk_window_layout(a) : VK_IMAGE_LAYOUT_UNDEFINED,
		.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.image               = VK(a)->sc_images[img],
		.subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
	};
	vkCmdPipelineBarrier(cb,
						 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
							 VK_PIPELINE_STAGE_TRANSFER_BIT,
						 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
						 1, &in);
	VK(a)->scene_exposed = false;
	VK(a)->scene_lost_n = 0;
	if (kept) {
		VK(a)->scene_lost_n = VK(a)->xfer_lost_n[img];
		memcpy(VK(a)->scene_lost, VK(a)->xfer_lost[img],
			   sizeof VK(a)->scene_lost[0] * VK(a)->scene_lost_n);
	}
	if (aw > 0 && ah > 0) {
		VK(a)->scene_image = VK(a)->sc_images[img];
		VK(a)->scene_kept  = kept;
		record_scene_draws(a, cb, ds, FNL_TARGET_TRANSFER, ax, ay, aw, ah);
		VK(a)->scene_image = VK_NULL_HANDLE;
		VK(a)->scene_kept  = false;
	}
	VkImageMemoryBarrier out = in;
	out.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	out.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
						VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	out.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	out.newLayout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
						 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0,
						 NULL, 0, NULL, 1, &out);
	return kept;
}

/* The boxes of this recording's overlay (App::ink) that fall inside the
 * content rectangle the transfer wrote, cut to it, into `out`; their
 * number. */
static uint32_t ink_on_scene(const App *a, uint32_t img, VkRect2D *out)
{
	const VkRect2D r = VK(a)->xfer_rect[img];
	const int rx1 = r.offset.x + (int)r.extent.width;
	const int ry1 = r.offset.y + (int)r.extent.height;
	uint32_t n = 0;
	for (int i = 0; i < a->ink_n; i++) {
		const int *k = a->ink[i];
		const int x0 = k[0] > r.offset.x ? k[0] : r.offset.x;
		const int y0 = k[1] > r.offset.y ? k[1] : r.offset.y;
		const int x1 = k[2] < rx1 ? k[2] : rx1;
		const int y1 = k[3] < ry1 ? k[3] : ry1;
		if (x1 > x0 && y1 > y0)
			out[n++] = (VkRect2D){ { x0, y0 },
								   { (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) } };
	}
	return n;
}

/* Whether every box of `ink` lies inside one of `lost`'s. */
static bool ink_restored(const VkRect2D *ink, uint32_t n, const VkRect2D *lost,
						 uint32_t m)
{
	for (uint32_t i = 0; i < n; i++) {
		bool in = false;
		for (uint32_t j = 0; j < m && !in; j++)
			in = ink[i].offset.x >= lost[j].offset.x &&
				 ink[i].offset.y >= lost[j].offset.y &&
				 ink[i].offset.x + ink[i].extent.width <=
					 lost[j].offset.x + lost[j].extent.width &&
				 ink[i].offset.y + ink[i].extent.height <=
					 lost[j].offset.y + lost[j].extent.height;
		if (!in)
			return false;
	}
	return true;
}

/* What the clearing pass's clear would have left outside the scene, inside
 * the loading pass: opaque black over the window less the content
 * rectangle -- the titlebar's band and any edge the content does not reach
 * -- as the strips around it, the number of them in `out`. The grab ring's
 * transparent clear comes after and over it, as it does over the clear. */
static uint32_t around_scene(App *a, const FnlDrawState *ds, VkRect2D out[4])
{
	int x0, y0, cw, ch;
	content_on_image(a, ds, &x0, &y0, &cw, &ch);
	const int fw = a->extent.w, fh = a->extent.h;
	const int x1 = x0 + cw, y1 = y0 + ch;
	const VkRect2D strip[4] = {
		{ { 0, 0 }, { (uint32_t)fw, (uint32_t)y0 } },             /* top    */
		{ { 0, y1 }, { (uint32_t)fw, (uint32_t)(fh - y1) } },     /* bottom */
		{ { 0, y0 }, { (uint32_t)x0, (uint32_t)(y1 - y0) } },     /* left   */
		{ { x1, y0 }, { (uint32_t)(fw - x1), (uint32_t)(y1 - y0) } }, /* right */
	};
	uint32_t k = 0;
	for (int i = 0; i < 4; i++)
		if (strip[i].extent.width && strip[i].extent.height)
			out[k++] = strip[i];
	return k;
}

static void clear_around_scene(App *a, VkCommandBuffer cb,
							   const FnlDrawState *ds)
{
	VkRect2D strip[4];
	const uint32_t k = around_scene(a, ds, strip);
	if (!k)
		return;
	VkClearRect cr[4];
	for (uint32_t i = 0; i < k; i++)
		cr[i] = (VkClearRect){ .rect = strip[i], .baseArrayLayer = 0,
							   .layerCount = 1 };
	const VkClearAttachment att = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.colorAttachment = 0,
		.clearValue.color.float32 = { 0.0f, 0.0f, 0.0f, 1.0f },
	};
	vkCmdClearAttachments(cb, 1, &att, k, cr);
}

/* The scene onto the window, inside the window's pass and under the overlay:
 * drawn directly at the area's own resolution, or the image it was rendered
 * into fetched across the letterboxed rectangle that keeps its aspect.
 *
 * Leaves the viewport and scissor on that rectangle; the caller restores the
 * full extent the overlay pipelines are recorded against. */
static void draw_scene(App *a, VkCommandBuffer cb, const FnlDrawState *ds)
{
	int ax, ay, aw, ah;
	content_px(a, ds, &ax, &ay, &aw, &ah);
	if (aw < 1 || ah < 1)
		return;

	int dx = 0, dy = 0, dw = aw, dh = ah;
	const bool offscreen = scene_offscreen(a, ds);
	if (offscreen)
		scene_dst_rect(a->scene_base.w, a->scene_base.h, aw, ah, &dx, &dy,
					   &dw, &dh);

	VkViewport vp = {
		(float)(ax + dx), (float)(ay + dy), (float)dw, (float)dh, 0.0f, 1.0f
	};
	VkRect2D sc = { .offset = { ax + dx, ay + dy },
					.extent = { (uint32_t)dw, (uint32_t)dh } };
	vkCmdSetViewport(cb, 0, 1, &vp);
	vkCmdSetScissor(cb, 0, 1, &sc);

	if (offscreen && scene_ss_direct(a, ds)) {
		draw_ss_resolve(a, cb, VK(a)->ssaa_win_pipeline);
	} else if (offscreen) {
		/* The fetch, reading whichever image the chain ended in -- or the
		 * filter itself reading the scene, with the viewport exactly the
		 * scene's size so its uv steps a texel a pixel. Two sets rather than
		 * one rewritten on a toggle: rewriting a set a command buffer in
		 * flight names is what scene_set_size() drains for. */
		const bool direct = scene_mlaa_direct(a, ds);
		vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
						  direct ? VK(a)->mlaa_win_pipeline
								 : VK(a)->blit_pipeline);
		VkDescriptorSet set = scene_mlaa(a, ds) ? VK(a)->blit_set_mlaa
							  : scene_taau(a, ds) ? VK(a)->blit_set_taau[a->frame]
												: VK(a)->blit_set_scene;
		vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
								VK(a)->blit_layout, 0, 1, &set, 0, NULL);
		vkCmdDraw(cb, 3, 1, 0, 0);
	} else {
		record_scene_draws(a, cb, ds, FNL_TARGET_DIRECT, sc.offset.x,
						   sc.offset.y, dw, dh);
	}
}

/* The window's linear image into the swapchain, under HDR: sRGB's primaries
 * into BT.2020's and ST 2084 applied once, over the whole window. The one
 * place PQ exists -- every pass before this one blends in linear light, which
 * PQ code values are not (DESIGN *Colour*). */
static void record_encode_pass(App *a, VkCommandBuffer cb, uint32_t img)
{
	/* No clear value: the pass loads with DONT_CARE (swapchain.c), and the
	 * covering triangle below writes every pixel the full viewport and
	 * scissor name. */
	VkRenderPassBeginInfo rp = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
		.renderPass = VK(a)->encode_pass,
		.framebuffer = VK(a)->encode_fb[img],
		.renderArea.extent = win_vk_extent(a),
	};
	vkCmdBeginRenderPass(cb, &rp, VK_SUBPASS_CONTENTS_INLINE);
	set_full_viewport(cb, win_vk_extent(a));
	vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
					  VK(a)->encode_pipeline);
	vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
							VK(a)->blit_layout, 0, 1, &VK(a)->encode_set[img],
							0, NULL);
	vkCmdDraw(cb, 3, 1, 0, 0);
	vkCmdEndRenderPass(cb);
}

/* ---- recording + submit ------------------------------------------------ */

/* The copy path's last step (RendererState::present_copy), and the
 * snapshot's (App::snap_owed): the finished image into `dst`, out of the
 * layout the pass left it in and back to it, so the present that follows
 * finds the image as it would without this; then the buffer made visible
 * to the host that reads it after the fence. Where the window is the
 * renderer's own images, the pass leaves them in the copy's layout already
 * (vk_window_layout()), and the two barriers order the copy and change no
 * layout. Legal because the image is this
 * frame's, acquired and not yet presented: a presented image is the
 * presentation engine's until it is acquired again, which is why the
 * snapshot is taken here and not at the teardown.
 *
 * Into a scanout buffer (`scanout`, RendererState::scan_direct) the buffer
 * is released to the external queue family instead: the display engine
 * reads it, which no host access names, and the release is what has the
 * driver make the writes visible outside the device. `row` is the buffer's
 * pitch in texels, 0 for rows of the extent's width. Where the scanout
 * buffer was imported as an image (`dst_img`, RendererState::scan_img) the
 * copy is an image's, into it in GENERAL -- `laid` once an earlier copy has
 * left it there -- and `dst` and `row` are not read. */
static void record_copy_out(App *a, VkCommandBuffer cb, uint32_t img,
							VkBuffer dst, VkImage dst_img, bool laid,
							uint32_t row, VkExtent2D ext, bool scanout,
							const VkRect2D *rects, uint32_t n)
{
	const bool to_img = dst_img != VK_NULL_HANDLE;
	VkImageMemoryBarrier out = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.oldLayout = vk_window_layout(a),
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.image = VK(a)->sc_images[img],
		.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
	};
	/* A scanout buffer is taken back from the external family it was
	 * released to after the last copy into it, which the display has read
	 * since. */
	const VkBufferMemoryBarrier take = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
		.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL,
		.dstQueueFamilyIndex = VK(a)->queue_family,
		.buffer = dst,
		.size = VK_WHOLE_SIZE,
	};
	/* The image alike, the first time from nothing: that copy is the whole
	 * frame (RendererState::scan_clean is false at the import), and an
	 * imported image can be made in no other layout. */
	VkImageMemoryBarrier pre[2] = { out };
	pre[1] = (VkImageMemoryBarrier){
		.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
		.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.oldLayout = laid ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL,
		.srcQueueFamilyIndex =
			laid ? VK_QUEUE_FAMILY_EXTERNAL : VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex =
			laid ? VK(a)->queue_family : VK_QUEUE_FAMILY_IGNORED,
		.image = dst_img,
		.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
	};
	/* TRANSFER as well: the window's pass orders its writes and its final
	 * layout change before the transfer stage (make_render_pass()), and this
	 * barrier chains onto that dependency only through that stage. */
	vkCmdPipelineBarrier(cb,
						 VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
							 VK_PIPELINE_STAGE_TRANSFER_BIT,
						 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL,
						 scanout && !to_img ? 1u : 0u, &take,
						 to_img ? 2u : 1u, pre);
	/* The whole extent, or where `rects` is given, only its `n` rectangles,
	 * each at its own place in the buffer's rows or the image: none at all
	 * leaves the barriers alone. */
	VkRect2D part[SCAN_DMG_MAX];
	uint32_t k = 0;
	for (uint32_t i = 0; i < n && i < SCAN_DMG_MAX; i++) {
		const VkRect2D *r = &rects[i];
		const uint32_t x0 = (uint32_t)r->offset.x, y0 = (uint32_t)r->offset.y;
		if (x0 >= ext.width || y0 >= ext.height)
			continue;
		const uint32_t w = r->extent.width < ext.width - x0
							   ? r->extent.width : ext.width - x0;
		const uint32_t h = r->extent.height < ext.height - y0
							   ? r->extent.height : ext.height - y0;
		if (!w || !h)
			continue;
		part[k++] = (VkRect2D){ r->offset, { w, h } };
	}
	if (!rects)
		part[k++] = (VkRect2D){ { 0, 0 }, ext };
	if (k && to_img) {
		VkImageCopy region[SCAN_DMG_MAX];
		for (uint32_t i = 0; i < k; i++)
			region[i] = (VkImageCopy){
				.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
				.srcOffset = { part[i].offset.x, part[i].offset.y, 0 },
				.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
				.dstOffset = { part[i].offset.x, part[i].offset.y, 0 },
				.extent = { part[i].extent.width, part[i].extent.height, 1 },
			};
		vkCmdCopyImage(cb, VK(a)->sc_images[img],
					   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst_img,
					   VK_IMAGE_LAYOUT_GENERAL, k, region);
	} else if (k) {
		VkBufferImageCopy region[SCAN_DMG_MAX];
		const uint32_t pitch = row ? row : ext.width;
		for (uint32_t i = 0; i < k; i++) {
			const VkRect2D *r = &part[i];
			region[i] = (VkBufferImageCopy){
				.bufferOffset = ((VkDeviceSize)(uint32_t)r->offset.y * pitch +
								 (uint32_t)r->offset.x) * 4u,
				.bufferRowLength = row,
				.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
				.imageOffset = { r->offset.x, r->offset.y, 0 },
				.imageExtent = { r->extent.width, r->extent.height, 1 },
			};
		}
		vkCmdCopyImageToBuffer(cb, VK(a)->sc_images[img],
							   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, k,
							   region);
	}
	VkImageMemoryBarrier back = out;
	back.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	back.dstAccessMask = 0;
	back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	back.newLayout = vk_window_layout(a);
	VkBufferMemoryBarrier host = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_HOST_READ_BIT,
		.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.buffer = dst,
		.size = VK_WHOLE_SIZE,
	};
	if (scanout) {
		host.dstAccessMask       = 0;
		host.srcQueueFamilyIndex = VK(a)->queue_family;
		host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
	}
	VkImageMemoryBarrier post[2] = { back };
	post[1] = (VkImageMemoryBarrier){
		.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL,
		.srcQueueFamilyIndex = VK(a)->queue_family,
		.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL,
		.image = dst_img,
		.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
	};
	vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
						 VK_PIPELINE_STAGE_HOST_BIT |
						 VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
						 0, 0, NULL, to_img ? 0u : 1u, &host,
						 to_img ? 2u : 1u, post);
}

/* The window's whole image into a host buffer of its rows. */
static void record_readback(App *a, VkCommandBuffer cb, uint32_t img,
							VkBuffer dst)
{
	const VkExtent2D ext = { (uint32_t)a->extent.w, (uint32_t)a->extent.h };
	record_copy_out(a, cb, img, dst, VK_NULL_HANDLE, false, 0, ext, false,
					NULL, 0);
}

void vk_rect_add(VkRect2D *list, uint32_t *n, uint32_t max, VkRect2D r)
{
	if (!r.extent.width || !r.extent.height)
		return;
	const int64_t x0 = r.offset.x, y0 = r.offset.y;
	const int64_t x1 = x0 + r.extent.width, y1 = y0 + r.extent.height;
	int best = -1;
	int64_t grow = 0;
	for (uint32_t i = 0; i < *n; i++) {
		const int64_t dx0 = list[i].offset.x, dy0 = list[i].offset.y;
		const int64_t dx1 = dx0 + list[i].extent.width;
		const int64_t dy1 = dy0 + list[i].extent.height;
		if (x0 >= dx0 && y0 >= dy0 && x1 <= dx1 && y1 <= dy1)
			return;
		const int64_t g = ((x1 > dx1 ? x1 : dx1) - (x0 < dx0 ? x0 : dx0)) *
							  ((y1 > dy1 ? y1 : dy1) - (y0 < dy0 ? y0 : dy0)) -
						  (dx1 - dx0) * (dy1 - dy0);
		if (best < 0 || g < grow) {
			best = (int)i;
			grow = g;
		}
	}
	if (*n < max) {
		list[(*n)++] = r;
		return;
	}
	VkRect2D *m = &list[best];
	const int64_t mx0 = m->offset.x < x0 ? m->offset.x : x0;
	const int64_t my0 = m->offset.y < y0 ? m->offset.y : y0;
	const int64_t mx1 = m->offset.x + m->extent.width > x1
							? m->offset.x + m->extent.width : x1;
	const int64_t my1 = m->offset.y + m->extent.height > y1
							? m->offset.y + m->extent.height : y1;
	*m = (VkRect2D){ { (int32_t)mx0, (int32_t)my0 },
					 { (uint32_t)(mx1 - mx0), (uint32_t)(my1 - my0) } };
}

/* A rectangle of change into the list of every scanout buffer that keeps
 * one. */
static void dmg_add(App *a, VkRect2D r)
{
	for (int s = 0; s < SCAN_SLOTS; s++)
		if (VK(a)->scan_clean[s])
			vk_rect_add(VK(a)->scan_dmg[s], &VK(a)->scan_dmg_n[s],
						SCAN_DMG_MAX, r);
	if (VK(a)->pres_clean)
		vk_rect_add(VK(a)->pres_dmg, &VK(a)->pres_dmg_n, SCAN_DMG_MAX, r);
}

/* What the recording just made changed of the frame before it, into every
 * scanout buffer's list (scan_record()) and the presents' (frame_present()):
 * the scene's damage as the program told it (fnl_vulkan_scene_damage(), the
 * whole rectangle where it did not), and the overlay's ink of both
 * recordings -- where this one drew and where the last one drew what this
 * one may not. Everything else the window's pass writes -- its clear, the
 * grab ring, HDR's encode of it -- is the same from frame to frame at one
 * extent. Where it cannot be told -- no list wants it, the last recording's
 * not told or failed, or another rectangle or extent than its -- every
 * buffer is to be written whole. A frame that only resubmits shows what the
 * last recording did, and adds nothing. */
static void frame_damage(App *a, bool last_ok)
{
	const VkRect2D r = VK(a)->rec_rect;
	const VkRect2D was = VK(a)->dmg_rect;
	const bool told = VK(a)->dmg_on && last_ok &&
					  VK(a)->dmg_mode == VK(a)->rec_mode &&
					  VK(a)->dmg_extent.w == a->extent.w &&
					  VK(a)->dmg_extent.h == a->extent.h &&
					  was.offset.x == r.offset.x && was.offset.y == r.offset.y &&
					  was.extent.width == r.extent.width &&
					  was.extent.height == r.extent.height;
	/* The same overlay draws the same pixels where the scene under it is
	 * the same, and where it is not the scene's damage says so. */
	const bool same_ink = VK(a)->ovl_this_ok && VK(a)->dmg_ovl_ok &&
						  VK(a)->dmg_ovl == VK(a)->ovl_this;
	if (!told) {
		for (int s = 0; s < SCAN_SLOTS; s++)
			VK(a)->scan_clean[s] = false;
		VK(a)->pres_clean = false;
	} else {
		if (!VK(a)->scene_dmg_set)
			dmg_add(a, r);
		else
			for (uint32_t i = 0; i < VK(a)->scene_dmg_n; i++)
				dmg_add(a, VK(a)->scene_dmg[i]);
		for (uint32_t i = 0; !same_ink && i < VK(a)->dmg_ink_n; i++)
			dmg_add(a, VK(a)->dmg_ink[i]);
	}
	VK(a)->dmg_ovl_ok = VK(a)->ovl_this_ok;
	VK(a)->dmg_ovl    = VK(a)->ovl_this;
	VK(a)->dmg_ok     = VK(a)->dmg_on;
	VK(a)->dmg_mode   = VK(a)->rec_mode;
	VK(a)->dmg_rect   = r;
	VK(a)->dmg_extent = a->extent;
	VK(a)->dmg_ink_n  = 0;
	for (int i = 0; i < a->ink_n; i++) {
		const int *k = a->ink[i];
		const VkRect2D b = { { k[0], k[1] },
							 { (uint32_t)(k[2] - k[0]), (uint32_t)(k[3] - k[1]) } };
		VK(a)->dmg_ink[VK(a)->dmg_ink_n++] = b;
		if (told && !same_ink)
			dmg_add(a, b);
	}
}

static bool record_command_buffer(App *a, VkCommandBuffer cb, uint32_t img,
								  const FnlDrawState *ds)
{
	/* The image is the slot: frame_record() has waited out its last
	 * submission, and a recording is kept per image. */
	a->record_slot  = img;
	a->record_slots = VK(a)->image_count;
	VkResult rr = vkResetCommandBuffer(cb, 0);
	if (vk_lost(a, rr))
		return false;
	VK_TRY_FALSE(rr);

	VkCommandBufferBeginInfo bi = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT,
	};
	rr = vkBeginCommandBuffer(cb, &bi);
	if (vk_lost(a, rr))
		return false;
	VK_TRY_FALSE(rr);
	/* From the frame's first command to the end of its drawing -- the copy
	 * path's readback in it, a snapshot's not -- is the GPU's time on it
	 * (fnl_frame_gpu_ms()); reset here, since the buffer is submitted
	 * again unrecorded while the draw state stands. */
	if (VK(a)->ts_pool) {
		vkCmdResetQueryPool(cb, VK(a)->ts_pool, 2 * img, 2);
		vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
							VK(a)->ts_pool, 2 * img);
	}
	/* A stamp at the bottom of the pipe is written once everything before
	 * it has finished, a GL_TIMESTAMP's meaning: so the first one's lead
	 * over the pair's is the time the previous frame's work still held the
	 * queue. */
	const VkQueryPool parts = VK(a)->ts_pool ? VK(a)->ts_parts : VK_NULL_HANDLE;
	if (parts) {
		vkCmdResetQueryPool(cb, parts, 4 * img, 4);
		vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, parts,
							4 * img);
	}

	/* The scene's pass first when it is offscreen: it fills an image the
	 * window's pass samples, so it has to be outside that pass and before
	 * it. The filter and the resolve come between them, each writing an
	 * image the fetch then reads; the mode is one value, so no frame runs
	 * both. */
	/* The image's contents are the last submitted recording's, and this
	 * one's only once it is submitted (xfer_pend). */
	const bool transfer = scene_transfer(a, ds);
	const bool was_kept = VK(a)->xfer_kept[img];
	/* Told again once this recording is done: one that fails on the way
	 * may have had the program's damage, which no buffer then counts. */
	const bool dmg_was = VK(a)->dmg_ok;
	VK(a)->dmg_ok      = false;
	VK(a)->xfer_kept[img] = VK(a)->xfer_pend[img] = false;
	VK(a)->xfer_once = false;
	a->record_transfer = transfer;
	/* The recording's change, for whatever takes it (frame_damage()): the
	 * program's word on its scene is this recording's alone. */
	VK(a)->dmg_on        = VK(a)->present_copy || VK(a)->incremental;
	VK(a)->scene_dmg_set = false;
	VK(a)->scene_dmg_n   = 0;
	/* How the scene is made: a copy and a shader, or two filters, may round
	 * a pixel apart, so a recording made another way changes all of it. So
	 * does one with no scene -- a preparation's panel in its place -- and
	 * the first after it: the program's damage is against its own last
	 * recording, which is not what the window showed in between. */
	VK(a)->rec_mode = (uint32_t)ds->aa << 4 | (ds->preparing ? 4u : 0u) |
					  (transfer ? 3u
					   : scene_offscreen(a, ds) ? (scene_msaa(a, ds) ? 2u : 1u)
												: 0u);
	{
		int x0, y0, cw, ch;
		content_on_image(a, ds, &x0, &y0, &cw, &ch);
		VK(a)->rec_rect = (VkRect2D){ { x0, y0 },
									  { (uint32_t)cw, (uint32_t)ch } };
	}
	bool kept          = false;
	if (transfer)
		kept = record_scene_transfer(a, cb, ds, img, was_kept);
	if (scene_offscreen(a, ds)) {
		record_scene_pass(a, cb, ds);
		if (scene_supersampled(a) && !scene_ss_direct(a, ds))
			record_ss_pass(a, cb);
		if (scene_mlaa(a, ds))
			record_mlaa_pass(a, cb);
		if (scene_taau(a, ds))
			record_taau_pass(a, cb, ds);
	}
	if (parts)
		vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, parts,
							4 * img + 1);

	/* Opaque black, which all but the grab ring wants -- the letterbox bars
	 * are this clear left showing. The load-op clear is the driver's fast one,
	 * so the window gets it and the transparent ring is punched out below; the
	 * other way round is a second full-framebuffer write inside the pass. It
	 * is also what keeps a fullscreen frame opaque on a surface with no opaque
	 * composite alpha. */
	VkClearValue clears[2] = {
		{ .color = { .float32 = { 0.0f, 0.0f, 0.0f, 1.0f } } },
		{ .depthStencil = { 1.0f, 0 } },
	};
	VkRenderPassBeginInfo rp = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
		.renderPass = transfer ? VK(a)->render_pass_load : VK(a)->render_pass,
		.framebuffer = VK(a)->framebuffers[img],
		.renderArea.extent = win_vk_extent(a),
		.clearValueCount = 2,
		.pClearValues = clears,
	};
	vkCmdBeginRenderPass(cb, &rp, VK_SUBPASS_CONTENTS_INLINE);
	/* Under the transfer target the overlay is logged, and recorded with
	 * the clears around the scene once it is whole (vk_overlay_replay()):
	 * where the image holds it already outside the scene, neither is
	 * recorded there again. Not with a grab ring, whose clear has to come
	 * after those. */
	const bool logged = transfer && a->draw_margin <= 0;
	VK(a)->ovl_this_ok      = false;
	VK(a)->ovl_pend_ok[img] = false;
	VK(a)->ovl_clear_n      = 0;
	if (logged) {
		VK(a)->ovl_clear_n = around_scene(a, ds, VK(a)->ovl_clear);
		int x0, y0, cw, ch;
		content_on_image(a, ds, &x0, &y0, &cw, &ch);
		VK(a)->ovl_clip = (VkRect2D){ { x0, y0 },
									  { (uint32_t)cw, (uint32_t)ch } };
	} else if (transfer) {
		clear_around_scene(a, cb, ds);
	}

	/* The transparent grab ring, as the four strips the window rectangle
	 * leaves over -- derived from that rectangle's own clipped edges, so ring
	 * and window tile the buffer exactly however the scale rounds.
	 * vkCmdClearAttachments because it writes alpha zero rather than blending
	 * it; it reads neither the viewport nor the scissor, which are not set
	 * yet. */
	FnlRect win;
	if (a->draw_margin > 0 &&
		overlay_clip(a, 0, 0, logical_w(a), logical_h(a), &win)) {
		const uint32_t fw = (uint32_t)a->extent.w, fh = (uint32_t)a->extent.h;
		const uint32_t wx = (uint32_t)win.x, wy = (uint32_t)win.y;
		const uint32_t wr = wx + (uint32_t)win.w;
		const uint32_t wb = wy + (uint32_t)win.h;
		const VkRect2D ring[4] = {
			{ { 0, 0 },                { fw, wy } },                /* top    */
			{ { 0, (int32_t)wb },      { fw, fh - wb } },           /* bottom */
			{ { 0, (int32_t)wy },      { wx, wb - wy } },           /* left   */
			{ { (int32_t)wr, (int32_t)wy }, { fw - wr, wb - wy } }, /* right  */
		};
		VkClearRect cr[4];
		uint32_t k = 0;
		for (int i = 0; i < 4; i++)
			if (ring[i].extent.width && ring[i].extent.height) {
				const VkClearRect clear = { .rect           = ring[i],
											.baseArrayLayer = 0,
											.layerCount = 1 };
				cr[k++] = clear;
			}
		if (k) {
			/* The API rejects a zero extent, and clipping is free to produce
			 * one -- hence the filter above, not a flat count of four. */
			VkClearAttachment att = {
				.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
				.colorAttachment = 0,
				.clearValue.color.float32 = { 0.0f, 0.0f, 0.0f, 0.0f },
			};
			vkCmdClearAttachments(cb, 1, &att, k, cr);
		}
	}

	/* The scene, under the overlay (see draw_scene), unless the copy before
	 * the pass was it; then the full extent the overlay pipelines are
	 * recorded against. */
	if (!transfer)
		draw_scene(a, cb, ds);
	set_full_viewport(cb, win_vk_extent(a));

	/* Everything below appends instances; nothing touches the command buffer
	 * until the flushes. VK(a)->overlay_cb is what they record into: set here
	 * rather than threaded through every overlay call, so those name no Vulkan
	 * type, and cleared so a stray call outside the pass draws nothing. */
	VK(a)->overlay_pushed = false;  /* a new recording: nothing is pushed yet */
	VK(a)->overlay_cb = cb;
	VK(a)->ovl_log_on   = logged;
	VK(a)->ovl_hash_on  = !logged && VK(a)->dmg_on;
	VK(a)->ovl_noretain = false;
	VK(a)->ovl_ops_n    = 0;
	FnlResult orc = draw_overlay(a, ds, img);
	if (VK(a)->ovl_hash_on) {
		/* Recorded as it came, and noted for its hash alone: the same
		 * overlay as the last recording's draws the same pixels, so its
		 * ink is no change (frame_damage()). */
		const bool ok = !VK(a)->ovl_noretain && orc == FNL_OK;
		VK(a)->ovl_this    = ok ? vk_overlay_hash(a) : 0;
		VK(a)->ovl_this_ok = ok;
		VK(a)->ovl_hash_on = false;
		VK(a)->ovl_ops_n   = 0;
	}
	if (logged) {
		/* Kept where the image holds this slot's last recording and that
		 * recording's overlay is this one. */
		const bool ok = !VK(a)->ovl_noretain && orc == FNL_OK;
		const uint64_t h = ok ? vk_overlay_hash(a) : 0;
		const bool intact = kept && !VK(a)->scene_exposed;
		vk_overlay_replay(a, ok && intact && VK(a)->ovl_hash_ok[img] &&
								 VK(a)->ovl_hash[img] == h);
		VK(a)->ovl_this         = h;
		VK(a)->ovl_this_ok      = ok;
		VK(a)->ovl_pend[img]    = h;
		VK(a)->ovl_pend_ok[img] = ok && VK(a)->present_copy;
	}
	VK(a)->ovl_log_on = false;
	VK(a)->overlay_cb = VK_NULL_HANDLE;
	a->record_transfer = false;
	if (orc < 0)
		return false;
	/* What the overlay drew over the scene is the next recording's to
	 * copy again; and this one, where it copied only a part and not all of
	 * what its overlay then drew over, cannot run twice: the overlay would
	 * be drawn over the overlay. */
	frame_damage(a, dmg_was);
	if (transfer) {
		const uint32_t n = ink_on_scene(a, img, VK(a)->xfer_pend_lost[img]);
		VK(a)->xfer_pend_lost_n[img] = n;
		VK(a)->xfer_pend[img] = VK(a)->present_copy;
		VK(a)->xfer_once =
			kept && !ink_restored(VK(a)->xfer_pend_lost[img], n,
								  VK(a)->scene_lost, VK(a)->scene_lost_n);
	}

	if (parts)
		vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, parts,
							4 * img + 2);
	vkCmdEndRenderPass(cb);
	if (VK(a)->hdr)
		record_encode_pass(a, cb, img);
	if (parts)
		vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, parts,
							4 * img + 3);
	/* The copy path's readback is work every frame on that path costs, so
	 * the GPU's time on the frame holds it; a
	 * snapshot's copy, once a move, is no part of drawing the frame and
	 * comes after the end stamp (DESIGN *What a frame costs, compared*). */
	/* Where the device copies into the scanout buffer itself, the copy and
	 * the end stamp after it are the frame's second command buffer's
	 * (scan_record()): the buffer is another each frame, and this one is
	 * submitted again unrecorded. */
	if (VK(a)->present_copy && !VK(a)->scan_direct)
		record_readback(a, cb, img, VK(a)->readback[img]);
	if (VK(a)->ts_pool && !VK(a)->scan_direct)
		vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
							VK(a)->ts_pool, 2 * img + 1);
	if (!VK(a)->present_copy && a->snap_owed &&
		VK(a)->snap_buf[0] != VK_NULL_HANDLE)
		record_readback(a, cb, img, VK(a)->snap_buf[0]);
	rr = vkEndCommandBuffer(cb);
	if (vk_lost(a, rr))
		return false;
	VK_TRY_FALSE(rr);
	return true;
}

/* The copy path's second command buffer, where the device writes the frame
 * into the scanout buffer itself (RendererState::scan_direct): the copy into
 * the buffer the backend flips next, the end stamp after it, and a snapshot's
 * readback where one is owed. Recorded every frame, the buffer being another
 * each time; the image's own is reused. A buffer that cannot be had gives
 * up the direct copy for the device: the frame is dropped, and the image's
 * command buffers are recorded again with the readback in them. NULL where
 * the buffer could not be recorded at all. */
static VkCommandBuffer scan_record(App *a, uint32_t frame, uint32_t img)
{
	VK(a)->scan_slot = -1;
	VK(a)->scan_snap = false;
	VkCommandBuffer cb = VK(a)->scan_cmd[frame];
	if (cb == VK_NULL_HANDLE) {
		const VkCommandBufferAllocateInfo ai = {
			.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
			.commandPool = VK(a)->cmd_pool,
			.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
			.commandBufferCount = 1,
		};
		if (vkAllocateCommandBuffers(VK(a)->device, &ai, &cb) != VK_SUCCESS)
			return VK_NULL_HANDLE;
		VK(a)->scan_cmd[frame] = cb;
	}
	VkBuffer buf = VK_NULL_HANDLE;
	VkImage image = VK_NULL_HANDLE;
	uint32_t row = 0;
	VkExtent2D ext = { 0, 0 };
	int slot = -1;
	const int got =
		VK(a)->bridge->scan_target(a, &buf, &image, &row, &ext, &slot);
	if (got < 0) {
		/* An import refused is the device's answer for good; a pair of
		 * another format is this moment's, and the next swapchain asks
		 * again (swapchain.c). */
		VK(a)->scan_direct = false;
		if (got == -1)
			VK(a)->scan_refused = true;
		a->record_gen++;
	}
	const VkCommandBufferBeginInfo bi = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
	};
	if (vkResetCommandBuffer(cb, 0) != VK_SUCCESS ||
		vkBeginCommandBuffer(cb, &bi) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	if (got > 0) {
		/* No more than the frame: a frame smaller than the mode leaves the
		 * rest of the buffer as it was, as the readback's copy does -- but
		 * for an image's first copy, whose layout from UNDEFINED leaves the
		 * rest undefined by the spec (DESIGN *Writing the scanout through
		 * an image*). */
		if (ext.width > (uint32_t)a->extent.w)
			ext.width = (uint32_t)a->extent.w;
		if (ext.height > (uint32_t)a->extent.h)
			ext.height = (uint32_t)a->extent.h;
		/* What changed since the buffer was last written, where that is
		 * known; nothing at all is still the copy's barriers, which hand
		 * the buffer back to the display. */
		const bool in    = slot >= 0 && slot < SCAN_SLOTS;
		const bool clean = in && VK(a)->scan_clean[slot];
		record_copy_out(a, cb, img, buf, image, in && VK(a)->scan_laid[slot],
						row, ext, true,
						clean ? VK(a)->scan_dmg[slot] : NULL,
						clean ? VK(a)->scan_dmg_n[slot] : 0);
		VK(a)->scan_slot = slot;
	}
	/* Before the frame's fence is reset (ensure_readback()); a readback
	 * that cannot be made is a snapshot declined. */
	if (a->snap_owed && VK(a)->snap_usage && ensure_readback(a) >= 0) {
		record_readback(a, cb, img, VK(a)->readback[img]);
		VK(a)->scan_snap = true;
	}
	if (VK(a)->ts_pool)
		vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
							VK(a)->ts_pool, 2 * img + 1);
	if (vkEndCommandBuffer(cb) != VK_SUCCESS) {
		VK(a)->scan_slot = -1;
		return VK_NULL_HANDLE;
	}
	return cb;
}

/* Whether the window's bytes are blue first, as a readback hands them on. */
static bool surface_bgra(const App *a)
{
	const VkFormat f = VK(a)->surf_format.format;
	return f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_B8G8R8A8_UNORM;
}

/* The copy path's present: once the device has finished the frame, its
 * pixels to the backend, which shows them and, under vsync, waits for the
 * flip. Inside the present's timing, since that wait is the throttle here.
 * The same pixels are the snapshot, where a move asked for one. */
static void present_copied(App *a, uint32_t frame, uint32_t img)
{
	/* No later than a frame the backend holds is to be shown: this one was
	 * drawn beside it to take its place, and where it runs late the held
	 * one is the vblank's (app_present_due()). */
	VkResult wr;
	for (;;) {
		const double due = a->present_due_at;
		const double left = due > 0.0 ? due - now_seconds() : 0.0;
		wr = vkWaitForFences(VK(a)->device, 1, &VK(a)->in_flight[frame],
							 VK_TRUE,
							 due <= 0.0  ? UINT64_MAX
							 : left > 0.0 ? (uint64_t)(left * 1e9)
										  : 0);
		if (wr != VK_TIMEOUT || due <= 0.0)
			break;
		app_present_due(a);
	}
	if (vk_lost(a, wr) || wr != VK_SUCCESS)
		return;
	/* Written by the device into the buffer the backend shows: only the
	 * flip is left, and a snapshot's pixels are the readback beside it. */
	if (VK(a)->scan_slot != SCAN_READ_BACK) {
		if (VK(a)->scan_slot >= 0)
			VK(a)->bridge->scan_show(a, VK(a)->scan_slot);
		if (a->snap_owed) {
			if (VK(a)->scan_snap)
				app_snapshot_set(a, VK(a)->readback_map[img], a->extent.w,
								 a->extent.h, (size_t)a->extent.w * 4u,
								 surface_bgra(a));
			else
				app_snapshot_decline(a);
		}
		return;
	}
	/* An HDR frame is the 10-bit PQ the encode pass wrote; the two 8-bit
	 * orders are the swapchain's own. */
	const bool bgra = surface_bgra(a);
	const FnlPixelFormat fmt =
		VK(a)->hdr ? PIXELS_RGB10 : bgra ? PIXELS_BGRA8 : PIXELS_RGBA8;
	BACKEND(a)->present_pixels(a, VK(a)->readback_map[img], a->extent.w,
							   a->extent.h, (size_t)a->extent.w * 4u, fmt);
	if (a->snap_owed) {
		/* The copy path's readback is 10-bit PQ under HDR, and the
		 * snapshot is 8-bit rows: the other renderers decline it there and
		 * the veil is a fade through black. Passed on, the ten-bit words
		 * would be read as four bytes of colour and the KMS take-back
		 * would freeze on garbage. */
		if (VK(a)->hdr)
			app_snapshot_decline(a);
		else
			app_snapshot_set(a, VK(a)->readback_map[img], a->extent.w,
							 a->extent.h, (size_t)a->extent.w * 4u, bgra);
	}
}

/* The host buffer a frame copies itself into for the snapshot, at this
 * extent: made the first time, and again for a larger one after a drain,
 * since the frame that last copied into it may still be in flight. Cached
 * memory where the device has it, as the copy path's readback asks. */
static bool ensure_snap_buf(App *a)
{
	const VkDeviceSize need =
		(VkDeviceSize)a->extent.w * 4u * (VkDeviceSize)a->extent.h;
	if (need <= VK(a)->snap_bytes)
		return true;
	if (VK(a)->snap_bytes) {
		/* This window's frames, which are the ones that copied into it. */
		if (vk_frames_idle(a) != VK_SUCCESS)
			return false;
		destroy_instance_buffers(a, 1, VK(a)->snap_buf, &VK(a)->snap_mem,
								 VK(a)->snap_map);
		VK(a)->snap_bytes = 0;
	}
	if (create_instance_buffers(a, need, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
								VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 1,
								VK(a)->snap_buf, &VK(a)->snap_mem,
								VK(a)->snap_map) < 0)
		return false;
	VK(a)->snap_bytes = need;
	return true;
}

/* A turn that drew nothing, its slot's image not written: the next turn is
 * the other slot's, whose resolve reads this one's as the frame before it, and
 * would mix the image from two frames back under one frame's motion vector
 * (taau_follows()). */
static void frame_skip(App *a, uint32_t frame)
{
	VK(a)->taau_hist_ok[frame] = false;
}

/* Unwind a frame that acquired an image and will not present it. Answers
 * false.
 *
 * The acquire signalled img_available[frame], and the next acquire into the
 * slot must be handed an unsignalled one
 * (VUID-vkAcquireNextImageKHR-semaphore-01779). Past vkResetFences,
 * in_flight[frame] is unsignalled and only the submit would have signalled it;
 * left so, the slot's next vkWaitForFences never returns. Vulkan 1.0 can reset
 * neither from the host, so one empty submit settles both: it waits on the
 * semaphore and carries the fence.
 *
 * `fence_reset` says which side of vkResetFences the caller failed on:
 * submitting an already-signalled fence is invalid usage
 * (VUID-vkQueueSubmit-fence-00063), so one not yet reset is reset here and
 * carried all the same -- left signalled, the slot's next fence wait would
 * return at once and its acquire hand over the semaphore this submit may
 * still be waiting on. Skipped once the device is lost, where recovery
 * destroys all of these anyway. */
static bool frame_bail(App *a, uint32_t frame, bool fence_reset)
{
	if (a->device_lost || a->surface_lost)
		return false;
	/* The recorded frame never reaches the queue, so the resolve that
	 * defines this slot's image never runs: the slot must not claim one
	 * (taau_follows()). */
	frame_skip(a, frame);
	/* The image stays acquired: nothing presents it, and Vulkan 1.0 has no
	 * other way to hand one back. A few bails in a row would hold every
	 * image and the acquire would never return one, so the swapchain is
	 * replaced, which takes them all back with it. */
	if (!VK(a)->surfaceless)
		a->resized = VK(a)->swap_spent = true;
	VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
	/* No acquire, no semaphore: the renderer's own images are taken, not
	 * acquired (RendererState::surfaceless). */
	VkSubmitInfo si = {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
		.waitSemaphoreCount = VK(a)->surfaceless ? 0u : 1u,
		.pWaitSemaphores = &VK(a)->img_available[frame],
		.pWaitDstStageMask = &stage,
	};
	VkFence fence = VK(a)->in_flight[frame];
	if (!fence_reset &&
		vkResetFences(VK(a)->device, 1, &VK(a)->in_flight[frame]) != VK_SUCCESS)
		fence = VK_NULL_HANDLE;
	/* A submit refused for any other reason leaves an unsignalled fence
	 * nothing will signal and a semaphore nothing will wait on, which the
	 * slot's next turn would block on for good; and one carrying no fence,
	 * its reset refused, leaves a signalled fence that lets the next acquire
	 * hand over the semaphore this submit may still be waiting on.
	 * Recovery is what makes both again. */
	VK(a)->slot_serial[frame] = ++VK(a)->submit_serial;
	const VkResult sr = vk_queue_submit(a, 1, &si, fence);
	if (!vk_lost(a, sr) && (sr != VK_SUCCESS || fence == VK_NULL_HANDLE))
		a->device_lost = true;
	return false;
}

/* FNL_COST_PARTS's cut of a span read as `r` (the pair, with availability
 * between): the lead before the queue was the frame's (the previous work
 * draining), the offscreen scene's passes, the window's pass -- with any
 * wait for its image where the driver holds it there -- the pass's end,
 * which carries the change to the present layout, and the copy path's
 * readback. */
static void gpu_parts_read(App *a, uint32_t img, const uint64_t r[4])
{
	static const char *const NAMES[] = {
		"span", "lead", "scene", "window", "endpass", "readback",
	};
	uint64_t q[8];
	if (!VK(a)->ts_parts ||
		vkGetQueryPoolResults(VK(a)->device, VK(a)->ts_parts, 4 * img, 4,
							  sizeof q, q, 2 * sizeof q[0],
							  VK_QUERY_RESULT_64_BIT |
							  VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) < 0 ||
		!q[1] || !q[3] || !q[5] || !q[7])
		return;
	const uint64_t m = VK(a)->ts_mask;
	const double k = VK(a)->ts_ns * 1e-9;
	const uint64_t at[] = { r[0], q[0], q[2], q[4], q[6], r[2] };
	double s[6];
	s[0] = (double)((r[2] - r[0]) & m) * k;
	for (int i = 1; i < 6; i++)
		s[i] = (double)((at[i] - at[i - 1]) & m) * k;
	parts_gpu(a, NAMES, s, 6);
}

/* The GPU's time on this image's last frame, once that frame is done: its
 * fence -- the one images_in_flight still names -- has signalled, so the
 * pair is that run's and not one before it. Read once a run (ts_unread),
 * and never waited for: a pair not yet there is a sample skipped. */
static void gpu_time_read(App *a, uint32_t img)
{
	const VkFence f = VK(a)->images_in_flight[img];
	if (!VK(a)->ts_pool || !VK(a)->ts_unread[img] || f == VK_NULL_HANDLE)
		return;
	if (VK(a)->img_serial[img] > VK(a)->done_serial) {
		/* A loss among the answers: a window at rest asks its device nothing
		 * else, and would hear of a GPU gone under its last frame only at the
		 * next change. */
		const VkResult fr = vkGetFenceStatus(VK(a)->device, f);
		if (vk_lost(a, fr) || fr != VK_SUCCESS)
			return;
	}
	uint64_t r[4];
	if (vkGetQueryPoolResults(VK(a)->device, VK(a)->ts_pool, 2 * img, 2,
							  sizeof r, r, 2 * sizeof r[0],
							  VK_QUERY_RESULT_64_BIT |
							  VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) < 0 ||
		!r[1] || !r[3])
		return;
	VK(a)->ts_unread[img] = false;
	app_gpu_time(a,
				 (double)((r[2] - r[0]) & VK(a)->ts_mask) * VK(a)->ts_ns * 1e-9,
				 VK(a)->ts_index[img]);
	gpu_parts_read(a, img, r);
}

/* Every image's, past the current swapchain's count too: a pair a larger
 * one left unread is as good, its fence the frame slot's. */
void vk_gpu_time_poll(App *a)
{
	if (!VK(a)->ts_pool)
		return;
	for (uint32_t i = 0; i < OVERLAY_MAX_IMAGES; i++)
		gpu_time_read(a, i);
}

/* Record this image's command buffer, if the draw state has moved since it
 * was. False is a frame to bail out of.
 *
 * `*t_rec` is where recording started. It moves only if the fence wait runs:
 * that wait is the device being waited for, so it is charged to `wait` and
 * kept out of both `record` and the frame's own cost. */
static bool frame_record(App *a, uint32_t img, const FnlDrawState *ds,
						 double t_ready, double *t_rec)
{
	/* The resolve reads a history image of its own slot's, so a recording is
	 * only good for the slot it was made in: without TAAU nothing in it names
	 * one, and a recording is reused for whatever slot acquires the image, as
	 * it always was. Asked of scene_taau() and not of the requested mode:
	 * TAAU asked for with no offscreen scene under it, or refused the images
	 * it needs, names no history, and pinning the recording to a slot for it
	 * would re-record the scene and the overlay every frame for nothing.
	 *
	 * And the history weight is part of the recording too: the resolve baked
	 * whatever taau_follows() answered when it was recorded, so a buffer
	 * recorded before the accumulation may follow is not the one this frame
	 * wants. */
	const bool taau = scene_taau(a, ds);
	const bool prev = taau && taau_follows(a);
	if (VK(a)->img_cmd_gen[img] == a->record_gen &&
		(!VK(a)->img_taau[img] ||
		 (VK(a)->img_slot[img] == a->frame &&
		  VK(a)->img_taau_prev[img] == prev)))
		return true;

	/* This image's command buffer may still be executing from an earlier
	 * frame; wait on that frame's fence before re-recording it. */
	if (VK(a)->images_in_flight[img] != VK_NULL_HANDLE &&
		VK(a)->img_serial[img] > VK(a)->done_serial) {
		VkResult wr =
			vkWaitForFences(VK(a)->device, 1, &VK(a)->images_in_flight[img],
									  VK_TRUE, UINT64_MAX);
		if (vk_lost(a, wr) || VKR(wr) < 0)
			return false;
		/* Unconditional: t_rec is where late_cost starts too. */
		*t_rec = now_seconds();
		app_frame_mark(a, FRAME_MARK_REC);
		a->device_block += *t_rec - t_ready;
		if (a->timing)
			a->fc_wait += *t_rec - t_ready;
	}
	/* Not current until it is recorded again: a re-record the slot or the
	 * history forced starts with the generation already matching, and one
	 * that failed would leave an invalid buffer the next frame takes for
	 * good. */
	VK(a)->img_cmd_gen[img] = 0;
	if (!record_command_buffer(a, VK(a)->img_cmd[img], img, ds))
		return false;
	/* The recording alone; everything from here to the present is
	 * submitting, which a frame the recording cache served still does. */
	if (a->timing)
		a->fc_record = now_seconds() - *t_rec;
	VK(a)->img_cmd_gen[img]   = a->record_gen;
	if (VK(a)->xfer_once)
		VK(a)->img_cmd_gen[img] = 0; /* see record_command_buffer() */
	VK(a)->img_slot[img]      = a->frame;
	VK(a)->img_taau[img]      = taau;
	VK(a)->img_taau_prev[img] = prev;
	return true;
}

/* The driver's answers to the presents asked about (VK_EXT_present_timing):
 * when each one's first pixel went out, on CLOCK_MONOTONIC, handed to
 * fnl_frame_shown() by its present id (app_present_numbered()). Only
 * complete answers come, in order, and each once; a present that was
 * never shown answers with no time. Never waits. Of `sc`, whose presents
 * owed answers are counted in `owed`, the time domain `domain` (`local`
 * where it is the present stage's own clock, put on CLOCK_MONOTONIC by
 * `offset_ns`); `live` where it is the swapchain drawn to, whose offset is
 * calibrated again as it ages. */
static void timing_read(App *a, VkSwapchainKHR sc, uint32_t *owed,
						uint64_t domain, const int64_t *offset_ns, bool live)
{
#ifdef VK_EXT_present_timing
	if (!*owed)
		return;
	VkPresentStageTimeEXT st[TIMING_QUEUE];
	VkPastPresentationTimingEXT t[TIMING_QUEUE];
	for (uint32_t i = 0; i < TIMING_QUEUE; i++) {
		const VkPastPresentationTimingEXT timing = {
			.sType = VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_EXT,
			.presentStageCount = 1,
			.pPresentStages = &st[i],
		};
		t[i] = timing;
	}
	const VkPastPresentationTimingInfoEXT info = {
		.sType = VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_INFO_EXT,
		.swapchain = sc,
	};
	VkPastPresentationTimingPropertiesEXT got = {
		.sType = VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_PROPERTIES_EXT,
		.presentationTimingCount = TIMING_QUEUE,
		.pPresentationTimings = t,
	};
	const VkResult r = VK(a)->timing_past(VK(a)->device, &info, &got);
	if (r != VK_SUCCESS && r != VK_INCOMPLETE)
		return;
	/* The stage's own clock, onto CLOCK_MONOTONIC; a calibration that
	 * fails keeps the last offset. */
	if (live && VK(a)->timing_local &&
		now_seconds() - VK(a)->timing_cal_at >= TIMING_CALIBRATE_S)
		(void)vk_timing_calibrate(a);
	for (uint32_t i = 0; i < got.presentationTimingCount && i < TIMING_QUEUE;
		 i++) {
		if (!t[i].reportComplete)
			continue;
		if (*owed)
			(*owed)--;
		if (t[i].timeDomainId == domain &&
			t[i].presentStageCount >= 1 && st[i].time &&
			st[i].stage == VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT)
			app_present_number_shown(
				a, (uint32_t)t[i].presentId,
				(double)((int64_t)st[i].time + *offset_ns) * 1e-9, true);
	}
#else
	(void)a, (void)sc, (void)owed, (void)domain, (void)offset_ns,
		(void)live;
#endif
}

static void timing_take(App *a)
{
	timing_read(a, VK(a)->swapchain, &VK(a)->timing_owed,
				VK(a)->timing_domain, &VK(a)->timing_offset_ns, true);
}

/* The display path's swapchain set aside (vk_handover_begin()): the
 * answers to its last presents, which come a frame or two after them, read
 * before the copy path's first frame is reported shown, so that the count
 * runs in order and the step between the two paths is the screen's. */
void vk_handover_stamps(App *a)
{
	if (!VK(a)->handover_live)
		return;
	timing_read(a, VK(a)->handover.swapchain, &VK(a)->handover_owed,
				VK(a)->handover_domain, &VK(a)->handover_offset_ns, false);
}

/* The same of VK_GOOGLE_display_timing: each past present once, by its id,
 * its time the driver's, which the bridge puts on CLOCK_MONOTONIC
 * (VkBridge::driver_clock). A present not yet shown is not among them.
 * Never waits. */
static void google_take(App *a)
{
	VkPastPresentationTimingGOOGLE t[TIMING_QUEUE];
	uint32_t n = TIMING_QUEUE;
	const VkResult r =
		VK(a)->google_past(VK(a)->device, VK(a)->swapchain, &n, t);
	if (r != VK_SUCCESS && r != VK_INCOMPLETE)
		return;
	for (uint32_t i = 0; i < n && i < TIMING_QUEUE; i++)
		if (t[i].actualPresentTime)
			app_present_number_shown(
				a, t[i].presentID,
				VK(a)->bridge->driver_clock(a, t[i].actualPresentTime), true);
}

/* ---- the frame that acks, waited for until shown --------------------------
 *
 * Mesa's X11 present returns before the server has the frame, so the ack
 * goes out only once the frame is shown (FnlBackendVtbl::ack_when_shown).
 * Waited for on the render thread, the wait held the loop: it came back
 * some 4 ms after the refresh, the frame after it was spaced a period from
 * the rebuild before it, and a drag on X11 drew one refresh in five fewer
 * -- 45 to 48 fps in six rounds of the pacing sweep's border row. So a
 * thread of the renderer's own waits, and releases the ack itself, and the
 * loop goes on at its rate: 59 and 60. The manager still sends the next
 * size only once the frame at the last one is shown, which is the
 * guarantee, and what sets how fast the window follows a drag. */

static void *shown_main(void *arg)
{
	App *a = arg;

	fnl_mutex_lock(&VK(a)->shown_lock);
	for (;;) {
		while (!VK(a)->shown_busy && !VK(a)->shown_quit)
			fnl_cond_wait_for(&VK(a)->shown_cond, &VK(a)->shown_lock, 1.0);
		if (!VK(a)->shown_busy)
			break;
		const VkSwapchainKHR sc = VK(a)->shown_swapchain;
		const uint64_t id = VK(a)->shown_id;
		fnl_mutex_unlock(&VK(a)->shown_lock);

		/* Bounded, and released whatever it answers: a frame that is
		 * never shown costs the manager two periods, not the drag. The
		 * spec asks the swapchain externally synchronised here, and this
		 * wait does not take it: the render thread's acquires and
		 * presents on it go on meanwhile, and only its retirement and
		 * destruction wait (shown_idle()). Held, it would put the wait
		 * back on the loop, which costs a drag one refresh in five. Let
		 * go, x11-vulkan passes the round under ThreadSanitizer with a
		 * clean log (DESIGN *X11: xcb, not Xlib*), which sees the
		 * library's races and not the driver's: measured, not proven. */
		(void)VK(a)->wait_for_present(VK(a)->device, sc, id, ACK_SHOWN_WAIT_NS);
		fnl_atomic_store_bool(&a->ack_held, false);
		BACKEND(a)->ack_release(a);

		fnl_mutex_lock(&VK(a)->shown_lock);
		VK(a)->shown_busy = false;
		/* shown_done and not shown_cond: on Windows a condition is an
		 * auto-reset event, and this thread's own wait, next, would take
		 * the wake shown_idle() is waiting for (thread.h). */
		fnl_cond_signal(&VK(a)->shown_done);
	}
	fnl_mutex_unlock(&VK(a)->shown_lock);
	return NULL;
}

/* Give the present to the waiter. False is "wait for it here": no thread
 * to be had. */
static bool shown_hand_over(App *a, uint64_t present_id)
{
	if (!VK(a)->shown_started) {
		fnl_mutex_init(&VK(a)->shown_lock);
		fnl_cond_init(&VK(a)->shown_cond);
		fnl_cond_init(&VK(a)->shown_done);
		VK(a)->shown_busy = VK(a)->shown_quit = false;
		if (!fnl_thread_start(&VK(a)->shown_thread, shown_main, a)) {
			fnl_cond_destroy(&VK(a)->shown_done);
			fnl_cond_destroy(&VK(a)->shown_cond);
			fnl_mutex_destroy(&VK(a)->shown_lock);
			return false;
		}
		VK(a)->shown_started = true;
	}
	/* Ahead of the flush after this present, which keeps the ack. */
	fnl_atomic_store_bool(&a->ack_held, true);
	fnl_mutex_lock(&VK(a)->shown_lock);
	VK(a)->shown_swapchain = VK(a)->swapchain;
	VK(a)->shown_id = present_id;
	VK(a)->shown_busy = true;
	fnl_mutex_unlock(&VK(a)->shown_lock);
	fnl_cond_signal(&VK(a)->shown_cond);
	return true;
}

/* Ahead of a swapchain retired or destroyed, which a wait must not name,
 * and of the next ack, whose value the last frame's word must not carry
 * out. A drag does not wait here: its next configure comes after the
 * release. */
void shown_idle(App *a)
{
	if (!VK(a)->shown_started)
		return;
	fnl_mutex_lock(&VK(a)->shown_lock);
	while (VK(a)->shown_busy)
		fnl_cond_wait_for(&VK(a)->shown_done, &VK(a)->shown_lock, 1.0);
	fnl_mutex_unlock(&VK(a)->shown_lock);
}

void shown_stop(App *a)
{
	if (!VK(a)->shown_started)
		return;
	fnl_mutex_lock(&VK(a)->shown_lock);
	VK(a)->shown_quit = true;
	fnl_mutex_unlock(&VK(a)->shown_lock);
	fnl_cond_signal(&VK(a)->shown_cond);
	fnl_thread_join(VK(a)->shown_thread);
	fnl_cond_destroy(&VK(a)->shown_done);
	fnl_cond_destroy(&VK(a)->shown_cond);
	fnl_mutex_destroy(&VK(a)->shown_lock);
	VK(a)->shown_started = false;
}

/* A swapchain made larger than the window, or chained so it may become
 * so, that the driver still calls out of date or suboptimal. Left on,
 * the next create would make another large one, the driver would refuse
 * it again, and a drag would rebuild every frame -- worse than one
 * recreate a size. Given up for this renderer's life, and said once.
 * The fault counts only on a fresh swapchain, including one whose
 * acquire succeeded: a later frame would advance a %N, and the present
 * below runs after the acquire has cleared swap_fresh. Under NDEBUG
 * FNL_FAULT is the constant false. */
static void scale_check(App *a, VkResult r)
{
	if (!VK(a)->present_scale || !VK(a)->swap_scaled || VK(a)->swap_agreed)
		return;
	const bool fault =
		VK(a)->swap_fresh && FNL_FAULT("swapchain-scale-refused");
	if (!fault && r != VK_ERROR_OUT_OF_DATE_KHR && r != VK_SUBOPTIMAL_KHR)
		return;
	VK(a)->present_scale = false;
	VK(a)->scale_refused = true;
	a->resized = true;
	VK(a)->swap_spent = true;
	const char *why = "out of date";
	if (fault)
		why = "refused (FNL_FAULT)";
	else if (r == VK_SUBOPTIMAL_KHR)
		why = "suboptimal";
	fnl_log(FNL_LOG_WARN,
			"a swapchain larger than the window was %s; "
			"sizes recreate it",
			why);
}

/* Present a submitted image, with the window-server calls that ride on the
 * present. Nothing here can unsubmit the frame, so nothing is returned. */
static void frame_present(App *a, uint32_t frame, uint32_t img,
						  uint32_t cfg_serial, bool cfg_pending,
						  double acq_block, double t_rec)
{
	if (cfg_pending && BACKEND(a)->ack_when_shown)
		shown_idle(a);
	/* Everything below rides on the wl_surface.commit that vkQueuePresentKHR
	 * performs, so it has to be requested before the present rather than
	 * after it, and no earlier: the geometry and scale describe this buffer,
	 * the ack tells the compositor this buffer is the answer to its
	 * configure, and the frame callback asks when the next one is wanted. */
	app_surface_sync(a, cfg_serial, cfg_pending);
	BACKEND(a)->frame_request(a);

	/* An id on every present where the device takes one, so the present
	 * that acks can be waited for below. */
	const uint64_t present_id = ++VK(a)->present_id;
	const VkPresentIdKHR pid = {
		.sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR,
		.swapchainCount = 1,
		.pPresentIds = &present_id,
	};
	VkPresentInfoKHR pi = {
		.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
		.pNext = VK(a)->present_wait ? &pid : NULL,
		.waitSemaphoreCount = 1,
		.pWaitSemaphores = &VK(a)->render_done[img],
		.swapchainCount = 1,
		.pSwapchains = &VK(a)->swapchain,
		.pImageIndices = &img,
	};
	/* Where the driver stamps the display path's frames, while the caller
	 * counts or the MCP port is open -- its `process` counts the frames
	 * shown, which on the copy path the backend's flips report and here
	 * only the driver can: this present asked about, by the same id given
	 * the way the extension reads it, unless the answers owed would fill
	 * the queue. The display path has no ack to wait for, so present_id's
	 * struct is not needed beside it. */
	const bool stamping = a->counting || a->mcp != NULL;
	bool timed          = false;
#ifdef VK_EXT_present_timing
	const VkPresentTimingInfoEXT ti = {
		.sType = VK_STRUCTURE_TYPE_PRESENT_TIMING_INFO_EXT,
		.timeDomainId = VK(a)->timing_domain,
		.presentStageQueries = VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT,
		.targetTimeDomainPresentStage =
			VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT,
	};
	const VkPresentTimingsInfoEXT tis = {
		.sType = VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT,
		.swapchainCount = 1,
		.pTimingInfos = &ti,
	};
	const VkPresentId2KHR pid2 = {
		.sType = VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR,
		.pNext = &tis,
		.swapchainCount = 1,
		.pPresentIds = &present_id,
	};
	if (a->counting && !VK(a)->timing_on && VK(a)->timing_why[0] &&
		!VK(a)->timing_said) {
		fnl_log(FNL_LOG_INFO,
				"Vulkan: the display path's frames are not "
				"stamped: %s",
				VK(a)->timing_why);
		VK(a)->timing_said = true;
	}
	if (VK(a)->timing_on && stamping && !VK(a)->surfaceless) {
		timing_take(a);
		if (VK(a)->timing_owed < TIMING_QUEUE - 1) {
			pi.pNext = &pid2;
			timed = true;
		}
	}
#endif
	/* A fence on the present, where the device signals one when the
	 * presentation engine has finished with the frame's images: the one
	 * thing that says a driver's own present thread is done, which the
	 * frame countdown and vkQueueWaitIdle do not (vk_state.h,
	 * present_fence). The slot's is reused only once its last present was
	 * waited for; a failed present's is waited at its next use and made
	 * again where it has not signalled, and one a swapchain retired with
	 * has left the slot (swapchain_hand_over()), which makes a fresh one
	 * the same way. */
	VkSwapchainPresentFenceInfoKHR pf = {
		.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR,
		.swapchainCount = 1,
	};
	bool fenced = false;
	/* Where late_cost's span starts: t_rec, less the fence wait below. */
	double t_cost = t_rec;
	if (VK(a)->present_fence && !VK(a)->surfaceless) {
		VkFence *f = &VK(a)->present_fence_of[frame];
		/* A failed present's fence is still the queue's: a present the
		 * engine refused out of date is still enqueued, and its fence
		 * signals with it (VUID-vkDestroyFence-fence-01120, X11 on NVIDIA
		 * at each fullscreen switch). It is waited, as present_settle()
		 * waits a retired swapchain's, and kept where it signals; one
		 * that does not may never, and is let go undestroyed for a fresh
		 * one, since the engine may yet signal it. */
		if (*f != VK_NULL_HANDLE && VK(a)->present_fence_stale[frame]) {
			const double tw = now_seconds();
			const bool   done =
				!FNL_FAULT("vk-present-fence-unsignalled") &&
				vkWaitForFences(VK(a)->device, 1, f, VK_TRUE,
								ACQUIRE_TIMEOUT_NS) == VK_SUCCESS;
			t_cost += now_seconds() - tw;
			if (!done) {
				fnl_log(FNL_LOG_WARN,
						"Vulkan: a failed present's fence did not signal; "
						"it is let go and another made");
				*f = VK_NULL_HANDLE;
			}
			VK(a)->present_fence_stale[frame] = false;
		}
		if (*f == VK_NULL_HANDLE) {
			const VkFenceCreateInfo rfci = {
				.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
				.flags = VK_FENCE_CREATE_SIGNALED_BIT,
			};
			/* One that cannot be made leaves the slot empty and this
			 * present without a fence: the frame is submitted, and
			 * leaving here would keep its image acquired and its
			 * window-server requests uncommitted. */
			VkFence nf = VK_NULL_HANDLE;
			if (vkCreateFence(VK(a)->device, &rfci, NULL, &nf) !=
				VK_SUCCESS)
				nf = VK_NULL_HANDLE;
			*f                                = nf;
			VK(a)->present_fence_stale[frame] = false;
		}
		/* Bounded, as the acquire is: a driver that signals the fence only
		 * once the image has left the screen keeps it pending while the
		 * window is not latched, and an unbounded wait would park the
		 * render thread there. A wait that runs out presents without a
		 * fence, as one that cannot be made does, and the slot's fence is
		 * waited again at its next use. The wait is the device's and not the
		 * frame's cost: kept out of late_cost, as frame_record() keeps its
		 * own fence wait, by moving where that span starts. */
		if (*f != VK_NULL_HANDLE) {
			const double   tw = now_seconds();
			const VkResult fr = vkWaitForFences(VK(a)->device, 1, f, VK_TRUE,
												ACQUIRE_TIMEOUT_NS);
			t_cost += now_seconds() - tw;
			if (fr == VK_SUCCESS) {
				(void)vkResetFences(VK(a)->device, 1, f);
				pf.pFences = f;
				pf.pNext  = pi.pNext;
				pi.pNext  = &pf;
				fenced    = true;
			}
		}
	}
	const VkPresentTimeGOOGLE gt = {
		.presentID = (uint32_t)present_id,
	};
	VkPresentTimesInfoGOOGLE gti = {
		.sType = VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE,
		.swapchainCount = 1,
		.pTimes = &gt,
	};
	bool google = false;
	if (VK(a)->google_timing && stamping && !VK(a)->surfaceless) {
		google_take(a);
		gti.pNext = pi.pNext;
		pi.pNext = &gti;
		google = true;
	}
	/* What changed since the last present, where it is known and is not
	 * the whole image: the rest of this image is what the last present
	 * showed, since every recording draws all of it. None at all is a
	 * frame that resubmits or whose change was nothing, sent as the whole
	 * image, which is what a present without regions says. */
	VkRectLayerKHR regions[SCAN_DMG_MAX];
	uint32_t n_regions = 0;
	if (VK(a)->incremental && !VK(a)->surfaceless && VK(a)->pres_clean)
		for (uint32_t i = 0; i < VK(a)->pres_dmg_n; i++) {
			const VkRect2D *d = &VK(a)->pres_dmg[i];
			const int64_t x0 = d->offset.x < 0 ? 0 : d->offset.x;
			const int64_t y0 = d->offset.y < 0 ? 0 : d->offset.y;
			int64_t x1 = (int64_t)d->offset.x + d->extent.width;
			int64_t y1 = (int64_t)d->offset.y + d->extent.height;
			x1 = x1 > a->extent.w ? a->extent.w : x1;
			y1 = y1 > a->extent.h ? a->extent.h : y1;
			if (x1 > x0 && y1 > y0)
				regions[n_regions++] = (VkRectLayerKHR){
					{ (int32_t)x0, (int32_t)y0 },
					{ (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) },
					0
				};
		}
	const VkPresentRegionKHR region = { n_regions, regions };
	VkPresentRegionsKHR pregs = {
		.sType = VK_STRUCTURE_TYPE_PRESENT_REGIONS_KHR,
		.swapchainCount = 1,
		.pRegions = &region,
	};
	if (n_regions) {
		pregs.pNext = pi.pNext;
		pi.pNext    = &pregs;
	}
	/* Counted afresh from this present: a refused one leaves the image's
	 * next present unknown. */
	VK(a)->pres_dmg_n = 0;
	VK(a)->pres_clean = false;
	double t_present = now_seconds();
	app_frame_mark(a, FRAME_MARK_PRESENT);
	/* What this frame cost -- recording and submitting -- which the late-latch
	 * cap leaves room for (see late_latch_feedback). Measured from the far
	 * side of the device waits, never from App::latch_time: FIFO blocks in the
	 * acquire, and charging that wait to the frame drives the cap negative. */
	a->late_cost = a->late_cost > 0.0
				 ? a->late_cost * 0.9 + (t_present - t_cost) * 0.1
				 : t_present - t_cost;

	/* The rest of the span from t_rec is the submit, the present fence's wait
	 * with it: subtracted rather than timed, so the loop's phases still add
	 * up to the turn. */
	if (a->timing)
		a->fc_submit = (t_present - t_rec) - a->fc_record;

	/* Nothing to present where the window is the renderer's own images: the
	 * readback below is the present (RendererState::surfaceless). */
	VkResult pr = VK(a)->surfaceless ? VK_SUCCESS : vk_queue_present(a, &pi);
	if (fenced) {
		if (pr == VK_SUCCESS || pr == VK_SUBOPTIMAL_KHR) {
			VK(a)->sc_present_fence      = VK(a)->present_fence_of[frame];
			VK(a)->sc_present_fence_slot = (int)frame;
		} else {
			VK(a)->present_fence_stale[frame] = true;
			/* The slot this one was waited and reset for will not
			 * signal it: it is no longer the swapchain's word. */
			if (VK(a)->sc_present_fence_slot == (int)frame) {
				VK(a)->sc_present_fence      = VK_NULL_HANDLE;
				VK(a)->sc_present_fence_slot = -1;
			}
		}
	}
	a->present_calls++;
	if (VK(a)->present_copy && (pr == VK_SUCCESS || pr == VK_SUBOPTIMAL_KHR)) {
		vk_handover_stamps(a);
		present_copied(a, frame, img);
		vk_handover_tick(a);
	}
	/* What the copy path's present was: the fence wait and the copy are work
	 * the hold cannot spend, and only the flip's wait for the vblank -- which
	 * the backend measures into present_idle -- is the display blocking. The
	 * rest goes to the device's block, so the late latch sizes its hold
	 * against the display and not against its own copy. */
	double copy_work = 0.0;
	if (VK(a)->present_copy) {
		const double spent = now_seconds() - t_present;
		const double idle  = a->present_idle > 0.0 ? a->present_idle : 0.0;
		copy_work          = spent > idle ? spent - idle : 0.0;
	}
	const double t_presented = now_seconds();
	app_frame_mark(a, FRAME_MARK_PRESENTED);
	if (a->timing)
		a->fc_present = t_presented - t_present;
	/* SUBOPTIMAL counts: the image was presented, it is only the swapchain that
	 * wants rebuilding. This gates the late-latch probe, which must not stall
	 * for as long as a compositor keeps saying so. */
	if (pr == VK_SUCCESS || pr == VK_SUBOPTIMAL_KHR) {
		VK(a)->pres_clean = VK(a)->incremental && !VK(a)->surfaceless;
		if (timed)
			VK(a)->timing_owed++;
		if (timed || google)
			app_present_numbered(a, a->presents, (uint32_t)present_id,
								 t_present);
		a->presents++;
		if (VK(a)->present_wait) {
			if (!VK(a)->hold_first)
				VK(a)->hold_first = present_id;
			VK(a)->hold_last = present_id;
		}
		/* Both halves of the throttle, added: which call a driver blocks in is
		 * the driver's business (Mesa's FIFO waits in the acquire). Not on a
		 * software device, whose present waits for the rasteriser: measured
		 * on lavapipe, 33 ms of it that no hold made shorter. */
		if (!VK(a)->phys_software) {
			const double presented = t_presented - t_present;
			a->present_block       = acq_block +
							   (presented > copy_work ? presented - copy_work
													  : 0.0);
			a->device_block += copy_work;
			a->device_copy = copy_work;
		}
	}
	/* A configure the window server must see answered only once its frame
	 * is shown: Mesa's X11 present hands the image to a thread of its own,
	 * so vkQueuePresentKHR returns before the server has it, and the
	 * counter the flush below sets would reach the manager first -- which
	 * then shows the new size with the old frame, the artifact the
	 * handshake exists to prevent. Waited for on the frame that acks and no
	 * other, by the waiter above, or here where there is none. */
	if (cfg_pending && BACKEND(a)->ack_when_shown && VK(a)->present_wait &&
		!VK(a)->surfaceless && (pr == VK_SUCCESS || pr == VK_SUBOPTIMAL_KHR) &&
		!shown_hand_over(a, present_id))
		(void)VK(a)->wait_for_present(VK(a)->device, VK(a)->swapchain,
									  present_id, ACK_SHOWN_WAIT_NS);

	/* Get the commit -- and with it the ack and the frame request -- onto the
	 * wire now. The main thread flushes too, but it may already be parked in
	 * epoll_wait(), and a frame callback whose request never left this process
	 * is one the resize path would wait out in full. */
	BACKEND(a)->flush(a);

	/* The acquire has already cleared swap_fresh, so this is the
	 * driver's answer and not a second count of the fault. */
	scale_check(a, pr);
	if (pr == VK_ERROR_OUT_OF_DATE_KHR) {
		a->resized = VK(a)->swap_spent = true;
		app_frame_take_back(a);  /* refused, or shown regardless */
	} else if (pr == VK_SUBOPTIMAL_KHR) {
		/* presented anyway, so the request stands */
		a->resized = VK(a)->swap_spent = true;
	} else if (pr != VK_SUCCESS) {
		/* Anything else is a present that did not commit, so the frame request
		 * just made is never answered and must be cancelled -- else the loop
		 * waits it out, reads the timeout as "not on screen" and skips the
		 * frame that would have delivered it. The memory errors take this
		 * branch with the losses for that reason. The image stays acquired
		 * and `render_done[img]` may be left signalled, so the swapchain is
		 * replaced as a bailed frame's is (frame_bail()), which hands every
		 * image back with it. */
		a->resized = VK(a)->swap_spent = true;
		if (!vk_lost(a, pr)) {
			/* Recorded, not propagated: the frame *was* submitted. A loss is
			 * announced by the recovery already. Bound rather than cast:
			 * fnl_vk_result() is warn_unused_result. */
			const FnlResult prc = VKR(pr);
			(void)prc;
		}
		app_frame_take_back(a);
	}
}

/* How many swapchains in a row, each made at the surface's own extent, may
 * be out of date at their first acquire before the window is nudged. On
 * NVIDIA's X11 swapchain a run, once begun, never ends by itself; the
 * longest run that did end, over 140 rounds of tools/probe/wsidrag.c, was
 * three. At the testbed's 50 rebuilds a second eight is a sixth of one. */
#define SWAP_STALE_RUN 8

/* One acquire's verdict on the live swapchain, out of date or not. A run
 * of SWAP_STALE_RUN asks the pump to nudge the window's size (DESIGN *X11:
 * xcb, not Xlib*): nothing on this side frees it, and a new size from the
 * server does. Asked again at each further run, said once a run. */
static void swap_stale_note(App *a, bool out_of_date)
{
	const bool counts = out_of_date && VK(a)->swap_fresh && VK(a)->swap_agreed;
	VK(a)->swap_fresh = false;
	if (!out_of_date)
		VK(a)->swap_nudged = false;
	VK(a)->swap_stale_run = counts ? VK(a)->swap_stale_run + 1 : 0;
	if (VK(a)->swap_stale_run < SWAP_STALE_RUN && !FNL_FAULT("stale-swapchain"))
		return;
	if (!VK(a)->swap_nudged)
		fnl_log(FNL_LOG_WARN,
				"every swapchain at the window's own size is "
				"out of date at once (%d in a row); the window's size is "
				"nudged",
				VK(a)->swap_stale_run);
	VK(a)->swap_nudged = true;
	VK(a)->swap_stale_run = 0;
	app_request_size_nudge(a);
}

/* Returns true iff a frame was submitted to the queue; the retired-swapchain
 * countdown advances only on that. Every early return is false, which is why
 * the checked calls use VK_TRY_FALSE (see vk_internal.h) and never VK_TRY. */
bool draw_frame(App *a, uint32_t frame, const FnlDrawState *ds,
				uint32_t cfg_serial, bool cfg_pending)
{
	/* The near side of the two waits below, for --frame-times: between them
	 * they are where the GPU's own frame time shows up. */
	const double t_enter = a->timing ? now_seconds() : 0.0;

	/* No measurement until this frame reaches a present, so an early return
	 * cannot hand the frame policy an earlier turn's block. */
	a->present_block = -1.0;
	a->present_untimed = VK(a)->phys_software;

	/* The half of the offscreen target this frame's antialiasing wants, built
	 * the first time a frame wants it. Here because this is the first point
	 * that has the mode and the target together, on the thread that owns
	 * both, and ahead of the record decision because whatever is cached was
	 * recorded without it. With no target the scene is drawn at the window's
	 * own resolution, and no mode with it. */
	if (!scene_offscreen(a, ds))
		app_aa_refused(a, ds->aa);
	else if (scene_ensure_aa(a, ds->aa == FNL_AA_MSAA,
							 ds->aa == FNL_AA_MLAA && !scene_mlaa_direct(a, ds),
							 ds->aa == FNL_AA_TAAU))
		a->record_gen++;

	/* Was the GPU far enough ahead that this frame will not wait for it? This
	 * slot's own fence, the one the wait below blocks on -- never the previous
	 * slot's, which holds the frame submitted moments ago and so answers no
	 * whatever the device is doing. Read before the wait. */
	if (a->timing && VK(a)->in_flight[frame] != VK_NULL_HANDLE &&
		vkGetFenceStatus(VK(a)->device, VK(a)->in_flight[frame]) == VK_SUCCESS)
		a->fc_idle++;

	const double t_fence = now_seconds();
	/* Checked: with an infinite timeout all this wait can report is
	 * VK_ERROR_DEVICE_LOST, which the caller needs to hear. */
	VkResult wr = vkWaitForFences(VK(a)->device, 1, &VK(a)->in_flight[frame],
								  VK_TRUE, UINT64_MAX);
	if (vk_lost(a, wr))
		return false;
	if (wr != VK_SUCCESS)
		frame_skip(a, frame);
	VK_TRY_FALSE(wr);
	if (VK(a)->slot_serial[frame] > VK(a)->done_serial)
		VK(a)->done_serial = VK(a)->slot_serial[frame];

	/* Unconditional, unlike t_enter: under FIFO this acquire is where the CPU
	 * sits out the display, and how long is what late latching goes on where
	 * the window server invites nothing (see App::present_block). The fence
	 * wait above is deliberately outside it -- that is the GPU being behind,
	 * not spare time. */
	const double t_acq = now_seconds();
	a->device_block = t_acq - t_fence;

	uint32_t img;
	const uint64_t acquire_timeout =
		BACKEND(a)->is_output && !VK(a)->present_copy
			? ACQUIRE_TIMEOUT_DISPLAY_NS
			: ACQUIRE_TIMEOUT_NS;
	/* The renderer's own images are taken in turn; frame_record() waits for
	 * the frame that last used one before it is drawn again. */
	VkResult r = VK_SUCCESS;
	if (VK(a)->surfaceless) {
		img = VK(a)->own_next;
		VK(a)->own_next = (img + 1) % VK(a)->image_count;
	} else {
		r = vkAcquireNextImageKHR(VK(a)->device, VK(a)->swapchain,
								  acquire_timeout, VK(a)->img_available[frame],
								  VK_NULL_HANDLE, &img);
	}
	if (vk_lost(a, r))
		return false;
	/* Timed out with no image available: img_available[frame] is left
	 * unsignalled (the spec guarantees this), and the bail lets the loop
	 * re-check quit. */
	if (r == VK_TIMEOUT || r == VK_NOT_READY) {
		frame_skip(a, frame);
		return false;
	}
	/* Before swap_stale_note(), which clears swap_fresh. */
	scale_check(a, r);
	if (r == VK_ERROR_OUT_OF_DATE_KHR) {
		swap_stale_note(a, true);
		a->resized = VK(a)->swap_spent = true;
		frame_skip(a, frame);
		return false;
	}
	/* Suboptimal still hands over an image, so this frame goes ahead and the
	 * rebuild is left to the next. Acted on here as well as at the present: a
	 * driver may say so only on acquire. */
	if (r == VK_SUBOPTIMAL_KHR)
		a->resized = VK(a)->swap_spent = true;
	else if (r != VK_SUCCESS) {
		frame_skip(a, frame);
		VK_TRY_FALSE(r);
	}
	swap_stale_note(a, false);

	/* An image is in hand, so from here every failure hands the acquire's
	 * semaphore back through frame_bail(). */
	const double t_ready = now_seconds();
	/* What the acquire blocked for, to be added to the present's: a driver may
	 * throttle a FIFO swapchain in either call. */
	const double acq_block = t_ready - t_acq;
	if (a->timing)
		a->fc_wait = t_ready - t_enter;

	gpu_time_read(a, img);
	/* A frame asked to read itself back (App::snap_owed): recorded afresh
	 * with the copy in it, and marked stale again after, so the next
	 * recording drops it. The copy path's readback already has every
	 * frame. A surface whose images cannot be copied from gives none. */
	bool snap = a->snap_owed;
	/* The swapchain is 10-bit PQ under HDR and the buffer holds 8-bit rows,
	 * as the copy path's does: the veil is a fade through black. */
	if (snap &&
		(VK(a)->hdr || !VK(a)->snap_usage ||
		 (!VK(a)->present_copy && !ensure_snap_buf(a)))) {
		app_snapshot_decline(a);
		snap = false;
	}
	if (snap)
		a->record_gen++;
	/* A copy path that gave the direct copy up reads every frame back, into
	 * buffers its swapchain did not make (ensure_readback()). */
	if (VK(a)->present_copy && !VK(a)->scan_direct &&
		ensure_readback(a) < 0)
		return frame_bail(a, frame, false);
	double t_rec = t_ready;
	app_frame_mark(a, FRAME_MARK_REC);
	if (!frame_record(a, img, ds, t_ready, &t_rec) ||
		FNL_FAULT("frame-record"))
		return frame_bail(a, frame, false);
	/* The copy path written by the device: its copy is a command buffer of
	 * its own, after the image's, in the same submit. */
	VkCommandBuffer cbs[2] = { VK(a)->img_cmd[img], VK_NULL_HANDLE };
	VK(a)->scan_slot = SCAN_READ_BACK;
	if (VK(a)->present_copy && VK(a)->scan_direct) {
		cbs[1] = scan_record(a, frame, img);
		if (cbs[1] == VK_NULL_HANDLE)
			return frame_bail(a, frame, false);
	}
	VK(a)->images_in_flight[img] = VK(a)->in_flight[frame];
	VK(a)->img_serial[img] = VK(a)->slot_serial[frame] =
		++VK(a)->submit_serial;

	/* A reset that failed left the fence signalled: the bail resets it
	 * again and carries it, or, failing that too, submits without it and
	 * hands the frame to recovery. */
	VkResult fr = vkResetFences(VK(a)->device, 1, &VK(a)->in_flight[frame]);
	if (vk_lost(a, fr) || VKR(fr) < 0)
		return frame_bail(a, frame, false);

	VkPipelineStageFlags wait_stage =
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	/* Neither semaphore where nothing is acquired or presented
	 * (RendererState::surfaceless): the fence alone orders the readback. */
	const uint32_t sems = VK(a)->surfaceless ? 0u : 1u;
	VkSubmitInfo si = {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
		.waitSemaphoreCount = sems,
		.pWaitSemaphores = &VK(a)->img_available[frame],
		.pWaitDstStageMask = &wait_stage,
		.commandBufferCount = cbs[1] != VK_NULL_HANDLE ? 2u : 1u,
		.pCommandBuffers = cbs,
		.signalSemaphoreCount = sems,
		.pSignalSemaphores = &VK(a)->render_done[img],
	};
	/* Past the reset: the fence is unsignalled and this submit was the only
	 * thing that would have signalled it, so the bail has to. */
	VkResult sr = FNL_FAULT("frame-submit")
					  ? VK_ERROR_OUT_OF_HOST_MEMORY
					  : vk_queue_submit(a, 1, &si, VK(a)->in_flight[frame]);
	if (vk_lost(a, sr) || VKR(sr) < 0)
		return frame_bail(a, frame, true);
	/* The scanout buffer written holds this frame, and what changes from
	 * here is counted afresh. */
	if (VK(a)->scan_slot >= 0 && VK(a)->scan_slot < SCAN_SLOTS) {
		VK(a)->scan_clean[VK(a)->scan_slot] = true;
		VK(a)->scan_dmg_n[VK(a)->scan_slot] = 0;
		/* And an image there is out of UNDEFINED: a copy recorded and not
		 * submitted left it as it was (record_copy_out()'s `laid`). */
		VK(a)->scan_laid[VK(a)->scan_slot] = true;
	}
	/* Submitted, so what its copies leave is what the image will hold. */
	VK(a)->xfer_kept[img] = VK(a)->xfer_pend[img];
	VK(a)->ovl_hash[img]    = VK(a)->ovl_pend[img];
	VK(a)->ovl_hash_ok[img] = VK(a)->ovl_pend_ok[img];
	VK(a)->xfer_lost_n[img] = VK(a)->xfer_pend_lost_n[img];
	memcpy(VK(a)->xfer_lost[img], VK(a)->xfer_pend_lost[img],
		   sizeof VK(a)->xfer_lost[img]);
	VK(a)->ts_unread[img] = VK(a)->ts_pool != VK_NULL_HANDLE;
	if (VK(a)->ts_unread[img])
		VK(a)->ts_index[img] = app_gpu_timed(a);

	frame_present(a, frame, img, cfg_serial, cfg_pending, acq_block, t_rec);

	/* The snapshot, once the frame has run: the one stall a move costs
	 * here, and the recording marked stale so the next frame drops the
	 * copy. The copy path handed its pixels over in present_copied(). */
	if (snap) {
		if (!VK(a)->present_copy) {
			const VkResult sw =
				vkWaitForFences(VK(a)->device, 1, &VK(a)->in_flight[frame],
												VK_TRUE, UINT64_MAX);
			if (!vk_lost(a, sw) && sw == VK_SUCCESS)
				app_snapshot_set(a, VK(a)->snap_map[0], a->extent.w,
								 a->extent.h, (size_t)a->extent.w * 4u,
								 surface_bgra(a));
			else
				app_snapshot_decline(a);
		}
		a->record_gen++;
	}

	/* As a present that reported a loss would leave things: submitted, and
	 * the flag up for the loop's next lost(). */
	if (FNL_FAULT("device-lost"))
		a->device_lost = true;
	if (FNL_FAULT("surface-lost"))
		a->surface_lost = true;

	/* Submitted, whatever the present made of it, which is all the
	 * retired-swapchain countdown depends on. */
	return true;
}

/* One sample means FSAA is not running, whatever was asked for. */
int vk_max_samples(const App *a)
{
	return (int)scene_samples(a);
}

int vk_active_samples(const App *a, const FnlDrawState *ds)
{
	return scene_msaa(a, ds) ? (int)scene_samples(a) : 1;
}
