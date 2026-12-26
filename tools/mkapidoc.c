/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The API reference, made from the public headers (HEADERS) and nothing
 * else, so that what it says is what the header says.
 *
 *     <dir>/mkapidoc           -> build/api/index.html
 *     <dir>/mkapidoc --quiet   -> and one line where all is well, or what
 *                                   is wrong
 *     <dir>/mkapidoc --check   -> completeness alone
 *     <dir>/mkapidoc --out DIR -> DIR/index.html in build/api's place
 *
 * <dir> being build/<group>/<tree>/<variant>, any host tree's.
 *
 * The header's own comments are the text: a section comment ("---- name
 * ----") opens a section, a comment directly above a declaration documents
 * it, and the [main] / [any] / [overlay] / [render] tag beside a prototype
 * is its thread. The .c files in examples/ are the examples, and .m for Metal;
 * each names the functions it shows in its first comment ("Shows:
 * fnl_poll_event ...").
 *
 * --quiet is what build.sh runs after every build, and it fails on what
 * --check fails on: every FNL_API function has a comment -- its own, the text
 * beside it, or the one above it where parse_header() says that is its -- and
 * a thread tag of its own, and every one is called somewhere a build compiles
 * -- an example, a snippet, or a tool that drives the library -- so none is
 * documented and never exercised. A name in a comment is not a call.
 */
#include <dirent.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define ROOT_MAX 4096
static char root[ROOT_MAX];

#define HEADER_N 4
#define SECTION_MAX 64
#define ITEM_MAX 128
#define COMMENT_MAX 8192
#define DECL_MAX 4096
#define SHOWS_MAX 48

static const char *const HEADERS[HEADER_N] = {
	"include/fenestal/fenestal.h",
	"include/fenestal/fnl_vulkan.h",
	"include/fenestal/fnl_d3d12.h",
	"include/fenestal/fnl_metal.h",
};

static void root_of(const char *argv0)
{
	char self[4096];
	if (!realpath(argv0, self))
		snprintf(self, sizeof self, "%s", argv0);
	char *slash = strrchr(self, '/');
	if (slash)
		*slash = '\0';
	else
		snprintf(self, sizeof self, ".");
	/* The tree is the first directory above the executable that holds the
	 * public header. A build tree's build/<group>/<tree>/<variant> is four
	 * levels up and CI's build/host one, so the header settles it and not
	 * a count of the cuts. */
	for (;;) {
		char probe[ROOT_MAX + 600];
		snprintf(probe, sizeof probe, "%s/%s", self, HEADERS[0]);
		FILE *f = fopen(probe, "rb");
		if (f) {
			fclose(f);
			break;
		}
		slash = strrchr(self, '/');
		if (!slash || slash == self)
			break;
		*slash = '\0';
	}
	snprintf(root, sizeof root, "%s", self);
}

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
static void die(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "mkapidoc: ");
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	exit(1);
}

/* strdup() that dies rather than hand back NULL. */
static char *xstrdup(const char *s)
{
	const size_t n = strlen(s) + 1;
	char        *p = malloc(n);
	if (!p)
		die("out of memory\n");
	memcpy(p, s, n);
	return p;
}

static char *xread(const char *rel)
{
	char path[ROOT_MAX + 600];
	snprintf(path, sizeof path, "%s/%s", root, rel);
	FILE *f = fopen(path, "rb");
	if (!f)
		die("%s: cannot read it\n", rel);
	size_t cap = 65536, n = 0;
	char  *p   = malloc(cap);
	if (!p)
		die("out of memory\n");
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
	return p;
}

/* ---- strings ------------------------------------------------------------- */

typedef struct {
	char  *p;
	size_t n, cap;
} Buf;

static void buf_add(Buf *b, const char *s, size_t n)
{
	/* No storage is a buffer to grow whatever its count says: -fanalyzer
	 * does not tie `cap` to `p`. */
	if (!b->p || b->n + n + 1 > b->cap) {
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

static void buf_addn(Buf *b, const char *s, size_t n)
{
	buf_add(b, s, n);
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

/* White space, newlines included. */
static bool ws(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' ||
		   c == '\f';
}

static bool blank_between(const char *text, size_t from, size_t to)
{
	for (size_t i = from; i < to; i++)
		if (!ws(text[i]))
			return false;
	return true;
}

/* ---- comments ------------------------------------------------------------ */

typedef struct {
	size_t a, b;
	char  *body;
} Comment;

static Comment g_comments[COMMENT_MAX];
static int     g_ncomments;

/* Every block comment, its body without the delimiters, each line's
 * leading space-star-one space out, trimmed. The scan before's are freed. */
static void comments_scan(const char *text)
{
	for (int i = 0; i < g_ncomments; i++)
		free(g_comments[i].body);
	g_ncomments = 0;
	const char *p = text;
	for (;;) {
		const char *a = strstr(p, "/*");
		if (!a)
			break;
		/* A limit met is refused, here as for a section's items: a
		 * comment left uncounted is not blanked for the declaration scan
		 * either, and the page would be wrong with nothing said. */
		if (g_ncomments == COMMENT_MAX)
			die("a header of more than %d comments\n", COMMENT_MAX);
		const char *b = strstr(a + 2, "*/");
		if (!b)
			break;
		Buf body = { 0 };
		size_t i = (size_t)(a - text) + 2;
		const size_t end = (size_t)(b - text);
		bool more = false;
		while (i <= end) {
			size_t ls = i;
			while (i < end && text[i] != '\n')
				i++;
			const size_t ll = i - ls;
			const char  *ln = text + ls;
			size_t       k  = 0;
			while (k < ll && ws(ln[k]))
				k++;
			if (k < ll && ln[k] == '*') {
				k++;
				if (k < ll && ln[k] == ' ')
					k++;
			}
			if (more)
				buf_addc(&body, '\n');
			buf_add(&body, ln + k, ll - k);
			more = true;
			if (i < end) {
				i++;
			} else {
				break;
			}
		}
		char  *s = body.p ? body.p : (char *)"";
		size_t l = strlen(s);
		while (l && ws(s[l - 1]))
			s[--l] = '\0';
		while (*s && ws(*s))
			s++;
		g_comments[g_ncomments].a    = (size_t)(a - text);
		g_comments[g_ncomments].b    = (size_t)(b - text) + 2;
		g_comments[g_ncomments].body = xstrdup(s);
		g_ncomments++;
		free(body.p);
		p = b + 2;
	}
}

/* ---- declarations -------------------------------------------------------- */

typedef struct {
	size_t start, end;
	char   name[96];
	int    fn;
} Decl;

static Decl g_decls[DECL_MAX];

/* `\s*(\w+)\s*;$` read backwards at the slice's end. */
static bool last_word_semi(const char *s, size_t n, char *out, size_t on)
{
	if (!n || s[n - 1] != ';')
		return false;
	size_t i = n - 1;
	while (i && ws(s[i - 1]))
		i--;
	const size_t e = i;
	while (i && word_char(s[i - 1]))
		i--;
	if (i == e)
		return false;
	snprintf(out, on, "%.*s", (int)(e - i), s + i);
	return true;
}

/* `\(\s*\*\s*(\w+)\s*\)`: the first one, within the slice. */
static bool fn_pointer(const char *s, size_t n, char *out, size_t on)
{
	const char *end = s + n;
	for (const char *p = s; p < end; p++) {
		if (*p != '(')
			continue;
		const char *q = p + 1;
		while (q < end && ws(*q))
			q++;
		if (q >= end || *q != '*')
			continue;
		q++;
		while (q < end && ws(*q))
			q++;
		const char *w = q;
		while (q < end && word_char(*q))
			q++;
		if (q == w)
			continue;
		const char *e = q;
		while (q < end && ws(*q))
			q++;
		if (q < end && *q == ')') {
			snprintf(out, on, "%.*s", (int)(e - w), w);
			return true;
		}
	}
	return false;
}

static void declarations_scan(const char *blank, size_t n, int *nd)
{
	*nd = 0;
	for (size_t i = 0; i < n;) {
		if (*nd == DECL_MAX)
			die("a header of more than %d declarations\n", DECL_MAX);
		if (i != 0 && blank[i - 1] != '\n') {
			i++;
			continue;
		}
		if (!strncmp(blank + i, "FNL_API", 7) &&
			!(i + 7 < n && word_char(blank[i + 7]))) {
			const char *semi = strchr(blank + i, ';');
			if (!semi)
				break;
			const size_t end = (size_t)(semi - blank) + 1;
			char name[96] = "";
			for (const char *p = blank + i; p < semi; p++) {
				if (strncmp(p, "fnl_", 4))
					continue;
				size_t k = 0;
				while (p[k] && word_char(p[k]))
					k++;
				const char *q = p + k;
				while (*q && ws(*q))
					q++;
				if (*q == '(' && k < 95) {
					snprintf(name, sizeof name, "%.*s", (int)k, p);
					break;
				}
			}
			if (!name[0])
				die("could not read the function at %zu\n", i);
			Decl *d = &g_decls[(*nd)++];
			snprintf(d->name, sizeof d->name, "%s", name);
			d->fn    = 1;
			d->start = i;
			d->end   = end;
			i        = i + 7;
			continue;
		}
		if (!strncmp(blank + i, "typedef", 7) &&
			!(i + 7 < n && word_char(blank[i + 7]))) {
			const char *brace = strchr(blank + i, '{');
			const char *semi  = strchr(blank + i, ';');
			char        name[96] = "";
			size_t      end      = 0;
			if (brace && semi && brace < semi) {
				int         depth = 0;
				const char *j     = brace;
				while (*j) {
					if (*j == '{')
						depth++;
					else if (*j == '}')
						depth--;
					if (!depth)
						break;
					j++;
				}
				const char *s2 = strchr(j, ';');
				if (!s2)
					break;
				end = (size_t)(s2 - blank) + 1;
				/* \}\s*(\w+)\s*;$ at the end of the slice. */
				size_t k = (size_t)(s2 - blank);
				size_t e = k;
				while (e > 0 && ws(blank[e - 1]))
					e--;
				size_t w = e;
				while (w > 0 && word_char(blank[w - 1]))
					w--;
				size_t bq = w;
				while (bq > 0 && ws(blank[bq - 1]))
					bq--;
				if (w == e || bq == 0 || blank[bq - 1] != '}')
					die("could not read the typedef at %zu\n", i);
				snprintf(name, sizeof name, "%.*s", (int)(e - w),
						 blank + w);
			} else {
				if (!semi)
					break;
				end = (size_t)(semi - blank) + 1;
				if (!fn_pointer(blank + i, end - i, name, sizeof name) &&
					!last_word_semi(blank + i, end - i, name,
									sizeof name))
					die("could not read the declaration at %zu\n", i);
			}
			Decl *d = &g_decls[(*nd)++];
			snprintf(d->name, sizeof d->name, "%s", name);
			d->fn    = 0;
			d->start = i;
			d->end   = end;
			i        = i + 7;
			continue;
		}
		i++;
	}
}

/* ---- sections ------------------------------------------------------------ */

typedef struct {
	char  name[96];
	int   fn;
	char *sig;
	char *doc;
	char *tail;
	bool  shared;
	char  thread[16];
} Item;

typedef struct {
	char  title[512];
	char *prose;
	Item  items[ITEM_MAX];
	int   n;
} Section;

static Section g_flat[HEADER_N * SECTION_MAX];

typedef struct {
	const char *title;
	size_t      tlen;
	const char *prose;
} SectionMatch;

/* `\s*-{2,}\s*(.+?)\s*-{2,}\s*\n?(.*)`, matched at the start of a comment's
 * body: the title is the shortest one that lets a second dash run close it,
 * and the prose is what follows it. */
static bool section_match(const char *body, SectionMatch *m)
{
	const char *p = body;
	while (*p && ws(*p))
		p++;
	const size_t totale = strspn(p, "-");
	for (size_t d = totale; d >= 2; d--) {
		const char *rest = p + d;
		while (*rest && ws(*rest))
			rest++;
		if (!*rest)
			continue;
		for (size_t j = 1; rest[j - 1]; j++) {
			const char *q = rest + j;
			while (*q && ws(*q))
				q++;
			if (q[0] == '-' && q[1] == '-') {
				m->title = rest;
				m->tlen  = j;
				while (*q == '-')
					q++;
				while (*q && ws(*q))
					q++;
				m->prose = q;
				return true;
			}
		}
	}
	return false;
}

/* `\[(main|any|overlay|render)\]|\bon_record\b`: the leftmost, into `out`.
 * [render] is a device callback's -- on_gpu_created as well as on_record. */
static void thread_of(const char *s, char *out)
{
	out[0] = '\0';
	for (size_t i = 0; s[i]; i++) {
		if (!strncmp(s + i, "[main]", 6)) {
			snprintf(out, 16, "main");
			return;
		}
		if (!strncmp(s + i, "[any]", 5)) {
			snprintf(out, 16, "any");
			return;
		}
		if (!strncmp(s + i, "[overlay]", 9)) {
			snprintf(out, 16, "overlay");
			return;
		}
		if (!strncmp(s + i, "[render]", 8)) {
			snprintf(out, 16, "render");
			return;
		}
		if (!strncmp(s + i, "on_record", 9) &&
			(i == 0 || !word_char(s[i - 1])) && !word_char(s[i + 9])) {
			snprintf(out, 16, "on_record");
			return;
		}
	}
}

/* A tail less the thread it names, which the heading shows: what is left is
 * the function's text, and often nothing is. */
static void tail_text(char *s)
{
	static const char *const TAGS[] = { "[main]", "[any]", "[overlay]",
										"[render]" };
	for (size_t i = 0; i < sizeof TAGS / sizeof TAGS[0]; i++) {
		char *at = strstr(s, TAGS[i]);
		if (at) {
			const char *past = at + strlen(TAGS[i]);
			memmove(at, past, strlen(past) + 1);
		}
	}
	size_t a = 0, n = strlen(s);
	while (a < n && ws(s[a]))
		a++;
	while (n > a && ws(s[n - 1]))
		n--;
	memmove(s, s + a, n - a);
	s[n - a] = '\0';
	if (!strcmp(s, "on_record"))
		s[0] = '\0';
}

/* One header into `out`: its sections, filtered, and how many. */
static int parse_header(const char *rel, Section *out)
{
	char *text = xread(rel);
	comments_scan(text);
	/* The blanked copy, the declaration scan needs no comments. */
	const size_t n   = strlen(text);
	char        *blk = malloc(n + 1);
	if (!blk)
		die("out of memory\n");
	memcpy(blk, text, n + 1);
	for (int i = 0; i < g_ncomments; i++)
		for (size_t k = g_comments[i].a; k < g_comments[i].b; k++)
			if (blk[k] != '\n')
				blk[k] = ' ';
	int ndecls = 0;
	declarations_scan(blk, n, &ndecls);
	free(blk);

	/* The events: comments and declarations, by where they start. */
	typedef struct {
		size_t at;
		int    kind; /* 0 comment, 1 declaration */
		int    idx;
	} Ev;
	static Ev ev[COMMENT_MAX + DECL_MAX];
	int       nev = 0;
	for (int i = 0; i < g_ncomments; i++) {
		ev[nev].at   = g_comments[i].a;
		ev[nev].kind = 0;
		ev[nev].idx  = i;
		nev++;
	}
	for (int i = 0; i < ndecls; i++) {
		ev[nev].at   = g_decls[i].start;
		ev[nev].kind = 1;
		ev[nev].idx  = i;
		nev++;
	}
	for (int i = 1; i < nev; i++) {
		Ev  tmp = ev[i];
		int j   = i - 1;
		while (j >= 0 && ev[j].at > tmp.at) {
			ev[j + 1] = ev[j];
			j--;
		}
		ev[j + 1] = tmp;
	}

	int ns = 0;
	/* The end of the line the last declaration ended on: a comment that
	 * starts before it is that declaration's own tail. */
	size_t last_end = 0;
	{
		/* The first section is named for the file. */
		const char *base = strrchr(rel, '/');
		base             = base ? base + 1 : rel;
		snprintf(out[0].title, sizeof out[0].title, "%s", base);
		out[0].prose = xstrdup("");
		out[0].n     = 0;
		ns           = 1;
	}
	for (int e = 0; e < nev; e++) {
		if (ev[e].kind == 0) {
			SectionMatch m;
			if (section_match(g_comments[ev[e].idx].body, &m)) {
				if (ns >= SECTION_MAX)
					die("%s: more than %d sections\n", rel,
						SECTION_MAX);
				snprintf(out[ns].title, sizeof out[ns].title, "%.*s",
						 (int)m.tlen, m.title);
				out[ns].prose = xstrdup(m.prose);
				out[ns].n     = 0;
				ns++;
			}
			continue;
		}
		const Decl *d = &g_decls[ev[e].idx];
		if (out[ns - 1].n >= ITEM_MAX)
			die("%s: a section of more than %d items\n", rel,
				ITEM_MAX);
		/* Directly above: the last comment with nothing but white space
		 * between, and not a section heading. */
		const char *doc = "";
		for (int i = 0; i < g_ncomments; i++) {
			SectionMatch m;
			if (g_comments[i].b <= d->start &&
				g_comments[i].a >= last_end &&
				blank_between(text, g_comments[i].b, d->start) &&
				!section_match(g_comments[i].body, &m))
				doc = g_comments[i].body;
		}
		/* The comments on the declaration's last line. */
		const char  *nl       = strchr(text + d->end, '\n');
		const size_t line_end = nl ? (size_t)(nl - text) : n;
		Buf          tail     = { 0 };
		for (int i = 0; i < g_ncomments; i++) {
			if (g_comments[i].a >= d->end &&
				g_comments[i].a < line_end) {
				if (tail.n)
					buf_addc(&tail, ' ');
				buf_adds(&tail, g_comments[i].body);
			}
		}
		Item *it = &out[ns - 1].items[out[ns - 1].n];
		snprintf(it->name, sizeof it->name, "%s", d->name);
		it->fn = d->fn;
		size_t sa = d->start, sb = d->end;
		while (sa < sb && ws(text[sa]))
			sa++;
		while (sb > sa && ws(text[sb - 1]))
			sb--;
		it->sig = malloc(sb - sa + 1);
		if (!it->sig)
			die("out of memory\n");
		memcpy(it->sig, text + sa, sb - sa);
		it->sig[sb - sa] = '\0';
		it->doc          = strdup(doc);
		it->tail         = tail.p ? tail.p : strdup("");
		if (!it->doc || !it->tail)
			die("out of memory\n");
		/* One with no comment of its own is described by the text above it
		 * where that is plainly its: its section's first, one that follows
		 * the type it fills, one on the line under another declaration.
		 * Past a blank line it is described by nothing. */
		const int at = out[ns - 1].n;
		it->shared   = d->fn && !it->doc[0] &&
					 (!at || !out[ns - 1].items[at - 1].fn ||
					  d->start == last_end + 1);
		/* Its own thread always, in its tail or its text: never another's. */
		it->thread[0] = '\0';
		if (d->fn) {
			thread_of(it->tail, it->thread);
			if (!it->thread[0])
				thread_of(it->doc, it->thread);
		}
		tail_text(it->tail);
		out[ns - 1].n++;
		last_end = line_end;
	}
	free(text);
	/* The kept sections: those with items or prose. */
	int w = 0;
	for (int i = 0; i < ns; i++) {
		/* ws()'s set, by strspn(): a byte loop to the nul reads, to
		 * -fanalyzer, past a copy of "" it cannot see the bytes of. */
		const char *prose = out[i].prose;
		const bool  keep =
			out[i].n > 0 || prose[strspn(prose, " \t\n\r\v\f")] != '\0';
		if (!keep) {
			free(out[i].prose);
			out[i].prose = NULL;
			continue;
		}
		if (w != i)
			out[w] = out[i];
		w++;
	}
	return w;
}

/* ---- examples ------------------------------------------------------------ */

typedef struct {
	char  file[256];
	char *src;
	char  title[512];
	char  shows[SHOWS_MAX][96];
	int   nshows;
} Snippet;

/* `SPDX-[\w-]+:|Copyright \(c\)|Written in \d{4} by`, at the line's
 * start. */
static bool licence_line(const char *ln)
{
	if (!strncmp(ln, "SPDX-", 5)) {
		const char *p = ln + 5;
		while (word_char(*p) || *p == '-')
			p++;
		if (*p == ':')
			return true;
	}
	if (!strncmp(ln, "Copyright (c)", 13))
		return true;
	if (!strncmp(ln, "Written in ", 11)) {
		const char *p = ln + 11;
		int         d = 0;
		while (d < 4 && p[d] >= '0' && p[d] <= '9')
			d++;
		if (d == 4 && !strncmp(p + 4, " by", 3))
			return true;
	}
	return false;
}

static int name_cmp(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static int snippets(Snippet *out, int max)
{
	char dir[ROOT_MAX + 600];
	snprintf(dir, sizeof dir, "%s/examples", root);
	DIR *d = opendir(dir);
	if (!d)
		return 0;
	static char   *names[512];
	int            nn = 0;
	struct dirent *e;
	while ((e = readdir(d)) != NULL && nn < 512) {
		const size_t l = strlen(e->d_name);
		if (l > 2 && (!strcmp(e->d_name + l - 2, ".c") ||
					  !strcmp(e->d_name + l - 2, ".m")))
			names[nn++] = strdup(e->d_name);
	}
	closedir(d);
	qsort(names, (size_t)nn, sizeof names[0], name_cmp);
	int n = 0;
	for (int i = 0; i < nn && n < max; i++) {
		char rel[600];
		snprintf(rel, sizeof rel, "examples/%s", names[i]);
		Snippet *s = &out[n];
		memset(s, 0, sizeof *s);
		snprintf(s->file, sizeof s->file, "%s", names[i]);
		s->src = xread(rel);
		free(names[i]);
		/* The Shows: list wraps over lines of its own, so it runs to a
		 * blank comment line or the comment's end. */
		const char *sh = strstr(s->src, "Shows:");
		if (sh) {
			const char *p = sh + 6, *stop = NULL;
			for (const char *q = p; *q && !stop; q++) {
				if (q[0] == '*' && q[1] == '/') {
					stop = q;
					break;
				}
				if (q[0] != '\n')
					continue;
				const char *r = q + 1;
				while (*r == ' ' || *r == '\t')
					r++;
				if (*r == '*')
					r++;
				while (*r == ' ' || *r == '\t')
					r++;
				if (*r == '\n')
					stop = q;
			}
			if (!stop)
				die("%s: the Shows: list is not read\n", s->file);
			const char *q = p;
			while (q < stop) {
				if (!strncmp(q, "fnl_", 4) &&
					(q == p || !word_char(q[-1]))) {
					if (s->nshows == SHOWS_MAX)
						die("%s: a Shows: list of more than %d names\n",
							s->file, SHOWS_MAX);
					size_t k = 0;
					while (word_char(q[k]))
						k++;
					snprintf(s->shows[s->nshows++], 96, "%.*s",
							 (int)k, q);
					q += k;
				} else {
					q++;
				}
			}
		} else if (strstr(s->src, "Shows")) {
			die("%s: the Shows: list is not read\n", s->file);
		}
		/* The title: the first comment's first line after the licence
		 * lines every file opens with. */
		comments_scan(s->src);
		s->title[0] = '\0';
		if (g_ncomments) {
			const char *p = g_comments[0].body;
			while (*p) {
				const char  *nl = strchr(p, '\n');
				const size_t l  = nl ? (size_t)(nl - p) : strlen(p);
				char         ln[512];
				snprintf(ln, sizeof ln, "%.*s",
						 (int)(l < sizeof ln - 1 ? l : sizeof ln - 1),
						 p);
				char  *t  = ln;
				while (*t && ws(*t))
					t++;
				size_t tl = strlen(t);
				while (tl && ws(t[tl - 1]))
					t[--tl] = '\0';
				if (*t && !licence_line(t)) {
					snprintf(s->title, sizeof s->title, "%s", t);
					break;
				}
				p = nl ? nl + 1 : p + l;
			}
		}
		if (!s->title[0])
			snprintf(s->title, sizeof s->title, "%s", s->file);
		n++;
	}
	return n;
}

/* ---- called somewhere ---------------------------------------------------- */

static const char *const CALLERS[] = {
	"examples",
	"testbed",
	"demos",
	"tools/drive/dev.c",
	"tools/drive/open.c",
	"tools/drive/pace.c",
	"tools/drive/lifecycle.c",
	"tools/headercheck.c",
};

/* A source's text with its comments and its literals blanked: a slash-star
 * inside a literal is not a comment, and a name inside one is not a call. */
static char *code_of(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		die("%s: cannot read it\n", path);
	size_t cap = 65536, n = 0;
	char  *p   = malloc(cap);
	if (!p)
		die("out of memory\n");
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
	p[n]    = '\0';
	Buf out = { 0 };
	for (size_t i = 0; i < n;) {
		const char c = p[i];
		if (c == '"' || c == '\'') {
			size_t j = i + 1;
			while (j < n) {
				if (p[j] == '\\' && j + 1 < n) {
					j += 2;
					continue;
				}
				if (p[j] == '\n')
					break;
				j++;
				if (p[j - 1] == c)
					break;
			}
			if (j < n && p[j - 1] == c) {
				buf_addc(&out, c);
				buf_addc(&out, c);
				i = j;
			} else {
				buf_addc(&out, c);
				i++;
			}
			continue;
		}
		if (c == '/' && i + 1 < n && p[i + 1] == '*') {
			const char *e = strstr(p + i + 2, "*/");
			if (e) {
				i = (size_t)(e - p) + 2;
				buf_addc(&out, ' ');
			} else {
				buf_addc(&out, c);
				i++;
			}
			continue;
		}
		if (c == '/' && i + 1 < n && p[i + 1] == '/') {
			while (i < n && p[i] != '\n')
				i++;
			buf_addc(&out, ' ');
			continue;
		}
		buf_addc(&out, c);
		i++;
	}
	free(p);
	if (!out.p)
		buf_adds(&out, "");
	return out.p;
}

/* `\bname\s*\(` somewhere in `code`. */
static bool calls(const char *code, const char *name)
{
	const size_t nl = strlen(name);
	for (const char *p = code; (p = strstr(p, name)) != NULL; p++) {
		if (p != code && word_char(p[-1]))
			continue;
		const char *q = p + nl;
		while (*q && ws(*q))
			q++;
		if (*q == '(')
			return true;
	}
	return false;
}

/* Every caller file's code, read once: each public function is looked for in
 * all of them. */
static char  **caller_code;
static size_t  caller_n;

static void caller_add(const char *path)
{
	char **grown = realloc(caller_code, (caller_n + 1) * sizeof *grown);
	if (!grown) {
		fprintf(stderr, "mkapidoc: out of memory\n");
		exit(1);
	}
	caller_code             = grown;
	caller_code[caller_n++] = code_of(path);
}

static void caller_walk(const char *dir)
{
	DIR *dp = opendir(dir);
	if (!dp)
		return;
	struct dirent *de;
	while ((de = readdir(dp)) != NULL) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		char child[ROOT_MAX + 900];
		snprintf(child, sizeof child, "%s/%s", dir, de->d_name);
		struct stat st;
		if (stat(child, &st) != 0)
			continue;
		const size_t l = strlen(de->d_name);
		if (S_ISDIR(st.st_mode))
			caller_walk(child);
		else if (S_ISREG(st.st_mode) && l > 2 &&
				 (!strcmp(de->d_name + l - 2, ".c") ||
				  !strcmp(de->d_name + l - 2, ".m")))
			caller_add(child);
	}
	closedir(dp);
}

static void callers_read(void)
{
	for (size_t c = 0; c < sizeof CALLERS / sizeof CALLERS[0]; c++) {
		char path[ROOT_MAX + 600];
		snprintf(path, sizeof path, "%s/%s", root, CALLERS[c]);
		struct stat st;
		if (stat(path, &st) != 0)
			continue;
		if (S_ISREG(st.st_mode))
			caller_add(path);
		else
			caller_walk(path);
	}
}

static bool called_somewhere(const char *name)
{
	if (!caller_code)
		callers_read();
	for (size_t i = 0; i < caller_n; i++)
		if (calls(caller_code[i], name))
			return true;
	return false;
}

/* ---- rendering ----------------------------------------------------------- */

static void html_escape(Buf *out, const char *s)
{
	for (; *s; s++) {
		switch (*s) {
		case '&': buf_adds(out, "&amp;"); break;
		case '<': buf_adds(out, "&lt;"); break;
		case '>': buf_adds(out, "&gt;"); break;
		case '"': buf_adds(out, "&quot;"); break;
		case '\'': buf_adds(out, "&#x27;"); break;
		default: buf_addc(out, *s); break;
		}
	}
}

static char *doc_names[HEADER_N * SECTION_MAX * ITEM_MAX];
static int   ndoc_names;

static bool is_doc_name(const char *s, size_t n)
{
	for (int i = 0; i < ndoc_names; i++)
		if (strlen(doc_names[i]) == n && !strncmp(doc_names[i], s, n))
			return true;
	return false;
}

/* The markings of one paragraph, as four passes in this order: the
 * escaped text's `code` first, then **strong**, then *em*, then a link for
 * each documented fnl_/Fnl name. Each pass is leftmost, non-overlapping,
 * and scans the text the one before it left. */
static void pass_code(Buf *out, const char *s)
{
	const size_t n = strlen(s);
	for (size_t i = 0; i < n;) {
		if (s[i] == '`') {
			const char *e = strchr(s + i + 1, '`');
			if (e && e > s + i + 1) {
				buf_adds(out, "<code>");
				buf_add(out, s + i + 1, (size_t)(e - s) - i - 1);
				buf_adds(out, "</code>");
				i = (size_t)(e - s) + 1;
				continue;
			}
		}
		buf_addc(out, s[i++]);
	}
}

static void pass_strong(Buf *out, const char *s)
{
	const size_t n = strlen(s);
	for (size_t i = 0; i < n;) {
		if (s[i] == '*' && i + 1 < n && s[i + 1] == '*') {
			const char *p = s + i + 2, *star = NULL;
			if (*p && *p != '*')
				star = strchr(p, '*');
			if (star && star > p && star[1] == '*') {
				buf_adds(out, "<strong>");
				buf_add(out, p, (size_t)(star - p));
				buf_adds(out, "</strong>");
				i = (size_t)(star - s) + 2;
				continue;
			}
		}
		buf_addc(out, s[i++]);
	}
}

static void pass_em(Buf *out, const char *s)
{
	const size_t n = strlen(s);
	for (size_t i = 0; i < n;) {
		if (s[i] == '*' &&
			(i == 0 || (!word_char(s[i - 1]) && s[i - 1] != '*'))) {
			const char *p = s + i + 1, *star = NULL;
			if (*p && !ws(*p) && *p != '*')
				star = strchr(p, '*');
			if (star && star > p && !word_char(star[1]) &&
				star[1] != '*') {
				buf_adds(out, "<em>");
				buf_add(out, p, (size_t)(star - p));
				buf_adds(out, "</em>");
				i = (size_t)(star - s) + 1;
				continue;
			}
		}
		buf_addc(out, s[i++]);
	}
}

static void pass_links(Buf *out, const char *s)
{
	const size_t n = strlen(s);
	for (size_t i = 0; i < n;) {
		if (word_char(s[i]) && (i == 0 || !word_char(s[i - 1]))) {
			const char *p = s + i;
			while (word_char(*p))
				p++;
			const size_t l    = (size_t)(p - s) - i;
			bool         name = l > 4 && !strncmp(s + i, "fnl_", 4);
			if (!name && l > 3 && !strncmp(s + i, "Fnl", 3))
				name = true;
			if (name && is_doc_name(s + i, l)) {
				buf_adds(out, "<a href=\"#");
				buf_add(out, s + i, l);
				buf_adds(out, "\">");
				buf_add(out, s + i, l);
				buf_adds(out, "</a>");
				i = (size_t)(p - s);
				continue;
			}
			buf_add(out, s + i, l);
			i = (size_t)(p - s);
			continue;
		}
		buf_addc(out, s[i++]);
	}
}

/* One block of a comment: preformatted where every line starts with two
 * spaces, a paragraph of its lines otherwise. */
static void prose_block(Buf *out, const char *p, size_t len)
{
	const char *qend = p + len;
	bool        pre  = true;
	for (const char *q = p; q < qend;) {
		const char  *nl    = memchr(q, '\n', (size_t)(qend - q));
		const char  *le    = nl ? nl : qend;
		const size_t l     = (size_t)(le - q);
		bool         blank = true;
		for (size_t k = 0; k < l; k++)
			if (!ws(q[k]))
				blank = false;
		if (!blank && !(l >= 2 && q[0] == ' ' && q[1] == ' '))
			pre = false;
		q = nl ? nl + 1 : le;
	}
	if (pre) {
		Buf inner = { 0 };
		int lines = 0;
		for (const char *q = p; q < qend;) {
			const char  *nl = memchr(q, '\n', (size_t)(qend - q));
			const char  *le = nl ? nl : qend;
			const size_t l  = (size_t)(le - q);
			if (lines++)
				buf_addc(&inner, '\n');
			if (l >= 2 && q[0] == ' ' && q[1] == ' ')
				buf_add(&inner, q + 2, l - 2);
			else
				buf_add(&inner, q, l);
			q = nl ? nl + 1 : le;
		}
		buf_adds(out, "<pre>");
		html_escape(out, inner.p ? inner.p : "");
		buf_adds(out, "</pre>");
		buf_free(&inner);
		return;
	}
	Buf joined = { 0 };
	int lines  = 0;
	for (const char *q = p; q < qend;) {
		const char  *nl = memchr(q, '\n', (size_t)(qend - q));
		const char  *le = nl ? nl : qend;
		const char  *s = q, *e = le;
		while (s < e && ws(*s))
			s++;
		while (e > s && ws(e[-1]))
			e--;
		if (lines++)
			buf_addc(&joined, ' ');
		buf_add(&joined, s, (size_t)(e - s));
		q = nl ? nl + 1 : le;
	}
	Buf esc = { 0 };
	html_escape(&esc, joined.p ? joined.p : "");
	Buf a = { 0 }, b = { 0 }, c = { 0 };
	pass_code(&a, esc.p ? esc.p : "");
	pass_strong(&b, a.p ? a.p : "");
	pass_em(&c, b.p ? b.p : "");
	buf_adds(out, "<p>");
	pass_links(out, c.p ? c.p : "");
	buf_adds(out, "</p>");
	buf_free(&joined);
	buf_free(&esc);
	buf_free(&a);
	buf_free(&b);
	buf_free(&c);
}

/* The header's comment text as HTML: blank lines are paragraphs, an
 * indented run is preformatted, the blocks joined by a newline. */
static void prose(Buf *out, const char *text)
{
	size_t a = 0, b = strlen(text);
	while (a < b && text[a] == '\n')
		a++;
	while (b > a && text[b - 1] == '\n')
		b--;
	char *copy = malloc(b - a + 1);
	if (!copy)
		die("out of memory\n");
	memcpy(copy, text + a, b - a);
	copy[b - a] = '\0';
	const char *p  = copy;
	int         nb = 0;
	for (;;) {
		const char *end = NULL;
		for (const char *q = p; *q && !end; q++) {
			if (*q != '\n')
				continue;
			const char *r = q + 1;
			while (*r && ws(*r)) {
				if (*r == '\n') {
					end = q;
					break;
				}
				r++;
			}
		}
		Buf block = { 0 };
		if (nb++)
			buf_addc(out, '\n');
		prose_block(&block, p, end ? (size_t)(end - p) : strlen(p));
		buf_addn(out, block.p ? block.p : "", block.n);
		buf_free(&block);
		if (end == NULL)
			break;
		/* Past the whole \n\s*\n run: its last newline, and any white
		 * space that follows it starts the next block. */
		const char *r = end + 1, *last = end;
		while (*r && ws(*r)) {
			if (*r == '\n')
				last = r;
			r++;
		}
		p = last + 1;
		if (!*p)
			break;
	}
	free(copy);
}

static const char CSS[] =
	"\n"
	":root { --bg:#fbfaf7; --fg:#1d1d1b; --mute:#6b6862; "
	"--rule:#e2ded6;\n"
	"        --code:#f1eee7; --link:#2a5d8f; --tag:#e8eef4; }\n"
	"@media (prefers-color-scheme: dark) {\n"
	"  :root { --bg:#16171a; --fg:#e7e5e0; --mute:#9a978f; "
	"--rule:#2c2e33;\n"
	"          --code:#202227; --link:#8fb8e0; --tag:#22303d; } }\n"
	"body { background:var(--bg); color:var(--fg); margin:0;\n"
	"       font:16px/1.55 system-ui, sans-serif; }\n"
	"nav { position:fixed; top:0; bottom:0; width:16rem; overflow:auto;\n"
	"      padding:1.5rem 1rem; border-right:1px solid var(--rule);\n"
	"      font-size:14px; }\n"
	"nav a { display:block; color:var(--fg); text-decoration:none; "
	"padding:1px 0; }\n"
	"nav .sec { margin-top:.9rem; font-weight:600; }\n"
	"nav .fn { padding-left:.8rem; color:var(--mute); "
	"font-family:ui-monospace,\n"
	"          monospace; font-size:13px; }\n"
	"main { margin-left:18rem; max-width:52rem; "
	"padding:1.5rem 2rem 6rem; }\n"
	"h1 { font-size:1.6rem; } h2 { margin-top:3rem; "
	"border-bottom:1px solid\n"
	"     var(--rule); padding-bottom:.3rem; }\n"
	".item { margin:1.8rem 0; } .item h3 { font:600 15px "
	"ui-monospace,monospace;\n"
	"     margin:0 0 .4rem; }\n"
	"pre, code { font-family:ui-monospace, monospace; font-size:13.5px;\n"
	"            background:var(--code); border-radius:4px; }\n"
	"pre { padding:.7rem .9rem; overflow:auto; tab-size:4; }\n"
	"code { padding:0 .25rem; }\n"
	"a { color:var(--link); }\n"
	".tag { font:12px ui-monospace,monospace; background:var(--tag);\n"
	"       border-radius:3px; padding:0 .35rem; margin-left:.5rem; }\n"
	".mute { color:var(--mute); font-size:14px; }\n"
	"@media (max-width: 800px) { nav { display:none; }\n"
	"  main { margin-left:0; padding:1rem; } }\n";

/* sec- then every run of non-word characters as '-', trimmed, cut to fit
 * `out`; its length, which the caller appends by: -fanalyzer cannot bound
 * a strlen() of `out`. */
static size_t section_id(char *out, size_t n, const char *title)
{
	Buf  b      = { 0 };
	bool in_run = false;
	buf_adds(&b, "sec-");
	for (const char *p = title; *p; p++) {
		if (word_char(*p)) {
			buf_addc(&b, *p);
			in_run = false;
		} else if (!in_run) {
			buf_addc(&b, '-');
			in_run = true;
		}
	}
	char  *s = b.p;
	while (*s == '-')
		s++;
	size_t l = strlen(s);
	while (l && s[l - 1] == '-')
		s[--l] = '\0';
	if (l >= n)
		l = n - 1;
	memcpy(out, s, l);
	out[l] = '\0';
	free(b.p);
	return l;
}

typedef struct {
	Buf b;
	int n;
} List;

static void list_add(List *l, const char *s)
{
	if (l->n++)
		buf_addc(&l->b, '\n');
	buf_adds(&l->b, s);
}

static void list_addn(List *l, const char *s, size_t n)
{
	if (l->n++)
		buf_addc(&l->b, '\n');
	buf_addn(&l->b, s, n);
}

static void render(Buf *out, Section *all, int nall, Snippet *snips,
				   int nsnips, const char *version)
{
	ndoc_names = 0;
	for (int s = 0; s < nall; s++)
		for (int i = 0; i < all[s].n; i++)
			doc_names[ndoc_names++] = all[s].items[i].name;

	List nav = { 0 }, body = { 0 };
	{
		char line[256];
		snprintf(line, sizeof line,
				 "<h1>Fenestal %s API reference</h1>", version);
		list_add(&body, line);
	}
	list_add(&body,
			 "<p class=\"mute\">Generated from <code>fenestal.h</code>, "
			 "<code>fnl_vulkan.h</code>, "
			 "<code>fnl_d3d12.h</code> and <code>fnl_metal.h</code> by "
			 "<code>tools/mkapidoc.c</code>;"
			 " the headers are the authority. Every example below is a "
			 "program the build compiles.</p>");
	for (int s = 0; s < nall; s++) {
		Section *sec = &all[s];
		char     sid[600];
		const size_t sid_n = section_id(sid, sizeof sid, sec->title);
		{
			Buf e = { 0 };
			buf_adds(&e, "<a class=\"sec\" href=\"#");
			buf_addn(&e, sid, sid_n);
			buf_adds(&e, "\">");
			html_escape(&e, sec->title);
			buf_adds(&e, "</a>");
			list_addn(&nav, e.p, e.n);
			buf_free(&e);
		}
		{
			Buf e = { 0 };
			buf_adds(&e, "<h2 id=\"");
			buf_addn(&e, sid, sid_n);
			buf_adds(&e, "\">");
			html_escape(&e, sec->title);
			buf_adds(&e, "</h2>");
			list_addn(&body, e.p, e.n);
			buf_free(&e);
		}
		bool prose_any = false;
		for (const char *p = sec->prose; *p; p++)
			if (!ws(*p))
				prose_any = true;
		if (prose_any) {
			Buf e = { 0 };
			prose(&e, sec->prose);
			list_addn(&body, e.p, e.n);
			buf_free(&e);
		}
		for (int i = 0; i < sec->n; i++) {
			Item *it = &sec->items[i];
			{
				Buf e = { 0 };
				buf_adds(&e, "<a class=\"fn\" href=\"#");
				buf_adds(&e, it->name);
				buf_adds(&e, "\">");
				buf_adds(&e, it->name);
				buf_adds(&e, "</a>");
				list_addn(&nav, e.p, e.n);
				buf_free(&e);
			}
			{
				Buf e = { 0 };
				buf_adds(&e, "<div class=\"item\" id=\"");
				buf_adds(&e, it->name);
				buf_adds(&e, "\"><h3>");
				buf_adds(&e, it->name);
				if (it->thread[0]) {
					buf_adds(&e, "<span class=\"tag\">");
					buf_adds(&e, it->thread);
					buf_adds(&e, "</span>");
				}
				buf_adds(&e, "</h3>");
				list_addn(&body, e.p, e.n);
				buf_free(&e);
			}
			{
				Buf e = { 0 };
				buf_adds(&e, "<pre>");
				html_escape(&e, it->sig);
				buf_adds(&e, "</pre>");
				list_addn(&body, e.p, e.n);
				buf_free(&e);
			}
			if (it->doc[0]) {
				Buf e = { 0 };
				prose(&e, it->doc);
				list_addn(&body, e.p, e.n);
				buf_free(&e);
			} else if (it->shared) {
				list_add(&body,
						 "<p class=\"mute\">Described by the text "
						 "above it.</p>");
			}
			if (it->tail[0]) {
				Buf e = { 0 };
				buf_adds(&e, "<p class=\"mute\">");
				html_escape(&e, it->tail);
				buf_adds(&e, "</p>");
				list_addn(&body, e.p, e.n);
				buf_free(&e);
			}
			for (int k = 0; k < nsnips; k++)
				for (int m = 0; m < snips[k].nshows; m++)
					if (!strcmp(snips[k].shows[m], it->name)) {
						Buf e = { 0 };
						buf_adds(&e,
								 "<p class=\"mute\">Example: <a "
								 "href=\"#ex-");
						buf_adds(&e, snips[k].file);
						buf_adds(&e, "\">");
						buf_adds(&e, snips[k].file);
						buf_adds(&e, "</a></p>");
						list_addn(&body, e.p, e.n);
						buf_free(&e);
					}
			list_add(&body, "</div>");
		}
	}
	if (nsnips) {
		list_add(&nav,
				 "<a class=\"sec\" href=\"#examples\">Examples</a>");
		list_add(&body, "<h2 id=\"examples\">Examples</h2>");
		for (int k = 0; k < nsnips; k++) {
			{
				Buf e = { 0 };
				buf_adds(&e, "<a class=\"fn\" href=\"#ex-");
				buf_adds(&e, snips[k].file);
				buf_adds(&e, "\">");
				buf_adds(&e, snips[k].file);
				buf_adds(&e, "</a>");
				list_addn(&nav, e.p, e.n);
				buf_free(&e);
			}
			Buf e = { 0 };
			buf_adds(&e, "<div class=\"item\" id=\"ex-");
			buf_adds(&e, snips[k].file);
			buf_adds(&e, "\"><h3>");
			buf_adds(&e, snips[k].file);
			buf_adds(&e, "</h3><p>");
			html_escape(&e, snips[k].title);
			buf_adds(&e, "</p><pre>");
			html_escape(&e, snips[k].src);
			buf_adds(&e, "</pre></div>");
			list_addn(&body, e.p, e.n);
			buf_free(&e);
		}
	}
	buf_adds(out, "<!doctype html><html lang=\"en\"><head>");
	buf_adds(out, "<meta charset=\"utf-8\"><meta name=\"viewport\" ");
	buf_adds(out, "content=\"width=device-width,initial-scale=1\">");
	buf_adds(out, "<title>Fenestal API</title><style>");
	buf_adds(out, CSS);
	buf_adds(out, "</style></head><body><nav>");
	buf_addn(out, nav.b.p ? nav.b.p : "", nav.b.n);
	buf_adds(out, "</nav><main>");
	buf_addn(out, body.b.p ? body.b.p : "", body.b.n);
	buf_adds(out, "</main></body></html>\n");
	buf_free(&nav.b);
	buf_free(&body.b);
}

/* ---- the tool ------------------------------------------------------------ */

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

/* os.path.relpath: `path` against `root`, component by component. */
static void relpath(char *out, size_t on, const char *path)
{
	char a[ROOT_MAX + 720], b[ROOT_MAX + 720];
	if (!realpath(path, a))
		snprintf(a, sizeof a, "%s", path);
	if (!realpath(root, b))
		snprintf(b, sizeof b, "%s", root);
	const char *pa = a, *pb = b;
	while (*pa && *pb) {
		while (*pa == '/')
			pa++;
		while (*pb == '/')
			pb++;
		const char *ea = pa, *eb = pb;
		while (*ea && *ea != '/')
			ea++;
		while (*eb && *eb != '/')
			eb++;
		if ((size_t)(ea - pa) != (size_t)(eb - pb) ||
			strncmp(pa, pb, (size_t)(ea - pa)))
			break;
		pa = ea;
		pb = eb;
	}
	Buf r = { 0 };
	while (*pb) {
		const char *e = pb;
		while (*e && *e != '/')
			e++;
		buf_adds(&r, "../");
		pb = e;
		while (*pb == '/')
			pb++;
	}
	while (*pa == '/')
		pa++;
	char res[ROOT_MAX + 720];
	snprintf(res, sizeof res, "%s%s", r.p ? r.p : "", pa);
	snprintf(out, on, "%s", *res ? res : ".");
	buf_free(&r);
}

int main(int argc, char **argv)
{
	root_of(argc > 0 ? argv[0] : "mkapidoc");
	bool        check = false, quiet = false;
	const char *outdir = NULL;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--check")) {
			check = true;
		} else if (!strcmp(argv[i], "--quiet")) {
			quiet = true;
		} else if (!strcmp(argv[i], "--out") && i + 1 < argc) {
			outdir = argv[++i];
		} else if (!strncmp(argv[i], "--out=", 6)) {
			outdir = argv[i] + 6;
		} else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
			printf("usage: mkapidoc [--check] [--quiet] [--out DIR]\n");
			return 0;
		} else {
			fprintf(stderr,
					"usage: mkapidoc [--check] [--quiet] [--out DIR]\n"
					"mkapidoc: error: unrecognized argument: %s\n",
					argv[i]);
			return 2;
		}
	}
	char default_out[ROOT_MAX + 600];
	if (!outdir) {
		snprintf(default_out, sizeof default_out, "%s/build/api", root);
		outdir = default_out;
	}

	static Section own[HEADER_N][SECTION_MAX];
	int            nall = 0;
	for (int h = 0; h < HEADER_N; h++) {
		const int n = parse_header(HEADERS[h], own[h]);
		for (int s = 0; s < n && nall < HEADER_N * SECTION_MAX; s++)
			g_flat[nall++] = own[h][s];
	}

	/* The check: a thread, a comment and a caller for every function. */
	static char problems[512][512];
	int         nproblems = 0;
	int         nfuncs    = 0;
	for (int s = 0; s < nall; s++)
		for (int i = 0; i < g_flat[s].n; i++) {
			const Item *it = &g_flat[s].items[i];
			if (!it->fn)
				continue;
			nfuncs++;
			if (!it->thread[0] && nproblems < 512)
				snprintf(problems[nproblems++], 512,
						 "%s has no thread tag", it->name);
			if (!it->doc[0] && !it->shared && !it->tail[0] &&
				nproblems < 512)
				snprintf(problems[nproblems++], 512,
						 "%s has no comment", it->name);
			if (!called_somewhere(it->name) && nproblems < 512)
				snprintf(problems[nproblems++], 512,
						 "%s is called by no example, snippet or "
						 "tool",
						 it->name);
		}
	for (int i = 0; i < nproblems; i++)
		fprintf(stderr, "mkapidoc: %s\n", problems[i]);
	if (check) {
		if (nproblems)
			return 1;
		printf("api documented: %d functions, each with a comment, a "
			   "thread and a caller.\n", nfuncs);
		return 0;
	}

	char *h0          = xread(HEADERS[0]);
	char  version[64] = "";
	{
		const char *keys[] = { "MAJOR", "MINOR", "PATCH" };
		char        v[3][16];
		for (int k = 0; k < 3; k++) {
			char        pat[64];
			snprintf(pat, sizeof pat, "FNL_VERSION_%s ", keys[k]);
			const char *p = strstr(h0, pat);
			int         n = 0;
			if (!p || sscanf(p + strlen(pat), "%d", &n) != 1)
				die("could not read FNL_VERSION_%s\n", keys[k]);
			snprintf(v[k], sizeof v[0], "%d", n);
		}
		snprintf(version, sizeof version, "%s.%s.%s", v[0], v[1], v[2]);
	}
	free(h0);

	static Snippet snips[512];
	const int      nsnips = snippets(snips, 512);
	mkdir_p(outdir);
	char path[ROOT_MAX + 700];
	snprintf(path, sizeof path, "%s/index.html", outdir);
	Buf  page = { 0 };
	render(&page, g_flat, nall, snips, nsnips, version);
	FILE *f = fopen(path, "wb");
	if (!f)
		die("%s: cannot write it\n", path);
	/* Both, and the write before the close: a page cut short would still
	 * be staged as the release's reference. */
	const bool wrote = fwrite(page.p ? page.p : "", 1, page.n, f) == page.n;
	if (fclose(f) != 0 || !wrote)
		die("%s: cannot write it\n", path);
	buf_free(&page);
	if (!quiet) {
		printf("%s\n", path);
	} else if (!nproblems) {
		char rel[ROOT_MAX + 720];
		relpath(rel, sizeof rel, path);
		printf("api reference: %s\n", rel);
	}
	return nproblems ? 1 : 0;
}
