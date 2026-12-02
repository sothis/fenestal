/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * portal: the compositor's own account of a window, for the checks the
 * library cannot make from inside.
 *
 *   portal --probe               what this session's portals offer
 *   portal --status              whether the two grants are held
 *   portal --consent             the dialogs, once, remembered as tokens
 *   portal --forget              the tokens taken away: the next asks again
 *   portal --serve               one session held open, commands on stdin
 *   portal --move <dx> <dy>      a relative motion through the compositor
 *   portal --key <evdev> <0|1>   a key by its evdev code, pressed or released
 *   portal --button <code> <0|1> a pointer button (0x110 is the left)
 *   portal --screenshot <file>   the composited picture, as a PNG
 *   portal --record <s> <file>   a ScreenCast recording, into a Matroska file
 *
 * What a round cannot ask through the MCP port is what the *window server*
 * did with the window: where it put it, what it drew, and input that went
 * through the compositor rather than into the program. GNOME answers both
 * through the xdg desktop portal (org.freedesktop.portal.RemoteDesktop for
 * input, ScreenCast and Screenshot for pictures) on the session bus, through
 * a client of this tree's own (dbus.c). That is what this is, so the harness
 * needs no D-Bus library for what a round asks a desktop.
 *
 * The portal answers a call through an object of its own
 * (org.freedesktop.portal.Request): the call names a handle token, the
 * portal exports a Request at a path built from that and from this
 * connection's unique name, and the answer is that object's Response
 * signal, a code and the results' a{sv}. The signal is waited for here by
 * its path, which is why no AddMatch is owed: the bus delivers it and this
 * reads the socket it is on.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "dbus.h"

#define PORTAL_BUS "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define IF_RD "org.freedesktop.portal.RemoteDesktop"
#define IF_SC "org.freedesktop.portal.ScreenCast"
#define IF_SS "org.freedesktop.portal.Screenshot"
#define IF_REQ "org.freedesktop.portal.Request"
#define IF_SESSION "org.freedesktop.portal.Session"

/* The devices a session may take input for, and how a grant is remembered:
 * 2 is "until it is revoked in the desktop's settings". */
#define DEVICE_KEYBOARD 2u
#define DEVICE_POINTER 1u
#define PERSIST_UNTIL_REVOKED 2u

/* The state directory the tokens live in:
 * $XDG_STATE_HOME/fenestal, else ~/.local/state/fenestal. */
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

/* A token's value from its file: the tokens are hex, so a JSON escape is
 * never in one and the scan is the whole reader. */
static bool token_load(const char *file, char *out, size_t n)
{
	char path[512];
	state_path(path, sizeof path, file);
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

static void token_save(const char *file, const char *tok)
{
	char path[512];
	state_path(path, sizeof path, file);
	char dir[512];
	snprintf(dir, sizeof dir, "%s", path);
	char *slash = strrchr(dir, '/');
	if (slash) {
		*slash = '\0';
		char up[600];
		snprintf(up, sizeof up, "mkdir -p '%s' 2>/dev/null", dir);
		if (system(up) != 0)
			return; /* the write below says the rest */
	}
	/* Written beside and renamed: a half-written token is a dialog next
	 * run, which is the thing this file exists to spare a person. */
	char tmp[600];
	snprintf(tmp, sizeof tmp, "%s.new", path);
	/* 0600 and exclusively: the token is the admission to this desktop. One
	 * left by a write that died is taken away first. */
	(void)remove(tmp);
	const int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	FILE     *f  = fd >= 0 ? fdopen(fd, "w") : NULL;
	if (!f) {
		if (fd >= 0)
			close(fd);
		fprintf(stderr, "portal: could not write %s\n", tmp);
		return;
	}
	const bool wrote = fprintf(f, "{\"restore_token\": \"%s\"}\n", tok) > 0;
	if (fclose(f) != 0 || !wrote || rename(tmp, path) != 0) {
		fprintf(stderr, "portal: could not write %s\n", path);
		remove(tmp);
	}
}

/* A token unique to this process and a count: the portal keeps a Request at
 * its token's path past the round that made it, and refuses a token it has
 * seen ("An object is already exported"), leaving a session whose input
 * reaches nothing. So no token is ever reused, by this process or the next. */
static void token_make(char *out, size_t n, const char *what)
{
	static long seq;
	seq++;
	snprintf(out, n, "fnl%s%ld_%ld", what, (long)getpid(), seq);
}

/* The Request's object path, from this connection's unique name (`:1.N`
 * spells `1_N` in it) and the token the call names. */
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

/* One portalled call: the token lists the options' handle_token, the call
 * is written, and its Response is waited for by its Request's path until
 * `timeout` seconds. `code` is 0 for yes. The answer's a{sv} is in `a`,
 * whose message the caller frees. */
typedef struct {
	int  code;
	DMsg msg;
	bool had_body;
	/* The code is a D-Bus error's and not a Response's: the call was not
	 * taken, which says nothing about a saved grant. */
	bool from_error;
	char error[288];
} Answer;

static bool request(Dbus *b, Answer *a, double timeout, const char *token,
					const char *dest, const char *iface, const char *member,
					const char *sig, const DBuf *body)
{
	char req[512];
	/* Before anything can return: the callers free the answer's message
	 * whatever came back. */
	memset(a, 0, sizeof *a);
	request_path(b, token, req, sizeof req);
	/* The call, written before the Response is waited for, its own answer
	 * expected too: a portal emits the Response of a call it takes --
	 * sometimes before the method's return is flushed -- and answers a call
	 * it will not take with an error and no Response, which a NO_REPLY
	 * call leaves waiting out the timeout with nothing said. */
	if (!dbus_call_write_expect(b, dest, PORTAL_PATH, iface, member, sig,
								body)) {
		fprintf(stderr, "portal: the call %s could not be sent\n", member);
		return false;
	}
	const uint32_t serial = dbus_last_serial(b);
	a->code     = -1;
	a->had_body = false;
	a->error[0] = '\0';
	memset(&a->msg, 0, sizeof a->msg);
	/* Time since the start, not a wall-clock deadline: the message's own
	 * timestamp is monotonic, and a clock set during the wait would make
	 * the loop read a negative left and give up at once. */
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
			/* The portal's refusal in words, which a Response never
			 * carries; the callers say the member's name with it. */
			char detail[256] = "";
			DCur c;
			dcur_body(&c, &m);
			(void)dcur_str(&c, detail, sizeof detail);
			snprintf(a->error, sizeof a->error, "%s%s%s",
					 m.error ? m.error : "an error",
					 detail[0] ? ": " : "", detail);
			fprintf(stderr, "portal: %s refused: %s\n", member,
					a->error);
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

/* A cursor on an answer's a{sv}, after its code. */
static void answer_cursor(DCur *c, const Answer *a)
{
	c->base = a->msg.raw;
	c->p    = a->msg.raw + a->msg.body_at + 4;
	c->end  = a->msg.raw + a->msg.raw_n;
}

/* ---- a RemoteDesktop session ---------------------------------------- */

typedef struct {
	Dbus *b;
	char  session[256];
	char  saved[256];
	bool  have_saved;
} RD;

/* The session, made, its devices selected and started, the grant's token
 * remembered. `prompt` is whether a dialog may be put up: a timed round says
 * no, and a session with no grant is then a skip. */
static bool rd_start(RD *rd, bool prompt)
{
	memset(rd, 0, sizeof *rd);
	rd->b = dbus_open();
	if (!rd->b)
		return false;
	rd->have_saved = token_load("portal-token.json", rd->saved,
								sizeof rd->saved);
	if (!rd->have_saved && !prompt) {
		dbus_close(rd->b);
		rd->b = NULL;
		return false;
	}

	const double wait = prompt ? 300.0 : 20.0;
	DBuf body = { 0 };
	Answer a;
	char tok[128];
	char sess_tok[128];
	token_make(sess_tok, sizeof sess_tok, "rdsess");
	token_make(tok, sizeof tok, "rdnew");

	/* CreateSession: an a{sv} of the two tokens. */
	size_t at = dbuf_dict_open(&body);
	dbuf_dict_entry(&body, "session_handle_token", 's', sess_tok);
	dbuf_dict_entry(&body, "handle_token", 's', tok);
	dbuf_dict_close(&body, at);
	if (!request(rd->b, &a, wait, tok, PORTAL_BUS, IF_RD,
				 "CreateSession", "a{sv}", &body)) {
		dbuf_free(&body);
		fprintf(stderr, "portal: the portal did not answer CreateSession\n");
		goto fail;
	}
	dbuf_free(&body);
	if (a.code != 0) {
		dbus_msg_free(&a.msg);
		fprintf(stderr, "portal: CreateSession refused (code %d)\n", a.code);
		goto fail;
	}
	{
		DCur c;
		answer_cursor(&c, &a);
		if (!dcur_dict_find_str(&c, "session_handle", rd->session,
								sizeof rd->session)) {
			dbus_msg_free(&a.msg);
			fprintf(stderr, "portal: a session with no handle\n");
			goto fail;
		}
	}
	dbus_msg_free(&a.msg);

	/* SelectDevices: the session, then an a{sv} of the device types, the
	 * persistence and the restore token where one is held. Built in one
	 * buffer: D-Bus's alignment counts from the message, so a dictionary
	 * built apart and pasted after the object path would be aligned to
	 * the wrong origin. */
	const uint32_t types   = DEVICE_KEYBOARD | DEVICE_POINTER;
	const uint32_t persist = PERSIST_UNTIL_REVOKED;
	DBuf call = { 0 };
	dbuf_obj(&call, rd->session);
	size_t dict = dbuf_dict_open(&call);
	dbuf_dict_entry(&call, "types", 'u', &types);
	dbuf_dict_entry(&call, "persist_mode", 'u', &persist);
	if (rd->have_saved)
		dbuf_dict_entry(&call, "restore_token", 's', rd->saved);
	token_make(tok, sizeof tok, "rdsel");
	dbuf_dict_entry(&call, "handle_token", 's', tok);
	dbuf_dict_close(&call, dict);
	const bool sel = request(rd->b, &a, wait, tok, PORTAL_BUS, IF_RD,
							 "SelectDevices", "oa{sv}", &call);
	dbuf_free(&call);
	if (!sel) {
		fprintf(stderr, "portal: the portal did not answer SelectDevices\n");
		goto fail;
	}
	dbus_msg_free(&a.msg);
	if (a.code != 0) {
		/* A refused restore token is the grant gone: forget it, and let a
		 * caller with no prompt skip. A D-Bus error is not that -- a
		 * portal restarting, a call it would not take -- and the token a
		 * hand clicked for is kept. */
		const bool gone = rd->have_saved && !a.from_error;
		if (gone) {
			char path[512];
			state_path(path, sizeof path, "portal-token.json");
			remove(path);
		}
		fprintf(stderr, "portal: SelectDevices refused (code %d)%s\n",
				a.code, gone ? " -- the saved grant is gone" : "");
		goto fail;
	}

	/* Start: the session, an empty parent window, then the options. One
	 * buffer, as SelectDevices is. */
	DBuf scall = { 0 };
	dbuf_obj(&scall, rd->session);
	dbuf_str(&scall, "");
	dict = dbuf_dict_open(&scall);
	token_make(tok, sizeof tok, "rdstart");
	dbuf_dict_entry(&scall, "handle_token", 's', tok);
	dbuf_dict_close(&scall, dict);
	const bool started = request(rd->b, &a, wait, tok, PORTAL_BUS, IF_RD,
								 "Start", "osa{sv}", &scall);
	dbuf_free(&scall);
	if (!started) {
		fprintf(stderr, "portal: the portal did not answer Start\n");
		goto fail;
	}
	if (a.code != 0) {
		dbus_msg_free(&a.msg);
		fprintf(stderr, "portal: Start refused (code %d)\n", a.code);
		goto fail;
	}
	{
		DCur c;
		char saved[256];
		answer_cursor(&c, &a);
		if (dcur_dict_find_str(&c, "restore_token", saved, sizeof saved))
			token_save("portal-token.json", saved);
	}
	dbus_msg_free(&a.msg);
	return true;

fail:
	if (*rd->session)
		dbus_call(rd->b, PORTAL_BUS, rd->session, IF_SESSION, "Close", "");
	dbus_close(rd->b);
	rd->b = NULL;
	return false;
}

static void rd_close(RD *rd)
{
	if (!rd->b)
		return;
	if (*rd->session)
		dbus_call(rd->b, PORTAL_BUS, rd->session, IF_SESSION, "Close", "");
	dbus_close(rd->b);
	rd->b = NULL;
}

/* One Notify call on a started session: the session, an empty options
 * dictionary, then the call's own arguments, which are appended by `write`
 * into the same buffer -- the alignment of a double or an integer counts
 * from the message's first byte, not from a buffer built apart. `sig` is the
 * whole body's: `oa{sv}dd` for a motion, `oa{sv}iu` for a key or a button. */
static bool notify(RD *rd, const char *member, const char *sig,
				   void (*write)(DBuf *, void *), void *ud)
{
	DBuf call = { 0 };
	dbuf_obj(&call, rd->session);
	const size_t at = dbuf_dict_open(&call);
	dbuf_dict_close(&call, at);
	write(&call, ud);
	const bool ok = dbus_call_with(rd->b, PORTAL_BUS, PORTAL_PATH, IF_RD,
								   member, sig, &call);
	dbuf_free(&call);
	/* What refused it, said once a call: "err refused" alone leaves a
	 * round's failed hand with nothing to go on. */
	if (!ok) {
		char why[200] = "";
		if (!dbus_error_name(rd->b, why, sizeof why) || !why[0])
			snprintf(why, sizeof why, "no answer");
		fprintf(stderr, "portal: %s refused: %s\n", member, why);
	}
	return ok;
}

/* The arguments of each Notify, written into the call's buffer where its
 * alignment counts from the message. */
static void write_move(DBuf *b, void *ud)
{
	const double *d = ud;
	dbuf_double(b, d[0]);
	dbuf_double(b, d[1]);
}

static void write_button(DBuf *b, void *ud)
{
	const int *v = ud;
	dbuf_i32(b, v[0]);
	dbuf_u32_arg(b, (uint32_t)(v[1] ? 1u : 0u));
}

/* A wheel's notch on an axis: the axis is an unsigned, the steps a signed
 * count. NotifyPointerAxisDiscrete's `iu`. */
static void write_axis(DBuf *b, void *ud)
{
	const int *v = ud;
	dbuf_u32_arg(b, (uint32_t)v[0]);
	dbuf_i32(b, v[1]);
}

/* The numbers a word can be, and whether it was one: a conversion that says
 * what it did instead of reading a mistake as nought. */
static bool number(const char *word, double *out)
{
	char *end = NULL;
	if (!word || !*word)
		return false;
	const double v = strtod(word, &end);
	if (!end || *end)
		return false;
	*out = v;
	return true;
}

static int with_session(bool prompt, int (*fn)(RD *, void *), void *ud,
						const char *what)
{
	RD rd;
	if (!rd_start(&rd, prompt)) {
		fprintf(stderr, "portal: no session for %s%s\n", what,
				prompt ? "" : " -- take the grant with `portal --consent`");
		return 1;
	}
	const int rc = fn(&rd, ud);
	rd_close(&rd);
	return rc;
}

static int move_fn(RD *rd, void *ud)
{
	const double *d  = ud;
	const bool    ok = notify(rd, "NotifyPointerMotion", "oa{sv}dd",
							  write_move, ud);
	printf("portal: pointer %s %.0f %.0f\n", ok ? "moved" : "refused", d[0],
		   d[1]);
	return ok ? 0 : 1;
}

static int button_fn(RD *rd, void *ud)
{
	const int  *v  = ud;
	const bool  ok = notify(rd, "NotifyPointerButton", "oa{sv}iu",
							write_button, ud);
	printf("portal: button %d %s\n", v[0], ok ? "sent" : "refused");
	return ok ? 0 : 1;
}

static int key_fn(RD *rd, void *ud)
{
	const int  *v  = ud;
	const bool  ok = notify(rd, "NotifyKeyboardKeycode", "oa{sv}iu",
							write_button, ud);
	printf("portal: key %d %s\n", v[0], ok ? "sent" : "refused");
	return ok ? 0 : 1;
}

/* ---- a picture ------------------------------------------------------ */

/* The Screenshot portal: a yes carries a file URI, and copying it is the
 * caller's. No grant is remembered for it -- whether it asks is the
 * desktop's stored permission, which a round opts into with --capture. */
static int do_screenshot(const char *dest)
{
	Dbus *b = dbus_open();
	if (!b) {
		fprintf(stderr, "portal: no session bus\n");
		return 1;
	}
	char tok[128];
	token_make(tok, sizeof tok, "shot");
	DBuf call = { 0 };
	dbuf_str(&call, "");
	const int    no = 0;
	const size_t at = dbuf_dict_open(&call);
	dbuf_dict_entry(&call, "interactive", 'b', &no);
	dbuf_dict_entry(&call, "modal", 'b', &no);
	dbuf_dict_entry(&call, "handle_token", 's', tok);
	dbuf_dict_close(&call, at);
	Answer a;
	const bool asked = request(b, &a, 30.0, tok, PORTAL_BUS, IF_SS,
							   "Screenshot", "sa{sv}", &call);
	dbuf_free(&call);
	if (!asked || a.code != 0) {
		dbus_msg_free(&a.msg);
		dbus_close(b);
		fprintf(stderr, "portal: no picture (%s)\n",
				asked ? "the request was refused" : "no answer");
		return 1;
	}
	char uri[1024] = "";
	{
		DCur c;
		answer_cursor(&c, &a);
		if (!dcur_dict_find_str(&c, "uri", uri, sizeof uri)) {
			dbus_msg_free(&a.msg);
			dbus_close(b);
			fprintf(stderr, "portal: a picture with no URI\n");
			return 1;
		}
	}
	dbus_msg_free(&a.msg);
	dbus_close(b);
	const char *p = strstr(uri, "file://");
	if (!p) {
		fprintf(stderr, "portal: the picture is not a file URI: %s\n", uri);
		return 1;
	}
	p += strlen("file://");
	char path[1024];
	size_t n = 0;
	for (; *p && n + 1 < sizeof path; p++) {
		if (*p == '%' && p[1] && p[2]) {
			const char hex[3] = { p[1], p[2], 0 };
			path[n++]          = (char)strtol(hex, NULL, 16);
			p += 2;
		} else {
			path[n++] = *p;
		}
	}
	path[n] = '\0';
	/* The portal's file is its own temporary; the caller's is a copy. */
	char cmd[3072];
	snprintf(cmd, sizeof cmd, "cp -- '%s' '%s' && rm -f -- '%s'", path, dest,
			 path);
	if (system(cmd) != 0) {
		fprintf(stderr, "portal: could not keep the picture at %s\n", dest);
		return 1;
	}
	printf("portal: picture at %s\n", dest);
	return 0;
}

/* ---- a session held open, for a harness that types many times ------- */

/* `portal --serve` reads one command a line from stdin and answers `ok` or
 * `err ...`, on one RemoteDesktop session for as long as it runs:
 *
 *     move <dx> <dy>
 *     key <evdev> <0|1>
 *     button <code> <0|1>
 *     scroll <axis> <steps>
 *
 * A round moves the pointer in small steps and aims by the program's own
 * echo, so CreateSession, SelectDevices and Start for every step would cost
 * more than the input it buys. The session is started once, with the grant
 * already taken (`--consent`); what this left held is released when the
 * harness goes, as the port releases what it pressed. */
static int do_serve(void)
{
	RD rd;
	if (!rd_start(&rd, false)) {
		fprintf(stderr, "portal: no session for --serve -- take the grant "
						"with `portal --consent`\n");
		return 1;
	}
	/* What is down, so a harness that goes away leaves nothing held. */
	struct {
		int  code;
		bool key;
	} held[48];
	int nheld = 0;
	puts("ready");
	fflush(stdout);
	char line[256];
	while (fgets(line, sizeof line, stdin)) {
		char   what[16] = "";
		double a = 0.0, b = 0.0;
		if (sscanf(line, "%15s %lf %lf", what, &a, &b) != 3) {
			puts("err usage");
			fflush(stdout);
			continue;
		}
		bool       ok = false;
		const bool key = !strcmp(what, "key");
		if (!strcmp(what, "move")) {
			double d[2] = { a, b };
			ok = notify(&rd, "NotifyPointerMotion", "oa{sv}dd", write_move,
						d);
		} else if (key || !strcmp(what, "button")) {
			int v[2] = { (int)a, b != 0.0 };
			if (v[0] < 1 || v[0] > 0x2ff)
				ok = false;
			else
				ok = notify(&rd, key ? "NotifyKeyboardKeycode"
									 : "NotifyPointerButton",
							"oa{sv}iu", write_button, v);
			if (ok) {
				int at = -1;
				for (int i = 0; i < nheld; i++)
					if (held[i].code == v[0] && held[i].key == key)
						at = i;
				if (!v[1]) {
					if (at >= 0) {
						held[at] = held[nheld - 1];
						nheld--;
					}
				} else if (at < 0 && nheld < (int)(sizeof held /
												   sizeof held[0])) {
					held[nheld].code = v[0];
					held[nheld].key  = key;
					nheld++;
				}
			}
		} else if (!strcmp(what, "scroll")) {
			/* No notch is left held, so nothing to release. */
			int v[2] = { (int)a, (int)b };
			ok = notify(&rd, "NotifyPointerAxisDiscrete", "oa{sv}iu",
						write_axis, v);
		}
		puts(ok ? "ok" : "err refused");
		fflush(stdout);
	}
	for (int i = nheld - 1; i >= 0; i--) {
		int v[2] = { held[i].code, 0 };
		notify(&rd, held[i].key ? "NotifyKeyboardKeycode"
								: "NotifyPointerButton",
			   "oa{sv}iu", write_button, v);
	}
	rd_close(&rd);
	return 0;
}

/* ---- the probe, the status, the consent ----------------------------- */

static int do_probe(void)
{
	Dbus *b = dbus_open();
	if (!b) {
		fprintf(stderr,
				"portal: no session bus (DBUS_SESSION_BUS_ADDRESS)\n");
		return 1;
	}
	char name[128] = "";
	dbus_unique_name(b, name, sizeof name);
	printf("portal: connected as %s\n", name);
	/* The names the bus holds: the portal's own, which every call below
	 * needs, and the three interfaces' destination being one name. */
	const char *names[] = { PORTAL_BUS, "org.freedesktop.portal.ScreenCast",
							"org.freedesktop.portal.Screenshot" };
	int          held   = 0;
	for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
		DBuf body = { 0 };
		dbuf_str(&body, names[i]);
		const bool ok = dbus_call_with(b, "org.freedesktop.DBus",
									   "/org/freedesktop/DBus",
									   "org.freedesktop.DBus", "NameHasOwner",
									   "s", &body);
		dbuf_free(&body);
		bool has = false;
		if (ok && dbus_reply_bool(b, &has))
			held += has ? 1 : 0;
		printf("portal: %-36s %s\n", names[i],
			   ok && has ? "owned" : "not on the bus");
	}
	/* A session is what proves input is grantable: probed with no prompt,
	 * so it says nothing about a grant not yet given. */
	dbus_close(b);
	RD rd;
	if (rd_start(&rd, false)) {
		printf("portal: input session made (a grant is held)\n");
		rd_close(&rd);
	} else {
		printf("portal: no input session without a prompt -- `portal "
			   "--consent` takes the grant\n");
	}
	return held ? 0 : 1;
}

static int do_status(void)
{
	char path[512], tok[256];
	state_path(path, sizeof path, "portal-token.json");
	const bool input = token_load("portal-token.json", tok, sizeof tok);
	printf("portal: input grant   %-5s %s\n", input ? "held" : "none", path);
	state_path(path, sizeof path, "screencast-token.json");
	const bool cast = token_load("screencast-token.json", tok, sizeof tok);
	printf("portal: picture grant %-5s %s\n", cast ? "held" : "none", path);
	return input ? 0 : 1;
}

static int do_consent(void)
{
	RD rd;
	if (!rd_start(&rd, true)) {
		fprintf(stderr, "portal: no input grant was given\n");
		return 1;
	}
	rd_close(&rd);
	printf("portal: input granted (remembered in portal-token.json)\n");
	return 0;
}

/* ---- a recording ---------------------------------------------------- */

/* The ScreenCast portal and GStreamer reading its PipeWire stream into a
 * file. A session of its own with a
 * grant of its own (screencast-token.json beside the input's), every monitor
 * the dialog was given a stream of its own, and `--record` the first.
 *
 * The portal answers Start with `streams`: an array of (u a{sv}), each a node
 * id and its properties. OpenPipeWireRemote hands a descriptor back over the
 * bus (SCM_RIGHTS), and gst-launch reads the node from it. */
struct stream {
	uint32_t node;
};

/* The streams of a started session, from its Start results, into `out`:
 * the results' `streams` key is `a(ua{sv})`, each a node id and its
 * properties, of which only the id is wanted. */
static int cast_streams(const Answer *a, struct stream *out, int max)
{
	DCur c;
	answer_cursor(&c, a);
	/* The results dictionary, walked for "streams". */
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
				arr.p += dl;
				out[n++].node = node;
			}
			return n;
		}
		if (!dcur_skip_value(&v, sig))
			return 0;
		dict = v;
	}
}

static int do_record(double seconds, const char *dest)
{
	Dbus *b = dbus_open();
	if (!b) {
		fprintf(stderr, "portal: no session bus\n");
		return 1;
	}
	char saved[256];
	const bool have = token_load("screencast-token.json", saved, sizeof saved);
	char sess[256] = "";
	Answer a;
	char tok[128];

	/* CreateSession. */
	token_make(tok, sizeof tok, "cnew");
	DBuf call = { 0 };
	const size_t at = dbuf_dict_open(&call);
	char sess_tok[128];
	token_make(sess_tok, sizeof sess_tok, "castsess");
	dbuf_dict_entry(&call, "handle_token", 's', tok);
	dbuf_dict_entry(&call, "session_handle_token", 's', sess_tok);
	dbuf_dict_close(&call, at);
	if (!request(b, &a, 20.0, tok, PORTAL_BUS, IF_SC, "CreateSession",
				 "a{sv}", &call) ||
		a.code != 0) {
		dbus_msg_free(&a.msg);
		dbuf_free(&call);
		dbus_close(b);
		fprintf(stderr, "portal: no ScreenCast session%s\n",
				have ? "" : " -- `screencast --consent` takes the grant");
		return 1;
	}
	dbuf_free(&call);
	{
		DCur c;
		answer_cursor(&c, &a);
		dcur_dict_find_str(&c, "session_handle", sess, sizeof sess);
	}
	dbus_msg_free(&a.msg);

	/* SelectSources: every monitor, the cursor drawn in, a revoked grant. */
	DBuf sc = { 0 };
	dbuf_obj(&sc, sess);
	size_t d = dbuf_dict_open(&sc);
	const uint32_t source = 1, persist = 2;
	uint32_t       cursor = 2;
	dbuf_dict_entry(&sc, "types", 'u', &source);
	dbuf_dict_entry(&sc, "multiple", 'b', &(int){ 1 });
	dbuf_dict_entry(&sc, "cursor_mode", 'u', &cursor);
	dbuf_dict_entry(&sc, "persist_mode", 'u', &persist);
	if (have)
		dbuf_dict_entry(&sc, "restore_token", 's', saved);
	token_make(tok, sizeof tok, "csel");
	dbuf_dict_entry(&sc, "handle_token", 's', tok);
	dbuf_dict_close(&sc, d);
	bool sel_ok = request(b, &a, 20.0, tok, PORTAL_BUS, IF_SC,
						  "SelectSources", "oa{sv}", &sc);
	bool retried = false;
	if (sel_ok && a.code != 0 && strstr(a.error, "cursor mode")) {
		/* An embedded cursor this portal does not offer: ask for no
		 * cursor, which every version of it takes. */
		dbus_msg_free(&a.msg);
		dbuf_free(&sc);
		retried = true;
		cursor  = 1;
		sc      = (DBuf){ 0 };
		dbuf_obj(&sc, sess);
		d = dbuf_dict_open(&sc);
		dbuf_dict_entry(&sc, "types", 'u', &source);
		dbuf_dict_entry(&sc, "multiple", 'b', &(int){ 1 });
		dbuf_dict_entry(&sc, "cursor_mode", 'u', &cursor);
		dbuf_dict_entry(&sc, "persist_mode", 'u', &persist);
		if (have)
			dbuf_dict_entry(&sc, "restore_token", 's', saved);
		token_make(tok, sizeof tok, "csel");
		dbuf_dict_entry(&sc, "handle_token", 's', tok);
		dbuf_dict_close(&sc, d);
		sel_ok = request(b, &a, 20.0, tok, PORTAL_BUS, IF_SC,
						 "SelectSources", "oa{sv}", &sc);
	}
	if (!sel_ok || a.code != 0) {
		dbus_msg_free(&a.msg);
		dbuf_free(&sc);
		dbus_close(b);
		fprintf(stderr, "portal: SelectSources refused\n");
		return 1;
	}
	dbuf_free(&sc);
	dbus_msg_free(&a.msg);
	if (retried)
		fprintf(stderr, "portal: this portal refuses an embedded "
						"cursor; the picture has none\n");

	/* Start: the session, an empty parent window, then the options. */
	DBuf st = { 0 };
	dbuf_obj(&st, sess);
	dbuf_str(&st, "");
	d = dbuf_dict_open(&st);
	token_make(tok, sizeof tok, "cstart");
	dbuf_dict_entry(&st, "handle_token", 's', tok);
	dbuf_dict_close(&st, d);
	if (!request(b, &a, 30.0, tok, PORTAL_BUS, IF_SC, "Start", "osa{sv}",
				 &st) ||
		a.code != 0) {
		dbus_msg_free(&a.msg);
		dbuf_free(&st);
		dbus_close(b);
		fprintf(stderr, "portal: Start refused -- no recording\n");
		return 1;
	}
	dbuf_free(&st);
	{
		DCur c;
		answer_cursor(&c, &a);
		char rt[256];
		if (dcur_dict_find_str(&c, "restore_token", rt, sizeof rt))
			token_save("screencast-token.json", rt);
	}
	struct stream streams[8];
	const int      n = cast_streams(&a, streams, 8);
	dbus_msg_free(&a.msg);
	if (n == 0) {
		dbus_call(b, PORTAL_BUS, sess, IF_SESSION, "Close", "");
		dbus_close(b);
		fprintf(stderr, "portal: the session started with no stream\n");
		return 1;
	}
	printf("portal: %d stream(s): node %u\n", n, streams[0].node);

	/* OpenPipeWireRemote: a descriptor back over the bus. */
	DBuf op = { 0 };
	dbuf_obj(&op, sess);
	d = dbuf_dict_open(&op);
	dbuf_dict_close(&op, d);
	if (!dbus_call_with(b, PORTAL_BUS, PORTAL_PATH, IF_SC,
						"OpenPipeWireRemote", "oa{sv}", &op)) {
		dbuf_free(&op);
		dbus_close(b);
		fprintf(stderr, "portal: no PipeWire remote\n");
		return 1;
	}
	dbuf_free(&op);
	const int pwfd = dbus_take_fd(b);
	if (pwfd < 0) {
		dbus_close(b);
		fprintf(stderr, "portal: OpenPipeWireRemote gave no descriptor\n");
		return 1;
	}

	/* gst-launch reads the node from the descriptor into the file. The
	 * descriptor reaches it by `%d`, inherited (gst-launch keeps it open
	 * across exec). */
	char cmd[2048];
	snprintf(cmd, sizeof cmd,
			 "gst-launch-1.0 -e -q pipewiresrc fd=%d path=%u "
			 "do-timestamp=true always-copy=true ! videoconvert ! "
			 "x264enc speed-preset=ultrafast tune=zerolatency qp-min=0 "
			 "qp-max=8 ! matroskamux ! filesink location='%s'",
			 pwfd, streams[0].node, dest);
	snprintf(cmd + strlen(cmd), sizeof cmd - strlen(cmd),
			 " >/dev/null 2>'%s.log' &", dest);
	if (system(cmd) != 0) {
		close(pwfd);
		dbus_close(b);
		fprintf(stderr, "portal: gst-launch would not start\n");
		return 1;
	}
	close(pwfd);
	/* For `seconds`, then a SIGINT so the muxer writes out (-e). */
	char kill_cmd[256];
	snprintf(kill_cmd, sizeof kill_cmd,
			 "sleep %.1f; pkill -INT -f 'pipewiresrc fd=%d'", seconds, pwfd);
	if (system(kill_cmd) != 0)
		{ /* the recording may already have ended */ }
	dbus_call(b, PORTAL_BUS, sess, IF_SESSION, "Close", "");
	dbus_close(b);
	printf("portal: recording at %s\n", dest);
	return 0;
}

/* The tokens this tool keeps, taken away: a desktop's grant ends with them,
 * and the next --consent or capture asks again. One that is not there is no
 * error. */
static int do_forget(void)
{
	static const char *const FILES[] = { "portal-token.json",
										 "screencast-token.json" };
	int bad = 0;
	for (size_t i = 0; i < sizeof FILES / sizeof FILES[0]; i++) {
		char path[512];
		state_path(path, sizeof path, FILES[i]);
		if (remove(path) == 0)
			printf("forgot %s\n", path);
		else if (errno != ENOENT) {
			fprintf(stderr, "portal: could not remove %s: %s\n", path,
					strerror(errno));
			bad = 1;
		}
	}
	return bad;
}

int main(int argc, char **argv)
{
	/* A bus that has gone closes its end under a write; a round that says
	 * so is worth more than one killed by SIGPIPE. */
	signal(SIGPIPE, SIG_IGN);
	if (argc > 1 && !strcmp(argv[1], "--probe"))
		return do_probe();
	if (argc > 1 && !strcmp(argv[1], "--status"))
		return do_status();
	if (argc > 1 && !strcmp(argv[1], "--consent"))
		return do_consent();
	if (argc > 1 && !strcmp(argv[1], "--forget"))
		return do_forget();
	if (argc > 1 && !strcmp(argv[1], "--serve"))
		return do_serve();
	if (argc > 2 && !strcmp(argv[1], "--screenshot"))
		return do_screenshot(argv[2]);
	if (argc > 3 && !strcmp(argv[1], "--record")) {
		double secs = 0.0;
		if (!number(argv[2], &secs))
			goto usage;
		return do_record(secs, argv[3]);
	}
	double d[2];
	if (argc > 3 && !strcmp(argv[1], "--move")) {
		if (!number(argv[2], &d[0]) || !number(argv[3], &d[1]))
			goto usage;
		return with_session(false, move_fn, d, "a move");
	}
	int v[2];
	if (argc > 3 && (!strcmp(argv[1], "--key") ||
					 !strcmp(argv[1], "--button"))) {
		if (!number(argv[2], &d[0]) || !number(argv[3], &d[1]))
			goto usage;
		v[0] = (int)d[0];
		v[1] = (int)d[1];
		return with_session(false, argv[1][2] == 'k' ? key_fn : button_fn, v,
							argv[1][2] == 'k' ? "a key" : "a button");
	}
usage:
	fprintf(stderr,
			"portal: --probe | --status | --consent | --forget | --serve | "
			"--move <dx> <dy> | --key <evdev> <0|1> | "
			"--button <code> <0|1> | --screenshot <file> | "
			"--record <s> <file>\n");
	return 2;
}
