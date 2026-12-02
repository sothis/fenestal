/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * What every check in a round shares: the check itself, the port's patience,
 * a state read as the fields the checks ask for, and the titlebar's controls
 * as rectangles. round.c carries its own copy of these until the two rounds
 * are one; the stress round (tools/drive/stress.c) is built on this one.
 */
#ifndef FNL_DRIVE_HARNESS_H
#define FNL_DRIVE_HARNESS_H

#include <stdbool.h>

#include "mcp_client.h"

extern int  g_checks, g_failed, g_na;
extern Str  g_fails;
extern Port *g_port;
/* A checker tree answers several times as slowly as a release one. */
extern int  g_patience;

/* One check; false is a failure, printed at once and counted. */
bool check(const char *what, bool ok, const char *info);
/* A check this place cannot ask, and why: counted apart, never as a pass. */
void na(const char *what, const char *why);
void section(const char *name);
/* Print the total and the failures, as a round ends with them. */
void check_report(void);

/* A wait's stretch: --timeout's fifth, times the tree's patience. */
double patience(void);
bool   until(bool (*cond)(void *), void *ud, double base);

/* The window's state, asked of `g_port` and kept where a check can read it. */
const char *state_json(void);

typedef struct {
	const char *raw;
	double      window_w, window_h;
	double      content_x, content_y, content_w, content_h;
	double      scale120, margin;
	double      out_w, out_h;
	double      fps;
	int         windows;
	double      width, height;
	bool        fullscreen, maximized, vsync, captured, text_input, drawn;
	bool        validation;
	char        antialias[16];
	char        title[128];
	char        backend[32];
	char        renderer[32];
} State;

void state_read(State *st, const char *json);
void state_now(State *st);

/* What the titlebar lists: the window buttons and the library's own, and the
 * rows of a drop-down while one is open. */
typedef struct {
	char   name[24];
	char   label[64];
	double x, y, w, h;
	bool   on, enabled;
} Ctl;

#define CTL_MAX 64

int          controls_get(Port *p, Ctl *out, int max);
const Ctl   *ctl_by_name(const Ctl *c, int n, const char *name);
const Ctl   *ctl_by_label(const Ctl *c, int n, const char *name,
						  const char *label);
void         click_at(Port *p, double x, double y);
void         click_ctl(Port *p, const Ctl *c);
void         tap(Port *p, const char *key);
const char  *events_text(Port *p, int wait_ms, const char *want);

#endif /* FNL_DRIVE_HARNESS_H */
