/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The matrix: the environments for the places this machine can reach, and
 * the ways in -- Linux's two desktops, the bare machines' servers, and a
 * laptop's Windows and the Mac through their agents.
 */
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "env.h"
#include "bare.h"
#include "tree.h"

/* ---- the catalog --------------------------------------------------------- */

#define C_LOCAL_X11                                                           \
	(CAP_SERVER_RECT | CAP_WM_PROPS | CAP_EDGE_RESIZE | CAP_READ_PIXELS |     \
	 CAP_MULTI_OUTPUT | CAP_UNMINIMIZE | CAP_REMAP_KEY | CAP_DESK_LAYOUT |    \
	 CAP_RESIZABLE | CAP_OUTPUT_PICK | CAP_SECOND_WINDOW | CAP_CLIPBOARD |    \
	 CAP_MAXIMIZE)
#define C_LOCAL_WAYLAND                                                       \
	(CAP_GRAB_RING | CAP_MULTI_OUTPUT | CAP_INPUT_METHOD | CAP_DESK_LAYOUT |  \
	 CAP_RESIZABLE | CAP_SECOND_WINDOW | CAP_CLIPBOARD | CAP_MAXIMIZE)
#define C_BARE_X11                                                            \
	(CAP_SERVER_RECT | CAP_EDGE_RESIZE | CAP_READ_PIXELS | CAP_WM_PROPS |     \
	 CAP_REMAP_KEY | CAP_MULTI_OUTPUT | CAP_RESIZABLE | CAP_KNOWN_LAYOUT |    \
	 CAP_CLIPBOARD | CAP_MAXIMIZE | CAP_TOUCH | CAP_PAD)
#define C_BARE_WAYLAND                                                        \
	(CAP_GRAB_RING | CAP_MULTI_OUTPUT | CAP_RESIZABLE | CAP_KNOWN_LAYOUT |    \
	 CAP_MAXIMIZE | CAP_TOUCH | CAP_PAD)
#define C_BARE_KMS                                                            \
	(CAP_DRAWN_POINTER | CAP_KNOWN_LAYOUT | CAP_DISPLAY_MODES |               \
	 CAP_FORCED_HOTPLUG | CAP_LAYOUT_GROUPS | CAP_SECOND_WINDOW | CAP_TOUCH | \
	 CAP_PAD)
#define C_WINDOWS                                                             \
	(CAP_SERVER_RECT | CAP_EDGE_RESIZE | CAP_UNMINIMIZE | CAP_MULTI_OUTPUT |  \
	 CAP_OUTPUT_PICK | CAP_DEAD_LAYOUT | CAP_RESIZABLE | CAP_SECOND_WINDOW |  \
	 CAP_CLIPBOARD | CAP_MAXIMIZE)
#define C_MACOS                                                               \
	(CAP_SERVER_RECT | CAP_EDGE_RESIZE | CAP_UNMINIMIZE | CAP_MULTI_OUTPUT |  \
	 CAP_DEAD_LAYOUT | CAP_RESIZABLE | CAP_SECOND_WINDOW | CAP_CLIPBOARD |    \
	 CAP_MAXIMIZE)

static const struct {
	EnvKind     kind;
	const char *name;
	const char *tree;
	const char *backend;
	const char *renderer;
	unsigned    caps;
} CATALOG[] = {
	{ EK_WAYLAND, "wayland-vulkan", "linux-x86_64-v2", "wayland", "vulkan",
	  C_LOCAL_WAYLAND },
	{ EK_X11, "x11-vulkan", "linux-x86_64-v2", "x11", "vulkan",
	  C_LOCAL_X11 },
	{ EK_WIN64_VULKAN, "win64-vulkan-native", "win64-clang-ucrt", "",
	  "vulkan", C_WINDOWS },
	{ EK_WIN64_D3D12, "win64-d3d12-native", "win64-clang-ucrt", "",
	  "d3d12", C_WINDOWS },
	{ EK_X11_BARE, "x11-vulkan-bare", "linux-x86_64-v2", "x11", "vulkan",
	  C_BARE_X11 },
	{ EK_WAYLAND_BARE, "wayland-vulkan-bare", "linux-x86_64-v2",
	  "wayland", "vulkan", C_BARE_WAYLAND },
	{ EK_KMS_BARE, "kms-vulkan-bare", "linux-x86_64-v2", "kms", "vulkan",
	  C_BARE_KMS },
	{ EK_MACOS_METAL, "macos-metal-native", "macos-universal", "", "metal",
	  C_MACOS },
	{ EK_MACOS_VULKAN, "macos-vulkan-native", "macos-universal", "",
	  "vulkan", C_MACOS },
};

#define NCAT ((int)(sizeof CATALOG / sizeof CATALOG[0]))

static bool is_local(EnvKind k)
{
	return k == EK_X11 || k == EK_WAYLAND;
}

static bool is_bare(EnvKind k)
{
	return k == EK_X11_BARE || k == EK_WAYLAND_BARE || k == EK_KMS_BARE;
}

/* ---- the host files ------------------------------------------------------ */

#define HOSTS_MAX 8
#define DEVS_MAX 4
typedef struct {
	char name[64];
	char dest[128];
	char device[DEVS_MAX][64];
	int  ndevice;
} Host;

static const char *state_dir(char *out, size_t n)
{
	const char *s = getenv("XDG_STATE_HOME");
	const char *h = getenv("HOME");
	if (s && *s)
		snprintf(out, n, "%s/fenestal", s);
	else if (h && *h)
		snprintf(out, n, "%s/.local/state/fenestal", h);
	else
		snprintf(out, n, ".");
	return out;
}

/* The machines `text` names into `out`. A machine an entry, comma or line
 * between, and `#` a comment to its line's end. A bare entry is `name
 * user@address [drivers...] [KEY=VALUE...]`; a Windows laptop's is `name
 * [devices...]`, or `name:device`; the Mac's is `name`. One named twice is
 * one machine with the devices of both. */
static int hosts_parse(const char *text, bool with_dest, Host *out, int max)
{
	char *copy = strdup(text);
	if (!copy)
		return 0;
	/* Comments first: one may have the comma an entry ends at. */
	for (char *h = copy; (h = strchr(h, '#'));)
		memset(h, ' ', strcspn(h, "\n"));
	const char *between = with_dest ? " \t\r" : ": \t\r";
	int         count   = 0;
	char       *save    = NULL;
	for (char *ent = strtok_r(copy, ",\n", &save); ent;
		 ent       = strtok_r(NULL, ",\n", &save)) {
		char *words[16];
		char *in = NULL;
		int   n  = 0;
		for (char *w = strtok_r(ent, between, &in); w && n < 16;
			 w       = strtok_r(NULL, between, &in))
			words[n++] = w;
		if (n < 1)
			continue;
		Host *h = NULL;
		for (int i = 0; i < count && !h; i++)
			if (!strcmp(out[i].name, words[0]))
				h = &out[i];
		if (!h) {
			if (count >= max)
				continue;
			h = &out[count++];
			memset(h, 0, sizeof *h);
			snprintf(h->name, sizeof h->name, "%s", words[0]);
		}
		int at = 1;
		if (with_dest && n > 1) {
			if (!h->dest[0])
				snprintf(h->dest, sizeof h->dest, "%s", words[1]);
			at = 2;
		}
		/* The devices, and the KEY=VALUE words after them: a device is a
		 * word with no '=' in it. */
		for (int i = at; i < n && h->ndevice < DEVS_MAX; i++) {
			bool known = strchr(words[i], '=') != NULL;
			for (int k = 0; k < h->ndevice && !known; k++)
				known = !strcmp(h->device[k], words[i]);
			if (!known)
				snprintf(h->device[h->ndevice++], sizeof h->device[0], "%s",
						 words[i]);
		}
	}
	free(copy);
	return count;
}

/* The entries of `var`, or else the lines of `file` in the state directory.
 * A laptop the variable names without a device takes the ones the file has
 * for it, so that FNL_DRIVE_NATIVE=schenker is every round owed to that
 * machine and not one on whichever GPU the library picks. */
static int hosts_read(const char *var, const char *file, bool with_dest,
					  Host *out, int max)
{
	char path[512], dir[400], text[8192] = "";
	snprintf(path, sizeof path, "%s/%s", state_dir(dir, sizeof dir), file);
	FILE *f = fopen(path, "r");
	if (f) {
		const size_t got = fread(text, 1, sizeof text - 1, f);
		text[got]        = '\0';
		fclose(f);
	}
	const char *val = getenv(var);
	if (!val || !*val)
		return hosts_parse(text, with_dest, out, max);
	const int count = hosts_parse(val, with_dest, out, max);
	if (!with_dest) {
		Host      filed[HOSTS_MAX];
		const int nf = hosts_parse(text, with_dest, filed, HOSTS_MAX);
		for (int i = 0; i < count; i++)
			for (int k = 0; k < nf && !out[i].ndevice; k++)
				if (!strcmp(out[i].name, filed[k].name)) {
					memcpy(out[i].device, filed[k].device,
						   sizeof out[i].device);
					out[i].ndevice = filed[k].ndevice;
				}
	}
	return count;
}

/* ---- selection ----------------------------------------------------------- */

static Env *mk(const char *name, const char *tree, const char *backend,
			   const char *renderer, EnvKind kind, unsigned caps,
			   const char *machine, const char *device, const char *dest)
{
	Env *e = calloc(1, sizeof *e);
	if (!e)
		return NULL;
	e->kind     = kind;
	e->name     = name;
	e->tree     = tree;
	e->backend  = backend;
	e->renderer = renderer;
	e->caps     = caps;
	e->relay_rc = -1;
	e->machine  = machine ? strdup(machine) : NULL;
	e->device   = device ? strdup(device) : NULL;
	if (dest && *dest)
		snprintf(e->dest, sizeof e->dest, "%s", dest);
	e->win        = 0;
	e->gain       = 1.0;
	e->need_hands = true;
	return e;
}

static int add(Env **out, int max, int have, const char *name,
			   const char *tree, const char *backend, const char *renderer,
			   EnvKind kind, unsigned caps, const char *machine,
			   const char *device, const char *dest)
{
	/* The count is of what was written: a caller walks its array by it. */
	if (have >= max) {
		fprintf(stderr, "env: more than %d environments; %s is left out\n",
				max, name);
		return have;
	}
	out[have] = mk(name, tree, backend, renderer, kind, caps, machine, device,
				   dest);
	return have + 1;
}

int env_select(const char *spec, Env **out, int max)
{
	char base[64] = "", machine[64] = "", device[64] = "";
	bool want_machine = false, want_device = false;
	if (spec) {
		const char *at = strchr(spec, '@');
		size_t      bl = at ? (size_t)(at - spec) : strlen(spec);
		if (bl >= sizeof base)
			bl = sizeof base - 1;
		memcpy(base, spec, bl);
		base[bl] = '\0';
		if (at) {
			want_machine = true;
			const char *colon = strchr(at + 1, ':');
			size_t      ml    = colon ? (size_t)(colon - at - 1)
									  : strlen(at + 1);
			if (ml >= sizeof machine)
				ml = sizeof machine - 1;
			memcpy(machine, at + 1, ml);
			machine[ml] = '\0';
			if (colon) {
				want_device = true;
				snprintf(device, sizeof device, "%s", colon + 1);
			}
		}
	}
	int have = 0, known = spec == NULL;
	for (int c = 0; c < NCAT; c++) {
		const bool this = !*base || !strcmp(base, CATALOG[c].name);
		if (this)
			known = true;
		if (!this)
			continue;
		if (is_local(CATALOG[c].kind)) {
			if (!want_machine)
				have = add(out, max, have, CATALOG[c].name, CATALOG[c].tree,
						   CATALOG[c].backend, CATALOG[c].renderer,
						   CATALOG[c].kind, CATALOG[c].caps, NULL, NULL, NULL);
			continue;
		}
		/* A place on another machine: the host file's entries, and a
		 * skipped round when it has none. */
		const bool bare = is_bare(CATALOG[c].kind);
		const bool win = CATALOG[c].kind == EK_WIN64_VULKAN ||
						 CATALOG[c].kind == EK_WIN64_D3D12;
		Host host[HOSTS_MAX];
		const int nh = hosts_read(bare ? "FNL_DRIVE_BARE"
									 : win ? "FNL_DRIVE_NATIVE"
										   : "FNL_DRIVE_MAC",
								  bare ? "bare-hosts"
									   : win ? "native-hosts" : "mac-hosts",
								  bare, host, HOSTS_MAX);
		/* FNL_GPU is one device for this run, whatever is written down. */
		const char *gpu = getenv("FNL_GPU");
		for (int h = 0; win && gpu && *gpu && h < nh; h++) {
			snprintf(host[h].device[0], sizeof host[h].device[0], "%s", gpu);
			host[h].ndevice = 1;
		}
		if (nh == 0) {
			if (!want_machine)
				have = add(out, max, have, CATALOG[c].name, CATALOG[c].tree,
						   CATALOG[c].backend, CATALOG[c].renderer,
						   CATALOG[c].kind, CATALOG[c].caps, NULL, NULL, NULL);
			continue;
		}
		for (int h = 0; h < nh; h++) {
			if (want_machine && strcmp(machine, host[h].name))
				continue;
			/* The rounds a machine has: one per GPU on a laptop, one per
			 * kernel driver on a KMS machine, and one otherwise. */
			const bool per = CATALOG[c].kind == EK_KMS_BARE || win;
			const int  nr  = per && host[h].ndevice ? host[h].ndevice : 1;
			for (int d = 0; d < nr; d++) {
				const char *dev = per && host[h].ndevice
									  ? host[h].device[d]
									  : "";
				if (want_device && strcmp(device, dev))
					continue;
				have = add(out, max, have, CATALOG[c].name,
						   CATALOG[c].tree, CATALOG[c].backend,
						   CATALOG[c].renderer, CATALOG[c].kind,
						   CATALOG[c].caps, host[h].name, dev,
						   host[h].dest);
			}
		}
	}
	if (!known) {
		fprintf(stderr, "stress: no environment is called %s\n", spec);
		return -1;
	}
	if (!have && (want_machine || want_device)) {
		fprintf(stderr, "stress: %s names a machine or a device its host "
						"list does not have\n",
				spec);
		return -1;
	}
	return have;
}

/* ---- small readers ------------------------------------------------------- */

const char *env_name(const Env *e) { return e->name; }
const char *env_skip(const Env *e) { return e->skip; }
bool env_start_failed(const Env *e) { return e->start_failed; }

/* 0 auto, 1 on, 2 off. */
static int g_validation;

bool env_validation(const char *mode)
{
	if (!strcmp(mode, "auto"))
		g_validation = 0;
	else if (!strcmp(mode, "on"))
		g_validation = 1;
	else if (!strcmp(mode, "off"))
		g_validation = 2;
	else
		return false;
	return true;
}

/* Whether this variant's program has the layer in front: a checker round is
 * a claim about correctness, and the layer is the half of it the sanitizers
 * cannot see, so it is in front of every one unless declined. */
static bool validates(const char *variant)
{
	if (g_validation)
		return g_validation == 1;
	return !strcmp(variant, "asan") || !strcmp(variant, "tsan") ||
		   !strcmp(variant, "gc");
}

bool env_validates(const char *variant) { return validates(variant); }

bool        env_has(const Env *e, unsigned cap) { return (e->caps & cap) != 0; }
bool        env_local(const Env *e) { return !e->machine; }
Port       *env_port(Env *e) { return &e->port; }

static double mono(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void nap(double s)
{
	struct timespec ts;
	ts.tv_sec  = (time_t)s;
	ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
	nanosleep(&ts, NULL);
}

static bool self_dir(char *out, size_t n)
{
	char          self[1024];
	const ssize_t sl = readlink("/proc/self/exe", self, sizeof self - 1);
	if (sl <= 0)
		return false;
	self[sl]    = '\0';
	char *slash = strrchr(self, '/');
	if (!slash)
		return false;
	*slash = '\0';
	snprintf(out, n, "%.*s", (int)(n - 1), self);
	return true;
}

/* The port at `path`, initialized: the stress round's one way into a
 * window, as round's is. */
static bool port_join(Port *p, const char *path, const char *who)
{
	p->rfd = p->wfd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (p->rfd < 0)
		return false;
	/* Not inherited by the portal or by the library's round: the server
	 * serves one client, and a child holding this end open would keep the
	 * first client's session alive after this one let go. */
	(void)fcntl(p->rfd, F_SETFD, FD_CLOEXEC);
	struct sockaddr_un a;
	memset(&a, 0, sizeof a);
	a.sun_family = AF_UNIX;
	const size_t n = strlen(path);
	if (n >= sizeof a.sun_path) {
		close(p->rfd);
		return false;
	}
	memcpy(a.sun_path, path, n + 1);
	if (connect(p->wfd, (struct sockaddr *)&a, sizeof a) != 0) {
		close(p->rfd);
		return false;
	}
	char init[256];
	snprintf(init, sizeof init,
			 "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},"
			 "\"clientInfo\":{\"name\":\"%s\",\"version\":\"1\"}}",
			 who);
	if (!rpc(p, "initialize", init, NULL)) {
		close(p->rfd);
		close(p->wfd);
		return false;
	}
	return true;
}

/* ---- starting ------------------------------------------------------------ */

static char **environ_of(void);

static bool state_json_of(Env *e, Str *out);

static bool target_monitor(Env *e, Mon *out);

/* A status as a round reads one: the exit code, or 128 and the signal. */
static int status_rc(int status)
{
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1;
}

static bool alive_prog(const Prog *pr)
{
	if (pr->pid <= 0)
		return false;
	if (pr->ended)
		return false;
	int status = 0;
	const pid_t r = waitpid(pr->pid, &status, WNOHANG);
	/* The status is kept where it was reaped: asked for here and thrown
	 * away, a program that exited on a sanitizer's report could never be
	 * told from one that ended as it was asked to (env_end()). The record
	 * is the environment's own, const only to the question. */
	if (r == pr->pid) {
		Prog *w  = (Prog *)pr;
		w->ended = true;
		w->rc    = status_rc(status);
	}
	/* Already reaped -- by an earlier check of this same question -- is
	 * not alive either. */
	return r != pr->pid && !(r < 0 && errno == ECHILD);
}

static void kill_prog(Prog *pr)
{
	if (pr->pid <= 0 || pr->ended)
		return;
	int status = 0;
	if (waitpid(pr->pid, &status, WNOHANG) != pr->pid) {
		kill(pr->pid, SIGTERM);
		for (int i = 0; i < 100; i++) {
			if (waitpid(pr->pid, &status, WNOHANG) == pr->pid)
				return;
			nap(0.02);
		}
		kill(pr->pid, SIGKILL);
		waitpid(pr->pid, &status, 0);
	}
}

static void port_drop(Port *p)
{
	/* A bridge's process, which port_spawn() made: ended and reaped. */
	if (p->cmd > 0) {
		kill(p->cmd, SIGTERM);
		waitpid(p->cmd, NULL, 0);
	}
	if (p->rfd > 0)
		close(p->rfd);
	if (p->wfd > 0 && p->wfd != p->rfd)
		close(p->wfd);
	str_free(&p->text);
	str_free(&p->image);
	str_free(&p->buf);
	memset(p, 0, sizeof *p);
}

/* ---- the machine's own input, held away from it --------------------------
 *
 * A round types and clicks into a desktop, and
 * a hand on the same machine -- a key, a nudge of the mouse, a palm on the
 * touchpad -- lands in the middle of it. The device grabs are the helper's
 * (tools/drive/input-hold, run as root by ssh); this is who starts it,
 * where, and what the chord means. */

/* Whether rounds hold input at all: FNL_DRIVE_HOLD=0 says not. */
static bool hold_wanted(void)
{
	const char *v = getenv("FNL_DRIVE_HOLD");
	return !(v && (!strcmp(v, "0") || !*v));
}

/* The key this desk's root ssh takes:
 * FNL_DRIVE_ROOT_KEY, or the path the state directory's root-key names
 * beside the machines' lists. False leaves ssh to the agent's own key. */
static bool root_key(char *out, size_t n)
{
	const char *v = getenv("FNL_DRIVE_ROOT_KEY");
	if (v && *v) {
		snprintf(out, n, "%.500s", v);
		return true;
	}
	const char *state = getenv("XDG_STATE_HOME");
	const char *home  = getenv("HOME");
	char        file[600];
	if (state && *state)
		snprintf(file, sizeof file, "%.200s/fenestal/root-key", state);
	else if (home)
		snprintf(file, sizeof file, "%.200s/.local/state/fenestal/root-key",
				 home);
	else
		return false;
	FILE *f = fopen(file, "r");
	if (!f)
		return false;
	char  line[600] = "";
	char *got       = fgets(line, sizeof line, f);
	fclose(f);
	if (!got)
		return false;
	size_t l = strlen(line);
	while (l && (line[l - 1] == '\n' || line[l - 1] == '\r' ||
				 line[l - 1] == ' ' || line[l - 1] == '\t'))
		line[--l] = '\0';
	if (!line[0])
		return false;
	/* A leading ~ is the account's home. */
	if (line[0] == '~' && line[1] == '/' && home)
		snprintf(out, n, "%.200s/%.290s", home, line + 2);
	else
		snprintf(out, n, "%.500s", line);
	return true;
}

/* The helper started, its first line read: `held N: ...` once the grabs
 * are taken, anything else a hold that did not happen, which a round says
 * and goes on without. `where` names the machine in the round's lines. */
static void hold_spawn(Env *e, char *const argv[], const char *where)
{
	e->hold_pid = 0;
	e->hold_in = e->hold_out = -1;
	int to[2], back[2];
	/* Each pipe's two ends are its own to close: a pipe() that fails
	 * leaves neither, and asking an array element whether it is open is
	 * a test the analyser cannot settle. */
	if (pipe(to) != 0) {
		printf("  input not held on %s: no pipe\n", where);
		return;
	}
	if (pipe(back) != 0) {
		close(to[0]);
		close(to[1]);
		printf("  input not held on %s: no pipe\n", where);
		return;
	}
	const pid_t pid = fork();
	if (pid < 0) {
		for (int i = 0; i < 2; i++) {
			close(to[i]);
			close(back[i]);
		}
		printf("  input not held on %s: no process\n", where);
		return;
	}
	if (pid == 0) {
		dup2(to[0], 0);
		dup2(back[1], 1);
		dup2(back[1], 2);
		close(to[0]);
		close(to[1]);
		close(back[0]);
		close(back[1]);
		execvp(argv[0], argv);
		_exit(127);
	}
	close(to[0]);
	close(back[1]);
	/* This process's alone, as the port's descriptor is: inherited, the
	 * helper's stdin stays open in every program started after it, so
	 * closing it here ends nothing -- hold_end() waits its whole bound
	 * each round, and a harness that died leaves the machine's input held
	 * by the program it started. */
	(void)fcntl(to[1], F_SETFD, FD_CLOEXEC);
	(void)fcntl(back[0], F_SETFD, FD_CLOEXEC);
	char   line[512] = "";
	size_t got       = 0;
	const double end = mono() + 15.0;
	while (mono() < end && got + 1 < sizeof line) {
		struct pollfd p = { back[0], POLLIN, 0 };
		if (poll(&p, 1, 100) <= 0)
			continue;
		char c;
		const ssize_t k = read(back[0], &c, 1);
		if (k <= 0)
			break;
		if (c == '\n')
			break;
		line[got++] = c;
	}
	line[got] = '\0';
	int held  = 0;
	if (!strncmp(line, "held ", 5))
		held = atoi(line + 5);
	/* "held 0:" is nothing grabbed -- no keyboard or mouse the account may
	 * open -- which is not the hold this round means to take. */
	if (held <= 0) {
		printf("  input not held on %s: %s\n", where,
			   line[0] ? line : "no answer");
		close(to[1]);
		close(back[0]);
		kill(pid, SIGTERM);
		waitpid(pid, NULL, 0);
		return;
	}
	printf("  input held on %s (%s) -- Ctrl+Alt+Escape gives it back\n",
		   where, line);
	fflush(stdout);
	e->hold_pid = (long)pid;
	e->hold_in  = to[1];
	e->hold_out = back[0];
}

/* `ssh` and its options for `dest` (ssh_opts()) as the first words of an
 * argv, cut out of `buf`, which must outlive the exec: their count. */
static int ssh_argv(char *buf, size_t n, const char *dest, char **argv,
					int max)
{
	snprintf(buf, n, "ssh %s", ssh_opts(dest));
	return words(buf, argv, max);
}

/* This desk's own devices, held as root by ssh: the compositor reads them
 * directly, and the hands the round uses enter through the portal, so the
 * grab never catches the round's own input. */
static void hold_begin_local(Env *e)
{
	if (!hold_wanted())
		return;
	char own[1024], key[600], helper[1200];
	if (!self_dir(own, sizeof own))
		return;
	snprintf(helper, sizeof helper, "%.1100s/input-hold", own);
	if (access(helper, X_OK) != 0)
		return; /* a tree from before this tool: no hold, and no word */
	static char keyarg[600];
	char       *argv[12];
	int         n = 0;
	argv[n++] = (char *)"ssh";
	if (root_key(key, sizeof key)) {
		snprintf(keyarg, sizeof keyarg, "%s", key);
		argv[n++] = (char *)"-i";
		argv[n++] = keyarg;
		argv[n++] = (char *)"-o";
		argv[n++] = (char *)"IdentitiesOnly=yes";
	}
	argv[n++] = (char *)"-o";
	argv[n++] = (char *)"BatchMode=yes";
	argv[n++] = (char *)"root@localhost";
	argv[n++] = helper;
	argv[n++] = (char *)"serve";
	argv[n++] = (char *)"1800";
	argv[n]   = NULL;
	hold_spawn(e, argv, "this desk");
}

/* A bare machine's, held as root there: its compositor or KMS backend
 * reads evdev itself, and the round's hands are uinput's virtual devices,
 * which the helper leaves alone. */
static void hold_begin_bare(Env *e, const char *dest, const char *dir)
{
	if (!hold_wanted())
		return;
	char rootd[320], helper[1300], where[300];
	bare_root(dest, rootd, sizeof rootd);
	snprintf(helper, sizeof helper, "%.1100s/input-hold", dir);
	snprintf(where, sizeof where, "%.200s", e->machine ? e->machine : dest);
	char  opts[600];
	char *argv[32];
	int   n   = ssh_argv(opts, sizeof opts, rootd, argv, 24);
	argv[n++] = rootd;
	argv[n++] = helper;
	argv[n++] = (char *)"serve";
	argv[n++] = (char *)"1800";
	argv[n]   = NULL;
	(void)n;
	hold_spawn(e, argv, where);
}

/* A laptop's or the Mac's, asked of the agent, whose hooks and event tap
 * drop what is not its own: `hold`, `held` (1 still holding, 2 given back
 * by hand) and `release`. */
static void hold_begin_agent(Env *e)
{
	if (!hold_wanted() || !e->agent)
		return;
	const char *where = e->machine ? e->machine : "the machine";
	if (!agent_ask(e->agent, NULL, 0, "hold")) {
		printf("  input not held on %s: the agent would not\n", where);
		return;
	}
	e->hold_agent = true;
	printf("  input held on %s -- Ctrl+Alt+Escape (Control+Option+Escape "
		   "on a Mac) gives it back\n",
		   where);
	fflush(stdout);
}

static void hold_end(Env *e)
{
	if (e->hold_agent) {
		e->hold_agent = false;
		/* Each asked alone: an agent that cannot say how the hold ended
		 * may still be holding, and is asked to let go regardless. */
		char said[128];
		if (agent_ask(e->agent, said, sizeof said, "held") &&
			!strncmp(said, "ok 2", 4))
			e->hold_by_hand = true;
		(void)agent_ask(e->agent, NULL, 0, "release");
	}
	if (e->hold_pid <= 0)
		return;
	/* stdin's end is the release: the helper says why and exits, 3 for
	 * the chord. */
	close(e->hold_in);
	e->hold_in = -1;
	const pid_t pid = (pid_t)e->hold_pid;
	int         st  = 0;
	bool        reaped = false;
	const double end   = mono() + 10.0;
	while (mono() < end) {
		if (waitpid(pid, &st, WNOHANG) == pid) {
			reaped = true;
			break;
		}
		nap(0.02);
	}
	if (!reaped) {
		kill(pid, SIGKILL);
		waitpid(pid, &st, 0);
	}
	if (WIFEXITED(st) && WEXITSTATUS(st) == 3)
		e->hold_by_hand = true;
	close(e->hold_out);
	e->hold_out = -1;
	e->hold_pid = 0;
}

bool env_held_by_hand(const Env *e)
{
	return e->hold_by_hand;
}

void env_stop(Env *e)
{
	if (!e)
		return;
	hold_end(e);
	if (e->agent) {
		/* A Mac's program is ssh's, so it is ended here before the agent
		 * goes; a Windows one the agent stops when it is told to quit. */
		if ((e->kind == EK_MACOS_METAL || e->kind == EK_MACOS_VULKAN) &&
			e->remote_pid > 0) {
			char cmd[96];
			snprintf(cmd, sizeof cmd, "kill %ld 2>/dev/null", e->remote_pid);
			Str o  = { 0 };
			int rc = -1;
			agent_ssh(e->agent, cmd, &o, &rc);
			str_free(&o);
		}
		agent_close(e->agent);
		e->agent = NULL;
		if (e->relay > 0) {
			int st = 0;
			waitpid(e->relay, &st, 0);
			e->relay = 0;
		}
		if (e->port.rfd > 0)
			port_drop(&e->port);
		e->started    = false;
		e->remote_pid = 0;
		return;
	}
	if (e->hands) {
		hands_close(e->hands);
		e->hands = NULL;
	}
	if (e->x11) {
		x11q_close(e->x11);
		e->x11 = NULL;
	}
	if (e->x11_fwd > 0) {
		kill(e->x11_fwd, SIGTERM);
		waitpid(e->x11_fwd, NULL, 0);
		e->x11_fwd = 0;
	}
	if (e->port.rfd > 0)
		port_drop(&e->port);
	if (e->remote && e->remote_pid > 0) {
		char cmd[64];
		snprintf(cmd, sizeof cmd, "kill %ld 2>/dev/null", e->remote_pid);
		char *out = NULL;
		int   rc  = -1;
		bare_sh(e->dest, cmd, &out, &rc);
		free(out);
		/* Gone before the GPU moves back below: the move unbinds a driver
		 * whose device node the program may still hold. */
		const double end = mono() + 5.0;
		while (e->driver_back[0] && mono() < end &&
			   !remote_gone(e->dest, e->remote_pid))
			nap(0.2);
		e->remote_pid = 0;
	} else if (e->prog.pid > 0) {
		/* By the process and not by `started`, which a start sets last:
		 * one that failed after the program was up -- no portal session,
		 * no window -- would leave it on the desk. Forgotten once it is
		 * gone, so a second stop signals nobody. */
		kill_prog(&e->prog);
		e->prog.pid = 0;
	}
	if (e->blink_owed) {
		(void)bare_console_blink(e->machine, false);
		e->blink_owed = false;
	}
	/* The GPU back on the kernel driver it had before a KMS round named
	 * another (bare_start()): the next round there, an Xorg or a weston one
	 * that takes the driver as it finds it, is then on the boot entry's, as
	 * it would have been with no driver round before it. */
	if (e->driver_back[0]) {
		if (!bare_driver_move(e->machine, e->driver_back))
			printf("  the GPU did not go back to %s on %s\n", e->driver_back,
				   e->machine);
		e->driver_back[0] = '\0';
	}
	e->started = false;
}

/* Let go of the port, so another client can have it: the server serves one
 * at a time, and the library's round is that other client. */
void env_port_close(Env *e)
{
	if (e->port.rfd > 0)
		port_drop(&e->port);
}

bool env_alive(const Env *e)
{
	if (!e->started)
		return false;
	if (e->agent) {
		if (agent_alive(e->agent))
			return true;
		/* The agent's own `alive` is about the window it found, and can
		 * refuse the process it names; a port that still answers is a
		 * program that is still there. */
		Str s = { 0 };
		const bool up = state_json_of((Env *)e, &s) && s.n > 0;
		str_free(&s);
		return up;
	}
	if (e->remote)
		return e->remote_pid > 0 && !remote_gone(e->dest, e->remote_pid);
	return alive_prog(&e->prog);
}

/* A machine's program's exit status, as the shell that started it wrote it
 * beside its log (launch_tail()): asked for a few seconds, since that shell
 * writes it just after the program has gone. Over the agent's connection on
 * the Mac, over ssh on a bare machine; none for a Windows program. */
static bool remote_exit(Env *e, int *rc)
{
	if (!e->remote_log[0])
		return false;
	char q[600];
	snprintf(q, sizeof q, "cat '%.500s.exit' 2>/dev/null", e->remote_log);
	const double end = mono() + 3.0;
	for (;;) {
		Str  o    = { 0 };
		char *raw = NULL;
		int  st   = -1;
		bool asked;
		if (e->agent) {
			asked = agent_ssh(e->agent, q, &o, &st);
			raw   = o.p;
		} else {
			asked = bare_sh(e->dest, q, &raw, &st);
		}
		char *stop = NULL;
		const long v = raw ? strtol(raw, &stop, 10) : 0;
		const bool got = asked && st == 0 && raw && stop != raw;
		free(raw);
		if (got) {
			*rc = (int)v;
			return true;
		}
		if (!asked || mono() > end)
			return false;
		nap(0.2);
	}
}

/* A Windows program's relay reaped where it has ended, waited for up to
 * `wait_s`: its exit status is the program's, carried home after its last
 * byte (agent_run()), and 125 where none came. True where the code is
 * known, in e->relay_rc. */
static bool relay_reap(Env *e, double wait_s)
{
	if (e->relay > 0) {
		int          st     = 0;
		bool         reaped = false;
		const double end    = mono() + wait_s;
		for (;;) {
			reaped = waitpid(e->relay, &st, WNOHANG) == e->relay;
			if (reaped || mono() >= end)
				break;
			nap(0.05);
		}
		if (!reaped)
			return false;
		e->relay    = 0;
		e->relay_rc = WIFEXITED(st) && WEXITSTATUS(st) != 125
						  ? WEXITSTATUS(st)
						  : -1;
	}
	return e->relay_rc >= 0;
}

bool env_exit_status(const Env *e, int *rc)
{
	if (!e->started)
		return false;
	if (e->remote)
		return remote_exit((Env *)e, rc);
	const bool mac = e->kind == EK_MACOS_METAL || e->kind == EK_MACOS_VULKAN;
	/* A Windows program that ended by itself: its relay has, too. */
	if (e->agent && !mac && relay_reap((Env *)e, 0.0)) {
		*rc = e->relay_rc;
		return true;
	}
	if (e->agent || !e->prog.ended)
		return false;
	*rc = e->prog.rc;
	return true;
}

static int state_read_pairs(const char *json, const char *key, double *v,
							int n)
{
	char pat[64];
	snprintf(pat, sizeof pat, "\"%s\":[", key);
	const char *at = json ? strstr(json, pat) : NULL;
	if (!at)
		return 0;
	int got = 0;
	at += strlen(pat);
	for (int i = 0; i < n && *at; i++) {
		char *end = NULL;
		v[i]     = strtod(at, &end);
		if (end == at)
			break;
		got++;
		at = end;
		if (*at == ',')
			at++;
	}
	return got;
}

static bool state_json_of(Env *e, Str *out)
{
	const char *t = mcp_call(&e->port, "state", "{\"live\":false}");
	if (!t)
		return false;
	str_adds(out, t);
	return true;
}

/* The scale the library draws at, and XWayland's own: portal points per
 * window point is the first over the second. */
static double xwayland_scale(void)
{
	static double cached;
	if (cached > 0)
		return cached;
	cached = 1.0;
	Str  o = { 0 };
	int  st = -1;
	if (sh_run("xrdb -query 2>/dev/null", &o, &st) && o.p) {
		const char *p = strstr(o.p, "Xft.dpi:");
		if (p) {
			const int dpi = atoi(p + strlen("Xft.dpi:"));
			if (dpi > 96)
				cached = (double)dpi / 96.0;
		}
	}
	str_free(&o);
	return cached;
}


/* The program an environment starts, and its words: the testbed with
 * --frame-times unless a sweep named another (env.h). */
static const char *program_of(const Env *e)
{
	return e->program && *e->program ? e->program : "fenestal-testbed";
}

static const char *pargs_of(const Env *e)
{
	return e->pargs ? e->pargs : "--frame-times";
}

/* `s` as one word of the shell's, quoted whole; an empty word where it does not
 * fit, which fails where it is used rather than running another command. An
 * ssh destination is the account's and the machine's names, from a file. */
static void sh_word(char *out, size_t n, const char *s)
{
	size_t need = 3;
	for (const char *p = s; *p; p++)
		need += *p == '\'' ? 4 : 1;
	size_t at = 0;
	if (need > n) {
		snprintf(out, n, "''");
		return;
	}
	out[at++] = '\'';
	for (; *s; s++)
		if (*s == '\'') {
			memcpy(out + at, "'\\''", 4);
			at += 4;
		} else {
			out[at++] = *s;
		}
	out[at++] = '\'';
	out[at]   = '\0';
}

/* The most words a program is handed from one string, its arguments or its
 * environment's. */
#define WORDS_MAX 64

/* `words` cut at spaces into the caller's store, each one's string in it. */
static int split_words(const char *words, char store[][256], char **out,
					   int max)
{
	int n = 0;
	const char *p = words;
	while (p && *p) {
		while (*p == ' ')
			p++;
		if (!*p)
			break;
		size_t l = strcspn(p, " ");
		/* Said, never cut short in silence: a word cut is another word, and
		 * one left out another program. */
		if (n == max || l > 255) {
			fprintf(stderr, "env: the program's words are cut at %s: %d "
							"words of 255 bytes at most\n", p, max);
			if (n == max)
				break;
			l = 255;
		}
		memcpy(store[n], p, l);
		store[n][l] = '\0';
		out[n]      = store[n];
		n++;
		p += strcspn(p, " ");
	}
	return n;
}

/* Whether `word`'s key -- what is before its '=' -- is one of the
 * KEY=VALUE words of `penv`. */
static bool penv_has(const char *penv, const char *word)
{
	const size_t k = strcspn(word, "=");
	if (!penv || !word[k] || word[k] != '=')
		return false;
	const char *p = penv;
	while (*p) {
		while (*p == ' ')
			p++;
		if (!*p)
			break;
		const size_t l = strcspn(p, " =");
		if (l == k && !strncmp(p, word, k))
			return true;
		p += strcspn(p, " ");
	}
	return false;
}

static void bare_checker_env(const char *dest, const char *variant,
							 const char *dir, const char *prog,
							 const char *moves, char *out, size_t n);

/* bare_checker_env()'s answer -- `NAME='value'` words, a space between --
 * as an environment's entries, each value's quotes taken off: what a program
 * started here by execve() is handed where the shell there reads the words.
 * The values are paths and options, with no space in them. */
#define PINS_MAX 4
static int pins_split(const char *pins, char out[][1200], int max)
{
	int n = 0;
	for (const char *p = pins; *p && n < max;) {
		while (*p == ' ')
			p++;
		size_t l = 0;
		while (*p && *p != ' ') {
			if (*p != '\'' && l + 1 < sizeof out[0])
				out[n][l++] = *p;
			p++;
		}
		out[n][l] = '\0';
		if (l && strchr(out[n], '='))
			n++;
	}
	return n;
}

static bool start_local(Env *e, const char *variant)
{
	char own[1000], root[1024];
	if (!self_dir(own, sizeof own))
		return false;
	snprintf(root, sizeof root, "%.1000s" TREE_UP, own);
	snprintf(e->exe, sizeof e->exe, "%.900s/build/%.*s/%.80s/%.32s/%.64s",
			 root, TREE_PATH(e->tree), variant, program_of(e));
	if (access(e->exe, X_OK) != 0) {
		snprintf(e->skip, sizeof e->skip,
				 "no %.64s -- ./build.sh %.80s %.32s", program_of(e), e->tree,
				 variant);
		return false;
	}
	/* A window a former run left is not this round's. */
	{
		Str  o = { 0 };
		int  st = -1;
		/* By the fifteen characters Linux keeps of a name, which the
		 * whole one never matches there, and this account's alone. */
		sh_run("pkill -u \"$(id -u)\" -x fenestal-testbe 2>/dev/null; "
			   "pkill -u \"$(id -u)\" -x fenestal-dev 2>/dev/null",
			   &o, &st);
		str_free(&o);
	}
	/* The environment: the port on, the backend and renderer named, the
	 * echo on and the ranking off, and a checker's own lists -- round's
	 * words, because this program is started here and not by round. */
	static char env_mcp[]     = "FNL_MCP=1";
	static char env_echo[]    = "FNL_ECHO_EVENTS=1";
	static char env_rank[]    = "FNL_GPU_RANK=off";
	static char env_val[]     = "FNL_VK_VALIDATION=1";
	static char env_vsync[]   = "VK_LAYER_VALIDATE_SYNC=1";
	static char env_vbest[]   = "VK_LAYER_VALIDATE_BEST_PRACTICES=1";
	static char env_backend[128], env_renderer[128], env_tsan[1100],
		env_lsan[1100];
	snprintf(env_backend, sizeof env_backend, "FNL_BACKEND=%.60s",
			 e->backend);
	snprintf(env_renderer, sizeof env_renderer, "FNL_RENDERER=%.60s",
			 e->renderer);
	/* tsan-lavapipe.supp beside tsan.supp, as a bare machine's round reads
	 * them: llvmpipe is this desk's second device, and a round that moves
	 * the window there meets what lavapipe's threads do. */
	char tsan_supp[1200];
	bare_tsan_supp(root, tsan_supp, sizeof tsan_supp);
	snprintf(env_tsan, sizeof env_tsan, "TSAN_OPTIONS=suppressions=%.1060s",
			 tsan_supp);
	snprintf(env_lsan, sizeof env_lsan,
			 "LSAN_OPTIONS=suppressions=%s/lsan.supp", root);
	/* The drivers a checker's round meets kept loaded, by the script a bare
	 * machine's round asks (bare_checker_env()): lavapipe and this desk's
	 * GPU's driver under asan, Mesa's drivers and no threaded context under
	 * tsan. Said, as there. */
	static char pins[PINS_MAX][1200];
	int         npins = 0;
	if (!strcmp(variant, "tsan") || !strcmp(variant, "asan")) {
		char said[1800], tree[1000];
		snprintf(tree, sizeof tree, "%.900s/build/%.*s/%.40s/%.32s", root,
				 TREE_PATH(e->tree), variant);
		bare_checker_env(NULL, variant, tree, program_of(e), "", said,
						 sizeof said);
		npins = pins_split(said, pins, PINS_MAX);
		if (npins)
			printf("  %s\n", said);
		else
			printf("  no checker environment here: the program runs "
				   "without its drivers kept loaded\n");
		fflush(stdout);
	}
	static char *envp[512];
	int          ne = 0;
	for (char **v = environ_of(); *v && ne < 400; v++) {
		if (!strncmp(*v, "FNL_MCP=", 8) || !strncmp(*v, "FNL_BACKEND=", 12) ||
			!strncmp(*v, "FNL_RENDERER=", 13) ||
			!strncmp(*v, "FNL_GPU_RANK=", 13) ||
			!strncmp(*v, "FNL_ECHO_EVENTS=", 16) ||
			!strncmp(*v, "FNL_VK_VALIDATION=", 18) ||
			!strncmp(*v, "TSAN_OPTIONS=", 13) ||
			!strncmp(*v, "LSAN_OPTIONS=", 13))
			continue;
		/* A sweep's own word wins over what this desk has, and so does a
		 * checker's pin: its LD_PRELOAD puts the runtime first. */
		if (penv_has(e->penv, *v))
			continue;
		bool pinned = false;
		for (int k = 0; k < npins && !pinned; k++) {
			const size_t kl = strcspn(pins[k], "=");
			pinned = !strncmp(*v, pins[k], kl) && (*v)[kl] == '=';
		}
		if (pinned)
			continue;
		envp[ne++] = *v;
	}
	for (int k = 0; k < npins; k++)
		envp[ne++] = pins[k];
	envp[ne++] = env_mcp;
	envp[ne++] = env_echo;
	envp[ne++] = env_rank;
	if (*e->backend)
		envp[ne++] = env_backend;
	envp[ne++] = env_renderer;
	/* The library's instance alone (FNL_VK_VALIDATION), with the layer's
	 * sync and best-practices checks -- unless this desk's environment
	 * already says what they are, which the copy above brought. */
	if (validates(variant)) {
		envp[ne++] = env_val;
		if (!getenv("VK_LAYER_VALIDATE_SYNC"))
			envp[ne++] = env_vsync;
		if (!getenv("VK_LAYER_VALIDATE_BEST_PRACTICES"))
			envp[ne++] = env_vbest;
	}
	if (!strcmp(variant, "tsan"))
		envp[ne++] = env_tsan;
	if (!strcmp(variant, "asan"))
		envp[ne++] = env_lsan;
	if (e->penv) {
		static char pstore[WORDS_MAX][256];
		char       *pwords[WORDS_MAX];
		const int   pn = split_words(e->penv, pstore, pwords, WORDS_MAX);
		for (int i = 0; i < pn && ne < 500; i++)
			envp[ne++] = pwords[i];
	}
	envp[ne] = NULL;

	char dir[1100];
	snprintf(dir, sizeof dir, "%s/build/drive", root);
	mkdir(dir, S_IRWXU);
	snprintf(e->log_path, sizeof e->log_path, "%.600s/%.200s-%.24s.log",
			 dir, e->name, variant);
	/* The machine's own devices held before the program starts: a program
	 * that grabs keyboards itself --
	 * the KMS backend does, to keep keys off the console -- then finds the
	 * machine's own held and has the round's hands alone. */
	hold_begin_local(e);
	static char awords[WORDS_MAX][256];
	char       *argv[WORDS_MAX + 2];
	int         an = 0;
	argv[an++]     = e->exe;
	an += split_words(pargs_of(e), awords, argv + an, WORDS_MAX);
	argv[an] = NULL;
	prog_start(&e->prog, argv, envp, e->log_path);
	prog_sockets(&e->prog);
	if (!prog_wait_socket(&e->prog, 1, 30.0)) {
		snprintf(e->skip, sizeof e->skip, "no port for the program");
		return false;
	}
	snprintf(e->sock, sizeof e->sock, "%s", e->prog.sock);
	if (!port_join(&e->port, e->sock, "stress")) {
		snprintf(e->skip, sizeof e->skip, "the port answered no initialize");
		return false;
	}
	if (e->need_hands && e->kind == EK_X11 && e->win == 0) {
		e->x11 = x11q_open();
		if (e->x11)
			e->win = x11q_find(e->x11, (long)e->prog.pid, "Fenestal",
							   25.0, 0);
		if (!e->win) {
			snprintf(e->skip, sizeof e->skip, "no window appeared");
			return false;
		}
	}
	/* The hands: the compositor's, with the grant the state directory
	 * keeps. No grant is a skipped environment, not a failed one. A
	 * sweep asks nothing of the window and takes none. */
	if (e->need_hands) {
		char portal[1200];
		snprintf(portal, sizeof portal, "%s/portal", own);
		e->hands = hands_portal(portal);
		if (!e->hands) {
			snprintf(e->skip, sizeof e->skip,
					 "no portal session -- portal --consent, once");
			return false;
		}
	}
	Str st = { 0 };
	double v[6];
	if (state_json_of(e, &st)) {
		const char *json = st.p ? st.p : "";
		double      scale120 = json_num_at(json, "scale120", 120);
		e->gain              = e->kind == EK_X11
								   ? (scale120 / 120.0) / xwayland_scale()
								   : 1.0;
		(void)v;
	}
	str_free(&st);
	/* A window a manager placed across two monitors is read and pictured
	 * at a place that means nothing: a round one monitor. */
	if (e->x11 && e->win) {
		Mon      t;
		int      x = 0, y = 0;
		unsigned w = 0, h = 0;
		if (target_monitor(e, &t) && env_rect(e, &x, &y, &w, &h)) {
			const int cx = x + (int)w / 2, cy = y + (int)h / 2;
			const bool in = cx >= t.x && cx < t.x + (int)t.w &&
							cy >= t.y && cy < t.y + (int)t.h;
			if (!in) {
				int nx = t.x + ((int)t.w - (int)w) / 2;
				int ny = t.y + ((int)t.h - (int)h) / 2;
				if (nx < 0)
					nx = 0;
				if (ny < 0)
					ny = 0;
				x11q_move(e->x11, e->win, nx, ny);
				nap(0.2);
			}
		}
	}
	if (e->x11)
		x11q_focus_settled(e->x11, e->win, 4.0);
	e->started = true;
	return true;
}

/* ---- the bare machines --------------------------------------------------- */

static bool sh_ok(const char *dest, const char *script)
{
	char *out = NULL;
	int   rc  = -1;
	const bool ran = bare_sh(dest, script, &out, &rc);
	free(out);
	return ran && rc == 0;
}

/* What another machine is asked while a program's port is waited for: whether
 * the socket is there, and whether the program still is -- one that ended
 * opens none, however long the wait. port_answer() is 1, -1, or 0 for not
 * yet. */
static void port_question(char *q, size_t n, const char *sock, long pid)
{
	snprintf(q, n,
			 "if test -S %.600s; then echo up; "
			 "elif kill -0 %ld 2>/dev/null; then echo wait; "
			 "else echo gone; fi",
			 sock, pid);
}

static int port_answer(const char *said)
{
	return !said ? 0 : strstr(said, "up") ? 1 : strstr(said, "gone") ? -1 : 0;
}

/* A console login there that is not the round's own:
 * a tty login's idle time under the limit is a hand on
 * the machine, and a skipped round. */
static bool bare_busy(const char *dest, char *why, size_t n)
{
	const char *v     = getenv("FNL_DRIVE_BARE_BUSY");
	const double limit = v && *v ? atof(v) : 120.0;
	if (limit <= 0)
		return false;
	char *out = NULL;
	int   rc  = -1;
	if (!bare_sh(dest, "who -u 2>/dev/null", &out, &rc) || rc != 0) {
		free(out);
		return false; /* cannot tell is not a hand */
	}
	bool busy = false;
	if (out) {
		char *copy = strdup(out);
		char *save = NULL;
		for (char *line = strtok_r(copy, "\n", &save); line && !busy;
			 line = strtok_r(NULL, "\n", &save)) {
			/* `user tty <login> <idle> ...`, where the login is a date and
			 * a time -- one word or two for the date, by the system and its
			 * locale -- so the idle is the word after the first HH:MM. */
			char  w[8][64];
			int   nw = 0;
			char *wsave = NULL;
			for (char *tok = strtok_r(line, " \t", &wsave); tok && nw < 8;
				 tok = strtok_r(NULL, " \t", &wsave))
				snprintf(w[nw++], sizeof w[0], "%s", tok);
			if (nw < 2 || strncmp(w[1], "tty", 3))
				continue;
			/* The harness's own sessions, Xorg's and weston's, are on its
			 * VT: input there is a round's, not a hand's. */
			const int vt = (int)strtol(w[1] + 3 + (w[1][3] == 'v'), NULL, 10) +
						   (w[1][3] == 'v');
			if (vt == BARE_VT)
				continue;
			const char *idle = NULL;
			for (int k = 2; k + 1 < nw && !idle; k++) {
				int hh, mm;
				char rest;
				if (sscanf(w[k], "%d:%d%c", &hh, &mm, &rest) == 2)
					idle = w[k + 1];
			}
			const char *user = w[0], *tty = w[1];
			double secs = -1;
			int    h = 0, m = 0;
			if (!idle)
				secs = 0; /* a line not read is taken for a hand */
			else if (!strcmp(idle, "."))
				secs = 0;
			else if (sscanf(idle, "%d:%d", &h, &m) == 2)
				secs = h * 3600.0 + m * 60.0;
			else if (!strcmp(idle, "old"))
				secs = limit + 1;
			else if (sscanf(idle, "%d", &m) == 1)
				secs = m * 60.0;
			else
				secs = 0;
			if (secs >= 0 && secs < limit) {
				snprintf(why, n,
						 "%s is logged in on %s and idle %s -- "
						 "FNL_DRIVE_BARE_BUSY=0 to drive it anyway",
						 user, tty,
						 !idle               ? "for a time not read"
						 : !strcmp(idle, ".") ? "under a minute"
											  : idle);
				busy = true;
			}
		}
		free(copy);
	}
	free(out);
	return busy;
}

/* The directory the program's port is in, asked of the tree's own bridge
 * there: mcp.c's rule is in one place, and the round does not keep a
 * second copy of it. The environment is the program's own, `pre` where it
 * differs from the login shell's (Wayland's runtime) and the machine's and
 * the launcher's words after it. */
static bool bare_runtime(const char *dest, const char *dir, const char *pre,
						 const char *penv, const char *extra, char *out,
						 size_t n)
{
	char qd[1100];
	sh_word(qd, sizeof qd, dir);
	const char *pe = penv ? penv : "";
	const char *ex = extra ? extra : "";
	char cmd[4096];
	/* The bridge is a program of the tree too, and a checker tree's is
	 * instrumented: its runtime is staged beside it, as the program's is. */
	const int w = snprintf(cmd, sizeof cmd,
						   "cd %s; LD_LIBRARY_PATH=%s %s%s%s%s%s"
						   "./fenestal-mcp --dir",
						   qd, qd, pre ? pre : "", pe, *pe ? " " : "", ex,
						   *ex ? " " : "");
	if (w < 0 || (size_t)w >= sizeof cmd)
		return false;
	char *o  = NULL;
	int   rc = -1;
	if (!bare_sh(dest, cmd, &o, &rc) || rc != 0 || !o) {
		free(o);
		return false;
	}
	size_t l = strlen(o);
	while (l && (o[l - 1] == '\n' || o[l - 1] == '\r'))
		l--;
	snprintf(out, n, "%.*s", (int)l, o);
	free(o);
	return l > 0;
}

/* The bare machine's X server, reached over ssh: a
 * loopback port forwarded to its Unix socket, and a local cookie naming that
 * port -- the same display number the server's own cookie has, which is
 * what both libxcb and xauth then look up. */
static bool tcp_up(int port)
{
	const int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return false;
	struct sockaddr_in a;
	memset(&a, 0, sizeof a);
	a.sin_family      = AF_INET;
	a.sin_port        = htons((uint16_t)port);
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	const bool up = connect(fd, (struct sockaddr *)&a, sizeof a) == 0;
	close(fd);
	return up;
}

static bool x11_forward(Env *e, const char *dest)
{
	char remote_auth[1000];
	snprintf(remote_auth, sizeof remote_auth, "%s/fenestal-drive/xauth",
			 e->home);
	char script[1200];
	snprintf(script, sizeof script, "xauth -f '%.900s' list 2>/dev/null",
			 remote_auth);
	char *list = NULL;
	int   rc   = -1;
	if (!bare_sh(dest, script, &list, &rc) || rc != 0 || !list) {
		free(list);
		return false;
	}
	const char *m = strstr(list, "MIT-MAGIC-COOKIE-1");
	char        cookie[64] = "";
	if (m) {
		m += strlen("MIT-MAGIC-COOKIE-1");
		while (*m == ' ' || *m == '\t')
			m++;
		size_t cn = 0;
		while (cn < sizeof cookie - 1 && isxdigit((unsigned char)m[cn])) {
			cookie[cn] = m[cn];
			cn++;
		}
		cookie[cn] = '\0';
	}
	free(list);
	if (!cookie[0])
		return false;
	char own[1024];
	if (!self_dir(own, sizeof own))
		return false;
	snprintf(e->xauth, sizeof e->xauth,
			 "%.600s" TREE_UP "/build/drive/%.120s-xauth", own, e->name);
	remove(e->xauth);
	for (int dno = 10; dno < 100; dno++) {
		const int port = 6000 + dno;
		/* Another's listener would answer for ours below. */
		if (tcp_up(port))
			continue;
		/* A connection of its own, bounded and not shared: a forward made
		 * through the master would be the master's, and outlive the kill
		 * that is this one's end. */
		char opts[600];
		snprintf(opts, sizeof opts, "ssh %s", ssh_opts(NULL));
		const pid_t pid = fork();
		if (pid == 0) {
			char l[256];
			snprintf(l, sizeof l, "127.0.0.1:%d:/tmp/.X11-unix/X9", port);
			char     *argv[32];
			int       n = words(opts, argv, 24);
			argv[n++]   = (char *)"-N";
			argv[n++]   = (char *)"-o";
			argv[n++]   = (char *)"ExitOnForwardFailure=yes";
			argv[n++]   = (char *)"-L";
			argv[n++]   = l;
			argv[n++]   = (char *)dest;
			argv[n]     = NULL;
			execvp("ssh", argv);
			_exit(127);
		}
		if (pid < 0)
			return false;
		/* Up when it listens; a port that is taken ends ssh instead
		 * (ExitOnForwardFailure). */
		bool         up = false, over = false;
		const double by = mono() + 15.0;
		while (!up && !over && mono() < by) {
			nap(0.02);
			over = waitpid(pid, NULL, WNOHANG) == pid;
			up   = !over && tcp_up(port);
		}
		/* Taken between the look above and ssh's: another's answers now. */
		if (over && tcp_up(port))
			continue;
		if (!up) {
			/* The machine and not the port: another display would do no
			 * better, and wait as long. */
			if (!over) {
				kill(pid, SIGTERM);
				waitpid(pid, NULL, 0);
			}
			return false;
		}
		char cmd[1800];
		snprintf(cmd, sizeof cmd,
				 "xauth -q -f '%.900s' add 127.0.0.1:%d MIT-MAGIC-COOKIE-1 %s "
				 "2>/dev/null",
				 e->xauth, dno, cookie);
		if (system(cmd) != 0) {
			kill(pid, SIGTERM);
			waitpid(pid, NULL, 0);
			return false;
		}
		char disp[32];
		snprintf(disp, sizeof disp, "127.0.0.1:%d", dno);
		snprintf(e->display, sizeof e->display, "%.15s", disp);
		/* XCB reads the cookie through XAUTHORITY at connect, and not
		 * after. */
		const char *old = getenv("XAUTHORITY");
		char        keep[1000] = "";
		if (old)
			snprintf(keep, sizeof keep, "%s", old);
		setenv("XAUTHORITY", e->xauth, 1);
		e->x11 = x11q_open_at(disp);
		if (old)
			setenv("XAUTHORITY", keep, 1);
		else
			unsetenv("XAUTHORITY");
		if (e->x11) {
			e->x11_fwd = pid;
			return true;
		}
		kill(pid, SIGTERM);
		waitpid(pid, NULL, 0);
		return false;
	}
	return false;
}

/* What a checker's program is started with on a bare machine beside its
 * suppressions, asked of the machine in one script since the paths are its
 * own -- and of this desk, `dest` NULL, whose rounds meet lavapipe as well:
 *
 *   the sanitizer's runtime first in LD_PRELOAD, which AddressSanitizer
 *   insists on -- the copy sent, or the machine's by soname;
 *
 *   under asan the drivers a round meets, kept loaded: the loader unloads
 *   one at vkDestroyInstance, and what its globals still held is then a
 *   leak from an unknown module, which lsan.supp's module keys cannot
 *   match. Lavapipe; NVIDIA's ICD where its kernel driver is up, or
 *   libdbus and Mesa's EGL where the round is named for a kernel driver
 *   (kept loaded, NVIDIA's userspace would hold the device the round's move
 *   to the other driver takes away); V3DV, RADV and ANV where the
 *   machine has that GPU. The slow unwinder where NVIDIA's leaks are made
 *   inside libxcb, where the fast one stops short of the driver; and no
 *   leak looked for in a round named for NVIDIA's driver, whose blocks a
 *   move off it would leave in modules gone by the exit;
 *
 *   under tsan Mesa's drivers loaded before the program starts: GCC's
 *   sanitizers read the list of loaded libraries once, at the first frame
 *   they name, and a driver opened after that is <null> for the rest of
 *   the process, so an entry of tsan.supp keyed on one of its functions
 *   never matches. And no gallium threaded context, whose hand-over is a
 *   futex ThreadSanitizer does not see.
 *
 * `moves` is the kernel driver a KMS round is named for, which bare_start()
 * has moved the GPU to before this is asked, or "". Empty where the machine
 * did not answer or links no runtime: the round then runs as it did, and its
 * log check says what that costs. */
static void bare_checker_env(const char *dest, const char *variant,
							 const char *dir, const char *prog,
							 const char *moves, char *out, size_t n)
{
	out[0] = '\0';
	static const char SCRIPT[] =
		"v='%s'; d='%s'; p='%s'; mv='%s'\n"
		"ld=/usr/lib\n"
		"for c in /usr/lib/x86_64-linux-gnu /usr/lib/aarch64-linux-gnu "
		"/usr/lib /usr/local/lib; do\n"
		"  [ -e \"$c/libvulkan_lvp.so\" ] && { ld=$c; break; }\n"
		"done\n"
		"rt() {\n"
		"  s=$(LD_LIBRARY_PATH=\"$d\" ldd \"$d/$p\" 2>/dev/null | "
		"awk -v n=\"$1\" 'index($1, \"lib\" n \".so\") == 1 "
		"{ print $1; exit }')\n"
		"  [ -n \"$s\" ] || return 0\n"
		"  if [ -e \"$d/$s\" ]; then echo \"$d/$s\"; else echo \"$s\"; fi\n"
		"}\n"
		"has() { [ -e \"$1\" ] && pre=\"$pre:$1\"; return 0; }\n"
		"if [ \"$v\" = tsan ]; then\n"
		"  pre=$(rt tsan); [ -n \"$pre\" ] || exit 0\n"
		"  for f in \"$ld\"/libvulkan_*.so \"$ld\"/libgallium*.so "
		"\"$ld\"/libEGL_mesa.so.0; do has \"$f\"; done\n"
		"  echo \"GALLIUM_THREAD=0 LD_PRELOAD='$pre'\"\n"
		"else\n"
		"  pre=$(rt asan); [ -n \"$pre\" ] || exit 0\n"
		"  opts=\n"
		"  has \"$ld/libvulkan_lvp.so\"\n"
		"  if [ -n \"$mv\" ]; then\n"
		"    if [ -e \"$ld/libGLX_nvidia.so.0\" ]; then\n"
		"      [ -e \"$ld/libdbus-1.so.3\" ] && opts=fast_unwind_on_malloc=0\n"
		"      has \"$ld/libdbus-1.so.3\"; has \"$ld/libEGL_mesa.so.0\"\n"
		"    fi\n"
		"  elif [ -e /proc/driver/nvidia/version ] && "
		"[ -e \"$ld/libGLX_nvidia.so.0\" ]; then\n"
		"    has \"$ld/libGLX_nvidia.so.0\"; opts=fast_unwind_on_malloc=0\n"
		"  fi\n"
		"  has \"$ld/libvulkan_broadcom.so\"\n"
		"  grep -qs 0x1002 /sys/bus/pci/devices/*/vendor && "
		"has \"$ld/libvulkan_radeon.so\"\n"
		"  grep -qs 0x8086 /sys/bus/pci/devices/*/vendor && "
		"has \"$ld/libvulkan_intel.so\"\n"
		"  [ \"$mv\" = nvidia ] && opts=\"${opts:+$opts:}detect_leaks=0\"\n"
		"  echo \"LD_PRELOAD='$pre'${opts:+ ASAN_OPTIONS='$opts'}\"\n"
		"fi\n";
	char script[4096];
	const int len = snprintf(script, sizeof script, SCRIPT, variant, dir,
							 prog, moves);
	if (len < 0 || (size_t)len >= sizeof script)
		return;
	char *said = NULL;
	int   rc   = -1;
	bool  ran  = false;
	if (dest) {
		ran = bare_sh(dest, script, &said, &rc);
	} else {
		Str o = { 0 };
		ran   = sh_run(script, &o, &rc);
		said  = o.p;
	}
	if (ran && rc == 0 && said) {
		const size_t l = strcspn(said, "\r\n");
		if (l && l < n)
			snprintf(out, n, "%.*s", (int)l, said);
	}
	free(said);
}

/* This desk's variables a bare machine's program is handed, by how they
 * begin: a laptop's (FORWARD_WIN, below), Mesa's and llvmpipe's among them,
 * which draw there. */
static const char *const FORWARD_BARE[] = {
	"VK_", "FNL_GPU", "FNL_FAULT", "FNL_VK_", "MESA_", "LP_", NULL,
};
#define FORWARD_MAX 64
static int forwarded(const char *const *prefixes, const char **out, int max);

/* The variable a round on another machine reads its monitor from, as
 * FNL_DRIVE_OUTPUT is this desk's: FNL_DRIVE_BARE_OUTPUT for a bare
 * machine, FNL_DRIVE_NATIVE_OUTPUT for a laptop and FNL_DRIVE_MAC_OUTPUT
 * for a Mac. */
static const char *pin_var(const Env *e)
{
	if (e->kind == EK_X11_BARE || e->kind == EK_WAYLAND_BARE ||
		e->kind == EK_KMS_BARE)
		return "FNL_DRIVE_BARE_OUTPUT";
	if (e->kind == EK_MACOS_METAL || e->kind == EK_MACOS_VULKAN)
		return "FNL_DRIVE_MAC_OUTPUT";
	return "FNL_DRIVE_NATIVE_OUTPUT";
}

/* The output the variable names for this machine: an entry `machine=NAME`
 * for it, else a bare `NAME` for every machine, comma between entries --
 * one machine's connector names are not another's. False where none is
 * named, or the name is not one a JSON string carries as it stands. */
static bool pin_wanted(const Env *e, char *out, size_t n)
{
	const char *v = getenv(pin_var(e));
	if (!v || !*v)
		return false;
	const char  *m  = e->machine ? e->machine : "";
	const size_t ml = strlen(m);
	char         any[128] = "";
	bool         mine     = false;
	for (const char *p = v; *p && !mine;) {
		while (*p == ' ' || *p == ',')
			p++;
		const size_t l = strcspn(p, ",");
		size_t       t = l;
		while (t && p[t - 1] == ' ')
			t--;
		const char *eq = memchr(p, '=', t);
		if (!eq) {
			if (!any[0] && t)
				snprintf(any, sizeof any, "%.*s", (int)t, p);
		} else if ((size_t)(eq - p) == ml && !strncmp(p, m, ml)) {
			snprintf(out, n, "%.*s", (int)(t - ml - 1), eq + 1);
			mine = true;
		}
		p += l;
	}
	if (!mine) {
		if (!any[0])
			return false;
		snprintf(out, n, "%s", any);
	}
	for (const char *c = out; *c; c++)
		if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20)
			return false;
	return out[0] != '\0';
}

/* The window moved to the pinned output through the port -- the library's
 * own move, fnl_request_output(), which every place has where no window
 * manager is asked -- and waited for: a round on another machine is then
 * on one monitor of its naming, as one here is on FNL_DRIVE_OUTPUT's. A
 * window that will not go is a skipped environment, not a round measured
 * somewhere else. */
static bool pin_output(Env *e)
{
	char want[128];
	if (!pin_wanted(e, want, sizeof want))
		return true;
	char args[200];
	snprintf(args, sizeof args, "{\"output\":\"%s\"}", want);
	(void)mcp_call(&e->port, "window", args);
	const double end = mono() + 20.0;
	for (;;) {
		Str  s  = { 0 };
		Str  o  = { 0 };
		bool at = false;
		if (state_json_of(e, &s) &&
			json_str_at(s.p ? s.p : "", "output", &o) && o.p)
			at = !strcmp(o.p, want);
		str_free(&o);
		str_free(&s);
		if (at)
			break;
		if (mono() > end) {
			snprintf(e->skip, sizeof e->skip,
					 "the window would not go to output %.60s (%s)", want,
					 pin_var(e));
			return false;
		}
		nap(0.1);
	}
	printf("  pinned to output %s (%s)\n", want, pin_var(e));
	fflush(stdout);
	return true;
}

/* A program started in the background on a machine, its pid said and its
 * exit status written beside its log once it ends (`<log>.exit`, which
 * env_exit_status() reads). launch_head() opens a subshell that the KEY=VALUE
 * words after it prefix the program in, and launch_tail() ends it: the
 * subshell is the program's parent, the one shell that can wait for it, and
 * its output goes nowhere so that ssh does not wait for it in turn. The pid is
 * read back from a file the subshell writes, since the program's own pid --
 * nohup's, which execs it -- names its port. */
static void launch_head(Str *cmd, const char *log)
{
	str_addf(cmd, "rm -f '%s.pid' '%s.exit'; ( trap '' HUP; ", log, log);
}

static void launch_tail(Str *cmd, const char *prog, const char *args,
						const char *log)
{
	str_addf(cmd,
			 "nohup ./%s %s < /dev/null > '%s' 2>&1 & echo $! > '%s.pid'; "
			 "wait $!; echo $? > '%s.exit' ) < /dev/null > /dev/null 2>&1 & "
			 "i=0; while [ ! -s '%s.pid' ] && [ $i -lt 100 ]; do "
			 "sleep 0.05; i=$((i+1)); done; cat '%s.pid'",
			 prog, args, log, log, log, log, log);
}

/* The kernel driver a KMS round is named for (`kms-vulkan-bare@schenker:
 * nouveau`), or NULL: FNL_GPU puts a device in the drivers' place for a run
 * (env_select()), and a device is no driver's name. */
static const char *kms_driver(const Env *e)
{
	if (e->kind != EK_KMS_BARE || !e->device)
		return NULL;
	return !strcmp(e->device, "nouveau") || !strcmp(e->device, "nvidia")
			   ? e->device
			   : NULL;
}

/* Whether `needle`, in lower case, is in `hay` whatever its case: a GPU's
 * name as FNL_GPU matches it. */
static bool has_ci(const char *hay, const char *needle)
{
	const size_t n = strlen(needle);
	for (; hay && *hay; hay++) {
		size_t i = 0;
		while (i < n && hay[i] && tolower((unsigned char)hay[i]) == needle[i])
			i++;
		if (i == n)
			return true;
	}
	return false;
}

/* FNL_GPU's value in a run of KEY=VALUE words, its quotes taken off, the
 * last one's where it is given twice as the shell takes it; "" for none. A
 * word runs to a space outside quotes, as the shell there splits it, so
 * `FNL_GPU='GeForce GTX 1050'` is one word and its name whole. */
static void gpu_word(const char *words, char *out, size_t n)
{
	out[0] = '\0';
	for (const char *p = words; p && *p;) {
		while (*p == ' ')
			p++;
		size_t l = 0;
		for (char q = 0; p[l] && (q || p[l] != ' '); l++)
			if (!q && (p[l] == '\'' || p[l] == '"'))
				q = p[l];
			else if (q && p[l] == q)
				q = 0;
		if (l > 8 && !strncmp(p, "FNL_GPU=", 8)) {
			size_t k = 0;
			for (size_t i = 8; i < l && k + 1 < n; i++)
				if (p[i] != '\'' && p[i] != '"')
					out[k++] = p[i];
			out[k] = '\0';
		}
		p += l;
	}
}

/* Whether a tsan round there would draw on NVIDIA's own driver, which
 * ThreadSanitizer cannot run on (DESIGN *Checking it*, *NVIDIA's own driver
 * is checked by ASan and not by TSan*): a GPU bound to that module -- loaded
 * is not enough, since a move to nouveau leaves it loaded with nothing bound
 * -- and no FNL_GPU (`steer`) naming another device. A number is the run's
 * own choice and taken as it is. */
static bool tsan_on_nvidia(const char *dest, const char *steer)
{
	if (steer[0] && !has_ci(steer, "nvidia"))
		return false;
	return sh_ok(dest, "for d in /sys/bus/pci/drivers/nvidia/0000:*; do "
					   "[ -e \"$d\" ] && exit 0; done; exit 1");
}

static bool bare_start(Env *e, const char *variant)
{
	const char *name = e->machine;
	char        dest[256];
	if (e->dest[0])
		snprintf(dest, sizeof dest, "%s", e->dest);
	else
		bare_dest(name, dest, sizeof dest);
	snprintf(e->dest, sizeof e->dest, "%s", dest);
	if (!sh_ok(dest, "true")) {
		snprintf(e->skip, sizeof e->skip, "%s is not reachable", name);
		return false;
	}
	char why[256];
	if (bare_busy(dest, why, sizeof why)) {
		snprintf(e->skip, sizeof e->skip, "%.255s", why);
		return false;
	}
	const char *driver = kms_driver(e);
	const bool  tsan   = !strcmp(variant, "tsan");
	if (tsan && driver && !strcmp(driver, "nvidia")) {
		snprintf(e->skip, sizeof e->skip,
				 "ThreadSanitizer cannot run on NVIDIA's own driver");
		return false;
	}

	/* What its figures are read against, as a laptop's are: once an
	 * environment, since a sweep starts its program at every rate. */
	if (!e->facts_said)
		(void)bare_facts(dest);
	e->facts_said = true;
	/* A window a former round left is not this round's. Linux's comm is
	 * cut to fifteen characters and FreeBSD's to nineteen, so both names
	 * the same program has there are asked for. */
	/* KILL too: a program wedged in Mesa's WSI queue takes the TERM and
	 * stays, and the copy that follows would find the file in use. */
	(void)sh_ok(dest,
				"n='fenestal-testbe|fenestal-testbed|fenestal-dev'; "
				"pkill -x \"$n\" 2>/dev/null; i=0; "
				"while [ $i -lt 5 ] && pgrep -x \"$n\" >/dev/null 2>&1; do "
				"sleep 0.1; i=$((i+1)); done; "
				"pkill -9 -x \"$n\" 2>/dev/null; true");
	/* This variant's program is there already, and what it is started
	 * beside: a sweep's later rates copy and set up nothing. */
	const bool staged = !strcmp(e->staged, variant);
	/* And the helpers of a harness that lost the machine, whose ssh the
	 * machine may keep for hours: an old hold keeps its devices, old hands
	 * the keys they had down, and neither file could be copied over. */
	if (!staged) {
		char rootd[300];
		bare_root(dest, rootd, sizeof rootd);
		(void)sh_ok(rootd, "pkill -x 'uinput-hands|input-hold' "
						   "2>/dev/null; true");
	}
	/* The machine's system, known before its server is started: what it
	 * cannot answer here is taken off the round's capabilities. */
	e->freebsd = bare_is_freebsd(dest);
	if (e->freebsd) {
		/* No sysfs for a forced unplug, and no Linux DRM ioctls for the
		 * scanout: the checks that lean on either skip rather than fail. */
		e->caps &= ~CAP_FORCED_HOTPLUG;
		if (e->kind == EK_KMS_BARE)
			e->caps &= ~CAP_DRAWN_POINTER;
		/* Sway, the compositor in weston's place there, tiles: asked to
		 * maximize it sets no state and gives the window the output's
		 * width, so the round asks it for no maximize. */
		if (e->kind == EK_WAYLAND_BARE)
			e->caps &= ~CAP_MAXIMIZE;
	}
	/* The server this environment is: Xorg, weston, or neither. */
	bool up = true;
	if (e->kind == EK_X11_BARE)
		up = (staged && bare_x_up(name)) || bare_up(name);
	else if (e->kind == EK_WAYLAND_BARE)
		up = bare_weston(name);
	else {
		up = bare_down(name);
		/* The console's blink off for the round, given back by
		 * env_stop() -- after a start that fails below too, which
		 * env_stop() follows: the program has no VT to quiet for itself. */
		if (up) {
			e->blink_owed = true;
			if (!bare_console_blink(name, true))
				printf("  the console's cursor still blinks on %s\n", name);
		}
	}
	if (!up) {
		snprintf(e->skip, sizeof e->skip, "%s",
				 e->kind == EK_X11_BARE ? "the X server did not start"
				 : e->kind == EK_WAYLAND_BARE
					 ? "the weston server did not start"
					 : "the servers there did not stop");
		return false;
	}
	/* A KMS round named for a kernel driver is that driver's: the GPU moved
	 * to it with the servers stopped, as `round --driver` moves it by hand,
	 * and the program put on it below. The driver it had is kept, and
	 * env_stop() moves it back. */
	if (driver) {
		char *was = NULL;
		int   wrc = -1;
		if (bare_sh(dest,
					"for d in nvidia nouveau; do "
					"for x in /sys/bus/pci/drivers/$d/0000:*; do "
					"[ -e \"$x\" ] && { echo $d; exit 0; }; done; done; "
					"exit 1",
					&was, &wrc) &&
			wrc == 0 && was) {
			was[strcspn(was, "\n")] = '\0';
			if (strcmp(was, driver) != 0)
				snprintf(e->driver_back, sizeof e->driver_back, "%s", was);
		}
		free(was);
	}
	/* `driver_back` stays: a move whose ssh was cut goes on there to its
	 * end, and one back to where the GPU is does nothing. */
	if (driver && !bare_driver_move(name, driver)) {
		snprintf(e->skip, sizeof e->skip, "the GPU did not move to %s",
				 driver);
		return false;
	}
	/* The device the program is put on, as the shell there will take it:
	 * this desk's FNL_GPU over the machine's line over the sweep's words
	 * over the driver's GPU. */
	char line_env[600] = "";
	(void)bare_line_env(name, line_env, sizeof line_env);
	char steer[128] = "";
	if (getenv("FNL_GPU"))
		snprintf(steer, sizeof steer, "%s", getenv("FNL_GPU"));
	if (!steer[0])
		gpu_word(line_env, steer, sizeof steer);
	if (!steer[0])
		gpu_word(e->penv, steer, sizeof steer);
	if (!steer[0] && driver)
		snprintf(steer, sizeof steer, "nvidia");
	if (tsan && tsan_on_nvidia(dest, steer)) {
		snprintf(e->skip, sizeof e->skip,
				 "ThreadSanitizer cannot run on NVIDIA's own driver, which "
				 "the GPU drawn on has -- FNL_GPU naming another runs it");
		return false;
	}
	if (!staged && !bare_stage(name, variant, e->there, sizeof e->there)) {
		snprintf(e->skip, sizeof e->skip, "the tree could not be staged");
		return false;
	}
	char dir[900];
	snprintf(dir, sizeof dir, "%s", e->there);
	char *slash = strrchr(dir, '/');
	if (slash)
		*slash = '\0';
	char home[600] = "";
	bare_home(dest, home, sizeof home);
	snprintf(e->home, sizeof e->home, "%s", home);
	/* The hands before the program: a bare display reads its keyboard at
	 * open, and one made after it is a warning and no input. A sweep
	 * types nothing and takes none. */
	if (e->need_hands) {
		char rootd[300];
		bare_root(dest, rootd, sizeof rootd);
		char handsbin[1000];
		snprintf(handsbin, sizeof handsbin, "%s/uinput-hands", dir);
		char  opts[600];
		char *argv[32];
		int   n   = ssh_argv(opts, sizeof opts, rootd, argv, 24);
		argv[n++] = rootd;
		argv[n++] = handsbin;
		argv[n]   = NULL;
		(void)n;
		e->hands = hands_command(argv);
		if (!e->hands) {
			snprintf(e->skip, sizeof e->skip,
					 "no uinput hands there -- --setup, and uinput");
			return false;
		}
	}
	/* The machine's own devices held too, before the program, as the
	 * hands are: they are the round's, the uinput devices are virtual and
	 * not grabbed. */
	hold_begin_bare(e, dest, dir);

	char pre[1800] = "";
	char extra[600] = "";
	if (e->kind == EK_X11_BARE) {
		snprintf(pre, sizeof pre, "DISPLAY=:9 XAUTHORITY=%.500s/%s/xauth ",
				 home, "fenestal-drive");
	} else if (e->kind == EK_WAYLAND_BARE) {
		/* The compositor's socket: weston's fixed name under logind's
		 * /run/user/<uid> on Linux, and sway's own wayland-N under the
		 * drive directory's run/ on FreeBSD. */
		char drv[900], run[900], disp[300];
		snprintf(drv, sizeof drv, "%s/fenestal-drive", home);
		if (!bare_wayland_env(dest, drv, run, sizeof run, disp,
							  sizeof disp)) {
			snprintf(e->skip, sizeof e->skip,
					 "the compositor's socket was not found");
			return false;
		}
		snprintf(pre, sizeof pre, "XDG_RUNTIME_DIR=%.700s WAYLAND_DISPLAY=%.200s ",
				 run, disp);
	}
	snprintf(e->remote_log, sizeof e->remote_log,
			 "/tmp/fenestal-stress-%.80s-%s.log", e->name, variant);
	/* Where the log is fetched to, and where round reads it: the same
	 * build/drive as this desk's rounds. */
	{
		char self[1024], root[1024];
		if (self_dir(self, sizeof self)) {
			snprintf(root, sizeof root, "%.900s" TREE_UP, self);
			char dlog[1100];
			snprintf(dlog, sizeof dlog, "%.900s/build/drive", root);
			mkdir(dlog, S_IRWXU);
			snprintf(e->log_path, sizeof e->log_path,
					 "%.900s/%.200s-%.24s.log", dlog, e->name, variant);
		}
	}
	Str cmd = { 0 };
	str_addf(&cmd, "cd '%s'; ", dir);
	launch_head(&cmd, e->remote_log);
	str_addf(&cmd, "LD_LIBRARY_PATH='%s' %s", dir, pre);
	str_adds(&cmd, "FNL_MCP=1 ");
	if (*e->backend)
		str_addf(&cmd, "FNL_BACKEND=%s ", e->backend);
	str_addf(&cmd, "FNL_RENDERER=%s FNL_ECHO_EVENTS=1 FNL_GPU_RANK=off ",
			 e->renderer);
	/* A round named for a driver draws on the GPU moved to it, with the
	 * move to the other driver offered in the GPU box -- the round's GPU
	 * section takes it, there and back. Not under tsan, which cannot run on
	 * NVIDIA's own driver: no window is moved there. Ahead of the sweep's
	 * and the machine's words, which may name another. */
	if (driver)
		str_addf(&cmd, "FNL_GPU=nvidia %s",
				 tsan ? "" : "FNL_GPU_DRIVER=switch ");
	if (e->penv)
		str_addf(&cmd, "%s ", e->penv);
	/* The machine's own words, as its line has them: fpbox's Mesa wedges
	 * under rapid swapchain recreation unless its WSI takes the copy path
	 * (MESA_VK_WSI_DEBUG=noshm), and a line that says so is the one that
	 * knows. */
	if (bare_line_env(name, extra, sizeof extra) && extra[0])
		str_adds(&cmd, extra);
	/* This desk's own for the run, after the machine's line: a layer, a
	 * driver's option or a device named for one run is that run's to name.
	 * Each value quoted, as the shell there reads it. */
	{
		const char *fw[FORWARD_MAX];
		const int   nf = forwarded(FORWARD_BARE, fw, FORWARD_MAX);
		for (int i = 0; i < nf; i++) {
			const char *eq = strchr(fw[i], '=');
			const size_t qn = 4 * strlen(eq + 1) + 3;
			char        *q  = malloc(qn);
			if (!q)
				continue;
			sh_word(q, qn, eq + 1);
			str_addf(&cmd, "%.*s=", (int)(eq - fw[i]), fw[i]);
			str_adds(&cmd, q);
			str_adds(&cmd, " ");
			free(q);
		}
	}
	if (e->kind == EK_KMS_BARE) {
		/* The layout the program is given: the console's own as group 1,
		 * which "known-layout" types through unchanged, and US as group
		 * 2, which "layout-groups" switches to with Alt+Shift. Left out
		 * where the console's is several groups already, or is US, and
		 * that check then skips with the reason. */
		char layout[64], lvar[64], options[64];
		bare_console_keyboard(dest, layout, lvar, options);
		if (layout[0] && !strchr(layout, ',') && strcmp(layout, "us")) {
			char spec[400];
			snprintf(spec, sizeof spec, "%s%s%s%s,us %s%sgrp:alt_shift_toggle",
					 layout, lvar[0] ? "(" : "", lvar, lvar[0] ? ")" : "",
					 options, options[0] ? "," : "");
			str_addf(&cmd, "FNL_KMS_LAYOUT='%s' ", spec);
		}
	}
	/* Each checker's own suppressions under its own variable, as
	 * start_local() gives them: LSan's file under TSAN_OPTIONS is read by
	 * nothing. */
	if (validates(variant))
		str_adds(&cmd, "FNL_VK_VALIDATION=1 VK_LAYER_VALIDATE_SYNC=1 "
					   "VK_LAYER_VALIDATE_BEST_PRACTICES=1 ");
	if (!strcmp(variant, "tsan"))
		str_addf(&cmd, "TSAN_OPTIONS=suppressions='%s/tsan.supp' ", dir);
	else if (!strcmp(variant, "asan"))
		str_addf(&cmd, "LSAN_OPTIONS=suppressions='%s/lsan.supp' ", dir);
	if (!strcmp(variant, "tsan") || !strcmp(variant, "asan")) {
		/* A KMS round's kernel driver, the one the GPU is on now. */
		const char *moves = driver ? driver : "";
		char pins[1800];
		bare_checker_env(dest, variant, dir, program_of(e), moves, pins,
						 sizeof pins);
		/* Whole: a list of drivers is longer than str_addf() formats. And
		 * said, as the round's other facts are: a round whose checker
		 * ran without them reads differently, and the log should show
		 * which it was. */
		if (pins[0]) {
			str_adds(&cmd, pins);
			str_adds(&cmd, " ");
			printf("  %s\n", pins);
		} else {
			printf("  no checker environment from %s: the program runs "
				   "without its drivers kept loaded\n", name);
		}
		fflush(stdout);
	}
	launch_tail(&cmd, program_of(e), pargs_of(e), e->remote_log);
	char *out = NULL;
	int   rc  = -1;
	if (!bare_sh(dest, cmd.p ? cmd.p : "", &out, &rc) || rc != 0 || !out) {
		str_free(&cmd);
		free(out);
		snprintf(e->skip, sizeof e->skip, "the program did not start");
		return false;
	}
	str_free(&cmd);
	const long pid = strtol(out, NULL, 10);
	free(out);
	if (pid <= 0) {
		snprintf(e->skip, sizeof e->skip, "the program did not start");
		return false;
	}
	e->remote     = true;
	e->remote_pid = pid;

	char rt[300] = "";
	/* The program's port lives in the runtime directory it was started
	 * with, which is not always the login shell's (Wayland's is the
	 * compositor's run/). Asked of the bridge under the same environment. */
	if (!bare_runtime(dest, dir, pre, e->penv, extra, rt, sizeof rt)) {
		snprintf(e->skip, sizeof e->skip, "no runtime directory there");
		return false;
	}
	snprintf(e->sock, sizeof e->sock, "%.240s/fenestal-%ld.sock", rt, pid);
	{
		char q[900];
		port_question(q, sizeof q, e->sock, pid);
		/* Under tsan the start is slower by its allocator: NVK's device on
		 * aspire's GTX 960M, 1.4 s a release program, took 103 s (2026-12-02),
		 * past the 90 a release round is given. */
		const double end =
			mono() + (!strcmp(variant, "tsan") ? 270.0 : 90.0);
		int          up2 = 0;
		while (mono() < end && !up2) {
			char *said = NULL;
			int   prc  = -1;
			if (bare_sh(dest, q, &said, &prc))
				up2 = port_answer(said);
			free(said);
			if (!up2)
				nap(0.1);
		}
		if (up2 <= 0) {
			snprintf(e->skip, sizeof e->skip, "no port for the program%s",
					 up2 < 0 ? ", which ended" : "");
			return false;
		}
	}
	/* The bridge over the same connection's own ssh: its stdio is the
	 * port's framing. */
	{
		char  mcmd[2800];
		snprintf(mcmd, sizeof mcmd,
				 "ssh %s %.400s LD_LIBRARY_PATH='%.600s' "
				 "'%.600s/fenestal-mcp' %.400s",
				 ssh_opts(dest), dest, dir, dir, e->sock);
		char *argv_cmd[40];
		words(mcmd, argv_cmd, 39);
		port_spawn(&e->port, argv_cmd);
		char init[256];
		snprintf(init, sizeof init,
				 "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},"
				 "\"clientInfo\":{\"name\":\"stress\",\"version\":\"1\"}}");
		if (!rpc(&e->port, "initialize", init, NULL)) {
			snprintf(e->skip, sizeof e->skip,
					 "the port answered no initialize");
			return false;
		}
	}
	if (!pin_output(e))
		return false;
	/* The hands were made before the program, so a bare display has its
	 * keyboard at open. */
	if (e->need_hands && e->kind == EK_X11_BARE) {
		if (!x11_forward(e, dest)) {
			snprintf(e->skip, sizeof e->skip,
					 "the X server could not be reached");
			return false;
		}
		e->win = x11q_find(e->x11, pid, "Fenestal", 25.0, 0);
		if (!e->win) {
			snprintf(e->skip, sizeof e->skip, "no window appeared");
			return false;
		}
		x11q_focus_settled(e->x11, e->win, 4.0);
	}
	e->gain    = 1.0;
	e->started = true;
	return true;
}

/* ---- the laptops --------------------------------------------------------- */

/* This desk's variables a program on a laptop is handed, by how they begin:
 * the Vulkan loader's and the layers', so that what validates a round here
 * validates one there, the device, a Debug tree's fault sites, and Mesa's
 * and llvmpipe's, as a bare machine's are: a Mesa driver installed there
 * (lavapipe, Dozen) reads them, and nothing else does. The program's
 * renderer and backend are never of them: the environment's, and not the
 * desk's. */
static const char *const FORWARD_WIN[] = {
	"VK_", "FNL_GPU", "FNL_FAULT", "FNL_VK_", "MESA_", "LP_", NULL,
};
/* A Mac's: those, and Metal's and MoltenVK's own. */
static const char *const FORWARD_MAC[] = {
	"VK_", "FNL_GPU", "FNL_FAULT", "FNL_VK_", "MESA_", "LP_", "MTL_", "MVK_",
	NULL,
};

/* The variables of `prefixes` into `out`, each one's NAME=VALUE in the
 * environment. One whose name is not a shell's is left out: the Mac's go
 * in a command line. */
static int forwarded(const char *const *prefixes, const char **out, int max)
{
	int n = 0;
	for (char **v = environ_of(); *v; v++) {
		const char *eq   = strchr(*v, '=');
		bool        mine = false;
		for (int i = 0; prefixes[i] && !mine; i++)
			mine = !strncmp(*v, prefixes[i], strlen(prefixes[i]));
		if (!mine || !eq)
			continue;
		const size_t name = strspn(*v, "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
									   "abcdefghijklmnopqrstuvwxyz"
									   "0123456789_");
		if (*v + name != eq)
			continue;
		if (n < max)
			out[n++] = *v;
		else
			fprintf(stderr, "stress: more than %d variables to hand on: "
							"%.*s is left here\n",
					max, (int)name, *v);
	}
	return n;
}

static bool agent_start(Env *e, const char *variant)
{
	const bool win =
		e->kind == EK_WIN64_VULKAN || e->kind == EK_WIN64_D3D12;
	char host[256];
	snprintf(host, sizeof host, "%s", e->dest[0] ? e->dest : e->machine);
	snprintf(e->dest, sizeof e->dest, "%s", host);
	char self[1024], root[1024], why[400] = "";
	if (!self_dir(self, sizeof self)) {
		snprintf(e->skip, sizeof e->skip,
				 "cannot find this program's directory");
		return false;
	}
	snprintf(root, sizeof root, "%.900s" TREE_UP, self);
	if (win) {
		e->agent = agent_windows(host, why, sizeof why);
	} else {
		char source[1200];
		snprintf(source, sizeof source, "%s/tools/drive/mac_agent.m", root);
		e->agent = agent_mac(host, source, why, sizeof why);
	}
	if (!e->agent) {
		snprintf(e->skip, sizeof e->skip, "%.255s", why);
		return false;
	}
	/* Once an environment: a sweep starts its program at every rate. */
	if (!e->facts_said)
		agent_facts(e->agent);
	e->facts_said = true;
	if (strcmp(e->staged, variant) != 0 &&
		!bare_stage_dest(host, variant, e->there, sizeof e->there)) {
		snprintf(e->skip, sizeof e->skip, "the tree could not be staged");
		return false;
	}
	{
		char dlog[1100];
		snprintf(dlog, sizeof dlog, "%.900s/build/drive", root);
		mkdir(dlog, S_IRWXU);
		snprintf(e->log_path, sizeof e->log_path, "%.900s/%.200s-%.24s.log",
				 dlog, e->name, variant);
	}
	static char er[128], eg[128];
	/* The desk's, six of its own, sixteen of the sweep's and the end. A
	 * name given twice is the later's, so the desk's come first. */
	const char *envs[FORWARD_MAX + 28 + WORDS_MAX];
	int         ne = forwarded(win ? FORWARD_WIN : FORWARD_MAC, envs,
							   FORWARD_MAX);
	const int   nf = ne;
	envs[ne++] = "FNL_MCP=1";
	snprintf(er, sizeof er, "FNL_RENDERER=%.60s", e->renderer);
	envs[ne++] = er;
	envs[ne++] = "FNL_ECHO_EVENTS=1";
	envs[ne++] = "FNL_GPU_RANK=off";
	if (e->device && *e->device) {
		snprintf(eg, sizeof eg, "FNL_GPU=%.60s", e->device);
		envs[ne++] = eg;
	}
	if (validates(variant)) {
		envs[ne++] = "FNL_VK_VALIDATION=1";
		envs[ne++] = "VK_LAYER_VALIDATE_SYNC=1";
		envs[ne++] = "VK_LAYER_VALIDATE_BEST_PRACTICES=1";
	}
	envs[ne] = NULL;
	/* The staged program a sweep asked for is beside the testbed, whose
	 * path e->there is: the same directory, the program's own name. */
	static char prog_there[1200];
	if (e->program && *e->program) {
		char dir[1000];
		snprintf(dir, sizeof dir, "%s", e->there);
		char *slash = strrchr(dir, '/');
		if (!slash)
			slash = strrchr(dir, '\\');
		if (slash)
			*slash = '\0';
		if (win)
			snprintf(prog_there, sizeof prog_there, "%s\\%s.exe", dir,
					 e->program);
		else
			snprintf(prog_there, sizeof prog_there, "%s/%s", dir,
					 e->program);
	} else {
		snprintf(prog_there, sizeof prog_there, "%s", e->there);
	}
	if (e->penv) {
		static char pstore[WORDS_MAX][256];
		char       *pw[WORDS_MAX];
		const int   pn = split_words(e->penv, pstore, pw, WORDS_MAX);
		for (int i = 0; i < pn; i++)
			envs[ne++] = pw[i];
		envs[ne] = NULL;
	}
	if (win) {
		long pid    = 0;
		e->relay_rc = -1;
		if (!agent_run(e->agent, prog_there, pargs_of(e), envs, ne,
					   e->bridge, sizeof e->bridge, &e->relay, e->log_path,
					   &pid)) {
			snprintf(e->skip, sizeof e->skip,
					 "the agent did not start the program");
			return false;
		}
		e->remote_pid = pid;
		/* The agent answers rect, focus and iconic about the window its
		 * `find` found: the program's image and title. */
		if (e->need_hands) {
			long wpid = 0;
			agent_find(e->agent, "fenestal-testbed", "Fenestal", 25.0,
					   &wpid);
		}
	} else {
		/* The Mac's program is ssh's, as round's --ssh runs one: a program
		 * started from an ssh session reaches the window server. The agent
		 * is for the questions and the input. */
		char dir[900];
		snprintf(dir, sizeof dir, "%s", e->there);
		char *slash = strrchr(dir, '/');
		if (slash)
			*slash = '\0';
		snprintf(e->remote_log, sizeof e->remote_log,
				 "/tmp/fenestal-stress-%.80s-%s.log", e->name, variant);
		Str cmd = { 0 };
		str_addf(&cmd, "cd %.700s; ", dir);
		launch_head(&cmd, e->remote_log);
		for (int i = 0; i < nf; i++) {
			const char *eq = strchr(envs[i], '=');
			str_add(&cmd, envs[i], (size_t)(eq - envs[i]) + 1);
			str_addc(&cmd, '\'');
			for (const char *p = eq + 1; *p; p++)
				if (*p == '\'')
					str_adds(&cmd, "'\\''");
				else
					str_addc(&cmd, *p);
			str_adds(&cmd, "' ");
		}
		str_addf(&cmd,
				 "FNL_MCP=1 FNL_RENDERER=%.60s FNL_ECHO_EVENTS=1 "
				 "FNL_GPU_RANK=off ",
				 e->renderer);
		if (e->penv)
			str_addf(&cmd, "%s ", e->penv);
		if (e->device && *e->device)
			str_addf(&cmd, "FNL_GPU=%.60s ", e->device);
		/* A checker round on the Mac runs under Khronos' loader and
		 * layer, which the staging put beside the program, and under
		 * Metal's API validation. Without the loader built here there is
		 * no Vulkan layer to ask for: MoltenVK opened directly has none,
		 * and an instance that asks is refused -- the round is told so
		 * (stress.c) -- but Metal's is the system's and comes up anyway. */
		if (validates(variant)) {
			char ldir[1024];
			str_adds(&cmd, "MTL_DEBUG_LAYER=1 "
						   "MTL_DEBUG_LAYER_ERROR_MODE=nslog ");
			if (bare_mac_loader_dir(ldir, sizeof ldir))
				str_adds(&cmd,
						 "FNL_VK_VALIDATION=1 VK_LAYER_VALIDATE_SYNC=1 "
						 "VK_LAYER_VALIDATE_BEST_PRACTICES=1 "
						 "VK_DRIVER_FILES=MoltenVK_icd.json "
						 "VK_ADD_LAYER_PATH=. ");
			else
				str_adds(&cmd, "FNL_VK_VALIDATION=0 ");
		}
		launch_tail(&cmd, program_of(e), pargs_of(e), e->remote_log);
		Str out = { 0 };
		int rc  = -1;
		if (!agent_ssh(e->agent, cmd.p ? cmd.p : "", &out, &rc) || rc != 0 ||
			!out.p || strtol(out.p, NULL, 10) <= 0) {
			str_free(&cmd);
			str_free(&out);
			snprintf(e->skip, sizeof e->skip,
					 "the program did not start on the Mac");
			return false;
		}
		str_free(&cmd);
		const long pid = strtol(out.p, NULL, 10);
		str_free(&out);
		e->remote_pid = pid;
		/* The same rule the program's port uses, from the tree's own bridge
		 * beside it: a Mac's TMPDIR is the user's, and where it is unset
		 * the port makes a private directory below /tmp. */
		char qd[1100];
		sh_word(qd, sizeof qd, dir);
		const char *pe = e->penv ? e->penv : "";
		char dcmd[1800];
		snprintf(dcmd, sizeof dcmd, "cd %s && %s%s./fenestal-mcp --dir", qd,
				 pe, *pe ? " " : "");
		Str rt = { 0 };
		agent_ssh(e->agent, dcmd, &rt, &rc);
		char rtd[300] = "";
		if (rc == 0 && rt.p && *rt.p) {
			size_t l = strlen(rt.p);
			while (l && (rt.p[l - 1] == '\n' || rt.p[l - 1] == '\r'))
				l--;
			snprintf(rtd, sizeof rtd, "%.*s", (int)l, rt.p);
		}
		str_free(&rt);
		if (!*rtd) {
			snprintf(e->skip, sizeof e->skip,
					 "no private socket directory on the Mac");
			return false;
		}
		snprintf(e->sock, sizeof e->sock, "%.240s/fenestal-%ld.sock", rtd,
				 pid);
		char q[900];
		port_question(q, sizeof q, e->sock, pid);
		const double end = mono() + 90.0;
		int          up  = 0;
		while (mono() < end && !up) {
			Str o = { 0 };
			int r = -1;
			if (agent_ssh(e->agent, q, &o, &r))
				up = port_answer(o.p);
			str_free(&o);
			if (!up)
				nap(0.1);
		}
		if (up <= 0) {
			snprintf(e->skip, sizeof e->skip,
					 "the program opened no port%s",
					 up < 0 ? " and ended" : "");
			return false;
		}
		char mcp[1100];
		snprintf(mcp, sizeof mcp, "%s/fenestal-mcp", dir);
		agent_bridge(e->agent, mcp, e->sock, e->bridge,
					 sizeof e->bridge);
		if (e->need_hands) {
			long wpid = 0;
			agent_find(e->agent, "fenestal-testbed", "Fenestal", 25.0,
					   &wpid);
		}
	}
	char init[256];
	snprintf(init, sizeof init,
			 "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},"
			 "\"clientInfo\":{\"name\":\"stress\",\"version\":\"1\"}}");
	/* Both programs' sockets have been seen by here, a Windows one's by
	 * agent_run(). A bridge that fails all the same -- a Windows machine's
	 * first after a fresh copy has (2026-12-01 and 12-02) -- is dialled
	 * again there until the program has had a minute. */
	const double init_end = mono() + (win ? 60.0 : 0.0);
	int          dials    = 0;
	for (;;) {
		dials++;
		char *copy = strdup(e->bridge);
		char *argv[16];
		if (!copy) {
			snprintf(e->skip, sizeof e->skip, "out of memory");
			return false;
		}
		words(copy, argv, 15);
		port_spawn(&e->port, argv);
		free(copy);
		if (rpc(&e->port, "initialize", init, NULL)) {
			if (dials > 1)
				printf("  the port answered at the bridge's dial %d\n", dials);
			break;
		}
		port_close(&e->port);
		/* As new: the next bridge's first answer is to a first call. */
		e->port.next_id = 0;
		e->port.buf.n   = 0;
		e->port.err     = false;
		if (mono() >= init_end || (win && !agent_alive(e->agent))) {
			snprintf(e->skip, sizeof e->skip,
					 "the port answered no initialize");
			return false;
		}
		nap(1.0);
	}
	if (!pin_output(e))
		return false;
	/* The window on the desk in front: a round that types into a window
	 * that is not the key window is typing into another application. The
	 * agent is asked for the focus, and the library's own `active` waited
	 * for -- on the Mac the app is ssh's, and nothing else puts it there. */
	{
		const double fend = mono() + 8.0;
		for (;;) {
			Str  s = { 0 };
			bool a = false;
			if (state_json_of(e, &s))
				a = json_bool_at(s.p ? s.p : "", "active", false);
			str_free(&s);
			if (a)
				break;
			if (mono() > fend) {
				snprintf(e->skip, sizeof e->skip,
						 "the window did not take the keyboard");
				return false;
			}
			(void)agent_ask(e->agent, NULL, 0, "focus");
			nap(0.2);
		}
	}
	/* The laptop's or the Mac's own input held, now that its agent and
	 * the program are up: the agent's hooks drop what is not its own. */
	hold_begin_agent(e);
	e->bridge_set = true;
	e->remote     = true;
	e->started    = true;
	return true;
}

static bool start_any(Env *e, const char *variant)
{
	if (!e->machine && is_local(e->kind))
		return start_local(e, variant);
	if (!e->machine) {
		snprintf(e->skip, sizeof e->skip,
				 "no %s machine is listed here",
				 is_bare(e->kind) ? "bare"
								  : e->kind == EK_MACOS_METAL ||
											e->kind == EK_MACOS_VULKAN
										? "Mac"
										: "Windows");
		return false;
	}
	if (is_bare(e->kind))
		return bare_start(e, variant);
	return agent_start(e, variant);
}

/* What a start says when the program was launched and did not come up, by
 * how each begins: the program's own failing, where every other reason is
 * the place's -- no tree, no machine, no grant, a hand at it. One list,
 * read where the start ends, so that a new reason is a skip until it is
 * put here. */
static const char *const START_FAILED[] = {
	"no port for the program",
	"the port answered no initialize",
	"no window appeared",
	"the program did not start",
	"the agent did not start the program",
	"the program opened no port",
	"the window did not take the keyboard",
};

bool env_start(Env *e, const char *variant)
{
	e->started      = false;
	e->start_failed = false;
	e->skip[0]      = '\0';
	snprintf(e->variant, sizeof e->variant, "%s", variant);
	e->slow = !strcmp(variant, "asan") || !strcmp(variant, "tsan");
	if (start_any(e, variant)) {
		snprintf(e->staged, sizeof e->staged, "%s", variant);
		return true;
	}
	/* Set up again by the next start: what failed may be the machine's. */
	e->staged[0]    = '\0';
	e->start_failed = env_reason_failed(e->skip);
	return false;
}

bool env_reason_failed(const char *why)
{
	for (size_t i = 0; i < sizeof START_FAILED / sizeof START_FAILED[0]; i++)
		if (!strncmp(why, START_FAILED[i], strlen(START_FAILED[i])))
			return true;
	return false;
}

int env_has_module(Env *e, const char *stem)
{
	if (!e->started)
		return -1;
	if (e->agent) {
		/* Windows' agent compares a module's whole name, the Mac's a part
		 * of its file's. */
		char said[32] = "";
		const bool win =
			e->kind == EK_WIN64_VULKAN || e->kind == EK_WIN64_D3D12;
		if (!agent_ask(e->agent, said, sizeof said,
					   win ? "module %s.dll" : "module lib%s", stem))
			return -1;
		return !strncmp(said, "ok 1", 4);
	}
	char q[400];
	if (e->remote) {
		if (e->remote_pid <= 0)
			return -1;
		/* Linux's maps, or FreeBSD's procstat where there is no /proc. */
		snprintf(q, sizeof q,
				 "{ cat /proc/%ld/maps 2>/dev/null || procstat -v %ld; } "
				 "2>/dev/null | grep -q 'lib%.100s'",
				 e->remote_pid, e->remote_pid, stem);
		char *out = NULL;
		int   st  = -1;
		const bool asked = bare_sh(e->dest, q, &out, &st);
		free(out);
		return !asked || st > 1 ? -1 : st == 0;
	}
	if (e->prog.pid <= 0)
		return -1;
	snprintf(q, sizeof q, "/proc/%ld/maps", (long)e->prog.pid);
	FILE *f = fopen(q, "r");
	if (!f)
		return -1;
	char line[1200];
	bool found = false;
	while (!found && fgets(line, sizeof line, f))
		found = strstr(line, stem) != NULL;
	fclose(f);
	return found;
}

const char *env_kernel_driver(const char *gpu)
{
	if (!gpu || !has_ci(gpu, "nvidia"))
		return NULL;
	return strstr(gpu, "(NVK") ? "nouveau" : "nvidia";
}

int env_end(Env *e, double bound_s, int *rc)
{
	*rc = -1;
	const bool mac = e->kind == EK_MACOS_METAL || e->kind == EK_MACOS_VULKAN;
	const double end = mono() + bound_s;
	if (e->agent && !mac) {
		/* Windows has no terminating signal to send; the window's own
		 * close is the ordinary way out there, and the relay, whose end is
		 * the program's, brings its exit code home. */
		if (e->remote_pid <= 0 && e->relay <= 0)
			return -1;
		(void)agent_close_window(e->agent);
		bool gone = false;
		while (!gone && mono() < end) {
			char said[64];
			gone = agent_ask(e->agent, said, sizeof said, "alive") &&
				   !strncmp(said, "ok 0", 4);
			if (!gone)
				nap(0.3);
		}
		if (!gone)
			return 0;
		e->remote_pid = 0;
		/* The code follows the program's last byte down the relay, a
		 * moment after the process is gone. */
		if (relay_reap(e, 5.0))
			*rc = e->relay_rc;
		return 1;
	}
	if (e->agent) {
		if (e->remote_pid <= 0)
			return -1;
		char cmd[96];
		snprintf(cmd, sizeof cmd, "kill %ld 2>/dev/null", e->remote_pid);
		Str o  = { 0 };
		int st = -1;
		agent_ssh(e->agent, cmd, &o, &st);
		str_free(&o);
		snprintf(cmd, sizeof cmd, "kill -0 %ld 2>/dev/null", e->remote_pid);
		while (mono() < end) {
			Str q  = { 0 };
			int qs = -1;
			const bool asked = agent_ssh(e->agent, cmd, &q, &qs);
			str_free(&q);
			/* Gone is the question answered, with "no such process". */
			if (asked && qs != 0 && !ssh_failed(qs)) {
				e->remote_pid = 0;
				(void)remote_exit(e, rc);
				return 1;
			}
			nap(0.3);
		}
		return 0;
	}
	if (e->remote) {
		if (e->remote_pid <= 0)
			return -1;
		char cmd[64];
		snprintf(cmd, sizeof cmd, "kill %ld 2>/dev/null", e->remote_pid);
		char *out = NULL;
		int   st  = -1;
		bare_sh(e->dest, cmd, &out, &st);
		free(out);
		while (mono() < end) {
			if (remote_gone(e->dest, e->remote_pid)) {
				e->remote_pid = 0;
				(void)remote_exit(e, rc);
				return 1;
			}
			nap(0.3);
		}
		return 0;
	}
	Prog *pr = &e->prog;
	if (pr->pid <= 0)
		return -1;
	if (!pr->ended) {
		kill(pr->pid, SIGTERM);
		while (mono() < end && alive_prog(pr))
			nap(0.05);
	}
	if (!pr->ended)
		return 0;
	*rc = pr->rc;
	return 1;
}

/* ---- the window server's answers ---------------------------------------- */

bool env_focus(Env *e)
{
	if (e->agent)
		return agent_ask(e->agent, NULL, 0, "focus");
	if (e->x11 && e->win)
		return x11q_focus_settled(e->x11, e->win, 4.0);
	/* A Wayland client has no way to ask; the window that opened has the
	 * keyboard unless something took it, and the checks read `active`. */
	return true;
}

bool env_pointer(Env *e, int *x, int *y)
{
	if (e->agent) {
		char said[128];
		if (!agent_ask(e->agent, said, sizeof said, "ptr"))
			return false;
		return sscanf(said, "ok %d %d", x, y) == 2;
	}
	return e->x11 ? x11q_pointer(e->x11, x, y) : false;
}

bool env_rect(Env *e, int *x, int *y, unsigned *w, unsigned *h)
{
	if (e->agent) {
		char said[256];
		int  vx = 0, vy = 0, vw = 0, vh = 0;
		if (!agent_ask(e->agent, said, sizeof said, "rect") ||
			sscanf(said, "ok %d %d %d %d", &vx, &vy, &vw, &vh) != 4)
			return false;
		if (x)
			*x = vx;
		if (y)
			*y = vy;
		if (w)
			*w = (unsigned)vw;
		if (h)
			*h = (unsigned)vh;
		return true;
	}
	if (e->x11 && e->win)
		return x11q_geom(e->x11, e->win, x, y, w, h);
	return false;
}

bool env_window_pt(Env *e, double *w, double *h)
{
	Str    s = { 0 };
	double v[2];
	const bool said =
		state_json_of(e, &s) &&
		state_read_pairs(s.p ? s.p : "", "window_pt", v, 2) == 2 && v[0] > 0 &&
		v[1] > 0;
	str_free(&s);
	if (said) {
		*w = v[0];
		*h = v[1];
		return true;
	}
	int      x = 0, y = 0;
	unsigned uw = 0, uh = 0;
	if (!env_rect(e, &x, &y, &uw, &uh) || !uw || !uh)
		return false;
	*w = uw;
	*h = uh;
	return true;
}

bool env_rect_still(Env *e, int *x, int *y, unsigned *w, unsigned *h)
{
	int      lx = 0, ly = 0;
	unsigned lw = 0, lh = 0;
	if (!env_rect(e, &lx, &ly, &lw, &lh))
		return false;
	const double end = mono() + 2.0;
	while (mono() < end) {
		int      nx = 0, ny = 0;
		unsigned nw = 0, nh = 0;
		nap(0.05);
		if (!env_rect(e, &nx, &ny, &nw, &nh))
			return false;
		if (nx == lx && ny == ly && nw == lw && nh == lh)
			break;
		lx = nx;
		ly = ny;
		lw = nw;
		lh = nh;
	}
	if (x)
		*x = lx;
	if (y)
		*y = ly;
	if (w)
		*w = lw;
	if (h)
		*h = lh;
	return true;
}

bool env_work_area(Env *e, int *x, int *y, unsigned *w, unsigned *h)
{
	if (e->agent) {
		char said[512], name[80];
		int  v[8];
		if (!agent_ask(e->agent, said, sizeof said, "mon") ||
			sscanf(said, "ok %79s %d %d %d %d %d %d %d %d", name, &v[0],
				   &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) != 9)
			return false;
		*x = v[4];
		*y = v[5];
		*w = (unsigned)v[6];
		*h = (unsigned)v[7];
		return true;
	}
	if (e->x11) {
		if (x11q_work_area(e->x11, x, y, w, h))
			return true;
		/* No window manager publishes one; the screen is the work area. */
		unsigned rw = 0, rh = 0;
		if (x11q_root_size(e->x11, &rw, &rh)) {
			*x = 0;
			*y = 0;
			*w = rw;
			*h = rh;
			return true;
		}
	}
	return false;
}

bool env_minimized(Env *e)
{
	if (e->agent) {
		char said[64];
		return agent_ask(e->agent, said, sizeof said, "iconic") &&
			   strncmp(said + 3, "1", 1) == 0;
	}
	return e->x11 && e->win ? x11q_minimized(e->x11, e->win) : false;
}

bool env_unminimize(Env *e)
{
	if (e->agent) {
		agent_ask(e->agent, NULL, 0, "focus");
		const double end = mono() + 3.0;
		while (env_minimized(e) && mono() < end)
			nap(0.05);
		return !env_minimized(e);
	}
	if (!e->x11 || !e->win)
		return false;
	if (!x11q_focus_settled(e->x11, e->win, 6.0))
		return false;
	const double end = mono() + 3.0;
	while (x11q_minimized(e->x11, e->win) && mono() < end)
		nap(0.05);
	return !x11q_minimized(e->x11, e->win);
}

/* `xrandr --listmonitors` read, whichever X server said it. */
static int monitors_parse(const char *text, Mon *out, int max)
{
	int   n = 0;
	char *copy = strdup(text ? text : "");
	char *save = NULL;
	if (!copy)
		return 0;
	for (char *line = strtok_r(copy, "\n", &save); line && n < max;
		 line = strtok_r(NULL, "\n", &save)) {
		char *tok[4];
		int   nt = 0;
		for (char *w = strtok(line, " \t"); w && nt < 4;
			 w = strtok(NULL, " \t"))
			tok[nt++] = w;
		if (nt < 3)
			continue;
		const char *name = tok[1];
		bool        pri  = false;
		if (*name == '+') {
			name++;
			if (*name == '*') {
				pri = true;
				name++;
			} else if (*name == '+') {
				name++;
			}
		}
		unsigned mw = 0, mh = 0;
		int      mx = 0, my = 0;
		if (sscanf(tok[2], "%u/%*ux%u/%*u+%d+%d", &mw, &mh, &mx, &my) != 4)
			continue;
		Mon *m = &out[n++];
		snprintf(m->name, sizeof m->name, "%.63s", name);
		m->primary = pri;
		m->x = mx;
		m->y = my;
		m->w = mw;
		m->h = mh;
	}
	free(copy);
	return n;
}

static size_t b64_decode(const char *s, unsigned char *out, size_t max);

/* A monitor's name as the agent's line has it: the Mac's agent sends AppKit's
 * name in base64, since it has spaces in it, and the library names the screen
 * by that same name; the Windows agent's is the device's word as it is. */
static void mon_name(Env *e, const char *word, char *out, size_t n)
{
	if (agent_windows_p(e->agent) || n < 2) {
		snprintf(out, n, "%.*s", (int)(n - 1), word);
		return;
	}
	const size_t got = b64_decode(word, (unsigned char *)out, n - 1);
	out[got]         = '\0';
}

int env_monitors(Env *e, Mon *out, int max)
{
	if (e->agent) {
		char said[2048];
		if (!agent_ask(e->agent, said, sizeof said, "mons"))
			return 0;
		const char *p = said + 3;
		int         n = 0;
		while (n < max) {
			char name[80];
			int  pri = 0, x = 0, y = 0, w = 0, h = 0, used = 0;
			if (sscanf(p, " %79s %d %d %d %d %d%n", name, &pri, &x, &y,
					   &w, &h, &used) != 6)
				break;
			Mon *m = &out[n++];
			mon_name(e, name, m->name, sizeof m->name);
			m->primary = pri != 0;
			m->x = x;
			m->y = y;
			m->w = (unsigned)w;
			m->h = (unsigned)h;
			p += used;
		}
		return n;
	}
	if (e->remote) {
		if (e->kind != EK_X11_BARE)
			return 0;
		char script[1400];
		snprintf(script, sizeof script,
				 "DISPLAY=:9 XAUTHORITY=%.500s/fenestal-drive/xauth "
				 "xrandr --listmonitors 2>/dev/null",
				 e->home);
		char *text = NULL;
		int   rc   = -1;
		if (!bare_sh(e->dest, script, &text, &rc) || rc != 0 || !text) {
			free(text);
			return 0;
		}
		const int n = monitors_parse(text, out, max);
		free(text);
		return n;
	}
	Str o  = { 0 };
	int st = -1;
	if (!sh_run("xrandr --listmonitors 2>/dev/null", &o, &st) || !o.p) {
		str_free(&o);
		return 0;
	}
	const int n = monitors_parse(o.p, out, max);
	str_free(&o);
	return n;
}

/* The monitor a round is pinned to: FNL_DRIVE_OUTPUT's, else the primary,
 * else the first. What the window is moved onto if it opened straddling. */
static bool target_monitor(Env *e, Mon *out)
{
	Mon mons[16];
	const int n = env_monitors(e, mons, 16);
	if (!n)
		return false;
	const char *want = getenv("FNL_DRIVE_OUTPUT");
	if (want && *want) {
		for (int i = 0; i < n; i++)
			if (!strcmp(mons[i].name, want)) {
				*out = mons[i];
				return true;
			}
	}
	for (int i = 0; i < n; i++)
		if (mons[i].primary) {
			*out = mons[i];
			return true;
		}
	*out = mons[0];
	return true;
}

bool env_monitor(Env *e, Mon *out)
{
	if (e->agent) {
		char said[512], name[80];
		int  v[8];
		if (!agent_ask(e->agent, said, sizeof said, "mon") ||
			sscanf(said, "ok %79s %d %d %d %d %d %d %d %d", name, &v[0],
				   &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) != 9)
			return false;
		mon_name(e, name, out->name, sizeof out->name);
		out->primary = false;
		out->x = v[0];
		out->y = v[1];
		out->w = (unsigned)v[2];
		out->h = (unsigned)v[3];
		return true;
	}
	Mon mons[16];
	const int n = env_monitors(e, mons, 16);
	if (!n)
		return false;
	if (env_has(e, CAP_SERVER_RECT)) {
		int x = 0, y = 0;
		unsigned w = 0, h = 0;
		if (env_rect(e, &x, &y, &w, &h)) {
			const int cx = x + (int)w / 2, cy = y + (int)h / 2;
			for (int i = 0; i < n; i++)
				if (cx >= mons[i].x &&
					cx < mons[i].x + (int)mons[i].w && cy >= mons[i].y &&
					cy < mons[i].y + (int)mons[i].h) {
					*out = mons[i];
					return true;
				}
		}
	}
	const char *want = getenv("FNL_DRIVE_OUTPUT");
	if (want && *want) {
		for (int i = 0; i < n; i++)
			if (!strcmp(mons[i].name, want)) {
				*out = mons[i];
				return true;
			}
	}
	for (int i = 0; i < n; i++)
		if (mons[i].primary) {
			*out = mons[i];
			return true;
		}
	*out = mons[0];
	return true;
}

bool env_move_window_by(Env *e, int dx, int dy)
{
	/* An agent moves the window it found by the window server's own call;
	 * an X window is moved the ICCCM way, or configured where no manager
	 * reparented it (x11q_move()). */
	if (e->agent)
		return agent_ask(e->agent, NULL, 0, "moveby %d %d", dx, dy);
	if (!e->x11 || !e->win)
		return false;
	int      x = 0, y = 0;
	unsigned w = 0, h = 0;
	if (!env_rect(e, &x, &y, &w, &h) ||
		!x11q_move(e->x11, e->win, x + dx, y + dy))
		return false;
	(void)env_rect_still(e, &x, &y, &w, &h);
	return true;
}

int env_close_titled(Env *e, const char *title)
{
	if (e->agent)
		return agent_close_titled(e->agent, title);
	if (!e->x11)
		return -1;
	/* _NET_WM_PID is the program's for both its windows, so the title is
	 * what tells them apart; on a bare machine it is the program's pid
	 * there. */
	const long pid = e->remote ? e->remote_pid : (long)e->prog.pid;
	const uint32_t w = x11q_find(e->x11, pid, title, 2.0, 0);
	if (!w)
		return 0;
	return x11q_delete(e->x11, w) ? 1 : 0;
}

/* A PNG written from the port's capture: the frame the library read back,
 * which every environment can give, a bare KMS display included. */
static size_t b64_decode(const char *s, unsigned char *out, size_t max)
{
	static signed char dec[256];
	static bool        ready;
	if (!ready) {
		memset(dec, -1, sizeof dec);
		for (int i = 0; i < 64; i++)
			dec[(unsigned char)"ABCDEFGHIJKLMNOPQRSTUVWXYZ"
								"abcdefghijklmnopqrstuvwxyz0123456789+/"[i]] =
				(signed char)i;
		ready = true;
	}
	size_t   got  = 0;
	unsigned acc  = 0;
	int      bits = 0;
	for (const char *q = s; *q && got < max; q++) {
		const signed char v = dec[(unsigned char)*q];
		if (v < 0)
			continue;
		acc = (acc << 6) | (unsigned)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out[got++] = (unsigned char)((acc >> bits) & 0xFF);
		}
	}
	return got;
}

/* A picture made on the machine, removed there once it has been copied. */
static void remote_rm(Env *e, const char *qdest, const char *remote)
{
	char cmd[1900];
	snprintf(cmd, sizeof cmd, "%sssh -n %s %.600s 'rm -f %.900s' 2>/dev/null",
			 ssh_bound(SSH_BOUND_S), ssh_opts(e->dest), qdest, remote);
	if (system(cmd) != 0) {
		/* It is one file in a temporary directory. */
	}
}

bool env_shot(Env *e, const char *path)
{
	Port *p = env_port(e);
	ask(p, "capture", "{\"max_width\":0}");
	if (!p->image.p || p->image.n < 32)
		return false;
	unsigned char *raw = malloc(p->image.n);
	if (!raw)
		return false;
	const size_t got = b64_decode(p->image.p, raw, p->image.n);
	FILE        *f   = fopen(path, "wb");
	if (!f) {
		free(raw);
		return false;
	}
	fwrite(raw, 1, got, f);
	fclose(f);
	free(raw);
	return got > 8;
}

bool env_capture(Env *e, const char *path)
{
	if (e->agent) {
		const char *remote = e->kind == EK_WIN64_VULKAN ||
									 e->kind == EK_WIN64_D3D12
								 ? "C:\\fenestal\\drive\\shot.bmp"
								 : "fenestal/drive/shot.png";
		return agent_shot(e->agent, remote, path);
	}
	if (e->remote) {
		if (e->kind == EK_X11_BARE && e->x11 && e->win) {
			char cmd[2400];
			snprintf(cmd, sizeof cmd,
					 "XAUTHORITY='%.700s' import -display %.15s -window "
					 "0x%x '%s' 2>/dev/null",
					 e->xauth, e->display, e->win, path);
			return system(cmd) == 0;
		}
		if (e->kind == EK_WAYLAND_BARE && e->freebsd) {
			/* grim, the compositor's own screenshot, with the socket and
			 * runtime directory sway made for it. */
			char drv[900], run[900], disp[300], remote[1000];
			snprintf(drv, sizeof drv, "%s/fenestal-drive", e->home);
			if (!bare_wayland_env(e->dest, drv, run, sizeof run, disp,
								  sizeof disp))
				return false;
			snprintf(remote, sizeof remote, "%.700s/fnl-grim-%ld.png", run,
					 (long)getpid());
			char cmd[5000], qd[700];
			sh_word(qd, sizeof qd, e->dest);
			snprintf(cmd, sizeof cmd,
					 "ssh -n %s %s "
					 "'XDG_RUNTIME_DIR=%.700s WAYLAND_DISPLAY=%.100s grim "
					 "%.900s' >/dev/null 2>&1 && "
					 "scp -q %s %.300s:%.900s '%.900s'",
					 ssh_opts(e->dest), qd, run, disp, remote,
					 ssh_opts(e->dest), e->dest, remote, path);
			const bool got = system(cmd) == 0;
			remote_rm(e, qd, remote);
			return got;
		}
		if (e->kind == EK_WAYLAND_BARE) {
			/* weston's own screenshooter writes the file there. */
			char remote[300];
			snprintf(remote, sizeof remote, "/tmp/fnl-weston-%ld.png",
					 (long)getpid());
			char cmd[2400], qd[700];
			sh_word(qd, sizeof qd, e->dest);
			snprintf(cmd, sizeof cmd,
					 "ssh -n %s %s "
					 "'XDG_RUNTIME_DIR=/run/user/$(id -u) "
					 "WAYLAND_DISPLAY=wayland-fenestal weston-screenshooter "
					 "%.200s' >/dev/null 2>&1 && "
					 "scp -q %s %.400s:%.200s '%s'",
					 ssh_opts(e->dest), qd, remote, ssh_opts(e->dest),
					 e->dest, remote, path);
			const bool got = system(cmd) == 0;
			remote_rm(e, qd, remote);
			return got;
		}
		/* A KMS window is the output: the frame the library read back is
		 * the one page-flipped in the copy path, and the screen itself is
		 * what root reads off the scanout. */
		if (e->kind == EK_KMS_BARE)
			return env_display_shot(e, path);
		return env_shot(e, path);
	}
	/* The Screenshot portal, one call: it has no session to keep, and a
	 * round takes a handful of pictures. */
	char own[1024];
	if (!self_dir(own, sizeof own))
		return false;
	char cmd[2400];
	snprintf(cmd, sizeof cmd, "%s/portal --screenshot '%s' >/dev/null 2>&1",
			 own, path);
	const int rc = system(cmd);
	return rc == 0;
}

double env_black_pct(Env *e, int top, int edge)
{
	if (!e->x11 || !e->win || top < 0 || edge < 6)
		return -1.0;
	const unsigned t = (unsigned)top, g = (unsigned)edge;
	int            x = 0, y = 0;
	unsigned       w = 0, h = 0;
	if (!env_rect(e, &x, &y, &w, &h) || w < g + 8 || h < t + g + 8)
		return -1.0;
	/* Five rows through the strip along the right, then three through the
	 * one along the bottom. */
	int black[2] = { 0, 0 }, tot[2] = { 0, 0 };
	for (unsigned k = 0; k < 8; k++) {
		const int      low = k >= 5;
		const unsigned yy  = low ? h - g + g * (2 * (k - 5) + 1) / 6
								 : t + (h - g - t) * (k + 1) / 6;
		unsigned char *row = NULL;
		unsigned       n = 0, stride = 0;
		if (!x11q_row(e->x11, e->win, yy, &row, &n, &stride))
			return -1.0;
		/* `n` is pixels and `stride` a pixel's bytes: a 16-bit screen's are
		 * not a byte a channel, and are not read. */
		if (stride < 3 || n < g) {
			free(row);
			return -1.0;
		}
		for (unsigned i = low ? 0 : n - g; i < n; i += low ? 7 : 1) {
			const unsigned char *q = row + (size_t)i * stride;
			tot[low]++;
			black[low] += q[0] < 12 && q[1] < 12 && q[2] < 12;
		}
		free(row);
	}
	const double right  = 100.0 * black[0] / (double)tot[0];
	const double bottom = 100.0 * black[1] / (double)tot[1];
	return right > bottom ? right : bottom;
}

bool env_frame_extents(Env *e, int out[4])
{
	if (!e->x11 || !e->win)
		return false;
	return x11q_frame_extents(e->x11, e->win, out);
}

bool env_reparented(Env *e, bool *framed, unsigned *fw, unsigned *fh)
{
	if (!e->x11 || !e->win)
		return false;
	return x11q_reparented(e->x11, e->win, framed, fw, fh);
}

bool env_wm_class(Env *e, char *instance, size_t n, char *cls, size_t m)
{
	if (!e->x11 || !e->win)
		return false;
	return x11q_wm_class(e->x11, e->win, instance, n, cls, m);
}

bool env_keysyms(Env *e, unsigned keycode, unsigned *lo, unsigned *hi)
{
	if (!e->x11)
		return false;
	return x11q_keysyms(e->x11, keycode, lo, hi);
}

bool env_set_keysyms(Env *e, unsigned keycode, unsigned lo, unsigned hi)
{
	if (!e->x11)
		return false;
	return x11q_set_keysym(e->x11, keycode, lo, hi);
}

void env_console_keyboard(Env *e, char layout[64], char variant[64],
						  char options[64])
{
	layout[0] = variant[0] = options[0] = '\0';
	if (e->remote && e->dest[0])
		bare_console_keyboard(e->dest, layout, variant, options);
}

bool env_force_output(Env *e, const char *name, const char *state)
{
	if (!e->remote || !e->dest[0] || !name || !*name)
		return false;
	/* The connector's name as the kernel spells it (HDMI-A-1): it is a
	 * path in root's shell there, which a quote would not keep inside
	 * /sys/class/drm. */
	for (const char *p = name; *p; p++)
		if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
			  (*p >= '0' && *p <= '9') || *p == '-'))
			return false;
	if (strcmp(state, "off") && strcmp(state, "on") && strcmp(state, "detect"))
		return false;
	char script[700];
	snprintf(script, sizeof script,
			 "for f in /sys/class/drm/card*-%s/status; do %secho %s > \"$f\"; "
			 "done",
			 name,
			 strcmp(state, "detect") ? "" : "[ -e \"$f\" ] || continue; ",
			 state);
	/* A connector gone from every card -- unbound, or moved to another
	 * driver since it was forced -- has nothing to put back: skipped, or
	 * one stale record would fail every bring-up after it. */
	char *out = NULL;
	int   rc  = -1;
	const bool ran = bare_root_sh(e->dest, script, &out, &rc);
	free(out);
	return ran && rc == 0;
}

bool env_force_output_heard(Env *e, const char *name, const char *state,
							double wait)
{
	if (!e->remote || !e->dest[0] || !name || !*name)
		return false;
	for (const char *p = name; *p; p++)
		if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
			  (*p >= '0' && *p <= '9') || *p == '-'))
			return false;
	if (strcmp(state, "off") && strcmp(state, "on") && strcmp(state, "detect"))
		return false;
	/* The window is the write's own moment and no longer: an event the
	 * write causes is milliseconds away, where drm sends "change" events of
	 * its own at odd moments -- a monitor's power state, another
	 * connector's probe -- and a long window took one of those as an
	 * answer. For the same reason an event from before the write does not
	 * count: the kernel's timestamps are /proc/uptime's, and the write's
	 * reading is taken just after it. */
	char script[900];
	snprintf(script, sizeof script,
			 "t=$(mktemp /tmp/fenestal-uevent.XXXXXX) || exit 1; "
			 "timeout %g udevadm monitor -k -s drm > \"$t\" 2>&1 & m=$!; "
			 "sleep 0.5; for f in /sys/class/drm/card*-%s/status; do "
			 "echo %s > \"$f\"; done; u=$(cut -d' ' -f1 /proc/uptime); "
			 "sleep %g; kill $m 2>/dev/null; wait $m 2>/dev/null; "
			 "echo \"UPTIME $u\"; grep '^KERNEL\\[' \"$t\"; rm -f \"$t\"",
			 0.5 + wait + 2.0, name, state, wait);
	char *out = NULL;
	int   rc  = -1;
	const bool ran = bare_root_sh(e->dest, script, &out, &rc);
	double wrote = -1.0;
	int    heard = 0;
	if (ran && out) {
		for (const char *p = out; *p;) {
			const char *e2 = strchr(p, '\n');
			const size_t len = e2 ? (size_t)(e2 - p) : strlen(p);
			if (len > 7 && !strncmp(p, "UPTIME ", 7))
				wrote = strtod(p + 7, NULL);
			else if (len > 7 && !strncmp(p, "KERNEL[", 7) && wrote >= 0) {
				const double at = strtod(p + 7, NULL);
				/* 0.3 s of slack: the write, the event and the
				 * reading of the clock are three syscalls, and the
				 * kernel's stamp is the event's own. */
				if (at >= wrote - 0.3 && at <= wrote + wait)
					heard++;
			}
			p = e2 ? e2 + 1 : p + len;
		}
	}
	free(out);
	return heard > 0;
}

bool env_log(Env *e, Str *out)
{
	out->p   = NULL;
	out->n   = 0;
	out->cap = 0;
	if (e->remote_log[0] && e->dest[0]) {
		char cmd[1800], qd[700];
		sh_word(qd, sizeof qd, e->dest);
		snprintf(cmd, sizeof cmd,
				 "%sssh -n %s %s 'cat %.240s' 2>/dev/null",
				 ssh_bound(SSH_BOUND_S), ssh_opts(e->dest), qd,
				 e->remote_log);
		int rc = -1;
		return sh_run(cmd, out, &rc) && rc == 0;
	}
	FILE *f = fopen(e->log_path, "rb");
	if (!f)
		return false;
	char buf[4096];
	size_t got;
	while ((got = fread(buf, 1, sizeof buf, f)) > 0)
		str_add(out, buf, got);
	fclose(f);
	return out->n > 0;
}

long env_log_size(Env *e)
{
	if (e->remote_log[0] && e->dest[0]) {
		char cmd[1800], qd[700];
		sh_word(qd, sizeof qd, e->dest);
		snprintf(cmd, sizeof cmd,
				 "%sssh -n %s %s 'wc -c < %.240s' 2>/dev/null",
				 ssh_bound(SSH_BOUND_S), ssh_opts(e->dest), qd,
				 e->remote_log);
		Str        o  = { 0 };
		int        rc = -1;
		const long n  = sh_run(cmd, &o, &rc) && rc == 0 && o.p
							? strtol(o.p, NULL, 10)
							: 0;
		str_free(&o);
		return n > 0 ? n : 0;
	}
	struct stat st;
	return stat(e->log_path, &st) == 0 ? (long)st.st_size : 0;
}

bool env_log_from(Env *e, long from, Str *out)
{
	out->p   = NULL;
	out->n   = 0;
	out->cap = 0;
	if (from < 0)
		from = 0;
	if (e->remote_log[0] && e->dest[0]) {
		/* tail counts from one, and a log the run has not written yet
		 * answers nothing rather than failing. */
		char cmd[1800], qd[700];
		sh_word(qd, sizeof qd, e->dest);
		snprintf(cmd, sizeof cmd,
				 "%sssh -n %s %s 'tail -c +%ld %.240s' "
				 "2>/dev/null",
				 ssh_bound(SSH_BOUND_S), ssh_opts(e->dest), qd, from + 1,
				 e->remote_log);
		int rc = -1;
		return sh_run(cmd, out, &rc) && rc == 0;
	}
	FILE *f = fopen(e->log_path, "rb");
	if (!f)
		return false;
	if (fseek(f, from, SEEK_SET) != 0) {
		fclose(f);
		return false;
	}
	char   buf[4096];
	size_t got;
	while ((got = fread(buf, 1, sizeof buf, f)) > 0)
		str_add(out, buf, got);
	fclose(f);
	return out->n > 0;
}

bool env_display_shot(Env *e, const char *path)
{
	if (!e->remote || !e->dest[0] || !e->there[0] || e->freebsd)
		return false;
	char dir[900];
	snprintf(dir, sizeof dir, "%s", e->there);
	char *slash = strrchr(dir, '/');
	if (slash)
		*slash = '\0';
	/* The output the window is on, which the first CRTC lit need not be:
	 * the console can still be on another. */
	Str  s     = { 0 };
	char outname[64] = "";
	if (state_json_of(e, &s)) {
		Str v = { 0 };
		if (json_str_at(s.p ? s.p : "", "output", &v) && v.p)
			snprintf(outname, sizeof outname, "%.60s", v.p);
		str_free(&v);
	}
	str_free(&s);
	char remote[300], local[400];
	snprintf(remote, sizeof remote, "/tmp/fenestal-scanout-%ld.ppm",
			 (long)getpid());
	snprintf(local, sizeof local, "%s.ppm", path);
	char script[900];
	snprintf(script, sizeof script,
			 "'%.600s/kms_grab'%s%s > %.200s", dir,
			 outname[0] ? " --output " : "", outname, remote);
	char *said = NULL;
	int   rc   = -1;
	const bool ran = bare_root_sh(e->dest, script, &said, &rc);
	free(said);
	if (!ran || rc != 0)
		return false;
	char scp[1600];
	snprintf(scp, sizeof scp, "scp -q %s '%.400s:%.200s' '%.300s'",
			 ssh_opts(e->dest), e->dest, remote, local);
	const bool got = system(scp) == 0;
	/* Removed as root, who wrote it: in /tmp, sticky, the account cannot. */
	char rm[300];
	snprintf(rm, sizeof rm, "rm -f %.240s", remote);
	char *rm_said = NULL;
	(void)bare_root_sh(e->dest, rm, &rm_said, NULL);
	free(rm_said);
	if (!got)
		return false;
	/* ImageMagick takes the PPM to the PNG every picture check reads. */
	char conv[1600];
	snprintf(conv, sizeof conv, "convert '%.300s' '%.300s' 2>/dev/null",
			 local, path);
	const bool ok = system(conv) == 0;
	if (!ok)
		rename(local, path);
	else
		remove(local);
	return ok || access(path, R_OK) == 0;
}

static void ok_strip(char *said)
{
	if (!strncmp(said, "ok ", 3))
		memmove(said, said + 3, strlen(said + 3) + 1);
	else if (!strcmp(said, "ok"))
		said[0] = '\0';
}

bool env_layout_get(Env *e, char *out, size_t n)
{
	out[0] = '\0';
	if (!e->agent)
		return false;
	char said[256];
	if (!agent_ask(e->agent, said, sizeof said, "layout"))
		return false;
	ok_strip(said);
	/* Windows answers "hex", macOS "com.apple.keylayout.US": the first
	 * word is either. */
	char *sp = strchr(said, ' ');
	if (sp)
		*sp = '\0';
	/* A name cut short is not the layout: no answer rather than a wrong
	 * one. */
	if (snprintf(out, n, "%s", said) >= (int)n) {
		out[0] = '\0';
		return false;
	}
	return out[0] != '\0';
}

bool env_layout_load(Env *e, const char *name, char *hkl, size_t n, bool *had)
{
	if (had)
		*had = false;
	if (!e->agent)
		return false;
	char said[256];
	if (!agent_ask(e->agent, said, sizeof said, "layoutload %.200s", name))
		return false;
	ok_strip(said);
	char handle[64] = "", was[8] = "";
	if (sscanf(said, "%63s %7s", handle, was) < 1)
		return false;
	snprintf(hkl, n, "%s", handle);
	if (had)
		*had = !strcmp(was, "1");
	return hkl[0] != '\0';
}

bool env_layout_switch(Env *e, const char *hkl)
{
	if (!e->agent)
		return false;
	char said[256];
	if (!agent_ask(e->agent, said, sizeof said, "layoutask %.200s", hkl))
		return false;
	/* The request is the window's to honour: asked until it says so. */
	const double end = mono() + 3.0;
	char         now[64];
	while (mono() < end) {
		if (env_layout_get(e, now, sizeof now) && !strcmp(now, hkl))
			return true;
		nap(0.05);
	}
	return false;
}

void env_layout_drop(Env *e, const char *hkl)
{
	if (!e->agent)
		return;
	char said[256];
	(void)agent_ask(e->agent, said, sizeof said, "layoutdrop %.200s", hkl);
}

/* ---- a hand -------------------------------------------------------------- */

static bool pointer_now(Env *e, double *x, double *y)
{
	Str s = { 0 };
	if (!state_json_of(e, &s)) {
		str_free(&s);
		return false;
	}
	double v[4];
	int    got = state_read_pairs(s.p ? s.p : "", "pointer_pt", v, 2);
	str_free(&s);
	if (got != 2)
		return false;
	*x = v[0];
	*y = v[1];
	return true;
}

static bool aim_at(Env *e, double wx, double wy);

/* Whether a step of the hand's put the pointer on the window: its echo says
 * it was entered or moved over. */
static bool hand_landed(Env *e, double dx, double dy)
{
	const long m = env_mark(e);
	if (!hands_move(e->hands, dx, dy))
		return false;
	const double end = mono() + 0.06;
	while (mono() < end) {
		env_events(e, 20, NULL);
		const char *since = env_since(e, m);
		if (strstr(since, "EV enter") || strstr(since, "EV motion"))
			return true;
	}
	return false;
}

/* The pointer brought back onto the window from wherever it went. A window
 * hears of the pointer only while it is over it, so once the pointer has
 * left -- for the other monitor, the top bar, or where an earlier round left
 * it -- an aim by the last place reported moves a pointer nothing reports.
 * mutter clamps a motion whose end is on no monitor to the monitor the
 * pointer is on, so a long one up and left is a known corner; from it, rows
 * across the layout in steps of half the window's width, each step one
 * motion, find it wherever it is: a step ending on another monitor crosses
 * to it. A row's step down is a quarter of the window's height, since a row
 * ending on a shorter monitor is clamped to its bottom. False where a time
 * bound passed and the window never said. */
static bool find_window(Env *e)
{
	Str s = { 0 };
	if (!e->hands || !state_json_of(e, &s)) {
		str_free(&s);
		return false;
	}
	double win[2] = { 0, 0 }, out[2] = { 0, 0 };
	const bool sized =
		state_read_pairs(s.p ? s.p : "", "window_pt", win, 2) == 2 &&
		state_read_pairs(s.p ? s.p : "", "output_pt", out, 2) == 2;
	str_free(&s);
	if (!sized || win[0] < 8 || win[1] < 8 || out[0] < 8 || out[1] < 8)
		return false;
	const double sx = win[0] / 2 * e->gain, sy = win[1] / 4 * e->gain;
	const double reach = (2 * out[0] + 2000) * e->gain;
	const int    cols  = (int)(reach / sx) + 1;
	const int    rows  = (int)(out[1] * e->gain / sy) + 1;
	if (hand_landed(e, -20000, -20000))
		return true;
	const double end = mono() + 40.0;
	for (int r = 0; r < rows && mono() < end; r++) {
		const double way = r % 2 ? -1.0 : 1.0;
		for (int c = 0; c < cols && mono() < end; c++)
			if (hand_landed(e, way * sx, 0))
				return true;
		if (hand_landed(e, 0, sy))
			return true;
	}
	return false;
}

/* Put the pointer at a window point: the X server reads back both, so an X
 * window aims by arithmetic; a Wayland one steers by the application's own
 * report, which is all it has and needs nothing else. An aim that the
 * window does not answer has lost the pointer, which find_window() brings
 * back once before the aim is taken again. */
bool env_move_to(Env *e, double wx, double wy)
{
	if (e->agent || !e->hands)
		return aim_at(e, wx, wy);
	if (aim_at(e, wx, wy))
		return true;
	return find_window(e) && aim_at(e, wx, wy);
}

static bool aim_at(Env *e, double wx, double wy)
{
	if (e->agent) {
		int      x = 0, y = 0;
		unsigned w = 0, h = 0;
		if (!env_rect(e, &x, &y, &w, &h))
			return false;
		Str s = { 0 };
		double scale120 = 120;
		if (state_json_of(e, &s))
			scale120 = json_num_at(s.p ? s.p : "", "scale120", 120);
		str_free(&s);
		/* The desktop's pixels on Windows; a Mac's agent answers and warps
		 * in points, which the aim is in already. */
		const double sc =
			agent_windows_p(e->agent) ? scale120 / 120.0 : 1.0;
		const int tx = (int)(x + wx * sc), ty = (int)(y + wy * sc);
		if (!agent_warp(e->agent, tx, ty))
			return false;
		nap(0.06);
		int px = 0, py = 0;
		return env_pointer(e, &px, &py) && abs(px - tx) <= 2 &&
			   abs(py - ty) <= 2;
	}
	if (!e->hands)
		return false;
	if (e->x11 && e->win && env_has(e, CAP_SERVER_RECT)) {
		int x = 0, y = 0;
		unsigned w = 0, h = 0;
		if (!env_rect(e, &x, &y, &w, &h))
			return false;
		Str s = { 0 };
		double scale120 = 120;
		if (state_json_of(e, &s))
			scale120 = json_num_at(s.p ? s.p : "", "scale120", 120);
		str_free(&s);
		const double g   = scale120 / 120.0;
		const double tx  = x + wx * g;
		const double ty  = y + wy * g;
		/* A bare server is warped: core protocol, no XTEST, and exact
		 * where a forwarded libinput accelerates a relative pointer. */
		if (e->remote) {
			if (!x11q_warp(e->x11, e->win, (int)(wx * g), (int)(wy * g)))
				return false;
			nap(0.06);
			int px = 0, py = 0;
			return x11q_pointer(e->x11, &px, &py) &&
				   abs(px - (int)tx) <= 2 && abs(py - (int)ty) <= 2;
		}
		const double per  = xwayland_scale();
		const double damp = 1.0;
		for (int i = 0; i < 8; i++) {
			int px = 0, py = 0;
			if (!x11q_pointer(e->x11, &px, &py))
				break;
			const double dx = tx - px, dy = ty - py;
			if (fabs(dx) <= 1.0 && fabs(dy) <= 1.0)
				return true;
			if (!hands_move(e->hands, dx * damp / per, dy * damp / per))
				return false;
			nap(0.06);
		}
		return false;
	}
	double px = 0, py = 0;
	for (int i = 0; i < 8; i++) {
		if (!pointer_now(e, &px, &py))
			return false;
		const double dx = wx - px, dy = wy - py;
		if (fabs(dx) <= 1.5 && fabs(dy) <= 1.5)
			return true;
		if (!hands_move(e->hands, dx * e->gain, dy * e->gain))
			return false;
		double qx = px, qy = py;
		const double end = mono() + 0.8;
		while (mono() < end) {
			if (!pointer_now(e, &qx, &qy))
				break;
			if (fabs(qx - px) > 0.5 || fabs(qy - py) > 0.5)
				break;
			nap(0.03);
		}
		if (fabs(qx - px) <= 0.5 && fabs(qy - py) <= 0.5) {
			hands_move(e->hands, -dx * e->gain * 0.5,
					   -dy * e->gain * 0.5);
			nap(0.1);
			if (!pointer_now(e, &qx, &qy))
				return false;
			if (fabs(qx - px) <= 0.5 && fabs(qy - py) <= 0.5)
				return false;
		}
	}
	return fabs(px - wx) <= 2.0 && fabs(py - wy) <= 2.0;
}

/* Whether the window under test has the keyboard: the X server's focus and
 * the manager's together, or the library's own `active` on Wayland. Nothing
 * is typed unless it is, so a round cannot type into a window that is not
 * the one it drives. */
static bool ours(Env *e)
{
	if (e->x11 && e->win)
		return x11q_focused(e->x11, e->win);
	Str s = { 0 };
	bool a = false;
	if (state_json_of(e, &s))
		a = json_bool_at(s.p ? s.p : "", "active", false);
	str_free(&s);
	return a;
}

static bool guard(Env *e)
{
	if (e->agent) {
		/* The laptop's desktop has a hand of its own: nothing is typed
		 * unless the window under test has the keyboard, as this desk's
		 * rounds ask. */
		Str  s = { 0 };
		bool a = false;
		if (state_json_of(e, &s))
			a = json_bool_at(s.p ? s.p : "", "active", false);
		str_free(&s);
		if (a)
			return true;
		agent_ask(e->agent, NULL, 0, "focus");
		const double end = mono() + 2.0;
		while (mono() < end) {
			s = (Str){ 0 };
			a = false;
			if (state_json_of(e, &s))
				a = json_bool_at(s.p ? s.p : "", "active", false);
			str_free(&s);
			if (a)
				return true;
			nap(0.05);
		}
		fprintf(stderr, "stress: the window under test does not have the "
						"keyboard, so no key was sent\n");
		return false;
	}
	/* A bare machine has one window and no desktop to type into, but its
	 * uinput keys go wherever the machine sends them: to the console's VT
	 * -- a root shell on schenker -- once a KMS program has gone, and to
	 * whatever has the focus on a server. So the program must answer
	 * first, through its port, which a dead one does not; then on X11 the
	 * key must go to its window, and on weston the window must be active.
	 * The pointer is put back inside the X window first: with PointerRoot
	 * focus, a key goes to the window under it. */
	if (e->remote) {
		Str  s       = { 0 };
		bool answers = state_json_of(e, &s) && s.n > 0;
		bool active  = answers &&
					  json_bool_at(s.p ? s.p : "", "active", false);
		str_free(&s);
		if (!answers) {
			fprintf(stderr, "stress: the program under test does not "
							"answer, so no key was sent\n");
			return false;
		}
		if (e->x11 && e->win) {
			int      x = 0, y = 0, px = 0, py = 0;
			unsigned w = 0, h = 0;
			if (env_rect(e, &x, &y, &w, &h) &&
				x11q_pointer(e->x11, &px, &py) &&
				(px < x || px >= x + (int)w || py < y ||
				 py >= y + (int)h))
				x11q_warp(e->x11, e->win, (int)w / 2, (int)h / 2);
			const double end = mono() + 2.0;
			while (!x11q_keys_to(e->x11, e->win) && mono() < end) {
				x11q_focus(e->x11, e->win);
				nap(0.05);
			}
			if (x11q_keys_to(e->x11, e->win))
				return true;
		} else if (e->kind != EK_WAYLAND_BARE || active) {
			return true;
		} else {
			/* Waited for, as X11's focus is: one answer read as the
			 * opening's frames settle said inactive on fpbox's sway with
			 * the window focused all along (2026-12-02), and the F11 it
			 * held back put every fullscreen check a key out of step. */
			const double end = mono() + 2.0;
			while (mono() < end) {
				nap(0.05);
				s = (Str){ 0 };
				const bool now =
					state_json_of(e, &s) &&
					json_bool_at(s.p ? s.p : "", "active", false);
				str_free(&s);
				if (now)
					return true;
			}
		}
		fprintf(stderr, "stress: the window under test does not have the "
						"keyboard, so no key was sent\n");
		return false;
	}
	if (ours(e))
		return true;
	if (!env_focus(e))
		return false;
	const double end = mono() + 2.0;
	while (mono() < end) {
		if (ours(e))
			return true;
		nap(0.05);
	}
	fprintf(stderr, "stress: the window under test does not have the "
					"keyboard, so no key was sent\n");
	return false;
}

bool env_key(Env *e, const char *name, bool down)
{
	const int code = hands_evdev(name);
	return code >= 0 && env_key_code(e, code, down);
}

bool env_tap(Env *e, const char *name)
{
	const int code = hands_evdev(name);
	return code >= 0 && env_tap_code(e, code);
}

bool env_key_code(Env *e, int evdev, bool down)
{
	if (e->agent) {
		if (down && !guard(e))
			return false;
		return agent_key(e->agent, evdev, down);
	}
	if (!e->hands)
		return false;
	if (down && !guard(e))
		return false;
	return hands_key(e->hands, evdev, down);
}

bool env_tap_code(Env *e, int evdev)
{
	if ((!e->agent && !e->hands) || !guard(e))
		return false;
	if (!e->agent)
		return hands_tap_key(e->hands, evdev, 0.05);
	/* Let go as hands_tap_key() lets go, whatever became of the press. */
	const bool down = agent_key(e->agent, evdev, true);
	if (down)
		nap(0.05);
	return agent_key(e->agent, evdev, false) && down;
}

bool env_button(Env *e, int code, bool down)
{
	if (e->agent)
		return agent_button(e->agent, code, down);
	return e->hands && hands_button(e->hands, code, down);
}

bool env_press(Env *e, bool down)
{
	return env_button(e, 0x110, down);
}

bool env_rel(Env *e, double dx, double dy)
{
	if (e->agent) {
		/* A Mac's pointer moves by absolute CGEvents: a relative one only
		 * carries the deltas a captured pointer reads. With a button held,
		 * the agent posts a dragged event, so this is the drag too. */
		if (!agent_windows_p(e->agent)) {
			int x = 0, y = 0;
			if (!env_pointer(e, &x, &y))
				return false;
			return agent_warp(e->agent, (int)(x + dx), (int)(y + dy));
		}
		return agent_nudge(e->agent, dx, dy);
	}
	return e->hands && hands_move(e->hands, dx, dy);
}

bool env_drag(Env *e, double x0, double y0, double x1, double y1, int steps)
{
	if (steps < 1)
		steps = 1;
	/* The portal's or uinput's: an agent's pointer is not moved in window
	 * points by a gain. */
	if (!e->hands || !env_move_to(e, x0, y0))
		return false;
	/* Let go of a press that failed too: it may only be late. */
	if (!env_button(e, 0x110, true)) {
		(void)env_button(e, 0x110, false);
		return false;
	}
	nap(0.05);
	for (int i = 1; i <= steps; i++) {
		if (!hands_move(e->hands, (x1 - x0) * e->gain / steps,
						(y1 - y0) * e->gain / steps)) {
			(void)env_button(e, 0x110, false);
			return false;
		}
		nap(0.02);
	}
	nap(0.05);
	return env_button(e, 0x110, false);
}

int env_scrub(Env *e, double x0, double y0, double dx, double dy,
			  double seconds, int steps, bool (*tick)(void *), void *ctx)
{
	if (steps < 1)
		steps = 1;
	/* Nothing is pressed where the aim did not land: a window over the corner
	 * would be what is dragged about. */
	if (!env_move_to(e, x0, y0) || !env_press(e, true))
		return -1;
	nap(0.08);
	const double end  = mono() + seconds;
	bool         stop = false;
	int          legs = 0;
	while (mono() < end && !stop) {
		/* Each leg out has its leg back, so the time is looked at only
		 * where a leg pair has ended and the window is where it began. */
		for (int way = 1; way >= -1 && !stop; way -= 2) {
			for (int i = 0; i < steps; i++) {
				if (!env_rel(e, way * dx * e->gain / steps,
							 way * dy * e->gain / steps)) {
					(void)env_press(e, false);
					return -1;
				}
				nap(0.02);
				if (tick && !tick(ctx)) {
					/* The caller's stop: the button comes up and the
					 * border with it. */
					stop = true;
					break;
				}
			}
			if (!stop)
				legs++;
		}
	}
	nap(0.08);
	if (!env_press(e, false))
		return -1;
	nap(0.4);
	return legs;
}

bool env_scroll(Env *e, int axis, int steps)
{
	if (e->agent) {
		(void)axis;
		return agent_wheel(e->agent, steps);
	}
	return e->hands && hands_scroll(e->hands, axis, steps);
}

/* The first "EV touch <what>" since `mark`, and where it was: the place a
 * touch landed, as the program reports it. */
static bool touch_seen(Env *e, long mark, const char *what, double *x,
					   double *y)
{
	char want[32];
	snprintf(want, sizeof want, "EV touch %s ", what);
	const double end = mono() + 4.0;
	for (;;) {
		const char *s  = env_since(e, mark);
		const char *at = s ? strstr(s, want) : NULL;
		if (at && sscanf(at + strlen(want), "%*d %lf %lf", x, y) == 2)
			return true;
		if (mono() >= end)
			return false;
		env_events(e, 100, want);
	}
}

bool env_touch_fit(Env *e, char *why, size_t n)
{
	e->touch_fit = false;
	if (!e->hands) {
		snprintf(why, n, "no hands");
		return false;
	}
	/* Two points near the screen's middle, where a window a server placed
	 * on its own is likeliest to be, far enough apart to measure and near
	 * enough to land in a small one. Each is a tap on what lies there. */
	static const double F[2] = { 0.45, 0.55 };
	double x[2] = { 0.0, 0.0 }, y[2] = { 0.0, 0.0 };
	for (int i = 0; i < 2; i++) {
		const long m = env_mark(e);
		if (!hands_touch(e->hands, 0, F[i], F[i])) {
			snprintf(why, n, "the hands have no touchscreen");
			return false;
		}
		const bool seen = touch_seen(e, m, "down", &x[i], &y[i]);
		(void)hands_lift(e->hands, 0);
		double ux, uy;
		(void)touch_seen(e, m, "up", &ux, &uy);
		/* The pointer's release follows the up: read here, or it is the
		 * next check's. */
		env_quiet(e, 0.3, 2.0);
		if (!seen) {
			snprintf(why, n,
					 "a touch at %.2f of the screen did not reach the window",
					 F[i]);
			return false;
		}
		/* Not a double tap: the second is the click interval away. */
		nap(0.6);
	}
	if (fabs(x[1] - x[0]) < 4.0 || fabs(y[1] - y[0]) < 4.0) {
		snprintf(why, n, "two touches landed %.0f,%.0f apart", x[1] - x[0],
				 y[1] - y[0]);
		return false;
	}
	e->touch_ax  = (x[1] - x[0]) / (F[1] - F[0]);
	e->touch_bx  = x[0] - e->touch_ax * F[0];
	e->touch_ay  = (y[1] - y[0]) / (F[1] - F[0]);
	e->touch_by  = y[0] - e->touch_ay * F[0];
	e->touch_fit = true;
	return true;
}

bool env_touch(Env *e, int slot, double wx, double wy)
{
	if (!e->hands || !e->touch_fit)
		return false;
	const double fx = (wx - e->touch_bx) / e->touch_ax;
	const double fy = (wy - e->touch_by) / e->touch_ay;
	if (!(fx >= 0.0 && fx <= 1.0 && fy >= 0.0 && fy <= 1.0))
		return false;
	return hands_touch(e->hands, slot, fx, fy);
}

bool env_lift(Env *e, int slot)
{
	return e->hands && hands_lift(e->hands, slot);
}

bool env_palm(Env *e, int slot)
{
	return e->hands && hands_palm(e->hands, slot);
}

bool env_pad(Env *e, bool on)
{
	return e->hands && hands_pad(e->hands, on);
}

bool env_pad_button(Env *e, int code, bool down)
{
	return e->hands && hands_pad_button(e->hands, code, down);
}

bool env_pad_axis(Env *e, int code, double v)
{
	return e->hands && hands_pad_axis(e->hands, code, v);
}

bool env_rumble(Env *e, HandsRumble *r)
{
	return e->hands && hands_rumble(e->hands, r);
}

/* Until the echo has said nothing for `pause`, or `timeout` has passed. The
 * lines read are kept in envlog, so a check after it sees what arrived. */
bool env_quiet(Env *e, double pause, double timeout)
{
	const double end  = mono() + timeout;
	double       last = mono();
	while (mono() < end) {
		const char *got = env_events(e, 100, NULL);
		if (got && *got)
			last = mono();
		else if (mono() - last >= pause)
			return true;
		nap(0.05);
	}
	return mono() - last >= pause;
}

long env_mark(Env *e)
{
	return (long)e->evlog.n;
}

const char *env_since(Env *e, long mark)
{
	if (!e->evlog.p || mark < 0 || (size_t)mark > e->evlog.n)
		return "";
	return e->evlog.p + mark;
}

const char *env_events(Env *e, int wait_ms, const char *until)
{
	char args[256];
	const long at = (long)e->evlog.n;
	if (until)
		snprintf(args, sizeof args, "{\"wait_ms\":%d,\"until\":\"%s\"}",
				 wait_ms, until);
	else
		snprintf(args, sizeof args, "{\"wait_ms\":%d}", wait_ms);
	const char *t = mcp_call(&e->port, "events", args);
	if (!t || !*t || !strcmp(t, "no events"))
		return "";
	/* The port's word that `until` did not come is no event, and it quotes
	 * the text waited for: kept, it would end the next wait for that text
	 * and be counted as the event. */
	static const char NONE[] = "(no event with '";
	for (const char *p = t; *p;) {
		const char *nl  = strchr(p, '\n');
		const size_t ln = nl ? (size_t)(nl - p) + 1 : strlen(p);
		if (strncmp(p, NONE, sizeof NONE - 1) != 0)
			str_add(&e->evlog, p, ln);
		p += ln;
	}
	if (!e->evlog.p)
		return "";
	if (e->evlog.p && e->evlog.n && e->evlog.p[e->evlog.n - 1] != '\n')
		str_addc(&e->evlog, '\n');
	return e->evlog.p + at;
}

/* ---- the clipboard's other program -------------------------------------- */

/* The other program's machine: this desk's xclip, or the bare X server's
 * through the same ssh and the cookie it was started with. */
static bool clip_prefix(Env *e, char *out, size_t n)
{
	out[0] = '\0';
	if (!e->remote)
		return true;
	if (e->kind != EK_X11_BARE)
		return false;
	snprintf(out, n, "DISPLAY=:9 XAUTHORITY=%.500s/fenestal-drive/xauth ",
			 e->home);
	return true;
}

bool env_clipboard_ready(Env *e)
{
	if (e->agent)
		return true;
	char pre[900];
	if (!clip_prefix(e, pre, sizeof pre))
		return false;
	if (!e->remote) {
		Str  o  = { 0 };
		int  st = -1;
		const bool has = sh_run("command -v xclip >/dev/null 2>&1", &o, &st) &&
						 st == 0;
		str_free(&o);
		return has;
	}
	return sh_ok(e->dest, "command -v xclip >/dev/null 2>&1");
}

bool env_clipboard_put(Env *e, const char *text)
{
	if (e->agent)
		return agent_clip_put(e->agent, text);
	char pre[900];
	if (!clip_prefix(e, pre, sizeof pre))
		return false;
	char path[] = "/tmp/fnl-clip-XXXXXX";
	const int fd = mkstemp(path);
	if (fd < 0)
		return false;
	const size_t n = strlen(text);
	if (write(fd, text, n) != (ssize_t)n) {
		close(fd);
		remove(path);
		return false;
	}
	close(fd);
	bool ok = false;
	if (e->remote) {
		/* In the foreground and in the background of the shell, its
		 * descriptors detached: an xclip that stays to serve the selection
		 * must not hold the ssh channel open. Its pid comes back, so
		 * env_clipboard_done() ends that xclip alone. */
		char script[1600];
		snprintf(script, sizeof script,
				 "f=$(mktemp) && cat >\"$f\" && exec 3<\"$f\" && rm -f "
				 "\"$f\" && { %.800s xclip -quiet -i -selection clipboard "
				 "<&3 >/dev/null 2>&1 3<&- & } && echo $!",
				 pre);
		char cmd[3200];
		snprintf(cmd, sizeof cmd,
				 "%sssh %s %.400s '%s' < '%.700s' 2>/dev/null",
				 ssh_bound(SSH_BOUND_S), ssh_opts(e->dest), e->dest, script,
				 path);
		FILE *p = popen(cmd, "r");
		if (p) {
			char pid[64] = "";
			if (fgets(pid, sizeof pid, p)) {
				const int v = atoi(pid);
				if (v > 0 && e->nclip < (int)(sizeof e->clip_pids /
											  sizeof e->clip_pids[0]))
					e->clip_pids[e->nclip++] = v;
				ok = v > 0;
			}
			pclose(p);
		}
	} else {
		char cmd[1000];
		snprintf(cmd, sizeof cmd,
				 "xclip -selection clipboard -i '%s' >/dev/null 2>&1 &",
				 path);
		ok = system(cmd) == 0;
	}
	/* xclip keeps the text itself; the file is this call's. */
	nap(0.2);
	remove(path);
	return ok;
}

char *env_clipboard_get(Env *e)
{
	if (e->agent)
		return agent_clip_get(e->agent);
	char pre[900];
	if (!clip_prefix(e, pre, sizeof pre))
		return NULL;
	if (e->remote) {
		char script[1200];
		snprintf(script, sizeof script, "%.800s xclip -selection clipboard -o "
										"2>/dev/null", pre);
		char *out = NULL;
		int   rc  = -1;
		if (!bare_sh(e->dest, script, &out, &rc) || rc != 0) {
			free(out);
			return NULL;
		}
		return out;
	}
	Str o  = { 0 };
	int st = -1;
	if (!sh_run("xclip -selection clipboard -o 2>/dev/null", &o, &st))
		return NULL;
	if (st != 0) {
		str_free(&o);
		return NULL;
	}
	char *out = o.p ? strdup(o.p) : NULL;
	str_free(&o);
	return out;
}

void env_clipboard_done(Env *e)
{
	if (e->agent) {
		agent_clip_put(e->agent, "");
		return;
	}
	if (!e->remote) {
		(void)env_clipboard_put(e, "");
		return;
	}
	/* Each by its pid, and only the ones this round started: the account's
	 * own xclip is not ours to end. */
	for (int i = 0; i < e->nclip; i++) {
		char cmd[80];
		snprintf(cmd, sizeof cmd, "kill %d 2>/dev/null", e->clip_pids[i]);
		char *out = NULL;
		int   rc  = -1;
		bare_sh(e->dest, cmd, &out, &rc);
		free(out);
	}
	e->nclip = 0;
}

/* ---- the process table --------------------------------------------------- */

static char **environ_of(void)
{
	return environ;
}
