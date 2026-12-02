/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * A benchmark run's records kept: cut from the program's log, each checked
 * against tools/bench/schema.json (benchcheck.c), stamped with the tree's
 * commit, written where bench_report.c reads them, and summed in the
 * ledger's words. bench_sweep.c, every environment, and benchc.c, the one
 * run, keep theirs alike: a record either brings home is the same file and
 * the same ledger line.
 */
#ifndef FNL_DRIVE_BENCHKEEP_H
#define FNL_DRIVE_BENCHKEEP_H

#include <stdbool.h>
#include <stddef.h>

#include "benchcheck.h"
#include "mcp_client.h"

/* The lines the testbed's --bench-emit puts around each record. */
#define BENCH_BEGIN "==== fenestal-bench/1 begin "
#define BENCH_END   "==== fenestal-bench/1 end "

/* The records in `log`, each the JSON between its two marker lines, into
 * `recs` (the caller's, zeroed, freed by it): how many there were, which
 * is more than `max` where some were not kept -- the caller says so. */
int bench_records(const char *log, Str recs[], int max);

/* The commit of the tree at `root` and whether it had changes (untracked
 * files make none): `head` empty where git cannot say. */
void bench_commit(const char *root, char *head, size_t hn, bool *dirty);

typedef struct {
	char path[600]; /* where it was written */
	char said[300]; /* the record in a line: status, rate, p99, 1% low */
	bool complete;  /* its run's status is "complete" */
	char why[600];  /* why it was not kept */
} BenchKept;

/* One record: parsed, checked against `schema`, its run stamped with
 * `head` and `dirty` (null where `head` is empty), and written to `out_dir`
 * under a name of when it began, the machine, `place` (its `@` and what
 * follows left out) and its id. The ledger's members for it go onto `ex`,
 * each followed by ", " but the last, so a caller's own come before them
 * and after a ", ". False with `k->why` where it was not kept. */
bool bench_keep(BenchSchema *schema, const char *text, const char *place,
				const char *out_dir, const char *head, bool dirty, Str *ex,
				BenchKept *k);

#endif /* FNL_DRIVE_BENCHKEEP_H */
