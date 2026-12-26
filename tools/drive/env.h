/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The matrix a stress round sweeps: each place a window can be driven, what
 * may be asked of it there, and the ways in. A check asks
 * `env_has(e, CAP_...)`; it never names an environment.
 *
 * Linux's two desktops, the bare machines, and the laptop's Windows and the
 * Mac through their agents.
 */
#ifndef FNL_DRIVE_ENV_H
#define FNL_DRIVE_ENV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "agent.h"
#include "hands.h"
#include "mcp_client.h"
#include "x11q.h"

/* What a round may ask of a window here. */
enum {
	CAP_SERVER_RECT = 1u << 0, /* where the window is, and its monitor */
	CAP_WM_PROPS    = 1u << 1, /* frame extents, reparenting, WM_CLASS */
	CAP_EDGE_RESIZE = 1u << 2,
	CAP_READ_PIXELS = 1u << 3, /* an X window's own pixels, no portal */
	CAP_GRAB_RING   = 1u << 4, /* a resize edge outside the window */
	CAP_MULTI_OUTPUT = 1u << 5, /* every output, for a window to move to */
	CAP_UNMINIMIZE  = 1u << 6,
	CAP_REMAP_KEY   = 1u << 8,
	CAP_DEAD_LAYOUT = 1u << 9,
	CAP_DESK_LAYOUT = 1u << 10,
	CAP_INPUT_METHOD = 1u << 11,
	CAP_RESIZABLE   = 1u << 12,
	CAP_KNOWN_LAYOUT = 1u << 13,
	CAP_DRAWN_POINTER = 1u << 14,
	CAP_DISPLAY_MODES = 1u << 15,
	CAP_FORCED_HOTPLUG = 1u << 16,
	CAP_LAYOUT_GROUPS = 1u << 17,
	CAP_OUTPUT_PICK = 1u << 18, /* the output list places a window */
	CAP_SECOND_WINDOW = 1u << 19, /* room for the testbed's second */
	CAP_CLIPBOARD   = 1u << 20,
	/* A maximize the window manager grants: sway's tiling has none, and
	 * KMS's window is the output. */
	CAP_MAXIMIZE    = 1u << 21,
	/* A touchscreen of the hands', uinput's: the bare machines. */
	CAP_TOUCH       = 1u << 22,
	/* A gamepad of the hands', uinput's, read by the library's evdev
	 * reader whatever the server: the bare machines. */
	CAP_PAD         = 1u << 23,
};

typedef enum {
	EK_WAYLAND,
	EK_X11,
	EK_X11_BARE,
	EK_WAYLAND_BARE,
	EK_KMS_BARE,
	EK_WIN64_VULKAN,
	EK_WIN64_D3D12,
	EK_MACOS_METAL,
	EK_MACOS_VULKAN,
} EnvKind;

typedef struct {
	char     name[64];
	bool     primary;
	int      x, y;
	unsigned w, h;
} Mon;

typedef struct Env {
	EnvKind     kind;
	const char *name;     /* x11-vulkan, kms-vulkan-bare, ... */
	const char *tree;     /* linux-x86_64-v2, win64-clang-ucrt, ... */
	const char *backend;  /* FNL_BACKEND, "" where the tree has one */
	const char *renderer; /* FNL_RENDERER */
	const char *machine;  /* NULL for this machine */
	const char *device;   /* a laptop's GPU, "" for the library's pick */
	unsigned    caps;

	/* What env_start() starts: the testbed with --frame-times unless a
	 * sweep names another program, its words and the KEY=VALUE words it is
	 * handed besides. `need_hands` is whether the place's own hands are to
	 * be had -- a round's are, a sweep's ask nothing of the window. */
	const char *program;   /* "fenestal-dev", NULL for the testbed */
	const char *pargs;     /* the program's words, space-separated */
	const char *penv;      /* KEY=VALUE words, space-separated */
	bool        need_hands;
	bool        facts_said; /* the machine's facts, once */
	/* The variant the machine was last set up for, by a start that came up:
	 * a sweep starts its program at every rate, and finds it so. */
	char        staged[16];

	/* A started round. */
	bool   started;
	/* The start that failed was the program's own: it was launched and
	 * did not come up, which is a failed round and no skip. */
	bool   start_failed;
	char   variant[32];
	char   exe[1200];
	char   log_path[1200];
	char   sock[600];
	char   remote_log[512];
	long   remote_pid;
	Prog   prog;
	Port   port;
	Hands *hands;
	Agent *agent;
	X11q  *x11;
	pid_t  relay;   /* the child copying a Windows program's stderr */
	/* Its exit status once reaped, which is the program's (agent_run());
	 * -1 until then, or where no code came. */
	int    relay_rc;
	/* The kernel driver a KMS round named for another moved the GPU from,
	 * which env_stop() moves it back to; empty where nothing is owed. */
	char   driver_back[16];
	pid_t  x11_fwd; /* the ssh forwarding a bare machine's X socket */
	int    hold_in; /* stdin of the serve holding the machine's input */
	int    hold_out;
	long   hold_pid;
	bool   hold_by_hand; /* the chord was pressed: the sweep stops */
	bool   hold_agent;   /* the hold is the agent's, not a serve */
	uint32_t win; /* the X window a check aims at, where there is one */
	char   skip[256]; /* why this place cannot run here, or "" */
	char   dest[256]; /* the ssh destination a machine is reached by */
	char   there[800]; /* the staged program's directory there */
	char   xauth[800]; /* the local copy of a bare X server's cookie */
	char   display[16]; /* the forwarded X display, ":90" and the like */
	char   home[600];  /* the account's home there */
	int    clip_pids[8]; /* the xclips a bare machine's puts left behind */
	int    nclip;
	Str    evlog;     /* every echo line read, for since() */
	double gain;      /* portal points per window point */
	bool   slow;
	bool   remote;
	/* The console's blink was put out for a KMS round (bare_start()) and
	 * is owed back, however the start ended. */
	bool   blink_owed;
	char   bridge[2300]; /* the command round reaches the port through */
	bool   bridge_set;
	bool   freebsd; /* the machine's system, where it is a bare one's */
	/* Where a touch lands, in window points, for a fraction of the
	 * touchscreen: x = touch_ax * f + touch_bx, and y alike, read off the
	 * echo by env_touch_fit(); touch_fit once it has been. */
	double touch_ax, touch_bx, touch_ay, touch_by;
	bool   touch_fit;
} Env;

/* Every place this machine can drive, selected by `spec`: an environment's
 * name, and as much of `@machine:device` after it as narrows it; NULL for
 * all. Returns how many, or -1 on an unknown name
 * (with the reason on stderr). */
int env_select(const char *spec, Env **out, int max);

bool        env_start(Env *e, const char *variant);
/* After an env_start() that answered false: whether the program was
 * launched and did not come up -- no port, no window, no keyboard -- which
 * a round counts as a failure. False is a place that cannot run here: no
 * tree, no machine, no grant, somebody at it. */
bool        env_start_failed(const Env *e);
/* Whether the Vulkan validation layer goes in front of the program, with
 * its sync and best-practices checks: "auto" (a checker variant's, the
 * default), "on" or "off". False for another word. */
bool        env_validation(const char *mode);
/* Whether this variant's program is started with the layer in front, as
 * env_validation() settled it: what an instrument's ledger line says as its
 * `layer`, where the ledger would read the harness's own environment. */
bool        env_validates(const char *variant);
/* The program asked to end as a terminating signal ends it -- the library
 * turns one into the ordinary shutdown, which is where a leak is reported
 * -- and waited for up to `bound_s`; on Windows, which has no such signal,
 * its window asked to close as its close button asks. 1 where it went,
 * with `*rc` its exit status -- a Windows program's as its relay brought it
 * home, another machine's as its shell wrote it (env_exit_status()) -- or
 * -1 where that is not known here; 0 where it was still there at the
 * bound; -1 where there is no program to ask. */
int         env_end(Env *e, double bound_s, int *rc);
void        env_stop(Env *e);
void        env_port_close(Env *e);
bool        env_alive(const Env *e);
/* A program that ended by itself, as env_alive() found it: true with `*rc` its
 * exit status where this process started it and reaped it, or where a bare
 * machine's or the Mac's shell wrote it beside the log; false where that is
 * not known here -- a Windows program, or one still there. */
bool        env_exit_status(const Env *e, int *rc);
/* Whether `why`, an env_skip() reason, is a program launched that did not
 * come up, as env_start_failed() reads it: for a caller that kept the
 * reason and not the environment. */
bool        env_reason_failed(const char *why);
/* Whether the program has a library loaded whose file name holds `stem`
 * ("VkLayer_khronos_validation"): 1 or 0, and -1 where the place cannot be
 * asked. The one way to know that a layer named by the environment came up,
 * since a loader that cannot load one tells nobody. */
int         env_has_module(Env *e, const char *stem);
/* The kernel driver a Vulkan GPU's name shows it is on -- NVK's names end in
 * "(NVK ...)", NVIDIA's own driver's carry none -- or NULL where the name is
 * no NVIDIA GPU's. */
const char *env_kernel_driver(const char *gpu);
/* Whether a hand took the machine's input back with the chord during the
 * round, which stops the sweep after it. */
bool        env_held_by_hand(const Env *e);
Port       *env_port(Env *e);
const char *env_name(const Env *e);
const char *env_skip(const Env *e);
bool        env_has(const Env *e, unsigned cap);
bool        env_local(const Env *e);

/* ---- what the window server answers ---------------------------------- */

bool env_focus(Env *e);
bool env_pointer(Env *e, int *x, int *y);
bool env_rect(Env *e, int *x, int *y, unsigned *w, unsigned *h);
bool env_rect_still(Env *e, int *x, int *y, unsigned *w, unsigned *h);
/* The window's size in points with the client titlebar in it -- the port's
 * own window_pt, or the window server's rectangle where the port is not
 * answering. A hand aimed at (w-2, h-2) holds the bottom-right border. */
bool env_window_pt(Env *e, double *w, double *h);
bool env_work_area(Env *e, int *x, int *y, unsigned *w, unsigned *h);
bool env_minimized(Env *e);
bool env_unminimize(Env *e);
int  env_monitors(Env *e, Mon *out, int max);
bool env_monitor(Env *e, Mon *out);
/* The window moved by a delta in the monitors' coordinates, by the window
 * server: an agent's, or an X window's. False where nothing outside the
 * program can place it (Wayland, KMS). */
bool env_move_window_by(Env *e, int dx, int dy);
/* Another of the program's windows, by a text of its title, asked by the
 * window server to close, as its close button asks: 1 where it was asked,
 * 0 where no such window was found, -1 where nothing outside the program
 * closes a window here (Wayland, KMS, the Mac). */
int  env_close_titled(Env *e, const char *title);
bool env_capture(Env *e, const char *path);
/* The frame the library read back, as a PNG at `path`: the port's capture,
 * for a picture no screenshot can take (KMS) and for every picture check. */
bool env_shot(Env *e, const char *path);
/* The share of black, in per cent, in the `edge` pixels along the right of
 * the window and in those along its bottom, whichever has more, below `top`
 * pixels: what a frame smaller than the window leaves of it. An X window's
 * own pixels (CAP_READ_PIXELS); -1 elsewhere, and where they could not be
 * read. */
double env_black_pct(Env *e, int top, int edge);
bool env_frame_extents(Env *e, int out[4]);
bool env_reparented(Env *e, bool *framed, unsigned *fw, unsigned *fh);
bool env_wm_class(Env *e, char *instance, size_t n, char *cls, size_t m);
/* The X server's first two keysyms on a keycode, read and put. */
bool env_keysyms(Env *e, unsigned keycode, unsigned *lo, unsigned *hi);
bool env_set_keysyms(Env *e, unsigned keycode, unsigned lo, unsigned hi);

/* The console's XKB names, on a machine that has a console: what its KMS,
 * weston and Xorg are given, and what "known-layout" types through. */
void env_console_keyboard(Env *e, char layout[64], char variant[64],
						  char options[64]);

/* A connector forced off, on, or back to what its cable says, from root
 * there; and the same forced with the kernel's uevents watched, answering
 * whether the write was heard -- a machine with every connector
 * hotplug-capable sends none for a forced status. */
bool env_force_output(Env *e, const char *name, const char *state);
bool env_force_output_heard(Env *e, const char *name, const char *state,
							double wait);

/* The program's own stderr so far: its kept lines here, or the log fetched
 * from the machine. malloc'd into `out`. */
bool env_log(Env *e, Str *out);
/* The same from byte `from` on, for a log followed as it is written: a
 * seek in the file here, `tail -c` on the machine. */
bool env_log_from(Env *e, long from, Str *out);
/* Its length so far, which is a mark for env_log_from(): 0 where it cannot be
 * asked. */
long env_log_size(Env *e);

/* What the display scans out, as a PPM at `path`, where there is no
 * compositor to ask (a bare machine's KMS): read by root there by the
 * staged kms_grab. False with the reason on stderr where it cannot. */
bool env_display_shot(Env *e, const char *path);

/* The desktop's keyboard layout: the handle in force, one loaded by its name
 * (whether the session had it already), one asked of the window and waited
 * for, and one dropped. A handle is Windows' eight hex digits or macOS's
 * input source ID. */
bool env_layout_get(Env *e, char *out, size_t n);
bool env_layout_load(Env *e, const char *name, char *hkl, size_t n,
					 bool *had);
bool env_layout_switch(Env *e, const char *hkl);
void env_layout_drop(Env *e, const char *hkl);

/* ---- a hand on the machine ------------------------------------------- */

bool env_move_to(Env *e, double wx, double wy);
bool env_key(Env *e, const char *name, bool down);
bool env_tap(Env *e, const char *name);
/* A key by its evdev code, which the portal and uinput take as they are:
 * for a key no FnlKey names, as a remapped spare one is. */
bool env_key_code(Env *e, int evdev, bool down);
bool env_tap_code(Env *e, int evdev);
bool env_button(Env *e, int code, bool down);
/* The left button, and a relative motion: where a drag is measured from
 * the pointer itself, not from the command that moved it. */
bool env_press(Env *e, bool down);
bool env_rel(Env *e, double dx, double dy);
bool env_drag(Env *e, double x0, double y0, double x1, double y1, int steps);
/* One press carried out by (dx, dy) and back, again and again for
 * `seconds`, then let go: a hand that stays on a border. `tick` is asked
 * between steps for what the program is saying meanwhile, and false from
 * it ends the gesture early, the button still released. Returns the legs,
 * or -1 where the hands failed or the window was not under them. */
int env_scrub(Env *e, double x0, double y0, double dx, double dy,
			  double seconds, int steps, bool (*tick)(void *), void *ctx);
bool env_scroll(Env *e, int axis, int steps);
/* A finger, where the hands have a touchscreen (CAP_TOUCH). Where the
 * screen's fractions land is the server's mapping, so env_touch_fit() learns
 * it from two touches the echo reports, and env_touch() then aims in window
 * points; false where the touches did not land in the window, with the
 * reason in `why`. */
bool env_touch_fit(Env *e, char *why, size_t n);
bool env_touch(Env *e, int slot, double wx, double wy);
bool env_lift(Env *e, int slot);
bool env_palm(Env *e, int slot);
/* The hands' gamepad (CAP_PAD): hands.h's, false where there are no hands. */
bool env_pad(Env *e, bool on);
bool env_pad_button(Env *e, int code, bool down);
bool env_pad_axis(Env *e, int code, double v);
bool env_rumble(Env *e, HandsRumble *r);
bool env_quiet(Env *e, double pause, double timeout);

/* The echo: every line read is kept, and a mark is an offset into that log.
 * A quiet wait still reads (the port's events tool drains), so a check after
 * one sees what arrived during it. */
const char *env_events(Env *e, int wait_ms, const char *until);
long        env_mark(Env *e);
const char *env_since(Env *e, long mark);

/* The clipboard's other program: xclip here. */
bool  env_clipboard_ready(Env *e);
bool  env_clipboard_put(Env *e, const char *text);
char *env_clipboard_get(Env *e);
void  env_clipboard_done(Env *e);

#endif /* FNL_DRIVE_ENV_H */
