/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The pixel scene on Metal (core/pixels.h): the picture in a buffer of each
 * frame slot's own -- shared on unified memory, managed on a GPU with its
 * own -- read by shaders/pixels.frag as the fragment stage's buffer 1, its
 * push block buffer 0's bytes. A slot is recorded only once its earlier
 * command buffers are done (FnlFrame::slot), so its
 * buffer -- made again where a larger picture wants more -- is never
 * written while it is read; one a command buffer still names is kept alive
 * by it. Built as a caller's scene would be, through the library's public
 * scene layout; one that cannot be made is a black scene and a line in the
 * log. There is no copy target here: the scene is always drawn.
 *
 * Objective-C under ARC: the struct's strong members are set to nil before
 * it is freed, as RendererState's are.
 */

#include "core/app.h"

#include "renderer/metal/metal_internal.h"

#include "msl/fullscreen.vert.h"
#include "msl/pixels.frag.h"

typedef struct {
	__strong id<MTLBuffer> buffer;
	size_t cap;
	PixRegion held; /* what `buffer` holds */
} MtPixSlot;

struct MtPixels {
	__strong id<MTLRenderPipelineState> pipeline[FNL_TARGET_COUNT];
	__strong id<MTLDepthStencilState> no_depth;
	bool target_linear[FNL_TARGET_COUNT];
	/* The GPU has memory of its own (an Intel Mac's AMD GPU): each slot's
	 * buffer is managed there, what changed of each picture copied to the GPU
	 * rather than read across the bus by every fragment. */
	bool managed;
	MtPixSlot slots[OVERLAY_MAX_IMAGES];
};

/* The targets whose values are linear light as written: hardware-encoded
 * sRGB, or HDR's float format. */
static bool format_is_linear(MTLPixelFormat f)
{
	return f == MTLPixelFormatBGRA8Unorm_sRGB ||
		   f == MTLPixelFormatRGBA8Unorm_sRGB ||
		   f == MTLPixelFormatRGBA16Float;
}

/* No depth test, no blending, no culling, for the target `l` describes. */
static id<MTLRenderPipelineState> make_pso(id<MTLDevice> device,
										   const FnlMetalSceneLayout *l,
										   id<MTLFunction> vert,
										   id<MTLFunction> frag)
{
	if (!vert || !frag)
		return nil;
	MTLRenderPipelineDescriptor *d =
		[[MTLRenderPipelineDescriptor alloc] init];
	d.vertexFunction                  = vert;
	d.fragmentFunction                = frag;
	d.rasterSampleCount               = (NSUInteger)l->samples;
	d.colorAttachments[0].pixelFormat = (MTLPixelFormat)l->color_format;
	d.depthAttachmentPixelFormat      = (MTLPixelFormat)l->depth_format;
	NSError *err = nil;
	id<MTLRenderPipelineState> p =
		[device newRenderPipelineStateWithDescriptor:d error:&err];
	if (!p)
		fnl_log(FNL_LOG_WARN, "pixels: a pipeline state was refused: %s",
				err.localizedDescription.UTF8String ?: "(no log)");
	return p;
}

void mt_pixels_lost(App *a)
{
	struct MtPixels *p = MT(a)->pixels;
	if (!p)
		return;
	for (int i = 0; i < FNL_TARGET_COUNT; i++)
		p->pipeline[i] = nil;
	p->no_depth = nil;
	for (int i = 0; i < OVERLAY_MAX_IMAGES; i++) {
		p->slots[i].buffer = nil;
		pixels_region_free(&p->slots[i].held);
	}
	free(p);
	MT(a)->pixels = NULL;
}

void mt_pixels_created(App *a)
{
	struct MtPixels *p = calloc(1, sizeof *p);
	if (!p) {
		fnl_log(FNL_LOG_WARN, "pixels: out of memory; the picture is black");
		return;
	}
	MT(a)->pixels = p;
	id<MTLDevice> device = MT(a)->device;
	p->managed           = !device.hasUnifiedMemory;
	id<MTLFunction> vert = mt_function(a, "fullscreen", fullscreen_vert_msl);
	id<MTLFunction> frag = mt_function(a, "pixels", pixels_frag_msl);
	if (!vert || !frag)
		fnl_log(FNL_LOG_WARN, "pixels: the shaders would not compile; the "
							  "picture is black");
	MTLDepthStencilDescriptor *dd = [[MTLDepthStencilDescriptor alloc] init];
	dd.depthCompareFunction = MTLCompareFunctionAlways;
	dd.depthWriteEnabled    = NO;
	p->no_depth = [device newDepthStencilStateWithDescriptor:dd];
	for (int i = 0; i < FNL_TARGET_COUNT; i++) {
		FnlMetalSceneLayout l;
		if (!fnl_metal_scene_layout(a, (FnlSceneTarget)i, &l))
			continue;
		p->target_linear[i] = format_is_linear((MTLPixelFormat)l.color_format);
		p->pipeline[i] = make_pso(device, &l, vert, frag);
	}
}

void mt_pixels_record(App *a, const FnlFrame *fr)
{
	struct MtPixels *p = MT(a)->pixels;
	const PixFrame *f = pixels_take(a);
	FnlMetalScene sc;
	if (!p || !f || fr->slot >= OVERLAY_MAX_IMAGES ||
		(unsigned)fr->target >= FNL_TARGET_COUNT ||
		!p->pipeline[fr->target] || fr->scene_w_px < 1 ||
		fr->scene_h_px < 1 || !fnl_metal_scene(a, &sc))
		return;
	MtPixSlot *s = &p->slots[fr->slot];
	const size_t bytes = pixels_region_bytes(f);
	if (s->cap < bytes) {
		/* Written by the CPU and never read back: write-combined. */
		const MTLResourceOptions opts =
			(p->managed ? MTLResourceStorageModeManaged
						: MTLResourceStorageModeShared) |
			MTLResourceCPUCacheModeWriteCombined;
		s->buffer = [MT(a)->device newBufferWithLength:(NSUInteger)bytes
											   options:opts];
		s->cap       = s->buffer ? bytes : 0;
		s->held.have = false;
		if (!s->buffer) {
			fnl_log(FNL_LOG_WARN, "pixels: no buffer for a %dx%d picture; "
								  "the frame is black", f->w, f->h);
			return;
		}
	}
	PixSpan spans[2];
	const int n = pixels_region_update(s->buffer.contents, &s->held, f, spans);
	for (int i = 0; p->managed && i < n; i++)
		[s->buffer didModifyRange:NSMakeRange((NSUInteger)spans[i].off,
											  (NSUInteger)spans[i].len)];
	const PixPush push = pixels_push(a, fr, f, p->target_linear[fr->target]);
	id<MTLRenderCommandEncoder> enc = sc.encoder;
	/* The scene's rectangle again: the program's on_record, run first,
	 * may have left a viewport or scissor of its own (a minimap), and the
	 * shader reads the scene's pixels off the viewport. */
	const struct RendererState *g = MT(a);
	[enc setViewport:(MTLViewport){ g->scene_x_now, g->scene_y_now,
									g->scene_w_now, g->scene_h_now, 0.0, 1.0 }];
	[enc setScissorRect:(MTLScissorRect){ (NSUInteger)g->scene_x_now,
										  (NSUInteger)g->scene_y_now,
										  (NSUInteger)g->scene_w_now,
										  (NSUInteger)g->scene_h_now }];
	[enc setDepthStencilState:p->no_depth];
	[enc setCullMode:MTLCullModeNone];
	/* Encoder state here, where the other renderers' pipelines hold it: a
	 * program that drew lines would have the picture drawn as its three
	 * edges, all of them outside it. */
	[enc setTriangleFillMode:MTLTriangleFillModeFill];
	[enc setFragmentBytes:&push length:sizeof push atIndex:0];
	[enc setFragmentBuffer:s->buffer offset:0 atIndex:1];
	[enc setRenderPipelineState:p->pipeline[fr->target]];
	[enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
}
