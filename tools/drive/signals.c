/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Terminating signals at random moments, many times:
 * during startup, while frames run, and once teardown has begun. The
 * handler fenestal installs (FnlInitDesc::install_signal_handlers) turns a
 * signal into the ordinary shutdown, and teardown waits out a handler still
 * on its way to the App before freeing it; this is the round that would
 * catch either going wrong.
 *
 *     signals [target] [--variant tsan] [--runs 40] [--seed 1]
 *
 * The target is one of this desktop's Linux environments (env.c's matrix),
 * which says the tree, the backend the program is told to open and the
 * renderer it is told to draw with.
 *
 * A run passes when the program exits within its bound -- with status 0
 * when the handler had been installed, or killed by the signal when it
 * arrived before, or when a second one found the dispositions given back by
 * the teardown the first began -- and its log holds no sanitizer report and
 * no failed assertion. Needs a desktop, as the stress round does, but sends
 * no input: no portal, no focus, nothing typed.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "env.h"
#include "mcp_client.h"
#include "tree.h"

static const char *const REPORTS[] = {
	"ERROR: AddressSanitizer", "WARNING: ThreadSanitizer", "runtime error:",
	"assertion failed",        "LeakSanitizer",
};

static char root[1024];

/* ---- the program's environment ----------------------------------------- */

/* The environment's own: this desk's less the two a round forces, plus
 * FNL_BACKEND where the environment has a choice, FNL_RENDERER, and the
 * checkers' suppressions. */
static char *const *envp_of(const Env *e, char **out, int max)
{
	static char backend[64], renderer[64], tsan[1200], lsan[1200];
	snprintf(backend, sizeof backend, "FNL_BACKEND=%s", e->backend);
	snprintf(renderer, sizeof renderer, "FNL_RENDERER=%s", e->renderer);
	snprintf(tsan, sizeof tsan, "TSAN_OPTIONS=suppressions=%s/tsan.supp",
			 root);
	snprintf(lsan, sizeof lsan, "LSAN_OPTIONS=suppressions=%s/lsan.supp",
			 root);
	int n = 0;
	for (char **v = environ; *v && n < max - 5; v++) {
		if (!strncmp(*v, "FNL_BACKEND=", 12) ||
			!strncmp(*v, "FNL_RENDERER=", 13) ||
			!strncmp(*v, "TSAN_OPTIONS=", 13) ||
			!strncmp(*v, "LSAN_OPTIONS=", 13))
			continue;
		out[n++] = *v;
	}
	if (e->backend && *e->backend)
		out[n++] = backend;
	out[n++] = renderer;
	out[n++] = tsan;
	out[n++] = lsan;
	out[n]   = NULL;
	return out;
}

/* ---- the run ------------------------------------------------------------ */

/* A deterministic generator, so --seed 1 is the same schedule twice:
 * splitmix64, the first draw its own way round. */
static uint64_t rng_state;

static uint64_t rng_next(void)
{
	rng_state += 0x9E3779B97F4A7C15ull;
	uint64_t z = rng_state;
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
	return z ^ (z >> 31);
}

/* [0, 1). */
static double rng_unit(void)
{
	return (double)(rng_next() >> 11) * (1.0 / 9007199254740992.0);
}

static double rng_range(double lo, double hi)
{
	return lo + (hi - lo) * rng_unit();
}

static void nap(double s)
{
	struct timespec ts;
	ts.tv_sec  = (time_t)s;
	ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
	nanosleep(&ts, NULL);
}

/* One run: the program started, the signal sent after `delay`, and a second
 * after `second` where the program is still going. NULL when it passed;
 * else what went wrong, with the log read into `log_out`. */
static const char *one(const char *exe, int sig, double delay, double second,
					   char *const *envp, Str *log_out)
{
	int to[2];
	if (pipe(to) != 0)
		return "no pipe";
	const pid_t pid = fork();
	if (pid < 0) {
		close(to[0]);
		close(to[1]);
		return "no process";
	}
	if (pid == 0) {
		close(to[0]);
		dup2(to[1], 2);
		close(to[1]);
		const int devnull = open("/dev/null", O_WRONLY);
		if (devnull >= 0)
			dup2(devnull, 1);
		/* nohup, or a script's `&`, leaves one of these ignored, which a
		 * program started from here inherits and the library then leaves
		 * so: the signal would do nothing and the run read as hung. */
		signal(SIGINT, SIG_DFL);
		signal(SIGTERM, SIG_DFL);
		signal(SIGHUP, SIG_DFL);
		execve(exe, (char *const[]){ (char *)exe, NULL }, envp);
		_exit(127);
	}
	close(to[1]);
	nap(delay);
	kill(pid, sig);
	int  status = 0;
	bool ended  = false;
	if (second >= 0) {
		nap(second);
		/* A second signal, into a teardown the first one began. */
		if (waitpid(pid, &status, WNOHANG) == pid)
			ended = true;
		else
			kill(pid, sig);
	}
	Str          log = { 0 };
	const double end = 20.0;
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	const double start = (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
	for (;;) {
		clock_gettime(CLOCK_MONOTONIC, &ts);
		const double now = (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
		if (!ended && waitpid(pid, &status, WNOHANG) == pid)
			ended = true;
		if (ended || now - start >= end)
			break;
		struct pollfd p = { to[0], POLLIN, 0 };
		if (poll(&p, 1, 100) > 0) {
			char buf[4096];
			const ssize_t n = read(to[0], buf, sizeof buf);
			if (n > 0) {
				char tmp[4097];
				memcpy(tmp, buf, (size_t)n);
				tmp[n] = '\0';
				str_adds(&log, tmp);
			}
		}
	}
	/* Ahead of the drain, which reads to the pipe's end: a program still
	 * alive at the bound holds the other end and says nothing, and the
	 * read would wait on it for ever -- the hang this is here to report. */
	if (!ended) {
		kill(pid, SIGKILL);
		waitpid(pid, &status, 0);
	}
	for (;;) {
		char buf[4096];
		const ssize_t n = read(to[0], buf, sizeof buf);
		if (n <= 0)
			break;
		char tmp[4097];
		memcpy(tmp, buf, (size_t)n);
		tmp[n] = '\0';
		str_adds(&log, tmp);
	}
	close(to[0]);
	if (log_out)
		str_adds(log_out, log.p ? log.p : "");
	const char *why = NULL;
	const char *text = log.p ? log.p : "";
	/* Hung first: a program that would not end may well have a report in
	 * the log too. */
	if (!ended)
		why = "hung";
	for (size_t i = 0; i < sizeof REPORTS / sizeof REPORTS[0]; i++)
		if (!why && strstr(text, REPORTS[i]))
			why = "report";
	/* The library says its renderer after the handler is in, so a program
	 * that got as far and still died of the one signal it was sent did not
	 * have it. A second signal may do that: it can come once the teardown
	 * has given the dispositions back. */
	const bool killed = WIFSIGNALED(status) && WTERMSIG(status) == sig;
	if (!why && killed && second < 0 && strstr(text, "renderer: "))
		why = "killed, with the handler in";
	if (!why) {
		const bool ok =
			(WIFEXITED(status) && WEXITSTATUS(status) == 0) || killed;
		if (!ok) {
			static char said[32];
			if (WIFSIGNALED(status))
				snprintf(said, sizeof said, "signal %d", WTERMSIG(status));
			else
				snprintf(said, sizeof said, "status %d",
						 WEXITSTATUS(status));
			why = said;
		}
	}
	str_free(&log);
	return why;
}

int main(int argc, char **argv)
{
	const char *target = "x11-vulkan";
	const char *variant = "tsan";
	int         runs = 40;
	long        seed = 1;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--variant") && i + 1 < argc)
			variant = argv[++i];
		else if (!strcmp(argv[i], "--runs") && i + 1 < argc)
			runs = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--seed") && i + 1 < argc)
			seed = atol(argv[++i]);
		else if (argv[i][0] != '-')
			target = argv[i];
		else {
			fprintf(stderr, "signals: unknown option %s\n", argv[i]);
			return 2;
		}
	}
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
	/* One of this desktop's own: env.c's matrix, the local entries. */
	Env *envs[64];
	const int n = env_select(NULL, envs, 64);
	Env        *e = NULL;
	for (int i = 0; i < n && i < 64; i++)
		if (!envs[i]->machine && !strcmp(envs[i]->name, target) &&
			(envs[i]->kind == EK_X11 || envs[i]->kind == EK_WAYLAND))
			e = envs[i];
	if (!e) {
		fprintf(stderr, "signals: %s is not a Linux environment of this "
						"desktop:", target);
		for (int i = 0; i < n && i < 64; i++)
			if (!envs[i]->machine &&
				(envs[i]->kind == EK_X11 || envs[i]->kind == EK_WAYLAND))
				fprintf(stderr, " %s", envs[i]->name);
		fprintf(stderr, "\n");
		return 2;
	}
	char exe[1300];
	snprintf(exe, sizeof exe, "%s/build/%.*s/%s/%s/fenestal-testbed", root,
			 TREE_PATH(e->tree), variant);
	if (access(exe, X_OK) != 0) {
		fprintf(stderr, "signals: no %s; build it first\n", exe);
		return 2;
	}
	static char *envp[512];
	envp_of(e, envp, 512);

	rng_state = (uint64_t)seed;
	static const int SIGS[] = { SIGINT, SIGTERM, SIGHUP };
	int              failed = 0;
	for (int i = 0; i < runs; i++) {
		const int sig = SIGS[rng_next() % 3];
		/* Mostly while frames run; one in four before the window is up,
		 * when the handler may not be installed yet. */
		double delay, second = -1;
		if (rng_unit() < 0.25)
			delay = rng_range(0.0, 0.3);
		else
			delay = rng_range(0.5, 3.0);
		if (rng_unit() < 0.3)
			second = rng_range(0.0, 0.05);
		const char *name = sig == SIGINT  ? "SIGINT"
						   : sig == SIGTERM ? "SIGTERM"
											: "SIGHUP";
		Str         log  = { 0 };
		const char *why  = one(exe, sig, delay, second, envp, &log);
		char        line[160];
		if (second >= 0)
			snprintf(line, sizeof line, "%3d %-8s at %.2f s +%.3f s again",
					 i + 1, name, delay, second);
		else
			snprintf(line, sizeof line, "%3d %-8s at %.2f s", i + 1, name,
					 delay);
		printf("%-40s %s\n", line, why ? why : "ok");
		fflush(stdout);
		if (why) {
			failed++;
			/* The log's last thirty lines. */
			const char *text = log.p ? log.p : "";
			const size_t len = strlen(text);
			int          lines = 0;
			for (size_t k = 0; k < len; k++)
				lines += text[k] == '\n';
			int    drop  = lines > 30 ? lines - 30 : 0;
			size_t start = 0;
			for (size_t k = 0; k < len && drop > 0; k++)
				if (text[k] == '\n') {
					drop--;
					start = k + 1;
				}
			if (text[start])
				printf("%s%s", text + start,
					   text[len - 1] == '\n' ? "" : "\n");
		}
		str_free(&log);
	}
	printf("==== %s/%s: %d runs, %d failed ====\n", target, variant, runs,
		   failed);
	return failed ? 1 : 0;
}
