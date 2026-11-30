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
  `pace.py` (a menu shut) does not measure.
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
- **A native Windows `abidump` for the Direct3D 12 baselines.** The sweep's
  Windows trees are cross builds, which skip the layout dump, so
  `tools/abi/fenestal-1-d3d12*.abi` is checked only by a native build's
  `abidump`; CI's macOS job is native and checks the Metal sets, but no job
  on a Windows host does. The laptop can, through its agent
  (`round --stage` carries the tree). The same run reads the baseline's
  first diff once, which `docs/api-1.0-plan.md` §7 asks for.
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
- **The Pi's `tsan` round** fails on lavapipe's own race (the
  `_mesa_hash_table_copy` one `tsan.supp` covers), which the ARM library has
  no symbols for, so the existing key cannot match: a symbol source for it,
  the distribution's debug info or a Mesa built for ARM with its own.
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
  video through GStreamer -- what `wayland_driver.py`'s injection, the
  `composited` check and `screencast.py` want, in C. Owed: X11 keeps
  `x11_driver.py`'s XTEST for its own side, or the unmanaged Xorg round gets
  a portal client of its own; macOS keeps the server's side, so
  `native_driver.py` and `mac_driver.py` stay.
- **B. `round.c` learns the matrix.** `--ssh`/`--command` reach one window on
  one machine; what `environment.py` and its drivers add is every
  `@machine:device`, the output a round runs on, the target monitor, the
  busy/off/locked and `Unavailable` skips, `--status`/`--setup`, the staging
  and the ledger line `status.py` reads. Done in C: `round` is built on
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
  machine written into the host file -- all of them bare_driver.py's account
  in C (tools/drive/bare.c), with schenker's and the Pi's `--setup` run
  (2026-11-28: the config files byte for byte what Python wrote, the Pi's
  debug info fetched). pace and bench build on Windows too. The bare
  machines' server management is C's as well -- `--up`, `--weston`,
  `--driver` and `--down` (tools/drive/bare.c: the cookie, Xorg as a
  transient unit on the VT, every output arranged, weston as a login
  session on the same VT with its own configuration, the GPU moved between
  kernel drivers by the installed helper, the VT given back). What
  is still `environment.py`'s and the drivers': the agents' verbs of input
  and capture, for what the port cannot be from outside -- where a harness
  has no portal. The two desktops' rounds are C's: the Mac's by ssh alone
  (ssh starts the program and the port drives it: `macos-metal-native`, 28
  checks, none failed, 2026-11-29), and the Windows laptop's through its
  agent (`round --agent <host>`: the agent's `run` on the desktop, its
  stderr down a relayed port, the port through the bridge over one held
  ssh -- `win64-vulkan-native` and `win64-d3d12-native`, 34 checks each,
  2026-11-29). `--stage` sends either machine its own tree's files. With A and B, `stress.py`,
  `environment.py`, the drivers, `pace.py`, `bench.py` and `mcp_check.py`
  are a launcher.

  The stress round itself is C's now for both desktops
  (`tools/drive/stress.c`, 2026-11-30): it starts the program, asks the
  window server's half through `env.c`/`x11q`/`portal --serve`/`shot`, and
  hands the library's checks to `round --socket --keep-alive` against the
  same window, so round's 32 are not a second copy. `x11-vulkan` passes 64
  checks and `wayland-vulkan` 45, `--capture` included. The bare machines
  are C's too, driven there by `uinput-hands` (`tools/drive/uinput_hands.c`)
  as root and reached by `round --connect` over the bridge: on the Pi
  `kms-vulkan-bare` passes 31 checks, `x11-vulkan-bare` 54 (the X server
  forwarded through ssh, bare_driver.py's way) and `wayland-vulkan-bare` 41.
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
  that still answers cannot. What it does not reach yet is the layouts and
  display modes, `kms_grab`, and the instruments below.

  A Windows round through `round.exe` on schenker's Windows (2026-11-28)
  runs and passes all 33 checks, the second window's own port included --
  opening, keys, the titlebar, the pointer and its capture, the frame read
  back, a move to another GPU and another output, a second window driven
  through `-2.sock`, and the way out. An earlier run's one miss (the second
  window's `-2.sock`) did not come back over three builds: `mcp_open()`
  numbers it correctly (traced: `n=1` live, `continue`, `n=2` bound and
  served), and that run had staged an older `fenestal-testbed.exe`; a
  current tree's build has nothing owed here.
- **C. The checks `round.c` has not learned.** Done: what the port can
  answer of them -- the log's cleanliness by the level the sink was handed
  (the new `log` tool: a warning is one the library called a warning, which
  no whitelist of a good round's text could say), a resize through the
  `size` knob, and maximize and restore with the window's height growing
  and coming back. Done in `stress.c` for the two desktops and the bare
  machines: `server-rect`'s other half, the work area, the WM properties,
  the composited titlebar, minimize and unminimize (X11's), a titlebar drag
  measured by the pointer's own travel, and a paste from another program
  through `xclip`. Owed, all of it the window server's side and not the
  port's: `known-layout` and `layout-groups`, the dead-key and group
  switches and `remap-key` (each changes the desk's layout), the desk's
  layout and the input method; `forced-hotplug` and `display-modes` whole;
  the KMS scanout's own `kms_grab`; and the agents' own copies of the ones
  above. Each needs A's portal, X11's own side, uinput or KMS, as
  `environment.py`'s drivers have them, not a tool of the port's.
- **D. What stays whatever A to C say.** `selftest.py`, `signals.py`,
  `soak.py`, `status.py`, `ledger.py`; `kms_grab.py` and `uinput_hands.py` for
  the bare machines, where there is no portal and uinput is the way in;
  `input_hold.py` while any Python driver still holds the desk's devices.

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
