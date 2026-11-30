/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A fenestal-bench/1 record checked against the schema: see benchcheck.h.
 * The schema's keywords are the ones check.py reads, in the same order, so
 * a record that fits there fits here; the `pattern`s are searched by the
 * reader below, which knows the forms the schema uses (anchors, classes,
 * repeats counted and greedy, groups with alternatives) and says so where
 * it meets one it does not.
 */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "benchcheck.h"
#include "json.h"

/* ---- the little pattern reader ------------------------------------------ */

#define RE_ITEMS 24
#define RE_ALTS  16
#define RE_DEPTH 8

typedef struct Re Re;
typedef struct {
	Re  *atom;
	int  min, max; /* max < 0: as many as the text allows */
} RItem;
typedef struct {
	int   n;
	RItem items[RE_ITEMS];
} RSeq;
struct Re {
	char          kind; /* 'l' literal, '.' any, 'c' class, 'g' group,
						   '^' and '$' the anchors */
	char          ch;
	bool          neg;
	unsigned char set[32];
	int           nalts;
	RSeq          alts[RE_ALTS];
};

typedef struct {
	const char *p;
	bool        bad;
	int         depth;
	int         recycled; /* the pool's next atom at this level */
} RParse;

/* Atoms are taken from a per-parse pool, never freed: a pattern is parsed
 * once and the arena is the stack's. */
static Re  g_pool[4096];
static int g_pool_at;

static Re *atom_new(RParse *r)
{
	if (g_pool_at >= 4096) {
		r->bad = true;
		return NULL;
	}
	Re *a = &g_pool[g_pool_at++];
	memset(a, 0, sizeof *a);
	return a;
}

static bool set_add(unsigned char set[32], unsigned c)
{
	set[c >> 3] |= (unsigned char)(1u << (c & 7));
	return true;
}

static void set_range(unsigned char set[32], unsigned lo, unsigned hi)
{
	for (unsigned c = lo; c <= hi && c < 256; c++)
		set_add(set, c);
}

static bool parse_seq(RParse *r, RSeq *s, bool in_group);

/* One atom, its quantifier read after it. */
static bool parse_item(RParse *r, RItem *it)
{
	if (++r->depth > RE_DEPTH) {
		r->bad = true;
		return false;
	}
	Re  *a = atom_new(r);
	bool anchored = false;
	if (!a)
		return false;
	const char c = *r->p;
	if (c == '^' || c == '$') {
		a->kind  = c;
		r->p++;
		anchored = true;
	} else if (c == '(') {
		a->kind = 'g';
		r->p++;
		do {
			if (a->nalts >= RE_ALTS || !parse_seq(r, &a->alts[a->nalts++],
												  true))
				goto bad;
			if (*r->p == '|')
				r->p++;
			else
				break;
		} while (*r->p);
		if (*r->p != ')')
			goto bad;
		r->p++;
	} else if (c == '[') {
		a->kind = 'c';
		r->p++;
		if (*r->p == '^') {
			a->neg = true;
			r->p++;
		}
		if (*r->p == ']') {
			set_add(a->set, ']');
			r->p++;
		}
		while (*r->p && *r->p != ']') {
			unsigned lo = (unsigned char)*r->p++;
			if (lo == '\\' && *r->p) {
				const char e = *r->p++;
				if (e == 'd')
					set_range(a->set, '0', '9');
				else if (e == 'w') {
					set_range(a->set, '0', '9');
					set_range(a->set, 'a', 'z');
					set_range(a->set, 'A', 'Z');
					set_add(a->set, '_');
				} else if (e == 's') {
					set_add(a->set, ' ');
					set_add(a->set, '\t');
					set_add(a->set, '\n');
					set_add(a->set, '\r');
				} else
					set_add(a->set, e);
				continue;
			}
			if (*r->p == '-' && r->p[1] && r->p[1] != ']') {
				r->p++;
				const unsigned hi = (unsigned char)*r->p++;
				set_range(a->set, lo, hi);
			} else
				set_add(a->set, lo);
		}
		if (*r->p != ']')
			goto bad;
		r->p++;
	} else if (c == '.') {
		a->kind = '.';
		r->p++;
	} else if (c == '\\') {
		r->p++;
		const char e = *r->p;
		if (!e)
			goto bad;
		a->kind = 'l';
		if (e == 'd') {
			a->kind = 'c';
			set_range(a->set, '0', '9');
		} else if (e == 'w') {
			a->kind = 'c';
			set_range(a->set, '0', '9');
			set_range(a->set, 'a', 'z');
			set_range(a->set, 'A', 'Z');
			set_add(a->set, '_');
		} else if (e == 's') {
			a->kind = 'c';
			set_add(a->set, ' ');
			set_add(a->set, '\t');
			set_add(a->set, '\n');
			set_add(a->set, '\r');
		} else
			a->ch = e;
		r->p++;
	} else if (c == '\0' || c == '|' || c == ')') {
		goto bad;
	} else {
		a->kind = 'l';
		a->ch   = c;
		r->p++;
	}
	if (anchored) {
		it->min = it->max = 1;
		it->atom          = a;
		r->depth--;
		return true;
	}
	/* The quantifier. */
	it->min = it->max = 1;
	if (*r->p == '+') {
		it->min = 1;
		it->max = -1;
		r->p++;
	} else if (*r->p == '*') {
		it->min = 0;
		it->max = -1;
		r->p++;
	} else if (*r->p == '?') {
		it->min = 0;
		it->max = 1;
		r->p++;
	} else if (*r->p == '{') {
		char *end = NULL;
		r->p++;
		long lo = strtol(r->p, &end, 10);
		if (end == r->p || lo < 0 || lo > 1000)
			goto bad;
		r->p      = end;
		long hi   = lo;
		if (*r->p == ',') {
			r->p++;
			if (*r->p == '}') {
				hi = -1;
			} else {
				hi = strtol(r->p, &end, 10);
				if (end == r->p || hi < lo || hi > 1000)
					goto bad;
				r->p = end;
			}
		}
		if (*r->p != '}')
			goto bad;
		r->p++;
		it->min = (int)lo;
		it->max = (int)hi;
	}
	it->atom  = a;
	r->depth--;
	return true;
bad:
	r->bad = true;
	r->depth--;
	return false;
}

static bool parse_seq(RParse *r, RSeq *s, bool in_group)
{
	for (;;) {
		if (!*r->p || (in_group && *r->p == ')'))
			return true;
		if (*r->p == '|' && in_group)
			return true;
		if (s->n >= RE_ITEMS) {
			r->bad = true;
			return false;
		}
		if (!parse_item(r, &s->items[s->n++]))
			return false;
	}
}

static bool m_items(const RSeq *s, int i, const char *t, int len, int k,
					int *endk);

static bool m_atom(const Re *a, const char *t, int len, int k, int *nk)
{
	switch (a->kind) {
	case 'l':
		if (k < len && t[k] == a->ch) {
			*nk = k + 1;
			return true;
		}
		return false;
	case '.':
		if (k < len) {
			*nk = k + 1;
			return true;
		}
		return false;
	case 'c': {
		if (k >= len)
			return false;
		const unsigned c = (unsigned char)t[k];
		const bool     in = (a->set[c >> 3] >> (c & 7)) & 1;
		if (in != a->neg) {
			*nk = k + 1;
			return true;
		}
		return false;
	}
	case '^':
		*nk = k;
		return k == 0;
	case '$':
		*nk = k;
		return k == len;
	case 'g':
		/* The first alternative that matches fits: the schema's groups
		 * are alternatives of literals, and its anchors decide after. */
		for (int i = 0; i < a->nalts; i++)
			if (m_items(&a->alts[i], 0, t, len, k, nk))
				return true;
		return false;
	default: return false;
	}
}

/* The items from `i` on, the text at `k`: whether some end of the text
 * matches, greedy repeats tried first and a shorter one after. */
static bool m_items(const RSeq *s, int i, const char *t, int len, int k,
					int *endk)
{
	if (i == s->n) {
		*endk = k;
		return true;
	}
	const RItem *it = &s->items[i];
	/* An anchor takes no room of the text and is never quantified. */
	if (it->atom->kind == '^' || it->atom->kind == '$') {
		int nk = k;
		if (!m_atom(it->atom, t, len, k, &nk))
			return false;
		return m_items(s, i + 1, t, len, nk, endk);
	}
	int max = it->max < 0 ? len - k : it->max;
	if (max > len - k)
		max = len - k;
	for (int c = max; c >= it->min; c--) {
		int  pos = k;
		bool ok  = true;
		for (int j = 0; j < c && ok; j++)
			ok = m_atom(it->atom, t, len, pos, &pos);
		if (!ok)
			continue;
		if (m_items(s, i + 1, t, len, pos, endk))
			return true;
	}
	return false;
}

/* Whether `pattern` is found in `text` -- Python's re.search -- or -1
 * where the pattern is not one this reader knows. */
static int re_matches(const char *pattern, const char *text)
{
	RParse r = { pattern, false, 0, 0 };
	/* The atoms' pool is one pattern's: a match parses its pattern afresh. */
	g_pool_at = 0;
	RSeq   s;
	memset(&s, 0, sizeof s);
	if (!parse_seq(&r, &s, false) || r.bad || *r.p)
		return -1;
	const int len = (int)strlen(text);
	for (int start = 0; start <= len; start++) {
		int e = 0;
		if (m_items(&s, 0, text, len, start, &e))
			return 1;
	}
	return 0;
}

/* ---- the schema walker -------------------------------------------------- */

struct BenchSchema {
	JVal *root;
};

typedef struct {
	const JVal *root;
	Str        *out;
} Ctx;

/* The string cut back to `n`, as it stood: an anyOf trial undone. */
static void str_cut(Str *s, size_t n)
{
	s->n = n;
	if (s->p)
		s->p[n] = '\0';
}

/* Whether two values are equal, as Python's == has it: numbers by value,
 * booleans only for booleans. */
static bool jequal(const JVal *a, const JVal *b)
{
	if (!a || !b)
		return false;
	if (a->kind == JNUM && b->kind == JNUM)
		return a->num == b->num;
	if (a->kind != b->kind)
		return false;
	switch (a->kind) {
	case JNULL: return true;
	case JBOOL: return a->b == b->b;
	case JNUM: return a->num == b->num;
	case JSTR: return !strcmp(a->str, b->str);
	case JARR:
	case JOBJ: {
		if (a->n != b->n)
			return false;
		for (int i = 0; i < a->n; i++) {
			if (!jequal(a->items[i], b->items[i]))
				return false;
			if (a->kind == JOBJ && strcmp(a->keys[i], b->keys[i]))
				return false;
		}
		return true;
	}
	}
	return false;
}

/* A value as Python's repr would say it, for a message: strings in single
 * quotes, numbers as they read, and a composite elided, which a message
 * says only of a value that was not the scalar the schema wanted. */
static void repr(Str *s, const JVal *v)
{
	if (!v) {
		str_adds(s, "None");
		return;
	}
	switch (v->kind) {
	case JNULL: str_adds(s, "None"); break;
	case JBOOL: str_adds(s, v->b ? "True" : "False"); break;
	case JNUM:
		if (v->is_int && fabs(v->num) < 9e15)
			str_addf(s, "%lld", (long long)v->num);
		else
			str_addf(s, "%.17g", v->num);
		break;
	case JSTR:
		str_addc(s, '\'');
		for (const char *p = v->str; *p; p++) {
			if (*p == '\'' || *p == '\\')
				str_addc(s, '\\');
			str_addc(s, *p);
		}
		str_addc(s, '\'');
		break;
	case JARR: str_adds(s, "[...]"); break;
	case JOBJ: str_adds(s, "{...}"); break;
	}
}

/* A string's own text, as Python's str() has it for the enum's join. */
static void strs(Str *s, const JVal *v)
{
	if (!v) {
		str_adds(s, "None");
		return;
	}
	switch (v->kind) {
	case JNULL: str_adds(s, "None"); break;
	case JBOOL: str_adds(s, v->b ? "True" : "False"); break;
	case JNUM:
		if (v->is_int && fabs(v->num) < 9e15)
			str_addf(s, "%lld", (long long)v->num);
		else
			str_addf(s, "%.17g", v->num);
		break;
	case JSTR: str_adds(s, v->str); break;
	default: repr(s, v); break;
	}
}

static const JVal *resolve(const JVal *root, const char *ref)
{
	if (strncmp(ref, "#/", 2))
		return NULL;
	const JVal *node = root;
	const char *p    = ref + 2;
	while (*p) {
		char key[128];
		size_t l = strcspn(p, "/");
		if (l >= sizeof key)
			return NULL;
		memcpy(key, p, l);
		key[l] = '\0';
		node   = json_get(node, key);
		if (!node)
			return NULL;
		p += l;
		if (*p == '/')
			p++;
	}
	return node;
}

static bool type_ok(const char *kind, const JVal *v)
{
	if (!strcmp(kind, "object"))
		return v && v->kind == JOBJ;
	if (!strcmp(kind, "array"))
		return v && v->kind == JARR;
	if (!strcmp(kind, "string"))
		return v && v->kind == JSTR;
	if (!strcmp(kind, "boolean"))
		return v && v->kind == JBOOL;
	if (!strcmp(kind, "null"))
		return v && v->kind == JNULL;
	if (!strcmp(kind, "integer"))
		return v && v->kind == JNUM && v->is_int;
	if (!strcmp(kind, "number"))
		return v && v->kind == JNUM;
	return false;
}

static const char *py_type(const JVal *v)
{
	if (!v)
		return "NoneType";
	switch (v->kind) {
	case JNULL: return "NoneType";
	case JBOOL: return "bool";
	case JNUM: return v->is_int ? "int" : "float";
	case JSTR: return "str";
	case JARR: return "list";
	case JOBJ: return "dict";
	}
	return "?";
}

static void check(Ctx *c, const JVal *schema, const JVal *v, const char *where);

/* How nearly `value` is of the form `option`: how deep its problems lie,
 * then how many of the form's required keys it has. */
static void likeness(const JVal *root, const JVal *option, const JVal *v,
					 const Str *trial, int *depth, int *keys)
{
	while (option && option->kind == JOBJ) {
		const JVal *ref = json_get(option, "$ref");
		if (!ref || ref->kind != JSTR)
			break;
		option = resolve(root, ref->str);
	}
	*depth = 0;
	const char *p = trial->p ? trial->p : "";
	while (*p && *p != '\n') {
		const char *colon = strchr(p, ':');
		const char *nl    = strchr(p, '\n');
		if (!colon || (nl && colon > nl))
			break;
		const int d = (int)(colon - p);
		if (d > *depth)
			*depth = d;
		p = nl ? nl + 1 : p + strlen(p);
	}
	*keys = 0;
	if (v && v->kind == JOBJ) {
		const JVal *req = json_get(option, "required");
		for (int i = 0; req && i < req->n; i++)
			if (json_get(v, json_at(req, i)->str))
				(*keys)++;
	}
}

static void check(Ctx *c, const JVal *schema, const JVal *v, const char *where)
{
	if (!schema || schema->kind != JOBJ)
		return;
	const JVal *ref = json_get(schema, "$ref");
	if (ref && ref->kind == JSTR) {
		check(c, resolve(c->root, ref->str), v, where);
		return;
	}
	const JVal *anyof = json_get(schema, "anyOf");
	if (anyof && anyof->kind == JARR) {
		/* A form that fits is the answer; none fitting, the form closest
		 * to it says why -- its problems deepest in the document, then
		 * the one whose required keys the value has most of. */
		for (int i = 0; i < anyof->n; i++) {
			const size_t had = c->out->n;
			check(c, json_at(anyof, i), v, where);
			if (c->out->n == had)
				return;
			str_cut(c->out, had);
		}
		int best_depth = -1, best_keys = -1;
		Str best       = { 0 };
		for (int i = 0; i < anyof->n; i++) {
			Str trial = { 0 };
			Ctx tc    = { c->root, &trial };
			int depth = 0, keys = 0;
			check(&tc, json_at(anyof, i), v, where);
			likeness(c->root, json_at(anyof, i), v, &trial, &depth, &keys);
			if (depth > best_depth ||
				(depth == best_depth && keys > best_keys)) {
				best_depth = depth;
				best_keys  = keys;
				str_free(&best);
				if (trial.p)
					str_adds(&best, trial.p);
			}
			str_free(&trial);
		}
		if (best.p)
			str_adds(c->out, best.p);
		str_free(&best);
		return;
	}
	const JVal *kconst = json_get(schema, "const");
	if (kconst && !jequal(v, kconst)) {
		str_addf(c->out, "%s: is ", where);
		repr(c->out, v);
		str_adds(c->out, ", not ");
		repr(c->out, kconst);
		str_addc(c->out, '\n');
	}
	const JVal *kenum = json_get(schema, "enum");
	if (kenum && kenum->kind == JARR) {
		bool in = false;
		for (int i = 0; i < kenum->n && !in; i++)
			in = jequal(v, kenum->items[i]);
		if (!in) {
			str_addf(c->out, "%s: is ", where);
			repr(c->out, v);
			str_adds(c->out, ", not one of ");
			for (int i = 0; i < kenum->n; i++) {
				if (i)
					str_adds(c->out, ", ");
				strs(c->out, kenum->items[i]);
			}
			str_addc(c->out, '\n');
		}
	}
	const JVal *ktype = json_get(schema, "type");
	if (ktype) {
		bool ok = false;
		if (ktype->kind == JSTR)
			ok = type_ok(ktype->str, v);
		else if (ktype->kind == JARR)
			for (int i = 0; i < ktype->n && !ok; i++)
				ok = type_ok(json_at(ktype, i)->str, v);
		if (!ok) {
			str_addf(c->out, "%s: is %s, not ", where, py_type(v));
			if (ktype->kind == JSTR)
				str_adds(c->out, ktype->str);
			else
				for (int i = 0; i < ktype->n; i++) {
					if (i)
						str_adds(c->out, " or ");
					str_adds(c->out, json_at(ktype, i)->str);
				}
			str_addc(c->out, '\n');
			return;
		}
	}
	const JVal *kpat = json_get(schema, "pattern");
	if (v && v->kind == JSTR && kpat && kpat->kind == JSTR) {
		const int m = re_matches(kpat->str, v->str);
		if (m < 0) {
			str_addf(c->out,
					 "%s: the schema's pattern %s is not one this reader "
					 "knows\n",
					 where, kpat->str);
			return;
		}
		if (!m) {
			str_addf(c->out, "%s: ", where);
			repr(c->out, v);
			str_addf(c->out, " does not match %s\n", kpat->str);
		}
	}
	const JVal *kmin = json_get(schema, "minimum");
	if (v && v->kind == JNUM && kmin && kmin->kind == JNUM &&
		v->num < kmin->num) {
		str_addf(c->out, "%s: ", where);
		repr(c->out, v);
		str_adds(c->out, " is below ");
		repr(c->out, kmin);
		str_addc(c->out, '\n');
	}
	if (v && v->kind == JOBJ) {
		const JVal *req = json_get(schema, "required");
		for (int i = 0; req && i < req->n; i++) {
			const JVal *k = json_at(req, i);
			if (k && k->kind == JSTR && !json_get(v, k->str)) {
				str_addf(c->out, "%s: no ", where);
				repr(c->out, k);
				str_addc(c->out, '\n');
			}
		}
		const JVal *props = json_get(schema, "properties");
		const JVal *names = json_get(schema, "propertyNames");
		const JVal *extra = json_get(schema, "additionalProperties");
		for (int i = 0; i < v->n; i++) {
			const char *key = v->keys[i];
			const JVal *sub = json_get(props, key);
			if (names) {
				JVal kk = { 0 };
				kk.kind = JSTR;
				kk.str  = (char *)key;
				Str  kb = { 0 };
				char w[400];
				repr(&kb, &kk);
				snprintf(w, sizeof w, "%s key %.250s", where,
						 kb.p ? kb.p : key);
				str_free(&kb);
				check(c, names, &kk, w);
			}
			if (sub) {
				char w[300];
				snprintf(w, sizeof w, "%s.%.240s", where, key);
				check(c, sub, v->items[i], w);
			} else if (extra && extra->kind == JOBJ) {
				char w[300];
				snprintf(w, sizeof w, "%s.%.240s", where, key);
				check(c, extra, v->items[i], w);
			}
		}
	}
	const JVal *kitems = json_get(schema, "items");
	if (v && v->kind == JARR && kitems) {
		for (int i = 0; i < v->n; i++) {
			char w[300];
			snprintf(w, sizeof w, "%s[%d]", where, i);
			check(c, kitems, v->items[i], w);
		}
	}
}

/* ---- what a schema cannot say ------------------------------------------- */

static bool falsy(const JVal *v)
{
	if (!v)
		return true;
	switch (v->kind) {
	case JNULL: return true;
	case JBOOL: return !v->b;
	case JNUM: return v->num == 0;
	case JSTR: return !v->str[0];
	case JARR:
	case JOBJ: return v->n == 0;
	}
	return false;
}

BenchSchema *benchcheck_load(const char *path, char *err, size_t en)
{
	FILE *f = fopen(path, "r");
	if (!f) {
		snprintf(err, en, "no schema at %s", path);
		return NULL;
	}
	char  *text = NULL;
	size_t n = 0, cap = 0;
	for (;;) {
		if (n + 4096 + 1 > cap) {
			cap = cap ? cap * 2 : 65536;
			char *t = realloc(text, cap);
			if (!t) {
				free(text);
				fclose(f);
				snprintf(err, en, "out of memory");
				return NULL;
			}
			text = t;
		}
		const size_t got = fread(text + n, 1, 4096, f);
		n += got;
		if (got < 4096)
			break;
	}
	fclose(f);
	if (!text) {
		snprintf(err, en, "no schema text");
		return NULL;
	}
	text[n] = '\0';
	JVal *root = json_parse(text, err, en);
	free(text);
	if (!root)
		return NULL;
	BenchSchema *s = calloc(1, sizeof *s);
	if (!s) {
		json_free(root);
		snprintf(err, en, "out of memory");
		return NULL;
	}
	s->root = root;
	return s;
}

void benchcheck_free(BenchSchema *s)
{
	if (!s)
		return;
	json_free(s->root);
	free(s);
}

bool benchcheck(BenchSchema *s, const char *text, Str *out, char *err,
				size_t en)
{
	JVal *doc = json_parse(text, err, en);
	if (!doc)
		return false;
	Ctx c = { s->root, out };
	check(&c, s->root, doc, "record");
	if (out->n) {
		json_free(doc);
		return true;
	}
	/* A row as wide as its columns. */
	static const char *const TABLES[] = { "series", "frames", "library_frames",
										  "shown_frames" };
	for (size_t t = 0; t < sizeof TABLES / sizeof TABLES[0]; t++) {
		const JVal *table = json_get(doc, TABLES[t]);
		if (falsy(table) || table->kind != JOBJ)
			continue;
		const JVal *cols = json_get(table, "columns");
		const JVal *rows = json_get(table, "rows");
		const int   width = cols && cols->kind == JARR ? cols->n : 0;
		for (int i = 0; rows && i < rows->n; i++) {
			const JVal *row = json_at(rows, i);
			const int   have = row && row->kind == JARR ? row->n : 0;
			if (have != width)
				str_addf(out, "record.%s.rows[%d]: %d values for %d "
							  "columns\n",
						 TABLES[t], i, have, width);
		}
	}
	/* A status that agrees with its reasons. */
	const JVal *run    = json_get(doc, "run");
	const JVal *status = json_get(run, "status");
	const JVal *why    = json_get(run, "invalid_reasons");
	const char *st     = status && status->kind == JSTR ? status->str : "";
	const bool  invalid = why && why->n > 0 && !falsy(why);
	if (!strcmp(st, "complete") && invalid)
		str_adds(out, "record.run: complete, with reasons it is invalid\n");
	if (!strcmp(st, "invalid") && !invalid)
		str_adds(out, "record.run: invalid, with no reason given\n");
	json_free(doc);
	return true;
}
