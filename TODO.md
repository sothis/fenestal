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
draft. `wsidrag`, `wsisw` and `nvkatlas`, which three of them rest on, are
owed a run since their faults were fixed (*Checks that can be run here*).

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

### Machines, agents and the portal

- **The first start after a Windows boot is slow.** schenker's first
  testbed after a boot opens its window 24 to 29 s after its start, with
  `C:\fenestal` excluded from Defender, so a scan of it is not the cause
  `native_nap.c`'s comment supposes. Through `env_start()` after a boot
  (2026-12-01) the bridge, also launched for the first time, answered no
  initialize within the client's timeout (`g_timeout_s`); the two
  environments after it, which could not be staged over a `fenestal-mcp.exe`
  still in use, now move each program aside first (`stage_other()`). The
  same four environments on the warm machine pass, 70 checks each. Owed: the
  cause of the 24 to 29 s.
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

## Checks that can be run here and have not been

- **The sixth round of fixes by reading of 2026-12-02** (built in every
  tree of `./build.sh all`, not run), the rounds' last owed code:
  - The second window's close from the window server, in `stress.c`'s
    second-window section: `WM_DELETE_WINDOW` on X11 (`x11q_delete()`, here
    and on a bare Xorg) and `WM_CLOSE` by the Windows agent's new
    `closetitled` verb, the window found by its title "Second window"; the
    testbed hides it, F10 brings it back and hides it again, and the first
    window draws on. The Mac's borderless window is a skipped line, as are
    Wayland and KMS.
  - The other monitor on a place whose window server gives no window's
    place (Wayland, a bare one included): a skipped line that names round's
    output section; the output list read from the program's own `outputs`
    where the harness lists no monitors of its own.
  - A Windows program that ends by itself: its exit status read from the
    relay (`relay_reap()`), in `env_exit_status()` as in `env_end()`.
  - A KMS round named for a kernel driver on schenker: the driver the GPU
    had read first and moved back to at `env_stop()`, the program gone
    before; an Xorg round after it on the boot entry's driver.
  - A host line's `FNL_GPU='GeForce GTX 1050'`: one word with its spaces, in
    `bare_line_env()` and `gpu_word()`, a quote inside it kept.
  - The Mac's agent copied beside its place and renamed over it, where a
    copy in place rewrote the file a former round's agent, still ending,
    ran from (the likely reason one started straight after another round's
    end did not greet, 2026-12-01: not confirmed); and started a second time
    where the first says nothing, with a line each time. Two Mac rounds back
    to back, and that line's count over a sweep.
  - Windows staging after a boot: each program moved aside to `.old`
    before its copy, so a bridge still ending does not stop the next
    environment's stage; the `.old` files deleted at the stage after.
- **The Windows agent in C** (2026-12-02, built in every tree, not run):
  `tools/drive/windows_agent.c`, built in the Windows trees as
  `fenestal-agent.exe`, answers every verb `windows_agent.ps1` did, and
  `agent.c` copies it from the newest Windows tree here and starts it from
  the same scheduled task (`agent.cmd`); it builds warning-free in `win64`
  and `win64-msvc`. The checks: a stress round of both Windows environments
  on schenker, intel and nvidia, against the last round with the script
  (`FNL_DRIVE_AGENT=ps1`); then the time from `schtasks /run` to the agent's
  greeting either way, which is the C# compiler's start the program no
  longer pays. Where those pass, `windows_agent.ps1` and the `ps1` switch
  go.
- **The fifth round of fixes by reading of 2026-12-02** (built in every
  tree of `./build.sh all`, not run), what the sections above owed in code:
  - The cursor image on KMS, Win32 and Cocoa: the testbed's
    `--cursor-image` shows the picture over the content and the library's
    shapes over its bar and edges. KMS on the legacy ioctl
    (`FNL_FAULT=kms-cursor-legacy`) and on the atomic plane, with a 1 kHz
    mouse: a new image under a pointer at rest replaces the old with no
    blank frame, and no plane goes dark as the old framebuffer is removed; a
    256-pixel image on a 64-pixel plane is cropped around its hot spot, said
    in one line. Win32 at 150 and 200 %: pixel for pixel, its edges not
    dark (straight alpha). Cocoa at a backing of 1 and of 2: the same size
    in points, sharp where `scale120` matches. Each fault site
    (`kms-`, `win32-`, `cocoa-no-cursor-image`) shows the shape with its
    line. And a desktop session seen by eye at 100, 150 and 200 %: GNOME,
    weston (no cursor-shape protocol: the shape path) and a bare Xorg.
  - The port's harnesses: `fuzz_json` over its corpus in a native `asan`
    tree, with every member the port asks for, the batch walk
    (`json_each()`) and the modifiers (`json_strs()`); an MCP round's batch
    and `modifiers` answer as before. On Windows, a program started with a
    fixed `FNL_MCP=<path>`, killed and started again takes the path over
    (`sock_pending_live()`), and a busy program's socket is still live --
    which also settles whether Winsock answers `WSAEWOULDBLOCK` there.
  - The harness's ssh: a bare round's commands are sessions on one master
    (`$XDG_RUNTIME_DIR/fenestal-ssh`, `ssh -O check`); a machine powered off
    mid-round fails each command within 60 s and `env_alive()` does not call
    the program gone; a rebooted machine's master is replaced within 30 s;
    sshd's ten sessions a connection are not run out (hands, hold and bridge
    beside the commands); `bare-checks` on the Pi keeps its 30-minute
    replay.
  - The agents' numbered lines on schenker's Windows and the Mac: a question
    given up on, then another, takes its own answer; `stress`'s "the program
    ends when it is asked to" on `win64-*-native`, an ASan program's
    non-zero exit seen, and `round`'s Windows exit the program's code.
  - Another machine's monitor: `FNL_DRIVE_BARE_OUTPUT` (`thinkpad=...`),
    `FNL_DRIVE_NATIVE_OUTPUT` and `FNL_DRIVE_MAC_OUTPUT` move the window
    there through the port, a wrong name a skipped environment, and what
    weston does with it. A bare machine's opening facts on Linux and
    FreeBSD and the Mac's at a round's start; `MESA_*` and `LP_*` reaching
    a laptop's and a Mac's program.
  - A bare machine's keys: a KMS round whose testbed is killed mid-round
    sends no key (the VT on schenker watched); on a bare Xorg a key waits
    for the focus or PointerRoot. `round --ssh`'s fault section reading the
    log through its refresh with no empty read.
  - `portal --record 5 x.mkv` on this desk, now `screencast --record`'s
    program, its gst-launch ended by its PID.
  - `bench`: each record checked (`benchkeep.c`, shared with `bench-sweep`),
    kept with the commit and a ledger line under `--env`, and a word it
    would cut refused; `bench-sweep` refusing a Windows command line past
    897 bytes and more than 32 passed words. `bench-report` over more than
    4096 records and 1024 series, `--csv` in bounded memory, a percentile
    chart with no minimum labelled right, `--compare` with a record path as
    its second side. `bench` now links `json.c`, `benchcheck.c` and
    `ledger.c` in the Windows trees: built warning-free under gcc, clang and
    clang-cl.
  - The probes: `wsidrag` on schenker's 580 driver with the `connection`
    escape reached; `heldpresent` on schenker's weston on NVK
    (`tools/probe/heldpresent.sh`), with its count of frames presented while
    their fence was unseen; `wsisw shm` on the thinkpad, its counts after a
    round trip; `nvkatlas` with `NVKATLAS_IDLE=12` on the GTX 1050 Ti, under
    the validation layer too. Each draft's figures checked against the new
    output.
  - The rounds' verdicts: `CAP_MAXIMIZE`, cleared for FreeBSD's Wayland
    (sway), so round's maximize sections are skipped with a line there and
    the stress round's "the library's round passed" passes on fpbox; a tsan
    round skipped on `kms:nvidia` and wherever the GPU it would draw on is
    bound to NVIDIA's module (`tsan_on_nvidia()`), and round's GPU section
    under tsan keeping off that driver; a KMS round named `:nouveau` or
    `:nvidia` moving the GPU there first (`bare_driver_move()`), the program
    told `FNL_GPU=nvidia` and, outside tsan, `FNL_GPU_DRIVER=switch`, its
    checker environment keyed on the driver in place and the sweeps' ledger
    `driver` the one the record's GPU name shows; round's "the renderer is
    the one named", "the GPU is the one asked for" and the kernel driver,
    with 20 s more for a discrete GPU waking from runtime suspend; a release
    round whose environment named the layer stopped where the program has
    not loaded it (`env_has_module()`: the agents' `module`, `/proc/<pid>/
    maps`, `procstat`); this desk's `asan` round with lavapipe preloaded and
    its `tsan` round under `tsan-lavapipe.supp` too; a Mac Vulkan checker
    with no Khronos loader skipped for the layer, and Metal's validation
    seen ("Metal: API validation is on", which assumes the debug device's
    class name holds "Debug") with its `failed assertion` lines a report;
    a machine's program's exit status read from `<log>.exit`, so a checker
    cell that exits on a leak after its count is failed, not tabulated.
  - The checks `stress.c` owed, each run once in every environment that
    has what it declares, and DESIGN *Driven from inside* given what they
    show: a 640 KB paste whole (`agent_clip_put()` and `agent_say()` no
    longer cut, beside the numbered lines); two wheel steps as two notches;
    the size floor by a request and by a hand at the corner; the grab
    ring's corner (`CAP_GRAB_RING`; whether the pointer's place reaches the
    ring on Wayland); eight resizes back to back, the window's own pixels
    under 40 % black (`CAP_READ_PIXELS`, X11's alone now); the move to
    another monitor and back, then by the output list (`CAP_MULTI_OUTPUT`,
    `CAP_OUTPUT_PICK`; whether the agents' `moveby` and `mons` share their
    coordinates); round's own move on Wayland as a fullscreen window's;
    F10's second window, F12's three views and back, F10 hiding it, the
    first window drawing on (`CAP_SECOND_WINDOW`); a size below the floor
    clamped on every backend.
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

