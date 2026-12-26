/*
 * SPDX-License-Identifier: CC0-1.0
 *
 * Written in 2026 by Janos Sonntag and dedicated to the public domain.
 *
 * A scene recorded by the caller, with the library choosing where it is
 * drawn: straight into the window, into a smaller image it scales up,
 * multisampled, or -- on a software device, which would run a shader over
 * every pixel on the CPU -- filled by a copy into the window's image. The
 * scene here is one clear, so that the seam is all there is to read;
 * demos/motion/scene_vulkan.c is a real one, with pipelines, in a program
 * to copy.
 *
 * Shows: fnl_vulkan_gpu fnl_vulkan_scene_layout fnl_vulkan_scene_cmd
 *        fnl_vulkan_scene_rect fnl_vulkan_scene_image fnl_vulkan_scene_lost
 *        fnl_vulkan_scene_damage fnl_set_antialias fnl_antialias
 *        fnl_max_samples fnl_set_supersample fnl_supersample
 *        fnl_offscreen_supported fnl_set_scene_size_px fnl_scene_size_px
 *        fnl_gpu_name fnl_renderer fnl_fps fnl_scene_targets fnl_scene_failed
 *        fnl_set_scene_budget_ms
 */

/* Every Vulkan call is asked of the library's loader, so the program links
 * none and still starts, on another renderer, where there is none. */
#define VK_NO_PROTOTYPES
#include <fenestal/fnl_vulkan.h>

#include <stdio.h>
#include <string.h>

typedef struct {
	FnlVulkanGpu         gpu;
	FnlVulkanSceneLayout layout[FNL_TARGET_COUNT];
	bool                 has[FNL_TARGET_COUNT];
	PFN_vkCmdClearAttachments vkCmdClearAttachments;
	PFN_vkCmdClearColorImage  vkCmdClearColorImage;
	/* Under FNL_TARGET_TRANSFER: the colour each slot's image was last
	 * cleared to, and the last recording's, whatever its slot. */
	float slot_red[8], last_red;
} Scene;

/* Everything that belongs to the device is built here and dropped in
 * on_gpu_lost; a pipeline would be built once per target the device has. */
static void on_gpu_created(void *ud, FnlApp *app)
{
	Scene *s = ud;
	if (!fnl_vulkan_gpu(app, &s->gpu)) {
		fnl_scene_failed(app, "no Vulkan device to build on");
		return;
	}
	/* The instance is new after every loss, and so is each entry. */
	s->vkCmdClearAttachments = (PFN_vkCmdClearAttachments)
		s->gpu.get_instance_proc_addr(s->gpu.instance,
									  "vkCmdClearAttachments");
	s->vkCmdClearColorImage = (PFN_vkCmdClearColorImage)
		s->gpu.get_instance_proc_addr(s->gpu.instance,
									  "vkCmdClearColorImage");
	if (!s->vkCmdClearAttachments || !s->vkCmdClearColorImage) {
		/* What the scene cannot draw without: the library moves the window
		 * to another renderer the program has a scene for, or ends the run
		 * saying why where there is none -- this one has Vulkan alone. */
		fnl_scene_failed(app, "the device has no vkCmdClearAttachments");
		return;
	}
	/* Every target the window may ask for, built now rather than on the
	 * frame that first asks. */
	const uint32_t targets = fnl_scene_targets(app);
	for (int t = 0; t < FNL_TARGET_COUNT; t++)
		s->has[t] = (targets >> t & 1u) &&
					fnl_vulkan_scene_layout(app, (FnlSceneTarget)t,
											&s->layout[t]);
}

static void on_gpu_lost(void *ud, FnlApp *app)
{
	(void)app;
	Scene *s = ud;
	memset(s, 0, sizeof *s);
}

/* FNL_TARGET_TRANSFER: no pass, the window's image to fill by copies. A
 * clear of the whole image is the cheapest copy there is -- the library
 * clears around the scene's rectangle itself -- and none is needed where
 * the image kept this slot's last one, the colour is the same and the
 * overlay drew over none of it since. A picture made on the CPU would copy
 * the rectangles that changed and the lost ones, from a buffer of its own
 * a slot (vkCmdCopyBufferToImage). */
static void record_transfer(Scene *s, FnlApp *app, const FnlFrame *frame,
							VkCommandBuffer cb, VkRect2D area, float red)
{
	VkImage image;
	bool    kept;
	if (!s->vkCmdClearColorImage || frame->slot >= 8 ||
		!fnl_vulkan_scene_image(app, &image, &kept))
		return;
	VkRect2D lost[FNL_VULKAN_SCENE_LOST_MAX];
	const bool same = kept && s->slot_red[frame->slot] == red &&
					  fnl_vulkan_scene_lost(app, lost,
											FNL_VULKAN_SCENE_LOST_MAX) == 0;
	if (!same) {
		const VkClearColorValue colour = { .float32 = { red, 0.12f, 0.16f,
														1.0f } };
		const VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1,
											  0, 1 };
		s->vkCmdClearColorImage(cb, image,
								VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &colour,
								1, &all);
		s->slot_red[frame->slot] = red;
	}
	/* What differs from the last recording's scene: all of it where the
	 * colour moved, nothing where it did not, so that KMS's copy path
	 * copies out no more than that. */
	fnl_vulkan_scene_damage(app, &area, s->last_red != red ? 1u : 0u);
	s->last_red = red;
}

static void on_record(void *ud, FnlApp *app, const FnlFrame *frame)
{
	Scene *s = ud;
	VkCommandBuffer cb;
	VkRect2D        area;
	if (!s->vkCmdClearAttachments || !fnl_vulkan_scene_cmd(app, &cb) ||
		!fnl_vulkan_scene_rect(app, &area))
		return;
	const float t   = frame->scene_time;
	const float red = 0.1f + 0.1f * (t - (float)(int)t);
	if (frame->target == FNL_TARGET_TRANSFER) {
		record_transfer(s, app, frame, cb, area, red);
		return;
	}
	/* Inside the pass, with the viewport and scissor on `area`. A clear
	 * takes neither, so it is given the rectangle: drawn straight into the
	 * window, the attachment is the whole window and the scene starts past
	 * the titlebar. The colour follows scene_time, which runs only while
	 * the scene's motion is on -- and is what re-records a frame that
	 * moves. */
	VkClearAttachment clear = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.colorAttachment = 0,
		.clearValue.color.float32 = { red, 0.12f, 0.16f, 1.0f },
	};
	VkClearRect rect = { .rect = area, .layerCount = 1 };
	s->vkCmdClearAttachments(cb, 1, &clear, 1, &rect);
}

static void on_overlay(void *ud, FnlApp *app, const FnlFrame *frame)
{
	(void)ud;
	/* Whether the library sizes the scene (B): kept here, as nothing says
	 * that a size of the caller's own (S) turned it off. */
	static bool budget;
	FnlEvent ev;
	while (fnl_poll_event(app, &ev)) {
		if (ev.type != FNL_EVENT_KEY || !ev.key.pressed || ev.key.repeat)
			continue;
		/* Both need the offscreen target; the library refuses quietly
		 * where there is none, and the event says what took.  A toggles the
		 * legacy FSAA mode (kept here for the compatibility API; new code
		 * should use TAAU with jitter, as demos/motion/ shows); D toggles
		 * optional 150% supersampling, which stacks with TAAU or FSAA. */
		if (ev.key.key == FNL_KEY_A && fnl_offscreen_supported(app))
			fnl_set_antialias(app, fnl_antialias(app) == FNL_AA_NONE &&
								   fnl_max_samples(app) > 1
								   ? FNL_AA_MSAA : FNL_AA_NONE);
		if (ev.key.key == FNL_KEY_D && fnl_offscreen_supported(app))
			fnl_set_supersample(app, fnl_supersample(app) > 100 ? 100
															   : 150);
		if (ev.key.key == FNL_KEY_S) {
			fnl_set_scene_size_px(app, frame->scene_w_px >= frame->area_w_px
									   ? frame->area_w_px / 2 : 0,
									   frame->scene_w_px >= frame->area_w_px
									   ? frame->area_h_px / 2 : 0);
			budget = false;
		}
		/* Or the library sizes it, to a GPU time a frame. */
		if (ev.key.key == FNL_KEY_B) {
			budget = !budget;
			fnl_set_scene_budget_ms(app, budget ? 2.0 : 0.0);
		}
	}

	int sw, sh;
	fnl_scene_size_px(app, &sw, &sh);
	char line[160];
	snprintf(line, sizeof line, "%s (%s)  scene %dx%d  target %d  %d fps",
			 fnl_gpu_name(app),
			 fnl_renderer(app) == FNL_RENDERER_VULKAN ? "Vulkan" : "?",
			 sw, sh, (int)frame->target, fnl_fps(app));
	const FnlColor ink = { 0.9f, 0.9f, 0.9f, 1.0f };
	fnl_overlay_text(app, 16, 48, FNL_TEXT_BODY, ink, line);
}

int main(void)
{
	/* The scene here is one clear, so it asks the device for nothing beyond
	 * the library's own: no FnlVulkanSetup. A program with a scene asks
	 * there for the features it cannot draw without, and a device without
	 * them fails the window with the name in the log. */
	FnlInitDesc desc;
	memset(&desc, 0, sizeof desc);
	desc.size = sizeof desc;
	desc.header_version = FNL_VERSION;
	desc.title = "scene";
	/* The renderer the scene is written for, which a build of several
	 * renderers must not trade for another. */
	desc.renderer = FNL_RENDERER_VULKAN;
	/* Its scene can be a copy, so a software device need not shade it. */
	desc.scene_transfer = true;

	FnlApp *app;
	if (fnl_init(&desc, &app) < 0)
		return 1;
	Scene s;
	memset(&s, 0, sizeof s);
	FnlCallbacks cb;
	memset(&cb, 0, sizeof cb);
	cb.size = sizeof cb;
	cb.ud = &s;
	cb.on_gpu_created = on_gpu_created;
	cb.on_gpu_lost = on_gpu_lost;
	cb.on_record = on_record;
	cb.on_overlay = on_overlay;
	const FnlResult rc = fnl_run(app, &cb);
	fnl_shutdown(app);
	return rc < 0;
}
