/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Everything about the Win32 backend that no other file may see: the window,
 * the module, and what the message loop has to remember between messages.
 */

#ifndef FNL_WIN32_STATE_H
#define FNL_WIN32_STATE_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/* The wakeup: a posted private message, the one thing that reliably wakes a
 * loop blocked in GetMessage. An event object would mean
 * MsgWaitForMultipleObjects and a handle set for a queue of one. */
#define FNL_WM_WAKEUP (WM_APP + 0)
/* Sent, not posted, by the render thread: make the child window frames are
 * presented into anew (win32_present_window_renew()), and paint the gap's
 * picture into the one they go into before its swapchain goes
 * (win32_present_window_hold()). wParam is the ask's ticket (ask_send()). */
#define FNL_WM_PRESENT_RENEW (WM_APP + 1)
#define FNL_WM_PRESENT_HOLD (WM_APP + 2)
/* Posted by the raw input thread: a captured pointer's reports are waiting
 * (rawin_forwarded()). */
#define FNL_WM_RAW (WM_APP + 3)
/* Posted by a paste's thread: it is done (clip_read_main()). Any program can
 * post it, so it carries nothing and what it says is looked up. */
#define FNL_WM_CLIP (WM_APP + 4)

/* The touch contacts a window follows at once: ten fingers, and room for a
 * screen that reports more. A contact past it is not the caller's. */
#define WIN32_TOUCH_MAX 16

struct RawIn;

/* What the host owns, beside the windows: the process module, the window
 * class every window is made from, the presentation child's class, the
 * raw-input thread that serves the process, and the process's raw mouse
 * registration. The connection a window server would own is here the
 * process's message queue, which is the pump's thread's already; there is
 * nothing to open. The host's state is in Host::backend_host,
 * and the window's own in App::backend_state. See DESIGN *A second window*. */
struct BackendHostState {
	HINSTANCE instance;
	/* Where a wake from any thread goes (win32_wakeup()): one live window's
	 * handle, moved to another as it closes, and the pump's thread where
	 * there is none. Never a window's own state, which its close frees
	 * while a thread may still hold its App. */
	FnlAtomicPtr wake_hwnd;
	DWORD pump_thread;
	/* FNL_WNDCLASS, and whether this host may unregister it: a class a
	 * previous Fenestal in the process left behind exists and is good to
	 * make a window from, but is not this host's to remove. */
	ATOM wndclass;
	bool wndclass_ours;
	/* FNL_PRESENT_CLASS, and whether it is this host's to remove. Non-zero
	 * is "there is one": registering a name that exists returns 0, so a
	 * class someone else made is asked for by name and marked with 1. */
	ATOM present_class;
	bool present_class_ours;
	struct RawIn *rawin; /* the process's raw-input thread, or NULL */
	/* How many windows have confined and hidden the pointer. ClipCursor and
	 * ShowCursor are the process's -- one pointer, one clip, one counter --
	 * so the first window to capture applies them, the last to release gives
	 * them back, and a window releasing while another still holds it leaves
	 * that one's confinement on the pointer rather than taking it. [main] */
	int cursor_confined;

	/* The process's raw mouse registration, one a process has: the last
	 * window to want it owns it, since RegisterRawInputDevices is
	 * last-writer-wins, and a per-window flag cannot say whose the process
	 * has now. raw_target is the window it is pointed at -- the capturing
	 * one, else the one in front -- and raw_saved the program's own
	 * registration, as raw_point() last found the program holding it, put
	 * back by raw_give() when no window wants it. [main] */
	bool raw_owned;
	HWND raw_target;
	RAWINPUTDEVICE raw_saved;
	bool raw_saved_valid;
	/* shell32's SHAppBarMessage, opened at the first maximize as the app ID's
	 * entry is at open (win32_host_open()): where an auto-hidden taskbar is
	 * (max_client_rect()). As FnlLibFn's type, called through its own; NULL
	 * where shell32 has none. [main] */
	void (*appbar)(void);
	bool appbar_tried;
};

struct BackendState {
	HINSTANCE instance;
	HWND hwnd;
	/* The child window frames are presented into once a move to another
	 * GPU has made one, NULL until then, and its class, registered at the
	 * first. Written by the window's thread inside the message the render
	 * thread sends for it, which returns only once it is written; read by
	 * the render thread's bridges after that and by the window's thread. */
	HWND present;
	ATOM present_class;
	/* Whether the child has had a present since it was made, and
	 * App::present_calls when it was made: until the first, present_proc
	 * erases it with the frame the move read back, or black, which
	 * win32_flush() ends. Written by both threads and read by the
	 * window's, so atomic. */
	FnlAtomicBool present_presented;
	uint64_t present_calls_at_renew;
	/* The last thing the render thread asked of the window's thread with a
	 * bound (ask_send()): its ticket and where it is, ASK_*. [App::lock] */
	uint32_t ask_ticket;
	int ask_state;
	UINT ask_msg;

	/* Set while inside DestroyWindow, so the WM_DESTROY it provokes is not
	 * read as the user closing the window. */
	bool closing;

	/* The DPI the window is on, as Windows reports it: 96 is 100%. Converted
	 * to the library's 120ths by resolve_scale120(). */
	UINT dpi;

	/* The monitor the window is on, so that publishing the output costs one
	 * MonitorFromWindow while it has not changed. */
	HMONITOR monitor;

	/* Whether a WM_MOUSELEAVE has been asked for: Win32 sends one only on
	 * request, per entry. */
	bool tracking_leave;

	/* Pointer capture, whose flag is App::pointer_captured. The cursor is
	 * clipped and hidden, and relative motion comes from raw input:
	 * differences of position stop at the clip edge. The registration
	 * itself is the host's (BackendHostState::raw_owned). cursor_hidden is
	 * whether this backend has taken one off ShowCursor's process-wide
	 * display count. */
	bool cursor_hidden;

	/* The system's cursors by FnlCursor, loaded on first use. */
	HCURSOR cursors[FNL_CURSOR_WAIT + 1];
	/* fnl_set_cursor_image()'s picture as a cursor of this window's own,
	 * made from App::cursor_image when first shown (image_cursor()):
	 * the App::cursor_image_gen it was made from, and the one Windows
	 * would not make one from, which is not asked again. */
	HCURSOR image_cursor;
	uint32_t image_cursor_gen, image_failed_gen;
	/* fnl_set_icon()'s, made by win32_set_icon() at the sizes the system
	 * asks for and handed over by WM_SETICON, which does not take them:
	 * destroyed when replaced and after the window. NULL for the class's. */
	HICON icon_big, icon_small;

	/* When the paste on its way was asked for (win32_clipboard_request()). */
	double clip_at;

	/* The pending grow-back-to-the-floor timer, or 0; see arm_size_floor(). */
	UINT_PTR floor_timer;
	/* Set once a grow-back was refused, until the window is next seen at or
	 * above the floor. */
	bool floor_refused;

	/* Where the window was before going fullscreen, which Windows does not
	 * remember. A rectangle and a flag rather than a WINDOWPLACEMENT, which
	 * describes a window that has a frame; see win32_set_fullscreen(). */
	RECT saved_rect;
	UINT saved_dpi; /* and the density its pixels are at */
	bool saved_maximized;
	DWORD saved_style;

	/* The monitor's rectangle, held while the window is fullscreen; see
	 * WM_WINDOWPOSCHANGING. */
	RECT fs_rect;

	/* What was asked for while the window was minimized, spent once it is
	 * restored (iconic_settle()): Windows moves and restyles a minimized
	 * window's stub, not the window it comes back as. */
	bool owed_fs, owed_fs_on;
	bool owed_max, owed_max_on;
	bool owed_size;
	int  owed_w_pt, owed_h_pt;
	char owed_output[OUTPUT_NAME_MAX];

	/* One size at a time; see size_await(). The serial of the size last
	 * published, the one the frame's thread last presented an answer to,
	 * and the event it sets when it has. size_acked, size_ack_owed and
	 * size_ack_calls -- App::present_calls at the ack -- are that thread's
	 * and the renderer's waiter's, which releases the size once its frame
	 * is shown (win32_ack_release()), so they are taken under ack_lock. */
	HANDLE size_event;
	uint32_t size_serial;
	/* What that serial was published with, in pixels: nothing else is a size
	 * to say again (publish_size()). All zero while the window is hidden. */
	struct {
		int w, h, s120;
		bool fullscreen, maximized;
	} said;
	/* An input method's composition is up (WM_IME_STARTCOMPOSITION to
	 * its end): its windows are placed again where the window moves, for an
	 * input method that took the client's coordinates to the screen's
	 * when they were set (imm_place()). Window thread. */
	bool ime_composing;
	FnlAtomicU32 size_shown;
	FnlAtomicBool size_live;
	bool size_awaiting;
	FnlMutex ack_lock;
	uint32_t size_acked;
	bool size_ack_owed;
	uint64_t size_ack_calls;

	/* The first half of a surrogate pair, held between the two WM_CHAR that
	 * carry one character outside the basic plane. Zero when none is. */
	uint32_t char_high;
	/* The key down last types nothing (app_key(), app_key_repeat()): the
	 * characters TranslateMessage queued behind it are dropped, until a key
	 * comes up or the focus moves. Pump thread. */
	bool char_mute;

	/* The Shift keys whose release Windows made up round a keypad key with
	 * Num Lock on, and which the caller still holds (win32.c,
	 * shift_made_up()): bit 0 the left, bit 1 the right. Pump thread. */
	uint8_t shift_hidden;

	/* The touchscreen (win32.c, *the touchscreen and the pen*): each
	 * contact that came down in the client area, where it was last in
	 * window points for its cancel, and whether it is Windows' primary
	 * one, whose mouse messages are the pointer's. Pump thread, all of
	 * these. */
	struct {
		UINT32 id;
		double x, y;
		bool primary;
	} touches[WIN32_TOUCH_MAX];
	int touch_n;
	/* The left button held is a finger's (the mouse message promoted from
	 * a touch), so its release by on_capture_lost() is a touch's too. */
	bool touch_left;
	/* The pointer's enter was a finger's, which under no_touch_pointer the
	 * caller was not told: the mouse's own next motion tells it, and the
	 * leave goes as the enter went. */
	bool touch_entered;
	/* A pen is in range over the client area, and where it was last, for
	 * the reading that says it has gone. */
	bool pen_in_range;
	double pen_x, pen_y;
};

/* The window the renderer presents into: the child a move made, or the
 * window itself. */
static inline HWND win32_present_hwnd(const struct BackendState *p)
{
	return p->present ? p->present : p->hwnd;
}

#endif /* FNL_WIN32_STATE_H */
