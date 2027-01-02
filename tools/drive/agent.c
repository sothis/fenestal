/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The two agents, one line protocol. agent.h says what this is: the Windows
 * setup is round's, here so the stress round has it too.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "agent.h"
#include "platform.h"
#include "tree.h"

#define AGENT_TASK "fenestal-agent"
#define AGENT_EXE "fenestal-agent.exe"
#define AGENT_DRIVE "C:\\fenestal\\drive"
#define AGENT_CMD "agent.cmd"
/* The bridge (tools/mcpbridge.c) to the agent's own sockets, under a name of
 * its own there: it runs for as long as the agent does, and a round's staging
 * writes fenestal-mcp.exe. */
#define AGENT_LINK "fenestal-agent-link.exe"
/* The agent's sockets are called fnl- and not fenestal-: a bridge given no
 * path takes the newest fenestal-*.sock for a program's port. */
#define AGENT_NAME "fnl-agent-"
#define MAC_DRIVE "fenestal/drive"
#define MAC_AGENT "mac-agent"

/* The longest answer kept. The longest an agent has is a clipboard's: a round
 * pastes 640 KB, in base64. */
#define ANSWER_MAX (64u * 1024u * 1024u)

struct Agent {
	bool windows;
	char host[200];
	char ctl[600];
	pid_t ssh;   /* the master's ssh */
	pid_t child; /* the ssh whose last command is the Mac's agent, or the
				  * bridge to the Windows one */
	int   fd;    /* that command's stdin */
	int   fd_out; /* and its stdout */
	Str   in;    /* read off it and not yet an answer */
	char  name[48]; /* the Windows agent's sockets' */
	char  said[4096];
	int   timeout_ms;
	/* The last question's number, which its answer carries back. */
	unsigned seq;
	bool  iso;
	int   dpi; /* the Windows desktop's, as the agent greeted with it */
	char  dir[300];
};

static void nap(double s)
{
	struct timespec ts;
	ts.tv_sec  = (time_t)s;
	ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
	nanosleep(&ts, NULL);
}

/* A string quoted for a shell, as bare.c's has it. */
static void shell_quote(char *out, size_t n, const char *s)
{
	size_t at = 0;
	if (at + 1 < n)
		out[at++] = '\'';
	for (; *s && at + 1 < n; s++) {
		if (*s == '\'') {
			if (at + 4 >= n)
				break;
			memcpy(out + at, "'\\''", 4);
			at += 4;
		} else {
			out[at++] = *s;
		}
	}
	if (at + 1 < n)
		out[at++] = '\'';
	out[at] = '\0';
}

/* base64, the alphabet with its padding: what the agent's verbs take, name
 * and command line alike. */
static void b64_enc(const char *in, size_t n, char *out, size_t cap)
{
	static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
							"abcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t at = 0;
	for (size_t i = 0; i < n && at + 5 < cap; i += 3) {
		const unsigned a = (unsigned char)in[i];
		const unsigned b = i + 1 < n ? (unsigned char)in[i + 1] : 0;
		const unsigned c = i + 2 < n ? (unsigned char)in[i + 2] : 0;
		const unsigned v = a << 16 | b << 8 | c;
		out[at++]        = T[(v >> 18) & 63];
		out[at++]        = T[(v >> 12) & 63];
		out[at++]        = i + 1 < n ? T[(v >> 6) & 63] : '=';
		out[at++]        = i + 2 < n ? T[v & 63] : '=';
	}
	out[at] = '\0';
}

static void b64_line(const char *text, char *out, size_t n)
{
	b64_enc(text, strlen(text), out, n);
}

/* The same onto a string's end, whole whatever its length. */
static void b64_str(Str *s, const char *text)
{
	const size_t len = strlen(text), cap = len / 3 * 4 + 9;
	char        *out = malloc(cap);
	if (!out)
		return;
	b64_enc(text, len, out, cap);
	str_adds(s, out);
	free(out);
}

/* `cmd` run there over the held connection, its standard input and output
 * two pipes of this process's: its ssh's pid, or -1 with nothing open. */
static pid_t ssh_pipes(const Agent *a, const char *cmd, int *in, int *out)
{
	int to[2], back[2];
	if (pipe(to) != 0)
		return -1;
	if (pipe(back) != 0) {
		close(to[0]);
		close(to[1]);
		return -1;
	}
	const pid_t child = fork();
	if (child < 0) {
		close(to[0]);
		close(to[1]);
		close(back[0]);
		close(back[1]);
		return -1;
	}
	if (child == 0) {
		dup2(to[0], 0);
		dup2(back[1], 1);
		close(to[0]);
		close(to[1]);
		close(back[0]);
		close(back[1]);
		static char ssh_w[] = "ssh", opt_w[] = "-o";
		static char batch_w[] = "BatchMode=yes", s_w[] = "-S";
		char *argv[] = { ssh_w, s_w, (char *)a->ctl, opt_w, batch_w,
						 (char *)a->host, (char *)cmd, NULL };
		execvp("ssh", argv);
		_exit(127);
	}
	close(to[0]);
	close(back[1]);
	*in  = to[1];
	*out = back[0];
	/* Nor in a program started from here, for agent_let_go_of()'s reason. */
	(void)fcntl(*in, F_SETFD, FD_CLOEXEC);
	(void)fcntl(*out, F_SETFD, FD_CLOEXEC);
	return child;
}

/* The agent's line let go of, and the ssh that carried it ended. */
static void link_close(Agent *a)
{
	if (a->fd >= 0)
		close(a->fd);
	if (a->fd_out >= 0)
		close(a->fd_out);
	a->fd = a->fd_out = -1;
	a->in.n = 0;
	if (a->child > 0) {
		kill(a->child, SIGTERM);
		waitpid(a->child, NULL, 0);
		a->child = 0;
	}
}

static bool agent_say(Agent *a, char *line, size_t len, char *said, size_t n);

/* The last line the agent answered, read only where a caller parses it. */
bool agent_ask(Agent *a, char *said, size_t n, const char *fmt, ...)
{
	/* Whole whatever its length: a program's environment goes in one. */
	va_list ap;
	va_start(ap, fmt);
	const int want = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	char *line = want >= 0 ? malloc((size_t)want + 2) : NULL;
	if (!line)
		return false;
	va_start(ap, fmt);
	vsnprintf(line, (size_t)want + 1, fmt, ap);
	va_end(ap);
	const bool ok = agent_say(a, line, (size_t)want, said, n);
	free(line);
	return ok;
}

/* One answer line off the agent, whole whatever its length up to ANSWER_MAX --
 * a clipboard comes back as one line of base64 -- into *got (malloc'd,
 * NUL-terminated, no newline): 1, 0 where the agent's patience was up before
 * its newline came, -1 where it hung up, said more than that or no memory was
 * left. What follows the newline is the next answer's, and is kept. */
static int agent_line(Agent *a, char **got)
{
	const double end  = now_s() + a->timeout_ms / 1000.0;
	size_t       seen = 0;
	*got              = NULL;
	for (;;) {
		const char *nl = a->in.n > seen
							 ? memchr(a->in.p + seen, '\n', a->in.n - seen)
							 : NULL;
		if (nl) {
			const size_t len  = (size_t)(nl - a->in.p);
			char        *line = malloc(len + 1);
			if (!line)
				return -1;
			memcpy(line, a->in.p, len);
			line[len] = '\0';
			a->in.n  -= len + 1;
			memmove(a->in.p, nl + 1, a->in.n);
			*got = line;
			return 1;
		}
		seen = a->in.n;
		if (seen > ANSWER_MAX)
			return -1;
		/* Before every read: an answer begun and never ended is no answer
		 * either. */
		const double left = end - now_s();
		if (left <= 0.0)
			return 0;
		struct pollfd pf = { .fd = a->fd_out, .events = POLLIN };
		const int     p  = poll(&pf, 1, (int)(left * 1000.0) + 1);
		if (p < 0 && errno != EINTR)
			return -1;
		if (p <= 0)
			continue;
		char          buf[16384];
		const ssize_t r = read(a->fd_out, buf, sizeof buf);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return -1;
		str_add(&a->in, buf, (size_t)r);
	}
}

/* `line`, `len` long with room for its end, sent and answered: the answer
 * whole, malloc'd, `ok` whether it began "ok"; NULL where none came. Each
 * question goes out as `#<n> <question>` and its answer comes back as
 * `#<n> <answer>`: an answer to one given up on, which may come at any time
 * after, carries its own number and is passed over, where a protocol that
 * numbered nothing took it for the next question's. An answer with no
 * number is an agent from before the numbers, and taken as it was. The
 * lines said on stderr are cut, since a clipboard's line is a megabyte. */
static char *agent_say_whole(Agent *a, char *line, size_t len, bool *ok)
{
	*ok           = false;
	line[len]     = '\n';
	line[len + 1] = '\0';
	char tag[24];
	const unsigned seq = ++a->seq;
	const int      tn  = snprintf(tag, sizeof tag, "#%u ", seq);
	size_t         off = 0;
	while (off < (size_t)tn) {
		const ssize_t w = write(a->fd, tag + off, (size_t)tn - off);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return NULL;
		}
		off += (size_t)w;
	}
	off = 0;
	while (off < len + 1) {
		const ssize_t w = write(a->fd, line + off, len + 1 - off);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return NULL;
		}
		off += (size_t)w;
	}
	line[len] = '\0';
	for (;;) {
		char     *got = NULL;
		const int r   = agent_line(a, &got);
		if (r <= 0 || !got) {
			fprintf(stderr, "agent: %s %s '%.200s'\n", a->host,
					r == 0 ? "did not answer" : "hung up on", line);
			return NULL;
		}
		const char *ans = NULL;
		if (got[0] != '#') {
			ans = got;
		} else {
			char               *end = NULL;
			const unsigned long k   = strtoul(got + 1, &end, 10);
			if (end && *end == ' ' && k == seq)
				ans = end + 1;
			else if (end && *end == '\0' && k == seq)
				ans = end;
		}
		if (!ans) {
			/* A late answer to a question given up on. */
			free(got);
			continue;
		}
		memmove(got, ans, strlen(ans) + 1);
		snprintf(a->said, sizeof a->said, "%s", got);
		*ok = strncmp(got, "ok", 2) == 0;
		if (!*ok)
			fprintf(stderr, "agent: %s said '%.200s' to '%.200s'\n",
					a->host, got, line);
		return got;
	}
}

/* The same, the answer's head copied to `said` where one came. */
static bool agent_say(Agent *a, char *line, size_t len, char *said, size_t n)
{
	bool  ok  = false;
	char *got = agent_say_whole(a, line, len, &ok);
	if (got && said) {
		snprintf(said, n, "%s", got);
		/* A caller reads what follows "ok ": an "ok" alone has nothing
		 * there. */
		if (n > 3 && strlen(said) < 3)
			said[3] = '\0';
	}
	free(got);
	return ok;
}

bool agent_ssh(Agent *a, const char *cmd, Str *out, int *rc)
{
	/* Whole whatever its length: a command cut short is another command. */
	const size_t qn = 4 * strlen(cmd) + 3;
	char        *q  = malloc(qn);
	if (!q)
		return false;
	shell_quote(q, qn, cmd);
	Str run = { 0 };
	/* Bounded as every ssh of the harness's is (ssh_opts()): a command
	 * that hangs on the laptop must not hold the round. */
	str_addf(&run, "%sssh -n -o BatchMode=yes -S '%.500s' %.200s ",
			 ssh_bound(SSH_BOUND_S), a->ctl, a->host);
	str_adds(&run, q);
	free(q);
	const bool ok = sh_run(run.p, out, rc);
	str_free(&run);
	return ok;
}

static Agent *agent_windows_conn(const char *host, bool keep, char *why,
								 size_t n);

/* Whether Windows answers there, `why` saying what does instead. A laptop
 * that boots more than one system may be up in another under the same name,
 * and there every cmd.exe line is a shell's syntax error. */
static bool laptop_in_windows(const char *host, char *why, size_t n)
{
	char q[500], cmd[900];
	shell_quote(q, sizeof q, host);
	snprintf(cmd, sizeof cmd,
			 "%sssh -n %s %s ver 2>/dev/null", ssh_bound(SSH_BOUND_S),
			 ssh_opts(NULL), q);
	Str        o  = { 0 };
	int        rc = -1;
	const bool up = sh_run(cmd, &o, &rc) && rc == 0 && o.p &&
					strstr(o.p, "Windows") != NULL;
	str_free(&o);
	if (up)
		return true;
	char other[64] = "";
	snprintf(cmd, sizeof cmd,
			 "%sssh -n %s %s uname -s 2>/dev/null",
			 ssh_bound(SSH_BOUND_S), ssh_opts(NULL), q);
	Str u = { 0 };
	if (sh_run(cmd, &u, &rc) && rc == 0 && u.p) {
		size_t l = strlen(u.p);
		while (l && (u.p[l - 1] == '\n' || u.p[l - 1] == '\r'))
			l--;
		snprintf(other, sizeof other, "%.*s", (int)l, u.p);
	}
	str_free(&u);
	if (other[0])
		snprintf(why, n,
				 "%s is up in %s, not Windows -- "
				 "build/linux/linux-x86_64-v2/release/power boot %s windows",
				 host, other, host);
	else
		snprintf(why, n, "%s is not reachable", host);
	return false;
}

bool agent_windows_p(Agent *a)
{
	return a && a->windows;
}

Agent *agent_windows(const char *host, char *why, size_t n)
{
	return agent_windows_conn(host, false, why, n);
}

Agent *agent_windows_keep(const char *host, char *why, size_t n)
{
	return agent_windows_conn(host, true, why, n);
}

/* ---- the Windows agent --------------------------------------------------- */

static bool ssh_master(Agent *a)
{
	char master[2400];
	snprintf(master, sizeof master,
			 "exec ssh -M -S '%.500s' -N -o BatchMode=yes "
			 "-o ServerAliveInterval=15 %.500s",
			 a->ctl, a->host);
	const pid_t ssh = fork();
	if (ssh < 0)
		return false;
	if (ssh == 0) {
		char err[700];
		snprintf(err, sizeof err, "%s.err", a->ctl);
		const int fd = open(err, O_WRONLY | O_CREAT | O_TRUNC, 0600);
		if (fd >= 0) {
			dup2(fd, 2);
			close(fd);
		}
		static char sh_w[] = "sh", c_w[] = "-c";
		char *argv[] = { sh_w, c_w, master, NULL };
		execvp("sh", argv);
		_exit(127);
	}
	a->ssh = ssh;
	char check[1200];
	snprintf(check, sizeof check,
			 "ssh -o BatchMode=yes -S '%s' -O check %.500s 2>/dev/null",
			 a->ctl, a->host);
	bool up = false;
	for (int i = 0; i < 150 && !up; i++) {
		Str o = { 0 };
		int r = -1;
		up = sh_run(check, &o, &r) && r == 0;
		str_free(&o);
		if (!up)
			nap(0.1);
	}
	return up;
}

/* The agent program as a Windows tree here built it, the newest of the
 * trees that have one: it is the same program in each, and a round's
 * variant is the testbed's, not the agent's. */
static bool agent_exe(const char *root, char *out, size_t n)
{
	static const char *const TREES[] = {
		"win64/win64-clang-ucrt/release", "win64/win64-gcc-ucrt/release",
		"win64/win64-msvc/release",       "win64/win64-clang-ucrt/gc",
		"win64/win64-gcc-ucrt/gc",       "win64/win64-msvc/gc",
	};
	time_t newest = 0;
	out[0]        = '\0';
	for (size_t i = 0; i < sizeof TREES / sizeof TREES[0]; i++) {
		char        p[1200];
		struct stat st;
		snprintf(p, sizeof p, "%.1000s/build/%s/" AGENT_EXE, root, TREES[i]);
		if (stat(p, &st) == 0 && (!out[0] || st.st_mtime > newest)) {
			newest = st.st_mtime;
			snprintf(out, n, "%s", p);
		}
	}
	return out[0] != '\0';
}

/* A name no other account there can have put a socket under first. */
static bool name_new(char *out, size_t n)
{
	unsigned char b[12];
	const int     fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	const bool    ok = fd >= 0 && read(fd, b, sizeof b) == (ssize_t)sizeof b;
	if (fd >= 0)
		close(fd);
	if (!ok)
		return false;
	size_t at = (size_t)snprintf(out, n, "%s", AGENT_NAME);
	for (size_t i = 0; i < sizeof b && at + 3 <= n; i++)
		at += (size_t)snprintf(out + at, n - at, "%02x", b[i]);
	return true;
}

/* `local` copied into the laptop's drive directory as `name`. */
static bool win_put(Agent *a, const char *local, const char *name)
{
	char qctl[800], qfrom[2400], to[400], qto[800];
	shell_quote(qctl, sizeof qctl, a->ctl);
	shell_quote(qfrom, sizeof qfrom, local);
	snprintf(to, sizeof to, "%.190s:C:/fenestal/drive/%.180s", a->host, name);
	shell_quote(qto, sizeof qto, to);
	Str cmd = { 0 }, o = { 0 };
	str_addf(&cmd, "scp -q -o BatchMode=yes -o ControlPath=%s ", qctl);
	str_addf(&cmd, "%s %s", qfrom, qto);
	int        rc   = -1;
	const bool sent = sh_run(cmd.p, &o, &rc) && rc == 0;
	str_free(&cmd);
	str_free(&o);
	return sent;
}

/* The bridge's command for one of the agent's two sockets. The path in quotes
 * for a %TEMP% with a space in it, and not the program, whose quote would be
 * the line's first: cmd.exe takes that one and the last away. */
static void win_link(const Agent *a, const char *suffix, char *out, size_t n)
{
	snprintf(out, n, AGENT_DRIVE "\\" AGENT_LINK " \"%%TEMP%%\\%s%s.sock\"",
			 a->name, suffix);
}

/* The agent's socket waited for and dialled, and the agent greeted, until
 * `end`; `seen` whether the socket came. A bridge's first run after a fresh
 * copy has failed on a laptop (env.c's agent_start()), so one that brings no
 * greeting is started again. */
static bool win_connect(Agent *a, double end, bool *seen)
{
	char there[300], cmd[300];
	snprintf(there, sizeof there,
			 "if exist \"%%TEMP%%\\%s.sock\" echo up", a->name);
	win_link(a, "", cmd, sizeof cmd);
	*seen = false;
	for (; now_s() < end; nap(0.2)) {
		Str        o  = { 0 };
		int        rc = -1;
		const bool up = agent_ssh(a, there, &o, &rc) && rc == 0 && o.p &&
						strstr(o.p, "up");
		str_free(&o);
		if (!up)
			continue;
		*seen = true;
		const pid_t ssh = ssh_pipes(a, cmd, &a->fd, &a->fd_out);
		if (ssh < 0)
			return false;
		a->child = ssh;
		char said[256];
		if (agent_ask(a, said, sizeof said, "hello")) {
			if (sscanf(said, "ok dpi %d", &a->dpi) != 1)
				a->dpi = 0;
			return true;
		}
		link_close(a);
	}
	return false;
}

/* `keep` leaves what is running on the desktop running: no stale program
 * is killed, and a task still counted as running is waited out and not
 * ended, since a check made after a suspend must not take the window it
 * is there to ask about. */
static Agent *agent_windows_conn(const char *host, bool keep, char *why,
								 size_t n)
{
	if (!laptop_in_windows(host, why, n))
		return NULL;
	Agent *a = calloc(1, sizeof *a);
	if (!a)
		return NULL;
	a->windows = true;
	a->fd = a->fd_out = -1;
	a->timeout_ms = 30000;
	snprintf(a->host, sizeof a->host, "%s", host);
	snprintf(a->dir, sizeof a->dir, "%s/fnl-agent-%ld", socket_dir(),
			 (long)getpid());
	pf_mkdir(a->dir);
	snprintf(a->ctl, sizeof a->ctl, "%s/ssh", a->dir);

	const bool dbg = getenv("FNL_DRIVE_AGENT_DEBUG") != NULL;
	if (!name_new(a->name, sizeof a->name)) {
		snprintf(why, n, "no random name for the agent's sockets");
		agent_close(a);
		return NULL;
	}
	if (dbg)
		fprintf(stderr, "agent: %s: master\n", host);
	if (!ssh_master(a)) {
		char said[400] = "";
		char err[700];
		snprintf(err, sizeof err, "%s.err", a->ctl);
		FILE *f = fopen(err, "r");
		if (f) {
			char ln[400];
			while (fgets(ln, sizeof ln, f))
				snprintf(said, sizeof said, "%.380s", ln);
			fclose(f);
		}
		said[strcspn(said, "\r\n")] = '\0';
		snprintf(why, n, "no ssh to %s%s%s", host, said[0] ? ": " : "",
				 said);
		agent_close(a);
		return NULL;
	}
	Str o  = { 0 };
	int rc = -1;
	if (!agent_ssh(a, "schtasks /query /tn " AGENT_TASK, &o, &rc) || rc != 0) {
		snprintf(why, n,
				 "no scheduled task %s on %s -- tools/drive/"
				 "native-windows.md registers one",
				 AGENT_TASK, host);
		str_free(&o);
		agent_close(a);
		return NULL;
	}
	str_free(&o);
	char self[1024], root[1024];
	if (!pf_self_dir(self, sizeof self)) {
		snprintf(why, n, "cannot find this program's directory");
		agent_close(a);
		return NULL;
	}
	snprintf(root, sizeof root, "%.1000s" TREE_UP, self);
	char agent_src[1200];
	if (!agent_exe(root, agent_src, sizeof agent_src)) {
		snprintf(why, n,
				 "no %s is built here -- ./build.sh win64-clang-ucrt builds it",
				 AGENT_EXE);
		agent_close(a);
		return NULL;
	}
	/* The bridge beside it: the same tree's. */
	char link_src[1300];
	snprintf(link_src, sizeof link_src, "%.*sfenestal-mcp.exe",
			 (int)(strlen(agent_src) - strlen(AGENT_EXE)), agent_src);
	/* What the agent writes goes in a directory of its own, the one below
	 * C:\fenestal its account may write once --setup has been there. Made by
	 * --setup; here for a machine set up before it was, or emptied since. */
	agent_ssh(a,
			  "if not exist " AGENT_OUT " (mkdir " AGENT_OUT " & icacls "
			  AGENT_OUT " /grant \"%USERNAME%:(OI)(CI)M\" >nul 2>nul)",
			  &o, &rc);
	str_free(&o);
	/* Windows will not write over an image a process still runs -- the
	 * last round's agent, not yet gone -- and does rename one: moved
	 * aside, and the one moved aside last time deleted where nothing runs
	 * it any more. */
	static const char *const ASIDE[] = { AGENT_EXE, AGENT_LINK };
	for (int i = 0; i < 2; i++) {
		char mv[500];
		snprintf(mv, sizeof mv,
				 "if exist %s\\%s (del /f /q %s\\%s.old 2>nul & "
				 "move /y %s\\%s %s\\%s.old >nul)",
				 AGENT_DRIVE, ASIDE[i], AGENT_DRIVE, ASIDE[i], AGENT_DRIVE,
				 ASIDE[i], AGENT_DRIVE, ASIDE[i]);
		agent_ssh(a, mv, &o, &rc);
		str_free(&o);
	}
	char cmd_src[400];
	snprintf(cmd_src, sizeof cmd_src, "%.300s/" AGENT_CMD, a->dir);
	FILE *lf = fopen(cmd_src, "w");
	if (!lf) {
		snprintf(why, n, "no temporary file");
		agent_close(a);
		return NULL;
	}
	/* conhost --headless: a console the agent and its programs share,
	 * with no window on the desktop under test. */
	fprintf(lf, "@start \"\" conhost.exe --headless \"%s\\%s\" %s\r\n",
			AGENT_DRIVE, AGENT_EXE, a->name);
	const bool written = fclose(lf) == 0;
	const bool sent    = written && win_put(a, agent_src, AGENT_EXE) &&
					  win_put(a, link_src, AGENT_LINK) &&
					  win_put(a, cmd_src, AGENT_CMD);
	remove(cmd_src);
	if (dbg)
		fprintf(stderr, "agent: %s: copied %d\n", host, (int)sent);
	if (!sent) {
		snprintf(why, n, "the agent was not copied to %s", host);
		agent_close(a);
		return NULL;
	}
	if (!keep) {
		agent_ssh(a, "schtasks /end /tn " AGENT_TASK, &o, &rc);
		str_free(&o);
	} else {
		bool ready = false;
		for (int tries = 0; tries < 40 && !ready; tries++) {
			Str q  = { 0 };
			int qr = -1;
			ready =
				agent_ssh(a, "schtasks /query /tn " AGENT_TASK " /fo list",
						  &q, &qr) &&
				qr == 0 && q.p && !strstr(q.p, "Running");
			str_free(&q);
			if (!ready)
				nap(0.25);
		}
		if (!ready) {
			snprintf(why, n,
					 "the task %s is still running on %s, and ending it "
					 "would take the window with it",
					 AGENT_TASK, host);
			agent_close(a);
			return NULL;
		}
	}
	/* No agent runs by here, and one that was ended took no socket with it. */
	agent_ssh(a, "del /q \"%TEMP%\\" AGENT_NAME "*.sock\" 2>nul", &o, &rc);
	str_free(&o);
	if (dbg)
		fprintf(stderr, "agent: %s: running the task\n", host);
	const bool ran =
		agent_ssh(a, "schtasks /run /tn " AGENT_TASK, &o, &rc) && rc == 0;
	str_free(&o);
	if (dbg)
		fprintf(stderr, "agent: %s: task ran %d\n", host, (int)ran);
	if (!ran) {
		snprintf(why, n, "the task %s would not run on %s", AGENT_TASK,
				 host);
		agent_close(a);
		return NULL;
	}
	bool seen = false;
	if (!win_connect(a, now_s() + 40.0, &seen)) {
		if (seen)
			snprintf(why, n, "the agent on %s did not greet", host);
		else
			snprintf(why, n,
					 "the agent on %s never listened -- is its user logged "
					 "in to the desktop, and is %s built since its source "
					 "changed?",
					 host, AGENT_EXE);
		agent_close(a);
		return NULL;
	}
	char said[256];
	/* Asked now and not met mid-round: behind the lock screen the agent
	 * runs and answers, and no input it sends arrives anywhere. */
	if (!agent_ask(a, said, sizeof said, "ptr")) {
		snprintf(why, n,
				 "the desktop of %s is locked, or showing a prompt that "
				 "has the input",
				 host);
		agent_close(a);
		return NULL;
	}
	const char *v = getenv("FNL_DRIVE_NATIVE_BUSY");
	const double busy = v && *v ? atof(v) : 120.0;
	char note[600], note_b[900], idle[128];
	/* Asked even with the busy check off, for the note it names. */
	snprintf(note, sizeof note, AGENT_OUT "\\last-input");
	b64_line(note, note_b, sizeof note_b);
	if (agent_ask(a, idle, sizeof idle, "idle %s", note_b) && busy > 0) {
		const long ms = strtol(idle + 3, NULL, 10);
		if (ms >= 0 && ms < (long)(busy * 1000)) {
			snprintf(why, n,
					 "somebody was at %s %ld s ago, and a round types "
					 "into its desktop -- FNL_DRIVE_NATIVE_BUSY=0 to "
					 "drive it anyway",
					 host, ms / 1000);
			agent_close(a);
			return NULL;
		}
	}
	/* A round that died left its window behind for this one to find: ended
	 * only once nobody is found at the machine, whose program it may be. */
	if (!keep)
		agent_ask(a, NULL, 0, "kill fenestal-testbed fenestal-dev");
	return a;
}

static void relay_write(int fd, const char *p, size_t n)
{
	while (n) {
		const ssize_t w = write(fd, p, n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return;
		}
		p += w;
		n -= (size_t)w;
	}
}

/* The agent's own connection closed in a relay's process: held there it
 * would outlive a harness that was killed, and the agent goes by its end
 * to give the input back and end the program. */
static void agent_let_go_of(Agent *a)
{
	if (a->fd >= 0)
		close(a->fd);
	if (a->fd_out >= 0)
		close(a->fd_out);
}

/* The relay's whole life, in its own process: the agent's second socket
 * dialled, the program's bytes to `to_fd` up to the 0x1e the agent puts after
 * them, and the `exit <code>` line after that read. What the relay is to exit
 * with: the code's low byte, 1 for a code whose low byte is 0 (an NTSTATUS),
 * and 125 where no code came. `tell` says so in `to_fd` too, where that is a
 * reader's and not the program's log. */
static int relay_serve(const Agent *a, int to_fd, bool tell)
{
	char cmd[300];
	win_link(a, "-run", cmd, sizeof cmd);
	/* The bridge's input is held open and never written: its end is how a
	 * bridge is told that nobody is here. */
	int         in = -1, fd = -1;
	const pid_t ssh = ssh_pipes(a, cmd, &in, &fd);
	if (ssh < 0)
		return 125;
	char buf[4096];
	bool ended = false;
	Str  tail  = { 0 };
	for (;;) {
		const ssize_t got = read(fd, buf, sizeof buf);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			break;
		if (ended) {
			str_add(&tail, buf, (size_t)got);
			continue;
		}
		const char *end = memchr(buf, 0x1e, (size_t)got);
		if (!end) {
			relay_write(to_fd, buf, (size_t)got);
			continue;
		}
		const size_t before = (size_t)(end - buf);
		if (before)
			relay_write(to_fd, buf, before);
		ended = true;
		str_add(&tail, end + 1, (size_t)got - before - 1);
	}
	close(fd);
	close(in);
	while (waitpid(ssh, NULL, 0) < 0 && errno == EINTR)
		;
	char *w[4];
	int   nw = 0;
	if (tail.n) {
		char *p = tail.p;
		while (*p && nw < 4) {
			while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
				p++;
			if (!*p)
				break;
			w[nw++] = p;
			while (*p && *p != ' ' && *p != '\t' && *p != '\n' &&
				   *p != '\r')
				p++;
			if (*p)
				*p++ = '\0';
		}
	}
	if (nw != 2 || strcmp(w[0], "exit")) {
		static const char said[] =
			"the program's output stopped without its exit code\n";
		if (tell)
			relay_write(to_fd, said, sizeof said - 1);
		return 125;
	}
	const long code = strtol(w[1], NULL, 10);
	if (code && tell) {
		char said[80];
		snprintf(said, sizeof said, "the program left with 0x%08lX\n",
				 (unsigned long)code & 0xFFFFFFFFul);
		relay_write(to_fd, said, strlen(said));
	}
	return (int)(code & 0xff) ? (int)(code & 0xff) : (code ? 1 : 0);
}

bool agent_run(Agent *a, const char *exe, const char *args,
			   const char *const env[], int nenv, char *cmd, size_t cmdn,
			   ProcId *relay, const char *log_path, long *pid)
{
	if (!a->windows)
		return false;
	char e_b[1600], a_b[1200];
	b64_line(exe, e_b, sizeof e_b);
	b64_line(args ? args : "", a_b, sizeof a_b);
	Str call = { 0 };
	str_addf(&call, "run %s %s", e_b, a_b);
	for (int i = 0; i < nenv; i++) {
		str_addc(&call, ' ');
		b64_str(&call, env[i]);
	}
	/* The relay dials before `run` is asked, which waits for it. Its exit
	 * status is the program's, as agent_run_all()'s is: the log is the
	 * program's stderr alone, and the code after it is read off and not
	 * written there. */
	*relay = fork();
	if (*relay == 0) {
		agent_let_go_of(a);
		const int out =
			open(log_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
		if (out < 0)
			_exit(125);
		const int code = relay_serve(a, out, false);
		close(out);
		_exit(code);
	}
	nap(0.1);
	const int was = a->timeout_ms;
	a->timeout_ms = 90000;
	bool started = agent_ask(a, a->said, sizeof a->said, "%s",
							 call.p ? call.p : "");
	a->timeout_ms = was;
	str_free(&call);
	if (!started)
		return false;
	*pid = -1;
	if (sscanf(a->said, "ok %ld", pid) != 1 || *pid <= 0)
		return false;
	char socktest[900];
	snprintf(socktest, sizeof socktest,
			 "if exist \"%%TEMP%%\\fenestal-%ld.sock\" echo up", *pid);
	bool live = false;
	for (int i = 0; i < 300 && !live; i++) {
		Str po = { 0 };
		int pr = -1;
		live   = agent_ssh(a, socktest, &po, &pr) && pr == 0 && po.p &&
				 strstr(po.p, "up");
		str_free(&po);
		if (live)
			break;
		/* The relay ends with the program, and one that has ended opens no
		 * port however long it is waited for. */
		int st = 0;
		if (waitpid(*relay, &st, WNOHANG) == *relay) {
			*relay = 0;
			fprintf(stderr, "agent: the program ended before it had a port "
							"(%d)\n",
					WIFEXITED(st) ? WEXITSTATUS(st) : -1);
			return false;
		}
		nap(0.2);
	}
	if (!live)
		return false;
	/* No quotes anywhere: words() cuts this string, and cmd takes a quote
	 * as part of a name. */
	snprintf(cmd, cmdn,
			 "ssh -o BatchMode=yes -S %.400s %.200s %s\\fenestal-mcp "
			 "%%TEMP%%\\fenestal-%ld.sock",
			 a->ctl, a->host, AGENT_DRIVE, *pid);
	return true;
}

/* ---- the probes' side ---------------------------------------------------- */

static bool native_hosts_path(char *out, size_t n)
{
	const char *state = getenv("XDG_STATE_HOME");
	const char *home  = getenv("HOME");
	if (state && *state)
		snprintf(out, n, "%s/fenestal/native-hosts", state);
	else if (home && *home)
		snprintf(out, n, "%s/.local/state/fenestal/native-hosts", home);
	else
		return false;
	return true;
}

/* FNL_DRIVE_NATIVE's entries are comma between, a machine's devices after
 * its name; the file's are a line each, an address as a second word. */
bool agent_first(char *host, size_t n)
{
	const char *env = getenv("FNL_DRIVE_NATIVE");
	if (env && *env) {
		const char *p = env;
		while (*p == ' ' || *p == '\t')
			p++;
		const size_t l = strcspn(p, ":, \t");
		if (l) {
			snprintf(host, n, "%.*s", (int)l, p);
			return true;
		}
	}
	char file[600];
	if (!native_hosts_path(file, sizeof file))
		return false;
	FILE *f = fopen(file, "r");
	if (!f)
		return false;
	char line[512];
	bool ok = false;
	while (fgets(line, sizeof line, f)) {
		char *p = line;
		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p || *p == '#' || *p == '\n' || *p == '\r')
			continue;
		const size_t l = strcspn(p, " \t\r\n#");
		if (l) {
			snprintf(host, n, "%.*s", (int)l, p);
			ok = true;
		}
		break;
	}
	fclose(f);
	return ok;
}

bool agent_install(Agent *a, const char *local, char *there, size_t n)
{
	if (!a->windows)
		return false;
	char mk[400];
	snprintf(mk, sizeof mk, "if not exist \"%s\" mkdir \"%s\"",
			 AGENT_DRIVE, AGENT_DRIVE);
	Str  o  = { 0 };
	int  rc = -1;
	agent_ssh(a, mk, &o, &rc);
	str_free(&o);
	const char *base = strrchr(local, '/');
	base             = base ? base + 1 : local;
	if (!win_put(a, local, base))
		return false;
	snprintf(there, n, "%s\\%.180s", AGENT_DRIVE, base);
	return true;
}

bool agent_run_all(Agent *a, const char *exe, const char *args,
				   const char *const env[], int nenv, ProcId *relay,
				   long *pid, int to_fd)
{
	if (!a->windows)
		return false;
	char e_b[1600], a_b[2400];
	b64_line(exe, e_b, sizeof e_b);
	b64_line(args ? args : "", a_b, sizeof a_b);
	Str call = { 0 };
	str_addf(&call, "runall %s %s", e_b, a_b[0] ? a_b : "-");
	for (int i = 0; i < nenv; i++) {
		str_addc(&call, ' ');
		b64_str(&call, env[i]);
	}
	*relay = fork();
	if (*relay == 0) {
		agent_let_go_of(a);
		_exit(relay_serve(a, to_fd, true));
	}
	nap(0.1);
	const int was = a->timeout_ms;
	a->timeout_ms = 90000;
	const bool started =
		agent_ask(a, a->said, sizeof a->said, "%s", call.p ? call.p : "");
	a->timeout_ms = was;
	str_free(&call);
	if (!started)
		return false;
	*pid = -1;
	return sscanf(a->said, "ok %ld", pid) == 1 && *pid > 0;
}

bool agent_spawn(Agent *a, const char *exe, const char *args, const char *log,
				 long *pid)
{
	if (!a->windows)
		return false;
	char e_b[1600], a_b[2400], l_b[2400];
	b64_line(exe, e_b, sizeof e_b);
	b64_line(args ? args : "", a_b, sizeof a_b);
	b64_line(log, l_b, sizeof l_b);
	const bool debug = getenv("FNL_DRIVE_AGENT_DEBUG") != NULL;
	if (!agent_ask(a, a->said, sizeof a->said, "spawn %s %s %s", e_b,
				   a_b[0] ? a_b : "-", l_b))
		return false;
	if (debug)
		fprintf(stderr, "agent: spawn %s -> %s\n", exe, a->said);
	*pid = -1;
	return sscanf(a->said, "ok %ld", pid) == 1 && *pid > 0;
}

bool agent_kill(Agent *a, char *const names[], int n)
{
	if (!a->windows || n < 1)
		return false;
	Str call = { 0 };
	str_adds(&call, "kill");
	for (int i = 0; i < n; i++)
		str_addf(&call, " %s", names[i]);
	const bool ok = agent_ask(a, NULL, 0, "%s", call.p ? call.p : "kill");
	str_free(&call);
	return ok;
}

bool agent_close_window(Agent *a)
{
	return agent_ask(a, NULL, 0, "close");
}

int agent_close_titled(Agent *a, const char *title)
{
	if (!agent_windows_p(a))
		return -1;
	char said[64];
	if (!agent_ask(a, said, sizeof said, "closetitled %s", title))
		return 0;
	return !strncmp(said, "ok 1", 4) ? 1 : 0;
}

/* ---- the Mac agent ------------------------------------------------------- */

/* The agent, built here where it is older than its source, by the toolchain
 * the macOS tree's cross compile uses. */
static bool mac_agent_built(char *out, size_t n, char *why, size_t wn)
{
	char self[1024], root[1024], src[1200], dst[1200];
	if (!pf_self_dir(self, sizeof self)) {
		snprintf(why, wn, "cannot find this program's directory");
		return false;
	}
	snprintf(root, sizeof root, "%.1000s" TREE_UP, self);
	snprintf(src, sizeof src, "%s/tools/drive/mac_agent.m", root);
	snprintf(dst, sizeof dst, "%s/build/drive/%s", root, MAC_AGENT);
	/* build/ is not there after a clean sweep, and the compiler will not
	 * make it: the agent's one output directory is made here. */
	char dir[1024];
	snprintf(dir, sizeof dir, "%.1000s/build/drive", root);
	pf_mkdir_p(dir);
	struct stat st_src, st_dst;
	if (stat(dst, &st_dst) == 0 && stat(src, &st_src) == 0 &&
		st_dst.st_mtime >= st_src.st_mtime) {
		snprintf(out, n, "%s", dst);
		return true;
	}
	/* The SDK the macos tree is built against, under the state directory
	 * tools/macos_sdk.c keeps it in: the same place its --path names. */
	char sdk[1024] = "";
	{
		const char *state = getenv("XDG_STATE_HOME");
		const char *home  = getenv("HOME");
		if (state && *state)
			snprintf(sdk, sizeof sdk,
					 "%s/fenestal/macos-sdk/MacOSX26.5.sdk", state);
		else if (home && *home)
			snprintf(sdk, sizeof sdk,
					 "%s/.local/state/fenestal/macos-sdk/MacOSX26.5.sdk",
					 home);
		char json[1100];
		struct stat st_json;
		snprintf(json, sizeof json, "%s/SDKSettings.json", sdk);
		if (!sdk[0] || stat(json, &st_json) != 0)
			sdk[0] = '\0';
	}
	const char *clang = getenv("FNL_CLANG");
	if (!clang || !*clang)
		clang = "clang-21";
	if (!sdk[0]) {
		snprintf(why, wn,
				 "no macOS SDK to build the agent with -- a built "
				 "macos_sdk --fetch (./build.sh linux-x86_64-v2)");
		return false;
	}
	char build[4000];
	snprintf(build, sizeof build,
			 "%s --target=x86_64-apple-macos13 -isysroot '%s' -O2 "
			 "-fobjc-arc -Wall -Wextra -fuse-ld=lld '%s' -framework AppKit "
			 "-framework ApplicationServices -framework Carbon -framework "
			 "IOKit -framework ImageIO -o '%s' >/dev/null 2>&1",
			 clang, sdk, src, dst);
	if (system(build) != 0) {
		snprintf(why, wn, "the Mac agent did not build");
		return false;
	}
	snprintf(out, n, "%s", dst);
	return true;
}

/* The copied agent started over the connection, its standard input and
 * output the agent's two pipes. False with `why` where it could not be. */
static bool mac_spawn(Agent *a, char *why, size_t n)
{
	const pid_t ssh = ssh_pipes(a, "exec ./" MAC_DRIVE "/" MAC_AGENT, &a->fd,
								&a->fd_out);
	if (ssh < 0) {
		snprintf(why, n, "no process for the Mac agent");
		return false;
	}
	a->child = ssh;
	return true;
}

/* The Mac's agent, built here, copied over and answering `hello`: what any
 * question of the machine needs, before the grants a round wants to find
 * and the idle time it wants to be clear of -- and so what --status and
 * --setup ask, where a round would have stopped at the first missing
 * grant. */
static Agent *mac_connect(const char *host, char *why, size_t n)
{
	Agent *a = calloc(1, sizeof *a);
	if (!a)
		return NULL;
	a->fd = a->fd_out = -1;
	a->timeout_ms     = 30000;
	snprintf(a->host, sizeof a->host, "%s", host);
	snprintf(a->dir, sizeof a->dir, "%s/fnl-mac-%ld", socket_dir(),
			 (long)getpid());
	pf_mkdir(a->dir);
	snprintf(a->ctl, sizeof a->ctl, "%s/ssh", a->dir);
	if (!ssh_master(a)) {
		char said[400] = "";
		char err[700];
		snprintf(err, sizeof err, "%s.err", a->ctl);
		FILE *f = fopen(err, "r");
		if (f) {
			char ln[400];
			while (fgets(ln, sizeof ln, f))
				snprintf(said, sizeof said, "%.380s", ln);
			fclose(f);
		}
		said[strcspn(said, "\r\n")] = '\0';
		snprintf(why, n,
				 "no ssh to %s%s%s -- is it booted into macOS? "
				 "build/linux/linux-x86_64-v2/release/power boot <name> macos",
				 host, said[0] ? ": " : "", said);
		agent_close(a);
		return NULL;
	}
	char bin[1200];
	if (!mac_agent_built(bin, sizeof bin, why, n)) {
		agent_close(a);
		return NULL;
	}
	Str  o  = { 0 };
	int  rc = -1;
	char mk[400];
	snprintf(mk, sizeof mk, "mkdir -p " MAC_DRIVE);
	agent_ssh(a, mk, &o, &rc);
	str_free(&o);
	o = (Str){ 0 };
	/* Copied beside its place and renamed over it, so that an agent still
	 * ending there keeps the file it runs from, and no copy cut short is
	 * ever the one started. */
	char scp[2400];
	snprintf(scp, sizeof scp,
			 "scp -q -o BatchMode=yes -o ControlPath='%.500s' '%.1000s' "
			 "'%.500s:" MAC_DRIVE "/%s.new'",
			 a->ctl, bin, host, MAC_AGENT);
	if (!sh_run(scp, &o, &rc) || rc != 0) {
		str_free(&o);
		snprintf(why, n, "the Mac agent was not copied to %s", host);
		agent_close(a);
		return NULL;
	}
	str_free(&o);
	o = (Str){ 0 };
	char mv[400];
	snprintf(mv, sizeof mv, "mv -f " MAC_DRIVE "/%s.new " MAC_DRIVE "/%s",
			 MAC_AGENT, MAC_AGENT);
	if (!agent_ssh(a, mv, &o, &rc) || rc != 0) {
		str_free(&o);
		snprintf(why, n, "the Mac agent was not put in place on %s", host);
		agent_close(a);
		return NULL;
	}
	str_free(&o);
	if (!mac_spawn(a, why, n)) {
		agent_close(a);
		return NULL;
	}
	if (!agent_ask(a, NULL, 0, "hello")) {
		snprintf(why, n, "the Mac agent did not greet %s", host);
		agent_close(a);
		return NULL;
	}
	return a;
}

Agent *agent_mac(const char *host, const char *source, char *why, size_t n)
{
	(void)source;
	Agent *a = mac_connect(host, why, n);
	if (!a)
		return NULL;
	char said[256];
	if (!agent_ask(a, said, sizeof said, "trusted") ||
		strncmp(said + 3, "1", 1) != 0) {
		snprintf(why, n,
				 "%s has not granted Accessibility to what an ssh session "
				 "is -- System Settings' Privacy asks for it, by hand on %s",
				 host, host);
		agent_close(a);
		return NULL;
	}
	if (!agent_ask(a, said, sizeof said, "screen") ||
		strncmp(said + 3, "1", 1) != 0) {
		snprintf(why, n,
				 "%s has not granted Screen Recording to what an ssh "
				 "session is, or wants it confirmed again -- by a hand on "
				 "the Mac",
				 host);
		agent_close(a);
		return NULL;
	}
	const char *v = getenv("FNL_DRIVE_MAC_BUSY");
	const double busy = v && *v ? atof(v) : 120.0;
	char note_b[256], idle[128];
	/* Asked even with the busy check off: it is where the agent is told the
	 * note to leave, which the next round reads as "this input was ours". */
	b64_line(MAC_DRIVE "/last-input", note_b, sizeof note_b);
	if (agent_ask(a, idle, sizeof idle, "idle %s", note_b) && busy > 0) {
		const long ms = strtol(idle + 3, NULL, 10);
		if (ms >= 0 && ms < (long)(busy * 1000)) {
			snprintf(why, n,
					 "somebody was at %s %ld s ago, and a round types "
					 "into its desktop -- FNL_DRIVE_MAC_BUSY=0 to drive "
					 "it anyway",
					 host, ms / 1000);
			agent_close(a);
			return NULL;
		}
	}
	/* As on Windows: a round that died left its window behind for this one
	 * to find, ended only once nobody is found at the machine. */
	agent_ask(a, NULL, 0, "kill fenestal-testbed fenestal-dev");
	if (agent_ask(a, said, sizeof said, "iso"))
		a->iso = strncmp(said + 3, "1", 1) == 0;
	return a;
}

/* ---- the Mac's grants ---------------------------------------------------- */

static bool mac_hosts_path(char *out, size_t n)
{
	const char *state = getenv("XDG_STATE_HOME");
	const char *home  = getenv("HOME");
	if (state && *state)
		snprintf(out, n, "%s/fenestal/mac-hosts", state);
	else if (home && *home)
		snprintf(out, n, "%s/.local/state/fenestal/mac-hosts", home);
	else
		return false;
	return true;
}

bool mac_host_dest(const char *name, char *dest, size_t n)
{
	const char *val = getenv("FNL_DRIVE_MAC");
	char        text[4096] = "";
	if (!val || !*val) {
		char path[600];
		if (!mac_hosts_path(path, sizeof path))
			return false;
		FILE *f = fopen(path, "r");
		if (!f)
			return false;
		const size_t got = fread(text, 1, sizeof text - 1, f);
		text[got]        = '\0';
		fclose(f);
		val = text;
	}
	char *copy = strdup(val);
	if (!copy)
		return false;
	char *save = NULL;
	bool  ok   = false;
	for (char *ent = strtok_r(copy, ",\n", &save); ent;
		 ent = strtok_r(NULL, ",\n", &save)) {
		char *w = ent;
		while (*w == ' ' || *w == '\t')
			w++;
		const size_t l = strcspn(w, " \t\r\n");
		if (l && l == strlen(name) && !strncmp(w, name, l)) {
			/* The Mac's host file names the machine alone: ssh is given
			 * the name, which ~/.ssh/config maps to an address. */
			snprintf(dest, n, "%.*s", (int)l, w);
			ok = true;
			break;
		}
	}
	free(copy);
	return ok;
}

static bool mac_hosts_has(const char *name)
{
	char path[600];
	if (!mac_hosts_path(path, sizeof path))
		return false;
	FILE *f = fopen(path, "r");
	if (!f)
		return false;
	char line[512];
	bool ok = false;
	while (!ok && fgets(line, sizeof line, f)) {
		char *p = line;
		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p || *p == '#' || *p == '\n' || *p == '\r')
			continue;
		const size_t l = strcspn(p, " \t\r\n#");
		ok = l && l == strlen(name) && !strncmp(p, name, l);
	}
	fclose(f);
	return ok;
}

static bool mac_hosts_write(const char *name)
{
	char path[600];
	if (!mac_hosts_path(path, sizeof path))
		return false;
	FILE *f = fopen(path, "a");
	if (!f)
		return false;
	const bool ok = fprintf(f, "%s\n", name) > 0;
	return fclose(f) == 0 && ok;
}

/* `round --status <mac>` and `--setup <mac>`: the two grants a round is
 * refused without, and, setting up, the dialogs that raise them and the
 * machine written into the mac-hosts file. The grants themselves are
 * switched on by a hand on the Mac, so setup says when they wait on one. */
bool mac_grants(const char *name, bool setup)
{
	char dest[200];
	if (!mac_host_dest(name, dest, sizeof dest)) {
		fprintf(stderr, "round: %s is not a Mac -- name it in "
						"FNL_DRIVE_MAC or mac-hosts\n",
				name);
		return false;
	}
	char  why[700];
	Agent *a = mac_connect(dest, why, sizeof why);
	if (!a) {
		fprintf(stderr, "round: %s\n", why);
		return false;
	}
	char       said[256];
	const bool asked   = agent_ask(a, said, sizeof said, "trusted");
	bool       trusted = asked && strncmp(said + 3, "1", 1) == 0;
	const bool s_asked = agent_ask(a, said, sizeof said, "screen");
	bool       screen  = s_asked && strncmp(said + 3, "1", 1) == 0;
	printf("%s: Accessibility %s, Screen Recording %s\n", name,
		   trusted ? "granted" : "missing",
		   screen ? "granted" : "missing");
	if (!trusted || !screen) {
		printf("  both are granted to /usr/libexec/sshd-keygen-wrapper, "
			   "by hand in System Settings' Privacy\n");
		if (setup) {
			int s0 = 0, s1 = 0;
			if (agent_ask(a, said, sizeof said, "grant") &&
				sscanf(said, "ok %d %d", &s0, &s1) == 2)
				printf("  %s: the dialogs are up -- answer them on "
					   "the Mac, then --status says when\n",
					   name);
			else
				fprintf(stderr, "round: %s raised no dialogs\n",
						name);
		}
	}
	if (setup) {
		if (mac_hosts_has(name))
			printf("%s: already in the mac-hosts file\n", name);
		else if (mac_hosts_write(name))
			printf("%s: written into mac-hosts\n", name);
		else
			fprintf(stderr,
					"round: %s is not written into mac-hosts\n", name);
	}
	agent_close(a);
	return asked && s_asked;
}

/* ---- a Windows laptop's status and setup --------------------------------- */

bool ps_command(const char *script, Str *out)
{
	/* PowerShell's progress bar is written to the stream ssh brings back. */
	static const char QUIET[] = "$ProgressPreference='SilentlyContinue';";
	char              utf[12000], enc[16004];
	size_t            at = 0;
	const char *const parts[2] = { QUIET, script };
	for (int k = 0; k < 2; k++)
		for (const char *p = parts[k]; *p; p++) {
			if (at + 2 > sizeof utf)
				return false;
			utf[at++] = *p;
			utf[at++] = '\0';
		}
	b64_enc(utf, at, enc, sizeof enc);
	out->n = 0;
	str_adds(out, "powershell -NoProfile -EncodedCommand ");
	str_adds(out, enc);
	/* cmd.exe's own line, which is what sshd there hands it to. */
	return out->n < 8191;
}

static void print_lines(Str *o)
{
	char *save = NULL;
	for (char *ln = o->p ? strtok_r(o->p, "\n", &save) : NULL; ln;
		 ln       = strtok_r(NULL, "\n", &save)) {
		size_t l = strlen(ln);
		while (l && (ln[l - 1] == '\r' || ln[l - 1] == ' '))
			ln[--l] = '\0';
		if (l) {
			pf_shown(ln, ln, l + 1);
			printf("  %s\n", ln);
		}
	}
	fflush(stdout);
}

/* A PowerShell script run there, over a connection of its own, its output
 * printed a line at a time. False where it could not
 * be run; what a script could not do is its own lines' to say. */
static bool laptop_script(const char *host, const char *script)
{
	char q[500];
	shell_quote(q, sizeof q, host);
	Str        ps  = { 0 }, run = { 0 }, o = { 0 };
	int        rc  = -1;
	bool       ok  = ps_command(script, &ps);
	if (ok) {
		str_addf(&run, "ssh -n %s ", ssh_opts(NULL));
		str_adds(&run, q);
		/* Its alphabet is base64's: nothing for a shell to read. */
		str_adds(&run, " '");
		str_adds(&run, ps.p);
		str_adds(&run, "' 2>/dev/null");
		ok = sh_run(run.p, &o, &rc) && rc == 0;
	}
	print_lines(&o);
	str_free(&ps);
	str_free(&run);
	str_free(&o);
	return ok;
}

/* What a figure from the machine is read against, a line each: the system,
 * every GPU with its driver, the panel's mode, and what it is running on. */
static const char LAPTOP_FACTS[] =
	"$v = Get-ItemProperty 'HKLM:\\SOFTWARE\\Microsoft\\Windows NT"
	"\\CurrentVersion'\n"
	"'Windows ' + $v.DisplayVersion + ' build ' + $v.CurrentBuild + '.' + "
	"$v.UBR\n"
	"Get-CimInstance Win32_VideoController | ForEach-Object {\n"
	"  $m = ''\n"
	"  if ($_.CurrentHorizontalResolution) {\n"
	"    $m = ', {0}x{1} at {2} Hz' -f $_.CurrentHorizontalResolution,\n"
	"      $_.CurrentVerticalResolution, $_.CurrentRefreshRate\n"
	"  }\n"
	"  '{0}, driver {1}{2}' -f $_.Name, $_.DriverVersion, $m\n"
	"}\n"
	"$b = Get-CimInstance Win32_Battery\n"
	"$on = 'mains'\n"
	"if ($b -and $b.BatteryStatus -eq 1) { $on = 'battery' }\n"
	"$plan = (powercfg /getactivescheme) -replace '.*\\((.*)\\).*', '$1'\n"
	"'on ' + $on + ', power plan ' + $plan\n";

/* Each answers "name: yes" or "name: no ...", so that --status reads as a
 * list and --setup's reader knows what is left to do. */
static const char LAPTOP_STATUS[] =
	"function Say($name, $ok, $more) {\n"
	"  if ($ok) { $name + ': yes' } else { $name + ': no' + $more }\n"
	"}\n"
	"$u = [bool](query user 2>$null | Select-String 'console')\n"
	"Say 'somebody is logged in at the console' $u ''\n"
	"$w = Get-ItemProperty ('HKLM:\\SOFTWARE\\Microsoft\\Windows NT' +\n"
	"  '\\CurrentVersion\\Winlogon')\n"
	"Say 'and is logged in again after a restart' "
	"($w.AutoAdminLogon -eq '1') "
	"' -- netplwiz, or Sysinternals Autologon'\n"
	"$t = Get-ScheduledTask -TaskName '" AGENT_TASK "' "
	"-ErrorAction SilentlyContinue\n"
	"Say 'the task that starts the agent' ([bool]$t) "
	"' -- --setup registers it'\n"
	"$x = (Get-MpPreference).ExclusionPath -contains 'C:\\fenestal'\n"
	"Say 'Defender leaves C:\\fenestal alone' $x "
	"' -- --setup excludes it'\n"
	"$d = 'C:\\fenestal'\n"
	"$a = Get-Acl $d -ErrorAction SilentlyContinue\n"
	"$g = $false\n"
	"if ($a) {\n"
	"  $g = $a.AreAccessRulesProtected -and -not ($a.Access | Where-Object { "
	"$_.FileSystemRights -match 'Write|Modify|FullControl' -and "
	"$_.IdentityReference.Translate([Security.Principal.SecurityIdentifier])"
	".Value -notin @('S-1-5-32-544','S-1-5-18') })\n"
	"}\n"
	"Say 'C:\\fenestal is closed to other accounts' $g "
	"' -- --setup sets its access list'\n"
	"$p = (Get-NetConnectionProfile | Select-Object -First 1)"
	".NetworkCategory\n"
	"Say 'the network is private' ($p -ne 'Public') ''\n"
	"$l = Get-ItemProperty 'HKLM:\\SOFTWARE\\Khronos\\Vulkan"
	"\\ExplicitLayers' -ErrorAction SilentlyContinue\n"
	"$l = $l -and ($l.PSObject.Properties.Name -match "
	"'khronos_validation')\n"
	"Say 'the Vulkan validation layer' ([bool]$l) "
	"' -- the Vulkan SDK brings it'\n"
	"$r = Test-Path 'C:\\Windows\\System32\\vcruntime140.dll'\n"
	"Say 'and the Visual C++ runtime it will not load without' $r "
	"' -- https://aka.ms/vs/17/release/vc_redist.x64.exe'\n";

/* Registered for whoever ssh logs in as, to run only while they are logged
 * on: interactive, so the agent is on the desktop and no password is kept;
 * limited, so it is no more privileged than what it drives; and allowed on
 * battery, where Task Scheduler otherwise neither starts a task nor lets
 * one live. The account is the session's identity and not USERDOMAIN, which
 * under sshd is WORKGROUP and names no account. A step is said once it is
 * seen to have been taken, since PowerShell carries on past one refused. */
static const char LAPTOP_SETUP[] =
	"New-Item -ItemType Directory -Force '" AGENT_DRIVE "' | Out-Null\n"
	"$n = '" AGENT_TASK "'\n"
	"if (-not (Get-ScheduledTask -TaskName $n "
	"-ErrorAction SilentlyContinue)) {\n"
	"  $a = New-ScheduledTaskAction -Execute '" AGENT_DRIVE "\\" AGENT_CMD
	"'\n"
	"  $u = [Security.Principal.WindowsIdentity]::GetCurrent().Name\n"
	"  $p = New-ScheduledTaskPrincipal -LogonType Interactive "
	"-RunLevel Limited -UserId $u\n"
	"  $s = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries "
	"-DontStopIfGoingOnBatteries -ExecutionTimeLimit ([TimeSpan]::Zero)\n"
	"  Register-ScheduledTask -TaskName $n -Action $a -Principal $p "
	"-Settings $s | Out-Null\n"
	"  if (Get-ScheduledTask -TaskName $n -ErrorAction SilentlyContinue)\n"
	"    { 'registered the task ' + $n }\n"
	"  else { 'could not register the task ' + $n }\n"
	"}\n"
	"$d = 'C:\\fenestal'\n"
	"if (-not ((Get-MpPreference).ExclusionPath -contains $d)) {\n"
	"  Add-MpPreference -ExclusionPath $d\n"
	"  if ((Get-MpPreference).ExclusionPath -contains $d)\n"
	"    { 'excluded ' + $d + ' from Defender' }\n"
	"  else { 'could not exclude ' + $d + ' from Defender' }\n"
	"}\n"
	"$bad = 0\n"
	"powercfg /change monitor-timeout-ac 0; $bad += $LASTEXITCODE\n"
	"powercfg /change standby-timeout-ac 0; $bad += $LASTEXITCODE\n"
	"powercfg /change hibernate-timeout-ac 0; $bad += $LASTEXITCODE\n"
	"powercfg /setacvalueindex SCHEME_CURRENT SUB_BUTTONS LIDACTION 0\n"
	"$bad += $LASTEXITCODE\n"
	"powercfg /setactive SCHEME_CURRENT; $bad += $LASTEXITCODE\n"
	"if ($bad) { 'could not set every power setting' }\n"
	"else { 'on mains: no sleep, no display-off, and the lid does nothing' }\n"
	"exit 0\n";

/* C:\fenestal's own access list: C:\ hands it down to Authenticated Users
 * with Modify, while the harness's ssh session is elevated and runs programs
 * from it. Only the account keeps read and execute, and only what the agent
 * writes goes in drive\out, where it has Modify; OWNER RIGHTS keeps an owner
 * from rewriting the list. Elevated, as Add-MpPreference in LAPTOP_SETUP. */
static const char LAPTOP_ACL[] =
	"$d = 'C:\\fenestal'\n"
	"$me = [Security.Principal.WindowsIdentity]::GetCurrent().Name\n"
	"icacls $d /setowner '*S-1-5-32-544' /t /q | Out-Null\n"
	"icacls $d /reset /t /q | Out-Null\n"
	"icacls $d /inheritance:r /grant:r '*S-1-5-32-544:(OI)(CI)F' "
	"'*S-1-5-18:(OI)(CI)F' '*S-1-3-4:(OI)(CI)RX' \"${me}:(OI)(CI)RX\" "
	"| Out-Null\n"
	"New-Item -ItemType Directory -Force '" AGENT_OUT "' | Out-Null\n"
	"icacls '" AGENT_OUT "' /grant \"${me}:(OI)(CI)M\" | Out-Null\n"
	"$a = Get-Acl $d\n"
	"if ($a.AreAccessRulesProtected -and -not ($a.Access | Where-Object { "
	"$_.FileSystemRights -match 'Write|Modify|FullControl' -and "
	"$_.IdentityReference.Translate([Security.Principal.SecurityIdentifier])"
	".Value -notin @('S-1-5-32-544','S-1-5-18') })) "
	"{ 'set the access list on ' + $d }\n"
	"else { 'could not set the access list on ' + $d }\n"
	"exit 0\n";

/* Whether `text` -- the variable's entries, or the file's lines -- has the
 * machine, and the devices after its name, ", " between. An entry is a name
 * and its devices, by spaces or colons, and one given twice has both's: read
 * as env.c's hosts_read() reads them, so that what is said here is what a
 * round does. */
static bool native_entry(const char *text, const char *name, char *devs,
						 size_t n)
{
	char *copy = strdup(text);
	if (!copy)
		return false;
	bool  found = false;
	char *save  = NULL;
	devs[0]     = '\0';
	/* Comments first: one may have the comma an entry ends at. */
	for (char *h = copy; (h = strchr(h, '#'));)
		memset(h, ' ', strcspn(h, "\n"));
	for (char *ent = strtok_r(copy, ",\n", &save); ent;
		 ent       = strtok_r(NULL, ",\n", &save)) {
		char *in = NULL;
		char *w  = strtok_r(ent, ": \t\r", &in);
		if (!w || strcmp(w, name))
			continue;
		found = true;
		while ((w = strtok_r(NULL, ": \t\r", &in))) {
			const size_t l = strlen(devs);
			if (l + strlen(w) + 3 < n)
				snprintf(devs + l, n - l, "%s%s", l ? ", " : "", w);
		}
	}
	free(copy);
	return found;
}

static bool native_filed(const char *name, char *devs, size_t n)
{
	char path[600], text[8192];
	devs[0] = '\0';
	if (!native_hosts_path(path, sizeof path))
		return false;
	FILE *f = fopen(path, "r");
	if (!f)
		return false;
	const size_t got = fread(text, 1, sizeof text - 1, f);
	text[got]        = '\0';
	fclose(f);
	return native_entry(text, name, devs, n);
}

/* Whether a round drives the machine without being told, and on which of
 * its devices: the variable's list where it is set, or else the file's. One
 * the variable gives no devices takes the ones the file has for it. */
static bool native_listed(const char *name, char *devs, size_t n)
{
	const char *env = getenv("FNL_DRIVE_NATIVE");
	if (!env || !*env)
		return native_filed(name, devs, n);
	if (!native_entry(env, name, devs, n))
		return false;
	if (!devs[0])
		(void)native_filed(name, devs, n);
	return true;
}

/* A Mac's, as a laptop's and a bare machine's are said: the system and its
 * build, the processor, the GPUs and the displays with their modes, the
 * power source and the uptime. system_profiler is a second or two, once an
 * environment. */
static const char MAC_FACTS[] =
	"echo \"$(sw_vers -productName) $(sw_vers -productVersion) "
	"($(sw_vers -buildVersion)), kernel $(uname -r)\"\n"
	"sysctl -n machdep.cpu.brand_string\n"
	"system_profiler SPDisplaysDataType 2>/dev/null | sed -n "
	"-e 's/^ *Chipset Model: //p' "
	"-e 's/^ *Resolution: /display: /p'\n"
	"pmset -g batt 2>/dev/null | sed -n \"s/^Now drawing from '\\(.*\\)'/"
	"on \\1/p\"\n"
	"echo \"up since $(sysctl -n kern.boottime | sed 's/.*} //')\"\n";

void agent_facts(Agent *a)
{
	if (!a->windows) {
		Str o  = { 0 };
		int rc = -1;
		if (agent_ssh(a, MAC_FACTS, &o, &rc))
			print_lines(&o);
		fflush(stdout);
		str_free(&o);
		return;
	}
	Str ps = { 0 }, o = { 0 };
	int rc = -1;
	/* A round is not lost for want of them: what answered is said. */
	if (ps_command(LAPTOP_FACTS, &ps) && agent_ssh(a, ps.p, &o, &rc))
		print_lines(&o);
	if (a->dpi)
		printf("  display at %d%%\n", (a->dpi * 100 + 48) / 96);
	fflush(stdout);
	str_free(&ps);
	str_free(&o);
}

bool laptop_is(const char *name, bool bare)
{
	char why[700], devs[200];
	if (laptop_in_windows(name, why, sizeof why))
		return true;
	return !bare && native_listed(name, devs, sizeof devs);
}

bool laptop_setup(const char *name, bool setup)
{
	char q[500], cmd[900], why[700];
	shell_quote(q, sizeof q, name);
	if (!laptop_in_windows(name, why, sizeof why)) {
		fprintf(stderr,
				"round: %s -- native-windows.md has the ssh server and the "
				"key\n",
				why);
		return false;
	}
	snprintf(cmd, sizeof cmd,
			 "%sssh -n %s %s whoami 2>/dev/null",
			 ssh_bound(SSH_BOUND_S), ssh_opts(NULL), q);
	Str o  = { 0 };
	int rc = -1;
	(void)sh_run(cmd, &o, &rc);
	if (o.p)
		o.p[strcspn(o.p, "\r\n")] = '\0';
	printf("%s, as %s\n", name, o.p ? o.p : "?");
	str_free(&o);

	bool ok = true;
	char devs[200], path[600];
	if (setup) {
		if (!laptop_script(name, LAPTOP_SETUP) ||
			!laptop_script(name, LAPTOP_ACL)) {
			fprintf(stderr, "round: the setup did not run on %s\n", name);
			return false;
		}
		/* The file's own, or FNL_DRIVE_NATIVE set here would have a host
		 * written twice, or not at all. */
		if (!native_filed(name, devs, sizeof devs)) {
			FILE *f = native_hosts_path(path, sizeof path)
						  ? fopen(path, "a")
						  : NULL;
			bool wrote = f && fprintf(f, "%s\n", name) > 0;
			if (f && fclose(f) != 0)
				wrote = false;
			if (wrote) {
				printf("  wrote %s into %s\n", name, path);
			} else {
				fprintf(stderr,
						"round: %s is not written into native-hosts\n",
						name);
				ok = false;
			}
		}
	}
	if (!laptop_script(name, LAPTOP_FACTS) ||
		!laptop_script(name, LAPTOP_STATUS)) {
		fprintf(stderr, "round: %s did not say how it is set up\n", name);
		ok = false;
	}
	if (!native_listed(name, devs, sizeof devs))
		printf("  a round drives it without being told: no -- --setup "
			   "writes it into native-hosts\n");
	else if (devs[0])
		printf("  a round drives it without being told: yes\n"
			   "  and once on each of: %s\n",
			   devs);
	else
		printf("  a round drives it without being told: yes\n"
			   "  and once on each of: no device by name -- write them "
			   "after its name in native-hosts, as FNL_GPU would name "
			   "them\n");
	return ok;
}

/* ---- the pointer, the buttons and the keys ------------------------------- */

static const struct {
	int evdev;
	int scan;
} EXTENDED[] = {
	{ 96, 0x1c },  { 97, 0x1d },  { 98, 0x35 },  { 99, 0x37 },  { 100, 0x38 },
	{ 102, 0x47 }, { 103, 0x48 }, { 104, 0x49 }, { 105, 0x4b }, { 106, 0x4d },
	{ 107, 0x4f }, { 108, 0x50 }, { 109, 0x51 }, { 110, 0x52 }, { 111, 0x53 },
	{ 125, 0x5b }, { 126, 0x5c }, { 127, 0x5d },
};

/* The Mac's virtual key codes, joined to evdev's through the library's two
 * tables, read from the sources: one place a key is written down, and the
 * harness follows it. */
typedef struct {
	char name[24];
	int  ev;
	int  mac;
} KeyRow;
static KeyRow g_keys[256];
static int    g_nkeys = -1;

static int key_rows(const char *path, const char *marker, int hex,
					KeyRow *out, int max)
{
	FILE *f = fopen(path, "r");
	if (!f)
		return 0;
	char  text[1 << 16];
	size_t got = fread(text, 1, sizeof text - 1, f);
	text[got]  = '\0';
	fclose(f);
	const char *at = strstr(text, marker);
	if (!at)
		return 0;
	const char *end = strstr(at, "};");
	int         n   = 0;
	for (const char *p = at; p && end && p < end && n < max; p++) {
		if (*p != '[')
			continue;
		char *q = NULL;
		const long code = strtol(p + 1, &q, hex ? 0 : 10);
		if (!q || *q != ']')
			continue;
		const char *name = strstr(q, "FNL_KEY_");
		if (!name || (end && name > end))
			continue;
		char nm[24];
		int  i = 0;
		for (const char *r = name + 8;
			 i < (int)sizeof nm - 1 && (*r == '_' || (*r >= 'A' && *r <= 'Z') ||
										 (*r >= '0' && *r <= '9'));
			 r++)
			nm[i++] = *r;
		nm[i] = '\0';
		snprintf(out[n].name, sizeof out[n].name, "%s", nm);
		out[n].ev = hex ? 0 : (int)code;
		out[n].mac = hex ? (int)code : 0;
		n++;
	}
	return n;
}

static void keys_build(void)
{
	if (g_nkeys >= 0)
		return;
	g_nkeys = 0;
	char self[1024], root[1024], path[1400];
	if (!pf_self_dir(self, sizeof self))
		return;
	snprintf(root, sizeof root, "%.1000s" TREE_UP, self);
	KeyRow ev[256], mac[256];
	snprintf(path, sizeof path, "%s/src/backend/evdev_keys.h", root);
	const int nev = key_rows(path, "EVDEV_KEYS[", 0, ev, 256);
	snprintf(path, sizeof path, "%s/src/backend/cocoa/cocoa.m", root);
	const int nmac = key_rows(path, "MAC_KEYS[", 1, mac, 256);
	for (int i = 0; i < nev && g_nkeys < 256; i++) {
		for (int j = 0; j < nmac; j++)
			if (!strcmp(ev[i].name, mac[j].name)) {
				snprintf(g_keys[g_nkeys].name, sizeof g_keys[0].name, "%.23s",
						 ev[i].name);
				g_keys[g_nkeys].ev  = ev[i].ev;
				g_keys[g_nkeys].mac = mac[j].mac;
				g_nkeys++;
				break;
			}
	}
}

bool agent_key(Agent *a, int evdev, bool down)
{
	if (a->windows) {
		if (evdev == 119) /* PAUSE: the one key that goes by a virtual key */
			return agent_ask(a, NULL, 0, "key 69 0 %d 19", down ? 1 : 0);
		if (evdev > 0 && evdev < 89)
			return agent_ask(a, NULL, 0, "key %d 0 %d 0", evdev,
							 down ? 1 : 0);
		for (size_t i = 0; i < sizeof EXTENDED / sizeof EXTENDED[0]; i++)
			if (EXTENDED[i].evdev == evdev)
				return agent_ask(a, NULL, 0, "key %d 1 %d 0",
								 EXTENDED[i].scan, down ? 1 : 0);
		return false;
	}
	keys_build();
	int code = -1;
	for (int i = 0; i < g_nkeys; i++)
		if (g_keys[i].ev == evdev) {
			code = g_keys[i].mac;
			break;
		}
	if (code < 0)
		return false;
	/* An ISO board's two keys swapped, as cocoa.m swaps them back. */
	if (a->iso && code == 0x0a)
		code = 0x32;
	else if (a->iso && code == 0x32)
		code = 0x0a;
	return agent_ask(a, NULL, 0, "key %d %d", code, down ? 1 : 0);
}

bool agent_warp(Agent *a, int x, int y)
{
	return agent_ask(a, NULL, 0, "warp %d %d", x, y);
}

bool agent_nudge(Agent *a, double dx, double dy)
{
	return agent_ask(a, NULL, 0, "nudge %d %d", (int)(dx < 0 ? dx - 0.5
															 : dx + 0.5),
					 (int)(dy < 0 ? dy - 0.5 : dy + 0.5));
}

bool agent_button(Agent *a, int btn, bool down)
{
	/* The harness's evdev buttons (BTN_LEFT 272 and on) as each agent's
	 * own small number. */
	int n = btn == 0x111 ? 2 : btn == 0x112 ? 3 : 1;
	return agent_ask(a, NULL, 0, "button %d %d", n, down ? 1 : 0);
}

bool agent_wheel(Agent *a, int steps)
{
	return agent_ask(a, NULL, 0, "wheel %d", steps);
}

bool agent_shot(Agent *a, const char *remote, const char *local)
{
	char b[1600];
	b64_line(remote, b, sizeof b);
	if (!agent_ask(a, NULL, 0, "shot %s", b))
		return false;
	char scp[3000];
	const char *dest = remote;
	if (a->windows) {
		/* scp reads a drive letter as a host: C:/ is the path. */
		static char winpath[1200];
		snprintf(winpath, sizeof winpath, "%s", remote);
		for (char *p = winpath; *p; p++)
			if (*p == '\\')
				*p = '/';
		dest = winpath;
	}
	snprintf(scp, sizeof scp,
			 "scp -q -o BatchMode=yes -o ControlPath='%.500s' '%.500s:%.1200s' "
			 "'%.1000s' 2>/dev/null",
			 a->ctl, a->host, dest, local);
	Str o  = { 0 };
	int rc = -1;
	const bool got = sh_run(scp, &o, &rc) && rc == 0;
	str_free(&o);
	return got;
}

bool agent_alive(Agent *a)
{
	char said[64];
	return agent_ask(a, said, sizeof said, "alive") &&
		   strncmp(said + 3, "1", 1) == 0;
}

/* base64 back: the clipboard's answer is a line of it. */
static size_t b64_dec(const char *s, unsigned char *out, size_t max)
{
	static signed char dec[256];
	static bool        ready;
	if (!ready) {
		memset(dec, -1, sizeof dec);
		for (int i = 0; i < 64; i++)
			dec[(unsigned char)"ABCDEFGHIJKLMNOPQRSTUVWXYZ"
								"abcdefghijklmnopqrstuvwxyz0123456789+/"[i]] =
				(signed char)i;
		ready = true;
	}
	size_t   got  = 0;
	unsigned acc  = 0;
	int      bits = 0;
	for (const char *q = s; *q && got < max; q++) {
		const signed char v = dec[(unsigned char)*q];
		if (v < 0)
			continue;
		acc = (acc << 6) | (unsigned)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out[got++] = (unsigned char)((acc >> bits) & 0xFF);
		}
	}
	return got;
}

/* Whole both ways, whatever the length: a round pastes 640 KB, and both
 * agents read a line of any length. */
bool agent_clip_put(Agent *a, const char *text)
{
	Str line = { 0 };
	str_adds(&line, "clipput ");
	b64_str(&line, text);
	if (!line.p)
		return false;
	const bool ok = agent_ask(a, NULL, 0, "%s", line.p);
	str_free(&line);
	return ok;
}

char *agent_clip_get(Agent *a)
{
	char line[] = "clipget\n";
	bool ok     = false;
	char *said  = agent_say_whole(a, line, sizeof line - 2, &ok);
	if (!said || !ok) {
		free(said);
		return NULL;
	}
	const size_t   n   = strlen(said);
	unsigned char *raw = n >= 3 ? malloc(n + 1) : NULL;
	if (!raw) {
		free(said);
		return NULL;
	}
	const size_t got = b64_dec(said + 3, raw, n + 1);
	raw[got]         = '\0';
	free(said);
	return (char *)raw;
}

bool agent_find(Agent *a, const char *image, const char *title,
				double seconds, long *pid)
{
	const double end   = now_s() + seconds;
	const bool   debug = getenv("FNL_DRIVE_AGENT_DEBUG") != NULL;
	*pid               = 0;
	for (;;) {
		char said[128];
		if (agent_ask(a, said, sizeof said, "find %s %s", image, title)) {
			if (debug)
				fprintf(stderr, "agent: find %s %s -> %s\n", image,
						title, said);
			*pid = strtol(said + 3, NULL, 10);
		}
		if (*pid > 0 || now_s() >= end)
			return *pid > 0;
		nap(0.1);
	}
}

bool agent_bridge(Agent *a, const char *mcp_path, const char *sock, char *out,
				  size_t n)
{
	snprintf(out, n, "ssh -o BatchMode=yes -S %.500s %.200s %.900s %.500s",
			 a->ctl, a->host, mcp_path, sock);
	return true;
}

void agent_close(Agent *a)
{
	if (!a)
		return;
	if (a->fd >= 0) {
		static const char q[] = "quit\n";
		const ssize_t     w = write(a->fd, q, sizeof q - 1);
		(void)w;
	}
	link_close(a);
	str_free(&a->in);
	if (a->ssh > 0) {
		kill(a->ssh, SIGTERM);
		waitpid(a->ssh, NULL, 0);
		a->ssh = 0;
	}
	if (a->ctl[0]) {
		char e[700];
		remove(a->ctl);
		snprintf(e, sizeof e, "%s.err", a->ctl);
		remove(e);
		rmdir(a->dir);
	}
	free(a);
}
