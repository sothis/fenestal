/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * round: a round through the MCP port, in one program.
 *
 * The Python under tools/drive started a program and drove it through a
 * window server's portal, an agent, or XTEST, and read the library's state
 * back off its stderr. The port (src/core/mcp.c) answers all of that from
 * inside the program, so a round needs one thing: a process and a socket.
 * This is that one thing.
 *
 *   round [options] [<program> [<args>...]]
 *
 *     --variant <v>      the build under build/linux/<v> (release)
 *     --backend <b>      FNL_BACKEND, x11 or wayland (x11)
 *     --renderer <r>     FNL_RENDERER (vulkan)
 *     --testbed          the testbed, with --frame-times (the default)
 *     --dev <mode>       fenestal-dev in that mode instead
 *     --agent <host>     a Windows desktop reached through its agent
 *                        (tools/drive/windows_agent.ps1): the program is
 *                        started on the desktop and driven through the port
 *     --socket-dir <d>   where the ports are (XDG_RUNTIME_DIR, TMPDIR, /tmp)
 *     --timeout <s>      how long a wait stretches (a checker's patience is
 *                        3x this; 5)
 *     --quiet            only the failures and the total
 *
 * What it cannot say is what the window server does with the window -- a
 * drag on the border, the manager's minimize, a paste from another program,
 * the composited picture. Those stay in tools/drive/stress.py until the
 * portal is here too; this is the library's side of the seam.
 *
 * Exit status: 0 when every check passed, 1 when one failed, 2 when the round
 * could not run at all.
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <afunix.h>
#include <windows.h>
#include <direct.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

#include "mcp_client.h"
#include "bare.h"

#define DIE(...)                                                              \
	do {                                                                      \
		fprintf(stderr, "round: " __VA_ARGS__);                               \
		fputc('\n', stderr);                                                  \
		exit(2);                                                              \
	} while (0)

/* ---- the round's own platform ------------------------------------------ */

/* A window's own program: `kill` ends it, `readlink` names this program's
 * directory, and a socket is PF_UNIX on both -- but Windows' names differ
 * and its program is ended by TerminateProcess. The round beyond these is
 * one program on both systems. */
#if defined(_WIN32)
static void proc_end(ProcId pid)
{
	HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)pid);
	if (h) {
		TerminateProcess(h, 1);
		CloseHandle(h);
	}
}

static void proc_wait(ProcId pid)
{
	HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
	if (h) {
		WaitForSingleObject(h, 5000);
		CloseHandle(h);
	}
}

/* This program's own path, and the directory it is in: GetModuleFileName
 * where /proc/self/exe is POSIX's. */
static bool self_dir(char *out, size_t n)
{
	char self[1024];
	if (!GetModuleFileNameA(NULL, self, sizeof self))
		return false;
	char *slash = strrchr(self, '\\');
	if (!slash)
		slash = strrchr(self, '/');
	if (!slash)
		return false;
	*slash = '\0';
	snprintf(out, n, "%s", self);
	return true;
}

static bool make_dir(const char *path)
{
	return _mkdir(path) == 0 || errno == EEXIST;
}

/* The names the round's body uses, put in Windows' terms: a window ended
 * with TerminateProcess, a socket closed with closesocket, and its port
 * joined with connect() where POSIX has it -- sockaddr_un and AF_UNIX are
 * Winsock's too (Windows 10 1803 and after), so the socket calls are the
 * same names and only close() and the process differ. */
#define close(fd) closesocket(fd)
#define sock_bad(s) ((SOCKET)(s) == INVALID_SOCKET)
#else
static void proc_end(ProcId pid)
{
	kill(pid, SIGTERM);
}

static void proc_wait(ProcId pid)
{
	waitpid(pid, NULL, 0);
}

static bool self_dir(char *out, size_t n)
{
	char          self[1024];
	const ssize_t sl = readlink("/proc/self/exe", self, sizeof self - 1);
	if (sl <= 0)
		return false;
	self[sl]        = '\0';
	char *slash     = strrchr(self, '/');
	if (!slash)
		return false;
	*slash = '\0';
	snprintf(out, n, "%s", self);
	return true;
}

static bool make_dir(const char *path)
{
	return mkdir(path, S_IRWXU) == 0 || errno == EEXIST;
}
#define sock_bad(s) ((s) < 0)
#endif

/* Whether a program has ended, and its status: the round's waits ask this
 * while a program is expected to exit. */
static bool proc_ended(ProcId pid, int *rc)
{
#if defined(_WIN32)
	HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
						   FALSE, (DWORD)pid);
	if (!h)
		return false;
	const DWORD w = WaitForSingleObject(h, 0);
	bool          ended = false;
	if (w == WAIT_OBJECT_0) {
		DWORD code = 0;
		if (GetExitCodeProcess(h, &code) && rc)
			*rc = (int)code;
		ended = true;
	}
	CloseHandle(h);
	return ended;
#else
	int status = 0;
	/* The libc's waitpid, not the macro: this asks without reaping. */
	if (waitpid(pid, &status, WNOHANG) != pid)
		return false;
	if (rc)
		*rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	return true;
#endif
}

/* ---- the checks ---------------------------------------------------------- */

static int g_checks, g_failed;
static Str g_fails;

static bool check(const char *what, bool ok, const char *info)
{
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

/* The NAME=VALUE words a launcher gave for the program alone (--pass): a
 * checker's LD_PRELOAD and options are the program's, and a launcher that set
 * them around this program would install its sanitizer in this one too. */
#define PASS_MAX 16
static char    *g_pass[PASS_MAX];
static int      g_n_pass;

static bool until(bool (*cond)(void *), void *ud, double base)
{
	const double end = now_s() + base * patience();
	while (now_s() < end) {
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
	char        antialias[16];
	char        title[128];
	char        backend[32];
	char        renderer[32];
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

/* The state as the round reads it, printed on a failure. */

/* Turning a state field into a predicate takes a closure, which C has not:
 * the few waits the round makes are written out. */
static bool fps_drawn(void)
{
	State s;
	state_read(&s, state_json());
	return s.fps > 0;
}

static bool drawn_is(void *ud)
{
	(void)ud;
	return fps_drawn();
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

static const char *events_text(Port *p, int wait_ms, const char *until)
{
	char args[256];
	if (until)
		snprintf(args, sizeof args, "{\"wait_ms\":%d,\"until\":\"%s\"}",
				 wait_ms, until);
	else
		snprintf(args, sizeof args, "{\"wait_ms\":%d}", wait_ms);
	const char *t = ask(p, "events", "%s", args);
	return t ? t : "";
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
	if (!g_ssh)
		check("the backend named is the one opened",
			  want ? has_line(pr, want) || has_line(pr, "backend: ")
				   : has_line(pr, "backend: "),
			  want ? want : "its own");
	State st;
	state_read(&st, state_json());
	check("state names the backend and the renderer",
		  (want ? !strcmp(st.backend, want) : st.backend[0] != '\0') &&
			  *st.renderer,
		  st.raw ? st.backend : "no state");
	double end = now_s() + 10.0 * patience();
	while (now_s() < end &&
		   !(st.window_w > 100 && st.content_w > 100)) {
		sleep_s(0.05);
		state_read(&st, state_json());
	}
	check("the window has a size and a content rectangle",
		  st.window_w > 100 && st.window_h > 100 && st.content_w > 100,
		  "size read");
	check("the window draws", until(drawn_is, NULL, 5.0), "");
	if (!strcmp(variant, "asan") || !strcmp(variant, "tsan") ||
		!strcmp(variant, "gc"))
		check("the validation layer is in the program", st.validation, "");

	/* The output a launcher pinned this round to, before any check reads a
	 * place or a size: the window is moved there and waited for. */
	if (g_output && *g_output) {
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

/* The sanitizers' reports, as signals.py's REPORTS: TSan's race is a
 * WARNING, UBSan's a runtime error, and neither makes the program exit
 * non-zero by itself, so the exit status alone would pass them. */
static const char *sanitizer_report(const char *log)
{
	static const char *const REPORTS[] = {
		"ERROR: AddressSanitizer", "WARNING: ThreadSanitizer",
		"runtime error:", "assertion failed", "LeakSanitizer",
	};
	for (size_t i = 0; i < sizeof REPORTS / sizeof REPORTS[0]; i++) {
		const char *at = strstr(log, REPORTS[i]);
		if (at)
			return at;
	}
	return NULL;
}

static void section_keys(Port *p)
{
	section("keys");
	g_port = p;
	tap(p, "B");
	const char *ev = events_text(p, 800, "key B release");
	check("a key tapped is echoed",
		  strstr(ev, "key B press") != NULL &&
			  strstr(ev, "key B release") != NULL,
		  ev);
	tap(p, "F2");
	check("F2 is the library's: the scene's clock runs", true, "");
	tap(p, "F2");
	(void)events_text(p, 300, "key F2");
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
		click_ctl(p, vs);
		sleep_s(0.4);
		State after;
		state_read(&after, state_json());
		check("a click on the vsync box flips it", after.vsync != before.vsync,
			  after.vsync ? "on" : "off");
		n = controls_get(p, c, CTL_MAX);
		click_ctl(p, ctl_by_name(c, n, "vsync"));
		sleep_s(0.3);
	}
	const Ctl *aa = ctl_by_name(c, n, "aa");
	if (aa) {
		n = controls_get(p, c, CTL_MAX);
		click_ctl(p, ctl_by_name(c, n, "aa"));
		sleep_s(0.3);
		n = controls_get(p, c, CTL_MAX);
		int rows = 0;
		for (int i = 0; i < n; i++)
			if (!strcmp(c[i].name, "aa_row"))
				rows++;
		check("the antialiasing box lists its modes", rows >= 3, "");
		/* Every row, then the way out: a pick, not a toggle. */
		static const char *const MODE[] = { "FSAA", "MLAA", "TAAU", "No AA" };
		static const char *const ECHO[] = { "fsaa", "mlaa", "taau", "none" };
		bool all = true;
		for (unsigned k = 0; k < 4 && rows; k++) {
			n = controls_get(p, c, CTL_MAX);
			if (!ctl_by_name(c, n, "aa_row"))
				click_ctl(p, ctl_by_name(c, n, "aa"));
			sleep_s(0.2);
			n = controls_get(p, c, CTL_MAX);
			const Ctl *row = ctl_by_label(c, n, "aa_row", MODE[k]);
			if (!row) {
				all = false;
				break;
			}
			click_ctl(p, row);
			sleep_s(0.3);
			State st;
			state_read(&st, state_json());
			if (strcmp(st.antialias, ECHO[k]) != 0)
				all = false;
		}
		check("each row is a pick the state follows", all, "");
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

static void section_window(Port *p)
{
	section("window");
	g_port = p;
	ask(p, "window", "{\"title\":\"round\"}");
	sleep_s(0.3);
	State st;
	state_read(&st, state_json());
	check("the title is set", !strcmp(st.title, "round"), st.title);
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
	 * (schenker's eDP, 1600 points on a 1536-point panel). */
	on = true;
	ask(p, "window", "{\"maximized\":true}");
	check("maximized", until(maximized_is, &on, 15.0), "");
	/* The size comes with the manager's configure, which may land after the
	 * state that says maximized: waited for, as any size is here. */
	char sizes[64];
	bool wide = false;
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
	check("and restored", until(maximized_is, &on, 15.0), "");

	/* A size asked of the window manager, in points, and the size it gives
	 * back; then the one it had. The width the request named is what the
	 * state is waited for, which is what the manager granted. */
	state_read(&st, state_json());
	double w0 = st.window_w, h0 = st.window_h;
	double w1 = w0 > 480 ? w0 - 120 : w0 + 120;
	char   args[96];
	snprintf(args, sizeof args, "{\"size\":{\"w\":%.0f,\"h\":%.0f}}", w1, h0);
	ask(p, "window", "%s", args);
	check("a size asked is the size it takes",
		  until(width_is, &w1, 15.0), "");
	snprintf(args, sizeof args, "{\"size\":{\"w\":%.0f,\"h\":%.0f}}", w0, h0);
	ask(p, "window", "%s", args);
	check("and back to the one it had", until(width_is, &w0, 15.0), "");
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
	events_text(p, 100, NULL);
	click_at(p, x, y);
	const char *ev = events_text(p, 1500, "capture 1");
	check("a click in the scene captures the pointer",
		  strstr(ev, "capture 1") != NULL, ev);
	events_text(p, 100, NULL);
	char args[128];
	snprintf(args, sizeof args,
			 "{\"action\":\"relative\",\"dx\":40,\"dy\":30}");
	ask(p, "pointer", "%s", args);
	ev = events_text(p, 1000, "relative");
	check("captured motion arrives as relative", strstr(ev, "relative") != NULL,
		  ev);
	tap(p, "F9");
	sleep_s(0.3);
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
	check("capture reads the frame back", true, "");
	check("it is the window and its grab ring",
		  (double)w + 3.0 >= want_w && (double)w <= want_w + 3.0,
		  "image");
	(void)h;
}

/* ---- the log, by the level the sink was handed --------------------------- */

/* A warning one of the round's environments prints when the round goes right:
 * each is that environment's EXPECTED_LOG in tools/drive/environment.py, and a
 * round here must not call it a defect. */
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
		/* A compositor whose answer to xdg-decoration is server-side --
		 * KWin's, for the seats this ran on (2026-11-28, schenker's KDE) --
		 * beside the library's own titlebar: client-side decorations are
		 * assumed and not negotiated, the tree's known limitation, and a
		 * round's checks are the library's own. */
		"the compositor imposed server-side decorations",
	};
	for (size_t i = 0; i < sizeof OK / sizeof OK[0]; i++)
		if (!strncmp(t, OK[i], strlen(OK[i])))
			return true;
	/* A fault the program's own environment armed (FNL_FAULT in a launcher's
	 * environment, before the round began): the library saying it did as it
	 * was asked, which is no warning of the round's. The section that forces
	 * one runs after this check, so its own noise is never read. */
	return !strncmp(t, "FNL_FAULT: '", 12);
}

static void section_log(Port *p)
{
	section("log");
	g_port = p;
	const char *t = ask(p, "log", "{}");
	if (!check("the port says what it logged", t &&
			   json_num_at(t, "count", -1) >= 0, t ? t : "no reply"))
		return;
	int         unexpected = 0;
	Str         first      = { 0 };
	const char *at         = t;
	/* Each `{"level":...,"text":...}` of the lines; the parse is the shape
	 * the tool answers, as the rest of this program's JSON reading is. */
	while ((at = strstr(at, "\"text\":")) != NULL) {
		Str s = { 0 };
		const char *after = json_unescape(at + strlen("\"text\":"), &s);
		if (!after) {
			str_free(&s);
			break;
		}
		if (!warn_expected(s.p ? s.p : "")) {
			if (!unexpected)
				str_adds(&first, s.p ? s.p : "");
			unexpected++;
		}
		str_free(&s);
		at = after;
	}
	check("and no warning in it was unexpected", unexpected == 0,
		  unexpected ? first.p : "clean");
	str_free(&first);
}

/* ---- the leaving --------------------------------------------------------- */

static void section_leaving(Prog *pr, Port *p)
{
	section("leaving");
	g_port = p;
	tap(p, "Escape");
	const double end = now_s() + 40.0 * patience();
	while (!pr->ended && now_s() < end) {
		int rc = 0;
		if (proc_ended(pr->pid, &rc)) {
			pr->ended = true;
			pr->rc    = rc;
		} else {
			sleep_s(0.05);
		}
	}
	check("exits on Escape", pr->ended && pr->rc == 0, "");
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
	for (int i = 0; i < n; i++) {
		if (g[i].current)
			home = i;
		else if (other < 0 &&
				 !(g[i].software && !strcmp(variant, "tsan")))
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
	Ctl c[CTL_MAX];
	int cn = controls_get(p, c, CTL_MAX);
	const Ctl *box = ctl_by_name(c, cn, "gpu");
	if (!box) {
		check("the GPU box is in the titlebar", false, "");
		return;
	}
	click_ctl(p, box);
	sleep_s(0.3);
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
		moved = gpu_is(g[other].name);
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
	snprintf(args, sizeof args, "{\"gpu\":\"%.200s\"}", g[home].name);
	ask(p, "window", "%s", args);
	const double back_end = now_s() + 60.0 * patience();
	bool         back     = false;
	while (now_s() < back_end && !back) {
		back = gpu_is(g[home].name);
		if (!back)
			sleep_s(0.1);
	}
	check("and back to the one it opened on", back, g[home].name);
	check("the window still draws", until(drawn_is, NULL, 10.0), "");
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
					  !strcmp(v.p, name);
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
	/* Under a compositor the window's place is the compositor's: asking for
	 * an output is a hint it may take, and on this desktop it does not. The
	 * X server's is the window's, which is what this asks. */
	if (!strcmp(backend, "wayland")) {
		check("another output to move to", true,
			  "the compositor places the window");
		return;
	}
	char names[8][32];
	char cur[32];
	int  n = outputs_get(p, names, 8, cur, sizeof cur);
	if (n < 2) {
		check("another output to move to", true, "one connected");
		return;
	}
	const char *other = NULL;
	for (int i = 0; i < n; i++)
		if (strcmp(names[i], cur) != 0)
			other = names[i];
	check("another output to move to", other != NULL, cur);
	if (!other)
		return;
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
	check("and draws there", until(drawn_is, NULL, 10.0), "");
	check("and a frame reads back from it",
		  ask(p, "capture", "{\"max_width\":200}") && p->image.n > 0, "");
	snprintf(args, sizeof args, "{\"output\":\"%s\"}", cur);
	ask(p, "window", "%s", args);
	const double back_end = now_s() + 20.0 * patience();
	bool         back     = false;
	while (now_s() < back_end && !back) {
		back = output_is(cur);
		if (!back)
			sleep_s(0.05);
	}
	check("and back to the one it opened on", back, cur);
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
	for (unsigned i = 0; i < 3; i++) {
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
		check("and the window draws on", until(drawn_is, NULL, 10.0), "");
		check("and a frame reads back from it",
			  ask(p, "capture", "{\"max_width\":200}") && p->image.n > 0, "");
	}
}

/* ---- the second window, through the port of its own ---------------------- */

static int round_second(char *const envp[], const char *log_path)
{
	section("second window");
	Prog pr;
	memset(&pr, 0, sizeof pr);
	char *argv[8];
	int   n = 0;
	char  self[1024];
	if (!self_dir(self, sizeof self))
		return 2;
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
	prog_sockets(&pr);
	if (!prog_wait_socket(&pr, 1, 30.0 * patience()) ||
		!prog_wait_socket(&pr, 2, 30.0 * patience())) {
		log_tail(&pr, 10);
		proc_end(pr.pid);
		check("the second window has a port of its own", false, "none");
		return g_failed ? 1 : 0;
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
		if (sock_bad(fds[k]) || pn >= sizeof addr.sun_path)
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
	check("and has a port of its own", b.window_w > 0 && b.window_w != a.window_w,
		  "size");
	/* A click in the second window's content, through its own port: the
	 * capture is that window's and not the first's. */
	g_port = &two;
	const double x = b.content_x + b.content_w / 2.0;
	const double y = b.content_y + b.content_h / 2.0;
	tap(&two, "F9");
	ask(&two, "window", "{\"release_pointer\":true}");
	click_at(&two, x, y);
	const char *ev = events_text(&two, 1500, "capture 1");
	check("a click through the second's port captures there",
		  strstr(ev, "capture 1") != NULL, ev);
	State a2;
	g_port = &one;
	state_read(&a2, ask(&one, "state", "{\"live\":false}"));
	check("and the first window's pointer is not captured", !a2.captured, "");
	ask(&two, "window", "{\"release_pointer\":true}");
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
		close(one.rfd);
		if (one.wfd != one.rfd)
			close(one.wfd);
	}
	if (two.rfd > 0) {
		close(two.rfd);
		if (two.wfd != two.rfd)
			close(two.wfd);
	}
	if (!pr.ended) {
		proc_end(pr.pid);
		proc_wait(pr.pid);
	}
	return g_failed ? 1 : 0;
}

/* ---- the ledger ---------------------------------------------------------- */

/* ledger.py's layer(): whether the environment this round ran in asked for
 * the validation layer -- the library's way or the loader's -- and not
 * whether the tree is a checker one. */
static bool ledger_layer(void)
{
	const char *v = getenv("FNL_VK_VALIDATION");
	if (v && !strcmp(v, "1"))
		return true;
	static const char *const KEYS[] = { "VK_LOADER_LAYERS_ENABLE",
										"VK_INSTANCE_LAYERS" };
	for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++) {
		const char *e = getenv(KEYS[i]);
		if (e && strstr(e, "validation"))
			return true;
	}
	return false;
}

/* The failed checks, as ledger.py records them: a JSON array of their names,
 * which is what status.py prints beside a round's count. */
static void fails_json(FILE *f)
{
	fputc('[', f);
	const char *p     = g_fails.p ? g_fails.p : "";
	bool        first = true;
	while (*p) {
		const char  *nl = strchr(p, '\n');
		const size_t n  = nl ? (size_t)(nl - p) : strlen(p);
		if (n) {
			fputs(first ? "\"" : ", \"", f);
			for (size_t i = 0; i < n; i++) {
				const unsigned char c = (unsigned char)p[i];
				if (c == '"' || c == '\\')
					fputc('\\', f);
				fputc(c, f);
			}
			fputc('"', f);
			first = false;
		}
		p = nl ? nl + 1 : p + n;
	}
	fputc(']', f);
}

/* One line like tools/drive/ledger.py's, which status.py reads back: what was
 * run where, by which instrument, against which commit. Written by this
 * program because the round it records is this program's -- the ledger is a
 * file of lines, and a second writer is a second formatter of them.
 *
 * `skip`, where it is not NULL, is the reason a round did not start: the line
 * then carries `skipped` and no checks, which is how status.py reports a
 * machine that was off or busy rather than one that failed. */
static void ledger_record(const char *env, const char *variant, double secs,
						  const char *skip)
{
	const char *off = getenv("FNL_DRIVE_LEDGER");
	if (off && !*off)
		return;
	char        path[512];
	const char *state = getenv("XDG_STATE_HOME");
	if (off) {
		snprintf(path, sizeof path, "%s", off);
	} else {
		const char *home = getenv("HOME");
		if (state && *state)
			snprintf(path, sizeof path, "%.200s/fenestal/ledger.jsonl",
					 state);
		else if (home)
			snprintf(path, sizeof path, "%.200s/.local/state/fenestal/"
										"ledger.jsonl", home);
		else
			return;
	}
	char dir[512];
	snprintf(dir, sizeof dir, "%.400s", path);
	char *slash = strrchr(dir, '/');
	if (slash) {
		*slash = '\0';
		char mk[600];
		snprintf(mk, sizeof mk, "mkdir -p %.400s 2>/dev/null", dir);
		Str  o = { 0 };
		int  st = -1;
		sh_run(mk, &o, &st);
		str_free(&o);
	}
	/* The commit, and whether the tree had changes: asked of git in the tree
	 * this program was built in, as the Python asks it -- untracked files do
	 * not make a tree dirty there, and must not here -- and left out where
	 * git cannot say. */
	char commit[64] = "unknown";
	bool dirty      = false;
	{
		char self[900], root[1024], cmd[1300];
		root[0] = '\0';
		if (self_dir(self, sizeof self))
			snprintf(root, sizeof root, "%s/../../..", self);
		Str  o = { 0 };
		int  st = -1;
		if (root[0]) {
			/* popen() is the shell's on POSIX and cmd's on Windows: the
			 * quote that keeps a path whole is not the same one. */
#if defined(_WIN32)
			snprintf(cmd, sizeof cmd,
					 "git -C \"%s\" rev-parse --short HEAD 2>nul", root);
#else
			snprintf(cmd, sizeof cmd,
					 "git -C '%s' rev-parse --short HEAD 2>/dev/null", root);
#endif
			(void)sh_run(cmd, &o, &st);
		}
		/* The cwd's where this program is not under a tree, as before. */
		if (!o.p)
			(void)sh_run("git rev-parse --short HEAD 2>/dev/null", &o, &st);
		if (o.p) {
			size_t n = o.n;
			while (n && (o.p[n - 1] == '\n' || o.p[n - 1] == '\r'))
				o.p[--n] = '\0';
			if (n)
				snprintf(commit, sizeof commit, "%s", o.p);
		}
		str_free(&o);
		Str d = { 0 };
		if (root[0]) {
#if defined(_WIN32)
			snprintf(cmd, sizeof cmd,
					 "git -C \"%s\" status --porcelain --untracked-files=no "
					 "2>nul",
					 root);
#else
			snprintf(cmd, sizeof cmd,
					 "git -C '%s' status --porcelain --untracked-files=no "
					 "2>/dev/null",
					 root);
#endif
			if (sh_run(cmd, &d, &st) && d.p)
				dirty = d.n > 0;
		} else if (sh_run("git status --porcelain --untracked-files=no "
						  "2>/dev/null",
						  &d, &st) && d.p) {
			dirty = d.n > 0;
		}
		str_free(&d);
	}
	char when[32];
	time_t t = time(NULL);
	struct tm tmv;
#if defined(_WIN32)
	gmtime_s(&tmv, &t);
#else
	gmtime_r(&t, &tmv);
#endif
	strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", &tmv);

	/* "a+": the last byte is read, the new lines appended. */
	FILE *f = fopen(path, "a+");
	if (!f)
		return;
	/* A line a killed run left half written would swallow this one: ended
	 * first, as ledger.py does, so only the torn line is lost. */
	if (fseek(f, 0, SEEK_END) == 0 && ftell(f) > 0) {
		if (fseek(f, -1, SEEK_END) == 0 && fgetc(f) != '\n')
			fputc('\n', f);
	}
	const bool layer = ledger_layer();
	if (skip) {
		fprintf(f,
				"{\"commit\": \"%s\", \"dirty\": %s, \"env\": \"%s\", "
				"\"instrument\": \"round\", \"layer\": %s, \"skipped\": "
				"\"%s\", \"variant\": \"%s\", \"when\": \"%s\"}\n",
				commit, dirty ? "true" : "false", env,
				layer ? "true" : "false", skip, variant, when);
	} else {
		fprintf(f,
				"{\"checks\": %d, \"commit\": \"%s\", \"dirty\": %s, "
				"\"env\": \"%s\", \"failed\": %d, \"fails\": ",
				g_checks, commit, dirty ? "true" : "false", env, g_failed);
		fails_json(f);
		fprintf(f,
				", \"instrument\": \"round\", \"layer\": %s, \"seconds\": "
				"%.1f, \"variant\": \"%s\", \"when\": \"%s\"}\n",
				layer ? "true" : "false", secs, variant, when);
	}
	fclose(f);
}

#if !defined(_WIN32)

/* ---- a Windows desktop, through the agent on it ------------------------- */

/* The agent `fenestal-agent` (tools/drive/windows_agent.ps1), which the
 * laptop's user registers once and ssh only asks to run: a program started
 * on the desktop, because one started from a service session has no window
 * there. The agent dials back to a port of this machine's (ssh -R's), asks
 * and answers a line at a time, and starts the program with its stderr down
 * a second forwarded port, which a child here writes to the round's log --
 * the port a program's window is then driven through. */

#define AGENT_TASK "fenestal-agent"
#define AGENT_PS "windows_agent.ps1"
#define AGENT_DRIVE "C:\\fenestal\\drive"
#define POWERSHELL                                                        \
	"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe"

static int   g_agent_fd = -1; /* the agent's connection */
static pid_t g_agent_ssh;     /* the master's ssh */
static pid_t g_agent_relay;   /* the child copying the program's stderr */
static char  g_agent_said[4096]; /* the last line the agent answered */
static char  g_agent_ctl[600];

/* A string quoted for a shell, as bare.c's has it. */
static void shell_quote(char *out, size_t n, const char *s)
{
	size_t at = 0;
	if (at + 1 < n)
		out[at++] = '\'';
	for (; *s && at + 1 < n; s++) {
		if (*s == '\'') {
			if (at + 4 >= n)
				break;
			memcpy(out + at, "'\\''", 4);
			at += 4;
		} else {
			out[at++] = *s;
		}
	}
	if (at + 1 < n)
		out[at++] = '\'';
	out[at] = '\0';
}

/* base64, the alphabet with its padding: what the agent's verbs take, name
 * and command line alike. */
static void b64_enc(const char *in, size_t n, char *out, size_t cap)
{
	static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
							"abcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t at = 0;
	for (size_t i = 0; i < n && at + 5 < cap; i += 3) {
		const unsigned a = (unsigned char)in[i];
		const unsigned b = i + 1 < n ? (unsigned char)in[i + 1] : 0;
		const unsigned c = i + 2 < n ? (unsigned char)in[i + 2] : 0;
		const unsigned v = a << 16 | b << 8 | c;
		out[at++]        = T[(v >> 18) & 63];
		out[at++]        = T[(v >> 12) & 63];
		out[at++]        = i + 1 < n ? T[(v >> 6) & 63] : '=';
		out[at++]        = i + 2 < n ? T[v & 63] : '=';
	}
	out[at] = '\0';
}

/* A listening socket on the loopback, its port out. */
static int listen_loop(unsigned short *port)
{
	const int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	struct sockaddr_in a;
	memset(&a, 0, sizeof a);
	a.sin_family      = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	a.sin_port        = 0;
	if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0 ||
		listen(fd, 1) != 0) {
		close(fd);
		return -1;
	}
	socklen_t al = sizeof a;
	if (getsockname(fd, (struct sockaddr *)&a, &al) != 0) {
		close(fd);
		return -1;
	}
	*port = ntohs(a.sin_port);
	return fd;
}

/* One line to the agent, and its answer: true where the answer begins "ok".
 * The connection is a line at a time, as the agent reads it. */
static bool agent_ask(const char *fmt, ...) MCP_PRINTF(1, 2);
static bool agent_ask(const char *fmt, ...)
{
	char    line[2048];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof line - 2, fmt, ap);
	va_end(ap);
	/* A line a question: the newline is what the agent reads to. */
	const size_t n   = strlen(line);
	line[n]          = '\n';
	line[n + 1]      = '\0';
	size_t       off = 0;
	while (off < n + 1) {
		const ssize_t w = write(g_agent_fd, line + off, n + 1 - off);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		off += (size_t)w;
	}
	/* Asked and not answered is no answer: the agent may be gone. */
	{
		struct pollfd pf = { g_agent_fd, POLLIN, 0 };
		if (poll(&pf, 1, 30000) <= 0) {
			fprintf(stderr, "round: the agent did not answer '%s'\n", line);
			return false;
		}
	}
	char   got[4096];
	size_t at = 0;
	for (;;) {
		if (at + 1 >= sizeof got)
			return false;
		const ssize_t r = read(g_agent_fd, got + at, 1);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0) {
			fprintf(stderr, "round: the agent hung up on '%s'\n", line);
			return false;
		}
		if (got[at] == '\n')
			break;
		at++;
	}
	got[at] = '\0';
	snprintf(g_agent_said, sizeof g_agent_said, "%s", got);
	if (strncmp(got, "ok", 2) != 0)
		fprintf(stderr, "round: the agent said '%s' to '%s'\n", got, line);
	return !strncmp(got, "ok", 2);
}

/* A command over the held connection, the laptop's shell reading it. */
static bool agent_ssh(const char *host, const char *cmd, Str *out, int *rc)
{
	char q[1600], run[2600];
	shell_quote(q, sizeof q, cmd);
	snprintf(run, sizeof run, "ssh -o BatchMode=yes -S '%.500s' %.200s %s",
			 g_agent_ctl, host, q);
	return sh_run(run, out, rc);
}

/* The agent started and the program with it: the bridge's command into `cmd`,
 * and the child copying the program's stderr into `relay` -- its end is the
 * program's, which section_leaving waits on. False, the reason said, where a
 * step fails. */
static bool agent_start(const char *host, const char *variant,
						const char *renderer, char *cmd, size_t cmdn,
						pid_t *relay, const char *log_path)
{
	unsigned short port_a = 0, port_r = 0;
	const int      fa     = listen_loop(&port_a);
	const int      fr     = listen_loop(&port_r);
	if (fa < 0 || fr < 0) {
		fprintf(stderr, "round: no loopback port to listen on\n");
		return false;
	}
	snprintf(g_agent_ctl, sizeof g_agent_ctl, "%s/fnl-agent-%ld", socket_dir(),
			 (long)getpid());
	char master[2400];
	snprintf(master, sizeof master,
			 "exec ssh -M -S '%.500s' -N -o BatchMode=yes "
			 "-o ExitOnForwardFailure=yes -o ServerAliveInterval=15 "
			 "-R 127.0.0.1:%u:127.0.0.1:%u -R 127.0.0.1:%u:127.0.0.1:%u "
			 "%.500s",
			 g_agent_ctl, port_a, port_a, port_r, port_r, host);
	const pid_t ssh = fork();
	if (ssh < 0) {
		fprintf(stderr, "round: fork: %s\n", strerror(errno));
		return false;
	}
	if (ssh == 0) {
		char err[700];
		snprintf(err, sizeof err, "%s.err", g_agent_ctl);
		const int fd = open(err, O_WRONLY | O_CREAT | O_TRUNC, 0600);
		if (fd >= 0) {
			dup2(fd, 2);
			close(fd);
		}
		static char sh_w[] = "sh", c_w[] = "-c";
		char *argv[] = { sh_w, c_w, master, NULL };
		execvp("sh", argv);
		_exit(127);
	}
	g_agent_ssh = ssh;
	char check[1200];
	snprintf(check, sizeof check,
			 "ssh -o BatchMode=yes -S '%s' -O check %.500s 2>/dev/null",
			 g_agent_ctl, host);
	bool up = false;
	for (int i = 0; i < 150 && !up; i++) {
		Str o = { 0 };
		int r = -1;
		up = sh_run(check, &o, &r) && r == 0;
		str_free(&o);
		if (!up)
			sleep_s(0.1);
	}
	if (!up) {
		char  err[700], said[400] = "";
		snprintf(err, sizeof err, "%s.err", g_agent_ctl);
		FILE *f = fopen(err, "r");
		if (f) {
			char line[400];
			while (fgets(line, sizeof line, f))
				snprintf(said, sizeof said, "%.380s", line);
			fclose(f);
		}
		fprintf(stderr, "round: no ssh to %s%s%s\n", host, said[0] ? ": " : "",
				said);
		return false;
	}
	/* The task that puts the agent on the desktop, registered once by the
	 * laptop's user; the agent and its launcher copied over every round,
	 * the launcher naming this round's port. */
	Str o = { 0 };
	int rc = -1;
	if (!agent_ssh(host, "schtasks /query /tn " AGENT_TASK, &o, &rc) || rc != 0) {
		fprintf(stderr,
				"round: no scheduled task %s on %s -- tools/drive/"
				"native-windows.md registers one\n",
				AGENT_TASK, host);
		str_free(&o);
		return false;
	}
	str_free(&o);
	char self[1024], root[1024], agent[1200], script[2800];
	if (!self_dir(self, sizeof self)) {
		fprintf(stderr, "round: cannot find this program's directory\n");
		return false;
	}
	snprintf(root, sizeof root, "%.1000s/../../..", self);
	snprintf(agent, sizeof agent, "%s/tools/drive/%s", root, AGENT_PS);
	FILE *probe = fopen(agent, "rb");
	if (!probe) {
		fprintf(stderr, "round: no %s\n", agent);
		return false;
	}
	fclose(probe);
	char tmp[] = "/tmp/fnl-agent-XXXXXX";
	const int tfd = mkstemp(tmp);
	if (tfd < 0)
		return false;
	FILE *lf = fdopen(tfd, "w");
	if (!lf) {
		close(tfd);
		remove(tmp);
		return false;
	}
	fprintf(lf,
			"@start \"\" conhost.exe --headless \"%s\" -NoProfile "
			"-ExecutionPolicy Bypass -File \"%s\\%s\" %u 127.0.0.1\r\n",
			POWERSHELL, AGENT_DRIVE, AGENT_PS, (unsigned)port_a);
	fclose(lf);
	snprintf(script, sizeof script,
			 "scp -q -o BatchMode=yes -o ControlPath='%.500s' '%.700s' "
			 "'%.1000s' '%.500s:" AGENT_DRIVE "/'",
			 g_agent_ctl, agent, tmp, host);
	bool sent = sh_run(script, &o, &rc) && rc == 0;
	if (sent) {
		snprintf(script, sizeof script,
				 "scp -q -o BatchMode=yes -o ControlPath='%.500s' '%.700s' "
				 "'%.500s:" AGENT_DRIVE "/agent.cmd'",
				 g_agent_ctl, tmp, host);
		str_free(&o);
		o    = (Str){ 0 };
		sent = sh_run(script, &o, &rc) && rc == 0;
	}
	remove(tmp);
	str_free(&o);
	if (!sent) {
		fprintf(stderr, "round: the agent was not copied to %s\n", host);
		return false;
	}
	agent_ssh(host, "schtasks /end /tn " AGENT_TASK, &o, &rc);
	str_free(&o);
	o = (Str){ 0 };
	const bool ran = agent_ssh(host, "schtasks /run /tn " AGENT_TASK, &o, &rc) &&
					 rc == 0;
	str_free(&o);
	if (!ran) {
		fprintf(stderr, "round: the task %s would not run on %s\n", AGENT_TASK,
				host);
		return false;
	}
	/* The agent dials back to this machine's loopback, the laptop's ssh -R
	 * having forwarded the port. */
	struct pollfd pf = { fa, POLLIN, 0 };
	int           pr = 0;
	const double  end_t = now_s() + 40.0;
	do
		pr = poll(&pf, 1, 200);
	while (pr == 0 && now_s() < end_t);
	if (pr <= 0) {
		fprintf(stderr,
				"round: the agent on %s never called back -- is its user "
				"logged in to the desktop?\n",
				host);
		return false;
	}
	g_agent_fd = accept(fa, NULL, NULL);
	close(fa);
	if (sock_bad(g_agent_fd)) {
		fprintf(stderr, "round: the agent's connection was not taken\n");
		return false;
	}
	if (!agent_ask("hello"))
		return false;
	const bool checker = !strcmp(variant, "asan") || !strcmp(variant, "tsan") ||
						 !strcmp(variant, "gc");
	/* Nothing an earlier round left running. */
	agent_ask("kill fenestal-testbed fenestal-dev");
	/* The program, with the words a local start hands one: the port, the
	 * renderer, the echo, the ranking off, and the layer where the tree is
	 * a checker's. The backend is the tree's own there. */
	char exe[600], exe_b[900], arg_b[64], wb[900];
	snprintf(exe, sizeof exe, "%s\\fenestal-testbed.exe", AGENT_DRIVE);
	b64_enc(exe, strlen(exe), exe_b, sizeof exe_b);
	b64_enc("--frame-times", 13, arg_b, sizeof arg_b);
	Str call = { 0 };
	str_addf(&call, "run %u %s %s", (unsigned)port_r, exe_b, arg_b);
	char  env_kv[256];
	const char *base[5];
	base[0] = "FNL_MCP=1";
	snprintf(env_kv, sizeof env_kv, "FNL_RENDERER=%s", renderer);
	base[1] = env_kv;
	base[2] = "FNL_ECHO_EVENTS=1";
	base[3] = "FNL_GPU_RANK=off";
	base[4] = checker ? "FNL_VK_VALIDATION=1" : NULL;
	for (int i = 0; i < 5; i++) {
		if (!base[i])
			continue;
		b64_enc(base[i], strlen(base[i]), wb, sizeof wb);
		str_addf(&call, " %s", wb);
	}
	for (int k = 0; k < g_n_pass; k++) {
		b64_enc(g_pass[k], strlen(g_pass[k]), wb, sizeof wb);
		str_addf(&call, " %s", wb);
	}
	/* The program's stderr comes down the second port, and the agent's own
	 * start is what dials it: the relay is listening and answering before
	 * `run` is asked, or the agent's Dial() would wait for a handshake this
	 * side has not begun. The child copies what arrives to the log and ends
	 * when the program does. */
	*relay = fork();
	if (*relay == 0) {
		struct pollfd rp = { fr, POLLIN, 0 };
		const int      fd = poll(&rp, 1, 30000) > 0
								? accept(fr, NULL, NULL)
								: -1;
		const char ack = 6;
		if (fd < 0 || write(fd, &ack, 1) != 1)
			_exit(1);
		FILE *out = fopen(log_path, "w");
		if (!out)
			_exit(1);
		char buf[4096];
		for (;;) {
			const ssize_t n = read(fd, buf, sizeof buf);
			if (n <= 0)
				break;
			fwrite(buf, 1, (size_t)n, out);
			fflush(out);
		}
		fclose(out);
		_exit(0);
	}
	close(fr);
	sleep_s(0.1);
	const bool started = agent_ask("%s", call.p ? call.p : "");
	str_free(&call);
	if (!started)
		return false;
	/* The pid the agent started, whose socket is named after it. */
	long pid = -1;
	if (sscanf(g_agent_said, "ok %ld", &pid) != 1 || pid <= 0) {
		fprintf(stderr, "round: the agent named no program: '%s'\n",
				g_agent_said);
		return false;
	}
	char socktest[900];
	snprintf(socktest, sizeof socktest,
			 "if exist \"%%TEMP%%\\fenestal-%ld.sock\" echo up", pid);
	bool live = false;
	for (int i = 0; i < 300 && !live; i++) {
		Str po = { 0 };
		int pr2 = -1;
		live    = agent_ssh(host, socktest, &po, &pr2) && pr2 == 0 && po.p &&
				strstr(po.p, "up");
		str_free(&po);
		if (!live)
			sleep_s(0.2);
	}
	if (!live) {
		fprintf(stderr, "round: the program the agent started opened no "
						"port\n");
		return false;
	}
	/* The window's port through the bridge: no path named, the newest
	 * socket, as tools/mcpbridge.c finds it -- the agent's `kill` has
	 * left no older one behind. */
	/* No quotes anywhere: this string is cut into words by words() as it
	 * is, and cmd takes a quote as part of a name ("The filename, directory
	 * name, or volume label syntax is incorrect"). Neither the control
	 * socket's path nor the drive's has a space in it. */
	snprintf(cmd, cmdn,
			 "ssh -o BatchMode=yes -S %.400s %.200s %s\\fenestal-mcp "
			 "%%TEMP%%\\fenestal-%ld.sock",
			 g_agent_ctl, host, AGENT_DRIVE, pid);
	return true;
}

/* The agent's connection and the master's ssh let go. */
static void agent_stop(void)
{
	if (g_agent_fd >= 0) {
		static const char q[] = "quit\n";
		const ssize_t     w = write(g_agent_fd, q, sizeof q - 1);
		(void)w;
		close(g_agent_fd);
		g_agent_fd = -1;
	}
	if (g_agent_ssh > 0) {
		kill(g_agent_ssh, SIGTERM);
		proc_wait(g_agent_ssh);
		g_agent_ssh = 0;
	}
	if (g_agent_ctl[0]) {
		char e[700];
		remove(g_agent_ctl);
		snprintf(e, sizeof e, "%s.err", g_agent_ctl);
		remove(e);
	}
	if (g_agent_relay > 0) {
		proc_wait(g_agent_relay);
		g_agent_relay = 0;
	}
}

#endif /* !_WIN32 */

/* The program this round started on another machine, ended: a round that
 * fails before its leaving section would otherwise leave it running there,
 * and its socket with it. */
static void remote_kill(const char *host, long pid)
{
	char cmd[512];
	Str  o = { 0 };
	int  st = -1;
	snprintf(cmd, sizeof cmd, "ssh -o BatchMode=yes %.120s 'kill %ld'", host,
			 pid);
	sh_run(cmd, &o, &st);
	str_free(&o);
}

/* ---- one round ----------------------------------------------------------- */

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
		make_dir(dir);
	}
	if (g_ssh) {
		/* The program on the other machine: started there, its port over
		 * `ssh <host> <dir>/fenestal-mcp`, its log asked for at the end. */
		Prog pr;
		memset(&pr, 0, sizeof pr);
		char remote_log_path[512];
		const long pid = remote_start(g_ssh, g_remote_dir ? g_remote_dir : ".",
									  backend, renderer, variant, g_pass,
									  g_n_pass, remote_log_path,
									  sizeof remote_log_path);
		if (pid <= 0) {
			fprintf(stderr, "round: %s did not start a program\n", g_ssh);
			return 2;
		}
		pr.pid = -1;
		snprintf(pr.log_path, sizeof pr.log_path, "%.500s", log_path);
		sleep_s(1.0);
		Port p;
		memset(&p, 0, sizeof p);
		/* The socket named, not left to the bridge's "newest": a program
		 * that died leaves its own behind, and the newest file is then a
		 * window nobody is drawing. */
		char rt[256] = "";
		{
			char q[512];
			Str  o = { 0 };
			int  st = -1;
			/* The directory the program puts its socket in, as mcp.c
			 * chooses it: XDG_RUNTIME_DIR, else TMPDIR (macOS's), else
			 * /tmp. */
			snprintf(q, sizeof q,
					 "ssh -o BatchMode=yes %.120s 'echo "
					 "${XDG_RUNTIME_DIR:-${TMPDIR:-/tmp}}'",
					 g_ssh);
			if (sh_run(q, &o, &st) == 0 || o.p) {
				size_t n = o.n;
				while (n && (o.p[n - 1] == '\n' || o.p[n - 1] == '\r'))
					o.p[--n] = '\0';
				snprintf(rt, sizeof rt, "%.240s", o.p ? o.p : "");
			}
			str_free(&o);
		}
		char sock_path[512];
		if (*rt)
			snprintf(sock_path, sizeof sock_path, "%.240s/fenestal-%ld.sock",
					 rt, pid);
		else
			snprintf(sock_path, sizeof sock_path,
					 "/tmp/fenestal-%ld.sock", pid);
		/* The window's port is there once the program is: a checker tree
		 * takes seconds to open one. Asked of the machine, as the local
		 * round asks the file system. */
		{
			char q[768];
			snprintf(q, sizeof q,
					 "ssh -o BatchMode=yes %.120s 'test -S %.400s'", g_ssh,
					 sock_path);
			const double wait_end = now_s() + 60.0 * patience();
			for (;;) {
				Str  o = { 0 };
				int  st = -1;
				sh_run(q, &o, &st);
				str_free(&o);
				if (st == 0)
					break;
				if (now_s() >= wait_end) {
					fprintf(stderr,
							"round: %s never opened %s\n", g_ssh,
							sock_path);
					remote_kill(g_ssh, pid);
					return 2;
				}
				sleep_s(0.1);
			}
		}
		snprintf(g_sw_log, sizeof g_sw_log, "%s", remote_log_path);
		snprintf(g_sw_local, sizeof g_sw_local, "%s", log_path);
		/* The sum of the pieces below, so that no one of them is cut: the
		 * bridge's command is longer than the testbed's. */
		char mcp_cmd[1200];
		/* The bridge is the tree's program as the testbed is: a checker
		 * one wants the runtime staged beside it in the loader path, as
		 * remote_start() gives the testbed. */
		snprintf(mcp_cmd, sizeof mcp_cmd,
				 "ssh -o BatchMode=yes %.120s LD_LIBRARY_PATH=%.300s "
				 "%.300s/fenestal-mcp %.400s",
				 g_ssh, g_remote_dir ? g_remote_dir : ".",
				 g_remote_dir ? g_remote_dir : ".", sock_path);
		char *argv_cmd[8];
		words(mcp_cmd, argv_cmd, 7);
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
		section_opening(&pr, &p, backend, variant);
		section_keys(&p);
		section_titlebar(&p);
		section_window(&p);
		section_pointer(&p);
		section_capture(&p);
		section_gpus(&p, variant);
		section_log(&p);
		section_faults(&p, &pr, variant);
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
		const char *bad = pr.lines.p ? strstr(pr.lines.p, "ERROR:") : NULL;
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
		 * through the bridge over the same held connection. */
		static char acmd[900];
		Prog        pr;
		memset(&pr, 0, sizeof pr);
		if (!agent_start(g_agent, variant, renderer, acmd, sizeof acmd,
						 &g_agent_relay, log_path)) {
			agent_stop();
			return 2;
		}
		/* The relay's end is the program's: section_leaving waits on it. */
		pr.pid = g_agent_relay;
		snprintf(pr.log_path, sizeof pr.log_path, "%s", log_path);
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
			agent_stop();
			fprintf(stderr, "round: the bridge to %s answered no "
							"initialize\n",
					g_agent);
			return 2;
		}
		section_opening(&pr, &p, backend, variant);
		section_keys(&p);
		section_titlebar(&p);
		section_window(&p);
		section_pointer(&p);
		section_capture(&p);
		section_gpus(&p, variant);
		section_output(&p, backend);
		section_log(&p);
		section_faults(&p, &pr, variant);
		section_leaving(&pr, &p);
		agent_stop();
		port_close(&p);
		str_free(&p.text);
		str_free(&p.image);
		str_free(&p.buf);
		return g_failed ? 1 : 0;
	}
#endif /* !_WIN32 */

	Prog pr;
	memset(&pr, 0, sizeof pr);
	prog_start(&pr, argv, envp, log_path);
	prog_sockets(&pr);
	if (!prog_wait_socket(&pr, 1, 30.0 * patience())) {
		log_tail(&pr, 15);
		fprintf(stderr, "round: no port for pid %ld under %s\n",
				(long)pr.pid, socket_dir());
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
			proc_end(pr.pid);
			fprintf(stderr, "round: the command did not answer "
							"initialize\n");
			return 2;
		}
		section_opening(&pr, &p, backend, variant);
		section_keys(&p);
		section_titlebar(&p);
		section_window(&p);
		section_pointer(&p);
		section_capture(&p);
		section_gpus(&p, variant);
		section_log(&p);
		section_faults(&p, &pr, variant);
		section_leaving(&pr, &p);
		if (!pr.ended) {
			proc_end(pr.pid);
			proc_wait(pr.pid);
		}
		port_close(&p);
		str_free(&p.text);
		str_free(&p.image);
		str_free(&p.buf);
		return g_failed ? 1 : 0;
	}
	p.rfd = p.wfd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (sock_bad(p.rfd))
		DIE("socket: %s", strerror(errno));
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof addr);
	addr.sun_family = AF_UNIX;
	/* sun_path is 108: a runtime directory deep enough to outrun it is
	 * refused rather than silently cut. */
	const size_t sn = strlen(pr.sock);
	if (sn >= sizeof addr.sun_path) {
		proc_end(pr.pid);
		fprintf(stderr, "round: %s is longer than a unix socket path\n",
				pr.sock);
		return 2;
	}
	memcpy(addr.sun_path, pr.sock, sn + 1);
	if (connect(p.wfd, (struct sockaddr *)&addr, sizeof addr) != 0) {
		proc_end(pr.pid);
		fprintf(stderr, "round: connect %s: %s\n", pr.sock, strerror(errno));
		return 2;
	}
	if (!rpc(&p, "initialize",
			 "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},"
			 "\"clientInfo\":{\"name\":\"round\",\"version\":\"1\"}}",
			 NULL)) {
		proc_end(pr.pid);
		fprintf(stderr, "round: the port did not answer initialize\n");
		return 2;
	}

	section_opening(&pr, &p, backend, variant);
	section_keys(&p);
	section_titlebar(&p);
	section_window(&p);
	section_pointer(&p);
	section_capture(&p);
	section_gpus(&p, variant);
	section_output(&p, backend);
	section_log(&p);
	section_faults(&p, &pr, variant);
	section_leaving(&pr, &p);
	if (!pr.ended) {
		proc_end(pr.pid);
		proc_wait(pr.pid);
	}
	close(p.rfd);
	if (p.wfd != p.rfd)
		close(p.wfd);
	str_free(&p.text);
	str_free(&p.image);
	str_free(&p.buf);

	/* And a second program, with a second window: its own port each, so
	 * what the round asks of one is that window and no other. */
	char log2[1024];
	snprintf(log2, sizeof log2, "%.900s-second.log", log_path);
	round_second(envp, log2);
	return g_failed ? 1 : 0;
}

int main(int argc, char **argv)
{
	const char *variant  = "release";
	const char *backend  = "x11";
	const char *renderer = "vulkan";
	const char *program  = NULL;
	/* The environment's name in the ledger: the round's own by default, and
	 * a launcher (environment.py) hands the one that names a machine and a
	 * GPU, `win64-vulkan-native@schenker:intel`, so status.py reads it. */
	const char *env_name = NULL;
	/* A round that cannot start -- a machine off or busy -- writes a
	 * skipped line and exits 3, as environment.py's does. */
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
	 * tree is three directories above build/<target>/<variant>/. */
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
		else if (!strcmp(a, "--quiet"))
			g_quiet = true;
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
	 * build/<target>/<variant>/ is where both are built. */
	static char testbed[1024];
	static char own_dir[1024];
	if (!self_dir(own_dir, sizeof own_dir))
		own_dir[0] = '\0';
	if (!program) {
		if (!own_dir[0])
			DIE("cannot find this program's directory");
#if defined(_WIN32)
		snprintf(testbed, sizeof testbed, "%.900s\\fenestal-testbed.exe", own_dir);
#else
		snprintf(testbed, sizeof testbed, "%.900s/fenestal-testbed", own_dir);
#endif
		program               = testbed;
		prog_argv[n_prog++]   = testbed;
		prog_argv[n_prog++]   = frame_times;
		prog_argv[n_prog]     = NULL;
	}

	/* The environment: the port on, the backend and renderer named, the
	 * echo on (the round reads what it puts in), the ranking off as a
	 * stress round has it, and the layer where the tree is a checker's. */
	char env_mcp[32], env_backend[64], env_renderer[64], env_val[32];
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
		snprintf(root, sizeof root, "%.380s/../../..", own_dir);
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
	 * machine, and nothing else this run. */
	if (status_host)
		return bare_status(status_host) ? 0 : 1;
	if (stage_host) {
		char there[1200];
		return bare_stage(stage_host, variant, there, sizeof there) ? 0 : 1;
	}
	if (setup_host)
		return bare_setup(setup_host) ? 0 : 1;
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
	snprintf(log_path, sizeof log_path, "build/drive/round-%s-%s.log", backend,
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
