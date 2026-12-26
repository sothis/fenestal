/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A long run, for what no round is long enough to show:
 * memory that grows a little with every resize. fenestal-dev pace asks for
 * sizes from a thread of its own for the whole run, and the resident set is
 * sampled throughout; after a warm-up -- a driver allocates as it goes, and
 * a pipeline cache fills -- it must stop growing.
 *
 * The resident set is honest only in a release build: under asan, freed
 * memory waits in a quarantine of up to 256 MiB before it is reused, and
 * the line climbs until that is full -- 116 to 384 MiB over ten minutes on
 * X11, where release held at 67,100 to 67,116 KiB over the same ten. So
 * under a sanitizer the growth is printed and not judged, and its own
 * reports, the leak check at exit among them, are what fail the run.
 *
 *     soak                                    # x11, release, an hour
 *     soak x11-vulkan --variant asan --minutes 30
 *
 * The target is one of this desktop's environments (env.c's matrix), which
 * says the tree, the backend it is told to open and the renderer it is told
 * to draw with.
 *
 * Opt-in: nothing runs it, and it holds a window on the desktop for as long
 * as it is told. It sends no input. What it leaves is a line in the ledger.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "env.h"
#include "ledger.h"
#include "mcp_client.h"
#include "tree.h"

static const char *const REPORTS[] = {
	"ERROR: AddressSanitizer", "ERROR: LeakSanitizer",
	"WARNING: ThreadSanitizer", "runtime error:", "assertion failed",
};

/* What the resident set may still grow by after the warm-up, as a fraction
 * of where it stood then: allocator noise and a driver's late arenas, not a
 * leak, which grows with the resizes and so with the run. */
#define SLACK 0.05

static char root[1024];

/* The program this run is under, for a signal to end it by. */
static volatile sig_atomic_t child;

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

/* A kill or a closed terminal would otherwise leave the program soaking on
 * past the run: ended here before the exit. */
static void on_signal(int sig)
{
	if (child > 0)
		kill((pid_t)child, SIGTERM);
	_exit(128 + sig);
}

/* The resident set, in KiB, or 0 where it cannot be read. */
static long rss_kib(pid_t pid)
{
	char path[64];
	snprintf(path, sizeof path, "/proc/%d/status", (int)pid);
	FILE *f = fopen(path, "r");
	if (!f)
		return 0;
	char line[256];
	long kib = 0;
	while (fgets(line, sizeof line, f))
		if (!strncmp(line, "VmRSS:", 6)) {
			kib = strtol(line + 6, NULL, 10);
			break;
		}
	fclose(f);
	return kib;
}

/* The failed strings as a JSON array, the names' quotes and backslashes
 * escaped. */
static void fails_json(Str *s, const char *const *fails, int n)
{
	str_addc(s, '[');
	for (int i = 0; i < n; i++) {
		if (i)
			str_adds(s, ", ");
		ledger_json(s, fails[i]);
	}
	str_addc(s, ']');
}

int main(int argc, char **argv)
{
	const char *target  = "x11-vulkan";
	const char *variant = "release";
	double      minutes = 60.0;
	double      warmup  = 2.0;
	int         rate    = 15;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--variant") && i + 1 < argc)
			variant = argv[++i];
		else if (!strcmp(argv[i], "--minutes") && i + 1 < argc)
			minutes = atof(argv[++i]);
		else if (!strcmp(argv[i], "--warmup") && i + 1 < argc)
			warmup = atof(argv[++i]);
		else if (!strcmp(argv[i], "--rate") && i + 1 < argc)
			rate = atoi(argv[++i]);
		else if (argv[i][0] != '-')
			target = argv[i];
		else {
			fprintf(stderr, "soak: unknown option %s\n", argv[i]);
			return 2;
		}
	}
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_signal;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);

	{
		char self[1024];
		const ssize_t sl = readlink("/proc/self/exe", self, sizeof self - 1);
		if (sl <= 0)
			return 2;
		self[sl]    = '\0';
		char *slash = strrchr(self, '/');
		if (!slash)
			return 2;
		*slash = '\0';
		snprintf(root, sizeof root, "%.1000s" TREE_UP, self);
	}
	Env *envs[64];
	const int n = env_select(NULL, envs, 64);
	Env        *e = NULL;
	for (int i = 0; i < n && i < 64; i++)
		if (!envs[i]->machine && !strcmp(envs[i]->name, target) &&
			(envs[i]->kind == EK_X11 || envs[i]->kind == EK_WAYLAND))
			e = envs[i];
	if (!e) {
		fprintf(stderr, "soak: %s is not an environment of this desktop:",
				target);
		for (int i = 0; i < n && i < 64; i++)
			if (!envs[i]->machine &&
				(envs[i]->kind == EK_X11 || envs[i]->kind == EK_WAYLAND))
				fprintf(stderr, " %s", envs[i]->name);
		fprintf(stderr, "\n");
		return 2;
	}
	char exe[1300];
	snprintf(exe, sizeof exe, "%s/build/%.*s/%s/%s/fenestal-dev", root,
			 TREE_PATH(e->tree), variant);
	if (access(exe, X_OK) != 0) {
		fprintf(stderr, "soak: no %s; build it first\n", exe);
		return 2;
	}

	const double seconds = minutes * 60.0;
	/* The environment's own: this desk's less the two a round forces, plus
	 * FNL_BACKEND where the environment has a choice, FNL_RENDERER, and the
	 * checkers' suppressions. */
	static char backend[64], renderer[64], tsan[1200], lsan[1200];
	snprintf(backend, sizeof backend, "FNL_BACKEND=%s", e->backend);
	snprintf(renderer, sizeof renderer, "FNL_RENDERER=%s", e->renderer);
	snprintf(tsan, sizeof tsan, "TSAN_OPTIONS=suppressions=%s/tsan.supp",
			 root);
	snprintf(lsan, sizeof lsan, "LSAN_OPTIONS=suppressions=%s/lsan.supp",
			 root);
	static char *envp[512];
	int          ne = 0;
	for (char **v = environ; *v && ne < 500; v++) {
		if (!strncmp(*v, "FNL_BACKEND=", 12) ||
			!strncmp(*v, "FNL_RENDERER=", 13) ||
			!strncmp(*v, "TSAN_OPTIONS=", 13) ||
			!strncmp(*v, "LSAN_OPTIONS=", 13))
			continue;
		envp[ne++] = *v;
	}
	if (e->backend && *e->backend)
		envp[ne++] = backend;
	envp[ne++] = renderer;
	envp[ne++] = tsan;
	envp[ne++] = lsan;
	envp[ne]   = NULL;

	char dir[1200], log_path[1400], mk[1300];
	snprintf(dir, sizeof dir, "%s/build/drive", root);
	snprintf(mk, sizeof mk, "mkdir -p '%s' 2>/dev/null", dir);
	if (system(mk) != 0) {
		/* Not fatal: the log says why it is missing. */
	}
	snprintf(log_path, sizeof log_path, "%s/soak-%s-%s.log", dir, target,
			 variant);
	FILE *out = fopen(log_path, "w");
	if (!out) {
		fprintf(stderr, "soak: cannot write %s\n", log_path);
		return 2;
	}
	char secs[32];
	snprintf(secs, sizeof secs, "%d", (int)seconds + 5);
	char rate_s[16];
	snprintf(rate_s, sizeof rate_s, "%d", rate);
	const pid_t pid = fork();
	if (pid < 0) {
		fclose(out);
		return 2;
	}
	if (pid == 0) {
		dup2(fileno(out), 1);
		dup2(fileno(out), 2);
		execve(exe,
			   (char *const[]){ (char *)exe, (char *)"pace", rate_s, secs,
								NULL },
			   envp);
		_exit(127);
	}
	child = pid;
	fclose(out);
	/* The resident set sampled throughout: a line every ten seconds, with
	 * how far it has grown on the baseline taken after the warm-up. */
	const double start = mono();
	long         base = 0, end_kib = 0;
	double       ran = 0; /* seconds in, at the last sample */
	int          status = 0;
	bool         ended = false, stopped = false;
	while (mono() - start < seconds) {
		nap(10.0);
		if (waitpid(pid, &status, WNOHANG) == pid) {
			ended = true;
			break;
		}
		const long kib = rss_kib(pid);
		if (kib <= 0)
			break;
		ran            = mono() - start;
		const double t = ran / 60.0;
		end_kib        = kib;
		if (!base && t >= warmup)
			base = kib;
		if (base)
			printf("%6.1f min  %8ld KiB  %+.1f%%\n", t, kib,
				   100.0 * (double)(kib - base) / (double)base);
		else
			printf("%6.1f min  %8ld KiB\n", t, kib);
		fflush(stdout);
	}
	/* The program drives five seconds longer than this samples, after a
	 * settle of its own, and ends itself: waited for, since the leak check at
	 * its exit is part of the run and a signal ends it with none. One still
	 * going a minute later is ended here. */
	const double own_end = mono() + 65.0;
	while (!ended && mono() < own_end) {
		ended = waitpid(pid, &status, WNOHANG) == pid;
		if (!ended)
			nap(0.25);
	}
	if (!ended && waitpid(pid, &status, WNOHANG) == 0) {
		stopped = true;
		kill(pid, SIGTERM);
		const double end = mono() + 60.0;
		pid_t        w;
		while ((w = waitpid(pid, &status, WNOHANG)) == 0 && mono() < end)
			nap(0.05);
		if (w == 0) {
			kill(pid, SIGKILL);
			waitpid(pid, &status, 0);
		}
	}
	child = 0;

	Str text = { 0 };
	{
		FILE *f = fopen(log_path, "r");
		if (f) {
			char buf[4096];
			size_t got;
			while ((got = fread(buf, 1, sizeof buf, f)) > 0) {
				char tmp[4097];
				memcpy(tmp, buf, got);
				tmp[got] = '\0';
				str_adds(&text, tmp);
			}
			fclose(f);
		}
	}
	const char *log  = text.p ? text.p : "";
	/* Each failure said in its own buffer, the pointers kept for the
	 * line and the ledger. */
	static char failbuf[8][128];
	const char *fails[8];
	int         nfails = 0;
	const double grew =
		base ? (double)(end_kib - base) / (double)base : 0.0;
	if (!base) {
		const int i = nfails;
		snprintf(failbuf[i], sizeof failbuf[0], "short of the warm-up");
		fails[i] = failbuf[i];
		nfails++;
	}
	/* The last sample is taken at the time asked for or past it. */
	if (ran < seconds) {
		const int i = nfails;
		snprintf(failbuf[i], sizeof failbuf[0],
				 "it ended after %.1f min of %g", ran / 60.0, minutes);
		fails[i] = failbuf[i];
		nfails++;
	}
	if (base && grew > SLACK && strcmp(variant, "asan") != 0 &&
		strcmp(variant, "tsan") != 0) {
		const int i = nfails;
		snprintf(failbuf[i], sizeof failbuf[0],
				 "resident set grew %.1f%% after the warm-up", 100.0 * grew);
		fails[i] = failbuf[i];
		nfails++;
	}
	/* One that had to be stopped hung at its end, and the leak check there
	 * never ran. */
	if (stopped) {
		snprintf(failbuf[nfails], sizeof failbuf[0],
				 "it did not end by itself");
		fails[nfails] = failbuf[nfails];
		nfails++;
	} else if (WIFSIGNALED(status)) {
		snprintf(failbuf[nfails], sizeof failbuf[0],
				 "the program died of signal %d", WTERMSIG(status));
		fails[nfails] = failbuf[nfails];
		nfails++;
	} else if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
		snprintf(failbuf[nfails], sizeof failbuf[0],
				 "the program exited with status %d", WEXITSTATUS(status));
		fails[nfails] = failbuf[nfails];
		nfails++;
	}
	for (size_t i = 0; i < sizeof REPORTS / sizeof REPORTS[0] && nfails < 8;
		 i++)
		if (strstr(log, REPORTS[i])) {
			const int k = nfails;
			snprintf(failbuf[k], sizeof failbuf[0], "the log has %s",
					 REPORTS[i]);
			fails[k] = failbuf[k];
			nfails++;
		}
	printf("==== %s/%s: %.0f min at %d sizes/s, %ld -> %ld KiB after the "
		   "warm-up: ",
		   target, variant, ran / 60.0, rate, base, end_kib);
	if (!nfails)
		printf("held");
	for (int i = 0; i < nfails; i++)
		printf("%s%s", i ? "; " : "", fails[i]);
	printf(" ====\n");

	Str extra = { 0 };
	str_addf(&extra, "\"checks\": 4, \"failed\": %d, \"fails\": ", nfails);
	fails_json(&extra, fails, nfails);
	str_addf(&extra, ", \"minutes\": %.1f, ", ran / 60.0);
	if (base)
		str_addf(&extra, "\"rss_base\": %ld, ", base);
	else
		str_adds(&extra, "\"rss_base\": null, ");
	str_addf(&extra, "\"rss_end\": %ld", end_kib);
	(void)ledger_append("soak", target, variant, extra.p ? extra.p : NULL);
	str_free(&extra);
	str_free(&text);
	return nfails ? 1 : 0;
}
