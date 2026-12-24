/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The renderer seam: everything the core asks of a graphics API. The other
 * of the two dispatch tables; see DESIGN *Two dispatch tables, not one*.
 *
 * Only what the *core* asks for is here. What a renderer's files share with
 * each other -- make_shader, begin_oneshot, the pipeline builder -- is not
 * part of the seam.
 *
 * create_surface is the bridge, the one entry that must know the window
 * server as well. It is here rather than in backend.h because the object
 * belongs to the renderer and dies with it: recovering a lost surface remakes
 * it while the window stays mapped.
 */

#ifndef FNL_RENDERER_H
#define FNL_RENDERER_H

/* Included from app.h, which has App and FnlResult by this point. */

typedef struct FnlRendererVtbl {
	/* As it goes on screen: "Vulkan". */
	const char *name;
	/* What fnl_renderer() reports, and what FnlInitDesc::renderer is
	 * checked against. */
	FnlRenderer api;
	/* As FNL_RENDERER spells it, at configure and in the environment:
	 * "vulkan", "d3d12", "metal". */
	const char *key;

	/* Whether this renderer can draw the overlay -- the text, rectangles and
	 * strokes the client titlebar is made of. Data, because fnl_init()
	 * consults it before any device exists: false is a window with no way to
	 * close it but the keyboard, so fnl_init() refuses outright. */
	bool draws_overlay;

	/* Whether this renderer can render the scene anywhere but straight into
	 * the window. The render scale and the three antialiasing modes are built
	 * on that one target, so a renderer without it refuses all four. Wider than
	 * max_samples(), which answers only for FSAA. */
	bool offscreen_scene;

	/* Whether this renderer draws FNL_AA_TAAU, the one mode that is not a
	 * property of the target but of the frame's own pass. Data, as
	 * offscreen_scene is, and for its reason: a renderer that has not got it
	 * says so here rather than drawing something else. */
	bool temporal_upscale;

	/* ---- instance and bridge ------------------------------------------- */

	/* The API-level object that outlives a device loss: recovery rebuilds
	 * everything below it. The first entry and the last, so create_instance
	 * allocates the renderer's state (App::renderer_state) and destroy_instance
	 * frees it. destroy_instance is called only after create_instance
	 * succeeded, so a create that fails leaves nothing behind. */
	FNL_MUST_USE FnlResult (*create_instance)(App *a);
	void (*destroy_instance)(App *a);

	/* The bridge. Called once at startup and again whenever the surface
	 * itself is lost, always after the old one has been destroyed. */
	FNL_MUST_USE FnlResult (*create_surface)(App *a);
	void (*destroy_surface)(App *a);

	/* The GPUs this renderer would list for the window were it built, in
	 * the order its pick lists them, so that an index into them is the
	 * gpu_index that pick takes: found without building it, while another
	 * renderer draws, and without App::renderer_state, which is the other
	 * one's. At most `max`; 0 where it would draw nothing here. On a
	 * thread of its own after the first frame (app_gpu_list_others()), and
	 * again after a move to another kernel driver or a GPU's hotplug, which
	 * change what each lists. Each entry's name, kind and renderer, as the
	 * pick's own list has them. */
	int (*list_gpus)(App *a, GpuEntry *out, int max);

	/* ---- which thread holds the device -------------------------------- */

	/* The calling thread is about to use the device, or has finished with it
	 * for now. For a graphics API whose context is current on one thread at
	 * a time this is where it is made current and released; one whose device
	 * any thread may use -- every renderer there is -- names renderer_noop
	 * for both.
	 *
	 * The device is held by the thread that built it from create_device_
	 * objects on: the main thread, through fnl_init() and fnl_run()'s
	 * on_gpu_created. fnl_run() leaves it before starting the render thread,
	 * which enters at the top of render_loop() and leaves at the bottom;
	 * fnl_run() enters again after the join, for the last on_gpu_lost and
	 * the teardown. Each window on the host enters its own before its
	 * on_gpu_created: where a thread holds one context at a time, a second
	 * window's build leaves the second's current in place of the first's.
	 * Loss recovery runs on the render thread, which holds it. Never called
	 * without a device instance (App::renderer_ready). */
	void (*thread_enter)(App *a);
	void (*thread_leave)(App *a);

	/* ---- device lifetime ----------------------------------------------- */

	/* Everything below the instance, in dependency order. One pair, used by
	 * both startup and loss recovery, so the two cannot build different sets
	 * of objects. destroy must be safe on a half-built device: create leaves
	 * without unwinding what it had. */
	FNL_MUST_USE FnlResult (*create_device_objects)(App *a);
	void (*destroy_device_objects)(App *a, bool save_cache);

	/* ---- per-frame surface --------------------------------------------- */

	/* Rebuild the swapchain and the framebuffers over it, retiring the old one
	 * rather than destroying it -- command buffers still name it. False means
	 * the device went away during the rebuild, which the loop answers by
	 * coming back round to recover(). */
	bool (*recreate_swapchain)(App *a);
	/* Resize the offscreen images the scene is rendered and resolved into,
	 * or drop them for the native path. `base_w x base_h` is the scene
	 * image everything downstream reads; `render_w x render_h` is the
	 * larger grid the scene is rendered into when supersampling is on
	 * (equal to the base otherwise), both zero for no target. App::
	 * scene_extent is the render grid, App::scene_base the base, and both
	 * zero when nothing was built. Returns nothing: a device that will not
	 * allocate the target leaves the scene at the window's own resolution,
	 * and the loop asks again for the base alone where the grid was what
	 * did not fit. */
	void (*set_scene_size)(App *a, int base_w, int base_h, int render_w,
						   int render_h);

	/* ---- the frame ------------------------------------------------------ */

	/* Acquire, record if the draw state changed, submit, present. True iff
	 * something was actually submitted, which is what advances the retired
	 * swapchain countdown. The backend calls that ride on the present are
	 * made from inside this, through the backend table. */
	bool (*draw_frame)(App *a, uint32_t frame, const FnlDrawState *ds,
					   uint32_t cfg_serial, bool cfg_pending);

	/* Whether the swapchain that exists already presents the way `vsync`
	 * asks. False means the frame loop must rebuild, since no graphics API
	 * can change a present mode in place. Asked rather than compared because
	 * what a present mode *is* differs between graphics APIs. */
	bool (*present_mode_matches)(const App *a, bool vsync);

	/* Whether the swapchain that exists waits for the display at each
	 * present, whatever vsync asked for: a surface that offers FIFO alone
	 * (Mesa's display path) throttles with vsync off too, and the frame
	 * loop paces such a turn as a vsynced one. Render thread. */
	bool (*present_waits)(const App *a);

	/* Wait until every present but the last `ahead` - 1 is on the screen,
	 * for at most `timeout_s`: the display hold's answer where the backend
	 * gives none (FnlBackendVtbl::display_waits). 1 shown, 0 ran out, -1
	 * where this renderer cannot tell for the surface in force -- nothing is
	 * then held. Render thread. */
	int (*shown_wait)(App *a, int ahead, double timeout_s);

	/* One frame has been submitted; age whatever the GPU is holding on to
	 * until it is provably idle. Called only on real submissions: counting an
	 * acquire that timed out would free resources that may still be in
	 * use. */
	void (*retire_tick)(App *a);

	/* Optional: whether anything retire_tick() counts down is still held.
	 * The frames drawn after a change (REST_SETTLE) are owed to that alone,
	 * and stop once it says nothing is. NULL keeps drawing them all.
	 * Render thread. */
	bool (*retiring)(const App *a);

	/* The surface scale moved, so anything rasterised for the old one is
	 * rasterised again -- the glyph atlas is baked per scale. A failure costs
	 * the frame its atlas rather than the frame, so it is reported and not
	 * propagated.
	 *
	 * Render thread, immediately before the rebuild that adopts the new
	 * scale. The queue has *not* been drained: an entry that replaces
	 * something a command buffer may still name drains it itself. */
	FNL_MUST_USE FnlResult (*scale_changed)(App *a, int s120);

	/* Block until the device has finished everything submitted to it. Called
	 * immediately before the caller's on_gpu_lost: joining the render thread
	 * ends the CPU side and says nothing about the queue, and a pipeline
	 * destroyed there may still be executing
	 * (VUID-vkDestroyPipeline-pipeline-00765). */
	void (*wait_idle)(App *a);

	/* ---- loss, occlusion and recovery ----------------------------------- */

	/* True when the objects underneath us are gone and the frame should
	 * unwind. Which of the two kinds it was is recorded on the App, because
	 * only one of them replaces the surface as well. */
	bool (*lost)(const App *a);

	/* Is the window covered, so that a present would go nowhere? The other
	 * half of FnlBackendVtbl::window_on_screen, for what only a swapchain
	 * can report. Not const, because asking may be how a renderer finds out
	 * the cover has gone. A renderer with no such report says false: it does
	 * not know, so it must not claim the window has gone. */
	bool (*occluded)(App *a);
	/* Tear down and rebuild after lost() said true. Called at the top of a
	 * frame, where nothing is half-recorded. */
	void (*recover)(App *a);
	/* The backend asked for its surface to be made again
	 * (app_surface_remake()): a surface that names a display mode, which
	 * another mode cannot be set under. Raises what lost() reports, so the
	 * rebuild is recover()'s, at the top of the same turn; a renderer whose
	 * surface follows the size by itself does nothing. */
	void (*remake_surface)(App *a);

	/* ---- reporting ------------------------------------------------------ */

	/* device_name, present_mode_name and max_samples are any thread's:
	 * fnl_gpu_name(), fnl_present_mode() and fnl_max_samples() reach them
	 * through renderer_any(), and a move to another renderer may free the
	 * drawing one's state while they run. They read App's own atomics and
	 * App::gpu_name under App::lock, and never App::renderer_state. */

	/* max_samples is the best count this device offers for both colour and
	 * depth, or 1 when it offers none worth having; it is what
	 * fnl_max_samples() reports and does not change with the frame.
	 *
	 * active_samples is what this frame got, which is not what was asked
	 * for: FSAA needs an offscreen target the renderer may have declined to
	 * build. draw.c hands it to on_overlay. */
	int  (*max_samples)(const App *a);
	int  (*active_samples)(const App *a, const FnlDrawState *ds);

	/* Hand app_gpu_time() the GPU's time on every finished frame not yet
	 * read, without waiting for one to finish. A frame's time is otherwise
	 * read when its slot or image is drawn again, which a window at rest
	 * never does: the last frames before it rested, and the first after a
	 * move to another GPU, would go unread. Render thread, every turn. */
	void (*gpu_time_poll)(App *a);

	/* The device's name, and the present mode the current swapchain was
	 * built with. Both are strings the renderer owns. */
	const char *(*device_name)(const App *a);
	const char *(*present_mode_name)(const App *a);
	/* The GPU memory this process holds on the device, in MiB, for the
	 * metrics panel (src/core/metrics.c): the API's own figure; false where
	 * it keeps none. Render thread, at most once a METRICS_WINDOW, and only
	 * while the panel is shown. */
	bool (*gpu_memory)(App *a, double *mib);

	/* ---- the overlay ---------------------------------------------------- */

	/* What core's overlay_flush_rects(), overlay_flush_shapes(),
	 * overlay_scissor() and text_end() hand on (app.h says what each does),
	 * on the render thread inside a recording. Entries rather than one
	 * symbol each, so that every renderer a build has can define its own. */
	void (*overlay_flush_rects)(App *a);
	void (*overlay_flush_shapes)(App *a);

	/* ---- images (fnl_image_create()) ------------------------------------
	 *
	 * Whether this renderer draws a caller's image at all: false refuses
	 * fnl_image_create(), rather than an image that never appears.
	 * */
	bool (*image_supported)(const App *a);
	/* Draw `img` into this rectangle of the window, in the overlay pass and
	 * in call order (core flushes what was appended before it). The caller's
	 * pixels -- App's copy, img->pixels -- are uploaded here where the
	 * renderer has no object for the device in hand yet, which is the first
	 * draw after a create and after any rebuild; `img->gpu` is the
	 * renderer's own to keep and to free. */
	void (*overlay_image)(App *a, FnlImage *img, int x, int y, int w, int h);
	/* Let the image's object go (fnl_image_destroy(), and at teardown for
	 * what is left), before the struct it hangs from is freed. NULL where
	 * image_supported() is false. */
	void (*image_free)(App *a, FnlImage *img);
	void (*overlay_scissor)(App *a, const FnlRect *r);
	FNL_MUST_USE FnlResult (*text_end)(App *a);
	/* The cover over the first frames after a move (draw_veil() in
	 * draw.c): App::snap, the last frame read back on the device before,
	 * drawn over the whole window at `alpha` through the fetch's shaders
	 * blended by a constant -- uploaded on first use on this device, which
	 * App::snap_gen says. False where there is none, or it would not
	 * upload: the core draws black instead. Inside a recording, after the
	 * glyphs. */
	bool (*overlay_cover)(App *a, float alpha);
	/* Let go of the cover and of the buffer a frame was read back into for
	 * App::snap, once the veil is down (VEIL_NONE): kept, they are some
	 * 33 MB each at 4K for the device's life. Asked after every submit while it
	 * is, so nothing at all where neither is held; where one is, after
	 * whatever in flight still reads it. Render thread, outside a
	 * recording. */
	void (*cover_release)(App *a);
	/* ---- the pixel scene (FnlInitDesc::pixel_scene) ----------------------
	 *
	 * The scene drawn from the program's picture (core/pixels.h), after the
	 * caller's on_record where it set one (app_scene_record()).
	 * `pixels_created` makes the renderer's objects for it on the thread
	 * that delivers on_gpu_created, before it; `pixels_lost` lets them go
	 * after on_gpu_lost, the queue drained. `pixels_record` runs where
	 * on_record does: inside the scene's recording, the frame's slot's
	 * earlier submissions finished. A picture not yet handed over draws
	 * nothing, which is the black the scene is cleared to -- and the copy
	 * target, which no pass clears, is cleared by it. */
	void (*pixels_created)(App *a);
	void (*pixels_lost)(App *a);
	void (*pixels_record)(App *a, const FnlFrame *f);

	/* Optional, NULL for a renderer with nothing to warm. `prewarm` starts
	 * the part of the renderer's first build that needs neither the window
	 * nor a device -- Vulkan's loader and its driver scan -- on a thread of
	 * its own, from fnl_init() before the backend opens, so it runs while
	 * the window is made. `prewarm_end` joins it and lets go of what the
	 * build did not take; called once the build has been tried, and on a
	 * failed init. Main thread. */
	void (*prewarm)(void);
	void (*prewarm_end)(void);
} FnlRendererVtbl;

/* An entry with nothing to do, for a renderer to name in its table rather
 * than write; in src/core/app.c, beside backend_noop. */
void renderer_noop(App *a);

/* Every renderer this build has, in the order fnl_init() tries them when the
 * caller accepts more than one (DESIGN *One build per operating system*):
 * on Windows Direct3D 12, which every Windows 10 has, on WARP where there
 * is no driver, then Vulkan, which wants a vendor's driver; on macOS Metal,
 * then Vulkan on MoltenVK, one layer more; on Linux Vulkan.
 * Each is there by a -DFNL_HAVE_RENDERER_<NAME> that CMake passes with its
 * sources. A list, so that whatever reads it -- the core's choice, a table
 * of names -- cannot disagree with it. */
#if defined(FNL_HAVE_RENDERER_VULKAN)
#  define FNL_WITH_RENDERER_VULKAN(X) X(vulkan)
#else
#  define FNL_WITH_RENDERER_VULKAN(X)
#endif
#if defined(FNL_HAVE_RENDERER_D3D12)
#  define FNL_WITH_RENDERER_D3D12(X) X(d3d12)
#else
#  define FNL_WITH_RENDERER_D3D12(X)
#endif
#if defined(FNL_HAVE_RENDERER_METAL)
#  define FNL_WITH_RENDERER_METAL(X) X(metal)
#else
#  define FNL_WITH_RENDERER_METAL(X)
#endif

#if defined(_WIN32)
#define FNL_RENDERERS(X) FNL_WITH_RENDERER_D3D12(X) FNL_WITH_RENDERER_VULKAN(X)
#elif defined(__APPLE__)
#  define FNL_RENDERERS(X) \
	FNL_WITH_RENDERER_METAL(X) FNL_WITH_RENDERER_VULKAN(X)
#else
#define FNL_RENDERERS(X) FNL_WITH_RENDERER_VULKAN(X)
#endif

extern const FnlRendererVtbl fnl_renderer_vulkan;
extern const FnlRendererVtbl fnl_renderer_d3d12;
extern const FnlRendererVtbl fnl_renderer_metal;

/* In app.c. The first says, before the window opens, whether the caller
 * may be handed any renderer of this build (FnlInitDesc::renderer and
 * ::renderers, FNL_RENDERER); the second chooses one and builds it on the
 * window that is open -- each candidate in FNL_RENDERERS order, stepping
 * past one that fails, until one has an instance, a surface and a device. */
FNL_MUST_USE FnlResult renderer_check_choice(const FnlInitDesc *d);
FNL_MUST_USE FnlResult renderer_choose_and_build(App *a, const FnlInitDesc *d);

/* In app.c. A move to another renderer's GPU (App::renderer_next): the one
 * drawing torn down and the next built on the same window, on the render
 * thread, with the caller already told on_gpu_lost; where the next will not
 * build, the one before is built again, and where that will not either,
 * App::renderer_owed says so and renderer_owed_retry() tries it each turn.
 * DESIGN *Moving to another renderer*. */
void renderer_swap(App *a);
bool renderer_owed_retry(App *a);

/* In app.c. The renderer to try a scene on that would not build on the one
 * drawing (fnl_scene_failed()): the next in the build's order that the
 * program has a scene for and that has not been tried for this, marked
 * tried. NULL where none is left, or where a renderer was named -- by
 * FNL_RENDERER or FnlInitDesc::renderer, which draw with that one or fail. */
const FnlRendererVtbl *renderer_scene_next(App *a);

/* The renderer drawing, for a thread that is not the render thread: the
 * render thread swaps App::renderer, and a reader elsewhere takes the
 * published copy, which names a table that is never freed. */
const FnlRendererVtbl *renderer_any(const App *a);

/* The build's renderer for `api`, or NULL where the build has none. */
const FnlRendererVtbl *renderer_of_api(FnlRenderer api);

/* The render thread's while it runs, and the main thread's before it
 * starts and after the join; anywhere else a read of a field that a move
 * to another renderer writes, which renderer_any() is for. */
#define RENDERER(a) ((a)->renderer)

#endif /* FNL_RENDERER_H */
