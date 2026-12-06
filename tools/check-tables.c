/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The tables that have to agree and that no compiler compares, read as
 * text:
 *
 *   - every FnlKey has a row in evdev_keys.h (Wayland, X11, KMS), in
 *     win32.c's SC_PLAIN or SC_EXTENDED, in cocoa.m's MAC_KEYS, and a name
 *     in echo.c's KEY_NAMES -- or a key is unknown on one backend, or
 *     "unknown" to the harness;
 *   - every FnlEventType and FnlButton is named in echo.c, and every
 *     FnlCursor is mapped by each backend;
 *   - every FnlDrawState field is compared in fnl_draw_state_eq(), or a
 *     frame never re-records when that field alone changes.
 *
 *     build/<group>/<tree>/<variant>/check-tables
 *
 * build.sh runs it after every build that succeeds, beside the layering
 * check. Text and not a host tool because win32.c's and cocoa.m's tables
 * never compile for the machine that builds the others, and a cross build
 * runs nothing.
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

static void bad(const char *path)
{
	fprintf(stderr, "check-tables: cannot read %s\n", path);
	exit(1);
}

static char *read_file(const char *rel)
{
	char path[ROOT_MAX + 600];
	snprintf(path, sizeof path, "%s/%s", root, rel);
	FILE *f = fopen(path, "rb");
	if (!f)
		bad(rel);
	size_t cap = 65536, n = 0;
	char  *p   = malloc(cap);
	if (!p)
		bad(rel);
	for (;;) {
		if (n + 4096 + 1 > cap) {
			cap *= 2;
			char *q = realloc(p, cap);
			if (!q)
				bad(rel);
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

/* The block comments out, the shortest way to each close, as the
 * script takes them. */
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

/* A token of `text` from `at`: an FNL_ name has to start at a word
 * boundary, so the scan is over identifiers. Calls `fn` with each. */
typedef void (*NameFn)(const char *name, void *ctx);

static void each_fnl(const char *text, NameFn fn, void *ctx)
{
	const char *p = text;
	while (*p) {
		if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
			*p == '_') {
			const char *start = p;
			while (word_char(*p))
				p++;
			const size_t l = (size_t)(p - start);
			if (l > 4 && !strncmp(start, "FNL_", 4) &&
				((start[4] >= 'A' && start[4] <= 'Z') ||
				 (start[4] >= '0' && start[4] <= '9') ||
				 start[4] == '_')) {
				char name[256];
				snprintf(name, sizeof name, "%.*s",
						 (int)(l < sizeof name - 1 ? l : sizeof name - 1),
						 start);
				fn(name, ctx);
			}
		} else {
			p++;
		}
	}
}

typedef struct {
	char names[512][64];
	int  n;
} NameSet;

static void set_add(const char *name, void *ctx)
{
	NameSet *s = ctx;
	if (s->n < 512)
		snprintf(s->names[s->n++], 64, "%.63s", name);
}

static bool set_has(const NameSet *s, const char *name)
{
	for (int i = 0; i < s->n; i++)
		if (!strcmp(s->names[i], name))
			return true;
	return false;
}

/* An enum's members, in order, less a *_COUNT: the body between
 * `typedef enum {` and `} name;`. */
static void enum_members(const char *header, const char *name, NameSet *out)
{
	char tail[128];
	snprintf(tail, sizeof tail, "} %s;", name);
	const char *end = strstr(header, tail);
	if (!end) {
		fprintf(stderr, "check-tables: %s is not in the header\n", name);
		exit(1);
	}
	/* The last `typedef enum {` before it. */
	const char *start = NULL;
	for (const char *p = header; p && p < end;) {
		const char *q = strstr(p, "typedef enum {");
		if (!q || q >= end)
			break;
		start = q;
		p     = q + 1;
	}
	if (!start) {
		fprintf(stderr, "check-tables: %s has no typedef enum\n", name);
		exit(1);
	}
	char   *body = malloc((size_t)(end - start) + 1);
	snprintf(body, (size_t)(end - start) + 1, "%.*s",
			 (int)(end - start), start);
	char *clean = uncomment(body);
	free(body);
	if (!clean)
		exit(1);
	out->n = 0;
	each_fnl(clean, set_add, out);
	free(clean);
	/* Less a *_COUNT, as enum() leaves them out. */
	int w = 0;
	for (int i = 0; i < out->n; i++) {
		const size_t l = strlen(out->names[i]);
		if (l >= 6 && !strcmp(out->names[i] + l - 6, "_COUNT"))
			continue;
		if (w != i) {
			char tmp[64];
			snprintf(tmp, sizeof tmp, "%s", out->names[i]);
			snprintf(out->names[w], 64, "%s", tmp);
		}
		w++;
	}
	out->n = w;
}

/* The FNL_ names inside the initialiser that follows `start`: up to the
 * first "};". */
static void block(const char *rel, const char *start, NameSet *out)
{
	char   *text  = read_file(rel);
	char   *clean = uncomment(text);
	free(text);
	if (!clean)
		exit(1);
	char *at = strstr(clean, start);
	if (!at) {
		fprintf(stderr, "check-tables: %s has no %s\n", rel, start);
		exit(1);
	}
	at += strlen(start);
	char *end = strstr(at, "};");
	if (!end)
		end = at + strlen(at);
	char   save = *end;
	*end        = '\0';
	out->n      = 0;
	each_fnl(at, set_add, out);
	*end = save;
	free(clean);
}

static void names_of(const char *rel, NameSet *out)
{
	char   *text  = read_file(rel);
	char   *clean = uncomment(text);
	free(text);
	if (!clean)
		exit(1);
	out->n = 0;
	each_fnl(clean, set_add, out);
	free(clean);
}

/* FnlDrawState's fields, as draw_state_fields(): the last word of each
 * comma part of each declarator, arrays dropped. */
static void draw_state_fields(const char *app_h, NameSet *out)
{
	const char *end = strstr(app_h, "} FnlDrawState;");
	if (!end) {
		fprintf(stderr, "check-tables: FnlDrawState is not in app.h\n");
		exit(1);
	}
	const char *start = NULL;
	for (const char *p = app_h; p && p < end;) {
		const char *q = strstr(p, "typedef struct {");
		if (!q || q >= end)
			break;
		start = q;
		p     = q + 1;
	}
	if (!start) {
		fprintf(stderr, "check-tables: no FnlDrawState struct\n");
		exit(1);
	}
	const char *body = start + strlen("typedef struct {");
	char       *raw  = malloc((size_t)(end - body) + 1);
	if (!raw)
		exit(1);
	snprintf(raw, (size_t)(end - body) + 1, "%.*s", (int)(end - body),
			 body);
	char *copy = uncomment(raw);
	free(raw);
	if (!copy)
		exit(1);
	out->n = 0;
	/* Declarators at ';', arrays dropped, each comma part's last word. */
	char *decl = copy;
	while (decl && *decl) {
		char *semi = strchr(decl, ';');
		char *next = NULL;
		if (semi) {
			*semi = '\0';
			next  = semi + 1;
		}
		/* [ ... ] out. */
		char *d = decl;
		while (*d) {
			if (*d == '[') {
				char *close = strchr(d, ']');
				if (!close)
					break;
				memmove(d, close + 1, strlen(close + 1) + 1);
				continue;
			}
			d++;
		}
		/* Trim. */
		char *s = decl;
		while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
			s++;
		size_t l = strlen(s);
		while (l && (s[l - 1] == ' ' || s[l - 1] == '\t' ||
					 s[l - 1] == '\n' || s[l - 1] == '\r'))
			s[--l] = '\0';
		if (*s) {
			/* Split on ',': the last word of each part, stars off. */
			char *part = s;
			while (part) {
				char *comma = strchr(part, ',');
				if (comma)
					*comma = '\0';
				char *w = NULL;
				for (char *p = part; *p;) {
					while (*p == ' ' || *p == '\t' || *p == '\n' ||
						   *p == '\r')
						p++;
					if (!*p)
						break;
					w = p;
					while (*p && *p != ' ' && *p != '\t' && *p != '\n' &&
						   *p != '\r')
						p++;
				}
				if (w) {
					while (*w == '*')
						w++;
					if (out->n < 512)
						snprintf(out->names[out->n++], 64, "%s", w);
				}
				part = comma ? comma + 1 : NULL;
			}
		}
		decl = next;
	}
	free(copy);
}

/* Whether `text` holds "x->field" with a boundary after the name. */
static bool compares(const char *text, const char *prefix, const char *field)
{
	const size_t pl = strlen(prefix);
	const size_t fl = strlen(field);
	const char  *p  = text;
	while ((p = strstr(p, prefix)) != NULL) {
		if (!strncmp(p + pl, field, fl) && !word_char(p[pl + fl]))
			return true;
		p++;
	}
	return false;
}

static char  problems[512][512];
static int   nproblems;

__attribute__((format(printf, 1, 2)))
static void problem(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	if (nproblems < 512)
		vsnprintf(problems[nproblems], sizeof problems[0], fmt, ap);
	va_end(ap);
	nproblems++;
}

int main(int argc, char **argv)
{
	root_of(argc > 0 ? argv[0] : "check-tables");
	char *header_text = read_file("include/fenestal/fenestal.h");
	char *header      = uncomment(header_text);
	free(header_text);
	if (!header)
		return 1;

	NameSet keys;
	enum_members(header, "FnlKey", &keys);
	/* FNL_KEY_UNKNOWN is no key a backend maps. */
	{
		int w = 0;
		for (int i = 0; i < keys.n; i++) {
			if (!strcmp(keys.names[i], "FNL_KEY_UNKNOWN"))
				continue;
			if (w != i) {
				char tmp[64];
				snprintf(tmp, sizeof tmp, "%s", keys.names[i]);
				snprintf(keys.names[w], 64, "%s", tmp);
			}
			w++;
		}
		keys.n = w;
	}

	NameSet win32a, win32b, cocoa_keys, evdev, key_names;
	block("src/backend/win32/win32.c", "SC_PLAIN[]", &win32a);
	block("src/backend/win32/win32.c", "SC_EXTENDED[]", &win32b);
	block("src/backend/cocoa/cocoa.m", "MAC_KEYS[", &cocoa_keys);
	block("src/backend/evdev_keys.h", "EVDEV_KEYS[", &evdev);
	block("src/core/echo.c", "KEY_NAMES[]", &key_names);

	/* A key a platform cannot name, and why: macOS delivers its media
	 * keys as system-defined events, not keyDown. */
	const char *const aside_mac[] = { "FNL_KEY_VOLUME_DOWN",
									  "FNL_KEY_VOLUME_UP", "FNL_KEY_MUTE" };

	/* (where, its names -- two where the table is two --, the aside's
	 * names). */
	typedef struct {
		const char        *where;
		const NameSet     *have;
		const NameSet     *also;
		const char *const *aside;
		int                naside;
	} Table;
	const Table tables[] = {
		{ "src/backend/evdev_keys.h EVDEV_KEYS", &evdev, NULL, NULL, 0 },
		{ "src/backend/win32/win32.c SC_PLAIN/SC_EXTENDED", &win32a,
		  &win32b, NULL, 0 },
		{ "src/backend/cocoa/cocoa.m MAC_KEYS", &cocoa_keys, NULL, aside_mac,
		  3 },
		{ "src/core/echo.c KEY_NAMES", &key_names, NULL, NULL, 0 },
	};
	for (size_t t = 0; t < sizeof tables / sizeof tables[0]; t++) {
		for (int k = 0; k < keys.n; k++) {
			bool have = set_has(tables[t].have, keys.names[k]) ||
						(tables[t].also &&
						 set_has(tables[t].also, keys.names[k]));
			bool aside = false;
			for (int a = 0; a < tables[t].naside; a++)
				if (!strcmp(tables[t].aside[a], keys.names[k]))
					aside = true;
			if (!have && !aside)
				problem("%s has no row for %s", tables[t].where,
						keys.names[k]);
		}
	}

	NameSet echo_names;
	names_of("src/core/echo.c", &echo_names);
	const char *const kinds[] = { "FnlEventType", "FnlButton" };
	for (int k = 0; k < 2; k++) {
		NameSet members;
		enum_members(header, kinds[k], &members);
		for (int i = 0; i < members.n; i++)
			if (!set_has(&echo_names, members.names[i]))
				problem("src/core/echo.c does not name %s %s", kinds[k],
						members.names[i]);
	}
	/* The cursor mapping itself, read from the table that does it. */
	const struct {
		const char *backend;
		const char *table;
	} cursors[] = {
		{ "src/backend/wayland/wayland.c",
		  "static const uint32_t CALLER_SHAPES[] = {" },
		{ "src/backend/x11/x11.c",
		  "static const X11Cursor CALLER_CURSORS[] = {" },
		{ "src/backend/win32/win32.c",
		  "static const WORD CALLER_CURSORS[] = {" },
		{ "src/backend/kms/kms.c",
		  "static const KmsGlyph CALLER_GLYPHS[] = {" },
	};
	NameSet cursor_members;
	enum_members(header, "FnlCursor", &cursor_members);
	free(header);
	for (size_t c = 0; c < sizeof cursors / sizeof cursors[0]; c++) {
		NameSet have;
		block(cursors[c].backend, cursors[c].table, &have);
		for (int i = 0; i < cursor_members.n; i++)
			if (!set_has(&have, cursor_members.names[i]))
				problem("%s does not map FnlCursor %s", cursors[c].backend,
						cursor_members.names[i]);
	}
	NameSet cocoa_names;
	names_of("src/backend/cocoa/cocoa.m", &cocoa_names);
	for (int i = 0; i < cursor_members.n; i++)
		if (!set_has(&cocoa_names, cursor_members.names[i]))
			problem("src/backend/cocoa/cocoa.m does not map FnlCursor %s",
					cursor_members.names[i]);

	/* FnlDrawState against fnl_draw_state_eq(). */
	char *app_h = read_file("src/core/app.h");
	{
		const char *at = strstr(app_h, "static inline bool fnl_draw_state_eq(");
		const char *end = at ? strstr(at, "\n}") : NULL;
		if (!at || !end) {
			fprintf(stderr, "check-tables: fnl_draw_state_eq is not in "
							"app.h\n");
			return 1;
		}
		char *eq = malloc((size_t)(end - at) + 1);
		snprintf(eq, (size_t)(end - at) + 1, "%.*s", (int)(end - at), at);
		NameSet fields;
		draw_state_fields(app_h, &fields);
		for (int i = 0; i < fields.n; i++)
			if (!compares(eq, "x->", fields.names[i]) ||
				!compares(eq, "y->", fields.names[i]))
				problem("fnl_draw_state_eq() does not compare "
						"FnlDrawState::%s", fields.names[i]);
		free(eq);
	}
	free(app_h);

	for (int i = 0; i < nproblems && i < 512; i++)
		fprintf(stderr, "check-tables: %s\n", problems[i]);
	if (nproblems > 512)
		fprintf(stderr, "check-tables: and %d more\n", nproblems - 512);
	if (nproblems)
		return 1;
	printf("tables agree: %d keys on five backends, every event, button, "
		   "cursor and draw-state field accounted for.\n",
		   keys.n);
	return 0;
}
