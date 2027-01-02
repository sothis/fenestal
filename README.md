# Fenestal

[![CI](https://github.com/sothis/fenestal/actions/workflows/ci.yml/badge.svg)](https://github.com/sothis/fenestal/actions/workflows/ci.yml)
[![API version](https://img.shields.io/badge/API-1.2-blue)](include/fenestal/fenestal.h)
[![License: MIT + third-party notices](https://img.shields.io/badge/license-MIT%20%2B%20notices-green)](LICENSE)
[![C standard](https://img.shields.io/badge/C-C11-orange)](CMakeLists.txt)
[![Repository](https://img.shields.io/badge/github-sothis%2Ffenestal-lightgrey)](https://github.com/sothis/fenestal)

**Repository:** <https://github.com/sothis/fenestal>

A portable C11 library: a window, a device, a swapchain, a render thread and a
text overlay, wrapped around a scene that is the caller's. Its backends
are Wayland, X11, Win32, Cocoa (macOS) and KMS -- a console with no
window server, on Linux and FreeBSD, where the window is the whole output; its
renderers are Vulkan, Direct3D 12 and Metal; and a platform is one of each, such
as Vulkan on X11. The GPU is the device that draws. A build has every
backend its system has -- on Linux and FreeBSD, Wayland, X11 and KMS, the one a
program opens chosen when it starts -- and every renderer its system has,
chosen the same way: one build per operating system, as a static library
and a shared object.

![The testbed on X11, drawn with Vulkan](docs/testbed.png)

*The testbed on X11, drawn with Vulkan. The titlebar is the library's;
everything under it is the program's, its panels drawn through the
library's overlay.*

The library owns the frame -- pacing, late latching, resize, DPI changes,
render scale, antialiasing, device-loss recovery -- and stops at one place:
the `on_record` callback, where the caller records the scene. The overlay
and the client titlebar are composited over whatever was recorded.

A program whose picture is made on the CPU -- an emulator, a game drawn a
byte a pixel through a palette -- needs no scene of its own: with
`pixel_scene` it hands each picture to `fnl_pixels_present()` and the
library places, filters and draws it on every renderer. And beside the
window, `fnl_audio_open()` opens a sound stream on PipeWire, WASAPI or Core
Audio, mono or stereo up to 7.1, filled from a callback, and mixes up to
4096 voices into it -- sounds and streamed music placed around a listener or
panned, ranked by priority with the rest virtual, through buses with
ducking, a filter and a reverb (`examples/pixels.c`, `examples/audio.c`,
`examples/voices.c`).

Every window can carry an MCP server inside the program, so that an agent
drives it from inside the process -- its state, keys, text, the pointer and
the frame as drawn -- with tools the program adds beside the library's own
(*Driving it from an agent*).

```
  backend    window, input, outputs, scale, timing, wake-up   5 backends
  renderer   device, swapchain, targets, loss recovery        3 renderers
  frame      pacing, late latch, render scale, AA modes       1 policy
> your scene a command buffer, inside a pass, viewport set    per graphics API
  overlay    text, rectangles, strokes, client decorations    platform-agnostic
```

Four headers ship, in `include/fenestal/`: `fenestal.h`, the portable
surface, which includes no window-system or graphics header; and one for
each renderer -- `fnl_vulkan.h`, `fnl_d3d12.h` and
`fnl_metal.h` -- for what a caller records into and builds pipelines
against.

`DESIGN.md` is the spec: how each part works, what was measured, and what was
tried and left out. `CHANGELOG.md` is what each release changed, `TODO.md`
what is still owed, and `CONTRIBUTING.md` how to report a bug or send a
change; `SECURITY.md` is how to report a vulnerability, and
`CODE_OF_CONDUCT.md` what is expected of participants.

| In the tree | What it is |
|---|---|
| `include/`, `src/` | the library |
| `demos/` | the programs to copy: each a folder that builds on its own against the library (`demos/README.md`) |
| `examples/` | the API reference's snippets, one feature each, every one compiled by the build |
| `testbed/` | `fenestal-testbed`, the application the library is developed with -- not a program to copy (*The testbed* below) |
| `shaders/`, `protocols/`, `fonts/` | the library's shaders, the Wayland protocols it speaks, the faces its overlay text is baked from |
| `tools/` | what the build runs, the fuzzers, the ABI baseline, and the harness that drives the built programs (`tools/drive/`) |
| `docs/` | notes beside the spec: benchmarks, plans and investigations |

## Building

CMake ≥ 3.18, a C11 compiler (gcc, clang, a UCRT-targeted mingw-w64, or
MSVC), and:

| Dependency | Provides |
|---|---|
| `pkg-config` | finds wayland-client, xcb, freetype2 and, on FreeBSD, libdrm; every non-MSVC configure asks for it |
| `wayland-client` + `wayland-scanner` | the Wayland connection's headers and the core protocol's `wayland.xml`, from the package's own data directory; the extension XMLs are vendored in `protocols/`, so no `wayland-protocols` package is needed |
| `xcb` | the X11 connection's headers -- core protocol only |
| Linux's own headers (`linux-libc-dev`) | the KMS backend's DRM and evdev ioctls, and the gamepad reader's evdev; nothing linked |
| `libdrm` (FreeBSD) | the KMS backend's DRM headers; FreeBSD's libdrm names them under `libdrm/`, and the build makes the `drm/` spelling |
| Vulkan loader + headers | `find_package(Vulkan)`: the headers, which reach a consumer through `fenestal::static` or `fenestal::fenestal`; nothing links the loader |
| `glslangValidator` | compiles `shaders/*` to SPIR-V at build time |
| `spirv-cross` | translates the shaders for Direct3D 12 and Metal; needed by every build but one with Vulkan alone, which is every Linux and FreeBSD build |
| `dxc` | Direct3D 12 only: Microsoft's shader compiler, fetched once by `tools/dxc.c` (the Linux release; a Windows build names its own by `FNL_DXC`); run at build time |
| `freetype2` | build-time only: bakes the glyph atlases; not linked |
| pthreads | the render thread |
| a UCRT mingw-w64 (`FNL_MINGW_PREFIX`) | Windows cross only: `win64-gcc-ucrt` takes a UCRT gcc (MSYS2's UCRT64, Arch's `mingw-w64-gcc`, or Debian's unpacked into `/opt` or `~/.local/opt` as `mingw-w64-ucrt-gcc`), `win64-clang-ucrt` llvm-mingw's UCRT release; Ubuntu's mingw is msvcrt's and is refused |
| binutils' PE `ld` and `objcopy` | the clang UCRT tree only: llvm-mingw links with lld, which has no relocatable link; Linux's `binutils-mingw-w64`, or MSYS2's `binutils` |
| MSVC 19.38+ (Visual Studio 2022 17.8) | the MSVC tree on Windows, with the Windows SDK (10.0.20348 or newer) and Ninja (`./build.sh win64-msvc`): `cl.exe` natively, or `clang-cl`, `lld` and LLVM's `llvm-lib`, `llvm-rc` and `llvm-mt` from Linux |
| the MSVC CRT and the Windows SDK | the MSVC tree on Linux: fetched once by `tools/msvc_sdk.c` (through xwin, both it and the package list pinned), and the debug CRT is not in it |
| `clang-21`, `lld-21`, LLVM 21's tools and Apple's SDK | macOS only, cross: the SDK copied once from a Mac by `tools/macos_sdk.c`, and `rcodesign`, which `tools/macpack.c` fetches once, pinned, to sign the app bundles |
| `gcc-aarch64-linux-gnu`, `g++-aarch64-linux-gnu` | ARM Linux only, cross (the Raspberry Pi 4); Ubuntu's, with their own glibc |
| `clang-21`, `lld-21`, `llvm-objcopy` and a FreeBSD sysroot | FreeBSD only, cross: `base.txz` and the ports' headers, fetched once by `tools/freebsd_sysroot.c`; on FreeBSD itself its own clang, the same ports and `llvm-objcopy` (`devel/llvm`, or `FNL_OBJCOPY`) |
| zlib's headers | optional, native trees: `mkdist`, which packs the two source zips; a host without them packs none |
| `mksquashfs` (squashfs-tools), `b3sum`, `flatpak` | optional, Linux release trees: the AppImages and pelf AppBundles (`mksquashfs`; `b3sum` and `zstd` for the AppBundles) around the runtimes `tools/linuxpack.c` fetches once, pinned, and the Flatpak bundles (`flatpak`); FreeBSD release trees: the AppBundles (`mksquashfs` and `b3sum`) around pelf's runtime, which `linuxpack` builds once with a Go toolchain it fetches, pinned; a host without a format's programs packs none of it |
| `curl`, `wget` or `fetch`, and `gzip`, `xz` and `zstd` | what the fetch tools in `tools/` run, for the trees that fetch |

```sh
./build.sh linux-x86_64-v2        # one tree, release: Wayland, X11, KMS
./build.sh linux-x86_64-v3        # the same for x86-64-v3 (AVX2); -v4 too
./build.sh linux-x86_64-v2 asan   # one tree under a checker
./build.sh linux                  # a group: each Linux tree, release
./build.sh win64-gcc-ucrt         # cross build on UCRT, by mingw-w64's gcc
./build.sh win64-clang-ucrt       # the same, by llvm-mingw's clang
./build.sh win64-msvc             # MSVC's tree: cl on Windows, else clang-cl
                                  # here against the CRT and the SDK
./build.sh macos                  # cross build for macOS, both processors
./build.sh freebsd                # FreeBSD: Wayland, X11, KMS -- natively,
                                  # or cross from here against a sysroot
./build.sh linux-arm64            # cross build for ARM Linux
./build.sh                        # every tree this host can build, release
                                  # and the linux-x86_64-v2 clang tree
./build.sh all                    # those and every checker tree
./build.sh bake                   # the baked font alone, for a cross tree
./build.sh dist                   # the source zips alone, no build (by
                                  # the mkdist a native tree built)
```

and then, from a tree:

```sh
R=build/linux/linux-x86_64-v2/release
$R/hello                                      # the smallest demo
$R/hello-x86_64-v2.AppImage                   # as an AppImage
$R/hello-x86_64-v2.sqfs.AppBundle             # as pelf's AppBundle
flatpak install --user $R/hello-x86_64-v2.flatpak
flatpak run io.github.sothis.fenestal.hello   # as a Flatpak
$R/fenestal-testbed                           # the testbed
FNL_BACKEND=x11 $R/fenestal-testbed
```

Every tree lands under `build/<group>/<tree>/<variant>`, the group being
the tree's name up to its first dash; a group named on the command line
(`linux`, `win64`, `macos`, `freebsd`) builds each of its trees the host
can. The trees: `linux-x86_64-v2` (Wayland, X11 and KMS, drawn with
Vulkan, for any x86-64 processor of the last fifteen years), with
`linux-x86_64-v3` and `linux-x86_64-v4` the same for processors with AVX2
and with AVX-512, and `linux-arm64` the same cross-compiled for the
Raspberry Pi 4; `win64-gcc-ucrt` (mingw-w64's gcc on the Universal CRT,
Win32 drawn with Direct3D 12 or Vulkan), `win64-clang-ucrt` (the same,
built by llvm-mingw's clang) and `win64-msvc` (the same, built by cl.exe
on Windows and by clang-cl here); `macos-universal` (Cocoa drawn with
Metal or Vulkan on MoltenVK, both processors' slices joined into universal
binaries by lipo; `macos-x86_64` and `macos-arm64` are a slice each); and
`freebsd-x86_64` (Wayland, X11 and KMS, drawn with Vulkan; natively or
cross from Linux). Variants are `release`, `clang`, `asan`, `tsan`,
`analyzer` and `gc`: `linux-x86_64-v2` takes all six, `linux-x86_64-v3`
and `-v4` release alone, `linux-arm64` release, asan, tsan and gc where its
cross compiler is, `win64-gcc-ucrt` release, analyzer and gc,
`win64-clang-ucrt` release, asan, analyzer (the Clang Static Analyzer) and
gc, `win64-msvc` release and gc, `freebsd-x86_64` release, asan, tsan and
gc, and the macOS trees release and gc. Cross-compiled, `freebsd-x86_64`
takes release and gc: a checker tree needs runtimes a sysroot has none of. A
Linux or FreeBSD program opens the backend its session has -- Wayland, else X11,
else, with neither, KMS on the console -- and says which in its log;
`FNL_BACKEND=wayland`, `x11` or `kms` in its environment opens that one
or fails. Every program draws with the first renderer that works there of
those it has a scene for -- Direct3D 12, Vulkan on Windows; Vulkan on Linux
and FreeBSD; Metal, Vulkan on macOS -- and says which;
`FNL_RENDERER=d3d12`, `vulkan` or `metal` names one.
Arguments after the target and variant go to the configure step. Clean is
`rm -rf build`.

A cross build -- the Windows ones and `freebsd-x86_64` from Linux, the
macOS trees and `linux-arm64` -- takes a baked font rather than making one,
since the font tool runs during the build and would otherwise be compiled for
the target. `./build.sh bake` makes it alone, and a cross build makes one when
none is there. A mingw-w64 tree produces `libfenestal.dll`, `libfenestal.a`
and the `.exe` programs, the library importing only Windows' own DLLs --
`KERNEL32`,
the UCRT's `api-ms-win-crt-*` contracts, `USER32`, `GDI32`, `WS2_32`, `d3d12`
and `dxgi` -- and opening
`vulkan-1.dll` when it tries Vulkan. It links the Universal CRT and not
`msvcrt.dll`, nor any runtime of the compiler's: `build.sh` refuses an
msvcrt-targeted mingw, and the build
checks the import tables (tools/check-crt.cmake). The programs import
nothing more: their Vulkan scenes ask the loader the library opened for
every entry, so a machine without one runs them on Direct3D 12.

`win64-msvc` is the same tree built natively by cl.exe, with Ninja, from
a Windows shell with the Visual Studio environment set: it produces
`libfenestal.dll`, its `fenestal.lib` import library,
`libfenestal-static.lib` and the `.exe` programs. The font is the shared
bake (`FNL_FONT_DIR`), or FreeType's if the tree bakes its own; dxc is
your own, named by `FNL_DXC`. MSVC has no relocatable link and
no objcopy, so the static archive keeps its internal symbols global: the
DLL still exports the API alone, but the archive's "API only" property is
the gcc and clang trees'. The Visual C++ runtime is linked into the images
statically, so none wants its redistributable, and the archive links into
a `/MD` program as into a `/MT` one. `DESIGN.md` *Building Windows with
MSVC* has the rest.

The macOS tree is cross-compiled by clang and `ld64.lld` against Apple's
SDK, once for each processor and then joined by `lipo`. It produces
`libfenestal.dylib`, `libfenestal.a` and the programs, universal, linking
AppKit, QuartzCore and Metal, with MoltenVK beside the programs
(`tools/moltenvk.c`, pinned by SHA-256), which the
library opens when it draws with Vulkan and hands to a program's Vulkan
scene. The two slices are built into `build/macos/macos-x86_64` and
`build/macos/macos-arm64` and joined into
`build/macos/macos-universal/<variant>` (`tools/macos_universal.c`). The release
tree also holds each program as an app bundle beside it, `<program>.app`
(`tools/macpack.c`): the program, MoltenVK where it has a Vulkan scene, the icon
and the notices, signed ad hoc by the Mac's `codesign` where the build ran on
one, as CI's does, and elsewhere by `rcodesign`, fetched once and pinned
(`DESIGN.md` *macOS app bundles*). The harness drives
`macos-universal` on an Intel Mac with each renderer; `DESIGN.md`
*Compatibility*, *Never run on the hardware*, records what has not been.

`freebsd-x86_64` is native, with the base system's clang, Wayland, X11 and KMS
drawn with Vulkan. FreeBSD's evdev is the input, libdrm the
DRM headers, and the event loop is `poll()` rather than epoll. It has no
kernel uevent socket or inotify: on KMS `devd` says when monitors, keyboards
and mice come and go, and where it does not answer they are looked for every
two seconds, as gamepads always are. `DESIGN.md` *Compatibility*, *Never run
on the hardware*, records what has not been.

A Linux release tree, x86-64 at each level or `linux-arm64`, also holds the
testbed and each demo three more ways beside the program, each one file to
copy to another machine and run: `<program>-<arch>.AppImage`,
`<program>-<arch>.sqfs.AppBundle` (pelf's) and `<program>-<arch>.flatpak`,
the arch `x86_64-v2`, `x86_64-v3`, `x86_64-v4` or `aarch64`, made by
`tools/linuxpack.c` from the runtimes it fetches once, pinned, and the host's
`mksquashfs`, `b3sum` and `flatpak`. They bundle nothing the program does not:
the Vulkan loader, Wayland's and xcb's runtimes and the GPU's driver are the
machine's, or the Flatpak runtime's (`org.freedesktop.Platform` 25.08, which
installing the bundle fetches from Flathub). The AppImage and the AppBundle
mount themselves through FUSE and run where the program runs, on a glibc no
older than the build machine's; with no FUSE the AppBundle extracts itself
and the AppImage is unpacked by `--appimage-extract` and started as
`squashfs-root/AppRun`. On a machine with other users start either with
`TMPDIR` naming a directory nobody else can write (`TMPDIR=$XDG_RUNTIME_DIR`):
the AppBundle always, and the AppImage where it is given
`--appimage-extract-and-run`, run from a name under `/tmp` that somebody else
may have made first. The Flatpak is given the GPU and `/dev/input`; a flatpak
older than 1.15.6 does not know the second, and its user adds `--device=all` to
`flatpak run` for gamepads and for KMS. `DESIGN.md` *Linux packages*.

A FreeBSD release tree holds the testbed and each demo as
`<program>-amd64.sqfs.AppBundle` too, pelf's AppBundle around a runtime
`tools/linuxpack.c` builds from pelf's source, since pelf publishes none
for FreeBSD. It runs the machine's squashfuse, so the machine wants
`pkg install fusefs-squashfuse squashfs-tools`; it mounts itself where
the FUSE module is loaded and user mounts are allowed (`kldload fusefs`,
`sysctl vfs.usermount=1`, as root), and extracts itself where not.
`DESIGN.md` *FreeBSD AppBundles*.

`-DFNL_DEV_TOOLS=OFF` leaves the MCP port and the variables that are for
developing a program (*Environment variables*) out of the library, for a
program that is handed to its users. The API is the same.

Optimised builds are `-O3` and hardened (`-DFNL_HARDEN=OFF` to leave that
out). The library, and the programs and demos built beside it, target the
oldest processor the project runs on:
`x86-64-v2` on x86-64, and on 64-bit ARM the Raspberry Pi 4's
`armv8-a+crc`, tuned for its Cortex-A72; a Mac's ARM slice keeps Apple's
M1. `-DFNL_ARCH=` names a newer one (`x86-64-v3`, or `armv8.2-a` with
`-DFNL_TUNE=cortex-a76` for a Pi 5), `-DFNL_ARCH=none` takes the compiler's
own default, and `-DFNL_NATIVE_ARCH=ON` the build machine's CPU. An x86-64
Linux build is marked with its level, and so is a program GNU ld links with
its `libfenestal.a`: on an older processor glibc refuses to start it, "CPU ISA
level is lower than required". cl itself has no `-march` and nothing above
`/O2`, so a `win64-msvc` tree built by cl is baseline x86-64 at `/O2`; built by
clang-cl, as here, it is the others'.

## Using it from another project

`add_subdirectory()` and one line of linking. There is no `install()` and no
package config.

```cmake
add_subdirectory(third_party/fenestal)             # or FetchContent
target_link_libraries(my_program PRIVATE fenestal::static)
```

`fenestal::static` is the archive and `fenestal::fenestal` the shared object.
Each carries its own link line, the system's libraries and nothing else: every
runtime that is not the system's -- the Vulkan loader, `wayland-client`, `xcb`,
`libpipewire-0.3` -- is opened at run time, so a machine missing one still runs
the program on what it has; so are the system's own sound and gamepad libraries
(WASAPI's `ole32` and `avrt`, XInput, AudioToolbox, CoreAudio and
GameController), which add nothing to the link line. A program whose own scene
calls Vulkan need not link the loader either:
`FnlVulkanGpu::get_instance_proc_addr` is the one the library opened, and
`demos/motion/scene_vulkan.c` asks it for every entry, with `VK_NO_PROTOTYPES`
defined so that a call it did not ask for fails to compile. The Vulkan headers
come with either. A Linux or FreeBSD build has Wayland, X11 and KMS, and the
program opens the first the session has: Wayland where `WAYLAND_DISPLAY` is
set, X11 where `DISPLAY` is, KMS where neither is; `FNL_BACKEND=x11` in a
program's environment opens that one or fails, and `FNL_RENDERER=vulkan` draws
with that renderer or fails. The same two names are settings at configure
(`-D`, or a `set()` before the `add_subdirectory()`), where they choose what is
built: `FNL_RENDERER` (`vulkan`; `d3d12` on Windows, `metal` on macOS; or
`all`, the default, for every one the system has) is the one a consumer
normally sets, and a build of several renderers wants `FnlInitDesc::renderers`
to say which the program has a scene for; `FNL_BACKEND` (`wayland`, `x11` or
`kms`; `linux`, the default on Linux, for all three, and `freebsd` on FreeBSD)
builds one backend alone. A program that links the loader anyway
(`Vulkan::Vulkan`) gets, in a cross build, a library to link synthesised from
the sources (MoltenVK's stub on macOS), and `FNL_VULKAN_SCAN` lists globs over
the consumer's own so that it has the entry points they call. A build that is
not CMake's has `fenestal.pc` in a Linux or FreeBSD build tree.

A program built by mingw-w64's **gcc** wants `-static` on its own link, or that
compiler's `libwinpthread-1.dll` beside it: gcc's thread-locals, which the
library has some of, take their locks from that DLL, which is no part of
Windows, and a program that does not bring it takes whichever file of that name
the current directory or `PATH` has. The library's DLL is linked so already, and
llvm-mingw's clang and MSVC need neither.

A program with a scene compiles its shaders as the library does, for each
renderer it has a scene for, with the function the library defines:

```cmake
fnl_add_shaders(my_shaders
    SHADERS shaders/scene.vert shaders/scene.frag
    RENDERERS vulkan d3d12 metal       # those it has a scene for
    TARGETS my_program)                # the headers' directory, and the order
```

`scene.vert.h` holds `scene_vert_spv` (SPIR-V), `scene.vert.dxil.h`
`scene_vert_dxil` and `scene.vert.msl.h` `scene_vert_msl`, each made where
the library has that renderer (`cmake/fenestal_shaders.cmake`).
`fenestal::headers` is the headers alone, for a tool that reads the API's
types and links nothing of it.

Cross-compiled for Windows, a program names the toolchain file and nothing
else where this checkout has baked and fetched (`./build.sh bake`, and
`dxc --fetch` from a Linux tree's `dxc`, which a Windows tree's build does
once): the font, `dxc` and the binutils PE tools llvm-mingw's tree needs are
found as `build.sh` finds them --

    cmake -S . -B build-win \
          -DCMAKE_TOOLCHAIN_FILE=third_party/fenestal/cmake/mingw-w64-x86_64.cmake

`demos/` holds the programs to copy, each a folder with its scenes, its
shaders and a `CMakeLists.txt` of its own that takes the library by those
lines -- configured on its own, or added by this tree's build, which builds
every demo in every tree that way. `demos/README.md` lists them.

```sh
cmake -S demos/texture -B build/texture
cmake --build build/texture
```

The smallest program is `demos/hello`: a window with a black scene and no
callbacks at all. `examples/hello.c` adds a line of text and reports every
failure; its core:

```c
FnlInitDesc desc;
memset(&desc, 0, sizeof desc);
desc.size           = sizeof desc;
desc.header_version = FNL_VERSION;
desc.title          = "hello";
/* No scene of its own, so any renderer the build has will do. */
desc.renderers      = FNL_RENDERERS_ANY;

FnlApp *app;
FnlResult rc = fnl_init(&desc, &app);
if (rc < 0) {
    fprintf(stderr, "%s: %s\n", fnl_result_str(rc), fnl_last_error());
    return 1;
}

FnlCallbacks cb;
memset(&cb, 0, sizeof cb);
cb.size       = sizeof cb;
cb.on_overlay = on_overlay;      /* draws text with fnl_overlay_text() */
rc = fnl_run(app, &cb);
fnl_shutdown(app);
```

What a caller has to know beyond the API reference:

- **Input is a queue.** Drain `fnl_poll_event()` in `on_overlay`, and in
  `on_record` too when input moves the scene -- it runs first, so a camera
  turned only in `on_overlay` is a frame late.
- **An interface with pipelines of your own goes in `on_record_window`**, which
  records over the finished scene at the window's resolution, under the
  overlay. In `on_record` it is scaled and antialiased with the scene.
- **Animation asks for its next frame.** The recording is cached; call
  `fnl_invalidate()` from inside the frame while something moves.
- **Per-draw data is push constants**, which live in the recording.
- **Uploads go through the library's queue from `on_gpu_created`.** On Vulkan
  by `fnl_vulkan_queue_submit()`, which takes the lock the library's own submits
  take, since every window's thread submits on the one queue, and refuses any
  thread but the one the window's callbacks run on and its
  `fnl_scene_prepare()` job's. A worker of your own hands its upload to the
  first with `fnl_post()`.
- **The main thread has a loop of its own, and yours can join it.** A socket,
  a pipe or a child's output waits in the pump with `fnl_watch()`, and
  another thread reaches the main thread with `fnl_post_main()`; both run
  there at the end of a turn (`examples/watch.c`).
- **Every filled overlay rectangle is a background.** Anything that must sit
  over a stroke or an earlier rectangle calls `fnl_overlay_flush()` first;
  glyphs are one draw issued last, so nothing sits over text.
- **Some input is the library's**, in every program, and still reaches the
  queue: a left click in the scene captures the pointer -- a finger never
  does -- and `F9` gives it back, `F11` is fullscreen, `F2` starts and stops
  the scene's clock (`fnl_set_scene_motion()`), and `Escape` closes the
  window unless text entry is on, or asks with `FNL_EVENT_CLOSE` where the
  program set `confirm_close`. `F5` shows the library's metrics panel until a
  program binds it to another key or to none (`fnl_set_metrics_key()`);
  `no_diagnostic_keys` unbinds `F5` and `F2` from the start. `Tab` moves the
  keyboard focus among the claims that ask for it (`fnl_claim_focus()`).

## Environment variables

The library reads these in every program's environment. Built with
`-DFNL_DEV_TOOLS=OFF` it reads neither `FNL_MCP` and `FNL_MCP_WARP` nor
`FNL_ECHO_EVENTS`, `FNL_FREEZE_TIME`, `FNL_FRAME_TIME`, `FNL_HIDE_DECOR`,
`FNL_COST_PARTS` and `FNL_VK_VALIDATION`. In a process with more privilege
than whoever started it -- setuid, setgid or a file capability on POSIX, a
program raised on Windows, or root that kept a user's `HOME` -- the variables
that name files, sockets, caches or programs are not read: DESIGN *More
privilege than its caller* says which, and what happens to the checks that
are not.

| Variable | Effect |
|---|---|
| `FNL_BACKEND` | Linux and FreeBSD: `wayland`, `x11` or `kms` opens that backend or fails |
| `FNL_RENDERER` | `vulkan`, `d3d12` or `metal` draws with that renderer or fails |
| `FNL_GPU` | the device, by part of its name, or by its number in the startup log among the GPUs of the renderer the window starts with (`FNL_RENDERER` names another) |
| `FNL_COLOR` | `srgb`, `linear` or `pq`: the colour to present in, where the output offers it, or the window fails (the testbed's `--colour` only asks) |
| `FNL_SCALE120` | a test fixture: run at this surface scale in 120ths (120 is 100%) instead of the desktop's, for every window of the program |
| `FNL_LATE_LATCH_MS` | a tuning fixture: hold the late-latch delay at this many milliseconds instead of tuning it |
| `FNL_VSYNC=1` | present with vsync; it is off by default, and `fnl_set_vsync()` turns it on at run time |
| `FNL_MAX_FPS=<n>` | the frame rate a window without vsync is capped at, 360 by default; `0` draws flat out, for measuring; the titlebar's spin box changes it at run time |
| `FNL_ECHO_EVENTS=1` | print every event the program is handed, on stderr |
| `FNL_FREEZE_TIME=<seconds>` | hold the scene's clock (`FnlFrame::scene_time`) at that many seconds, for a capture that is the same picture every run; the event clock runs on (`fnl_set_scene_time_frozen()`) |
| `FNL_FRAME_TIME=<seconds>` | hold the frame clock too, `FnlFrame::time` with `scene_time`, from the first frame on; the MCP port's `capture` and `record` move it. `fnl_time()` and the events' stamps run on |
| `FNL_HIDE_DECOR=1` | draw no titlebar and no outline, for a capture of the presentable area alone; the geometry and the hit tests are as before |
| `FNL_COST_PARTS=1` | in the frame-times log (the testbed's `--frame-times`), what the two cost figures are made of (`docs/comparable-frame-costs.md`) |
| `FNL_GPU_RANK` | the GPU list ranked by measured frame rate (the testbed's `--gpu-rank`) |
| `FNL_KMS_OUTPUT`, `FNL_KMS_LAYOUT`, `FNL_GPU_DRIVER` | KMS: the output, the keyboard layout, a move between kernel drivers (*On a bare display*) |
| `FNL_KMS_ASPECT`, `FNL_KMS_OVERSCAN`, `FNL_KMS_RATES` | KMS: what a mode of another shape than the panel's does (`squeeze`, `native`, `stretch`), what a TV timing an HDMI monitor overscans does (`pc`, `drop`, `keep`) and which refreshes are offered (`all`, `native`), for a program that does not call `fnl_set_aspect()`, `fnl_set_overscan()` and `fnl_set_rates()` (*On a bare display*) |
| `FNL_NO_INPUT_METHOD=1` | Wayland: leave the compositor's input method unbound, so the library composes text itself |
| `SDL_GAMECONTROLLER_IGNORE_DEVICES`, `SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT` | Linux and FreeBSD: gamepads left unread, or the only ones read, as `0xVVVV/0xPPPP` vendor and product pairs, comma between them, as SDL reads them |
| `XDG_ACTIVATION_TOKEN` | Wayland: the launcher's token, which the first window spends to be raised and focused (xdg-activation) |
| `FNL_VK_VALIDATION=1` | Khronos' validation layer in the library's Vulkan instance alone, and so in a caller's scene drawn on it; a loader without the layer makes the instance without it and says so |
| `FNL_FAULT=<name>` | a Debug tree: force the named fallback path (DESIGN *Forcing the paths that never run*) |
| `FNL_MCP=1` / `<path>` / `tcp:<port>` | open an MCP server in the program, on `fenestal-<pid>.sock` in the user's runtime directory (`$XDG_RUNTIME_DIR`, `$TMPDIR`, or a private `fenestal-<uid>` made below a shared one; `%TEMP%` on Windows), on that path, or on 127.0.0.1's port (`0` any free one; every local user's to connect to, where the socket is the user's alone), for an agent to drive the window (*Driving it from an agent*); `0`, `false`, `off` and `no` are off. A program's `FnlInitDesc::mcp_socket` decides where it is non-NULL; `FNL_MCP` is read where that is NULL, and not at all by a process with more privilege than its caller |
| `FNL_MCP_WARP=1` | with the MCP port: put the window server's real cursor where the port's pointer goes (KMS's own cursor always follows; on Wayland only where the compositor has `wp_pointer_warp_v1` and allows it) |

## Driving it from an agent

A program of any kind built on Fenestal can be driven by an MCP client -- Claude
Code, an IDE, a script -- with no help from the window server:

    FNL_MCP=1 ./fenestal-testbed     # logs "mcp: serving on <path>"

The server speaks MCP's stdio framing on a Unix socket, so a client that
starts a command reaches it through `socat`; in a project's `.mcp.json`:

    { "mcpServers": { "fenestal": {
        "command": "socat",
        "args": ["-", "UNIX-CONNECT:/run/user/1000/fenestal-1234.sock"] } } }

Where there is no `socat` -- Windows -- every tree builds `fenestal-mcp`,
which is the same bridge and, given no path (`"command": "fenestal-mcp"`),
finds the newest `fenestal-*.sock` the user owns in the same private
directory; `--dir` prints that directory.

(`FNL_MCP=/some/fixed.sock` names the path, which suits a `.mcp.json`;
`FNL_MCP=tcp:7400` listens on 127.0.0.1's port 7400 instead, for a client
that cannot reach a socket file, through `socat - TCP:127.0.0.1:7400` or
`fenestal-mcp tcp:7400` -- a port every local user can connect to, and can
be listening on before the program is, which the log says.) A
program opens the port itself with `FnlInitDesc::mcp_socket`, which takes the
same words; where it is non-NULL it is the program's decision, and `FNL_MCP`
applies only where it is NULL, so `mcp_socket = "0"` forbids the port. It
adds tools of its own with `fnl_mcp_add_tool()`: a name, a description, an
input schema and a handler that answers with text or an image
and reads its arguments with `fnl_mcp_arg_number()`, `fnl_mcp_arg_bool()`
and `fnl_mcp_arg_string()` (`examples/mcp_tools.c`). The library's
tools are `state`, `events`, `key`, `text`, `pointer`, `touch`, `pad` (a
gamepad of its own, where the program opened pads), `capture` (a PNG of the
frame as drawn, not as composited, at a `time` where one is named), `record`
(frames stepped through time and written raw to a file or a FIFO),
`controls` (where the library's titlebar controls are), `window` (the knobs
the titlebar drives), `log` (the warnings and errors it has logged),
`process` (the process's CPU, memory and frames) and, in a Debug tree,
`fault`; `tools/list` says what each takes. One client at a
time, the socket is the user's alone (a port is not), and nothing is open unless
asked for, or at all in a library built with `-DFNL_DEV_TOOLS=OFF`. DESIGN
*Driven from inside* has what it is and is not for.

## The API reference

`build/api/index.html`, written from the headers by `build.sh` after a build
that succeeds, where a native tree has built the tool, is the reference: every
declaration with its comment and the thread it may be called from, and the
examples in `examples/` -- a window with text, the event queue, a loop of
the caller's own, an image in the overlay, the program's icon, a text field
with copy and paste, a titlebar of the caller's own, a panel of the
caller's, the display modes, the frame statistics, the GPU list, the metrics
panel, a game's keys and clock, the MCP port's tools of the program's own,
the pixel scene, a scene prepared off the render thread, the program's
descriptors in the pump's wait, gamepads, an audio stream and its voices,
and a scene recorded through each renderer's seam. Every tree compiles and
links each of them that its renderers allow.

## Compatibility

Fenestal is 1.2. A program built against 1.x builds and runs against every
later 1.y, at the source and at the binary: `fnl_init()` accepts a header whose
minor is not above the library's, the shared object's symbols are versioned by
the release that added them (`FENESTAL_1_0`, `FENESTAL_1_1` and so on, in
`libfenestal.so.1`), and only additions are made.
The header's *stability* block is the promise, and says what 1.0 is not (a
runtime move, per-pixel TAAU motion; touch, pens and gamepads came in 1.2)
and what is experimental (HDR). `CHANGELOG.md` says what each release added. The
headers compile as C11 and as C++11 through C++20.

**Antialiasing.** `FNL_AA_TAAU` is the recommended mode: the caller applies
`FnlFrame::jitter_x/y` to its projection and provides motion vectors, and the
library resolves the jittered frames into the window; `fnl_set_supersample()`
optionally adds spatial sampling (100 off; 150-200% for quality-first use).
`FNL_AA_MSAA` (FSAA) and `FNL_AA_MLAA` remain in 1.x for compatibility but are
deprecated for new code.

The library builds under MSVC as under the others, though the static archive
keeps its internal symbols global there (DESIGN *Building Windows with MSVC*).

## On a bare display

The programs open KMS from a text console, or over ssh, on a machine
where no X server or compositor holds the GPU -- by themselves where the
session has neither `WAYLAND_DISPLAY` nor `DISPLAY`, or named with
`FNL_BACKEND=kms`: the program opens `/dev/dri/card*` first and takes an
output whole, so its user wants groups `video` and `input`. The window is the
output, opened at its preferred mode and maximized for its whole life, so its
titlebar has fullscreen and close and no minimize or maximize; `F11` takes the
titlebar away and brings it back. Beside the controls the titlebar lists the
output's display modes, refresh and all, and the card's other connected
outputs: a pick sets the mode, or moves the window to that output at its
preferred mode and gives the one left back to the console -- what
`fnl_request_mode()` and `fnl_request_output()` do for a program; there is no
`Fs Upsample` box. A mode of another shape than the panel's is drawn at the
panel's shape and squeezed into the mode, so the monitor's stretch leaves
circles round, and a TV timing an HDMI monitor would overscan is set at a
computer's timing of the same size and refresh, so its edges are not cut off;
`fnl_set_aspect()` and `fnl_set_overscan()` choose otherwise (`FNL_KMS_ASPECT`
and `FNL_KMS_OVERSCAN` for a program that does not), and `fnl_pixel_aspect()`
says how wide a pixel is shown where the stretch is left to the monitor.
Only the panel's own refresh is offered, since a monitor that converts the
others -- tearing or dropping frames -- says so nowhere; `fnl_set_rates()`
(`FNL_KMS_RATES=all`) offers every refresh it lists. A
monitor plugged in joins the list, and the window leaves one unplugged for
another, or waits for one. `FNL_KMS_OUTPUT=HDMI-A-1` picks the output it opens
on by the kernel's name for it, where the default is the first panel
connected, else the first output. The pointer is drawn on the output's cursor
plane, the layout is the console's (`/etc/default/keyboard` or
`/etc/vconsole.conf`, built from xkeyboard-config's own files, so no tool is
run) or the one `FNL_KMS_LAYOUT=de(nodeadkeys)` names -- `--layout=` in the
testbed; under a window server the variable does nothing and the session's
layout applies -- and the keyboards are grabbed for as long as the program
runs, so nothing typed reaches the console underneath; `Esc` quits. A driver
offering `VK_EXT_acquire_drm_display` presents the display itself; where none
does (lavapipe has no display), each frame is drawn on a headless surface and
copied onto the output, and the log says which. `FNL_GPU_DRIVER` (the
testbed's `--gpu-driver=`) offers a move of an NVIDIA GPU between nouveau and
NVIDIA's own driver with the window open, an entry in the GPU box for each.

On FreeBSD the same backends are there, but the devices want a devfs rule
or the `video` and operator groups rather than Linux's `video`/`input`.
Gamepads and joysticks (`FnlInitDesc::pads`) are read from
`/dev/input/event*` there as KMS's keyboards are. A pad's node is the group
`games`'s from its driver (`hgame(4)`, `xb360gp(4)`, `ps4dshock(4)`), so being
in that group is enough; the other nodes are root's until a
rule in the system's ruleset gives them to a group of the user's, such as
`add path 'input/*' mode 0660 group input` (`devfs.rules(5)`), which moves the
pads off `games` too. On Linux
the session's ACL gives a pad to its user. FreeBSD has no console layout
files, so the layout is US unless `FNL_KMS_LAYOUT` names one. `devd` says when
monitors, keyboards and mice come and go, and they are looked for every two
seconds where it does not answer; the NVIDIA/nouveau move is Linux's alone.

## The testbed

`fenestal-testbed` is the application the library is developed with, not a
program to copy -- `demos/` holds those. It puts every knob the library has
within reach: the titlebar's controls, the options and keys below, a
custom-titlebar mode, the benchmark mode, and the logs the harness in
`tools/drive/` reads when it drives the program on each platform. Its scene
is a test pattern. `fenestal-dev`, beside it in every tree, is the
harness's own instrument (its `pace`, `lifecycle` and `open` modes).

The titlebar is the library's, as in every program: the program's icon
before the title (the brand kit's, which the testbed sets), window
buttons, a size drop-down, the `VSync` and `Fs Upsample` checkboxes, a
frame-rate spin box (an integer, 0 for no cap, typed into or turned by the
wheel, naming the display's refresh while vsync is on), an antialiasing
drop-down (`No AA`, `FSAA`, `MLAA`, `TAAU`; FSAA and MLAA are legacy, TAAU is
recommended), and a GPU drop-down that moves
the window onto another GPU while it stays open -- a second card, lavapipe
beside the hardware, or a GPU of another renderer, Direct3D 12's beside
Vulkan's -- drawn dim where there is only one; and before
it, where the window is wide enough, an output drop-down naming the
monitor the window is on, following it as it is dragged, and moving it to
another -- dim where there is one, and on Wayland, whose clients place no
window. Drag it to move, double-click to maximize.

| Input | Whose | Action |
|---|---|---|
| `W`/`A`/`S`/`D`, arrows, `Shift` | testbed | the movement keys: the keybindings panel lights their rows (nothing moves yet) |
| `F1` | testbed | keybindings and status lines |
| `F3` | testbed | text entry on and off |
| `F4` / `F6` | testbed | copy a fixed string / paste |
| `F7` | testbed | move the window to the next output |
| `F8` | testbed | step the scene-motion vector TAAU reprojects by (`Shift` steps back) |
| `F10` | testbed | the other windows shown and hidden (`--second-window`, `--every-output`) |
| `F12` | testbed | what the second window draws: its own scene, a joined canvas, a mirror |
| `I` | testbed | the picture on and off |
| `O` | testbed | the shapes panel on and off |
| `F2` | library | the scene's clock, which starts and stops the test pattern's motion |
| `F5` | library | the metrics panel (`fnl_set_metrics_panel()`), shown from the start here: FPS counter, frame cost, input latency, and this process's CPU (a share of the whole machine), RAM, VRAM on the GPU drawing (named), GPU use (its frames' share of the GPU's time) and the threads the program and the library run; its footer names the key that hides it |
| Left click in the scene | library | captures the pointer; `F9` releases it |
| `F11` | library | fullscreen |
| `Esc` | library | quit |

Its options, beside the environment variables above:

| Option | Effect |
|---|---|
| `--scale=<n>` | surface scale 1 to 8 instead of the desktop's |
| `--colour=<space>` | present in `srgb` (the default), `linear` (an extended-range HDR output) or `pq` (BT.2020 and ST 2084) where the output offers it; a request, and `FNL_COLOR` in the environment names one that is taken or fails |
| `--gpu=<n>` / `--gpu=<name>` | the device by its number in the startup log among the GPUs of the renderer it starts with, or by part of its name (also `FNL_GPU`) |
| `--layout=<spec>` | KMS: type through this layout instead of the console's, `de(nodeadkeys)`, `de,us` for two groups, XKB options after a space (also `FNL_KMS_LAYOUT`; KMS's alone) |
| `--aspect=<how>`, `--overscan=<how>` | KMS: a mode of another shape than the panel's squeezed (the default), left out or stretched; a TV timing an HDMI monitor overscans set at a computer's timing (the default), left out or kept (also `FNL_KMS_ASPECT`, `FNL_KMS_OVERSCAN`) |
| `--rates=<which>` | KMS: the panel's own refresh alone (`native`, the default), or every refresh the monitor lists (`all`; also `FNL_KMS_RATES`) |
| `--gpu-driver=<d>` | KMS: offer a move of an NVIDIA GPU between nouveau and NVIDIA's driver with the window open, an entry in the GPU box for each renderer, `nouveau`/`nvidia` binding it first (also `FNL_GPU_DRIVER`) |
| `--gpu-rank=<r>` | the GPU box ranked by each entry's measured frame rate, kept in the user's cache, best first, every start opened on the first; measured only where it is asked for, the window showing the time left and taking no input meanwhile. `calibrate`: measure every entry on this display, as the box's last row does; `keep`: use it, never measure; `order`: order the box by it and start as without; `off`: use none (also `FNL_GPU_RANK`) |
| `--no-late-latch`, `--late-latch=<ms>` | sample state at the top of the frame, or at a fixed delay |
| `--custom-titlebar` | the testbed draws the titlebar instead of the library |
| `--bare-titlebar` | the library's bar with none of its own controls in it (`no_titlebar_controls`) |
| `--app-id=<id>`, `--app-name=<name>` | the program's identity to the desktop, and the name to show |
| `--second-window` | open a second window on the same host; `F10` shows and hides it, `F12` cycles what it draws |
| `--every-output` | open a window on every output the first can be moved to, and on each plugged in later, each drawing its own picture and setting its own mode -- on KMS a window a monitor; `F10` hides and shows them all, a close button hides one |
| `--view=<v>` | what the other windows draw from the start, as `F12` cycles it: `own` (the default), `join` or `mirror`; `own-pattern` is `own` with the test pattern in place of the cube |
| `--frame-times` | where each frame's time went, a line each half second on stderr (`FNL_COST_PARTS=1` adds what the two cost figures are made of) |
| `--frame-cpu-log` | `fnl_frame_cpu_ms()` on stderr twice a second |
| `--frame-stats-log` | the frame loop's totals and the rows they are made of, twice a second on stderr |
| `--reserve-log` | `fnl_titlebar_reserve()`'s answer twice a second, for a caller's titlebar |
| `--shapes` | the shapes panel from the first frame (`O` toggles it): the wash, rounded rectangle, disc and gradient |
| `--freeze` | the scene at a held pose while the library's clock runs, so TAAU still gathers its samples (`F2` stops the clock) |
| `--supersample=<n>` | render the scene at `n` percent each way, 100 (off, the default) to 400, and filter it down to the window (`fnl_set_supersample()`) |
| `--fps=<n>` | hold the window to `n` presents a second: a moving scene advances further between frames |
| `--width=<pt>` | open the window at this presentable width in points, for capturing the titlebar where a control gives way |
| `--interface=<w>` | a panel of thin lines and small text by a pipeline of the program's own: `window`, over the finished scene at the window's resolution (`on_record_window`), or `scene`, the same panel scaled and antialiased with the scene |
| `--cursor-image` | the pointer over the scene as a picture of the program's, with whether the backend shows it on stderr |
| `--key-labels` | what each key prints under the keyboard layout (`fnl_key_label()`), on stderr at the first frame and at every change of layout |
| `--screenshot=<file>` | the window's 30th frame written as a PPM, the program's area of it (`fnl_screenshot_take()`) |
| `--vsync` | present with vsync (`FNL_VSYNC=1` for any program); it is off by default, capped at 360 fps |
| `--no-vsync` | draw flat out, for measuring: no vsync and no cap (`FNL_VSYNC=0 FNL_MAX_FPS=0` for any program) |
| `--transition=<ms>` | how long the first frames after a move to another GPU, renderer or kernel driver dissolve from the last frame before it; the library's own is 250, and 0 is a cut |
| `--echo-events` | print every event (`FNL_ECHO_EVENTS=1` for any program) |
| `--text-input` | text entry on at startup: with `--echo-events` each character a key types is a line of its own, and Escape no longer closes the window, so close it from the titlebar |
| `--pads` | read gamepads and joysticks (`FnlInitDesc::pads`): each that joins, its buttons and its sticks are lines on stderr, and the south button shakes it |
| `--no-touch-pointer` | a touchscreen's first contact is not also the pointer; the touch events alone reach the scene (`no_touch_pointer`) |
| `--footprint-log` | this process's CPU, RAM and VRAM -- the metrics panel's figures, but the CPU as a share of one core -- on stderr twice a second, for a harness that cannot read the screen |
| `--bench` | the benchmark mode: a panel of options worked with the mouse, a run in a window of its own, and a `fenestal-bench/1` record of it; `--bench-run` starts at once, `--bench-<key>=<value>` sets an option, `--bench-replay=<record>` takes a record's, `--bench-list` names them (DESIGN *Benchmarking*) |
| `--licence` (`--license`) | the baked font's name, notice and licence |
| `-h`, `--help` | usage |

`./run_all.sh` starts the release testbed twice side by side with the same
arguments: on Wayland and X11.

## Licence

| Component | Licence |
|---|---|
| Source code (C, Objective-C, GLSL, shell, PowerShell, CMake) | [MIT](LICENSE) |
| Documentation (`docs/`, and the Markdown that documents) | [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) |
| The programs to copy (`demos/`) and the API reference's snippets (`examples/`) | [CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/) |
| The fonts, the Wayland protocols, the keysym table and the rest of [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) Part 1 | their authors' -- see that file |

Copyright © 2026 Janos Sonntag. Every source file of the project's own says
whether it is MIT or CC0 in an `SPDX-License-Identifier` line at its top;
[`LICENSE`](LICENSE) holds the rules and the MIT text. Redistributing Fenestal,
in source or binary form, carries `THIRD_PARTY_NOTICES.md` with it.

The baked glyphs, Fenestal Glyphs Sans and Fenestal Glyphs Mono, are renamed
modified versions of Ubuntu Sans and Ubuntu Sans Mono (`fonts/ubuntu/`),
under the Ubuntu Font Licence 1.0. Its licence and notice must travel with
every binary that carries the atlas: they are built into the library, and a
program reaches them through `fnl_font_notice()` and `fnl_font_licence()`.
