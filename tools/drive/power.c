/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Which system a laptop boots, a reboot into it, and waking one that is
 * off.
 *
 *     power where schenker      # stick, windows, macos
 *     power boot schenker windows
 *     power boot aspire stick
 *     power boot schenker macos
 *     power learn aspire        # its MACs, for wake
 *     power wake aspire
 *
 * A laptop here runs either its live key (the boot images' repository's,
 * root by ssh) or its installed Windows (the native driver's machine, the
 * account by ssh), under one name: root@NAME answering is the key, NAME
 * answering `ver` is Windows. `boot` sets the firmware's next boot for one
 * boot only and reboots -- from the key, efibootmgr's BootNext, and from
 * Windows, bcdedit's {fwbootmgr} bootsequence, or a plain restart where
 * there is no entry -- then waits for the system asked for and says which
 * came up, and into Windows or macOS waits on until the logon's input is
 * too old for a round to take for a hand's. Nothing changes the firmware's
 * order itself.
 *
 * A machine with a macOS stick names that stick's firmware entry, by its
 * description, in `macos-entry-NAME` under the state directory; the way
 * out of macOS is a plain restart, the firmware's order taking it to the
 * key. A machine with all its systems on its own disks and one GRUB menu
 * before them is a line of `menu-hosts`: there `stick` is its installed
 * Linux, the menu's default, and `boot` leaves the menu a choice for one
 * start with the machine's own `boot-next`, which is the same from each of
 * its systems, macOS included. `wake` sends a magic packet to each wired
 * port `learn` found with Wake-on-LAN. A machine named in `cold-hosts` goes
 * into Windows and macOS from off and never by a restart; `--cold` or
 * `--warm` chooses for one boot whatever the list says.
 *
 * A FreeBSD lab machine (fpbox) is `freebsd` to `where`, learnt and woken
 * like the laptops, and never booted: it has no other system.
 */
#include <arpa/inet.h>
#include <ctype.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "mcp_client.h"
#include "platform.h"

/* A reboot down and up again: Windows with its updates is the slow one. */
#define DOWN_TIMEOUT 120.0
#define UP_TIMEOUT   420.0
/* From a machine that stopped answering to the magic packet: nothing
 * answering ssh is not yet powered off with its port armed. */
#define COLD_SETTLE 10.0
#define WAKE_AGAIN  30.0
/* How long a Mac's desktop login may lag ssh, which Remote Login answers at
 * boot. */
#define LOGIN_TIMEOUT 180.0

static const char *const UP[] = { "stick", "windows", "macos" };
/* Up, but no system `boot` takes a machine to: a FreeBSD lab machine runs
 * that and nothing else. */
static const char *const UP_ONLY[] = { "freebsd" };

static double mono(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void nap(double s)
{
	struct timespec ts;
	ts.tv_sec  = (time_t)s;
	ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
	nanosleep(&ts, NULL);
}

static void state_dir(char *out, size_t n)
{
	const char *s = getenv("XDG_STATE_HOME");
	if (s && *s) {
		snprintf(out, n, "%s/fenestal", s);
		return;
	}
	const char *h = getenv("HOME");
	if (h && *h)
		snprintf(out, n, "%s/.local/state/fenestal", h);
	else
		snprintf(out, n, "fenestal");
}

/* `argv` run with both streams captured, no more than `seconds` before it
 * is killed -- a machine that is going down leaves ssh hanging. True where
 * it ended in time; `timed` says it was the deadline instead. */
static bool run(char *const argv[], double seconds, Str *out, Str *err,
				int *rc, bool *timed)
{
	out->n = out->cap = err->n = err->cap = 0;
	*timed = false;
	*rc    = -1;
	int outp[2], errp[2];
	if (pipe(outp) != 0)
		return false;
	if (pipe(errp) != 0) {
		close(outp[0]);
		close(outp[1]);
		return false;
	}
	const pid_t pid = fork();
	if (pid < 0) {
		close(outp[0]);
		close(outp[1]);
		close(errp[0]);
		close(errp[1]);
		return false;
	}
	if (pid == 0) {
		int devnull = open("/dev/null", O_RDONLY);
		if (devnull >= 0)
			dup2(devnull, 0);
		dup2(outp[1], 1);
		dup2(errp[1], 2);
		close(outp[0]);
		close(outp[1]);
		close(errp[0]);
		close(errp[1]);
		execvp(argv[0], argv);
		_exit(127);
	}
	close(outp[1]);
	close(errp[1]);
	char   buf[8192];
	bool   open_o = true, open_e = true;
	double end    = mono() + seconds;
	while (open_o || open_e) {
		const double left = end - mono();
		if (left <= 0) {
			*timed = true;
			kill(pid, SIGKILL);
			break;
		}
		struct timeval tv;
		tv.tv_sec  = (time_t)left;
		tv.tv_usec = (long)((left - (double)tv.tv_sec) * 1e6);
		fd_set set;
		FD_ZERO(&set);
		int max = 0;
		if (open_o) {
			FD_SET(outp[0], &set);
			if (outp[0] >= max)
				max = outp[0] + 1;
		}
		if (open_e) {
			FD_SET(errp[0], &set);
			if (errp[0] >= max)
				max = errp[0] + 1;
		}
		const int got = select(max, &set, NULL, NULL, &tv);
		if (got < 0 && errno != EINTR)
			break;
		if (got <= 0)
			continue;
		if (open_o && FD_ISSET(outp[0], &set)) {
			const ssize_t r = read(outp[0], buf, sizeof buf);
			if (r > 0)
				str_add(out, buf, (size_t)r);
			else
				open_o = false;
		}
		if (open_e && FD_ISSET(errp[0], &set)) {
			const ssize_t r = read(errp[0], buf, sizeof buf);
			if (r > 0)
				str_add(err, buf, (size_t)r);
			else
				open_e = false;
		}
	}
	close(outp[0]);
	close(errp[0]);
	while (waitpid(pid, &*rc, 0) < 0 && errno == EINTR)
		;
	if (!out->p)
		str_add(out, "", 0);
	if (!err->p)
		str_add(err, "", 0);
	if (*timed)
		return false;
	*rc = WIFEXITED(*rc) ? WEXITSTATUS(*rc) : 128 + WTERMSIG(*rc);
	return true;
}

/* ssh to `target` and back, with its own options; false where the deadline
 * passed, `timed` saying it did. */
static bool ssh(const char *target, const char *command,
				const char *const opts[], int nopts, double seconds,
				Str *out, Str *err, int *rc, bool *timed)
{
	/* ssh joins its trailing arguments and hands the line to the remote
	 * shell, so the command goes as it is and is not quoted: a quoted one
	 * is a word the remote shell looks up as a program's name. */
	char  *argv[24];
	int    n    = 0;
	argv[n++]   = (char *)"ssh";
	argv[n++]   = (char *)"-o";
	argv[n++]   = (char *)"BatchMode=yes";
	argv[n++]   = (char *)"-o";
	argv[n++]   = (char *)"ConnectTimeout=5";
	/* Each option is its value: the -o is this function's, as the
	 * callers write HostKeyAlias=... alone. */
	for (int i = 0; i < nopts && n < 18; i++) {
		argv[n++] = (char *)"-o";
		argv[n++] = (char *)opts[i];
	}
	argv[n++] = (char *)target;
	argv[n++] = (char *)command;
	argv[n]   = NULL;
	return run(argv, seconds, out, err, rc, timed);
}

/* The macOS host key is known_hosts' under NAME-mac.local: under NAME's own
 * alias ssh would refuse it as a changed key. */
static const char *mac_opts(const char *host, char *opt)
{
	snprintf(opt, 600, "HostKeyAlias=%s-mac.local", host);
	return opt;
}

static void trimmed(const char *text, char *out, size_t n)
{
	size_t at = 0, end = strlen(text);
	while (end && (text[end - 1] == '\n' || text[end - 1] == '\r' ||
				   text[end - 1] == ' ' || text[end - 1] == '\t'))
		end--;
	while (at < end && (text[at] == ' ' || text[at] == '\t'))
		at++;
	/* `out` may be `text` itself, which a printf into it could not be. */
	size_t l = end - at;
	if (!n)
		return;
	if (l >= n)
		l = n - 1;
	memmove(out, text + at, l);
	out[l] = '\0';
}

/* `stick`, `windows`, `macos`, `off`, or `unknown` when a system answered
 * the connection and then not in time -- one going down or coming up. */
static const char *where(const char *host)
{
	char target[400], out[64] = "";
	Str  o = { 0 }, e = { 0 };
	int  rc = -1;
	bool timed = false;
	static const char *noopts[1];

	snprintf(target, sizeof target, "root@%s", host);
	if (ssh(target, "uname -s", noopts, 0, 20.0, &o, &e, &rc, &timed) &&
		rc == 0) {
		trimmed(o.p, out, sizeof out);
		if (!strcmp(out, "Linux")) {
			str_free(&o);
			str_free(&e);
			return "stick";
		}
		if (!strcmp(out, "FreeBSD")) {
			str_free(&o);
			str_free(&e);
			return "freebsd";
		}
	}
	if (timed) {
		str_free(&o);
		str_free(&e);
		return "unknown";
	}
	str_free(&o);
	str_free(&e);
	if (ssh(host, "ver", noopts, 0, 20.0, &o, &e, &rc, &timed) && rc == 0 &&
		strstr(o.p ? o.p : "", "Windows")) {
		str_free(&o);
		str_free(&e);
		return "windows";
	}
	if (timed) {
		str_free(&o);
		str_free(&e);
		return "unknown";
	}
	str_free(&o);
	str_free(&e);
	char mac[600];
	const char *opts[2] = { mac_opts(host, mac) };
	if (ssh(host, "uname -s", opts, 1, 20.0, &o, &e, &rc, &timed) && rc == 0) {
		trimmed(o.p, out, sizeof out);
		if (!strcmp(out, "Darwin")) {
			str_free(&o);
			str_free(&e);
			return "macos";
		}
	}
	str_free(&o);
	str_free(&e);
	return timed ? "unknown" : "off";
}

/* `ssh()` for the command that restarts the machine, or false when the
 * connection hung instead of dropping: a system shutting down does that,
 * and it is the restart and no failure. `hung` says which it was. */
static bool going_down(const char *target, const char *command,
					   const char *const opts[], int nopts, Str *err,
					   int *rc, bool *hung)
{
	Str out = { 0 };
	bool timed = false;
	const bool ended = ssh(target, command, opts, nopts, 60.0, &out, err, rc,
						   &timed);
	str_free(&out);
	*hung = timed;
	return ended;
}

static void file_path(char *out, size_t n, const char *name, const char *host)
{
	char dir[900];
	state_dir(dir, sizeof dir);
	snprintf(out, n, "%s/%s-%s", dir, name, host);
}

/* The directory and its parents, as os.makedirs() takes them. */
static void mkdir_p(const char *path)
{
	char  buf[1000];
	char *p;
	snprintf(buf, sizeof buf, "%s", path);
	for (p = buf + 1; *p; p++) {
		if (*p != '/')
			continue;
		*p = '\0';
		mkdir(buf, 0700);
		*p = '/';
	}
	mkdir(buf, 0700);
}

static bool read_line_file(const char *path, char *out, size_t n)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		out[0] = '\0';
		return false;
	}
	if (!fgets(out, (int)n, f))
		out[0] = '\0';
	fclose(f);
	return true;
}

static void remember_stick(const char *host, const char *desc)
{
	char dir[900], path[1000];
	state_dir(dir, sizeof dir);
	mkdir_p(dir);
	file_path(path, sizeof path, "stick-entry", host);
	FILE *f = fopen(path, "w");
	if (f) {
		fprintf(f, "%s\n", desc);
		fclose(f);
	}
}

static bool stick_entry(const char *host, char *out, size_t n)
{
	char path[1000];
	file_path(path, sizeof path, "stick-entry", host);
	if (!read_line_file(path, out, n))
		return false;
	trimmed(out, out, n);
	return out[0] != '\0';
}

/* Never guessed: the key's firmware entry starts "UEFI:" as well. */
static bool macos_entry(const char *host, char *out, size_t n)
{
	char path[1000];
	file_path(path, sizeof path, "macos-entry", host);
	if (!read_line_file(path, out, n))
		return false;
	size_t l = strlen(out);
	while (l && (out[l - 1] == '\n' || out[l - 1] == '\r'))
		out[--l] = '\0';
	return out[0] != '\0';
}

/* Whether `host` is a line of the state directory's `list`, a name and
 * then, after a #, a remark. */
static bool listed(const char *list, const char *host)
{
	char dir[900], path[1000];
	state_dir(dir, sizeof dir);
	snprintf(path, sizeof path, "%s/%s", dir, list);
	FILE *f = fopen(path, "r");
	if (!f)
		return false;
	char line[512];
	bool any = false;
	while (!any && fgets(line, sizeof line, f)) {
		line[strcspn(line, "#")] = '\0';
		const char  *p = line + strspn(line, " \t");
		const size_t l = strcspn(p, " \t\r\n");
		any            = l == strlen(host) && !strncmp(p, host, l);
	}
	fclose(f);
	return any;
}

/* The boot menu's own name for a system `boot` takes a machine to. */
static const char *menu_entry(const char *target)
{
	return !strcmp(target, "stick") ? "cachyos" : target;
}

/* (BootCurrent, the entries' identifiers and descriptions) of `efibootmgr`. */
static bool efi_entries(const char *host, char *current, size_t cn,
						char ids[][5], char desc[][256], int *n,
						int max)
{
	Str out = { 0 }, err = { 0 };
	int  rc = -1;
	bool timed = false;
	static const char *noopts[1];
	char target[400];
	snprintf(target, sizeof target, "root@%s", host);
	if (!ssh(target, "efibootmgr", noopts, 0, 60.0, &out, &err, &rc, &timed)) {
		str_free(&out);
		str_free(&err);
		return false;
	}
	str_free(&err);
	current[0] = '\0';
	*n         = 0;
	const char *p = out.p ? out.p : "";
	while (*p) {
		const char *nl = strchr(p, '\n');
		const size_t l = nl ? (size_t)(nl - p) : strlen(p);
		char line[512];
		snprintf(line, sizeof line, "%.*s", (int)(l < 511 ? l : 511), p);
		if (!strncmp(line, "BootCurrent:", 12)) {
			char *q = line + 12;
			while (*q == ' ')
				q++;
			snprintf(current, cn, "%.4s", q);
		} else if (!strncmp(line, "Boot", 4) && l >= 9 &&
				   isalnum((unsigned char)line[4]) &&
				   isalnum((unsigned char)line[5]) &&
				   isalnum((unsigned char)line[6]) &&
				   isalnum((unsigned char)line[7]) &&
				   (line[8] == '*' || line[8] == ' ') && *n < max) {
			snprintf(ids[*n], 5, "%.4s", line + 4);
			const char *d = line + 9;
			const char *tab = strchr(d, '\t');
			size_t      dl  = tab ? (size_t)(tab - d) : strlen(d);
			char        dd[512];
			snprintf(dd, sizeof dd, "%.*s", (int)dl, d);
			trimmed(dd, desc[*n], 256);
			(*n)++;
		}
		p = nl ? nl + 1 : p + l;
	}
	str_free(&out);
	return true;
}

static void bad(const char *fmt, ...) MCP_PRINTF(1, 2);

static void bad(const char *fmt, ...)
{
	char    line[2048];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof line, fmt, ap);
	va_end(ap);
	fputs(pf_shown(line, line, sizeof line), stderr);
	exit(1);
}

/* The identifier whose description is `what`, in either table's shape. */
static const char *efi_id5(char ids[][5], char desc[][256], int n,
						   const char *what)
{
	for (int i = 0; i < n; i++)
		if (!strcmp(desc[i], what))
			return ids[i];
	return NULL;
}

static const char *efi_id128(char ids[][128], char desc[][256], int n,
							 const char *what)
{
	for (int i = 0; i < n; i++)
		if (!strcmp(desc[i], what))
			return ids[i];
	return NULL;
}

static void from_stick(const char *host, const char *target, bool off)
{
	char targetr[400];
	snprintf(targetr, sizeof targetr, "root@%s", host);
	{
		Str  o = { 0 }, e = { 0 };
		int  rc = -1;
		bool timed = false;
		static const char *noopts[1];
		ssh(targetr, "test -d /sys/firmware/efi", noopts, 0, 20.0, &o, &e,
			&rc, &timed);
		str_free(&o);
		str_free(&e);
		/* `test` says no with a 1; anything else is ssh's own failure, and
		 * no answer about the firmware. */
		if (rc != 0 && rc != 1)
			bad("%s does not answer as root, so nothing was done\n", host);
		if (rc == 1) {
			if (strcmp(target, "stick"))
				bad("%s boots by BIOS; its firmware has no next "
					"boot to set\n", host);
			char  cmd[128];
			Str   err = { 0 };
			int   r   = -1;
			bool  hung = false;
			snprintf(cmd, sizeof cmd, "sync; systemctl %s",
					 off ? "poweroff" : "reboot");
			going_down(targetr, cmd, NULL, 0, &err, &r, &hung);
			str_free(&err);
			return;
		}
	}
	if (listed("menu-hosts", host)) {
		char  cmd[256];
		Str   err  = { 0 };
		int   rc   = -1;
		bool  hung = false;
		snprintf(cmd, sizeof cmd,
				 "/usr/local/bin/boot-next %s && { sync; systemctl %s; }",
				 menu_entry(target), off ? "poweroff" : "reboot");
		printf("%s: next boot %s, by its menu\n", host, target);
		fflush(stdout);
		going_down(targetr, cmd, NULL, 0, &err, &rc, &hung);
		if (!hung && rc != 0 && rc != 255)
			bad("%s: the next boot or the restart failed: %s\n", host,
				err.p);
		str_free(&err);
		return;
	}
	char current[8];
	char ids[64][5], desc[64][256];
	int  n = 0;
	if (!efi_entries(host, current, sizeof current, ids, desc, &n, 64))
		bad("%s: efibootmgr was not read\n", host);
	if (!current[0] && n == 0)
		bad("%s: efibootmgr lists no entries -- a key started through "
			"OpenCore?\n", host);
	const char *cur_desc = NULL;
	for (int i = 0; i < n; i++)
		if (!strcmp(ids[i], current))
			cur_desc = desc[i];
	if (cur_desc)
		remember_stick(host, cur_desc);
	const char *nxt = NULL;
	if (!strcmp(target, "windows")) {
		nxt = efi_id5(ids, desc, n, "Windows Boot Manager");
		if (!nxt)
			bad("%s: no Windows Boot Manager entry\n", host);
	} else if (!strcmp(target, "macos")) {
		char entry[256];
		if (!macos_entry(host, entry, sizeof entry))
			bad("%s: no macOS stick; name its firmware entry in "
				"macos-entry-%s under the state directory\n", host, host);
		nxt = efi_id5(ids, desc, n, entry);
		if (!nxt)
			bad("%s: no firmware entry %s; is the macOS stick in?\n",
				host, entry);
	} else {
		nxt = current[0] ? current : NULL;
	}

	char cmd[400];
	snprintf(cmd, sizeof cmd, "sync; systemctl %s",
			 off ? "poweroff" : "reboot");
	if (nxt) {
		char full[600];
		snprintf(full, sizeof full, "efibootmgr -q -n %s && { %s; }", nxt,
				 cmd);
		printf("%s: next boot %s (Boot%s)\n", host, target, nxt);
		fflush(stdout);
		snprintf(cmd, sizeof cmd, "%.399s", full);
	}
	Str  err  = { 0 };
	int  rc   = -1;
	bool hung = false;
	going_down(targetr, cmd, NULL, 0, &err, &rc, &hung);
	if (nxt && !hung && rc != 0 && rc != 255)
		bad("%s: the next boot or the restart failed: %s\n", host, err.p);
	str_free(&err);
}

/* (identifier, description) of each block of `bcdedit /enum firmware`: the
 * field names are the display language's, so a block's identifier is its
 * first line after the dashes under its heading. */
static int firmware_apps(const char *text, char ids[][128],
						 char desc[][256], int max)
{
	int         n     = 0;
	bool        fresh = false;
	char        ident[128] = "";
	const char *p = text;
	while (p && *p) {
		const char *nl = strchr(p, '\n');
		const size_t l = nl ? (size_t)(nl - p) : strlen(p);
		char line[600];
		snprintf(line, sizeof line, "%.*s", (int)(l < 599 ? l : 599), p);
		char *s = line;
		while (*s == ' ' || *s == '\t')
			s++;
		size_t sl = strlen(s);
		while (sl && (s[sl - 1] == ' ' || s[sl - 1] == '\t' ||
					  s[sl - 1] == '\r'))
			s[--sl] = '\0';
		if (sl) {
			bool dashes = true;
			for (size_t k = 0; k < sl; k++)
				if (s[k] != '-')
					dashes = false;
			if (dashes) {
				fresh = true;
				p     = nl ? nl + 1 : p + l;
				continue;
			}
		}
		/* "name    value": the value is what follows the column's
		 * padding -- an entry's first line gives its identifier, the
		 * {guid} and not the word before it, and the description is the
		 * text without the padding ahead of it, which a name is matched
		 * against from its first character. */
		char *sp  = strchr(s, ' ');
		char *val = sp;
		while (val && (*val == ' ' || *val == '\t'))
			val++;
		if (fresh && sp) {
			snprintf(ident, sizeof ident, "%.127s", val);
			fresh = false;
		} else if (sp && !strncmp(s, "description ", 12) && ident[0] &&
				   n < max) {
			snprintf(ids[n], 128, "%s", ident);
			snprintf(desc[n], 256, "%s", val);
			n++;
		}
		p = nl ? nl + 1 : p + l;
	}
	return n;
}

/* The stick as Windows lists it, in order of preference: the names these
 * machines give the stick itself, then a firmware's generic USB entry. */
static const char *const USB_NAMES[] = { "UEFI:", "USB HDD", "EFI USB Device" };

static void from_windows(const char *host, const char *target)
{
	char cmd[600] = "shutdown /r /t 0";
	static const char *noopts[1];
	if (listed("menu-hosts", host)) {
		snprintf(cmd, sizeof cmd,
				 "C:\\fenestal\\boot-next.cmd %s && shutdown /r /t 0",
				 menu_entry(target));
		printf("%s: next boot %s, by its menu\n", host, target);
		fflush(stdout);
	} else if (!strcmp(target, "stick")) {
		Str out = { 0 }, err = { 0 };
		int rc = -1;
		bool timed = false;
		ssh(host, "bcdedit /enum firmware", noopts, 0, 60.0, &out, &err,
			&rc, &timed);
		str_free(&err);
		char ids[64][128], desc[64][256];
		const int n = firmware_apps(out.p ? out.p : "", ids, desc, 64);
		str_free(&out);
		char known[256] = "", mac[256] = "";
		(void)stick_entry(host, known, sizeof known);
		(void)macos_entry(host, mac, sizeof mac);
		const char *chosen = known[0] ? efi_id128(ids, desc, n, known) : NULL;
		if (!chosen)
			for (size_t u = 0;
				 u < sizeof USB_NAMES / sizeof USB_NAMES[0] && !chosen;
				 u++)
				for (int i = 0; i < n; i++)
					if (!strncmp(desc[i], USB_NAMES[u],
								 strlen(USB_NAMES[u])) &&
						(!mac[0] || strcmp(desc[i], mac))) {
						chosen = ids[i];
						break;
					}
		if (chosen) {
			snprintf(cmd, sizeof cmd,
					 "bcdedit /set {fwbootmgr} bootsequence %s && "
					 "shutdown /r /t 0", chosen);
			char shown[256];
			printf("%s: next boot stick (%s)\n", host,
				   pf_shown(chosen, shown, sizeof shown));
			fflush(stdout);
		} else {
			printf("%s: no USB firmware entry listed; a plain "
				   "restart, the firmware choosing\n", host);
			fflush(stdout);
		}
	} else if (!strcmp(target, "macos")) {
		char entry[256];
		if (!macos_entry(host, entry, sizeof entry))
			bad("%s: no macOS stick; name its firmware entry in "
				"macos-entry-%s under the state directory\n", host, host);
		Str out = { 0 }, err = { 0 };
		int rc = -1;
		bool timed = false;
		ssh(host, "bcdedit /enum firmware", noopts, 0, 60.0, &out, &err,
			&rc, &timed);
		str_free(&err);
		char ids[64][128], desc[64][256];
		const int n = firmware_apps(out.p ? out.p : "", ids, desc, 64);
		str_free(&out);
		const char *chosen = efi_id128(ids, desc, n, entry);
		if (!chosen)
			bad("%s: no firmware entry %s; is the macOS stick in?\n",
				host, entry);
		snprintf(cmd, sizeof cmd,
				 "bcdedit /set {fwbootmgr} bootsequence %s && "
				 "shutdown /r /t 0", chosen);
		char shown[256];
		printf("%s: next boot macos (%s)\n", host,
			   pf_shown(chosen, shown, sizeof shown));
		fflush(stdout);
	}
	Str  err  = { 0 };
	int  rc   = -1;
	bool hung = false;
	going_down(host, cmd, NULL, 0, &err, &rc, &hung);
	if (listed("menu-hosts", host) && !hung && rc != 0 && rc != 255)
		bad("%s: the next boot or the restart failed: %s\n", host, err.p);
	str_free(&err);
}

static void from_macos(const char *host, const char *target)
{
	const bool menu = listed("menu-hosts", host);
	if (!menu && strcmp(target, "stick"))
		bad("%s: macOS restarts to the key only\n", host);
	char cmd[256];
	snprintf(cmd, sizeof cmd, "%s%s%ssudo -n /sbin/shutdown -r now",
			 menu ? "sudo -n /usr/local/bin/boot-next " : "",
			 menu ? menu_entry(target) : "", menu ? " && " : "");
	char mac[600];
	const char *opts[2] = { mac_opts(host, mac) };
	Str  err  = { 0 };
	int  rc   = -1;
	bool hung = false;
	going_down(host, cmd, opts, 1, &err, &rc, &hung);
	if (!hung && strstr(err.p ? err.p : "", "password"))
		bad("%s: sudo asks for a password; the account wants a NOPASSWD "
			"line for /sbin/shutdown in /etc/sudoers.d\n", host);
	else if (menu && !hung && rc != 0 && rc != 255)
		bad("%s: the next boot or the restart failed: %s\n", host, err.p);
	str_free(&err);
	printf("%s: restart from macos\n", host);
	fflush(stdout);
}

static bool is_up(const char *w)
{
	for (size_t i = 0; i < sizeof UP / sizeof UP[0]; i++)
		if (!strcmp(w, UP[i]))
			return true;
	for (size_t i = 0; i < sizeof UP_ONLY / sizeof UP_ONLY[0]; i++)
		if (!strcmp(w, UP_ONLY[i]))
			return true;
	return false;
}

/* Wait for `host` to leave `start` and come up again: gone is off, or the
 * other system already. */
static const char *wait_for(const char *host, const char *start)
{
	const double t0 = mono();
	const char  *now = where(host);
	while (!strcmp(now, start) || !strcmp(now, "unknown")) {
		if (mono() - t0 > DOWN_TIMEOUT)
			bad("%s did not go down\n", host);
		nap(3);
		now = where(host);
	}
	for (;;) {
		if (is_up(now)) {
			printf("%s: %s, after %.0f s\n", host, now, mono() - t0);
			fflush(stdout);
			return now;
		}
		if (mono() - t0 > UP_TIMEOUT)
			bad("%s did not come back in %.0f s\n", host, UP_TIMEOUT);
		nap(5);
		now = where(host);
	}
}

static void wait_off(const char *host)
{
	const double t0 = mono();
	while (strcmp(where(host), "off")) {
		if (mono() - t0 > DOWN_TIMEOUT)
			bad("%s did not power off\n", host);
		nap(3);
	}
	printf("%s: off, after %.0f s\n", host, mono() - t0);
	fflush(stdout);
}

/* The Mac's desktop user, whose login restarts the idle clock: ssh answers
 * before the desktop's own login, and /dev/console's owner is the login
 * screen's root until it. */
static void desktop_login(const char *host)
{
	const double t0 = mono();
	for (;;) {
		char mac[600], said[64] = "";
		const char *opts[2] = { mac_opts(host, mac) };
		Str  o = { 0 }, e = { 0 };
		int  rc = -1;
		bool timed = false;
		ssh(host, "stat -f %Su /dev/console", opts, 1, 10.0, &o, &e, &rc,
			&timed);
		str_free(&e);
		if (rc == 0)
			trimmed(o.p, said, sizeof said);
		str_free(&o);
		if (rc == 0 && said[0] && strcmp(said, "root"))
			return;
		if (mono() - t0 > LOGIN_TIMEOUT) {
			printf("%s: no desktop login after %.0f s; a round will "
				   "say why\n", host, LOGIN_TIMEOUT);
			fflush(stdout);
			return;
		}
		nap(5);
	}
}

/* Seconds since the Mac's last HID input, IOHIDSystem's own clock, or -1
 * where the machine will not say. */
static double mac_idle(const char *host)
{
	char mac[600];
	const char *opts[2] = { mac_opts(host, mac) };
	Str  o = { 0 }, e = { 0 };
	int  rc = -1;
	bool timed = false;
	ssh(host, "ioreg -c IOHIDSystem -r -d 1", opts, 1, 10.0, &o, &e, &rc,
		&timed);
	str_free(&e);
	double idle = -1.0;
	if (rc == 0) {
		const char *p = o.p ? o.p : "";
		while (p && *p) {
			const char *nl = strchr(p, '\n');
			const size_t l = nl ? (size_t)(nl - p) : strlen(p);
			if (l > 0) {
				char line[512];
				snprintf(line, sizeof line, "%.*s",
						 (int)(l < 511 ? l : 511), p);
				char *eq = strstr(line, "HIDIdleTime");
				if (eq && strchr(eq, '=')) {
					char *val = strrchr(eq, '=') + 1;
					char *end = NULL;
					const long long v = strtoll(val, &end, 10);
					if (end != val)
						idle = (double)v / 1e9;
					break;
				}
			}
			p = nl ? nl + 1 : p + l;
		}
	}
	str_free(&o);
	return idle;
}

static void mac_settle(const char *host, double wait)
{
	desktop_login(host);
	const double t0 = mono();
	for (;;) {
		const double idle = mac_idle(host);
		if (idle < 0) {
			printf("%s: no idle time from ioreg; waiting %.0f s\n", host,
				   wait);
			fflush(stdout);
			nap(wait);
			return;
		}
		if (idle >= wait)
			return;
		if (mono() - t0 > wait + LOGIN_TIMEOUT) {
			printf("%s: the idle clock still stands at %.0f s\n", host,
				   idle);
			fflush(stdout);
			return;
		}
		nap(5);
	}
}

/* Wait out the window in which a round takes a logon's input for a
 * hand's: the logon this tool started is nobody's. */
static void settle(const char *host, const char *target)
{
	const char *var    = NULL;
	double      dflt   = 120.0;
	bool        is_mac = false;
	if (!strcmp(target, "windows")) {
		var = "FNL_DRIVE_NATIVE_BUSY";
	} else if (!strcmp(target, "macos")) {
		var    = "FNL_DRIVE_MAC_BUSY";
		is_mac = true;
	} else {
		return;
	}
	double wait = dflt;
	const char *v = getenv(var);
	if (v && *v) {
		char *end = NULL;
		const double got = strtod(v, &end);
		if (end != v)
			wait = got;
	}
	if (wait <= 0)
		return;
	if (is_mac) {
		printf("%s: waiting for the desktop login, then %.0f s of idle\n",
			   host, wait);
		fflush(stdout);
		mac_settle(host, wait);
		return;
	}
	printf("%s: waiting %.0f s for the logon's input to age\n", host, wait);
	fflush(stdout);
	nap(wait);
}

static int wol_macs(const char *host, char macs[][32], int max)
{
	char dir[900], path[1000];
	state_dir(dir, sizeof dir);
	snprintf(path, sizeof path, "%s/wol-hosts", dir);
	FILE *f = fopen(path, "r");
	if (!f)
		return 0;
	char line[512];
	int  n = 0;
	while (fgets(line, sizeof line, f)) {
		char *words[16];
		int   nw = 0;
		char *p  = line;
		while (*p && nw < 16) {
			while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
				p++;
			if (!*p)
				break;
			words[nw++] = p;
			while (*p && *p != ' ' && *p != '\t' && *p != '\n' &&
				   *p != '\r')
				p++;
			if (*p)
				*p++ = '\0';
		}
		if (nw >= 1 && !strcmp(words[0], host)) {
			n = 0;
			for (int i = 1; i < nw && n < max; i++)
				snprintf(macs[n++], 32, "%s", words[i]);
		}
	}
	fclose(f);
	return n;
}

static void magic(char macs[][32], int n)
{
	const int s = socket(AF_INET, SOCK_DGRAM, 0);
	if (s < 0)
		return;
	int one = 1;
	setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
	struct sockaddr_in to;
	memset(&to, 0, sizeof to);
	to.sin_family      = AF_INET;
	to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
	to.sin_port        = htons(9);
	for (int i = 0; i < n; i++) {
		unsigned char packet[6 + 16 * 6];
		memset(packet, 0xff, 6);
		unsigned char bytes[6] = { 0 };
		int           nb = 0;
		const char   *p  = macs[i];
		while (*p && nb < 6) {
			char hex[3] = "";
			int  k      = 0;
			while (*p && *p != ':' && k < 2)
				hex[k++] = *p++;
			if (*p == ':')
				p++;
			if (!k)
				break;
			bytes[nb++] = (unsigned char)strtoul(hex, NULL, 16);
		}
		for (int r = 0; r < 16; r++)
			memcpy(packet + 6 + r * 6, bytes, 6);
		/* Code scanning reads the state directory's path as exposure
		 * because it comes from the environment; the payload is the
		 * MACs `learn` recorded, and a wake packet broadcast is the
		 * point, so the alert is dismissed rather than answered. */
		for (int r = 0; r < 3; r++)
			sendto(s, packet, sizeof packet, 0,
				   (struct sockaddr *)&to, sizeof to);
	}
	close(s);
}

static const char *wake(const char *host, bool wait)
{
	char macs[16][32];
	const int n = wol_macs(host, macs, 16);
	if (!n)
		bad("%s: no MAC known; `learn` it while it is up\n", host);
	magic(macs, n);
	printf("%s: magic packet to", host);
	for (int i = 0; i < n; i++)
		printf(" %s", macs[i]);
	printf("\n");
	fflush(stdout);
	if (!wait)
		return NULL;
	const double t0 = mono();
	double       sent = t0;
	while (mono() - t0 < UP_TIMEOUT) {
		const char *now = where(host);
		if (is_up(now)) {
			printf("%s: %s, after %.0f s\n", host, now, mono() - t0);
			fflush(stdout);
			return now;
		}
		/* Still off: the packet may have come before the port was
		 * armed. */
		if (!strcmp(now, "off") && mono() - sent > WAKE_AGAIN) {
			magic(macs, n);
			sent = mono();
		}
		nap(5);
	}
	bad("%s did not wake in %.0f s\n", host, UP_TIMEOUT);
	return NULL;
}

static void boot(const char *host, const char *target, int cold)
{
	const char *now = where(host);
	if (!is_up(now))
		bad("%s is %s; wake it first\n", host, now);
	if (!strcmp(now, "freebsd"))
		bad("%s runs FreeBSD alone; there is nothing to boot it into\n",
			host);
	if (cold < 0)
		cold = listed("cold-hosts", host) ? 1 : 0;
	cold = cold && strcmp(target, "stick");
	if ((!strcmp(now, "macos") && !strcmp(target, "windows") &&
		 !listed("menu-hosts", host)) ||
		(cold && strcmp(now, "stick"))) {
		boot(host, "stick", 0);
		now = "stick";
	}
	const char *came = NULL;
	if (cold) {
		char macs[16][32];
		if (!wol_macs(host, macs, 16))
			bad("%s: no MAC known to wake it by; `learn` it while it "
				"is up, or boot it --warm\n", host);
		from_stick(host, target, true);
		wait_off(host);
		nap(COLD_SETTLE);
		came = wake(host, true);
	} else {
		if (!strcmp(now, "stick"))
			from_stick(host, target, false);
		else if (!strcmp(now, "windows"))
			from_windows(host, target);
		else
			from_macos(host, target);
		came = wait_for(host, now);
	}
	if (!came || strcmp(came, target))
		bad("%s came up in %s, not %s\n", host, came ? came : "?", target);
	settle(host, target);
}

/* Enumerate the wired ports with Wake-on-LAN and write them down, dropping
 * the host's line first: `learn` again is the newest answer. A port that
 * can wake on a magic packet but is not set to is still written down, with
 * a warning: setting it is the machine's own configuration (ethtool's
 * `wol g` on Linux, `wol_magic` in rc.conf's ifconfig line on FreeBSD), and
 * a wake that never comes is otherwise silent. */
static void learn(const char *host)
{
	char target[400];
	snprintf(target, sizeof target, "root@%s", host);
	/* One line a port: name, address, `on` or `off`. FreeBSD's
	 * capabilities= is what the driver can do and options= what it does. */
	static const char script[] =
		"if [ \"$(uname -s)\" = FreeBSD ]; then "
		"for n in $(ifconfig -l ether); do "
		"c=$(ifconfig -m \"$n\"); "
		"echo \"$c\" | grep -q 'capabilities=.*WOL_MAGIC' || continue; "
		"w=off; echo \"$c\" | grep -q 'options=.*WOL_MAGIC' && w=on; "
		"echo \"$n $(echo \"$c\" | awk '$1 == \"ether\" { print $2; exit }') "
		"$w\"; "
		"done; "
		"else "
		"for i in /sys/class/net/en*; do "
		"n=${i##*/}; "
		"t=$(ethtool \"$n\" 2>/dev/null); "
		"echo \"$t\" | grep -q 'Supports Wake-on:.*g' || continue; "
		"w=off; echo \"$t\" | grep -Eq '^[[:space:]]+Wake-on:.*g' && w=on; "
		"echo \"$n $(cat $i/address) $w\"; "
		"done; "
		"fi";
	static const char *noopts[1];
	Str  o = { 0 }, e = { 0 };
	int  rc = -1;
	bool timed = false;
	ssh(target, script, noopts, 0, 60.0, &o, &e, &rc, &timed);
	str_free(&e);
	char macs[16][32];
	int  n = 0;
	for (char *line = o.p ? o.p : (char *)""; *line && n < 16;) {
		char *end = strchr(line, '\n');
		if (end)
			*end = '\0';
		char port[64], addr[32], armed[8];
		if (sscanf(line, "%63s %31s %7s", port, addr, armed) == 3) {
			snprintf(macs[n++], 32, "%s", addr);
			if (strcmp(armed, "on"))
				fprintf(stderr,
						"%s: %s (%s) can wake on a magic packet but is "
						"not set to\n",
						host, port, addr);
		}
		if (!end)
			break;
		line = end + 1;
	}
	str_free(&o);
	if (!n)
		bad("%s: no wired port with Wake-on-LAN\n", host);
	/* The file's other lines kept, the host's replaced. */
	char dir[900], path[1000];
	state_dir(dir, sizeof dir);
	mkdir_p(dir);
	snprintf(path, sizeof path, "%s/wol-hosts", dir);
	Str kept = { 0 };
	FILE *f  = fopen(path, "r");
	if (f) {
		char line[512];
		while (fgets(line, sizeof line, f)) {
			char first[128];
			if (sscanf(line, "%127s", first) == 1 &&
				!strcmp(first, host))
				continue;
			str_adds(&kept, line);
		}
		fclose(f);
	}
	str_addf(&kept, "%s", host);
	for (int i = 0; i < n; i++)
		str_addf(&kept, " %s", macs[i]);
	str_adds(&kept, "\n");
	f = fopen(path, "w");
	if (!f) {
		str_free(&kept);
		bad("%s: cannot write %s\n", host, path);
	}
	fwrite(kept.p, 1, kept.n, f);
	fclose(f);
	printf("%s:", host);
	for (int i = 0; i < n; i++)
		printf(" %s", macs[i]);
	printf("\n");
	str_free(&kept);
}

static void usage(void)
{
	fprintf(stderr,
			"Which system a laptop boots, a reboot into it, and waking one\n"
			"that is off.\n"
			"\n"
			"    power where <host>\n"
			"    power boot <host> stick|windows|macos [--cold|--warm]\n"
			"    power learn <host>\n"
			"    power wake <host> [--no-wait]\n");
	exit(2);
}

int main(int argc, char **argv)
{
	if (argc < 3)
		usage();
	const char *cmd  = argv[1];
	const char *host = argv[2];
	if (!strcmp(cmd, "where")) {
		printf("%s\n", where(host));
		return 0;
	}
	if (!strcmp(cmd, "boot")) {
		if (argc < 4)
			usage();
		int cold = -1;
		for (int i = 4; i < argc; i++) {
			if (!strcmp(argv[i], "--cold"))
				cold = 1;
			else if (!strcmp(argv[i], "--warm"))
				cold = 0;
			else
				usage();
		}
		int ok = 0;
		for (size_t i = 0; i < sizeof UP / sizeof UP[0]; i++)
			if (!strcmp(argv[3], UP[i]))
				ok = 1;
		if (!ok)
			usage();
		boot(host, argv[3], cold);
		return 0;
	}
	if (!strcmp(cmd, "learn")) {
		learn(host);
		return 0;
	}
	if (!strcmp(cmd, "wake")) {
		bool wait = true;
		for (int i = 3; i < argc; i++) {
			if (!strcmp(argv[i], "--no-wait"))
				wait = false;
			else
				usage();
		}
		(void)wake(host, wait);
		return 0;
	}
	usage();
	return 2;
}
