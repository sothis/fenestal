/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The GPU driver service killed halfway through a move, at the moment the
 * GPU has no driver, for its rescue unit to be seen binding one (DESIGN
 * *Another kernel driver, with the window open*). Built in every Linux
 * tree; copied to the bare machine and run there as root, then a move off
 * <driver> asked for -- drivermove, or the GPU box:
 *
 *   scp build/linux/linux-x86_64-v2/release/driverkill \
 *       root@schenker:fenestal-drive/
 *   ssh root@schenker '~/fenestal-drive/driverkill 0000:01:00.0 nouveau'
 *
 * It waits for the GPU to be on <driver>, then for a move's service to
 * start and the GPU's driver link to go, freezes the service's cgroup there
 * -- inside rmmod nouveau, or NVIDIA's unbind -- so that nothing after the
 * let-go runs, and kills it with SIGKILL. The rescue's lines and the driver
 * after follow. On schenker the rescue bound NVIDIA's module 0.57 s after
 * the kill.
 *
 * The waits for the service and for the link spin without a pause: the
 * window between the let-go and the bind is milliseconds, and a nap there
 * misses it.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <glob.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define UNITS                                                                  \
	"/sys/fs/cgroup/system.slice/system-fenestal*/"                            \
	"fenestal-gpu-driver@*.service"

static char link_path[160];

static void nap_ms(long ms)
{
	struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };
	while (nanosleep(&t, &t) != 0 && errno == EINTR) {
	}
}

static void bound(char *out, size_t n)
{
	char          l[256];
	const ssize_t k = readlink(link_path, l, sizeof l - 1);
	if (k <= 0) {
		snprintf(out, n, "none");
		return;
	}
	l[k]             = '\0';
	const char *base = strrchr(l, '/');
	const int   w    = snprintf(out, n, "%s", base ? base + 1 : l);
	if (w < 0 || (size_t)w >= n)
		snprintf(out, n, "?");
}

/* The first move's service cgroup, into `out`; false where there is
 * none. */
static bool unit(char *out, size_t n)
{
	glob_t g;
	if (glob(UNITS, GLOB_ONLYDIR, NULL, &g) != 0)
		return false;
	snprintf(out, n, "%s", g.gl_pathv[0]);
	globfree(&g);
	return true;
}

static int run(const char *const argv[])
{
	fflush(stdout);
	const pid_t pid = fork();
	if (pid < 0)
		return 1;
	if (pid == 0) {
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}
	int st;
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			return 1;
	return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc != 3) {
		fprintf(stderr,
				"usage: driverkill <pci address> <driver to arm on>\n");
		return 1;
	}
	const char *pci = argv[1], *arm = argv[2];
	snprintf(link_path, sizeof link_path, "/sys/bus/pci/devices/%s/driver",
			 pci);
	char b[64], cg[512];
	for (bound(b, sizeof b); strcmp(b, arm); bound(b, sizeof b))
		nap_ms(50);
	/* A service still ending from the move onto it is not the one to
	 * kill. */
	while (unit(cg, sizeof cg))
		nap_ms(10);
	printf("armed: %s on %s\n", pci, arm);
	while (!unit(cg, sizeof cg)) {
	}
	struct stat st;
	while (lstat(link_path, &st) == 0) {
	}
	char  freeze[600];
	snprintf(freeze, sizeof freeze, "%s/cgroup.freeze", cg);
	FILE *f = fopen(freeze, "w");
	if (!f || fputs("1\n", f) == EOF || fclose(f) != 0) {
		fprintf(stderr, "driverkill: cannot freeze %s: %s\n", cg,
				strerror(errno));
		return 1;
	}
	char procs[600], pids[512] = "", line[32];
	snprintf(procs, sizeof procs, "%s/cgroup.procs", cg);
	FILE *pf = fopen(procs, "r");
	while (pf && fgets(line, sizeof line, pf)) {
		line[strcspn(line, "\n")] = '\0';
		if (strlen(pids) + strlen(line) + 2 < sizeof pids) {
			strcat(pids, line);
			strcat(pids, " ");
		}
	}
	if (pf)
		fclose(pf);
	bound(b, sizeof b);
	printf("frozen with %s on %s: %s\n", pci, b, pids);
	const char *name = strrchr(cg, '/') + 1;
	const char *stop[] = { "systemctl", "kill", "-s", "KILL", name, NULL };
	run(stop);
	nap_ms(3000);
	bound(b, sizeof b);
	printf("after the rescue: %s on %s\n", pci, b);
	const char *journal[] = { "journalctl",    "--since",  "-15 s",
							  "-u",            "fenestal-gpu-driver*",
							  "--no-pager",    "-o",       "cat",
							  NULL };
	run(journal);
	const char *reset[] = { "systemctl", "reset-failed",
							"fenestal-gpu-driver@*", NULL };
	run(reset);
	return 0;
}
