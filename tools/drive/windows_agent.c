/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * fenestal-agent: what a Windows desktop can be *asked* about a window, for a
 * harness that is not on it, and on a machine with no devices of its own to
 * borrow, what it can be *made to do*. The harness copies it in and starts it
 * there (agent.c); it takes one connection and answers one line a question
 * until told to go:
 *
 *   fenestal-agent <name>
 *
 * The name is two sockets' in the user's %TEMP%: `<name>.sock` for the
 * questions, `<name>-run.sock` for what a program it starts says. The harness
 * reaches them as it reaches a program's port, by the bridge
 * (tools/mcpbridge.c) run over ssh. Files and not ports: what arrives here is
 * run, and a port on the loopback is every account's to connect to, or to bind
 * beside the one ssh holds for a forward.
 *
 * Two halves. The first is what x11q.c asks of an X server -- the rectangle,
 * the focus, the monitor, the pointer -- and the clipboard's other program,
 * since xclip is on the wrong desktop. The second is the hands': the input
 * is SendInput and the program is this one's child.
 *
 * C and not a script, because every answer is a user32 call: built in the
 * Windows trees beside fenestal-mcp, so a round starts no compiler on the
 * laptop and reads no runtime but the system's.
 */

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <afunix.h>
#include <windows.h>
#include <tlhelp32.h>

#include <stdarg.h>
#include <stdbool.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "../../src/core/mcp_path.h"

#ifndef WSA_FLAG_NO_HANDLE_INHERIT
#define WSA_FLAG_NO_HANDLE_INHERIT 0x80
#endif

#if defined(__GNUC__) || defined(__clang__)
#define AGENT_PRINTF(f, a) __attribute__((format(printf, f, a)))
#else
#define AGENT_PRINTF(f, a)
#endif

/* ---- text: a growing buffer, base64, UTF-8 and UTF-16 ------------------ */

typedef struct {
	char  *p;
	size_t n, cap;
} Buf;

static bool buf_room(Buf *b, size_t more)
{
	if (b->p && more < b->cap - b->n)
		return true;
	size_t cap = b->cap ? b->cap : 256;
	while (more >= cap - b->n) {
		if (cap > SIZE_MAX / 2)
			return false;
		cap *= 2;
	}
	char *q = realloc(b->p, cap);
	if (!q)
		return false;
	b->p   = q;
	b->cap = cap;
	return true;
}

static void buf_add(Buf *b, const char *s, size_t n)
{
	if (!buf_room(b, n))
		return;
	memcpy(b->p + b->n, s, n);
	b->n += n;
	b->p[b->n] = '\0';
}

static void buf_adds(Buf *b, const char *s)
{
	buf_add(b, s, strlen(s));
}

static void buf_addf(Buf *b, const char *fmt, ...) AGENT_PRINTF(2, 3);
static void buf_addf(Buf *b, const char *fmt, ...)
{
	va_list ap, again;
	va_start(ap, fmt);
	va_copy(again, ap);
	const int n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	if (n >= 0 && buf_room(b, (size_t)n)) {
		vsnprintf(b->p + b->n, (size_t)n + 1, fmt, again);
		b->n += (size_t)n;
	}
	va_end(again);
}

static void buf_free(Buf *b)
{
	free(b->p);
	*b = (Buf){ 0 };
}

static const char B64[] =
	"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void b64_enc(Buf *b, const unsigned char *s, size_t n)
{
	for (size_t i = 0; i < n; i += 3) {
		const unsigned v = (unsigned)s[i] << 16 |
						   (i + 1 < n ? (unsigned)s[i + 1] << 8 : 0u) |
						   (i + 2 < n ? (unsigned)s[i + 2] : 0u);
		char q[4] = { B64[v >> 18 & 63], B64[v >> 12 & 63],
					  i + 1 < n ? B64[v >> 6 & 63] : '=',
					  i + 2 < n ? B64[v & 63] : '=' };
		buf_add(b, q, 4);
	}
}

static int b64_val(char c)
{
	const char *at = c ? strchr(B64, c) : NULL;
	return at ? (int)(at - B64) : -1;
}

/* Decoded and NUL-terminated, malloc'd; NULL where `s` is not base64. */
static char *b64_dec(const char *s)
{
	const size_t len = strlen(s);
	char        *out = malloc(len / 4 * 3 + 4);
	if (!out)
		return NULL;
	size_t   k    = 0;
	unsigned acc  = 0;
	int      bits = 0;
	for (size_t i = 0; i < len; i++) {
		if (s[i] == '=')
			break;
		const int v = b64_val(s[i]);
		if (v < 0) {
			free(out);
			return NULL;
		}
		acc = (acc << 6 | (unsigned)v) & 0xffffffu;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out[k++] = (char)(acc >> bits & 0xff);
		}
	}
	out[k] = '\0';
	return out;
}

/* UTF-8 as Windows' UTF-16, malloc'd; an ill-formed byte is U+FFFD. */
static wchar_t *wide(const char *s)
{
	const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
	if (n <= 0)
		return NULL;
	wchar_t *w = malloc((size_t)n * sizeof *w);
	if (w && MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) <= 0) {
		free(w);
		return NULL;
	}
	return w;
}

/* `len` UTF-16 units of `w` (-1: to its NUL) as UTF-8, malloc'd; its
 * length in bytes in `*out_n` where that is asked. */
static char *narrow(const wchar_t *w, int len, size_t *out_n)
{
	const int n = WideCharToMultiByte(CP_UTF8, 0, w, len, NULL, 0, NULL,
									  NULL);
	char     *s = malloc((size_t)(n > 0 ? n : 0) + 1);
	if (!s)
		return NULL;
	if (n > 0)
		WideCharToMultiByte(CP_UTF8, 0, w, len, s, n, NULL, NULL);
	s[n > 0 ? n : 0] = '\0';
	if (out_n)
		*out_n = n > 0 ? strnlen(s, (size_t)n) : 0;
	return s;
}

/* A base64 word as UTF-16, malloc'd; NULL where it is not one. */
static wchar_t *b64_wide(const char *s)
{
	char *u = b64_dec(s);
	if (!u)
		return NULL;
	wchar_t *w = wide(u);
	free(u);
	return w;
}

static void win_error(Buf *r, DWORD code)
{
	wchar_t    *msg = NULL;
	const DWORD n   = FormatMessageW(
		  FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
			  FORMAT_MESSAGE_IGNORE_INSERTS,
		  NULL, code, 0, (LPWSTR)&msg, 0, NULL);
	char *u = n ? narrow(msg, (int)n, NULL) : NULL;
	if (msg)
		LocalFree(msg);
	/* One line: the message's own line ends go. */
	for (char *c = u; c && *c; c++)
		if (*c == '\r' || *c == '\n')
			*c = ' ';
	for (size_t l = u ? strlen(u) : 0; l && u[l - 1] == ' '; l--)
		u[l - 1] = '\0';
	buf_addf(r, "error %lu%s%s", (unsigned long)code, u && *u ? ": " : "",
			 u ? u : "");
	free(u);
}

static bool to_int(const char *s, long *v)
{
	char *end = NULL;
	*v        = strtol(s, &end, 10);
	return *s && end && !*end;
}

/* ---- the window found, and the desktop's questions -------------------- */

static HWND   g_hwnd;
static DWORD  g_pid;
/* The program this agent started, on the machine where it starts one. */
static HANDLE g_child;

/* A process's name as Windows lists it, its ".exe" off. */
static bool process_name(DWORD pid, wchar_t *out, size_t n)
{
	HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (!h)
		return false;
	wchar_t path[1024];
	DWORD   len = (DWORD)(sizeof path / sizeof path[0]);
	const BOOL ok = QueryFullProcessImageNameW(h, 0, path, &len);
	CloseHandle(h);
	if (!ok)
		return false;
	const wchar_t *base = wcsrchr(path, L'\\');
	base                = base ? base + 1 : path;
	size_t l            = wcslen(base);
	if (l > 4 && !_wcsicmp(base + l - 4, L".exe"))
		l -= 4;
	if (l >= n)
		return false;
	memcpy(out, base, l * sizeof *out);
	out[l] = L'\0';
	return true;
}

typedef struct {
	const wchar_t *image, *title;
	DWORD          pid; /* the process's windows alone, for closetitled */
	HWND           found;
	DWORD          owner;
} Seek;

static BOOL CALLBACK seek_one(HWND h, LPARAM l)
{
	Seek *s = (Seek *)l;
	if (!IsWindowVisible(h))
		return TRUE;
	DWORD p = 0;
	GetWindowThreadProcessId(h, &p);
	if (s->pid && p != s->pid)
		return TRUE;
	wchar_t text[512];
	text[0] = L'\0';
	GetWindowTextW(h, text, (int)(sizeof text / sizeof text[0]));
	if (!wcsstr(text, s->title))
		return TRUE;
	if (s->image) {
		wchar_t name[300];
		if (!process_name(p, name, sizeof name / sizeof name[0]) ||
			_wcsicmp(name, s->image) != 0)
			return TRUE;
	}
	s->found = h;
	s->owner = p;
	return FALSE;
}

/* The first window of a process called `image` whose title has `title` in
 * it. Both, because the title alone is any Fenestal window an earlier run
 * left up, and the process alone has windows that are not this one. */
static bool find(const char *image, const char *title)
{
	wchar_t *wi = wide(image), *wt = wide(title);
	Seek     s  = { .image = wi, .title = wt };
	if (wi && wt)
		EnumWindows(seek_one, (LPARAM)&s);
	free(wi);
	free(wt);
	g_hwnd = s.found;
	g_pid  = s.owner;
	return s.found != NULL;
}

/* When this agent last sent input, as a tick count. */
static volatile DWORD g_sent;
static wchar_t       *g_sent_file;

/* Windows refuses the foreground to a process the user is not typing into,
 * which is every process a harness starts. A thread attached to the
 * foreground window's input is treated as that window's own, so the request
 * is honoured; and where that is refused too, a key pressed by this process
 * makes it the one that had the last input. Alt, because alone it types
 * nothing. */
static bool foreground(void)
{
	if (IsIconic(g_hwnd))
		ShowWindow(g_hwnd, SW_RESTORE);
	if (GetForegroundWindow() == g_hwnd)
		return true;
	const DWORD me = GetCurrentThreadId();
	const DWORD fg = GetWindowThreadProcessId(GetForegroundWindow(), NULL);
	const bool  joined =
		fg != 0 && fg != me && AttachThreadInput(me, fg, TRUE);
	BringWindowToTop(g_hwnd);
	SetForegroundWindow(g_hwnd);
	if (joined)
		AttachThreadInput(me, fg, FALSE);
	if (GetForegroundWindow() != g_hwnd) {
		keybd_event(VK_MENU, 0, 0, 0);
		SetForegroundWindow(g_hwnd);
		keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
		g_sent = GetTickCount();
	}
	return GetForegroundWindow() == g_hwnd;
}

/* The clipboard is held by another program at times -- a clipboard manager,
 * or a remote session's sharing -- so it is asked again for two seconds. */
static bool clip_open(void)
{
	for (int i = 0; i < 100; i++) {
		if (OpenClipboard(NULL))
			return true;
		Sleep(20);
	}
	return false;
}

static void clip_get(Buf *r)
{
	if (!clip_open()) {
		buf_adds(r, "err the clipboard stayed busy");
		return;
	}
	char  *u  = NULL;
	size_t un = 0;
	HANDLE h  = GetClipboardData(CF_UNICODETEXT);
	if (h) {
		const wchar_t *p = GlobalLock(h);
		if (p) {
			/* No further than the memory, whether or not it ends. */
			const size_t cap = GlobalSize(h) / sizeof(wchar_t);
			const size_t len = wcsnlen(p, cap);
			u = narrow(p, len < INT_MAX ? (int)len : INT_MAX, &un);
			GlobalUnlock(h);
		}
	}
	CloseClipboard();
	buf_adds(r, "ok ");
	b64_enc(r, (const unsigned char *)(u ? u : ""), u ? un : 0);
	free(u);
}

static void clip_put(Buf *r, const char *b64)
{
	wchar_t *w = b64_wide(b64);
	if (!w) {
		buf_adds(r, "err clipput wants base64 text");
		return;
	}
	const size_t bytes = (wcslen(w) + 1) * sizeof *w;
	/* GMEM_MOVEABLE, which is the only kind the clipboard takes. */
	HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
	void   *p = h ? GlobalLock(h) : NULL;
	if (!p) {
		if (h)
			GlobalFree(h);
		free(w);
		buf_adds(r, "err no memory for the clipboard");
		return;
	}
	memcpy(p, w, bytes);
	GlobalUnlock(h);
	free(w);
	if (!clip_open()) {
		GlobalFree(h);
		buf_adds(r, "err the clipboard stayed busy");
		return;
	}
	EmptyClipboard();
	/* The clipboard owns the memory once this succeeds, and only then. */
	if (!SetClipboardData(CF_UNICODETEXT, h)) {
		GlobalFree(h);
		CloseClipboard();
		buf_adds(r, "err SetClipboardData: ");
		win_error(r, GetLastError());
		return;
	}
	CloseClipboard();
	buf_adds(r, "ok");
}

/* The client rectangle, which for a Fenestal window is the window:
 * WM_NCCALCSIZE takes the frame to nothing. Asked this way so that the
 * answer is the area the library lays out in either way. */
static void rect(Buf *r)
{
	RECT  c;
	POINT o = { 0, 0 };
	if (!GetClientRect(g_hwnd, &c) || !ClientToScreen(g_hwnd, &o)) {
		buf_adds(r, "err no rectangle");
		return;
	}
	buf_addf(r, "ok %ld %ld %ld %ld", (long)o.x, (long)o.y, (long)c.right,
			 (long)c.bottom);
}

/* A monitor's device name, its "\\.\" off, as UTF-8 in `out`. */
static void mon_name(const MONITORINFOEXW *mi, char *out, size_t n)
{
	const wchar_t *d = mi->szDevice;
	if (!wcsncmp(d, L"\\\\.\\", 4))
		d += 4;
	char *u = narrow(d, -1, NULL);
	snprintf(out, n, "%s", u ? u : "");
	free(u);
}

static void monitor(Buf *r)
{
	const POINT    origin = { 0, 0 };
	const HMONITOR m =
		IsWindow(g_hwnd)
			? MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST)
			: MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
	MONITORINFOEXW mi;
	memset(&mi, 0, sizeof mi);
	mi.cbSize = (DWORD)sizeof mi;
	if (!GetMonitorInfoW(m, (MONITORINFO *)&mi)) {
		buf_adds(r, "err no monitor");
		return;
	}
	char name[100];
	mon_name(&mi, name, sizeof name);
	const RECT a = mi.rcMonitor, w = mi.rcWork;
	buf_addf(r, "ok %s %ld %ld %ld %ld %ld %ld %ld %ld", name, (long)a.left,
			 (long)a.top, (long)(a.right - a.left), (long)(a.bottom - a.top),
			 (long)w.left, (long)w.top, (long)(w.right - w.left),
			 (long)(w.bottom - w.top));
}

static BOOL CALLBACK monitor_one(HMONITOR m, HDC dc, LPRECT clip, LPARAM l)
{
	(void)dc;
	(void)clip;
	Buf           *r = (Buf *)l;
	MONITORINFOEXW mi;
	memset(&mi, 0, sizeof mi);
	mi.cbSize = (DWORD)sizeof mi;
	if (!GetMonitorInfoW(m, (MONITORINFO *)&mi))
		return TRUE;
	char name[100];
	mon_name(&mi, name, sizeof name);
	const RECT a = mi.rcMonitor;
	buf_addf(r, " %s %lu %ld %ld %ld %ld", name,
			 (unsigned long)(mi.dwFlags & MONITORINFOF_PRIMARY),
			 (long)a.left, (long)a.top, (long)(a.right - a.left),
			 (long)(a.bottom - a.top));
	return TRUE;
}

/* Every monitor, six words each: the name as monitor() gives it, 1 for the
 * primary, and the rectangle. */
static void monitors(Buf *r)
{
	buf_adds(r, "ok");
	EnumDisplayMonitors(NULL, NULL, monitor_one, (LPARAM)r);
}

/* A layout's handle as eight hex digits. Windows sign-extends one into a
 * pointer and hkl() does the same going back, so the two round-trip. */
static void hex(Buf *r, HKL h)
{
	buf_addf(r, "%08lx", (unsigned long)((uintptr_t)h & 0xffffffffu));
}

static HKL hkl(const char *hexs)
{
	const unsigned long v = strtoul(hexs, NULL, 16);
	return (HKL)(intptr_t)(int32_t)(uint32_t)v;
}

/* The layout loaded here that the session did not have: the session's until
 * the logoff, so let_go() unloads it where a harness went before it asked
 * for that. */
static HKL g_layout;

/* Load a layout by its registry name, without making it anybody's: the
 * handle, and whether the session had it already -- which is whether it is
 * this harness's to unload afterwards. Every layout Windows ships can be
 * loaded this way; none has to be in the user's list of languages. */
static void layout_load(Buf *r, const char *klid)
{
	HKL       had[64];
	const int n  = GetKeyboardLayoutList(64, had);
	wchar_t  *wk = wide(klid);
	/* KLF_NOTELLSHELL: not the taskbar's business. */
	const HKL h = wk ? LoadKeyboardLayoutW(wk, KLF_NOTELLSHELL) : NULL;
	free(wk);
	if (!h) {
		buf_addf(r, "err no layout %s", klid);
		return;
	}
	int was = 0;
	for (int i = 0; i < n && i < 64; i++)
		if (had[i] == h)
			was = 1;
	if (!was)
		g_layout = h;
	buf_adds(r, "ok ");
	hex(r, h);
	buf_addf(r, " %d", was);
}

/* ---- the laptop's half: input, a program, a picture -------------------- */

/* SendInput enters above the device drivers: Windows marks the event
 * injected and then delivers it as it would a real one, raw input included.
 * Refused when the input desktop is not this one -- the lock screen, a
 * consent prompt -- and by a window more privileged than this process, which
 * nothing this project builds is. */
static bool send_one(INPUT *i)
{
	if (SendInput(1, i, (int)sizeof *i) != 1)
		return false;
	g_sent = GetTickCount();
	return true;
}

static bool send_answer(Buf *r, INPUT *i)
{
	if (send_one(i)) {
		buf_adds(r, "ok");
		return true;
	}
	buf_adds(r, "err the input was refused: ");
	win_error(r, GetLastError());
	return false;
}

static INPUT mouse_input(long dx, long dy, DWORD data, DWORD flags)
{
	INPUT i;
	memset(&i, 0, sizeof i);
	i.type           = INPUT_MOUSE;
	i.mi.dx          = dx;
	i.mi.dy          = dy;
	i.mi.mouseData   = data;
	i.mi.dwFlags     = flags;
	return i;
}

static void mouse(Buf *r, long dx, long dy, DWORD data, DWORD flags)
{
	INPUT i = mouse_input(dx, dy, data, flags);
	send_answer(r, &i);
}

/* Whether somebody is at this machine, which a harness about to type into
 * its desktop wants to know first. Windows says when the last input was and
 * not whose, and the last input is usually an earlier round's. So each agent
 * leaves the time of its own last one in a file as it goes, and input no
 * later than that is nobody's hand.
 *
 * Milliseconds since a hand was last on it, or -1 for none since the
 * harness's own. A tick count starts again at a restart, when the file is
 * ahead of the clock and says nothing. */
static void idle(Buf *r, const char *b64)
{
	wchar_t *file = b64_wide(b64);
	if (!file) {
		buf_adds(r, "err idle wants a file");
		return;
	}
	free(g_sent_file);
	g_sent_file        = file;
	LASTINPUTINFO li   = { .cbSize = (UINT)sizeof li };
	if (!GetLastInputInfo(&li)) {
		buf_adds(r, "err no last input");
		return;
	}
	const DWORD now  = GetTickCount();
	DWORD       ours = 0;
	FILE       *f    = _wfopen(file, L"rb");
	if (f) {
		char t[32] = "";
		const size_t got = fread(t, 1, sizeof t - 1, f);
		t[got]           = '\0';
		ours             = (DWORD)strtoul(t, NULL, 10);
		fclose(f);
	}
	if (ours != 0 && ours <= now && li.dwTime <= ours + 100) {
		buf_adds(r, "ok -1");
		return;
	}
	buf_addf(r, "ok %lu", (unsigned long)(now - li.dwTime));
}

static void leave_mark(void)
{
	if (!g_sent_file || g_sent == 0)
		return;
	FILE *f = _wfopen(g_sent_file, L"wb");
	if (!f)
		return;
	fprintf(f, "%lu", (unsigned long)g_sent);
	fclose(f);
}

/* An absolute move ranges over 0..65535 across every monitor together,
 * whatever their sizes, and Windows divides it back down. The middle of the
 * pixel is asked for, so that the division lands on it and not on its
 * neighbour. */
static void warp(Buf *r, long x, long y)
{
	const long long vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
	const long long vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
	const long long vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
	const long long vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
	if (vw <= 0 || vh <= 0) {
		buf_adds(r, "err no desktop to move over");
		return;
	}
	mouse(r, (long)(((x - vx) * 65536 + 32768) / vw),
		  (long)(((y - vy) * 65536 + 32768) / vh), 0,
		  MOUSEEVENTF_MOVE | MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_ABSOLUTE);
}

/* A held key repeats because its keyboard says it again, or the keyboard's
 * driver does: below SendInput either way, so a key this presses and holds
 * would be shown once and never again. The repeat is therefore made here,
 * as the driver makes it -- the press sent again, after the delay and at the
 * rate this user has set -- for the newest key down and until that key comes
 * up. g_held guards all of it, and the mouse buttons down beside it. */
static CRITICAL_SECTION g_held;
/* The mouse buttons the harness pressed and has not let go, as DOWN flags:
 * let_go() sends each one's UP. */
static DWORD g_buttons;
static LONG  g_holding;
static INPUT g_held_key;
static bool  g_held_down;
/* Every key down, and not only the newest: a chord's modifiers go down first
 * and are never the one that repeats, and let_go() releases all. */
#define KEYS_DOWN_MAX 64
static INPUT g_keys[KEYS_DOWN_MAX];
static int   g_nkeys;

static bool same_key(const INPUT *a, const INPUT *b)
{
	return a->ki.wScan == b->ki.wScan && a->ki.wVk == b->ki.wVk &&
		   ((a->ki.dwFlags ^ b->ki.dwFlags) & KEYEVENTF_EXTENDEDKEY) == 0;
}

typedef struct {
	INPUT i;
	LONG  mine;
	DWORD wait, every;
} Repeat;

static DWORD WINAPI repeat_main(LPVOID p)
{
	Repeat *rp = p;
	Sleep(rp->wait);
	for (;;) {
		EnterCriticalSection(&g_held);
		const bool go = g_holding == rp->mine;
		if (go)
			send_one(&rp->i);
		LeaveCriticalSection(&g_held);
		if (!go)
			break;
		Sleep(rp->every);
	}
	free(rp);
	return 0;
}

static void typematic(const INPUT *i)
{
	const bool down = (i->ki.dwFlags & KEYEVENTF_KEYUP) == 0;
	EnterCriticalSection(&g_held);
	int at = -1;
	for (int k = 0; k < g_nkeys && at < 0; k++)
		if (same_key(&g_keys[k], i))
			at = k;
	if (down && at < 0 && g_nkeys < KEYS_DOWN_MAX)
		g_keys[g_nkeys++] = *i;
	else if (!down && at >= 0)
		g_keys[at] = g_keys[--g_nkeys];
	if (!down && !(g_held_down && same_key(&g_held_key, i))) {
		LeaveCriticalSection(&g_held); /* some other key's release */
		return;
	}
	const LONG mine = ++g_holding;
	g_held_down     = down;
	if (!down) {
		LeaveCriticalSection(&g_held);
		return;
	}
	g_held_key = *i;
	/* SPI_GETKEYBOARDDELAY: 0..3, a quarter of a second each.
	 * SPI_GETKEYBOARDSPEED: 0..31, for 2.5 to 30 a second. */
	UINT  d = 1;
	DWORD s = 31;
	if (!SystemParametersInfoW(SPI_GETKEYBOARDDELAY, 0, &d, 0))
		d = 1;
	if (!SystemParametersInfoW(SPI_GETKEYBOARDSPEED, 0, &s, 0))
		s = 31;
	Repeat *rp = malloc(sizeof *rp);
	if (rp) {
		rp->i     = *i;
		rp->mine  = mine;
		rp->wait  = 250 * (d + 1);
		rp->every = (DWORD)(1000.0 / (2.5 + (double)s * 27.5 / 31.0));
		HANDLE t  = CreateThread(NULL, 0, repeat_main, rp, 0, NULL);
		if (t)
			CloseHandle(t);
		else
			free(rp);
	}
	LeaveCriticalSection(&g_held);
}

/* A key by its scancode, which is what the library reads off the message.
 * Pause is the exception: on the wire it is a six-byte sequence no flag here
 * spells, so it goes by virtual key, with the scancode a keyboard's Pause
 * arrives with beside it. key <scan> <extended> <down> <vk>. */
static void key(Buf *r, char **a, int n)
{
	long scan, vk;
	if (n < 5 || !to_int(a[1], &scan) || !to_int(a[4], &vk)) {
		buf_adds(r, "err key wants a scancode, extended, down and a "
					"virtual key");
		return;
	}
	INPUT i;
	memset(&i, 0, sizeof i);
	i.type      = INPUT_KEYBOARD;
	i.ki.wScan  = (WORD)scan;
	i.ki.wVk    = (WORD)vk;
	DWORD fl    = vk == 0 ? KEYEVENTF_SCANCODE : 0;
	if (!strcmp(a[2], "1"))
		fl |= KEYEVENTF_EXTENDEDKEY;
	const bool down = !strcmp(a[3], "1");
	if (!down)
		fl |= KEYEVENTF_KEYUP;
	i.ki.dwFlags = fl;
	/* A release stops the repeat before it is sent. The repeat thread sends
	 * the press again from under the same lock, so a press already due can
	 * land after the release if the release goes first: the key is then
	 * down again, the program never sees its up, and the next press of it
	 * arrives as a repeat and is dropped. Stopping first makes the release
	 * the last edge of the key, as on a keyboard. */
	if (!down)
		typematic(&i);
	if (send_answer(r, &i) && down)
		typematic(&i);
}

/* What is still down when the harness goes is let go: nothing else would
 * ever send its release. */
static void let_go(void)
{
	EnterCriticalSection(&g_held);
	g_holding++;
	g_held_down = false;
	for (int k = 0; k < g_nkeys; k++) {
		INPUT up = g_keys[k];
		up.ki.dwFlags |= KEYEVENTF_KEYUP;
		send_one(&up);
	}
	g_nkeys = 0;
	static const DWORD DOWN[] = { MOUSEEVENTF_LEFTDOWN,
								  MOUSEEVENTF_RIGHTDOWN,
								  MOUSEEVENTF_MIDDLEDOWN };
	for (int b = 0; b < 3; b++)
		if (g_buttons & DOWN[b]) {
			INPUT i = mouse_input(0, 0, 0, DOWN[b] * 2);
			send_one(&i);
		}
	g_buttons = 0;
	LeaveCriticalSection(&g_held);
	if (g_layout)
		UnloadKeyboardLayout(g_layout);
	g_layout = NULL;
}

static void button(Buf *r, char **a, int n)
{
	/* LEFTDOWN, RIGHTDOWN, MIDDLEDOWN; each one's UP is twice it. */
	static const DWORD DOWN[] = { MOUSEEVENTF_LEFTDOWN,
								  MOUSEEVENTF_RIGHTDOWN,
								  MOUSEEVENTF_MIDDLEDOWN };
	long b;
	if (n < 3 || !to_int(a[1], &b) || b < 1 || b > 3) {
		buf_adds(r, "err button wants 1, 2 or 3 and down");
		return;
	}
	const DWORD fl   = DOWN[b - 1];
	const bool  down = !strcmp(a[2], "1");
	EnterCriticalSection(&g_held);
	if (down)
		g_buttons |= fl;
	else
		g_buttons &= ~fl;
	LeaveCriticalSection(&g_held);
	mouse(r, 0, 0, 0, down ? fl : fl * 2);
}

/* ---- the two sockets ----------------------------------------------------- */

/* The one a relay fetches a program's output from, listening as long as this
 * runs. */
static SOCKET g_runs = INVALID_SOCKET;

static bool sock_path(char *out, size_t cap, const char *name,
					  const char *suffix)
{
	char dir[MCP_PATH_MAX];
	if (!mcp_path_dir(dir, sizeof dir, getenv("TEMP"), getenv("TMP")))
		return false;
	const int n = snprintf(out, cap, "%s\\%s%s.sock", dir, name, suffix);
	return n > 0 && (size_t)n < cap;
}

static SOCKET sock_listen(const char *path)
{
	struct sockaddr_un sa;
	memset(&sa, 0, sizeof sa);
	sa.sun_family  = AF_UNIX;
	const size_t l = strlen(path);
	if (l >= sizeof sa.sun_path)
		return INVALID_SOCKET;
	memcpy(sa.sun_path, path, l + 1);
	/* Not inherited: a program started here that outlived the agent would
	 * hold the harness's connection open behind it. */
	SOCKET s = WSASocketW(AF_UNIX, SOCK_STREAM, 0, NULL, 0,
						  WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
	if (s == INVALID_SOCKET)
		return s;
	if (bind(s, (const struct sockaddr *)&sa, (int)sizeof sa) != 0) {
		closesocket(s);
		return INVALID_SOCKET;
	}
	/* %TEMP% is the user's own where nobody has named another for it. */
	DWORD e = 0;
	if (!mcp_path_own(path, &e))
		fprintf(stderr, "fenestal-agent: %s is as open as its directory "
						"(error %lu)\n", path, (unsigned long)e);
	if (listen(s, 1) != 0) {
		closesocket(s);
		DeleteFileA(path);
		return INVALID_SOCKET;
	}
	return s;
}

/* The next to connect to a listener, waited for so many seconds. */
static SOCKET sock_take(SOCKET l, int seconds)
{
	fd_set rd;
	FD_ZERO(&rd);
	FD_SET(l, &rd);
	struct timeval tv = { seconds, 0 };
	if (select(0, &rd, NULL, NULL, &tv) != 1)
		return INVALID_SOCKET;
	SOCKET s = accept(l, NULL, NULL);
	if (s != INVALID_SOCKET)
		SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
	return s;
}

/* ---- a program on this desktop, its output relayed ---------------------- */

static bool send_all(SOCKET s, const char *p, size_t n)
{
	while (n) {
		const int chunk = n > 1u << 20 ? 1 << 20 : (int)n;
		const int w     = send(s, p, chunk, 0);
		if (w <= 0)
			return false;
		p += w;
		n -= (size_t)w;
	}
	return true;
}

typedef struct {
	SOCKET           s;
	CRITICAL_SECTION lock;
	HANDLE           proc, out, err, out_thread;
	bool             all;
	/* The relay went: nothing more is sent, and the program is ended. */
	volatile LONG gone;
} Run;

static void run_send(Run *r, const char *p, size_t n)
{
	EnterCriticalSection(&r->lock);
	if (!r->gone && !send_all(r->s, p, n))
		InterlockedExchange(&r->gone, 1);
	LeaveCriticalSection(&r->lock);
}

/* Drained, to nowhere unless asked for: a pipe nobody reads fills, and the
 * program then blocks in a write with its message loop stopped. */
static DWORD WINAPI run_out(LPVOID p)
{
	Run  *r = p;
	char  buf[4096];
	DWORD got = 0;
	while (ReadFile(r->out, buf, (DWORD)sizeof buf, &got, NULL) && got > 0)
		if (r->all)
			run_send(r, buf, got);
	return 0;
}

/* Bytes and not lines: what the program wrote is what arrives. The exit
 * code follows a byte no program here prints. */
static DWORD WINAPI run_relay(LPVOID p)
{
	Run  *r = p;
	char  buf[4096];
	DWORD got = 0;
	while (!r->gone && ReadFile(r->err, buf, (DWORD)sizeof buf, &got,
								   NULL) &&
		   got > 0)
		run_send(r, buf, got);
	/* The relay has gone, and with it anybody to run this for. */
	if (r->gone)
		TerminateProcess(r->proc, 1);
	WaitForSingleObject(r->out_thread, INFINITE);
	WaitForSingleObject(r->proc, INFINITE);
	DWORD code = 0;
	if (!r->gone && GetExitCodeProcess(r->proc, &code)) {
		char tail[64];
		const int n = snprintf(tail, sizeof tail, "\x1e" "exit %ld\n",
							   (long)(int32_t)code);
		run_send(r, tail, (size_t)n);
	}
	closesocket(r->s);
	CloseHandle(r->out_thread);
	CloseHandle(r->out);
	CloseHandle(r->err);
	CloseHandle(r->proc);
	DeleteCriticalSection(&r->lock);
	free(r);
	return 0;
}

/* The environment's names compared as Windows compares them, without case;
 * a name may start with '=' (the drives' current directories). */
static size_t env_name_len(const wchar_t *e)
{
	const wchar_t *eq = wcschr(e + (e[0] == L'='), L'=');
	return eq ? (size_t)(eq - e) : wcslen(e);
}

static int env_order(const void *x, const void *y)
{
	const wchar_t *a = *(const wchar_t *const *)x;
	const wchar_t *b = *(const wchar_t *const *)y;
	const size_t   la = env_name_len(a), lb = env_name_len(b);
	const int      c  = _wcsnicmp(a, b, la < lb ? la : lb);
	return c ? c : (la > lb) - (la < lb);
}

/* This process's environment with `kv` (base64 NAME=value words) set over
 * it, sorted as CreateProcess wants it; malloc'd, NULL where a word is not
 * one. */
static wchar_t *env_block(char **kv, int nkv)
{
	wchar_t *mine = GetEnvironmentStringsW();
	if (!mine)
		return NULL;
	size_t n = 0;
	for (const wchar_t *e = mine; *e; e += wcslen(e) + 1)
		n++;
	wchar_t **v     = calloc(n + (size_t)nkv + 1, sizeof *v);
	wchar_t **added = calloc((size_t)nkv + 1, sizeof *added);
	wchar_t  *block = NULL;
	bool      ok    = v && added;
	size_t    k     = 0;
	for (wchar_t *e = mine; ok && *e; e += wcslen(e) + 1)
		v[k++] = e;
	for (int i = 0; ok && i < nkv; i++) {
		wchar_t *w = b64_wide(kv[i]);
		added[i]   = w;
		if (!w || !*w || !wcschr(w + 1, L'=')) {
			ok = false;
			break;
		}
		const size_t l  = env_name_len(w);
		size_t       at = k;
		for (size_t j = 0; j < k; j++)
			if (env_name_len(v[j]) == l && !_wcsnicmp(v[j], w, l))
				at = j;
		v[at] = w;
		if (at == k)
			k++;
	}
	if (ok) {
		qsort(v, k, sizeof *v, env_order);
		size_t len = 1;
		for (size_t j = 0; j < k; j++)
			len += wcslen(v[j]) + 1;
		block = malloc(len * sizeof *block);
		if (block) {
			wchar_t *at = block;
			for (size_t j = 0; j < k; j++) {
				const size_t l = wcslen(v[j]) + 1;
				memcpy(at, v[j], l * sizeof *at);
				at += l;
			}
			*at = L'\0';
		}
	}
	for (int i = 0; added && i < nkv; i++)
		free(added[i]);
	free(added);
	free(v);
	FreeEnvironmentStringsW(mine);
	return block;
}

/* `exe`'s directory, malloc'd; NULL where it names none. */
static wchar_t *dir_of(const wchar_t *exe)
{
	const wchar_t *a = wcsrchr(exe, L'\\'), *b = wcsrchr(exe, L'/');
	const wchar_t *s = !a ? b : !b ? a : a > b ? a : b;
	if (!s)
		return NULL;
	const size_t l = (size_t)(s - exe) + (s == exe || s[-1] == L':');
	wchar_t     *d = malloc((l + 1) * sizeof *d);
	if (d) {
		memcpy(d, exe, l * sizeof *d);
		d[l] = L'\0';
	}
	return d;
}

/* `"exe" args`, as Windows' own runtime splits it again. */
static wchar_t *command_line(const wchar_t *exe, const wchar_t *args)
{
	const size_t l = wcslen(exe) + (args ? wcslen(args) : 0) + 4;
	wchar_t     *c = malloc(l * sizeof *c);
	if (c && args && *args)
		swprintf(c, l, L"\"%ls\" %ls", exe, args);
	else if (c)
		swprintf(c, l, L"\"%ls\"", exe);
	return c;
}

/* run <exe> <command line or -> [<NAME=value> ...], in base64. On this
 * desktop, because this process is on it: a program started from an ssh
 * session has no desktop to open a window on. What it says goes to the relay
 * beside the harness, which connects to this agent's second socket. `all`
 * sends standard output down the same way, for a program that is run to be
 * read and not to be driven. */
static void start(Buf *r, char **a, int n, bool all)
{
	if (n < 3) {
		buf_adds(r, "err run wants a program and its arguments");
		return;
	}
	wchar_t *exe  = b64_wide(a[1]);
	wchar_t *args = strcmp(a[2], "-") ? b64_wide(a[2]) : NULL;
	wchar_t *env  = env_block(a + 3, n - 3);
	wchar_t *cmd  = exe ? command_line(exe, args) : NULL;
	wchar_t *dir  = exe ? dir_of(exe) : NULL;
	SOCKET   s    = INVALID_SOCKET;
	HANDLE   out_r = NULL, out_w = NULL, err_r = NULL, err_w = NULL;
	HANDLE   nul   = INVALID_HANDLE_VALUE;
	LPPROC_THREAD_ATTRIBUTE_LIST list = NULL;
	PROCESS_INFORMATION pi;
	memset(&pi, 0, sizeof pi);
	if (!exe || !cmd || !env || (strcmp(a[2], "-") && !args)) {
		buf_adds(r, "err run's words are not base64 NAME=value");
		goto done;
	}
	/* Before the program, so that nothing it says is said to nobody. The
	 * relay is started a moment before this is asked. */
	s = sock_take(g_runs, 15);
	if (s == INVALID_SOCKET) {
		buf_adds(r, "err no relay came for what the program says");
		goto done;
	}
	SECURITY_ATTRIBUTES sa = { (DWORD)sizeof sa, NULL, TRUE };
	if (!CreatePipe(&out_r, &out_w, &sa, 0) ||
		!CreatePipe(&err_r, &err_w, &sa, 0)) {
		buf_adds(r, "err no pipes: ");
		win_error(r, GetLastError());
		goto done;
	}
	SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
	SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);
	nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
					  &sa, OPEN_EXISTING, 0, NULL);
	if (nul == INVALID_HANDLE_VALUE) {
		buf_adds(r, "err no NUL for the program's input: ");
		win_error(r, GetLastError());
		goto done;
	}
	/* Those three handles and no others: what else this process has open --
	 * another run's relay, the harness's connection -- is not the
	 * program's to keep open after the agent. */
	HANDLE inherit[3] = { nul, out_w, err_w };
	SIZE_T size       = 0;
	InitializeProcThreadAttributeList(NULL, 1, 0, &size);
	list = malloc(size);
	if (!list || !InitializeProcThreadAttributeList(list, 1, 0, &size) ||
		!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
								   inherit, sizeof inherit, NULL, NULL)) {
		free(list);
		list = NULL;
		buf_adds(r, "err no handle list for the program");
		goto done;
	}
	STARTUPINFOEXW si;
	memset(&si, 0, sizeof si);
	si.StartupInfo.cb         = (DWORD)sizeof si;
	si.StartupInfo.dwFlags    = STARTF_USESTDHANDLES;
	si.StartupInfo.hStdInput  = nul;
	si.StartupInfo.hStdOutput = out_w;
	si.StartupInfo.hStdError  = err_w;
	si.lpAttributeList        = list;
	if (!CreateProcessW(NULL, cmd, NULL, NULL, TRUE,
						CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT |
							EXTENDED_STARTUPINFO_PRESENT,
						env, dir, &si.StartupInfo, &pi)) {
		buf_adds(r, "err the program did not start: ");
		win_error(r, GetLastError());
		goto done;
	}
	CloseHandle(pi.hThread);
	if (g_child)
		CloseHandle(g_child);
	g_child = NULL;
	DuplicateHandle(GetCurrentProcess(), pi.hProcess, GetCurrentProcess(),
					&g_child, 0, FALSE, DUPLICATE_SAME_ACCESS);
	Run *run = calloc(1, sizeof *run);
	if (!run) {
		TerminateProcess(pi.hProcess, 1);
		CloseHandle(pi.hProcess);
		buf_adds(r, "err no memory for the relay");
		goto done;
	}
	InitializeCriticalSection(&run->lock);
	run->s    = s;
	run->proc = pi.hProcess;
	run->out  = out_r;
	run->err  = err_r;
	run->all  = all;
	s         = INVALID_SOCKET;
	out_r = err_r = NULL;
	run->out_thread = CreateThread(NULL, 0, run_out, run, 0, NULL);
	HANDLE relay    = run->out_thread
						  ? CreateThread(NULL, 0, run_relay, run, 0, NULL)
						  : NULL;
	if (!relay) {
		/* Ended, so that the drain, if it started, sees its pipe close. */
		TerminateProcess(run->proc, 1);
		if (run->out_thread) {
			WaitForSingleObject(run->out_thread, INFINITE);
			CloseHandle(run->out_thread);
		}
		closesocket(run->s);
		CloseHandle(run->out);
		CloseHandle(run->err);
		CloseHandle(run->proc);
		DeleteCriticalSection(&run->lock);
		free(run);
		buf_adds(r, "err no thread for the relay");
		goto done;
	}
	CloseHandle(relay);
	buf_addf(r, "ok %lu", (unsigned long)pi.dwProcessId);
done:
	if (list) {
		DeleteProcThreadAttributeList(list);
		free(list);
	}
	if (nul != INVALID_HANDLE_VALUE)
		CloseHandle(nul);
	if (out_w)
		CloseHandle(out_w);
	if (err_w)
		CloseHandle(err_w);
	if (out_r)
		CloseHandle(out_r);
	if (err_r)
		CloseHandle(err_r);
	if (s != INVALID_SOCKET)
		closesocket(s);
	free(exe);
	free(args);
	free(env);
	free(cmd);
	free(dir);
}

/* spawn <exe> <command line or -> <log>, all in base64: on this desktop as
 * run is, and then left to itself -- its two streams to the log and not to
 * a relay, and not g_child, so that neither this process going nor the link
 * going stops it. For a program whose point is the time the link is down.
 * Through cmd.exe, which is what opens the log. It is still in the scheduled
 * task's job, so the next round's `schtasks /end` ends it. */
static void spawn(Buf *r, char **a, int n)
{
	if (n < 4) {
		buf_adds(r, "err spawn wants a program, its arguments and a log");
		return;
	}
	wchar_t *exe  = b64_wide(a[1]);
	wchar_t *args = strcmp(a[2], "-") ? b64_wide(a[2]) : NULL;
	wchar_t *logw = b64_wide(a[3]);
	wchar_t *cmd  = NULL, *dir = NULL;
	if (!exe || !logw || (strcmp(a[2], "-") && !args)) {
		buf_adds(r, "err spawn's words are not base64");
		goto done;
	}
	const wchar_t *spec = _wgetenv(L"ComSpec");
	if (!spec || !*spec)
		spec = L"cmd.exe";
	const size_t l = wcslen(spec) + wcslen(exe) + (args ? wcslen(args) : 0) +
					 wcslen(logw) + 40;
	cmd = malloc(l * sizeof *cmd);
	dir = dir_of(exe);
	if (!cmd) {
		buf_adds(r, "err no memory");
		goto done;
	}
	swprintf(cmd, l, L"\"%ls\" /d /s /c \"\"%ls\"%ls%ls > \"%ls\" 2>&1\"",
			 spec, exe, args ? L" " : L"", args ? args : L"", logw);
	STARTUPINFOW si;
	memset(&si, 0, sizeof si);
	si.cb = (DWORD)sizeof si;
	PROCESS_INFORMATION pi;
	if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL,
						dir, &si, &pi)) {
		buf_adds(r, "err the program did not start: ");
		win_error(r, GetLastError());
		goto done;
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	buf_addf(r, "ok %lu", (unsigned long)pi.dwProcessId);
done:
	free(exe);
	free(args);
	free(logw);
	free(cmd);
	free(dir);
}

static void put16(unsigned char *p, unsigned v)
{
	p[0] = (unsigned char)(v & 0xff);
	p[1] = (unsigned char)(v >> 8 & 0xff);
}

static void put32(unsigned char *p, uint32_t v)
{
	put16(p, v & 0xffff);
	put16(p + 2, v >> 16);
}

/* Every monitor together, off the screen's own device context: what the
 * compositor put there, without the pointer. A BMP, the plainest file for
 * the pixels; the harness makes a PNG of it. */
static void shot(Buf *r, const char *b64)
{
	wchar_t *path = b64_wide(b64);
	if (!path) {
		buf_adds(r, "err shot wants a file");
		return;
	}
	const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
	const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
	const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
	const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
	const size_t bytes = vw > 0 && vh > 0 ? 4u * (size_t)vw * (size_t)vh : 0;
	unsigned char *px  = bytes ? malloc(bytes) : NULL;
	if (!px) {
		free(path);
		buf_adds(r, "err no picture of the screen");
		return;
	}
	BITMAPINFO bi;
	memset(&bi, 0, sizeof bi);
	bi.bmiHeader.biSize        = (DWORD)sizeof bi.bmiHeader;
	bi.bmiHeader.biWidth       = vw;
	bi.bmiHeader.biHeight      = vh; /* positive: bottom row first */
	bi.bmiHeader.biPlanes      = 1;
	bi.bmiHeader.biBitCount    = 32;
	bi.bmiHeader.biCompression = BI_RGB;
	bi.bmiHeader.biSizeImage   = (DWORD)bytes;
	HDC     screen = GetDC(NULL);
	HDC     dc     = CreateCompatibleDC(screen);
	HBITMAP bmp    = CreateCompatibleBitmap(screen, vw, vh);
	int     got    = 0;
	if (dc && bmp) {
		HGDIOBJ was = SelectObject(dc, bmp);
		/* SRCCOPY | CAPTUREBLT, the second for layered windows. */
		const BOOL ok =
			BitBlt(dc, 0, 0, vw, vh, screen, vx, vy, SRCCOPY | CAPTUREBLT);
		/* Out of the context first: GetDIBits refuses a bitmap that is
		 * selected into one. */
		SelectObject(dc, was);
		if (ok)
			got = GetDIBits(screen, bmp, 0, (UINT)vh, px, &bi,
							DIB_RGB_COLORS);
	}
	if (bmp)
		DeleteObject(bmp);
	if (dc)
		DeleteDC(dc);
	ReleaseDC(NULL, screen);
	FILE *f = got == vh ? _wfopen(path, L"wb") : NULL;
	free(path);
	if (!f) {
		free(px);
		buf_adds(r, got == vh ? "err the picture's file would not open"
							  : "err no picture of the screen");
		return;
	}
	unsigned char h[54];
	memset(h, 0, sizeof h);
	h[0] = 'B';
	h[1] = 'M';
	put32(h + 2, (uint32_t)(54 + bytes));
	put32(h + 10, 54);
	put32(h + 14, 40);
	put32(h + 18, (uint32_t)vw);
	put32(h + 22, (uint32_t)vh);
	put16(h + 26, 1);
	put16(h + 28, 32);
	put32(h + 34, (uint32_t)bytes);
	const bool ok = fwrite(h, 1, sizeof h, f) == sizeof h &&
					fwrite(px, 1, bytes, f) == bytes;
	free(px);
	if (fclose(f) != 0 || !ok) {
		buf_adds(r, "err the picture was not written");
		return;
	}
	buf_addf(r, "ok %d %d %d %d", vx, vy, vw, vh);
}

/* ---- the laptop's own input, held for a round -------------------------- *
 *
 * Low-level hooks on a thread of their own, whose message loop is what
 * Windows calls them from: every keyboard and mouse event not marked
 * injected -- the laptop's own keys, touchpad and mouse -- is dropped, and
 * what SendInput sends, marked so (LLKHF_INJECTED, LLMHF_INJECTED), goes
 * through. Not BlockInput, which wants an elevated process and lets through
 * only the blocking thread's own SendInput. Ctrl+Alt+Escape gives the input
 * back (held 2), and Windows removes the hooks with the process, so an agent
 * that ends lets go; Ctrl+Alt+Delete is never a hook's to drop. */

static HANDLE         g_holder;
static volatile DWORD g_holder_id;
/* 0 not held, 1 held, 2 given back. */
static volatile LONG  g_hold_state;
/* Set by hold_release() before it posts the quit, and checked by the holder
 * once its hooks are in: the flag is what stops a holder whose quit came
 * before it was listening. */
static volatile LONG g_hold_cancel;
/* The hook thread's alone. */
static bool g_ctrl, g_alt;

static LRESULT CALLBACK key_hook(int code, WPARAM w, LPARAM l)
{
	if (code < 0 || g_hold_state != 1)
		return CallNextHookEx(NULL, code, w, l);
	const KBDLLHOOKSTRUCT *k = (const KBDLLHOOKSTRUCT *)l;
	if (k->flags & LLKHF_INJECTED)
		return CallNextHookEx(NULL, code, w, l);
	const bool  down = w == WM_KEYDOWN || w == WM_SYSKEYDOWN;
	const DWORD vk   = k->vkCode;
	if (vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL)
		g_ctrl = down;
	if (vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU)
		g_alt = down;
	if (down && vk == VK_ESCAPE && g_ctrl && g_alt) {
		InterlockedExchange(&g_hold_state, 2);
		PostThreadMessageW(g_holder_id, WM_QUIT, 0, 0);
	}
	return 1;
}

static LRESULT CALLBACK mouse_hook(int code, WPARAM w, LPARAM l)
{
	const MSLLHOOKSTRUCT *m = (const MSLLHOOKSTRUCT *)l;
	if (code < 0 || g_hold_state != 1 || (m->flags & LLMHF_INJECTED))
		return CallNextHookEx(NULL, code, w, l);
	return 1;
}

static DWORD WINAPI holding(LPVOID unused)
{
	(void)unused;
	MSG m;
	/* The queue made before the thread is named: a quit posted to it from
	 * then on is kept until the loop below takes it. */
	PeekMessageW(&m, NULL, WM_USER, WM_USER, PM_NOREMOVE);
	g_holder_id      = GetCurrentThreadId();
	const HMODULE mod = GetModuleHandleW(NULL);
	HHOOK k = SetWindowsHookExW(WH_KEYBOARD_LL, key_hook, mod, 0);
	HHOOK p = SetWindowsHookExW(WH_MOUSE_LL, mouse_hook, mod, 0);
	if (k && p && !g_hold_cancel) {
		g_ctrl = g_alt = false;
		InterlockedExchange(&g_hold_state, 1);
		/* Never held past input_hold.c's LIMIT, released or not. */
		SetTimer(NULL, 0, 1800u * 1000u, NULL);
		while (GetMessageW(&m, NULL, 0, 0) > 0)
			if (m.message == WM_TIMER)
				break;
	}
	if (k)
		UnhookWindowsHookEx(k);
	if (p)
		UnhookWindowsHookEx(p);
	InterlockedCompareExchange(&g_hold_state, 0, 1);
	return 0;
}

static bool holder_alive(void)
{
	return g_holder && WaitForSingleObject(g_holder, 0) == WAIT_TIMEOUT;
}

static bool hold_release(void)
{
	InterlockedExchange(&g_hold_cancel, 1);
	if (holder_alive()) {
		if (g_holder_id)
			PostThreadMessageW(g_holder_id, WM_QUIT, 0, 0);
		WaitForSingleObject(g_holder, 2000);
	}
	/* One still alive is kept, so that hold() refuses rather than start a
	 * second beside it. */
	if (holder_alive())
		return false;
	if (g_holder)
		CloseHandle(g_holder);
	g_holder = NULL;
	return true;
}

static void hold(Buf *r)
{
	/* A holder still alive holds only while it says so: one given back by
	 * hand, or cancelled, and not yet gone is no hold to report. */
	if (holder_alive()) {
		buf_adds(r, !g_hold_cancel && g_hold_state == 1
						? "ok"
						: "err the last hold has not let go");
		return;
	}
	if (g_holder)
		CloseHandle(g_holder);
	g_hold_state  = 0;
	g_hold_cancel = 0;
	g_holder_id   = 0; /* never a stale holder's to be posted the quit */
	g_holder      = CreateThread(NULL, 0, holding, NULL, 0, NULL);
	for (int i = 0; i < 100 && g_hold_state == 0 && holder_alive(); i++)
		Sleep(20);
	if (g_hold_state == 1) {
		buf_adds(r, "ok");
		return;
	}
	/* Not one that starts holding after the round was told it did not. */
	hold_release();
	buf_adds(r, "err the hooks were refused");
}

/* ---- the questions ----------------------------------------------------- */

static void cpu(Buf *r)
{
	HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, g_pid);
	FILETIME c, x, k, u;
	if (!h || !GetProcessTimes(h, &c, &x, &k, &u)) {
		if (h)
			CloseHandle(h);
		buf_adds(r, "err no such process");
		return;
	}
	CloseHandle(h);
	const unsigned long long t =
		((unsigned long long)k.dwHighDateTime << 32 | k.dwLowDateTime) +
		((unsigned long long)u.dwHighDateTime << 32 | u.dwLowDateTime);
	buf_addf(r, "ok %.7f", (double)t / 1e7);
}

/* Whether the program has that library loaded, which is the one way to know
 * a layer asked for by the environment is there: a loader that cannot load
 * one says so to nobody. */
static void module(Buf *r, const char *name)
{
	wchar_t *want = wide(name);
	HANDLE   snap = INVALID_HANDLE_VALUE;
	/* Refused for a moment while the process loads one. */
	for (int i = 0; want && i < 10 && snap == INVALID_HANDLE_VALUE; i++) {
		snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE |
											TH32CS_SNAPMODULE32,
										g_pid);
		if (snap != INVALID_HANDLE_VALUE || GetLastError() != ERROR_BAD_LENGTH)
			break;
		Sleep(20);
	}
	if (snap == INVALID_HANDLE_VALUE) {
		free(want);
		buf_adds(r, "err the program's libraries cannot be listed: ");
		win_error(r, GetLastError());
		return;
	}
	MODULEENTRY32W me;
	me.dwSize  = (DWORD)sizeof me;
	bool found = false;
	for (BOOL more = Module32FirstW(snap, &me); more && !found;
		 more      = Module32NextW(snap, &me))
		found = !_wcsicmp(me.szModule, want);
	CloseHandle(snap);
	free(want);
	buf_adds(r, found ? "ok 1" : "ok 0");
}

/* The processes called so, ended; how many. */
static void kill_named(Buf *r, char **a, int n)
{
	int    killed = 0;
	HANDLE snap   = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap != INVALID_HANDLE_VALUE) {
		PROCESSENTRY32W pe;
		pe.dwSize = (DWORD)sizeof pe;
		for (BOOL more = Process32FirstW(snap, &pe); more;
			 more      = Process32NextW(snap, &pe)) {
			wchar_t      name[MAX_PATH];
			const size_t l = wcslen(pe.szExeFile);
			memcpy(name, pe.szExeFile, (l + 1) * sizeof *name);
			if (l > 4 && !_wcsicmp(name + l - 4, L".exe"))
				name[l - 4] = L'\0';
			bool hit = false;
			for (int i = 1; i < n && !hit; i++) {
				wchar_t *w = wide(a[i]);
				hit        = w && !_wcsicmp(w, name);
				free(w);
			}
			if (!hit)
				continue;
			HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE,
								   pe.th32ProcessID);
			if (h && TerminateProcess(h, 1)) {
				WaitForSingleObject(h, 3000);
				killed++;
			}
			if (h)
				CloseHandle(h);
		}
		CloseHandle(snap);
	}
	buf_addf(r, "ok %d", killed);
}

/* The process and not the window: a window goes a moment before its
 * process, and only the second is "exited". */
static void alive(Buf *r)
{
	HANDLE h = g_pid ? OpenProcess(SYNCHRONIZE, FALSE, g_pid) : NULL;
	const bool up = h && WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
	if (h)
		CloseHandle(h);
	buf_adds(r, up ? "ok 1" : "ok 0");
}

/* Another window of the program's, by a text of its title, asked to close as
 * its close button would: a second window, which `close` and the window
 * `find` keeps would not reach. */
static void close_titled(Buf *r, char **a, int n)
{
	Buf want = { 0 };
	for (int i = 1; i < n; i++) {
		if (i > 1)
			buf_adds(&want, " ");
		buf_adds(&want, a[i]);
	}
	if (!want.p || !*want.p) {
		buf_free(&want);
		buf_adds(r, "err closetitled wants a title");
		return;
	}
	wchar_t *wt = wide(want.p);
	buf_free(&want);
	Seek s = { .title = wt, .pid = g_pid };
	if (wt && g_pid)
		EnumWindows(seek_one, (LPARAM)&s);
	free(wt);
	if (!s.found) {
		buf_adds(r, "ok 0");
		return;
	}
	buf_adds(r, PostMessageW(s.found, WM_CLOSE, 0, 0) ? "ok 1" : "ok 0");
}

static void answer(Buf *r, char **a, int n)
{
	const char *v = a[0];
	long        x = 0, y = 0;
	if (!strcmp(v, "hold")) {
		hold(r);
		return;
	}
	if (!strcmp(v, "held")) {
		buf_addf(r, "ok %ld", (long)g_hold_state);
		return;
	}
	if (!strcmp(v, "release")) {
		buf_adds(r, hold_release() ? "ok" : "err the hold would not end");
		return;
	}
	if (!strcmp(v, "hello")) {
		buf_addf(r, "ok dpi %u", GetDpiForSystem());
		return;
	}
	if (!strcmp(v, "find")) {
		if (find(n > 1 ? a[1] : "", n > 2 ? a[2] : ""))
			buf_addf(r, "ok %lu", (unsigned long)g_pid);
		else
			buf_adds(r, "ok 0");
		return;
	}
	if (!strcmp(v, "kill")) {
		kill_named(r, a, n);
		return;
	}
	if (!strcmp(v, "ptr")) {
		/* Refused while the input desktop is another one -- a consent
		 * prompt, the lock screen -- and a zeroed point taken for an answer
		 * is a pointer sent to the top-left corner mid-drag. */
		POINT p;
		if (!GetCursorPos(&p))
			buf_adds(r, "err no pointer: the desktop is not the input one");
		else
			buf_addf(r, "ok %ld %ld", (long)p.x, (long)p.y);
		return;
	}
	if (!strcmp(v, "mon")) {
		monitor(r);
		return;
	}
	if (!strcmp(v, "mons")) {
		monitors(r);
		return;
	}
	if (!strcmp(v, "desk")) {
		/* Every monitor together, which is what an absolute pointer ranges
		 * over. */
		buf_addf(r, "ok %d %d %d %d", GetSystemMetrics(SM_XVIRTUALSCREEN),
				 GetSystemMetrics(SM_YVIRTUALSCREEN),
				 GetSystemMetrics(SM_CXVIRTUALSCREEN),
				 GetSystemMetrics(SM_CYVIRTUALSCREEN));
		return;
	}
	if (!strcmp(v, "alive")) {
		alive(r);
		return;
	}
	if (!strcmp(v, "clipget")) {
		clip_get(r);
		return;
	}
	if (!strcmp(v, "clipput")) {
		clip_put(r, n > 1 ? a[1] : "");
		return;
	}
	if (!strcmp(v, "layoutload")) {
		layout_load(r, n > 1 ? a[1] : "");
		return;
	}
	if (!strcmp(v, "layoutdrop")) {
		const HKL h = n > 1 ? hkl(a[1]) : NULL;
		if (h && h == g_layout)
			g_layout = NULL;
		buf_adds(r, h && UnloadKeyboardLayout(h) ? "ok 1" : "ok 0");
		return;
	}
	if (!strcmp(v, "warp") || !strcmp(v, "nudge") || !strcmp(v, "moveby")) {
		if (n < 3 || !to_int(a[1], &x) || !to_int(a[2], &y)) {
			buf_addf(r, "err %s wants two numbers", v);
			return;
		}
		if (!strcmp(v, "warp")) {
			warp(r, x, y);
			return;
		}
		if (!strcmp(v, "nudge")) {
			/* A captured pointer is confined to its window's client
			 * area (win32.c's clip_to()) and hears raw input alone,
			 * which counts a relative move as sent. Any other is
			 * carried by the delta in pixels, as an absolute move:
			 * Windows scales a relative one by the user's pointer
			 * speed and acceleration, which took a 150 px drag to 41
			 * on schenker, and a short step back to nothing. Only the
			 * client area tells a capture: a window's move loop
			 * confines the pointer too. */
			RECT  clip, area;
			POINT at, tl = { 0, 0 }, br;
			bool  captured = false;
			if (g_hwnd && GetClipCursor(&clip) &&
				GetClientRect(g_hwnd, &area)) {
				br = (POINT){ area.right, area.bottom };
				ClientToScreen(g_hwnd, &tl);
				ClientToScreen(g_hwnd, &br);
				captured = clip.left == tl.x && clip.top == tl.y &&
						   clip.right == br.x && clip.bottom == br.y;
			}
			if (!captured && GetCursorPos(&at))
				warp(r, at.x + x, at.y + y);
			else
				mouse(r, x, y, 0, MOUSEEVENTF_MOVE);
			return;
		}
	}
	if (!strcmp(v, "button")) {
		button(r, a, n);
		return;
	}
	if (!strcmp(v, "wheel")) {
		if (n < 2 || !to_int(a[1], &x)) {
			buf_adds(r, "err wheel wants a number");
			return;
		}
		/* A step towards the user is a positive one to the harness and a
		 * negative WHEEL_DELTA to Windows. */
		mouse(r, 0, 0, (DWORD)(-WHEEL_DELTA * x), MOUSEEVENTF_WHEEL);
		return;
	}
	if (!strcmp(v, "key")) {
		key(r, a, n);
		return;
	}
	if (!strcmp(v, "run") || !strcmp(v, "runall")) {
		start(r, a, n, !strcmp(v, "runall"));
		return;
	}
	if (!strcmp(v, "spawn")) {
		spawn(r, a, n);
		return;
	}
	if (!strcmp(v, "idle")) {
		idle(r, n > 1 ? a[1] : "");
		return;
	}
	if (!strcmp(v, "shot")) {
		shot(r, n > 1 ? a[1] : "");
		return;
	}

	/* Everything below is about the window found. */
	if (!IsWindow(g_hwnd)) {
		buf_adds(r, "err no window");
		return;
	}
	if (!strcmp(v, "rect")) {
		rect(r);
		return;
	}
	if (!strcmp(v, "fg")) {
		buf_adds(r, GetForegroundWindow() == g_hwnd ? "ok 1" : "ok 0");
		return;
	}
	if (!strcmp(v, "focus")) {
		buf_adds(r, foreground() ? "ok 1" : "ok 0");
		return;
	}
	if (!strcmp(v, "iconic")) {
		buf_adds(r, IsIconic(g_hwnd) ? "ok 1" : "ok 0");
		return;
	}
	if (!strcmp(v, "moveby")) {
		RECT w;
		GetWindowRect(g_hwnd, &w);
		SetWindowPos(g_hwnd, NULL, (int)(w.left + x), (int)(w.top + y), 0,
					 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
		buf_adds(r, "ok");
		return;
	}
	if (!strcmp(v, "layout")) {
		/* The window's thread's, which is the one its keys are typed
		 * through: a layout is per thread, and this process has its own. */
		buf_adds(r, "ok ");
		hex(r, GetKeyboardLayout(GetWindowThreadProcessId(g_hwnd, NULL)));
		return;
	}
	if (!strcmp(v, "layoutask")) {
		/* Asked of the window as the language bar asks it, and not set:
		 * WM_INPUTLANGCHANGEREQUEST, which DefWindowProc answers by
		 * activating the layout. ActivateKeyboardLayout from here would
		 * change this thread's and leave the window's alone. */
		buf_adds(r, n > 1 && PostMessageW(g_hwnd, WM_INPUTLANGCHANGEREQUEST,
										  0, (LPARAM)hkl(a[1]))
						? "ok 1"
						: "ok 0");
		return;
	}
	if (!strcmp(v, "module")) {
		module(r, n > 1 ? a[1] : "");
		return;
	}
	if (!strcmp(v, "close")) {
		/* Asked to go as its own close button asks: the program then leaves
		 * by its ordinary way out, and what it had buffered to say is said,
		 * which a killed one takes with it. */
		buf_adds(r, PostMessageW(g_hwnd, WM_CLOSE, 0, 0) ? "ok 1" : "ok 0");
		return;
	}
	if (!strcmp(v, "closetitled")) {
		close_titled(r, a, n);
		return;
	}
	if (!strcmp(v, "cpu")) {
		cpu(r);
		return;
	}
	buf_addf(r, "err what is %s", v);
}

/* One line: its words split at each space, as the harness joins them. A
 * question's number, `#<n> ` before it, goes back in front of its answer:
 * the harness gives up on a slow one and asks the next, and the late answer
 * must not be taken for the next one's (agent.c's agent_say()). False for
 * `quit`. */
static bool line(SOCKET s, char *ln, bool *sent)
{
	const char *tag = NULL;
	if (ln[0] == '#') {
		char *sp = strchr(ln, ' ');
		tag      = ln;
		if (sp) {
			*sp = '\0';
			ln  = sp + 1;
		} else
			ln = ln + strlen(ln);
	}
	int words = 1;
	for (const char *c = ln; *c; c++)
		words += *c == ' ';
	char **a = malloc((size_t)words * sizeof *a);
	if (!a) {
		*sent = false;
		return false;
	}
	int n  = 0;
	a[n++] = ln;
	for (char *c = ln; *c; c++)
		if (*c == ' ') {
			*c     = '\0';
			a[n++] = c + 1;
		}
	if (!strcmp(a[0], "quit")) {
		free(a);
		return false;
	}
	Buf r = { 0 };
	if (tag)
		buf_addf(&r, "%s ", tag);
	answer(&r, a, n);
	buf_adds(&r, "\n");
	free(a);
	*sent = r.p && send_all(s, r.p, r.n);
	buf_free(&r);
	return true;
}

/* A name and no path: letters, digits and dashes. */
static bool is_name(const char *s)
{
	const size_t n = strspn(s, "abcdefghijklmnopqrstuvwxyz0123456789-");
	return n > 0 && n <= 48 && s[n] == '\0';
}

int main(int argc, char **argv)
{
	if (argc != 2 || !is_name(argv[1])) {
		fprintf(stderr, "usage: fenestal-agent <name>\n");
		return 2;
	}
	/* Per-monitor, before the first question: an unaware process is shown
	 * rectangles divided by the scale, and a pointer aimed with those
	 * misses by the same factor. */
	if (!SetProcessDpiAwarenessContext(
			DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
		SetProcessDPIAware();
	InitializeCriticalSection(&g_held);
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
		fprintf(stderr, "fenestal-agent: no Winsock\n");
		return 1;
	}
	/* The program's first: the harness dials once it sees the other. */
	char   path[MCP_PATH_MAX + 64], runs[MCP_PATH_MAX + 64];
	SOCKET l = INVALID_SOCKET, s = INVALID_SOCKET;
	if (sock_path(path, sizeof path, argv[1], "") &&
		sock_path(runs, sizeof runs, argv[1], "-run"))
		g_runs = sock_listen(runs);
	if (g_runs != INVALID_SOCKET)
		l = sock_listen(path);
	if (l != INVALID_SOCKET) {
		s = sock_take(l, 60);
		/* One harness, once. */
		closesocket(l);
		DeleteFileA(path);
	}
	if (s == INVALID_SOCKET) {
		fprintf(stderr, "fenestal-agent: no harness came for %s\n", argv[1]);
		if (g_runs != INVALID_SOCKET) {
			closesocket(g_runs);
			DeleteFileA(runs);
		}
		WSACleanup();
		return 1;
	}
	Buf  in = { 0 };
	bool go = true;
	while (go) {
		if (!buf_room(&in, 65536))
			break;
		const int got = recv(s, in.p + in.n, 65536, 0);
		if (got <= 0)
			break;
		in.n += (size_t)got;
		in.p[in.n] = '\0';
		size_t done = 0;
		for (char *nl; go && (nl = memchr(in.p + done, '\n', in.n - done));) {
			*nl = '\0';
			if (nl > in.p + done && nl[-1] == '\r')
				nl[-1] = '\0';
			bool sent = true;
			go        = line(s, in.p + done, &sent) && sent;
			done      = (size_t)(nl - in.p) + 1;
		}
		memmove(in.p, in.p + done, in.n - done);
		in.n -= done;
		in.p[in.n] = '\0';
	}
	buf_free(&in);
	/* A harness that went without saying so leaves no window behind for the
	 * next round to find. */
	let_go();
	leave_mark();
	if (g_child)
		TerminateProcess(g_child, 1);
	closesocket(s);
	closesocket(g_runs);
	DeleteFileA(runs);
	WSACleanup();
	return 0;
}
