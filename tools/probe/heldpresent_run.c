/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * tools/probe/heldpresent.c built into
 * build/linux/linux-x86_64-v2/release/heldpresent, where bare-run reads a
 * program's tree and variant off its path, and then, given a machine's
 * arguments, run there on weston:
 *
 *   R=build/linux/linux-x86_64-v2/release
 *   $R/heldpresent-run                               # build only
 *   FNL_DRIVE_BARE=schenker $R/heldpresent-run 120 \
 *       --env HELDPRESENT_PCI=0000:01:00.0 NVK 3 8 20
 *
 * The arguments after the build are bare-run's, less the program: the
 * seconds, its options, then heldpresent's own. The probe is not a target
 * of the build: it links the Vulkan loader and libwayland-client, which
 * nothing the build makes may (README), and it is run by hand, the moment a
 * weston round on NVK loses its window (DESIGN *Wayland*). This, which
 * links neither, is the build's, in the native Linux tree; the probe is
 * built by the host's own wayland-scanner and gcc on each run.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define PROTOCOLS "/usr/share/wayland-protocols"

/* A path into `out`, refused where it does not fit: a path cut short names
 * another file. */
#if defined(__GNUC__)
__attribute__((format(printf, 3, 4)))
#endif
static void fit(char *out, size_t n, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	const int w = vsnprintf(out, n, fmt, ap);
	va_end(ap);
	if (w < 0 || (size_t)w >= n) {
		fprintf(stderr, "heldpresent-run: a path too long: %s\n", out);
		exit(1);
	}
}

static int run(const char *const argv[])
{
	fflush(stdout);
	const pid_t pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
		execvp(argv[0], (char *const *)argv);
		fprintf(stderr, "heldpresent-run: %s: %s\n", argv[0],
				strerror(errno));
		_exit(127);
	}
	int st;
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			return -1;
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void must(const char *const argv[])
{
	const int rc = run(argv);
	if (rc != 0) {
		fprintf(stderr, "heldpresent-run: %s failed (%d)\n", argv[0], rc);
		exit(1);
	}
}

static void mkdir_p(const char *path)
{
	char p[PATH_MAX];
	snprintf(p, sizeof p, "%s", path);
	for (char *s = p + 1; *s; s++)
		if (*s == '/') {
			*s = '\0';
			mkdir(p, 0755);
			*s = '/';
		}
	if (mkdir(p, 0755) != 0 && errno != EEXIST) {
		fprintf(stderr, "heldpresent-run: mkdir %s: %s\n", p,
				strerror(errno));
		exit(1);
	}
}

int main(int argc, char **argv)
{
	/* The checkout: four directories above this program's own
	 * (build/<group>/<tree>/<variant>). */
	char self[PATH_MAX];
	const ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
	if (n <= 0) {
		fprintf(stderr, "heldpresent-run: cannot read /proc/self/exe\n");
		return 1;
	}
	self[n] = '\0';
	for (int i = 0; i < 5; i++) {
		char *slash = strrchr(self, '/');
		if (!slash || slash == self) {
			fprintf(stderr, "heldpresent-run: not in a tree under build/\n");
			return 1;
		}
		*slash = '\0';
	}
	const char *root = self;
	char        gen[PATH_MAX], out[PATH_MAX], rel[PATH_MAX], src[PATH_MAX];
	fit(gen, sizeof gen, "%s/build/heldpresent-proto", root);
	fit(rel, sizeof rel, "%s/build/linux/linux-x86_64-v2/release", root);
	fit(out, sizeof out, "%s/heldpresent", rel);
	fit(src, sizeof src, "%s/tools/probe/heldpresent.c", root);
	mkdir_p(gen);
	mkdir_p(rel);

	static const char *const XML[] = {
		"stable/xdg-shell/xdg-shell",
		"stable/presentation-time/presentation-time",
	};
	char code[2][PATH_MAX];
	for (int i = 0; i < 2; i++) {
		const char *base = strrchr(XML[i], '/') + 1;
		char        xml[PATH_MAX], header[PATH_MAX];
		fit(xml, sizeof xml, PROTOCOLS "/%s.xml", XML[i]);
		fit(header, sizeof header, "%s/%s-client-protocol.h", gen, base);
		fit(code[i], sizeof code[i], "%s/%s-protocol.c", gen, base);
		const char *h[] = { "wayland-scanner", "client-header", xml, header,
							NULL };
		const char *c[] = { "wayland-scanner", "private-code", xml, code[i],
							NULL };
		must(h);
		must(c);
	}
	char inc[PATH_MAX + 2];
	fit(inc, sizeof inc, "-I%s", gen);
	const char *cc[] = { "gcc",     "-std=c11",       "-O2",   "-Wall",
						 "-Wextra", inc,              "-o",    out,
						 src,       code[0],          code[1], "-lvulkan",
						 "-lwayland-client", NULL };
	must(cc);
	printf("built %s\n", out);
	if (argc < 2)
		return 0;

	char bare[PATH_MAX];
	fit(bare, sizeof bare, "%s/bare-run", rel);
	if (access(bare, X_OK) != 0) {
		fprintf(stderr, "no %s -- ./build.sh linux-x86_64-v2\n", bare);
		return 1;
	}
	/* bare-run <program> <seconds> --weston <the rest> */
	const char **args = calloc((size_t)argc + 4, sizeof *args);
	if (!args)
		return 1;
	int k     = 0;
	args[k++] = bare;
	args[k++] = out;
	args[k++] = argv[1];
	args[k++] = "--weston";
	for (int i = 2; i < argc; i++)
		args[k++] = argv[i];
	args[k] = NULL;
	fflush(stdout);
	execv(bare, (char *const *)args);
	fprintf(stderr, "heldpresent-run: %s: %s\n", bare, strerror(errno));
	return 1;
}
