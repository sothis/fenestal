/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * What the files of the Vulkan renderer share with each other and with
 * nothing else. src/core/ and src/backend/ reach this directory through
 * FnlRendererVtbl (core/renderer.h) and through the few overlay entry points
 * core/app.h declares. The renderer's state is in vk_state.h, behind
 * App::renderer_state.
 *
 * Included after "core/app.h", which every .c names first.
 */

#ifndef FNL_VK_INTERNAL_H
#define FNL_VK_INTERNAL_H

#include "core/app.h"
#include "renderer/vulkan/vk_state.h"
#include "renderer/vulkan/vk_fns.h"

/* Classify a VkResult, recording the call that produced it. FNL_OK when it
 * succeeded, so this wraps a call rather than following one. */
FNL_MUST_USE FnlResult fnl_vk_result(const char *expr, const char *file,
									 int line, VkResult r);  /* device.c */

/* The queue is the host's, one for every window on it, and Vulkan wants a
 * queue's calls externally synchronised: these four hold VkHost::queue_lock
 * around the call, and nothing else is to name vkQueueSubmit(),
 * vkQueuePresentKHR(), vkQueueWaitIdle() or vkDeviceWaitIdle() on it -- the
 * last is every queue's, and the host has one. device.c. */
VkResult vk_queue_submit(App *a, uint32_t n, const VkSubmitInfo *s, VkFence f);
VkResult vk_queue_present(App *a, const VkPresentInfoKHR *p);
VkResult vk_queue_wait_idle(App *a);
VkResult vk_frames_idle(App *a);
VkResult vk_device_wait_idle(App *a);

/* Wrap a Vulkan call as an FnlResult.
 *
 * Each macro below stringifies its own argument rather than hand it to
 * VKR: an argument passed on is expanded first, and the message would name
 * vk_fns.h's redirect, (*fnl_vkFoo), where the source says vkFoo. */
#define VKR(expr) fnl_vk_result(#expr, __FILE__, __LINE__, (expr))

/* A Vulkan call that must succeed, checked and propagated. */
#define VK_TRY(expr) FNL_TRY(fnl_vk_result(#expr, __FILE__, __LINE__, (expr)))

/* The same, for the builders whose result *is* a Vulkan handle: they report
 * failure as VK_NULL_HANDLE, with the message still recorded. */
#define VK_TRY_NULL(expr)                                                     \
	do {                                                                      \
		if (fnl_vk_result(#expr, __FILE__, __LINE__, (expr)) < 0)             \
			return VK_NULL_HANDLE;                                            \
	} while (0)

/* And for the frame's entry points that answer `bool`.
 *
 * VK_TRY must never be used in a bool function: `return fnl_try_r_` there
 * converts a negative FnlResult to `true`, so every failure is reported as
 * success, and no warning says so. */
#define VK_TRY_FALSE(expr)                                                    \
	do {                                                                      \
		if (fnl_vk_result(#expr, __FILE__, __LINE__, (expr)) < 0)             \
			return false;                                                     \
	} while (0)

/* The bridge to one backend, from surface_<backend>.c: a table, because
 * a Linux build has one per backend and learns which at open (DESIGN *One
 * build per operating system*). make_instance() finds the one for
 * FnlBackendVtbl::id and keeps it in RendererState::bridge.
 *
 * instance_extensions is every instance extension the bridge wants beside
 * VK_KHR_surface, at most VK_BACKEND_EXTENSIONS_MAX of them, the first
 * `*required` of which the instance cannot do without. The rest are enabled
 * where the loader has them, and RendererState::backend_ext_on says which
 * were: one required for a window server; for a bare display, two ways to
 * reach it and none required, since either will do.
 *
 * create_surface makes RendererState::vk_surface, at startup and again after
 * the surface is lost.
 *
 * can_draw: whether a device can draw this window, whether or not the
 * surface made now is its -- on KMS by taking the output's display or by
 * the copy path, either of which a move to it takes (surface_kms.c) -- so
 * that pick_device() lists and numbers those, and chooses among the ones
 * the surface takes. NULL where the list is the devices that can present
 * to the surface. */
#define VK_BACKEND_EXTENSIONS_MAX 6
typedef struct VkBridge {
	BackendId backend;
	const char *const *(*instance_extensions)(uint32_t *count,
											  uint32_t *required);
	FNL_MUST_USE FnlResult (*create_surface)(App *a);
	bool (*can_draw)(App *a, VkPhysicalDevice dev);
	/* Whether `dev`'s frames reach this window's output without a copy:
	 * KMS's, where the device must take the output's display to do that and
	 * falls to the copy path when it cannot (surface_kms.c). NULL where
	 * every device presents directly, which is every window server. */
	bool (*direct)(App *a, VkPhysicalDevice dev);
	/* Whether a queue family of `dev` presents to this window server, asked
	 * with no surface (vkGetPhysicalDevice*PresentationSupportKHR): how the
	 * GPUs are listed while another renderer draws (vk_list_gpus()). NULL
	 * where the window server has no such question, and every device with
	 * a graphics queue is listed -- a Mac's, whose layer any device draws
	 * into. can_draw answers first where there is one. Both are asked off
	 * the render thread, of an instance that is not the renderer's, so
	 * neither reads VK(a). */
	bool (*presents)(App *a, VkInstance inst, VkPhysicalDevice dev,
					 uint32_t family);
	/* Before the live swapchain is destroyed, where the kernel scans its
	 * images out with no window server between: the backend puts a frame
	 * of its own on the output first, so the images are on no plane when
	 * the driver removes their framebuffers (kms_scanout_take()). NULL on
	 * a window server, whose compositor owns what is shown. */
	void (*scanout_take)(App *a);
	/* Where the driver makes the flips and nothing else says when a frame
	 * reached the screen -- Vulkan's own display path, MoltenVK -- whether the
	 * driver is to be asked, by VK_EXT_present_timing (frame.c,
	 * timing_take()): true once the instance has what the extension
	 * depends on, the bridge's to enable. NULL elsewhere. */
	bool (*driver_stamps)(App *a);
	/* Whether either of the surface's ways to the output could want
	 * driver_stamps, asked as the device is made: a move between them keeps
	 * the device (path_switch_keep()), whose extensions are fixed. NULL
	 * where driver_stamps alone answers. */
	bool (*driver_stamps_any)(App *a);
	/* A move from the display path to the copy path that leaves the
	 * driver's frame on the output until the copy path's first takes its
	 * place (vk_handover_begin()), where a frame of the backend's own would
	 * be one refresh of black between them. display_keep sets the display
	 * aside, unreleased, and has the backend's next set made quietly --
	 * false where there is none to keep; display_kept is whether that set
	 * is still owed; display_take puts the backend's own frame on the
	 * output, the fallback where it never came; display_let_go, once the
	 * swapchain and the surface made on it are gone, releases the display
	 * or keeps it acquired where vsync on would take it back; display_end
	 * releases one kept so, at the instance's end. NULL where the bridge
	 * has no display path. */
	bool (*display_keep)(App *a);
	bool (*display_kept)(App *a);
	void (*display_take)(App *a);
	void (*display_let_go)(App *a);
	void (*display_end)(App *a);
	/* A present time the driver gives by VK_GOOGLE_display_timing, in its
	 * nanoseconds, on now_seconds()'s clock: that extension names no
	 * clock, so the bridge, which knows whose driver it is, says. Asked
	 * for only where VK_EXT_present_timing, which names its clock, is not
	 * to be had. NULL where the bridge does not know the driver's clock,
	 * and the extension is then not used. */
	double (*driver_clock)(App *a, uint64_t ns);
	/* Whether the output the frames will be scanned onto can take HDR, and
	 * its own peak in cd/m²: the backend's own scanout, where the frames are
	 * read back and handed to it -- KMS, whose connector properties carry the
	 * colour statement a Vulkan surface has no way to make. `max_lum` is 0
	 * where the display names none. NULL where the frames reach the output
	 * some other way, and NULL means no HDR. */
	bool (*display_hdr)(const App *a, unsigned *max_lum);
	/* Whether the way the frames reach the output is no longer the one
	 * `vsync` asks for: KMS's, where vsync off is the copy path -- the
	 * backend's flips, which do not wait for the refresh -- and vsync on the
	 * display path, whose driver offers FIFO alone. True has the surface
	 * made again (recreate_swapchain()), and create_surface() then takes
	 * the other. NULL where vsync is the present mode's alone. */
	bool (*path_stale)(const App *a, bool vsync);
	/* The copy path's frame written by the device straight into the buffer
	 * the backend scans it out from (RendererState::scan_direct), where the
	 * device imports it and the frame's bytes are the scanout's: the buffer
	 * the next frame goes into, imported -- as an image where the device
	 * could (`image`, and `buf` VK_NULL_HANDLE), else as a buffer -- with
	 * the copy's row length in texels and its extent, and its slot -- 1, the
	 * frame copied there; 0, the frame dropped, as present_pixels() drops
	 * one; -1, the import refused, and the frames are read back again for
	 * the device's life; -2, not this pair (not XRGB8888, as for a moment
	 * while HDR comes or goes), read back until the next swapchain decides
	 * again. scan_show() flips the slot once the device has finished. NULL
	 * where the frames are not the backend's to scan out, which is every
	 * window server. */
	int (*scan_target)(App *a, VkBuffer *buf, VkImage *image, uint32_t *row,
					   VkExtent2D *extent, int *slot);
	void (*scan_show)(App *a, int slot);
	/* One imported scanout buffer let go (RendererState::scan_buf and
	 * scan_img), with what it was imported from: only once no frame in
	 * flight copies into it, which the copy path's wait for each frame's
	 * fence makes every time but within a frame's recording. NULL where
	 * scan_target is. */
	void (*scan_free)(App *a, int slot);
	/* Whether the window server has said the window is covered, where it
	 * says so and a present there is one to skip
	 * (FnlRendererVtbl::occluded): AppKit's occlusion state on a Mac, read
	 * as Metal's bridge reads it. NULL elsewhere, where the
	 * answer is no. */
	bool (*occluded)(const App *a);
} VkBridge;

/* How many presents the driver keeps the times of until they are read
 * (VK_EXT_present_timing): read each frame, a queue of a few frames is
 * room enough, and a present that would fill it goes unasked rather than
 * failing (frame.c, timing_take()). */
#define TIMING_QUEUE 16
/* How often a present stage's own clock is calibrated against
 * CLOCK_MONOTONIC again (vk_timing_calibrate()): a second, so a drift of
 * even a hundred parts per million stays a tenth of a microsecond. */
#define TIMING_CALIBRATE_S 1.0
/* The present stage's clock against CLOCK_MONOTONIC, by one calibrated
 * pair of readings (RendererState::timing_offset_ns). False where the
 * device would not read both. swapchain.c. */
bool vk_timing_calibrate(App *a);

/* A graphics queue family of `dev` that presents to `surface`, or -1; with
 * no surface (RendererState::surfaceless), any graphics queue family. */
int vk_find_present_queue(VkPhysicalDevice dev, VkSurfaceKHR surface);

/* `r` into a list of `*n` rectangles that holds at most `max`: nothing
 * where one of them holds it, a new one where there is room, and
 * otherwise the one it grows least grown to take it in. Empty ones are
 * left out. */
void vk_rect_add(VkRect2D *list, uint32_t *n, uint32_t max, VkRect2D r);

/* The layout the window's pass leaves its image in: the swapchain's present
 * layout, or where the window is images of the renderer's own
 * (RendererState::surfaceless), the readback's -- the present layout is a
 * swapchain image's alone. */
static inline VkImageLayout vk_window_layout(const App *a)
{
	return a->renderer_state->surfaceless ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
			   : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
}

extern const VkBridge vk_bridge_wayland;
extern const VkBridge vk_bridge_x11;
extern const VkBridge vk_bridge_kms;
extern const VkBridge vk_bridge_win32;
extern const VkBridge vk_bridge_cocoa;

/* How the pipelines make_overlay_pipeline() builds differ from one another;
 * everything else about them is identical. */
typedef enum {
	OVERLAY_BLEND_NONE,      /* rectangles: they replace a clear, so write */
	OVERLAY_BLEND_ALPHA,     /* strokes, and text without dual-source      */
	OVERLAY_BLEND_DUAL_SRC,  /* subpixel text: a weight per channel        */
	OVERLAY_BLEND_CONSTANT,  /* the cover: one weight a draw, set dynamic  */
} OverlayBlend;

/* The most of each a device's pipelines are made of: text's one, the
 * overlay's three and the scene's eight, with the shader modules they read,
 * and a pipeline's attributes. */
#define PIPELINE_JOBS_MAX    12
#define PIPELINE_MODULES_MAX 16
#define PIPELINE_VA_MAX      5

/* One pipeline asked for (make_overlay_pipeline()), kept until
 * build_pipelines() builds it into `out`. */
typedef struct {
	App                              *a;
	const char                       *name;
	VkPipeline                       *out;
	VkRenderPass                      pass;
	VkShaderModule                    vert, frag;
	VkPipelineLayout                  layout;
	uint32_t                          stride, n_va, n_color;
	VkVertexInputAttributeDescription va[PIPELINE_VA_MAX];
	OverlayBlend                      blend;
	VkPipeline                        built;
} PipelineJob;

/* The pipelines and modules of one create_device_objects(), whose builders
 * ask for them and whose end builds them side by side. `full` is a builder
 * that asked for more than the batch holds. */
typedef struct PipelineBatch {
	PipelineJob    jobs[PIPELINE_JOBS_MAX];
	int            n_jobs;
	VkShaderModule modules[PIPELINE_MODULES_MAX];
	int            n_modules;
	bool           full;
} PipelineBatch;

/* What tells the renderer's render passes apart; make_render_pass() holds
 * everything they share. */
typedef struct {
	VkSampleCountFlagBits samples;  /* above one adds a resolve attachment   */
	/* The colour attachment's format, VK_FORMAT_UNDEFINED for the
	 * swapchain's own: HDR's window pass and every scene pass are
	 * RendererState::color_format, and the encode pass is the swapchain's. */
	VkFormat format;
	bool depth;                     /* a depth attachment, never stored      */
	bool clear;                     /* clear the colour, or leave it to be
									 * overwritten in full                   */
	/* With `clear`: the clearing pass's compatible twin, which loads the
	 * colour from COLOR_ATTACHMENT_OPTIMAL and does not clear the depth.
	 * Everything else -- the dependencies above all, which compatibility
	 * counts -- is the clearing pass's. */
	bool load;
	bool sampled;                   /* the result is fetched by a later pass
									 * rather than presented                 */
	bool depth_sampled;             /* the depth is kept and read by a later
							 * pass (FNL_AA_TAAU)                    */
	/* A second colour attachment's format, after the first and on its
	 * terms, or VK_FORMAT_UNDEFINED (zero) for none: TAAU's resolve writes
	 * its depth beside its colour. Single-sampled passes only. */
	VkFormat second;
} PassDesc;

/* How much of the frame before a TAAU resolve keeps -- and its `Push` block,
 * which every renderer that draws the mode binds: both are in app.h, with the
 * draw state the offset comes from. */

/* The format of the depth TAAU's resolve writes beside its colour: half
 * float, which every device renders to and filters (shaders/taau.frag says
 * why it is enough). */
#define TAAU_DEPTH_FORMAT VK_FORMAT_R16_SFLOAT

/* Push constants for the overlay pipelines: what a frame's primitives share,
 * everything per primitive being an instance attribute. Each must match its
 * GLSL block byte for byte (std430); a mismatch is garbled geometry at run
 * time, not a compile error, and the asserts pin every offset padding could
 * move. */
typedef struct {
	float screen[2];
} OverlayPush;

_Static_assert(sizeof(OverlayPush) == 8,
			   "OverlayPush must match shaders/*.vert");

/* The text pipeline also tells the fragment stage which space this surface's
 * blend works in (see shaders/text.frag) and how wide a texel is, which the
 * subpixel path steps by. */
typedef struct {
	float    screen[2];
	uint32_t srgb;
	float    texel_u;      /* 1 / atlas width, in normalised units */
} TextPush;

_Static_assert(sizeof(TextPush) == 16, "TextPush must match shaders/text.*");
_Static_assert(offsetof(TextPush, srgb) == 8, "TextPush layout drifted");
_Static_assert(offsetof(TextPush, texel_u) == 12, "TextPush layout drifted");

/* The image pipeline's push constants: the destination rectangle in pixels
 * and the extent its shader divides by. Not OverlayPush's: an image is placed
 * rather than instanced, so the rectangle travels with the draw. std430 puts
 * the vec4 first at 0 and the vec2 at 16, and rounds the block to 16, which
 * is what the trailing pad holds -- the same offsets Direct3D 12's cbuffer
 * and Metal's constant block get, which is what lets one shader serve all. */
typedef struct {
	float rect[4];      /* x, y, w, h -- pixels */
	float screen[2];    /* framebuffer size, pixels */
	float scale;        /* SDR white in the target's units */
	float pad;          /* the block's size rounds to the vec4's alignment */
} ImagePush;

_Static_assert(sizeof(ImagePush) == 32, "ImagePush must match shaders/image.*");
_Static_assert(offsetof(ImagePush, screen) == 16, "ImagePush layout drifted");
_Static_assert(offsetof(ImagePush, scale) == 24, "ImagePush layout drifted");

/* App::msaa_samples, typed. */
static inline VkSampleCountFlagBits scene_samples(const App *a)
{
	return (VkSampleCountFlagBits)fnl_atomic_load_u32(&a->msaa_samples);
}

/* The present mode the swapchain that exists was built with. Every value ever
 * stored here is one of the three the spec numbers 0 to 2, so the round trip
 * through uint32_t is exact. */
static inline VkPresentModeKHR vk_present_mode(const App *a)
{
	return (VkPresentModeKHR)fnl_atomic_load_u32(&a->present_mode);
}

static inline void vk_set_present_mode(App *a, VkPresentModeKHR m)
{
	fnl_atomic_store_u32(&a->present_mode, (uint32_t)m);
}

/* The mode a swapchain should be built with. Vsync is FIFO, the one mode the
 * spec guarantees every surface -- but where the window server invites each
 * frame, MAILBOX when the surface offers it. There the invitation already
 * holds the loop to the display and MAILBOX does not tear, so FIFO is only
 * a second throttle: the compositor's barrier (wp_fifo_v1), which KWin
 * 6.8 released at 20 Hz on one 75 Hz output of three, 19 fps, where
 * MAILBOX drew 75. DESIGN *Vsync and present modes*. */
static inline VkPresentModeKHR vk_wanted_present_mode(const App *a, bool vsync)
{
	if (!vsync)
		return VK(a)->mode_tearing;
	return BACKEND(a)->invites &&
				   VK(a)->mode_tearing == VK_PRESENT_MODE_MAILBOX_KHR
			   ? VK_PRESENT_MODE_MAILBOX_KHR
			   : VK_PRESENT_MODE_FIFO_KHR;
}

/* ---- vk_load.c ----------------------------------------------------------- */

/* The loader opened, once per process, and vk_fns.h's global entries taken
 * from it: before anything else of Vulkan's is called. FNL_ERR_NO_DEVICE
 * where there is none, which fnl_init() steps past. */
FNL_MUST_USE FnlResult vk_load_global(void);
/* Every other entry of vk_fns.h, from the instance just made. A core entry
 * missing is FNL_ERR_NO_DEVICE, and vkDestroyInstance, the first asked, is
 * then this instance's or NULL. */
FNL_MUST_USE FnlResult vk_load_instance(VkInstance instance);

/* ---- device.c ------------------------------------------------------------ */

/* Classify a result that says the objects underneath us are gone, recording
 * which. True means the caller should unwind rather than treat it as fatal. */
bool vk_lost(App *a, VkResult r);
/* The constant's own name, for a message; device.c. */
const char *vk_result_str(VkResult r);

/* ---- pipeline.c ---------------------------------------------------------- */

FNL_MUST_USE FnlResult create_pipeline_cache(App *a);
void save_pipeline_cache(App *a);

/* A module for the batch's pipelines (RendererState::pipes), destroyed by
 * build_pipelines() once they are built; VK_NULL_HANDLE with the failure
 * recorded, which fails the pipelines made of it. */
VkShaderModule make_shader(App *a, const uint32_t *code, size_t bytes);
/* One of the three passes, or VK_NULL_HANDLE with the failure recorded. */
VkRenderPass make_render_pass(App *a, const PassDesc *d);

/* A quad or a covering triangle built from gl_VertexIndex, single-sampled,
 * dynamic viewport and scissor, no depth. With `n_va` attributes it is a
 * four-vertex strip taking one instance per primitive from a binding of
 * `stride` bytes; with none it is a three-vertex list and nothing is bound.
 * Asked of the batch: `*out` is null until build_pipelines() builds it,
 * and `name` is what a pipeline that did not build is reported as.
 *
 * A pipeline may only be bound inside a pass compatible with `pass`, which
 * includes the subpass dependencies, so the same shaders are built once per
 * pass they run in. */
void make_overlay_pipeline(App *a, VkPipeline *out, const char *name,
						   VkRenderPass pass, VkShaderModule vert,
						   VkShaderModule frag, VkPipelineLayout layout,
						   uint32_t stride,
						   const VkVertexInputAttributeDescription *va,
						   uint32_t n_va, OverlayBlend blend);
/* The covering triangle into a pass of `n_color` colour attachments (one
 * or two), writing each and blending none: TAAU's resolve, whose pass is
 * PassDesc::second's. */
void make_post_pipeline(App *a, VkPipeline *out, const char *name,
						VkRenderPass pass, VkShaderModule vert,
						VkShaderModule frag, VkPipelineLayout layout,
						uint32_t n_color);
/* The batch's pipelines built side by side, each into its `out`, where
 * `build`; and its modules destroyed either way. Fails naming the first
 * pipeline that did not build. */
FNL_MUST_USE FnlResult build_pipelines(App *a, PipelineBatch *b, bool build);

FNL_MUST_USE FnlResult find_memory_type(App *a, uint32_t bits,
										VkMemoryPropertyFlags props,
										uint32_t *out);

/* A 2D view of the whole of `image`, and a one-layer framebuffer. Both hand
 * back the VkResult and leave *out null on failure, so a caller for whom the
 * failure is fatal wraps the call in VK_TRY and one that degrades compares. */
VkResult make_image_view(App *a, VkImage image, VkFormat fmt,
						 VkImageAspectFlags aspect, VkImageView *out);
VkResult make_framebuffer(App *a, VkRenderPass pass, uint32_t n_views,
						  const VkImageView *views, uint32_t w, uint32_t h,
						  VkFramebuffer *out);

/* An attachment the renderer owns: image, memory and view, or nothing at all
 * and false. `lazy` asks for transient, lazily allocated storage where the
 * device has it, for an attachment that is never stored. Nothing is logged:
 * every caller but one answers a refusal by drawing without the target. */
bool create_target_image(App *a, uint32_t w, uint32_t h, VkFormat fmt,
						 VkSampleCountFlagBits samples, VkImageUsageFlags usage,
						 bool lazy, TargetImage *t);
/* Destroys and nulls; safe on one that was never built. */
void destroy_target_image(App *a, TargetImage *t);

/* `count` buffers behind one VkDeviceMemory and one mapping, which is why the
 * memory handle is singular while the other two are arrays. Host-visible and
 * coherent always; `prefer` is a property more asked for where the device has
 * it beside those two, VK_MEMORY_PROPERTY_HOST_CACHED_BIT for memory the CPU
 * reads, 0 for memory it only writes. */
FNL_MUST_USE FnlResult create_instance_buffers(App *a, VkDeviceSize bytes,
								  VkBufferUsageFlags usage,
											   VkMemoryPropertyFlags prefer,
											   uint32_t count, VkBuffer *buf,
											   VkDeviceMemory *mem, void **map);
void destroy_instance_buffers(App *a, uint32_t count, VkBuffer *buf,
							  VkDeviceMemory *mem, void **map);

/* Synchronous one-shot submit, for setup transfers. */
VkCommandBuffer begin_oneshot(App *a);
FNL_MUST_USE FnlResult end_oneshot(App *a, VkCommandBuffer cb);
/* The same buffer ended and submitted, and not waited on: the caller owns
 * `cb` and frees it once the queue is past it (overlay.c's image uploads). */
FNL_MUST_USE FnlResult end_oneshot_nowait(App *a, VkCommandBuffer cb);
void vk_oneshot_keep(App *a, VkCommandBuffer cb);

/* ---- swapchain.c --------------------------------------------------------- */

/* The window's pass, built once with the device. */
FNL_MUST_USE FnlResult create_render_pass(App *a);
/* The swapchain and everything per image of it, framebuffers included. A
 * failure leaves whatever was built for destroy_swapchain(). */
FNL_MUST_USE FnlResult create_swapchain(App *a, VkSwapchainKHR old_swapchain);
/* The copy path's readback, one buffer an image at the extent, made where
 * it is not: by a frame before it resets its fence, or by the swapchain's
 * build. */
FNL_MUST_USE FnlResult ensure_readback(App *a);
void destroy_swapchain(App *a);
bool recreate_swapchain(App *a);
/* The display path's swapchain left on the output across a move to the
 * copy path, until the copy path's first frame replaces it (swapchain.c,
 * VkBridge::display_keep). */
void vk_handover_begin(App *a);
void vk_handover_end(App *a, bool take);
void vk_handover_tick(App *a);
void vk_handover_stamps(App *a); /* frame.c */
bool vk_present_mode_matches(const App *a, bool vsync);
/* FnlRendererVtbl::present_waits and ::shown_wait. */
bool vk_present_waits(const App *a);
int vk_shown_wait(App *a, int ahead, double timeout_s);
void vk_retire_tick(App *a);
bool vk_retiring(const App *a);
void free_all_retired(App *a);
void reap_stop(App *a);

/* ---- frame.c: the frame that acks, waited for until shown ---------------- */

/* Until the waiter is done with the frame handed to it. */
void shown_idle(App *a);
/* Ahead of anything that ends the device: an ack still held is released
 * and the thread is gone when this returns. */
void shown_stop(App *a);

/* ---- scene_target.c ------------------------------------------------------ */

/* The scene's passes, the fetch and filter pipelines and the sampler they
 * share. Built once with the device; the images come and go below. */
FNL_MUST_USE FnlResult create_scene_objects(App *a);
/* shaders/fullscreen.vert's SPIR-V, defined here alone. */
void vk_fullscreen_code(const uint32_t **code, size_t *bytes);
void destroy_scene_objects(App *a);
/* Resize the offscreen scene image, or drop it for SCENE_NATIVE. A no-op when
 * the size already matches. Drains the queue first when there is something to
 * replace: command buffers that may still be executing name the image and its
 * descriptor. Returns nothing: a lost device and a refused target both leave
 * scene_extent at whatever exists, which is what every reader uses. */
void scene_set_size(App *a, int base_w, int base_h, int render_w,
					int render_h);
/* Build the half of the target a frame's antialiasing needs and does not have
 * yet: the multisampled pair, the filter's output image, or TAAU's resolve and
 * its history. True when something was built, which the caller answers by
 * re-recording. */
bool scene_ensure_aa(App *a, bool want_ms, bool want_mlaa, bool want_taau);
/* The seam's overlay_cover: App::snap over the window at `alpha`. */
bool vk_overlay_cover(App *a, float alpha);
/* The seam's cover_release: the cover and the snapshot's buffer let go. */
void vk_cover_release(App *a);

/* ---- text.c, overlay.c --------------------------------------------------- */

FNL_MUST_USE FnlResult create_text_pipeline(App *a);
void destroy_text_pipeline(App *a);
/* Swap in the atlas baked for the nearest scale to `s120`, if that is not the
 * one already up. */
FNL_MUST_USE FnlResult text_set_scale(App *a, int s120);
FNL_MUST_USE FnlResult create_overlay_pipelines(App *a);
void destroy_overlay_pipelines(App *a);
/* The seam's image calls (overlay.c), and the device-gone hook device.c runs
 * before the device it names is destroyed. */
bool vk_image_supported(const App *a);
void vk_overlay_image(App *a, FnlImage *img, int x, int y, int w, int h);
void vk_image_free(App *a, FnlImage *img);
/* The images vk_image_free() deferred, and the uploads that are still
 * in flight, are let go as the swapchains are: once MAX_FRAMES_IN_FLIGHT
 * further frames have been submitted (vk_images_tick(), from
 * vk_retire_tick()). vk_images_retire() is the same with a drain, for a
 * device about to be destroyed; vk_uploads_drain() frees the uploads' command
 * buffers ahead of the pool they came from. overlay.c. */
void vk_images_tick(App *a);
void vk_images_retire(App *a);
void vk_uploads_drain(App *a);
void vk_images_device_gone(App *a);

/* ---- frame.c ------------------------------------------------------------- */

bool draw_frame(App *a, uint32_t frame, const FnlDrawState *ds,
				uint32_t cfg_serial, bool cfg_pending);
int  vk_max_samples(const App *a);
int  vk_active_samples(const App *a, const FnlDrawState *ds);
void vk_gpu_time_poll(App *a);

/* The overlay's draws, the seam's last four entries. */
void vk_overlay_flush_rects(App *a);
void vk_overlay_flush_shapes(App *a);
void vk_overlay_scissor(App *a, const FnlRect *r);
FNL_MUST_USE FnlResult vk_text_end(App *a);
void vk_text_record(App *a, const TextPush *push, uint32_t first,
					uint32_t count);
void vk_cover_record(App *a, float alpha);
/* The overlay's log under FNL_TARGET_TRANSFER (RendererState::ovl_ops):
 * the next command, its hash once whole, and its recording -- `retain`
 * drawing only what reaches into ovl_clip, the rest being kept. */
OvlOp *vk_overlay_log(App *a, uint32_t kind);
OvlOp *vk_overlay_note(App *a, uint32_t kind);
uint64_t vk_overlay_hash(const App *a);
void vk_overlay_replay(App *a, bool retain);

/* ---- pixels.c: the pixel scene's three entries ------------------------- */

void vk_pixels_created(App *a);
void vk_pixels_lost(App *a);
void vk_pixels_record(App *a, const FnlFrame *f);
/* Whether a scene's pixels can be copied into an image of format `f`, and
 * then whether blue comes first. */
bool vk_copy_order(VkFormat f, bool *bgra);

#endif  /* FNL_VK_INTERNAL_H */
