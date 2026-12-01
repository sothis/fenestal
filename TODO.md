# TODO

What is owed, as opposed to what is known. `DESIGN.md` is the record of
what was measured; an item answered there, with its measurement, comes off
this list.

Only what can be done with what is here -- this desktop, the Pi 4 and
schenker's Linux -- is listed. What needs hardware the lab does not have and
will not get (an HDR panel, a Mac, a Windows laptop, FreeBSD on a machine, a
tablet, a second monitor of one model, a GPU that can be plugged) is not a
to-do: it is recorded as untested in DESIGN *Compatibility*, *Never run on
the hardware*.

## Reports drafted, not sent

Each is written with its reproduction and wants the account that files it.

- **Mesa, two X11 software-WSI reports**: `docs/mesa-x11-sw.md`.
- **Mesa display WSI**: `docs/mesa-wsi-display.md` (the plane kept for a
  connector given another CRTC, and the formats leak that fails a switching
  `asan` round), and the comment for Mesa #15248 beside it.
- **Mesa and drm/nouveau, runtime suspend garbling tiled images in VRAM**:
  `docs/mesa-nvk-pascal.md` -- the comment on #16729, the drm/nouveau
  report, the comment on #16535.
- **NVIDIA, the X11 stale swapchain**: `docs/nvidia-x11-stale-swapchain.md`,
  with `tools/probe/wsidrag.c` and an `nvidia-bug-report.log`.
- **weston, a held update applied with xdg_surface state after it**:
  `docs/weston-held-update-xdg-state.md`, after `tools/probe/heldgeom.c` has
  been run on 16.0.2.
- **Intel, the swapchain stall**: `docs/intel-swapchain-stall.md`.

## Defects found by reading, not yet fixed

- **Optimisations measured and not taken:** Win32's `seed_held_keys()` asks
  about 230 scancodes per focus gain; Cocoa runs `update_scale()` twice for one
  backing change and `screens_named()` is O(n^2) per forced publish; KMS
  re-enumerates the CRTCs five times per mode set; X11 re-reads
  `_NET_WM_STATE` inside dispatch, and pays three round trips for the default
  cursor before the opening waits on a scaled desktop. The window image's
  depth is cleared on Vulkan for frames whose scene is offscreen, which
  Direct3D 12 and Metal skip: measured on Vulkan at 0.2412 ms a frame
  against 0.2399 with the load op flipped to `DONT_CARE`, inside the runs'
  spread (DESIGN *A pipeline per target*), so the one render pass is kept.
  X11's refused pointer grab is retried at most once in 50 ms while a
  capture is suspended, not once a motion. Win32's raw-input thread is kept
  as it is: it is woken by every report to stamp `fnl_input_latency_ms()`,
  some 8% of a core at an 8 kHz mouse, and registering only while counting
  or captured would coarsen that figure to `GetMessageTime()`'s 16 ms tick,
  which the header promises. The two `CLOCK_THREAD_CPUTIME_ID` calls a
  frame that back `fnl_frame_cpu_ms()`, the 256-byte GPU name
  `events_post_state()` copies every turn, and a resting window's wake at
  the display period (0.2 to 0.5% of a core, DESIGN *At rest*) are the same
  kind: measured, and below what a change would repay.
- **`fnl_gpu_current()` lagged a GPU move until the list's next publish.**
  Vulkan now publishes the pick's list and current as the pick is made
  (`pick_device()`), so the name and the current change together and
  `fnl_request_gpu()` no longer refuses the way back in the gap. What is
  owed is the round that proves it: the x11 `asan` round on
  schenker, whose move back failed every time before `round` waited the gap
  out (`landed_whole()` in tools/drive/round.c, kept as the client's guard).
  The cross-move path is not covered: there the list stands as it was until
  the window is on the GPU moved, by design.
- **An open titlebar drop-down rebuilds its rows on every pointer motion.**
  `ctl_popup_hit()` (controls.c) calls `ctl_list()`, which copies the GPU and
  output lists and formats every row, to learn a rectangle the hit test
  needs; the input thread pays two or three `App::lock` acquisitions and a
  few kilobytes of copies and `snprintf` per motion while a list is open,
  and the next frame rebuilds the same list to draw it. A geometry-only hit
  test, or the drawn list's rectangle published as the claims are, would
  remove it; it wants a round on the input latency with a menu open, which
  `pace_sweep.c` (a menu shut) does not measure.
- **HDR's encode pass samples the whole window's image into the window's
  rectangle** when the swapchain image is larger than the window (a resize
  drag on Wayland's viewport or X11's scaling): the encode framebuffer and
  viewport are the window's extent, the image is the buffer's, and the
  covering triangle's uv runs over all of it. HDR only, and only while
  `sc_extent != a->extent`; the uv wants scaling by the two extents' ratio,
  through a push block the encode's layout does not have yet.
- **Wayland's `registry_remove` answers for outputs alone.** A compositor
  that removes a seat, a presentation or a cursor-shape global leaves the
  proxies stale, and the next request on one is a protocol error that drops
  the connection; handling it wants the seat's teardown, which is a
  different thing from an output's. Rare on a desktop.
- **X11's scaled cursor assumes the server's bitmaps are LSBFirst with a
  32-bit scanline pad.** The setup's `bitmap_format_bit_order` and
  `bitmap_format_scanline_pad` are never read, so a server reporting
  otherwise draws a cursor at a scale other than 100% mirrored or garbled;
  every server measured is LSBFirst and 32.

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
- **A move to a monitor of another scale**, which this desk has (DP-1 and
  DVI-D-1): the window must rebuild at the scale of the output it lands on, the
  one thing a same-scale pair cannot show.
- **macOS's latch to screen, 69 to 70 ms where Direct3D 12 is 19.8 to 20.3**
  (DESIGN *Benchmarking*'s table), and unexplained there. Cocoa invites no
  frames: its throttle is `nextDrawable`, and `MT_DRAWABLES` is two, so the
  CPU may be two frames ahead of the layer and WindowServer composites
  behind that -- four frames at 60 Hz. The experiment, on the one Intel Mac:
  `MT_DRAWABLES` at one and at three, and a presented-handler invitation in
  `present_settle()`'s place for acquiring ahead, each read by the bench's
  latch-to-screen row.
- **The Pi's `tsan` round** has been known to fail on lavapipe's own race
  (the `_mesa_hash_table_copy` one `tsan.supp` covers), which the ARM
  library has no symbols for, so the existing key cannot match: a symbol
  source for it, the distribution's debug info or a Mesa built for ARM with
  its own. Run on 2026-12-01 (`x11-vulkan-bare@pi4`, tsan: 80 checks, none
  failed, no ThreadSanitizer report), so the round is sound; the symbol
  source is owed only if the race recurs.
- **The copy path's 33 ms hiccup on schenker's eDP with the GTX 1050 Ti**:
  three or four runs in ten miss every vblank (p99 33.3 ms), the rest draw
  every frame in 16.7. Not the GPU clock, the ranking, a fixed hold, the
  controller's decision or the copy's serialisation (each measured); the bad
  runs have in common a whole-run GPU time of 1.82 ms against 2.9 to 3.7. It
  wants a trace of a bad run itself (`X_LATELOG` under the harness), or a
  comparison with another program on that GPU.
- **A second lit output costs a KMS open about 200 ms** (343 to 368 ms warm
  against 126 to 150 with HDMI off), all of it in the open: `open_output()`
  reads every connector and `crtcs_save()` every lit CRTC. Which outputs a KMS
  window lights is a policy question (DESIGN *KMS: no window server*).
- **KMS's cursor plane.** Where the legacy `DRM_MODE_CURSOR` MOVE is refused
  the display path falls back to a synchronous atomic commit that waits the
  CRTC's flip, and the pump reads no key or button until it comes back; the
  copy path sends a non-blocking commit of its own for every motion report,
  up to 1 kHz. Coalescing the copy path's to one commit a read batch, and
  keeping the display path's fallback on the mover thread, want a round on
  schenker's KMS with `--hands`, on each kernel driver.
- **A KMS move asked of an output that is away survives another output's
  change.** `outputs_rescan()` now keeps `away_owed_app` while the ask is
  still owed; the round is two outputs, one forced off, the window asked for
  it, the other changed before it returns, then the first forced on -- the
  window must land there, and the log name the move.

## The MCP port, and when the Python drivers can go

DESIGN *Driven from inside* is the record of what the port does; this is what
is still owed before the Python under `tools/drive/` is only a launcher. The
three C instruments carry the library's side of the seam -- `round.c` the
checks, `pacers.c` a pacing cell, `benchc.c` a benchmark run -- and what is
missing is the window server's side and the matrix around them. The four parts
are in the order they unblock each other; A is what nothing else can do
without.

- **A. `portal.c` finished -- the compositor's own account.** Done: the client
  speaks the xdg desktop portal's `org.freedesktop.portal.RemoteDesktop`
  (CreateSession, SelectDevices, Start, Notify*) and Screenshot, on a bus
  client of this tree's own (`dbus.c`: the Request/Response pair, `a{sv}`
  read and written, SCM_RIGHTS after the `NEGOTIATE_UNIX_FD` a peer must ask
  for). `portal --move/--key/--button` inject through the compositor,
  `--screenshot` takes the composited picture and `--record` a ScreenCast
  video through GStreamer -- what `portal.c`'s injection and the
  `composited` check want, in C; `tools/drive/screencast.c` is
  `screencast.c`'s own tool, the grant and the token its own. Owed: X11
  keeps
  `x11q.c`'s XTEST for its own side, or the unmanaged Xorg round gets
  a portal client of its own; macOS keeps the server's side, so
  `agent.c` and `agent.c` stay.
- **B. `round.c` learns the matrix.** `--ssh`/`--command` reach one window on
  one machine; what `env.c` and its drivers add is every
  `@machine:device`, the output a round runs on, the target monitor, the
  busy/off/locked and `Unavailable` skips, `--status`/`--setup`, the staging
  and the ledger line `status.c` reads. Done in C: `round` is built on
  Windows (its own .exe by CreateProcess, its AF_UNIX port through Winsock)
  and `mcp_round.py` is gone; `--env`, `--output` and `--skip` are the
  launcher's; `--status <machine>` prints what a bare machine has and owes
  (facts, packages, servers, the debug-info check), `--stage <machine>
  [--variant v]` copies the tree's program there with the checker's runtimes
  and suppressions and proves it links, and `--setup <machine>` does what the
  machine is owed, as root: the packages, the account's groups and uinput,
  nouveau quieted and the kernel's messages off the VT in front,
  `tools/gpu-driver.sh` installed behind its socket and the sudoers rule
  beside it, the Vulkan drivers' debug info fetched by build id, and the
  machine written into the host file -- all of them bare.c's account
  in C (tools/drive/bare.c), with schenker's and the Pi's `--setup` run
  (2026-11-28: the config files byte for byte what Python wrote, the Pi's
  debug info fetched). pace and bench build on Windows too. The bare
  machines' server management is C's as well -- `--up`, `--weston`,
  `--driver` and `--down` (tools/drive/bare.c: the cookie, Xorg as a
  transient unit on the VT, every output arranged, weston as a login
  session on the same VT with its own configuration, the GPU moved between
  kernel drivers by the installed helper, the VT given back). What
  is still `env.c`'s and the drivers': the agents' verbs of input
  and capture, for what the port cannot be from outside -- where a harness
  has no portal. The two desktops' rounds are C's: the Mac's by ssh alone
  (ssh starts the program and the port drives it: `macos-metal-native`, 28
  checks, none failed, 2026-11-29), and the Windows laptop's through its
  agent (`round --agent <host>`: the agent's `run` on the desktop, its
  stderr down a relayed port, the port through the bridge over one held
  ssh -- `win64-vulkan-native` and `win64-d3d12-native`, 34 checks each,
  2026-11-29). `--stage` sends either machine its own tree's files. With A and B, `stress.c`,
  `env.c`, the drivers, `pace_sweep.c`, `bench_sweep.c` and `mcp_check.c`
  are a launcher.

  The stress round itself is C's now for both desktops
  (`tools/drive/stress.c`, 2026-11-30): it starts the program, asks the
  window server's half through `env.c`/`x11q`/`portal --serve`/`shot`, and
  hands the library's checks to `round --socket --keep-alive` against the
  same window, so round's 32 are not a second copy. A hand on the machine
  cannot land in it: its own keyboards, mice and touchpads are held by
  `input-hold` (`tools/drive/input_hold.c`), started as root by ssh on this
  desk and staged to a bare machine before the program, and given back at
  the round's end -- by its stdin, or by the chord, which stops the sweep.
  `x11-vulkan` passes 64
  checks and `wayland-vulkan` 45, `--capture` included. The bare machines
  are C's too, driven there by `uinput-hands` (`tools/drive/uinput_hands.c`)
  as root and reached by `round --connect` over the bridge: on the Pi
  `kms-vulkan-bare` passes 31 checks, `x11-vulkan-bare` 54 (the X server
  forwarded through ssh, bare.c's way) and `wayland-vulkan-bare` 41.
  Two findings came with them: a bare X server's `comm` is fifteen
  characters, so `pkill -x fenestal-testbed` left the old program holding
  the staged file; and weston 15 with no shell named runs **kiosk**, which
  maximises every window and ignores `unset_maximized` -- the ini now names
  `shell=desktop`, and weston's dropped requests are asked again by round.
  The two laptops are C's too (`tools/drive/agent.c`, one line protocol for
  `windows_agent.ps1` and `mac_agent.m`): `win64-vulkan-native` and
  `win64-d3d12-native` on schenker's Windows pass 55 checks each,
  `macos-metal-native` and `macos-vulkan-native` on its Mac 55 each, and
  round's own `--agent` is that code now rather than a second copy. Three
  things the laptops taught: a Mac's pointer moves by absolute CGEvents (a
  relative nudge only carries a captured pointer's deltas), so a drag there
  is a warp a step at a time; a program closed under a Mac's pointer makes
  the window server post a move of its own, so the agent's note is written
  at its exit, or the next round skips the machine it just drove; and a
  Windows agent's `alive` can refuse the process it names, where a port
  that still answers cannot.

  The layouts and display modes are C's now (2026-11-30): text entry, its
  dead keys and the two composing paths (the library's on X11's spare
  keycode, the desk's layout through gsettings), the compositor's input
  method, `known-layout` on the bare machines (17 keys and 6 dead
  sequences of the German layout), `layout-groups` on KMS, and the
  titlebar's mode and output lists with the forced hotplug. `kms_grab` is
  `tools/drive/kms_grab.c`, run there by root: the framebuffer mapped (or,
  for i915's own -- which is no dumb buffer -- exported and read back by
  Mesa's EGL through dlopen) and the cursor plane blended in, so the
  round's pictures are the scanout and `drawn-pointer` can run. Four
  findings came with them: the portal's relative motion is accepted by
  mutter and moves nothing on this desk (2026-11-30; keys arrive, the
  pointer does not, and the desk's drag checks fail until it moves again);
  a bare Xorg keeps the US keymap on a device it opened, so the console's
  layout is given to every keyboard by `-configdir` and an InputClass, and
  not by `setxkbmap` after the start, which changes the core keyboard
  alone; `DRM_IOCTL_MODE_MAP_DUMB`'s fake offset must be used before
  `GEM_CLOSE`, or i915's mmap is refused; and a `KMS: <out> ... <n> modes`
  line's count must be read backwards from the noun, or a mode list of six
  reads as one; and a bare server's drag is warped a step at a time, the
  pointer's travel aimed at a point and not by libinput's acceleration.
  Results: the Pi's three environments 50, 71 and 52 checks, none failed;
  schenker's KMS 48 with the drawn pointer seen in the scanout (119
  pixels); `win64-vulkan-native@schenker:intel` 69, none failed, its
  `dead-layout` on the agent's `layoutload`/`layoutask` seam and Windows'
  US-International's Shift accent taken as diaeresis (ü); `wayland-vulkan`
  58 and none failed; `x11-vulkan` 82, none failed, once mutter's pointer
  moved again -- for an hour the portal took its relative motion and moved
  nothing on this desk (2026-11-30), and a session that wedges that way
  fails the round's two drag checks alone; and `macos-metal-native` and
  `macos-vulkan-native` 69 each and none failed, `dead-layout` included.
  The Mac taught one thing of its own: a synthesized key of virtual
  keycode 0 (A's place on the board) never reaches an application --
  every other key does, and the agent answers that it posted it -- so the
  text-entry checks type S, which is no statement about A and is delivered
  everywhere. Owed: nothing of the layouts; the instruments below.

  A Windows round through `round.exe` on schenker's Windows (2026-11-28)
  runs and passes all 33 checks, the second window's own port included --
  opening, keys, the titlebar, the pointer and its capture, the frame read
  back, a move to another GPU and another output, a second window driven
  through `-2.sock`, and the way out. An earlier run's one miss (the second
  window's `-2.sock`) did not come back over three builds: `mcp_open()`
  numbers it correctly (traced: `n=1` live, `continue`, `n=2` bound and
  served), and that run had staged an older `fenestal-testbed.exe`; a
  current tree's build has nothing owed here.
- **C. The checks `round.c` has not learned.** Done, the layouts and
  display modes included (2026-11-30; see the paragraph above). What the port can
  answer of them -- the log's cleanliness by the level the sink was handed
  (the new `log` tool: a warning is one the library called a warning, which
  no whitelist of a good round's text could say), a resize through the
  `size` knob, and maximize and restore with the window's height growing
  and coming back. Done in `stress.c` for the two desktops and the bare
  machines: `server-rect`'s other half, the work area, the WM properties,
  the composited titlebar, minimize and unminimize (X11's), a titlebar drag
  measured by the pointer's own travel, and a paste from another program
  through `xclip`. The bare machines' layout checks are there too, the
  X server's keymap given the console's by an InputClass. Still owed: the
  laptops' own layout switches (the agents' `layoutload`/`layoutask`
  commands are the seam, and `env_layout_get` is in), and the desk's own
  rounds while mutter moves no pointer.
  FreeBSD is C's too, in parallel with the Python port there: `bare.c`
  knows FreeBSD's `/etc/os-release`, gives the machine the `freebsd`
  tree (`uname -s` with `uname -m`), starts Xorg through `daemon(8)` with
  a pidfile and reads its keymap out of `rc.conf` (`de.noacc` is XKB's
  `de` with `nodeadkeys`), gives the VT back with `vidcontrol`, runs sway
  in place of weston (seatd-launch, a literal config, its own wayland-N
  under the drive directory), stages the portable `uinput-hands`
  (FreeBSD's `/dev/evdev/uinput.h`: same structs, its ioctls) and prints
  its facts and status off `sysctl`/`pciconf`/`kldstat` and `drm_info`
  where Linux has lscpu and sysfs. `env.c` takes `forced-hotplug` and the
  KMS scanout off a FreeBSD machine's capabilities (no sysfs, no Linux
  DRM ioctls), takes the Wayland round's picture with `grim`, and hands
  the program its line's own environment (`MESA_*`, `LP_*`, `VK_*`), as
  bare.c's forwarding did.
  On fpbox: `x11-vulkan-bare` 69 checks, none failed; `kms-vulkan-bare`
  47, none failed (the library reads FreeBSD's xkeyboard-config, and
  `FNL_KMS_LAYOUT`'s de(nodeadkeys),us switches with Alt+Shift);
  `wayland-vulkan-bare` (sway) 50, with the two a floating view cannot
  do -- maximize and unmaximize -- which the Python round there has too.
  Three things it taught: an Xorg already up without the round's
  `-configdir` keeps the US keymap on the device the round types through,
  and a start that drops the machine's own config dir lets Xorg pick the
  legacy intel DDX, whose GTT mapping panics i915 (two reboots, fpbox,
  2026-11-30), so the round writes its own modesetting Device pin beside
  the keyboard InputClass; a `ps -axo args | grep` check matches the
  shell running it and never restarts anything (ask the server's pid);
  and a program wedged in Mesa's WSI queue takes the TERM and keeps the
  staged file busy, so the cleanup ends with KILL.
- **D. What stays whatever A to C say.** `ledger.c` and `status.c` only
  while the instruments that write through them are Python's -- the soak's
  line is `ledger.c`'s now (the one writer round.c shares) and the table is
  `status.c`'s, the same output line for line, `--stale` and the filters
  included; the selftest, the signal round and the soak are C's:
  `selftest.c` (twelve probes, reported as selftest.c's are), `signals.c`
  (INT, TERM and HUP at random moments, the second into a teardown) and
  `soak.c` (the resident set sampled and the line in the ledger), the last
  two on one of this desktop's environments (2026-11-30); and the pacing
  sweep's rate rows are `pace_sweep.c`'s, a column an environment started as
  a round starts one (`env.c` now takes any program, its words and its own
  ENV), the figures the drive's count and the port's CPU, the cells and the
  device in the ledger. And the benchmark sweep is C's too: `bench_sweep.c`
  runs the testbed's bench mode in each environment as a round starts it,
  brings the records home, `benchcheck.c` checks them against
  `tools/bench/schema.json` (the same verdicts and lines as
  `tools/drive/benchcheck.c`, over the whole record corpus and a set of broken
  ones), `bench-check` is that check by hand, and each record is kept with
  the tree's commit and a line in the ledger. And the tables are C's:
  `bench_report.c` is `tools/drive/bench_report.c` -- Markdown, `--csv`,
  `--compare`, `--fit` and the `--html` page with its SVG charts -- its
  output bench_report.c's line for line over the whole record corpus. And the
  port's own check is C's: `mcp_check.c` -> `mcp-check` (a socket or a
  command's pipes, the same checks, PASS or FAIL, the capture's size read
  off its PNG and a line in the ledger) -- its verdicts mcp_check.c's,
  check for check, over the same program. And the sweep's `border` row is
  C's: the testbed started as a round starts it, its bottom-right corner
  held by `env_scrub()` for `--seconds`, the rates read off the
  `--frame-times` lines as they are written (`logtail.c`) -- pace_sweep.c's
  `measure_border()`, and the row a column of the sweep. And bench_sweep.c's
  `--hands` is C's too: the same reading of the log for the measuring
  markers, the pointer moving round the window through each measure, for
  the latency rows -- everywhere but this desk, as bench_sweep.c says.
  `input_hold.c` stays only while a Python round is what holds the desk's
  devices.
  Under `tools/probe` the three scripts that only read what a program or a
  machine says are C's: `xkbdiff.c` -> `xkbdiff` (keymapdump's reading
  against xkbcli's, or setxkbmap's through xkbcomp, over every pair the
  data lists: its lines and counts xkbdiff.c's, the full 594 pairs, the
  16 that differ, and the `--verbose` keys), `screen_means.c` ->
  `screen-means` (kms_grab's PPM sampled: the same rows as screen_means.c
  over a fake grab, black, changing, a failed grab and none read) and
  `dissolve_means.c` -> `dissolve-means` (the dissolve window captured
  with `import`, its means, bar and note the same as dissolve.c's against
  an xmessage window, with PIL's grey rounding), and the two that run
  things on a bare machine are C's as well: `bare-run` (`bare_run.c`, over
  bare.c's staging, ssh and server bring-up: one program copied over and
  read as it runs, `--kms`, `--weston`, `--driver` and `--env` as the
  script had them, the local tree swapped for the machine's and the
  machine's own words handed over; its streams and exit code are the
  program's, one outliving its seconds killed by name, the same 255
  through ssh as the script got) and `bare-checks` (`bare_checks.c`: a
  tree's generated/checks.txt run on the machine with the corpus beside
  it -- the six checks and their lines identical to bare_checks.c's on
  the Pi, a planted failing check's FAIL line and listing identical too,
  and a ledger line each). And the two that run on a laptop are C's:
  `native-run` (`native_run.c`, over agent.c's install, `runall` relay,
  find and close: a program copied over, run on the desktop with its two
  streams relayed to stderr -- agent.c's own reading of the
  0x1e-marked exit line and its messages, without a Python process -- and
  closed at its seconds rather than killed) and `native-nap`
  (`native_nap.c`: the RTCWAKE setting asked, nap and the optional testbed
  spawned and left, the logs read over plain ssh a connection at a time
  across the sleep, `powercfg /requests` read for SYSTEM and DISPLAY, the
  window and the screens looked at after the wake). Both build clean in
  every tree and their no-laptop and not-Windows paths are checked; run
  on schenker booted into Windows (2026-12-01): `native-run` carried a
  cross-built `abidump.exe` over and relayed its dump (the Direct3D 12
  baselines' proof, DESIGN *The ABI against a baseline*), and
  `native-nap` suspended the laptop with a testbed drawing, saw it woken
  by nap's own timer 45.0 s later, the frame lines continuing past the
  wake -- under a `native-nap` built with ASan, which found a
  heap-use-after-free in its log reading (the tail's lines pointed into a
  buffer it had freed) and is fixed. Its post-wake check read "the window
  is gone" because the agent's connection killed the window:
  `agent_windows_conn()` sent `kill fenestal-testbed fenestal-dev` after
  the greeting whether or not it was asked to keep what was running, a
  kill the Python driver left to its callers. `agent_windows_keep()` no
  longer sends it, and the run on schenker's Windows (2026-12-01, 45.0 s
  asleep) finds the window there, the process the one it started, drawing
  at 120 fps. And
  tools/drive's last two operational scripts are C's: `power` (`power.c`:
  where, boot, learn and wake -- efibootmgr's next boot from the key,
  `{fwbootmgr} bootsequence` from Windows, a plain restart out of macOS,
  the magic packet and the waits for a logon's input to age; `where` and
  `learn` checked against power.c's, the boot and wake paths never run)
  and `screencast` (`screencast.c`: the ScreenCast portal, its token and
  GStreamer -- `--status` and the no-token refusal identical to
  screencast.c's). A recording cannot be checked on this desk yet: GNOME
  50's portal answers SelectSources `org.freedesktop.portal.Error.
  InvalidArgument: Unavailable cursor mode 2`, portal.c's `--record` as
  well, so the composited capture wants asking after -- a defect to
  settle, not the port's.
  Of the build's own Python, the four checkers are C's:
  `tools/check-layering.c` (the src/ layering by hand-matched identifiers,
  its table and failures byte for byte check-layering.py's),
  `tools/check-tables.c` (the keys, events, buttons, cursors and
  FnlDrawState fields, its summary identical), `tools/check-abidump.c`
  (the headers' typedefs and macros against abidump.c's S/F/E lines: the
  declarator reader, the FnlEvent union's dotted fields and the two
  sorted diffs, identical on the tree and on a mutated one) and
  `tools/check-version-map.c` (fenestal.map against the headers and, with
  --so, readelf's dyn-syms against the map's nodes -- identical in both
  modes and on a mutated map). All are built by every host tree, and by
  no cross one nor a Windows host; build.sh's `checker` runs a built tool,
  and the shared object's POST_BUILD check runs the C tool where the tree
  has one. `./build.sh linux` passes with no Python in its checks.
  So is the API reference: `tools/mkapidoc.c` parses the headers --
  sections, doc comments, thread tags, the Shows: lists, the four text
  passes and the page -- and its `--check` says the same 146 functions;
  the page is mkapidoc's byte for byte, but for tools/mkapidoc.c's name
  where the script's was, on the tree and on a mutated header. Its
  sections, its 53-item maximum and the found-name ordering are pinned:
  the first C draft linked only outside backticks and split paragraphs
  without the newline, both caught by the byte diff.
  And the packer: `tools/mkdist.c` follows the five scanners, the
  licence restore, the index/worktree candidate sets and the allowlist,
  and writes the same zip -- entries, epoch stamp, index modes, and
  zlib's deflate at zipfile's level (a bare ZipInfo's, the default) fed
  as zipfile feeds it -- byte for byte in every mode (index, --worktree,
  each with and without --keep-comments) on this tree and on a scratch
  git tree of broken files (unterminated comment, Python syntax error,
  heredoc, unbalanced CMake, non-UTF-8), stderr included. It needs zlib's
  headers, so a host without them keeps the script (build.sh's `packer`).
  And the keysym table: `tools/mkkeysyms.c` reads the defines, the aliases
  and the dead keys out of keysymdef.h and writes keysym_table.h and its
  notice -- identical to the script's (stdout, table and notice, but for
  the tool's name in the header) on a header carrying the four names the
  tracked table's 2026.1 had; its refusal on an older header (the four
  named, rc 1), its --force output, and its missing-dead-key error are the
  script's line for line. Unicode's compositions for the 28 dead marks are
  a table in the tool, read out of Python's unicodedata at its making: an
  algorithm would need Unicode's decomposition data besides, and
  recomposition moves as keysymdef does not. The tracked table was
  regenerated by it (one line: the tool's name).
  And the fetchers, on `tools/fetchlib.c`'s shared half (curl/wget/fetch
  for a download, SHA-256 in C, the tar streams read here with xz/zstd/
  gzip as their programs, the paths an archive's members may land at):
  `tools/dxc.c`, `msvc_sdk.c`, `macos_sdk.c`, `moltenvk.c`,
  `macos_universal.c`, `freebsd_sysroot.c` and `vulkan_macos.c` are their
  scripts' --status/--path/--files and refusals byte for byte, and the
  work itself verified against the scripts with the archives already in
  the state directory: dxc's, moltenvk's and the FreeBSD sysroot's
  unpacked trees identical (`diff -r`, the sysroot's 15 packages and
  stderr included; a fresh Python sysroot -- not the months-old one --
  is what it matches), the C splat of the MSVC SDK identical to Python's,
  Vulkan's source extraction identical, and the joined macos tree of
  `macos_universal` identical from lipo down. The layer manifest's
  `json.dump(indent=4)` is tools/drive/json.c's, which needed its pad
  widened for a document 30 levels deep. The fetch tools are host-tree
  CMake targets, and build.sh's `fetchtool` runs a built one.
  `vulkan_macos --build` was then run end to end in a scratch state and
  its two manifests and licence are Python's byte for byte. Owed: the
  fetch paths that download (everything here is cached), and
  `macos_sdk --fetch` over ssh.
  The scripts are retired (2026-12-01), all of them: the last sixteen --
  the parallel session's FreeBSD files and their import closure, and
  macos_sdk/vulkan_macos -- went with the FreeBSD work taken over, so
  tools/ holds no Python at all. Their three remaining uses in C were
  ported first: agent.c reads the pinned SDK off the state directory
  instead of running macos_sdk; bare.c's staging copies a checker round's
  Khronos loader and validation layer (vulkan_macos --build's out/) beside
  a Mac's program and takes a release round's away, and env.c puts the
  round under them with MTL_DEBUG_LAYER; and portal.c's consent message
  names itself. `ruff.toml` and `pyrightconfig.json` and CI's ruff job are
  gone with the Python. The peer's uncommitted FreeBSD changes to those
  four scripts, superseded by the C harness, are kept as a patch under
  ~/.local/state/fenestal/retired-python/.
  A checker round on the Mac now proves the staged loader and layer: the
  `macos-vulkan-native` `gc` round on schenker-mac, 2026-12-01, 80 checks
  none failed, "the validation layer is in the program" among them, with
  Khronos' loader and layer from `vulkan_macos --build` beside the program.
  The Windows laptops' `--status`/`--setup` are C's (`agent.c`'s
  laptop_setup(); `round` asks the machine's `ver`, since one name is a
  bare machine and a laptop): on schenker's Windows, 2026-12-01, the status
  is native_driver.py's byte for byte, a setup of a machine set up changes
  no power setting, task or host line, and one that registers the task
  writes the XML the hand-registered task has -- under the session's
  identity, where the script's USERDOMAIN is WORKGROUP over ssh and
  registered nothing, unsaid. A Windows round's opening facts
  (agent_facts()) are native_driver.py's lines on schenker, 2026-12-01, once
  an environment, and FNL_DRIVE_NATIVE's two readings -- a machine named
  without devices taking native-hosts' for it, and `schenker:intel` --
  select as the script did. Owed: what the Python drivers did and no C
  round does, the bare machines' and the Mac's
  opening facts (bare.c's FACTS is `--status`'s alone), and this desk's
  `VK_*`, `MESA_*`, `LP_*` and `FNL_GPU` handed to a bare machine's
  program, which has its line's words alone (CLAUDE.md promises them). A
  laptop's and a Mac's program is handed `VK_*`, `FNL_VK_*`, `FNL_GPU` and
  `FNL_FAULT`, and a Mac's `MTL_*` and `MVK_*` (`forwarded()`), and
  `FNL_GPU` is the one device of a Windows run: built and not run. Owed,
  on schenker's Windows, warm: `win64-vulkan-native@schenker:intel` with
  `VK_LOADER_LAYERS_ENABLE='*validation'`, which shows the variables
  arriving, and one more run as `FNL_GPU=nvidia`; and the check the Python
  drivers had and stress has not, that a release round which asked for the
  layer by the environment stops where the layer's library is not in the
  program (the agent's `module`). schenker's first testbed
  after a boot opens its window 24 to 29 s after its start with
  C:\fenestal excluded from Defender, so a scan of it there is not the
  cause native_nap.c's comment supposes. The first start through
  env_start() after a boot (2026-12-01) was lost the same way, it seems:
  the testbed drew for some ten seconds while the bridge, also launched for
  the first time, answered no initialize in the client's 5 s
  (`g_timeout_s`), and the start after it could not copy a fenestal-mcp.exe
  still in use. Owed: that start again on a warm machine, which the
  round above is, and the cause.
  The Mac's `--status`/`--setup` are C's (`agent.c`'s mac_grants):
  `round --status schenker-mac` reads both grants, `--setup` raises the
  dialogs for a missing one and writes the machine into mac-hosts. Python
  is run nowhere any more either: bare.c's debug-info pass is a staged C
  helper (tools/drive/buildids.c, `build-ids`, which reads the machines'
  manifests and ELF build ids and whether each one's info is there) and a
  host-side download through fetchlib into /usr/lib/debug; its check-mode
  lines are the old script's byte for byte on this desktop, the staging
  and the run are exercised by `round --status json@localhost`, and the
  fetch half by `round --setup pi4`, which found Arch's debuginfod serves
  no Arch Linux ARM build (DESIGN *A driver's frames*). CI
  packs Windows bundles with `zip`, finds the Mac's SDK with sed over its
  SDKSettings.json, and installs no python3. mkdist's Python syntax check
  stays for a tree that has one again.
  (`kms_grab.c`, `uinput_hands.c` and `input_hold.c` have C twins now:
  `kms_grab.c`, `uinput_hands.c` and `input_hold.c`, the last started by
  the round before the program -- as root by ssh on this desk and on a bare
  machine -- and ended with it, the chord's exit 3 stopping the sweep. This
  desk and fpbox hold their own devices: 82 and 69 checks, none failed,
  2026-11-30.)

## After 1.0: what the 1.0 plan left out

Each is additive in a 1.x and is listed as a non-goal in the header's
*stability* block (docs/api-1.0-plan.md):

- window icon (B3); cursor names beside the key pair (B12);
  `FNL_CURSOR_NONE` and capture without a click (B11);
- minimum and maximum size, window flags (always-on-top, opacity, attention),
  the work area, a runtime move (B9, B10, B13, B4);
- a per-pixel motion texture for TAAU, and with it FSR 2, which would also
  want compute shaders in the three renderers (the tree has none) and the
  passes ported to C11 -- a multi-session subsystem, Vulkan first (B16);
- Direct3D 12 above feature level 11_0 and Metal capability requests, as
  Vulkan's `FnlVulkanSetup` is (B25, B26);
- gamepad and touch; multi-card KMS;
- a log sink and level per host (B8).

Android and iOS, which need touch and the text entry a phone has no mouse
or keyboard for, are planned in `docs/mobile-plan.md`: Android first
(1.1), iOS after (1.2), both additive.

## The cursor image

`fnl_set_cursor_image()` is built on Wayland and X11, and run only on a
nested KWin 6 (virtual backend, 100%) and its Xwayland. Owed:

- KMS: a glyph buffer made from the image, beside the three built-in ones,
  for both the legacy ioctl and the atomic cursor plane, and the mover
  thread told when it changes. The image fits the plane's 64 by 64 at most
  sizes; a larger one wants cropping or the shape.
- Win32: `CreateIconIndirect` from a 32-bit DIB section, set in
  `cursor_apply()`. Windows scales no cursor either, as X11.
- Cocoa: an `NSCursor` from an `NSImage` whose size is the image's points,
  which gives the scale to AppKit as the viewport does on Wayland.
- A desktop session seen by eye, at 100% and 200%; GNOME, weston (no
  cursor shape protocol: the shape path) and a bare Xorg.
- Wayland's fractional scales: an image drawn for 150% is downsampled by the
  compositor from the next whole size the caller drew, not drawn at 150%.
