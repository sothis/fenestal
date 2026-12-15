/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A reader for one JSON text held in memory and NUL-terminated: the MCP
 * port's requests (mcp.c), which are another program's bytes. Nothing is
 * built. A value is a pointer into the text, found by skipping, and a
 * string or a number is decoded only when it is asked for. Lenient about
 * what nothing here needs -- a bracket closed by the other kind skips as a
 * matched one does -- and never past the terminator, which is what
 * tools/fuzz/fuzz_json.c holds it to. The nesting is a count, not a
 * recursion, so no depth of brackets reaches the stack.
 *
 * Numbers are read here and not by strtod(), whose decimal point is the
 * locale's, and a caller may have set one that is a comma.
 */

#include "core/app.h"

static const char *ws(const char *p)
{
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
		p++;
	return p;
}

/* Past a string, `p` on its opening quote; NULL where it is never closed. */
static const char *skip_string(const char *p)
{
	for (p++; *p != '"'; p++) {
		if (!*p)
			return NULL;
		if (*p == '\\' && !*++p)
			return NULL;
	}
	return p + 1;
}

/* What a number, true, false or null is spelt with. Never the terminator. */
static bool scalar_char(char c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
		   (c >= 'A' && c <= 'Z') || c == '-' || c == '+' || c == '.';
}

const char *json_skip(const char *p)
{
	int depth = 0;
	if (!p)
		return NULL;
	p = ws(p);
	do {
		const char c = *p;
		if (c == '"') {
			if (!(p = skip_string(p)))
				return NULL;
		} else if (c == '{' || c == '[') {
			depth++;
			p++;
		} else if (c == '}' || c == ']') {
			if (depth == 0)
				return NULL;
			depth--;
			p++;
		} else if (c == ',' || c == ':') {
			if (depth == 0)
				return NULL;
			p++;
		} else if (scalar_char(c)) {
			while (scalar_char(*p))
				p++;
		} else {
			return NULL;
		}
		p = ws(p);
	} while (depth > 0);
	return p;
}

/* A name is compared as it is spelt: one written with escapes is not found,
 * and no name this library asks for needs one. */
const char *json_get(const char *obj, const char *key)
{
	if (!obj || !key)
		return NULL;
	const size_t len = strlen(key);
	const char *p = ws(obj);
	if (*p != '{')
		return NULL;
	p = ws(p + 1);
	for (;;) {
		if (*p != '"')
			return NULL;
		const char *name = p + 1;
		if (!(p = skip_string(p)))
			return NULL;
		const bool hit = (size_t)(p - 1 - name) == len &&
						 memcmp(name, key, len) == 0;
		p = ws(p);
		if (*p != ':')
			return NULL;
		p = ws(p + 1);
		if (hit)
			return p;
		if (!(p = json_skip(p)) || *p != ',')
			return NULL;
		p = ws(p + 1);
	}
}

/* Four hex digits at `p`, or -1. Stops at the first that is not one, so a
 * terminator ends the read there. */
static int hex4(const char *p)
{
	int v = 0;
	for (int i = 0; i < 4; i++) {
		const char c = p[i];
		int d;
		if (c >= '0' && c <= '9')
			d = c - '0';
		else if (c >= 'a' && c <= 'f')
			d = c - 'a' + 10;
		else if (c >= 'A' && c <= 'F')
			d = c - 'A' + 10;
		else
			return -1;
		v = v * 16 + d;
	}
	return v;
}

bool json_str(const char *v, char *dst, size_t cap)
{
	size_t n = 0;
	if (!v || *v != '"' || !dst || cap == 0)
		return false;
	for (v++; *v != '"'; v++) {
		char buf[4];
		int k = 1;
		if (!*v)
			return false;
		buf[0] = *v;
		if (*v == '\\') {
			switch (*++v) {
			case '"':
			case '\\':
			case '/': buf[0] = *v; break;
			case 'b': buf[0] = '\b'; break;
			case 'f': buf[0] = '\f'; break;
			case 'n': buf[0] = '\n'; break;
			case 'r': buf[0] = '\r'; break;
			case 't': buf[0] = '\t'; break;
			case 'u': {
				const int hi = hex4(v + 1);
				if (hi < 0)
					return false;
				v += 4;
				uint32_t cp = (uint32_t)hi;
				/* A pair joins; either half alone is U+FFFD, as a
				 * malformed sequence is everywhere else in the library. */
				if (cp >= 0xd800 && cp < 0xdc00 && v[1] == '\\' &&
					v[2] == 'u') {
					const int lo = hex4(v + 3);
					if (lo >= 0xdc00 && lo < 0xe000) {
						cp = 0x10000 + ((cp - 0xd800) << 10) +
							 (uint32_t)(lo - 0xdc00);
						v += 6;
					}
				}
				/* A NUL would end every reader's string here: a string
				 * carrying one is refused, not silently cut. */
				if (cp == 0)
					return false;
				k = utf8_encode(cp, buf);
				if (k == 0)
					k = utf8_encode(0xfffd, buf);
				break;
			}
			default: return false;
			}
		}
		if ((size_t)k >= cap - n)
			return false;
		memcpy(dst + n, buf, (size_t)k);
		n += (size_t)k;
	}
	dst[n] = '\0';
	return true;
}

bool json_num(const char *v, double *out)
{
	/* The digits as one integer and the power of ten they are scaled by,
	 * applied once: 0.3 is 3 / 10, rounded once, not 0.1 summed. Exact to
	 * 2^53 and 1e22; past those, digits beyond the 17th are counted and
	 * not kept, and the scale is applied a power at a time. Not strtod(),
	 * whose decimal point is the locale's. */
	double mant = 0.0;
	int scale = 0, digits = 0;
	bool neg = false, any = false;
	if (!v || !out)
		return false;
	if (*v == '-') {
		neg = true;
		v++;
	}
	for (; *v >= '0' && *v <= '9'; v++) {
		if (digits < 17 || mant == 0.0) {
			mant = mant * 10.0 + (double)(*v - '0');
			digits += mant != 0.0;
		} else {
			scale++;
		}
		any = true;
	}
	if (*v == '.') {
		for (v++; *v >= '0' && *v <= '9'; v++) {
			if (digits < 17) {
				mant = mant * 10.0 + (double)(*v - '0');
				digits += mant != 0.0;
				scale--;
			}
			any = true;
		}
	}
	if (!any)
		return false;
	if (*v == 'e' || *v == 'E') {
		int e = 0;
		bool down = false;
		v++;
		if (*v == '+' || *v == '-') {
			down = *v == '-';
			v++;
		}
		if (*v < '0' || *v > '9')
			return false;
		/* Past 400 every double is an infinity or a zero already. */
		for (; *v >= '0' && *v <= '9'; v++)
			if (e < 400)
				e = e * 10 + (*v - '0');
		scale += down ? -e : e;
	}
	/* "12abc", "1.2.3", "0x10": a number and something more is none. */
	if (scalar_char(*v))
		return false;
	static const double POW10[] = { 1e0,  1e1,  1e2,  1e3,  1e4,  1e5,
									1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
									1e12, 1e13, 1e14, 1e15, 1e16, 1e17,
									1e18, 1e19, 1e20, 1e21, 1e22 };
	double x = mant;
	if (x != 0.0) {
		while (scale > 22) {
			x *= 1e22;
			scale -= 22;
		}
		while (scale < -22) {
			x /= 1e22;
			scale += 22;
		}
		x = scale >= 0 ? x * POW10[scale] : x / POW10[-scale];
	}
	x = neg ? -x : x;
	if (!isfinite(x))
		return false;
	*out = x;
	return true;
}

/* Past the white space and the commas before an array's next element. A comma
 * is skipped as white space is, so `[1,,2]` is two elements and `[1 2]` two
 * as well: lenient, as json_skip() is, about what nothing here needs
 * refused. */
static const char *next_elem(const char *p)
{
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == ',')
		p++;
	return p;
}

/* The walk is the port's batch (mcp.c's handle()), here so that
 * tools/fuzz/fuzz_json.c runs the code the port runs. An element that does
 * not skip ends the walk with the elements before it handed over; the port
 * has skipped the whole text before it walks a batch. */
int json_each(char *arr, void (*fn)(void *ud, const char *elem), void *ud)
{
	if (!arr || !fn)
		return -1;
	char *q = arr + (ws(arr) - arr);
	if (*q != '[')
		return -1;
	int n = 0;
	for (q++;;) {
		q += next_elem(q) - q;
		if (*q == ']' || !*q)
			return n;
		const char *end = json_skip(q);
		if (!end)
			return n;
		char *e       = q + (end - q);
		const char sv = *e;
		*e            = '\0';
		fn(ud, q);
		*e = sv;
		q  = e;
		n++;
	}
}

/* The port's modifiers (mcp.c's mods_parse()): a short list of short
 * strings, decoded here where the fuzz harness reaches it. Nothing is read
 * past the (max + 1)th element, which is all a refusal needs. */
int json_strs(const char *v, char *dst, size_t cap, int max)
{
	if (!v || *v != '[' || !dst || cap == 0 || max < 0)
		return -1;
	int n = 0;
	for (const char *p = v + 1;;) {
		p = next_elem(p);
		if (*p == ']')
			return n;
		if (!*p)
			return -1;
		if (n == max)
			return max + 1;
		if (!json_str(p, dst + (size_t)n * cap, cap) || !(p = json_skip(p)))
			return -1;
		n++;
	}
}

bool json_bool(const char *v, bool *out)
{
	if (!v || !out)
		return false;
	if (strncmp(v, "true", 4) == 0 && !scalar_char(v[4])) {
		*out = true;
		return true;
	}
	if (strncmp(v, "false", 5) == 0 && !scalar_char(v[5])) {
		*out = false;
		return true;
	}
	return false;
}

/* The port's handlers' readers of their own arguments, on this one: an
 * argument is a key of the object's top level, and what the program gets
 * is decoded or nothing -- never a value half read. */
bool fnl_mcp_arg_number(const char *args, const char *key, double *out)
{
	double v;
	if (!args || !key || !out || !json_num(json_get(args, key), &v) ||
		!isfinite(v))
		return false;
	*out = v;
	return true;
}

bool fnl_mcp_arg_bool(const char *args, const char *key, bool *out)
{
	bool v;
	if (!args || !key || !out || !json_bool(json_get(args, key), &v))
		return false;
	*out = v;
	return true;
}

/* Decoded into the caller's buffer only once it is known to fit, so a
 * refusal leaves what was there. */
bool fnl_mcp_arg_string(const char *args, const char *key, char *out,
						size_t cap)
{
	if (!args || !key || !out || cap == 0)
		return false;
	const char *v = json_get(args, key);
	if (!v || *v != '"')
		return false;
	char *tmp = malloc(cap);
	if (!tmp)
		return false;
	const bool ok = json_str(v, tmp, cap);
	if (ok)
		memcpy(out, tmp, strlen(tmp) + 1);
	free(tmp);
	return ok;
}
