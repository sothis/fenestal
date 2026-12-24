/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The JSON reader (src/core/json.c), on what a client of the MCP port
 * sends: every member the port looks up (KEYS, mcp.c's json_get(),
 * opt_num() and opt_int() names), decoded as the port decodes it, at the top,
 * in `params` and `arguments`, and in the objects the window and capture
 * tools read from inside those; the modifiers' list (json_strs(), which
 * mods_parse() is); and the batch walk (json_each(), which handle() is), each
 * element probed as a request of its own. Malformed input must be refused,
 * not read past the terminator or past an element's cut. Terminated here,
 * as the port terminates a line at its newline; the copy is exactly one
 * byte longer for it.
 */

#include "core/app.h"

#include "fuzz.h"

static const char *const KEYS[] = {
	/* the message */
	"jsonrpc", "id", "method", "params", "result", "error",
	/* initialize and tools/call */
	"protocolVersion", "name", "arguments",
	/* the tools' own */
	"live", "wait_ms", "until", "key", "action", "modifiers", "text", "x",
	"y", "dx", "dy", "count", "steps", "to_x", "to_y", "button", "max_width",
	"region", "spec", "control", "value", "pressure", "time", "path", "dt",
	"frames",
	/* the window tool */
	"fullscreen", "maximized", "minimize", "antialias", "title", "vsync",
	"metrics_panel", "text_input", "gpu", "output", "mode", "size",
	"release_pointer", "close", "supersample", "fps_cap", "scene_time",
	"aspect", "overscan", "rates",
	/* inside region, mode and size */
	"w", "h", "hz",
};

/* Objects the port reads members of, one level inside `arguments`. */
static const char *const INNER[] = { "region", "mode", "size" };

/* The modifiers as mods_parse() asks for them: four of sixteen bytes. */
enum { MOD_CAP = 16, MOD_MAX = 4 };

static void strs(const char *v)
{
	char names[MOD_MAX * MOD_CAP];
	const int k = json_strs(v, names, MOD_CAP, MOD_MAX);
	if (k < -1 || k > MOD_MAX + 1)
		abort();
	for (int i = 0; i < k && i < MOD_MAX; i++)
		if (!memchr(names + i * MOD_CAP, 0, MOD_CAP))
			abort();
}

static void probe(const char *obj, const char *end)
{
	for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++) {
		const char *v = json_get(obj, KEYS[i]);
		if (!v)
			continue;
		if (v < obj || v > end)
			abort();
		const char *after = json_skip(v);
		if (after && (after <= v || after > end))
			abort();
		/* Decoded into a buffer that is just short enough to overrun,
		 * and into one that is not. */
		char small[8], big[512];
		if (json_str(v, small, sizeof small) && strlen(small) >= sizeof small)
			abort();
		if (json_str(v, big, sizeof big) && strlen(big) >= sizeof big)
			abort();
		double d;
		bool b;
		if (json_num(v, &d) && !isfinite(d))
			abort();
		(void)json_bool(v, &b);
		strs(v);
	}
}

/* One request, as respond() is handed it: the message, its params, their
 * arguments, and the objects inside those. */
static void request(const char *req, const char *end)
{
	probe(req, end);
	const char *params = json_get(req, "params");
	probe(params, end);
	const char *args = json_get(params, "arguments");
	probe(args, end);
	for (size_t i = 0; i < sizeof INNER / sizeof INNER[0]; i++)
		probe(json_get(args, INNER[i]), end);
}

/* An element of a batch, cut at its end: nothing found in it may lie past
 * the cut. */
static void element(void *ud, const char *req)
{
	int *n = ud;
	(*n)++;
	request(req, req + strlen(req));
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	char *s = malloc(size + 1);
	if (!s)
		return 0;
	memcpy(s, data, size);
	s[size] = '\0';
	const char *end = s + strlen(s);

	const char *after = json_skip(s);
	if (after && (after <= s || after > end))
		abort();
	request(s, end);

	/* Walked whether or not the whole text skips, which handle() asks
	 * first: the walk must hold on what it is never meant to be given. Each
	 * cut is put back, so the text after the walk is the text before it. */
	int seen = 0;
	const int n = json_each(s, element, &seen);
	if (n < -1 || (n >= 0 && n != seen) || (n < 0 && seen))
		abort();
	if (memcmp(s, data, size) != 0)
		abort();

	free(s);
	return 0;
}
