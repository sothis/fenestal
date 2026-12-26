/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The overlay primitives that are not text: solid rectangles, antialiased
 * strokes and the filled shapes that blend, and the caller's images, which
 * have a descriptor set of their own.
 *
 * One file because the first two are one pipeline with different shaders: four
 * procedural vertices, one instance per primitive, no descriptor set, one push
 * constant. That is what lets them share a layout and one instance buffer per
 * swapchain image.
 *
 * Rectangles do not blend. They stand in for vkCmdClearAttachments, which
 * writes rather than blends, so blending them would composite each against the
 * load-op clear instead of replacing it.
 *
 * Strokes exist because a rectangle is axis-aligned and hard-edged, and the
 * close button's "X" is a diagonal: shaders/shape.frag turns exact distance to
 * the segment into coverage, smooth at any angle and any surface scale.
 */

#include "core/app.h"

#include <math.h>
#include <string.h>

#include "renderer/vulkan/vk_internal.h"

#include "shape.vert.h"
#include "shape.frag.h"
#include "rect.vert.h"
#include "rect.frag.h"
#include "image.vert.h"
#include "image.frag.h"

/* How many caller images may have a descriptor set live at once: the pool's
 * maxSets, and so the images made, drawn and not yet destroyed --
 * vk_image_free() returns the set to the pool. A pool at its limit is an
 * image that does not appear, said once for each (image_refused()). The
 * count fenestal.h names, and Direct3D 12's (d3d12_state.h). */
#define IMAGE_SETS_MAX 1024

/* The arena layout -- OVERLAY_SHAPE_OFF and the two byte counts -- is in
 * app.h, because src/core/overlay.c appends against the same offsets. */

/* ---- pipelines ---------------------------------------------------------- */

FnlResult create_overlay_pipelines(App *a)
{
	/* Neither pipeline reads a descriptor and both take the same block, in the
	 * vertex stage only, so one layout serves them. */
	VkPushConstantRange pcr        = { .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
									   .offset     = 0,
									   .size       = sizeof(OverlayPush) };
	VkPipelineLayoutCreateInfo lci = {
		.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
		.pushConstantRangeCount = 1,
		.pPushConstantRanges    = &pcr
	};
	/* Every create here is made aside and taken on success: a refused
	 * create's out parameter may be anything, and the teardown destroys
	 * what it finds. */
	VkPipelineLayout layout = VK_NULL_HANDLE;
	VK_TRY(vkCreatePipelineLayout(VK(a)->device, &lci, NULL, &layout));
	VK(a)->overlay_layout = layout;

	VkShaderModule rv = make_shader(a, rect_vert_spv, sizeof rect_vert_spv);
	VkShaderModule rf = make_shader(a, rect_frag_spv, sizeof rect_frag_spv);
	const VkVertexInputAttributeDescription rect_va[2] = {
		{ 0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(RectInstance, rect) },
		{ 1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(RectInstance, color) },
	};
	make_overlay_pipeline(a, &VK(a)->rect_pipeline, "rectangle",
						  VK(a)->render_pass, rv, rf, VK(a)->overlay_layout,
						  sizeof(RectInstance), rect_va, 2, OVERLAY_BLEND_NONE);

	VkShaderModule sv = make_shader(a, shape_vert_spv, sizeof shape_vert_spv);
	VkShaderModule sf = make_shader(a, shape_frag_spv, sizeof shape_frag_spv);
	/* Packed as vec4s: fewer attributes is fewer fetches, at no extra cost. */
	const VkVertexInputAttributeDescription shape_va[5] = {
		{ 0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ShapeInstance, p0) },
		{ 1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ShapeInstance, p2) },
		{ 2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ShapeInstance, color) },
		{ 3, 0, VK_FORMAT_R32G32B32A32_SFLOAT,
		  offsetof(ShapeInstance, color2) },
		{ 4, 0, VK_FORMAT_R32G32B32A32_SFLOAT,
		  offsetof(ShapeInstance, shape_kind) },
	};
	make_overlay_pipeline(a, &VK(a)->shape_pipeline, "stroke",
						  VK(a)->render_pass, sv, sf, VK(a)->overlay_layout,
						  sizeof(ShapeInstance), shape_va, 5,
						  OVERLAY_BLEND_ALPHA);

	/* The image: one sampler and one rectangle, so its own layout -- its push
	 * block carries the destination rectangle, where the instanced pipelines'
	 * carries the extent alone. One sampler for every image, and a set a
	 * image (vk_image_free()). */
	VkDescriptorSetLayoutBinding ib = {
		.binding         = 0,
		.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		.descriptorCount = 1,
		.stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT,
	};
	VkDescriptorSetLayoutCreateInfo islci = {
		.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.bindingCount = 1,
		.pBindings    = &ib
	};
	VkDescriptorSetLayout iset = VK_NULL_HANDLE;
	VK_TRY(vkCreateDescriptorSetLayout(VK(a)->device, &islci, NULL, &iset));
	VK(a)->image_set_layout = iset;

	VkPushConstantRange ipcr = { .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
								 .offset     = 0,
								 .size       = sizeof(ImagePush) };
	VkPipelineLayoutCreateInfo ilci = {
		.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
		.setLayoutCount         = 1,
		.pSetLayouts            = &VK(a)->image_set_layout,
		.pushConstantRangeCount = 1,
		.pPushConstantRanges    = &ipcr
	};
	VkPipelineLayout ilayout = VK_NULL_HANDLE;
	VK_TRY(vkCreatePipelineLayout(VK(a)->device, &ilci, NULL, &ilayout));
	VK(a)->image_layout = ilayout;

	/* LINEAR and CLAMP_TO_EDGE, as the scene's fetch: an image scaled into a
	 * rectangle larger than it is filtered, and one smaller does not wrap. */
	VkSamplerCreateInfo isci = {
		.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
		.magFilter    = VK_FILTER_LINEAR,
		.minFilter    = VK_FILTER_LINEAR,
		.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST,
		.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.borderColor  = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK
	};
	VkSampler isampler = VK_NULL_HANDLE;
	VK_TRY(vkCreateSampler(VK(a)->device, &isci, NULL, &isampler));
	VK(a)->image_sampler = isampler;

	/* Freeable, because an image may be destroyed while others live. */
	VkDescriptorPoolSize ips        = { .type =
											VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
										.descriptorCount = IMAGE_SETS_MAX };
	VkDescriptorPoolCreateInfo ipci = {
		.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.flags         = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
		.maxSets       = IMAGE_SETS_MAX,
		.poolSizeCount = 1,
		.pPoolSizes    = &ips
	};
	VkDescriptorPool ipool = VK_NULL_HANDLE;
	VK_TRY(vkCreateDescriptorPool(VK(a)->device, &ipci, NULL, &ipool));
	VK(a)->image_pool = ipool;

	VkShaderModule iv  = make_shader(a, image_vert_spv, sizeof image_vert_spv);
	VkShaderModule ifr = make_shader(a, image_frag_spv, sizeof image_frag_spv);
	make_overlay_pipeline(a, &VK(a)->image_pipeline, "image",
						  VK(a)->render_pass, iv, ifr, VK(a)->image_layout, 0,
						  NULL, 0, OVERLAY_BLEND_ALPHA);

	/* Cached where the device has it: the overlay's hash and its replay read
	 * the instances back every recording (vk_overlay_hash(), inst_meets()),
	 * and the first coherent type is on a discrete GPU often the window onto
	 * its memory, which the CPU reads uncached (DESIGN *KMS: no window
	 * server*). The GPU reads some kilobytes a frame of it. */
	FNL_TRY(create_instance_buffers(a, OVERLAY_ARENA_BYTES,
									VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
									VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
									OVERLAY_MAX_IMAGES, VK(a)->ovl_vb,
									&VK(a)->ovl_vb_mem, (void **)a->ovl_map));
	return FNL_OK;
}

void destroy_overlay_pipelines(App *a)
{
	destroy_instance_buffers(a, OVERLAY_MAX_IMAGES, VK(a)->ovl_vb,
							 &VK(a)->ovl_vb_mem, (void **)a->ovl_map);

	vkDestroyPipeline(VK(a)->device, VK(a)->rect_pipeline, NULL);
	vkDestroyPipeline(VK(a)->device, VK(a)->shape_pipeline, NULL);
	vkDestroyPipelineLayout(VK(a)->device, VK(a)->overlay_layout, NULL);

	/* The images' own objects are theirs (vk_image_free()), and were let go
	 * before this ran (device.c's vk_images_device_gone()); the pool takes
	 * their sets with it. */
	vkDestroyPipeline(VK(a)->device, VK(a)->image_pipeline, NULL);
	vkDestroyPipelineLayout(VK(a)->device, VK(a)->image_layout, NULL);
	vkDestroyDescriptorPool(VK(a)->device, VK(a)->image_pool, NULL);
	vkDestroyDescriptorSetLayout(VK(a)->device, VK(a)->image_set_layout, NULL);
	vkDestroySampler(VK(a)->device, VK(a)->image_sampler, NULL);

	/* Every handle is cleared, which is what makes a second call safe. */
	VK(a)->rect_pipeline    = VK_NULL_HANDLE;
	VK(a)->shape_pipeline   = VK_NULL_HANDLE;
	VK(a)->overlay_layout   = VK_NULL_HANDLE;
	VK(a)->image_pipeline   = VK_NULL_HANDLE;
	VK(a)->image_layout     = VK_NULL_HANDLE;
	VK(a)->image_pool       = VK_NULL_HANDLE;
	VK(a)->image_sets       = 0;
	VK(a)->image_set_layout = VK_NULL_HANDLE;
	VK(a)->image_sampler    = VK_NULL_HANDLE;
}

/* ---- recording ---------------------------------------------------------- */

/* Draw instances first .. first + count of a kind. Instance-rate attributes
 * are fetched from firstInstance, so a second flush reads on from where the
 * first stopped -- nothing is copied. */
static void record_instances(App *a, VkPipeline pipe, VkDeviceSize offset,
							 uint32_t first, uint32_t count)
{
	VkCommandBuffer cb = VK(a)->overlay_cb;
	vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
	vkCmdBindVertexBuffers(cb, 0, 1, &VK(a)->ovl_vb[a->ovl_img], &offset);

	/* Both pipelines here read it through one layout and the extent cannot
	 * change inside a recording, so one push serves every flush after it. */
	if (!VK(a)->overlay_pushed) {
		OverlayPush push = { .screen = { (float)a->extent.w,
										 (float)a->extent.h } };
		vkCmdPushConstants(cb, VK(a)->overlay_layout,
						   VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof push, &push);
		VK(a)->overlay_pushed = true;
	}

	vkCmdDraw(cb, 4, count, 0, first);
}

/* The next command of the log, or NULL where it is full: what was logged
 * is then recorded, whole, and the rest is recorded as it comes. */
OvlOp *vk_overlay_log(App *a, uint32_t kind)
{
	if (VK(a)->ovl_ops_n == OVL_OPS_MAX) {
		VK(a)->ovl_noretain = true;
		vk_overlay_replay(a, false);
		return NULL;
	}
	OvlOp *o = &VK(a)->ovl_ops[VK(a)->ovl_ops_n++];
	/* Whole, padding too: the log is hashed as bytes. */
	memset(o, 0, sizeof *o);
	o->kind = kind;
	return o;
}

/* A command noted where the overlay is logged (recorded later, whole) or
 * hashed (recorded now as well, its hash telling the next recording
 * whether the overlay changed, RendererState::ovl_hash_on); NULL where it
 * is neither, or where the log is full. The caller fills what it returns
 * and records the command itself unless the log is still on. */
OvlOp *vk_overlay_note(App *a, uint32_t kind)
{
	if (VK(a)->ovl_log_on)
		return vk_overlay_log(a, kind);
	if (!VK(a)->ovl_hash_on)
		return NULL;
	if (VK(a)->ovl_ops_n == OVL_OPS_MAX) {
		VK(a)->ovl_noretain = true; /* no hash: all of its ink is change */
		return NULL;
	}
	OvlOp *o = &VK(a)->ovl_ops[VK(a)->ovl_ops_n++];
	memset(o, 0, sizeof *o); /* hashed as bytes, padding too */
	o->kind = kind;
	return o;
}

/* Draw the instances appended since this kind was last flushed. */
static void flush(App *a, uint32_t kind, VkPipeline pipe, VkDeviceSize offset,
				  const uint32_t *count, uint32_t *drawn)
{
	if (*count == *drawn || VK(a)->overlay_cb == VK_NULL_HANDLE ||
		pipe == VK_NULL_HANDLE)
		return;
	OvlOp *o = vk_overlay_note(a, kind);
	if (o) {
		o->first = *drawn;
		o->count = *count - *drawn;
	}
	if (!VK(a)->ovl_log_on)
		record_instances(a, pipe, offset, *drawn, *count - *drawn);
	*drawn = *count;
}

void vk_overlay_flush_rects(App *a)
{
	flush(a, OVL_OP_RECTS, VK(a)->rect_pipeline, 0, &a->rect_count,
		  &a->rect_drawn);
}

/* NULL restores the whole framebuffer, which is what everything but a reticle
 * is drawn under. */
void vk_overlay_scissor(App *a, const FnlRect *r)
{
	if (VK(a)->overlay_cb == VK_NULL_HANDLE)
		return;
	VkRect2D sc = { { 0, 0 },
					{ (uint32_t)a->extent.w, (uint32_t)a->extent.h } };
	if (r) {
		sc.offset.x      = r->x;
		sc.offset.y      = r->y;
		sc.extent.width  = (uint32_t)r->w;
		sc.extent.height = (uint32_t)r->h;
	}
	OvlOp *o = vk_overlay_note(a, OVL_OP_SCISSOR);
	if (o)
		o->rect = sc;
	if (!VK(a)->ovl_log_on)
		vkCmdSetScissor(VK(a)->overlay_cb, 0, 1, &sc);
}

void vk_overlay_flush_shapes(App *a)
{
	flush(a, OVL_OP_SHAPES, VK(a)->shape_pipeline, OVERLAY_SHAPE_OFF,
		  &a->shape_count, &a->shape_drawn);
}

static void record_image(App *a, VkDescriptorSet set, const ImagePush *push);

/* ---- the log ------------------------------------------------------------
 *
 * Under FNL_TARGET_TRANSFER the overlay is logged and recorded once it is
 * whole (vk_overlay_replay(), from frame.c): only then is it known whether
 * it is the one the image already holds, outside the scene's rectangle,
 * from its last recording -- the titlebar, which on a software device
 * costs more than the rest of the window's pass together (DESIGN *The
 * scene as pixels, on a software device*). */

/* Eight bytes at a time, folded and spread: one frame's overlay is some
 * kilobytes, and what the hash guards is a recording's own, not an
 * adversary's. */
static uint64_t hash_word(uint64_t h, uint64_t w)
{
	h = (h ^ w) * 0x100000001b3u;
	return h ^ (h >> 29);
}

static uint64_t hash_bytes(uint64_t h, const void *p, size_t n)
{
	const unsigned char *b = p;
	for (; n >= 8; n -= 8, b += 8) {
		uint64_t w;
		memcpy(&w, b, 8);
		h = hash_word(h, w);
	}
	for (; n; n--, b++)
		h = (h ^ *b) * 0x100000001b3u;
	return h;
}

/* Everything the overlay's pixels depend on: its commands, the instances
 * they draw, the uploads behind the handles they name, the clears under
 * it and the framebuffer's size. */
uint64_t vk_overlay_hash(const App *a)
{
	uint64_t h = 0xcbf29ce484222325u;
	h = hash_bytes(h, VK(a)->ovl_ops,
				   (size_t)VK(a)->ovl_ops_n * sizeof VK(a)->ovl_ops[0]);
	h = hash_bytes(h, a->ovl_map[a->ovl_img],
				   (size_t)a->rect_count * sizeof(RectInstance));
	h = hash_bytes(h, a->ovl_map[a->ovl_img] + OVERLAY_SHAPE_OFF,
				   (size_t)a->shape_count * sizeof(ShapeInstance));
	h = hash_bytes(h, a->text_map[a->text_img],
				   (size_t)a->text_count * sizeof(GlyphInstance));
	h = hash_bytes(h, VK(a)->ovl_clear,
				   (size_t)VK(a)->ovl_clear_n * sizeof VK(a)->ovl_clear[0]);
	/* Folded as words, which is what hash_bytes() makes of them: walked as
	 * bytes, a local array is one the Clang Static Analyzer loses track of
	 * eight bytes in, and reads as undefined. */
	h = hash_word(h, VK(a)->ovl_gen);
	h = hash_word(h, (uint64_t)a->extent.w);
	h = hash_word(h, (uint64_t)a->extent.h);
	return hash_word(h, (uint64_t)VK(a)->ovl_clear_n);
}

static VkRect2D rect_meet(VkRect2D p, VkRect2D q)
{
	const int32_t x0 = p.offset.x > q.offset.x ? p.offset.x : q.offset.x;
	const int32_t y0 = p.offset.y > q.offset.y ? p.offset.y : q.offset.y;
	const int32_t px1 = p.offset.x + (int32_t)p.extent.width;
	const int32_t py1 = p.offset.y + (int32_t)p.extent.height;
	const int32_t qx1 = q.offset.x + (int32_t)q.extent.width;
	const int32_t qy1 = q.offset.y + (int32_t)q.extent.height;
	const int32_t x1 = px1 < qx1 ? px1 : qx1, y1 = py1 < qy1 ? py1 : qy1;
	VkRect2D r = { { x0, y0 }, { 0, 0 } };
	if (x1 > x0 && y1 > y0) {
		r.extent.width  = (uint32_t)(x1 - x0);
		r.extent.height = (uint32_t)(y1 - y0);
	}
	return r;
}

/* Whether instance `i` of a kind can draw inside `c`: the quad its vertex
 * shader makes. */
static bool inst_meets(const App *a, uint32_t kind, uint32_t i, VkRect2D c)
{
	float x0, y0, x1, y1;
	if (kind == OVL_OP_SHAPES) {
		const ShapeInstance *k =
			(const ShapeInstance *)(const void *)(a->ovl_map[a->ovl_img] +
												  OVERLAY_SHAPE_OFF) + i;
		const float pad = shape_reach(k->shape_kind, k->half_w, k->feather);
		x0 = fminf(fminf(k->p0[0], k->p1[0]), k->p2[0]) - pad;
		y0 = fminf(fminf(k->p0[1], k->p1[1]), k->p2[1]) - pad;
		x1 = fmaxf(fmaxf(k->p0[0], k->p1[0]), k->p2[0]) + pad;
		y1 = fmaxf(fmaxf(k->p0[1], k->p1[1]), k->p2[1]) + pad;
	} else {
		const float *r =
			kind == OVL_OP_RECTS
				? ((const RectInstance *)(const void *)a->ovl_map[a->ovl_img] +
				   i)->rect
				: a->text_map[a->text_img][i].rect;
		x0 = r[0];
		y0 = r[1];
		x1 = r[0] + r[2];
		y1 = r[1] + r[3];
	}
	return x1 > (float)c.offset.x &&
		   x0 < (float)(c.offset.x + (int32_t)c.extent.width) &&
		   y1 > (float)c.offset.y &&
		   y0 < (float)(c.offset.y + (int32_t)c.extent.height);
}

static void record_run(App *a, const OvlOp *o, uint32_t first, uint32_t count)
{
	if (o->kind == OVL_OP_RECTS)
		record_instances(a, VK(a)->rect_pipeline, 0, first, count);
	else if (o->kind == OVL_OP_SHAPES)
		record_instances(a, VK(a)->shape_pipeline, OVERLAY_SHAPE_OFF, first,
						 count);
	else {
		TextPush push;
		memcpy(&push, o->push, sizeof push);
		vk_text_record(a, &push, first, count);
	}
}

/* An instanced command, where the overlay is kept: only the runs of its
 * instances that reach into `c`, the rest drawing where nothing changed. */
static void record_meeting(App *a, const OvlOp *o, VkRect2D c)
{
	uint32_t run = 0, n = 0;
	for (uint32_t i = o->first; i < o->first + o->count; i++) {
		if (inst_meets(a, o->kind, i, c)) {
			if (!n++)
				run = i;
			continue;
		}
		if (n)
			record_run(a, o, run, n);
		n = 0;
	}
	if (n)
		record_run(a, o, run, n);
}

/* Solid rectangles as vkCmdClearAttachments where they are whole pixels:
 * the rectangle pipeline writes without blending (OVERLAY_BLEND_NONE), so
 * a clear of the same colour leaves the same pixels, and on lavapipe a
 * clear is a fill where a draw is a pass of the rasteriser over every tile
 * it touches -- the window's three 1-pixel edges cost 0.8 ms a frame drawn
 * and 0.1 cleared (DESIGN *The scene as pixels, on a software device*).
 * One clear call a run of one colour; the rest drawn, in their order, so
 * that where two overlap the later still wins. */
#define CLEAR_BATCH 8

typedef struct {
	float color[4];
	VkClearRect rect[CLEAR_BATCH];
	uint32_t n;
} ClearBatch;

static void clear_flush(App *a, ClearBatch *b)
{
	if (!b->n)
		return;
	VkClearAttachment att = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
							  .colorAttachment = 0 };
	memcpy(att.clearValue.color.float32, b->color, sizeof b->color);
	vkCmdClearAttachments(VK(a)->overlay_cb, 1, &att, b->n, b->rect);
	b->n = 0;
}

/* Whether rectangle `r` covers whole pixels alone, as its pixel box `out`
 * -- a draw's edges then fall between pixel centres, and its coverage is
 * the box whatever the rasteriser's rounding. */
static bool rect_whole(const float r[4], VkRect2D *out)
{
	if (!(r[2] > 0.0f && r[3] > 0.0f && r[0] > -65536.0f &&
		  r[1] > -65536.0f && r[2] < 65536.0f && r[3] < 65536.0f))
		return false;
	const int32_t x = (int32_t)r[0], y = (int32_t)r[1];
	const uint32_t w = (uint32_t)r[2], h = (uint32_t)r[3];
	if ((float)x != r[0] || (float)y != r[1] || (float)w != r[2] ||
		(float)h != r[3])
		return false;
	*out = (VkRect2D){ { x, y }, { w, h } };
	return true;
}

static void record_rects(App *a, const OvlOp *o, VkRect2D c)
{
	const RectInstance *ri =
		(const RectInstance *)(const void *)a->ovl_map[a->ovl_img];
	ClearBatch b = { .n = 0 };
	uint32_t run = 0, n = 0;
	for (uint32_t i = o->first; i < o->first + o->count; i++) {
		VkRect2D px;
		if (rect_whole(ri[i].rect, &px)) {
			if (n)
				record_run(a, o, run, n);
			n = 0;
			const VkRect2D q = rect_meet(px, c);
			if (!q.extent.width)
				continue;
			if (b.n && (b.n == CLEAR_BATCH ||
						memcmp(b.color, ri[i].color, sizeof b.color)))
				clear_flush(a, &b);
			memcpy(b.color, ri[i].color, sizeof b.color);
			b.rect[b.n++] = (VkClearRect){ .rect = q, .baseArrayLayer = 0,
										   .layerCount = 1 };
			continue;
		}
		if (!inst_meets(a, o->kind, i, c)) {
			if (n)
				record_run(a, o, run, n);
			n = 0;
			continue;
		}
		clear_flush(a, &b);
		if (!n++)
			run = i;
	}
	clear_flush(a, &b);
	if (n)
		record_run(a, o, run, n);
}

/* What was logged, recorded: under `retain`, the clears outside the scene's
 * rectangle left out and every draw cut to that rectangle, ovl_clip, the
 * image holding the rest from its last recording; otherwise all of it, the
 * clears first, as it would have been recorded as it came. Called once
 * the overlay is whole, and from vk_overlay_log() where the log is full,
 * which records what it has and leaves the rest to be recorded as it
 * comes. */
void vk_overlay_replay(App *a, bool retain)
{
	VkCommandBuffer cb = VK(a)->overlay_cb;
	if (!VK(a)->ovl_log_on || cb == VK_NULL_HANDLE)
		return;
	VK(a)->ovl_log_on = false;
	const VkRect2D full = { { 0, 0 },
							{ (uint32_t)a->extent.w, (uint32_t)a->extent.h } };
	VkRect2D cur = full;
	if (retain) {
		cur = VK(a)->ovl_clip;
		vkCmdSetScissor(cb, 0, 1, &cur);
	} else if (VK(a)->ovl_clear_n) {
		VkClearRect cr[4];
		for (uint32_t i = 0; i < VK(a)->ovl_clear_n; i++)
			cr[i] = (VkClearRect){ .rect = VK(a)->ovl_clear[i],
								   .baseArrayLayer = 0, .layerCount = 1 };
		const VkClearAttachment att = {
			.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
			.colorAttachment = 0,
			.clearValue.color.float32 = { 0.0f, 0.0f, 0.0f, 1.0f },
		};
		vkCmdClearAttachments(cb, 1, &att, VK(a)->ovl_clear_n, cr);
	}
	for (uint32_t i = 0; i < VK(a)->ovl_ops_n; i++) {
		const OvlOp *o = &VK(a)->ovl_ops[i];
		switch (o->kind) {
		case OVL_OP_SCISSOR:
			cur = retain ? rect_meet(o->rect, VK(a)->ovl_clip) : o->rect;
			vkCmdSetScissor(cb, 0, 1, &cur);
			break;
		case OVL_OP_RECTS:
			if (cur.extent.width && cur.extent.height)
				record_rects(a, o, cur);
			break;
		case OVL_OP_SHAPES:
		case OVL_OP_TEXT:
			if (!retain)
				record_run(a, o, o->first, o->count);
			else if (cur.extent.width && cur.extent.height)
				record_meeting(a, o, cur);
			break;
		case OVL_OP_IMAGE: {
			ImagePush push;
			memcpy(&push, o->push, sizeof push);
			const VkRect2D at = {
				{ (int32_t)floorf(push.rect[0]),
				  (int32_t)floorf(push.rect[1]) },
				{ (uint32_t)ceilf(push.rect[2]) + 1u,
				  (uint32_t)ceilf(push.rect[3]) + 1u }
			};
			if (!retain || rect_meet(at, cur).extent.width)
				record_image(a, o->set, &push);
			break;
		}
		case OVL_OP_COVER:
			vk_cover_record(a, o->push[0]);
			break;
		default:
			break;
		}
	}
	VK(a)->ovl_ops_n = 0;
}

/* ---- images ---------------------------------------------------------------
 *
 * A caller's picture (fnl_image_create()): the library's copy of its pixels
 * (FnlImage::pixels) and, here, the device object made from them. The upload
 * is lazy -- the first draw after the image is made, and the first after a
 * device rebuild -- and runs on the render thread, inside the overlay's own
 * recording, which is what lets it take no lock (fenestal.h says so where the
 * calls are declared). The copy is what a rebuild uploads again from. */

/* The device object behind FnlImage::gpu: what the draw binds, freed by
 * vk_image_free(). `retire_next` threads the ones destroyed while a recording
 * is open -- the command buffer being recorded still names them -- until the
 * frame that recorded it is submitted (vk_images_retire()). */
typedef struct VkImageObj {
	VkImage image;
	VkDeviceMemory mem;
	VkImageView view;
	VkDescriptorSet set;
	struct VkImageObj *retire_next;
	int retire_left; /* frames still to be submitted before it is let go */
} VkImageObj;

/* A destroyed image is let go once this many frames have been submitted: the
 * frame being recorded may name it, and every submit waits the fence of the
 * one MAX_FRAMES_IN_FLIGHT before it, so by then no list that named it is
 * still on the queue. One more than the swapchain's count, since the frame
 * that was open when it was destroyed has not been submitted yet. */
#define IMAGE_RETIRE_FRAMES (MAX_FRAMES_IN_FLIGHT + 1)
/* More than this waiting is an app that churns images, and the next destroy
 * outside a recording drains instead of letting the pool's sets and the
 * device memory pile up. */
#define IMAGE_RETIRE_MAX 8

bool vk_image_supported(const App *a)
{
	return a->renderer_state != NULL && VK(a)->image_pipeline != VK_NULL_HANDLE;
}

static void upload_free(App *a, struct VkUpload *u)
{
	vkFreeCommandBuffers(VK(a)->device, VK(a)->cmd_pool, 1, &u->cb);
	destroy_instance_buffers(a, 1, &u->stage, &u->mem, &u->map);
}

/* Take over a submitted upload's command buffer and staging pair. A full
 * table waits the queue out first, which is the old cost, once a burst. */
static void upload_keep(App *a, VkCommandBuffer cb, VkBuffer stage,
						VkDeviceMemory mem, void *map)
{
	if (VK(a)->uploads_n == IMAGE_UPLOADS_MAX)
		vk_uploads_drain(a);
	VK(a)->uploads[VK(a)->uploads_n++] = (struct VkUpload){
		.cb = cb, .stage = stage, .mem = mem, .map = map,
		.left = IMAGE_RETIRE_FRAMES,
	};
}

/* A one-shot submitted without a wait whose command buffer is let go on the
 * same countdown, with no staging pair: scene_target.c's layout change. */
void vk_oneshot_keep(App *a, VkCommandBuffer cb)
{
	upload_keep(a, cb, VK_NULL_HANDLE, VK_NULL_HANDLE, NULL);
	VK(a)->oneshot_pending = true;
}

/* Every upload's buffers freed, the queue waited out first: with the device
 * about to be destroyed, or the table full. A lost device answers at once. */
void vk_uploads_drain(App *a)
{
	if (VK(a)->uploads_n == 0)
		return;
	(void)vk_lost(a, vk_queue_wait_idle(a));
	for (int i = 0; i < VK(a)->uploads_n; i++)
		upload_free(a, &VK(a)->uploads[i]);
	VK(a)->uploads_n = 0;
}

/* The memory type a caller's image goes in, as the atlas's and for its reason
 * (atlas_memory_type()): uploaded once and only read, it is out of VRAM where
 * the device's VRAM does not keep it across a runtime suspend. */
static FnlResult image_memory_type(App *a, uint32_t bits, uint32_t *out)
{
	if (VK(a)->phys_vram_unkept) {
		const VkPhysicalDeviceMemoryProperties *mp = &VK(a)->mem_props;
		for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
			if ((bits & (1u << i)) &&
				!(mp->memoryTypes[i].propertyFlags &
				  VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
				*out = i;
				return FNL_OK;
			}
	}
	return find_memory_type(a, bits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, out);
}

static void image_obj_destroy(App *a, VkImageObj *o);

/* Whether one of an upload's calls failed, a loss noted where it is one. */
static bool upload_failed(App *a, VkResult r)
{
	if (r == VK_SUCCESS)
		return false;
	(void)vk_lost(a, r);
	return true;
}

/* Whether the pool has a set for one image more. The images destroyed give
 * theirs back a few submits on (vk_images_tick()), and a window at rest
 * makes none: with the pool out and any waiting that no open recording can
 * name -- one submitted since is behind them -- the queue is waited out and
 * they are let go here, or the hole a swapped picture left would stay until
 * something else moved. */
static bool image_set_left(App *a)
{
	if (VK(a)->image_sets < IMAGE_SETS_MAX)
		return true;
	bool any = false;
	for (const VkImageObj *o = VK(a)->img_retire; o; o = o->retire_next)
		any = any || o->retire_left < IMAGE_RETIRE_FRAMES;
	if (!any)
		return false;
	(void)vk_lost(a, vk_device_wait_idle(a));
	VkImageObj **pp = (VkImageObj **)&VK(a)->img_retire;
	while (*pp) {
		VkImageObj *o = *pp;
		if (o->retire_left == IMAGE_RETIRE_FRAMES) {
			pp = &o->retire_next;
			continue;
		}
		*pp = o->retire_next;
		VK(a)->img_retire_n--;
		image_obj_destroy(a, o);
	}
	return true;
}

/* One image's device object, from the copy the library kept. False where
 * anything failed, with *out left null: the draw is skipped and the caller's
 * picture does not appear, which is what fnl_image_supported() promised.
 *
 * What fails here is asked for again at every recording that draws the
 * picture, so a refusal is no line of its own (VKR()): image_refused() has
 * said it once for the picture. And what can be known beforehand is asked
 * first, ahead of a copy of the pixels made for nothing. */
static bool image_upload(App *a, FnlImage *img, VkImageObj **out)
{
	*out = NULL;
	/* Past the device's limit is invalid usage and not an error to handle. */
	if ((uint32_t)img->w > VK(a)->max_image_side ||
		(uint32_t)img->h > VK(a)->max_image_side || !image_set_left(a))
		return false;
	VK(a)->ovl_gen++; /* a new image behind a handle an overlay may name */
	VkImageObj *o = calloc(1, sizeof *o);
	if (!o)
		return false;

	/* _SRGB where the window is, as the cover: the sampler decodes each texel
	 * to linear before the blend and the framebuffer re-encodes on write. */
	const VkFormat fmt =
		a->linear_target ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
	const uint32_t w = (uint32_t)img->w, h = (uint32_t)img->h;
	const VkDeviceSize bytes = (VkDeviceSize)w * (VkDeviceSize)h * 4u;

	VkImageCreateInfo ici = {
		.sType       = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.imageType   = VK_IMAGE_TYPE_2D,
		.format      = fmt,
		.extent      = { w, h, 1 },
		.mipLevels   = 1,
		.arrayLayers = 1,
		.samples     = VK_SAMPLE_COUNT_1_BIT,
		.tiling      = VK_IMAGE_TILING_OPTIMAL,
		.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
		.sharingMode   = VK_SHARING_MODE_EXCLUSIVE,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
	};
	/* Made aside and taken on success: the fields are the teardown's, and a
	 * refused create's out parameter may be anything. */
	VkImage image = VK_NULL_HANDLE;
	if (upload_failed(a, vkCreateImage(VK(a)->device, &ici, NULL, &image)))
		goto fail;
	o->image = image;

	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(VK(a)->device, o->image, &req);
	uint32_t type;
	if (image_memory_type(a, req.memoryTypeBits, &type) < 0)
		goto fail;
	VkMemoryAllocateInfo mai = {
		.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize  = req.size,
		.memoryTypeIndex = type,
	};
	VkDeviceMemory mem = VK_NULL_HANDLE;
	if (upload_failed(a, vkAllocateMemory(VK(a)->device, &mai, NULL, &mem)))
		goto fail;
	o->mem = mem;
	if (upload_failed(a, vkBindImageMemory(VK(a)->device, o->image, o->mem,
										   0)))
		goto fail;

	/* The staging pair through the same helper the arenas use, kept until
	 * the queue is past the copy (upload_keep()): the upload is once an
	 * image, not once a frame. */
	VkBuffer stage      = VK_NULL_HANDLE;
	VkDeviceMemory smem = VK_NULL_HANDLE;
	void *smap          = NULL;
	if (create_instance_buffers(a, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0,
								1, &stage, &smem, &smap) < 0)
		goto fail;
	memcpy(smap, img->pixels, (size_t)bytes);

	VkCommandBuffer cb = begin_oneshot(a);
	if (cb == VK_NULL_HANDLE) {
		destroy_instance_buffers(a, 1, &stage, &smem, &smap);
		goto fail;
	}
	VkImageMemoryBarrier to_dst = {
		.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
		.oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED,
		.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.image               = o->image,
		.subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
		.srcAccessMask       = 0,
		.dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT,
	};
	vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
						 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
						 &to_dst);
	VkBufferImageCopy copy = {
		.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.imageExtent      = { w, h, 1 },
	};
	vkCmdCopyBufferToImage(cb, stage, o->image,
						   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
	VkImageMemoryBarrier to_read = to_dst;
	to_read.oldLayout            = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	to_read.newLayout            = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	to_read.srcAccessMask        = VK_ACCESS_TRANSFER_WRITE_BIT;
	to_read.dstAccessMask        = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
						 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0,
						 NULL, 1, &to_read);
	/* The view and the set first, while nothing is submitted: a failure here
	 * frees the image, and an image freed under a queued copy is the GPU
	 * writing into freed memory. */
	if (make_image_view(a, o->image, fmt, VK_IMAGE_ASPECT_COLOR_BIT,
						&o->view) != VK_SUCCESS) {
		vkFreeCommandBuffers(VK(a)->device, VK(a)->cmd_pool, 1, &cb);
		destroy_instance_buffers(a, 1, &stage, &smem, &smap);
		goto fail;
	}

	/* The set the draw reads it through, from the pool the images share. A
	 * pool at its limit is a picture that does not appear; freeing a set
	 * (vk_image_free()) is what recycles it. */
	VkDescriptorSetAllocateInfo dai = {
		.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.descriptorPool     = VK(a)->image_pool,
		.descriptorSetCount = 1,
		.pSetLayouts        = &VK(a)->image_set_layout,
	};
	if (upload_failed(a, vkAllocateDescriptorSets(VK(a)->device, &dai,
												  &o->set))) {
		vkFreeCommandBuffers(VK(a)->device, VK(a)->cmd_pool, 1, &cb);
		destroy_instance_buffers(a, 1, &stage, &smem, &smap);
		goto fail;
	}
	VK(a)->image_sets++;
	VkDescriptorImageInfo ii = {
		.sampler     = VK(a)->image_sampler,
		.imageView   = o->view,
		.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
	};
	VkWriteDescriptorSet wr = {
		.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.dstSet          = o->set,
		.dstBinding      = 0,
		.descriptorCount = 1,
		.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		.pImageInfo      = &ii,
	};
	vkUpdateDescriptorSets(VK(a)->device, 1, &wr, 0, NULL);

	/* Submitted last, and not waited on: the frame that draws the image is
	 * submitted after this on the same queue, and the barrier above makes
	 * the copy visible to everything behind it, so nothing here needs the
	 * GPU to be done. The command buffer and the staging pair are kept
	 * until the queue is past them (upload_keep()). A wait here was a drain
	 * of the whole queue, with the frame being recorded behind it, once an
	 * image. */
	const FnlResult rc = end_oneshot_nowait(a, cb);
	if (rc < 0) {
		vkFreeCommandBuffers(VK(a)->device, VK(a)->cmd_pool, 1, &cb);
		destroy_instance_buffers(a, 1, &stage, &smem, &smap);
		vkFreeDescriptorSets(VK(a)->device, VK(a)->image_pool, 1, &o->set);
		VK(a)->image_sets--;
		o->set = VK_NULL_HANDLE;
		goto fail;
	}
	upload_keep(a, cb, stage, smem, smap);

	*out = o;
	return true;

fail:
	/* A handle is the field's only once the call that made it succeeded, so
	 * a failed create left nothing undefined here: destroying a prefix of
	 * what was made is safe. */
	vkDestroyImageView(VK(a)->device, o->view, NULL);
	vkDestroyImage(VK(a)->device, o->image, NULL);
	vkFreeMemory(VK(a)->device, o->mem, NULL);
	free(o);
	return false;
}

void vk_overlay_image(App *a, FnlImage *img, int x, int y, int w, int h)
{
	VkCommandBuffer cb = VK(a)->overlay_cb;
	if (cb == VK_NULL_HANDLE || VK(a)->image_pipeline == VK_NULL_HANDLE)
		return;

	if (!img->gpu) {
		VkImageObj *o = NULL;
		if (!image_upload(a, img, &o)) {
			image_refused(img);
			return;
		}
		img->refused = false;
		img->gpu     = o;
	}

	/* What was appended before it is behind it: the core flushed the
	 * rectangles and strokes before this call, so the image lands between
	 * them in the command buffer as it did in call order. */
	const ImagePush push = {
		.rect   = { (float)x, (float)y, (float)w, (float)h },
		.screen = { (float)a->extent.w, (float)a->extent.h },
		.scale  = a->draw_color.sdr_scale,
	};
	const VkDescriptorSet set = ((VkImageObj *)img->gpu)->set;
	OvlOp *o = vk_overlay_note(a, OVL_OP_IMAGE);
	if (o) {
		o->set = set;
		memcpy(o->push, &push, sizeof push);
	}
	if (!VK(a)->ovl_log_on)
		record_image(a, set, &push);
}

static void record_image(App *a, VkDescriptorSet set, const ImagePush *push)
{
	VkCommandBuffer cb = VK(a)->overlay_cb;
	vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
					  VK(a)->image_pipeline);
	vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
							VK(a)->image_layout, 0, 1, &set, 0, NULL);
	vkCmdPushConstants(cb, VK(a)->image_layout, VK_SHADER_STAGE_VERTEX_BIT, 0,
					   sizeof *push, push);
	vkCmdDraw(cb, 6, 1, 0, 0);
	/* image_layout's range is not overlay_layout's, so what flush() pushed is
	 * undefined from here: the next rect or stroke would read this image's
	 * rectangle as the framebuffer's extent. text.c and scene_target.c clear
	 * it for the same reason. */
	VK(a)->overlay_pushed = false;
}

static void image_obj_destroy(App *a, VkImageObj *o)
{
	vkDestroyImageView(VK(a)->device, o->view, NULL);
	vkDestroyImage(VK(a)->device, o->image, NULL);
	vkFreeMemory(VK(a)->device, o->mem, NULL);
	if (o->set) {
		vkFreeDescriptorSets(VK(a)->device, VK(a)->image_pool, 1, &o->set);
		VK(a)->image_sets--;
	}
	free(o);
}

/* Let go the images destroyed while a recording was open, and the ones
 * destroyed since, with a wait: their draws are in command buffers that may
 * still be on the queue. For a device about to go, and for a churn past
 * IMAGE_RETIRE_MAX; the steady path is vk_images_tick(). One wait covers the
 * lot. A lost device answers at once and is recorded, and every destroy is
 * legal there. */
void vk_images_retire(App *a)
{
	VkImageObj *o = VK(a)->img_retire;
	if (!o)
		return;
	VK(a)->img_retire   = NULL;
	VK(a)->img_retire_n = 0;
	(void)vk_lost(a, vk_device_wait_idle(a));
	while (o) {
		VkImageObj *next = o->retire_next;
		image_obj_destroy(a, o);
		o = next;
	}
}

/* After a frame is submitted: each destroyed image and each upload is one
 * frame closer to being let go, with no wait. Every submit waits the fence
 * of the frame MAX_FRAMES_IN_FLIGHT before it, which the queue order makes
 * the end of everything submitted earlier -- the argument vk_retire_tick()
 * makes for a swapchain. */
void vk_images_tick(App *a)
{
	VkImageObj **pp = (VkImageObj **)&VK(a)->img_retire;
	while (*pp) {
		VkImageObj *o = *pp;
		if (--o->retire_left > 0) {
			pp = &o->retire_next;
			continue;
		}
		*pp = o->retire_next;
		VK(a)->img_retire_n--;
		image_obj_destroy(a, o);
	}
	struct VkUpload *u = VK(a)->uploads;
	int kept           = 0;
	for (int i = 0; i < VK(a)->uploads_n; i++) {
		if (--u[i].left > 0)
			u[kept++] = u[i];
		else
			upload_free(a, &u[i]);
	}
	VK(a)->uploads_n = kept;
	/* A one-shot is one of the entries just counted down, so an empty table
	 * means every one submitted has been waited out by the frames after it:
	 * the flag must not outlive it and send the next vk_frames_idle() to the
	 * whole host's queue. */
	if (VK(a)->uploads_n == 0)
		VK(a)->oneshot_pending = false;
}

void vk_image_free(App *a, FnlImage *img)
{
	VkImageObj *o = img->gpu;
	if (!o)
		return;
	img->gpu = NULL;
	/* The command buffer being recorded, or the other frame slot's list
	 * still on the queue, may name the view and the set, which the slot
	 * gives back for a later picture to write. A wait here was the caller's
	 * toggle cost, and a drain of the frame behind it; the object is let go
	 * on the frame countdown instead (vk_images_tick()). Outside a recording
	 * a churn past IMAGE_RETIRE_MAX is drained as it was: nothing open
	 * names the others, and the pool has sets to give back. Inside one the
	 * list cannot be drained, since this frame's draws of them are not
	 * submitted yet. */
	if (!a->overlay_open && VK(a)->img_retire_n >= IMAGE_RETIRE_MAX) {
		/* The list is not empty (the count says so), so this drains, and the
		 * object being destroyed was submitted before it. */
		vk_images_retire(a);
		image_obj_destroy(a, o);
		return;
	}
	o->retire_left    = IMAGE_RETIRE_FRAMES;
	o->retire_next    = VK(a)->img_retire;
	VK(a)->img_retire = o;
	VK(a)->img_retire_n++;
}

/* Every image's device object let go, before the device it names is destroyed
 * (device.c's destroy_device_objects()), leaving each FnlImage with a null
 * gpu -- which is what makes the next device upload its copy again. Destroying
 * on a lost device is legal, and is what the driver's own bookkeeping for the
 * image, its memory and its view needs: vkDestroyDevice() is not a substitute,
 * and leaving them to it leaks those allocations (found by the ASan round).
 * The descriptor set is not freed: the pool it came from is destroyed right
 * after (destroy_overlay_pipelines()), which takes every set with it. */
void vk_images_device_gone(App *a)
{
	for (FnlImage *img = a->images; img; img = img->next) {
		VkImageObj *o = img->gpu;
		if (!o)
			continue;
		img->gpu = NULL;
		vkDestroyImageView(VK(a)->device, o->view, NULL);
		vkDestroyImage(VK(a)->device, o->image, NULL);
		vkFreeMemory(VK(a)->device, o->mem, NULL);
		free(o);
	}
}
