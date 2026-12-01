/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Run one Windows program on the laptop's desktop and print what it says --
 * native_run.py in C.
 *
 *     native-run <exe> <seconds> [--env NAME=VALUE]... [args...]
 *
 * The program is copied over, started on the desktop by the agent there and
 * stopped after <seconds>, or sooner if it ends by itself. Standard output
 * and error both come back, as the agent relays them. The laptop is the
 * first FNL_DRIVE_NATIVE names, or else the first native-hosts line.
 *
 * The library's lines come as they are written. A program's own do not have
 * to: on Windows both streams are buffered when they are pipes, four
 * kilobytes at a time, and only what is flushed is sent. So a program with
 * a window is closed at the end and not killed, and what it had still to
 * say arrives then. The exit code is the script's: 0 once the run has been
 * had, whatever the program did.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "agent.h"
#include "mcp_client.h"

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

/* One argument, quoted as the C runtime there splits a command line:
 * subprocess.list2cmdline(). */
static void cmdline_add(Str *s, const char *arg)
{
	bool quote = *arg == '\0' || strpbrk(arg, " \t\n\v\"") != NULL;
	if (s->n)
		str_addc(s, ' ');
	if (!quote) {
		str_adds(s, arg);
		return;
	}
	str_addc(s, '"');
	for (const char *p = arg;; p++) {
		size_t slashes = 0;
		while (*p == '\\') {
			slashes++;
			p++;
		}
		if (*p == '\0') {
			for (size_t i = 0; i < slashes * 2; i++)
				str_addc(s, '\\');
			break;
		}
		if (*p == '"') {
			for (size_t i = 0; i < slashes * 2 + 1; i++)
				str_addc(s, '\\');
			str_addc(s, '"');
			continue;
		}
		for (size_t i = 0; i < slashes; i++)
			str_addc(s, '\\');
		str_addc(s, *p);
	}
	str_addc(s, '"');
}

static int by_name(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* The program's name as a process knows it there: its file's, without the
 * extension. */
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
	if (argc < 3) {
		fprintf(stderr,
				"Run one Windows program on the laptop's desktop and print\n"
				"what it says.\n"
				"\n"
				"    native-run <exe> <seconds> [--env NAME=VALUE]..."
				" [args...]\n");
		return 1;
	}
	const char *exe     = argv[1];
	const double seconds = atof(argv[2]);
	char *env[32];
	int   nenv = 0;
	char *args[32];
	int   nargs = 0;
	int   i     = 3;
	while (i < argc && !strcmp(argv[i], "--env") && i + 1 < argc) {
		if (nenv < 32)
			env[nenv++] = argv[i + 1];
		i += 2;
	}
	for (; i < argc && nargs < 31; i++)
		args[nargs++] = argv[i];
	if (nenv)
		qsort(env, (size_t)nenv, sizeof env[0], by_name);

	char host[200];
	if (!agent_first(host, sizeof host)) {
		fprintf(stderr, "no laptop is named: FNL_DRIVE_NATIVE, or "
						"native_driver.py --setup <name>\n");
		return 1;
	}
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
	char script[1200], why[400] = "";
	snprintf(script, sizeof script, "%s/tools/drive/windows_agent.ps1", root);
	Agent *a = agent_windows(host, script, why, sizeof why);
	if (!a) {
		fprintf(stderr, "%s\n", why);
		return 1;
	}

	int status = 0;
	char there[600] = "";
	if (!agent_install(a, exe, there, sizeof there)) {
		fprintf(stderr, "could not copy %s to %s\n", exe, host);
		agent_close(a);
		return 1;
	}
	Str line = { 0 };
	for (int k = 0; k < nargs; k++)
		cmdline_add(&line, args[k]);
	ProcId relay = 0;
	long   pid   = 0;
	if (!agent_run_all(a, there, line.p ? line.p : "", (const char *const *)env,
					   nenv, &relay, &pid, STDERR_FILENO)) {
		fprintf(stderr, "the agent did not start the program on %s\n",
				host);
		str_free(&line);
		agent_close(a);
		return 1;
	}
	str_free(&line);

	/* Until the relay ends -- when the program does -- or its seconds. */
	const double end = mono() + seconds;
	bool         over = false;
	while (!over) {
		int   st = 0;
		const pid_t got = waitpid(relay, &st, WNOHANG);
		if (got == relay || (got < 0 && errno != EINTR))
			break;
		if (mono() >= end) {
			/* A window is closed at the end and not killed, so what it
			 * had still to say arrives. */
			char image[300];
			image_of(exe, image, sizeof image);
			long wpid = 0;
			if (agent_find(a, image, image, 1.0, &wpid) &&
				agent_close_window(a)) {
				const double end2 = mono() + 10.0;
				while (mono() < end2) {
					const pid_t g2 = waitpid(relay, &status, WNOHANG);
					if (g2 == relay || (g2 < 0 && errno != EINTR)) {
						over = true;
						break;
					}
					nap(0.05);
				}
			}
			if (!over) {
				/* The relay, then, which the agent's link keeps open. */
				kill(relay, SIGTERM);
				const double end3 = mono() + 10.0;
				while (mono() < end3) {
					const pid_t g3 = waitpid(relay, &status, WNOHANG);
					if (g3 == relay || (g3 < 0 && errno != EINTR)) {
						over = true;
						break;
					}
					nap(0.05);
				}
			}
			if (!over) {
				kill(relay, SIGKILL);
				while (waitpid(relay, &status, 0) < 0 &&
					   errno == EINTR)
					;
			}
			break;
		}
		nap(0.02);
	}
	/* Closing tells the agent to go, and it stops what it started. */
	agent_close(a);
	return 0;
}
