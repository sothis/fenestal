/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A JSON document in memory: what tools/bench/check.py gets from Python's
 * json module, and what the benchmark records and their schema need -- the
 * values a schema speaks of (objects, arrays, strings, numbers, booleans,
 * null), nested as deep as the document is, read by key.
 *
 * Strict where the grammar is: an unclosed string, a number that is not
 * one, a trailing byte after the value, all fail with the offset. A
 * duplicate key takes the last value, as Python's dict does.
 */
#ifndef FNL_DRIVE_JSON_H
#define FNL_DRIVE_JSON_H

#include <stdbool.h>
#include <stddef.h>

#include "mcp_client.h" /* Str, what a document is written into */

typedef enum {
	JNULL,
	JBOOL,
	JNUM,
	JSTR,
	JARR,
	JOBJ,
} JKind;

typedef struct JVal {
	JKind kind;
	bool  b;   /* JBOOL's */
	double num; /* JNUM's */
	bool   is_int; /* a number written without a fraction or exponent */
	char  *str;    /* JSTR's, UTF-8, NUL-terminated */
	int    n;      /* JARR's and JOBJ's count */
	char **keys;   /* JOBJ's */
	struct JVal **items; /* JARR's values, JOBJ's by key */
} JVal;

/* The document at `text`, or NULL with `err` saying where it stopped. */
JVal *json_parse(const char *text, char *err, size_t en);
void  json_free(JVal *v);

/* A member of `obj`, or NULL: the last one where a key is written twice. */
JVal *json_get(const JVal *obj, const char *key);
/* An element of `arr`, or NULL. */
JVal *json_at(const JVal *arr, int i);

/* "object", "array", "string", "boolean", "null", "integer" or "float",
 * in Python's names (JSON's bool and Python's dict named as they are). */
const char *json_kind_name(const JVal *v);

/* A member put: the last of its key takes this value, or a new member is
 * added at the end. False where `obj` is not an object, or on no memory. */
bool json_set_str(JVal *obj, const char *key, const char *val);
bool json_set_bool(JVal *obj, const char *key, bool val);
bool json_set_null(JVal *obj, const char *key);
bool json_set_num(JVal *obj, const char *key, double val);

/* The document written back, `indent` spaces a level (Python's
 * json.dump(..., indent=k) as the record files are written). */
void json_write(const JVal *v, int indent, Str *out);

#endif /* FNL_DRIVE_JSON_H */
