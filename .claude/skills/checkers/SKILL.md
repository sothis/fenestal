---
name: checkers
description: Run the testbed's checker builds — Vulkan validation (with sync and best-practices), ThreadSanitizer, ASan+UBSan, and the GCC static analyser — with each one's baseline, and how to confirm the checker was actually switched on. Use when asked to check, validate, sanitize, or analyse the tree.
disable-model-invocation: true
---

Run the checkers the user asked for. If they did not narrow it, ask which — and
which *target*: the runtime ones each need a Vulkan device and a live display
server. The analyser is the only one that is build-only. Left alone the runtime
ones sit there until the window is closed, which checks almost nothing; drive
them instead (see below).

The native target, `linux`, takes the runtime checkers, and its tree has
every Linux backend, drawn with Vulkan: `FNL_BACKEND=wayland` runs it
against the compositor and `FNL_BACKEND=x11` against XWayland. Name the
backend every time --
this desktop has both `WAYLAND_DISPLAY` and `DISPLAY`, and left to itself
the program opens Wayland with Vulkan. Every command below reads the
same way with the backend swapped, and running both is the cheapest way to
tell a finding in the shared core from one in a backend.

Every tree is `build/<group>/<tree>/<variant>`, and `./build.sh <tree>
<variant>` configures and builds it with the right flags; here the tree is
`linux-x86_64-v2`, the x86-64 baseline and the one Linux tree with every
checker. The variants below are what that
wrapper sets; the raw cmake is shown so the flags are visible, not because it
has to be typed.

The Linux trees take the sanitizer runtimes -- `linux-x86_64-v2` (the v3
and v4 trees are release alone), and `linux-arm64`, whose checker rounds run on
the Pi's own -- and of the Windows ones `win64-clang-ucrt`, whose llvm-mingw
ships AddressSanitizer's and UBSan's (`asan`; no ThreadSanitizer for Windows).
mingw-w64's gcc has none, so `win64-gcc-ucrt` takes `release`, `analyzer` and
`gc` alone; both `gc` trees carry UBSan in trap mode, which needs no runtime.
The macOS trees take `release` and `gc`; `build.sh` refuses the rest.

## Vulkan validation

Turns on the two checks that are off by default. Runs against the ordinary
release tree — no separate configure.

```sh
./build.sh linux-x86_64-v2
VK_LOADER_LAYERS_ENABLE='*validation' VK_LAYER_VALIDATE_SYNC=1 \
VK_LAYER_VALIDATE_BEST_PRACTICES=1 FNL_BACKEND=wayland FNL_RENDERER=vulkan \
  ./build/linux/linux-x86_64-v2/release/fenestal-testbed
```

A Windows laptop the harness knows takes it too, against that machine's own
driver: `stress --validation on win64-vulkan-native`, which also checks that
the layer is in the program. So does the bare X server's machine, `stress
--validation on x11-vulkan-bare`, against lavapipe; that machine also takes
the `asan`, `tsan` and `gc` trees, with this desktop's runtimes shipped beside
the program and `tsan-lavapipe.supp` added to `tsan.supp` there.

Does **not** compose with the Mesa screenshot layer — enable both and no PNG is
written. Validate and capture in separate runs.

## ThreadSanitizer

```sh
./build.sh linux-x86_64-v2 tsan
TSAN_OPTIONS=suppressions=$PWD/tsan.supp \
FNL_BACKEND=wayland FNL_RENDERER=vulkan \
  ./build/linux/linux-x86_64-v2/tsan/fenestal-testbed
```

The wrapper sets `-fsanitize=thread` on the compile *and* on both linker
variables. Both matter: this project links an archive and a shared object, and
instrumenting only the executable would leave nearly all the code out.

`tsan.supp` documents what each suppression covers and why. It also carries an
explicit "do NOT add `called_from_lib:libvulkan_radeon.so`" warning — that entry
manufactures ten fake libwayland races. Any new suppression must state what was
established and how it was established.

## Address + UndefinedBehaviour

They share one build.

```sh
./build.sh linux-x86_64-v2 asan
FNL_BACKEND=wayland FNL_RENDERER=vulkan \
  ./build/linux/linux-x86_64-v2/asan/fenestal-testbed
```

## GCC static analyser

Build-only; nothing is run.

```sh
./build.sh linux-x86_64-v2 analyzer
```

One tree compiles every Linux backend, so one analyser run reads Wayland's,
X11's and KMS's code together.

Both Windows targets take it, as a compile-time pass needs no runtime:
`win64-gcc-ucrt`'s is gcc's `-fanalyzer`, and `win64-clang-ucrt`'s the Clang
Static Analyzer (`tools/analyze-cc.sh`), a second reading by another engine:

```sh
./build.sh win64-gcc-ucrt analyzer
./build.sh win64-clang-ucrt analyzer
```

**Build it from scratch when the claim matters.** The analyser tree is an
ordinary incremental build, so a translation unit compiled into it once is never
recompiled and never warned about again — a clean run over a tree that rebuilt
nothing says nothing at all. `rm -rf build/<group>/<tree>/analyzer` before the
sweep,
or force one file by deleting its object under that tree's `CMakeFiles/` and
building the target again. To confirm the flag reached a target you doubt, read
it back out of that target's own `flags.make` under the same `CMakeFiles/`.

**A finding stops the build.** Every analyser tree is `-Werror` (`FNL_WERROR`
for gcc's, `-analyzer-werror` in `analyze-cc.sh` for clang's), so the build
ends at the first translation unit with one. To report all of them, keep it
going: `./build.sh <tree> analyzer -DFNL_WERROR=OFF` for gcc's, or
`cmake --build build/<group>/<tree>/analyzer -- -k` (make's keep-going) after
the first stop for either.

The sanitizer and analyser builds keep `mkfont` and `verifyfont` out of the
instrumentation (`-fno-sanitize=all` per target). They run *during* the build,
so instrumenting them slows the bake for no benefit and fails the build on the
tool's exit status rather than on anything wrong with the project.

## Driving them, rather than sitting in front of them

A checker that only sees startup and teardown checks almost nothing.
`tools/drive/stress.c` exercises the state space under it — the titlebar's
drag, its boxes and lists, maximize, four fullscreen cycles, the corner's
resize, the pointer's capture, text entry, the clipboard, a move to another GPU
and back and, in a Debug tree, the forced faults — in every environment that
will run here, in one round:

```sh
R=build/linux/linux-x86_64-v2/release
$R/stress --variant asan
$R/stress --variant tsan             # sets TSAN_OPTIONS itself
$R/stress x11-vulkan --variant asan  # one of them
```

Running it in more than one environment is what places a finding: the same
round on more than one platform is what tells a bug in the shared core from
one in a backend or a renderer, and it is the default. The harness names
each environment's platform to the program itself.

Validation has no variant of its own. A checker round (`asan`, `tsan`, `gc`)
has the layer in front of it, sync and best-practices with it, unless
`--validation off` declines it; a release round has it where it is asked for:

```sh
build/linux/linux-x86_64-v2/release/stress --validation on wayland-vulkan
```

Under `asan` and `tsan` the round answers more slowly and knows it — it waits
longer at each step for that reason, so expect it to take several times as long
as `release` rather than assuming it has hung.

Every environment on this desktop is driven through the RemoteDesktop portal,
which holds a saved token and asks nothing. If a round reports no input
arriving, look for a modal dialog on the desktop before reading it as a finding
— and do not reach for XTEST to check: on this desktop each XTEST client raises
exactly such a dialog. tools/drive/README.md *Driving a window* has the account.

## Reading the results

The baseline is: `src/` clean under the analyser, all three sanitizers, and
validation including sync and best-practices. Report anything that breaks that.
Both native targets have been held to it -- and `x11-vulkan` is where TSan
earned its keep, finding a race in `src/core/api_state.c` that neither of the
other two platforms had ever tripped.

What each environment last passed, and how many commits ago, is
`build/linux/linux-x86_64-v2/release/status`; what the harness's checks do not
cover is `TODO.md`, *Checks that can be run here and have not been*.

`src/core/` has a second baseline worth checking when anything moves between
directories: it must name no Wayland, X11, Win32 or Vulkan symbol at all.
That is what makes the frame policy shareable between platforms, and
`build/linux/linux-x86_64-v2/release/check-layering` is what checks it — it
counts every directory's references to every API and exits non-zero on one that
should not be there.

`tools/` **had two known `-fanalyzer` false positives and now has none.** That
is a stronger baseline rather than a missing one: with nothing known, *any*
analyser warning anywhere in the tree is a finding, so report all of them.
Verified from scratch on all three targets, tools included, with the flag
confirmed in their `flags.make`.

Both were removed rather than suppressed, and *how* is the part worth reusing.
Each was an invariant the analyser was right not to be able to carry:

* `mkfont.c` — "every element of this range was written", where the fill loop
  walks `(scale, size, glyph)` through `CELL_AT` and the dedup pass reads the
  same memory as a flat run, the two index expressions being equal without
  looking it.
* `font_codec.h` — `prev = out[o - off]` reads a byte the same loop wrote a
  moment earlier, which is the overlapping self-copy the format leans on for
  runs. It only ever fired from `verifyfont`'s translation unit, where the
  destination is a plain `malloc` the analyser can model; the library's own
  `text.c` decodes into mapped device memory it cannot see into.

Both were answered by making the invariant true *at the allocation* instead —
`xcalloc()` in `mkfont.c` and in `verifyfont.c`, each carrying the reasoning and
what the warning was. Neither is a pragma and neither should become one: a
suppression hides the next warning too, and the analyser was not wrong, only
unable to carry an argument. If a new one appears, prefer construction over
suppression and write down which it was.

Silence is only worth something if the checker was switched on. Sync validation
reports nothing both when the code is correct and when the setting was ignored,
so a clean run is worth reporting only alongside what actually loaded:

```sh
# TSan is linked:
ldd build/linux/linux-x86_64-v2/tsan/fenestal-testbed | grep libtsan
VK_LOADER_DEBUG=layer VK_LOADER_LAYERS_ENABLE='*validation' \
FNL_BACKEND=wayland FNL_RENDERER=vulkan \
  timeout 5 ./build/linux/linux-x86_64-v2/release/fenestal-testbed 2>&1 \
  | grep -iE 'loading layer library|insert instance layer'
```

Run that second one *separately* from the round it is vouching for: the loader's
debug output buries the very messages being looked for. And DESIGN.md names the
way to confirm validation bites rather than merely loads — delete the render
pass's external subpass dependency and the same run produces ten
`SYNC-HAZARD-WRITE-AFTER-READ`.
