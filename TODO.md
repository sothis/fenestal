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
- **pelf, its runtime on FreeBSD** (an extended attribute ZFS refuses,
  `nodev`, `fusermount3`, a missing tool's message, and the shared `/tmp`
  pool): `docs/pelf-freebsd.md`; `PELF_FIXES` in `tools/linuxpack.c` comes
  out once a release has them. Linux's runtime has the same shared-pool
  weakness upstream, and AppImage's `--appimage-extract-and-run` its own;
  the repository being public, both may want telling before a push.

## Defects found by reading

A defect a read finds goes here, checked against the code. None is open:
the 1.2.0 reviews' (2026-12-16) are fixed, and what each fix is owed
follows.

Fixed by reading on 2027-01-02 and built in every tree with `./build.sh all`
on 2027-01-02 (its in-build fuzz replays, the new `fuzz_edid` among them, and
the other checks passing), but no round has driven it, each owed a check:
the security review's changes as a whole; KMS's display probes moved to a
thread of its own, the mode and frame limits, and the uevent sender check (a
monitor plugged and unplugged, away and back, and a slow display's probe not
stalling input); the clipboard's bounds and threads on X11, Wayland, Win32
and Cocoa (a paste that stops or exceeds a minute, a promised paste on
Windows, the Mac's shorter wait); the title, app-id, clipboard and
device-name mending; the Windows Direct3D 12 and DXGI loads from System32,
the MCP socket ACL and peer-token check, the raw-input and pump bounds; the
cache files' ownership and directory checks and the pipeline header check;
PipeWire and `env_get()` in a privileged process; the harness's `AF_UNIX`
agent link and `--setup` access list, and the bridge's owner check. And the
2026-12-16 review's items, which stand below.

Fixed by reading on 2026-12-16 and not yet run, each owed a check: Core
Audio's listeners handed a serial (a device unplugged as a stream closes,
on the Mac); WASAPI's named device held exclusively by another program
(the default plays, said once) and its clock across a move of the default
(`fnl_audio_frames()` against the wall clock, on a laptop); PipeWire
connected again after `systemctl --user restart pipewire` (DESIGN's fault
row, `audio-pipewire-lost`); a pad's going told to every window told it
came (two testbeds' windows of one program, focus moved between them, on a
bare machine with `uinput-hands`' pad); X11's first window activated with
the launcher's `DESKTOP_STARTUP_ID` time (a launch from KDE's menu on
schenker, whose KWin keeps focus-stealing prevention); X11's contacts all
cancelled where more than eight devices go at once; KMS's touchscreen that
reports relative motion too (no such device in the lab); TAAU's history
voided at a mode change (the testbed's antialiasing switched with the
scene still, watched for a ghost); Wayland's pen tip released where its
down started a move (`pen_handed_over()`; no pen in the lab), and the
window's other contacts cancelled where a touch started one (no
touchscreen); Core Audio's period asked of the device a stream moves to (a
named device unplugged from a stream that asked for a period, on the Mac);
and the Vulkan overlay's and text's instances in cached memory where the
device has it, which the overlay's hash and replay read back (a `--bench`
round with incremental present, and one by the KMS copy path, on
schenker's GTX 1050 Ti under NVK, before and after). And the release
review's: Win32's wake through the host's own window (`fnl_post_main()`
from a worker after the first of two windows closed, on a laptop), a
ninth pad taken once a slot frees (nine uinput pads on a bare machine;
`uinput-hands` makes one), and WASAPI's clock across a device pulled out
(the wall clock again). And this round's: a titlebar drag's press released
when the window server takes the move (the echo's release after a drag on
Wayland and X11 here, and on KWin); PipeWire's wait growing for a stream
that fails soon after it stands (a target refused at the link); and
Win32's wake posted afresh when its window closes.

Fixed by reading on 2026-12-24, built in every tree and not run, each owed a
check beside a round of every environment: Win32's requests to a minimized
window (`iconic_settle()`: fullscreen, a size and an output asked by the MCP
port with the window down, then restored), its drag begun with no button
held, a snapped window left fullscreen, and `WM_ENDSESSION`, which answers
with a close and does not hold the session's end for the program's teardown;
Cocoa's size and output asked for during the way out of fullscreen, and a
zoomed window dragged; X11's keymap by `XkbGetMap` under `us,de` and three
layouts, and a key pressed as the focus arrives; X11 with no manager, its
monitor's mode changed under a fullscreen window; KMS's owed frame where a
flip is refused as the window comes to rest (`scan_owe()`), and an output
back with other modes; TAAU with the vector set in `on_record`
(`app_scene_motion()`, on each renderer); supersampling past the device's
largest image; more than 64 images on Vulkan and Direct3D 12; Core Audio's
period on a new default device; a capture (`fnl_audio_capture_start()`)
across a device unplugged; and `uinput-hands`' pad with X and Y by letter.

Fixed by reading on 2026-12-25, in a review of the whole tree, built in every
tree of `./build.sh all` on 2026-12-26 and not run, each owed a check beside
a round of every environment (`CHANGELOG.md` *Unreleased* has what a caller
sees):

- **CI's publish step** for a tag run again over the draft it had left
  (`--draft=false`), which a release alone reaches; and a push's run that a
  registry refused an image, tried again by itself at the next one
  (`.github/scripts/runner-shortage.sh`, which judges the refusals of
  2026-12-26 as it should).
- **Overlay**: round boxes, text ink and a clip off the window, looked at on
  each renderer and on KMS's copy path.
- **Vulkan**: `FNL_FAULT=device-lost@60,vk-before-scene@3` with two windows,
  and `renderer-move-refused@1,vk-before-scene@2` with a move asked for, then
  F10; a device lost after one of two windows was closed; 1025 pictures, one
  swapped at rest; the border dragged on NVIDIA's X11 driver.
- **Direct3D 12**: `FNL_FAULT=d3d12-removed@300` with two windows, and vsync
  toggled during a resize sweep.
- **Metal**: `FNL_FAULT=metal-cb-failed@200` in a `gc` tree and the window
  left at rest: one frame more and then none.
- **Pacing**: a Wayland window moved from a fast to a slow output and back
  with `--frame-times` (the hold learnt again, no deadline missed); under
  `fnl_set_scene_budget_ms()` (`examples/scene_vulkan.c`'s B), a border dragged
  (no bars) and *Recalibrate* clicked (the scene native until it ends);
  1280x720 pinned in 1366x768 (no black line);
  *Recalibrate* ended early by a second window, then that closed.
- **Supersampling**: the resolve's cost and picture at 150, 200 and 400 % on
  each renderer, its bilinear pairs being a model's (DESIGN *Supersampling*);
  its route straight into the window (`scene_ss_direct()`), with and without
  FSAA, against a build where that answers false, no pixel to differ, and the
  time it saves; a pixel scene under 150 %, its edges and `fnl_pixels_at()`.
- **A part of a picture** (`fnl_overlay_image_part()`): `examples/image.c` on
  Direct3D 12 and on Metal, its four quarters upright and tinted beside the
  whole; the cover of a move between GPUs on Direct3D 12, which is drawn by the
  same shaders; and on a scRGB swapchain a white tint at SDR white.
- **The pixel scene on an X server 16 or 30 bits deep** (`vk_copy_order()`):
  `examples/pixels.c` and the testbed's copied scene under lavapipe on Xvnc or
  Xephyr at each depth, drawn and not black.
- **A screenshot** (DESIGN *A screenshot*): the testbed's `--screenshot=FILE`
  on Direct3D 12, on Metal and on KMS's copy path, each against the port's
  `capture` of the same frozen scene; on an HDR output of each renderer; and
  a move to another GPU between the request and its event, and on KMS a
  switch of vsync there, the window at rest.
- **More of the program's own characters than the atlas has room for**
  (`glyph_atlas_end()`, tried in a model alone): pages of some 700 different
  ones at 200 %, scrolled past the 2,200 it holds, with none on the last line
  left as U+FFFD; and one frame that asks for more than 16,384, most of them
  outside the window, which draws and then rests.
- **Text entry on all five backends**: a key held down across
  `fnl_set_text_input()`, and the field opened by the key that is pressed (the
  testbed's), neither typing nor repeating into it, on Windows by `WM_CHAR`
  too; a composition past 255 bytes arriving whole. Caps Lock on a German
  keyboard's letters, digits and sharp s, and an accent with a space and twice,
  by the round's typing sections (`known_layout()`, X11's spare key) on X11,
  Wayland and KMS, on Wayland once more under `FNL_NO_INPUT_METHOD=1`.
- **The examples and demos**: each still example drawing no frame at rest
  (`FNL_ECHO_EVENTS=1` and the CPU read), and a scene pipeline refused closing
  the window with its reason; `display_modes`' O key on a Mac with two monitors
  of one model, which the lab does not have.
- **TAAU at rest**: F2 pressed with the star or the cube turning, the resting
  frame's edges against a picture of the same pose with no history.
- **The port**: `mcp-check`, and by hand `record` for over 30 s with a second
  client waiting, `capture {"time":2}` right after a GPU asked for, `record`
  to a FIFO nobody reads, to a socket's path, and on Windows to a named pipe.
- **Windows**: a maximize asked of a minimized window; fullscreen left after
  its monitor is unplugged, and after F11 on a window maximized on another
  monitor than its restored rectangle's; Win+Space, then a binding; a key let
  go during a titlebar drag; the wheel over the drag strip; the taskbar's
  close under `confirm_close`; the window opened at a place on a monitor of
  another density; a close while a border is dragged (`win32_thread_join()`).
- **macOS**, with `FNL_ECHO_EVENTS=1`: a capture, then the agent's `nudge 10
  0` (10.0, not 20.0); one slow click of a real wheel; Ctrl+Tab; the Dock's
  Quit with nothing moving; Command-Tab away from a capture and a click back;
  `fnl_set_fullscreen(false)` with `fnl_minimize()` after it.
- **X11, Wayland, KMS**: `x11-vulkan`, `x11-vulkan-bare`, `wayland-vulkan`,
  `wayland-vulkan-bare` and `kms-vulkan-bare`, the last also with
  `FNL_FAULT=kms-no-lease` and vsync toggled; a night light on another
  terminal, by eye. HDR switched in a monitor's own menu, its modes staying,
  under a window that asks for HDR (`output_hdr_look()`): by hand on an HDR
  monitor, or on a bare machine by the connector's `edid_override` in debugfs,
  given the monitor's EDID with an HDR block, without it, and with its whole
  extension left out, which is followed 5 s later, and a hotplug after each.
- **Audio and pads**: `uinput-hands`' pad on Linux and FreeBSD; the mixer's
  changes by `fnl_audio_capture_start()`'s WAV (a filter on and off, a
  two-channel sound turned positional, a bus change, a timed play with an
  offset); WASAPI with every device pulled out for some seconds; a voice's
  handle not heard until its own play is taken.
- **The harness**, whose checks were mended by reading: a round over every
  environment, where those of a click capturing the pointer, relative motion,
  a refresh's output event, the port's four in `mcp-check` and the input
  method's section give their first real answer; the keyboard layout put back
  on the Mac and the laptops after a round that is interrupted; `round --down`;
  a helper left by a round that died, replaced; a sweep copying a tree once a
  variant; `options_wayland.sh`; `portal --probe`; `lifecycle` on FreeBSD,
  whose counts were not read there; `pace-sweep` on a bare machine; `soak`,
  `signals` and `status`; and a benchmark's record and panel, its thread count
  read while the run's threads are there.

Fixed by reading on 2026-12-31, in a review of the six pull requests that switch
HDR while the program runs, light it by the output, let a program draw over the
finished scene, say why a window is not on screen, call no titlebar doubled in
fullscreen and leave the development tools out of a build, and built in no tree
here: `./build.sh all` first, no `analyzer` tree having finished over them, then
each of these, an HDR panel being what the lab has not:

- **A PQ swapchain refused**, on this desk's Wayland where the surface lists
  the pair: `FNL_FAULT=vk-pq-refused`, `vk-pq-refused@2` and
  `no-hdr-metadata` (DESIGN's fault rows) with `--colour=pq` in a `gc` tree
  under the validation layer.
- **One Vulkan window of two made again** (`VkHost::lost_remade`): the same,
  F10's window open, `vk-pq-refused@1` armed by the port's `fault` and one
  border dragged: the other says `the device is made again with another
  window's surface`, no error, and stands still 0.2 s less than it did.
- **`examples/hdr.c`** at 100 and 150 %: its ramp and its line inside the
  content, clear of the titlebar, and H switching.
- **KMS**, by the connector's `edid_override` as above, the HDR block's
  darkest or the base block's primaries changed and nothing else: one
  `FNL_EVENT_OUTPUT_HDR` and no mode set (`publish_light()`).
- **Windows**: the desktop's resolution changed with the window at rest: a
  frame, and then none.
- **The Mac**: `--colour=pq` on Vulkan where MoltenVK lists the pair, which
  is given `vkSetHdrMetadataEXT`.
- **The program's own drawing over the scene**
  (`FnlCallbacks::on_record_window`, DESIGN of that name): the testbed's
  `--interface=window` with a scene pinned at half the size and each
  antialiasing mode, on Direct3D 12 under Windows with its debug layer and on
  Metal; and on KMS's copy path, on a GPU and on lavapipe, where the scene is
  copied in and nothing of it kept.
- **A window run again** (`window_start()`, `App::run_gen`), which no program
  in the tree does: `fnl_stop()` and then `fnl_start()` with other callbacks,
  the scene's clock stopped. The second run's own first frame at once, in a
  `gc` tree under the validation layer; and on KMS's copy path under lavapipe,
  an `on_record_window` in the first run alone, nothing of its drawing left.
- **Why the window is not on screen** (`fnl_hidden_reason()`, DESIGN *Frame
  pacing and the off-screen skip*, whose table is what each should say):
  the pull request had it right under KWin, on a bare Xvfb and under Wine, by
  a program of its own. The rounds ask the port for it (`hidden_reason`) and
  have not run since: `stress` for `minimized` on this desk's X11, the Windows
  laptops and the Mac, `round` for `none` everywhere and for `covered`, forced,
  in a Debug tree. Owed by hand, with `snippet-events`, which prints every
  change: this desk's X11 with the desktop shown, and its Wayland; on Direct3D
  12 the session locked, for whether DXGI says occluded at all; the Mac
  covered, on another Space, locked and hidden by Command-H; and KMS with its
  one connector forced off.
- **The line about a doubled titlebar** (DESIGN *Decorations*), which the pull
  request had right under a nested KWin, the imposed answer made by a proxy:
  a `round` on schenker's KDE, whose log is without it after fullscreen; the
  line there when *No Titlebar and Frame* is chosen from KWin's window menu;
  and `wayland-vulkan-bare` on fpbox, whose sway answers server-side until
  its rule floats the window: one line, at the opening.
- **A library without its development tools** (`-DFNL_DEV_TOOLS=OFF`, DESIGN
  *Building*), which the pull request built with gcc, clang and clang-cl and
  ran on X11: the option given to the other trees, `analyzer`, `tsan`, both
  mingw compilers', ARM, FreeBSD and macOS; the testbed of one run on Windows
  with `FNL_MCP=1` and `FNL_HIDE_DECOR=1` set, which has a titlebar and no
  port; `snippet-mcp_tools --mcp=1`, whose log says why it has none; and a
  plain `./build.sh` of the same tree after it, which has the tools again.

## Checks that can be run here and have not been

Each is code built in every tree whose behaviour has not been seen. The
checks `round` and `stress` make ran on every machine on 2026-12-02, and at
1.2.0's last commits on aspire's three bare environments, schenker's
Windows (both GPUs, both renderers) and macOS (both renderers) and this
desk's GNOME, Wayland and X11, on 2026-12-16 (the ledger,
`tools/drive/status.c`); none of these is among them.

### This desk

- **The display path's lease on KMS** (DESIGN *Going back to the display
  path, the display is kept on a lease*), written 2026-12-06 and run on
  black's console in a release tree alone, vsync switched by the MCP port:
  the `kms-no-lease` fault site in a `gc` tree, switched off and on; a
  `tsan` round over the switches, for the thread that asks the parked
  display's formats; and a display parked across an output picked from the
  titlebar's list, a mode picked there, a second window opening, a VT switch
  and a move to llvmpipe, each taken back or let go as
  `kms_lease_shows()` says.
- **Going to vsync off on KMS misses a refresh at about one switch in ten**
  (DESIGN *Going back to the display path, the display is kept on a lease*;
  6 and 8 in 80 on black, 2026-12-06, both monitors): the copy path's first
  frame, set by a commit that waits for its vblank
  (`BackendState::set_quiet`), lands a vblank after the display path's last.
  A trace of one with the vblanks' stamps says whether the frame is drawn
  late or the set is.
- **The mode fit on KMS** (DESIGN *A mode the panel shows otherwise than it
  is drawn*), written 2026-12-06; its refused squeeze ran on fpbox's Sandy
  Bridge on 2026-12-16 (DESIGN), the rest never: `round --modes all` on
  black's console, both outputs; a 4:3 and a 5:4 mode on the iiyama drawn
  squeezed (`pixel_aspect` 1, a circle round on the panel), the Samsung's
  TV timings at a computer's timing and whole on its panel, the console
  back on the output left, and a refresh-only change posting
  `FNL_EVENT_OUTPUT`; the three fault sites (`kms-console-back`,
  `kms-fit-refused`, `kms-pc-timing-refused`) in a `gc` tree. And with a
  window on each output (`--every-output`, the round's two-window program):
  each one's modes while the other draws on, how many refreshes the other
  drops at a set now that it waits on no lock, both at once, and a window
  hidden by `F10` or its close button leaving the console on its output.
- **The Linux packages** (DESIGN *Linux packages*, which has what ran on
  2026-12-03): the x86-64 AppImage and AppBundle on KMS on amdgpu (this
  desk booted into `fenestal-console`); the testbed's Flatpak, its text
  entry, input method and clipboard inside the sandbox.
- **Vulkan under the validation layer**: a second window's features with
  `FNL_FAULT=no-dual-src@1` and `no-present-fence@1` counted (the device's,
  not derived again); a scene whose `feature_chain` carries present id,
  wait, id 2, timing or swapchain maintenance 1 (no `sType` twice); one
  surface query a swapchain build; the present fence's waits bounded by a
  second, and a retired chain kept while its fence is pending. A failed
  present's fence waited and kept (DESIGN *Per-image instance buffers*)
  ran clean in a gc round on aspire's GTX 960M under X11
  (2026-12-16, eight fullscreen switches); owed: its fault row,
  `vk-present-fence-unsignalled`, on the same.
- **TAAU**: across an acquire that returns nothing the history starts again
  (`frame_skip()`); an X11 resize drag with a swapchain made without the
  scaling chain leaves `present_scale` alone (`scale_check()`); its depth
  history, in a half-float image of its own, keeps a reverse-Z scene's.
- **TAAU's resolve as it now is** (DESIGN *Antialiasing*: the sample taken
  as drawn, the history read by a cubic and clipped to a variance box, and at
  an outline held near the read at the centre): its cost against a direct
  frame at native size and pinned at a half and a quarter, the depth
  rejection's table on `demos/motion` again, and the star's edge steps
  against FSAA and MLAA -- every figure in that section was the earlier
  resolve's, or a model's. `demos/motion` under `FNL_FRAME_TIME=1` with F2 and
  F3, cube and camera held while the jitter runs: its outline blinked and
  should shiver at most. The testbed writes no depth and shows none of it.
  Its translations drawn on Direct3D 12 and Metal, which read the scene by
  `texelFetch` now (`Load`, `read()`).
- **Antialiasing refused at a size**, the two not run with TAAU's and the
  whole target's (DESIGN *Antialiasing*): MLAA's own image, which wants a
  pinned scene (`scene-mlaa` under the testbed's `--bench-run
  --bench-antialias=mlaa --bench-scene-scale=2`), and FSAA's pair
  (`scene-ms`) -- each reading none and coming back at a size that fits.
- **Core**: a size asked beside leaving fullscreen or maximized, the state
  left more than a second later -- no size then (the prompt leave was run,
  DESIGN *Two dispatch tables, not one*); a wash beside an
  opaque rectangle and a gradient at 125 % and 150 %; text and shapes past
  the window's edge take no slot; an urgent frame not held by the late latch
  (`pace` with `--late-latch`); a metrics panel too large for the window
  samples nothing; a NaN in an overlay call.
- **The main thread's own loop** (DESIGN *The main thread's own loop*),
  written 2026-12-16 and run once, on elitebook's X11 in a release tree
  (the forty ticks read one a turn, Space taking the pipe out of the epoll
  set and back with the queued ticks drained, the hangup taking the watch
  away, by strace; the overlay not looked at): `snippet-watch` on Wayland
  and KMS, the Win32 laptops and the Mac -- its ticks counted, Space pausing
  and resuming them, the worker's last post joining it, and a close before
  the end; FreeBSD's `poll()` set on fpbox; a
  `tsan` round over `fnl_post_main()` from the render thread; a hung-up
  descriptor reported each turn until it is taken away; and on Windows a
  64th handle refused and a handle closed under its watch reported as a
  hangup.
- **A Wayland window asking for the keyboard** (`activation_request()`):
  launched from GNOME's menu here and KDE's on schenker, the window takes
  the keys -- the launcher's `XDG_ACTIVATION_TOKEN` spent on the first
  window -- and a second window opened by a key or a click in the first
  takes them from it, by a token that names the first. On KDE once more with
  focus stealing prevention at High, where a new window has them by its token
  alone. Sent after the first configure, before the first frame's buffer maps
  the surface, which mutter 46 passes over: whether that release is worth
  asking again after the first present.
- **The GPU ranking**: a direct entry with no figure -- the measured entries
  come first and the window goes to one; the GPU box's *Recalibrate* with
  both monitors, `FNL_GPU_RANK` unset, then the window on the second;
  `=calibrate` moving to a display already measured goes to its first entry.
- **A second window after a GPU move whose way back `device_recover()`
  took** (one after a move that landed, RADV to llvmpipe and back, opened
  each time on 2026-12-01).
- **X11**: the scaled cursor at 150 % and 200 %, its bitmaps in the server's
  own format and its hotspot the glyph's origin, the default cut as the
  pointer first enters and not at the open; a run of `_NET_WM_STATE`
  notifies read once; Alt+Tab begun and cancelled with a key held.
- **Wayland**: an input method's preedit in two windows; the opening size of a
  program that gives none at 100, 150 and 200 % -- a content of 1280x720
  pixels, or 700 points across where that is more (Win32's is measured,
  DESIGN *The presentable area and the grab ring*); the same under KWin on
  schenker and weston on a bare machine.
- **The benchmark's series reserved in the warm-up**: no `realloc()` in the
  measured interval at 60 and at 240 frames a second.
- **A recording**: `portal --record 5 x.mkv`. GNOME 50's portal answers
  SelectSources `Unavailable cursor mode 2`, and `screencast.c` asks again
  for no cursor; no recording made that way is on record. The screencast
  grant (`screencast-token.json`) is not held, so it asks for consent, and
  restoring it is the user's.

### The bare machines

- **The KMS copy path written through an image, on the GPUs not yet run**
  (DESIGN *Writing the scanout through an image*): run on aspire's Intel,
  in a gc round under the validation layer too, and on its GTX 960M
  (another card's buffer, taken; 2026-12-16), whose panel is owed a look
  for stray pixels. Owed a KMS round with vsync off on schenker's HD 630,
  its GTX 1050 Ti on NVIDIA 580 and nouveau, the Pi's V3D (which asks 256
  bytes past a buffer to import it) and the elitebook's RADV, each saying
  whether its device took the image (no `will not take the scanout buffer
  as an image` line) and the scanout watched for stray pixels -- a
  `kms_grab` is the CPU's view and cannot show them.
- **Touch on schenker; pen and real pads never run** (DESIGN *Touch
  and pen*, *Gamepads and joysticks*): no machine here has a touchscreen,
  a tablet or, as far as is known, a pad. The round's touch section
  (`section_touch()`, through `uinput-hands`' touchscreen) passes at
  `e78360c8` on pi4, fpbox and the elitebook -- Xorg, sway and KMS whole,
  weston but for its palm, a bare frame the backend now reads as the cancel
  (DESIGN *Wayland*, *A touch is the pointer*; passed on aspire's weston,
  `FNL_FAULT=wl-touch-cancel-dropped` on sway owed); the elitebook's KMS did
  not start (below). aspire passes the same on all three in the 1.2.0 release's
  review (2026-12-16), its pad section too; schenker is owed the round.
  Whether weston and sway take a touch's serial for `xdg_toplevel.move` is
  still unmeasured: neither says where the window is. Then
  `mcp_check.c`'s `touch` and `pad` cases, written and not run (the
  testbed with `--pads`, the window focused for the pad's events), and
  the testbed's `--pads` with a real pad -- Q8 of the plan.
  `uinput-hands`' gamepad (`section_pad()` in `stress.c`) passes on
  aspire's three bare environments -- every mapped button, the hat and
  the triggers as buttons, the sticks, the rumble asked at south -- and is
  owed on fpbox, where it says whether FreeBSD's uinput takes `FF_RUMBLE`
  (the helper makes the pad without where it does not, and the section
  says so). The Windows laptops' touch and pen want
  `InjectSyntheticPointerInput` in the agent, and XInput a real pad; the
  Mac's pen a tablet.
- **The elitebook's KMS round finds the panel held**: it boots to KDE, and
  stopping the round's servers leaves kwin with eDP-1 ("in another
  program's hands"). A switch to a free VT first, as schenker's KDE wants.
- **The ARM packages on the Pi** through FUSE, and its Flatpak: pi4 has
  neither `fusermount3` nor flatpak, so the AppImage and the AppBundle ran
  there extracted alone; fuse3 and flatpak are packages for the Pi's image
  (the boot images' repository), then the Flatpak run under weston with
  Flathub's aarch64 runtime.
- **The FreeBSD AppBundles under X11 and sway** on fpbox, mounted and
  extracted: they have run on its KMS alone (DESIGN *FreeBSD AppBundles*).
- **A `pace_sweep.c` column for the x86-64-v3 and -v4 trees** on elitebook,
  whose Zen 4 has AVX2 and AVX-512, beside the baseline's: they have run
  there by hand (DESIGN *Building*), but not through the harness, which
  drives `linux-x86_64-v2` alone -- the level's programs staged in its
  place, or `bare-run` given the level's program. It is the question
  whether either is worth its archive.
- **KMS with two outputs** (this desk booted into `fenestal-console`, DP-1
  and HDMI-A-1): an open lit about 200 ms faster, each output's modes as
  before, a connector never probed included; a second window's close
  rebuilds no swapchain; a move asked of an output that is away survives
  another output's change (`outputs_rescan()` keeps `away_owed_app`) -- one
  output forced off, the window asked for it, the other changed, the first
  forced on, and the window must land there with the move in the log.
- **KMS elsewhere**: on fpbox, devd stopped under a live window
  (`service devd stop`), its one line and the deadline back, the rescan
  every two seconds probing no connector (a hotplug still seen within one
  rescan), opening no rejected input node again, and a busy or away output
  spinning no core; the CRTC list read once
  a card (`strace`); a start with a ranking measured on the copy path opens on
  the GPU that owns the output (`#copy` lines, schenker's eDP); a testbed
  killed mid-round sends no key (schenker's VT watched).
- **KMS against the window servers on Intel**: the hold until the frame
  before is shown paces `anv` as it does RADV (600 of 600 presents at 60,
  none missed, on schenker's HD 630 and aspire's HD 530 by `fenestal-dev
  pace`), and their NVIDIA GPUs now write the copy path's frames in place
  (DESIGN *The copy path's frames are written where they are shown*). Owed:
  `bench_sweep.c --hands` there, `kms-vulkan-bare` with vsync on and off
  against `x11-vulkan-bare` and `wayland-vulkan-bare`, three runs each, for
  the latency rows; and the direct copy on nouveau (`round --driver`), NVK
  importing i915's buffer, its scanout grabbed.
- **KMS vsync off on Intel's own GPU, a tiled scanout**: the copy path's
  newest frame is 6.7 ms from its latch to the screen on schenker's HD 630,
  where the display path with vsync on is 4.6 -- the difference its copy
  into the linear dumb buffer (DESIGN *Vsync off holds the newest frame*).
  An X-tiled buffer made by the GPU (`VK_EXT_image_drm_format_modifier`),
  exported, and added by the backend with its modifier (`ADDFB2`) would
  take the copy's place, flipped at the vblank as every copy-path flip is.
  Owed: the age it gives.
- **The rounds over KMS's third buffer, devd and the shorter exit**: the
  pace and open instruments ran clean on schenker's and aspire's two GPUs,
  fpbox and the Pi in the gc tree under the validation layer, and but for
  fpbox under asan and tsan (2026-12-04, `bare-run`); `kms-vulkan-bare` in each checker there, and
  its sizes, moves and pointer checks with the console given back first at
  close, has not been run.
- **NVK before Turing**: a caller's image after an idle (schenker's GTX
  1050 Ti on nouveau).
- **A bare Xorg**: a window manager killed and started again under a live
  window, and an open after one was killed reporting none (fpbox, a manager
  started by hand); the window's place under a manager that nests its
  frames; keys under PointerRoot with no manager, a key waiting for the
  focus; a resize drag with `FNL_X11_PRESENT_LOG=1`, a dropped completion of
  the retired chain logged and none taken for the new one's.
- **What the keys print on KMS** (DESIGN *What a key prints*): the testbed's
  `--key-labels` with `--layout=de,us` and a group key, whose press should
  write the other layout's line. `verifykeymap` holds the lookup; the backend's
  two calls have not run.
- **weston**: a presentation global, a seat and a cursor-shape manager each
  taken away and offered again (`--modules`, or a nested compositor).
- **The pixel scene** (DESIGN *The pixel scene*): no round has run one.
  `examples/pixels.c` on fpbox's lavapipe for the figures DESIGN borrows
  from hourglass, and on every renderer for the picture placed, filtered
  and damaged as the header has it -- with the `pixels-refused` and
  `no-transfer-pass` fault rows, each "not yet run".
- **The sound** (DESIGN *Audio*, *Audio voices*): no round opens a stream.
  `examples/audio.c` and `examples/voices.c` have played on PipeWire on
  the elitebook, WASAPI on schenker and Core Audio on its macOS, by hand
  with their defaults (2026-12-16). Owed: WASAPI's latency (a picture of
  the window there), a device named, followed as one is unplugged and as
  the default moves, the stream's gain (`fnl_audio_set_gain()`, on no
  service yet, by `examples/audio.c`'s Up and Down), the voices' keys,
  the `audio-service-quiet`, `audio-pipewire-lost` and
  `wasapi-no-short-period` fault rows, and the mixer's cost at 4096
  voices and at `mixed` 64 on the slowest machine.

### The Windows laptops

The Direct3D 12 debug layer is not installed on schenker (Windows' Graphics
Tools optional feature), so the checks that name it wait on that.

- **Direct3D 12 under the debug layer**: a snapshot (`--capture` through the
  port) after the present; the overlay's descriptor heaps set once a
  recording unless a caller's `on_record` set its own (PIX); TAAU's depth
  history's fourth descriptor and sampler in the root signature's tables.
- **The program's own characters on Direct3D 12** (`d3d_glyphs_upload()`),
  run under Wine alone, with stand-ins for the translated shaders:
  `examples/glyphs.c`, R pressed twice, on Windows, under the debug layer.
- **Win32 with a CJK input method**: nothing composed with text entry off; a
  commit longer than 255 UTF-16 units arriving whole; the candidate list
  beside the caret on a window not at the screen's origin.
- **What the keys print on Win32** (`key_labels_update()`, run under Wine
  alone): the testbed's `--key-labels` over U.S., German, French and
  Ukrainian switched by Win+Space, the keypad with Num Lock off, and an
  accent typed across a switch still composing with its letter.
- **Win32's held keys at focus** with each layout's codes kept, a layout
  switch while the window is away included.
- **The `win64-msvc` tree on a Windows with no Visual C++ redistributable**:
  its images import the UCRT and the system's DLLs alone, and it ran on
  schenker, whose redistributables were not looked at.
- **Whether Winsock answers `WSAEWOULDBLOCK`** to a connect on a busy
  program's socket: a second program on a live path refused it (DESIGN
  *Driven from inside*), by a connect that succeeded, not one left pending.
- **A Windows program's port dialled again**: `agent_run()` waits until the
  program's socket is there, and `agent_start()` dials the bridge again for up
  to a minute where one fails all the same. The first dial has answered every
  time since, so the second has not been seen.

### The Mac

- **Cocoa**: the Return that commits a composition is no key to the caller
  (`FNL_ECHO_EVENTS=1`, a Japanese input method); no `motion` after a leave
  of the key window; one scale publish a backing change; a logout and a
  restart with the testbed open, and Cmd+Q and the Dock's Quit closing the
  window as before.
- **What the keys print on Cocoa** (`key_labels_update()`, by reading and
  not yet run): the testbed's `--key-labels` on U.S., German, French and
  Ukrainian, switched from the menu; an ISO board's key left of 1; a Japanese
  input method, whose labels should be the layout's under it.
- **TAAU's depth history** in Metal's second colour attachment.
- **The program's own characters** (`mt_glyphs_upload()`), written without a
  Mac at hand, compiled against stand-ins for its frameworks and never run:
  `examples/glyphs.c`, R pressed twice, on an Apple and an Intel GPU, under
  Metal's validation.

### The harness

- **ssh**: a machine powered off mid-round, each command failing within
  60 s and `env_alive()` not calling the program gone; a rebooted machine's
  master replaced within 30 s; `bare-checks` on the Pi keeping its
  30-minute replay; `round --ssh`'s fault section reading the log through its
  refresh with no empty read.
- **The agents**: a question given up on, then another, taking its own
  answer.
- **The fullscreen check beside XWayland's list** (`section_fullscreen()`,
  DESIGN *Scale*): written 2026-12-16 after the desk's Wayland round failed
  it at 125 %, its window right, and not yet run; the next desk round at
  that scale, and one at 100 %.
- **The library's round not reaching a bare machine's port**: `round: the
  command did not answer initialize` in a gc round on aspire's X11 and KMS,
  and `the round could not run` in a release one on its X11 (2026-12-16),
  each passing when run again. The program's log said the stress round's
  client had gone, but it is fetched as the round starts, so whether the
  round's `fenestal-mcp` bridge reached the socket at all is unknown: its
  stderr, and the log fetched again after, would say.
- **Another machine's monitor**: `FNL_DRIVE_BARE_OUTPUT` (`aspire=...`),
  `FNL_DRIVE_NATIVE_OUTPUT` and `FNL_DRIVE_MAC_OUTPUT`, a wrong name a skipped
  environment, and what weston does with it; `MESA_*` and `LP_*` reaching a
  laptop's and a Mac's program.
- **The layer**: a release round whose environment named it stopped where the
  program has not loaded it; a Mac Vulkan checker with no Khronos loader
  skipped for it; `pace_sweep.c` and `bench_sweep.c` lines of a checker
  variant recording it.
- **`bench`**: a word it would cut refused; `bench-sweep` refusing a Windows
  command line past 897 bytes and more than 32 passed words; `bench-report`
  over more than 4096 records and 1024 series, `--csv` in bounded memory, a
  percentile chart with no minimum labelled right, `--compare` with a record
  path as its second side.

### Wanting a hand, an eye or a device

- **A downloaded macOS bundle through Gatekeeper** (DESIGN *macOS app
  bundles*): CI's archive fetched by Safari on schenker-mac, a bundle
  opened from the Finder, the question answered in System Settings' Open
  Anyway, and the program drawing after it.
- **The cursor image by eye**: Win32 at 150 %, Cocoa at a backing of 2, and
  GNOME, weston and a bare Xorg at 100, 150 and 200 %; each
  `*-no-cursor-image` fault site showing the shape with its line; a
  256-pixel image cropped on a 64-pixel plane, which wants a caller with an
  image that large (the testbed's is 24 points).
- **With a 1 kHz mouse**: on KMS a new cursor image under a pointer at rest
  replacing the old with no blank frame and no plane going dark; on Wayland a
  captured pointer's hint at most one a frame and the cursor reappearing where
  the reticle was (`WAYLAND_DEBUG=1`); an open drop-down's hover from the
  drawn rectangle with a press still on the rows, and the input latency with a
  menu open.
- **Wayland's wheel rule** (`ptr_axis_discrete()`: a notch's count less the
  smooth parts already delivered): the testbed's `EV scroll` echo against a
  hi-res and a notched wheel, on GNOME, weston and KWin -- whole notches in,
  whole notches out, and none the other way: KWin's smooth parts may come to
  more than ten a notch.
- **A monitor plugged and unplugged on fpbox**: drm-kmod's
  `system=DRM subsystem=CONNECTOR type=HOTPLUG` through devd, read at once
  (`devd_read()`), where only a node's notice has been seen (a uinput
  keyboard, typed into the window 0.3 s after it was made).
- **A non-ASCII output name** in the titlebar, which wants a monitor or an
  EDID that names itself so.

## Open questions

- **The copy path's 33 ms hiccup on schenker's eDP with the GTX 1050 Ti**:
  three or four runs in ten miss every vblank (p99 33.3 ms), the rest draw
  every frame in 16.7. Not the GPU clock, the ranking, a fixed hold, the
  controller's decision or the copy's serialisation (each measured); the bad
  runs have in common a whole-run GPU time of 1.82 ms against 2.9 to 3.7. It
  wants a trace of a bad run itself, or a comparison with another program
  on that GPU. Not seen on 2026-12-04: ten runs read back and ten written
  in place, 60.0 presents a second each.
- **macOS's latch to screen, 35.9 to 52.6 ms where Direct3D 12 is 19.8 to
  20.3** (DESIGN *Benchmarking*'s table, at the two drawables Metal keeps;
  69 to 70 at three). Cocoa invites no frames, its throttle being
  `nextDrawable`, and WindowServer composites behind the layer. Owed, on the
  one Intel Mac: an invitation from the presented handler (`shown_watch()`)
  in place of acquiring ahead, and the row measured again.

## After 1.0: what the 1.0 plan left out

Each is additive in a 1.x; the letters are docs/api-1.0-plan.md's, and the
header's *stability* block lists most of them as what 1.0 is not:

- cursor names beside the key pair (B12); `FNL_CURSOR_NONE` and capture
  without a click (B11);
- minimum and maximum size, window flags (always-on-top, opacity, attention),
  the work area, a runtime move (B9, B10, B13, B4);
- a per-pixel motion texture for TAAU, and with it FSR 2, which would also
  want compute shaders in the three renderers (the tree has none) and the
  passes ported to C11 -- a multi-session subsystem, Vulkan first (B16);
- Direct3D 12 above feature level 11_0 and Metal capability requests, as
  Vulkan's `FnlVulkanSetup` is (B25, B26);
- multi-card KMS;
- a log sink and level per host, which are the process's (B8).
- **KMS modes changed by scaling, with no mode set**: the monitor held at
  its native timing and a mode drawn at its size and scaled by the display's
  plane, as the squeeze is (`kms_atomic_set_src()`), so a switch is a plane
  change amdgpu commits fast. On black a mode set holds the other output's
  flips 83 to 167 ms (DESIGN *Each window sets its own mode*); scaled, none,
  and no blank screen while the monitor resyncs, no DisplayPort link trained
  again, and no TV timing sent, so overscan stops mattering. A choice beside
  `FnlAspect`, the real set the opt-in for a program that wants the
  monitor's own timing or scaler; frames by the copy path. The user's to
  take up (2026-12-06).

Android and iOS, which need touch and a text entry with no keyboard, are planned
in `docs/mobile-plan.md`: Android first, iOS after, both additive.

Touch, pen, gamepads and joysticks are in 1.2 (DESIGN *Touch and pen*,
*Gamepads and joysticks*; the plan was `docs/input-devices-plan.md`), and the
phones' touch is that touch.

