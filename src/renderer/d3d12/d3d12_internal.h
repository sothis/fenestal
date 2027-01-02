/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * What the files of the Direct3D 12 renderer share with each other and with
 * nothing else. src/core/ and src/backend/ reach this directory through
 * FnlRendererVtbl (core/renderer.h) and the few overlay entry points
 * core/app.h declares. The renderer's state is in d3d12_state.h, behind
 * App::renderer_state.
 *
 * In C, through COM's C macros. WIDL_C_INLINE_WRAPPERS is what makes a
 * method returning a structure -- GetCPUDescriptorHandleForHeapStart --
 * callable from C with mingw-w64's headers: the C vtable entry takes the
 * result as a hidden first argument, and the wrapper passes it.
 *
 * Included after "core/app.h", which every .c names first. That has
 * included <windows.h> and with it <unknwn.h> before COBJMACROS is defined
 * here, so IUnknown's own macros are missing and D3D_RELEASE goes through
 * the vtable; the D3D12 and DXGI headers, included below, have theirs.
 */

#ifndef FNL_D3D12_INTERNAL_H
#define FNL_D3D12_INTERNAL_H

#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS

#include "core/app.h"

#include <d3d12.h>
#include <dxgi1_6.h>

#include "renderer/d3d12/d3d12_dyn.h"
#include "renderer/d3d12/d3d12_state.h"

#include <fenestal/fnl_d3d12.h>

/* Release a COM object and null the pointer; nothing for a null one. */
#define D3D_RELEASE(p)                                                         \
	do {                                                                       \
		if (p) {                                                               \
			IUnknown *u_ = (IUnknown *)(void *)(p);                            \
			u_->lpVtbl->Release(u_);                                           \
			(p) = NULL;                                                        \
		}                                                                      \
	} while (0)

/* A failed HRESULT as a recorded result, with what failed and the code. */
FNL_MUST_USE FnlResult d3d_fail(FnlResult code, const char *what, HRESULT hr);

/* The SDR formats: the swapchain's buffers are UNORM, as the flip model
 * requires, and drawn through _SRGB views, so a write is encoded and a blend
 * is linear, as on Vulkan's _SRGB surface. HDR pairs
 * R16G16B16A16_FLOAT with itself instead (RendererState::back_format,
 * color_format), which holds linear light as written. */
#define D3D_BACK_FORMAT DXGI_FORMAT_R8G8B8A8_UNORM
#define D3D_COLOR_FORMAT DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
#define D3D_DEPTH_FORMAT DXGI_FORMAT_D32_FLOAT

/* How long one wait on the queue's fence lasts before the loss is looked
 * for again. */
#define FENCE_WAIT_MS 100

/* ---- device.c ------------------------------------------------------------ */
/* Whether `hr` says the device is gone, which flags App::device_lost; and
 * whether the device says so of itself. */
bool d3d_hr_lost(App *a, HRESULT hr);
bool d3d_device_lost(App *a);
/* Signal the queue and wait until the device has reached it: every
 * submission before this is finished. Where the queue will not take the
 * signal on a live device, the last value it did take is waited for
 * instead: what was submitted after that is behind no fence, and nothing
 * can wait for it. False on a loss. */
bool d3d_wait_idle(App *a);
/* Until the shown waiter is done with the frame handed to it: ahead of
 * ResizeBuffers and of the swapchain's release. */
void d3d_shown_idle(App *a);
/* Ahead of the swapchain's release for good: an ack still held is
 * released and the thread is gone when this returns. */
void d3d_shown_stop(App *a);
/* Close, submit and wait for a list recorded once -- an upload. */
FNL_MUST_USE FnlResult d3d_run_once(App *a, ID3D12GraphicsCommandList *l);
/* A Debug tree's: what the debug layer has said since, into the log. */
void d3d_drain_messages(App *a);

/* ---- surface_win32.c: the bridge ----------------------------------------- */
/* The swapchain for the window, flip model, D3D_BUFFERS buffers at
 * App::extent, its frame-latency object set. `recolour` resolves the output's
 * colour again -- the device build's, where the pipelines are built after it;
 * a remake at a new vsync keeps the colour it has. `vsync` is the caller's
 * one reading of App::vsync, handed on so that the flags and what is decided
 * beside them come from the same answer. */
FNL_MUST_USE FnlResult d3d_bridge_swapchain(App *a, bool recolour, bool vsync);
/* Whether the window's monitor wants another build: in another space than
 * the device was built for, or with SDR white at another level, which the
 * palette is converted for. Another monitor than it was, or the same one
 * after a change of the displays -- the user's HDR switch is one. Asked once
 * a frame, and only of a window that asked for HDR and named no space of its
 * own. A peak that alone is another is published and the build stands. */
bool d3d_bridge_colour_moved(App *a);
UINT d3d_swapchain_flags(const App *a, bool vsync);
/* The swapchain made again at the flags that policy asks, the old one let go:
 * the one way a live fnl_set_vsync() moves ALLOW_TEARING. */
FNL_MUST_USE FnlResult d3d_swapchain_remake(App *a, bool vsync);

/* ---- target.c ------------------------------------------------------------ */
/* The largest texture Direct3D 12 promises at feature level 11_0, which is
 * the ceiling the scale is resolved against. */
#define D3D_MAX_EXTENT D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
D3D12_CPU_DESCRIPTOR_HANDLE d3d_rtv(App *a, int slot);
D3D12_CPU_DESCRIPTOR_HANDLE d3d_dsv(App *a, int slot);
D3D12_GPU_DESCRIPTOR_HANDLE d3d_srv_gpu(App *a, int slot);
D3D12_CPU_DESCRIPTOR_HANDLE d3d_srv_cpu(App *a, int slot);
D3D12_GPU_DESCRIPTOR_HANDLE d3d_smp_gpu(App *a, int slot);
/* A null view in the srv heap's `slot`, where a view's resource was let go
 * once the queue is done with it. */
void d3d_srv_null(App *a, int slot);
/* One shader-visible-or-not heap of `n` descriptors of `type`, with its
 * descriptor stride. A caller's images share the srv heap (d3d12_state.h). */
FNL_MUST_USE FnlResult d3d_make_heap(App *a, D3D12_DESCRIPTOR_HEAP_TYPE type,
									 UINT n, bool visible,
									 ID3D12DescriptorHeap **out, UINT *inc);
FNL_MUST_USE FnlResult d3d_make_heaps(App *a);
/* The swapchain's buffers and the window's depth at the size the frame
 * policy settled, resizing the swapchain when it has another: the
 * rebuild. */
Extent d3d_window_buffer(App *a, Extent *window);
FNL_MUST_USE FnlResult d3d_window_images(App *a);
void d3d_release_window_images(App *a);
void d3d_scene_set_size(App *a, int base_w, int base_h, int render_w,
						int render_h);
bool d3d_scene_ensure_aa(App *a, bool want_ms, bool want_mlaa, bool want_taau);
void d3d_destroy_targets(App *a);
/* A resource-state transition on the open list. */
void d3d_barrier(App *a, ID3D12Resource *r, D3D12_RESOURCE_STATES from,
				 D3D12_RESOURCE_STATES to);

/* ---- overlay.c ----------------------------------------------------------- */
FNL_MUST_USE FnlResult d3d_create_overlay(App *a);
/* shaders/fullscreen.vert's DXIL, defined in overlay.c alone. */
void d3d_fullscreen_vs(const void **code, size_t *bytes);
void d3d_destroy_overlay(App *a);
FNL_MUST_USE FnlResult d3d_text_set_scale(App *a, int s120);
/* The library's own state on the open list: root signature, heaps,
 * topology. Set before every draw of the library's own, since on_record
 * may have left anything bound. */
void d3d_own_state(App *a);
/* The fetch or the filter, one covering triangle reading `srv` at
 * `pso`. */
void d3d_fetch(App *a, ID3D12PipelineState *pso, int srv);
/* TAAU's resolve: the same triangle with four consecutive descriptors read --
 * the run `srv` names the first of -- at the offset and weight `pc` names. */
void d3d_fetch2(App *a, ID3D12PipelineState *pso, int srv, const TaauPush *pc);
/* The supersample resolve: the same triangle reading one image at `srv` and
 * handed the destination's extent in the push block `pc`. */
void d3d_fetch_push(App *a, ID3D12PipelineState *pso, int srv,
					const SsaaPush *pc);
/* Whether this device draws a caller's image at all: false refuses
 * fnl_image_create() rather than drawing nothing. */
bool d3d_image_supported(const App *a);
/* Draw `img`, or the part of it `d` names, uploading the library's copy of
 * its pixels first where this device has no texture of it yet. */
void d3d_overlay_image(App *a, FnlImage *img, const ImageDraw *d);
void d3d_image_free(App *a, FnlImage *img);
/* The images d3d_image_free() deferred, and the uploads' lists, let go once
 * the fence has passed what may name them: from every draw_frame(), and with
 * the device about to be destroyed (`all`, after a drain). d3d_images_tag()
 * dates the ones destroyed inside a recording once its list is submitted.
 * overlay.c. */
void d3d_images_retire(App *a, bool all);
/* The seam's retiring: whether d3d_images_retire() still holds anything,
 * which only a frame's slot wait lets go. */
bool d3d_images_held(const App *a);
void d3d_images_tag(App *a, uint64_t value);

/* ---- frame.c ------------------------------------------------------------- */
bool d3d_draw_frame(App *a, uint32_t frame, const FnlDrawState *ds,
					uint32_t cfg_serial, bool cfg_pending);
int d3d_active_samples(const App *a, const FnlDrawState *ds);
void d3d_gpu_time_poll(App *a);

/* The overlay's draws, the seam's overlay entries before the cover. */
void d3d_overlay_flush_rects(App *a);
void d3d_overlay_flush_shapes(App *a);
void d3d_overlay_scissor(App *a, const FnlRect *r);
FNL_MUST_USE FnlResult d3d_text_end(App *a);
/* The seam's glyphs_upload: the program's own characters into the atlas. */
bool d3d_glyphs_upload(App *a, const unsigned char *px, int pitch, int y0,
					   const FnlRect *r, int n);
/* The seam's overlay_cover: App::snap over the window at `alpha`. */
bool d3d_overlay_cover(App *a, float alpha);
/* The seam's cover_release: the cover and the snapshot's readback let go. */
void d3d_cover_release(App *a);
/* The seam's still_ entries: a screenshot's copy (frame.c). */
void d3d_still_prepare(App *a);
void d3d_still_poll(App *a);
void d3d_still_free(App *a);

/* ---- pixels.c: the pixel scene's three entries ------------------------- */
void d3d_pixels_created(App *a);
void d3d_pixels_lost(App *a);
void d3d_pixels_record(App *a, const FnlFrame *f);

#endif /* FNL_D3D12_INTERNAL_H */
