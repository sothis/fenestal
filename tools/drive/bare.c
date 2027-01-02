/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The bare machines' matrix for `round`: bare.h says what this is. POSIX's
 * ssh and scp are how a machine is reached; a Windows round drives its own
 * window, so this is empty there.
 */
#include "bare.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)

bool bare_dest(const char *name, char *dest, size_t n)
{
	snprintf(dest, n, "%s", name);
	return false;
}

bool bare_sh(const char *dest, const char *script, char **out, int *rc)
{
	(void)dest;
	(void)script;
	if (out)
		*out = NULL;
	if (rc)
		*rc = -1;
	return false;
}

bool bare_sh_for(const char *dest, const char *script, int seconds,
				 char **out, int *rc)
{
	(void)seconds;
	return bare_sh(dest, script, out, rc);
}

bool bare_root_sh(const char *dest, const char *script, char **out, int *rc)
{
	(void)dest;
	(void)script;
	if (out)
		*out = NULL;
	if (rc)
		*rc = -1;
	return false;
}

void bare_console_keyboard(const char *dest, char layout[64],
						   char variant[64], char options[64])
{
	(void)dest;
	layout[0] = variant[0] = options[0] = '\0';
}

void bare_root(const char *dest, char *out, size_t n)
{
	snprintf(out, n, "root@%s", dest);
}

bool bare_home(const char *dest, char *out, size_t n)
{
	(void)dest;
	(void)n;
	out[0] = '\0';
	return false;
}

bool bare_line_env(const char *name, char *out, size_t n)
{
	(void)name;
	(void)n;
	if (out)
		out[0] = '\0';
	return false;
}

bool bare_listed(const char *name)
{
	(void)name;
	return false;
}

bool bare_status(const char *name)
{
	(void)name;
	return false;
}

bool bare_facts(const char *dest)
{
	(void)dest;
	return false;
}

bool bare_stage(const char *name, const char *variant, char *there, size_t n)
{
	(void)name;
	(void)variant;
	(void)there;
	(void)n;
	return false;
}

bool bare_setup(const char *name)
{
	(void)name;
	return false;
}

bool bare_first(char *name, size_t n)
{
	(void)name;
	(void)n;
	return false;
}

bool bare_arch(const char *dest, char *out, size_t n)
{
	(void)dest;
	(void)out;
	(void)n;
	return false;
}

void bare_tree_name(const char *name, const char *tree, char *out, size_t n)
{
	(void)name;
	snprintf(out, n, "%s", tree);
}

bool bare_send(const char *name, const char *local, const char *label,
			   const char *variant, char *there, size_t n)
{
	(void)name;
	(void)local;
	(void)label;
	(void)variant;
	(void)there;
	(void)n;
	return false;
}

int bare_run_stream(const char *name, const char *command, const char *prog,
					double seconds)
{
	(void)name;
	(void)command;
	(void)prog;
	(void)seconds;
	return -1;
}

bool bare_up(const char *name)
{
	(void)name;
	return false;
}

bool bare_down(const char *name)
{
	(void)name;
	return false;
}

bool bare_console_blink(const char *name, bool quiet)
{
	(void)name;
	(void)quiet;
	return false;
}

bool bare_weston(const char *name)
{
	(void)name;
	return false;
}

bool bare_driver_move(const char *name, const char *driver)
{
	(void)name;
	(void)driver;
	return false;
}

void bare_tsan_supp(const char *root, char *path, size_t n)
{
	snprintf(path, n, "%s/tsan.supp", root);
}

#else

#include <sys/stat.h>
#include <unistd.h>

#include "fetchlib.h"
#include "mcp_client.h"
#include "platform.h"
#include "tree.h"

/* What differs between the three systems a machine may run: the
 * package names, how one asks whether a package is there and its version,
 * how one installs what is missing, the paths, and where --setup fetches
 * debug info. */
typedef struct {
	const char *key;
	const char *has;
	const char *version;
	const char *versions[3]; /* xorg, weston, mesa */
	const char *packages;
	const char *install; /* the packages follow */
	const char *refused; /* what to do where it says no, or empty */
	const char *xorg;    /* the server's own path there */
	const char *debuginfod;
} Distro;

static const Distro DISTROS[] = {
	{ "debian",
	  "dpkg-query -W -f '${Status}' \"$1\" 2>/dev/null | grep -q 'ok installed'",
	  "dpkg-query -W -f '${Version}' \"$1\" 2>/dev/null",
	  { "xserver-xorg-core", "weston", "mesa-vulkan-drivers" },
	  "xserver-xorg-core xauth x11-xserver-utils libvulkan1 "
	  "mesa-vulkan-drivers vulkan-tools vulkan-validationlayers xclip weston "
	  "xkb-data",
	  "DEBIAN_FRONTEND=noninteractive apt-get install -y "
	  "--no-install-recommends",
	  "",
	  "/usr/lib/xorg/Xorg",
	  "https://debuginfod.debian.net" },
	{ "freebsd",
	  "pkg info -e \"$1\" >/dev/null 2>&1",
	  "pkg query \"%v\" \"$1\" 2>/dev/null",
	  { "xorg-server", "sway", "mesa-dri" },
	  "xorg-server xauth xrandr setxkbmap xkbcomp xkeyboard-config "
	  "vulkan-loader mesa-dri vulkan-tools vulkan-validation-layers xclip "
	  "sway xwayland grim seatd libinput drm-kmod drm_info",
	  "pkg install -y",
	  "",
	  "/usr/local/bin/Xorg",
	  "" },
	{ "arch",
	  "pacman -Q \"$1\" >/dev/null 2>&1",
	  "pacman -Q \"$1\" 2>/dev/null | cut -d' ' -f2",
	  { "xorg-server", "weston", "mesa" },
	  "xorg-server xorg-xauth xorg-xrandr xorg-setxkbmap xorg-xkbcomp "
	  "vulkan-icd-loader vulkan-swrast vulkan-tools vulkan-validation-layers "
	  "xclip weston xkeyboard-config",
	  /* From the package database of the machine's last update, never a
	   * fresh one (-Sy): that installs a package newer than the libraries
	   * beside it, a partial upgrade, which Arch does not support. Nor -Syu,
	   * which can take the running kernel's modules away: when a machine is
	   * updated is its owner's to say. */
	  "pacman -S --needed --noconfirm",
	  "the packages are taken from the machine's last update, and what the "
	  "mirrors no longer have of it cannot be: update it (pacman -Syu, and a "
	  "restart where the kernel moved), then ask for the setup again",
	  "/usr/lib/Xorg",
	  "https://debuginfod.archlinux.org" },
};

/* The places a round's server and its helpers are. */
#define DISPLAY_NO 9
#define VT BARE_VT
#define WAYLAND_SOCKET "wayland-fenestal"
#define GPU_DRIVER_THERE "/usr/local/sbin/fenestal-gpu-driver"
#define GPU_DRIVER_SOCKET "/run/fenestal-gpu-driver.sock"
#define GPU_DRIVER_GROUP "fenestal-gpu"
#define DRIVE_DIR "fenestal-drive"
#define XORG_UNIT "fenestal-xorg"
#define WESTON_UNIT "fenestal-weston"
#define VT_SAVED "vt-saved"

/* The console's keyboard, XKB* names to values:
 * Debian's /etc/default/keyboard, else systemd's /etc/vconsole.conf, which
 * is Arch's. What weston.ini and Xorg's keymap are given. */
typedef struct {
	char model[64], layout[64], variant[64], options[64];
} Keyboard;
static void keyboard_read(const char *dest, Keyboard *kb);

/* A string quoted for a shell: single quotes around it, each of its own
 * turned into the `'\''` a single-quoted string takes. */
static void shq(char *out, size_t n, const char *s)
{
	/* Whole or not at all: a word cut short, its quote left open, would run
	 * as some other command. An empty word in its place fails where it is
	 * used, and is said. */
	size_t need = 3;
	for (const char *p = s; *p; p++)
		need += *p == '\'' ? 4 : 1;
	if (need > n) {
		fprintf(stderr, "bare: a word of %zu bytes is over the %zu its "
						"buffer holds, and is left empty\n",
				strlen(s), n);
		snprintf(out, n, "''");
		return;
	}
	size_t at = 0;
	out[at++] = '\'';
	for (; *s; s++) {
		if (*s == '\'') {
			memcpy(out + at, "'\\''", 4);
			at += 4;
		} else {
			out[at++] = *s;
		}
	}
	out[at++] = '\'';
	out[at]   = '\0';
}

/* The start of a script of root's that reads or writes root's own directory
 * (bare.h): `$d` is it, made where it is not there. Its own mode and no
 * umask, which a server started further on would keep. */
#define ROOT_D "d=$HOME/" BARE_ROOT_DIR "; mkdir -p -m 700 \"$d\" && "

/* sway stopped, as root, `%s` the staging directory quoted: sway first, and
 * its supervisor given three seconds to go by itself before it is told to.
 * seatd-launch ends the seatd it made when sway exits; a TERM that reaches
 * it sooner leaves that seatd -- root's, which the account cannot signal --
 * holding the supervisor's log pipe, so daemon(8) never exits, its pidfile
 * stays locked and the next start is refused with "process already running"
 * (fpbox, 2026-12-01: a round a day later still met it). What is left of
 * that seatd goes last, by the arguments seatd-launch gives it and no other
 * seatd has. The pidfile outlives a reboot, so the pid is signalled only
 * while it is still a daemon(8), and it is the account's file, so what it
 * holds is a number or nothing: root's kill takes its words. */
/* Xorg stopped, as root, on FreeBSD: the
 * server's pid daemon(8) wrote (-p), only while that is still the server --
 * the pidfile outlives a reboot, and its number is another process's by then
 * -- and any server left after it. Then waited for, up to ten seconds: a
 * server still going holds the DRM master, and a KMS program opened in that
 * time is refused the display. XLibre takes a second to close its input
 * devices and outputs (fpbox, 2026-12-05). */
#define XORG_STOP                                                          \
	"p=$(cat \"$HOME/" BARE_ROOT_DIR "/xorg.pid\" 2>/dev/null); "          \
	"if [ -n \"$p\" ] && "                                                 \
	"[ \"$(ps -o comm= -p $p 2>/dev/null)\" = Xorg ]; then "               \
	"kill $p 2>/dev/null; fi; "                                            \
	"pkill -x Xorg 2>/dev/null; "                                          \
	"i=0; while pgrep -x Xorg >/dev/null && [ $i -lt 100 ]; do "           \
	"sleep 0.1; i=$((i+1)); done; "

#define SWAY_STOP                                                          \
	"pkill -x sway 2>/dev/null; "                                          \
	"sp=$(cat %s/sway-super.pid 2>/dev/null); "                            \
	"case $sp in *[!0-9]*) sp= ;; esac; "                                  \
	"if [ -n \"$sp\" ] && "                                                \
	"[ \"$(ps -o comm= -p $sp 2>/dev/null)\" = daemon ]; then "            \
	"i=0; while kill -0 $sp 2>/dev/null && [ $i -lt 30 ]; do "             \
	"sleep 0.1; i=$((i+1)); done; kill $sp 2>/dev/null; fi; "              \
	"pkill -f '^seatd -n ' 2>/dev/null; true"

/* tsan.supp and tsan-lavapipe.supp as one file, under tsan.supp's name in
 * build/drive: TSAN_OPTIONS takes one, and a bare machine's ThreadSanitizer
 * is told both -- the second is what lavapipe and Mesa's own threads do
 * there, which this desk's GPU never shows. The joined file's path, or the
 * plain tsan.supp's where it could not be written. */
static void tsan_supp_joined(const char *root, char *path, size_t n)
{
	char dir[1100], a[1100], b[1100];
	snprintf(dir, sizeof dir, "%.1000s/build/drive", root);
	snprintf(a, sizeof a, "%.1000s/tsan.supp", root);
	snprintf(b, sizeof b, "%.1000s/tsan-lavapipe.supp", root);
	snprintf(path, n, "%s", a);
	mkdir(dir, S_IRWXU | S_IRGRP | S_IXGRP | S_IROTH | S_IXOTH);
	char joined[1200];
	snprintf(joined, sizeof joined, "%s/tsan.supp", dir);
	FILE *out = fopen(joined, "wb");
	if (!out)
		return;
	bool ok = true;
	const char *const src[2] = { a, b };
	for (int i = 0; i < 2 && ok; i++) {
		FILE *in = fopen(src[i], "rb");
		if (!in) {
			ok = false;
			break;
		}
		char   buf[4096];
		size_t got;
		while ((got = fread(buf, 1, sizeof buf, in)) > 0)
			if (fwrite(buf, 1, got, out) != got)
				ok = false;
		fclose(in);
		if (fputc('\n', out) == EOF)
			ok = false;
	}
	if (fclose(out) != 0)
		ok = false;
	if (ok)
		snprintf(path, n, "%s", joined);
}

void bare_tsan_supp(const char *root, char *path, size_t n)
{
	tsan_supp_joined(root, path, n);
}

/* A command run on the machine over ssh, its standard output into `out`
 * (grown), the exit status out, ended after `seconds`. False where ssh
 * could not be run. */
static bool ssh_capture_for(const char *dest, const char *script,
							int seconds, Str *out, int *rc)
{
	/* The script whole, however long, and ssh's stdin closed: it is the
	 * harness's own otherwise, and ssh would read from it. */
	const size_t qn = 4 * strlen(script) + 3;
	char        *quoted = malloc(qn);
	char         qdest[1100];
	if (!quoted)
		return false;
	shq(quoted, qn, script);
	shq(qdest, sizeof qdest, dest);
	Str cmd = { 0 };
	str_addf(&cmd, "%sssh -n %s %s ", ssh_bound(seconds), ssh_opts(dest),
			 qdest);
	str_adds(&cmd, quoted);
	free(quoted);
	const bool ran = sh_run(cmd.p, out, rc);
	str_free(&cmd);
	return ran;
}

/* The same within SSH_BOUND_S: every question a round asks a machine, a
 * server's start among them, is answered in seconds, and one that is not
 * would hold the round for good. */
static bool ssh_capture(const char *dest, const char *script, Str *out,
						int *rc)
{
	return ssh_capture_for(dest, script, SSH_BOUND_S, out, rc);
}

/* The same, a script read from a local file on standard input -- the GPU
 * driver's installer is one -- and a bound on the whole of it: an install is
 * minutes of the machine's own network, not its patience. */
static bool ssh_stream(const char *dest, const char *script, int timeout_s,
					   const char *stdin_path, Str *out, int *rc)
{
	const size_t qn = 4 * strlen(script) + 3;
	char        *quoted = malloc(qn);
	char         qdest[1100], in[1100] = "";
	if (!quoted)
		return false;
	shq(quoted, qn, script);
	shq(qdest, sizeof qdest, dest);
	if (stdin_path) {
		char q[1024];
		shq(q, sizeof q, stdin_path);
		snprintf(in, sizeof in, " < %s", q);
	}
	Str cmd = { 0 };
	if (timeout_s > 0)
		str_addf(&cmd, "timeout %d ", timeout_s);
	str_addf(&cmd, "ssh %s%s %s ", stdin_path ? "" : "-n ", ssh_opts(dest),
			 qdest);
	str_adds(&cmd, quoted);
	str_adds(&cmd, in);
	free(quoted);
	const bool ran = sh_run(cmd.p, out, rc);
	str_free(&cmd);
	return ran;
}

/* What system a machine runs, as the stage names the tree it takes: the
 * four driven over ssh -- Linux and FreeBSD (the bare machines), macOS and
 * Windows. */
typedef enum {
	SYS_UNKNOWN,
	SYS_LINUX,
	SYS_FREEBSD,
	SYS_MAC,
	SYS_WINDOWS
} System;

/* The tree a processor's programs come from, defined with the staging. */
static const char *tree_for(System sys, const char *arch, unsigned *machine);

static System system_ask(const char *dest)
{
	Str  o  = { 0 };
	int  rc = -1;
	System s = SYS_UNKNOWN;
	if (ssh_capture(dest, "uname -s", &o, &rc) && rc == 0 && o.p) {
		if (strstr(o.p, "Darwin"))
			s = SYS_MAC;
		else if (strstr(o.p, "Linux"))
			s = SYS_LINUX;
		else if (strstr(o.p, "FreeBSD"))
			s = SYS_FREEBSD;
	}
	str_free(&o);
	if (s != SYS_UNKNOWN)
		return s;
	/* cmd is the shell there, and a `cmd /c` inside it comes back with the
	 * ssh wrapper's own quote on it ("'ver\"' is not recognized"): the
	 * variable cmd sets is asked instead. */
	o = (Str){ 0 };
	if (ssh_capture(dest, "set OS", &o, &rc) && rc == 0 && o.p &&
		strstr(o.p, "Windows_NT"))
		s = SYS_WINDOWS;
	str_free(&o);
	return s;
}

/* Asked once a machine: it does not change under a process of ours, and a
 * round asks several times. No answer is asked again. */
static System system_of(const char *dest)
{
	static struct {
		char   dest[300];
		System sys;
	} known[32];
	static int nknown;
	for (int i = 0; i < nknown; i++)
		if (!strcmp(known[i].dest, dest))
			return known[i].sys;
	const System s = system_ask(dest);
	if (s != SYS_UNKNOWN && strlen(dest) < sizeof known[0].dest &&
		nknown < (int)(sizeof known / sizeof known[0])) {
		snprintf(known[nknown].dest, sizeof known[0].dest, "%s", dest);
		known[nknown++].sys = s;
	}
	return s;
}

bool bare_root_sh(const char *dest, const char *script, char **out, int *rc)
{
	char root[300];
	bare_root(dest, root, sizeof root);
	Str  o = { 0 };
	int  r = -1;
	const bool ran = ssh_capture(root, script, &o, &r);
	if (out)
		*out = o.p;
	else
		str_free(&o);
	if (rc)
		*rc = r;
	return ran;
}

/* DISTROS' entry for a machine: Arch and what is built on it, and Debian for
 * everything else, as distro_of() reads /etc/os-release. */
static const Distro *distro_of(const char *os_release)
{
	/* ID= and ID_LIKE=, every word of them. */
	char  ids[512] = "";
	for (const char *p = os_release; *p;) {
		const bool id_like = !strncmp(p, "ID_LIKE=", 8);
		if (id_like || !strncmp(p, "ID=", 3)) {
			const char *v = p + (id_like ? 8 : 3);
			size_t      len = 0;
			if (*v == '"') {
				v++;
				len = strcspn(v, "\"");
			} else {
				len = strcspn(v, "\n");
			}
			if (strlen(ids) + len + 2 < sizeof ids) {
				strncat(ids, v, len);
				strcat(ids, " ");
			}
		}
		const char *nl = strchr(p, '\n');
		p = nl ? nl + 1 : p + strlen(p);
	}
	if (strstr(ids, "freebsd"))
		return &DISTROS[1];
	if (strstr(ids, "arch"))
		return &DISTROS[2];
	return &DISTROS[0];
}

/* The package list for the machine, as DISTROS has it. */
static void packages_of(const Distro *d, char *out, size_t n)
{
	snprintf(out, n, "%s", d->packages);
}

/* ---- the host file ------------------------------------------------------ */

static void hosts_path(char *out, size_t n)
{
	const char *state = getenv("XDG_STATE_HOME");
	const char *home  = getenv("HOME");
	if (state && *state)
		snprintf(out, n, "%s/fenestal/bare-hosts", state);
	else if (home && *home)
		snprintf(out, n, "%s/.local/state/fenestal/bare-hosts", home);
	else
		snprintf(out, n, "bare-hosts");
}

/* The destination a name's entry writes, in `text`, or false. */
static bool filed_dest(const char *text, const char *name, char *dest,
					   size_t n)
{
	size_t nl = strlen(name);
	for (const char *p = text; *p;) {
		const char *e = strchr(p, '\n');
		const char *line_end = e ? e : p + strlen(p);
		/* The comment and the words up to the first. */
		const char *hash = memchr(p, '#', (size_t)(line_end - p));
		const char *word_end = hash ? hash : line_end;
		if ((size_t)(word_end - p) > nl && !strncmp(p, name, nl) &&
			(p[nl] == ' ' || p[nl] == '\t')) {
			const char *q = p + nl;
			while (q < word_end && (*q == ' ' || *q == '\t'))
				q++;
			const char *w = q;
			while (q < word_end && *q != ' ' && *q != '\t')
				q++;
			if (q == w)
				break;
			snprintf(dest, n, "%.*s", (int)(q - w), w);
			return true;
		}
		p = e ? e + 1 : line_end;
	}
	return false;
}

/* The file's text, whole, or "". */
static void read_text(const char *path, char *out, size_t n)
{
	out[0] = '\0';
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	const size_t got = fread(out, 1, n - 1, f);
	out[got] = '\0';
	fclose(f);
}

bool bare_dest(const char *name, char *dest, size_t n)
{
	char file[512];
	hosts_path(file, sizeof file);
	char buf[8192];
	read_text(file, buf, sizeof buf);
	/* FNL_DRIVE_BARE names machines and destinations, comma between; a
	 * name without a destination takes the file's, and one the file does
	 * not have is its own. */
	const char *env = getenv("FNL_DRIVE_BARE");
	if (env && *env) {
		char tmp[8192];
		snprintf(tmp, sizeof tmp, "%s", env);
		for (char *p = tmp; *p;) {
			char *comma = strchr(p, ',');
			char *end   = comma ? comma : p + strlen(p);
			/* The entry's words: name, then maybe a destination (not a
			 * KEY=VALUE). */
			char *q = p;
			while (q < end && (*q == ' ' || *q == '\t'))
				q++;
			char *name_end = q;
			while (name_end < end && *name_end != ' ' && *name_end != '\t')
				name_end++;
			const size_t nl = (size_t)(name_end - q);
			if (nl == strlen(name) && !strncmp(q, name, nl)) {
				char *w = name_end;
				while (w < end && (*w == ' ' || *w == '\t'))
					w++;
				char *we = w;
				while (we < end && *we != ' ' && *we != '\t')
					we++;
				if (we > w && !memchr(w, '=', (size_t)(we - w))) {
					snprintf(dest, n, "%.*s", (int)(we - w), w);
					return true;
				}
				if (filed_dest(buf, name, dest, n))
					return true;
				snprintf(dest, n, "%s", name);
				return true;
			}
			p = comma ? comma + 1 : end;
		}
	}
	if (filed_dest(buf, name, dest, n))
		return true;
	snprintf(dest, n, "%s", name);
	return false;
}

/* The KEY=VALUE words of a machine's line -- after its name, its
 * destination and the kernel drivers -- as a program there is given them
 * (`MESA_*`, `LP_*`, `VK_*`): the line's own, from FNL_DRIVE_BARE or the
 * host file, each quoted for the shell and with a space after it. False
 * where the machine has none. */
bool bare_line_env(const char *name, char *out, size_t n)
{
	if (out)
		out[0] = '\0';
	char file[512];
	hosts_path(file, sizeof file);
	char buf[8192];
	read_text(file, buf, sizeof buf);
	Str got = { 0 };
	/* FNL_DRIVE_BARE's entries, comma between; then the file's line. */
	const char *env = getenv("FNL_DRIVE_BARE");
	const char *src[2] = { env && *env ? env : NULL, buf };
	for (int which = 0; which < 2 && !got.n; which++) {
		const char *text = src[which];
		if (!text || !*text)
			continue;
		char tmp[8192];
		snprintf(tmp, sizeof tmp, "%s", text);
		for (char *p = tmp; *p;) {
			/* A variable's entries are comma-separated and the file's
			 * one a line; the first word of either is a machine's name. */
			char *sep = which == 0 ? strchr(p, ',') : strchr(p, '\n');
			char *end = sep ? sep : p + strlen(p);
			char *q     = p;
			while (q < end && (*q == ' ' || *q == '\t'))
				q++;
			char *ne = q;
			while (ne < end && *ne != ' ' && *ne != '\t')
				ne++;
			if ((size_t)(ne - q) == strlen(name) && !strncmp(q, name,
															 ne - q))
				for (char *w = ne; w < end;) {
					while (w < end && (*w == ' ' || *w == '\t'))
						w++;
					/* A word runs to a blank outside quotes, as a
					 * shell's does: `FNL_GPU='GeForce GTX 1050'` is
					 * one, and its value whole. */
					char *we = w;
					char  wq = 0;
					for (; we < end && (wq || (*we != ' ' && *we != '\t'));
						 we++)
						if (!wq && (*we == '\'' || *we == '"'))
							wq = *we;
						else if (wq && *we == wq)
							wq = 0;
					const char *eq = memchr(w, '=', (size_t)(we - w));
					if (eq && we > w) {
						/* The value quoted and not the name: an
						 * assignment word with its name quoted is a
						 * command word, and the shell would look for a
						 * program named FOO=bar. The line's own quotes
						 * come off and a quote inside them is kept as
						 * one, so the value means what it did there. */
						str_add(&got, w, (size_t)(eq - w) + 1);
						str_adds(&got, "'");
						char vq = 0;
						for (const char *c = eq + 1; c < we; c++) {
							if (!vq && (*c == '\'' || *c == '"'))
								vq = *c;
							else if (vq && *c == vq)
								vq = 0;
							else if (*c == '\'')
								str_adds(&got, "'\\''");
							else
								str_add(&got, c, 1);
						}
						str_adds(&got, "' ");
					}
					w = we;
				}
			p = sep ? sep + 1 : end;
		}
	}
	if (!got.n || !out) {
		str_free(&got);
		return false;
	}
	snprintf(out, n, "%s", got.p);
	str_free(&got);
	return true;
}

bool bare_listed(const char *name)
{
	/* bare_dest()'s parsing and not a substring of the variable: an entry
	 * names the machine in its first word, and "n" or "json" is no machine
	 * because it is a letter of one. */
	char dest[256];
	return bare_dest(name, dest, sizeof dest);
}

/* ---- the status --------------------------------------------------------- */

/* The facts, with ver(), the distro's version command as the
 * function's body, and the three packages it asks after. */
#define FACTS \
	"ver() { %s; }\n" \
	". /etc/os-release; echo \"$PRETTY_NAME, kernel $(uname -r)\"\n" \
	"lscpu | sed -n 's/^Model name: *//p'\n" \
	"lspci | sed -n 's/^.*\\(VGA\\|3D\\|Display\\)[^:]*: //p'\n" \
	"for d in /sys/bus/pci/devices/*; do\n" \
	"    case $(cat $d/class) in 0x03*) ;; *) continue;; esac\n" \
	"    drv=$(readlink $d/driver || echo none)\n" \
	"    echo \"${d##*/}: kernel driver ${drv##*/}\"\n" \
	"done\n" \
	"awk '/^NVRM version/ { for (i = 1; i <= NF; i++) if ($i ~ /^[0-9]+\\./) {\n" \
	"    print \"nvidia \" $i; exit } }' /proc/driver/nvidia/version 2>/dev/null\n" \
	"echo \"xorg $(ver %s), weston $(ver %s), mesa $(ver %s)\"\n" \
	"if command -v vulkaninfo >/dev/null; then\n" \
	"    vulkaninfo --summary 2>/dev/null |\n" \
	"        sed -n 's/^[[:space:]]*deviceName *= */vulkan: /p'\n" \
	"fi\n" \
	"t=$(cat /sys/class/thermal/thermal_zone*/temp 2>/dev/null | sort -n | tail" \
	" -1)\n" \
	"echo \"${t:+$((t / 1000)) C, }up since $(uptime -s)\"\n" \

/* FreeBSD's, a format with no arguments: read off sysctl and kldstat where
 * Linux has lscpu and sysfs, and sway in place of weston. */
#define FACTS_BSD \
	"ver() { pkg query \"%%v\" \"$1\" 2>/dev/null; }\n" \
	". /etc/os-release 2>/dev/null; echo \"$PRETTY_NAME, kernel " \
	"$(uname -r)\"\nsysctl -n hw.model\n" \
	"for m in i915kms amdgpu nvidia-modeset; do " \
	"kldstat -m $m >/dev/null 2>&1 && echo \"$m loaded\"; done\n" \
	"echo \"xorg $(ver xorg-server), sway $(ver sway), " \
	"mesa $(ver mesa-dri)\"\n" \
	"if command -v vulkaninfo >/dev/null; then vulkaninfo " \
	"--summary 2>/dev/null | sed -n " \
	"'s/^[[:space:]]*deviceName *= */vulkan: /p'; fi\n" \
	"echo \"uptime: $(uptime | sed 's/^[[:space:]]*//')\"\n"

/* The status: every check made of what a round needs. */
#define STATUS \
	"has() { %s; }\n" \
	"for p in %s; do\n" \
	"    has \"$p\" || echo \"missing package: $p\"\n" \
	"done\n" \
	"if test -S /tmp/.X11-unix/X%d; then\n" \
	"    echo \"X server on :%d: up\"\n" \
	"else\n" \
	"    echo \"X server on :%d: down -- --up starts it, and a round does\"\n" \
	"fi\n" \
	"if test -S \"/run/user/$(id -u)/%s\"; then\n" \
	"    echo \"weston on VT %d: up\"\n" \
	"else\n" \
	"    echo \"weston: down -- --weston starts it, and a Wayland round does\"\n" \
	"fi\n" \
	"if grep -qs 0x10de /sys/bus/pci/devices/*/vendor; then\n" \
	"    if ! test -x %s; then\n" \
	"        echo \"no %s, so the library's FNL_GPU_DRIVER moves\" \\\n" \
	"             \"nothing -- --setup\"\n" \
	"    elif ! test -S %s; then\n" \
	"        echo \"no %s, so the library's FNL_GPU_DRIVER moves\" \\\n" \
	"             \"through sudo, and a move cut off leaves no driver --" \
	" --setup\"\n" \
	"    elif ! id -nG | grep -qw %s; then\n" \
	"        echo \"not in group %s, so the library's FNL_GPU_DRIVER\" \\\n" \
	"             \"moves through sudo -- --setup, and a new login\"\n" \
	"    fi\n" \
	"fi\n" \
	"id -nG | grep -qw input ||\n" \
	"    echo \"not in group input, so the KMS backend reads no device --" \
	" --setup\"\n" \
	"test -e /dev/uinput ||\n" \
	"    echo \"no /dev/uinput, so a Wayland or KMS round has no hands --" \
	" --setup\"\n" \
	"command -v weston-screenshooter >/dev/null ||\n" \
	"    echo \"no weston-screenshooter, so a Wayland round takes no picture\"\n" \
	"if pgrep -x 'xfwm4|openbox|mutter|kwin_x11|i3|fluxbox|twm|xfce4-session' \\\n" \
	"        >/dev/null; then\n" \
	"    echo \"a window manager is running, which this machine is for having" \
	" none\"\n" \
	"fi\n" \



/* Print `text` one indented line a line, skipping blank ones. */
static void print_indented(const char *text)
{
	const size_t n     = strlen(text) + 1;
	char        *shown = malloc(n);
	if (!shown)
		return;
	pf_shown(text, shown, n);
	for (const char *p = shown; *p;) {
		const char *e = strchr(p, '\n');
		const size_t len = e ? (size_t)(e - p) : strlen(p);
		if (len)
			printf("  %.*s\n", (int)len, p);
		p = e ? e + 1 : p + strlen(p);
	}
	free(shown);
}

/* What a machine said, for a line of this harness's own: pf_shown() of it
 * in a buffer the next call writes over, or `none` where it said nothing. */
static const char *said_of(const Str *s, const char *none)
{
	static char shown[2048];
	return s->p && *s->p ? pf_shown(s->p, shown, sizeof shown) : none;
}

/* `text` with its trailing newlines taken off, into `out`. */
static const char *trimmed(const char *text, char *out, size_t n)
{
	size_t len = strlen(text);
	while (len && (text[len - 1] == '\n' || text[len - 1] == '\r'))
		len--;
	if (len >= n)
		len = n - 1;
	memcpy(out, text, len);
	out[len] = '\0';
	return out;
}

/* The machine's driver libraries read by the staged helper
 * (tools/drive/buildids.c, built beside the round): `closed <name>` and
 * `info <build id> <name> <have|miss>` lines. False where the helper for
 * the machine's processor is not built. */
static bool buildids_run(const char *dest, Str *out, int timeout_s)
{
	Str arch = { 0 };
	int rc   = -1;
	if (!ssh_capture(dest, "uname -m", &arch, &rc) || rc != 0) {
		str_free(&arch);
		return false;
	}
	char  o[128] = "";
	trimmed(arch.p ? arch.p : "", o, sizeof o);
	str_free(&arch);
	unsigned    machine = 0;
	const char *tree    = tree_for(system_of(dest), o, &machine);
	if (!tree)
		return false;
	char self[1024], root[1024], tool[1200];
	if (!pf_self_dir(self, sizeof self))
		return false;
	snprintf(root, sizeof root, "%.1000s" TREE_UP, self);
	snprintf(tool, sizeof tool, "%s/build/%.*s/%s/release/build-ids", root,
			 TREE_PATH(tree));
	struct stat st;
	if (stat(tool, &st) != 0)
		return false;
	return ssh_stream(dest,
					  "t=$(mktemp /tmp/fnl-build-ids.XXXXXX) || exit 1; "
					  "cat > \"$t\" && chmod 700 \"$t\" && \"$t\" "
					  "2>/dev/null; r=$?; rm -f \"$t\"; exit $r",
					  timeout_s, tool, out, &rc) && rc == 0;
}

/* The GPU driver's helper for the machine `dest` names (tools/gpu_driver.c),
 * from the release tree its processor takes, into `out`; false, with `out`
 * the path looked for, where that tree has not built it. */
static bool gpu_driver_for(const char *dest, char *out, size_t n)
{
	Str arch = { 0 };
	int rc   = -1;
	out[0]   = '\0';
	if (!ssh_capture(dest, "uname -m", &arch, &rc) || rc != 0) {
		str_free(&arch);
		snprintf(out, n, "(the machine's processor: no answer)");
		return false;
	}
	char o[128] = "";
	trimmed(arch.p ? arch.p : "", o, sizeof o);
	str_free(&arch);
	unsigned    machine = 0;
	const char *tree    = tree_for(system_of(dest), o, &machine);
	char        self[1024];
	if (!tree || !pf_self_dir(self, sizeof self)) {
		snprintf(out, n, "(no tree for %s)", o);
		return false;
	}
	snprintf(out, n,
			 "%.1000s" TREE_UP "/build/%.*s/%s/release/fenestal-gpu-driver",
			 self, TREE_PATH(tree));
	struct stat st;
	return stat(out, &st) == 0;
}

/* One line of the harness's, indented under a status or not. */
#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void debugline(bool indent, const char *fmt, ...)
{
	char    buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (indent)
		print_indented(buf);
	else
		printf("%s\n", buf);
}

/* Whether `s` is a build id: bytes in hexadecimal, as many as there are
 * hashes of (gold's are 8, sha1's 20), and no more than buildids.c reads. It
 * is in a path in a script of root's there, and a program of the machine's
 * said it. */
static bool is_build_id(const char *s)
{
	const size_t n = strlen(s);
	return n >= 4 && n <= 98 && n % 2 == 0 &&
		   strspn(s, "0123456789abcdef") == n;
}

/* What a checker would lack of the machine's debug info, and, fetching,
 * each piece from the debuginfod server by build id -- the download is
 * this side's and the file's place is the machine's. As root by --setup,
 * as the account by --status. */
static void run_debuginfo(const char *dest, const char *server,
						  const char *mode, int timeout_s, bool indent)
{
	if (!server || !server[0])
		return;
	Str lines = { 0 };
	if (!buildids_run(dest, &lines, timeout_s)) {
		str_free(&lines);
		return;
	}
	const bool check = !strcmp(mode, "check");
	for (const char *p = lines.p; p && *p;) {
		const char  *e = strchr(p, '\n');
		const size_t l = e ? (size_t)(e - p) : strlen(p);
		char         line[1024];
		snprintf(line, sizeof line, "%.*s", (int)(l < sizeof line - 1
													 ? l
													 : sizeof line - 1),
				 p);
		char kind[16], v1[256], v2[128], have[16];
		const int got = sscanf(line, "%15s %255s %127s %15s", kind, v1,
							   v2, have);
		/* `closed <name>`; `info <build id> <name> <have|miss>`. */
		const char *base = got == 4 ? v2 : v1;
		const char *bid  = v1;
		if (got == 2 && !strcmp(kind, "closed")) {
			if (check)
				debugline(indent,
						  "%s is closed: no debug info anywhere, so a "
						  "checker names no frame in it",
						  base);
		} else if (got == 4 && !strcmp(kind, "info") &&
				   strcmp(have, "have")) {
			if (check) {
				debugline(indent,
						  "no debug info for %s, so a checker names no "
						  "frame in it -- --setup",
						  base);
			} else {
				char      url[4096], tmp[] = "/tmp/fnl-debug-XXXXXX";
				const int fd = is_build_id(bid) ? mkstemp(tmp) : -1;
				bool      ok = false;
				if (fd >= 0) {
					close(fd);
					snprintf(url, sizeof url, "%s/buildid/%s/debuginfo",
							 server, bid);
					ok = fetch_download(url, tmp);
				}
				if (ok) {
					/* Written beside its name and renamed into it: one cut
					 * short would stand at the name, taken for present by
					 * every check after it. */
					char put[700];
					snprintf(put, sizeof put,
							 "umask 022; d=/usr/lib/debug/.build-id/%.2s; "
							 "f=$d/%.96s.debug; "
							 "mkdir -p $d && cat > $f.part && "
							 "mv -f $f.part $f; r=$?; rm -f $f.part; "
							 "exit $r",
							 bid, bid + 2);
					Str oo = { 0 };
					int rc = -1;
					ok     = ssh_stream(dest, put, timeout_s, tmp, &oo, &rc) &&
						 rc == 0;
					str_free(&oo);
				}
				if (fd >= 0)
					unlink(tmp);
				if (ok)
					debugline(indent, "debug info for %s", base);
				else
					debugline(indent,
							  "no debug info for %s: the download or "
							  "the copy failed",
							  base);
			}
		}
		p = e ? e + 1 : p + l;
	}
	str_free(&lines);
}

bool bare_status(const char *name)
{
	char dest[256];
	const bool listed = bare_dest(name, dest, sizeof dest);
	printf("%s, as %s\n", name, dest);

	Str os = { 0 };
	int rc = -1;
	if (!ssh_capture(dest, "cat /etc/os-release", &os, &rc) || rc != 0) {
		fprintf(stderr, "status: %s: cannot reach it\n", name);
		str_free(&os);
		return false;
	}
	const Distro *d = distro_of(os.p ? os.p : "");
	str_free(&os);
	if (system_of(dest) == SYS_FREEBSD) {
		/* FreeBSD's facts, read off sysctl, pciconf
		 * and kldstat where Linux has lscpu and sysfs, and its status:
		 * no units, no /run/user and sway in place of weston. */
		char script[4200];
		snprintf(script, sizeof script, FACTS_BSD
				 "for p in %s; do pkg info -e \"$p\" >/dev/null 2>&1 || "
				 "echo \"missing package: $p\"; done\n"
				 "if test -S /tmp/.X11-unix/X%d; then echo \"X server on "
				 ":%d: up\"; else echo \"X server on :%d: down -- --up "
				 "starts it, and a round does\"; fi\n"
				 "if pgrep -x sway >/dev/null; then echo \"sway: up\"; "
				 "else echo \"sway: down -- --weston starts it, and a "
				 "Wayland round does\"; fi\n"
				 "id -nG | grep -qw input || echo \"not in group input, so "
				 "the KMS backend reads no device -- --setup\"\n"
				 "test -e /dev/uinput || echo \"no /dev/uinput, so a Wayland "
				 "or KMS round has no hands -- --setup\"\n"
				 "command -v grim >/dev/null || echo \"no grim, so a "
				 "Wayland round takes no picture\"\n"
				 "pgrep -x 'xfwm4|openbox|mutter|kwin_x11|i3|fluxbox|twm|"
				 "xfce4-session' >/dev/null && echo \"a window manager is "
				 "running, which this machine is for having none\"\n"
				 "echo \"no debuginfod serves FreeBSD's drivers: a checker "
				 "names no frame in one\"",
				 d->packages, DISPLAY_NO, DISPLAY_NO, DISPLAY_NO);
		Str out = { 0 };
		if (ssh_capture(dest, script, &out, &rc) && rc == 0)
			print_indented(out.p ? out.p : "");
		str_free(&out);
		printf("  a round drives it without being told: %s\n",
			   (listed || bare_listed(name))
				   ? "yes"
				   : "no -- --setup writes it into the host file");
		return true;
	}

	/* FACTS. */
	{
		char script[4096];
		snprintf(script, sizeof script, FACTS, d->version, d->versions[0],
				 d->versions[1], d->versions[2]);
		Str out = { 0 };
		if (ssh_capture(dest, script, &out, &rc) && rc == 0)
			print_indented(out.p ? out.p : "");
		str_free(&out);
	}
	/* STATUS. */
	{
		char pkgs[1024], script[8192];
		packages_of(d, pkgs, sizeof pkgs);
		snprintf(script, sizeof script, STATUS, d->has, pkgs, DISPLAY_NO,
				 DISPLAY_NO, DISPLAY_NO, WAYLAND_SOCKET, VT, GPU_DRIVER_THERE,
				 GPU_DRIVER_THERE, GPU_DRIVER_SOCKET, GPU_DRIVER_SOCKET,
				 GPU_DRIVER_GROUP, GPU_DRIVER_GROUP);
		Str out = { 0 };
		if (ssh_capture(dest, script, &out, &rc) && rc == 0)
			print_indented(out.p ? out.p : "");
		str_free(&out);
	}
	run_debuginfo(dest, d->debuginfod, "check", 0, true);
	printf("  a round drives it without being told: %s\n",
		   (listed || bare_listed(name))
			   ? "yes"
			   : "no -- --setup writes it into the host file");
	return true;
}

bool bare_facts(const char *dest)
{
	Str os = { 0 };
	int rc = -1;
	if (!ssh_capture(dest, "cat /etc/os-release", &os, &rc) || rc != 0) {
		str_free(&os);
		return false;
	}
	const Distro *d = distro_of(os.p ? os.p : "");
	str_free(&os);
	char script[4200];
	if (system_of(dest) == SYS_FREEBSD)
		snprintf(script, sizeof script, FACTS_BSD);
	else
		snprintf(script, sizeof script, FACTS, d->version, d->versions[0],
				 d->versions[1], d->versions[2]);
	Str        out = { 0 };
	const bool ok  = ssh_capture(dest, script, &out, &rc) && rc == 0;
	if (ok)
		print_indented(out.p ? out.p : "");
	str_free(&out);
	fflush(stdout);
	return ok;
}

/* ---- the servers -------------------------------------------------------- */

/* The account's DRIVE_DIR there: the server's cookie and weston's ini live
 * in it, as do the programs --stage sends. */
static bool there_of(const char *dest, char *there, size_t n)
{
	char home[400];
	if (!bare_home(dest, home, sizeof home))
		return false;
	snprintf(there, n, "%s/%s", home, DRIVE_DIR);
	return true;
}

/* The same machine as root: the destination with its user swapped. */
static void root_of(const char *dest, char *root, size_t n)
{
	const char *at = strrchr(dest, '@');
	snprintf(root, n, "root@%s", at ? at + 1 : dest);
}

void bare_root(const char *dest, char *out, size_t n)
{
	root_of(dest, out, n);
}

bool bare_home(const char *dest, char *out, size_t n)
{
	Str h  = { 0 };
	int rc = -1;
	out[0] = '\0';
	if (!ssh_capture(dest, "echo $HOME", &h, &rc) || rc != 0) {
		str_free(&h);
		return false;
	}
	const char *p = h.p ? h.p : "";
	size_t      l = strlen(p);
	while (l && (p[l - 1] == '\n' || p[l - 1] == '\r'))
		l--;
	/* One cut short is another directory. */
	if (l >= n)
		l = 0;
	memcpy(out, p, l);
	out[l] = '\0';
	str_free(&h);
	if (pf_plain_path(out))
		return true;
	fprintf(stderr, "%s names no home directory that is a plain path, and "
					"no other goes into a command\n", dest);
	out[0] = '\0';
	return false;
}

/* The number of the account there, in digits. Asked of root where the
 * destination names the account, and else of the account itself: it goes into
 * a command of root's and into the unit's User=, where 0 would be root. */
static bool uid_of(const char *dest, char *out, size_t n)
{
	const char *at = strrchr(dest, '@');
	Str         o  = { 0 };
	int         rc = -1;
	bool        ran;
	if (at && at > dest) {
		char root[520], user[256], q[1100], script[1200];
		snprintf(user, sizeof user, "%.*s", (int)(at - dest), dest);
		shq(q, sizeof q, user);
		snprintf(script, sizeof script, "id -u -- %s", q);
		root_of(dest, root, sizeof root);
		ran = ssh_capture(root, script, &o, &rc);
	} else {
		ran = ssh_capture(dest, "id -u", &o, &rc);
	}
	trimmed(o.p ? o.p : "", out, n);
	str_free(&o);
	if (ran && rc == 0 && out[0] >= '1' && out[0] <= '9' &&
		!out[strspn(out, "0123456789")])
		return true;
	out[0] = '\0';
	return false;
}

bool bare_sh_for(const char *dest, const char *script, int seconds,
				 char **out, int *rc)
{
	Str s = { 0 };
	if (out)
		*out = NULL;
	if (!ssh_capture_for(dest, script, seconds, &s, rc)) {
		str_free(&s);
		return false;
	}
	if (out)
		*out = s.p ? strdup(s.p) : strdup("");
	str_free(&s);
	return true;
}

bool bare_sh(const char *dest, const char *script, char **out, int *rc)
{
	return bare_sh_for(dest, script, SSH_BOUND_S, out, rc);
}

/* The cookie in `there`/xauth, made where the file has none: what the
 * server reads at its start and a program through XAUTHORITY. Made there, of
 * the machine's own random bytes, and given to xauth on its standard input:
 * an argument is in the process list, for every account of the machine's. */
static bool x_cookie(const char *dest, const char *there)
{
	char q[700], script[2400];
	shq(q, sizeof q, there);
	snprintf(script, sizeof script,
			 "mkdir -p %s && umask 077 && touch %s/xauth && "
			 "xauth -f %s/xauth list",
			 q, q, q);
	Str  out = { 0 };
	int  rc  = -1;
	bool made = false;
	if (ssh_capture(dest, script, &out, &rc) && rc == 0 && out.p &&
		strstr(out.p, "MIT-MAGIC-COOKIE-1"))
		made = true;
	str_free(&out);
	if (made)
		return true;
	snprintf(script, sizeof script,
			 "umask 077; "
			 "c=$(od -An -N16 -tx1 /dev/urandom | tr -d ' \\n'); "
			 "[ ${#c} = 32 ] && "
			 "printf 'add :%d MIT-MAGIC-COOKIE-1 %%s\\n' \"$c\" | "
			 "xauth -f %s/xauth source -",
			 DISPLAY_NO, q);
	out = (Str){ 0 };
	const bool added = ssh_capture(dest, script, &out, &rc) && rc == 0;
	str_free(&out);
	return added;
}

/* The server up: the unit active and its socket there
 * -- the unit as well as the socket, since a server that crashed
 * leaves its socket behind. FreeBSD has no unit, and the server daemon(8)
 * started is the second proof. */
static bool x_running(System sys, const char *root)
{
	char script[256];
	if (sys == SYS_FREEBSD)
		snprintf(script, sizeof script,
				 "test -S /tmp/.X11-unix/X%d && pgrep -x Xorg >/dev/null && "
				 "echo up",
				 DISPLAY_NO);
	else
		snprintf(script, sizeof script,
				 "systemctl is-active -q %s && test -S /tmp/.X11-unix/X%d && "
				 "echo up",
				 XORG_UNIT, DISPLAY_NO);
	Str  out = { 0 };
	int  rc  = -1;
	const bool up = ssh_capture(root, script, &out, &rc) && rc == 0 && out.p &&
					strstr(out.p, "up");
	str_free(&out);
	return up;
}

/* Xorg started as a transient unit: no
 * listening socket on TCP, no reset on the last client, the cookie's
 * authority file, and neither blanking nor DPMS, whose screen a paused
 * round would read as its own pixels. */
static bool x_start(System sys, const char *root, const char *xorg,
					const char *there)
{
	char q[700], script[4200];
	shq(q, sizeof q, there);
	Str  out = { 0 };
	int  rc  = -1;
	bool ok;
	if (sys == SYS_FREEBSD) {
		/* daemon(8) detaches the server from the ssh session and writes
		 * the pid --down kills; no VT is named, so Xorg takes the first
		 * free one and gives the console back itself on exit. */
		snprintf(script, sizeof script,
				 ROOT_D
				 "/usr/sbin/daemon -f -p \"$d/xorg.pid\" -o \"$d/xorg.log\" "
				 "%s :%d -nolisten tcp -noreset -auth %s/xauth "
				 "-configdir \"$d/xorg.conf.d\" -s 0 -dpms",
				 xorg, DISPLAY_NO, q);
		ok = ssh_capture(root, script, &out, &rc) && rc == 0;
	} else {
		snprintf(script, sizeof script,
				 ROOT_D
				 "exec systemd-run --unit=%s --collect --quiet %s :%d vt%d "
				 "-nolisten tcp -noreset -auth %s/xauth "
				 "-configdir \"$d/xorg.conf.d\" -s 0 -dpms",
				 XORG_UNIT, xorg, DISPLAY_NO, VT, q);
		ok = ssh_stream(root, script, 20, NULL, &out, &rc) && rc == 0;
	}
	if (!ok)
		fprintf(stderr, "up: Xorg would not start: %s\n",
				said_of(&out, "no answer"));
	str_free(&out);
	return ok;
}

/* Every connected output on, left to right from the primary, and every
 * disconnected one off, in one xrandr: with no desktop nobody decides where
 * a second monitor goes, and left to itself Xorg lights what was connected
 * when it started and leaves a monitor plugged in later dark. The layout a
 * round reads is this one, each time the server is asked for. */
static void x_arrange(const char *dest, const char *there)
{
	char q[700], script[1000];
	shq(q, sizeof q, there);
	snprintf(script, sizeof script, "DISPLAY=:%d XAUTHORITY=%s/xauth xrandr",
			 DISPLAY_NO, q);
	Str  out = { 0 };
	int  rc  = -1;
	if (!ssh_capture(dest, script, &out, &rc) || rc != 0 || !out.p) {
		str_free(&out);
		return;
	}
	char on[8][64], off[8][64], primary[64] = "";
	int  n_on = 0, n_off = 0;
	for (const char *p = out.p; *p && n_on < 8;) {
		char name[64], state[64], more[64];
		const char *e = strchr(p, '\n');
		more[0]       = '\0';
		const int got = sscanf(p, "%63s %63s %63s", name, state, more);
		if (got >= 2 && !strcmp(state, "connected")) {
			bool was_primary = got == 3 && !strcmp(more, "primary");
			snprintf(on[n_on++], sizeof on[0], "%s", name);
			if (was_primary)
				snprintf(primary, sizeof primary, "%s", name);
		} else if (got >= 2 && !strcmp(state, "disconnected") && n_off < 8) {
			snprintf(off[n_off++], sizeof off[0], "%s", name);
		}
		p = e ? e + 1 : p + strlen(p);
	}
	str_free(&out);
	if (!n_on)
		return;
	if (!primary[0])
		snprintf(primary, sizeof primary, "%s", on[0]);
	Str args = { 0 };
	str_addf(&args, "--output '%s' --auto --primary --pos 0x0", primary);
	char left[64];
	snprintf(left, sizeof left, "%.63s", primary);
	for (int i = 0; i < n_on; i++) {
		if (!strcmp(on[i], primary))
			continue;
		str_addf(&args, " --output '%s' --auto --right-of '%s'", on[i],
				 left);
		snprintf(left, sizeof left, "%.63s", on[i]);
	}
	for (int i = 0; i < n_off; i++)
		str_addf(&args, " --output '%s' --off", off[i]);
	snprintf(script, sizeof script, "DISPLAY=:%d XAUTHORITY=%s/xauth xrandr %s",
			 DISPLAY_NO, q, args.p ? args.p : "");
	str_free(&args);
	Str o = { 0 };
	int r = -1;
	ssh_capture(dest, script, &o, &r);
	str_free(&o);
}

bool bare_up(const char *name)
{
	char dest[256];
	bare_dest(name, dest, sizeof dest);
	printf("%s, as %s\n", name, dest);
	Str os = { 0 };
	int rc = -1;
	if (!ssh_capture(dest, "cat /etc/os-release", &os, &rc) || rc != 0) {
		fprintf(stderr, "up: %s: cannot reach it\n", name);
		return false;
	}
	const Distro *d = distro_of(os.p ? os.p : "");
	str_free(&os);
	const System sys = system_of(dest);
	char there[600], root[520];
	if (!there_of(dest, there, sizeof there)) {
		fprintf(stderr, "up: %s: no $HOME\n", name);
		return false;
	}
	root_of(dest, root, sizeof root);
	if (!x_cookie(dest, there)) {
		fprintf(stderr, "up: %s: no cookie in %s/xauth\n", name, there);
		return false;
	}
	/* The console's layout given to every keyboard the server opens: a
	 * device keeps the keymap it was made with, and the console's is not
	 * the server's default -- setxkbmap after the start changes the core
	 * keyboard alone, and the rounds type on a device. */
	{
		Keyboard kb;
		keyboard_read(dest, &kb);
		if (kb.layout[0]) {
			Str c = { 0 };
			str_adds(&c,
					 ROOT_D
					 "mkdir -p \"$d/xorg.conf.d\" && "
					 "cat > \"$d/xorg.conf.d/10-fenestal-keyboard.conf\" "
					 "<<'EOF'\n"
					 "Section \"InputClass\"\n"
					 "\tIdentifier \"fenestal keymap\"\n"
					 "\tMatchIsKeyboard \"on\"\n");
			if (kb.model[0])
				str_addf(&c, "\tOption \"XkbModel\" \"%s\"\n", kb.model);
			str_addf(&c, "\tOption \"XkbLayout\" \"%s\"\n", kb.layout);
			if (kb.variant[0])
				str_addf(&c, "\tOption \"XkbVariant\" \"%s\"\n",
						 kb.variant);
			if (kb.options[0])
				str_addf(&c, "\tOption \"XkbOptions\" \"%s\"\n",
						 kb.options);
			str_adds(&c, "EndSection\nEOF\n");
			if (sys == SYS_FREEBSD) {
				/* The video driver pinned beside it: a -configdir that
				 * drops the machine's own would leave Xorg
				 * autoselecting, and with xf86-video-intel installed
				 * that is the legacy DDX, whose GTT mapping i915
				 * faults on -- a kernel panic (2026-11-30, fpbox).
				 * TearFree with it, or lavapipe's noshm frames, drawn
				 * as they come, tear: XLibre's modesetting has it and
				 * xorg-server 21.1's does not, which ignores the option
				 * with a line in its log. DESIGN *And noshm tears unless
				 * the server is tear-free*. */
				str_adds(&c,
						 "cat > \"$d/xorg.conf.d/10-fenestal-video.conf\" "
						 "<<'EOF'\n"
						 "Section \"Device\"\n"
						 "\tIdentifier \"fenestal-modesetting\"\n"
						 "\tDriver \"modesetting\"\n"
						 "\tOption \"TearFree\" \"true\"\n"
						 "EndSection\nEOF\n");
			}
			Str o = { 0 };
			int r = -1;
			ssh_capture(root, c.p ? c.p : "true", &o, &r);
			str_free(&o);
			str_free(&c);
		}
	}
	bool was = x_running(sys, root);
	/* FreeBSD's Xorg may already be up from another round or another
	 * harness's start, and the console's layout reaches a device only
	 * through the InputClass our -configdir carries: a server started
	 * without it keeps the default, and the round's keys would type that
	 * legend. It is restarted for ours. */
	if (was && sys == SYS_FREEBSD) {
		/* The server's own command line, by its pid: `ps -axo args`
		 * would match the shell running this very check, whose words
		 * are the pattern -- it did, and the server was never restarted
		 * (2026-11-30). */
		Str o = { 0 };
		int r = -1;
		const bool ours =
			ssh_capture(root,
						"p=$(pgrep -x Xorg | head -n1); [ -n \"$p\" ] && "
						"ps -ww -o args= -p \"$p\" | grep -qF -- "
						"\"-configdir $HOME/" BARE_ROOT_DIR "/xorg.conf.d\"",
						&o, &r) && r == 0;
		str_free(&o);
		if (!ours) {
			printf("  Xorg is not this round's: restarted for the "
				   "keyboard's layout\n");
			Str dd = { 0 };
			ssh_capture(root,
						"pkill -x Xorg 2>/dev/null; "
						"for i in 1 2 3 4 5 6 7 8 9 10; do "
						"pgrep -x Xorg >/dev/null || break; sleep 0.2; done; "
						"true",
						&dd, &r);
			str_free(&dd);
			was = false;
		}
	}
	if (!was) {
		/* One server at a time: the
		 * compositors that would hold the display are stopped first. */
		/* One at a time: systemctl refuses the whole transaction when
		 * any unit it names is not loaded, and stops none of them. */
		char stop[1300], qhere[620];
		shq(qhere, sizeof qhere, there);
		/* Waited for on FreeBSD too: a sway still going holds the DRM
		 * master. */
		if (sys == SYS_FREEBSD)
			snprintf(stop, sizeof stop, SWAY_STOP, qhere);
		else
			snprintf(stop, sizeof stop,
					 "for u in %s; do systemctl stop $u 2>/dev/null; done; "
					 "true",
					 WESTON_UNIT);
		Str o = { 0 };
		int r = -1;
		ssh_capture(root, stop, &o, &r);
		str_free(&o);
		if (!x_start(sys, root, d->xorg, there))
			return false;
		bool up = false;
		for (int i = 0; i < 100 && !up; i++) {
			up = x_running(sys, root);
			if (!up)
				sleep_s(0.2);
		}
		if (!up) {
			Str log = { 0 };
			char j[200];
			if (sys == SYS_FREEBSD)
				snprintf(j, sizeof j,
						 "tail -n 5 \"$HOME/" BARE_ROOT_DIR "/xorg.log\"");
			else
				snprintf(j, sizeof j, "journalctl -u %s -n 5 -o cat",
						 XORG_UNIT);
			ssh_capture(root, j, &log, &r);
			fprintf(stderr, "up: Xorg opened no socket: %s\n",
					said_of(&log, "no journal"));
			str_free(&log);
			return false;
		}
	}
	x_arrange(dest, there);
	/* The console's layout on the server's keyboard: Xorg starts with US,
	 * and every key the round types would be read by that legend instead
	 * of the console's -- keymap.c's table is given de, and the X server
	 * has to agree. The XTEST device is left alone, since this round does
	 * not type through it. */
	{
		Keyboard kb;
		keyboard_read(dest, &kb);
		if (kb.layout[0]) {
			char q[700];
			shq(q, sizeof q, there);
			Str c = { 0 };
			str_addf(&c, "DISPLAY=:%d XAUTHORITY=%s/xauth setxkbmap",
					 DISPLAY_NO, q);
			if (kb.model[0])
				str_addf(&c, " -model %s", kb.model);
			str_addf(&c, " -layout %s", kb.layout);
			if (kb.variant[0])
				str_addf(&c, " -variant %s", kb.variant);
			if (kb.options[0])
				str_addf(&c, " -option %s", kb.options);
			str_adds(&c, " 2>/dev/null; true");
			Str o = { 0 };
			int r = -1;
			ssh_capture(dest, c.p ? c.p : "true", &o, &r);
			str_free(&o);
			str_free(&c);
		}
	}
	if (sys == SYS_FREEBSD)
		printf("  Xorg :%d%s; a program there wants DISPLAY=:%d and\n"
			   "  XAUTHORITY=%s/xauth\n",
			   DISPLAY_NO, was ? " (was up)" : "", DISPLAY_NO, there);
	else
		printf("  Xorg :%d on VT %d%s; a program there wants DISPLAY=:%d and\n"
			   "  XAUTHORITY=%s/xauth\n",
			   DISPLAY_NO, VT, was ? " (was up)" : "", DISPLAY_NO, there);
	return true;
}

bool bare_x_up(const char *name)
{
	char dest[256], root[520];
	bare_dest(name, dest, sizeof dest);
	root_of(dest, root, sizeof root);
	return x_running(system_of(dest), root);
}

bool bare_down(const char *name)
{
	char dest[256];
	bare_dest(name, dest, sizeof dest);
	printf("%s, as %s\n", name, dest);
	char there[600], root[520];
	if (!there_of(dest, there, sizeof there)) {
		fprintf(stderr, "down: %s: no $HOME\n", name);
		return false;
	}
	root_of(dest, root, sizeof root);
	if (system_of(dest) == SYS_FREEBSD) {
		char q[700];
		shq(q, sizeof q, there);
		char script[2200];
		/* The pid daemon(8) wrote, then the server itself where it has
		 * gone; sway and its seatd-launch supervisor end the same way,
		 * sway first, since seatd-launch ends the seatd it made when its
		 * command exits. */
		snprintf(script, sizeof script,
				 XORG_STOP SWAY_STOP
				 "; ! pgrep -x Xorg >/dev/null && ! pgrep -x sway >/dev/null",
				 q);
		Str o = { 0 };
		int r = -1;
		const bool down = ssh_capture(root, script, &o, &r) && r == 0;
		str_free(&o);
		if (!down) {
			fprintf(stderr, "down: %s: a server there is still up\n", name);
			return false;
		}
		o = (Str){ 0 };
		ssh_capture(root,
					ROOT_D
					"v=$(cat \"$d/" VT_SAVED "\" 2>/dev/null); "
					"rm -f \"$d/" VT_SAVED "\"; "
					"case $v in ''|*[!0-9]*) ;; *) vidcontrol -s $v < "
					"/dev/ttyv0 ;; esac",
					&o, &r);
		str_free(&o);
		printf("  the servers stopped and the VT given back\n");
		return true;
	}
	/* One at a time: systemctl refuses the whole transaction when any unit
	 * it names is not loaded, and stops none of them (measured, schenker,
	 * 2026-11-29: --down left Xorg running on its VT). And asked afterwards:
	 * a stop may outlast this ssh, and a server that is still DRM master is
	 * a KMS round that opens nothing. */
	char script[1400];
	snprintf(script, sizeof script,
			 "for u in %s %s; do systemctl stop $u 2>/dev/null; done; "
			 "! systemctl is-active -q %s %s",
			 XORG_UNIT, WESTON_UNIT, XORG_UNIT, WESTON_UNIT);
	Str o = { 0 };
	int r = -1;
	const bool down = ssh_capture(root, script, &o, &r) && r == 0;
	str_free(&o);
	if (!down) {
		fprintf(stderr, "down: %s: a server there is still up\n", name);
		return false;
	}
	/* The VT that was in front given back: a round's VT is a console
	 * nothing has written to. */
	o = (Str){ 0 };
	ssh_capture(root,
				ROOT_D
				"f=$d/" VT_SAVED "; v=$(cat \"$f\" 2>/dev/null); "
				"rm -f \"$f\"; "
				"case $v in tty[0-9]*) chvt \"${v#tty}\" ;; esac",
				&o, &r);
	str_free(&o);
	/* And a blink a KMS round left off (bare_console_blink()), where its
	 * harness did not live to put it back. */
	(void)bare_console_blink(name, false);
	printf("  the servers stopped and the VT given back\n");
	return true;
}

#define BLINK_SAVED "blink-saved"

bool bare_console_blink(const char *name, bool quiet)
{
	char dest[256];
	bare_dest(name, dest, sizeof dest);
	if (system_of(dest) == SYS_FREEBSD)
		return true;
	char root[520];
	root_of(dest, root, sizeof root);
	/* Saved once, so a second round's quiet does not save its own 0 over
	 * what the machine had; given back only from what was saved, so the
	 * blink goes out only once the save is made. */
	const char *script =
		quiet ? ROOT_D
				"f=/sys/class/graphics/fbcon/cursor_blink; "
				"s=$d/" BLINK_SAVED "; [ -w \"$f\" ] || exit 0; "
				"{ [ -e \"$s\" ] || cat \"$f\" > \"$s\"; } && "
				"echo 0 > \"$f\""
			  : ROOT_D
				"f=/sys/class/graphics/fbcon/cursor_blink; "
				"s=$d/" BLINK_SAVED "; "
				"v=$(cat \"$s\" 2>/dev/null); rm -f \"$s\"; "
				"case $v in 0|1) echo \"$v\" > \"$f\" ;; esac; true";
	Str  o  = { 0 };
	int  r  = -1;
	const bool ok = ssh_capture(root, script, &o, &r) && r == 0;
	str_free(&o);
	return ok;
}

/* ---- weston ------------------------------------------------------------- */

/* FreeBSD's console keymaps (kbdmap(5)) as the XKB names a round sets
 * the server to: the lab's German no-accents console keymap is XKB's de
 * with nodeadkeys. A name not here takes its first word for the layout,
 * which is right for the plain ones. */
static void fbsd_keymap(const char *name, char *layout, size_t ln,
						char *variant, size_t vn)
{
	if (!strcmp(name, "de.noacc")) {
		snprintf(layout, ln, "de");
		snprintf(variant, vn, "nodeadkeys");
	} else if (!strcmp(name, "de") || !strcmp(name, "us")) {
		snprintf(layout, ln, "%s", name);
	} else {
		snprintf(layout, ln, "%.*s", (int)strcspn(name, "."), name);
	}
}

/* A list of XKB names as a configuration writes it ("us,de", "nodeadkeys",
 * "grp:alt_shift_toggle") left as it is, and anything else taken for none:
 * the words go into Xorg's configuration as root writes it there, weston's
 * and sway's, and commands of the account's. */
static void xkb_word(char *s)
{
	if (s[strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
					"0123456789_,.:()+-")])
		s[0] = '\0';
}

static void keyboard_ask(const char *dest, Keyboard *kb)
{
	memset(kb, 0, sizeof *kb);
	Str  out = { 0 };
	int  rc  = -1;
	if (system_of(dest) == SYS_FREEBSD) {
		if (!ssh_capture(dest, "cat /etc/rc.conf 2>/dev/null", &out, &rc) ||
			rc != 0 || !out.p) {
			str_free(&out);
			return;
		}
		const char *key = strstr(out.p, "keymap=\"");
		if (!key) {
			str_free(&out);
			return;
		}
		key += strlen("keymap=\"");
		const size_t len = strcspn(key, "\"");
		char         name[64];
		snprintf(name, sizeof name, "%.*s", (int)len, key);
		char *kbd = strstr(name, ".kbd");
		if (kbd)
			*kbd = '\0';
		fbsd_keymap(name, kb->layout, sizeof kb->layout, kb->variant,
					sizeof kb->variant);
		str_free(&out);
		return;
	}
	if (!ssh_capture(dest,
					 "cat /etc/default/keyboard 2>/dev/null || "
					 "cat /etc/vconsole.conf 2>/dev/null",
					 &out, &rc) || rc != 0 || !out.p) {
		str_free(&out);
		return;
	}
	for (const char *p = out.p; *p;) {
		const char *e = strchr(p, '\n');
		const char *eq = memchr(p, '=', e ? (size_t)(e - p) : strlen(p));
		if (eq && !strncmp(p, "XKB", 3)) {
			const size_t nl = (size_t)(eq - p);
			const char *v = eq + 1;
			size_t vl = e ? (size_t)(e - v) : strlen(v);
			if (vl && (v[0] == '"' || v[0] == '\'')) {
				v++;
				vl--;
				if (vl && (v[vl - 1] == '"' || v[vl - 1] == '\''))
					vl--;
			}
			const struct {
				const char *name;
				char       *out;
				size_t      cap;
			} F[] = {
				{ "XKBMODEL", kb->model, sizeof kb->model },
				{ "XKBLAYOUT", kb->layout, sizeof kb->layout },
				{ "XKBVARIANT", kb->variant, sizeof kb->variant },
				{ "XKBOPTIONS", kb->options, sizeof kb->options },
			};
			for (size_t i = 0; i < sizeof F / sizeof F[0]; i++)
				if (nl == strlen(F[i].name) &&
					!strncmp(p, F[i].name, nl))
					snprintf(F[i].out, F[i].cap, "%.*s", (int)vl, v);
		}
		p = e ? e + 1 : p + strlen(p);
	}
	str_free(&out);
}

static void keyboard_read(const char *dest, Keyboard *kb)
{
	keyboard_ask(dest, kb);
	xkb_word(kb->model);
	xkb_word(kb->layout);
	xkb_word(kb->variant);
	xkb_word(kb->options);
}

void bare_console_keyboard(const char *dest, char layout[64],
						   char variant[64], char options[64])
{
	Keyboard kb;
	keyboard_read(dest, &kb);
	snprintf(layout, 64, "%s", kb.layout);
	snprintf(variant, 64, "%s", kb.variant);
	snprintf(options, 64, "%s", kb.options);
}

/* weston.ini's text: no panel, no lock, no animation, no blanking; a repaint
 * window of 10 ms, not weston's 7, whose GL repaint of a full-window wl_shm
 * buffer misses the vblank on the thinkpad's Ironlake (DESIGN *KMS: no
 * window server*); and the console's layout, which weston reads from nowhere
 * else. */
static void weston_ini(const Keyboard *kb, char *out, size_t n)
{
	const char *keys[4][2] = { { "keymap_model", kb->model },
							   { "keymap_layout", kb->layout },
							   { "keymap_variant", kb->variant },
							   { "keymap_options", kb->options } };
	Str s = { 0 };
	str_adds(&s, "[core]\nidle-time=0\nrequire-input=false\n"
				 "repaint-window=10\n"
				 /* Named, not left to the default: weston 15 runs the
				  * kiosk shell here otherwise, which maximises every
				  * window and ignores its unset_maximized -- the round's
				  * maximize-and-restore found it (the Pi, 2026-11-30).
				  * `desktop`, not the module's file name. */
				 "shell=desktop\n\n[shell]\npanel-position=none\n"
				 "locking=false\nanimation=none\nclose-animation=none\n"
				 "startup-animation=none\n\n[libinput]\naccel-profile=flat\n");
	bool any = false;
	for (int i = 0; i < 4; i++)
		if (keys[i][1][0]) {
			if (!any)
				str_adds(&s, "\n[keyboard]\n");
			any = true;
			str_addf(&s, "%s=%s\n", keys[i][0], keys[i][1]);
		}
	snprintf(out, n, "%s", s.p ? s.p : "");
	str_free(&s);
}

/* ---- sway, FreeBSD's compositor ---------------------------------------- */

/* sway's config: the pointer unaccelerated, which is how a drag of so many
 * points moves so many; a black background; every toplevel floating, at the
 * size it asked for, with no decoration of sway's -- tiling would size the
 * window to the output and refuse the move a titlebar drag asks for -- and
 * the console's layout on every keyboard it is given, the round's uinput
 * one included. */
static void sway_conf(const Keyboard *kb, char *out, size_t n)
{
	Str s = { 0 };
	str_adds(&s, "default_border none\n"
				 "default_floating_border none\n"
				 "for_window [app_id=\".*\"] floating enable\n"
				 "input type:pointer accel_profile flat\n"
				 "output * bg #000000 solid_color\n");
	if (kb->layout[0])
		str_addf(&s, "input type:keyboard xkb_layout %s\n", kb->layout);
	if (kb->variant[0])
		str_addf(&s, "input type:keyboard xkb_variant %s\n", kb->variant);
	if (kb->model[0])
		str_addf(&s, "input type:keyboard xkb_model %s\n", kb->model);
	if (kb->options[0])
		str_addf(&s, "input type:keyboard xkb_options %s\n", kb->options);
	snprintf(out, n, "%s", s.p ? s.p : "");
	str_free(&s);
}

/* The name of the socket sway made under `qrun`, the runtime directory
 * quoted: a name there is the account's, and this one goes into commands of
 * this desk's, so one that is not as sway spells it is passed over. */
static void sway_socket(const char *dest, const char *qrun, char *display,
						size_t dn)
{
	char ls[900];
	snprintf(ls, sizeof ls, "ls -1d %s/wayland-* 2>/dev/null | head -n1",
			 qrun);
	Str  o  = { 0 };
	int  rc = -1;
	char named[300] = "";
	ssh_capture(dest, ls, &o, &rc);
	const char *base = o.p ? strrchr(o.p, '/') : NULL;
	if (base)
		trimmed(base + 1, named, sizeof named);
	str_free(&o);
	const bool plain =
		named[0] &&
		!named[strspn(named, "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
							 "abcdefghijklmnopqrstuvwxyz0123456789_-")];
	snprintf(display, dn, "%s", plain ? named : "wayland-0");
}

/* sway running, started if it is not, as the account on a seat of
 * seatd-launch's: FreeBSD has no logind to make a unit a session and hand
 * it the DRM node and the input devices, and seatd-launch, setuid and
 * group video's, starts a seatd for it and drops to the real user. The VT
 * is switched first, by root with vidcontrol, since nothing else moves the
 * console there. The socket is sway's own wayland-N under the run
 * directory, which a client is told. */
static bool sway_up(const char *name, const char *dest, const char *there,
					char *run, size_t rn, char *display, size_t dn)
{
	Keyboard kb;
	keyboard_read(dest, &kb);
	char text[1600], conf[700], qconf[720];
	sway_conf(&kb, text, sizeof text);
	snprintf(conf, sizeof conf, "%s/sway.conf", there);
	shq(qconf, sizeof qconf, conf);
	Str  now = { 0 };
	int  rc  = -1;
	char cmd[900];
	snprintf(cmd, sizeof cmd, "cat %s 2>/dev/null", qconf);
	ssh_capture(dest, cmd, &now, &rc);
	const bool same = rc == 0 && now.p && !strcmp(now.p, text);
	str_free(&now);
	if (!same) {
		char tmp[] = "/tmp/fnl-sway-XXXXXX";
		const int fd = mkstemp(tmp);
		if (fd < 0)
			return false;
		FILE *f = fdopen(fd, "w");
		if (!f) {
			close(fd);
			remove(tmp);
			return false;
		}
		fputs(text, f);
		fclose(f);
		char qdir[620], wscript[1400];
		shq(qdir, sizeof qdir, there);
		snprintf(wscript, sizeof wscript, "mkdir -p %s && cat > %s", qdir,
				 qconf);
		Str o = { 0 };
		int r = -1;
		const bool wrote =
			ssh_stream(dest, wscript, 0, tmp, &o, &r) && r == 0;
		str_free(&o);
		remove(tmp);
		if (!wrote) {
			fprintf(stderr, "weston: %s: writing %s failed\n", name, conf);
			return false;
		}
	}
	snprintf(run, rn, "%s/run", there);
	char qrun[720], qthere[720], root[520];
	shq(qrun, sizeof qrun, run);
	shq(qthere, sizeof qthere, there);
	root_of(dest, root, sizeof root);
	char up_test[1000];
	snprintf(up_test, sizeof up_test,
			 "pgrep -x sway >/dev/null && ls %s/wayland-* >/dev/null "
			 "2>&1 && echo up",
			 qrun);
	Str uo = { 0 };
	const bool up = ssh_capture(dest, up_test, &uo, &rc) && rc == 0 && uo.p &&
					strstr(uo.p, "up");
	str_free(&uo);
	if (up && same) {
		/* The socket sway made, for a client to name. */
		sway_socket(dest, qrun, display, dn);
		printf("  sway on VT %d, socket %s; a client there wants\n"
			   "  WAYLAND_DISPLAY=%s and XDG_RUNTIME_DIR=%s\n",
			   VT, display, display, run);
		return true;
	}
	/* The servers give the display up first: Xorg by the pid daemon(8)
	 * wrote, and any sway. */
	char stop[2600];
	Str o = { 0 };
	int r = -1;
	ssh_capture(root, XORG_STOP "true", &o, &r);
	str_free(&o);
	snprintf(stop, sizeof stop, SWAY_STOP, qthere);
	o = (Str){ 0 };
	ssh_capture(root, stop, &o, &r);
	str_free(&o);
	/* The VT taken and saved: vidcontrol
	 * wants a console's descriptor, and the number it reports is what -s
	 * takes back. */
	snprintf(stop, sizeof stop,
			 ROOT_D
			 "f=$d/" VT_SAVED "; "
			 "{ [ -e \"$f\" ] || vidcontrol -i active < /dev/ttyv0 > \"$f\"; } "
			 "2>/dev/null; vidcontrol -s %d < /dev/ttyv0",
			 VT);
	o = (Str){ 0 };
	ssh_capture(root, stop, &o, &r);
	str_free(&o);
	snprintf(stop, sizeof stop,
			 "mkdir -p %s && chmod 700 %s && rm -f %s/wayland-* 2>/dev/null; "
			 "true",
			 qrun, qrun, qrun);
	o = (Str){ 0 };
	ssh_capture(dest, stop, &o, &r);
	str_free(&o);
	/* Started as the account: seatd-launch is what makes the seat, and
	 * daemon(8) detaches it and writes the pids --down kills. The
	 * supervisor's pidfile is its own: it holds the child pidfile's lock
	 * until the child is reaped. */
	char start[4200];
	snprintf(start, sizeof start,
			 "env -u WAYLAND_DISPLAY XDG_RUNTIME_DIR=%s /usr/sbin/daemon "
			 "-f -p %s/sway.pid -P %s/sway-super.pid -o %s/sway.log "
			 "/usr/local/bin/seatd-launch -- /usr/local/bin/sway -c %s",
			 qrun, qthere, qthere, qthere, qconf);
	o = (Str){ 0 };
	if (!ssh_capture(dest, start, &o, &r) || r != 0) {
		fprintf(stderr, "weston: sway would not start: %s\n",
				said_of(&o, "no answer"));
		str_free(&o);
		return false;
	}
	str_free(&o);
	bool live = false;
	for (int i = 0; i < 150 && !live; i++) {
		Str w = { 0 };
		live = ssh_capture(dest, up_test, &w, &rc) && rc == 0 && w.p &&
			   strstr(w.p, "up");
		str_free(&w);
		if (!live)
			sleep_s(0.2);
	}
	if (!live) {
		char tail[900];
		snprintf(tail, sizeof tail, "tail -n 8 %s/sway.log 2>/dev/null",
				 qthere);
		Str lg = { 0 };
		ssh_capture(dest, tail, &lg, &rc);
		fprintf(stderr, "weston: sway opened no socket: %s\n",
				said_of(&lg, "no log"));
		str_free(&lg);
		return false;
	}
	sway_socket(dest, qrun, display, dn);
	printf("  sway on VT %d, socket %s; a client there wants\n"
		   "  WAYLAND_DISPLAY=%s and XDG_RUNTIME_DIR=%s\n",
		   VT, display, display, run);
	return true;
}

bool bare_is_freebsd(const char *dest)
{
	return system_of(dest) == SYS_FREEBSD;
}

bool bare_wayland_env(const char *dest, const char *there, char *run,
					  size_t rn, char *display, size_t dn)
{
	if (system_of(dest) == SYS_FREEBSD) {
		snprintf(run, rn, "%s/run", there);
		char qrun[720];
		shq(qrun, sizeof qrun, run);
		sway_socket(dest, qrun, display, dn);
		return true;
	}
	char u[32];
	if (!uid_of(dest, u, sizeof u))
		return false;
	snprintf(run, rn, "/run/user/%s", u);
	snprintf(display, dn, "%s", WAYLAND_SOCKET);
	return true;
}

bool bare_weston(const char *name)
{
	char dest[256];
	bare_dest(name, dest, sizeof dest);
	printf("%s, as %s\n", name, dest);
	if (system_of(dest) == SYS_FREEBSD) {
		char there[600], run[700], display[300];
		if (!there_of(dest, there, sizeof there)) {
			fprintf(stderr, "weston: %s: no $HOME\n", name);
			return false;
		}
		return sway_up(name, dest, there, run, sizeof run, display,
					   sizeof display);
	}
	int  rc = -1;
	char u[32], there[600], root[520];
	if (!uid_of(dest, u, sizeof u)) {
		fprintf(stderr, "weston: %s: no number for the account\n", name);
		return false;
	}
	if (!there_of(dest, there, sizeof there)) {
		fprintf(stderr, "weston: %s: no $HOME\n", name);
		return false;
	}
	root_of(dest, root, sizeof root);
	char wsock[512], ini[700];
	snprintf(wsock, sizeof wsock, "/run/user/%s/%s", u, WAYLAND_SOCKET);
	snprintf(ini, sizeof ini, "%s/weston.ini", there);

	Keyboard kb;
	keyboard_read(dest, &kb);
	char text[1400];
	weston_ini(&kb, text, sizeof text);
	/* Written where it differs: a weston started with another ini is the
	 * wrong one, and is stopped and started again. */
	Str  now = { 0 };
	char qini[720];
	shq(qini, sizeof qini, ini);
	char cmd[900];
	snprintf(cmd, sizeof cmd, "cat %s 2>/dev/null", qini);
	ssh_capture(dest, cmd, &now, &rc);
	const bool same = rc == 0 && now.p && !strcmp(now.p, text);
	str_free(&now);

	Str  run   = { 0 };
	char qsock[520], script[700];
	shq(qsock, sizeof qsock, wsock);
	snprintf(script, sizeof script,
			 "systemctl is-active -q %s && test -S %s && echo up",
			 WESTON_UNIT, qsock);
	const bool up = ssh_capture(root, script, &run, &rc) && rc == 0 &&
					run.p && strstr(run.p, "up");
	str_free(&run);

	if (!same || !up) {
		if (!same) {
			char tmp[] = "/tmp/fnl-weston-XXXXXX";
			const int fd = mkstemp(tmp);
			if (fd < 0)
				return false;
			FILE *f = fdopen(fd, "w");
			if (!f) {
				close(fd);
				remove(tmp);
				return false;
			}
			fputs(text, f);
			fclose(f);
			char qdir[620], wscript[1400];
			shq(qdir, sizeof qdir, there);
			snprintf(wscript, sizeof wscript, "mkdir -p %s && cat > %s", qdir,
					 qini);
			Str o = { 0 };
			int r = -1;
			const bool wrote =
				ssh_stream(dest, wscript, 0, tmp, &o, &r) && r == 0;
			str_free(&o);
			remove(tmp);
			if (!wrote) {
				fprintf(stderr, "weston: %s: writing %s failed\n", name, ini);
				return false;
			}
		}
		{
			/* The servers give the display up first -- its own included:
			 * systemd-run refuses a unit that is loaded, and a weston
			 * still running would keep the ini it was started with. */
			char stop[500];
			snprintf(stop, sizeof stop,
					 "for u in %s %s; do systemctl stop $u 2>/dev/null; "
					 "done; true",
					 XORG_UNIT, WESTON_UNIT);
			Str o = { 0 };
			int r = -1;
			ssh_capture(root, stop, &o, &r);
			str_free(&o);
		}
		char qthere[620], qini2[720], start[2400];
		shq(qthere, sizeof qthere, there);
		shq(qini2, sizeof qini2, ini);
		snprintf(start, sizeof start,
				 "rm -f %s; exec systemd-run --unit=%s --collect --quiet "
				 "-p PAMName=login -p User=%s -p TTYPath=/dev/tty%d "
				 "-p TTYReset=yes -p TTYVHangup=yes -p StandardInput=tty-fail "
				 "-p StandardOutput=journal -p StandardError=journal "
				 "-p WorkingDirectory=%s -E XDG_SESSION_TYPE=wayland "
				 "/usr/bin/weston --backend=drm --socket=%s --idle-time=0 "
				 "--debug --config=%s",
				 qsock, WESTON_UNIT, u, VT, qthere, WAYLAND_SOCKET, qini2);
		Str  o = { 0 };
		int  r = -1;
		const bool started =
			ssh_stream(root, start, 20, NULL, &o, &r) && r == 0;
		if (!started) {
			fprintf(stderr, "weston: weston would not start: %s\n",
					said_of(&o, "no answer"));
			str_free(&o);
			return false;
		}
		str_free(&o);
		/* The VT taken and saved: a start
		 * that failed must neither save nor switch. */
		char vtc[400];
		snprintf(vtc, sizeof vtc,
				 ROOT_D
				 "f=$d/" VT_SAVED "; "
				 "{ [ -e \"$f\" ] || cat /sys/class/tty/tty0/active "
				 "> \"$f\"; } 2>/dev/null; chvt %d",
				 VT);
		Str so = { 0 };
		ssh_capture(root, vtc, &so, &r);
		str_free(&so);
		bool live = false;
		for (int i = 0; i < 150 && !live; i++) {
			snprintf(script, sizeof script,
					 "systemctl is-active -q %s && test -S %s && echo up",
					 WESTON_UNIT, qsock);
			Str w = { 0 };
			live = ssh_capture(root, script, &w, &rc) && rc == 0 && w.p &&
				   strstr(w.p, "up");
			str_free(&w);
			if (!live)
				sleep_s(0.2);
		}
		if (!live) {
			Str log = { 0 };
			char j[256];
			snprintf(j, sizeof j, "journalctl -u %s -n 8 -o cat",
					 WESTON_UNIT);
			ssh_capture(root, j, &log, &r);
			fprintf(stderr, "weston: weston opened no socket: %s\n",
					said_of(&log, "no journal"));
			str_free(&log);
			return false;
		}
	}
	printf("  weston on VT %d, socket %s; a client there wants "
		   "WAYLAND_DISPLAY=%s\n  and XDG_RUNTIME_DIR=/run/user/%s\n",
		   VT, wsock, WAYLAND_SOCKET, u);
	return true;
}

bool bare_driver_move(const char *name, const char *driver)
{
	/* One of the two the helper takes, and nothing else: the word is put
	 * in a root shell's command line, so it is a whitelist and not a
	 * filter of the characters that happened to be thought of. */
	if (strcmp(driver, "nouveau") != 0 && strcmp(driver, "nvidia") != 0) {
		fprintf(stderr, "driver: '%s' is no driver's name: nouveau or "
						"nvidia\n", driver);
		return false;
	}
	char dest[256];
	bare_dest(name, dest, sizeof dest);
	char root[520];
	root_of(dest, root, sizeof root);
	/* The helper copied over for the one move and run from there, whether
	 * --setup installed it or not: its exit status is the move's. A
	 * preload it leaves behind runs on from the removed file. */
	char gpu[1200];
	if (!gpu_driver_for(root, gpu, sizeof gpu)) {
		fprintf(stderr, "driver: no %s\n", gpu);
		return false;
	}
	char script[300];
	snprintf(script, sizeof script,
			 "t=$(mktemp /tmp/fnl-gpu-driver.XXXXXX) || exit 1; "
			 "cat > \"$t\" && chmod 700 \"$t\" && \"$t\" %s; r=$?; "
			 "rm -f \"$t\"; exit $r",
			 driver);
	Str  out = { 0 };
	int  rc  = -1;
	const bool ran = ssh_stream(root, script, 90, gpu, &out, &rc);
	if (!ran) {
		fprintf(stderr, "driver: %s: the helper could not be run\n", name);
		str_free(&out);
		return false;
	}
	/* The last line, with the helper's own prefix turned into what the
	 * round says. */
	char said[512] = "";
	if (out.p) {
		const char *last = out.p, *p = out.p;
		while (*p) {
			const char *e = strchr(p, '\n');
			if (e > p)
				last = p;
			p = e ? e + 1 : p + strlen(p);
		}
		pf_shown(last, said, 501);
		char *nl = strchr(said, '\n');
		if (nl)
			*nl = '\0';
	}
	str_free(&out);
	if (rc != 0) {
		if (rc == 2 || rc == 255) {
			fprintf(stderr, "driver: skipped -- %s\n", said[0] ? said : name);
			return false;
		}
		fprintf(stderr, "driver: the GPU on %s did not move to %s: %s\n", name,
				driver, said[0] ? said : "the helper exited non-zero");
		return false;
	}
	const char *at = strstr(said, "fenestal-gpu-driver: ");
	/* The helper's line with its prefix exchanged for this tool's. */
	printf("kernel driver: %s\n",
		   at ? at + strlen("fenestal-gpu-driver: ") : said);
	/* NVIDIA's userspace back: the stash
	 * emptied into place, whether the boot's unit is there or not. */
	{
		char body[1200];
		snprintf(body, sizeof body,
				 "for f in %s %s %s; do case \"$f\" in /usr/*) : ;; *) exit 1 "
				 ";; esac; if [ -e %s$f ] && [ ! -e $f ]; then mv %s$f $f || "
				 "exit 1; fi; done",
				 "/usr/share/vulkan/icd.d/nvidia_icd.json",
				 "/usr/share/vulkan/implicit_layer.d/nvidia_layers.json",
				 "/usr/share/glvnd/egl_vendor.d/10_nvidia.json",
				 "/var/lib/fenestal/nvidia-off", "/var/lib/fenestal/nvidia-off");
		Str u = { 0 };
		int r = -1;
		if (!(ssh_capture(root, body, &u, &r) && r == 0))
			fprintf(stderr,
					"driver: NVIDIA's userspace was not put back: %s\n",
					said_of(&u, "no answer"));
		str_free(&u);
	}
	return true;
}

/* ---- setup -------------------------------------------------------------- */

/* The packages: only what the machine has not got is asked for,
 * which on a live key is nothing. */
#define INSTALL \
	"has() { %s; }\n" \
	"missing=\n" \
	"for p in %s; do\n" \
	"    has \"$p\" || missing=\"$missing $p\"\n" \
	"done\n" \
	"if [ -z \"$missing\" ]; then\n" \
	"    echo \"every package is there\"\n" \
	"else\n" \
	"    %s $missing\n" \
	"fi\n"

/* As root, after the packages: the account into group input, which the KMS
 * backend reads the devices as; into video and render where the distribution
 * has them, so that the DRM nodes stay reachable when Xorg's VT makes the
 * seat's session inactive and logind takes their ACLs away (a desktop that
 * keeps the user out of them has not got the group); uinput loaded and
 * loaded at boot, which is the Wayland and KMS rounds' hands; nouveau's bus
 * subdev quieted on a machine with an NVIDIA GPU (debug=bus=fatal, read when
 * the module is loaded from the root filesystem -- the helper's loads -- and
 * not from an initramfs): those faults are the graphics engine's init running
 * a VBIOS script that reads 0x619444 three times at every resume
 * (gm107_gr_init_bios_2; freedesktop bug 111392, harmless, no fix), and one
 * more at every bind. nouveau's config=disp=0 was tried first and stops none
 * of them: the reader is not the display's. And the kernel's messages on VT
 * 12: an i915 error over a drawn frame read as the round's own on schenker
 * (2026-11-24). The three the rounds depend on end the script where they
 * fail: its status is otherwise the last thing it ran, and --setup would
 * report success with the account still out of `input`. */
#define SETUP_ROOT \
	"usermod -aG input %s || exit 1\n" \
	"for g in video render; do\n" \
	"    getent group \"$g\" >/dev/null || continue\n" \
	"    usermod -aG \"$g\" %s || exit 1\n" \
	"done\n" \
	"modprobe uinput || exit 1\n" \
	"echo uinput > /etc/modules-load.d/fenestal-uinput.conf || exit 1\n" \
	"if grep -qs 0x10de /sys/bus/pci/devices/*/vendor; then\n" \
	"    cat > /etc/modprobe.d/fenestal-nouveau.conf <<EOF\n" \
	"# nouveau's bus subdev reports MMIO faults; on a GM107 the graphics\n" \
	"# engine's init runs a VBIOS script that reads 0x619444 three times at\n" \
	"# every resume (gm107_gr_init_bios_2; freedesktop bug 111392, harmless,\n" \
	"# no fix). fenestal: round --setup.\n" \
	"options nouveau debug=bus=fatal\n" \
	"EOF\n" \
	"fi\n" \
	"logcons=$(command -v setlogcons)\n" \
	"if [ -n \"$logcons\" ]; then\n" \
	"    cat > /etc/systemd/system/fenestal-logcons.service <<EOF\n" \
	"[Unit]\n" \
	"Description=fenestal: kernel messages on VT 12, not the VT in front\n" \
	"\n" \
	"[Service]\n" \
	"Type=oneshot\n" \
	"RemainAfterExit=yes\n" \
	"# The redirect is honoured only where VT 12 is allocated, and a machine\n" \
	"# that sets up ttys 1-6 has no VT 12 at all: setlogcons succeeds and " \
	"every\n" \
	"# message still lands on the VT in front. Opening it allocates it, " \
	"and the\n" \
	"# allocation outlives this shell (2026-11-24).\n" \
	"ExecStartPre=/bin/sh -c 'exec 3<>/dev/tty12'\n" \
	"ExecStart=$logcons 12\n" \
	"\n" \
	"[Install]\n" \
	"WantedBy=multi-user.target\n" \
	"EOF\n" \
	"    systemctl daemon-reload &&\n" \
	"        systemctl enable --now -q fenestal-logcons.service || exit 1\n" \
	"else\n" \
	"    echo \"no setlogcons (kbd): the kernel's messages stay on the VT in " \
	"front\"\n" \
	"fi\n"

/* As root: the helper (tools/gpu_driver.c), on stdin, installed for the
 * library's switch
 * (FNL_GPU_DRIVER), and two ways for the account to run it. systemd's socket
 * first: its group's members may connect, the account is put in it, and each
 * connection is a service of its own, in which a move outlives its caller,
 * and whose OnFailure binds a driver again where a move was killed halfway
 * (DESIGN *Another kernel driver, with the window open*). Then a sudoers rule
 * that lets the account run it and nothing else, for a library that asks
 * through sudo, checked by visudo before it is put in place. The harness
 * reaches the helper as root either way. */
#define SETUP_GPU_DRIVER \
	"there=%s\n" \
	"cat > \"$there.new\" && chmod 755 \"$there.new\" && mv \"$there.new\" " \
	"\"$there\" || exit 1\n" \
	"groupadd -f -r %s && usermod -a -G %s %s || exit 1\n" \
	"units=/etc/systemd/system\n" \
	"cat > \"$units/fenestal-gpu-driver.socket\" <<EOF\n" \
	"[Unit]\n" \
	"Description=fenestal: an NVIDIA GPU moved between its kernel drivers\n" \
	"\n" \
	"[Socket]\n" \
	"ListenStream=%s\n" \
	"SocketUser=root\n" \
	"SocketGroup=%s\n" \
	"SocketMode=0660\n" \
	"Accept=yes\n" \
	"MaxConnections=8\n" \
	"\n" \
	"[Install]\n" \
	"WantedBy=sockets.target\n" \
	"EOF\n" \
	"cat > \"$units/fenestal-gpu-driver@.service\" <<EOF\n" \
	"[Unit]\n" \
	"Description=fenestal: a move asked for on the GPU driver socket\n" \
	"OnFailure=fenestal-gpu-driver-rescue.service\n" \
	"\n" \
	"[Service]\n" \
	"ExecStart=$there serve\n" \
	"StandardInput=socket\n" \
	"StandardOutput=socket\n" \
	"StandardError=journal\n" \
	"TimeoutStopSec=60\n" \
	"EOF\n" \
	"cat > \"$units/fenestal-gpu-driver-rescue.service\" <<EOF\n" \
	"[Unit]\n" \
	"Description=fenestal: an NVIDIA GPU a killed move left with no driver\n" \
	"\n" \
	"[Service]\n" \
	"Type=oneshot\n" \
	"ExecStart=$there rescue\n" \
	"EOF\n" \
	"systemctl daemon-reload &&\n" \
	"    systemctl enable --now -q fenestal-gpu-driver.socket || exit 1\n" \
	"echo \"$there installed behind %s, for group %s,\" \\\n" \
	"     \"which %s is in from the next login\"\n" \
	"command -v sudo >/dev/null || exit 0\n" \
	"rule=/etc/sudoers.d/fenestal-gpu-driver\n" \
	"echo \"%s ALL=(root) NOPASSWD: $there\" > \"$rule.new\"\n" \
	"chmod 440 \"$rule.new\"\n" \
	"if visudo -cqf \"$rule.new\"; then\n" \
	"    mv \"$rule.new\" \"$rule\"\n" \
	"    echo \"and %s may run it through sudo\"\n" \
	"else\n" \
	"    rm -f \"$rule.new\"\n" \
	"    echo \"visudo refused the rule for $there\" >&2\n" \
	"    exit 1\n" \
	"fi\n"

/* As root on FreeBSD, after the packages: what SETUP_ROOT does on Linux, in
 * that system's terms. The account into group input, made where it is not
 * there, and into video, which drm-kmod's nodes are; and a devfs ruleset
 * giving input the evdev nodes, which are root's alone otherwise -- on Linux
 * logind's ACLs and udev answer for them. Not uinput, which makes keyboards:
 * the hands are root's, and a ruleset that has it loses the line. uinput
 * loaded, and at
 * boot. The kernel's messages, the GPU driver's move and the drivers' debug
 * info are Linux's and have no counterpart here. */
#define SETUP_ROOT_BSD \
	"pw groupshow input >/dev/null 2>&1 || pw groupadd input || exit 1\n" \
	"pw groupmod input -m %s || exit 1\n" \
	"pw groupmod video -m %s || exit 1\n" \
	"if ! grep -qs '^\\[fenestal=' /etc/devfs.rules; then\n" \
	"    cat >> /etc/devfs.rules <<'EOF'\n" \
	"# fenestal: the KMS round reads the input devices as the account, which " \
	"is\n" \
	"# what logind's ACLs do on Linux.\n" \
	"[fenestal=10]\n" \
	"add path 'input/*' mode 0660 group input\n" \
	"EOF\n" \
	"fi\n" \
	"sed -i '' \"/^add path 'uinput' mode 0660 group input\\$/d\" " \
	"/etc/devfs.rules || exit 1\n" \
	"sysrc -q devfs_system_ruleset=fenestal >/dev/null || exit 1\n" \
	"case \" $(sysrc -n kld_list 2>/dev/null) \" in\n" \
	"*' uinput '*) ;;\n" \
	"*) sysrc -q kld_list+=uinput >/dev/null || exit 1 ;;\n" \
	"esac\n" \
	"kldload -n uinput || exit 1\n" \
	"service devfs restart >/dev/null || exit 1\n"

static bool setup_bsd(const char *root, const char *user)
{
	char script[2048];
	Str  out = { 0 };
	int  rc  = -1;
	snprintf(script, sizeof script, SETUP_ROOT_BSD, user, user);
	if (!ssh_stream(root, script, 0, NULL, &out, &rc) || rc != 0) {
		fprintf(stderr, "setup: setting up input there: %s\n",
				said_of(&out, "no answer"));
		str_free(&out);
		return false;
	}
	str_free(&out);
	printf("input, video and the devfs ruleset fenestal for %s, and uinput "
		   "loaded at boot; the GPU driver's move and the drivers' debug "
		   "info are Linux's\n",
		   user);
	return true;
}

/* As root on Linux, after the packages: SETUP_ROOT, the GPU driver's helper
 * and the drivers' debug info. */
static bool setup_linux(const char *root, const char *user, const Distro *d)
{
	char script[8192];
	Str  out = { 0 };
	int  rc  = -1;
	/* The account's groups, uinput and the log console. */
	snprintf(script, sizeof script, SETUP_ROOT, user, user);
	if (!ssh_stream(root, script, 0, NULL, &out, &rc) || rc != 0) {
		fprintf(stderr, "setup: setting up input there: %s\n",
				said_of(&out, "no answer"));
		str_free(&out);
		return false;
	}
	str_free(&out);

	/* The helper, built for the machine's processor, sent on standard
	 * input to the script above. A tree not built here leaves it out with
	 * a line: a machine with no NVIDIA GPU has no move to make, and the
	 * rest of the setup still applies. */
	char gpu[1200];
	if (gpu_driver_for(root, gpu, sizeof gpu)) {
		snprintf(script, sizeof script, SETUP_GPU_DRIVER, GPU_DRIVER_THERE,
				 GPU_DRIVER_GROUP, GPU_DRIVER_GROUP, user, GPU_DRIVER_SOCKET,
				 GPU_DRIVER_GROUP, GPU_DRIVER_SOCKET, GPU_DRIVER_GROUP, user,
				 user, user);
		out = (Str){ 0 };
		if (!ssh_stream(root, script, 0, gpu, &out, &rc) || rc != 0) {
			fprintf(stderr, "setup: installing %s there failed: %s\n",
					GPU_DRIVER_THERE, said_of(&out, "no answer"));
			str_free(&out);
			return false;
		}
		printf("%s", said_of(&out, ""));
		str_free(&out);
	} else
		printf("no %s: the GPU driver's helper is not installed there\n",
			   gpu);

	/* The Vulkan drivers' and layers' debug info, by build id, as root: a
	 * driver updated since is a driver whose info --status says is missing. */
	run_debuginfo(root, d->debuginfod, "fetch", 1800, false);
	return true;
}

bool bare_setup(const char *name)
{
	char dest[256];
	const bool listed = bare_dest(name, dest, sizeof dest);
	printf("%s, as %s\n", name, dest);

	Str os = { 0 };
	int rc = -1;
	if (!ssh_capture(dest, "cat /etc/os-release", &os, &rc) || rc != 0) {
		fprintf(stderr, "setup: %s: cannot reach it\n", name);
		return false;
	}
	const Distro *d = distro_of(os.p ? os.p : "");
	str_free(&os);

	/* The same machine as root, and the account a round runs as: the
	 * destination's own, or the one it is logged in as. */
	char root[512];
	const char *at = strrchr(dest, '@');
	snprintf(root, sizeof root, "root@%s", at ? at + 1 : dest);
	char user[64] = "";
	if (at) {
		snprintf(user, sizeof user, "%.*s", (int)(at - dest), dest);
	} else {
		Str u = { 0 };
		if (!ssh_capture(dest, "id -un", &u, &rc) || rc != 0) {
			fprintf(stderr, "setup: %s: no id -un\n", name);
			return false;
		}
		trimmed(u.p ? u.p : "", user, sizeof user);
		str_free(&u);
	}
	/* The name goes into scripts of root's and a sudoers rule. */
	if (!user[0] || user[0] == '-' ||
		user[strspn(user, "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
						  "abcdefghijklmnopqrstuvwxyz0123456789_.-")]) {
		fprintf(stderr, "setup: %s: the account has no plain name\n", name);
		return false;
	}

	/* The packages, as root: minutes of the machine's own network. */
	char pkgs[1024], script[8192];
	packages_of(d, pkgs, sizeof pkgs);
	snprintf(script, sizeof script, INSTALL, d->has, pkgs, d->install);
	Str  out = { 0 };
	bool ok  = ssh_stream(root, script, 900, NULL, &out, &rc) && rc == 0;
	if (!ok) {
		fprintf(stderr, "setup: installing there: %s\n",
				said_of(&out, "no answer"));
		/* The package manager's own no: 124 is timeout's, 255 ssh's. */
		if (*d->refused && rc > 0 && rc < 124)
			fprintf(stderr, "setup: %s\n", d->refused);
		str_free(&out);
		return false;
	}
	/* The last line: "every package is there", or the
	 * package manager's own ending. */
	{
		const char *last = "", *p = out.p ? out.p : "";
		while (*p) {
			const char *e = strchr(p, '\n');
			if (e > p)
				last = p;
			p = e ? e + 1 : p + strlen(p);
		}
		char line[512], shown[512];
		const char *e = strchr(last, '\n');
		snprintf(line, sizeof line, "%.*s", (int)(e ? e - last : 0), last);
		if (*line)
			printf("%s\n", pf_shown(line, shown, sizeof shown));
	}
	str_free(&out);

	if (!strcmp(d->key, "freebsd") ? !setup_bsd(root, user)
								   : !setup_linux(root, user, d))
		return false;

	/* And the machine written down, so a bare round finds it by its name. */
	if (!listed) {
		char path[512], dir[512];
		hosts_path(path, sizeof path);
		snprintf(dir, sizeof dir, "%s", path);
		char *slash = strrchr(dir, '/');
		if (slash) {
			*slash = '\0';
			pf_mkdir_p(dir);
		}
		FILE *f = fopen(path, "a");
		if (f) {
			fprintf(f, "%s %s\n", name, dest);
			fclose(f);
			printf("wrote %s into %s\n", name, path);
		}
	}
	return true;
}

/* ---- staging ------------------------------------------------------------ */

/* ELF's e_machine of `path`, or 0 where it is not ELF. */
static unsigned elf_machine(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return 0;
	unsigned char head[20];
	const size_t  n = fread(head, 1, sizeof head, f);
	fclose(f);
	if (n < 20 || memcmp(head, "\x7f" "ELF", 4) != 0)
		return 0;
	return (unsigned)head[18] | (unsigned)head[19] << 8;
}

/* The tree a processor's Linux programs come from, and ELF's e_machine for
 * it. The tree whose programs run on a machine of `sys` and `arch`:
 * FreeBSD's amd64 and arm64 are the same processors as Linux's
 * x86_64 and aarch64, and only the amd64 tree is built. */
static const char *tree_for(System sys, const char *arch, unsigned *machine)
{
	if (sys == SYS_FREEBSD) {
		if (!strcmp(arch, "amd64")) {
			*machine = 0x3E;
			return "freebsd-x86_64";
		}
		return NULL;
	}
	if (!strcmp(arch, "aarch64")) {
		*machine = 0xB7;
		return "linux-arm64";
	}
	*machine = 0x3E;
	return "linux-x86_64-v2";
}

/* A program and the bridge staged on a machine whose system is not Linux's:
 * the macOS tree's universal binary, or a mingw-w64 tree's .exe
 * (win64_tree()). No runtime
 * and no suppressions: those are the checkers' and the bare machines'.
 * `there` is the path the program took, as the round's --remote-dir and the
 * agent's own start want it. */
/* The five files a checker round puts beside a Mac's program: Khronos'
 * loader and validation layer, and MoltenVK's manifest for the loader. */
static const char *const MAC_LOADER_FILES[] = {
	"libvulkan.1.dylib",
	"libVkLayer_khronos_validation.dylib",
	"VkLayer_khronos_validation.json",
	"MoltenVK_icd.json",
	"Vulkan-LICENSE.txt",
};

bool bare_mac_loader_dir(char *out, size_t n)
{
	const char *state = getenv("XDG_STATE_HOME");
	const char *home  = getenv("HOME");
	if (state && *state)
		snprintf(out, n, "%s/fenestal/vulkan-macos/1.4.363.0/out", state);
	else if (home && *home)
		snprintf(out, n,
				 "%s/.local/state/fenestal/vulkan-macos/1.4.363.0/out",
				 home);
	else
		return false;
	char p[1400];
	struct stat st;
	for (size_t i = 0; i < sizeof MAC_LOADER_FILES / sizeof MAC_LOADER_FILES[0];
		 i++) {
		snprintf(p, sizeof p, "%.1024s/%s", out, MAC_LOADER_FILES[i]);
		if (stat(p, &st) != 0)
			return false;
	}
	return true;
}

/* Which mingw-w64 tree a Windows round's program comes from: the one
 * FNL_DRIVE_WIN64 names (win64-clang-ucrt or win64-gcc-ucrt), else
 * llvm-mingw's, which CI builds and the release is packed from, else
 * gcc's -- the first with the round's variant built. */
static const char *win64_tree(const char *root, const char *variant)
{
	const char *named = getenv("FNL_DRIVE_WIN64");
	/* The two words are returned as literals, never as the caller's
	 * string: a name that compared equal is the name, and nothing
	 * the environment holds reaches a command line through it. */
	if (named && !strcmp(named, "win64-clang-ucrt"))
		return "win64-clang-ucrt";
	if (named && !strcmp(named, "win64-gcc-ucrt"))
		return "win64-gcc-ucrt";
	/* Any other word -- a typo, or win64-msvc, whose tree this does not
	 * choose -- is said once rather than passed over unseen. */
	static bool told;
	if (named && named[0] && !told) {
		told = true;
		printf("  FNL_DRIVE_WIN64=%s is neither win64-clang-ucrt nor "
			   "win64-gcc-ucrt; the tree is chosen as if unset\n", named);
	}
	static const char *const TREES[] = { "win64-clang-ucrt",
										 "win64-gcc-ucrt" };
	for (size_t i = 0; i < sizeof TREES / sizeof TREES[0]; i++) {
		char        p[1400];
		struct stat st;
		snprintf(p, sizeof p,
				 "%.1000s/build/%.*s/%s/%.64s/fenestal-testbed.exe", root,
				 TREE_PATH(TREES[i]), variant);
		if (stat(p, &st) == 0)
			return TREES[i];
	}
	return TREES[0];
}

static bool stage_other(const char *dest, System sys, const char *variant,
						char *there, size_t n)
{
	const bool mac = sys == SYS_MAC;
	char self[1024], root[1024], dir[1200], exe[1400], mcp[1400];
	char dev[1400];
	if (!pf_self_dir(self, sizeof self)) {
		fprintf(stderr, "stage: cannot find this program's directory\n");
		return false;
	}
	snprintf(root, sizeof root, "%.1000s" TREE_UP, self);
	const char *tree = mac ? "macos-universal" : win64_tree(root, variant);
	snprintf(dir, sizeof dir, "%s/build/%.*s/%s/%s", root, TREE_PATH(tree),
			 variant);
	snprintf(exe, sizeof exe, "%s/fenestal-testbed%s", dir, mac ? "" : ".exe");
	snprintf(mcp, sizeof mcp, "%s/fenestal-mcp%s", dir, mac ? "" : ".exe");
	/* fenestal-dev beside them: a sweep's program on that machine. */
	snprintf(dev, sizeof dev, "%s/fenestal-dev%s", dir, mac ? "" : ".exe");
	/* MoltenVK beside the program, where the library opens it directly: a
	 * Metal round still lists Vulkan's GPUs for the titlebar's box, and
	 * without it the listing is an error. */
	char molten[1400];
	snprintf(molten, sizeof molten, "%s/libMoltenVK.dylib", dir);
	for (int i = 0; i < (mac ? 4 : 3); i++) {
		/* MoltenVK is the Mac's third file; a Windows round's is
		 * fenestal-dev's. */
		const char *f_name = i == 0   ? exe
							 : i == 1 ? mcp
							 : mac && i == 2 ? molten
											: dev;
		FILE *f = fopen(f_name, "rb");
		if (!f) {
			fprintf(stderr, "stage: no %s -- ./build.sh %s %s\n", f_name, tree,
					variant);
			return false;
		}
		fclose(f);
	}
	char dst[1200];
	if (mac)
		snprintf(dst, sizeof dst, "fenestal/drive/%s", variant);
	else
		snprintf(dst, sizeof dst, "C:/fenestal/drive");
	char mk[1600], o_s[8000];
	Str  o  = { 0 };
	int  rc = -1;
	if (mac)
		snprintf(mk, sizeof mk, "mkdir -p %s", dst);
	else
		snprintf(mk, sizeof mk,
				 "if not exist \"C:\\\\fenestal\\\\drive\" mkdir "
				 "\"C:\\\\fenestal\\\\drive\"");
	ssh_capture(dest, mk, &o, &rc);
	str_free(&o);

	/* The files: the program, the bridge and fenestal-dev; MoltenVK on the
	 * Mac; and for a checker round, Khronos' loader and validation layer
	 * beside them, which the library opens before MoltenVK. A release
	 * round has none, and an earlier round's are taken away first. */
	const char *srcs[10];
	char        loader_paths[5][1400];
	int         nsrc = 0;
	srcs[nsrc++] = exe;
	srcs[nsrc++] = mcp;
	if (mac)
		srcs[nsrc++] = molten;
	srcs[nsrc++] = dev;
	/* llvm-mingw's AddressSanitizer is a DLL every instrumented image
	 * imports, which the build puts beside the programs: an asan round
	 * without it starts nothing. */
	char asan_dll[1400];
	snprintf(asan_dll, sizeof asan_dll,
			 "%s/libclang_rt.asan_dynamic-x86_64.dll", dir);
	if (!mac && access(asan_dll, R_OK) == 0)
		srcs[nsrc++] = asan_dll;
	char ldir[1024];
	const bool loader =
		mac && strcmp(variant, "release") != 0 &&
		bare_mac_loader_dir(ldir, sizeof ldir);
	if (loader) {
		for (int i = 0; i < 5; i++) {
			snprintf(loader_paths[i], sizeof loader_paths[i], "%s/%s",
					 ldir, MAC_LOADER_FILES[i]);
			srcs[nsrc++] = loader_paths[i];
		}
	} else if (mac) {
		char rm[3000];
		snprintf(rm, sizeof rm,
				 "rm -f %.500s/libvulkan.1.dylib "
				 "%.500s/libVkLayer_khronos_validation.dylib "
				 "%.500s/VkLayer_khronos_validation.json "
				 "%.500s/MoltenVK_icd.json %.500s/Vulkan-LICENSE.txt",
				 dst, dst, dst, dst, dst);
		ssh_capture(dest, rm, &o, &rc);
		str_free(&o);
	}
	/* Windows will not write over an image a process still runs -- the
	 * bridge a round after a boot left behind, still ending -- and does
	 * rename one: each program moved aside first, and the one moved aside
	 * last time deleted where nothing runs it any more. */
	if (!mac) {
		Str aside = { 0 };
		for (int i = 0; i < nsrc; i++) {
			const char *base = strrchr(srcs[i], '/');
			base             = base ? base + 1 : srcs[i];
			str_addf(&aside,
					 "%sif exist \"C:\\\\fenestal\\\\drive\\\\%.200s\" "
					 "(del /f /q \"C:\\\\fenestal\\\\drive\\\\%.200s.old\" "
					 "2>nul & move /y \"C:\\\\fenestal\\\\drive\\\\%.200s\" "
					 "\"C:\\\\fenestal\\\\drive\\\\%.200s.old\" >nul)",
					 i ? " & " : "", base, base, base, base);
		}
		if (aside.p)
			ssh_capture(dest, aside.p, &o, &rc);
		str_free(&o);
		str_free(&aside);
	}
	bool sent = true;
	for (int i = 0; i < nsrc && sent; i++) {
		snprintf(o_s, sizeof o_s,
				 "scp -q %s '%.1300s' "
				 "'%.500s:%.1200s/'",
				 ssh_opts(dest), srcs[i], dest, dst);
		sent = sh_run(o_s, &o, &rc) && rc == 0;
		if (!sent)
			fprintf(stderr, "stage: %s: copying %s failed\n", dest,
					srcs[i]);
		str_free(&o);
	}
	if (!sent)
		return false;
	if (mac)
		snprintf(there, n, "%s/fenestal-testbed", dst);
	else
		snprintf(there, n, "C:\\fenestal\\drive\\fenestal-testbed.exe");
	printf("stage: %s -> %s:%s\n", exe, dest, there);
	return true;
}

bool bare_stage_dest(const char *dest, const char *variant, char *there,
					 size_t n)
{
	const System sys = system_of(dest);
	if (sys == SYS_MAC || sys == SYS_WINDOWS)
		return stage_other(dest, sys, variant, there, n);
	return false;
}

/* A helper root runs on the machine for a round, sent where the tree has
 * built one: a round without it says what it could not do. By root into
 * root's own directory (bare.h), and renamed into place, so that one still
 * running is not written over. One that
 * will not go is said here, where the copy a former round left would
 * otherwise be run in its place unnoticed. */
static void stage_helper(const char *name, const char *dest, const char *from,
						 const char *helper)
{
	char src[1300], root[520], script[700];
	snprintf(src, sizeof src, "%.1100s/%.60s", from, helper);
	if (access(src, R_OK) != 0)
		return;
	root_of(dest, root, sizeof root);
	snprintf(script, sizeof script,
			 ROOT_D
			 "f=$d/%.60s; cat > \"$f.new\" && chmod 700 \"$f.new\" && "
			 "mv -f \"$f.new\" \"$f\"",
			 helper);
	Str o  = { 0 };
	int rc = -1;
	if (!ssh_stream(root, script, 60, src, &o, &rc) || rc != 0)
		fprintf(stderr, "stage: %s: %s was not copied\n", name, helper);
	str_free(&o);
}

bool bare_stage(const char *name, const char *variant, char *there, size_t n)
{
	char dest[256];
	bare_dest(name, dest, sizeof dest);
	if (bare_stage_dest(dest, variant, there, n))
		return true;
	{
		const System sys = system_of(dest);
		if (sys == SYS_MAC || sys == SYS_WINDOWS)
			return false;
	}

	const System sys = system_of(dest);
	Str arch = { 0 };
	int rc = -1;
	if (!ssh_capture(dest, "uname -m", &arch, &rc) || rc != 0) {
		fprintf(stderr, "stage: %s: cannot reach it\n", name);
		return false;
	}
	char a[64], h[512];
	trimmed(arch.p ? arch.p : "", a, sizeof a);
	str_free(&arch);
	if (!bare_home(dest, h, sizeof h)) {
		fprintf(stderr, "stage: %s: no $HOME\n", name);
		return false;
	}

	unsigned     want = 0;
	const char  *tree = tree_for(sys, a, &want);
	if (!tree) {
		fprintf(stderr,
				"stage: %s is %s %s, and no tree is built for it\n", name,
				sys == SYS_FREEBSD ? "FreeBSD" : "Linux", a);
		return false;
	}

	/* This program's own directory is build/<group>/<tree>/<variant>/;
	 * TREE_UP is the checkout, and the program to send is the target
	 * tree's under it. */
	char self[1024];
	if (!pf_self_dir(self, sizeof self)) {
		fprintf(stderr, "stage: cannot find this program's directory\n");
		return false;
	}
	char root[1024];
	snprintf(root, sizeof root, "%.1000s" TREE_UP, self);
	char exe[1200];
	snprintf(exe, sizeof exe, "%s/build/%.*s/%s/%s/fenestal-testbed", root,
			 TREE_PATH(tree), variant);
	FILE *probe = fopen(exe, "rb");
	if (!probe) {
		fprintf(stderr,
				"stage: no %s -- ./build.sh %s %s (the %s machine's tree)\n",
				exe, tree, variant, a);
		return false;
	}
	fclose(probe);
	const unsigned got = elf_machine(exe);
	if (got && got != want) {
		fprintf(stderr,
				"stage: %s is built for machine %#x and %s is %s: it takes "
				"the %s tree's\n",
				exe, got, name, a, tree);
		return false;
	}

	/* The directory there: <home>/fenestal-drive/<tree>-<variant>/, and the
	 * program under it. */
	char dst[1200];
	snprintf(dst, sizeof dst, "%s/%s/%s-%s", h, DRIVE_DIR, tree, variant);
	char mk[1400];
	snprintf(mk, sizeof mk, "mkdir -p '%s'", dst);
	Str o = { 0 };
	ssh_capture(dest, mk, &o, &rc);
	str_free(&o);
	if (rc != 0) {
		fprintf(stderr, "stage: %s: cannot make %s\n", name, dst);
		return false;
	}
	/* The bridge too: a round there is reached through
	 * `<dir>/fenestal-mcp <socket>`, the remote's stdio its own. */
	char mcp[1300], dir[1200];
	snprintf(dir, sizeof dir, "%s", exe);
	char *slash = strrchr(dir, '/');
	if (slash)
		*slash = '\0';
	snprintf(mcp, sizeof mcp, "%.1100s/fenestal-mcp", dir);
	char dev[1300];
	snprintf(dev, sizeof dev, "%.1100s/fenestal-dev", dir);
	char scp[6200];
	snprintf(scp, sizeof scp,
			 "scp -q %s '%.1200s' "
			 "'%.1200s' '%.1200s' '%.500s:%.1100s/'",
			 ssh_opts(dest), exe, mcp, dev, dest, dst);
	const bool sent = sh_run(scp, &o, &rc) && rc == 0;
	str_free(&o);
	if (!sent) {
		fprintf(stderr, "stage: %s: copying %s failed\n", name, exe);
		return false;
	}
	/* The hands too, uinput devices made there as root; the hold on the
	 * machine's own devices, which a round takes before it starts the
	 * program; and the scanout's reader, for a KMS round's pictures. */
	stage_helper(name, dest, dir, "uinput-hands");
	stage_helper(name, dest, dir, "input-hold");
	stage_helper(name, dest, dir, "kms_grab");
	snprintf(there, n, "%s/fenestal-testbed", dst);

	/* The suppressions a checker reads, and the runtime it links, this
	 * desktop's own copy: the instrumentation and the runtime are one
	 * compiler's, and the machine's distribution ships another's. A program
	 * of another processor gets no runtime sent -- the copies beside this
	 * host's cross compiler are not the machine's either, and ldd there
	 * says when the machine has not got one. */
	char supp[2][1200];
	int  ns = 0;
	snprintf(supp[ns++], sizeof supp[0], "%.1000s/lsan.supp", root);
	tsan_supp_joined(root, supp[ns++], sizeof supp[0]);
	char scp_supp[4400];
	snprintf(scp_supp, sizeof scp_supp,
			 "scp -q %s "
			 "'%.1100s' '%.1100s' '%.500s:%.1100s/' 2>/dev/null",
			 ssh_opts(dest), supp[0], supp[1], dest, dst);
	sh_run(scp_supp, &o, &rc);
	str_free(&o);
	if (!strcmp(variant, "asan") || !strcmp(variant, "tsan")) {
		char host[64];
		const char *h_arch = "";
		{
			Str u = { 0 };
			int r = -1;
			if (sh_run("uname -m", &u, &r) && u.p) {
				trimmed(u.p, host, sizeof host);
				h_arch = host;
			}
			str_free(&u);
		}
		if (!strcmp(h_arch, a)) {
			/* The runtimes `exe` links, by soname, and this host's copy
			 * of each from its own compiler. */
			Str need = { 0 };
			int r = -1;
			char dyn[1300];
			snprintf(dyn, sizeof dyn,
					 "readelf -d '%.1100s' 2>/dev/null | "
					 "grep -oE 'lib(asan|tsan|ubsan|lsan)\\.so\\.[0-9]+' | "
					 "sort -u", exe);
			if (sh_run(dyn, &need, &r) && need.p) {
				for (char *line = need.p; *line;) {
					char *nl = strchr(line, '\n');
					if (nl)
						*nl = '\0';
					if (*line) {
						char find[256], path[1024];
						Str  where = { 0 };
						snprintf(find, sizeof find,
								 "gcc -print-file-name='%.120s' 2>/dev/null",
								 line);
						int fr = -1;
						if (sh_run(find, &where, &fr) && where.p) {
							trimmed(where.p, path, sizeof path);
							if (path[0] == '/' && access(path, R_OK) == 0) {
								char rt_scp[2600];
								snprintf(rt_scp, sizeof rt_scp,
										 "scp -q %s "
										 "'%.1000s' '%.500s:%.1100s/'",
										 ssh_opts(dest), path, dest, dst);
								Str ro = { 0 };
								int rr = -1;
								sh_run(rt_scp, &ro, &rr);
								str_free(&ro);
							}
						}
						str_free(&where);
					}
					line = nl ? nl + 1 : line + strlen(line);
				}
			}
			str_free(&need);
		}
	}

	/* It links there: the same ldd the program will be run under, with the
	 * staged runtime first where one was sent -- ldd without it reports
	 * libasan.so.N not found on a machine that has none installed, and a
	 * checker round runs with it (remote_start() sets the same path). */
	char ldd[1700];
	snprintf(ldd, sizeof ldd, "LD_LIBRARY_PATH='%s' ldd '%s' 2>&1", dst,
			 there);
	Str out = { 0 };
	const bool asked = ssh_capture(dest, ldd, &out, &rc);
	if (asked && out.p && strstr(out.p, "not found")) {
		fprintf(stderr, "stage: %s has not got a library %s links:\n%s", name,
				exe, out.p);
		str_free(&out);
		return false;
	}
	str_free(&out);
	printf("stage: %s -> %s\n", exe, there);
	return true;
}

/* ---- the probe tools' side ------------------------------------------------ */

bool bare_first(char *name, size_t n)
{
	const char *env = getenv("FNL_DRIVE_BARE");
	if (env && *env) {
		const char *p = env;
		while (*p == ' ' || *p == '\t')
			p++;
		const size_t l = strcspn(p, ", \t\n");
		if (l) {
			snprintf(name, n, "%.*s", (int)l, p);
			return true;
		}
	}
	char file[512];
	hosts_path(file, sizeof file);
	FILE *f = fopen(file, "r");
	if (!f)
		return false;
	char line[512];
	bool ok = false;
	while (fgets(line, sizeof line, f)) {
		char *p = line;
		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p || *p == '#' || *p == '\n' || *p == '\r')
			continue;
		const size_t l = strcspn(p, " \t\r\n#");
		if (l) {
			snprintf(name, n, "%.*s", (int)l, p);
			ok = true;
		}
		break;
	}
	fclose(f);
	return ok;
}

bool bare_arch(const char *dest, char *out, size_t n)
{
	out[0] = '\0';
	Str  o  = { 0 };
	int  rc = -1;
	if (!ssh_capture(dest, "uname -m", &o, &rc) || rc != 0 || !o.p) {
		str_free(&o);
		return false;
	}
	trimmed(o.p, out, n);
	str_free(&o);
	return out[0] != '\0';
}

/* TREES: an x86-64 Linux tree's programs come from linux-arm64 on ARM and
 * FreeBSD's from the freebsd-x86_64 tree, and a tree the table does not
 * name goes as it is. */
void bare_tree_name(const char *name, const char *tree, char *out, size_t n)
{
	snprintf(out, n, "%s", tree);
	if (strncmp(tree, "linux-x86_64-", 13))
		return;
	char         dest[256];
	char         arch[64];
	const System sys = bare_dest(name, dest, sizeof dest) ? system_of(dest)
														  : SYS_UNKNOWN;
	if (sys == SYS_UNKNOWN || !bare_arch(dest, arch, sizeof arch))
		return;
	if (sys == SYS_LINUX && !strcmp(arch, "aarch64"))
		snprintf(out, n, "linux-arm64");
	else if (sys == SYS_FREEBSD && !strcmp(arch, "amd64"))
		snprintf(out, n, "freebsd-x86_64");
}

static void nap_ms(int ms)
{
	struct timespec ts;
	ts.tv_sec  = ms / 1000;
	ts.tv_nsec = (long)(ms % 1000) * 1000000L;
	nanosleep(&ts, NULL);
}

static double mono_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/* This program's build tree's top: build/<group>/<tree>/<variant>/ is
 * four levels down from it. */
static bool tree_root(char *out, size_t n)
{
	char self[1024];
	if (!pf_self_dir(self, sizeof self))
		return false;
	snprintf(out, n, "%.900s" TREE_UP, self);
	return true;
}

bool bare_send(const char *name, const char *local, const char *label,
			   const char *variant, char *there, size_t n)
{
	char dest[256];
	if (!bare_dest(name, dest, sizeof dest)) {
		fprintf(stderr, "send: %s: no such machine\n", name);
		return false;
	}
	char home[600];
	if (!bare_home(dest, home, sizeof home)) {
		fprintf(stderr, "send: %s: no $HOME there\n", name);
		return false;
	}
	char dst[1200];
	snprintf(dst, sizeof dst, "%s/%s/%s-%s", home, DRIVE_DIR, label, variant);
	char mk[1400];
	snprintf(mk, sizeof mk, "mkdir -p '%s'", dst);
	Str  o  = { 0 };
	int  rc = -1;
	ssh_capture(dest, mk, &o, &rc);
	str_free(&o);
	if (rc != 0) {
		fprintf(stderr, "send: %s: cannot make %s\n", name, dst);
		return false;
	}
	char root[1024];
	if (!tree_root(root, sizeof root)) {
		fprintf(stderr, "send: cannot find this program's directory\n");
		return false;
	}
	/* The program and the two suppressions: a checker reads them, and a
	 * program that is not one does not. */
	char tsan_supp[1200];
	tsan_supp_joined(root, tsan_supp, sizeof tsan_supp);
	char scp[5200];
	snprintf(scp, sizeof scp,
			 "scp -q %s '%.1100s' "
			 "'%.1000s/lsan.supp' '%.1150s' '%.500s:%.1100s/' "
			 "2>/dev/null",
			 ssh_opts(dest), local, root, tsan_supp, dest, dst);
	str_free(&o);
	rc = -1;
	const bool sent = sh_run(scp, &o, &rc) && rc == 0;
	if (!sent) {
		/* The suppressions may be all that is missing: the program alone
		 * still goes, and a checker then reads the machine's. */
		char one[4400];
		snprintf(one, sizeof one,
				 "scp -q %s '%.1100s' "
				 "'%.500s:%.1100s/'",
				 ssh_opts(dest), local, dest, dst);
		str_free(&o);
		rc = -1;
		if (!(sh_run(one, &o, &rc) && rc == 0)) {
			fprintf(stderr, "send: %s: copying %s failed\n", name, local);
			str_free(&o);
			return false;
		}
	}
	str_free(&o);
	snprintf(there, n, "%s/%s", dst,
			 strrchr(local, '/') ? strrchr(local, '/') + 1 : local);

	/* The checkers' runtime, this desktop's own copy where the machine is
	 * this processor's: the instrumentation and the
	 * runtime are one compiler's, and a program of another processor is
	 * run by the machine's own. */
	if (!strcmp(variant, "asan") || !strcmp(variant, "tsan")) {
		char host[64] = "", arch[64] = "";
		Str  u        = { 0 };
		int  r        = -1;
		if (sh_run("uname -m", &u, &r) && u.p)
			trimmed(u.p, host, sizeof host);
		str_free(&u);
		(void)bare_arch(dest, arch, sizeof arch);
		if (host[0] && !strcmp(host, arch)) {
			char dyn[1300];
			snprintf(dyn, sizeof dyn,
					 "readelf -d '%.1100s' 2>/dev/null | "
					 "grep -oE 'lib(asan|tsan|ubsan|lsan)\\.so\\.[0-9]+' | "
					 "sort -u", local);
			Str need = { 0 };
			r        = -1;
			if (sh_run(dyn, &need, &r) && need.p) {
				for (char *line = need.p; *line;) {
					char *nl = strchr(line, '\n');
					if (nl)
						*nl = '\0';
					if (*line) {
						char find[256];
						Str  where = { 0 };
						int  fr    = -1;
						snprintf(find, sizeof find,
								 "gcc -print-file-name='%.120s' "
								 "2>/dev/null", line);
						if (sh_run(find, &where, &fr) && where.p) {
							char path[1024];
							trimmed(where.p, path, sizeof path);
							if (path[0] == '/' && access(path, R_OK) == 0) {
								char rt_scp[2600];
								snprintf(rt_scp, sizeof rt_scp,
										 "scp -q %s "
										 "'%.1000s' '%.500s:%.1100s/'",
										 ssh_opts(dest), path, dest, dst);
								Str ro = { 0 };
								int rr = -1;
								sh_run(rt_scp, &ro, &rr);
								str_free(&ro);
							}
						}
						str_free(&where);
					}
					line = nl ? nl + 1 : line + strlen(line);
				}
			}
			str_free(&need);
		}
	}
	/* It links there, under the same library path the run uses. */
	char ldd[1700];
	snprintf(ldd, sizeof ldd, "LD_LIBRARY_PATH='%s' ldd '%s' 2>&1", dst,
			 there);
	Str  out   = { 0 };
	rc         = -1;
	const bool asked = ssh_capture(dest, ldd, &out, &rc);
	if (asked && out.p && strstr(out.p, "not found")) {
		fprintf(stderr, "send: %s has not got a library %s links:\n%s\n",
				name, local, said_of(&out, ""));
		str_free(&out);
		return false;
	}
	str_free(&out);
	return true;
}

int bare_run_stream(const char *name, const char *command, const char *prog,
					double seconds)
{
	char dest[256];
	if (!bare_dest(name, dest, sizeof dest))
		return -1;
	/* The words before the fork, which starts the shared connection in
	 * this process. */
	char opts[600];
	snprintf(opts, sizeof opts, "ssh -n %s", ssh_opts(dest));
	const pid_t pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
		char     *argv[32];
		const int k = words(opts, argv, 28);
		argv[k]     = dest;
		argv[k + 1] = (char *)command;
		argv[k + 2] = NULL;
		execvp("ssh", argv);
		_exit(127);
	}
	const double end = mono_now() + seconds;
	int          status = 0;
	pid_t        got    = 0;
	for (;;) {
		got = waitpid(pid, &status, WNOHANG);
		if (got == pid || (got < 0 && errno != EINTR))
			break;
		if (mono_now() >= end) {
			/* By its own name, as pkill knows it: fifteen characters on
			 * Linux, nineteen on FreeBSD (MAXCOMLEN), so a name longer
			 * than fifteen is matched there by the longer cut alone. That
			 * is asked only where the shorter matched nothing: a second
			 * SIGTERM is not sent to a program ending on the first. */
			char killcmd[300];
			snprintf(killcmd, sizeof killcmd,
					 "pkill -x '%.15s' 2>/dev/null || "
					 "pkill -x '%.19s' 2>/dev/null",
					 prog, prog);
			Str o = { 0 };
			int r = -1;
			ssh_capture(dest, killcmd, &o, &r);
			str_free(&o);
			const double end2 = mono_now() + 15.0;
			while (mono_now() < end2) {
				got = waitpid(pid, &status, WNOHANG);
				if (got == pid || (got < 0 && errno != EINTR))
					break;
				nap_ms(50);
			}
			if (got != pid) {
				/* The ssh, then, which a program that ignored the signal
				 * keeps open. */
				kill(pid, SIGKILL);
				while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
					;
			}
			break;
		}
		nap_ms(10);
	}
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	if (WIFSIGNALED(status))
		return 128 + WTERMSIG(status);
	return -1;
}

#endif /* !_WIN32 */
