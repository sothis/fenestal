/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The testbed, as a Fenestal client: the command line, the licence text, and
 * the calls that open a window and run it. It includes exactly one header of
 * Fenestal's, and that header pulls in neither a window system nor a graphics
 * API -- which is why this file is separate from the drawing.
 *
 * Everything on screen but the titlebar is this program's, in the files
 * beside this one: the test pattern in scene_vulkan.c, and again in
 * scene_d3d12.c and scene_metal.m for the other renderers; the
 * keybindings panel, the status readout and the crosshair in overlay.c; and
 * a replacement titlebar, drawn only with --custom-titlebar, in
 * titlebar_custom.c. The library's own titlebar -- window buttons,
 * checkboxes, size drop-down -- it draws itself.
 */

#include <fenestal/fenestal.h>

/* The scenes' callbacks and the testbed's own drawing. The header names no
 * graphics API's types, so this file learns which renderer draws only from
 * fnl_renderer(), at run time. */
#include "testbed.h"
#include "fenestal-icon.h" /* docs/brand/icon/c, made by tools/mkbrand.c */
#include "bench.h"

#include <errno.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <time.h>   /* nanosleep, for --fps's pacing */
#endif

#ifdef _WIN32
/* The one Windows header this file includes, for use_parent_console(). */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

/* Set by --text-input: text entry on from the first frame, so that a harness
 * can type at this program and read back what the layout made of it. */
static bool text_input;
/* --cursor-image: the pointer as a picture the program draws, set once at
 * startup through fnl_set_cursor_image(). */
static bool cursor_image;
/* The ring, 24 points across at the window's scale so that it is drawn
 * pixel for pixel, its edges covered by distance rather than stepped: an
 * amber ring with a dark rim, which reads on a light scene and a dark one,
 * and a dot at the centre, which is the hotspot. Where the backend shows no
 * image the crosshair is the shape, so the two read alike. */
static void cursor_image_set(FnlApp *app)
{
	int s120 = fnl_scale120(app);
	if (s120 < 120)
		s120 = 120;
	int n = (24 * s120 + 60) / 120;
	if (n > FNL_CURSOR_IMAGE_MAX)
		n = FNL_CURSOR_IMAGE_MAX;
	uint8_t *px = calloc((size_t)n * (size_t)n, 4);
	if (!px)
		return;
	const float k = (float)s120 / 120.0f; /* pixels a point */
	const float c = (float)n * 0.5f, r = (float)n * 0.5f - 2.5f * k;
	for (int y = 0; y < n; y++) {
		for (int x = 0; x < n; x++) {
			const float dx = (float)x + 0.5f - c, dy = (float)y + 0.5f - c;
			const float d  = sqrtf(dx * dx + dy * dy);
			/* Coverage of the rim (3 points wide), of the ring inside it
			 * (1.5 points) and of the dot (2 points across). */
			const float rim  = fminf(fmaxf(1.5f * k + 0.5f - fabsf(d - r),
										   0.0f), 1.0f);
			const float ring = fminf(fmaxf(0.75f * k + 0.5f - fabsf(d - r),
										   0.0f), 1.0f);
			const float dot  = fminf(fmaxf(k + 0.5f - d, 0.0f), 1.0f);
			const float lit  = fmaxf(ring, dot);
			const float a    = fmaxf(rim, fminf(lit + 0.5f * dot, 1.0f));
			uint8_t *o       = px + ((size_t)y * (size_t)n + (size_t)x) * 4u;
			/* Amber over the dark rim, by coverage; straight alpha. */
			o[0] = (uint8_t)(16.0f + lit * (242.0f - 16.0f) + 0.5f);
			o[1] = (uint8_t)(22.0f + lit * (169.0f - 22.0f) + 0.5f);
			o[2] = (uint8_t)(34.0f + lit * (59.0f - 34.0f) + 0.5f);
			o[3] = (uint8_t)(a * 255.0f + 0.5f);
		}
	}
	fnl_set_cursor(app, FNL_CURSOR_CROSSHAIR);
	const bool shown =
		fnl_set_cursor_image(app, px, n, n, n / 2, n / 2, s120);
	free(px);
	fprintf(stderr, "cursor image: %s\n", shown ? "shown" : "the shape");
}

/* The brand kit's app icon, every size the kit's header has, as the
 * program's: the window server's and the library's titlebar's. The header
 * keeps them as runs of one pixel; each is spelt out here into the bytes
 * fnl_set_icon() takes, which it copies, so they go again on return. */
static void program_icon_set(FnlApp *app)
{
	enum { N = sizeof FENESTAL_ICON / sizeof FENESTAL_ICON[0] };
	FnlIconImage set[N];
	int n = 0;
	for (int i = 0; i < N && n < FNL_ICON_IMAGES_MAX; i++) {
		const int s    = FENESTAL_ICON[i].size;
		uint8_t *px    = calloc((size_t)s * (size_t)s, 4u);
		size_t at      = 0;
		const size_t m = (size_t)s * (size_t)s;
		if (!px)
			break;
		for (int r = 0; r < FENESTAL_ICON[i].runs; r++) {
			const uint32_t v = FENESTAL_ICON[i].run[r][1];
			for (uint32_t k = 0; k < FENESTAL_ICON[i].run[r][0] && at < m;
				 k++) {
				uint8_t *o = px + at++ * 4u;
				o[0]       = (uint8_t)(v >> 16);
				o[1]       = (uint8_t)(v >> 8);
				o[2]       = (uint8_t)v;
				o[3]       = (uint8_t)(v >> 24);
			}
		}
		set[n++] = (FnlIconImage){ px, s, s };
	}
	if (!fnl_set_icon(app, set, n))
		fprintf(stderr, "icon: not taken\n");
	for (int i = 0; i < n; i++)
		free((void *)set[i].rgba);
}

/* --transition=MS, in milliseconds; -1 leaves the library's own. */
static int trans_ms = -1;
/* --freeze: the scene drawn at a fixed clock while the library's own clock
 * runs, so a temporal accumulation's jitter still advances and gathers while
 * the picture holds one pose -- the only way MSAA, MLAA and TAAU frame the
 * same star to compare. Read by testbed_scene_time(). */
static bool g_freeze;
static float g_freeze_t = 0.6f; /* a pose with the wedges off the axes */
/* --fps=N: hold the window to N presents a second by sleeping out the rest of
 * each frame's budget, so a scene that would draw every refresh moves further
 * between frames -- what "30 sizes a second" means to a temporal accumulation,
 * whose clamp sees twice the displacement at 30 that it does at 60. 0 is the
 * display's own rate, the default. */
static int g_fps;
/* --supersample=N: fnl_set_supersample()'s linear percent at startup, 100
 * off, so one binary draws 150% or 200% for a capture or a frame-time
 * comparison (DESIGN *Supersampling*). */
static int g_ss = 100;
/* Each window's render thread paces its own window: one deadline shared by
 * two windows would present at N a second between them. */
static TESTBED_TLS double g_fps_next;
/* The windows beside the first on this host: the second, opened by
 * --second-window or by F10, or one on every output the first can be moved
 * to, by --every-output, which follows the outputs as they come. F10 hides
 * them all and shows them again. Each draws a picture of its own -- its own
 * scene, its part of the first's canvas, or a mirror -- and F12 cycles the
 * three (testbed_scene_view() says what each draws). A window's own close
 * button hides that one: an additional window closed is one hidden, and F10
 * shows it again. The keys and the closes arrive on the render threads and
 * window creation and shutdown are the main thread's, so they only record
 * what was asked for in g_extras_want, and the run's loop below creates or
 * destroys the windows on its own thread. */
#define EXTRA_MAX 7          /* windows beside the first */
static bool g_second_window; /* --second-window: open one at startup */
static bool g_every_output;  /* --every-output: one on every output */
/* The window settings the other windows wear too, held from the options as
 * they are parsed: the first window's descriptor has them; the others' are
 * made later, without it. */
static uint32_t g_no_titlebar_controls;
static bool     g_frame_times;
/* Each window's app, the main thread's own, NULL in a slot holding none;
 * the output --every-output opened it for, which counts as taken while a
 * move there is still to be spent (output_held()); and whether it has been
 * asked to close, to be freed on the turn after (extra_hide()). Slot 0 is
 * the one --second-window and F10 open, "Second window" by its title, as a
 * harness names it. */
static FnlApp *g_extra[EXTRA_MAX];
static char    g_extra_for[EXTRA_MAX][64];
static bool    g_extra_hiding[EXTRA_MAX];

/* What the keys have asked the loop for: -1 leave the windows as they are,
 * 0 hide them, 1 show them. Written from a key on a render thread and spent
 * on the main thread, so atomic; a press either way lands once. */
static _Atomic int g_extras_want = -1;
/* How many are shown, and each slot's app and whether it is shown, read by
 * every window's view (which the render threads compute) and written by the
 * loop that opens and closes them: a scene on a render thread tells a joined
 * picture from a window that is alone by them, and which window it is by
 * the app (window_slot()). g_extra is the main thread's own handle to the
 * same apps and is written only there. An app stays in g_extra_atomic until
 * it is freed, so a window that is closing is still told from the first. */
static _Atomic int g_extras_open;
static _Atomic(FnlApp *) g_extra_atomic[EXTRA_MAX];
static _Atomic bool g_extra_shown[EXTRA_MAX];

/* Which window `app` is: 0 the first, 1 + its slot for one beside it. Asked
 * of the atomics, so from any window's render thread. */
static int window_slot(const FnlApp *app)
{
	for (int k = 0; k < EXTRA_MAX; k++)
		if (app == atomic_load(&g_extra_atomic[k]))
			return k + 1;
	return 0;
}
/* How the second window is to draw, as F12 cycles it: its own scene -- the
 * scene shader's other picture -- joined to the first's canvas, or a mirror of
 * it. Read by every window's scene_*.c through testbed_scene_view(); written
 * by the key and by nothing else. Its own is where it starts, so a window
 * opened beside the first shows different content rather than a copy of the
 * first's picture. */
static _Atomic int g_view_mode = TESTBED_VIEW_OWN;
/* --view=own-pattern: under OWN the windows beside the first draw the test
 * pattern on their own canvas and clock rather than the cube, so a mode
 * walk reads the same picture in every window without a mirror's shared
 * clock. */
static _Atomic bool g_own_pattern;
/* F12's view, as a generation both windows catch up with: the key may be
 * taken by either window's render thread, and the run's loop -- the main
 * thread, which owns both apps -- is what calls fnl_invalidate(), since
 * another window's app may be freed while a render thread is inside it. */
static _Atomic unsigned g_view_gen;
static unsigned g_view_seen; /* the main thread's own */

/* A JOIN lays the pattern on a canvas as wide as the first window times the
 * windows shown, each showing the part at its place left to right -- the
 * first, then the others by slot -- so a seam falls at each multiple of the
 * first window's own width: the star sits on the first seam and the sweep
 * crosses them, which is what tells a joined picture from mirrors. The first
 * window publishes its scene size for the others to place themselves against;
 * one frame stale during a resize, and windows of other sizes than the
 * first's overlap or leave a gap at their seams, which a testbed does not
 * care about. */
static _Atomic int g_join_w, g_join_h;

/* The --bench* arguments, in order, for bench.c; and the first option given
 * beside them that a benchmark row sets instead, which is refused: a record
 * names every option it ran under, and one set behind its back would not
 * be. */
static char **bench_args;
static int bench_count;
static const char *bench_clash;

/* ---- one scene per renderer ----------------------------------------------
 *
 * The build compiles a scene file for each renderer the library has and says
 * so by SCENE_HAS_<API>; the mask made from this table tells fnl_init() which
 * it may choose, and fnl_renderer() which it did. Chosen again at every
 * on_gpu_created, the first moment the answer is known. Only the render
 * thread, or fnl_run()'s before it, is ever inside these, never two at
 * once, so the choice needs no lock. */
typedef struct {
	FnlRenderer renderer;
	void (*on_gpu_created)(void *ud, FnlApp *app);
	void (*on_gpu_lost)(void *ud, FnlApp *app);
	void (*on_record)(void *ud, FnlApp *app, const FnlFrame *frame);
} Scene;

#if !defined(SCENE_HAS_VULKAN) && !defined(SCENE_HAS_D3D12) &&                 \
	!defined(SCENE_HAS_METAL)
#error "no scene: the build defines SCENE_HAS_<API> for each one it compiles"
#endif

static const Scene SCENES[] = {
#ifdef SCENE_HAS_VULKAN
	{ FNL_RENDERER_VULKAN, scene_vulkan_on_gpu_created,
	  scene_vulkan_on_gpu_lost, scene_vulkan_on_record },
#endif
#ifdef SCENE_HAS_D3D12
	{ FNL_RENDERER_D3D12, scene_d3d12_on_gpu_created, scene_d3d12_on_gpu_lost,
	  scene_d3d12_on_record },
#endif
#ifdef SCENE_HAS_METAL
	{ FNL_RENDERER_METAL, scene_metal_on_gpu_created, scene_metal_on_gpu_lost,
	  scene_metal_on_record },
#endif
};
#define SCENE_COUNT (sizeof SCENES / sizeof SCENES[0])

/* The one drawing, or NULL. Atomic: a window's on_gpu_created writes it on
 * the thread that starts that window -- fnl_start() when the run begins, the
 * pump's turn for one opened later -- while every other window's render
 * thread reads it in its own on_record. */
static _Atomic(const Scene *) scene;

static uint32_t scene_renderers(void)
{
	uint32_t renderers = 0;
	for (size_t i = 0; i < SCENE_COUNT; i++)
		renderers |= FNL_RENDERER_BIT(SCENES[i].renderer);
	return renderers;
}

static void scene_on_gpu_created(void *ud, FnlApp *app)
{
	const FnlRenderer r = fnl_renderer(app);
	const Scene *s      = NULL;
	for (size_t i = 0; i < SCENE_COUNT; i++)
		if (SCENES[i].renderer == r)
			s = &SCENES[i];
	atomic_store(&scene, s);
	if (s)
		s->on_gpu_created(ud, app);
	else
		fprintf(stderr, "no scene for %s; none will be drawn\n",
				fnl_renderer_name(app));
}

static void scene_on_gpu_lost(void *ud, FnlApp *app)
{
	const Scene *s = atomic_load(&scene);
	if (s)
		s->on_gpu_lost(ud, app);
}

static void scene_on_record(void *ud, FnlApp *app, const FnlFrame *f)
{
	const Scene *s = atomic_load(&scene);
	if (s)
		s->on_record(ud, app, f);
}

float testbed_scene_time(const FnlFrame *frame)
{
	return g_freeze ? g_freeze_t : frame->scene_time;
}

/* The first window publishes the scene size a join is measured against, once
 * a frame, so each other window's part starts where the one before it ends.
 * Written only by the first window's own frame -- no other overwrites it --
 * and read by every window's view. */
static void join_publish(FnlApp *app, const FnlFrame *frame)
{
	if (window_slot(app) == 0) {
		atomic_store(&g_join_w, frame->scene_w_px);
		atomic_store(&g_join_h, frame->scene_h_px);
	}
}

void testbed_scene_view(FnlApp *app, const FnlFrame *frame,
						TestbedViewSpec *v)
{
	memset(v, 0, sizeof *v);
	const TestbedView kind = (TestbedView)atomic_load(&g_view_mode);
	/* The windows beside the first are the ones these kinds are about; the
	 * first is a plain mirror of the pattern whatever they draw, unless the
	 * kind is JOIN, where every window shows its part of one canvas. That is
	 * what lets one key make the three kinds visible: F12 says how the others
	 * draw, and the first follows only for a join. Asked of the atomics
	 * rather than g_extra, which this runs beside: a render thread, where
	 * g_extra is not its own. */
	const int slot = window_slot(app);

	v->kind    = kind;
	v->size[0] = (float)frame->scene_w_px;
	v->size[1] = (float)frame->scene_h_px;
	v->tint[0] = v->tint[1] = v->tint[2] = v->tint[3] = 1.0f;

	switch (kind) {
	case TESTBED_VIEW_JOIN: {
		/* One canvas as many first-windows wide as there are windows
		 * shown: the first window shows its left part and each other the
		 * part at its place, so the seams fall at the first window's own
		 * width and the star sits on the first. A lone first window -- no
		 * other shown, or its size not yet published -- shows the whole of
		 * a canvas the width of one window, which is the pattern as a
		 * mirror. A window closing counts no more, and draws its frames
		 * until it goes as the first's left part. */
		int place = 0, shown = 1;
		for (int k = 0; k < EXTRA_MAX; k++)
			if (atomic_load(&g_extra_shown[k])) {
				shown++;
				if (k + 1 <= slot)
					place++;
			}
		if (slot && !atomic_load(&g_extra_shown[slot - 1]))
			place = 0;
		const int w1   = atomic_load(&g_join_w);
		const int hh   = atomic_load(&g_join_h);
		const float cw = w1 > 0 ? (float)w1 : v->size[0];
		v->canvas[0]   = cw * (float)shown;
		v->canvas[1]   = hh > 0 ? (float)hh : v->size[1];
		v->origin[0]   = cw * (float)place;
		break;
	}
	case TESTBED_VIEW_OWN:
		/* A window's own canvas is its own size, so no part of it is
		 * another's; every window beside the first additionally draws the
		 * scene shader's other scene -- content of its own, not this pattern
		 * at all -- so what the first and the others show is told apart
		 * without the title. Each draws it with its own render thread, device
		 * state and clock. The first keeps the pattern's own colours and
		 * clock, so a mirror of the first is exactly what the testbed drew
		 * before this was a choice. */
		v->canvas[0] = v->size[0];
		v->canvas[1] = v->size[1];
		if (slot && !atomic_load(&g_own_pattern))
			v->content = 1u;
		break;
	case TESTBED_VIEW_MIRROR:
	default:
		v->kind      = TESTBED_VIEW_MIRROR;
		v->canvas[0] = v->size[0];
		v->canvas[1] = v->size[1];
		break;
	}
}

/* How the first window draws under the current kind, for the status readout:
 * a joined first window is a part of one picture and says so. */
const char *testbed_view_name(void)
{
	switch ((TestbedView)atomic_load(&g_view_mode)) {
	case TESTBED_VIEW_JOIN: return "join";
	case TESTBED_VIEW_OWN: return "own";
	case TESTBED_VIEW_MIRROR:
	default: return "mirror";
	}
}

static void print_licence(void)
{
	puts("The overlay is drawn with Fenestal Glyphs Sans and Mono, glyph");
	puts("coverage baked from Ubuntu Sans and Ubuntu Sans Mono. That baked");
	puts("data is a renamed Modified Version of the font software below, and");
	puts("travels under the same licence. The rest of this program is not");
	puts("covered by it: it is Fenestal's, under the MIT licence, with the");
	puts("other notices in LICENSE and THIRD_PARTY_NOTICES.md.");
	puts("");
	fputs(fnl_font_notice(), stdout);
	puts("");
	fputs(fnl_font_licence(), stdout);
}

static void usage(FILE *f, const char *prog)
{
	fprintf(
		f,
		"usage: %s [options]\n"
		"\n"
		"Late latching holds a frame's state until most of the display period\n"
		"it will sit through has already passed, so what reaches the screen "
		"is\n"
		"that much newer (see DESIGN.md). It is on by default and costs\n"
		"nothing measurable; the first two turn it down or off.\n"
		"\n"
		"  --no-late-latch    sample each frame's state at the top of its\n"
		"                     turn, with no delay before it\n"
		"  --late-latch=<ms>  hold the delay at <ms> instead of sizing it\n"
		"                     per frame from what the last one had spare\n"
		"\n"
		"  --scale=<n>        run at surface scale <n> (1 to 8) instead of\n"
		"                     the one the compositor asks for -- a way to see\n"
		"                     the client at a density this desktop does not\n"
		"                     have. The window keeps the size it would have\n"
		"                     had; the buffer behind it grows by <n>, so a\n"
		"                     high scale costs proportionally more memory --\n"
		"                     and is cut back to whatever the device will\n"
		"                     allocate, which the status line then reports.\n"
		"                     Without wp_viewporter a fraction rounds up, as\n"
		"                     it must for an integer buffer scale.\n"
		"\n"
		"  --colour=<space>   present in <space>: srgb (the default), linear\n"
		"                     (an extended-linear HDR output, where the\n"
		"                     system maps linear light itself) or pq (BT.2020\n"
		"                     and ST 2084, which an HDR monitor shows where\n"
		"                     the desktop offers it). A request: a window\n"
		"                     whose output has none of it presents SDR and\n"
		"                     the status line says so. FNL_COLOR names one\n"
		"                     as well, and that one is taken or fails.\n"
		"\n"
		"  --gpu=<n>          run on device <n> instead of the automatic\n"
		"                     choice, one-based over the devices that can\n"
		"                     present to this window in the order the driver\n"
		"                     enumerates them -- which is not the order the\n"
		"                     automatic choice ranks them in, so 1 need not\n"
		"                     be the device it would have picked. The library\n"
		"                     logs one line per device at startup with the\n"
		"                     number to pass; the status readout names what\n"
		"                     was actually got. On a hybrid laptop the\n"
		"                     fastest GPU and the one wired to the display\n"
		"                     are different devices, and which one a window\n"
		"                     presents from is worth measuring both ways.\n"
		"  --gpu=<name>       the same by any part of the device's name,\n"
		"                     letter case aside: --gpu=intel. The number is\n"
		"                     not one device across programs on such a\n"
		"                     laptop; the name is. FNL_GPU in the\n"
		"                     environment is read the same way when the\n"
		"                     option is not given.\n"
		"  --app-id=<id>      the program's identity to the desktop, as\n"
		"                     FnlInitDesc::app_id: Wayland's app id, X11's\n"
		"                     WM_CLASS instance, Win32's AppUserModelID.\n"
		"  --app-name=<name>  the name to show, as ::app_name (X11's WM_CLASS\n"
		"                     class, Vulkan's application name).\n"
		"  --layout=<spec>    on KMS, type through this layout instead of\n"
		"                     the console's (/etc/default/keyboard or\n"
		"                     /etc/vconsole.conf): <layout>[(<variant>)],\n"
		"                     more of them comma-separated for more\n"
		"                     groups, and XKB options after a space --\n"
		"                     --layout=de(nodeadkeys), or\n"
		"                     --layout='de,us caps:none'. Read by the KMS\n"
		"                     backend alone: under a window server the\n"
		"                     layout is the session's, as it should be.\n"
		"                     FNL_KMS_LAYOUT in the environment is the\n"
		"                     same.\n"
		"  --aspect=<how>     on KMS, what a mode of another shape than the\n"
		"                     panel's does: squeeze (the default) draws at\n"
		"                     the panel's shape and has the plane squeeze\n"
		"                     it into the mode, native leaves such modes\n"
		"                     out, stretch leaves the monitor to stretch\n"
		"                     them. FNL_KMS_ASPECT is the same.\n"
		"  --overscan=<how>   on KMS, what a TV timing an HDMI monitor\n"
		"                     overscans does: pc (the default) sets it at a\n"
		"                     computer's timing, drop leaves it out, keep\n"
		"                     sets it as it is. FNL_KMS_OVERSCAN is the\n"
		"                     same.\n"
		"  --rates=<which>    on KMS, which refreshes are offered: native\n"
		"                     (the default), the panel's own alone, or all\n"
		"                     the monitor lists. FNL_KMS_RATES is the same.\n"
		"  --gpu-driver=<d>   on KMS, offer a move of an NVIDIA GPU to its\n"
		"                     other kernel driver -- nouveau or NVIDIA's own\n"
		"                     -- with the window open: the GPU box lists\n"
		"                     it as \"<GPU>, on <driver>\". <d> nouveau or\n"
		"                     nvidia also binds that one before the first\n"
		"                     frame; \"switch\" leaves it as it is. Wants\n"
		"                     fenestal-gpu-driver installed, behind its\n"
		"                     socket or a sudoers rule (round --setup).\n"
		"                     FNL_GPU_DRIVER in\n"
		"                     the environment is the same.\n"
		"  --gpu-rank=<r>     the GPU box ranked by measured frame rate,\n"
		"                     kept in the user's cache, which orders the\n"
		"                     box and picks the GPU at start; measured\n"
		"                     only where it is asked for, here or by the\n"
		"                     box's last row.\n"
		"                     calibrate: measure now; keep: use it,\n"
		"                     never measure; order: order the box by it\n"
		"                     and start as without; off: use none.\n"
		"                     FNL_GPU_RANK in the environment is the same.\n"
		"\n"
		"  --custom-titlebar  draw the titlebar in this program instead of\n"
		"                     the library's, buttons included\n"
		"  --bare-titlebar    the library's bar with none of its own\n"
		"                     controls in it (FnlInitDesc::\n"
		"                     no_titlebar_controls): no checkboxes or\n"
		"                     drop-downs, while the drag, the double-click\n"
		"                     and the edges stay the library's\n"
		"\n"
		"  --echo-events      print every event the library delivers, one per\n"
		"                     line, on stderr, for driving this program from\n"
		"                     a test harness. The echo is the library's own\n"
		"                     (FnlInitDesc::echo_events); setting\n"
		"                     FNL_ECHO_EVENTS=1 in the environment does the\n"
		"                     same for any program built on it.\n"
		"\n"
		"  --second-window    open a second window on the same host and run\n"
		"                     it beside the first, drawing a picture of its\n"
		"                     own. F10 shows and hides it, and its close\n"
		"                     button hides it too; F12 cycles what it draws:\n"
		"                     its own scene, a joined part of one shared\n"
		"                     canvas, or a mirror of this window. A backend\n"
		"                     that does not route a second window refuses it,\n"
		"                     and F10 then says so and nothing opens.\n"
		"\n"
		"  --every-output     open a window on every output the first can be\n"
		"                     moved to, and on each plugged in later, each\n"
		"                     drawing a picture of its own and setting its\n"
		"                     own mode -- on KMS a window a monitor -- from\n"
		"                     its titlebar or its MCP port. F10 hides and\n"
		"                     shows them all; a window's close button hides\n"
		"                     that one until F10 shows them again.\n"
		"\n"
		"  --view=<v>         what the other windows draw from the start, as\n"
		"                     F12 cycles it: own (the default), join or\n"
		"                     mirror; own-pattern is own with the test\n"
		"                     pattern in place of the cube.\n"
		"\n"
		"  --footprint-log    print this process's CPU, RAM and VRAM -- the\n"
		"                     metrics panel's figures, but the CPU as a\n"
		"                     share of one core -- to stderr twice a\n"
		"                     second, \"footprint: ...\", for a harness that\n"
		"                     cannot read the screen. It asks for cost\n"
		"                     sampling, which counts the frames the panel\n"
		"                     draws at rest; --frame-cpu-log does not.\n"
		"  --frame-cpu-log    print the per-frame CPU figure\n"
		"                     (fnl_frame_cpu_ms()) to stderr twice a second,\n"
		"                     \"frame cpu: ...\", and nothing else -- the\n"
		"                     panel's own figures at rest.\n"
		"  --frame-stats-log  print the frame loop's totals and the rows they\n"
		"                     are made of, twice a second, \"frame stats:\n"
		"                     ...\", with the two figures the means are kept\n"
		"                     from; turns frame-stats counting on.\n"
		"  --reserve-log      print fnl_titlebar_reserve()'s answer for a\n"
		"                     caller's run, with the window's width, twice a\n"
		"                     second: \"reserve: ...\".\n"
		"  --shapes           the shapes panel on from the first frame, where\n"
		"                     O toggles it: the wash, the rounded rectangle,\n"
		"                     the disc and the gradient, for a round that "
		"reads\n"
		"                     pixels rather than pressing keys.\n"
		"  --freeze           draw the scene at a fixed clock while the\n"
		"                     library's clock runs, so a temporal\n"
		"                     accumulation still gathers its subpixel samples\n"
		"                     while the picture holds one pose -- what lets\n"
		"                     MSAA, MLAA and TAAU frame the same scene to\n"
		"                     compare. The library's clock runs unless F2 is\n"
		"                     pressed.\n"
		"  --fps=N            hold the window to N presents a second,\n"
		"                     sleeping out the rest of each frame, so a\n"
		"                     moving scene advances further between frames --\n"
		"                     30 is twice the displacement per frame the\n"
		"                     temporal clamp sees at 60.\n"
		"  --width=PT         open the window at this presentable width in\n"
		"                     logical points, for capturing the titlebar\n"
		"                     where a control gives way.\n"
		"  --supersample=N    render the scene at N%% each way and filter it\n"
		"                     back down: 100 off, 150 or 200 a supersampled\n"
		"                     scene; stacks with FSAA and TAAU and takes\n"
		"                     MLAA's place (fnl_set_supersample()).\n"
		"\n"
		"  --cursor-image     the pointer over the scene as a picture of the\n"
		"                     program's, a ring with a dot at its hotspot,\n"
		"                     drawn for the window's scale; stderr says\n"
		"                     whether the backend shows it: \"cursor image:\n"
		"                     shown\" or \"... the shape\".\n"
		"  --text-input       switch text entry on at startup. With\n"
		"                     --echo-events each character a key types is a\n"
		"                     line of its own, under the layout in force, and\n"
		"                     a held key repeats. Escape then no longer\n"
		"                     closes the window, which is what the mode is\n"
		"                     for, so close it from the titlebar.\n"
		"\n"
		"  --pads             read gamepads and joysticks: each that\n"
		"                     joins, its buttons and its sticks are lines\n"
		"                     on stderr, and the south button (A, cross)\n"
		"                     shakes it.\n"
		"  --no-touch-pointer a touchscreen's first contact is not also\n"
		"                     the pointer; the touch events alone reach\n"
		"                     the scene.\n"
		"\n"
		"  --frame-times      report where each frame's wall clock went, a\n"
		"                     line each half second on stderr: the pacing,\n"
		"                     the wait on the device, the recording and the\n"
		"                     present. The number worth reading is `wait` --\n"
		"                     the CPU sitting out work the GPU already has,\n"
		"                     which is where a frame that is slow on the GPU\n"
		"                     is slow and nowhere else.\n"
		"\n"
		"  --vsync            present with vsync (the default is off, capped at\n"
		"                     360 fps); FNL_VSYNC=1 does the same for any "
		"program\n"
		"  --no-vsync         draw without vsync and without the cap, flat out,\n"
		"                     for measuring; FNL_VSYNC=0 FNL_MAX_FPS=0 do the same\n"
		"                     for any program built on the library.\n"
		"\n"
		"  --transition=MS    how long the first frames after a move to\n"
		"                     another GPU, renderer or kernel driver dissolve\n"
		"                     from the last frame before it, in milliseconds;\n"
		"                     the library's own figure is 250. 0 is a cut,\n"
		"                     for a capture taken right after a move.\n"
		"\n"
		"  --bench            the benchmark mode: a panel of its\n"
		"                     options, then a run in a window of its own,\n"
		"                     and its results, written as a record\n"
		"                     (DESIGN, Benchmarking). --bench-run starts\n"
		"                     at once, --bench-<key>=<value> sets an\n"
		"                     option, --bench-replay=<record> takes a\n"
		"                     record's, --bench-list names them all.\n"
		"\n"
		"  --licence          the Ubuntu Font Licence and copyright notice,\n"
		"                     which the baked glyphs are distributed under\n"
		"  -h, --help         this message\n",
		prog);
}

/* The diagnostics that have no descriptor field -- a scale, a late-latch
 * delay, a GPU's number -- are the library's environment, read in
 * fnl_init(); the two spellings of setting one live here and nowhere else. */
static void set_env_text(const char *name, const char *value)
{
#if defined(_WIN32)
	char put[96];
	snprintf(put, sizeof put, "%s=%s", name, value);
	_putenv(put);
#else
	setenv(name, value, 1);
#endif
}

static void set_env_int(const char *name, int value)
{
	char v[32];
	snprintf(v, sizeof v, "%d", value);
	set_env_text(name, v);
}

static void set_env_double(const char *name, double value)
{
	char v[32];
	snprintf(v, sizeof v, "%.6g", value);
	set_env_text(name, v);
}

/* Fills in the descriptor the library is initialised from. Returns false when
 * the program should stop -- either because something was wrong, or because
 * --help and --licence have already done everything they were asked to. */
static bool parse_args(FnlInitDesc *d, int argc, char **argv, int *status)
{
	const char *prog = (argc > 0 && argv[0]) ? argv[0] : "fenestal-testbed";
	static const char PIN[]        = "--late-latch=";
	static const char SCALE[]      = "--scale=";
	static const char COLOUR[]     = "--colour=";
	static const char GPU[]        = "--gpu=";
	static const char APP_ID[]     = "--app-id=";
	static const char APP_NAME[]   = "--app-name=";
	static const char DRIVER[]     = "--gpu-driver=";
	static const char RANK[]       = "--gpu-rank=";
	static const char LAYOUT[]     = "--layout=";
	static const char ASPECT[]     = "--aspect=";
	static const char OVERSCAN[]   = "--overscan=";
	static const char RATES[]      = "--rates=";
	static const char TRANSITION[] = "--transition=";
	static const char VIEW[]       = "--view=";

	*status = EXIT_SUCCESS;

	/* The options a benchmark row sets in its own way, or that its run
	 * never reads, refused beside --bench*: the run would not record them,
	 * and the second kind would be dropped without a word. */
	static const char *const CLASH[] = {
		"--no-late-latch", "--late-latch=",     "--scale=", "--colour=",
		"--gpu=",          "--custom-titlebar", "--text-input",
		"--frame-times",   "--no-vsync", "--vsync",        "--transition=",
		"--footprint-log", "--frame-cpu-log",   "--frame-stats-log",
		"--reserve-log",   "--shapes",          "--freeze",
		"--second-window", "--every-output",    "--view=", "--fps=",
		"--width=", "--supersample=",
		/* These change the run and have no row of their own: an identity,
		 * a bar of the caller's, the caller's cursor, the event echo, a
		 * reader of pads, a finger that is no pointer. */
		"--app-id=",       "--app-name=",       "--bare-titlebar",
		"--cursor-image",  "--echo-events",     "--pads",
		"--no-touch-pointer",
	};

	for (int i = 1; i < argc; i++) {
		const char *arg = argv[i];

		if (!strncmp(arg, "--bench", 7) && (arg[7] == '\0' || arg[7] == '-')) {
			if (!bench_args) {
				bench_args = calloc((size_t)argc, sizeof *bench_args);
				if (!bench_args) {
					*status = EXIT_FAILURE;
					return false;
				}
			}
			bench_args[bench_count++] = argv[i];
			continue;
		}
		for (size_t k = 0; k < sizeof CLASH / sizeof CLASH[0] && !bench_clash;
			 k++)
			if (!strncmp(arg, CLASH[k], strlen(CLASH[k])))
				bench_clash = arg;

		if (!strcmp(arg, "-h") || !strcmp(arg, "--help")) {
			usage(stdout, prog);
			return false;
		}
		/* Both spellings: the licence is British-spelled and so is the flag,
		 * but nobody should have to know that to read it. */
		if (!strcmp(arg, "--licence") || !strcmp(arg, "--license")) {
			print_licence();
			return false;
		}
		if (!strcmp(arg, "--no-late-latch")) {
			d->no_late_latch = true;
			continue;
		}
		if (!strcmp(arg, "--custom-titlebar")) {
			testbed_titlebar_custom_enable();
			continue;
		}
		if (!strcmp(arg, "--bare-titlebar")) {
			/* The library's bar with none of its own controls in it: the
			 * buttons, the drag and the edges are still the window's. */
			g_no_titlebar_controls = FNL_TITLEBAR_ALL;
			d->no_titlebar_controls = FNL_TITLEBAR_ALL;
			continue;
		}
		if (!strcmp(arg, "--echo-events")) {
			d->echo_events = true;
			continue;
		}
		if (!strcmp(arg, "--second-window")) {
			g_second_window = true;
			continue;
		}
		if (!strcmp(arg, "--every-output")) {
			g_every_output = true;
			continue;
		}
		if (!strcmp(arg, "--footprint-log")) {
			testbed_overlay_footprint_log();
			continue;
		}
		if (!strcmp(arg, "--frame-cpu-log")) {
			testbed_overlay_frame_cpu_log();
			continue;
		}
		if (!strcmp(arg, "--frame-stats-log")) {
			testbed_overlay_frame_stats_log();
			continue;
		}
		if (!strcmp(arg, "--reserve-log")) {
			testbed_overlay_reserve_log();
			continue;
		}
		if (!strcmp(arg, "--shapes")) {
			testbed_overlay_shapes_on();
			continue;
		}
		if (!strcmp(arg, "--freeze")) {
			g_freeze = true;
			continue;
		}
		if (!strncmp(arg, "--fps=", 6)) {
			const char *v = arg + 6;
			char *end;
			errno = 0;
			long n = strtol(v, &end, 10);
			if (errno || !*v || *end || n < 1 || n > 1000) {
				fprintf(stderr, "--fps: expected a rate from 1 to "
								"1000; got \"%s\"\n", v);
				*status = EXIT_FAILURE;
				return false;
			}
			g_fps = (int)n;
			continue;
		}
		if (!strncmp(arg, "--supersample=", 14)) {
			const char *v = arg + 14;
			char *end;
			errno = 0;
			long n = strtol(v, &end, 10);
			if (errno || !*v || *end || n < 100 || n > 400) {
				fprintf(stderr, "--supersample: expected a percentage "
								"from 100 to 400; got \"%s\"\n", v);
				*status = EXIT_FAILURE;
				return false;
			}
			g_ss = (int)n;
			continue;
		}
		if (!strncmp(arg, "--width=", 8)) {
			const char *v = arg + 8;
			char *end;
			errno = 0;
			long n = strtol(v, &end, 10);
			if (errno || !*v || *end || n < 320 || n > 7680) {
				fprintf(stderr, "--width: expected logical points "
								"from 320 to 7680; got \"%s\"\n", v);
				*status = EXIT_FAILURE;
				return false;
			}
			d->width_pt = (int)n;
			continue;
		}
		if (!strcmp(arg, "--text-input")) {
			text_input = true;
			continue;
		}
		if (!strcmp(arg, "--pads")) {
			d->pads = true;
			continue;
		}
		if (!strcmp(arg, "--no-touch-pointer")) {
			d->no_touch_pointer = true;
			continue;
		}
		if (!strcmp(arg, "--cursor-image")) {
			cursor_image = true;
			continue;
		}
		if (!strcmp(arg, "--frame-times")) {
			g_frame_times = true;
			d->frame_times = true;
			continue;
		}
		if (!strcmp(arg, "--no-vsync")) {
			/* Read in fnl_init(), still to come: a diagnostic, with no
			 * descriptor field, as --gpu-driver's variable is. */
#if defined(_WIN32)
			_putenv("FNL_VSYNC=0");
			_putenv("FNL_MAX_FPS=0");
#else
			setenv("FNL_VSYNC", "0", 1);
			setenv("FNL_MAX_FPS", "0", 1);
#endif
			continue;
		}
		if (!strcmp(arg, "--vsync")) {
			/* As --no-vsync's, the other way: off is the default. */
#if defined(_WIN32)
			_putenv("FNL_VSYNC=1");
#else
			setenv("FNL_VSYNC", "1", 1);
#endif
			continue;
		}
		if (!strncmp(arg, RANK, sizeof RANK - 1)) {
			const char *v = arg + sizeof RANK - 1;
			if (strcmp(v, "calibrate") != 0 && strcmp(v, "keep") != 0 &&
				strcmp(v, "order") != 0 && strcmp(v, "off") != 0) {
				fprintf(stderr,
						"--gpu-rank: expected calibrate, keep, order "
						"or off; got \"%s\"\n",
						v);
				*status = EXIT_FAILURE;
				return false;
			}
			/* Read in fnl_init(), as --no-vsync's variable is. */
#if defined(_WIN32)
			char put[32];
			snprintf(put, sizeof put, "FNL_GPU_RANK=%s", v);
			_putenv(put);
#else
			setenv("FNL_GPU_RANK", v, 1);
#endif
			continue;
		}
		if (!strncmp(arg, VIEW, sizeof VIEW - 1)) {
			/* What the other windows draw from the start, as F12 would
			 * cycle it: a harness that drives the windows through their
			 * ports alone has no key to press. */
			const char *v = arg + sizeof VIEW - 1;
			if (!strcmp(v, "mirror"))
				atomic_store(&g_view_mode, TESTBED_VIEW_MIRROR);
			else if (!strcmp(v, "join"))
				atomic_store(&g_view_mode, TESTBED_VIEW_JOIN);
			else if (!strcmp(v, "own"))
				atomic_store(&g_view_mode, TESTBED_VIEW_OWN);
			else if (!strcmp(v, "own-pattern")) {
				atomic_store(&g_view_mode, TESTBED_VIEW_OWN);
				atomic_store(&g_own_pattern, true);
			} else {
				fprintf(stderr, "--view: mirror, join, own or own-pattern; "
						"got \"%s\"\n", v);
				*status = EXIT_FAILURE;
				return false;
			}
			continue;
		}
		if (!strncmp(arg, TRANSITION, sizeof TRANSITION - 1)) {
			const char *v = arg + sizeof TRANSITION - 1;
			char *end     = NULL;
			errno         = 0;
			long ms       = strtol(v, &end, 10);
			if (errno || end == v || *end || ms < 0 || ms > 5000) {
				fprintf(stderr,
						"--transition: expected a time in "
						"milliseconds, 0 to 5000; got \"%s\"\n",
						v);
				*status = EXIT_FAILURE;
				return false;
			}
			trans_ms = (int)ms;
			continue;
		}
		if (!strncmp(arg, PIN, sizeof PIN - 1)) {
			const char *v = arg + sizeof PIN - 1;
			char *end;
			errno     = 0;
			double ms = strtod(v, &end);
			/* Bounded above as well as below: the delay is a fraction of one
			 * display period, and anything approaching a second is not a
			 * mistyped frame delay but a hung render thread. */
			if (errno || !*v || *end || !(ms > 0.0) || ms >= 1000.0) {
				fprintf(stderr,
						"--late-latch: expected a delay in "
						"milliseconds, greater than 0 and under 1000; "
						"got \"%s\"\n",
						v);
				*status = EXIT_FAILURE;
				return false;
			}
			/* Read in fnl_init(), as --no-vsync's variable is: a tuning
			 * fixture, with no descriptor field. */
			set_env_double("FNL_LATE_LATCH_MS", ms);
			continue;
		}
		if (!strncmp(arg, SCALE, sizeof SCALE - 1)) {
			const char *v = arg + sizeof SCALE - 1;
			char *end;
			errno    = 0;
			double s = strtod(v, &end);
			/* Bounded against nonsense, not against the device's ceiling: a
			 * buffer the device will not give is cut back to one it will.
			 * The floor is 1.0 because below it the decorations, laid out in
			 * points and rounded to whole pixels, have fewer pixels than
			 * features (DESIGN *Scale*). Downscaling is for a scene, which
			 * is what fnl_set_scene_size_px() does. */
			if (errno || !*v || *end || !(s >= 1.0) || s > 8.0) {
				fprintf(stderr,
						"--scale: expected a surface scale from 1 "
						"to 8; got \"%s\"\n",
						v);
				*status = EXIT_FAILURE;
				return false;
			}

			/* To 120ths, the unit the whole scale path works in -- rounded to
			 * nearest, so --scale=1.3 is the 156 nearest it rather than a
			 * truncation that lands a 120th low. */
			set_env_int("FNL_SCALE120", (int)(s * 120.0 + 0.5));
			continue;
		}
		if (!strncmp(arg, COLOUR, sizeof COLOUR - 1)) {
			const char *v = arg + sizeof COLOUR - 1;
			if (!strcmp(v, "srgb") || !strcmp(v, "sdr"))
				d->want_color = FNL_COLOR_SRGB;
			else if (!strcmp(v, "linear") || !strcmp(v, "scrgb"))
				d->want_color = FNL_COLOR_EXTENDED_LINEAR;
			else if (!strcmp(v, "pq") || !strcmp(v, "hdr10"))
				d->want_color = FNL_COLOR_PQ;
			else {
				fprintf(stderr,
						"--colour: expected srgb, linear or pq; got \"%s\"\n",
						v);
				*status = EXIT_FAILURE;
				return false;
			}
			continue;
		}
		if (!strncmp(arg, DRIVER, sizeof DRIVER - 1)) {
			const char *v = arg + sizeof DRIVER - 1;
#if defined(_WIN32)
			(void)v;
			fprintf(stderr, "--gpu-driver: a Linux kernel's drivers; "
							"Windows has its own way\n");
			*status = EXIT_FAILURE;
			return false;
#else
			if (!*v) {
				fprintf(stderr, "--gpu-driver: expected nouveau, nvidia or "
								"switch\n");
				*status = EXIT_FAILURE;
				return false;
			}
			/* The library reads it in fnl_init(), which is still to come:
			 * there is no descriptor field for it while it is a test of a
			 * machine rather than a program's choice. */
			setenv("FNL_GPU_DRIVER", v, 1);
			continue;
#endif
		}
		if (!strncmp(arg, LAYOUT, sizeof LAYOUT - 1)) {
			const char *v = arg + sizeof LAYOUT - 1;
#if defined(_WIN32)
			(void)v;
			fprintf(stderr, "--layout: a Linux console's layout; Windows "
							"applies its own\n");
			*status = EXIT_FAILURE;
			return false;
#else
			if (!*v) {
				fprintf(stderr, "--layout: expected <layout>[(<variant>)]"
								"[,<more>][ <options>], as in "
								"de(nodeadkeys)\n");
				*status = EXIT_FAILURE;
				return false;
			}
			/* The KMS backend reads it in fnl_init(), as --gpu-driver's is
			 * read: a test of a machine, not a program's choice, so no
			 * descriptor field. */
			setenv("FNL_KMS_LAYOUT", v, 1);
			continue;
#endif
		}
		/* Read by the library as the window is made, as --layout's is; the
		 * words are checked here so a typo is refused rather than said in
		 * the log and passed over. */
		if (!strncmp(arg, ASPECT, sizeof ASPECT - 1) ||
			!strncmp(arg, OVERSCAN, sizeof OVERSCAN - 1)) {
			const bool aspect = !strncmp(arg, ASPECT, sizeof ASPECT - 1);
			const char *v     = arg + (aspect ? sizeof ASPECT - 1
										  : sizeof OVERSCAN - 1);
			const bool ok =
				aspect ? !strcmp(v, "squeeze") || !strcmp(v, "native") ||
							 !strcmp(v, "stretch")
					   : !strcmp(v, "pc") || !strcmp(v, "drop") ||
							 !strcmp(v, "keep");
			if (!ok) {
				fprintf(stderr, "%s expected %s; got \"%s\"\n",
						aspect ? "--aspect:" : "--overscan:",
						aspect ? "squeeze, native or stretch"
							   : "pc, drop or keep",
						v);
				*status = EXIT_FAILURE;
				return false;
			}
			set_env_text(aspect ? "FNL_KMS_ASPECT" : "FNL_KMS_OVERSCAN", v);
			continue;
		}
		if (!strncmp(arg, RATES, sizeof RATES - 1)) {
			const char *v = arg + sizeof RATES - 1;
			if (strcmp(v, "all") && strcmp(v, "native")) {
				fprintf(stderr, "--rates: expected all or native; got "
						"\"%s\"\n", v);
				*status = EXIT_FAILURE;
				return false;
			}
			set_env_text("FNL_KMS_RATES", v);
			continue;
		}
		if (!strncmp(arg, APP_ID, sizeof APP_ID - 1)) {
			/* argv outlives the library, so the pointer is kept; the
			 * library copies it anyway. */
			d->app_id = arg + sizeof APP_ID - 1;
			continue;
		}
		if (!strncmp(arg, APP_NAME, sizeof APP_NAME - 1)) {
			d->app_name = arg + sizeof APP_NAME - 1;
			continue;
		}
		if (!strncmp(arg, GPU, sizeof GPU - 1)) {
			const char *v = arg + sizeof GPU - 1;
			char *end;
			errno  = 0;
			long n = strtol(v, &end, 10);
			/* Anything that is not a number through and through is a name,
			 * and so is a number no index reaches: a card is called "1050".
			 * argv outlives the library, so the pointer is kept as it is. */
			if (*v && !errno && (*end || n > 8)) {
				d->gpu_name = v;
				continue;
			}
			/* An upper bound against nonsense: nothing here knows how many
			 * devices there are, and the library answers an index past the
			 * end with a warning and the automatic choice. */
			if (errno || !*v || n < 1) {
				fprintf(stderr,
						"--gpu: expected a device number from 1 to 8 "
						"or part of a device's name; got \"%s\"\n",
						v);
				*status = EXIT_FAILURE;
				return false;
			}
			/* A number is the diagnostic FNL_GPU, read in fnl_init(). */
			set_env_int("FNL_GPU", (int)n);
			continue;
		}

		fprintf(stderr, "unknown option \"%s\"\n", arg);
		usage(stderr, prog);
		*status = EXIT_FAILURE;
		return false;
	}
	if (bench_count && bench_clash) {
		fprintf(stderr,
				"%s is refused beside --bench: a benchmark takes "
				"its options as --bench-<key>, which --bench-list "
				"names\n",
				bench_clash);
		*status = EXIT_FAILURE;
		return false;
	}
	return true;
}

#define TITLE "Fenestal testbed"

/* Which backend, renderer and GPU, behind the title: one window on the
 * desk is told from another at a glance. Named after fnl_init(), since the
 * GPU is not known before it, and again at every FNL_EVENT_GPU, since a
 * move to another GPU, or another renderer's, changes two of the three. */
static void name_window(FnlApp *app)
{
	/* The renderer, by the label the status line uses too. */
	char how[64];
	testbed_renderer_label(app, how, sizeof how);
	char title[192];
	snprintf(title, sizeof title, "%s (%s, %s, %s)", TITLE,
			 fnl_backend_name(app), how, fnl_gpu_short_name(app));
	fnl_set_title(app, title);
}

void testbed_renderer_label(FnlApp *app, char *out, size_t size)
{
	const char *via = fnl_renderer_via(app);
	snprintf(out, size, "%s%s%s", fnl_renderer_name(app),
			 via[0] ? " via " : "", via);
}

/* A pad that joined, by name, and on each of its buttons where its sticks
 * and triggers stand -- the snapshot read as a program reads it, once a
 * frame -- with the south button shaking it, which is how a hand at the pad
 * learns that rumble reaches it. */
static void pad_report(FnlApp *app, const FnlEvent *ev)
{
	if (ev->type == FNL_EVENT_PAD_ADDED) {
		char name[128];
		fnl_pad_name(app, ev->pad.pad, name, sizeof name);
		fprintf(stderr, "pad %d: %s\n", ev->pad.pad, name);
		return;
	}
	FnlPadState s = { .size = sizeof s };
	if (!fnl_pad_state(app, ev->pad.pad, &s))
		return;
	fprintf(stderr,
			"pad %d: left %.2f %.2f right %.2f %.2f triggers %.2f %.2f "
			"buttons %08x raw %016llx\n",
			ev->pad.pad, (double)s.axes[FNL_PAD_LEFT_X],
			(double)s.axes[FNL_PAD_LEFT_Y], (double)s.axes[FNL_PAD_RIGHT_X],
			(double)s.axes[FNL_PAD_RIGHT_Y],
			(double)s.axes[FNL_PAD_LEFT_TRIGGER_AXIS],
			(double)s.axes[FNL_PAD_RIGHT_TRIGGER_AXIS], (unsigned)s.buttons,
			(unsigned long long)s.raw_buttons);
	if (!(ev->pad.flags & FNL_PAD_RAW) && ev->pad.control == FNL_PAD_SOUTH &&
		ev->pad.value > 0.5f &&
		!fnl_pad_rumble(app, ev->pad.pad, 0.6f, 0.3f, 150))
		fprintf(stderr, "pad %d: no rumble\n", ev->pad.pad);
}

/* Everything this program does with an event, whichever callback took it. */
static void testbed_drain(FnlApp *app)
{
	FnlEvent ev;
	while (fnl_poll_event(app, &ev)) {
		/* The first window names itself after the GPU it landed on; the
		 * others keep the titles they were opened with, which is how a
		 * harness tells them apart (_NET_WM_PID is the process's for all). */
		if (ev.type == FNL_EVENT_GPU && window_slot(app) == 0)
			name_window(app);
		/* Which window has the keyboard, on a line a harness can attribute:
		 * the echo's focus event is each window's own, and with two windows
		 * draining on two render threads their lines interleave, so the last
		 * "EV focus" is no longer the last focus event. A window number makes
		 * the two orders separate again. */
		if (ev.type == FNL_EVENT_FOCUS)
			fprintf(stderr, "window %d: focus %d\n", window_slot(app) + 1,
					ev.focus.focused ? 1 : 0);
		/* F10 shows and hides the other windows; F12 cycles what they draw.
		 * Both are the testbed's own, and both are recorded here and spent
		 * by the run's loop: the key arrives on a render thread, and a
		 * window is opened and freed on the main thread, so neither acts
		 * where it is seen. The events still go on to the overlay, which
		 * lights the row in its panel. */
		if (ev.type == FNL_EVENT_KEY && ev.key.pressed && !ev.key.repeat) {
			if (ev.key.key == FNL_KEY_F10) {
				/* Open (or about to be) means this press hides them, and
				 * the reverse: asked of the atomics, which this render thread
				 * may read. The loop resolves the wish against the windows it
				 * actually has. */
				const bool open = atomic_load(&g_extras_open) > 0 ||
								  atomic_load(&g_extras_want) == 1;
				atomic_store(&g_extras_want, open ? 0 : 1);
			}
			if (ev.key.key == FNL_KEY_F12) {
				const int m = (atomic_load(&g_view_mode) + 1) % 3;
				atomic_store(&g_view_mode, m);
				fprintf(stderr, "scene view: %s\n", testbed_view_name());
				/* Both windows redraw with it, whichever asked, and the
				 * run's loop does the asking: from here, another window's
				 * app may be freed while this thread calls into it. */
				atomic_fetch_add(&g_view_gen, 1u);
			}
		}
		if (ev.type == FNL_EVENT_PAD_ADDED || ev.type == FNL_EVENT_PAD_BUTTON)
			pad_report(app, &ev);
		testbed_overlay_event(app, &ev);
		testbed_titlebar_custom_event(app, &ev);
	}
}

/* The queue is drained at the top of on_record as well as in on_overlay, as
 * a program whose input moves its scene drains it (fenestal.h, on
 * fnl_poll_event): the round's keys then reach this program through both
 * callbacks, and a key lost between the two is a key the round misses. Not
 * in the benchmark mode's record, which counts its inputs from its own
 * drain. */
static void testbed_record(void *ud, FnlApp *app, const FnlFrame *f)
{
	testbed_drain(app);
	/* The first window's scene size, for the second to place a joined
	 * picture against. After the drain, so a key spent this frame is already
	 * the state this scene is drawn in. */
	join_publish(app, f);
	scene_on_record(ud, app, f);
}

/* The testbed's overlay, in the window pass the library hands it.
 *
 * Separate from on_record because the scene and the overlay are two different
 * render passes whenever a render scale is in force -- see the note on
 * on_overlay in fenestal.h.
 *
 * What arrived since on_record is drained here, ahead of the drawing: what
 * the events change is what the lines below then draw, so a click is
 * answered by the same frame rather than the one after it. Input and drawing
 * are one turn on one thread, so the state they share needs no lock. */
static void testbed_overlay(void *ud, FnlApp *app, const FnlFrame *f)
{
	(void)ud;
	testbed_drain(app);

	testbed_overlay_draw(app, f);
	testbed_titlebar_custom_draw(app, f);

	/* --fps: hold the present rate by sleeping out the rest of the frame's
	 * budget. The deadline advances by one interval each frame, and is
	 * re-anchored to now if a frame overran it, so a slow frame does not
	 * leave a burst of back-to-back presents after it. */
	if (g_fps > 0) {
		const double now  = bench_now();
		const double want = 1.0 / (double)g_fps;
		if (g_fps_next <= 0.0)
			g_fps_next = now;
		if (g_fps_next > now) {
			const double s = g_fps_next - now;
#if defined(_WIN32)
			const DWORD ms = (DWORD)(s * 1e3 + 0.5);
			Sleep(ms ? ms : 1);
#else
			struct timespec ts = { (time_t)s, (long)((s - (time_t)s) * 1e9) };
			nanosleep(&ts, NULL);
#endif
			g_fps_next += want;
		} else {
			g_fps_next = now + want;
		}
	}
}

/* The other windows draw the same scene as the first (their callbacks below),
 * each on its own render thread and device. Their overlay is the first's --
 * the drain and the UI overlay -- with one thing added: each watches whether
 * the library has taken the pointer there. The library takes it on a content
 * click and gives it back on F9 without the application asking, so this only
 * reports: "second capture: 1" and ": 0" on stderr as it changes, for the
 * two-window check, and "window <n> capture:" for the windows after it. */
/* Written here, on each window's render thread, and cleared by the main
 * thread when the window is opened and when it is reaped: atomic, so neither
 * is a race. */
static _Atomic bool g_extra_captured[EXTRA_MAX];

static void extra_overlay(void *ud, FnlApp *app, const FnlFrame *f)
{
	testbed_overlay(ud, app, f);
	const int slot = window_slot(app);
	if (!slot)
		return;
	const bool c = fnl_is_pointer_captured(app);
	if (atomic_exchange(&g_extra_captured[slot - 1], c) == c)
		return;
	if (slot == 1)
		fprintf(stderr, "second capture: %d\n", c ? 1 : 0);
	else
		fprintf(stderr, "window %d capture: %d\n", slot + 1, c ? 1 : 0);
}

#ifdef _WIN32
/* ---- what this program is on Windows -------------------------------------
 *
 * Two things a graphical Win32 program says about itself in the executable,
 * which is why they are here and not in the library.
 *
 * The first: CMakeLists links this for the GUI subsystem, so Windows opens no
 * console beside the window -- and the process starts with no standard
 * streams. So take the console of whoever launched us, but only if the
 * streams are not already pointed somewhere: a shell or a harness that
 * redirects hands the child a file or a pipe, and reopening onto CONOUT$
 * would take the output away from it.
 *
 * cmd.exe does not wait for a GUI-subsystem process, so its next prompt
 * lands above this program's output. Nothing here can fix that. */
static void use_parent_console(void)
{
	HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
	if (h && h != INVALID_HANDLE_VALUE)
		return; /* redirected, or inherited: leave it */
	if (!AttachConsole(ATTACH_PARENT_PROCESS))
		return; /* launched from Explorer; no console */
	/* Nothing to answer a failure with, so neither is reported. */
	if (freopen("CONOUT$", "w", stdout))
		(void)freopen("CONOUT$", "w", stderr);
}

/* The second is which GPU a hybrid laptop should run this on. The library
 * already ranks a discrete device first, but on an Optimus or PowerXpress
 * machine the driver decides per application, and these two exported symbols
 * are how an executable answers for itself. They are read out of the
 * *executable's* export table, so a library cannot carry them: anyone building
 * a Fenestal program for a laptop wants these two lines in their own main.c.
 * What they move for a Vulkan program is the order of enumeration, and so
 * what --gpu=1 means: see DESIGN *The startup inventory*. */
__declspec(dllexport) unsigned long NvOptimusEnablement        = 0x00000001;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
#endif /* _WIN32 */

/* ---- the run, and the other windows it shows and hides -------------------
 *
 * fnl_run() is fnl_start(), a loop of fnl_pump()s and fnl_stop(), and this
 * program writes the loop itself so that it can open and close the other
 * windows between two turns: F10 asks for one or the other, a monitor
 * plugged in asks --every-output for one more, and a window is created and
 * freed on this, the main thread, never from a callback. The loop is what
 * fenestal.h documents as fnl_run() in three. */

/* The failure the run ended on, held for main() to print after the library's
 * message has been copied past fnl_shutdown(). */
static char g_run_why[512];

/* The output window `app` is on by the list's name for it, which is what
 * the names here are compared with, or fnl_output_name()'s where the list
 * has none. Valid until the next call for a name on this thread. */
static const char *output_on(FnlApp *app)
{
	const int at = testbed_output_index(app);
	return at >= 0 ? fnl_output_name_at(app, at) : fnl_output_name(app);
}

/* Whether `name` has a window of this program's, or should have none: the
 * first's own output, one another window is on or was opened for (a move
 * there may not be spent yet), or one whose window's own close button
 * declined it until F10 shows the windows again. Slot `skip` is left out:
 * the window being placed. */
static char g_declined[EXTRA_MAX + 1][64];
static int  g_declined_n;

static bool output_held(FnlApp *first, const char *name, int skip)
{
	if (!strcmp(output_on(first), name))
		return true;
	for (int k = 0; k < EXTRA_MAX; k++) {
		if (k == skip || !g_extra[k] || g_extra_hiding[k])
			continue;
		if (!strcmp(g_extra_for[k], name) ||
			!strcmp(output_on(g_extra[k]), name))
			return true;
	}
	for (int i = 0; i < g_declined_n; i++)
		if (!strcmp(g_declined[i], name))
			return true;
	return false;
}

/* A window beside `sibling` in slot `k`, with the scene and the
 * capture-reporting overlay, and where `output` names one, on that output.
 * The descriptor is the slot's every time, so a hidden-and-shown window
 * opens where the one before it did. Where the backend placed it on an
 * output that wants a window too -- KMS opens one on the first output no
 * window holds -- it stays there; elsewhere it is moved to `output`. */
static FnlResult extra_open(FnlApp *sibling, int k, const char *output)
{
	if (g_extra[k])
		return FNL_OK;
	/* The descriptor's title is copied at the create, but kept per slot so
	 * that nothing here depends on that. */
	static char titles[EXTRA_MAX][32];
	if (k == 0)
		snprintf(titles[k], sizeof titles[k], "Second window");
	else
		snprintf(titles[k], sizeof titles[k], "Window %d", k + 2);
	FnlWindowDesc wd = {
		.size           = sizeof wd,
		.header_version = FNL_VERSION,
		.title          = titles[k],
		.width_pt       = 800,
		.height_pt      = 600,
		.x_pt           = 120 + 40 * k,
		.y_pt           = 120 + 40 * k,
		.positioned     = true,
		/* The settings the first window was given, as FnlWindowDesc's own:
		 * a bar with its controls left out, a scale, frame times. The
		 * renderer and its list are the host's either way. */
		.no_titlebar_controls = g_no_titlebar_controls,
		.frame_times          = g_frame_times,
	};
	const FnlCallbacks extra_cb = {
		.size           = sizeof extra_cb,
		.on_gpu_created = scene_on_gpu_created,
		.on_gpu_lost    = scene_on_gpu_lost,
		.on_record      = testbed_record,
		.on_overlay     = extra_overlay,
	};
	FnlResult rc = fnl_window_create(sibling, &wd, &extra_cb, &g_extra[k]);
	if (rc < 0)
		return rc;
	/* The bar the first window wears, where it is the program's: before
	 * the window's first frame, as the first's is taken before fnl_run().
	 * Without it, this window would wear both bars at once. */
	if (testbed_titlebar_custom_enabled())
		fnl_titlebar_custom(g_extra[k], testbed_titlebar_custom_height(),
							testbed_titlebar_custom_min_width());
	g_extra_for[k][0] = '\0';
	if (output && output[0]) {
		char on[64];
		snprintf(on, sizeof on, "%.63s", output_on(g_extra[k]));
		if (on[0] && strcmp(on, output) != 0 &&
			!output_held(sibling, on, k)) {
			snprintf(g_extra_for[k], sizeof g_extra_for[k], "%.63s", on);
		} else {
			snprintf(g_extra_for[k], sizeof g_extra_for[k], "%.63s", output);
			if (strcmp(on, output) != 0)
				fnl_request_output(g_extra[k], output);
		}
	}
	/* Read by every window's view on its render thread: a joined picture is
	 * the parts of one canvas of the windows shown. */
	atomic_store(&g_extra_captured[k], false);
	atomic_store(&g_extra_atomic[k], g_extra[k]);
	atomic_store(&g_extra_shown[k], true);
	atomic_fetch_add(&g_extras_open, 1);
	if (k == 0)
		fprintf(stderr, "second window: shown (F10 hides it)\n");
	else
		fprintf(stderr, "window %d: shown (F10 hides it)\n", k + 2);
	if (g_extra_for[k][0])
		fprintf(stderr, "window %d: on %s\n", k + 2, g_extra_for[k]);
	/* What the window that just opened draws, since a hidden and shown window
	 * keeps the kind F12 last chose rather than starting over. */
	fprintf(stderr, "scene view: %s\n", testbed_view_name());
	return FNL_OK;
}

/* F10 hid it, or its own close button did: close the app and free it, so the
 * run goes on with the windows left, which is what a host of one window
 * always did. Two steps, because fnl_shutdown() refuses a window still
 * running: ask it to close, let the pump stop its render thread, and free it
 * on the turn after. g_extra_hiding is that "on the turn after". */
static void extra_hide(int k)
{
	if (!g_extra[k] || g_extra_hiding[k])
		return;
	/* Read by every window's view on its render thread: a window closing is
	 * no part of a joined picture any more. */
	if (atomic_exchange(&g_extra_shown[k], false))
		atomic_fetch_sub(&g_extras_open, 1);
	fnl_quit(g_extra[k]);
	g_extra_hiding[k] = true;
	if (k == 0)
		fprintf(stderr, "second window: hidden (F10 shows it)\n");
	else
		fprintf(stderr, "window %d: hidden (F10 shows it)\n", k + 2);
}

/* The second half of a hide, and the give-back at the program's end: the
 * window is stopped (fnl_pump() stopped it, or fnl_stop() joined it) and its
 * app may now be freed. Idempotent over a window already gone. */
static void extra_reap(int k)
{
	if (!g_extra[k])
		return;
	/* The picture slot must not outlive the window: its app is about to be
	 * freed, and the address reused for the next window, which would then
	 * draw an image made on this window's dead device. The image itself is
	 * the library's to free in fnl_shutdown(). */
	testbed_overlay_picture_forget(g_extra[k]);
	fnl_shutdown(g_extra[k]);
	if (atomic_exchange(&g_extra_shown[k], false))
		atomic_fetch_sub(&g_extras_open, 1);
	atomic_store(&g_extra_atomic[k], NULL);
	atomic_store(&g_extra_captured[k], false);
	g_extra[k]        = NULL;
	g_extra_hiding[k] = false;
	g_extra_for[k][0] = '\0';
}

/* Whether a window beside the first is open and not on its way out. */
static bool extras_any(void)
{
	for (int k = 0; k < EXTRA_MAX; k++)
		if (g_extra[k] && !g_extra_hiding[k])
			return true;
	return false;
}

/* --every-output: a window on every output in the first window's list that
 * has none (output_held()), while F10 has them shown. Looked at again only
 * when the list's names change, so an output a window cannot be opened on
 * -- one the program's own window waiting for an output takes first, or
 * one the backend refuses -- costs one line, not one a turn; on KMS the
 * list is the outputs no window holds and the window's own, so a window
 * opened or closed there changes it too. */
#define FOLLOW_MAX 16
static bool          g_follow_on;  /* F10's state, the main thread's */
static unsigned long g_follow_sig; /* the list last looked at; 0 none */

static void extras_follow(FnlApp *app)
{
	if (!g_every_output || !g_follow_on)
		return;
	char names[FOLLOW_MAX][64];
	int  n = fnl_output_count(app);
	if (n > FOLLOW_MAX)
		n = FOLLOW_MAX;
	unsigned long sig = 5381;
	for (int i = 0; i < n; i++) {
		snprintf(names[i], sizeof names[i], "%.63s",
				 fnl_output_name_at(app, i));
		for (const char *c = names[i]; *c; c++)
			sig = sig * 33u + (unsigned char)*c;
		sig = sig * 33u + 1u;
	}
	if (sig == g_follow_sig)
		return;
	g_follow_sig = sig;
	for (int tries = 0; tries < n; tries++) {
		const char *want = NULL;
		for (int i = 0; i < n && !want; i++)
			if (names[i][0] && !output_held(app, names[i], -1))
				want = names[i];
		if (!want)
			return;
		int k = 0;
		while (k < EXTRA_MAX && g_extra[k])
			k++;
		if (k == EXTRA_MAX) {
			fprintf(stderr, "window on %s: no more than %d windows beside "
					"the first\n", want, EXTRA_MAX);
			return;
		}
		const FnlResult cr = extra_open(app, k, want);
		if (cr < 0) {
			fprintf(stderr, "window on %s: %s: %s\n", want,
					fnl_result_str(cr), fnl_last_error());
			return;
		}
	}
}

/* F10's show: --every-output follows the outputs again, every one declined
 * by a close button included; otherwise the second window opens. */
static void extras_show(FnlApp *app)
{
	if (g_every_output) {
		g_follow_on  = true;
		g_declined_n = 0;
		g_follow_sig = 0;
		extras_follow(app);
		return;
	}
	const FnlResult cr = extra_open(app, 0, NULL);
	if (cr < 0)
		fprintf(stderr, "second window: %s: %s\n", fnl_result_str(cr),
				fnl_last_error());
}

/* fnl_run()'s loop, with the other windows opened and closed between turns.
 * `cb` is the first window's callbacks, as fnl_run() takes; `--second-window`
 * or `--every-output` opened them before this, and F10 toggles them either
 * way. Closing one with its own close button hides that one. */
static FnlResult run(FnlApp *app, const FnlCallbacks *cb)
{
	FnlResult rc = fnl_start(app, cb);
	if (rc < 0) {
		snprintf(g_run_why, sizeof g_run_why, "%s", fnl_last_error());
		return rc;
	}
	for (;;) {
		/* The key's wish, spent before the turn that would draw the run with
		 * it: a window opened here draws from this turn on. A hide asks the
		 * windows to close and lets the pump below stop them; the reap is
		 * after the pump, once their render threads are joined. The window
		 * server's close button asks the same of one window -- an additional
		 * window is hidden rather than closed, and F10 shows it again --
		 * and is asked of fnl_is_closing() rather than of FNL_EVENT_CLOSE,
		 * which that window's stopped render thread may never drain. The
		 * first window's close still ends the run: it asks the others to
		 * close too, so the pump's cue comes and all are given back. */
		const int want = atomic_exchange(&g_extras_want, -1);
		if (want == 1 && !extras_any()) {
			extras_show(app);
		} else if (want == 0) {
			g_follow_on = false;
			for (int k = 0; k < EXTRA_MAX; k++)
				extra_hide(k);
		}
		const bool ending = fnl_is_closing(app);
		for (int k = 0; k < EXTRA_MAX; k++) {
			if (!g_extra[k] || g_extra_hiding[k])
				continue;
			if (ending) {
				if (!fnl_is_closing(g_extra[k]))
					fnl_quit(g_extra[k]);
			} else if (fnl_is_closing(g_extra[k])) {
				/* Closed by its own button: --every-output leaves its output
				 * be until F10 shows the windows again. */
				const char *on = g_extra_for[k][0]
									 ? g_extra_for[k]
									 : output_on(g_extra[k]);
				if (on[0] && g_declined_n < EXTRA_MAX + 1)
					snprintf(g_declined[g_declined_n++],
							 sizeof g_declined[0], "%.63s", on);
				extra_hide(k);
			}
		}
		if (!ending)
			extras_follow(app);
		/* A bounded wait, not -1: F12 may be taken by another window's
		 * render thread after this pump returned, and on Win32 and Cocoa
		 * nothing the render thread writes wakes a pump blocked for ever.
		 * The tenth of a second is the longest another window's picture
		 * waits for this loop to catch up with it, and a monitor plugged in
		 * for its window. */
		rc = fnl_pump(app, 100);
		/* Copied before anything else here calls the library:
		 * fnl_last_error() holds only until the next call that does. */
		if (rc < 0)
			snprintf(g_run_why, sizeof g_run_why, "%s", fnl_last_error());
		/* F12's view caught up with, every window, before anything here
		 * may free one of them: the key was taken by a render thread. */
		const unsigned gen = atomic_load(&g_view_gen);
		if (gen != g_view_seen) {
			g_view_seen = gen;
			fnl_invalidate(app);
			for (int k = 0; k < EXTRA_MAX; k++)
				if (g_extra[k])
					fnl_invalidate(g_extra[k]);
		}
		/* The pump stops a window whose close was asked for at its turn's
		 * top, so a window hidden before it is stopped by the time it
		 * returns -- and only then may fnl_shutdown() free it. */
		for (int k = 0; k < EXTRA_MAX; k++)
			if (g_extra_hiding[k])
				extra_reap(k);
		if (rc != FNL_OK)
			break;
	}
	(void)fnl_stop(app);
	/* A hide asked for on the very last turn, whose pump turn never came: the
	 * window still holds its app, and fnl_stop() above joined its thread, so
	 * it may be freed now. */
	for (int k = 0; k < EXTRA_MAX; k++)
		extra_reap(k);
	return rc == FNL_SKIPPED ? FNL_OK : rc;
}

int main(int argc, char **argv)
{
#ifdef _WIN32
	use_parent_console();
#endif
	/* This thread is the testbed's own, and the panel's thread figure counts
	 * the program's threads beside the library's. */
	fnl_app_thread_started();

	FnlInitDesc desc = {
		.size           = sizeof desc,
		.header_version = FNL_VERSION,
		/* Names the program, not the platform: one source builds them all. The
		 * library draws it in the titlebar and hands the same string to the
		 * window server. */
		.title = TITLE,
		/* The presentable area, in logical points -- the window comes out
		 * taller by the titlebar drawn above it. */
		.width_pt  = 1280,
		.height_pt = 720,
		/* A program may take the process's signals; a library may not assume
		 * it, so the caller asks. */
		.install_signal_handlers = true,
		/* Every renderer this program has a scene for; the library takes the
		 * first of them, in its own order, that works on this machine. */
		.renderers = scene_renderers(),
	};

	int status;
	if (!parse_args(&desc, argc, argv, &status)) {
		free(bench_args);
		return status;
	}

	/* The benchmark mode opens and closes windows of its own, each from
	 * this descriptor and the scene's callbacks. */
	if (bench_count) {
		const FnlCallbacks scene_cb = {
			.size           = sizeof scene_cb,
			.on_gpu_created = scene_on_gpu_created,
			.on_gpu_lost    = scene_on_gpu_lost,
			.on_record      = scene_on_record,
		};
		status = testbed_bench_main(&desc, &scene_cb, bench_count, bench_args);
		free(bench_args);
		return status;
	}

	FnlApp *app;
	FnlResult rc = fnl_init(&desc, &app);
	if (rc < 0) {
		fprintf(stderr, "%s: %s\n", fnl_result_str(rc), fnl_last_error());
		return EXIT_FAILURE;
	}

	name_window(app);

	/* F5's metrics panel is the library's, on its own default key; the
	 * testbed shows it from the start, as it shows F1's. */
	fnl_set_metrics_panel(app, true);

	/* The dissolve across a move to another GPU, where the command line
	 * set one; the library's own figure otherwise. */
	if (trans_ms >= 0)
		fnl_set_transition_ms(app, trans_ms);

	/* Take the titlebar, if that is what was asked for. Before fnl_run(), so
	 * the window is never seen wearing the library's bar. It keeps the
	 * presentable area asked for above: the library resizes the window by
	 * the difference between the two bars. */
	if (testbed_titlebar_custom_enabled())
		fnl_titlebar_custom(app, testbed_titlebar_custom_height(),
							testbed_titlebar_custom_min_width());

	if (g_ss > 100)
		fnl_set_supersample(app, g_ss);
	if (text_input)
		fnl_set_text_input(app, true);
	if (cursor_image)
		cursor_image_set(app);
	program_icon_set(app);

	/* The scene. Everything the library does around it -- the render scale,
	 * both antialiasing modes, the pacing, the loss recovery -- is inherited
	 * without this program knowing about any of it. */
	FnlCallbacks cb = {
		.size           = sizeof cb,
		.on_gpu_created = scene_on_gpu_created,
		.on_gpu_lost    = scene_on_gpu_lost,
		.on_record      = testbed_record,
		.on_overlay     = testbed_overlay,
	};

	/* --second-window: a window beside the first on the same host, before the
	 * run starts, so both draw from the same pump; --every-output, one on
	 * every other output there is. Each draws a picture of its own -- its
	 * own scene, its part of the first's canvas, or a mirror, as F12 says --
	 * on its own render thread and device. A position on the desktop is asked
	 * for, where the backend honours one, so they do not land on top of each
	 * other. An output a window cannot be opened on is said and the run goes
	 * on, since a monitor plugged in later is asked for again. */
	if (g_every_output) {
		g_follow_on = true;
		extras_follow(app);
	} else if (g_second_window) {
		rc = extra_open(app, 0, NULL);
		if (rc < 0) {
			fprintf(stderr, "second window: %s: %s\n", fnl_result_str(rc),
					fnl_last_error());
			fnl_shutdown(app);
			return EXIT_FAILURE;
		}
	}

	rc = run(app, &cb);

	/* The other windows first: the host goes with its last window, so the
	 * first's shutdown frees it. A window F10 hid already gave its app back
	 * from the loop, and extra_reap() is idempotent over that. */
	for (int k = 0; k < EXTRA_MAX; k++)
		extra_reap(k);
	fnl_shutdown(app);

	if (rc < 0) {
		fprintf(stderr, "%s: %s\n", fnl_result_str(rc), g_run_why);
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}
