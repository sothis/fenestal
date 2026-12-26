/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The scene's offscreen target: the passes it is rendered and filtered in, the
 * fetch that puts it on the window, and the images behind them, which come and
 * go with the scene's resolution and with the antialiasing mode.
 *
 * The scene's own pipelines are the caller's, built against
 * fnl_vulkan_scene_layout(); what is built here is the frame's.
 */

#include "core/app.h"

#include "renderer/vulkan/vk_internal.h"

#include "fullscreen.vert.h"
#include "blit.frag.h"
#include "mlaa.frag.h"
#include "ssaa.frag.h"
#include "taau.frag.h"
#include "encode.frag.h"

/* The covering triangle's SPIR-V, for the pixel scene (pixels.c): the
 * generated array has external linkage, so it is defined in this one file. */
void vk_fullscreen_code(const uint32_t **code, size_t *bytes)
{
	*code  = fullscreen_vert_spv;
	*bytes = sizeof fullscreen_vert_spv;
}

/* ---- built once with the device ----------------------------------------- */

FnlResult create_scene_objects(App *a)
{
	/* The scene's pass twice -- single-sampled, writing the image the fetch
	 * reads, and at the device's sample count, resolving into it -- then
	 * MLAA's: no depth because a filter has no geometry, no clear because it
	 * writes every pixel. */
	const VkSampleCountFlagBits ms = scene_samples(a);
	const PassDesc scene = {
		.samples = VK_SAMPLE_COUNT_1_BIT,
		.format  = VK(a)->color_format,
		.depth_sampled = true,
		.depth   = true,
		.clear   = true,
		.sampled = true
	};
	const PassDesc scene_ms = {
		.samples = ms,
		.format  = VK(a)->color_format,
		.depth   = true,
		.clear   = true,
		.sampled = true
	};
	const PassDesc post = {
		.samples = VK_SAMPLE_COUNT_1_BIT,
		.format  = VK(a)->color_format,
		.sampled = true
	};
	/* The scene's pass with the depth store given up: a frame whose mode
	 * does not read the depth (MLAA, a pinned size) records into this one,
	 * and a transient depth nothing stores costs nothing. Every field but
	 * that one is the same, so the two are pipeline-compatible. */
	PassDesc scene_lazy      = scene;
	scene_lazy.depth_sampled = false;
	VK(a)->scene_pass      = make_render_pass(a, &scene);
	VK(a)->scene_pass_lazy = make_render_pass(a, &scene_lazy);
	if (ms != VK_SAMPLE_COUNT_1_BIT)
		VK(a)->scene_pass_ms = make_render_pass(a, &scene_ms);
	VK(a)->post_pass = make_render_pass(a, &post);
	/* The resolve's: the filter's pass with its depth written beside it. */
	PassDesc resolve = post;
	resolve.second   = TAAU_DEPTH_FORMAT;
	VK(a)->taau_pass = make_render_pass(a, &resolve);
	/* Before the pipelines, one of which is built against post_pass. The
	 * multisampled pass is the one that may be absent: without it the device
	 * simply has no FSAA. */
	if (VK(a)->scene_pass == VK_NULL_HANDLE ||
		VK(a)->scene_pass_lazy == VK_NULL_HANDLE ||
		VK(a)->post_pass == VK_NULL_HANDLE ||
		VK(a)->taau_pass == VK_NULL_HANDLE)
		return fnl_fail(FNL_ERR_SYSTEM,
						"the scene's render passes did not build");

	/* LINEAR is the filter every upscaled pixel goes through; NEAREST here
	 * would give a hard pixel grid. CLAMP_TO_EDGE so the outermost half-texel
	 * does not fetch past the image, and so MLAA's search does not wrap. */
	VkSamplerCreateInfo sci = {
		.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
		.magFilter = VK_FILTER_LINEAR,
		.minFilter = VK_FILTER_LINEAR,
		.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
		.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
	};
	VkSampler ss = VK_NULL_HANDLE;
	VK_TRY(vkCreateSampler(VK(a)->device, &sci, NULL, &ss));
	VK(a)->scene_sampler = ss;

	/* The TAAU resolve reads one depth texel, and depth formats are not
	 * required to filter linearly: sampling one through scene_sampler is
	 * invalid wherever SAMPLED_IMAGE_FILTER_LINEAR is not advertised for
	 * the format, and undefined there. */
	sci.magFilter = VK_FILTER_NEAREST;
	sci.minFilter = VK_FILTER_NEAREST;
	/* Made aside and taken on success, as every handle here is: a driver
	 * may leave anything in the out parameter of a refused create. */
	VkSampler ds = VK_NULL_HANDLE;
	VK_TRY(vkCreateSampler(VK(a)->device, &sci, NULL, &ds));
	VK(a)->depth_sampler = ds;

	VkDescriptorSetLayoutBinding b = {
		.binding = 0,
		.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		.descriptorCount = 1,
		.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
	};
	VkDescriptorSetLayoutCreateInfo dlci = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.bindingCount = 1,
		.pBindings    = &b,
	};
	VkDescriptorSetLayout bsl = VK_NULL_HANDLE;
	VK_TRY(vkCreateDescriptorSetLayout(VK(a)->device, &dlci, NULL, &bsl));
	VK(a)->blit_set_layout = bsl;

	/* TAAU's resolve reads four images through one set: the scene this frame
	 * drew, the history it is mixed with, and the depth of each. Its own
	 * layout rather than the fetch's, because the fetch has one sampler and
	 * no push range, and both of those would be a change to every pipeline
	 * that binds it. */
	VkDescriptorSetLayoutBinding tb[4] = {
		{ .binding         = 0,
		  .descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		  .descriptorCount = 1,
		  .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT },
		{ .binding         = 1,
		  .descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		  .descriptorCount = 1,
		  .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT },
		/* The scene's depth, which the resolve compares the history
		 * against and writes to an image beside its own. */
		{ .binding         = 2,
		  .descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		  .descriptorCount = 1,
		  .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT },
		/* The depth the history's frame compared against. */
		{ .binding         = 3,
		  .descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		  .descriptorCount = 1,
		  .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT },
	};
	VkDescriptorSetLayoutCreateInfo tdlci = {
		.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.bindingCount = 4,
		.pBindings    = tb,
	};
	VkDescriptorSetLayout tsl = VK_NULL_HANDLE;
	VK_TRY(vkCreateDescriptorSetLayout(VK(a)->device, &tdlci, NULL, &tsl));
	VK(a)->taau_set_layout = tsl;

	/* Eight sets for the life of the device: the fetch's six -- the scene's,
	 * MLAA's input, the cover's, the supersample resolve's, and one a frame
	 * slot reading TAAU's resolve -- and the resolve's own one a frame slot,
	 * each pointed at its image when that image is built (see write_scene_set
	 * and write_taau_sets) and chosen between at record time, so toggling a
	 * mode never rewrites a descriptor a command buffer in flight names. The
	 * cover is the frame read back before a move. Fourteen descriptors: the
	 * resolve's sets hold four apiece. */
	/* HDR adds the encode's one a swapchain image (OVERLAY_MAX_IMAGES at
	 * most), each a set of one sampler. */
	const uint32_t extra = VK(a)->hdr ? OVERLAY_MAX_IMAGES : 0;
	VkDescriptorPoolSize ps        = { .type =
										   VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
									   .descriptorCount = 14 + extra };
	VkDescriptorPoolCreateInfo pci = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.maxSets       = 8 + extra,
		.poolSizeCount = 1,
		.pPoolSizes    = &ps,
	};
	VkDescriptorPool bp = VK_NULL_HANDLE;
	VK_TRY(vkCreateDescriptorPool(VK(a)->device, &pci, NULL, &bp));
	VK(a)->blit_pool = bp;

	VkDescriptorSetLayout set_layouts[8] = {
		VK(a)->blit_set_layout, VK(a)->blit_set_layout, VK(a)->blit_set_layout,
		VK(a)->blit_set_layout, VK(a)->blit_set_layout, VK(a)->blit_set_layout,
		VK(a)->taau_set_layout, VK(a)->taau_set_layout,
	};
	VkDescriptorSet sets[8] = {
		VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE,
		VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE
	};
	VkDescriptorSetAllocateInfo dai = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.descriptorPool = VK(a)->blit_pool,
		.descriptorSetCount = 8,
		.pSetLayouts        = set_layouts,
	};
	VK_TRY(vkAllocateDescriptorSets(VK(a)->device, &dai, sets));
	VK(a)->blit_set_scene  = sets[0];
	VK(a)->blit_set_mlaa   = sets[1];
	VK(a)->blit_set_cover  = sets[2];
	VK(a)->blit_set_ss     = sets[3];
	VK(a)->blit_set_taau[0] = sets[4];
	VK(a)->blit_set_taau[1] = sets[5];
	VK(a)->taau_set[0]     = sets[6];
	VK(a)->taau_set[1]     = sets[7];

	/* One for each image the encode may read, pointed at it when the
	 * swapchain's images are made (write_encode_sets). */
	if (VK(a)->hdr) {
		VkDescriptorSetLayout el[OVERLAY_MAX_IMAGES];
		for (int i = 0; i < OVERLAY_MAX_IMAGES; i++)
			el[i] = VK(a)->blit_set_layout;
		VkDescriptorSetAllocateInfo eai = {
			.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
			.descriptorPool     = VK(a)->blit_pool,
			.descriptorSetCount = OVERLAY_MAX_IMAGES,
			.pSetLayouts        = el,
		};
		VkDescriptorSet esets[OVERLAY_MAX_IMAGES];
		VK_TRY(vkAllocateDescriptorSets(VK(a)->device, &eai, esets));
		for (int i = 0; i < OVERLAY_MAX_IMAGES; i++)
			VK(a)->encode_set[i] = esets[i];
	}

	VkPipelineLayoutCreateInfo blci = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
		.setLayoutCount = 1,
		.pSetLayouts    = &VK(a)->blit_set_layout
	};
	VkPipelineLayout bl = VK_NULL_HANDLE;
	VK_TRY(vkCreatePipelineLayout(VK(a)->device, &blci, NULL, &bl));
	VK(a)->blit_layout = bl;

	/* The resolve's own: its four samplers, and the push block it is told the
	 * frame's offset and its history's weight through -- the fetch's layout
	 * has no push range at all, which is why it cannot be the one. */
	VkPushConstantRange pr = {
		.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
		.offset     = 0,
		.size       = sizeof(TaauPush),
	};
	VkPipelineLayoutCreateInfo tlci = {
		.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
		.setLayoutCount         = 1,
		.pSetLayouts            = &VK(a)->taau_set_layout,
		.pushConstantRangeCount = 1,
		.pPushConstantRanges    = &pr,
	};
	VkPipelineLayout tl = VK_NULL_HANDLE;
	VK_TRY(vkCreatePipelineLayout(VK(a)->device, &tlci, NULL, &tl));
	VK(a)->taau_layout = tl;

	/* The supersample resolve's: the fetch's one-sampler set layout and a
	 * push block naming the destination's extent, which the shader needs
	 * beside the source's to work out the filter footprint. */
	VkPushConstantRange spr = {
		.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
		.offset     = 0,
		.size       = sizeof(SsaaPush),
	};
	VkPipelineLayoutCreateInfo slci = {
		.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
		.setLayoutCount         = 1,
		.pSetLayouts            = &VK(a)->blit_set_layout,
		.pushConstantRangeCount = 1,
		.pPushConstantRanges    = &spr,
	};
	VkPipelineLayout sl = VK_NULL_HANDLE;
	VK_TRY(vkCreatePipelineLayout(VK(a)->device, &slci, NULL, &sl));
	VK(a)->ssaa_layout = sl;

	VkShaderModule vert =
		make_shader(a, fullscreen_vert_spv, sizeof fullscreen_vert_spv);
	VkShaderModule blit = make_shader(a, blit_frag_spv, sizeof blit_frag_spv);
	VkShaderModule mlaa = make_shader(a, mlaa_frag_spv, sizeof mlaa_frag_spv);
	VkShaderModule ssaa = make_shader(a, ssaa_frag_spv, sizeof ssaa_frag_spv);
	VkShaderModule taau = make_shader(a, taau_frag_spv, sizeof taau_frag_spv);
	VkShaderModule enc  = VK(a)->hdr
							 ? make_shader(a, encode_frag_spv,
										   sizeof encode_frag_spv)
							 : VK_NULL_HANDLE;

	/* The fetch, and the filter twice: for the pass that writes its own
	 * image, and for the window's, where it runs when the scene is already
	 * the size it lands at. None of them blends. */
	make_overlay_pipeline(a, &VK(a)->blit_pipeline, "fetch", VK(a)->render_pass,
						  vert, blit, VK(a)->blit_layout, 0, NULL, 0,
						  OVERLAY_BLEND_NONE);
	make_overlay_pipeline(a, &VK(a)->mlaa_pipeline, "MLAA", VK(a)->post_pass,
						  vert, mlaa, VK(a)->blit_layout, 0, NULL, 0,
						  OVERLAY_BLEND_NONE);
	make_overlay_pipeline(a, &VK(a)->mlaa_win_pipeline, "window's MLAA",
						  VK(a)->render_pass, vert, mlaa, VK(a)->blit_layout, 0,
						  NULL, 0, OVERLAY_BLEND_NONE);
	/* The supersample resolve, twice likewise: it reads the render grid's
	 * image and writes the base scene image in one draw, or the window's. */
	make_overlay_pipeline(a, &VK(a)->ssaa_pipeline, "SSAA", VK(a)->post_pass,
						  vert, ssaa, VK(a)->ssaa_layout, 0, NULL, 0,
						  OVERLAY_BLEND_NONE);
	make_overlay_pipeline(a, &VK(a)->ssaa_win_pipeline, "window's SSAA",
						  VK(a)->render_pass, vert, ssaa, VK(a)->ssaa_layout, 0,
						  NULL, 0, OVERLAY_BLEND_NONE);
	/* The resolve, against the filter's pass with a second attachment: it
	 * writes every pixel of its colour and its depth and reads four images,
	 * so it needs neither a clear nor a depth attachment. */
	make_post_pipeline(a, &VK(a)->taau_pipeline, "TAAU", VK(a)->taau_pass,
					   vert, taau, VK(a)->taau_layout, 2);
	/* The cover: the fetch's shaders once more, blended by a constant, for
	 * the frame read back before a move over the first frames after it
	 * (vk_overlay_cover()). */
	make_overlay_pipeline(a, &VK(a)->cover_pipeline, "cover",
						  VK(a)->render_pass, vert, blit, VK(a)->blit_layout, 0,
						  NULL, 0, OVERLAY_BLEND_CONSTANT);
	/* Under HDR, the pass that takes the window's linear image into the PQ
	 * swapchain: the fetch's triangle and one sampler, with BT.2020's
	 * matrix and ST 2084 constants of the shader. */
	if (VK(a)->hdr)
		make_overlay_pipeline(a, &VK(a)->encode_pipeline, "PQ encode",
							  VK(a)->encode_pass, vert, enc, VK(a)->blit_layout,
							  0, NULL, 0, OVERLAY_BLEND_NONE);
	return FNL_OK;
}

/* ---- the images ---------------------------------------------------------- */

/* Point one of the fetch's sets at the image it reads. No drain of its own:
 * a set is bound only while its image exists, and an image is replaced only
 * after the queue has drained -- scene_set_size()'s drain for the scene's
 * and MLAA's, cover_upload()'s own for the cover's -- so no executing
 * command buffer names the set; recorded ones are re-recorded, since the
 * size or mode they were recorded for has changed. */
static void write_scene_set(App *a, VkDescriptorSet set, VkImageView view)
{
	VkDescriptorImageInfo ii = {
		.sampler = VK(a)->scene_sampler,
		.imageView = view,
		.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
	};
	VkWriteDescriptorSet wd = {
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.dstSet          = set,
		.dstBinding      = 0,
		.descriptorCount = 1,
		.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		.pImageInfo = &ii,
	};
	vkUpdateDescriptorSets(VK(a)->device, 1, &wd, 0, NULL);
}

static void destroy_scene_ms(App *a)
{
	vkDestroyFramebuffer(VK(a)->device, VK(a)->scene_ms_fb, NULL);
	VK(a)->scene_ms_fb = VK_NULL_HANDLE;
	destroy_target_image(a, &VK(a)->scene_ms_depth);
	destroy_target_image(a, &VK(a)->scene_ms);
}

/* The multisampled pair and the framebuffer that resolves it into the scene
 * image -- or, under supersampling, into the render grid's image, which the
 * SSAA pass then filters down. Neither image is stored, so both ask for
 * transient memory. False leaves a part-built set for the caller to destroy. */
static bool create_scene_ms(App *a)
{
	const uint32_t w = (uint32_t)a->scene_extent.w;
	const uint32_t h = (uint32_t)a->scene_extent.h;
	const VkSampleCountFlagBits ms = scene_samples(a);
	const VkImageView resolve = scene_supersampled(a) ? VK(a)->ss.view
													  : VK(a)->scene.view;

	if (FNL_FAULT("scene-ms") ||
		!create_target_image(a, w, h, VK(a)->color_format, ms,
							 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, true,
							 &VK(a)->scene_ms) ||
		!create_target_image(a, w, h, VK(a)->depth_format, ms,
							 VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, true,
							 &VK(a)->scene_ms_depth))
		return false;

	VkImageView att[3] = { VK(a)->scene_ms.view, VK(a)->scene_ms_depth.view,
						   resolve };
	return make_framebuffer(a, VK(a)->scene_pass_ms, 3, att, w, h,
							&VK(a)->scene_ms_fb) == VK_SUCCESS;
}

static void destroy_scene_mlaa(App *a)
{
	vkDestroyFramebuffer(VK(a)->device, VK(a)->mlaa_fb, NULL);
	VK(a)->mlaa_fb = VK_NULL_HANDLE;
	destroy_target_image(a, &VK(a)->mlaa);
}

/* The image MLAA writes when the scene is filtered and then scaled, with its
 * framebuffer and the set the fetch reads it through. */
static bool create_scene_mlaa(App *a)
{
	const uint32_t w = (uint32_t)a->scene_base.w;
	const uint32_t h = (uint32_t)a->scene_base.h;

	if (FNL_FAULT("scene-mlaa") ||
		!create_target_image(
			a, w, h, VK(a)->color_format, VK_SAMPLE_COUNT_1_BIT,
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
			false, &VK(a)->mlaa))
		return false;
	if (make_framebuffer(a, VK(a)->post_pass, 1, &VK(a)->mlaa.view, w, h,
						 &VK(a)->mlaa_fb) != VK_SUCCESS)
		return false;
	write_scene_set(a, VK(a)->blit_set_mlaa, VK(a)->mlaa.view);
	return true;
}

/* The two sets the resolve reads through, one per frame slot: the scene this
 * frame draws and the image of the slot before it. Written once when the images are
 * built and never while they live -- a set a command buffer in flight names is
 * not rewritten. The sets are left naming views that are gone only until the
 * target is built again, and no recording that named them is submitted in
 * between, the size or mode it was recorded for having changed.
 *
 * Pointing binding 1 at the scene is the set for a slot whose history has not
 * been written yet; the pass weighs the history at nought until it has, so
 * what that binding holds is only ever read into a value that is thrown
 * away. */
static void write_taau_sets(App *a)
{
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		/* The other slot's image: the frame before this slot's. */
		const VkImageView view = VK(a)->taau_hist[i ^ 1].view != VK_NULL_HANDLE
									 ? VK(a)->taau_hist[i ^ 1].view
									 : VK(a)->scene.view;
		/* Where the depth is not -- under supersampling, whose resolve
		 * compares none, or on a device that refused it, which is refused
		 * the mode as well (scene_ensure_aa()) -- the colour image stands
		 * in, for a descriptor that names something. */
		const bool have_depth = VK(a)->scene_depth_resident;
		/* The other slot's depth, beside its colour: the scene stands in
		 * where its colour does, read at weight nought. */
		const VkImageView dview =
			VK(a)->taau_depth[i ^ 1].view != VK_NULL_HANDLE
				? VK(a)->taau_depth[i ^ 1].view
				: VK(a)->scene.view;
		VkDescriptorImageInfo ii[4] = {
			{ .sampler     = VK(a)->scene_sampler,
			  .imageView   = VK(a)->scene.view,
			  .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
			{ .sampler     = VK(a)->scene_sampler,
			  .imageView   = view,
			  .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
			{ .sampler   = have_depth ? VK(a)->depth_sampler
									  : VK(a)->scene_sampler,
			  .imageView = have_depth ? VK(a)->scene_depth.view
								: VK(a)->scene.view,
			  .imageLayout = have_depth
						  ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
						  : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
			{ .sampler     = VK(a)->scene_sampler,
			  .imageView   = dview,
			  .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
		};
		VkWriteDescriptorSet wd = {
			.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
			.dstSet          = VK(a)->taau_set[i],
			.dstBinding      = 0,
			.descriptorCount = 4,
			.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.pImageInfo      = ii,
		};
		vkUpdateDescriptorSets(VK(a)->device, 1, &wd, 0, NULL);
	}
}

static void destroy_scene_taau(App *a)
{
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		vkDestroyFramebuffer(VK(a)->device, VK(a)->taau_fb[i], NULL);
		VK(a)->taau_fb[i] = VK_NULL_HANDLE;
		destroy_target_image(a, &VK(a)->taau_hist[i]);
		destroy_target_image(a, &VK(a)->taau_depth[i]);
		VK(a)->taau_hist_ok[i] = false;
	}
}

/* A history is read at the top of the resolve, before anything has written it,
 * so it is put in the layout that read declares at birth rather than left
 * UNDEFINED: what it holds is nothing until the first pass has written it --
 * which the shader weighs at nought -- but the layout is the API's to check. */
static bool taau_history_ready(App *a)
{
	const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0,
											1 };
	/* The colours, then the depths beside them. */
	VkImageMemoryBarrier b[2 * MAX_FRAMES_IN_FLIGHT];

	for (int i = 0; i < 2 * MAX_FRAMES_IN_FLIGHT; i++) {
		const int s = i % MAX_FRAMES_IN_FLIGHT;
		const VkImageMemoryBarrier barrier = {
			.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
			.oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED,
			.newLayout           = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
			.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.image               = i < MAX_FRAMES_IN_FLIGHT
									   ? VK(a)->taau_hist[s].image
									   : VK(a)->taau_depth[s].image,
			.subresourceRange    = range,
			.srcAccessMask       = 0,
			.dstAccessMask       = VK_ACCESS_SHADER_READ_BIT,
		};
		b[i] = barrier;
	}
	VkCommandBuffer cb = begin_oneshot(a);
	if (cb == VK_NULL_HANDLE)
		return false;
	vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
						 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0,
						 NULL, 2 * MAX_FRAMES_IN_FLIGHT, b);
	/* Submitted and not waited on: the frame that reads the histories is
	 * submitted after this on the same queue, and the barrier's second scope
	 * covers it, so a drain here -- once a resize step -- buys nothing. The
	 * command buffer is let go on the upload countdown. */
	if (end_oneshot_nowait(a, cb) < 0) {
		vkFreeCommandBuffers(VK(a)->device, VK(a)->cmd_pool, 1, &cb);
		return false;
	}
	vk_oneshot_keep(a, cb);
	return true;
}

/* What the resolve writes and what it mixes in: one image a frame slot and
 * its depth beside it, each written by its slot's pass and read as the next
 * slot's history, and the colour by the fetch. */
static bool create_scene_taau(App *a)
{
	const uint32_t w   = (uint32_t)a->scene_base.w;
	const uint32_t h   = (uint32_t)a->scene_base.h;
	const VkFormat fmt = VK(a)->color_format;

	if (FNL_FAULT("scene-taau"))
		return false;
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		if (!create_target_image(a, w, h, fmt, VK_SAMPLE_COUNT_1_BIT,
								 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
									 VK_IMAGE_USAGE_SAMPLED_BIT,
								 false, &VK(a)->taau_hist[i]) ||
			!create_target_image(a, w, h, TAAU_DEPTH_FORMAT,
								 VK_SAMPLE_COUNT_1_BIT,
								 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
									 VK_IMAGE_USAGE_SAMPLED_BIT,
								 false, &VK(a)->taau_depth[i]))
			return false;
		const VkImageView views[2] = { VK(a)->taau_hist[i].view,
									   VK(a)->taau_depth[i].view };
		if (make_framebuffer(a, VK(a)->taau_pass, 2, views, w, h,
							 &VK(a)->taau_fb[i]) != VK_SUCCESS)
			return false;
	}
	if (!taau_history_ready(a))
		return false;
	write_taau_sets(a);
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
		write_scene_set(a, VK(a)->blit_set_taau[i], VK(a)->taau_hist[i].view);
	return true;
}

/* Only what a mode asks for, and only once it does (DESIGN *Antialiasing* has
 * the sizes). Building needs no drain -- nothing recorded names an object that
 * did not exist -- so it runs in the frame that first wants one; destroying
 * does, so what is built stays until scene_set_size() replaces the target.
 *
 * A refusal costs the mode and nothing else, since the predicates in frame.c
 * ask the framebuffers. It is remembered, so a device with no room is asked
 * once per target rather than once per frame. */
static void scene_depth_make_resident(App *a);
static void destroy_scene_target(App *a);

bool scene_ensure_aa(App *a, bool want_ms, bool want_mlaa, bool want_taau)
{
	bool built = false;

	if (VK(a)->scene.image == VK_NULL_HANDLE)
		return false;

	if (want_ms && VK(a)->scene_pass_ms != VK_NULL_HANDLE &&
		VK(a)->scene_ms_fb == VK_NULL_HANDLE && !VK(a)->scene_ms_refused) {
		if (create_scene_ms(a)) {
			built = true;
		} else {
			destroy_scene_ms(a);
			VK(a)->scene_ms_refused = true;
			fnl_log(FNL_LOG_WARN,
					"no room for a %dx%d %dx multisampled scene target; "
					"FSAA is off at this size",
					a->scene_extent.w, a->scene_extent.h,
					(int)scene_samples(a));
		}
	}
	if (want_mlaa && VK(a)->mlaa_fb == VK_NULL_HANDLE && !VK(a)->mlaa_refused) {
		if (create_scene_mlaa(a)) {
			built = true;
		} else {
			destroy_scene_mlaa(a);
			VK(a)->mlaa_refused = true;
			fnl_log(FNL_LOG_WARN,
					"no room for a %dx%d filtered scene image; "
					"MLAA is off at this size",
					a->scene_base.w, a->scene_base.h);
		}
	}
	if (want_taau && VK(a)->taau_fb[0] == VK_NULL_HANDLE &&
	    !VK(a)->taau_refused) {
		/* The resolve reads the depth, so it has to be resident; rebuilt
		 * here rather than at every size, which is what keeps the memory
		 * off the frames that never ask for the mode. Under supersampling
		 * the base image has no depth of its own -- the render grid's
		 * depth is tested and dropped -- so TAAU compares no depth there
		 * and bounds its history by its colour neighbourhood alone. */
		const bool ss = scene_supersampled(a);
		if (!ss)
			scene_depth_make_resident(a);
		/* The resolve samples that depth, so a target whose depth stayed lazy
		 * -- or that could not be built at all -- has no TAAU: the mode is
		 * refused here rather than a pass made over an image the device was
		 * never given to sample. */
		if (!ss && !VK(a)->scene_depth_resident) {
			VK(a)->taau_refused = true;
		} else if (create_scene_taau(a)) {
			built = true;
		} else {
			destroy_scene_taau(a);
			VK(a)->taau_refused = true;
			fnl_log(FNL_LOG_WARN,
					"no room for a %dx%d resolved scene image and its history; "
					"TAAU is off at this size",
					a->scene_base.w, a->scene_base.h);
		}
	}
	/* The mode asked of this size that has no images, for fnl_antialias()
	 * and FNL_EVENT_ANTIALIAS to read: drawn as no antialiasing. */
	app_aa_refused(a, want_ms && VK(a)->scene_ms_refused ? FNL_AA_MSAA
				   : want_mlaa && VK(a)->mlaa_refused ? FNL_AA_MLAA
				   : want_taau && VK(a)->taau_refused ? FNL_AA_TAAU
												: FNL_AA_NONE);
	return built;
}

/* The render grid's target and the framebuffer that resolves it into the
 * scene image, built only when supersampling makes the two differ. False
 * leaves a part-built set for destroy_scene_ss(). */
static bool create_scene_ss(App *a, uint32_t rw, uint32_t rh, uint32_t bw,
							uint32_t bh)
{
	if (!create_target_image(
			a, rw, rh, VK(a)->color_format, VK_SAMPLE_COUNT_1_BIT,
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
			false, &VK(a)->ss) ||
		!create_target_image(
			a, rw, rh, VK(a)->depth_format, VK_SAMPLE_COUNT_1_BIT,
			VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, true,
			&VK(a)->ss_depth))
		return false;
	VkImageView att[2] = { VK(a)->ss.view, VK(a)->ss_depth.view };
	if (make_framebuffer(a, VK(a)->scene_pass_lazy, 2, att, rw, rh,
						 &VK(a)->ss_fb) != VK_SUCCESS)
		return false;
	/* The SSAA resolve writes the scene image without a depth of its own. */
	if (make_framebuffer(a, VK(a)->post_pass, 1, &VK(a)->scene.view, bw, bh,
						 &VK(a)->ssaa_fb) != VK_SUCCESS)
		return false;
	write_scene_set(a, VK(a)->blit_set_ss, VK(a)->ss.view);
	return true;
}

static void destroy_scene_ss(App *a)
{
	vkDestroyFramebuffer(VK(a)->device, VK(a)->ssaa_fb, NULL);
	vkDestroyFramebuffer(VK(a)->device, VK(a)->ss_fb, NULL);
	VK(a)->ssaa_fb = VK_NULL_HANDLE;
	VK(a)->ss_fb   = VK_NULL_HANDLE;
	destroy_target_image(a, &VK(a)->ss_depth);
	destroy_target_image(a, &VK(a)->ss);
}

/* What every offscreen frame needs whatever the mode: the scene image at
 * the base size, and -- where supersampling enlarges the render grid -- the
 * image it is rendered into and the pass that filters it down. False leaves
 * a part-built set for the caller to destroy. */
static bool create_scene_target(App *a, uint32_t bw, uint32_t bh, uint32_t rw,
								uint32_t rh, bool resident)
{
	const bool ss = rw != bw || rh != bh;
	if (FNL_FAULT("scene-target") ||
		!create_target_image(
			a, bw, bh, VK(a)->color_format, VK_SAMPLE_COUNT_1_BIT,
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
			false, &VK(a)->scene))
		return false;

	/* The scene drawn into that image itself, with a depth. Not under
	 * supersampling, which draws it into the render grid with one of its
	 * own: a desktop GPU has no lazy memory, and a depth nothing tests
	 * against would cost it the image's size.
	 *
	 * Resident and sampled only where FNL_AA_TAAU is in force: a transient
	 * depth is never stored, so a lazy one costs no memory where the device
	 * has such memory, and cannot be read. Every other frame -- FSAA's
	 * included, where the single-sampled depth is never touched -- gets
	 * the lazy one. */
	if (!ss) {
		if (!create_target_image(
				a, bw, bh, VK(a)->depth_format, VK_SAMPLE_COUNT_1_BIT,
				VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
					(resident ? VK_IMAGE_USAGE_SAMPLED_BIT : 0),
				!resident, &VK(a)->scene_depth))
			return false;
		VkImageView att[2] = { VK(a)->scene.view, VK(a)->scene_depth.view };
		if (make_framebuffer(a, VK(a)->scene_pass, 2, att, bw, bh,
							 &VK(a)->scene_fb) != VK_SUCCESS)
			return false;
	}

	write_scene_set(a, VK(a)->blit_set_scene, VK(a)->scene.view);
	if (ss && !create_scene_ss(a, rw, rh, bw, bh))
		return false;
	VK(a)->scene_depth_resident = resident && !ss;
	const Extent base   = { (int)bw, (int)bh };
	const Extent render = { (int)rw, (int)rh };
	a->scene_base   = base;
	a->scene_extent = render;
	return true;
}

/* Rebuild the scene target with its depth resident, for the one mode that
 * reads it. Drains, since the target being replaced is one that exists and a
 * command buffer in flight may still name it -- which is why this is not done
 * at every size change. A refusal leaves the lazy depth in place, and
 * scene_ensure_aa() then refuses the mode. */
static void scene_depth_make_resident(App *a)
{
	const uint32_t bw = (uint32_t)a->scene_base.w;
	const uint32_t bh = (uint32_t)a->scene_base.h;
	const uint32_t rw = (uint32_t)a->scene_extent.w;
	const uint32_t rh = (uint32_t)a->scene_extent.h;

	if (bw == 0 || bh == 0 || VK(a)->scene_depth_resident)
		return;
	if (VK(a)->scene.image) {
		/* This window's frames, whose command buffers are the only ones
		 * that name the target being replaced. */
		const VkResult r = vk_frames_idle(a);
		if (vk_lost(a, r))
			return;
		/* Not VK_TRY: this returns nothing, and a drain that failed for
		 * another reason is recorded and abandoned, as scene_set_size's. */
		if (VKR(r) < 0)
			return;
		destroy_scene_target(a);
	}
	if (create_scene_target(a, bw, bh, rw, rh, true))
		return;
	destroy_scene_target(a);
	/* The size's own target again, with the lazy depth it was made with: the
	 * render scale is kept and only the comparison is given up, which is what
	 * the mode's own check reads (scene_depth_resident). */
	if (create_scene_target(a, bw, bh, rw, rh, false)) {
		fnl_log(FNL_LOG_WARN,
				"no room for a %dx%d scene target with a depth to read; "
				"TAAU is off at this size",
				(int)bw, (int)bh);
		return;
	}
	destroy_scene_target(a);
	fnl_log(FNL_LOG_WARN,
			"no room for a %dx%d scene target; drawing the scene at the "
			"window's own resolution",
			(int)rw, (int)rh);
}

/* Everything at the current size, built or not: destroying null does
 * nothing. The caller has idled the queue if any of it was ever drawn
 * into. */
static void destroy_scene_target(App *a)
{
	destroy_scene_ms(a);
	destroy_scene_ss(a);
	destroy_scene_mlaa(a);
	destroy_scene_taau(a);
	vkDestroyFramebuffer(VK(a)->device, VK(a)->scene_fb, NULL);
	VK(a)->scene_fb = VK_NULL_HANDLE;
	destroy_target_image(a, &VK(a)->scene_depth);
	VK(a)->scene_depth_resident = false;
	destroy_target_image(a, &VK(a)->scene);

	/* A new target is a new question for the device. */
	VK(a)->scene_ms_refused = false;
	VK(a)->mlaa_refused     = false;
	VK(a)->taau_refused     = false;
	const Extent none       = { 0, 0 };
	a->scene_extent     = none;
	a->scene_base       = none;
}

void scene_set_size(App *a, int base_w, int base_h, int render_w, int render_h)
{
	if (!VK(a)->scene_pass)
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

	/* As in text_set_scale(): command buffers that may still be executing name
	 * the images and their descriptors, and this runs from the rebuild path,
	 * which recovers from a lost device rather than failing on one. */
	if (VK(a)->scene.image) {
		VkResult r = vk_frames_idle(a);
		if (vk_lost(a, r))
			return;
		/* Not VK_TRY: this returns nothing, so a drain that failed for another
		 * reason is recorded and abandoned. Leaving the old target in place is
		 * the safe half -- an image a command buffer still names must not be
		 * destroyed. */
		if (VKR(r) < 0)
			return;
		destroy_scene_target(a);
	}
	if (base_w <= 0 || base_h <= 0)
		return;
	const bool ss = render_w != base_w || render_h != base_h;
	/* With TAAU in force the depth is built resident here: scene_ensure_aa()
	 * would make it resident the same turn anyway, with a second drain and a
	 * second target (DESIGN *Antialiasing*). The render thread's own last
	 * draw says whether the mode is on; the turn it turns on is answered by
	 * scene_depth_make_resident(). Under supersampling the scene depth is
	 * not written -- the render target's own is what the scene tests
	 * against -- so TAAU runs without its depth comparison there. */
	const bool want_depth = a->last_draw.aa == FNL_AA_TAAU && !ss;
	bool built            = false;
	if (want_depth) {
		built = create_scene_target(a, (uint32_t)base_w, (uint32_t)base_h,
									(uint32_t)render_w, (uint32_t)render_h,
									true);
		if (!built) {
			/* A refusal leaves a part-built set; and asked once per target,
			 * so the frame's ensure does not rebuild it the same turn. */
			destroy_scene_target(a);
			VK(a)->taau_refused = true;
			fnl_log(FNL_LOG_WARN,
					"no room for a %dx%d scene target with a depth to read; "
					"TAAU is off at this size",
					base_w, base_h);
		}
	}
	/* A refusal leaves no target and says so; the loop reads scene_extent,
	 * still zero, and draws the scene straight into the window. The request
	 * stands. Not rate-limited: the loop calls this again only once the size
	 * or the window changed (see draw_scene_w in core/frame.c). */
	if (!built &&
		!create_scene_target(a, (uint32_t)base_w, (uint32_t)base_h,
							 (uint32_t)render_w, (uint32_t)render_h, false)) {
		destroy_scene_target(a);
		fnl_log(FNL_LOG_WARN,
				ss ? "no room for a %dx%d supersampled scene target; "
					 "supersampling is off at this size"
				   : "no room for a %dx%d scene target; drawing the scene at "
					 "the window's own resolution",
				render_w, render_h);
	}
}

/* ---- the cover ----------------------------------------------------------- */

/* App::snap into an image of this device: BGRA, the snapshot's order
 * (app_snapshot_set()), as the image's format, and _SRGB or UNORM as the
 * surface is, so the bytes round-trip through the sampler and the
 * attachment unchanged. One staging copy, waited for, as the atlas's is;
 * an image before it, from an earlier move on this device, drained first,
 * since a frame in flight may still sample it. */
static bool cover_upload(App *a)
{
	if (VK(a)->cover.image != VK_NULL_HANDLE) {
		/* This window's frames sample the cover, and nothing else does. */
		const VkResult wr = vk_frames_idle(a);
		if (vk_lost(a, wr) || wr != VK_SUCCESS)
			return false;
		destroy_target_image(a, &VK(a)->cover);
	}
	const VkFormat fmt =
		a->linear_target ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM;
	const uint32_t w = (uint32_t)a->snap_w, h = (uint32_t)a->snap_h;
	if (!create_target_image(a, w, h, fmt, VK_SAMPLE_COUNT_1_BIT,
							 VK_IMAGE_USAGE_TRANSFER_DST_BIT |
								 VK_IMAGE_USAGE_SAMPLED_BIT,
							 false, &VK(a)->cover))
		return false;

	VkBuffer       stage[1];
	VkDeviceMemory smem;
	void          *smap[1];
	const VkDeviceSize bytes = (VkDeviceSize)w * 4u * (VkDeviceSize)h;
	if (create_instance_buffers(a, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0,
								1, stage, &smem, smap) < 0) {
		destroy_target_image(a, &VK(a)->cover);
		return false;
	}
	memcpy(smap[0], a->snap_px, (size_t)bytes);

	bool ok = false;
	VkCommandBuffer cb = begin_oneshot(a);
	if (cb != VK_NULL_HANDLE) {
		VkImageMemoryBarrier to_dst = {
			.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
			.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
			.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.image = VK(a)->cover.image,
			.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
			.srcAccessMask = 0,
			.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		};
		vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
							 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
							 NULL, 1, &to_dst);
		const VkBufferImageCopy copy = {
			.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
			.imageExtent = { w, h, 1 },
		};
		vkCmdCopyBufferToImage(cb, stage[0], VK(a)->cover.image,
							   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
		VkImageMemoryBarrier to_read = to_dst;
		to_read.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		to_read.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		to_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		to_read.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
							 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL,
							 0, NULL, 1, &to_read);
		ok = end_oneshot(a, cb) >= 0;
	}
	destroy_instance_buffers(a, 1, stage, &smem, smap);
	if (!ok) {
		destroy_target_image(a, &VK(a)->cover);
		return false;
	}
	write_scene_set(a, VK(a)->blit_set_cover, VK(a)->cover.view);
	return true;
}

/* The cover over the window at `alpha`, inside the overlay's recording:
 * uploaded once per snapshot (App::snap_gen), and tried once -- a device
 * that will not take it draws black for the rest of this transition. The
 * fetch's layout has no push range, so what the overlay pushed is undefined
 * from this bind on. */
bool vk_overlay_cover(App *a, float alpha)
{
	VkCommandBuffer cb = VK(a)->overlay_cb;
	if (cb == VK_NULL_HANDLE || !a->snap_valid ||
		VK(a)->cover_pipeline == VK_NULL_HANDLE)
		return false;
	if (VK(a)->cover_gen != a->snap_gen) {
		VK(a)->cover_gen = a->snap_gen;
		VK(a)->cover_live = cover_upload(a);
		if (!VK(a)->cover_live)
			fnl_log(FNL_LOG_WARN,
					"the frame read back before the move "
					"would not upload; the move dissolves from black");
	}
	if (!VK(a)->cover_live || VK(a)->cover.image == VK_NULL_HANDLE)
		return false;
	/* The snapshot is no part of the overlay's hash, so an overlay with
	 * the veil is drawn whole every time. */
	OvlOp *o = vk_overlay_note(a, OVL_OP_COVER);
	if (o) {
		VK(a)->ovl_noretain = true;
		o->push[0] = alpha;
	}
	if (!VK(a)->ovl_log_on)
		vk_cover_record(a, alpha);
	return true;
}

void vk_cover_record(App *a, float alpha)
{
	VkCommandBuffer cb = VK(a)->overlay_cb;
	vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
					  VK(a)->cover_pipeline);
	vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
							VK(a)->blit_layout, 0, 1, &VK(a)->blit_set_cover, 0,
							NULL);
	/* The weight in every channel: the pipeline blends by CONSTANT_COLOR
	 * (make_overlay_pipeline()), and its alpha factors ignore the constant. */
	const float k[4] = { alpha, alpha, alpha, alpha };
	vkCmdSetBlendConstants(cb, k);
	vkCmdDraw(cb, 3, 1, 0, 0);
	VK(a)->overlay_pushed = false;
}

/* The seam's cover_release: after a drain, as cover_upload() replaces the
 * cover. A drain refused (a lost device) keeps both, for the teardown that
 * follows. The cover's set is left naming the view let go: no recording
 * that binds it is submitted again, each having been made for a veil the
 * draw state no longer has (App::record_gen), and cover_upload() writes
 * it before the next. */
void vk_cover_release(App *a)
{
	if (VK(a)->cover.image == VK_NULL_HANDLE && VK(a)->snap_bytes == 0)
		return;
	/* This window's frames, which are the only ones that sampled the cover
	 * or copied into the buffer. */
	const VkResult wr = vk_frames_idle(a);
	if (vk_lost(a, wr) || wr != VK_SUCCESS)
		return;
	destroy_target_image(a, &VK(a)->cover);
	VK(a)->cover_live = false;
	destroy_instance_buffers(a, 1, VK(a)->snap_buf, &VK(a)->snap_mem,
							 VK(a)->snap_map);
	VK(a)->snap_bytes = 0;
}

void destroy_scene_objects(App *a)
{
	destroy_scene_target(a);
	destroy_target_image(a, &VK(a)->cover);
	vkDestroyPipeline(VK(a)->device, VK(a)->cover_pipeline, NULL);
	VK(a)->cover_pipeline = VK_NULL_HANDLE;
	VK(a)->blit_set_cover = VK_NULL_HANDLE;   /* freed with the pool */
	VK(a)->blit_set_ss    = VK_NULL_HANDLE;
	VK(a)->taau_set[0]    = VK_NULL_HANDLE; /* likewise */
	VK(a)->taau_set[1]    = VK_NULL_HANDLE;
	VK(a)->blit_set_taau[0] = VK_NULL_HANDLE;
	VK(a)->blit_set_taau[1] = VK_NULL_HANDLE;
	VK(a)->cover_gen = 0;
	VK(a)->cover_live = false;
	vkDestroyPipeline(VK(a)->device, VK(a)->taau_pipeline, NULL);
	vkDestroyPipelineLayout(VK(a)->device, VK(a)->taau_layout, NULL);
	vkDestroyDescriptorSetLayout(VK(a)->device, VK(a)->taau_set_layout, NULL);
	vkDestroyPipeline(VK(a)->device, VK(a)->encode_pipeline, NULL);
	VK(a)->encode_pipeline = VK_NULL_HANDLE;
	for (int i = 0; i < OVERLAY_MAX_IMAGES; i++)
		VK(a)->encode_set[i] = VK_NULL_HANDLE; /* freed with the pool */
	VK(a)->encode_written = false;
	vkDestroyPipeline(VK(a)->device, VK(a)->mlaa_win_pipeline, NULL);
	vkDestroyPipeline(VK(a)->device, VK(a)->mlaa_pipeline, NULL);
	vkDestroyPipeline(VK(a)->device, VK(a)->ssaa_win_pipeline, NULL);
	vkDestroyPipeline(VK(a)->device, VK(a)->ssaa_pipeline, NULL);
	vkDestroyPipelineLayout(VK(a)->device, VK(a)->ssaa_layout, NULL);
	vkDestroyPipeline(VK(a)->device, VK(a)->blit_pipeline, NULL);
	vkDestroyPipelineLayout(VK(a)->device, VK(a)->blit_layout, NULL);
	vkDestroyDescriptorPool(VK(a)->device, VK(a)->blit_pool, NULL);
	vkDestroyDescriptorSetLayout(VK(a)->device, VK(a)->blit_set_layout, NULL);
	vkDestroySampler(VK(a)->device, VK(a)->scene_sampler, NULL);
	vkDestroySampler(VK(a)->device, VK(a)->depth_sampler, NULL);
	vkDestroyRenderPass(VK(a)->device, VK(a)->post_pass, NULL);
	vkDestroyRenderPass(VK(a)->device, VK(a)->taau_pass, NULL);
	vkDestroyRenderPass(VK(a)->device, VK(a)->scene_pass_ms, NULL);
	vkDestroyRenderPass(VK(a)->device, VK(a)->scene_pass_lazy, NULL);
	vkDestroyRenderPass(VK(a)->device, VK(a)->scene_pass, NULL);
	VK(a)->mlaa_win_pipeline = VK_NULL_HANDLE;
	VK(a)->mlaa_pipeline = VK_NULL_HANDLE;
	VK(a)->ssaa_win_pipeline = VK_NULL_HANDLE;
	VK(a)->ssaa_pipeline = VK_NULL_HANDLE;
	VK(a)->ssaa_layout = VK_NULL_HANDLE;
	VK(a)->blit_set_ss = VK_NULL_HANDLE;
	VK(a)->blit_pipeline = VK_NULL_HANDLE;
	VK(a)->taau_pipeline     = VK_NULL_HANDLE;
	VK(a)->taau_layout       = VK_NULL_HANDLE;
	VK(a)->taau_set_layout   = VK_NULL_HANDLE;
	VK(a)->blit_layout = VK_NULL_HANDLE;
	VK(a)->blit_pool = VK_NULL_HANDLE;
	VK(a)->blit_set_scene = VK_NULL_HANDLE;   /* freed with the pool */
	VK(a)->blit_set_mlaa = VK_NULL_HANDLE;
	VK(a)->blit_set_layout = VK_NULL_HANDLE;
	VK(a)->scene_sampler = VK_NULL_HANDLE;
	VK(a)->depth_sampler = VK_NULL_HANDLE;
	VK(a)->post_pass = VK_NULL_HANDLE;
	VK(a)->taau_pass = VK_NULL_HANDLE;
	VK(a)->scene_pass_ms = VK_NULL_HANDLE;
	VK(a)->scene_pass_lazy = VK_NULL_HANDLE;
	VK(a)->scene_pass = VK_NULL_HANDLE;
}
