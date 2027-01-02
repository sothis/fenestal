/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The controls in the titlebar: two checkboxes -- *VSync* and *Fs Upsample* --
 * a frame-rate spin box, an antialiasing drop-down and a size drop-down; a
 * GPU drop-down before the size one, dim where the renderer lists one GPU;
 * an output drop-down before that, naming the monitor the window is on and
 * dim where there is one, or where the bar cannot move the window
 * (Wayland's) -- under a window server it gives way where the window is
 * too narrow for it (ctl_output_in()); and where the window is the output
 * (KMS) the size list one of display modes, and no *Fs Upsample* box
 * (ctl_check_shown()).
 *
 * The library's own, because each drives a knob the library already owns --
 * vsync, the frame rate cap (an integer, 0 for none; the display's refresh
 * names itself while vsync paces the loop), the antialiasing mode (one
 * drop-down, since FSAA, MLAA and TAAU
 * exclude each other and *No AA* is the way out of all three), the
 * render-scale pin, the window size, the GPU
 * (fnl_request_gpu()), the output (fnl_request_output()), and where the
 * window is the output its display mode. They call the same public
 * knobs a caller would, so the event that reports a change comes out of the
 * frame's diff (src/core/events.c) either way. The spin box writes the figure
 * fnl_set_max_fps() sets, the atomic the render thread paces from, itself:
 * that call would end the edit the digit is part of.
 *
 * The spin box is the one control typed into rather than clicked: a digit
 * edits it, a wheel notch over it steps it (there are no arrows), and
 * Backspace, Up, Down, Return and Escape are the field's while it holds the
 * keyboard; Tab commits it and goes on.
 * app_key() and app_text() route the keys and characters here, and
 * app_pointer_scroll() the wheel (ctl_fps_key(), ctl_fps_text(),
 * ctl_scroll()), so it works on every backend whether or not the caller
 * asked for text entry.
 *
 * The size list is derived, not shipped: standard sizes filtered against the
 * size floor and the room the output has. Where the window is the output it
 * is the output's own modes instead, refresh and all (fnl_mode_get()), and
 * a pick sets the mode (fnl_request_mode()). The output list is the
 * outputs the window can be on (fnl_request_output()): the card's on KMS,
 * the window server's monitors elsewhere.
 *
 * Every rectangle is a pure function of the window width, computed on both
 * threads, for deco_reserved_rect()'s reason. DESIGN *The titlebar controls*.
 */

#include "core/app.h"

/* ---- geometry -------------------------------------------------------------
 *
 * No height among these: the run's height is the bar's, so the boxes line up
 * with the buttons beside them. */
#define CTL_COMBO_PAD 5
#define CTL_COMBO_ARROW_W 6
#define CTL_ITEM_H 18
#define CTL_ITEM_PAD 8
#define CTL_CHECK_BOX 12 /* the square itself      */
#define CTL_CHECK_GAP 6  /* square to label        */
#define CTL_CHECK_PAD 8  /* label to what is right */

/* The spin box's digits. Three is past every display's refresh, and the run
 * stays narrow: the box is its digits and the pads, with no arrow column. */
#define CTL_FPS_DIGITS 3
#define CTL_FPS_MAX 999
_Static_assert(CTL_FPS_MAX < 1000, "CTL_FPS_DIGITS has no room for it");
/* The most notches one scroll event may step: a backend's own figure is
 * bounded, but a smooth source's jump is not, and a long run of steps under
 * one event is a stall rather than a flick. */
#define CTL_FPS_WHEEL_MAX 8

/* ---- the sizes on offer -------------------------------------------------- */

/* CTL_MAX_ITEMS bounds a drop-down's list. A fixed array because it is
 * filled from the hit test as well as the draw -- the input path, where an
 * allocation is a stall. The output's modes are cut further, to the rows
 * that fit below the bar (ctl_rows_fit()). */
#define CTL_MAX_ITEMS 32
_Static_assert(CTL_MAX_ITEMS <= OUTPUT_MODES_MAX,
			   "the titlebar's list is read through a buffer of that size");

/* A size, and where it is a mode its refresh; 0 for a standard size. */
typedef struct {
	int w, h;
	unsigned int mhz;
} CtlRes;

/* Which drop-down is open: none, the size box, the output box, the GPU box
 * or the antialiasing box. */
enum {
	CTL_SHUT        = 0,
	CTL_OPEN_SIZE   = 1,
	CTL_OPEN_OUTPUT = 2,
	CTL_OPEN_GPU    = 3,
	CTL_OPEN_AA     = 4
};
/* What ctl_hit() answers past the checkboxes: the four boxes and the spin
 * box. */
enum {
	CTL_HIT_SIZE   = CTL_CHECK_COUNT,
	CTL_HIT_OUTPUT = CTL_CHECK_COUNT + 1,
	CTL_HIT_GPU    = CTL_CHECK_COUNT + 2,
	CTL_HIT_AA     = CTL_CHECK_COUNT + 3,
	CTL_HIT_FPS    = CTL_CHECK_COUNT + 4
};

/* The antialiasing modes as the box names them, by FnlAntialias's value. The
 * first is the way out of the other three, which is why they are one box. */
static const char *const CTL_AA_NAME[] = { "No AA", "FSAA", "MLAA", "TAAU" };
#define CTL_AA_COUNT ((int)(sizeof CTL_AA_NAME / sizeof CTL_AA_NAME[0]))
#define CTL_AA_WIDEST "No AA"
FNL_STATIC_ASSERT((int)FNL_AA_TAAU == 3,
				  "CTL_AA_NAME is indexed by FnlAntialias");

static const struct {
	int w, h;
} CTL_RES[] = {
	{ 640, 480 },   { 800, 600 },   { 1024, 768 },  { 1280, 720 },
	{ 1280, 800 },  { 1366, 768 },  { 1280, 960 },  { 1440, 900 },
	{ 1600, 900 },  { 1400, 1050 }, { 1680, 1050 }, { 1600, 1200 },
	{ 1920, 1080 }, { 1920, 1200 }, { 2560, 1440 }, { 2560, 1600 },
	{ 3840, 2160 },
};
#define CTL_RES_COUNT ((int)(sizeof CTL_RES / sizeof CTL_RES[0]))

/* The nearest of three named ratios, not a reduction of w:h: 1366x768
 * reduces to 683:384, which everyone calls 16:9. */
static const char *ctl_aspect(int w, int h)
{
	static const struct {
		int num, den;
		const char *name;
	} A[] = {
		{ 4, 3, "4:3" },
		{ 16, 10, "16:10" },
		{ 16, 9, "16:9" },
	};
	const char *best = A[0].name;
	double err       = 1e9;
	for (int i = 0; i < (int)(sizeof A / sizeof A[0]); i++) {
		const double want = (double)A[i].num / A[i].den;
		const double got  = (double)w / (h ? h : 1);
		const double e    = got > want ? got - want : want - got;
		if (e < err) {
			err  = e;
			best = A[i].name;
		}
	}
	return best;
}

/* A size as the list names it. The widest is CTL_SIZE_WIDEST, which is what
 * the box is sized for, or CTL_MODE_WIDEST where the rows are modes;
 * CTL_SIZE_MAX holds any. An output's name is cut to CTL_OUTPUT_WIDEST's
 * width, which the kernel's names ("HDMI-A-1", "eDP-1") are inside. */
#define CTL_SIZE_WIDEST "2560x1600 (16:10)"
#define CTL_MODE_WIDEST "7680x4320 @ 119.88 Hz"
#define CTL_OUTPUT_WIDEST "Virtual-10"
#define CTL_SIZE_MAX 40

/* The GPU box names the GPU in use by its number, as the startup log and
 * FNL_GPU count them -- a box wide enough for a name would put 112 points
 * more on the floor, past CONTENT_MIN_W's 700 -- and its
 * list names each in full, with its number and its kind, as wide as the
 * widest row, up to CTL_GPU_ROW_MAX bytes. */
#define CTL_GPU_WIDEST "GPU 8"
#define CTL_GPU_ROW_MAX 112
_Static_assert(sizeof ((CtlInfo *)0)->label >= CTL_GPU_ROW_MAX,
			   "a GPU row is cut in ctl_describe()");
/* The longest a row's GPU name is drawn: "NVIDIA GeForce GTX 1050 Ti on
 * nouveau" is 37; with the number, the words and the figure, the row is
 * then within CTL_GPU_ROW_MAX whatever an int prints. */
#define CTL_GPU_NAME_MAX 56
_Static_assert(GPU_LIST_MAX <= 9, "CTL_GPU_WIDEST holds one digit");

/* A refresh as a person reads it: 60, 59.94, 74.97 -- hundredths, and no
 * trailing zero. */
static void ctl_hz(char *buf, size_t n, unsigned int mhz)
{
	const unsigned int c = (mhz + 5) / 10;
	if (c % 100 == 0)
		snprintf(buf, n, "%u", c / 100);
	else if (c % 10 == 0)
		snprintf(buf, n, "%u.%u", c / 100, c % 100 / 10);
	else
		snprintf(buf, n, "%u.%02u", c / 100, c % 100);
}

static void ctl_size_name(char *buf, size_t n, const CtlRes *r)
{
	if (r->mhz) {
		char hz[16];
		ctl_hz(hz, sizeof hz, r->mhz);
		snprintf(buf, n, "%dx%d @ %s Hz", r->w, r->h, hz);
	} else {
		snprintf(buf, n, "%dx%d (%s)", r->w, r->h, ctl_aspect(r->w, r->h));
	}
}

/* ---- what the two threads share -------------------------------------------
 *
 * The state is atomic because both threads touch it. The measurements come
 * from the *published* block because both have to filter the size list to
 * the same length, or a row is drawn where it cannot be clicked. */
#define CTL_CHECKED(a, i) fnl_atomic_load_bool(&(a)->ctl_check[i])
#define CTL_OPEN(a) ((int)fnl_atomic_load_u32(&(a)->ctl_combo_open))
#define CTL_PIN_W(a) ((int)fnl_atomic_load_u32(&(a)->ctl_pin_w))
#define CTL_PIN_H(a) ((int)fnl_atomic_load_u32(&(a)->ctl_pin_h))
#define CTL_HOVER(a) ((int)fnl_atomic_load_u32(&(a)->ctl_combo_hover1) - 1)
#define CTL_FPS_FOCUS(a) fnl_atomic_load_bool(&(a)->ctl_fps_focus)
#define CTL_FPS_FRESH(a) fnl_atomic_load_bool(&(a)->ctl_fps_fresh)
#define CTL_FPS_EDIT(a) fnl_atomic_load_u32(&(a)->ctl_fps_edit)

static void ctl_set_hover(App *a, int row)
{
	fnl_atomic_store_u32(&a->ctl_combo_hover1, (uint32_t)(row + 1));
}

/* A list opening or shutting. Either way no row is under the pointer until
 * it next moves, and the flag is state the frame comparison cannot see. */
static void ctl_set_open(App *a, int which)
{
	fnl_atomic_store_u32(&a->ctl_combo_open, (uint32_t)which);
	ctl_set_hover(a, -1);
	fnl_invalidate(a);
}

/* The window's measurements, taken together under App::lock: read apart, the
 * scale and the output could come from two frames. The floor is read inside
 * it too, because deco_min_window() reads fields deco_apply_custom() writes
 * under this lock from the pump's thread. The GPU in use comes along: one
 * read of the lock where the draw would take it again for the label. */
typedef struct {
	int s120, out_w, out_h, win_h, bar, min_w, min_h;
	int gpu_cur;
} CtlEnv;

/* The measurements, and where `names` is given and the backend lists the
 * outputs it published, those too under the same lock (`*got` -1 where it
 * keeps its own, to be asked through FnlBackendVtbl::outputs). */
static CtlEnv ctl_env_with(const App *a, char (*names)[OUTPUT_NAME_MAX],
						   int *got, int *cur)
{
	App *m = (App *)a; /* the lock is not const */
	CtlEnv e;
	fnl_mutex_lock(&m->lock);
	e.s120    = a->pub_scale120 > 0 ? a->pub_scale120 : 120;
	e.out_w   = a->pub_out_w_pt;
	e.out_h   = a->pub_out_h_pt;
	e.win_h   = a->pub_win_h;
	e.bar     = a->pub_bar_h;
	e.gpu_cur = a->gpu_list_cur;
	deco_min_window(a, false, &e.min_w, &e.min_h);
	if (names) {
		*got = -1;
		if (BACKEND(a)->outputs == backend_published_outputs)
			*got = backend_published_outputs_held(m, names, OUTPUTS_MAX, cur);
	}
	fnl_mutex_unlock(&m->lock);
	/* Before the first frame is published there is nothing to filter against
	 * yet; the bar's own height is the honest stand-in and the output bound
	 * simply does not apply. */
	if (e.bar <= 0)
		e.bar = DECO_TITLEBAR_H;
	return e;
}

static CtlEnv ctl_env(const App *a)
{
	return ctl_env_with(a, NULL, NULL, NULL);
}

/* How many rows of a list fit below the bar: in the window, or in a window
 * of the output's height where that is less -- an output's modes run to
 * thirty, and a 720x400 mode has room for nineteen. A row past the window's
 * bottom is drawn where no press reaches it. Both threads work from the
 * published heights, so both cut the list alike. */
static int ctl_rows_fit(const CtlEnv *e)
{
	int h = e->out_h;
	if (e->win_h > 0 && (h <= 0 || e->win_h < h))
		h = e->win_h;
	if (h <= 0)
		return CTL_MAX_ITEMS;
	const int room = (h - e->bar) / CTL_ITEM_H;
	return room < 1 ? 1 : room < CTL_MAX_ITEMS ? room : CTL_MAX_ITEMS;
}

/* A run of `fit` rows out of `n`, from the top, slid down to hold row `cur`
 * where that is below it; the first row shown. */
static int ctl_rows_first(int n, int fit, int cur)
{
	if (n <= fit || cur < fit)
		return 0;
	return cur - fit + 1 < n - fit ? cur - fit + 1 : n - fit;
}

/* The output's modes, where the window is the output: whole windows and not
 * areas, since a mode is the whole window, and in the backend's order --
 * largest first, fastest first within a size -- cut to the rows that fit.
 * `*now` is the row in force, or -1. */
static int ctl_modes(const App *a, const CtlEnv *e, CtlRes *out, int max,
					 int *now)
{
	FnlMode modes[OUTPUT_MODES_MAX];
	int cur;
	const int got   = BACKEND(a)->modes(a, modes, OUTPUT_MODES_MAX, &cur);
	const int fit   = ctl_rows_fit(e) < max ? ctl_rows_fit(e) : max;
	const int first = ctl_rows_first(got, fit, cur);
	int n           = 0;
	*now            = -1;
	for (int i = first; i < got && n < fit; i++) {
		if (i == cur)
			*now = n;
		out[n].w   = modes[i].w_px;
		out[n].h   = modes[i].h_px;
		out[n].mhz = modes[i].refresh_mhz;
		n++;
	}
	return n;
}

/* The outputs the window can be on, cut to the rows that fit; `*now` the row
 * it is on, or -1. */
static int ctl_outputs(const App *a, const CtlEnv *e,
					   char (*out)[OUTPUT_NAME_MAX], int *now)
{
	char names[OUTPUTS_MAX][OUTPUT_NAME_MAX];
	int cur;
	const int got = BACKEND(a)->outputs(a, names, OUTPUTS_MAX, &cur);
	const int fit =
		ctl_rows_fit(e) < OUTPUTS_MAX ? ctl_rows_fit(e) : OUTPUTS_MAX;
	const int first = ctl_rows_first(got, fit, cur);
	int n           = 0;
	*now            = -1;
	for (int i = first; i < got && n < fit; i++) {
		if (i == cur)
			*now = n;
		memcpy(out[n], names[i], OUTPUT_NAME_MAX);
		n++;
	}
	return n;
}

/* The GPUs the list holds (fnl_gpu_count()), each as a row names it -- its
 * short name and its kind, its renderer where the list holds GPUs of more
 * than one, and its measured frame rate where it is ranked -- cut to the
 * rows that fit; `*now` the row in use, or -1.
 * A GPU that can move to another kernel driver is named alike in each of
 * its rows, by the name it keeps on either driver, with the driver the row
 * draws on: "<GPU> on nouveau" -- each renderer on each driver one row.
 * Read under App::lock in one go, so the rows and `now` are of one list.
 * Rows count from the list's first, so a row is its index. */

static int ctl_gpus(const App *a, const CtlEnv *e, char (*out)[CTL_GPU_ROW_MAX],
					int *now)
{
	App *m = (App *)a; /* the lock is not const */
	GpuEntry list[GPU_LIST_MAX];
	char moving[GPU_NAME_MAX];
	fnl_mutex_lock(&m->lock);
	const int got = a->gpu_list_n;
	*now          = a->gpu_list_cur;
	memcpy(list, a->gpu_list, sizeof list);
	memcpy(moving, a->gpu_driver_gpu, sizeof moving);
	fnl_mutex_unlock(&m->lock);

	const int fit =
		ctl_rows_fit(e) < GPU_LIST_MAX ? ctl_rows_fit(e) : GPU_LIST_MAX;
	const int n = got < fit ? got : fit;
	if (*now >= n)
		*now = -1;
	bool mixed = false;
	for (int i = 1; i < n; i++)
		mixed |= list[i].renderer != list[0].renderer;
	for (int i = 0; i < n; i++) {
		char cut[GPU_NAME_MAX];
		char named[GPU_NAME_MAX + GPU_DRIVER_NAME_MAX + 4];
		const char *name = app_gpu_short(cut, sizeof cut, list[i].name);
		if (list[i].driver[0] && moving[0]) {
			snprintf(named, sizeof named, "%s on %s",
					 app_gpu_short(cut, sizeof cut, moving), list[i].driver);
			name = named;
		}
		/* A ranked entry says its figure, which is what orders the list
		 * (src/core/rank.c). */
		char fps[24] = "";
		if (list[i].fps > 0.0f)
			snprintf(fps, sizeof fps, "  %.0f fps", (double)list[i].fps);
		/* Each part held to a length the row has room for together: the
		 * name to CTL_GPU_NAME_MAX, the kind and renderer words to their
		 * longest ("integrated", "Vulkan"), the figure to its own. */
		char how[32];
		snprintf(how, sizeof how, "%s",
				 app_renderer_name(list[i].renderer));
		if (mixed)
			snprintf(out[i], CTL_GPU_ROW_MAX, "%d  %.*s (%.10s, %.16s)%.12s",
					 i + 1, CTL_GPU_NAME_MAX, name,
					 app_gpu_kind_word(list[i].kind), how, fps);
		else
			snprintf(out[i], CTL_GPU_ROW_MAX, "%d  %.*s (%.10s)%.12s", i + 1,
					 CTL_GPU_NAME_MAX, name, app_gpu_kind_word(list[i].kind),
					 fps);
	}
	return n;
}

/* How many GPUs the renderer lists. The box is in the run once there is a
 * list at all, one GPU included -- drawn dim and inert then, naming the GPU
 * in use -- so the run and the floor (deco_min_window()) do not change with
 * the machine. The atomic and not the list's count under App::lock, which
 * the floor is read with already held (ctl_env()). */
static int ctl_gpu_count(const App *a)
{
	return (int)fnl_atomic_load_u32(&a->gpu_count);
}

/* What the box reads: the GPU in use by its number (CtlEnv::gpu_cur), whose
 * name the list beneath gives -- or no number where none of the list is in
 * use (WARP taken where Direct3D 12 listed nothing). */
static void ctl_gpu_label(int cur, char *buf, size_t n)
{
	if (cur >= 0)
		snprintf(buf, n, "GPU %d", cur + 1);
	else
		snprintf(buf, n, "GPU");
}

/* Bounded by the room the output has and by the published floor. The floor
 * is stated on the *area* and the output on the *window*, so the bar's height
 * is added for one comparison and not the other. */
static int ctl_options_in(const App *a, const CtlEnv *env, CtlRes *out,
						  int max, int *now)
{
	const CtlEnv e = *env;
	*now           = -1;
	if (BACKEND(a)->is_output)
		return ctl_modes(a, &e, out, max, now);
	/* The floor is window geometry; the area's floor is that less the bar. */
	const int area_min_h = e.min_h > e.bar ? e.min_h - e.bar : 1;

	int n = 0;
	for (int i = 0; i < CTL_RES_COUNT && n < max; i++) {
		const int aw = res_window_w_pt(CTL_RES[i].w, e.s120);
		const int ah = res_window_h_pt(CTL_RES[i].h, e.s120, 0);
		if (aw < e.min_w || ah < area_min_h)
			continue;
		if (e.out_w > 0 && (aw > e.out_w || ah + e.bar > e.out_h))
			continue;
		out[n].w   = CTL_RES[i].w;
		out[n].h   = CTL_RES[i].h;
		out[n].mhz = 0;
		n++;
	}
	return n;
}

static int ctl_options(const App *a, CtlRes *out, int max, int *now)
{
	const CtlEnv e = ctl_env(a);
	return ctl_options_in(a, &e, out, max, now);
}

/* ---- layout ---------------------------------------------------------------
 *
 * TEXT_BODY is monospaced and every string measured here is ASCII, so a width
 * is a constant count times the advance. ctl_run_w() is asked on every
 * pointer motion over the bar, through deco_zone_at(). */

#define CTL_LABEL_OF(s) { (s), (int)(sizeof(s) - 1) }
static const struct {
	const char *text;
	int chars;
} CTL_LABEL[CTL_CHECK_COUNT] = {
	CTL_LABEL_OF("VSync"),
	CTL_LABEL_OF("Fs Upsample"),
};

/* Whether a control the caller may leave out was asked for: the descriptor's
 * mask, one bit each (FNL_TITLEBAR_*). Every control is gated here, at the
 * width the layout is built from, so drawing, hit-testing and the floor all
 * agree on which ones are there. */
static bool ctl_wanted(const App *a, uint32_t bit)
{
	return (a->no_titlebar_controls & bit) == 0;
}

/* Whether a checkbox is in the run. Where the window is the output the size
 * list is of display modes and never sets the scene's pin, so *Fs Upsample*
 * would have nothing to hold the scene at but the size already in force:
 * it is left out, and fnl_set_scene_size_px() is how a program pins one
 * there. */
static bool ctl_check_shown(const App *a, int i)
{
	if (!ctl_wanted(a, i == CTL_CHECK_SCALE ? FNL_TITLEBAR_SCALE
											: FNL_TITLEBAR_VSYNC))
		return false;
	return i != CTL_CHECK_SCALE || !BACKEND(a)->is_output;
}

/* A checkbox's width in the run, 0 for one left out. */
static int ctl_check_w(const App *a, int i)
{
	if (!ctl_check_shown(a, i))
		return 0;
	return CTL_CHECK_BOX + CTL_CHECK_GAP +
		   CTL_LABEL[i].chars * text_advance(TEXT_BODY) + CTL_CHECK_PAD;
}

static int ctl_checks_w(const App *a)
{
	int w = 0;
	for (int i = 0; i < CTL_CHECK_COUNT; i++)
		w += ctl_check_w(a, i);
	return w;
}

/* A box wide enough for a label of this many characters. */
static int ctl_box_w(int chars)
{
	return CTL_COMBO_PAD + chars * text_advance(TEXT_BODY) + CTL_COMBO_PAD +
		   CTL_COMBO_ARROW_W + CTL_COMBO_PAD;
}

/* The frame-rate spin box, and the gap after it; neither where the caller
 * left it out. No arrow column: it is typed into or scrolled, so a box is
 * its digits and the pads. */
static int ctl_fps_w(const App *a)
{
	return ctl_wanted(a, FNL_TITLEBAR_FPS)
			   ? 2 * CTL_COMBO_PAD + CTL_FPS_DIGITS * text_advance(TEXT_BODY)
			   : 0;
}

static int ctl_fps_gap(const App *a)
{
	return ctl_wanted(a, FNL_TITLEBAR_FPS) ? CTL_CHECK_PAD : 0;
}

/* Whether the spin box can be typed into or stepped: not while vsync paces
 * the loop, where it names the display's refresh instead (DESIGN *The
 * cap*). */
static bool ctl_fps_enabled(const App *a)
{
	return !fnl_vsync(a);
}

/* Whether the box holds the keyboard now: a field that was clicked into,
 * and whose bar is still the one shown. A window gone to fullscreen or to a
 * caller's own bar loses it, rather than typing where nothing is drawn. The
 * input path's, so the pump's own view of the bar, as deco_hit() reads it. */
bool ctl_fps_editing(const App *a)
{
	return CTL_FPS_FOCUS(a) && ctl_fps_w(a) > 0 &&
		   deco_client(a->is_fullscreen) && !a->deco_custom;
}

/* The same, for the draw and the MCP report, which may not read the pump's
 * is_fullscreen from another thread: both are reached only where the bar is
 * drawn (deco_client() has already answered), so the atomic is the whole
 * question there. */
static bool ctl_fps_focused(const App *a)
{
	return CTL_FPS_FOCUS(a) && ctl_fps_w(a) > 0;
}

/* The number the box shows: the display's refresh while vsync paces the
 * loop -- the "correct refresh rate" the box names automatically -- else
 * the cap in force, in whole hertz and held to the digits it has. */
static uint32_t ctl_fps_value(const App *a)
{
	uint64_t mhz = fnl_atomic_load_u64(&a->fps_cap_mhz);
	if (fnl_vsync(a)) {
		const uint32_t out = fnl_atomic_load_u32(&a->out_refresh_mhz);
		if (out)
			mhz = out;
	}
	const uint64_t hz = (mhz + 500) / 1000;
	return hz > CTL_FPS_MAX ? CTL_FPS_MAX : (uint32_t)hz;
}

/* The digits, which are the edit's while it is being typed into. */
static uint32_t ctl_fps_shown(const App *a)
{
	return ctl_fps_focused(a) ? CTL_FPS_EDIT(a) : ctl_fps_value(a);
}

/* The size box: wide enough for the widest label it can hold. */
static int ctl_combo_w(const App *a)
{
	if (!ctl_wanted(a, FNL_TITLEBAR_MODE))
		return 0;
	return ctl_box_w(BACKEND(a)->is_output ? (int)(sizeof CTL_MODE_WIDEST - 1)
										   : (int)(sizeof CTL_SIZE_WIDEST - 1));
}

/* The antialiasing box, and the gap after it: one box for the three modes
 * and the way out, as wide as its widest name. */
static int ctl_aa_w(const App *a)
{
	return ctl_wanted(a, FNL_TITLEBAR_ANTIALIAS)
			   ? ctl_box_w((int)(sizeof CTL_AA_WIDEST - 1))
			   : 0;
}

static int ctl_aa_gap(const App *a)
{
	return ctl_wanted(a, FNL_TITLEBAR_ANTIALIAS) ? CTL_CHECK_PAD : 0;
}

/* The output box with the gap after it. */
static int ctl_output_room(void)
{
	return ctl_box_w((int)(sizeof CTL_OUTPUT_WIDEST - 1)) + CTL_CHECK_PAD;
}

/* The GPU box, and the gap after it; neither before a renderer has listed
 * its GPUs. */
static int ctl_gpu_w(const App *a)
{
	return ctl_wanted(a, FNL_TITLEBAR_GPU) && ctl_gpu_count(a) > 0
			   ? ctl_box_w((int)(sizeof CTL_GPU_WIDEST - 1))
			   : 0;
}

static int ctl_gpu_gap(const App *a)
{
	return ctl_wanted(a, FNL_TITLEBAR_GPU) && ctl_gpu_count(a) > 0
			   ? CTL_CHECK_PAD
			   : 0;
}

/* The run as the floor holds it (deco_min_window()): the output box in it
 * only where the window is the output. */
int ctl_run_w(const App *a)
{
	/* Only where the box is wanted: ctl_output_w() draws none otherwise,
	 * and an empty stretch in the run would answer presses as the size
	 * box's. */
	const bool out = BACKEND(a)->is_output && ctl_wanted(a, FNL_TITLEBAR_OUTPUT);
	return ctl_checks_w(a) + ctl_fps_w(a) + ctl_fps_gap(a) + ctl_aa_w(a) +
		   ctl_aa_gap(a) + (out ? ctl_output_room() : 0) + ctl_gpu_w(a) +
		   ctl_gpu_gap(a) + ctl_combo_w(a);
}

/* Whether the output box is in the run of a window w wide. Where the window
 * is the output, always, and the floor holds it. Under a window server it
 * is the one control that gives way: with the box the floor would pass
 * CONTENT_MIN_W's 700, the size a caller is told it may ask for (DESIGN
 * *The size floor*). So it joins the run where the
 * window has room for it beside the rest, and the floor is the run
 * without it. */
static bool ctl_output_in(const App *a, int w)
{
	if (!ctl_wanted(a, FNL_TITLEBAR_OUTPUT))
		return false;
	return BACKEND(a)->is_output || w >= DECO_MIN_W + DECO_BTN_GROUP_GAP +
											 ctl_run_w(a) + ctl_output_room();
}

/* The output box, and the gap after it; neither where it gave way. */
static int ctl_output_w(const App *a, int w)
{
	return ctl_output_in(a, w) ? ctl_box_w((int)(sizeof CTL_OUTPUT_WIDEST - 1))
							   : 0;
}

static int ctl_output_gap(const App *a, int w)
{
	return ctl_output_in(a, w) ? CTL_CHECK_PAD : 0;
}

int ctl_run_w_at(const App *a, int w)
{
	return ctl_run_w(a) + (!BACKEND(a)->is_output && ctl_output_in(a, w)
							   ? ctl_output_room()
							   : 0);
}

/* Where each box starts, from the run's left edge. The spin box comes
 * before the antialiasing box, so the two figures it names -- the cap and
 * the checkbox that replaces it with the refresh -- are read together. */
static int ctl_fps_x(const App *a, int rx)
{
	return rx + ctl_checks_w(a);
}

static int ctl_aa_x(const App *a, int rx)
{
	return ctl_fps_x(a, rx) + ctl_fps_w(a) + ctl_fps_gap(a);
}

static int ctl_output_x(const App *a, int rx)
{
	return ctl_aa_x(a, rx) + ctl_aa_w(a) + ctl_aa_gap(a);
}

static int ctl_gpu_x(const App *a, int w, int rx)
{
	return ctl_output_x(a, rx) + ctl_output_w(a, w) + ctl_output_gap(a, w);
}

static int ctl_size_x(const App *a, int w, int rx)
{
	return ctl_gpu_x(a, w, rx) + ctl_gpu_w(a) + ctl_gpu_gap(a);
}

int ctl_run_x(const App *a, int w)
{
	int min_x, max_x, full_x, close_x, by;
	bool btn_vis;
	deco_button_rects(a, w, &min_x, &max_x, &full_x, &close_x, &by, &btn_vis);

	const int x = full_x - DECO_BTN_GROUP_GAP - ctl_run_w_at(a, w);
	return btn_vis && x > DECO_BTN_MARGIN ? x : -1;
}

/* Where the run sits: right-to-left from just left of the window buttons.
 * Its place in the give-way chain is stated at deco_reserved_rect(). */
static bool ctl_run_rect(const App *a, int w, int *x, int *y, int *rw, int *rh)
{
	int min_x, max_x, full_x, close_x, by;
	bool btn_vis;
	deco_button_rects(a, w, &min_x, &max_x, &full_x, &close_x, &by, &btn_vis);

	*rw = ctl_run_w_at(a, w);
	*rh = DECO_ITEM_H;
	*y  = by;
	*x  = ctl_run_x(a, w);
	return *x >= 0;
}

/* How many sizes survive the filter. With none the drop-down is drawn dim
 * and is inert. */
static int ctl_size_count(const App *a)
{
	CtlRes opts[CTL_MAX_ITEMS];
	int now;
	return ctl_options(a, opts, CTL_MAX_ITEMS, &now);
}

/* The rows the box would offer of a list of `got`: what fits under the bar.
 * The frame path takes the list once and asks this of it, rather than
 * walking the backend's list a second time for the same answer. */
static int ctl_output_rows(const CtlEnv *e, int got)
{
	const int fit =
		ctl_rows_fit(e) < OUTPUTS_MAX ? ctl_rows_fit(e) : OUTPUTS_MAX;
	return got < fit ? got : fit;
}

/* How many outputs the box offers. With one there is nowhere to move to,
 * and where the backend moves only a fullscreen window -- Wayland's, whose
 * bar is never shown then -- nothing the bar can move; either way the box
 * is drawn dim and is inert, naming the output the window is on. */
static int ctl_output_count(const App *a)
{
	if (BACKEND(a)->outputs_fullscreen_only)
		return 0;
	const CtlEnv e = ctl_env(a);
	char names[OUTPUTS_MAX][OUTPUT_NAME_MAX];
	int cur;
	const int got = BACKEND(a)->outputs(a, names, OUTPUTS_MAX, &cur);
	return ctl_output_rows(&e, got);
}

/* Whether a checkbox can act. Vsync is a knob of the swapchain and needs
 * nothing; the scaling box needs the offscreen target and a size to hold.
 * `n_sizes` is passed in because the frame path has already built the list,
 * and filtering it again is another crossing of App::lock. */
static bool ctl_check_enabled(const App *a, int i, int n_sizes)
{
	if (i == CTL_CHECK_VSYNC)
		return true;
	const FnlRendererVtbl *r = renderer_any(a);
	if (!r || !r->offscreen_scene)
		return false;
	return n_sizes > 0;
}

/* The modes the antialiasing box offers, as FnlAntialias values, in the
 * box's order -- none first -- and how many. Only those that would be drawn:
 * FSAA needs a sample count worth having, TAAU a renderer that does it, and
 * MLAA no supersampling, which stands in for it (aa_resolve()). None at all
 * without the offscreen target, which every mode needs, and the box is then
 * dim and inert. `*now` is the row in force. */
static int ctl_aa_modes(const App *a, FnlAntialias *out, int *now)
{
	const FnlRendererVtbl *r = renderer_any(a);
	int n = 0;
	*now  = -1;
	if (!r || !r->offscreen_scene)
		return 0;
	const FnlAntialias cur = fnl_antialias(a);
	for (int m = 0; m < CTL_AA_COUNT; m++) {
		if (m == (int)FNL_AA_MSAA && r->max_samples(a) <= 1)
			continue;
		if (m == (int)FNL_AA_MLAA &&
			fnl_atomic_load_u32(&a->ss_pct) > (uint32_t)FNL_SS_PCT_MIN)
			continue;
		if (m == (int)FNL_AA_TAAU && !r->temporal_upscale)
			continue;
		if (cur == (FnlAntialias)m)
			*now = n;
		out[n++] = (FnlAntialias)m;
	}
	return n;
}

static int ctl_aa_count(const App *a)
{
	FnlAntialias modes[CTL_AA_COUNT];
	int now;
	return ctl_aa_modes(a, modes, &now);
}

/* ---- what the box reads out ----------------------------------------------
 *
 * The size the scene is held at while the tick is on, and the presentable
 * area's while it is off. The size in force rather than the one picked: a pin
 * larger than the area is refused, and the box must not claim it. */
static void ctl_combo_label(const App *a, const FnlDrawState *ds, int area_w,
							int area_h, char *buf, size_t n)
{
	/* Where the list is of modes, the box names the mode: the scene size is
	 * the checkbox's to show, and the mode is what the list picks. */
	if (BACKEND(a)->is_output) {
		FnlMode m;
		if (fnl_mode_current(a, &m)) {
			const CtlRes r = { m.w_px, m.h_px, m.refresh_mhz };
			ctl_size_name(buf, n, &r);
			return;
		}
	}
	/* The base's and not the render grid's, which supersampling enlarges
	 * past what the list picks. */
	int w = ds->scene_w > 0 ? a->scene_base.w : 0, h = a->scene_base.h;
	if (!CTL_CHECKED(a, CTL_CHECK_SCALE) || w <= 0) {
		w = area_w;
		h = area_h;
	}
	/* The ratio only for a size the list itself offers: ctl_aspect() names the
	 * nearest of three for any size at all, and calling a dragged 1000x700
	 * "4:3" would be the box stating something the window is not. */
	for (int i = 0; i < CTL_RES_COUNT; i++)
		if (CTL_RES[i].w == w && CTL_RES[i].h == h) {
			const CtlRes r = { w, h, 0 };
			ctl_size_name(buf, n, &r);
			return;
		}
	snprintf(buf, n, "%dx%d", w, h);
}

/* The output box names the output the window is on as its list names it,
 * so the row marked below the box and the box agree; and follows it, a
 * move by the bar, by fnl_request_output() or by the window server alike,
 * since the backend publishes the list whenever the window changes output.
 * fnl_output_name() where the list has no row for it yet: on Wayland that
 * name is every output the window covers, which the box would cut. */
static void ctl_output_label(const App *a, char (*names)[OUTPUT_NAME_MAX],
							 int got, int cur, char *buf, size_t n)
{
	snprintf(buf, n, "%s",
			 cur >= 0 && cur < got ? names[cur] : fnl_output_name(a));
}

/* ---- drawing ------------------------------------------------------------- */

/* Whether box `i` is ticked. Vsync shows the knob itself, whoever set it
 * (fnl_set_vsync() invalidates, so the frame that follows draws it). The
 * scaling box keeps a tick of its own: the size it holds is the drop-down's
 * pick, which the library's state does not record. */
static bool ctl_ticked(const App *a, int i)
{
	if (i == CTL_CHECK_VSYNC)
		return fnl_vsync(a);
	return CTL_CHECKED(a, i);
}

static void ctl_draw_check(App *a, int i, int x, int y, int h, bool ticked,
						   bool enabled, bool focused)
{
	const bool on     = ticked && enabled;
	const bool live   = enabled && focused;
	const float *edge = a->pal[live ? COL_LINE_ON : COL_LINE_OFF];
	const float *ink  = a->pal[live ? COL_ICON_ON : COL_CTL_DIM];
	/* A tick on an unfocused bar is still a tick, so it keeps its mark and
	 * takes the same unfocused ink the button icons do. */
	const float *lit = a->pal[focused ? COL_CTL_LIVE : COL_ICON_OFF];

	const int bx = x;
	const int by = y + (h - CTL_CHECK_BOX) / 2;
	overlay_box(a, (float)bx + 0.5f, (float)by + 0.5f,
				(float)(bx + CTL_CHECK_BOX) - 0.5f,
				(float)(by + CTL_CHECK_BOX) - 0.5f, 1.2f, on ? lit : edge);

	if (on)
		overlay_elbow(a, (float)bx + 2.5f, (float)by + 6.0f, (float)bx + 5.0f,
					  (float)by + 8.8f, (float)bx + 9.5f, (float)by + 3.0f,
					  1.6f, lit);

	text_draw(a, bx + CTL_CHECK_BOX + CTL_CHECK_GAP,
			  y + (h - text_height(TEXT_BODY)) / 2, TEXT_BODY, on ? lit : ink,
			  CTL_LABEL[i].text);
}

/* `label` cut to `cols` columns, at a whole character: the body face is one
 * advance a character, so a column is a character and not a byte -- or two of
 * them, for one of the program's own (text_columns()). */
static void ctl_cut(char *out, size_t size, const char *label, int cols)
{
	size_t n = 0;
	while (*label && cols > 0) {
		uint32_t cp;
		const char *next = utf8_next(label, &cp);
		const size_t k   = (size_t)(next - label);
		cols -= text_columns(cp, TEXT_BODY);
		if (n + k >= size || cols < 0)
			break;
		memcpy(out + n, label, k);
		n += k;
		label = next;
	}
	out[n] = '\0';
}

/* A box. What it drops down is ctl_draw_popup() below, and the two are
 * drawn at opposite ends of the frame -- see the note there. The label is
 * cut to the box: an output's name is the kernel's, and could be long. */
static void ctl_draw_combo(App *a, int x, int y, int w, int h,
						   const char *label, bool active)
{
	const float *ink  = a->pal[active ? COL_ICON_ON : COL_CTL_DIM];
	const float *line = a->pal[COL_LINE_ON];

	overlay_rect(a, x, y, w, h, a->pal[COL_CTL_BOX]);
	overlay_frame(a, x, y, w, h, line);

	char cut[CTL_SIZE_MAX];
	const int fits =
		(w - 3 * CTL_COMBO_PAD - CTL_COMBO_ARROW_W) / text_advance(TEXT_BODY);
	ctl_cut(cut, sizeof cut, label, fits);
	text_draw(a, x + CTL_COMBO_PAD, y + (h - text_height(TEXT_BODY)) / 2,
			  TEXT_BODY, ink, cut);

	/* The little triangle, pointing the way the list will go. One bend rather
	 * than two strokes meeting at the apex, which would blend twice there and
	 * leave a bright dot on the tip (see draw_decorations). */
	const float ax = (float)(x + w - CTL_COMBO_PAD - CTL_COMBO_ARROW_W);
	const float ay = (float)(y + h / 2 - 1);
	overlay_elbow(a, ax, ay, ax + 3.0f, ay + 3.5f, ax + 6.0f, ay, 1.4f, ink);
}

/* The frame-rate spin box: the number, right-aligned, and a caret after it
 * while it is typed into. Typed into or scrolled; there are no arrows, which
 * were too small to hit and took a column the floor counts. Dim and inert
 * while vsync is on: the box then names the display's refresh, which is not
 * the cap it would write. */
static void ctl_draw_fps(App *a, int x, int y, int w, int h, bool active)
{
	const bool on     = ctl_fps_enabled(a);
	const bool focus  = ctl_fps_focused(a) && active;
	const float *line = a->pal[COL_LINE_ON];
	const float *ink  = a->pal[COL_CTL_DIM];
	if (on)
		ink = a->pal[focus ? COL_CTL_LIVE : active ? COL_ICON_ON : COL_CTL_DIM];

	overlay_rect(a, x, y, w, h, a->pal[COL_CTL_BOX]);
	overlay_frame(a, x, y, w, h, line);

	char num[8];
	snprintf(num, sizeof num, "%u", ctl_fps_shown(a));
	const int n  = (int)strlen(num);
	const int tx = x + w - CTL_COMBO_PAD - n * text_advance(TEXT_BODY);
	text_draw(a, tx, y + (h - text_height(TEXT_BODY)) / 2, TEXT_BODY, ink, num);
	if (focus)
		overlay_rect(a, tx + n * text_advance(TEXT_BODY) + 1, y + 4, 1, h - 8,
					 ink);
}

/* From draw_decorations(), with the bar already painted. Draws nothing when
 * the run was refused, which only a window below its floor can see. */
void ctl_draw(App *a, const FnlDrawState *ds, int win_w, int area_w, int area_h)
{
	int rx, ry, rw, rh;
	if (!ctl_run_rect(a, win_w, &rx, &ry, &rw, &rh))
		return;

	/* The measurements, the GPU in use and the published outputs at once:
	 * each read apart is App::lock. */
	const bool outs = ctl_output_w(a, win_w) > 0;
	char names[OUTPUTS_MAX][OUTPUT_NAME_MAX];
	int got = -1, cur = -1;
	const CtlEnv e = ctl_env_with(a, outs ? names : NULL, &got, &cur);
	CtlRes opts[CTL_MAX_ITEMS];
	int now;
	const int n = ctl_options_in(a, &e, opts, CTL_MAX_ITEMS, &now);

	int x = rx;
	for (int i = 0; i < CTL_CHECK_COUNT; i++) {
		if (!ctl_check_shown(a, i))
			continue;
		ctl_draw_check(a, i, x, ry, rh, ctl_ticked(a, i),
					   ctl_check_enabled(a, i, n), ds->is_active);
		x += ctl_check_w(a, i);
	}
	if (ctl_fps_w(a) > 0)
		ctl_draw_fps(a, ctl_fps_x(a, rx), ry, ctl_fps_w(a), rh, ds->is_active);
	/* The antialiasing mode the frame was latched with, whoever set it -- a
	 * mode the caller chose with fnl_set_antialias() reads here too -- and
	 * "No AA" where the renderer refused it at this size. */
	const int aa = (int)app_aa_in_force(a, ds->aa);
	if (ctl_aa_w(a) > 0)
		ctl_draw_combo(a, ctl_aa_x(a, rx), ry, ctl_aa_w(a), rh,
					   CTL_AA_NAME[aa >= 0 && aa < CTL_AA_COUNT ? aa : 0],
					   ds->is_active && ctl_aa_count(a) > 0);
	if (outs) {
		/* The list once, for the name and for the count: the backend's
		 * answer is a lock and up to OUTPUTS_MAX names copied, and the
		 * frame path asked for it twice; taken with the measurements
		 * where the backend lists what it published. */
		if (got < 0)
			got = BACKEND(a)->outputs(a, names, OUTPUTS_MAX, &cur);
		char on[OUTPUT_NAME_MAX];
		ctl_output_label(a, names, got, cur, on, sizeof on);
		const int rows =
			BACKEND(a)->outputs_fullscreen_only ? 0 : ctl_output_rows(&e, got);
		ctl_draw_combo(a, ctl_output_x(a, rx), ry, ctl_output_w(a, win_w), rh,
					   on, ds->is_active && rows > 1);
	}
	if (ctl_gpu_w(a) > 0) {
		char gpu[CTL_SIZE_MAX];
		ctl_gpu_label(e.gpu_cur, gpu, sizeof gpu);
		ctl_draw_combo(a, ctl_gpu_x(a, win_w, rx), ry, ctl_gpu_w(a), rh, gpu,
					   ds->is_active && ctl_gpu_count(a) > 1);
	}
	/* Where FNL_TITLEBAR_MODE leaves the box out it has no width, and a
	 * zero-width frame and its arrow would be drawn over the box beside
	 * it; the output and GPU boxes above are gated the same way. */
	if (ctl_combo_w(a) > 0) {
		char label[CTL_SIZE_MAX];
		ctl_combo_label(a, ds, area_w, area_h, label, sizeof label);
		ctl_draw_combo(a, ctl_size_x(a, win_w, rx), ry, ctl_combo_w(a), rh,
					   label, ds->is_active && n > 0);
	}
}

/* The open list: which box it drops from, where, and its rows as text.
 * One function for the draw and both hit tests, so a row is drawn exactly
 * where it is clicked. False when no list is open or it has no rows. */
typedef struct {
	int which;           /* CTL_OPEN_SIZE, _OUTPUT, _GPU or _AA */
	int x, y, w, n, now; /* `now` the row in force, or -1 */
	CtlRes size[CTL_MAX_ITEMS];
	char name[OUTPUTS_MAX][OUTPUT_NAME_MAX];
	/* The GPU box's rows: gpu_n GPUs, and after them, unnumbered, the
	 * calibration the ranking offers (app_rank_recalibrates()). */
	char gpu[GPU_LIST_MAX + 1][CTL_GPU_ROW_MAX];
	int gpu_n;
	/* The antialiasing box's rows, as FnlAntialias values. */
	FnlAntialias aa[CTL_AA_COUNT];
} CtlList;

/* A list as wide as its widest row of `widest` characters where that is
 * wider than its box: it hangs from the box's right edge and grows to the
 * left, kept inside the window. A GPU's name is wider than its box, and so
 * is a monitor's where AppKit names it ("Built-in Retina Display"). */
static void ctl_list_hang(CtlList *l, int win_w, int box_x, int box_w,
						  int widest)
{
	l->w = 2 * CTL_ITEM_PAD + widest * text_advance(TEXT_BODY);
	if (l->w < box_w)
		l->w = box_w;
	l->x = box_x + box_w - l->w;
	if (l->x < 0) {
		/* Grown left from the box's right edge, held to the window: one
		 * wider than it starts at the left edge and is no wider than the
		 * window, which is the width the hit test reads too -- a press
		 * anywhere across a list hanging off the edge would otherwise
		 * pick a row it cannot be seen in. */
		l->x = 0;
		if (l->w > win_w)
			l->w = win_w;
	}
}

/* The key the drawn list is published under (App::ctl_pop_key): the list
 * and the window's width, never 0 for an open list. */
static uint32_t ctl_pop_key(int which, int win_w)
{
	return (uint32_t)which | (uint32_t)win_w << 4;
}

static bool ctl_list(const App *a, int win_w, CtlList *l)
{
	l->which = CTL_OPEN(a);
	if (l->which == CTL_SHUT)
		return false;
	int rx, ry, rw, rh;
	if (!ctl_run_rect(a, win_w, &rx, &ry, &rw, &rh))
		return false;
	l->y = ry + rh;
	if (l->which == CTL_OPEN_OUTPUT) {
		/* The box gave way while its list was open: a window narrowed
		 * under it. */
		if (ctl_output_w(a, win_w) <= 0)
			return false;
		const CtlEnv e = ctl_env(a);
		l->n           = ctl_outputs(a, &e, l->name, &l->now);
		int widest     = 0;
		for (int i = 0; i < l->n; i++) {
			const int c = (int)strlen(l->name[i]);
			widest      = c > widest ? c : widest;
		}
		if (widest > CTL_GPU_ROW_MAX - 1) /* what a row is drawn from */
			widest = CTL_GPU_ROW_MAX - 1;
		ctl_list_hang(l, win_w, ctl_output_x(a, rx),
					  ctl_output_w(a, win_w), widest);
	} else if (l->which == CTL_OPEN_AA) {
		/* No box, no list, as for the size box below. */
		if (ctl_aa_w(a) <= 0)
			return false;
		l->n = ctl_aa_modes(a, l->aa, &l->now);
		ctl_list_hang(l, win_w, ctl_aa_x(a, rx), ctl_aa_w(a),
					  (int)(sizeof CTL_AA_WIDEST - 1));
	} else if (l->which == CTL_OPEN_GPU) {
		/* No box, no list, as for the branches above. */
		if (ctl_gpu_w(a) <= 0)
			return false;
		const CtlEnv e = ctl_env(a);
		l->n = l->gpu_n = ctl_gpus(a, &e, l->gpu, &l->now);
		/* The ranking measured again, where it is the library's to
		 * measure: a row of its own after the GPUs, with no number, so a
		 * GPU's row is its place in the list as before. */
		if (l->n > 0 && app_rank_recalibrates(a) && l->n < ctl_rows_fit(&e))
			snprintf(l->gpu[l->n++], CTL_GPU_ROW_MAX,
					 "   Recalibrate: this "
					 "display now, the others when shown");
		int widest = 0;
		for (int i = 0; i < l->n; i++) {
			const int c = (int)strlen(l->gpu[i]);
			widest      = c > widest ? c : widest;
		}
		ctl_list_hang(l, win_w, ctl_gpu_x(a, win_w, rx), ctl_gpu_w(a),
					  widest);
	} else {
		/* No box, no list: one of no width would still hold every press
		 * (ctl_modal()) where nothing is seen. */
		if (ctl_combo_w(a) <= 0)
			return false;
		l->x = ctl_size_x(a, win_w, rx);
		l->w = ctl_combo_w(a);
		const CtlEnv e = ctl_env(a);
		l->n = ctl_options_in(a, &e, l->size, CTL_MAX_ITEMS, &l->now);
		/* A window too short for every size: the largest that fit are
		 * kept, the run a short window is most likely to want, and the
		 * rows are all where a press reaches them. A display mode list is
		 * cut already (ctl_modes()). */
		const int fit = ctl_rows_fit(&e);
		if (!BACKEND(a)->is_output && l->n > fit) {
			const int cut = l->n - fit;
			memmove(l->size, l->size + cut, sizeof l->size[0] * (size_t)fit);
			l->n = fit;
		}
		/* The row in force is the mode's where the rows are modes. Under a
		 * window server it is the size pinned: the box above shows the area
		 * while the tick is off, so nothing else marks it. */
		if (!BACKEND(a)->is_output) {
			l->now = -1;
			for (int i = 0; i < l->n; i++)
				if (CTL_PIN_W(a) == l->size[i].w &&
					CTL_PIN_H(a) == l->size[i].h)
					l->now = i;
		}
	}
	return l->n > 0;
}

/* The open list, drawn from the end of draw_overlay() rather than with the
 * bar. "Over" is an append order here -- each kind of primitive is one draw
 * -- and the bar is painted before on_overlay runs, so a list drawn with it
 * would sit under the application's drawing while still owning every press
 * (see ctl_modal). The three flushes below issue everything appended so
 * far, which is what puts the list on top: the glyphs as well, or the
 * application's text, drawn after every background, shows through the
 * list's. */
FnlResult ctl_draw_popup(App *a, const FnlDrawState *ds, int win_w)
{
	/* The two conditions draw_decorations() returns on, restated because this
	 * is reached from the frame rather than from inside it: there is no list
	 * without a bar of ours for it to drop out of. One open as the bar went
	 * -- into fullscreen, or to the caller's own -- is put away here rather
	 * than coming back with the bar: nothing could be pressed on it while
	 * it was gone, so nothing races the store. No re-record: the frame
	 * already draws no list. */
	/* No list drawn until the one below is: the hover reads the rows
	 * themselves meanwhile (ctl_popup_hover()). */
	fnl_atomic_store_u32(&a->ctl_pop_key, 0);
	if (ds->custom_bar || !deco_client(ds->is_fullscreen)) {
		if (CTL_OPEN(a) != CTL_SHUT) {
			fnl_atomic_store_u32(&a->ctl_combo_open, (uint32_t)CTL_SHUT);
			ctl_set_hover(a, -1);
		}
		return FNL_OK;
	}
	if (!CTL_OPEN(a))
		return FNL_OK;

	static FNL_THREAD_LOCAL CtlList l; /* 2.6 KiB: not on the stack */
	if (!ctl_list(a, win_w, &l)) {
		/* The box it drops from gave way, or no row could be built: put the
		 * list away as the bar's own case above does, or the window stays
		 * modal on an invisible list and the next press is the dismissing
		 * click rather than the caller's. The frame draws no list, so
		 * nothing is owed a re-record. */
		if (CTL_OPEN(a) != CTL_SHUT) {
			fnl_atomic_store_u32(&a->ctl_combo_open, (uint32_t)CTL_SHUT);
			ctl_set_hover(a, -1);
		}
		return FNL_OK;
	}

	const int x = l.x, w = l.w, ly = l.y, n = l.n;
	const float *line = a->pal[COL_LINE_ON];
	if (x >= 0 && w >= 0 && ly >= 0 && x <= 0xffff && w <= 0xffff &&
		ly <= 0xffff && n <= 0xffff && win_w > 0) {
		fnl_atomic_store_u32(&a->ctl_pop_xw,
							 (uint32_t)x | (uint32_t)w << 16);
		fnl_atomic_store_u32(&a->ctl_pop_yn,
							 (uint32_t)ly | (uint32_t)n << 16);
		fnl_atomic_store_u32(&a->ctl_pop_key, ctl_pop_key(l.which, win_w));
	}

	overlay_flush_rects(a);
	overlay_flush_shapes(a);
	const FnlResult rc = text_end(a);

	overlay_rect(a, x, ly, w, n * CTL_ITEM_H, a->pal[COL_CTL_BOX]);
	for (int i = 0; i < n; i++) {
		const int iy = ly + i * CTL_ITEM_H;
		if (i == CTL_HOVER(a))
			overlay_rect(a, x + 1, iy, w - 2, CTL_ITEM_H,
						 a->pal[COL_CTL_HILITE]);

		char item[CTL_GPU_ROW_MAX];
		bool picked;
		if (l.which == CTL_OPEN_OUTPUT) {
			snprintf(item, sizeof item, "%.*s", (int)sizeof item - 1,
					 l.name[i]);
			picked = i == l.now;
		} else if (l.which == CTL_OPEN_GPU) {
			snprintf(item, sizeof item, "%s", l.gpu[i]);
			picked = i == l.now;
		} else if (l.which == CTL_OPEN_AA) {
			snprintf(item, sizeof item, "%s", CTL_AA_NAME[l.aa[i]]);
			picked = i == l.now;
		} else {
			ctl_size_name(item, sizeof item, &l.size[i]);
			picked = i == l.now;
		}
		text_draw(a, x + CTL_ITEM_PAD,
				  iy + (CTL_ITEM_H - text_height(TEXT_BODY)) / 2, TEXT_BODY,
				  a->pal[picked ? COL_CTL_LIVE : COL_ICON_ON], item);
	}
	overlay_rect(a, x, ly, 1, n * CTL_ITEM_H, line);
	overlay_rect(a, x + w - 1, ly, 1, n * CTL_ITEM_H, line);
	overlay_rect(a, x, ly + n * CTL_ITEM_H - 1, w, 1, line);
	return rc;
}

/* ---- the hit test --------------------------------------------------------
 *
 * Two entry points, because the open list is the one thing here that leaves
 * the titlebar's band: ctl_hit() for points in the band, ctl_popup_hit() for
 * a list that floats over the whole window. */

/* Which control is at a point in the band. -1 for none, 0..CTL_CHECK_COUNT-1
 * for a checkbox, CTL_HIT_SIZE for the size box, CTL_HIT_OUTPUT for the
 * output box, CTL_HIT_GPU for the GPU box, CTL_HIT_AA for the
 * antialiasing box, CTL_HIT_FPS for the frame-rate spin box. */
int ctl_hit(const App *a, int win_w, int x, int y)
{
	int rx, ry, rw, rh;
	if (!ctl_run_rect(a, win_w, &rx, &ry, &rw, &rh))
		return -1;
	if (y < ry || y >= ry + rh || x < rx || x >= rx + rw)
		return -1;

	int cx = rx;
	for (int i = 0; i < CTL_CHECK_COUNT; i++) {
		const int cw = ctl_check_w(a, i);
		if (cw && x >= cx && x < cx + cw - CTL_CHECK_PAD) /* pad not live */
			return i;
		cx += cw;
	}
	const int fx = ctl_fps_x(a, rx);
	if (x >= fx && x < fx + ctl_fps_w(a))
		return CTL_HIT_FPS;
	const int ax = ctl_aa_x(a, rx);
	if (x >= ax && x < ax + ctl_aa_w(a))
		return CTL_HIT_AA;
	const int ox = ctl_output_x(a, rx);
	if (x >= ox && x < ox + ctl_output_w(a, win_w))
		return CTL_HIT_OUTPUT;
	const int gx = ctl_gpu_x(a, win_w, rx);
	if (x >= gx && x < gx + ctl_gpu_w(a))
		return CTL_HIT_GPU;
	return x >= ctl_size_x(a, win_w, rx) ? CTL_HIT_SIZE : -1;
}

/* The bar's controls and window buttons as the MCP port reports them: name,
 * rectangle in window points, whether it acts, and a checkbox's tick (-1 for
 * what has none). The same functions as the draw and the hit test, so a
 * rectangle is where a press lands. Empty where the library draws no bar
 * (fullscreen, a caller's own). Any thread. */
int ctl_describe(const App *a, int win_w, CtlInfo *out, int max)
{
	static const char *const CHECK_NAME[CTL_CHECK_COUNT] = {
		"vsync", "fs_upsample"
	};
	int n = 0;
	if (!deco_client(fnl_is_fullscreen(a)) || fnl_titlebar_owned(a))
		return 0;

#define PUT(nm, X, Y, W, H, EN, ON)                                           \
	do {                                                                      \
		if (n < max)                                                          \
			out[n++] = (CtlInfo){ .name = (nm), .x = (X), .y = (Y), .w = (W),   \
								  .h = (H), .enabled = (EN), .on = (ON) };     \
	} while (0)

	int min_x, max_x, full_x, close_x, by;
	bool btn_vis;
	deco_button_rects(a, win_w, &min_x, &max_x, &full_x, &close_x, &by,
					  &btn_vis);
	if (btn_vis) {
		PUT("fullscreen", full_x, by, DECO_BTN_W, DECO_BTN_H, true, -1);
		if (min_x >= 0) {
			PUT("minimize", min_x, by, DECO_BTN_W, DECO_BTN_H, true, -1);
			PUT("maximize", max_x, by, DECO_BTN_W, DECO_BTN_H, true, -1);
		}
		PUT("close", close_x, by, DECO_BTN_W, DECO_BTN_H, true, -1);
	}

	int rx, ry, rw, rh;
	if (!ctl_run_rect(a, win_w, &rx, &ry, &rw, &rh))
		return n;
	CtlRes opts[CTL_MAX_ITEMS];
	int now;
	const int n_sizes = ctl_options(a, opts, CTL_MAX_ITEMS, &now);
	int x = rx;
	for (int i = 0; i < CTL_CHECK_COUNT; i++) {
		if (!ctl_check_shown(a, i))
			continue;
		PUT(CHECK_NAME[i], x, ry, ctl_check_w(a, i) - CTL_CHECK_PAD, rh,
			ctl_check_enabled(a, i, n_sizes), ctl_ticked(a, i));
		x += ctl_check_w(a, i);
	}
	/* The spin box reports the number as its label, since `on` is a
	 * checkbox's tick and this is not one. */
	if (ctl_fps_w(a) > 0 && n < max) {
		CtlInfo *o = &out[n++];
		*o         = (CtlInfo){ .name = "fps", .x = ctl_fps_x(a, rx), .y = ry,
								.w = ctl_fps_w(a), .h = rh,
								.enabled = ctl_fps_enabled(a), .on = -1 };
		snprintf(o->label, sizeof o->label, "%u", ctl_fps_shown(a));
	}
	/* The box names the mode in force as its list does: `on` is that
	 * mode's value, FNL_AA_NONE (0) included. */
	if (ctl_aa_w(a) > 0)
		PUT("aa", ctl_aa_x(a, rx), ry, ctl_aa_w(a), rh, ctl_aa_count(a) > 0,
			(int)fnl_antialias(a));
	if (ctl_output_w(a, win_w) > 0)
		PUT("output", ctl_output_x(a, rx), ry, ctl_output_w(a, win_w), rh,
			ctl_output_count(a) > 1, -1);
	if (ctl_gpu_w(a) > 0)
		PUT("gpu", ctl_gpu_x(a, win_w, rx), ry, ctl_gpu_w(a), rh,
			ctl_gpu_count(a) > 1, -1);
	if (ctl_combo_w(a) > 0)
		PUT("size", ctl_size_x(a, win_w, rx), ry, ctl_combo_w(a), rh,
			n_sizes > 0, -1);
#undef PUT

	/* The open list floats over the window and owns every press
	 * (ctl_modal()), so its rows are what there is to hit while it is up. */
	static FNL_THREAD_LOCAL CtlList l;
	if (CTL_OPEN(a) != CTL_SHUT && ctl_list(a, win_w, &l)) {
		static const char *const ROW[] = { "", "size_row", "output_row",
										   "gpu_row", "aa_row" };
		for (int i = 0; i < l.n && n < max; i++) {
			CtlInfo *o = &out[n++];
			*o = (CtlInfo){ .name = ROW[l.which], .x = l.x,
							.y = l.y + i * CTL_ITEM_H, .w = l.w,
							.h = CTL_ITEM_H, .enabled = true,
							.on = i == l.now };
			if (l.which == CTL_OPEN_OUTPUT)
				snprintf(o->label, sizeof o->label, "%.*s", (int)sizeof o->label - 1,
						 l.name[i]);
			else if (l.which == CTL_OPEN_GPU)
				snprintf(o->label, sizeof o->label, "%.*s", (int)sizeof o->label - 1,
						 l.gpu[i]);
			else if (l.which == CTL_OPEN_AA)
				snprintf(o->label, sizeof o->label, "%s", CTL_AA_NAME[l.aa[i]]);
			else
				ctl_size_name(o->label, sizeof o->label, &l.size[i]);
		}
	}
	return n;
}

/* An open list holds the pointer only while the library's bar it drops
 * from is shown: under fnl_titlebar_custom() or in fullscreen it is not
 * drawn (ctl_draw_popup()), and a press must not land on rows nobody
 * sees. The pump's own view of the bar, as deco_hit() reads it. */
bool ctl_modal(const App *a)
{
	return CTL_OPEN(a) != CTL_SHUT && deco_client(a->is_fullscreen) &&
		   !a->deco_custom;
}

/* The row of the open list under a point, or -1. Answers for points anywhere
 * in the window: the list floats over it, and deco_press() asks here before
 * the band. */
int ctl_popup_hit(const App *a, int win_w, int x, int y)
{
	if (!ctl_modal(a))
		return -1;
	static FNL_THREAD_LOCAL CtlList l;
	if (!ctl_list(a, win_w, &l))
		return -1;
	if (x < l.x || x >= l.x + l.w || y < l.y || y >= l.y + l.n * CTL_ITEM_H)
		return -1;
	return (y - l.y) / CTL_ITEM_H;
}

/* ---- acting -------------------------------------------------------------- */

static void ctl_fps_cancel(App *a);

/* The spin box's edit: commit writes the cap the digits name, cancel leaves
 * the cap as it was, and starting a fresh edit selects the number in force
 * so the first digit begins a new one. */
static void ctl_fps_commit(App *a)
{
	if (!CTL_FPS_FOCUS(a))
		return;
	/* Nothing typed: the digits are the cap in whole hertz and held to the
	 * box's, and a cap with a fraction or past them stays what it is. */
	if (CTL_FPS_FRESH(a)) {
		ctl_fps_cancel(a);
		return;
	}
	fnl_atomic_store_u64(&a->fps_cap_mhz, (uint64_t)CTL_FPS_EDIT(a) * 1000u);
	fnl_atomic_store_bool(&a->ctl_fps_focus, false);
	fnl_invalidate(a);
}

static void ctl_fps_cancel(App *a)
{
	if (!CTL_FPS_FOCUS(a))
		return;
	fnl_atomic_store_bool(&a->ctl_fps_focus, false);
	fnl_invalidate(a);
}

static void ctl_fps_begin(App *a)
{
	fnl_atomic_store_u32(&a->ctl_fps_edit, ctl_fps_value(a));
	fnl_atomic_store_bool(&a->ctl_fps_fresh, true);
	fnl_atomic_store_bool(&a->ctl_fps_focus, true);
	fnl_invalidate(a);
}

/* A wheel notch over the box: the cap in force stepped, held to the box's range
 * (0 is no cap, and down from it stays there). */
static void ctl_fps_step(App *a, int d)
{
	int v = (int)ctl_fps_value(a) + d;
	if (v < 0)
		v = 0;
	if (v > CTL_FPS_MAX)
		v = CTL_FPS_MAX;
	fnl_atomic_store_u64(&a->fps_cap_mhz, (uint64_t)v * 1000u);
	fnl_invalidate(a);
}

/* An arrow key, or a notch, while the field is being typed into steps the
 * edit, which the return or the click away settles. */
static void ctl_fps_edit_step(App *a, int d)
{
	int v = (int)CTL_FPS_EDIT(a) + d;
	if (v < 0)
		v = 0;
	if (v > CTL_FPS_MAX)
		v = CTL_FPS_MAX;
	fnl_atomic_store_u32(&a->ctl_fps_edit, (uint32_t)v);
	fnl_atomic_store_bool(&a->ctl_fps_fresh, false);
	fnl_invalidate(a);
}

/* A digit typed into the field: the first of an edit starts the number, a
 * later one appends, and one that would overrun the digits holds the largest
 * rather than wrapping. Anything that is not a digit is the caller's. */
bool ctl_fps_text(App *a, uint32_t cp)
{
	if (!ctl_fps_editing(a) || cp < '0' || cp > '9')
		return false;
	const uint32_t d = cp - '0';
	uint32_t v       = CTL_FPS_EDIT(a);
	if (CTL_FPS_FRESH(a))
		v = d;
	else if (v > (CTL_FPS_MAX - d) / 10u)
		v = CTL_FPS_MAX;
	else
		v = v * 10u + d;
	fnl_atomic_store_u32(&a->ctl_fps_edit, v);
	fnl_atomic_store_bool(&a->ctl_fps_fresh, false);
	fnl_invalidate(a);
	return true;
}

/* An editing key while the field holds the keyboard. True when the field
 * took it; Tab settles the edit and is still Tab's to move the focus. */
bool ctl_fps_key(App *a, FnlKey k)
{
	if (!ctl_fps_editing(a))
		return false;
	switch (k) {
	case FNL_KEY_BACKSPACE: {
		/* The first one clears a just-focused field, since its whole number
		 * is what was selected. */
		const uint32_t v = CTL_FPS_FRESH(a) ? 0 : CTL_FPS_EDIT(a) / 10u;
		fnl_atomic_store_u32(&a->ctl_fps_edit, v);
		fnl_atomic_store_bool(&a->ctl_fps_fresh, false);
		fnl_invalidate(a);
		return true;
	}
	case FNL_KEY_UP: ctl_fps_edit_step(a, 1); return true;
	case FNL_KEY_DOWN: ctl_fps_edit_step(a, -1); return true;
	case FNL_KEY_ENTER:
	case FNL_KEY_KP_ENTER: ctl_fps_commit(a); return true;
	case FNL_KEY_ESCAPE: ctl_fps_cancel(a); return true;
	case FNL_KEY_TAB: ctl_fps_commit(a); return false;
	default: return false;
	}
}

/* Whether a press is on the spin box, the one press that does not settle an
 * open edit -- clicking back into the field keeps what was typed. */
static bool ctl_fps_at(const App *a, int win_w, int x, int y)
{
	int rx, ry, rw, rh;
	if (ctl_fps_w(a) <= 0 || !ctl_run_rect(a, win_w, &rx, &ry, &rw, &rh))
		return false;
	const int fx = ctl_fps_x(a, rx);
	return x >= fx && x < fx + ctl_fps_w(a) && y >= ry && y < ry + rh;
}

/* A wheel turn over the spin box steps it, a notch a step: up raises the
 * cap and down lowers it, since positive notches are down (FnlScrollEvent).
 * A smooth device's fractions are summed until a whole notch arrives, and a
 * jump of many notches is begun but not run to its end -- a flick's tail
 * under one event is a stall, not a step. Typing into the field steps the
 * edit, as the keyboard's arrows do. */
void ctl_scroll(App *a, double x_pt, double y_pt, double dy)
{
	/* Nothing is drawn of it in fullscreen or under a caller's bar, and a
	 * list that is open is modal: a wheel while either is so turns nothing. */
	if (!ctl_fps_enabled(a) || a->deco_custom ||
		!deco_client(a->is_fullscreen) || ctl_modal(a))
		return;
	if (!ctl_fps_at(a, a->cur_w, (int)floor(x_pt), (int)floor(y_pt)))
		return;

	/* Bounded before the cast: a device's own figure may be past int's range,
	 * where a double has no int. */
	a->ctl_fps_wheel += isfinite(dy) ? dy : 0.0;
	const int whole = (int)fmin(fmax(a->ctl_fps_wheel, -CTL_FPS_WHEEL_MAX),
								CTL_FPS_WHEEL_MAX);
	if (!whole)
		return;
	a->ctl_fps_wheel -= (double)whole;
	/* The remainder is a body's drag and keeps; a jump's does not, or the
	 * next small event would step for it. */
	if (a->ctl_fps_wheel >= 1.0 || a->ctl_fps_wheel <= -1.0)
		a->ctl_fps_wheel = 0.0;

	const int d = whole > 0 ? -1 : 1;
	for (int i = 0; i < (whole > 0 ? whole : -whole); i++) {
		if (CTL_FPS_FOCUS(a))
			ctl_fps_edit_step(a, d);
		else
			ctl_fps_step(a, d);
	}
}

static void ctl_toggle(App *a, int which)
{
	/* The same tests the draw works from, in the same order: a box drawn dim
	 * has to be inert as well, or the tick appears on a control that then does
	 * nothing. */
	if (!ctl_check_enabled(a, which, ctl_size_count(a)))
		return;

	/* Vsync is the knob itself, read off it as the box is drawn from it; the
	 * swapchain is built again at the next frame (fnl_set_vsync()). */
	if (which == CTL_CHECK_VSYNC) {
		fnl_set_vsync(a, !fnl_vsync(a));
		return;
	}

	const bool now = !CTL_CHECKED(a, which);
	fnl_atomic_store_bool(&a->ctl_check[which], now);

	/* Ticking the scaling box with nothing picked yet takes the area's current
	 * size, so the tick alone is a complete instruction: it means "hold the
	 * scene at what I am looking at now". */
	if (which == CTL_CHECK_SCALE && now && CTL_PIN_W(a) <= 0) {
		fnl_mutex_lock(&a->lock);
		const int aw = a->pub_area_w_px, ah = a->pub_area_h_px;
		fnl_mutex_unlock(&a->lock);
		fnl_atomic_store_u32(&a->ctl_pin_w, (uint32_t)(aw > 0 ? aw : 0));
		fnl_atomic_store_u32(&a->ctl_pin_h, (uint32_t)(ah > 0 ? ah : 0));
	}

	if (which == CTL_CHECK_SCALE)
		fnl_set_scene_size_px(a, now ? CTL_PIN_W(a) : 0,
							  now ? CTL_PIN_H(a) : 0);

	/* The tick is state the frame comparison cannot see, and not every box
	 * changes something it can. */
	fnl_invalidate(a);
}

static void ctl_select(App *a, int win_w, int item)
{
	static FNL_THREAD_LOCAL CtlList l;
	if (!ctl_list(a, win_w, &l) || item < 0 || item >= l.n) {
		ctl_set_open(a, CTL_SHUT);
		return;
	}
	const CtlRes *opts = l.size;
	if (l.which == CTL_OPEN_OUTPUT) {
		fnl_request_output(a, l.name[item]);
	} else if (l.which == CTL_OPEN_AA) {
		/* The mode of the row, which is a pick and not a toggle: the
		 * first row, none, is the way out of the others. */
		fnl_set_antialias(a, l.aa[item]);
		fnl_invalidate(a);
	} else if (l.which == CTL_OPEN_GPU) {
		/* A row is its place in the list (ctl_gpus()), and the one after
		 * the GPUs the calibration. */
		if (item >= l.gpu_n)
			app_rank_recalibrate(a);
		else
			fnl_request_gpu(a, item);
	} else if (BACKEND(a)->is_output) {
		/* A mode, as the row names it. The pin is left alone -- it is the
		 * scene's size and not the output's -- so a scene held at the old
		 * mode's area stays held across the switch. */
		const FnlMode m = { opts[item].w, opts[item].h, opts[item].mhz };
		fnl_request_mode(a, &m);
	} else {
		fnl_atomic_store_u32(&a->ctl_pin_w, (uint32_t)opts[item].w);
		fnl_atomic_store_u32(&a->ctl_pin_h, (uint32_t)opts[item].h);

		/* Maximized or fullscreen, the size is remembered and nothing else;
		 * the checkbox is what spends it there. The request names the
		 * presentable area, which is what the list picks. */
		if (!a->is_maximized && !a->is_fullscreen) {
			const int s120 = ctl_env(a).s120;
			fnl_request_size_pt(a, res_window_w_pt(opts[item].w, s120),
								res_window_h_pt(opts[item].h, s120, 0));
		}
		if (CTL_CHECKED(a, CTL_CHECK_SCALE))
			fnl_set_scene_size_px(a, CTL_PIN_W(a), CTL_PIN_H(a));
	}
	ctl_set_open(a, CTL_SHUT);
}

/* A press that is not a control's settles an open edit all the same: the
 * field holds the keyboard until it is left, and left in the content it
 * would go on taking the caller's digits, its Backspace and its Escape. */
void ctl_settle(App *a)
{
	ctl_fps_commit(a);
}

/* An open list put away, whatever the press landed on: a right or middle
 * button is not one the controls act with, so it may not open or swap a
 * list of its own on the way to dismissing one. */
void ctl_dismiss(App *a)
{
	if (CTL_OPEN(a))
		ctl_set_open(a, CTL_SHUT);
}

/* A press that landed on a control, from deco_press()'s ZONE_CONTROL branch.
 * The row is ctl_popup_hit()'s answer, or -1 when the press was in the band. */
void ctl_press(App *a, int win_w, int x, int y, int row)
{
	/* A press anywhere but the spin box settles an open edit: leaving a
	 * field is a commit, and the click then does what it says. */
	if (CTL_FPS_FOCUS(a) && !ctl_fps_at(a, win_w, x, y))
		ctl_fps_commit(a);

	if (row >= 0) {
		ctl_select(a, win_w, row);
		return;
	}

	const int what = ctl_hit(a, win_w, x, y);
	if (what < 0) {
		/* A press anywhere else puts an open list away: deco_hit() routes
		 * every press here while it is open (ctl_modal()). */
		if (CTL_OPEN(a))
			ctl_set_open(a, CTL_SHUT);
		return;
	}
	/* The spin box: a press takes the keyboard. It has no arrows; the wheel
	 * steps it (ctl_scroll()) and so do the keyboard's. */
	if (what == CTL_HIT_FPS) {
		if (CTL_OPEN(a))
			ctl_set_open(a, CTL_SHUT);
		if (ctl_fps_enabled(a) && !CTL_FPS_FOCUS(a))
			ctl_fps_begin(a);
		return;
	}
	/* A box opens its list, shuts it, or swaps the other's for its own. */
	if (what == CTL_HIT_SIZE || what == CTL_HIT_OUTPUT || what == CTL_HIT_GPU ||
		what == CTL_HIT_AA) {
		const int want = what == CTL_HIT_SIZE     ? CTL_OPEN_SIZE
						 : what == CTL_HIT_OUTPUT ? CTL_OPEN_OUTPUT
						 : what == CTL_HIT_AA     ? CTL_OPEN_AA
												  : CTL_OPEN_GPU;
		const bool any = what == CTL_HIT_SIZE     ? ctl_size_count(a) > 0
						 : what == CTL_HIT_OUTPUT ? ctl_output_count(a) > 1
						 : what == CTL_HIT_AA     ? ctl_aa_count(a) > 1
												  : ctl_gpu_count(a) > 1;
		if (CTL_OPEN(a) == want)
			ctl_set_open(a, CTL_SHUT);
		else if (any)
			ctl_set_open(a, want);
		else if (CTL_OPEN(a))
			ctl_set_open(a, CTL_SHUT);
		return;
	}
	/* A checkbox pressed while a list is open only puts the list away,
	 * as a press anywhere else does. */
	if (CTL_OPEN(a)) {
		ctl_set_open(a, CTL_SHUT);
		return;
	}
	ctl_toggle(a, what);
}

/* The row under a point for the hover: from the list the last frame drew,
 * where it drew the one open at this width, and otherwise the rows built as
 * a press builds them. Building them is the GPU list copied and formatted,
 * or the outputs copied, and two or three of App::lock -- per motion report,
 * up to a mouse's 1 kHz, for a rectangle. A highlight is what the frame
 * shows, so the frame's rectangle is the right one; a read that straddles
 * the frame's store reads one of two of the same list's, and the next
 * motion reads it again. */
static int ctl_popup_hover(const App *a, int win_w, int x, int y)
{
	if (!ctl_modal(a))
		return -1;
	const uint32_t key = ctl_pop_key(CTL_OPEN(a), win_w);
	if (fnl_atomic_load_u32(&a->ctl_pop_key) != key)
		return ctl_popup_hit(a, win_w, x, y);
	const uint32_t xw = fnl_atomic_load_u32(&a->ctl_pop_xw);
	const uint32_t yn = fnl_atomic_load_u32(&a->ctl_pop_yn);
	if (fnl_atomic_load_u32(&a->ctl_pop_key) != key)
		return ctl_popup_hit(a, win_w, x, y);
	const int lx = (int)(xw & 0xffffu), lw = (int)(xw >> 16);
	const int ly = (int)(yn & 0xffffu), n = (int)(yn >> 16);
	if (x < lx || x >= lx + lw || y < ly || y >= ly + n * CTL_ITEM_H)
		return -1;
	return (y - ly) / CTL_ITEM_H;
}

/* The pointer moved. Only the open list has anything to follow, and only when
 * the row actually changed -- invalidating on every motion event would
 * re-record the frame for a highlight that has not moved. */
void ctl_motion(App *a, int win_w, int x, int y)
{
	const int row = ctl_popup_hover(a, win_w, x, y);
	if (row != CTL_HOVER(a)) {
		ctl_set_hover(a, row);
		fnl_invalidate(a);
	}
}
