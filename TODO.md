# TODO

What is owed, as opposed to what is known. `DESIGN.md` is the record of
what was measured; an item answered there, with its measurement, comes off
this list.

Only what can be done with what is here is listed: this desktop and the
machines the harness's host files name -- the Pi 4, fpbox's FreeBSD,
aspire under Linux and Windows, and schenker under Linux, Windows and macOS.
The thinkpad is no longer one of them (2026-12-02): what was measured there
stays in DESIGN, and nothing here is owed on it.
What needs hardware the lab does not have and will not get (an HDR
panel, Apple silicon, a tablet or touchscreen, a second monitor of one model, a
second card, a GPU that can be plugged) is not a to-do: it is recorded as
untested in DESIGN *Compatibility*, *Never run on the hardware*.

## Reports drafted, not sent

Each wants the account that files it, and what else it wants first is in its
draft. `wsidrag`, `wsisw` and `nvkatlas`, which three of them rest on, were
run again on 2026-12-02 and still show what their drafts say.

- **Mesa, two X11 software-WSI reports**: `docs/mesa-x11-sw.md`.
- **Mesa display WSI**: `docs/mesa-wsi-display.md` (the plane kept for a
  connector given another CRTC, and the formats leak, which `lsan.supp` keeps
  out of a switching `asan` round), and the comment for Mesa #15248 beside it.
- **Mesa and drm/nouveau, runtime suspend garbling tiled images in VRAM**:
  `docs/mesa-nvk-pascal.md` -- the comment on #16729, the drm/nouveau
  report, the comment on #16535.
- **NVIDIA, the X11 stale swapchain**: `docs/nvidia-x11-stale-swapchain.md`,
  with `tools/probe/wsidrag.c` and an `nvidia-bug-report.log.gz` taken
  after it sticks (it still does on 580.196.07).
- **weston, a held update applied with xdg_surface state after it**:
  `docs/weston-held-update-xdg-state.md`, after `tools/probe/heldgeom.c` has
  been run on 16.0.2.
- **Intel, the swapchain stall**: `docs/intel-swapchain-stall.md`.

## Defects found by reading, not yet fixed

None is open: the read of the whole tree of 2026-12-01 found them, and four
rounds of fixes by reading on 2026-12-02 took the last of them. Each round is
owed its check (*Checks that can be run here and have not been*, below); a
defect a read finds next goes here, checked against the code.

## The MCP port and the harness in C

DESIGN *Driven from inside* is the record of the MCP server in the program,
`round`, `stress` and the instruments around them. Nothing is open there: the
last of what the read and the rounds of 2026-12-01 found was closed on
2026-12-02. What is owed next goes here; a check still owed on it is under
*Checks that can be run here*.

## Checks that can be run here and have not been

- **A Windows program's port dialled again**: `env_start()` dials the
  bridge again for up to a minute while the program lives. The failure it
  answers did not come back on 2026-12-02 -- a testbed copied with a new
  hash, which Defender scans, answered at the first dial -- so the second
  dial has not been seen.
- **What the fifth round of fixes by reading of 2026-12-02 still owes**;
  the rest of it, and all of the sixth round, ran on 2026-12-02 and is in
  DESIGN:
  - The cursor image: on KMS with a 1 kHz mouse, a new image under a pointer
    at rest replacing the old with no blank frame and no plane going dark (the
    legacy ioctl under motion ran: no `EBUSY` flip on either of schenker's
    drivers); a 256-pixel image cropped on a 64-pixel plane, which wants a
    caller with an image that large (the testbed's is 24 points); Win32 at
    150 % and Cocoa at a backing of 2, and GNOME, weston and a bare Xorg at
    100, 150 and 200 %, seen by eye; each fault site (`kms-`, `win32-`,
    `cocoa-no-cursor-image`) showing the shape with its line.
  - Whether Winsock answers `WSAEWOULDBLOCK` to a connect on a busy
    program's socket: a second program on a live path refused it (DESIGN
    *Driven from inside*), but by a connect that succeeded, not one left
    pending.
  - The harness's ssh: a machine powered off mid-round, each command failing
    within 60 s and `env_alive()` not calling the program gone; a rebooted
    machine's master replaced within 30 s; `bare-checks` on the Pi keeping
    its 30-minute replay.
  - The agents: a question given up on, then another, taking its own answer.
  - Another machine's monitor: `FNL_DRIVE_BARE_OUTPUT` (`aspire=...`),
    `FNL_DRIVE_NATIVE_OUTPUT` and `FNL_DRIVE_MAC_OUTPUT`, a wrong name a
    skipped environment, and what weston does with it; `MESA_*` and `LP_*`
    reaching a laptop's and a Mac's program.
  - A bare machine's keys: a KMS round whose testbed is killed mid-round
    sends no key (the VT on schenker watched); on a bare Xorg a key waits
    for the focus or PointerRoot. `round --ssh`'s fault section reading the
    log through its refresh with no empty read.
  - `portal --record 5 x.mkv` on this desk (*A recording*, below).
  - `bench`: a word it would cut refused; `bench-sweep` refusing a Windows
    command line past 897 bytes and more than 32 passed words; `bench-report`
    over more than 4096 records and 1024 series, `--csv` in bounded memory, a
    percentile chart with no minimum labelled right, `--compare` with a
    record path as its second side.
  - A release round whose environment named the layer stopped where the
    program has not loaded it; a Mac Vulkan checker with no Khronos loader
    skipped for the layer.
- **Wayland's wheel rule** (`ptr_axis_discrete()`: a notch's count less the
  smooth parts already delivered, so a smooth-only wheel scrolls and a hi-res
  one is not counted twice): the testbed's `EV scroll` echo against a hi-res
  and a notched wheel, on GNOME and weston -- whole notches in, whole notches
  out.
- **Eight fixes by reading** (2026-12-01, not run): X11's scaled cursor at 150%
  and 200%, its hotspot the glyph's origin; a caller's image on NVK before
  Turing after an idle; an input method's preedit in two Wayland windows; a
  non-ASCII output name in the titlebar; `FNL_MAX_FPS=59.94` under a comma
  locale; a NaN in an overlay call; and the HDR peak and Metal's failed command
  buffer, which want an HDR panel and a Mac.
  `FNL_MAX_FPS=59.94` wants a locale with a decimal comma, and this desk has
  none installed.
- **The fixes by reading of 2026-12-02** (built, not run), what is still
  owed of them:
  - Vulkan: a second window's features with `no-dual-src@1` and
    `no-present-fence@1` counted (the device's, not derived again); a scene
    whose `feature_chain` carries present id, wait, id 2, timing or swapchain
    maintenance 1, under the validation layer (no `sType` twice); one surface
    query a swapchain build; the present fence's waits bounded by a second,
    and a retired chain kept while its fence is pending.
  - Direct3D 12 under the debug layer on an Intel Haswell or Broadwell
    (Resource Binding Tier 1): every SRV table's slots written, null where
    nothing is; TAAU's depth view over the `R32_TYPELESS` resource; the
    demos' 24 root constants.
  - Win32: a CJK input method composes nothing with text entry off; a
    commit longer than 255 UTF-16 units arrives whole.
  - Cocoa: the Return that commits a composition is no key to the caller
    (`FNL_ECHO_EVENTS=1`, a Japanese input method), and no `motion` follows a
    leave of the key window.
  - KMS: a second window's close rebuilds no swapchain.
  - Wayland: a captured pointer's hint at most one a frame, and the cursor
    reappearing where the reticle was (`WAYLAND_DEBUG=1`, a 1 kHz mouse).
  - X11: the scaled cursor's bitmaps in the server's own format.
  - The benchmark's series reserved in the warm-up: no `realloc()` in the
    measured interval at 60 and at 240 Hz.
  - `pace_sweep.c` and `bench_sweep.c` lines of a checker variant record
    the layer.
- **The second round of fixes by reading of 2026-12-02** (built, not
  run):
  - Vulkan: a resize drag reuses the image command buffers (no allocation a
    size, `cmd_spare`), under the validation layer.
  - Direct3D 12: a snapshot (`--capture` through the port) after the
    present, under the debug layer; the overlay's descriptor heaps set once
    a recording unless a caller's `on_record` set its own (PIX).
  - Win32: the candidate list beside the caret with a CJK input method, on
    a window not at the screen's origin.
  - Core: `fnl_set_fullscreen(app, false)` or `fnl_set_maximized(app, false)`
    with a size beside it, on Wayland and on X11 under a manager -- the size
    arrives once the state is left, and not if a second passes first; a wash
    beside an opaque rectangle and a gradient at 125 % and 150 %; text and
    shapes past the window's edge take no slot; an urgent frame is not held
    by the late latch (`pace` with `--late-latch`); a metrics panel too large
    for the window samples nothing; a drop-down longer than the window
    lists the rows that fit; the GPU box's *Recalibrate* with two displays,
    `FNL_GPU_RANK` unset, then the window on the second; `=calibrate` moving
    to a display already measured goes to its first entry.
  - HDR on Vulkan: a resize drag on Wayland's viewport and X11's scaling
    keeps the picture at its size (`shaders/encode.frag`'s `texelFetch()`).
  - Cocoa: a logout and a restart with the testbed open; Cmd+Q and the
    Dock's Quit close the window as before.
  - X11: a resize drag with `FNL_X11_PRESENT_LOG=1`, a dropped completion of
    the retired chain logged and none taken for the new one's; an open after
    a window manager was killed reports none.
  - KMS: on fpbox, the rescan no longer probes the connectors every two
    seconds (a hotplug still seen within one rescan), and no rejected input
    node opened again; a busy or away output does not spin a core.
- **The fourth round of fixes by reading of 2026-12-02** (built, not
  run):
  - Antialiasing refused at a size (no room for MLAA's or TAAU's images, or a
    lazy depth on Vulkan): `fnl_antialias()`, `FNL_EVENT_ANTIALIAS`, the
    titlebar's box and the testbed's status line read "none", and the mode
    comes back at a size that fits (`FNL_FAULT=scene-mlaa`, `scene-taau` in
    a Debug tree).
  - TAAU's depth history in a half-float image of its own, on all three
    renderers: a reverse-Z scene keeps its history where it did not; the
    validation layer on Vulkan, the debug layer on Direct3D 12 (a fourth
    descriptor and sampler in the root signature's tables), and Metal's
    second colour attachment on the Mac.
  - KMS: an open with two monitors lit about 200 ms faster, each output's
    modes as before (black's two, and a connector never probed).
  - Wayland: a presentation global taken away and offered again.
  - Direct3D 12, HDR: a caller's picture and the cover at the desktop's SDR
    white in scRGB (the cover after a move from an SDR monitor to an HDR one,
    now drawn through the image's shaders).
  - X11: a run of `_NET_WM_STATE` notifies read once; on a scaled desktop the
    default cursor cut as the pointer first enters, not at the open.
  - Win32: the held keys at focus with each layout's codes kept, a layout
    switch while the window is away included.
- **The third round of fixes by reading of 2026-12-02** (built, not
  run):
  - Core: the titlebar drawn with one `App::lock` for its measurements, the
    GPU in use and the published outputs (clang's `-Wthread-safety` on
    `backend_published_outputs_held()`); an open drop-down's hover from the
    drawn rectangle, a press still on the rows (the GPU and output lists, a
    1 kHz mouse, the input latency with a menu open).
  - The ranking: a KMS start with a ranking measured on the copy path opens
    on the GPU that owns the output (`#copy` lines in the file, which a
    library from before reads as comments).
  - X11: a window manager killed and started again under a live window
    (on fpbox's bare Xorg with one started by hand); Alt+Tab begun and
    cancelled with a key held; keys under PointerRoot with no manager; the
    window's place under a manager that nests its frames.
  - Wayland: a seat and a cursor-shape manager taken away and offered again
    (weston's `--modules` or a nested compositor).
  - Direct3D 12, HDR: the output found on a hybrid laptop's integrated
    adapter; a vsync toggle where scRGB is refused rebuilds rather than
    drawing in the other format.
  - KMS: the CRTC list read once a card.
  - Cocoa: one scale publish a backing change; two monitors of one model
    named apart.
- **A ranking with a direct entry that has no figure** (2026-12-01, not run):
  the measured entries come first and the window goes to one.
- **TAAU across an acquire that returns nothing, and an X11 resize drag** on
  Vulkan (2026-12-01, not run): the history starts again (`frame_skip()`), and
  a swapchain made without the scaling chain leaves `present_scale` alone
  (`scale_check()`).
- **A second window after a GPU move that came back** (2026-12-01): run on black
  after a move that landed, RADV to llvmpipe and back, the window opening each
  time; not after a move whose way back `device_recover()` took.
- **The opening size on Wayland, and the MSVC tree's runtime**: a program
  that gives no size, opened under GNOME, KWin and weston at 100, 150 and
  200 %, wants a content of 1280x720 pixels, or 700 points across where that
  is more; Win32 is measured (DESIGN *The presentable area and the grab
  ring*), up to 175 %, the most schenker's panel offers. And the `win64-msvc`
  tree on a Windows with no Visual C++ redistributable: its images import the
  UCRT and the system's DLLs alone, and it ran on schenker, whose
  redistributables were not looked at.
- **macOS's latch to screen, 35.9 to 52.6 ms where Direct3D 12 is 19.8 to
  20.3** (DESIGN *Benchmarking*'s table, at the two drawables Metal keeps;
  69 to 70 at three). Cocoa invites no frames, its throttle being
  `nextDrawable`, and WindowServer composites behind the layer. Owed, on the
  one Intel Mac: an invitation from the presented handler (`shown_watch()`)
  in place of acquiring ahead, and the row measured again.
- **The copy path's 33 ms hiccup on schenker's eDP with the GTX 1050 Ti**:
  three or four runs in ten miss every vblank (p99 33.3 ms), the rest draw
  every frame in 16.7. Not the GPU clock, the ranking, a fixed hold, the
  controller's decision or the copy's serialisation (each measured); the bad
  runs have in common a whole-run GPU time of 1.82 ms against 2.9 to 3.7. It
  wants a trace of a bad run itself, or a comparison with another program
  on that GPU.
- **A KMS move asked of an output that is away survives another output's
  change.** `outputs_rescan()` keeps `away_owed_app` while the ask is
  still owed; the round is two outputs, one forced off, the window asked for
  it, the other changed before it returns, then the first forced on -- the
  window must land there, and the log name the move.
- **A recording on this desk has not been checked.** GNOME 50's portal
  answers SelectSources `org.freedesktop.portal.Error.InvalidArgument:
  Unavailable cursor mode 2`; `screencast.c` and `portal.c`'s `--record`
  ask again for no cursor, and no recording made that way is on
  record.
  The screencast portal's grant (`screencast-token.json`) is not held now,
  so a recording asks for consent; restoring it is the user's.
- **Direct3D 12 under its debug layer on schenker** wants the layer installed
  first: Windows' Graphics Tools optional feature is not there ("the
  Direct3D 12 debug layer is not installed"), so the checks above that name
  it have not run on either laptop GPU.

## After 1.0: what the 1.0 plan left out

Each is additive in a 1.x; the letters are docs/api-1.0-plan.md's, and the
header's *stability* block lists most of them as what 1.0 is not:

- window icon (B3); cursor names beside the key pair (B12);
  `FNL_CURSOR_NONE` and capture without a click (B11);
- minimum and maximum size, window flags (always-on-top, opacity, attention),
  the work area, a runtime move (B9, B10, B13, B4);
- a per-pixel motion texture for TAAU, and with it FSR 2, which would also
  want compute shaders in the three renderers (the tree has none) and the
  passes ported to C11 -- a multi-session subsystem, Vulkan first (B16);
- Direct3D 12 above feature level 11_0 and Metal capability requests, as
  Vulkan's `FnlVulkanSetup` is (B25, B26);
- gamepad, pen and touch; multi-card KMS;
- a log sink and level per host, which are the process's (B8).

Android and iOS, which need touch and a text entry with no keyboard, are planned
in `docs/mobile-plan.md`: Android first (1.1), iOS after (1.2), both additive.

