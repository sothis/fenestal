/*
 * SPDX-License-Identifier: CC0-1.0
 *
 * Written in 2026 by Janos Sonntag and dedicated to the public domain.
 *
 * A scene whose setup takes seconds, done off the render thread while the
 * window says so. The work here is a table baked on the CPU, standing in
 * for what a real scene waits on: the driver compiling its pipelines the
 * first time, with no cache to take them from. A Vulkan scene reads the
 * device and every target's layout in on_gpu_created, hands them to the
 * job, and the job calls vkCreateGraphicsPipelines for each -- the same
 * shape (demos/ and nachhall's scenes).
 *
 * Shows: fnl_scene_prepare fnl_scene_prepare_progress fnl_scene_preparing
 */

#include <fenestal/fenestal.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROWS 1024
#define COLS 1024
#define OCTAVES 48

typedef struct {
	float *table; /* ROWS x COLS, the job's until it returns */
	float  sum;   /* what the scene shows of it */
	bool   ready;
} Scene;

/* On the library's thread. Nothing here may touch what on_record or
 * on_overlay read until it returns, and nothing reads it until then: the
 * library calls neither scene callback meanwhile but on_overlay, which
 * reads `ready`, written last, through fnl_scene_preparing() first. */
static const char *bake(void *ud, FnlApp *app)
{
	Scene *s = ud;
	float *t = malloc(sizeof *t * ROWS * COLS);
	if (!t)
		return "no memory for the table";
	float sum = 0.0f;
	for (int r = 0; r < ROWS; r++) {
		for (int c = 0; c < COLS; c++) {
			float v = 0.0f;
			for (int k = 1; k <= OCTAVES; k++)
				v += sinf(0.013f * (float)(c * k) + 0.007f * (float)(r + k)) /
					 (float)k;
			t[r * COLS + c] = v;
			sum += v;
		}
		/* The bar, and the library's word to stop: the window closing or
		 * the device going, either of which waits for this to return. */
		if (!fnl_scene_prepare_progress(app, (float)(r + 1) / ROWS)) {
			free(t);
			return NULL;
		}
	}
	s->table = t;
	s->sum   = sum;
	s->ready = true;
	return NULL;
}

/* Built afresh with each device, so baked with each: a real scene's
 * pipelines are the device's. */
static void on_gpu_created(void *ud, FnlApp *app)
{
	Scene *s = ud;
	if (!fnl_scene_prepare(app, bake, s, "Baking the table"))
		fnl_scene_failed(app, "a preparation was already running");
}

/* After the job has been waited for, so the table is the scene's again. */
static void on_gpu_lost(void *ud, FnlApp *app)
{
	(void)app;
	Scene *s = ud;
	free(s->table);
	s->table = NULL;
	s->ready = false;
}

/* Not called until the job has returned: the scene can count on what it
 * made. A renderer's commands would be recorded here; this one has none,
 * so any renderer the build has will draw it. */
static void on_record(void *ud, FnlApp *app, const FnlFrame *frame)
{
	(void)ud;
	(void)app;
	(void)frame;
}

static void on_overlay(void *ud, FnlApp *app, const FnlFrame *frame)
{
	(void)frame;
	Scene *s = ud;
	FnlEvent ev;
	while (fnl_poll_event(app, &ev))
		;
	/* Called while the job runs too, over the library's panel: what is
	 * drawn here must not read what the job is writing. */
	if (fnl_scene_preparing(app) || !s->ready)
		return;
	char line[96];
	snprintf(line, sizeof line, "baked: %d x %d, sum %.3f", ROWS, COLS,
			 (double)s->sum);
	const FnlColor ink = { 0.9f, 0.9f, 0.9f, 1.0f };
	fnl_overlay_text(app, 16, 48, FNL_TEXT_BODY, ink, line);
}

int main(void)
{
	FnlInitDesc desc;
	memset(&desc, 0, sizeof desc);
	desc.size           = sizeof desc;
	desc.header_version = FNL_VERSION;
	desc.title          = "prepare";
	desc.renderers      = FNL_RENDERERS_ANY;

	FnlApp *app;
	if (fnl_init(&desc, &app) < 0)
		return 1;
	Scene s;
	memset(&s, 0, sizeof s);
	FnlCallbacks cb;
	memset(&cb, 0, sizeof cb);
	cb.size           = sizeof cb;
	cb.ud             = &s;
	cb.on_gpu_created = on_gpu_created;
	cb.on_gpu_lost    = on_gpu_lost;
	cb.on_record      = on_record;
	cb.on_overlay     = on_overlay;
	const FnlResult rc = fnl_run(app, &cb);
	fnl_shutdown(app);
	return rc < 0;
}
