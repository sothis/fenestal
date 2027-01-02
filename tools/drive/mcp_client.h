/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * What a tool here needs to speak the MCP port and to start the program it
 * speaks to: the JSON-RPC framing over a socket or a command's stdio, the
 * little JSON reading that answers of a known shape want, and a program
 * started, logged and waited for. round (tools/drive/round.c) drives a
 * window with it; pace measures one.
 *
 * Nothing here is the library's: this is the client side of
 * src/core/mcp.c, written for the tools that drive a program from outside
 * it, and it links nothing.
 */
#ifndef FNL_DRIVE_MCP_CLIENT_H
#define FNL_DRIVE_MCP_CLIENT_H

#include <stdbool.h>
#include <stdio.h>

#if defined(_WIN32)
#include <winsock2.h>
typedef SOCKET Sock;
#define SOCK_NONE INVALID_SOCKET
/* A process id: Windows' own, a DWORD widened. */
typedef long ProcId;
#else
#include <sys/types.h>
typedef int Sock;
#define SOCK_NONE (-1)
typedef pid_t ProcId;
#endif

/* The environment a program is handed: glibc's, declared here because
 * _POSIX_C_SOURCE does not name it; Windows' own is in the CRT's header. */
#if !defined(_WIN32)
extern char **environ;
#endif

/* The longest path a port or a program's log can take here. */
#define SOCK_MAX 512

/* A printf-shaped parameter, said so: clang's -Wformat-nonliteral takes a
 * wrapper's own vsnprintf for a format string's use unless the parameter is
 * declared one, which is what -Wformat=2's checking of the callers reads
 * too. Nothing of MSVC's cl takes the attribute; the cross tree's clang-cl
 * does. */
#if defined(__GNUC__) || defined(__clang__)
#define MCP_PRINTF(f, a) __attribute__((format(printf, f, a)))
#else
#define MCP_PRINTF(f, a)
#endif

/* A growable string. */
typedef struct {
	char  *p;
	size_t n, cap;
} Str;

typedef struct {
	/* One descriptor for a socket, two for a command's pipes. */
	Sock  rfd, wfd;
	ProcId cmd;     /* the command, where the port is one; 0 for a socket */
	long  next_id;
	Str   buf;      /* the line being read */
	Str   text;     /* the last reply's first text item */
	Str   image;    /* ... and its image item, base64 */
	bool  err;
} Port;

typedef struct {
	ProcId pid;
	char  sock[512];  /* the first window's port */
	char  base[512];  /* ... and the prefix the ones after it add to */
	char  log_path[512];
	Str   lines;      /* its stderr, whole */
	bool  ended;
	int   rc;
} Prog;

/* The round's options, which the client's waits read: how long a reply may
 * take, the command a port is reached by, and the machine a program is
 * started on. */
extern int         g_timeout_s;
extern bool        g_quiet;
extern const char *g_command;
extern const char *g_ssh;
extern const char *g_remote_dir;

double now_s(void);
void   sleep_s(double s);
void   str_add(Str *s, const char *p, size_t n);
void   str_adds(Str *s, const char *p);
void   str_addc(Str *s, char c);
void   str_addf(Str *s, const char *fmt, ...) MCP_PRINTF(2, 3);
void   str_free(Str *s);
const char *json_unescape(const char *p, Str *out);
bool json_str_at(const char *obj, const char *key, Str *out);
double json_num_at(const char *obj, const char *key, double dflt);
bool json_bool_at(const char *obj, const char *key, bool dflt);
/* Whether an output the library names (`said`, `n` bytes) is `name`: the
 * whole of it, or its leading words, so DP-1 is not eDP-1 or DP-10. Wayland
 * names an output by its description ("DP-1 (iiyama ...)"), which begins
 * with the connector the output list gives, and the Mac by AppKit's name,
 * spaces and all. */
bool output_name_is(const char *said, size_t n, const char *name);
bool rpc(Port *p, const char *method, const char *params, Str *reply);
const char *mcp_call(Port *p, const char *tool, const char *args_json);
const char *ask(Port *p, const char *tool, const char *fmt, ...)
	MCP_PRINTF(3, 4);
int  words(char *buf, char **out, int max);
int  whole(const char *word, int dflt);
void dbg(const char *fmt, ...) MCP_PRINTF(1, 2);
bool sh_run(const char *cmd, Str *out, int *status);

/* The longest a command run over ssh is waited for, under `timeout`: ssh's
 * own bounds end a connection that stops answering, and this one ends a
 * command that hangs on a connection that still does. */
#define SSH_BOUND_S 60
/* `timeout -k 5 <seconds> ` to put in front of an ssh command, or "" where
 * this host has no timeout(1) -- a Mac -- or `seconds` is not positive. A
 * buffer of its own, overwritten by the next call. */
const char *ssh_bound(int seconds);
/* ssh's options for every connection the harness makes, as words a shell
 * and words() both take (no quotes): BatchMode, a bound on the connect
 * and on a peer that stops answering, and, `dest` given, the machine's one
 * shared connection -- started by itself the first time it is wanted and
 * kept ten idle minutes, so a poll is a session on it and not a login. A
 * port forward passes NULL: its life is its own process's. "" on Windows. */
const char *ssh_opts(const char *dest);
/* Whether an ssh command's status is ssh's own failure, or `timeout`'s,
 * and so says nothing of the command it ran. */
bool ssh_failed(int status);
/* Whether `pid` is alive on `host`: 1, 0 where it is gone, -1 where the
 * machine could not be asked. */
int  remote_alive(const char *host, long pid);
/* remote_alive()'s 0 alone: no answer is not "gone". */
bool remote_gone(const char *host, long pid);
void port_spawn(Port *p, char *const argv[]);
void port_close(Port *p);
void lines_read(Prog *pr);
const char *socket_dir(void);
void prog_sockets(Prog *pr);
bool prog_wait_socket(Prog *pr, int n, double seconds);
void prog_start(Prog *pr, char *const argv[], char *const envp[],
				const char *log_path);
long remote_start(const char *host, const char *dir, const char *logs,
				  const char *backend, const char *renderer,
				  const char *variant, char *const pass[], int n_pass,
				  char *log_out, size_t log_n);
void remote_log(const char *host, const char *remote, const char *local);

#endif /* FNL_DRIVE_MCP_CLIENT_H */
