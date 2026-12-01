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

Each was checked against the code. Most are from the read of the whole tree
of 2026-12-01, and are left because the fix changes what is drawn or paced,
wants a run on a machine, or is a choice.

### The library

- **After a move between two GPUs of one renderer, `fnl_window_create()` is
  refused for the host's life.** `gpu_switch_owed()` (frame.c) sets
  `host->renderer_moving` for every move, and only `renderer_swap()` clears
  it; a move within one renderer has no `renderer_next` and is a plain
  `recover()`, so nothing does, and each window after it fails with "a move
  to another GPU is landing". On Linux, where Vulkan is the one renderer,
  that is every ordinary move. Clear it where `device_recover()` lands, and
  where it gives up; a round that moves the GPU and then opens a window.
- **Small costs, seen and not measured:** Win32's `seed_held_keys()` asks about
  some 94 keys per focus gain; Cocoa runs `update_scale()` twice for one
  backing change and `screens_named()` is O(n^2) per forced publish; KMS lists
  the CRTCs afresh in each of `scan_crtc_pick()`, `scan_dark_elsewhere()` and
  `scan_shown_on()`, some five times a mode set; X11 re-reads `_NET_WM_STATE`
  inside dispatch, and on a scaled desktop its open pays three round trips for
  the default cursor (`cursor_scaled()`) beside its own.
- **Win32's raw-input thread: its cost is not in DESIGN.** It is kept as it
  is: woken by every report to stamp `fnl_input_latency_ms()`, some 8% of a
  core at an 8 kHz mouse, where registering only while counting or captured
  would coarsen that figure to `GetMessageTime()`'s 16 ms tick. The figure and
  the alternative belong in DESIGN *Input latency*.
- **An open titlebar drop-down rebuilds its rows on every pointer motion.**
  `ctl_popup_hit()` (controls.c) calls `ctl_list()`, which makes every row of
  the open list -- the GPU box's copies the GPU list and formats it, the output
  box's copies the outputs -- to learn a rectangle the hit test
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
- **Wayland's `registry_remove()` answers for outputs alone.** The protocol
  keeps a removed global's object valid and its requests ignored, so nothing is
  dropped; but a compositor that takes a seat or the presentation away and
  offers another is not followed. `registry_global()` binds either only where
  none is held, so a replaced seat leaves the window with no input for its
  life, and a replaced cursor-shape manager leaves the device made from the
  first. Following one wants the seat's teardown, which is a different thing
  from an output's. Rare on a desktop.
- **X11's scaled cursor assumes LSBFirst bitmaps and puts its own with a 32-bit
  scanline pad.** The setup's `bitmap_format_bit_order` and
  `bitmap_format_scanline_pad` are never read (the stride a glyph is read back
  with is the reply's own length), so a server reporting otherwise draws a
  cursor at a scale other than 100% mirrored or garbled; every server measured
  is LSBFirst and 32.
- **X11's scaled cursor has its hotspot at the cell's corner.**
  `cursor_scaled()` draws each glyph with its origin at (`cell_left`,
  `cell_ascent`) and makes the cursor with hotspot (0, 0), where
  CreateGlyphCursor's, which 100% uses, is the glyph's origin: at any other
  scale the picture stands down and right of the point clicked. The hotspot
  wants those two, scaled, and a look at 150% and 200%.
- **Cocoa: a logout, restart or shutdown hangs on the program.**
  `applicationShouldTerminate:` answers `NSTerminateLater` for a session
  that is ending, and AppKit then runs the run loop in the modal panel mode
  until it is replied to; the reply is `cocoa_host_close()`'s, reached only
  once `cocoa_pump()` has returned, which it cannot from inside that loop.
  And the reply, were it reached, finishes `terminate:`, which `exit()`s
  under the caller. Either every quit is `NSTerminateCancel` (the logout is
  cancelled, the windows close), or the quit Apple event is taken ahead of
  AppKit, suspended, and resumed from `cocoa_host_close()`.
- **Cocoa: a key the input method takes is a key press as well.**
  `keyDown:` posts the key and then calls `interpretKeyEvents:`, so the
  Enter that commits a composition is the caller's Enter; Win32 drops its
  `VK_PROCESSKEY` and Wayland never delivers one. With a composition up,
  interpret first and post the key only where `doCommandBySelector:` hands
  it back.
- **Cocoa: `mouseMoved:` is not bounded by the window.** With
  `acceptsMouseMovedEvents` the key window's first responder may be sent
  moves from anywhere, so `FNL_EVENT_MOTION` follows a leave and
  `deco_hit()` reads the outside as a resize edge. Unconfirmed on the Mac
  here: `FNL_ECHO_EVENTS=1`, leave the key window, look for `motion`.
- **Metal: a failed command buffer logs every frame**, where the comment in
  `device.m` says it is said once; a latch as `drawable_late` is.
- **Win32: the input method stays associated with text entry off**, so a
  CJK input method composes a game's keys (`ImmAssociateContextEx` at
  `win32_text_input_changed()`); its candidate form is given screen
  coordinates where Chromium, Firefox and SDL give the client's, which has not
  been driven; and a commit longer than 255 UTF-16 units loses its tail
  (`imm_string()`'s cut is the preedit's).
- **Win32: a maximized window under an auto-hide taskbar covers the whole
  monitor**, so the bar cannot be summoned (`max_client_rect()`; one pixel
  left on the bar's edge, by `ABM_GETAUTOHIDEBAREX`).
- **Direct3D 12, HDR (never run):** `colour_probe()` searches the drawing
  adapter's outputs alone, which on a hybrid laptop is not the adapter the
  panel is wired to; the SDR fallback in `d3d_bridge_swapchain()` changes
  the formats on a live vsync remake, under pipelines built for the others;
  and a caller's image and the cover are not multiplied by `sdr_scale`.
- **Direct3D 12: every SRV table is three descriptors wide** and the two
  beside the one read are often unwritten or stale, which Resource Binding
  Tier 1 (Haswell and Broadwell) does not allow; null views at
  `d3d_make_heaps()` and wherever a view's resource is released.
- **Direct3D 12: TAAU's depth view is R32_FLOAT over a resource typed
  D32_FLOAT**, which Direct3D 11 refuses and 12's rule here is unsettled;
  `R32_TYPELESS` with a D32 clear value is valid under either. The
  snapshot's fence wait sits ahead of the present, where Vulkan presents
  first; and `SetDescriptorHeaps` is set two to five times a frame.
- **Vulkan: the present fence's waits are unbounded** (`frame_present()`,
  the reaper, `retired_destroy()`). Where a driver signals the fence only
  once the image has left the screen, a window that stops being latched
  parks the render thread and the teardown; `ACQUIRE_TIMEOUT_NS` and
  `vkGetFenceStatus()` would bound them. And the wait is booked into
  `late_cost`, which `frame_record()` keeps its own fence wait out of.
- **Vulkan: a second window derives the device's features again**, and
  three fault sites sit in the derivation, so a counted `no-dual-src@1` or
  `no-present-fence@1` gives the second window a feature the device was
  made without. Debug trees only; record the five on `VkHost`.
- **Vulkan: the surface format's fallback takes `formats[0]`** whatever its
  colour space, which with `VK_EXT_swapchain_colorspace` on may be an HDR
  pair; and a scene that chains one of the feature structs the library
  chains puts one `sType` in the chain twice (`fnl_vulkan.h` lists neither
  `VK_KHR_present_id2` nor `VK_GOOGLE_display_timing`).
- **TAAU's depth rejection is quantised by an 8-bit history** outside HDR
  (the depth is the history's alpha, on all three renderers), which rejects most
  of a reverse-Z scene.
- **Vulkan: one swapchain build asks the surface's capabilities three times**
  with surface maintenance on; and `resize_in_place()` allocates and frees the
  image command buffers each size.
- **Vulkan: a caller's image goes in VRAM on a device that does not keep
  it.** `image_upload()` asks for `DEVICE_LOCAL` whatever
  `phys_vram_unkept` says, which only the atlas reads (`text.c`): on NVK
  before Turing an `fnl_image_create()` texture is uploaded once and may
  garble after an idle, as the atlas did.
- **TAAU mixes a history from before a gap.** `app_taau_follows()` asks
  whether `App::presents` moved by one, and it does not move while nothing is
  presented: a moving scene minimized and brought back accumulates onto the
  image it had, where a gap should start the accumulation again.
- **The ranking: two faults.** The GPU box's *Recalibrate* drops the figures
  of every other display connected, and with `FNL_GPU_RANK` unset nothing
  measures them again (`check_missing()` returns), though the row says
  "the others when shown"; and `ranked_id()` sorts by the rate alone, without
  the list's test of which GPU owns the output, so a KMS start opens on the
  best rate and moves, and a second window stays there.
- **KMS: a cursor commit and the frame's flip refuse each other.** On the
  copy path each motion report that moves the pointer a pixel is a
  non-blocking atomic commit, up to 1 kHz of them, pending on the CRTC until
  the vblank, and the flip that meets it is `EBUSY` and its frame dropped. A
  move-only legacy ioctl leaves nothing pending, as on the display path;
  coalescing to one commit a read batch would leave fewer. The mover thread
  is no answer as it stands: `cursor_show()` hands it the display path's moves
  alone. Wants a `--hands` copy-path round on schenker, on each kernel driver,
  with `drm.debug`'s atomic messages: the 33 ms p99 recorded there (*The copy
  path's 33 ms hiccup*, below) may be this.
- **KMS: the copy path is one-way, and `kms.c` still remakes surfaces as if it
  were two-way** at a second window's close (DESIGN *A second window*: the
  survivor stays on the copy path): the two `app_surface_remake()` loops there
  do nothing for a window presenting by copy.
- **KMS: the rescan and the throttle.** On FreeBSD the rescan opens every
  rejected input node and probes every connector each two seconds, on the thread
  that reads input; and the returns in `kms_scan_show()` that skip the flip skip
  its throttle too.
- **KMS: the HDR peak an EDID names is read in units of 50 cd/m².**
  `edid_hdr_ok()` takes the desired content's peak as byte * 50, where
  CTA-861 codes it as 50 * 2^(byte / 32): a 400-nit panel (96) reads as 4800,
  in the infoframe and in the peak published. And an async flip the atomic
  commit refuses with `EINVAL` turns async off until the next mode set
  without the legacy async flip being tried, which a kernel may take.
- **A second lit output costs a KMS open about 200 ms** (343 to 368 ms warm
  against 126 to 150 with HDMI off), all of it in the open: `open_output()`
  reads every connector and `crtcs_save()` every lit CRTC. Which outputs a KMS
  window lights is a policy question (DESIGN *KMS: no window server*).
- **Wayland: a text input enabled for one window is taken by another with no
  leave** (`ti_apply()`), and the first window's preedit is never wiped; the
  captured pointer's hint is one request a socket read, not a frame.
- **X11: `_NET_SUPPORTING_WM_CHECK` is read on the root alone**, so a
  manager that died leaves the window acting managed, and it cannot be
  moved; keys let go under a manager's keyboard grab stay held (both
  focus events of the grab are filtered); under PointerRoot the window
  never hears it has the keyboard; the frame's position is taken as the
  root's under a manager that nests; and an over-limit clipboard property
  is not deleted.
- **Core: a size asked for beside `fnl_set_fullscreen(app, false)` or
  `fnl_set_maximized(app, false)` is dropped on Wayland and on X11 under a
  manager**, where the state flips only as the server answers and
  `app_request_size()` still reads the old one; it wants the size kept owed
  until the state is published. And `backend.h` says `fnl_init()` closes a host
  whose `host_open()` was refused with `FNL_ERR_NO_DISPLAY`: the step to the
  next backend does not, so Wayland, KMS, Win32 and Cocoa undo their own; for
  every other failure core does close it.
- **Core: the shape stream's int forms do not round as `overlay_rect()` does**,
  so at a fractional scale a wash's edge is blended across the pixel where the
  rectangle beside it ends, and a gradient's on a half pixel is one pixel off;
  an urgent frame that is no rebuild takes the whole late-latch hold
  (`pace_turn()`), where `app.h` calls such a frame never paced; a metrics panel
  that does not fit still samples; glyphs and shapes outside the window take a
  slot; and `fnl_overlay_stroke`, `_elbow`, `_box` and the gradient's angle take
  a NaN the circle clamps.
- **Core: the titlebar's labels are cut by bytes for columns**
  (`ctl_draw_combo()`), which cuts a non-ASCII output name short and may
  end it inside a character; a list longer than the window draws rows that
  cannot be reached; `CtlInfo::label` cuts a GPU row at 63 bytes, the
  figure a round reads; `FNL_GPU_RANK=calibrate` does not aim again at a
  display already measured; and `app_rank_tick()` and `ctl_draw()` take
  `App::lock` three and four times a turn with nothing owed.
- **Core: `FNL_MAX_FPS` and `FNL_LATE_LATCH_MS` are read with `strtod()`**,
  whose decimal point is the locale's, as the echo's `%.1f` is: a program
  that called `setlocale()` under a comma locale ignores `59.94` and
  prints lines the harness does not parse. `json.c` avoids it for this
  reason.
- **`FNL_EVENT_IMAGE_LOST` is dropped for good where the event ring is full**:
  `app_event_post()` neither diffs it nor owes it, as a clipboard's answer is
  owed.
- **X11: the present ordinals start again at 1 with each swapchain**, and
  `x11_present_event()` matches by number alone, so a late completion of the
  retired chain's first frame can be taken for the new one's: the sync value
  or the display hold goes a present early. Not seen; two comments there say
  opposite things about it.
- **KMS: the exit on the display path removes a framebuffer still shown.**
  `destroy_swapchain()` runs before `kms_window_close()`'s `crtcs_restore()`,
  and the scan-out is not taken first where `crtc_restorable()`; amdgpu
  answered that with a `remove_fb` WARNING before. The CRTCs restored ahead of
  the renderer, or a console round on black that shows the log clean.
- **FreeBSD: the process's memory reads as unknown.** `metrics.c` and
  `testbed/proc.c` read `/proc/self/statm`, which FreeBSD has not.
- **Vulkan: `scale_check()` does not ask whether the swapchain was scaled.**
  One made without the scaling chain, its extent not the surface's own -- a
  drag on X11 -- that comes back out of date gives `present_scale` up for the
  renderer's life, under a line about a swapchain larger than the window.
- **Vulkan: TAAU after a turn that drew nothing.** An acquire that returned no
  image still moves the frame slot on, and the next turn's other slot holds
  the image from two frames back, marked good, under one frame's motion
  vector. Direct3D 12 and Metal clear the other slot's flag as they resolve.
- **`--frame-times` and `fnl_frame_stats()`:** `fps_restart()` moves the line's
  clock and leaves its sums, so the first line after a covered or off-screen
  spell has the parked turns' `pace` in it; and the copy path's readback is
  added to `device_block`, so on a headless swapchain `fence` takes from
  `acquire` what is already in `present`.
- **The GPU list, small:** a hotplug rebuild that fails never lists again; an
  unmeasured direct entry sorts above a measured copied one, and the ranking's
  move then goes nowhere; a start with a renderer named does not narrow
  `ranked_id()` to it, which costs a move.
- **Small:** a KMS window's paste does not see another window's copy, where
  Wayland's does; `kms_atomic_enable()` leaves its mutex on failure;
  `fault.c`'s `arm_list()` reads nothing after a count (`device-lost@5x` is
  `@5`).
- **Comments that say the wrong thing**, each read against the code:
  `fenestal.h` over `FnlFrame` (MLAA at native size draws the scene offscreen;
  it is the filter that writes the window), and over `FNL_VSYNC` and
  `FNL_MAX_FPS` (`fnl_window_create()` reads them too), `fnl_renderer()` (a
  move changes it) and `fnl_input_latency_ms()`; `app.h` at the
  `pace_at`/`late_settle` block, `late_base`, the 1.9 MB, `VeilPhase`,
  `SCALE120_MIN` and `renderer_moving`; `backend.h`'s header and `host_open()`;
  `renderer.h`'s cover (33 MB each) and `gpu_memory`; `frame.c` at its head,
  at 398, 2370 and 2463; `rank.c`'s `check_missing()`; a paragraph twice in
  `drivers.c`; `controls.c`'s head; `mcp.c` 24, 412, 1074 and 1863;
  `taau.frag`'s reciprocal and its history copy; `kms_atomic.h`'s `kms_ptr()`;
  `kms_state.h` 171, 255 and 442; `kms.c` 1000, 3478 and 3872; `surface_kms.c`
  112 and 283; `x11_state.h` 172 and 339; `x11_clipboard.c`'s "the other"
  property; `keymap_xkb.c`'s and `keymap_rules.c`'s heads; `win32.c`'s
  `on_focus()`; `wl_dyn.h` and `.c` (`open()`);
  `vk_internal.h` 118, `swapchain.c`'s `timing_start()`, `overlay.c`'s head
  and `device.c`'s `attach_device()`; `metal/device.m` 64; `app.c` 2848, 3623
  and 3816; `CMakeLists.txt` 1204, 1600 and 1889; `build.sh` 402;
  `tools/abi/check.cmake` 24; `cmake/macos-arm64.cmake`; `fenestal.map` 20;
  `mkfont.c`'s `SCALES`; `stretch.c` and `.frag`; `testbed/overlay.c` 15;
  `x11.c` over `cursor_scaled()` (the hotspot); `shape_boxf()`'s "the int form
  rounds it"; and `fenestal.h` 24, which gives KMS to Linux alone.

### The testbed, its benchmark and the demos

- **The benchmark grows its series inside the measured interval.**
  `bench_series_add()` doubles from 1024 with `realloc()` in `on_record`
  and `on_overlay`, and the per-frame ones reach megabytes: where the
  block moves, a copy and its first-touch faults land in one measured
  frame, an outlier in the interval's maximum and the 0.1 % low a few
  times a run. Reserved before the measure, from the warm-up's rate. And
  `bench_json.c`'s `quoted()` copies bytes above 0x7f as they are, so a
  host name or a label that is not UTF-8 (Windows' ANSI ones), or one a
  `%.*s` cut inside a character, makes a record that is not UTF-8;
  `bench_panel.c` cuts a value from the left by bytes.
- **The demos' Direct3D 12 scenes pass 21 root constants** (84 bytes) for
  a block HLSL pads to 96 (`texture2`, `motion2`), where the testbed's is
  padded to 80 on purpose; whether the debug layer objects is not known.
- **The testbed:** the status line names a refused MLAA or TAAU as if it were
  in force; `scene_d3d12.c` never asks for feature level 12_2; and in
  `bench.c` a frame-loop error is `aborted`, so `run_once()`'s invalid reason
  never decides.

### The build and its tools

- **build.sh runs whichever copy of a tool the glob finds first.**
  `checker`, `packer` and `fetchtool` take the first of
  `build/*/release/<tool>`, then of `build/*/gc/<tool>`, never the tree just
  built, and `build/host/` is compiled once: an edit to `check-tables.c` or to
  mkdist's manifest, then `./build.sh linux gc`, runs the stale release binary
  and passes; a pin moved in `dxc.c` hands CMake the old compiler; and
  `./build.sh linux asan` on a clean checkout says no checker was built. The
  tree's own first, and none older than its source. And `have_msvc_x` and
  `have_freebsd_x` ask `--path`, which fetches: a bare sweep on a machine
  without the SDK or the sysroot downloads both with the output thrown
  away, where CLAUDE.md says it skips them with a line (`--status` asks).
- **A Windows host cannot fetch dxc, and is not told so.** `dxc.c` is a Linux
  host's tool and says a Windows build names its own by `FNL_DXC`; `build.sh`
  asks `fetchtool dxc` there all the same, which compiles `dxc.c` against a
  `fetchlib.c` that under `_WIN32` has `fetch_download` alone, and the link
  fails with nothing said about why. `FNL_DXC` required there and said in one
  line, or the Windows asset in `dxc.c`.
- **The fetchers:** `fetchlib.c`'s check that a member stays under the root
  asks `realpath()` of a path that does not exist yet, which fails, so a member
  under a link placed earlier is written outside (pinned inputs today); and
  `freebsd_sysroot.c` writes an empty file for a hard link whose target was not
  unpacked, and its `ready()` is five markers a fetch that died on the last two
  packages leaves standing.
- **The checkers and the packing:** `check-version-map.c`'s `llvm-readelf`
  fallback is never tried, since `popen()` succeeds with no `readelf`; three
  checkers' problem lists stop storing at their size and are then printed past
  it (512 in `check-tables.c` and `check-version-map.c`, 2048 in
  `check-abidump.c`); `macos_universal.c`'s argument and name lists are written
  with no test of their sizes (1024, and 64 more than the directory holds); and
  `.github/stage.sh` skips a library that is missing from a Linux, Windows or
  FreeBSD tree, where it fails for a program.
- **Tools: verifyfont does not ask whether the size's own face has the
  glyph**, so a code point the sans face lacks bakes as its `.notdef` with
  every check passing (none does today but U+FFFD, which is meant to); mkapidoc
  takes a function's name inside a string literal for a call.
- **A consumer's build builds the harness.** Below the top level only
  `fenestal_testbed`, `fenestal_dev`, `fenestal_mcp` and the snippets leave ALL:
  `round`, `pace`, `bench`, `status`, `power` and the rest of `tools/drive`, the
  source checks, the fetch tools and the probes are built by a consumer's
  `make`, and their target names are the consumer's to collide with.
- **A bare sweep stops, rather than skips, on a missing tool of a target it
  took for buildable**: `clang-21` or `llvm-objcopy` for FreeBSD, binutils' PE
  `ld` and `objcopy` beside llvm-mingw, and LLVM's `lld-link`, `llvm-lib`,
  `llvm-rc` and `llvm-mt` for win64-msvc, none of which `have_freebsd_x`,
  `have_ucrt` or `have_msvc_x` asks for.

## The MCP port and the harness in C

DESIGN *Driven from inside* is the record of the MCP server in the program,
`round`, `stress` and the instruments around them. What is owed was found by
the read of 2026-12-01 or by the rounds of that day, or is a check the rounds
do not make yet.

### The MCP port

- **A request's `id` that is no JSON value is echoed as it came** (`1x` passes
  `json_skip()`), so the answer is not JSON either; the `state` tool's
  description says the pointer is where the port last put it, and it is the
  pump's, a device's motion included; `fuzz_json.c`'s keys are not every member
  the port asks for, and neither `mods_parse()` nor the batch splitter is under
  a harness. On Windows, whether a non-blocking `connect()` to a socket file
  nobody listens on answers `WSAEWOULDBLOCK` is not settled: if it does,
  `path_live()` takes a stale file for a program, and a fixed `FNL_MCP=<path>`
  stays shut until the file is deleted. The check: kill a program started with
  one, and start it again.

### The rounds' checks and verdicts

- **The stress round's "not applicable" is a counted pass**
  (`check(name, true, reason)`), and six of them pass on a real failure:
  the keymap that would not take a spare key, the layout that would not
  load or be switched, the desk's layouts that could not be switched, the
  connector that could not be forced, the pointer that does not follow the hand,
  and the capture that came to nothing. Owed is a `na()` in `harness.c`,
  counted apart. And stress writes no ledger line of its own, so `status`
  shows the nested round's counts for an environment whose drags or
  clipboard failed, and nothing for one skipped or whose program did not start.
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
- **`rpc()` never compares the reply's id** (`mcp_client.c`, and
  `mcp_check.c`'s `rpc_call()`): after one timeout the late answer is the
  next call's, and each check after it is judged on the question before;
  and `mcp_client.c` throws away what follows the first newline of a
  chunk.
- **Verdicts that cannot be wrong:** `round.c`'s "F2 is the library's: the
  scene's clock runs" is `check(..., true, "")`, whatever F2 did; `soak.c` drops
  the program's exit status, so one that crashed with no sanitizer line after
  the warm-up is "held"; `signals.c` prints a run killed by another signal as
  status 0; `lifecycle.c` takes -1 from a `/proc` that is not there as within
  bounds; and `status.c`'s `jskip()` cannot step over a non-empty object.
- **The ledger's line:** `layer` is the harness's own environment's (`layer()`
  in `ledger.c`), so a checker round, whose layer the harness puts in the
  program's, is recorded as without it and `status` shows no `+validation`
  (every checker round of 2026-12-01); the strings are written unescaped, the
  directory made by an unquoted `mkdir -p`, and the line written after a read on
  an `a+` stream with no seek between (the Windows CRT refuses that).
- **A checker round on this desk runs without its drivers kept loaded.**
  `bare_checker_env()` is a bare machine's: `start_local()` preloads no
  lavapipe under asan and hands tsan `tsan.supp` without
  `tsan-lavapipe.supp`. And a Mac checker round with no Khronos loader built
  sends `FNL_VK_VALIDATION=0` and no `MTL_DEBUG_LAYER`, then fails the check
  for the layer where it should be skipped; nothing checks that Metal's layer
  came up, and its `failed assertion` lines match no report looked for.
- **`lifecycle.c` never pins MLAA.** The mode is `i % 4` and the pin `i & 1`,
  so FSAA and TAAU alone come pinned: the scaled MLAA image's build and
  teardown are not covered, and `FNL_FAULT=scene-mlaa` cannot fire under it.
- **A pace cell and a benchmark cell report a run that failed.** `pace_sweep.c`
  never looks at the program's exit status, and `bench_sweep.c` judges the
  record's own `status` alone: a checker cell whose program printed its drive
  count and then exited on a leak or a race is tabulated, written to the
  ledger, and the sweep exits 0. `alive_prog()` keeps the status in `Prog`, and
  `env_end()` hands it to stress; owed are the sweeps reading it, and for a
  machine an `exit $?` on the remote log, where `env_end()` has none.
  A program that did not come up is a skip in both, and exit 0: neither asks
  `env_start_failed()`, and `failed_after_start()` knows none of `env.c`'s
  reasons. `bench_sweep.c` writes a run with no record as skipped too.

### Machines, agents and the portal

- **The harness on a bare machine:** `bare_busy()` (`env.c`) reads the fifth
  word of `who`'s line as the idle time, which with a three-word date is the
  login's, does not skip its own weston login and takes a line it cannot
  read as idle; `guard()` sends keys through uinput with no test that the
  program has the keyboard or is alive, and on KMS a dead testbed's keys
  go to the VT, a root shell on schenker; the log's refresh truncates the
  file round is reading, once a second, over a new ssh connection each
  time; and the scanout's picture is written by root to a name the account
  cannot remove.
- **The harness's agents:** one timeout in `agent_say()` leaves the
  late answer queued, as in `rpc()`, and every question after it reads the one
  before's; `agent_run()`'s relay, a round's, exits 0 whatever the program did,
  so a Windows program's exit code is not seen (`agent_run_all()`'s reads it),
  and `env_end()` asks no Windows program to end, though `agent_close_window()`
  is there for it; `LetGo()` in `windows_agent.ps1` releases no mouse button;
  the Windows agent is sent the kill of the testbed before the question whether
  somebody is at the machine; and `g_timeout_s = 15`, set in `stress.c` for a
  laptop's bridge, triples what goes through `patience()` in every environment's
  round, this desk's with them.
- **The harness's ssh has no bound, no `-n` and no shared connection**
  (`ssh_capture()` in `bare.c`, `remote_gone()`, `remote_log()`): it wants
  a 60 s timeout, a closed stdin and a control master. A
  remote command that hangs hangs the harness; ssh reads the harness's own
  stdin; and every poll of `bare_up()` and `bare_weston()` is a connection.
  ssh's own 255 reads as "the program is gone", with the local log
  truncated by then. `shq()` cuts at its caller's buffer, 8 KiB in
  `ssh_capture()`, and `str_addf()` at 1 KiB, with nothing said, and `dest` and
  the account's name go unquoted into shells.
- **`dict_find()` in `dbus.c` cannot step over an array value**
  (`sig[8]` against `a(ua{sv})`, and no `'a'` case in
  `dcur_skip_value()`): if ScreenCast's `streams` is written ahead of
  `restore_token`, the token is never found and never saved. The order
  this desktop's portal writes them in is not known.
- **As root on a bare machine:** FreeBSD's Xorg pidfile is killed by
  number, and the file outlives a reboot (`pkill -L -F`, or the `pkill -x`
  beside it alone; sway's is checked to be a daemon(8) first); a debug file
  is moved across filesystems into `/usr/lib/debug`, and one cut off is taken
  for present from then on; and `bare_setup()` has no FreeBSD branch though
  that system's status says to run it.
- **The portal tool, and `x11q.c`:** the token is written with the umask's mode
  and not 0600 and exclusively, and no option forgets it;
  `--record` is a second copy of `screencast.c`'s, started by `system()` whose
  result says nothing and stopped by a `pkill -f` on a pattern another
  recording matches; `x11q.c` reads a `WM_CLASS` with no NUL past its copy and
  interns an atom per property read.
- **A round on another machine is pinned to no monitor.** `env.c` reads
  `FNL_DRIVE_OUTPUT`, this desktop's, alone; `FNL_DRIVE_BARE_OUTPUT` is read by
  `pace_sweep.c`'s ledger line and moves no window.
- **A bare machine's program is not handed this desk's environment.** It
  has its host line's words alone (`bare_line_env()`), and a sweep's: owed are
  `VK_*`, `MESA_*`, `LP_*` and `FNL_GPU`, so that a layer, a driver's option or
  a device is one run's to name. What a laptop's and a Mac's program is handed
  is `forwarded()`'s in `env.c`, which has no `MESA_*` or `LP_*`.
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

- **`bench` keeps each run twice.** `benchc.c` starts the testbed with no
  `--bench-out`, so the testbed's own copy lands in the state directory's
  `bench/` beside the one benchc writes, and `bench_report` reads the run as n
  = 2 with a deviation of nothing; its kept file is named by the second, so
  `--bench-repeats` overwrites all but the last; it writes no ledger line
  and checks no record, which `bench_sweep.c` does. `bench_sweep.c` hands this
  desk's output path to every machine, where a bare one grows a stray tree and
  the Mac cannot write; and a program's words are cut with nothing said, on this
  desk to sixteen of 255 bytes (`env.c`'s `split_words()`), the sweep's own four
  among them, and on a Windows machine to 897 bytes in all (`agent_run()`),
  where a sweep's environment words are cut at 63.
- **`pacers.c` reads the library's display-window rate**, which `pace.c`
  says is not the rate of a window resting between sizes, where its
  header says what it presented a second (the `process` tool's frames over
  the span); `--settle` is slept but not passed; and every cell waits ten
  idle seconds for a program it then kills. `pace_sweep.c` sends its
  seconds as `%.0f`, so 0.5 is 0 and refused; its ledger lines have the
  driver and the device only where a cell was measured, so a skipped
  `:nouveau` column is the bare environment's; and it reads
  `FNL_DRIVE_NATIVE_OUTPUT`, a name nothing else has.
- **`bench_report.c` stops at 4096 records and 1024 series with nothing
  said**, the newest dropped first (965 are kept after five weeks), holds
  1.5 GB of rows for `--csv`, labels a tail's marks by position so an
  unknown minimum shifts every name, and insertion-sorts every frame of
  every chart.
- **The probes:** `wsidrag.c`'s resizer polls the connection the main
  thread disconnects and remakes for its escape, a crash exactly where the
  NVIDIA report's question is asked; `heldpresent.c` counts a frame the
  feedback called presented as missed when its fence was not seen to
  signal, which may be the case it exists for; `wsisw.c` counts segments
  with no round trip after the destroy; `nvkatlas.c` copies its target in
  the pass's own command buffer with no dependency for the read;
  `native_nap.c` splits its logs into 1024 lines, which a drawing testbed
  passes in eight and a half minutes of a ten-minute hold;
  `bare_checks.c` does not run a line of more than eight words and does
  not say so; and `options_wayland.sh` exports no `LSAN_OPTIONS`.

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
