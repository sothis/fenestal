/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The Str that tools/drive/json.c is written against, for the fetch tools
 * that read or write JSON (freebsd_sysroot.c and vulkan_macos.c): the
 * reader and writer are that tree's, and this is their one need of it.
 */
#include "mcp_client.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static void str_room(Str *s, size_t n)
{
	if (s->n + n + 1 > s->cap) {
		size_t cap = s->cap ? s->cap : 256;
		while (cap < s->n + n + 1)
			cap *= 2;
		char *q = realloc(s->p, cap);
		if (!q) {
			fprintf(stderr, "fetchjson: out of memory\n");
			abort();
		}
		s->p   = q;
		s->cap = cap;
	}
}

void str_add(Str *s, const char *p, size_t n)
{
	str_room(s, n);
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
	char    buf[512];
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
		char *big = malloc((size_t)n + 1);
		if (!big) {
			fprintf(stderr, "out of memory\n");
			exit(1);
		}
		vsnprintf(big, (size_t)n + 1, fmt, again);
		str_add(s, big, (size_t)n);
		free(big);
	}
	va_end(again);
}
