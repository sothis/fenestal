/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The MCP port's check, against a program running with FNL_MCP set.
 *
 *     mcp-check <name> --socket /run/user/1000/f.sock
 *     mcp-check <name> --command "ssh host fenestal-mcp"
 *
 * `name` is the environment's, as the ledger keeps it. The way in is a Unix
 * socket on this machine (--socket), or a command that speaks the port's
 * framing on its stdin and stdout (--command): `fenestal-mcp` over ssh is
 * how a program on another machine, Windows and a Mac included, is reached;
 * it is what an MCP client's `command` is, and the check is its test too.
 *
 * The program is the testbed, started by whoever set up the machine, with
 * `FNL_MCP=1` or a path in its environment and `--text-input` (the testbed
 * leaves text entry off otherwise). The check drives it as an agent would
 * -- state, keys, text, the titlebar's controls found by `controls` and
 * clicked, a capture and its geometry, the pointer, the window's knobs, the
 * GPUs on offer -- and says PASS or FAIL for each. Everything it presses it
 * releases. --no-gpu and --no-fullscreen leave out what the machine has no
 * second of.
 *
 * What it is not: the protocol's edge cases (a batch, a line too long, a
 * client that goes away), which the harness's fuzz round and a hand with
 * socat meet; this is what a client needs the port to do, run on each
 * environment. A line goes to the ledger, as `mcp` with the environment's
 * name.
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "json.h"
#include "ledger.h"
#include "mcp_client.h"

#define TIMEOUT_S 25.0

typedef struct {
	int   rfd, wfd;
	long  next_id;
	Str   buf;
	pid_t pid; /* a command's, where there is one */
} Conn;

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

/* ---- the port ----------------------------------------------------------- */

/* The words of --command: cut at spaces, the quotes that kept a word whole
 * taken off, and a Windows path's backslashes left alone. */
static int command_words(const char *command, char *store[], int max)
{
	char        buf[2000];
	static char words[32][400];
	int         n = 0;
	char       *p;
	snprintf(buf, sizeof buf, "%s", command ? command : "");
	p = buf;
	while (*p && n < max) {
		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p)
			break;
		const char quote = (*p == '"' || *p == '\'') ? *p++ : '\0';
		size_t     o     = 0;
		while (*p &&
			   (quote ? *p != quote : (*p != ' ' && *p != '\t')) &&
			   o + 1 < sizeof words[0])
			words[n][o++] = *p++;
		if (quote && *p == quote)
			p++;
		words[n][o] = '\0';
		store[n]    = words[n];
		n++;
	}
	/* An argv's end, which the caller's array has a place for. */
	store[n] = NULL;
	return n;
}

static bool conn_open(Conn *c, const char *socket_path, char *const words[])
{
	memset(c, 0, sizeof *c);
	c->rfd = c->wfd = -1;
	if (socket_path) {
		const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
		if (fd < 0)
			return false;
		struct sockaddr_un a;
		memset(&a, 0, sizeof a);
		a.sun_family = AF_UNIX;
		snprintf(a.sun_path, sizeof a.sun_path, "%s", socket_path);
		if (connect(fd, (struct sockaddr *)&a, sizeof a) != 0) {
			fprintf(stderr, "mcp-check: cannot connect %s: %s\n",
					socket_path, strerror(errno));
			close(fd);
			return false;
		}
		c->rfd = c->wfd = fd;
		return true;
	}
	if (!words || !words[0])
		return false;
	int to[2] = { -1, -1 }, back[2] = { -1, -1 };
	if (pipe(to) != 0 || pipe(back) != 0) {
		if (to[0] >= 0) {
			close(to[0]);
			close(to[1]);
		}
		return false;
	}
	const pid_t pid = fork();
	if (pid < 0) {
		close(to[0]);
		close(to[1]);
		close(back[0]);
		close(back[1]);
		return false;
	}
	if (pid == 0) {
		dup2(to[0], 0);
		dup2(back[1], 1);
		const int nul = open("/dev/null", O_WRONLY);
		if (nul >= 0)
			dup2(nul, 2);
		close(to[0]);
		close(to[1]);
		close(back[0]);
		close(back[1]);
		execvp(words[0], words);
		_exit(127);
	}
	close(to[0]);
	close(back[1]);
	c->rfd = back[0];
	c->wfd = to[1];
	c->pid = pid;
	return true;
}

/* A line from the port, its newline cut: false where it went or said
 * nothing in time. */
static bool read_line(Conn *c, Str *out)
{
	const double end = mono() + TIMEOUT_S;
	for (;;) {
		const char *nl = c->buf.p ? strchr(c->buf.p, '\n') : NULL;
		if (nl) {
			const size_t l = (size_t)(nl - c->buf.p);
			str_add(out, c->buf.p, l);
			memmove(c->buf.p, nl + 1, strlen(nl + 1) + 1);
			c->buf.n = strlen(c->buf.p);
			return true;
		}
		const double left = end - mono();
		if (left <= 0) {
			fprintf(stderr, "mcp-check: the port said nothing in %g s\n",
					TIMEOUT_S);
			return false;
		}
		struct pollfd p = { c->rfd, POLLIN, 0 };
		if (poll(&p, 1, (int)(left * 1000.0) + 1) <= 0)
			continue;
		char    chunk[65536];
		ssize_t got = c->pid > 0 ? read(c->rfd, chunk, sizeof chunk)
								 : recv(c->rfd, chunk, sizeof chunk, 0);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0) {
			fprintf(stderr, "mcp-check: the port closed\n");
			return false;
		}
		str_add(&c->buf, chunk, (size_t)got);
	}
}

/* One JSON-RPC exchange: the line written, one line read back and parsed. */
static JVal *rpc_call(Conn *c, const char *method,
					  const char *params)
{
	Str q = { 0 };
	str_addf(&q, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"method\":\"%s\"",
			 ++c->next_id, method);
	if (params)
		str_addf(&q, ",\"params\":%s", params);
	str_adds(&q, "}\n");
	size_t off = 0;
	while (off < q.n) {
		const ssize_t w = c->pid > 0
							  ? write(c->wfd, q.p + off, q.n - off)
							  : send(c->wfd, q.p + off, q.n - off, 0);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0) {
			str_free(&q);
			fprintf(stderr, "mcp-check: cannot write to the port\n");
			return NULL;
		}
		off += (size_t)w;
	}
	str_free(&q);
	/* An id below this one's answers a call that gave up waiting. */
	for (;;) {
		Str  line = { 0 };
		char errbuf[512] = "";
		if (!read_line(c, &line)) {
			str_free(&line);
			return NULL;
		}
		JVal *reply = json_parse(line.p ? line.p : "", errbuf, sizeof errbuf);
		str_free(&line);
		if (!reply) {
			fprintf(stderr, "mcp-check: not JSON (%s)\n", errbuf);
			return NULL;
		}
		const JVal *id = json_get(reply, "id");
		if (!id || id->kind != JNUM || (long)id->num >= c->next_id)
			return reply;
		json_free(reply);
	}
}

/* The tools/call's answer: its texts joined, its image's bytes, and whether
 * the program said it failed. */
static bool call(Conn *c, const char *name, const char *args, Str *text,
				 Str *png, bool *iserr)
{
	Str params = { 0 };
	str_addf(&params, "{\"name\":\"%s\",\"arguments\":%s}", name,
			 args && *args ? args : "{}");
	JVal *reply = rpc_call(c, "tools/call", params.p);
	str_free(&params);
	*iserr = true;
	if (!reply)
		return false;
	const JVal *error = json_get(reply, "error");
	if (error) {
		str_adds(text, "RPC error");
		json_free(reply);
		return true;
	}
	const JVal *res = json_get(reply, "result");
	const JVal *is  = json_get(res, "isError");
	*iserr          = is && is->kind == JBOOL && is->b;
	const JVal *content = json_get(res, "content");
	bool        first   = true;
	for (int i = 0; content && content->kind == JARR && i < content->n; i++) {
		const JVal *item = json_at(content, i);
		const JVal *type = json_get(item, "type");
		if (type && type->kind == JSTR && !strcmp(type->str, "text")) {
			const JVal *t = json_get(item, "text");
			if (t && t->kind == JSTR) {
				if (!first)
					str_adds(text, " | ");
				str_adds(text, t->str);
				first = false;
			}
		} else if (type && type->kind == JSTR &&
				   !strcmp(type->str, "image") && png) {
			const JVal *d = json_get(item, "data");
			if (d && d->kind == JSTR) {
				static const char *const ALPHA =
					"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
					"0123456789+/";
				unsigned acc = 0;
				int      bits = 0;
				for (const char *b = d->str; *b && *b != '='; b++) {
					const char *at = strchr(ALPHA, *b);
					if (!at)
						continue;
					acc = (acc << 6) | (unsigned)(at - ALPHA);
					bits += 6;
					if (bits >= 8) {
						bits -= 8;
						str_addc(png, (char)((acc >> bits) & 0xFF));
					}
				}
			}
		}
	}
	json_free(reply);
	return true;
}

static void close_conn(Conn *c)
{
	str_free(&c->buf);
	if (c->rfd >= 0)
		close(c->rfd);
	if (c->wfd >= 0 && c->wfd != c->rfd)
		close(c->wfd);
	if (c->pid > 0) {
		const double end = mono() + 5.0;
		while (mono() < end && waitpid(c->pid, NULL, WNOHANG) == 0)
			nap(0.05);
		if (waitpid(c->pid, NULL, WNOHANG) == 0)
			kill(c->pid, SIGKILL);
	}
}

/* A tool's text, the image thrown away. */
static void text_call(Conn *c, const char *name, const char *args, Str *out)
{
	bool err = false;
	out->n   = 0;
	call(c, name, args, out, NULL, &err);
}

/* ---- the checks --------------------------------------------------------- */

static int  g_passed, g_failed;
static char g_fails[64][200];
static int  g_nfails;

static void check(const char *what, bool ok, const char *info)
{
	if (ok)
		g_passed++;
	else {
		g_failed++;
		if (g_nfails < 64)
			snprintf(g_fails[g_nfails++], sizeof g_fails[0],
					 "%.180s", what);
	}
	printf("%s %s", ok ? "PASS" : "FAIL", what);
	if (!ok && info && *info)
		printf("  [%.160s]", info);
	printf("\n");
	fflush(stdout);
}

static JVal *doc_of(const Str *text)
{
	char err[256] = "";
	return json_parse(text->p ? text->p : "", err, sizeof err);
}

static void text_json(Conn *c, const char *name, const char *args, Str *out)
{
	text_call(c, name, args, out);
}

/* The control named `name`, or with that label, as this check needs it. */
typedef struct {
	char   name[32];
	char   label[64];
	double rect[4];
} Ctl;

static bool control(Conn *c, const char *name, const char *label_req, Ctl *out)
{
	Str  t = { 0 };
	text_json(c, "controls", "{}", &t);
	JVal *doc = doc_of(&t);
	str_free(&t);
	if (!doc)
		return false;
	const JVal *list  = json_get(doc, "controls");
	bool        found = false;
	for (int i = 0; list && list->kind == JARR && i < list->n && !found; i++) {
		const JVal *item = json_at(list, i);
		const JVal *nm   = json_get(item, "name");
		if (!nm || nm->kind != JSTR || strcmp(nm->str, name))
			continue;
		const JVal *lb = json_get(item, "label");
		if (label_req && (!lb || lb->kind != JSTR ||
						  strcmp(lb->str, label_req)))
			continue;
		memset(out, 0, sizeof *out);
		snprintf(out->name, sizeof out->name, "%s", nm->str);
		if (lb && lb->kind == JSTR)
			snprintf(out->label, sizeof out->label, "%s", lb->str);
		const JVal *r = json_get(item, "rect_pt");
		for (int k = 0; k < 4; k++)
			if (json_at(r, k) && json_at(r, k)->kind == JNUM)
				out->rect[k] = json_at(r, k)->num;
		found = true;
	}
	json_free(doc);
	return found;
}

static void middle(const Ctl *ctl, double *x, double *y)
{
	*x = ctl->rect[0] + ctl->rect[2] / 2.0;
	*y = ctl->rect[1] + ctl->rect[3] / 2.0;
}

/* The state's figures this check reads, its words copied out. */
typedef struct {
	bool   has_keys;
	double window_w, window_h, scale, margin;
	bool   vsync, fullscreen;
	double pointer_x, pointer_y;
	char   antialias[24];
	char   title[160];
	char   gpu[200];
	int    gpus_n;
	struct {
		char name[200];
		bool current;
	} gpus[8];
} State;

static bool state_now(Conn *c, State *s)
{
	/* Cleared first: a reply that is no JSON leaves it so, not as the
	 * caller's stack had it. */
	memset(s, 0, sizeof *s);
	Str  t = { 0 };
	text_json(c, "state", "{}", &t);
	JVal *doc = doc_of(&t);
	str_free(&t);
	if (!doc)
		return false;
	const JVal *v;
	s->has_keys = true;
	static const char *const NEEDED[] = { "backend",    "renderer",
										  "gpu",        "gpus",
										  "outputs",    "modes",
										  "title",      "pointer_pt",
										  "grab_margin_px" };
	for (size_t i = 0; i < sizeof NEEDED / sizeof NEEDED[0]; i++)
		if (!json_get(doc, NEEDED[i]))
			s->has_keys = false;
	if ((v = json_get(doc, "window_pt")) && v->kind == JARR) {
		s->window_w = json_at(v, 0) && json_at(v, 0)->kind == JNUM
						  ? json_at(v, 0)->num
						  : 0;
		s->window_h = json_at(v, 1) && json_at(v, 1)->kind == JNUM
						  ? json_at(v, 1)->num
						  : 0;
	}
	if ((v = json_get(doc, "scale120")) && v->kind == JNUM)
		s->scale = v->num;
	if ((v = json_get(doc, "grab_margin_px")) && v->kind == JNUM)
		s->margin = v->num;
	if ((v = json_get(doc, "pointer_pt")) && v->kind == JARR) {
		s->pointer_x = json_at(v, 0) && json_at(v, 0)->kind == JNUM
						   ? json_at(v, 0)->num
						   : 0;
		s->pointer_y = json_at(v, 1) && json_at(v, 1)->kind == JNUM
						   ? json_at(v, 1)->num
						   : 0;
	}
	if ((v = json_get(doc, "vsync")) && v->kind == JBOOL)
		s->vsync = v->b;
	if ((v = json_get(doc, "fullscreen")) && v->kind == JBOOL)
		s->fullscreen = v->b;
	if ((v = json_get(doc, "antialias")) && v->kind == JSTR)
		snprintf(s->antialias, sizeof s->antialias, "%s", v->str);
	if ((v = json_get(doc, "title")) && v->kind == JSTR)
		snprintf(s->title, sizeof s->title, "%s", v->str);
	if ((v = json_get(doc, "gpu")) && v->kind == JSTR)
		snprintf(s->gpu, sizeof s->gpu, "%s", v->str);
	if ((v = json_get(doc, "gpus")) && v->kind == JARR)
		for (int i = 0; i < v->n && s->gpus_n < 8; i++) {
			const JVal *g  = json_at(v, i);
			const JVal *nm = json_get(g, "name");
			const JVal *cu = json_get(g, "current");
			snprintf(s->gpus[s->gpus_n].name,
					 sizeof s->gpus[0].name, "%s",
					 nm && nm->kind == JSTR ? nm->str : "");
			s->gpus[s->gpus_n].current =
				cu && cu->kind == JBOOL && cu->b;
			s->gpus_n++;
		}
	json_free(doc);
	return true;
}

/* A PNG's size, its IHDR read. */
static bool png_size(const Str *png, int *w, int *h)
{
	const unsigned char *p = (const unsigned char *)png->p;
	if (!p || png->n < 24 || memcmp(p, "\x89PNG\r\n\x1a\n", 8) ||
		memcmp(p + 12, "IHDR", 4))
		return false;
	*w = (int)(((unsigned)p[16] << 24) | ((unsigned)p[17] << 16) |
			   ((unsigned)p[18] << 8) | p[19]);
	*h = (int)(((unsigned)p[20] << 24) | ((unsigned)p[21] << 16) |
			   ((unsigned)p[22] << 8) | p[23]);
	return true;
}

/* `needle` in the first `n` bytes of `hay`. */
static bool holds(const char *hay, size_t n, const char *needle)
{
	const size_t m = strlen(needle);
	for (size_t i = 0; m && i + m <= n; i++)
		if (!memcmp(hay + i, needle, m))
			return true;
	return false;
}

/* How many lines of `text` hold `needle`. */
static int count_lines(const char *text, const char *needle)
{
	int n = 0;
	for (const char *p = text; p && *p;) {
		const char  *nl = strchr(p, '\n');
		const size_t l  = nl ? (size_t)(nl - p) : strlen(p);
		if (holds(p, l, needle))
			n++;
		p = nl ? nl + 1 : p + l;
	}
	return n;
}

/* ---- what the port must do ---------------------------------------------- */

static void run_checks(Conn *c, bool gpu, bool fullscreen)
{
	State s;
	Str   t = { 0 };
	text_json(c, "events", "{}", &t); /* drain */

	state_now(c, &s);
	check("state has what the drop-downs list", s.has_keys, "");

	/* A key tapped is echoed, and a modifier pressed and released. */
	text_json(c, "key", "{\"key\":\"B\"}", &t);
	text_json(c, "events", "{\"wait_ms\":800}", &t);
	check("a key tapped is echoed",
		  strstr(t.p ? t.p : "", "key B press") &&
			  strstr(t.p ? t.p : "", "key B release"),
		  t.p ? t.p : "");
	text_json(c, "key", "{\"key\":\"Ctrl\",\"action\":\"press\"}", &t);
	text_json(c, "key", "{\"key\":\"Ctrl\",\"action\":\"release\"}", &t);
	text_json(c, "events", "{\"wait_ms\":800}", &t);
	check("a modifier pressed and released",
		  strstr(t.p ? t.p : "", "LCtrl press") &&
			  strstr(t.p ? t.p : "", "LCtrl release"),
		  t.p ? t.p : "");

	/* Text typed, one event a character. */
	text_json(c, "text", "{\"text\":\"héllo ✓\"}", &t);
	const bool typed = t.p && !strncmp(t.p, "typed 7", 7);
	text_json(c, "events", "{\"wait_ms\":800}", &t);
	check("text typed, one event a character",
		  typed && count_lines(t.p ? t.p : "", "EV text") == 7,
		  t.p ? t.p : "");

	/* The antialiasing drop-down, found by `controls`. */
	Ctl box;
	if (control(c, "aa", NULL, &box)) {
		double x, y;
		char   args[160];
		middle(&box, &x, &y);
		snprintf(args, sizeof args,
				 "{\"action\":\"click\",\"x\":%g,\"y\":%g}", x, y);
		text_json(c, "pointer", args, &t);
		nap(0.5);
		Ctl row;
		if (control(c, "aa_row", "FSAA", &row)) {
			double rx, ry;
			middle(&row, &rx, &ry);
			snprintf(args, sizeof args,
					 "{\"action\":\"click\",\"x\":%g,\"y\":%g}", rx, ry);
			text_json(c, "pointer", args, &t);
			nap(0.8);
		}
		state_now(c, &s);
		check("a pick in a drop-down from `controls`",
			  !strcmp(s.antialias, "fsaa"), s.antialias);
		snprintf(args, sizeof args,
				 "{\"action\":\"click\",\"x\":%g,\"y\":%g}", x, y);
		text_json(c, "pointer", args, &t);
		nap(0.5);
		if (control(c, "aa_row", "No AA", &row)) {
			double rx, ry;
			middle(&row, &rx, &ry);
			snprintf(args, sizeof args,
					 "{\"action\":\"click\",\"x\":%g,\"y\":%g}", rx, ry);
			text_json(c, "pointer", args, &t);
			nap(0.8);
		}
		state_now(c, &s);
		check("and back to none", !strcmp(s.antialias, "none"), "");
	} else
		check("controls lists the antialiasing box", false, "");

	/* The frame-rate spinner: click its digits, type a number, Return; a
	 * wheel notch over it steps the cap; and back to what it was. */
	state_now(c, &s);
	const bool was_vsync = s.vsync;
	text_json(c, "window", "{\"vsync\":false}", &t);
	nap(0.8);
	Ctl fbox;
	if (control(c, "fps", NULL, &fbox)) {
		char before[64];
		snprintf(before, sizeof before, "%.24s",
				 fbox.label[0] ? fbox.label : "360");
		const double cx = fbox.rect[0] + fbox.rect[2] * 0.25;
		const double cy = fbox.rect[1] + fbox.rect[3] / 2.0;
		char         args[160];
		snprintf(args, sizeof args,
				 "{\"action\":\"click\",\"x\":%g,\"y\":%g}", cx, cy);
		text_json(c, "pointer", args, &t);
		text_json(c, "text", "{\"text\":\"42\"}", &t);
		text_json(c, "key", "{\"key\":\"Return\"}", &t);
		nap(0.5);
		Ctl        after;
		const bool got42 = control(c, "fps", NULL, &after);
		check("the frame-rate spinner takes an integer",
			  got42 && !strcmp(after.label, "42"),
			  got42 ? after.label : "no fps control");
		double x, y;
		middle(&fbox, &x, &y);
		snprintf(args, sizeof args,
				 "{\"action\":\"scroll\",\"x\":%g,\"y\":%g,\"dy\":-1}", x,
				 y);
		text_json(c, "pointer", args, &t);
		nap(0.5);
		const bool got43 = control(c, "fps", NULL, &after);
		check("a wheel notch over the spinner steps it",
			  got43 && !strcmp(after.label, "43"),
			  got43 ? after.label : "no fps control");
		snprintf(args, sizeof args,
				 "{\"action\":\"scroll\",\"x\":%g,\"y\":%g,\"dy\":1}", x,
				 y);
		text_json(c, "pointer", args, &t);
		nap(0.5);
		snprintf(args, sizeof args,
				 "{\"action\":\"click\",\"x\":%g,\"y\":%g}", cx, cy);
		text_json(c, "pointer", args, &t);
		char targs[96];
		snprintf(targs, sizeof targs, "{\"text\":\"%.24s\"}", before);
		text_json(c, "text", targs, &t);
		text_json(c, "key", "{\"key\":\"Return\"}", &t);
		nap(0.5);
	} else
		check("controls lists the frame-rate spinner", false, "");
	if (was_vsync) {
		text_json(c, "window", "{\"vsync\":true}", &t);
		nap(0.8);
	}

	/* The vsync checkbox is the knob: a click flips it, a second back. */
	Ctl vbox;
	if (control(c, "vsync", NULL, &vbox)) {
		state_now(c, &s);
		const bool was = s.vsync;
		double     x, y;
		char       args[160];
		middle(&vbox, &x, &y);
		snprintf(args, sizeof args,
				 "{\"action\":\"click\",\"x\":%g,\"y\":%g}", x, y);
		text_json(c, "pointer", args, &t);
		nap(0.8);
		state_now(c, &s);
		check("a click on the vsync box flips vsync", s.vsync != was, "");
		text_json(c, "pointer", args, &t);
		nap(0.8);
		state_now(c, &s);
		check("and back", s.vsync == was, "");
	} else
		check("controls lists the vsync box", false, "");
	text_json(c, "window", "{\"antialias\":\"mlaa\"}", &t);
	nap(0.8);
	state_now(c, &s);
	check("window sets the antialiasing", !strcmp(s.antialias, "mlaa"), "");
	text_json(c, "window", "{\"antialias\":\"none\"}", &t);
	nap(0.5);

	/* A capture, its size the window's and the grab ring's, and a crop. */
	Str  png = { 0 };
	bool err = false;
	call(c, "capture", "{\"max_width\":0}", &t, &png, &err);
	check("capture", png.n > 0 && !err, t.p ? t.p : "");
	if (png.n) {
		int w = 0, h = 0;
		state_now(c, &s);
		const double sc  = s.scale / 120.0;
		const int    gr  = (int)s.margin;
		const bool   ok  = png_size(&png, &w, &h) &&
						 abs(w - (int)(s.window_w * sc + 0.5) - 2 * gr) <= 3 &&
						 abs(h - (int)(s.window_h * sc + 0.5) - 2 * gr) <= 3;
		check("the frame is the window and its grab ring", ok, "");
		Str  txt = { 0 }, png2 = { 0 };
		bool e2  = false;
		call(c, "capture",
			 "{\"max_width\":0,\"region\":{\"x\":0,\"y\":0,\"w\":200,"
			 "\"h\":60}}",
			 &txt, &png2, &e2);
		int cw = 0, ch = 0;
		check("capture crops to a region",
			  png2.n > 0 && png_size(&png2, &cw, &ch) && cw == 200 &&
				  ch == 60,
			  "");
		str_free(&txt);
		str_free(&png2);
	}
	str_free(&png);

	/* The pointer where it was put, and its buttons. */
	text_json(c, "pointer", "{\"action\":\"move\",\"x\":300,\"y\":300}", &t);
	nap(0.5);
	state_now(c, &s);
	check("the pointer is where it was put",
		  fabs(s.pointer_x - 300) < 3 && fabs(s.pointer_y - 300) < 3, "");
	text_json(c, "events", "{}", &t);
	text_json(c, "pointer", "{\"action\":\"click\",\"x\":300,\"y\":300}",
			  &t);
	text_json(c, "pointer", "{\"action\":\"click\",\"x\":300,\"y\":300}",
			  &t);
	text_json(c, "events", "{\"wait_ms\":800}", &t);
	check("two clicks are not a double-click",
		  !strstr(t.p ? t.p : "", "(click 2)") &&
			  count_lines(t.p ? t.p : "", "press") == 2,
		  t.p ? t.p : "");
	text_json(c, "window", "{\"release_pointer\":true}", &t);
	text_json(c, "pointer",
			  "{\"action\":\"click\",\"x\":300,\"y\":300,\"count\":2}", &t);
	text_json(c, "events", "{\"wait_ms\":800}", &t);
	check("count 2 is one", strstr(t.p ? t.p : "", "(click 2)") != NULL,
		  "");
	text_json(c, "window", "{\"release_pointer\":true}", &t);
	text_json(c, "pointer",
			  "{\"action\":\"scroll\",\"x\":300,\"y\":300,\"dy\":2}", &t);
	text_json(c, "events", "{\"wait_ms\":800}", &t);
	check("a scroll arrives", strstr(t.p ? t.p : "", "scroll") != NULL, "");
	text_json(c, "pointer",
			  "{\"action\":\"drag\",\"x\":300,\"y\":300,\"to_x\":500,"
			  "\"to_y\":400,\"steps\":6}",
			  &t);
	check("a drag runs", t.p && !strncmp(t.p, "drag", 4), t.p ? t.p : "");
	text_json(c, "window", "{\"release_pointer\":true}", &t);

	/* The window's knobs. */
	text_json(c, "window", "{\"title\":\"mcp-check\"}", &t);
	nap(0.5);
	state_now(c, &s);
	check("the title is set", !strcmp(s.title, "mcp-check"), s.title);
	if (fullscreen) {
		text_json(c, "window", "{\"fullscreen\":true}", &t);
		nap(1.5);
		state_now(c, &s);
		check("fullscreen on", s.fullscreen, "");
		text_json(c, "window", "{\"fullscreen\":false}", &t);
		nap(1.5);
		state_now(c, &s);
		check("and off", !s.fullscreen, "");
	}
	text_json(c, "window", "{\"antialias\":\"taau\"}", &t);
	text_json(c, "events",
			  "{\"wait_ms\":3000,\"until\":\"antialias taau\"}", &t);
	check("events waits for a line that holds a text",
		  strstr(t.p ? t.p : "", "antialias taau") != NULL, "");
	text_json(c, "window", "{\"antialias\":\"none\"}", &t);

	/* A move to another GPU, a capture after it, and back. */
	if (gpu) {
		State s0;
		state_now(c, &s0);
		for (int i = 0; i < s0.gpus_n; i++) {
			if (s0.gpus[i].current || strstr(s0.gpus[i].name, "llvmpipe"))
				continue;
			char args[64];
			snprintf(args, sizeof args, "{\"gpu\":%d}", i);
			text_json(c, "window", args, &t);
			nap(4.0);
			state_now(c, &s);
			check("a move to the other GPU",
				  !strcmp(s.gpu, s0.gpus[i].name), s.gpu);
			Str  txt = { 0 }, png2 = { 0 };
			bool e   = false;
			call(c, "capture", "{\"max_width\":400}", &txt, &png2, &e);
			check("and a capture after it", png2.n > 0 && !e, "");
			str_free(&txt);
			str_free(&png2);
			int back = -1;
			for (int k = 0; k < s0.gpus_n && back < 0; k++)
				if (s0.gpus[k].current)
					back = k;
			if (back >= 0) {
				snprintf(args, sizeof args, "{\"gpu\":%d}", back);
				text_json(c, "window", args, &t);
				nap(4.0);
			}
		}
	}
	str_free(&t);
}

int main(int argc, char **argv)
{
	const char *name = NULL, *sock = NULL, *cmd = NULL;
	bool        gpu = true, fullscreen = true;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--socket") && i + 1 < argc)
			sock = argv[++i];
		else if (!strcmp(argv[i], "--command") && i + 1 < argc)
			cmd = argv[++i];
		else if (!strcmp(argv[i], "--no-gpu"))
			gpu = false;
		else if (!strcmp(argv[i], "--no-fullscreen"))
			fullscreen = false;
		else if (argv[i][0] != '-' && !name)
			name = argv[i];
		else {
			fprintf(stderr, "mcp-check: %s is not an option (--socket, "
							"--command, --no-gpu, --no-fullscreen)\n",
					argv[i]);
			return 2;
		}
	}
	if (!name || (!sock == !cmd)) {
		fprintf(stderr, "mcp-check: an environment's name and one of "
						"--socket and --command\n");
		return 2;
	}
	Conn  c;
	char *words[33] = { NULL };
	const int nw = cmd ? command_words(cmd, words, 32) : 0;
	if (!conn_open(&c, sock, nw ? words : NULL)) {
		fprintf(stderr, "mcp-check: no port\n");
		return 2;
	}
	JVal *init = rpc_call(&c, "initialize",
					 "{\"protocolVersion\":\"2025-06-18\","
					 "\"capabilities\":{},\"clientInfo\":{\"name\":"
					 "\"mcp_check\",\"version\":\"1\"}}");
	if (!init) {
		fprintf(stderr, "mcp-check: the port answered no initialize\n");
		close_conn(&c);
		return 2;
	}
	json_free(init);
	run_checks(&c, gpu, fullscreen);
	close_conn(&c);
	printf("%d of %d passed\n", g_passed, g_passed + g_failed);
	Str extra = { 0 };
	/* The ledger's fields as ledger.h has them and status.c reads them:
	 * `failed` a count, `fails` the names. */
	str_addf(&extra,
			 "\"result\": \"%s\", \"checks\": %d, \"failed\": %d, "
			 "\"fails\": [",
			 g_failed ? "fail" : "pass", g_passed + g_failed, g_failed);
	for (int i = 0; i < g_nfails; i++) {
		if (i)
			str_adds(&extra, ", ");
		str_adds(&extra, "\"");
		for (const char *p = g_fails[i]; *p; p++) {
			if (*p == '"' || *p == '\\')
				str_addc(&extra, '\\');
			str_addc(&extra, *p);
		}
		str_adds(&extra, "\"");
	}
	str_adds(&extra, "]");
	(void)ledger_append("mcp", name, "release", extra.p);
	str_free(&extra);
	return g_failed ? 1 : 0;
}
