/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The desktop as the compositor shows it, recorded: a ScreenCast portal
 * session and GStreamer reading its PipeWire stream into a file.
 *
 *     screencast --consent       # the dialog, once
 *     screencast --status        # whether a token is held
 *     screencast --record 10 out.mkv
 *
 * What it is for: a window's transient states -- mid-resize, mid-flip --
 * which neither the Screenshot portal (two seconds a picture here, so every
 * picture is of a settled window) nor the X server's picture of an X window
 * can catch. A recording is every frame the compositor drew, at its rate.
 *
 * A portal of its own, with a consent of its own: the RemoteDesktop grant
 * (portal.c) is for input and names no screen. Its restore token is kept
 * beside that one, in the state directory, and survives `rm -rf build`;
 * with it no dialog is shown again unless the grant is revoked. Every
 * monitor the dialog was given is recorded as a stream of its own; --record
 * takes the first.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "dbus.h"
#include "mcp_client.h"

#define PORTAL_BUS "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define IF_SC "org.freedesktop.portal.ScreenCast"
#define IF_REQ "org.freedesktop.portal.Request"
#define IF_SESSION "org.freedesktop.portal.Session"
#define TOKEN_FILE "screencast-token.json"
#define SOURCE_MONITOR 1u
#define CURSOR_HIDDEN 1u
#define CURSOR_EMBEDDED 2u
#define PERSIST_UNTIL_REVOKED 2u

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

/* The state directory the token lives in. */
static void state_path(char *out, size_t n, const char *file)
{
	const char *s = getenv("XDG_STATE_HOME");
	const char *h = getenv("HOME");
	if (s && *s)
		snprintf(out, n, "%s/fenestal/%s", s, file);
	else if (h && *h)
		snprintf(out, n, "%s/.local/state/fenestal/%s", h, file);
	else
		snprintf(out, n, "%s", file);
}

static bool token_load(char *out, size_t n)
{
	char path[512];
	state_path(path, sizeof path, TOKEN_FILE);
	FILE *f = fopen(path, "r");
	if (!f)
		return false;
	char text[4096];
	const size_t got = fread(text, 1, sizeof text - 1, f);
	fclose(f);
	text[got] = '\0';
	const char *at = strstr(text, "\"restore_token\":");
	if (!at)
		return false;
	at += strlen("\"restore_token\":");
	while (*at == ' ' || *at == '\t')
		at++;
	if (*at != '"')
		return false;
	at++;
	const char *end = strchr(at, '"');
	if (!end || (size_t)(end - at) >= n)
		return false;
	memcpy(out, at, (size_t)(end - at));
	out[end - at] = '\0';
	return true;
}

/* Whether the token reached the disk: 0600 and O_EXCL, the admission to
 * the desktop not written through what another user left. */
static bool token_save(const char *tok)
{
	char path[512];
	state_path(path, sizeof path, TOKEN_FILE);
	char dir[512];
	snprintf(dir, sizeof dir, "%s", path);
	char *slash = strrchr(dir, '/');
	if (slash) {
		*slash = '\0';
		char *p;
		for (p = dir + 1; *p; p++) {
			if (*p != '/')
				continue;
			*p = '\0';
			mkdir(dir, 0700);
			*p = '/';
		}
		mkdir(dir, 0700);
	}
	char tmp[600];
	snprintf(tmp, sizeof tmp, "%s.new", path);
	remove(tmp);
	const int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	FILE     *f  = fd >= 0 ? fdopen(fd, "w") : NULL;
	/* Whole before it goes over the one that is there: a full disk would
	 * otherwise trade a good token for a short one. */
	bool ok = f && fprintf(f, "{\"restore_token\": \"%s\"}", tok) > 0;
	if (f)
		ok = fclose(f) == 0 && ok;
	else if (fd >= 0)
		close(fd);
	ok = ok && rename(tmp, path) == 0;
	if (!ok) {
		printf("  [screencast] could not save the token to %s (%s)\n",
			   path, strerror(errno));
		remove(tmp);
	}
	return ok;
}

static void token_forget(void)
{
	char path[512];
	state_path(path, sizeof path, TOKEN_FILE);
	remove(path);
}

static void token_make(char *out, size_t n, const char *what)
{
	static long seq;
	seq++;
	snprintf(out, n, "fnl%s%ld_%ld", what, (long)getpid(), seq);
}

static void request_path(Dbus *b, const char *token, char *path, size_t n)
{
	char name[128] = "";
	dbus_unique_name(b, name, sizeof name);
	if (name[0] == ':')
		memmove(name, name + 1, strlen(name));
	for (char *p = name; *p; p++)
		if (*p == '.')
			*p = '_';
	snprintf(path, n, "/org/freedesktop/portal/desktop/request/%s/%s", name,
			 token);
}

typedef struct {
	int  code;
	DMsg msg;
	bool had_body;
	/* A call the portal answered with an error instead of a Response --
	 * an option it will not take -- carries its name and its words; it
	 * says nothing about a saved token, which only a Response's "no"
	 * does. */
	char error[128];
	char detail[256];
	bool from_error;
} Answer;

/* One portalled call: the token names its handle_token, the call is
 * written, and its Response is waited for by its Request's path until
 * `timeout` seconds. `code` is 0 for yes. The answer's a{sv} is in `a`,
 * whose message the caller frees. */
static bool request(Dbus *b, Answer *a, double timeout, const char *token,
					const char *iface, const char *member, const char *sig,
					const DBuf *body)
{
	char req[512];
	request_path(b, token, req, sizeof req);
	/* The call's own answer is expected beside the Response: the portal
	 * emits the Response of a call it takes -- sometimes before the
	 * method's return is flushed -- and answers a call it will not take
	 * with an error and no Response at all, which the NO_REPLY flag would
	 * leave it waiting out the whole timeout over. */
	if (!dbus_call_write_expect(b, PORTAL_BUS, PORTAL_PATH, iface, member,
								sig, body)) {
		fprintf(stderr, "screencast: the call %s could not be sent\n",
				member);
		return false;
	}
	const uint32_t serial = dbus_last_serial(b);
	a->code       = -1;
	a->had_body   = false;
	a->error[0]   = '\0';
	a->detail[0]  = '\0';
	a->from_error = false;
	memset(&a->msg, 0, sizeof a->msg);
	double waited = 0.0;
	for (;;) {
		const double left = timeout - waited;
		if (left <= 0.0)
			break;
		DMsg m;
		memset(&m, 0, sizeof m);
		const double t0 = dbus_now();
		if (!dbus_next(b, &m, left))
			break;
		if (m.type == 3 && m.reply_serial == serial) {
			/* The refusal in the portal's own words, which a Response
			 * never carries. */
			snprintf(a->error, sizeof a->error, "%s",
					 m.error ? m.error : "an error");
			DCur c;
			dcur_body(&c, &m);
			(void)dcur_str(&c, a->detail, sizeof a->detail);
			a->code       = 1;
			a->from_error = true;
			dbus_msg_free(&m);
			return true;
		}
		if (m.type == 2 && m.reply_serial == serial) {
			/* The method's return, with the Response still to come. */
			dbus_msg_free(&m);
			waited += dbus_now() - t0;
			continue;
		}
		if (m.type == 4 && m.iface && !strcmp(m.iface, IF_REQ) &&
			m.member && !strcmp(m.member, "Response") && m.path &&
			!strcmp(m.path, req)) {
			DCur c;
			dcur_body(&c, &m);
			uint32_t code = 0;
			if (!dcur_u32(&c, &code)) {
				dbus_msg_free(&m);
				return false;
			}
			a->code     = (int)code;
			a->had_body = true;
			a->msg      = m;
			return true;
		}
		dbus_msg_free(&m);
		waited += dbus_now() - t0;
	}
	return false;
}

static void answer_cursor(DCur *c, const Answer *a)
{
	c->base = a->msg.raw;
	c->p    = a->msg.raw + a->msg.body_at + 4;
	c->end  = a->msg.raw + a->msg.raw_n;
}

/* ---- a ScreenCast session ------------------------------------------- */

struct stream {
	uint32_t node;
	int      x, y, w, h;
};

typedef struct {
	Dbus *b;
	char  session[256];
	bool  prompt;
	bool  token_saved;
	struct stream streams[8];
	int   nstreams;
} Cast;

/* Why the session did not come up: `refused` is the portal's own no, the
 * one answer that says a saved token is no longer honoured; a portal that
 * did not answer in time says nothing about the token, which is kept. */
typedef struct {
	char text[512];
	bool refused;
} Why;

static void cast_close(Cast *c)
{
	if (c->session[0]) {
		dbus_call(c->b, PORTAL_BUS, c->session, IF_SESSION, "Close", "");
		c->session[0] = '\0';
	}
}

/* The streams of a started session, from its Start results: `streams` is
 * an array of (u a{sv}), each a node id and its properties. The
 * properties' `position` and `size` are (ii) pairs; a stream that does not
 * say leaves zeros. */
static int cast_streams(const Answer *a, struct stream *out, int max)
{
	DCur c;
	answer_cursor(&c, a);
	DCur dict;
	if (!dcur_array(&c, &dict))
		return 0;
	for (;;) {
		char k[128], sig[32];
		DCur v;
		if (dict.p >= dict.end)
			return 0;
		if (!dcur_dict_entry(&dict, k, sizeof k, sig, sizeof sig, &v))
			return 0;
		if (!strcmp(k, "streams") && sig[0] == 'a') {
			DCur arr;
			if (!dcur_array(&v, &arr))
				return 0;
			int n = 0;
			while (arr.p < arr.end && n < max) {
				dcur_align(&arr, 8);
				uint32_t node = 0, dl = 0;
				if (!dcur_u32(&arr, &node) ||
					!dcur_u32(&arr, &dl) ||
					(size_t)(arr.end - arr.p) < dl)
					break;
				DCur props = arr;
				props.end  = arr.p + dl;
				arr.p += dl;
				out[n].node = node;
				out[n].x = out[n].y = out[n].w = out[n].h = 0;
				for (;;) {
					char pk[128], psig[32];
					DCur pv;
					if (props.p >= props.end)
						break;
					if (!dcur_dict_entry(&props, pk, sizeof pk, psig,
										 sizeof psig, &pv))
						break;
					if (psig[0] == '(' &&
						(!strcmp(pk, "position") ||
						 !strcmp(pk, "size"))) {
						DCur pair = pv;
						dcur_align(&pair, 8);
						int32_t x = 0, y = 0;
						if (dcur_i32(&pair, &x) &&
							dcur_i32(&pair, &y)) {
							if (!strcmp(pk, "position")) {
								out[n].x = x;
								out[n].y = y;
							} else {
								out[n].w = x;
								out[n].h = y;
							}
						}
					}
					/* dcur_dict_entry() leaves the cursor on the value. */
					if (!dcur_skip_value(&props, psig))
						break;
				}
				n++;
			}
			return n;
		}
		if (!dcur_skip_value(&v, sig))
			return 0;
		dict = v;
	}
}

static void why_set(Why *w, bool refused, const char *fmt, ...)
	MCP_PRINTF(3, 4);

static void why_set(Why *w, bool refused, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(w->text, sizeof w->text, fmt, ap);
	va_end(ap);
	w->refused = refused;
}

/* The refusal in words: the portal's own error where it sent one, the
 * Response's code otherwise. `refused` is whether it says a saved token is
 * no longer honoured -- only the Response's "no" does. */
static void refused_why(Why *why, bool refused, const Answer *a)
{
	if (a->error[0])
		why_set(why, refused, "the portal refused %s%s%s", a->error,
				a->detail[0] ? ": " : "",
				a->detail[0] ? a->detail : "");
	else
		why_set(why, refused, "the portal refused (code %d)", a->code);
}

/* The session made, its sources selected and started, the grant's token
 * remembered. A saved token refused is `why`'s to say, and start()'s to ask
 * again without. */
static bool cast_start(Cast *c, Why *why)
{
	char saved[256] = "";
	const bool have = token_load(saved, sizeof saved);
	if (!have && !c->prompt) {
		why_set(why, false,
				"no saved ScreenCast token, so this would open a consent "
				"dialog. Grant it once:\n    screencast --consent");
		return false;
	}
	/* By whether a dialog may come and not by whether a token is held: the
	 * portal asks as if none was sent where it no longer honours it. */
	const double wait = c->prompt ? 120.0 : 20.0;

	/* CreateSession. */
	char tok[128];
	token_make(tok, sizeof tok, "ccsess");
	DBuf call = { 0 };
	const size_t at = dbuf_dict_open(&call);
	char         sess_tok[128];
	token_make(sess_tok, sizeof sess_tok, "fnlcastsess");
	dbuf_dict_entry(&call, "handle_token", 's', tok);
	dbuf_dict_entry(&call, "session_handle_token", 's', sess_tok);
	dbuf_dict_close(&call, at);
	Answer a;
	if (!request(c->b, &a, wait, tok, IF_SC, "CreateSession", "a{sv}",
				  &call)) {
		dbuf_free(&call);
		why_set(why, false,
				"the portal did not answer in %.0f s -- a consent "
				"dialog is probably waiting", wait);
		return false;
	}
	dbuf_free(&call);
	if (a.code != 0) {
		refused_why(why, false, &a);
		dbus_msg_free(&a.msg);
		return false;
	}
	{
		DCur cur;
		answer_cursor(&cur, &a);
		dcur_dict_find_str(&cur, "session_handle", c->session,
						   sizeof c->session);
	}
	dbus_msg_free(&a.msg);

	/* SelectSources: every monitor, the cursor drawn in, a revoked
	 * grant. */
	const bool had_saved = have;
	DBuf sc = { 0 };
	dbuf_obj(&sc, c->session);
	size_t d = dbuf_dict_open(&sc);
	const uint32_t source = SOURCE_MONITOR,
				   persist = PERSIST_UNTIL_REVOKED;
	int      multiple = 1;
	uint32_t cursor   = CURSOR_EMBEDDED;
	bool     retried  = false;
	bool     sel      = false;
	for (int attempt = 0; attempt < 2; attempt++) {
		if (attempt == 1) {
			/* An embedded cursor this portal does not offer: ask for
			 * no cursor, which every version of it takes. */
			cursor = CURSOR_HIDDEN;
			sc     = (DBuf){ 0 };
			dbuf_obj(&sc, c->session);
			d = dbuf_dict_open(&sc);
		}
		dbuf_dict_entry(&sc, "types", 'u', &source);
		dbuf_dict_entry(&sc, "multiple", 'b', &multiple);
		dbuf_dict_entry(&sc, "cursor_mode", 'u', &cursor);
		dbuf_dict_entry(&sc, "persist_mode", 'u', &persist);
		if (had_saved)
			dbuf_dict_entry(&sc, "restore_token", 's', saved);
		token_make(tok, sizeof tok, attempt ? "csel1" : "csel0");
		dbuf_dict_entry(&sc, "handle_token", 's', tok);
		dbuf_dict_close(&sc, d);
		if (attempt == 0 && c->prompt) {
			printf("  [screencast] a dialog %s -- choose every monitor and "
				   "allow it; the choice is remembered\n",
				   had_saved ? "appears if the saved grant no longer holds"
							 : "is about to appear");
			fflush(stdout);
		}
		sel = request(c->b, &a, wait, tok, IF_SC, "SelectSources",
					  "oa{sv}", &sc);
		dbuf_free(&sc);
		if (!sel) {
			cast_close(c);
			why_set(why, false,
					"the portal did not answer in %.0f s -- a consent "
					"dialog is probably waiting", wait);
			return false;
		}
		if (a.code == 0)
			break;
		if (attempt == 0 && strstr(a.detail, "cursor mode")) {
			dbus_msg_free(&a.msg);
			retried = true;
			continue;
		}
		refused_why(why, had_saved && !a.from_error, &a);
		dbus_msg_free(&a.msg);
		cast_close(c);
		return false;
	}
	if (retried)
		printf("  [screencast] cursor hidden: this portal refuses an "
			   "embedded one\n");
	dbus_msg_free(&a.msg);

	/* Start: the session, an empty parent window, then the options. */
	DBuf st = { 0 };
	dbuf_obj(&st, c->session);
	dbuf_str(&st, "");
	d = dbuf_dict_open(&st);
	token_make(tok, sizeof tok, "cstart");
	dbuf_dict_entry(&st, "handle_token", 's', tok);
	dbuf_dict_close(&st, d);
	const bool started = request(c->b, &a, wait, tok, IF_SC, "Start",
								 "osa{sv}", &st);
	dbuf_free(&st);
	if (!started) {
		cast_close(c);
		why_set(why, false,
				"the portal did not answer in %.0f s -- a consent "
				"dialog is probably waiting", wait);
		return false;
	}
	if (a.code != 0) {
		refused_why(why, had_saved && !a.from_error, &a);
		dbus_msg_free(&a.msg);
		cast_close(c);
		return false;
	}
	{
		DCur cur;
		char rt[256];
		answer_cursor(&cur, &a);
		if (dcur_dict_find_str(&cur, "restore_token", rt, sizeof rt))
			c->token_saved = token_save(rt);
	}
	c->nstreams = cast_streams(&a, c->streams, 8);
	dbus_msg_free(&a.msg);
	if (!c->nstreams) {
		cast_close(c);
		why_set(why, false,
				"the portal started a session with no stream");
		return false;
	}
	return true;
}

/* `cast_start`, and after a refusal of a saved token: forgotten, and -- a
 * dialog being allowed -- asked again from scratch. */
static bool start(Cast *c, Why *why)
{
	if (cast_start(c, why))
		return true;
	if (!why->refused)
		return false;
	token_forget();
	if (!c->prompt) {
		why_set(why, false,
				"the saved ScreenCast token was refused; grant it "
				"again:\n    screencast --consent");
		return false;
	}
	if (c->session[0])
		cast_close(c);
	memset(c->session, 0, sizeof c->session);
	return start(c, why);
}

/* GStreamer's reading of a property value: gst-launch joins its arguments
 * into one description, so a path with a space or a quote in it is quoted
 * and escaped. */
static void gst_quote(char *out, size_t n, const char *value)
{
	size_t at = 0;
	if (at + 1 < n)
		out[at++] = '"';
	for (const char *p = value; *p && at + 3 < n; p++) {
		if (*p == '\\' || *p == '"') {
			out[at++] = '\\';
			out[at++] = *p;
		} else {
			out[at++] = *p;
		}
	}
	if (at + 1 < n)
		out[at++] = '"';
	out[at] = '\0';
}

/* The recording ended so the file is whole: -e turns SIGINT into an
 * end-of-stream, which the muxer writes out before exiting. */
static int stop_recording(pid_t pid)
{
	int   status = 0;
	pid_t got    = waitpid(pid, &status, WNOHANG);
	if (got == 0) {
		kill(pid, SIGINT);
		const double end = mono() + 10.0;
		do {
			nap(0.05);
			got = waitpid(pid, &status, WNOHANG);
		} while (got == 0 && mono() < end);
		if (got == 0) {
			kill(pid, SIGKILL);
			while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
				;
		} else if (got < 0 && errno == ECHILD) {
			return -1;
		}
	}
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	if (WIFSIGNALED(status))
		return 128 + WTERMSIG(status);
	return -1;
}

/* Record the first stream into `path` for `seconds`: a Matroska file of
 * near-lossless H.264 at the compositor's own rate. What gst-launch said
 * is in `path` + ".log", a file and not a pipe nobody reads. Returns the
 * recording's status. */
static int record(Cast *c, const char *path, double seconds)
{
	DBuf op = { 0 };
	dbuf_obj(&op, c->session);
	const size_t d = dbuf_dict_open(&op);
	dbuf_dict_close(&op, d);
	if (!dbus_call_with(c->b, PORTAL_BUS, PORTAL_PATH, IF_SC,
						"OpenPipeWireRemote", "oa{sv}", &op)) {
		dbuf_free(&op);
		fprintf(stderr, "screencast: no PipeWire remote\n");
		return 1;
	}
	dbuf_free(&op);
	const int fd = dbus_take_fd(c->b);
	if (fd < 0) {
		fprintf(stderr, "screencast: OpenPipeWireRemote gave no "
						"descriptor\n");
		return 1;
	}
	char fdarg[32], nodearg[32], quoted[2400];
	snprintf(fdarg, sizeof fdarg, "fd=%d", fd);
	snprintf(nodearg, sizeof nodearg, "path=%u", c->streams[0].node);
	gst_quote(quoted, sizeof quoted, path);
	/* `location=<value>` is one argument, as the property is one. */
	char loc[2500];
	snprintf(loc, sizeof loc, "location=%s", quoted);
	char *argv[] = { (char *)"gst-launch-1.0",
					 (char *)"-e",
					 (char *)"-q",
					 (char *)"pipewiresrc",
					 fdarg,
					 nodearg,
					 (char *)"do-timestamp=true",
					 (char *)"always-copy=true",
					 (char *)"!",
					 (char *)"videoconvert",
					 (char *)"!",
					 (char *)"x264enc",
					 (char *)"speed-preset=ultrafast",
					 (char *)"tune=zerolatency",
					 (char *)"qp-min=0",
					 (char *)"qp-max=8",
					 (char *)"!",
					 (char *)"matroskamux",
					 (char *)"!",
					 (char *)"filesink",
					 loc,
					 NULL };

	char log_path[2600];
	snprintf(log_path, sizeof log_path, "%s.log", path);
	const pid_t pid = fork();
	if (pid < 0) {
		close(fd);
		return 1;
	}
	if (pid == 0) {
		int devnull = open("/dev/null", O_WRONLY);
		if (devnull >= 0)
			dup2(devnull, 1);
		int log = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (log >= 0)
			dup2(log, 2);
		execvp(argv[0], argv);
		_exit(127);
	}
	close(fd);
	nap(seconds);
	const int status = stop_recording(pid);
	return status;
}

/* The path's log, whole: what gst-launch said. malloc'd. */
static char *read_log(const char *path)
{
	char log_path[2600];
	snprintf(log_path, sizeof log_path, "%s.log", path);
	FILE *f = fopen(log_path, "r");
	if (!f)
		return NULL;
	char *text = malloc(65536);
	if (!text) {
		fclose(f);
		return NULL;
	}
	size_t got = fread(text, 1, 65535, f);
	fclose(f);
	text[got] = '\0';
	/* Its edges' white space off. */
	size_t at = 0;
	while (text[at] == ' ' || text[at] == '\t' || text[at] == '\n' ||
		   text[at] == '\r')
		at++;
	size_t end = strlen(text + at);
	while (end && (text[at + end - 1] == ' ' || text[at + end - 1] == '\t' ||
				   text[at + end - 1] == '\n' ||
				   text[at + end - 1] == '\r'))
		end--;
	memmove(text, text + at, end);
	text[end] = '\0';
	return text;
}

static void usage(void)
{
	fprintf(stderr,
			"The desktop as the compositor shows it, recorded.\n"
			"\n"
			"    screencast --consent       # the dialog, once\n"
			"    screencast --status        # whether a token is held\n"
			"    screencast --record <seconds> <file>\n");
	exit(2);
}

int main(int argc, char **argv)
{
	signal(SIGPIPE, SIG_IGN);
	if (argc < 2)
		usage();
	if (!strcmp(argv[1], "--status")) {
		char path[512];
		state_path(path, sizeof path, TOKEN_FILE);
		const bool held = access(path, R_OK) == 0;
		printf("ScreenCast token: %s\n                  %s\n",
			   held ? "held" : "none", path);
		return held ? 0 : 1;
	}
	if (!strcmp(argv[1], "--consent")) {
		Cast c;
		memset(&c, 0, sizeof c);
		c.prompt = true;
		c.b = dbus_open();
		if (!c.b) {
			printf("not granted: no session bus\n");
			return 1;
		}
		Why  why;
		bool ok = start(&c, &why);
		if (ok)
			cast_close(&c);
		dbus_close(c.b);
		if (!ok) {
			printf("not granted: %s\n", why.text);
			return 1;
		}
		if (!c.token_saved) {
			printf("granted for this run only: no restore token was "
				   "saved, so the next run will ask again\n");
			return 1;
		}
		char path[512];
		state_path(path, sizeof path, TOKEN_FILE);
		printf("granted: %d stream(s); token saved to %s\n", c.nstreams,
			   path);
		return 0;
	}
	if (argc > 3 && !strcmp(argv[1], "--record")) {
		const double seconds = atof(argv[2]);
		const char  *dest    = argv[3];
		Cast c;
		memset(&c, 0, sizeof c);
		c.b = dbus_open();
		if (!c.b) {
			printf("no recording: no session bus\n");
			return 1;
		}
		Why  why;
		bool ok = start(&c, &why);
		if (!ok) {
			dbus_close(c.b);
			printf("no recording: %s\n", why.text);
			return 1;
		}
		for (int i = 0; i < c.nstreams; i++)
			printf("stream %u: %dx%d at %d,%d\n", c.streams[i].node,
				   c.streams[i].w, c.streams[i].h, c.streams[i].x,
				   c.streams[i].y);
		fflush(stdout);
		const int status = record(&c, dest, seconds);
		cast_close(&c);
		dbus_close(c.b);
		char *log = read_log(dest);
		if (status != 0) {
			printf("gst-launch ended %d: %s\n", status, log ? log : "");
			free(log);
			return 1;
		}
		if (log && log[0])
			printf("gst-launch said: %s\n", log);
		free(log);
		return 0;
	}
	usage();
	return 2;
}
