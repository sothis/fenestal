/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A fenestal-bench/1 record checked against tools/bench/schema.json: what
 * tools/bench/check.py does, in C, for the benchmark sweep -- a record that
 * does not fit is not kept, and a report reads only records that fit.
 *
 * The schema is read as data and checked by the JSON Schema keywords it
 * uses (type, const, enum, required, properties, additionalProperties,
 * propertyNames, items, pattern, minimum, anyOf, $ref into the document),
 * which keeps it the one definition of the record. The `pattern`s are
 * searched by a small reader of their own (anchors, classes, counted and
 * greedy repeats, groups with alternatives), and one it does not know is a
 * problem said, not a pattern ignored.
 */
#ifndef FNL_DRIVE_BENCHCHECK_H
#define FNL_DRIVE_BENCHCHECK_H

#include <stdbool.h>
#include <stddef.h>

#include "mcp_client.h"

typedef struct BenchSchema BenchSchema;

/* The schema at `path`, or NULL with `err`. */
BenchSchema *benchcheck_load(const char *path, char *err, size_t en);
void         benchcheck_free(BenchSchema *s);

/* What is wrong with the record in `text`: a line each, appended to `out`
 * with a newline, none where it is sound. False, with `err` said, where the
 * document does not parse at all. What a schema cannot say is checked
 * after it: a series row as wide as its columns, and a status that agrees
 * with its reasons. */
bool benchcheck(BenchSchema *s, const char *text, Str *out, char *err,
				size_t en);

#endif /* FNL_DRIVE_BENCHCHECK_H */
