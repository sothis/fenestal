/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Suspend the laptop, have it wake itself, and watch it come back --
 * native_nap.py in C.
 *
 *     native-nap [--testbed [<exe>] [--gpu <name>]] <nap.exe> <seconds>
 *                [<hold>]
 *
 * nap.c, started on the desktop by the agent there and not over ssh: a
 * program ssh starts is in the services session, where a request to keep
 * the display on is accepted and ignored, and a window across a suspend
 * wants a display to present to. The agent leaves it running (spawn),
 * because the link is gone as soon as the machine sleeps; its log is read
 * back over plain ssh, a connection a time, until it says it is done. The
 * laptop is the first FNL_DRIVE_NATIVE names, or else the first
 * native-hosts line.
 *
 * Refused unless wake timers are allowed on what the machine is running
 * on: suspended without them it stays asleep until a hand wakes it. Once
 * the hold is said to have begun, `powercfg /requests` is asked whether it
 * names nap.exe under SYSTEM and under DISPLAY, and the run says which it
 * does not.
 *
 * --testbed has a window drawing across the suspend: fenestal-testbed, the
 * release cross build's unless another is named, started the same way with
 * --frame-times, so that its log has a line a second while it presents. It
 * draws with the renderer the library chooses, Direct3D 12 where it can:
 * the agent's spawn hands a program no environment to name one in. Its
 * lines are read back beside nap's -- the frame lines counted, anything
 * else in full -- for twenty seconds past the wake; then the agent is
 * asked whether the window is still there, the laptop's screens are
 * captured into build/drive/, and the testbed is stopped. --gpu puts it on
 * that device, by a part of its name as the testbed's own --gpu= takes
 * one: --gpu intel.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "agent.h"
#include "mcp_client.h"

/* Which source the machine is on, and the wake-timer index for it. The
 * setting's two values are matched by their form and not by their words,
 * which are the display language's. */
static const char WAKE[] =
	"$b = Get-CimInstance Win32_Battery\n"
	"$k = 0; $src = 'mains'\n"
	"if ($b -and $b.BatteryStatus -eq 1) { $k = 1; $src = 'battery' }\n"
	"$i = @(powercfg /query SCHEME_CURRENT SUB_SLEEP RTCWAKE |\n"
	"       Select-String ': 0x([0-9a-fA-F]+)\\s*$' |\n"
	"       ForEach-Object { [Convert]::ToInt32($_.Matches[0].Groups[1]."
	"Value, 16) })\n"
	"$src + ' ' + $i[$k]\n";
/* The lines after which nap.c has nothing more to say. */
static const char *const DONE[] = {
	"released",         "no timer", "this machine will not",
	"would not suspend", "could not hold",
};
static const double POLL   = 5.0;
static const double LINGER = 20.0;

static double mono(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void nap_s(double s)
{
	struct timespec ts;
	ts.tv_sec  = (time_t)s;
	ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
	nanosleep(&ts, NULL);
}

static void say(const char *fmt, ...) MCP_PRINTF(1, 2);

static void say(const char *fmt, ...)
{
	char    line[2000];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof line, fmt, ap);
	va_end(ap);
	char     when[32];
	const time_t now = time(NULL);
	struct tm    tm;
	localtime_r(&now, &tm);
	strftime(when, sizeof when, "%H:%M:%S", &tm);
	printf("%s %s\n", when, line);
	fflush(stdout);
}

static void shq(char *out, size_t n, const char *s)
{
	size_t at = 0;
	if (at + 1 < n)
		out[at++] = '\'';
	for (; *s && at + 5 < n; s++) {
		if (*s == '\'') {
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

/* A command's output lines over plain ssh -- a connection a time, because
 * the held one is the agent's and the machine may not be there: ssh's own
 * failure, which is 255, is not the command's. False where it was not
 * reached. */
static bool ssh_text(const char *host, const char *command, Str *out)
{
	char q[6000], run[6400];
	shq(q, sizeof q, command);
	snprintf(run, sizeof run,
			 "ssh -o BatchMode=yes -o ConnectTimeout=5 %.200s %.6000s",
			 host, q);
	out->p = NULL;
	out->n = out->cap = 0;
	int rc            = -1;
	if (!sh_run(run, out, &rc))
		return false;
	return rc != 255;
}

/* PowerShell's encoded script line: UTF-16LE, base64 -- nothing left for
 * cmd.exe to quote. */
static void ps_encoded(const char *script, char *out, size_t n)
{
	static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
							"abcdefghijklmnopqrstuvwxyz0123456789+/";
	char   utf[8192];
	size_t at = 0;
	/* PowerShell's own quieting first, as native_driver.powershell()
	 * sends it. */
	const char *parts[2] = { "$ProgressPreference='SilentlyContinue';",
							 script };
	for (int k = 0; k < 2; k++)
		for (const char *p = parts[k]; *p && at + 2 < sizeof utf; p++) {
			utf[at++] = *p;
			utf[at++] = '\0';
		}
	size_t o = 0;
	for (size_t i = 0; i < at && o + 5 < n; i += 3) {
		const unsigned a = (unsigned char)utf[i];
		const unsigned b = i + 1 < at ? (unsigned char)utf[i + 1] : 0;
		const unsigned c = i + 2 < at ? (unsigned char)utf[i + 2] : 0;
		const unsigned v = a << 16 | b << 8 | c;
		out[o++]         = T[(v >> 18) & 63];
		out[o++]         = T[(v >> 12) & 63];
		out[o++]         = i + 1 < at ? T[(v >> 6) & 63] : '=';
		out[o++]         = i + 2 < at ? T[v & 63] : '=';
	}
	out[o] = '\0';
}

/* The lines of `text`, cut where '\n' is and stripped of their ends' white
 * space, in place: `lines` points into it. Returns how many. */
static int lines_of(char *text, char **lines, int max)
{
	int   n = 0;
	char *p = text;
	while (*p && n < max) {
		while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
			p++;
		if (!*p)
			break;
		lines[n++] = p;
		while (*p && *p != '\n')
			p++;
		if (*p)
			*p++ = '\0';
		size_t l = strlen(lines[n - 1]);
		while (l && (lines[n - 1][l - 1] == '\r' || lines[n - 1][l - 1] == ' '))
			lines[n - 1][--l] = '\0';
	}
	return n;
}

/* A log on the laptop, read again from the start each time and said from
 * where it was left. A log with a name has its frame lines counted and its
 * others prefixed with the name; one without says every line. */
typedef struct {
	const char *host;
	const char *path;
	const char *name; /* NULL for a log said in full */
	int         seen;
	Str         text; /* the last read, which the caller's lines point
						 into; freed by the next one */
} Tail;

static bool tail_read(Tail *t, char **lines, int max, int *nlines)
{
	char cmd[1400];
	snprintf(cmd, sizeof cmd, "type \"%s\"", t->path);
	Str out = { 0 };
	if (!ssh_text(t->host, cmd, &out)) {
		str_free(&out);
		*nlines = 0;
		return false;
	}
	str_free(&t->text);
	t->text = out;
	char empty[1] = "";
	*nlines       = lines_of(t->text.p ? t->text.p : empty, lines, max);
	return true;
}

/* The sections of `powercfg /requests` that name nap.exe: 1 SYSTEM, 2
 * DISPLAY, or 0 where the machine is not reached (out NULL). */
static bool held_sections(const char *host, int *found)
{
	char cmd[80];
	snprintf(cmd, sizeof cmd, "powercfg /requests");
	Str out = { 0 };
	if (!ssh_text(host, cmd, &out)) {
		str_free(&out);
		return false;
	}
	*found = 0;
	/* The indentation is what says a section from its entries, so the
	 * lines are read as they are and not cut of their spaces. */
	int sec = 0; /* 1 SYSTEM, 2 DISPLAY, 0 none */
	const char *p = out.p ? out.p : "";
	while (*p) {
		const char *nl = strchr(p, '\n');
		const size_t l = nl ? (size_t)(nl - p) : strlen(p);
		char         ln[600];
		size_t       ln_n = l < sizeof ln - 1 ? l : sizeof ln - 1;
		memcpy(ln, p, ln_n);
		ln[ln_n] = '\0';
		while (ln_n && (ln[ln_n - 1] == '\r' || ln[ln_n - 1] == ' '))
			ln[--ln_n] = '\0';
		if (ln_n && ln[0] != ' ' && ln[0] != '\t' && ln[ln_n - 1] == ':') {
			sec = !strncmp(ln, "SYSTEM", 6)    ? 1
				  : !strncmp(ln, "DISPLAY", 7) ? 2
											   : 0;
		} else if (sec) {
			char lower[600];
			size_t ll = strlen(ln);
			for (size_t k = 0; k < ll; k++)
				lower[k] = ln[k] >= 'A' && ln[k] <= 'Z' ? ln[k] + 32
														 : ln[k];
			lower[ll] = '\0';
			if (strstr(lower, "nap.exe"))
				*found |= sec;
		}
		p = nl ? nl + 1 : p + l;
	}
	str_free(&out);
	return true;
}

/* After the wake: whether the window is there, and the screens. The agent
 * is one that keeps what is running (agent_windows() kills a testbed as it
 * connects), and where the window is gone the log's last line says what the
 * testbed itself was doing. */
static void look(const char *host, const char *image, const char *root,
				 const char *tb_log)
{
	/* The last input there is nap's, not a hand's. */
	setenv("FNL_DRIVE_NATIVE_BUSY", "0", 1);
	char script[1200], why[400] = "";
	snprintf(script, sizeof script, "%s/tools/drive/windows_agent.ps1", root);
	Agent *a = agent_windows_keep(host, script, why, sizeof why);
	if (!a) {
		say("the agent is not reached: %s", why);
		return;
	}
	long pid = 0;
	const bool there = agent_find(a, image, "Fenestal", 5.0, &pid);
	say("the window is %s", there ? "there" : "gone");
	if (!there && tb_log && *tb_log) {
		char cmd[1400];
		snprintf(cmd, sizeof cmd, "type \"%s\"", tb_log);
		Str out = { 0 };
		if (ssh_text(host, cmd, &out)) {
			char  *lines[1024];
			char   empty[1] = "";
			const int n =
				lines_of(out.p ? out.p : empty, lines, 1024);
			if (n > 0)
				say("  and its log ends: %s", lines[n - 1]);
		}
		str_free(&out);
	}
	/* The scales, as the agent writes them: every monitor together. */
	char remote[600], local_bmp[1200], local_png[1200], dir[1100];
	snprintf(remote, sizeof remote, "C:\\fenestal\\drive\\nap-testbed.bmp");
	snprintf(dir, sizeof dir, "%s/build/drive", root);
	mkdir(dir, S_IRWXU);
	snprintf(local_bmp, sizeof local_bmp, "%s/nap-testbed.bmp", dir);
	snprintf(local_png, sizeof local_png, "%s/nap-testbed.png", dir);
	if (agent_shot(a, remote, local_bmp)) {
		char conv[2600];
		snprintf(conv, sizeof conv,
				 "convert '%.1200s' '%.1200s' 2>/dev/null", local_bmp,
				 local_png);
		if (system(conv) != 0 || access(local_png, R_OK) != 0)
			say("no screenshot: ImageMagick did not convert it");
		else
			say("the screens: %s", local_png);
	} else {
		say("no screenshot: the agent's shot did not come back");
	}
	char *names[] = { (char *)image };
	(void)agent_kill(a, names, 1);
	agent_close(a);
}

/* Whether `line` starts with one of DONE. */
static bool is_done(const char *line, bool no_hold)
{
	for (size_t i = 0; i < sizeof DONE / sizeof DONE[0]; i++)
		if (!strncmp(line, DONE[i], strlen(DONE[i])))
			return true;
	if (no_hold)
		return !strncmp(line, "input sent", 10) ||
			   !strncmp(line, "no input sent", 13);
	return false;
}

/* The log's name for a program there: its file's, without the extension. */
static void image_of(const char *exe, char *out, size_t n)
{
	const char *base = strrchr(exe, '/');
	base             = base ? base + 1 : exe;
	snprintf(out, n, "%s", base);
	char *dot = strrchr(out, '.');
	if (dot)
		*dot = '\0';
}

int main(int argc, char **argv)
{
	const char *testbed = NULL;
	const char *gpu     = NULL;
	int         i       = 1;
	while (i < argc && (!strcmp(argv[i], "--testbed") ||
						!strcmp(argv[i], "--gpu"))) {
		if (!strcmp(argv[i], "--gpu") && i + 1 < argc) {
			gpu = argv[i + 1];
			i += 2;
			continue;
		}
		i++;
		testbed = "DEFAULT";
		if (i < argc && strstr(argv[i], ".exe") &&
			i + 1 < argc && strstr(argv[i + 1], ".exe")) {
			testbed = argv[i];
			i++;
		}
	}
	if (argc - i < 2) {
		fprintf(stderr,
				"Suspend the laptop, have it wake itself, and watch it come\n"
				"back.\n"
				"\n"
				"    native-nap [--testbed [<exe>] [--gpu <name>]] <nap.exe>\n"
				"               <seconds> [<hold>]\n");
		return 1;
	}
	char nap_exe[1100];
	snprintf(nap_exe, sizeof nap_exe, "%s", argv[i]);
	const double seconds = atof(argv[i + 1]);
	const double hold    = argc - i > 2 ? atof(argv[i + 2]) : 600.0;

	char root[1024] = "";
	{
		char self[1024];
		const ssize_t l = readlink("/proc/self/exe", self, sizeof self - 1);
		if (l > 0) {
			self[l]     = '\0';
			char *slash = strrchr(self, '/');
			for (int k = 0; k < 4 && slash; k++) {
				*slash = '\0';
				slash  = strrchr(self, '/');
			}
			snprintf(root, sizeof root, "%s", self);
		}
	}
	char testbed_exe[1200] = "";
	if (testbed) {
		if (!strcmp(testbed, "DEFAULT"))
			snprintf(testbed_exe, sizeof testbed_exe,
					 "%s/build/win64/release/fenestal-testbed.exe", root);
		else
			snprintf(testbed_exe, sizeof testbed_exe, "%s", testbed);
		if (access(testbed_exe, R_OK) != 0) {
			fprintf(stderr, "no %s to run -- ./build.sh win64\n",
					testbed_exe);
			return 1;
		}
	}
	char host[200];
	if (!agent_first(host, sizeof host)) {
		fprintf(stderr, "no laptop is named: FNL_DRIVE_NATIVE, or "
						"a line in native-hosts\n");
		return 1;
	}
	char image[300] = "";
	image_of(testbed ? testbed_exe : "", image, sizeof image);

	char script[1200], why[400] = "";
	snprintf(script, sizeof script, "%s/tools/drive/windows_agent.ps1", root);
	Agent *desk = agent_windows(host, script, why, sizeof why);
	if (!desk) {
		fprintf(stderr, "%s\n", why);
		return 1;
	}
	/* The waking is a timer the machine's power settings allow, or it
	 * stays asleep until a hand wakes it. */
	char enc[12000];
	ps_encoded(WAKE, enc, sizeof enc);
	char pscmd[13000];
	snprintf(pscmd, sizeof pscmd,
			 "powershell -NoProfile -EncodedCommand %s", enc);
	Str  wake = { 0 };
	int  wrc  = -1;
	(void)agent_ssh(desk, pscmd, &wake, &wrc);
	char src[64] = "?", index[32] = "0";
	{
		char *lines[32];
		char  empty[1] = "";
		int   n        = lines_of(wake.p ? wake.p : empty, lines, 32);
		if (n > 0)
			sscanf(lines[n - 1], "%63s %31s", src, index);
	}
	str_free(&wake);
	if (strcmp(index, "1")) {
		fprintf(stderr,
				"wake timers are not allowed on %s on %s: nothing would "
				"wake it -- powercfg /set%svalueindex SCHEME_CURRENT "
				"SUB_SLEEP RTCWAKE 1, then /setactive SCHEME_CURRENT\n",
				src, host, !strcmp(src, "mains") ? "ac" : "dc");
		agent_close(desk);
		return 1;
	}

	char tb_log[600] = "";
	if (testbed) {
		char *names[] = { (char *)"fenestal-testbed", (char *)"fenestal-dev" };
		(void)agent_kill(desk, names, 2);
		char there[600];
		if (!agent_install(desk, testbed_exe, there, sizeof there)) {
			fprintf(stderr, "could not copy %s to %s\n", testbed_exe, host);
			agent_close(desk);
			return 1;
		}
		char tbargs[400];
		if (gpu)
			snprintf(tbargs, sizeof tbargs, "--frame-times --gpu=%s", gpu);
		else
			snprintf(tbargs, sizeof tbargs, "--frame-times");
		snprintf(tb_log, sizeof tb_log, "C:\\fenestal\\drive\\%s.log",
				 image);
		long pid = 0;
		if (!agent_spawn(desk, there, tbargs, tb_log, &pid)) {
			fprintf(stderr, "the agent did not start %s on %s\n", image,
					host);
			agent_close(desk);
			return 1;
		}
		long wpid = 0;
		/* A minute: a freshly copied binary's first launch waits on the
		 * machine's own scan of it, which after a boot has been seen to
		 * take 20 s more than the copy. */
		if (!agent_find(desk, image, "Fenestal", 60.0, &wpid)) {
			char *kill_names[] = { image };
			(void)agent_kill(desk, kill_names, 1);
			fprintf(stderr, "%s opened no window on %s\n", image, host);
			agent_close(desk);
			return 1;
		}
		say("%s is drawing on %s; its log is %s", image, host, tb_log);
	}

	/* nap, left to itself: its seconds, then its hold, across the sleep.
	 * An earlier run's nap holds the machine awake and its own image
	 * open, which the copy below would not overwrite. */
	char there[600];
	{
		char *stale[] = { (char *)"nap" };
		(void)agent_kill(desk, stale, 1);
	}
	if (!agent_install(desk, nap_exe, there, sizeof there)) {
		fprintf(stderr, "could not copy %s to %s\n", nap_exe, host);
		agent_close(desk);
		return 1;
	}
	char nap_log[600];
	{
		char image_nap[300];
		image_of(nap_exe, image_nap, sizeof image_nap);
		snprintf(nap_log, sizeof nap_log, "C:\\fenestal\\drive\\%s.log",
				 image_nap);
	}
	{
		char napargs[128];
		snprintf(napargs, sizeof napargs, "%g %g", seconds, hold);
		long pid = 0;
		if (!agent_spawn(desk, there, napargs, nap_log, &pid)) {
			fprintf(stderr, "the agent did not start nap on %s\n", host);
			agent_close(desk);
			return 1;
		}
	}
	agent_close(desk);
	say("nap started on the desktop of %s, on %s; the log is %s", host,
		src, nap_log);

	const double end   = mono() + seconds + hold + 300.0;
	double       over  = 0;
	bool         over_set = false;
	bool         reached  = true;
	bool         checked  = false;
	Tail         nap_tail = { host, nap_log, NULL, 0, { 0 } };
	Tail         tb_tail  = { host, tb_log, "testbed", 0, { 0 } };
	while (mono() < end && (!over_set || mono() < over)) {
		char *lines[1024];
		int   n = 0;
		if (!tail_read(&nap_tail, lines, 1024, &n)) {
			if (reached)
				say("not reached");
			reached = false;
			nap_s(POLL);
			continue;
		}
		if (!reached)
			say("reached again");
		reached = true;
		/* nap's own lines, new ones alone. */
		for (int k = nap_tail.seen; k < n; k++)
			say("%s", lines[k]);
		nap_tail.seen = n;
		if (testbed) {
			char *tlines[1024];
			int   tn = 0;
			if (tail_read(&tb_tail, tlines, 1024, &tn)) {
				int frames = 0;
				const char *last = NULL;
				for (int k = tb_tail.seen; k < tn; k++) {
					const char *ln = tlines[k];
					const bool frame =
						strstr(ln, " frame ") || !strncmp(ln, "frame ", 6);
					if (frame) {
						frames++;
						last = ln;
					} else {
						say("%s: %s", tb_tail.name, ln);
					}
				}
				tb_tail.seen = tn;
				if (frames && last) {
					char fps[64] = "";
					const char *cut = strstr(last, " fps");
					if (cut) {
						char head[800];
						snprintf(head, sizeof head, "%.*s",
								 (int)(cut - last), last);
						char *sp = strrchr(head, ' ');
						snprintf(fps, sizeof fps, "%.60s", sp ? sp + 1 : head);
					}
					say("%s: %d frame lines, the last at %s fps",
						tb_tail.name, frames, fps);
				}
			}
		}
		if (!checked) {
			for (int k = 0; k < n; k++)
				if (!strncmp(lines[k], "holding", 7)) {
					checked = true;
					int found = 0;
					if (!held_sections(host, &found)) {
						say("powercfg /requests: not reached");
					} else if ((found & 3) != 3) {
						char miss[32] = "";
						if (!(found & 2))
							strcat(miss, "DISPLAY");
						if (!(found & 1)) {
							if (miss[0])
								strcat(miss, ", ");
							strcat(miss, "SYSTEM");
						}
						say("not held: %s", miss);
					} else {
						say("held: DISPLAY, SYSTEM");
					}
					break;
				}
		}
		if (!over_set) {
			for (int k = 0; k < n; k++)
				if (is_done(lines[k], hold <= 0)) {
					if (!testbed)
						return 0;
					over     = mono() + LINGER;
					over_set = true;
					break;
				}
		}
		nap_s(POLL);
	}
	if (over_set) {
		if (testbed)
			look(host, image, root, tb_log);
		return 0;
	}
	say("nap said nothing to end on in %.0f s", seconds + hold + 300.0);
	if (testbed)
		look(host, image, root, tb_log);
	return 1;
}
