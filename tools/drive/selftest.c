/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Each checker made to see the one bug it exists for: selftest.py in C.
 * Silence from a checker is worth something only if it was switched on, and
 * a tree can lose its instrumentation to a cache, a flag that stopped being
 * passed or a runtime that is no longer loaded without anything failing. So
 * the Debug trees it runs commit their bugs on request (FNL_SELFTEST,
 * src/core/fault.c) and this checks that each was reported.
 *
 *     build/linux/release/selftest
 *
 *     asan tree    asan, ubsan, assert
 *     tsan tree    tsan, assert
 *     gc tree      assert
 *
 * A Linux tree is run on both of this desktop's backends, each named by
 * FNL_BACKEND as a round names it: the bug is committed in fnl_init(). Every
 * program is told its renderer by FNL_RENDERER, as a round's is: each tree
 * has every renderer of its system.
 *
 * The program is the testbed, which every tree builds. A tree that is not
 * built is skipped and says so. Needs a desktop: the program opens its
 * window, and the bug is committed in fnl_init().
 */
#include <ctype.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "mcp_client.h"

static char root[1024];
/* The program this run is under, for a signal to end it by. */
static volatile sig_atomic_t child;

/* A kill or a closed terminal would otherwise leave the probe program
 * outliving the test: ended here before the exit. */
static void on_signal(int sig)
{
	if (child > 0)
		kill((pid_t)child, SIGKILL);
	_exit(128 + sig);
}

/* Whether `hay` holds `needle`, case aside, as the Python's re.I search
 * does. */
static bool ci_contains(const char *hay, const char *needle)
{
	const size_t n = strlen(needle);
	if (!n)
		return true;
	for (const char *p = hay; *p; p++) {
		size_t i = 0;
		while (i < n && p[i] && tolower((unsigned char)p[i]) ==
									 tolower((unsigned char)needle[i]))
			i++;
		if (i == n)
			return true;
	}
	return false;
}

static const char *expect_of(const char *test)
{
	if (!strcmp(test, "asan"))
		return "AddressSanitizer: heap-buffer-overflow";
	if (!strcmp(test, "ubsan"))
		return "runtime error: signed integer overflow";
	if (!strcmp(test, "tsan"))
		return "ThreadSanitizer: data race";
	return "assertion failed: held";
}

/* The program run with FNL_SELFTEST=`test` on `backend`: its whole stderr
 * read and searched, its end waited for with the Python's bounds -- six
 * seconds, then a TERM and ten more, then a KILL. True where the bug was
 * reported, false where it was not; `built` says whether the tree is
 * there at all. */
static bool run(const char *backend, const char *variant, const char *test,
				bool *built)
{
	char exe[1300];
	snprintf(exe, sizeof exe, "%s/build/linux/%s/fenestal-testbed", root,
			 variant);
	*built = access(exe, X_OK) == 0;
	if (!*built)
		return false;
	static char env_selftest[64], env_backend[64], env_renderer[] =
		"FNL_RENDERER=vulkan", env_tsan[1200];
	snprintf(env_selftest, sizeof env_selftest, "FNL_SELFTEST=%s", test);
	snprintf(env_backend, sizeof env_backend, "FNL_BACKEND=%s", backend);
	snprintf(env_tsan, sizeof env_tsan,
			 "TSAN_OPTIONS=suppressions=%s/tsan.supp", root);
	static char *envp[512];
	int          ne = 0;
	for (char **v = environ; *v && ne < 500; v++) {
		if (!strncmp(*v, "FNL_SELFTEST=", 13) ||
			!strncmp(*v, "FNL_BACKEND=", 12) ||
			!strncmp(*v, "FNL_RENDERER=", 13) ||
			!strncmp(*v, "TSAN_OPTIONS=", 13))
			continue;
		envp[ne++] = *v;
	}
	envp[ne++] = env_selftest;
	envp[ne++] = env_backend;
	envp[ne++] = env_renderer;
	envp[ne++] = env_tsan;
	envp[ne]   = NULL;

	int to[2];
	if (pipe(to) != 0)
		return false;
	const pid_t pid = fork();
	if (pid < 0) {
		close(to[0]);
		close(to[1]);
		return false;
	}
	if (pid == 0) {
		close(to[0]);
		dup2(to[1], 2);
		close(to[1]);
		const int devnull = open("/dev/null", 1);
		if (devnull >= 0)
			dup2(devnull, 1);
		execve(exe, (char *const[]){ exe, NULL }, envp);
		_exit(127);
	}
	child = pid;
	close(to[1]);
	Str log = { 0 };
	bool ended  = false;
	bool termed = false;
	int  status = 0;
	/* The Python's bounds: six seconds, then a TERM and ten more, then a
	 * KILL. The log is read as it comes, or a full pipe would hold the
	 * program up. */
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	const double start = (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
	for (;;) {
		clock_gettime(CLOCK_MONOTONIC, &ts);
		const double now = (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
		if (waitpid(pid, &status, WNOHANG) == pid) {
			ended = true;
			break;
		}
		if (!termed && now - start >= 6.0) {
			kill(pid, SIGTERM);
			termed = true;
		} else if (termed && now - start >= 16.0) {
			break; /* the kill below */
		}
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
	/* What the program wrote as it died, and a killed one's end. */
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
	child       = 0;
	const bool seen = ci_contains(log.p ? log.p : "", expect_of(test));
	str_free(&log);
	return seen;
}

int main(void)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_signal;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);

	char self[1024];
	const ssize_t sl = readlink("/proc/self/exe", self, sizeof self - 1);
	if (sl <= 0)
		return 2;
	self[sl]    = '\0';
	char *slash = strrchr(self, '/');
	if (!slash)
		return 2;
	*slash = '\0';
	snprintf(root, sizeof root, "%.1000s/../../..", self);

	static const struct {
		const char *backend;
		const char *variant;
		const char *tests[4];
	} TREES[] = {
		{ "x11", "asan", { "asan", "ubsan", "assert", NULL } },
		{ "x11", "tsan", { "tsan", "assert", NULL } },
		{ "x11", "gc", { "assert", NULL } },
		{ "wayland", "asan", { "asan", "ubsan", "assert", NULL } },
		{ "wayland", "tsan", { "tsan", "assert", NULL } },
		{ "wayland", "gc", { "assert", NULL } },
	};
	int failed = 0;
	for (size_t t = 0; t < sizeof TREES / sizeof TREES[0]; t++) {
		for (int i = 0; TREES[t].tests[i]; i++) {
			bool built = false;
			const bool seen =
				run(TREES[t].backend, TREES[t].variant, TREES[t].tests[i],
					&built);
			char what[120];
			snprintf(what, sizeof what, "linux/%s %s vulkan %s",
					 TREES[t].variant, TREES[t].backend, TREES[t].tests[i]);
			if (!built)
				printf("%-40s skipped: not built\n", what);
			else if (seen)
				printf("%-40s reported\n", what);
			else {
				printf("%-40s NOT REPORTED\n", what);
				failed++;
			}
		}
	}
	printf("==== %d checker%s silent ====\n", failed, failed == 1 ? "" : "s");
	return failed ? 1 : 0;
}
