/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The overlay under Direct3D 12: rectangles, strokes and text, each one
 * instanced draw per flush, from the frame slot's arenas; the pipeline states
 * that draw them and the scene's fetch; and the glyph atlas. What is drawn,
 * and in which order, is the core's (src/core/overlay.c, draw.c); this file
 * is how.
 *
 * Every shader is dxc's DXIL of spirv-cross's HLSL of the library's GLSL
 * (DESIGN *One shader source*): `cbuffer Push` at b0, fed as root
 * constants; a sampled image at t0 with its sampler at s0; a vertex input
 * at location N as TEXCOORDN.
 */

#include "core/app.h"

#include "renderer/d3d12/d3d12_internal.h"

#include "dxil/rect.vert.h"
#include "dxil/rect.frag.h"
#include "dxil/shape.vert.h"
#include "dxil/shape.frag.h"
#include "dxil/image.vert.h"
#include "dxil/image.frag.h"
#include "dxil/text.vert.h"
#include "dxil/text_lcd.frag.h"
#include "dxil/fullscreen.vert.h"
#include "dxil/blit.frag.h"
#include "dxil/mlaa.frag.h"
#include "dxil/ssaa.frag.h"
#include "dxil/taau.frag.h"
#include "font_data.h"
#include "font_codec.h"

/* The `Push` blocks as root constants: the same bytes as the Vulkan
 * renderer's OverlayPush, TextPush and ImagePush, in 32-bit words.
 *
 * PUSH_WORDS is the largest of them, the image's, which carries its
 * destination rectangle as well as the extent: it is what the root
 * signature's constant range spans. A draw sets only the words its own
 * block has -- SetGraphicsRoot32BitConstants() leaves the rest of the range
 * as it was -- so one range serves all three. */
#define PUSH_WORDS 8

typedef struct {
	float screen[2];
} D3dOverlayPush;

typedef struct {
	float screen[2];
	uint32_t srgb;
	float texel_u;
} D3dTextPush;

_Static_assert(sizeof(D3dOverlayPush) == 8,
			   "D3dOverlayPush must match shaders/*.vert");
_Static_assert(sizeof(D3dTextPush) == 16,
			   "D3dTextPush must match shaders/text.*");
_Static_assert(offsetof(D3dTextPush, srgb) == 8, "D3dTextPush layout drifted");
_Static_assert(offsetof(D3dTextPush, texel_u) == 12,
			   "D3dTextPush layout drifted");

/* The image pipeline's `Push` block: the destination rectangle, where the
 * instanced pipelines' carries the extent alone. The same bytes as the
 * Vulkan renderer's ImagePush, which is what DESIGN *One shader source*
 * rests on. */
typedef struct {
	float rect[4];
	float screen[2];
	float scale; /* SDR white in the target's units: sdr_scale on scRGB */
	float pad;   /* the block's size rounds to the vec4's alignment */
} D3dImagePush;

_Static_assert(sizeof(D3dImagePush) == (size_t)PUSH_WORDS * 4,
			   "D3dImagePush must match shaders/image.* and PUSH_WORDS");
_Static_assert(offsetof(D3dImagePush, screen) == 16,
			   "D3dImagePush layout drifted");
_Static_assert(offsetof(D3dImagePush, scale) == 24,
			   "D3dImagePush layout drifted");

/* The device object behind FnlImage::gpu: the texture, and which of the srv
 * heap's image slots its view sits in, freed by d3d_image_free(). Here and
 * not with the rest of the images because d3d_destroy_overlay(), above them
 * in this file, lets every one of them go. */
typedef struct D3dImageObj {
	ID3D12Resource *tex;
	uint32_t slot;
	/* The images destroyed, threaded until the queue is done with every list
	 * that may name them: the fence value that says so, or RETIRE_UNTAGGED
	 * for one destroyed inside a recording, whose list is not submitted yet
	 * (d3d_images_tag(), d3d_images_retire()). */
	struct D3dImageObj *retire_next;
	uint64_t retire_at;
} D3dImageObj;

#define RETIRE_UNTAGGED UINT64_MAX

/* One upload's allocator, list and staging buffer, submitted and left to run:
 * kept until the fence value it signalled has passed. */
typedef struct D3dUpload {
	ID3D12Resource *up;
	ID3D12CommandAllocator *alloc;
	ID3D12GraphicsCommandList *l;
	uint64_t at;
	struct D3dUpload *next;
} D3dUpload;

/* The root signature's parameters, in order. */
enum { ROOT_PUSH = 0, ROOT_SRV, ROOT_SAMPLER, ROOT_COUNT };

/* ---- the root signature -------------------------------------------------- */

/* One for everything the library draws: the push words visible to both
 * stages, and four images and four samplers for the pixel stage. Serialised at
 * run time rather than embedded in the DXIL, so the shaders stay what
 * spirv-cross wrote. Of `dev`. */
static HRESULT root_make(ID3D12Device *dev, ID3D12RootSignature **out)
{
	const D3D12_DESCRIPTOR_RANGE srv = {
		.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
		/* Four, because TAAU's resolve reads four images in one draw
		 * and a table reads consecutive descriptors; a shader that
		 * declares one (every other pipeline here) reads the first and
		 * ignores the rest. */
		.NumDescriptors = 4,
		.OffsetInDescriptorsFromTableStart =
			D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND,
	};
	const D3D12_DESCRIPTOR_RANGE smp = {
		.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER,
		/* Four, for the resolve's other textures' samplers: s0 to s3
		 * are registers of their own, and all four want the scene's
		 * linear filter (SMP_LINEAR to SMP_LINEAR4). */
		.NumDescriptors = 4,
		.OffsetInDescriptorsFromTableStart =
			D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND,
	};
	D3D12_ROOT_PARAMETER p[ROOT_COUNT] = {
		[ROOT_PUSH] = {
			.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
			.Constants = { .ShaderRegister = 0, .Num32BitValues = PUSH_WORDS },
			.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL,
		},
		[ROOT_SRV] = {
			.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
			.DescriptorTable = { 1, &srv },
			.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL,
		},
		[ROOT_SAMPLER] = {
			.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
			.DescriptorTable = { 1, &smp },
			.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL,
		},
	};
	const D3D12_ROOT_SIGNATURE_DESC d = {
		.NumParameters = ROOT_COUNT,
		.pParameters   = p,
		.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT,
	};
	ID3DBlob *blob = NULL, *err = NULL;
	HRESULT hr = D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1,
											 &blob, &err);
	if (FAILED(hr)) {
		if (err) {
			fnl_log(FNL_LOG_ERROR, "the root signature: %.*s",
					(int)ID3D10Blob_GetBufferSize(err),
					(const char *)ID3D10Blob_GetBufferPointer(err));
			ID3D10Blob_Release(err);
		}
		return hr;
	}
	hr = ID3D12Device_CreateRootSignature(
		dev, 0, ID3D10Blob_GetBufferPointer(blob),
		ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)out);
	ID3D10Blob_Release(blob);
	return hr;
}

/* The covering triangle's DXIL, for the pixel scene (pixels.c): the
 * generated array has external linkage, so it is defined in this one file. */
void d3d_fullscreen_vs(const void **code, size_t *bytes)
{
	*code  = fullscreen_vert_dxil;
	*bytes = sizeof fullscreen_vert_dxil;
}

static FnlResult make_root(App *a)
{
	const HRESULT hr = root_make(D3D(a)->device, &D3D(a)->root);
	if (FAILED(hr))
		return d3d_fail(FNL_ERR_SYSTEM, "the root signature", hr);
	return FNL_OK;
}

/* ---- pipeline states ----------------------------------------------------- */

/* The blend each kind is drawn with: rectangles replace what is under them,
 * strokes blend on their alpha, text on a weight per channel. The same
 * factors as the Vulkan renderer's pipelines (make_overlay_pipeline()). */
typedef enum { BLEND_NONE, BLEND_ALPHA, BLEND_DUAL_SRC, BLEND_CONSTANT } Blend;

typedef struct {
	const char *name;
	const unsigned char *vs;
	size_t vs_len;
	const unsigned char *ps;
	size_t ps_len;
	const size_t *offsets; /* per-instance vec4s, or NULL */
	int n_inputs;
	Blend blend;
	/* A second render target's format, written as the first, or
	 * DXGI_FORMAT_UNKNOWN (zero) for none: TAAU's resolve's depth. */
	DXGI_FORMAT second;
} PsoDesc;

#define BYTES(x) (x), sizeof(x)

/* `s` on `dev` under `root`; NULL where it was refused, said in a line
 * unless `quiet`. */
static ID3D12PipelineState *pso_make(ID3D12Device *dev,
									 ID3D12RootSignature *root,
									 DXGI_FORMAT color, const PsoDesc *s,
									 bool quiet)
{
	static const char *const SEMANTIC = "TEXCOORD";
	/* The most any pipeline here takes: the stroke's five (p0, p2, colour,
	 * second colour, kind), where the text takes three and the rest none. An
	 * array too small is not a compile error and is an out-of-bounds write the
	 * moment a pipeline grows an input -- the stroke's did, and release builds
	 * carried it until a driver refused the corrupted input layout. */
#define PSO_INPUTS_MAX 5
	D3D12_INPUT_ELEMENT_DESC in[PSO_INPUTS_MAX];
	FNL_ASSERT(s->n_inputs <= PSO_INPUTS_MAX);
	for (int i = 0; i < s->n_inputs; i++) {
		const D3D12_INPUT_ELEMENT_DESC element = {
			.SemanticName      = SEMANTIC,
			.SemanticIndex     = (UINT)i,
			.Format            = DXGI_FORMAT_R32G32B32A32_FLOAT,
			.InputSlot         = 0,
			.AlignedByteOffset = (UINT)s->offsets[i],
			.InputSlotClass    = D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA,
			.InstanceDataStepRate = 1,
		};
		in[i] = element;
	}

	D3D12_RENDER_TARGET_BLEND_DESC b = {
		.BlendEnable           = s->blend != BLEND_NONE,
		.SrcBlend              = D3D12_BLEND_ONE,
		.DestBlend             = D3D12_BLEND_ZERO,
		.BlendOp               = D3D12_BLEND_OP_ADD,
		.SrcBlendAlpha         = D3D12_BLEND_ONE,
		.DestBlendAlpha        = D3D12_BLEND_ZERO,
		.BlendOpAlpha          = D3D12_BLEND_OP_ADD,
		.LogicOp               = D3D12_LOGIC_OP_NOOP,
		.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL,
	};
	if (s->blend == BLEND_ALPHA) {
		b.SrcBlend       = D3D12_BLEND_SRC_ALPHA;
		b.DestBlend      = D3D12_BLEND_INV_SRC_ALPHA;
		b.SrcBlendAlpha  = D3D12_BLEND_ONE;
		b.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
	} else if (s->blend == BLEND_DUAL_SRC) {
		b.SrcBlend       = D3D12_BLEND_SRC1_COLOR;
		b.DestBlend      = D3D12_BLEND_INV_SRC1_COLOR;
		b.SrcBlendAlpha  = D3D12_BLEND_SRC1_ALPHA;
		b.DestBlendAlpha = D3D12_BLEND_INV_SRC1_ALPHA;
	} else if (s->blend == BLEND_CONSTANT) {
		/* The cover: one weight a draw (OMSetBlendFactor), the alpha
		 * channel left as it is. BLEND_FACTOR takes the factor's colour
		 * channels one each, and Direct3D 12 has no constant-alpha factor
		 * every Windows 10 runs, so d3d_overlay_cover() sets all four to
		 * the weight. */
		b.SrcBlend       = D3D12_BLEND_BLEND_FACTOR;
		b.DestBlend      = D3D12_BLEND_INV_BLEND_FACTOR;
		b.SrcBlendAlpha  = D3D12_BLEND_ZERO;
		b.DestBlendAlpha = D3D12_BLEND_ONE;
	}

	D3D12_GRAPHICS_PIPELINE_STATE_DESC d = {
		.pRootSignature = root,
		.VS = { s->vs, s->vs_len },
		.PS = { s->ps, s->ps_len },
		.SampleMask = UINT32_MAX,
		.RasterizerState = {
			.FillMode = D3D12_FILL_MODE_SOLID,
			.CullMode = D3D12_CULL_MODE_NONE,
			.DepthClipEnable = TRUE,
		},
		.InputLayout = { s->n_inputs ? in : NULL, (UINT)s->n_inputs },
		.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE,
		.NumRenderTargets = s->second != DXGI_FORMAT_UNKNOWN ? 2 : 1,
		.RTVFormats = { color, s->second },
		.DSVFormat = DXGI_FORMAT_UNKNOWN,
		.SampleDesc = { 1, 0 },
	};
	d.BlendState.RenderTarget[0] = b;
	d.BlendState.RenderTarget[1] = b;
	ID3D12PipelineState *p       = NULL;
	const HRESULT hr             = ID3D12Device_CreateGraphicsPipelineState(
		dev, &d, &IID_ID3D12PipelineState, (void **)&p);
	if (FAILED(hr)) {
		if (!quiet)
			fnl_log(FNL_LOG_ERROR,
					"the %s pipeline state was refused "
					"(0x%08lx)",
					s->name, (unsigned long)hr);
		return NULL;
	}
	return p;
}

/* One state's build, for a thread of its own: pso_make() reads what it is
 * handed and nothing else, and a device is free-threaded. */
typedef struct PsoJob {
	ID3D12Device        *dev;
	ID3D12RootSignature *root;
	DXGI_FORMAT          format;
	const PsoDesc       *desc;
	ID3D12PipelineState *pso;
} PsoJob;

static void *pso_job(void *arg)
{
	PsoJob *j = arg;
	j->pso    = pso_make(j->dev, j->root, j->format, j->desc, false);
	return NULL;
}

/* ---- the atlas ----------------------------------------------------------- */

static void destroy_atlas(App *a)
{
	D3D_RELEASE(D3D(a)->font_tex);
	d3d_srv_null(a, SRV_ATLAS);
	/* And the index text_draw() tests before appending a glyph, so a scale
	 * change whose upload fails appends nothing. */
	a->font_si = -1;
}

/* Decoded into an upload buffer laid out as the copy wants it -- rows on
 * D3D12_TEXTURE_DATA_PITCH_ALIGNMENT -- and copied into the texture by a
 * list of its own, waited for: the frame's allocators may be in flight.
 * One byte of coverage a texel, row 0 the first row of the bake, as on
 * Vulkan. */
static FnlResult build_atlas(App *a, int si)
{
	struct RendererState *g = D3D(a);
	const int aw            = (int)FONT_ATLAS_W[si];
	const int ah            = (int)FONT_ATLAS_H[si];
	const size_t bytes      = (size_t)aw * (size_t)ah;
	const size_t pitch = ((size_t)aw + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) &
						 ~(size_t)(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);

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
							"%dx%d",
							FONT_SCALE[si], aw, ah);
		}
	}

	FnlResult rc                  = FNL_OK;
	ID3D12Resource *up            = NULL;
	ID3D12CommandAllocator *alloc = NULL;
	ID3D12GraphicsCommandList *l  = NULL;

	const D3D12_HEAP_PROPERTIES dflt = { .Type = D3D12_HEAP_TYPE_DEFAULT };
	const D3D12_HEAP_PROPERTIES upl  = { .Type = D3D12_HEAP_TYPE_UPLOAD };
	const D3D12_RESOURCE_DESC td     = {
			.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
			.Width            = (UINT64)aw,
			.Height           = (UINT)ah,
			.DepthOrArraySize = 1,
			.MipLevels        = 1,
			.Format           = DXGI_FORMAT_R8_UNORM,
			.SampleDesc       = { 1, 0 },
			.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN,
	};
	const D3D12_RESOURCE_DESC bd = {
		.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER,
		.Width            = (UINT64)(pitch * (size_t)ah),
		.Height           = 1,
		.DepthOrArraySize = 1,
		.MipLevels        = 1,
		.Format           = DXGI_FORMAT_UNKNOWN,
		.SampleDesc       = { 1, 0 },
		.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
	};
	if (FAILED(ID3D12Device_CreateCommittedResource(
			g->device, &dflt, D3D12_HEAP_FLAG_NONE, &td,
			D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
			(void **)&g->font_tex)) ||
		FAILED(ID3D12Device_CreateCommittedResource(
			g->device, &upl, D3D12_HEAP_FLAG_NONE, &bd,
			D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource,
			(void **)&up))) {
		rc = fnl_fail(FNL_ERR_OUT_OF_MEMORY,
					  "no room for the %dx%d glyph atlas", aw, ah);
		goto out;
	}
	unsigned char *map     = NULL;
	const D3D12_RANGE none = { 0, 0 };
	if (FAILED(ID3D12Resource_Map(up, 0, &none, (void **)&map))) {
		rc = fnl_fail(FNL_ERR_SYSTEM, "could not map the atlas's upload");
		goto out;
	}
	for (int y = 0; y < ah; y++)
		memcpy(map + (size_t)y * pitch, scratch + (size_t)y * (size_t)aw,
			   (size_t)aw);
	ID3D12Resource_Unmap(up, 0, NULL);

	HRESULT hr = ID3D12Device_CreateCommandAllocator(
		g->device, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator,
		(void **)&alloc);
	if (SUCCEEDED(hr))
		hr = ID3D12Device_CreateCommandList(
			g->device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, NULL,
			&IID_ID3D12GraphicsCommandList, (void **)&l);
	if (FAILED(hr)) {
		rc = d3d_fail(FNL_ERR_SYSTEM, "the atlas upload's list", hr);
		goto out;
	}
	const D3D12_TEXTURE_COPY_LOCATION dst = {
		.pResource        = g->font_tex,
		.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
		.SubresourceIndex = 0,
	};
	const D3D12_TEXTURE_COPY_LOCATION src = {
		.pResource = up,
		.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
		.PlacedFootprint = {
			.Offset = 0,
			.Footprint = {
				.Format = DXGI_FORMAT_R8_UNORM,
				.Width = (UINT)aw,
				.Height = (UINT)ah,
				.Depth = 1,
				.RowPitch = (UINT)pitch,
			},
		},
	};
	ID3D12GraphicsCommandList_CopyTextureRegion(l, &dst, 0, 0, 0, &src, NULL);
	const D3D12_RESOURCE_BARRIER to_read = {
		.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
		.Transition = {
			.pResource   = g->font_tex,
			.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
			.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST,
			.StateAfter  = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
		},
	};
	ID3D12GraphicsCommandList_ResourceBarrier(l, 1, &to_read);
	rc = d3d_run_once(a, l);
	if (rc < 0)
		goto out;

	const D3D12_SHADER_RESOURCE_VIEW_DESC v = {
		.Format                  = DXGI_FORMAT_R8_UNORM,
		.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D,
		.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
		.Texture2D               = { .MipLevels = 1 },
	};
	ID3D12Device_CreateShaderResourceView(g->device, g->font_tex, &v,
										  d3d_srv_cpu(a, SRV_ATLAS));
	a->font_si      = si;
	a->font_atlas_w = aw;
	a->font_atlas_h = ah;
out:
	free(scratch);
	D3D_RELEASE(l);
	D3D_RELEASE(alloc);
	D3D_RELEASE(up);
	if (rc < 0)
		destroy_atlas(a);
	return rc;
}

/* Render thread, when it latches a new scale. The old texture may be read
 * by a frame in flight, and Direct3D 12 keeps nothing alive for it, so the
 * queue is drained first. Compared by atlas index, as on Vulkan. */
FnlResult d3d_text_set_scale(App *a, int s120)
{
	if (!D3D(a)->pso_text)
		return FNL_OK;
	const int si = scale_index(s120);
	if (si == a->font_si)
		return FNL_OK;
	/* A loss here is flagged (App::device_lost) and the atlas left alone,
	 * as on Vulkan: the rebuild that follows answers it and uploads the
	 * atlas for the scale then current. Not a failure, which the core
	 * would log as a scale with no atlas. */
	if (!d3d_wait_idle(a))
		return FNL_OK;
	destroy_atlas(a);
	return build_atlas(a, si);
}

/* ---- building and tearing down ------------------------------------------- */

/* One arena of `bytes` per frame slot, in the upload heap and mapped for
 * good: the core appends straight into it, and the slot's fence (frame.c)
 * says when the GPU is done reading it. The upload heap is write-combined
 * and coherent, so nothing is flushed between the append and the draw. */
static FnlResult make_arenas(App *a, ID3D12Resource **bufs, size_t bytes,
							 void **maps)
{
	const D3D12_HEAP_PROPERTIES upl = { .Type = D3D12_HEAP_TYPE_UPLOAD };
	const D3D12_RESOURCE_DESC d     = {
			.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER,
			.Width            = (UINT64)bytes,
			.Height           = 1,
			.DepthOrArraySize = 1,
			.MipLevels        = 1,
			.Format           = DXGI_FORMAT_UNKNOWN,
			.SampleDesc       = { 1, 0 },
			.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
	};
	const D3D12_RANGE none = { 0, 0 };
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		if (FAILED(ID3D12Device_CreateCommittedResource(
				D3D(a)->device, &upl, D3D12_HEAP_FLAG_NONE, &d,
				D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource,
				(void **)&bufs[i])) ||
			FAILED(ID3D12Resource_Map(bufs[i], 0, &none, &maps[i]))) {
			maps[i] = NULL;
			return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
							"could not map a %zu-byte overlay arena", bytes);
		}
	}
	return FNL_OK;
}

static void destroy_arenas(ID3D12Resource **bufs, void **maps)
{
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		D3D_RELEASE(bufs[i]); /* unmaps it too */
		maps[i] = NULL;
	}
}

FnlResult d3d_create_overlay(App *a)
{
	struct RendererState *g = D3D(a);
	FNL_TRY(make_root(a));

	const size_t rect[2]   = { offsetof(RectInstance, rect),
							   offsetof(RectInstance, color) };
	const size_t shape[5]  = { offsetof(ShapeInstance, p0),
							   offsetof(ShapeInstance, p2),
							   offsetof(ShapeInstance, color),
							   offsetof(ShapeInstance, color2),
							   offsetof(ShapeInstance, shape_kind) };
	const size_t text[3]   = { offsetof(GlyphInstance, rect),
							   offsetof(GlyphInstance, uv),
							   offsetof(GlyphInstance, color) };
	const PsoDesc descs[9] = {
		{ "rectangle", BYTES(rect_vert_dxil), BYTES(rect_frag_dxil), rect, 2,
		  BLEND_NONE, DXGI_FORMAT_UNKNOWN },
		{ "stroke", BYTES(shape_vert_dxil), BYTES(shape_frag_dxil), shape, 5,
		  BLEND_ALPHA, DXGI_FORMAT_UNKNOWN },
		/* A caller's picture: one quad at the rectangle the push block names
		 * and no vertex input at all, so the corner is the vertex index. */
		{ "image", BYTES(image_vert_dxil), BYTES(image_frag_dxil), NULL, 0,
		  BLEND_ALPHA, DXGI_FORMAT_UNKNOWN },
		/* The subpixel variant always: dual-source blending is core in
		 * Direct3D 12, where Vulkan has it as an optional feature. */
		{ "text", BYTES(text_vert_dxil), BYTES(text_lcd_frag_dxil), text, 3,
		  BLEND_DUAL_SRC, DXGI_FORMAT_UNKNOWN },
		{ "fetch", BYTES(fullscreen_vert_dxil), BYTES(blit_frag_dxil), NULL, 0,
		  BLEND_NONE, DXGI_FORMAT_UNKNOWN },
		{ "MLAA", BYTES(fullscreen_vert_dxil), BYTES(mlaa_frag_dxil), NULL, 0,
		  BLEND_NONE, DXGI_FORMAT_UNKNOWN },
		/* The supersample resolve: the filter's vertex stage, one image
		 * read, and the destination's extent in the push block. */
		{ "SSAA", BYTES(fullscreen_vert_dxil), BYTES(ssaa_frag_dxil), NULL, 0,
		  BLEND_NONE, DXGI_FORMAT_UNKNOWN },
		/* The resolve: the fetch's vertex stage with a fragment stage that
		 * reads four images and writes two. */
		{ "TAAU", BYTES(fullscreen_vert_dxil), BYTES(taau_frag_dxil), NULL, 0,
		  BLEND_NONE, TAAU_DEPTH_FORMAT },
		/* The cover: a caller's picture's shaders, blended by a constant,
		 * for the frame read back before a move (d3d_overlay_cover()) --
		 * the image's and not the fetch's, for its scale: the frame was
		 * read back from an SDR swapchain, and a move onto a scRGB one
		 * would otherwise show it at 80 nits. */
		{ "cover", BYTES(image_vert_dxil), BYTES(image_frag_dxil), NULL, 0,
		  BLEND_CONSTANT, DXGI_FORMAT_UNKNOWN },
	};
	ID3D12PipelineState **out[9] = {
		&g->pso_rect, &g->pso_shape, &g->pso_image, &g->pso_text, &g->pso_blit,
		&g->pso_mlaa, &g->pso_ssaa,  &g->pso_taau,  &g->pso_cover
	};
	/* Built side by side: a driver compiles each DXIL to its own code, which
	 * with a cold shader cache is 10 to 60 ms a state and 120 ms in all on
	 * schenker's Intel, one after the other. The first is this thread's. A
	 * thread that will not start leaves its state to this one. */
	PsoJob jobs[9];
	FnlThread workers[9];
	bool started[9] = { false };
	for (int i = 0; i < 9; i++)
		jobs[i] = (PsoJob){ g->device, g->root, g->color_format, &descs[i],
							NULL };
	for (int i = 1; i < 9; i++)
		started[i] = fnl_thread_start(&workers[i], pso_job, &jobs[i]);
	pso_job(&jobs[0]);
	for (int i = 1; i < 9; i++) {
		if (started[i])
			fnl_thread_join(workers[i]);
		else
			pso_job(&jobs[i]);
	}
	bool built = true;
	for (int i = 0; i < 9; i++) {
		*out[i] = jobs[i].pso;
		built   = built && jobs[i].pso;
	}
	if (!built)
		return fnl_fail(FNL_ERR_SYSTEM,
						"the overlay's pipeline states did not build");

	/* The caller's images' views take the srv heap's slots after the library's
	 * own (d3d12_state.h, IMAGE_SETS_MAX): a second CBV_SRV_UAV heap may not be
	 * bound beside the first. */

	FNL_TRY(
		make_arenas(a, g->text_buf, TEXT_ARENA_BYTES, (void **)a->text_map));
	FNL_TRY(
		make_arenas(a, g->ovl_buf, OVERLAY_ARENA_BYTES, (void **)a->ovl_map));

	/* The scale is 120 until the render thread latches another, as on
	 * Vulkan. */
	a->font_si = -1;
	return build_atlas(a, scale_index(scale120(a)));
}

void d3d_destroy_overlay(App *a)
{
	struct RendererState *g = D3D(a);
	/* The caller's images first: their textures are this device's, and so is
	 * the heap that holds their views. Each is left with a null gpu, so
	 * a rebuilt device -- and a swap to another renderer -- uploads the copy
	 * again rather than handing the next renderer's image_free() an object
	 * that is not its. The queue was drained before this
	 * (destroy_device_objects()). */
	for (FnlImage *img = a->images; img; img = img->next) {
		D3dImageObj *o = img->gpu;
		if (!o)
			continue;
		img->gpu = NULL;
		D3D_RELEASE(o->tex);
		free(o);
	}
	memset(g->image_used, 0, sizeof g->image_used);
	destroy_atlas(a);
	destroy_arenas(g->text_buf, (void **)a->text_map);
	destroy_arenas(g->ovl_buf, (void **)a->ovl_map);
	D3D_RELEASE(g->cover_tex);
	g->cover_gen  = 0;
	g->cover_live = false;
	D3D_RELEASE(g->snap_read);
	g->snap_read_bytes = 0;
	D3D_RELEASE(g->pso_cover);
	D3D_RELEASE(g->pso_rect);
	D3D_RELEASE(g->pso_shape);
	D3D_RELEASE(g->pso_image);
	D3D_RELEASE(g->pso_text);
	D3D_RELEASE(g->pso_blit);
	D3D_RELEASE(g->pso_mlaa);
	D3D_RELEASE(g->pso_ssaa);
	D3D_RELEASE(g->pso_taau);
	D3D_RELEASE(g->root);
}

/* ---- drawing ------------------------------------------------------------- */

void d3d_own_state(App *a)
{
	struct RendererState *g        = D3D(a);
	ID3D12GraphicsCommandList *l   = g->list;
	if (!g->heaps_bound) {
		ID3D12DescriptorHeap *heaps[2] = { g->srv_heap, g->smp_heap };
		ID3D12GraphicsCommandList_SetDescriptorHeaps(l, 2, heaps);
		g->heaps_bound = true;
	}
	ID3D12GraphicsCommandList_SetGraphicsRootSignature(l, g->root);
	ID3D12GraphicsCommandList_IASetPrimitiveTopology(
		l, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
}

/* One triangle over the target, three vertices in the strip the overlay is
 * drawn in: a strip's first three vertices are the list's triangle, and
 * culling is off, so the topology is not switched for it and back. Called
 * only where the state is the library's own (d3d_own_state()). */
void d3d_fetch(App *a, ID3D12PipelineState *pso, int srv)
{
	ID3D12GraphicsCommandList *l = D3D(a)->list;
	ID3D12GraphicsCommandList_SetPipelineState(l, pso);
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
		l, ROOT_SRV, d3d_srv_gpu(a, srv));
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
		l, ROOT_SAMPLER, d3d_smp_gpu(a, SMP_LINEAR));
	ID3D12GraphicsCommandList_DrawInstanced(l, 3, 1, 0, 0);
}

/* TAAU's resolve: both tables four descriptors wide, from the run `srv` names
 * -- the scene, the history, the depth and the history's -- and the four
 * linear samplers, and the frame's offset and weight pushed as the eight
 * words the shader's `Push` block is (shaders/taau.frag, and TaauPush's
 * asserts). */
void d3d_fetch2(App *a, ID3D12PipelineState *pso, int srv, const TaauPush *pc)
{
	ID3D12GraphicsCommandList *l = D3D(a)->list;
	ID3D12GraphicsCommandList_SetPipelineState(l, pso);
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
		l, ROOT_SRV, d3d_srv_gpu(a, srv));
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
		l, ROOT_SAMPLER, d3d_smp_gpu(a, SMP_LINEAR));
	ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(
		l, ROOT_PUSH, (UINT)(sizeof *pc / 4), pc, 0);
	ID3D12GraphicsCommandList_DrawInstanced(l, 3, 1, 0, 0);
}

/* The supersample resolve: one image and its sampler, and the destination's
 * extent as the four words of SsaaPush (shaders/ssaa.frag). */
void d3d_fetch_push(App *a, ID3D12PipelineState *pso, int srv,
					const SsaaPush *pc)
{
	ID3D12GraphicsCommandList *l = D3D(a)->list;
	ID3D12GraphicsCommandList_SetPipelineState(l, pso);
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
		l, ROOT_SRV, d3d_srv_gpu(a, srv));
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
		l, ROOT_SAMPLER, d3d_smp_gpu(a, SMP_LINEAR));
	ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(
		l, ROOT_PUSH, (UINT)(sizeof *pc / 4), pc, 0);
	ID3D12GraphicsCommandList_DrawInstanced(l, 3, 1, 0, 0);
}

/* The instances appended since this kind was last flushed: the arena from
 * the kind's offset as the vertex buffer and the first instance where the
 * last flush stopped, so a second flush reads on with nothing copied, as on
 * Vulkan. */
static void flush(App *a, ID3D12PipelineState *pso, ID3D12Resource *buf,
				  size_t offset, size_t bytes, size_t stride,
				  const uint32_t *count, uint32_t *drawn)
{
	if (*count == *drawn || !D3D(a)->overlay_on || !pso || !buf)
		return;
	ID3D12GraphicsCommandList *l     = D3D(a)->list;
	const D3D12_VERTEX_BUFFER_VIEW v = {
		.BufferLocation = ID3D12Resource_GetGPUVirtualAddress(buf) + offset,
		.SizeInBytes    = (UINT)(bytes - offset),
		.StrideInBytes  = (UINT)stride,
	};
	ID3D12GraphicsCommandList_SetPipelineState(l, pso);
	ID3D12GraphicsCommandList_IASetVertexBuffers(l, 0, 1, &v);
	const D3dOverlayPush push = { .screen = { (float)a->extent.w,
											  (float)a->extent.h } };
	ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(
		l, ROOT_PUSH, sizeof push / 4, &push, 0);
	ID3D12GraphicsCommandList_DrawInstanced(l, 4, *count - *drawn, 0, *drawn);
	*drawn = *count;
}

void d3d_overlay_flush_rects(App *a)
{
	flush(a, D3D(a)->pso_rect, D3D(a)->ovl_buf[a->ovl_img], 0,
		  OVERLAY_ARENA_BYTES, sizeof(RectInstance), &a->rect_count,
		  &a->rect_drawn);
}

void d3d_overlay_flush_shapes(App *a)
{
	flush(a, D3D(a)->pso_shape, D3D(a)->ovl_buf[a->ovl_img], OVERLAY_SHAPE_OFF,
		  OVERLAY_ARENA_BYTES, sizeof(ShapeInstance), &a->shape_count,
		  &a->shape_drawn);
}

/* NULL restores the whole image. Row 0 is the top, as on Vulkan. */
void d3d_overlay_scissor(App *a, const FnlRect *r)
{
	if (!D3D(a)->overlay_on)
		return;
	D3D12_RECT s = { 0, 0, a->extent.w, a->extent.h };
	if (r) {
		s.left   = r->x;
		s.top    = r->y;
		s.right  = r->x + r->w;
		s.bottom = r->y + r->h;
	}
	ID3D12GraphicsCommandList_RSSetScissorRects(D3D(a)->list, 1, &s);
}

/* ---- the cover ----------------------------------------------------------- */

/* App::snap into a texture of this device, as build_atlas() uploads the
 * atlas: BGRA, the snapshot's order (app_snapshot_set()), as the
 * texture's format, and _SRGB as every colour view is, so the bytes
 * round-trip through the sampler and the target unchanged. Rows on the
 * pitch alignment in the upload buffer; the list waited for. The one before,
 * from an earlier move on this device, goes after a drain: Direct3D 12
 * keeps nothing alive for a list in flight. */
static bool cover_upload(App *a)
{
	struct RendererState *g = D3D(a);
	if (g->cover_tex) {
		if (!d3d_wait_idle(a))
			return false;
		D3D_RELEASE(g->cover_tex);
	}
	const DXGI_FORMAT fmt = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
	const int w = a->snap_w, h = a->snap_h;
	const size_t row   = (size_t)w * 4u;
	const size_t pitch = (row + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) &
						 ~(size_t)(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);

	bool ok                       = false;
	ID3D12Resource *up            = NULL;
	ID3D12CommandAllocator *alloc = NULL;
	ID3D12GraphicsCommandList *l  = NULL;

	const D3D12_HEAP_PROPERTIES dflt = { .Type = D3D12_HEAP_TYPE_DEFAULT };
	const D3D12_HEAP_PROPERTIES upl  = { .Type = D3D12_HEAP_TYPE_UPLOAD };
	const D3D12_RESOURCE_DESC td     = {
			.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
			.Width            = (UINT64)w,
			.Height           = (UINT)h,
			.DepthOrArraySize = 1,
			.MipLevels        = 1,
			.Format           = fmt,
			.SampleDesc       = { 1, 0 },
			.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN,
	};
	const D3D12_RESOURCE_DESC bd = {
		.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER,
		.Width            = (UINT64)(pitch * (size_t)h),
		.Height           = 1,
		.DepthOrArraySize = 1,
		.MipLevels        = 1,
		.Format           = DXGI_FORMAT_UNKNOWN,
		.SampleDesc       = { 1, 0 },
		.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
	};
	if (FAILED(ID3D12Device_CreateCommittedResource(
			g->device, &dflt, D3D12_HEAP_FLAG_NONE, &td,
			D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
			(void **)&g->cover_tex)) ||
		FAILED(ID3D12Device_CreateCommittedResource(
			g->device, &upl, D3D12_HEAP_FLAG_NONE, &bd,
			D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource,
			(void **)&up)))
		goto out;
	unsigned char *map     = NULL;
	const D3D12_RANGE none = { 0, 0 };
	if (FAILED(ID3D12Resource_Map(up, 0, &none, (void **)&map)))
		goto out;
	for (int y = 0; y < h; y++)
		memcpy(map + (size_t)y * pitch, a->snap_px + (size_t)y * row, row);
	ID3D12Resource_Unmap(up, 0, NULL);

	HRESULT hr = ID3D12Device_CreateCommandAllocator(
		g->device, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator,
		(void **)&alloc);
	if (SUCCEEDED(hr))
		hr = ID3D12Device_CreateCommandList(
			g->device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, NULL,
			&IID_ID3D12GraphicsCommandList, (void **)&l);
	if (FAILED(hr))
		goto out;
	const D3D12_TEXTURE_COPY_LOCATION dst = {
		.pResource        = g->cover_tex,
		.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
		.SubresourceIndex = 0,
	};
	const D3D12_TEXTURE_COPY_LOCATION src = {
		.pResource = up,
		.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
		.PlacedFootprint = {
			.Offset = 0,
			.Footprint = {
				.Format = fmt,
				.Width = (UINT)w,
				.Height = (UINT)h,
				.Depth = 1,
				.RowPitch = (UINT)pitch,
			},
		},
	};
	ID3D12GraphicsCommandList_CopyTextureRegion(l, &dst, 0, 0, 0, &src, NULL);
	const D3D12_RESOURCE_BARRIER to_read = {
		.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
		.Transition = {
			.pResource   = g->cover_tex,
			.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
			.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST,
			.StateAfter  = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
		},
	};
	ID3D12GraphicsCommandList_ResourceBarrier(l, 1, &to_read);
	if (d3d_run_once(a, l) < 0)
		goto out;

	const D3D12_SHADER_RESOURCE_VIEW_DESC v = {
		.Format                  = fmt,
		.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D,
		.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
		.Texture2D               = { .MipLevels = 1 },
	};
	ID3D12Device_CreateShaderResourceView(g->device, g->cover_tex, &v,
										  d3d_srv_cpu(a, SRV_COVER));
	ok = true;
out:
	D3D_RELEASE(l);
	D3D_RELEASE(alloc);
	D3D_RELEASE(up);
	if (!ok)
		D3D_RELEASE(g->cover_tex);
	return ok;
}

/* The cover over the window at `alpha`: a picture drawn at the cover's
 * pipeline state, its weight the blend factor. Uploaded once per snapshot
 * (App::snap_gen) and tried once. */
bool d3d_overlay_cover(App *a, float alpha)
{
	struct RendererState *g = D3D(a);
	if (!g->overlay_on || !a->snap_valid || !g->pso_cover)
		return false;
	if (g->cover_gen != a->snap_gen) {
		g->cover_gen  = a->snap_gen;
		g->cover_live = cover_upload(a);
		if (!g->cover_live)
			fnl_log(FNL_LOG_WARN,
					"the frame read back before the move "
					"would not upload; the move dissolves from black");
	}
	if (!g->cover_live || !g->cover_tex)
		return false;
	/* All four: the colour blend reads the factor's colour channels, not
	 * its alpha (pso_make()). With the weight in the alpha alone the cover
	 * drew nothing, on both laptops and on WARP, and every move cut. */
	const FLOAT k[4] = { alpha, alpha, alpha, alpha };
	ID3D12GraphicsCommandList *l = g->list;
	ID3D12GraphicsCommandList_OMSetBlendFactor(l, k);
	/* Over the whole window, as a picture is drawn (d3d_overlay_image()). */
	ID3D12GraphicsCommandList_SetPipelineState(l, g->pso_cover);
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
		l, ROOT_SRV, d3d_srv_gpu(a, SRV_COVER));
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
		l, ROOT_SAMPLER, d3d_smp_gpu(a, SMP_LINEAR));
	ID3D12GraphicsCommandList_IASetPrimitiveTopology(
		l, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3dImagePush push = {
		.rect   = { 0.0f, 0.0f, (float)a->extent.w, (float)a->extent.h },
		.screen = { (float)a->extent.w, (float)a->extent.h },
		.scale  = a->draw_color.sdr_scale,
	};
	ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(
		l, ROOT_PUSH, sizeof push / 4, &push, 0);
	ID3D12GraphicsCommandList_DrawInstanced(l, 6, 1, 0, 0);
	ID3D12GraphicsCommandList_IASetPrimitiveTopology(
		l, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
	return true;
}

/* The seam's cover_release: after a drain, since Direct3D 12 keeps nothing
 * alive for a list in flight. A drain refused (a lost device) keeps both,
 * for the teardown that follows. SRV_COVER is nulled with it
 * (d3d_srv_null()). */
void d3d_cover_release(App *a)
{
	struct RendererState *g = D3D(a);
	if ((!g->cover_tex && !g->snap_read) || !d3d_wait_idle(a))
		return;
	D3D_RELEASE(g->cover_tex);
	g->cover_live = false;
	D3D_RELEASE(g->snap_read);
	g->snap_read_bytes = 0;
	d3d_srv_null(a, SRV_COVER);
}

FnlResult d3d_text_end(App *a)
{
	struct RendererState *g = D3D(a);
	if (a->text_count == a->text_drawn || !g->overlay_on || !g->pso_text ||
		!g->font_tex)
		return FNL_OK;
	ID3D12GraphicsCommandList *l     = g->list;
	const D3D12_VERTEX_BUFFER_VIEW v = {
		.BufferLocation =
			ID3D12Resource_GetGPUVirtualAddress(g->text_buf[a->text_img]),
		.SizeInBytes   = (UINT)TEXT_ARENA_BYTES,
		.StrideInBytes = (UINT)sizeof(GlyphInstance),
	};
	ID3D12GraphicsCommandList_SetPipelineState(l, g->pso_text);
	ID3D12GraphicsCommandList_IASetVertexBuffers(l, 0, 1, &v);
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
		l, ROOT_SRV, d3d_srv_gpu(a, SRV_ATLAS));
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
		l, ROOT_SAMPLER, d3d_smp_gpu(a, SMP_NEAREST));

	/* As on Vulkan: the blend space, and the width of one atlas texel, which
	 * is zero -- the grayscale answer -- for a resampled scale. */
	const D3dTextPush push = {
		.screen  = { (float)a->extent.w, (float)a->extent.h },
		.srgb    = a->linear_target ? 1u : 0u,
		.texel_u = text_resampled(a) || a->font_atlas_w <= 0
					   ? 0.0f
					   : 1.0f / (float)a->font_atlas_w,
	};
	ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(
		l, ROOT_PUSH, sizeof push / 4, &push, 0);
	ID3D12GraphicsCommandList_DrawInstanced(l, 4, a->text_count - a->text_drawn,
											0, a->text_drawn);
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
 * The upload has a list of its own, submitted ahead of the frame's and not
 * waited for. Direct3D 12 keeps nothing alive for a list in flight, so that
 * list, its allocator and the staging buffer are kept until the fence has
 * passed the copy (d3d_images_retire()).
 */

/* The lowest image descriptor nothing holds, or -1 where every one is
 * taken -- one image that does not appear, as past the end of Vulkan's
 * descriptor pool. */
static int image_slot_take(App *a)
{
	struct RendererState *g = D3D(a);
	for (int i = 0; i < IMAGE_SETS_MAX; i++) {
		const uint64_t bit = 1ull << (i % 64);
		if (!(g->image_used[i / 64] & bit)) {
			g->image_used[i / 64] |= bit;
			return i;
		}
	}
	return -1;
}

/* The slot's view is nulled with it: the queue is done with the texture
 * (d3d_srv_null()). */
static void image_slot_give(App *a, int slot)
{
	D3D(a)->image_used[slot / 64] &= ~(1ull << (slot % 64));
	d3d_srv_null(a, SRV_COUNT + slot);
}

static D3D12_CPU_DESCRIPTOR_HANDLE image_srv_cpu(App *a, int slot)
{
	return d3d_srv_cpu(a, SRV_COUNT + slot);
}

static D3D12_GPU_DESCRIPTOR_HANDLE image_srv_gpu(App *a, int slot)
{
	return d3d_srv_gpu(a, SRV_COUNT + slot);
}

bool d3d_image_supported(const App *a)
{
	return a->renderer_state != NULL && D3D(a)->pso_image != NULL;
}

/* Close an upload's list, execute it and fence it, without waiting. 1: the
 * keep list owns the three objects now. 0: done and idle (the fence would not
 * be signalled and the queue was drained instead): the caller releases them.
 * -1: failed, nothing taken. */
static int upload_submit(App *a, ID3D12GraphicsCommandList *l,
						 ID3D12CommandAllocator *alloc, ID3D12Resource *up)
{
	struct RendererState *g = D3D(a);
	D3dUpload *u            = calloc(1, sizeof *u);
	if (!u)
		return -1;
	HRESULT hr = ID3D12GraphicsCommandList_Close(l);
	if (FAILED(hr)) {
		free(u);
		fnl_log(FNL_LOG_WARN, "an image upload's list did not close (0x%08lx)",
				(unsigned long)hr);
		return -1;
	}
	ID3D12CommandList *lists[1] = { (ID3D12CommandList *)l };
	ID3D12CommandQueue_ExecuteCommandLists(g->queue, 1, lists);
	hr = ID3D12CommandQueue_Signal(g->queue, g->fence, g->fenced + 1);
	if (FAILED(hr)) {
		free(u);
		return d3d_wait_idle(a) ? 0 : -1;
	}
	u->up       = up;
	u->alloc    = alloc;
	u->l        = l;
	u->at       = ++g->fenced;
	u->next     = g->upl_keep;
	g->upl_keep = u;
	return 1;
}

/* One image's texture, from the copy the library kept, and the view of it in
 * one of the srv heap's image slots. False where anything failed, with
 * img->gpu left null: the draw is skipped and the caller's picture does not
 * appear, which is what fnl_image_supported() promised. One past the largest
 * texture is refused here and not by the device, which a Debug tree's layer
 * would log at every frame that tries it. */
static bool image_upload(App *a, FnlImage *img)
{
	struct RendererState *g = D3D(a);
	if (img->w > D3D_MAX_EXTENT || img->h > D3D_MAX_EXTENT)
		return false;
	D3dImageObj *o          = calloc(1, sizeof *o);
	if (!o)
		return false;
	int slot = image_slot_take(a);
	if (slot < 0 && D3D(a)->img_retire) {
		/* A destroyed image's slot waits on the fence: a heap that looks full
		 * may only be waiting for the queue. Not where none is waiting, or
		 * the image past the last slot would drain the queue every frame
		 * it is drawn in. */
		(void)d3d_wait_idle(a);
		d3d_images_retire(a, false);
		slot = image_slot_take(a);
	}
	if (slot < 0) {
		free(o);
		return false;
	}

	/* _SRGB, as the cover and the atlas: the sampler decodes each texel to
	 * linear, which is what the target takes whether it encodes on write or
	 * is float. Rows on the pitch alignment in the upload buffer. */
	const DXGI_FORMAT fmt = a->linear_target ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
											: DXGI_FORMAT_R8G8B8A8_UNORM;
	const int w = img->w, h = img->h;
	const size_t row   = (size_t)w * 4u;
	const size_t pitch = (row + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) &
						 ~(size_t)(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);

	bool ok                       = false;
	ID3D12Resource *up            = NULL;
	ID3D12CommandAllocator *alloc = NULL;
	ID3D12GraphicsCommandList *l  = NULL;

	const D3D12_HEAP_PROPERTIES dflt = { .Type = D3D12_HEAP_TYPE_DEFAULT };
	const D3D12_HEAP_PROPERTIES upl  = { .Type = D3D12_HEAP_TYPE_UPLOAD };
	const D3D12_RESOURCE_DESC td     = {
			.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
			.Width            = (UINT64)w,
			.Height           = (UINT)h,
			.DepthOrArraySize = 1,
			.MipLevels        = 1,
			.Format           = fmt,
			.SampleDesc       = { 1, 0 },
			.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN,
	};
	const D3D12_RESOURCE_DESC bd = {
		.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER,
		.Width            = (UINT64)(pitch * (size_t)h),
		.Height           = 1,
		.DepthOrArraySize = 1,
		.MipLevels        = 1,
		.Format           = DXGI_FORMAT_UNKNOWN,
		.SampleDesc       = { 1, 0 },
		.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
	};
	if (FAILED(ID3D12Device_CreateCommittedResource(
			g->device, &dflt, D3D12_HEAP_FLAG_NONE, &td,
			D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
			(void **)&o->tex)) ||
		FAILED(ID3D12Device_CreateCommittedResource(
			g->device, &upl, D3D12_HEAP_FLAG_NONE, &bd,
			D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource,
			(void **)&up)))
		goto out;
	unsigned char *map     = NULL;
	const D3D12_RANGE none = { 0, 0 };
	if (FAILED(ID3D12Resource_Map(up, 0, &none, (void **)&map)))
		goto out;
	for (int y = 0; y < h; y++)
		memcpy(map + (size_t)y * pitch,
			   (const unsigned char *)img->pixels + (size_t)y * row, row);
	ID3D12Resource_Unmap(up, 0, NULL);

	HRESULT hr = ID3D12Device_CreateCommandAllocator(
		g->device, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator,
		(void **)&alloc);
	if (SUCCEEDED(hr))
		hr = ID3D12Device_CreateCommandList(
			g->device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, NULL,
			&IID_ID3D12GraphicsCommandList, (void **)&l);
	if (FAILED(hr))
		goto out;
	const D3D12_TEXTURE_COPY_LOCATION dst = {
		.pResource        = o->tex,
		.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
		.SubresourceIndex = 0,
	};
	const D3D12_TEXTURE_COPY_LOCATION src = {
		.pResource = up,
		.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
		.PlacedFootprint = {
			.Offset = 0,
			.Footprint = {
				.Format = fmt,
				.Width = (UINT)w,
				.Height = (UINT)h,
				.Depth = 1,
				.RowPitch = (UINT)pitch,
			},
		},
	};
	ID3D12GraphicsCommandList_CopyTextureRegion(l, &dst, 0, 0, 0, &src, NULL);
	const D3D12_RESOURCE_BARRIER to_read = {
		.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
		.Transition = {
			.pResource   = o->tex,
			.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
			.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST,
			.StateAfter  = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
		},
	};
	ID3D12GraphicsCommandList_ResourceBarrier(l, 1, &to_read);
	/* Submitted and not waited for: the frame's own list goes on the queue
	 * after this one, so its draw sees the texture ready, and nothing here
	 * needs the GPU's answer. The list, allocator and staging buffer are kept
	 * until the fence says the copy has run. */
	const int took = upload_submit(a, l, alloc, up);
	if (took < 0)
		goto out;
	if (took > 0) {
		l     = NULL;
		alloc = NULL;
		up    = NULL;
	}

	const D3D12_SHADER_RESOURCE_VIEW_DESC v = {
		.Format                  = fmt,
		.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D,
		.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
		.Texture2D               = { .MipLevels = 1 },
	};
	ID3D12Device_CreateShaderResourceView(g->device, o->tex, &v,
										  image_srv_cpu(a, slot));
	ok = true;
out:
	D3D_RELEASE(l);
	D3D_RELEASE(alloc);
	D3D_RELEASE(up);
	if (!ok) {
		/* The handles a failed call wrote are undefined, and o was zeroed by
		 * calloc(): letting go of any prefix is safe. */
		D3D_RELEASE(o->tex);
		image_slot_give(a, slot);
		free(o);
		return false;
	}
	o->slot  = (uint32_t)slot;
	img->gpu = o;
	return true;
}

void d3d_overlay_image(App *a, FnlImage *img, int x, int y, int w, int h)
{
	struct RendererState *g      = D3D(a);
	ID3D12GraphicsCommandList *l = g->list;
	if (!g->overlay_on || !l || !g->pso_image)
		return;

	if (!img->gpu && !image_upload(a, img)) {
		image_refused(img);
		return;
	}
	img->refused = false;

	/* What was appended before it is behind it: the core flushed the
	 * rectangles and strokes before this call, so the image lands between
	 * them as it did in call order. */
	ID3D12GraphicsCommandList_SetPipelineState(l, g->pso_image);
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
		l, ROOT_SRV, image_srv_gpu(a, (int)((D3dImageObj *)img->gpu)->slot));
	ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
		l, ROOT_SAMPLER, d3d_smp_gpu(a, SMP_LINEAR));
	ID3D12GraphicsCommandList_IASetPrimitiveTopology(
		l, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	const D3dImagePush push = {
		.rect   = { (float)x, (float)y, (float)w, (float)h },
		.screen = { (float)a->extent.w, (float)a->extent.h },
		.scale  = a->draw_color.sdr_scale,
	};
	ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(
		l, ROOT_PUSH, sizeof push / 4, &push, 0);
	ID3D12GraphicsCommandList_DrawInstanced(l, 6, 1, 0, 0);
	/* Back to the strip everything else here is drawn as (d3d_own_state()):
	 * the image is the one draw of the overlay's that is a list. */
	ID3D12GraphicsCommandList_IASetPrimitiveTopology(
		l, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
}

static void image_obj_destroy(App *a, D3dImageObj *o)
{
	D3D_RELEASE(o->tex);
	image_slot_give(a, (int)o->slot);
	free(o);
}

/* Let go what the queue is done with: the images destroyed, and the uploads'
 * lists and staging buffers. Each carries the fence value that follows every
 * list that may name it, so this is a look at the fence and never a drain;
 * `all` is the device about to go, after a drain. A lost device's fence reads
 * as past every value, and the release goes ahead all the same -- it is legal
 * there, and leaving it leaks. */
void d3d_images_retire(App *a, bool all)
{
	struct RendererState *g = D3D(a);
	const uint64_t done =
		g->fence ? ID3D12Fence_GetCompletedValue(g->fence) : UINT64_MAX;

	D3dImageObj *o = g->img_retire, *keep = NULL;
	while (o) {
		D3dImageObj *next = o->retire_next;
		if (all || o->retire_at <= done) {
			image_obj_destroy(a, o);
		} else {
			o->retire_next = keep;
			keep           = o;
		}
		o = next;
	}
	g->img_retire = keep;

	D3dUpload *u = g->upl_keep, *held = NULL;
	while (u) {
		D3dUpload *next = u->next;
		if (all || u->at <= done) {
			D3D_RELEASE(u->l);
			D3D_RELEASE(u->alloc);
			D3D_RELEASE(u->up);
			free(u);
		} else {
			u->next = held;
			held    = u;
		}
		u = next;
	}
	g->upl_keep = held;
}

bool d3d_images_held(const App *a)
{
	return D3D(a)->img_retire != NULL || D3D(a)->upl_keep != NULL;
}

/* The frame's list is on the queue, signalling `value`: the images destroyed
 * while it was being recorded are let go once that has passed. */
void d3d_images_tag(App *a, uint64_t value)
{
	for (D3dImageObj *o = D3D(a)->img_retire; o; o = o->retire_next)
		if (o->retire_at == RETIRE_UNTAGGED)
			o->retire_at = value;
}

void d3d_image_free(App *a, FnlImage *img)
{
	struct RendererState *g = D3D(a);
	D3dImageObj *o          = img->gpu;
	if (!o)
		return;
	img->gpu = NULL;
	/* Let go once the queue is done with it, not at once: the list being
	 * recorded names the texture and reads the descriptor this holds, and so
	 * may any submitted list of the frame slots in flight, and a descriptor
	 * given back is one a later image writes. Inside a recording the value is
	 * the frame's own, which submit() tags (d3d_images_tag()); outside, the
	 * last list submitted is the last that can name it. */
	o->retire_at   = a->overlay_open ? RETIRE_UNTAGGED : g->fenced;
	o->retire_next = g->img_retire;
	g->img_retire  = o;
}
