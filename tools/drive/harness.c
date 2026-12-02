/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The shared seam of a round's checks. round.c has the same routines written
 * into it; this file is for the stress round, which is a round of its own.
 */
#include <stdio.h>
#include <string.h>

#include "harness.h"

int   g_checks, g_failed, g_na;
Str   g_fails;
Port *g_port;
int   g_patience = 1;

bool check(const char *what, bool ok, const char *info)
{
	g_checks++;
	if (!ok) {
		g_failed++;
		str_adds(&g_fails, what);
		str_adds(&g_fails, "\n");
	}
	if (!ok || !g_quiet)
		printf("%-58s %s%s%s\n", what, ok ? "ok  " : "FAIL",
			   info && *info ? "  " : "", info && *info ? info : "");
	fflush(stdout);
	return ok;
}

void na(const char *what, const char *why)
{
	g_na++;
	if (!g_quiet)
		printf("%-58s n/a   %s\n", what, why && *why ? why : "");
	fflush(stdout);
}

void check_report(void)
{
	if (g_na)
		printf("\n%d checks, %d failed, %d not applicable here\n", g_checks,
			   g_failed, g_na);
	else
		printf("\n%d checks, %d failed\n", g_checks, g_failed);
	if (g_failed)
		printf("%s", g_fails.p ? g_fails.p : "");
}

void section(const char *name)
{
	if (!g_quiet)
		printf("\n-- %s\n", name);
	fflush(stdout);
}

double patience(void)
{
	/* --timeout stretches every wait, not only one call's reply: a wait is
	 * a fifth of it (five seconds, the default, is one), and a checker's
	 * three of those. */
	const int base = g_timeout_s > 5 ? g_timeout_s / 5 : 1;
	return (double)(base * g_patience);
}

bool until(bool (*cond)(void *), void *ud, double base)
{
	const double end = now_s() + base * patience();
	while (now_s() < end) {
		if (cond(ud))
			return true;
		sleep_s(0.05);
	}
	return false;
}

const char *state_json(void)
{
	const char *t = mcp_call(g_port, "state", "{\"live\":true}");
	return t ? t : "";
}

void state_read(State *st, const char *json)
{
	memset(st, 0, sizeof *st);
	st->raw         = json ? json : "";
	st->window_w    = json_num_at(st->raw, "window_pt", 0);
	st->scale120    = json_num_at(st->raw, "scale120", 120);
	st->margin      = json_num_at(st->raw, "grab_margin_px", 0);
	st->fps         = json_num_at(st->raw, "fps", 0);
	st->windows     = (int)json_num_at(st->raw, "windows", 0);
	st->fullscreen  = json_bool_at(st->raw, "fullscreen", false);
	st->maximized   = json_bool_at(st->raw, "maximized", false);
	st->vsync       = json_bool_at(st->raw, "vsync", false);
	st->captured    = json_bool_at(st->raw, "pointer_captured", false);
	st->text_input  = json_bool_at(st->raw, "text_input", false);
	st->validation  = json_bool_at(st->raw, "validation", false);
	/* The arrays' first numbers: a short array is a port that answered
	 * something else, and reads as nothing rather than a stale number. */
	const char *w = strstr(st->raw, "\"window_pt\":[");
	if (w && sscanf(w + strlen("\"window_pt\":["), "%lf,%lf", &st->window_w,
					&st->window_h) != 2)
		st->window_w = st->window_h = 0;
	const char *c = strstr(st->raw, "\"content_rect_pt\":[");
	if (c && sscanf(c + strlen("\"content_rect_pt\":["), "%lf,%lf,%lf,%lf",
					&st->content_x, &st->content_y, &st->content_w,
					&st->content_h) != 4)
		st->content_x = st->content_y = st->content_w = st->content_h = 0;
	const char *o = strstr(st->raw, "\"output_pt\":[");
	if (o && sscanf(o + strlen("\"output_pt\":["), "%lf,%lf", &st->out_w,
					&st->out_h) != 2)
		st->out_w = st->out_h = 0;
	const char *p = strstr(st->raw, "\"content_px\":[");
	if (p && sscanf(p + strlen("\"content_px\":["), "%lf,%lf", &st->width,
					&st->height) != 2)
		st->width = st->height = 0;
	Str t = { 0 };
	if (json_str_at(st->raw, "title", &t))
		snprintf(st->title, sizeof st->title, "%s", t.p ? t.p : "");
	t.n = 0;
	if (json_str_at(st->raw, "antialias", &t))
		snprintf(st->antialias, sizeof st->antialias, "%s", t.p ? t.p : "");
	t.n = 0;
	if (json_str_at(st->raw, "backend", &t))
		snprintf(st->backend, sizeof st->backend, "%s", t.p ? t.p : "");
	t.n = 0;
	if (json_str_at(st->raw, "renderer", &t))
		snprintf(st->renderer, sizeof st->renderer, "%s", t.p ? t.p : "");
	str_free(&t);
}

void state_now(State *st)
{
	state_read(st, state_json());
}

int controls_get(Port *p, Ctl *out, int max)
{
	const char *json = ask(p, "controls", "{}");
	int         n    = 0;
	if (!json)
		return 0;
	const char *at = json;
	while (n < max && (at = strstr(at, "{\"name\":\"")) != NULL) {
		at++;
		Ctl c;
		memset(&c, 0, sizeof c);
		Str v = { 0 };
		if (!json_str_at(at, "name", &v))
			break;
		snprintf(c.name, sizeof c.name, "%s", v.p ? v.p : "");
		v.n = 0;
		if (json_str_at(at, "label", &v))
			snprintf(c.label, sizeof c.label, "%s", v.p ? v.p : "");
		str_free(&v);
		const char *r = strstr(at, "\"rect_pt\":[");
		if (r && sscanf(r + strlen("\"rect_pt\":["), "%lf,%lf,%lf,%lf", &c.x,
						&c.y, &c.w, &c.h) != 4)
			c.w = c.h = 0;
		c.enabled = json_bool_at(at, "enabled", true);
		c.on      = json_bool_at(at, "on", false);
		out[n++]  = c;
	}
	return n;
}

const Ctl *ctl_by_name(const Ctl *c, int n, const char *name)
{
	for (int i = 0; i < n; i++)
		if (!strcmp(c[i].name, name))
			return &c[i];
	return NULL;
}

const Ctl *ctl_by_label(const Ctl *c, int n, const char *name,
						const char *label)
{
	for (int i = 0; i < n; i++)
		if (!strcmp(c[i].name, name) && !strcmp(c[i].label, label))
			return &c[i];
	return NULL;
}

void click_at(Port *p, double x, double y)
{
	char args[128];
	snprintf(args, sizeof args,
			 "{\"action\":\"click\",\"x\":%g,\"y\":%g}", x, y);
	ask(p, "pointer", "%s", args);
}

void click_ctl(Port *p, const Ctl *c)
{
	if (!c)
		return;
	click_at(p, c->x + c->w / 2.0, c->y + c->h / 2.0);
}

void tap(Port *p, const char *key)
{
	ask(p, "key", "{\"key\":\"%s\"}", key);
}

const char *events_text(Port *p, int wait_ms, const char *want)
{
	char args[256];
	if (want)
		snprintf(args, sizeof args, "{\"wait_ms\":%d,\"until\":\"%s\"}",
				 wait_ms, want);
	else
		snprintf(args, sizeof args, "{\"wait_ms\":%d}", wait_ms);
	const char *t = ask(p, "events", "%s", args);
	return t ? t : "";
}
