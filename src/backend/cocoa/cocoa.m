/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The Cocoa backend: one implementation of core/backend.h, for macOS.
 * Objective-C, under ARC, and the one directory beside src/renderer/metal/
 * that is: AppKit has no C interface, and its objects cross into the C
 * state as owned `void *` (cocoa_state.h).
 *
 * The window is borderless and the library draws all of it, as on Win32: no
 * system titlebar sits over the library's own, which would take the presses
 * meant for its buttons, so the resize edges are an inner margin deco_hit()
 * answers for and a resize is run here (cocoa_begin_resize()). A move is
 * AppKit's own, handed the press (performWindowDragWithEvent:).
 *
 * AppKit is the process's main thread's and no other's. fnl_init() is
 * refused anywhere else, and the render thread reads nothing of AppKit:
 * what it asks of the window is two atomics (cocoa_state.h), and the layer
 * the bridges present into is a CAMetalLayer, which any thread may use.
 *
 * Nothing is acknowledged, queued or invited: the size is the window's as
 * soon as AppKit has given it, the present is the throttle, and so
 * set_geometry, ack_configure, frame_request, frame_cancel, flush and
 * apply_scale do nothing. DESIGN *macOS* has the rest.
 */

#include "core/app.h"

#include "backend/cocoa/cocoa_state.h"

#import <Cocoa/Cocoa.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>

#include <dlfcn.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

/* The window's content view, declared here because everything below reaches
 * the events through it; its methods are further down, after the functions
 * they call. */
@interface FnlCocoaView : NSView <NSTextInputClient>
{
@public
	App *app;
	NSTrackingArea *tracking;
	NSTimeInterval last_move; /* the last mouseMoved:'s time */
}
@end

/* The objects behind the state's pointers. */
#define WIN(p)   ((__bridge NSWindow *)(p)->window)
#define VIEW(p)  ((__bridge FnlCocoaView *)(p)->view)
#define LAYER(p) ((__bridge CAMetalLayer *)(p)->layer)

/* The subtype of the application-defined event a wakeup posts, which only
 * ends the pump's wait and is never dispatched. */
#define FNL_WAKE_SUBTYPE 0x464e

/* ---- keys ------------------------------------------------------------------
 *
 * The virtual key code to FnlKey. A key code names a key by where it is on
 * the board -- kVK_ANSI_Q is the key right of Tab whatever the layout makes
 * of it -- which is what FnlKey names, so the table is the whole
 * translation. The codes are Carbon's kVK_* (HIToolbox's Events.h), written
 * out: that header is Carbon's, which is not on the link line.
 *
 * A PC keyboard on a Mac sends codes for keys a Mac board does not have, and
 * these rows are where its keys land: Insert is Help (0x72), Num Lock the
 * keypad's Clear (0x47), Print Screen, Scroll Lock and Pause are F13, F14
 * and F15, and the context-menu key is 0x6e. Fn has no FnlKey.
 *
 * Two rows swap on an ISO board, as macOS reports them: the key left of 1
 * arrives as 0x0a there and the one between left Shift and Z as 0x32, the
 * reverse of an ANSI board's. iso_swap below puts them back where FnlKey
 * names them, as SDL does. */
_Static_assert(FNL_KEY_UNKNOWN == 0 && FNL_KEY_MUTE <= UINT8_MAX,
			   "MAC_KEYS holds a FnlKey in a byte, 0 for none");

static const uint8_t MAC_KEYS[128] = {
	[0x00] = FNL_KEY_A,
	[0x01] = FNL_KEY_S,
	[0x02] = FNL_KEY_D,
	[0x03] = FNL_KEY_F,
	[0x04] = FNL_KEY_H,
	[0x05] = FNL_KEY_G,
	[0x06] = FNL_KEY_Z,
	[0x07] = FNL_KEY_X,
	[0x08] = FNL_KEY_C,
	[0x09] = FNL_KEY_V,
	[0x0a] = FNL_KEY_INTL_BACKSLASH,  /* kVK_ISO_Section; see iso_swap */
	[0x0b] = FNL_KEY_B,
	[0x0c] = FNL_KEY_Q,
	[0x0d] = FNL_KEY_W,
	[0x0e] = FNL_KEY_E,
	[0x0f] = FNL_KEY_R,
	[0x10] = FNL_KEY_Y,
	[0x11] = FNL_KEY_T,
	[0x12] = FNL_KEY_1,
	[0x13] = FNL_KEY_2,
	[0x14] = FNL_KEY_3,
	[0x15] = FNL_KEY_4,
	[0x16] = FNL_KEY_6,
	[0x17] = FNL_KEY_5,
	[0x18] = FNL_KEY_EQUAL,
	[0x19] = FNL_KEY_9,
	[0x1a] = FNL_KEY_7,
	[0x1b] = FNL_KEY_MINUS,
	[0x1c] = FNL_KEY_8,
	[0x1d] = FNL_KEY_0,
	[0x1e] = FNL_KEY_RBRACKET,
	[0x1f] = FNL_KEY_O,
	[0x20] = FNL_KEY_U,
	[0x21] = FNL_KEY_LBRACKET,
	[0x22] = FNL_KEY_I,
	[0x23] = FNL_KEY_P,
	[0x24] = FNL_KEY_ENTER,           /* kVK_Return */
	[0x25] = FNL_KEY_L,
	[0x26] = FNL_KEY_J,
	[0x27] = FNL_KEY_APOSTROPHE,
	[0x28] = FNL_KEY_K,
	[0x29] = FNL_KEY_SEMICOLON,
	[0x2a] = FNL_KEY_BACKSLASH,
	[0x2b] = FNL_KEY_COMMA,
	[0x2c] = FNL_KEY_SLASH,
	[0x2d] = FNL_KEY_N,
	[0x2e] = FNL_KEY_M,
	[0x2f] = FNL_KEY_PERIOD,
	[0x30] = FNL_KEY_TAB,
	[0x31] = FNL_KEY_SPACE,
	[0x32] = FNL_KEY_GRAVE,           /* kVK_ANSI_Grave; see iso_swap */
	[0x33] = FNL_KEY_BACKSPACE,       /* kVK_Delete */
	[0x35] = FNL_KEY_ESCAPE,
	[0x36] = FNL_KEY_RSUPER,          /* kVK_RightCommand */
	[0x37] = FNL_KEY_LSUPER,          /* kVK_Command */
	[0x38] = FNL_KEY_LSHIFT,
	[0x39] = FNL_KEY_CAPS_LOCK,
	[0x3a] = FNL_KEY_LALT,            /* kVK_Option */
	[0x3b] = FNL_KEY_LCTRL,
	[0x3c] = FNL_KEY_RSHIFT,
	[0x3d] = FNL_KEY_RALT,            /* kVK_RightOption */
	[0x3e] = FNL_KEY_RCTRL,
	[0x41] = FNL_KEY_KP_DECIMAL,
	[0x43] = FNL_KEY_KP_MULTIPLY,
	[0x45] = FNL_KEY_KP_ADD,
	[0x47] = FNL_KEY_NUM_LOCK,        /* kVK_ANSI_KeypadClear */
	[0x4b] = FNL_KEY_KP_DIVIDE,
	[0x4c] = FNL_KEY_KP_ENTER,
	[0x4e] = FNL_KEY_KP_SUBTRACT,
	[0x52] = FNL_KEY_KP_0,
	[0x53] = FNL_KEY_KP_1,
	[0x54] = FNL_KEY_KP_2,
	[0x55] = FNL_KEY_KP_3,
	[0x56] = FNL_KEY_KP_4,
	[0x57] = FNL_KEY_KP_5,
	[0x58] = FNL_KEY_KP_6,
	[0x59] = FNL_KEY_KP_7,
	[0x5b] = FNL_KEY_KP_8,
	[0x5c] = FNL_KEY_KP_9,
	[0x60] = FNL_KEY_F5,
	[0x61] = FNL_KEY_F6,
	[0x62] = FNL_KEY_F7,
	[0x63] = FNL_KEY_F3,
	[0x64] = FNL_KEY_F8,
	[0x65] = FNL_KEY_F9,
	[0x67] = FNL_KEY_F11,
	[0x69] = FNL_KEY_PRINT_SCREEN,    /* kVK_F13 */
	[0x6b] = FNL_KEY_SCROLL_LOCK,     /* kVK_F14 */
	[0x6d] = FNL_KEY_F10,
	[0x6e] = FNL_KEY_MENU,            /* kVK_ContextualMenu */
	[0x6f] = FNL_KEY_F12,
	[0x71] = FNL_KEY_PAUSE,           /* kVK_F15 */
	[0x72] = FNL_KEY_INSERT,          /* kVK_Help */
	[0x73] = FNL_KEY_HOME,
	[0x74] = FNL_KEY_PAGE_UP,
	[0x75] = FNL_KEY_DELETE,          /* kVK_ForwardDelete */
	[0x76] = FNL_KEY_F4,
	[0x77] = FNL_KEY_END,
	[0x78] = FNL_KEY_F2,
	[0x79] = FNL_KEY_PAGE_DOWN,
	[0x7a] = FNL_KEY_F1,
	[0x7b] = FNL_KEY_LEFT,
	[0x7c] = FNL_KEY_RIGHT,
	[0x7d] = FNL_KEY_DOWN,
	[0x7e] = FNL_KEY_UP,
};

#define KC_ISO_SECTION 0x0a
#define KC_GRAVE       0x32
#define KC_CAPS_LOCK   0x39
#define KC_TAB         0x30
#define KC_ESCAPE      0x35

/* The modifiers, which arrive as flagsChanged with the key's code and the
 * flags after it: which side is down is in the device-dependent low bits
 * of the flags (IOKit's NX_DEVICE*KEYMASK), the same on every Mac. */
static const struct {
	unsigned short code;
	FnlKey         key;
	NSUInteger     mask;
} MODIFIERS[] = {
	{ 0x3b, FNL_KEY_LCTRL,  0x0001 },
	{ 0x38, FNL_KEY_LSHIFT, 0x0002 },
	{ 0x3c, FNL_KEY_RSHIFT, 0x0004 },
	{ 0x37, FNL_KEY_LSUPER, 0x0008 },
	{ 0x36, FNL_KEY_RSUPER, 0x0010 },
	{ 0x3a, FNL_KEY_LALT,   0x0020 },
	{ 0x3d, FNL_KEY_RALT,   0x0040 },
	{ 0x3e, FNL_KEY_RCTRL,  0x2000 },
};

/* Whether the board in use is an ISO one, asked of HIToolbox, which AppKit
 * has already loaded: by name, so that Carbon stays off the link line. An
 * answer nobody can give is ANSI's, which swaps nothing. */
static bool iso_board(void)
{
	typedef uint32_t (*LayoutTypeFn)(int16_t);
	static const uint32_t KEYBOARD_ISO = 0x49534f20;     /* 'ISO ' */
	LayoutTypeFn layout =
		(LayoutTypeFn)dlsym(RTLD_DEFAULT, "KBGetLayoutType");
	if (!layout)
		return false;
	CGEventSourceRef src =
		CGEventSourceCreate(kCGEventSourceStateCombinedSessionState);
	if (!src)
		return false;
	const CGEventSourceKeyboardType type = CGEventSourceGetKeyboardType(src);
	CFRelease(src);
	return layout((int16_t)type) == KEYBOARD_ISO;
}

/* Asked once a focus and not per key: the board can change between two
 * windows' worth of typing and not inside one. Pump thread. */
static bool iso_swap;

static FnlKey key_from_code(unsigned short code)
{
	if (iso_swap && code == KC_ISO_SECTION)
		return FNL_KEY_GRAVE;
	if (iso_swap && code == KC_GRAVE)
		return FNL_KEY_INTL_BACKSLASH;
	if (code >= sizeof MAC_KEYS)
		return FNL_KEY_UNKNOWN;
	return (FnlKey)MAC_KEYS[code];
}

/* What the keys print, for fnl_key_label(): the layout's own data, through
 * UCKeyTranslate. The input source functions are HIToolbox's, by name for
 * iso_board()'s reason, and to be called on the main thread alone. With an
 * input method up it is the layout under it. A name that is not there, or a
 * layout with no data, is a layout not known. UNVERIFIED on a Mac. */
static uint32_t code_types(const void *layout, unsigned short code, bool shift,
						   uint32_t board)
{
	/* The arguments in UCKeyTranslate's order: the layout, the key code,
	 * the action, the modifiers, the keyboard's type, the options, the dead
	 * key's state, the room, the length and the characters. */
	typedef OSStatus (*TranslateFn)(const void *, uint16_t, uint16_t,
									uint32_t, uint32_t, uint32_t, uint32_t *,
									unsigned long, unsigned long *,
									uint16_t *);
	enum {
		ACTION_DISPLAY = 3,         /* kUCKeyActionDisplay */
		NO_DEAD_KEYS   = 1u << 0,   /* kUCKeyTranslateNoDeadKeysMask: the
									 * accent and not a state */
		SHIFT_STATE    = 0x02,      /* shiftKey, shifted down eight */
	};
	TranslateFn translate =
		(TranslateFn)dlsym(RTLD_DEFAULT, "UCKeyTranslate");
	uint32_t dead   = 0;
	unsigned long n = 0;
	uint16_t u[8]   = { 0 };
	if (!translate ||
		translate(layout, code, ACTION_DISPLAY, shift ? SHIFT_STATE : 0, board,
				  NO_DEAD_KEYS, &dead, sizeof u / sizeof u[0], &n, u) != 0)
		return 0;
	if (n == 2 && CFStringIsSurrogateHighCharacter(u[0]) &&
		CFStringIsSurrogateLowCharacter(u[1]))
		return CFStringGetLongCharacterForSurrogatePair(u[0], u[1]);
	return n == 1 ? u[0] : 0;
}

/* c's capital where that is one character, else c: a sharp s has two. */
static uint32_t code_upper(uint32_t c)
{
	if (!c || c > 0xffff)
		return c;
	const unichar u = (unichar)c;
	NSString *s =
		[NSString stringWithCharacters:&u length:1].uppercaseString;
	return s.length == 1 ? [s characterAtIndex:0] : c;
}

static void key_labels_update(Host *h)
{
	typedef CFTypeRef (*LayoutSourceFn)(void);
	typedef void *(*PropertyFn)(CFTypeRef, CFStringRef);
	LayoutSourceFn current = (LayoutSourceFn)dlsym(
		RTLD_DEFAULT, "TISCopyCurrentKeyboardLayoutInputSource");
	PropertyFn property =
		(PropertyFn)dlsym(RTLD_DEFAULT, "TISGetInputSourceProperty");
	const CFStringRef *data_key = (const CFStringRef *)dlsym(
		RTLD_DEFAULT, "kTISPropertyUnicodeKeyLayoutData");
	uint32_t ucs[KEY_LABELS] = { 0 };

	CFTypeRef source = current && property && data_key ? current() : NULL;
	/* The source's own, and gone with it. */
	CFDataRef data = source ? (CFDataRef)property(source, *data_key) : NULL;
	if (data) {
		CGEventSourceRef src =
			CGEventSourceCreate(kCGEventSourceStateCombinedSessionState);
		const uint32_t board = src ? CGEventSourceGetKeyboardType(src) : 0;
		if (src)
			CFRelease(src);
		const void *layout = CFDataGetBytePtr(data);
		for (unsigned short code = 0; code < sizeof MAC_KEYS; code++) {
			const uint32_t c  = code_types(layout, code, false, board);
			const uint32_t up = code_types(layout, code, true, board);
			ucs[key_from_code(code)] = key_label_case(c, up, code_upper(c));
		}
	}
	if (source)
		CFRelease(source);
	host_key_labels(h, ucs);
}

/* The keys already down as focus arrives, which fenestal.h promises: asked
 * per key of the session's state. Caps Lock is a lock and not a key held,
 * and is left out. */
static void seed_held_keys(App *a)
{
	for (unsigned short code = 0; code < sizeof MAC_KEYS; code++) {
		const FnlKey k = key_from_code(code);
		if (k == FNL_KEY_UNKNOWN || code == KC_CAPS_LOCK)
			continue;
		if (CGEventSourceKeyState(kCGEventSourceStateCombinedSessionState,
								  code))
			app_key_seed(a, k);
	}
}

/* ---- units -----------------------------------------------------------------
 *
 * AppKit speaks points with the backing store's scale beside them, 1 or 2;
 * the library speaks its own points at a scale in 120ths. Without an
 * override the two points are one: the scale is the backing's. With one,
 * the window's pixels stay what AppKit gave and the library's points are
 * those pixels at the override, as on Win32 -- so every figure crossing the
 * seam goes through these two. */
static int resolve_scale120(const App *a, double backing)
{
	if (a->scale_override120 > 0)
		return a->scale_override120;
	return clamp_scale120((int)(backing * 120.0 + 0.5));
}

/* A backing that changed, as AppKit says it: once for the view and once for
 * the window for one change, and for a colour space's change as well. The
 * scale is answered (FnlBackendVtbl::update_scale, which a caller's
 * override also calls and which always publishes) where the factor moved,
 * and not twice for one move. */
static void backing_changed(App *a)
{
	const double b = WIN(a->backend_state).backingScaleFactor;
	if (b > 0.0 && b == a->backend_state->backing)
		return;
	BACKEND(a)->update_scale(a);
}

/* AppKit points to the library's, unrounded. */
static double to_pt(const App *a, double v)
{
	return v * a->backend_state->backing * 120.0 / want_s120(a);
}

/* And back. */
static double from_pt(const App *a, double v)
{
	return v * want_s120(a) / (a->backend_state->backing * 120.0);
}

/* What the window server takes of a window's side and of its place, by
 * AppKit's reference (setFrame:display:): what it makes of more is not said,
 * and a caller may ask for a window as large as a picture it was handed. */
#define WIN_SIDE_MAX 10000.0
#define WIN_AT_MAX 16000.0

static CGFloat held(CGFloat v, CGFloat lo, CGFloat hi)
{
	return fmin(fmax(v, lo), hi);
}

/* Where an event landed, in the library's window points: the view is
 * flipped, so y counts down from the top as the library's does. */
static NSPoint event_pt(const App *a, NSEvent *e)
{
	const NSPoint v = [VIEW(a->backend_state) convertPoint:e.locationInWindow
										 fromView:nil];
	return NSMakePoint(to_pt(a, v.x), to_pt(a, v.y));
}

/* The window server's clock, in milliseconds: what a double click on the bar
 * is measured on. Since boot, so it wraps after 49 days, which a difference
 * of two takes no notice of. */
static uint32_t event_ms(NSEvent *e)
{
	return (uint32_t)(uint64_t)(e.timestamp * 1000.0);
}

/* ---- publishing to the render thread ------------------------------------- */

/* The display a screen shows, which outlives the NSScreen object for it. */
static uint32_t screen_id(NSScreen *s)
{
	NSNumber *num = s.deviceDescription[@"NSScreenNumber"];
	return num ? num.unsignedIntValue : 0;
}

/* The screens by AppKit's names for them, in NSScreen.screens' order. A
 * name two screens share -- two monitors of one model -- is told apart by
 * its count, "DELL U2720Q (2)", or a move to it by name could not say
 * which. Each name asked of AppKit once: localizedName is made afresh on
 * every read, and the count compares each with those before it. */
static int screens_named(NSArray<NSScreen *> *screens,
						 char (*names)[OUTPUT_NAME_MAX], int max)
{
	int n = screens.count < (NSUInteger)max ? (int)screens.count : max;
	if (n > OUTPUTS_MAX)
		n = OUTPUTS_MAX;
	NSString *said[OUTPUTS_MAX];
	for (int i = 0; i < n; i++)
		said[i] = screens[i].localizedName;
	for (int i = 0; i < n; i++) {
		NSString *ln = said[i];
		const char *u = ln ? ln.UTF8String : NULL;
		int same = 0;
		for (int j = 0; j < i && ln; j++)
			if ([said[j] isEqualToString:ln])
				same++;
		if (same)
			snprintf(names[i], OUTPUT_NAME_MAX, "%s (%d)", u ? u : "",
					 same + 1);
		else
			snprintf(names[i], OUTPUT_NAME_MAX, "%s", u ? u : "");
		text_one_line(names[i], '?');
	}
	return n;
}

/* The screen the window is on, its name, and the room on it -- the visible
 * frame, which leaves out the menu bar and the Dock, as Win32's work area
 * leaves out the taskbar. `force` re-reads an unchanged screen, which a
 * scale or a Dock that moved needs. */
static void publish_output(App *a, bool force)
{
	struct BackendState *p = a->backend_state;
	NSScreen *s = WIN(p).screen;
	if (!s)
		return;
	const uint32_t id = screen_id(s);
	if (id == p->display && !force)
		return;
	p->display = id;

	/* The output is published under its name in the list, a shared one's
	 * count included, which is the name cocoa_set_output() matches. */
	NSArray<NSScreen *> *screens = NSScreen.screens;
	char names[OUTPUTS_MAX][OUTPUT_NAME_MAX];
	const int n = screens_named(screens, names, OUTPUTS_MAX);
	int cur = -1;
	for (int i = 0; i < n && cur < 0; i++)
		if (screen_id(screens[i]) == id)
			cur = i;

	const NSRect vis = s.visibleFrame;
	const int w_pt = (int)(to_pt(a, vis.size.width) + 0.5);
	const int h_pt = (int)(to_pt(a, vis.size.height) + 0.5);
	const char *name = s.localizedName.UTF8String;
	app_publish_output(a, cur >= 0 ? names[cur] : (name ? name : ""), w_pt,
					   h_pt);

	/* How far above SDR white the screen can show: the panel's potential
	 * headroom, which the renderer reads to decide whether to present in it
	 * (device.m's choose_colour). The potential and not the moment's --
	 * another window's EDR use moves the current one about, and macOS
	 * compresses what is above the headroom it grants. */
	const CGFloat peak =
		s.maximumPotentialExtendedDynamicRangeColorComponentValue;
	app_publish_peak(a, peak > 1.0 ? (float)peak : 1.0f);
	/* AppKit counts in SDR white and gives no nits. A headroom is HDR that
	 * is on; none is a panel without it or an external one with HDR off in
	 * the settings, which AppKit does not tell apart. */
	FnlOutputHdr h;
	app_output_hdr_unknown(&h);
	h.capable  = peak > 1.0 ? FNL_ANSWER_YES : FNL_ANSWER_UNKNOWN;
	h.enabled  = peak > 1.0 ? FNL_ANSWER_YES : FNL_ANSWER_NO;
	h.headroom = peak > 1.0 ? (float)peak : 1.0f;
	app_publish_output_hdr(a, &h);

	/* The mode's own interval where the screen names one: maximumFramesPer
	 * Second is the panel's maximum, and a fixed mode below it (a 60 Hz
	 * choice on a 120 Hz panel, a 4K30 one) would have the loop spacing on
	 * a rate the display does not run. On a variable-rate panel the
	 * granularity is only the step a longer frame ends on, finer than any
	 * refresh, and the shortest refresh is the interval. The maximum is the
	 * fallback, and neither leaves the period the loop measures. */
	const NSTimeInterval step =
		fmax(s.displayUpdateGranularity, s.minimumRefreshInterval);
	const NSInteger fps       = s.maximumFramesPerSecond;
	unsigned int mhz          = 0;
	if (step > 0.0)
		mhz = (unsigned int)(1.0 / step * 1000.0 + 0.5);
	else if (fps > 0)
		mhz = (unsigned int)fps * 1000u;
	app_publish_refresh(a, mhz);

	/* The titlebar's output box follows the window from here. */
	app_publish_outputs(a, names, n, cur);
}

/* The window's size and state as AppKit has them now. Called from every
 * delegate message that moves either.
 *
 * A miniaturized window has no size, and zero is how the frame loop is told
 * to idle, as on Win32. The size comes from the view's bounds, in the
 * library's points rounded once from pixels: px_to_pt() of what the frame
 * will draw, so a size asked for reads back as itself. */
static void publish_size(App *a)
{
	struct BackendState *p = a->backend_state;
	NSWindow *w = WIN(p);
	if (w.miniaturized) {
		app_publish_hidden(a);
		return;
	}
	const int s120 = resolve_scale120(a, p->backing);
	const NSRect b = VIEW(p).bounds;
	const int w_px = (int)(b.size.width * p->backing + 0.5);
	const int h_px = (int)(b.size.height * p->backing + 0.5);
	if (w_px <= 0 || h_px <= 0)
		return;
	/* isZoomed compares the frame with the standard one, which a
	 * fullscreen window also fills. */
	a->is_maximized = !a->is_fullscreen && w.zoomed;
	app_publish_size(a, px_to_pt(w_px, s120), px_to_pt(h_px, s120), s120);
	publish_output(a, false);
}

/* Anywhere a frame could go, for the render thread's window_on_screen: not
 * miniaturized, not hidden with the application, and ordered in. The latter
 * two have no reason of their own: Command-H puts every window away at once
 * and miniaturizes none. */
static void publish_on_screen(App *a)
{
	NSWindow *w = WIN(a->backend_state);
	FnlHiddenReason why = FNL_HIDDEN_NONE;
	if (w.miniaturized)
		why = FNL_HIDDEN_MINIMIZED;
	else if (!w.visible || NSApp.hidden)
		why = FNL_HIDDEN_UNKNOWN;
	fnl_atomic_store_u32(&a->backend_state->hidden, (uint32_t)why);
}

/* ---- the size floor --------------------------------------------------------
 * Held on the library's own resize, which never goes below it, and once
 * after anything else -- a size the caller asked for is already above it
 * (app_request_size()), so what is left is a floor that rose past the
 * window, which apply_size_bounds() grows it back from. */
static NSSize floor_size(const App *a)
{
	int min_w, min_h;
	deco_min_window(a, a->is_fullscreen, &min_w, &min_h);
	return NSMakeSize(ceil(from_pt(a, min_w)), ceil(from_pt(a, min_h)));
}

/* And told to the window, for AppKit's own edge resize, which a resizable
 * borderless window has beside the library's and which holds minSize and
 * nothing else: a drag the harness posted at the corner took the window
 * to 43 points wide (macOS 26.7.1). Again whenever the floor moves, and
 * with the scale it is in Cocoa points of. */
static void hold_floor(App *a)
{
	/* Not while fullscreen: the minimum there is the library's 1x1, and
	 * AppKit's own edge resize would then take the window below the floor
	 * for the rest of its life. What minSize held before stands, and the
	 * exit from fullscreen holds the floor again. */
	if (a->is_fullscreen)
		return;
	WIN(a->backend_state).minSize = floor_size(a);
}

static void cocoa_cursor_changed(App *a);

/* ---- pointer capture ------------------------------------------------------
 *
 * The cursor detached from the mouse and hidden: it stays where the click
 * left it, and the movement arrives as the events' deltas. The capture is
 * the library's and lasts until F9; the detachment is the desktop's and is
 * handed back whenever this window is not the key one. NSCursor's hide is a
 * counter, which cursor_hidden keeps balanced. */
static void capture_apply(struct BackendState *p, bool on)
{
	if (on == p->cursor_hidden)
		return;
	CGAssociateMouseAndMouseCursorPosition(on ? false : true);
	if (on)
		[NSCursor hide];
	else
		[NSCursor unhide];
	p->cursor_hidden = on;
	if (!on)
		p->warp_dx = p->warp_dy = 0.0;
}

/* A place on the main display's coordinates, whose origin is its top left,
 * which is how CoreGraphics is told a cursor's: of a point on AppKit's
 * screen, and of one in the window. */
static CGPoint display_pt(NSPoint on_screen)
{
	const CGFloat top = NSScreen.screens.firstObject.frame.size.height;
	return CGPointMake(on_screen.x, top - on_screen.y);
}

static CGPoint cursor_place(const App *a, double x_pt, double y_pt)
{
	const struct BackendState *p = a->backend_state;
	const NSPoint in_view = NSMakePoint(from_pt(a, x_pt), from_pt(a, y_pt));
	const NSPoint in_win = [VIEW(p) convertPoint:in_view toView:nil];
	return display_pt([WIN(p) convertPointToScreen:in_win]);
}

/* The reticle's place in the window, in the library's points. */
static void reticle_pt(const App *a, double *x_pt, double *y_pt)
{
	int cx, cy;
	app_content_px_rect(a, &cx, &cy, NULL, NULL);
	const int s120 = want_s120(a);
	*x_pt = px_to_ptf(cx + a->cur_px, s120);
	*y_pt = px_to_ptf(cy + a->cur_py, s120);
}

/* A captured pointer's cursor is hidden and stands still, and a click goes
 * to whatever lies under it all the same: one that stands outside the
 * content -- the focus came back with it over another program, the window
 * moved or shrank from under it -- is put where the reticle is. The next
 * move's deltas then have the warp's distance in them, which
 * pointer_relative() takes out. */
static void capture_hold(App *a)
{
	struct BackendState *p = a->backend_state;
	@autoreleasepool {
		const NSPoint m = WIN(p).mouseLocationOutsideOfEventStream;
		if (NSPointInRect([VIEW(p) convertPoint:m fromView:nil],
						  VIEW(p).bounds))
			return;
		double x_pt, y_pt;
		reticle_pt(a, &x_pt, &y_pt);
		const CGPoint from = display_pt(NSEvent.mouseLocation);
		const CGPoint to   = cursor_place(a, x_pt, y_pt);
		CGWarpMouseCursorPosition(to);
		/* Attached again, which ends the moment a warp suppresses the
		 * mouse's events for, and detached where it was. */
		CGAssociateMouseAndMouseCursorPosition(true);
		if (p->cursor_hidden)
			CGAssociateMouseAndMouseCursorPosition(false);
		p->warp_dx += to.x - from.x;
		p->warp_dy += to.y - from.y;
	}
}

static void cocoa_capture(App *a)
{
	struct BackendState *p = a->backend_state;
	if (a->pointer_captured)
		return;
	app_reticle_start(a);
	a->pointer_captured = true;
	if (WIN(p).keyWindow) {
		capture_hold(a);
		capture_apply(p, true);
	}
	app_reticle_publish(a);
}

/* The desktop cursor comes back where the reticle is, in the shape it has
 * there: one set during the capture was not shown. */
static void cocoa_release(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!a->pointer_captured)
		return;
	@autoreleasepool {
		double x_pt, y_pt;
		reticle_pt(a, &x_pt, &y_pt);
		if (p->cursor_hidden)
			CGWarpMouseCursorPosition(cursor_place(a, x_pt, y_pt));
		capture_apply(p, false);
		a->pointer_captured = false;
		a->ptr_x = x_pt;
		a->ptr_y = y_pt;
		app_reticle_publish(a);
		p->cursor_kind = -1;
		cocoa_cursor_changed(a);
	}
}

/* ---- the pointer's shape ------------------------------------------------- */

static NSCursor *caller_cursor(FnlCursor c)
{
	switch (c) {
	case FNL_CURSOR_TEXT:        return NSCursor.IBeamCursor;
	case FNL_CURSOR_POINTER:     return NSCursor.pointingHandCursor;
	case FNL_CURSOR_CROSSHAIR:   return NSCursor.crosshairCursor;
	/* No four-way arrow among AppKit's; the open hand is what a Mac drags
	 * a thing about with. */
	case FNL_CURSOR_MOVE:        return NSCursor.openHandCursor;
	case FNL_CURSOR_EW_RESIZE:   return NSCursor.resizeLeftRightCursor;
	case FNL_CURSOR_NS_RESIZE:   return NSCursor.resizeUpDownCursor;
	case FNL_CURSOR_NOT_ALLOWED: return NSCursor.operationNotAllowedCursor;
	/* AppKit's own wait is the spinning wheel the window server puts up
	 * over an application that stops answering, and is not one to set. */
	case FNL_CURSOR_WAIT:
	case FNL_CURSOR_DEFAULT:
	default:                     return NSCursor.arrowCursor;
	}
}

/* What macOS added after the oldest this targets, asked of the class or the
 * object rather than through @available: that is a call into clang's own
 * Darwin runtime (__isPlatformVersionAtLeast), which the Linux toolchain the
 * tree is built with does not have. The warning about an unguarded call is
 * off for exactly the lines the question guards. */
#define FNL_NEWER_API_BEGIN                                                   \
	_Pragma("clang diagnostic push")                                          \
	_Pragma("clang diagnostic ignored \"-Wunguarded-availability-new\"")
#define FNL_NEWER_API_END _Pragma("clang diagnostic pop")

/* A resize edge's arrows: AppKit's own frame cursors from macOS 15, and
 * before that the two straight ones, the diagonals as the nearer of them. */
static NSCursor *edge_cursor(Edge e)
{
	FNL_NEWER_API_BEGIN
	if ([NSCursor respondsToSelector:
					  @selector(frameResizeCursorFromPosition:inDirections:)]) {
		NSCursorFrameResizePosition pos;
		switch (e) {
		case EDGE_T:  pos = NSCursorFrameResizePositionTop;         break;
		case EDGE_B:  pos = NSCursorFrameResizePositionBottom;      break;
		case EDGE_L:  pos = NSCursorFrameResizePositionLeft;        break;
		case EDGE_R:  pos = NSCursorFrameResizePositionRight;       break;
		case EDGE_TL: pos = NSCursorFrameResizePositionTopLeft;     break;
		case EDGE_TR: pos = NSCursorFrameResizePositionTopRight;    break;
		case EDGE_BL: pos = NSCursorFrameResizePositionBottomLeft;  break;
		case EDGE_BR: pos = NSCursorFrameResizePositionBottomRight; break;
		default:      return NSCursor.arrowCursor;
		}
		return [NSCursor frameResizeCursorFromPosition:pos
			inDirections:NSCursorFrameResizeDirectionsAll];
	}
	FNL_NEWER_API_END
	return e == EDGE_T || e == EDGE_B ? NSCursor.resizeUpDownCursor
									  : NSCursor.resizeLeftRightCursor;
}

/* App::cursor_image as an NSCursor: the pixels in a bitmap rep tagged sRGB,
 * the caller's colour space, premultiplied as CursorImage is and as a rep is
 * unless told otherwise, and an NSImage of the size in points that
 * `scale120` makes of them, so AppKit draws the rep at the backing's scale
 * and the picture is the same size on every display and sharp on the one it
 * was drawn for -- as the compositor does on Wayland. The hot spot is in
 * the image's points from its top left, which is NSCursor's.
 *
 * Made once per image; nil where AppKit made none, and the shape is shown
 * instead. A cursor replaced is handed back through *old, to be let go once
 * another is set. */
static NSCursor *image_cursor(App *a, NSCursor *__strong *old)
{
	struct BackendState *p = a->backend_state;
	const CursorImage *img = a->cursor_image;
	*old                   = nil;
	if (p->image_cursor && p->image_cursor_gen == a->cursor_image_gen)
		return (__bridge NSCursor *)p->image_cursor;
	if (p->image_cursor) {
		*old            = CFBridgingRelease(p->image_cursor);
		p->image_cursor = NULL;
	}
	if (p->image_failed_gen == a->cursor_image_gen)
		return nil;

	NSCursor *cur = nil;
	NSBitmapImageRep *rep =
		FNL_FAULT("cocoa-no-cursor-image")
			? nil
			: [[NSBitmapImageRep alloc]
				  initWithBitmapDataPlanes:NULL
								pixelsWide:img->w
								pixelsHigh:img->h
							 bitsPerSample:8
						   samplesPerPixel:4
								  hasAlpha:YES
								  isPlanar:NO
							colorSpaceName:NSDeviceRGBColorSpace
							   bytesPerRow:img->w * 4
							  bitsPerPixel:32];
	unsigned char *out = rep.bitmapData;
	if (out) {
		const size_t n = (size_t)img->w * (size_t)img->h;
		for (size_t i = 0; i < n; i++) {
			const uint32_t px = img->px[i];
			out[i * 4u + 0u]  = (unsigned char)(px >> 16);
			out[i * 4u + 1u]  = (unsigned char)(px >> 8);
			out[i * 4u + 2u]  = (unsigned char)px;
			out[i * 4u + 3u]  = (unsigned char)(px >> 24);
		}
		/* Tagged once filled: the retagged rep is a copy, and a device
		 * space left in place would be the display's, not sRGB. */
		NSBitmapImageRep *srgb = [rep bitmapImageRepByRetaggingWithColorSpace:
										  NSColorSpace.sRGBColorSpace];
		if (srgb)
			rep = srgb;
		const double k = 120.0 / (double)img->scale120;
		NSImage *im    = [[NSImage alloc]
			   initWithSize:NSMakeSize(img->w * k, img->h * k)];
		[im addRepresentation:rep];
		cur = [[NSCursor alloc]
			initWithImage:im
				  hotSpot:NSMakePoint(img->hot_x * k, img->hot_y * k)];
	}
	if (!cur) {
		p->image_failed_gen = a->cursor_image_gen;
		fnl_log(FNL_LOG_WARN, "Cocoa: no cursor made from the cursor image; "
							  "the shape instead");
		return nil;
	}
	p->image_cursor     = (void *)CFBridgingRetain(cur);
	p->image_cursor_gen = a->cursor_image_gen;
	return cur;
}

/* The cursor with no picture: a transparent 16x16 image, made once and kept.
 * AppKit names no invisible cursor, and a capture's counter is not the
 * caller's to hold. */
static NSCursor *invisible_cursor(void)
{
	static NSCursor *cur;
	if (cur)
		return cur;
	NSBitmapImageRep *rep =
		[[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
												pixelsWide:16
											   pixelsHigh:16
											bitsPerSample:8
										  samplesPerPixel:4
												 hasAlpha:YES
												 isPlanar:NO
										   colorSpaceName:NSDeviceRGBColorSpace
											  bytesPerRow:16 * 4
											 bitsPerPixel:32];
	if (rep.bitmapData)
		memset(rep.bitmapData, 0, 16 * 4 * 16);
	NSImage *im = [[NSImage alloc] initWithSize:NSMakeSize(16.0, 16.0)];
	if (rep)
		[im addRepresentation:rep];
	cur = [[NSCursor alloc] initWithImage:im hotSpot:NSZeroPoint];
	return cur ? cur : NSCursor.arrowCursor;
}

/* Put up what deco_cursor() says for the zone under the pointer, and keep it
 * there: -[NSCursor set] is a cursor update the window server answers, and a
 * pointer crossing the window makes a motion event after another for a shape
 * that changed once. A capture's hidden pointer is its counter's
 * (capture_apply); the caller's own request (fnl_set_cursor_hidden) is the
 * invisible cursor over its area, and the shape comes back with the clear. */
static void cursor_apply(App *a, Zone z, Edge edge)
{
	struct BackendState *p = a->backend_state;
	const DecoCursor c = deco_cursor(a, z, edge);
	if (c.kind == DECO_CURSOR_HIDDEN && a->pointer_captured)
		return;
	/* The image's generation is a part of what was set, so a new image
	 * under a pointer that stands still is still sent. */
	const uint32_t gen = c.image ? a->cursor_image_gen : 0;
	if (p->cursor_kind == (int)c.kind && p->cursor_shape == (int)c.shape &&
		p->cursor_edge == (int)c.edge && p->cursor_image_set == gen)
		return;
	NSCursor *old = nil;
	NSCursor *pic = c.image ? image_cursor(a, &old) : nil;
	p->cursor_kind      = (int)c.kind;
	p->cursor_shape     = (int)c.shape;
	p->cursor_edge      = (int)c.edge;
	p->cursor_image_set = gen;
	if (c.kind == DECO_CURSOR_HIDDEN)
		[invisible_cursor() set];
	else
		[(pic                            ? pic
		  : c.kind == DECO_CURSOR_EDGE ? edge_cursor(c.edge)
									   : caller_cursor(c.shape)) set];
	/* Let go after the set: the one replaced may be the cursor up. */
	old = nil;
}

/* ---- the pointer --------------------------------------------------------- */

/* The pointer is here, in window points: the event, the hover, the drag a
 * held press on the bar may become, and the shape. */
static void pointer_at(App *a, NSPoint pt)
{
	a->ptr_x = pt.x;
	a->ptr_y = pt.y;
	app_pointer_motion(a, pt.x, pt.y);
	Edge edge;
	const Zone z = deco_pointer_at(a, pt.x, pt.y, &edge);
	deco_drag(a, pt.x, pt.y);
	cursor_apply(a, z, edge);
}

/* A captured pointer's movement: the event's deltas, AppKit points, which
 * the reticle takes in pixels and the caller in the library's points. */
static void pointer_relative(App *a, NSEvent *e)
{
	struct BackendState *p = a->backend_state;
	const double dx = to_pt(a, e.deltaX - p->warp_dx);
	const double dy = to_pt(a, e.deltaY - p->warp_dy);
	p->warp_dx = p->warp_dy = 0.0;
	if (dx == 0.0 && dy == 0.0)
		return;
	const int s120 = want_s120(a);
	app_reticle_move(a, pt_to_pxf(dx, s120), pt_to_pxf(dy, s120));
	app_pointer_relative(a, dx, dy);
}

/* The press this window holds while the left button is down. AppKit's own
 * drag is handed it a turn or more after the mouse-down, and the event the
 * view was given may be gone by then: performWindowDragWithEvent: retains
 * it, and one not owned here faulted on a freed event once the pool had
 * drained it (EXC_BAD_ACCESS in objc_retain, from cocoa_begin_move()). So
 * the window owns it until the button comes up. */
static void left_down_set(struct BackendState *p, NSEvent *e)
{
	if (p->left_down)
		CFBridgingRelease(p->left_down);
	p->left_down = e ? (void *)CFBridgingRetain(e) : NULL;
}

/* The left button came up somewhere the view was not told: AppKit's window
 * drag and the resize below both keep the release, and the caller saw the
 * press. BackendState::left_down is that press, for a move asked for after it
 * was dispatched (fnl_begin_move() from a callback, drained a turn later). */
static void left_release(App *a, NSPoint pt)
{
	struct BackendState *p = a->backend_state;
	if (!p || !p->left_held)
		return;
	p->left_held = false;
	left_down_set(p, nil);
	app_pointer_button(a, FNL_BUTTON_LEFT, false, pt.x, pt.y,
					   (uint32_t)(uint64_t)(NSProcessInfo.processInfo
												.systemUptime * 1000.0));
}

/* ---- the pen ---------------------------------------------------------------
 *
 * A tablet's pen arrives on the mouse events the view already takes, its
 * readings on those whose subtype is a tablet point, and AppKit has moved the
 * pointer with it: the pointer calls stay as they are, the pen being the
 * caller's pointer, and app_pen() goes beside each. The tip is the left
 * button and the barrel's switches what the tablet's driver makes of them,
 * so the flags are read from the event's own mask and not from the button
 * it came as. A tablet that makes no mouse events for a reading sends a
 * bare tablet point, which is the pen's reading alone (tabletPoint:).
 *
 * Proximity -- in range or out, and which end -- is an event of its own or
 * a mouse event's subtype, and is read in the pump (pen_proximity()): one
 * with no window goes to no view. The device, not a window, is in range,
 * and FnlPenEvent names no pen, so one is followed at a time: the
 * process's, on the main thread. */

/* In range, as the last reading said, and on which window: forgotten when
 * that window closes (cocoa_close()), so a window named here is open. */
static bool pen_in;
static App *pen_app;
/* What came into range: the eraser end, or a puck, which is a mouse that
 * happens to be on a tablet and no pen. */
static bool pen_eraser;
static bool pen_puck;

/* A mouse event that carries a pen's reading. Only a mouse event's subtype
 * may be read, which every caller's is. */
static bool pen_point(NSEvent *e)
{
	return !pen_puck && e.subtype == NSEventSubtypeTabletPoint;
}

/* The reading beside the pointer's call for the same event: AppKit's tilt
 * is -1 to 1 each way, which is the full 90 degrees, and its y counts up as
 * AppKit's other axes do, away from the hand -- Apple's reference says the
 * reverse, and tablets do not follow it (DESIGN *Touch and pen*). Taken
 * from 0, so an upright pen's is not -0. */
static void pen_report(App *a, NSEvent *e, NSPoint pt)
{
	const NSUInteger m = e.buttonMask;
	uint32_t f         = FNL_PEN_IN_RANGE;
	if (m & NSEventButtonMaskPenTip)
		f |= FNL_PEN_TIP;
	if (m & NSEventButtonMaskPenLowerSide)
		f |= FNL_PEN_BARREL_1;
	if (m & NSEventButtonMaskPenUpperSide)
		f |= FNL_PEN_BARREL_2;
	if (pen_eraser)
		f |= FNL_PEN_ERASER;
	const NSPoint tilt = e.tilt;
	/* Over another window now: the one it was over hears it leave, as
	 * proximity's end would tell it (pen_proximity()). */
	if (pen_in && pen_app && pen_app != a && pen_app->backend_state) {
		app_input_age(pen_app, -1.0);
		app_pen(pen_app, pen_app->ptr_x, pen_app->ptr_y, 0.0f, 0.0f, 0.0f,
				pen_eraser ? FNL_PEN_ERASER : 0u);
	}
	pen_in  = true;
	pen_app = a;
	app_pen(a, pt.x, pt.y, e.pressure, (float)(tilt.x * 90.0),
			(float)(0.0 - tilt.y * 90.0), f);
}

/* ---- the view --------------------------------------------------------------
 *
 * The window's whole content, hosting the CAMetalLayer the frame goes into,
 * flipped so that y counts down, and the first responder: every event the
 * window takes comes through here. The layer is handed to the view rather
 * than made by it on demand, which AppKit does only once the view is in a
 * window and on screen -- and the bridges want it at open. */

@implementation FnlCocoaView

- (BOOL)isFlipped                 { return YES; }
- (BOOL)acceptsFirstResponder     { return YES; }
- (BOOL)mouseDownCanMoveWindow    { return NO; }

/* The first click on a window that is not in front is the bar's, where the
 * system's own bar would have taken it, or a claim's (fnl_claim()), which is
 * a control -- and not the content's, where it would take the pointer before
 * the window was even in front. */
- (BOOL)acceptsFirstMouse:(NSEvent *)e
{
	if (!app)
		return NO;
	const NSPoint pt = event_pt(app, e);
	Edge edge;
	return deco_hit(app, pt.x, pt.y, &edge) != ZONE_CONTENT;
}

/* The area is this view's the while it has an App: AppKit routes enter and
 * exit through it, and their handlers read the App. A view outliving its
 * App -- the window is on its way out -- gets none. */
- (void)updateTrackingAreas
{
	if (tracking) {
		[self removeTrackingArea:tracking];
		tracking = nil;
	}
	if (app) {
		tracking = [[NSTrackingArea alloc]
			initWithRect:NSZeroRect
				 options:NSTrackingMouseEnteredAndExited |
						 NSTrackingMouseMoved | NSTrackingActiveAlways |
						 NSTrackingInVisibleRect
				   owner:self
				userInfo:nil];
		[self addTrackingArea:tracking];
	}
	[super updateTrackingAreas];
}

/* The window is going. Its orderOut makes AppKit an exit to route, which
 * the dequeue monitor may deliver on the next run -- after this App is
 * gone -- so the area that would take it goes here, before the window,
 * and the App with it: a late event is a no-op and not a read of a freed
 * App (the bench's repeats, three lifetimes in one process, faulted in
 * mouseExited: here). */
- (void)detach
{
	if (tracking) {
		[self removeTrackingArea:tracking];
		tracking = nil;
	}
	app = NULL;
}

- (void)viewDidChangeBackingProperties
{
	[super viewDidChangeBackingProperties];
	if (app && app->backend_state)
		backing_changed(app);
}

/* ---- the pointer --------------------------------------------------------- */

- (void)pointer:(NSEvent *)e
{
	if (!app)
		return;
	if (pen_point(e))
		pen_report(app, e, event_pt(app, e));
	if (!app->pointer_captured)
		pointer_at(app, event_pt(app, e));
	/* The tracking area is active always, so moves go on arriving at a
	 * window without the focus, whose capture is suspended: the pointer is
	 * the desktop's then, and its movement no turn of the caller's view. */
	else if (app->backend_state->cursor_hidden)
		pointer_relative(app, e);
}

/* A move with no button down, so a release kept from the view is owed. A
 * drag is not one: the press it carries is the one a move is handed.
 *
 * A move comes here by two ways, to the tracking area's owner and to the key
 * window's first responder (acceptsMouseMovedEvents), and this view is both:
 * each brings what the other does not -- the area a window without the
 * focus, the window a capture whose cursor stands outside it -- and one that
 * came by both is one event, whose deltas a captured pointer would turn the
 * view by twice. */
- (void)mouseMoved:(NSEvent *)e
{
	if (!app || (e.timestamp > 0.0 && e.timestamp == last_move))
		return;
	last_move = e.timestamp;
	if (app->pointer_captured) {
		[self pointer:e];
		return;
	}
	/* The point is only worked out for a release that is owed: a move is
	 * the commonest event there is, and -pointer: works it out again. */
	if (app->backend_state->left_held)
		left_release(app, event_pt(app, e));
	/* The key window is sent moves from anywhere on the screen, and one
	 * outside the view is no motion of the window's: deco_hit() would read
	 * it as a resize edge. It is the crossing, though, where the tracking
	 * area said none: an area is made anew with the window's size, and says
	 * nothing of a pointer that was over it already or was left outside. */
	if (!NSPointInRect([self convertPoint:e.locationInWindow fromView:nil],
					   self.bounds)) {
		if (app->ptr_in)
			[self mouseExited:e];
		return;
	}
	/* Nor is a move over another window that lies on top of this one, which
	 * the window server is asked about after an exit alone. */
	if (!app->ptr_in) {
		if ([NSWindow windowNumberAtPoint:NSEvent.mouseLocation
				belowWindowWithWindowNumber:0] != self.window.windowNumber)
			return;
		[self mouseEntered:e];
	}
	[self pointer:e];
}

- (void)mouseDragged:(NSEvent *)e      { [self pointer:e]; }
- (void)rightMouseDragged:(NSEvent *)e { [self pointer:e]; }
- (void)otherMouseDragged:(NSEvent *)e { [self pointer:e]; }

- (void)mouseEntered:(NSEvent *)e
{
	if (!app)
		return;
	/* Under a capture suspended with the focus: kept, at the event's own
	 * place, and what came of it told as the capture ends. */
	if (app->pointer_captured) {
		const NSPoint pt = event_pt(app, e);
		app_pointer_presence(app, true, pt.x, pt.y);
		return;
	}
	/* A caller should hear where: a hover that waits for the pointer to
	 * move again is stale for one that enters and stops. The tracking area
	 * brings both edges, and app_pointer_presence() is what turns them into
	 * the caller's FNL_EVENT_ENTER and FNL_EVENT_LEAVE.
	 *
	 * The cursor is the process's and not the window's, so what is up is
	 * not what cursor_apply() last sent for this one: another window, or
	 * the desktop, has set its own since. */
	app->backend_state->cursor_kind = -1;
	pointer_at(app, event_pt(app, e));
	app_pointer_presence(app, true, app->ptr_x, app->ptr_y);
}

- (void)mouseExited:(NSEvent *)e
{
	if (!app)
		return;
	if (app->pointer_captured) { /* as in mouseEntered: */
		const NSPoint pt = event_pt(app, e);
		app_pointer_presence(app, false, pt.x, pt.y);
		return;
	}
	deco_release(app);              /* the press is someone else's now */
	app_pointer_presence(app, false, app->ptr_x, app->ptr_y);
	/* A pen that hovers on to another program's window leaves this one's
	 * range with the pointer. One pressed keeps its window, as the button
	 * it is does. */
	if (pen_in && pen_app == app && !NSEvent.pressedMouseButtons) {
		pen_in  = false;
		pen_app = NULL;
		app_input_age(app, -1.0);
		app_pen(app, app->ptr_x, app->ptr_y, 0.0f, 0.0f, 0.0f,
				pen_eraser ? FNL_PEN_ERASER : 0u);
	}
}

- (void)button:(FnlButton)b pressed:(bool)down event:(NSEvent *)e
{
	if (!app)
		return;
	const NSPoint pt = event_pt(app, e);
	if (b == FNL_BUTTON_LEFT && app->backend_state) {
		app->backend_state->left_held = down;
		left_down_set(app->backend_state, down ? e : nil);
	}
	if (!app->pointer_captured) {
		app->ptr_x = pt.x;
		app->ptr_y = pt.y;
	}
	if (pen_point(e))
		pen_report(app, e, pt);
	app_pointer_button(app, b, down, pt.x, pt.y, event_ms(e));
}

/* A pen's event that is no FnlButton -- a barrel switch the tablet's driver
 * made a fourth button -- is still a reading, its flags the switch's. */
- (void)pen:(NSEvent *)e
{
	if (app && pen_point(e))
		pen_report(app, e, event_pt(app, e));
}

/* A reading the tablet sent with no mouse event: the pen's alone, the
 * pointer having had no move to make of it. */
- (void)tabletPoint:(NSEvent *)e
{
	if (app && !pen_puck)
		pen_report(app, e, event_pt(app, e));
}

- (void)mouseDown:(NSEvent *)e
{
	[self button:FNL_BUTTON_LEFT pressed:true event:e];
}

- (void)mouseUp:(NSEvent *)e
{
	[self button:FNL_BUTTON_LEFT pressed:false event:e];
}

- (void)rightMouseDown:(NSEvent *)e
{
	[self button:FNL_BUTTON_RIGHT pressed:true event:e];
}

- (void)rightMouseUp:(NSEvent *)e
{
	[self button:FNL_BUTTON_RIGHT pressed:false event:e];
}

/* The middle button is 2; AppKit numbers the rest on from there, and they
 * have no FnlButton. */
- (void)otherMouseDown:(NSEvent *)e
{
	if (e.buttonNumber == 2)
		[self button:FNL_BUTTON_MIDDLE pressed:true event:e];
	else
		[self pen:e];
}

- (void)otherMouseUp:(NSEvent *)e
{
	if (e.buttonNumber == 2)
		[self button:FNL_BUTTON_MIDDLE pressed:false event:e];
	else
		[self pen:e];
}

/* In notches, positive down and to the right (fenestal.h), whichever way the
 * user's natural scrolling has turned them. A wheel's click turned slowly is
 * a tenth of a line, and more the faster it is turned: whole notches of it,
 * away from zero, so that one click is one. A trackpad's deltas are points,
 * at Wayland's ten to the step. */
- (void)scrollWheel:(NSEvent *)e
{
	if (!app)
		return;
	double dx = -e.scrollingDeltaX, dy = -e.scrollingDeltaY;
	if (e.hasPreciseScrollingDeltas) {
		dx /= 10.0;
		dy /= 10.0;
	} else {
		dx = dx > 0.0 ? ceil(dx) : floor(dx);
		dy = dy > 0.0 ? ceil(dy) : floor(dy);
	}
	if (dx == 0.0 && dy == 0.0)
		return;
	const NSPoint pt = app->pointer_captured
						   ? NSMakePoint(app->ptr_x, app->ptr_y)
						   : event_pt(app, e);
	app_pointer_scroll(app, pt.x, pt.y, dx, dy);
}

/* ---- keys ---------------------------------------------------------------- */

/* A repeat is never a press: it reaches the caller only as the repeat a
 * text field asks for, which app_key_repeat() drops otherwise. The layout
 * is AppKit's, and is applied only in text entry: interpretKeyEvents is
 * what turns keys into insertText:, dead keys and an input method's
 * composition included, and outside text entry a key types nothing. Never
 * handed to super, whose answer to a key nobody wants is a beep.
 *
 * With a composition up the input method has the key first, and the caller
 * has it only where the method hands it back (doCommandBySelector:): the
 * Return that commits a composition is not the caller's Return, as Win32
 * drops VK_PROCESSKEY and Wayland's text-input delivers no key it took.
 * That includes the key that ends a dead key's composition. */
- (void)keyDown:(NSEvent *)e
{
	if (!app)
		return;
	const FnlKey k = key_from_code(e.keyCode);
	struct BackendState *p = app->backend_state;
	if (p->marked_len && (app_text_input(app) || ctl_fps_editing(app))) {
		p->key_handed_back = false;
		[self interpretKeyEvents:@[ e ]];
		/* Detached inside: the window went while the method had the key. */
		if (!app || !p->key_handed_back)
			return;
		if (e.ARepeat)
			app_key_repeat(app, k);
		else
			app_key(app, k, true);
		return;
	}
	if (e.ARepeat ? app_key_repeat(app, k) : app_key(app, k, true))
		[self interpretKeyEvents:@[ e ]];
}

/* Ctrl+Tab, Ctrl+Escape and Command+Period, which AppKit answers itself
 * where nobody claims them here, and never sends to keyDown:. */
- (BOOL)performKeyEquivalent:(NSEvent *)e
{
	const NSEventModifierFlags m = e.modifierFlags;
	const bool ours =
		((m & NSEventModifierFlagControl) &&
		 (e.keyCode == KC_TAB || e.keyCode == KC_ESCAPE)) ||
		((m & NSEventModifierFlagCommand) &&
		 [e.charactersIgnoringModifiers isEqualToString:@"."]);
	if (!app || !ours || e.type != NSEventTypeKeyDown ||
		!self.window.keyWindow)
		return [super performKeyEquivalent:e];
	[self keyDown:e];
	return YES;
}

- (void)keyUp:(NSEvent *)e
{
	if (!app)
		return;
	/* A key the input method took was never pressed to the caller, and its
	 * release is not the caller's either (keyDown:). */
	const FnlKey k = key_from_code(e.keyCode);
	if (fnl_key_down(app, k))
		app_key(app, k, false);
}

/* A modifier: down or up is in the flags that come with it. Caps Lock
 * reports the lock and not the key, so each change is one press of it. */
- (void)flagsChanged:(NSEvent *)e
{
	if (!app)
		return;
	if (e.keyCode == KC_CAPS_LOCK) {
		app_key(app, FNL_KEY_CAPS_LOCK, true);
		app_key(app, FNL_KEY_CAPS_LOCK, false);
		return;
	}
	for (size_t i = 0; i < sizeof MODIFIERS / sizeof MODIFIERS[0]; i++) {
		if (MODIFIERS[i].code != e.keyCode)
			continue;
		const bool down = (e.modifierFlags & MODIFIERS[i].mask) != 0;
		if (down != fnl_key_down(app, MODIFIERS[i].key))
			app_key(app, MODIFIERS[i].key, down);
		return;
	}
}

/* ---- text: NSTextInputClient ----
 *
 * What interpretKeyEvents hands back. The library keeps no text of its own,
 * so the client is a sink: committed text goes out as FNL_EVENT_TEXT, the
 * marked text as the composition, and every editing command -- Return,
 * Backspace, the arrows -- is ignored here because the caller has already
 * had it as a key. */

static NSString *plain(id s)
{
	return [s isKindOfClass:NSAttributedString.class]
			   ? ((NSAttributedString *)s).string : (NSString *)s;
}

/* A composition still up is thrown away, as X11's and Wayland's are: the
 * input method is told, so it neither lingers on the caller's screen nor
 * commits into whatever takes the text next. */
static void compose_discard(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p->marked_len)
		return;
	[VIEW(p).inputContext discardMarkedText];
	p->marked_len = 0;
	app_compose_set(a, NULL);
}

- (void)insertText:(id)s replacementRange:(NSRange)r
{
	(void)r;
	/* Detached: the window is going, and AppKit may still message the input
	 * client as its context drops what was marked (see -detach). */
	if (!app)
		return;
	struct BackendState *p = app->backend_state;
	if (p->marked_len) {
		p->marked_len = 0;
		app_compose_set(app, NULL);
	}
	NSString *t = plain(s);
	/* A key with no binding comes here with the event's characters, and a
	 * function key's is one of AppKit's own private-use codes
	 * (NSF1FunctionKey and its neighbours, U+F700 to U+F8FF): a key the
	 * caller already has, and nothing typed. */
	if (t.length == 1) {
		const unichar ch = [t characterAtIndex:0];
		if (ch >= 0xF700 && ch <= 0xF8FF)
			return;
	}
	const char *u = t.UTF8String;
	if (u)
		app_text_utf8(app, u);
}

- (void)setMarkedText:(id)s selectedRange:(NSRange)sel
	 replacementRange:(NSRange)r
{
	(void)sel;
	(void)r;
	if (!app)
		return;
	NSString *t = plain(s);
	app->backend_state->marked_len = t.length;
	app_compose_set(app, t.length ? t.UTF8String : NULL);
}

- (void)unmarkText
{
	if (!app)
		return;
	app->backend_state->marked_len = 0;
	app_compose_set(app, NULL);
}

/* The client keeps no document, so the marked text is all of it: it starts
 * at 0 for as long as it is up. */
- (BOOL)hasMarkedText  { return app && app->backend_state->marked_len > 0; }
- (NSRange)markedRange
{
	const size_t n = app ? app->backend_state->marked_len : 0;
	return n ? NSMakeRange(0, n) : NSMakeRange(NSNotFound, 0);
}
- (NSRange)selectedRange { return NSMakeRange(NSNotFound, 0); }
- (NSArray<NSAttributedStringKey> *)validAttributesForMarkedText
{
	return @[];
}
- (NSAttributedString *)attributedSubstringForProposedRange:(NSRange)r
	actualRange:(NSRangePointer)actual
{
	(void)r;
	(void)actual;
	return nil;
}
- (NSUInteger)characterIndexForPoint:(NSPoint)pt
{
	(void)pt;
	return NSNotFound;
}
/* An editing command the input method did not take: with a composition up,
 * the key it came from is the caller's after all (keyDown:). */
- (void)doCommandBySelector:(SEL)sel
{
	(void)sel;
	if (app)
		app->backend_state->key_handed_back = true;
}

/* Where the caret is, for the input method's window: the caller's
 * rectangle (fnl_set_text_rect_pt()), on the screen. */
- (NSRect)firstRectForCharacterRange:(NSRange)r
						 actualRange:(NSRangePointer)actual
{
	(void)r;
	(void)actual;
	if (!app)
		return NSZeroRect;
	int x = 0, y = 0, w = 0, h = 0;
	if (!app_text_rect(app, &x, &y, &w, &h))
		return NSZeroRect;
	const NSRect v = NSMakeRect(from_pt(app, x), from_pt(app, y),
								from_pt(app, w), from_pt(app, h));
	return [self.window convertRectToScreen:[self convertRect:v
													   toView:nil]];
}

@end

/* ---- the window -------------------------------------------------------------
 *
 * Borderless windows decline the key and main status unless they say
 * otherwise, and this one is the application. */

@interface FnlCocoaWindow : NSWindow
@end

@implementation FnlCocoaWindow
- (BOOL)canBecomeKeyWindow  { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end

/* fs_settle(), defined below the delegate class the owed toggle is asked
 * through. */
static void fs_settle(App *a);
static void cocoa_request_size(App *a, int w_pt, int h_pt);
static void cocoa_set_output(App *a, const char *name);
static void cocoa_apply_size_bounds(App *a);

/* The frame moved, or changed its size, under a captured pointer. */
static void capture_follow(App *a)
{
	if (a->pointer_captured && a->backend_state->cursor_hidden)
		capture_hold(a);
}

/* A close under confirm_close is a question the program puts in its window
 * (fnl_quit()), and one asked by the system's Quit reaches a window in the
 * Dock or hidden with the program as well, where nothing is drawn to put it
 * in: brought back first. */
static void ask_to_close(App *a)
{
	struct BackendState *p = a->backend_state;
	if (a->confirm_close && p && p->window) {
		if (NSApp.hidden)
			[NSApp unhide:nil];
		if (WIN(p).miniaturized)
			[WIN(p) deminiaturize:nil];
	}
	app_close_requested(a);
}

/* What AppKit tells the window, each turned into the publish it moves. */
@interface FnlCocoaWindowDelegate : NSObject <NSWindowDelegate>
{
@public
	App *app;
}
@end

@implementation FnlCocoaWindowDelegate

/* fs_settle()'s owed toggle, asked outside the notification that could not
 * make it: AppKit drops a toggle requested from inside its own animation.
 * Asked, and asked again while the window is not yet as wanted -- the
 * animation's end is a moment nothing announces -- a few times at most, and
 * cleared once the window is. */
- (void)fsSettleLater:(id)x
{
	(void)x;
	if (!app)
		return;
	struct BackendState *p = app->backend_state;
	if (!p->fs_owed || !p->window)
		return;
	NSWindow *w = WIN(p);
	const bool now = (w.styleMask & NSWindowStyleMaskFullScreen) != 0;
	if ((p->fs_owed == 1) == now) {
		p->fs_owed         = 0;
		p->fs_settle_tries = 0;
		return;
	}
	if (p->fs_settle_tries >= 24) {
		p->fs_owed         = 0;
		p->fs_settle_tries = 0;
		return;
	}
	p->fs_settle_tries++;
	[w toggleFullScreen:nil];
	[self performSelector:@selector(fsSettleLater:)
			   withObject:nil
			   afterDelay:0.5];
}

- (BOOL)windowShouldClose:(NSWindow *)w
{
	(void)w;
	if (!app)
		return NO;
	app_close_requested(app);
	return NO;
}

- (void)windowDidResize:(NSNotification *)n
{
	(void)n;
	if (!app)
		return;
	publish_size(app);
	/* Below the floor is where a zoom put back a size older than the floor
	 * is: every hand's resize holds it, and every size asked for. */
	if (!app->backend_state->resizing)
		cocoa_apply_size_bounds(app);
	capture_follow(app);
	/* The IME places its candidates in screen coordinates, which a resize
	 * at the top edge moved: invalidated, it asks again on the next key as
	 * NSTextInputContext requires whenever the visual coordinates change. */
	if (app_text_input(app))
		[VIEW(app->backend_state).inputContext
			invalidateCharacterCoordinates];
}

- (void)windowDidMove:(NSNotification *)n
{
	(void)n;
	if (!app)
		return;
	/* isZoomed compares the whole frame, its origin too: a zoomed window
	 * dragged away stops being one, with no resize to say so. */
	if (app->is_maximized !=
		(!app->is_fullscreen && WIN(app->backend_state).zoomed))
		publish_size(app);
	else
		publish_output(app, false);
	capture_follow(app);
	if (app_text_input(app))
		[VIEW(app->backend_state).inputContext
			invalidateCharacterCoordinates];
}

- (void)windowDidChangeScreen:(NSNotification *)n
{
	(void)n;
	if (!app)
		return;
	publish_output(app, true);
	/* A screen change moves the window's visual coordinates as a move does,
	 * so the IME's candidate list is told to ask again. */
	if (app_text_input(app))
		[VIEW(app->backend_state).inputContext
			invalidateCharacterCoordinates];
}

- (void)windowDidChangeBackingProperties:(NSNotification *)n
{
	(void)n;
	if (!app)
		return;
	backing_changed(app);
}

- (void)windowDidMiniaturize:(NSNotification *)n
{
	(void)n;
	if (!app)
		return;
	publish_on_screen(app);
	publish_size(app);
}

- (void)windowDidDeminiaturize:(NSNotification *)n
{
	(void)n;
	if (!app)
		return;
	publish_on_screen(app);
	publish_size(app);
	cocoa_apply_size_bounds(app); /* one that rose while it was in the Dock */
}

- (void)windowDidChangeOcclusionState:(NSNotification *)n
{
	(void)n;
	if (!app)
		return;
	const bool seen = (WIN(app->backend_state).occlusionState &
					   NSWindowOcclusionStateVisible) != 0;
	fnl_atomic_store_bool(&app->backend_state->occluded, !seen);
	publish_on_screen(app);
}

/* Focus loss never delivers the matching key releases, so every held key
 * is dropped, and a composition goes with the keyboard; the keys already
 * down are seeded before the caller hears about the focus. The detachment
 * goes with the focus and the capture does not. */
- (void)focus:(bool)in
{
	if (!app)
		return;
	struct BackendState *p = app->backend_state;
	app_keys_clear(app);
	if (in) {
		iso_swap = iso_board();
		key_labels_update(app->host);
		seed_held_keys(app);
	} else {
		compose_discard(app);
	}
	if (app->pointer_captured) {
		if (in)
			capture_hold(app);
		capture_apply(p, in);
	}
	app_publish_focus(app, in);
	app_post_focus(app, in);
}

/* The view takes the keys, and is given them back each time the window
 * takes the keyboard or changes state: AppKit's fullscreen leaves the
 * window itself the first responder, and a key then reached nothing --
 * clicks, which find the view by where they land, went on arriving. */
- (void)keysToView
{
	if (!app)
		return;
	NSWindow *w = WIN(app->backend_state);
	if (w.firstResponder != (NSResponder *)VIEW(app->backend_state))
		[w makeFirstResponder:VIEW(app->backend_state)];
}

- (void)windowDidBecomeKey:(NSNotification *)n
{
	(void)n;
	[self keysToView];
	[self focus:true];
	/* A Space switched to, a consent prompt answered: a cursor of the
	 * desktop's may be up over a pointer that never left. */
	if (app) {
		app->backend_state->cursor_kind = -1;
		cocoa_cursor_changed(app);
	}
}

- (void)windowDidResignKey:(NSNotification *)n
{
	(void)n;
	[self focus:false];
}

/* What the layer shows of a frame that is not at its size. Pinned to the
 * top left, so that the library's own resize never stretches one --
 * kCAGravityBottomLeft, since an unflipped layer's "top" is its bottom
 * edge. Stretched to the window through AppKit's fullscreen transition,
 * which drops every frame presented between its will and its did: the last
 * one shown is all there is to show, and pinned it would stand small on the
 * window's background colour, or be cropped. */
static void layer_hold(struct BackendState *p, bool stretch)
{
	[CATransaction begin];
	[CATransaction setDisableActions:YES];
	LAYER(p).contentsGravity = stretch ? kCAGravityResize
									   : kCAGravityBottomLeft;
	[CATransaction commit];
}

/* The fullscreen state asked for inside AppKit's animation, which AppKit
 * ignores there, asked of it now that the animation has ended -- from the
 * did, or a transition that failed -- where the window is not already
 * so. */
static void fs_settle(App *a)
{
	struct BackendState *p = a->backend_state;
	const int owed = p->fs_owed;
	p->fs_owed     = 0;
	bool toggling  = false;
	if (owed && p->window) {
		NSWindow *w = WIN(p);
		const bool now = (w.styleMask & NSWindowStyleMaskFullScreen) != 0;
		if ((owed == 1) != now) {
			/* AppKit drops a toggle asked inside its own animation, and
			 * the notification that brings us here (the did, or a
			 * failure) is still inside it: the owed one is asked one
			 * run-loop turn later. fs_settle() would clear it here, so it
			 * is kept for that turn, and tried a few turns at most. */
			p->fs_owed = owed;
			if (p->fs_settle_tries == 0) {
				p->fs_settle_tries = 1;
				[(__bridge FnlCocoaWindowDelegate *)p->window_delegate
					performSelector:@selector(fsSettleLater:)
					withObject:nil
					afterDelay:0.25];
			}
			toggling = true;
		} else {
			p->fs_settle_tries = 0;
		}
	}
	/* A maximize asked for in the same animation: out of fullscreen, and
	 * with no toggle of its own just started, it is asked now. A toggle
	 * just started ends in another fs_settle(), so the maximize is kept
	 * for that one rather than dropped here. */
	const int zoom = p->fs_max_owed;
	if (!toggling && zoom && p->window && !a->is_fullscreen) {
		p->fs_max_owed = 0;
		NSWindow *w = WIN(p);
		if ((zoom == 1) != (bool)w.zoomed)
			[w zoom:nil];
	} else if (toggling && zoom) {
		p->fs_max_owed = zoom; /* asked as the toggle ends */
	} else {
		p->fs_max_owed = 0;
	}
	/* And a place and a size asked for on the way out, which are the plain
	 * window's: let go where it ends as anything else. */
	char output[OUTPUT_NAME_MAX];
	snprintf(output, sizeof output, "%s", p->fs_output);
	const int size_w = p->fs_size_w, size_h = p->fs_size_h;
	p->fs_output[0] = '\0';
	p->fs_size_w = p->fs_size_h = 0;
	if (toggling)
		return;
	const bool dock = p->fs_min_owed;
	p->fs_min_owed  = false;
	if (!p->window || a->is_fullscreen)
		return;
	/* The size first, as the requests are drained: a place on another
	 * output is worked out for the size the window has there. */
	if (zoom != 1 && size_w > 0 && !a->is_maximized)
		cocoa_request_size(a, size_w, size_h);
	if (zoom != 1 && output[0])
		cocoa_set_output(a, output);
	if (dock)
		[WIN(p) miniaturize:nil];
}

/* Fullscreen is AppKit's own, a space of its own with the menu bar and the
 * Dock away. The state turns as the transition starts; AppKit resizes the
 * window once, to the size it ends at, within 60 ms of the will (macOS
 * 26.7.1), and that size is published then like any other, so the frame
 * at it is drawn while the window server is still dropping presents --
 * the first one it takes at the did is already the right size. */
- (void)windowWillEnterFullScreen:(NSNotification *)n
{
	(void)n;
	if (!app)
		return;
	layer_hold(app->backend_state, true);
	app->is_fullscreen = true;
	app->backend_state->fs_transition  = true;
	app->backend_state->fs_settle_tries = 0;
	app_mark_urgent(app);
}

/* The keys held as a fullscreen transition ends are let go: AppKit moves
 * the window to another space, and a key-up during the move reaches no view
 * of ours -- Ctrl+F left Ctrl held, and a caller that ignores letters under
 * Ctrl then ignored them for the window's life. A press still wanted is made
 * again. */
static void release_held_keys(App *a)
{
	/* Every key the held set can hold, so a key appended to FnlKey is let go
	 * too: fnl_key_down() answers false for one past the last. */
	for (int k = FNL_KEY_UNKNOWN + 1; k < 32 * KEY_HELD_WORDS; k++) {
		const FnlKey key = (FnlKey)k;
		if (fnl_key_down(a, key))
			app_key(a, key, false);
	}
}

- (void)windowDidEnterFullScreen:(NSNotification *)n
{
	(void)n;
	if (!app)
		return;
	layer_hold(app->backend_state, false);
	app->backend_state->fs_transition = false;
	release_held_keys(app);
	[self keysToView];
	publish_size(app);
	capture_follow(app);
	fs_settle(app);
}

- (void)windowWillExitFullScreen:(NSNotification *)n
{
	(void)n;
	if (!app)
		return;
	layer_hold(app->backend_state, true);
	app->is_fullscreen = false;
	app->backend_state->fs_transition = true;
	app_mark_urgent(app);
}

- (void)windowDidExitFullScreen:(NSNotification *)n
{
	(void)n;
	if (!app)
		return;
	layer_hold(app->backend_state, false);
	app->backend_state->fs_transition = false;
	release_held_keys(app);
	[self keysToView];
	publish_size(app);
	/* minSize stands again, after the fullscreen's 1x1, and a floor that
	 * rose meanwhile is grown to. */
	cocoa_apply_size_bounds(app);
	capture_follow(app);
	fs_settle(app);
}

- (void)windowDidFailToEnterFullScreen:(NSWindow *)w
{
	(void)w;
	if (!app)
		return;
	layer_hold(app->backend_state, false);
	app->is_fullscreen = false;
	app->backend_state->fs_transition = false;
	publish_size(app);
	fs_settle(app);
}

- (void)windowDidFailToExitFullScreen:(NSWindow *)w
{
	(void)w;
	if (!app)
		return;
	layer_hold(app->backend_state, false);
	app->is_fullscreen = true;
	app->backend_state->fs_transition = false;
	publish_size(app);
	fs_settle(app);
}

@end

/* The application's delegate: Quit from the menu, or Command-Q, is a close
 * request like the bar's button, and the run ends through it rather than
 * through AppKit's terminate, which would exit() under the caller. One a
 * host, asking the frontmost window -- the one the user means by Quit -- so
 * that a second window's delegate does not replace the first's and either
 * can be closed from the menu. */
@interface FnlCocoaAppDelegate : NSObject <NSApplicationDelegate>
{
@public
	Host *host;
}
@end

@implementation FnlCocoaAppDelegate

/* The window AppKit shows in front, or the first on the host where none
 * says so -- a Quit with every window behind something still closes one. */
- (App *)front
{
	if (!host)
		return NULL;
	App *first = NULL;
	for (App *w = host->windows; w; w = w->next) {
		struct BackendState *p = w->backend_state;
		if (!p || !p->window)
			continue;
		if (!first)
			first = w;
		if (WIN(p).isKeyWindow)
			return w;
	}
	return first;
}

/* What AppKit keeps of a program to open it again with is read at its next
 * start, from a file any program of the user's may write: only the classes
 * AppKit expects of it are made from it. AppKit says so itself from macOS 14
 * where the program was built against that system; the library keeps nothing
 * there, and a caller cannot say it, the delegate being the library's. */
- (BOOL)applicationSupportsSecureRestorableState:(NSApplication *)s
{
	(void)s;
	return YES;
}

/* The Apple event's reason for a quit (AERegistry.h's kAEQuitReason and the
 * values it lists: kAEQuitAll, kAEShutDown, kAERestart and kAEReallyLogOut,
 * spelt out as the Carbon headers are not included). A system ending its
 * session asks every application to quit, and cancelling that answer holds
 * the logout or restart up for a window the caller is closing anyway. */
static bool session_is_ending(NSAppleEventDescriptor *e)
{
	if (!e || e.eventID != (OSType)'quit')
		return false;
	const OSType why =
		[e attributeDescriptorForKeyword:(AEKeyword)'why?'].typeCodeValue;
	return why == (OSType)'quia' || why == (OSType)'shut' ||
		   why == (OSType)'rest' || why == (OSType)'rlgo';
}

/* Command-Q: a close of the front window, and the quit cancelled, since the
 * caller's loop is what ends the program. A session's end comes as the quit
 * Apple event, which quit_event:withReply: takes ahead of AppKit; one that
 * reaches here regardless closes every window and is cancelled all the
 * same, the logout then asked again by the user, rather than answered
 * "later": AppKit would run a modal loop until the reply, which the pump
 * cannot give from inside it, and the reply exit()s under the caller. */
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)s
{
	(void)s;
	App *a = [self front];
	if (!a)
		return NSTerminateCancel;
	if (session_is_ending(NSAppleEventManager.sharedAppleEventManager
							  .currentAppleEvent)) {
		for (App *w = a->host->windows; w; w = w->next)
			app_close_forced(w);
		return NSTerminateCancel;
	}
	ask_to_close(a);
	return NSTerminateCancel;
}

/* The quit Apple event -- a logout's, a restart's, a shutdown's, the Dock's
 * Quit -- in AppKit's place (cocoa_host_open()). A session's end is held
 * (suspended) while every window is asked to close, and answered by
 * cocoa_host_close() once the last is gone: the caller's teardown runs, its
 * loop returns, and the process ends as it would at any close. Any other
 * quit is Command-Q's, a close of the front window. */
- (void)quitEvent:(NSAppleEventDescriptor *)e
		withReply:(NSAppleEventDescriptor *)reply
{
	(void)reply;
	App *a = host ? [self front] : NULL;
	if (!a)
		return;
	if (!session_is_ending(e)) {
		ask_to_close(a);
		return;
	}
	struct BackendHostState *hs = app_backend_host(a);
	if (hs && !hs->quit_held)
		hs->quit_held = (const void *)[NSAppleEventManager
			.sharedAppleEventManager suspendCurrentAppleEvent];
	for (App *w = host->windows; w; w = w->next)
		app_close_forced(w);
}

/* The application became active. A window ordered front while it was not
 * active does not become key -- a launch by Launch Services activates the
 * application after the window exists -- and the keyboard then reaches it
 * only once the user clicks it. Take it here, on the front window -- only
 * where no window is key: on every activation but a launch's AppKit has
 * made the one the user was in key again, and [self front]'s fallback, the
 * host's first window, would be pulled over it. A window minimised or not
 * shown is left so: an activation does not bring it back. */
- (void)applicationDidBecomeActive:(NSNotification *)n
{
	(void)n;
	if (!host || NSApp.keyWindow)
		return;
	App *a = [self front];
	if (!a)
		return;
	struct BackendState *p = a->backend_state;
	if (p && p->window && WIN(p).isVisible && !WIN(p).isMiniaturized)
		[WIN(p) makeKeyAndOrderFront:nil];
}

/* Hiding is the application's, so it is every window's -- as didWake: and
 * screensChanged: below, and for their reason: one delegate hears it once.
 * The front window alone would leave a sibling's `hidden` at none and its
 * render thread drawing into a window nobody can see. */
- (void)applicationDidHide:(NSNotification *)n
{
	(void)n;
	if (!host)
		return;
	for (App *w = host->windows; w; w = w->next)
		if (w->backend_state)
			publish_on_screen(w);
}

- (void)applicationDidUnhide:(NSNotification *)n
{
	(void)n;
	if (!host)
		return;
	for (App *w = host->windows; w; w = w->next)
		if (w->backend_state)
			publish_on_screen(w);
}

/* Back from a sleep, as Win32's PBT_APMRESUMEAUTOMATIC: every window, since
 * one delegate hears it once and each window's device came back with it. */
- (void)didWake:(NSNotification *)n
{
	(void)n;
	if (!host)
		return;
	for (App *w = host->windows; w; w = w->next)
		if (w->backend_state)
			app_resumed(w);
}

/* Another keyboard layout chosen, from the menu or by its shortcut. */
- (void)layoutChanged:(NSNotification *)n
{
	(void)n;
	if (host)
		key_labels_update(host);
}

/* A Dock or a menu bar that moved, or a screen added: same windows,
 * different room. */
- (void)screensChanged:(NSNotification *)n
{
	(void)n;
	if (!host)
		return;
	for (App *w = host->windows; w; w = w->next) {
		if (!w->backend_state)
			continue;
		publish_output(w, true);
		/* isZoomed compares the frame with the room there is, which is
		 * what changed: windowDidMove: has the same for a move. */
		if (w->is_maximized !=
			(!w->is_fullscreen && WIN(w->backend_state).zoomed))
			publish_size(w);
	}
}

@end

/* ---- the wakeup ------------------------------------------------------------
 *
 * A byte down a pipe, whose read end is a run-loop source in the common
 * modes: so it wakes the pump's wait in the default mode, and the library's
 * resize loop, AppKit's menus and window drags in the tracking mode, where
 * the pump is not the one waiting. In the first an event posted from here
 * ends the wait and fnl_run() drains; in the others nobody would, so this
 * drains, as Win32's FNL_WM_WAKEUP does inside its modal loops. */

/* Whether the pump is the one waiting, which only it sets, around its own
 * wait. Main thread. */
static bool pump_waiting;

/* The event that ends the pump's wait, dispatched to nobody (cocoa_pump()). */
static void wake_post(void)
{
	NSEvent *e = [NSEvent otherEventWithType:NSEventTypeApplicationDefined
									location:NSZeroPoint
							   modifierFlags:0
								   timestamp:0
								windowNumber:0
									 context:nil
									 subtype:FNL_WAKE_SUBTYPE
									   data1:0
									   data2:0];
	[NSApp postEvent:e atStart:YES];
}

/* The host the wakeup serves: one pipe a host, whichever window's write put
 * the byte in it. A wake is about the host -- a knob turned on some window,
 * a signal that closes one -- so the drain is every window's, and the posted
 * event ends the one pump those windows share. */
static void wake_cb(CFFileDescriptorRef f, CFOptionFlags flags, void *info)
{
	(void)flags;
	Host *h = info;
	struct BackendHostState *hs = h->backend_host;
	char buf[64];
	while (read(hs->wake_fd[0], buf, sizeof buf) > 0)
		;
	CFFileDescriptorEnableCallBacks(f, kCFFileDescriptorReadCallBack);
	if (pump_waiting) {
		wake_post();
	} else {
		/* Nobody is waiting: a tracking loop, AppKit's menu or a drag, so
		 * this drains, as Win32's FNL_WM_WAKEUP does inside its modal
		 * loops. Every window's requests, since the byte may have been any
		 * of them. A pool an entry, since this runs after cocoa_pump()'s
		 * has been popped and the entry's AppKit work would otherwise be
		 * left for the frame. */
		for (App *w = h->windows; w; w = w->next) {
			@autoreleasepool {
				app_drain_requests(w);
			}
		}
	}
}

static bool wake_open(Host *h)
{
	struct BackendHostState *hs = h->backend_host;
	if (pipe(hs->wake_fd) != 0) {
		hs->wake_fd[0] = hs->wake_fd[1] = -1;
		return false;
	}
	for (int i = 0; i < 2; i++) {
		fcntl(hs->wake_fd[i], F_SETFL,
			  fcntl(hs->wake_fd[i], F_GETFL) | O_NONBLOCK);
		fcntl(hs->wake_fd[i], F_SETFD, FD_CLOEXEC);
	}
	CFFileDescriptorContext ctx = { .info = h };
	CFFileDescriptorRef f = CFFileDescriptorCreate(
		kCFAllocatorDefault, hs->wake_fd[0], false, wake_cb, &ctx);
	if (!f)
		return false;
	CFRunLoopSourceRef src = CFFileDescriptorCreateRunLoopSource(
		kCFAllocatorDefault, f, 0);
	if (!src) {
		CFRelease(f);
		return false;
	}
	CFRunLoopAddSource(CFRunLoopGetMain(), src, kCFRunLoopCommonModes);
	CFFileDescriptorEnableCallBacks(f, kCFFileDescriptorReadCallBack);
	hs->wake_cf = (void *)f;
	hs->wake_source = (void *)src;
	return true;
}

/* The descriptors stay open while a signal handler could still write to
 * them (Host::installed_signals), as the Linux backends' do and for their
 * reason. */
static void wake_close(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (!hs)
		return;
	if (hs->wake_source) {
		CFRunLoopRemoveSource(CFRunLoopGetMain(),
							  (CFRunLoopSourceRef)hs->wake_source,
							  kCFRunLoopCommonModes);
		CFRelease((CFRunLoopSourceRef)hs->wake_source);
		hs->wake_source = NULL;
	}
	if (hs->wake_cf) {
		CFFileDescriptorInvalidate((CFFileDescriptorRef)hs->wake_cf);
		CFRelease((CFFileDescriptorRef)hs->wake_cf);
		hs->wake_cf = NULL;
	}
	if (!app_signals_installed(a)) {
		for (int i = 0; i < 2; i++)
			if (hs->wake_fd[i] >= 0)
				close(hs->wake_fd[i]);
		hs->wake_fd[0] = hs->wake_fd[1] = -1;
	}
}

/* ---- the caller's descriptors (fnl_watch()) --------------------------------
 *
 * A CFFileDescriptor each, its source in the default mode alone: a watch is
 * the pump's, and the tracking loops of a drag or a resize are not the pump
 * waiting. Its callback is one-shot: it marks the watch and, where the pump
 * is the one waiting, posts the wake event that ends the wait; the next
 * turn's top enables it again (watch_rearm()), so a descriptor still ready
 * fires again at once and the readiness is level-triggered, as the other
 * backends' sets are. CFFileDescriptor reports readable and writable alone:
 * a peer's close is read as readable, as read() returning 0 says. */

static void watch_cb(CFFileDescriptorRef f, CFOptionFlags flags, void *info)
{
	(void)f;
	FnlWatch *w    = info;
	uint32_t ready = 0;
	if (flags & kCFFileDescriptorReadCallBack)
		ready |= FNL_WATCH_READ;
	if (flags & kCFFileDescriptorWriteCallBack)
		ready |= FNL_WATCH_WRITE;
	(void)app_watch_ready(w->host, w->handle, ready);
	if (pump_waiting)
		wake_post();
}

static CFOptionFlags watch_flags(uint32_t events)
{
	return ((events & FNL_WATCH_READ) ? kCFFileDescriptorReadCallBack : 0) |
		   ((events & FNL_WATCH_WRITE) ? kCFFileDescriptorWriteCallBack : 0);
}

/* What the watch asks for armed, and nothing else. */
static void watch_arm(FnlWatch *w)
{
	CFFileDescriptorRef f = (CFFileDescriptorRef)w->backend;
	CFFileDescriptorDisableCallBacks(
		f, kCFFileDescriptorReadCallBack | kCFFileDescriptorWriteCallBack);
	if (w->events)
		CFFileDescriptorEnableCallBacks(f, watch_flags(w->events));
}

static void watch_rearm(Host *h)
{
	for (FnlWatch *w = h->watches; w; w = w->next)
		if (!w->dead && w->backend && w->events)
			CFFileDescriptorEnableCallBacks((CFFileDescriptorRef)w->backend,
											watch_flags(w->events));
}

static bool cocoa_watch_add(App *a, FnlWatch *w)
{
	(void)a;
	CFFileDescriptorContext ctx = { .info = w };
	CFFileDescriptorRef f = CFFileDescriptorCreate(
		kCFAllocatorDefault, (int)w->handle, false, watch_cb, &ctx);
	if (!f) {
		const FnlResult rc = fnl_fail(
			FNL_ERR_SYSTEM, "descriptor %d cannot be watched", (int)w->handle);
		(void)rc;
		return false;
	}
	CFRunLoopSourceRef src =
		CFFileDescriptorCreateRunLoopSource(kCFAllocatorDefault, f, 0);
	if (!src) {
		CFFileDescriptorInvalidate(f);
		CFRelease(f);
		const FnlResult rc =
			fnl_fail(FNL_ERR_SYSTEM, "descriptor %d has no run-loop source",
					 (int)w->handle);
		(void)rc;
		return false;
	}
	CFRunLoopAddSource(CFRunLoopGetMain(), src, kCFRunLoopDefaultMode);
	w->backend        = (void *)f;
	w->backend_source = (void *)src;
	watch_arm(w);
	return true;
}

static bool cocoa_watch_set(App *a, FnlWatch *w, uint32_t was)
{
	(void)a;
	(void)was;
	watch_arm(w);
	return true;
}

/* Invalidated before the caller closes the descriptor, which the header
 * asks of it: the CFFileDescriptor does not own it (closeOnInvalidate
 * false), and one left valid would watch whatever opens on the number
 * next. */
static void cocoa_watch_del(App *a, FnlWatch *w)
{
	(void)a;
	if (w->backend_source) {
		CFRunLoopRemoveSource(CFRunLoopGetMain(),
							  (CFRunLoopSourceRef)w->backend_source,
							  kCFRunLoopDefaultMode);
		CFRelease((CFRunLoopSourceRef)w->backend_source);
		w->backend_source = NULL;
	}
	if (w->backend) {
		CFFileDescriptorInvalidate((CFFileDescriptorRef)w->backend);
		CFRelease((CFFileDescriptorRef)w->backend);
		w->backend = NULL;
	}
}

/* ---- the application -------------------------------------------------------
 *
 * Once a process: a program that opens and closes the window twenty times
 * (fenestal-dev lifecycle) is one application throughout, and finishLaunching
 * is said once. The menu is the application menu and nothing else, so that
 * Command-Q and the Dock's Quit reach the delegate. */
static bool app_launched;

static void app_launch(void)
{
	if (app_launched)
		return;
	app_launched = true;
	[NSApplication sharedApplication];
	[NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
	/* A held letter repeats, as fenestal.h promises of text entry: macOS's
	 * press-and-hold holds it back instead, to offer its accents -- the
	 * first five repeats of a held A typed nothing. Registered as this
	 * program's default, so that a user who set it says otherwise; the
	 * accents are still the dead keys'.
	 *
	 * And how long AppKit waits for a text another program has only promised
	 * the pasteboard, on the thread that runs every window: two minutes
	 * where nothing says so. Longer than the three seconds a paste has on
	 * Linux, since what comes from another of the user's devices is a
	 * promise too. */
	[NSUserDefaults.standardUserDefaults registerDefaults:@{
		@"ApplePressAndHoldEnabled" : @NO,
		@"NSPasteboardPromiseTimeout" : @10,
	}];

	NSMenu *bar = [[NSMenu alloc] init];
	NSMenuItem *item = [[NSMenuItem alloc] init];
	[bar addItem:item];
	NSMenu *menu = [[NSMenu alloc] init];
	NSString *name = NSProcessInfo.processInfo.processName;
	[menu addItemWithTitle:[@"Hide " stringByAppendingString:name]
					action:@selector(hide:)
			 keyEquivalent:@"h"];
	[menu addItem:NSMenuItem.separatorItem];
	[menu addItemWithTitle:[@"Quit " stringByAppendingString:name]
					action:@selector(terminate:)
			 keyEquivalent:@"q"];
	item.submenu = menu;
	NSApp.mainMenu = bar;

	[NSApp finishLaunching];
}

/* ---- the backend seam -------------------------------------------------------
 *
 * FnlBackendVtbl says what an entry may assume: all but close() and
 * wakeup() run with a->backend_state and its window in place, and do not
 * test for them. */

/* The host's half: the one NSApplication, the wakeup pipe that ends the one
 * pump's wait, and the application delegate. One of each a process -- AppKit
 * has one application and one delegate -- so a second window finds them made
 * and goes on to its own. */
static FnlResult cocoa_host_open(App *a)
{
	if (!NSThread.isMainThread)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"AppKit runs on the process's main thread only, and "
						"fnl_init() was called on another");
	struct BackendHostState *hs = calloc(1, sizeof *hs);
	if (!hs)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"out of memory for the Cocoa host state");
	a->host->backend_host = hs;
	hs->wake_fd[0] = hs->wake_fd[1] = -1;

	@autoreleasepool {
		/* One delegate a host, not one a window: NSApp.delegate is the
		 * application's, and a second window setting its own would take
		 * Command-Q and the Dock's Quit from the first. In place before the
		 * launch, which asks it about the state kept of the last one. */
		FnlCocoaAppDelegate *ad = [[FnlCocoaAppDelegate alloc] init];
		ad->host = a->host;
		[NSApplication sharedApplication];
		NSApp.delegate = ad;
		app_launch();
		if (!wake_open(a->host)) {
			/* The pipe's halves, if any were made, and the host state:
			 * wake_open() leaves them for wake_close(), which this calls
			 * while the app is still valid to reach the host through. */
			const int why = errno;
			ad->host      = NULL;
			NSApp.delegate = nil;
			wake_close(a);
			free(hs);
			a->host->backend_host = NULL;
			return fnl_fail(FNL_ERR_SYSTEM,
							"the wakeup pipe could not be made (%s)",
							strerror(why));
		}

		hs->app_delegate = (void *)CFBridgingRetain(ad);
		NSNotificationCenter *ws = NSWorkspace.sharedWorkspace
									   .notificationCenter;
		[ws addObserver:ad selector:@selector(didWake:)
				   name:NSWorkspaceDidWakeNotification object:nil];
		[NSNotificationCenter.defaultCenter
			addObserver:ad selector:@selector(screensChanged:)
				   name:NSApplicationDidChangeScreenParametersNotification
				 object:nil];
		[NSNotificationCenter.defaultCenter
			addObserver:ad selector:@selector(layoutChanged:)
				   name:NSTextInputContextKeyboardSelectionDidChangeNotification
				 object:nil];
		iso_swap = iso_board();
		key_labels_update(a->host);
		/* After finishLaunching (app_launch()), which installs AppKit's own
		 * handler: this one replaces it (quitEvent:withReply:). */
		[NSAppleEventManager.sharedAppleEventManager
			setEventHandler:ad
				andSelector:@selector(quitEvent:withReply:)
			  forEventClass:(AEEventClass)'aevt'
				 andEventID:(AEEventID)'quit'];
	}
	return FNL_OK;
}

/* The host's close: the delegate, its observers and the wakeup, once no
 * window is left on it. Runs while an App is still valid to reach the host
 * state through, as x11_host_close() does. */
static void cocoa_host_close(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (!hs)
		return;
	/* The last window is gone, and a system quit is waiting for it: the
	 * answer that lets the session end (quitEvent:withReply:), no error in
	 * its reply. */
	const void *held = hs->quit_held;
	hs->quit_held    = NULL;
	@autoreleasepool {
		/* Before the delegate it names goes: AppKit's own handler is not
		 * put back, and the next host installs this one again. */
		NSAppleEventManager *aem = NSAppleEventManager.sharedAppleEventManager;
		[aem removeEventHandlerForEventClass:(AEEventClass)'aevt'
								  andEventID:(AEEventID)'quit'];
		if (hs->app_delegate) {
			FnlCocoaAppDelegate *ad = CFBridgingRelease(hs->app_delegate);
			hs->app_delegate = NULL;
			[NSWorkspace.sharedWorkspace.notificationCenter
				removeObserver:ad];
			[NSNotificationCenter.defaultCenter removeObserver:ad];
			ad->host = NULL;
			if (NSApp.delegate == ad)
				NSApp.delegate = nil;
		}
		wake_close(a);
		if (held)
			[aem resumeWithSuspensionID:(NSAppleEventManagerSuspensionID)held];
	}
	free(hs);
	a->host->backend_host = NULL;
}

/* The window's half: its NSWindow, view, layer and delegates, made on the
 * application the host already launched and the wakeup pipe it already
 * owns. A second window is another of these: one NSApplication, one
 * delegate asking the frontmost, and each window with its own render
 * thread, device and layer (DESIGN *A second window*). */
static FnlResult cocoa_open(App *a)
{
	a->backend_state = calloc(1, sizeof *a->backend_state);
	if (!a->backend_state)
		return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
						"out of memory for the Cocoa backend state");
	struct BackendState *p = a->backend_state;
	/* Not ordered in yet; zero would say it is on screen. */
	fnl_atomic_store_u32(&p->hidden, FNL_HIDDEN_UNKNOWN);
	/* Nothing handed to AppKit yet: -1 is no DecoCursor kind. */
	p->cursor_kind = -1;

	@autoreleasepool {
		/* Opened on the screen with the pointer's attention, the main one,
		 * at its scale: the size asked for is the presentable area in the
		 * library's points, the bar added on top, then fitted to the room
		 * there is -- nothing on a Mac declines a borderless window's size,
		 * so the answer a window manager would give is given here, as on
		 * Win32. */
		NSScreen *screen = NSScreen.mainScreen;
		p->backing = screen ? screen.backingScaleFactor : 1.0;
		const int s120 = resolve_scale120(a, p->backing);
		a->want_scale120 = s120;
		int w_pt, h_pt;
		deco_default_window_pt(a, s120, &w_pt, &h_pt);
		NSSize sz = NSMakeSize(from_pt(a, w_pt), from_pt(a, h_pt));
		const NSSize least = floor_size(a);
		/* A position puts the window on the screen that point lands on, and
		 * the size is fitted to that screen's room, as Win32 fits to the
		 * monitor of the point; without one, to the main screen's. The
		 * position itself is measured from the primary's corner, where
		 * AppKit puts its global origin: the first of the screens, and not
		 * the main one, which is the key window's and another monitor
		 * while the focus is there. The point tested is the one the
		 * window is then put at, a point's breadth inside it:
		 * NSPointInRect leaves a rectangle's top edge out, and a position
		 * at a screen's top would match none. */
		NSScreen *fit     = screen;
		NSScreen *primary = NSScreen.screens.firstObject;
		if (!primary)
			primary = screen;
		if (a->init_positioned && primary) {
			const NSRect sc = primary.frame;
			const NSPoint at =
				NSMakePoint(sc.origin.x + from_pt(a, a->init_x_pt),
							sc.origin.y + sc.size.height -
								from_pt(a, a->init_y_pt) - 1.0);
			NSArray<NSScreen *> *screens = NSScreen.screens;
			for (NSUInteger i = 0; i < screens.count; i++)
				if (NSPointInRect(at, screens[i].frame)) {
					fit = screens[i];
					break;
				}
		}
		if (fit) {
			const NSSize room = fit.visibleFrame.size;
			sz.width = fmin(sz.width, room.width);
			sz.height = fmin(sz.height, room.height);
		}
		sz.width = fmax(sz.width, least.width);
		sz.height = fmax(sz.height, least.height);

		FnlCocoaWindow *w = [[FnlCocoaWindow alloc]
			initWithContentRect:NSMakeRect(0, 0, sz.width, sz.height)
					  styleMask:NSWindowStyleMaskBorderless |
								NSWindowStyleMaskResizable |
								NSWindowStyleMaskMiniaturizable
						backing:NSBackingStoreBuffered
						  defer:NO];
		if (!w)
			return fnl_fail(FNL_ERR_NO_DISPLAY, "the window was not made");
		p->window = (void *)CFBridgingRetain(w);
		w.releasedWhenClosed = NO;
		w.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
		w.hasShadow = YES;
		w.opaque = YES;
		w.acceptsMouseMovedEvents = YES;
		w.title = [NSString stringWithUTF8String:a->title] ?: @"";
		/* What shows before the first frame and under a resize the frame
		 * has not caught up with: the bar's own colour, as Win32's class
		 * brush would be. */
		uint8_t rgb[3];
		app_bar_srgb8(false, rgb);
		w.backgroundColor = [NSColor colorWithSRGBRed:rgb[0] / 255.0
												green:rgb[1] / 255.0
												 blue:rgb[2] / 255.0
												alpha:1.0];

		/* The layer the bridges present into, hosted by the view: the
		 * layer first and wantsLayer after is what makes the view its host
		 * and not its owner. Opaque, a frame not at its size held as
		 * layer_hold() says, and its pixels the backing's. */
		CAMetalLayer *layer = [CAMetalLayer layer];
		if (!layer)
			return fnl_fail(FNL_ERR_NO_DISPLAY, "no CAMetalLayer was made");
		layer.opaque = YES;
		layer.contentsGravity = kCAGravityBottomLeft;
		layer.contentsScale = p->backing;
		/* What the frame's values are: sRGB, which the window server then
		 * matches to the display's own profile. Untagged, they were shown
		 * as the panel's own colours unconverted -- the bar's sRGB 41 came
		 * back from the screen as 45,45,49 -- and a wide-gamut panel
		 * would oversaturate everything. MoltenVK tags the layer the
		 * same way from the swapchain's colour space. */
		CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
		layer.colorspace = srgb;
		CGColorSpaceRelease(srgb);
		p->layer = (void *)CFBridgingRetain(layer);

		FnlCocoaView *v = [[FnlCocoaView alloc]
			initWithFrame:NSMakeRect(0, 0, sz.width, sz.height)];
		/* A view that would not be made is no window: the layer would have
		 * no host and nothing would ever be published or drawn (the two
		 * checks above take the same answer). */
		if (!v)
			return fnl_fail(FNL_ERR_OUT_OF_MEMORY, "no FnlCocoaView was made");
		v->app = a;
		v.layer = layer;
		v.wantsLayer = YES;
		w.contentView = v;
		p->view = (void *)CFBridgingRetain(v);

		FnlCocoaWindowDelegate *wd = [[FnlCocoaWindowDelegate alloc] init];
		if (!wd)
			return fnl_fail(FNL_ERR_OUT_OF_MEMORY,
							"no FnlCocoaWindowDelegate was made");
		wd->app = a;
		w.delegate = wd;
		p->window_delegate = (void *)CFBridgingRetain(wd);

		/* AppKit sends no key release while Command is held; handed to the
		 * window here, the caller's held set comes back up. A local monitor
		 * sees the whole application's events, and each window adds one, so
		 * it acts only on its own window's -- else a second window's monitor
		 * would deliver the release a second time. */
		App *app       = a;
		NSWindow *mine = w;
		id mon = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyUp
			handler:^NSEvent *(NSEvent *e) {
				/* Only a key whose press the view delivered: a menu's
				 * key-equivalent (Command-Q, Command-H) took the press
				 * itself, and a release for a press the caller never saw
				 * is an edge with no other end. */
				if (e.window == mine &&
					(e.modifierFlags & NSEventModifierFlagCommand) &&
					fnl_key_down(app,
								 key_from_code((unsigned short)e.keyCode)))
					[e.window sendEvent:e];
				return e;
			}];
		p->key_up_monitor = (void *)CFBridgingRetain(mon);

		[w center];
		/* Where the caller asked for it, when it did (the descriptor's
		 * x_pt and y_pt with `positioned`, as Win32 honours them): the
		 * library's y counts down from the screen's top, AppKit's up from
		 * its bottom. Centred otherwise, which is the answer a window
		 * server would give. */
		if (a->init_positioned) {
			NSScreen *on = NSScreen.screens.firstObject;
			if (!on)
				on = screen;
			NSRect sc = on.frame;
			NSRect f  = w.frame;
			f.origin.x = sc.origin.x + from_pt(a, a->init_x_pt);
			f.origin.y = sc.origin.y + sc.size.height -
						 from_pt(a, a->init_y_pt) - f.size.height;
			f.origin.x = held(f.origin.x, -WIN_AT_MAX, WIN_AT_MAX);
			f.origin.y = held(f.origin.y, -WIN_AT_MAX, WIN_AT_MAX);
			[w setFrameOrigin:f.origin];
		}
		[w makeKeyAndOrderFront:nil];
		FNL_NEWER_API_BEGIN
		if ([NSApp respondsToSelector:@selector(activate)])
			[NSApp activate];
		else
			[NSApp activateIgnoringOtherApps:YES];
		FNL_NEWER_API_END

		fnl_atomic_store_bool(&p->occluded, false);
		publish_on_screen(a);
		/* An NSCursor of the process's own needs nothing the system might
		 * lack; one AppKit will not make is that image's answer
		 * (image_cursor()). */
		fnl_atomic_store_bool(&a->cursor_image_ok, true);
		/* Prime the size: nothing has asked for a frame yet, and the render
		 * thread must not start against a zero. */
		publish_size(a);
	}
	return FNL_OK;
}

static void cocoa_close(App *a)
{
	struct BackendState *p = a->backend_state;
	if (!p)
		return;
	/* A window opened later at its address is not the one the pen was
	 * over. */
	if (pen_app == a)
		pen_app = NULL;
	@autoreleasepool {
		if (p->window)
			cocoa_release(a);
		/* The window's own press: nothing of it survives into the next
		 * window, which has its own, and one left held here would be
		 * released into a press that never went down. */
		p->left_held = false;
		left_down_set(p, nil);
		if (p->key_up_monitor)
			[NSEvent removeMonitor:CFBridgingRelease(p->key_up_monitor)];
		/* Before the window goes: its orderOut is an exit for the
		 * tracking area, and the monitor may deliver it in the next
		 * lifetime, when this App is gone. */
		if (p->view)
			[VIEW(p) detach];
		if (p->window) {
			NSWindow *w = CFBridgingRelease(p->window);
			p->window = NULL;
			w.delegate = nil;
			[w orderOut:nil];
			[w close];
		}
		if (p->view)
			CFBridgingRelease(p->view);
		if (p->layer)
			CFBridgingRelease(p->layer);
		if (p->window_delegate) {
			/* An owed fullscreen settle may be a run-loop turn away, and
			 * the delegate it would run on must not reach an App whose
			 * state is about to go (fsSettleLater()). */
			FnlCocoaWindowDelegate *wd =
				(__bridge FnlCocoaWindowDelegate *)p->window_delegate;
			[NSObject cancelPreviousPerformRequestsWithTarget:wd];
			wd->app = NULL;
			CFBridgingRelease(p->window_delegate);
		}
		/* The image's cursor, after the window: the arrow goes up in its
		 * place if it is the one up, until whatever is under the pointer
		 * sets its own. */
		if (p->image_cursor) {
			NSCursor *ic = CFBridgingRelease(p->image_cursor);
			p->image_cursor = NULL;
			if (NSCursor.currentCursor == ic)
				[NSCursor.arrowCursor set];
		}
		/* And the caller's hide (fnl_set_cursor_hidden()), for the same
		 * reason: the invisible cursor is the process's, and left up it
		 * hides the pointer over whatever the window leaves behind. */
		if (NSCursor.currentCursor == invisible_cursor())
			[NSCursor.arrowCursor set];
	}
	free(a->backend_state);
	a->backend_state = NULL;
}

/* Whether an event is the user's input, which alone is stamped for
 * fnl_input_latency_ms(), as Win32 stamps its key and mouse messages alone:
 * an AppKit-defined or system-defined event's age is not an input's, and a
 * counted event it led to would be measured from it. */
static bool is_input_event(NSEventType t)
{
	switch (t) {
	case NSEventTypeKeyDown:
	case NSEventTypeKeyUp:
	case NSEventTypeFlagsChanged:
	case NSEventTypeLeftMouseDown:
	case NSEventTypeLeftMouseUp:
	case NSEventTypeLeftMouseDragged:
	case NSEventTypeRightMouseDown:
	case NSEventTypeRightMouseUp:
	case NSEventTypeRightMouseDragged:
	case NSEventTypeOtherMouseDown:
	case NSEventTypeOtherMouseUp:
	case NSEventTypeOtherMouseDragged:
	case NSEventTypeMouseMoved:
	case NSEventTypeScrollWheel:
	case NSEventTypeTabletPoint:
	case NSEventTypeTabletProximity:
		return true;
	default:
		return false;
	}
}

/* A mouse event: the types whose subtype may be read, a tablet's among
 * them. Asked of another type, AppKit raises. */
static bool is_mouse_event(NSEventType t)
{
	switch (t) {
	case NSEventTypeLeftMouseDown:
	case NSEventTypeLeftMouseUp:
	case NSEventTypeLeftMouseDragged:
	case NSEventTypeRightMouseDown:
	case NSEventTypeRightMouseUp:
	case NSEventTypeRightMouseDragged:
	case NSEventTypeOtherMouseDown:
	case NSEventTypeOtherMouseUp:
	case NSEventTypeOtherMouseDragged:
	case NSEventTypeMouseMoved:
		return true;
	default:
		return false;
	}
}

/* The pen came into range or left it: its own event, or a mouse event's
 * subtype, read here before AppKit routes it, since one with no window
 * reaches no view. Coming in says which end and which device, for the
 * readings that follow; leaving is one app_pen() without FNL_PEN_IN_RANGE,
 * on the window the pen last read on where that is still one of the host's,
 * else on the event's. */
static void pen_proximity(Host *h, App *t, NSEvent *e)
{
	if (e.type != NSEventTypeTabletProximity &&
		!(is_mouse_event(e.type) &&
		  e.subtype == NSEventSubtypeTabletProximity))
		return;
	if (e.isEnteringProximity) {
		const NSPointingDeviceType d = e.pointingDeviceType;
		pen_eraser = d == NSPointingDeviceTypeEraser;
		pen_puck   = d == NSPointingDeviceTypeCursor;
		return;
	}
	const bool was    = pen_in;
	const bool eraser = pen_eraser;
	const App *last   = pen_app;
	pen_in            = false;
	pen_app           = NULL;
	pen_eraser        = false;
	pen_puck          = false;
	if (!was)
		return;
	App *to = NULL;
	for (App *w = h ? h->windows : NULL; w; w = w->next)
		if (w == last && w->backend_state)
			to = w;
	if (!to && t && t->backend_state)
		to = t;
	if (to)
		app_pen(to, to->ptr_x, to->ptr_y, 0.0f, 0.0f, 0.0f,
				eraser ? FNL_PEN_ERASER : 0u);
}

/* The keyboard's media keys: AppKit delivers these as a system-defined event
 * rather than a key, so MAC_KEYS has no row for them. Subtype 8 is the
 * auxiliary control buttons and data1 packs the key in its high byte,
 * whether it went down (0x0a) or up (0x0b) in the middle, and the repeat flag
 * in the low one -- NX_KEYTYPE_SOUND_UP is 0, SOUND_DOWN 1, MUTE 7. */
static bool cocoa_media_key(App *a, NSEvent *e)
{
	if (e.type != NSEventTypeSystemDefined || e.subtype != 8)
		return false;
	const unsigned data = (unsigned)e.data1;
	FnlKey k;
	switch ((data >> 16) & 0xff) {
	case 0:  k = FNL_KEY_VOLUME_UP;   break;
	case 1:  k = FNL_KEY_VOLUME_DOWN; break;
	case 7:  k = FNL_KEY_MUTE;        break;
	default: return false;
	}
	/* Down, up or a repeat, from the two flags data1 packs: bit 0 is the
	 * repeat and the middle byte the state. A release takes app_key(), or the
	 * held set never clears and the caller never sees the edge; a repeat takes
	 * app_key_repeat(), or a held volume key re-fires its binding once each,
	 * which no binding may. */
	const bool down   = ((data >> 8) & 0xff) == 0x0a;
	const bool repeat = (data & 1u) != 0;
	if (!down)
		app_key(a, k, false);
	else if (repeat)
		app_key_repeat(a, k);
	else
		app_key(a, k, true);
	return true;
}

/* The window an event belongs to. AppKit names it, and a host of several
 * windows has one pump, so what a key or a mouse reports is that window's --
 * a media key has no window and is the pump's own. */
static App *win_for_event(Host *h, NSEvent *e)
{
	NSWindow *w = e.window;
	if (!w || !h)
		return NULL;
	for (App *a = h->windows; a; a = a->next)
		if (a->backend_state && WIN(a->backend_state) == w)
			return a;
	return NULL;
}

/* One turn: wait for an event, then dispatch it and whatever else is queued
 * rather than going back to sleep between each. The wakeup's own event ends
 * the wait and is dispatched to nobody. */
static void cocoa_pump(App *a, int timeout_ms)
{
	@autoreleasepool {
		/* The caller's descriptors, whose one-shot callbacks the last turn
		 * spent, armed again for this wait. */
		watch_rearm(a->host);
		/* The caller's own bound where it has one (fnl_pump()), and for ever
		 * otherwise: a run loop waits. */
		NSDate *until = timeout_ms >= 0
			? [NSDate dateWithTimeIntervalSinceNow:(double)timeout_ms / 1000.0]
			: NSDate.distantFuture;
		pump_waiting = true;
		NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny
										untilDate:until
										   inMode:NSDefaultRunLoopMode
										  dequeue:YES];
		pump_waiting = false;
		while (e) {
			/* Stamped for fnl_input_latency_ms() with the event's own
			 * time, which is the system's uptime when it was made, and on
			 * the window it came from. */
			if (!(e.type == NSEventTypeApplicationDefined &&
				  e.subtype == FNL_WAKE_SUBTYPE)) {
				App *t = win_for_event(a->host, e);
				if (!t)
					t = a;
				if (is_input_event(e.type))
					app_input_age(t, NSProcessInfo.processInfo.systemUptime -
										 e.timestamp);
				/* A media key is answered here and reaches nobody else; the
				 * rest is AppKit's, a pen's proximity after it is read. */
				pen_proximity(a->host, t, e);
				if (!cocoa_media_key(t, e))
					[NSApp sendEvent:e];
			}
			pump_waiting = true;
			e = [NSApp nextEventMatchingMask:NSEventMaskAny
								   untilDate:NSDate.distantPast
									  inMode:NSDefaultRunLoopMode
									 dequeue:YES];
			pump_waiting = false;
		}
	}
}

/* Any thread, or a signal handler: a write and nothing else. The host's
 * pipe, so a window with no backend_state of its own -- a failed creation --
 * still wakes the pump. */
static void cocoa_wakeup(App *a)
{
	struct BackendHostState *hs = app_backend_host(a);
	if (hs && hs->wake_fd[1] >= 0) {
		const char b = 1;
		ssize_t n = write(hs->wake_fd[1], &b, 1);
		(void)n;              /* a full pipe is a wakeup already owed */
	}
}

static bool cocoa_window_on_screen(const App *a)
{
	return fnl_atomic_load_u32(&a->backend_state->hidden) == FNL_HIDDEN_NONE;
}

static FnlHiddenReason cocoa_hidden_reason(const App *a)
{
	return (FnlHiddenReason)fnl_atomic_load_u32(&a->backend_state->hidden);
}

static void cocoa_update_scale(App *a)
{
	struct BackendState *p = a->backend_state;
	@autoreleasepool {
		NSWindow *w = WIN(p);
		double backing = w.backingScaleFactor;
		if (!(backing > 0.0))
			backing = 1.0;
		const bool moved = backing != p->backing;
		if (p->backing > 0.0)
			app_reticle_scale(a, backing / p->backing);
		p->backing = backing;
		LAYER(p).contentsScale = backing;
		(void)app_publish_scale(a, resolve_scale120(a, backing));
		hold_floor(a);
		/* The output is reported in points, so a scale change restates it;
		 * and the size, whose points the backing just moved under. */
		publish_output(a, true);
		if (moved)
			publish_size(a);
	}
}

/* The window asked for, in the library's points: app_request_size() has
 * gated it and added the bar. The top left stays where it is, which AppKit's
 * bottom-left origin does not do by itself. */
static void cocoa_request_size(App *a, int w_pt, int h_pt)
{
	struct BackendState *p = a->backend_state;
	/* The state is left at the animation's start, and AppKit puts the
	 * window's old frame back inside it: asked as it ends (fs_settle()). */
	if (p->fs_transition) {
		p->fs_size_w = w_pt;
		p->fs_size_h = h_pt;
		return;
	}
	@autoreleasepool {
		NSWindow *w = WIN(p);
		NSRect f = w.frame;
		const CGFloat top = NSMaxY(f);
		f.size = NSMakeSize(held(from_pt(a, w_pt), 1.0, WIN_SIDE_MAX),
							held(from_pt(a, h_pt), 1.0, WIN_SIDE_MAX));
		f.origin.y = top - f.size.height;
		[w setFrame:f display:YES animate:NO];
	}
}

/* Inside AppKit's animation a toggle is ignored, and the caller -- told
 * the new state as the animation starts (windowWill...) -- may ask again
 * before it ends: kept then, and asked as it ends (fs_settle()). */
static void cocoa_set_fullscreen(App *a, bool on)
{
	struct BackendState *p = a->backend_state;
	if (p->fs_transition) {
		p->fs_owed = on ? 1 : 2;
		return;
	}
	/* A direct ask is the last word, for the state the window has too: an
	 * owed one from a transition it crossed is let go. */
	p->fs_owed         = 0;
	p->fs_settle_tries = 0;
	@autoreleasepool {
		NSWindow *w = WIN(p);
		const bool now = (w.styleMask & NSWindowStyleMaskFullScreen) != 0;
		if (on != now)
			[w toggleFullScreen:nil];
	}
}

static void cocoa_set_maximized(App *a, bool on)
{
	struct BackendState *p = a->backend_state;
	/* Inside AppKit's animation a zoom is ignored, as a toggle is: kept,
	 * the last asked, and asked as the animation ends (fs_settle()). */
	if (p->fs_transition) {
		p->fs_max_owed = on ? 1 : 2;
		return;
	}
	@autoreleasepool {
		NSWindow *w = WIN(p);
		if (a->is_fullscreen || on == (bool)w.zoomed)
			return;
		[w zoom:nil];
	}
}

/* A frame in the y-down points app_place_on_output() works in: AppKit's
 * origin is the bottom-left, so the top edge is the y, negated. */
static FnlRect rect_down(NSRect r)
{
	const FnlRect f = { (int)lround(r.origin.x), (int)lround(-NSMaxY(r)),
						(int)lround(r.size.width),
						(int)lround(r.size.height) };
	return f;
}

/* To the screen of this name, keeping the window's size, where
 * app_place_on_output() puts it in that screen's visible frame. A zoomed
 * window is zoomed there: its frame is the visible frame. A fullscreen
 * window is a Space of its own, which AppKit leaves and enters through an
 * animation of its own (fs_settle()), so it stays where it is, with a line
 * saying so; the bar, and its output box, are not shown then. The change
 * of screen arrives as windowDidChangeScreen, which publishes it. */
static void cocoa_set_output(App *a, const char *name)
{
	struct BackendState *p = a->backend_state;
	@autoreleasepool {
		NSWindow *w = WIN(p);
		NSArray<NSScreen *> *screens = NSScreen.screens;
		char names[OUTPUTS_MAX][OUTPUT_NAME_MAX];
		const int n = screens_named(screens, names, OUTPUTS_MAX);
		NSScreen *to = nil;
		for (int i = 0; i < n && !to; i++)
			if (strcmp(names[i], name) == 0)
				to = screens[i];
		NSScreen *from = w.screen;
		if (!to || !from)
			return;
		/* As cocoa_request_size(), and before the window's own output is
		 * answered with nothing: it is the last one asked for as well. */
		if (p->fs_transition && !a->is_fullscreen) {
			snprintf(p->fs_output, sizeof p->fs_output, "%s", name);
			return;
		}
		if (screen_id(to) == screen_id(from))
			return;
		if (a->is_fullscreen) {
			fnl_log(FNL_LOG_INFO, "a fullscreen window is a Space of its own "
					"and stays where it is: not moved to %s", name);
			return;
		}
		if (w.zoomed) {
			[w setFrame:to.visibleFrame display:YES animate:NO];
			return;
		}
		const NSRect f = w.frame;
		const FnlRect fr = rect_down(from.visibleFrame);
		const FnlRect tr = rect_down(to.visibleFrame);
		const FnlRect wr = rect_down(f);
		int nx, ny;
		app_place_on_output(wr.x, wr.y, wr.w, wr.h, &fr, &tr, &nx, &ny);
		[w setFrameOrigin:NSMakePoint(nx, -ny - f.size.height)];
	}
}

static void cocoa_minimize(App *a)
{
	struct BackendState *p = a->backend_state;
	if (p->fs_transition) { /* as cocoa_set_maximized() */
		p->fs_min_owed = true;
		return;
	}
	@autoreleasepool {
		[WIN(p) miniaturize:nil];
	}
}

/* ---- the seam's move and resize ------------------------------------------ */

/* The MCP port asks (FNL_MCP_WARP=1) for the desktop's cursor to be put at a
 * point of the window, in the display space's coordinates, whose origin is
 * the top left of the main display. The move comes back as a mouseMoved like
 * a hand's. A captured pointer is the reticle's. */
static void cocoa_pointer_warp(App *a, double x_pt, double y_pt)
{
	struct BackendState *p = a->backend_state;
	if (a->pointer_captured)
		return;
	@autoreleasepool {
		const NSPoint in_view = NSMakePoint(from_pt(a, x_pt), from_pt(a, y_pt));
		const NSPoint in_win = [VIEW(p) convertPoint:in_view toView:nil];
		const NSPoint on_screen = [WIN(p) convertPointToScreen:in_win];
		const CGFloat top = NSScreen.screens.firstObject.frame.size.height;
		CGWarpMouseCursorPosition(CGPointMake(on_screen.x, top - on_screen.y));
		/* The warp suppresses local events for a moment by default. */
		CGAssociateMouseAndMouseCursorPosition(true);
	}
}

/* AppKit's own drag, which snaps and tiles as a titlebar's does, handed the
 * press that is still held: the move is asked for past the slop, a turn or
 * more after the mouse-down, and AppKit takes that one as late as this. */
static void cocoa_begin_move(App *a)
{
	struct BackendState *p = a->backend_state;
	@autoreleasepool {
		NSEvent *e = p && p->left_held ? (__bridge NSEvent *)p->left_down
									   : nil;
		if (!e || !(NSEvent.pressedMouseButtons & 1))
			return;
		[WIN(a->backend_state) performWindowDragWithEvent:e];
		/* AppKit's drag keeps the release, as the resize loop's does: the
		 * caller saw the press and is owed the up, or a drag-to-look stayed
		 * held until the pointer next moved. */
		const NSPoint end =
			[VIEW(p) convertPoint:WIN(p).mouseLocationOutsideOfEventStream
						  fromView:nil];
		left_release(a, NSMakePoint(to_pt(a, end.x), to_pt(a, end.y)));
	}
}

/* No AppKit call resizes a window from an edge it does not draw, so the
 * resize is run here: the frame follows the pointer from the press until
 * the button comes up, held at the floor, in the tracking mode, where the
 * wakeup still reaches the drain. Each step is a setFrame, whose
 * windowDidResize publishes it. */
static void cocoa_begin_resize(App *a, Edge edge)
{
	struct BackendState *p = a->backend_state;
	/* Only with the button down: the loop ends at its release, and one
	 * started without a press would wait for the next. */
	if (edge <= EDGE_NONE || edge >= EDGE_COUNT || p->resizing ||
		a->is_fullscreen || !(NSEvent.pressedMouseButtons & 1))
		return;
	@autoreleasepool {
		NSWindow *w = WIN(p);
		const NSRect start = w.frame;
		const NSPoint m0 = NSEvent.mouseLocation;
		const NSSize least = floor_size(a);
		const bool L = edge == EDGE_L || edge == EDGE_TL || edge == EDGE_BL;
		const bool R = edge == EDGE_R || edge == EDGE_TR || edge == EDGE_BR;
		const bool T = edge == EDGE_T || edge == EDGE_TL || edge == EDGE_TR;
		const bool B = edge == EDGE_B || edge == EDGE_BL || edge == EDGE_BR;

		p->resizing = true;
		for (;;) {
			@autoreleasepool {
				NSEvent *e = [NSApp
					nextEventMatchingMask:NSEventMaskLeftMouseDragged |
										  NSEventMaskLeftMouseUp
								untilDate:NSDate.distantFuture
								   inMode:NSEventTrackingRunLoopMode
								  dequeue:YES];
				if (!e || e.type == NSEventTypeLeftMouseUp)
					break;
				const NSPoint m = NSEvent.mouseLocation;
				const CGFloat dx = m.x - m0.x, dy = m.y - m0.y;
				NSRect f = start;
				/* Screen y counts up: the top edge is the far end. */
				if (R)
					f.size.width = fmax(start.size.width + dx, least.width);
				if (L) {
					f.size.width = fmax(start.size.width - dx, least.width);
					f.origin.x = NSMaxX(start) - f.size.width;
				}
				if (T)
					f.size.height = fmax(start.size.height + dy, least.height);
				if (B) {
					f.size.height = fmax(start.size.height - dy, least.height);
					f.origin.y = NSMaxY(start) - f.size.height;
				}
				if (!NSEqualRects(f, w.frame))
					[w setFrame:f display:YES animate:NO];
			}
		}
		p->resizing = false;
		/* The release was this loop's, and the caller saw the press. */
		const NSPoint end =
			[VIEW(p) convertPoint:w.mouseLocationOutsideOfEventStream
						 fromView:nil];
		left_release(a, NSMakePoint(to_pt(a, end.x), to_pt(a, end.y)));
	}
}

/* The floor moved: a custom bar asked for more room than the window has. */
static void cocoa_apply_size_bounds(App *a)
{
	@autoreleasepool {
		hold_floor(a);
		NSWindow *w = WIN(a->backend_state);
		/* The size it comes back to is looked at then, and one inside
		 * fullscreen's animation is AppKit's to put there. */
		if (a->is_fullscreen || a->is_maximized || w.miniaturized ||
			a->backend_state->fs_transition)
			return;
		const NSSize least = floor_size(a);
		NSRect f = w.frame;
		if (f.size.width >= least.width && f.size.height >= least.height)
			return;
		const CGFloat top = NSMaxY(f);
		f.size.width = fmax(f.size.width, least.width);
		f.size.height = fmax(f.size.height, least.height);
		f.origin.y = top - f.size.height;
		[w setFrame:f display:YES animate:NO];
	}
}

/* ---- the clipboard ----------------------------------------------------------
 *
 * The general pasteboard, as plain text both ways. AppKit holds the text, or
 * asks the program that promised it and waits, here on the main thread, which
 * is the one a pasteboard is read from: app_launch() shortens the wait. It
 * raises an exception for an error that is no timeout, and the drain's callers
 * are C up to main(), so each call ends its own. */

static void cocoa_clipboard_set(App *a)
{
	@autoreleasepool {
		NSString *s = [[NSString alloc] initWithBytes:a->clip_out
											   length:a->clip_out_len
											 encoding:NSUTF8StringEncoding];
		if (!s)
			return;
		@try {
			NSPasteboard *pb = NSPasteboard.generalPasteboard;
			[pb clearContents];
			[pb setString:s forType:NSPasteboardTypeString];
		} @catch (NSException *e) {
			fnl_log(FNL_LOG_WARN, "the pasteboard took no text (%s)",
					e.name.UTF8String ?: "");
		}
	}
}

/* Delivered even when there was nothing, because a request always gets its
 * event. */
static void cocoa_clipboard_request(App *a)
{
	@autoreleasepool {
		NSString *s = nil;
		@try {
			s = [NSPasteboard.generalPasteboard
				stringForType:NSPasteboardTypeString];
		} @catch (NSException *e) {
			fnl_log(FNL_LOG_WARN, "the pasteboard gave no text (%s)",
					e.name.UTF8String ?: "");
		}
		const char *u = s.UTF8String;
		app_clipboard_deliver(a, u, u ? strlen(u) : 0);
	}
}

/* ---- the rest ------------------------------------------------------------ */

static void cocoa_set_title(App *a, const char *utf8)
{
	/* Called from the request drain, which runs after cocoa_pump's pool has
	 * been popped: a title set every frame -- a rate, a clock -- would leave
	 * an NSString for every frame it changed on. */
	@autoreleasepool {
		WIN(a->backend_state).title =
			[NSString stringWithUTF8String:utf8] ?: @"";
	}
}

/* fnl_set_icon(): the application's icon, in the Dock and the switcher,
 * since a Mac shows no icon of a window's own -- so the last window to set
 * one sets it for the process. Every picture of the set is a representation
 * of one image as large in points as the largest is in pixels, so AppKit
 * picks among them as it does among an icns's. nil puts the bundle's back.
 * The drain's pool is popped, as for the title. */
static void cocoa_set_icon(App *a)
{
	@autoreleasepool {
		const AppIcon *ic = a->icon;
		if (!ic) {
			NSApp.applicationIconImage = nil;
			return;
		}
		const AppIconImage *big = &ic->img[ic->count - 1];
		NSImage *im = [[NSImage alloc] initWithSize:NSMakeSize(big->w, big->h)];
		for (int i = 0; i < ic->count; i++) {
			const AppIconImage *m = &ic->img[i];
			NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
				initWithBitmapDataPlanes:NULL
							  pixelsWide:m->w
							  pixelsHigh:m->h
						   bitsPerSample:8
						 samplesPerPixel:4
								hasAlpha:YES
								isPlanar:NO
						  colorSpaceName:NSDeviceRGBColorSpace
							bitmapFormat:NSBitmapFormatAlphaNonpremultiplied
							 bytesPerRow:m->w * 4
							bitsPerPixel:32];
			if (!rep.bitmapData)
				continue;
			memcpy(rep.bitmapData, m->rgba, (size_t)m->w * (size_t)m->h * 4u);
			/* Tagged once filled, as the cursor's is. */
			NSColorSpace *space    = NSColorSpace.sRGBColorSpace;
			NSBitmapImageRep *srgb =
				[rep bitmapImageRepByRetaggingWithColorSpace:space];
			if (srgb)
				rep = srgb;
			rep.size = im.size;
			[im addRepresentation:rep];
		}
		NSApp.applicationIconImage = im.representations.count ? im : nil;
	}
}

/* fnl_set_cursor() moved the shape: put it up now if the pointer is over
 * the window, rather than at its next move -- and over this one, not over
 * another window in front of it, whose shape is up. */
static void cocoa_cursor_changed(App *a)
{
	struct BackendState *p = a->backend_state;
	@autoreleasepool {
		const NSPoint m = [WIN(p) mouseLocationOutsideOfEventStream];
		const NSPoint v = [VIEW(p) convertPoint:m fromView:nil];
		if (!NSPointInRect(v, VIEW(p).bounds) ||
			[NSWindow windowNumberAtPoint:NSEvent.mouseLocation
				belowWindowWithWindowNumber:0] != WIN(p).windowNumber)
			return;
		Edge edge;
		const Zone z = deco_hit(a, to_pt(a, v.x), to_pt(a, v.y), &edge);
		cursor_apply(a, z, edge);
	}
}

/* Text entry went off with a composition up, or the caret moved: the input
 * method is told, so its window follows or goes. */
static void cocoa_text_input_changed(App *a)
{
	struct BackendState *p = a->backend_state;
	@autoreleasepool {
		if (!app_text_input(a))
			compose_discard(a);
		[VIEW(p).inputContext invalidateCharacterCoordinates];
	}
}

const FnlBackendVtbl fnl_backend_cocoa = {
	.name               = "Cocoa",
	.id                 = BACKEND_COCOA,
	.key                = "cocoa",
	.absent             = backend_always_present,
	.host               = backend_noop_host,
	.gpu_drivers        = backend_noop_gpu_drivers,
	.gpu_driver_set     = backend_noop_gpu_driver_set,
	.gpu_driver_held    = backend_noop_gpu_driver_held,
	/* No ring: the window is its frame, and the edges are an inner margin
	 * deco_hit() answers for. */
	.grab_ring          = 0,
	/* No invitation to draw: the layer's nextDrawable is the throttle. */
	.invites            = false,
	/* The size is AppKit's the moment it is set, with nobody to hold an
	 * answer for. */
	.ack_when_shown     = false,
	.is_output          = false,
	/* The process's: the one NSApplication, the wakeup pipe and the
	 * application delegate, made once; a window is made on them. */
	.host_open          = cocoa_host_open,
	.host_close         = cocoa_host_close,
	.window_open        = cocoa_open,
	.window_close       = cocoa_close,
	.pump               = cocoa_pump,
	.wakeup             = cocoa_wakeup,
	.thread_join        = backend_thread_join,
	.watch_add          = cocoa_watch_add,
	.watch_set          = cocoa_watch_set,
	.watch_del          = cocoa_watch_del,
	.check_error        = backend_noop_check_error,
	.flush              = backend_noop,
	.present_pixels     = backend_noop_present_pixels,
	.set_geometry       = backend_noop_set_geometry,
	.ack_configure      = backend_noop_ack_configure,
	.frame_request      = backend_noop,
	.frame_cancel       = backend_noop,
	.present_window_renew = backend_noop,
	.present_window_hold  = backend_noop,
	.present_due          = backend_noop,
	.frame_wait         = backend_frame_wait_shown,
	.window_on_screen   = cocoa_window_on_screen,
	.hidden_reason      = cocoa_hidden_reason,
	.pointer_warp         = cocoa_pointer_warp,
	.apply_scale        = backend_noop_apply_scale,
	.request_size       = cocoa_request_size,
	.nudge_size         = backend_noop,
	.set_fullscreen     = cocoa_set_fullscreen,
	.set_maximized      = cocoa_set_maximized,
	.minimize           = cocoa_minimize,
	.modes              = backend_noop_modes,
	.outputs            = backend_published_outputs,
	.set_mode           = backend_noop_set_mode,
	.set_output         = cocoa_set_output,
	.set_fit            = backend_noop,
	.begin_move         = cocoa_begin_move,
	.begin_resize       = cocoa_begin_resize,
	.apply_size_bounds  = cocoa_apply_size_bounds,
	.buffer_granularity = backend_noop_buffer_granularity,
	.update_scale       = cocoa_update_scale,
	.capture_pointer    = cocoa_capture,
	.release_pointer    = cocoa_release,
	.cursor_changed     = cocoa_cursor_changed,
	.text_input_changed = cocoa_text_input_changed,
	.clipboard_set      = cocoa_clipboard_set,
	.clipboard_request  = cocoa_clipboard_request,
	.set_title          = cocoa_set_title,
	.set_icon           = cocoa_set_icon,
};
