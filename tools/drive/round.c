/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * round: a round through the MCP port, in one program.
 *
 * The port (src/core/mcp.c) takes input and answers for the library's state
 * from inside the program, so a round needs no portal, no agent and no
 * reading of stderr: a process and a socket. This is that one thing.
 *
 *   round [options] [<program> [<args>...]]
 *
 *     --variant <v>      which variant this tree's program is (release): a
 *                        label, and a checker's patience and options
 *     --backend <b>      FNL_BACKEND: x11 (the default), wayland, kms, or
 *                        none for a tree with one backend of its own
 *     --renderer <r>     FNL_RENDERER (vulkan)
 *     --agent <host>     a Windows desktop reached through its agent
 *                        (tools/drive/windows_agent.c): the program is
 *                        started on the desktop and driven through the port
 *     --socket <path>    a program another program started: its port, and
 *                        no program of this one's (the stress round's shape)
 *     --log <path>       that program's log (with --socket)
 *     --connect <cmd>    that program's port through a bridge's command
 *     --keep-alive       leave it running: no Escape, no exit check
 *     --ssh <host>       a program started there and driven over ssh, in
 *     --remote-dir <d>   that directory
 *     --command <cmd>    a program's port that a command answers
 *     --validation <v>   auto, on or off: whether the layer is expected
 *     --gpu <name>       the device the program was put on, checked against
 *                        the one it opened on (FNL_GPU's by default)
 *     --kernel-driver <d>
 *                        the kernel driver that device is on, nouveau or
 *                        nvidia, checked as its name shows it
 *     --no-maximize      the window manager grants no maximize, which the
 *                        window section then does not ask for
 *     --env <name>       the environment's name in the ledger
 *     --output <name>    the output the window is moved to first
 *     --pass NAME=VALUE  a word for the program and not for this one
 *     --skip <reason>    a skipped ledger line, and exit 3
 *     --timeout <s>      how long a wait stretches (a checker's patience is
 *                        3x this; 5)
 *     --quiet            only the failures and the total
 *     --modes <m>        where the window is the output (KMS), the display
 *                        modes walked on every output with the titlebar
 *                        hidden, vsync off and on: spread (the default) a
 *                        few that stand for the rest, all every one, none;
 *                        and in the two-window program, each window's
 *                        while the other draws on, then both at once
 *
 *   round --status | --setup | --stage | --up | --down | --weston <machine>
 *   round --driver <machine> <nouveau|nvidia>
 *
 * are the machines' (bare.h, agent.h), and end the program there.
 *
 * What it cannot say is what the window server does with the window -- a
 * drag on the border, the manager's minimize, a paste from another program,
 * the composited picture. Those are tools/drive/stress.c's; this is the
 * library's side of the seam.
 *
 * Exit status: 0 when every check passed, 1 when one failed, 2 when the round
 * could not run at all.
 */

#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mcp_client.h"
#include "platform.h"
#include "bare.h"
#include "agent.h"
#include "ledger.h"
#include "tree.h"

#define DIE(...)                                                              \
	do {                                                                      \
		fprintf(stderr, "round: " __VA_ARGS__);                               \
		fputc('\n', stderr);                                                  \
		exit(2);                                                              \
	} while (0)

/* ---- asked to stop ------------------------------------------------------- */

/* The program this round started, which goes with it when a signal ends the
 * round: one on another machine hears nothing of a Ctrl+C here and would go
 * on drawing there, and a `kill` of this program reaches neither. */
static volatile sig_atomic_t g_signalled;
static ProcId                g_started;        /* here, 0 for none */
static long                  g_started_remote; /* on g_ssh, 0 for none */

static void remote_kill(const char *host, long pid);

static void on_signal(int sig)
{
	(void)sig;
	g_signalled = 1;
}

/* Asked for once there is a program to end, and no sooner: until then, and
 * in a round that joined somebody else's program, a signal ends this one as
 * it ends any. */
static void signals_hold(void)
{
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
#if defined(SIGHUP)
	signal(SIGHUP, on_signal);
#endif
}

/* Where a signal is answered: every check, wait and state read passes here,
 * and a handler can run no ssh. */
static void stop_asked(void)
{
	if (!g_signalled)
		return;
	fprintf(stderr, "round: stopped by a signal\n");
	if (g_started_remote > 0)
		remote_kill(g_ssh, g_started_remote);
	if (g_started > 0)
		pf_proc_end(g_started);
	exit(130);
}

/* ---- the checks ---------------------------------------------------------- */

static int g_checks, g_failed;
static Str g_fails;

static bool check(const char *what, bool ok, const char *info)
{
	stop_asked();
	g_checks++;
	if (!ok) {
		g_failed++;
		str_adds(&g_fails, what);
		str_adds(&g_fails, "\n");
	}
	if (!ok || !g_quiet)
		printf("%-58s %s%s%s\n", what, ok ? "ok  " : "FAIL",
			   info && *info ? "  " : "", info && *info ? info : "");
	fflush(stdout);
	return ok;
}

/* The port's patience: a checker tree answers several times as slowly. */
static double patience(void);

static Port *g_port; /* the window every section drives */
/* The GPU the program said it opened on, which the ledger's line carries. */
static char g_opened_on[128];
/* The output a launcher pinned this round to, by the name the window server
 * gives it: the window is moved there before any check, so a round runs on
 * the monitor it was asked for and not whichever the library opened on. */
static const char *g_output;
/* The Windows desktop a round is driven on through its agent (--agent), and
 * whether a backend was named: the tree there has one of its own. */
static const char *g_agent;
/* A program on another machine keeps its log there: the path there and the
 * file here, fetched while a section waits on a line of it. */
static char        g_sw_log[512];
static char        g_sw_local[600];
static bool        g_backend_named;
/* A round of a program another program started (`--socket`), with its log
 * (`--log`) and no leaving of its own (`--keep-alive`): what the stress
 * round does, so the library's checks are one program's and not two copies'. */
static const char *g_socket;
static const char *g_connect; /* a command whose stdio is the port's */
static const char *g_log_path;
static bool        g_keep_alive;
static int         g_validation = -1; /* -1 the variant's, 0 off, 1 on */
/* Whether the program's state said the layer was in it: -1 never read. */
static int         g_layer_seen = -1;
/* The device the program was put on (--gpu, else FNL_GPU), the kernel
 * driver a launcher moved it to (--kernel-driver), and whether the window
 * manager has a maximize to ask for (--no-maximize: sway's tiling). */
static const char *g_gpu;
static const char *g_kernel_driver;
static bool        g_no_maximize;
static const char *g_renderer = "vulkan"; /* --renderer's word */

/* Whether `needle` is in `hay` whatever the case of either: a device asked
 * for by part of its name, as the library takes FNL_GPU. */
static bool name_has(const char *hay, const char *needle)
{
	const size_t n = strlen(needle);
	if (!n)
		return false;
	for (; *hay; hay++) {
		size_t i = 0;
		while (i < n && hay[i] &&
			   tolower((unsigned char)hay[i]) ==
				   tolower((unsigned char)needle[i]))
			i++;
		if (i == n)
			return true;
	}
	return false;
}

/* Whether the renderer the state names ("Direct3D 12") is the one FNL_RENDERER
 * named ("d3d12"). */
static bool renderer_named(const char *named, const char *opened)
{
	static const char *const NAMES[][2] = {
		{ "vulkan", "Vulkan" }, { "d3d12", "Direct3D 12" },
		{ "metal", "Metal" },
	};
	for (size_t i = 0; i < sizeof NAMES / sizeof NAMES[0]; i++)
		if (!strcmp(named, NAMES[i][0]))
			return !strcmp(opened, NAMES[i][1]);
	return name_has(opened, named) && strlen(opened) == strlen(named);
}

/* Whether a GPU of the list is NVIDIA's on NVIDIA's own driver -- named
 * NVIDIA and not NVK's "(NVK ...)", or a move entry "<GPU>, on nvidia" --
 * which ThreadSanitizer cannot run on (DESIGN *Checking it*). */
static bool nvidia_own(const char *name)
{
	const char *on = strstr(name, ", on ");
	if (on)
		return !strcmp(on + 5, "nvidia");
	return name_has(name, "nvidia") && !strstr(name, "(NVK");
}

/* The NAME=VALUE words a launcher gave for the program alone (--pass): a
 * checker's LD_PRELOAD and options are the program's, and a launcher that set
 * them around this program would install its sanitizer in this one too. */
#define PASS_MAX 16
static char    *g_pass[PASS_MAX];
static int      g_n_pass;

/* `s` as one shell word, quoted. */
static void shell_quote(Str *out, const char *s)
{
	str_addc(out, '\'');
	for (; *s; s++)
		if (*s == '\'')
			str_adds(out, "'\\''");
		else
			str_addc(out, *s);
	str_addc(out, '\'');
}

/* The directory the remote program's port is in, asked of the tree's own
 * bridge under the environment remote_start() gives the program: the
 * login shell's, with a localhost's XDG_RUNTIME_DIR and --pass's words
 * over it. mcp.c's rule stays in one place. */
static bool remote_socket_dir(const char *host, const char *dir, char *out,
							  size_t cap)
{
	Str remote = { 0 };
	str_adds(&remote, "cd ");
	shell_quote(&remote, dir);
	/* The bridge is a program of the tree and a checker tree's is
	 * instrumented, as the testbed is: the runtime is staged beside it. */
	str_adds(&remote, "; LD_LIBRARY_PATH=");
	shell_quote(&remote, dir);
	str_addc(&remote, ' ');
	bool xdg = false;
	for (int i = 0; i < g_n_pass; i++) {
		const char *name = NULL;
		const char *value = NULL;
		if (!strncmp(g_pass[i], "XDG_RUNTIME_DIR=", 16)) {
			name = "XDG_RUNTIME_DIR";
			value = g_pass[i] + 16;
			xdg = true;
		} else if (!strncmp(g_pass[i], "TMPDIR=", 7)) {
			name = "TMPDIR";
			value = g_pass[i] + 7;
		}
		if (name) {
			str_addf(&remote, "%s=", name);
			shell_quote(&remote, value);
			str_addc(&remote, ' ');
		}
	}
	const bool here = !strcmp(host, "localhost") ||
					  !strcmp(host, "127.0.0.1");
	const char *local_xdg = here && !xdg ? getenv("XDG_RUNTIME_DIR") : NULL;
	if (local_xdg && *local_xdg) {
		str_adds(&remote, "XDG_RUNTIME_DIR=");
		shell_quote(&remote, local_xdg);
		str_addc(&remote, ' ');
	}
	str_adds(&remote, "./fenestal-mcp --dir");
	Str cmd = { 0 };
	str_addf(&cmd, "%sssh -n %s ", ssh_bound(SSH_BOUND_S), ssh_opts(host));
	shell_quote(&cmd, host);
	str_addc(&cmd, ' ');
	shell_quote(&cmd, remote.p);
	str_free(&remote);
	Str o = { 0 };
	int st = -1;
	if (!sh_run(cmd.p, &o, &st) || st != 0 || !o.p) {
		str_free(&cmd);
		str_free(&o);
		return false;
	}
	str_free(&cmd);
	size_t n = o.n;
	while (n && (o.p[n - 1] == '\n' || o.p[n - 1] == '\r'))
		n--;
	snprintf(out, cap, "%.*s", n < cap ? (int)n : 0, o.p);
	str_free(&o);
	/* Into commands here and there (platform.h). */
	return pf_plain_path(out);
}

static bool until(bool (*cond)(void *), void *ud, double base)
{
	const double end = now_s() + base * patience();
	while (now_s() < end) {
		stop_asked();
		if (cond(ud))
			return true;
		sleep_s(0.05);
	}
	return false;
}

/* Whether the launcher gave `name` for the program (--pass), which is then
 * the program's and not this round's to set. */
static bool passed_name(const char *name)
{
	const size_t nl = strlen(name);
	for (int k = 0; k < g_n_pass; k++)
		if (!strncmp(g_pass[k], name, nl) && g_pass[k][nl] == '=')
			return true;
	return false;
}

/* ---- a state read as a few fields ---------------------------------------- */

typedef struct {
	const char *raw;
	double      window_w, window_h;
	double      content_x, content_y, content_w, content_h;
	double      scale120, margin;
	double      out_w, out_h;    /* the output's, in points */
	double      fps;
	int         windows;
	double      width, height; /* content, px */
	bool        fullscreen, maximized, vsync, captured, text_input, drawn;
	bool        validation;
	bool        scene_motion;
	char        antialias[16];
	char        title[128];
	char        backend[32];
	char        renderer[32];
	char        hidden[16]; /* why it is not on screen, "none" where it is */
} State;

static void state_read(State *st, const char *json)
{
	memset(st, 0, sizeof *st);
	st->raw         = json ? json : "";
	st->window_w    = json_num_at(st->raw, "window_pt", 0);
	st->scale120    = json_num_at(st->raw, "scale120", 120);
	st->margin      = json_num_at(st->raw, "grab_margin_px", 0);
	st->fps         = json_num_at(st->raw, "fps", 0);
	st->windows     = (int)json_num_at(st->raw, "windows", 0);
	st->fullscreen  = json_bool_at(st->raw, "fullscreen", false);
	st->maximized   = json_bool_at(st->raw, "maximized", false);
	st->vsync       = json_bool_at(st->raw, "vsync", false);
	st->captured    = json_bool_at(st->raw, "pointer_captured", false);
	st->text_input  = json_bool_at(st->raw, "text_input", false);
	st->validation  = json_bool_at(st->raw, "validation", false);
	st->scene_motion = json_bool_at(st->raw, "scene_motion", false);
	/* The arrays' first numbers, which is what this program reads of them:
	 * the window's width and height, and the content rectangle's. */
	/* A conversion that did not happen leaves what was read before it: a
	 * short array is a port that answered something else, which the checks
	 * then say rather than reading a stale number as a fresh one. */
	const char *w = strstr(st->raw, "\"window_pt\":[");
	if (w && sscanf(w + strlen("\"window_pt\":["), "%lf,%lf", &st->window_w,
					&st->window_h) != 2)
		st->window_w = st->window_h = 0;
	const char *c = strstr(st->raw, "\"content_rect_pt\":[");
	if (c && sscanf(c + strlen("\"content_rect_pt\":["), "%lf,%lf,%lf,%lf",
					&st->content_x, &st->content_y, &st->content_w,
					&st->content_h) != 4)
		st->content_x = st->content_y = st->content_w = st->content_h = 0;
	const char *o = strstr(st->raw, "\"output_pt\":[");
	if (o && sscanf(o + strlen("\"output_pt\":["), "%lf,%lf", &st->out_w,
					&st->out_h) != 2)
		st->out_w = st->out_h = 0;
	const char *p = strstr(st->raw, "\"content_px\":[");
	if (p && sscanf(p + strlen("\"content_px\":["), "%lf,%lf", &st->width,
					&st->height) != 2)
		st->width = st->height = 0;
	Str t = { 0 };
	if (json_str_at(st->raw, "title", &t))
		snprintf(st->title, sizeof st->title, "%s", t.p ? t.p : "");
	t.n = 0;
	if (json_str_at(st->raw, "antialias", &t))
		snprintf(st->antialias, sizeof st->antialias, "%s", t.p ? t.p : "");
	t.n = 0;
	if (json_str_at(st->raw, "backend", &t))
		snprintf(st->backend, sizeof st->backend, "%s", t.p ? t.p : "");
	t.n = 0;
	if (json_str_at(st->raw, "renderer", &t))
		snprintf(st->renderer, sizeof st->renderer, "%s", t.p ? t.p : "");
	t.n = 0;
	if (json_str_at(st->raw, "hidden_reason", &t))
		snprintf(st->hidden, sizeof st->hidden, "%s", t.p ? t.p : "");
	str_free(&t);
}

/* The port's own patience: a checker tree is several times slower. */
static int g_patience = 1;

static double patience(void)
{
	/* --timeout stretches every wait, not only one call's reply: a wait is
	 * a fifth of it (five seconds, the default, is one), and a checker's
	 * three of those. */
	const int base = g_timeout_s > 5 ? g_timeout_s / 5 : 1;
	return (double)(base * g_patience);
}

static const char *state_json(void)
{
	stop_asked();
	const char *t = mcp_call(g_port, "state", "{\"live\":true}");
	return t ? t : "";
}


/* ---- the round ----------------------------------------------------------- */

static void log_tail(Prog *pr, int n)
{
	lines_read(pr);
	const char *p = pr->lines.p ? pr->lines.p : "";
	const char *at = p;
	int lines = 0;
	for (const char *q = p; *q; q++)
		if (*q == '\n')
			lines++;
	int skip = lines - n;
	if (skip < 0)
		skip = 0;
	for (const char *q = p; *q; q++) {
		if (*q != '\n')
			continue;
		if (skip-- > 0)
			at = q + 1;
		else
			break;
	}
	fprintf(stderr, "%s", at);
}


/* Whether the program's log holds a line starting with `prefix`. */
static bool has_line(Prog *pr, const char *prefix)
{
	lines_read(pr);
	const char *p = pr->lines.p;
	if (!p)
		return false;
	const size_t n = strlen(prefix);
	for (const char *q = p; *q; q++)
		if (!strncmp(q, prefix, n) && (q == p || q[-1] == '\n'))
			return true;
	return false;
}

/* The frames `p`'s window has presented, from its port's `process`. */
static double frames_of(Port *p)
{
	return json_num_at(ask(p, "process", "{}"), "frames", -1.0);
}

/* Turning a figure into a predicate takes a closure, which C has not: the
 * few waits the round makes are written out. */
static bool drew_past(void *ud)
{
	/* A live state each time: a window at rest draws a few frames a second
	 * while one is asked for, and none otherwise. */
	(void)state_json();
	return frames_of(g_port) >= *(const double *)ud + 3.0;
}

/* Whether the window goes on drawing: its count of frames passes what it is
 * now. The state's fps does not say it -- that is the last drawn frame's, and
 * stays where it was in a window that has stopped. */
static bool draws_on(double base)
{
	double from = frames_of(g_port);
	return from >= 0.0 && until(drew_past, &from, base);
}

/* fnl_hidden_reason()'s word waited for, and the last one the port gave,
 * which a check that fails prints. */
typedef struct {
	const char *want;
	char        got[16];
} Hidden;

static bool hidden_is(void *ud)
{
	Hidden *h = ud;
	State   st;
	state_read(&st, state_json());
	snprintf(h->got, sizeof h->got, "%s", st.hidden);
	return !strcmp(h->got, h->want);
}

static void section(const char *name)
{
	if (!g_quiet)
		printf("\n-- %s\n", name);
	fflush(stdout);
}

/* ---- what the titlebar lists --------------------------------------------- */

typedef struct {
	char   name[24];
	char   label[64];
	double x, y, w, h;
	bool   on, enabled;
} Ctl;

#define CTL_MAX 64

/* The controls `controls` lists, in its own order: the window buttons and the
 * library's own, and the rows of a drop-down while one is open. Each is
 * {"name":"aa","rect_pt":[x,y,w,h],"enabled":true[,"on":true][,"label":".."]}
 * in an array, so the scan starts at each name and reads what follows it. */
static int controls_get(Port *p, Ctl *out, int max)
{
	const char *json = ask(p, "controls", "{}");
	int         n    = 0;
	if (!json)
		return 0;
	const char *at = json;
	while (n < max && (at = strstr(at, "{\"name\":\"")) != NULL) {
		at++;
		Ctl c;
		memset(&c, 0, sizeof c);
		Str v = { 0 };
		if (!json_str_at(at, "name", &v))
			break;
		snprintf(c.name, sizeof c.name, "%s", v.p ? v.p : "");
		v.n = 0;
		if (json_str_at(at, "label", &v))
			snprintf(c.label, sizeof c.label, "%s", v.p ? v.p : "");
		str_free(&v);
		const char *r = strstr(at, "\"rect_pt\":[");
		if (r && sscanf(r + strlen("\"rect_pt\":["), "%lf,%lf,%lf,%lf",
						&c.x, &c.y, &c.w, &c.h) != 4)
			c.w = c.h = 0;
		c.enabled = json_bool_at(at, "enabled", true);
		c.on      = json_bool_at(at, "on", false);
		out[n++]  = c;
	}
	return n;
}

static const Ctl *ctl_by_name(const Ctl *c, int n, const char *name)
{
	for (int i = 0; i < n; i++)
		if (!strcmp(c[i].name, name))
			return &c[i];
	return NULL;
}

static const Ctl *ctl_by_label(const Ctl *c, int n, const char *name,
							   const char *label)
{
	for (int i = 0; i < n; i++)
		if (!strcmp(c[i].name, name) && !strcmp(c[i].label, label))
			return &c[i];
	return NULL;
}

static void click_at(Port *p, double x, double y)
{
	char args[128];
	snprintf(args, sizeof args,
			 "{\"action\":\"click\",\"x\":%g,\"y\":%g}", x, y);
	ask(p, "pointer", "%s", args);
}

static void click_ctl(Port *p, const Ctl *c)
{
	if (!c)
		return;
	click_at(p, c->x + c->w / 2.0, c->y + c->h / 2.0);
}

static void tap(Port *p, const char *key)
{
	ask(p, "key", "{\"key\":\"%s\"}", key);
}

/* The events of `wait_s` seconds, stretched as every wait is, or of as long
 * as it takes for a line that holds `until`. The port refuses a wait of more
 * than 10 s, so a longer one is held to that; and its word that `until` did
 * not come is cut off, since it quotes the text waited for and would pass
 * the check that looks for it. */
static const char *events_text(Port *p, double wait_s, const char *until)
{
	char      args[256];
	double    ms   = wait_s * 1000.0 * patience();
	const int wait = ms > 10000.0 ? 10000 : (int)ms;
	if (until)
		snprintf(args, sizeof args, "{\"wait_ms\":%d,\"until\":\"%s\"}",
				 wait, until);
	else
		snprintf(args, sizeof args, "{\"wait_ms\":%d}", wait);
	if (!ask(p, "events", "%s", args) || !p->text.p)
		return "";
	for (char *at = p->text.p; (at = strstr(at, "(no event with '")); at++)
		if (at == p->text.p || at[-1] == '\n') {
			*at       = '\0';
			p->text.n = (size_t)(at - p->text.p);
			break;
		}
	return p->text.p;
}

/* ---- the sections -------------------------------------------------------- */

static bool output_is(const char *name);

static void section_opening(Prog *pr, Port *p, const char *backend,
							const char *variant)
{
	section("opening");
	g_port = p;
#if defined(_WIN32)
	/* One backend, so no name was told it; the state names it as the seam
	 * does. */
	const char *want = "Win32";
	(void)backend;
#else
	/* `none`: a tree with one backend of its own, whose state names it. */
	const char *want = !strcmp(backend, "none")
						 ? NULL
						 : !strcmp(backend, "wayland") ? "Wayland"
						 : !strcmp(backend, "kms")     ? "KMS"
													   : "X11";
#endif
	/* A program on another machine keeps its log there, fetched at the
	 * round's end: the state names the backend meanwhile. */
	if (!g_ssh) {
		/* The library's line with the name in it: any `backend: ` line
		 * would pass whichever was opened. */
		char line[48];
		snprintf(line, sizeof line, "backend: %s", want ? want : "");
		/* Waited for: a bare machine's program is relayed home over ssh as
		 * it writes, and the line can arrive after the port answers
		 * (schenker's weston round, 2026-12-02). */
		const double line_end = now_s() + 10.0 * patience();
		bool         said     = has_line(pr, line);
		while (!said && now_s() < line_end) {
			sleep_s(0.1);
			said = has_line(pr, line);
		}
		check("the backend named is the one opened", said,
			  want ? want : "its own");
	}
	State st;
	state_read(&st, state_json());
	check("state names the backend and the renderer",
		  (want ? !strcmp(st.backend, want) : st.backend[0] != '\0') &&
			  *st.renderer,
		  st.raw ? st.backend : "no state");
	/* The renderer named and the device asked for are the ones opened on: a
	 * name the library did not find is a warning and the automatic pick,
	 * which every other check passes on as well. */
	check("the renderer is the one named",
		  renderer_named(g_renderer, st.renderer), st.renderer);
	char *const  gpu  = g_opened_on;
	const size_t gpun = sizeof g_opened_on;
	{
		Str v = { 0 };
		if (json_str_at(st.raw, "gpu", &v))
			snprintf(gpu, gpun, "%s", v.p ? v.p : "");
		str_free(&v);
	}
	/* A number is an index, whose device the enumeration's order names and
	 * nothing here does. */
	if (g_gpu && strspn(g_gpu, "0123456789") != strlen(g_gpu))
		check("the GPU is the one asked for", name_has(gpu, g_gpu), gpu);
	if (g_kernel_driver) {
		const bool nvk = strstr(gpu, "(NVK") != NULL;
		check("and on the kernel driver it was moved to",
			  name_has(gpu, "nvidia") &&
				  nvk == !strcmp(g_kernel_driver, "nouveau"),
			  gpu);
	}
	/* A discrete GPU asked for may have been left to runtime-suspend, and
	 * wakes as the program first asks it: nouveau takes seconds there. */
	const double wake = g_gpu || g_kernel_driver ? 20.0 : 0.0;
	double end = now_s() + (10.0 + wake) * patience();
	while (now_s() < end &&
		   !(st.window_w > 100 && st.content_w > 100)) {
		sleep_s(0.05);
		state_read(&st, state_json());
	}
	check("the window has a size and a content rectangle",
		  st.window_w > 100 && st.window_h > 100 && st.content_w > 100,
		  "size read");
	check("the window draws", draws_on(5.0 + wake), "");
	Hidden on = { "none", "" };
	check("and says it is on screen", until(hidden_is, &on, 5.0), on.got);
	const bool checker = !strcmp(variant, "asan") ||
						 !strcmp(variant, "tsan") || !strcmp(variant, "gc");
	g_layer_seen = st.validation;
	/* Metal's own layer on a Metal round, which the library says it found
	 * in the device it was given (MTL_DEBUG_LAYER, the launcher's): the
	 * state's word is Vulkan's instance, which a Metal window may not have
	 * the layer in. A log on another machine is not read meanwhile. */
	const bool metal = !strcmp(st.renderer, "Metal");
	if ((g_validation < 0 ? checker : g_validation == 1) && metal) {
		if (!g_ssh)
			check("Metal's API validation is in the program",
				  has_line(pr, "Metal: API validation is on"), "");
	} else if (g_validation < 0 ? checker : g_validation == 1) {
		check("the validation layer is in the program", st.validation, "");
	}

	/* The output a launcher pinned this round to, before any check reads a
	 * place or a size: the window is moved there and waited for. A Wayland
	 * client names an output only for a fullscreen window (wl_set_output()),
	 * and mutter puts a window back where it was when it leaves fullscreen,
	 * so there the compositor places it and the round says so. */
	if (g_output && *g_output && !strcmp(backend, "wayland")) {
		if (!g_quiet)
			printf("%-58s skip  the compositor places a Wayland window\n",
				   "the window is on the pinned output");
	} else if (g_output && *g_output) {
		char args[64];
		snprintf(args, sizeof args, "{\"output\":\"%s\"}", g_output);
		ask(p, "window", "%s", args);
		const double pin_end = now_s() + 20.0 * patience();
		bool         pinned  = false;
		while (now_s() < pin_end && !pinned) {
			pinned = output_is(g_output);
			if (!pinned)
				sleep_s(0.05);
		}
		check("the window is on the pinned output", pinned, g_output);
	}
}

/* The sanitizers' reports, as signals.c's REPORTS: TSan's race is a
 * WARNING, UBSan's a runtime error, and neither makes the program exit
 * non-zero by itself, so the exit status alone would pass them. Metal's API
 * validation, told to log (MTL_DEBUG_LAYER_ERROR_MODE=nslog), says `failed
 * assertion` and carries on. */
static const char *sanitizer_report(const char *log)
{
	static const char *const REPORTS[] = {
		"ERROR: AddressSanitizer", "WARNING: ThreadSanitizer",
		"runtime error:", "assertion failed", "LeakSanitizer",
		"failed assertion",
	};
	for (size_t i = 0; i < sizeof REPORTS / sizeof REPORTS[0]; i++) {
		const char *at = strstr(log, REPORTS[i]);
		if (at)
			return at;
	}
	return NULL;
}

static bool scene_motion_is(void *ud)
{
	State st;
	state_read(&st, state_json());
	return st.scene_motion == *(const bool *)ud;
}

static bool vsync_is(void *ud)
{
	State st;
	state_read(&st, state_json());
	return st.vsync == *(const bool *)ud;
}

static bool antialias_is(void *ud)
{
	State st;
	state_read(&st, state_json());
	return !strcmp(st.antialias, ud);
}

static bool title_is(void *ud)
{
	State st;
	state_read(&st, state_json());
	return !strcmp(st.title, ud);
}

/* Whether a drop-down is open: `controls` lists its rows, named by `ud`,
 * from the frame that opens it. */
static bool rows_listed(void *ud)
{
	Ctl       c[CTL_MAX];
	const int n = controls_get(g_port, c, CTL_MAX);
	return ctl_by_name(c, n, ud) != NULL;
}

static void section_keys(Port *p)
{
	section("keys");
	g_port = p;
	tap(p, "B");
	const char *ev = events_text(p, 0.8, "key B release");
	check("a key tapped is echoed",
		  strstr(ev, "key B press") != NULL &&
			  strstr(ev, "key B release") != NULL,
		  ev);
	/* F2 is the library's: the scene's clock, stopped and started, as the
	 * state says it -- the echo would show the key and not what it did. */
	State st;
	state_read(&st, state_json());
	bool want = !st.scene_motion;
	tap(p, "F2");
	check("F2 is the library's: it turns the scene's clock",
		  until(scene_motion_is, &want, 3.0), want ? "stays off" : "stays on");
	want = st.scene_motion;
	tap(p, "F2");
	check("and F2 again turns it back", until(scene_motion_is, &want, 3.0),
		  want ? "stays off" : "stays on");
	(void)events_text(p, 0.3, "key F2 release");
}

static void section_titlebar(Port *p)
{
	section("titlebar");
	g_port = p;
	Ctl c[CTL_MAX];
	int n = controls_get(p, c, CTL_MAX);
	check("controls lists the library's own",
		  ctl_by_name(c, n, "vsync") && ctl_by_name(c, n, "aa") &&
			  ctl_by_name(c, n, "size"),
		  n ? "listed" : "none");
	const Ctl *vs = ctl_by_name(c, n, "vsync");
	if (vs) {
		State before;
		state_read(&before, state_json());
		bool want = !before.vsync;
		click_ctl(p, vs);
		const bool flipped = until(vsync_is, &want, 3.0);
		check("a click on the vsync box flips it", flipped,
			  flipped == want ? "on" : "off");
		n = controls_get(p, c, CTL_MAX);
		click_ctl(p, ctl_by_name(c, n, "vsync"));
		want = before.vsync;
		check("and another flips it back", until(vsync_is, &want, 3.0), "");
	}
	const Ctl *aa = ctl_by_name(c, n, "aa");
	if (aa) {
		static char ROW[] = "aa_row";
		n = controls_get(p, c, CTL_MAX);
		click_ctl(p, ctl_by_name(c, n, "aa"));
		(void)until(rows_listed, ROW, 3.0);
		n = controls_get(p, c, CTL_MAX);
		int rows = 0;
		for (int i = 0; i < n; i++)
			if (!strcmp(c[i].name, "aa_row"))
				rows++;
		check("the antialiasing box lists its modes", rows >= 3, "");
		/* Every row, then the way out: a pick, not a toggle. */
		static const char *const MODE[] = { "FSAA", "MLAA", "TAAU", "No AA" };
		static char ECHO[][5] = { "fsaa", "mlaa", "taau", "none" };
		const char *missed    = rows ? NULL : "no row to pick";
		for (unsigned k = 0; k < 4 && !missed; k++) {
			n = controls_get(p, c, CTL_MAX);
			if (!ctl_by_name(c, n, ROW)) {
				click_ctl(p, ctl_by_name(c, n, "aa"));
				(void)until(rows_listed, ROW, 3.0);
				n = controls_get(p, c, CTL_MAX);
			}
			const Ctl *row = ctl_by_label(c, n, ROW, MODE[k]);
			click_ctl(p, row);
			if (!row || !until(antialias_is, ECHO[k], 3.0))
				missed = MODE[k];
		}
		check("each row is a pick the state follows", !missed,
			  missed ? missed : "");
	}
}

/* What the state says of the two knobs a section_window check asks of the
 * window manager, and of the width a resize asked for: the window server's
 * answer, waited for rather than assumed. */
static bool maximized_is(void *ud)
{
	State st;
	state_read(&st, state_json());
	return st.maximized == *(const bool *)ud;
}

static bool fullscreen_is(void *ud)
{
	State st;
	state_read(&st, state_json());
	return st.fullscreen == *(const bool *)ud;
}

static bool width_is(void *ud)
{
	State st;
	state_read(&st, state_json());
	const double w = *(const double *)ud;
	return st.window_w > w - 1.5 && st.window_w < w + 1.5;
}

static void window_maximize(Port *p);

static void section_window(Port *p)
{
	section("window");
	g_port = p;
	static char title[] = "round";
	ask(p, "window", "{\"title\":\"%s\"}", title);
	const bool titled = until(title_is, title, 3.0);
	State      st;
	state_read(&st, state_json());
	check("the title is set", titled, st.title);
	/* Waited for, the manager's own transition being an animated one on
	 * macOS (a second or more) and a round's sleep never enough there. */
	bool on = true;
	ask(p, "window", "{\"fullscreen\":true}");
	check("fullscreen on", until(fullscreen_is, &on, 15.0), "");
	on = false;
	ask(p, "window", "{\"fullscreen\":false}");
	check("and off", until(fullscreen_is, &on, 15.0), "");

	/* The window is the output on KMS, where a maximize would be a mode set
	 * and a size is nobody's to grant. */
	if (!strcmp(st.backend, "KMS"))
		return;
	/* Maximized and back: what the manager did, which the state reports, and
	 * the size it gives -- the output's own width, which is larger than the
	 * window's or, for a window that opened wider than its monitor, smaller
	 * (schenker's eDP, 1600 points on a 1536-point panel). Not asked of a
	 * manager that has none to give (--no-maximize): sway sets no state and
	 * hands the window the output's width, which the size asked next then
	 * starts from. */
	if (g_no_maximize) {
		if (!g_quiet)
			printf("%-58s skip  the window manager grants no maximize\n",
				   "maximized");
	} else {
		window_maximize(p);
	}

	/* A size asked of the window manager, in points, and the size it gives
	 * back; then the one it had. The width the request named is what the
	 * state is waited for, which is what the manager granted. */
	state_read(&st, state_json());
	double w0 = st.window_w, h0 = st.window_h;
	double w1 = w0 > 480 ? w0 - 120 : w0 + 120;
	/* The knob sizes the area under the titlebar (fnl_request_size_pt()):
	 * the window less its bar is asked, so a size given back is the window
	 * it was and not one a bar taller. */
	const double bw = st.content_w > 0 ? st.window_w - st.content_w : 0;
	const double bh = st.content_h > 0 ? st.window_h - st.content_h : 0;
	char         args[96];
	snprintf(args, sizeof args, "{\"size\":{\"w\":%.0f,\"h\":%.0f}}", w1 - bw,
			 h0 - bh);
	ask(p, "window", "%s", args);
	bool sized = until(width_is, &w1, 15.0);
	if (!sized) {
		ask(p, "window", "%s", args);
		sized = until(width_is, &w1, 15.0);
	}
	check("a size asked is the size it takes", sized, "");
	snprintf(args, sizeof args, "{\"size\":{\"w\":%.0f,\"h\":%.0f}}", w0 - bw,
			 h0 - bh);
	ask(p, "window", "%s", args);
	check("and back to the one it had", until(width_is, &w0, 15.0), "");
}

/* Maximized and back, and the size the manager gave meanwhile. */
static void window_maximize(Port *p)
{
	State st;
	bool  on = true;
	ask(p, "window", "{\"maximized\":true}");
	bool maxed = until(maximized_is, &on, 15.0);
	if (!maxed) {
		ask(p, "window", "{\"maximized\":true}");
		maxed = until(maximized_is, &on, 15.0);
	}
	check("maximized", maxed, "");
	/* The size comes with the manager's configure, which may land after the
	 * state that says maximized: waited for, as any size is here. */
	char sizes[64] = "";
	bool wide      = false;
	const double wend = now_s() + 15.0 * patience();
	while (now_s() < wend && !wide) {
		state_read(&st, state_json());
		snprintf(sizes, sizeof sizes, "%.0f of %.0f pt", st.window_w,
				 st.out_w);
		/* Within a twentieth of the output's width: the work area of a
		 * desktop with a bar down a side, and the inset XWayland's own
		 * frame leaves (67 points of the desk's 3840), are the manager's
		 * to give. A window a maximize only flagged is its old size, far
		 * from it either way. */
		wide = st.out_w > 0 && st.window_w > st.out_w * 0.95 &&
			   st.window_w < st.out_w * 1.05;
		if (!wide)
			sleep_s(0.05);
	}
	check("and as wide as the output", wide, sizes);
	on = false;
	ask(p, "window", "{\"maximized\":false}");
	bool restored = until(maximized_is, &on, 15.0);
	/* Weston 15's desktop-shell drops the first unset_maximized now and
	 * then (the Pi, 2026-11-30: one round in two): asked again, as the
	 * library asks on the next call, before the request is believed lost. */
	if (!restored) {
		ask(p, "window", "{\"maximized\":false}");
		restored = until(maximized_is, &on, 15.0);
	}
	check("and restored", restored, "");
}

static void section_pointer(Port *p)
{
	section("pointer");
	g_port = p;
	State st;
	state_read(&st, state_json());
	const double x = st.content_x + st.content_w / 2.0;
	const double y = st.content_y + st.content_h / 2.0;
	ask(p, "window", "{\"release_pointer\":true}");
	(void)events_text(p, 0.1, NULL);
	click_at(p, x, y);
	const char *ev = events_text(p, 1.5, "capture 1");
	check("a click in the scene captures the pointer",
		  strstr(ev, "capture 1") != NULL, ev);
	(void)events_text(p, 0.1, NULL);
	ask(p, "pointer", "{\"action\":\"relative\",\"dx\":40,\"dy\":30}");
	/* The figures sent, unscaled: a relative motion is in points. */
	ev = events_text(p, 1.5, "relative 40.0 30.0");
	check("captured motion arrives as relative",
		  strstr(ev, "relative 40.0 30.0") != NULL, ev);
	tap(p, "F9");
	(void)events_text(p, 1.0, "capture 0");
}

static void section_capture(Port *p)
{
	section("capture");
	g_port = p;
	if (!ask(p, "capture", "{\"max_width\":0}") || p->image.n < 32) {
		check("capture reads the frame back", false, "no image");
		return;
	}
	/* The PNG's IHDR: eight bytes of signature, four of length and four of
	 * type, then the width and the height big-endian. */
	unsigned char head[32];
	size_t        got = 0;
	const char   *b64 = p->image.p;
	static const signed char D[256] = { 0 };
	static signed char        dec[256];
	static bool               init;
	if (!init) {
		memset(dec, -1, sizeof dec);
		for (int i = 0; i < 64; i++)
			dec[(unsigned char)"ABCDEFGHIJKLMNOPQRSTUVWXYZ"
								"abcdefghijklmnopqrstuvwxyz0123456789+/"[i]] = (signed char)i;
		init = true;
	}
	(void)D;
	unsigned acc = 0;
	int      bits = 0;
	for (const char *q = b64; *q && got < sizeof head; q++) {
		const signed char v = dec[(unsigned char)*q];
		if (v < 0)
			continue;
		acc = (acc << 6) | (unsigned)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			head[got++] = (unsigned char)((acc >> bits) & 0xFF);
		}
	}
	if (got < 24 || memcmp(head + 1, "PNG", 3) != 0) {
		check("capture reads the frame back", false, "not a PNG");
		return;
	}
	const unsigned w = (unsigned)head[16] << 24 | (unsigned)head[17] << 16 |
					   (unsigned)head[18] << 8 | head[19];
	const unsigned h = (unsigned)head[20] << 24 | (unsigned)head[21] << 16 |
					   (unsigned)head[22] << 8 | head[23];
	State          st;
	state_read(&st, state_json());
	const double sc = st.scale120 / 120.0;
	const double want_w = (double)(int)(st.window_w * sc + 0.5) + 2 * st.margin;
	const double want_h = (double)(int)(st.window_h * sc + 0.5) + 2 * st.margin;
	char info[96];
	snprintf(info, sizeof info, "%ux%u, %.0fx%.0f wanted", w, h, want_w,
			 want_h);
	check("capture reads the frame back", true, "");
	check("it is the window and its grab ring",
		  (double)w + 3.0 >= want_w && (double)w <= want_w + 3.0 &&
			  (double)h + 3.0 >= want_h && (double)h <= want_h + 3.0,
		  info);
}

/* ---- the log, by the level the sink was handed --------------------------- */

/* A warning one of the round's environments prints when the round goes
 * right, which a round must not call a defect. */
static bool warn_expected(const char *t)
{
	static const char *const OK[] = {
		/* size_await()'s bound on a resize, which NVIDIA's driver runs
		 * past. */
		"no frame at the new size in ",
		/* The debug layer's absence, where a Direct3D 12 round asks for it:
		 * the validation layer beside it is Vulkan's. */
		"the Direct3D 12 debug layer is not installed",
		/* X11 with no window manager, which is the bare machine's. */
		"no EWMH window manager is running",
		/* Every swapchain stale at once, which the library nudges the
		 * size for (the bare machine's Intel). */
		"every swapchain at the window's own size is out of date",
		/* A compositor that answers xdg-decoration with server-side, beside
		 * the library's own titlebar: client-side decorations are assumed
		 * and not negotiated, the tree's known limitation, and a round's
		 * checks are the library's own. sway says it of a window no rule
		 * has floated yet, so at the opening on fpbox; KWin of one its user
		 * took the frame off, and of every fullscreen one, where it is not
		 * reported (DESIGN *Decorations*). */
		"the compositor imposed server-side decorations",
		/* FreeBSD's kernel has no netlink uevent socket, so a GPU plugged
		 * in later is not heard of and KMS rescans on a deadline instead
		 * (2026-11-30, fpbox). */
		"no uevents here; a GPU plugged in later is not seen",
		/* F10 on a KMS machine with one output, which stress's second
		 * window section asks before this round reads the same window's
		 * log, and records as not applicable (the Pi and fpbox,
		 * 2026-12-02). */
		"KMS: every output is another window's",
	};
	for (size_t i = 0; i < sizeof OK / sizeof OK[0]; i++)
		if (!strncmp(t, OK[i], strlen(OK[i])))
			return true;
	/* The machine's own keyboard, which the round holds (input_hold.c)
	 * before the program starts: the KMS backend grabs keyboards itself,
	 * finds that one held and has the round's uinput keyboard alone, which
	 * is what the hold is for. The node's name is in the middle. */
	if (!strncmp(t, "KMS: event", 10) &&
		strstr(t, " is held by another program"))
		return true;
	/* A driver that scales no plane, asked by the modes section for a mode
	 * of another shape than the panel's: said once a mode, and the mode
	 * shown stretched, which that section checks (fit_is()). */
	if (!strncmp(t, "KMS: ", 5) && strstr(t, " would not squeeze ") &&
		strstr(t, "stretched to the panel instead"))
		return true;
	/* A fault the program's own environment armed (FNL_FAULT in a launcher's
	 * environment, before the round began): the library saying it did as it
	 * was asked, which is no warning of the round's. The section that forces
	 * one runs after this check, so its own noise is never read. */
	return !strncmp(t, "FNL_FAULT: '", 12);
}

/* What the port has said it logged, judged as it is read: the library keeps
 * the newest few lines, and a section can log one a mode, so the log is read
 * after each and not once at the end. */
static double g_warn_seen;   /* the count at the last reading */
static double g_warn_unread; /* lines gone before they were read */
static int    g_warn_bad;
static Str    g_warn_first;
static bool   g_warn_answered;

static void log_read(Port *p)
{
	const char  *t     = ask(p, "log", "{}");
	const double count = t ? json_num_at(t, "count", -1) : -1.0;
	g_warn_answered    = count >= 0;
	if (count <= g_warn_seen)
		return;
	const double fresh = count - g_warn_seen;
	double       got   = 0;
	/* Each `{"level":...,"text":...}` of the lines, the newest first; the
	 * parse is the shape the tool answers, as the rest of this program's
	 * JSON reading is. */
	for (const char *at = t;
		 got < fresh && (at = strstr(at, "\"text\":")) != NULL; got++) {
		Str s = { 0 };
		const char *after = json_unescape(at + strlen("\"text\":"), &s);
		if (!after) {
			str_free(&s);
			break;
		}
		if (!warn_expected(s.p ? s.p : "") && !g_warn_bad++)
			str_adds(&g_warn_first, s.p ? s.p : "");
		str_free(&s);
		at = after;
	}
	g_warn_unread += fresh - got;
	g_warn_seen = count;
}

static void section_log(Port *p)
{
	section("log");
	g_port = p;
	log_read(p);
	if (!check("the port says what it logged", g_warn_answered, "no reply"))
		return;
	char info[400];
	if (g_warn_bad)
		snprintf(info, sizeof info, "%d, the first: %.300s", g_warn_bad,
				 g_warn_first.p ? g_warn_first.p : "");
	else if (g_warn_unread > 0)
		snprintf(info, sizeof info, "%.0f more were gone before a reading",
				 g_warn_unread);
	else
		snprintf(info, sizeof info, "clean");
	check("and no warning in it was unexpected", g_warn_bad == 0, info);
}

/* ---- the leaving --------------------------------------------------------- */

/* Whether the port has stopped answering: the end of a program that is
 * nobody's child here. */
static bool port_gone(void *ud)
{
	return !ask(ud, "process", "{}");
}

/* Such a program's last words -- LeakSanitizer's report is written as it
 * exits -- come after its port has gone, and nothing says when they are
 * over: its log is read until it has been still for a while. */
static void log_settled(Prog *pr)
{
	size_t       had = 0;
	double       at  = now_s();
	const double end = at + 20.0 * patience();
	while (now_s() < end && now_s() - at < 2.0 * patience()) {
		sleep_s(0.1);
		lines_read(pr);
		if (pr->lines.n != had) {
			had = pr->lines.n;
			at  = now_s();
		}
	}
}

static void section_leaving(Prog *pr, Port *p)
{
	section("leaving");
	g_port = p;
	tap(p, "Escape");
	/* A program somebody else started has no status for this one to read: its
	 * going is what can be claimed of it. */
	if (pr->pid <= 0) {
		pr->ended = until(port_gone, p, 40.0);
		check("closes on Escape", pr->ended, pr->ended ? "" : "still there");
		if (pr->ended)
			log_settled(pr);
	} else {
		const double end = now_s() + 40.0 * patience();
		while (!pr->ended && now_s() < end) {
			int rc = 0;
			if (pf_proc_ended(pr->pid, &rc)) {
				pr->ended = true;
				pr->rc    = rc;
			} else {
				sleep_s(0.05);
			}
		}
		char info[48] = "still there";
		if (pr->ended)
			snprintf(info, sizeof info, "status %d", pr->rc);
		check("exits on Escape", pr->ended && pr->rc == 0, info);
	}
	lines_read(pr);
	const char *bad = pr->lines.p ? sanitizer_report(pr->lines.p) : NULL;
	check("no sanitizer report in the log", bad == NULL, bad ? bad : "");
}

/* ---- another GPU, and the box that moves to it --------------------------- */

typedef struct {
	char name[96];
	bool current;
	bool software;
} Gpu;

static int gpus_get(Port *p, Gpu *out, int max)
{
	const char *json = ask(p, "state", "{\"live\":false}");
	int         n    = 0;
	if (!json)
		return 0;
	const char *at = strstr(json, "\"gpus\":[");
	if (!at)
		return 0;
	at += strlen("\"gpus\":[");
	while (n < max && (at = strstr(at, "{\"name\":")) != NULL) {
		at++;
		Str v = { 0 };
		if (!json_str_at(at, "name", &v))
			break;
		snprintf(out[n].name, sizeof out[n].name, "%s", v.p ? v.p : "");
		str_free(&v);
		/* The flags follow the name in the same object, so they are read
		 * from the text that starts at it. */
		out[n].current =
			json_bool_at(at, "current", false);
		/* The kind before this object's current: the kind of a later
		 * object is not this one's, and a missing current is no pointer
		 * to compare. */
		const char *kind = strstr(at, "\"kind\":\"software\"");
		const char *cur  = strstr(at, "\"current\"");
		out[n].software  = kind != NULL && (cur == NULL || kind < cur);
		n++;
	}
	return n;
}

/* The renderer in use, as fnl_state's "renderer" names it ("Vulkan",
 * "Metal"): what tells a move to another renderer's GPU from a move between
 * one renderer's, where the two may list one device by the same name. */
static bool renderer_is(const char *want)
{
	State s;
	state_read(&s, state_json());
	return !strcmp(s.renderer, want);
}

static bool gpu_is(const char *name)
{
	State s;
	state_read(&s, state_json());
	Str v = { 0 };
	const bool same = json_str_at(s.raw, "gpu", &v) && v.p &&
					  !strcmp(v.p, name);
	str_free(&v);
	return same;
}

/* The row of the GPU box that names the Nth GPU: the box numbers its rows
 * `1  <name> (kind)`, so the number and a space is what to look for. */
static const Ctl *gpu_row(const Ctl *c, int n, int index)
{
	char want[16];
	snprintf(want, sizeof want, "%d ", index);
	for (int i = 0; i < n; i++)
		if (!strcmp(c[i].name, "gpu_row") &&
			!strncmp(c[i].label, want, strlen(want)))
			return &c[i];
	return NULL;
}

/* Whether the state's list is whole after a move: the row it marks current
 * names the GPU it names in use. The list's current follows the device by a
 * publish, and a request made in the gap names the GPU the library still
 * believes it is on -- which fnl_request_gpu()'s guard refuses, the move
 * silently not asked (seen under asan on schenker's X11, 2026-11-28: the
 * state said Intel while the list's row 0, NVIDIA, was still current). */
static bool landed_whole(Port *p)
{
	Str  v = { 0 };
	State st;
	state_read(&st, state_json());
	if (!json_str_at(st.raw, "gpu", &v) || !v.p) {
		str_free(&v);
		return false;
	}
	Gpu      g[16];
	const int n    = gpus_get(p, g, 16);
	bool      same = false;
	for (int i = 0; i < n && !same; i++)
		same = g[i].current && !strcmp(g[i].name, v.p);
	str_free(&v);
	return same;
}

static void section_gpus(Port *p, const char *variant)
{
	section("gpus");
	g_port = p;
	Gpu g[16];
	int n     = gpus_get(p, g, 16);
	int home  = -1;
	int other = -1;
	/* Under tsan no window goes where ThreadSanitizer cannot follow: a
	 * software device, or NVIDIA's own driver. */
	const bool tsan = !strcmp(variant, "tsan");
	for (int i = 0; i < n; i++) {
		if (g[i].current)
			home = i;
		else if (other < 0 &&
				 !(tsan && (g[i].software || nvidia_own(g[i].name))))
			other = i;
	}
	if (home < 0) {
		/* No row says it is in use -- a device or renderer swap in
		 * between. Nothing here can name the way back. */
		check("a GPU is in use", false, "none of the list is current");
		return;
	}
	if (other < 0) {
		check("another GPU to move to", true, "one listed");
		return;
	}
	/* The renderer the window opened on, and whether the two entries name
	 * one device: the Mac's Vulkan and Metal list the same Intel GPU, and
	 * a name asks for the first match. */
	char opened[32] = "";
	{
		State st;
		state_read(&st, state_json());
		snprintf(opened, sizeof opened, "%s", st.renderer);
	}
	const bool twins = !strcmp(g[home].name, g[other].name);
	Ctl c[CTL_MAX];
	int cn = controls_get(p, c, CTL_MAX);
	const Ctl *box = ctl_by_name(c, cn, "gpu");
	if (!box) {
		check("the GPU box is in the titlebar", false, "");
		return;
	}
	static char ROW[] = "gpu_row";
	click_ctl(p, box);
	(void)until(rows_listed, ROW, 3.0);
	cn = controls_get(p, c, CTL_MAX);
	const Ctl *row = gpu_row(c, cn, other + 1);
	if (!row) {
		check("the GPU box has a row for the second GPU", false, "");
		click_ctl(p, ctl_by_name(c, cn, "gpu"));
		return;
	}
	click_ctl(p, row);
	const double end = now_s() + 60.0 * patience();
	bool         moved = false;
	while (now_s() < end && !moved) {
		moved = twins ? !renderer_is(opened) : gpu_is(g[other].name);
		if (!moved)
			sleep_s(0.1);
	}
	check("the GPU box moves the window to the other GPU", moved,
		  g[other].name);
	/* The landing's publish, before the way back is asked (landed_whole). */
	const double whole_end = now_s() + 5.0 * patience();
	while (now_s() < whole_end && !landed_whole(p))
		sleep_s(0.05);
	/* Back by name: the list re-ranks as figures arrive, so an index read
	 * before the move is another GPU after it, and the tool takes part of a
	 * name anyway. */
	char args[256];
	if (twins) {
		/* Asked by its index: of the two rows that name one device, the
		 * one not in use is the way back, and a name would take the
		 * first of them. */
		Gpu       now[16];
		const int nn  = gpus_get(p, now, 16);
		int       cur = -1, k = -1;
		for (int i = 0; i < nn; i++)
			if (now[i].current)
				cur = i;
		for (int i = 0; i < nn && cur >= 0 && k < 0; i++)
			if (i != cur && !strcmp(now[i].name, g[home].name))
				k = i;
		if (k >= 0)
			snprintf(args, sizeof args, "{\"gpu\":%d}", k);
		else
			snprintf(args, sizeof args, "{\"gpu\":\"%.200s\"}",
					 g[home].name);
	} else {
		snprintf(args, sizeof args, "{\"gpu\":\"%.200s\"}", g[home].name);
	}
	ask(p, "window", "%s", args);
	const double back_end = now_s() + 60.0 * patience();
	double       again    = now_s() + 5.0 * patience();
	bool         back     = false;
	while (now_s() < back_end && !back) {
		back = twins ? renderer_is(opened) : gpu_is(g[home].name);
		if (!back)
			sleep_s(0.1);
		/* Twins are asked again from a fresh list: landed_whole() cannot
		 * tell them apart by name, so the list read above may still have
		 * marked the row moved from as current -- the Mac's gc tree,
		 * slower to publish -- and the index asked for was then the row
		 * the window is on, which moves nothing. Asking for that is
		 * harmless, so a fresh ask each few seconds is too. */
		if (!back && twins && now_s() > again) {
			Gpu       now[16];
			const int nn  = gpus_get(p, now, 16);
			int       cur = -1, k = -1;
			for (int i = 0; i < nn; i++)
				if (now[i].current)
					cur = i;
			for (int i = 0; i < nn && cur >= 0 && k < 0; i++)
				if (i != cur && !strcmp(now[i].name, g[home].name))
					k = i;
			if (k >= 0)
				ask(p, "window", "{\"gpu\":%d}", k);
			again = now_s() + 5.0 * patience();
		}
	}
	check("and back to the one it opened on", back, g[home].name);
	check("the window still draws", draws_on(10.0), "");
	(void)variant;
}

/* ---- another output, which is the window server's to answer -------------- */

/* The outputs `state` lists, and the one the window is on. */
static int outputs_get(Port *p, char names[][32], int max, char *cur, size_t cn)
{
	const char *json = ask(p, "state", "{\"live\":false}");
	int         n    = 0;
	cur[0]           = '\0';
	if (!json)
		return 0;
	Str v = { 0 };
	if (json_str_at(json, "output", &v))
		snprintf(cur, cn, "%s", v.p ? v.p : "");
	str_free(&v);
	const char *at = strstr(json, "\"outputs\":[");
	if (!at)
		return 0;
	at += strlen("\"outputs\":[");
	while (n < max && *at == '"') {
		Str one = { 0 };
		const char *end = json_unescape(at, &one);
		if (!end)
			break;
		snprintf(names[n], 32, "%s", one.p ? one.p : "");
		str_free(&one);
		n++;
		at = end;
		if (*at == ',')
			at++;
	}
	return n;
}

static bool output_is(const char *name)
{
	State s;
	state_read(&s, state_json());
	Str v = { 0 };
	const bool same = json_str_at(s.raw, "output", &v) && v.p &&
					  output_name_is(v.p, v.n, name);
	str_free(&v);
	return same;
}

/* Asking for another output and back: the window's own rectangle is the
 * manager's to change, so what is checked is what the library was told and
 * that it draws there -- the picture is what `capture` reads back. */
static void section_output(Port *p, const char *backend)
{
	section("output");
	g_port = p;
	char names[8][32];
	char cur[32];
	int  n = outputs_get(p, names, 8, cur, sizeof cur);
	if (n < 2) {
		check("another output to move to", true, "one connected");
		return;
	}
	/* The window's output as the list names it, which is what a move takes:
	 * the state may say more of it (output_name_is()). */
	const char *home = NULL, *other = NULL;
	for (int i = 0; i < n; i++)
		if (!home && output_name_is(cur, strlen(cur), names[i]))
			home = names[i];
		else
			other = names[i];
	check("another output to move to", home && other, cur);
	if (!home || !other)
		return;
	/* A Wayland client places no window: the one output it names is the one
	 * a fullscreen window fills (wl_set_output()), so there the move is a
	 * fullscreen window's, and the window comes back out of it at the end.
	 * Where it lands on leaving is the compositor's, and is not checked. */
	const bool fs = !strcmp(backend, "wayland");
	if (fs) {
		bool on = true;
		ask(p, "window", "{\"fullscreen\":true}");
		if (!check("a fullscreen window to move",
				   until(fullscreen_is, &on, 15.0), "")) {
			ask(p, "window", "{\"fullscreen\":false}");
			return;
		}
	}
	char args[320];
	snprintf(args, sizeof args, "{\"output\":\"%s\"}", other);
	ask(p, "window", "%s", args);
	const double end = now_s() + 20.0 * patience();
	bool         moved = false;
	while (now_s() < end && !moved) {
		moved = output_is(other);
		if (!moved)
			sleep_s(0.05);
	}
	check("the window moves to another output", moved, other);
	/* A monitor that leaves the bus as it wakes sends the window back for a
	 * moment, and the library takes it there again: the move is one that has
	 * held. */
	const double hold_end = now_s() + 15.0 * patience();
	double       since    = -1.0;
	bool         held     = false;
	while (now_s() < hold_end && !held) {
		if (!output_is(other))
			since = -1.0;
		else if (since < 0.0)
			since = now_s();
		else
			held = now_s() - since >= 2.0;
		sleep_s(0.05);
	}
	check("and stays there", held, other);
	check("and draws there", draws_on(10.0), "");
	check("and a frame reads back from it",
		  ask(p, "capture", "{\"max_width\":200}") && p->image.n > 0, "");
	snprintf(args, sizeof args, "{\"output\":\"%s\"}", home);
	ask(p, "window", "%s", args);
	const double back_end = now_s() + 20.0 * patience();
	bool         back     = false;
	while (now_s() < back_end && !back) {
		back = output_is(home);
		if (!back)
			sleep_s(0.05);
	}
	check("and back to the one it opened on", back, home);
	if (fs) {
		bool on = false;
		ask(p, "window", "{\"fullscreen\":false}");
		check("and out of fullscreen", until(fullscreen_is, &on, 15.0), "");
	}
}

/* ---- the output's display modes, where the window is the output ---------- */

typedef struct {
	int    w, h;
	double hz;
	bool   current;
} Mode;

#define MODES_MAX 64

/* The modes `state` lists for the output the window is on, in its order --
 * largest first, the faster first within a size -- each
 * {"w":..,"h":..,"hz":..,"current":..}. */
static int modes_of(const char *json, Mode *out, int max)
{
	const char *at = json ? strstr(json, "\"modes\":[") : NULL;
	int         n  = 0;
	if (!at)
		return 0;
	at += strlen("\"modes\":[");
	while (n < max && *at == '{') {
		Mode m;
		memset(&m, 0, sizeof m);
		const char *end = strchr(at, '}');
		if (!end ||
			sscanf(at, "{\"w\":%d,\"h\":%d,\"hz\":%lf", &m.w, &m.h, &m.hz) !=
				3)
			break;
		const char *cur = strstr(at, "\"current\":true");
		m.current       = cur && cur < end;
		out[n++]        = m;
		at              = end + 1;
		if (*at == ',')
			at++;
	}
	return n;
}

static bool mode_same(const Mode *a, const Mode *b)
{
	const double d = a->hz - b->hz;
	return a->w == b->w && a->h == b->h && d > -0.01 && d < 0.01;
}

/* The mode in force is `ud`, and the output's refresh is its. */
static bool mode_is(void *ud)
{
	const Mode *want = ud;
	const char *json = state_json();
	Mode        m[MODES_MAX];
	const int   n  = modes_of(json, m, MODES_MAX);
	const double hz = json_num_at(json, "output_hz", 0.0);
	for (int i = 0; i < n; i++)
		if (m[i].current)
			return mode_same(&m[i], want) && hz > want->hz - 0.01 &&
				   hz < want->hz + 0.01;
	return false;
}

/* --modes: the walk's breadth. */
static enum { MODES_NONE, MODES_SPREAD, MODES_ALL } g_modes = MODES_SPREAD;

/* The modes walked on one output, from the one the window came in at,
 * `home` -- its preferred mode -- back to it. Every one with --modes all;
 * otherwise a spread that stands for the rest: another refresh of the home
 * size, which is a change of refresh alone; a mode of another shape than
 * the first's, which the library squeezes into the mode by default
 * (FnlAspect); the smallest; and one between. */
static int modes_walk_list(const Mode *m, int n, const Mode *home, Mode *out)
{
	int k = 0;
	if (g_modes == MODES_ALL) {
		for (int i = 0; i < n && k < MODES_MAX - 1; i++)
			if (!mode_same(&m[i], home))
				out[k++] = m[i];
		out[k++] = *home;
		return k;
	}
	int refresh = -1, shape = -1, mid = -1;
	/* Not `small`: rpcndr.h, which <windows.h> brings, defines that. */
	const int least = n - 1;
	for (int i = 0; i < n; i++) {
		if (refresh < 0 && m[i].w == home->w && m[i].h == home->h &&
			!mode_same(&m[i], home))
			refresh = i;
		if (shape < 0 && (long)m[i].w * m[0].h != (long)m[i].h * m[0].w)
			shape = i;
	}
	for (int i = n / 2; i < n && mid < 0; i++)
		if ((m[i].w != home->w || m[i].h != home->h) && i != shape &&
			i != least)
			mid = i;
	const int pick[] = { refresh, shape, mid, least };
	for (size_t j = 0; j < sizeof pick / sizeof pick[0]; j++) {
		const int i = pick[j];
		bool seen   = i < 0 || mode_same(&m[i], home);
		for (int q = 0; q < k && !seen; q++)
			seen = mode_same(&out[q], &m[i]);
		if (!seen)
			out[k++] = m[i];
	}
	/* The refresh alone first, from home, so its event is a refresh's. */
	out[k++] = *home;
	return k;
}

/* The size a mode's window is drawn at under the default FnlAspect, as
 * kms_sel_frame() makes it: the mode's own where that is the panel's shape,
 * otherwise one edge grown to the panel's shape and rounded, with square
 * pixels. The panel's shape is the largest mode's, which is the preferred
 * one on every monitor here. Waited for, not read once: the mode in force
 * is published as it is set, and the window's size with the first frame
 * drawn in it, so a state read between the two has the last mode's size.
 *
 * Or the mode's own size stretched, where the driver would not squeeze the
 * grown frame into the mode -- i915 before gen9 scales no plane (fpbox's
 * Sandy Bridge, 2026-12-16) -- which the library says once a mode and then
 * shows as FNL_ASPECT_STRETCH does, the pixels as wide as the stretch makes
 * them (DESIGN *A mode the panel shows otherwise than it is drawn*,
 * scan_fit_refused()). */
typedef struct {
	Port *port;
	Mode  mode, panel;
	char  seen[160];
} FitWant;

/* The modes the library said it would not squeeze into: said once a mode,
 * and the vsync pass sets each again, by when the line may have left the
 * log's newest eight. */
#define UNSQUEEZED_MAX 32
static struct {
	long gw, gh, mw, mh;
} g_unsqueezed[UNSQUEEZED_MAX];
static int g_unsqueezed_n;

static bool unsqueezed(Port *p, long gw, long gh, long mw, long mh)
{
	for (int i = 0; i < g_unsqueezed_n; i++)
		if (g_unsqueezed[i].gw == gw && g_unsqueezed[i].gh == gh &&
			g_unsqueezed[i].mw == mw && g_unsqueezed[i].mh == mh)
			return true;
	char said[96];
	snprintf(said, sizeof said, " would not squeeze %ldx%ld into %ldx%ld ", gw,
			 gh, mw, mh);
	const char *t = ask(p, "log", "{}");
	if (!t || !strstr(t, said))
		return false;
	if (g_unsqueezed_n < UNSQUEEZED_MAX) {
		g_unsqueezed[g_unsqueezed_n].gw = gw;
		g_unsqueezed[g_unsqueezed_n].gh = gh;
		g_unsqueezed[g_unsqueezed_n].mw = mw;
		g_unsqueezed[g_unsqueezed_n].mh = mh;
		g_unsqueezed_n++;
	}
	return true;
}

static bool fit_is(void *ud)
{
	FitWant *f = ud;
	State    s;
	state_read(&s, state_json());
	const double par = json_num_at(s.raw, "pixel_aspect", 1.0);
	const long   mw = f->mode.w, mh = f->mode.h;
	long w = mw, h = mh;
	const long pw = f->panel.w, ph = f->panel.h;
	if (pw > 0 && ph > 0) {
		if (w * ph < h * pw)
			w = (h * pw + ph / 2) / ph;
		else
			h = (w * ph + pw / 2) / pw;
	}
	snprintf(f->seen, sizeof f->seen, "%.0fx%.0f, %ldx%ld wanted, pixels "
			 "%.3f wide", s.width, s.height, w, h, par);
	if (s.width == (double)w && s.height == (double)h && par > 0.999 &&
		par < 1.001)
		return true;
	if ((w == mw && h == mh) || s.width != (double)mw ||
		s.height != (double)mh)
		return false;
	/* As wide as the panel's shape over the mode's. */
	const double wide = (double)(pw * mh) / (double)(ph * mw);
	if (par - wide > 0.002 || wide - par > 0.002 ||
		!unsqueezed(f->port, w, h, mw, mh))
		return false;
	snprintf(f->seen, sizeof f->seen, "%dx%d stretched, pixels %.3f wide: the "
			 "driver would not squeeze %dx%d into it, as said", (int)mw,
			 (int)mh, par, (int)w, (int)h);
	return true;
}

/* One mode set and what comes of it: the mode in force and its refresh
 * published, a frame read back in it, the window the size fit_is() says
 * with square pixels (FnlAspect), and where the size stayed and the
 * refresh moved, an output event saying so. `panel` is the output's
 * largest mode. */
static void mode_set_one(Port *p, const Mode *m, const Mode *panel,
						 const Mode *was, const char *out, bool vsync)
{
	char what[96], args[160];
	snprintf(what, sizeof what, "%s %dx%d %.2f Hz%s", out, m->w, m->h, m->hz,
			 vsync ? ", vsync" : "");
	(void)events_text(p, 0.0, NULL);
	snprintf(args, sizeof args, "{\"mode\":{\"w\":%d,\"h\":%d,\"hz\":%.3f}}",
			 m->w, m->h, m->hz);
	ask(p, "window", "%s", args);
	Mode want = *m;
	if (!check("the mode is set, at its refresh", until(mode_is, &want, 20.0),
			   what))
		return;
	check("and a frame reads back in it",
		  ask(p, "capture", "{\"max_width\":200}") && p->image.n > 0, what);
	FitWant fit;
	memset(&fit, 0, sizeof fit);
	fit.mode  = *m;
	fit.panel = *panel;
	fit.port  = p;
	const bool fits = until(fit_is, &fit, 10.0);
	check("the window the mode's size, or grown to the panel's shape",
		  fits, fit.seen);
	if (was && was->w == m->w && was->h == m->h && !mode_same(was, m))
		check("a refresh alone moved is an output event",
			  strstr(events_text(p, 3.0, "output "), "output ") != NULL,
			  what);
}

/* The modes of every output, set one after another with the titlebar
 * hidden -- the window fullscreen, which on KMS is the bar off and the
 * output whole -- with vsync off, the copy path, and on, the display path
 * where the mode is shown as it is. The window, the output, the mode and
 * vsync are put back as they were. */
static void section_modes(Port *p)
{
	if (g_modes == MODES_NONE)
		return;
	section("modes");
	g_port = p;
	Mode m[MODES_MAX];
	int  n = modes_of(ask(p, "state", "{\"live\":false}"), m, MODES_MAX);
	State st;
	state_read(&st, state_json());
	if (!n) {
		/* A window server owns the modes of its outputs. On KMS they are the
		 * window's, and the one in force is listed at the least. */
		const bool kms = !strcmp(st.backend, "KMS");
		check("display modes to walk", *st.backend && !kms,
			  !*st.backend ? "no state"
			  : kms        ? "none listed"
						   : "none: the window server owns the modes");
		return;
	}
	char names[8][32], home_out[32];
	const int outs = outputs_get(p, names, 8, home_out, sizeof home_out);
	const bool vsync_was = st.vsync, fs_was = st.fullscreen;
	bool on = true;
	ask(p, "window", "{\"fullscreen\":true}");
	if (!check("the titlebar hidden for the walk",
			   until(fullscreen_is, &on, 15.0), ""))
		return;
	const char *home_name = NULL;
	for (int o = 0; o < outs; o++)
		if (output_name_is(home_out, strlen(home_out), names[o]))
			home_name = names[o];
	/* The output the window opened on last, so the walk ends there. */
	for (int pass = 0; pass < 2; pass++)
		for (int o = 0; o < outs; o++) {
			const bool is_home = names[o] == home_name;
			if (is_home != (pass == 1))
				continue;
			if (!output_is(names[o])) {
				ask(p, "window", "{\"output\":\"%s\"}", names[o]);
				bool there = false;
				const double end = now_s() + 20.0 * patience();
				while (now_s() < end && !(there = output_is(names[o])))
					sleep_s(0.05);
				if (!check("the window moves to the output", there,
						   names[o]))
					continue;
			}
			Mode here[MODES_MAX];
			const int k =
				modes_of(ask(p, "state", "{\"live\":false}"), here,
						 MODES_MAX);
			Mode home;
			memset(&home, 0, sizeof home);
			for (int i = 0; i < k; i++)
				if (here[i].current)
					home = here[i];
			if (!check("a mode in force there", home.w > 0, names[o]))
				continue;
			Mode walk[MODES_MAX];
			const int w = modes_walk_list(here, k, &home, walk);
			for (int v = 0; v < 2; v++) {
				const bool vsync = v == 1;
				ask(p, "window", "%s",
					vsync ? "{\"vsync\":true}" : "{\"vsync\":false}");
				const Mode *was = &home;
				for (int i = 0; i < w; i++) {
					mode_set_one(p, &walk[i], &here[0], was, names[o],
								 vsync);
					was = &walk[i];
					log_read(p);
				}
			}
		}
	ask(p, "window", "%s",
		vsync_was ? "{\"vsync\":true}" : "{\"vsync\":false}");
	if (home_name && !output_is(home_name))
		ask(p, "window", "{\"output\":\"%s\"}", home_name);
	if (!fs_was) {
		bool off = false;
		ask(p, "window", "{\"fullscreen\":false}");
		check("and the titlebar back after it",
			  until(fullscreen_is, &off, 15.0), "");
	}
}

/* ---- the faults a Debug tree can be made to take ------------------------- */

static void section_faults(Port *p, Prog *pr, const char *variant)
{
	/* The tool is in a Debug tree's port alone. */
	if (strcmp(variant, "asan") != 0 && strcmp(variant, "tsan") != 0 &&
		strcmp(variant, "gc") != 0)
		return;
	section("faults");
	g_port = p;
	const char *r = ask(p, "fault", "{\"spec\":\"-frame-record\"}");
	if (!r || !strstr(r, "applied")) {
		check("the fault tool is there", false, r ? r : "no reply");
		return;
	}
	check("the fault tool is there", true, "");
	/* One site after another in one lifetime: each forced, waited for, and
	 * let go, with a frame read back after it -- a window that still draws
	 * is a picture and not only a line. */
	static const char *const SITE[] = { "frame-record", "frame-submit",
										"device-lost" };
	static const char *const LINE[] = { "FNL_FAULT: 'frame-record' fired",
										"FNL_FAULT: 'frame-submit' fired",
										"FNL_FAULT: 'device-lost' fired" };
	/* The recording's and the submit's sites are Vulkan's draw_frame()
	 * alone (src/core/fault.c); Direct3D 12 and Metal have no call there
	 * that returns a failure to force, and an armed site nothing reaches
	 * never fires. */
	const bool vulkan = renderer_is("Vulkan");
	for (unsigned i = 0; i < 3; i++) {
		if (!vulkan && i < 2) {
			if (!g_quiet)
				printf("%-58s skip  %s is Vulkan's site\n",
					   "a forced fault is taken", SITE[i]);
			continue;
		}
		char args[64];
		snprintf(args, sizeof args, "{\"spec\":\"%s\"}", SITE[i]);
		ask(p, "fault", "%s", args);
		const double end = now_s() + 30.0 * patience();
		bool         hit = false;
		int          k   = 0;
		while (now_s() < end && !hit) {
			/* A line the program on another machine said is there: the log
			 * is fetched while this waits, not only at the round's end --
			 * once a second, each fetch an ssh connection and a whole
			 * copy of the file. */
			if (g_sw_log[0] && g_ssh && k++ % 20 == 0)
				remote_log(g_ssh, g_sw_log, g_sw_local);
			hit = has_line(pr, LINE[i]);
			if (!hit)
				sleep_s(0.05);
		}
		snprintf(args, sizeof args, "{\"spec\":\"-%s\"}", SITE[i]);
		ask(p, "fault", "%s", args);
		check("a forced fault is taken", hit, SITE[i]);
		check("and the window draws on", draws_on(10.0), "");
		check("and a frame reads back from it",
			  ask(p, "capture", "{\"max_width\":200}") && p->image.n > 0, "");
	}
	/* Covered, as a renderer says it: forced, since DXGI cannot be made to
	 * say so on demand (DESIGN *Win32*) and most window servers have no word
	 * for it. The site is the frame loop's, so it is taken whatever draws. */
	Hidden hid = { "covered", "" };
	ask(p, "fault", "{\"spec\":\"occluded\"}");
	check("a window forced covered says why it is not shown",
		  until(hidden_is, &hid, 10.0), hid.got);
	ask(p, "fault", "{\"spec\":\"-occluded\"}");
	hid.want = "none";
	check("and that it is on screen once let go",
		  until(hidden_is, &hid, 10.0), hid.got);
	check("and the window draws on", draws_on(10.0), "");
}

/* ---- the modes of two windows, each an output ---------------------------- */

/* Both windows fullscreen, or both back: the bar off for the walk, as in
 * section_modes(), so the content is the window whole. */
static bool modes_two_fullscreen(Port *const ports[2], bool on)
{
	bool ok = true;
	for (int i = 0; i < 2; i++) {
		g_port = ports[i];
		ask(ports[i], "window", "%s",
			on ? "{\"fullscreen\":true}" : "{\"fullscreen\":false}");
		bool want = on;
		ok = until(fullscreen_is, &want, 15.0) && ok;
	}
	return ok;
}

/* Where each of two windows is an output of its own -- KMS, every output a
 * window -- each one's modes set while the other draws on: the first's
 * walked, the second's frames counted through every set and its mode left
 * as it was, then the second's the same way, then both at once, a mode each
 * from their walks, which their render threads commit side by side. Both
 * walks end at the modes they came in at. Whether the section ran. */
static bool section_modes_two(Port *one, Port *two)
{
	if (g_modes == MODES_NONE)
		return false;
	Port *const ports[2] = { one, two };
	Mode homes[2], panels[2], walks[2][MODES_MAX];
	int  nw[2];
	char outs[2][32];
	bool vsync[2];
	for (int i = 0; i < 2; i++) {
		g_port = ports[i];
		const char *json = ask(ports[i], "state", "{\"live\":false}");
		Mode m[MODES_MAX];
		const int n = modes_of(json, m, MODES_MAX);
		if (!n)
			return false; /* a window server's, or section_modes() failed */
		State st;
		state_read(&st, json);
		vsync[i] = st.vsync;
		Str s    = { 0 };
		outs[i][0] = '\0';
		if (json_str_at(json, "output", &s) && s.p)
			snprintf(outs[i], sizeof outs[i], "%s", s.p);
		str_free(&s);
		memset(&homes[i], 0, sizeof homes[i]);
		panels[i] = m[0];
		for (int j = 0; j < n; j++)
			if (m[j].current)
				homes[i] = m[j];
		nw[i] = homes[i].w > 0 ? modes_walk_list(m, n, &homes[i], walks[i])
							   : 0;
	}
	section("modes, a window each");
	if (!check("the two windows on two outputs",
			   outs[0][0] && outs[1][0] && strcmp(outs[0], outs[1]) != 0,
			   outs[1]) ||
		!check("each with a mode in force", nw[0] > 0 && nw[1] > 0, ""))
		return true;
	if (!check("both titlebars hidden for the walk",
			   modes_two_fullscreen(ports, true), ""))
		return true;
	for (int i = 0; i < 2; i++) {
		Port *p = ports[i], *q = ports[1 - i];
		const Mode *was = &homes[i];
		for (int j = 0; j < nw[i]; j++) {
			g_port = q;
			const double before = frames_of(q);
			g_port = p;
			mode_set_one(p, &walks[i][j], &panels[i], was, outs[i],
						 vsync[i]);
			was = &walks[i][j];
			g_port = q;
			char what[96];
			snprintf(what, sizeof what, "%s while %s is %dx%d %.2f Hz",
					 outs[1 - i], outs[i], walks[i][j].w, walks[i][j].h,
					 walks[i][j].hz);
			check("the other window draws on through the set",
				  frames_of(q) > before, what);
			Mode keep = homes[1 - i];
			check("and keeps its own mode", until(mode_is, &keep, 5.0),
				  what);
		}
	}
	/* Both at once: the two asks sent before either is waited for. The
	 * walks' last modes are the homes, so both end where they began. */
	const int steps = nw[0] < nw[1] ? nw[1] : nw[0];
	for (int j = 0; j < steps; j++) {
		const Mode *m[2] = { &walks[0][j < nw[0] ? j : nw[0] - 1],
							 &walks[1][j < nw[1] ? j : nw[1] - 1] };
		for (int i = 0; i < 2; i++)
			ask(ports[i], "window", "{\"mode\":{\"w\":%d,\"h\":%d,"
				"\"hz\":%.3f}}", m[i]->w, m[i]->h, m[i]->hz);
		for (int i = 0; i < 2; i++) {
			g_port = ports[i];
			Mode want = *m[i];
			char what[96];
			snprintf(what, sizeof what, "%s %dx%d %.2f Hz, both at once",
					 outs[i], want.w, want.h, want.hz);
			check("each window's mode is set beside the other's",
				  until(mode_is, &want, 20.0), what);
		}
	}
	check("and both titlebars back after it",
		  modes_two_fullscreen(ports, false), "");
	return true;
}

/* ---- the second window, through the port of its own ---------------------- */

/* What the testbed said of a second window it could not open, or NULL: a
 * machine with one output has no room for one on KMS, where a window is an
 * output, and the program ends there. */
static const char *second_refused(Prog *pr)
{
	static char why[200];
	lines_read(pr);
	const char *at = pr->lines.p ? strstr(pr->lines.p, "second window: ")
								 : NULL;
	if (!at || !strncmp(at, "second window: shown", 20))
		return NULL;
	at += strlen("second window: ");
	snprintf(why, sizeof why, "%.*s", (int)strcspn(at, "\n"), at);
	return why;
}

static void round_second(char *const envp[], const char *log_path,
						 const char *backend)
{
	section("second window");
	Prog pr;
	memset(&pr, 0, sizeof pr);
	char *argv[8];
	int   n = 0;
	char  self[1024];
	if (!pf_self_dir(self, sizeof self)) {
		check("the second window has a port of its own", false,
			  "cannot find this program's directory");
		return;
	}
	static char testbed[1024];
#if defined(_WIN32)
	snprintf(testbed, sizeof testbed, "%.900s\\fenestal-testbed.exe", self);
#else
	snprintf(testbed, sizeof testbed, "%.900s/fenestal-testbed", self);
#endif
	static char second[]      = "--second-window";
	static char frame_times[] = "--frame-times";
	argv[n++]                 = testbed;
	argv[n++]                 = second;
	argv[n++]                 = frame_times;
	argv[n]                   = NULL;
	prog_start(&pr, argv, envp, log_path);
	g_started = pr.pid;
	prog_sockets(&pr);
	if (!prog_wait_socket(&pr, 1, 30.0 * patience()) ||
		!prog_wait_socket(&pr, 2, 30.0 * patience())) {
		const char *why = second_refused(&pr);
		if (why && !strcmp(backend, "kms")) {
			if (!g_quiet)
				printf("%-58s skip  %s\n", "a second window", why);
		} else {
			log_tail(&pr, 10);
			check("the second window has a port of its own", false,
				  why ? why : "none");
		}
		if (!pr.ended) {
			pf_proc_end(pr.pid);
			(void)pf_proc_wait(pr.pid);
		}
		g_started = 0;
		return;
	}
	Port one, two;
	memset(&one, 0, sizeof one);
	memset(&two, 0, sizeof two);
	/* Both windows' ports are opened the same way: a connection each. */
	int fds[2];
	char paths[2][SOCK_MAX];
	snprintf(paths[0], sizeof paths[0], "%s", pr.sock);
	snprintf(paths[1], sizeof paths[1], "%.490s-2.sock", pr.base);
	for (int k = 0; k < 2; k++) {
		Port *pp = k ? &two : &one;
		fds[k]   = socket(AF_UNIX, SOCK_STREAM, 0);
		struct sockaddr_un addr;
		memset(&addr, 0, sizeof addr);
		addr.sun_family = AF_UNIX;
		const size_t pn = strlen(paths[k]);
		if (pf_sock_bad(fds[k]) || pn >= sizeof addr.sun_path)
			break;
		memcpy(addr.sun_path, paths[k], pn + 1);
		if (connect(fds[k], (struct sockaddr *)&addr, sizeof addr) != 0)
			break;
		pp->rfd = pp->wfd = fds[k];
		if (!rpc(pp, "initialize",
				 "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},"
				 "\"clientInfo\":{\"name\":\"round\",\"version\":\"1\"}}",
				 NULL))
			break;
	}
	State a, b;
	g_port = &one;
	state_read(&a, ask(&one, "state", "{\"live\":false}"));
	state_read(&b, ask(&two, "state", "{\"live\":false}"));
	/* A checker's second window is built slowly: its port answers before its
	 * size is its own, so the state is read until it is. */
	double end = now_s() + 15.0 * patience();
	while (now_s() < end && !(b.window_w > 0 && b.windows == 2)) {
		sleep_s(0.05);
		state_read(&b, ask(&two, "state", "{\"live\":false}"));
	}
	check("the second window is open", a.windows == 2 && b.windows == 2,
		  "windows");
	/* By the title, which the two never share: on KMS each is the size of
	 * its output, and two monitors may be alike. */
	check("and has a port of its own",
		  b.window_w > 0 && *b.title && strcmp(a.title, b.title) != 0,
		  b.title);
	/* A click in the second window's content, through its own port: the
	 * capture is that window's and not the first's. */
	g_port = &two;
	const double x = b.content_x + b.content_w / 2.0;
	const double y = b.content_y + b.content_h / 2.0;
	tap(&two, "F9");
	ask(&two, "window", "{\"release_pointer\":true}");
	click_at(&two, x, y);
	const char *ev = events_text(&two, 1.5, "capture 1");
	check("a click through the second's port captures there",
		  strstr(ev, "capture 1") != NULL, ev);
	State a2;
	g_port = &one;
	state_read(&a2, ask(&one, "state", "{\"live\":false}"));
	check("and the first window's pointer is not captured", !a2.captured, "");
	ask(&two, "window", "{\"release_pointer\":true}");
	if (section_modes_two(&one, &two))
		section("second window"); /* the rest of it */
	/* F10 through the first's port hides it, and its port goes with it. */
	g_port = &one;
	tap(&one, "F10");
	const double hide_end = now_s() + 10.0 * patience();
	bool         hidden   = false;
	while (now_s() < hide_end && !hidden) {
		state_read(&a, ask(&one, "state", "{\"live\":false}"));
		hidden = a.windows == 1;
		if (!hidden)
			sleep_s(0.05);
	}
	check("F10 hides it", hidden, "");
	tap(&one, "F10");
	const double show_end = now_s() + 10.0 * patience();
	bool         shown    = false;
	while (now_s() < show_end && !shown) {
		state_read(&a, ask(&one, "state", "{\"live\":false}"));
		shown = a.windows == 2;
		if (!shown)
			sleep_s(0.05);
	}
	check("and shows it again", shown, "");
	if (one.rfd > 0) {
		pf_close(one.rfd);
		if (one.wfd != one.rfd)
			pf_close(one.wfd);
	}
	if (two.rfd > 0) {
		pf_close(two.rfd);
		if (two.wfd != two.rfd)
			pf_close(two.wfd);
	}
	if (!pr.ended) {
		pf_proc_end(pr.pid);
		(void)pf_proc_wait(pr.pid);
	}
	g_started = 0;
	/* This program is the only one of a round with two windows' threads in
	 * it, so what a checker says of them is in this log alone. */
	lines_read(&pr);
	const char *bad = pr.lines.p ? sanitizer_report(pr.lines.p) : NULL;
	check("no sanitizer report in its log", bad == NULL, bad ? bad : "");
	str_free(&pr.lines);
}

/* ---- the ledger ---------------------------------------------------------- */

/* The failed checks as the ledger has them: a JSON array of their names,
 * which is what status.c prints beside a round's count. */
static void fails_json(Str *s)
{
	str_addc(s, '[');
	const char *p     = g_fails.p ? g_fails.p : "";
	bool        first = true;
	while (*p) {
		const char  *nl = strchr(p, '\n');
		const size_t n  = nl ? (size_t)(nl - p) : strlen(p);
		if (n) {
			if (!first)
				str_adds(s, ", ");
			Str name = { 0 };
			str_addf(&name, "%.*s", (int)n, p);
			ledger_json(s, name.p ? name.p : "");
			str_free(&name);
			first = false;
		}
		p = nl ? nl + 1 : p + n;
	}
	str_addc(s, ']');
}

/* The line status.c reads back: what was run where, by which instrument,
 * against which commit. The line's common part is ledger.c's, so the soak's
 * line is the same formatter's.
 *
 * `skip`, where it is not NULL, is the reason a round did not start: the line
 * then carries `skipped` and no checks, which is how status.c reports a
 * machine that was off or busy rather than one that failed. */
static void ledger_record(const char *env, const char *variant, double secs,
						  const char *skip)
{
	Str extra = { 0 };
	if (skip) {
		str_adds(&extra, "\"skipped\": ");
		ledger_json(&extra, skip);
	} else {
		str_addf(&extra, "\"checks\": %d, \"failed\": %d, \"fails\": ",
				 g_checks, g_failed);
		fails_json(&extra);
		str_addf(&extra, ", \"seconds\": %.1f", secs);
		/* What the program said, which is what a checker round's line is
		 * about: the harness puts the layer in the program's environment,
		 * not its own, where ledger.c would look. */
		if (g_opened_on[0]) {
			str_adds(&extra, ", \"device\": ");
			ledger_json(&extra, g_opened_on);
		}
		if (g_layer_seen >= 0)
			str_addf(&extra, ", \"layer\": %s",
					 g_layer_seen ? "true" : "false");
	}
	(void)ledger_append("round", env, variant, extra.p ? extra.p : NULL);
	str_free(&extra);
}



/* The program this round started on another machine, ended: a round that
 * fails before its leaving section would otherwise leave it running there,
 * and its socket with it. */
static void remote_kill(const char *host, long pid)
{
	char cmd[1200];
	Str  o = { 0 };
	int  st = -1;
	snprintf(cmd, sizeof cmd, "%sssh -n %s %.120s 'kill %ld'",
			 ssh_bound(SSH_BOUND_S), ssh_opts(host), host, pid);
	sh_run(cmd, &o, &st);
	str_free(&o);
}

/* ---- one round ----------------------------------------------------------- */

/* The library's half of the round but for the leaving, which is the way each
 * program was started's own. */
static void sections_library(Prog *pr, Port *p, const char *backend,
							 const char *variant)
{
	section_opening(pr, p, backend, variant);
	log_read(p);
	section_keys(p);
	section_titlebar(p);
	log_read(p);
	section_window(p);
	log_read(p);
	section_pointer(p);
	section_capture(p);
	log_read(p);
	section_gpus(p, variant);
	log_read(p);
	section_output(p, backend);
	log_read(p);
	section_modes(p);
	section_log(p);
	section_faults(p, pr, variant);
}

/* The library's checks over a port another program reached: --socket and
 * --connect differ only in how the port was got, so the sections are one
 * list. */
static int sections_over(Prog *pr, Port *p, const char *backend,
						 const char *variant)
{
	sections_library(pr, p, backend, variant);
	if (!g_keep_alive)
		section_leaving(pr, p);
	return g_failed ? 1 : 0;
}

static int round_one(const char *variant, const char *backend,
					 const char *renderer, char *const argv[],
					 char *const envp[], const char *log_path)
{
	/* The log's directory before any branch writes one: a round over ssh or
	 * through an agent opened the file where a local round had never made
	 * the directory, and lost every line of it. */
	char dir[1024];
	snprintf(dir, sizeof dir, "%s", log_path);
	char *slash = strrchr(dir, '/');
	if (slash) {
		*slash = '\0';
		pf_mkdir(dir);
	}
	if (g_socket) {
		/* A program another program started, and its port: the stress
		 * round's shape, where the outside half belongs to the launcher and
		 * the library's checks are these. Its log is the launcher's file,
		 * and with --keep-alive it is not ended here, because the launcher
		 * has more to ask it. */
		Prog pr;
		memset(&pr, 0, sizeof pr);
		pr.pid = -1;
		snprintf(pr.log_path, sizeof pr.log_path, "%.500s",
				 g_log_path ? g_log_path : log_path);
		Port p;
		memset(&p, 0, sizeof p);
		p.rfd = p.wfd = socket(AF_UNIX, SOCK_STREAM, 0);
		if (pf_sock_bad(p.rfd))
			DIE("socket: %s", strerror(errno));
		struct sockaddr_un addr;
		memset(&addr, 0, sizeof addr);
		addr.sun_family = AF_UNIX;
		const size_t sn = strlen(g_socket);
		if (sn >= sizeof addr.sun_path) {
			fprintf(stderr,
					"round: %s is longer than a unix socket path\n",
					g_socket);
			return 2;
		}
		memcpy(addr.sun_path, g_socket, sn + 1);
		if (connect(p.wfd, (struct sockaddr *)&addr, sizeof addr) != 0) {
			fprintf(stderr, "round: connect %s: %s\n", g_socket,
					strerror(errno));
			return 2;
		}
		if (!rpc(&p, "initialize",
				 "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},"
				 "\"clientInfo\":{\"name\":\"round\",\"version\":\"1\"}}",
				 NULL)) {
			fprintf(stderr, "round: %s did not answer initialize\n",
					g_socket);
			return 2;
		}
		const int rc = sections_over(&pr, &p, backend, variant);
		pf_close(p.rfd);
		if (p.wfd != p.rfd)
			pf_close(p.wfd);
		str_free(&p.text);
		str_free(&p.image);
		str_free(&p.buf);
		return rc;
	}
	if (g_connect) {
		/* A port reached through a command -- `ssh host <dir>/fenestal-mcp
		 * <socket>` -- for a program another machine is running: no local
		 * socket to connect, and none started here. */
		Prog pr;
		memset(&pr, 0, sizeof pr);
		pr.pid = -1;
		snprintf(pr.log_path, sizeof pr.log_path, "%.500s",
				 g_log_path ? g_log_path : log_path);
		Port p;
		memset(&p, 0, sizeof p);
		const size_t cn   = strlen(g_connect) + 1;
		char        *copy = malloc(cn);
		char        *argv_cmd[32];
		if (!copy)
			DIE("out of memory");
		memcpy(copy, g_connect, cn);
		words(copy, argv_cmd, 31);
		port_spawn(&p, argv_cmd);
		free(copy);
		if (!rpc(&p, "initialize",
				 "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},"
				 "\"clientInfo\":{\"name\":\"round\",\"version\":\"1\"}}",
				 NULL)) {
			port_close(&p);
			fprintf(stderr, "round: the command did not answer initialize\n");
			return 2;
		}
		const int rc = sections_over(&pr, &p, backend, variant);
		port_close(&p);
		str_free(&p.text);
		str_free(&p.image);
		str_free(&p.buf);
		return rc;
	}
	if (g_ssh) {
		/* The program on the other machine: started there, its port over
		 * `ssh <host> <dir>/fenestal-mcp`, its log asked for at the end. */
		Prog pr;
		memset(&pr, 0, sizeof pr);
		/* Where its port will be, asked first: its log goes there too. */
		char rt[256] = "";
		if (!remote_socket_dir(g_ssh, g_remote_dir ? g_remote_dir : ".", rt,
							  sizeof rt)) {
			fprintf(stderr, "round: no private socket directory on %s\n",
					g_ssh);
			return 2;
		}
		char remote_log_path[512];
		const long pid = remote_start(g_ssh, g_remote_dir ? g_remote_dir : ".",
									  rt, backend, renderer, variant, g_pass,
									  g_n_pass, remote_log_path,
									  sizeof remote_log_path);
		if (pid <= 0) {
			fprintf(stderr, "round: %s did not start a program\n", g_ssh);
			return 2;
		}
		pr.pid           = -1;
		g_started_remote = pid;
		signals_hold();
		snprintf(pr.log_path, sizeof pr.log_path, "%.500s", log_path);
		Port p;
		memset(&p, 0, sizeof p);
		/* The socket named, not left to the bridge's "newest": a program
		 * that died leaves its own behind, and the newest file is then a
		 * window nobody is drawing. */
		char sock_path[512];
		snprintf(sock_path, sizeof sock_path, "%.240s/fenestal-%ld.sock",
				 rt, pid);
		/* The window's port is there once the program is: a checker tree
		 * takes seconds to open one. Asked of the machine, as the local
		 * round asks the file system -- and with it whether the program is
		 * still there, since one that ended opens none however long this
		 * waits. */
		{
			char q[1400];
			snprintf(q, sizeof q,
					 "%sssh -n %s %.120s 'test -S %.400s && exit 0; "
					 "kill -0 %ld 2>/dev/null || exit 3; exit 1'",
					 ssh_bound(SSH_BOUND_S), ssh_opts(g_ssh), g_ssh,
					 sock_path, pid);
			const double wait_end = now_s() + 60.0 * patience();
			for (;;) {
				stop_asked();
				Str  o = { 0 };
				int  st = -1;
				sh_run(q, &o, &st);
				str_free(&o);
				if (st == 0)
					break;
				if (st == 3 || now_s() >= wait_end) {
					remote_log(g_ssh, remote_log_path, log_path);
					log_tail(&pr, 15);
					fprintf(stderr, "round: the program on %s %s %s\n",
							g_ssh,
							st == 3 ? "ended without opening"
									: "never opened",
							sock_path);
					remote_kill(g_ssh, pid);
					return 2;
				}
				sleep_s(0.1);
			}
		}
		snprintf(g_sw_log, sizeof g_sw_log, "%.500s", remote_log_path);
		snprintf(g_sw_local, sizeof g_sw_local, "%.500s", log_path);
		/* The sum of the pieces below, so that no one of them is cut: the
		 * bridge's command is longer than the testbed's. */
		char mcp_cmd[1900];
		/* The bridge is the tree's program as the testbed is: a checker
		 * one wants the runtime staged beside it in the loader path, as
		 * remote_start() gives the testbed. */
		snprintf(mcp_cmd, sizeof mcp_cmd,
				 "ssh %s %.120s LD_LIBRARY_PATH=%.300s "
				 "%.300s/fenestal-mcp %.400s",
				 ssh_opts(g_ssh), g_ssh, g_remote_dir ? g_remote_dir : ".",
				 g_remote_dir ? g_remote_dir : ".", sock_path);
		char *argv_cmd[40];
		words(mcp_cmd, argv_cmd, 39);
		port_spawn(&p, argv_cmd);
		if (!rpc(&p, "initialize",
				 "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},"
				 "\"clientInfo\":{\"name\":\"round\",\"version\":\"1\"}}",
				 NULL)) {
			port_close(&p);
			fprintf(stderr, "round: %s answered no initialize\n", g_ssh);
			remote_kill(g_ssh, pid);
			return 2;
		}
		sections_library(&pr, &p, backend, variant);
		tap(&p, "Escape");
		const double end = now_s() + 20.0 * patience();
		bool         gone = false;
		while (now_s() < end && !gone) {
			gone = remote_gone(g_ssh, pid);
			if (!gone)
				sleep_s(0.2);
		}
		check("exits on Escape", gone, gone ? "" : "still there");
		remote_log(g_ssh, remote_log_path, log_path);
		lines_read(&pr);
		/* Every checker's word, not AddressSanitizer's alone: TSan's is a
		 * WARNING and UBSan's a runtime error. */
		const char *bad = pr.lines.p ? sanitizer_report(pr.lines.p) : NULL;
		check("no sanitizer report in the log", bad == NULL, "");
		if (!gone)
			remote_kill(g_ssh, pid);
		port_close(&p);
		str_free(&p.text);
		str_free(&p.image);
		str_free(&p.buf);
		return g_failed ? 1 : 0;
	}

#if !defined(_WIN32)
	if (g_agent) {
		/* The program started on the desktop by the agent, and driven
		 * through the bridge over the same held connection. The tree is
		 * staged separately (`--stage`); the program is the testbed there. */
		char  why[400] = "";
		Agent *ag      = agent_windows(g_agent, why, sizeof why);
		if (!ag) {
			fprintf(stderr, "round: %s\n", why);
			return 2;
		}
		char exe[600];
		snprintf(exe, sizeof exe, "%s\\fenestal-testbed.exe",
				 "C:\\fenestal\\drive");
		const bool checker = !strcmp(variant, "asan") ||
							 !strcmp(variant, "tsan") ||
							 !strcmp(variant, "gc");
		static char  er[128];
		const char  *envs[32];
		int          ne = 0;
		envs[ne++]      = "FNL_MCP=1";
		snprintf(er, sizeof er, "FNL_RENDERER=%s", renderer);
		envs[ne++] = er;
		envs[ne++] = "FNL_ECHO_EVENTS=1";
		envs[ne++] = "FNL_GPU_RANK=off";
		if (checker)
			envs[ne++] = "FNL_VK_VALIDATION=1";
		for (int k = 0; k < g_n_pass && ne < 31; k++)
			envs[ne++] = g_pass[k];
		static char acmd[1800];
		pid_t       relay = 0;
		long        pid   = 0;
		if (!agent_run(ag, exe, "--frame-times", envs, ne, acmd,
					   sizeof acmd, &relay, log_path, &pid)) {
			agent_close(ag);
			fprintf(stderr,
					"round: the agent on %s did not start the program\n",
					g_agent);
			return 2;
		}
		/* The relay's end is the program's: section_leaving waits on it. */
		Prog pr;
		memset(&pr, 0, sizeof pr);
		pr.pid = relay;
		snprintf(pr.log_path, sizeof pr.log_path, "%.500s", log_path);
		Port p;
		memset(&p, 0, sizeof p);
		char *argv_cmd[32];
		words(acmd, argv_cmd, 31);
		port_spawn(&p, argv_cmd);
		if (!rpc(&p, "initialize",
				 "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},"
				 "\"clientInfo\":{\"name\":\"round\",\"version\":\"1\"}}",
				 NULL)) {
			port_close(&p);
			agent_close(ag);
			fprintf(stderr, "round: the bridge to %s answered no "
							"initialize\n",
					g_agent);
			return 2;
		}
		const int rc = sections_over(&pr, &p, backend, variant);
		agent_close(ag);
		port_close(&p);
		str_free(&p.text);
		str_free(&p.image);
		str_free(&p.buf);
		return rc;
	}
#endif /* !_WIN32 */

	Prog pr;
	memset(&pr, 0, sizeof pr);
	prog_start(&pr, argv, envp, log_path);
	g_started = pr.pid;
	signals_hold();
	prog_sockets(&pr);
	if (!prog_wait_socket(&pr, 1, 30.0 * patience())) {
		log_tail(&pr, 15);
		fprintf(stderr, "round: no port for pid %ld under %s\n",
				(long)pr.pid, socket_dir());
		if (!pr.ended) {
			pf_proc_end(pr.pid);
			(void)pf_proc_wait(pr.pid);
		}
		return 2;
	}

	Port p;
	memset(&p, 0, sizeof p);
	/* The port is a socket here, or a command that speaks the framing --
	 * `ssh host <dir>/fenestal-mcp`, `socat - UNIX-CONNECT:...` -- which is
	 * how a window on another machine is reached. */
	if (g_command) {
		/* The command is cut in place: the words point into this copy,
		 * which outlives the fork the child is made by. */
		const size_t cn   = strlen(g_command) + 1;
		char        *copy = malloc(cn);
		char        *argv_cmd[32];
		if (!copy)
			DIE("out of memory");
		memcpy(copy, g_command, cn);
		words(copy, argv_cmd, 31);
		port_spawn(&p, argv_cmd);
		free(copy);
		if (!rpc(&p, "initialize",
				 "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},"
				 "\"clientInfo\":{\"name\":\"round\",\"version\":\"1\"}}",
				 NULL)) {
			port_close(&p);
			pf_proc_end(pr.pid);
			fprintf(stderr, "round: the command did not answer "
							"initialize\n");
			return 2;
		}
		sections_library(&pr, &p, backend, variant);
		section_leaving(&pr, &p);
		if (!pr.ended) {
			pf_proc_end(pr.pid);
			(void)pf_proc_wait(pr.pid);
		}
		port_close(&p);
		str_free(&p.text);
		str_free(&p.image);
		str_free(&p.buf);
		return g_failed ? 1 : 0;
	}
	p.rfd = p.wfd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (pf_sock_bad(p.rfd))
		DIE("socket: %s", strerror(errno));
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof addr);
	addr.sun_family = AF_UNIX;
	/* sun_path is 108: a runtime directory deep enough to outrun it is
	 * refused rather than silently cut. */
	const size_t sn = strlen(pr.sock);
	if (sn >= sizeof addr.sun_path) {
		pf_proc_end(pr.pid);
		fprintf(stderr, "round: %s is longer than a unix socket path\n",
				pr.sock);
		return 2;
	}
	memcpy(addr.sun_path, pr.sock, sn + 1);
	if (connect(p.wfd, (struct sockaddr *)&addr, sizeof addr) != 0) {
		pf_proc_end(pr.pid);
		fprintf(stderr, "round: connect %s: %s\n", pr.sock, strerror(errno));
		return 2;
	}
	if (!rpc(&p, "initialize",
			 "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},"
			 "\"clientInfo\":{\"name\":\"round\",\"version\":\"1\"}}",
			 NULL)) {
		pf_proc_end(pr.pid);
		fprintf(stderr, "round: the port did not answer initialize\n");
		return 2;
	}

	sections_library(&pr, &p, backend, variant);
	section_leaving(&pr, &p);
	if (!pr.ended) {
		pf_proc_end(pr.pid);
		(void)pf_proc_wait(pr.pid);
	}
	g_started = 0;
	pf_close(p.rfd);
	if (p.wfd != p.rfd)
		pf_close(p.wfd);
	str_free(&p.text);
	str_free(&p.image);
	str_free(&p.buf);

	/* And a second program, with a second window: its own port each, so
	 * what the round asks of one is that window and no other. */
	char log2[1024];
	snprintf(log2, sizeof log2, "%.900s-second.log", log_path);
	round_second(envp, log2, backend);
	return g_failed ? 1 : 0;
}

int main(int argc, char **argv)
{
	const char *variant  = "release";
	const char *backend  = "x11";
	const char *renderer = "vulkan";
	const char *program  = NULL;
	/* The environment's name in the ledger: the round's own by default, and
	 * a launcher (stress.c) hands the one that names a machine and a GPU,
	 * `win64-vulkan-native@schenker:intel`, so status.c reads it. */
	const char *env_name = NULL;
	/* A round that cannot start -- a machine off or busy -- writes a
	 * skipped line and exits 3. */
	const char *skip = NULL;
	/* `--status <machine>` and `--stage <machine>` are the bare machines'
	 * matrix: what one has and still owes a round, and the tree's program
	 * copied to it, and both end the program there. */
	const char *status_host = NULL, *stage_host = NULL, *setup_host = NULL;
	const char *up_host = NULL, *down_host = NULL, *weston_host = NULL;
	const char *driver_host = NULL, *driver_name = NULL;
	char       *prog_argv[32];
	int         n_prog = 0;
	/* execve() and environ take writable pointers: the words this program
	 * adds are its own arrays, not literals. */
	/* The checkers' own lists, as a round names them: tsan.supp covers
	 * RADV's disk-cache threads, lsan.supp the leaks a driver keeps. The
	 * tree is four directories above build/<group>/<tree>/<variant>/. */
	static char tsan_opt[512], lsan_opt[512];
	static char frame_times[]  = "--frame-times";
	static char echo_events[]  = "FNL_ECHO_EVENTS=1";
	static char rank_off[]     = "FNL_GPU_RANK=off";

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (!strcmp(a, "--variant") && i + 1 < argc)
			variant = argv[++i];
		else if (!strcmp(a, "--backend") && i + 1 < argc) {
			backend         = argv[++i];
			g_backend_named = true;
		}
		else if (!strcmp(a, "--agent") && i + 1 < argc)
			g_agent = argv[++i];
		else if (!strcmp(a, "--renderer") && i + 1 < argc)
			renderer = argv[++i];
		else if (!strcmp(a, "--timeout") && i + 1 < argc)
			g_timeout_s = whole(argv[++i], 5);
		else if (!strcmp(a, "--ssh") && i + 1 < argc)
			g_ssh = argv[++i];
		else if (!strcmp(a, "--remote-dir") && i + 1 < argc)
			g_remote_dir = argv[++i];
		else if (!strcmp(a, "--command") && i + 1 < argc)
			g_command = argv[++i];
		else if (!strcmp(a, "--socket") && i + 1 < argc)
			g_socket = argv[++i];
		else if (!strcmp(a, "--connect") && i + 1 < argc)
			g_connect = argv[++i];
		else if (!strcmp(a, "--log") && i + 1 < argc)
			g_log_path = argv[++i];
		else if (!strcmp(a, "--keep-alive"))
			g_keep_alive = true;
		else if (!strcmp(a, "--validation") && i + 1 < argc) {
			/* Whether the layer is expected in the program: a checker
			 * variant's unless declined, and a release one's where it was
			 * asked for (stress's word, which started the program). */
			const char *v = argv[++i];
			g_validation  = !strcmp(v, "on") ? 1 : !strcmp(v, "off") ? 0 : -1;
		}
		else if (!strcmp(a, "--quiet"))
			g_quiet = true;
		else if (!strcmp(a, "--modes") && i + 1 < argc) {
			const char *v = argv[++i];
			if (!strcmp(v, "none"))
				g_modes = MODES_NONE;
			else if (!strcmp(v, "spread"))
				g_modes = MODES_SPREAD;
			else if (!strcmp(v, "all"))
				g_modes = MODES_ALL;
			else
				DIE("--modes none, spread or all");
		}
		else if (!strcmp(a, "--gpu") && i + 1 < argc)
			g_gpu = argv[++i];
		else if (!strcmp(a, "--kernel-driver") && i + 1 < argc)
			g_kernel_driver = argv[++i];
		else if (!strcmp(a, "--no-maximize"))
			g_no_maximize = true;
		else if (!strcmp(a, "--env") && i + 1 < argc)
			env_name = argv[++i];
		else if (!strcmp(a, "--output") && i + 1 < argc)
			g_output = argv[++i];
		else if (!strcmp(a, "--skip") && i + 1 < argc)
			skip = argv[++i];
		else if (!strcmp(a, "--status") && i + 1 < argc)
			status_host = argv[++i];
		else if (!strcmp(a, "--stage") && i + 1 < argc)
			stage_host = argv[++i];
		else if (!strcmp(a, "--setup") && i + 1 < argc)
			setup_host = argv[++i];
		else if (!strcmp(a, "--up") && i + 1 < argc)
			up_host = argv[++i];
		else if (!strcmp(a, "--down") && i + 1 < argc)
			down_host = argv[++i];
		else if (!strcmp(a, "--weston") && i + 1 < argc)
			weston_host = argv[++i];
		else if (!strcmp(a, "--driver") && i + 2 < argc) {
			driver_host = argv[++i];
			driver_name = argv[++i];
		}
		else if (!strcmp(a, "--pass") && i + 1 < argc) {
			char *word = argv[++i];
			const char *eq = strchr(word, '=');
			if (!eq || eq == word)
				DIE("--pass NAME=VALUE");
			if (g_n_pass >= PASS_MAX)
				DIE("--pass takes %d words at most", PASS_MAX);
			g_pass[g_n_pass++] = word;
		}
		else if (!strncmp(a, "--", 2))
			DIE("unknown option %s", a);
		else {
			program = argv[i];
			/* Said rather than cut: a round that silently drops the last
			 * arguments tests a program configured otherwise than asked. */
			if (argc - i > 31)
				DIE("the program takes %d arguments at most", 31);
			for (int j = i; j < argc; j++)
				prog_argv[n_prog++] = argv[j];
			break;
		}
	}
	prog_argv[n_prog] = NULL;
	/* The device asked for, where no launcher said: the word the program is
	 * handed for it, --pass's, else this program's own environment, which a
	 * program started here or by a launcher on this desk is handed too -- an
	 * agent's and an ssh program's are handed --pass's alone. */
	if (!g_gpu) {
		for (int k = 0; k < g_n_pass; k++)
			if (!strncmp(g_pass[k], "FNL_GPU=", 8))
				g_gpu = g_pass[k] + 8;
		if (!g_gpu && !g_agent && !g_ssh)
			g_gpu = getenv("FNL_GPU");
	}
	if (g_gpu && !*g_gpu)
		g_gpu = NULL;
	g_renderer = renderer;
	/* A Windows tree names its own backend; --agent says so unless one was
	 * named for it. */
	if (g_agent && !g_backend_named)
		backend = "none";
#if defined(_WIN32)
	if (g_agent)
		DIE("--agent drives another machine's desktop from here; on a "
			"Windows machine run round.exe on it");
#endif

	/* The program: --program's, or the testbed beside this one's tree --
	 * build/<group>/<tree>/<variant>/ is where both are built. */
	static char testbed[1024];
	static char own_dir[1024];
	if (!pf_self_dir(own_dir, sizeof own_dir))
		own_dir[0] = '\0';
	if (!program) {
		if (!own_dir[0])
			DIE("cannot find this program's directory");
#if defined(_WIN32)
		snprintf(testbed, sizeof testbed, "%.900s\\fenestal-testbed.exe", own_dir);
#else
		snprintf(testbed, sizeof testbed, "%.900s/fenestal-testbed", own_dir);
#endif
		prog_argv[n_prog++]   = testbed;
		prog_argv[n_prog++]   = frame_times;
		prog_argv[n_prog]     = NULL;
	}

	/* The environment: the port on, the backend and renderer named, the
	 * echo on (the round reads what it puts in), the ranking off as a
	 * stress round has it, and the layer where the tree is a checker's. */
	/* Static, as envp is: it outlives this frame's every return. */
	static char env_mcp[32], env_backend[64], env_renderer[64], env_val[32];
	snprintf(env_mcp, sizeof env_mcp, "FNL_MCP=1");
	snprintf(env_backend, sizeof env_backend, "FNL_BACKEND=%s", backend);
	snprintf(env_renderer, sizeof env_renderer, "FNL_RENDERER=%s", renderer);
	snprintf(env_val, sizeof env_val, "FNL_VK_VALIDATION=1");
	const bool checker = !strcmp(variant, "asan") || !strcmp(variant, "tsan") ||
						 !strcmp(variant, "gc");
	if (checker)
		g_patience = 3;
	static char *envp[512];
	int          ne = 0;
	for (char **e = environ; *e && ne < 400; e++) {
		if (!strncmp(*e, "FNL_MCP=", 8) || !strncmp(*e, "FNL_BACKEND=", 12) ||
			!strncmp(*e, "FNL_RENDERER=", 13) ||
			!strncmp(*e, "FNL_GPU_RANK=", 13) ||
			!strncmp(*e, "FNL_VK_VALIDATION=", 18))
			continue;
		/* One the launcher gave for the program alone: this program's own
		 * is dropped, so the program is handed one value of a name. */
		bool passed = false;
		for (int k = 0; k < g_n_pass && !passed; k++) {
			const char *eq = strchr(g_pass[k], '=');
			const size_t nl = (size_t)(eq - g_pass[k]);
			passed = !strncmp(*e, g_pass[k], nl) && (*e)[nl] == '=';
		}
		if (passed)
			continue;
		envp[ne++] = *e;
	}
	envp[ne++] = env_mcp;
#if !defined(_WIN32)
	/* A Windows tree has one backend (win32) and refuses a name it has not
	 * got, so the variable is kept from it; the Linux tree is told which of
	 * its three to open. `none` is the round's word for a tree that has one
	 * of its own -- macOS, Windows, run from here. */
	if (strcmp(backend, "none") != 0)
		envp[ne++] = env_backend;
	else
		(void)env_backend;
#else
	(void)env_backend;
#endif
	envp[ne++] = env_renderer;
	envp[ne++] = echo_events;
	envp[ne++] = rank_off;
	if (checker)
		envp[ne++] = env_val;
	if (!strcmp(variant, "tsan") || !strcmp(variant, "asan")) {
		char root[400];
		snprintf(root, sizeof root, "%.380s" TREE_UP, own_dir);
		if (!strcmp(variant, "tsan")) {
			if (!passed_name("TSAN_OPTIONS")) {
				snprintf(tsan_opt, sizeof tsan_opt,
						 "TSAN_OPTIONS=suppressions=%.440s/tsan.supp", root);
				envp[ne++] = tsan_opt;
			}
		} else if (!passed_name("LSAN_OPTIONS")) {
			snprintf(lsan_opt, sizeof lsan_opt,
					 "LSAN_OPTIONS=suppressions=%.440s/lsan.supp", root);
			envp[ne++] = lsan_opt;
		}
	}
	for (int k = 0; k < g_n_pass; k++)
		envp[ne++] = g_pass[k];
	envp[ne] = NULL;

	/* The bare machines' matrix: a status, or the program copied to a
	 * machine, and nothing else this run. A Mac's status and setup are its
	 * grants (agent.c): the same launcher for the machine a round is
	 * refused without, and the dialogs only --setup raises; a Windows
	 * laptop's are its scheduled task and what is around it. */
	if (status_host) {
#if !defined(_WIN32)
		char dest[200];
		if (mac_host_dest(status_host, dest, sizeof dest))
			return mac_grants(status_host, false) ? 0 : 1;
		if (laptop_is(status_host, bare_listed(status_host)))
			return laptop_setup(status_host, false) ? 0 : 1;
#endif
		return bare_status(status_host) ? 0 : 1;
	}
	if (stage_host) {
		char there[1200];
		return bare_stage(stage_host, variant, there, sizeof there) ? 0 : 1;
	}
	if (setup_host) {
#if !defined(_WIN32)
		char dest[200];
		if (mac_host_dest(setup_host, dest, sizeof dest))
			return mac_grants(setup_host, true) ? 0 : 1;
		if (laptop_is(setup_host, bare_listed(setup_host)))
			return laptop_setup(setup_host, true) ? 0 : 1;
#endif
		return bare_setup(setup_host) ? 0 : 1;
	}
	if (up_host)
		return bare_up(up_host) ? 0 : 1;
	if (down_host)
		return bare_down(down_host) ? 0 : 1;
	if (weston_host)
		return bare_weston(weston_host) ? 0 : 1;
	if (driver_host)
		return bare_driver_move(driver_host, driver_name) ? 0 : 1;

	/* A launcher that found the machine off, busy or without this tree
	 * gives the reason and the round does not start: exit 3, a skipped
	 * line, no checks. */
	if (skip) {
		ledger_record(env_name ? env_name : backend, variant, 0.0, skip);
		fprintf(stderr, "round: skipped -- %s\n", skip);
		return 3;
	}

	char log_path[1024];
#if defined(_WIN32)
	/* The program's output beside the ports, in %TEMP%: build/drive/ is
	 * the tree's and this program is started from wherever it was copied
	 * to, whose directory has neither. */
	snprintf(log_path, sizeof log_path, "%.500s\\fenestal-round-%s-%s.log",
			 socket_dir(), backend, variant);
#else
	/* build/drive/ where it is started from the checkout, as the harness
	 * does; beside the ports where it is not -- a copy run by hand on
	 * another machine -- since a log that cannot be written leaves the
	 * checks that read it nothing to read. */
	struct stat drive;
	if (stat("build/drive", &drive) == 0 && S_ISDIR(drive.st_mode))
		snprintf(log_path, sizeof log_path, "build/drive/round-%s-%s.log",
				 backend, variant);
	else
		snprintf(log_path, sizeof log_path,
				 "%.500s/fenestal-round-%s-%s.log", socket_dir(), backend,
				 variant);
#endif
	const double t_start = now_s();
	const int rc = round_one(variant, backend, renderer, prog_argv, envp,
							 log_path);

	printf("\n%d checks, %d failed\n", g_checks, g_failed);
	/* A round that never ran -- the agent did not answer, the port was
	 * never opened -- is a skipped line, not a pass of no checks. */
	ledger_record(env_name ? env_name : backend, variant, now_s() - t_start,
				  rc == 2 && g_checks == 0 ? "the round could not run" : NULL);
	if (g_failed)
		printf("%s", g_fails.p ? g_fails.p : "");
	return rc;
}
