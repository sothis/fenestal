/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The portal's hands, held open: portal --serve, one session for a round's
 * many small moves. See hands.h.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "hands.h"

struct Hands {
	int  in;  /* commands to the portal's stdin */
	int  out; /* its answers */
	int  owed; /* the answers to commands given up on, still to come */
	pid_t pid;
};

/* evdev's keys: the numbers src/backend/evdev_keys.h gives the three Linux
 * backends, and the names src/core/echo.c prints. */
static const struct {
	const char *name;
	int         code;
} KEYS[] = {
	{ "Escape", 1 }, { "1", 2 }, { "2", 3 }, { "3", 4 }, { "4", 5 },
	{ "5", 6 }, { "6", 7 }, { "7", 8 }, { "8", 9 }, { "9", 10 },
	{ "0", 11 }, { "Minus", 12 }, { "Equal", 13 }, { "Backspace", 14 },
	{ "Tab", 15 }, { "Q", 16 }, { "W", 17 }, { "E", 18 }, { "R", 19 },
	{ "T", 20 }, { "Y", 21 }, { "U", 22 }, { "I", 23 }, { "O", 24 },
	{ "P", 25 }, { "LBracket", 26 }, { "RBracket", 27 }, { "Enter", 28 },
	{ "LCtrl", 29 }, { "A", 30 }, { "S", 31 }, { "D", 32 }, { "F", 33 },
	{ "G", 34 }, { "H", 35 }, { "J", 36 }, { "K", 37 }, { "L", 38 },
	{ "Semicolon", 39 }, { "Apostrophe", 40 }, { "Grave", 41 },
	{ "LShift", 42 }, { "Backslash", 43 }, { "Z", 44 }, { "X", 45 },
	{ "C", 46 }, { "V", 47 }, { "B", 48 }, { "N", 49 }, { "M", 50 },
	{ "Comma", 51 }, { "Period", 52 }, { "Slash", 53 }, { "RShift", 54 },
	{ "KPMultiply", 55 }, { "LAlt", 56 }, { "Space", 57 },
	{ "CapsLock", 58 }, { "F1", 59 }, { "F2", 60 }, { "F3", 61 },
	{ "F4", 62 }, { "F5", 63 }, { "F6", 64 }, { "F7", 65 }, { "F8", 66 },
	{ "F9", 67 }, { "F10", 68 }, { "NumLock", 69 }, { "ScrollLock", 70 },
	{ "KP7", 71 }, { "KP8", 72 }, { "KP9", 73 }, { "KPSubtract", 74 },
	{ "KP4", 75 }, { "KP5", 76 }, { "KP6", 77 }, { "KPAdd", 78 },
	{ "KP1", 79 }, { "KP2", 80 }, { "KP3", 81 }, { "KP0", 82 },
	{ "KPDecimal", 83 }, { "IntlBackslash", 86 }, { "F11", 87 },
	{ "F12", 88 }, { "KPEnter", 96 }, { "RCtrl", 97 }, { "KPDivide", 98 },
	{ "PrintScreen", 99 }, { "RAlt", 100 }, { "Home", 102 }, { "Up", 103 },
	{ "PageUp", 104 }, { "Left", 105 }, { "Right", 106 }, { "End", 107 },
	{ "Down", 108 }, { "PageDown", 109 }, { "Insert", 110 },
	{ "Delete", 111 }, { "Pause", 119 }, { "LSuper", 125 },
	{ "RSuper", 126 }, { "Menu", 127 },
};

int hands_evdev(const char *name)
{
	for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++)
		if (!strcmp(KEYS[i].name, name))
			return KEYS[i].code;
	return -1;
}

const char *hands_name(int evdev)
{
	for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++)
		if (KEYS[i].code == evdev)
			return KEYS[i].name;
	return "";
}

static void nap(double s)
{
	struct timespec ts;
	ts.tv_sec  = (time_t)s;
	ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
	nanosleep(&ts, NULL);
}

/* One line from the helper, or false where it went or said nothing. */
static bool read_line(Hands *h, char *buf, size_t n, int ms)
{
	size_t got = 0;
	while (got + 1 < n) {
		struct pollfd p = { .fd = h->out, .events = POLLIN };
		const int     r = poll(&p, 1, ms);
		if (r <= 0)
			return false;
		char c;
		const ssize_t k = read(h->out, &c, 1);
		if (k <= 0)
			return false;
		if (c == '\n')
			break;
		buf[got++] = c;
	}
	buf[got] = '\0';
	return true;
}

/* One command and its reply, kept in `buf` for what follows the `ok`: `ok`,
 * or `err ...`, or nothing where the helper went. The session's own calls
 * wait on the bus, so a checker's patience is the timeout, not a poll. */
static bool command_reply(Hands *h, const char *line, char *buf, size_t n)
{
	const size_t len = strlen(line);
	if (write(h->in, line, len) != (ssize_t)len ||
		write(h->in, "\n", 1) != 1)
		return false;
	/* One line a command, in order: the answer to one given up on -- ssh may
	 * be silent for a minute before it gives a connection up, and the
	 * portal's own calls have ten seconds -- is read here first, and not
	 * taken for this one's. */
	for (h->owed++; h->owed > 0; h->owed--)
		if (!read_line(h, buf, n, 8000))
			return false;
	return !strncmp(buf, "ok", 2);
}

static bool command(Hands *h, const char *line)
{
	char buf[256];
	return command_reply(h, line, buf, sizeof buf);
}

Hands *hands_command(char *const argv[])
{
	/* A helper that went closes its end under a write; a round that says so
	 * is worth more than one killed by SIGPIPE. */
	signal(SIGPIPE, SIG_IGN);
	int to[2], back[2];
	if (pipe(to) != 0)
		return NULL;
	if (pipe(back) != 0) {
		close(to[0]);
		close(to[1]);
		return NULL;
	}
	const pid_t pid = fork();
	if (pid < 0) {
		close(to[0]);
		close(to[1]);
		close(back[0]);
		close(back[1]);
		return NULL;
	}
	if (pid == 0) {
		dup2(to[0], 0);
		dup2(back[1], 1);
		close(to[0]);
		close(to[1]);
		close(back[0]);
		close(back[1]);
		execvp(argv[0], argv);
		_exit(127);
	}
	close(to[0]);
	close(back[1]);
	Hands *h = calloc(1, sizeof *h);
	if (!h) {
		close(to[1]);
		close(back[0]);
		kill(pid, SIGTERM);
		waitpid(pid, NULL, 0);
		return NULL;
	}
	h->in  = to[1];
	h->out = back[0];
	h->pid = pid;
	/* This process's alone: inherited by a program started later, the
	 * helper's stdin would stay open past hands_close(). */
	(void)fcntl(h->in, F_SETFD, FD_CLOEXEC);
	(void)fcntl(h->out, F_SETFD, FD_CLOEXEC);
	/* The helper says `ready` once it can take commands: a uinput device
	 * is not found for a second after it is made, and the portal's session
	 * is not started before its bus answers. A helper that never says it
	 * is one that could not start. */
	char buf[256] = ""; /* read_line() that fails terminates nothing */
	if (!read_line(h, buf, sizeof buf, 30000) || strncmp(buf, "ready", 5)) {
		fprintf(stderr, "hands: the helper did not start: %s\n",
				buf[0] ? buf : "no answer");
		hands_close(h);
		return NULL;
	}
	return h;
}

Hands *hands_portal(const char *exe)
{
	char *argv[3];
	argv[0] = (char *)exe;
	argv[1] = (char *)"--serve";
	argv[2] = NULL;
	return hands_command(argv);
}

void hands_close(Hands *h)
{
	if (!h)
		return;
	/* EOF ends the portal's session, which releases what it left held. */
	close(h->in);
	close(h->out);
	int   status = 0;
	bool  reaped = false;
	for (int i = 0; i < 100; i++) {
		const pid_t r = waitpid(h->pid, &status, WNOHANG);
		if (r == h->pid) {
			reaped = true;
			break;
		}
		nap(0.05);
	}
	if (!reaped) {
		kill(h->pid, SIGTERM);
		waitpid(h->pid, &status, 0);
	}
	free(h);
}

bool hands_move(Hands *h, double dx, double dy)
{
	char line[128];
	snprintf(line, sizeof line, "move %.3f %.3f", dx, dy);
	return command(h, line);
}

bool hands_button(Hands *h, int code, bool down)
{
	char line[64];
	snprintf(line, sizeof line, "button %d %d", code, down ? 1 : 0);
	return command(h, line);
}

bool hands_key(Hands *h, int evdev, bool down)
{
	char line[64];
	snprintf(line, sizeof line, "key %d %d", evdev, down ? 1 : 0);
	return command(h, line);
}

bool hands_scroll(Hands *h, int axis, int steps)
{
	char line[64];
	snprintf(line, sizeof line, "scroll %d %d", axis, steps);
	return command(h, line);
}

/* Let go whether or not the press was answered: one that is only late is made
 * all the same, and the key would repeat through what comes after. */
bool hands_tap_key(Hands *h, int evdev, double hold)
{
	const bool down = hands_key(h, evdev, true);
	if (down)
		nap(hold);
	return hands_key(h, evdev, false) && down;
}

bool hands_touch(Hands *h, int slot, double fx, double fy)
{
	char line[96];
	snprintf(line, sizeof line, "touch %d %.5f %.5f", slot, fx, fy);
	return command(h, line);
}

bool hands_lift(Hands *h, int slot)
{
	char line[32];
	snprintf(line, sizeof line, "lift %d", slot);
	return command(h, line);
}

bool hands_palm(Hands *h, int slot)
{
	char line[32];
	snprintf(line, sizeof line, "palm %d", slot);
	return command(h, line);
}

bool hands_pad(Hands *h, bool on)
{
	return command(h, on ? "pad 1" : "pad 0");
}

bool hands_pad_button(Hands *h, int code, bool down)
{
	char line[64];
	snprintf(line, sizeof line, "padbtn %d %d", code, down ? 1 : 0);
	return command(h, line);
}

bool hands_pad_axis(Hands *h, int code, double v)
{
	char line[64];
	snprintf(line, sizeof line, "padaxis %d %.5f", code, v);
	return command(h, line);
}

bool hands_rumble(Hands *h, HandsRumble *r)
{
	char buf[256];
	memset(r, 0, sizeof *r);
	return command_reply(h, "rumble", buf, sizeof buf) &&
		   sscanf(buf, "ok %lu %lu %u %u %u", &r->plays, &r->stops,
				  &r->strong, &r->weak, &r->ms) == 5;
}
