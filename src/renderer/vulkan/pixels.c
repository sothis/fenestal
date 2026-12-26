/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The pixel scene on Vulkan (core/pixels.h): the picture in a host-visible
 * storage buffer of each slot's own, drawn by shaders/pixels.frag through a
 * pipeline for each target the window has a pass for -- or, where the
 * window asks for the scene as a copy (FNL_TARGET_TRANSFER, a software
 * device), made on the CPU into a buffer of the slot's own and copied into
 * the image, only what changed where the image kept the rest.
 *
 * A slot is a swapchain image here, whose recording is kept and submitted
 * again until something moves: what a recording reads is its slot's own
 * buffer, written again only from that slot's next recording, by when its
 * submissions are done (FnlFrame::slot). A larger picture makes the slot's
 * buffer again and points the slot's descriptor set at it, which the
 * recording being made is the only one to name.
 *
 * Built as a caller's scene would be, through the library's public scene
 * layout, and from its own memory search rather than find_memory_type(),
 * whose failure is recorded: a scene that cannot be made is a black one
 * and a line in the log, never the window's failure.
 */

#include "core/app.h"

#include <fenestal/fnl_vulkan.h>

#include "renderer/vulkan/vk_internal.h"

#include "pixels.frag.h"

/* The rectangles one copy writes at most; more are merged into the last. */
#define XFER_RECTS 128

typedef struct {
	/* The picture's region for the shader. */
	VkBuffer buffer;
	VkDeviceMemory memory;
	uint8_t *map;
	size_t cap;
	PixRegion held; /* what `map` holds */
	VkDescriptorSet set;
	/* The copy's pixels, under FNL_TARGET_TRANSFER, and what they hold. */
	VkBuffer xbuf;
	VkDeviceMemory xmem;
	uint32_t *xmap;
	size_t xcap; /* pixels */
	PixSoftSlot made;
} VkPixSlot;

struct VkPixels {
	VkDescriptorSetLayout set_layout;
	VkDescriptorPool pool;
	VkPipelineLayout layout;
	VkPipeline pipeline[FNL_TARGET_COUNT];
	bool target_linear[FNL_TARGET_COUNT];
	/* The copy is offered, in this byte order. */
	bool xfer, xfer_bgra;
	VkPixSlot slots[OVERLAY_MAX_IMAGES];
	/* The scene the last recording on the window itself made, any slot's:
	 * what the damage it reports is measured against. */
	PixSoftSlot last;
	PixRect rects[XFER_RECTS + FNL_VULKAN_SCENE_LOST_MAX];
	VkRect2D dmg[XFER_RECTS];
	VkBufferImageCopy region[XFER_RECTS + FNL_VULKAN_SCENE_LOST_MAX];
};

static bool format_is_linear(VkFormat f)
{
	switch (f) {
	case VK_FORMAT_B8G8R8A8_SRGB:
	case VK_FORMAT_R8G8B8A8_SRGB:
	case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
	case VK_FORMAT_R16G16B16A16_SFLOAT:
		return true;
	default:
		return false;
	}
}

static uint32_t memory_type(const App *a, uint32_t bits,
							VkMemoryPropertyFlags want)
{
	const VkPhysicalDeviceMemoryProperties *mp = &VK(a)->mem_props;
	for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
		if ((bits & (1u << i)) &&
			(mp->memoryTypes[i].propertyFlags & want) == want)
			return i;
	return UINT32_MAX;
}

/* A buffer of `bytes`, host-visible, coherent and mapped for good, in a
 * memory type that also has `prefer` where the device has one and it has
 * room, else in any. The shader's region prefers DEVICE_LOCAL -- a
 * discrete GPU's window onto its own memory, which every fragment's reads
 * then stay on rather than crossing the bus -- and the copy's HOST_CACHED,
 * for the rows the CPU reads back. */
static bool host_buffer(App *a, VkDeviceSize bytes, VkBufferUsageFlags usage,
						VkMemoryPropertyFlags prefer, VkBuffer *buf,
						VkDeviceMemory *mem, void **map)
{
	VkDevice dev = VK(a)->device;
	*buf = VK_NULL_HANDLE;
	*mem = VK_NULL_HANDLE;
	*map = NULL;
	const VkBufferCreateInfo bci = {
		.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.size        = bytes,
		.usage       = usage,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
	};
	if (vkCreateBuffer(dev, &bci, NULL, buf) != VK_SUCCESS) {
		*buf = VK_NULL_HANDLE;
		return false;
	}
	VkMemoryRequirements req;
	vkGetBufferMemoryRequirements(dev, *buf, &req);
	/* Vulkan's bits are int enumerators; the flags are unsigned. */
	const VkMemoryPropertyFlags want =
		(VkMemoryPropertyFlags)VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
		(VkMemoryPropertyFlags)VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	const uint32_t types[2] = {
		memory_type(a, req.memoryTypeBits, want | prefer),
		memory_type(a, req.memoryTypeBits, want),
	};
	/* The preferred heap may be small -- 256 MiB of BAR without resizable
	 * BAR -- and full: an allocation it refuses is tried in the other. */
	for (int i = 0; i < 2 && *mem == VK_NULL_HANDLE; i++) {
		if (types[i] == UINT32_MAX || (i == 1 && types[1] == types[0]))
			continue;
		const VkMemoryAllocateInfo mai = {
			.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
			.allocationSize  = req.size,
			.memoryTypeIndex = types[i],
		};
		if (vkAllocateMemory(dev, &mai, NULL, mem) != VK_SUCCESS)
			*mem = VK_NULL_HANDLE;
	}
	if (*mem == VK_NULL_HANDLE)
		return false;
	if (vkBindBufferMemory(dev, *buf, *mem, 0) != VK_SUCCESS ||
		vkMapMemory(dev, *mem, 0, VK_WHOLE_SIZE, 0, map) != VK_SUCCESS) {
		*map = NULL;
		return false;
	}
	return true;
}

static void buffer_free(App *a, VkBuffer *buf, VkDeviceMemory *mem)
{
	vkDestroyBuffer(VK(a)->device, *buf, NULL);
	vkFreeMemory(VK(a)->device, *mem, NULL);
	*buf = VK_NULL_HANDLE;
	*mem = VK_NULL_HANDLE;
}

/* The slot's region of at least `bytes`, its set pointed at it. */
static bool slot_region(App *a, VkPixSlot *s, size_t bytes)
{
	if (s->cap >= bytes)
		return true;
	buffer_free(a, &s->buffer, &s->memory);
	s->map = NULL;
	s->cap = 0;
	s->held.have = false;
	void *p;
	const VkMemoryPropertyFlags local =
		(VkMemoryPropertyFlags)VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	if (!host_buffer(a, bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, local,
					 &s->buffer, &s->memory, &p)) {
		buffer_free(a, &s->buffer, &s->memory);
		return false;
	}
	s->map = p;
	s->cap = bytes;
	const VkDescriptorBufferInfo info = { s->buffer, 0, VK_WHOLE_SIZE };
	const VkWriteDescriptorSet w = {
		.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.dstSet          = s->set,
		.dstBinding      = 1,
		.descriptorCount = 1,
		.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		.pBufferInfo     = &info,
	};
	vkUpdateDescriptorSets(VK(a)->device, 1, &w, 0, NULL);
	return true;
}

/* The slot's copy of at least `px` pixels. */
static bool slot_copy(App *a, VkPixSlot *s, size_t px)
{
	if (s->xcap >= px)
		return true;
	buffer_free(a, &s->xbuf, &s->xmem);
	s->xmap = NULL;
	s->xcap = 0;
	s->made.valid = false;
	void *p;
	const VkMemoryPropertyFlags cached =
		(VkMemoryPropertyFlags)VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
	if (!host_buffer(a, (VkDeviceSize)px * sizeof(uint32_t),
					 VK_BUFFER_USAGE_TRANSFER_SRC_BIT, cached, &s->xbuf,
					 &s->xmem, &p)) {
		buffer_free(a, &s->xbuf, &s->xmem);
		return false;
	}
	s->xmap = p;
	s->xcap = px;
	return true;
}

static bool make_layouts(App *a, struct VkPixels *p)
{
	VkDevice dev = VK(a)->device;
	const VkDescriptorSetLayoutBinding binding = {
		.binding         = 1, /* pixels.frag's Picture */
		.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		.descriptorCount = 1,
		.stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT,
	};
	const VkDescriptorSetLayoutCreateInfo lci = {
		.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.bindingCount = 1,
		.pBindings    = &binding,
	};
	if (vkCreateDescriptorSetLayout(dev, &lci, NULL, &p->set_layout) !=
		VK_SUCCESS) {
		p->set_layout = VK_NULL_HANDLE;
		return false;
	}
	const VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
										OVERLAY_MAX_IMAGES };
	const VkDescriptorPoolCreateInfo pci = {
		.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.maxSets       = OVERLAY_MAX_IMAGES,
		.poolSizeCount = 1,
		.pPoolSizes    = &size,
	};
	if (vkCreateDescriptorPool(dev, &pci, NULL, &p->pool) != VK_SUCCESS) {
		p->pool = VK_NULL_HANDLE;
		return false;
	}
	VkDescriptorSetLayout layouts[OVERLAY_MAX_IMAGES];
	VkDescriptorSet sets[OVERLAY_MAX_IMAGES];
	for (int i = 0; i < OVERLAY_MAX_IMAGES; i++)
		layouts[i] = p->set_layout;
	const VkDescriptorSetAllocateInfo ai = {
		.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.descriptorPool     = p->pool,
		.descriptorSetCount = OVERLAY_MAX_IMAGES,
		.pSetLayouts        = layouts,
	};
	if (vkAllocateDescriptorSets(dev, &ai, sets) != VK_SUCCESS)
		return false;
	for (int i = 0; i < OVERLAY_MAX_IMAGES; i++)
		p->slots[i].set = sets[i];
	const VkPushConstantRange pcr = { VK_SHADER_STAGE_FRAGMENT_BIT, 0,
									  sizeof(PixPush) };
	const VkPipelineLayoutCreateInfo plci = {
		.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
		.setLayoutCount         = 1,
		.pSetLayouts            = &p->set_layout,
		.pushConstantRangeCount = 1,
		.pPushConstantRanges    = &pcr,
	};
	if (vkCreatePipelineLayout(dev, &plci, NULL, &p->layout) != VK_SUCCESS) {
		p->layout = VK_NULL_HANDLE;
		return false;
	}
	return true;
}

static VkShaderModule module(App *a, const uint32_t *code, size_t bytes)
{
	const VkShaderModuleCreateInfo ci = {
		.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		.codeSize = bytes,
		.pCode    = code,
	};
	VkShaderModule m = VK_NULL_HANDLE;
	if (vkCreateShaderModule(VK(a)->device, &ci, NULL, &m) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return m;
}

/* One triangle, no culling, no depth, no blending, the viewport and the
 * scissor the frame's. */
static VkPipeline make_pipeline(App *a, const struct VkPixels *p,
								const FnlVulkanSceneLayout *l,
								const VkPipelineShaderStageCreateInfo *stages)
{
	const VkPipelineVertexInputStateCreateInfo vi = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
	};
	const VkPipelineInputAssemblyStateCreateInfo ia = {
		.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
		.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
	};
	const VkPipelineViewportStateCreateInfo vp = {
		.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
		.viewportCount = 1,
		.scissorCount  = 1,
	};
	const VkPipelineRasterizationStateCreateInfo rs = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
		.polygonMode = VK_POLYGON_MODE_FILL,
		.cullMode    = VK_CULL_MODE_NONE,
		.lineWidth   = 1.0f,
	};
	const VkPipelineMultisampleStateCreateInfo ms = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
		.rasterizationSamples = l->samples,
	};
	const VkPipelineDepthStencilStateCreateInfo ds = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
	};
	const VkPipelineColorBlendAttachmentState att = {
		.colorWriteMask = (VkColorComponentFlags)VK_COLOR_COMPONENT_R_BIT |
						  (VkColorComponentFlags)VK_COLOR_COMPONENT_G_BIT |
						  (VkColorComponentFlags)VK_COLOR_COMPONENT_B_BIT |
						  (VkColorComponentFlags)VK_COLOR_COMPONENT_A_BIT,
	};
	const VkPipelineColorBlendStateCreateInfo cb = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
		.attachmentCount = 1,
		.pAttachments    = &att,
	};
	const VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT,
									VK_DYNAMIC_STATE_SCISSOR };
	const VkPipelineDynamicStateCreateInfo dy = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
		.dynamicStateCount = 2,
		.pDynamicStates    = dyn,
	};
	const VkGraphicsPipelineCreateInfo gci = {
		.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
		.stageCount          = 2,
		.pStages             = stages,
		.pVertexInputState   = &vi,
		.pInputAssemblyState = &ia,
		.pViewportState      = &vp,
		.pRasterizationState = &rs,
		.pMultisampleState   = &ms,
		.pDepthStencilState  = &ds,
		.pColorBlendState    = &cb,
		.pDynamicState       = &dy,
		.layout              = p->layout,
		.renderPass          = l->render_pass,
		.subpass             = l->subpass,
	};
	VkPipeline out = VK_NULL_HANDLE;
	if (vkCreateGraphicsPipelines(VK(a)->device, VK(a)->pipeline_cache, 1,
								  &gci, NULL, &out) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return out;
}

/* Whether `f` is one a scene's pixels are copied in as, four bytes each, and
 * its order: what FNL_TARGET_TRANSFER is offered for (create_render_pass()).
 * An X server of depth 16 or 30 offers none, but a 5-6-5 or a 10-bit one. */
bool vk_copy_order(VkFormat f, bool *bgra)
{
	switch (f) {
	case VK_FORMAT_B8G8R8A8_SRGB:
	case VK_FORMAT_B8G8R8A8_UNORM:
		*bgra = true;
		return true;
	case VK_FORMAT_R8G8B8A8_SRGB:
	case VK_FORMAT_R8G8B8A8_UNORM:
	case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
	case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
		*bgra = false;
		return true;
	default: return false;
	}
}

/* A pipeline for each target with a pass; and whether the copy is offered,
 * and in which byte order. */
static void make_targets(App *a, struct VkPixels *p)
{
	const uint32_t *vs;
	size_t vs_bytes;
	vk_fullscreen_code(&vs, &vs_bytes);
	VkShaderModule vert = module(a, vs, vs_bytes);
	VkShaderModule frag =
		module(a, pixels_frag_spv, sizeof pixels_frag_spv);
	const VkPipelineShaderStageCreateInfo stages[2] = {
		{ .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		  .stage  = VK_SHADER_STAGE_VERTEX_BIT,
		  .module = vert,
		  .pName  = "main" },
		{ .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		  .stage  = VK_SHADER_STAGE_FRAGMENT_BIT,
		  .module = frag,
		  .pName  = "main" },
	};
	for (int i = 0; i < FNL_TARGET_COUNT; i++) {
		FnlVulkanSceneLayout l;
		if (!fnl_vulkan_scene_layout(a, (FnlSceneTarget)i, &l))
			continue;
		if (i == FNL_TARGET_TRANSFER) {
			p->xfer = vk_copy_order(l.color_format, &p->xfer_bgra);
			continue;
		}
		if (vert == VK_NULL_HANDLE || frag == VK_NULL_HANDLE)
			continue;
		p->target_linear[i] = format_is_linear(l.color_format);
		p->pipeline[i] = make_pipeline(a, p, &l, stages);
		if (p->pipeline[i] == VK_NULL_HANDLE)
			fnl_log(FNL_LOG_WARN,
					"pixels: no pipeline for scene target %d; the picture "
					"is black there", i);
	}
	vkDestroyShaderModule(VK(a)->device, vert, NULL);
	vkDestroyShaderModule(VK(a)->device, frag, NULL);
}

void vk_pixels_lost(App *a)
{
	struct VkPixels *p = VK(a)->pixels;
	if (!p)
		return;
	VkDevice dev = VK(a)->device;
	for (int i = 0; i < FNL_TARGET_COUNT; i++)
		vkDestroyPipeline(dev, p->pipeline[i], NULL);
	for (int i = 0; i < OVERLAY_MAX_IMAGES; i++) {
		VkPixSlot *s = &p->slots[i];
		buffer_free(a, &s->buffer, &s->memory);
		buffer_free(a, &s->xbuf, &s->xmem);
		pixels_region_free(&s->held);
		pixels_slot_free(&s->made);
	}
	pixels_slot_free(&p->last);
	vkDestroyPipelineLayout(dev, p->layout, NULL);
	vkDestroyDescriptorPool(dev, p->pool, NULL);
	vkDestroyDescriptorSetLayout(dev, p->set_layout, NULL);
	free(p);
	VK(a)->pixels = NULL;
}

void vk_pixels_created(App *a)
{
	struct VkPixels *p = calloc(1, sizeof *p);
	if (!p) {
		fnl_log(FNL_LOG_WARN, "pixels: out of memory; the picture is black");
		return;
	}
	VK(a)->pixels = p;
	if (!make_layouts(a, p)) {
		fnl_log(FNL_LOG_WARN, "pixels: could not make the scene's layout; "
							  "the picture is black");
		vk_pixels_lost(a);
		return;
	}
	make_targets(a, p);
}

/* What changed since the last recording's scene on the window, for the
 * library to pass on only that. Not told where it cannot be known, so that
 * it takes all of it. */
static void report_damage(App *a, struct VkPixels *p, const VkRect2D *rect,
						  const PixFrame *f, PixRect pic,
						  FnlPictureFilter filter, bool shader)
{
	if (!VK(a)->dmg_on) {
		p->last.valid = false;
		return;
	}
	const int n = pixels_changes(a, &p->last, (int)rect->extent.width,
								 (int)rect->extent.height, f, pic, filter,
								 shader, p->rects, XFER_RECTS);
	if (n < 0)
		return;
	for (int i = 0; i < n; i++) {
		const PixRect *r = &p->rects[i];
		p->dmg[i] = (VkRect2D){ { rect->offset.x + r->x,
								  rect->offset.y + r->y },
								{ (uint32_t)r->w, (uint32_t)r->h } };
	}
	fnl_vulkan_scene_damage(a, p->dmg, (uint32_t)n);
}

/* The copy target black, whole: where the picture cannot be copied in,
 * since the window's pass loads the rectangle as the copies left it and
 * nothing else writes it. */
static void clear_black(VkCommandBuffer cb, VkImage img)
{
	const VkClearColorValue black = { .float32 = { 0, 0, 0, 1 } };
	const VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0,
										  1 };
	vkCmdClearColorImage(cb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
						 &black, 1, &all);
}

/* FNL_TARGET_TRANSFER's recording: the picture brought up to date in the
 * slot's copy and copied into the scene's rectangle -- where the image
 * still holds what this slot's last copies left, only what changed and
 * what the overlay drew over since -- or the image cleared to black where
 * it cannot be: the copy target is written whole either way. */
static void record_transfer(App *a, struct VkPixels *p, const FnlFrame *fr,
							const PixFrame *f)
{
	VkCommandBuffer cb;
	const VkImage img = VK(a)->scene_image;
	const VkRect2D rect = VK(a)->scene_rect;
	const bool kept = VK(a)->scene_kept && !VK(a)->scene_exposed;
	if (!fnl_vulkan_scene_cmd(a, &cb) || !img)
		return;
	const uint32_t w = rect.extent.width, h = rect.extent.height;
	VkPixSlot *s = fr->slot < OVERLAY_MAX_IMAGES ? &p->slots[fr->slot] : NULL;
	int n = -1;
	if (f && p->xfer && s && slot_copy(a, s, (size_t)w * h)) {
		/* The staging copy survives even where the image does not. */
		n = pixels_soft_draw(a, &s->made, s->xmap, (int)w, (int)h,
							 p->xfer_bgra, f, p->rects, XFER_RECTS);
	}
	if (n < 0) {
		if (s)
			s->made.valid = false;
		p->last.valid = false;
		VK(a)->scene_exposed = true;
		clear_black(cb, img);
		return;
	}
	/* What the overlay drew over since, copied again with what changed,
	 * from the image's pixels to the rectangle's. */
	VkRect2D lost[FNL_VULKAN_SCENE_LOST_MAX];
	const uint32_t n_lost =
		kept ? fnl_vulkan_scene_lost(a, lost, FNL_VULKAN_SCENE_LOST_MAX) : 0;
	if (!kept || n_lost > FNL_VULKAN_SCENE_LOST_MAX) {
		p->rects[0] = (PixRect){ 0, 0, (int)w, (int)h };
		n = 1;
	} else {
		for (uint32_t i = 0; i < n_lost; i++)
			p->rects[n++] = (PixRect){ lost[i].offset.x - rect.offset.x,
									   lost[i].offset.y - rect.offset.y,
									   (int)lost[i].extent.width,
									   (int)lost[i].extent.height };
	}
	for (int i = 0; i < n; i++) {
		const PixRect *r = &p->rects[i];
		p->region[i] = (VkBufferImageCopy){
			.bufferOffset = ((VkDeviceSize)r->y * w + (VkDeviceSize)r->x) *
							sizeof(uint32_t),
			.bufferRowLength  = w,
			.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
			.imageOffset = { rect.offset.x + r->x, rect.offset.y + r->y, 0 },
			.imageExtent = { (uint32_t)r->w, (uint32_t)r->h, 1 },
		};
	}
	if (n)
		vkCmdCopyBufferToImage(cb, s->xbuf, img,
							   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
							   (uint32_t)n, p->region);
	report_damage(a, p, &rect, f, s->made.pic, s->made.filter, false);
}

void vk_pixels_record(App *a, const FnlFrame *fr)
{
	struct VkPixels *p = VK(a)->pixels;
	const PixFrame *f = pixels_take(a);
	/* The picture supersedes the caller's scene, even on a black
	 * fallback. Only its damage describes the final pixels. */
	VK(a)->scene_dmg_set = false;
	VK(a)->scene_dmg_n = 0;
	if (fr->target == FNL_TARGET_TRANSFER && VK(a)->scene_exposed) {
		/* Order the picture or its black clear after the caller's writes. */
		const VkMemoryBarrier writes = {
			.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
			.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		};
		vkCmdPipelineBarrier(VK(a)->scene_cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
							 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &writes,
							 0, NULL, 0, NULL);
	}
	if (!p) {
		/* No objects for the picture: the scene's clear is the black on a
		 * pass, and the copy target is cleared here, its one writer. */
		VkCommandBuffer cb;
		VkImage img;
		bool kept;
		if (fr->target == FNL_TARGET_TRANSFER &&
			fnl_vulkan_scene_cmd(a, &cb) &&
			fnl_vulkan_scene_image(a, &img, &kept))
			clear_black(cb, img);
		return;
	}
	if (fr->target == FNL_TARGET_TRANSFER) {
		record_transfer(a, p, fr, f);
		return;
	}
	VkCommandBuffer cb;
	if (!f || fr->slot >= OVERLAY_MAX_IMAGES ||
		(unsigned)fr->target >= FNL_TARGET_COUNT ||
		!p->pipeline[fr->target] || fr->scene_w_px < 1 ||
		fr->scene_h_px < 1 || !fnl_vulkan_scene_cmd(a, &cb)) {
		/* Nothing drawn: the scene is its clear, black. */
		p->last.valid = false;
		return;
	}
	VkPixSlot *s = &p->slots[fr->slot];
	if (!slot_region(a, s, pixels_region_bytes(f))) {
		fnl_log(FNL_LOG_WARN, "pixels: no buffer for a %dx%d picture; the "
							  "frame is black", f->w, f->h);
		p->last.valid = false;
		return;
	}
	/* Host-coherent: the submit makes the writes visible, whatever they
	 * cover. */
	PixSpan spans[2];
	(void)pixels_region_update(s->map, &s->held, f, spans);
	/* The scene's rectangle again: the program's on_record, run first,
	 * may have left a viewport or scissor of its own (a minimap), and the
	 * shader reads the scene's pixels off the viewport. */
	const VkRect2D sr = VK(a)->scene_rect;
	const VkViewport vp = {
		(float)sr.offset.x, (float)sr.offset.y, (float)sr.extent.width,
		(float)sr.extent.height, 0.0f, 1.0f
	};
	vkCmdSetViewport(cb, 0, 1, &vp);
	vkCmdSetScissor(cb, 0, 1, &sr);
	const PixPush push = pixels_push(a, fr, f, p->target_linear[fr->target]);
	vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
					  p->pipeline[fr->target]);
	vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p->layout, 0,
							1, &s->set, 0, NULL);
	vkCmdPushConstants(cb, p->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
					   sizeof push, &push);
	vkCmdDraw(cb, 3, 1, 0, 0);
	/* Drawn on the window itself, what changed is told as for the copy.
	 * Not under an offscreen target, whose scene is filtered onto the
	 * window. */
	VkRect2D rect;
	if (fr->target == FNL_TARGET_DIRECT && fnl_vulkan_scene_rect(a, &rect)) {
		const PixRect pic = { (int)push.pic_origin[0], (int)push.pic_origin[1],
							  (int)push.pic_size[0], (int)push.pic_size[1] };
		report_damage(a, p, &rect, f, pic, (FnlPictureFilter)push.filter, true);
	} else
		p->last.valid = false;
}
