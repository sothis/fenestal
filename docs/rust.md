# Fenestal in Rust: specification drafts

Written 2026-12-03 against `8966109` (1.0.0), by reading the tree: nothing
in it was built or run for this. The one figure measured is a link probe of
a trivial Rust library, built outside the tree. These are draft
specifications, not DESIGN: what is decided moves to DESIGN.md with its
measurements, and the questions in *Decisions owed* are the user's.

Status at 1.2.0 (2026-12-16): A.9's third addition, the recording slot,
shipped in 1.1 as `FnlFrame::slot` and `slot_count`, and the second, the
window-pass seam, is in the tree for 1.3; the other six are still to come.
The tree counts are 1.0's: 1.2 builds more (CLAUDE.md *Build*). The rest
stands as drafted.

**The verdict: bind now, do not rewrite.** Spec A wraps the C library in
two crates, `fenestal-sys` and `fenestal`. It adds no thread, queue or
allocation to the frame path, and the render thread runs a Rust scene
exactly as it runs a C one. The C library keeps its 77,000 hand-written
lines, its 1.0 ABI and its harness.

The language is not what holds back an engine or a widget framework. Four
gaps in the C seam itself do:

- no pass before the scene pass, for shadow maps and compute;
- no GPU seam at the window's own resolution, for a framework that brings
  its own renderer and fonts;
- no recording-slot index, for ring-buffered per-frame data (shipped in
  1.1: `FnlFrame::slot`);
- an image API with no source regions, no updates and no coverage format.

Spec A therefore carries a short list of 1.x additions to `fenestal.h`
(A.9), which C callers gain as well.

Spec B, a rewrite in Rust, only makes sense if the project becomes
Rust-first. It would win memory safety in the parsers of untrusted input
and thread safety checked by the compiler. It would cost re-deriving every
measured quirk in DESIGN.md, and it must still export the frozen C ABI.
Spec C, Rust parts inside the C library, is a way to migrate to B rather
than a place to stop. It adds a second toolchain to all eighteen trees, and
it breaks the macOS bitcode join unless rustc's LLVM matches clang-21's.

---

## 1. What fenestal is, as Rust sees it

Every property below is written down in `fenestal.h` or DESIGN.md, and
every one has to survive the move to Rust. Most map onto Rust's ownership
and `Send`/`Sync` rules without cost. Three resist it: strings that are
only valid until the next call on the same thread, enums that a newer
library can extend, and a renderer that can change under a live window.

- **Four thread tags**, `[main]`, `[any]`, `[overlay]` and `on_record`
  (`fenestal.h` *thread affinity*). `[main]` calls live on types that are
  neither `Send` nor `Sync`. `[any]` calls live on a proxy that is both.
  `[overlay]` and `on_record` calls exist only on the context a callback is
  handed.
- **One render thread per window, and never two threads inside one
  window's callbacks** (the `FnlCallbacks` comment). `&mut Handler` inside
  a callback is sound.
- **Since 1.2 a `fnl_scene_prepare()` job runs beside `on_overlay`**, on a
  thread of the library's, and the log sink is called from any thread. Neither
  may be handed `&mut H`: the prepare job sees only what the overlay publishes
  through atomics, and the sink is `Fn + Send + Sync + 'static`.
- **The first `on_gpu_created` and the last `on_gpu_lost` run on the main
  thread**, every pair in between on the render thread. The handler moves
  between threads, so it must be `Send`.
- **Input is a queue you drain**, not a callback: 256 events, motion
  coalesced, one mutex lock per `fnl_poll_event()` (`events.c`,
  `EVENT_QUEUE_MAX` in `app.h`). An iterator over the queue; a batch drain
  (A.9) would cut the locks to one per frame.
- **Vulkan keeps its recordings and resubmits them; Direct3D 12 and Metal
  record every frame** (the interop headers, DESIGN *Recording*). A scene
  draws from its state and never counts calls. Per-frame GPU data is indexed by
  the recording slot (`FnlFrame::slot`, since 1.1).
- **Device generations.** `on_gpu_created` and `on_gpu_lost` strictly
  alternate, and every handle changes across a loss. GPU resources are
  scoped to a generation, not to the window.
- **The renderer can change under a live window** (`fnl_request_gpu()` to
  another API's GPU, DESIGN *Moving to another renderer*). A scene is an
  enum over the APIs the program has, chosen again in every
  `on_gpu_created`.
- **The 1.0 ABI**: descriptors grow behind `size`, enums are append-only,
  `FnlEvent` never changes size (`fenestal.h` *stability*, `tools/abi/`).
  C enums become newtypes over `u32`, never Rust enums, because an unknown
  value in a Rust enum is undefined behaviour. Layout tests are generated
  from the same ABI baseline.
- **Strings** go in NUL-terminated, names come out as per-thread
  snapshots, and the last error is thread-local (`fnl_gpu_name()`,
  `fnl_last_error()`). Names are copied out at once. A `&str` in needs a
  copy to add the NUL, unless length-taking variants are added (A.9).
- **A consumer links only the system's libraries**; Vulkan, Wayland and
  xcb are opened at run time (CLAUDE.md *Invariants*, `dynlib.h`). The Rust
  scene gets its Vulkan entry points from
  `FnlVulkanGpu::get_instance_proc_addr` and links no loader.
- **Two error tiers, and nothing calls `exit()`.** `Result<T, Error>` for
  the first tier. Panics are caught at the callback boundary and never
  unwind into C.
- **Every filled rectangle is a background**, and each frame has ceilings
  of 1,024 rectangles, 512 shapes, 4,096 glyphs and 64 claims (`fenestal.h`
  *the overlay*, `app.h`). The ordering rule can be checked at compile time
  with typed layers (A.4). The ceilings matter to a widget framework (A.9).

The library is 81,485 lines across `src/` and `include/`. Of those, 4,332
are the generated keysym table, which leaves about 77,000 lines written by
hand: the core 26,700, the backends 28,600, the renderers 18,700 and the
public headers 3,100. Behind the seams are a 49-entry backend table and a
37-entry renderer table. DESIGN.md adds 12,682 lines of measurements and
rejected alternatives. The harness under `tools/` is another 68,000 lines
of C. It drives programs from outside, through the window server, the
event echo and the MCP port, so it would drive a Rust program unchanged.

## 2. What "no sacrifice" means

A Rust interface passes when a Rust port of the testbed is
indistinguishable from the C testbed under the harness that already exists.
Each criterion below names its instrument, and every instrument is one the
tree has. The library's event echo and MCP port live in the library, so a
Rust program has both for free, and `stress`, `round`, `pace_sweep` and
`bench_sweep` drive it without a change.

| criterion | measure | bound | checked by |
|---|---|---|---|
| frame cost | render-thread CPU and GPU time a frame | within run-to-run noise of the C testbed, column by column | `pace_sweep.c`, `bench_sweep.c --compare` |
| allocation | heap allocations on the frame path once warm | none from the binding | a counting global allocator |
| latency | `FnlEvent::input_age` joined with `FnlFrameShown` | the C distribution, every environment | `bench_sweep.c --hands` |
| threads and queues | what the binding adds | none: the scene runs on the library's render thread | review; `fenestal-dev lifecycle` |
| late latching | hold and misses | unchanged | `FnlFrameStats::hold_ms`, `missed` |
| interop | Vulkan, Direct3D 12 and Metal objects reach the scene | no copy, no wrapper in the way | the three scene examples ported |
| coverage | every `FNL_API` function | safe, or `unsafe` with its precondition written | a check of `fenestal.map` against `fenestal-sys` |
| ABI | sizes, offsets, constants | equal to `tools/abi/fenestal-1*` | generated layout tests |
| link line | what a Rust consumer links | `fenestal`, the system's libraries, Rust's std | the link probe; `ldd`, `otool -L` |
| platforms | targets | all six, macOS both slices | CI jobs beside the C ones |
| soundness | undefined behaviour from safe code | none | Miri on the pure parts; a `tsan` round |

The frame-cost bound is meant to be tight, and it is. A crossing from Rust
into the C library is an ordinary call that is not inlined, roughly a
nanosecond (an estimate, not measured here). DESIGN *Recording* measures a
whole re-record at 136 µs on RADV with the full overlay up, so even a
thousand crossings a frame stay below one percent of that.

## 3. Spec A: safe bindings over the C library

Two crates sit on the existing static archive, and the C library is
unchanged apart from the additions in A.9. The design rule is that each of
the C library's run-time refusals becomes a compile-time impossibility
where Rust can express it. Where Rust cannot, the C refusal stays as the
backstop.

### A.1 The crates, and how they build

- **`fenestal-sys`** holds the `extern "C"` declarations, the `#[repr(C)]`
  structs and the constants. bindgen generates it once, with every C enum
  as a newtype and none as a Rust enum. The output is checked in and
  regenerated by hand, as `keysym_table.h` is. The features `vulkan`,
  `d3d12` and `metal` gate the three interop headers.
- **`fenestal`** is the safe API. The features `ash`, `windows` and `objc2`
  type the scene's objects with those crates. Each crate is then a public
  dependency, so its major version becomes part of `fenestal`'s.

`fenestal-sys`'s build script links in one of three ways:

1. **A tree already built** (`FENESTAL_LIB_DIR=build/<group>/<tree>/release`).
   It links `libfenestal.a`, or `libfenestal-static.lib` under MSVC,
   statically. This is the default.
2. **From source** (feature `build-from-source`, `FENESTAL_SRC_DIR`). It
   runs this tree's CMake for cargo's target through the `cmake` crate,
   with the matching file from `cmake/` for a cross target. It needs the
   tools the tree needs: glslangValidator, spirv-cross, wayland-scanner,
   and `dxc` for Direct3D 12. Cargo build scripts always run on the host,
   even in a cross build, so it can bake the font natively. That is the
   problem `./build.sh bake` exists to solve.
3. **Shared** (feature `dynamic`). It links `libfenestal.so.1`,
   `fenestal.dll` or the dylib. The versioned symbols carry the 1.x
   promise, and `fnl_init()` refuses a header newer than the library.

A Rust consumer's link line is then `fenestal`, the system's libraries and
Rust's own std, as the invariant requires. Static linking is the
recommended default, since it removes any version skew between header and
library.

### A.2 The object model

| Rust type | C | thread | `Send` / `Sync` | lifetime |
|---|---|---|---|---|
| `App` | the host, and its first window's `FnlApp *` | main | neither | `fnl_init()` to drop, which shuts every window down |
| `Window<H>` | one `FnlApp *` and its boxed handler | main | neither | owned by the `App` |
| `Proxy<'a, H>` | `FnlApp *` for the `[any]` calls | any | both | a borrow of the `App` |
| `SharedProxy<H>` | the same, counted | any | both | `'static`; no-ops once closed |
| `GpuCx<'a>` | `on_gpu_created`, `on_gpu_lost` | render (main for the outermost pair) | neither | the callback |
| `RecordCx<'f>` | `on_record` | render | neither | the callback |
| `OverlayCx<'f>` | `on_overlay` | render | neither | the callback |
| `PostCx<'a>` | inside a `fnl_post()` function | render | neither | the call |
| `Image` | `FnlImage *` | render | `Send`, not `Sync` | destroyed through a context or at the next callback while the window lives; a flag shared with the window makes `Drop` a no-op after `fnl_shutdown()` |
| `Frame`, `EventRecord`, `Key` and the other values | `FnlFrame`, `FnlEvent`, `FnlKey` | any | both | plain values |

The handler of a `Window<H>` is reachable from the main thread only while
the window is not running. An `Image` dropped outside a render-thread
context is destroyed at the window's next callback instead. An `Image` is
`Send` with no lifetime, and one kept past its `App` is a use after free:
`fnl_shutdown()` has freed every image, and every call reads through the
pointer. The binding gives each window a flag shared with its images, read by
every use and by `Drop`, whose destruction does nothing once the window is
gone.

The `[main]` calls (`run`, `start`, `pump`, `stop`, `add_window`) exist
only on `App`. `App` is not `Send`, and no context can reach it. So three
misuses the C library catches at run time cannot be written: `fnl_run()`
off its thread, `fnl_shutdown()` from a callback, and an overlay call
outside `on_overlay`. Every `[any]` knob is also a method on `Window` and
on each context.

An `[any]` call on a freed `FnlApp` is a use-after-free, so a proxy must
never outlive its window. There are two forms:

- **Scoped, at no cost.** `Proxy<'a, H>` carries the `App`'s lifetime and
  holds a raw pointer, so it can be `Send` while `App` is not. `App::run`
  takes `&self`, which lets proxies borrow the `App` while it runs.
  Workers are `std::thread::scope` threads, which leave once
  `proxy.is_closing()` says so.
- **Counted, for thread pools and async runtimes.** `SharedProxy<H>` keeps
  an in-flight counter and a closed flag. Dropping the `App` sets the flag,
  waits for the counter to reach zero, and only then calls
  `fnl_shutdown()`. A call counts itself in *before* it reads the closed
  flag: read first, the `App` could find the count at zero and free the
  window in between. Each call costs two uncontended atomic operations,
  roughly 10 to 20 ns (an estimate).

### A.3 The handler and its callbacks

```rust
pub trait WindowHandler: Send + 'static {
    /// Opt in to each callback; an unset one stays NULL in FnlCallbacks,
    /// so the library sees exactly what a C caller would leave.
    const RECORDS: bool = true;
    const OVERLAYS: bool = true;

    fn gpu_created(&mut self, cx: &mut GpuCx<'_>) {}
    fn gpu_lost(&mut self, cx: &mut GpuCx<'_>) {}
    fn record(&mut self, cx: &mut RecordCx<'_>) {}
    fn overlay(&mut self, cx: &mut OverlayCx<'_>) {}
}
```

Each callback is an `extern "C"` trampoline compiled once per handler
type, so `on_record::<MyScene>` calls `MyScene::record` directly. This is
the same single indirect call the C library already makes, with the trait
method inlined behind it. There is no vtable and no `dyn`.

- **Ownership.** The handler lives in a `Box<H>` inside `Window<H>`, at a
  stable address, and `FnlCallbacks::ud` points at it. While the window
  runs, only the render thread touches it. A `Box<H>` could be moved with the
  `Window<H>` while the render thread works through that `void *`, breaking
  the box's claim to be the only way to its contents: the binding takes the
  box into a raw pointer at open (`Box::into_raw`) and keeps a
  `NonNull<H>`, freeing it at drop.
  `Window::handler_mut()` returns
  it to the main thread before `start` and after `stop`, and returns
  `None` in between.
- **Messages in.** `proxy.post(|h: &mut H, cx: &mut PostCx| ...)` runs on
  the render thread before `on_record`, with exclusive access to the
  handler. A boxed closure costs one allocation a post, and it and
  `H::Message` cross threads as a `void *`, where the compiler no longer
  checks: both must be `Send + 'static`. The typed form,
  `post_msg(H::Message)`, uses a preallocated ring in the binding, with
  `fnl_post()` as the doorbell, and allocates nothing. `try_post` hands the
  closure back when the library's 16 slots are full, so nothing is dropped
  silently. A post still queued when the run stops is not run, so the binding
  keeps the closures it has posted and drops what is left after `stop`.
- **Panics.** Each trampoline wraps the call in `catch_unwind`. A panic
  stores its payload, calls `fnl_quit()` and returns, so the library still
  tears down and the last `on_gpu_lost` still runs. `App::run` then
  resumes the panic on the main thread. On the path that does not panic
  this costs nothing, and since Rust 1.81 an unwind that did escape an
  `extern "C"` function would abort rather than corrupt.

### A.4 The frame contexts

```rust
impl WindowHandler for Viewer {
    fn record(&mut self, cx: &mut RecordCx<'_>) {
        for ev in cx.events() { self.camera.apply(&ev); } // scene input
        let f = cx.frame();                // sizes, target, jitter, colour
        match cx.scene() {
            Scene::Vulkan(s) => self.vk.draw(s.device(), s.cmd(), s.rect(), f),
            Scene::D3d12(s)  => self.dx.draw(s.list(), s.rect(), f),
            Scene::Metal(s)  => self.mtl.draw(s.encoder(), s.rect(), f),
        }
    }
}
```

- **`RecordCx`** gives the frame, the event queue and the scene. The
  scene's handles borrow the context, so "must not be kept past the
  callback" is a borrow error rather than a comment. A handle that is
  `Copy` can still be smuggled out as a raw value, but using it later
  already needs `unsafe` in `ash`.
- **`GpuCx`** gives the renderer now drawing, the GPU objects of that
  generation, the scene layout of each target, submission under the
  library's lock, and image creation. It also gives a `Generation` number,
  which a scene may store and check in debug builds. A lifetime cannot
  express a generation, because one spans many callbacks.
- **`OverlayCx`** holds every `[overlay]` call as a method: the
  primitives, the claims, images, counts and the event queue. A `&str` is
  copied into a 256-byte stack buffer to add the NUL, with a heap fallback
  beyond it, until the length-taking variants of A.9 exist.

The overlay's ordering rule can be enforced by type, at no run-time cost:

```rust
let mut l = cx.layer();  // Layer<Fills>: filled rectangles, the backgrounds
l.rect(panel, BG);
let mut l = l.shapes();  // Layer<Shapes>: rect() no longer exists on this type
l.stroke(a, b, 1.0, INK);
l.text(x, y, TextSize::BODY, INK, "ready"); // on every layer; drawn last
let mut l = l.flush();   // fnl_overlay_flush(): Fills again, strictly on top
l.rect(badge, ACCENT);
```

"Every filled rectangle is a background" then becomes a type error instead
of a silent misdraw. `cx.raw()` keeps the unchecked order for code that
knows what it is doing.

### A.5 Events and value types

```rust
#[non_exhaustive]
pub enum Event {
    Key { key: Key, pressed: bool, repeat: bool },
    Button { x: f64, y: f64, button: Button, pressed: bool, clicks: u32 },
    Motion { x: f64, y: f64 },
    Relative { dx: f64, dy: f64 },
    Text(char),
    Clipboard { len: u32 },
    // ... one variant per FnlEventType ...
    Unknown(u32),            // a type from a newer library: ignore it
}
pub struct EventRecord { pub event: Event, pub time: f64, pub input_age: f32 }

#[repr(transparent)]
pub struct Key(u32);         // never a Rust enum: a newer library adds keys
impl Key { pub const W: Key = Key(1); pub const A: Key = Key(2); /* ... */ }
```

- `Key`, `Button`, `Cursor`, `Antialias`, `Renderer`, `Backend`,
  `ColorSpace`, `GpuKind`, `Edge`, `SceneTarget` and `TextSize` are all
  newtypes with associated constants. Matching works as it does on an
  enum, and an unknown value is just an unknown value.
- `events()` is an iterator that borrows the context mutably. Today each
  item is one `fnl_poll_event()`; with A.9 it becomes one
  `fnl_poll_events()` a drain.
- The composition and the clipboard copy into a `String` the caller keeps.
  The bytes are another program's and need not be UTF-8 (the library now
  mends them, but a binding cannot rely on a later library doing so), and the
  length the getter returns is what is there now, which may be longer than
  what a second call copies: the binding repeats the call until the return is
  below the capacity it gave, takes the bytes up to the NUL, and makes the
  `String` with `String::from_utf8_lossy`. A warm buffer allocates nothing
  else.

### A.6 The interop, per renderer

- **Vulkan.** `FnlVulkanGpu` becomes `ash::Instance` and `ash::Device`,
  loaded through the library's `vkGetInstanceProcAddr`
  (`ash::Entry::from_static_fn`), with `vk::Queue` and `vk::PipelineCache`.
  They are loaded once per generation and cached by the binding. No loader
  is linked, so a machine without Vulkan still steps past it to another
  renderer.
- **The Vulkan setup.** `FnlVulkanSetup` becomes a builder the `App` owns:
  extension names as `CString`, the feature chain as owned boxes. The C
  library keeps the address of the `FnlVulkanSetup` itself and reads it at
  every device creation, so it must sit in a `Box` of its own: held inline in
  an `App` that is returned or moved, it would leave the host pointing at the
  old place.
- **Direct3D 12.** `FnlD3D12Gpu` and `FnlD3D12Scene` become `windows`
  crate interfaces (`ID3D12Device`, `ID3D12GraphicsCommandList`), borrowed:
  no `Release` on drop, and `clone()` is the `AddRef` the header asks for
  on anything kept.
- **Metal.** `FnlMetalGpu` and `FnlMetalScene` become `objc2-metal`
  protocol objects, borrowed as `&'f`; `retain()` to keep, as the header
  says.

Submission goes through `GpuCx::submit()`, which wraps
`fnl_vulkan_queue_submit()` and takes the library's lock. The raw
`vk::Queue` is reachable only through an `unsafe` accessor, because
submitting on it while a second window's render thread also submits is a
race, in Rust as in C.

wgpu can be put on the library's device through wgpu-hal's path for
existing Vulkan objects. It cannot record into a command buffer it did not
begin, inside a pass it did not open. So wgpu draws into a texture of its
own and the scene samples that texture in `on_record`. That is only
portable once the pre-pass seam of A.9 exists.

### A.7 Errors and strings

- **Errors.** `Error { code: ResultCode, message: String }` is built at the
  failing call from `fnl_error_copy()`, so it allocates on failure only.
  `FNL_SKIPPED` is not an error: `pump()` returns `Ok(Pump::Continue)` or
  `Ok(Pump::Closing)`.
- **Snapshots.** The names a call hands back as per-thread snapshots
  (`fnl_gpu_name()`, `fnl_output_name()` and the `_at` forms) are copied at
  once. They come back by value as a fixed-capacity inline string, or into
  a `String` the caller passes.
- **Static strings.** `fnl_key_name()`, `fnl_result_str()`,
  `fnl_backend_name()` and the font notice are `&'static str`.
- **Strings in.** A descriptor's strings become a `CString` once, at open.
  Per-frame text is copied to the stack until A.9.

### A.8 What each crossing costs

| crossing | how often | cost now | with A.9 |
|---|---|---|---|
| a callback's trampoline | per callback | the indirect call C already makes; `catch_unwind` is free unless a panic happens | unchanged |
| an overlay primitive | per primitive | one call, not inlined, and the library's thread check (a thread-local read) | one call a batch |
| overlay text | per string | as above, and a stack copy to add the NUL | no copy |
| draining an event | per event | one call and one uncontended mutex | one lock a drain |
| an `[any]` knob, scoped proxy | per call | one call | unchanged |
| the same, `SharedProxy` | per call | and two atomic operations, about 10 to 20 ns (estimated) | unchanged |
| a snapshot name | per call | and a copy of at most 256 bytes | unchanged |
| an error | per failure | one allocation for the message | unchanged |

Cross-language LTO could inline the small getters, but only from the
`clang` tree's LLVM bitcode, with `-Clinker-plugin-lto` and a matching LLVM
major. The gcc release tree's archive is plain machine code. Nothing in
the bounds of section 2 needs it.

### A.9 Additions to the C API, under the 1.x rules

Each of these is an addition under the 1.0 rules: new functions, appended
enum values, and fields appended to `FnlFrame` (which the library owns and
may append to) or behind a `size`. None is specific to Rust; each closes a
gap a C engine or toolkit meets as well.

1. **Pre-pass seam** (engines). `on_prepare`, appended to `FnlCallbacks`;
   `fnl_vulkan_prepare_cmd()`, `fnl_d3d12_prepare()` and
   `fnl_metal_prepare()` return the frame's command buffer, list or
   encoder-free command buffer before the scene pass begins, with no pass
   open. For shadow maps, compute, render-to-texture and a scene's own
   post-processing. Today a pre-pass is a separate submission: from
   `on_record` on Vulkan, or from a post on the other two, which runs
   before the frame drains its input and so draws a frame behind it. The
   Direct3D 12 and Metal headers forbid executing or committing inside
   `on_record` itself. The scene pass's incoming dependency covers
   attachment hazards only (`pipeline.c`), so the seam has to document or
   supply the barrier for what a pre-pass writes.
2. **Window-pass seam** (widget frameworks, HUDs), **in the tree for 1.3**
   as a callback, `FnlCallbacks::on_record_window`: the window's own pass, at
   its native resolution, once the scene is in it and under the whole overlay
   (DESIGN *The program's own drawing over the scene*, which has why it is not
   the getter proposed here). What was proposed: `fnl_vulkan_window_cmd()`
   and its two siblings, valid inside `on_overlay`: a command buffer in the
   window's own pass, at its native resolution, never multisampled, scaled or
   jittered, at a flush point in the overlay's order. A widget framework with
   its own renderer and its own shaped, scalable text (egui, iced, Slint) has
   nowhere to draw at the window's resolution today: `on_record`'s target may
   be scaled, multisampled and, under TAAU, jittered.
3. **Recording slot** (engines), **shipped in 1.1**. `FnlFrame::slot`
   and `slot_count`, appended. The slot is the Vulkan swapchain image whose
   recording this is, or the frame slot under Direct3D 12 and Metal. The
   promise: when a callback runs for slot *s*, the GPU has finished every
   earlier frame recorded for *s*. Vulkan already waits the image's fence before
   re-recording it (`images_in_flight`, `frame.c`). It is what ring-buffered
   uniforms and per-frame descriptor sets need. Today the only per-draw
   data that is safe against a resubmitted recording is push constants, of
   which a device must offer only 128 bytes.
4. **Image regions, updates and coverage** (widget frameworks).
   `fnl_overlay_image_region()` with source coordinates and a tint,
   `fnl_image_update()` for a sub-rectangle, and `FNL_IMAGE_A8` appended,
   for a glyph or icon atlas. Today an image is drawn whole, and changing
   one means destroying it and creating it again.
5. **Length-taking strings** (both). `fnl_overlay_text_n()`,
   `fnl_overlay_text_in_n()` and `fnl_text_width_n()`, for a Rust `&str` or
   any C substring -- each line of `fnl_text_wrap()`'s output -- without a
   copy or a NUL poked into the buffer.
6. **Batch event drain** (both).
   `int fnl_poll_events(FnlApp *, FnlEvent *out, int max)`: one lock a
   drain instead of one an event.
7. **Batch overlay** (widget frameworks). `fnl_overlay_submit()` over a
   tagged command struct versioned by stride. A framework that lays out on
   another thread replays its display list in one call, with one thread
   check.
8. **Overlay ceilings** (widget frameworks). `overlay_max_rects`,
   `overlay_max_shapes` and `overlay_max_glyphs`, appended to
   `FnlInitDesc`. 1,024 rectangles and 512 shapes a frame is a few hundred
   widgets, and a dense tool interface meets that. The cost is per image:
   DESIGN gives 264 KB an image and 2.1 MB across eight.

Left out on purpose: native window handles (`raw-window-handle`). With
one, wgpu could make its own surface and bypass the library's swapchain,
pacing and late latching, which are the reasons to use the library at all.

### A.10 How Spec A is checked

- **Layout tests** are generated from `tools/abi/fenestal-1*`: every
  struct's size and offsets, and every constant. A struct the C side grows
  fails the Rust build until the binding grows with it.
- **A coverage check**, written in C as the tree's rule requires, reads
  `fenestal.map` against the `-sys` crate's declarations and fails on a
  missing name, as `check-version-map.c` does.
- **A Rust testbed** that takes a subset of the C testbed's flags is driven
  by `stress` and `round`. It writes ledger lines under an environment name
  of its own, and gets `pace_sweep` and `bench_sweep` columns to compare
  against the C testbed's.
- **CI** adds one job per target that runs `cargo build` for the bindings
  against that target's release tree.

## 4. Spec B: a complete rewrite in Rust

A rewrite is feasible, and Rust's crates cover every layer while keeping
the rule that a consumer links only the system's libraries. It still has to
reproduce 77,000 lines of measured behaviour and export the frozen 1.0 C
ABI. Its payoff is safety and a native Rust API, not speed: the C library
is not slow, and Spec A already reaches it at about a nanosecond a call.

### B.1 What a rewrite must keep

- **The 1.0 C ABI, bit for bit.** `fenestal.h` stays the hand-written
  authority, and a `fenestal-capi` crate exports its 146 functions. The ABI
  baseline, `check-version-map.c` and the symbol versions in `fenestal.map`
  apply to the Rust-built shared object unchanged. The static archive must
  still export the API and nothing else. Two Rust static libraries in one
  program collide on std's symbols, so the partial link and localisation
  step stays.
- **The behaviour.** Every measured decision in DESIGN.md has to be met
  again: the late-latch probe, the Win32 reaper thread and `size_await()`,
  X11's two connections, Wayland's level-triggered epoll set, the configure
  handshake, the GPU ranking. The harness stays in C and drives from
  outside, so it is the oracle, with the ledger recording each environment
  per commit.
- **The link rule.** System libraries only, every other runtime opened at
  run time.
- **The build.** Six targets and eighteen trees, MSVC included, all
  cross-built from Linux.

### B.2 Crates that mirror the layering

- **`fenestal-core`**: the frame policy, decorations, events, controls,
  text measure and MCP. It depends on no backend or renderer crate, so the
  rule `tools/check-layering.c` checks today becomes the crate graph, which
  cargo enforces.
- **`fenestal-backend-*`** (Wayland, X11, KMS, Win32, Cocoa) and
  **`fenestal-renderer-*`** (Vulkan, Direct3D 12, Metal), behind `Backend`
  and `Renderer` traits in place of today's 49-entry and 37-entry tables.
  They are chosen at init as trait objects: one indirect call a seam call,
  as the C tables cost now.
- **`fenestal`**: Spec A's object model, now native, with no FFI and
  inlining across library and scene.
- **`fenestal-capi`**: the static library and shared object that export
  `fenestal.h`.

### B.3 The crates, piece by piece

| C piece today | Rust | keeps the link rule? |
|---|---|---|
| Vulkan loader opened at run time (`vk_fns.h`) | `ash`, its `loaded` feature | yes |
| `libwayland-client` opened at run time (`wl_dyn.h`) | `wayland-client` on the system backend, by `dlopen` | yes |
| core xcb, extensions encoded by hand | `x11rb` over `libxcb` opened at run time | yes |
| KMS: DRM ioctls and evdev | the `drm` crate (no libdrm), evdev by ioctl | yes |
| the XKB parser and rules (`keymap*.c`) | a Rust port | yes, if ported |
| Win32, Direct3D 12, DXGI | `windows`, `windows-sys` | yes |
| Cocoa (Objective-C under ARC) and Metal | `objc2`, `objc2-app-kit`, `objc2-metal` | yes |
| threads, locks, `-Wthread-safety` | `std::sync`; `Mutex<T>` guards its data | yes; std adds to the line (C.2) |
| shaders: glslang and spirv-cross at build time | the same tools, from `build.rs` | -- |
| the font bake (`mkfont`, FreeType) | a host tool still | -- |
| MCP and JSON | a small parser, or `serde_json` | yes |

Notes on the rows:

- Wayland and X11 need the system's C libraries because Vulkan's surfaces
  take a C `wl_display *` and `xcb_connection_t *`. x11rb generates every
  extension, so the hand encoding goes.
- The xkbcommon crates link libxkbcommon, which would be a new runtime, so
  the XKB parser is ported, not replaced.
- clang 21 cannot attach a struct member to its lock in C; `Mutex<T>`
  does.
- naga's HLSL and MSL differ from spirv-cross's, and the conventions
  DESIGN measured are spirv-cross's, so the shader tools stay.
- Build scripts run on the host even in a cross build, so the shared-bake
  arrangement is no longer needed.

Not winit. winit brings its own event loop, its own decoration policy and
its own resize handling, which would replace exactly what DESIGN measured:
the configure handshake, `size_await()`, pacing on the compositor's
invitations. Those are fenestal's value. A rewrite uses the per-platform
crates directly.

### B.4 Where a rewrite wins

- **Memory safety where input is untrusted.** The keymap text a compositor
  sends (`keymap_xkb.c`, 1,023 lines), xkeyboard-config's files
  (`keymap_rules.c`, 793), clipboard transfers from other programs, JSON
  from the MCP socket (`mcp.c`, 2,995), and DRM property blobs. Today these
  rest on the range-check discipline, the fuzzers and the ASan rounds.
- **Threading by type.** `Send`, `Sync` and `Mutex<T>` replace
  `-Wthread-safety`, and a data race becomes a compile error rather than a
  `tsan` finding.
- **Layering by crate graph.** What `check-layering.c` counts becomes a
  build failure.
- **A native Rust API.** No FFI and no copies at the boundary; the C API
  becomes the binding instead of the base.

### B.5 What a rewrite costs

- **Re-deriving behaviour.** The measurements behind DESIGN were taken on
  particular machines: schenker, aspire, fpbox, the Pi, the Mac and this
  desktop. Each quirk has to be hit again there and measured again.
- **The C layer.** 146 functions' contracts re-implemented over the Rust
  API: the thread tags, the `size` checks, the snapshots, the thread-local
  last error.
- **The checker matrix.** ASan and TSan in Rust need nightly `-Zsanitizer`
  and `-Zbuild-std`, and the ARM trees' runtimes come from the Pi. Miri
  and the `loom` crate add checks the C tree lacks, but neither reaches
  into a driver.
- **Toolchains.** The tree insists on the Universal CRT. Rust's
  `x86_64-pc-windows-gnullvm` target matches llvm-mingw's UCRT release,
  but whether its tier and tooling are enough for the `win64-clang-ucrt` tree
  needs checking. The MSVC, macOS and FreeBSD trees would reuse the SDKs and
  sysroot the tree already fetches.

### B.6 How it would proceed, if chosen

Piece by piece, behind the seams that exist: a backend or a renderer at a
time, with the harness as the oracle. That is Spec C. Once the core moves,
the C API becomes `fenestal-capi`. Spec A's Rust API is designed so it
survives that change: a program written against Spec A does not notice
whether C or Rust is underneath. That keeps the choice between A and B
open without making anyone wait for it.

## 5. Spec C: Rust inside the C library

Rust parts can be compiled into `libfenestal` behind the existing seams
without changing the C ABI. To keep the link line, they must be `no_std`
with `alloc` and free of panics. The cost is a second toolchain in all
eighteen trees, nightly Rust for the sanitizer trees, and a broken macOS
bitcode join unless rustc's LLVM matches clang-21's. That is worth paying
only as the road to Spec B.

### C.1 Candidates

| part | lines | why Rust would help | what it sits behind |
|---|---|---|---|
| XKB keymap parser (`keymap_xkb.c`) | 1,023 | parses text a compositor sends | internal functions; `fuzz_keymap.c` |
| rules and symbols (`keymap_rules.c`) | 793 | parses xkeyboard-config's files | internal functions; `fuzz_rules.c` |
| JSON (`json.c`) | 313 | bytes from the MCP socket | internal functions; `fuzz_json.c` |
| MCP server (`mcp.c`) | 2,995 | the same socket | internal functions |
| KMS backend | 7,306 | a whole backend, ioctls and evdev | the 49-entry backend table |
| Vulkan renderer | 11,251 | a whole renderer | the 37-entry renderer table |

The Vulkan renderer is the least gain: most of it is calls into the driver,
which are `unsafe` in Rust as well. The fuzz harnesses call the same
internal entry points, so their corpus replay checks a Rust port against
the C behaviour with no new harness.

### C.2 The link line, measured

A trivial Rust static library that uses std, built with `panic=abort` by
rustc 1.99.1 for `x86_64-unknown-linux-gnu`, asks to be linked with
`-lgcc_s -lutil -lrt -lpthread -lm -ldl -lc`. The invariant allows `m`,
`pthread` and the `dl` libraries. That adds `libgcc_s`, GCC's unwinder,
which std pulls in even under `panic=abort`. It also adds `libutil` and
`librt`, which have been empty stubs since glibc 2.34. The Windows and
macOS lines want the same probe; only the Linux host target was installed
for it.

`#![no_std]` with `alloc`, a global allocator over `malloc` and `free`,
and a panic handler adds nothing to the line. It also means no
`std::sync` and no `std::io`: the locks stay on the C side.

### C.3 Panics against the two error tiers

The library never calls `exit()`, and a degradable failure is a `bool` and
one log line. It aborts only on `FNL_ASSERT` in a Debug tree. A Rust panic
in a release build would have to abort, so the Rust parts must not be able
to panic: `get()` instead of indexing, checked arithmetic, no `unwrap`.
That can be checked rather than asserted. A small C tool beside
`check-layering.c` would fail the build if the Rust object references any
`core::panicking` symbol.

### C.4 The build, across the eighteen trees

- **Targets.** CMake runs cargo in every tree, for
  `x86_64-unknown-linux-gnu`, `aarch64-unknown-linux-gnu`,
  `x86_64-pc-windows-gnullvm` (for the Universal CRT),
  `x86_64-pc-windows-msvc`, both Apple targets and
  `x86_64-unknown-freebsd`. Each needs its rustup target on every host and
  CI runner.
- **The archive.** The Rust objects join the partial link and are made
  local with everything else. Under MSVC there is no partial link, and
  internals stay global there anyway.
- **macOS.** The archive is one module of LLVM bitcode, joined by
  `llvm-link` and internalised by `opt`. Rust's bitcode joins it only when
  rustc's LLVM major equals clang-21's. Otherwise the Rust part stays
  machine code beside the module, outside the internalising.
- **Checker trees.** An uninstrumented Rust part under TSan produces false
  races at the boundary. Instrumenting it needs nightly `-Zsanitizer` and
  `-Zbuild-std`. `-fanalyzer` does not see Rust, so clippy would stand in
  for it. The `gc` trees and valgrind work unchanged.
- **Policy.** The tree removed Python on purpose. A second language in the
  library is the same kind of decision.

### C.5 Verdict

Take this route only on the way to Spec B. For the parsers alone, the
fuzzers and the ASan rounds already cover most of the risk Rust would
remove, and a toolchain in every tree is a large price for the rest.

## 6. The layer above: engines and widget frameworks

An engine works in the pre-pass and the scene pass; a widget framework
works in the window's own pass. The `fenestal` crate stays thin and
immediate, as the C API is. A scene graph or a retained widget tree belongs
to the layer above it.

```text
one frame on the render thread             who plugs in
(* = proposed in A.9, not in 1.0)

fnl_post() hand-offs  <------------------  engine: assets from workers
        |
on_prepare *  <--------------------------  engine: shadows, compute
        |   no pass open
on_record: the scene pass  <-------------  engine: the scene
        |   may be scaled, multisampled, jittered
the library resolves and scales
        |   MSAA resolve, MLAA or TAAU onto the window
on_record_window  <----------------------  widget framework: own renderer
        |   native resolution, the window's pass
titlebar, then on_overlay  <-------------  widget framework: chrome
        |   rectangles, shapes, text, images in points
present, paced and late-latched
```

The engine's three connections land before the library resolves the
scene. The widget framework's two land after it, where nothing is scaled or
jittered.

### A game engine

- **One scene per API, chosen per generation.** A C engine on the library
  keeps a table of renderers and a static pointer to the row in use. In
  Rust that becomes an enum in the handler, rebuilt in `gpu_created` from
  `cx.renderer()`, so a move to another renderer is just another arm.
- **Scene input is drained in `record`.** It runs before `overlay`, so
  draining there draws a turned camera one frame sooner (DESIGN *Using it
  from another project*).
- **Motion.** `frame().scene_time`, or `invalidate()` from inside the
  frame. Under Vulkan the library re-records each image once something has
  moved.
- **Per-frame data.** Push constants, which a device must offer only 128
  bytes of, and ring buffers indexed by the recording slot
  (`FnlFrame::slot`).
- **Assets.** Decoded on a pool, handed over with
  `proxy.post_msg(Loaded(asset))`, and uploaded inside the post on the
  render thread through `GpuCx::submit()`, under the library's lock.
- **Losses and moves.** `gpu_lost` drops everything of that generation.
  Overlay images re-upload themselves.
- **TAAU.** The projection takes `frame().jitter`, and
  `set_scene_motion_px()` is set every frame the camera moves.
- **Bevy and other wgpu engines** do not fit naturally. wgpu wants its own
  surface and its own passes, so at best it draws into a texture that
  `on_record` samples (A.6). A native engine on `ash`, written the way a C
  engine on the library is, is the shape that fits.

### A widget framework

- **Two depths.** Chrome-level interfaces (menus, panels, readouts) already
  have everything in 1.0: the overlay, `content_is_ui` or claims, text
  entry with composition, the clipboard and the cursor. The testbed's
  panels and the titlebar's controls are built that way.
- **A full toolkit** such as egui, iced, Slint or Xilem needs scalable,
  shaped text. The baked faces draw U+FFFD for every code point outside the
  Ubuntu faces, CJK and emoji included. It also needs its own tessellated
  geometry. Both mean the window-pass seam, or, for a toolkit that renders
  on the CPU, image regions, coverage atlases and the batch overlay.
- **Input** maps in one function: keys are physical positions, typed text
  arrives as `Text` while text entry is on, composition is its own event,
  the library counts clicks, and scroll arrives in notches.
- **Layout on another thread** hands a display list over with `post_msg`,
  and `overlay` replays it. With A.9 that replay is one call.
- **Redraws.** The library draws nothing at rest. A toolkit calls
  `invalidate()` for a change and `invalidate_in(ms)` for an animation,
  which matches a retained toolkit's own damage model.
- **Keyboard focus.** `claim_focus` regions and Tab are the library's, and
  `ClaimFocus` says where the focus landed.
- **Ceilings.** 1,024 rectangles and 512 shapes a frame. `overlay_max_*` in
  A.9 lifts them, at a memory cost per image.

## 7. Comparison, risks and the decisions owed

Spec A is the only one of the three that risks none of the verified
behaviour and can be undone. What engines and widget frameworks need is
the same in all three: the A.9 additions, whichever language sits
underneath.

| | A: bindings | B: rewrite | C: Rust inside C |
|---|---|---|---|
| frame cost | as C; about 1 ns a crossing (estimated) | native; could inline across library and scene | as C |
| latency | unchanged | must be measured again to match | unchanged |
| C callers (the demos, the testbed) | unchanged | through `fenestal-capi`, held to the 1.0 ABI | unchanged |
| Rust scenes | `ash`, `windows`, `objc2` types, borrowed | native | still need Spec A |
| engines and widget frameworks | need A.9 | need the same additions | need A.9 |
| memory safety of the library | as today: fuzzers, ASan, range checks | Rust throughout | only the parts ported |
| effort | two crates, a testbed, six C additions | 77,000 lines ported, DESIGN re-measured | a toolchain in eighteen trees, then a port per part |
| risk to verified behaviour | none from the crates; each A.9 addition needs its rounds | high | moderate, part by part |
| can be undone | yes | no | part by part |

### Risks

- **A.9 is the real work.** The pre-pass seam changes every renderer's frame, as
  the window-pass seam did. Each needs a round on every environment, and late
  latching has to be shown unaffected.
- **Public dependencies move.** `ash`, `windows` and `objc2-metal` change
  major versions on their own schedule, and each change would be one of
  `fenestal`'s. The fallback is raw handle types in `fenestal`, with
  conversions behind features.
- **Ownership of the Vulkan feature chain.** `FnlVulkanSetup` points at
  structures the caller builds, which the library reads at every rebuild.
  Owning a `pNext` chain of foreign types in Rust makes that part of the
  API harder to use than the rest.
- **Surprise at kept recordings.** On Vulkan, `on_record` runs once per
  image per change, not once a frame. Rust users will expect the opposite.
  The documentation and the recording slot have to say so.
- **The shared proxy's wait.** Dropping the `App` waits for calls in
  flight. That is bounded only because no `[any]` call blocks on the main
  thread, so that has to stay true.

### Decisions owed

- [ ] Where the bindings live: `bindings/rust/` in this tree, with a CI job
  and a coverage check in C, or a repository of their own.
- [ ] Whether Rust may enter the tree at all, after the decision that took
  Python out.
- [ ] Which A.9 additions go into a 1.x, and in what order (the recording slot
  went into 1.1, and the window-pass seam is in the tree for 1.3). Suggested:
  the length-taking strings and the batch drain first, since each is small. Then
  the pre-pass seam, which touches every renderer.
- [ ] Public dependencies: `ash`, `windows` and `objc2-metal` types in
  `fenestal`'s API, or raw handles with conversion features.
- [ ] Whether a Rust testbed joins the ledger as an environment of its own.
- [ ] Whether to publish on crates.io. If so, how `fenestal-sys` finds the
  library without a network, since docs.rs builds offline.
