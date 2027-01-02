# Changelog

What each release changed for a program that uses Fenestal. `DESIGN.md` is
why; `fenestal.h` is the API, and its *stability* block says what is
promised: from 1.0, only additions within a major release.

## Unreleased

What the tree has had since 1.2.0; the version is raised at the release.
Additions to 1.2 alone: a program built against 1.2 builds and runs against
it unchanged. The shared object's new symbols are in `FENESTAL_1_3`, the next
minor's node, since 1.2.0 was released without them.

- **Security review, 2027-01-02.** Readings of the library and its harnesses:
  - In a process with more privilege than its caller -- setuid, setgid, a
    file capability, a raised Windows program -- variables naming files,
    sockets, caches or programs are not read and PipeWire is not opened;
    cache files are this user's or passed over, and the Vulkan pipeline
    cache's header is checked before the driver sees it.
  - Names handed back are one line of UTF-8: control characters and bytes
    that are no UTF-8 become `?` (a space for a title, app id or app name);
    titles and the clipboard offered are mended to UTF-8. On Windows
    Direct3D 12 and DXGI are opened from System32, not the program's folder.
  - Clipboard: a paste has a minute for the whole on Wayland and X11 (three
    seconds of silence, renewed per piece), Wayland's offer serves several
    readers without blocking the pump, and Windows reads a promised clipboard
    on a thread of its own with three seconds; macOS shortens AppKit's wait
    to ten.
  - KMS probes a monitor on a thread of its own, so a slow display cannot
    stall input; modes and grown frames are bounded at 16384 a side and
    16384x8704 pixels, uevents are taken from the kernel's port alone, and
    a monitor's EDID and modes are fuzzed by `tools/fuzz/fuzz_edid.c`.
  - The harness bounds what it reads and writes more tightly; `round --agent`
    reaches a Windows laptop's agent over `AF_UNIX` sockets and ssh stdio,
    not loopback ports, and `--setup` sets `C:\fenestal`'s access list.
- **Deprecated: FSAA and MLAA.** `FNL_AA_MSAA` and `FNL_AA_MLAA` stay
  available in 1.x, but new callers should use `FNL_AA_TAAU` (applying
  `FnlFrame::jitter_x/y` to the projection) with optional
  `fnl_set_supersample()`. No API or behaviour changed.
- **Supersampling.** `fnl_set_supersample()` renders the scene at a linear
  percent of its base size (100 to 400, 100 off) and filters it back down in
  linear light with an area filter on Vulkan, Direct3D 12 and Metal;
  `fnl_supersample()` reports the request. It multiplies the area, a pinned
  size or the one a budget chose, stacks with FSAA and TAAU, supersedes MLAA
  while it is on (the request returns at 100), and never supersamples the
  overlay. `FnlFrame::scene_w_px` and `fnl_scene_size_px()` report the render
  grid. A grid the device has no room for costs the supersampling alone, at
  that size.
- **What is printed on a key.** `fnl_key_label()` gives the character a key
  has under the keyboard layout in force, as UTF-8 and a letter as its
  capital: "Z" for `FNL_KEY_Y` on a German keyboard, "A" for `FNL_KEY_Q` on
  a French one. False for a key that prints nothing and while the layout is
  not known, where `fnl_key_name()` stands in. A change of layout asks for a
  frame, so a label drawn from `on_overlay` follows it. On every backend;
  not yet run on KMS, Windows and macOS. The testbed's `--key-labels` writes
  them out.
- **Characters the baked faces lack, as the program's own pictures.**
  `fnl_glyphs_add()` takes pictures of single characters (`FnlGlyph`: a code
  point, the size and scale it was drawn for, its advance and place, and its
  coverage, a byte a pixel or three), and every string draws and measures
  them from then on, the titlebar's included; `fnl_glyphs_remove()` lets a
  range go. At any time and from any thread, in thousands, 64 MiB at most.
  No font file is read. With any given, `fnl_text_wrap()` breaks a line
  between two ideographs, kana or Hangul syllables with no space there.
  `examples/glyphs.c` draws a dozen. A program that gives none draws and
  measures as before.
- **Audio: a stream's mix kept to a file.** `fnl_audio_capture_start()`
  keeps what a stream plays, after the limiter and its gain, and
  `fnl_audio_capture_stop()` writes it as a 32-bit float WAV;
  `fnl_audio_capture_first_frame()` is the stream frame it begins at.
- **A part of a picture, tinted.** `fnl_overlay_image_part()` draws a
  rectangle of an image's own pixels times a colour and an opacity, in call
  order with the pictures, rectangles and strokes around it: the pictures of
  an interface out of one atlas, at the window's own resolution whatever the
  scene's is. A part is filtered by itself, so an atlas needs no borders.
- **The program's own drawing at the window's resolution.**
  `FnlCallbacks::on_record_window` records into the window after the scene has
  been scaled and antialiased and before the titlebar and the overlay, so an
  interface drawn with pipelines of the program's own stays sharp whatever the
  scene is rendered at. The pass is `FNL_TARGET_DIRECT`'s, and
  `fnl_vulkan_scene_cmd()`, `fnl_d3d12_scene()` and `fnl_metal_scene()` answer
  in it. The testbed's `--interface=window` draws a panel with it. A program
  that leaves it NULL, or was built before it was there, draws as before.
- **The frame clock held, for a render that does not follow the wall.**
  `FNL_FRAME_TIME=<seconds>` holds `FnlFrame::time` and the scene's clock,
  the MCP port's `capture` takes a `time`, and its new `record` steps the
  clock a frame at a time and writes raw RGB24 to a file or a FIFO.
  `FNL_HIDE_DECOR=1` draws no titlebar and no outline.
- **Why the window is not on screen.** `fnl_hidden_reason()` goes with
  `fnl_is_shown()`: minimized, covered (behind other windows, on another
  desktop, the session locked), or unknown where the system does not say.
  Wayland says nothing, X11 and Windows a minimize, and macOS both; a cover on
  Windows only if DXGI reports one to Direct3D 12, which its documentation rules
  out (DESIGN *Frame pacing and the off-screen skip*). The MCP port's `state`
  has it as `hidden_reason`.
- **A build without the development tools.** `-DFNL_DEV_TOOLS=OFF` leaves out
  the MCP port and the variables that are for whoever develops a program:
  `FNL_MCP`, `FNL_MCP_WARP`, `FNL_ECHO_EVENTS`, `FNL_COST_PARTS`,
  `FNL_FREEZE_TIME`, `FNL_FRAME_TIME`, `FNL_HIDE_DECOR` and
  `FNL_VK_VALIDATION`. The API and the exported symbols are the same; the port's
  calls answer as for a window without one, and the log says why where
  `FnlInitDesc::mcp_socket` asks for one. On by default.
- **A screenshot.** `fnl_screenshot_request()` asks for a finished frame, the
  overlay's text and shapes in it, `FNL_EVENT_SCREENSHOT` says it has been
  read back, and `fnl_screenshot_take()` copies it out as 8-bit sRGB RGBA, an
  HDR window's too. No frame waits for it. It is the program's area without
  the titlebar and never holds the pointer; the testbed's
  `--screenshot=FILE` writes one.
- **HDR switched while the program runs.** `fnl_request_color()` asks for
  another colour space on `FnlInitDesc::want_color`'s terms, for every window
  of the host: an HDR one where the output has it, SDR otherwise, and SDR
  again. The device is built again where the answer is another
  (`on_gpu_lost`, `on_gpu_created`, `FNL_EVENT_COLOR`), and not where it is
  the same. On Vulkan a surface that lists 10-bit PQ and then refuses its
  swapchain is drawn in SDR, where the window failed, or froze if it was open;
  and where one window of two is made again, the other no longer calls its
  device lost, and stands still 0.2 s less. `examples/hdr.c`.
- **What the output can show.** `fnl_output_hdr()` says whether the window's
  output can show HDR and whether it is on in the system, also while the
  window is drawn in SDR, with the peak, the full frame's brightest, black
  and SDR white in cd/m² and the primaries where the system gives them; what
  it does not give is said to be unknown. `FNL_EVENT_OUTPUT_HDR` says it is
  another. Wayland is asked by color-management-v1, Windows by DXGI, KMS by
  the EDID; macOS gives the headroom alone and X11 nothing (DESIGN *What an
  output says of HDR*). On Windows, Vulkan is asked again for HDR when the
  window's monitor or its HDR setting is another.
- **Changed: HDR on Vulkan is as bright as the output.** The peak a scene is
  told (`FnlOutputColor::peak`) is the output's own under a Wayland
  compositor with color-management and on Windows, where 1000 cd/m² over 203
  was assumed; that is left for an output that names none. On Windows SDR
  white is where the desktop has it, and an output with HDR off is given SDR.
  Where the device has `VK_EXT_hdr_metadata` the frames say what they are
  mastered for, so a compositor no longer darkens them to make room for
  10000 cd/m².
- **Changed: X and Y on a gamepad.** On Linux a pad read by the kernel's Xbox
  driver, or its Steam one, had `FNL_PAD_WEST` and `FNL_PAD_NORTH` the wrong
  way round: those report the two by their letters and not by their places.
  They are places now, as on every other system. A program that swapped them
  itself takes that out. On macOS the four face buttons of a Switch pad are
  turned to their places likewise.
- **Fixes: drawing.** A motion vector given from `on_record`
  (`fnl_set_scene_motion_px()`) is that frame's own under TAAU, and not the
  next one's. A scene no longer shakes by the jitter where the device
  refused TAAU its images. A window may have 1024 images drawn and not
  destroyed, up from 64 on Vulkan and Direct3D 12, and one past a limit is
  said once in the log rather than at every frame. A picture of a named
  aspect is fitted to the nearest pixel (4:3 across 960 is 720 high, not
  719). Proportional text at a scale between two baked ones is as wide as
  `fnl_text_width()` says. A second window's scene that fails on one
  renderer goes on to the next as the first's does. A window run again after
  `fnl_stop()` draws its first frame with that run's callbacks, where one with
  nothing moving went on showing the run before's, and on Vulkan could draw it
  with objects the program had destroyed. On KMS the last frame before a window
  rests is shown where its flip was refused.
- **Fixes: windows.** On Windows, a fullscreen, size or output asked for
  while the window is minimized is done once it is restored; leaving
  fullscreen puts a snapped window back where it was snapped;
  `fnl_begin_move()` with no button down no longer sticks the window to the
  pointer; and the end of the session is told to the program as a close. On
  macOS, a size or an output asked for on the way out of fullscreen is done
  as it ends, a zoomed window dragged away is no longer called maximized,
  and a variable-rate screen's refresh is its shortest frame and not its
  step. On X11 with no window manager, a fullscreen or maximized window
  follows its monitor's new mode. On KMS, a window follows an output that
  came back with other modes, and moves between SDR and HDR with the output
  it is on. `fnl_is_shown()` is false on Wayland for a window the compositor
  has stopped asking for frames. On KWin, a fullscreen window no longer logs
  that its titlebar is doubled.
- **Fixes: input.** On X11, AltGr under two layouts, a third and a fourth
  layout, and Alt chords where the right Alt is AltGr in one layout alone
  are read as the keymap has them, and a key pressed as the focus arrives is
  a press and not a repeat. On Wayland and macOS the pointer's movement over
  a window whose capture is suspended turns the view no longer, and the
  pointer is seen. On Wayland a wheel with more travel to a notch than usual
  scrolls no notch backwards. A contact that went down during a GPU
  calibration is not told to the program half way through. A pad pulled out
  lets go of its buttons first.
- **Fixes: audio.** Voices too quiet to be heard no longer take the places
  of ones that can be, whatever their priority. A sound begun after skipped
  frames is not cut at its start. A stop with a fade ends a voice that is
  paused or has not begun. On macOS the buffer asked for is asked of the new
  default device as well, and a named device that would not start is tried
  again.
- **An x86-64 Linux build says which processor it needs.** The programs,
  `libfenestal.so` and `libfenestal.a` are marked with the level they are
  compiled for, `x86-64-v2`, `-v3` or `-v4`, and so is a program GNU ld links
  with the archive. On an older processor glibc (2.33 and later) refuses to
  start it, "CPU ISA level is lower than required", where it started and died
  of an illegal instruction.
- **Fixes from a review of the whole tree.** By reading; built for every
  target, and not run yet.
  - *Windows.* A close from outside the window (the Dock's Quit, a logout, the
    end of a Windows session) ends the program at once, wherever the pointer
    is; under `confirm_close` a minimized window is brought back to ask, on
    Windows and macOS. A maximize asked of a minimized Windows window waits
    for its restore; fullscreen left after its monitor went, or on one of
    another density, comes back at a size and a place on a monitor. On macOS a
    minimize, a size and an output asked for during fullscreen's animation are
    done after it. On Wayland the work area at fractional scales, and
    fullscreen with an output in one turn. On X11 a drag no longer sticks
    after a quick click, nor a view turn as fullscreen is left.
  - *Input.* A key let go during a Windows move, size or menu loop, and the
    Windows key after Win+Space, no longer read as held. A wheel's scroll is
    where the pointer is on Windows, and one notch a click on macOS. On macOS
    a captured pointer no longer turns the view twice as far, a click after
    Command-Tab stays in a captured window, and Ctrl+Tab, Ctrl+Escape and
    Command+Period reach the program; a pen's `tilt_y` there grows towards the
    hand, as everywhere else. On KMS a key held on two keyboards, and
    USB keyboards' speaker keys. Shift+Space and the keypad's decimal type as
    the layout has them. On Wayland, X11 and KMS Caps Lock gives every letter
    its capital, the ones over the digits of a French, Belgian or Czech
    keyboard and the German sharp s too, and does on each key what the layout
    says it does there; and a dead key and a space type what the rest of the
    desktop does, an apostrophe for an acute and a double quote for a
    diaeresis, where the dead key twice types the accent. A press during a
    calibration gives no lone release. The key that opens a text field never
    types into it, nor does one held since before it opened. A composition is
    kept to 4095 bytes, up from 255. On KMS a second layout that replaces a key
    leaves the first one's alone (German's AltGr under `de,kr(kr104)`).
  - *Pads and audio.* A pad that came or went while the queue was full is
    told after `FNL_EVENT_LOST`; a Steam trackpad is no d-pad, and the right
    Joy-Con and the Switch's retro pads are read. A filter, a bus, a room's
    gain or a sound turned positional changes with no click; a glide, a seek
    and a pause land where they were asked. WASAPI with no device keeps its
    clock and warns once. `fnl_audio_voice_heard()` of a play just begun no
    longer answers for the one it cut.
  - *Drawing.* `fnl_overlay_clip()` off the window draws nothing, and points
    left of or above it round as the others do. On Vulkan a picture past the
    1024 is refused before its pixels are copied, and one swapped in at rest
    appears. Under TAAU a still scene's outlines no longer blink where the
    jitter crosses them, a pinned or supersampled scene's jitter is its
    own grid's, and a scene whose clock has stopped comes to rest antialiased,
    with nothing of the pose before it at its edges. The pixel scene is drawn
    whatever `on_record` before it left bound; under supersampling it is placed
    in the window's pixels, a whole multiple staying whole, and
    `fnl_pixels_at()` agrees to the last column. A scene of the window's shape
    but for a rounding fills it, with no black line at an edge. On macOS a
    frame the GPU failed is drawn again at rest. On an X server 16 or 30 bits
    deep, drawn in software, a pixel scene is drawn and no longer black.
  - *Pacing and the GPU ranking.* On Wayland a window taken to a display half
    again slower or more keeps the late latch's gain. The scene budget keeps the
    window's shape through a drag, and stays out of a GPU calibration, whose
    entries it had compared at different sizes. A recalibration cut short is
    taken up again when the window is next on that display, and two instances
    that measure keep each other's figures.
  - *The MCP port.* A `record` or another long call no longer ends its client
    where a second one waits. What a client held goes with it, the frame clock
    of `capture` and `record` included, and `state`'s `live` leaves the
    program's own cost sampling alone; `frame_time_held` says that clock is
    held. A `capture` at a time never answers with a frame from before it, and
    a full post queue is waited out. `record` answers in JSON under any locale,
    and refuses a named pipe on Windows and a socket on Linux, on which it hung.
    A client on Windows that had finished asking is answered.
  - *Devices and outputs.* A device lost with two windows open, one of them
    closed or at rest, no longer freezes the other, on Vulkan and Direct3D 12,
    and the program comes back on the GPU it asked for. An HDR request follows
    the window to another monitor on Direct3D 12 and Metal. On KMS a monitor is
    not left in HDR, nor a window tinted by another terminal's night light,
    HDR switched in a monitor's own menu is followed, and a window whose output
    went dark comes back.
  - *Building against it.* A plain `set()` of this tree's settings
    (`FNL_BACKEND`, `FNL_RENDERER` and the rest) ahead of `add_subdirectory()`
    holds at the first configure as at the later ones. A relative `OUTPUT_DIR`
    given to `fnl_add_shaders()` is below the build directory. A program built
    by clang with a sanitizer links the shared object. The API reference gives
    each function its own comment and thread, and the interop headers name
    theirs.
  - *The examples and demos.* The examples with a still picture rest rather
    than draw every frame. A scene whose pipelines cannot be made says so
    (`fnl_scene_failed()`), in the demos and the testbed too, where a target of
    it stayed black. `examples/pixels.c` moves by the clock and not by the
    frame, and `examples/display_modes.c` finds the next monitor beside a
    second one of the same model.
  - *The testbed's benchmark.* A run whose vsync or frame-rate cap changed
    under it is invalid. In its record a size that is not known is null and
    not 0, `env` has every variable that changes what a run draws or costs,
    and the thread count is the measure's and not what was left at the end.

## 1.2.0

Additions to 1.1 alone: a program built against 1.1 builds and runs against
this release unchanged. The shared object's new symbols are in `FENESTAL_1_2`,
so a program that calls one is refused by a 1.1 loader.

- **A sharper TAAU.** The resolve takes each frame's sample as it was
  drawn rather than filtering it back to the pixel's centre, which had
  blurred every frame and kept the jitter from adding detail; it reads a
  moving history by a Catmull-Rom cubic rather than bilinearly, and clips
  it to the neighbourhood's mean and spread in YCoCg rather than clamping
  it to the min/max box, so a history from the wrong place ghosts less. A
  history whose lookup falls off the image is not mixed. Nothing changes
  for a caller: the jitter goes in the projection as before.
- **Fixes.** A skipped KMS copy no longer lets a window rest before its
  final picture. A refused custom cursor on Windows falls back to the system
  shape. On Windows `fnl_pump()` with a timeout no longer waits out its
  bound with input already in the queue. A program built by clang with
  AddressSanitizer and linking `fenestal::static` no longer crashes before
  `main` (seen on FreeBSD): the archive's object keeps ASan's
  `___asan_globals_registered` global. A captured pointer's
  reticle is placed against the area's edge as the frame draws it: at a
  fractional scale, with a grab ring round the window, it was a pixel off.
  After the kernel drops input on KMS, what was still queued is dropped
  with it rather than played over the state read afresh, where a key held
  through the gap came back as a release and a press. TAAU takes the
  neighbourhood's centre for a history that is not a number or is
  infinite, which an HDR scene can leave in the float target, rather than
  keeping it frame after frame. On KMS with vsync off, Intel's integrated
  GPU on Mesa 26.3 left stray pixels of earlier frames on the screen
  where something moved: the GPU's copy into the scanout buffer stayed in
  the CPU's last-level cache, which the display engine does not read. The
  buffer is now imported as an image and written by an image's copy, which
  keeps the uncached memory the kernel gives a scanout; a device that will
  not take it so writes it as a buffer, as before. TAAU starts its
  accumulation again at a change of antialiasing mode, where the first
  frame after could mix in a history from before it. On Wayland and X11 a
  press that starts a move or a resize the window server runs -- on the
  titlebar, an edge, or `fnl_begin_move()`'s -- is released to the caller
  there, as on Windows: the server takes the release, and the caller held
  the button until it next pressed it. On X11 with a driver that refuses a
  present at a fullscreen switch (NVIDIA's), the present's fence is waited
  before it is made again, rather than destroyed while the GPU still held
  it.
- **Touch: `FNL_EVENT_TOUCH_DOWN`, `_MOVE`, `_UP` and `_CANCEL`.** Each
  contact on a touchscreen is its own stream, `ev.touch` (`FnlTouchEvent`:
  the contact's id, where it is in window points, its pressure), a move
  coalescing per contact. The first contact is also the pointer -- a left
  press where it lands, the pointer's motion, the release -- so a program
  written for a mouse works under a finger unchanged;
  `FnlInitDesc::no_touch_pointer` (and `FnlWindowDesc`'s) keeps those
  pointer events from the program, which then reads the touches alone. The
  library's titlebar follows the first contact either way: it drags,
  double-taps and resizes, its controls press, and a contact it took is
  told to the program as no touch at all. A finger never captures the
  pointer. On Wayland (`wl_touch`, which no window had: a finger reached
  none), X11 (XInput 2.2), Win32 (`WM_POINTER`) and KMS (the kernel's
  multi-touch protocol); a Mac has no touchscreen. On Wayland a palm the
  compositor turns away is `FNL_EVENT_TOUCH_CANCEL` for every contact down,
  weston's too: it forwards no cancel and sends an empty frame in its
  place, which is read as the cancel rather than leaving the palm and the
  pointer's press down until the next finger.
- **Pens: `FNL_EVENT_PEN`.** A pen is the pointer as it was -- the tip a
  left press, the barrel buttons right and middle -- and beside each of its
  pointer events `ev.pen` (`FnlPenEvent`) carries its pressure, its tilt
  and `FnlPenFlags`: in range, the tip down, the barrel buttons, the
  eraser. On Wayland (tablet-v2), Win32, Cocoa and KMS, and on X11
  through XInput 2, where the barrels stay the driver's middle and right;
  on Windows the barrel is a right press with the tip down, and on macOS
  the tablet's driver decides.
- **Gamepads and joysticks.** `FnlInitDesc::pads` reads them: each takes
  a slot (`FNL_PAD_MAX`), `FNL_EVENT_PAD_ADDED` and `_REMOVED` say when,
  `FNL_EVENT_PAD_BUTTON` is every button's edge, and `fnl_pad_state()` is
  the rest once a frame -- the sticks, the triggers, the buttons held, and
  a joystick's own buttons and axes beside the mapped ones.
  `fnl_pad_name()` names it and `fnl_pad_rumble()` shakes it. A pad is
  *mapped* onto one layout (`FnlPadButton`, `FnlPadAxis`, named by
  place: `FNL_PAD_SOUTH` is an Xbox pad's A) where the system maps it:
  the kernel's gamepad layout on Linux and FreeBSD, XInput on Windows,
  GameController on macOS; anything else is a joystick (`FNL_PAD_RAW`),
  which Linux and FreeBSD read alone: Windows reads four XInput pads and
  macOS its mapped ones, and macOS drives no motor (`fnl_pad_rumble()` is
  false there).
  The pads are the program's: their events go to the window with the
  focus, and with `pads_in_background` to the first while none has it.
  No library joins the link line: the systems' runtimes are opened at run
  time. On Linux and FreeBSD the pads Steam stands in for are passed over
  by `SDL_GAMECONTROLLER_IGNORE_DEVICES` and its `_EXCEPT`, as SDL passes
  them, and a node with a keyboard's letters is a keyboard, not a pad.
- **The MCP port's `touch` and `pad`.** Contacts handed in where a
  backend's are, and a pad of the port's own in a slot beside the real
  ones, so a program's touch and pad handling can be driven on a machine
  with neither.
- **Where the area starts in pixels: `fnl_content_origin_px()`.** The
  presentable area's corner in the window's pixels, as the last frame drew
  it; with `fnl_content_size_px()` the area's rectangle in what a capture
  of the window measures. At a fractional scale the titlebar's edge falls
  between two pixels, and which one depends on the window's grab ring, so
  `fnl_content_rect_pt()`'s origin times the scale is a row out on some
  backends. The MCP port's `state` says it too (`content_origin_px`).
- **The scene as pixels on a software device: `FNL_TARGET_TRANSFER`.** A
  program that makes its picture on the CPU sets `scene_transfer`
  (`FnlInitDesc`, `FnlWindowDesc`). Where the window is drawn by Vulkan on
  a software device in SDR, with no render scale and no antialiasing, its
  `on_record` is then asked for `FNL_TARGET_TRANSFER` in place of
  `FNL_TARGET_DIRECT`. It copies its pixels into the window's image
  (`fnl_vulkan_scene_image()`), and the window's pass loads them in place
  of clearing the window and running the scene's shader over every pixel.
  Where the image still holds what its slot's last copies left (`kept`,
  on KMS's copy path), only what changed is copied, plus what the overlay
  drew over since (`fnl_vulkan_scene_lost()`). Told what changed
  (`fnl_vulkan_scene_damage()`), KMS's copy path copies only that into the
  buffer it flips. Anywhere else the program is asked for the targets it
  was asked for before. On a two-core 1.1 GHz Celeron with lavapipe, a
  320x200 picture filtered to 2048x1152 went from 193% of a core at six
  frames a second to 5.5% showing every picture the program makes
  (DESIGN *The scene as pixels, on a software device*).
- **The pixel scene: a picture of the program's, drawn by the library.**
  `pixel_scene` (`FnlInitDesc`, `FnlWindowDesc`) makes the window's scene a
  picture the program hands over from any thread with
  `fnl_pixels_present()` -- a byte a pixel through a 256-colour palette, or
  RGBA8 -- with no `on_record`, shader or interop header of its own, on
  Vulkan, Direct3D 12 and Metal alike, and `renderers` left 0. An
  `on_record` it does set runs first, so a picture handed over there is
  the one that frame draws. The library places it
  (`fnl_pixels_set_fit()`: the largest of its shape, whole multiples, or
  stretched, the shape given for pixels that are not square), filters it
  (`fnl_pixels_set_filter()`: an area filter that stays sharp at any
  scale, nearest or bilinear, each in linear light) and maps a pointer back
  into it (`fnl_pixels_at()`). On a software device it makes the picture
  on the CPU and copies only the rows that changed
  (`FNL_TARGET_TRANSFER`, above).
- **Audio: a stream on the system's sound service.** `fnl_audio_open()`
  opens an output stream on PipeWire (Linux, FreeBSD), WASAPI (Windows)
  or Core Audio (macOS) -- each opened at run time, so nothing joins the
  link line -- filled from a callback on the stream's real-time thread,
  16-bit or float, at the rate asked for, mono, stereo, quad, 5.1 or 7.1
  (`FnlAudioDesc::channels` 1, 2, 4, 6 or 8, interleaved in
  WAVEFORMATEXTENSIBLE's order; each service maps them onto the device's
  speakers and folds them down on a stereo one), and on Windows at a
  period below the engine's 10 ms where the driver offers one. Where
  there is no sound service, a null stream keeps the same time and plays
  nothing, unless `no_fallback` asks for the failure; and where the service
  is left with no output at all, the stream's time goes on until it has
  one; a PipeWire service that restarts is connected to again.
  `fnl_audio_info()` says what it opened with.
  `fnl_audio_set_paused()`, `fnl_audio_latency_ns()` and
  `fnl_audio_frames()` are the clock a game keeps its sound in step by;
  `fnl_audio_set_gain()` is the program's volume over all the stream
  plays, its own samples and the voices alike, reached over a period
  without a click; `fnl_audio_close()` ends it. It needs no window.
- **Audio voices: up to 4096 sounds on a stream, placed in space.** A
  stream opened with `voices` (`FnlAudioDesc`, up to
  `FNL_AUDIO_VOICES_MAX`, 4096) mixes them on its own thread, over what
  `fill` makes or over silence with no `fill` at all. A sound is samples
  copied once (`fnl_audio_sound_create()`, 16-bit or float, one or two
  channels, at a rate of its own, resampled as it plays), or a queue the
  program keeps fed for music and speech (`stream`,
  `fnl_audio_sound_write()`, `fnl_audio_sound_queued()`,
  `fnl_audio_sound_end()`); it is freed once released
  (`fnl_audio_sound_release()`) and no voice plays it.
  `fnl_audio_play()` starts one on a voice, or with `FNL_AUDIO_VOICE_ANY`
  on a free one, else on the voice of lowest
  `priority` no higher than its own; `fnl_audio_voice_set()` changes it
  without a restart, gliding over a period; `fnl_audio_voice_stop()` fades
  it out; `fnl_audio_voice_playing()` and `fnl_audio_voice_heard()` say
  whether it plays and whether it was mixed. Only `mixed` voices are
  mixed at once: the rest, ranked by priority and then by how loud they
  would be, play on unheard as virtual voices and come back from where
  they have got to. A voice playing nothing costs nothing in a period,
  so a world may keep a voice on every source and let the ranking choose
  what is heard. Voices play into buses (`buses`,
  `fnl_audio_set_bus()`), a tree under the master with gains, mutes and
  ducking by another bus's level. A positional voice is heard by its
  direction from the listener (`fnl_audio_set_listener()`) -- panned in
  stereo, quad, 5.1 or 7.1, or through a head model for headphones
  (`hrtf`) -- by its distance through OpenAL's clamped models, dulled by a
  low-pass (`lowpass`) and by the air (`air_absorption`), sent to the
  stream's reverb (`reverb`, `fnl_audio_set_reverb()`) and to the LFE, and
  with the Doppler shift where the listener asks for it. Each set of
  parameters starts from its defaults (`fnl_audio_voice_defaults()`,
  `fnl_audio_listener_defaults()`, `fnl_audio_bus_defaults()`,
  `fnl_audio_reverb_defaults()`), filled as far as the `size` the caller
  set. No call on the program's side waits for the audio thread, nor that
  thread for one (`examples/voices.c`; DESIGN *Audio voices*).
- **Audio: voices started together, placed as heard, and a close that
  does not click.** `fnl_audio_play_at()` starts a sound on a stream frame of
  `fnl_audio_frames()`'s clock, to the frame, whatever period the call lands in,
  so two layers of one piece start in step; a frame already past joins the sound
  where it would be, the stream's pauses left out, fading in.
  `fnl_audio_voice_position()` is where a voice is in its sound as the ear has
  it now -- the last period run on by the time since, less the device's latency
  -- for a picture that keeps time with the sound: a streamed sound's counted
  from where the play took its queue up and standing where the queue runs dry,
  one that does not loop held at its end. `FnlAudioDesc::reserved` keeps the
  first voices out of `FNL_AUDIO_VOICE_ANY`'s reach, for the program to name.
  And `fnl_audio_close()` fades the stream out over a period, 5 ms at the least,
  before it stops, where it cut it off mid-sample.
- **Audio voices for a game's world.** `voice_out` is a handle: the voice's
  index (`FNL_AUDIO_VOICE_INDEX()`) and the play's own number, so a call on a
  voice since taken for another sound does nothing; a bare index still acts on
  whatever the voice plays. `fnl_audio_voices_set()` sets many voices under one
  lock and `fnl_audio_voices_playing()` reads every voice's state as bit
  words. A voice may loop over part of its sound (`loop_start`, `loop_end`),
  start part way in (`offset`), be moved within it
  (`fnl_audio_voice_seek()`), glide its gain and pitch over seconds
  (`glide`), fade in (`fade_in`) and fade out and stop
  (`fnl_audio_voice_fade_out()`). A source may point (`direction`, OpenAL's
  cones), be wide (`spread`) and be behind a wall, which dulls and quietens
  what reaches the ear straight and not what the room gives back
  (`direct_gain`, `direct_lowpass`). A stream has up to four rooms
  (`rooms`, `fnl_audio_set_room()`), each a reverb a voice sends to by
  `room`, and a bus sends its voices to a room of its own (`reverb`,
  `room`). A sound may cap the voices `FNL_AUDIO_VOICE_ANY` gives it
  (`max_voices`), and a 16-bit sound is kept as 16-bit. The ranking keeps a
  voice heard 2 dB in hand, so two sources at the edge of the mix no longer
  swap each period; a limiter holds the mix under full scale (`no_limiter`
  turns it off); and `fnl_audio_set_paused()` fades rather than cuts.
- **Audio devices.** `fnl_audio_devices()` lists the outputs, the default
  first, each by the id its service keeps across runs; `FnlAudioDesc::device`
  plays on one, the default where it is not there; and `fnl_audio_device()`
  says which the stream plays on and how many times it has moved, as the
  default changes or a named device goes and comes back.
- **A scene that will not build moves the window on.**
  `fnl_scene_failed()`, from `on_gpu_created` or `on_record`, ends the
  device pair and moves the window to the next renderer the program has a
  scene for, as `fnl_init()` steps past a device that will not open; where
  none is left, the window closes and `fnl_run()` returns
  `FNL_ERR_NO_DEVICE` saying why.
- **The scene sized to a GPU time: `fnl_set_scene_budget_ms()`.** The
  library shrinks the scene where frames cost more than the budget and
  grows it back where they cost well under it, reluctantly, since a new
  size restarts TAAU's history -- but in one step to as little as 0.35 of
  its size each way where a frame costs over twice the budget, so a large
  window on a slow GPU finds its size in a second or two;
  `fnl_set_scene_size_px()` turns it off, as does ticking the titlebar's
  scaling box, which the budget unticks.
- **A scene's slow setup off the render thread: `fnl_scene_prepare()`.**
  A job -- the driver compiling the scene's pipelines with no cache yet --
  runs on a thread of the library's while the window goes on drawing: no
  on_record meanwhile, and a panel in the scene's place with the caller's
  line, the seconds and a bar that `fnl_scene_prepare_progress()` fills.
  The library waits for the job before on_gpu_lost, and a reason it
  returns is a `fnl_scene_failed()`. `fnl_scene_preparing()` says whether
  one runs; the MCP port's `state` has it as `preparing`
  (`examples/prepare.c`; DESIGN *The scene prepared off the render
  thread*). The job may be the whole of the setup, uploads included:
  `fnl_vulkan_gpu()`, `fnl_d3d12_gpu()`, `fnl_metal_gpu()` and
  `fnl_vulkan_queue_submit()` answer on its thread as on the render
  thread, which it waits on by a fence of its own.
- **What to build pipelines for, and whether to encode.**
  `fnl_scene_targets()` is the mask of targets the window may ask the
  scene for on its GPU, so `on_gpu_created` builds those and no frame
  compiles one. `FnlFrame::encode_srgb` says the target stores what is
  written with no sRGB encode after it -- Vulkan on a surface that offers
  no `_SRGB` format -- in place of reading it off the layout's format.
- **TAAU's motion from the camera: `fnl_set_scene_motion_vp()`.** The
  previous and the current view-projection matrices in place of a vector
  worked out by hand: where the previous picture's far middle is now, any
  depth range, y up or down.
- **The scene's clock held: `fnl_set_scene_time_frozen()` and
  `FNL_FREEZE_TIME`.** `FnlFrame::scene_time` stands at the seconds given
  while motion is on, so a capture or a check is one picture every run;
  the event clock runs on.
- **Closing asked, not done: `confirm_close`.** In `FnlInitDesc` and
  `FnlWindowDesc`, the window's close button, the close key and the window
  manager's request post `FNL_EVENT_CLOSE` and leave the window open; the
  program answers with `fnl_quit()`, or not. `fnl_quit()` always closes,
  and so does a signal the library handles, as the session's end sends.
- **A game's keys: `no_diagnostic_keys`.** Unbinds the metrics panel's and
  the scene clock's keys (F5, F2) at the start, for a program whose own
  keys those are.
- **Opened on an output: `output_name`.** The window is asked onto the
  output of that name (`fnl_output_name_at()`'s) as soon as the window
  server lists it, as `fnl_request_output()` asks -- under Wayland, a
  fullscreen window alone -- in place of a request the program times a few
  frames in; a name no output has within ten seconds is given up.
- **`fnl_overlay_rect()` with alpha below 1 is said once in a Debug
  tree.** It writes the alpha, which is a hole in the window; the wash is
  `fnl_overlay_rect_blend()`.
- **The MCP port: on a loopback port, and with readers for a tool's
  arguments.** `FNL_MCP=tcp:<port>` (or `mcp_socket`) listens on 127.0.0.1, 0
  for any free port, for a client that cannot reach a socket file; the log says
  it is every local user's to connect to, a line that is no JSON ends the client
  (a web page's post), and `fenestal-mcp tcp:<port>` bridges it, or the
  `tcp:127.0.0.1:<port>` the port reports. `fnl_mcp_arg_number()`,
  `fnl_mcp_arg_bool()` and `fnl_mcp_arg_string()` read a handler's `args` with
  the library's JSON reader, so a tool needs no parser of its own. The port's
  `window` tool takes `scene_time`, the scene's clock held for a capture, and
  `state` says whether it is held (`scene_time_held`).
- **Building against Fenestal.** `fnl_add_shaders()`, defined for a
  program that adds this tree (`cmake/fenestal_shaders.cmake`), compiles
  its GLSL for each renderer it has a scene for, by the library's tools
  and on its conventions -- SPIR-V, DXIL from spirv-cross's HLSL, MSL --
  into headers named as the demos' are, which now use it.
  `fenestal::headers` is the API's headers and nothing linked. A cross
  build for Windows names the toolchain file alone where this checkout has
  baked and fetched: the font, `dxc` and the binutils PE `ld` and
  `objcopy` llvm-mingw's tree needs are found as `build.sh` finds them,
  and the toolchain looks for a UCRT compiler in `/opt` and `~/.local/opt`
  as well as on `PATH`.
- **A change at rest costs one frame, not three.** The two frames drawn
  after each change counted down a retired swapchain, and were drawn
  whether one was retired or not; they now stop once the renderer holds
  nothing that frames count down -- on Vulkan a retired swapchain, a
  caller's image or an upload, on Direct3D 12 a caller's image or an upload
  its fence has not passed, and on Metal nothing, its command buffers
  keeping what they name. A window whose content changes now and then
  presents a third of the frames it did.
- **Vulkan: what changed, on every target, to whatever takes it.**
  `fnl_vulkan_scene_damage()` is taken under `FNL_TARGET_DIRECT` as well
  as `FNL_TARGET_TRANSFER`, and a frame's change -- the scene's as the
  program told it, or its whole rectangle, and the overlay's ink where the
  overlay is not the last frame's -- is worked out for every recording
  wherever something takes it. KMS's copy path copies only that into the
  buffer it flips on any device, a GPU's included (vsync off, HDR's copy,
  a squeezed mode, NVIDIA's own images). A present names it as the regions
  that changed (`VK_KHR_incremental_present`, where the device has it), so
  a compositor repaints that much rather than the window, on Wayland and
  X11. An offscreen target's scene, filtered onto the window, is taken
  whole.
- **KMS: a software device's copy path draws into two images of its own.**
  lavapipe's headless swapchain is at least four images, and the CPU copies
  into each; where every device that would draw is a software one and its
  headless swapchain is more than two images, the window takes the two the
  renderer makes itself, and says so in the log. A hardware device keeps
  the headless swapchain.
- **`fnl_set_cursor_hidden()`: the pointer hidden over the caller's own
  area.** The shape `fnl_set_cursor()` chose and `fnl_set_cursor_image()`'s
  image stay set; `hidden` false shows them again. It is the caller's choice,
  not the window's state, so a fullscreen game asks for it -- KMS has no
  window server to take the console's pointer away otherwise -- and a
  windowed program that wants the pointer keeps it. The library's titlebar,
  its resize edges and a capture keep their cursor. On Win32 the request
  hides the pointer over the caller's area of the window, where a capture
  keeps its `ShowCursor` count; on Cocoa it is the invisible cursor, where a
  capture keeps its `NSCursor` counter. On Wayland it wants
  `wp_cursor_shape_v1`, without which the pointer stays shown.
- **`fnl_app_thread_started()` and `fnl_app_thread_ended()`: the program's
  own threads, for the metrics panel's "threads" figure.** The figure now
  counts the library's threads where they begin and end plus the program's,
  which it notes with these calls; a graphics driver's threads are left out,
  so on Windows a Vulkan device's dozen no longer read as the program's.
  The figure is exact on every system, in place of the Windows snapshot of
  the whole process, Linux's reading of `/proc`'s thread names and macOS's
  task's thread count.
- **The metrics panel's CPU is a share of the whole machine**, not of one
  core: four threads each at 20 % of a core on four cores read 20 %, where
  they read 80 %. The panel is drawn as a card, its readouts framed, and
  its footer names the key bound to it (`fnl_set_metrics_key()`).
- **The program's own descriptors in the pump's wait: `fnl_watch()`,
  `fnl_watch_set()` and `fnl_unwatch()`.** A socket, a pipe or a child's
  output is waited on with the window server, and its function is called on
  the main thread at the end of the turn that found it ready, with what was
  found (`FNL_WATCH_READ`, `_WRITE`, `_ERROR`, `_HANGUP`). The readiness is
  level-triggered. On Windows the watch is a waitable `HANDLE` (an event, a
  process, a semaphore; a socket through `WSAEventSelect()`), up to 63 at
  once; on macOS a peer's close reads as `_READ`, with no `_ERROR` or
  `_HANGUP`. `examples/watch.c` shows it.
- **`fnl_post_main()`: a call handed to the main thread.** `fnl_post()`'s
  twin, run at the end of the pump's next turn and waking the pump, so a
  worker's or the render thread's reply reaches what the main thread owns --
  a watch, a descriptor -- without a lock of the program's own.
- **`fnl_set_vsync()`, `fnl_set_max_fps()` and `fnl_set_scene_motion()`
  ask for a frame only for a change.** Each asked for one at every call, so
  a program that set the same value every frame kept a window with nothing
  to draw from ever coming to rest. They now compare first, as
  `fnl_set_cursor()` and `fnl_set_title()` do; a change, or an edit open in
  the titlebar's frame-rate box that the call drops, still draws.
- **Windows: a resize or a close no longer waits out a second for the
  shown waiter.** Vulkan's and Direct3D 12's thread that holds a size's
  answer until its frame is shown, and the render thread waiting for it to
  finish, slept on one condition; on Windows a condition wakes one waiter,
  so the waiter's own next wait could take the wake meant for the render
  thread, which then slept to its bound. Each side has a condition of its
  own.
- **Cocoa: a window launched by Finder takes the keyboard.** A window ordered
  front while the application was not yet active did not become key, so a
  Launch Services launch received no keys until it was clicked; the front
  window is now made key when the application becomes active.
- **Cocoa: a fullscreen transition releases the keys still held.** AppKit
  moves the window to another space, and a key-up made during the move
  reached no view -- Ctrl stayed held after Ctrl+F, and a caller that ignores
  letters under Ctrl then ignored them.
- **A window asks for the keyboard when it opens.** X11 sends
  `_NET_ACTIVE_WINDOW` (and sets the input focus where no manager runs),
  the first window's with the launcher's time and `_NET_STARTUP_ID` where
  it handed down a `DESKTOP_STARTUP_ID`, Win32 calls
  `SetForegroundWindow()`, and Wayland asks through `xdg_activation_v1`
  (vendored as `protocols/xdg-activation-v1.xml`), with the launcher's
  `XDG_ACTIVATION_TOKEN` where it handed one down; Cocoa already made the
  window key. The window manager or compositor may refuse a launch that
  carries no user action: the window is still shown, and a click focuses
  it.

## 1.1.0

Additions to 1.0 alone: a program built against 1.0 builds and runs against
this release unchanged. The shared object's new symbols are in
`FENESTAL_1_1`, so a program that calls one is refused by a 1.0 loader. The
MCP port's two security advisories are fixed here (below).

- **`FnlKey` promises Shift round the keypad**: while keypad keys go down
  and up under a held Shift, with Num Lock on or off, no Shift release or
  press the system makes up reaches the caller, and no keyboard's fake
  shift arrives as a Shift. Seen to hold on X11, Wayland and KMS with a
  uinput keyboard, and on Cocoa with posted events.
- **Win32: Shift round the keypad, and the second Shift.** With Num Lock
  on, the Shift release and press Windows makes up round a keypad key no
  longer reach the caller; and the second Shift held down is a press, where
  it was dropped as a repeat, since both Shifts share the repeat bit of
  `VK_SHIFT`.
- **API 1.1: a program opens the MCP port and adds tools of its own.**
  `FnlInitDesc::mcp_socket` (appended) takes `FNL_MCP`'s words -- `1`, a
  path, `0`; a value is the program's decision, and `FNL_MCP` fills in
  only where it is NULL, so `"0"` forbids the port.
  `fnl_mcp_add_tool()` adds a tool with a name, a description, an input
  schema and a handler, which the port lists after its own and runs on its
  thread; the handler answers with `fnl_mcp_reply_text()` and
  `fnl_mcp_reply_image()` (RGBA8, sent as a PNG). `fnl_mcp_socket()` is the
  path the window's port listens on. The new symbols are in
  `FENESTAL_1_1`; `examples/mcp_tools.c` shows them.
- **The MCP port is the caller's alone.** `FNL_MCP` and `FNL_MCP_WARP`
  are ignored where the process was given privileges by its file, and the
  environment no longer opens a port a program's `mcp_socket = "0"`
  forbids. The default socket is in a directory only the user can change:
  the runtime directory where it is theirs, else a `fenestal-<uid>`
  directory made 0700 below a shared sticky one, `/tmp` the last.
  `fenestal-mcp` considers only sockets the caller owns, and a stale
  socket of another user's is never unlinked. Published as
  [GHSA-mh92-97p6-jfqh](https://github.com/sothis/fenestal/security/advisories/GHSA-mh92-97p6-jfqh)
  and [GHSA-4whv-6p2q-3rr5](https://github.com/sothis/fenestal/security/advisories/GHSA-4whv-6p2q-3rr5).
- **API 1.1: the library's own keys are actions a program binds.**
  Escape (close), F11 (fullscreen), F5 (the metrics panel), F2 (the scene's
  clock), F9 (letting the pointer go) and Tab (the focus, back with Shift)
  are `FnlAction`s, each bound to a key and `FNL_MOD_*` modifiers, or to
  nothing: by `FnlInitDesc::bindings` and `FnlWindowDesc::bindings`
  (`FnlBinding` arrays, appended to both descriptors), and at run time by
  `fnl_set_binding()`; `fnl_binding()` reads one back. A binding with no
  modifier acts whatever is held, as before; one with modifiers acts when
  exactly those are held. The defaults are the old keys, so a program that
  binds nothing sees no change, and the key of every action still reaches
  the caller as an event. `fnl_set_metrics_key()` and `fnl_metrics_key()`
  are the metrics action's binding. The shared object's new symbols are in
  `FENESTAL_1_1`.
- **API 1.1: `FnlFrame::slot` and `slot_count`**: which recording slot a
  frame is recorded for -- the swapchain image under Vulkan, the frame in
  flight under Direct3D 12 and Metal -- and how many there are. The
  library calls `on_record` for a slot only once every earlier submission
  of it has finished, which is now promised, so a scene keeps a copy a slot
  of what it writes each frame and the GPU reads. Appended, so `FnlFrame`
  grows from 64 bytes to 72.
- **API 1.1: `fnl_set_max_fps()` and `fnl_max_fps()`**: the cap on a
  window's frames without vsync, which only `FNL_MAX_FPS`, the titlebar's
  spin box and the MCP port could set. In whole frames a second, 0 for
  none, any 32-bit figure kept exactly; the default is still 360. The MCP
  `window` tool's `fps_cap` takes the same range. The shared object's new
  symbols are in `FENESTAL_1_1`.
- **API 1.1: `fnl_time()` reads the library's clock now**: seconds since
  the window opened, the clock `FnlEvent::time`, `FnlFrame::time` and
  `FnlFrameShown::time` are on, from any thread. The stamps arrive with
  events and frames, after the fact; this is what puts them on a clock of
  the caller's own. The shared object's new symbol is in `FENESTAL_1_1`.
- **API 1.1: a KMS mode is shown as it was drawn.** A mode of another
  shape than the panel's -- 1024x768 on a 16:9 panel -- was stretched by
  the monitor; the window is now the panel's shape grown from the mode
  (1365x768 there) and the display's plane squeezes it into the mode, so
  the panel is filled with square pixels. A TV timing an HDMI monitor
  overscans -- 1080p, 720p, 576p and 480p on a monitor whose EDID does not
  say it underscans them -- was shown with its edges cut off; it is now set
  at a computer's timing (VESA CVT, reduced blanking, with the frame's blank
  lines raised as far as the monitor allows, since a monitor tells a TV
  signal by its line rate, but for a mode nearly the panel's height,
  which the Samsung here showed as noise with any line more) of the same
  size and refresh. A monitor that
  knows a TV signal by its refresh alone still overscans it: the Samsung
  here does at 1080p50. Both are defaults, and new calls choose otherwise:
  `fnl_set_aspect()` with `FnlAspect` (`FNL_ASPECT_SQUEEZE`, `_NATIVE` to
  list only the panel's shape, `_STRETCH` to leave it to the monitor),
  `fnl_set_overscan()` with `FnlOverscan` (`FNL_OVERSCAN_PC_TIMING`,
  `_DROP`, `_KEEP`), `fnl_set_rates()` with `FnlRates` (`FNL_RATES_NATIVE`,
  the default: only the panel's own refresh offered, since a monitor that
  tears or drops frames converting another says so nowhere; `_ALL`),
  `fnl_aspect()`, `fnl_overscan()`, `fnl_rates()`, and
  `fnl_pixel_aspect()` for how wide a pixel is shown. `FNL_KMS_ASPECT`,
  `FNL_KMS_OVERSCAN` and `FNL_KMS_RATES` choose for a program that makes no
  call; the testbed's `--aspect=`, `--overscan=` and `--rates=` set them.
  Such a mode is drawn by the copy path whatever vsync asks. Under a
  window server the calls do nothing. The shared object's new symbols are
  in `FENESTAL_1_1`.
- **`FNL_EVENT_OUTPUT` is posted for a change of refresh alone**: a KMS
  mode set that keeps the size and changes the rate was announced by
  nothing.
- **KMS gives the console back to an output the window leaves**, where the
  console was on it at open, instead of leaving that monitor with no
  signal.
- **The GPU list is said again only when its order moved**: every KMS mode
  is a display of its own to the ranking, and a walk through the modes said
  the same list at each.
- **`round` walks the display modes** where the window is the output:
  every output, the titlebar hidden, vsync off and on, `--modes spread`
  (the default), `all` or `none`; and in its two-window program each
  window's modes while the other draws on, then both windows' at once.
- **A KMS window's mode set no longer stalls the other windows.** It is
  queued and waited out by its completion outside the card's commit lock,
  where it held every other window's flips and cursor commits for as long
  as the kernel took, a DisplayPort link trained included.
- **A KMS window closed beside others gives its output the console back**,
  as the last window's close does, rather than leaving that monitor with no
  signal.
- **A KMS window no longer tears or stutters while another window's mode is
  set**: its flip, held behind that set by the driver, was given up after
  100 ms and the buffer still on the screen drawn into. It is now waited out,
  the frames meanwhile dropped, and a mode set that takes over half a second
  says how long. And two KMS windows on one card no longer lose each
  other's flip completions: one read off the card by the other window's
  thread woke nothing, and the window waited 100 ms for it, a stutter and
  half the rate under vsync. The MCP port's `process` reports frames shown
  and the longest gap between two.
- **Two KMS windows whose modes change together set them in one commit**,
  where each set held the other output's flips behind it, a hitch on both.
- **A KMS window beside another no longer hitches the first time vsync is
  switched on**: it asked for the display it could not have, and the device
  was rebuilt under both windows for nothing -- 267 ms in the other.
- **A KMS window switching vsync keeps its Vulkan device**: the move between
  the copy and the display path made the surface and the swapchain again
  and rebuilt the device whole, 51 to 134 ms without a frame on black; 10 to
  93 now.
- **A KMS window switching vsync off shows no black frame**: the display
  path's last frame stays on the screen until the copy path's first takes
  its place, where a refresh of black came between them.
- **A KMS window switching vsync on misses no refresh** after the first
  switch, which acquires the display, where it showed nothing for 83 to
  100 ms; switching it off misses one at about one switch in ten, where it
  missed one at every switch. The display path's driver is lent a lease of
  the output, kept across the copy path, rather than a copy of the card's
  descriptor; the new swapchain's first frame is not spaced from the turn
  that switched; and the copy path's frame held for the vblank is shown
  rather than dropped.
- **The MCP port's `shown_gap_ms` says what KMS showed across a vsync
  switch**: the display path's last frames and the copy path's first went
  uncounted, and going to vsync off read 67 ms where the screen showed 33.
- **The MCP port's `process` counts the frames shown on KMS's display
  path** too, by the driver's present stamps, which it stood still for.
- **The MCP port's `window` sets the frame-rate cap** (`fps_cap`, in hertz,
  0 for none) and `state` reports it and the rates offered.
- **640x480 at 60 Hz is set at a computer's timing on an HDMI monitor that
  overscans TV timings**: it is CTA-861's first video format to the pixel,
  and the Samsung here overscanned it.
- **The testbed shows the output's refresh** after the size in its status
  panel.
- **The testbed's `--every-output`** opens a window on every output and on
  each plugged in later, each drawing its own scene and setting its own
  mode; `F10` hides and shows them all.

- **The build tree is grouped by system, and every tree is named for what
  it is built for.** A tree lands under `build/<group>/<tree>/<variant>`,
  the group being the tree's name up to its first dash:
  `build/linux/linux-x86_64-v2/release` where it was `build/linux/release`.
  The trees are `linux-x86_64-v2`, `linux-x86_64-v3`, `linux-x86_64-v4`
  and `linux-arm64`; `win64-gcc-ucrt`, `win64-clang-ucrt` and
  `win64-msvc`; `macos-x86_64`, `macos-arm64` and `macos-universal`, the
  two slices now buildable alone; and `freebsd-x86_64`. A group on the
  command line (`./build.sh linux`, `win64`, `macos`, `freebsd`, with a
  variant or without) builds each of its trees the host can, and says
  which it skipped. The old target names are refused with the new ones.
- **x86-64 Linux has two more trees, `linux-x86_64-v3` (AVX2) and
  `linux-x86_64-v4` (AVX-512)**: the same source for newer processors,
  release builds alone; `linux-x86_64-v2` stays the baseline and the one
  with the checker trees. Their packages are named by the level, as are
  the baseline's (`fenestal-testbed-x86_64-v2.AppImage`, and the same for
  the AppBundles and the Flatpak bundles). **A release's archives are named by
  the tree**: `fenestal-linux-x86_64-v2-<tag>.tar.xz` (was
  `fenestal-linux-<tag>`), with `-v3` and `-v4` beside it, new;
  `fenestal-freebsd-x86_64-<tag>` (was `fenestal-freebsd-<tag>`), and
  `fenestal-macos-universal-<tag>.zip` (was `fenestal-macos-<tag>.zip`).
- **The mingw-w64 build is two trees, one for each compiler**:
  `win64-gcc-ucrt`, by mingw-w64's gcc (release, analyzer and gc), and
  `win64-clang-ucrt`, by llvm-mingw's clang (release, asan, analyzer and
  gc), each under `build/win64/`. `win64-clang-ucrt` adds an
  AddressSanitizer tree and the Clang Static Analyzer's, failing on any
  finding, beside `win64-gcc-ucrt`'s `-fanalyzer`. **A release has a
  Windows archive for each:** `fenestal-win64-clang-ucrt-<tag>.zip`,
  llvm-mingw's, which was `fenestal-win64-<tag>.zip`, and
  `fenestal-win64-gcc-ucrt-<tag>.zip`, new, beside
  `fenestal-win64-msvc-<tag>.zip`. CI builds both, the gcc one with
  Debian's UCRT gcc, which Ubuntu does not ship
  (`.github/mingw-ucrt-gcc.sh`).
- **Fixes the Clang Static Analyzer found.** Freeing the overlay's images
  at teardown no longer depends on `fnl_image_destroy()` taking each off
  the list: one that returned early would have spun there. A frame
  capture asked of a block with no pixels no longer divides by zero,
  `FNL_MCP_WARP` is read once, and the testbed's benchmark panel takes its
  button labels from the same layout as their count.
- **64-bit ARM builds target the Raspberry Pi 4** (`armv8-a+crc`, tuned
  for the Cortex-A72), as x86-64 builds target `x86-64-v2`. `FNL_ARCH`'s
  default is now empty, meaning that baseline for the processor; a value
  is the `-march` of a newer one, with `FNL_TUNE` for `-mtune`, and
  `none` the compiler's own default, which an empty value meant before. A
  clang-cl build is `-O3` and takes `FNL_ARCH` as the others do.
- **KMS with vsync off no longer tears.** The newest frame done before
  each refresh is shown, as vsync off does on Wayland and X11, where the
  copy path flipped each frame at once on a driver that allowed it
  (amdgpu) and tore. Nothing waits; a frame reaches the screen at the
  refresh after it is done, up to a refresh later than the tearing flip
  showed it.
- **A KMS program started on the console puts its VT in graphics mode**
  while it holds the card, and back to text at its close, as Xorg and
  weston do. The console's blinking cursor on another output had held
  one frame in twenty or so a refresh too long on amdgpu, with vsync on or
  off. A crash puts text mode back too, then reaches the handler that was
  there before, on its alternate stack where it had one; SIGINT, SIGTERM
  and SIGHUP do through `install_signal_handlers` or the program's own
  close, and a signal that ends the process by its default action, the
  program having no handler for it, puts it back before it does. A fault
  the program's own handler recovers from, as a JIT's or a garbage
  collector's does, leaves the VT in graphics mode, and the crash handler
  in place. SIGKILL leaves the console blank. While it holds the VT, a
  switch away from it waits for the close.
- **KMS's cursor costs the same whatever the mouse's rate.** Its moves are
  sent at least 2 ms apart, the newest place each time: at a 4 kHz mouse
  the moving thread takes 4.7% of a core where it took 29.3, and at 1 kHz
  some 40% less; the cursor on screen is a millisecond older on average.
- **KMS sets the mode it is switched to with vsync on.** Mesa's display
  path page-flips onto an output it has lit, and amdgpu takes a smaller
  frame's flip, so a switch to another mode of the same output left the
  old mode on the CRTC with the frame in its top left, unscaled, and the
  picture moved at every vsync toggle. The backend now sets the new mode
  as it takes the output back from the old swapchain.
- **KMS's cursor no longer falls behind the mouse.** Its moves are sent
  from a thread of their own, newest place first, where the input thread
  sent one for every report: where the driver made each wait for a vblank
  -- elitebook's amdgpu after a mode change with vsync on -- a 1 kHz mouse
  ran far ahead of the cursor, and keys waited behind it.
- **KMS on FreeBSD and the Raspberry Pi 4 draws its frames into the
  scanout.** A software rasteriser now writes the copy path's buffers
  through a mapping of each (`VK_EXT_external_memory_host`), where it read
  each frame back and the CPU copied it again; V3D, which wants room past
  a buffer's end to import it, now gets it. On fpbox's lavapipe, vsync
  off: 75 fps at a median of 22.3 ms from latch to screen, to 104 at
  16.4. On the Pi 4: 36 fps at 39.5 ms, to 117 at 15.9.
- **KMS's hold keeps a third buffer.** With vsync off, a
  frame done while the last flip is pending is held for the vblank after
  it rather than dropped; a GPU slower than a refresh now has a new frame
  at nearly every vblank (lavapipe: 257 vblanks of 360 before).
- **KMS on FreeBSD hears of monitors and input devices from devd** as they
  come and go, where it looked every two seconds; without devd it still
  does.
- **The exit and the open are shorter.** Vulkan's pipelines are built
  side by side (fpbox's open 238 to 196 ms warm, a cold one on a GTX
  1050 Ti 310 to 171); the pipeline cache is written only where it grew
  (Mesa's Intel driver reorders the same cache each run, and it was
  written at every exit); KMS's copy path makes its readback buffers only
  when a frame reads back (the Pi's open 167 to 134 ms); and the console
  is given back first at KMS's close, with the pointer, without waiting
  for the vblank, the input devices closed beside the card. KMS's exit on
  an HD 630 went from 78 ms to 45 with vsync off, and on fpbox from 61
  to 44.
- **KMS shows the newest frame with vsync off where the flip cannot tear.**
  i915 takes no tearing flip of the copy path's buffers, so with vsync off
  each frame was flipped at the vblank as it came, and the one shown was
  the first done after the vblank before: a refresh old. The newest frame
  done in time is now held for the vblank, the frames drawn meanwhile
  taking its place, as a mailbox does. From a frame's latch to the screen
  on an HD 630 under the default cap: 15.8 ms to 8.0, and with NVIDIA's
  frames copied onto it 15.7 to 4.4. Uncapped, 16.5 to 6.7 and 16.9 to 3.8,
  at a lower rate (495 to 376 fps, 1211 to 1103): two frames a refresh
  are copied into the scanout buffer rather than one. Every driver now
  takes this hold (*KMS with vsync off no longer tears*, above).
- **KMS shows a frame a refresh sooner where a GPU drives the display.**
  The display path kept one frame queued ahead of the screen; each frame
  is now held until the one before it is shown, as on X11, by the
  driver's own wait for the present (`VK_KHR_present_wait`). And a window
  with vsync off -- how one starts -- is paced as a vsynced one wherever
  the present waits for the display anyway, as it always does there, since
  Mesa offers FIFO alone. From a frame's latch to the screen on a Radeon
  760M: 20.8 ms to 4.8 with vsync on, and 32.8 to 4.8 with it off, the
  rate 60 fps and the CPU the same. The frame-rate cap still applies with
  vsync off. The copy path, a GPU that does not drive the output, is
  unchanged.
- **KMS's open does less before the first frame.** An input node that is
  no keyboard, mouse, pad or tablet is known from sysfs and never opened
  (each open and close is a probe of the device, 4 to 8 ms), the atomic
  table is read in a fifth of the ioctls, and a mode set is one commit
  rather than a test and then the commit. On a Radeon 760M the open's
  own work went from 43 to 24 ms; the first frame still comes about 50 ms
  after the call there, which is the driver's plane change.
- **KMS honours vsync off and the frame-rate cap.** With vsync off the
  frames go by the copy path, the newest flipped at each refresh, at the
  rate the cap (`FNL_MAX_FPS`, the titlebar's spin box) allows, as on a
  window server;
  with vsync on they stay on the display path at the refresh. Turning vsync
  on or off moves between the two while the window is open. Where the GPU
  is the card's own it now writes each frame into the scanout buffer
  itself, with no readback and no copy by the CPU: on a Radeon 760M,
  360 fps under the default cap at 6.7% of a core where the readback took
  19.8%, and 2341 fps with no cap.
- **KMS: NVIDIA writes its frames into Intel's scanout buffer.** On a
  laptop whose panel is on Intel's card, the NVIDIA GPU now copies each
  frame into the buffer shown, across the bus, where the CPU used to copy
  it: with vsync on, 5.2% of a core where it took 14.3% (GTX 1050 Ti),
  and 928 fps with no cap where it reached 376.
- **A program sets its icon: `fnl_set_icon()`, the first addition of
  1.1.** One picture at several sizes (`FnlIconImage`, frozen, up to
  `FNL_ICON_IMAGES_MAX` of them, each side to `FNL_ICON_IMAGE_MAX`),
  RGBA with the alpha straight, copied by the call, from any thread. The
  library's titlebar draws it at its left end, before the title -- on KMS
  too, where it is the only place it shows -- and the window server is
  told: Win32's `WM_SETICON`, X11's `_NET_WM_ICON`, Wayland's
  `xdg_toplevel_icon_v1` where the compositor offers it, and the
  application's icon on macOS. Each place takes the smallest picture at
  least its size, or the largest, so a set drawn for 16, 24, 32 and 48 is
  shown pixel for pixel. NULL takes it away. The header and the library
  are 1.1.0; the shared object's new node is `FENESTAL_1_1`, so a program
  that calls it is refused by a 1.0 loader. The testbed sets the brand
  kit's icon, from the kit's new `icon/c/fenestal-icon.h`, and the MCP
  port's `state` says which sizes are set and whether the bar draws it.
- **A Linux release tree makes AppImages, pelf AppBundles and Flatpak
  bundles.** The Linux trees hold the testbed and each demo as
  `<program>-<arch>.AppImage`, `<program>-<arch>.sqfs.AppBundle` and
  `<program>-<arch>.flatpak` beside the program, the arch `x86_64-v2`,
  `x86_64-v3`, `x86_64-v4` or `aarch64`, and the Linux archives carry them in
  `bin/`. `tools/linuxpack.c` makes them from runtimes fetched once and pinned
  and the host's `mksquashfs`, `b3sum` and `flatpak`; a host without a
  format's programs builds as before and says it packed none of it. A
  Flatpak bundle installs `org.freedesktop.Platform` 25.08 from Flathub
  and runs on Wayland, X11 and KMS, every device granted for KMS's input.
- **A FreeBSD release tree makes pelf AppBundles.** `freebsd-x86_64` holds the
  testbed and each demo as `<program>-amd64.sqfs.AppBundle` beside the
  program, and the FreeBSD archive carries them in `bin/`. pelf publishes
  no FreeBSD runtime, so `tools/linuxpack.c` builds pelf 196's from its
  source with a pinned Go, four changes made for FreeBSD, and checks it
  by its SHA-256. A machine running one wants `pkg install
  fusefs-squashfuse squashfs-tools`; with the FUSE module loaded and
  `vfs.usermount=1` it mounts itself, and otherwise extracts itself.
- **The macOS release tree makes each program an app bundle, here as on
  CI.** `build/macos/release/<program>.app` beside the program
  (`tools/macpack.c`), with the icon and the notices in its Resources and
  MoltenVK in its Frameworks where it has a Vulkan scene, signed ad hoc --
  by `codesign` on a Mac, by a pinned `rcodesign` elsewhere; the macOS
  archive takes them as they are.
- **The programs carry the brand kit's icon on every system.** The
  testbed, `fenestal-dev` and each demo have the `.ico` as a resource on
  Windows, the macOS bundles the `.icns`, and the Linux packages the
  hicolor theme at every size, in place of the window `linuxpack` drew.
  On Win32 the window class takes the executable's first icon, so a
  program with an icon of its own shows it in the taskbar and Alt+Tab.
  Inside a Flatpak, a program that names no `FnlInitDesc::app_id` takes
  the sandbox's `FLATPAK_ID`, the name its desktop entry and icon go by.
  The kit itself is made by `tools/mkbrand.c`, in place of the Python
  scripts; the Medium cuts of both faces are vendored for it.
- **An antialiasing mode refused on the turn it is asked for is reported
  once, as none.** `FNL_EVENT_ANTIALIAS` waits for the renderer's answer
  on the mode's images, where it reported the mode and then, a frame later,
  none. A scene target refused outright now reads as none as well, in
  `fnl_antialias()` and the event, as its frames are drawn.
- **The GPU driver's helper is a program.** `fenestal-gpu-driver`, which
  `round --setup` installs on a machine for `FNL_GPU_DRIVER` (the testbed's
  `--gpu-driver=`), is built in every Linux tree from `tools/gpu_driver.c`
  in place of the script `tools/gpu-driver.sh`; its commands, its lines and
  its exit status are the script's. A machine set up by hand takes the
  tree's `fenestal-gpu-driver` where it took the script.
- **Vulkan's readback of a finished frame is ordered after its pass.** On
  the copy path (KMS where the GPU cannot scan out) and for the snapshot
  taken before a GPU move, the copy could read the image while the pass's
  final layout change was still being made; the validation layer reported
  it as a read-after-write hazard. The window's pass now declares the
  dependency.
- **A project that adds this tree with `add_subdirectory` links the shared
  object again on Linux and FreeBSD.** The symbol-version check run after
  that link looked for the headers three directories above itself, which is
  this tree's own `build/<target>/<variant>` and nowhere in a consumer's
  build, and failed it; the build now names the checkout.
- **Vulkan on MoltenVK builds the cover's pipeline within the portability
  subset.** The picture shown through a GPU move was blended by the blend
  constant's alpha, a factor MoltenVK does not offer
  (`constantAlphaColorBlendFactors`); it is blended by its colour now, the
  same weight in each channel.
- **`fnl_set_cursor_image()` shows the image on Windows, macOS and KMS**,
  where it returned false and kept the shape: a cursor of the image's own on
  Win32 (pixel for pixel, as on X11), an `NSCursor` of `w * 120 / scale120`
  points on Cocoa, and the cursor plane on KMS, cropped around the hot spot
  where the image is larger than the plane the driver gives (64 pixels a
  side on some). An image the system will make no cursor of is the shape,
  said once in the log.
- **A signal the program was started ignoring stays ignored.** With
  `FnlInitDesc::install_signal_handlers` the library took SIGINT, SIGTERM
  and SIGHUP whatever they were, so a program under `nohup` quit at the
  hangup it had been told to survive; a disposition that is `SIG_IGN` is now
  left alone.
- **`fnl_is_shown()` is false through a minimize on Windows and macOS**, as
  the header says and as it was on X11; it had kept the last drawn frame's
  answer. The frame rate no longer reads low for a second after the
  restore.
- **`FNL_EVENT_LOST` counts dropped input alone.** A notification that
  found the ring full was counted and then delivered by a later frame
  anyway.
- **`FnlFrameStats::period_ms` is the display period on Wayland too**,
  where it read 0.
- **A resting X11 window is redrawn when the server exposes it.** On a
  server with no compositor, a window uncovered while at rest showed its
  background until something else caused a frame.
- **A Wayland output turned a quarter reports its room the right way up**
  in `FNL_EVENT_OUTPUT` and the titlebar's size list, where the compositor
  gives no bounds.
- **On Windows a key the input method takes is no longer also a key
  event** (`VK_PROCESSKEY`), and a Shift let go while the other is held is
  released with it: Windows sends no key-up for the first of two.
- **A Wayland window maximized beside another monitor reports its own.**
  The grab ring overhangs the neighbour, the compositor puts the surface on
  both, and between two of one scale the library followed the one listed
  first: a window maximized on a 1920-point monitor reported its 3840-point
  neighbour as its output and that output's size. A tie now keeps the output
  followed, and `configure_bounds` larger than that output's mode, which
  mutter sends for the monitor a window's unmaximized place is on, are not
  taken as its room.
- **The MCP port's pointer is in window points on Wayland too.** `state`'s
  `pointer_pt` was the grab ring's width off, and so was a relative
  `pointer` move, so a press aimed by them landed that far inside the
  window: in the scene where it was meant for the ring.
- **The MCP port: input it says failed was not delivered.** A batch the
  window's thread had not taken within two seconds was reported as an error
  and then delivered late, leaving a key or a button down that the port did
  not know to release; it is now withdrawn. A drag given up lets go of its
  modifiers too, a client that only finished asking (the bridge at the end
  of its input) still gets its last answer, a client that stops reading is
  dropped after 30 s, and `text` refuses what would not be typed rather
  than counting it.
- **`FNL_GPU` set to a number below 1 warns** instead of reading as the
  automatic choice with nothing in the log.
- **A retired Vulkan swapchain waits for its last present.** On X11, where
  the device has `VK_EXT`/`VK_KHR_swapchain_maintenance1`, every present is given
  a fence and a swapchain replaced by a resize is destroyed only once the
  presentation engine has signalled it, so a driver that presents from a
  thread of its own -- Mesa's X11 present -- no longer touches an image of a
  swapchain already destroyed: repeated resizes made Xorg log `ShmAttach`
  and `DRI3 FenceFromFD` errors, and no longer do.
- **The titlebar has a frame-rate spin box.** An integer between 0 and 999,
  0 for no cap, typed into or stepped by a wheel notch; it changes the cap a
  window drawn without vsync keeps, where before only `FNL_MAX_FPS` named
  one. While vsync is on the box names the output's refresh instead -- the
  display is the cap -- and is inert, and turning vsync off comes back to
  the cap the box held before. `FNL_TITLEBAR_FPS` (new) leaves it out;
  `FNL_TITLEBAR_ALL` still leaves out everything. The MCP port's controls
  name it `fps`, its number in the row's `label`. The run is 42 points
  wider, so the window's size floor is 686 rather than 644 with the GPU box
  in it.
- **The frame rate cap is 360 when nothing names it**, up from 240, and the
  scene's animation clock runs from the first frame: `F2` stops and starts
  it, where before it started stopped. A window that wants a still one says
  so with `fnl_set_scene_motion(app, false)`.
- **A second window opens after a move to another GPU** of the same renderer.
  `fnl_window_create()` was refused from such a move on, for as long as the
  program ran: on Linux, every move.
- **On KMS a move to a monitor that leaves the bus as it wakes is made once it
  is back**, where the window went back with a warning and kept off that
  monitor's mode from then on.
- **`FNL_MAX_FPS` and `FNL_LATE_LATCH_MS` are read the same in every locale**,
  with a point, where a comma locale made one ignored.
- **A caller's `fnl_overlay_stroke()`, `_elbow()`, `_box()` or gradient with a
  NaN draws within the bound**, as the circle does, and a NaN or negative width
  draws nothing.
- **On X11 a scaled cursor points where it is drawn**, and an HDR monitor's peak
  is read in KMS as CTA-861 codes it.
- **On KMS a paste is what any window of the program copied last**, where it
  was what the window that asked for it had.
- **The GPU list's entries with no figure come after every measured one**, and
  a window that names its renderer opens on that renderer's best entry.
- **The notice of the fonts' authors no longer says what an earlier copy of it
  said.**
- **`FNL_EVENT_IMAGE_LOST` is no longer lost to a full event queue**: one
  dropped in a gap comes after `FNL_EVENT_LOST`, as a clipboard's answer does.
- **TAAU on Vulkan starts its accumulation again after a turn that drew
  nothing**, where it mixed the image of two frames before in under one frame's
  motion vector.
- **The metrics panel's memory figure reads on FreeBSD.**
- **On Windows and Wayland a window given no size opens 1280x720 pixels**, as
  on X11 and the Mac, where it opened that many points: at 150% a default
  window is two thirds as wide as it was. On every backend a default window
  is never narrower than 700 points, the floor its titlebar's controls make.
  A `width_pt` and `height_pt` the caller gives are points as before.
- **The MSVC build links the Visual C++ runtime statically.** Its DLL and its
  programs no longer import `VCRUNTIME140.dll`, and its static archive links
  into a program built with `/MT` or `/MD`.
- **TAAU starts its accumulation again after the window went unseen.** A
  moving scene minimized or covered and brought back was mixed with the image
  from before.
- **Vulkan: a surface with no `_SRGB` format is drawn in an sRGB pair** where
  it offers one, and not in its first, which may be an HDR one.
- **X11: a paste over the size limit no longer leaves an owner sending it in
  pieces waiting**, the property it was read from being deleted.
- **The event echo writes a decimal point in every locale.** A program that
  called `setlocale()` under a comma one echoed lines no reader parsed.
- **A carriage return in `FNL_TEXT_UI` text no longer draws a box.** The
  proportional face has no such glyph, and its `.notdef` was baked in its
  place; the monospaced face's is drawn now, as at the other sizes.
- **The MCP port refuses a request `id` that is no JSON value**, which it had
  given back as it came, in an answer that was then not JSON either.
- **The MCP port's `state` says whether the scene's clock runs**
  (`scene_motion`, as `fnl_scene_motion()`).
- **Vulkan: a scene's `feature_chain` may carry the present id, present
  wait, present id 2, present timing or swapchain maintenance 1 feature
  struct**: the library chains none of its own beside it, where one `sType`
  had then been in the chain twice, and leaves the feature unused where the
  scene's has it off.
- **Vulkan: a window whose present fence does not signal no longer stops the
  render thread or the teardown**: a frame waits for it 100 ms at most, and
  a swapchain's teardown a second.
- **Direct3D 12 binds no descriptor that was never written**, which Resource
  Binding Tier 1 (Haswell and Broadwell) forbids.
- **On Windows a maximized window leaves an auto-hidden taskbar its edge**,
  so the bar comes up; the input method composes nothing while text entry is
  off; and a committed string longer than 255 UTF-16 units arrives whole.
- **On macOS a key the input method takes while composing is no key event**
  (the Return that commits), and no motion is reported from outside the
  window.
- **KMS: an asynchronous flip the atomic commit refuses is tried by the
  legacy ioctl** before vsync is forced.
- **X11's scaled cursor follows the server's bitmap format**, where it took
  every server's for the common one.
- **A consumer's build no longer defines the development harness**: below the
  top level the drive and probe programs, the fetch tools and the source
  checks are not targets, so their names are the consumer's again.
- **A size asked for beside leaving fullscreen or maximized is kept** on
  Wayland and on X11 under a window manager, where the state changes only
  as the server answers: the size is applied once the state is left, and
  dropped if that takes more than a second. It had been dropped always.
- **A logout, restart or shutdown on macOS no longer waits on the program**:
  the session's quit closes every window, and is answered once the program
  has closed its host. Cmd+Q and the Dock's Quit close the front window, as
  before.
- **On Windows the input method's candidate list is placed by the window's
  own coordinates**, beside the caret, where it had been offset by the
  window's place on the screen.
- **KMS: an output that is busy or away no longer spins a core**, and on
  FreeBSD the outputs are probed only when a connector's state changed and
  an input node refused once is not opened again.
- **A wash or a gradient beside an opaque rectangle meets it on the same
  pixel** at a fractional scale. Text and shapes wholly outside the window
  take no room in the frame's streams, so a long line past the edge no
  longer refuses the glyphs after it.
- **The metrics panel takes no samples where the window cannot hold it**,
  and a titlebar list is cut to the rows the window can show.
- **The GPU box's *Recalibrate* measures the other displays when the window
  is next on each**, as the row says, with `FNL_GPU_RANK` unset too; and
  under `FNL_GPU_RANK=calibrate` a move to a display already measured goes
  to its first entry.
- **HDR on Vulkan keeps the picture at its size through a resize drag**,
  where the swapchain image is larger than the window.
- **A KMS start opens on the GPU that owns the output** where the ranking
  measured another reaching it by a copy, as the GPU list orders them, rather
  than on the best rate and then moving. The ranking file marks such a figure
  on a line of its own, which an older library reads as a comment.
- **X11 follows the window manager for the window's life**: one that exits,
  or had exited before the program started, leaves the window moving and
  sizing itself, and one that starts takes it back. Keys let go during
  another program's keyboard grab (Alt+Tab) are no longer held after it;
  with no window manager, the keyboard reaching the window under the pointer
  is reported as the focus; and the window's place is right under a manager
  that nests its frames.
- **Wayland follows a seat or a cursor-shape manager the compositor replaces**:
  a replaced seat had left the window with no input for its life.
- **KMS: on the copy path the pointer no longer costs frames**: its moves no
  longer leave a commit pending that the frame's flip is refused on.
- **Direct3D 12 HDR finds the panel on a hybrid laptop**, whose output is the
  integrated GPU's when the discrete one draws; and a vsync change where the
  swapchain refuses scRGB rebuilds rather than drawing in the wrong format.
- **`fnl_antialias()` reads `FNL_AA_NONE` where the renderer had no room for
  the mode at the scene's size**, with an `FNL_EVENT_ANTIALIAS`, as for a GPU
  that cannot draw it, and the mode comes back at a size that fits; the
  titlebar's box says the same. It had named the mode as drawn.
- **TAAU keeps its history on a reverse-Z scene**: the depth it compares is
  kept in a half-float image beside the history rather than in the history's
  8-bit alpha, which dropped nearly every sample. Two bytes a pixel more for
  each of the two history images.
- **A KMS window opens some 200 ms sooner with a second monitor lit**: the
  outputs are read as the kernel last probed them, and only the one the window
  opens on is probed afresh.
- **Wayland follows a presentation global the compositor replaces**, so the
  frame statistics keep their presentation times.
- **Direct3D 12 HDR draws a caller's picture, and the frame shown across a
  move, at the desktop's SDR white**, where they were at 80 nits.
- **X11 opens without cutting the default cursor on a scaled desktop**, which
  waits for the pointer to enter, and reads a run of window-state changes
  once.
- **KMS: a button's release goes to the window that had its press.** A
  press holds the pointer on its window until the last button is up, as a
  window server's grab does; a window that loses the pointer even so has
  its buttons released. Two mice holding one button are one press, a mouse
  unplugged or a report the kernel dropped releases only that device's
  buttons, and a held button's kernel repeat is no second press. The
  pointer no longer jumps when its window moves to another output, and a
  tablet's pen or puck lifted out of reach, a button held or not, leaves
  it where it was, not in the corner.
- **KMS sends `FNL_EVENT_ENTER` and `FNL_EVENT_LEAVE` as the pointer moves
  between windows on two outputs**, so a titlebar button lit in one window
  goes dark as the pointer leaves for the other; a window alone on the
  display still gets neither. The keyboard follows the pointer, also into
  a window an MCP client moves it to, and leaves a window whose output has
  gone for one still shown.
- **KMS: a monitor swapped behind a KVM switch or a refused mode no longer
  leaves a window on an output that has gone**, and an EDID longer than
  eight blocks is read rather than taken for none. A hotplug probes only
  the connector it names, not every monitor. A DisplayPort link that fails
  its training (i915) has its mode set again rather than staying black, and
  HDR is found in an HDMI 2.1 sink's later extension blocks. Two windows
  setting their modes together no longer both choose the same CRTC.
- **KMS puts the console back in text mode when a program ends without
  `fnl_shutdown()`**, by `exit()` from a callback or a `main` that returns,
  and when it dies of SIGIO, SIGPWR or SIGSTKFLT (Linux) or SIGEMT, or of
  a sanitizer's report in a checker build. Keys typed on a keyboard it could
  not take are let go then, not run by the shell, and a crash handler set
  over the library's that calls it back no longer loops after a second
  `fnl_init()`. A program run as a background job is no longer stopped at
  exit with the keyboards still taken, and an abort is no longer taken for
  a crash its handler recovered from.
- **KMS's GPU driver helper runs with a fixed `PATH` and its signals at
  their defaults** through `sudo` as well as directly, whatever the caller's
  environment or ignored `SIGCHLD`, and a `sudo` rule missing is named as
  the likely cause of its failure.
- **KMS: a frame held for the vblank is not lost to a busy CRTC**, and a
  frame that sets a mode is shown at once with vsync off. Vsync switched on
  mid-frame no longer loses a flip's completion.
- **KMS tells an HDR output what it shows in the mode set's own commit**,
  not in up to three commits before it, each of which a driver may make a
  resync of the monitor, and takes the statement away before the console is
  put back at the close. An HDR window kept on the copy path keeps it across
  a vsync change, rather than taking the display and letting it go again.
- **KMS: a monitor back with other modes from the same EDID -- a link
  trained down -- is plugged in again at once**, with the modes it now
  offers, rather than taken for another monitor once it had been away its
  time. A window left with no output to show on takes the one another
  window frees by closing or moving. A uevent for a connector's property
  (content protection, a privacy screen) probes no monitor, and without a
  uevent socket the outputs are looked at again every two seconds, a
  monitor probed only where something changed, as on FreeBSD without devd
  -- where the program's own mode set no longer has the next look probe
  them all.
- **KMS: a key held on one keyboard stays held** when another keyboard is
  pulled or drops events, and the console's Caps Lock and Num Lock lights
  are put back at the close. A pointer refused by one CRTC is asked of the
  next afresh, and a pointer hidden while its output is dark stays hidden.
  A tablet that reports no range is no longer taken for one.
- **KMS: a window whose close was asked for no longer takes the pointer
  and keyboard** while it waits for `fnl_shutdown()`; they go to a window
  still open. On the display path a 1080p30 mode is no longer shown as
  1080i60, which Vulkan names alike.
- **KMS: a mode set or a frame failing on one output no longer holds the
  other window's frames** waiting behind it for seconds, and a console cloned
  onto two outputs of one CRTC is put back on both at the close. A captured
  tablet moves the pointer as far as an uncaptured one, at the desktop's
  scale. Where the display path's driver was lent the card's descriptor
  rather than a lease, a second window opening waits for the first to let
  the display go before it shows a frame, rather than share the driver's
  event queue.

## 1.0.0

The API and the ABI are stable from this release: `fenestal.h` *stability*
is the promise, only additions are made within 1.x, the shared object's
symbols are versioned (`FENESTAL_1_0`) and its soname is `libfenestal.so.1`.
The changes below are against 0.9; some are source-breaking. HDR is marked
experimental in the header: no panel has shown it yet.

- **The pointer can be a picture of the caller's.** `fnl_set_cursor_image()`
  takes straight RGBA, a hotspot and the scale it was drawn for, and puts it
  where `fnl_set_cursor()`'s shape would be; NULL puts the shape back. It
  returns whether the backend shows it: Wayland with `wp_cursor_shape_v1`,
  X11 with RENDER; KMS, Win32 and Cocoa keep the shape. The testbed's
  `--cursor-image` sets one.
- **A drag on a Cocoa window's titlebar ends with a release.** AppKit's drag
  keeps the mouse-up from the view, so the caller's press stayed held until
  the pointer next moved; the release is now posted as the drag returns, as a
  resize's already was.
- **A positioned Cocoa window is sized for the screen its position lands on**,
  as Win32 sizes for the point's monitor, and not for the main screen.
- **KMS drops a held accent when the focus moves to another window**, as X11
  and Wayland do, and reads its buttons back after a dropped input report or
  a device that went: a press whose release the kernel lost is released
  rather than held for good.
- **KMS stamps input latency on the focused window**, not on the window its
  pump happens to run, as the other backends do.
- **A second run with no callbacks has none.** `fnl_start(app, NULL)` -- and
  so the second `fnl_run()` after one has returned -- clears the callbacks
  the first run was given; it kept them, and could call a `ud` the caller had
  released.
- **`fnl_text_elide()` works in place.** With `dst` the same buffer as
  `src`, as its comment promised, the string is elided rather than emptied;
  it was cleared before it was read.
- **The speaker keys are named on every backend.** `FNL_KEY_VOLUME_DOWN`,
  `FNL_KEY_VOLUME_UP` and `FNL_KEY_MUTE` come from the evdev key codes KMS,
  Wayland and X11 share, from Win32's E0 scancodes, and from Cocoa's
  system-defined media-key events, rather than being `FNL_KEY_UNKNOWN`;
  `fnl_key_name()` prints them and `fnl_key_from_name()` reads them back.
- **A scene-motion vector that is not finite is taken as zero.**
  `fnl_set_scene_motion_px()` now stores 0 for a NaN or infinite component:
  compared with `==` in the draw state, either kept the window from ever
  coming to rest, and the TAAU resolve reprojected by it.
- **A Cocoa window closed with a fullscreen toggle still owed** no longer
  leaves the run loop a delegate to call on freed state: the pending settle
  is cancelled with the window.
- **X11: a window opened with `positioned` is placed from the primary
  output's corner**, as the header says, and told to the window manager as the
  user's choice (`USPosition`), so it is kept; before, the root's origin was
  taken and the manager free to place it anyway.
- **The titlebar's antialiasing is one drop-down, and vsync has a checkbox.**
  The `FSAA`, `MLAA` and `TAAU` checkboxes are a single box, `No AA` first,
  since the three exclude each other; a `VSync` checkbox drives
  `fnl_set_vsync()`. The run is narrower, so the size floor is lower.
  `FNL_TITLEBAR_VSYNC` (new) leaves the vsync box out and `FNL_TITLEBAR_ALL`
  still leaves out everything; a program that named every other control to
  leave them out now names this one too. The MCP port's controls are
  `vsync`, `fs_upsample` and `aa`, with the rows `aa_row`.
- **Wayland: a smooth-only wheel scrolls after a notched one has been seen**:
  a notch's `axis_discrete` count is delivered less the smooth parts that
  already gave it, where the parts were dropped for the rest of the process
  once any count had come.
- **Vsync is off by default, and the frame rate is capped at 240.** A window
  presents on the fastest mode its surface offers until `fnl_set_vsync(app,
  true)` or `FNL_VSYNC=1` asks for the display's pace, on every backend and
  renderer; its frames wait for 1/240 s since the last one, where nothing
  paced them before. `FNL_MAX_FPS` names another figure and `0` none, which is
  how the testbed's `--no-vsync` and `fenestal-dev pace --no-vsync` draw flat
  out. The testbed gains `--vsync`.
- **A clipboard answer survives an event overflow**: the
  `FNL_EVENT_CLIPBOARD` dropped with the rest of a gap is delivered after
  `FNL_EVENT_LOST`, once the queue is drained, where a program had to ask
  again.
- **A second window on Vulkan lists the host's GPUs**, so the window left
  when the first closes can move to another of them.
- **Direct3D 12: a live `fnl_set_vsync()` moves the swapchain's tearing
  flag.** DXGI refuses a resize that adds or removes it, so the swapchain is
  made again at the new flags: vsync off can tear, and vsync on no longer
  pays for the flag.
- **Towards 1.0: the API and the ABI baseline** (docs/api-1.0-plan.md).
  Source-breaking, as any 0.x release may be:
  - `FnlInitDesc::late_latch_fixed`, `scale_override120` and `gpu_index`, and
    `FnlWindowDesc::scale_override120` and `gpu_index`, are gone; the
    behaviour is the environment's -- `FNL_LATE_LATCH_MS`, `FNL_SCALE120`
    and a number in `FNL_GPU` -- and a second window takes the same.
  - `FnlInitDesc` gains `app_id` and `app_name` (the program's identity to
    the desktop), `x_pt`, `y_pt` and `positioned`, and `vulkan_setup`;
    `FnlWindowDesc` gains `positioned`, so 0/0 is a position.
  - `FnlVulkanSetup` (fnl_vulkan.h): an API version, instance and device
    extensions, core features and a feature chain for the scene. The Vulkan
    instance is made at the highest version the loader has, up to 1.4, and
    `FnlVulkanGpu::api_version` says what the device was made for.
    `VK_EXT_memory_budget` is now enabled where the device offers it, which
    the metrics panel's VRAM figure needed.
  - `FnlBackend` and `fnl_backend()`; `FNL_EVENT_OUTPUT_LIST` and
    `FnlOutputListEvent` for a monitor plugged in or out.
  - `FnlMode` is an anonymous typedef.
  - `fnl_init()` and `fnl_window_create()` accept a header whose minor is not
    above the library's (below 1.0 the minor had to match).
  - `fenestal.map` names every function in `FENESTAL_1_0`; the ABI baselines
    are `tools/abi/fenestal-1*`.
  - The ABI dump now names every public field, constant and event payload
    (it had missed three `FnlInitDesc` fields), `tools/check-abidump`
    fails the build when it misses one again, `tools/abi/types.c` pins field
    types and prototypes, `tools/abi/check.cmake` allows only additions from
    1.0, and `tools/check-version-map` checks `fenestal.map` and the shared
    object's symbol versions.
- **One macOS target.** `./build.sh macos` builds both processors' slices
  into `build/macos-x86_64` and `build/macos-arm64` and joins them with
  `lipo` into `build/macos/<variant>`; `macos-arm64` and `macos-universal`
  are gone, and `build/macos` is the universal tree the harness drives.
- **Performance and latency.** The scene fetch takes nine taps instead of
  sixteen when it stretches and one when it copies (1:1 under MSAA or TAAU);
  TAAU's resolve ping-pongs two images instead of copying into a history, and
  now mixes in the frame before it (Vulkan; Direct3D 12 and Metal keep the
  copy); a caller image's upload and destroy no longer drain the queue
  (Vulkan); KMS's cursor moves on the display path no longer hold the input
  thread for a vblank; the atlas is decoded on a thread while the renderer is
  made; `fnl_text_elide()` is one pass; Metal keeps two drawables, not three.
  Second round: Direct3D 12 and Metal resolve TAAU into a per-slot image
  too (no copy); the window's depth is not cleared under an offscreen scene;
  the shape shader skips the distance and the ramp inside a filled box, takes
  one arm for a plain line and rejects before the root; the text shader has no
  `pow`; the Vulkan loader and its drivers are scanned on a thread while the
  window opens; an excess primitive is refused before its colour is converted.
  Third round: a re-record waits for the frame that last drew the image, not
  the newest frame, once the swapchain has more images than frame slots
  (Vulkan); a resize with an antialiased scene waits for this window's frames
  and not the whole queue (Vulkan); a post or a deadline that lands in the
  late-latch hold is run before the frame is latched, not a display period
  after it; `fnl_invalidate()` wakes the render thread only from its rest
  wait; the render thread's timers carry no slack (Linux); the width memo
  keys on the size, and text measure and elide look each glyph up once, not
  once a scale, and compare instead of dividing; a wash after a rect no
  longer flushes the rects; Metal's MLAA pass does not clear a depth nothing
  reads; Vulkan keeps 32 caller-image uploads in flight, not 8.
  Fourth: Direct3D 12 uploads a caller's image without a drain and lets a
  destroyed one go on the fence, as Vulkan does; its depth is transitioned to
  the state the resolve's shader read wants; its MLAA and TAAU images and
  Metal's are not cleared before a covering triangle overwrites them; the
  fetch passes keep one topology; Direct3D 12 and Metal take the atlas
  decoded ahead, and a new scale's is decoded while the renderer drains; the
  gradient's axis is worked out per vertex, and the veil is a filled box;
  Vulkan's TAAU histories are laid out without a drain; KMS's flip wait no
  longer holds the event lock across its poll, the cursor and frame signals
  go out after their unlock, and an evdev report takes one clock read; X11
  reports a held accent only when it moves; Wayland's key repeat keeps its
  period; the Win32 raw-input thread runs one step above normal.
  Fifth, the open path, now measured by `fenestal-dev open`: Direct3D 12
  asks each adapter once whether it draws, not three times, and ranks them
  without a device of its own (schenker's Windows, a window to its first
  frame: 516 to 233 ms on the Intel GPU, about 1 s to 0.5 s on the NVIDIA
  one); its pipeline states, and Metal's shader stages and states, are built
  side by side; a Direct3D 12 swapchain is made at the size its buffers are
  to be and not resized to it at once; the glyph table is decoded while the
  loader is scanned; Cocoa tells the input method of a move or a resize only
  when text input is on, and works out a mouse move's point once.
  Sixth: a Vulkan rebuild, a scale change, a cover's upload and a snap
  buffer's growth wait for this window's frames rather than the host's
  queue, and a one-shot waits its own fence, so one window no longer stalls
  another's frames while it does them; an X11 move-only configure publishes
  the output alone, not the size and the monitor list, for each step of a
  drag; the HDR encode pass loads with `DONT_CARE`, its covering triangle
  being every pixel; an unchanged refresh rate no longer bumps the display's
  generation; and the titlebar's output box takes the backend's list once a
  frame instead of twice.
- **KMS.** A pointer move of a shape already on the cursor plane is the
  legacy `DRM_IOCTL_MODE_CURSOR` MOVE on the display path, not a synchronous
  atomic commit (its motion is 8 ms old, mean, against 17; the frame the
  latch reads it for is shown 23 ms after the event against 39); every node
  of `/dev/input` that reports none of `EV_KEY`, `EV_REL` and `EV_ABS` is
  no longer opened and closed at each window (a warm open 230 to 129 ms, the
  exit 166 to 100 ms); the exit closes its devices from three threads at
  once, and skips the frame it used to put on the output a moment before
  the console's own came back. The copy path's present no longer counts its
  readback and copy as the display's block, so the late latch holds against
  the display: 60.0 fps with a p99 of 16.9 ms against 58.5 and 33. And the
  copy's frame reaches the scanout buffer by `memcpy` where both sides are
  8-bit BGRA (one call a frame), not a per-pixel gather: its present 9.4 to
  13.9 ms to 6.9, and the process 34% of a core to 17.
- **A KMS window opens on the GPU that owns its output.** A GPU whose frames
  another device's display would have to copy is ranked below one that draws
  straight into what the display scans out, whatever its frame rate: on
  schenker the window now opens on the HD 630 at 6.5 % of a core and a 0.22 ms
  present, where the GTX 1050 Ti (which cannot drive that panel) took 17 % and
  a 6.9 to 12.8 ms copy. `FNL_GPU` and `--gpu` still name one.
- **`fenestal-dev open`.** What a window costs from `fnl_init()` to its
  first frame, the cold open of a process and the warm ones after it, and
  the shutdown, on every backend and renderer the tree builds.
- **An MCP server inside the program, for an agent to drive the window.**
  `FNL_MCP=1` in the environment (or `FNL_MCP=<socket path>`; `0`, `false`,
  `off` and `no` are off, any other word refused) opens a Model Context
  Protocol server on a local socket, `$XDG_RUNTIME_DIR/fenestal-<pid>.sock`
  by default, speaking the stdio transport's framing, batches included
  (`socat - UNIX-CONNECT:<path>` bridges it). Tools: `state` (with the GPU,
  output and mode lists, title, clipboard and composition), `process` (the
  process's CPU, memory and frames), `events` (the
  event echo's lines, the newest 256, `until` a text), `key` (names listed
  in its schema, aliases, repeat, modifiers), `text` (paced to the queue,
  counted), `pointer` (click, drag, relative for a captured pointer,
  modifiers; KMS's cursor follows it), `capture` (a compressed PNG, `region`
  crop, a move waited out), `controls` (the titlebar's rectangles), `log`
  (the warnings and errors the library logged, with their level), `window`
  (fullscreen, antialias, GPU, mode, ...) and, in Debug trees, `fault`. Off
  unless asked for; one client at a time, and what a client left pressed is
  released when it goes. No API changes -- `FnlBackendVtbl` gains
  `pointer_warp`; on Windows a consumer now links `ws2_32` as well, for the
  socket, which `fenestal::static` carries. `fenestal-mcp`, built in every
  tree, is a socat for where there is none. `FNL_MCP_WARP=1` puts the real
  cursor where the port's pointer goes under X11, Win32 and Cocoa, and under
  Wayland where the compositor has `wp_pointer_warp_v1`. DESIGN
  *Driven from inside*.

- **OpenGL is gone.** The renderer, `fnl_gl.h` (`fnl_gl_proc()`,
  `fnl_gl_version()`, `fnl_gl_scene_layout()`, `fnl_gl_scene_framebuffer()`),
  `FNL_RENDERER=gl` and the GL scenes of the testbed, the examples and the
  `texture` demo are removed. `FnlRenderer` is renumbered: `FNL_RENDERER_
  OPENGL` is gone, `FNL_RENDERER_D3D12` is 2 and `FNL_RENDERER_METAL` is 3.
  Linux and FreeBSD builds draw with Vulkan alone; macOS has Metal and
  Vulkan, Windows Direct3D 12 and Vulkan. The ABI baselines are renamed to
  match (`fenestal-1-metal-vulkan`).

- **The MSVC tree builds on Linux too, and so does FreeBSD's.** Both are
  trees for a system this one is not; neither needs that system to be
  compiled. `./build.sh win64-msvc` takes clang-cl, `lld-link`, `llvm-lib`,
  `llvm-rc` and `llvm-mt` against the MSVC CRT and the Windows SDK, which
  `tools/msvc_sdk --fetch` splats once through xwin; `./build.sh
  freebsd` takes clang-21 and `ld.lld` against a FreeBSD sysroot that
  `tools/freebsd_sysroot --fetch` unpacks once from the 15.1 release.
  Cross-compiled, the FreeBSD tree takes `release` and `gc`, its sysroot
  having no sanitizer runtime.

- **The Windows mingw tree finds llvm-mingw where CI and a machine keep
  it**, `/opt/llvm-mingw` and `~/.local/opt/llvm-mingw`, so that
  `FNL_MINGW_PREFIX` is no longer needed on a machine that has the UCRT
  release unpacked there.

- **Overlay images: drawn at the rectangle asked for, and the image calls
  are the render thread's.** A picture whose rectangle runs past the window
  is no longer squashed into the visible part; the rasteriser cuts it.
  `fnl_image_supported()` answers false, and `fnl_image_destroy()` refuses
  with a line, away from that thread; `fnl_image_create()` already did.

- **Vulkan: `fnl_vulkan_queue_submit()` and `fnl_vulkan_queue_wait_idle()`.**
  The shared queue is one for every window on the host, so a scene's own
  submit races another window's render thread. These take the lock the
  library takes for its own submits and presents; `fnl_vulkan_gpu()`'s
  thread rules apply. The export baselines in `tools/abi/` gain the two
  names.

- **The keyboard and the modifiers, on a bare KMS output.** Shift, Control,
  Alt, Super, Caps Lock, Num Lock and AltGr are read from the layout's
  keysyms, per group, so `ctrl:nocaps` makes Caps Lock a Control and
  `grp:alts_toggle` no longer switches group on every Alt press.

- **Demos: the light is scaled to SDR white.** The cube demos multiply their
  light by `FnlFrame::color.sdr_scale`, so they are no longer too dark on
  an scRGB output.

- **The MSVC tree builds without LTO**, as the clang-mingw one does. The
  static archive is made of the objects themselves: MSVC's `/GL` objects link
  only with the same `cl`, and lld's MinGW driver, whose partial link is
  binutils' ld, cannot run LLVM's LTO. The DLL is slower for it.

- **The ABI check covers the Metal and Direct3D 12 interop structs.**
  `tools/abidump` now dumps `FnlMetalGpu`, `FnlMetalSceneLayout`,
  `FnlMetalScene`, `FnlD3D12Gpu`, `FnlD3D12SceneLayout` and `FnlD3D12Scene`,
  and the layout baseline is keyed by the renderer set (`fenestal-1`,
  `-d3d12`, `-d3d12-vulkan`, `-metal`), so a build is held to the interop
  headers it has and to nothing it has not.

- **Win32: the process's raw mouse registration is the host's.** With
  several windows, a second window's open no longer points the one
  registration away from the first window's capture, and the program's own
  registration is put back when no window wants it.

- **Cocoa: every request-drain entry holds an autorelease pool**, and so
  does `wake_cb()`'s drain loop for each window it serves. The drain runs
  after `cocoa_pump()`'s pool has been popped, and `fnl_init()` and
  `fnl_window_create()` call some of these entries outside one, so what
  AppKit autoreleases there is no longer left for the frame.

- **Win32: the raw input thread is the host's at every use.** A second
  window's open that starts it no longer leaves the first window's capture
  forwarding through a null thread, and a registration list that cannot be
  read no longer hands a dead window back to the program as its own.

- **Win32: the IME's candidate list is placed at the caret** -- screen
  coordinates, which is the space that form takes -- a maximize is refused
  while fullscreen (as Cocoa refuses it), and a minimize keeps the
  maximized state it interrupts. **Cocoa** applies a maximize asked during
  a fullscreen animation when the animation ends, and has the IME re-ask
  when the window moves or resizes.

- **`fnl_present_mode()` reads only App's atomics**, so calling it from
  another thread while a renderer is built or moved no longer reads the
  render thread's state. A window created while a GPU move lands is refused
  before the host's renderer is read, so it can no longer be built on the one
  the move leaves; a window owed a renderer no longer crashes `fnl_start()`,
  and a hand-asked recalibration waits until the host is one window again.

- **TAAU samples the scene's depth through a NEAREST sampler**, which a
  depth format without linear filtering requires, and Vulkan's device
  handle is taken only from a successful `vkCreateDevice`.

- **Wayland commits the window's own surface for a configure's ack and for
  a captured pointer's cursor hint after a move**, where the frames are in
  a subsurface and only a size change used to commit it; and a size asked
  while another request is pending keeps the size the compositor still
  believes.

- **Direct3D 12 releases the HDR probe's output on every path** and skips
  its occlusion test while the shown waiter is inside the swapchain;
  Metal no longer treats `NotPermitted` as a device gone.

- **X11: the SYNC counter's query is sent at the length the server's
  request is** -- the value struct the create and set requests take made it
  four bytes too long, so the server refused it, the counter was never
  advertised, and no manager's resize waited for a frame. A publish a sync
  request is owed is also made before the pump sleeps, and the paste answer
  rotates through four properties, so a given-up owner's late chunk cannot
  land on the next request's.

- **A text wrap cuts only at a whole character**, and a right or middle
  press puts an open drop-down away as a left one does. X11's key names
  fall back to the evdev subtraction for a key its keymap file does not
  name, and examples guard a frame's target before indexing a scene table.

- **KMS: one event queue, one reader.** A poll and the read it licenses
  are serialized across the host's windows, and a completion is routed
  through the host's own flip list rather than the registry the main
  thread frees; a CRTC the open guessed is not taken when another output
  drives it; a completion that never comes no longer freezes an unvsynced
  copy path; a busy CRTC at a mode set is retried rather than refused; the
  atomic cursor plane is used only when every property it names exists;
  and the copy path's row conversion is one loop a format.

- **Build and tools:** a lent font bake must have passed verifyfont as it
  stands now; dxc is fetched only for a renderer set that has Direct3D 12;
  `check-layering` walks every source directory and fails on one no
  ALLOWED entry names; CI's release waits for the linter; a mingw tree without
  objdump says the Universal CRT check is not made; and CLAUDE.md's claim
  about a Mac's sweep now says what build.sh does.

- **The copy path sets its mode on a CRTC chosen at that moment.** The
  open's guess could take a CRTC another output was lit on, or leave the
  display driver's CRTC scanning out the same pair; the CRTC is chosen
  under a host lock (what drives the connector now, else one the kernel
  shows unlit), the flips follow it, and a CRTC still showing the retired
  pair is darkened before the pair is released. The connector's property
  ids are resolved once, so the cursor's CRTC probe and the HDR statement
  no longer walk every property, and the outputs the windows hold are a
  host mask rather than a walk of the window registry from any thread.

- **Vulkan: a TAAU resize builds the scene target once**, with its depth
  resident when the mode is on, and the single-sampled pass stores the depth
  only where TAAU reads it.

- **X11: the SYNC counter is advertised only once the server confirmed
  it**, and the opening cursor costs no round trip at 100% (the font's own
  glyph cursor) and one readback rather than two for a scaled shape.

- **A window is refused while a GPU move is landing**, and `on_overlay`'s
  frame carries the scene's jitter, with `target` documented for MLAA at
  the window's own size. The GPU ranking derives again when the GPU list
  changes with no display fact, a running calibration reads the display
  only when a publish moved it, the period line prints the display wait as
  a fifth part, and the invalidation deadline is read under its lock.

- **Win32: a DPI change publishes when no resize follows it**, a window's
  `x_pt`/`y_pt` open at the density they are, fullscreen follows a display
  change, a capture that cannot be taken leaves the previous one alone,
  and a wheel step is suppressed as a raw echo only while the raw mouse is
  the window's.

- **A gradient runs along the axis it names, at any angle.** The ramp's
  extent was the diagonal's projection onto the axis -- zero on a square at
  45° and its reverse, which painted those flat, and short at most oblique
  angles -- and it is the rectangle's own extent now. The first colour is at
  the corner the axis enters by.

- **`fnl_image_create()` works in the first `on_gpu_created`**, which is
  where its header has always said it belongs: that call is delivered on
  the main thread before the window's render thread exists. It is refused
  only from a thread that is not the window's.

- **`fnl_titlebar_reserve()` records a reservation only when it grants
  one.** A call told there was no room -- before the first frame, in
  fullscreen, beside a caller's own bar -- no longer leaves a strip the
  pump's hit test takes presses from, over a rectangle the caller was told
  it did not own.

- **A smaller `FnlWindowDesc` from an older caller is accepted and
  defaulted**, as `FnlInitDesc`'s note promises; every size but this build's
  own was refused before.

- **The temporal accumulation's clamp is the 3x3 neighbourhood its design
  names**, so a diagonal edge keeps its history; the jitter is stated at
  `+ jitter` in the shader, the demos and the header alike, the sign the
  resolve samples at.

- **A KMS page-flip completion belongs to the window that flipped.** With
  two windows on the card, one window's mode set no longer swallows the
  other's completion, and a mode set that was transiently refused is tried
  again instead of blanking the window for its life.

- **An image destroyed in the frame that recorded it** no longer leaves
  that recording to be resubmitted after the renderers have let the
  image's device object go -- the next recording is made afresh; the
  testbed's picture is freed in the overlay phase. The
  IMAGE_LOST event, the compose length's freshness, Win32's composition
  reporting and X11's repeat release are documented as the code behaves.

- **`fnl_overlay_gradient()` fills its rectangle and nothing else.** The
  gradient's quad was grown by its angle taken as a radius, so it painted a
  halo beyond the rectangle. The rectangle is now the whole primitive.

- **The temporal resolve samples where the jitter put the picture.** It read
  `- jitter` where the caller offsets by `+ jitter`, so the resolved picture
  moved by twice the jitter instead of standing still and moving edges were
  mixed across that phase; TAAU's output is sharper for it.

- **A calibration measures only frames the window shows.** With
  `FNL_GPU_RANK=calibrate` (or the box's last row) and the window covered,
  minimized or not drawing, no figure is taken from stale means, and a
  calibration that cannot draw for 30 s -- or one whose move or listing never
  settles -- ends with what it measured and gives the window's input back.

- **`fnl_result_str()` leaves `fnl_last_error()`'s text alone**, so a caller
  may print both in one call in either argument order; and
  `fnl_overlay_flush()` is stated for rectangles and strokes, glyphs being
  one draw for the frame, issued last.

- **The Direct3D 12 and Metal scene layouts are the render thread's**, as
  Vulkan's already were: both read the renderer's state, which a device loss
  or a move to another renderer frees under any other thread.
  `fnl_d3d12_scene_layout()` and `fnl_metal_scene_layout()` return false off
  that thread, and from the callbacks as the GPU handles do.

- **FreeBSD.** A native `freebsd` target: Wayland, X11 and KMS, drawn with
  Vulkan. The KMS backend's DRM headers come from libdrm, its
  input from FreeBSD's evdev, and the event loop is `poll()` and a pipe.
- **Windows: the Universal CRT, and MSVC.** The `win64` mingw tree now
  links the UCRT and not msvcrt.dll, and refuses a compiler that targets
  msvcrt. A native `win64-msvc` target builds the same library and
  programs with cl.exe; its static archive keeps its internal symbols
  global, and the DLL exports the API alone as before.
- **macOS universal.** `./build.sh macos` builds both processors' slices
  and joins every library and program with `lipo` into
  `build/macos/<variant>`.
- **HDR, and the colour of the window in the API.** `FnlInitDesc::want_color`
  asks for an extended-linear or PQ output, `FNL_COLOR` in the environment
  names one that is taken or fails, and `FnlFrame::color` /
  `fnl_output_color()` / `FNL_EVENT_COLOR` say what the output is: the space,
  the target's unit for SDR white (`sdr_scale`, 1.0 everywhere but a scRGB
  swapchain) and how far above it the output goes (`peak`). A scene writes
  linear light as it always did and multiplies by `sdr_scale`; the pipelines
  it builds are the formats `fnl_*_scene_layout()` reports, which are float on
  an HDR output. Direct3D 12 presents scRGB where the display is in an
  advanced colour mode, Metal the layer's extended range, Vulkan 10-bit PQ
  where the surface offers it, and KMS 10-bit PQ through its copy path where
  the connector's EDID carries the HDR metadata block, encoding in a last
  pass (`encode.frag`) so that nothing blends in PQ code values, and telling
  a KMS connector in `HDR_OUTPUT_METADATA` and `Colorspace` what it shows.
  X11 presents SDR.
  The testbed's `--colour=<srgb|linear|pq>` sets it, and its
  grey ramp climbs above SDR white on an HDR output.

- The baked text ladder gains **175%** (210 in 120ths): the one standard rung
  between 100% and 200% that was missing, where a 200% atlas left the glyphs a
  tenth of a point wide of the pen steps the layout computes.

- **X11's pointer is the surface scale's size**: the core cursor font's glyphs
  are rendered and scaled to the scale in force, where they stayed 16 pixels
  on a 2x desktop.

- Every text size now draws every code point the bundled Ubuntu faces carry.
  `FNL_TEXT_LARGE` was baked for space, the digits and `F`, `P` and `S`
  alone, so a string set in it -- `fnl_overlay_text()` at that size, which the
  API reference's hello example did -- drew U+FFFD (`�`) for every other
  character. Only a code point no bundled face maps -- CJK, emoji, arrows --
  is drawn as U+FFFD now. The baked font grows from 0.96 MB to 3.1 MB, and
  decoding an atlas on a display-scale change costs about three times as
  much.

- `fnl_text_wrap()` puts `'\n'` between its lines, and overlay text draws one
  line per call: a buffer drawn whole sets U+FFFD at each break. The hello
  example now draws its wrapped buffer line by line, and the call's comment
  says so.

- `fnl_is_closing()` says whether a close has been asked for a window, by the
  window server or by `fnl_quit()`. A program with several windows needs it:
  the window's `FNL_EVENT_CLOSE` is read on its render thread, and that is the
  thread the close stops, so the event can be missed where the query cannot.
  The window is still the caller's to give back with `fnl_shutdown()`.

- The testbed's second window shows a scene of its **own** from the start --
  a different picture entirely, the demos' turning cube drawn where the first
  draws the test pattern -- rather than a mirror of the first; F12 still
  cycles own, mirror and join. Closing it with its close button now hides it,
  as F10 does, rather than leaving it on screen with its last frame while its
  render thread is already stopped; F10 shows it again.

- `fnl_window_create()` opens a second window on **macOS** too: one
  `NSApplication`, one wakeup and one application delegate serving every
  window, each with its own NSWindow, layer, delegate and render thread, and
  each event dispatched to the window AppKit names in it. A window the caller
  placed (`x_pt`/`y_pt`) now opens there rather than centred, so two windows do
  not cover one another. Metal's compiled-shader table is the device's, so two
  windows never share a function compiled for another.

- `fnl_window_create()` opens a second window on **Wayland** too: one
  `wl_display` and one seat serve every window, and the seat's keyboard,
  pointer, clipboard and input method are routed to the window the events name
  or the focus is on. The clipboard and the input method are the program's, so
  either window may copy and either may paste, and text composes for the
  window with the keyboard.

- The testbed's second window is shown and hidden with **F10**, and **F12**
  cycles what it draws: a **mirror** of the first window, a **join** (one
  shared canvas split across both windows, the star and the sweep crossing
  the seam), or a scene of its **own** (the second window draws the scene
  shader's other scene -- a different picture entirely -- on its own canvas).
  The library needed no change -- each window was already a picture of its own
  on one renderer -- and the pinned `ScenePush` grew a `canvas`/`origin`/
  `tint`/`time_bias` view that every renderer and both geometry shaders now
  read. It is an application showing what three windows on one host can draw,
  so nothing a consumer links against moved.
- X11's graphics connection is the host's, not each window's. A window opened
  and closed no longer disconnects the connection the Vulkan presentation
  engine is bound to: Mesa's X11 WSI keeps XFixes state keyed by the
  `xcb_connection_t *`, and one destroyed and rebuilt at the same address drew
  X errors and a bogus allocation from it. The pump's connection stays the
  window's.
- The testbed's scene pointer and its overlay's motion, help, crosshair and
  shapes flags are atomic: two windows' render threads both touch them.
- `FnlFrame::jitter_x` and `jitter_y` reach `on_record` as the frame's TAAU
  subpixel offset, as documented, in every renderer. They were zero before, so
  a caller that shifted its projection by them drew without the accumulation.
- KMS opens a second window on a free output: `fnl_window_create()` on KMS
  takes the next output no other window holds, at its preferred mode, and one
  seat is routed by the pointer over the outputs laid left to right (the window
  under the pointer has the keyboard and the pointer). A host of more than one
  window draws by the copy path — Mesa's display WSI faults anv on a display
  surface beside a second swapchain, so a window already scanning out directly
  lets its display go; one window keeps the display path. `fnl_request_output()`
  offers only the free outputs and this window's, and the console returns when
  the last window closes. The model is N-ary: a third and a fourth window open
  on the next free outputs, tiled left to right, and a monitor unplugged moves
  every window that was on it to a free one — or leaves it drawing nothing
  until one comes — while one plugged back leads the window on it to set its
  mode again. Mirroring and joining are the program's, drawing the same or a
  shared canvas in several windows; outputs on a second card are not taken.
- A terminating signal (`SIGINT`, `SIGTERM`) now closes every window on the
  host, not only the one that installed the handler, so a multi-window program
  ends on it.
- KMS makes its mode set, page flip, output unbind and console return as
  atomic commits (`DRM_IOCTL_MODE_ATOMIC`) where the card offers them, and
  says so once in the log (`KMS: atomic commits on cardN`); a driver without
  atomic keeps the legacy `SETCRTC` and `PAGE_FLIP`. A mode is validated with
  `DRM_MODE_ATOMIC_TEST_ONLY` before it is set, so one that will not show is
  refused before the screen changes. The API is unchanged.
- KMS's pointer goes on the CRTC's cursor plane by an atomic commit where the
  card has one, its glyph wrapped in a framebuffer and its hotspot placed as
  the legacy ioctl placed it; a CRTC with no cursor plane, or a refusal, keeps
  the legacy cursor ioctl.
- A second window reads the GPU ranking the first window kept and opens on its
  first entry, and neither measures nor writes it: a calibration moves a
  window between GPUs, which a host of more than one cannot do, so none starts
  while two windows are open and one under way ends when a second opens. A
  failed `fnl_window_create()` leaves the windows already open untouched --
  KMS no longer gives the console back over them or keeps the copy path it
  forced -- and a GPU hotplug reaches every window. A terminating signal, and
  Win32's `WM_QUIT`, close every window as the program's end even when the
  window that installed the handler was closed first. Win32 also honours an
  explicit zero on one axis of `FnlWindowDesc::x_pt`/`y_pt` rather than
  centring that axis.
- **No Direct3D 11 path.** The two Windows bridges that presented a window's
  frames through Direct3D 11 are gone -- Vulkan's DXGI present and Direct3D
  12's Direct3D 11 swapchain -- with `FNL_VK_DXGI`, `FNL_D3D12_DXGI11`, the
  GPU box's second entry for a device that could share, and the "D3D11" value
  `fnl_gpu_via_at()` and `fnl_renderer_via()` returned (both stay, for the
  ABI, and return ""). Vulkan on Win32 keeps its own swapchain, which Intel's
  driver is slow to rebuild (25 to 30 ms a size) and Windows shows a refresh
  later; Direct3D 12 in a window on a WDDM 2.1 driver stays composed (DESIGN
  *Windows: no Direct3D 11 bridge*).
- **A ranked list weighs Vulkan's GPUs by how they present.** The Vulkan
  renderer's background listing (grown while another renderer draws) left
  `GpuEntry::direct` false, so its devices sorted below every other
  renderer's in a ranking; a window-server device presents directly, as
  Direct3D 12's and Metal's listings say.
- **A ranked tie goes to the renderer's own order, not the enumeration's.**
  Two entries whose figures are equal -- both at the display's rate, or both
  unmeasured on it -- kept the order the devices were enumerated in, which
  is the ICD manifests' and can put a GPU the pick passes over first.
  `GpuEntry::pick_rank` carries each renderer's order among its GPUs
  (Vulkan's kind with the NVK pre-Turing demotion, DXGI's preference,
  Metal's chosen device), and the ranking compares it last, within one
  renderer.
- **`fnl_window_host()` is empty everywhere.** Wine is no longer a target:
  every backend this library drives is the system's own. The function stays
  for the 1.x ABI and returns "".

- `FnlWindowDesc` and `fnl_window_create()`: the door to a second window on the
  same host. `fnl_init()` is unchanged and still gives a program the host and
  its first window together; the descriptor is the per-window half of
  `FnlInitDesc`, and the door takes the window's callbacks. The backend seam
  is split -- `host_open()` makes the connection and the one pump,
  `window_open()` makes a window on it, and the pump serves every window the
  host lists. X11 is split whole: the host owns the epoll set, the wakeup and
  the uevent socket, each window owns its two connections, and the pump
  dispatches each ready connection to the window that owns it. Win32 is split:
  the host owns the process module, the window and presentation classes and the
  raw-input thread, each window its own HWND and state. Cocoa is split: the
  host owns the one NSApplication, the wakeup pipe and the application delegate,
  each window its own NSWindow, view and layer. Wayland is split: the host owns
  the one `wl_display`, its globals, the seat and its devices, the layout and
  the event loop, each window its own surface, xdg objects and frames. KMS is
  split: the host owns the card and its outputs, the event loop and the one
  input set, a window is a selection of one output and its own scanout.
  **The door opens**: a second window is built on the host's
  renderer (one graphics API a program), its own device, swapchain and render
  thread, and the host's one pump. `fnl_start()` starts every window's render
  thread, `fnl_pump()` stops the windows whose close was asked for and starts
  any the run created, and `fnl_stop()` joins them all. A window closed during a
  run is torn down but not freed -- it is the caller's to give back with
  `fnl_shutdown()`, which is also where the host goes with its last.
  `FnlWindowDesc::x_pt`/`y_pt` place the window on X11, Win32 and Cocoa. A
  second window opens on all five backends: KMS's on a free output with the
  pointer routed between windows, Wayland's on the one display with the
  seat's input routed by enter and leave, Cocoa's on the one NSApplication
  (DESIGN *A second window*). The ABI baseline gains the struct and the
  function; nothing existing moves.
  **`fnl_request_gpu()` is refused while a second window is open**, with one
  line in the log: a move rebuilds the device, and on Vulkan the device is
  every window's now -- one `VkInstance` and one `VkDevice` for the host, a
  second surface and swapchain a window, a loss every window's to rebuild --
  so the other window's scene would be lost with it. A single-window program
  moves between GPUs as before.

- `fnl_set_scene_motion_px()`: how far the scene moved since the frame before
  it, in pixels of the scene. `FNL_AA_TAAU`'s resolve reads the history where
  the picture was rather than at the same pixel, so moving content is gathered
  instead of dropped by the neighbourhood clamp -- the half of a reprojection
  only the caller can supply, the library never seeing a camera. Zero, the
  default, is a still scene, and a stale vector reprojects a picture that has
  already settled. Ignored under every other mode (DESIGN *Antialiasing*).

- The scene's fetch onto the window is a Catmull-Rom cubic rather than a
  bilinear filter: sixteen bilinear taps at the window's own resolution, whose
  negative lobe is what a bilinear stretch rounds off. It is the identity at
  1:1, so a caller that pins no render scale pays what it paid before (DESIGN
  *Render scale*).

- `FNL_AA_TAAU`: temporal upscaling, the mode a render scale is worth having.
  Every frame is rasterised at a subpixel offset -- `FnlFrame::jitter_x`, which
  a caller adds to its projection -- and resolved against the frames before it,
  so a scene held at fewer pixels than the window keeps what a bilinear stretch
  of it would throw away (DESIGN *Antialiasing*). Asked for through
  `fnl_set_antialias()`, like the other modes; every renderer draws
  it (`FnlRendererVtbl::temporal_upscale`), and where one has not got it the
  call leaves the window at `FNL_AA_NONE` with an `FNL_EVENT_ANTIALIAS`, as a device that cannot
  draw FSAA already does. The titlebar's antialiasing box is the testbed's
  way in.

- `fnl_overlay_rect_blend()`, `fnl_overlay_rect_round()`, `fnl_overlay_circle()`
  and `fnl_overlay_gradient()`: the shapes a UI is made of beyond the
  axis-aligned opaque block. A blended rectangle writes its colour *over* what
  is under it, so a colour with alpha is a wash rather than the hole an opaque
  write leaves (`FnlColor`, DESIGN *Recording*); a rounded rectangle is the same
  with `radius` points of corner; a disc is the circle a knob or a lamp is drawn
  as, at a centre in points rather than on the pixel grid; a gradient is two
  colours across a rectangle, `angle` degrees clockwise from its own x axis.
  All four are the shape stream's box form, so they blend, they are one draw
  with the strokes, and none of them needs a pipeline of its own. A caller who
  wants a soft panel under a border draws both and the border still lands on
  top. `examples/events.c` shows the wash under a line of text.
- `fnl_overlay_text_in()`: one line of text placed against a rectangle's right
  edge or its centre, rather than by its left end, through the new
  `FnlTextAlign`. A column of figures that has to line up, or a caption
  centred on a card, was a subtraction at every call
  site -- and the subtraction is wrong the moment the string changes. Placement
  only: the glyphs are one draw for the frame and are not clipped, so a line
  wider than `w` runs past it (`fnl_text_elide()` is what fits one to a width).
- `fnl_claim_focus()` and `FNL_EVENT_CLAIM_FOCUS`: a claim that also asks for
  the keyboard. Tab and Shift+Tab move the focus among the claims that asked,
  and the event says where it landed -- the library moves the focus, the caller
  draws the ring, the same as every other rectangle. `fnl_claim()`'s terms
  otherwise: rebuilt every frame, window points, from `on_overlay`.
- `FnlButtonEvent::clicks`: how many presses of one button this is in the run
  it belongs to -- 1 for a lone press, 2 for the second press of a
  double-click -- counted by the library within its double-click time and slop,
  for every button and not only the titlebar's. A caller's double-click needs
  no clock of its own. Always 0 on a release.
- `fnl_image_valid()` and `FNL_EVENT_IMAGE_LOST`: whether a caller's image is
  drawable *now*. An image survives a loss, a move to another GPU or another
  renderer -- the library keeps its pixels and uploads them again -- but between
  the loss and the first frame on the device that replaced it there is nothing
  to draw with, and the gap was silent. `fnl_image_valid()` answers false
  there, `FNL_EVENT_IMAGE_LOST` says the gap opened, and `FNL_EVENT_GPU` says
  it closed.
- `fnl_overlay_counts()`: what the frame being recorded has appended, against
  each kind's ceiling -- `FnlOverlayCounts` carries rectangles, strokes and
  glyphs with the maximum each will take. An append past its ceiling draws
  nothing and says nothing, so a caller spending one rectangle a cell can find
  out from here that the frame has stopped taking them rather than from a panel
  that is missing. The counts are the frame's, so the call is the overlay's.
- `fnl_text_width()` keeps its answer for a string it has measured: a UI measures
  the same labels every frame, and the cost was the whole string re-walked at
  every baked scale. Keyed on the bytes and not the pointer, so a changed
  string in a reused buffer misses; a string too long for the key is measured
  every time. Same answers, same meaning.
- `fnl_image_create()`, `fnl_image_destroy()`, `fnl_image_supported()` and
  `fnl_overlay_image()`: a picture in the overlay, which drew text, rectangles,
  strokes and boxes and no image. The library copies the caller's pixels once,
  so it may free its own buffer on return, and uploads them again after a
  device rebuild -- which is why the calls are the render thread's alone
  (`on_overlay`, `on_gpu_created`, or a `fnl_post()`). One format, RGBA8 and
  not premultiplied, drawn scaled into the rectangle it is given. A renderer
  with no image path refuses the create rather than drawing nothing, and
  `fnl_image_supported()` answers first; all three -- Vulkan, Direct3D 12
  and Metal -- have one. `examples/image.c` is the worked case.
- `fnl_start()`, `fnl_pump()` and `fnl_stop()`: `fnl_run()` in three, for a
  caller that has an event loop of its own -- a toolkit's, an engine's, a
  program that already pumps something. `fnl_pump()` is one turn and its block
  is bounded by a timeout, so a caller's own timers keep their cadence; it
  answers `FNL_SKIPPED` once the window is closing. `examples/embed.c` is the
  worked case: 603 turns of its own loop in five seconds, and no CPU burnt
  while nothing happened.
- `fnl_post()`: run a callback on the render thread at the start of the next
  frame, before `on_record` and `on_overlay`. A worker's state -- a pool's, a
  decoder's, a service's reply -- reaches what the callbacks read without a
  lock of the caller's own. Sixteen are taken at a time and a full queue is a
  false rather than a silent drop. `events.c` runs a thread that posts a tick,
  and the overlay draws the count.
- `FnlInitDesc::no_titlebar_controls`: which of the library's own titlebar
  controls to leave out, as `FNL_TITLEBAR_*` bits (antialiasing, the render
  scale, the output box, the GPU box, the size or mode drop-down, the vsync
  box). A program
  with settings of its own was replacing the whole bar -- and losing the
  buttons with it -- to be rid of an FSAA checkbox. The buttons, the drag
  strip and the resize edges stay whatever it says, and the floor follows what
  is left. `testbed --bare-titlebar` is the worked case.
- `fnl_claim_at()`: which of this frame's claims a window point is in, counted
  from 0 in the order they were made, or -1. A caller that claims each control
  as it draws it can key its own hit test on the same list the press routing
  reads, instead of keeping a second copy of every rectangle -- `panel.c`
  claims its rows one at a time now and asks the library which one the pointer
  is over.
- `fnl_set_vsync()` and `fnl_vsync()`: whether the window's presents wait
  for the display, at run time rather than only through `FNL_VSYNC=0` in the
  environment. A change lands at the next frame, which builds the swapchain
  again; `frame_stats.c` binds it to V and the figures then show what each
  mode's pacing costs.
- `FNL_EVENT_ENTER` and `FNL_EVENT_LEAVE`: the pointer arriving at the window
  and leaving it, with where it crossed. A hover kept from motion alone
  outlives the pointer without them, and a press dragged off the window has no
  end. X11, Wayland, Win32 and Cocoa send both; a bare display has no outside
  to leave, so KMS sends neither, and a captured pointer neither. The position
  is in window points on every one of them: Wayland posted the surface's, which
  are the grab ring's six points off, and its ENTER disagreed with the motion
  posted beside it.
- `fnl_text_wrap()`: several lines fitted into a width, breaking at a space
  where it can and inside a word where the word is longer than the line, with
  the number of lines answered back. The sibling of `fnl_text_elide()` -- one
  line cut to a width, or many wrapped into it -- and `hello.c` draws its
  greeting with it.
- `fnl_error_copy()`: the last failure in the caller's own buffer, where
  `fnl_last_error()`'s text is valid only until the next Fenestal call on that
  thread -- one call too few to log it after anything else.
- `fnl_set_log_level()`: drop lines below a level before they reach the sink,
  so a release build is quiet without every caller filtering its own lines.
- `fnl_is_shown()`: whether the window is on screen. The library parks a
  covered or minimized window and draws nothing; this is how a caller hears
  that rather than inferring it from frames that stop.
- `fnl_key_name()` and `fnl_key_from_name()`: the names the diagnostics print,
  both ways round, so a help line can name a binding and a config file can hold
  one. `events.c` reads its quit key by name.
- A first start on a display with no kept figures opens at once on the
  automatic pick, instead of measuring every GPU entry first (some 4 s an
  entry, with the window taking no input meanwhile). The ranking is read
  where it exists and measured only where the caller asks:
  `FNL_GPU_RANK=calibrate`, or the GPU box's last row. What
  `FnlInitDesc::no_gpu_ranking` did for one program is now what every
  program gets; the flag still turns the reading off as well.
- `fnl_invalidate_in()`: the frame after this one, drawn no sooner than a
  number of milliseconds from now. A progress bar or a meter asks for its own
  refresh rate without a clock thread and without a frame per display
  refresh; a time asked for is not extended by asking again, and
  `fnl_invalidate()` spends it at once.
- `fnl_text_elide()`: one line fitted into a width, cut on a code point
  boundary and ended in "...", or "" where not even that fits. What
  `fnl_overlay_clip()` cannot do for text, since a frame's glyphs are one
  draw.
- `FnlInitDesc::content_is_ui`: the presentable area is the caller's own
  interface, so a press in it is an event and takes no pointer -- what
  `fnl_claim()` buys for a panel, for a window that is nothing but panels.
- `FnlInitDesc::no_gpu_ranking`: no ranking read and nothing measured at
  start, for a program a person starts to use rather than to watch. What
  `FNL_GPU_RANK=off` said, in the descriptor, and the environment still
  decides where it speaks.
- `fnl_titlebar_height()` and `fnl_titlebar_owned()`: the band's height and
  whose it is, rather than inferring both from where the presentable area
  starts.
- A generated `fenestal.pc` in the build tree, for a consumer whose build is
  not CMake's: `PKG_CONFIG_PATH=<build dir> pkg-config --cflags --libs
  fenestal`. Nothing is installed.
- The ABI baseline follows the descriptor's two new fields.
- **`fnl_fps()` moves every 333 ms, over the last second.** A window of
  0.2 s held a dozen frames at 60 Hz, so the figure stepped by five; read
  over the last three windows of 333 ms it moves three times a second and
  steps by one. The cost figures are published with it, so the three move
  in one re-record, and `fnl_set_cost_sampling()` and a window at rest are
  unchanged: the count still stops, and the span starts again where a rest,
  a resume or a move does.
- **The metrics panel's Max row is the rate the render thread allows**, from
  what a frame's whole turn costs the thread rather than from the fragment
  of it the CPU row spans: flat out it reads what is drawn (1.02 to 1.07
  times it, measured on this desktop's X11 with the RX 590) where it read
  1.4 times that, and under vsync it reads the thread's rate above the
  display's. The panel's frame rate is the header's, a second's worth, and
  its two columns say under them that they are shares of one core and of
  one thread: several busy threads take the process's CPU past 100 %.
- **The metrics panel's CPU row on Windows is measured over a second**, not
  the half-second sample: `GetProcessTimes()` counts in 15.6 ms ticks, so
  the share stepped by some 3 % and now steps by 1.6.
- **`fnl_init()`'s refusals reach the caller's log sink.** The sink is
  installed before the header's version is judged, so a refused descriptor is
  reported through `FnlInitDesc::log` and not only on stderr.
- **A titlebar double-click is counted as the library counts clicks**: the
  two presses within its double-click time and its drag slop, so two clicks
  at opposite ends of the bar no longer maximize the window.
- **Vsync on Wayland presents with MAILBOX where the surface offers it**,
  paced by the compositor's invitation as before, and `fnl_present_mode()`
  says so. FIFO there added the compositor's own barrier, which KWin 6.8
  released at 20 Hz on one output: 19 fps on a 75 Hz monitor, now 75. The
  other backends keep FIFO (DESIGN *Vsync and present modes*).

## 0.9.0

- Cocoa: a window closed and another opened in the same process no longer
  crashes on the exit event AppKit still owed the old window's tracking
  area; the area is removed before the window goes, and the view's
  pointer handlers no longer read an App the view has lost.
- X11 with Vulkan, where the device can present one to one from its
  corner (`VK_KHR_swapchain_maintenance1`, or the EXT name), a resize
  keeps the swapchain and at rest the images are the window's size
  again.
- Wayland with OpenGL: the EGL window is kept larger through a resize,
  as Vulkan's images are, and the viewport shows its top-left.
- Licensed: the code under MIT, the documentation under CC BY 4.0, and
  `demos/` and `examples/` under CC0, each source file tagged with its
  `SPDX-License-Identifier` (`LICENSE`); the material Fenestal carries and
  did not write is listed in `THIRD_PARTY_NOTICES.md`, which goes with
  every copy.
- The baked font is named: Fenestal Glyphs Sans and Fenestal Glyphs Mono,
  renamed modified versions of Ubuntu Sans and Ubuntu Sans Mono, as the
  text `fnl_font_notice()` returns now says.
- Wayland: a present the driver refuses after the compositor has said it
  was shown is counted as presented, as on X11, so its index is not drawn
  again.
- `fnl_frame_samples()`: a frame whose present the display refused is
  `presented` false under its own index, where it took the index of the
  frame before and said presented; `FnlFrameStats::presents` no longer
  counts it.
- X11 with Vulkan on NVIDIA's driver: a present the driver calls out of date
  and shows all the same is counted as presented, so the next frame no
  longer draws under its index and `fnl_frame_shown()` stamps it once.
- X11: a frame the server answers with a stamp from before its present --
  XWayland's flip for a window resting between frames -- is stamped at the
  first refresh after the present with vsync on, where it was not stamped,
  so `fnl_frame_shown()` has those frames too.
- X11 with Vulkan: the Present completions that say when a frame was shown
  are matched to their frames by the presenter's serial, so the shown stamps
  (`fnl_frame_shown()`) and the resize hold no longer drift some five frames
  behind once a swapchain has been made again.
- A renderer named in `FnlInitDesc::renderer` is the only one the GPU
  list offers, as the header says, even with `renderers` set beside it:
  `renderers` applies where `renderer` is `FNL_RENDERER_DEFAULT`.
- A GPU named by `gpu_name`, `gpu_index` or `FNL_GPU` stands through a
  GPU calibration: a name brings the window back to the entry it was on
  when the calibration began, and an index to that entry of the ranked
  list, where both used to land on the ranked first. Moved to another
  display, a window on a GPU named by name stays there.
- A calibration no longer writes the scene-motion setting: it runs the
  scene's clock beside it, so `fnl_scene_motion()` reads what the caller
  or F2 last set, and a change made during a calibration holds after it.
- `fnl_set_metrics_key()` ignores a value that is not an `FnlKey`,
  leaving the key as it was.
- KMS: a second GPU plugged in while the list waits for the first is
  waited for too, and one plugged in after the wait gets a list of its
  own; the second was taken up unwaited, before udev had readied it.
- The GPU ranking's file is written under a name of the process's own
  before it replaces the kept one, so two instances of a program no
  longer write over each other's half-written file.
- X11: a captured pointer's grab is lifted when the window loses the
  focus and taken again when it comes back, as Win32's clip and macOS's
  detachment are; the capture and the reticle stand meanwhile.
- Wayland: `FNL_EVENT_RELATIVE` carries the unaccelerated movement, as
  Win32's and KMS's do, where it carried the desktop's accelerated one;
  X11 and macOS stay accelerated (`FnlRelativeEvent`).
- Wayland: a keyboard that goes with the seat's capability posts
  `FNL_EVENT_FOCUS` with `focused` false, as its leave would have.
- Wayland and KMS: in text entry a held key `FnlKey` does not name -- a
  yen key -- types again as it repeats, as on X11, Win32 and macOS;
  modifiers and locks still do not.
- Wayland and KMS: a key name the keymap defines twice takes the later
  code, unless the later came in by augment (`|`), as libxkbcommon does.
- The overlay calls, `fnl_claim()` and `fnl_titlebar_claim()`, and the
  four scene getters (`fnl_vulkan_scene_cmd()`, `fnl_gl_scene_framebuffer()`,
  `fnl_d3d12_scene()`, `fnl_metal_scene()`) refuse a thread other than the
  one running the callback, as the header says, where a call from one
  while a frame was recorded went through. `fnl_shutdown()` and
  `fnl_run()` called from the first `on_gpu_created` or the last
  `on_gpu_lost` are refused with a line, and `fnl_init()`'s refusal of a
  NULL or undersized argument says why through `fnl_last_error()`.
- The clipboard's lines end in LF on every system: Windows' CRLF becomes
  LF in a paste, and an LF without its CR gains one in a copy there.
- Win32: an input method's candidate list is put beside the caret that
  `fnl_set_text_rect_pt()` names, as on Wayland and macOS, rather than
  wherever the system left it.
- macOS: a composition still up when the window loses focus is discarded,
  as on X11 and Wayland, and the input method is told where the marked
  text is (`markedRange`). `fnl_input_latency_ms()` is measured from key,
  mouse and wheel events alone, as on Windows.
- `fnl_vulkan_scene_rect()`: the rectangle the viewport and scissor are
  set to for `on_record`, as `fnl_d3d12_scene()`'s `rect` and
  `fnl_metal_scene()`'s are. A clear of the scene's own wants it:
  `vkCmdClearAttachments` takes no viewport, and drawn straight into the
  window the scene starts past the titlebar. `examples/scene_vulkan.c`
  clears that rectangle, where it cleared one shifted up by the titlebar.
- The frame read back for a move's dissolve, and the texture it is drawn
  from on the device after, are let go once the dissolve is over, where
  they were kept for the device's life: some 33 MB at 4K.
- OpenGL: a clip distance a caller's scene left enabled no longer clips
  the library's overlay.
- Vulkan on a Mac skips a frame the window server would not show, as
  Metal and OpenGL there do: a covered window no longer draws for nobody.
- Metal: `on_gpu_lost` follows the end of the lost device's frames in
  flight, as the header says, where a loss skipped the wait.
- The testbed's benchmark mode writes a record's fractions to nine
  significant digits, where it wrote six; exits with the worst status of
  every series it ran, and 1 where a record could not be written; refuses
  `--footprint-log` beside `--bench`; says what is wrong with a replayed
  record's `options`; and leaves a replayed option at its default unset,
  as the run it replays had it.
- Wayland: requests made while the display's socket is full -- a title,
  a size floor -- go out as soon as it has room, where they waited for
  the next event to arrive.
- X11: where the server will not intern the clipboard's stamp property,
  copy and paste go at `CurrentTime` with one line, where every paste ran
  to its deadline and answered empty.
- KMS: text entry turned off with a dead key's accent pending drops the
  accent, as X11 and Wayland do, so the next field does not start with it.
- Win32: under `fnl_titlebar_custom()` the bar's drag strip wears the
  caller's `fnl_set_cursor()` shape, as on the other backends, where
  Windows drew its arrow.
- A titlebar press held when the window loses the focus is let go, on
  every backend: whatever took the focus may take the release too, and
  the next motion started a move the button no longer held.
- `FNL_EVENT_RELATIVE` is held back during a GPU calibration, as the
  pointer's position is; a capture taken before one began goes on.
- `fenestal-pace` and `fenestal-lifecycle` are one program, `fenestal-dev`,
  with a mode each: `fenestal-dev pace 60 12` and `fenestal-dev lifecycle
  20` are what the two were run as before.
- The programs to start from are under `demos/` -- `hello`, `motion`,
  `motion2`, `texture`, `texture2` and `texture3`, each with its scenes,
  its shaders and a `CMakeLists.txt` of its own, built in every tree on
  the static and the shared library. They were the `fenestal-demo`
  repository, now retired. `fenestal-minimal` and `examples/minimal/` are
  gone, and its round is folded into the stress round. The
  testbed is `testbed/`, and the API reference's snippets are
  `examples/*.c`. The testbed drains the event queue in `on_record` as
  well as `on_overlay`, as a program whose input moves its scene does.
- The titlebar's output box is on every backend, not only KMS: it names
  the monitor the window is on, follows it when the window is dragged or
  moved by the window server or by `fnl_request_output()`, and a pick
  moves the window there, keeping its size, place and state. Under a
  window server it gives way where the window is narrower than the
  controls with it (734 points), so the size floor stays 625. On Wayland
  it is dim: a client there places nothing. `fnl_output_count()`,
  `fnl_output_name_at()` and `fnl_request_output()` follow: they list a
  window server's monitors and move the window to one -- on Wayland only
  a fullscreen window, and on macOS none that is fullscreen.
- The GPU calibration takes about half as long: an entry is measured once
  its figure holds still, at least a second and at most the 3.5 s every
  entry took before; the likeliest to win is measured first, and one that
  settles under half of the best is not sampled. On this desk three
  entries took 4 to 5 s where they took 11, the same entry first.
- The GPU ranking measures a monitor once the window has stayed on it, on
  one output and unmoved, for a second: a window carried or stretched
  across monitors no longer calibrates the one it passes over, nor moves
  to another GPU mid-drag. And on Wayland a display is the followed
  output's name and its own mode: keyed by the compositor's bounds, which
  are another output's while a window straddles two, one monitor was
  several displays and a window resized across onto a second monitor
  calibrated twice. Wayland rankings kept so far are under the old names,
  and each monitor is measured once more.
- `fnl_antialias()` reports the mode the GPU drawing now can draw: after a
  move to a GPU without FSAA it read FSAA though none was drawn. The mode
  asked for is kept, so a move back to a GPU with FSAA draws it again, and
  each change posts `FNL_EVENT_ANTIALIAS`.
- The titlebar's `FSAA` and `MLAA` boxes show the antialiasing mode in
  force, whoever set it: a mode set with `fnl_set_antialias()` was drawn
  unticked, and a click on that box turned it on again rather than off.
- A metrics panel of the library's own, on every renderer: the frame
  rate, what a frame costs on the GPU and the CPU, the rate that allows,
  input latency, and this process's CPU, memory, GPU memory and share of
  the GPU, drawn over the caller's overlay at the presentable area's top
  right. `F5` shows and hides it, a binding like `F2`'s;
  `fnl_set_metrics_key()` moves it to another key or to none, and
  `fnl_set_metrics_panel()` shows it from code. A program that used `F5`
  for itself unbinds it. The testbed's own panel is now this one.
- The metrics panel shown no longer keeps the frame's figures measured
  at rest: a still window draws a frame for it only where its process
  figures move, at most twice a second rather than five times, and that
  frame is left out of `fnl_frame_gpu_ms()` and `fnl_frame_cpu_ms()`, as
  is any frame drawn at rest only to show them, so with the panel up they
  and `fnl_fps()` hold the last drawn frames' figures. Call
  `fnl_set_cost_sampling()` to keep them live. Its process figures are
  sampled after the present rather than ahead of the frame, so the
  sample (NVML's query is half a millisecond) no longer falls between the
  late latch's hold and the frame it was timed for. Its GPU row is the
  GPU's time on the window's frames over each half-second sample rather
  than the frame's GPU time by the frame rate, so a still window no
  longer reads as busy, and a CPU reading the system refuses no longer
  makes the next one read 99999.9 %.
- OpenGL on X11 keeps up with a drag of the border under a window
  manager: the frame at a new size is shown before the manager is told
  it is there, where it was told as the frame was handed over, and the
  next size then waited for the frame (48 to 49 fps through a drag on
  this desk, against 36 to 40).
- The `--frame-times` line (`FnlInitDesc::frame_times`) reports `other`
  after `rebuild`: the frame's time outside every part it names, so the
  parts and it add up to the frame.
- OpenGL on macOS costs less of a core: the present polls GL's fence
  where Apple's wait on it spun, some 4 ms of CPU a frame.
- On macOS a fullscreen asked for during AppKit's fullscreen animation
  is applied when the animation ends, where it was dropped before.
- OpenGL on macOS: the `macos` tree draws with OpenGL 4.1 through CGL,
  after Metal and Vulkan in the order (`FNL_RENDERER=gl`), its frames
  copied into the window's Metal layer; a program there links OpenGL
  and IOSurface beside AppKit, QuartzCore and Metal.
- On Windows a pointer capture gives a program's own raw mouse back when
  it ends: registered for the capture on the library's window, it was
  never handed back, and the program had no raw mouse for the rest of
  its life.
- Under Direct3D 12 a device loss waits for the frames in flight before
  `on_gpu_lost` and before the renderer's own objects go: a device only
  said lost still runs them, and its objects were freed under the queue
  (the debug layer raised it as an exception nothing caught).
- A GPU ranking file from before a GPU's ways were one entry no longer
  lists that time's rows of the second way (`vulkan-D3D11|...`) as ranks
  of their own: they were kept, printed and never opened on.
- The GPU ranking's figures kept for an output whose rate was not yet
  known (`@0` in the file) are that output's once its rate is known,
  and are no longer measured again under the rate's name.
- Under wine, Direct3D 12 lists only the adapters on which it builds its
  pipeline states, asked of each with one built at listing: under wine
  10.0's own vkd3d, which makes a device and runs no DXIL, it lists none,
  so the GPU box offers no Direct3D 12 entry that comes back and the
  ranking measures none. Windows is asked nothing more.
- `libfenestal.dll` from an optimised build exports the API again: every
  export of the release DLL pointed at address 0 and none of the code
  was in it. The programs and `fenestal::static` were not affected.
- OpenGL draws with a 4.1 core context where the device makes no 4.5,
  which was refused before. `fnl_gl_version()` says which, 45 or 41; under
  41 a scene draws with 4.1 core calls and GLSL 4.10 and maps its own
  depth into GL's range (`fnl_gl.h`; spirv-cross's `--fixup-clipspace`,
  in `FNL_GL41_FLAGS`). The examples' OpenGL scenes and the snippet are
  written in the 4.1 subset, which 4.5 runs too.
- `./build.sh dist` packs `build/fenestal.zip` and
  `build/fenestal-commented.zip` alone, with no build, from the working
  tree as it stands: untracked files in, deleted ones out, each file's
  mode its own (`mkdist --worktree`).
- `FNL_VK_VALIDATION=1` turns on Khronos' validation layer in the
  library's Vulkan instance alone, where the loader's
  `VK_LOADER_LAYERS_ENABLE` puts it in every instance of the process,
  Zink's included; a loader without the layer makes the instance
  without it, with a warning.
- `FnlFrameSample::gpu_ms`: each drawn frame's GPU time by the
  renderer's timestamps, in what was the struct's padding, so it keeps
  its size. A row the GPU timed waits in the ring for its time -- eight
  frames or a quarter of a second at most -- and holds back the rows
  after it, so they still come in the order drawn; when the window's
  loop ends every row is handed over.
- `fnl_frame_shown()` on Win32, by DXGI's frame statistics, for Direct3D
  12 and for Vulkan presenting through DXGI; on Metal, by each drawable's
  presented time, and for Vulkan on MoltenVK by VK_GOOGLE_display_timing,
  which carries the same; and on KMS for Vulkan's own display path, by the
  driver's VK_EXT_present_timing where it has it (Mesa's Intel driver,
  26.2), its clock calibrated onto CLOCK_MONOTONIC.
- `fnl_output_refresh_mhz()` on Win32, from the display configuration's
  signal (60.020 Hz on both laptops' panels), and the frame loop paces on
  it there until it has measured the period, as on the other backends.
- Direct3D 12's swapchain allows tearing only when vsync is off: with
  vsync on the flag cost a refresh on a GTX 960M, 53 ms from latch to
  screen against 36.
- Direct3D 12 with vsync on keeps one frame queued, not two: the wait a
  frame skips is taken back by waiting for it. A refresh less from latch
  to screen on every GPU measured, 19.8 ms against 36.4 on a GTX 960M.
- Vulkan through DXGI on Win32 tears with vsync off where DXGI offers
  tearing, and no longer waits for the display: 871 fps on a GTX 960M,
  where it held 60.
- A window at rest has buffers its own size: half a second after its
  size last changed they are made so, once, where a drag had them larger.
  On Win32 that is what Windows flips onto a plane rather than composes,
  a refresh less: 20 ms from latch to screen against 37 on an HD 630. A
  fullscreen window on Win32 is no longer given buffers taller than
  itself.
- Vulkan on Win32 goes through DXGI by default wherever the GPU can share
  images with Direct3D 11, not only where a swapchain rebuild is slow:
  NVIDIA's own swapchains were 36 and 73 ms from latch to screen where
  DXGI is 20. `FNL_VK_DXGI=0` keeps the device's own. Never under wine,
  whose DXGI cannot take the shared images.
- OpenGL on KMS, a Debug build: NVIDIA's refusal of the output's buffer,
  which the library asks for and then copies each frame instead, is no
  longer logged as a GL error, and the copy's readback buffer is made in
  client memory, where NVIDIA's GL had moved it and warned.
- Win32: a window being resized keeps the display's rate where its
  frames are composed a refresh late: Vulkan through DXGI has three
  buffers, and Direct3D 12 queues two frames while the window is sized
  and one at rest. On an HD 530 and a GTX 960M a drag drew 30 to 47 fps
  and draws 55 to 60; from latch to screen at rest is unchanged.
- The GPU ranking ranks a GPU and leaves how its frames reach the window
  to the renderer: a Vulkan GPU listed both ways on Win32 is one entry
  measured once, and a program that ranks stays on the way Vulkan takes
  by itself rather than being moved onto the GPU's own swapchain. A rank
  file's figures for the two ways apart are dropped.
- The GPU list's entries name no way through another API where their
  renderer gives none: a Direct3D 12 entry read uncleared memory there,
  which `fnl_gpu_via_at()` returned and which made the ranking calibrate
  at every start of a Debug build.
- Direct3D 12 on Win32 measures a window at rest and, where DWM composes
  it, presents through a Direct3D 11 swapchain, as Vulkan does through
  DXGI: an HD 530, whose WDDM 2.1 driver composes a Direct3D 12 window,
  goes from 36.9 ms from latch to screen to 20.2. `FNL_D3D12_DXGI11=1` or
  `0` decides it.
- `fnl_frame_shown()` drops a stamp from before its frame was presented,
  which is no time it was shown: on X11 a present the server carried out
  at once (vsync off, Mesa's `vblank_mode=0`) completed with the vertical
  blank before it, and WARP in a Windows 11 guest reported frames shown
  minutes before they were drawn.
- Vulkan on Windows presents through a DXGI swapchain, its frames copied
  by Direct3D 11, where a swapchain of Vulkan's own is slow to resize --
  Intel's driver, 33 to 44 fps through a drag, 60 this way -- and a GPU
  that can share images with Direct3D 11 is listed a second time for it.
  `fnl_gpu_via_at()` and `fnl_renderer_via()` say "D3D11" for such an
  entry and window; the ranking measures the two entries apart.
  `FNL_VK_DXGI=1` or `0` decides it for a window.
- Wayland windows drawn with Vulkan keep their swapchain through a drag,
  its images larger than the window and its part shown through the
  viewport's source rectangle; Direct3D 12's buffers are made larger than
  the window the same way. A resize costs neither a new swapchain nor
  `ResizeBuffers` until the window outgrows them.
- On X11 a frame reaches the screen a refresh after its latch: the frame
  loop waits, ahead of the latch, until the X server says the frame
  before is on the screen (the Present extension), and lets one more wait
  where frames miss. 16.4 to 16.5 ms from latch to screen at the same
  rate, where Vulkan took 54 ms, OpenGL 21 and NVIDIA's own driver 36.
- `fnl_frame_shown()` on X11, from the Present extension's completions:
  when each frame the graphics API presented reached the screen, by the
  server's clock.
- `FnlEvent::input_age`: how long before the event's `time` the oldest
  input it carries happened, by the device's own stamp where the library
  shares its clock; 0 for what no hand did. In the padding after `type`,
  so `FnlEvent` keeps its size. The benchmark record's `input.to_shown_ms`
  is filled from it.
- On X11 with no window manager, the window takes one size at a time: a
  size asked for, by the caller or by a drag of the border, waits until a
  frame at the last one has been presented, or a quarter of a second, and
  the latest goes then. NVIDIA's own driver had most sizes of a fast drag
  out of date before they drew.
- A drag on X11 and on Windows draws at the display rate again. The frame
  that answers a size is still shown before the size is acked, but the
  wait is made on a thread of the renderer's rather than the render
  thread's: a drag of the window's corner on X11 drew 59 to 60 fps where
  it drew 45 to 48, and Direct3D 12 on Windows 49 to 56 where it drew 15
  to 19. How fast the window follows the drag is unchanged.
- A sample two refreshes long is no longer taken as the display period
  where the output reports its refresh rate; one could pace a whole drag
  at half the rate.
- On Windows, the cursor comes back where the reticle is when a capture
  ends, as it does on the other backends, rather than where the hidden
  cursor had drifted -- which could be the titlebar or a resize edge.
- A display period learnt from a swap that did not block at first is
  learnt again once it does: OpenGL on Xorg (Mesa, Intel) had stood on
  the first half second's 1.06 ms for the window's life, spaced by the
  loop's own clock and never late-latched; it is now 16.6 ms and paced by
  the swap. A line says so when it happens.
- `fnl_frame_shown()`: when each frame reached the screen, by the
  display's own stamp, joined to the frame by `FnlFrame::index` -- KMS's
  page flips (the copy path and OpenGL's) and Wayland's
  `wp_presentation`, which the Wayland backend now binds.
- `fnl_frame_samples()`: each drawn frame's phases (`FnlFrameSample`),
  the last 1024 kept while `fnl_set_frame_stats()` is on, drained by the
  caller with a stride so a shorter struct reads its prefix.
- `fnl_output_refresh_mhz()`: the refresh rate of the output the window
  is on, as the window server says it, 0 where it says nothing (Win32).
- `fnl_set_frame_stats()` and `fnl_frame_stats()`: the frame loop's time
  as running totals in `FnlFrameStats` -- pace, fence, acquire, record,
  submit, present, rebuild and draw, the GPU's time, idle frames, display
  cycles and misses -- for a caller to read twice and subtract, where
  `--frame-times` is a line of text. `fnl_set_scene_motion()` and
  `fnl_scene_motion()` are F2's scene clock as calls. `--frame-times` was
  said to be once a second; it is each half second, as it was.
- A renderer named by `FNL_RENDERER` or `FnlInitDesc::renderer` is the one
  drawn with under a GPU ranking too: the ranking's move to its first
  entry counts that renderer's entries alone, where it moved the window to
  the first entry of any renderer -- `FNL_RENDERER=gl` opened OpenGL and
  then drew with Vulkan.
- `fnl_claim()` claims a rectangle anywhere in the window, from
  `on_overlay` as `fnl_titlebar_claim()` does: a press there is the
  caller's event and does not capture the pointer, so a panel can be
  drawn over the scene and worked with the mouse. One list serves both
  calls, and it holds 64 rectangles a frame, where the titlebar's held 16.
- `FnlVulkanGpu` ends in `get_instance_proc_addr`, the loader the library
  opened (MoltenVK's own on a Mac): a scene asks it for its entries and
  links no loader, so the program still starts, on another renderer,
  where there is none. The examples do, and no longer import
  `vulkan-1.dll` or link `libvulkan.so.1`; the Vulkan headers come with
  `fenestal::static`, and the examples no longer link `Vulkan::Vulkan`.
- Late latching holds on a swapchain that throttles where nothing invites
  a frame (X11, Win32, KMS, Cocoa): a window learning its display's
  period is no longer spaced by the loop meanwhile, which starved the
  measurement -- on amdgpu's KMS display path the period read 2 ms and
  the hold 0, and on an Intel panel's no period was learnt at all. A
  software device, whose present is never measured, is spaced as before.
- A runtime that is missing is said once, by its own name: `no Vulkan
  loader: libvulkan.so.1: ...`, where it was said twice and named the
  fallback `libvulkan.so`; and a loader whose drivers will not load says
  `no Vulkan driver would load`, not that none is installed.
- OpenGL on KMS draws onto the output's own buffers: the frame is blitted
  on the GPU into the backend's scanout buffer and flipped on, where it
  was read back and copied by the CPU -- on an HD 630 flat out 796 frames
  a second against 102. A GPU that will not take the buffer, NVIDIA's EGL
  beside an Intel panel among them, reads back as before, into a pack
  buffer, and the log says which way and why.
- `fnl_frame_cpu_ms()` is the render thread's CPU time on a frame, from
  the end of its waits to the return of the present: the submit, OpenGL's
  swap and KMS's copy path's readback and copy are in it, and a wait that
  blocks is not. It was the wall clock over recording and submitting,
  which left the copy path's present out -- on KMS at 4K the GPU ranking
  opened OpenGL, which draws at 30 frames a second there, before Vulkan,
  which draws at 60. Windows under wine, whose thread cycle counter
  fails, keeps the wall clock. Both figures start again on another
  device. The GPU ranking's file has a version; a file kept before is
  measured again.
- `fnl_frame_gpu_ms()` holds KMS's copy path's readback on OpenGL as it
  did on Vulkan: OpenGL's copy path reads back through a pack buffer
  before the frame's end stamp, where it read into client memory after
  it, a wait inside the present that neither figure counted. A snapshot's
  copy, once a move, is left out on every renderer. `FNL_COST_PARTS=1`
  beside `--frame-times` logs what each of the two cost figures is made
  of.
- KMS: a move to another kernel driver refused because the process holds
  NVIDIA's driver names the NVIDIA libraries still loaded beside the node
  (`/dev/nvidiactl (mapped: libnvidia-ml.so...)`), or says none is; and
  when no further move is offered the GPU list is logged again, since
  each entry behind a move entry has a new number. The testbed's F5
  panel, whose NVML query on NVIDIA's OpenGL was such a holder, shuts
  NVML down at the end of each device.
- The GPU ranking on a window server keys a display by the output the
  window follows and its mode, `HDMI-A-1 3840x2160@30`, as on KMS: on
  Wayland it had the model and every output a straddling window touched
  in the name, so each crossing between monitors measured every entry
  again, and no rate (`@0`); on X11 the start read no rate yet. Wayland
  rankings kept before are measured again once.
- On X11, Win32 and KMS a move to another GPU learns the late-latch hold
  again from none: the hold the GPU before had learnt stood for good on a
  software rasteriser, which measures nothing that could cut it, and its
  idle gap each frame kept the CPU's clock down -- llvmpipe at 10 fps
  after NVIDIA's OpenGL where it draws 30, and the GPU ranking's software
  figures as low.
- A window opens on the best ranked entry it can draw on: a ranking
  measured on KMS with `FNL_GPU_DRIVER`, whose entries name a kernel
  driver, and read by a run without it opened on a GPU name no renderer
  lists, which OpenGL took as no choice -- the window server's GPU,
  moved from once the list was whole.
- KMS: a monitor the kernel says went is unplugged only once it has been
  gone 5 s, or 2.5 s if the window is on it, and back in that time it was
  never unplugged: a monitor leaves the bus for a moment as it sleeps and
  as it wakes, and was taken off the output list, or had the window sent
  to another, each time. A move to it asked for meanwhile is made when it
  is back. A window whose monitor is unplugged now moves 2.5 s later.
- The GPU ranking keeps its figures per display and mode
  (`HDMI-A-1 3840x2160@30`), so another monitor on a cable, or another
  mode, is measured once where it was given the old monitor's figures;
  and the GPU box has an unnumbered "Recalibrate" row after the GPUs,
  which measures every entry on this display again and drops the other
  connected displays' figures, to be measured there when the window is.
- KMS: a GPU plugged in or out with the window open -- a dock's, an
  external one -- makes the GPU list again from every renderer, and its
  new entries are measured. Untested: no pluggable GPU has been at hand.
- The GPU list is ranked by measured frame rate, display by display:
  where an entry of the list -- each GPU with each renderer, and on KMS
  with `FNL_GPU_DRIVER` each kernel driver -- has no figure for the
  display the window is on, the library draws on it in turn, some 4 s an
  entry, the window saying so with the time left and taking no input
  meanwhile, and keeps the figures in the user's cache per program and
  backend; a GPU or display taken away keeps its figures. The list is
  ordered by the window's display's, best first, the GPU box says each
  figure, and a window that names no GPU opens on the first entry;
  `gpu_index` and an index in `FNL_GPU` count the ranked list.
  `FNL_GPU_RANK`: `calibrate` measures again, `keep` never measures,
  `order` orders the list alone, `off` reads none. The startup log's
  `GPU n:` lines are numbered as the list is.
- KMS, `FNL_GPU_DRIVER`: the GPU list has a move entry for each renderer
  the program has a scene for, `<GPU>, on <driver>` with that renderer,
  and a move lands on the entry's renderer, where it always landed on
  Vulkan: on a laptop with Vulkan and OpenGL, both on each kernel
  driver are in the list at once, and the titlebar's GPU box names each
  of that GPU's rows by the same name and the driver it draws on. Each
  keeps its number across the moves, where a move renumbered them: the
  row picked is the row in use after it. The
  window is still drawn across the move on Vulkan. A landing that finds
  no GPU of the name withdraws that driver's entry for that renderer
  alone, where it withdrew every move.
- On macOS, going into or out of fullscreen no longer shows the old frame
  small on a grey window, or cropped, after AppKit's animation: through
  the transition, when macOS shows no new frame, the last one is stretched
  to the window. A frame the window has outgrown is held at its top left,
  where it was held at the bottom left.
- On Windows an input method's composition arrives as
  `FNL_EVENT_COMPOSE`, as on Wayland and macOS, and the system no longer
  shows it in a window of its own: under wine on X11 that was a white box
  at the window's bottom-left holding a dead key's accent.
- Under wine, Direct3D 12 no longer spins while a window is resized: the
  frame that answers a size polls the frame statistics instead of
  DXGI's `WaitForVBlank`, which DXVK answers by spinning on the clock.
  A drag's CPU fell from 39% of a core to 15% on X11.
- On X11 with no window manager, a window opens no larger than its
  monitor's room, as on Win32: the default size on a screen smaller than
  it used to open past the screen's edge.
- A window is always vsynced: `fnl_set_vsync()` and `fnl_is_vsync()` are
  gone, and the library no longer binds `F10`, which reaches the program
  as any other key. `FNL_VSYNC=0` in the environment is the one way out,
  a diagnostic as `FNL_ECHO_EVENTS` is, read at `fnl_init()`; the testbed
  and `fenestal-pace` take `--no-vsync` for it. `fnl_present_mode()`
  still names what the renderer set.
- `fnl_input_latency_ms()`: how long an input takes to reach the caller,
  from when the key, the button, the wheel or the pointer moved -- by the
  window server's or the device's own stamp where the library shares its
  clock -- to when `fnl_poll_event()` hands it over. A mean over the last
  fifth of a second, refreshed and re-recorded as `fnl_frame_gpu_ms()` is;
  -1 before the first input. Every backend stamps its input; on Windows,
  where a message's time moves in 16 ms steps, a thread of the library's
  own reads raw input and stamps each report as it arrives. It takes the
  process's raw keyboard and mouse registration while the window is open,
  where the program has not registered its own, and gives back at close
  only what is still its own. The testbed shows it under the cost line, and
  `--frame-times` logs each figure.
- `fnl_set_transition_ms()`: a move to another GPU, renderer or kernel
  driver reads the last frame back, shows it through the gap wherever the
  library says what shows there, and dissolves the first frames on the new
  device from it; where no frame can be read back the window fades to
  black ahead of the move and up again after it. `FNL_EVENT_GPU` follows
  the dissolve. 250 ms until set; 0 is the cut there was. The testbed
  takes `--transition=MS`.
- KMS, `FNL_GPU_DRIVER`: a machine booted on nouveau moves to NVIDIA's
  module, which made none of its nodes there; with that module not
  loaded, `fnl_init()` loads it by a move there and back, where NVIDIA's
  Vulkan and EGL drivers otherwise tried at every instance -- the first
  frame at 5 s where it came at 13.6 to 19.5. A move whose GPU no Vulkan
  driver lists once it lands is offered no more.
- `fnl_request_gpu()` and the titlebar's GPU box move to the entry asked
  for even where the list grows before the move is made -- the other
  renderers' GPUs listed in the meantime, which shifted the kernel-driver
  entry and made a click on it a move to another GPU.
- Across a move to another kernel driver on KMS the renderer drawn
  meanwhile takes the copy path, so the output is not handed over for the
  landing and nothing goes dark; a take-back of the output shows the frame
  read back, not black. On Wayland the subsurface the frames went into is
  kept under the next one until that has shown a frame, and the window's
  own last frame likewise at the first move. On Win32 the child a move
  makes paints the frame read back until its first frame. On macOS the
  layer is no longer framebuffer-only, so that the frame can be read back.
- KMS: no framebuffer of the backend's is removed while a dark output's
  plane still shows it (a kernel `WARNING` on amdgpu at a move back
  between outputs of different sizes), and the pointer comes back after a
  move under OpenGL, where it was refused once on a CRTC not yet lit and
  then never asked for again.
- KMS switches layout groups: with `de,us` and a `grp:` option, the
  group key (Alt+Shift for `grp:alt_shift_toggle`) moves typing to the
  next group and logs which.
- `./build.sh linux-arm64` cross-compiles the Linux tree for 64-bit ARM
  (the Raspberry Pi 4) with `aarch64-linux-gnu-gcc`; consumers configure
  it with `-DCMAKE_TOOLCHAIN_FILE=cmake/linux-aarch64.cmake` and
  `-DFNL_GENERATED_DIR` naming a host tree's `generated/`.
- The macOS tree builds on a Mac as well as on Linux:
  `-DFNL_HOST_INCLUDE` names where a cross tree finds the Vulkan and GL
  headers, `/usr/include` by default, which a Mac does not have.
- `./build.sh macos-arm64` builds the macOS tree for Apple's own
  processors (`cmake/macos-arm64.cmake`); the x86-64 toolchain file takes
  `FNL_MACOS_ARCH`.
- macOS: Vulkan is also looked for in the Frameworks folder of the app
  bundle a program is in, `@executable_path/../Frameworks`, after the
  program's own folder.
- The library's words are these: a *backend* is the window system it opens
  (Wayland, X11, Win32, Cocoa, KMS), a *renderer* the graphics API that
  draws (Vulkan, OpenGL, Direct3D 12, Metal), a *platform* one of each,
  such as Vulkan on X11, and the *GPU* the device that does the work. The
  API follows them, from 1.1.0's names: `FnlGpuBackend` is `FnlRenderer`,
  its `FNL_GPU_DEFAULT` and `FNL_GPU_VULKAN` are `FNL_RENDERER_DEFAULT` and
  `FNL_RENDERER_VULKAN`, and `FnlInitDesc::gpu` is `renderer`;
  `fnl_gpu_backend()` is `fnl_renderer()`, `fnl_gpu_backend_name()` is
  `fnl_renderer_name()` and `fnl_window_system()` is `fnl_backend_name()`;
  `FNL_ERR_BACKEND` is `FNL_ERR_SYSTEM`, a refusal by the system, a driver
  or a runtime, with the same value (`fnl_result_str()` says "system
  error"). What names the device still says "gpu": `fnl_gpu_name()`,
  `FnlInitDesc::gpu_index` and `gpu_name`, `on_gpu_created` and
  `on_gpu_lost`, `FnlVulkanGpu` and its Direct3D 12 and Metal siblings,
  and `FNL_GPU` in the environment. At configure `-DFNL_PLATFORM` is
  `-DFNL_BACKEND` and `-DFNL_GPU` is `-DFNL_RENDERER`, and a build
  directory holding either old one at anything but `linux` or `all` is
  refused with the new name; so is `FNL_PLATFORM` or `FNL_GPU_API` in a
  program's environment. The values and what each returns are unchanged.
- Text entry on Wayland and KMS: the keysym name table has every spelling
  X11's header has, the ones xorgproto deprecated in 2023 included, so a
  keymap that writes `guillemotright` or `masculine` -- xkeyboard-config's
  files do, and so a compositor's keymap -- types `»` and `º` where those
  levels typed nothing; and it is made from xorgproto 2026.1's header,
  which names code points the older one wrote as `U203A`.
- KMS: the layout is read from xkeyboard-config's own files
  (`/usr/share/X11/xkb`, or `XKB_CONFIG_ROOT`), the console's names
  resolved through `rules/evdev` and the symbols files' includes followed
  by the library; `xkbcli` is no longer run, so a console with the data
  and not the tool -- Debian's default -- types. `FNL_KMS_LAYOUT=de(nodeadkeys)`
  names the layout in the console's place (`de,us` for two groups, the XKB
  options after a space), on KMS alone; the testbed's `--layout=` sets it.
  Under a window server the variable is answered with one line and the
  session's layout applies. The log says which layout was applied and
  where its names came from (`KMS: layout ...`).
- A Linux build has every Linux backend -- Wayland, X11 and KMS -- and a
  program opens the one its session has when it starts: Wayland where
  `WAYLAND_DISPLAY` is set, else X11 where `DISPLAY` is, else, with
  neither, KMS on the console, stepping past one that finds no server.
  `FNL_BACKEND=wayland`, `x11` or `kms` in the environment opens that one
  or fails, and the log says which was opened (`backend: <Name>`).
  `-DFNL_BACKEND=x11` (or `wayland`, `kms`) at configure builds one
  backend alone. The targets are `linux-vulkan` and `linux-gl`, in place
  of the six per platform.
- No runtime that is not the system's is linked: the Vulkan loader, EGL,
  `wayland-client`, `wayland-egl` and `xcb` are opened when the library
  first needs them, so a machine missing one still runs the program, on
  another backend or renderer. A consumer's link line is the system's
  libraries alone -- `m`, `pthread` and, before glibc 2.34, `dl` on Linux.
  A program whose own scene calls Vulkan now links the loader itself
  (`Vulkan::Vulkan`), since the library no longer brings it.
- A Windows build has Direct3D 12 and Vulkan in one library
  (`-DFNL_RENDERER=all`, the default there), and `fnl_init()` draws with
  the first of them that works on the machine, on the same window.
  `FnlInitDesc` gains `renderers`, a mask of `FNL_RENDERER_BIT()`s naming
  the renderers the program has a scene for, or `FNL_RENDERERS_ANY` for a
  program that draws none; a build of several renderers refuses a
  descriptor with neither `renderer` nor `renderers`, since a program with
  one scene must not be handed another API. `FNL_RENDERER=d3d12` or
  `vulkan` in the environment names one, which is taken or fails, and the
  log says which draws (`renderer: <Name>`). `fnl_renderer()` answers the
  window's renderer, and with no window `FNL_RENDERER_DEFAULT` in a build
  of several. Each renderer's interop call refuses a window another
  renderer draws. The target is `win64`, in place of `win64-vulkan` and
  `win64-d3d12`.
- Linux and macOS builds have every renderer of their system too: Vulkan
  and OpenGL on Linux (Vulkan first), Metal and Vulkan on MoltenVK on
  macOS (Metal first). `-DFNL_RENDERER=all` is the default everywhere, and
  a name builds that renderer alone. The targets are one per operating system --
  `linux`, `win64`, `macos` -- in place of `linux-vulkan`, `linux-gl`,
  `macos-metal` and `macos-vulkan`.
- `fnl_frame_gpu_ms()` and `fnl_frame_cpu_ms()` say what drawing a frame
  costs -- the GPU's time on it, from the renderer's timestamps, and the
  render thread's recording and submitting it -- apart from how often a
  frame is drawn, which `fnl_fps()` says and which for a window that draws
  only when something changed says nothing of performance. Like
  `fnl_fps()`, they are refreshed five times a second while frames are
  drawn,
  and once more when the window comes to rest, and a change re-records the
  frame, so a caller drawing them needs no `fnl_invalidate()`.
  `fnl_set_cost_sampling()` keeps them and `fnl_fps()` measured while
  nothing changes: a window at rest then draws one frame five times a
  second,
  and the three are refreshed together with it, for a caller while it
  shows them. The testbed shows both under its counter, with the rate the
  slower allows, in fixed columns -- the slower time red, the faster green,
  the rate yellow -- and samples while its panel is up; and the
  testbed and `fenestal-minimal` name the renderer and the GPU in the title
  again at every `FNL_EVENT_GPU`.
- A renderer that would draw on a software rasteriser gives way, at
  startup, to a later one with a hardware GPU -- Vulkan with only lavapipe
  where OpenGL has the card -- unless a renderer or a GPU was named; the
  log says so in one line.
- Direct3D 12 chooses the adapter Windows ranks first for performance --
  the discrete GPU on a laptop with two, or the one Windows' graphics
  settings name for the program -- where it took the first one listed,
  the panel's. `gpu_index` still counts the list in its own order.
- The version goes back to 0.9: the API is not stable yet, and the 1.x
  promise below is withdrawn until it is. A minor release may now rename,
  change or remove anything, at the source and at the binary.
- `fnl_init()` refuses a header from another minor release as well as from
  another major one.
- The shared object's soname is `libfenestal.so.0.9`, and its symbols are
  versioned `FENESTAL_0`, one node.
- The demo program is `fenestal-testbed`, in `testbed/`; it was
  `fenestal-stub`, in `examples/stub/`.
- `on_record` and `on_overlay` are documented to run whenever the frame is
  recorded: at least when something they draw from has moved, and as often
  as the renderer needs -- once per swapchain image under Vulkan, every
  frame shown under a renderer that cannot keep a recording. Nothing calls them
  differently yet; a program that counts calls should not.
- OpenGL 4.5 core is a second renderer, on X11 through EGL:
  `FNL_RENDERER_OPENGL` and `fnl_gl.h`, the counterpart of `fnl_vulkan.h`, with
  `FnlGlSceneLayout` for the scene's framebuffer. The `x11-gl` target builds
  it; a program links `EGL` in place of `Vulkan`, and reaches GL through
  what `eglGetProcAddress` hands out.
- OpenGL on Wayland too, through EGL and `wl_egl_window`: the `wayland-gl`
  target, linking `wayland-egl` beside `wayland-client`.
- OpenGL on KMS too: the `kms-gl` target, on Mesa's surfaceless EGL, its
  frames handed to the backend's copy path. Every Linux backend now
  takes OpenGL; Windows and macOS do not.
- The `--frame-times` line (`FnlInitDesc::frame_times`) reports `wait` in
  its two parts, `fence` and `acquire`: the device's fences, and the
  swapchain's image or frame-latency object.
- Direct3D 12 is a third renderer, on Windows: `FNL_RENDERER_D3D12` and
  `fnl_d3d12.h`,
  with `FnlD3D12Gpu` (the device and the shared queue), `FnlD3D12SceneLayout`
  and `FnlD3D12Scene` (the list, the render target, the depth and the rectangle
  drawn into). The `win64-d3d12` target builds it; a program links `d3d12`,
  `dxgi` and `dxguid` in place of `vulkan-1`. `on_record` runs for every frame
  shown there, as under OpenGL.
- macOS: Cocoa is a fifth backend, and Metal a fourth renderer on it --
  `FNL_RENDERER_METAL` and `fnl_metal.h`, with `FnlMetalGpu` (the device and the
  shared queue), `FnlMetalSceneLayout` and `FnlMetalScene` (the encoder,
  its command buffer and the rectangle drawn into), whose objects are
  Metal's types from Objective-C and `void *` from C. The `macos-metal`
  target builds it and `macos-vulkan` the Vulkan renderer on MoltenVK, both
  cross-compiled; a program links AppKit, QuartzCore and
  Metal, or MoltenVK in Metal's place. `on_record` runs for every frame
  shown under Metal. The window's layer is tagged sRGB, which is what the
  frame's values are taken to be. The library registers
  `ApplePressAndHoldEnabled` off as the program's default, so that a held
  letter repeats under text entry; a program that sets it keeps its own.
- `FnlEvent`'s per-kind structs are named types -- `FnlKeyEvent`,
  `FnlButtonEvent` and the rest, `FnlLengthEvent` for the composition and
  the clipboard -- and its union holds them: a type declared inside an
  anonymous union is not C++, and clang++ refused the header under
  `-pedantic-errors`. `ev.key.pressed` reads as before, and the layout is
  unchanged. The `clang` trees check the headers as C++ with clang++.
- On macOS the library's threads run under the time-constraint policy, so
  that a timed wait comes back on time: the kernel's timer coalescing held
  a 60 Hz window to under 50 frames a second.
- The Vulkan instance enables `VK_KHR_portability_enumeration`, and the
  device `VK_KHR_portability_subset`, where offered: what a driver that
  implements Vulkan on another API, MoltenVK, needs to be found and used.
- X11: a resize by the border no longer shows the new size before its
  frame. The window speaks `_NET_WM_SYNC_REQUEST` where the server has
  SYNC; OpenGL there no longer waits in Mesa's swap under a compositor, or
  during a resize without one. The Vulkan instance enables
  `VK_KHR_get_physical_device_properties2`, and the device
  `VK_KHR_present_id` and `VK_KHR_present_wait`, where offered.
- Win32 under wine: a moved Vulkan window no longer goes black at rest.
- A window the graphics API says is not shown (`DXGI_STATUS_OCCLUDED`)
  draws nothing until it is, with vsync off too, where it drew flat out.
- Win32 with Direct3D 12: the frame that answers a size waits until it is
  shown before the window takes the next, as Vulkan's does; a border drag
  shows far fewer frames of a size the window has left, at a lower frame
  rate while it lasts.
- `fnl_set_title()` changes the window's title after `fnl_init()`, on the
  window server and on the library's own titlebar; `fnl_gpu_short_name()`
  is `fnl_gpu_name()` short enough for one ("Intel HD Graphics 530"). The
  testbed, `fenestal-minimal`, `fenestal-pace` and `fenestal-lifecycle`
  put the backend, the renderer and that name behind their titles.
- The library's titlebar calls its render-scale checkbox `Fs Upsample`.
- A window can be moved onto another GPU while it stays open.
  `fnl_gpu_count()`, `fnl_gpu_current()`, `fnl_gpu_name_at()` and
  `fnl_gpu_kind_at()` list the GPUs the renderer can draw on -- hardware,
  and a software rasteriser where one is installed -- in the order
  `gpu_index` and `FNL_GPU` count, with `FnlGpuKind` saying integrated,
  discrete, virtual or software; `fnl_request_gpu()` moves the window, the
  device rebuilt there with `on_gpu_lost` and `on_gpu_created` between, and
  a GPU that will not build is gone back from. The list spans every
  renderer the program has a scene for (`FnlInitDesc::renderers`), the
  window's own first and the others' listed after the first frame, and
  `fnl_gpu_renderer_at()` says which draws on an entry: a GPU of another
  renderer moves the window to that renderer, the one drawing torn down
  and the other built on the same window, and `on_gpu_created` asks
  `fnl_renderer()` which scene to build. `FNL_EVENT_GPU` (`ev.gpu`: the
  index and the renderer) says the window is on another GPU, or that the
  list grew. The
  titlebar has a GPU drop-down, dim where the list has one GPU, which puts
  69 points on the window's floor. OpenGL lists the GPUs EGL will open the
  window on: every one on KMS, and on Wayland and X11 those whose driver
  takes the GPU it is named -- less any that makes no 4.5 core context
  (nouveau before Turing), which is left out with a line, and which EGL's
  own choice gives way from. On KMS the Vulkan list is every GPU with a
  graphics queue, which reaches the output by taking its display, by the
  copy path on a headless surface, or, where its driver has none
  (NVIDIA's own), by the copy path from images of the renderer's own; a
  move goes between them, and a GPU index there counts that list. On
  Win32 a window moved once presents into a child window of its own from
  then on, and on Wayland into a subsurface of its own: on GNOME a window
  moved from a hardware GPU to lavapipe otherwise kept showing the last
  hardware frame. Under wine on Wayland the child window is there from
  the start: wine keeps a window's old surface showing, and under cage a
  window moved to another GPU stopped drawing.
- Under wine the other renderers' GPUs are listed at `fnl_init()`, before
  the window's renderer is built, rather than after its first frame: a
  Direct3D 12 window on NVIDIA under weston or cage aborted while Vulkan's
  were being listed beside it.
- The titlebar's open drop-down list is drawn over the caller's text as
  well as its rectangles; a caller's readout under it no longer shows
  through.
- The library's titlebar keeps its checkboxes and size drop-down as it
  keeps its buttons: the window's floor is wide enough for all of them
  (556 points; 583 where the window is the output), and in a window too
  narrow for the title as well, the title is what is dropped. The controls
  no longer give way to the title.
- On Windows, a maximized window made fullscreen reports it
  (`FNL_EVENT_WINDOW`, and the area without the bar) on a monitor whose
  work area is the whole monitor -- no taskbar there, or wine on an X
  server with no panel. It went fullscreen and said nothing, since the
  window kept its size.
- Under wine, the wheel is read from raw input while the window has the
  focus and the pointer, so a step is one `FNL_EVENT_SCROLL` of its own.
  Wine's server could lose a step it merged into the previous one's
  message; on its Wayland driver, about one pair of steps in forty came as
  a single notch. Windows is unchanged.
- KMS: a move from OpenGL, or from Vulkan's copy path, to a GPU that takes
  the display no longer crashes inside Mesa's driver: the backend's own
  page-flip event, left in the DRM node's queue, was read by the driver's
  wait thread as one of its own images. The queue is emptied before the
  node is lent and after each mode set (DESIGN *KMS: no window server*).
- KMS: no framebuffer is removed while a plane shows it. The backend takes
  the output back with a black frame of its own before a display swapchain
  is destroyed, keeps its own buffers across a change of size until the
  new ones show, and at exit sets every CRTC back to what it showed at
  start, the console as a rule. On amdgpu each such removal was a kernel
  `WARNING` with a stack in the journal (DESIGN *KMS: no window server*).
- KMS: without vsync the copy path's and OpenGL's flip is asynchronous
  (`DRM_MODE_PAGE_FLIP_ASYNC`): the frame goes out at once and tears, as
  IMMEDIATE does on a window server, where the driver takes the flag, and
  flips at the vblank as before where it does not. Vulkan's display path
  stays FIFO, the one mode Mesa offers.
- KMS: `FNL_GPU_DRIVER` moves an NVIDIA GPU between nouveau and NVIDIA's
  own kernel module with the window open, and is refused with a line under
  a window server, which may hold the GPU itself. Set, the GPU list has an
  entry `<GPU>, on <driver>` that `fnl_request_gpu()` and the titlebar's
  GPU box take; the renderer is built again on Vulkan on the other driver.
  While the move runs the window is drawn on another GPU -- Intel's or
  AMD's, or Mesa's CPU rasteriser, Mesa's drivers alone -- so `on_gpu_lost`
  and `on_gpu_created` come twice for it; where that cannot be, its frames
  pause for a second or two, with a line. A driver's name (`nouveau`,
  `nvidia`) also binds it before the first frame. The move is
  `tools/gpu-driver.sh`'s, as root, asked through the socket
  the harness's `--setup` puts in front of it for the group
  `fenestal-gpu`, where a move outlives the program and one killed halfway
  is bound again by the service, or through sudo where there is none;
  `FNL_GPU_DRIVER_SOCKET` names another socket. No move is offered for
  the GPU whose card the window is scanned out on, which the backend
  holds. An OpenGL window can move too, NVIDIA's own OpenGL included:
  while it is set the library closes `libEGL.so.1` between OpenGL's
  spells, since glvnd left loaded keeps NVIDIA's driver holding or blind
  to the GPU, and OpenGL draws on a GPU under nouveau through Zink (it
  sets `NOUVEAU_USE_ZINK=1` where the environment has none, the one
  variable it writes). Where something else keeps NVIDIA's driver in the
  process, the move is not made and no move is offered after it, with a
  line.
- Vulkan: the instance extensions are asked for once an instance, where
  each optional one asked again, and each asking loads every driver's
  library. A machine with NVIDIA's driver installed and its module not
  loaded paid about 2.5 s a load.
- Vulkan: the pipeline cache file is one a device,
  `fenestal.pipeline_cache-<uuid>` by the device's own cache UUID, where
  one file held the last device's cache alone and a window moved between
  two drivers of one GPU began each build cold and wrote it at every
  move. The old `fenestal.pipeline_cache` is not read.
- OpenGL: the other renderers' GPUs are listed before OpenGL's display
  opens, where they were listed after the first frame beside it: NVIDIA's
  Vulkan driver terminates NVIDIA's EGL display when an instance beside
  it ends, which only a context already current survived. And a display
  terminated under the renderer -- by another library's instance -- is
  opened again at the next recovery, with a new context and surface,
  where the surface was retried for ever.
- A move to another renderer or GPU says what its build took, by step:
  `rebuilt on …, drawn with … in 529 ms (instance 180, surface 181,
  objects 169)`.
- A still window that draws only to show the figures -- the metrics
  panel's, or `fnl_set_cost_sampling()`'s -- stays at rest: on X11 those
  frames, a fifth or a half of a second apart, no longer read as missed
  ones and deepen
  the display queue for the next frames that move. Under wine, where a
  thread's CPU time is not known, `fnl_frame_cpu_ms()` leaves them out as
  it does everywhere else.
- Win32: a press in the window takes the mouse, so a button released
  outside it is still released for the caller and the titlebar; a press
  that starts a move or resize by the system is released as the system
  takes it. Alt+F4 closes the window, and Alt with a letter no longer
  beeps.
- X11: under a window manager that syncs a resize, the last event of a
  gesture -- the release that ends a drag of the border -- is no longer
  held until something else wakes the window.
- Wayland: a copy followed by a paste in the same turn pastes what was
  copied, not the clipboard before it -- even while an earlier paste is
  still arriving, which it then answers too -- and a keymap the
  compositor says is larger than its file is refused rather than read
  past its end.
- X11: a paste is asked, and the clipboard taken by a copy, with the
  server's time rather than `CurrentTime`, as ICCCM wants; a late answer
  to a paste given up -- a slow owner's, after the deadline -- is no
  longer taken for the next paste's; the pieces of a large one cut short
  land where the next transfer does not read. A paste asked after a copy,
  while an earlier paste is still on its way, answers with what was
  copied, as on Wayland.
- The titlebar's open drop-down acts only while the library's bar shows
  it: under `fnl_titlebar_custom()` or in fullscreen a press no longer
  lands on its hidden rows or boxes, the list is put away rather than
  coming back with the bar, and a checkbox pressed while a list is open
  only puts the list away.
- macOS: `fnl_output_name()` names the second of two monitors of one model
  as `fnl_output_name_at()` lists it, "DELL U2720Q (2)", so the name a
  window reports moves it back to the same monitor.
- KMS: a tablet or touchscreen no longer creeps right and down while the
  pointer is captured, nor jumps at a new touch; and on a console with two
  layouts each group keeps its own key type, which an `augment` no longer
  replaces.
- X11: a fullscreen or maximized window moved to another monitor
  (`fnl_request_output()`, the output box) is put back, when it leaves
  that state, where it was on the first monitor's terms, not in the new
  one's corner.
- The GPU ranking keeps two monitors of one model apart on macOS, where
  the second is named "(2)": each is calibrated for itself.
- `fnl_vulkan_gpu()`, `fnl_vulkan_scene_layout()`, `fnl_d3d12_gpu()` and
  `fnl_metal_gpu()` were any thread's and are now the render thread's,
  from `on_gpu_created`, `on_record` or `on_overlay`: they read the
  device and its objects, which a move to another GPU replaces under
  them, and return false on any other -- the thread that called
  `fnl_init()` counting as the render thread while none runs. OpenGL's,
  Direct3D 12's and Metal's scene layouts, `fnl_gl_proc()` and
  `fnl_gl_version()` stay any thread's.
- Direct3D 12: a failed setup of the Direct3D 11 present no longer leaves
  half of it to be used, and an adapter named by `FNL_GPU` is no longer
  left referenced at every build.
- OpenGL: a frame that showed nothing -- no drawable on macOS, no buffer
  on KMS -- is no longer counted as presented, and `fnl_present_mode()`
  on macOS no longer reads the renderer's state from another thread.
- Win32: `fnl_request_output()` on a maximized window moves the window,
  maximized, where it moved only the window's restored rectangle and left
  the window itself where it was until a restore.

## 1.1.0 (before the renumbering)

- X11: where every swapchain made at the window's size is out of date at
  once, as NVIDIA's driver can leave it after a drag on a window nobody
  manages, the library widens the window by a pixel and back, which frees
  it. The window keeps its size; a program may see one resize there and
  back.
- Wayland: the late-latch hold backs off where a compositor answers a late
  frame a little late rather than a whole period late, as weston does for
  NVIDIA's driver. That pairing drew at 40 fps and now draws at 60.
- KMS: the titlebar has no minimize or maximize button, since the window is
  the output and can be neither; fullscreen sits beside close. Beside the
  checkboxes it lists the output's display modes, refresh and all, and the
  card's connected outputs: a pick sets that mode, or moves the window to
  that output at its preferred mode and turns the one left off. It has no
  *Scale scene* box, since no pick there sets the scene's size;
  `fnl_set_scene_size_px()` still does. A monitor plugged in joins the
  list, one plugged back in is the output it was, and the window leaves an
  output unplugged for another, or waits, drawing nothing, until one
  comes.
  `fnl_mode_count()`, `fnl_mode_get()`, `fnl_mode_current()` and
  `fnl_request_mode()`, and `fnl_output_count()`, `fnl_output_name_at()`
  and `fnl_request_output()`, are the same for a program, with `FnlMode`;
  elsewhere the lists are empty and the requests do nothing.
  `fnl_request_size_pt()` does nothing on KMS, as before. A mode or output
  that will not show is gone back from, with a warning. Where the GPU
  drives the display itself a switch rebuilds the device as a lost surface
  does, so `on_gpu_lost` and `on_gpu_created` run; on the copy path it is a
  resize.
- The automatic GPU choice ranks Mesa's NVK on an NVIDIA GPU older than
  Turing after an integrated GPU: it runs at boot clocks there, and on
  Pascal nouveau's runtime suspend garbles the text's atlas. A name or an
  index (`FNL_GPU=nvidia`) still chooses it, and the atlas then goes in
  system memory, which the suspend does not touch.
- Wayland: the window geometry and the buffer scale are sent immediately
  before the present they describe. Sent earlier, a restore from
  maximized could reach the commit of an older frame, and weston 15
  closed the connection over it. The ack of a configure goes ahead of the
  geometry when the window leaves maximized or fullscreen, so weston 15
  applying an update it held back for a FIFO barrier no longer finds the
  restored geometry against the maximized state.
- KMS: a GPU chosen by name or index that does not drive the display --
  the NVIDIA GPU of a laptop whose panel is on Intel -- renders the frames,
  and they reach the display by the copy path that was lavapipe's: read
  back, written into the display's buffer, flipped. Before, the display's
  own GPU was used and the choice was ignored with a warning. The copy
  path reads back from cached system memory where the device has it,
  which on NVK takes a 1920x1080 frame from 425 ms to about 8. An index
  there counts the driver's enumeration, as the startup log of the copy
  path lists it, where before only the display's own GPU was counted: on
  a laptop whose NVIDIA GPU is enumerated first, `FNL_GPU=1` is now that
  one.
- `FNL_EVENT_OUTPUT` (17): the window is on another output, or its output
  changed size. `ev.output` is the size in points; the name is
  `fnl_output_name()`. A caller that compared the name once a frame can
  wait for this instead.
- X11 with no window manager: a window left on an output that is switched
  off is moved onto the primary monitor, as a manager would.
- X11: keys are named by the XKB keymap's key names, so a server whose
  keycodes are not evdev's names them by position too.
- X11 with no window manager: a drag the library runs itself moves the
  window's width in steps of 16 pixels, which keeps Mesa's software
  present from showing its row padding down a widened edge. A size the
  caller asks for is never rounded.
- X11: the window's background is the titlebar's colour above and black
  below, which is what a widened window shows until its next frame.
- `--frame-times` lines end with `period`, the spacing's estimate of the
  display period in milliseconds, zero where none is learnt.
- A fourth platform, `FNL_PLATFORM=kms` (`./build.sh kms-vulkan`): a Linux
  console with no window server. The window is one output at its preferred
  mode, maximized for its whole life; `fnl_window_system()` says `"KMS"`.
  It links Vulkan and pthreads, reads `/dev/dri` and `/dev/input` itself
  (groups `video` and `input`), takes the layout from `xkbcli`, and grabs
  the keyboards while it runs. A device offering
  `VK_EXT_acquire_drm_display` presents the display; on any other --
  lavapipe -- each frame is drawn headless and copied on.
  `FNL_KMS_OUTPUT` names the output.
- Wayland: one line at open names the optional globals the compositor did
  not offer, where it left any out.

## 1.0.0 (before the renumbering)

The API is frozen for 1.x: see `fenestal.h` *stability* and DESIGN
*Compatibility*. This is the 1.0.0 of the numbering the 0.9.0 section
above replaced; the release named at the top of this file is the current
one.

- `libfenestal.a` exports the API and nothing else. It is one partially
  linked object, LTO-optimised with gcc, so a program can define its own
  `app_event` or `create_swapchain` without colliding with ours.
- The shared object's symbols are versioned `FENESTAL_1_0`; its file is
  `libfenestal.so.1.0.0`, its soname still `libfenestal.so.1`.
- `fnl_run()` called off the thread that called `fnl_init()` returns
  `FNL_ERR_INVALID_ARGUMENT`; `fnl_shutdown()` called from a callback logs a
  line and does nothing instead of deadlocking.
- Every enum's values are now written out (`FnlLogLevel`, `FnlEdge`,
  `FnlTextSize`, `FnlSceneTarget`, `FnlGpuBackend` gained explicit numbers,
  all equal to what they had). `FNL_DEPRECATED` is new.
- `FnlInitDesc::scale_override120`, `gpu_index` and `late_latch_fixed` are
  marked `UNSTABLE` and are outside the 1.x promise.
- A lifetime that installed the signal handlers no longer leaks its wakeup
  descriptors; teardown waits out a handler still in flight before freeing.
- `FNL_EVENT_SCROLL` is in notches on every platform: one wheel click is 1.0.
  Wayland delivered the compositor's axis units, about ten to a click.
- A window whose frame would show what the last one did draws nothing: no
  submit and no present until a change, an event, a size or
  `fnl_invalidate()`. A still window cost 2-3% of a core on a GPU and 85%
  under Mesa's software rasteriser with its X server. `fnl_fps()` then
  keeps the rate last drawn at, and `--frame-times` prints `frame at rest`.
- Behaviour that differed between platforms now matches:
  - Win32 no longer hands a click to the window manager while the pointer is
    captured;
  - a caller's `fnl_begin_move()` or `fnl_begin_resize()` no longer leaves a
    titlebar double-click half-armed on X11;
  - `fnl_request_size_pt()` below the window's floor is raised to it on every
    platform;
  - a maximize on Win32 is drawn without waiting for the frame pacing;
  - a held modifier no longer repeats in text mode on Win32;
  - a Wayland paste past 64 MiB is refused, as on X11;
  - the library's own close button posts `FNL_EVENT_CLOSE`, as a close
    from the window manager always did;
  - on X11 with no window manager, a maximized window that leaves
    fullscreen is maximized again, as it is under one, and not restored
    while still reporting itself maximized;
  - on X11 the frame loop is never spaced by less than the refresh of the
    monitor the window is on, which RandR reports: a driver whose present
    blocks on nothing, as Mesa's software one does, drew up to 150 frames
    a second for a 60 Hz panel, resting and resizing.


## 0.x

Pre-release. The window, the device, the swapchain, the render thread and the
text overlay, on Wayland, X11 and Win32 over Vulkan; DESIGN.md records how
each part came to be as it is. No compatibility was promised.
