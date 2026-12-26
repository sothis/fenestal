/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Everything about the Vulkan renderer that no file outside
 * src/renderer/vulkan/ may see: its state, behind App::renderer_state, and
 * the types and limits that size it. vk_internal.h includes it; nothing else
 * does.
 *
 * App::renderer_state is allocated by create_instance() and freed by
 * destroy_instance(), so it exists from the first entry of the seam to the
 * last: every other FnlRendererVtbl entry may read it without a test. The few
 * entries callable from [any] thread -- device_name, present_mode_name,
 * max_samples -- read only App's own fields, atomics or under App::lock,
 * and never it. The public interop (fnl_vulkan.h) reads it, so its entries
 * are the render thread's, from the callbacks, and each tests
 * renderer_state first.
 */

#ifndef FNL_VK_STATE_H
#define FNL_VK_STATE_H

#include <vulkan/vulkan.h>

/* The renderer's state, from an App. */
#define VK(a) ((a)->renderer_state)

/* The renderer's state for the host, from an App
 * (App::host->renderer_host): one VkInstance and one VkDevice for every
 * window on it. A second window is a second surface and swapchain on that
 * device, never a device of its own -- Intel's driver loses its device again
 * and again with two of them open on one GPU, and its fifth creation after
 * the losses faults. The first window to arrive makes them, the last to leave
 * gives them up, and every window between borrows them. */
struct VkHost {
	/* The host's lock, and under it: the windows attached (create_instance()
	 * to destroy_instance()) and the windows with objects live on the
	 * device. The last of the second kind out destroys the device, and no
	 * device is made while one of them is still on a dead one
	 * (create_device_objects()). */
	FnlMutex lock;
	int      users;
	int      live;
	/* Bumped by each device made. RendererState::generation is the one a
	 * window's objects were built on: a window still on `lost_gen` is on a
	 * device that went, and rebuilds -- the loss is every window's, since
	 * the device is. Not cleared by the rebuild: the new device's generation
	 * is a different number, which is what ends the loss. */
	uint32_t     generation;
	FnlAtomicU32 lost_gen;

	/* The instance, and what make_instance() settled about it. `layer` is
	 * Khronos' validation layer in it, each window's App::vk_layer. */
	VkInstance  instance;
	bool        layer;
	const struct VkBridge *bridge;
	uint32_t    backend_ext_on;
	bool        surface_maint;
	/* Which of the surface maintenance names is on, KHR and EXT: the
	 * device's half is enabled only beside the one it is named for. */
	bool        surface_maint_khr, surface_maint_ext;
	/* VK_EXT_swapchain_colorspace, an instance extension: the colour
	 * spaces beyond sRGB's, which a surface lists only where it is on. */
	bool        colorspace;
	/* The version the instance was made at (make_instance()). */
	uint32_t    api_version;
	PFN_vkGetPhysicalDeviceFeatures2KHR get_features2;
	PFN_vkGetPhysicalDeviceMemoryProperties2KHR get_memory2;
	PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR surface_caps2;

	/* The device, what pick_device() chose and create_device() made. */
	VkPhysicalDevice phys;
	uint32_t         queue_family;
	bool             phys_software;
	bool             phys_vram_unkept;
	VkDevice         device;
	VkQueue          queue;
	char             gpu_name[GPU_NAME_MAX];
	/* The wish it was picked by, App::gpu_want and App::gpu_index of the
	 * window that made it, given to each that attaches: after a loss the
	 * first window there makes the next one, whichever it is. */
	char             gpu_want[GPU_WANT_MAX];
	int              gpu_index;
	/* The list the pick drew up (RendererState::pick_list), kept for the
	 * windows that attach: each lists the same GPUs, so the one left after
	 * the window that chose closes can move to another of them. */
	GpuEntry         pick_list[GPU_LIST_MAX];
	int              pick_n, pick_cur;
	bool             pick_publish;
	uint32_t         msaa_samples;
	/* Whether the device was made with VK_KHR/EXT_swapchain_maintenance1 and
	 * its feature. The device's, not a window's: one window's refused scale
	 * makes the device without it, and a window that borrows that device
	 * must not chain a scaled swapchain on it (create_device()). */
	bool             present_scale;
	/* Whether it was made with VK_EXT_memory_budget enabled: the device's,
	 * as present_scale is, for a window that borrows it. */
	bool             memory_budget;
	/* What else the device was made with, for a window that borrows it: a
	 * window derives these again from the physical device, and a counted
	 * fault site in the derivation fires for the first window alone, so the
	 * second takes the lesser of the two (create_device()). */
	bool             dual_src_blend, present_fence, present_wait;
	bool             present_timing, google_timing, dmabuf, host_scan;
	bool             scan_mod;
	bool             incremental;
	/* The physical device's extension names, asked once for every window
	 * (device_has_extension()). */
	VkExtensionProperties *dev_exts;
	uint32_t               dev_ext_n;
	VkPhysicalDevice       dev_ext_phys;

	/* One queue, so its calls are serialised across the render threads:
	 * vkQueueSubmit() and vkQueuePresentKHR() are externally synchronised
	 * per queue, and vkDeviceWaitIdle() is every queue's. Taken by
	 * vk_queue_submit(), vk_queue_present(), vk_queue_wait_idle() and
	 * vk_device_wait_idle() alone. */
	FnlMutex queue_lock;
};

/* The host's Vulkan state, from an App: non-NULL from create_instance() to
 * destroy_instance(), which is the window's whole life on the renderer. */
#define VKH(a) ((struct VkHost *)(a)->host->renderer_host)

_Static_assert(GPU_NAME_MAX >= VK_MAX_PHYSICAL_DEVICE_NAME_SIZE,
			   "GPU_NAME_MAX must hold a VkPhysicalDeviceProperties name");

/* How many swapchains retired by a rebuild may be pending destruction at
 * once. Each is freed once MAX_FRAMES_IN_FLIGHT further frames have been
 * submitted (FnlRendererVtbl::retire_tick); a burst deeper than this forces an
 * early flush. */
#define MAX_RETIRED 4
/* Caller images' uploads in flight at once; a burst past it waits the queue
 * out and goes on. */
#define IMAGE_UPLOADS_MAX 32
/* RendererState::scan_slot of a frame that went by the readback: not one
 * of the backend's slots, nor -1, a frame the direct copy dropped. */
#define SCAN_READ_BACK (-2)

/* The backend's scanout buffers a device may import, at most: KMS's pair
 * and its third (KMS_SCAN_BUFS, which surface_kms.c holds this to). */
#define SCAN_SLOTS 3
/* The rectangles of change a scanout buffer keeps before they merge. */
#define SCAN_DMG_MAX 32
/* Swapchains waiting for the reaper. A new one is retired every few frames
 * at most and destroyed in a third of that, so more than two waiting is a
 * reaper that has stopped; past this many they are destroyed in line. */
#define REAP_MAX 8

/* The most overlay commands a recording logs under FNL_TARGET_TRANSFER
 * (RendererState::ovl_ops); a recording with more records the rest as they
 * come, and keeps none of its overlay. */
#define OVL_OPS_MAX 256

/* One command of the overlay's, logged (overlay.c's ovl_*), so that the
 * recording knows the whole overlay before it records any of it. */
typedef enum {
	OVL_OP_SCISSOR, /* `rect`, the whole framebuffer where none was named */
	OVL_OP_RECTS,   /* instances first .. first + count of the rectangles */
	OVL_OP_SHAPES,  /* of the strokes                                     */
	OVL_OP_TEXT,    /* of the glyphs, with `push` as TextPush             */
	OVL_OP_IMAGE,   /* `set`, with `push` as ImagePush                    */
	OVL_OP_COVER    /* the veil's snapshot at weight push[0]              */
} OvlOpKind;

typedef struct {
	uint32_t        kind;
	uint32_t        first, count;
	VkRect2D        rect;
	VkDescriptorSet set;
	float           push[8];
} OvlOp;

/* An image the renderer allocates for itself. All three are null together
 * when there is none. */
typedef struct {
	VkImage        image;
	VkDeviceMemory mem;
	VkImageView    view;
} TargetImage;

/* What a rebuild takes off the live swapchain and keeps until it is provably
 * idle: everything a command buffer in flight may still name. Copied by
 * value; entries past image_count are null. */
typedef struct {
	VkSwapchainKHR    swapchain;
	VkImageView       views[OVERLAY_MAX_IMAGES];
	VkFramebuffer     framebuffers[OVERLAY_MAX_IMAGES];
	VkSemaphore       render_done[OVERLAY_MAX_IMAGES];
	VkCommandBuffer   img_cmd[OVERLAY_MAX_IMAGES];
	/* A depth image the window grew out of while this was the newest
	 * entry, or null: the depth image outlives swapchains. */
	TargetImage       depth;
	/* The surfaceless window's images (RendererState::own), null where a
	 * swapchain's images were. */
	TargetImage       own[OVERLAY_MAX_IMAGES];
	/* HDR's per-image window images and encode framebuffers
	 * (RendererState::present, encode_fb), null in an SDR tree. */
	TargetImage       present[OVERLAY_MAX_IMAGES];
	VkFramebuffer     encode_fb[OVERLAY_MAX_IMAGES];
	/* The fence the last present that named this swapchain was given, or
	 * null. Owned by this entry: the swapchain handle is destroyed only
	 * once the fence has signalled, and the fence goes with it
	 * (swapchain.c, *the reaper*). */
	VkFence           present_fence;
	uint32_t          image_count;
	uint32_t          countdown;
} RetiredSwapchain;

struct RendererState {
	/* This backend's surface_<backend>.c, from make_instance() on. */
	const struct VkBridge *bridge;
	VkInstance            instance;
	VkSurfaceKHR          vk_surface;
	/* Where the surface is one device's own -- a display plane, which is
	 * made on the device that drives it -- that device, and the display;
	 * VK_NULL_HANDLE where any device that can present may be picked. Set
	 * by the bridge, kept for the instance's life: a display is acquired
	 * once and survives a lost device. */
	VkPhysicalDevice      surface_phys;
	VkDisplayKHR          vk_display;
	/* Whether the display held was lent to its driver as a lease of the
	 * output, whose events are the driver's own (kms_lease_make()), and not
	 * as a duplicate of the backend's descriptor. */
	bool                  display_leased;
	/* The display path's display, its device, the surface made on it and
	 * the swapchain, set aside across a move to the copy path until its
	 * first frame is on the output in their place (vk_handover_begin()).
	 * Render thread's. */
	VkPhysicalDevice      kept_phys;
	VkDisplayKHR          kept_display;
	bool                  kept_leased;
	int                   kept_sel;
	/* The display kept acquired on its lease while the frames go by the
	 * copy path for vsync (display_let_go()), the device holding it and the
	 * selection its surface showed last: taken back as it is when vsync is
	 * on again (acquire_display()). Render thread's. */
	VkPhysicalDevice      parked_phys;
	VkDisplayKHR          parked_display;
	int                   parked_sel;
	/* A thread asking for the parked display's formats, so that its driver
	 * chooses the display's CRTC then and not at the switch back
	 * (crtc_ask()), and the surface it asks of: made from the last display
	 * surface's, `display_ci`. Joined before the display is touched again.
	 * Render thread's. */
	VkDisplaySurfaceCreateInfoKHR display_ci;
	VkSurfaceKHR          crtc_surface;
	FnlThread             crtc_thread;
	bool                  crtc_asking;
	VkSurfaceKHR          handover_surface;
	RetiredSwapchain      handover;
	bool                  handover_live;
	double                handover_at;
	/* Its presents asked about and not yet answered, and the time domain
	 * and offset they are answered in: the next swapchain's making resets
	 * the live ones (vk_handover_stamps()). */
	uint32_t              handover_owed;
	uint64_t              handover_domain;
	int64_t               handover_offset_ns;
	/* Which of the bridge's optional instance extensions the loader had and
	 * the instance enabled, by their place in the bridge's list past the
	 * required ones (see VkBridge::instance_extensions). */
	uint32_t              backend_ext_on;
	/* Set by the bridge where no device can present to the output, and the
	 * frames are drawn on a headless surface instead: each image is copied
	 * into readback[img] at the end of its command buffer, and the pixels
	 * are handed to FnlBackendVtbl::present_pixels once the device has
	 * finished the frame. The buffers are device-scoped, like the instance
	 * buffers and for their reason, and sized for the largest extent yet. */
	bool                  present_copy;
	/* Set with present_copy where the device took the display and the copy
	 * path was taken for vsync off alone (surface_kms.c): the path vsync on
	 * goes back from (VkBridge::path_stale). */
	bool                  copy_for_vsync;
	/* Likewise, where it was taken because the mode shown wants it whatever
	 * vsync asks: a frame squeezed into the mode, or a computer's timing in
	 * a TV timing's place (kms_sel_fit_copy()). */
	bool                  copy_for_fit;
	/* Set where the surface is made again for that path (recreate_swapchain()),
	 * so the remake says why; spent by recover_from_loss(). */
	bool                  path_switch;
	/* Set by the bridge with present_copy where the device presents to no
	 * surface at all -- NVIDIA's own driver has no headless surface -- and
	 * there is none: the frames are drawn into own[], images of the
	 * renderer's with no swapchain behind them, taken in turn (own_next)
	 * where a swapchain's would be acquired, and nothing is presented but
	 * the readback. Their views are views[], like a swapchain's; own[] holds
	 * the images and their memory. */
	bool                  surfaceless;
	TargetImage           own[OVERLAY_MAX_IMAGES];
	uint32_t              own_next;
	/* Set by the bridge where a swapchain the surface refuses means the
	 * surface will not show: a display mode whose test commit the kernel
	 * fails, on a selection that is not the last to have shown.
	 * create_swapchain() then reports the surface lost, so that it is made
	 * again and the selection given up (surface_kms.c); a retry of the
	 * same swapchain each turn would hold the window there for good. */
	bool                  swapchain_refusal_lost;
	/* The surface was refused as one tried on another output, whose bridge has
	 * said so and gone back from it (surface_kms.c): the recovery that follows
	 * is no loss to report. */
	bool                  surface_tried;
	VkImage               sc_images[OVERLAY_MAX_IMAGES];
	/* The live swapchain's images: App::extent, or larger where the
	 * window shows part of them (App::buffer, resize_in_place()). */
	VkExtent2D            sc_extent;
	/* The swapchain's composite alpha, which follows the grab ring: a resize
	 * in place that would change it is a rebuild (resize_in_place()). */
	VkCompositeAlphaFlagBitsKHR sc_alpha;
	VkBuffer              readback[OVERLAY_MAX_IMAGES];
	VkDeviceMemory        readback_mem;
	void                 *readback_map[OVERLAY_MAX_IMAGES];
	VkDeviceSize          readback_bytes;
	uint32_t              readback_n; /* buffers made, one per image */
	VkPhysicalDevice      phys;
	/* The device's generation (VkHost::generation) that this window's objects
	 * were built on: a window still on the generation a loss was reported at
	 * is drawing on a device that is gone, and rebuilds with every other. */
	uint32_t              generation;
	/* The objects on it all built, and the device said lost by a call of
	 * this window's: a recovery puts the loss to the other windows only
	 * where one of the two is so. A build that stopped part-way, on a device
	 * they draw on, is this window's failure alone. */
	bool                  built;
	bool                  loss_heard;
	/* A CPU rasteriser: its present blocks on the frame being drawn, so the
	 * block is work and App::present_block is left unmeasured. */
	bool                  phys_software;
	/* A device whose VRAM does not keep a tiled image across its runtime
	 * suspend (device.c, device_passed_over()): text.c puts the atlas,
	 * uploaded once and kept, outside it. */
	bool                  phys_vram_unkept;
	uint32_t              queue_family;
	VkDevice              device;
	VkQueue               queue;
	/* Queried once with the device; find_memory_type() runs per allocation. */
	VkPhysicalDeviceMemoryProperties mem_props;

	/* The swapchain and what exists once per image of it. Fixed arrays,
	 * because create_swapchain() refuses more than OVERLAY_MAX_IMAGES; an
	 * entry past image_count, or one whose build failed, is null, which is
	 * what lets a half-built swapchain be destroyed. */
	VkSwapchainKHR        swapchain;
	uint32_t              image_count;
	VkImageView           views[OVERLAY_MAX_IMAGES];
	VkFramebuffer         framebuffers[OVERLAY_MAX_IMAGES];
	VkSemaphore           render_done[OVERLAY_MAX_IMAGES];
	/* The fence of the frame that last used each image. Not retired with
	 * the swapchain; see create_swapchain() for what a rebuild seeds it
	 * with. */
	VkFence               images_in_flight[OVERLAY_MAX_IMAGES];

	/* One command buffer per image, and the record_gen each was recorded
	 * at. Zero is never a live generation, so a new swapchain records
	 * every buffer on first use. */
	VkCommandBuffer       img_cmd[OVERLAY_MAX_IMAGES];
	uint32_t              img_cmd_gen[OVERLAY_MAX_IMAGES];
	/* The slot a recording was made in, and whether it was made with TAAU
	 * on. The resolve writes an image per slot, so a recording reused in
	 * another slot would write the wrong one: under TAAU the slot is part
	 * of what a recording is for, and frame_record() re-records rather than
	 * submit one elsewhere. */
	uint32_t img_slot[OVERLAY_MAX_IMAGES];
	bool img_taau[OVERLAY_MAX_IMAGES];
	/* Whether the recording mixed the frame before in (App::presents and
	 * taau_hist_ok as record_taau_pass() read them). Baked into the push
	 * constant, so a recording is only good while the answer stands: the
	 * first frame after a rest, a pause or a dropped present is recorded
	 * with no history, and reusing it once the accumulation may follow would
	 * hold the resolve at that frame for good. */
	bool img_taau_prev[OVERLAY_MAX_IMAGES];

	/* Two timestamps per image, at the first command of its buffer and
	 * after the copy path's readback, ahead of a snapshot's copy
	 * (record_command_buffer()), for fnl_frame_gpu_ms();
	 * VK_NULL_HANDLE where the queue keeps no time. ts_ns is the device's
	 * nanoseconds per tick and ts_mask the bits a timestamp has; ts_unread
	 * says an image's buffer ran since its pair was last read
	 * (gpu_time_read()), and ts_index which frame that run drew
	 * (app_gpu_timed()). */
	VkQueryPool           ts_pool;
	/* FNL_COST_PARTS's four more per image, each at the bottom of the
	 * pipe: at the start beside the pair's first, after the scene's pass,
	 * before the window's pass ends and after it (gpu_parts_read()). */
	VkQueryPool           ts_parts;
	double                ts_ns;
	/* The largest side of an image this device renders into: its image and
	 * framebuffer limits, whichever is less. A supersampled scene can pass
	 * it where a window cannot. */
	uint32_t              max_target_side;
	/* And of one it only samples. */
	uint32_t              max_image_side;
	uint64_t              ts_mask;
	bool                  ts_unread[OVERLAY_MAX_IMAGES];
	uint64_t              ts_index[OVERLAY_MAX_IMAGES];

	/* The window pass's depth attachment: one image, in every framebuffer of
	 * the swapchain. Sharing it is legal because it is cleared as the pass
	 * begins and never stored, and the pass's external dependency orders one
	 * frame's clear after the last one's depth writes. Kept across sizes
	 * while the extent fits, depth_w by depth_h, and retired with the
	 * newest swapchain when it is grown (depth_ensure()). */
	TargetImage           depth;
	uint32_t              depth_w, depth_h;
	VkFormat              depth_format;

	RetiredSwapchain      retired[MAX_RETIRED];
	int                   retired_count;
	/* When a swapchain was last replaced; see recreate_swapchain(). */
	double                swap_rebuilt_at;
	/* The render thread's, for swap_stale_note() in frame.c: the live
	 * swapchain has handed out no image yet, it was made at the surface's
	 * currentExtent, how many such swapchains in a row were out of date at
	 * their first acquire, and whether this run has asked for a nudge. */
	bool                  swap_fresh;
	bool                  swap_agreed;
	/* Made with one-to-one presentation chained (scale_extent()): the only
	 * kind scale_check() judges. */
	bool                  swap_scaled;
	int                   swap_stale_run;
	bool                  swap_nudged;
	/* The live swapchain was said suboptimal or out of date, which only a
	 * new one answers: no size is then drawn into it in place
	 * (resize_in_place()). */
	bool                  swap_spent;
	/* The device can present a swapchain one to one from its corner, so
	 * an image larger than the window stays valid (swapchain.c). Cleared
	 * for this renderer's life when such a swapchain comes back out of
	 * date or suboptimal (`scale_refused`): the next one is the window's
	 * size, and a device made again does not turn it back on. `scale_said`
	 * is the one line that the capability was taken. */
	bool                  present_scale;
	bool                  scale_refused;
	bool                  scale_said;
	/* The instance enabled get_surface_capabilities2 and a surface
	 * maintenance extension, which is what the device half above needs.
	 * Set from the names that were enabled, so this file's device code
	 * does not learn which window server it presents to. */
	bool                  surface_maint;
	bool                  surface_maint_khr, surface_maint_ext;
	/* The GPU list pick_device() drew up, published as it is made
	 * (create_device_objects()): a client sees the GPU in use and the
	 * list's current change together. */
	GpuEntry              pick_list[GPU_LIST_MAX];
	int                   pick_n, pick_cur;
	bool                  pick_publish;

	/* The reaper: a thread that does nothing but vkDestroySwapchainKHR, for
	 * the driver whose call takes most of a frame. Started the first time
	 * one is measured slow (reap_async) and not before; see swapchain.c.
	 * reap_lock guards the queue and the two flags after it. What keeps a
	 * destroy and a create apart is process-wide, not here: with two
	 * windows it has to be (swapchain.c's g_swapchain_serial). */
	bool                  reap_async;
	bool                  reap_started;
	FnlThread             reap_thread;
	FnlMutex              reap_lock;
	FnlCond               reap_cond;
	VkSwapchainKHR        reap_q[REAP_MAX];
	/* The fence each queued swapchain's last present was given: waited
	 * for before its destroy, where present fences are on. */
	VkFence               reap_fq[REAP_MAX];
	int                   reap_n;
	bool                  reap_busy, reap_quit;

	/* The shown waiter: a thread that waits for the frame acking a
	 * configure to reach the screen and then releases the ack
	 * (FnlBackendVtbl::ack_release), so the render thread goes on drawing.
	 * Started at the first such frame; see frame.c. shown_lock guards the
	 * swapchain, the id and the two flags after it. Two conditions, one a
	 * waiter (thread.h): shown_cond is the waiter's, woken for a frame or
	 * the quit, and shown_done the render thread's, woken when a wait is
	 * done (shown_idle()). */
	bool                  shown_started;
	FnlThread             shown_thread;
	FnlMutex              shown_lock;
	FnlCond               shown_cond;
	FnlCond               shown_done;
	VkSwapchainKHR        shown_swapchain;
	uint64_t              shown_id;
	bool                  shown_busy, shown_quit;

	VkRenderPass          render_pass;
	/* render_pass's twin for FNL_TARGET_TRANSFER (record_scene_transfer()):
	 * the colour loaded from COLOR_ATTACHMENT_OPTIMAL, where the scene's
	 * copy left it, and the depth neither cleared nor kept. Compatible with
	 * render_pass, dependencies included, so its framebuffers and every
	 * pipeline built against it serve. Null where the window will never ask
	 * for that target. */
	VkRenderPass          render_pass_load;
	VkPipelineCache       pipeline_cache;
	/* The device's pipelines as create_device_objects() asks for them,
	 * built together once every one is asked for (build_pipelines()); null
	 * outside that. */
	struct PipelineBatch *pipes;
	/* What the cache file held when create_pipeline_cache() read it: its
	 * size, so a run that compiled nothing new writes nothing back, and its
	 * hash, so a file nobody wrote since is not merged in again. The
	 * window's: two windows read the one file, and each compares against
	 * what it read (pipeline.c). */
	size_t                cache_loaded_size;
	uint64_t              cache_loaded_hash;
	VkCommandPool         cmd_pool;
	/* Image command buffers a retired entry left, idle, for the next set to
	 * take before it allocates: a drag that resizes in place retires a set
	 * a size (resize_in_place()), and an allocate and a free a frame is
	 * the driver's bookkeeping where none was needed. Reset by the begin
	 * that records them (the pool is RESET_COMMAND_BUFFER); freed with the
	 * pool. */
	VkCommandBuffer       cmd_spare[2 * OVERLAY_MAX_IMAGES];
	uint32_t              cmd_spare_n;

	/* ---- the scene ---------------------------------------------------
	 * A pipeline belongs to the render pass it was built against, and to its
	 * sample count, so a scene pipeline is built once per FnlSceneTarget;
	 * see DESIGN *A pipeline per target*. The scene image carries its own
	 * depth, sized with it. */
	VkRenderPass          scene_pass;      /* into the scene image, 1 sample */
	/* The same, its depth never stored: the pass a single-sampled frame
	 * records into when no mode reads the depth (MLAA, a pinned size).
	 * Identical formats, samples and dependencies, so the caller's
	 * FNL_TARGET_OFFSCREEN pipelines fit both. */
	VkRenderPass          scene_pass_lazy;
	VkRenderPass          scene_pass_ms;   /* multisampled, resolving to it  */
	VkRenderPass          post_pass;       /* colour only: MLAA's output     */
	VkRenderPass          taau_pass;       /* post_pass, and the depth beside */
	VkPipelineLayout      blit_layout;     /* fetch: one sampler, no push    */
	VkPipeline            blit_pipeline;
	/* The filter, built twice because a pipeline belongs to one pass: into
	 * its own image when the scene is then scaled, and straight into the
	 * window's pass when the scene is already the size it lands at. */
	VkPipeline            mlaa_pipeline;
	VkPipeline            mlaa_win_pipeline;
	/* The supersample resolve (fnl_set_supersample()): the scene rendered
	 * at the larger render grid into its own image, then filtered down
	 * in linear light (shaders/ssaa.frag). Built twice, as MLAA's is and
	 * for its reason: into the scene image, and straight into the window's
	 * pass (scene_ss_direct()). */
	VkPipeline            ssaa_pipeline;
	VkPipeline            ssaa_win_pipeline;
	VkPipelineLayout      ssaa_layout;
	VkDescriptorSetLayout blit_set_layout;
	VkDescriptorPool      blit_pool;
	/* Sets, allocated with the device and pointed at an image when that
	 * image is built: one reading the scene, one the filter's output, one
	 * the supersampled render grid. Picking a set at record time is what
	 * makes each a toggle rather than a descriptor update against command
	 * buffers that may still be executing. */
	VkDescriptorSet       blit_set_scene;
	VkDescriptorSet       blit_set_mlaa;
	VkDescriptorSet       blit_set_ss;
	/* LINEAR, and that one enum is the whole filter the render scale is
	 * resolved with (see shaders/blit.frag). */
	VkSampler             scene_sampler;
	/* NEAREST, for the TAAU resolve's depth fetch: a depth format need not
	 * advertise linear filtering (scene_target.c). */
	VkSampler             depth_sampler;
	/* What the scene is rendered into at one resolution. `scene` is the image
	 * everything downstream reads, at App::scene_base, and exists whenever
	 * App::scene_extent is non-zero; `scene_depth` and `scene_fb` only where
	 * the scene is drawn into it itself, which under supersampling it is not
	 * (`ss`, below). */
	TargetImage           scene;
	TargetImage           scene_depth;
	/* Whether that image was created resident rather than transient -- the
	 * one mode that reads it asks for it, and until it does the depth is a
	 * transient attachment that costs no memory. */
	bool                  scene_depth_resident;
	VkFramebuffer         scene_fb;
	/* Supersampling's target: the scene rendered at the render grid
	 * (App::scene_extent) with its own lazy depth, and the framebuffer
	 * that resolves it into the scene image at App::scene_base through the
	 * SSAA pass. Built only when the two differ. */
	TargetImage           ss;
	TargetImage           ss_depth;
	VkFramebuffer         ss_fb;
	VkFramebuffer         ssaa_fb;
	/* The multisampled colour and depth FSAA renders into, and the
	 * framebuffer that resolves the first into the scene image. Built the
	 * first time a frame wants FSAA and kept until the target goes;
	 * `scene_ms_refused` stops a device that would not allocate it being
	 * asked again every frame. */
	TargetImage           scene_ms;
	TargetImage           scene_ms_depth;
	VkFramebuffer         scene_ms_fb;
	bool                  scene_ms_refused;
	/* MLAA's output, the same size and format as the scene image, on the
	 * same terms: built when a frame first filters a scene it then has to
	 * scale. */
	TargetImage           mlaa;
	VkFramebuffer         mlaa_fb;
	bool                  mlaa_refused;
	/* TAAU's resolve (FNL_AA_TAAU): two images at the scene's own resolution
	 * and the same format, one a frame slot. A frame's pass writes its slot's
	 * and mixes in the other's, the frame before's; the fetch then reads the
	 * one written, as it reads the filter's. `taau_hist_ok[s]` is whether
	 * slot s's image holds a frame that reached the queue. frame_record()
	 * re-records rather than reusing a command buffer in another slot, which
	 * is what keeps a set's image and the slot it is submitted in the same
	 * one. */
	VkFramebuffer taau_fb[MAX_FRAMES_IN_FLIGHT];
	TargetImage taau_hist[MAX_FRAMES_IN_FLIGHT];
	/* The depth each slot's resolve compared against, R16_SFLOAT, beside
	 * its colour in taau_pass: the next slot's depth history
	 * (shaders/taau.frag says why it is not the colour's alpha). */
	TargetImage taau_depth[MAX_FRAMES_IN_FLIGHT];
	bool taau_hist_ok[MAX_FRAMES_IN_FLIGHT];
	bool taau_refused;
	/* app_frame_seq() when a frame last recorded with TAAU: what
	 * app_taau_follows() reads to say whether this frame's history is the one
	 * before it. */
	uint64_t taau_present;
	/* The resolve's own pipeline, layout and set layout -- four samplers and
	 * a push block, which the fetch's layout has room for neither of -- and
	 * the sets: one per frame slot reading the scene, its depth and the other
	 * slot's two images, plus the fetch's one per slot that reads the image
	 * its pass wrote. */
	VkPipeline taau_pipeline;
	VkPipelineLayout taau_layout;
	VkDescriptorSetLayout taau_set_layout;
	VkDescriptorSet taau_set[MAX_FRAMES_IN_FLIGHT];
	VkDescriptorSet blit_set_taau[MAX_FRAMES_IN_FLIGHT];

	/* The snapshot a move takes (App::snap_owed): whether the window's
	 * images may be copied from -- TRANSFER_SRC among the surface's usage,
	 * or the renderer's own images -- and the host buffer the frame copies
	 * itself into where the copy path's readback is not there to serve,
	 * sized for the largest extent yet. And the cover drawn from App::snap
	 * on the device built after a move: its image, the set the fetch's
	 * shaders read it through, the pipeline that blends it by a constant,
	 * the App::snap_gen it was uploaded from, or last tried for, and
	 * whether that try gave the image: one kept from an earlier snapshot,
	 * where a drain refused its release, is never drawn. */
	bool                  snap_usage;
	/* The window's images were made to be copied into, for
	 * FNL_TARGET_TRANSFER; a surface that offers no TRANSFER_DST leaves the
	 * scene drawn. */
	bool                  xfer_usage;
	VkBuffer              snap_buf[1];
	VkDeviceMemory        snap_mem;
	void                 *snap_map[1];
	VkDeviceSize          snap_bytes;
	TargetImage           cover;
	VkDescriptorSet       blit_set_cover;
	VkPipeline            cover_pipeline;
	uint32_t              cover_gen;
	bool                  cover_live;

	/* The text pipeline. Only the atlas for the scale in use is uploaded;
	 * App::font_si is which of the baked scales that is. */
	VkPipelineLayout      text_layout;
	VkPipeline            text_pipeline;
	/* Device offers dualSrcBlend, so the text pipeline can weight the blend
	 * per colour channel and the subpixel variant of text.frag is usable. */
	bool                  dual_src_blend;
	/* VK_KHR_present_id and VK_KHR_present_wait, both, enabled where the
	 * device has them: a present carries `present_id`, and the frame that
	 * acks a configure the window server must see after it waits for it to
	 * be shown (FnlBackendVtbl::ack_when_shown). Fetched by name from the
	 * device, an extension's entry that vk_fns.h does not carry. */
	bool                  present_wait;
	uint64_t              present_id;
	/* The display hold's ids on the swapchain in force (vk_shown_wait()):
	 * the first and the last present it took, 0 before one, and whether a
	 * wait ran out on it, which stops the hold until the next swapchain.
	 * Render thread. */
	uint64_t              hold_first, hold_last;
	bool                  hold_off;
	PFN_vkWaitForPresentKHR wait_for_present;
	/* VK_KHR_external_memory_fd and VK_EXT_external_memory_dma_buf, enabled
	 * where the bridge can hand the device the buffers it is to write its
	 * frames into (VkBridge::scan_target) and the device has both: the copy
	 * path then writes each frame straight into the buffer it is scanned out
	 * from, its own card's or another's. `card_node` is the device's
	 * primary node, by VK_EXT_physical_device_drm: a device with none is no
	 * GPU of a card, and is not given them (device.c). */
	bool                  dmabuf;
	PFN_vkGetMemoryFdPropertiesKHR get_fd_props;
	uint64_t              card_node;
	/* VK_EXT_image_drm_format_modifier beside them, where the device has it:
	 * each buffer is then imported as a linear image of its own pitch and
	 * written by an image's copy (surface_kms.c, scan_import()). */
	bool                  scan_mod;
	/* A software rasteriser's alike, by VK_EXT_external_memory_host: a
	 * mapping of each buffer imported as host memory, its pointer and size
	 * whole multiples of `host_align`, the device's
	 * minImportedHostPointerAlignment. */
	bool                  host_scan;
	PFN_vkGetMemoryHostPointerPropertiesEXT get_host_props;
	VkDeviceSize          host_align;
	/* The copy path written by the device, on the swapchain in force:
	 * decided at its making (scan_direct, where the frame's bytes are the
	 * scanout's), and given up on for the device at the first import that
	 * fails (scan_refused). `scan_buf` and `scan_mem` are the scanout
	 * buffers imported, keyed by the pair they are of (scan_gen); `scan_cmd`
	 * the per-slot copy into one, recorded each frame since the buffer
	 * changes from frame to frame and the image's own command buffer is
	 * reused; `scan_slot` the buffer this frame was copied into, -1 for
	 * none -- the frame dropped -- and SCAN_READ_BACK where it went by the
	 * readback, and `scan_snap` whether it was read back for a snapshot
	 * too. Render thread. */
	bool                  scan_direct, scan_refused, scan_snap;
	int                   scan_slot;
	VkBuffer              scan_buf[SCAN_SLOTS];
	VkDeviceMemory        scan_mem[SCAN_SLOTS];
	/* Or the image each was imported as, where it was (scan_mod), in place
	 * of its buffer; `scan_laid` once its first copy, submitted, has left it
	 * GENERAL. */
	VkImage               scan_img[SCAN_SLOTS];
	bool                  scan_laid[SCAN_SLOTS];
	/* The mapping each was imported from where it was by host_scan, the
	 * bridge's own and `scan_map_size` long, unmapped after the import. */
	void                 *scan_map[SCAN_SLOTS];
	size_t                scan_map_size[SCAN_SLOTS];
	uint32_t              scan_gen[SCAN_SLOTS];
	VkCommandBuffer       scan_cmd[MAX_FRAMES_IN_FLIGHT];
	/* What a copy into each scanout buffer takes (scan_record()): where
	 * `scan_clean`, the buffer holds a frame of this run and the parts of
	 * the frame that have changed since are the `scan_dmg_n` rectangles of
	 * `scan_dmg`, gathered as each frame is recorded (frame_damage());
	 * otherwise the whole frame. False on import (a buffer the device has
	 * not written), and for every buffer where a frame's change cannot be
	 * told. */
	bool                  scan_clean[SCAN_SLOTS];
	VkRect2D              scan_dmg[SCAN_SLOTS][SCAN_DMG_MAX];
	uint32_t              scan_dmg_n[SCAN_SLOTS];
	/* The last recording's content rectangle and extent, and its overlay's
	 * ink (App::ink): what it drew the next frame may not draw again.
	 * `dmg_ok` false where that recording's change could not be told. */
	bool                  dmg_ok;
	VkRect2D              dmg_rect;
	Extent                dmg_extent;
	VkRect2D              dmg_ink[INK_BOXES];
	uint32_t              dmg_ink_n;
	/* And its overlay's hash (ovl_this), where it had one: an overlay
	 * the next recording hashes the same draws the same pixels where the
	 * scene under it is the same, so its ink is no change. */
	bool                  dmg_ovl_ok;
	uint64_t              dmg_ovl;
	/* fnl_vulkan_scene_damage()'s rectangles for the recording being made,
	 * merged where there are more than it keeps; `scene_dmg_set` once it
	 * was called. */
	bool                  scene_dmg_set;
	VkRect2D              scene_dmg[SCAN_DMG_MAX];
	uint32_t              scene_dmg_n;
	/* Whether a recording's change is wanted at all (dmg_on): where the
	 * copy path writes scanout buffers or a present carries its regions
	 * (frame_present()). Every target then has one: the scene's rectangle
	 * whole, or what the program said under FNL_TARGET_DIRECT and
	 * FNL_TARGET_TRANSFER (scene_tgt, the target on_record was asked
	 * for), and the overlay's ink, the overlay hashed as it is recorded
	 * where it is not logged (ovl_hash_on). `rec_rect` is the recording's
	 * content rectangle on the image, the one the next compares with. */
	bool                  dmg_on;
	bool                  ovl_hash_on;
	FnlSceneTarget        scene_tgt;
	VkRect2D              rec_rect;
	/* How the recording made its scene -- the target and the antialiasing
	 * (record_command_buffer()) -- and how the last one did. */
	uint32_t              rec_mode, dmg_mode;
	/* VK_KHR_incremental_present, enabled: a present names the parts of
	 * the image that changed since the last present, where `pres_clean`
	 * says they are known -- the `pres_dmg_n` rectangles of `pres_dmg`,
	 * gathered as scan_dmg is, from each recording since. A compositor
	 * then repaints that much, and a window server that copies the frame
	 * (X11's software path) copies that much. */
	bool                  incremental;
	bool                  pres_clean;
	VkRect2D              pres_dmg[SCAN_DMG_MAX];
	uint32_t              pres_dmg_n;
	/* VK_EXT/KHR_swapchain_maintenance1's present fences, where the device
	 * has the feature: every present names a slot's fence, which the
	 * presentation engine signals when it has finished with that frame's
	 * images. A retired swapchain's handle is destroyed only once its last
	 * present's fence has signalled -- Mesa's X11 present hands the image
	 * to a thread of its own, so neither the frame countdown nor
	 * vkQueueWaitIdle says the driver is done with it, and its attach of
	 * a pixmap already destroyed is a stream of X errors (2026-11-30,
	 * fpbox). A present that failed is still enqueued and its fence the
	 * queue's, so the slot's is waited at its next use and made again only
	 * where it has not signalled (present_fence_stale). */
	bool                  present_fence;
	VkFence               present_fence_of[MAX_FRAMES_IN_FLIGHT];
	bool                  present_fence_stale[MAX_FRAMES_IN_FLIGHT];
	/* The live swapchain's last present, handed over when it retires:
	 * the entry owns the fence from then on -- its slot's handle is
	 * dropped and a fresh fence made at the slot's next present -- so
	 * nothing resets or destroys a fence the presentation engine may
	 * still be about to signal. `sc_present_fence_slot` names that slot,
	 * -1 when there is no fence. */
	VkFence               sc_present_fence;
	int                   sc_present_fence_slot;
	/* VK_EXT_present_timing, where the bridge asks for the driver's
	 * stamps (VkBridge::driver_stamps) and the device has the extension
	 * and those it depends on: `present_timing` the device's, `timing_on`
	 * the swapchain's -- made with it, on a surface that reports the first
	 * pixel out, with a time domain whose id is timing_domain -- and
	 * timing_owed the presents asked about and not yet answered, which the
	 * swapchain's queue of TIMING_QUEUE bounds. A domain that is the
	 * present stage's own clock (`timing_local`; Mesa's display path has
	 * no other) is put on CLOCK_MONOTONIC by timing_offset_ns, calibrated
	 * at timing_cal_at and again each TIMING_CALIBRATE_S, where the
	 * device reads CLOCK_MONOTONIC beside it (`timing_calibrates`). Each
	 * entry is fetched by name, as present wait's is. */
	bool                  present_timing, timing_on, timing_local;
	bool                  timing_calibrates;
	uint64_t              timing_domain;
	uint32_t              timing_owed;
	int64_t               timing_offset_ns;
	double                timing_cal_at;
	/* Why the display path's frames go unstamped where the bridge asked
	 * for the stamps, "" where they are not; said once, at the first
	 * present the caller counts (timing_said), which is when it matters. */
	char                  timing_why[160];
	bool                  timing_said;
	/* VK_GOOGLE_display_timing in its place, where the device has that
	 * and the bridge knows its clock (VkBridge::driver_clock): each
	 * present carries its id and the past ones are read back each frame
	 * (frame.c, google_take()). */
	bool                  google_timing;
	PFN_vkGetPastPresentationTimingGOOGLE google_past;
#ifdef VK_EXT_present_timing
	PFN_vkSetSwapchainPresentTimingQueueSizeEXT timing_queue_size;
	PFN_vkGetSwapchainTimeDomainPropertiesEXT   timing_domains;
	PFN_vkGetPastPresentationTimingEXT          timing_past;
	PFN_vkGetCalibratedTimestampsKHR            calibrated;
#endif
	/* VK_KHR_get_physical_device_properties2's feature query, where the
	 * instance has the extension; how present wait is asked for on a 1.0
	 * instance. */
	PFN_vkGetPhysicalDeviceFeatures2KHR get_features2;
	/* VK_KHR_get_surface_capabilities2, where the instance enabled it:
	 * present scaling's query, and present timing's. Fetched by name,
	 * as every optional instance entry is. */
	PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR surface_caps2;
	/* The same extension's memory query, and whether the device has
	 * VK_EXT_memory_budget for it to read: the metrics panel's GPU memory
	 * (vk_gpu_memory()). The query is a physical device's, but the heap
	 * usage it reads is only reported where the extension is enabled on the
	 * device, which create_device() does where the device offers it. */
	PFN_vkGetPhysicalDeviceMemoryProperties2KHR get_memory2;
	bool                  memory_budget;
	/* The version the device was made for: the lesser of the instance's
	 * and the physical device's (FnlVulkanGpu::api_version). */
	uint32_t              api_version;
	VkImage               font_image;
	VkDeviceMemory        font_mem;
	VkImageView           font_view;
	VkSampler             font_sampler;
	VkDescriptorSetLayout text_set_layout;
	VkDescriptorPool      text_pool;
	VkDescriptorSet       text_set;
	/* Per-image glyph buffers, host-visible and permanently mapped; text_map
	 * is where recording writes into them. */
	VkBuffer              text_vb[OVERLAY_MAX_IMAGES];
	VkDeviceMemory        text_vb_mem;   /* one block behind every buffer */

	/* The rectangle and stroke pipelines. Neither reads a descriptor and
	 * both take the same push constant, so they share one layout; their
	 * instances share one buffer per image (see OVERLAY_SHAPE_OFF). */
	VkPipelineLayout      overlay_layout;
	VkPipeline            rect_pipeline;
	VkPipeline            shape_pipeline;
	VkBuffer              ovl_vb[OVERLAY_MAX_IMAGES];
	VkDeviceMemory        ovl_vb_mem;    /* one block behind every buffer */

	/* The image pipeline (fnl_overlay_image()). Its own layout, because its
	 * push block carries the destination rectangle as well as the extent;
	 * the set layout and the sampler are one each, and every image's own
	 * image, memory, view and set live behind FnlImage::gpu, freed by
	 * vk_image_free() (and, with the device, by vk_images_device_gone()).
	 * The pool is for the sets alone, so it is small and freeable. */
	VkPipelineLayout      image_layout;
	VkPipeline            image_pipeline;
	VkDescriptorSetLayout image_set_layout;
	VkDescriptorPool      image_pool;
	uint32_t              image_sets; /* taken from it and not given back */
	VkSampler             image_sampler;
	/* Caller images destroyed, whose draws a command buffer still being
	 * recorded or still on the queue names: a list through
	 * VkImageObj::retire_next, let go by vk_images_tick() on the frame
	 * countdown (vk_images_retire() drains it). overlay.c owns the objects;
	 * this is the head. */
	void                 *img_retire;
	int                   img_retire_n;
	/* Caller images uploaded without a wait: the command buffer and the
	 * staging pair, kept until the queue is past them (overlay.c). */
	struct VkUpload {
		VkCommandBuffer cb;
		VkBuffer        stage;
		VkDeviceMemory  mem;
		void           *map;
		int             left;
	}                     uploads[IMAGE_UPLOADS_MAX];
	int                   uploads_n;

	/* Where the scene is being recorded, while on_record runs, and null
	 * outside it. Stashed because the public callback signature carries no
	 * graphics type; fnl_vulkan_scene_cmd() reads it back. With it, the
	 * rectangle the viewport and scissor were set to, for
	 * fnl_vulkan_scene_rect(); read only while scene_cb is set. */
	VkCommandBuffer       scene_cb;
	VkRect2D              scene_rect;
	/* Under FNL_TARGET_TRANSFER the image the scene is copied into, for
	 * fnl_vulkan_scene_image(); null under every other target. */
	VkImage               scene_image;
	/* fnl_vulkan_scene_image()'s `kept` for the recording being made, and
	 * fnl_vulkan_scene_lost()'s rectangles. */
	/* A public writer may clear the whole image, decorations too. */
	bool                  scene_exposed;
	bool                  scene_kept;
	VkRect2D              scene_lost[INK_BOXES];
	uint32_t              scene_lost_n;
	/* Per image, under FNL_TARGET_TRANSFER: whether its content rectangle,
	 * xfer_rect, holds what the copies of its last recording left there,
	 * but where that recording's overlay drew after them (xfer_lost).
	 * On the copy path alone (present_copy), whose images only its
	 * readback reads between frames -- the renderer's own, or a headless
	 * surface's, whose present shows nothing and leaves them as they are;
	 * a swapchain that shows its images hands them to the presentation
	 * engine between frames. */
	bool                  xfer_kept[OVERLAY_MAX_IMAGES];
	VkRect2D              xfer_rect[OVERLAY_MAX_IMAGES];
	VkRect2D              xfer_lost[OVERLAY_MAX_IMAGES][INK_BOXES];
	uint32_t              xfer_lost_n[OVERLAY_MAX_IMAGES];
	/* What those become once the image's recording is submitted: a
	 * recording that never runs leaves the slot's pixels ahead of the
	 * image's. */
	bool                  xfer_pend[OVERLAY_MAX_IMAGES];
	VkRect2D              xfer_pend_lost[OVERLAY_MAX_IMAGES][INK_BOXES];
	uint32_t              xfer_pend_lost_n[OVERLAY_MAX_IMAGES];
	/* The recording just made copied only part of the rectangle and then
	 * drew its overlay over some of it that it did not copy: submitted
	 * again, it would draw the overlay over itself, so it is not
	 * (frame_record()). */
	bool                  xfer_once;
	/* What the overlay is being recorded into, set by the renderer around its
	 * own drawing. */
	VkCommandBuffer       overlay_cb;
	/* OverlayPush is live in overlay_cb. Cleared where that stops being so:
	 * a new recording, and a bind of a pipeline whose layout is not
	 * compatible for push constants, which leaves the values undefined. */
	bool                  overlay_pushed;
	/* The overlay logged rather than recorded (ovl_log_on), under
	 * FNL_TARGET_TRANSFER: ovl_ops, and the strips clear_around_scene()
	 * clears, recorded with them by vk_overlay_replay() once the overlay is
	 * whole. Where an image kept what its last recording left
	 * (xfer_kept) and that recording's overlay hashed the same
	 * (ovl_hash), everything outside the scene's rectangle, ovl_clip, is
	 * still what this one would draw there, and only what reaches into
	 * the rectangle is drawn again. ovl_noretain: this overlay cannot be
	 * kept -- it logged too much, or draws the veil, whose snapshot the
	 * hash does not cover. */
	bool                  ovl_log_on;
	bool                  ovl_noretain;
	uint32_t              ovl_ops_n;
	OvlOp                 ovl_ops[OVL_OPS_MAX];
	VkRect2D              ovl_clear[4];
	uint32_t              ovl_clear_n;
	VkRect2D              ovl_clip;
	/* Bumped by every upload the overlay draws from -- the glyph atlas, a
	 * caller's image -- so that a hash covers what its handles name. */
	uint64_t              ovl_gen;
	/* The recording just made: its overlay's hash, ovl_this_ok where it
	 * has one; per image, the hash of the overlay it holds, and what that
	 * becomes once the recording is submitted. */
	uint64_t              ovl_this;
	bool                  ovl_this_ok;
	uint64_t              ovl_hash[OVERLAY_MAX_IMAGES];
	bool                  ovl_hash_ok[OVERLAY_MAX_IMAGES];
	uint64_t              ovl_pend[OVERLAY_MAX_IMAGES];
	bool                  ovl_pend_ok[OVERLAY_MAX_IMAGES];

	/* ---- frame sync -------------------------------------------------- */
	VkSemaphore           img_available[MAX_FRAMES_IN_FLIGHT];
	VkFence               in_flight[MAX_FRAMES_IN_FLIGHT];
	/* Which submits a fence wait has covered. A fence is reused every
	 * MAX_FRAMES_IN_FLIGHT frames, so images_in_flight[] names the frame
	 * *after* the one that last used an image once the swapchain has more
	 * images than slots; waiting on it then waits for the newest frame, not
	 * the old one. Each submit takes the next serial (slot_serial[], and
	 * img_serial[] for the image it drew), and a wait on a slot's fence
	 * moves done_serial to that slot's: the queue is in order, so every
	 * submit up to it has finished too. An image whose serial is covered
	 * needs no wait. */
	uint64_t              submit_serial, done_serial;
	uint64_t              slot_serial[MAX_FRAMES_IN_FLIGHT];
	uint64_t              img_serial[OVERLAY_MAX_IMAGES];
	/* A one-shot submitted with no fence (vk_oneshot_keep()), which no frame
	 * has followed yet: a drain by the frame fences would not cover it, so
	 * vk_frames_idle() drains the queue while this is set. */
	bool                  oneshot_pending;

	/* The swapchain's format, and the format of the colour targets the
	 * renderer draws into: the same as the swapchain's, or
	 * R16G16B16A16_SFLOAT under HDR, where the window's pass and the overlay
	 * write an image of this format (present[]) and a last pass encodes it
	 * into the 10-bit PQ swapchain. */
	VkSurfaceFormatKHR    surf_format;
	VkFormat              color_format;
	/* The swapchain presents PQ, and nothing blends into it: render_pass is
	 * the window's pass over present[] (color_format, sampled), and
	 * encode_pass reads that into the swapchain's own. */
	bool                  hdr;
	VkRenderPass          encode_pass;
	VkPipeline            encode_pipeline;
	/* Under HDR, per swapchain image: the window's linear image, the
	 * framebuffers the encode pass draws through, and the descriptor sets it
	 * reads each image through. */
	TargetImage           present[OVERLAY_MAX_IMAGES];
	VkFramebuffer         encode_fb[OVERLAY_MAX_IMAGES];
	VkDescriptorSet       encode_set[OVERLAY_MAX_IMAGES];
	/* Whether those sets have been pointed at an image yet: rewriting one a
	 * command buffer still pending names is what the rebuild's drain is
	 * for. */
	bool                  encode_written;
	/* What the vsync toggle switches to, resolved with the surface. Vsync
	 * itself is FIFO, which every surface has. */
	VkPresentModeKHR      mode_tearing;    /* MAILBOX, else IMMEDIATE */
	/* The pixel scene's objects (pixels.c), between pixels_created and
	 * pixels_lost; NULL otherwise. */
	struct VkPixels      *pixels;
};

#endif /* FNL_VK_STATE_H */
