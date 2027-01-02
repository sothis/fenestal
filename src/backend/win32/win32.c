/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The Win32 backend: one implementation of core/backend.h.
 *
 * Cross-compiled with mingw-w64 and driven on Windows itself: in a virtual
 * machine with no GPU, and on laptops with GPUs of their own. DESIGN *Win32*
 * and *Measured on Windows itself* have the rest.
 *
 * The window rectangle is the client rectangle and is measured in pixels, and
 * nothing is queued or told a scale -- so set_geometry, frame_request,
 * frame_cancel and apply_scale are no-ops. A size is acknowledged, though:
 * ack_configure and flush are what size_await() waits on. Nor is there an
 * invitation to draw: FIFO present is the only throttle, which
 * FnlBackendVtbl::invites says to the frame loop.
 */

#include "core/app.h"

#include "backend/win32/win32_state.h"
#include "backend/win32/win32_rawin.h"
#include "core/dynlib.h"

#include <windowsx.h>
/* The input method's types and constants; its functions are
 * opened at run time (imm_load()). */
#include <imm.h>
/* The taskbar's message; shell32 is opened at run time (autohide_edge()). */
#include <shellapi.h>
#include <limits.h>
#include <wchar.h>

/* ---- units ----------------------------------------------------------------
 *
 * Windows hands out physical pixels and a DPI where 96 is 100%; the library
 * works in logical points and 120ths, and app.h has the conversions. */
#define DPI_BASE 96

static int dpi_to_scale120(UINT dpi)
{
	return (int)((dpi * 120 + DPI_BASE / 2) / DPI_BASE);
}

/* The scale this backend resolves: the caller's override, or else the
 * monitor's density held to app.h's range like every other source of the
 * figure. Takes the DPI rather than reading BackendState::dpi because
 * win32_open() asks before that field is filled in. */
static int resolve_scale120(const App *a, UINT dpi)
{
	if (a->scale_override120 > 0)
		return a->scale_override120;
	return dpi ? clamp_scale120(dpi_to_scale120(dpi)) : 120;
}

/* ---- keys -----------------------------------------------------------------
 *
 * Scancode to FnlKey: the *scancode*, bits 16-23 of lParam, and never the
 * virtual-key code beside it. FnlKey names a key by where it is, and a
 * virtual-key code is what the key prints under the layout in force.
 *
 * Set-1 scancodes, indexed directly, in two tables because lParam's extended
 * bit (24) is half the code: it is what keeps the keypad's 8 from arriving as
 * the Up arrow. A code with no row reads 0, which is FNL_KEY_UNKNOWN.
 *
 * Three rows are Windows' own doing:
 *
 *   Pause, Num Lock   swapped, as a message spells them: Pause arrives plain
 *                     and Num Lock carries the extended bit, the reverse of
 *                     the wire.
 *   Print Screen      a release with no press before it, because the press is
 *                     the shell's.
 *   right Alt         where it is AltGr, Windows sends a left Ctrl press ahead
 *                     of it. Both reach the caller. */
_Static_assert(FNL_KEY_UNKNOWN == 0 && FNL_KEY_MUTE <= UINT8_MAX,
			   "the scancode tables hold a FnlKey in a byte, 0 for none");

static const uint8_t SC_PLAIN[] = {
	[0x01] = FNL_KEY_ESCAPE,
	[0x02] = FNL_KEY_1,
	[0x03] = FNL_KEY_2,
	[0x04] = FNL_KEY_3,
	[0x05] = FNL_KEY_4,
	[0x06] = FNL_KEY_5,
	[0x07] = FNL_KEY_6,
	[0x08] = FNL_KEY_7,
	[0x09] = FNL_KEY_8,
	[0x0a] = FNL_KEY_9,
	[0x0b] = FNL_KEY_0,
	[0x0c] = FNL_KEY_MINUS,
	[0x0d] = FNL_KEY_EQUAL,
	[0x0e] = FNL_KEY_BACKSPACE,
	[0x0f] = FNL_KEY_TAB,
	[0x10] = FNL_KEY_Q,
	[0x11] = FNL_KEY_W,
	[0x12] = FNL_KEY_E,
	[0x13] = FNL_KEY_R,
	[0x14] = FNL_KEY_T,
	[0x15] = FNL_KEY_Y,
	[0x16] = FNL_KEY_U,
	[0x17] = FNL_KEY_I,
	[0x18] = FNL_KEY_O,
	[0x19] = FNL_KEY_P,
	[0x1a] = FNL_KEY_LBRACKET,
	[0x1b] = FNL_KEY_RBRACKET,
	[0x1c] = FNL_KEY_ENTER,
	[0x1d] = FNL_KEY_LCTRL,
	[0x1e] = FNL_KEY_A,
	[0x1f] = FNL_KEY_S,
	[0x20] = FNL_KEY_D,
	[0x21] = FNL_KEY_F,
	[0x22] = FNL_KEY_G,
	[0x23] = FNL_KEY_H,
	[0x24] = FNL_KEY_J,
	[0x25] = FNL_KEY_K,
	[0x26] = FNL_KEY_L,
	[0x27] = FNL_KEY_SEMICOLON,
	[0x28] = FNL_KEY_APOSTROPHE,
	[0x29] = FNL_KEY_GRAVE,
	[0x2a] = FNL_KEY_LSHIFT,
	[0x2b] = FNL_KEY_BACKSLASH,
	[0x2c] = FNL_KEY_Z,
	[0x2d] = FNL_KEY_X,
	[0x2e] = FNL_KEY_C,
	[0x2f] = FNL_KEY_V,
	[0x30] = FNL_KEY_B,
	[0x31] = FNL_KEY_N,
	[0x32] = FNL_KEY_M,
	[0x33] = FNL_KEY_COMMA,
	[0x34] = FNL_KEY_PERIOD,
	[0x35] = FNL_KEY_SLASH,
	[0x36] = FNL_KEY_RSHIFT,
	[0x37] = FNL_KEY_KP_MULTIPLY,
	[0x38] = FNL_KEY_LALT,
	[0x39] = FNL_KEY_SPACE,
	[0x3a] = FNL_KEY_CAPS_LOCK,
	[0x3b] = FNL_KEY_F1,
	[0x3c] = FNL_KEY_F2,
	[0x3d] = FNL_KEY_F3,
	[0x3e] = FNL_KEY_F4,
	[0x3f] = FNL_KEY_F5,
	[0x40] = FNL_KEY_F6,
	[0x41] = FNL_KEY_F7,
	[0x42] = FNL_KEY_F8,
	[0x43] = FNL_KEY_F9,
	[0x44] = FNL_KEY_F10,
	[0x45] = FNL_KEY_PAUSE, /* sic: see above */
	[0x46] = FNL_KEY_SCROLL_LOCK,
	[0x47] = FNL_KEY_KP_7,
	[0x48] = FNL_KEY_KP_8,
	[0x49] = FNL_KEY_KP_9,
	[0x4a] = FNL_KEY_KP_SUBTRACT,
	[0x4b] = FNL_KEY_KP_4,
	[0x4c] = FNL_KEY_KP_5,
	[0x4d] = FNL_KEY_KP_6,
	[0x4e] = FNL_KEY_KP_ADD,
	[0x4f] = FNL_KEY_KP_1,
	[0x50] = FNL_KEY_KP_2,
	[0x51] = FNL_KEY_KP_3,
	[0x52] = FNL_KEY_KP_0,
	[0x53] = FNL_KEY_KP_DECIMAL,
	[0x56] = FNL_KEY_INTL_BACKSLASH,
	[0x57] = FNL_KEY_F11,
	[0x58] = FNL_KEY_F12,
};

static const uint8_t SC_EXTENDED[] = {
	[0x1c] = FNL_KEY_KP_ENTER,
	[0x1d] = FNL_KEY_RCTRL,
	[0x35] = FNL_KEY_KP_DIVIDE,
	[0x37] = FNL_KEY_PRINT_SCREEN, /* a release only: see above */
	[0x38] = FNL_KEY_RALT,         /* after a left Ctrl where it is AltGr */
	[0x45] = FNL_KEY_NUM_LOCK,     /* sic: see above */
	[0x47] = FNL_KEY_HOME,
	[0x48] = FNL_KEY_UP,
	[0x49] = FNL_KEY_PAGE_UP,
	[0x4b] = FNL_KEY_LEFT,
	[0x4d] = FNL_KEY_RIGHT,
	[0x4f] = FNL_KEY_END,
	[0x50] = FNL_KEY_DOWN,
	[0x51] = FNL_KEY_PAGE_DOWN,
	[0x52] = FNL_KEY_INSERT,
	[0x53] = FNL_KEY_DELETE,
	[0x5b] = FNL_KEY_LSUPER,
	[0x5c] = FNL_KEY_RSUPER,
	[0x5d] = FNL_KEY_MENU,
	/* The consumer keys' extended set: E0 20, E0 2E, E0 30. */
	[0x20] = FNL_KEY_MUTE,
	[0x2e] = FNL_KEY_VOLUME_DOWN,
	[0x30] = FNL_KEY_VOLUME_UP,
};

/* The codes seedable() asks about by name. */
#define SC_ENTER 0x1c    /* the keypad's when extended */
#define SC_PAUSE 0x45    /* Num Lock when extended */
#define SC_KP_FIRST 0x47 /* keypad 7 ... */
#define SC_KP_SUBTRACT 0x4a
#define SC_KP_ADD 0x4e
#define SC_KP_LAST 0x53 /* ... to the keypad's point */

/* MapVirtualKey's spelling of the extended bit. */
#define SC_EXT_PREFIX 0xe000u
/* lParam bit 30 of a key-down: the key was already down, so it is a repeat. */
#define LPARAM_KEY_REPEAT ((LPARAM)1 << 30)
/* GetAsyncKeyState's high bit: the key is down now. */
#define ASYNC_KEY_DOWN 0x8000

static FnlKey key_from_scancode(LPARAM lparam)
{
	const size_t sc  = (size_t)((lparam >> 16) & 0xff);
	const bool ext   = ((lparam >> 24) & 1) != 0;
	const uint8_t *t = ext ? SC_EXTENDED : SC_PLAIN;
	const size_t n   = ext ? sizeof SC_EXTENDED : sizeof SC_PLAIN;

	if (sc >= n)
		return FNL_KEY_UNKNOWN;
	return (FnlKey)t[sc];
}

/* Can this key be asked about through a virtual-key code? Three groups have
 * none of their own:
 *
 *   Pause, Num Lock    MapVirtualKey speaks the wire's scancodes and the
 *                      tables the message's; asking would seed each from the
 *                      other.
 *   the keypad's       they map to VK_HOME, VK_UP and the rest, so a held Up
 *   digits and point   arrow would read as a held keypad 8 that never clears:
 *                      the release that arrives is the arrow's. Minus and
 *                      plus, inside that range, have codes of their own.
 *   keypad Enter       VK_RETURN, the same as the other one.
 *
 * A key missed costs one press made again; one seeded wrongly is down until
 * focus next leaves. The reverse case cannot be told apart: with Num Lock
 * off, a held keypad 8 *is* VK_UP and seeds the arrow. */
static bool seedable(size_t sc, bool ext)
{
	if (sc == SC_PAUSE)
		return false;
	if (!ext && sc >= SC_KP_FIRST && sc <= SC_KP_LAST && sc != SC_KP_SUBTRACT &&
		sc != SC_KP_ADD)
		return false;
	return !(ext && sc == SC_ENTER);
}

/* The keys already down as focus arrives, which fenestal.h promises and
 * Windows tells nobody: asked per physical key, through the scancode.
 * MapVirtualKey turns each into the layout's virtual-key code, which is the
 * layout being used to look a key up and not to decide what it means.
 *
 * The codes are the layout's, so they are worked out once a layout and kept
 * for the thread, whose layout MapVirtualKey reads: a focus gain then asks
 * the layout's handle and each key's state, not each key's code as well. */
static FNL_THREAD_LOCAL HKL seed_hkl;
static FNL_THREAD_LOCAL bool seed_mapped;
static FNL_THREAD_LOCAL uint8_t seed_vk_plain[sizeof SC_PLAIN];
static FNL_THREAD_LOCAL uint8_t seed_vk_ext[sizeof SC_EXTENDED];

/* The two tables of codes, for the layout the thread has now: 0 for a key
 * that is none of ours, or has no code of its own (seedable()). */
static void seed_map(void)
{
	const HKL hkl = GetKeyboardLayout(0);
	if (seed_mapped && hkl == seed_hkl)
		return;
	seed_hkl    = hkl;
	seed_mapped = true;
	for (int ext = 0; ext < 2; ext++) {
		const uint8_t *t = ext ? SC_EXTENDED : SC_PLAIN;
		const size_t n   = ext ? sizeof SC_EXTENDED : sizeof SC_PLAIN;
		uint8_t *vks     = ext ? seed_vk_ext : seed_vk_plain;

		for (size_t sc = 0; sc < n; sc++) {
			vks[sc] = 0;
			if (!t[sc] || !seedable(sc, ext != 0))
				continue;
			const UINT code = ext ? (SC_EXT_PREFIX | (UINT)sc) : (UINT)sc;
			const UINT vk   = MapVirtualKeyW(code, MAPVK_VSC_TO_VK_EX);
			/* A virtual-key code is a byte; anything else is none. */
			vks[sc] = vk <= 0xffu ? (uint8_t)vk : 0;
		}
	}
}

static void seed_held_keys(App *a)
{
	seed_map();
	for (int ext = 0; ext < 2; ext++) {
		const uint8_t *t   = ext ? SC_EXTENDED : SC_PLAIN;
		const size_t n     = ext ? sizeof SC_EXTENDED : sizeof SC_PLAIN;
		const uint8_t *vks = ext ? seed_vk_ext : seed_vk_plain;

		for (size_t sc = 0; sc < n; sc++)
			if (vks[sc] && (GetAsyncKeyState((int)vks[sc]) & ASYNC_KEY_DOWN))
				app_key_seed(a, (FnlKey)t[sc]);
	}
}

/* The keys the library holds and no hand does, let go: after a loop of
 * Windows' own, which takes a key's release and hands it to nobody. One with
 * no code to ask by is let go whatever it is: a press made again costs less
 * than a key that is down until the focus next leaves. */
static void release_lost_keys(App *a)
{
	seed_map();
	for (int ext = 0; ext < 2; ext++) {
		const uint8_t *t   = ext ? SC_EXTENDED : SC_PLAIN;
		const size_t n     = ext ? sizeof SC_EXTENDED : sizeof SC_PLAIN;
		const uint8_t *vks = ext ? seed_vk_ext : seed_vk_plain;

		for (size_t sc = 0; sc < n; sc++) {
			const FnlKey k = (FnlKey)t[sc];
			if (k == FNL_KEY_UNKNOWN || !fnl_key_down(a, k))
				continue;
			if (!vks[sc] ||
				!(GetAsyncKeyState((int)vks[sc]) & ASYNC_KEY_DOWN))
				app_key(a, k, false);
		}
	}
}

/* ---- what the keys print ---------------------------------------------------
 *
 * For fnl_key_label(): each key's code under the thread's layout, as
 * seed_map() works it out, and what ToUnicodeEx makes of that code. Not
 * MapVirtualKey's MAPVK_VK_TO_CHAR, which answers A to Z for those codes
 * whatever the layout types there, Cyrillic included. */

/* ToUnicodeEx's wFlags bit 2: the thread's keyboard state is left alone, so
 * that asking for a dead key's accent does not hold it for the next letter
 * typed. From Windows 10 1607. */
#define TO_UNICODE_NO_STATE 0x4u

/* The keypad's codes with Num Lock on, from SC_KP_FIRST: MapVirtualKey gives
 * the navigation keys for the same scancodes. 0 leaves its answer. */
static const uint8_t KP_VK[] = {
	VK_NUMPAD7, VK_NUMPAD8, VK_NUMPAD9, 0, VK_NUMPAD4, VK_NUMPAD5,
	VK_NUMPAD6, 0, VK_NUMPAD1, VK_NUMPAD2, VK_NUMPAD3, VK_NUMPAD0,
	VK_DECIMAL,
};
_Static_assert(sizeof KP_VK == SC_KP_LAST - SC_KP_FIRST + 1,
			   "KP_VK has a code for each keypad scancode");

/* The one character a code types, alone or with Shift; 0 for none, and for a
 * key that types several (Arabic's lam-alef). A dead key answers -1 and its
 * accent. Num Lock is on for Wine, which asks its state of the keypad's
 * digits. */
static uint32_t vk_types(UINT vk, UINT sc, bool shift, HKL hkl)
{
	BYTE state[256]   = { 0 };
	WCHAR u[8]        = { 0 };
	state[VK_SHIFT]   = shift ? 0x80 : 0;
	state[VK_NUMLOCK] = 1;
	const int n = ToUnicodeEx(vk, sc, state, u, (int)(sizeof u / sizeof u[0]),
							  TO_UNICODE_NO_STATE, hkl);
	if (n == 2 && u[0] >= 0xd800 && u[0] <= 0xdbff && u[1] >= 0xdc00 &&
		u[1] <= 0xdfff)
		return 0x10000u + (((uint32_t)u[0] - 0xd800u) << 10) +
			   ((uint32_t)u[1] - 0xdc00u);
	return n == 1 || n < 0 ? u[0] : 0;
}

static uint32_t vk_label(UINT vk, UINT sc, HKL hkl)
{
	const uint32_t c  = vk_types(vk, sc, false, hkl);
	const uint32_t up = vk_types(vk, sc, true, hkl);
	/* One character in place of a string: CharUpperW's own form. */
	const uint32_t capital =
		c && c <= 0xffff
			? (uint32_t)(UINT_PTR)CharUpperW((LPWSTR)(UINT_PTR)c) : c;
	return key_label_case(c, up, capital);
}

/* The layout is the thread's, so the host's windows share it; asked at the
 * open and at each WM_INPUTLANGCHANGE. Of the extended half the keypad's
 * slash is the one key that prints. */
static void key_labels_update(Host *h)
{
	const HKL hkl            = GetKeyboardLayout(0);
	uint32_t ucs[KEY_LABELS] = { 0 };
	for (UINT sc = 0; sc < sizeof SC_PLAIN; sc++) {
		if (!SC_PLAIN[sc])
			continue;
		UINT vk = sc >= SC_KP_FIRST && sc <= SC_KP_LAST
				? KP_VK[sc - SC_KP_FIRST] : 0;
		if (!vk)
			vk = MapVirtualKeyExW(sc, MAPVK_VSC_TO_VK_EX, hkl);
		if (vk)
			ucs[SC_PLAIN[sc]] = vk_label(vk, sc, hkl);
	}
	ucs[FNL_KEY_KP_DIVIDE] = vk_label(VK_DIVIDE, 0x35, hkl);
	host_key_labels(h, ucs);
}

/* ---- publishing to the render thread ------------------------------------- */

/* The monitor's work area, where the system's answer can be one.
 *
 * A work area lies inside its monitor, and one that does not is no answer to
 * work a maximized position out from: the monitor stands in for it. Every
 * reader of rcWork goes through here. */
static RECT monitor_work(const MONITORINFO *mi)
{
	const RECT *w = &mi->rcWork, *m = &mi->rcMonitor;
	if (w->left >= m->left && w->top >= m->top && w->right <= m->right &&
		w->bottom <= m->bottom && w->left < w->right && w->top < w->bottom)
		return *w;
	return *m;
}

/* The refresh rate of the GDI device `dev` (`\\.\DISPLAY1`), in millihertz,
 * from the display configuration: the signal's own vertical frequency, a
 * fraction such as 59940/1000 or 143856/1000, which GetMonitorInfo and
 * EnumDisplaySettings' whole hertz cannot say. 0 where it is not found --
 * a remote session's display has no path. Read where the output is, on a
 * monitor change or a mode's, and not per frame. */
static unsigned int refresh_of(const WCHAR *dev)
{
	UINT32 np = 0, nm = 0;
	if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) !=
			ERROR_SUCCESS ||
		np == 0 || nm == 0)
		return 0;
	DISPLAYCONFIG_PATH_INFO *paths = calloc(np, sizeof *paths);
	DISPLAYCONFIG_MODE_INFO *modes = calloc(nm, sizeof *modes);
	unsigned int mhz               = 0;
	if (paths && modes &&
		QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths, &nm, modes,
						   NULL) == ERROR_SUCCESS) {
		for (UINT32 i = 0; i < np && !mhz; i++) {
			DISPLAYCONFIG_SOURCE_DEVICE_NAME src = {
				.header = {
					.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,
					.size = sizeof src,
					.adapterId = paths[i].sourceInfo.adapterId,
					.id = paths[i].sourceInfo.id,
				},
			};
			if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS ||
				wcscmp(src.viewGdiDeviceName, dev) != 0)
				continue;
			/* The mode's signal where the path names one, else the
			 * path's own rate, which is the same fraction rounded less. */
			DISPLAYCONFIG_RATIONAL r = paths[i].targetInfo.refreshRate;
			const UINT32 k           = paths[i].targetInfo.modeInfoIdx;
			if (k < nm &&
				modes[k].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET)
				r = modes[k].targetMode.targetVideoSignalInfo.vSyncFreq;
			if (r.Denominator)
				mhz =
					(unsigned int)((UINT64)r.Numerator * 1000u / r.Denominator);
		}
	}
	free(paths);
	free(modes);
	return mhz;
}

/* ---- the monitors --------------------------------------------------------
 *
 * Named as a status line wants them: szDevice is `\\.\DISPLAY1`, and the
 * device-namespace prefix is not part of the name. The list is
 * EnumDisplayMonitors' order, read where the window changes monitor or a
 * monitor changes, and again for a move to one by name. */
typedef struct {
	HMONITOR handle[OUTPUTS_MAX];
	char name[OUTPUTS_MAX][OUTPUT_NAME_MAX];
	int n;
} MonitorList;

static void monitor_name(const WCHAR *dev, char *out, size_t n)
{
	char name[OUTPUT_NAME_MAX] = { 0 };
	WideCharToMultiByte(CP_UTF8, 0, dev, -1, name, sizeof name - 1, NULL, NULL);
	snprintf(out, n, "%s", strncmp(name, "\\\\.\\", 4) == 0 ? name + 4 : name);
	text_one_line(out, '?');
}

static BOOL CALLBACK monitor_listed(HMONITOR mon, HDC dc, LPRECT r, LPARAM lp)
{
	(void)dc;
	(void)r;
	MonitorList *l    = (MonitorList *)lp;
	MONITORINFOEXW mi = { .cbSize = sizeof mi };
	if (!GetMonitorInfoW(mon, (MONITORINFO *)&mi))
		return TRUE;
	l->handle[l->n] = mon;
	monitor_name(mi.szDevice, l->name[l->n], sizeof l->name[0]);
	return ++l->n < OUTPUTS_MAX;
}

static void monitors_list(MonitorList *l)
{
	l->n = 0;
	EnumDisplayMonitors(NULL, NULL, monitor_listed, (LPARAM)l);
}

/* Which monitor the window is on and how much room it has: the monitor's
 * *work area*, the screen minus the taskbar. A caller offering window sizes
 * filters them against fnl_output_size_pt(), where a zero reads as "no idea,
 * offer everything".
 *
 * `force` re-reads when the monitor handle has not changed, which a scale,
 * mode or work-area change needs: same monitor, different numbers. Without
 * it an unchanged monitor costs one MonitorFromWindow, which is what a step
 * of a drag can afford. */
static void publish_output(App *a, bool force)
{
	struct BackendState *p = a->backend_state;
	if (!p || !p->hwnd)
		return;

	HMONITOR mon = MonitorFromWindow(p->hwnd, MONITOR_DEFAULTTONEAREST);
	if (mon == p->monitor && !force)
		return;
	p->monitor = mon;

	MONITORINFOEXW mi = { .cbSize = sizeof mi };
	if (!GetMonitorInfoW(mon, (MONITORINFO *)&mi))
		return;

	const int s120  = want_s120(a);
	const RECT work = monitor_work((const MONITORINFO *)&mi);
	const int w_pt  = px_to_pt(work.right - work.left, s120);
	const int h_pt  = px_to_pt(work.bottom - work.top, s120);

	char name[OUTPUT_NAME_MAX];
	monitor_name(mi.szDevice, name, sizeof name);
	app_publish_output(a, name, w_pt, h_pt);
	app_publish_refresh(a, refresh_of(mi.szDevice));

	/* The titlebar's output box follows the window from here. */
	MonitorList l;
	monitors_list(&l);
	int cur = -1;
	for (int i = 0; i < l.n; i++)
		if (l.handle[i] == mon)
			cur = i;
	app_publish_outputs(a, l.name, l.n, cur);
}

/* The window's size and state, published through app_publish_size(). Called
 * from the message handlers, all of which run on the thread that made the
 * window.
 *
 * The size is asked for, never taken from WM_SIZE's lParam: in a fullscreen
 * transition a WM_SIZE arrives describing the size the window has just
 * stopped having, and GetClientRect is right inside that same message. Vulkan
 * hides a mis-published size -- currentExtent pins the swapchain to the client
 * area -- but the titlebar, the hit test and the scene's resolution are still
 * laid out from it. */
static void publish_size(App *a)
{
	RECT c;
	if (!GetClientRect(a->backend_state->hwnd, &c))
		return;
	const int w_px = (int)(c.right - c.left);
	const int h_px = (int)(c.bottom - c.top);

	/* The override wins over the DPI, as it does in win32_update_scale().
	 * Once the system has chosen the window's pixel size those pixels are not
	 * the client's to add to, so here a larger scale leaves fewer points,
	 * where on Wayland the buffer grows. Only the size the window is *created*
	 * at is scaled up; see win32_open(). */
	const int s120      = resolve_scale120(a, a->backend_state->dpi);
	const bool rescaled = s120 != a->want_scale120;
	const int w_pt      = px_to_pt(w_px, s120);
	const int h_pt      = px_to_pt(h_px, s120);

	/* A minimized window has no size to publish, and zero is how the frame
	 * loop is told to idle: a clamp to 1 would have Vulkan asked for an
	 * extent the surface reports as illegal, on every retry. cur_* and win_*
	 * keep the last good size, so restoring costs one configure.
	 *
	 * Asked of IsIconic() and not read off the rectangle: a minimized
	 * window's client area is the stub of a title Windows would have drawn,
	 * 160 pixels wide and all of it client area here, and published it is a
	 * resize to that and back. */
	struct BackendState *p = a->backend_state;
	if (IsIconic(p->hwnd) || w_px <= 0 || h_px <= 0) {
		memset(&p->said, 0, sizeof p->said);
		app_publish_hidden(a);
		return;
	}

	/* A size is a configure with a serial, as on Wayland, and for the use
	 * Wayland makes of it: the frame that answers this one says so
	 * (win32_ack_configure), which is what size_await() waits for. Said
	 * once: a serial where nothing moved owes a frame and holds this thread
	 * until it is shown, and any program may post the WM_SIZE that asks for
	 * it. In pixels, since one more can be the same points and is a new
	 * swapchain all the same. */
	if (w_px != p->said.w || h_px != p->said.h || s120 != p->said.s120 ||
		a->is_fullscreen != p->said.fullscreen ||
		a->is_maximized != p->said.maximized) {
		p->said.w          = w_px;
		p->said.h          = h_px;
		p->said.s120       = s120;
		p->said.fullscreen = a->is_fullscreen;
		p->said.maximized  = a->is_maximized;
		app_publish_size_serial(a, w_pt, h_pt, s120, ++p->size_serial);
	}

	/* The output's size is reported in points, so a scale that moved restates
	 * it. Otherwise the handle comparison is all a step of a resize pays;
	 * the monitor's own changes arrive as messages of their own. */
	publish_output(a, rescaled);
}

/* ---- pointer capture ----------------------------------------------------- */

/* Confine and hide the pointer, or give it back, without deciding whether it
 * is captured: the capture is the library's and lasts until F9, while the
 * confinement is the desktop's and is handed back whenever this window is not
 * the one in front. See WM_KILLFOCUS.
 *
 * ClipCursor and ShowCursor are the *process's* -- a clip is one rectangle, a
 * ShowCursor count is one counter -- where the capture is a window's. So the
 * host keeps how many windows have confined the pointer: the first applies
 * ShowCursor(FALSE), the last gives it back, and a window releasing while one
 * still holds it leaves that one's clip on the pointer instead of clearing it
 * (which was the fight two captures had). p->cursor_hidden is this window's
 * own half, kept balanced across a capture that is suspended and resumed. */
static void clip_to(HWND hwnd)
{
	RECT r;
	GetClientRect(hwnd, &r);
	POINT tl = { r.left, r.top }, br = { r.right, r.bottom };
	ClientToScreen(hwnd, &tl);
	ClientToScreen(hwnd, &br);
	RECT screen = { tl.x, tl.y, br.x, br.y };
	ClipCursor(&screen);
}

static void capture_apply(App *a, bool on)
{
	struct BackendState *p      = a->backend_state;
	struct BackendHostState *hs = app_backend_host(a);
	if (!p || !hs)
		return;
	if (on) {
		/* The clip follows this window whichever capture owns the pointer:
		 * it is the one in front, and the pointer is confined to where the
		 * user is. */
		clip_to(p->hwnd);
		if (!p->cursor_hidden) {
			p->cursor_hidden = true;
			if (hs->cursor_confined++ == 0)
				ShowCursor(FALSE);
		}
	} else {
		if (!p->cursor_hidden)
			return;
		p->cursor_hidden = false;
		if (hs->cursor_confined > 0 && --hs->cursor_confined == 0) {
			ShowCursor(TRUE);
			ClipCursor(NULL);
			return;
		}
		/* Another window still holds the pointer: keep it confined to that
		 * one rather than giving it back, and to no window if the count says
		 * one does and none is found (never, but the pointer is better
		 * unconfined than stuck). */
		bool held = false;
		for (App *w = a->host->windows; w && !held; w = w->next) {
			struct BackendState *q = w->backend_state;
			if (q && q != p && q->cursor_hidden && q->hwnd &&
				!IsIconic(q->hwnd)) {
				clip_to(q->hwnd);
				held = true;
			}
		}
		if (!held)
			ClipCursor(NULL);
	}
}

/* Move the confinement with the window; called from every message that moves
 * the client area. Gated on cursor_hidden -- "the confinement is applied
 * right now" -- rather than on the capture, so a capture suspended by a focus
 * loss does not take the pointer back because the window was resized. Not
 * while minimized: the client area is nothing, and WM_SETFOCUS re-applies on
 * the way out. */
static void capture_follow(App *a, HWND hwnd)
{
	struct BackendState *p = a->backend_state;
	if (p && a->pointer_captured && p->cursor_hidden && !IsIconic(hwnd))
		capture_apply(a, true);
}

/* The process's registration for the generic-desktop mouse, into `out`: 1
 * where it has one, 0 where it has none, -1 where the list cannot be read. */
static int raw_mouse_registration(RAWINPUTDEVICE *out)
{
	RAWINPUTDEVICE got[32];
	UINT n       = sizeof got / sizeof got[0];
	const UINT c = GetRegisteredRawInputDevices(got, &n, sizeof got[0]);
	if (c == (UINT)-1)
		return -1;
	for (UINT i = 0; i < c; i++)
		if (got[i].usUsagePage == 0x01 && got[i].usUsage == 0x02) {
			*out = got[i];
			return 1;
		}
	return 0;
}

/* Whether the raw thread has the process's mouse now: a capture's motion is
 * forwarded from it, and the registration is the thread's to give back, not
 * this host's to move. */
static bool raw_thread_holds(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	return hs && hs->rawin && rawin_has_mouse(hs->rawin);
}

/* The host's raw input thread, or NULL: one a host, serving every window's
 * input and capture (win32_rawin.c). A window keeping its own copy would
 * go stale: a later window's open retries the start, and may succeed where
 * the first window's failed, leaving the first's copy NULL while it takes
 * the thread's path. */
static struct RawIn *raw_thread(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	return hs ? hs->rawin : NULL;
}

/* The generic-desktop mouse (usage page 1, usage 2) as raw input, the
 * process's one registration, pointed at `target`. A process has one
 * registration a device and RegisterRawInputDevices is last-writer-wins, so
 * the registration is the host's and not a window's: a program's own is
 * saved -- what the program has when it loses the device, not what it had
 * when it first did -- and put back by raw_give() when the last window lets
 * it go. No INPUTSINK: reports reach the process only while it is in front,
 * the filter a window's own registration had. */
static bool raw_point(App *a, HWND target)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (!hs || !target)
		return false;
	RAWINPUTDEVICE now = { 0 };
	const int listed   = raw_mouse_registration(&now);
	if (hs->raw_owned && hs->raw_target == target && listed > 0 &&
		now.hwndTarget == target)
		return true;
	/* What the program is owed back: what the process has now, none where it
	 * has none, and what was taken where the list cannot be read. A
	 * registration at the target last remembered is the host's own, owned
	 * or not: after a give-back that could not read the list, saving it as
	 * the program's would hand a dead window back at the next one. */
	if (listed == 0) {
		hs->raw_saved_valid = false;
	} else if (listed > 0 &&
			   !(now.hwndTarget && now.hwndTarget == hs->raw_target)) {
		hs->raw_saved_valid = now.hwndTarget != target;
		if (hs->raw_saved_valid)
			hs->raw_saved = now;
	}
	const RAWINPUTDEVICE rid = {
		.usUsagePage = 0x01,
		.usUsage     = 0x02,
		.hwndTarget  = target,
	};
	if (!RegisterRawInputDevices(&rid, 1, sizeof rid))
		return false;
	hs->raw_owned  = true;
	hs->raw_target = target;
	return true;
}

/* The mouse given back: the program's own registration as raw_point() last
 * found it, or none where it had none. Only while the process's registration
 * is still this host's -- one the program made since is the program's to
 * keep. */
static void raw_give(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (!hs || !hs->raw_owned)
		return;
	hs->raw_owned = false;
	RAWINPUTDEVICE now = { 0 };
	const int listed   = raw_mouse_registration(&now);
	/* Gone, or one the program made since: nothing to give back. Where the
	 * list cannot be read, ownership goes but the target stays remembered,
	 * so a later take does not save the host's own registration as the
	 * program's. */
	if (listed == 0 || (listed > 0 && now.hwndTarget != hs->raw_target)) {
		hs->raw_target      = NULL;
		hs->raw_saved_valid = false;
		return;
	}
	if (listed < 0)
		return;
	const RAWINPUTDEVICE remove_dev = { .usUsagePage = 0x01,
										.usUsage     = 0x02,
										.dwFlags     = RIDEV_REMOVE };
	const RAWINPUTDEVICE rid = hs->raw_saved_valid ? hs->raw_saved : remove_dev;
	if (!RegisterRawInputDevices(&rid, 1, sizeof rid))
		fnl_log(FNL_LOG_WARN,
				"the raw mouse could not be given back to "
				"the program (%lu)",
				GetLastError());
	hs->raw_target      = NULL;
	hs->raw_saved_valid = false;
}

/* The window the process's raw mouse is for: the one capturing the pointer,
 * whose motion is read from raw input. NULL where no window wants it, and the
 * registration then goes back to the program. This window counts whether or
 * not it is on the host's registry yet: its ShowWindow sends the focus, and
 * the answer is asked for at its WM_SETFOCUS before the registry has it. */
static HWND raw_wanted(App *a)
{
	struct BackendState *self = a->backend_state;
	if (self && self->hwnd && a->pointer_captured)
		return self->hwnd;
	for (App *w = a->host->windows; w; w = w->next) {
		struct BackendState *q = w->backend_state;
		if (q && q->hwnd && w->pointer_captured)
			return q->hwnd;
	}
	return NULL;
}

/* The registration follows what wants it now, and goes back to the program
 * when nothing does. */
static void raw_follow(App *a)
{
	if (raw_thread_holds(a))
		return;
	const HWND want = raw_wanted(a);
	if (!want) {
		raw_give(a);
		return;
	}
	if (!raw_point(a, want))
		fnl_log(FNL_LOG_WARN,
				"raw mouse input unavailable to the window "
				"capturing the pointer (%lu)",
				GetLastError());
}

static void win32_release(App *a);

/* Raw input with the cursor clip. Only a device that reports *relative*
 * motion turns the view. A tablet, or a virtual machine's pointer
 * integration, reports positions, which on_raw_input() passes over: in a
 * VirtualBox guest, absolute reports moved a captured pointer not at all and
 * the emulated mouse's relative ones arrived count for count. */
static void win32_capture(App *a)
{
	struct BackendState *p = a->backend_state;
	if (a->pointer_captured)
		return;

	/* Where the raw input thread has the process's raw mouse, the motion is
	 * handed on from there; otherwise the process's registration is pointed
	 * here. One raw thread serves every window on the host, so its reports
	 * go to this window: the one that is taking the pointer now. Asked
	 * before any other window's capture is given up: one that cannot be
	 * taken here must leave the pointer where it was. */
	const bool via_thread = raw_thread_holds(a);
	if (!via_thread && !raw_point(a, p->hwnd)) {
		fnl_log(FNL_LOG_WARN, "raw mouse input unavailable; the "
							  "pointer cannot be captured");
		return;
	}

	/* Taken before the others are let go: raw_wanted() reads it, so their
	 * releases leave the registration where this window just put it. */
	a->pointer_captured = true;

	/* One capture, the program's: the host's raw thread forwards for one
	 * window, so a second window taking it lets the first go -- its release
	 * would otherwise stop the forwarding the new holder now relies on. */
	for (App *w = a->host->windows; w; w = w->next)
		if (w != a && w->pointer_captured && w->backend_state)
			win32_release(w);

	if (via_thread) {
		struct RawIn *r = raw_thread(a);
		rawin_moves_spend(r);
		rawin_target(r, p->hwnd);
		rawin_forward(r, true);
	}

	/* The reticle starts at the click, and is published once the capture has
	 * been taken. */
	app_reticle_start(a);
	capture_apply(a, true);
	app_reticle_publish(a);
}

static void win32_release(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!a->pointer_captured)
		return;

	/* The desktop cursor comes back where the reticle is, as on the other
	 * backends. The hidden cursor moves by Windows' acceleration and stops
	 * where the clip stops it, so left there it can stand on the bar or an
	 * edge, and the next press is a move or Windows' own sizing loop. Not
	 * while the capture is suspended: the cursor is then over another
	 * window, and the user's. */
	if (p->cursor_hidden) {
		int cx, cy;
		app_content_px_rect(a, &cx, &cy, NULL, NULL);
		POINT at = { cx + (int)(a->cur_px + 0.5), cy + (int)(a->cur_py + 0.5) };
		const int s120 = want_s120(a);
		a->ptr_x       = px_to_ptf(at.x, s120);
		a->ptr_y       = px_to_ptf(at.y, s120);
		ClientToScreen(p->hwnd, &at);
		SetCursorPos(at.x, at.y);
	}

	capture_apply(a, false);
	struct RawIn *r = raw_thread(a);
	if (r) {
		rawin_forward(r, false);
		rawin_target(r, NULL);
	}
	a->pointer_captured = false;
	/* Done with it, the process's raw mouse follows what wants it now --
	 * another window's capture, or the program. The raw thread's own
	 * registration is the thread's. */
	raw_follow(a);
	app_reticle_publish(a);
}

/* ---- the client titlebar --------------------------------------------------
 *
 * The library draws the whole window, which takes two things here. Windows'
 * own caption and sizing border are taken to nothing by WM_NCCALCSIZE, so the
 * window rectangle and the client rectangle are the same thing; and
 * WM_NCHITTEST answers for the bar's buttons, its drag strip, the resize edges
 * and a caller's run, from decor.c's deco_hit().
 *
 * Removing the caption unconditionally is safe because fnl_init() refuses to
 * open on a renderer that cannot draw a bar (FnlRendererVtbl::draws_overlay).
 *
 * The resize edges are an *inner* margin of DECO_GRAB points, hit-tested by
 * deco_hit() and drawn over by the scene: the window rectangle is the window,
 * so there is no room outside it for the transparent ring Wayland has.
 */

/* fnl_set_cursor()'s shapes as the system's own, by resource number: the
 * IDC_* names are pointers made from these, which is not something a static
 * initialiser may hold under every compiler this builds with. */
static const WORD CALLER_CURSORS[] = {
	[FNL_CURSOR_DEFAULT]     = 32512, /* IDC_ARROW   */
	[FNL_CURSOR_TEXT]        = 32513, /* IDC_IBEAM   */
	[FNL_CURSOR_POINTER]     = 32649, /* IDC_HAND    */
	[FNL_CURSOR_CROSSHAIR]   = 32515, /* IDC_CROSS   */
	[FNL_CURSOR_MOVE]        = 32646, /* IDC_SIZEALL */
	[FNL_CURSOR_EW_RESIZE]   = 32644, /* IDC_SIZEWE  */
	[FNL_CURSOR_NS_RESIZE]   = 32645, /* IDC_SIZENS  */
	[FNL_CURSOR_NOT_ALLOWED] = 32648, /* IDC_NO      */
	[FNL_CURSOR_WAIT]        = 32514, /* IDC_WAIT    */
};
_Static_assert(sizeof CALLER_CURSORS / sizeof CALLER_CURSORS[0] ==
				   FNL_CURSOR_WAIT + 1,
			   "a FnlCursor was appended without a system cursor for it here");

/* A system cursor's handle, loaded once: WM_SETCURSOR asks per pointer move.
 * They are shared cursors, the system's, and are never destroyed. */
static HCURSOR cursor_handle(struct BackendState *p, FnlCursor c)
{
	if (!p->cursors[c])
		p->cursors[c] = LoadCursorW(NULL, MAKEINTRESOURCEW(CALLER_CURSORS[c]));
	return p->cursors[c];
}

/* App::cursor_image as a cursor: a 32-bit top-down DIB section for the
 * colour and a one-bit mask beside it, through CreateIconIndirect. Windows
 * reads a cursor's alpha as straight, as an icon file stores it, so the
 * premultiplied CursorImage is divided back out; the mask is the alpha cut at
 * half, which only a display without alpha cursors reads. No scale: Windows
 * shows a cursor made this way pixel for pixel, as X11 does, so the caller
 * passes the image it drew for fnl_scale120() (fenestal.h).
 *
 * Made once per image. NULL where Windows made none, and the shape is shown
 * instead. A cursor replaced is handed back in *old to be destroyed once
 * another is up: one destroyed while it is the cursor on screen leaves the
 * pointer with a handle to nothing. */
static HCURSOR image_cursor(App *a, HCURSOR *old)
{
	struct BackendState *p = a->backend_state;
	const CursorImage *img = a->cursor_image;
	*old                   = NULL;
	if (p->image_cursor && p->image_cursor_gen == a->cursor_image_gen)
		return p->image_cursor;
	*old            = p->image_cursor;
	p->image_cursor = NULL;
	if (p->image_failed_gen == a->cursor_image_gen)
		return NULL;

	BITMAPV5HEADER bi = {
		.bV5Size        = sizeof bi,
		.bV5Width       = img->w,
		.bV5Height      = -img->h, /* top-down, as the rows are */
		.bV5Planes      = 1,
		.bV5BitCount    = 32,
		.bV5Compression = BI_BITFIELDS,
		.bV5RedMask     = 0x00ff0000u,
		.bV5GreenMask   = 0x0000ff00u,
		.bV5BlueMask    = 0x000000ffu,
		.bV5AlphaMask   = 0xff000000u,
	};
	/* A one-bit row is padded to a WORD. */
	const size_t mstride = ((size_t)img->w + 15u) / 16u * 2u;
	uint8_t *mbits       = calloc(mstride, (size_t)img->h);
	void *bits           = NULL;
	HBITMAP color = NULL, mask = NULL;
	HCURSOR cur = NULL;
	if (mbits && !FNL_FAULT("win32-no-cursor-image")) {
		HDC dc = GetDC(NULL);
		color  = CreateDIBSection(dc, (const BITMAPINFO *)&bi, DIB_RGB_COLORS,
								  &bits, NULL, 0);
		ReleaseDC(NULL, dc);
	}
	if (color && bits) {
		uint32_t *out = bits; /* 32-bit rows need no padding */
		for (int y = 0; y < img->h; y++)
			for (int x = 0; x < img->w; x++) {
				const size_t i    = (size_t)y * (size_t)img->w + (size_t)x;
				const uint32_t px = img->px[i];
				const uint32_t al = px >> 24;
				uint32_t v        = al << 24;
				for (int s = 0; s < 24 && al; s += 8) {
					const uint32_t c = (px >> s) & 0xffu;
					const uint32_t u = (c * 255u + al / 2u) / al;
					v |= (u > 255u ? 255u : u) << s;
				}
				out[i] = v;
				if (al < 128u)
					mbits[(size_t)y * mstride + (size_t)x / 8u] |=
						(uint8_t)(0x80u >> (x % 8));
			}
		mask = CreateBitmap(img->w, img->h, 1, 1, mbits);
	}
	if (mask) {
		ICONINFO ii = {
			.fIcon    = FALSE,
			.xHotspot = (DWORD)img->hot_x,
			.yHotspot = (DWORD)img->hot_y,
			.hbmMask  = mask,
			.hbmColor = color,
		};
		cur = (HCURSOR)CreateIconIndirect(&ii);
	}
	/* CreateIconIndirect copied both bitmaps. */
	if (mask)
		DeleteObject(mask);
	if (color)
		DeleteObject(color);
	free(mbits);
	if (!cur) {
		p->image_failed_gen = a->cursor_image_gen;
		fnl_log(FNL_LOG_WARN, "Win32: no cursor made from the cursor image "
							  "(error %lu); the shape instead",
				(unsigned long)GetLastError());
		return NULL;
	}
	p->image_cursor     = cur;
	p->image_cursor_gen = a->cursor_image_gen;
	return cur;
}

/* Put the right cursor up for where the pointer is in the client area: the
 * caller's over what the caller draws, the arrow over what the library does.
 *
 * Only the client area's half of the decision, so only deco_cursor()'s shape
 * is read. The resize edges and the library's drag strip are answered from
 * WM_NCHITTEST in Windows' own vocabulary, so Windows picks their cursors
 * itself; and a capture hides the cursor through ShowCursor's count, which no
 * SetCursor here undoes.
 *
 * DECO_CURSOR_HIDDEN is the capture's, hidden above, or the caller's own
 * request (fnl_set_cursor_hidden): the latter is SetCursor(NULL), the pointer
 * off this window rather than the process's -- the window server's own
 * alternative to it, other backends' hidden cursor -- and the next
 * WM_SETCURSOR after the request clears puts the shape back.
 *
 * Set every time, and never skipped for being the shape set last: Windows
 * puts its own arrows up over the edges in between, so the cursor on screen
 * is not necessarily the one this function left there.
 *
 * The position is asked for rather than taken from App::ptr_x: WM_SETCURSOR is
 * sent *ahead* of the WM_MOUSEMOVE that would update it, so the stored one is
 * a message behind exactly when the pointer crosses from one zone to the
 * next. */
static void cursor_apply(App *a, HWND hwnd)
{
	POINT pt;
	if (!GetCursorPos(&pt))
		return;
	ScreenToClient(hwnd, &pt);
	const int s120 = want_s120(a);
	Edge edge;
	const Zone z =
		deco_hit(a, px_to_ptf(pt.x, s120), px_to_ptf(pt.y, s120), &edge);
	const DecoCursor c = deco_cursor(a, z, edge);
	HCURSOR old        = NULL;
	HCURSOR h          = NULL;
	if (c.kind != DECO_CURSOR_HIDDEN || a->pointer_captured) {
		if (c.image)
			h = image_cursor(a, &old);
		if (!h)
			h = cursor_handle(a->backend_state, c.shape);
	}
	SetCursor(h);
	if (old)
		DestroyIcon(old); /* CreateIconIndirect's, and no longer up */
}

/* The rectangle this window wants when maximized: the monitor's work area.
 *
 * Windows offers a maximized WS_THICKFRAME window a rectangle *larger* than
 * the work area for its frame to cover, and this window has none. A size that
 * fills the work area is read as "maximized" and the frame's overhang goes
 * back on, eight pixels a side at 100%, measured. That half is
 * max_client_rect()'s.
 *
 * ptMaxPosition is relative to the monitor's own origin, not the desktop's.
 * ptMaxTrackSize is left alone: it bounds SetWindowPos as well as maximize,
 * and borderless fullscreen wants the whole monitor. ptMinTrackSize is left
 * alone too, for the reason the size floor below gives. */
static void window_max_rect(HWND hwnd, MINMAXINFO *mmi)
{
	MONITORINFO mi = { .cbSize = sizeof mi };
	if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST),
						 &mi))
		return; /* the system's own defaults stand; they were prefilled */
	const RECT work      = monitor_work(&mi);
	mmi->ptMaxPosition.x = work.left - mi.rcMonitor.left;
	mmi->ptMaxPosition.y = work.top - mi.rcMonitor.top;
	mmi->ptMaxSize.x     = work.right - work.left;
	mmi->ptMaxSize.y     = work.bottom - work.top;
}

/* Windows 8.1's, which older headers leave out. */
#ifndef ABM_GETAUTOHIDEBAREX
#define ABM_GETAUTOHIDEBAREX 0x0000000b
#endif

/* The edge of `mon` an auto-hidden taskbar is on, as ABE_*, or -1 where
 * none is, or shell32 will not say. Asked of the shell, since an auto-hidden
 * bar reserves no work area and the monitor's rectangles cannot show it. */
static int autohide_edge(struct BackendHostState *hs, const RECT *mon)
{
	typedef UINT_PTR(WINAPI * AppBarFn)(DWORD, PAPPBARDATA);
	if (!hs->appbar_tried) {
		static const char *const shell[] = { "shell32.dll", NULL };
		void *lib        = fnl_lib_open_system(shell, NULL, 0);
		hs->appbar       = lib ? fnl_lib_sym(lib, "SHAppBarMessage") : NULL;
		hs->appbar_tried = true;
	}
	if (!hs->appbar)
		return -1;
	const AppBarFn ask = (AppBarFn)hs->appbar;
	static const UINT EDGES[] = { ABE_BOTTOM, ABE_TOP, ABE_LEFT, ABE_RIGHT };
	for (size_t i = 0; i < sizeof EDGES / sizeof EDGES[0]; i++) {
		APPBARDATA abd = { .cbSize = sizeof abd,
						   .uEdge  = EDGES[i],
						   .rc     = *mon };
		if (ask(ABM_GETAUTOHIDEBAREX, &abd))
			return (int)EDGES[i];
	}
	return -1;
}

/* WM_NCCALCSIZE for a maximized window: the client area is the part of the
 * proposed rectangle that is on the work area, and the overhang Windows put
 * back is left outside it, off the monitor, where the compositor clips it.
 *
 * An intersection and not an inset by the frame's metrics: it is the same
 * answer on Windows and no change at all where the rectangle already is the
 * work area. IsZoomed() and not App::is_maximized, because
 * this message precedes the WM_SIZE that sets the latter. The monitor is the
 * proposed rectangle's: the window itself is still where it was.
 *
 * Under an auto-hidden taskbar the work area is the whole monitor, and a
 * window that covers it is taken for one in full screen: the bar no longer
 * comes up at the edge. One pixel is left on the bar's edge for it. */
static void max_client_rect(struct BackendHostState *hs, HWND hwnd, RECT *r)
{
	if (!IsZoomed(hwnd))
		return;
	MONITORINFO mi = { .cbSize = sizeof mi };
	if (!GetMonitorInfoW(MonitorFromRect(r, MONITOR_DEFAULTTONEAREST), &mi))
		return;
	const RECT work = monitor_work(&mi);
	if (r->left < work.left)
		r->left = work.left;
	if (r->top < work.top)
		r->top = work.top;
	if (r->right > work.right)
		r->right = work.right;
	if (r->bottom > work.bottom)
		r->bottom = work.bottom;
	if (!EqualRect(&work, &mi.rcMonitor))
		return;
	const RECT *m = &mi.rcMonitor;
	switch (autohide_edge(hs, m)) {
	case ABE_BOTTOM: r->bottom = m->bottom - 1; break;
	case ABE_TOP: r->top = m->top + 1; break;
	case ABE_LEFT: r->left = m->left + 1; break;
	case ABE_RIGHT: r->right = m->right - 1; break;
	default: break;
	}
}

/* ---- the size floor, applied after the fact --------------------------------
 *
 * The window may not stay smaller than its own titlebar; deco_min_window() has
 * the figure. Nothing bounds the drag, and a timer grows the window back once
 * no mouse button is held. DESIGN *The size floor* has the rest. */
#define FLOOR_TIMER_ID 1
#define FLOOR_TIMER_MS 120
/* A paste's (*the clipboard*, below), for as long as the Wayland and X11
 * backends give a program that says nothing (CLIP_PATIENCE_S,
 * clip_linux.h). */
#define CLIP_TIMER_ID 2
#define CLIP_PATIENCE_MS 3000
static void clip_answer(App *a, bool give_up);
static void clip_leave(HWND hwnd);

static bool below_size_floor(App *a, HWND hwnd, int *want_w, int *want_h)
{
	if (!deco_client(a->is_fullscreen) || a->is_maximized || IsIconic(hwnd))
		return false;

	RECT c;
	if (!GetClientRect(hwnd, &c))
		return false;

	const int s120 = want_s120(a);
	int min_w, min_h;
	deco_min_window(a, false, &min_w, &min_h);
	const int px = scale_pt(min_w, s120), py = scale_pt(min_h, s120);
	const int w = (int)(c.right - c.left), h = (int)(c.bottom - c.top);
	if (w >= px && h >= py)
		return false;

	*want_w = w < px ? px : w;
	*want_h = h < py ? py : h;
	return true;
}

/* Arm the check. It does nothing unless the window is under the floor, and
 * nothing twice while one is pending, so every WM_SIZE can call it. */
static void arm_size_floor(App *a, HWND hwnd)
{
	int w, h;
	if (!below_size_floor(a, hwnd, &w, &h)) {
		/* At or above the floor: the next time the window goes under it is
		 * worth another try. */
		a->backend_state->floor_refused = false;
		return;
	}
	if (!a->backend_state->floor_timer && !a->backend_state->floor_refused)
		a->backend_state->floor_timer =
			SetTimer(hwnd, FLOOR_TIMER_ID, FLOOR_TIMER_MS, NULL);
}

static void enforce_size_floor(App *a, HWND hwnd)
{
	/* Still holding a button: a drag in progress, or one paused mid-way. Grow
	 * the window under a pointer that is still resizing it and the two fight;
	 * the timer keeps running and asks again. */
	/* The physical button, which GetAsyncKeyState reads: the right one
	 * where the user swapped them. */
	const int drag = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
	if (GetAsyncKeyState(drag) & ASYNC_KEY_DOWN)
		return;

	KillTimer(hwnd, FLOOR_TIMER_ID);
	a->backend_state->floor_timer = 0;

	int w, h;
	if (!below_size_floor(a, hwnd, &w, &h))
		return;

	SetWindowPos(hwnd, NULL, 0, 0, w, h,
				 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

	/* Asked, and not necessarily granted. The WM_SIZE this SetWindowPos
	 * provokes arms the timer again, so a manager that keeps the window where
	 * it wants it would be argued with eight times a second. One refusal is
	 * taken as the answer until the window is next seen at or above the
	 * floor. */
	if (below_size_floor(a, hwnd, &w, &h))
		a->backend_state->floor_refused = true;
}

/* Put a fullscreen window back where it belongs. WM_WINDOWPOSCHANGING answers
 * everything that *asks*, and not everything does: a configure can arrive
 * after the fullscreen move and overwrite it, seen leaving the maximized
 * state.
 *
 * Re-asserting converges rather than fights: this SetWindowPos goes back
 * through WM_WINDOWPOSCHANGING, the rectangle matches afterwards, and the
 * nested WM_SIZE it provokes returns at the EqualRect test. */
static void hold_fullscreen(App *a, HWND hwnd)
{
	const RECT *f = &a->backend_state->fs_rect;
	RECT r;

	if (!a->is_fullscreen || IsIconic(hwnd) || IsRectEmpty(f))
		return;
	if (!GetWindowRect(hwnd, &r) || EqualRect(&r, f))
		return;

	SetWindowPos(hwnd, HWND_TOP, f->left, f->top, f->right - f->left,
				 f->bottom - f->top, SWP_NOOWNERZORDER | SWP_NOACTIVATE);
}

/* WM_SIZE's handler, which a fullscreen change runs where Windows does not. */
static void on_size(App *a, HWND hwnd);

/* Defined with the output move below; the rectangle saved for leaving
 * fullscreen is a placement's, in its coordinates. */
static POINT workspace_origin(void);

static FnlRect rect_of(RECT r)
{
	const FnlRect f = { r.left, r.top, r.right - r.left, r.bottom - r.top };
	return f;
}

/* The rectangle fullscreen is left for, as it is by now. The window may be
 * on another monitor than it was, or on the same one at another density: its
 * size in pixels goes with that. And the monitor it was on may have gone,
 * where the rectangle is brought to the one the window is on: SetWindowPos()
 * takes any place, and Windows moves a stranded window only as the display
 * changes. */
static RECT saved_rect_now(const struct BackendState *p)
{
	RECT to = p->saved_rect;
	int w = to.right - to.left, h = to.bottom - to.top;
	if (p->saved_dpi && p->dpi && p->dpi != p->saved_dpi) {
		w = MulDiv(w, (int)p->dpi, (int)p->saved_dpi);
		h = MulDiv(h, (int)p->dpi, (int)p->saved_dpi);
		SetRect(&to, to.left, to.top, to.left + w, to.top + h);
	}
	MONITORINFO mi = { .cbSize = sizeof mi };
	if (MonitorFromRect(&to, MONITOR_DEFAULTTONULL) ||
		!GetMonitorInfoW(MonitorFromWindow(p->hwnd, MONITOR_DEFAULTTONEAREST),
						 &mi))
		return to;
	const FnlRect room = rect_of(monitor_work(&mi));
	if (w > room.w)
		w = room.w;
	if (h > room.h)
		h = room.h;
	int x, y;
	app_place_on_output(to.left, to.top, w, h, &room, &room, &x, &y);
	SetRect(&to, x, y, x + w, y + h);
	return to;
}

/* Borderless fullscreen: the whole monitor, no frame, back where it was after.
 *
 * The window rectangle is saved, and not a WINDOWPLACEMENT to hand back to
 * SetWindowPlacement: a placement records where the window would be with its
 * ordinary frame, so restoring one through a style that has just regained
 * WS_OVERLAPPEDWINDOW adds a frame this window does not draw -- 1280x754 came
 * back 1288x788, and grew again on every round trip. The maximized state is
 * the one thing a bare rectangle cannot carry, so it is remembered beside it
 * and re-applied. */
static void win32_set_fullscreen(App *a, bool on)
{
	struct BackendState *p = a->backend_state;
	if (IsIconic(p->hwnd)) {
		p->owed_fs    = true;
		p->owed_fs_on = on;
		return;
	}
	if (on == a->is_fullscreen)
		return;
	const uint32_t serial = p->size_serial;

	if (on) {
		/* WS_MAXIMIZE is masked out of the saved style, so the one style
		 * write below clears it along with WS_OVERLAPPEDWINDOW. A maximized
		 * window's rectangle belongs to the manager: where it is already the
		 * monitor's, the SetWindowPos below asks for what the window has, is
		 * skipped, and the style change alone drops the window to its restored
		 * rectangle while it believes it is fullscreen.
		 *
		 * Not ShowWindow(SW_RESTORE) first: that is a round trip through the
		 * manager, whose answer can arrive *after* the fullscreen move and
		 * overwrite it. The way out re-enters the maximized state
		 * with ShowWindow(SW_MAXIMIZE), from saved_maximized, and never
		 * through the style. */
		p->saved_style =
			(DWORD)GetWindowLongPtrW(p->hwnd, GWL_STYLE) & ~(DWORD)WS_MAXIMIZE;
		p->saved_maximized = a->is_maximized;
		p->saved_dpi       = p->dpi;
		/* A maximized window's rectangle is the screen's, which is not what
		 * it should come back to, so what is saved is the restored one. A
		 * placement's rectangle is in workspace coordinates, and the
		 * SetWindowPos that restores it takes screen ones (workspace_origin()),
		 * so it is converted here, once, where the space it is in is known.
		 * Any other window's own, since a snapped one's placement is where
		 * it was before the snap. */
		WINDOWPLACEMENT wp = { .length = sizeof wp };
		if (a->is_maximized && GetWindowPlacement(p->hwnd, &wp)) {
			const POINT o = workspace_origin();
			p->saved_rect = wp.rcNormalPosition;
			p->saved_rect.left += o.x;
			p->saved_rect.right += o.x;
			p->saved_rect.top += o.y;
			p->saved_rect.bottom += o.y;
		} else {
			GetWindowRect(p->hwnd, &p->saved_rect);
		}

		MONITORINFO mi = { .cbSize = sizeof mi };
		if (!GetMonitorInfoW(
				MonitorFromWindow(p->hwnd, MONITOR_DEFAULTTONEAREST), &mi))
			return;

		/* The style loses everything that would draw or reserve a frame. The
		 * bar is not drawn in fullscreen either -- deco_client() is false
		 * there -- so WM_NCCALCSIZE defers to the default, which for this
		 * style is no non-client area at all. */
		SetWindowLongPtrW(
			p->hwnd, GWL_STYLE,
			(LONG_PTR)(p->saved_style & ~(DWORD)WS_OVERLAPPEDWINDOW));
		/* What the window is held at for as long as it is fullscreen; see
		 * WM_WINDOWPOSCHANGING. Recorded before the move, because the move is
		 * the first thing that has to be held. */
		p->fs_rect       = mi.rcMonitor;
		a->is_fullscreen = true; /* before the move, so the WM_SIZE it
									* provokes publishes the right state */
		SetWindowPos(p->hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
					 mi.rcMonitor.right - mi.rcMonitor.left,
					 mi.rcMonitor.bottom - mi.rcMonitor.top,
					 SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
	} else {
		const RECT to = saved_rect_now(p);
		SetWindowLongPtrW(p->hwnd, GWL_STYLE, (LONG_PTR)p->saved_style);
		a->is_fullscreen = false;
		/* FRAMECHANGED with the restored style, so the frame this window does
		 * not want is recalculated away before the size lands on it. */
		SetWindowPos(p->hwnd, NULL, to.left, to.top, to.right - to.left,
					 to.bottom - to.top,
					 SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
		if (p->saved_maximized)
			ShowWindow(p->hwnd, SW_MAXIMIZE);
	}

	/* The state is published with a size, and a move that changes no size
	 * sends no WM_SIZE. A maximized window on a monitor whose work area is
	 * the whole of it -- no taskbar there -- already has the monitor's
	 * rectangle, and its fullscreen would never be told: so the handler runs
	 * here when nothing ran it. */
	if (p->size_serial == serial)
		on_size(a, p->hwnd);

	app_mark_urgent(a);
}

/* ---- the window procedure's handlers --------------------------------------
 *
 * One per message with a body worth a name. Each returns to a case in
 * wnd_proc(), which is where the choice between answering a message and
 * leaving it to DefWindowProc is made. */

/* Edge to Windows' hit code: what WM_NCHITTEST answers with, and what a
 * resize begun through the seam is entered by. EDGE_NONE is the move. */
static const uint8_t WIN32_EDGE_HT[EDGE_COUNT] = {
	[EDGE_NONE] = HTCAPTION,   [EDGE_T] = HTTOP,
	[EDGE_B] = HTBOTTOM,       [EDGE_L] = HTLEFT,
	[EDGE_R] = HTRIGHT,        [EDGE_TL] = HTTOPLEFT,
	[EDGE_TR] = HTTOPRIGHT,    [EDGE_BL] = HTBOTTOMLEFT,
	[EDGE_BR] = HTBOTTOMRIGHT,
};

/* WM_NCHITTEST: what the pointer is over, in Windows' own vocabulary.
 *
 * HTCAPTION for the strip buys the whole of the manager's caption behaviour
 * -- drag, double-click to maximize, snap to an edge, the system menu on a
 * right click -- which no sequence of calls reproduces.
 *
 * The edges are answered here because, with no non-client area left,
 * DefWindowProc has nothing to report but HTCLIENT.
 *
 * The buttons, the controls and a caller's run stay HTCLIENT: a point the
 * manager owns gets WM_NC* messages and never a WM_LBUTTONDOWN. */
static LRESULT hit_test(App *a, HWND hwnd, LPARAM lp)
{
	POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }; /* screen */
	ScreenToClient(hwnd, &pt);
	const int s120 = want_s120(a);
	Edge edge;
	const Zone z =
		deco_hit(a, px_to_ptf(pt.x, s120), px_to_ptf(pt.y, s120), &edge);
	if (z == ZONE_RESIZE)
		return WIN32_EDGE_HT[edge];
	return z == ZONE_TITLEBAR ? HTCAPTION : HTCLIENT;
}

/* WM_WINDOWPOSCHANGING: a fullscreen window is the monitor, and stays it.
 * Borderless fullscreen is a rectangle this library chose, not a state the
 * window manager is keeping for it, so anything that proposes another is
 * answered with fs_rect. */
static void on_pos_changing(const App *a, WINDOWPOS *pos)
{
	const RECT *f = &a->backend_state->fs_rect;
	pos->x        = f->left;
	pos->y        = f->top;
	pos->cx       = f->right - f->left;
	pos->cy       = f->bottom - f->top;
	pos->flags &= ~(UINT)(SWP_NOMOVE | SWP_NOSIZE);
}

/* ---- one size at a time ---------------------------------------------------
 *
 * The window procedure does not return from a size until the frame drawn at
 * that size has been presented, or SIZE_AWAIT_MS has passed.
 *
 * A swapchain is built for the client area as it is at that moment, and one
 * that no longer matches by the present is refused by the driver that checks
 * (NVIDIA's: VK_ERROR_OUT_OF_DATE_KHR, and the frame is gone). A new one is
 * 17 to 30 ms on the Windows drivers measured, so sizes arriving faster than
 * that -- a border dragged with any mouse, a caller asking 250 times a
 * second -- left a loop turning at the display's rate and presenting three
 * frames a second. Held here, the next size is taken when the last has been
 * shown, the ones between are never the window's, and every rebuild ends in
 * a frame.
 *
 * Bounded, because a frame is not owed: a covered window presents nothing
 * and a lost device is busy. One wait that timed out is the last until a
 * frame has answered a size again (size_live), so a window that is not
 * drawing costs its thread a quarter of a second once and not per message;
 * and it says so, because a frame that never comes back from the driver is
 * otherwise a window that stopped for no reason anybody can see.
 *
 * Sent messages are dispatched meanwhile and nothing else is: the frame's
 * thread may be inside the driver sending this window one. Not the posted
 * ones -- taking input off the queue inside a size would take the button's
 * release from the loop that is dragging the border -- and pumping those too
 * was measured to change nothing. A size that arrives while this waits
 * publishes and does not wait a second time. */
#define SIZE_AWAIT_MS 250

static void size_await(App *a)
{
	struct BackendState *p = a->backend_state;

	if (p->size_awaiting || !p->size_event ||
		!fnl_atomic_load_bool(&p->size_live) || IsIconic(p->hwnd) ||
		!IsWindowVisible(p->hwnd))
		return;

	const uint32_t serial = p->size_serial;
	const DWORD t0        = GetTickCount();

	p->size_awaiting = true;
	/* Signed, so a serial that wrapped still orders. */
	while ((int32_t)(fnl_atomic_load_u32(&p->size_shown) - serial) < 0) {
		const DWORD gone = GetTickCount() - t0;
		if (gone >= SIZE_AWAIT_MS) {
			fnl_atomic_store_bool(&p->size_live, false);
			fnl_log(FNL_LOG_WARN,
					"no frame at the new size in %d ms; sizes "
					"are not waited for until one is shown",
					SIZE_AWAIT_MS);
			break;
		}
		if (MsgWaitForMultipleObjectsEx(1, &p->size_event, SIZE_AWAIT_MS - gone,
										QS_SENDMESSAGE,
										0) == WAIT_OBJECT_0 + 1) {
			/* Asking is what dispatches them; nothing is taken off the
			 * queue. */
			MSG m;
			PeekMessageW(&m, NULL, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
		}
	}
	p->size_awaiting = false;
}

/* The frame's thread, just ahead of the present that answers `serial`. The
 * word is passed on in win32_flush(), which is after it. */
static void win32_ack_configure(App *a, uint32_t serial)
{
	fnl_mutex_lock(&a->lock);
	if (a->cfg_serial == serial)
		a->cfg_pending = false;
	fnl_mutex_unlock(&a->lock);
	struct BackendState *p = a->backend_state;
	fnl_mutex_lock(&p->ack_lock);
	p->size_acked     = serial;
	p->size_ack_owed  = true;
	p->size_ack_calls = a->present_calls;
	fnl_mutex_unlock(&p->ack_lock);
}

/* The size owed, given back to the window's thread, if one is. */
static void size_release_owed(struct BackendState *p) FNL_REQUIRES(p->ack_lock)
{
	if (!p->size_ack_owed)
		return;
	p->size_ack_owed = false;
	fnl_atomic_store_u32(&p->size_shown, p->size_acked);
	fnl_atomic_store_bool(&p->size_live, true);
	if (p->size_event)
		SetEvent(p->size_event);
}

/* The frame's thread, once the present has returned -- whatever it returned:
 * a present that failed is a frame the loop draws again, and the size after
 * it must not wait on this one. */
static void win32_flush(App *a)
{
	struct BackendState *p = a->backend_state;

	/* The child a move made has presented: from here on nothing erases it
	 * (present_proc). After the present, as the ack below is. */
	if (p->present && !fnl_atomic_load_bool(&p->present_presented) &&
		a->present_calls != p->present_calls_at_renew)
		fnl_atomic_store_bool(&p->present_presented, true);

	/* Not the flush app_surface_sync() makes ahead of the present: the
	 * size is held until the present has returned, and the frame it shows
	 * waited for where it can be (ack_when_shown) -- by the renderer's
	 * waiter while App::ack_held, which then releases it itself. */
	fnl_mutex_lock(&p->ack_lock);
	if (a->present_calls != p->size_ack_calls &&
		!fnl_atomic_load_bool(&a->ack_held))
		size_release_owed(p);
	fnl_mutex_unlock(&p->ack_lock);
}

/* [renderer's waiter] The frame the size was held for is on the screen. */
static void win32_ack_release(App *a)
{
	struct BackendState *p = a->backend_state;
	fnl_mutex_lock(&p->ack_lock);
	size_release_owed(p);
	fnl_mutex_unlock(&p->ack_lock);
}

/* The child frames are presented into, where a move made one: the whole
 * client area, ahead of the size being published, so the surface the
 * renderer asks after has the size the frame is drawn at. */
static void present_follow(HWND hwnd, HWND present)
{
	RECT c;
	if (present && GetClientRect(hwnd, &c))
		SetWindowPos(present, NULL, 0, 0, c.right - c.left, c.bottom - c.top,
					 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
}

static void win32_wakeup(App *a);

static void on_size(App *a, HWND hwnd)
{
	/* A minimize says nothing about the maximized state: the window still
	 * is one, which matters for the state fullscreen saves and restores. The
	 * state is the window's own, as the size is (publish_size()), and not
	 * WM_SIZE's wParam: any program may post one. */
	if (!IsIconic(hwnd)) {
		a->is_maximized = IsZoomed(hwnd) != 0;
		/* On a turn of its own and not inside the restore, which is still
		 * placing the window. */
		const struct BackendState *p = a->backend_state;
		if (p->owed_fs || p->owed_max || p->owed_size || p->owed_output[0])
			win32_wakeup(a);
	}
	/* The fullscreen move first, where one is owed: a configure applied
	 * before it is not the rectangle to publish (hold_fullscreen's own
	 * comment says why), and the child and the size follow from the
	 * corrected one. */
	hold_fullscreen(a, hwnd);
	present_follow(hwnd, a->backend_state->present);
	publish_size(a);
	/* Nothing bounded the resize, so this is what puts the floor back once
	 * the pointer lets go. */
	arm_size_floor(a, hwnd);
	capture_follow(a, hwnd);
	/* Last: everything above is this size's, and the wait is for its
	 * frame. */
	size_await(a);
}

/* A move to another monitor at the same DPI changes no size. Cheap: the
 * monitor is only asked about when its handle changed. */
static void imm_place(App *a, HWND hwnd);

static void on_move(App *a, HWND hwnd)
{
	if (a->backend_state->ime_composing)
		imm_place(a, hwnd);
	publish_output(a, false);
	hold_fullscreen(a, hwnd);
	capture_follow(a, hwnd);
}

static void on_dpi_changed(App *a, HWND hwnd, WPARAM wp, LPARAM lp)
{
	/* The suggested rectangle is not advice: refusing it leaves the window
	 * at a physical size that no longer matches its logical one, and the
	 * next drag snaps. */
	struct BackendState *p = a->backend_state;
	const uint32_t serial  = p->size_serial;
	/* By the density and not by the library's scale, which an override
	 * holds: the rectangle below grows by it either way. A window that
	 * fills its monitor has that monitor's pixels, at any density. */
	if (p->dpi && !a->is_fullscreen && !a->is_maximized)
		app_reticle_scale(a, (double)HIWORD(wp) / p->dpi);
	p->dpi                = HIWORD(wp);
	const RECT *sug       = (const RECT *)lp;
	SetWindowPos(hwnd, NULL, sug->left, sug->top, sug->right - sug->left,
				 sug->bottom - sug->top, SWP_NOZORDER | SWP_NOACTIVATE);
	/* The rectangle may already be the window's -- a fullscreen one is held
	 * at fs_rect, a maximized one filling the work area is put back where it
	 * is -- and no WM_SIZE follows it. The scale moved anyway, and with it
	 * the points, the output's and the floor's: the publish runs here, as
	 * win32_set_fullscreen() runs it, unless the WM_SIZE above already
	 * did. */
	if (p->size_serial == serial)
		on_size(a, hwnd);
}

/* Defined below, with the input method's table it reaches. */
static void ime_cancel(App *a, HWND hwnd);

/* WM_SETFOCUS and WM_KILLFOCUS. */
static void on_focus(App *a, bool in)
{
	/* Focus loss never delivers the matching key releases, so every held key
	 * is dropped; and the keys already down are seeded before the caller
	 * hears about the focus, so fnl_key_down() already answers by then. */
	app_keys_clear(a);
	a->backend_state->shift_hidden = 0;
	/* Nor does the low half of a pair cut by the move: a later lone one
	 * must not be joined to this high one. */
	a->backend_state->char_high = 0;
	a->backend_state->char_mute = false;
	/* A composition does not survive it either: the context goes with the
	 * focus, and a caller drawing the last preedit over an unfocused window
	 * would draw something gone, as the other backends' leave clears it. */
	if (!in)
		ime_cancel(a, a->backend_state->hwnd);
	if (in)
		seed_held_keys(a);
	/* The confinement goes with the focus and the capture does not.
	 * ClipCursor is global and ShowCursor is a process-wide counter, so a
	 * window holding both after losing focus has confined and hidden the
	 * cursor over somebody else's window. */
	if (a->pointer_captured)
		capture_apply(a, in);
	app_publish_focus(a, in);
	app_post_focus(a, in);
	/* The registration is the capturing window's, which a focus change may
	 * have made another. */
	raw_follow(a);
}

/* ---- Shift round the keypad ---------------------------------------------
 *
 * With Num Lock on and Shift held, Windows lets Shift go before a keypad
 * key goes down and presses it again after the key comes up, so that the
 * layout gives the navigation key: a WM_KEYUP and a WM_KEYDOWN of the Shift
 * the person holds, spelt as the real ones are (scancode 0x2a or 0x36, not
 * extended). fenestal.h promises the caller neither. What tells them apart
 * is the time: the release made up carries the keypad press's own message
 * time, and the press made up the keypad release's (schenker, Windows 11
 * 26300, 2026-12-08; DESIGN *Shift is held as the person holds it*). */

/* A keypad key of the ones Num Lock turns into the navigation cluster:
 * not extended, 7 to the point, minus and plus aside. */
static bool keypad_nav(LPARAM lp)
{
	const unsigned sc = (unsigned)(lp >> 16) & 0xffu;
	return !((lp >> 24) & 1) && sc >= SC_KP_FIRST && sc <= SC_KP_LAST &&
		   sc != SC_KP_SUBTRACT && sc != SC_KP_ADD;
}

static uint8_t shift_bit(FnlKey k)
{
	return k == FNL_KEY_LSHIFT ? 1u : k == FNL_KEY_RSHIFT ? 2u : 0u;
}

/* Whether this Shift release is Windows' own: the next key message waiting
 * is a keypad press, or the other Shift's release on its way to one, at
 * this message's time. Peeked, not taken: the loop dispatches it next. */
static bool shift_made_up(App *a)
{
	MSG next;
	if (!PeekMessageW(&next, a->backend_state->hwnd, WM_KEYFIRST, WM_KEYLAST,
					  PM_NOREMOVE | PM_NOYIELD) ||
		(LONG)next.time != GetMessageTime())
		return false;
	if (next.message == WM_KEYDOWN || next.message == WM_SYSKEYDOWN)
		return keypad_nav(next.lParam);
	return (next.message == WM_KEYUP || next.message == WM_SYSKEYUP) &&
		   shift_bit(key_from_scancode(next.lParam)) != 0;
}

/* A keypad key's release with a Shift hidden: Windows presses that Shift
 * again next, unless the person let go of it meanwhile, which only the
 * system's own state says. */
static void shift_let_go(App *a)
{
	static const int VK[2] = { VK_LSHIFT, VK_RSHIFT };
	static const FnlKey KEY[2] = { FNL_KEY_LSHIFT, FNL_KEY_RSHIFT };
	struct BackendState *s = a->backend_state;
	for (int i = 0; i < 2; i++)
		if ((s->shift_hidden & (1u << i)) &&
			!(GetAsyncKeyState(VK[i]) & ASYNC_KEY_DOWN)) {
			s->shift_hidden = (uint8_t)(s->shift_hidden & ~(1u << i));
			app_key(a, KEY[i], false);
		}
}

/* The Windows key's release goes to the shell alone after some of its
 * shortcuts -- Win+Space, Win+V -- and no focus moves to clear the held set:
 * the key would read as down, and no binding that asks for the modifiers it
 * names would act, until it is pressed again. So the next input looks, by the
 * state its own message leaves (GetKeyState()), which a release still in the
 * queue is not in yet; SDL and GLFW ask the same at each poll. */
static void super_let_go(App *a)
{
	static const int VK[2] = { VK_LWIN, VK_RWIN };
	static const FnlKey KEY[2] = { FNL_KEY_LSUPER, FNL_KEY_RSUPER };
	for (int i = 0; i < 2; i++)
		if (fnl_key_down(a, KEY[i]) && !(GetKeyState(VK[i]) & 0x8000))
			app_key(a, KEY[i], false);
}

/* WM_KEYDOWN and WM_SYSKEYDOWN. A repeat is never a press: it reaches the
 * caller only as the repeat a text field asks for, which app_key_repeat()
 * drops otherwise.
 *
 * The repeat bit is the virtual key's, and both Shifts are VK_SHIFT: the
 * second one down says it was down already, and is a press all the same.
 * So a Shift's press is one the caller does not hold yet. That takes in the
 * press Windows makes up after a keypad key for the Shift that is still
 * held -- with both down it lets one go with no message at all. */
static void on_key_down(App *a, LPARAM lp)
{
	const FnlKey k  = key_from_scancode(lp);
	const uint8_t b = shift_bit(k);
	super_let_go(a);
	/* The press after the keypad key: the caller never heard it let go. */
	if (b && (a->backend_state->shift_hidden & b)) {
		a->backend_state->shift_hidden =
			(uint8_t)(a->backend_state->shift_hidden & ~b);
		return;
	}
	const bool repeat =
		b ? fnl_key_down(a, k) : (lp & LPARAM_KEY_REPEAT) != 0;
	a->backend_state->char_mute =
		!(repeat ? app_key_repeat(a, k) : app_key(a, k, true));
}

/* WM_KEYUP and WM_SYSKEYUP. With both Shift keys held Windows sends no
 * key-up for the first one let go, only for the second: the other Shift
 * goes with this one where the library still holds it and the system says
 * it is up, or it would read as held until the focus next left. */
static void on_key_up(App *a, LPARAM lp)
{
	const FnlKey k  = key_from_scancode(lp);
	const uint8_t b = shift_bit(k);
	/* Every WM_CHAR of a key down came before this: a posted message is
	 * fetched ahead of input. One that comes after is no key down's --
	 * another program's, or what Alt and the keypad's digits spelt. */
	a->backend_state->char_mute = false;
	if (b && fnl_key_down(a, k) && shift_made_up(a)) {
		a->backend_state->shift_hidden |= b;
		return;
	}
	if (b)
		a->backend_state->shift_hidden =
			(uint8_t)(a->backend_state->shift_hidden & ~b);
	app_key(a, k, false);
	if (keypad_nav(lp) && a->backend_state->shift_hidden)
		shift_let_go(a);
	if (k != FNL_KEY_LSHIFT && k != FNL_KEY_RSHIFT)
		return;
	const FnlKey other = k == FNL_KEY_LSHIFT ? FNL_KEY_RSHIFT : FNL_KEY_LSHIFT;
	const int vk       = k == FNL_KEY_LSHIFT ? VK_RSHIFT : VK_LSHIFT;
	if (fnl_key_down(a, other) && !(GetKeyState(vk) & 0x8000))
		app_key(a, other, false);
}

/* WM_CHAR: what the key typed. The system has already applied the layout, the
 * dead keys, AltGr and an input method's committed string, which
 * DefWindowProc turns into these. TranslateMessage posts it from the
 * WM_KEYDOWN the loop is about to dispatch, so it lands after that key's
 * event -- the order fenestal.h gives -- and once more per repeat. By then
 * the render thread may have answered the event by opening a field, so what
 * the key types was settled with the key (char_mute).
 *
 * UTF-16, one unit a message: a high surrogate is held for the low one, and a
 * low one with nothing held types nothing. Control characters come through
 * here too and are app_text()'s to drop. */
static void on_char(App *a, WPARAM wp)
{
	if (a->backend_state->char_mute)
		return;
	const uint32_t u = (uint32_t)wp & 0xffffu;
	if (u >= 0xd800 && u <= 0xdbff) {
		a->backend_state->char_high = u;
		return;
	}
	uint32_t cp = u;
	if (u >= 0xdc00 && u <= 0xdfff) {
		if (!a->backend_state->char_high)
			return;
		cp = 0x10000u + ((a->backend_state->char_high - 0xd800u) << 10) +
			 (u - 0xdc00u);
	}
	a->backend_state->char_high = 0;
	app_text(a, cp);
}

/* ---- the input method -------------------------------------------------------
 *
 * What an input method is composing is the caller's to draw, as on Wayland
 * and macOS: FNL_EVENT_COMPOSE carries it, and the system's composition
 * window is never shown. Left to DefWindowProc, the system would show its
 * composition window over the window. The committed text is typed from
 * WM_IME_COMPOSITION itself, which is then not
 * passed on, so it is never typed a second time as WM_IME_CHAR.
 *
 * imm32 is opened at run time and not linked (DESIGN *One build per
 * operating system*, *The link line*), once a process, and only ever used
 * on the window's thread. Where it will not open, every message goes to
 * DefWindowProc as it did before. */

typedef HIMC(WINAPI *ImmGetContextFn)(HWND);
typedef BOOL(WINAPI *ImmReleaseContextFn)(HWND, HIMC);
typedef LONG(WINAPI *ImmGetCompositionStringWFn)(HIMC, DWORD, LPVOID, DWORD);
typedef BOOL(WINAPI *ImmNotifyIMEFn)(HIMC, DWORD, DWORD, DWORD);
typedef BOOL(WINAPI *ImmSetCompositionWindowFn)(HIMC, LPCOMPOSITIONFORM);
typedef BOOL(WINAPI *ImmSetCandidateWindowFn)(HIMC, LPCANDIDATEFORM);
typedef BOOL(WINAPI *ImmAssociateContextExFn)(HWND, HIMC, DWORD);

static struct {
	bool tried;
	ImmGetContextFn get;
	ImmReleaseContextFn release;
	ImmGetCompositionStringWFn string;
	ImmNotifyIMEFn notify;
	ImmSetCompositionWindowFn place_composition;
	ImmSetCandidateWindowFn place_candidates;
	/* Optional: without it the input method stays associated with text
	 * entry off, and composes keys meant as keys (imm_associate()). */
	ImmAssociateContextExFn associate;
} imm;

/* The composition cancelled with the focus, and the caller's copy of it
 * cleared. Here, below the table on_focus() cannot see. */
static void ime_cancel(App *a, HWND hwnd)
{
	if (imm.get && hwnd) {
		const HIMC c = imm.get(hwnd);
		if (c) {
			imm.notify(c, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
			imm.release(hwnd, c);
		}
	}
	app_compose_set(a, NULL);
	a->backend_state->ime_composing = false;
}

static bool imm_load(void)
{
	if (imm.tried)
		return imm.get != NULL;
	imm.tried                        = true;
	static const char *const NAMES[] = { "imm32.dll", NULL };
	char why[160]                    = "FNL_FAULT";
	void *lib = FNL_FAULT("win32-no-imm32")
					? NULL
					: fnl_lib_open_system(NAMES, why, sizeof why);
	if (lib) {
		imm.get = (ImmGetContextFn)fnl_lib_sym(lib, "ImmGetContext");
		imm.release =
			(ImmReleaseContextFn)fnl_lib_sym(lib, "ImmReleaseContext");
		imm.string = (ImmGetCompositionStringWFn)fnl_lib_sym(
			lib, "ImmGetCompositionStringW");
		imm.notify = (ImmNotifyIMEFn)fnl_lib_sym(lib, "ImmNotifyIME");
		imm.place_composition = (ImmSetCompositionWindowFn)fnl_lib_sym(
			lib, "ImmSetCompositionWindow");
		imm.place_candidates =
			(ImmSetCandidateWindowFn)fnl_lib_sym(lib, "ImmSetCandidateWindow");
		imm.associate = (ImmAssociateContextExFn)fnl_lib_sym(
			lib, "ImmAssociateContextEx");
		if (!imm.get || !imm.release || !imm.string || !imm.notify ||
			!imm.place_composition || !imm.place_candidates) {
			snprintf(why, sizeof why, "imm32.dll lacks a function");
			imm.get = NULL;
		}
	}
	if (!imm.get) {
		fnl_log(FNL_LOG_WARN,
				"no input method composition (%s): the "
				"system shows it in a window of its own",
				why);
		return false;
	}
	return true;
}

/* The composition as UTF-8, empty when there is none, cut to what the
 * buffer holds; a commit is imm_result()'s. */
static void imm_string(HIMC c, DWORD which, char *out, int out_n)
{
	WCHAR w[256];
	WCHAR *heap  = NULL;
	WCHAR *s     = w;
	size_t units = sizeof w / sizeof *w;
	LONG got = imm.string(c, which, w, (DWORD)(sizeof w - sizeof *w));
	/* A buffer too small is answered with the size needed and nothing
	 * copied: the string is asked for again, whole, in a buffer that holds
	 * it. Reading the stack's as it stood would type whatever was there. */
	if (got > (LONG)(sizeof w - sizeof *w)) {
		heap = malloc((size_t)got + sizeof *heap);
		if (!heap) {
			got = 0;
		} else {
			/* The second answer may be a larger requirement again --
			 * the composition moved between the calls -- and then it
			 * copied nothing into the block. */
			const LONG room = got;
			units = (size_t)got / sizeof *w + 1u;
			got   = imm.string(c, which, heap, (DWORD)got);
			if (got > room)
				got = 0;
			s = heap;
		}
	}
	size_t n = got > 0 ? (size_t)got / sizeof *w : 0;
	if (n >= units)
		n = units - 1;
	s[n] = 0;
	if (out_n <= 1) {
		if (out_n == 1)
			out[0] = '\0';
		free(heap);
		return;
	}
	/* What `out` can hold, a unit at worst three bytes -- a pair is four:
	 * a composition past that is cut rather than the event emptied, and
	 * never between the halves of a pair. */
	size_t take = n;
	const size_t most = (size_t)(out_n - 1) / 3u;
	if (take > most)
		take = most;
	if (take > 0 && take < n && s[take - 1] >= 0xD800 && s[take - 1] <= 0xDBFF)
		take--;
	const int made = WideCharToMultiByte(CP_UTF8, 0, s, (int)take, out,
										out_n - 1, NULL, NULL);
	if (made <= 0)
		out[0] = '\0';
	else
		out[made] = '\0';
	free(heap);
}

/* The committed string, whole, as UTF-8 the caller frees; NULL where there
 * is none. Not imm_string(), whose cut is the composition's: a commit is
 * typed a character at a time, and nothing it is copied into is bounded. */
static char *imm_result(HIMC c)
{
	const LONG bytes = imm.string(c, GCS_RESULTSTR, NULL, 0);
	if (bytes <= 0)
		return NULL;
	WCHAR *w = malloc((size_t)bytes);
	if (!w)
		return NULL;
	/* A second answer larger than the first copied nothing: the commit
	 * moved between the calls, and is dropped rather than read torn. */
	const LONG got = imm.string(c, GCS_RESULTSTR, w, (DWORD)bytes);
	char      *out = NULL;
	if (got > 0 && got <= bytes) {
		const int units = (int)((size_t)got / sizeof *w);
		const int need =
			WideCharToMultiByte(CP_UTF8, 0, w, units, NULL, 0, NULL, NULL);
		if (need > 0)
			out = malloc((size_t)need + 1);
		if (out) {
			const int made = WideCharToMultiByte(CP_UTF8, 0, w, units, out,
												 need, NULL, NULL);
			out[made > 0 ? made : 0] = '\0';
		}
	}
	free(w);
	return out;
}

/* WM_IME_COMPOSITION: what was committed is typed, then the composition
 * becomes what is left of it, in Wayland's order (ti_done()). False where
 * there is no imm32, and DefWindowProc is to have the message. */
static bool on_composition(App *a, HWND hwnd, LPARAM lp)
{
	if (!imm_load())
		return false;
	const HIMC c = imm.get(hwnd);
	if (!c)
		return false;
	char u[COMPOSE_MAX];
	/* A message carrying neither string -- GCS_CURSORPOS alone, an IME's
	 * caret move inside an unchanged composition -- changes nothing; the
	 * `u` it would hand on clears a composition that is still up. The end
	 * of one is WM_IME_ENDCOMPOSITION's. */
	if (!(lp & (GCS_RESULTSTR | GCS_COMPSTR))) {
		imm.release(hwnd, c);
		return true;
	}
	if (lp & GCS_RESULTSTR) {
		char *r = imm_result(c);
		app_text_utf8(a, r);
		free(r);
	}
	u[0] = '\0';
	if ((lp & GCS_COMPSTR) && app_text_input(a))
		imm_string(c, GCS_COMPSTR, u, (int)sizeof u);
	imm.release(hwnd, c);
	app_compose_set(a, u);
	return true;
}

/* The caret (fnl_set_text_rect_pt()) to the input method, in client pixels:
 * the window's points with no ring around them, as on_motion() reads them.
 * A field that never said gets the window's corner, as on Wayland. Both
 * forms are the client's, as the input method manager defines them and as
 * Chromium and SDL give them; an input method that turns them into the
 * screen's when they are set is told again when the window moves
 * (on_move()). */
static void imm_place(App *a, HWND hwnd)
{
	if (!hwnd || !imm_load())
		return;
	int x, y, w, h;
	if (!app_text_rect(a, &x, &y, &w, &h)) {
		x = y = 0;
		w = h = 1;
	}
	const int s120 = want_s120(a);
	const LONG l = scale_pt(x, s120), t = scale_pt(y, s120);
	const LONG r = l + scale_pt(w, s120), b = t + scale_pt(h, s120);
	const HIMC c = imm.get(hwnd);
	if (!c)
		return;
	COMPOSITIONFORM cf = { .dwStyle = CFS_POINT, .ptCurrentPos = { l, t } };
	CANDIDATEFORM cand = { .dwIndex      = 0,
						   .dwStyle      = CFS_EXCLUDE,
						   .ptCurrentPos = { l, t },
						   .rcArea       = { l, t, r, b } };
	imm.place_composition(c, &cf);
	imm.place_candidates(c, &cand);
	imm.release(hwnd, c);
}

/* The input method associated with the window while text entry is on and
 * not while it is off: associated, a CJK input method composes the keys a
 * game reads as keys. IACE_DEFAULT gives the window back the thread's
 * default context; a NULL context with no flag takes it away. A composition
 * is cancelled before, since the context is how it is reached. */
static void imm_associate(App *a, HWND hwnd)
{
	if (!hwnd || !imm_load() || !imm.associate)
		return;
	(void)imm.associate(hwnd, NULL, app_text_input(a) ? IACE_DEFAULT : 0);
}

/* Text entry went on, or its caret moved: the input method is associated
 * and told where. It went off: a composition still up is cancelled, so it
 * neither lingers on the caller's screen nor commits into the next one, and
 * the input method is let go of (imm_associate()). */
static void win32_text_input_changed(App *a)
{
	const HWND hwnd = a->backend_state->hwnd;
	if (app_text_input(a)) {
		imm_associate(a, hwnd);
		imm_place(a, hwnd);
		return;
	}
	if (imm.get && hwnd) {
		const HIMC c = imm.get(hwnd);
		if (c) {
			imm.notify(c, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
			imm.release(hwnd, c);
		}
	}
	app_compose_set(a, NULL);
	a->backend_state->ime_composing = false;
	imm_associate(a, hwnd);
}

/* A captured pointer's raw report: its movement, as the reticle's and the
 * caller's. */
static void raw_motion(App *a, const RAWMOUSE *m)
{
	/* A report of a button alone moves nothing, and is no motion to the
	 * caller nor to fnl_input_latency_ms(). */
	if (!(m->usFlags & MOUSE_MOVE_ABSOLUTE) && (m->lLastX || m->lLastY)) {
		/* Raw input counts device movement, which lands on this window as
		 * pixels: the reticle's own unit. */
		const double dx = (double)m->lLastX;
		const double dy = (double)m->lLastY;
		app_reticle_move(a, dx, dy);

		/* The caller's copy is in *points*, like every position this backend
		 * reports: a caller integrates these to move a reticle of its own,
		 * and in pixels it would run fast above 100%. */
		const int s120 = want_s120(a);
		app_pointer_relative(a, px_to_ptf(dx, s120), px_to_ptf(dy, s120));
	}
}

/* WM_INPUT: a captured pointer's motion. The message goes on to
 * DefWindowProc whatever was read of it: RIM_INPUT asks for that, and it is
 * what frees the report (rawin_proc() does the same). */
static void on_raw_input(App *a, LPARAM lp)
{
	/* Only while this window is in front, as raw_forwarded() asks: a
	 * registration naming the window still delivers while another window
	 * of the process is, and a capture suspended behind a dialog would
	 * turn the view with the pointer moved there. */
	if (!a->pointer_captured ||
		GetForegroundWindow() != a->backend_state->hwnd)
		return;
	RAWINPUT ri;
	UINT size = sizeof ri;
	if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &ri, &size,
						sizeof(RAWINPUTHEADER)) == (UINT)-1)
		return;
	if (ri.header.dwType == RIM_TYPEMOUSE)
		raw_motion(a, &ri.data.mouse);
}

/* FNL_WM_RAW, and ahead of every input message while captured, so that a
 * click lands after the motion before it: the captured pointer's reports
 * the raw input thread handed on, each stamped with when it arrived there.
 * Only while this window is in front, as raw input registered on it
 * without INPUTSINK was. */
static void raw_forwarded(App *a)
{
	struct BackendState *p = a->backend_state;
	RawForward got[32];
	int n;
	/* A wake posted to this window in the instant before another took the
	 * capture would otherwise drain that window's reports out of the shared
	 * ring and discard them: the wake is this window's only while it holds
	 * the pointer. */
	if (!a->pointer_captured)
		return;
	struct RawIn *r = raw_thread(a);
	if (!r)
		return;
	while ((n = rawin_forwarded(r, got, 32)) > 0) {
		if (!a->pointer_captured || GetForegroundWindow() != p->hwnd)
			continue;
		const double now = now_seconds();
		for (int i = 0; i < n && a->pointer_captured; i++) {
			app_input_age(a, now - got[i].t);
			raw_motion(a, &got[i].m);
		}
	}
}

/* Whether the mouse message being handled is one Windows made of a finger:
 * the first contact's promotion (*the touchscreen and the pen*, below). Its
 * extra information carries the pen-and-touch signature, MI_WP_SIGNATURE,
 * with 0x80 set for touch; a pen's promotion has the signature without it,
 * and a pen is the caller's pointer whatever is asked. Valid for a message
 * GetMessage took off the queue, which every mouse message is. */
#define PROMOTED_MASK        0xFFFFFF00u
#define PROMOTED_SIGNATURE   0xFF515700u
#define PROMOTED_TOUCH       0x00000080u

static bool mouse_from_touch(void)
{
	const DWORD x = (DWORD)(ULONG_PTR)GetMessageExtraInfo();
	return (x & PROMOTED_MASK) == PROMOTED_SIGNATURE &&
		   (x & PROMOTED_TOUCH) != 0;
}

/* WM_MOUSEMOVE: the pointer's position in logical points, the space the
 * overlay draws in; Win32 reports client-area pixels. Suppressed while
 * captured, when WM_INPUT's deltas carry the movement. */
static void on_motion(App *a, HWND hwnd, LPARAM lp)
{
	struct BackendState *p = a->backend_state;
	super_let_go(a);
	if (a->pointer_captured)
		return;

	const int s120   = want_s120(a);
	a->ptr_x         = px_to_ptf(GET_X_LPARAM(lp), s120);
	a->ptr_y         = px_to_ptf(GET_Y_LPARAM(lp), s120);
	const bool touch = mouse_from_touch();

	/* The mouse inside a window a finger entered: a caller that was not
	 * told of the finger's enter is told now, before the motion. */
	if (!touch && p->touch_entered) {
		p->touch_entered = false;
		if (a->no_touch_pointer && p->tracking_leave)
			app_pointer_presence(a, true, a->ptr_x, a->ptr_y);
	}
	/* The mark put back as found: a finger's press can be inside the modal
	 * loop win32_drag() runs, whose messages come through here. */
	const bool was = a->touch_driving;
	app_pointer_from_touch(a, touch);
	/* Asked for once per entry, and re-armed by the leave itself. Win32 sends
	 * nothing to say the pointer has gone unless asked, so a titlebar button
	 * would stay lit and a caller would never hear the pointer arrive or
	 * leave -- TME_LEAVE is what brings the WM_MOUSELEAVE that says both. */
	if (!p->tracking_leave) {
		TRACKMOUSEEVENT tme = { .cbSize    = sizeof tme,
								.dwFlags   = TME_LEAVE,
								.hwndTrack = hwnd };
		p->tracking_leave   = TrackMouseEvent(&tme) != 0;
		p->touch_entered    = touch;
		/* Nothing was tracked, so this is the pointer arriving. */
		app_pointer_presence(a, true, a->ptr_x, a->ptr_y);
	}
	app_pointer_motion(a, a->ptr_x, a->ptr_y);
	Edge edge;
	deco_pointer_at(a, a->ptr_x, a->ptr_y, &edge);
	app_pointer_from_touch(a, was);
}

/* WM_MOUSEWHEEL and WM_MOUSEHWHEEL: the turn, in WHEEL_DELTA units. One is a
 * detent, so this is already in notches; Win32 counts a vertical turn up and
 * fenestal.h counts it down. At the message's own place, on the screen: over
 * the drag strip and the edges the moves are WM_NC*, which on_motion() never
 * hears, and the last one it heard lies elsewhere. */
static void on_wheel(App *a, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	const double d = (double)GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
	double x = a->ptr_x, y = a->ptr_y;
	super_let_go(a);
	if (!a->pointer_captured) {
		POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
		ScreenToClient(hwnd, &pt);
		const int s120 = want_s120(a);
		x = px_to_ptf(pt.x, s120);
		y = px_to_ptf(pt.y, s120);
	}
	if (msg == WM_MOUSEHWHEEL)
		app_pointer_scroll(a, x, y, d, 0.0);
	else
		app_pointer_scroll(a, x, y, 0.0, -d);
}

/* The six button messages. The window holds the mouse capture while any
 * button is down, which is what brings the release here when the pointer
 * has left the window before it; without it the caller would be left
 * holding the button. */
static void on_button(App *a, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	const bool down =
		msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN;
	const int s120 = want_s120(a);
	super_let_go(a);
	FnlButton b;
	switch (msg) {
	case WM_RBUTTONDOWN:
	case WM_RBUTTONUP: b = FNL_BUTTON_RIGHT; break;
	case WM_MBUTTONDOWN:
	case WM_MBUTTONUP: b = FNL_BUTTON_MIDDLE; break;
	default: b = FNL_BUTTON_LEFT; break;
	}
	/* A finger's press while the pointer is captured is no press, as on
	 * every backend: the way out of a capture is the keyboard's. Its
	 * release goes only for a press that went. */
	const bool touch = mouse_from_touch();
	if (touch && a->pointer_captured &&
		(down || !(a->buttons_down & (1u << (unsigned)b))))
		return;
	/* Before the press, which may hand the contact to win32_drag(). */
	if (b == FNL_BUTTON_LEFT)
		a->backend_state->touch_left = down && touch;
	/* Taken before the press is acted on, as win32_drag() releases it. */
	if (down)
		SetCapture(hwnd);
	/* A press on the bar's drag strip or on an edge never arrives here:
	 * WM_NCHITTEST gave those to Windows, which runs the drag itself. */
	const bool was = a->touch_driving;
	app_pointer_from_touch(a, touch);
	app_pointer_button(a, b, down, px_to_ptf(GET_X_LPARAM(lp), s120),
					   px_to_ptf(GET_Y_LPARAM(lp), s120),
					   (uint32_t)GetMessageTime());
	app_pointer_from_touch(a, was);
	/* An up message's key state is the one after this release. */
	if (!down && !(wp & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)) &&
		GetCapture() == hwnd)
		ReleaseCapture();
}

/* WM_CAPTURECHANGED with a button still down: the capture went to
 * win32_drag()'s move-size loop, which eats the release, or to another
 * window, and no up message will come. Each press posted is released here,
 * where the pointer was last seen, or the caller holds it until that button
 * is next pressed and the titlebar stays armed. */
static void on_capture_lost(App *a)
{
	/* A finger's press is released as a finger's. */
	struct BackendState *p = a->backend_state;
	const bool was         = a->touch_driving;
	app_pointer_from_touch(a, p->touch_left);
	p->touch_left = false;
	for (int b = FNL_BUTTON_LEFT; b <= FNL_BUTTON_RIGHT; b++)
		if (a->buttons_down & (1u << b))
			app_pointer_button(a, (FnlButton)b, false, a->ptr_x, a->ptr_y,
							   (uint32_t)GetMessageTime());
	app_pointer_from_touch(a, was);
}

/* ---- the touchscreen and the pen ------------------------------------------
 *
 * Both arrive as WM_POINTER* (Windows 8 on; the tree wants 10), each
 * pointer's messages to the window it came down in. The mouse is not moved
 * onto them -- no EnableMouseInPointer -- since its own messages are where
 * the raw input and the titlebar's WM_NC* handling were measured.
 *
 * A touch's pointer is Windows' own. Every WM_POINTER* goes on to
 * DefWindowProc, which promotes the primary contact -- the first down when
 * none is -- to mouse messages: WM_LBUTTONDOWN, WM_MOUSEMOVE, WM_LBUTTONUP
 * in the client area, and over the bar's strip and the edges, which the hit
 * test gives Windows, WM_NCLBUTTONDOWN and the system's own move or resize
 * under the finger. That is the first contact as every backend makes it,
 * and the one way to the modal move loop win32_drag() enters for a caller's
 * fnl_begin_move(), which follows the mouse: a pointer made here from the
 * finger would leave that loop following nothing. So only each contact's
 * app_touch() is added here, and the promoted messages are told apart by
 * their signature (mouse_from_touch()) and wrapped in
 * app_pointer_from_touch(), which is what no_touch_pointer acts on. A
 * contact on the strip or an edge is WM_NCPOINTER*, left to Windows: the
 * library's, as app_touch() would have it.
 *
 * A pen's pointer is Windows' promotion too -- the tip the left button, the
 * barrel with the tip the right -- and is the caller's pointer whatever is
 * asked; app_pen() goes beside each of its pointer messages. */

/* POINTER_INFO's stamp, on now_seconds()'s clock where it has one: the
 * performance counter's reading when the input arrived. The message time,
 * in the tick's steps, where not. */
static void pointer_stamp(App *a, const POINTER_INFO *pi)
{
	LARGE_INTEGER f;
	double age = -1.0;
	if (pi->PerformanceCount && QueryPerformanceFrequency(&f) && f.QuadPart)
		age = now_seconds() -
			  (double)pi->PerformanceCount / (double)f.QuadPart;
	else if (pi->dwTime)
		age = (double)(DWORD)(GetTickCount() - pi->dwTime) * 1e-3;
	app_input_age(a, age);
}

/* A pointer's place in window points: Windows gives it in screen pixels. */
static void pointer_place(App *a, HWND hwnd, POINT px, double *x, double *y)
{
	const int s120 = want_s120(a);
	ScreenToClient(hwnd, &px);
	*x = px_to_ptf(px.x, s120);
	*y = px_to_ptf(px.y, s120);
}

static int touch_find(const struct BackendState *p, UINT32 id)
{
	for (int i = 0; i < p->touch_n; i++)
		if (p->touches[i].id == id)
			return i;
	return -1;
}

static void touch_forget(struct BackendState *p, int i)
{
	p->touches[i] = p->touches[--p->touch_n];
}

/* A contact the window will hear no more of, or will no longer follow:
 * cancelled where it was last. A cancel carries no stamp; it counts from
 * now. */
static void touch_cancel(App *a, int i)
{
	struct BackendState *p = a->backend_state;
	const UINT32 id        = p->touches[i].id;
	const double x = p->touches[i].x, y = p->touches[i].y;
	touch_forget(p, i);
	app_input_age(a, -1.0);
	app_touch(a, FNL_EVENT_TOUCH_CANCEL, (int)id, x, y, 1.0f);
}

/* The primary contact's press has handed the window to the system's move or
 * resize loop (win32_drag()): the contact is cancelled to the caller, as a
 * move begun from a content press is on Wayland, and what Windows sends of
 * it after -- its messages still promoted to the loop's mouse -- is no
 * longer followed. */
static void touch_handed_over(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->touch_left)
		return;
	for (int i = 0; i < p->touch_n; i++)
		if (p->touches[i].primary) {
			touch_cancel(a, i);
			return;
		}
}

/* WM_POINTERDOWN, _UPDATE and _UP of a touch. Pressure is 0 to 1024 where
 * the screen says, and 1 for the caller where it does not. */
static void on_touch(App *a, HWND hwnd, UINT msg, UINT32 id)
{
	struct BackendState *p = a->backend_state;
	POINTER_TOUCH_INFO ti;
	if (!GetPointerTouchInfo(id, &ti)) {
		/* No reading to deliver; but an up unread is a contact the window
		 * would hold down for ever: cancelled where it was last. */
		const int i = touch_find(p, id);
		if (msg == WM_POINTERUP && i >= 0)
			touch_cancel(a, i);
		return;
	}
	const POINTER_INFO *pi = &ti.pointerInfo;
	double x, y;
	pointer_place(a, hwnd, pi->ptPixelLocation, &x, &y);
	const float pressure = (ti.touchMask & TOUCH_MASK_PRESSURE)
							   ? (float)ti.pressure / 1024.0f
							   : 1.0f;
	int i = touch_find(p, id);
	if (msg == WM_POINTERDOWN) {
		if (i >= 0 || p->touch_n >= WIN32_TOUCH_MAX)
			return;
		i                     = p->touch_n++;
		p->touches[i].id      = id;
		p->touches[i].x       = x;
		p->touches[i].y       = y;
		p->touches[i].primary = (pi->pointerFlags & POINTER_FLAG_PRIMARY) != 0;
		pointer_stamp(a, pi);
		/* Before the promoted press, which comes after this message has
		 * been to DefWindowProc: whether the contact is the bar's is asked
		 * of the bar as it was before the press changed it, and only of
		 * the contact that is the pointer -- Windows' primary one, whose
		 * press is dropped while the pointer is captured (on_button()). */
		const bool was = a->touch_driving;
		app_pointer_from_touch(a, p->touches[i].primary &&
									  !a->pointer_captured);
		app_touch(a, FNL_EVENT_TOUCH_DOWN, (int)id, x, y, pressure);
		app_pointer_from_touch(a, was);
		return;
	}
	if (i < 0)
		return;
	if (msg == WM_POINTERUPDATE) {
		p->touches[i].x = x;
		p->touches[i].y = y;
		pointer_stamp(a, pi);
		app_touch(a, FNL_EVENT_TOUCH_MOVE, (int)id, x, y, pressure);
		return;
	}
	/* An up flagged cancelled is a contact that went abnormally -- the
	 * device gone with it down, input the system would not take. */
	touch_forget(p, i);
	pointer_stamp(a, pi);
	app_touch(a,
			  (pi->pointerFlags & POINTER_FLAG_CANCELED)
				  ? FNL_EVENT_TOUCH_CANCEL
				  : FNL_EVENT_TOUCH_UP,
			  (int)id, x, y, pressure);
}

/* WM_POINTERCAPTURECHANGED: the window has lost the pointer -- another took
 * it, or the system did. A contact it was following is cancelled. */
static void on_pointer_lost(App *a, UINT32 id)
{
	const int i = touch_find(a->backend_state, id);
	if (i >= 0)
		touch_cancel(a, i);
}

/* WM_POINTERUPDATE, _DOWN, _UP and _LEAVE of a pen: its reading, beside the
 * mouse messages Windows promotes it to. Leaving is the window's range as
 * well as the tablet's: a pen hovering off the window, or over its strip,
 * where Windows sends WM_NCPOINTER* instead, has gone as far as the caller
 * can tell. */
static void on_pen(App *a, HWND hwnd, UINT msg, UINT32 id)
{
	struct BackendState *p = a->backend_state;
	POINTER_PEN_INFO pp;
	const bool read = GetPointerPenInfo(id, &pp) != 0;
	if (msg == WM_POINTERLEAVE || !read ||
		!(pp.pointerInfo.pointerFlags & POINTER_FLAG_INRANGE)) {
		if (!p->pen_in_range)
			return;
		p->pen_in_range = false;
		if (read)
			pointer_stamp(a, &pp.pointerInfo);
		else
			app_input_age(a, -1.0);
		app_pen(a, p->pen_x, p->pen_y, 0.0f, 0.0f, 0.0f, 0);
		return;
	}
	const POINTER_FLAGS f = pp.pointerInfo.pointerFlags;
	double x, y;
	pointer_place(a, hwnd, pp.pointerInfo.ptPixelLocation, &x, &y);
	uint32_t flags = FNL_PEN_IN_RANGE;
	if (f & POINTER_FLAG_INCONTACT)
		flags |= FNL_PEN_TIP;
	/* The barrel button is PEN_FLAG_BARREL, and the pointer's second
	 * button as well; Windows names no second barrel button. */
	if ((pp.penFlags & PEN_FLAG_BARREL) || (f & POINTER_FLAG_SECONDBUTTON))
		flags |= FNL_PEN_BARREL_1;
	/* INVERTED is the other end in range, ERASER that end pressed. */
	if (pp.penFlags & (PEN_FLAG_ERASER | PEN_FLAG_INVERTED))
		flags |= FNL_PEN_ERASER;
	/* 0 to 1024 where the pen says; a tip down on one that does not is
	 * pressed as a finger with no pressure is. */
	float pressure = 0.0f;
	if (flags & FNL_PEN_TIP)
		pressure = (pp.penMask & PEN_MASK_PRESSURE)
					   ? (float)pp.pressure / 1024.0f
					   : 1.0f;
	const float tilt_x =
		(pp.penMask & PEN_MASK_TILT_X) ? (float)pp.tiltX : 0.0f;
	const float tilt_y =
		(pp.penMask & PEN_MASK_TILT_Y) ? (float)pp.tiltY : 0.0f;
	p->pen_in_range = true;
	p->pen_x        = x;
	p->pen_y        = y;
	pointer_stamp(a, &pp.pointerInfo);
	app_pen(a, x, y, pressure, tilt_x, tilt_y, flags);
}

/* Every WM_POINTER* the window answers, by the kind of pointer; a mouse's
 * never comes, nor a touchpad's, which Windows keeps on the mouse. The
 * message goes on to DefWindowProc whatever is done here, for the promotion
 * above. */
static void on_pointer(App *a, HWND hwnd, UINT msg, WPARAM wp)
{
	const UINT32 id = GET_POINTERID_WPARAM(wp);
	POINTER_INPUT_TYPE type;
	if (!GetPointerType(id, &type))
		return;
	if (type == PT_TOUCH && msg != WM_POINTERLEAVE)
		on_touch(a, hwnd, msg, id);
	else if (type == PT_PEN)
		on_pen(a, hwnd, msg, id);
}

/* What Windows' own pen and touch service would add over the window:
 * press-and-hold as a right click, flicks, and the rings and dots of its
 * feedback. A caller that reads touch would see a hold as a held contact
 * and the right click after it as the pointer's own. The property is read
 * by the service as the window is first touched, so it is set as the window
 * is made, and taken off before it goes. Each is a nicety: one refused is
 * Windows' behaviour left in place, and not worth a line. */
#define TABLET_PROPERTY            L"MicrosoftTabletPenServiceProperty"
#define TABLET_NO_PRESS_AND_HOLD   0x00000001u
#define TABLET_NO_FLICKS           0x00010000u

static void touch_quiet(HWND hwnd)
{
	SetPropW(hwnd, TABLET_PROPERTY,
			 (HANDLE)(ULONG_PTR)(TABLET_NO_PRESS_AND_HOLD |
								 TABLET_NO_FLICKS));
	const BOOL off = FALSE;
	for (unsigned t = FEEDBACK_TOUCH_CONTACTVISUALIZATION;
		 t <= FEEDBACK_GESTURE_PRESSANDTAP; t++)
		SetWindowFeedbackSetting(hwnd, (FEEDBACK_TYPE)t, 0, sizeof off, &off);
}

/* ---- the window procedure ------------------------------------------------ */

/* ---- the window frames are presented into, after a move -----------------
 *
 * The window itself until a move to another GPU, and from the first move a
 * child filling its client area, made again at every move: a driver that
 * set the window's pixel format has it for the window's life, and the next
 * GPU's swapchain is then refused (FnlBackendVtbl::present_window_renew).
 * Everything measured on Windows before was measured on the window itself,
 * so a window nobody moves keeps presenting there.
 *
 * The child is the frames' alone: every hit test is passed to the window
 * under it (HTTRANSPARENT), so the pointer, the cursor, the zones and the
 * focus are the window's as they were, and nothing paints it but its erase
 * (present_erase()). */
static const wchar_t FNL_PRESENT_CLASS[] = L"FenestalPresent";

/* The child's erase, until its first present: the last frame the move read
 * back (App::snap), stretched over the client area as a top-down 32-bit
 * DIB -- BGRA, which the snapshot always is, so it is drawn from in place
 * -- and black where there is none. Under App::lock, which the render
 * thread takes to replace the block (app_snapshot_set()). */
static void present_erase(App *a, HWND hwnd, HDC dc)
{
	RECT r;
	if (!GetClientRect(hwnd, &r))
		return;
	bool drawn = false;
	fnl_mutex_lock(&a->lock);
	if (a->snap_valid && a->snap_px) {
		const int w = a->snap_w, h = a->snap_h;
		BITMAPINFO bmi;
		memset(&bmi, 0, sizeof bmi);
		bmi.bmiHeader.biSize        = sizeof bmi.bmiHeader;
		bmi.bmiHeader.biWidth       = w;
		bmi.bmiHeader.biHeight      = -h; /* top row first */
		bmi.bmiHeader.biPlanes      = 1;
		bmi.bmiHeader.biBitCount    = 32;
		bmi.bmiHeader.biCompression = BI_RGB;
		SetStretchBltMode(dc, COLORONCOLOR);
		const int lines =
			StretchDIBits(dc, 0, 0, r.right - r.left, r.bottom - r.top, 0, 0, w,
						  h, a->snap_px, &bmi, DIB_RGB_COLORS, SRCCOPY);
		drawn = lines > 0 && lines != (int)GDI_ERROR;
		/* For a loss during the lift, which lifts again from what the
		 * gap showed (device_recover()). */
		a->snap_shown = a->snap_shown || drawn;
	}
	fnl_mutex_unlock(&a->lock);
	if (!drawn)
		FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
}

static LRESULT CALLBACK present_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg) {
	case WM_NCHITTEST: return HTTRANSPARENT;
	/* The child goes by DestroyWindow() alone, once its swapchain has. Nobody
	 * else asks it to close but a program that means harm. */
	case WM_CLOSE: return 0;
	case WM_ERASEBKGND: {
		/* Until the child's first present (BackendState::present_presented,
		 * win32_flush()): the last frame before the move, or black, so
		 * what shows between the old GPU's last frame and the new one's
		 * first is that frame -- or the colour the veil fades to (DESIGN
		 * *The veil*) -- and not whatever the redirection surface held.
		 * Never after: an erase under a frame would flash. The App is the
		 * parent's, as wnd_proc keeps it. */
		App *a = (App *)GetWindowLongPtrW(GetParent(hwnd), GWLP_USERDATA);
		if (a && a->backend_state &&
			!fnl_atomic_load_bool(&a->backend_state->present_presented))
			present_erase(a, hwnd, (HDC)wp);
		return 1;
	}
	default: return DefWindowProcW(hwnd, msg, wp, lp);
	}
}

/* FNL_WM_PRESENT_RENEW, on the window's thread: the old child gone, its
 * surface already torn down by the renderer, and a new one in its place.
 * A child that will not be made leaves the frames going where they went,
 * with one line. */
static void present_renew(App *a, HWND hwnd)
{
	struct BackendState *p = a->backend_state;
	struct BackendHostState *hs = app_backend_host(a);
	/* The class is the host's, registered once: a second window borrows it
	 * rather than registering it again (a process has one class of a name). */
	if (!p->present_class) {
		if (!hs->present_class) {
			const WNDCLASSEXW pc = {
				.cbSize        = sizeof pc,
				.lpfnWndProc   = present_proc,
				.hInstance     = hs->instance,
				.lpszClassName = FNL_PRESENT_CLASS,
			};
			/* Asked into a structure: with nowhere to answer,
			 * GetClassInfoExW fails for a class that exists. */
			WNDCLASSEXW found = { .cbSize = sizeof found };
			hs->present_class = RegisterClassExW(&pc);
			if (hs->present_class) {
				hs->present_class_ours = true;
			} else if (GetLastError() == ERROR_CLASS_ALREADY_EXISTS &&
					   GetClassInfoExW(hs->instance, FNL_PRESENT_CLASS,
									   &found)) {
				/* Made by an earlier Fenestal in this process: the class
				 * exists and a child is made from it, but it is not this
				 * host's to unregister, so no atom is kept. */
				hs->present_class = 1;
			} else {
				fnl_log(FNL_LOG_WARN,
						"RegisterClassExW for the frames' window "
						"failed (%lu); they go into the window itself",
						GetLastError());
				return;
			}
		}
		p->present_class = hs->present_class;
		/* The window paints nothing over its child -- nor once a
		 * fullscreen made now ends, and puts back the style it saved. */
		SetWindowLongPtrW(hwnd, GWL_STYLE,
						  GetWindowLongPtrW(hwnd, GWL_STYLE) | WS_CLIPCHILDREN);
		p->saved_style |= WS_CLIPCHILDREN;
	}
	RECT c = { 0, 0, 0, 0 };
	GetClientRect(hwnd, &c);
	/* Erased until its first present (present_proc): marked here, on this
	 * thread, before the child exists, and painted below before the render
	 * thread goes on. Marked on the render thread once the message had
	 * returned, the mark could follow the child's first paint, and under
	 * Direct3D 12 on both laptops the child did not erase at all: the
	 * window showed the erase of the move before until the first frame. */
	fnl_atomic_store_bool(&p->present_presented, false);
	p->present_calls_at_renew = a->present_calls;
	HWND made = CreateWindowExW(WS_EX_NOPARENTNOTIFY, FNL_PRESENT_CLASS, L"",
								WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0,
								c.right - c.left, c.bottom - c.top, hwnd, NULL,
								p->instance, NULL);
	if (!made) {
		fnl_log(FNL_LOG_WARN,
				"the frames' window was not made (%lu); they "
				"go where they went",
				GetLastError());
		return;
	}
	/* Painted now, before the old child goes. A child's GDI paint lands in
	 * the window's redirection surface, and the frames never do, so the
	 * surface under the old child holds the erase of the move before; the
	 * desktop shows it from the old swapchain's going to the new child's
	 * first paint, which waits for an idle queue -- one to four composed
	 * frames of a frame a move old, measured on both laptops under Vulkan.
	 * Erased synchronously, the fresh frame is there first. */
	RedrawWindow(made, NULL, NULL,
				 RDW_INVALIDATE | RDW_ERASE | RDW_ERASENOW | RDW_UPDATENOW);
	if (p->present)
		DestroyWindow(p->present);
	p->present = made;
}

/* FNL_WM_PRESENT_HOLD, on the window's thread: the gap's picture into the
 * window the frames go into, its swapchain still up -- the child's, or the
 * window's own before the first move. GDI lands in the redirection
 * surface, which the desktop shows once the swapchain has gone and until
 * the next frames' window is painted (present_renew()); left alone, that
 * is the erase of the move before, or of none: an old frame, or whatever
 * GDI last put there. What is painted is the frame read back, which is the
 * frame on screen, or black, which is the veil's: either way nothing is
 * seen to change while the swapchain is up. */
static void present_hold(App *a, HWND hwnd)
{
	struct BackendState *p = a->backend_state;
	HWND w                 = p->present ? p->present : hwnd;
	HDC dc                 = GetDC(w);
	if (!dc)
		return;
	present_erase(a, w, dc);
	ReleaseDC(w, dc);
}

/* ---- asked of the window's thread, with a bound ---------------------------
 *
 * Sent and not posted, so that each returns with the work done, and with a
 * bound, so that a window thread joining the render thread at shutdown
 * cannot hold it for ever -- a wait on the window's thread dispatches sent
 * messages (size_await()), a join does not. A send that times out leaves
 * its message queued, to be done when the window's thread comes to it,
 * after the render thread has gone on: a renew then would destroy the
 * child the swapchain built since is on, and a hold would paint under it.
 * So each ask is a ticket, taken under App::lock by whichever thread comes
 * to it first: the window's thread acts on the ticket outstanding alone,
 * and the render thread, timed out, gives the ticket up. Where the
 * window's thread has it in hand the render thread waits for it to finish,
 * without a bound: the window's thread is then running it, so it is not
 * the thread joining, and nothing it does waits on the render thread. An
 * ask given up and not yet come to says the window's thread is not
 * answering, and the next is not sent to wait out the bound again. */
#define PRESENT_ASK_MS 2000

enum { ASK_NONE, ASK_SENT, ASK_TAKEN, ASK_DONE, ASK_DROPPED };

/* [render] True where the window's thread did what was asked. */
static bool ask_send(App *a, UINT msg)
{
	struct BackendState *p = a->backend_state;
	fnl_mutex_lock(&a->lock);
	if (p->ask_state == ASK_DROPPED) {
		fnl_mutex_unlock(&a->lock);
		return false;
	}
	const uint32_t ticket = ++p->ask_ticket;
	p->ask_state          = ASK_SENT;
	p->ask_msg            = msg;
	fnl_mutex_unlock(&a->lock);
	DWORD_PTR r;
	if (SendMessageTimeoutW(p->hwnd, msg, (WPARAM)ticket, 0, SMTO_NORMAL,
							PRESENT_ASK_MS, &r)) {
		fnl_mutex_lock(&a->lock);
		const bool done = p->ask_state == ASK_DONE;
		fnl_mutex_unlock(&a->lock);
		return done;
	}
	bool said = false;
	for (;;) {
		fnl_mutex_lock(&a->lock);
		const int state = p->ask_state;
		if (state == ASK_SENT)
			p->ask_state = ASK_DROPPED;
		fnl_mutex_unlock(&a->lock);
		if (state != ASK_TAKEN)
			return state == ASK_DONE;
		if (!said)
			fnl_log(FNL_LOG_INFO, "the window's thread is slow with the "
								  "frames' window; waited for");
		said = true;
		fnl_sleep_seconds(0.001);
	}
}

/* [window] Whether the ask `msg` and `wp` name is the one outstanding, and
 * taken if so; ask_done() once it is done. One given up on, come to now, says
 * the window's thread answers again. The message as well as the ticket: any
 * program can send either of the two, and one answered by the other's work
 * would take away a child whose swapchain is still up. */
static bool ask_take(App *a, UINT msg, WPARAM wp)
{
	struct BackendState *p = a->backend_state;
	fnl_mutex_lock(&a->lock);
	const bool now  = (uint32_t)wp == p->ask_ticket && msg == p->ask_msg;
	const bool mine = now && p->ask_state == ASK_SENT;
	if (mine)
		p->ask_state = ASK_TAKEN;
	else if (now && p->ask_state == ASK_DROPPED)
		p->ask_state = ASK_NONE;
	fnl_mutex_unlock(&a->lock);
	return mine;
}

/* [window] The ask `wp` names, done: no later ask is marked by it, though
 * none can be outstanding while one is taken (ask_send()). */
static void ask_done(App *a, WPARAM wp)
{
	struct BackendState *p = a->backend_state;
	fnl_mutex_lock(&a->lock);
	if ((uint32_t)wp == p->ask_ticket && p->ask_state == ASK_TAKEN)
		p->ask_state = ASK_DONE;
	fnl_mutex_unlock(&a->lock);
}

/* The seam's entries, on the render thread. */
static void win32_present_window_renew(App *a)
{
	if (!ask_send(a, FNL_WM_PRESENT_RENEW))
		fnl_log(FNL_LOG_WARN,
				"the window's thread did not make the frames' "
				"window in %d ms; they go where they went",
				PRESENT_ASK_MS);
}

static void win32_present_window_hold(App *a)
{
	if (!ask_send(a, FNL_WM_PRESENT_HOLD))
		fnl_log(FNL_LOG_WARN,
				"the window's thread did not paint the gap in "
				"%d ms; it shows what was there",
				PRESENT_ASK_MS);
}

/* An input message's age, for fnl_input_latency_ms(). GetMessageTime() is
 * on GetTickCount()'s clock, so the two's difference in 32 bits is the age,
 * in that clock's steps -- about 16 ms, which a mean over many inputs
 * reads through, since the two readings fall anywhere in their steps.
 * Where the raw input thread runs, the report the message stands for gives
 * it to a fraction of a millisecond instead (win32_rawin.c), and the tick's
 * age is what picks that report out. */
static bool is_input_msg(UINT msg)
{
	return (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) ||
		   (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg == WM_INPUT;
}

/* The raw transition a button or wheel message is, by the button the
 * device reported: Windows swaps the messages, and not the reports, for a
 * left-handed mouse. 0 for any other message. */
static unsigned raw_flag(UINT msg)
{
	const bool swap = GetSystemMetrics(SM_SWAPBUTTON) != 0;
	switch (msg) {
	case WM_LBUTTONDOWN:
		return swap ? RI_MOUSE_RIGHT_BUTTON_DOWN : RI_MOUSE_LEFT_BUTTON_DOWN;
	case WM_LBUTTONUP:
		return swap ? RI_MOUSE_RIGHT_BUTTON_UP : RI_MOUSE_LEFT_BUTTON_UP;
	case WM_RBUTTONDOWN:
		return swap ? RI_MOUSE_LEFT_BUTTON_DOWN : RI_MOUSE_RIGHT_BUTTON_DOWN;
	case WM_RBUTTONUP:
		return swap ? RI_MOUSE_LEFT_BUTTON_UP : RI_MOUSE_RIGHT_BUTTON_UP;
	case WM_MBUTTONDOWN: return RI_MOUSE_MIDDLE_BUTTON_DOWN;
	case WM_MBUTTONUP: return RI_MOUSE_MIDDLE_BUTTON_UP;
	case WM_MOUSEWHEEL: return RI_MOUSE_WHEEL;
	case WM_MOUSEHWHEEL: return RI_MOUSE_HWHEEL;
	default: return 0;
	}
}

static void input_stamp(App *a, UINT msg, LPARAM lp)
{
	struct RawIn *r = raw_thread(a);
	const double tick_age =
		(double)(DWORD)(GetTickCount() - (DWORD)GetMessageTime()) * 1e-3;
	if (r) {
		if (a->pointer_captured)
			raw_forwarded(a);
		double age = -1.0;
		switch (msg) {
		case WM_KEYDOWN:
		case WM_SYSKEYDOWN:
		case WM_KEYUP:
		case WM_SYSKEYUP:
			age = rawin_key(r, (unsigned)(lp >> 16) & 0xffu,
							(lp >> 24) & 1,
							msg == WM_KEYUP || msg == WM_SYSKEYUP, tick_age);
			break;
		case WM_MOUSEMOVE:
			if (a->pointer_captured) {
				rawin_moves_spend(r);
			} else {
				double sum, oldest;
				uint32_t n;
				if (rawin_moves(r, tick_age, &sum, &oldest, &n)) {
					app_input_ages(a, sum, oldest, n);
					return;
				}
			}
			break;
		default:
			if (raw_flag(msg))
				age = rawin_button(r, raw_flag(msg), tick_age);
			break;
		}
		if (age >= 0.0) {
			app_input_age(a, age);
			return;
		}
	}
	app_input_age(a, tick_age);
}

static void iconic_settle(App *a);

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	/* WM_NCCREATE is the first message that carries the App, as
	 * lpCreateParams. Installed here rather than from CreateWindowExW's
	 * return value because WM_NCCALCSIZE, which decides whether this window
	 * has a frame at all, is delivered during creation. */
	if (msg == WM_NCCREATE)
		SetWindowLongPtrW(hwnd, GWLP_USERDATA,
						  (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams);

	App *a = (App *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
	if (!a)
		return DefWindowProcW(hwnd, msg, wp, lp);
	if (is_input_msg(msg))
		input_stamp(a, msg, lp);

	switch (msg) {
	/* What app_wakeup() posts, answered by doing the *loop's* work.
	 * DefWindowProc runs an inner message loop for a titlebar drag or a
	 * border resize, so fnl_run() does not come round to spend App::req until
	 * the button comes up -- and a *posted* message is dispatched by that
	 * inner loop. Re-entrant and safe for it: app_drain_requests() clears the
	 * block under the lock before spending any of it. fnl_quit() is not
	 * reached this way and lands on release; see DESIGN *Win32*. */
	case FNL_WM_WAKEUP:
		/* The host's wake (win32_wakeup()), whichever window it came to. */
		for (App *w = a->host->windows; w; w = w->next)
			if (w->backend_state) {
				iconic_settle(w);
				app_drain_requests(w);
			}
		return 0;

	case FNL_WM_PRESENT_RENEW:
		if (ask_take(a, msg, wp)) {
			present_renew(a, hwnd);
			ask_done(a, wp);
		}
		return 0;

	case FNL_WM_PRESENT_HOLD:
		if (ask_take(a, msg, wp)) {
			present_hold(a, hwnd);
			ask_done(a, wp);
		}
		return 0;

	case FNL_WM_RAW:
		if (raw_thread(a))
			raw_forwarded(a);
		return 0;

	case FNL_WM_CLIP: clip_answer(a, false); return 0;

	/* Not while minimized, or the taskbar could not put the window down. */
	case WM_WINDOWPOSCHANGING:
		if (!a->is_fullscreen || IsIconic(hwnd))
			break;
		on_pos_changing(a, (WINDOWPOS *)lp);
		return 0;

	/* The system frame, removed: returning the proposed rectangle unchanged
	 * says all of the window is client area. The style keeps WS_CAPTION and
	 * WS_THICKFRAME (see win32_open), so it is the frame's drawing that goes
	 * and not its behaviour.
	 *
	 * The one exception is a maximized window on Windows, whose rectangle
	 * overhangs the work area: see max_client_rect().
	 *
	 * Both spellings of the message are answered here -- wParam FALSE carries
	 * a RECT and TRUE an NCCALCSIZE_PARAMS whose first member is that RECT. */
	case WM_NCCALCSIZE:
		if (!deco_client(a->is_fullscreen))
			break; /* fullscreen: the default holds */
		max_client_rect(a->host->backend_host, hwnd, (RECT *)lp);
		return 0; /* what is left is all client area */

	/* How large to be maximized, and only that: the floor is applied after a
	 * resize and is not this message's. See window_max_rect(). */
	case WM_GETMINMAXINFO:
		if (!deco_client(a->is_fullscreen))
			break; /* no bar to protect; the defaults hold */
		window_max_rect(hwnd, (MINMAXINFO *)lp);
		return 0;

	case WM_NCHITTEST:
		if (!deco_client(a->is_fullscreen))
			break; /* no zones of ours; HTCLIENT throughout */
		return hit_test(a, hwnd, lp);

	/* Sent on every pointer move with the hit-test answer in the low word.
	 * Anything but HTCLIENT is left to DefWindowProc, which draws the sizing
	 * arrows over the edges WM_NCHITTEST named -- except a caller's own
	 * bar, whose drag strip wears the caller's shape on every backend
	 * (deco_cursor_is_callers()). */
	case WM_SETCURSOR:
		if (LOWORD(lp) != HTCLIENT &&
			!(LOWORD(lp) == HTCAPTION && a->deco_custom))
			break;
		cursor_apply(a, hwnd);
		return TRUE;

	/* A leave is a finger's where the enter was. */
	case WM_MOUSELEAVE: {
		struct BackendState *p = a->backend_state;
		const bool was         = a->touch_driving;
		p->tracking_leave      = false;
		app_pointer_from_touch(a, p->touch_entered);
		p->touch_entered = false;
		app_pointer_presence(a, false, a->ptr_x, a->ptr_y);
		app_pointer_from_touch(a, was);
		return 0;
	}

	case WM_TIMER:
		if (wp == FLOOR_TIMER_ID) {
			enforce_size_floor(a, hwnd);
			return 0;
		}
		if (wp == CLIP_TIMER_ID) {
			/* Not one the last paste's timer left in the queue, which
			 * KillTimer() does not take out, nor another program's. */
			clip_answer(a, now_seconds() - a->backend_state->clip_at >
							   0.9e-3 * CLIP_PATIENCE_MS);
			return 0;
		}
		break;

	case WM_SIZE: on_size(a, hwnd); return 0;

	case WM_MOVE: on_move(a, hwnd); return 0;

	/* The monitor changed mode, or one was plugged in: same handle, different
	 * numbers, so the re-read is forced. A fullscreen window is held at the
	 * monitor's rectangle, which the change just moved: the rectangle is
	 * taken again before the hold re-imposes it. */
	case WM_DISPLAYCHANGE:
		if (a->is_fullscreen) {
			MONITORINFO mi = { .cbSize = sizeof mi };
			if (GetMonitorInfoW(
					MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST),
					&mi)) {
				a->backend_state->fs_rect = mi.rcMonitor;
				hold_fullscreen(a, hwnd);
			}
		}
		publish_output(a, true);
		/* HDR switched in the settings can come as this message too
		 * (Microsoft's D3D12HDR sample looks again on it), and is none of
		 * what was just published: the renderer looks for it as it draws, so
		 * a window at rest owes a frame. */
		fnl_invalidate(a);
		/* A change of mode gives the pointer the whole desktop back. */
		capture_follow(a, hwnd);
		return 0;

	/* Back from a sleep. AUTOMATIC and not RESUMESUSPEND: the second comes
	 * only once a hand has been on the machine, and a timer's wake has
	 * none. */
	case WM_POWERBROADCAST:
		if (wp == PBT_APMRESUMEAUTOMATIC)
			app_resumed(a);
		return TRUE;

	/* And so is a work area that moved under the same handle -- a taskbar
	 * resized or sent to another edge. The message is still DefWindowProc's. */
	case WM_SETTINGCHANGE:
		if (wp == SPI_SETWORKAREA)
			publish_output(a, true);
		break;

	case WM_DPICHANGED: on_dpi_changed(a, hwnd, wp, lp); return 0;

	case WM_SETFOCUS: on_focus(a, true); return 0;

	case WM_KILLFOCUS: on_focus(a, false); return 0;

	/* Answered, so WM_SYSKEYDOWN is swallowed as well. F10 is a system key on
	 * Windows -- it activates the menu bar -- and left to DefWindowProc the
	 * window loses focus to a menu that is not there. Alt+F4 alone goes on
	 * to DefWindowProc, which turns it into SC_CLOSE and so WM_CLOSE. */
	case WM_KEYDOWN:
	case WM_SYSKEYDOWN:
		/* A key the input method took: it composes with it, and it is
		 * not a key press as well -- the Enter that commits a
		 * composition is not the caller's Enter. */
		if (wp == VK_PROCESSKEY)
			return 0;
		on_key_down(a, lp);
		if (msg == WM_SYSKEYDOWN && wp == VK_F4)
			break;
		return 0;

	case WM_KEYUP:
	case WM_SYSKEYUP: on_key_up(a, lp); return 0;

	case WM_CHAR: on_char(a, wp); return 0;

	/* The thread has the new layout by now. DefWindowProc's as well. */
	case WM_INPUTLANGCHANGE: key_labels_update(a->host); break;

	/* Alt and a letter is a menu's mnemonic, and with no menu to take it
	 * DefWindowProc beeps. Alt+Space still opens the system menu.
	 *
	 * The move, the size and the menu are each a message loop that runs
	 * until it is over, and a key let go meanwhile is one no message says so
	 * of: SDL found the loop to keep the release. */
	case WM_SYSCOMMAND: {
		const WPARAM what = wp & 0xfff0;
		if (what == SC_KEYMENU && lp != ' ')
			return 0;
		if (what != SC_MOVE && what != SC_SIZE && what != SC_KEYMENU &&
			what != SC_MOUSEMENU)
			break;
		const LRESULT r = DefWindowProcW(hwnd, msg, wp, lp);
		a->backend_state->shift_hidden = 0;
		release_lost_keys(a);
		return r;
	}

	/* The input method's composition is the caller's to draw (above
	 * on_composition()), so the system is told to show none of it. */
	case WM_IME_SETCONTEXT:
		if (imm_load())
			lp &= ~(LPARAM)ISC_SHOWUICOMPOSITIONWINDOW;
		break;

	/* Placed again as each composition starts, as well as when the caret
	 * moves: what the context held from before is not relied on. */
	case WM_IME_STARTCOMPOSITION:
		if (!imm_load())
			break;
		a->backend_state->ime_composing = true;
		imm_place(a, hwnd);
		return 0;

	case WM_IME_COMPOSITION:
		if (on_composition(a, hwnd, lp))
			return 0;
		break;

	case WM_IME_ENDCOMPOSITION:
		a->backend_state->ime_composing = false;
		app_compose_set(a, NULL);
		if (imm_load())
			return 0;
		break;

	case WM_INPUT: on_raw_input(a, lp); break;

	case WM_MOUSEMOVE: on_motion(a, hwnd, lp); return 0;

	case WM_MOUSEWHEEL:
	case WM_MOUSEHWHEEL: on_wheel(a, hwnd, msg, wp, lp); return 0;

	case WM_LBUTTONDOWN:
	case WM_LBUTTONUP:
	case WM_RBUTTONDOWN:
	case WM_RBUTTONUP:
	case WM_MBUTTONDOWN:
	case WM_MBUTTONUP: on_button(a, hwnd, msg, wp, lp); return 0;

	/* lParam is the window taking the capture: this one again is no loss.
	 * on_button()'s own release, to none, finds nothing owed. */
	case WM_CAPTURECHANGED:
		if ((HWND)lp != hwnd)
			on_capture_lost(a);
		return 0;

	/* A touch's or a pen's, by way of DefWindowProc, which promotes it to
	 * the mouse (*the touchscreen and the pen*). */
	case WM_POINTERDOWN:
	case WM_POINTERUPDATE:
	case WM_POINTERUP:
	case WM_POINTERLEAVE: on_pointer(a, hwnd, msg, wp); break;

	/* Over the strip or an edge, which are in the window and not the
	 * caller's: a pen there has left what the caller has of it. */
	case WM_NCPOINTERDOWN:
	case WM_NCPOINTERUPDATE:
		on_pointer(a, hwnd, WM_POINTERLEAVE, wp);
		break;

	case WM_POINTERCAPTURECHANGED:
		on_pointer_lost(a, GET_POINTERID_WPARAM(wp));
		break;

	/* Under confirm_close the program puts a question in its window, and one
	 * closed from the taskbar while it is minimized draws nothing to put it
	 * in: brought back first, which the user has as good as asked for. */
	case WM_CLOSE:
		if (a->confirm_close && IsIconic(hwnd))
			ShowWindow(hwnd, SW_RESTORE);
		app_close_requested(a);
		return 0;

	/* The session ending, which nobody may refuse by now. Each window hears
	 * its own; Windows ends the process some time after the last returns,
	 * so the caller's teardown has what time there is (DESIGN *Win32*). */
	case WM_ENDSESSION:
		if (wp)
			app_close_forced(a);
		return 0;

	case WM_DESTROY:
		if (!a->backend_state->closing)
			fnl_atomic_store_bool(&a->should_close, true);
		return 0;

	default: break;
	}
	return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---- the backend seam -----------------------------------------------------
 *
 * FnlBackendVtbl says what an entry may assume: all but close() and wakeup()
 * run with a->backend_state and its window in place, and do not test for
 * them. */

static const wchar_t FNL_WNDCLASS[] = L"FenestalWindow";

/* The host's half: the process module, the per-monitor awareness, the window
 * class every window is made from, and the raw-input thread. The message
 * queue is the pump's thread's already, so nothing opens. */
/* The program's icon, at both of the sizes a class carries. */
typedef struct {
	HICON icon, icon_sm; /* not `small`: rpcndr.h defines it as char */
} ProgramIcon;

/* The executable's first icon group, which is the one Explorer shows for
 * the file: the window then has the program's icon in the taskbar and in
 * Alt+Tab, from whatever resource script built it, with nothing to name.
 * The name is valid only inside the enumeration, so the loads are here.
 * LR_SHARED: the system's to free, as the default it stands in for is. */
static BOOL CALLBACK program_icon_found(HMODULE mod, LPCWSTR type,
										LPWSTR name, LONG_PTR lp)
{
	(void)type;
	ProgramIcon *pi = (ProgramIcon *)lp;
	pi->icon    = (HICON)LoadImageW(mod, name, IMAGE_ICON,
								    GetSystemMetrics(SM_CXICON),
								    GetSystemMetrics(SM_CYICON), LR_SHARED);
	pi->icon_sm = (HICON)LoadImageW(mod, name, IMAGE_ICON,
								    GetSystemMetrics(SM_CXSMICON),
								    GetSystemMetrics(SM_CYSMICON), LR_SHARED);
	return FALSE;
}

static FnlResult win32_host_open(App *a)
{
	struct BackendHostState *hs = calloc(1, sizeof *hs);
	if (!hs)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"out of memory for the Win32 host state");
	a->host->backend_host = hs;
	hs->instance           = GetModuleHandleW(NULL);
	hs->pump_thread        = GetCurrentThreadId();

	/* Per-monitor v2: the client area is in physical pixels and WM_DPICHANGED
	 * arrives with a rectangle to adopt. Failure is not fatal -- the process
	 * may already have had awareness set by a manifest. */
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

	/* The program's identity to the shell -- its taskbar group and its
	 * jump list -- where the caller named one (FnlInitDesc::app_id).
	 * shell32 is the system's, but its entry is reached at run time as the
	 * rest of what is not the link line's is, so the Windows link line stays
	 * user32, gdi32 and the three. Failure is a line and not an error: the
	 * ID has rules (no spaces, 128 characters) the shell enforces. */
	if (a->host->app_id_given) {
		static const char *const shell[] = { "shell32.dll", NULL };
		typedef HRESULT(WINAPI * SetAppId)(PCWSTR);
		char why[96];
		void *lib = fnl_lib_open_system(shell, why, sizeof why);
		SetAppId set = lib ? (SetAppId)fnl_lib_sym(
								 lib,
								 "SetCurrentProcessExplicitAppUserModelID")
						   : NULL;
		wchar_t wid[APP_IDENT_MAX];
		if (set && MultiByteToWideChar(CP_UTF8, 0, a->host->app_id, -1, wid,
									   APP_IDENT_MAX) > 0 &&
			FAILED(set(wid)))
			fnl_log(FNL_LOG_WARN,
					"the shell refused \"%s\" as the application's ID",
					a->host->app_id);
	}

	/* The class's own cursor is the caller's default, as the window's table
	 * would load it; the host registers the class before any window has one. */
	HCURSOR def = LoadCursorW(
		NULL, MAKEINTRESOURCEW(CALLER_CURSORS[FNL_CURSOR_DEFAULT]));
	/* A program with no icon of its own stops the enumeration with
	 * ERROR_RESOURCE_TYPE_NOT_FOUND and keeps the system's default. */
	ProgramIcon icon = { 0 };
	EnumResourceNamesW(hs->instance, (LPCWSTR)RT_GROUP_ICON,
					   program_icon_found, (LONG_PTR)&icon);
	WNDCLASSEXW wc = {
		.cbSize        = sizeof wc,
		.lpfnWndProc   = wnd_proc,
		.hInstance     = hs->instance,
		.hIcon         = icon.icon,
		.hCursor       = def,
		.lpszClassName = FNL_WNDCLASS,
		.hIconSm       = icon.icon_sm,
	};
	hs->wndclass = RegisterClassExW(&wc);
	/* RegisterClassExW returns no atom for a name that already exists -- a
	 * second host in the process, a class a previous Fenestal left -- and
	 * says so with ERROR_CLASS_ALREADY_EXISTS. That class is what a window
	 * is made from either way (CreateWindowExW names it, not its atom); what
	 * this host may not do is unregister one that is not its. */
	if (hs->wndclass) {
		hs->wndclass_ours = true;
	} else if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
		const FnlResult rc =
			fnl_fail(FNL_ERR_NO_DISPLAY, "RegisterClassExW failed (%lu)",
					 GetLastError());
		free(hs);
		a->host->backend_host = NULL;
		return rc;
	}
	return FNL_OK;
}

/* The host's close: the class and the raw thread, once no window is left on
 * it. The host goes when its last window does, so this runs while an App is
 * still valid to reach the host state through. Only the classes this host
 * registered are unregistered. */
static void win32_host_close(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (!hs)
		return;
	if (hs->rawin) {
		rawin_stop(hs->rawin);
		hs->rawin = NULL;
	}
	/* Each window gave the process's raw mouse back as it closed; one left
	 * here would outlive the window it points at. */
	raw_give(a);
	if (hs->wndclass_ours)
		UnregisterClassW(FNL_WNDCLASS, hs->instance);
	if (hs->present_class_ours)
		UnregisterClassW(FNL_PRESENT_CLASS, hs->instance);
	free(hs);
	a->host->backend_host = NULL;
}

static void win32_close(App *a);

static FnlResult win32_open(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	FnlResult rc                  = FNL_OK;
	a->backend_state = calloc(1, sizeof *a->backend_state);
	if (!a->backend_state)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"out of memory for the Win32 backend state");
	struct BackendState *p = a->backend_state;

	fnl_mutex_init(&p->ack_lock);
	/* The module is the host's; a window borrows it. */
	p->instance = hs->instance;
	key_labels_update(a->host);

	/* Before the window, whose creation is already a size. Without one a
	 * size is simply not waited for. */
	p->size_event = CreateEventW(NULL, FALSE, FALSE, NULL);
	/* The class is the host's to have made, or to have found already made;
	 * what this refuses is a host with none at all, which host_open() does
	 * not leave behind. */
	WNDCLASSEXW found = { .cbSize = sizeof found };
	if (!hs->wndclass_ours &&
		!GetClassInfoExW(hs->instance, FNL_WNDCLASS, &found)) {
		rc = fnl_fail(FNL_ERR_NO_DISPLAY, "no window class to make a window "
										 "from");
		goto fail;
	}
	/* WS_OVERLAPPEDWINDOW, and not WS_POPUP with WS_THICKFRAME: a popup is
	 * not an ordinary top-level window and loses the taskbar button, the
	 * minimize and maximize animations, alt-tab and snap. The caption this
	 * style brings is removed by WM_NCCALCSIZE rather than by the style, so
	 * the frame's *drawing* goes and its behaviour stays. Fullscreen takes
	 * the style off for as long as it lasts. */
	const DWORD style = WS_OVERLAPPEDWINDOW;

	/* The size asked for is the *presentable area*, so the titlebar this
	 * library draws is added on top of it; deco_default_window_pt() has both
	 * the caller's size and the default.
	 *
	 * No AdjustWindowRectEx anywhere in this file. No style this window wears
	 * carries a frame outside the client area, so the window rectangle and
	 * the client rectangle are one and adjusting would open the window a
	 * frame too large. A style that regains a real frame has to bring the
	 * adjustment back with it.
	 *
	 * Created at 100%, where a point is a pixel: the density is not knowable
	 * until there is a window to ask. Asked again below at the window's own,
	 * before it is shown: the caller's size is points, the default pixels. */
	int w_pt, h_pt;
	deco_default_window_pt(a, 120, &w_pt, &h_pt);

	/* UTF-8 in, UTF-16 out. A title that will not convert leaves the buffer
	 * empty, a window with no caption rather than a mojibake one; the bar
	 * this library draws shows the UTF-8 original regardless. */
	wchar_t wtitle[TITLE_MAX] = { 0 };
	MultiByteToWideChar(CP_UTF8, 0, a->title, -1, wtitle,
						(int)(sizeof wtitle / sizeof wtitle[0]));

	/* The App goes in as lpCreateParams, so WM_NCCREATE can install it before
	 * the frame is decided -- see the top of wnd_proc. A position the caller
	 * asked for (fnl_window_create()'s x_pt/y_pt) is honoured; CW_USEDEFAULT
	 * leaves it where Windows would put it. */
	const int ws120 = want_s120(a);
	/* `positioned` and not a non-zero figure: an explicit zero is a
	 * position -- as X11 and Cocoa take it -- and not CW_USEDEFAULT. */
	const bool placed = a->init_positioned;
	const int cx = placed ? scale_pt(a->init_x_pt, ws120) : CW_USEDEFAULT;
	const int cy = placed ? scale_pt(a->init_y_pt, ws120) : CW_USEDEFAULT;
	p->hwnd =
		CreateWindowExW(0, FNL_WNDCLASS, wtitle, style, cx, cy, w_pt, h_pt,
						NULL, NULL, p->instance, a);
	if (!p->hwnd) {
		rc = fnl_fail(FNL_ERR_NO_DISPLAY, "CreateWindowExW failed (%lu)",
					  GetLastError());
		goto fail;
	}

	if (!fnl_atomic_load_ptr(&hs->wake_hwnd))
		fnl_atomic_store_ptr(&hs->wake_hwnd, p->hwnd);
	/* The input method as text entry stands at the open (imm_associate()). */
	imm_associate(a, p->hwnd);
	/* Before the window is shown, and so before its first touch. */
	touch_quiet(p->hwnd);

	p->dpi = GetDpiForWindow(p->hwnd);
	if (!p->dpi)
		p->dpi = DPI_BASE;
	/* The raw thread is the host's -- one for the process, started with the
	 * first window and serving every window's capture -- so a window borrows
	 * it. */
	if (FNL_FAULT("win32-no-raw-thread"))
		fnl_log(FNL_LOG_WARN, "no raw input thread (FNL_FAULT); input "
							  "latency is read in the tick's steps");
	else if (!hs->rawin)
		hs->rawin = rawin_start(p->instance, p->hwnd);

	/* The size again, at the density the window landed on: WM_DPICHANGED is
	 * sent when the DPI *changes* and never at creation. At the *resolved*
	 * scale, so the caller's override reaches the size the window opens at --
	 * which is why the test is the scale and not the DPI. Before ShowWindow,
	 * so it is one window at one size. */
	int open_s120 = resolve_scale120(a, p->dpi);

	/* And fitted to the room there is. Nothing on Windows declines a size:
	 * a window asked for larger than the screen opens larger than the
	 * screen, its far edges where no pointer reaches -- 1280x720 points at
	 * 150% on a 1920x1080 panel, which is all of it before the taskbar.
	 * So the answer a window manager would have given is given here: the
	 * work area's size at most, the floor's at least, and moved back inside
	 * if where it was put now overhangs. Only the opening size; a size
	 * asked for afterwards is the caller's to have filtered. */
	RECT at = { 0, 0, 0, 0 };
	GetWindowRect(p->hwnd, &at);
	/* Created at 100%, where a point was a pixel (above), so the position the
	 * caller asked for landed as so many pixels; at the density the window is
	 * on it is scale_pt() of those points, the same open_s120 the size uses.
	 * Converted before the fit, so one that now overhangs is brought back in
	 * by the same clamp. */
	const POINT want = {
		placed ? scale_pt(a->init_x_pt, open_s120) : at.left,
		placed ? scale_pt(a->init_y_pt, open_s120) : at.top,
	};
	/* That place can be on another monitor than the one the window was
	 * created on, at another density: the size and the fit once more at
	 * that one's, the place kept. */
	for (int turn = 0; turn < 2; turn++) {
		deco_default_window_pt(a, open_s120, &w_pt, &h_pt);
		int w_px = scale_pt(w_pt, open_s120);
		int h_px = scale_pt(h_pt, open_s120);
		int x = want.x, y = want.y;
		MONITORINFO mi = { .cbSize = sizeof mi };
		if (GetMonitorInfoW(
				placed ? MonitorFromPoint(want, MONITOR_DEFAULTTONEAREST)
					   : MonitorFromWindow(p->hwnd, MONITOR_DEFAULTTONEAREST),
				&mi)) {
			const RECT work = monitor_work(&mi);
			int min_w, min_h;
			deco_min_window(a, false, &min_w, &min_h);
			min_w = scale_pt(min_w, open_s120);
			min_h = scale_pt(min_h, open_s120);
			if (w_px > work.right - work.left)
				w_px = work.right - work.left;
			if (h_px > work.bottom - work.top)
				h_px = work.bottom - work.top;
			if (w_px < min_w)
				w_px = min_w;
			if (h_px < min_h)
				h_px = min_h;
			if (x + w_px > work.right)
				x = work.right - w_px;
			if (y + h_px > work.bottom)
				y = work.bottom - h_px;
			if (x < work.left)
				x = work.left;
			if (y < work.top)
				y = work.top;
		}
		if (x != at.left || y != at.top || w_px != at.right - at.left ||
			h_px != at.bottom - at.top)
			SetWindowPos(p->hwnd, NULL, x, y, w_px, h_px,
						 SWP_NOZORDER | SWP_NOACTIVATE);
		const UINT dpi = GetDpiForWindow(p->hwnd);
		if (dpi)
			p->dpi = dpi;
		const int s120 = resolve_scale120(a, p->dpi);
		if (s120 == open_s120)
			break;
		open_s120 = s120;
		GetWindowRect(p->hwnd, &at);
	}

	ShowWindow(p->hwnd, SW_SHOWNORMAL);
	/* Bring it to the foreground: ShowWindow activates a window the process
	 * was allowed to foreground, and a launch from the background may not
	 * have been. The foreground lock can still refuse; there is no retry
	 * that helps. */
	SetForegroundWindow(p->hwnd);

	/* A cursor of the process's own needs nothing the system might lack;
	 * one Windows will not make is that image's answer (image_cursor()). */
	fnl_atomic_store_bool(&a->cursor_image_ok, true);

	/* Prime the size: nothing has asked for a frame yet, and the render
	 * thread must not start against a zero. */
	publish_size(a);

	return FNL_OK;

fail:
	/* The window's own state, and nothing the host owns: win32_close() tears
	 * down a window's backend state, and the host's class and raw thread are
	 * left for the windows already on it. */
	win32_close(a);
	return rc;
}

static void win32_close(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p)
		return;

	/* This window wants nothing of the process's raw mouse any more: while
	 * it does, raw_wanted() counts it whether or not the registry has it,
	 * and the registration must leave before the window it points at is
	 * destroyed. */
	const bool was = a->pointer_captured;
	win32_release(a);
	/* A release follows the registration itself; only one that was not
	 * captured leaves it to be followed here. */
	if (!was)
		raw_follow(a);
	struct RawIn *r = raw_thread(a);
	if (r && a->frame_times) {
		uint32_t matched, missed;
		rawin_tally(r, &matched, &missed);
		fnl_log(FNL_LOG_INFO,
				"raw input: %u inputs matched to their "
				"reports, %u messages left to the tick",
				matched, missed);
	}
	/* The raw thread, the window classes and the module are the host's; they
	 * go in win32_host_close(), once the last window has. A window drops only
	 * its own handle on them. */
	if (p->hwnd) {
		/* The wake moves to a window that stays before this one goes. */
		struct BackendHostState *hs = app_backend_host(a);
		if (fnl_atomic_load_ptr(&hs->wake_hwnd) == (void *)p->hwnd) {
			HWND next = NULL;
			for (App *w = a->host->windows; w && !next; w = w->next)
				if (w != a && w->backend_state && w->backend_state->hwnd &&
					!w->backend_state->closing)
					next = w->backend_state->hwnd;
			fnl_atomic_store_ptr(&hs->wake_hwnd, next);
			/* And a wake of its own: DestroyWindow() drops what was posted
			 * to this one, a wake among it, which the next turn would then
			 * not see until some other message came. */
			if (!next || !PostMessageW(next, FNL_WM_WAKEUP, 0, 0))
				PostThreadMessageW(hs->pump_thread, FNL_WM_WAKEUP, 0, 0);
		}
		p->closing = true;
		clip_leave(p->hwnd);
		RemovePropW(p->hwnd, TABLET_PROPERTY);
		DestroyWindow(p->hwnd);
	}
	if (p->size_event)
		CloseHandle(p->size_event);
	if (p->icon_big)
		DestroyIcon(p->icon_big);
	if (p->icon_small)
		DestroyIcon(p->icon_small);
	/* The image's cursor, after the window: a cursor still up when it is
	 * destroyed leaves the pointer with nothing, so the arrow goes up in its
	 * place first, until whatever is under the pointer sets its own. */
	if (p->image_cursor) {
		if (GetCursor() == p->image_cursor)
			SetCursor(cursor_handle(p, FNL_CURSOR_DEFAULT));
		DestroyIcon(p->image_cursor);
	}
	fnl_mutex_destroy(&p->ack_lock);

	free(a->backend_state);
	a->backend_state = NULL;
}

/* ---- the caller's handles (fnl_watch()) ----------------------------------
 *
 * Waitable handles, read off the host's list at every wait, so nothing is
 * held here: READ alone, which is "signalled", since MsgWait* has no other
 * question to ask of a handle, and at most MAXIMUM_WAIT_OBJECTS - 1 asking
 * at once -- the wait takes the message queue as one more. */
#define WATCH_MAX (MAXIMUM_WAIT_OBJECTS - 1)

static int watch_asking(const Host *h)
{
	int n = 0;
	for (const FnlWatch *w = h->watches; w; w = w->next)
		if (!w->dead && w->events)
			n++;
	return n;
}

/* `w` asks for what it now holds, and `mine` is whether it is on the list
 * and so counted already. */
static bool watch_fits(App *a, const FnlWatch *w, bool mine)
{
	if (w->events & FNL_WATCH_WRITE) {
		const FnlResult rc =
			fnl_fail(FNL_ERR_SYSTEM,
					 "a handle has no room to write to wait for on "
					 "Windows; FNL_WATCH_READ is \"signalled\"");
		(void)rc;
		return false;
	}
	if (w->events && watch_asking(a->host) - (mine ? 1 : 0) >= WATCH_MAX) {
		const FnlResult rc =
			fnl_fail(FNL_ERR_SYSTEM,
					 "%d handles are watched already, the most "
					 "MsgWaitForMultipleObjects takes",
					 WATCH_MAX);
		(void)rc;
		return false;
	}
	return true;
}

static bool win32_watch_add(App *a, FnlWatch *w)
{
	return watch_fits(a, w, false);
}

static bool win32_watch_set(App *a, FnlWatch *w, uint32_t was)
{
	(void)was;
	return watch_fits(a, w, w->events != 0);
}

static void win32_watch_del(App *a, FnlWatch *w)
{
	(void)a;
	(void)w;
}

/* The wait's answer, `r`, over the `n` handles it was given: the lowest
 * signalled is the one it names, and taken by it; those after it are asked
 * again without waiting, which takes them too, as the header says. A wait
 * that failed is a handle closed under its watch, found by asking each:
 * that one is a hangup, which goes on until it is taken away. */
static void watch_answer(Host *h, const HANDLE *hs, DWORD n, DWORD r)
{
	if (r == WAIT_FAILED) {
		for (DWORD i = 0; i < n; i++)
			if (WaitForSingleObject(hs[i], 0) == WAIT_FAILED)
				app_watch_ready(h, (intptr_t)hs[i], FNL_WATCH_HANGUP);
		return;
	}
	/* WAIT_OBJECT_0 is 0: an object's index is the answer itself. */
	DWORD first;
	if (r < n)
		first = r;
	else if (r >= WAIT_ABANDONED_0 && r - WAIT_ABANDONED_0 < n)
		first = r - WAIT_ABANDONED_0; /* a mutex its owner left: still its */
	else
		return; /* the queue, or the time */
	app_watch_ready(h, (intptr_t)hs[first], FNL_WATCH_READ);
	for (DWORD i = first + 1; i < n; i++) {
		const DWORD s = WaitForSingleObject(hs[i], 0);
		if (s == WAIT_OBJECT_0 || s == WAIT_ABANDONED)
			app_watch_ready(h, (intptr_t)hs[i], FNL_WATCH_READ);
	}
}

/* One turn: block for a message, then drain whatever else is queued rather
 * than going back to sleep between each -- a burst of raw input would
 * otherwise cost one blocking call apiece. The wakeup is a posted message, so
 * the only handles waited on are the caller's (fnl_watch()).
 *
 * GetMessageW answers 0 for WM_QUIT and -1 for an error, and PeekMessageW
 * hands WM_QUIT over as a message; all three end the loop.
 *
 * A turn takes so many at most: a program that goes on posting would
 * otherwise keep the loop from coming round to a close, a request or a
 * handle. What is left is found by the next turn, neither of whose waits
 * waits with a message queued. */
#define PUMP_TURN_MAX 1024

static void win32_pump(App *a, int timeout_ms)
{
	MSG msg;
	BOOL got;
	HANDLE hs[WATCH_MAX];
	DWORD n = 0;
	for (const FnlWatch *w = a->host->watches; w && n < WATCH_MAX; w = w->next)
		if (!w->dead && w->events)
			hs[n++] = (HANDLE)w->handle;
	if (timeout_ms >= 0 || n) {
		/* A bound of the caller's own, for a loop that is not fnl_run()'s
		 * (fnl_pump()), or a handle of the caller's: wait for the queue,
		 * the handles or the time, then take what there is. Input
		 * already in the queue ends the wait too (MWMO_INPUTAVAILABLE): a
		 * peek between turns -- pump_sent(), size_await() -- may have
		 * marked it seen, and without the flag only input newer than that
		 * would. */
		const DWORD r = MsgWaitForMultipleObjectsEx(
			n, n ? hs : NULL, timeout_ms >= 0 ? (DWORD)timeout_ms : INFINITE,
			QS_ALLINPUT, MWMO_INPUTAVAILABLE);
		if (n)
			watch_answer(a->host, hs, n, r);
		if (!PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
			return; /* nothing within the bound */
		got = TRUE;
	} else {
		got = GetMessageW(&msg, NULL, 0, 0);
	}

	int left = PUMP_TURN_MAX;
	while (got > 0 && msg.message != WM_QUIT) {
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
		/* The count first: the peek takes a message off. */
		if (--left <= 0 || !PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
			return;
	}
	/* WM_QUIT is the thread's, and this pump is the host's: it ends every
	 * window's run, as a terminating signal does, not only the window the
	 * caller happened to hand fnl_pump(). */
	fnl_atomic_store_bool(&a->host->quit, true);
	fnl_atomic_store_bool(&a->should_close, true);
}

/* Any thread. To the host's wake window, whose handler drains every
 * window's requests: a message to a window, not the thread, since a modal
 * loop -- a move, a size -- dispatches a window's and drops a thread's. */
static void win32_wakeup(App *a)
{
	struct BackendHostState *hs = a->host->backend_host;
	if (!hs)
		return;
	HWND to = fnl_atomic_load_ptr(&hs->wake_hwnd);
	/* The thread where there is no window, or where the one loaded was
	 * destroyed before the post: a thread's message ends the pump's wait
	 * as well, and the loop's turn drains the requests. */
	if (!to || !PostMessageW(to, FNL_WM_WAKEUP, 0, 0))
		PostThreadMessageW(hs->pump_thread, FNL_WM_WAKEUP, 0, 0);
}

/* Minimized, hidden, or never shown. Not "covered", which no Win32 call
 * reports and FnlRendererVtbl::occluded exists for. Cheap enough to ask twice a
 * frame: both are style-bit reads. */
static bool win32_window_on_screen(const App *a)
{
	const HWND hwnd = a->backend_state->hwnd;
	return !IsIconic(hwnd) && IsWindowVisible(hwnd) != 0;
}

/* A window that is not iconic and not visible was hidden by ShowWindow or
 * not shown yet, which is no minimize. */
static FnlHiddenReason win32_hidden_reason(const App *a)
{
	const HWND hwnd = a->backend_state->hwnd;
	if (IsIconic(hwnd))
		return FNL_HIDDEN_MINIMIZED;
	return IsWindowVisible(hwnd) ? FNL_HIDDEN_NONE : FNL_HIDDEN_UNKNOWN;
}

static void win32_update_scale(App *a)
{
	UINT dpi = GetDpiForWindow(a->backend_state->hwnd);
	if (!dpi)
		dpi = DPI_BASE;
	a->backend_state->dpi = dpi;

	(void)app_publish_scale(a, resolve_scale120(a, dpi));

	/* The output is reported in points, so a scale change restates it. */
	publish_output(a, true);
}

/* The window asked for, in points: app_request_size() has gated it and added
 * the titlebar. scale_pt(), which publish_size() converts straight back
 * from: the two must round the same way or a size picked from a list reads
 * back a point short. */
static void win32_request_size(App *a, int w_pt, int h_pt)
{
	struct BackendState *p = a->backend_state;
	const int s120         = want_s120(a);

	if (IsIconic(p->hwnd)) {
		p->owed_size = true;
		p->owed_w_pt = w_pt;
		p->owed_h_pt = h_pt;
		return;
	}
	SetWindowPos(p->hwnd, NULL, 0, 0, scale_pt(w_pt, s120),
				 scale_pt(h_pt, s120),
				 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static void win32_set_maximized(App *a, bool on)
{
	struct BackendState *p = a->backend_state;
	/* Either of the two below brings a minimized window back, and to the
	 * front with it, which is the desktop's to do (fenestal.h). */
	if (IsIconic(p->hwnd)) {
		p->owed_max    = true;
		p->owed_max_on = on;
		return;
	}
	/* The window is the output in fullscreen, and Cocoa refuses there too:
	 * a maximize would leave the state saying both, and the exit re-applies
	 * the one it saved at entry. And nothing is asked for the state the
	 * window has: a restore of an ordinary window activates it, and takes a
	 * snapped one out of its half of the screen. */
	if (a->is_fullscreen || on == (IsZoomed(p->hwnd) != 0))
		return;
	ShowWindow(p->hwnd, on ? SW_MAXIMIZE : SW_RESTORE);
}

/* Where workspace coordinates -- a WINDOWPLACEMENT's -- start on the
 * screen: the primary monitor's work area, which differs from the screen's
 * origin where the taskbar is on its top or left edge. rcWork itself, not
 * monitor_work(): this is Windows' own definition. */
static POINT workspace_origin(void)
{
	const POINT zero = { 0, 0 };
	MONITORINFO mi   = { .cbSize = sizeof mi };
	if (!GetMonitorInfoW(MonitorFromPoint(zero, MONITOR_DEFAULTTOPRIMARY), &mi))
		return zero;
	const POINT o = { mi.rcWork.left - mi.rcMonitor.left,
					  mi.rcWork.top - mi.rcMonitor.top };
	return o;
}

/* A move to a monitor of another density sizes the window for it as it lands
 * (WM_DPICHANGED), which can carry its far edge past the room it was just
 * placed in: placed again, at the size it has there. */
static void place_within(HWND hwnd, const FnlRect *room)
{
	RECT wr;
	if (!GetWindowRect(hwnd, &wr))
		return;
	const FnlRect w = rect_of(wr);
	int nx, ny;
	app_place_on_output(w.x, w.y, w.w, w.h, room, room, &nx, &ny);
	if (nx != w.x || ny != w.y)
		SetWindowPos(hwnd, NULL, nx, ny, 0, 0,
					 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/* To the monitor of this name, keeping the window's size and state, where
 * app_place_on_output() puts it in that monitor's work area. Fullscreen is
 * a monitor's own rectangle, so the window leaves it, moves and takes it
 * again, all three at once here.
 *
 * A maximized window's restored rectangle is moved through its placement,
 * which is where a restore then lands. The window itself does not move with
 * it: Windows keeps it maximized on the old monitor until something
 * restores it (measured, Windows 11 26H2, 2026-11-05 -- the restored
 * rectangle on the other monitor, the window maximized where it was). So
 * the state is left and taken again here, as X11's move asks a manager to:
 * the restore lands on the rectangle just placed, and the maximize follows
 * it there. The restore comes after the placement, never before it, or it
 * would restore to the old rectangle and move through the old monitor. The
 * monitor change itself arrives as WM_MOVE, which publishes it. */
static void win32_set_output(App *a, const char *name)
{
	struct BackendState *p = a->backend_state;
	if (IsIconic(p->hwnd)) {
		snprintf(p->owed_output, sizeof p->owed_output, "%s", name);
		return;
	}
	MonitorList l;
	monitors_list(&l);
	HMONITOR to = NULL;
	for (int i = 0; i < l.n && !to; i++)
		if (strcmp(l.name[i], name) == 0)
			to = l.handle[i];
	HMONITOR from = MonitorFromWindow(p->hwnd, MONITOR_DEFAULTTONEAREST);
	if (!to || to == from)
		return;
	MONITORINFO fi = { .cbSize = sizeof fi }, ti = { .cbSize = sizeof ti };
	if (!GetMonitorInfoW(from, &fi) || !GetMonitorInfoW(to, &ti))
		return;
	const FnlRect fr = rect_of(monitor_work(&fi));
	const FnlRect tr = rect_of(monitor_work(&ti));

	const bool fs = a->is_fullscreen;
	if (fs)
		win32_set_fullscreen(a, false);

	int nx, ny;
	if (IsZoomed(p->hwnd)) {
		WINDOWPLACEMENT wp = { .length = sizeof wp };
		if (GetWindowPlacement(p->hwnd, &wp)) {
			const POINT o = workspace_origin();
			RECT *r       = &wp.rcNormalPosition;
			const int w = r->right - r->left, h = r->bottom - r->top;
			app_place_on_output(r->left + o.x, r->top + o.y, w, h, &fr, &tr,
								&nx, &ny);
			r->left    = nx - o.x;
			r->top     = ny - o.y;
			r->right   = r->left + w;
			r->bottom  = r->top + h;
			wp.showCmd = SW_SHOWMAXIMIZED;
			wp.flags   = 0;
			SetWindowPlacement(p->hwnd, &wp);
			win32_set_maximized(a, false);
			place_within(p->hwnd, &tr);
			win32_set_maximized(a, true);
		}
	} else {
		RECT wr;
		if (GetWindowRect(p->hwnd, &wr)) {
			const FnlRect w = rect_of(wr);
			app_place_on_output(w.x, w.y, w.w, w.h, &fr, &tr, &nx, &ny);
			SetWindowPos(p->hwnd, NULL, nx, ny, 0, 0,
						 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
			place_within(p->hwnd, &tr);
		}
	}

	if (fs)
		win32_set_fullscreen(a, true);
	app_mark_urgent(a);
}

/* What a minimized window was asked for, once it is back, in the order
 * app_drain_requests() spends them, and ahead of what is newer there. */
static void iconic_settle(App *a)
{
	struct BackendState *p = a->backend_state;
	if (IsIconic(p->hwnd))
		return;
	const bool left = p->owed_fs || p->owed_max;
	if (p->owed_fs) {
		p->owed_fs = false;
		win32_set_fullscreen(a, p->owed_fs_on);
	}
	if (p->owed_max) {
		p->owed_max = false;
		win32_set_maximized(a, p->owed_max_on);
	}
	/* A size core keeps for the state being left (drain_size()) has waited
	 * for the restore until now: its time to be answered begins here. */
	if (left && a->size_owed)
		a->size_owed_at = now_seconds();
	if (p->owed_size) {
		p->owed_size = false;
		if (!a->is_fullscreen && !a->is_maximized)
			win32_request_size(a, p->owed_w_pt, p->owed_h_pt);
	}
	if (p->owed_output[0]) {
		char name[OUTPUT_NAME_MAX];
		memcpy(name, p->owed_output, sizeof name);
		p->owed_output[0] = '\0';
		win32_set_output(a, name);
	}
}

static void win32_minimize(App *a)
{
	ShowWindow(a->backend_state->hwnd, SW_MINIMIZE);
}

/* ---- the seam's move and resize -------------------------------------------
 *
 * For a titlebar the library never hit-tested. The hit test answers HTCLIENT
 * for a claimed rectangle by design, so a caller's control receives its
 * click; these hand Windows the press it would otherwise have delivered
 * through the non-client area. WM_NCLBUTTONDOWN with the right hit code
 * enters the same modal loop, so the drag is still the system's own.
 *
 * ReleaseCapture first, and it is not a precaution: the press that got here
 * set the mouse capture on this window, and the modal loop needs the mouse
 * itself. Without it the window follows nothing.
 *
 * Only while the left button is held, or a finger standing in for it: the
 * loop ends at that button's release, and one entered without it carries the
 * window about until the next click. The state read is the queue's, as the
 * messages taken so far left it, so a release still to come ends the loop by
 * itself. */
static void win32_drag(App *a, WPARAM ht)
{
	if (!(GetKeyState(VK_LBUTTON) & 0x8000) && !a->backend_state->touch_left)
		return;
	touch_handed_over(a);
	ReleaseCapture();
	/* lParam is the screen position, which the loop uses as the drag's
	 * origin. GetMessagePos packs the pointer's, which is where the press it
	 * is standing in for landed. */
	const DWORD pos = (DWORD)GetMessagePos();
	SendMessageW(a->backend_state->hwnd, WM_NCLBUTTONDOWN, ht, (LPARAM)pos);
}

/* The MCP port asks (FNL_MCP_WARP=1) for the desktop's cursor to be put at a
 * point of the window; the move it makes comes back as a WM_MOUSEMOVE like a
 * hand's. A captured pointer is the reticle's. */
static void win32_pointer_warp(App *a, double x_pt, double y_pt)
{
	struct BackendState *p = a->backend_state;
	if (a->pointer_captured)
		return;
	const int s120 = want_s120(a);
	POINT at = { (LONG)lround(pt_to_pxf(x_pt, s120)),
				 (LONG)lround(pt_to_pxf(y_pt, s120)) };
	ClientToScreen(p->hwnd, &at);
	SetCursorPos(at.x, at.y);
}

static void win32_begin_move(App *a)
{
	win32_drag(a, HTCAPTION);
}

static void win32_begin_resize(App *a, Edge edge)
{
	if (edge <= EDGE_NONE || edge >= EDGE_COUNT)
		return;
	win32_drag(a, (WPARAM)WIN32_EDGE_HT[edge]);
}

/* The floor moved. Nothing here holds it between resizes -- it is applied
 * after one, from WM_SIZE, and never through WM_GETMINMAXINFO -- so a floor
 * raised past the size the window already has is armed from here. */
static void win32_apply_size_bounds(App *a)
{
	arm_size_floor(a, a->backend_state->hwnd);
}

/* ---- the clipboard --------------------------------------------------------
 *
 * CF_UNICODETEXT both ways, converted at the edge. A copy is put there as
 * bytes, by the window's thread. A paste is read by a thread of its own: what
 * another program put there may be a promise, SetClipboardData() with no
 * handle, which OLE's clipboard is made of, and reading it asks that program
 * for the text and waits, half a minute for one that does not answer.
 *
 * Lines end in CRLF there, which Windows' edit controls want and its programs
 * put, and in LF to the caller (fenestal.h): each LF without its CR gains one
 * on the way out, and each CRLF loses the CR on the way in. A lone CR is
 * passed through either way, as the other backends pass the owner's text.
 *
 * The handle given to SetClipboardData is the system's from then on. It is
 * freed here only where that call was never reached or refused it. */

/* The clipboard is one lock for the whole session, and a clipboard manager
 * takes it the instant anything is copied, so it is asked a few times,
 * briefly. */
#define CLIP_OPEN_TRIES 5
#define CLIP_OPEN_WAIT_MS 10

/* Wait `ms`, dispatching the messages other windows have *sent* this one and
 * taking nothing off its queue -- size_await()'s idiom, and for its reason: a
 * wait on this thread that dispatched nothing would be a window that stopped
 * answering for the length of it, and one that dispatched posted messages
 * would take a drag's release away from the loop holding it. A size another
 * thread sends -- the shell's snap -- is dispatched by this wait and runs
 * its handler inside it, which is safe for the reason below.
 *
 * Nothing of ours is held across it. clipboard_open() waits before the
 * clipboard is open, so a handler that runs is not re-entering a half-taken
 * lock, and no lock of the library's is held: a handler may take any. */
static void pump_sent(DWORD ms)
{
	if (MsgWaitForMultipleObjectsEx(0, NULL, ms, QS_SENDMESSAGE, 0) ==
		WAIT_OBJECT_0) {
		/* Asking is what dispatches them; PM_NOREMOVE takes none off the
		 * queue. */
		MSG m;
		PeekMessageW(&m, NULL, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
	}
}

/* The window's own thread waits for one of the library's, which may be in a
 * driver that sends this window a message and comes back once it has been
 * answered: dispatched meanwhile, as size_await() dispatches them, and the
 * queue left as it is. The render thread waits for one as well, where a
 * device is made again, and has no window to answer for. */
static void win32_thread_join(App *a, FnlThread t)
{
	const struct BackendState *p = a->backend_state;
	if (p && p->hwnd &&
		GetWindowThreadProcessId(p->hwnd, NULL) == GetCurrentThreadId())
		while (MsgWaitForMultipleObjectsEx(1, &t, INFINITE, QS_SENDMESSAGE,
										   0) == WAIT_OBJECT_0 + 1) {
			MSG m;
			PeekMessageW(&m, NULL, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
		}
	fnl_thread_join(t);
}

static bool clipboard_open(HWND hwnd)
{
	for (int i = 0; i < CLIP_OPEN_TRIES; i++) {
		if (OpenClipboard(hwnd))
			return true;
		pump_sent(CLIP_OPEN_WAIT_MS);
	}
	fnl_log(FNL_LOG_WARN, "the clipboard is held by another program");
	return false;
}

static void win32_clipboard_set(App *a)
{
	const int wn = MultiByteToWideChar(CP_UTF8, 0, a->clip_out, -1, NULL, 0);
	WCHAR *wide  = wn > 0 ? malloc((size_t)wn * sizeof *wide) : NULL;
	if (!wide)
		return;
	/* The count was this conversion's: one that did not come back with it
	 * leaves the block's contents nobody's to read, let alone copy. */
	if (MultiByteToWideChar(CP_UTF8, 0, a->clip_out, -1, wide, wn) != wn) {
		free(wide);
		return;
	}
	/* Counted on what was converted, so the block is sized from the units
	 * the copy below actually reads. wn includes the terminator. */
	size_t bare = 0;
	for (int i = 0; i < wn; i++)
		if (wide[i] == L'\n' && (i == 0 || wide[i - 1] != L'\r'))
			bare++;
	if (!clipboard_open(a->backend_state->hwnd)) {
		free(wide);
		return;
	}

	HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, ((size_t)wn + bare) * sizeof(WCHAR));
	WCHAR *w  = h ? GlobalLock(h) : NULL;
	if (w) {
		size_t o = 0;
		for (int i = 0; i < wn; i++) {
			if (wide[i] == L'\n' && (i == 0 || wide[i - 1] != L'\r'))
				w[o++] = L'\r';
			w[o++] = wide[i];
		}
		GlobalUnlock(h);
		EmptyClipboard();
		if (SetClipboardData(CF_UNICODETEXT, h))
			h = NULL;
	}
	if (h)
		GlobalFree(h);
	CloseClipboard();
	free(wide);
}

/* The reads on their way. A slot with no window and no thread is free; one
 * with a thread alone was given up by its window, or by the window's close,
 * and is that thread's to leave. Statics and not a block the two share, since
 * either may go first. [clip_lock] */
typedef struct {
	HWND   hwnd; /* whose paste it is */
	bool   runs; /* its thread is at it */
	char  *text; /* what the thread brought, once it is not */
	size_t len;
} ClipRead;

/* A window has one at a time, and more than four windows pasting at once is
 * answered as a clipboard held elsewhere. */
#define CLIP_READS 4
static ClipRead clip_reads[CLIP_READS];
static FnlMutex clip_lock = FNL_MUTEX_STATIC;

/* The clipboard's text as UTF-8, or NULL: [the paste's thread]. */
static char *clip_text(size_t *len)
{
	char *out = NULL;
	int n     = 0;
	*len      = 0;

	/* For no window: this thread has none, and a reader names none. */
	int tries = 1;
	while (!OpenClipboard(NULL)) {
		if (tries++ == CLIP_OPEN_TRIES) {
			fnl_log(FNL_LOG_WARN, "the clipboard is held by another program");
			return NULL;
		}
		Sleep(CLIP_OPEN_WAIT_MS);
	}
	{
		HANDLE h       = GetClipboardData(CF_UNICODETEXT);
		const WCHAR *w = h ? GlobalLock(h) : NULL;
		if (w) {
			/* Counted, not trusted to be terminated: the block is whatever
			 * another program put there, and its size is the only bound on
			 * it that is the system's. */
			const SIZE_T cap = GlobalSize(h) / sizeof(WCHAR);
			SIZE_T wn        = 0;
			while (wn < cap && wn < (SIZE_T)INT_MAX && w[wn])
				wn++;
			if (wn > 0)
				n = WideCharToMultiByte(CP_UTF8, 0, w, (int)wn, NULL, 0, NULL,
										NULL);
			out = n > 0 ? malloc((size_t)n + 1) : NULL;
			if (out &&
				WideCharToMultiByte(CP_UTF8, 0, w, (int)wn, out, n, NULL,
									NULL) != n) {
				/* The size was this conversion's, and it did not come
				 * back with it: no text rather than the block's. */
				free(out);
				out = NULL;
				n   = 0;
			}
			GlobalUnlock(h);
			/* CRLF to LF, in place: it only ever shortens. */
			int k = 0;
			for (int i = 0; out && i < n; i++)
				if (out[i] != '\r' || i + 1 >= n || out[i + 1] != '\n')
					out[k++] = out[i];
			n = k;
		}
		CloseClipboard();
	}
	*len = out ? (size_t)n : 0;
	return out;
}

typedef struct {
	int     slot;
	HMODULE self;
} ClipStart;

static DWORD WINAPI clip_read_main(LPVOID arg)
{
	const ClipStart s = *(const ClipStart *)arg;
	free(arg);
	fnl_thread_count_started();

	size_t len;
	char *text = clip_text(&len);

	ClipRead *c = &clip_reads[s.slot];
	fnl_mutex_lock(&clip_lock);
	const HWND to = c->hwnd;
	c->runs       = false;
	if (to) {
		c->text = text;
		c->len  = len;
		text    = NULL;
	}
	fnl_mutex_unlock(&clip_lock);
	free(text);
	/* One a full queue refuses is made up for by the window's timer. */
	if (to)
		PostMessageW(to, FNL_WM_CLIP, 0, 0);

	fnl_thread_count_ended();
	if (s.self)
		FreeLibraryAndExitThread(s.self, 0);
	return 0;
}

/* Take a slot for `hwnd`'s paste and start its thread. None while a read
 * given up is still waiting for its owner: it has the clipboard open, and a
 * second would only wait for the first, and the next for both. */
static bool clip_start(HWND hwnd)
{
	int slot = -1;
	fnl_mutex_lock(&clip_lock);
	for (int i = 0; i < CLIP_READS; i++) {
		if (clip_reads[i].runs && !clip_reads[i].hwnd) {
			slot = -1;
			break;
		}
		if (slot < 0 && !clip_reads[i].hwnd)
			slot = i;
	}
	if (slot >= 0) {
		const ClipRead taken = { .hwnd = hwnd, .runs = true };
		clip_reads[slot]     = taken;
	}
	fnl_mutex_unlock(&clip_lock);
	if (slot < 0) {
		fnl_log(FNL_LOG_WARN, "the clipboard is held by another program");
		return false;
	}

	/* The module held for as long as the thread is in it, which may be past
	 * the last window and the program's letting the library go. */
	ClipStart *s = malloc(sizeof *s);
	if (s) {
		const ClipStart at = { .slot = slot };
		*s                 = at;
		if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
								(LPCWSTR)(const void *)clip_reads, &s->self))
			s->self = NULL;
		const HMODULE self = s->self;
		HANDLE t = CreateThread(NULL, 0, clip_read_main, s, 0, NULL);
		if (t) {
			CloseHandle(t);
			return true;
		}
		free(s);
		if (self)
			FreeLibrary(self);
	}
	fnl_log(FNL_LOG_WARN, "no thread to read the clipboard by");
	fnl_mutex_lock(&clip_lock);
	const ClipRead none = { 0 };
	clip_reads[slot]    = none;
	fnl_mutex_unlock(&clip_lock);
	return false;
}

/* `hwnd`'s read, out of its slot: 1 and its text where the thread has done,
 * 0 where it has not, and -1 where the window has none. `give_up` leaves one
 * still running to itself. */
static int clip_take(HWND hwnd, bool give_up, char **text, size_t *len)
{
	int r = -1;
	*text = NULL;
	*len  = 0;
	fnl_mutex_lock(&clip_lock);
	for (int i = 0; i < CLIP_READS && r < 0; i++) {
		ClipRead *c = &clip_reads[i];
		if (c->hwnd != hwnd)
			continue;
		r = c->runs ? 0 : 1;
		if (r == 1) {
			*text   = c->text;
			*len    = c->len;
			c->text = NULL;
			c->len  = 0;
		}
		if (r == 1 || give_up)
			c->hwnd = NULL;
	}
	fnl_mutex_unlock(&clip_lock);
	return r;
}

/* From FNL_WM_CLIP, and from the timer where `give_up`. Delivered even where
 * there was nothing, because a request always gets its event. The text has
 * the byte the core terminates it in. */
static void clip_answer(App *a, bool give_up)
{
	const HWND hwnd = a->backend_state->hwnd;
	char *text;
	size_t len;
	const int r = clip_take(hwnd, give_up, &text, &len);
	if (r < 0 || (r == 0 && !give_up))
		return;
	KillTimer(hwnd, CLIP_TIMER_ID);
	if (r == 0)
		fnl_log(FNL_LOG_WARN, "the program the clipboard's text is in did "
							  "not hand it over in %d s; there is none to "
							  "paste", CLIP_PATIENCE_MS / 1000);
	app_clipboard_take(a, text, len);
}

/* The window goes: a read of its own is nobody's. */
static void clip_leave(HWND hwnd)
{
	char *text;
	size_t len;
	(void)clip_take(hwnd, true, &text, &len);
	free(text);
}

static void win32_clipboard_request(App *a)
{
	const HWND hwnd = a->backend_state->hwnd;
	bool asked      = false;
	fnl_mutex_lock(&clip_lock);
	for (int i = 0; i < CLIP_READS; i++)
		asked = asked || clip_reads[i].hwnd == hwnd;
	fnl_mutex_unlock(&clip_lock);
	if (asked)
		return; /* the one on its way answers both */
	a->backend_state->clip_at = now_seconds();
	if (!clip_start(hwnd))
		app_clipboard_take(a, NULL, 0);
	else if (!SetTimer(hwnd, CLIP_TIMER_ID, CLIP_PATIENCE_MS, NULL))
		clip_answer(a, true); /* no end to the wait: none of it */
}

/* [main] From the drain, on the thread that owns the window, so the
 * WM_SETTEXT it sends is answered in place. Converted as at creation: a
 * title that will not convert is an empty caption. A UTF-16 unit per byte
 * at most, so TITLE_MAX units hold any title with its terminator -- the
 * whole buffer is the count, which includes the terminator. */
static void win32_set_title(App *a, const char *utf8)
{
	wchar_t w[TITLE_MAX] = { 0 };
	MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, (int)(sizeof w / sizeof w[0]));
	SetWindowTextW(a->backend_state->hwnd, w);
}

/* One picture of App::icon as an icon, w by h: a 32-bit top-down DIB
 * section with the alpha straight, as an icon file stores it, and a mask of
 * nothing beside it, which only a display without alpha icons reads. NULL
 * where Windows made none. */
static HICON icon_make(const AppIcon *ic, int w, int h)
{
	uint8_t *px = malloc((size_t)w * (size_t)h * 4u);
	if (!px)
		return NULL;
	app_icon_fit(ic, w, h, px);
	BITMAPV5HEADER bi = {
		.bV5Size        = sizeof bi,
		.bV5Width       = w,
		.bV5Height      = -h,
		.bV5Planes      = 1,
		.bV5BitCount    = 32,
		.bV5Compression = BI_BITFIELDS,
		.bV5RedMask     = 0x00ff0000u,
		.bV5GreenMask   = 0x0000ff00u,
		.bV5BlueMask    = 0x000000ffu,
		.bV5AlphaMask   = 0xff000000u,
	};
	void *bits  = NULL;
	HDC dc      = GetDC(NULL);
	HBITMAP col = CreateDIBSection(dc, (const BITMAPINFO *)&bi,
								   DIB_RGB_COLORS, &bits, NULL, 0);
	ReleaseDC(NULL, dc);
	/* A one-bit row is padded to a WORD; all clear, the colour throughout. */
	const size_t mstride = ((size_t)w + 15u) / 16u * 2u;
	uint8_t *mbits       = calloc(mstride, (size_t)h);
	HBITMAP mask = mbits ? CreateBitmap(w, h, 1, 1, mbits) : NULL;
	free(mbits);
	HICON icon = NULL;
	if (col && bits && mask) {
		uint32_t *out = bits;
		for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
			const uint8_t *s = px + i * 4u;
			out[i] = (uint32_t)s[3] << 24 | (uint32_t)s[0] << 16 |
					 (uint32_t)s[1] << 8 | s[2];
		}
		ICONINFO ii = { .fIcon = TRUE, .hbmMask = mask, .hbmColor = col };
		icon        = CreateIconIndirect(&ii);
	}
	/* CreateIconIndirect copied both bitmaps. */
	if (mask)
		DeleteObject(mask);
	if (col)
		DeleteObject(col);
	free(px);
	return icon;
}

/* fnl_set_icon(): the window's own big and small icon, at the sizes the
 * system asks for, in the class's place -- the executable's, which a NULL
 * puts back. The old ones are destroyed after the new are up, since
 * WM_SETICON hands back the old handle and destroys neither. */
static void win32_set_icon(App *a)
{
	struct BackendState *p = a->backend_state;
	HICON big = NULL, sm = NULL;
	if (a->icon) {
		big = icon_make(a->icon, GetSystemMetrics(SM_CXICON),
						GetSystemMetrics(SM_CYICON));
		sm  = icon_make(a->icon, GetSystemMetrics(SM_CXSMICON),
						GetSystemMetrics(SM_CYSMICON));
		if (!big || !sm)
			fnl_log(FNL_LOG_WARN, "Win32: no icon made from the program's "
								  "(error %lu)",
					(unsigned long)GetLastError());
	}
	SendMessageW(p->hwnd, WM_SETICON, ICON_BIG, (LPARAM)big);
	SendMessageW(p->hwnd, WM_SETICON, ICON_SMALL, (LPARAM)sm);
	if (p->icon_big)
		DestroyIcon(p->icon_big);
	if (p->icon_small)
		DestroyIcon(p->icon_small);
	p->icon_big   = big;
	p->icon_small = sm;
}

/* fnl_set_cursor() moved the shape: put it up now if the pointer is already
 * somewhere it applies, rather than at the next WM_SETCURSOR, which is the
 * next time the pointer moves.
 *
 * Only over this window's client area, or a caller's bar (WM_SETCURSOR's
 * rule). SetCursor is global, and a window that called it whenever its
 * caller changed its mind would be repainting the pointer over somebody
 * else's window. */
static void win32_cursor_changed(App *a)
{
	const HWND hwnd = a->backend_state->hwnd;
	POINT pt;
	/* The root of what is under the pointer: after a move the frames go into
	 * a child that fills the client area, and WindowFromPoint names it. */
	if (!GetCursorPos(&pt) ||
		GetAncestor(WindowFromPoint(pt), GA_ROOT) != hwnd)
		return;
	const LRESULT ht =
		SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y));
	if (ht != HTCLIENT && !(ht == HTCAPTION && a->deco_custom))
		return;
	cursor_apply(a, hwnd);
}

const FnlBackendVtbl fnl_backend_win32 = {
	.name            = "Win32",
	.id              = BACKEND_WIN32,
	.key             = "win32",
	.absent          = backend_always_present,
	.host            = backend_noop_host,
	.gpu_drivers     = backend_noop_gpu_drivers,
	.gpu_driver_set  = backend_noop_gpu_driver_set,
	.gpu_driver_held = backend_noop_gpu_driver_held,
	/* No ring: the window rectangle is the window, so the resize edges are an
	 * inner margin that WM_NCHITTEST answers for. */
	.grab_ring = 0,
	/* No invitation to draw: the present is the throttle. See
	 * backend_frame_wait_shown(), and late_latch_slack() in
	 * src/core/frame.c for the signal that replaces it. */
	.invites = false,
	/* size_await() holds a size until its frame is shown, and the flush
	 * that releases it runs after the present returns -- which on any driver
	 * that presents from a thread of its own is before the frame is on the
	 * screen. */
	.ack_when_shown       = true,
	.ack_release          = win32_ack_release,
	/* The process's: the module, the window and presentation classes and the
	 * raw-input thread, made once; a window is made on them. The message
	 * queue is the pump's thread's, so the pump is the host's too. */
	.host_open            = win32_host_open,
	.host_close           = win32_host_close,
	.window_open          = win32_open,
	.window_close         = win32_close,
	.pump                 = win32_pump,
	.wakeup               = win32_wakeup,
	.thread_join          = win32_thread_join,
	.watch_add            = win32_watch_add,
	.watch_set            = win32_watch_set,
	.watch_del            = win32_watch_del,
	.check_error          = backend_noop_check_error,
	.flush                = win32_flush,
	.present_pixels       = backend_noop_present_pixels,
	.set_geometry         = backend_noop_set_geometry,
	.ack_configure        = win32_ack_configure,
	.frame_request        = backend_noop,
	.frame_cancel         = backend_noop,
	.present_window_renew = win32_present_window_renew,
	.present_window_hold  = win32_present_window_hold,
	.present_due          = backend_noop,
	.frame_wait           = backend_frame_wait_shown,
	.window_on_screen     = win32_window_on_screen,
	.hidden_reason        = win32_hidden_reason,
	.pointer_warp         = win32_pointer_warp,
	.apply_scale          = backend_noop_apply_scale,
	.request_size         = win32_request_size,
	.nudge_size           = backend_noop,
	.set_fullscreen       = win32_set_fullscreen,
	.set_maximized        = win32_set_maximized,
	.minimize             = win32_minimize,
	.modes                = backend_noop_modes,
	.outputs              = backend_published_outputs,
	.set_mode             = backend_noop_set_mode,
	.set_output           = win32_set_output,
	.set_fit              = backend_noop,
	.begin_move           = win32_begin_move,
	.begin_resize         = win32_begin_resize,
	.apply_size_bounds    = win32_apply_size_bounds,
	.buffer_granularity   = backend_noop_buffer_granularity,
	.update_scale         = win32_update_scale,
	.capture_pointer      = win32_capture,
	.release_pointer      = win32_release,
	.cursor_changed       = win32_cursor_changed,
	.text_input_changed   = win32_text_input_changed,
	.clipboard_set        = win32_clipboard_set,
	.clipboard_request    = win32_clipboard_request,
	.set_title            = win32_set_title,
	.set_icon             = win32_set_icon,
};
