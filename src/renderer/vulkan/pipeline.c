/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * What the rest of the renderer builds with: the persisted pipeline cache,
 * shader modules, the one pipeline shape and the one render-pass shape the
 * library uses, memory types, attachment images, the per-image instance
 * buffers and the one-shot transfer.
 */

#include "core/app.h"

#include "renderer/vulkan/vk_internal.h"

/* The cache file's two host calls, as each C library names them. */
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define CACHE_MKDIR(path) _mkdir(path)
#define CACHE_GETPID()    _getpid()
#else
#include <sys/stat.h>
#include <unistd.h>
#define CACHE_MKDIR(path) mkdir((path), 0700)
#define CACHE_GETPID()    getpid()
#endif

/* ---- the cache (persisted so shader compiles are paid once) ------------ */

/* One file a device, named for the library rather than the caller and for
 * the device's own cache UUID: a driver keys its entries by shader hash,
 * so two Fenestal programs warm the same cache, and a caller's own
 * pipelines land in it through fnl_vulkan_gpu(). A driver takes only a
 * blob of its own UUID's, so one file for every device would hold the
 * last device's alone, and a window moved between two -- an NVIDIA GPU
 * between NVK and NVIDIA's driver -- would compile afresh at every move.
 *
 * `make_dir` creates the leaf directory, for the writer. Its result is
 * ignored: "already there" is the usual answer, and any other failure shows
 * at the fopen. */
static bool pipeline_cache_path(App *a, char *buf, size_t n, bool make_dir)
{
	const char *dir, *sub = "";
#ifdef _WIN32
	const char sep = '\\';
	dir = getenv("LOCALAPPDATA");
#else
	const char sep = '/';
	dir = getenv("XDG_CACHE_HOME");
	if (!dir || !dir[0]) {
		dir = getenv("HOME");
		sub = "/.cache";
	}
#endif
	if (!dir || !dir[0])
		return false;

	const int len = snprintf(buf, n, "%s%s", dir, sub);
	if (len < 0 || (size_t)len >= n)
		return false;
	if (make_dir)
		(void)CACHE_MKDIR(buf);
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(VK(a)->phys, &props);
	char uuid[2 * VK_UUID_SIZE + 1];
	for (size_t i = 0; i < VK_UUID_SIZE; i++)
		snprintf(uuid + 2 * i, sizeof uuid - 2 * i, "%02x",
				 props.pipelineCacheUUID[i]);
	const int more = snprintf(buf + len, n - (size_t)len,
							  "%cfenestal.pipeline_cache-%s", sep, uuid);
	return more >= 0 && (size_t)more < n - (size_t)len;
}

/* The blob read at startup, as a size and a hash (FNV-1a over eight bytes a
 * step: a cache is megabytes, and the byte-serial form is a multiply a byte
 * at startup and again at exit) rather than a kept copy: the size says at
 * exit whether the run compiled anything (save_pipeline_cache()), and the
 * two whether the file was written since (merge_cache_file()). The
 * window's (RendererState::cache_loaded_*): two windows on one device share
 * the file but each reads it, and each compares against what it read. */

static uint64_t blob_hash(const void *data, size_t n)
{
	const unsigned char *p = data;
	uint64_t h = 0xcbf29ce484222325ull;
	size_t i = 0;
	for (; i + 8 <= n; i += 8) {
		uint64_t w;
		memcpy(&w, p + i, sizeof w);
		h = (h ^ w) * 0x100000001b3ull;
		h ^= h >> 29; /* the word's high bytes reach the low ones */
	}
	for (; i < n; i++)
		h = (h ^ p[i]) * 0x100000001b3ull;
	return h;
}

/* The cache file's bytes, NULL where there is none or it is not to be
 * trusted by size. */
static void *read_cache_file(App *a, size_t *size)
{
	void *data = NULL;
	char path[512];
	*size = 0;
	if (!pipeline_cache_path(a, path, sizeof path, false))
		return NULL;
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	/* fseek and not rewind back to the start: rewind cannot say that it
	 * failed, and a read from wherever the stream was left is a cache of the
	 * wrong bytes. */
	long sz = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
	/* Bounded: the file is only semi-trusted, and the malloc happens before
	 * the driver validates the header. A real cache is a few MB. */
	if (sz > 0 && sz <= 64l * 1024 * 1024 && fseek(f, 0, SEEK_SET) == 0) {
		data = malloc((size_t)sz);
		if (data && fread(data, 1, (size_t)sz, f) == (size_t)sz)
			*size = (size_t)sz;
		else {
			free(data);
			data = NULL;
		}
	}
	fclose(f);
	return data;
}

/* What another window or program saved since this one read the file is in the
 * file and not in this window's cache, and this window's save replaces it:
 * the pipelines it compiled would be taken back out. So the file as it
 * stands is merged in first, unless it is what was read. A file the driver
 * refuses is left out of the merge, as at startup. */
static void merge_cache_file(App *a)
{
	size_t sz;
	void *data = read_cache_file(a, &sz);
	if (data && (sz != VK(a)->cache_loaded_size ||
				 blob_hash(data, sz) != VK(a)->cache_loaded_hash)) {
		const VkPipelineCacheCreateInfo ci = {
			.sType           = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
			.initialDataSize = sz,
			.pInitialData    = data,
		};
		VkPipelineCache other = VK_NULL_HANDLE;
		if (vkCreatePipelineCache(VK(a)->device, &ci, NULL, &other) ==
			VK_SUCCESS) {
			(void)vkMergePipelineCaches(VK(a)->device, VK(a)->pipeline_cache,
										1, &other);
			vkDestroyPipelineCache(VK(a)->device, other, NULL);
		}
	}
	free(data);
}

FnlResult create_pipeline_cache(App *a)
{
	size_t initial_size = 0;
	void *initial       = read_cache_file(a, &initial_size);
	VK(a)->cache_loaded_size = initial_size;
	VK(a)->cache_loaded_hash = blob_hash(initial, initial_size);

	VkPipelineCacheCreateInfo ci = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
		.initialDataSize = initial_size,
		.pInitialData = initial,
	};
	/* The read-back block is this function's, so no VK_TRY. Made aside and
	 * taken on success, as every handle is: a refused create's out
	 * parameter may be anything, and the teardown destroys it. */
	VkPipelineCache cache = VK_NULL_HANDLE;
	VkResult pc = vkCreatePipelineCache(VK(a)->device, &ci, NULL, &cache);
	if (pc != VK_SUCCESS && initial_size > 0) {
		/* A persisted cache the driver will not take -- another driver
		 * version's, or a header this one reads as damaged -- would
		 * otherwise keep the renderer from opening for the file's life.
		 * One line and a cache made afresh; the save rewrites the file. */
		fnl_log(FNL_LOG_WARN,
				"the pipeline cache file was refused (%d); one is made "
				"afresh",
				(int)pc);
		VK(a)->cache_loaded_size = 0;
		VK(a)->cache_loaded_hash = 0;
		ci.initialDataSize       = 0;
		ci.pInitialData          = NULL;
		cache = VK_NULL_HANDLE;
		pc = vkCreatePipelineCache(VK(a)->device, &ci, NULL, &cache);
	}
	VK(a)->pipeline_cache = pc == VK_SUCCESS ? cache : VK_NULL_HANDLE;
	free(initial);
	return VKR(pc);
}

void save_pipeline_cache(App *a)
{
	if (VK(a)->pipeline_cache == VK_NULL_HANDLE)
		return;
	merge_cache_file(a);
	size_t sz = 0;
	if (vkGetPipelineCacheData(VK(a)->device, VK(a)->pipeline_cache, &sz,
							   NULL) != VK_SUCCESS || sz == 0)
		return;
	void *data = malloc(sz);
	if (!data)
		return;
	/* Written only where the blob grew: a driver keeps an entry for each
	 * pipeline it compiled, keyed by its shaders, so a run that compiled
	 * nothing new -- the merge above brought nothing in -- has the size it
	 * loaded. Its bytes are no test of that: anv lays its entries out in
	 * another order each run, 2,198,143 bytes with a new hash at each of six
	 * exits on schenker, and compared so the file was written at every
	 * exit, 25 to 125 ms of it. */
	if (vkGetPipelineCacheData(VK(a)->device, VK(a)->pipeline_cache, &sz,
							   data) == VK_SUCCESS &&
		sz != VK(a)->cache_loaded_size) {
		/* Written beside the target and renamed over it: another Fenestal
		 * program shares the file, and a reader must find the old cache or
		 * the new one, never part of either. The pid keeps two programs from
		 * sharing the temporary, and the window keeps two of one program's
		 * -- which share the pid -- from sharing it as well. */
		char path[512], tmp[560];
		FILE *f = NULL;
		if (pipeline_cache_path(a, path, sizeof path, true) &&
			snprintf(tmp, sizeof tmp, "%s.%ld-%llx.tmp", path,
					 (long)CACHE_GETPID(),
					 (unsigned long long)(uintptr_t)a) < (int)sizeof tmp)
			f = fopen(tmp, "wb");
		if (f) {
			/* Both calls are checked because fwrite can succeed into a buffer
			 * that fclose then fails to flush. */
			bool ok = fwrite(data, 1, sz, f) == sz;
			if (fclose(f) != 0)
				ok = false;
#ifdef _WIN32
			/* rename() does not replace an existing file there. */
			if (ok)
				remove(path);
#endif
			if (!ok || rename(tmp, path) != 0)
				remove(tmp);
		}
	}
	free(data);
}

/* ---- shaders and pipelines --------------------------------------------- */

/* Every module and pipeline is asked for inside create_device_objects()'s
 * batch, the one place they are made: a module or a pipeline the batch has
 * no room for is no module, and the batch fails as `full`. */
VkShaderModule make_shader(App *a, const uint32_t *code, size_t bytes)
{
	PipelineBatch *b = VK(a)->pipes;
	FNL_ASSERT(b != NULL);
	if (!b || b->n_modules >= PIPELINE_MODULES_MAX) {
		if (b)
			b->full = true;
		return VK_NULL_HANDLE;
	}
	VkShaderModuleCreateInfo ci = {
		.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		.codeSize = bytes,
		.pCode = code,
	};
	VkShaderModule mod;
	VK_TRY_NULL(vkCreateShaderModule(VK(a)->device, &ci, NULL, &mod));
	b->modules[b->n_modules++] = mod;
	return mod;
}

/* All three overlay pipelines (solid rectangles, antialiased strokes, text)
 * want exactly the same fixed-function state and differ only in their shaders,
 * their instance stream and how they blend, so the state lives here once. */
static VkPipeline overlay_pipeline(App *a, VkRenderPass pass,
								   VkShaderModule vert, VkShaderModule frag,
								   VkPipelineLayout layout, uint32_t stride,
								   const VkVertexInputAttributeDescription *va,
								   uint32_t n_va, OverlayBlend blend,
								   uint32_t n_color)
{
	/* make_shader() reports failure as VK_NULL_HANDLE, and passing one on is
	 * invalid usage (VUID-VkPipelineShaderStageCreateInfo-module-parameter)
	 * rather than an error returned. */
	if (vert == VK_NULL_HANDLE || frag == VK_NULL_HANDLE)
		return VK_NULL_HANDLE;

	VkPipelineShaderStageCreateInfo stages[2] = {
		{ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		  .stage = VK_SHADER_STAGE_VERTEX_BIT,
		  .module = vert, .pName = "main" },
		{ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		  .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
		  .module = frag, .pName = "main" },
	};

	/* One instance per primitive through this binding; the fetch and the
	 * filter pass n_va = 0 and nothing is bound. */
	VkVertexInputBindingDescription vb = {
		.binding = 0, .stride = stride,
		.inputRate = VK_VERTEX_INPUT_RATE_INSTANCE };
	VkPipelineVertexInputStateCreateInfo vin = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
		.vertexBindingDescriptionCount = n_va ? 1u : 0u,
		.pVertexBindingDescriptions = n_va ? &vb : NULL,
		.vertexAttributeDescriptionCount = n_va,
		.pVertexAttributeDescriptions = n_va ? va : NULL };
	/* A strip for the quads -- the corners are the low two bits of the index
	 * -- and a list for the covering triangle. */
	VkPipelineInputAssemblyStateCreateInfo ia = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
		.topology = n_va ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
						 : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
	VkPipelineViewportStateCreateInfo vp = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
		.viewportCount = 1, .scissorCount = 1 };
	VkPipelineRasterizationStateCreateInfo rs = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
		.polygonMode = VK_POLYGON_MODE_FILL,
		.cullMode = VK_CULL_MODE_NONE,
		.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
		.lineWidth = 1.0f };
	/* Every pass these run in is single-sampled. */
	VkPipelineMultisampleStateCreateInfo ms = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
		.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };

	/* The pass carries a depth attachment, so the state is mandatory; the
	 * overlay must neither test nor write it. */
	VkPipelineDepthStencilStateCreateInfo ds = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
		.depthTestEnable = VK_FALSE,
		.depthWriteEnable = VK_FALSE,
		.depthCompareOp = VK_COMPARE_OP_ALWAYS };

	/* Straight alpha for colour; on an _SRGB surface the hardware blends in
	 * linear, which the linearised palette (app_palette_init) expects. NONE is
	 * the solid rectangles: they stand in for vkCmdClearAttachments, so they
	 * write rather than blend. DUAL_SRC takes the weight per channel from the
	 * fragment shader's second output.
	 *
	 * Alpha is "over" as well -- ONE / ONE_MINUS_SRC_ALPHA, never ONE / ZERO.
	 * The surface is pre-multiplied while windowed, so the alpha channel is
	 * the window's transparency, and replacing it would stamp each fragment's
	 * coverage into it as a hole. The dual-source path takes it from the
	 * second output's alpha for the same reason: its first output is alpha 1.
	 * DESIGN *Composite alpha*. */
	const bool dual_src = (blend == OVERLAY_BLEND_DUAL_SRC);
	/* CONSTANT is the cover (vk_overlay_cover()): the whole frame read
	 * back before a move, weighted by one blend constant a draw and
	 * leaving the alpha channel as it is, which is opaque inside the
	 * window and the ring's zero outside it. The constant's colour and not
	 * its alpha, the weight in all four (vk_overlay_cover()): MoltenVK's
	 * portability subset has no constant-alpha factors
	 * (constantAlphaColorBlendFactors), and the colour ones are core. */
	const bool constant = (blend == OVERLAY_BLEND_CONSTANT);
	VkPipelineColorBlendAttachmentState cba = {
		.blendEnable = blend != OVERLAY_BLEND_NONE,
		.srcColorBlendFactor = constant ? VK_BLEND_FACTOR_CONSTANT_COLOR
							 : dual_src ? VK_BLEND_FACTOR_SRC1_COLOR
										: VK_BLEND_FACTOR_SRC_ALPHA,
		.dstColorBlendFactor = constant
								   ? VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR
							 : dual_src ? VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR
										: VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
		.colorBlendOp = VK_BLEND_OP_ADD,
		.srcAlphaBlendFactor = constant ? VK_BLEND_FACTOR_ZERO
							 : dual_src ? VK_BLEND_FACTOR_SRC1_ALPHA
										: VK_BLEND_FACTOR_ONE,
		.dstAlphaBlendFactor = constant ? VK_BLEND_FACTOR_ONE
							 : dual_src ? VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA
										: VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
		.alphaBlendOp = VK_BLEND_OP_ADD,
		.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
						  VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT };
	/* A second attachment is written as the first: only BLEND_NONE has
	 * one (make_post_pipeline()), and a blend state differing per
	 * attachment would want independentBlend. */
	const VkPipelineColorBlendAttachmentState cbas[2] = { cba, cba };
	VkPipelineColorBlendStateCreateInfo cb = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
		.attachmentCount = n_color == 2 ? 2u : 1u, .pAttachments = cbas };

	VkDynamicState dyn_states[3] = { VK_DYNAMIC_STATE_VIEWPORT,
									 VK_DYNAMIC_STATE_SCISSOR,
									 VK_DYNAMIC_STATE_BLEND_CONSTANTS };
	VkPipelineDynamicStateCreateInfo dyn = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
		.dynamicStateCount = constant ? 3u : 2u,
		.pDynamicStates = dyn_states };

	VkGraphicsPipelineCreateInfo gci = {
		.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
		.stageCount = 2, .pStages = stages,
		.pVertexInputState = &vin,
		.pInputAssemblyState = &ia,
		.pViewportState = &vp,
		.pRasterizationState = &rs,
		.pMultisampleState = &ms,
		.pDepthStencilState = &ds,
		.pColorBlendState = &cb,
		.pDynamicState = &dyn,
		.layout = layout,
		.renderPass = pass,
		.subpass = 0 };

	VkPipeline pipeline;
	VK_TRY_NULL(vkCreateGraphicsPipelines(VK(a)->device, VK(a)->pipeline_cache,
										  1, &gci, NULL, &pipeline));
	return pipeline;
}

static void pipeline_ask(App *a, VkPipeline *out, const char *name,
						 VkRenderPass pass, VkShaderModule vert,
						 VkShaderModule frag, VkPipelineLayout layout,
						 uint32_t stride,
						 const VkVertexInputAttributeDescription *va,
						 uint32_t n_va, OverlayBlend blend, uint32_t n_color)
{
	*out             = VK_NULL_HANDLE;
	PipelineBatch *b = VK(a)->pipes;
	FNL_ASSERT(b != NULL);
	if (!b || b->n_jobs >= PIPELINE_JOBS_MAX || n_va > PIPELINE_VA_MAX) {
		if (b)
			b->full = true;
		return;
	}
	PipelineJob *j = &b->jobs[b->n_jobs++];
	*j = (PipelineJob){ .a = a, .name = name, .out = out, .pass = pass,
						.vert = vert, .frag = frag, .layout = layout,
						.stride = stride, .n_va = n_va, .n_color = n_color,
						.blend = blend };
	for (uint32_t i = 0; i < n_va; i++)
		j->va[i] = va[i];
}

void make_overlay_pipeline(App *a, VkPipeline *out, const char *name,
						   VkRenderPass pass, VkShaderModule vert,
						   VkShaderModule frag, VkPipelineLayout layout,
						   uint32_t stride,
						   const VkVertexInputAttributeDescription *va,
						   uint32_t n_va, OverlayBlend blend)
{
	pipeline_ask(a, out, name, pass, vert, frag, layout, stride, va, n_va,
				 blend, 1);
}

void make_post_pipeline(App *a, VkPipeline *out, const char *name,
						VkRenderPass pass, VkShaderModule vert,
						VkShaderModule frag, VkPipelineLayout layout,
						uint32_t n_color)
{
	pipeline_ask(a, out, name, pass, vert, frag, layout, 0, NULL, 0,
				 OVERLAY_BLEND_NONE, n_color);
}

static void *pipeline_job(void *arg)
{
	PipelineJob *j = arg;
	j->built = overlay_pipeline(j->a, j->pass, j->vert, j->frag, j->layout,
								j->stride, j->n_va ? j->va : NULL, j->n_va,
								j->blend, j->n_color);
	return NULL;
}

/* Side by side, as Direct3D 12's states are (d3d_create_overlay()): a driver
 * compiles each pipeline's shaders as it is made, one after another, and a
 * creation is free-threaded against one device and one cache, which Vulkan
 * synchronises itself. Measured 2026-12-04, the nine one after another at
 * the open: 71 ms on schenker's Intel GPU and 179 on its NVIDIA one with no
 * shader cache, and on fpbox's lavapipe, which compiles them at every open
 * whatever its cache holds, 99 ms -- MLAA's two 32 of it. The first is this
 * thread's, and a thread that will not start leaves its pipeline to this
 * one. */
FnlResult build_pipelines(App *a, PipelineBatch *b, bool build)
{
	FnlResult rc = FNL_OK;
	if (build) {
		FnlThread workers[PIPELINE_JOBS_MAX];
		bool started[PIPELINE_JOBS_MAX] = { false };
		for (int i = 1; i < b->n_jobs; i++)
			started[i] =
				fnl_thread_start(&workers[i], pipeline_job, &b->jobs[i]);
		if (b->n_jobs > 0)
			pipeline_job(&b->jobs[0]);
		for (int i = 1; i < b->n_jobs; i++) {
			if (started[i])
				fnl_thread_join(workers[i]);
			else
				pipeline_job(&b->jobs[i]);
		}
		for (int i = 0; i < b->n_jobs; i++) {
			*b->jobs[i].out = b->jobs[i].built;
			if (rc == FNL_OK && b->jobs[i].built == VK_NULL_HANDLE)
				rc = fnl_fail(FNL_ERR_SYSTEM, "the %s pipeline did not build",
							  b->jobs[i].name);
		}
		if (rc == FNL_OK && b->full)
			rc = fnl_fail(FNL_ERR_SYSTEM,
						  "more pipelines were asked for than %d, or modules "
						  "than %d",
						  PIPELINE_JOBS_MAX, PIPELINE_MODULES_MAX);
	}
	for (int i = 0; i < b->n_modules; i++)
		vkDestroyShaderModule(VK(a)->device, b->modules[i], NULL);
	b->n_modules = 0;
	b->n_jobs    = 0;
	return rc;
}

/* ---- memory ------------------------------------------------------------- */

/* The index comes back through `out` because every uint32_t is a legal index.
 * The failure returns FNL_ERR_NO_DEVICE by name rather than fnl_fail()'s
 * result: only a constant lets the compiler pair FNL_OK with the write to
 * *out, and the callers otherwise warn -Wmaybe-uninitialized. fnl_fail() is
 * warn_unused_result, which a cast to void does not satisfy in GCC, hence the
 * bound `rc`. */
FnlResult find_memory_type(App *a, uint32_t bits, VkMemoryPropertyFlags props,
						   uint32_t *out)
{
	const VkPhysicalDeviceMemoryProperties *mp = &VK(a)->mem_props;
	for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
		if ((bits & (1u << i)) &&
			(mp->memoryTypes[i].propertyFlags & props) == props) {
			*out = i;
			return FNL_OK;
		}
	const FnlResult rc =
		fnl_fail(FNL_ERR_NO_DEVICE,
				 "no memory type matches bits 0x%x with properties 0x%x",
				 bits, (unsigned)props);
	(void)rc;
	return FNL_ERR_NO_DEVICE;
}

/* The first lazily allocated memory type among `bits`. A desktop GPU has
 * none; a tiler keeps a never-stored attachment in it. */
static bool lazy_memory_type(const App *a, uint32_t bits, uint32_t *type_out)
{
	const VkPhysicalDeviceMemoryProperties *mp = &VK(a)->mem_props;
	for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
		if ((bits & (1u << i)) &&
			(mp->memoryTypes[i].propertyFlags &
			 VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)) {
			*type_out = i;
			return true;
		}
	return false;
}

/* ---- images, views, framebuffers ---------------------------------------- */

VkResult make_image_view(App *a, VkImage image, VkFormat fmt,
						 VkImageAspectFlags aspect, VkImageView *out)
{
	VkImageViewCreateInfo ci = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.image = image,
		.viewType = VK_IMAGE_VIEW_TYPE_2D,
		.format = fmt,
		.subresourceRange = {
			.aspectMask = aspect,
			.levelCount = 1,
			.layerCount = 1,
		},
	};
	VkResult r = vkCreateImageView(VK(a)->device, &ci, NULL, out);
	if (r != VK_SUCCESS)
		*out = VK_NULL_HANDLE;     /* undefined on failure, so say it */
	return r;
}

VkResult make_framebuffer(App *a, VkRenderPass pass, uint32_t n_views,
						  const VkImageView *views, uint32_t w, uint32_t h,
						  VkFramebuffer *out)
{
	VkFramebufferCreateInfo ci = {
		.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
		.renderPass = pass,
		.attachmentCount = n_views,
		.pAttachments = views,
		.width = w, .height = h, .layers = 1,
	};
	VkResult r = vkCreateFramebuffer(VK(a)->device, &ci, NULL, out);
	if (r != VK_SUCCESS)
		*out = VK_NULL_HANDLE;
	return r;
}

void destroy_target_image(App *a, TargetImage *t)
{
	vkDestroyImageView(VK(a)->device, t->view, NULL);
	vkDestroyImage(VK(a)->device, t->image, NULL);
	vkFreeMemory(VK(a)->device, t->mem, NULL);
	t->view  = VK_NULL_HANDLE;
	t->image = VK_NULL_HANDLE;
	t->mem   = VK_NULL_HANDLE;
}

/* The device is asked twice for lazy memory: with every type allowed, to
 * decide whether the transient usage bit is worth adding, and again against
 * the memoryTypeBits the image came back with.
 *
 * Quiet on failure: this is the allocation a user gesture can make arbitrarily
 * large, and a refusal is answered by drawing without the target. */
bool create_target_image(App *a, uint32_t w, uint32_t h, VkFormat fmt,
						 VkSampleCountFlagBits samples,
						 VkImageUsageFlags usage, bool lazy, TargetImage *t)
{
	t->image = VK_NULL_HANDLE;
	t->mem   = VK_NULL_HANDLE;
	t->view  = VK_NULL_HANDLE;
	/* A zero extent is no image at all: vkCreateImage would be asked for one,
	 * which is invalid usage. A target the caller could not size is simply
	 * not built, and left empty as every refusal is, so destroying it does
	 * nothing. */
	if (w == 0 || h == 0)
		return false;
	/* Nor is one past the device's limit asked for, which is invalid usage
	 * too and not an error every driver returns: fnl_set_supersample()
	 * multiplies the window's size. */
	if (w > VK(a)->max_target_side || h > VK(a)->max_target_side)
		return false;
	const bool depth =
		(usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
	uint32_t type = 0;
	const bool want_lazy = lazy && lazy_memory_type(a, ~0u, &type);

	VkImageCreateInfo ici = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.imageType = VK_IMAGE_TYPE_2D,
		.format = fmt,
		.extent = { w, h, 1 },
		.mipLevels = 1,
		.arrayLayers = 1,
		.samples = samples,
		.tiling = VK_IMAGE_TILING_OPTIMAL,
		.usage = usage | (want_lazy ? VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT
									: 0u),
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
	};
	if (vkCreateImage(VK(a)->device, &ici, NULL, &t->image) != VK_SUCCESS) {
		t->image = VK_NULL_HANDLE;   /* undefined on failure, so say it */
		return false;
	}

	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(VK(a)->device, t->image, &req);
	/* No matching memory type at all is a device that cannot run this, not
	 * one out of room -- but every caller already copes with a refusal, so it
	 * joins that path. */
	bool ok = (want_lazy && lazy_memory_type(a, req.memoryTypeBits, &type)) ||
			  find_memory_type(a, req.memoryTypeBits,
							   VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &type) >= 0;
	VkMemoryAllocateInfo mai = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = req.size,
		.memoryTypeIndex = type,
	};
	if (ok) {
		ok = vkAllocateMemory(VK(a)->device, &mai, NULL, &t->mem) == VK_SUCCESS;
		if (!ok)
			t->mem = VK_NULL_HANDLE;
	}
	if (ok)
		ok = vkBindImageMemory(VK(a)->device, t->image, t->mem, 0) ==
			 VK_SUCCESS;
	if (ok)
		ok = make_image_view(a, t->image, fmt,
							 depth ? VK_IMAGE_ASPECT_DEPTH_BIT
								   : VK_IMAGE_ASPECT_COLOR_BIT,
							 &t->view) == VK_SUCCESS;
	if (!ok)
		destroy_target_image(a, t);
	return ok;
}

/* ---- render passes ------------------------------------------------------- */

/* The renderer's passes as one shape with PassDesc's switches: the window's
 * (depth, cleared, presented), the scene's (depth, cleared, sampled, at one
 * sample or several, the depth kept for TAAU or not), MLAA's and the
 * resolve's (colour only, overwritten, sampled) and HDR's encode. A
 * pipeline is only compatible with the pass these produce, dependencies
 * included, so the masks below are not to be tidied. A multisampled colour is
 * never stored: the resolve is what leaves the pass.
 *
 * The dependency in orders this frame's first writes after what the last
 * frame did with the same attachments:
 *
 *   the fetch that read a sampled result      FRAGMENT_SHADER / SHADER_READ
 *   the last pass's colour writes, if cleared COLOR_ATTACHMENT_OUTPUT / WRITE
 *   the last pass's depth writes              the two FRAGMENT_TESTS / WRITE
 *
 * The depth line is what lets one depth image serve every frame in flight;
 * without it sync validation reports WRITE_AFTER_WRITE on the clear. The
 * dependency out puts this frame's colour writes -- the resolve and the final
 * layout change included -- before what comes next: the fetch, for a sampled
 * result, and for the window the readback's copy (record_readback()). The
 * window's cannot be left to the implicit one: its second scope is
 * BOTTOM_OF_PIPE, which there means no stage, so no barrier chains on it and
 * sync validation reports the copy reading the image under the layout change.
 * A present waits on the submit's semaphore, which this does not delay. */
VkRenderPass make_render_pass(App *a, const PassDesc *d)
{
	const bool ms = d->samples != VK_SAMPLE_COUNT_1_BIT;
	const VkImageLayout result =
		d->sampled ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
				   : vk_window_layout(a);
	/* HDR's window pass and every scene pass are the renderer's colour
	 * format; the encode pass, and every SDR pass, the swapchain's. */
	const VkFormat colour = d->format != VK_FORMAT_UNDEFINED
								? d->format
								: VK(a)->surf_format.format;

	VkAttachmentDescription attachments[4];
	uint32_t n = 0;
	/* The second colour attachment is the single-sampled pass's alone. */
	const bool two = d->second != VK_FORMAT_UNDEFINED && !ms;

	const VkAttachmentDescription colour_att = {
		.format = colour,
		.samples = d->samples,
		.loadOp = d->load    ? VK_ATTACHMENT_LOAD_OP_LOAD
				  : d->clear ? VK_ATTACHMENT_LOAD_OP_CLEAR
							 : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
		.storeOp = ms ? VK_ATTACHMENT_STORE_OP_DONT_CARE
					  : VK_ATTACHMENT_STORE_OP_STORE,
		.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
		.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
		.initialLayout = d->load ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
								 : VK_IMAGE_LAYOUT_UNDEFINED,
		.finalLayout = ms ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : result,
	};
	attachments[n++] = colour_att;
	VkAttachmentReference color_ref[2] = {
		{ .attachment = 0, .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL },
		{ .attachment = 1, .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL },
	};
	if (two) {
		VkAttachmentDescription second_att = colour_att;
		second_att.format                  = d->second;
		attachments[n++]                   = second_att;
	}

	VkAttachmentReference depth_ref = {
		.attachment = n,
		.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
	};
	if (d->depth) {
		const VkAttachmentDescription depth_att = {
			.format = VK(a)->depth_format,
			.samples = d->samples,
			/* The loading twin's scene is a copy, which tests no depth,
			 * and a clear of it is a full-resolution write a frame. */
			.loadOp = d->load ? VK_ATTACHMENT_LOAD_OP_DONT_CARE
							  : VK_ATTACHMENT_LOAD_OP_CLEAR,
			/* A depth nothing reads is never stored, and asking for it
			 * would cost a full-resolution write on every frame. Only
			 * the mode that compares against it keeps it, and that pass
			 * leaves it in the read-only layout its reader names. */
			.storeOp = d->depth_sampled ? VK_ATTACHMENT_STORE_OP_STORE
									: VK_ATTACHMENT_STORE_OP_DONT_CARE,
			.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
			.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
			.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
			.finalLayout = d->depth_sampled
							 ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
							 : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
		};
		attachments[n++] = depth_att;
	}

	VkAttachmentReference resolve_ref = {
		.attachment = n,
		.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
	};
	if (ms) {
		const VkAttachmentDescription resolve_att = {
			.format = colour,
			.samples = VK_SAMPLE_COUNT_1_BIT,
			.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,   /* fully written */
			.storeOp = VK_ATTACHMENT_STORE_OP_STORE,
			.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
			.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
			.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
			.finalLayout = result,
		};
		attachments[n++] = resolve_att;
	}

	VkSubpassDescription subpass = {
		.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
		.colorAttachmentCount = two ? 2u : 1u,
		.pColorAttachments = color_ref,
		.pResolveAttachments = ms ? &resolve_ref : NULL,
		.pDepthStencilAttachment = d->depth ? &depth_ref : NULL,
	};

	const VkPipelineStageFlags depth_stages =
		d->depth ? VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
				   VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
				 : 0u;
	const VkAccessFlags depth_write =
		d->depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0u;
	/* A pass with none of the three lines above -- HDR's encode, which
	 * neither clears nor is sampled and has no depth -- still names a
	 * stage: a zero mask is invalid without synchronization2, and colour
	 * output is where the submit waits the acquire's semaphore, so the
	 * swapchain image's transition is ordered behind the acquire as the
	 * SDR window pass's is by its clear. */
	VkPipelineStageFlags src_stages =
		(d->sampled ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : 0u) |
		(d->clear ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT : 0u) |
		depth_stages;
	if (!src_stages)
		src_stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	VkSubpassDependency deps[2] = {
		{
			.srcSubpass = VK_SUBPASS_EXTERNAL,
			.dstSubpass = 0,
			.srcStageMask = src_stages,
			.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
							depth_stages,
			.srcAccessMask =
				(d->sampled ? VK_ACCESS_SHADER_READ_BIT : 0u) |
				(d->clear ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : 0u) |
				depth_write,
			.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
							 depth_write,
		},
		{
			.srcSubpass = 0,
			.dstSubpass = VK_SUBPASS_EXTERNAL,
			/* The depth's too, where there is one: a pass that stores it
			 * transitions it for its reader (either the read-only layout a
			 * sampler wants or the attachment layout the next frame starts
			 * from), and that transition and the store are the subpass's
			 * writes. Colour alone left the following pass's depth read
			 * unordered behind them. */
			.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
							depth_stages,
			.dstStageMask = d->sampled ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
									   : VK_PIPELINE_STAGE_TRANSFER_BIT,
			.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | depth_write,
			.dstAccessMask = d->sampled ? VK_ACCESS_SHADER_READ_BIT
										: VK_ACCESS_TRANSFER_READ_BIT,
		},
	};
	VkRenderPassCreateInfo ci = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
		.attachmentCount = n,
		.pAttachments = attachments,
		.subpassCount = 1,
		.pSubpasses = &subpass,
		.dependencyCount = 2,
		.pDependencies = deps,
	};
	VkRenderPass pass;
	VK_TRY_NULL(vkCreateRenderPass(VK(a)->device, &ci, NULL, &pass));
	return pass;
}

/* ---- instance buffers --------------------------------------------------- */

/* One per swapchain image for each overlay stream: host-visible, coherent and
 * mapped for the life of the device, so recording writes instances straight in
 * and the submit publishes them. Device-scoped, not swapchain-scoped: a
 * rebuild's retired command buffers still name them.
 *
 * One allocation and one mapping for the set, strided by the buffers'
 * alignment. Unwinds through one label, since each call leaves the ones
 * before it owned by nobody. */
FnlResult create_instance_buffers(App *a, VkDeviceSize bytes,
								  VkBufferUsageFlags usage,
								  VkMemoryPropertyFlags prefer, uint32_t count,
								  VkBuffer *buf, VkDeviceMemory *mem,
								  void **map)
{
	FnlResult rc;
	uint32_t  type;

	/* Cleared first so the failure path below can be the ordinary destroy: it
	 * reads all three to decide what there is to release. */
	*mem = VK_NULL_HANDLE;
	for (uint32_t i = 0; i < count; i++) {
		buf[i] = VK_NULL_HANDLE;
		map[i] = NULL;
	}
	/* The requirements below are read off buf[0]. */
	if (count == 0)
		return FNL_OK;

	VkBufferCreateInfo bci = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.size = bytes,
		.usage = usage,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
	};
	/* A handle a failed call wrote is undefined, so it is nulled before the
	 * destroy reads it. */
	for (uint32_t i = 0; i < count; i++)
		if ((rc = VKR(vkCreateBuffer(VK(a)->device, &bci, NULL,
									 &buf[i]))) < 0) {
			buf[i] = VK_NULL_HANDLE;
			goto fail;
		}

	VkMemoryRequirements req;
	vkGetBufferMemoryRequirements(VK(a)->device, buf[0], &req);
	const VkDeviceSize stride =
		(req.size + req.alignment - 1) / req.alignment * req.alignment;

	/* The first host-visible, coherent type is the one a CPU writes best,
	 * and on a discrete GPU often the window onto its memory, which the CPU
	 * reads uncached: on NVK 541 ms for a 1920x1080 frame against 0.7 from
	 * its cached system memory (DESIGN *KMS: no window server*). So a
	 * buffer read back asks for that first, and takes the other where the
	 * device has none. Not a non-coherent cached type: nothing here
	 * invalidates. Asked by hand, since find_memory_type() reports a miss
	 * as an error and this one is not. */
	const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
									   VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	/* memoryTypeCount is "none preferred": the state lives in type itself,
	 * so every path to its use visibly assigns it. */
	const uint32_t none = VK(a)->mem_props.memoryTypeCount;
	type = none;
	for (uint32_t i = 0; prefer && type == none && i < none; i++)
		if ((req.memoryTypeBits & (1u << i)) &&
			(VK(a)->mem_props.memoryTypes[i].propertyFlags & (host | prefer)) ==
				(host | prefer))
			type = i;
	if (type == none &&
		(rc = find_memory_type(a, req.memoryTypeBits, host, &type)) < 0)
		goto fail;

	VkMemoryAllocateInfo mai = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = stride * count,
		.memoryTypeIndex = type,
	};
	if ((rc = VKR(vkAllocateMemory(VK(a)->device, &mai, NULL, mem))) < 0) {
		*mem = VK_NULL_HANDLE;
		goto fail;
	}
	for (uint32_t i = 0; i < count; i++)
		if ((rc = VKR(vkBindBufferMemory(VK(a)->device, buf[i], *mem,
										 stride * i))) < 0)
			goto fail;

	/* Sliced by the stride the binds used, so map[i] is buf[i] from its own
	 * offset zero. Aligned for the instance structs: the mapped base carries
	 * minMemoryMapAlignment and the stride is a multiple of the buffers'
	 * alignment, both multiples of a float's four bytes. */
	void *base;
	if ((rc = VKR(vkMapMemory(VK(a)->device, *mem, 0, stride * count, 0,
							  &base))) < 0)
		goto fail;
	for (uint32_t i = 0; i < count; i++)
		map[i] = (unsigned char *)base + stride * i;
	return FNL_OK;

fail:
	destroy_instance_buffers(a, count, buf, mem, map);
	return rc;
}

void destroy_instance_buffers(App *a, uint32_t count, VkBuffer *buf,
							  VkDeviceMemory *mem, void **map)
{
	/* Gated on the mapping, not the memory, so this doubles as the create's
	 * failure path: an allocation never mapped must not be unmapped. map[0]
	 * answers for the set because there is one mapping. */
	if (count && map[0]) {
		vkUnmapMemory(VK(a)->device, *mem);
		for (uint32_t i = 0; i < count; i++)
			map[i] = NULL;
	}
	if (*mem != VK_NULL_HANDLE) {
		vkFreeMemory(VK(a)->device, *mem, NULL);
		*mem = VK_NULL_HANDLE;
	}
	for (uint32_t i = 0; i < count; i++) {
		vkDestroyBuffer(VK(a)->device, buf[i], NULL);
		buf[i] = VK_NULL_HANDLE;
	}
}

/* ---- one-shot transfers ------------------------------------------------ */

/* Synchronous: allocate, record, submit, wait, free. For what happens once
 * a scale, a size or an image and not once a frame, where a queue stall is
 * the simplest correct thing. */
VkCommandBuffer begin_oneshot(App *a)
{
	VkCommandBufferAllocateInfo ai = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
		.commandPool = VK(a)->cmd_pool,
		.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
		.commandBufferCount = 1,
	};
	VkCommandBuffer cb = VK_NULL_HANDLE;
	VK_TRY_NULL(vkAllocateCommandBuffers(VK(a)->device, &ai, &cb));
	VkCommandBufferBeginInfo bi = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
	};
	if (VKR(vkBeginCommandBuffer(cb, &bi)) < 0) {
		/* Back to the pool, which outlives this failure and reclaims nothing
		 * on its own. */
		vkFreeCommandBuffers(VK(a)->device, VK(a)->cmd_pool, 1, &cb);
		return VK_NULL_HANDLE;
	}
	return cb;
}

/* Frees the buffer on every path, which is why this is not written with
 * VK_TRY: the pool lives as long as the device. The wait is the submit's
 * fence, not the queue's: a queue-wide wait holds the host's lock, and
 * another window's submit or present waited behind a copy that was none of
 * its business for it. The fence is made per call rather than kept, since
 * a one-shot is a device build, a scale change or a cover's upload and
 * never a frame. */
FnlResult end_oneshot(App *a, VkCommandBuffer cb)
{
	FnlResult rc   = VKR(vkEndCommandBuffer(cb));
	VkFence fence  = VK_NULL_HANDLE;

	if (rc >= 0) {
		const VkFenceCreateInfo fci = {
			.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
		};
		rc = VKR(vkCreateFence(VK(a)->device, &fci, NULL, &fence));
	}
	if (rc >= 0) {
		const VkSubmitInfo si = {
			.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
			.commandBufferCount = 1,
			.pCommandBuffers = &cb,
		};
		rc = VKR(vk_queue_submit(a, 1, &si, fence));
		if (rc >= 0)
			rc = VKR(vkWaitForFences(VK(a)->device, 1, &fence, VK_TRUE,
									 UINT64_MAX));
		vkDestroyFence(VK(a)->device, fence, NULL);
	}
	vkFreeCommandBuffers(VK(a)->device, VK(a)->cmd_pool, 1, &cb);
	return rc;
}

FnlResult end_oneshot_nowait(App *a, VkCommandBuffer cb)
{
	FnlResult rc = VKR(vkEndCommandBuffer(cb));
	if (rc < 0)
		return rc;
	VkSubmitInfo si = {
		.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO,
		.commandBufferCount = 1,
		.pCommandBuffers    = &cb,
	};
	return VKR(vk_queue_submit(a, 1, &si, VK_NULL_HANDLE));
}
