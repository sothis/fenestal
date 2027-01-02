/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The client side of the MCP port, shared by the tools that drive a
 * program: mcp_client.h says what it is for.
 */

#include "mcp_client.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <afunix.h>
#include <windows.h>
#include <ws2tcpip.h>
typedef long ProcId;
#else
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

#include "../../src/core/mcp_path.h"

#define DIE(...)                                                              \
	do {                                                                      \
		fprintf(stderr, "round: " __VA_ARGS__);                               \
		fputc('\n', stderr);                                                  \
		exit(2);                                                              \
	} while (0)

/* ---- the platform -------------------------------------------------------- */

/* The socket and (on Windows) the process, behind two names: the tool's body
 * is one program on both, and only these differ. */
#if defined(_WIN32)
/* Before main(), since every tool here opens its sockets itself. cl has no
 * constructor attribute; its own way is a pointer in the C runtime's table
 * of initialisers, named to the linker, which else drops it. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor))
#endif
static void wsa_up(void)
{
	WSADATA d;
	WSAStartup(MAKEWORD(2, 2), &d);
}
#if defined(_MSC_VER) && !defined(__clang__)
#pragma section(".CRT$XCU", read)
__declspec(allocate(".CRT$XCU")) void (*const wsa_up_at)(void) = wsa_up;
#pragma comment(linker, "/include:wsa_up_at")
#endif
#define io_close(fd) closesocket(fd)
#define io_write(fd, p, n) send((fd), (const char *)(p), (int)(n), 0)
#define io_read(fd, p, n) recv((fd), (char *)(p), (int)(n), 0)
/* poll() over one socket: a count of ready descriptors, or 0 on timeout.
 * WSAPoll() is the same call with the same struct. */
#define io_poll(pfd, n, ms) WSAPoll((pfd), (n), (ms))
#else
#define io_close(fd) close(fd)
#define io_write(fd, p, n) write((fd), (p), (n))
#define io_read(fd, p, n) read((fd), (p), (n))
#define io_poll(pfd, n, ms) poll((pfd), (n), (ms))
#endif

/* ---- small things -------------------------------------------------------- */

double now_s(void)
{
#if defined(_WIN32)
	LARGE_INTEGER f, c;
	QueryPerformanceFrequency(&f);
	QueryPerformanceCounter(&c);
	return (double)c.QuadPart / (double)f.QuadPart;
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

void sleep_s(double s)
{
	if (s <= 0.0)
		return;
#if defined(_WIN32)
	Sleep((DWORD)(s * 1000.0));
#else
	struct timespec ts = { (time_t)s, (long)((s - (double)(time_t)s) * 1e9) };
	nanosleep(&ts, NULL);
#endif
}


static void str_need(Str *s, size_t more)
{
	/* No storage is a string to grow whatever its count says: -fanalyzer
	 * does not tie `cap` to `p`. */
	if (s->p && s->n + more + 1 <= s->cap)
		return;
	size_t cap = s->cap ? s->cap : 256;
	while (cap < s->n + more + 1)
		cap *= 2;
	char *p = realloc(s->p, cap);
	if (!p)
		DIE("out of memory");
	s->p   = p;
	s->cap = cap;
}

void str_add(Str *s, const char *p, size_t n)
{
	str_need(s, n);
	memcpy(s->p + s->n, p, n);
	s->n += n;
	s->p[s->n] = '\0';
}

void str_adds(Str *s, const char *p)
{
	str_add(s, p, strlen(p));
}

void str_addc(Str *s, char c)
{
	str_add(s, &c, 1);
}

void str_addf(Str *s, const char *fmt, ...)
{
	char    buf[1024];
	va_list ap, again;
	va_start(ap, fmt);
	va_copy(again, ap);
	const int n = vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (n > 0 && (size_t)n < sizeof buf) {
		str_add(s, buf, (size_t)n);
	} else if (n > 0) {
		/* Longer than the buffer: formatted again at its own length, since
		 * a command cut short is another command. */
		str_need(s, (size_t)n);
		vsnprintf(s->p + s->n, (size_t)n + 1, fmt, again);
		s->n += (size_t)n;
	}
	va_end(again);
}

void str_free(Str *s)
{
	/* Only storage there is: on mingw's headers gcc 16's -fanalyzer takes a
	 * realloc() of NULL and a later free() of NULL, both nothing, for two
	 * frees of one pointer. */
	if (s->p)
		free(s->p);
	s->p = NULL;
	s->n = s->cap = 0;
}

/* A JSON string's contents, with the escapes a name, a title or a label can
 * carry put back. `p` points at the opening quote. Returns the end, past the
 * closing one, or NULL where the string never closes. */
const char *json_unescape(const char *p, Str *out)
{
	if (*p != '"')
		return NULL;
	p++;
	while (*p && *p != '"') {
		if (*p != '\\') {
			str_addc(out, *p++);
			continue;
		}
		p++;
		switch (*p) {
		case 'n': str_addc(out, '\n'); p++; break;
		case 't': str_addc(out, '\t'); p++; break;
		case 'r': str_addc(out, '\r'); p++; break;
		case 'b': str_addc(out, '\b'); p++; break;
		case 'f': str_addc(out, '\f'); p++; break;
		case '"': str_addc(out, '"'); p++; break;
		case '\\': str_addc(out, '\\'); p++; break;
		case '/': str_addc(out, '/'); p++; break;
		case 'u': {
			/* Only what a name or a label can hold is put back as UTF-8:
			 * the port escapes control characters and quotes, and sends
			 * everything else as it is. */
			if (!p[1] || !p[2] || !p[3] || !p[4])
				return NULL;
			char hex[5] = { p[1], p[2], p[3], p[4], 0 };
			const unsigned v = (unsigned)strtoul(hex, NULL, 16);
			p += 5;
			if (v < 0x80) {
				str_addc(out, (char)v);
			} else if (v < 0x800) {
				str_addc(out, (char)(0xC0 | (v >> 6)));
				str_addc(out, (char)(0x80 | (v & 0x3F)));
			} else {
				str_addc(out, (char)(0xE0 | (v >> 12)));
				str_addc(out, (char)(0x80 | ((v >> 6) & 0x3F)));
				str_addc(out, (char)(0x80 | (v & 0x3F)));
			}
			break;
		}
		default: return NULL;
		}
	}
	if (*p != '"')
		return NULL;
	return p + 1;
}

/* ---- the port ------------------------------------------------------------ */

#if !defined(_WIN32)
/* A program can go between two tools -- a pace cell samples the CPU after
 * the drive, and a drive can end first -- and a write to its socket must
 * fail the call, not kill the tool: every reader here treats a gone port
 * as a failed call (as hands.c's and portal.c's helpers do). */
static __attribute__((constructor)) void no_sigpipe(void)
{
	signal(SIGPIPE, SIG_IGN);
}
#endif

int  g_timeout_s = 5;
bool g_quiet;
/* A command that speaks the port's framing on its standard input and output,
 * for a window this program cannot connect to directly: `ssh host
 * fenestal-mcp`, or socat for a socket. */
const char *g_command;
/* Where the program runs: here, or on a machine `ssh` reaches. The port of a
 * remote window is `ssh <host> <dir>/fenestal-mcp`, whose stdin and stdout
 * carry the framing, and its log is fetched when the round is over. */
const char *g_ssh;
const char *g_remote_dir;


/* The text of the last reply, or "" where it had none. */
/* One JSON-RPC exchange: the line written, one line read back. */
bool rpc(Port *p, const char *method, const char *params, Str *reply)
{
	Str q = { 0 };
	str_addf(&q, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"method\":\"%s\"", ++p->next_id,
			 method);
	if (params)
		str_addf(&q, ",\"params\":%s", params);
	str_adds(&q, "}\n");
	size_t off = 0;
	while (off < q.n) {
		const long n = io_write(p->wfd, q.p + off, q.n - off);
		if (n < 0) {
#if !defined(_WIN32)
			if (errno == EINTR)
				continue;
#endif
			str_free(&q);
			return false;
		}
		off += (size_t)n;
	}
	str_free(&q);

	/* The line that answers this call. A call that gave up leaves its answer
	 * to come, and an id below this one's is that; what follows a newline is
	 * kept, since a chunk may hold the end of one line and the next. */
	bool   got  = false;
	size_t seen = 0; /* of the buffer, searched already: a capture's line is
					  * megabytes, and comes in pieces */
	const double end = now_s() + (double)g_timeout_s *
									  (p->next_id > 1 ? 3.0 : 1.0);
	while (!got) {
		char *nl = p->buf.p && p->buf.n > seen
					   ? memchr(p->buf.p + seen, '\n', p->buf.n - seen)
					   : NULL;
		seen     = nl ? 0 : p->buf.n;
		if (nl) {
			const size_t len = (size_t)(nl - p->buf.p);
			*nl = '\0';
			const char *id = strstr(p->buf.p, "\"id\":");
			const long  n  = id ? strtol(id + 5, NULL, 10) : 0;
			got = !(n > 0 && n < p->next_id);
			if (got && reply)
				str_add(reply, p->buf.p, len);
			p->buf.n -= len + 1;
			memmove(p->buf.p, nl + 1, p->buf.n);
			p->buf.p[p->buf.n] = '\0';
			continue;
		}
		if (now_s() >= end)
			break;
		struct pollfd pfd = { p->rfd, POLLIN, 0 };
		const int     left = (int)((end - now_s()) * 1000.0) + 1;
		const int     pr   = io_poll(&pfd, 1, left);
		if (pr < 0) {
#if !defined(_WIN32)
			if (errno == EINTR)
				continue;
#endif
			return false;
		}
		if (pr == 0)
			return false;
		char chunk[65536];
		long n = io_read(p->rfd, chunk, sizeof chunk);
		if (n <= 0) {
#if !defined(_WIN32)
			if (n < 0 && errno == EINTR)
				continue;
#endif
			return false;
		}
		str_add(&p->buf, chunk, (size_t)n);
	}
	return got;
}

/* `"key":"value"` in a JSON object, unescaped into `out`. The scan is the
 * whole of this program's JSON reading: what the port answers is one object
 * of known shape, and a parser for all of it would be a second one in the
 * tree. Returns false where the key is not there. */
bool json_str_at(const char *obj, const char *key, Str *out)
{
	Str pat = { 0 };
	str_addf(&pat, "\"%s\":\"", key);
	const char *at = obj ? strstr(obj, pat.p) : NULL;
	str_free(&pat);
	if (!at)
		return false;
	at += strlen("\"") + strlen(key) + strlen("\":");
	out->n = 0;
	return json_unescape(at, out) != NULL;
}

bool output_name_is(const char *said, size_t n, const char *name)
{
	const size_t k = strlen(name);
	return k && n >= k && !strncmp(said, name, k) &&
		   (n == k || said[k] == ' ');
}

/* A number's text for `"key":` -- an integer, a float or -1. */
double json_num_at(const char *obj, const char *key, double dflt)
{
	Str pat = { 0 };
	str_addf(&pat, "\"%s\":", key);
	const char *at = obj ? strstr(obj, pat.p) : NULL;
	str_free(&pat);
	if (!at)
		return dflt;
	at += strlen("\"") + strlen(key) + strlen("\":");
	return strtod(at, NULL);
}

bool json_bool_at(const char *obj, const char *key, bool dflt)
{
	Str pat = { 0 };
	str_addf(&pat, "\"%s\":", key);
	const char *at = obj ? strstr(obj, pat.p) : NULL;
	str_free(&pat);
	if (!at)
		return dflt;
	at += strlen("\"") + strlen(key) + strlen("\":");
	if (!strncmp(at, "true", 4))
		return true;
	if (!strncmp(at, "false", 5))
		return false;
	return dflt;
}

/* The `tools/call` exchange: the first text item's contents, unescaped, into
 * p->text and returned; the image item, if any, into p->image (still
 * base64). NULL where the call failed or the port said so. */
const char *mcp_call(Port *p, const char *tool, const char *args_json)
{
	Str params = { 0 };
	str_addf(&params, "{\"name\":\"%s\",\"arguments\":%s}", tool,
			 args_json ? args_json : "{}");
	Str reply = { 0 };
	const bool ok = rpc(p, "tools/call", params.p, &reply);
	str_free(&params);
	p->text.n = 0;
	/* Emptied and not only counted out: a reply that carries no text item --
	 * a refusal is one -- otherwise reads as the text of the call before it,
	 * which is a check passing or failing on the wrong line. */
	if (p->text.p && p->text.cap)
		p->text.p[0] = '\0';
	p->image.n = 0;
	p->err = true;
	if (!ok) {
		str_free(&reply);
		return NULL;
	}
	/* "result":{"content":[{"type":"text","text":"..."},{"type":"image",
	 * "data":"..."}],"isError":false} -- the strings unescaped as they are
	 * found, in the order the port writes them. */
	const char *at = strstr(reply.p, "\"content\":[");
	if (at && json_str_at(at, "text", &p->text)) {
		/* Nothing: the text is unescaped in place, which the base64 that
		 * may follow does not disturb. */
	}
	json_str_at(reply.p, "data", &p->image);
	/* A JSON-RPC error object has no result and no isError: an answer
	 * with neither is no success with nothing to say. */
	p->err = !strstr(reply.p, "\"result\":") ||
			 json_bool_at(reply.p, "isError", false);
	str_free(&reply);
	return p->err ? NULL : p->text.p;
}

/* mcp_call() with the arguments object written from a format. */
const char *ask(Port *p, const char *tool, const char *fmt, ...)
{
	char    args[512];
	va_list ap;
	va_start(ap, fmt);
	const int n = vsnprintf(args, sizeof args, fmt, ap);
	va_end(ap);
	return mcp_call(p, tool, n > 0 ? args : "{}");
}

/* The words of `buf`, split on spaces, into `out`: what execvp() wants from
 * one string. It is cut in place, so it is the caller's own copy and the
 * pointers point into it. */
int words(char *buf, char **out, int max)
{
	int n = 0;
	char *p = buf;
	while (*p && n < max) {
		while (*p == ' ')
			p++;
		if (!*p)
			break;
		out[n++] = p;
		while (*p && *p != ' ')
			p++;
		if (*p)
			*p++ = '\0';
	}
	out[n] = NULL;
	return n;
}

/* A whole number from a word, or `dflt` where it is not one. */
int whole(const char *word, int dflt)
{
	if (!word || !*word)
		return dflt;
	char *end = NULL;
	const long v = strtol(word, &end, 10);
	return *end || v < 0 || v > 3600 ? dflt : (int)v;
}

/* A line on stderr where FNL_ROUND_DEBUG is set: each command run or
 * started. */
void dbg(const char *fmt, ...)
{
	if (!getenv("FNL_ROUND_DEBUG"))
		return;
	va_list ap;
	va_start(ap, fmt);
	fputs("round: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

/* A command run for what it says, and a port over a command's stdio: ssh and
 * socat are how another machine is reached, and Windows reaches one as a
 * socket it starts itself (prog_start), never through these. */
#if !defined(_WIN32)
/* The most a remote answer may be kept: the longest honest one is a round's
 * 640 KiB paste in base64. Past it the rest is drained and dropped, so the
 * command is not left blocked on a full pipe, and the answer is refused. */
#define SH_RUN_MAX ((size_t)64u * 1024u * 1024u)

/* The standard output, whole, into `out`. False where the command could not
 * be run or said more than SH_RUN_MAX; `*status` is the exit status or -1. */
bool sh_run(const char *cmd, Str *out, int *status)
{
	dbg("run: %s", cmd);
	FILE *f = popen(cmd, "r");
	if (!f)
		return false;
	char   buf[1024];
	size_t n;
	bool   over = false;
	out->n      = 0;
	while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
		if (out->n + n > SH_RUN_MAX) {
			over = true;
			continue;
		}
		str_add(out, buf, n);
	}
	if (out->p)
		out->p[out->n] = '\0';
	const int rc = pclose(f);
	*status = over || rc < 0 ? -1
			: WIFEXITED(rc) ? WEXITSTATUS(rc)
							: -1;
	return !over;
}

/* The shared connections' sockets: the login's runtime directory, gone at
 * logout and nobody else's. A path a shell or words() would cut, or one too
 * long for a socket once ssh has added its temporary suffix, shares
 * nothing: every connection is then its own, as it was. */
static bool ssh_ctl_dir(char *out, size_t n)
{
	const char *run = getenv("XDG_RUNTIME_DIR");
	if (!run || !*run)
		return false;
	const int len = snprintf(out, n, "%s/fenestal-ssh", run);
	/* sun_path's 108, less %C's 40 hex, the slash and ssh's 17. */
	if (len < 0 || (size_t)len >= n || len > 108 - 40 - 1 - 17)
		return false;
	for (const char *p = out; *p; p++)
		if (!strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
					"0123456789/._-",
					*p))
			return false;
	if (mkdir(out, S_IRWXU) != 0 && errno != EEXIST)
		return false;
	struct stat st;
	return stat(out, &st) == 0 && S_ISDIR(st.st_mode) &&
		   st.st_uid == getuid() && (st.st_mode & 077) == 0;
}

/* `argv` run with its standard streams on /dev/null, waited for up to
 * `seconds` and killed after: its exit status, or -1. */
static int ssh_quiet(char *const argv[], double seconds)
{
	const pid_t pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
		const int nul = open("/dev/null", O_RDWR);
		if (nul >= 0) {
			dup2(nul, 0);
			dup2(nul, 1);
			dup2(nul, 2);
			if (nul > 2)
				close(nul);
		}
		execvp(argv[0], argv);
		_exit(127);
	}
	const double end = now_s() + seconds;
	int          st  = 0;
	for (;;) {
		const pid_t r = waitpid(pid, &st, WNOHANG);
		if (r == pid)
			break;
		if (r < 0 && errno != EINTR)
			return -1;
		if (now_s() > end) {
			kill(pid, SIGKILL);
			waitpid(pid, &st, 0);
			return -1;
		}
		sleep_s(0.02);
	}
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* The bound on the connection itself: a connect that takes longer than
 * ConnectTimeout, or a peer silent for ServerAliveInterval times
 * ServerAliveCountMax (the SSH_BOUND_S a command gets), ends ssh with 255. */
#define SSH_BOUND_WORDS                                                       \
	"-o BatchMode=yes -o ConnectTimeout=10 -o ServerAliveInterval=15 "        \
	"-o ServerAliveCountMax=4"

/* Each machine's shared connection, as this process last saw it: asked
 * again once it is half a minute old, since a machine that rebooted under
 * a round has taken its master with it. */
typedef struct {
	char   dest[256];
	double seen;
} SshMaster;

static void ssh_master_up(const char *dest, const char *path)
{
	static SshMaster masters[32];
	static int       n;
	SshMaster       *m = NULL;
	for (int i = 0; i < n && !m; i++)
		if (!strcmp(masters[i].dest, dest))
			m = &masters[i];
	if (!m) {
		if (n == (int)(sizeof masters / sizeof masters[0]) ||
			strlen(dest) >= sizeof masters[0].dest)
			return;
		m = &masters[n++];
		snprintf(m->dest, sizeof m->dest, "%s", dest);
		m->seen = -1e9;
	}
	if (now_s() - m->seen < 30.0)
		return;
	m->seen = now_s();
	char ctl[256];
	snprintf(ctl, sizeof ctl, "ControlPath=%s", path);
	static char ssh_w[] = "ssh", o_w[] = "-o", big_o[] = "-O",
				check_w[] = "check";
	char        dw[256];
	snprintf(dw, sizeof dw, "%s", dest);
	char *check[] = { ssh_w, o_w, ctl, big_o, check_w, dw, NULL };
	if (ssh_quiet(check, 5.0) == 0)
		return;
	/* Started by itself, its streams on /dev/null: the master ControlMaster
	 * =auto would make of a round's first command keeps that command's
	 * stderr, and a pipe read to its end would then wait out the persist.
	 * -f returns once it is in; it is its own session from then, so a
	 * Ctrl+C here does not end it, and ten idle minutes do. sshd serves
	 * ten sessions a connection by default, and a round holds three
	 * (the hands, the hold, the port's bridge) beside its commands. */
	char line[512];
	snprintf(line, sizeof line,
			 "ssh -f -N -M -o ControlPersist=600 " SSH_BOUND_WORDS " -o %s",
			 ctl);
	char *argv[24];
	const int k = words(line, argv, 20);
	argv[k]     = dw;
	argv[k + 1] = NULL;
	(void)ssh_quiet(argv, 30.0);
}

const char *ssh_opts(const char *dest)
{
	static char shared[512];
	static int  ready; /* 0 unasked, 1 sharing, -1 not */
	if (!ready) {
		char dir[200];
		if (ssh_ctl_dir(dir, sizeof dir)) {
			snprintf(shared, sizeof shared,
					 SSH_BOUND_WORDS " -o ControlMaster=no "
					 "-o ControlPath=%s/%%C",
					 dir);
			ready = 1;
		} else {
			ready = -1;
		}
	}
	if (!dest || ready < 0)
		return SSH_BOUND_WORDS;
	/* ControlMaster=no: a command finds the master or connects alone,
	 * and never becomes one. */
	const char *path = strstr(shared, "ControlPath=") + 12;
	ssh_master_up(dest, path);
	return shared;
}

const char *ssh_bound(int seconds)
{
	/* coreutils' and FreeBSD's; a Mac has none, and its commands then go
	 * unbounded with the connection's bounds alone rather than failing
	 * with 127 for a missing program. */
	static int have = -1;
	if (have < 0) {
		Str o  = { 0 };
		int rc = -1;
		have   = sh_run("command -v timeout >/dev/null 2>&1", &o, &rc) &&
				 rc == 0;
		str_free(&o);
	}
	static char buf[48];
	if (!have || seconds <= 0)
		return "";
	snprintf(buf, sizeof buf, "timeout -k 5 %d ", seconds);
	return buf;
}

int remote_alive(const char *host, long pid)
{
	Str  out = { 0 };
	char cmd[1200];
	int  status = -1;
	/* kill -0's own 1 is "no such process"; ssh's 255 and timeout's 124
	 * are no answer, and a program is not taken for gone on one. */
	snprintf(cmd, sizeof cmd, "%sssh -n %s %.200s 'kill -0 %ld' 2>/dev/null",
			 ssh_bound(SSH_BOUND_S), ssh_opts(host), host, pid);
	const bool ok = sh_run(cmd, &out, &status);
	str_free(&out);
	if (!ok || status < 0 || ssh_failed(status))
		return -1;
	return status == 0 ? 1 : 0;
}

bool ssh_failed(int status)
{
	return status == 255 || status == 124 || status == 137;
}

bool remote_gone(const char *host, long pid)
{
	return remote_alive(host, pid) == 0;
}

/* A port over a command's standard input and output: `ssh host
 * fenestal-mcp` is how another machine's window is reached, and `socat -`
 * how a socket is, where a socket is not connectable directly. The command
 * is this program's child, and its two pipes are the port's ends. */
void port_spawn(Port *p, char *const argv[])
{
	int in[2], out[2];
	if (pipe(in) != 0 || pipe(out) != 0)
		DIE("pipe: %s", strerror(errno));
	const pid_t pid = fork();
	if (pid < 0)
		DIE("fork: %s", strerror(errno));
	if (pid == 0) {
		dup2(in[0], 0);
		dup2(out[1], 1);
		close(in[0]);
		close(in[1]);
		close(out[0]);
		close(out[1]);
		execvp(argv[0], argv);
		_exit(127);
	}
	close(in[0]);
	close(out[1]);
	p->wfd = in[1];
	p->rfd = out[0];
	p->cmd = pid;
}
#else
/* On Windows a port is always a socket the round connects to itself: there
 * is no ssh here (the laptop is reached by its agent, not this tool), and a
 * command that speaks the framing is `fenestal-mcp` over the socket the
 * round already names. */
bool sh_run(const char *cmd, Str *out, int *status)
{
	(void)cmd;
	(void)out;
	if (status)
		*status = -1;
	return false;
}

bool remote_gone(const char *host, long pid)
{
	(void)host;
	(void)pid;
	return false;
}

int remote_alive(const char *host, long pid)
{
	(void)host;
	(void)pid;
	return -1;
}

const char *ssh_opts(const char *dest)
{
	(void)dest;
	return "";
}

const char *ssh_bound(int seconds)
{
	(void)seconds;
	return "";
}

bool ssh_failed(int status)
{
	return status == 255 || status == 124 || status == 137;
}

void port_spawn(Port *p, char *const argv[])
{
	(void)argv;
	memset(p, 0, sizeof *p);
	p->rfd = p->wfd = INVALID_SOCKET;
	p->cmd = 0;
}
#endif

void port_close(Port *p)
{
#if defined(_WIN32)
	/* A Windows round's port is a socket it connected to (no command it
	 * spawned), so only the socket is closed. */
	if (p->rfd != SOCK_NONE && p->rfd == p->wfd)
		io_close(p->rfd);
	else {
		if (p->rfd != SOCK_NONE)
			io_close(p->rfd);
		if (p->wfd != SOCK_NONE && p->wfd != p->rfd)
			io_close(p->wfd);
	}
	p->rfd = p->wfd = SOCK_NONE;
#else
	if (p->cmd > 0) {
		kill(p->cmd, SIGTERM);
		waitpid(p->cmd, NULL, 0);
	} else {
		if (p->rfd > 0 && p->rfd == p->wfd)
			close(p->rfd);
	}
	if (p->rfd > 0 && p->rfd != p->wfd)
		close(p->rfd);
	if (p->wfd > 0 && p->rfd != p->wfd)
		close(p->wfd);
	p->rfd = p->wfd = -1;
#endif
}

/* ---- the program --------------------------------------------------------- */

#define SOCK_MAX 512


void lines_read(Prog *pr)
{
	FILE *f = fopen(pr->log_path, "r");
	if (!f)
		return;
	pr->lines.n = 0;
	char buf[4096];
	size_t n;
	while ((n = fread(buf, 1, sizeof buf, f)) > 0)
		str_add(&pr->lines, buf, n);
	if (pr->lines.p)
		pr->lines.p[pr->lines.n] = '\0';
	fclose(f);
}

/* The port's directory, as src/core/mcp.c chooses it. Called for the
 * agent's own temporary directories too, so the per-user one below a
 * shared /tmp is made before they are. */
const char *socket_dir(void)
{
	static char dir[MCP_PATH_MAX];
#if defined(_WIN32)
	const char *first = getenv("TEMP");
	const char *second = getenv("TMP");
#else
	const char *first = getenv("XDG_RUNTIME_DIR");
	const char *second = getenv("TMPDIR");
#endif
	/* A directory it could not show to be this user's alone would hold the
	 * port and ssh's control socket, which is a login on another machine. */
	if (!mcp_path_dir(dir, sizeof dir, first, second))
		DIE("no directory only this user can change to put a port in: %s",
			*dir ? dir : "none is named");
	return dir;
}

void prog_sockets(Prog *pr)
{
#if defined(_WIN32)
	/* The separator is the backslash: %TEMP% is a Windows path, and the
	 * port's name is the one mcp.c made there. */
	snprintf(pr->base, sizeof pr->base, "%s\\fenestal-%ld", socket_dir(),
			 (long)pr->pid);
	snprintf(pr->sock, sizeof pr->sock, "%.500s.sock", pr->base);
#else
	snprintf(pr->base, sizeof pr->base, "%s/fenestal-%ld", socket_dir(),
			 (long)pr->pid);
	/* Shorter than the base by the suffix, so the two fit together. */
	snprintf(pr->sock, sizeof pr->sock, "%.500s.sock", pr->base);
#endif
}

/* Wait for the nth window's port to appear. */
bool prog_wait_socket(Prog *pr, int n, double seconds)
{
	char path[SOCK_MAX];
	if (n <= 1)
		snprintf(path, sizeof path, "%s", pr->sock);
	else
		snprintf(path, sizeof path, "%.490s-%d.sock", pr->base, n);
	const double end = now_s() + seconds;
	while (now_s() < end) {
#if defined(_WIN32)
		/* Windows' AF_UNIX path is a file the program names, but whether a
		 * window answers on it is a connect: the bus-side stat that
		 * answers here is the POSIX one, and this is the same answer
		 * without a stat. */
		Sock s = socket(AF_UNIX, SOCK_STREAM, 0);
		if (s != SOCK_NONE) {
			struct sockaddr_un a;
			memset(&a, 0, sizeof a);
			a.sun_family = AF_UNIX;
			if (strlen(path) < sizeof a.sun_path) {
				strcpy(a.sun_path, path);
				const bool up =
					connect(s, (const struct sockaddr *)&a,
							sizeof a) == 0;
				io_close(s);
				if (up)
					return true;
			} else {
				io_close(s);
			}
		}
		/* Ended? A process that is gone has no window. */
		if (pr->pid > 0) {
			HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pr->pid);
			if (h) {
				const DWORD w = WaitForSingleObject(h, 0);
				if (w == WAIT_OBJECT_0) {
					pr->ended = true;
					DWORD code = 0;
					GetExitCodeProcess(h, &code);
					pr->rc = (int)code;
					CloseHandle(h);
					return false;
				}
				CloseHandle(h);
			}
		}
#else
		struct stat st;
		if (stat(path, &st) == 0 && S_ISSOCK(st.st_mode))
			return true;
		int status = 0;
		if (waitpid(pr->pid, &status, WNOHANG) == pr->pid) {
			pr->ended = true;
			pr->rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
			return false;
		}
#endif
		sleep_s(0.02);
	}
	return false;
}

void prog_start(Prog *pr, char *const argv[], char *const envp[],
					   const char *log_path)
{
	snprintf(pr->log_path, sizeof pr->log_path, "%.500s", log_path);
#if defined(_WIN32)
	/* The program's output into a file, its input from NUL: {
	 * prog_start()'s POSIX reason. CreateProcess takes the command line
	 * as one string, so the words are quoted and joined. */
	char cmdline[4096];
	size_t at = 0;
	for (int i = 0; argv[i] && at + 1 < sizeof cmdline; i++) {
		const char *a = argv[i];
		if (i)
			cmdline[at++] = ' ';
		if (at + 1 < sizeof cmdline)
			cmdline[at++] = '"';
		for (; *a && at + 1 < sizeof cmdline; a++)
			cmdline[at++] = *a;
		if (at + 1 < sizeof cmdline)
			cmdline[at++] = '"';
	}
	cmdline[at] = '\0';
	/* The environment, as a Windows block: CreateProcess with a null one
	 * inherits this program's, and the FNL_* the round tells the program --
	 * FNL_MCP=1, the renderer, the echo -- are then lost. Sorted, as the
	 * block is meant to be, and double-nul ended. */
	char *block = NULL;
	if (envp) {
		int n = 0;
		while (envp[n])
			n++;
		char **sorted = malloc(sizeof(char *) * ((size_t)n + 1));
		if (sorted) {
			for (int i = 0; i < n; i++)
				sorted[i] = envp[i];
			for (int i = 1; i < n; i++) {
				char *key = sorted[i];
				int   j   = i - 1;
				while (j >= 0 && _stricmp(sorted[j], key) > 0) {
					sorted[j + 1] = sorted[j];
					j--;
				}
				sorted[j + 1] = key;
			}
			size_t len = 0;
			for (int i = 0; i < n; i++)
				len += strlen(sorted[i]) + 1;
			block = calloc(1, len + 1);
			if (block) {
				size_t off = 0;
				for (int i = 0; i < n; i++) {
					const size_t l = strlen(sorted[i]) + 1;
					memcpy(block + off, sorted[i], l);
					off += l;
				}
				block[off] = '\0';
			}
			free(sorted);
		}
	}
	SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
	HANDLE log = CreateFileA(log_path, GENERIC_WRITE, FILE_SHARE_READ, &sa,
							 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	HANDLE nul = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ, &sa,
							 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	STARTUPINFOA si;
	PROCESS_INFORMATION pi;
	memset(&si, 0, sizeof si);
	memset(&pi, 0, sizeof pi);
	si.cb          = sizeof si;
	si.dwFlags     = STARTF_USESTDHANDLES;
	si.hStdInput   = nul;
	si.hStdOutput  = log;
	si.hStdError   = log;
	if (!CreateProcessA(argv[0], cmdline, NULL, NULL, TRUE, 0, block, NULL,
						&si, &pi))
		DIE("CreateProcess %s: %lu", argv[0], (unsigned long)GetLastError());
	free(block);
	if (log != INVALID_HANDLE_VALUE)
		CloseHandle(log);
	if (nul != INVALID_HANDLE_VALUE)
		CloseHandle(nul);
	pr->pid = (ProcId)pi.dwProcessId;
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
#else
	pr->pid = fork();
	if (pr->pid < 0)
		DIE("fork: %s", strerror(errno));
	if (pr->pid == 0) {
		/* Its own log file, not a pipe this program has to drain: a
		 * program that fills a pipe nobody reads stops drawing, and the
		 * round's own thread is the one that would have to read it. */
		const int out = open(log_path, O_WRONLY | O_CREAT | O_TRUNC,
							 S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH);
		if (out >= 0) {
			dup2(out, 1);
			dup2(out, 2);
			close(out);
		}
		const int devnull = open("/dev/null", O_RDONLY);
		if (devnull >= 0) {
			dup2(devnull, 0);
			close(devnull);
		}
		execve(argv[0], argv, envp);
		_exit(127);
	}
#endif
}

#if !defined(_WIN32)

/* A word quoted for a shell: single quotes around it, each of its own turned
 * into the `'\''` a single-quoted string takes. */
static void shell_word(Str *out, const char *s)
{
	str_addc(out, '\'');
	for (; *s; s++) {
		if (*s == '\'')
			str_adds(out, "'\\''");
		else
			str_addc(out, *s);
	}
	str_addc(out, '\'');
}

/* The program started on the machine `ssh` reaches: the same tree, at the
 * path it has here, run with its output into a file there -- a file, not a
 * pipe, for prog_start()'s reason -- and its pid echoed back. Windows has no
 * ssh here (the laptop is reached by its agent, and a Windows round runs its
 * own program), so both are POSIX's. `logs` is the directory there its
 * output goes to, a plain path only that account can write. `pass`, where it
 * is not NULL, is the
 * NAME=VALUE words the launcher gave for the program alone (--pass). */
long remote_start(const char *host, const char *dir, const char *logs,
				  const char *backend, const char *renderer,
				  const char *variant, char *const pass[], int n_pass,
				  char *log_out, size_t log_n)
{
	snprintf(log_out, log_n, "%.299s/fenestal-round-%ld-%.24s.log", logs,
			 (long)getpid(), variant);
	/* The window server's own variables are the session's, and a session
	 * over ssh has none of this one's: driving the machine this program runs
	 * on (`localhost`) is the one case where they must be passed on, since
	 * the window has to open on the display it was told about. A bare
	 * machine needs none of them. */
	const bool  here = !strcmp(host, "localhost") || !strcmp(host, "127.0.0.1");
	const char *disp = here ? getenv("DISPLAY") : NULL;
	const char *wl   = here ? getenv("WAYLAND_DISPLAY") : NULL;
	const char *rt   = here ? getenv("XDG_RUNTIME_DIR") : NULL;
	/* X's own authority file is part of "which display may this client
	 * draw on": without it the server answers and then refuses. */
	const char *xa   = here ? getenv("XAUTHORITY") : NULL;

	Str cmd = { 0 };
	/* A `;`, not a `&&`: `cd x && prog &` puts the whole list in the
	 * background, and the shell then waits for it -- the ssh session stays
	 * open for as long as the window does. The directory is quoted, and is
	 * the loader path too: a checker tree's --stage leaves its sanitizer
	 * runtime beside the program (tools/drive/bare.c), and a release one's
	 * directory holds no library to shadow. */
	str_adds(&cmd, "cd ");
	shell_word(&cmd, dir);
	str_adds(&cmd, "; LD_LIBRARY_PATH=");
	shell_word(&cmd, dir);
	str_addc(&cmd, ' ');
	if (disp)
		str_addf(&cmd, "DISPLAY=%.160s ", disp);
	if (wl)
		str_addf(&cmd, "WAYLAND_DISPLAY=%.160s ", wl);
	if (rt)
		str_addf(&cmd, "XDG_RUNTIME_DIR=%.300s ", rt);
	if (xa)
		str_addf(&cmd, "XAUTHORITY=%.300s ", xa);
	/* A tree with one backend of its own -- macOS, Windows -- is not told
	 * one: `none` is the round's word for that. */
	str_adds(&cmd, "FNL_MCP=1 ");
	if (strcmp(backend, "none") != 0)
		str_addf(&cmd, "FNL_BACKEND=%s ", backend);
	str_addf(&cmd, "FNL_RENDERER=%s FNL_ECHO_EVENTS=1 FNL_GPU_RANK=off ",
			 renderer);
	if (strcmp(variant, "release") != 0)
		str_adds(&cmd, "FNL_VK_VALIDATION=1 ");
	/* The launcher's own words for the program: an LD_PRELOAD or an option a
	 * checker wants there and not in this program. A NAME=VALUE is written
	 * as an assignment -- the name bare, the value quoted -- since quoting
	 * the whole word makes the shell read it as a command's name, not as
	 * the program's environment. */
	for (int k = 0; k < n_pass; k++) {
		const char *eq = strchr(pass[k], '=');
		if (eq && eq != pass[k]) {
			str_add(&cmd, pass[k], (size_t)(eq - pass[k]));
			str_addc(&cmd, '=');
			shell_word(&cmd, eq + 1);
		} else {
			shell_word(&cmd, pass[k]);
		}
		str_addc(&cmd, ' ');
	}
	/* Standard input too, or the program holds the ssh channel's open and
	 * the channel outlives the command that started it. */
	str_addf(&cmd, "nohup ./fenestal-testbed --frame-times < /dev/null "
				   "> %.400s 2>&1 & echo $!",
			 log_out);

	/* ssh takes the whole remote command as one argument, so nothing of it
	 * is a local shell's to mangle. */
	dbg("start: %s", cmd.p);
	/* A machine that answers nothing must not hold the round: ssh's own
	 * bounds, and the wait below for a host that connects and then says
	 * nothing. Made before the fork: the shared connection is started by
	 * this process, which keeps the note that it is up. */
	char opts[600];
	snprintf(opts, sizeof opts, "ssh %s", ssh_opts(host));
	int fds[2];
	if (pipe(fds) != 0)
		DIE("pipe: %s", strerror(errno));
	const pid_t child = fork();
	if (child < 0)
		DIE("fork: %s", strerror(errno));
	if (child == 0) {
		dup2(fds[1], 1);
		close(fds[0]);
		close(fds[1]);
		char     *args[32];
		const int k = words(opts, args, 28);
		args[k]     = (char *)host;
		args[k + 1] = cmd.p;
		args[k + 2] = NULL;
		execvp("ssh", args);
		_exit(127);
	}
	close(fds[1]);
	char   buf[128];
	size_t n = 0;
	bool   timed_out = false;
	for (;;) {
		if (n >= sizeof buf - 1)
			break;
		struct pollfd pfd = { .fd = fds[0], .events = POLLIN };
		const int pr = poll(&pfd, 1, 10000);
		if (pr < 0 && errno == EINTR)
			continue;
		if (pr <= 0) { /* ten seconds of silence: no pid is coming */
			timed_out = true;
			break;
		}
		const ssize_t r = read(fds[0], buf + n, sizeof buf - 1 - n);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			break;
		n += (size_t)r;
	}
	buf[n] = '\0';
	close(fds[0]);
	if (timed_out)
		kill(child, SIGKILL);
	waitpid(child, NULL, 0);
	str_free(&cmd);
	if (timed_out)
		return -1;
	/* A number and nothing else that matters: a failed ssh leaves this
	 * empty, and 0 is no program to wait on. */
	char *end      = NULL;
	const long pid = strtol(buf, &end, 10);
	if (end == buf || pid <= 0)
		return -1;
	while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')
		end++;
	return *end ? -1 : pid;
}

/* The log fetched from the machine, whole, into the local one the sections
 * read: what the library said there is what this program would have read
 * here. Written beside it and renamed over it once the copy is whole, so a
 * reader between two fetches has the last one and never an empty file, and
 * a fetch that failed leaves the last one standing. */
void remote_log(const char *host, const char *remote, const char *local)
{
	char cmd[1600], part[1100];
	snprintf(part, sizeof part, "%.1000s.part", local);
	snprintf(cmd, sizeof cmd,
			 "%sssh -n %s %.120s 'cat %.511s' 2>/dev/null",
			 ssh_bound(SSH_BOUND_S), ssh_opts(host), host, remote);
	FILE *f = popen(cmd, "r");
	if (!f)
		return;
	FILE *out = fopen(part, "w");
	if (!out) {
		pclose(f);
		return;
	}
	char buf[4096];
	size_t n;
	bool   ok = true;
	while ((n = fread(buf, 1, sizeof buf, f)) > 0)
		if (fwrite(buf, 1, n, out) != n)
			ok = false;
	if (fclose(out) != 0)
		ok = false;
	const int rc = pclose(f);
	if (ok && rc != -1 && WIFEXITED(rc) && WEXITSTATUS(rc) == 0)
		rename(part, local);
	else
		remove(part);
}

#else
long remote_start(const char *host, const char *dir, const char *logs,
				  const char *backend, const char *renderer,
				  const char *variant, char *const pass[], int n_pass,
				  char *log_out, size_t log_n)
{
	(void)host;
	(void)dir;
	(void)logs;
	(void)backend;
	(void)renderer;
	(void)variant;
	(void)pass;
	(void)n_pass;
	if (log_out && log_n)
		log_out[0] = '\0';
	return -1;
}

void remote_log(const char *host, const char *remote, const char *local)
{
	(void)host;
	(void)remote;
	(void)local;
}
#endif
