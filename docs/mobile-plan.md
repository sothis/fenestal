# Android and iOS: a plan

Written 2026-11-29 against `b42a7bf` (1.0.0), by reading the tree: nothing
here was built or run for it, no Android device or emulator is one the
harness drives, and no signing identity is assumed. It is a plan for a
post-1.0 release, not a spec -- the decisions in section 10 become DESIGN
*Android* and DESIGN *iOS*, with their measurements, before the platform
code is written.

Revised 2026-12-15 against `b97844f` (1.2 in preparation; 1.1.0 the last
tag): line numbers are HEAD's there; the release numbers 1.1 and 1.2 are
taken by other additions, so the phones are 1.3 and later (D1); M5's
offset is corrected; the audio streams, which came after this plan, are
M26; and touch, with the pen and the gamepads beside it, is designed in
`docs/input-devices-plan.md`, which M3 and M8 now follow.

Revised 2026-12-16, at the 1.2.0 release: M3's touch, the pen and the
gamepads shipped in 1.2 (DESIGN *Touch and pen*, *Gamepads and joysticks*),
with M8's `touch` and `pad` tools on the MCP port; section 2 is the tree as
1.0 had it, and the phones' own work, M3 aside, is unchanged. 1.2 also
ended both descriptors in bools, so M5 is checked against that below.

**The verdict.** Both platforms are reachable, and everything they need of
the API is an addition a 1.x can make. Neither is a port: each is a new
backend, a renderer bridge of a few dozen lines, and a platform shim for
input, text and lifecycle. The renderers are nearly free -- Android's
Vulkan surface is one more file beside `surface_wayland.c`, and iOS is the
same Metal and `CAMetalLayer` the macOS renderer already presents into.
The work is the window model, which is desktop-shaped by design, and the
input that replaces a mouse and a keyboard.

Proposed release shape (decision D1): **the input API first, then a minor
that adds Android and one after it that adds iOS** -- 1.3 and later, 1.2
being in preparation -- all additive-only, so the 1.0 promise holds
unchanged.

---

## 1. What the tree already gives

- **Two dispatch tables, one platform per build.** `FnlBackendVtbl`
  (`src/core/backend.h:74`) already declares every entry a mobile backend
  needs, and several that exist for exactly this shape:
  - `text_input_changed` is "for a window server that has to be asked to
    compose. A no-op where there is nobody to ask" (`backend.h:418`) --
    which is the soft keyboard's show/hide;
  - `clipboard_set` / `clipboard_request` with the "always answer with an
    event" rule (`backend.h:421`) fit a platform clipboard;
  - `invites == false` with `backend_frame_wait_shown` is the Cocoa model
    (`src/backend/cocoa/cocoa.m:2746`, `:2769`), and a mobile surface is
    throttled by the present in the same way;
  - `window_on_screen`, `present_window_hold`, `present_pixels` have
    no-op forms already written (`backend.h:500`).
- **The bridges are one file per real pair** (`DESIGN *One build per
  operating system*`), found by `FnlBackendVtbl::id`; a new pair adds
  files and changes no core.
- **The loop can be the platform's.** `fnl_pump()` is documented "for a
  caller that has an event loop of its own" (`fenestal.h:1395`) --
  `UIApplicationMain` on iOS, `ALooper` on Android. The render thread's
  entry, exit and lifetime are already split from the pump's.
- **Vulkan's needs are modest and already partly mobile.** The device
  wants the swapchain and treats everything else as optional
  (`src/renderer/vulkan/device.c:1267`); the portability subset is enabled
  wherever offered, for MoltenVK's sake (`device.c:1356`); the loader
  names include `libvulkan.so`, which is Android's (`vk_load.c:47`).
- **Metal is layer-based, not view-based.** `surface_cocoa.m:18` returns
  the `CAMetalLayer` the backend made; the MSL compiles on the device at
  run time (`src/renderer/metal/device.m:96`), and MSL 2.1 is what the
  build targets (`CMakeLists.txt:797`) -- iOS 12 and later. No AppKit type
  appears in the Metal renderer, so it carries to iOS as it stands.
- **Scale is 120ths** (`fenestal.h:1114`), and Android densities land on
  it exactly: `densityDpi * 3 / 4` is a whole number for every bucket
  (420 dpi is 315, 440 is 330, 480 is 360). iOS's 2x and 3x are 240 and
  360.
- **Loss, occlusion and rebuild already exist.** The surface is remade
  after a loss and the swapchain retired rather than destroyed
  (`renderer.h` *per-frame surface*), which is the shape of Android's
  `TERM_WINDOW`/`INIT_WINDOW` pair.
- **Driving from inside exists.** The MCP port (`src/core/mcp.c`) is
  input into the program, and `tools/drive/round.c --command` and
  `mcp_check.c --command` drive a program through a bridge. A mobile
  round is mostly a driver that gets the bridge in place.
- **The build pattern exists.** One build per OS, cross trees borrowing
  `build/linux/linux-x86_64-v2/release`'s bake, a pinned SDK fetcher
  (`tools/macos_sdk.c`), `build.sh` targets -- each has a precedent.

## 2. What is missing

Four things, in the order they bind:

1. **The window model.** The bar is promised "never the window manager's
   frame, and never none" (`fenestal.h:28`), and `deco_client()`
   (`src/core/app.h:3075`) gates the titlebar's drawing, the controls,
   the hit test, the resize edges, the cursor and the size floor
   (`src/core/draw.c:224`, `:267`; `src/core/controls.c:1184`, `:1312`;
   `src/core/decor.c:100`, `:265`; `src/core/frame.c:1623`). Full
   screen is the only state that drops the bar. A phone has no titlebar,
   no resize edges, no pointer and no window manager to hand a drag to.
2. **Touch.** It is outside 1.0 on purpose (`fenestal.h:86`), there is no
   `FnlKey`/`FnlEvent` for it, and the only touch today is KMS reading a
   touchscreen as a pointer.
3. **Text entry.** Android has no C input-method API at all: the soft
   keyboard and its composition need JNI into a Java class. iOS has
   `UITextInputClient`, the same protocol shape Cocoa already implements
   as `NSTextInputClient`. Hardware keys need a key table each.
4. **Lifecycle.** Android destroys the `ANativeWindow` on pause and may
   recreate the whole activity; iOS suspends and kills at will, and
   `fnl_run()` cannot own the process when `UIApplicationMain` must.
   Surface loss is handled; "the window is gone until further notice" and
   "no frames in the background" are not.

And two that are not code: **toolchains and signing** (NDK here, Xcode
there) and **verification** (no device, no emulator in use, no iOS runner
here).

## 3. The API surface: additions only

Every item below is additive under the 1.0 rules. The one place that is
not is the *prose* promise -- the bar is "never none" and touch is "what
1.0 is not" -- and it is edited, with a `CHANGELOG.md` line, in the
release that changes it.

### M1. Backend values

Append `FNL_BACKEND_ANDROID` and `FNL_BACKEND_IOS` to `FnlBackend`
(`fenestal.h:278`), to `BackendId` (`backend.h:47`) and to its
`FNL_STATIC_ASSERT` pair. Add a `__ANDROID__` branch before the Linux
list and a `TARGET_OS_IPHONE` branch before `__APPLE__` in
`FNL_BACKENDS(X)` (`backend.h:455`); include `<TargetConditionals.h>`
there, which is C. Each names `backend_always_present()` for `absent()`,
as KMS's one-backend case has it. `fnl_backend_name()` answers "Android"
and "iOS"; `FNL_BACKEND` still names it, and naming another is a failure,
as everywhere. `FNL_RENDERER` is unchanged: Vulkan, or Metal.

### M2. No decorations, without a public field

Add a vtbl bit, `decorates` (data like `is_output`, `backend.h:162`), and
have `deco_client()` read it -- which means its signature grows to take
the `App` (or an `app_deco_client(a, fs)` beside it). With it false:

- the bar is never drawn (`draw.c`), the controls never exist
  (`controls.c`), `deco_hit()` and the resize edges do nothing, the size
  floor is 1 by 1, `deco_cursor()` has no edge or bar to choose and answers
  the caller's shape, and `begin_move`/`begin_resize` are never asked;
- `fnl_titlebar_reserve()`, `fnl_titlebar_custom()` and
  `fnl_begin_move/resize()` answer false, documented as "no bar here";
- fullscreen, maximize and minimize are not asked of the backend;
- the presentable area is the window (`frame.c`'s `bar_h` is 0).

The alternative -- a public `no_decorations` field -- is rejected for now:
the backend knows the answer before the caller does, and no desktop
program is asked to change. It stays an option if a desktop caller wants
a barless window (D5).

### M3. Touch

Designed in `docs/input-devices-plan.md` I1 and I2, for the desktop's
touchscreens as well; what follows is its summary. Append event types:
`FNL_EVENT_TOUCH_DOWN`, `_MOVE`, `_UP`, `_CANCEL` (after
`FNL_EVENT_OUTPUT_LIST`, wherever the release appends). One event
per point per change, in logical points, with the point's id so a
multi-touch sequence is reconstructible; 24 bytes of fields, 32 with
their padding, which is exactly the room the frozen `FnlEvent` has (48;
the union has 32 bytes after `type`, `input_age` and `time`):

```c
typedef struct {
    int    id;        /* the contact, stable for its sequence */
    double x, y;      /* logical points, as a motion event's */
    float  pressure;  /* 0..1, or 1.0 where the device has none */
} FnlTouchEvent;
```

No snapshot getter: each change is one event, as motion and scroll
already are. `input_age` carries the device stamp where there is one
(both platforms stamp monotonic time). Add the echo lines
(`src/core/echo.c`) and the `tools/check-tables.c` row (every event
named). No new function is needed; were one added, `tools/headercheck.c`'s
`CALLERS` rule would want a caller, and the testbed drawing points is the
natural one.

### M4. App lifecycle

Append `FNL_EVENT_SUSPENDED` and `FNL_EVENT_RESUMED` (empty payload, or
`FnlWindowEvent` if a reason word is wanted). Posted by the diff in
`events_post_state()` (`src/core/events.c:292`), never at the site that
knows, which is the rule for every notification. While suspended the
frame does not present (`window_on_screen` false), the swapchain is
dropped, and the device may follow; resumed rebuilds through the same
recovery path. This is the event an application uses to stop audio or
animation, and the one a test asserts on. If it proves redundant with the
user's own `window_on_screen` observation it can be dropped before the
release ships (D11). An audio stream has no window and so no queue to
receive it: what suspends the streams is M26's.

### M5. A platform handle

Append `const void *platform` to `FnlInitDesc` (behind `size`), whose
documented meaning is the backend's: Android's `struct android_app *`
from `android_main`; NULL elsewhere, and ignored elsewhere. Appended after
the last field, which in 1.2 is `pads_in_background`, a bool, at 178 of
184 bytes: a pointer starts at the old size, pointer-aligned, so it grows
the struct and is not the tail-padding trap (`docs/api-1.0-plan.md` A10),
which a field smaller than the padding would fall into. Its offset is the
one `tools/abi/` records when it lands. The second-window
descriptor (`FnlWindowDesc`) gains nothing: both mobile backends refuse a
second window (D10).

### M6. Keys

Add a table each: Android's `AKEYCODE_*` to `FnlKey` (a new
`src/backend/android/android_keys.h`, beside `evdev_keys.h`) and iOS's
`UIKey`/`UIPress` mapping inside `src/backend/ios/ios.m`. The invariant
"a key is a row in four places" becomes six, and `KEY_NAMES`
(`src/core/echo.c`) and `tools/check-tables.c` are extended to say so.
Android's volume keys map to the existing
`FNL_KEY_VOLUME_*`/`FNL_KEY_MUTE`.

### M7. Run model, documented and not changed

On Android `fnl_run()` fits inside the app glue's loop and stays the
ordinary entry. On iOS `fnl_run()` returns `FNL_ERR_UNSUPPORTED` with a
log line: `UIApplicationMain` owns the process's loop, so the program
calls `fnl_init()` from its delegate and `fnl_pump()` from a
`CADisplayLink` or the main run loop's observer, then `fnl_stop()`. The
comment on `fnl_run()` gains the sentence; no signature changes.

### M8. MCP on mobile

Two changes, both inside `src/core/mcp.c`; the `log` tool already carries
what the program writes, so nothing is owed there:

- an abstract socket where the platform has no writable path -- Android's
  app sandbox has no `$XDG_RUNTIME_DIR`, and `adb forward
  localabstract:<name>` is the way in; `FNL_MCP=@name` (or a documented
  abstract form) is the least surprise;
- a `touch` tool, beside `pointer`, so a round injects contacts through
  the same path the backend's input would take (DESIGN *Driven from
  inside*). It lands with the input API, beside a `pad` tool
  (`docs/input-devices-plan.md` P1), and the desktop rounds use it first.

### Not an API change

Text (`fnl_set_text_input()`, `FNL_EVENT_TEXT`, `FNL_EVENT_COMPOSE`,
`fnl_compose_text()`), clipboard (`fnl_clipboard_request/text()`), scale
(`FNL_EVENT_SCALE`), resize (`FNL_EVENT_RESIZE`), the frame and renderer
tables: all reused as they stand.

### The ABI rules this must obey

- Enum values appended only; `FnlEventType`'s `_COUNT` grows.
- `FnlEvent` does not change size: the union takes the touch payload, and
  the `FNL_STATIC_ASSERT` on 40/48 stays.
- Descriptor growth behind `size`; never a field in tail padding. In 1.2
  both descriptors end in bools -- `FnlInitDesc` with
  `pads_in_background` at 178 of 184 bytes, `FnlWindowDesc` with
  `no_touch_pointer` at 96 of 104 -- so each has tail padding a small
  field would fall into; a pointer appended starts past it, which is why
  M5 appends a pointer and M2 avoids a descriptor field altogether.
- New symbols get their node in `fenestal.map` (one per minor, after
  `FENESTAL_1_2`), the baseline `tools/abi/fenestal-1.abi` grows,
  `tools/abidump.c` is extended to dump the new enum values, and
  `CHANGELOG.md` gets its line per release.

## 4. Android

### M9. Build

- A toolchain file, `cmake/android.cmake`: `CMAKE_SYSTEM_NAME Android`,
  `CMAKE_ANDROID_ARCH_ABI` from `FNL_ANDROID_ABI` (arm64-v8a, and x86_64
  for the emulator), `CMAKE_ANDROID_API` from a cache variable (D2),
  `CMAKE_ANDROID_STL none` -- the library is C and needs no STL.
- `tools/android_ndk.c`, modelled on `tools/macos_sdk.c --fetch`: finds
  or fetches one pinned NDK, or names the one `ANDROID_NDK_HOME` gives.
- `build.sh android [release|asan]`: the cross tree borrows
  `build/linux/linux-x86_64-v2/release`'s bake as the Windows and macOS trees do
  (`tools/mkfont` links FreeType and runs during the build). The sweep
  skips it with one line where the NDK is missing.
- 32-bit ABIs are refused: the API's "32-bit targets" non-goal holds.

### M10. The backend

`src/backend/android/android.c` and `android_state.h`, built around the
NDK's `android_native_app_glue` (or a GameActivity host later):

- `host_open` takes the `android_app` M5 handed it -- the consumer's
  `android_main(struct android_app *state)` is the entry -- and keeps the
  looper; `window_open` waits for the first `INIT_WINDOW`, pumping the
  looper while it waits, as the seam's "block until configured" asks;
- `pump` is `ALooper_pollOnce(timeout_ms)`, dispatching lifecycle
  (`LOOPER_ID_MAIN`) and input (`LOOPER_ID_INPUT`); `wakeup` is the
  looper's wake or the pipe;
- `invites == false`, `frame_wait = backend_frame_wait_shown`,
  `window_on_screen` from the app's state (`APP_CMD_*`), `is_output`
  false (the surface is not the output: it rotates and may share the
  screen), `decorates` false (M2);
- `present_pixels`, `set_geometry`, `ack_configure`, `apply_scale`,
  `pointer_warp`, `set_title`, moves and resizes are no-ops;
- one output published from the display's metrics, so the output getters
  answer something true;
- `update_scale` from the display density, `s120 = densityDpi * 3 / 4`.

### M11. The Vulkan bridge

`src/renderer/vulkan/surface_android.c`: the `VkBridge` table with
`VK_KHR_android_surface`, `create_surface` from the `ANativeWindow`, and
the instance extension named as the others do. Two device-side details:

- **pre-rotation.** Android reports `currentTransform` on the surface
  capabilities; the swapchain must be made at `preTransform =
  currentTransform` and the image size transformed accordingly, or the
  compositor rotates every frame (and a portrait device is always
  rotated). `swapchain.c` currently assumes identity; this is the one
  genuine renderer change.
- **portability subset** is already enabled where a device offers it;
  Android devices with Vulkan 1.1 and the subset take the same path
  MoltenVK does. `VK_EXT_swapchain_maintenance_1` and the timing
  extensions stay optional, as they are.

### M12. Input

- Touch events from the `AInputEvent` motion stream: each pointer's
  `AMotionEvent_getAction` (down, move, up, cancel) becomes one of M3's
  events, in logical points.
- The first finger also drives the pointer, as on the desktop since 1.2,
  unless the program set `no_touch_pointer`; a mouse or trackpad
  (`AINPUT_SOURCE_MOUSE`), which Android also allows, feeds it too.
- Hardware keys through `AKeyEvent` and M6's table; text never comes as
  key codes -- it comes from the IME (M13).

### M13. Text and the IME

The one structural break. `src/backend/android/android_jni.c` plus a Java
class shipped in the tree (`platform/android/java/org/fenestal/
FnlInput.java`, decision D7):

- `text_input_changed` shows or hides the soft keyboard
  (`InputMethodManager`) and starts or stops an `InputConnection`;
- committed text arrives through `InputConnection.commitText` and
  `app_text_utf8()`; composing text through `setComposingText` and
  `app_compose_set()`, which already delivers `FNL_EVENT_COMPOSE` and is
  read by `fnl_compose_text()`;
- the class needs the activity and the view, so the app glue hands over
  what JNI needs at `INIT_WINDOW` (`ANativeActivity`'s VM and the Java
  object).

The contract "a consumer links fenestal plus the system's own libraries"
grows a Java class the app must compile -- the truthful statement of
Android's IME, and a line in README and DESIGN. It is what SDL and every
other NDK app with a text field does.

### M14. Clipboard

JNI to `ClipboardManager`, synchronous: `clipboard_set` writes,
`clipboard_request` reads and always delivers (`app_clipboard_deliver()`,
empty when there is none). No `ClipIn` deadline machinery: that exists for
a peer process over a socket, and binder is synchronous.

### M15. Packaging and the testbed

- `platform/android/` holds a Gradle app module: manifest, the Java glue,
  and an `externalNativeBuild.cmake` pointing at the tree's
  `CMakeLists.txt` (its own consumer lines, as `demos/README.md`
  prescribes for a demo).
- The testbed needs an entry that is not `main()`: split
  `testbed/main.c:1657` into `testbed_main(argc, argv)` and a thin
  `main()`, and add `testbed/android_main.c` calling `testbed_main` from
  `android_main`. Args come from a small config, or the app's intent
  extras, the way `--gpu=` and friends are given today.

## 5. iOS

### M16. Build

- `tools/ios_sdk.c --fetch`, modelled on `tools/macos_sdk.c`: copy
  `iPhoneOS.sdk` and `iPhoneSimulator.sdk` once from the Mac, pinned by
  SHA-256, into `~/.local/state/fenestal/ios-sdk/`.
- `cmake/ios.cmake` and `cmake/ios-simulator.cmake`: clang targeting
  `arm64-apple-ios<min>` (and `arm64-apple-ios<min>-simulator`,
  `x86_64-...-simulator`), `ld64.lld` with `-platform_version ios`, a
  bundle layout (`Fenestal.app`) with `Info.plist`, and `fenestal_usage`
  gaining `-framework UIKit -framework QuartzCore -framework CoreGraphics`
  beside Metal. No `lipo` join: one slice per tree, where the macOS tree
  is universal because it runs on both Macs.
- Objective-C and ARC are already enabled for `APPLE`; the AppKit paths
  are gated so that `if(APPLE)` stops meaning "macOS" wherever it now
  does.
- `build.sh ios [release|gc]`; the sweep builds it where the SDK is.

### M17. The backend and the run model

`src/backend/ios/ios.m` and `ios_state.h` (Objective-C under ARC, as
Cocoa is), plus the `TARGET_OS_IPHONE` branches in `backend.h` and
`CMakeLists.txt`:

- the window is a `UIViewController` whose view is a `UIView` subclass
  with `+layerClass` `CAMetalLayer`; the layer is the bridge's object, as
  `cocoa_state.h:57` holds Cocoa's;
- `fnl_init()` is called from the app delegate's launch; `fnl_pump()` is
  called from a `CADisplayLink` (or a run-loop observer) for the app's
  life; `fnl_stop()` on termination. `fnl_run()` refuses with one line
  (M7);
- `decorates` false, `is_output` false; `window_on_screen` from
  `UIApplication.applicationState`; `frame_wait` shown, as Cocoa's;
- `update_scale` from `UIScreen.mainScreen.scale` (2.0 or 3.0, and the
  `nativeScale` where they differ on a scaled display).

### M18. The Metal bridge

`src/renderer/metal/surface_ios.m`: `mt_bridge_layer()` and
`mt_bridge_occluded()` against the iOS state, the siblings of
`surface_cocoa.m`. The renderer itself is untouched: device, targets,
overlay, shaders and the runtime MSL all carry. One detail is iOS's own:
`CAMetalLayer.maximumDrawableCount` and `displaySyncEnabled`, and the
`CAMetalLayer`'s drawable size following the view's bounds at the
surface scale (the bridge's job, as Cocoa's is).

### M19. Input, text and clipboard

- `touchesBegan/Moved/Ended/Cancelled` become M3's events;
- `UITextInputClient` on the view: `UIKeyInput` for plain text,
  `setMarkedText` for composition, the caret and selection rectangles
  from the library's text measure (Cocoa's `NSTextInputClient` is the
  model to port);
- hardware keyboards: `pressesBegan/Ended` and `UIKey` through M6's table
  (from iOS 13.4);
- `UIPasteboard` for the clipboard, synchronous, same always-deliver rule;
- the multi-touch system gestures (home, app switcher) are the OS's; no
  attempt to capture them.

### M20. Lifecycle

`UIApplicationDidEnterBackground/WillEnterForeground/WillResignActive/
DidBecomeActive` drive M4's events and `window_on_screen`; the layer's
drawables may be refused while backgrounded, which the presentation error
path already treats as a lost surface; resumed rebuilds through that same
surface recovery. Rotation is a bounds change: a resize, and a new
swapchain at the new size.

### M21. Packaging

`platform/ios/` holds the app shell: `Info.plist` (Metal, the orientations
it accepts, a minimum iOS version), the `UIApplicationMain` entry
(`testbed/ios_main.m` calling `testbed_main`), and the signing steps in a
README. The library itself is a static archive inside the bundle, as a
framework would be; no embedded dylib. Vulkan on iOS (MoltenVK, statically
linked) is out of scope (D8).

## 6. Core and shared work

- M2's `deco_client()` signature change and the sites section 2 lists.
- M4's two events in `events_post_state()` and the suspend state in
  `App`/`app.h`.
- M3's touch state (held contacts, for the cancel-on-suspend path), in
  `App`.
- `tools/check-layering.c`: the new backends' families (`ANativeWindow`,
  UIKit) classified, and the core still naming neither.
- `tools/headercheck.c`: a caller for any new function (none is proposed
  -- the touch payload rides `FnlEvent`).

### M26. Audio

The audio streams (`src/audio/`, fenestal.h *audio*) came after this plan
and want a backend on each:

- **Android: AAudio**, `src/audio/aaudio.c`, `libaaudio.so` opened at run
  time as PipeWire's library is. AAudio is API 26, which is D2's minimum
  already, so OpenSL ES is not needed. A stream that the system
  disconnects (a headset pulled, the app backgrounded) reopens on the new
  default, as the desktop backends follow theirs.
- **iOS: Core Audio's RemoteIO unit**, beside `coreaudio.c`'s, which
  enumerates devices through `AudioObject*` -- the HAL that iOS does not
  have. The session (`AVAudioSession`: category, activation, the
  interruption a phone call is) is Objective-C, in `src/audio/ios.m`; an
  interruption stops the unit, and it is started again after.
- **Suspend.** A stream has no window and no `FnlApp`, so M4's event
  reaches no stream. Either the library pauses its streams on suspend and
  resumes them after (`fnl_audio_set_paused()`'s path, from the backend's
  lifecycle), or the program does on M4's event (D13). Proposed: the
  library, since an app that keeps playing in the background breaks the
  platform's rules on both systems, and an app that wants background audio
  is the exception that would ask for it.
- `FnlAudioDesc`'s backend names grow by one each, appended.

### M22. Documentation and the tree's checks

- DESIGN *Android* and *iOS* (P0 drafts them; the release that lands each
  fills them in with measurements), the *One build per operating system*
  table, and the *Compatibility* / *Never run on the hardware* entries;
- README's build table and compatibility section; the header's stability
  block -- "what 1.0 is not" loses touch in the release that adds it, and
  "the bar is never none" gains "where the backend has a bar"; the "a key
  is a row in four places" sentence becomes six;
- `CHANGELOG.md` per release, the ABI baseline and `fenestal.map` nodes,
  and `tools/mkdist.c`'s `NEEDED` row for `platform/`.

## 7. Build, packaging and CI

- `build.sh` targets `android` and `ios`, skipped with one line where
  their toolchains are absent; `tools/check-layering.c` and
  `check-tables.c` run after them as after every build.
- Android: the Gradle module is the consumer; the library's CMake builds
  from it, or from `build.sh` for the harness's copies.
- iOS: the app shell is the consumer; the archive is joined by the app's
  link.

### M23. CI

Additive jobs only:

- `android`: Ubuntu runner, the pinned NDK, release build, no run (a
  build opens no window, as every CI tree is);
- `ios`: a macOS runner with Xcode, release build, no run;
- no checker trees in CI, which is what the schedule does here.

The API reference (`tools/mkapidoc.c`) and the ABI checks run wherever
the native tree does; a cross iOS tree cannot run the ABI dump, as the
macOS cross tree cannot (`tools/abi/check.cmake` says so).

## 8. Driving and verification

### M24. The drivers and the environments

- `tools/drive/android_driver.c` (`adb`): start the app, pump input
  (`input tap/swipe`, `input keyevent`, and text through `input text` or
  the IME), capture (`screencap`), read the MCP bridge through
  `adb forward localabstract:`; ledger through `ledger.c`.
- `tools/drive/ios_driver.c` (`xcrun simctl`): install, launch,
  screenshot (`simctl io screenshot`), and the MCP bridge through the app
  container's socket or `FNL_MCP=@name` where reachable; a device round
  adds `devicectl` and signing.
- `tools/drive/env.c`'s `CATALOG` gains
  `android-vulkan-emu@<avd>`, `android-vulkan-device@<serial>`,
  `ios-metal-sim@<sim>` and `ios-metal-device@<udid>`; `status.c` then
  prints them as `never` until their first ledger line.
- Rounds: `stress.c`'s checks declare what they need (`server-rect`,
  `wm-props`, `grab-ring`, `unminimize`, `composited`); mobile declares
  none of them and the checks skip by need, not by name. `round.c
  --command` is the C round through the driver, and `mcp_check.c` the
  port's own.

### M25. The checkers, and the first benchmarks

- Android `asan` is the plausible tree (NDK runtimes, a
  `wrap.sh` in the APK); `tsan` and `gc` are not promised. The validation
  layer is not installed on phones: the checker rounds' "proves it is
  loaded" check either has a sideloaded layer on the emulator or the
  round is skipped with the reason. iOS has no checker tree; its ASan is
  Xcode's, for a hand-run.
- Benchmarks: `pace_sweep.c` gets a column per environment once a round can
  run; the first figures are a performance measurement of the overlay
  and the text atlas on a tiled GPU (see risks).

## 9. Phases

Each phase ends with something that passes on a machine here. Estimates
are sizes, not promises.

- **P0.** D1-D12 decided, and DESIGN *Android* and *iOS* drafted: the
  decisions have a home and a rationale.
- **P1.** M1-M5, M6's scope and Android's table, M7, M8; the ABI baseline
  and `CHANGELOG.md`. Done when every existing tree and round is
  unchanged, the ABI check is green, and touch and suspend events echo
  and are tested on the testbed.
- **P2.** M9, M10, M11, M15's first half: the testbed opens on an
  emulator, draws with Vulkan, turns with rotation, and the frame is a
  screenshot.
- **P3.** M12, M13, M14: touch drives the testbed, a text field types
  through the soft keyboard with composition, and paste works.
- **P4.** Lifecycle hardening, M15 finished, M24, M25: suspend, resume,
  surface loss and a process restart survive a round; the ledger has an
  Android line; CI builds it.
- **P5.** M16, M17, M18, M21's bundle and entry: the testbed opens in the
  simulator and draws with Metal; MCP drives it.
- **P6.** M19, M6's iOS table, M20: text, composition, hardware keys,
  clipboard and background/foreground pass a round, and a signed device
  build is documented.
- **P7.** M22, M23; the two releases (D1): CHANGELOG, README, DESIGN and
  the ABI baseline agree, and both trees build in CI.

M26 goes with the phase that opens each platform's window: P2 for
Android's stream, P5 for iOS's.

P1 is the only phase that touches the 1.x contract, and it touches it
once: after it, the platforms are code behind an existing seam.

## 10. Decisions to make first

- **D1. One release or two?** Two: Android in the minor after the input
  API (`docs/input-devices-plan.md` P1), or in that one; iOS in the next.
  1.3 at the earliest.
- **D2. Minimum versions.** Android API 26 (Vulkan), the arm64-v8a and
  x86_64 ABIs; iOS 15.
- **D3. How the consumer's handle reaches the library.** M5's `platform`
  pointer, not a library-owned entry.
- **D4. Touch shape.** Per-point events (M3), no snapshot getter.
- **D5. How the bar is removed.** A vtbl `decorates` (M2); no public
  field until a desktop caller wants one.
- **D6. iOS run model.** `fnl_pump()` from the delegate and a display
  link; `fnl_run()` refused.
- **D7. The Java glue.** Shipped as source plus an AAR-able module under
  `platform/android/`.
- **D8. Vulkan on iOS.** Out; Metal first, MoltenVK a later note.
- **D9. The shared object on Android.** The static archive first; the
  versioned shared object is a Linux and FreeBSD promise, not Android's.
- **D10. A second window.** Refused on both, documented.
- **D11. Are SUSPENDED/RESUMED needed?** Keep, unless the first rounds
  show `window_on_screen` is enough.
- **D12. Which machine.** An AVD on this desktop for the emulator and the
  Mac for the simulator; a device each is hardware the lab does not have.
- **D13. Who suspends the audio.** M26: the library pauses its streams on
  suspend and resumes them after, or the program does on M4's event.
  Proposed: the library.

## 11. Risks

- **The prose promise.** "Never none" and "what 1.0 is not: touch" are
  promises in the header. Editing them in a 1.x is allowed -- they are
  not ABI -- but it must be deliberate, with `CHANGELOG.md` and the
  header's own words agreeing.
- **The Java dependency.** Android's IME breaks "a C11 library" in
  spirit; the alternative is a text field that cannot type, so the plan
  takes the break and says so in README and DESIGN.
- **Pre-rotation.** A swapchain made at `IDENTITY` on a portrait phone is
  a correct frame rotated by the compositor: slow and wrong. M11 is not
  optional.
- **Surface death on pause.** The render thread must never present into an
  `ANativeWindow` that `TERM_WINDOW` took. The handshake is an atomic
  window generation and `App::lock`, the shape `cocoa`'s layer pointer
  already has; it wants the checker to look at it.
- **Tiled GPUs.** MSAA, MLAA and the overlay's blend cost differently
  from a desktop; TAAU's history pass and the atlas at 3x (360 s120) want
  measurements before any claim is made. The metrics panel exists for
  this.
- **Android Vulkan variance.** 1.1 plus the portability subset on older
  devices, `VK_ERROR_DEVICE_LOST` on a driver reset, sparse timing
  extensions: the device code already steps past optional things, but
  the list of what a phone lacks is not known here.
- **Toolchain and signing.** No NDK in the lab by default, no Xcode for
  iOS here except the Mac's, no Apple certificate. CI covers the builds;
  the runs are a hand's, and the plan says which.
- **The harness's assumptions.** `guard()` in `env.c`, the portal and the
  X11 focus checks are desktop-shaped; a mobile driver replaces them
  with the platform's own focus and the MCP port, and the checks that
  assume a window server are skipped by need.
- **MCP on Android** needs a socket the host can reach: the abstract
  form and `adb forward` are the plan; a filesystem path in the app's
  sandbox needs `run-as`, which is not on a release device.
- **The testbed's `main`.** Splitting `testbed_main` out touches the file
  every round builds; it is mechanical, but it is the one desktop program
  the plan changes, and it must change for both platforms.

## 12. Files added and changed

Added: `cmake/android.cmake`, `cmake/ios.cmake` (and the simulator
variant), `src/backend/android/{android.c, android_state.h,
android_keys.h, android_jni.c}`, `src/backend/ios/{ios.m, ios_state.h}`,
`src/renderer/vulkan/surface_android.c`,
`src/renderer/metal/surface_ios.m`, `platform/android/` (Gradle, Java,
manifest), `platform/ios/` (bundle, plist, entry), `testbed/android_main.c`,
`testbed/ios_main.m`, `tools/android_ndk.c`, `tools/ios_sdk.c`,
`tools/drive/android_driver.c`, `tools/drive/ios_driver.c`,
`src/audio/{aaudio.c, ios.m}` (M26), and this file.

Changed: `include/fenestal/fenestal.h` (M1, M3, M4, M5, M7 and the prose),
`src/core/{backend.h, app.h, app.c, decor.c, draw.c, controls.c, echo.c,
events.c, frame.c, mcp.c}`, `src/renderer/vulkan/swapchain.c` (M11 only),
`testbed/main.c`, `CMakeLists.txt`, `build.sh`,
`tools/{abidump.c, check-tables.c, check-layering.c, mkdist.c,
headercheck.c}`, `tools/abi/fenestal-1.abi`, `fenestal.map`,
`.github/workflows/ci.yml`, `README.md`, `DESIGN.md`, `TODO.md`,
`CHANGELOG.md`, `CLAUDE.md`'s link-list and key-row sentences.
