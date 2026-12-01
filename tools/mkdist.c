/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Pack the sources this tree needs in order to build, and nothing else --
 * mkdist.py in C.
 *
 *     build/<tree>/<variant>/mkdist            -> build/fenestal.zip
 *     build/<tree>/<variant>/mkdist --dry-run  -> the manifest, and what it
 *                                                 dropped
 *     build/<tree>/<variant>/mkdist --worktree -> the working tree as it
 *                                                 stands
 *     build/<tree>/<variant>/mkdist --keep-comments -o FILE
 *
 * build.sh runs it twice after a successful build: once as above, and once
 * with --keep-comments into build/fenestal-commented.zip, the same files
 * with every comment in place.
 *
 * Paths in the archive are the paths in the tree, with no wrapping
 * directory, so `unzip -d fenestal` is the habit that keeps it out of the
 * current one.
 *
 * What goes in is an allowlist (NEEDED), not a filter: a new top-level file
 * or dot file is out by default, where a denylist would ship it unnoticed.
 * The exclusions the archive promises are then checked against the selected
 * set. Candidates are `git ls-files`, so nothing gitignored is one: the
 * index's files by default, and with --worktree every file on disk that git
 * does not ignore, tracked or not (`./build.sh dist`).
 *
 * Comments are stripped, by a scanner per language and never by a regex:
 * this tree writes comment delimiters inside string literals, and `#` is a
 * comment in only some of the places the five languages here use it. Every
 * stripper's output is then checked -- only_deletions(), idempotence, and
 * the language's own parser where there is one -- and a file that fails
 * goes in verbatim: a comment left in is cosmetic, a mangled source is not.
 * The one comment kept is a file's licence lines, put back on top of what
 * the scanner leaves (relicence()).
 *
 * Entries are sorted, stamped with the zip epoch and given the git index's
 * mode -- with --worktree, 644 or 755 by the file's own execute bit -- so
 * two archives of one tree are byte-identical. The deflate stream is zlib's
 * as zipfile feeds it -- the data at Z_NO_FLUSH, then a flush, at the
 * default level, which is the one a bare ZipInfo gets -- so the archive
 * matches the script's to the byte where the host's zlib is the one Python
 * links.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

#define ROOT_MAX 4096
static char root[ROOT_MAX];

static void root_of(const char *argv0)
{
	char self[4096];
	if (!realpath(argv0, self))
		snprintf(self, sizeof self, "%s", argv0);
	char *slash = strrchr(self, '/');
	for (int k = 0; k < 4 && slash; k++) {
		*slash = '\0';
		slash  = strrchr(self, '/');
	}
	snprintf(root, sizeof root, "%s", self);
}

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
static _Noreturn void die(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "mkdist: ");
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	exit(1);
}

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
static void say(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "mkdist: ");
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

/* ---- strings ------------------------------------------------------------- */

typedef struct {
	char  *p;
	size_t n, cap;
} Buf;

static void buf_add(Buf *b, const char *s, size_t n)
{
	/* No single append is more than half the address space's count: a
	 * length that says it is one is one the caller could not have meant,
	 * and the sum below would wrap before the buffer grew. */
	if (n > SIZE_MAX / 2)
		die("out of memory\n");
	if (b->n + n + 1 > b->cap) {
		size_t cap = b->cap ? b->cap : 4096;
		while (cap < b->n + n + 1)
			cap *= 2;
		char *q = realloc(b->p, cap);
		if (!q)
			die("out of memory\n");
		b->p   = q;
		b->cap = cap;
	}
	memcpy(b->p + b->n, s, n);
	b->n += n;
	b->p[b->n] = '\0';
}

static void buf_adds(Buf *b, const char *s)
{
	buf_add(b, s, strlen(s));
}

static void buf_addc(Buf *b, char c)
{
	buf_add(b, &c, 1);
}

static void buf_free(Buf *b)
{
	free(b->p);
	b->p = NULL;
	b->n = b->cap = 0;
}

static bool word_char(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		   (c >= '0' && c <= '9') || c == '_';
}

static bool ws(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' ||
		   c == '\f';
}

static char *xread(const char *path, size_t *outn)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	size_t cap = 65536, n = 0;
	char  *p   = malloc(cap);
	if (!p) {
		fclose(f);
		return NULL;
	}
	for (;;) {
		if (n + 4096 + 1 > cap) {
			cap *= 2;
			char *q = realloc(p, cap);
			if (!q)
				die("out of memory\n");
			p = q;
		}
		const size_t got = fread(p + n, 1, 4096, f);
		n += got;
		if (got < 4096)
			break;
	}
	fclose(f);
	p[n] = '\0';
	if (outn)
		*outn = n;
	return p;
}

/* The UTF-8 Python's decode('utf-8') accepts. */
static bool utf8_ok(const unsigned char *s, size_t n)
{
	size_t i = 0;
	while (i < n) {
		const unsigned char c = s[i];
		if (c < 0x80) {
			i++;
			continue;
		}
		size_t extra;
		unsigned cp;
		if ((c & 0xe0) == 0xc0) {
			extra = 1;
			cp    = c & 0x1f;
		} else if ((c & 0xf0) == 0xe0) {
			extra = 2;
			cp    = c & 0x0f;
		} else if ((c & 0xf8) == 0xf0) {
			extra = 3;
			cp    = c & 0x07;
		} else {
			return false;
		}
		if (i + extra >= n)
			return false;
		for (size_t k = 1; k <= extra; k++) {
			if (i + k >= n || (s[i + k] & 0xc0) != 0x80)
				return false;
			cp = (cp << 6) | (s[i + k] & 0x3f);
		}
		/* Overlong, surrogate and out-of-range sequences. */
		if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) ||
			(extra == 3 && cp < 0x10000) || cp > 0x10ffff ||
			(cp >= 0xd800 && cp <= 0xdfff))
			return false;
		i += extra + 1;
	}
	return true;
}

/* ---- processes ----------------------------------------------------------- */

/* argv run with `cwd`, `input` on its stdin: its stdout and stderr, its
 * status, and the errno an exec failed with. */
static int run_capture(const char *const *argv, const char *cwd,
					   const char *input, size_t inlen, Buf *out,
					   Buf *err, int *exec_errno)
{
	int inp[2] = { -1, -1 }, outp[2], errp[2], execp[2];
	if (input && pipe(inp) != 0)
		die("pipe: %s\n", strerror(errno));
	if (pipe(outp) != 0 || pipe(errp) != 0 || pipe(execp) != 0)
		die("pipe: %s\n", strerror(errno));
	fflush(NULL);
	const pid_t pid = fork();
	if (pid < 0)
		die("fork: %s\n", strerror(errno));
	if (pid == 0) {
		if (cwd && chdir(cwd) != 0)
			_exit(126);
		if (input) {
			close(inp[1]);
			if (dup2(inp[0], 0) < 0)
				_exit(126);
		} else {
			const int devnull = open("/dev/null", O_RDONLY);
			if (devnull >= 0)
				dup2(devnull, 0);
		}
		dup2(outp[1], 1);
		dup2(errp[1], 2);
		fcntl(execp[1], F_SETFD, FD_CLOEXEC);
		close(outp[0]);
		close(errp[0]);
		execvp(argv[0], (char *const *)argv);
		const int e = errno;
		if (write(execp[1], &e, sizeof e) < 0) {
			/* Nothing to say it with. */
		}
		_exit(127);
	}
	close(outp[1]);
	close(errp[1]);
	close(execp[1]);
	if (input)
		close(inp[0]);
	*exec_errno = 0;
	struct pollfd pfd[4];
	int           nfd = 0;
	int           in_fd = input ? inp[1] : -1;
	size_t        in_at = 0;
	int           exec_fd = execp[0];
	int           out_fd = outp[0], err_fd = errp[0];
	while (out_fd >= 0 || err_fd >= 0 || exec_fd >= 0 || in_fd >= 0) {
		nfd = 0;
		int oi = -1, ei = -1, xi = -1, ii = -1;
		if (out_fd >= 0) {
			pfd[nfd].fd     = out_fd;
			pfd[nfd].events = POLLIN;
			oi              = nfd++;
		}
		if (err_fd >= 0) {
			pfd[nfd].fd     = err_fd;
			pfd[nfd].events = POLLIN;
			ei              = nfd++;
		}
		if (exec_fd >= 0) {
			pfd[nfd].fd     = exec_fd;
			pfd[nfd].events = POLLIN;
			xi              = nfd++;
		}
		if (in_fd >= 0) {
			pfd[nfd].fd     = in_fd;
			pfd[nfd].events = POLLOUT;
			ii              = nfd++;
		}
		if (poll(pfd, (nfds_t)nfd, -1) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		char chunk[65536];
		if (oi >= 0 && (pfd[oi].revents & (POLLIN | POLLHUP))) {
			const ssize_t got = read(out_fd, chunk, sizeof chunk);
			if (got > 0)
				buf_add(out, chunk, (size_t)got);
			else {
				close(out_fd);
				out_fd = -1;
			}
		}
		if (ei >= 0 && (pfd[ei].revents & (POLLIN | POLLHUP))) {
			const ssize_t got = read(err_fd, chunk, sizeof chunk);
			if (got > 0)
				buf_add(err, chunk, (size_t)got);
			else {
				close(err_fd);
				err_fd = -1;
			}
		}
		if (xi >= 0 && (pfd[xi].revents & (POLLIN | POLLHUP))) {
			int got = 0;
			const ssize_t r =
				read(exec_fd, &got, sizeof got);
			if (r == (ssize_t)sizeof got)
				*exec_errno = got;
			close(exec_fd);
			exec_fd = -1;
		}
		if (ii >= 0 && (pfd[ii].revents & (POLLOUT | POLLERR |
										   POLLHUP))) {
			const size_t left = inlen - in_at;
			const ssize_t put =
				write(in_fd, input + in_at,
					  left < 65536 ? left : 65536);
			if (put > 0)
				in_at += (size_t)put;
			if (put <= 0 || in_at >= inlen) {
				close(in_fd);
				in_fd = -1;
			}
		}
	}
	int status = 0;
	waitpid(pid, &status, 0);
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	return 128 + WTERMSIG(status);
}

/* ---- tidy ---------------------------------------------------------------- */

typedef struct {
	size_t a, e;
} Range;

/* Trailing white space out and runs of blank lines down to one, as
 * tidy() does, with the result a new buffer. */
static char *tidy(const char *s, size_t n, size_t *outn)
{
	Range *lines = NULL;
	int    nl = 0, cap = 0;
	size_t i  = 0;
	while (i <= n) {
		const char *nlpos = memchr(s + i, '\n', n - i);
		const size_t le   = nlpos ? (size_t)(nlpos - s) : n;
		size_t       e    = le;
		while (e > i && ws(s[e - 1]))
			e--;
		const bool blank = e == i;
		if (!blank) {
			if (nl == cap) {
				cap = cap ? cap * 2 : 64;
				Range *q = realloc(lines, (size_t)cap * sizeof *q);
				if (!q)
					die("out of memory\n");
				lines = q;
			}
			lines[nl].a = i;
			lines[nl].e = e;
			nl++;
		} else if (nl > 0 && lines[nl - 1].a != lines[nl - 1].e) {
			if (nl == cap) {
				cap = cap ? cap * 2 : 64;
				Range *q = realloc(lines, (size_t)cap * sizeof *q);
				if (!q)
					die("out of memory\n");
				lines = q;
			}
			lines[nl].a = lines[nl].e = i;
			nl++;
		}
		if (!nlpos)
			break;
		i = le + 1;
	}
	/* The blank line the model keeps is one at the end of a run; drop a
	 * trailing one. */
	while (nl > 0 && lines[nl - 1].a == lines[nl - 1].e)
		nl--;
	Buf out = { 0 };
	for (int k = 0; k < nl; k++) {
		if (k)
			buf_addc(&out, '\n');
		buf_add(&out, s + lines[k].a, lines[k].e - lines[k].a);
	}
	if (nl)
		buf_addc(&out, '\n');
	free(lines);
	*outn = out.n;
	if (!out.p)
		out.p = strdup("");
	return out.p;
}

/* Is `stripped` `original` with characters removed, white space ignored? */
static bool only_deletions(const char *orig, size_t on, const char *strip,
						   size_t sn)
{
	size_t o = 0, s = 0;
	while (s < sn) {
		if (ws(strip[s])) {
			s++;
			continue;
		}
		bool found = false;
		while (o < on) {
			if (!ws(orig[o]) && orig[o] == strip[s]) {
				o++;
				found = true;
				break;
			}
			o++;
		}
		if (!found)
			return false;
		s++;
	}
	return true;
}

/* ---- the C scanner, and the GLSL that shares its comment syntax --------- */

/* One past the literal opening at s[i], or -1 when it does not close on
 * this logical line. */
static long c_literal_end(const char *s, size_t n, size_t i)
{
	const char quote = s[i];
	size_t     j     = i + 1;
	while (j < n) {
		if (s[j] == '\\')
			j += 2;
		else if (s[j] == '\n')
			return -1;
		else if (s[j] == quote)
			return (long)(j + 1);
		else
			j++;
	}
	return -1;
}

/* The newline ending a // comment, splicing included. */
static size_t line_comment_end(const char *s, size_t n, size_t i)
{
	for (;;) {
		const char *nl = memchr(s + i, '\n', n - i);
		if (!nl)
			return n;
		const size_t at = (size_t)(nl - s);
		size_t       k  = at;
		while (k > i && (s[k - 1] == ' ' || s[k - 1] == '\t'))
			k--;
		if (k <= i || s[k - 1] != '\\')
			return at;
		i = at + 1;
	}
}

static size_t count_nl(const char *s, size_t from, size_t to)
{
	size_t c = 0;
	for (size_t i = from; i < to; i++)
		if (s[i] == '\n')
			c++;
	return c;
}

static void add_nl(Buf *out, size_t c)
{
	for (size_t k = 0; k < c; k++)
		buf_addc(out, '\n');
}

static bool strip_c(const char *s, size_t n, Buf *out, char *err, size_t en)
{
	size_t i = 0;
	while (i < n) {
		const char c = s[i];
		if (c == '"' || c == '\'') {
			const long end = c_literal_end(s, n, i);
			if (end < 0) {
				buf_addc(out, c);
				i++;
			} else {
				buf_add(out, s + i, (size_t)end - i);
				i = (size_t)end;
			}
		} else if (c == '/' && i + 1 < n && s[i + 1] == '*') {
			const char *e = strstr(s + i + 2, "*/");
			if (!e) {
				snprintf(err, en, "unterminated /* comment");
				return false;
			}
			const size_t end = (size_t)(e - s) + 2;
			buf_addc(out, ' ');
			add_nl(out, count_nl(s, i, end));
			i = end;
		} else if (c == '/' && i + 1 < n && s[i + 1] == '/') {
			const size_t end = line_comment_end(s, n, i);
			buf_addc(out, ' ');
			add_nl(out, count_nl(s, i, end));
			i = end;
		} else {
			buf_addc(out, c);
			i++;
		}
	}
	return true;
}

/* ---- Python -------------------------------------------------------------- */

static bool ident_start(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static bool py_prefix(const char *w, size_t n)
{
	static const char *const P[] = { "r", "u",  "b",  "f", "rb",
									 "br", "fr", "rf" };
	for (size_t k = 0; k < sizeof P / sizeof P[0]; k++) {
		if (strlen(P[k]) != n)
			continue;
		size_t j = 0;
		while (j < n) {
			char c = w[j];
			if (c >= 'A' && c <= 'Z')
				c = (char)(c - 'A' + 'a');
			if (c != P[k][j])
				break;
			j++;
		}
		if (j == n)
			return true;
	}
	return false;
}

/* One past the string opening at s[i]; an unterminated one is an error. */
static long py_string_end(const char *s, size_t n, size_t i,
						  char *err, size_t en)
{
	const bool triple = i + 2 < n && s[i] == s[i + 1] &&
						s[i] == s[i + 2] &&
						(s[i] == '"' || s[i] == '\'');
	const size_t len = triple ? 3 : 1;
	size_t       j   = i + len;
	while (j < n) {
		if (s[j] == '\\') {
			j += 2;
		} else if (j + len <= n && !strncmp(s + j, s + i, len)) {
			return (long)(j + len);
		} else if (s[j] == '\n' && len == 1) {
			snprintf(err, en, "unterminated string literal");
			return -1;
		} else {
			j++;
		}
	}
	snprintf(err, en, "unterminated string literal");
	return -1;
}

/* `coding[:=]\s*[-\w.]+`, searched in a comment. */
static bool coding_cookie(const char *c, size_t n)
{
	for (size_t i = 0; i + 6 <= n; i++) {
		if (strncmp(c + i, "coding", 6))
			continue;
		if (i + 6 >= n || (c[i + 6] != ':' && c[i + 6] != '='))
			continue;
		size_t k = i + 7;
		while (k < n && ws(c[k]))
			k++;
		size_t d = k;
		while (k < n && (word_char(c[k]) || c[k] == '-' || c[k] == '.'))
			k++;
		if (k > d)
			return true;
	}
	return false;
}

static bool strip_py(const char *s, size_t n, Buf *out, char *err, size_t en)
{
	size_t i = 0;
	while (i < n) {
		const char c = s[i];
		if (c == '#') {
			const char *nl = memchr(s + i, '\n', n - i);
			const size_t end = nl ? (size_t)(nl - s) : n;
			bool keep = false;
			if (i == 0 && end - i >= 2 && s[1] == '!')
				keep = true;
			else if (coding_cookie(s + i, end - i) &&
					 count_nl(s, 0, i) <= 1)
				keep = true;
			if (keep)
				buf_add(out, s + i, end - i);
			i = end;
		} else if (c == '"' || c == '\'') {
			const long end = py_string_end(s, n, i, err, en);
			if (end < 0)
				return false;
			buf_add(out, s + i, (size_t)end - i);
			i = (size_t)end;
		} else if (ident_start(c)) {
			size_t e = i + 1;
			while (e < n && word_char(s[e]))
				e++;
			if (py_prefix(s + i, e - i) && e < n &&
				(s[e] == '"' || s[e] == '\'')) {
				const long end = py_string_end(s, n, e, err, en);
				if (end < 0)
					return false;
				e = (size_t)end;
			}
			buf_add(out, s + i, e - i);
			i = e;
		} else {
			buf_addc(out, c);
			i++;
		}
	}
	return true;
}

/* ---- CMake --------------------------------------------------------------- */

/* `\[(=*)\[` at position i. */
static bool bracket_at(const char *s, size_t n, size_t i, size_t *eq,
					   size_t *end)
{
	if (i >= n || s[i] != '[')
		return false;
	size_t k = i + 1;
	while (k < n && s[k] == '=')
		k++;
	if (k >= n || s[k] != '[')
		return false;
	*eq  = k - i - 1;
	*end = k + 1;
	return true;
}

/* One past the bracket's close, or 0 when it never closes. */
static size_t bracket_end(const char *s, size_t n, size_t from, size_t eq)
{
	char close[8];
	size_t cl = 0;
	close[cl++] = ']';
	for (size_t k = 0; k < eq; k++)
		close[cl++] = '=';
	close[cl++] = ']';
	for (size_t i = from; i + cl <= n; i++)
		if (!strncmp(s + i, close, cl))
			return i + cl;
	return 0;
}

static long cmake_quoted_end(const char *s, size_t n, size_t i)
{
	size_t j = i + 1;
	while (j < n) {
		if (s[j] == '\\')
			j += 2;
		else if (s[j] == '"')
			return (long)(j + 1);
		else
			j++;
	}
	return -1;
}

static bool cmake_boundary(const char *s, size_t i)
{
	return i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t' ||
		   s[i - 1] == '\r' || s[i - 1] == '\n' || s[i - 1] == '(';
}

static bool strip_cmake(const char *s, size_t n, Buf *out, char *err,
						size_t en)
{
	size_t i = 0;
	while (i < n) {
		const char c = s[i];
		if (c == '\\') {
			buf_add(out, s + i, i + 1 < n ? 2 : 1);
			i += 2;
		} else if (c == '"') {
			const long end = cmake_quoted_end(s, n, i);
			if (end < 0) {
				snprintf(err, en, "unterminated quoted argument");
				return false;
			}
			buf_add(out, s + i, (size_t)end - i);
			i = (size_t)end;
		} else if (c == '#') {
			size_t eq, be, end;
			if (bracket_at(s, n, i + 1, &eq, &be)) {
				end = bracket_end(s, n, be, eq);
				if (!end) {
					snprintf(err, en,
							 "unterminated bracket comment");
					return false;
				}
			} else {
				const char *nl = memchr(s + i, '\n', n - i);
				end            = nl ? (size_t)(nl - s) : n;
			}
			buf_addc(out, ' ');
			add_nl(out, count_nl(s, i, end));
			i = end;
		} else if (c == '[' && cmake_boundary(s, i)) {
			size_t eq, be, end;
			if (bracket_at(s, n, i, &eq, &be)) {
				end = bracket_end(s, n, be, eq);
				if (!end) {
					snprintf(err, en, "unterminated bracket ");
					return false;
				}
				buf_add(out, s + i, end - i);
				i = end;
			} else {
				buf_addc(out, c);
				i++;
			}
		} else {
			buf_addc(out, c);
			i++;
		}
	}
	return true;
}

/* The parentheses still balance outside quotes and brackets? */
static bool check_cmake(const char *s, size_t n, char *err, size_t en)
{
	int    depth = 0;
	size_t i     = 0;
	while (i < n) {
		const char c = s[i];
		if (c == '\\') {
			i += 2;
		} else if (c == '"') {
			const long end = cmake_quoted_end(s, n, i);
			if (end < 0) {
				snprintf(err, en, "unterminated quoted argument");
				return false;
			}
			i = (size_t)end;
		} else if (c == '[' && cmake_boundary(s, i)) {
			size_t eq, be;
			if (bracket_at(s, n, i, &eq, &be)) {
				const size_t end = bracket_end(s, n, be, eq);
				if (!end) {
					snprintf(err, en, "unterminated bracket ");
					return false;
				}
				i = end;
			} else {
				i++;
			}
		} else {
			if (c == '(')
				depth++;
			else if (c == ')')
				depth--;
			if (depth < 0) {
				snprintf(err, en,
						 "unbalanced ) after stripping");
				return false;
			}
			i++;
		}
	}
	if (depth) {
		snprintf(err, en, "%d unclosed ( after stripping", depth);
		return false;
	}
	return true;
}

/* ---- the shell ----------------------------------------------------------- */

static bool sh_word_break(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ';' ||
		   c == '|' || c == '&' || c == '(' || c == ')' || c == '<' ||
		   c == '>';
}

static bool strip_sh(const char *s, size_t n, Buf *out, char *err, size_t en)
{
	size_t i = 0;
	while (i < n) {
		const char c = s[i];
		if (c == '\\') {
			buf_add(out, s + i, i + 1 < n ? 2 : 1);
			i += 2;
		} else if (c == '#' && (i == 0 || sh_word_break(s[i - 1]))) {
			const char *nl = memchr(s + i, '\n', n - i);
			const size_t end = nl ? (size_t)(nl - s) : n;
			if (i == 0 && end - i >= 2 && s[1] == '!')
				buf_add(out, s + i, end - i);
			else
				buf_addc(out, ' ');
			i = end;
		} else if (c == '<' && i + 1 < n && s[i + 1] == '<') {
			snprintf(err, en, "heredoc or <<, not handled");
			return false;
		} else if (c == '\'') {
			const char *e = memchr(s + i + 1, '\'', n - i - 1);
			if (!e) {
				snprintf(err, en, "unterminated '");
				return false;
			}
			const size_t end = (size_t)(e - s) + 1;
			buf_add(out, s + i, end - i);
			i = end;
		} else if (c == '"') {
			size_t j = i + 1;
			while (j < n && s[j] != '"') {
				if (s[j] == '\\')
					j += 2;
				else
					j++;
			}
			if (j >= n) {
				snprintf(err, en, "unterminated \"");
				return false;
			}
			buf_add(out, s + i, j + 1 - i);
			i = j + 1;
		} else if (c == '`') {
			const char *e = memchr(s + i + 1, '`', n - i - 1);
			if (!e) {
				snprintf(err, en, "unterminated `");
				return false;
			}
			const size_t end = (size_t)(e - s) + 1;
			buf_add(out, s + i, end - i);
			i = end;
		} else {
			buf_addc(out, c);
			i++;
		}
	}
	return true;
}

static bool contains(const char *s, size_t n, const char *needle)
{
	const size_t nl = strlen(needle);
	for (size_t i = 0; i + nl <= n; i++)
		if (!strncmp(s + i, needle, nl))
			return true;
	return false;
}

static bool check_sh(const char *text, size_t n, char *err, size_t en)
{
	const char *nl    = memchr(text, '\n', n);
	const size_t first = nl ? (size_t)(nl - text) : n;
	const char  *shell = contains(text, first, "bash") ? "bash" : "sh";
	const char  *argv[] = { shell, "-n", NULL };
	Buf          out = { 0 }, er = { 0 };
	int          exec_errno = 0;
	const int    rc =
		run_capture(argv, NULL, text, n, &out, &er, &exec_errno);
	if (exec_errno) {
		snprintf(err, en, "no %s to check with: %s", shell,
				 strerror(exec_errno));
		buf_free(&out);
		buf_free(&er);
		return false;
	}
	if (rc != 0) {
		/* Python's str(e).strip() of the shell's own complaint. */
		size_t a = 0, e = er.n;
		while (a < e && ws(er.p[a]))
			a++;
		while (e > a && ws(er.p[e - 1]))
			e--;
		snprintf(err, en, "%s -n: %.*s", shell, (int)(e - a), er.p + a);
		buf_free(&out);
		buf_free(&er);
		return false;
	}
	buf_free(&out);
	buf_free(&er);
	return true;
}

/* ---- # comments, for the suppression files ------------------------------- */

static bool strip_hash(const char *s, size_t n, Buf *out)
{
	size_t i = 0;
	while (i <= n) {
		const char *nl = memchr(s + i, '\n', n - i);
		const size_t end = nl ? (size_t)(nl - s) : n;
		const char *cut = memchr(s + i, '#', end - i);
		const size_t body = cut ? (size_t)(cut - s) : end;
		buf_add(out, s + i, body - i);
		buf_addc(out, '\n');
		if (!nl)
			break;
		i = end + 1;
	}
	return true;
}

/* ---- which scanner a file gets ------------------------------------------- */

typedef enum {
	ST_NONE,
	ST_C,
	ST_PY,
	ST_CMAKE,
	ST_SH,
	ST_HASH,
} Stripper;

static bool ends_with(const char *path, const char *suf)
{
	const size_t pl = strlen(path), sl = strlen(suf);
	return pl >= sl && !strcmp(path + pl - sl, suf);
}

static Stripper stripper_for(const char *path)
{
	static const char *const C_SUFFIXES[] = {
		".c", ".h", ".m", ".vert", ".frag", ".comp", ".geom", ".glsl",
	};
	for (size_t k = 0; k < sizeof C_SUFFIXES / sizeof C_SUFFIXES[0]; k++)
		if (ends_with(path, C_SUFFIXES[k]))
			return ST_C;
	if (ends_with(path, ".py"))
		return ST_PY;
	const char *base = strrchr(path, '/');
	base             = base ? base + 1 : path;
	if (ends_with(path, ".cmake") || !strcmp(base, "CMakeLists.txt"))
		return ST_CMAKE;
	if (ends_with(path, ".sh"))
		return ST_SH;
	if (ends_with(path, ".supp"))
		return ST_HASH;
	return ST_NONE;
}

static const char *const KEEP_COMMENTS[] = { "include/", "examples/" };

static bool keep_comments_path(const char *path)
{
	for (size_t k = 0; k < 2; k++) {
		const size_t l = strlen(KEEP_COMMENTS[k]);
		if (!strncmp(path, KEEP_COMMENTS[k], l))
			return true;
	}
	return false;
}

/* ---- the licence lines --------------------------------------------------- */

#define LICENCE_SPAN 12

/* The opening comment marker off a licence line, and its closing one. */
static size_t licence_body(const char *ln, size_t n, size_t *body)
{
	size_t p = 0;
	while (p < n && ws(ln[p]))
		p++;
	bool matched = false;
	if (p + 1 < n && ln[p] == '/' && ln[p + 1] == '*') {
		p += 2;
		matched = true;
	} else if (p < n && ln[p] == '*') {
		p++;
		if (p < n && ln[p] == '/')
			p++;
		matched = true;
	} else if (p < n && ln[p] == '#' && (p + 1 >= n || ln[p + 1] != '!')) {
		p++;
		matched = true;
	}
	if (!matched) {
		p = 0;
	} else if (p < n && ws(ln[p])) {
		p++;
	}
	/* rstrip */
	size_t be = n;
	while (be > p && ws(ln[be - 1]))
		be--;
	/* A closing marker at the end, and the white space before it, out. */
	if (be >= 2 && ln[be - 2] == '*' && ln[be - 1] == '/') {
		size_t k = be - 2;
		while (k > p && ws(ln[k - 1]))
			k--;
		be = k;
	}
	*body = p;
	return be;
}

static bool licence_end(const char *b, size_t n)
{
	if (n >= 13 && !strncmp(b, "Copyright (c)", 13))
		return true;
	if (n >= 18 && !strncmp(b, "Written in ", 11)) {
		int d = 0;
		while (d < 4 && b[11 + d] >= '0' && b[11 + d] <= '9')
			d++;
		return d == 4 && !strncmp(b + 15, " by", 3);
	}
	return false;
}

/* The lines licence_lines() keeps, joined with '\n'. */
static char *licence_lines(const char *text, size_t n, size_t *outn)
{
	Buf    out    = { 0 };
	bool   inside = false;
	size_t line   = 0;
	for (size_t i = 0; i <= n && line < LICENCE_SPAN;) {
		const char  *nl = memchr(text + i, '\n', n - i);
		const size_t le = nl ? (size_t)(nl - text) : n;
		size_t       b;
		const size_t be = licence_body(text + i, le - i, &b);
		const char  *body = text + i + b;
		const size_t bl   = be - b;
		if (bl >= 24 && !strncmp(body, "SPDX-License-Identifier:", 24))
			inside = true;
		if (inside && bl) {
			if (out.n)
				buf_addc(&out, '\n');
			buf_add(&out, body, bl);
		}
		if (inside && licence_end(body, bl)) {
			*outn = out.n;
			if (!out.p)
				out.p = strdup("");
			return out.p;
		}
		line++;
		if (!nl)
			break;
		i = le + 1;
	}
	return NULL;
}

/* The two syntaxes the licence lines open with: a C block, or '# ' lines
 * after a shebang. */
static char *licence_block(const char *orig, size_t on, bool c_syntax)
{
	size_t ln = 0;
	char  *lines = licence_lines(orig, on, &ln);
	if (!lines)
		return NULL;
	Buf        block = { 0 };
	const char *p     = lines;
	while (p && *p) {
		const char *nl = strchr(p, '\n');
		const size_t l = nl ? (size_t)(nl - p) : strlen(p);
		if (c_syntax) {
			if (!block.n)
				buf_adds(&block, "/*\n");
			buf_adds(&block, " * ");
			buf_add(&block, p, l);
			buf_addc(&block, '\n');
		} else {
			buf_adds(&block, "# ");
			buf_add(&block, p, l);
			buf_addc(&block, '\n');
		}
		p = nl ? nl + 1 : NULL;
	}
	if (c_syntax)
		buf_adds(&block, " */\n");
	free(lines);
	/* Returned NUL-terminated and measured by its caller: a length
	 * written through a pointer is one -fanalyzer cannot carry from here
	 * to the buf_add that takes it. */
	if (!block.p)
		block.p = strdup("");
	return block.p;
}

/* ---- stripping one file -------------------------------------------------- */

static char *keep_original(const char *data, size_t dn, size_t *outn)
{
	char *copy = malloc(dn + 1);
	if (!copy)
		die("out of memory\n");
	memcpy(copy, data, dn);
	copy[dn] = '\0';
	*outn    = dn;
	return copy;
}

/* The scanner's output, tidied, relicenced and checked; the file back
 * unchanged on any failure, with one line saying why. */
static char *strip_file(const char *rel, const char *data, size_t dn,
						size_t *outn)
{
	const Stripper st = stripper_for(rel);
	if (st == ST_NONE || keep_comments_path(rel))
		return keep_original(data, dn, outn);
	if (!utf8_ok((const unsigned char *)data, dn)) {
		say("%s: not UTF-8, kept as is", rel);
		return keep_original(data, dn, outn);
	}
	char  err[512] = "";
	Buf   raw      = { 0 };
	size_t tn      = 0;
	bool  ok       = false;
	switch (st) {
	case ST_C: ok = strip_c(data, dn, &raw, err, sizeof err); break;
	case ST_PY: ok = strip_py(data, dn, &raw, err, sizeof err); break;
	case ST_CMAKE: ok = strip_cmake(data, dn, &raw, err, sizeof err); break;
	case ST_SH: ok = strip_sh(data, dn, &raw, err, sizeof err); break;
	case ST_HASH: ok = strip_hash(data, dn, &raw); break;
	default: break;
	}
	if (!ok) {
		say("%s: %s; kept with comments", rel, err);
		buf_free(&raw);
		return keep_original(data, dn, outn);
	}
	char *out = tidy(raw.p ? raw.p : "", raw.n, &tn);
	buf_free(&raw);
	/* The scanner may only have deleted: a mangled file is not sold as
	 * stripped. */
	if (!only_deletions(data, dn, out, tn)) {
		say("%s: output is not the input minus comments; kept with "
			"comments", rel);
		free(out);
		return keep_original(data, dn, outn);
	}
	/* And a second pass must change nothing: a swallowed quote reads as
	 * code once and as a string twice. */
	{
		Buf  raw2 = { 0 };
		bool ok2  = false;
		switch (st) {
		case ST_C:
			ok2 = strip_c(out, tn, &raw2, err, sizeof err);
			break;
		case ST_PY:
			ok2 = strip_py(out, tn, &raw2, err, sizeof err);
			break;
		case ST_CMAKE:
			ok2 = strip_cmake(out, tn, &raw2, err, sizeof err);
			break;
		case ST_SH:
			ok2 = strip_sh(out, tn, &raw2, err, sizeof err);
			break;
		case ST_HASH: ok2 = strip_hash(out, tn, &raw2); break;
		default: break;
		}
		size_t tn2 = 0;
		char  *out2 = ok2 ? tidy(raw2.p ? raw2.p : "", raw2.n, &tn2)
						  : NULL;
		buf_free(&raw2);
		if (!ok2) {
			say("%s: %s; kept with comments", rel, err);
			free(out);
			return keep_original(data, dn, outn);
		}
		if (tn2 != tn || memcmp(out2, out, tn)) {
			say("%s: stripping is not idempotent; kept with "
				"comments", rel);
			free(out2);
			free(out);
			return keep_original(data, dn, outn);
		}
		free(out2);
	}
	/* The licence lines back on top, after a shebang. */
	char        *block = licence_block(data, dn, st == ST_C);
	const size_t ln    = block ? strlen(block) : 0;
	if (block) {
		Buf rec = { 0 };
		if (tn >= 2 && out[0] == '#' && out[1] == '!') {
			size_t head = 0;
			while (head < tn && out[head] != '\n')
				head++;
			if (head < tn) {
				head++;         /* the shebang's own newline stays with it */
				buf_add(&rec, out, head);
				buf_add(&rec, block, ln);
				buf_add(&rec, out + head, tn - head);
			} else {
				buf_add(&rec, out, tn);
				buf_addc(&rec, '\n');
				buf_add(&rec, block, ln);
			}
		} else {
			buf_add(&rec, block, ln);
			buf_add(&rec, out, tn);
		}
		free(block);
		free(out);
		out = rec.p;
		tn  = rec.n;
	}
	/* The language's own parser, where there is one. */
	char err2[512] = "";
	bool ok3       = true;
	switch (st) {
	case ST_CMAKE: ok3 = check_cmake(out, tn, err2, sizeof err2); break;
	case ST_SH: ok3 = check_sh(out, tn, err2, sizeof err2); break;
	case ST_PY: {
		const char *argv[] = {
			"python3", "-c",
			"import sys\n"
			"try:\n"
			" d = sys.stdin.buffer.read().decode('utf-8')\n"
			" compile(d, sys.argv[1], 'exec')\n"
			"except Exception as e:\n"
			" sys.stdout.write(str(e))\n"
			" sys.exit(1)\n",
			rel, NULL
		};
		Buf o = { 0 }, e = { 0 };
		int                                    exec_errno = 0;
		const int rc = run_capture(argv, NULL, out, tn, &o, &e,
								   &exec_errno);
		if (exec_errno) {
			snprintf(err2, sizeof err2,
					 "no python3 to check with: %s",
					 strerror(exec_errno));
			ok3 = false;
		} else if (rc != 0) {
			/* The exception's own text, which is what the script prints:
			 * compile()'s message carries the file and line. */
			const Buf *msg = o.n ? &o : &e;
			size_t     a = 0, en2 = msg->n;
			while (a < en2 && ws(msg->p[a]))
				a++;
			while (en2 > a && ws(msg->p[en2 - 1]))
				en2--;
			snprintf(err2, sizeof err2, "%.*s", (int)(en2 - a),
					 msg->p + a);
			ok3 = false;
		}
		buf_free(&o);
		buf_free(&e);
		break;
	}
	default: break;
	}
	if (!ok3) {
		say("%s: %s; kept with comments", rel, err2);
		free(out);
		return keep_original(data, dn, outn);
	}
	*outn = tn;
	return out;
}

/* ---- what goes in -------------------------------------------------------- */

/* An allowlist row is a path, a directory ending in '/', or a top-level
 * glob with '*' in it. */
static const char *const NEEDED[] = {
	"LICENSE",
	"CMakeLists.txt",
	"build.sh",
	"run_all.sh",
	"cmake/",
	"fenestal.map",
	"tsan.supp",
	"tsan-lavapipe.supp",
	"lsan.supp",
	"valgrind.supp",
	"include/",
	"src/",
	"examples/",
	"testbed/",
	"demos/",
	"shaders/",
	"protocols/",
	"fonts/",
	"tools/",
	"docs/",
	"*.md",
};
#define NEEDED_N (sizeof NEEDED / sizeof NEEDED[0])

/* fnmatch's * and ? and [seq], which the top-level globs use. A star's
 * retry is carried in `star` and `mark` rather than by calling back in,
 * which is the same match without a recursion. */
static bool fnmatch_one(const char *p, const char *s)
{
	const char *star = NULL, *mark = NULL;
	for (;;) {
		bool ok;
		if (*p == '*') {
			while (*p == '*')
				p++;
			if (!*p)
				return true;
			star = p;
			mark = s;
			continue;
		}
		if (*p == '?') {
			ok = *s != '\0';
			if (ok) {
				p++;
				s++;
			}
		} else if (*p == '[') {
			const char *q = p + 1;
			bool        neg = false;
			if (*q == '!') {
				neg = true;
				q++;
			}
			bool hit = false, first = true;
			char prev = 0;
			if (*q == ']') {
				hit = *s == ']';
				q++;
				first = false;
			}
			while (*q && (*q != ']' || first)) {
				first = false;
				if (q[0] == '-' && q[1] && q[1] != ']' && prev) {
					if (*s >= prev && *s <= q[1])
						hit = true;
					prev = 0;
					q += 2;
				} else {
					if (*s == *q)
						hit = true;
					prev = *q;
					q++;
				}
			}
			ok = *q == ']' && hit != neg && *s != '\0';
			if (ok) {
				p = q + 1;
				s++;
			}
		} else if (*p == *s) {
			if (!*p)
				return true;
			p++;
			s++;
			ok = true;
		} else {
			ok = false;
		}
		if (ok)
			continue;
		if (star && *mark) {
			mark++;
			p = star;
			s = mark;
			continue;
		}
		return false;
	}
}

static bool glob_row(const char *path, const char *m)
{
	return strchr(m, '*') && !strchr(path, '/') && fnmatch_one(m, path);
}

static bool wanted(const char *path, const char *m)
{
	if (!strcmp(path, m))
		return true;
	const size_t ml = strlen(m);
	if (ml && m[ml - 1] == '/' && !strncmp(path, m, ml))
		return true;
	return glob_row(path, m);
}

static bool named(const char *path, const char *m)
{
	if (!strcmp(path, m))
		return true;
	return glob_row(path, m);
}

/* ---- the candidates ------------------------------------------------------ */

typedef struct {
	char    *path;
	unsigned mode;
} Ent;

typedef struct {
	Ent *e;
	int  n, cap;
} Ents;

static void ents_add(Ents *es, const char *path, size_t pl, unsigned mode)
{
	if (es->n == es->cap) {
		es->cap = es->cap ? es->cap * 2 : 1024;
		Ent *q = realloc(es->e, (size_t)es->cap * sizeof *q);
		if (!q)
			die("out of memory\n");
		es->e = q;
	}
	char *copy = malloc(pl + 1);
	if (!copy)
		die("out of memory\n");
	memcpy(copy, path, pl);
	copy[pl] = '\0';
	es->e[es->n].path = copy;
	es->e[es->n].mode = mode;
	es->n++;
}

static int ent_cmp(const void *a, const void *b)
{
	return strcmp(((const Ent *)a)->path, ((const Ent *)b)->path);
}

static void ents_sort(Ents *es)
{
	/* qsort needs an array, and an empty set has none. */
	if (es->n > 1)
		qsort(es->e, (size_t)es->n, sizeof es->e[0], ent_cmp);
	/* `sorted(set(...))`: one of each. */
	int w = 0;
	for (int i = 0; i < es->n; i++) {
		if (w > 0 && !strcmp(es->e[w - 1].path, es->e[i].path))
			continue;
		es->e[w++] = es->e[i];
	}
	es->n = w;
}

static bool ents_has(const Ents *es, const char *path)
{
	int lo = 0, hi = es->n - 1;
	while (lo <= hi) {
		const int mid = (lo + hi) / 2;
		const int c   = strcmp(es->e[mid].path, path);
		if (c == 0)
			return true;
		if (c < 0)
			lo = mid + 1;
		else
			hi = mid - 1;
	}
	return false;
}

/* `git ls-files -sz`'s entries. */
static void index_files(Ents *out)
{
	const char *argv[] = { "git", "ls-files", "-sz", NULL };
	Buf         o = { 0 }, e = { 0 };
	int         exec_errno = 0;
	const int rc = run_capture(argv, root, NULL, 0, &o, &e, &exec_errno);
	if (rc != 0)
		die("git ls-files failed\n");
	char *p = o.p ? o.p : (char *)"";
	while (p && *p) {
		const size_t l = strlen(p);
		const char  *tab = memchr(p, '\t', l);
		if (tab) {
			const unsigned mode =
				(unsigned)strtoul(p, NULL, 8);
			/* Files alone: a submodule's entry (160000) is no file to
			 * open, and a link's (120000) would be packed as the bytes
			 * of what it names under a link's mode. */
			if (mode == 0100644 || mode == 0100755)
				ents_add(out, tab + 1, l - (size_t)(tab + 1 - p),
						 mode);
		}
		p += l + 1;
	}
	ents_sort(out);
	buf_free(&o);
	buf_free(&e);
}

/* ---- collect ------------------------------------------------------------- */

static void verify(const Ents *chosen)
{
	for (int i = 0; i < chosen->n; i++) {
		const char *p = chosen->e[i].path;
		bool        hidden = false;
		for (const char *q = p; *q;) {
			if (*q == '.')
				hidden = true;
			const char *slash = strchr(q, '/');
			q = slash ? slash + 1 : q + strlen(q);
		}
		if (hidden) {
			fprintf(stderr,
					"mkdist: %s: hidden path in the manifest\n", p);
			exit(1);
		}
		const char *slash = strchr(p, '/');
		const size_t first = slash ? (size_t)(slash - p) : strlen(p);
		if (first == 5 && !strncmp(p, "build", 5)) {
			fprintf(stderr, "mkdist: %s: build tree in the manifest\n",
					p);
			exit(1);
		}
	}
}

/* The files the manifest names, and the mode each is packed with. */
static void collect(bool worktree, Ents *chosen, Ents *dropped)
{
	Ents candidates = { 0 };
	Ents tracked    = { 0 };
	if (worktree) {
		index_files(&tracked); /* the index's, for the modes */
		const char *argv[] = { "git", "ls-files", "-coz",
							   "--exclude-standard", NULL };
		Buf         o = { 0 }, e = { 0 };
		int         exec_errno = 0;
		const int   rc =
			run_capture(argv, root, NULL, 0, &o, &e, &exec_errno);
		if (rc != 0)
			die("git ls-files failed\n");
		char *p = o.p ? o.p : (char *)"";
		while (*p) {
			const size_t pl = strlen(p);
			char         full[ROOT_MAX + 600];
			snprintf(full, sizeof full, "%s/%s", root, p);
			struct stat st;
			if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) {
				p += pl + 1;
				continue;
			}
			if (!ents_has(&tracked, p)) {
				bool hidden = false;
				for (const char *q = p; *q;) {
					if (*q == '.')
						hidden = true;
					const char *slash = strchr(q, '/');
					q = slash ? slash + 1
							  : q + strlen(q);
				}
				if (hidden) {
					say("%s: hidden and untracked, left out", p);
					p += pl + 1;
					continue;
				}
			}
			ents_add(&candidates, p, pl,
					 (st.st_mode & 0111) ? 0100755u : 0100644u);
			p += pl + 1;
		}
		buf_free(&o);
		buf_free(&e);
	} else {
		index_files(&candidates);
	}
	ents_sort(&candidates);

	for (int i = 0; i < candidates.n; i++) {
		bool w = false;
		for (size_t m = 0; m < NEEDED_N && !w; m++)
			w = wanted(candidates.e[i].path, NEEDED[m]);
		if (w)
			ents_add(chosen, candidates.e[i].path,
					 strlen(candidates.e[i].path), candidates.e[i].mode);
	}
	ents_sort(chosen);

	/* A hidden file a subtree row drags in is left out with a line; the
	 * manifest names subtrees, and verify() is for a name. */
	int w = 0;
	for (int i = 0; i < chosen->n; i++) {
		bool is_named = false;
		for (size_t m = 0; m < NEEDED_N && !is_named; m++)
			is_named = named(chosen->e[i].path, NEEDED[m]);
		bool hidden = false;
		for (const char *q = chosen->e[i].path; *q;) {
			if (*q == '.')
				hidden = true;
			const char *slash = strchr(q, '/');
			q = slash ? slash + 1 : q + strlen(q);
		}
		if (!is_named && hidden) {
			say("%s: hidden, left out", chosen->e[i].path);
			free(chosen->e[i].path);
			continue;
		}
		chosen->e[w++] = chosen->e[i];
	}
	chosen->n = w;

	/* A stale entry is an archive short of something the tree promises. */
	for (size_t m = 0; m < NEEDED_N; m++) {
		bool any = false;
		for (int i = 0; i < candidates.n && !any; i++)
			any = wanted(candidates.e[i].path, NEEDED[m]);
		if (!any) {
			fprintf(stderr,
					"mkdist: %s: in the manifest, not in the tree\n",
					NEEDED[m]);
			exit(1);
		}
	}

	if (worktree) {
		for (int i = 0; i < chosen->n; i++)
			if (!ents_has(&tracked, chosen->e[i].path))
				say("%s: not tracked, packed as it is on disk",
					chosen->e[i].path);
	} else {
		/* The index is not the working tree until a commit makes it so;
		 * both differences are said out loud and neither fails. */
		w = 0;
		for (int i = 0; i < chosen->n; i++) {
			char        full[ROOT_MAX + 600];
			struct stat st;
			snprintf(full, sizeof full, "%s/%s", root,
					 chosen->e[i].path);
			if (stat(full, &st) != 0) {
				say("%s: tracked but not on disk, left out",
					chosen->e[i].path);
				free(chosen->e[i].path);
				continue;
			}
			chosen->e[w++] = chosen->e[i];
		}
		chosen->n = w;
		const char *argv[] = { "git", "ls-files", "-oz",
							   "--exclude-standard", NULL };
		Buf         o = { 0 }, e = { 0 };
		int         exec_errno = 0;
		const int   rc =
			run_capture(argv, root, NULL, 0, &o, &e, &exec_errno);
		if (rc != 0)
			die("git ls-files failed\n");
		Ents untracked = { 0 };
		char *p = o.p ? o.p : (char *)"";
		while (*p) {
			const size_t pl = strlen(p);
			bool         want = false;
			for (size_t m = 0; m < NEEDED_N && !want; m++)
				want = wanted(p, NEEDED[m]);
			if (want)
				ents_add(&untracked, p, pl, 0);
			p += pl + 1;
		}
		buf_free(&o);
		buf_free(&e);
		ents_sort(&untracked);
		for (int i = 0; i < untracked.n; i++)
			say("%s: not tracked yet, so not packed",
				untracked.e[i].path);
		if (untracked.n)
			say("--worktree (./build.sh dist) packs the working tree "
				"as it stands");
	}

	verify(chosen);

	/* Dropped: every candidate the manifest did not take. */
	for (int i = 0; i < candidates.n; i++) {
		bool took = false;
		for (int k = 0; k < chosen->n && !took; k++)
			took = !strcmp(chosen->e[k].path, candidates.e[i].path);
		if (!took)
			ents_add(dropped, candidates.e[i].path,
					 strlen(candidates.e[i].path), 0);
	}
	ents_sort(dropped);
}

/* ---- the zip ------------------------------------------------------------- */

typedef struct {
	char    *name;
	uint32_t crc, csize, usize, off;
	uint32_t extattr;
} ZipEnt;

static void wr16(FILE *f, unsigned v)
{
	fputc((int)(v & 0xff), f);
	fputc((int)((v >> 8) & 0xff), f);
}

static void wr32(FILE *f, uint32_t v)
{
	fputc((int)(v & 0xff), f);
	fputc((int)((v >> 8) & 0xff), f);
	fputc((int)((v >> 16) & 0xff), f);
	fputc((int)((v >> 24) & 0xff), f);
}

/* The epoch stamp setdown() writes. */
#define DOS_TIME 0x0000u
#define DOS_DATE 0x0021u

static void mkdir_p(const char *path)
{
	char tmp[ROOT_MAX + 600];
	snprintf(tmp, sizeof tmp, "%s", path);
	for (char *p = tmp + 1; *p; p++) {
		if (*p != '/')
			continue;
		*p = '\0';
		mkdir(tmp, 0777);
		*p = '/';
	}
	mkdir(tmp, 0777);
}

static void zip_write(const char *out_path, Ents *chosen, bool keep_comments,
					  long *files)
{
	const char *dir_end = strrchr(out_path, '/');
	if (dir_end) {
		char dir[ROOT_MAX + 600];
		const size_t dl = (size_t)(dir_end - out_path);
		snprintf(dir, sizeof dir, "%.*s", (int)dl, out_path);
		mkdir_p(dir);
	}
	FILE *f = fopen(out_path, "wb");
	if (!f)
		die("%s: cannot write it: %s\n", out_path, strerror(errno));
	ZipEnt *ents = calloc((size_t)chosen->n, sizeof *ents);
	if (!ents)
		die("out of memory\n");
	size_t   raw = 0, packed = 0;
	uint32_t cd_off = 0;
	for (int i = 0; i < chosen->n; i++) {
		const char *rel = chosen->e[i].path;
		char        full[ROOT_MAX + 600];
		snprintf(full, sizeof full, "%s/%s", root, rel);
		size_t      dn   = 0;
		char       *data = xread(full, &dn);
		if (!data)
			die("%s: cannot read it\n", rel);
		const bool counted = stripper_for(rel) != ST_NONE;
		if (counted)
			raw += dn;
		size_t outn = dn;
		if (!keep_comments) {
			char *stripped = strip_file(rel, data, dn, &outn);
			free(data);
			data = stripped;
		}
		if (counted)
			packed += outn;

		/* zlib's raw deflate, fed as zipfile feeds it: the whole data at
		 * Z_NO_FLUSH, then flush, not one Z_FINISH call -- the two streams
		 * differ -- and at the default level, since a ZipInfo's
		 * compress_level is unset and zipfile falls back to it. */
		z_stream zs;
		memset(&zs, 0, sizeof zs);
		if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8,
						 Z_DEFAULT_STRATEGY) != Z_OK)
			die("zlib: cannot start deflate\n");
		const uLongf bound = compressBound((uLong)outn) + 4096;
		unsigned char *cb  = malloc(bound);
		if (!cb)
			die("out of memory\n");
		zs.next_in   = (Bytef *)data;
		zs.avail_in  = (uInt)outn;
		zs.next_out  = cb;
		zs.avail_out = (uInt)bound;
		int rc;
		while (zs.avail_in > 0) {
			rc = deflate(&zs, Z_NO_FLUSH);
			if (rc != Z_OK || zs.avail_out == 0)
				die("zlib: deflate stopped early\n");
		}
		do {
			rc = deflate(&zs, Z_FINISH);
		} while (rc == Z_OK && zs.avail_out > 0);
		if (rc != Z_STREAM_END)
			die("zlib: deflate did not finish\n");
		const size_t csize = (size_t)zs.total_out;
		deflateEnd(&zs);

		ZipEnt *ze = &ents[i];
		ze->name   = strdup(rel);
		ze->crc    = (uint32_t)crc32(crc32(0L, Z_NULL, 0),
									 (const Bytef *)data, (uInt)outn);
		ze->csize  = (uint32_t)csize;
		ze->usize  = (uint32_t)outn;
		ze->extattr =
			(uint32_t)((uint32_t)(chosen->e[i].mode | 0100000u) << 16);
		ze->off     = (uint32_t)ftell(f);

		wr32(f, 0x04034b50u);
		wr16(f, 20); /* version needed */
		wr16(f, 0);  /* flags */
		wr16(f, 8);  /* deflate */
		wr16(f, DOS_TIME);
		wr16(f, DOS_DATE);
		wr32(f, ze->crc);
		wr32(f, ze->csize);
		wr32(f, ze->usize);
		wr16(f, (unsigned)strlen(ze->name));
		wr16(f, 0); /* extra */
		fwrite(ze->name, 1, strlen(ze->name), f);
		fwrite(cb, 1, csize, f);
		free(cb);
		free(data);
	}
	cd_off = (uint32_t)ftell(f);
	for (int i = 0; i < chosen->n; i++) {
		ZipEnt *ze = &ents[i];
		wr32(f, 0x02014b50u);
		wr16(f, (3u << 8) | 20u); /* made by: Unix, 2.0 */
		wr16(f, 20);
		wr16(f, 0);
		wr16(f, 8);
		wr16(f, DOS_TIME);
		wr16(f, DOS_DATE);
		wr32(f, ze->crc);
		wr32(f, ze->csize);
		wr32(f, ze->usize);
		wr16(f, (unsigned)strlen(ze->name));
		wr16(f, 0);
		wr16(f, 0);
		wr16(f, 0);
		wr16(f, 0);
		wr32(f, ze->extattr);
		wr32(f, ze->off);
		fwrite(ze->name, 1, strlen(ze->name), f);
	}
	const uint32_t cd_size = (uint32_t)ftell(f) - cd_off;
	wr32(f, 0x06054b50u);
	wr16(f, 0);
	wr16(f, 0);
	wr16(f, (unsigned)chosen->n);
	wr16(f, (unsigned)chosen->n);
	wr32(f, cd_size);
	wr32(f, cd_off);
	wr16(f, 0);
	/* A write that failed anywhere above left the stream's error set: a
	 * zip cut short by a full disk is a pack that failed, not one to
	 * report the size of. */
	const bool bad = ferror(f) != 0;
	if (fclose(f) != 0 || bad)
		die("%s: cannot write it: %s\n", out_path, strerror(errno));

	struct stat st;
	if (stat(out_path, &st) != 0)
		die("%s: cannot stat it\n", out_path);
	printf("%s: %d files, %.1f KiB\n", out_path, chosen->n,
		   (double)st.st_size / 1024.0);
	if (!keep_comments && raw)
		printf("text %.1f KiB -> %.1f KiB (%.0f%% comment and blank "
			   "line)\n",
			   (double)raw / 1024.0, (double)packed / 1024.0,
			   raw ? 100.0 * (double)(raw - packed) / (double)raw : 0.0);
	*files = chosen->n;
	for (int i = 0; i < chosen->n; i++)
		free(ents[i].name);
	free(ents);
}

/* ---- the tool ------------------------------------------------------------ */

int main(int argc, char **argv)
{
	signal(SIGPIPE, SIG_IGN);
	root_of(argc > 0 ? argv[0] : "mkdist");
	const char *output = NULL;
	bool        keep = false, dry = false, worktree = false;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-o") || !strcmp(argv[i], "--output")) {
			if (i + 1 >= argc) {
				fprintf(stderr,
						"mkdist: error: %s needs a value\n", argv[i]);
				return 2;
			}
			output = argv[++i];
		} else if (!strncmp(argv[i], "--output=", 9)) {
			output = argv[i] + 9;
		} else if (!strcmp(argv[i], "--keep-comments")) {
			keep = true;
		} else if (!strcmp(argv[i], "--dry-run")) {
			dry = true;
		} else if (!strcmp(argv[i], "--worktree")) {
			worktree = true;
		} else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
			printf("usage: mkdist [-o FILE] [--keep-comments] "
				   "[--dry-run] [--worktree]\n");
			return 0;
		} else {
			fprintf(stderr,
					"mkdist: error: unrecognized argument: %s\n",
					argv[i]);
			return 2;
		}
	}
	Ents chosen = { 0 }, dropped = { 0 };
	collect(worktree, &chosen, &dropped);
	char out_path[ROOT_MAX + 600];
	if (output) {
		snprintf(out_path, sizeof out_path, "%s", output);
	} else {
		snprintf(out_path, sizeof out_path, "%s/build/fenestal.zip",
				 root);
	}
	if (dry) {
		for (int i = 0; i < chosen.n; i++)
			printf("  %s\n", chosen.e[i].path);
		const char *what = worktree ? "candidate" : "tracked";
		printf("\n%d files in, %d %s files out:\n", chosen.n, dropped.n,
			   what);
		for (int i = 0; i < dropped.n; i++)
			printf("  - %s\n", dropped.e[i].path);
		printf("\nwould write %s\n", out_path);
		return 0;
	}
	long files = 0;
	zip_write(out_path, &chosen, keep, &files);
	return 0;
}
