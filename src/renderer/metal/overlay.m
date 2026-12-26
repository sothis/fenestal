/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The overlay under Metal: rectangles, strokes and text, each one instanced
 * draw per flush, from the frame slot's arenas; the pipeline states that
 * draw them and the scene's fetch; and the glyph atlas. What is drawn, and
 * in which order, is the core's (src/core/overlay.c, draw.c); this file is
 * how.
 *
 * Every shader is spirv-cross's MSL of the library's GLSL (DESIGN *One
 * shader source*), compiled when the device is made: `Push` at buffer 0 in
 * both stages, fed by setVertexBytes and setFragmentBytes; the instance
 * stream at buffer 1, a vertex attribute at location N being attribute N;
 * the image and its sampler at 0.
 *
 * Every pipeline here is made for the window's pass -- the drawable's
 * format, the window's depth, one sample -- and MLAA's own pass is given a
 * depth of the same format for the same reason, so that one set serves
 * both. None tests or writes the depth. The two resolves are the exception,
 * TAAU's, which samples the scene's depth, and supersampling's: each draws in
 * a pass with no depth attachment and its pipeline declares none
 * (make_pso()).
 */

#include "core/app.h"

#include "renderer/metal/metal_internal.h"

#include "msl/rect.vert.h"
#include "msl/rect.frag.h"
#include "msl/shape.vert.h"
#include "msl/shape.frag.h"
#include "msl/image.vert.h"
#include "msl/image.frag.h"
#include "msl/text.vert.h"
#include "msl/text_lcd.frag.h"
#include "msl/fullscreen.vert.h"
#include "msl/blit.frag.h"
#include "msl/mlaa.frag.h"
#include "msl/ssaa.frag.h"
#include "msl/taau.frag.h"
#include "font_data.h"
#include "font_codec.h"

/* The two `Push` blocks: the same bytes as the Vulkan renderer's OverlayPush
 * and TextPush. */
typedef struct {
	float screen[2];
} MtOverlayPush;

typedef struct {
	float    screen[2];
	uint32_t srgb;
	float    texel_u;
} MtTextPush;

_Static_assert(sizeof(MtOverlayPush) == 8,
			   "MtOverlayPush must match shaders/*.vert");
_Static_assert(sizeof(MtTextPush) == 16,
			   "MtTextPush must match shaders/text.*");
_Static_assert(offsetof(MtTextPush, srgb) == 8,
			   "MtTextPush layout drifted");
_Static_assert(offsetof(MtTextPush, texel_u) == 12,
			   "MtTextPush layout drifted");

/* The image pipeline's `Push` block: the destination rectangle, where the
 * instanced pipelines' carries the extent alone. The same bytes as the
 * Vulkan renderer's ImagePush, which is what DESIGN *One shader source*
 * rests on. */
typedef struct {
	float rect[4];
	float screen[2];
	float scale;        /* SDR white in the target's units */
	float pad;          /* the block's size rounds to the vec4's alignment */
} MtImagePush;

_Static_assert(sizeof(MtImagePush) == 32,
			   "MtImagePush must match shaders/image.*");
_Static_assert(offsetof(MtImagePush, screen) == 16,
			   "MtImagePush layout drifted");
_Static_assert(offsetof(MtImagePush, scale) == 24,
			   "MtImagePush layout drifted");

/* Let an image's texture go, which is the whole of FnlImage::gpu here: the
 * one reference that pointer owns (CFBridgingRetain in image_upload()),
 * given back. Here and not with the rest of the images because
 * mt_destroy_overlay(), above them in this file, lets every one of them go.
 *
 * Held as an owned `void *` and turned back into an object where it is
 * drawn, as src/backend/cocoa/cocoa_state.h holds AppKit's, so that C state
 * may name a Metal object at all. */
static void image_let_go(FnlImage *img)
{
	CFBridgingRelease(img->gpu);
	img->gpu = NULL;
}

/* ---- pipeline states ----------------------------------------------------- */

/* The blend each kind is drawn with: rectangles replace what is under them,
 * strokes blend on their alpha, text on a weight per channel. The same
 * factors as the Vulkan renderer's pipelines (make_overlay_pipeline()). */
typedef enum { BLEND_NONE, BLEND_ALPHA, BLEND_DUAL_SRC, BLEND_CONSTANT } Blend;

typedef struct {
	const char   *name;
	const char   *vs;
	const char   *fs;
	const size_t *offsets;      /* per-instance vec4s, or NULL */
	int           n_inputs;
	size_t        stride;
	Blend         blend;
	/* A second colour attachment's format, written as the first, or
	 * MTLPixelFormatInvalid (zero) for none: TAAU's resolve's depth. */
	MTLPixelFormat second;
} PsoDesc;

static id<MTLRenderPipelineState> make_pso(App *a, const PsoDesc *s)
{
	id<MTLFunction> vs = mt_function(a, s->name, s->vs);
	id<MTLFunction> fs = mt_function(a, s->name, s->fs);
	if (!vs || !fs)
		return nil;

	MTLRenderPipelineDescriptor *d = [[MTLRenderPipelineDescriptor alloc]
										  init];
	d.label = [NSString stringWithUTF8String:s->name];
	d.vertexFunction = vs;
	d.fragmentFunction = fs;
	d.rasterSampleCount = 1;
	/* The passes of their own that the two resolves draw in bind no depth
	 * attachment -- TAAU's samples the scene's -- and their pipelines must
	 * declare none either: a pipeline that declares one cannot be used in a
	 * pass that has none. Unset (MTLPixelFormatInvalid) is that. */
	if (strcmp(s->name, "TAAU") != 0 && strcmp(s->name, "SSAA") != 0)
		d.depthAttachmentPixelFormat = MT_DEPTH_FORMAT;

	if (s->n_inputs) {
		MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];
		for (int i = 0; i < s->n_inputs; i++) {
			vd.attributes[(NSUInteger)i].format = MTLVertexFormatFloat4;
			vd.attributes[(NSUInteger)i].offset = s->offsets[i];
			vd.attributes[(NSUInteger)i].bufferIndex = MT_BUF_INSTANCE;
		}
		vd.layouts[MT_BUF_INSTANCE].stride = s->stride;
		vd.layouts[MT_BUF_INSTANCE].stepFunction =
			MTLVertexStepFunctionPerInstance;
		vd.layouts[MT_BUF_INSTANCE].stepRate = 1;
		d.vertexDescriptor = vd;
	}

	MTLRenderPipelineColorAttachmentDescriptor *c = d.colorAttachments[0];
	c.pixelFormat = MT(a)->color_format;
	c.blendingEnabled = s->blend != BLEND_NONE;
	c.rgbBlendOperation = MTLBlendOperationAdd;
	c.alphaBlendOperation = MTLBlendOperationAdd;
	if (s->blend == BLEND_ALPHA) {
		c.sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
		c.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
		c.sourceAlphaBlendFactor = MTLBlendFactorOne;
		c.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
	} else if (s->blend == BLEND_DUAL_SRC) {
		c.sourceRGBBlendFactor = MTLBlendFactorSource1Color;
		c.destinationRGBBlendFactor = MTLBlendFactorOneMinusSource1Color;
		c.sourceAlphaBlendFactor = MTLBlendFactorSource1Alpha;
		c.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSource1Alpha;
	} else if (s->blend == BLEND_CONSTANT) {
		/* The cover: one weight a draw (setBlendColor), the alpha channel
		 * left as it is. */
		c.sourceRGBBlendFactor = MTLBlendFactorBlendAlpha;
		c.destinationRGBBlendFactor = MTLBlendFactorOneMinusBlendAlpha;
		c.sourceAlphaBlendFactor = MTLBlendFactorZero;
		c.destinationAlphaBlendFactor = MTLBlendFactorOne;
	}

	if (s->second != MTLPixelFormatInvalid)
		d.colorAttachments[1].pixelFormat = s->second;

	NSError *err = nil;
	id<MTLRenderPipelineState> p =
		[MT(a)->device newRenderPipelineStateWithDescriptor:d error:&err];
	if (!p)
		fnl_log(FNL_LOG_ERROR, "the %s pipeline state was refused: %s",
				s->name, err.localizedDescription.UTF8String ?: "(no log)");
	return p;
}

/* ---- the atlas ----------------------------------------------------------- */

static void destroy_atlas(App *a)
{
	MT(a)->font_tex = nil;
	/* And the index text_draw() tests before appending a glyph, so a scale
	 * change whose upload fails appends nothing. */
	a->font_si = -1;
}

/* Decoded and written into a managed texture, which replaceRegion keeps in
 * step with the GPU's copy: one byte of coverage a texel, row 0 the first
 * row of the bake, as on Vulkan. Managed and not shared, which an Intel
 * Mac's GPU will not sample. */
static FnlResult build_atlas(App *a, int si)
{
	const int aw = (int)FONT_ATLAS_W[si];
	const int ah = (int)FONT_ATLAS_H[si];
	const size_t bytes = (size_t)aw * (size_t)ah;

	/* Decoded ahead on a thread of its own, at the first build and at a
	 * scale change (text_atlas_prefetch()); the decode here is what a guess
	 * that missed costs. */
	unsigned char *scratch = text_atlas_take(si, bytes);
	if (!scratch) {
		scratch = calloc(1, bytes);
		if (!scratch)
			return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
							"out of memory expanding the %dx%d glyph atlas",
							aw, ah);
		if (!font_decode(font_atlas_blob + FONT_ATLAS_OFF[si],
						 FONT_ATLAS_LEN[si], scratch, bytes)) {
			free(scratch);
			return fnl_fail(FNL_ERR_SYSTEM,
							"the baked atlas for scale %d does not decode to "
							"%dx%d", FONT_SCALE[si], aw, ah);
		}
	}

	MTLTextureDescriptor *d = [MTLTextureDescriptor
		texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm
									 width:(NSUInteger)aw
									height:(NSUInteger)ah
								 mipmapped:NO];
	d.storageMode = MTLStorageModeManaged;
	d.usage = MTLTextureUsageShaderRead;
	id<MTLTexture> t = [MT(a)->device newTextureWithDescriptor:d];
	if (!t) {
		free(scratch);
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"no room for the %dx%d glyph atlas", aw, ah);
	}
	[t replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)aw, (NSUInteger)ah)
		 mipmapLevel:0
		   withBytes:scratch
		 bytesPerRow:(NSUInteger)aw];
	free(scratch);

	MT(a)->font_tex = t;
	a->font_si      = si;
	a->font_atlas_w = aw;
	a->font_atlas_h = ah;
	return FNL_OK;
}

/* Render thread, when it latches a new scale. The old texture may be read
 * by a frame in flight, whose command buffer keeps it alive; it is simply
 * let go. Compared by atlas index, as on Vulkan. */
FnlResult mt_text_set_scale(App *a, int s120)
{
	if (!MT(a)->pso_text)
		return FNL_OK;
	const int si = scale_index(s120);
	if (si == a->font_si)
		return FNL_OK;
	destroy_atlas(a);
	/* The texture's descriptor is autoreleased, outside the frame's pool. */
	FnlResult rc;
	@autoreleasepool {
		rc = build_atlas(a, si);
	}
	return rc;
}

/* ---- building and tearing down ------------------------------------------- */

/* One arena of `bytes` per frame slot, shared between the CPU and the GPU
 * and write-combined: the core appends straight into it, and the slot's wait
 * (frame.m) says when the GPU is done reading it. */
static FnlResult make_arenas(App *a, __strong id<MTLBuffer> *bufs,
							 size_t bytes, void **maps)
{
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		bufs[i] = [MT(a)->device
			newBufferWithLength:bytes
						options:MTLResourceStorageModeShared |
								MTLResourceCPUCacheModeWriteCombined];
		if (!bufs[i]) {
			maps[i] = NULL;
			return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
							"could not map a %zu-byte overlay arena", bytes);
		}
		maps[i] = bufs[i].contents;
	}
	return FNL_OK;
}

static void destroy_arenas(__strong id<MTLBuffer> *bufs, void **maps)
{
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		bufs[i] = nil;
		maps[i] = NULL;
	}
}

static id<MTLSamplerState> make_sampler(App *a, MTLSamplerMinMagFilter f)
{
	MTLSamplerDescriptor *d = [[MTLSamplerDescriptor alloc] init];
	d.minFilter = f;
	d.magFilter = f;
	d.sAddressMode = MTLSamplerAddressModeClampToEdge;
	d.tAddressMode = MTLSamplerAddressModeClampToEdge;
	return [MT(a)->device newSamplerStateWithDescriptor:d];
}

FnlResult mt_create_overlay(App *a)
{
	struct RendererState *g = MT(a);
	/* Nothing the old device compiled may be handed back to this one. */
	mt_functions_forget(a);
	const size_t rect[2] = { offsetof(RectInstance, rect),
							 offsetof(RectInstance, color) };
	const size_t shape[5] = { offsetof(ShapeInstance, p0),
							  offsetof(ShapeInstance, p2),
							  offsetof(ShapeInstance, color),
							  offsetof(ShapeInstance, color2),
							  offsetof(ShapeInstance, shape_kind) };
	const size_t text[3] = { offsetof(GlyphInstance, rect),
							 offsetof(GlyphInstance, uv),
							 offsetof(GlyphInstance, color) };
	enum { N = 10 };
	const PsoDesc descs[N] = {
		{ "rectangle", rect_vert_msl, rect_frag_msl, rect, 2,
		  sizeof(RectInstance), BLEND_NONE, MTLPixelFormatInvalid },
		{ "stroke", shape_vert_msl, shape_frag_msl, shape, 5,
		  sizeof(ShapeInstance), BLEND_ALPHA, MTLPixelFormatInvalid },
		/* A caller's picture: one quad at the rectangle the push block names
		 * and no vertex input at all, so the corner is the vertex index. */
		{ "image", image_vert_msl, image_frag_msl, NULL, 0, 0,
		  BLEND_ALPHA, MTLPixelFormatInvalid },
		/* The subpixel variant always: dual-source blending is in every
		 * Mac's Metal, where Vulkan has it as an optional feature. */
		{ "text", text_vert_msl, text_lcd_frag_msl, text, 3,
		  sizeof(GlyphInstance), BLEND_DUAL_SRC, MTLPixelFormatInvalid },
		{ "fetch", fullscreen_vert_msl, blit_frag_msl, NULL, 0, 0,
		  BLEND_NONE, MTLPixelFormatInvalid },
		{ "MLAA", fullscreen_vert_msl, mlaa_frag_msl, NULL, 0, 0,
		  BLEND_NONE, MTLPixelFormatInvalid },
		/* The supersample resolve: one image read, the destination's
		 * extent in the push block, and no depth attachment. */
		{ "SSAA", fullscreen_vert_msl, ssaa_frag_msl, NULL, 0, 0,
		  BLEND_NONE, MTLPixelFormatInvalid },
		/* And with the window's, for the pass it draws straight into
		 * (scene_ss_direct()). */
		{ "window's SSAA", fullscreen_vert_msl, ssaa_frag_msl, NULL, 0, 0,
		  BLEND_NONE, MTLPixelFormatInvalid },
		/* The resolve: the fetch's shaders with four images read (the
		 * scene, the history and the two depths) and two written, the
		 * colour and its depth. No depth attachment, as Vulkan's resolve
		 * has none: it samples the scene's depth, so the pass it draws in
		 * binds none. */
		{ "TAAU", fullscreen_vert_msl, taau_frag_msl, NULL, 0, 0,
		  BLEND_NONE, MT_TAAU_DEPTH_FORMAT },
		/* The cover: the fetch once more, blended by a constant, for the
		 * frame read back before a move (mt_overlay_cover()). */
		{ "cover", fullscreen_vert_msl, blit_frag_msl, NULL, 0, 0,
		  BLEND_CONSTANT, MTLPixelFormatInvalid },
	};
	__strong id<MTLRenderPipelineState> *out[N] = {
		&g->pso_rect, &g->pso_shape, &g->pso_image, &g->pso_text,
		&g->pso_blit, &g->pso_mlaa, &g->pso_ssaa, &g->pso_ssaa_win,
		&g->pso_taau, &g->pso_cover,
	};
	/* The stages compiled side by side, and then the states built from them
	 * the same way: make_pso() only reads the table and makes its own
	 * descriptor, and a device is free-threaded. A warm shader cache makes
	 * both a lookup; a first launch's is most of its open. */
	const char *stages[2 * N];
	for (int i = 0; i < N; i++) {
		stages[2 * i]     = descs[i].vs;
		stages[2 * i + 1] = descs[i].fs;
	}
	mt_functions_warm(a, stages, 2 * N);
	__strong id<MTLRenderPipelineState> made[N];
	const PsoDesc *dp = descs;
	__strong id<MTLRenderPipelineState> *mp = made;
	dispatch_apply(N, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
				   ^(size_t i) {
					   mp[i] = make_pso(a, &dp[i]);
				   });
	bool built = true;
	for (int i = 0; i < N; i++) {
		*out[i] = made[i];
		made[i] = nil;
		built   = built && *out[i];
	}
	if (!built)
		return fnl_fail(FNL_ERR_SYSTEM,
						"the overlay's pipeline states did not build");

	MTLDepthStencilDescriptor *dd = [[MTLDepthStencilDescriptor alloc] init];
	dd.depthCompareFunction = MTLCompareFunctionAlways;
	dd.depthWriteEnabled = NO;
	g->ds_off = [g->device newDepthStencilStateWithDescriptor:dd];
	g->smp_nearest = make_sampler(a, MTLSamplerMinMagFilterNearest);
	g->smp_linear = make_sampler(a, MTLSamplerMinMagFilterLinear);
	if (!g->ds_off || !g->smp_nearest || !g->smp_linear)
		return fnl_fail(FNL_ERR_SYSTEM, "the overlay's samplers or depth "
						"state did not build");

	FNL_TRY(make_arenas(a, g->text_buf, TEXT_ARENA_BYTES,
						(void **)a->text_map));
	FNL_TRY(make_arenas(a, g->ovl_buf, OVERLAY_ARENA_BYTES,
						(void **)a->ovl_map));

	/* The scale is 120 until the render thread latches another, as on
	 * Vulkan. */
	a->font_si = -1;
	return build_atlas(a, scale_index(scale120(a)));
}

void mt_destroy_overlay(App *a)
{
	struct RendererState *g = MT(a);
	/* The caller's images first: their textures are this device's. Each is
	 * left with a null gpu, so a rebuilt device -- and a swap to another
	 * renderer -- uploads the copy again rather than handing the next
	 * renderer's image_free() an object that is not its. */
	for (FnlImage *img = a->images; img; img = img->next)
		if (img->gpu)
			image_let_go(img);
	destroy_atlas(a);
	destroy_arenas(g->text_buf, (void **)a->text_map);
	destroy_arenas(g->ovl_buf, (void **)a->ovl_map);
	g->pso_rect = g->pso_shape = g->pso_image = g->pso_text = nil;
	g->pso_blit = g->pso_mlaa = g->pso_ssaa = g->pso_ssaa_win = nil;
	g->pso_taau = g->pso_cover = nil;
	g->cover_tex = nil;
	g->cover_gen = 0;
	g->snap_buf = nil;
	g->ds_off = nil;
	g->smp_nearest = g->smp_linear = nil;
}

/* ---- drawing ------------------------------------------------------------- */

void mt_own_state(App *a, id<MTLRenderCommandEncoder> enc)
{
	[enc setDepthStencilState:MT(a)->ds_off];
	[enc setCullMode:MTLCullModeNone];
	[enc setTriangleFillMode:MTLTriangleFillModeFill];
	[enc setDepthBias:0.0f slopeScale:0.0f clamp:0.0f];
}

/* No mt_own_state() here: every caller opens the pass with begin_pass(), which
 * sets that state, and nothing between the two touches depth, cull, fill or
 * depth bias -- on_record has already run by then. Four encoder calls a
 * fetch, on the TAAU resolve's two and the blit, were re-asserting what the
 * pass set moments before. */
void mt_fetch(App *a, id<MTLRenderCommandEncoder> enc,
			  id<MTLRenderPipelineState> pso, id<MTLTexture> tex)
{
	[enc setRenderPipelineState:pso];
	[enc setFragmentTexture:tex atIndex:0];
	[enc setFragmentSamplerState:MT(a)->smp_linear atIndex:0];
	[enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0
			vertexCount:3];
}

/* The supersample resolve: the render grid's image at unit 0 and the
 * destination's extent in the `Push` block the shader reads at buffer 0
 * (shaders/ssaa.frag, and FNL_MSL_FLAGS's conventions). */
void mt_fetch_push(App *a, id<MTLRenderCommandEncoder> enc,
				   id<MTLRenderPipelineState> pso, id<MTLTexture> tex,
				   const SsaaPush *pc)
{
	[enc setRenderPipelineState:pso];
	[enc setFragmentTexture:tex atIndex:0];
	[enc setFragmentSamplerState:MT(a)->smp_linear atIndex:0];
	[enc setFragmentBytes:pc length:sizeof *pc atIndex:0];
	[enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0
			vertexCount:3];
}

/* TAAU's resolve: the scene at unit 0, the history at unit 1, the depth at
 * unit 2 and the history's at unit 3, and the frame's offset and weight in the
 * `Push` block the shader reads at buffer 0 (shaders/taau.frag, and
 * FNL_MSL_FLAGS's conventions). */
void mt_fetch2(App *a, id<MTLRenderCommandEncoder> enc,
			   id<MTLRenderPipelineState> pso, id<MTLTexture> combined,
			   id<MTLTexture> history, id<MTLTexture> depth,
			   id<MTLTexture> depth_history, const TaauPush *pc)
{
	/* As mt_fetch(): the pass owns the state these draws need. */
	[enc setRenderPipelineState:pso];
	[enc setFragmentTexture:combined atIndex:0];
	[enc setFragmentTexture:history atIndex:1];
	[enc setFragmentTexture:depth atIndex:2];
	[enc setFragmentTexture:depth_history atIndex:3];
	[enc setFragmentSamplerState:MT(a)->smp_linear atIndex:0];
	[enc setFragmentSamplerState:MT(a)->smp_linear atIndex:1];
	[enc setFragmentSamplerState:MT(a)->smp_linear atIndex:2];
	[enc setFragmentSamplerState:MT(a)->smp_linear atIndex:3];
	[enc setFragmentBytes:pc length:sizeof *pc atIndex:0];
	[enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0
			vertexCount:3];
}

/* The instances appended since this kind was last flushed: the arena from
 * the first of them, so a second flush reads on with nothing copied, as on
 * Vulkan. */
static void flush(App *a, id<MTLRenderPipelineState> pso, id<MTLBuffer> buf,
				  size_t offset, size_t stride, const uint32_t *count,
				  uint32_t *drawn)
{
	id<MTLRenderCommandEncoder> enc = MT(a)->enc;
	if (*count == *drawn || !enc || !pso || !buf)
		return;
	[enc setRenderPipelineState:pso];
	[enc setVertexBuffer:buf offset:offset + (size_t)*drawn * stride
				 atIndex:MT_BUF_INSTANCE];
	const MtOverlayPush push = { .screen = { (float)a->extent.w,
											 (float)a->extent.h } };
	[enc setVertexBytes:&push length:sizeof push atIndex:MT_BUF_PUSH];
	[enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0
			vertexCount:4 instanceCount:*count - *drawn];
	*drawn = *count;
}

void mt_overlay_flush_rects(App *a)
{
	flush(a, MT(a)->pso_rect, MT(a)->ovl_buf[a->ovl_img], 0,
		  sizeof(RectInstance), &a->rect_count, &a->rect_drawn);
}

void mt_overlay_flush_shapes(App *a)
{
	flush(a, MT(a)->pso_shape, MT(a)->ovl_buf[a->ovl_img],
		  OVERLAY_SHAPE_OFF, sizeof(ShapeInstance), &a->shape_count,
		  &a->shape_drawn);
}

/* NULL restores the whole image. Row 0 is the top, as on Vulkan. A scissor
 * past the target's edge is refused by Metal, so it is cut to fit. */
void mt_overlay_scissor(App *a, const FnlRect *r)
{
	id<MTLRenderCommandEncoder> enc = MT(a)->enc;
	if (!enc)
		return;
	FnlRect s = r ? *r : (FnlRect){ 0, 0, a->extent.w, a->extent.h };
	if (s.x < 0) { s.w += s.x; s.x = 0; }
	if (s.y < 0) { s.h += s.y; s.y = 0; }
	if (s.x + s.w > a->extent.w) s.w = a->extent.w - s.x;
	if (s.y + s.h > a->extent.h) s.h = a->extent.h - s.y;
	if (s.w < 0) s.w = 0;
	if (s.h < 0) s.h = 0;
	[enc setScissorRect:(MTLScissorRect){ (NSUInteger)s.x, (NSUInteger)s.y,
										  (NSUInteger)s.w,
										  (NSUInteger)s.h }];
}

/* ---- the cover ----------------------------------------------------------- */

/* App::snap into a managed texture, as the atlas is: BGRA, the
 * snapshot's order (app_snapshot_set()), as the texture's format, and
 * _sRGB as every colour image is, so the bytes round-trip through the
 * sampler and the drawable unchanged. The one before is simply let go. */
static bool cover_upload(App *a)
{
	const NSUInteger w = (NSUInteger)a->snap_w, h = (NSUInteger)a->snap_h;
	MTLTextureDescriptor *d = [MTLTextureDescriptor
		texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm_sRGB
									 width:w
									height:h
								 mipmapped:NO];
	d.storageMode = MTLStorageModeManaged;
	d.usage = MTLTextureUsageShaderRead;
	id<MTLTexture> t = [MT(a)->device newTextureWithDescriptor:d];
	if (!t)
		return false;
	[t replaceRegion:MTLRegionMake2D(0, 0, w, h)
		 mipmapLevel:0
		   withBytes:a->snap_px
		 bytesPerRow:w * 4];
	MT(a)->cover_tex = t;
	return true;
}

/* The cover over the window at `alpha`: the fetch at the cover's pipeline
 * state, its weight the blend colour's alpha. Uploaded once per snapshot
 * (App::snap_gen) and tried once. */
bool mt_overlay_cover(App *a, float alpha)
{
	struct RendererState *g = MT(a);
	id<MTLRenderCommandEncoder> enc = g->enc;
	if (!enc || !a->snap_valid || !g->pso_cover)
		return false;
	if (g->cover_gen != a->snap_gen) {
		g->cover_gen = a->snap_gen;
		g->cover_tex = nil;
		if (!cover_upload(a))
			fnl_log(FNL_LOG_WARN, "the frame read back before the move "
					"would not upload; the move dissolves from black");
	}
	if (!g->cover_tex)
		return false;
	[enc setBlendColorRed:0.0f green:0.0f blue:0.0f alpha:alpha];
	mt_fetch(a, enc, g->pso_cover, g->cover_tex);
	return true;
}

/* The seam's cover_release: simply let go, as cover_upload() lets the one
 * before go -- a command buffer in flight retains what it reads. */
void mt_cover_release(App *a)
{
	MT(a)->cover_tex = nil;
	MT(a)->snap_buf = nil;
}

FnlResult mt_text_end(App *a)
{
	struct RendererState *g = MT(a);
	id<MTLRenderCommandEncoder> enc = g->enc;
	if (a->text_count == a->text_drawn || !enc || !g->pso_text ||
		!g->font_tex)
		return FNL_OK;
	[enc setRenderPipelineState:g->pso_text];
	[enc setVertexBuffer:g->text_buf[a->text_img]
				  offset:(size_t)a->text_drawn * sizeof(GlyphInstance)
				 atIndex:MT_BUF_INSTANCE];
	[enc setFragmentTexture:g->font_tex atIndex:0];
	[enc setFragmentSamplerState:g->smp_nearest atIndex:0];

	/* As on Vulkan: the blend space, and the width of one atlas texel, which
	 * is zero -- the grayscale answer -- for a resampled scale. Both stages
	 * read the block. */
	const MtTextPush push = {
		.screen  = { (float)a->extent.w, (float)a->extent.h },
		.srgb    = a->linear_target ? 1u : 0u,
		.texel_u = text_resampled(a) || a->font_atlas_w <= 0
					   ? 0.0f
					   : 1.0f / (float)a->font_atlas_w,
	};
	[enc setVertexBytes:&push length:sizeof push atIndex:MT_BUF_PUSH];
	[enc setFragmentBytes:&push length:sizeof push atIndex:MT_BUF_PUSH];
	[enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0
			vertexCount:4 instanceCount:a->text_count - a->text_drawn];
	a->text_drawn = a->text_count;
	return FNL_OK;
}

/* ---- images ---------------------------------------------------------------
 *
 * A caller's picture (fnl_image_create()): the library's copy of its pixels
 * (FnlImage::pixels) and, here, the texture made from them. The upload is
 * lazy -- the first draw after the image is made, and the first after a
 * device rebuild -- and runs on the render thread, inside the overlay's own
 * recording, which is what lets it take no lock (fenestal.h says so where
 * the calls are declared). The copy is what a rebuild uploads again from.
 *
 * Nothing waits for a frame in flight to let the old texture go: a command
 * buffer retains every object it names until it completes, which is what
 * makes this renderer the one that needs no drain.
 */

bool mt_image_supported(const App *a)
{
	return a->renderer_state != NULL && MT(a)->pso_image != nil;
}

/* One image's texture, from the copy the library kept, kept in img->gpu.
 * False where anything failed: the draw is skipped and the caller's picture
 * does not appear, which is what fnl_image_supported() promised. */
static bool image_upload(App *a, FnlImage *img)
{
	/* Past the limit Metal asserts rather than returning nil. */
	if (img->w > MT_MAX_EXTENT || img->h > MT_MAX_EXTENT)
		return false;
	/* _sRGB where the window is, as the cover and the atlas: the sampler
	 * decodes each texel to linear before the blend and the drawable
	 * re-encodes on write. */
	MTLTextureDescriptor *d = [MTLTextureDescriptor
		texture2DDescriptorWithPixelFormat:
			a->linear_target ? MTLPixelFormatRGBA8Unorm_sRGB
							: MTLPixelFormatRGBA8Unorm
									 width:(NSUInteger)img->w
									height:(NSUInteger)img->h
								 mipmapped:NO];
	/* Managed and not shared, as the atlas is, which an Intel Mac's GPU
	 * will not sample. */
	d.storageMode = MTLStorageModeManaged;
	d.usage = MTLTextureUsageShaderRead;
	id<MTLTexture> t = [MT(a)->device newTextureWithDescriptor:d];
	if (!t)
		return false;
	[t replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)img->w,
									 (NSUInteger)img->h)
		 mipmapLevel:0
		   withBytes:img->pixels
		 bytesPerRow:(NSUInteger)img->w * 4];
	img->gpu = (void *)CFBridgingRetain(t);
	return true;
}

void mt_overlay_image(App *a, FnlImage *img, int x, int y, int w, int h)
{
	struct RendererState *g = MT(a);
	id<MTLRenderCommandEncoder> enc = g->enc;
	if (!enc || !g->pso_image)
		return;

	if (!img->gpu && !image_upload(a, img)) {
		image_refused(img);
		return;
	}
	img->refused = false;

	/* What was appended before it is behind it: the core flushed the
	 * rectangles and strokes before this call, so the image lands between
	 * them as it did in call order. */
	[enc setRenderPipelineState:g->pso_image];
	[enc setFragmentTexture:(__bridge id<MTLTexture>)img->gpu atIndex:0];
	[enc setFragmentSamplerState:g->smp_linear atIndex:0];
	const MtImagePush push = {
		.rect   = { (float)x, (float)y, (float)w, (float)h },
		.screen = { (float)a->extent.w, (float)a->extent.h },
		.scale  = a->draw_color.sdr_scale,
	};
	[enc setVertexBytes:&push length:sizeof push atIndex:MT_BUF_PUSH];
	[enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0
			vertexCount:6];
}

void mt_image_free(App *a, FnlImage *img)
{
	(void)a;
	if (img->gpu)
		image_let_go(img);
}
