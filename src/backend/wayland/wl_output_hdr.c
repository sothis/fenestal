/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 ToBee94
 *
 * What a window's output says of HDR on Wayland (fnl_output_hdr()): the
 * description of color-management-v1 the compositor would have the surface
 * drawn for. Read and never set. The colour of the frames is the Vulkan
 * driver's to say, by an object of the same protocol of which a surface may
 * have one; the feedback is another, of which it may have any number.
 */

#include "core/app.h"

#include "backend/wayland/wayland_state.h"

#include <unistd.h>

/* The brightest PQ can say, cd/m²: an output described with it is described
 * by the encoding and not by its panel. */
#define PQ_CEILING 10000.0f

/* The most roundtrips a window's opening waits for the first answer: the
 * description, its figures, and one for a compositor that has the output
 * only by then. One that never answers the question costs these and no
 * more; one that answers nothing at all has the opening wait for it. */
#define OPEN_ROUNDTRIPS 3

static void light_unknown(WlLight *l)
{
	l->max = l->white = -1.0f;
	l->target_min = l->target_max = l->target_frame = -1.0f;
	for (int i = 0; i < 4; i++)
		l->xy[i][0] = l->xy[i][1] = -1.0f;
}

/* The figures of one description, taken as what the output shows. HDR is on
 * where the output is described as brighter than the white of SDR content:
 * the protocol has no word for it. Off, the description is of SDR's encoding,
 * and what the panel could do is not said -- so whether it could show HDR is
 * unknown there, and the figures, which are then the encoding's, are left
 * out. */
static void light_publish(App *a, const WlLight *l)
{
	FnlOutputHdr h;
	app_output_hdr_unknown(&h);
	const float max = l->target_max > 0.0f ? l->target_max : l->max;
	if (max > 0.0f && l->white > 0.0f) {
		if (max > l->white) {
			h.capable = h.enabled = FNL_ANSWER_YES;
			h.white_nits          = l->white;
			h.black_nits          = l->target_min;
			if (max < PQ_CEILING) {
				h.peak_nits  = max;
				h.headroom   = max / l->white;
				h.frame_nits = l->target_frame;
			}
			memcpy(h.red, l->xy[0], sizeof h.red);
			memcpy(h.green, l->xy[1], sizeof h.green);
			memcpy(h.blue, l->xy[2], sizeof h.blue);
			memcpy(h.white, l->xy[3], sizeof h.white);
		} else {
			h.enabled  = FNL_ANSWER_NO;
			h.headroom = 1.0f;
		}
	}
	/* The headroom is a ratio, so it is the frames' too, whose SDR white the
	 * compositor takes from PQ's 203 cd/m² to the user's. */
	app_publish_peak(a, h.headroom > 0.0f ? h.headroom : PEAK_ASSUMED);
	app_publish_output_hdr(a, &h);
}

/* ---- one description's figures ------------------------------------------- */

static void ask_drop(struct BackendState *p)
{
	if (p->color_info)
		wp_image_description_info_v1_destroy(p->color_info);
	if (p->color_desc)
		wp_image_description_v1_destroy(p->color_desc);
	p->color_info = NULL;
	p->color_desc = NULL;
}

static void info_done(void *data, struct wp_image_description_info_v1 *info)
{
	(void)info;
	App *a                 = data;
	struct BackendState *p = a->backend_state;
	/* The event ends the object, whose proxy is still ours. */
	ask_drop(p);
	p->color_answered = true;
	light_publish(a, &p->color_said);
}

/* A profile's file: nothing here reads one, and the descriptor is ours. */
static void info_icc_file(void *data, struct wp_image_description_info_v1 *info,
						  int32_t icc, uint32_t size)
{
	(void)data;
	(void)info;
	(void)size;
	close(icc);
}

static void info_primaries(void *data,
						   struct wp_image_description_info_v1 *info,
						   int32_t r_x, int32_t r_y, int32_t g_x, int32_t g_y,
						   int32_t b_x, int32_t b_y, int32_t w_x, int32_t w_y)
{
	/* The encoding's, which say nothing of the output. */
	(void)data;
	(void)info;
	(void)r_x;
	(void)r_y;
	(void)g_x;
	(void)g_y;
	(void)b_x;
	(void)b_y;
	(void)w_x;
	(void)w_y;
}

static void info_named(void *data, struct wp_image_description_info_v1 *info,
					   uint32_t name)
{
	(void)data;
	(void)info;
	(void)name;
}

/* Of the encoding: its white is where the compositor puts SDR's, which is
 * the user's setting. */
static void info_luminances(void *data,
							struct wp_image_description_info_v1 *info,
							uint32_t min_lum, uint32_t max_lum,
							uint32_t reference_lum)
{
	(void)info;
	(void)min_lum;
	WlLight *l = &((App *)data)->backend_state->color_said;
	l->max     = (float)max_lum;
	l->white   = (float)reference_lum;
}

/* In millionths. */
static void info_target_primaries(void *data,
								  struct wp_image_description_info_v1 *info,
								  int32_t r_x, int32_t r_y, int32_t g_x,
								  int32_t g_y, int32_t b_x, int32_t b_y,
								  int32_t w_x, int32_t w_y)
{
	(void)info;
	WlLight *l         = &((App *)data)->backend_state->color_said;
	const int32_t v[8] = { r_x, r_y, g_x, g_y, b_x, b_y, w_x, w_y };
	for (int i = 0; i < 8; i++)
		l->xy[i / 2][i % 2] = (float)v[i] / 1e6f;
}

/* The minimum in ten-thousandths. */
static void info_target_luminance(void *data,
								  struct wp_image_description_info_v1 *info,
								  uint32_t min_lum, uint32_t max_lum)
{
	(void)info;
	WlLight *l    = &((App *)data)->backend_state->color_said;
	l->target_min = (float)min_lum / 1e4f;
	l->target_max = (float)max_lum;
}

static void info_target_max_fall(void *data,
								 struct wp_image_description_info_v1 *info,
								 uint32_t max_fall)
{
	(void)info;
	if (max_fall)
		((App *)data)->backend_state->color_said.target_frame =
			(float)max_fall;
}

static const struct wp_image_description_info_v1_listener info_listener = {
	.done             = info_done,
	.icc_file         = info_icc_file,
	.primaries        = info_primaries,
	.primaries_named  = info_named,
	.tf_power         = info_named,
	.tf_named         = info_named,
	.luminances       = info_luminances,
	.target_primaries = info_target_primaries,
	.target_luminance = info_target_luminance,
	.target_max_cll   = info_named,
	.target_max_fall  = info_target_max_fall,
};

/* ---- asking for it ------------------------------------------------------- */

/* The output went while it was asked about, or its description is none the
 * compositor can give: nothing is known of it, and the next change asks
 * again. */
static void desc_failed(void *data, struct wp_image_description_v1 *desc,
						uint32_t cause, const char *msg)
{
	(void)desc;
	(void)cause;
	(void)msg;
	App *a                 = data;
	struct BackendState *p = a->backend_state;
	ask_drop(p);
	p->color_answered = true;
	light_unknown(&p->color_said);
	light_publish(a, &p->color_said);
}

static void desc_ready(void *data, struct wp_image_description_v1 *desc,
					   uint32_t identity)
{
	(void)identity;
	App *a                 = data;
	struct BackendState *p = a->backend_state;
	/* Once a description, by the protocol and by this: the object a second
	 * one would put in this one's place has the window for its data, and
	 * outlives it. */
	if (p->color_info)
		return;
	p->color_info = wp_image_description_v1_get_information(desc);
	if (p->color_info)
		wp_image_description_info_v1_add_listener(p->color_info,
												  &info_listener, a);
}

static const struct wp_image_description_v1_listener desc_listener = {
	.failed = desc_failed,
	.ready  = desc_ready,
};

/* The newest question is the one that counts: one under way is dropped, and
 * the events of its objects with it. */
static void ask(App *a)
{
	struct BackendState *p = a->backend_state;
	ask_drop(p);
	light_unknown(&p->color_said);
	p->color_desc =
		p->host->color_parametric
			? wp_color_management_surface_feedback_v1_get_preferred_parametric(
				  p->color_feedback)
			: wp_color_management_surface_feedback_v1_get_preferred(
				  p->color_feedback);
	if (p->color_desc)
		wp_image_description_v1_add_listener(p->color_desc, &desc_listener, a);
}

/* The window went to another output, or HDR or the white was switched on the
 * one it is on. */
static void
preferred_changed(void *data,
				  struct wp_color_management_surface_feedback_v1 *feedback,
				  uint32_t identity)
{
	(void)feedback;
	(void)identity;
	ask(data);
}

static const struct wp_color_management_surface_feedback_v1_listener
	feedback_listener = {
		.preferred_changed = preferred_changed,
	};

/* ---- the manager --------------------------------------------------------- */

static void manager_named(void *data, struct wp_color_manager_v1 *m,
						  uint32_t what)
{
	(void)data;
	(void)m;
	(void)what;
}

static void manager_feature(void *data, struct wp_color_manager_v1 *m,
							uint32_t feature)
{
	(void)m;
	struct BackendHostState *hs = data;
	if (feature == WP_COLOR_MANAGER_V1_FEATURE_PARAMETRIC)
		hs->color_parametric = true;
}

static void manager_done(void *data, struct wp_color_manager_v1 *m)
{
	(void)data;
	(void)m;
}

static const struct wp_color_manager_v1_listener manager_listener = {
	.supported_intent          = manager_named,
	.supported_feature         = manager_feature,
	.supported_tf_named        = manager_named,
	.supported_primaries_named = manager_named,
	.done                      = manager_done,
};

/* ---- what the backend calls ---------------------------------------------- */

void wl_color_manager_listen(struct BackendHostState *hs)
{
	if (hs->color_manager)
		wp_color_manager_v1_add_listener(hs->color_manager, &manager_listener,
										 hs);
}

/* On the window's own surface, which it keeps, and not on the frames', which
 * a move between GPUs replaces: both are on the same outputs. */
void wl_output_hdr_open(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->host->color_manager)
		return;
	p->color_feedback = wp_color_manager_v1_get_surface_feedback(
		p->host->color_manager, p->surface);
	if (!p->color_feedback)
		return;
	wp_color_management_surface_feedback_v1_add_listener(
		p->color_feedback, &feedback_listener, a);
	ask(a);
}

/* The first answer before the first frame, so a program that opens in HDR
 * tone-maps for its output from the start. */
void wl_output_hdr_settle(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->color_feedback)
		return;
	for (int i = 0; i < OPEN_ROUNDTRIPS && !p->color_answered; i++)
		if (wl_display_roundtrip(p->host->display) < 0)
			return;
}

void wl_output_hdr_close(struct BackendState *p)
{
	ask_drop(p);
	if (p->color_feedback)
		wp_color_management_surface_feedback_v1_destroy(p->color_feedback);
	p->color_feedback = NULL;
}
