/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Check fenestal-bench/1 records against tools/bench/schema.json:
 * tools/bench/check.py in C.
 *
 *     bench-check <record.json>...
 *
 * Says each problem on a line, with where in the document it is, and exits
 * 1 if there was any. No dependency beyond the tree's own; the schema is
 * read as data by benchcheck.c.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "benchcheck.h"
#include "json.h"

#include "mcp_client.h"

static bool read_file(const char *path, Str *out)
{
	FILE *f = fopen(path, "r");
	if (!f)
		return false;
	char buf[8192];
	size_t got;
	while ((got = fread(buf, 1, sizeof buf, f)) > 0)
		str_add(out, buf, got);
	fclose(f);
	return true;
}

int main(int argc, char **argv)
{
	if (argc < 2 || !strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) {
		printf("bench-check <record.json>...\n");
		return argc < 2 ? 1 : 0;
	}
	char self[1024];
	const ssize_t sl = readlink("/proc/self/exe", self, sizeof self - 1);
	if (sl <= 0) {
		fprintf(stderr, "bench-check: cannot find this program's directory\n");
		return 2;
	}
	self[sl]    = '\0';
	char *slash = strrchr(self, '/');
	if (!slash) {
		fprintf(stderr, "bench-check: cannot find this program's directory\n");
		return 2;
	}
	*slash = '\0';
	char schema_path[1300], err[512] = "";
	snprintf(schema_path, sizeof schema_path,
			 "%.900s/../../../tools/bench/schema.json", self);
	BenchSchema *schema = benchcheck_load(schema_path, err, sizeof err);
	if (!schema) {
		fprintf(stderr, "bench-check: %s\n", err);
		return 2;
	}
	int bad = 0;
	for (int i = 1; i < argc; i++) {
		Str text = { 0 };
		if (!read_file(argv[i], &text)) {
			printf("%s: cannot be read\n", argv[i]);
			bad++;
			str_free(&text);
			continue;
		}
		Str  found = { 0 };
		bool ok    = benchcheck(schema, text.p ? text.p : "", &found, err,
								sizeof err);
		if (!ok)
			printf("%s: %s\n", argv[i], err);
		else if (found.n) {
			/* One line a problem, each prefixed with its file. */
			const char *p = found.p;
			while (p && *p) {
				const char *nl = strchr(p, '\n');
				const size_t l = nl ? (size_t)(nl - p) : strlen(p);
				printf("%s: %.*s\n", argv[i], (int)l, p);
				p = nl ? nl + 1 : p + l;
			}
		}
		bad += found.n > 0 || !ok;
		str_free(&found);
		str_free(&text);
	}
	if (bad)
		printf("%d of %d records have problems\n", bad, argc - 1);
	benchcheck_free(schema);
	return bad ? 1 : 0;
}
