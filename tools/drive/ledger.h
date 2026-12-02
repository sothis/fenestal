/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The ledger, written: one JSON line a run, which status.c reads back as
 * what was last run where and how many commits ago. See ledger.c.
 */
#ifndef FNL_DRIVE_LEDGER_H
#define FNL_DRIVE_LEDGER_H

#include <stdbool.h>

#include "mcp_client.h"

/* Append one line: `instrument`, `env` and `variant`, the commit and
 * whether the tree had changes, whether the validation layer was in front,
 * and the moment; `extra` is the instrument's own fields as a JSON
 * fragment (`"checks": 32, "failed": 0, "fails": [...]`), or NULL. False
 * where it could not be written -- a ledger that cannot be written costs a
 * line of output and never the run. */
bool ledger_append(const char *instrument, const char *env,
				   const char *variant, const char *extra);

/* `s` onto `out` as a JSON string, for an instrument's own members. */
void ledger_json(Str *out, const char *s);

#endif /* FNL_DRIVE_LEDGER_H */
