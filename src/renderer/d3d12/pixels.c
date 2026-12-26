/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The pixel scene on Direct3D 12 (core/pixels.h): the picture in a buffer
 * of each frame slot's own, read by shaders/pixels.frag as a raw view bound
 * at t1 as a root descriptor -- no descriptor heap of its own, so the
 * recording never switches heaps under the overlay's -- its push block b0's
 * root constants. Direct3D 12 is recorded afresh every frame and a slot only
 * once its earlier submissions are done (FnlFrame::slot), so a slot's
 * buffers -- made again where a larger picture wants more -- are never
 * written while they are read. Built as a caller's scene would be, through
 * the library's public scene layout; one that cannot be made is a black
 * scene and a line in the log. There is no copy target here: the scene is
 * always drawn.
 *
 * The CPU writes the region into the upload heap. On an adapter with memory
 * of its own that heap is the host's, and every fragment's reads would
 * cross the bus, a picture larger than the GPU's caches many times a frame:
 * there what changed of the region is copied into a default-heap buffer, in
 * the same recording, and the shader reads that. On a UMA adapter the two
 * are the same memory and the shader reads the upload heap.
 */

#include "core/app.h"

#include "renderer/d3d12/d3d12_internal.h"

#include "dxil/pixels.frag.h"

/* shaders/pixels.frag's push block, as the root signature's constants. */
#define PUSH_WORDS ((UINT)(sizeof(PixPush) / 4))
_Static_assert(sizeof(PixPush) % 4 == 0, "the push block's words");

typedef struct {
	/* The region as the CPU writes it, mapped for good. */
	ID3D12Resource *upload;
	uint8_t *map;
	/* The region the shader reads where the adapter is not UMA, copied from
	 * `upload`; NULL on UMA. */
	ID3D12Resource *local;
	size_t cap;
	PixRegion held; /* what `upload` holds, and `local` */
	/* RendererState::lists of the last recording that read `local`: a
	 * second read in one list finds it out of COMMON, promoted by the
	 * first. 0 is none, the count starting at 1. */
	uint64_t read_in;
} D3dPixSlot;

struct D3dPixels {
	ID3D12RootSignature *root;
	ID3D12PipelineState *pipeline[FNL_TARGET_COUNT];
	bool target_linear[FNL_TARGET_COUNT];
	bool uma;
	D3dPixSlot slots[OVERLAY_MAX_IMAGES];
};

/* The targets whose values are linear light as written: hardware-encoded
 * sRGB, or HDR's float format. */
static bool format_is_linear(DXGI_FORMAT f)
{
	switch (f) {
	case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
	case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
	case DXGI_FORMAT_R16G16B16A16_FLOAT:
		return true;
	default:
		return false;
	}
}

/* The push block at b0 and the picture at t1, a root descriptor: a raw
 * buffer is one a root SRV may name, and it needs no heap. */
static ID3D12RootSignature *make_root(ID3D12Device *dev)
{
	const D3D12_ROOT_PARAMETER params[2] = {
		{
			.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
			.Constants = { .ShaderRegister = 0, .Num32BitValues = PUSH_WORDS },
			.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL,
		},
		{
			.ParameterType    = D3D12_ROOT_PARAMETER_TYPE_SRV,
			.Descriptor       = { .ShaderRegister = 1, .RegisterSpace = 0 },
			.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL,
		},
	};
	const D3D12_ROOT_SIGNATURE_DESC desc = {
		.NumParameters = 2,
		.pParameters   = params,
		.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT,
	};
	ID3DBlob *blob = NULL, *err = NULL;
	if (FAILED(D3D12SerializeRootSignature(
			&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err))) {
		if (err) {
			fnl_log(FNL_LOG_WARN, "pixels: the root signature: %.*s",
					(int)ID3D10Blob_GetBufferSize(err),
					(const char *)ID3D10Blob_GetBufferPointer(err));
			ID3D10Blob_Release(err);
		}
		return NULL;
	}
	ID3D12RootSignature *root = NULL;
	const HRESULT hr = ID3D12Device_CreateRootSignature(
		dev, 0, ID3D10Blob_GetBufferPointer(blob),
		ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature,
		(void **)&root);
	ID3D10Blob_Release(blob);
	return FAILED(hr) ? NULL : root;
}

/* No depth test, no blending, no culling, for the target `l` describes. */
static ID3D12PipelineState *make_pso(ID3D12Device *dev,
									 ID3D12RootSignature *root,
									 const FnlD3D12SceneLayout *l)
{
	const void *vs;
	size_t vs_len;
	d3d_fullscreen_vs(&vs, &vs_len);
	D3D12_GRAPHICS_PIPELINE_STATE_DESC d = {
		.pRootSignature = root,
		.VS = { vs, vs_len },
		.PS = { pixels_frag_dxil, sizeof pixels_frag_dxil },
		.SampleMask = UINT32_MAX,
		.RasterizerState = {
			.FillMode        = D3D12_FILL_MODE_SOLID,
			.CullMode        = D3D12_CULL_MODE_NONE,
			.DepthClipEnable = TRUE,
		},
		.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE,
		.NumRenderTargets      = 1,
		.RTVFormats            = { (DXGI_FORMAT)l->color_format },
		.DSVFormat             = (DXGI_FORMAT)l->depth_format,
		.SampleDesc            = { (UINT)l->samples, 0 },
	};
	d.BlendState.RenderTarget[0].RenderTargetWriteMask =
		D3D12_COLOR_WRITE_ENABLE_ALL;
	ID3D12PipelineState *p = NULL;
	if (FAILED(ID3D12Device_CreateGraphicsPipelineState(
			dev, &d, &IID_ID3D12PipelineState, (void **)&p)))
		return NULL;
	return p;
}

static void slot_free(D3dPixSlot *s)
{
	if (s->map && s->upload)
		ID3D12Resource_Unmap(s->upload, 0, NULL);
	D3D_RELEASE(s->upload);
	D3D_RELEASE(s->local);
	pixels_region_free(&s->held);
	memset(s, 0, sizeof *s);
}

void d3d_pixels_lost(App *a)
{
	struct D3dPixels *p = D3D(a)->pixels;
	if (!p)
		return;
	for (int i = 0; i < FNL_TARGET_COUNT; i++)
		D3D_RELEASE(p->pipeline[i]);
	for (int i = 0; i < OVERLAY_MAX_IMAGES; i++)
		slot_free(&p->slots[i]);
	D3D_RELEASE(p->root);
	free(p);
	D3D(a)->pixels = NULL;
}

void d3d_pixels_created(App *a)
{
	ID3D12Device *dev = D3D(a)->device;
	struct D3dPixels *p = calloc(1, sizeof *p);
	if (!p) {
		fnl_log(FNL_LOG_WARN, "pixels: out of memory; the picture is black");
		return;
	}
	D3D(a)->pixels = p;
	p->root = make_root(dev);
	if (!p->root) {
		fnl_log(FNL_LOG_WARN, "pixels: could not make the scene's root "
							  "signature; the picture is black");
		d3d_pixels_lost(a);
		return;
	}
	/* Unanswered is taken for memory of its own: a copy too many costs a
	 * frame's bandwidth once a picture, reads across the bus every frame. */
	D3D12_FEATURE_DATA_ARCHITECTURE arch = { .NodeIndex = 0 };
	p->uma = SUCCEEDED(ID3D12Device_CheckFeatureSupport(
				 dev, D3D12_FEATURE_ARCHITECTURE, &arch, sizeof arch)) &&
			 arch.UMA;
	for (int i = 0; i < FNL_TARGET_COUNT; i++) {
		FnlD3D12SceneLayout l;
		if (!fnl_d3d12_scene_layout(a, (FnlSceneTarget)i, &l))
			continue;
		p->target_linear[i] = format_is_linear((DXGI_FORMAT)l.color_format);
		p->pipeline[i] = make_pso(dev, p->root, &l);
		if (!p->pipeline[i])
			fnl_log(FNL_LOG_WARN,
					"pixels: no pipeline for scene target %d; the picture "
					"is black there", i);
	}
}

static ID3D12Resource *make_buffer(App *a, D3D12_HEAP_TYPE heap, size_t bytes,
								   D3D12_RESOURCE_STATES state)
{
	const D3D12_HEAP_PROPERTIES hp = { .Type = heap };
	const D3D12_RESOURCE_DESC desc = {
		.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER,
		.Width            = (UINT64)bytes,
		.Height           = 1,
		.DepthOrArraySize = 1,
		.MipLevels        = 1,
		.Format           = DXGI_FORMAT_UNKNOWN,
		.SampleDesc       = { 1, 0 },
		.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
	};
	ID3D12Resource *r = NULL;
	if (FAILED(ID3D12Device_CreateCommittedResource(
			D3D(a)->device, &hp, D3D12_HEAP_FLAG_NONE, &desc, state, NULL,
			&IID_ID3D12Resource, (void **)&r)))
		return NULL;
	return r;
}

/* Slot `s`'s buffers of at least `bytes`, the upload one mapped. */
static bool slot_region(App *a, const struct D3dPixels *p, D3dPixSlot *s,
						size_t bytes)
{
	if (s->cap >= bytes)
		return true;
	slot_free(s);
	const D3D12_RANGE none = { 0, 0 };
	void *m = NULL;
	s->upload = make_buffer(a, D3D12_HEAP_TYPE_UPLOAD, bytes,
							D3D12_RESOURCE_STATE_GENERIC_READ);
	if (!s->upload || FAILED(ID3D12Resource_Map(s->upload, 0, &none, &m))) {
		slot_free(s);
		return false;
	}
	s->map = m;
	/* A buffer starts in COMMON whatever it is made in, and decays to it
	 * after each list: each read promotes it, each copy too. */
	if (!p->uma &&
		!(s->local = make_buffer(a, D3D12_HEAP_TYPE_DEFAULT, bytes,
								 D3D12_RESOURCE_STATE_COMMON))) {
		slot_free(s);
		return false;
	}
	s->cap = bytes;
	return true;
}

static void transition(ID3D12GraphicsCommandList *l, ID3D12Resource *r,
					   D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
	const D3D12_RESOURCE_BARRIER b = {
		.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
		.Transition = {
			.pResource   = r,
			.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
			.StateBefore = from,
			.StateAfter  = to,
		},
	};
	ID3D12GraphicsCommandList_ResourceBarrier(l, 1, &b);
}

void d3d_pixels_record(App *a, const FnlFrame *fr)
{
	struct D3dPixels *p = D3D(a)->pixels;
	const PixFrame *f = pixels_take(a);
	FnlD3D12Scene sc;
	if (!p || !f || fr->slot >= OVERLAY_MAX_IMAGES ||
		(unsigned)fr->target >= FNL_TARGET_COUNT ||
		!p->pipeline[fr->target] || fr->scene_w_px < 1 ||
		fr->scene_h_px < 1 || !fnl_d3d12_scene(a, &sc))
		return;
	const size_t bytes = pixels_region_bytes(f);
	D3dPixSlot *s = &p->slots[fr->slot];
	if (!slot_region(a, p, s, bytes)) {
		fnl_log(FNL_LOG_WARN, "pixels: no buffer for a %dx%d picture; the "
							  "frame is black", f->w, f->h);
		return;
	}
	ID3D12GraphicsCommandList *list = sc.list;
	ID3D12Resource *read = s->upload;
	/* Only what changed since this slot's last picture, in both buffers:
	 * they hold the same one. */
	PixSpan spans[2];
	const int n = pixels_region_update(s->map, &s->held, f, spans);
	if (s->local) {
		const D3D12_RESOURCE_STATES shader =
			D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
		if (n > 0) {
			if (s->read_in == D3D(a)->lists)
				transition(list, s->local, shader,
						   D3D12_RESOURCE_STATE_COPY_DEST);
			for (int i = 0; i < n; i++)
				ID3D12GraphicsCommandList_CopyBufferRegion(
					list, s->local, (UINT64)spans[i].off, s->upload,
					(UINT64)spans[i].off, (UINT64)spans[i].len);
			transition(list, s->local, D3D12_RESOURCE_STATE_COPY_DEST,
					   shader);
		}
		s->read_in = D3D(a)->lists;
		read = s->local;
	}
	/* The scene's targets and its rectangle again: the program's on_record,
	 * run first, may have left a target, a viewport or a scissor of its own
	 * (a shadow map, a minimap), and the shader reads the scene's pixels off
	 * the viewport. */
	ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &sc.rtv, FALSE,
												 &sc.dsv);
	const D3D12_RECT sr = D3D(a)->scene_rect_now;
	const D3D12_VIEWPORT vp = { (float)sr.left,
								(float)sr.top,
								(float)(sr.right - sr.left),
								(float)(sr.bottom - sr.top),
								0.0f,
								1.0f };
	ID3D12GraphicsCommandList_RSSetViewports(list, 1, &vp);
	ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &sr);
	const PixPush push = pixels_push(a, fr, f, p->target_linear[fr->target]);
	ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, p->root);
	ID3D12GraphicsCommandList_SetPipelineState(list, p->pipeline[fr->target]);
	ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(list, 0, PUSH_WORDS,
															&push, 0);
	ID3D12GraphicsCommandList_SetGraphicsRootShaderResourceView(
		list, 1, ID3D12Resource_GetGPUVirtualAddress(read));
	ID3D12GraphicsCommandList_IASetPrimitiveTopology(
		list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
}
