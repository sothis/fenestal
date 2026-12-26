/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The public headers against tools/abidump.c, read as text: every struct's
 * size and every field, every enum constant and every numeric FNL_ macro
 * the headers declare must be named by an S(), F() or E() line there, and
 * every such line must name something the headers declare. abidump's lists
 * are written out by hand, and a field placed in what was tail padding
 * changes no sizeof, so a field it misses is a field outside the ABI
 * baseline and a green build.
 *
 *     build/<group>/<tree>/<variant>/check-abidump
 *
 * build.sh runs it after every build that succeeds, beside check-tables.
 * A text check and not a host tool for the reason that one gives: it must
 * see the Direct3D 12 and Vulkan headers on a machine that builds neither.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ROOT_MAX 4096
static char root[ROOT_MAX];

static void root_of(const char *argv0)
{
	char self[4096];
	if (!realpath(argv0, self))
		snprintf(self, sizeof self, "%s", argv0);
	char *slash = strrchr(self, '/');
	for (int k = 0; k < 5 && slash; k++) {
		*slash = '\0';
		slash  = strrchr(self, '/');
	}
	snprintf(root, sizeof root, "%s", self);
}

static char *read_file(const char *rel)
{
	char path[ROOT_MAX + 600];
	snprintf(path, sizeof path, "%s/%s", root, rel);
	FILE *f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "check-abidump: cannot read %s\n", rel);
		exit(1);
	}
	size_t cap = 65536, n = 0;
	char  *p   = malloc(cap);
	if (!p)
		exit(1);
	for (;;) {
		if (n + 4096 + 1 > cap) {
			cap *= 2;
			char *q = realloc(p, cap);
			if (!q)
				exit(1);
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

/* The block comments out and the // runs, the worst case a line's end. */
static char *uncomment(const char *text)
{
	const size_t n   = strlen(text);
	char        *out = malloc(n + 1);
	size_t       at = 0, i = 0;
	if (!out)
		return NULL;
	while (i < n) {
		if (text[i] == '/' && i + 1 < n && text[i + 1] == '*') {
			const char *end = strstr(text + i + 2, "*/");
			i               = end ? (size_t)(end - text) + 2 : n;
		} else if (text[i] == '/' && i + 1 < n && text[i + 1] == '/') {
			while (i < n && text[i] != '\n')
				i++;
		} else {
			out[at++] = text[i++];
		}
	}
	out[at] = '\0';
	return out;
}

static bool word_char(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		   (c >= '0' && c <= '9') || c == '_';
}

static bool space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' ||
		   c == '\f';
}

/* Split at `sep` at depth 0 of (){}, `parts` into modified `text`. Trailing
 * empty space is no part. */
static int split_top(char *text, char sep, char **parts, int max)
{
	int   depth = 0;
	int   n     = 0;
	char *cur   = text;
	for (char *p = text; *p; p++) {
		if (*p == '(' || *p == '{')
			depth++;
		else if (*p == ')' || *p == '}')
			depth--;
		if (*p == sep && depth == 0) {
			*p = '\0';
			if (n < max - 1)
				parts[n++] = cur;
			cur = p + 1;
		}
	}
	{
		char *s = cur;
		while (*s && space(*s))
			s++;
		if (*s && n < max)
			parts[n++] = cur;
	}
	return n;
}

/* The comments' words out, the stars out, trimmed: a declarator's type. */
static void type_of(char *out, size_t n, const char *raw, size_t len)
{
	char tmp[512];
	snprintf(tmp, sizeof tmp, "%.*s", (int)(len < 511 ? len : 511), raw);
	const char *words[] = { "const", "struct", "unsigned" };
	char        kept[512];
	size_t      at = 0;
	for (size_t i = 0; i < strlen(tmp);) {
		bool removed = false;
		for (size_t w = 0; w < 3; w++) {
			const size_t wl = strlen(words[w]);
			if (i + wl <= strlen(tmp) &&
				!strncmp(tmp + i, words[w], wl) &&
				(i == 0 || !word_char(tmp[i - 1])) &&
				(i + wl >= strlen(tmp) || !word_char(tmp[i + wl]))) {
				i += wl;
				removed = true;
				break;
			}
		}
		if (!removed)
			kept[at++] = tmp[i++];
	}
	kept[at] = '\0';
	char clean[512];
	size_t c = 0;
	for (size_t i = 0; kept[i]; i++)
		if (kept[i] != '*')
			clean[c++] = kept[i];
	clean[c] = '\0';
	char *s = clean;
	while (*s && space(*s))
		s++;
	size_t l = strlen(s);
	while (l && space(s[l - 1]))
		s[--l] = '\0';
	snprintf(out, n, "%s", s);
}

typedef struct {
	char type[96];
	char name[96];
} Field;

typedef struct {
	char  name[96];
	Field f[192];
	int   nf;
} Struct;

static Struct structs[128];
static int    nstructs;

static Struct *struct_slot(const char *name)
{
	for (int i = 0; i < nstructs; i++)
		if (!strcmp(structs[i].name, name))
			return &structs[i];
	/* Passed over it would be a struct nobody checks. */
	if (nstructs >= (int)(sizeof structs / sizeof structs[0])) {
		fprintf(stderr, "check-abidump: more than %d structs; raise it\n",
				(int)(sizeof structs / sizeof structs[0]));
		exit(1);
	}
	snprintf(structs[nstructs].name, sizeof structs[0].name, "%s", name);
	structs[nstructs].nf = 0;
	return &structs[nstructs++];
}

static Struct *struct_find(const char *name)
{
	for (int i = 0; i < nstructs; i++)
		if (!strcmp(structs[i].name, name))
			return &structs[i];
	return NULL;
}

static char enums[1024][96];
static int  nenums;
static char macros[1024][96];
static int  nmacros;

/* One declaration's fields, as declarators() reads it. */
static int declarators(const char *decl, Field *out, int max)
{
	const char *s = decl;
	while (*s && space(*s))
		s++;
	if (!*s)
		return 0;
	/* A function pointer: ( * name ) ( -- the first such. */
	for (const char *p = s; *p; p++) {
		if (*p != '(')
			continue;
		const char *q = p + 1;
		while (*q && space(*q))
			q++;
		if (*q != '*')
			continue;
		q++;
		while (*q && space(*q))
			q++;
		const char *nm = q;
		while (word_char(*q))
			q++;
		if (q == nm)
			continue;
		const char *ne = q;
		while (*q && space(*q))
			q++;
		if (*q != ')')
			continue;
		q++;
		while (*q && space(*q))
			q++;
		if (*q != '(')
			continue;
		if (max < 1)
			return 0;
		snprintf(out[0].type, sizeof out[0].type, "fn");
		snprintf(out[0].name, sizeof out[0].name, "%.*s",
				 (int)(ne - nm), nm);
		return 1;
	}
	char  copy[1024];
	snprintf(copy, sizeof copy, "%s", s);
	char *parts[32];
	const int np = split_top(copy, ',', parts, 32);
	if (np < 1)
		return 0;
	/* The first part, stripped. */
	char *first = parts[0];
	while (*first && space(*first))
		first++;
	size_t fl = strlen(first);
	while (fl && space(first[fl - 1]))
		first[--fl] = '\0';
	/* The array brackets groups off the end: (\w+)\s*(\[...\])*$,
	 * each group's contents holding no ']'. */
	while (fl && first[fl - 1] == ']') {
		long open = -1;
		for (long j = (long)fl - 2; j >= 0; j--)
			if (first[j] == '[') {
				open = j;
				break;
			}
		if (open < 0)
			break;
		fl        = (size_t)open;
		first[fl] = '\0';
	}
	/* The name: the last word, a space or a star before it. */
	size_t e = fl;
	while (e && space(first[e - 1]))
		e--;
	if (!e)
		return 0;
	size_t w = e;
	while (w && word_char(first[w - 1]))
		w--;
	if (w == e)
		return 0;
	if (w == 0 || (first[w - 1] != ' ' && first[w - 1] != '\t' &&
				   first[w - 1] != '\n' && first[w - 1] != '\r' &&
				   first[w - 1] != '\v' && first[w - 1] != '\f' &&
				   first[w - 1] != '*'))
		return 0;
	if (max < 1)
		return 0;
	type_of(out[0].type, sizeof out[0].type, first, w);
	snprintf(out[0].name, sizeof out[0].name, "%.*s", (int)(e - w),
			 first + w);
	int n = 1;
	for (int i = 1; i < np && n < max; i++) {
		const char *p = parts[i];
		while (*p && (space(*p) || *p == '*'))
			p++;
		if (!word_char(*p))
			continue;
		const char *wb = p;
		while (word_char(*p))
			p++;
		char ty[96];
		snprintf(ty, sizeof ty, "%s", out[0].type);
		snprintf(out[n].type, sizeof out[n].type, "%s", ty);
		snprintf(out[n].name, sizeof out[n].name, "%.*s", (int)(p - wb),
				 wb);
		n++;
	}
	return n;
}

/* An anonymous union flattened: `union { members } ;` becomes the members
 * and the ';', the members holding no braces. */
static char *flatten_unions(const char *body)
{
	const size_t n   = strlen(body);
	char        *out = malloc(n + 2);
	size_t       at = 0, i = 0;
	if (!out)
		return NULL;
	while (i < n) {
		bool matched = false;
		if ((i == 0 || !word_char(body[i - 1])) &&
			!strncmp(body + i, "union", 5)) {
			size_t j = i + 5;
			while (j < n && space(body[j]))
				j++;
			if (j < n && body[j] == '{') {
				size_t k = j + 1;
				while (k < n && body[k] != '{' && body[k] != '}')
					k++;
				if (k < n && body[k] == '}') {
					size_t m = k + 1;
					while (m < n && space(body[m]))
						m++;
					if (m < n && body[m] == ';') {
						memcpy(out + at, body + j + 1, k - j - 1);
						at += k - j - 1;
						out[at++] = ';';
						i         = m + 1;
						matched   = true;
					}
				}
			}
		}
		if (!matched)
			out[at++] = body[i++];
	}
	out[at] = '\0';
	return out;
}

/* One header, parsed: its typedefs (structs and enums) and its numeric
 * macros, merged into the tables, a name said twice being one row. */
static void parse_header(const char *text)
{
	const char *p = text;
	while ((p = strstr(p, "typedef")) != NULL) {
		const char *q = p + 7;
		while (*q && space(*q))
			q++;
		bool is_enum = false, is_struct = false;
		if (!strncmp(q, "enum", 4)) {
			is_enum = true;
			q += 4;
		} else if (!strncmp(q, "struct", 6)) {
			is_struct = true;
			q += 6;
		}
		if (!is_enum && !is_struct) {
			p += 7;
			continue;
		}
		/* An enum's tag is `enum` then \s* then \w* -- "enumeration" would
		 * be the tag "eration". */
		while (*q && space(*q))
			q++;
		while (word_char(*q))
			q++;
		while (*q && space(*q))
			q++;
		if (*q != '{') {
			p += 7;
			continue;
		}
		const char *body  = q + 1;
		int         depth = 1;
		const char *e     = body;
		while (*e && depth) {
			if (*e == '{')
				depth++;
			else if (*e == '}')
				depth--;
			if (!depth)
				break;
			e++;
		}
		if (!*e) {
			p += 7;
			continue;
		}
		const char *t = e + 1;
		while (*t && space(*t))
			t++;
		const char *tn = t;
		while (word_char(*tn))
			tn++;
		const char *t2 = tn;
		while (*t2 && space(*t2))
			t2++;
		if (tn == t || *t2 != ';') {
			p = q + 1; /* after the '{', as finditer continues */
			continue;
		}
		char  name[96];
		snprintf(name, sizeof name, "%.*s", (int)(tn - t), t);
		size_t bl   = (size_t)(e - body);
		char  *copy = malloc(bl + 1);
		if (!copy)
			exit(1);
		snprintf(copy, bl + 1, "%.*s", (int)bl, body);
		char *clean = uncomment(copy);
		free(copy);
		if (!clean)
			exit(1);
		if (is_enum) {
			char     *items[256];
			const int ni = split_top(clean, ',', items, 256);
			for (int i = 0; i < ni; i++) {
				char *s = items[i];
				while (*s && space(*s))
					s++;
				if (strncmp(s, "FNL_", 4) || !word_char(s[4]))
					continue;
				size_t l = 0;
				while (word_char(s[l]))
					l++;
				if (nenums < 1024)
					snprintf(enums[nenums++], 96, "%.*s", (int)l, s);
			}
			free(clean);
		} else {
			char *flat = flatten_unions(clean);
			free(clean);
			if (!flat)
				exit(1);
			Struct *st = struct_slot(name);
			if (st) {
				st->nf = 0;
				char     *decls[512];
				const int nd = split_top(flat, ';', decls, 512);
				for (int i = 0; i < nd; i++) {
					Field     f[32];
					const int nf = declarators(decls[i], f, 32);
					for (int k = 0; k < nf && st->nf < 192; k++)
						st->f[st->nf++] = f[k];
				}
			}
			free(flat);
		}
		p = q + 1; /* on from after the '{' */
	}
	/* ^#\s*define\s+(FNL_\w+)\s+(\S.*)$ with a value that is a number or
	 * an expression's '('. */
	const char *line = text;
	while (line && *line) {
		const char *nl = strchr(line, '\n');
		const size_t l = nl ? (size_t)(nl - line) : strlen(line);
		char ln[1024];
		snprintf(ln, sizeof ln, "%.*s", (int)(l < 1023 ? l : 1023), line);
		char *s = ln;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '#') {
			s++;
			while (*s == ' ' || *s == '\t')
				s++;
			if (!strncmp(s, "define", 6) &&
				(s[6] == ' ' || s[6] == '\t')) {
				s += 6;
				while (*s == ' ' || *s == '\t')
					s++;
				if (!strncmp(s, "FNL_", 4)) {
					char   nm[96];
					size_t nl2 = 0;
					while (word_char(s[nl2]))
						nl2++;
					snprintf(nm, sizeof nm, "%.*s",
							 (int)(nl2 < 95 ? nl2 : 95), s);
					char *v = s + nl2;
					if (*v == ' ' || *v == '\t') {
						while (*v == ' ' || *v == '\t')
							v++;
						const bool unpinned =
							!strncmp(nm, "FNL_VERSION", 11);
						const bool num =
							(*v >= '0' && *v <= '9') || *v == '(';
						if (!unpinned && num && nmacros < 1024)
							snprintf(macros[nmacros++], 96, "%s",
									 nm);
					}
				}
			}
		}
		line = nl ? nl + 1 : line + l;
	}
}

/* The dotted names a struct is dumped under, FnlEvent's union read through
 * its members' structs. */
static int expand_fields(const char *name, char (*out)[128], int max)
{
	const Struct *st = struct_find(name);
	int           n  = 0;
	if (!st)
		return 0;
	for (int i = 0; i < st->nf && n < max; i++) {
		const Struct *sub = struct_find(st->f[i].type);
		if (sub && strcmp(st->f[i].type, "fn")) {
			char subs[64][128];
			const int ns = expand_fields(st->f[i].type, subs, 64);
			for (int k = 0; k < ns && n < max; k++)
				snprintf(out[n++], 128, "%.60s.%.63s", st->f[i].name,
						 subs[k]);
		} else {
			snprintf(out[n++], 128, "%s", st->f[i].name);
		}
	}
	return n;
}

typedef struct {
	char s[96];
	char f[128];
} WantF;
static WantF want_f[4096];
static int   nwant_f;

static int by_pair(const void *a, const void *b)
{
	const WantF *x = a, *y = b;
	const int    c = strcmp(x->s, y->s);
	return c ? c : strcmp(x->f, y->f);
}

static int by_str(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static char problems[2048][256];
static int  nproblems;

__attribute__((format(printf, 1, 2)))
static void problem(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	if (nproblems < 2048)
		vsnprintf(problems[nproblems], sizeof problems[0], fmt, ap);
	va_end(ap);
	nproblems++;
}

int main(int argc, char **argv)
{
	root_of(argc > 0 ? argv[0] : "check-abidump");
	const char *headers[] = { "fenestal.h", "fnl_vulkan.h", "fnl_metal.h",
							  "fnl_d3d12.h" };
	for (size_t h = 0; h < 4; h++) {
		char rel[400];
		snprintf(rel, sizeof rel, "include/fenestal/%s", headers[h]);
		char *text  = read_file(rel);
		char *clean = uncomment(text);
		free(text);
		if (!clean)
			return 1;
		parse_header(clean);
		free(clean);
	}

	/* The fields the dump should name: FnlEvent's through its structs. */
	nwant_f = 0;
	for (int i = 0; i < nstructs; i++) {
		const Struct *st = &structs[i];
		if (!strcmp(st->name, "FnlEvent")) {
			for (int k = 0; k < st->nf && nwant_f < 4096; k++) {
				const Struct *sub = struct_find(st->f[k].type);
				if (sub && strcmp(st->f[k].type, "fn")) {
					char subs[64][128];
					const int ns = expand_fields(st->f[k].type, subs, 64);
					for (int m = 0; m < ns && nwant_f < 4096; m++) {
						snprintf(want_f[nwant_f].s, 96, "FnlEvent");
						snprintf(want_f[nwant_f].f, 128, "%.60s.%.63s",
								 st->f[k].name, subs[m]);
						nwant_f++;
					}
				} else {
					snprintf(want_f[nwant_f].s, 96, "FnlEvent");
					snprintf(want_f[nwant_f].f, 128, "%s",
							 st->f[k].name);
					nwant_f++;
				}
			}
		} else {
			for (int k = 0; k < st->nf && nwant_f < 4096; k++) {
				snprintf(want_f[nwant_f].s, 96, "%s", st->name);
				snprintf(want_f[nwant_f].f, 128, "%s", st->f[k].name);
				nwant_f++;
			}
		}
	}
	/* A set: duplicates out, and tuple order for the diff's sorting. */
	qsort(want_f, (size_t)nwant_f, sizeof want_f[0], by_pair);
	{
		int w = 0;
		for (int i = 0; i < nwant_f; i++)
			if (!w || by_pair(&want_f[w - 1], &want_f[i]) != 0)
				want_f[w++] = want_f[i];
		nwant_f = w;
	}

	/* What abidump.c has. */
	char have_s[1024][96];
	int  nhave_s = 0;
	char have_f[4096][2][128];
	int  nhave_f = 0;
	char have_e[1024][96];
	int  nhave_e = 0;
	static int nwant_e;
	{
		char *dump = read_file("tools/abidump.c");
		const char *line = dump;
		while (*line) {
			const char *nl = strchr(line, '\n');
			const size_t l = nl ? (size_t)(nl - line) : strlen(line);
			char ln[1024];
			snprintf(ln, sizeof ln, "%.*s", (int)(l < 1023 ? l : 1023),
					 line);
			char *s = ln;
			while (*s == ' ' || *s == '\t')
				s++;
			if (s[0] && s[1] && s[1] == '(' &&
				(s[0] == 'S' || s[0] == 'E')) {
				const char *close = strchr(s, ')');
				if (close && close[1] == ';') {
					char   nm[96];
					size_t k = 0;
					for (const char *p = s + 2; p < close && word_char(*p);
						 p++)
						if (k < 95)
							nm[k++] = *p;
					if (k && (size_t)(close - (s + 2)) == k) {
						nm[k] = '\0';
						if (s[0] == 'S' && nhave_s < 1024)
							snprintf(have_s[nhave_s++], 96, "%s", nm);
						if (s[0] == 'E' && nhave_e < 1024)
							snprintf(have_e[nhave_e++], 96, "%s", nm);
					}
				}
			} else if (s[0] && s[1] && s[1] == '(' && s[0] == 'F') {
				const char *close = strchr(s, ')');
				if (close && close[1] == ';') {
					char   nm[96], fd[128];
					size_t k = 0;
					const char *p = s + 2;
					while (p < close && word_char(*p))
						if (k < 95)
							nm[k++] = *p++;
					nm[k] = '\0';
					while (p < close && (*p == ' ' || *p == '\t'))
						p++;
					if (p < close && *p == ',') {
						p++;
						while (p < close && (*p == ' ' || *p == '\t'))
							p++;
						size_t m = 0;
						while (p < close && (word_char(*p) || *p == '.'))
							if (m < 127)
								fd[m++] = *p++;
						fd[m] = '\0';
						bool whole = p == close;
						if (k && m && whole && nhave_f < 4096) {
							snprintf(have_f[nhave_f][0], 128, "%s", nm);
							snprintf(have_f[nhave_f][1], 128, "%s", fd);
							nhave_f++;
						}
					}
				}
			}
			line = nl ? nl + 1 : line + l;
		}
		free(dump);
	}

	/* Structs. */
	for (int i = 0; i < nstructs; i++) {
		bool have = false;
		for (int k = 0; k < nhave_s; k++)
			if (!strcmp(have_s[k], structs[i].name))
				have = true;
		if (!have)
			problem("tools/abidump.c does not dump the struct %s",
					structs[i].name);
	}
	{
		char *list[1024];
		int   n = 0;
		for (int k = 0; k < nhave_s; k++)
			if (!struct_find(have_s[k]))
				list[n++] = have_s[k];
		qsort(list, (size_t)n, sizeof list[0], by_str);
		for (int k = 0; k < n; k++)
			problem("tools/abidump.c dumps the struct %s, which the "
					"headers do not declare", list[k]);
	}
	/* Fields: want - have, in tuple order; then have - want. */
	for (int a = 0; a < nwant_f; a++) {
		bool have = false;
		for (int k = 0; k < nhave_f; k++)
			if (!strcmp(have_f[k][0], want_f[a].s) &&
				!strcmp(have_f[k][1], want_f[a].f))
				have = true;
		if (!have)
			problem("tools/abidump.c does not dump the field %s.%s",
					want_f[a].s, want_f[a].f);
	}
	{
		WantF got[4096];
		int   ngot = 0;
		for (int k = 0; k < nhave_f; k++) {
			snprintf(got[ngot].s, 96, "%.95s", have_f[k][0]);
			snprintf(got[ngot].f, 128, "%.127s", have_f[k][1]);
			ngot++;
		}
		qsort(got, (size_t)ngot, sizeof got[0], by_pair);
		for (int k = 0; k < ngot; k++) {
			bool want = false;
			for (int a = 0; a < nwant_f; a++)
				if (!strcmp(got[k].s, want_f[a].s) &&
					!strcmp(got[k].f, want_f[a].f))
					want = true;
			if (!want)
				problem("tools/abidump.c dumps the field %s.%s, which "
						"the headers do not declare", got[k].s,
						got[k].f);
		}
	}
	/* Constants: the enums' names and the macros, a set either way. */
	{
		static char want_e[2048][96];
		nwant_e = 0;
		for (int i = 0; i < nenums && nwant_e < 2048; i++)
			snprintf(want_e[nwant_e++], 96, "%.95s", enums[i]);
		for (int i = 0; i < nmacros && nwant_e < 2048; i++)
			snprintf(want_e[nwant_e++], 96, "%.95s", macros[i]);
		{ /* A set: the sorted duplicates dropped. */
			static char sorted[2048][96];
			char       *list[2048];
			for (int k = 0; k < nwant_e; k++)
				list[k] = want_e[k];
			qsort(list, (size_t)nwant_e, sizeof list[0], by_str);
			int w = 0;
			for (int k = 0; k < nwant_e; k++)
				if (!w || strcmp(sorted[w - 1], list[k])) {
					snprintf(sorted[w], 96, "%s", list[k]);
					w++;
				}
			nwant_e = w;
			for (int k = 0; k < w; k++)
				snprintf(want_e[k], 96, "%.95s", sorted[k]);
		}
		for (int a = 0; a < nwant_e; a++) {
			bool have = false;
			for (int k = 0; k < nhave_e; k++)
				if (!strcmp(have_e[k], want_e[a]))
					have = true;
			if (!have)
				problem("tools/abidump.c does not dump the constant %s",
						want_e[a]);
		}
		{
			char *list[1024];
			int   n = 0;
			for (int k = 0; k < nhave_e; k++) {
				bool want = false;
				for (int a = 0; a < nwant_e; a++)
					if (!strcmp(have_e[k], want_e[a]))
						want = true;
				if (!want)
					list[n++] = have_e[k];
			}
			qsort(list, (size_t)n, sizeof list[0], by_str);
			for (int k = 0; k < n; k++)
				problem("tools/abidump.c dumps the constant %s, which "
						"the headers do not declare", list[k]);
		}
	}

	for (int i = 0; i < nproblems && i < 2048; i++)
		fprintf(stderr, "check-abidump: %s\n", problems[i]);
	if (nproblems > 2048)
		fprintf(stderr, "check-abidump: and %d more\n", nproblems - 2048);
	if (nproblems)
		return 1;
	printf("abidump agrees: %d structs, %d fields, %d constants named.\n",
		   nstructs, nwant_f, nwant_e);
	return 0;
}
