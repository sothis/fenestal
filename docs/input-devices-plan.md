# Touch, pen, gamepads and joysticks: a plan

Written 2026-12-15 against `b97844f` (1.2 in preparation; 1.1.0 the last
tag), by reading the tree: nothing here was built or run for it. Line
numbers are HEAD's at that commit. It is a plan for a post-1.2 release, not
a spec -- the decisions in section 9 become DESIGN *Touch*, *Pen* and
*Gamepads*, with their measurements, before the code is written. It is the
input half that `docs/mobile-plan.md` leans on: that plan's M3 (touch) and
M8 (the MCP `touch` tool) are designed here, for the desktop and the phones
alike.

**Status, 2026-12-16: built into 1.2**, not after it, since 1.2 was untagged.
DESIGN *Touch and pen* and *Gamepads and joysticks* are the record; what
follows is the plan as it was, and where the result differs:

- Q1 as proposed, the flag negative: `no_touch_pointer`, since an older
  caller reads zero. Q2-Q6 as proposed. Q7: `pads_in_background` beside
  `pads`. Q8 is still open.
- The pads take fixed slots (`FNL_PAD_MAX`), so there is no
  `fnl_pad_count()` and no `fnl_pad_info()`: what it would have said is
  `FnlPadState`'s.
- The evdev scan is not shared with KMS (I9, G3): the pad reader scans,
  hears and opens its own nodes, since KMS's scan is bound up with its grab
  and its devd reading; a joystick is no node KMS reads.
- Win32's and Cocoa's pads are XInput and GameController alone (G4, G5):
  raw HID and Windows.Gaming.Input wait, and GameController's rumble too.

**The verdict.** All of it is additive under the 1.x rules, and none of it
needs a new library on any link line. Touch and pen are the window
server's, a backend's work each, and on Wayland one of them is a defect
today rather than a missing feature. Gamepads and joysticks are not the
window server's on any desktop: they are a subsystem of the process, shaped
as `src/audio/` is, with a backend per system. The API wants settling first
and once, since the phones need the same touch events.

---

## 1. What the tree has today

- **Touch on Wayland does nothing.** `seat_caps()` (`wayland.c:2047`) binds
  the keyboard (`:2052`) and the pointer (`:2072`) and nothing else; no
  `wl_touch` is ever asked for, and a Wayland compositor makes no pointer
  out of a touch. A finger on a touchscreen under GNOME, KDE or sway reaches
  no fenestal window -- and since the bar is the library's, the window
  cannot even be moved by one. This is the one item here that is a defect.
- **X11** gets the server's pointer emulation of a touch, which every core
  client gets: one contact works, as a left button. No multi-touch.
- **Win32** handles no `WM_POINTER`, so `DefWindowProc` turns a touch into
  mouse messages: one contact works, with Windows' press-and-hold delay for
  a right click and its feedback ring.
- **KMS** reads a touchscreen and a tablet on purpose (DESIGN *KMS*, *Input
  is evdev, read by the backend*): `kind_of()` (`kms.c:2657`) calls anything
  absolute with a button `KMS_TABLET` (`kms_state.h:161`), mapped onto the
  output, and `touch_flush()` (`kms.c:2622`) posts its touch as a left
  button at the report's end. One contact: the multi-touch slots are not
  read, and pressure and tilt are dropped.
- **Cocoa** has no touchscreen to read; a pen's pressure and tilt arrive on
  NSEvent and are dropped.
- **Gamepads and joysticks**: nothing, anywhere. `kind_of()` gives a pad a
  kind of zero (no letters, no relative axes, no `BTN_LEFT` or `BTN_TOUCH`),
  so KMS opens it, classifies it and leaves it.
- **The promise.** The header's stability block (`fenestal.h:86`) lists
  "touch, pen and gamepad input" under what 1.0 is not; `TODO.md` *After
  1.0* carries them as one line. The lab has no touchscreen or tablet, which
  `TODO.md`'s preamble already records as hardware the lab will not get.

What the tree gives that this plan builds on:

- **The evdev machinery.** KMS's scan of `/dev/input` (`inputs_scan()`,
  `kms.c:3084`), its pre-classification from sysfs that opens no node it
  need not (`input_sysfs_kind()`, `:2781`), hotplug by inotify
  (`inputs_hotplug()`, `:3095`) and FreeBSD's devd (`devd_read()`,
  `:6995`): all a pad reader needs on Linux and FreeBSD, written once and
  measured (DESIGN *KMS opened every node of /dev/input*).
- **A process-level subsystem's shape.** `src/audio/` names no window
  server and no graphics API, needs no `FnlApp`, opens every runtime at run
  time and has a backend per system (`pipewire.c`, `wasapi.c`,
  `coreaudio.c`). A pad subsystem is the same shape.
- **X11's extension plumbing.** `x11_ext.c` already encodes RandR, XKB,
  SYNC and Present by hand, with the Generic Event Extension Present's
  events need. XInput 2's events are generic events too, so XI2 is one more
  extension in that file, not a new mechanism.
- **Hands for the harness.** `tools/drive/uinput_hands.c` makes uinput
  devices as root on the Linux and FreeBSD bare machines (`device()`,
  `:54`); a multi-touch screen, a pen and a gamepad are three more.
- **The MCP port** (`src/core/mcp.c`, `pointer` at `:2481`) puts input in
  where the backend's would go; `touch` and `pad` tools sit beside it.

## 2. The rules any new input obeys

- **`FnlEvent` does not grow** (48 bytes, `fenestal.h:1250`; the union has
  32 after `type`, `input_age` and `time`). A payload fits in 32 bytes or is
  fetched by a getter, as the composition and the clipboard are.
- **The union's members are frozen too.** `FnlButtonEvent` has room in its
  padding, but the header freezes it, so a pointer event cannot carry a
  "this came from a finger" bit. Where that matters it is a policy, not a
  field (Q1).
- **Enums are appended.** Each new event type wants its line in `echo.c`
  and its row in `tools/check-tables.c`; each new function a node in
  `fenestal.map`, the ABI baseline (`tools/abi/`), a comment, a thread tag
  and a caller the build makes (`tools/headercheck.c` `CALLERS`);
  `CHANGELOG.md` a line.
- **The queue is 256 slots** (`EVENT_QUEUE_MAX`, `app.h:356`) and only
  motion coalesces, by merging into the event most recently pushed
  (`events.c:17`, `:46`). A pad reports at 250 to 1000 Hz with its axes
  interleaved -- left X, left Y, left X -- so that merge never fires, and the
  queue would fill and come back as `FNL_EVENT_LOST`. **Axes are not
  events** (G2).
- **No new link-line entry.** Every runtime that is not the system's is
  opened at run time (`core/dynlib.h`). Windows' `xinput1_4.dll` and
  `hid.dll` are the system's and are loaded with `LoadLibrary` all the same,
  as the others are. macOS's GameController is a system framework but a new
  one on the consumer's line: it is opened at run time (Q3). GameInput,
  Microsoft's newer API, ships as a redistributable and is out.
- **Lifecycle notifications are diffed once a frame** in
  `events_post_state()` (`events.c:292`); a pad's connect and disconnect
  are input, posted as they happen, as a key is.
- **Layering.** `tools/check-layering.c`: `src/pad/` names no window
  server and no graphics API, as `src/audio/` does not; the backends' new
  touch and pen code names no graphics API.

## 3. The API

### I1. Touch

As `docs/mobile-plan.md` M3 has it, unchanged: append
`FNL_EVENT_TOUCH_DOWN`, `_MOVE`, `_UP` and `_CANCEL`, one event a contact a
change, with

```c
typedef struct {
    int    id;        /* the contact, stable for its sequence */
    double x, y;      /* logical points, as a motion event's */
    float  pressure;  /* 0..1, or 1.0 where the device has none */
} FnlTouchEvent;      /* 32 bytes with its padding */
```

`_MOVE` coalesces per contact: a move merges into the newest queued move of
the same `id`, searched back past other contacts' moves and nothing else, so
a press or a release is never crossed. `input_age` carries the device's
stamp. `_CANCEL` is every contact the window loses at once -- a focus
taken, a compositor's gesture, the app suspended -- one event a contact, so
a caller drops exactly what it held. A snapshot getter is left out, as in
M3: each change is one event.

### I2. Touch and the pointer

The library's own titlebar, its controls and the hit test are driven by the
pointer path (`deco_press()`, `deco_drag()`, `app_pointer_button()` at
`app.c:2407`). They must work under a finger whatever the caller chose, so
**the core drives them from the first contact always**: a first contact on
the bar drags the window (on Wayland `xdg_toplevel.move` with the touch's
serial, which the protocol takes), on a control presses it, at an edge
resizes. A second finger while the first is held is the caller's alone.

Whether the caller *also* receives the first contact as `FNL_EVENT_BUTTON`
and `FNL_EVENT_MOTION` is Q1. Proposed: an appended `FnlInitDesc` field,
`touch_as_pointer`, on unless asked off, so a program written for a mouse
works on a touchscreen unchanged and a program that reads touch turns it
off and sees each finger once. A contact the core consumed (a drag of the
bar) is not delivered as touch either.

### I3. Pen

A pen is a pointer as well as a pen: its moves and its tip arrive as
`FNL_EVENT_MOTION` and `FNL_EVENT_BUTTON` (the tip a left button, the
barrel buttons right and middle), so every existing interface works with it.
Beside each, `FNL_EVENT_PEN` carries the readings for the same moment:

```c
typedef struct {
    double   x, y;          /* logical points */
    float    pressure;      /* 0..1 */
    float    tilt_x, tilt_y;/* degrees, -90..90 */
    uint32_t flags;         /* FNL_PEN_ERASER, FNL_PEN_IN_RANGE,
                               FNL_PEN_TIP, FNL_PEN_BARREL_1/2 */
} FnlPenEvent;              /* 32 bytes */
```

Distance, rotation, the airbrush wheel, a second pen and the tablet pad's
buttons, rings and strips do not fit and are not in the first release; were
they wanted, they are a `fnl_pen_state()` snapshot with `size`. A pen's
move is a motion and a pen event pushed as a pair, so the pair coalesces
into the newest pair -- motion's merge into the most recent event alone
would never meet the motion behind the pen event. A pen is always a
pointer as well (Q1): nothing breaks for a caller that reads both.

### I4. Gamepads and joysticks: devices

Two layers, as SDL's and the browsers' Gamepad API are:

- a **joystick** is the device as it reports: a name, a stable id, N axes,
  M buttons, H hats. Flight sticks, wheels, pedals and throttles are
  joysticks and nothing more.
- a **gamepad** is a joystick the library maps onto one standard layout:
  south, east, west, north; two shoulders, two triggers (axes, 0..1), two
  sticks (axes, -1..1, y down) and their clicks; the d-pad as four buttons;
  start, back, guide. `FnlPadButton` and `FnlPadAxis` are pinned enums,
  appended only, as `FnlKey` is.

```c
typedef struct {
    int      pad;      /* the device, as fnl_pad_count() lists it */
    int      control;  /* an FnlPadButton, or a joystick button's index */
    float    value;    /* 1 pressed, 0 released; a hat: its direction */
    uint32_t flags;    /* FNL_PAD_RAW where `control` is the joystick's */
} FnlPadEvent;
```

Events: `FNL_EVENT_PAD_ADDED` and `_REMOVED` (`pad` alone), and
`FNL_EVENT_PAD_BUTTON` for every button edge, mapped or raw, never
coalesced -- an edge lost is a jump that never happened.

### I5. Gamepads and joysticks: the snapshot

Axes are read, not queued (G2): `fnl_pad_state(app, pad, &state)` fills an
`FnlPadState` with `size`, taken once a frame -- every axis's latest value,
every button held, the device's stamp of its last report -- under the pad
subsystem's lock. `fnl_pad_count()`, `fnl_pad_name()` (copied out, as
`fnl_compose_text()` is), `fnl_pad_info()` (vendor, product, the counts,
whether it is mapped) complete it. A dead zone is the caller's: the library
reports the device's values scaled and leaves them, as a browser does.

### I6. Rumble

`fnl_pad_rumble(app, pad, low, high, ms)`: two motors' strengths and a
duration, replaced by the next call. Where the device has none it answers
false. Trigger motors and haptic patterns are left out.

### I7. Gestures, sensors and the rest

Not in the first release, listed so that they are not forgotten:
- trackpad pinch, rotate and swipe (Wayland's
  `pointer-gestures-unstable-v1`, Cocoa's `magnifyWithEvent:` and
  `rotateWithEvent:`, Win32's precision touchpad, which wants
  DirectManipulation and is the hard one);
- a pad's motion sensors (a DualSense's gyro is an evdev node of its own),
  touchpad and light bar;
- telling two mice or two keyboards apart (`win32_rawin.c` already sees
  the device handle);
- 3D mice (HID).

## 4. Touch and pen, per backend

### I8. Wayland

- `wl_touch` from `seat_caps()` with the capability, released with it as
  the keyboard and pointer are (`seat` removal at `wayland.c:2353`).
  `down`, `motion` and `up` are I1's events; `frame` is the report's end,
  where the core's first-contact pointer (I2) is posted, as KMS's
  `touch_flush()` holds its touch to the report's end; `cancel` is I1's
  `_CANCEL` for every contact. `shape` and `orientation` (version 6) are
  ignored. Core protocol: no new XML.
- The pen: `tablet-v2` (`protocols/tablet-v2.xml` -- stable in
  wayland-protocols as `tablet-v2` or its unstable predecessor, whichever
  the installed copy has; to be checked against the versions the CI
  runners install). `zwp_tablet_tool_v2` gives position, pressure
  (0..65535), tilt in degrees, buttons and proximity; the seat's tablet is
  bound once, per seat as everything else here is.

### I9. KMS

- Multi-touch protocol B: `ABS_MT_SLOT` and `ABS_MT_TRACKING_ID` per
  contact, a tracking id of -1 the contact's end, `SYN_REPORT` the frame.
  The single-contact path becomes the first slot's; the mapping onto the
  output (or onto every window's side by side) is the one `KMS_TABLET`
  already has.
- A pen: `BTN_TOOL_PEN` and `BTN_TOOL_RUBBER`, `ABS_PRESSURE` scaled by its
  `EVIOCGABS` range, `ABS_TILT_X`/`_Y` by theirs, `BTN_STYLUS` and
  `BTN_STYLUS2`. `kind_of()` grows a `KMS_PEN` bit beside `KMS_TABLET`
  (a node with `BTN_TOOL_PEN`), and a touchscreen is told from a tablet
  by `INPUT_PROP_DIRECT`, which `kind_of()` already reads.
- The evdev reading is shared with the pad subsystem (G3): the scan, the
  sysfs pre-classification and hotplug move from `kms.c` into
  `src/backend/` (`evdev_scan.c`, beside `evdev_input.h`), and KMS keeps
  its grab and its pointer.

### I10. Win32

- `WM_POINTERDOWN`, `_UPDATE`, `_UP` and `WM_POINTERCAPTURECHANGED` (`_CANCEL`),
  with `GetPointerType()` telling touch from pen; `GetPointerTouchInfo()`
  and `GetPointerPenInfo()` for pressure (0..1024) and tilt; `user32`
  already on the line, Windows 8 and later. Not `EnableMouseInPointer`: the
  mouse stays on the messages it is on, where the raw input and the
  titlebar's `WM_NC*` handling are measured.
- Windows' press-and-hold right click, its feedback ring and its flicks are
  turned off for the window (`SetWindowFeedbackSetting`, and the
  `MicrosoftTabletPenServiceProperty` window property), since a caller
  that reads touch sees the hold as a held contact.
- A touch the window does not handle is passed on, so Windows' own
  emulation still reaches the non-client area where the library leaves it
  to Windows.

### I11. X11

XInput 2.2, hand-encoded in `x11_ext.c` beside the others: `XIQueryVersion`
(2.2), `XISelectEvents` for `XI_TouchBegin`, `_Update`, `_End` on the
window, and the generic events parsed in the same event path Present's
take. Selecting XI2 touch stops the server's pointer emulation for this
client, so I2's first contact is then the library's to post. A pen is an
XI2 device whose valuators are labelled "Abs Pressure", "Abs Tilt X" and
"Abs Tilt Y" (`XIQueryDevice`, labels interned); `XI_Motion` with those
valuators is I3's event. The largest of the four backends, and the one
with the fewest users: last.

### I12. Cocoa

No touchscreen: nothing for I1. The pen arrives on the mouse events it
already handles: `pressure`, `tilt` and `pointingDeviceType` on an
`NSEvent` whose `subtype` is a tablet point, and `NSEventTypeTabletProximity`
for in range and the eraser. Trackpad gestures are I7.

## 5. Gamepads and joysticks, per system

### G1. The subsystem

`src/pad/`: `pad.c` (the device list, the snapshot, the mapping, the
events), `pad.h` (the backends' entry, as `audio.h` is) and a backend per
system. **It belongs to the process**: one reader whatever the number of
windows, started with the first window that asks and stopped with the last
(Q4). Its events go to one window's queue (Q5).

### G2. Events for edges, a snapshot for axes

Button edges and connect/disconnect are pushed into the window's queue
under `ev_lock`, as the input thread's are. Axes are written into the
device's state under the subsystem's own lock and read by I5's getter. An
axis event, were one wanted later, coalesces per (pad, axis) by searching
back as I1's `_MOVE` does; it is not in the first release (Q2).

### G3. Linux and FreeBSD: evdev

- Every `/dev/input/event*` the shared scan (I9) classifies as a joystick:
  `EV_ABS` with `ABS_X`, and `BTN_JOYSTICK` or `BTN_GAMEPAD` (or
  `BTN_SOUTH`, the same code). No libudev: the scan, the sysfs
  pre-classification and the hotplug are KMS's, moved.
- Linux's own drivers -- xpad (Xbox), hid-playstation, hid-sony,
  hid-nintendo -- report the kernel's standard layout
  (`Documentation/input/gamepad.rst`): those are mapped by the codes alone,
  xpad's X and Y by their letters.
  Anything else is a joystick until a mapping names it (Q6).
- Permission: logind's `uaccess` gives the seat's user the joystick nodes
  on Linux (udev's `ID_INPUT_JOYSTICK`), so under Wayland and X11 the open
  succeeds as the user. Under KMS the account is in group `input` already
  (the harness's `--setup`). FreeBSD's nodes are root's and `operator`'s
  by default: owed a look on fpbox, and a line in DESIGN.
- Rumble: `EVIOCSFF` with an `FF_RUMBLE` effect, `write()` of an `EV_FF`
  event to play it.
- The reader: its fds in a thread of its own with `poll()`, as audio has
  its stream's, rather than in each backend's loop -- Wayland's and X11's
  loops are theirs, and a pad must not reach the caller later because the
  window server is quiet. `input_age` from the event's stamp, the clock set
  to `CLOCK_MONOTONIC` (`EVIOCSCLOCKID`).
- The Flatpak already runs with `--device=all` (`tools/linuxpack.c`,
  for KMS), which takes `/dev/input`.

### G4. Windows: XInput and HID

- XInput (`xinput1_4.dll`, loaded): four slots, polled -- it has no events
  -- at the pad thread's rate (the pad's own, 250 Hz for a wired Xbox pad);
  `XInputSetState` for rumble. Mapped by construction.
- Everything else by raw input's HID (`RIM_TYPEHID`, usage page 1, usages
  4 and 5, joystick and gamepad) with `hid.dll`'s report parsing
  (`HidP_GetUsageValue`, loaded), the Xbox pads that XInput already has
  skipped by the `IG_` in their device path. `win32_rawin.c` registers mouse and
  keyboard today; the pad's registration is its own, on a hidden window of
  the pad thread's, so it needs no backend window and does not change the
  measured mouse path.
- Windows.Gaming.Input (WinRT, hand-written COM tables from C, as SDL
  has) is the only way to a DualSense's or a Switch pad's full report
  without HID parsing of its own, and the only rumble for the triggers. Not
  in the first release.

### G5. macOS: GameController, opened at run time

`GCController`'s connect and disconnect notifications and its
`extendedGamepad` profile's value handlers, on a dispatch queue of the
subsystem's; `GCDeviceHaptics` (macOS 11) for rumble. The framework is
opened with `dlopen` of its system path and its classes reached through
`objc_getClass`, as MoltenVK is opened, so the macOS link line stays
AppKit, QuartzCore and Metal (Q3). Objective-C under ARC in
`src/pad/gamecontroller.m`, as Cocoa is. Joysticks that GameController does
not profile (a flight stick) are IOKit HID's and wait.

### G6. Android and iOS

- Android: the backend's own input stream -- `AINPUT_SOURCE_GAMEPAD` and
  `AINPUT_SOURCE_JOYSTICK` on the `AInputEvent`s the mobile plan's M12
  already reads, `AMotionEvent_getAxisValue` for the axes, Android's
  `AKEYCODE_BUTTON_*` for the buttons, mapped by Android's own layout
  files. Rumble through `Vibrator` is JNI, beside the IME's (mobile plan
  M13).
- iOS: G5's GameController, linked there (UIKit's world takes it).

## 6. The harness

- **uinput.** `uinput_hands.c` gains three devices: a multi-touch screen
  (`INPUT_PROP_DIRECT`, protocol B, ten slots), a pen (`BTN_TOOL_PEN`,
  pressure, tilt) and a gamepad (the kernel's standard codes). On the bare
  machines that drives the real path on KMS, weston, sway and the bare
  Xorg: the compositor or the server turns the uinput screen into
  `wl_touch` or XI2 touch, so I8 and I11 are tested by it, not just KMS.
- **This desktop.** The RemoteDesktop portal has `NotifyTouchDown`,
  `NotifyTouchMotion` and `NotifyTouchUp`, which want a screen-cast stream
  for their coordinates. Whether `portal --serve` can hold one beside its
  session without a second consent is a measurement owed before a round
  relies on it.
- **The Windows laptops.** The agent injects touch and pen with
  `InjectSyntheticPointerInput` (Windows 10 1809), the pointer
  counterpart of the `SendInput` it already uses. No maintained virtual
  gamepad exists there (ViGEmBus is archived): XInput and HID on Windows
  are a hand's, or a real pad's.
- **The Mac.** No touchscreen; a virtual HID device wants an entitlement
  (`com.apple.developer.hid.virtual.device`) a signed build only gets.
  Hand-run.
- **Everywhere.** MCP tools `touch` (mobile plan M8) and `pad`, beside
  `pointer`, injecting at the core's seam: what the core does with a
  contact or a pad report, but not the backend's reading.
- **The round.** `stress.c` checks declare what they need -- a new
  `CAP_TOUCH`, `CAP_PEN`, `CAP_PAD` in `env.h` -- and an environment
  without the hands for it skips them by need. The echo prints every new
  event, which is what the checks read.
- **Hardware.** Touchscreens and tablets are recorded in DESIGN
  *Compatibility*, *Never run on the hardware*, as `TODO.md`'s preamble
  has them. A gamepad is Q8.

## 7. Phases

- **P0.** Q1 to Q8 decided; DESIGN *Touch*, *Pen* and *Gamepads* drafted.
- **P1.** I1 to I6 in the header, echo lines, table rows, the ABI baseline,
  `fenestal.map`'s node, `CHANGELOG.md`; the core's touch path (I2) and
  per-contact coalescing; the MCP `touch` and `pad` tools; the testbed
  drawing contacts, the pen's pressure and each pad's state. Done when every
  existing tree and round is unchanged and the new events echo through MCP.
- **P2.** I8's `wl_touch` and the bar under a finger; the uinput
  touchscreen; a round on weston and sway. Fixes the defect in section 1.
  Its first half came ahead of P1 (2026-12-15): the backend binds
  `wl_touch` and makes the first contact the pointer (DESIGN *Wayland*, *A
  touch is the pointer*), which is I2 without the API; what P2 owes is the
  touch events, the flag and the round.
- **P3.** I9 and the shared evdev scan; KMS multi-touch and pen under
  uinput.
- **P4.** G1, G2, G3: the pad subsystem on Linux and FreeBSD, the uinput
  gamepad, rumble.
- **P5.** I10 and G4: Win32 pointer input, XInput and HID; the agent's
  synthetic pointer.
- **P6.** I12 and G5: the pen on Cocoa, GameController on macOS.
- **P7.** I8's `tablet-v2` and I11's XInput 2.2.

P1 is the only phase that touches the contract. The mobile plan's own P1
(its M1 to M8) can ride the same release, since its touch is I1.

## 8. Risks

- **Touch as a pointer twice.** Where a window server emulates a pointer
  from a touch (X11 before I11, Win32 where I10 passes a touch on), a
  contact must never reach the caller both as the server's emulated button
  and as the core's I2 button. Each backend says which it gets, and the
  round checks a tap is one press.
- **The bar under a finger.** A drag that starts on the bar is the
  compositor's from its first motion on Wayland; a contact handed to
  `xdg_toplevel.move` must not also be a caller's touch, and its `up`
  arrives as a `cancel` or not at all.
- **Pads that lie.** Two evdev nodes for one pad (hid-playstation's motion
  sensors and touchpad are nodes of their own), a pad that is also a
  keyboard (some arcade sticks report `KEY_*`, which KMS would then grab),
  a wireless receiver that is a pad with nothing connected. Each wants a
  rule in the classification, and DESIGN keeps them.
- **Steam.** Steam Input opens the HID devices itself and offers a virtual
  Xbox pad in their place; a program started from Steam then sees both
  unless the hidden real one is skipped (`SDL_GAMECONTROLLER_IGNORE_DEVICES`
  is what Steam sets for SDL). Owed a reading before G3 is called done.
- **FreeBSD's permissions** (G3): if the nodes are root's, a pad there is a
  `devfs.rules` line the user must add, and README says so.
- **Mapping data.** A table of vendor and product ids beyond the kernel's
  standard is material this project did not write (Q6): a section in
  `THIRD_PARTY_NOTICES.md` and an `SPDX-FileComment`, or none at all.
- **Focus.** A pad's input with the window unfocused is either lost (a
  player alt-tabs and the character stops) or a surprise (a second program
  in front gets it too); Q7.

## 9. Decisions to make first

- **Q1. Touch as the pointer.** Proposed: the core always drives its own
  bar and controls from the first contact; the caller also gets it as
  button and motion unless `FnlInitDesc::touch_as_pointer` says no, on by
  default. A pen is always a pointer as well.
- **Q2. Axes.** Proposed: a snapshot alone (I5) in the first release, no
  axis events.
- **Q3. GameController on macOS.** Proposed: opened at run time, the link
  line unchanged; the alternative is `-framework GameController` in
  `fenestal_usage` and a README line.
- **Q4. Who starts the pad reader.** Proposed: an appended
  `FnlInitDesc::pads` (off by default -- a program that wants no pads
  opens no `/dev/input` and starts no thread); the alternative, on by
  default, costs every program a thread and a scan.
- **Q5. Which window's queue.** Proposed: the focused window's, and the
  first window's when none has the focus; the snapshot answers from any.
- **Q6. A mapping database.** Proposed: none in the first release -- the
  kernel's standard drivers on Linux, XInput on Windows and GameController
  on macOS cover the pads most people have; anything else is a joystick.
  SDL's GameControllerDB (zlib) is the later option.
- **Q7. Input without the focus.** Proposed: pads deliver only to a
  focused window, and a flag lets a program take them in the background.
- **Q8. A gamepad in the lab.** Is there one, or does gamepad support join
  touch and pen under *Never run on the hardware*, tested by uinput and
  the MCP tool alone?

## 10. Files added and changed

Added: `src/pad/{pad.c, pad.h, evdev.c, xinput.c, gamecontroller.m}`,
`src/backend/evdev_scan.c`, `protocols/tablet-v2.xml`, and this file.

Changed: `include/fenestal/fenestal.h` (I1 to I6, the stability block's
"what 1.0 is not"), `src/core/{app.h, app.c, events.c, echo.c, decor.c,
mcp.c}`, `src/backend/wayland/wayland.c`, `src/backend/kms/{kms.c,
kms_state.h}`, `src/backend/win32/{win32.c, win32_rawin.c}`,
`src/backend/x11/{x11.c, x11_ext.c, x11_state.h}`,
`src/backend/cocoa/cocoa.m`, `testbed/main.c`, `CMakeLists.txt`,
`tools/{check-tables.c, check-layering.c, headercheck.c, abidump.c}`,
`tools/abi/`, `fenestal.map`, `tools/drive/{uinput_hands.c, env.h,
stress.c, agent.c, windows_agent.c}`, `README.md`, `DESIGN.md`,
`CHANGELOG.md`, `TODO.md`.
