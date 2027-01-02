/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The event echo: every FnlEvent handed to the application, as a line on
 * stderr, for a harness that drives the window from outside.
 * tools/drive/README.md *Driving a window* has what it is for.
 *
 * It runs inside fnl_poll_event(), on the event that call is returning, and
 * every figure after the bar comes from the public getters: a *caller's*
 * view. An event the application never polls is never echoed, which is the
 * property a drain check rests on.
 *
 * The MCP port (mcp.c) is handed the same lines, when it is open.
 *
 * Straight to stderr and not through the log sink, which is the caller's.
 * Fields are space-separated and the prefix is "EV "; flushed per line,
 * because anything reading it is reading it live.
 */

#include "core/app.h"

#include <stdarg.h>

/* Set and not "0". Read once at init: a variable changed under a running
 * program is not something anybody means. */
bool echo_wanted_by_env(void)
{
	const char *v = dev_env("FNL_ECHO_EVENTS");
	return v && v[0] && !(v[0] == '0' && !v[1]);
}

/* One name per key, by position: "Q" is the key right of Tab. Every FnlKey
 * has a row, so a harness can tell any of them apart; a new key without one
 * is "unknown" on the line, which is how the omission is noticed. */
static const char *const KEY_NAMES[] = {
	[FNL_KEY_W]              = "W",
	[FNL_KEY_A]              = "A",
	[FNL_KEY_S]              = "S",
	[FNL_KEY_D]              = "D",
	[FNL_KEY_UP]             = "Up",
	[FNL_KEY_DOWN]           = "Down",
	[FNL_KEY_LEFT]           = "Left",
	[FNL_KEY_RIGHT]          = "Right",
	[FNL_KEY_LSHIFT]         = "LShift",
	[FNL_KEY_RSHIFT]         = "RShift",
	[FNL_KEY_ESCAPE]         = "Escape",
	[FNL_KEY_F1]             = "F1",
	[FNL_KEY_F2]             = "F2",
	[FNL_KEY_F9]             = "F9",
	[FNL_KEY_F10]            = "F10",
	[FNL_KEY_F11]            = "F11",
	[FNL_KEY_B]              = "B",
	[FNL_KEY_C]              = "C",
	[FNL_KEY_E]              = "E",
	[FNL_KEY_F]              = "F",
	[FNL_KEY_G]              = "G",
	[FNL_KEY_H]              = "H",
	[FNL_KEY_I]              = "I",
	[FNL_KEY_J]              = "J",
	[FNL_KEY_K]              = "K",
	[FNL_KEY_L]              = "L",
	[FNL_KEY_M]              = "M",
	[FNL_KEY_N]              = "N",
	[FNL_KEY_O]              = "O",
	[FNL_KEY_P]              = "P",
	[FNL_KEY_Q]              = "Q",
	[FNL_KEY_R]              = "R",
	[FNL_KEY_T]              = "T",
	[FNL_KEY_U]              = "U",
	[FNL_KEY_V]              = "V",
	[FNL_KEY_X]              = "X",
	[FNL_KEY_Y]              = "Y",
	[FNL_KEY_Z]              = "Z",
	[FNL_KEY_0]              = "0",
	[FNL_KEY_1]              = "1",
	[FNL_KEY_2]              = "2",
	[FNL_KEY_3]              = "3",
	[FNL_KEY_4]              = "4",
	[FNL_KEY_5]              = "5",
	[FNL_KEY_6]              = "6",
	[FNL_KEY_7]              = "7",
	[FNL_KEY_8]              = "8",
	[FNL_KEY_9]              = "9",
	[FNL_KEY_F3]             = "F3",
	[FNL_KEY_F4]             = "F4",
	[FNL_KEY_F5]             = "F5",
	[FNL_KEY_F6]             = "F6",
	[FNL_KEY_F7]             = "F7",
	[FNL_KEY_F8]             = "F8",
	[FNL_KEY_F12]            = "F12",
	[FNL_KEY_SPACE]          = "Space",
	[FNL_KEY_ENTER]          = "Enter",
	[FNL_KEY_TAB]            = "Tab",
	[FNL_KEY_BACKSPACE]      = "Backspace",
	[FNL_KEY_MINUS]          = "Minus",
	[FNL_KEY_EQUAL]          = "Equal",
	[FNL_KEY_LBRACKET]       = "LBracket",
	[FNL_KEY_RBRACKET]       = "RBracket",
	[FNL_KEY_BACKSLASH]      = "Backslash",
	[FNL_KEY_SEMICOLON]      = "Semicolon",
	[FNL_KEY_APOSTROPHE]     = "Apostrophe",
	[FNL_KEY_GRAVE]          = "Grave",
	[FNL_KEY_COMMA]          = "Comma",
	[FNL_KEY_PERIOD]         = "Period",
	[FNL_KEY_SLASH]          = "Slash",
	[FNL_KEY_INTL_BACKSLASH] = "IntlBackslash",
	[FNL_KEY_LCTRL]          = "LCtrl",
	[FNL_KEY_RCTRL]          = "RCtrl",
	[FNL_KEY_LALT]           = "LAlt",
	[FNL_KEY_RALT]           = "RAlt",
	[FNL_KEY_LSUPER]         = "LSuper",
	[FNL_KEY_RSUPER]         = "RSuper",
	[FNL_KEY_MENU]           = "Menu",
	[FNL_KEY_INSERT]         = "Insert",
	[FNL_KEY_DELETE]         = "Delete",
	[FNL_KEY_HOME]           = "Home",
	[FNL_KEY_END]            = "End",
	[FNL_KEY_PAGE_UP]        = "PageUp",
	[FNL_KEY_PAGE_DOWN]      = "PageDown",
	[FNL_KEY_CAPS_LOCK]      = "CapsLock",
	[FNL_KEY_NUM_LOCK]       = "NumLock",
	[FNL_KEY_SCROLL_LOCK]    = "ScrollLock",
	[FNL_KEY_PRINT_SCREEN]   = "PrintScreen",
	[FNL_KEY_PAUSE]          = "Pause",
	[FNL_KEY_KP_0]           = "KP0",
	[FNL_KEY_KP_1]           = "KP1",
	[FNL_KEY_KP_2]           = "KP2",
	[FNL_KEY_KP_3]           = "KP3",
	[FNL_KEY_KP_4]           = "KP4",
	[FNL_KEY_KP_5]           = "KP5",
	[FNL_KEY_KP_6]           = "KP6",
	[FNL_KEY_KP_7]           = "KP7",
	[FNL_KEY_KP_8]           = "KP8",
	[FNL_KEY_KP_9]           = "KP9",
	[FNL_KEY_KP_DECIMAL]     = "KPDecimal",
	[FNL_KEY_KP_DIVIDE]      = "KPDivide",
	[FNL_KEY_KP_MULTIPLY]    = "KPMultiply",
	[FNL_KEY_KP_SUBTRACT]    = "KPSubtract",
	[FNL_KEY_KP_ADD]         = "KPAdd",
	[FNL_KEY_KP_ENTER]       = "KPEnter",
	[FNL_KEY_VOLUME_DOWN]    = "VolumeDown",
	[FNL_KEY_VOLUME_UP]      = "VolumeUp",
	[FNL_KEY_MUTE]           = "Mute",
};

bool echo_key_known(FnlKey k)
{
	const size_t n = sizeof KEY_NAMES / sizeof KEY_NAMES[0];
	return (size_t)k < n && KEY_NAMES[k];
}

static const char *key_name(FnlKey k)
{
	return echo_key_known(k) ? KEY_NAMES[k] : "unknown";
}

/* See fenestal.h: the same table the diagnostics print, both ways round.
 * "unknown" rather than NULL out, so a caller printing a binding needs no
 * special case, and the two round-trip: it parses back to FNL_KEY_UNKNOWN. */
const char *fnl_key_name(FnlKey k)
{
	return key_name(k);
}

static char lower(char c)
{
	return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

FnlKey fnl_key_from_name(const char *name)
{
	if (!name || !name[0])
		return FNL_KEY_UNKNOWN;
	const size_t n = sizeof KEY_NAMES / sizeof KEY_NAMES[0];
	for (size_t i = 0; i < n; i++) {
		const char *have = KEY_NAMES[i];
		size_t j         = 0;
		if (!have)
			continue;
		while (have[j] && lower(have[j]) == lower(name[j]))
			j++;
		if (!have[j] && !name[j])
			return (FnlKey)i;
	}
	return FNL_KEY_UNKNOWN;
}

static const char *button_name(FnlButton b)
{
	switch (b) {
	case FNL_BUTTON_LEFT: return "left";
	case FNL_BUTTON_RIGHT: return "right";
	case FNL_BUTTON_MIDDLE: return "middle";
	default: return "other";
	}
}

/* A pad's mapped button by the layout's name, the word a harness pressing
 * one through the MCP port's `pad` tool says. Indexed by FnlPadButton. */
static const char *const PAD_BUTTON_NAMES[] = {
	[FNL_PAD_SOUTH]          = "south",
	[FNL_PAD_EAST]           = "east",
	[FNL_PAD_WEST]           = "west",
	[FNL_PAD_NORTH]          = "north",
	[FNL_PAD_LEFT_SHOULDER]  = "left-shoulder",
	[FNL_PAD_RIGHT_SHOULDER] = "right-shoulder",
	[FNL_PAD_BACK]           = "back",
	[FNL_PAD_START]          = "start",
	[FNL_PAD_GUIDE]          = "guide",
	[FNL_PAD_LEFT_STICK]     = "left-stick",
	[FNL_PAD_RIGHT_STICK]    = "right-stick",
	[FNL_PAD_DPAD_UP]        = "dpad-up",
	[FNL_PAD_DPAD_DOWN]      = "dpad-down",
	[FNL_PAD_DPAD_LEFT]      = "dpad-left",
	[FNL_PAD_DPAD_RIGHT]     = "dpad-right",
	[FNL_PAD_LEFT_TRIGGER]   = "left-trigger",
	[FNL_PAD_RIGHT_TRIGGER]  = "right-trigger",
};

const char *echo_pad_button_name(int b)
{
	const size_t n = sizeof PAD_BUTTON_NAMES / sizeof PAD_BUTTON_NAMES[0];
	return b >= 0 && (size_t)b < n && PAD_BUTTON_NAMES[b]
			   ? PAD_BUTTON_NAMES[b]
			   : "unknown";
}

/* The window's state is appended to every line: a harness that has just
 * pressed F11 would otherwise be asking at a different moment. */
#define DEC_MAX 48

/* `v` to `places` decimals with a point, whatever a program that called
 * setlocale() made of the decimal sign: the reader of these lines parses a
 * point. */
static const char *dec(char *b, double v, int places)
{
	if (!isfinite(v))
		v = 0.0;
	char s[DEC_MAX];
	snprintf(s, sizeof s, "%.*f", places, fmin(fmax(v, -1e12), 1e12));
	size_t n = 0;
	for (const char *p = s; *p; p++) {
		if (*p == '-' || (*p >= '0' && *p <= '9'))
			b[n++] = *p;
		else if (n && b[n - 1] != '.') /* the sign may be several bytes */
			b[n++] = '.';
	}
	b[n] = '\0';
	return b;
}
#define DEC(v, places) dec((char[DEC_MAX]){ 0 }, (double)(v), places)

static void echo(const App *app, const char *fmt, ...) FNL_PRINTF(2, 3);
static void one_line(char *s);
static void echo(const App *app, const char *fmt, ...)
{
	/* Nothing is built for a port with no client attached: its ring is
	 * cleared when one connects, so a line made now could never be
	 * delivered, and the state it reads takes App::lock once per figure. */
	if (!app->echo_events && !mcp_attached(app))
		return;
	va_list ap;
	int cw = 0, ch = 0, ow = 0, oh = 0;
	fnl_content_size_px(app, &cw, &ch);
	fnl_output_size_pt(app, &ow, &oh);
	/* The output the window is on, which is the only way anything outside the
	 * process can tell that a window has crossed to another monitor. Name and
	 * size both: the name says *which* monitor, the size is what a size picker
	 * filters against and what maximizing has to land on. The name is
	 * somebody else's text -- a monitor another client named -- so it is cut
	 * to one line first, as the event's own echo cuts it, or it could end
	 * every line early with a line of its own. */
	char out[OUTPUT_NAME_MAX] = "?";
	const char *name = fnl_output_name(app);
	if (name && *name) {
		snprintf(out, sizeof out, "%s", name);
		one_line(out);
	}

	/* Built whole and written once: stderr is unbuffered, and a line from the
	 * render thread's log must not land inside one the reader parses by
	 * shape. */
	char line[640];
	size_t n = 3;
	memcpy(line, "EV ", 3);
	va_start(ap, fmt);
	int w = vsnprintf(line + n, sizeof line - n, fmt, ap);
	va_end(ap);
	if (w > 0)
		n += (size_t)w < sizeof line - n ? (size_t)w : sizeof line - n - 1;
	w = snprintf(line + n, sizeof line - n,
				 " | area %dx%d fs %d max %d cap %d scale %d out %s %dx%d", cw,
				 ch, (int)fnl_is_fullscreen(app), (int)fnl_is_maximized(app),
				 (int)fnl_is_pointer_captured(app), fnl_scale120(app), out, ow,
				 oh);
	if (w > 0)
		n += (size_t)w < sizeof line - n ? (size_t)w : sizeof line - n - 1;
	/* n is at most sizeof line - 1 here, so the newline always has room. */
	line[n++] = '\n';
	if (app->echo_events) {
		fwrite(line, 1, n, stderr);
		fflush(stderr);
	}
	/* The same line to the MCP port, which is the same reader inside --
	 * where a client is attached: a ring nobody reads is cleared at the
	 * next connect, and each line into it is a lock, a copy and a signal. */
	if (mcp_attached(app))
		mcp_event_line(app, line, n);
}

/* A paste, a composition and a name, on a line a reader parses by shape. */
static void one_line(char *s)
{
	text_one_line(s, ' ');
}

void echo_event(const App *app, const FnlEvent *ev)
{
	switch (ev->type) {
	case FNL_EVENT_KEY:
		/* A repeat is its own word rather than a press with a flag after it,
		 * so a harness counting presses cannot count one by not looking. */
		echo(app, "key %s %s", key_name(ev->key.key),
			 !ev->key.pressed ? "release"
			 : ev->key.repeat ? "repeat"
							  : "press");
		break;
	case FNL_EVENT_BUTTON:
		/* The click count is a suffix on the press, not a line of its own: a
		 * harness driving a double-click reads the second press as "double",
		 * and a line beginning "(click" would be an event nobody names. */
		if (ev->button.pressed && ev->button.clicks > 1)
			echo(app, "button %s press %s %s (click %d)",
				 button_name(ev->button.button), DEC(ev->button.x, 1),
				 DEC(ev->button.y, 1), ev->button.clicks);
		else
			echo(app, "button %s %s %s %s", button_name(ev->button.button),
				 ev->button.pressed ? "press" : "release",
				 DEC(ev->button.x, 1), DEC(ev->button.y, 1));
		break;
	case FNL_EVENT_MOTION:
		echo(app, "motion %s %s", DEC(ev->motion.x, 1), DEC(ev->motion.y, 1));
		break;
	case FNL_EVENT_RELATIVE:
		echo(app, "relative %s %s", DEC(ev->relative.dx, 1),
			 DEC(ev->relative.dy, 1));
		break;
	case FNL_EVENT_SCROLL:
		echo(app, "scroll %s %s at %s %s", DEC(ev->scroll.dx, 2),
			 DEC(ev->scroll.dy, 2), DEC(ev->scroll.x, 1),
			 DEC(ev->scroll.y, 1));
		break;
	case FNL_EVENT_ENTER:
		echo(app, "enter %s %s", DEC(ev->presence.x, 1),
			 DEC(ev->presence.y, 1));
		break;
	case FNL_EVENT_LEAVE:
		echo(app, "leave %s %s", DEC(ev->presence.x, 1),
			 DEC(ev->presence.y, 1));
		break;
	case FNL_EVENT_FOCUS: echo(app, "focus %d", (int)ev->focus.focused); break;
	case FNL_EVENT_CLOSE: echo(app, "close"); break;

	/* The notifications. Echoed on the same terms as the input above -- a
	 * harness driving this program cannot see the titlebar's own controls act,
	 * so what they changed has to arrive as a line it can read. */
	case FNL_EVENT_RESIZE:
		echo(app, "resize %d %d pt %d %d px", ev->resize.w_pt, ev->resize.h_pt,
			 ev->resize.w_px, ev->resize.h_px);
		break;
	case FNL_EVENT_SCALE: echo(app, "scale %d", ev->scale.scale120); break;
	case FNL_EVENT_WINDOW:
		echo(app, "window fs %d max %d", (int)ev->window.fullscreen,
			 (int)ev->window.maximized);
		break;
	case FNL_EVENT_ANTIALIAS:
		echo(app, "antialias %s",
			 ev->antialias.aa == FNL_AA_MSAA   ? "fsaa"
			 : ev->antialias.aa == FNL_AA_MLAA ? "mlaa"
			 : ev->antialias.aa == FNL_AA_TAAU ? "taau"
											   : "none");
		break;
	case FNL_EVENT_SCENE_SIZE:
		echo(app, "scene %d %d", ev->scene.w_px, ev->scene.h_px);
		break;
	case FNL_EVENT_CAPTURE:
		echo(app, "capture %d", (int)ev->capture.captured);
		break;
	case FNL_EVENT_LOST: echo(app, "lost %u", ev->lost.count); break;
	case FNL_EVENT_IMAGE_LOST:
		echo(app, "image-lost %d", (int)ev->image_lost.lost);
		break;
	case FNL_EVENT_CLAIM_FOCUS:
		echo(app, "claim-focus %d", ev->claim_focus.claim);
		break;
	case FNL_EVENT_COLOR:
		echo(app, "colour %s %s %s",
			 app_color_key(ev->color.color.space),
			 DEC(ev->color.color.sdr_scale, 3), DEC(ev->color.color.peak, 3));
		break;
	case FNL_EVENT_OUTPUT_HDR: {
		static const char *const SAYS[] = { "?", "no", "yes" };
		FnlOutputHdr h;
		h.size = sizeof h;
		if (fnl_output_hdr(app, &h))
			echo(app, "output-hdr capable %s enabled %s offered %s headroom "
				 "%s peak %s white %s",
				 SAYS[h.capable], SAYS[h.enabled], SAYS[1 + h.offered],
				 DEC(h.headroom, 3), DEC(h.peak_nits, 1),
				 DEC(h.white_nits, 1));
		break;
	}
	case FNL_EVENT_COMPOSE: {
		char buf[128];
		fnl_compose_text(app, buf, sizeof buf);
		one_line(buf);
		echo(app, "compose %u %s", ev->compose.length, buf);
		break;
	}
	case FNL_EVENT_CLIPBOARD: {
		/* The head of it. A paste can be a megabyte and this is one line. */
		char buf[128];
		fnl_clipboard_text(app, buf, sizeof buf);
		one_line(buf);
		echo(app, "clipboard %u %s", ev->clipboard.length, buf);
		break;
	}
	case FNL_EVENT_SCREENSHOT:
		echo(app, "screenshot %d %d", ev->screenshot.w_px,
			 ev->screenshot.h_px);
		break;
	case FNL_EVENT_OUTPUT: {
		char name[OUTPUT_NAME_MAX];
		snprintf(name, sizeof name, "%s", fnl_output_name(app));
		one_line(name);
		echo(app, "output %d %d pt %s", ev->output.w_pt, ev->output.h_pt, name);
		break;
	}
	case FNL_EVENT_OUTPUT_LIST:
		echo(app, "outputs %d", ev->output_list.count);
		break;
	case FNL_EVENT_GPU: {
		/* The index, the renderer's key and the name: what a harness moving
		 * the window between GPUs checks it landed on. */
		char name[GPU_NAME_MAX];
		snprintf(name, sizeof name, "%s", fnl_gpu_name(app));
		one_line(name);
		echo(app, "gpu %d %s %s", ev->gpu.index,
			 app_renderer_key(ev->gpu.renderer), name);
		break;
	}
	case FNL_EVENT_TEXT:
		/* The number as well as the character: a harness comparing against
		 * what it typed should not depend on its terminal's encoding, and a
		 * space is otherwise a field that is not there. */
		echo(app, "text U+%04X %s", (unsigned)ev->text.codepoint,
			 ev->text.utf8);
		break;
	case FNL_EVENT_TOUCH_DOWN:
	case FNL_EVENT_TOUCH_MOVE:
	case FNL_EVENT_TOUCH_UP:
	case FNL_EVENT_TOUCH_CANCEL:
		echo(app, "touch %s %d %s %s pressure %s",
			 ev->type == FNL_EVENT_TOUCH_DOWN   ? "down"
			 : ev->type == FNL_EVENT_TOUCH_MOVE ? "move"
			 : ev->type == FNL_EVENT_TOUCH_UP   ? "up"
												: "cancel",
			 ev->touch.id, DEC(ev->touch.x, 1), DEC(ev->touch.y, 1),
			 DEC(ev->touch.pressure, 2));
		break;
	case FNL_EVENT_PEN: {
		/* The flags as words, each present or not, so a harness reads the
		 * tip going down without knowing the bits. */
		const uint32_t f = ev->pen.flags;
		echo(app, "pen %s %s pressure %s tilt %s %s%s%s%s%s%s",
			 DEC(ev->pen.x, 1), DEC(ev->pen.y, 1), DEC(ev->pen.pressure, 2),
			 DEC(ev->pen.tilt_x, 1), DEC(ev->pen.tilt_y, 1),
			 f & FNL_PEN_IN_RANGE ? " range" : " away",
			 f & FNL_PEN_TIP ? " tip" : "",
			 f & FNL_PEN_BARREL_1 ? " barrel1" : "",
			 f & FNL_PEN_BARREL_2 ? " barrel2" : "",
			 f & FNL_PEN_ERASER ? " eraser" : "");
		break;
	}
	case FNL_EVENT_PAD_ADDED: {
		char name[64];
		fnl_pad_name(app, ev->pad.pad, name, sizeof name);
		one_line(name);
		echo(app, "pad added %d %s", ev->pad.pad, name);
		break;
	}
	case FNL_EVENT_PAD_REMOVED: echo(app, "pad removed %d", ev->pad.pad); break;
	case FNL_EVENT_PAD_BUTTON:
		/* A raw button by its number, a mapped one by its name: the two
		 * are told apart by the word "raw". */
		if (ev->pad.flags & FNL_PAD_RAW)
			echo(app, "pad button %d raw %d %s", ev->pad.pad,
				 ev->pad.control, ev->pad.value > 0.5f ? "press" : "release");
		else
			echo(app, "pad button %d %s %s", ev->pad.pad,
				 echo_pad_button_name(ev->pad.control),
				 ev->pad.value > 0.5f ? "press" : "release");
		break;

	default:
		/* A type added without a case here. Printed rather than dropped,
		 * because a harness noticing an unfamiliar number is how the next
		 * one gets a line of its own. */
		echo(app, "type%d", (int)ev->type);
		break;
	}
}
