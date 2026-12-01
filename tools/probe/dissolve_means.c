/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Capture tools/probe/dissolve's window on X11 through a move and print
 * what each capture shows: the mean red and blue of the presentable area,
 * the brightest column of the walking bar, and whether the frame is black.
 * A dissolve reads as red giving way to blue over the transition's length
 * with the bar still walking; a cut as one step; a gap as black or missing
 * frames. dissolve.py in C.
 *
 *     FNL_BACKEND=x11 ./dissolve 2 1000 &
 *     dissolve-means [seconds]
 *
 * Captures with `import -window`, which XWayland allows and the harness
 * uses for a look at a frame; a capture can lag a frame, so read the trend,
 * not one row (CLAUDE.md, *Running and driving*). The picture is read by
 * shot.c's reader, ImageMagick, which is what the means are taken from.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "shot.h"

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

/* `argv` run with its output read into `out` (malloc'd), no more than
 * `timeout` seconds before it is killed. False where the deadline passed
 * or the program did not end with 0. */
static bool run_read(char *const argv[], double timeout, char **out,
					 size_t *outn)
{
	*out  = NULL;
	*outn = 0;
	int outp[2];
	if (pipe(outp) != 0)
		return false;
	const pid_t pid = fork();
	if (pid < 0) {
		close(outp[0]);
		close(outp[1]);
		return false;
	}
	if (pid == 0) {
		int devnull = open("/dev/null", O_RDONLY);
		if (devnull >= 0)
			dup2(devnull, 0);
		dup2(outp[1], 1);
		int errnull = open("/dev/null", O_WRONLY);
		if (errnull >= 0)
			dup2(errnull, 2);
		close(outp[0]);
		close(outp[1]);
		execvp(argv[0], argv);
		_exit(127);
	}
	close(outp[1]);
	char        *buf = NULL;
	size_t       n = 0, cap = 0;
	bool         timed = false;
	const double end = mono() + timeout;
	for (;;) {
		const double left = end - mono();
		if (left <= 0) {
			timed = true;
			kill(pid, SIGKILL);
			break;
		}
		struct timeval tv;
		tv.tv_sec  = (time_t)left;
		tv.tv_usec = (long)((left - (double)tv.tv_sec) * 1e6);
		fd_set set;
		FD_ZERO(&set);
		FD_SET(outp[0], &set);
		const int got = select(outp[0] + 1, &set, NULL, NULL, &tv);
		if (got < 0 && errno != EINTR)
			break;
		if (got <= 0)
			continue;
		if (n + 4097 > cap) {
			cap = cap ? cap * 2 : 65536;
			char *q = realloc(buf, cap);
			if (!q) {
				free(buf);
				close(outp[0]);
				kill(pid, SIGKILL);
				return false;
			}
			buf = q;
		}
		const ssize_t r = read(outp[0], buf + n, 4096);
		if (r <= 0)
			break;
		n += (size_t)r;
	}
	close(outp[0]);
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	if (buf)
		buf[n] = '\0';
	*out  = buf;
	*outn = n;
	if (timed)
		return false;
	return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* The id of the first window whose line in xwininfo's tree carries `name`
 * quoted, as dissolve.py's window_id() finds it; 0 where there is none. */
static unsigned long window_id(const char *name)
{
	char  *cmd[] = { (char *)"xwininfo", (char *)"-root", (char *)"-tree",
					 NULL };
	char  *out   = NULL;
	size_t n     = 0;
	if (!run_read(cmd, 3.0, &out, &n) || !out) {
		free(out);
		return 0;
	}
	char quote[80];
	snprintf(quote, sizeof quote, "\"%s\"", name);
	unsigned long id = 0;
	const char   *p  = out;
	while (p && *p) {
		const char  *nl = strchr(p, '\n');
		const size_t l  = nl ? (size_t)(nl - p) : strlen(p);
		char         line[1024];
		snprintf(line, sizeof line, "%.*s", (int)(l < 1023 ? l : 1023), p);
		if (strstr(line, quote)) {
			const char *q = line;
			while (*q == ' ' || *q == '\t')
				q++;
			if (q[0] == '0' && q[1] == 'x') {
				char *end = NULL;
				id        = strtoul(q + 2, &end, 16);
				if (end && end != q + 2)
					break;
				id = 0;
			}
		}
		p = nl ? nl + 1 : p + l;
	}
	free(out);
	return id;
}

/* The picture of the window `id` taken to `path`, as `import -window`
 * takes it; false where it did not come back in time or at all. */
static bool capture(unsigned long id, const char *path)
{
	char target[1100];
	snprintf(target, sizeof target, "png:%.1000s", path);
	unlink(path);
	char idbuf[32];
	snprintf(idbuf, sizeof idbuf, "0x%lx", id);
	char *cmd[] = { (char *)"import", (char *)"-window", idbuf, target,
					NULL };
	char *out   = NULL;
	size_t n    = 0;
	const bool ok = run_read(cmd, 2.0, &out, &n);
	free(out);
	return ok;
}

/* PIL's grey of a pixel: ITU-R 601-2 with the half added, as convert("L")
 * rounds it. */
static int grey(const unsigned char *q)
{
	return (299 * q[0] + 587 * q[1] + 114 * q[2] + 500) / 1000;
}

int main(int argc, char **argv)
{
	const double seconds = argc > 1 ? atof(argv[1]) : 8.0;
	unsigned long wid    = 0;
	for (int i = 0; i < 100 && !wid; i++) {
		wid = window_id("dissolve");
		if (!wid)
			nap(0.1);
	}
	if (!wid) {
		fprintf(stderr, "no window named dissolve\n");
		return 1;
	}
	char tmp[] = "/tmp/dissolve-XXXXXX";
	const int fd = mkstemp(tmp);
	if (fd < 0) {
		fprintf(stderr, "dissolve-means: no temporary file: %s\n",
				strerror(errno));
		return 1;
	}
	close(fd);
	const double t0 = mono();
	printf("   t     red   green    blue   bar  note\n");
	int    n_rows = 0, misses = 0;
	bool   last   = false;
	double lr = 0, lb = 0;
	while (mono() - t0 < seconds) {
		const double t = mono() - t0;
		Pic pic;
		if (!capture(wid, tmp) || !pic_load(tmp, &pic)) {
			printf("%6.3f  (no capture)\n", t);
			misses++;
			if (misses >= 3 && !window_id("dissolve"))
				break;
			continue;
		}
		misses = 0;
		const int w = pic.w, h = pic.h;
		/* The presentable area is under the titlebar: the lower three
		 * quarters, inset from the edges, so the bar's row and the text
		 * are in it and the frame's outline is not. */
		const int ax0 = 8, ay0 = h / 4, ax1 = w - 8, ay1 = h - 8;
		const int aw = ax1 - ax0, ah = ay1 - ay0;
		double    rs = 0, gs = 0, bs = 0;
		long      cnt = 0;
		for (int y = ay0; y < ay1; y++)
			for (int x = ax0; x < ax1; x++) {
				const unsigned char *q =
					pic.p + ((size_t)y * (size_t)w + (size_t)x) * 3;
				rs += q[0];
				gs += q[1];
				bs += q[2];
				cnt++;
			}
		const double red   = cnt ? rs / (double)cnt : 0;
		const double green = cnt ? gs / (double)cnt : 0;
		const double blue  = cnt ? bs / (double)cnt : 0;
		/* Where the walking bar is: the brightest column of the area's
		 * middle band. */
		long best = -1;
		int  bar  = 0;
		for (int x = 0; x < aw; x++) {
			long sum = 0;
			for (int y = ay0 + ah / 2 - 4; y < ay0 + ah / 2 + 4; y++) {
				if (y < 0 || y >= h)
					continue;
				const unsigned char *q =
					pic.p + ((size_t)y * (size_t)w +
							 (size_t)(ax0 + x)) *
								3;
				sum += grey(q);
			}
			if (sum > best) {
				best = sum;
				bar  = x;
			}
		}
		pic_free(&pic);
		const char *note = "";
		if (red + green + blue < 12)
			note = "BLACK";
		else if (last && (red - lr < 0 ? lr - red : red - lr) +
							 (blue - lb < 0 ? lb - blue : blue - lb) > 3)
			note = "changing";
		printf("%6.3f  %6.1f  %6.1f  %6.1f  %4d  %s\n", t, red, green,
			   blue, bar, note);
		fflush(stdout);
		lr   = red;
		lb   = blue;
		last = true;
		n_rows++;
	}
	unlink(tmp);
	printf("%d captures in %.1f s\n", n_rows, mono() - t0);
	return 0;
}
