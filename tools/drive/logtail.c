/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A program's stderr followed as it is written (logtail.h).
 */
#include "logtail.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "mcp_client.h"

static double mono(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

void logtail_open(LogTail *t, Env *e)
{
	memset(t, 0, sizeof *t);
	t->e = e;
}

void logtail_close(LogTail *t)
{
	str_free(&t->pend);
	memset(t, 0, sizeof *t);
}

void logtail_poll(LogTail *t, LogLine fn, void *ctx)
{
	if (!t->e)
		return;
	Str got = { 0 };
	if (!env_log_from(t->e, t->off, &got) || got.n == 0) {
		str_free(&got);
		return;
	}
	t->off += (long)got.n;
	/* The cut line of the last fetch is joined to this fetch's first. */
	Str buf = { 0 };
	if (t->pend.n)
		str_add(&buf, t->pend.p, t->pend.n);
	str_add(&buf, got.p, got.n);
	str_free(&got);
	const double now   = mono();
	size_t       start = 0;
	for (size_t i = 0; i < buf.n; i++) {
		if (buf.p[i] != '\n')
			continue;
		/* A Windows relay writes CRLF; the line is what is between. */
		size_t e = i;
		if (e > start && buf.p[e - 1] == '\r')
			e--;
		char         line[4096];
		const size_t l = e - start;
		snprintf(line, sizeof line, "%.*s",
				 (int)(l < sizeof line - 1 ? l : sizeof line - 1),
				 buf.p + start);
		fn(ctx, line, now);
		start = i + 1;
	}
	t->pend.n = 0;
	if (start < buf.n)
		str_add(&t->pend, buf.p + start, buf.n - start);
	str_free(&buf);
}
