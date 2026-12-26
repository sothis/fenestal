/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Everything about the Direct3D 12 renderer that no file outside
 * src/renderer/d3d12/ may see: its state, behind App::renderer_state.
 * d3d12_internal.h includes it, after <d3d12.h>; nothing else does.
 *
 * App::renderer_state is allocated by create_instance() and freed by
 * destroy_instance(), so it exists from the first entry of the seam to the
 * last. The [any] entries -- device_name, present_mode_name, max_samples --
 * read only App's own atomics, and App::gpu_name under App::lock, and never
 * it.
 */

#ifndef FNL_D3D12_STATE_H
#define FNL_D3D12_STATE_H

/* What the state is made of: the D3D12 and DXGI types, the two counters and
 * bool it holds, and MAX_FRAMES_IN_FLIGHT. Included here as well as from
 * d3d12_internal.h, which is the only file that includes this one, so the
 * header stands on its own where it is read -- the guards make the second
 * inclusion of each a no-op. */
#include "core/app.h"

#include <d3d12.h>
#include <dxgi1_6.h>

/* The renderer's state, from an App. */
#define D3D(a) ((a)->renderer_state)

/* Back buffers in the swapchain. Three: a flip-model swapchain wants two
 * at least, and the third keeps the queue from waiting on the display. */
#define D3D_BUFFERS 3

/* Presents refused in a row, with the device alive, before it is rebuilt:
 * more than one, since a mode change can refuse a frame and take the next;
 * few, since each is a frame the window does not show. Not measured. */
#define D3D_PRESENT_FAILS 8

/* The fixed descriptor slots. Render targets: the back buffers, then the
 * scene's images, its multisampled one, the supersampled grid, MLAA's output
 * and TAAU's histories; depth: the window's, then those three scenes'; shader
 * resources, in the one shader-visible heap: the atlas, the scene, MLAA's
 * output, the cover, the grid, the histories and the runs TAAU's resolve
 * reads; samplers: nearest for the atlas, linear for the rest. */
enum {
	RTV_BACK0 = 0,
	RTV_SCENE = D3D_BUFFERS,
	RTV_SCENE_MS,
	RTV_SS,
	RTV_MLAA,
	RTV_TAAU,
	RTV_TAAU1, /* one a frame slot: RTV_TAAU + a->frame */
	RTV_TAAU_D,
	RTV_TAAU_D1, /* the depth beside each: RTV_TAAU_D + a->frame */
	RTV_COUNT
};
enum { DSV_WINDOW = 0, DSV_SCENE, DSV_SCENE_MS, DSV_SS, DSV_COUNT };
/* TAAU's resolve reads four images in one draw, and a descriptor table reads
 * *consecutive* descriptors: so the runs it hands the table are reserved as
 * runs -- {scene, the slot's other image, the scene's depth, the other
 * image's depth} -- rather than copied
 * into place each frame, which would be work in the recording for a view
 * that never changes. The scene's views in those pairs are made again
 * wherever the scene's image is (d3d_scene_set_size()). */
enum {
	SRV_ATLAS = 0,
	SRV_SCENE,
	SRV_MLAA,
	SRV_COVER,
	SRV_SS,
	SRV_TAAU,
	SRV_TAAU1, /* one a frame slot: SRV_TAAU + a->frame */
	SRV_PAIR0,
	SRV_PAIR0_H,
	/* FNL_AA_TAAU's resolve reads four images in one draw -- the scene,
	 * the history, the scene's depth and the history's -- so the depths'
	 * views sit right after each pair, where a four-descriptor table
	 * starting at the pair reaches them. */
	SRV_PAIR0_D,
	SRV_PAIR0_DH,
	SRV_PAIR1,
	SRV_PAIR1_H,
	SRV_PAIR1_D,
	SRV_PAIR1_DH,
	SRV_COUNT
};
/* The resolve's four samplers are told apart by register, and all want the
 * scene's linear filter: the rest are identical samplers, not the
 * atlas's. */
enum {
	SMP_NEAREST = 0,
	SMP_LINEAR,
	SMP_LINEAR2,
	SMP_LINEAR3,
	SMP_LINEAR4,
	SMP_COUNT
};
/* The format of the depth TAAU's resolve writes beside its colour
 * (shaders/taau.frag says why it is half float). */
#define TAAU_DEPTH_FORMAT DXGI_FORMAT_R16_FLOAT

/* Caller images (fnl_image_create()) take a descriptor each from the srv
 * heap, after the fixed slots above, which name the library's resources and
 * are never handed on. RendererState::image_used is a bit a slot. As many
 * as Vulkan's descriptor pool holds, and the count fenestal.h names.
 *
 * Three past the last image slot: the one root signature declares a
 * four-descriptor srv range (the TAAU resolve reads four images in one
 * draw), and a descriptor table must lie inside its heap. An image in the
 * last slot starts a table whose other three descriptors are past its view
 * (d3d12/overlay.c, image_srv_gpu); only t0 is read by the image shader, so
 * the range is otherwise wasted, but it has to exist.
 *
 * One heap and not a second one: a list binds at most one heap of each type,
 * and two CBV_SRV_UAV heaps in one SetDescriptorHeaps() make every Close()
 * of the frame's list fail with E_INVALIDARG on a real driver. */
#define IMAGE_SETS_MAX 1024
_Static_assert(IMAGE_SETS_MAX % 64 == 0, "image_used is whole words");
#define SRV_HEAP_COUNT (SRV_COUNT + IMAGE_SETS_MAX + 3)

/* An image the GPU draws into, with its depth where it has one. Null
 * together when there is none. `state` is the colour image's resource state
 * as the last recording left it, which the next barrier starts from. */
typedef struct {
	ID3D12Resource *color;
	ID3D12Resource *depth;
	D3D12_RESOURCE_STATES state;
} D3dTarget;

struct RendererState {
	/* ---- the factory, and the adapter the device is on ----------------- */
	IDXGIFactory4 *factory;
	IDXGIAdapter1 *adapter;
	/* DXGI_FEATURE_PRESENT_ALLOW_TEARING: an uncapped present that tears,
	 * where vsync is off. Asked of the factory once. */
	bool tearing;
	/* WARP or another software adapter: its present waits for the frame. */
	bool software;

	/* ---- the output's colour --------------------------------------------
	 * The formats every image is made in: the swapchain's buffers, and the
	 * colour views and targets over them. SDR is R8G8B8A8_UNORM drawn
	 * through _SRGB views; HDR is R16G16B16A16_FLOAT, which holds linear
	 * light as it is written, presented as scRGB. Chosen once per device
	 * (d3d_bridge_swapchain()), before any target or pipeline exists. */
	DXGI_FORMAT back_format, color_format;
	/* The output presents linear light above SDR white: the space was asked
	 * for, the display is in an advanced colour mode, and the swapchain
	 * takes scRGB. */
	bool hdr;
	/* The value that is SDR white in the scRGB target's unit (sdr white
	 * nits / 80), and the output's peak as a multiple of SDR white -- what
	 * FnlOutputColor::peak takes, not nits (a caller scaling it by 80
	 * alone is right only where sdr_scale is 1). */
	float sdr_scale, peak;
	/* The monitor the three above were read from. */
	HMONITOR colour_of;

	/* ---- the device ---------------------------------------------------- */
	ID3D12Device *device;
	ID3D12CommandQueue *queue;
	/* A Debug tree's: what the debug layer said, drained into the log once
	 * a frame. NULL where the layer is not installed. */
	ID3D12InfoQueue *info;

	/* One fence for the queue. `fenced` is the last value signalled, and
	 * slot_value[] what each frame slot's last submission signalled, which
	 * the slot waits for before its allocator and arenas are reused. */
	ID3D12Fence *fence;
	HANDLE fence_event;
	uint64_t fenced;
	uint64_t slot_value[MAX_FRAMES_IN_FLIGHT];
	/* The frame lists reset, all time: which list a recording is in, for a
	 * buffer's state, which a list's end decays to COMMON. FnlFrame::index
	 * is not one -- it stands still across a present that failed. */
	uint64_t lists;

	ID3D12CommandAllocator *alloc[MAX_FRAMES_IN_FLIGHT];
	/* Two timestamps per slot, at the first and the last command of its
	 * list, resolved into ts_read at the list's end, for
	 * fnl_frame_gpu_ms(); ts_freq the queue's ticks a second, ts_unread
	 * whether a slot's pair has been written since it was read, and
	 * ts_index the frame that wrote it (app_gpu_timed()). NULL where the
	 * heap would not be made. */
	ID3D12QueryHeap *ts_heap;
	ID3D12Resource *ts_read;
	UINT64 ts_freq;
	bool ts_unread[MAX_FRAMES_IN_FLIGHT];
	uint64_t ts_index[MAX_FRAMES_IN_FLIGHT];
	ID3D12GraphicsCommandList *list;
	/* Whether `list` is open for recording. */
	bool recording;
	/* Whether this recording of `list` has the library's descriptor heaps
	 * bound: set by d3d_own_state(), cleared at the list's reset and after
	 * on_record, which may bind its own. A change of heaps can flush the
	 * GPU's descriptor state, and the overlay's passes set them again two
	 * to five times a frame with nothing between. */
	bool heaps_bound;

	/* ---- the swapchain -------------------------------------------------- */
	IDXGISwapChain3 *swapchain;
	/* The frame-latency object: signalled when the swapchain will take
	 * another frame, which is what the frame waits on before it is drawn;
	 * and how many frames it lets be queued, 1 at rest and 2 while the
	 * window is being sized (frame.c). */
	HANDLE frame_wait;
	UINT latency;
	/* The frame-latency object was waited on and no present has released
	 * it since: a frame that bailed before its present. The next frame
	 * does not wait again, which would sit out the whole timeout. */
	bool frame_waited;
	/* Waits skipped -- every frame's under sync interval 0, and one that ran
	 * out its bound (frame.c) -- each a count the object may be ahead by;
	 * taken back by waiting for it, a moment each, at the next wait. */
	int frame_owed;
	/* Presents in a row that failed with the device alive; at
	 * D3D_PRESENT_FAILS the device is rebuilt (frame.c). */
	int present_failed;
	UINT sc_flags;
	ID3D12Resource *back[D3D_BUFFERS];
	/* The buffers' size: App::extent, or larger, the window showing their
	 * corner (d3d_window_images()). */
	int buf_w, buf_h;
	/* A swapchain made at the size d3d_window_images() would resize it to
	 * has its buffers already: sc_fresh until that call has seen it. */
	bool sc_fresh;
	int sc_w, sc_h;
	/* The window's depth, at the buffers' size, for a scene drawn straight
	 * in. */
	ID3D12Resource *window_depth;
	/* The present interval the swapchain presents with: 1 or 0, mirrored
	 * into App::present_mode. */
	int interval;
	/* The last present said the window is covered (DXGI_STATUS_OCCLUDED). */
	bool occluded;
	/* The frame that answers a size waits to be shown (frame.c,
	 * wait_shown()): set when the swapchain gives no frame statistics, or
	 * none in DISJOINT_GIVE_UP waits in a row, after which this swapchain
	 * is not asked again; cleared with a new one. */
	bool no_stats;
	int stats_unseen;
	/* The shown waiter, which makes that wait on a thread of its own and
	 * releases the ack (FnlBackendVtbl::ack_release), so the render thread
	 * goes on drawing. Started at the first frame that acks, its lock
	 * made then whether or not the thread could be (shown_ready);
	 * shown_lock guards the count, the output, the two flags after them,
	 * and no_stats and stats_unseen above. Two conditions, one a waiter
	 * (thread.h): shown_cond is the waiter's, woken for a frame or the
	 * quit, and shown_done the render thread's, woken when a wait is done
	 * (d3d_shown_idle()). */
	bool shown_ready, shown_started;
	FnlThread shown_thread;
	FnlMutex shown_lock;
	FnlCond shown_cond;
	FnlCond shown_done;
	UINT shown_want;
	IDXGIOutput *shown_out;
	bool shown_busy, shown_quit;

	/* ---- descriptors ---------------------------------------------------- */
	ID3D12DescriptorHeap *rtv_heap;
	ID3D12DescriptorHeap *dsv_heap;
	ID3D12DescriptorHeap *srv_heap;
	ID3D12DescriptorHeap *smp_heap;
	UINT rtv_inc, dsv_inc, srv_inc, smp_inc;

	/* ---- the scene's targets ----------------------------------------------
	 * As the other renderers': the scene at one resolution, sampled by the
	 * fetch; the multisampled pair FSAA draws into and resolves from; and
	 * MLAA's output. A refusal is remembered. */
	D3dTarget scene;
	D3dTarget scene_ms;
	/* Supersampling's render grid: the scene drawn larger than the scene
	 * image, with its own depth, and the SSAA pass filtering it down into
	 * `scene` (App::scene_extent is the grid, App::scene_base the image). */
	D3dTarget ss;
	bool scene_ms_refused;
	D3dTarget mlaa;
	bool mlaa_refused;
	/* TAAU's resolve: one image a frame slot, each with an RTV and an SRV. A
	 * frame's pass writes its slot's and mixes in the other's, the frame
	 * before's; the fetch reads the one written. No copy: `taau_hist_ok[s]`
	 * is whether slot s's image is the newest frame recorded: a pass clears
	 * the other slot's. */
	D3dTarget taau_hist[MAX_FRAMES_IN_FLIGHT];
	/* The depth each slot's resolve compared against, written beside its
	 * colour and read as the next slot's depth history. */
	D3dTarget taau_depth[MAX_FRAMES_IN_FLIGHT];
	bool taau_hist_ok[MAX_FRAMES_IN_FLIGHT];
	bool taau_refused;
	uint64_t taau_present;
	int samples; /* what FSAA multisamples at */

	/* What on_record draws into, while it runs; null otherwise.
	 * fnl_d3d12_scene() reads it back. */
	ID3D12GraphicsCommandList *scene_list_now;
	D3D12_CPU_DESCRIPTOR_HANDLE scene_rtv_now;
	D3D12_CPU_DESCRIPTOR_HANDLE scene_dsv_now;
	D3D12_RECT scene_rect_now;

	/* ---- the overlay ---------------------------------------------------- */
	ID3D12RootSignature *root;
	ID3D12PipelineState *pso_rect;
	ID3D12PipelineState *pso_shape;
	ID3D12PipelineState *pso_text;
	ID3D12PipelineState *pso_blit;
	ID3D12PipelineState *pso_mlaa;
	ID3D12PipelineState *pso_ssaa;
	/* The resolve: the fetch's vertex stage and a fragment stage reading four
	 * images, so a state of its own. */
	ID3D12PipelineState *pso_taau;
	/* The cover: a caller's picture's shaders blended by a constant, drawing
	 * App::snap -- the frame read back before a move -- as a texture of
	 * this device, the App::snap_gen it was uploaded from or last tried
	 * for (d3d_overlay_cover()), and whether that try gave the texture:
	 * one kept from an earlier snapshot, where a drain refused its
	 * release, is never drawn. And the readback buffer a frame
	 * copies its back buffer into for that snapshot (frame.c), sized for
	 * the largest extent yet, rows on the pitch alignment. */
	ID3D12PipelineState *pso_cover;
	ID3D12Resource *cover_tex;
	uint32_t cover_gen;
	bool cover_live;
	ID3D12Resource *snap_read;
	size_t snap_read_bytes;
	size_t snap_pitch;

	/* Per frame slot: the overlay's arenas, upload-heap buffers mapped for
	 * good (App::text_map and App::ovl_map point into them). */
	ID3D12Resource *text_buf[MAX_FRAMES_IN_FLIGHT];
	ID3D12Resource *ovl_buf[MAX_FRAMES_IN_FLIGHT];

	ID3D12Resource *font_tex;

	/* The caller's images (fnl_image_create()): one pipeline state, and the
	 * slots of the srv heap their views take (SRV_COUNT on), taken and given
	 * as the images are made and freed (d3d_overlay_image(),
	 * d3d_image_free()). `image_used` has a bit a slot. */
	ID3D12PipelineState *pso_image;
	uint64_t image_used[IMAGE_SETS_MAX / 64];
	/* Caller images destroyed while a list that names them may still run: a
	 * list through D3dImageObj::retire_next, each let go by
	 * d3d_images_retire() once the fence has passed its retire_at.
	 * overlay.c owns the objects; this is the head. */
	void *img_retire;
	/* The uploads submitted and not yet known done: D3dUpload, overlay.c's;
	 * let go by d3d_images_retire(). */
	void *upl_keep;

	/* Whether the overlay is being drawn: a flush outside it draws
	 * nothing, as one outside a Vulkan recording does. */
	bool overlay_on;
	/* The pixel scene's objects (pixels.c), between pixels_created and
	 * pixels_lost; NULL otherwise. */
	struct D3dPixels *pixels;
};

#endif /* FNL_D3D12_STATE_H */
