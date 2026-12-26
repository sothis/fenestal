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
 * leaves text entry off otherwise), and `--pads` for the pad's checks,
 * which are skipped without it. The check drives it as an agent would
 * -- state, keys, text, the titlebar's controls found by `controls` and
 * clicked, a capture and its geometry, the pointer, a touchscreen's
 * contacts, a pad of the port's, the window's knobs, the GPUs on offer --
 * and says PASS or FAIL for each, or SKIP with the reason where the program
 * cannot be asked: a pad's events go to the window with the focus. A
 * touch check assumes the first contact is the pointer, as it is unless
 * the testbed was given `--no-touch-pointer`. Everything it presses it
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
	bool   vsync, fullscreen, active;
	double pointer_x, pointer_y;
	double content[4]; /* content_rect_pt: x, y, w, h */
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
	if ((v = json_get(doc, "active")) && v->kind == JBOOL)
		s->active = v->b;
	if ((v = json_get(doc, "content_rect_pt")) && v->kind == JARR)
		for (int k = 0; k < 4; k++)
			if (json_at(v, k) && json_at(v, k)->kind == JNUM)
				s->content[k] = json_at(v, k)->num;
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

/* ---- touch and pads ------------------------------------------------------ */

/* A check this program could not ask here, said with the reason and
 * counted neither way. */
static void skip(const char *what, const char *why)
{
	printf("SKIP %s  [%s]\n", what, why);
	fflush(stdout);
}

/* The events up to the first line that holds `until`, and those the same
 * frame posted with it. The port's word that it did not come is cut off: it
 * quotes the text waited for, and would be counted as the event. */
static void events_until(Conn *c, const char *until, Str *t)
{
	char args[160];
	snprintf(args, sizeof args, "{\"wait_ms\":3000,\"until\":\"%s\"}", until);
	text_json(c, "events", args, t);
	for (char *at = t->p; at && (at = strstr(at, "(no event with '")); at++)
		if (at == t->p || at[-1] == '\n') {
			*at  = '\0';
			t->n = (size_t)(at - t->p);
			break;
		}
}

/* The events until `n` lines hold `needle`, or 3 s: `events` answers with
 * what it holds once a frame's batch is in, so lines of input sent in
 * several calls -- two clicks the port spaces past the double-click
 * interval -- may come in two answers, the later one echoed only when the
 * program next polls. */
static void events_lines(Conn *c, const char *needle, int n, Str *out)
{
	Str          one = { 0 };
	const double end = mono() + 3.0;
	out->n           = 0;
	if (out->p)
		out->p[0] = '\0';
	while (count_lines(out->p ? out->p : "", needle) < n && mono() < end) {
		text_json(c, "events", "{\"wait_ms\":500}", &one);
		if (one.p && one.n && strcmp(one.p, "no events") != 0)
			str_add(out, one.p, one.n);
	}
	str_free(&one);
}

/* A point on the library's titlebar that no control covers: the middle of
 * the widest stretch between them, the grab margin off either end. */
static bool bar_spot(Conn *c, const State *s, double *x, double *y)
{
	const double bar_h = s->content[1];
	if (bar_h < 10.0 || s->window_w < 100.0)
		return false;
	double l[64], r[64];
	int    n = 0;
	Str    t = { 0 };
	text_json(c, "controls", "{}", &t);
	JVal *doc = doc_of(&t);
	str_free(&t);
	const JVal *list = doc ? json_get(doc, "controls") : NULL;
	for (int i = 0; list && list->kind == JARR && i < list->n && n < 64; i++) {
		const JVal *rc = json_get(json_at(list, i), "rect_pt");
		double      v[4] = { 0, 0, 0, 0 };
		for (int k = 0; k < 4; k++)
			if (json_at(rc, k) && json_at(rc, k)->kind == JNUM)
				v[k] = json_at(rc, k)->num;
		if (v[1] < bar_h && v[2] > 0.0) {
			l[n]   = v[0];
			r[n++] = v[0] + v[2];
		}
	}
	json_free(doc);
	/* Sorted by their left edges, a handful of them. */
	for (int i = 1; i < n; i++)
		for (int k = i; k > 0 && l[k - 1] > l[k]; k--) {
			const double tl = l[k], tr = r[k];
			l[k]     = l[k - 1];
			r[k]     = r[k - 1];
			l[k - 1] = tl;
			r[k - 1] = tr;
		}
	double from = 10.0, best = 0.0;
	for (int i = 0; i <= n; i++) {
		const double to = i < n ? l[i] : s->window_w - 10.0;
		if (to - from > best) {
			best = to - from;
			*x   = (from + to) / 2.0;
		}
		if (i < n && r[i] > from)
			from = r[i];
	}
	*y = bar_h / 2.0;
	return best >= 20.0;
}

/* The touchscreen as the library takes one from a backend: a tap is a
 * contact and the pointer's click, a second contact is no pointer, a
 * cancel releases the press, and a contact on the titlebar is the
 * library's. Not what a window server does to a finger: that is the
 * stress round's touch section, on the bare machines. */
static void check_touch(Conn *c)
{
	State s;
	Str   t = { 0 };
	char  args[200];
	text_json(c, "window", "{\"release_pointer\":true}", &t);
	state_now(c, &s);
	if (s.content[2] < 300.0 || s.content[3] < 100.0) {
		skip("touch", "no content area to touch");
		str_free(&t);
		return;
	}
	const double cx = s.content[0] + s.content[2] / 2.0;
	const double cy = s.content[1] + s.content[3] / 2.0;
	/* Past the double-click interval from the pointer's last click. */
	nap(0.6);
	text_json(c, "events", "{}", &t);

	snprintf(args, sizeof args, "{\"action\":\"tap\",\"x\":%g,\"y\":%g}", cx,
			 cy);
	text_json(c, "touch", args, &t);
	const bool tapped = t.p && strstr(t.p, "done");
	events_until(c, "button left release", &t);
	const char *e = t.p ? t.p : "";
	check("a tap is one touch down and one touch up",
		  tapped && count_lines(e, "touch down 0 ") == 1 &&
			  count_lines(e, "touch up 0 ") == 1,
		  e);
	check("and the pointer's one press and one release",
		  count_lines(e, "button left press") == 1 &&
			  count_lines(e, "button left release") == 1,
		  e);
	nap(0.6);

	/* Two contacts: the second moves as itself and is no pointer. */
	static const char *const TWO[] = { "down", "down", "move", "up", "up" };
	static const int TWO_ID[]      = { 0, 1, 1, 1, 0 };
	const double TWO_X[] = { -80, 80, 120, 120, -80 };
	const double TWO_Y[] = { 0, 0, 20, 20, 0 };
	for (int i = 0; i < 5; i++) {
		snprintf(args, sizeof args,
				 "{\"action\":\"%s\",\"id\":%d,\"x\":%g,\"y\":%g}",
				 TWO[i], TWO_ID[i], cx + TWO_X[i], cy + TWO_Y[i]);
		text_json(c, "touch", args, &t);
		nap(0.05);
	}
	events_until(c, "button left release", &t);
	e = t.p ? t.p : "";
	check("two contacts are two, by their ids",
		  count_lines(e, "touch down 0 ") == 1 &&
			  count_lines(e, "touch down 1 ") == 1 &&
			  count_lines(e, "touch up ") == 2,
		  e);
	check("the second moves as itself", count_lines(e, "touch move 1 ") >= 1,
		  e);
	check("and is not the pointer", count_lines(e, "button left press") == 1,
		  e);
	nap(0.6);

	/* A cancel ends the contact and lets go of the pointer's press. */
	snprintf(args, sizeof args, "{\"action\":\"down\",\"x\":%g,\"y\":%g}", cx,
			 cy);
	text_json(c, "touch", args, &t);
	nap(0.1);
	snprintf(args, sizeof args, "{\"action\":\"cancel\",\"x\":%g,\"y\":%g}",
			 cx, cy);
	text_json(c, "touch", args, &t);
	events_until(c, "button left release", &t);
	e = t.p ? t.p : "";
	check("a cancel ends the contact, and no up",
		  count_lines(e, "touch cancel 0 ") == 1 &&
			  count_lines(e, "touch up ") == 0,
		  e);
	check("and releases the pointer's press",
		  count_lines(e, "button left release") == 1, e);
	nap(0.6);

	/* A drag: its moves, then the lift. */
	snprintf(args, sizeof args,
			 "{\"action\":\"drag\",\"x\":%g,\"y\":%g,\"to_x\":%g,"
			 "\"to_y\":%g,\"steps\":6}",
			 cx - 100, cy, cx + 100, cy + 50);
	text_json(c, "touch", args, &t);
	events_until(c, "button left release", &t);
	e = t.p ? t.p : "";
	check("a drag's moves arrive, then its lift",
		  count_lines(e, "touch move 0 ") >= 3 &&
			  count_lines(e, "touch up 0 ") == 1,
		  e);
	nap(0.6);

	/* What the tool refuses: a contact down twice, a lift of none. */
	snprintf(args, sizeof args, "{\"action\":\"down\",\"x\":%g,\"y\":%g}", cx,
			 cy);
	text_json(c, "touch", args, &t);
	text_json(c, "touch", args, &t);
	check("a contact down twice is refused",
		  t.p && strstr(t.p, "is down already"), t.p ? t.p : "");
	snprintf(args, sizeof args, "{\"action\":\"up\",\"x\":%g,\"y\":%g}", cx,
			 cy);
	text_json(c, "touch", args, &t);
	snprintf(args, sizeof args,
			 "{\"action\":\"up\",\"id\":5,\"x\":%g,\"y\":%g}", cx, cy);
	text_json(c, "touch", args, &t);
	check("a lift of no contact is refused", t.p && strstr(t.p, "not down"),
		  t.p ? t.p : "");
	text_json(c, "events", "{\"wait_ms\":300}", &t);
	nap(0.6);

	/* The titlebar's: the pointer's press, and no contact for the
	 * program. One tap, so nothing is maximised. */
	double bx = 0.0, by = 0.0;
	state_now(c, &s);
	if (bar_spot(c, &s, &bx, &by)) {
		text_json(c, "events", "{}", &t);
		snprintf(args, sizeof args, "{\"action\":\"tap\",\"x\":%g,\"y\":%g}",
				 bx, by);
		text_json(c, "touch", args, &t);
		events_until(c, "button left release", &t);
		e = t.p ? t.p : "";
		check("a tap on the titlebar is the library's",
			  count_lines(e, "touch down ") == 0 &&
				  count_lines(e, "button left press") == 1,
			  e);
		nap(0.6);
	} else
		skip("a tap on the titlebar", "no titlebar, or no room on it");
	text_json(c, "window", "{\"release_pointer\":true}", &t);
	str_free(&t);
}

/* The port's own pad, through the slots and events a device's reader
 * feeds: plugged in and announced, a button's edges, a trigger's axis
 * past its threshold a press, the tool's refusals, and unplugged. A pad's
 * events go to the window with the focus, so those are asked only where
 * the window has it. */
static void check_pad(Conn *c)
{
	Str  t = { 0 };
	char want[96];
	text_json(c, "events", "{}", &t);
	text_json(c, "pad", "{\"action\":\"connect\"}", &t);
	if (t.p && strstr(t.p, "pads are off")) {
		skip("the pad", "the program did not open pads (the testbed's "
						"--pads)");
		str_free(&t);
		return;
	}
	int slot = -1;
	if (!t.p || sscanf(t.p, "pad %d: connected", &slot) != 1)
		slot = -1;
	check("a pad connects in a slot", slot >= 0, t.p ? t.p : "");
	if (slot < 0) {
		str_free(&t);
		return;
	}
	State s;
	state_now(c, &s);
	const bool told = s.active;
	if (told) {
		events_until(c, "pad added", &t);
		snprintf(want, sizeof want, "pad added %d MCP pad", slot);
		check("and is announced", t.p && strstr(t.p, want), t.p ? t.p : "");
	} else
		skip("the pad's events", "the window has no focus, and a pad's "
								 "events go to the window with it");

	text_json(c, "pad", "{\"action\":\"press\",\"control\":\"south\"}", &t);
	text_json(c, "pad", "{\"action\":\"release\",\"control\":\"south\"}",
			  &t);
	if (told) {
		events_until(c, "south release", &t);
		snprintf(want, sizeof want, "pad button %d south press", slot);
		const bool down = t.p && strstr(t.p, want);
		snprintf(want, sizeof want, "pad button %d south release", slot);
		check("a button's press and release arrive",
			  down && strstr(t.p, want), t.p ? t.p : "");
	}
	text_json(c, "pad",
			  "{\"action\":\"axis\",\"control\":\"left-trigger\","
			  "\"value\":1}",
			  &t);
	text_json(c, "pad",
			  "{\"action\":\"axis\",\"control\":\"left-trigger\","
			  "\"value\":0}",
			  &t);
	if (told) {
		events_until(c, "left-trigger release", &t);
		snprintf(want, sizeof want, "pad button %d left-trigger press", slot);
		check("a trigger's axis pulled is its button's press, let go its "
			  "release",
			  t.p && strstr(t.p, want) && strstr(t.p, "left-trigger release"),
			  t.p ? t.p : "");
	}
	text_json(c, "pad",
			  "{\"action\":\"axis\",\"control\":\"left-x\",\"value\":0.5}",
			  &t);
	check("a stick's axis is taken", t.p && strstr(t.p, "done"),
		  t.p ? t.p : "");
	text_json(c, "pad",
			  "{\"action\":\"axis\",\"control\":\"left-x\",\"value\":0}", &t);
	text_json(c, "pad",
			  "{\"action\":\"axis\",\"control\":\"left-x\",\"value\":2}", &t);
	check("an axis past its range is refused",
		  t.p && strstr(t.p, "value: -1 to 1"), t.p ? t.p : "");
	text_json(c, "pad", "{\"action\":\"press\",\"control\":\"turbo\"}", &t);
	check("a button not of the layout is refused",
		  t.p && strstr(t.p, "is not one of the layout's"), t.p ? t.p : "");
	text_json(c, "pad", "{\"action\":\"connect\"}", &t);
	check("a second connect is refused",
		  t.p && strstr(t.p, "connected already"), t.p ? t.p : "");

	text_json(c, "events", "{}", &t);
	text_json(c, "pad", "{\"action\":\"disconnect\"}", &t);
	check("and the pad disconnects", t.p && strstr(t.p, "disconnected"),
		  t.p ? t.p : "");
	if (told) {
		events_until(c, "pad removed", &t);
		snprintf(want, sizeof want, "pad removed %d", slot);
		check("and its going is said", t.p && strstr(t.p, want),
			  t.p ? t.p : "");
	}
	str_free(&t);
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
	events_lines(c, "button left release", 2, &t);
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

	check_touch(c);
	check_pad(c);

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
	events_until(c, "antialias taau", &t);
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
	/* The tree the testbed is from, which the ledger's line is about. */
	const char *variant = "release";
	bool        gpu = true, fullscreen = true;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--socket") && i + 1 < argc)
			sock = argv[++i];
		else if (!strcmp(argv[i], "--command") && i + 1 < argc)
			cmd = argv[++i];
		else if (!strcmp(argv[i], "--variant") && i + 1 < argc)
			variant = argv[++i];
		else if (!strcmp(argv[i], "--no-gpu"))
			gpu = false;
		else if (!strcmp(argv[i], "--no-fullscreen"))
			fullscreen = false;
		else if (argv[i][0] != '-' && !name)
			name = argv[i];
		else {
			fprintf(stderr, "mcp-check: %s is not an option (--socket, "
							"--command, --variant, --no-gpu, "
							"--no-fullscreen)\n",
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
		ledger_json(&extra, g_fails[i]);
	}
	str_adds(&extra, "]");
	(void)ledger_append("mcp", name, variant, extra.p);
	str_free(&extra);
	return g_failed ? 1 : 0;
}
