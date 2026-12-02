# TODO

What is owed, as opposed to what is known. `DESIGN.md` is the record of
what was measured; an item answered there, with its measurement, comes off
this list.

Only what can be done with what is here is listed: this desktop and the
machines the harness's host files name -- the Pi 4, the thinkpad, fpbox's
FreeBSD, aspire under Linux and Windows, and schenker under Linux, Windows and
macOS. What needs hardware the lab does not have and will not get (an HDR
panel, Apple silicon, a tablet or touchscreen, a second monitor of one model, a
second card, a GPU that can be plugged) is not a to-do: it is recorded as
untested in DESIGN *Compatibility*, *Never run on the hardware*.

## Reports drafted, not sent

Each wants the account that files it, and what else it wants first is in its
draft. `wsidrag`, `wsisw` and `nvkatlas`, which three of them rest on, have
faults of their own (*The probes*, below).

- **Mesa, two X11 software-WSI reports**: `docs/mesa-x11-sw.md`.
- **Mesa display WSI**: `docs/mesa-wsi-display.md` (the plane kept for a
  connector given another CRTC, and the formats leak, which `lsan.supp` keeps
  out of a switching `asan` round), and the comment for Mesa #15248 beside it.
- **Mesa and drm/nouveau, runtime suspend garbling tiled images in VRAM**:
  `docs/mesa-nvk-pascal.md` -- the comment on #16729, the drm/nouveau
  report, the comment on #16535.
- **NVIDIA, the X11 stale swapchain**: `docs/nvidia-x11-stale-swapchain.md`,
  with `tools/probe/wsidrag.c` and an `nvidia-bug-report.log.gz`, after
  `wsidrag` has been run on 580.196.07.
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
`round`, `stress` and the instruments around them. What is owed was found by
the read of 2026-12-01 or by the rounds of that day, or is a check the rounds
do not make yet.

### The MCP port

- **The port's harnesses:** `fuzz_json.c`'s keys are not every member the port
  asks for, and neither `mods_parse()` nor the batch splitter is under a
  harness. On Windows, whether a non-blocking `connect()` to a socket file
  nobody listens on answers `WSAEWOULDBLOCK` is not settled: if it does,
  `path_live()` takes a stale file for a program, and a fixed `FNL_MCP=<path>`
  stays shut until the file is deleted. The check: kill a program started with
  one, and start it again.

### The rounds' checks and verdicts

- **Checks `stress.c` owes:** the long paste (640 KB; `agent_clip_put()` cuts
  at about 1195 bytes and `agent_say()` reads 4096), the wheel, the size floor,
  the grab-ring drags, the frame filling the window after a resize, the move to
  another monitor anywhere but on KMS (round's own, through the port, has none
  on Wayland), F12's views and the second window's close. `CAP_GRAB_RING`,
  `CAP_COMPOSITED`, `CAP_MULTI_OUTPUT`, `CAP_OUTPUT_PICK`, `CAP_READ_PIXELS` and
  `CAP_SECOND_WINDOW` are set and read by no check, and twelve `env_*()`
  functions have no caller.
- **FreeBSD's Wayland round is sway's, and sway maximizes nothing.**
  `wayland-vulkan-bare@fpbox` runs on sway (FreeBSD has no weston), and
  the library's round fails "maximized" and "and back to the one it had"
  there (2026-12-01): asked to maximize, sway gives the window the output's
  width and sets no maximized state, and gives no size back. Of the stress
  round's own 26 checks the one that fails is "the library's round passed".
  The round wants to hear that the place has no maximize -- what a check
  needs, not the place's name -- as KMS's sections do by the backend.
- **A tsan round does not keep off NVIDIA's own driver.** ThreadSanitizer cannot
  run on it (DESIGN *Checking it*, *NVIDIA's own driver is checked by ASan and
  not by TSan*); owed are skipping such a round and moving no window to that
  driver. On schenker `x11-vulkan-bare` and `wayland-vulkan-bare` under tsan
  fail "the program started" (2026-12-01): by hand on Xorg the program draws on
  `FNL_GPU=intel` and on llvmpipe and dies on the automatic pick and on
  `FNL_GPU=nvidia`. `kms-vulkan-bare@schenker:nouveau` starts on the Intel GPU,
  and loses its program at the move to the other, which had NVIDIA's own driver
  (the next item).
- **A KMS round on a kernel driver does not move the GPU to it.** Nothing in
  `env.c` or `stress.c` calls `bare_driver_move()` -- `round --driver` and
  `bare-run --driver` are its callers -- no program is sent
  `FNL_GPU_DRIVER=switch`, and no variable names the driver for a round. So
  `:nouveau` and `:nvidia` are one round twice, on whatever driver the machine
  has: the tsan round recorded as `:nouveau` (2026-12-01) lists "NVIDIA GeForce
  GTX 1050 Ti", without NVK's suffix. `bare_checker_env()` still preloads for
  the move, so an `asan` round named `:nvidia` runs with `detect_leaks=0` and
  one named `:nouveau` without NVIDIA's ICD kept loaded; and `pace_sweep.c` and
  `bench_sweep.c` write the name asked for as the ledger's `driver`.
- **No round checks the device or the renderer it is on.** `round.c` and
  `stress.c` compare the state's `gpu` with no name asked for, `FNL_GPU`'s or
  `@machine:device`'s, and its `renderer` is checked to be there and not to be
  the one named; nor is there the longer wait for a discrete GPU left to
  runtime-suspend.
- **A release round that asked for the layer by its environment is not
  stopped where the layer is not in the program.** "The validation layer
  is in the program" is checked for a checker variant and under
  `--validation on`; owed is stopping a release round whose
  environment named the layer and whose program has not loaded it (the
  Windows agent's `module` is the question there).
- **A checker round on this desk runs without its drivers kept loaded.**
  `bare_checker_env()` is a bare machine's: `start_local()` preloads no
  lavapipe under asan and hands tsan `tsan.supp` without
  `tsan-lavapipe.supp`. And a Mac checker round with no Khronos loader built
  sends `FNL_VK_VALIDATION=0` and no `MTL_DEBUG_LAYER`, then fails the check
  for the layer where it should be skipped; nothing checks that Metal's layer
  came up, and its `failed assertion` lines match no report looked for.
- **A machine's pace or benchmark cell that failed is reported by its record
  alone.** The sweeps read this desk's program's exit status
  (`env_exit_status()`), and a program launched that did not come up is a
  failure; a machine's program has no exit status brought home (`exit $?` on the
  remote log is owed, where `env_end()` has none), so a checker cell there whose
  program printed its count and then exited on a leak or a race is tabulated.
  `failed_after_start()` knows none of `env.c`'s reasons.

### Machines, agents and the portal

- **The harness on a bare machine:** `guard()` sends keys through uinput with no
  test that the program has the keyboard or is alive, and on KMS a dead
  testbed's keys go to the VT, a root shell on schenker; the log's refresh
  truncates the file round is reading, once a second, over a new ssh connection
  each time.
- **The harness's agents:** an answer later than `agent_say()`'s timeout and
  later still than the next question is read as that question's, since the
  protocol numbers no line; `agent_run()`'s relay, a round's, exits 0 whatever
  the program did, so a Windows program's exit code is not seen
  (`agent_run_all()`'s reads it), and `env_end()` asks no Windows program to
  end, though `agent_close_window()` is there for it.
- **The harness's ssh has no bound and no shared connection** (`bare.c`'s,
  `env.c`'s, `remote_gone()`, `remote_log()`): it wants a 60 s timeout and a
  control master. A remote command that hangs hangs the harness; and every poll
  of `bare_up()` and `bare_weston()` is a connection. ssh's own 255 reads as
  "the program is gone", with the local log truncated by then.
- **The portal tool's `--record` is a second copy of `screencast.c`'s**, started
  by `system()` whose result says nothing and stopped by a `pkill -f` on a
  pattern another recording matches.
- **A round on another machine is pinned to no monitor.** `env.c` reads
  `FNL_DRIVE_OUTPUT`, this desktop's, alone; `FNL_DRIVE_BARE_OUTPUT` is read by
  `pace_sweep.c`'s ledger line and moves no window.
- **A laptop's and a Mac's program is handed no `MESA_*` or `LP_*`**
  (`forwarded()`'s lists in `env.c`), where a bare machine's now is, with
  `VK_*`, `FNL_GPU`, `FNL_FAULT` and `FNL_VK_*`, after its host line's words.
- **A bare machine's and a Mac's round print no opening facts.** `bare.c`'s
  `FACTS` is `--status`'s alone; a Windows round has `agent_facts()`.
- **The first start after a Windows boot is lost.** schenker's first
  testbed after a boot opens its window 24 to 29 s after its start, with
  `C:\fenestal` excluded from Defender, so a scan of it is not the cause
  `native_nap.c`'s comment supposes. Through `env_start()` after a boot
  (2026-12-01) the bridge, also launched for the first time, answered no
  initialize within the client's timeout (`g_timeout_s`), and the two
  environments after it could not be staged over a `fenestal-mcp.exe`
  that seems to have been in use still. The same four environments on the
  warm machine pass, 70 checks each. Owed: the cause.
- **The Mac's agent did not greet a round started straight after another's
  end** (2026-12-01); the second try did. Not run down.
- **mutter's portal takes a relative pointer motion and moves nothing**, on
  this desk, at times: for an hour on 2026-11-30 and again on 2026-12-01,
  the keys still arriving. The desk's drag checks and its fullscreen size
  fail while it lasts -- a fact about the session, not the library (DESIGN
  *Driven from inside*) -- and what wedges it has not been run down. While
  it lasted `wayland-vulkan` under tsan also failed "and as wide as the
  output", 1920 of 3840 pt, once. That is another thing: the log has the window
  maximized at 1920x1166 on the second monitor with the surface entered on both
  (`DP-1 + HDMI-1`), and left on one only at the resize after it. Whether mutter
  held the first monitor's leave back or the window did touch it has not been
  seen.

### The sweeps, the reports and the probes

- **`bench` writes no ledger line and checks no record**, which `bench_sweep.c`
  does. A program's words are cut with nothing said, on a Windows machine to 897
  bytes in all (`agent_run()`), where a sweep's environment words are cut at 63;
  elsewhere past 64 words or 255 bytes, which is said.
- **`bench_report.c` stops at 4096 records and 1024 series**, the newest dropped
  first and said on stderr (965 are kept after five weeks), holds 1.5 GB of rows
  for `--csv`, labels a tail's marks by position so an unknown minimum shifts
  every name, and insertion-sorts every frame of every chart.
- **The probes:** `wsidrag.c`'s resizer polls the connection the main thread
  disconnects and remakes for its escape, a crash exactly where the NVIDIA
  report's question is asked; `heldpresent.c` counts a frame the feedback called
  presented as missed when its fence was not seen to signal, which may be the
  case it exists for; `wsisw.c` counts segments with no round trip after the
  destroy; `nvkatlas.c` copies its target in the pass's own command buffer with
  no dependency for the read.

## Checks that can be run here and have not been

- **The titlebar's widths with the frame-rate spin box.** The run grew 42
  points (34 and its gap), so `deco_min_window()`'s floor is 686 and the
  output box joins the run at 795 -- both the run's arithmetic in DESIGN
  *The size floor*, not measured. The round is the one the controls'
  paragraph records: the testbed's `--width` through the MCP port's
  `controls`, stepped down to the floor, with the output box's first and
  last widths found; and the corner carried to the window's own left edge
  on an environment with a window manager, for `FLOOR_W`.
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
- **The fixes by reading of 2026-12-02** (built, not run):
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
  - Win32: maximized under an auto-hidden taskbar, the bar comes up at its
    edge; a CJK input method composes nothing with text entry off; a commit
    longer than 255 UTF-16 units arrives whole.
  - Cocoa: the Return that commits a composition is no key to the caller
    (`FNL_ECHO_EVENTS=1`, a Japanese input method), and no `motion` follows a
    leave of the key window.
  - KMS: an async flip on a kernel whose atomic commit takes none goes by
    the legacy ioctl (schenker's kernels, `FNL_VSYNC=0`); a second window's
    close rebuilds no swapchain.
  - Wayland: a captured pointer's hint at most one a frame, and the cursor
    reappearing where the reticle was (`WAYLAND_DEBUG=1`, a 1 kHz mouse).
  - X11: the scaled cursor's bitmaps in the server's own format.
  - The benchmark's series reserved in the warm-up: no `realloc()` in the
    measured interval at 60 and at 240 Hz.
  - A consumer's build (`demos/*` configured on their own) defines none of
    the harness's, the probes' or the source checks' targets.
  - `round`'s F2 check through the port's `scene_motion`; `pace_sweep.c` and
    `bench_sweep.c` lines of a checker variant record the layer; `round
    --setup fpbox` on FreeBSD.
- **The second round of fixes by reading of 2026-12-02** (neither built nor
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
- **The fourth round of fixes by reading of 2026-12-02** (neither built nor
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
- **The third round of fixes by reading of 2026-12-02** (neither built nor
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
  - KMS: the copy path's cursor by the legacy move with a `--hands` round on
    schenker, on each kernel driver -- no `EBUSY` flips under motion, which
    may be *The copy path's 33 ms hiccup* (below); the CRTC list read once
    a card.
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
- **The opening size, and the MSVC tree's runtime** (2026-12-01, neither built
  nor run): a program that gives no size, opened on Wayland under GNOME, KWin
  and weston at 100, 150 and 200% and on Win32 at 150 and 200%, wants a content
  of 1280x720 pixels, or 700 points across where that is more; and the
  `win64-msvc` tree's images want the imports `tools/check-crt.cmake` asks for
  and a run on a Windows with no Visual C++ redistributable.
- **A move to a monitor of another scale.** This desk's two monitors (the
  4K panel on DP-1, the 1920x1200 one on HDMI-A-1) both run at 100%, so the
  round first gives the 4K one 200% in GNOME's settings: the window must
  rebuild at the scale of the output it lands on, the one thing a same-scale
  pair cannot show.
- **macOS's latch to screen, 69 to 70 ms where Direct3D 12 is 19.8 to 20.3**
  (DESIGN *Benchmarking*'s table), was measured with three drawables, and
  Metal keeps two since (`MT_DRAWABLES`, whose comment gives the third as
  the refresh of latency): the row has not been measured again. Cocoa
  invites no frames, its throttle being `nextDrawable`, and WindowServer
  composites behind the layer. The round, on the one Intel Mac: the
  bench's latch-to-screen row at two, the fewest a `CAMetalLayer` takes; and,
  if it is still far from Direct3D 12's, an invitation from the presented
  handler (`shown_watch()`) in place of acquiring ahead.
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
- **`fnl_gpu_current()` across a GPU move: the fix has no round that shows
  it.** Vulkan publishes the pick's list and current as the pick is made
  (`pick_device()`), so `fnl_request_gpu()` no longer refuses the way back in
  the gap. The x11 `asan` round on schenker, where it failed, passes
  (2026-12-01), but with `landed_whole()` in tools/drive/round.c waiting the
  gap out; owed is that round with the wait taken out. The cross-move path
  is not covered: there the list stands as it was until the window is on the
  GPU moved to, by design.
- **The forwarding to a laptop and a Mac is built and not run**: `VK_*`,
  `FNL_VK_*`, `FNL_GPU` and `FNL_FAULT`, and a Mac's `MTL_*` and `MVK_*`.
  Owed, on schenker's Windows, warm: `win64-vulkan-native@schenker:intel`
  with `VK_LOADER_LAYERS_ENABLE='*validation'`, which shows the variables
  arriving, and one more run as `FNL_GPU=nvidia`.
- **A recording on this desk has not been checked.** GNOME 50's portal
  answers SelectSources `org.freedesktop.portal.Error.InvalidArgument:
  Unavailable cursor mode 2`; `screencast.c` and `portal.c`'s `--record`
  ask again for no cursor, and no recording made that way is on
  record.
- **The fetchers' download paths have not been run here.** `dxc.c`,
  `msvc_sdk.c`, `macos_sdk.c`, `moltenvk.c`, `freebsd_sysroot.c` and
  `vulkan_macos.c` were checked against archives already in the state
  directory; a fetch that downloads, and `macos_sdk --fetch` over ssh, are
  owed. CI's `fetch` job runs the first two's and `freebsd_sysroot.c`'s where
  its cache misses.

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

## The cursor image

`fnl_set_cursor_image()` is built on Wayland and X11, and run only on a
nested KWin 6 (virtual backend, 100%) and its Xwayland. Owed:

- KMS: a glyph buffer made from the image, beside the three built-in ones,
  for both the legacy ioctl and the atomic cursor plane, and the mover
  thread told when it changes. The plane's size is the driver's (64 by 64
  where it gives none) and an image may be 256 a side: a larger one wants
  cropping or the shape.
- Win32: `CreateIconIndirect` from a 32-bit DIB section, set in
  `cursor_apply()`. Windows scales no cursor either, as X11.
- Cocoa: an `NSCursor` from an `NSImage` whose size is the image's points,
  which gives the scale to AppKit as the viewport does on Wayland.
- A desktop session seen by eye, at 100%, 150% and 200%; GNOME, weston (no
  cursor shape protocol: the shape path) and a bare Xorg.
