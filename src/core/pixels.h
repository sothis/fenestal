/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The pixel scene (fenestal.h *the pixel scene*) as the renderers see it:
 * the newest picture, where it goes in the scene, the push block and the
 * buffer region shaders/pixels.frag reads, and the CPU's make of the same
 * picture for a target filled by a copy. src/core/pixels.c has the rest.
 *
 * A picture crosses threads by three frames: the program's thread copies
 * into the spare one under the presenters' lock and swaps it with the
 * pending one under a short lock; the render thread swaps the pending one
 * with its own under that short lock, and then reads its own with no lock
 * at all. Neither thread ever waits for the other's copy.
 *
 * Each renderer draws it with the library's own covering triangle
 * (shaders/fullscreen.vert) and shaders/pixels.frag, from a buffer region
 * of each recording slot's own: a slot is recorded only once every
 * submission that recorded it before has finished, so its region -- and
 * its buffer, made again where a larger picture wants more -- is never
 * written while it is read.
 */

#ifndef FNL_PIXELS_H
#define FNL_PIXELS_H

/* Included from app.h, which has App and FnlFrame by this point. */

/* A rectangle of scene pixels. */
typedef struct {
	int x, y, w, h;
} PixRect;

/* One picture, as the program handed it over: rows packed, `w` pixels of
 * the format's bytes each. */
typedef struct PixFrame {
	int w, h;
	FnlPictureFormat fmt;
	/* Bumped by every picture handed over: a slot whose region holds this
	 * serial holds this picture. */
	uint32_t serial;
	uint8_t *data;
	size_t cap;
	/* Linear light, alpha 1. For FNL_PIXELS_RGBA8 the sRGB decode of each
	 * byte value, in .x: the shader looks the three channels up there. */
	float pal[256][4];
	uint64_t pal_hash;
	/* A hash of each row, for what changed between two pictures. */
	uint64_t *rows;
	size_t rows_cap;
} PixFrame;

/* shaders/pixels.frag's push block. */
typedef struct {
	float scene_px[2];
	float pic_origin[2];
	float pic_size[2];
	float src_size[2];
	float sdr_scale;
	uint32_t encode; /* 1: the target stores values as given */
	uint32_t format; /* FnlPictureFormat */
	uint32_t filter; /* FnlPictureFilter */
} PixPush;
_Static_assert(sizeof(PixPush) == 48, "PixPush is shaders/pixels.frag's");
_Static_assert(offsetof(PixPush, sdr_scale) == 32,
			   "PixPush is shaders/pixels.frag's");

/* The region's palette, before the pixels: vec4[256]. */
#define PIX_PAL_BYTES ((size_t)256 * 4 * sizeof(float))

/* What a slot's buffer region was last made from, for a target filled by a
 * copy (pixels_soft_draw()), or what was last reported (pixels_changes()).
 * Zeroed is invalid. */
typedef struct {
	bool valid;
	int scene_w, scene_h;
	PixRect pic;
	bool bgra;
	FnlPictureFilter filter;
	FnlPictureFormat fmt;
	int src_w, src_h;
	uint64_t pal_hash;
	uint64_t *rows;
	size_t rows_cap;
} PixSoftSlot;

/* fnl_init() and fnl_window_create() for a window with a pixel scene, and
 * its teardown. False where memory runs out. */
FNL_MUST_USE bool pixels_open(App *a);
void pixels_close(App *a);

/* The device pair, wrapped round the caller's: the renderer's pixel scene
 * made before on_gpu_created and let go after on_gpu_lost, on the thread
 * that delivers them. Nothing where the window has no pixel scene. */
void pixels_gpu_created(App *a);
void pixels_gpu_lost(App *a);
/* Whether the renderer's objects for it are made: what app_teardown() asks
 * before the device goes, for a run that never delivered its last loss. */
bool pixels_gpu_live(const App *a);

/* Whether the window has a scene to record -- the caller's on_record, the
 * pixels, or both -- and the recording of it, which each renderer makes
 * where it would call on_record: the caller's first, then the picture. */
bool app_has_scene(const App *a);
void app_scene_record(App *a, const FnlFrame *f);
/* Whether this thread is inside that call for `a`'s on_record. */
bool app_in_scene_record(const App *a);
/* The scene's motion for the resolve of the frame recorded last, in pixels
 * of the base image: what on_record set, or the draw state's where it set
 * none. The render thread's, after app_scene_record(). */
void app_scene_motion(App *a, const FnlDrawState *ds, float *x, float *y);

/* The picture the next recording draws: the newest handed over, or NULL
 * before any. Render thread; valid until the next call. */
const PixFrame *pixels_take(App *a);

/* Where the picture goes in a scene `w` by `h`, noted for fnl_pixels_at().
 * Render thread. */
PixRect pixels_place(App *a, int w, int h, const PixFrame *f);

FnlPictureFilter pixels_filter(const App *a);

/* This frame's push block, the picture placed. `target_linear` is a target
 * that encodes sRGB itself, or holds linear light as HDR's float does. */
PixPush pixels_push(App *a, const FnlFrame *f, const PixFrame *pf,
					bool target_linear);

/* The bytes a slot's region needs for `f`. */
size_t pixels_region_bytes(const PixFrame *f);

/* What a slot's region holds, so that a picture written into it writes only
 * what changed since. Zeroed holds nothing; made to hold nothing again
 * where the region's memory is made again. */
typedef struct {
	bool have;
	uint32_t serial;
	int w, h;
	FnlPictureFormat fmt;
	uint64_t pal_hash;
	uint64_t *rows;
	size_t rows_cap;
} PixRegion;

/* A byte range of a region. */
typedef struct {
	size_t off, len;
} PixSpan;

/* A slot's region `dst`, pixels_region_bytes(f) long, brought to `f` from
 * what `r` says it holds: the palette where it changed and the rows from
 * the first that changed to the last, or all of it where the shape did or
 * the region held nothing. The ranges written go to `out`, their count
 * returned -- 0 where it held `f` already -- for a renderer that tells the
 * GPU of them or copies them on. Updates `r`. */
int pixels_region_update(void *dst, PixRegion *r, const PixFrame *f,
						 PixSpan out[2]);
void pixels_region_free(PixRegion *r);

/* For a target filled by a copy: `dst`, w by h pixels in rows of w, brought
 * to the picture as the frame's push block would draw it, the bytes as
 * B, G, R, A where `bgra`, else R, G, B, A. Only the rows the change since
 * `slot` reaches are made, and the rectangles made go to `out`, at most
 * `max` (the last widened to take in the rest). The count, 0 where nothing
 * changed, -1 where memory ran out (the slot then invalid and `dst` as it
 * was). Updates `slot`. */
int pixels_soft_draw(App *a, PixSoftSlot *slot, uint32_t *dst, int w, int h,
					 bool bgra, const PixFrame *f, PixRect *out, int max);
/* The rectangles pixels_soft_draw() would make against `was`, making none,
 * using the placement and filter drawn, allowing for shader rounding. */
int pixels_changes(App *a, PixSoftSlot *was, int w, int h, const PixFrame *f,
				   PixRect pic, FnlPictureFilter filter, bool shader,
				   PixRect *out, int max);
void pixels_slot_free(PixSoftSlot *s);

#endif /* FNL_PIXELS_H */
