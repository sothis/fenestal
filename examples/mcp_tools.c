/*
 * SPDX-License-Identifier: CC0-1.0
 *
 * Written in 2026 by Janos Sonntag and dedicated to the public domain.
 *
 * A window an agent can paint: the program opens its own MCP port, by the
 * descriptor rather than FNL_MCP, and adds two tools of its own beside the
 * library's -- `paint`, which takes a colour, and `swatch`, which answers
 * with the colour as words and as a picture of its own making. The
 * handlers run on the port's thread, so the colour they share with the
 * frame is one atomic word. `--mcp=<path>` names the socket,
 * `--mcp=tcp:<port>` a loopback port instead, `--mcp=0` opens none; the
 * default is the library's own path, which is printed.
 *
 * The port is open here because the example is about it: a program for other
 * people leaves `mcp_socket` NULL or is built with `-DFNL_DEV_TOOLS=OFF`,
 * since whoever reaches the port has the library's own tools as well --
 * `events`, `state`, `text`, `key`, `capture`, `record` and the rest.
 *
 *   socat - UNIX-CONNECT:<the printed path>
 *   socat - TCP:127.0.0.1:<port>   # any local user's to connect to, and one
 *                                  # that can be listening before the program
 *                                  # is
 *
 * Shows: fnl_mcp_add_tool fnl_mcp_socket fnl_mcp_reply_text
 *        fnl_mcp_reply_image fnl_mcp_arg_number fnl_mcp_arg_bool
 *        fnl_mcp_arg_string
 */

#include <fenestal/fenestal.h>

#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 0xRRGGBB, written by `paint` on the port's thread and read by the
 * frame: one word, so neither sees half a colour. */
static _Atomic unsigned paint_rgb = 0x2a4f7a;

static const char PAINT_SCHEMA[] =
	"{\"type\":\"object\",\"properties\":{"
	"\"r\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":255},"
	"\"g\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":255},"
	"\"b\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":255}},"
	"\"required\":[\"r\",\"g\",\"b\"]}";

static const char SWATCH_SCHEMA[] =
	"{\"type\":\"object\",\"properties\":{"
	"\"framed\":{\"type\":\"boolean\"},"
	"\"label\":{\"type\":\"string\",\"maxLength\":40}}}";

/* A member of the arguments that is a whole number from 0 to 255: the
 * library reads the JSON, and the range is the program's to check. */
static bool channel(const char *args, const char *name, unsigned *out)
{
	double v;
	if (!fnl_mcp_arg_number(args, name, &v) || v < 0.0 || v > 255.0 ||
		v != (double)(unsigned)v)
		return false;
	*out = (unsigned)v;
	return true;
}

static bool tool_paint(void *user, FnlApp *app, const char *args,
					   FnlMcpReply *reply)
{
	(void)user;
	unsigned r, g, b;
	if (!channel(args, "r", &r) || !channel(args, "g", &g) ||
		!channel(args, "b", &b)) {
		fnl_mcp_reply_text(reply, "r, g and b: whole numbers, 0 to 255");
		return false;
	}
	atomic_store(&paint_rgb, r << 16 | g << 8 | b);
	/* A window at rest draws nothing until asked: from any thread. */
	fnl_invalidate(app);
	char t[64];
	snprintf(t, sizeof t, "painted #%02x%02x%02x at %.3f s", r, g, b,
			 fnl_time(app));
	fnl_mcp_reply_text(reply, t);
	return true;
}

static bool tool_swatch(void *user, FnlApp *app, const char *args,
						FnlMcpReply *reply)
{
	(void)user;
	(void)app;
	/* Both optional: each reader leaves its default where the argument is
	 * absent, and so where it is of another type. */
	bool framed = true;
	/* maxLength counts characters: forty of UTF-8 are up to 160 bytes. */
	char label[40 * 4 + 1] = "";
	(void)fnl_mcp_arg_bool(args, "framed", &framed);
	(void)fnl_mcp_arg_string(args, "label", label, sizeof label);
	enum { W = 48, H = 24 };
	unsigned char px[H][W][4];
	const unsigned rgb = atomic_load(&paint_rgb);
	/* The colour, framed in black unless asked not to be, which the
	 * window's own capture would show among everything else the library
	 * draws. */
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			const bool edge =
				framed && (x < 2 || y < 2 || x >= W - 2 || y >= H - 2);
			px[y][x][0] = edge ? 0 : (unsigned char)(rgb >> 16);
			px[y][x][1] = edge ? 0 : (unsigned char)(rgb >> 8);
			px[y][x][2] = edge ? 0 : (unsigned char)rgb;
			px[y][x][3] = 255;
		}
	char t[sizeof label + 16];
	snprintf(t, sizeof t, "%s%s#%06x", label, label[0] ? ": " : "", rgb);
	fnl_mcp_reply_text(reply, t);
	if (!fnl_mcp_reply_image(reply, px, W, H, sizeof px[0])) {
		fnl_mcp_reply_text(reply, "no memory for the picture");
		return false;
	}
	return true;
}

static void on_overlay(void *ud, FnlApp *app, const FnlFrame *frame)
{
	(void)ud;
	(void)frame;
	FnlEvent ev;
	while (fnl_poll_event(app, &ev))
		;
	const unsigned rgb = atomic_load(&paint_rgb);
	const FnlColor fill = { (float)(rgb >> 16 & 0xff) / 255.0f,
							(float)(rgb >> 8 & 0xff) / 255.0f,
							(float)(rgb & 0xff) / 255.0f, 1.0f };
	/* The content and not the window, whose top is the library's titlebar. */
	int x, y, w, h;
	fnl_content_rect_pt(app, &x, &y, &w, &h);
	fnl_overlay_rect(app, x, y, w, h, fill);
}

int main(int argc, char **argv)
{
	const char *port = "1";
	for (int i = 1; i < argc; i++) {
		if (!strncmp(argv[i], "--mcp=", 6)) {
			port = argv[i] + 6;
		} else {
			fprintf(stderr, "usage: %s [--mcp=<path>|tcp:<port>|0|1]\n",
					argv[0]);
			return 2;
		}
	}

	FnlInitDesc desc;
	memset(&desc, 0, sizeof desc);
	desc.size           = sizeof desc;
	desc.header_version = FNL_VERSION;
	desc.title          = "mcp tools";
	desc.width_pt       = 480;
	desc.height_pt      = 270;
	desc.renderers      = FNL_RENDERERS_ANY;
	/* The descriptor decides: FNL_MCP is for a program that leaves it NULL. */
	desc.mcp_socket     = port;

	FnlApp *app;
	FnlResult rc = fnl_init(&desc, &app);
	if (rc < 0) {
		fprintf(stderr, "fnl_init: %s: %s\n", fnl_result_str(rc),
				fnl_last_error());
		return 1;
	}
	/* A still picture: the scene's clock, which runs from the first frame, is
	 * stopped, or the window would draw every frame and never rest. */
	fnl_set_scene_motion(app, false);

	const char *sock = fnl_mcp_socket(app);
	if (sock) {
		if (!fnl_mcp_add_tool(app, "paint",
							  "Fill the window with a colour: r, g and b "
							  "from 0 to 255.",
							  PAINT_SCHEMA, tool_paint, NULL) ||
			!fnl_mcp_add_tool(app, "swatch",
							  "The colour the window is filled with, as "
							  "#rrggbb and as a small picture, `framed` in "
							  "black unless false, after `label`.",
							  SWATCH_SCHEMA, tool_swatch, NULL))
			fprintf(stderr, "the tools could not be added\n");
		printf("mcp: %s\n", sock);
		fflush(stdout);
	} else {
		printf("mcp: no port\n");
	}

	FnlCallbacks cb;
	memset(&cb, 0, sizeof cb);
	cb.size       = sizeof cb;
	cb.on_overlay = on_overlay;
	rc = fnl_run(app, &cb);
	if (rc < 0)
		fprintf(stderr, "fnl_run: %s: %s\n", fnl_result_str(rc),
				fnl_last_error());
	fnl_shutdown(app);
	return rc < 0;
}
