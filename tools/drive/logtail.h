/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A program's stderr followed as it is written: the whole lines it has
 * said since the last look, read out of the log here or fetched from the
 * machine as a tail (env_log_from()), so that a sweep can see the program
 * speak while it runs -- the border row's --frame-times lines, and the
 * bench's measuring markers. testbed.py reads the program's stderr on a
 * thread for the same reason; here the wait that would otherwise sleep
 * does the reading.
 */
#ifndef FNL_DRIVE_LOGTAIL_H
#define FNL_DRIVE_LOGTAIL_H

#include <stdbool.h>

#include "env.h"

typedef struct {
	Env *e;
	long off;  /* bytes of the log taken so far */
	Str  pend; /* a line the last fetch cut in half */
} LogTail;

/* Called with each whole line, and when it was read. */
typedef void (*LogLine)(void *ctx, const char *line, double t);

void logtail_open(LogTail *t, Env *e);
void logtail_poll(LogTail *t, LogLine fn, void *ctx);
void logtail_close(LogTail *t);

#endif /* FNL_DRIVE_LOGTAIL_H */
