/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * On a bare machine, as root: what its display is scanning out, sampled as
 * fast as kms_grab (tools/drive/kms_grab.c, beside this file there) can
 * read it, each capture one line -- the time, the mean red, green and blue
 * of the frame and the brightest column of its middle band -- for a look at
 * what the screen shows across a move (DESIGN *The veil*). A black frame
 * says so.
 *
 *     screen-means <seconds> [--grab <path>] [kms_grab's own words...]
 *
 * The grab is ./kms_grab beside this program unless --grab names another;
 * the machine has the two files copied together.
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

typedef struct {
	char  *p;
	size_t n, cap;
} Buf;

static void buf_add(Buf *b, const char *s, size_t n)
{
	/* No storage is a buffer to grow whatever its count says: -fanalyzer
	 * does not tie `cap` to `p`. */
	if (!b->p || b->n + n + 1 > b->cap) {
		size_t cap = b->cap ? b->cap : 1 << 20;
		while (cap < b->n + n + 1)
			cap *= 2;
		char *q = realloc(b->p, cap);
		if (!q) {
			fprintf(stderr, "screen-means: out of memory\n");
			exit(1);
		}
		b->p   = q;
		b->cap = cap;
	}
	memcpy(b->p + b->n, s, n);
	b->n += n;
	b->p[b->n] = '\0';
}

static double mono(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/* `argv` run with both streams captured, no more than `timeout` seconds
 * before it is killed. Returns false where the deadline passed; `rc` is the
 * program's status otherwise. */
static bool run_capture(char *const argv[], double timeout, Buf *out,
						Buf *err, int *rc)
{
	out->n = out->cap = err->n = err->cap = 0;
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
	char   buf[65536];
	bool   open_o = true, open_e = true, timed = false;
	double end    = mono() + timeout;
	while (open_o || open_e) {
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
		if (got == 0)
			continue;
		if (open_o && FD_ISSET(outp[0], &set)) {
			const ssize_t n = read(outp[0], buf, sizeof buf);
			if (n > 0)
				buf_add(out, buf, (size_t)n);
			else
				open_o = false;
		}
		if (open_e && FD_ISSET(errp[0], &set)) {
			const ssize_t n = read(errp[0], buf, sizeof buf);
			if (n > 0)
				buf_add(err, buf, (size_t)n);
			else
				open_e = false;
		}
	}
	close(outp[0]);
	close(errp[0]);
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	if (!out->p)
		buf_add(out, "", 0);
	if (!err->p)
		buf_add(err, "", 0);
	*rc = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
	return !timed;
}

/* The picture at the PPM's own bytes: the means of every eighth pixel of
 * every eighth row, and the brightest column of the middle band in steps of
 * eight. False where the file is not a P6 of w*h pixels. */
static bool ppm_means(const Buf *s, double *red, double *green, double *blue,
					  int *bar)
{
	/* The header, a line each: P6, width height, maxval; then the bytes.
	 * Split by line and not by whitespace, which would take a first byte
	 * of 9-13 or 32 for part of the header. */
	const char *nl1 = memchr(s->p, '\n', s->n);
	if (!nl1 || nl1 - s->p < 2 || strncmp(s->p, "P6", 2) != 0)
		return false;
	const char  *h2   = nl1 + 1;
	const char  *nl2  = memchr(h2, '\n', s->n - (size_t)(h2 - s->p));
	if (!nl2)
		return false;
	const char *h3  = nl2 + 1;
	const char *nl3 = memchr(h3, '\n', s->n - (size_t)(h3 - s->p));
	if (!nl3)
		return false;
	int w = 0, h = 0;
	if (sscanf(h2, "%d %d", &w, &h) != 2 || w <= 0 || h <= 0)
		return false;
	const unsigned char *px   = (const unsigned char *)nl3 + 1;
	const size_t into = (size_t)(px - (const unsigned char *)s->p);
	size_t       have = s->n - into;
	const size_t want = (size_t)w * (size_t)h * 3;
	if (have > want)
		have = want;
	double rs = 0, gs = 0, bs = 0;
	long   n = 0;
	for (int y = 0; y < h; y += 8) {
		if ((size_t)(y + 1) * (size_t)w * 3 > have)
			break;
		const unsigned char *row = px + (size_t)y * (size_t)w * 3;
		for (int x = 0; x < w; x += 8) {
			if ((size_t)(x + 1) * 3 > (size_t)w * 3)
				break;
			rs += row[x * 3];
			gs += row[x * 3 + 1];
			bs += row[x * 3 + 2];
			n++;
		}
	}
	if (!n)
		return false;
	*red   = rs / (double)n;
	*green = gs / (double)n;
	*blue  = bs / (double)n;
	/* The brightest column of the middle band, in steps of 8 columns. */
	const int            midy = h / 2;
	const unsigned char *mid  = px + (size_t)midy * (size_t)w * 3;
	long                 best = -1;
	int                  at   = 0;
	for (int x = 0; x < w; x += 8) {
		if ((size_t)(midy + 1) * (size_t)w * 3 > have ||
			(size_t)(x + 1) * 3 > (size_t)w * 3)
			break;
		const long sum = (long)mid[x * 3] + mid[x * 3 + 1] + mid[x * 3 + 2];
		if (sum > best) {
			best = sum;
			at   = x;
		}
	}
	*bar = at;
	return true;
}

static void usage(void)
{
	fprintf(stderr,
			"On a bare machine, as root: what its display is scanning out,\n"
			"sampled as fast as kms_grab can read it, each capture one\n"
			"line: the time, the mean red, green and blue of the frame and\n"
			"the brightest column of its middle band.\n"
			"\n"
			"    screen-means <seconds> [--grab <path>] [kms_grab's words...]\n");
	exit(1);
}

int main(int argc, char **argv)
{
	double      seconds = 10.0;
	const char *grab    = NULL;
	char       *extra[32];
	int         nextra = 0, first = 1;
	if (argc > 1 && argv[1][0] != '-') {
		seconds = atof(argv[1]);
		first   = 2;
	}
	for (int i = first; i < argc; i++) {
		if (!strcmp(argv[i], "--grab") && i + 1 < argc)
			grab = argv[++i];
		else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help"))
			usage();
		else if (nextra < 31)
			extra[nextra++] = argv[i];
	}
	char beside[1024];
	if (!grab) {
		/* Beside this program when the two are copied together, else the
		 * tree's build directory, which is where this one runs from. */
		char self[1024];
		const ssize_t l = readlink("/proc/self/exe", self, sizeof self - 1);
		if (l > 0) {
			self[l]        = '\0';
			char *slash    = strrchr(self, '/');
			if (slash)
				*slash = '\0';
			snprintf(beside, sizeof beside, "%.900s/kms_grab", self);
			grab = beside;
		} else {
			grab = "./kms_grab";
		}
	}

	char *cmd[40];
	int   nc    = 0;
	cmd[nc++]   = (char *)grab;
	for (int i = 0; i < nextra && nc < 39; i++)
		cmd[nc++] = extra[i];
	cmd[nc] = NULL;

	const double t0 = mono();
	printf("   t     red   green    blue   bar  note\n");
	fflush(stdout);
	bool   last    = false;
	double lr = 0, lb = 0;
	int    decoded = 0;
	while (mono() - t0 < seconds) {
		const double t = mono() - t0;
		Buf o = { 0 }, e = { 0 };
		int rc = 0;
		if (!run_capture(cmd, 30.0, &o, &e, &rc)) {
			/* A grab blocked in the driver is no sample: said, and the
			 * next one tried, rather than the tool sitting past its
			 * seconds. */
			printf("%6.3f  (no capture: the grab timed out)\n", t);
			fflush(stdout);
			free(o.p);
			free(e.p);
			continue;
		}
		double red = 0, green = 0, blue = 0;
		int    bar = 0;
		if (rc != 0 || !ppm_means(&o, &red, &green, &blue, &bar)) {
			/* The stderr's last part, as strip() then [-60:] takes it. */
			size_t at = 0, l = e.n;
			while (l && strchr(" \t\r\n", e.p[l - 1]))
				l--;
			while (at < l && strchr(" \t\r\n", e.p[at]))
				at++;
			e.p[l]           = '\0';
			const char *tail = e.p + at + (l - at > 60 ? l - at - 60 : 0);
			printf("%6.3f  (no capture: %s)\n", t, tail);
			fflush(stdout);
			free(o.p);
			free(e.p);
			continue;
		}
		const char *note = "";
		if (red + green + blue < 12)
			note = "BLACK";
		else if (last && (red - lr < 0 ? lr - red : red - lr) +
							 (blue - lb < 0 ? lb - blue : blue - lb) > 3)
			note = "changing";
		printf("%6.3f  %6.1f  %6.1f  %6.1f  %4d  %s\n", t, red, green,
			   blue, bar, note);
		fflush(stdout);
		lr    = red;
		lb    = blue;
		last  = true;
		decoded++;
		free(o.p);
		free(e.p);
	}
	/* Nothing read is not a run that saw a black screen: it is no run at
	 * all, and says so to whoever started it. */
	if (!decoded) {
		fprintf(stderr, "screen-means: no capture was read\n");
		return 1;
	}
	return 0;
}
