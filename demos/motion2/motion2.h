/*
 * SPDX-License-Identifier: CC0-1.0
 *
 * Written in 2026 by Janos Sonntag and dedicated to the public domain.
 *
 * What motion2's files share. main.c is the program -- the clock and the
 * overlay -- and names no graphics API; each scene file is the device's
 * half for one API: scene_d3d12.c and scene_vulkan.c. F5's metrics panel
 * is the library's.
 */

#ifndef MOTION2_H
#define MOTION2_H

#include <fenestal/fenestal.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* What the cube's draw is given. cube.vert declares the same block; the
 * asserts are what stop the two drifting apart. */
typedef struct {
	float    mvp[16];
	float    light[4];       /* xyz: towards the light, in the cube's own space;
	                          w: the target's SDR white (sdr_scale) */
	uint32_t srgb;           /* the scene fills it in: it knows the target */
	/* Past the shaders' block, which HLSL rounds up to a whole register:
	 * Direct3D 12's root constants cover all 96 bytes of its cbuffer, and
	 * Vulkan's push range may be longer than the block. Zeroed. */
	uint32_t pad[3];
} CubePush;

_Static_assert(sizeof(CubePush) == 96, "CubePush must cover cube.vert");
_Static_assert(offsetof(CubePush, light) == 64, "CubePush layout drifted");
_Static_assert(offsetof(CubePush, srgb) == 80, "CubePush layout drifted");

/* ---- scene_d3d12.c ------------------------------------------------------- */

void scene_d3d12_on_gpu_created(void *ud, FnlApp *app);
void scene_d3d12_on_gpu_lost(void *ud, FnlApp *app);
/* From on_record: the cube, once, into the frame's scene. */
void scene_d3d12_draw(FnlApp *app, const FnlFrame *f, CubePush *push);

/* ---- scene_vulkan.c ------------------------------------------------------ */

void scene_vulkan_on_gpu_created(void *ud, FnlApp *app);
void scene_vulkan_on_gpu_lost(void *ud, FnlApp *app);
/* From on_record: the cube, once, into the frame's scene pass. */
void scene_vulkan_draw(FnlApp *app, const FnlFrame *f, CubePush *push);

#endif /* MOTION2_H */
