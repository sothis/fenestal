/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The JSON document: see json.h.
 */
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"

#define DEPTH_MAX 128

typedef struct {
	const char *p;
	int         depth;
} P;

static void skip_ws(P *s)
{
	while (*s->p == ' ' || *s->p == '\t' || *s->p == '\n' || *s->p == '\r')
		s->p++;
}

static JVal *value(P *s, char *err, size_t en);

static void fail(char *err, size_t en, const char *what)
{
	snprintf(err, en, "%s", what);
}

static bool putc_utf8(char **out, size_t *o, size_t max, unsigned v)
{
	if (v < 0x80) {
		if (*o + 1 >= max)
			return false;
		(*out)[(*o)++] = (char)v;
	} else if (v < 0x800) {
		if (*o + 2 >= max)
			return false;
		(*out)[(*o)++] = (char)(0xC0 | (v >> 6));
		(*out)[(*o)++] = (char)(0x80 | (v & 0x3F));
	} else {
		if (*o + 3 >= max)
			return false;
		(*out)[(*o)++] = (char)(0xE0 | (v >> 12));
		(*out)[(*o)++] = (char)(0x80 | ((v >> 6) & 0x3F));
		(*out)[(*o)++] = (char)(0x80 | (v & 0x3F));
	}
	return true;
}

/* A string, its escapes put back: the bytes of a UTF-8 document pass
 * through, \uXXXX into UTF-8. */
static char *string(P *s, char *err, size_t en)
{
	if (*s->p != '"') {
		fail(err, en, "expected a string");
		return NULL;
	}
	const char *start = ++s->p;
	/* No escape is shorter than what it stands for, so the body is no longer
	 * than its own text, up to the quote that ends it. */
	const char *stop = start;
	while (*stop && *stop != '"')
		stop += *stop == '\\' && stop[1] ? 2 : 1;
	const size_t cap = (size_t)(stop - start) + 1;
	char        *out = malloc(cap);
	if (!out) {
		fail(err, en, "out of memory");
		return NULL;
	}
	size_t o = 0;
	while (*s->p && *s->p != '"') {
		char c = *s->p++;
		if (c != '\\') {
			if (o + 1 >= cap)
				goto bad;
			out[o++] = c;
			continue;
		}
		c = *s->p++;
		switch (c) {
		case '"': c = '"'; break;
		case '\\': c = '\\'; break;
		case '/': c = '/'; break;
		case 'b': c = '\b'; break;
		case 'f': c = '\f'; break;
		case 'n': c = '\n'; break;
		case 'r': c = '\r'; break;
		case 't': c = '\t'; break;
		case 'u': {
			unsigned v = 0;
			for (int i = 0; i < 4; i++) {
				const char h = *s->p++;
				if (!isxdigit((unsigned char)h))
					goto bad;
				v = v * 16 +
					(unsigned)(isdigit((unsigned char)h)
								   ? h - '0'
								   : tolower((unsigned char)h) - 'a' + 10);
			}
			if (!putc_utf8(&out, &o, cap, v))
				goto bad;
			continue;
		}
		default: goto bad;
		}
		if (o + 1 >= cap)
			goto bad;
		out[o++] = c;
	}
	if (*s->p != '"')
		goto bad;
	s->p++;
	out[o] = '\0';
	return out;
bad:
	free(out);
	fail(err, en, "a string that does not close or escapes what it cannot");
	return NULL;
}

static JVal *mk(JKind k)
{
	JVal *v = calloc(1, sizeof *v);
	if (v)
		v->kind = k;
	return v;
}

static bool push(JVal *v, char *key, JVal *item)
{
	JVal **items = realloc(v->items, sizeof(JVal *) * ((size_t)v->n + 1));
	if (!items)
		return false;
	v->items = items;
	if (v->kind == JOBJ) {
		char **keys = realloc(v->keys, sizeof(char *) * ((size_t)v->n + 1));
		if (!keys)
			return false;
		v->keys          = keys;
		v->keys[v->n]    = key;
	} else {
		free(key);
	}
	v->items[v->n++] = item;
	return true;
}

/* A member: the last of a repeated key wins. */
static bool push_member(JVal *obj, char *key, JVal *item)
{
	for (int i = 0; i < obj->n; i++)
		if (!strcmp(obj->keys[i], key)) {
			json_free(obj->items[i]);
			obj->items[i] = item;
			free(key);
			return true;
		}
	return push(obj, key, item);
}

static JVal *object(P *s, char *err, size_t en)
{
	JVal *o = mk(JOBJ);
	if (!o) {
		fail(err, en, "out of memory");
		return NULL;
	}
	s->p++; /* '{' */
	skip_ws(s);
	if (*s->p == '}') {
		s->p++;
		return o;
	}
	for (;;) {
		skip_ws(s);
		char *key = string(s, err, en);
		if (!key)
			goto bad;
		skip_ws(s);
		if (*s->p != ':') {
			free(key);
			fail(err, en, "expected ':'");
			goto bad;
		}
		s->p++;
		skip_ws(s);
		JVal *v = value(s, err, en);
		if (!v) {
			free(key);
			goto bad;
		}
		if (!push_member(o, key, v)) {
			free(key);
			json_free(v);
			fail(err, en, "out of memory");
			goto bad;
		}
		skip_ws(s);
		if (*s->p == ',') {
			s->p++;
			continue;
		}
		if (*s->p == '}') {
			s->p++;
			return o;
		}
		fail(err, en, "expected ',' or '}'");
		goto bad;
	}
bad:
	json_free(o);
	return NULL;
}

static JVal *array(P *s, char *err, size_t en)
{
	JVal *a = mk(JARR);
	if (!a) {
		fail(err, en, "out of memory");
		return NULL;
	}
	s->p++; /* '[' */
	skip_ws(s);
	if (*s->p == ']') {
		s->p++;
		return a;
	}
	for (;;) {
		skip_ws(s);
		JVal *v = value(s, err, en);
		if (!v)
			goto bad;
		if (!push(a, NULL, v)) {
			json_free(v);
			fail(err, en, "out of memory");
			goto bad;
		}
		skip_ws(s);
		if (*s->p == ',') {
			s->p++;
			continue;
		}
		if (*s->p == ']') {
			s->p++;
			return a;
		}
		fail(err, en, "expected ',' or ']'");
		goto bad;
	}
bad:
	json_free(a);
	return NULL;
}

static const char *digits_end(const char *p)
{
	while (isdigit((unsigned char)*p))
		p++;
	return p;
}

/* Where the grammar's number at `p` ends, `p` itself where it has none:
 * strtod() takes hex, inf, a leading '+' or '.', "5." and "01" as well. */
static const char *number_end(const char *p)
{
	const char *q = p + (*p == '-'), *d = digits_end(q);
	if (d == q)
		return p;
	q = *q == '0' ? q + 1 : d;
	if (*q == '.') {
		d = digits_end(q + 1);
		if (d == q + 1)
			return p;
		q = d;
	}
	if (*q == 'e' || *q == 'E') {
		q += q[1] == '+' || q[1] == '-' ? 2 : 1;
		d = digits_end(q);
		if (d == q)
			return p;
		q = d;
	}
	return q;
}

static JVal *number(P *s, char *err, size_t en)
{
	const char *at = s->p;
	char       *end = NULL;
	const double v  = strtod(at, &end);
	if (end == at) {
		fail(err, en, "expected a value");
		return NULL;
	}
	if (end != number_end(at) || !isfinite(v)) {
		fail(err, en, "a number JSON does not have");
		return NULL;
	}
	bool is_int = true;
	for (const char *q = at; q < end; q++)
		if (*q == '.' || *q == 'e' || *q == 'E')
			is_int = false;
	JVal *j = mk(JNUM);
	if (!j) {
		fail(err, en, "out of memory");
		return NULL;
	}
	j->num    = v;
	j->is_int = is_int;
	s->p      = end;
	return j;
}

static JVal *value(P *s, char *err, size_t en)
{
	skip_ws(s);
	if (++s->depth > DEPTH_MAX) {
		fail(err, en, "nested deeper than the reader goes");
		return NULL;
	}
	JVal *v = NULL;
	if (*s->p == '{')
		v = object(s, err, en);
	else if (*s->p == '[')
		v = array(s, err, en);
	else if (*s->p == '"') {
		v = mk(JSTR);
		if (!v)
			fail(err, en, "out of memory");
		else if (!(v->str = string(s, err, en))) {
			json_free(v);
			v = NULL;
		}
	} else if (!strncmp(s->p, "true", 4)) {
		if ((v = mk(JBOOL))) {
			v->b = true;
			s->p += 4;
		} else
			fail(err, en, "out of memory");
	} else if (!strncmp(s->p, "false", 5)) {
		if ((v = mk(JBOOL))) {
			v->b = false;
			s->p += 5;
		} else
			fail(err, en, "out of memory");
	} else if (!strncmp(s->p, "null", 4)) {
		if (!(v = mk(JNULL)))
			fail(err, en, "out of memory");
		s->p += 4;
	} else
		v = number(s, err, en);
	s->depth--;
	return v;
}

/* Where the reader stopped, put to what it said. */
static void fail_place(const char *text, const P *s, char *err, size_t en)
{
	const size_t said = en ? strlen(err) : 0, len = strlen(text);
	size_t       at   = (size_t)(s->p - text);
	if (at > len)
		at = len; /* an escape cut short is read up to its end */
	if (said < en)
		snprintf(err + said, en - said, ", at byte %zu", at);
}

JVal *json_parse(const char *text, char *err, size_t en)
{
	P s = { text, 0 };
	if (!text) {
		fail(err, en, "no document");
		return NULL;
	}
	JVal *v = value(&s, err, en);
	if (v) {
		skip_ws(&s);
		if (!*s.p)
			return v;
		json_free(v);
		fail(err, en, "something after the value");
	}
	fail_place(text, &s, err, en);
	return NULL;
}

void json_free(JVal *v)
{
	if (!v)
		return;
	for (int i = 0; i < v->n; i++) {
		json_free(v->items[i]);
		if (v->keys)
			free(v->keys[i]);
	}
	free(v->items);
	free(v->keys);
	free(v->str);
	free(v);
}

JVal *json_get(const JVal *obj, const char *key)
{
	if (!obj || obj->kind != JOBJ)
		return NULL;
	JVal *found = NULL;
	for (int i = 0; i < obj->n; i++)
		if (!strcmp(obj->keys[i], key))
			found = obj->items[i]; /* the last, as a dict has it */
	return found;
}

JVal *json_at(const JVal *arr, int i)
{
	if (!arr || arr->kind != JARR || i < 0 || i >= arr->n)
		return NULL;
	return arr->items[i];
}

const char *json_kind_name(const JVal *v)
{
	if (!v)
		return "null";
	switch (v->kind) {
	case JNULL: return "null";
	case JBOOL: return "boolean";
	case JNUM: return v->is_int ? "integer" : "float";
	case JSTR: return "string";
	case JARR: return "array";
	case JOBJ: return "object";
	}
	return "?";
}

/* `level` levels of `indent` spaces, in `pad`. */
static const char *pad_of(char *pad, size_t n, int indent, int level)
{
	size_t k = (size_t)(indent * level);
	if (k >= n)
		k = n - 1;
	memset(pad, ' ', k);
	pad[k] = '\0';
	return pad;
}

static void wr(const JVal *v, int indent, int level, Str *out)
{
	if (!v) {
		str_adds(out, "null");
		return;
	}
	/* 256 levels at four spaces each: deeper documents are not written
	 * by this tree, and a short pad is one column's lie. */
	char pad[1024], inner[1024];
	pad_of(pad, sizeof pad, indent, level);
	pad_of(inner, sizeof inner, indent, level + 1);
	switch (v->kind) {
	case JNULL: str_adds(out, "null"); break;
	case JBOOL: str_adds(out, v->b ? "true" : "false"); break;
	case JNUM:
		if (v->is_int && fabs(v->num) < 9e15)
			str_addf(out, "%lld", (long long)v->num);
		else
			str_addf(out, "%.17g", v->num);
		break;
	case JSTR:
		str_addc(out, '"');
		for (const char *p = v->str; *p; p++) {
			const unsigned char c = (unsigned char)*p;
			if (c == '"' || c == '\\')
				str_addc(out, '\\');
			if (c == '\n') {
				str_adds(out, "\\n");
				continue;
			}
			if (c < 0x20) {
				str_addf(out, "\\u%04x", c);
				continue;
			}
			str_addc(out, (char)c);
		}
		str_addc(out, '"');
		break;
	case JARR:
		if (v->n == 0) {
			str_adds(out, "[]");
			break;
		}
		str_addc(out, '[');
		for (int i = 0; i < v->n; i++) {
			if (i)
				str_addc(out, ',');
			if (indent) {
				str_addc(out, '\n');
				str_adds(out, inner);
			}
			wr(v->items[i], indent, level + 1, out);
		}
		if (indent) {
			str_addc(out, '\n');
			str_adds(out, pad);
		}
		str_addc(out, ']');
		break;
	case JOBJ:
		if (v->n == 0) {
			str_adds(out, "{}");
			break;
		}
		str_addc(out, '{');
		for (int i = 0; i < v->n; i++) {
			if (i)
				str_addc(out, ',');
			if (indent) {
				str_addc(out, '\n');
				str_adds(out, inner);
			}
			JVal k = { 0 };
			k.kind = JSTR;
			k.str  = v->keys[i];
			wr(&k, 0, 0, out);
			str_adds(out, ": ");
			wr(v->items[i], indent, level + 1, out);
		}
		if (indent) {
			str_addc(out, '\n');
			str_adds(out, pad);
		}
		str_addc(out, '}');
		break;
	}
}

void json_write(const JVal *v, int indent, Str *out)
{
	wr(v, indent, 0, out);
	str_addc(out, '\n');
}

static bool set_member(JVal *obj, const char *key, JVal *val)
{
	if (!obj || obj->kind != JOBJ || !val) {
		json_free(val);
		return false;
	}
	for (int i = 0; i < obj->n; i++)
		if (!strcmp(obj->keys[i], key)) {
			json_free(obj->items[i]);
			obj->items[i] = val;
			return true;
		}
	char *k = malloc(strlen(key) + 1);
	if (!k) {
		json_free(val);
		return false;
	}
	strcpy(k, key);
	if (!push(obj, k, val)) {
		free(k);
		json_free(val);
		return false;
	}
	return true;
}

bool json_set_str(JVal *obj, const char *key, const char *val)
{
	JVal *v = mk(JSTR);
	if (!v)
		return false;
	/* Not strdup(): a POSIX name, which MSVC deprecates, and `bench` is built
	 * in the Windows trees too. */
	v->str = malloc(strlen(val) + 1);
	if (v->str)
		strcpy(v->str, val);
	if (!v->str) {
		json_free(v);
		return false;
	}
	return set_member(obj, key, v);
}

bool json_set_bool(JVal *obj, const char *key, bool val)
{
	JVal *v = mk(JBOOL);
	if (!v)
		return false;
	v->b = val;
	return set_member(obj, key, v);
}

bool json_set_null(JVal *obj, const char *key)
{
	JVal *v = mk(JNULL);
	return v && set_member(obj, key, v);
}

bool json_set_num(JVal *obj, const char *key, double val)
{
	JVal *v = mk(JNUM);
	if (!v)
		return false;
	v->num    = val;
	v->is_int = val == floor(val) && fabs(val) < 9e15;
	return set_member(obj, key, v);
}
