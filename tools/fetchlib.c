/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The fetch tools' shared half, as fetchlib.h says.
 */
#include "fetchlib.h"

#if defined(_WIN32)
/* A Windows round drives its own window and reaches no other machine: the
 * fetchers -- subprocesses, archives and POSIX paths -- are the build's
 * tools alone, and only the one bare.c names is answered here. */
bool fetch_download(const char *url, const char *path)
{
	(void)url;
	(void)path;
	return false;
}
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void fail_oom(void)
{
	fprintf(stderr, "fetchlib: out of memory\n");
	exit(1);
}

/* ---- the state directory ------------------------------------------------- */

char *fetch_state(void)
{
	const char *xdg  = getenv("XDG_STATE_HOME");
	const char *home = getenv("HOME");
	char        buf[4096];
	if (xdg && *xdg) {
		snprintf(buf, sizeof buf, "%s/fenestal", xdg);
	} else if (home && *home) {
		snprintf(buf, sizeof buf, "%s/.local/state/fenestal", home);
	} else {
		snprintf(buf, sizeof buf, "/nonexistent/.local/state/fenestal");
	}
	return strdup(buf);
}

void fetch_mkdir_p(const char *path)
{
	char buf[4096];
	snprintf(buf, sizeof buf, "%s", path);
	for (char *p = buf + 1; *p; p++) {
		if (*p != '/')
			continue;
		*p = '\0';
		mkdir(buf, 0777);
		*p = '/';
	}
	mkdir(buf, 0777);
}

void fetch_rm_rf(const char *path)
{
	/* The directory is opened once and read through that handle,
	 * never tested by name and then reopened: what is a directory
	 * here is what was opened, and O_NOFOLLOW keeps a link to one
	 * from being taken for the directory it names. */
	int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	if (fd < 0) {
		/* A file, a link to one, or a directory it may open nothing
		 * of: an empty directory still goes. */
		if (rmdir(path) != 0)
			unlink(path);
		return;
	}
	DIR *d = fdopendir(fd);
	if (!d) {
		close(fd);
		if (rmdir(path) != 0)
			unlink(path);
		return;
	}
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char child[4096];
		snprintf(child, sizeof child, "%s/%s", path, e->d_name);
		fetch_rm_rf(child);
	}
	closedir(d);
	rmdir(path);
}

bool fetch_isfile(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

bool fetch_isdir(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

char *fetch_read(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	size_t cap = 65536, at = 0;
	char  *p   = malloc(cap);
	if (!p) {
		fclose(f);
		return NULL;
	}
	for (;;) {
		if (at + 4096 + 1 > cap) {
			cap *= 2;
			char *q = realloc(p, cap);
			if (!q) {
				fclose(f);
				free(p);
				return NULL;
			}
			p = q;
		}
		const size_t got = fread(p + at, 1, 4096, f);
		at += got;
		if (got < 4096)
			break;
	}
	fclose(f);
	p[at] = '\0';
	if (n)
		*n = at;
	return p;
}

/* ---- SHA-256 ------------------------------------------------------------- */

static const uint32_t K256[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
	0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
	0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
	0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
	0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
	0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
	0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
	0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
	0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define ROTR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(uint32_t h[8], const unsigned char p[64])
{
	uint32_t w[64];
	for (int i = 0; i < 16; i++)
		w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 |
			   (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
	for (int i = 16; i < 64; i++) {
		const uint32_t s0 = ROTR(w[i - 15], 7) ^ ROTR(w[i - 15], 18) ^
							(w[i - 15] >> 3);
		const uint32_t s1 = ROTR(w[i - 2], 17) ^ ROTR(w[i - 2], 19) ^
							(w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
	uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
	for (int i = 0; i < 64; i++) {
		const uint32_t s1 = ROTR(e, 6) ^ ROTR(e, 11) ^ ROTR(e, 25);
		const uint32_t ch = (e & f) ^ (~e & g);
		const uint32_t t1 = hh + s1 + ch + K256[i] + w[i];
		const uint32_t s0 = ROTR(a, 2) ^ ROTR(a, 13) ^ ROTR(a, 22);
		const uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
		const uint32_t t2 = s0 + mj;
		hh = g;
		g  = f;
		f  = e;
		e  = d + t1;
		d  = c;
		c  = b;
		b  = a;
		a  = t1 + t2;
	}
	h[0] += a;
	h[1] += b;
	h[2] += c;
	h[3] += d;
	h[4] += e;
	h[5] += f;
	h[6] += g;
	h[7] += hh;
}

/* The message's end: the 0x80, zeros to the length field, and the length
 * in bits, over `fill` bytes waiting in buf. */
static void sha256_finish(uint32_t h[8], unsigned char *buf, size_t fill,
						  uint64_t total)
{
	buf[fill++] = 0x80;
	if (fill > 56) {
		while (fill < 64)
			buf[fill++] = 0;
		sha256_block(h, buf);
		fill = 0;
	}
	while (fill < 56)
		buf[fill++] = 0;
	const uint64_t bits = total * 8;
	for (int i = 7; i >= 0; i--)
		buf[fill++] = (unsigned char)(bits >> (i * 8));
	sha256_block(h, buf);
}

bool fetch_sha256(const char *path, char out[65])
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return false;
	uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
					  0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
	unsigned char buf[64];
	size_t        fill  = 0;
	uint64_t      total = 0;
	for (;;) {
		const size_t got = fread(buf + fill, 1, 64 - fill, f);
		fill += got;
		total += got;
		if (fill < 64) {
			if (feof(f))
				break;
			if (ferror(f)) {
				fclose(f);
				return false;
			}
			continue;
		}
		sha256_block(h, buf);
		fill = 0;
	}
	fclose(f);
	sha256_finish(h, buf, fill, total);
	for (int i = 0; i < 8; i++)
		snprintf(out + i * 8, 9, "%08x", h[i]);
	out[64] = '\0';
	return true;
}

/* ---- processes ----------------------------------------------------------- */

int fetch_run_in(const char *cwd, const char *const *argv)
{
	fflush(NULL);
	const pid_t pid = fork();
	if (pid < 0)
		return 127;
	if (pid == 0) {
		if (cwd && chdir(cwd) != 0)
			_exit(127);
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}
	int status = 0;
	if (waitpid(pid, &status, 0) < 0)
		return 127;
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	return 128 + WTERMSIG(status);
}

int fetch_run(const char *const *argv)
{
	return fetch_run_in(NULL, argv);
}

int fetch_capture_in(const char *cwd, const char *const *argv, char **out,
					 size_t *outn)
{
	int fds[2];
	if (pipe(fds) != 0)
		return 127;
	fflush(NULL);
	const pid_t pid = fork();
	if (pid < 0)
		return 127;
	if (pid == 0) {
		if (cwd && chdir(cwd) != 0)
			_exit(127);
		dup2(fds[1], 1);
		close(fds[0]);
		close(fds[1]);
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}
	close(fds[1]);
	size_t cap = 65536, at = 0;
	char  *p   = malloc(cap);
	if (!p)
		fail_oom();
	for (;;) {
		if (at + 4096 + 1 > cap) {
			cap *= 2;
			char *q = realloc(p, cap);
			if (!q)
				fail_oom();
			p = q;
		}
		const ssize_t got = read(fds[0], p + at, 4096);
		if (got <= 0)
			break;
		at += (size_t)got;
	}
	close(fds[0]);
	p[at] = '\0';
	*out  = p;
	*outn = at;
	int status = 0;
	waitpid(pid, &status, 0);
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	return 128 + WTERMSIG(status);
}

int fetch_capture(const char *const *argv, char **out, size_t *outn)
{
	return fetch_capture_in(NULL, argv, out, outn);
}

/* ---- the download -------------------------------------------------------- */

bool fetch_download(const char *url, const char *path)
{
	char part[4096];
	snprintf(part, sizeof part, "%s.part", path);
	unlink(part);
	/* curl first: it is the commonest, and -f is the check that a 404 is
	 * not saved as the file. A program that is not there at all (127)
	 * passes to the next. */
	/* Ended when it stalls and not when it is slow: the largest of these is
	 * 165 MB, and each try starts from nothing. */
	const char *const curl[] = { "curl",          "-fsSL",
								 "--connect-timeout", "60",
								 "--speed-limit", "1000",
								 "--speed-time",  "60",
								 "-o", part, url, NULL };
	const char *const wget[] = { "wget", "-q", "-O", part, url, NULL };
	const char *const fetch[] = { "fetch", "-o", part, url, NULL };
	const char *const *const cands[] = { curl, wget, fetch };
	for (size_t i = 0; i < sizeof cands / sizeof cands[0]; i++) {
		const int rc = fetch_run(cands[i]);
		if (rc == 127)
			continue;
		if (rc != 0)
			return false;
		return rename(part, path) == 0;
	}
	return false;
}

int fetch_lock(const char *dir)
{
	fetch_mkdir_p(dir);
	char path[4096 + 8];
	snprintf(path, sizeof path, "%s/.lock", dir);
	const int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0666);
	if (fd < 0)
		return -1;
	/* A record lock goes with its process however that ends, and what is
	 * started under it does not inherit it. */
	struct flock whole = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
	if (fcntl(fd, F_SETLK, &whole) == 0)
		return fd;
	if (errno == EACCES || errno == EAGAIN) {
		fprintf(stderr, "fetchlib: another build is fetching into %s; "
						"waiting for it\n", dir);
		fflush(stderr);
		int rc;
		do
			rc = fcntl(fd, F_SETLKW, &whole);
		while (rc != 0 && errno == EINTR);
		if (rc == 0)
			return fd;
	}
	close(fd);
	return -1;
}

/* ---- the tar stream ------------------------------------------------------ */

struct Tar {
	FILE   *f;
	pid_t   pid;
	bool    own_stream;
	uint64_t left;
	char   *longname;
	char   *longlink;
	char   *pax_path;
	char   *pax_link;
	char    name[4096];
	char    link[4096];
	char    type;
	unsigned mode;
	uint64_t size;
	bool     failed;
};

Tar *fetch_tar_open(const char *path, TarComp comp)
{
	Tar *t = calloc(1, sizeof *t);
	if (!t)
		fail_oom();
	if (comp == TAR_PLAIN) {
		t->f = fopen(path, "rb");
		if (!t->f) {
			free(t);
			return NULL;
		}
		t->pid = -1;
		return t;
	}
	const char *prog = comp == TAR_GZ    ? "gzip"
					   : comp == TAR_XZ  ? "xz"
										 : "zstd";
	const char *argv[] = { prog, "-dc", path, NULL };
	int fds[2];
	if (pipe(fds) != 0) {
		free(t);
		return NULL;
	}
	fflush(NULL);
	const pid_t p = fork();
	if (p < 0) {
		free(t);
		return NULL;
	}
	if (p == 0) {
		dup2(fds[1], 1);
		close(fds[0]);
		close(fds[1]);
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}
	close(fds[1]);
	t->f          = fdopen(fds[0], "rb");
	t->pid        = p;
	t->own_stream = true;
	if (!t->f) {
		free(t);
		return NULL;
	}
	return t;
}

Tar *fetch_tar_open_cmd(const char *const *argv)
{
	Tar *t = calloc(1, sizeof *t);
	if (!t)
		fail_oom();
	int fds[2];
	if (pipe(fds) != 0) {
		free(t);
		return NULL;
	}
	fflush(NULL);
	const pid_t p = fork();
	if (p < 0) {
		free(t);
		return NULL;
	}
	if (p == 0) {
		dup2(fds[1], 1);
		close(fds[0]);
		close(fds[1]);
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}
	close(fds[1]);
	t->f   = fdopen(fds[0], "rb");
	t->pid = p;
	if (!t->f) {
		free(t);
		return NULL;
	}
	return t;
}

static bool read_full(Tar *t, void *buf, size_t n)
{
	size_t got = 0;
	while (got < n) {
		const size_t r = fread((char *)buf + got, 1, n - got, t->f);
		if (r == 0) {
			t->failed = true;
			return false;
		}
		got += r;
	}
	return true;
}

static void skip_bytes(Tar *t, uint64_t n)
{
	char buf[4096];
	while (n > 0) {
		const size_t want = n < sizeof buf ? (size_t)n : sizeof buf;
		if (!read_full(t, buf, want))
			return;
		n -= want;
	}
}

static uint64_t to_uint(const char *field, size_t n)
{
	/* GNU's base-256 for values that do not fit the octal field. */
	if ((unsigned char)field[0] & 0x80) {
		uint64_t v = field[0] & 0x7f;
		for (size_t i = 1; i < n; i++)
			v = (v << 8) | (unsigned char)field[i];
		return v;
	}
	uint64_t v   = 0;
	int      any = 0;
	for (size_t i = 0; i < n; i++) {
		const char c = field[i];
		if (c == ' ' || c == '\0') {
			if (any)
				break;
			continue;
		}
		if (c < '0' || c > '7')
			break;
		v = v * 8 + (uint64_t)(c - '0');
		any = 1;
	}
	return v;
}

static char *dup_field(const char *f, size_t n)
{
	size_t l = 0;
	while (l < n && f[l])
		l++;
	char *s = malloc(l + 1);
	if (!s)
		fail_oom();
	memcpy(s, f, l);
	s[l] = '\0';
	return s;
}

/* The most a long name or a PAX record set may be. */
#define TAR_META_MAX ((uint64_t)1 << 20)

/* One PAX record set: "path=" and "linkpath=", and the rest passed over. */
static void pax_apply(Tar *t, const char *data, size_t n)
{
	size_t i = 0;
	while (i < n) {
		/* "<length> <key>=<value>\n", the length the whole record's, its
		 * own digits and the space counted. The digits are indexed apart
		 * from the number they make, and the key starts after the space. */
		size_t l = 0, d = 0;
		while (i + d < n && d < 18 && data[i + d] >= '0' &&
			   data[i + d] <= '9') {
			l = l * 10 + (size_t)(data[i + d] - '0');
			d++;
		}
		if (!d || i + d >= n || data[i + d] != ' ' || l <= d + 1 ||
			l > n - i)
			break;
		const char  *rec = data + i + d + 1;
		const size_t rl  = l - d - 1;
		const char  *eq  = memchr(rec, '=', rl);
		if (eq) {
			const size_t kl = (size_t)(eq - rec);
			const char  *val = eq + 1;
			const size_t vl  = rl - kl - 1;
			size_t       vlen = vl;
			if (vlen && val[vlen - 1] == '\n')
				vlen--;
			if (kl == 4 && !strncmp(rec, "path", 4)) {
				free(t->pax_path);
				t->pax_path = malloc(vlen + 1);
				if (!t->pax_path)
					fail_oom();
				memcpy(t->pax_path, val, vlen);
				t->pax_path[vlen] = '\0';
			} else if (kl == 8 && !strncmp(rec, "linkpath", 8)) {
				free(t->pax_link);
				t->pax_link = malloc(vlen + 1);
				if (!t->pax_link)
					fail_oom();
				memcpy(t->pax_link, val, vlen);
				t->pax_link[vlen] = '\0';
			}
		}
		i += l;
	}
}

bool fetch_tar_next(Tar *t)
{
	if (t->failed)
		return false;
	/* Past the member's data and the archive's padding to it: the pad is
	 * the size's, whether or not the caller read any of the data. */
	if (t->left > 0)
		skip_bytes(t, t->left);
	const uint64_t tail = (512 - (t->size % 512)) % 512;
	if (tail)
		skip_bytes(t, tail);
	t->left = 0;
	t->size = 0;
	for (;;) {
		unsigned char h[512];
		const size_t  got = fread(h, 1, 512, t->f);
		if (got == 0)
			return false;
		if (got < 512) {
			t->failed = true;
			return false;
		}
		bool zero = true;
		for (int i = 0; i < 512; i++)
			if (h[i]) {
				zero = false;
				break;
			}
		if (zero)
			return false;
		const char type = (char)h[156];
		if (type == 'L' || type == 'K') {
			const uint64_t sz = to_uint((const char *)h + 124, 12);
			/* A name's or a record set's size, bounded before it is
			 * allocated by: one that wraps the + 1 would be read into
			 * nothing. */
			if (sz > TAR_META_MAX) {
				t->failed = true;
				return false;
			}
			char          *data = malloc((size_t)sz + 1);
			if (!data)
				fail_oom();
			if (!read_full(t, data, (size_t)sz)) {
				free(data);
				return false;
			}
			data[sz] = '\0';
			const uint64_t pad = (512 - (sz % 512)) % 512;
			skip_bytes(t, pad);
			if (type == 'L') {
				free(t->longname);
				t->longname = data;
			} else {
				free(t->longlink);
				t->longlink = data;
			}
			continue;
		}
		if (type == 'x') {
			const uint64_t sz = to_uint((const char *)h + 124, 12);
			/* A name's or a record set's size, bounded before it is
			 * allocated by: one that wraps the + 1 would be read into
			 * nothing. */
			if (sz > TAR_META_MAX) {
				t->failed = true;
				return false;
			}
			char          *data = malloc((size_t)sz + 1);
			if (!data)
				fail_oom();
			if (!read_full(t, data, (size_t)sz)) {
				free(data);
				return false;
			}
			pax_apply(t, data, (size_t)sz);
			free(data);
			const uint64_t pad = (512 - (sz % 512)) % 512;
			skip_bytes(t, pad);
			continue;
		}
		if (type == 'g') {
			const uint64_t sz = to_uint((const char *)h + 124, 12);
			skip_bytes(t, sz);
			const uint64_t pad = (512 - (sz % 512)) % 512;
			skip_bytes(t, pad);
			continue;
		}
		const char *nm = (const char *)h;
		char       *name = dup_field(nm, 100);
		const char *prefix = (const char *)h + 345;
		if (!strncmp((const char *)h + 257, "ustar", 5) && prefix[0]) {
			char *pn = dup_field(prefix, 155);
			char *joined = malloc(strlen(pn) + strlen(name) + 2);
			if (!joined)
				fail_oom();
			sprintf(joined, "%s/%s", pn, name);
			free(name);
			name = joined;
			free(pn);
		}
		if (t->longname) {
			free(name);
			name         = t->longname;
			t->longname = NULL;
		} else if (t->pax_path) {
			free(name);
			name         = t->pax_path;
			t->pax_path = NULL;
		}
		char *link = dup_field((const char *)h + 157, 100);
		if (t->longlink) {
			free(link);
			link         = t->longlink;
			t->longlink = NULL;
		} else if (t->pax_link) {
			free(link);
			link         = t->pax_link;
			t->pax_link = NULL;
		}
		snprintf(t->name, sizeof t->name, "%s", name);
		snprintf(t->link, sizeof t->link, "%s", link);
		free(name);
		free(link);
		t->type = type;
		t->mode = (unsigned)to_uint((const char *)h + 100, 8) & 07777;
		t->size = to_uint((const char *)h + 124, 12);
		t->left = t->size;
		return true;
	}
}

const char *fetch_tar_name(const Tar *t)
{
	return t->name;
}

const char *fetch_tar_link(const Tar *t)
{
	return t->link;
}

char fetch_tar_type(const Tar *t)
{
	return t->type;
}

/* The permissions alone: an archive is data, and sets no program it brings
 * to run as its owner. */
unsigned fetch_tar_mode(const Tar *t)
{
	return t->mode & 0777;
}

uint64_t fetch_tar_size(const Tar *t)
{
	return t->size;
}

bool fetch_tar_isreg(const Tar *t)
{
	return t->type == '0' || t->type == '\0' || t->type == '7';
}

bool fetch_tar_isdir(const Tar *t)
{
	return t->type == '5';
}

bool fetch_tar_issym(const Tar *t)
{
	return t->type == '2';
}

bool fetch_tar_islnk(const Tar *t)
{
	return t->type == '1';
}

size_t fetch_tar_read(Tar *t, void *buf, size_t n)
{
	if (t->left == 0)
		return 0;
	const size_t want = n < t->left ? n : (size_t)t->left;
	if (!read_full(t, buf, want))
		return 0;
	t->left -= want;
	return want;
}

bool fetch_tar_to_file(Tar *t, FILE *f)
{
	char buf[65536];
	for (;;) {
		const size_t got = fetch_tar_read(t, buf, sizeof buf);
		if (got == 0)
			break;
		if (fwrite(buf, 1, got, f) != got)
			return false;
	}
	return t->left == 0;
}

bool fetch_tar_close(Tar *t)
{
	bool ok = !t->failed;
	/* What is left of the stream, so the program behind the pipe ends of
	 * its own accord and not with SIGPIPE: its status is the archive's
	 * own check. */
	if (t->f) {
		char buf[65536];
		while (fread(buf, 1, sizeof buf, t->f) > 0) {
			/* discarded */
		}
		fclose(t->f);
		t->f = NULL;
	}
	if (t->pid > 0) {
		int status = 0;
		if (waitpid(t->pid, &status, 0) < 0 ||
			!WIFEXITED(status) || WEXITSTATUS(status) != 0)
			ok = false;
	}
	free(t->longname);
	free(t->longlink);
	free(t->pax_path);
	free(t->pax_link);
	free(t);
	return ok;
}

/* ---- the paths ----------------------------------------------------------- */

/* The components of `path` resolved lexically, '.' dropped and '..'
 * popped, a leading '/' kept: malloc'ed, or NULL when it climbs above the
 * start. */
static char *normalise(const char *path)
{
	size_t cap = strlen(path) + 2;
	char  *out = malloc(cap);
	size_t at  = 0;
	if (!out)
		fail_oom();
	if (path[0] == '/')
		out[at++] = '/';
	const char *p = path;
	while (*p) {
		while (*p == '/')
			p++;
		const char *e = p;
		while (*e && *e != '/')
			e++;
		const size_t l = (size_t)(e - p);
		if (l == 0) {
			break;
		} else if (l == 1 && p[0] == '.') {
			/* nothing */
		} else if (l == 2 && p[0] == '.' && p[1] == '.') {
			if (at <= 1) {
				free(out);
				return NULL;
			}
			while (at > 1 && out[at - 1] != '/')
				at--;
			if (at > 1)
				at--;
		} else {
			if (at > 0 && out[at - 1] != '/')
				out[at++] = '/';
			memcpy(out + at, p, l);
			at += l;
		}
		p = e;
	}
	if (at == 0)
		out[at++] = '.';
	out[at] = '\0';
	return out;
}

static char *dest_common(const char *root, const char *name,
						 bool strip_dots, bool *ok)
{
	*ok = false;
	/* With strip_dots every leading '.' and '/' off; without, a leading
	 * '/' alone, as tar's own extractor has it. */
	const char *p = name;
	while (*p == '/' || (strip_dots && *p == '.'))
		p++;
	char joined[4096];
	snprintf(joined, sizeof joined, "%s/%s", root, p);
	char *clean = normalise(joined);
	if (!clean)
		return NULL;
	char *rootc = normalise(root);
	if (!rootc) {
		free(clean);
		return NULL;
	}
	const size_t rl = strlen(rootc);
	const bool   under = !strncmp(clean, rootc, rl) &&
						 (clean[rl] == '\0' || clean[rl] == '/');
	free(rootc);
	if (!under) {
		free(clean);
		return NULL;
	}
	/* The existing prefix resolved, as realpath would: a link placed
	 * earlier must not take a later member outside by surprise. A path that is
	 * not there yet is asked of the nearest directory above it that is. Of
	 * the path handed back and not of the member's own spelling: resolved
	 * as written, `missing/../link/file` stops at `missing`, and link/file
	 * is then written wherever the link goes. */
	char real[4096], part[4096];
	snprintf(part, sizeof part, "%s", clean);
	bool found = realpath(part, real) != NULL;
	while (!found) {
		char *slash = strrchr(part, '/');
		if (!slash || slash == part || strlen(part) <= rl)
			break;
		*slash = '\0';
		found  = realpath(part, real) != NULL;
	}
	if (found) {
		char  cwd[4096];
		char *rroot = realpath(root, cwd);
		if (rroot && (strncmp(real, rroot, strlen(rroot)) != 0 ||
					  (real[strlen(rroot)] != '\0' &&
					   real[strlen(rroot)] != '/'))) {
			free(clean);
			return NULL;
		}
	}
	*ok = true;
	return clean;
}

char *fetch_dest(const char *root, const char *name, bool *ok)
{
	return dest_common(root, name, true, ok);
}

char *fetch_dest_raw(const char *root, const char *name, bool *ok)
{
	return dest_common(root, name, false, ok);
}

char *fetch_relpath(const char *base, const char *path)
{
	char       *b  = normalise(base);
	char       *a  = normalise(path);
	const char *sa = a ? a : "";
	const char *sb = b ? b : "";
	/* The shared components off. */
	while (*sa && *sb) {
		const char  *ea = strchr(sa, '/');
		const char  *eb = strchr(sb, '/');
		const size_t la = ea ? (size_t)(ea - sa) : strlen(sa);
		const size_t lb = eb ? (size_t)(eb - sb) : strlen(sb);
		if (la != lb || strncmp(sa, sb, la))
			break;
		sa = ea ? ea + 1 : sa + la;
		sb = eb ? eb + 1 : sb + lb;
	}
	/* One "../" for each component of b left, then the rest of a. */
	const size_t bl  = strlen(sb);
	char        *out = malloc(3 * (bl / 2 + 1) + strlen(sa) + 3);
	if (!out)
		fail_oom();
	size_t at = 0;
	for (const char *q = sb; *q;) {
		const char *e = strchr(q, '/');
		memcpy(out + at, "../", 3);
		at += 3;
		q = e ? e + 1 : q + strlen(q);
	}
	snprintf(out + at, strlen(sa) + 1, "%s", sa);
	free(a);
	free(b);
	if (!*out) {
		free(out);
		return strdup(".");
	}
	return out;
}

/* ---- files and trees ----------------------------------------------------- */

static bool copy_meta(const char *dst, const struct stat *st)
{
	chmod(dst, st->st_mode & 07777);
	/* Darwin names a timestamp for its spec struct. */
#if defined(__APPLE__)
	struct timespec ts[2] = { st->st_atimespec, st->st_mtimespec };
#else
	struct timespec ts[2] = { st->st_atim, st->st_mtim };
#endif
	utimensat(AT_FDCWD, dst, ts, 0);
	return true;
}

bool fetch_copy(const char *src, const char *dst)
{
	FILE *in = fopen(src, "rb");
	if (!in)
		return false;
	FILE *out = fopen(dst, "wb");
	if (!out) {
		fclose(in);
		return false;
	}
	char buf[65536];
	bool ok = true;
	for (;;) {
		const size_t got = fread(buf, 1, sizeof buf, in);
		if (got > 0 && fwrite(buf, 1, got, out) != got) {
			ok = false;
			break;
		}
		if (got < sizeof buf) {
			if (ferror(in))
				ok = false;
			break;
		}
	}
	fclose(in);
	if (fclose(out) != 0)
		ok = false;
	struct stat st;
	if (ok && stat(src, &st) == 0)
		copy_meta(dst, &st);
	return ok;
}

bool fetch_copytree(const char *src, const char *dst)
{
	struct stat st;
	if (lstat(src, &st) != 0)
		return false;
	if (S_ISLNK(st.st_mode)) {
		char target[4096];
		const ssize_t l = readlink(src, target, sizeof target - 1);
		if (l < 0)
			return false;
		target[l] = '\0';
		return symlink(target, dst) == 0;
	}
	if (S_ISDIR(st.st_mode)) {
		if (mkdir(dst, 0777) != 0 && errno != EEXIST)
			return false;
		DIR *d = opendir(src);
		if (!d)
			return false;
		bool ok = true;
		struct dirent *e;
		while ((e = readdir(d)) != NULL) {
			if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
				continue;
			char a[4096], b[4096];
			snprintf(a, sizeof a, "%s/%s", src, e->d_name);
			snprintf(b, sizeof b, "%s/%s", dst, e->d_name);
			if (!fetch_copytree(a, b)) {
				ok = false;
				break;
			}
		}
		closedir(d);
		if (ok)
			copy_meta(dst, &st);
		return ok;
	}
	return fetch_copy(src, dst);
}

#endif /* !_WIN32 */
