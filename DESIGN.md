# Fenestal: the design

The spec. `README.md` is how to build and use the library; this records the
measurements, the rejected alternatives and the reasoning behind nearly every
constant, and the sections the source cites by name (*DESIGN* in a comment)
are here.

A portable C11 library: a window, a device, a swapchain, a render thread and a
text overlay, wrapped around a scene that is the caller's. Its five
backends are Wayland, X11, KMS, Win32 and Cocoa and its three renderers
Vulkan, Direct3D 12 and Metal: one build per operating system,
with every backend and renderer that system has, as `libfenestal.a` and a
shared object (*One build per operating system*). `testbed/` is the
application the library is developed with, the programs under `demos/` are
the ones to start a program of your own from, and `examples/` holds the API
reference's snippets.

The library owns the frame — pacing, late latching, resize, DPI changes, render
scale, antialiasing, device-loss recovery — and stops at one place: the
`on_record` callback, where the caller records the scene. The overlay and the
client titlebar are composited over whatever was recorded.

```
  backend    window, input, outputs, scale, timing, wake-up   5 backends
  renderer   device, swapchain, targets, loss recovery        3 renderers
  frame      pacing, late latch, render scale, FSAA/MLAA/TAAU 1 policy
> your scene a command buffer, inside a pass, viewport set    per graphics API
  overlay    text, rectangles, strokes, client decorations    platform-agnostic
```

The caller's row is in the middle, not on top.

The first two rows name this document's terms. Wayland, X11, Win32, Cocoa
and KMS are the library's *backends* (`src/backend/<name>/`, the seam
`FnlBackendVtbl`, which a build has every one of for its system and
`fnl_init()` chooses among); Direct3D 12, Metal and Vulkan are its
*renderers* (`src/renderer/<name>/`, the seam `FnlRendererVtbl`, which a
build has every one of for its system too and `fnl_init()` chooses among
on the open window). A *platform* is one of each -- X11 with Vulkan, Win32
with Direct3D 12 -- and a build tree, one per operating system and
processor (`linux-x86_64-v2`, `win64-gcc-ucrt`, `freebsd-x86_64`,
`macos-universal`, and the other compilers' and levels' trees of a system:
`win64-clang-ucrt`, `win64-msvc`, `linux-x86_64-v3`), builds every platform its
system has (*One build per operating system*). A *GPU* is the device that does
the drawing, hardware or a software rasteriser such as lavapipe or WARP.

Four headers ship: `include/fenestal/fenestal.h`, the portable surface, which
includes no window-system or graphics header at all; and one interop header
per renderer, such as `include/fenestal/fnl_vulkan.h`, for what a caller
records into and what it builds pipelines against.

## Building

Requires CMake ≥ 3.18, a C11 compiler, and:

| Dependency | Provides |
|---|---|
| `pkg-config` | finds wayland-client, xcb, freetype2 and, on FreeBSD, libdrm: every non-MSVC configure asks for it |
| `wayland-client` + `wayland-scanner` | the Wayland display connection's headers, and the core protocol's `wayland.xml` from the package's own data directory; protocol stubs are generated from that and from the vendored extension XML in `protocols/`, so no `wayland-protocols` package is needed. Opened at run time, not linked |
| `xcb` | the X11 display connection's headers — core protocol only, no `xcb-randr`, `xcb-xkb`, `xcb-icccm` or `xcb-cursor`. Opened at run time |
| Vulkan loader + headers | `find_package(Vulkan)`: the headers, which reach a consumer through `fenestal::static`; the library opens the loader at run time and hands it to a caller's scene (`FnlVulkanGpu`) |
| `glslangValidator` | compiles `shaders/*` to SPIR-V, embedded as C arrays at build time |
| `spirv-cross` | translates that SPIR-V to HLSL and MSL, and the build checks each (*One shader source*); every renderer but Vulkan draws with it, so it is optional only where Vulkan is the one renderer: every Linux and FreeBSD build, and `-DFNL_RENDERER=vulkan` elsewhere |
| `dxc` | Direct3D 12's: compiles that HLSL to signed DXIL, fetched once by `tools/dxc.c` (on Windows named by `FNL_DXC`); a tool the build runs |
| `freetype2` | **build-time only** — `tools/mkfont` bakes the glyph atlases with it; the program does not link it |
| pthreads | the render thread |
| Linux's own headers (`linux-libc-dev`) | the KMS backend's DRM and evdev ioctls; nothing linked |
| `libdrm` (FreeBSD) | the KMS backend's DRM headers; FreeBSD names them under `libdrm/`, and the build makes the `drm/` spelling Linux's sources use |
| a UCRT mingw-w64 | the Windows cross build: MSYS2's UCRT64 or llvm-mingw's UCRT release. Ubuntu's is msvcrt's and is refused, as is a configure that names one |
| binutils' PE `ld` and `objcopy` | the same build where that compiler is llvm-mingw's clang, whose lld has no relocatable link |
| MSVC 19.38+ (Visual Studio 2022 17.8), the Windows SDK (10.0.20348 or newer) and Ninja | the MSVC tree on Windows (`win64-msvc`), built natively by cl.exe |
| `clang-21`, `lld-21`, `llvm-rc`/`llvm-mt` and the MSVC CRT and Windows SDK | the same tree cross-compiled here by clang-cl, the SDK splatted once by `tools/msvc_sdk.c` (*Cross-compiling the MSVC tree*) |
| `clang-21`, `lld-21`, LLVM 21's tools and Apple's SDK | the macOS tree, cross-compiled here: the SDK copied once from a Mac by `tools/macos_sdk.c` (*Cross-compiling for macOS*) |
| `gcc-aarch64-linux-gnu`, `g++-aarch64-linux-gnu` | the ARM Linux tree, with their own glibc (*Cross-compiling for ARM Linux*) |
| `clang-21`, `lld-21`, `llvm-objcopy` and a FreeBSD sysroot | the FreeBSD tree cross-compiled here: `base.txz` and the ports' headers, fetched once by `tools/freebsd_sysroot.c` (*Cross-compiling for FreeBSD*); on FreeBSD itself, its own base system and `llvm-objcopy` from `devel/llvm` |

```sh
./build.sh                        # every tree, release, and the v2 clang
./build.sh all                    # those and every checker tree
./build.sh linux                  # each tree of that group, release
./build.sh linux-x86_64-v2        # that tree, release: x86-64's baseline
./build.sh linux-x86_64-v3        # x86-64-v3, AVX2; -v4 is AVX-512
./build.sh linux-x86_64-v2 asan   # that tree, that checker
./build.sh linux-x86_64-v2 clang  # that tree, built by clang
./build.sh win64-gcc-ucrt         # Windows, cross, on the UCRT, by gcc
./build.sh win64-clang-ucrt       # the same, by llvm-mingw's clang
./build.sh win64-msvc             # the MSVC tree: cl.exe, or clang-cl here
./build.sh macos                  # macOS, both processors, joined by lipo
./build.sh freebsd                # FreeBSD, natively or cross
./build.sh linux-arm64            # the Linux tree for 64-bit ARM, cross
./build.sh linux-x86_64-v2 release -DFNL_NATIVE_ARCH=ON  # this CPU only
R=build/linux/linux-x86_64-v2/release
$R/fenestal-testbed                  # the platform it finds
FNL_BACKEND=x11 FNL_RENDERER=vulkan $R/fenestal-testbed
```

Every tree lands under `build/<group>/<tree>/<variant>`, the group being the
tree's name up to its first dash. The trees are `linux-x86_64-v2`, with
Wayland, X11 and KMS and Vulkan in it, `linux-x86_64-v3` and
`linux-x86_64-v4`, the same at the next two levels of the instruction set,
`linux-arm64`, the same tree for 64-bit ARM, `win64-gcc-ucrt`,
`win64-clang-ucrt` and `win64-msvc`, with Direct3D 12 and Vulkan, one for
each compiler and named by the C runtime each links, `freebsd-x86_64`, with
the same three backends and renderer as Linux, and `macos-universal`, with
Metal and Vulkan on MoltenVK, joined from the slices `macos-x86_64` and
`macos-arm64`, which are trees of their own. The group's name on the
command line -- `linux`, `win64`, `macos` or `freebsd` -- builds each of its
trees the host can, with one line for each it cannot and each that does not
take the variant asked for; the old names `win64-gcc` and `win64-clang`, and
the targets the groups replaced, are refused with the new ones. Variants are
`release`, `clang`, `asan`, `tsan`, `analyzer` and `gc`. `linux-x86_64-v2`
takes all six, the two levels above it release alone -- their checkers would
find what the baseline's find -- `linux-arm64` four (release, asan, tsan and gc)
where its cross compiler is, `win64-gcc-ucrt` three (release, analyzer and gc:
mingw-w64's gcc ships no sanitizer runtime, and its analyser runs without
the file descriptor checks, whose model is POSIX's `socket()` and not
Winsock's `SOCKET`, `INVALID_SOCKET` and `closesocket()`; Arch's
`mingw-w64-gcc` is one, gcc 16.2 on the UCRT), `win64-clang-ucrt` four (release,
asan, analyzer and gc: llvm-mingw brings its own sysroot and ships
AddressSanitizer's and UBSan's runtimes as DLLs, and no ThreadSanitizer,
which LLVM has not for Windows; its analyser is the Clang Static Analyzer,
which `tools/analyze-cc.sh` runs over each file before the compile, as the
compiler launcher, in a Debug tree so that the analyser holds the code to
every `FNL_ASSERT`, without the `unix.Stream` checker, whose findings were
the tree's reading loop -- `fread()` until it returns 0 -- and with its
findings errors),
`win64-msvc` two (release and gc), `freebsd-x86_64` four natively (release,
asan, tsan and gc: its release already uses clang) and two cross-compiled
(release and gc: the sysroot has no sanitizer runtime), and the macOS trees
two (release and gc), `macos-universal` building both slices and joining
them. The `clang` tree is the
release build compiled by `clang-21` (or `FNL_CLANG`), with
`-Wthread-safety` and `-Werror`: the tree is warning-clean under both
compilers, and that tree is the check for clang's half, as every
`win64-clang-ucrt` tree is for llvm-mingw's. Every tree gcc builds -- the
Linux trees and `win64-gcc-ucrt`'s -- has `-Werror` too (`build.sh`), as
`win64-clang-ucrt`'s do, which makes gcc's half one: a warning only printed is a
rule nobody sees broken.
`FNL_WERROR` stays off by default, since a consumer's newer compiler must
not fail on a warning nobody here has seen.

The target and the optional variant are positional and come first; anything
after them is forwarded to the configure step, so a flag on the command line
beats one the script chose; a group's go to each of its trees. A bare
`./build.sh` sweeps every tree this host can build -- on Linux the three
x86-64 levels and every cross tree, the ARM one, the three Windows ones, the
macOS one and `freebsd-x86_64`; `freebsd-x86_64` on FreeBSD; the three
Windows trees on Windows; the macOS tree on a Mac where a bake has been placed
for it -- the host's baseline first, each one's `release` tree and
`linux-x86_64-v2`'s `clang` tree: eleven builds on a Linux host with every
cross compiler, macOS's two slices counted as two. `./build.sh all` adds the
checker trees, twenty-five builds there, `release` first within each tree. The
checkers are worth their builds when they are going to be run or a release is
near, and CI draws the same line: a push builds the release trees alone. The
`clang` tree stays in the bare sweep, being a check made by building and by
nothing else. A cross tree takes the shared bake under `build/bake` -- or makes
one -- so no target waits on another's build; a target whose compiler is not
installed is skipped with one line. A sweep stops at the first failure.

**A `tsan` tree links as a `gc` tree does** -- `-ffunction-sections
-fdata-sections` and `--gc-sections` -- so `all` builds no `gc` tree for a
tree whose `tsan` tree it builds: `linux-x86_64-v2`, `linux-arm64` where the
sanitizer runtimes are, and `freebsd-x86_64` on FreeBSD. Both are Debug trees,
with `FNL_ASSERT` and the fault sites. What a `gc` tree has that this one has
not is a Debug program with no instrumentation, which memcheck needs and a round
of the `gc` variant drives, so it stays a variant asked for by name, and the
only Debug tree of the targets with no ThreadSanitizer. The link is not joined
to `asan`'s: the globals AddressSanitizer registers are referred to by the
registration, which would keep data the link is there to discard. `asan` and
`tsan` do not share a tree, gcc and clang refusing the two together.

A build that succeeds is followed, once for a sweep, by
the checks of the source -- `tools/check-layering.c`, `tools/check-tables.c`,
`tools/check-abidump.c`, `tools/check-version-map.c` and `tools/mkapidoc.c` --
and what any of them finds fails the script with the trees already built. From
clean, the thirteen gcc trees this was written on took 125 s on eight cores; the
clang trees have not been timed.

`CMAKE_BUILD_TYPE` defaults to `Release` and the compiler is pinned to gcc
before `project()`; `CC=clang` overrides, FreeBSD's default is its base
clang, and Windows is left to CMake's own default, MSVC. LTO is on for
optimised builds with two exceptions: clang's MinGW tree, whose archive
links with binutils' ld (below), and MSVC, whose `/GL` objects link only with
the same cl (*Building Windows with MSVC*); macOS's objects are bitcode in every
configuration, for the archive's sake (*Cross-compiling for macOS*).
So is hardening (`-DFNL_HARDEN=OFF` to leave it out):
`-fhardened` where gcc has it, and where it does not -- mingw's gcc,
clang -- each of its parts the compiler takes, checked by a link, and none
that would add a library to the link line. MSVC gets `/guard:cf` and the
image flags instead. The Debug checker trees are not hardened, and the
analyser tree turns it off; what it costs in frame time has not been measured
yet. `-DFNL_VERIFY_FONT=OFF` skips the in-build bake check, which is otherwise
run on every build that re-bakes; a bake it did not check is lent to no other
tree (`build.sh`'s `font_ready()`).

**The library and its programs are compiled for the oldest processor the
project runs on** (`FNL_ARCH` empty, its default) -- the testbed,
`fenestal-dev`, `fenestal-mcp` and each demo built in the tree take the
library's flags (`FNL_ARCH_FLAGS`), and a demo configured on its own is a
consumer's program and takes none: `x86-64-v2` on x86-64 -- SSE4.2 and POPCNT,
every x86-64 processor since about 2009 -- so a binary built on any machine
runs on every x86-64 machine the project is driven on, this Sandy Bridge
desktop and the laptops; and on 64-bit ARM the Raspberry Pi 4's Cortex-A72,
`-march=armv8-a+crc -mtune=cortex-a72`: ARMv8.0 with CRC32 and without the
crypto extension, which the Pi 4's BCM2711 leaves out. A Mac's ARM slice
keeps Apple's own default, the M1, which every Mac with an ARM processor
is; the Pi's level would be below all of them. A value of `FNL_ARCH` is
the `-march` of a newer baseline -- `x86-64-v3`, `armv8.2-a` with
`FNL_TUNE=cortex-a76` for a Pi 5 -- and `none` the compiler's default.
`-DFNL_NATIVE_ARCH=ON` builds for the processor doing the build instead,
whose binary may not run on an older one. `build.sh` passes `FNL_TUNE`
empty, `FNL_NATIVE_ARCH` `OFF` and `FNL_ARCH` empty for every tree but two,
so a tree once configured for another comes back to its level, and a
command-line `-D` wins. The two are `linux-x86_64-v3` and `linux-x86_64-v4`,
`FNL_ARCH=x86-64-v3` (AVX2, FMA, BMI) and `x86-64-v4` (AVX-512): the same
source for a user whose processor has them, release trees alone, each with
its archive and its packages named by the level. They are built for that
user and not for a figure: the table below found nothing a wider instruction
set buys on this desktop, which has no AVX2, and elitebook, whose processor
has both, found nothing either (below). The build's own
tools take no `-march`, so either tree builds on a machine that cannot run
its programs, and its font is the baseline's bake. clang-cl takes `-march`
and `-O3` behind `/clang:`, so the
`win64-msvc` tree built here is the others'; cl itself has no `-march` and
nothing above `/O2`, so a tree it builds is baseline x86-64 at `/O2`, and
`FNL_NATIVE_ARCH` does nothing there. The ARM baseline has not been
measured against the compiler's `armv8-a` default; native on x86-64 was the
default once, and what it bought is nothing that shows: two `pace_sweep.c`
sweeps each way on this desktop, CPU per environment averaged over the
pair, every cell at 60 fps in both:

| sizes/s | Wayland native | v2 | X11 native | v2 | win64 native | v2 |
|---|---|---|---|---|---|---|
| idle | 2.2% | 2.4% | 2.4% | 2.4% | 3.1% | 3.0% |
| 5 | 3.2% | 3.1% | 4.6% | 4.5% | 5.8% | 5.8% |
| 15 | 4.4% | 4.1% | 9.4% | 8.0% | 11.0% | 12.0% |
| 30 | 5.8% | 5.9% | 10.9% | 10.8% | 14.8% | 15.0% |
| 45 | 6.9% | 6.8% | 13.7% | 14.3% | 17.9% | 18.2% |
| 60 | 8.2% | 8.0% | 14.1% | 14.0% | 20.1% | 20.2% |
| 250 | 9.9% | 9.7% | 15.1% | 14.9% | 20.2% | 20.2% |
| border | – | – | 12.4% | 12.2% | 17.4% | 17.2% |

The largest difference, a point and a half at 15 sizes a second on X11, is
in the direction of `x86-64-v2` and is the spread between two sweeps of one
build. The frame is the GPU's and the window server's; the CPU the library
spends is in waits, not arithmetic a wider instruction set would shorten.
The hardened build is what both columns ran.

**The two levels above the baseline run, and buy nothing that shows
either.** Run 2026-12-06 at `bd9cee4`, release, on elitebook (Ryzen 5 PRO
8640HS, Zen 4, AVX2 and AVX-512; RADV on its Radeon 760M, Mesa 26.3.1;
KDE Plasma 6.8.3's Wayland session and its XWayland), each tree beside the
baseline and named each backend, by hand and not through the harness. The
levels are real: `libfenestal.so` has no VEX-encoded instruction at v2,
some 7,450 on `ymm` registers at v3 and 4,920 on `zmm` at v4, so a run
executes them. `fenestal-dev lifecycle` held its 14 checks in every tree
and backend, `fenestal-dev open` ended cleanly, and the testbed ran 8 s
with every frame presented and none lost:

| | open, warm median | open, cold | testbed frames in 8 s | frame CPU |
|---|---|---|---|---|
| v2 Wayland | 24.6 ms | 34.6 ms | 2708 | 0.12 ms |
| v3 Wayland | 23.9 ms | 32.0 ms | 2710 | 0.11 ms |
| v4 Wayland | 23.5 ms | 31.6 ms | 2707 | 0.12 ms |
| v2 X11 | 22.2 ms | 33.1 ms | 2707 | 0.13 ms |
| v3 X11 | 22.4 ms | 30.5 ms | 2706 | 0.13 ms |
| v4 X11 | 22.1 ms | 30.6 ms | 2707 | 0.10 ms |

A frame's CPU is a tenth of a millisecond at every level, and the warm
open and the frame count are within a few percent either way. The cold open
was some 3 ms shorter at both levels on both backends, from one run each,
and the baseline went first in each pair: a first open is mostly the
driver's caches and the file system's, warmer for whatever runs second, so
one run does not tell that from the level. What a sweep of rates would show
is `TODO.md`'s.

**A checker tree borrows its own target's release bake when it can.**
`tools/mkfont`'s output is the same bytes in every native tree, so `build.sh`
hands a `clang`, `asan`, `tsan` or `gc` tree the release tree's `generated/`
through `FNL_FONT_DIR` -- or, where that one cannot be lent, the shared bake
under `build/bake` -- when all four baked files are there, `verifyfont` as it
stands has passed on them, and nothing the bake reads (`tools/mkfont.c`,
`tools/font_charset.h`, `tools/font_codec.h`, `tools/font_raster.h`, the fonts)
is newer than they are. A stale lender would hand over an old atlas under new
sources, so the answer then is no and the tree bakes its own, which is also what
keeps one checker tree asked for on a clean checkout building unaided. The
`analyzer` tree always bakes: it is where `-fanalyzer` reads `mkfont.c` and
`verifyfont.c`. `verifyfont` runs only where the bake ran; a borrowed bake was
checked by the tree that lent it. `FNL_FONT_DIR` lends the font and nothing
else, so `verifykeymap` still builds and runs in every native tree whose
backends apply a keymap of the library's, Linux's and FreeBSD's.

**The bake is a target of its own.** `./build.sh bake` configures a host
tree under `build/bake` and builds `fenestal_bake`, whose outputs are the
four baked files, mkfont's assembler stub (`font_atlas.S`) and `verifyfont`'s
stamp and nothing else: a cross target then waits on no other target's build for
its font, which is what CI's per-target jobs rely on, and a cross build asked
for on a clean checkout makes one rather than refusing.

Two smaller things the configure does. The LTO probe is a try-compile and
`build.sh` configures on every invocation, so its answer is cached, keyed on
the compiler and its version. And the binaries are built with
`-fmacro-prefix-map`, so `__FILE__` — which reaches the library through its
error reporting — does not carry the directory the tree was built in; debug
information keeps its real paths.

**`libfenestal.a` is one object whose only globals are the API.** The
library's objects are partially linked (`-r`) into one, and every symbol that
is not an `FNL_API` name -- read out of the headers, the same list the DLL
exports -- is made local (`objcopy --keep-global-symbols`). A program
linking `fenestal::static` therefore meets `fnl_*` and nothing else: before,
it also met some 160 internal names (`app_event`, `create_swapchain`,
`text_width`, ...), any of which a program of its own could collide with or,
worse, silently interpose. `fenestal-dev` defines five of those names
itself (`tools/drive/lifecycle.c`), so linking it at all is the check.

With gcc the partial link *is* the LTO link (`-flinker-output=nolto-rel`): the
archive carries code optimised across the library's files, as the shared
object does, and no IR. So the objects need not be fat, and the
archive is linkable by any toolchain; what a consumer gives up is optimisation
across the boundary between its code and ours, which the shared object never
offered either. Another compiler's tree (clang on Linux and FreeBSD) keeps fat
objects and links their machine code; macOS's is made from bitcode
(*Cross-compiling for macOS*).

mingw adds one constraint: its default code model reaches extern data through
`.refptr` slots in COMDAT sections, one per name program-wide, and a slot made
local is still discarded in favour of the program's copy -- the library's
stack canary then read garbage and `__stack_chk_fail` recursed until the
stack ran out. The library's objects are built `-mcmodel=small` on Windows,
which addresses data directly and has no slots.

llvm-mingw adds another: it links with lld, whose MinGW driver has no
relocatable link, and its `llvm-objcopy` takes no `--keep-global-symbols` for
COFF. The archive's one object is therefore made by binutils' PE `ld -r` and
`objcopy` (`FNL_MINGW_LD`, `FNL_MINGW_OBJCOPY`, or the prefixed ones on `PATH`,
which `build.sh` finds); neither knows the CRT, so the msvcrt-flavoured pair a
Linux host has will do. That link cannot run LLVM's LTO, and clang's MinGW
target takes no `-ffat-lto-objects`, so this tree has no LTO.

The public headers compile as **C11 and as C++11 through C++20**, under
`-pedantic-errors -Wall -Wextra -Werror`, which is what the `extern "C"` block
in each of them is for; MSVC's tree checks them at `/W3`, and from C++14, the
oldest it has. C99 does not have the anonymous union `FnlEvent` is
built on and is not supported.

Clean means `rm -rf build`. `build/` is one gitignore entry for every tree, and
`build.sh` has no clean mode: deleting a tree is something to type deliberately.

### Cross-compiling for Windows

```sh
./build.sh win64-gcc-ucrt         # a fresh bake is made where there is none
```

The compiler is a mingw-w64 configured for the **Universal CRT** -- MSYS2's
UCRT64 or llvm-mingw's UCRT release, named by `FNL_MINGW_PREFIX` or found
by `build.sh` (on `PATH`, in `/opt/llvm-mingw` or `~/.local/opt/llvm-mingw`) or
by the toolchain file's probe of `PATH` -- and not Ubuntu's, which targets
msvcrt and is refused. It is the UCRT's `%zu` and `_UCRT` the tree is built
against: `ucrtbase.dll` is a Windows 10 component, msvcrt.dll a compatibility
one. The built image's import tables are checked for it (tools/check-crt.cmake),
so a compiler that slipped through fails the link.

`tools/mkfont` links FreeType and runs *during* the build, so a cross build
would compile it for Windows and then fail to run it. The cross tree takes a
host bake instead -- `build/bake/generated`, made by `./build.sh bake` or on
demand, or a Linux release tree's -- which `build.sh` wires up through
`FNL_GENERATED_DIR`, without which a cross configure is refused. A bake older
than what it is baked from fails the test a checker tree's lender passes
(`font_ready()`), and is answered by a new one rather than taken. Shaders need
no such help: SPIR-V is architecture-independent and `glslangValidator` on
`PATH` is the host's.

Two things are made rather than found. There is no Vulkan import library in a
Linux mingw sysroot, so one is synthesised with `dlltool` from a `.def`
generated out of the sources — a call added tomorrow is in tomorrow's `.def`
— for a caller that links the loader; nothing in this tree does.
And the Vulkan headers are symlinked into a staging directory rather than added
with `-I/usr/include`, which would put glibc's headers ahead of mingw's and
break the first `#include <stdint.h>`.

The result is `libfenestal.dll`, `libfenestal.a` and the programs, importing
Windows' own DLLs alone -- `KERNEL32`, `USER32`, `GDI32`, `WS2_32` (the MCP
port's socket), `d3d12`, `dxgi` and the UCRT's `api-ms-win-crt-*` contracts --
and not `msvcrt.dll`; `vulkan-1.dll` is opened at run time, by the library for
itself and for the examples' scenes (*One build per operating system*).

The DLL's exports are a list, `generated/fenestal.def`, read out of the public
headers at configure time: every prototype marked `FNL_API`. The attribute
would say the same and is not used, because on Windows an export is a
directive compiled into the object and the objects are the archive's as well —
a program linking `fenestal::static` would export the whole API from its own
image, and the linker could then drop none of it.

The DLL is therefore linked from the archive's one object, not from the
library's objects. Those are slim LTO bitcode in gcc's optimised tree, and
gcc's LTO plugin does not count a `.def` entry as a reference: it dropped
every API function, and the DLL's 101 exports all pointed at address 0,
outside the image, with no error and a `.text` of 47 KB against the
debug DLL's 750. The partial link is machine code, optimised across the
library as the shared object is elsewhere, with the API its only globals.

`fenestal-testbed.exe` is linked for the **Windows subsystem**
(`WIN32_EXECUTABLE`, which on mingw is `-mwindows`), so Windows opens no
console beside the window.
It costs no entry point — mingw's `crt2.o` defines `mainCRTStartup` and
`WinMainCRTStartup` beside each other and both reach `main`. It does cost the
standard streams, which a GUI-subsystem process starts without;
`use_parent_console()` in `testbed/main.c` takes the launcher's
console, but only after checking `GetStdHandle(STD_OUTPUT_HANDLE)` is empty, so
a shell or a harness that redirects keeps its file. The subsystem is set on the
**testbed**, not on the library: a console tool that links `fenestal` is an
ordinary thing to want.

### Building Windows with MSVC

`./build.sh win64-msvc` is the same tree built by Microsoft's own
compiler: natively by cl.exe from a Windows shell with the Visual Studio
environment set and Ninja on `PATH`; and, since the CRT and the SDK are
fetchable, on Linux by clang-cl. CMake is driven with
`-DCMAKE_C_COMPILER=cl` there and with clang-cl here
(*Cross-compiling the MSVC tree*). CI built the native one on every push
(`windows-latest`) until 2026-11-27, and has built the cross one since, as
this machine does; a native cl.exe is exercised nowhere now. Its first
compile there passed on 2026-11-25, library and programs:
`/experimental:c11atomics` took the testbed's and `fenestal-dev`'s atomics,
the DLL's exports are the `/DEF:` list, and the archive and import library
came out named apart. LTO is off there: the archive is the objects
themselves, which another cl must link, and `/GL` objects link only with
the same one, so the DLL gives up LTCG with them. The ABI dump and the export
list are compared with the baselines of the tree's renderer set, `d3d12-vulkan`.

Five things differ from every other compiler's tree:

- **No assembler.** cl.exe has none for the `.incbin` stubs, so the font
  and licence blobs are generated as C arrays by `tools/bin2c.c`, run at
  build time so a borrowed bake's re-bake is still what rebuilds here.
- **No relocatable link.** `link.exe` has no `/r` and there is no objcopy,
  so `fenestal::static` is the objects themselves: its internal symbols
  stay global, and a consumer defining one of the same names could meet a
  duplicate. The DLL's surface is still the API alone, through the same
  `.def` list. It is the one property the MSVC tree does not have.
- **GNU extensions.** `__typeof__` in the Vulkan loader is replaced by the
  `PFN_vk*` typedefs. The atomics of the testbed, `fenestal-dev` and two
  examples are `/experimental:c11atomics`, the switch MSVC takes them behind.
- **Names.** MSVC's static archive and a DLL's import library would both be
  `fenestal.lib`; the archive is `libfenestal-static.lib`, the import
  library `fenestal.lib`, and the DLL `libfenestal.dll`.
- **The runtime.** Visual C++'s own is linked statically and the Universal CRT
  by its DLLs, the split Microsoft calls the hybrid CRT (`/MT`, with `ucrt.lib`
  named in `libucrt.lib`'s place; the debug pair in a native Debug tree):
  `VCRUNTIME140.dll` is the redistributable's and no part of Windows, the UCRT
  is. `tools/check-crt.cmake` fails the build of a DLL or a testbed that
  imports it. The library's objects are compiled with `/Zl`, naming no runtime,
  so the archive links into a `/MD` program as into a `/MT` one, with that
  program's; a program linked below this project keeps its project's runtime,
  and the host tools keep the DLL one, which a packaged FreeType is built
  against.

**The oldest cl that takes the tree is 19.38**, Visual Studio 2022 17.8, and
the testbed's `_Atomic(T *)` sets it: the shapes of C the tree uses, given to
the cls from 19.26 to 19.51 on Compiler Explorer (2026-12-01), came out so.
`/std:c11` and what the library itself needs begin at 19.28 (16.8), which
Microsoft's documentation says too, with a Windows SDK of 10.0.20348 or later;
19.27 takes the switch and refuses `_Static_assert`. `<stdatomic.h>` in C is an
`#error` to 19.34 and works from 19.35 (17.5) behind its switch, floating-point
and flag atomics included; an atomic pointer is refused by 19.35 (`C7706`) and
is refused and then an internal compiler error in 19.36 and 19.37, and compiles
from 19.38. Below another project, which builds neither the testbed,
`fenestal-dev` nor the examples, 19.28 is the floor, and cl says it ignores the
atomics' switch. `_Thread_local` is not in use: 19.35 does not have it and 19.51
does.

The testbed's entry is `main`, and the linker's GUI subsystem asks for
`WinMain`; `/ENTRY:mainCRTStartup` is the one line mingw's `crt2.o` answers
for free.

### Cross-compiling the MSVC tree

```sh
./build.sh linux-x86_64-v2          # the host tree, which has the fetch tool
build/linux/linux-x86_64-v2/release/msvc_sdk --fetch  # once: CRT, Windows SDK
./build.sh win64-msvc               # the MSVC tree, built by clang-cl
```

The MSVC tree is what MSVC's runtime, headers and linker flags make it --
/x64, the Universal CRT, `/guard:cf`, `/OPT:REF` in a gc tree, the `.def`
exports -- and none of that needs cl.exe to produce it. clang-cl is the same
compiler as the clang trees' in Microsoft's front end, and `lld-link`,
`llvm-lib`, `llvm-rc` and `llvm-mt` answer for link.exe, lib.exe, rc.exe
and mt.exe; what is Microsoft's alone is the CRT and the Windows SDK, which
are not redistributable in any other form than their own installer's.
`tools/msvc_sdk.c` reads Microsoft's manifest through xwin -- pinned by its
archive's SHA-256, as `tools/dxc.c` pins dxc -- and splats the two under
`~/.local/state/fenestal/msvc-sdk/splat`, in xwin's layout: `crt/` and `sdk/`,
each with its `include/` and its x64 libraries under `lib/`. The
debug CRT is not redistributable and so is not in it: this tree links the
release runtime in every configuration (`CMAKE_MSVC_RUNTIME_LIBRARY` in
`cmake/windows-msvc-x86_64.cmake`), which is also what a gc tree's
`/OPT:REF` then reads. That is the one thing a Debug tree here does not
have; the checkers are the Linux and macOS trees' anyway.

Four things differ from the native cl tree:

- **The paths.** cl.exe is installed with the SDK, and finds it; clang-cl
  is told, by `INCLUDE` and `LIB`, which is what it and lld-link read as cl
  and link do. The toolchain file sets both -- the configure's own compiler
  test reads them -- and CMakeLists.txt hands the same directories to
  `fenestal_usage`, so a build run after a configure by hand has them too;
  a `-DCMAKE_C_FLAGS`, which the gc tree passes, replaces a flag but not
  this.
- **The blobs.** `tools/bin2c.c` runs on the machine that compiles it, and
  here that would be a PE the host cannot execute. The font and licence
  stubs are `#embed`ded instead, as the Mac's are, which clang-cl takes;
  bin2c is not built in this tree at all.
- **The debug CRT.** None in the splat, so the release runtime in every
  configuration, static as the native tree's is (above).
- **`/experimental:c11atomics`.** cl needs it for the testbed's and
  `fenestal-dev`'s C11 atomics; clang's front end has them already and does
  not know the switch, so the flag is cl's alone.

It is the same tree down to the archive: no relocatable link and no
objcopy, so `fenestal::static` is the objects themselves with its internals
global, which is the MSVC relaxation a native cl tree already takes
(*Building Windows with MSVC*). Measured here: 141 exports, every one `fnl_*`,
in both variants.

### Cross-compiling for macOS

```sh
./build.sh linux-x86_64-v2          # the host tree, which has the fetch tool
build/linux/linux-x86_64-v2/release/macos_sdk --fetch  # once: from a Mac
./build.sh macos                    # both processors, joined: Metal, Vulkan
```

The macOS tree is built here, as the Windows one is, and the Mac only
runs what it makes. The compiler is `clang-21`, the version the `clang`
trees use, and the linker LLVM's Mach-O one, `ld64.lld`
(`cmake/macos-x86_64.cmake`); nothing of Apple's toolchain is used but its
SDK -- the headers and the `.tbd` text stubs of the system's libraries and
frameworks, no code -- which only a Mac's Command Line Tools install, so
`tools/macos_sdk.c` copies one, pinned by its version, from the machine the
programs run on and keeps it under `~/.local/state/fenestal`. Building on
the Mac instead was the alternative: it would put a sweep at the mercy of
which system schenker happens to be booted into, and leave `glslangValidator`,
`spirv-cross` and the font's FreeType to be installed there as well. The font
is baked on the host and taken as the Windows trees take it, for their
reason.

The target is macOS 13 on x86-64: the oldest Apple still ships an SDK that
reaches, and the last whose own drivers drive schenker's HD 630, the one Mac
GPU here. The arm64 slice is the same tree for Apple's own processors
(`cmake/macos-arm64.cmake`, which sets `FNL_MACOS_ARCH` and includes the
x86-64 file): a Mac sold since 2020 has one, and runs an x86-64 program
only through Rosetta 2, which Apple is retiring. It is built and never run
here, with no such Mac at hand. One slice is one architecture, because the
archive is made from one module of bitcode, so `macos-universal` builds
both -- the trees `macos-x86_64` and `macos-arm64`, each of which a command
can also name alone -- and joins every library and program with `lipo` into
`build/macos/macos-universal/<variant>` (`tools/macos_universal.c`): the
archive's one object is joined and the archive remade where lipo cannot
fatten an archive directly, and MoltenVK, already universal, is copied.
`macos-universal` is the tree the harness drives on the one Intel Mac here,
whose x86-64 slice it runs. Its release tree holds each program as an app
bundle too, one with a Vulkan scene carrying MoltenVK in its
`Contents/Frameworks`, where the library also looks for it (*macOS app
bundles*). The two directories
that speak to AppKit and Metal, `src/backend/cocoa/` and `src/renderer/metal/`,
are **Objective-C** under ARC: neither has a C interface, and the alternative --
every call cast through `objc_msgSend` from C -- gives up the compiler's check
on every one of them. So are, outside the library, the Metal scenes and the
Mac's agent (`tools/drive/mac_agent.m`). What crosses into C state is held as an
owned `void *` (`cocoa_state.h`), because the Vulkan bridge reading it is C.

Three things differ from the Windows cross build:

- **The archive.** `ld64.lld` makes no relocatable object and there is no
  `objcopy` for Mach-O symbols, so the partial link that makes the archive's
  one object (*Building*) has no Mach-O spelling. The library's objects are
  built as LLVM bitcode instead (`-flto=full`), merged with `llvm-link`,
  every symbol but the API made internal by `opt`'s internalize pass, and
  compiled to the one object. Measured on a two-file probe before the tree
  was built this way: the API stayed global, an internal function of the
  same name as one in the program went local, and the program's own was the
  one called. The Objective-C classes go internal with the rest; the runtime
  finds them by their sections, not by symbol.
- **The blobs.** The font and the licence are `#embed`ded into C
  (`font_borrowed.c`, `font_licence.c`) rather than `.incbin`'d by assembler:
  an assembler object is not bitcode, and its symbols would be globals the
  internalize pass cannot reach. `#embed` is C23's, which clang takes in C11
  as an extension; the stub silences the extension warning for itself only.
- **Vulkan.** A Mac has none of its own. The library opens MoltenVK from
  beside the program (`@executable_path`), where `build.sh` puts the pinned
  release (`tools/moltenvk.c`), and hands its `vkGetInstanceProcAddr` to
  the examples' Vulkan scenes (`FnlVulkanGpu`); a caller that links it
  instead has a `.tbd` of `libMoltenVK.dylib` synthesised from the sources'
  `vk*` names as the Windows import library is, found at `@rpath`, the
  program's directory or a bundle's `Frameworks`. There is no loader between in
  a tree: Khronos builds none for a Mac and Homebrew no longer does for an Intel
  one. A checker round has one, built here (below). The Vulkan renderer
  enables `VK_KHR_portability_enumeration` wherever the loader offers it and
  `VK_KHR_portability_subset` wherever the device does, as the specification
  asks of a driver that implements Vulkan on another API; neither names a
  platform, and no Linux or Windows driver offers either. What the subset
  takes away is then not the renderer's to use: the cover drawn through a
  GPU move is blended by the blend constant's colour, the weight in all
  four channels, and not by its alpha, since MoltenVK's subset has no
  constant-alpha factors -- which the validation layer reported at the
  cover pipeline's creation on the Mac's gc round (2026-12-02), and which
  no driver elsewhere would show.

The macOS target takes `release` and `gc` (`refused()` in `build.sh`):
the sanitizers' Darwin runtimes are not part of the Linux toolchain, and
gcc's analyser does not target Darwin. `gc` is the Debug tree there, for
`FNL_ASSERT` and the fault sites, and strips by ld64's `-dead_strip`,
which `ld64.lld` takes where a GNU linker takes `--gc-sections`; Mach-O
keeps each function apart already, so it has no `-ffunction-sections`.
Its link flags name `-fuse-ld=lld` again, since a `-D` of them takes the
place of the toolchain file's `_INIT` flags, which are what choose lld
(2026-10-31, built warning-clean).

A checker round there has Khronos' loader and validation layer in front
of MoltenVK. Nobody ships them for an Intel Mac, so
`tools/vulkan_macos.c --build` builds both here, by the macos tree's
toolchain, from one Vulkan SDK release's sources pinned by their SHA-256
(1.4.363.0), into the state directory, where they survive `rm -rf
build`; the layer cross-builds whole (2026-11-01).
The library opens `libvulkan.1.dylib` beside the program before MoltenVK
(`vk_load.c`), and a tree ships none, so a release program is MoltenVK
opened directly; a checker round copies the loader, the layer and
MoltenVK's manifest beside the program (`stage_other()` in `bare.c`), names the
manifest and the layer's directory to the loader (`VK_DRIVER_FILES`,
`VK_ADD_LAYER_PATH`), and proves the layer in the library's instance by the MCP
port's `state` (`validation`). A release round takes away what an earlier one
left there. Metal's own API validation is on beside the layer, which every
renderer's frames there go through -- MoltenVK's are Metal's commands: the round
sends `MTL_DEBUG_LAYER=1` with `MTL_DEBUG_LAYER_ERROR_MODE=nslog`, an error said
on stderr where its default stops the program with an assertion. With no loader
built a checker round has neither: it sends `FNL_VK_VALIDATION=0` alone, since
MoltenVK refuses the layer, and its check that the layer is in the program
fails. Measured with the loader (schenker, 2026-11-01): `macos-vulkan-native` on
the `gc` tree, the layer loaded, 90 checks and none failed, the log clean; Metal
on the same tree, 90, none failed; and the release round after, 90, MoltenVK
opened directly and the loader's files gone from beside it. Before the loader
(the same day): Metal and Vulkan rounds of the `gc` tree, 90 checks each and
none failed, no assertion and no validation error; and eight forced losses
under Metal (`device-lost%40`), eight rebuilt with none. Metal's
teardown skips its queue wait on a declared loss as Direct3D 12's did,
and needs no change: under ARC a command buffer holds what it names
until it completes, so nothing is freed under the queue.

Clang's Darwin runtime is missing for the same reason, and with it the
function `@available` compiles to (`__isPlatformVersionAtLeast`), which
the first link was refused for. What macOS added after 13 is asked of the
class or the object instead (`respondsToSelector:`), with the
unguarded-availability warning off for the lines the question guards
(`FNL_NEWER_API_BEGIN` in `cocoa.m`). The hardening probe fails on an
argument clang takes and ignores for the target, which
`-fstack-clash-protection` is on Darwin and was on every file until it did.

The public headers are compiled there as C11, as C++11 to C++20 by clang++,
and as Objective-C under ARC. The macOS tree was the first to check them
with clang++, and found `FnlEvent`'s union refused under `-pedantic-errors`:
its event structs were types declared inside an anonymous union, which C++
forbids and g++ takes as an extension, so the native trees' check, by g++,
had never seen it. They are named types now (`FnlKeyEvent` and the rest),
the layout as it was, and the `clang` trees check the headers with clang++
as well.

The first build of both trees, on its first day, came out warning-free:
`libfenestal.a` exported the API's 79 functions of that day and nothing of the
library's own, beside the protocol records of AppKit's own protocols, which
every Objective-C program carries the same copy of; the testbed linked
AppKit, QuartzCore and Metal (or MoltenVK) and libSystem.

### Cross-compiling for FreeBSD

```sh
./build.sh linux-x86_64-v2          # the host tree: the fetch tool
build/linux/linux-x86_64-v2/release/freebsd_sysroot --fetch  # base and ports
./build.sh freebsd                  # Wayland, X11 and KMS, Vulkan
```

The FreeBSD tree is built here as the macOS one is, and FreeBSD only runs
what it makes. The compiler is `clang-21` told the target by its triple
(`cmake/freebsd-x86_64.cmake`), the linker `ld.lld`, and the archive's
objcopy LLVM's, as the native tree's is: base's elftoolchain one takes no
`--keep-global-symbols`. What neither a Linux machine nor a distribution
has is the base system the tree links against and the ports whose headers
and `.pc` files it reads, so `tools/freebsd_sysroot.c` fetches both once
from the release's own distribution servers -- `base.txz` for 15.1, and the
packages `wayland`, `libxcb`, `libdrm`, `vulkan-headers` and `pipewire` with
every dependency -- pinned by SHA-256 all the way down, the repository's index
included, and kept under `~/.local/state/fenestal/freebsd-sysroot`, which
survives `rm -rf build`. Of `base.txz` only what a compile and a link read is
unpacked: the headers, the libraries, the compiler's own and the C++ standard
library, and not `/usr/bin`, the kernel or the man pages, which are four fifths
of the download. `pipewire` is not the library's: a consumer cross-built on the
sysroot reads its headers for its sound (hourglass, which opens libpipewire
with `dlopen`), and a tree built without them has none there. Each package has
a marker file the fetch checks for, so a root fetched before a package was
added is fetched again.

The variant set is the point of the split: on FreeBSD itself the tree takes
release, asan, tsan and gc, and has the runtimes those need; cross-compiled
it takes release and gc, and a checker tree there would be linked against a
sysroot with no sanitizer runtime in it. `./build.sh freebsd-x86_64 asan` from
Linux says so rather than failing at a link. So `gc` is the Debug tree there,
with `FNL_ASSERT` and the fault sites, and the checkers stay where they run.

Three things differ from the native FreeBSD build:

- **`pkg-config`.** The ports' `.pc` files are the target's, and the prefix
  they name is the sysroot's: the toolchain sets `PKG_CONFIG_SYSROOT_DIR`
  and a `PKG_CONFIG_LIBDIR` of the four directories they live in (the
  architecture-independent `share/pkgconfig` among them) so that neither
  this machine's Wayland nor glibc's headers can be offered to a FreeBSD
  binary.
- **`wayland.xml`.** It is read from the ports' wayland with the header the
  same package installs, and its `pkgdatadir` is the target's, so the build
  resolves that one path against the sysroot.
- **Vulkan.** The headers are this machine's, staged as every cross tree's
  are, and the loader a caller may link is the stub the ARM tree makes
  (*Cross-compiling for ARM Linux*).

Nothing built here runs here: a tree is copied to a FreeBSD machine
(`tools/drive/bare.c` drives one) rather than launched, `verifykeymap` and the
fuzz harnesses are built and run by none of the build, as the ARM tree's are,
and `CMAKE_SKIP_BUILD_RPATH` keeps this machine's directories out of every
program's `RUNPATH`.

### Cross-compiling for ARM Linux

```sh
./build.sh linux-arm64            # the Linux tree for the Raspberry Pi 4
```

The Pi's tree is the Linux tree for another processor, built here by
Ubuntu's `aarch64-linux-gnu-gcc` (`cmake/linux-aarch64.cmake`), and the Pi
only runs it. Building on the Pi was the alternative: a compiler, CMake,
glslang and spirv-cross installed on a test machine, and every build
waiting on its four cores. gcc and not clang, as the native tree is,
so the warnings the tree is clean under are the same compiler's. The
cross gcc brings its own glibc, 2.43 as the Pi's Arch is, and a program
built against it asks for no newer symbol than 2.34; a glibc newer here
than there would be the first thing to check if the Pi refuses one.

Nothing of ARM is installed beside that. What the library opens at run
time -- Wayland's, xcb's and Vulkan's runtimes -- it wants at the
build for the headers alone, and those do not depend on the processor:
this gcc searches `/usr/include` after its own glibc's, so the host's are
found as they are, and the toolchain file lets `find_path` look there
too; a cross gcc that does not search it, Arch's, is told to, after its own
(`-idirafter`, `CMakeLists.txt`). Nothing in the tree links a loader -- the
examples' Vulkan scenes ask the one the library opened -- but a caller may, so
one is synthesised from the sources' `vk*` names as for Windows and macOS: a
shared object of empty functions with the soname `libvulkan.so.1`, which the
Pi's own loader answers. The build RPATH is off in the toolchain file, or every
program would name the stub's directory in this tree.

The font is taken as the other cross trees take it, and for the same
reason mkfont and the ABI's layout dump run in the native tree alone.
`verifykeymap` and the fuzz harnesses are built for ARM and run by none
of the build: `tools/probe/bare_checks.c` sends them to the Pi with the
corpus and runs the commands the tree wrote to `generated/checks.txt`,
the build's own arguments and counts. They are worth running there for
what differs: plain `char` is unsigned on 64-bit ARM, and the layout's
parser reads text a byte at a time. The first runs, release and `asan`
(UBSan with it, read strictly -- a `runtime error:` fails the check, where
the build's runs exit 0 past one): all five clean, and `fuzz_keymap` and
`fuzz_rules` again at thirty times the build's damaged copies, 90,000
each, clean. The tree takes `release`, `asan`, `tsan` and `gc`: not `clang`,
which would want an ARM sysroot, nor `analyzer`, whose findings are the source's
and the native tree's already. The sweep builds it where the cross compiler is
installed and says it skipped it where not. The cross gcc's sanitizer runtimes
are packages of their own, so a host with the compiler alone skips the two
checker trees with a line and `all` still builds the release and `gc`; a tree
asked for by name says which packages it wants.

A pointer goes into the ioctl structs' `__u64` fields as a `uint64_t`
(`kms_ptr()`, `kms_atomic.h`), never as a `uintptr_t`. The kernel's
address is 64-bit whatever the machine's word is. gcc named a narrowing to
32 bits at every one of the 31 sites while a host's headers stood ahead of
the target's here (`-idirafter`, above): the x86 `<stdint.h>` gives another
processor a `uintptr_t` of 32 bits, where the target's own is 64. `void *`
rather than `const void *` because clang follows the qualifier through the call
and reports an uninitialised local whose address a one-mode probe passes; the
array a caller holds as `const` is cast at that call, the one place the
qualifier ends.

What the Pi owes is TODO.md's.

**With no monitor.** With no cable both HDMI ports read disconnected and
the KMS backend has nothing to open; `video=HDMI-A-1:1920x1080@60D` on the
Pi's kernel line forces the first on, and it then reads connected with
1920x1080, 1024x768 and 800x600. Measured by hand on the first build, all
three programs on KMS and Vulkan, on V3D 4.2 (Mesa 26.2.5): the backend
opened HDMI-A-1 on `card1` (vc4; `card0` is v3d, which drives no output)
at 59.993 Hz, and `fenestal-pace --draw` (now `fenestal-dev pace`) presented
every frame at 16.67 ms, 60 fps, for its eight seconds -- vc4 flips and paces
with no sink. `kms_grab.c` read the testbed's frame back whole (linear,
modifier 0) once it passed over v3d's node, which refuses GETRESOURCES.
The testbed's starburst costs V3D 20.25 ms of GPU time at that size, so
an animated testbed there will not hold 60 at 1080p; `fenestal-pace`'s
frame lines put its `draw` at about 6 ms. Their `period 0.00` and `miss
0/0` are the instrument's absence, not a measurement: it runs only where
frames are invited, as on X11 and Win32 it reads the same.

**Driven.** The Pi is a bare machine (`round --setup pi4`), and
the harness sends each machine the tree its `uname -m` takes
(`tree_for()` in `bare.c`): `linux-arm64` on ARM. The first
`kms-vulkan-bare@pi4` round, release, with `--capture`: 63 checks, none
failed, 7 not applicable, in 73 s -- the German layout's dead keys, the
mode rows, the moves to llvmpipe under Vulkan and back to
V3D, and the pointer seen in the scanned-out frame after each. Without
`--capture`, 56, none failed. The event queue's median is 16 ms at rest
and 45 ms with the scene moving, the starburst's 20 ms of GPU a frame at
1080p.

**Checked.** The checker trees run on the Pi's own sanitizer runtimes,
Arch Linux ARM's `gcc-libs` (16.1.1): Ubuntu's, which come with the cross
gcc, are a gcc 16 snapshot, and its ASan crashed in its interceptors' setup
before `main` on the Pi, where the Pi's runs the same program.
`kms-vulkan-bare@pi4` passed under `asan` (63 checks with `--capture`),
`tsan` (56) and `gc` (56), none failing, the validation layer loaded
in each. What they found was Mesa's, one of each:

- **ASan**: 156 bytes at each mode change on the display path -- the
  surface made again for the new mode, and Mesa's display WSI reassigning
  its plane's format list once the last swapchain has gone (`lsan.supp`
  has the lines; `docs/mesa-wsi-display.md`, item 3, is the report).
  `tools/probe/wsidisplay.c` shows it with nothing of fenestal in it, on
  V3DV and on aspire's anv alike. The laptops' rounds never meet it, their
  panels offering one mode; this desktop's console does, RADV's 72 bytes
  at each mode row, matched by the function's name once RADV is kept
  loaded too (where an AMD GPU is).
  Seen on the Pi once V3DV was kept loaded.
- **TSan**: the display WSI's swapchain mutex and condition variable
  destroyed against its own present thread, which `tsan-lavapipe.supp`'s
  two keys already cover on a machine with lavapipe, the Pi among them.

No race in fenestal's own code on ARM's weaker memory order, in the
rounds' reach.

### Linux packages

A Linux release tree, x86-64 at each level or `linux-arm64`, holds the
testbed and each demo four times: the program, and beside it three files a
user downloads and runs -- `<program>-<arch>.AppImage`,
`<program>-<arch>.sqfs.AppBundle` (pelf's) and `<program>-<arch>.flatpak`,
with `x86_64-v2`, `x86_64-v3`, `x86_64-v4` or `aarch64` for the arch. The
level is in the name (`linuxpack --level`) because three files of one
program are otherwise one name, and a user picks by the processor; inside,
an x86-64 package is `x86_64` at every level, the architecture AppImage,
pelf and Flatpak know, so the three Flatpaks are one application id that
replace each other when installed. `build.sh` makes them after the build
(`linux_packages()`) through `tools/linuxpack.c`; `.github/stage.sh` puts them
into the Linux archives' `bin/`. Not the `-dyn` twins, which are there to load
the shared object beside them, nor `fenestal-dev`, an instrument; not a checker
tree's programs, which want their runtimes and are the harness's.

Nothing of the program's processor runs while they are made, so the ARM
tree's are made on the x86-64 host that cross-compiles it, and each
format's runtime is chosen by the program's own ELF header, not by the
target's name. Each format's usual maker was the alternative and is not
used, for that reason among others:

- **AppImage.** A runtime -- a static ELF that mounts the rest of the file
  through FUSE and runs its `AppRun` -- followed by a squashfs image, which
  the runtime finds at the end of its own section headers. appimagetool is
  an AppImage itself: it wants FUSE on the build machine and the build
  machine's processor, and does nothing the two parts do not. The runtime
  is AppImage's type2-runtime, one dated release, `20251108`.
- **pelf AppBundle.** The same arrangement with pelf's runtime, a static Go
  program carrying squashfuse, which also finds the image at the end of its
  section headers and reads the bundle's identity from an ELF section of
  MessagePack, `.pbundle_runtime_info` -- pelf's `RuntimeInfo`, its fields
  in their order and of the types the runtime asserts as it reads them
  (`readPlaceholdersAndMarkers()`), the hash the image's BLAKE3 -- and
  `AB\2` at byte 8. pelf adds the section with objcopy; the tool adds it
  itself, a few lines of ELF that are the same for either processor and
  one program fewer to ask of a host: the section's bytes and a longer
  `.shstrtab` after the old contents, then the header table, moved to stay
  the file's last bytes. pelf publishes no runtime on its own; each
  release's `pelf` binary carries its processor's in a zstd tar, which is
  cut out of the pinned binary at a pinned offset, walked by its block
  headers to the frame's end, and checked by its own SHA-256. Release 196;
  the ID is Type II of pelf's `appBundleID.md`,
  `<program>#sothis:<version>`, and the run mode pelf's default: mounted by
  FUSE, extracted where that fails or the image is large.
- **Flatpak.** flatpak's own `build-finish`, `build-export` and
  `build-bundle`, over a build directory written in `build-init`'s place:
  `build-init` wants the SDK installed for the processor, and the other
  three run nothing of the runtime's and do not need it (flatpak 1.16's
  source). The bundle names `org.freedesktop.Platform//25.08` and
  Flathub's repository, from which installing it fetches the runtime; its
  ID is `io.github.sothis.fenestal.<program>`, as the macOS bundles'; its
  permissions Wayland with X11 behind it, IPC, which X11's shared memory
  wants, and every device: KMS reads the keyboard and pointer from
  `/dev/input`, which `--device=dri` leaves out, and `--device=input`
  is refused by flatpak before 1.15.6, which CI's Ubuntu has. The
  console's layout is not inside, so KMS there takes `us` unless the run
  names one (`--env=FNL_KMS_LAYOUT=de`). The icon validator's bubblewrap
  sandbox is turned off (`--disable-sandbox`), since a CI container may
  not allow one and the icons are the brand kit's, made by `mkbrand`
  (*The programs' icons*).

The AppImage and the AppBundle are one squashfs image of one AppDir, zstd
at pelf's level, which both runtimes read. Every file, the images and the
Flatpak commit carry the program's own time (`SOURCE_DATE_EPOCH`, unless
the caller set one), so a program packs to the same bytes again -- the
AppImage and the AppBundle whole, and the Flatpak bundle but for eight
bytes: ostree stamps its static delta's superblock with the time it was
made and reads no `SOURCE_DATE_EPOCH`, so two packings differ there and
nowhere else (measured, `hello`, 2026-12-03). The
runtimes are pinned by SHA-256 and kept under `~/.local/state/fenestal`
as the other fetches are; one that fails to arrive fails the build, as
MoltenVK does the macOS tree's. What the host must have is a format's
own: `mksquashfs` for the two images, `zstd` and `b3sum` for the
AppBundle, `flatpak` for the Flatpak; a host without one packs that
format not at all and says so, as one without zlib's headers packs no
zip.

Inside each: the program; a desktop entry and the brand kit's icons
(*The programs' icons*); and `LICENSE` and `THIRD_PARTY_NOTICES.md`
under `share/doc/fenestal`, since the package is a binary copy of the
project. In the AppDir, `AppRun` is a
symlink to `usr/bin/<program>` rather than a script, so that
`/proc/self/exe` still ends in the program's name -- *Ranked by measured
frame rate* keys its file on that. Nothing else is bundled, and that is
the library's design rather than an omission: a program links the C
library and nothing more, and the Vulkan loader, `libwayland-client` and
`libxcb` are opened at run time (`src/core/dynlib.h`), so they are the
machine's -- or, in the Flatpak, the runtime's and its GL extension's --
as they must be, the GPU's driver being the machine's. The C library is
not bundled either: an AppImage or an AppBundle runs where the bare
program does, on a glibc no older than the one it was built against
(2.38 as the trees stand); a Flatpak runs on its runtime's. The AppImage
runtime's update information and signature sections are left empty:
nothing updates these in place, and none is signed.

On a machine with no FUSE (`fusermount3`) the AppImage says so and
suggests `--appimage-extract`; `--appimage-extract-and-run` unpacks it to
a temporary directory and runs it from there (`APPIMAGE_EXTRACT_AND_RUN=1`
does the same). The AppBundle tries FUSE, says it failed, and extracts by
itself. KMS needs nothing more of either than of the program: the
console's seat, the DRM node and the input group are the user's either
way.

Both runtimes leave something in `/tmp` on some paths, each its own and
none this tree's to fix. type2-runtime 20251108's
`--appimage-extract-and-run` never removes `appimage_extracted_<md5>`: its
`rm_recursive()` calls `nftw()` with a descriptor limit of 0, which musl,
the runtime's C library, answers with success and no walk; the next run
of the same file takes that copy again. pelf 196's runtime, mounted,
writes a `.pid` into its work directory under `/tmp/.pelfbundles` and
never removes it, and its detached cleanup removes only empty directories,
so the work directory stays; extracted, the copy stays the same way. A
program killed by a signal leaves the runtime no turn at all: the testbed
and the demos die on `SIGINT`, so a test that stops them that way leaves
the mount point or the copy behind, which closing the window does not.

The Flatpak's `fallback-x11` is X11 only where there is no Wayland:
flatpak takes the X11 socket away whenever the session has a Wayland one,
so `FNL_BACKEND=x11` in a Wayland session finds no display there unless
the run grants it, `flatpak run --nosocket=fallback-x11 --socket=x11`. A
program left to choose opens Wayland, as it would outside.

**Run, 2026-12-03**, both trees built by `./build.sh`, every package made:
on this desk (RADV, GNOME), `hello`'s AppImage on X11 through FUSE and on
Wayland extracted, `texture`'s AppBundle on Wayland mounted and on X11
extracted, each opening the backend named, drawing with Vulkan on the
RX 580 and exiting 0 when the window was closed through the MCP port; the
GPU ranking kept under the program's own name (`gpu-rank-hello-wayland`);
`motion`'s AppImage on X11 drawing its cube, captured; `--pbundle_desktop`
and `--pbundle_pngIcon` giving the entry and the icon. `hello`'s and
`motion`'s Flatpaks installed per user (the runtime, its GL extension and
the rest from Flathub, 30 s) and run on Wayland, `motion`'s scene asking
the runtime's loader for its entries, and `hello` on X11 under the grant
above. On pi4 (V3D 4.2, no `fusermount3`, no window server): `hello`'s
ARM AppImage refusing without FUSE as above and running extracted on KMS,
and `texture`'s ARM AppBundle falling back to extraction and running on
KMS. On schenker's CachyOS key with no window server, KMS on the eDP-1
panel: `hello`'s AppImage through FUSE and extracted, `texture`'s
AppBundle mounted and extracted, each exiting 0 when closed through the
port; `hello`'s AppImage under `FNL_GPU=nvidia`, the GTX 1050 Ti drawing
offscreen and copied onto the panel, which it will not take; `motion`'s
AppImage drawing its cube, grabbed (`kms_grab`). `hello`'s and `motion`'s
Flatpaks installed into a tmpfs (`FLATPAK_USER_DIR`, 2.9 GB with NVIDIA's
580.196.07 GL extension, which flatpak chose for the driver itself) and
run on KMS on the HD 630, and `motion`'s on the GTX 1050 Ti by the same
copy, each exiting 0; `motion`'s drawing, grabbed. Those bundles had
`--device=dri` and found no keyboard or pointer; `--device=input` and
`--device=all` at the run each found them, hence the permission above.
Repacked so (`devices=all` in the installed metadata) and run with no
grant of the run's own, `hello`'s and `motion`'s Flatpaks on KMS each
closed on an Esc pressed through a uinput keyboard (`uinput-hands`, root),
`motion`'s echo reading `EV key Escape press`, and exited 0.
On CI, the push of `a355920f`: the `linux` and `linux-arm64` jobs made
all seven Flatpaks each in GitHub's Ubuntu container, `build-export`
and `build-bundle` included, and the archives carry them. What is still
owed is `TODO.md`'s.

### FreeBSD AppBundles

A FreeBSD release tree, native or cross, holds the testbed and each demo
as `<program>-amd64.sqfs.AppBundle` beside the program, made by the same
`tools/linuxpack.c` (`freebsd_packages()` in `build.sh`) and put in the
FreeBSD archive's `bin/` by `.github/stage.sh`. An AppBundle alone:
AppImage's runtime is a Linux program and Flatpak needs Linux's
namespaces, and FreeBSD has nothing of its own in their place -- `pkg`
installs into the system, helloSystem's `.app` folders reach helloSystem
alone, and PC-BSD's PBI went with TrueOS. The tool tells a FreeBSD
program by its ELF header's `EI_OSABI` (9, which FreeBSD's toolchain
brands every executable with) and takes the AppBundle's image, desktop
entry, icons and identity as a Linux tree's, byte for byte the same
code.

**The runtime is built here.** pelf publishes runtimes for Linux alone; on
any other system its own build makes the *noEmbed* edition, which carries
no squashfuse and runs the host's `squashfuse` and `unsquashfs`, or copies
of them the bundle carries in a `.pbundle_static_tools` section. The tool
builds that edition for `freebsd/amd64` the first time it is wanted and
keeps it under the state directory's `pelf/196/`: Go 1.27.4 for the host
(Linux on x86-64 or ARM, or FreeBSD), from go.dev by its SHA-256; pelf
196's commit `d3cb5c7` through Go's module proxy, checked against the sum
the checksum database holds for it (`PELF_SUM`), its dependencies by its
own `go.sum`; four changes made to a copy of the source (`PELF_FIXES`,
each an exact text found once, so an upstream that moves stops the build
rather than patching the wrong place); `CGO_ENABLED=0`, `-trimpath`, no
build id, `GOAMD64=v1`, and Go told no environment file, workspace or
toolchain of the user's. The same inputs give the same bytes -- built
three times, from scratch each time, on 2026-12-03 -- so the result is
pinned by its SHA-256 as a downloaded runtime is, and a build that differs
fails. Then the work directory goes, Go with it: a cold build is 16 s
here, the toolchain's download included, and nothing of Go is kept.
`GOPROXY` and `GOSUMDB` stay the caller's, for a mirror, since the module
sum is checked either way.

Go's linker writes the section header table straight after the program
headers, where the runtime does not look: pelf's own build has it moved to
the end by `strip`, and the tool, which adds `.pbundle_runtime_info` by
moving the table to the end anyway, now accepts a table anywhere and
leaves Go's copy, unreferenced, inside the first segment. A Linux runtime's
table already ends its file and is moved as before: the Linux bundles are
byte for byte what they were, AppImage and AppBundle on both processors
(compared, 2026-12-03).

**pelf 196 does not run on FreeBSD as it stands**, for three reasons
found on fpbox, each one of the changes:

- It caches what it read of `.pbundle_runtime_info` in an extended
  attribute, `user.RuntimeConfig`, and stops if the write fails.
  `pkg/xattr` puts the whole name in the user namespace on a BSD, and ZFS
  on FreeBSD refuses a name of that shape with `EINVAL` (`setextattr user
  user.x` fails where `setextattr user x` succeeds, `zroot/tmp`,
  `xattr=sa`): no bundle started at all. The write is a cache, so its
  failure is ignored.
- It mounts with `-o ro,nodev`, and FreeBSD's `mount_fusefs` refuses
  `nodev` (`-o dev: option not supported`): device files live on devfs
  alone there. `ro` without it on any system but Linux.
- It unmounts with `fusermount3 -u`, which FreeBSD has not got, so the
  mount and its `squashfuse` outlived the program. Off Linux the
  `unmount(2)` call does it, which `vfs.usermount` lets the user who
  mounted make.

The fourth change is a message: with either tool missing and no copies in
the bundle, the runtime said `static_tools section not found`; it now
says `this AppBundle needs squashfuse and unsquashfs on PATH (pkg install
fusefs-squashfuse squashfs-tools)`. It needs both even to extract, since
it checks for every command of the filesystem before choosing. The report
for pelf is drafted, not sent (`docs/pelf-freebsd.md`).

**What a FreeBSD machine needs.** `pkg install fusefs-squashfuse
squashfs-tools`, which a fresh system has not got, and the bundle then
extracts itself under `/tmp/.pelfbundles` at each start. Mounting also
wants the FUSE module and user mounts, both root's: `kldload fusefs`
(`fusefs_load="YES"` in `loader.conf` to keep it) and `sysctl
vfs.usermount=1`; `/dev/fuse` is `crw-rw-rw-` once the module is in.
Without them the runtime says the mount failed and extracts, as on Linux
without FUSE. The leftovers are pelf 196's on Linux (*Linux packages*): a
mounted run's `.pid` in its work directory, an extracted run's copy. The
bundles would run on a bare system only with static FreeBSD builds of
`squashfuse` and `unsquashfs` in their `.pbundle_static_tools`, which
nothing here makes yet. Beyond those, nothing is bundled, as on Linux: the
Vulkan loader, `libwayland-client` and `libxcb` are the machine's
packages, opened at run time.

**Run, 2026-12-03**, the cross tree built by `./build.sh freebsd`, all
seven AppBundles made, on fpbox (FreeBSD 15.1, KMS on HDMI-A-1, drawing
with llvmpipe, `squashfs-tools` 4.6.1 and `fusefs-squashfuse` 0.5.2
installed): the testbed's with FUSE not loaded, the mount refused and the
bundle extracted, exiting 0 when closed through the MCP port; then with
`fusefs` loaded and `vfs.usermount=1`, the testbed's and `texture`'s
mounted, each frame captured through the port (the testbed's scene and
overlay, `texture`'s cube), the testbed closed through the port and
`texture` quit on an Escape sent through it, each exiting 0 and leaving no
mount and no `squashfuse`. Before the build was the tool's, the same
runtime by hand: `hello` and `motion` extracted, mounted and with
`--pbundle_extract_and_run`, each exiting 0, and the message above with
`/usr/local/bin` off `PATH`. X11 and sway on fpbox are owed (`TODO.md`).

### macOS app bundles

The macOS release tree holds each program as an app bundle beside it,
`<program>.app`: the testbed, `fenestal-dev` and each demo, never a `-dyn`
twin. `tools/macpack.c` makes them after the join, called by `build.sh`
here and on CI's Mac alike, and `.github/stage.sh` takes them into the
archive's `bin/` as they are, by `ditto`, as it takes the Linux packages.
The alternative, making them in `stage.sh` on the Mac alone, gives a
bundle only CI's archive has, and a layout no build here can look at.

Inside: the program, universal as the tree's is, in `Contents/MacOS`; an
`Info.plist` naming it `io.github.sothis.fenestal.<program>`, the
release's version, macOS 13 at least (the toolchain file's deployment
target) and the icon; in `Contents/Resources` the brand kit's
`fenestal.icns` (`docs/brand/icon/macos/`), `LICENSE` and
`THIRD_PARTY_NOTICES.md`. A program with a Vulkan scene -- the testbed
and every demo with a `scene_vulkan.c` -- carries MoltenVK in
`Contents/Frameworks`, where `vk_load.c` looks after the executable's own
directory, and its licence in Resources; `hello` and `fenestal-dev` draw
nothing of their own, and without the runtime list the Vulkan GPUs no
less and step past it, as any Mac without one does.

Every bundle is signed ad hoc, MoltenVK and the program before the bundle,
whose seal covers what it holds: by Apple's `codesign` where the host has
it -- a Mac, CI's among them -- and elsewhere by `rcodesign`
(apple-codesign 0.29.0, a static build for each Linux processor, pinned
by SHA-256 and fetched once into the state directory), which signs a
bundle's Mach-O itself. Each slice then carries a signature under the
bundle's identifier, with the Info.plist and
`_CodeSignature/CodeResources` bound to it, as `codesign` makes them.
That is no Developer ID's signature: a bundle a browser downloaded is
still quarantined, and Gatekeeper asks before it opens. A host with
neither signer -- FreeBSD, for one -- leaves the bundle unsealed and says
so; its arm64 slice keeps the ad hoc signature `ld64.lld` gives every
arm64 program it links, which is all an Apple processor asks of a program
to run it. Signing here too, not only on CI's Mac, seals a bundle built on
this desk as CI's are, though by another tool's bytes. `rcodesign verify`
refuses the signature it made itself, at its empty CMS blob, which ad hoc
means; the check of a bundle is `codesign --verify --deep --strict` on a
Mac.

Made on 2026-12-03 here, all eight, MoltenVK in the six with a Vulkan
scene, each signed by `rcodesign`: both slices of every program carry
`ADHOC` under `io.github.sothis.fenestal.<program>`, the Info.plist's and
the resources' digests in their slots. On schenker-mac (macOS 26.7.1, the
HD 630), copied over by tar, so with no quarantine: all eight passing
`codesign --verify --deep --strict`, read as an ad hoc app bundle with a
universal Mach-O and sealed resources, and refused by `spctl`, as every
ad hoc signature is; the testbed's bundle opened by `open` on Metal and
on Vulkan, MoltenVK found in its `Contents/Frameworks` with none
installed on that Mac, each drawing at about 145 fps, the Dock showing
the brand kit's icon, and each closing through the port.
CI's, from the macOS archive of the push of `01a5c241`, signed there by
`codesign`: the eight bundles the same and the same verdicts, extracted by
`ditto` as they are and again from a zip given a browser's quarantine,
which the bundles then carry; the testbed opened on Metal and on Vulkan
and `motion` on Vulkan, its cube drawn. A quarantined bundle opened
through Gatekeeper's question wants a hand, and a Mac with an Apple
processor is not in the lab (*Compatibility*).

### The programs' icons

Every program a release carries for a person to open -- the testbed,
`fenestal-dev` and each demo -- has the brand kit's icon in the form its
system reads, taken from `docs/brand/icon/`, which is tracked: no build
makes it, so none needs HarfBuzz or a rasteriser.

- **Windows**: the `.ico` (16 to 256 pixels, each entry a PNG, which
  every Windows from Vista reads) is each executable's first icon group,
  from a one-line resource script the configure writes with the icon's
  absolute path. It is an object library of its own, `fenestal_icon`,
  because a target's compile options reach its resource compiler as well
  and windres refuses the warning set the programs are built with; for
  the same reason the MSVC tree's `/std:c11` is C's alone. Explorer shows
  the file with it, and the window class takes it
  (`program_icon_found()` in `win32.c`): the executable's first icon
  group at the system's large and small sizes, so the taskbar and
  Alt+Tab show the program's icon and not the default. A consumer's
  program gets the same from its own resource script, with nothing to
  name; one with none keeps the default. A demo configured on its own is
  a consumer's program and goes without. On schenker (Windows 26H2, the
  GTX 1050 Ti), `win64`'s testbed and `hello-dyn` started on the desktop
  by the agent: the taskbar showing the kit's icon on each button, and
  Explorer's icon for each file (`ExtractAssociatedIcon`, 32 pixels) the
  hand-fitted 32-pixel PNG pixel for pixel. The same `hello-dyn.exe` beside
  1.0.0's `libfenestal.dll`, whose class carries no icon, showed Windows'
  generic window on its button: the taskbar takes the window's icon, not
  the file's, so the class is what puts it there (2026-12-03).
- **macOS**: the `.icns` in each app bundle's `Contents/Resources`, named
  by `CFBundleIconFile` (*macOS app bundles*). Its entries are PNGs at
  every size Apple names, 16 to 1024, drawn on Apple's grid: the body is
  824 of 1024 with a soft shadow.
- **Linux**: the hicolor theme, every size from 16 to 512 and the SVG, in
  the AppDir under `usr/share/icons` with the 256-pixel PNG at its root
  and as `.DirIcon`, and in the Flatpak under the application's ID, the
  only name flatpak exports. A desktop puts that icon on a window only
  when the window carries the desktop entry's name, so inside a Flatpak
  a program that names no `app_id` takes the sandbox's `FLATPAK_ID`
  (`fnl_init()`), and the AppImage's entry says `StartupWMClass=fenestal`,
  the default outside one. Nothing is set on the window by the package:
  `_NET_WM_ICON` and Wayland's `xdg-toplevel-icon` want the pixels, which
  a program hands over at run time (below).

**A program sets its icon at run time** with `fnl_set_icon()` (1.1): one
picture at several sizes, RGBA with the alpha straight, copied by the
call. It is the window server's and the library's titlebar's, and the
same set reaches both; the testbed hands over the kit's, from
`docs/brand/icon/c/fenestal-icon.h`, which `mkbrand` writes from the app
icon's PNGs (libpng reads them back) as run-length lists of pixels, since
the programs have no PNG decoder and the pictures are mostly flat. The
demos, which a consumer copies, set none and keep their executable's or
bundle's.

- **One picking rule** (`app_icon_fit()`): every place wants a box of some
  pixels, and takes the smallest picture with a side at least the box's --
  the set is sorted by area at the call -- or the largest, scaled by area
  averaging with the colour weighted by alpha, fitted and centred. A set
  drawn for 16, 24, 32 and 48 is therefore copied, not scaled, at the
  sizes those are for, which is the point of the hand-fitted small icons.
  Averaged in the stored sRGB values rather than in linear light: the
  pictures are small and flat, and a scaled one is the fallback.
- **The titlebar** draws it 16 points a side at its left end, before the
  title, which moves along by the icon and its gap (`deco_title_x()`). It
  is an overlay image made at the pixels the rectangle covers this frame
  -- the rounding `fnl_overlay_image()` applies -- so it is drawn pixel
  for pixel at every scale, and made again when the scale or the set
  moves. On `App::images` beside the caller's, so a device loss or a move
  to another renderer uploads it again with nothing of its own. It is
  given up before the title is when the bar narrows, by the same test
  against the controls or the buttons; the floor is not raised for it. A
  renderer that draws no image leaves the title where it was, and that is
  decided by the render thread when it latches the frame and published
  beside `title_w` (`App::title_icon`), since the hit test lays the title
  out too. KMS has no window server to tell, so there the bar is the only
  place it shows. On schenker (the CachyOS stick, the HD 630 drawing on
  eDP-1 at 100%), the testbed on KMS: the kit's 16-pixel picture in the
  bar in every scanout read, the same as the PNG laid over the bar's
  colour but for the 28 antialiased corner pixels, which the overlay
  blends in linear light (2026-12-03).
- **Shared, not copied**: the set is immutable once made, and the pump
  (`App::icon`) and the render thread (`App::bar_icon`, latched with the
  title) each hold a reference to `App::icon_set` and do their scaling
  outside `App::lock`. The same set again is a hash compared, as the
  cursor image's is, and wakes nothing.
- **The window servers**: Win32 makes a big and a small `HICON` at the
  system's sizes and sends `WM_SETICON`, which puts them in the class's
  place and hands the class's back for none. X11 writes `_NET_WM_ICON`
  with every picture up to 256 a side, smallest first, as many as one
  request carries. Wayland binds `xdg_toplevel_icon_manager_v1` where it
  is offered -- KWin does, GNOME does not, and the log names it among
  the globals not bound -- and gives the square pictures and every
  size the compositor asked for as `wl_shm` buffers; the icon is
  double-buffered on the window's surface, so the request is counted for
  the render thread's flush as the size bounds are, and a frame is asked
  for, since a window at rest commits nothing. Cocoa sets the
  application's icon, a Mac having none of a window's own, so the last
  window to set one sets it for the process.

**The kit is made by `tools/mkbrand.c`**, run by hand when it changes, as
`mkkeysyms` is: `mkbrand fonts/ubuntu docs/brand`, built where HarfBuzz's
and libpng's headers are. Every picture is written as SVG with its type
turned to outlines -- HarfBuzz shapes each run, kerning and ligatures as
the face asks, and draws each glyph into the path -- so no file needs a
font. The PNGs are `rsvg-convert`'s, run as a program; the `.ico`, the
`.icns` and the C header of the app icon's pixels are written from them
by the tool. The faces are Ubuntu Sans and Ubuntu
Sans Mono, Regular and Medium, from the same releases as the bake's; the
Medium cuts are vendored for the kit alone, and the bake reads neither.

It replaced the Python scripts the kit was first drawn with (HarfBuzz's
and fontTools' bindings, PIL for the two icon files), and reproduces
them: every logo, icon and pictogram PNG the same pixel for pixel, at a
1 % tolerance, and the marketing pictures but for a few dozen
antialiased pixels each, where the scripts wrote glyph coordinates to
full precision and the tool writes three decimals (measured 2026-12-03,
ImageMagick's `compare -metric AE -fuzz 1%`). No script made the overview
sheet; the tool draws it from the same parts, its layout measured off the
first one, and differs where that sheet's two lower quarters had been
scaled down as pictures and the tool draws them at their size.

### One shader source

Each shader is written once, as the Vulkan GLSL in `shaders/`. Direct3D 12
and Metal get `spirv-cross`'s translation of its SPIR-V, made by
`embed_shader()` beside the SPIR-V array: `generated/hlsl/<stem>.<stage>`,
for Direct3D's compiler, and `generated/msl/<stem>.<stage>`, embedded as a
C string because Metal compiles text at run time. A second
source per API, written by hand, was the alternative, and it is three copies
of every edit with nothing to say when one is missed.

The HLSL is checked as it is made, by glslang's HLSL front end -- glslang is
already a build dependency -- compiled through to SPIR-V; the MSL below.

What the renderers rely on, and so what a shader keeps to:

* **The push-constant block is named `Push`.** HLSL gets `cbuffer Push`,
  with no register, which the compiler gives `b0` -- Direct3D 12's root
  constants.
* **A vertex input at location N is `TEXCOORDN`** in HLSL, which is the
  name Direct3D 12's input layout gives it, and `[[attribute(N)]]` in MSL,
  fed from buffer 1 by the pipeline's vertex descriptor.
* **`Push` is `constant Push& [[buffer(0)]]`** in MSL, in both stages, fed
  by `setVertexBytes` and `setFragmentBytes`; a binding is its own number
  (`--msl-decoration-binding`), so the one image and its sampler are at 0,
  and the three `taau.frag` reads at 0 to 2. MSL lays a struct out by its
  members' alignment, so a block whose largest member is a matrix is longer
  there than in C: a matrix, a light and a word, a lit scene's per-draw block,
  is 84 bytes in C and 96 in MSL, and is handed over padded.
* **Clip space is Vulkan's.** Direct3D's and Metal's clip space
  points Y up, and their HLSL and MSL flip it at the end of each vertex
  stage (`--flip-vert-y`); their depth range and texture origin are
  Vulkan's already.

`spirv-cross` is required by a Direct3D 12 or Metal build and optional
for a Vulkan one, where the translation is unused and runs as a check that an
edit to a shader has not left the other two APIs behind; without it the
build says so and goes on. MSL has no compiler off a Mac, so its check is
only that `spirv-cross` made it; the device compiles it when it is made,
MSL 2.1 (`FNL_MSL_FLAGS`), and Metal keeps what it compiled in the system's
shader cache. An offline `.metallib` was the alternative, and only full
Xcode has Metal's offline compiler -- a 12 GB install behind an Apple ID, on
the Mac, for a build that is otherwise this machine's. HLSL is translated
for shader model 6.0 (`FNL_HLSL_MODEL`) and compiled to DXIL by
Microsoft's `dxc` for Linux (`tools/dxc.c`, one release pinned by
SHA-256, fetched once; `build.sh` names it with `FNL_DXC`, as a Windows host's
build names its own), into `generated/dxil/<stem>.<stage>.h` as a byte array.
Direct3D 12 loads only DXIL a validator has signed, outside developer mode, and
the Linux release carries the validator (`libdxil.so`): measured, the
rectangle shader's container passed `dxv` with a non-zero hash, and
Windows loads them: the stress round's first runs on Windows itself
(2026-10-20, `e8e43da`) passed whole on WARP in both guests and on each
of the laptops' four GPUs, Intel's HD 530 and 630 and NVIDIA's GTX 960M
and 1050 Ti, every pipeline state built from these containers. DXBC 5.1
was the alternative, and the one HLSL compiler packaged here has no HLSL
front end. The root signature is
serialised at run time rather than declared in the HLSL, so the shaders
stay what `spirv-cross` wrote.

### Using it from another project

`add_subdirectory()`, and one line of linking. There is no `install()` and no
package config, deliberately: one supported path that needs nothing installed,
and the only one that works for the cross target, whose Vulkan import library
is synthesised at configure time.

```cmake
add_subdirectory(third_party/fenestal)             # or FetchContent
target_link_libraries(my_program PRIVATE fenestal::static)
```

`fenestal::static` is the archive and `fenestal::fenestal` the shared object.
Either carries its own link line — the system's libraries and nothing
else, every runtime that is not the system's being opened at run time
(*One build per operating system*) — so nothing else is named, and a
caller whose own scene calls Vulkan links nothing for it either: it asks
`FnlVulkanGpu::get_instance_proc_addr` for its entries, and the Vulkan
headers come with the library. `FNL_RENDERER` is the
one cache variable a consumer normally sets, to one renderer or `all`;
`FNL_BACKEND` names one Linux or FreeBSD backend for a build of that one alone,
and a build with Direct3D 12 in it has to be told its `dxc` (`FNL_DXC`). A build
that is not CMake's has `fenestal.pc` in the Linux and FreeBSD build trees,
which writes the include path and the link line down and installs nothing.

The demos under `demos/` are such consumers, each complete: a folder with a
`CMakeLists.txt` that configures on its own and takes the library from
`../..`, shaders translated on the library's flags, and a scene file for
each renderer it draws with, chosen on `fnl_renderer()`; each is built
twice, on `fenestal::static` and on `fenestal::fenestal`.

```sh
cmake -S demos/texture -B build/texture
cmake --build build/texture
```

The library's own `CMakeLists.txt` adds every demo folder as well, so every
tree `build.sh` makes also builds them through the lines a consumer runs. A
path that is only documented has stopped working by the time somebody takes
it. They were a repository of their own, `fenestal-demo`, which took this
tree as a submodule and so met a change only when the submodule moved; they
came in with their history, and that repository is retired.

Five things the library does differently as a subdirectory, all of them a
project's to decide rather than a dependency's: it leaves `CMAKE_BUILD_TYPE`
alone, it does not build the testbed, `fenestal-dev`, `fenestal-mcp` or the
snippets unless asked for by name, it defines none of the harness, the probes,
the fetch tools and the checks `build.sh` runs (`tools/drive/targets.cmake` is
included at the top level alone: `round`, `pace` and `bench` are names a
consumer may have), it does not add the demos, and a Debug build's automatic
variables are not filled with a pattern (`-ftrivial-auto-var-init=pattern`).
And one it does for a consumer's sake: the imported target on its link
interface, `Threads::Threads`, is made `GLOBAL`. An imported target is visible
in the directory that created it and below, so without that the consumer's own
target inherits a name it cannot see and configure stops there.
`Vulkan::Vulkan` is not on it: the headers' directories are read at configure
and written into the interface, for the same reason. That cannot show while
this is the top-level project, which is one more reason each demo configures on
its own.

A cross build from a consumer's tree names the baked font as this tree's does
(`FNL_GENERATED_DIR`), and has one more variable, for a program that links the
loader rather than asking `FnlVulkanGpu` for its entries. `FNL_VULKAN_SCAN` is a
list of globs over the *consumer's* sources: the synthesised import library
carries the entry points named in the files it scanned, and a program that
records its own draws calls ones this tree never does.

What a consumer has to know beyond the build:

- **Input that moves the scene is drained in `on_record`.** `on_record` runs
  before `on_overlay`, so a camera turned in `on_overlay` is drawn a frame
  late — a display period of latency, in a library that late-latches to save
  less. Both callbacks are one thread, so draining in both costs nothing, and
  a waiting event brings a frame when either is registered.
- **Animation is `fnl_invalidate()` from inside the frame.** The recording is
  cached and the library cannot see a camera, so whatever is moving asks for
  the next frame from the current one, and stops asking when it stops.
  `FnlFrame::scene_time` is the library's scene clock, behind `F2` and
  `fnl_set_scene_motion()`, running until one stops it.
- **Per-draw data is push constants.** They live in the recording, so there is
  no buffer for a cached command buffer to name after its contents have moved
  on. 128 bytes is all a device must offer: one matrix and a light, not two
  matrices and one.
- **Uploads go through the library's queue from `on_gpu_created`**, which runs
  either before the render thread exists or on it. With two windows open the
  other's render thread submits too, and a submit there goes through
  `fnl_vulkan_queue_submit()`, which takes the library's lock. No other thread
  may submit: that call refuses there, and a lock of the caller's orders nothing
  against the library's own submits. A worker hands its upload to `fnl_post()`,
  which runs it on the render thread.

Still the caller's problem, and stated rather than solved: `Escape`, `F2`,
`F9` and `F11` are bound by the library and cannot be rebound; and the
testbed and the demos are the only programs this API has met.

### The API reference

`build/api/index.html`, written by `tools/mkapidoc.c` after every build
that succeeds, is the reference: one page, a section per section of the public
headers, every declaration with the comment above it and its thread, and
the examples. It is made from the headers and nothing else, so it says what
they say; the headers stay the authority.

The examples are `examples/*.c` -- a window with text in it, the
event queue, a text field with copy and paste, a titlebar of the caller's
own, and the rest `README.md` lists, down to a scene recorded through each
renderer's seam -- each a complete program that every tree with its API
compiles and links (`snippet-*`), so an example that stops
compiling fails the build rather than its reader. Whole programs are the
demos.

The same pass is a check, and fails the build: every exported function has
a comment, a thread tag (`[main]`, `[any]`, `[overlay]`, or `on_record`), and
a caller somewhere the build compiles.

### Compatibility

Fenestal is 1.2 (1.0; `fnl_set_icon()`, `FnlAspect`, `FnlOverscan` and
`FnlRates` in 1.1; `fnl_set_cursor_hidden()`, the program's own threads'
count and `FNL_TARGET_TRANSFER` in 1.2), and what the public headers declare
is promised:
a program built against 1.x builds and runs against every later 1.y, at
the source and at the binary, and a removal or a change waits for a major
release and a `FNL_DEPRECATED` before it. Two things keep a mismatch loud
rather than silent: `fnl_init()` and
`fnl_window_create()` accept a header whose major equals the library's and
whose minor is not above it (below 1.0 the minor had to match), and the
shared object's symbols are versioned by the release that added them, so a
program built against 1.3 is refused by a 1.1 loader and not at its first
call. The soname is the major alone (`libfenestal.so.1`).

The header's *stability* block is the promise, and the tree worked that way
before it was made, where it cost nothing: enum values are appended and
not renumbered, the descriptors a caller fills grow at their end behind
their `size` field, and a replaced function is `FNL_DEPRECATED` before it
goes. The test fixtures that were `UNSTABLE` descriptor fields --
`scale_override120`, `gpu_index` and `late_latch_fixed` -- are the
environment's now (`FNL_SCALE120`, `FNL_LATE_LATCH_MS` and a number in
`FNL_GPU`), the first and the last read by `fnl_init()` and
`fnl_window_create()` alike and the delay by `fnl_init()`, whose answer a later
window takes, so 1.0 does not freeze a fixture; outside the promise remain the
text the diagnostics print (`echo_events`, `frame_times`, the log lines) and the
diagnostic variables.

What 1.0 freezes, and the decisions behind it:

- **Growth.** A struct a caller fills grows by appending behind `size`
  (`FnlInitDesc`, `FnlWindowDesc`, `FnlCallbacks`, `FnlVulkanSetup`,
  `FnlFrameStats`) or `stride` (`FnlFrameSample`, `FnlFrameShown`). A field
  *in the tail padding* is not an append: an older caller
  leaves that byte indeterminate and the library copies `size` bytes, so the
  new field would read garbage. `tools/abi/check.cmake` refuses it. `FnlEvent`
  is caller storage and never grows; a new payload fits the union or is
  fetched by length and getter (composition, clipboard).
  Frozen the same way is every other struct the library fills in the caller's
  storage that has neither word -- `FnlMode`, `FnlOutputColor`,
  `FnlOverlayCounts`, `FnlColor` and the interop headers' `Fnl*Gpu`,
  `*SceneLayout` and `*Scene` -- and `check.cmake` refuses a change of size in
  any of them.
- **Naming.** `set_` changes a setting; `request_` asks the window server and
  may be refused. The getters keep their names. A uniform rename was weighed
  against 41 call sites and no gain, and is permanent after 1.0 either way.
- **One host, one of each.** The log sink and level are the process's; the
  renderer, the colour, the scale and the identity are the host's. A second
  window carries the first's, and a GPU move is refused while two are open.
- **TAAU's motion is one vector**; a per-pixel texture is a new API.
- **Direct3D 12 is created at feature level 11_0**, and the interop header
  says so; Metal gives what every Mac device has. A request for more is a 1.x
  addition.
- **`FNL_ERR_DEVICE_LOST` is reserved and internal** (no entry returns it) and
  `fnl_vulkan_queue_submit()` and `fnl_vulkan_queue_wait_idle()` return Vulkan's
  `VkResult`.
- **The Vulkan seam asks for things.** `FnlInitDesc::vulkan_setup` carries
  an API version, instance and device extensions, features, an instance `pNext`
  and a feature chain; with no version named the instance is made at the highest
  version the loader has, up to 1.4, and `FnlVulkanGpu::api_version` says what
  the device got. `VK_EXT_memory_budget` is enabled where offered, since the
  metrics panel's VRAM figure reads it.
- **Identity and position.** `app_id` and `app_name` are the program's, to
  the desktop (Wayland's app id, `WM_CLASS`, Win32's AppUserModelID,
  Vulkan's `pApplicationName`); `x_pt`/`y_pt` with `positioned` make 0/0 a
  position, and X11 marks it `USPosition`. `FnlBackend` and `fnl_backend()`
  are the value `fnl_backend_name()` was told not to be branched on, and
  `FNL_EVENT_OUTPUT_LIST` is the output list's `FNL_EVENT_GPU`.
- **HDR is experimental** until a panel has shown it (see *Never run on the
  hardware*).

Checks run in every build rather than in review (the ABI's layout and the symbol
versions in every native one: a cross build has no tool to run):

- **The ABI against a baseline.** `tools/abidump` prints every public struct's
  size and offsets and every enum constant, and the build compares that and
  the export list with `tools/abi/`. Below 1.0 any difference failed the build
  with the `diff` to read, and an intended one was made by copying the new dump
  over the baseline in the same commit, so that every change was a decision;
  from 1.0 only an addition passes, with a line in `CHANGELOG.md`, and anything
  else fails with what it broke: every baseline size, offset and constant must
  stand, a new field must start at or after its struct's old size, and every
  export must remain. The dump's lists are written out, so
  `tools/check-abidump.c` reads the headers and fails the build on a public
  field, struct or constant it does not name, and `tools/abi/types.c` pins every
  field's type and every function's prototype as `_Generic` assertions in the
  headers' C11 compile. The baseline is named for the major
  (`fenestal-<major>*`), and configure says so when there is
  none. A cross tree cannot run the dump, so the Windows layout's proof is a
  dump built by the win64 tree's own compiler and run on the laptop: on
  schenker, 2026-12-01, it differed from the native dump in the Direct3D 12
  interop structs alone -- the ones the linux build has no renderer for --
  and `check.cmake` passed it against `fenestal-1-d3d12-vulkan.abi`, the one
  line it had more being `FNL_TITLEBAR_FPS`, a constant added since the
  baseline and allowed as an addition.
- **The export list.** The archive's globals and the DLL's exports are the
  `FNL_API` prototypes, read out of the headers; the shared object's symbols
  are versioned by the release that added them -- `FENESTAL_1_0` for 1.0's,
  each later minor that adds getting a node of its own, with no wildcard and
  an explicit list (`fenestal.map`). `tools/check-version-map.c` checks the
  map against the headers, and after each native ELF link that every exported
  `fnl_*` carries the node the map gives it, and that every name the tree's
  generated map lists is exported. Windows and macOS have no versions, and
  for them and for a static build `fnl_init()` accepts a header whose minor
  is not above the library's.
- **The headers alone**, compiled as C11 and as C++11 through C++20, pedantic
  and warning-free (`tools/headercheck.c`).

The version is said in two places, `FNL_VERSION_*` in the header and
`project()` in `CMakeLists.txt`, and configure refuses them disagreeing.
`CHANGELOG.md` is what each release changed.

**Never run on the hardware** (and not planned to be; `TODO.md` lists only what
can be done here). What was written and compiled, and exercised as far as the
machines in the lab reach, and has never been seen on the real thing:

- **HDR** on any panel: Direct3D 12's scRGB, Metal's extended range, Vulkan's
  10-bit PQ where a surface lists it, and KMS's `HDR_OUTPUT_METADATA`,
  `Colorspace` and `XRGB2101010` scanout. It is experimental in the header,
  with it the float target's cost, MLAA's threshold under linear light, the
  veil (declined under HDR) and a Windows HDR switch mid-run. So are the
  fixes by reading that only an HDR output reaches: the peak's handling,
  Vulkan's encode pass keeping the picture at its size through a resize drag
  (`shaders/encode.frag`'s `texelFetch()`), Direct3D 12 drawing a caller's
  picture and the cover at the desktop's SDR white in scRGB, its output found
  on a hybrid laptop's integrated adapter, and a vsync toggle where scRGB is
  refused rebuilding rather than drawing in the other format.
- **macOS**: Apple silicon in any form (the arm64 slice is cross-built and
  never run), MetalFX (not written), Metal on a Mac with two GPUs, two
  monitors of one model, and Cocoa's per-entry autorelease pools under a
  round.
- **Windows laptops** past what was measured in *Measured on Windows itself*:
  a second monitor on Intel, the hybrid copy to an NVIDIA output, sleep with
  the lid, battery saver, a panel above 60 Hz or with variable refresh, and
  Resource Binding Tier 1 (Haswell and Broadwell; the lab's Intel GPUs are
  Skylake's HD 530 and Kaby Lake's HD 630), where every SRV table's slots are
  written, null where nothing is, TAAU's depth view is over an
  `R32_TYPELESS` resource and the demos take 24 root constants. The debug
  layer and an input method are software the laptops can be given, and
  `TODO.md` holds their checks.
- **FreeBSD** past fpbox's three `release` rounds -- Xorg, sway and KMS
  under `vt(4)`, the cross tree copied over (*Driven from inside*): the
  sanitizers there, which only a native tree has, and the hotplug that is
  rescanned rather than heard, a forced one being sysfs's and so no round's
  to make.
- **KMS** with a tablet or touchscreen, a CRTC with no cursor plane, a forced
  connector status that sends a uevent, two cards, a GPU plugged in or out, an
  AMD GPU's driver moves, and a machine whose display card is the NVIDIA one.
- **A server of another lineage than X.Org's** for the X11 auto-repeat filter,
  and any compositor's hi-res wheel beyond GNOME's and weston's.

Toolchains: gcc, which the build defaults to, and clang, which the `clang`
trees build warning-free, on Linux; Ubuntu's aarch64 gcc for the ARM one; a
UCRT-targeted mingw-w64 for the Windows cross tree; clang-cl, and natively
cl.exe, for `win64-msvc`; clang for macOS; and clang for FreeBSD, the base
system's there. The warning-free rule is gcc's and clang's. MSVC is built at
`/W3` and not held to `/WX`: its warning set has not been gone over.

## The testbed

| Input | Action |
|---|---|
| `W` `A` `S` `D` / arrows | held-movement bits (plumbed, nothing moves yet) |
| `Shift` | run modifier |
| Left click in the presentable area | captures the pointer |
| `F1` | keybindings panel and status lines |
| `F2` | start and stop the test pattern moving |
| `F3` | text entry on and off (see `--echo-events`) |
| `F4` / `F6` | copy a fixed string / ask for the clipboard |
| `F5` | the library's metrics panel, shown from the start here: FPS, frame cost, input latency, this process's CPU, RAM, VRAM and GPU use |
| `F7` | ask for the output after the window's own (`fnl_request_output()`): how a fullscreen window is moved, the bar not being shown there |
| `F8` | step the scene-motion vector TAAU reprojects by (`fnl_set_scene_motion_px()`), `Shift` stepping it back |
| `F9` | release the pointer |
| `I` | the picture on and off (`fnl_image_*`): the destroy and make paths mid-run |
| `O` | the shapes panel: the wash, rounded rectangle, disc and gradient |
| `F10` | the other windows shown and hidden (`--second-window`, `--every-output`) |
| `F12` | what the second window draws: its own scene, a joined canvas, a mirror of this one |
| `F11` | toggle fullscreen |
| `Esc` | quit |

The titlebar is the library's, and so is everything in it: four window
buttons (minimize, maximize, fullscreen, close), a resolution drop-down, the
`VSync` and `Fs Upsample` checkboxes, a frame-rate spin box, an antialiasing
drop-down (`No AA`, `FSAA`, `MLAA`, `TAAU`) and a GPU drop-down that moves the
window onto another GPU or renderer while it stays open, dim where there is only
one, and before it, where the window is wide enough, an output drop-down naming
the monitor the window is on and moving it to another, dim where there is one
monitor and on Wayland, whose clients place no window. Double-click to maximize,
drag to move. The testbed draws none of it; see *The titlebar controls*.

### The metrics panel

F5's panel is the library's (`src/core/metrics.c`), on every renderer and
in every program: hidden at start, toggled by a key the caller chooses
(`fnl_set_metrics_key()`, F5 until set, none on `FNL_KEY_UNKNOWN`, and
a value no `FnlKey` has ignored, by `echo_key_known()`) and
shown from code by `fnl_set_metrics_panel()`. It was the testbed's, drawn
through the public overlay, and moved into the library so a program
gets it without copying the testbed: the frame's figures were public
already, and what was not -- the process's CPU and memory, and the GPU
memory, which only the renderer can ask its API for -- is now sampled by
core behind `#ifdef`s, as signals are, and by a seam entry
(`FnlRendererVtbl::gpu_memory`).

Every figure it shows is in the draw state, so it is drawn from what the
frame latched and a figure that moves re-records the frame as fps does,
with no `fnl_invalidate()` but the one that shows or hides the panel. The
process's figures are sampled on the render thread at most once a
`METRICS_WINDOW` (half a second: a share of CPU over a few frames is
noise) and only while the panel is shown, and the two shares, the CPU's
and the GPU's, start again from the moment it is shown. Hidden it costs
nothing.

**Where the sample is taken.** After the present, where the window is
drawing, and latched by the next turn; before the draw state only at
rest, where no hold is run. Before the draw state on a drawing window,
it would fall past the pacing's hold and before `FRAME_MARK_REC`, so
outside `late_cost`: a part of the frame the late latch never budgets
for, twice a second -- `getrusage()`, `/proc/self/statm` and the GPU
memory. After the present it
is outside the frame, between a present and the next latch: where frames
are invited (Wayland) it falls in the wait for the next invitation, and
where they are not the backend's wait answers at once, so the hold after
it starts that much later -- the latch moves, the frame's own budget
does not. A figure the panel was hidden with is not shown again: hidden,
the four read none, so a panel shown on a drawing window has dashes for
the one frame before its first sample, and the two shares until the
second, which is the first with something to measure from (the CPU's on
Windows until a second has passed, `MET_CPU_SPAN` below).

**Shown, it keeps nothing measured at rest.** Sampling at rest as
`fnl_set_cost_sampling()` does -- a full frame every `COST_WINDOW`, each one
counted -- has a still window draw five frames a second for the panel alone,
30 % of a core on lavapipe against 0.2 to 0.4 % with it hidden (*Measured at
rest only where the caller asks*), and makes those frames what its figures
measure: the rate reads 5, the sampling's own, and the process's CPU is mostly
the panel's. So the panel asks for a frame at rest only where its process
figures move, at most once a `METRICS_WINDOW`, and that frame is drawn for the
figures alone (`App::cost_counts` false): it owes no publish and its times stay
out of both means -- the GPU's by the frame's index, since its time is read
frames later (`App::gpu_uncounted`), and the CPU's at the present -- while the
frame-stats totals and the ring's rows keep every frame. So at rest the frame
rate and the two costs are the last drawn frames', as they are with the panel
hidden, and the process's share of a core is the window's at rest and at most
two frames a second. Such a frame is drawn with the window left at rest
(`rest_owed()`), as a sampled one is: woken, the next turn would run the pacing
for a frame it does not draw, and on X11 the display hold would read each of
them, a fifth or a half of a second apart, as a missed frame and deepen the
queue it keeps shallow. Where the thread's CPU time is not known the CPU
figure is the wall clock over the counted frames alone
(`App::wall_cost`), not `late_cost`, which the pacing keeps over every frame. A
caller that wants the frame's figures live at rest still asks
`fnl_set_cost_sampling()`, and the panel's frames then count as every sampled
one does.

Measured on 2026-11-05, `--frame-times` for the frames and this process's CPU
read off `/proc` (the testbed echoes the scene's motion, so the window is
known idle): at rest on the RX 590's Vulkan the panel costs 0.25 % of a core
shown against 0.00 % hidden, drawing 13 frames in 8 s (1.6 a second); on
lavapipe ~30 % against 4.5 %, 25 frames in 12 s (2.1 a second), the hidden
figure being llvmpipe's own workers at idle, which drew two frames in the
12 s. A minute at rest on X11 with vsync, the panel up: 88 frames over 88
`frame at rest: N drawn` lines (1.47 a second) and not one frame line, 0.38 %
of a core; the scene moving then gives `miss 0/0` and `hold 0.00`, so the
display hold never deepened. `--frame-times` with the
testbed's `--frame-stats-log` (X11, RX 590, 2026-11-05): at rest from
startup the panel drew a rest frame a half second and the totals counted
every one -- frames and rows both 124 to 127, GPU 35621 to 36830 us, 403 us
a frame -- while the two figures held at the last drawn frame's (CPU 0.24,
GPU 0.39 ms); moving, the drained rows lag the totals by the newest frame or
two (370 against 369 frames, 115800 against 116768 us at one line); and at
rest a rest frame's GPU time reaches the totals when it is read, after the
sample's quarter-second hold is out, so the row drained for it says -1
(`fnl_frame_samples()`).

Its place is the presentable area's top right, under whatever bar there
is, and nowhere where the window cannot hold it whole: the library does
not know the caller's own panels, so it is drawn over them rather than
around them -- after the caller's overlay, flushed first so its
background covers the caller's glyphs as well, and under the library's
drop-downs, whose lists open over the same corner. Its colours are the
controls' box, line and dim, with the headings amber, the frame's slower
half red and the rate yellow (`COL_MET_*`) and the faster half the controls'
green (`COL_CTL_LIVE`). In the testbed it sits beside F1's keybindings, 316
points across against their 236, so the two meet only in a window narrower than
576 points, where F5's panel covers the right of F1's.

GPU memory is the API's own figure -- Vulkan's memory
budget, Direct3D 12's `QueryVideoMemoryInfo`, Metal's
`currentAllocatedSize`.

Its GPU row is the share of the GPU's time this program's frames take:
the GPU's seconds on every frame read over the sample's window, by the
window's length (`App::met_gpu_s`), so it is small for a light scene on a
fast GPU, not most of the frame. Sampled as the CPU share is, and not
`fnl_frame_gpu_ms()` times `fnl_fps()`, which it equals while frames
flow evenly: those two stand at the last moving frames' figures through
a rest (*Shown, it keeps nothing measured at rest*), and their product
would go on saying a still window keeps the GPU busy. Every frame read
counts, those drawn only to show the figures as well, since they are
what the window takes of the GPU at rest. Measured as the product, with
the pattern moving on schenker's HDMI at 3840x2160@30: 22 to 25 % on Intel's
Vulkan, what the ranking's figure for that entry gives at 30 frames a
second (122 fps), and 50 % on llvmpipe (16.6 ms). The row itself, on schenker's
Intel Vulkan maximized on that monitor (3840x2117, 30 fps, 2026-11-05):
18.9 %, the product 6.30 ms by 30 fps over 10, 18.9 %; at rest with the
panel shown and the scene still, 0.0 % where the product stands at the
last moving frames' 18.9 %.

**The rate the panel shows is the thread's, not a frame's span.** The Max
row is one over the larger of the GPU's time and the render thread's cost of
a frame *in all*, and the span the CPU row reports is only the part of it
between two marks (`app_frame_mark()`): a rate from that part alone is the
rate of a thread with nothing else to do. So the turn is measured too
(`App::turn_cost`), the thread's CPU time between the closes of the
frame-rate window over the frames presented in it, and the panel's rate is
made from that. Measured with `--no-vsync` on this desktop (X11, Vulkan, the
RX 590, the scene moving, 2026-11-28): the turn 0.130 ms, Max 7692 fps
against 7210 to 7512 drawn, a ratio of 1.02 to 1.07 where the span's 0.063
ms gave 1.40 (docs/benchmarks.md's table, whose 1.40 to 1.46 is this
figure's absence). Under vsync the row reads the thread's rate and not the
display's -- 2012 to 2153 against 60 drawn -- which is what it says: what
the thread allows, not what the output does.

**The frame rate moves every 333 ms, over a second of windows.** A window
of 333 ms holds twenty frames at 60 Hz, so a rate over one window alone
would step by three; read over the last three windows (`FPS_SPAN`, 0.999 s
to their ends) it steps by one while the figure moves three times a second. Each
close is kept as the time and the presents at it, the oldest dropped, so on a
window that never rests the span still ends at a close of the loop's own. The
window a wake from rest, a minimize or a turn skipped off screen restarts is the
span's first again (`fps_restart()`), which is also where the CPU reading the
turn is measured from starts again -- the idle time before it is not a frame's
cost. The cost figures are published with the counter's window, so the three
move in one re-record.

**The CPU share on Windows is measured over a second.** `GetProcessTimes()`
counts in the scheduler's 15.6 ms ticks, so over the panel's half second the
share moves in steps of some 3 %; over a second, 1.6, which is
`MET_CPU_SPAN` there and nothing elsewhere, where the time is exact.

**The shares are of a core, and the frame's rows of a thread.** Several busy
threads take the process past 100 % of a core, and do: the testbed's scene
moving flat out on this desktop reads 119 to 126 % in the row beside
`/proc`'s own 116 to 124 %, a render thread at a core and Mesa's WSI thread
beside it. The frame's CPU row is the render thread alone, so a driver's
threads or a software device's rasterisers are in the process's and not in it --
the caption under the columns says so, one line, since a figure above 100
reads as a defect until it says what it is a share of.

**The threads figure counts the program's, not the process's.** It is the
library's own threads, counted where each begins and ends, plus the
program's, which it notes with `fnl_app_thread_started()` and
`fnl_app_thread_ended()` -- its main thread included, once. Asking the
system instead gets the whole process, and most of that is not the program:
measured on schenker (2026-12-12) a bare Vulkan process ran 2 threads
before an instance, 7 after one and 12 after a device, and one of the 12
was its own, the rest the driver's and Windows' own pooled threads. Linux's
reading of `/proc`'s thread names dropped Mesa's alone, and macOS's task
count dropped none. A program that starts threads of its own and says
nothing about them reads the library's alone.

On the Mac (2026-10-31, `1d987ac`, the testbed at rest with
`--footprint-log`, the Mac's own `ps` of the same process beside it) the
RAM row is `task_info`'s resident size, within a MiB of `ps`'s RSS under
all three renderers, and the CPU row the same order as its `%cpu`. Metal's
VRAM is `MTLDevice.currentAllocatedSize`, 31 MiB, and MoltenVK's 36 to 42.
On both laptops' Windows (the same day, each renderer on each GPU,
Windows' own counters of the same process beside it): the RAM row within
half a MiB of the working set; Direct3D 12's VRAM, `QueryVideoMemoryInfo`'s
local group, within 1.4 MiB of the dedicated counter on NVIDIA and of
the shared one on Intel, whose UMA "local" group is its share of system
memory; Vulkan's, the memory budget's heap usage, within 1.4 to 2.8 MiB of
it on the GPU's own swapchain (aspire). The CPU row moves in steps
of some 1.6%, the process times' 15.6 ms tick over the second it is measured
over, and averages to `Get-Process`'s.

| Option | Effect |
|---|---|
| `--no-late-latch` | sample each frame's state at the top of its turn |
| `--late-latch=<ms>` | hold the delay at `<ms>` rather than sizing it per frame |
| `--scale=<n>` | run at surface scale `<n>`, 1 to 8, instead of the desktop's |
| `--colour=<space>` | present in `srgb` (the default), `linear` or `pq` where the output offers it; a request, where `FNL_COLOR` in the environment names one that is taken or fails |
| `--gpu=<n>` | run on device `<n>`, one-based over the devices that can present, in the order the driver enumerates them — the numbering the startup log prints |
| `--gpu=<name>` | the same by any part of the device's name, letter case aside (`--gpu=intel`); `FNL_GPU` in the environment is read the same way by every program of the library's |
| `--layout=<spec>` | on KMS, type through this layout instead of the console's: `de(nodeadkeys)`, `de,us` for two groups, the XKB options after a space; `FNL_KMS_LAYOUT` in the environment is the same, and is KMS's alone — see *KMS: no window server* |
| `--gpu-driver=<d>` | on KMS, offer a move of an NVIDIA GPU between nouveau and NVIDIA's driver with the window open, an entry in the GPU box for each renderer; `nouveau` or `nvidia` binds that one before the first frame, `switch` leaves it as it is; `FNL_GPU_DRIVER` in the environment is the same — see *Another kernel driver, with the window open* |
| `--gpu-rank=<r>` | the GPU box ranked by each entry's measured frame rate, kept in the user's cache, best first, every start opened on the first, and measured only where it is asked for; `calibrate` measures every entry on this display, as the box's last row does, `keep` uses it and never measures, `order` orders the box by it and starts as without, `off` uses none; `FNL_GPU_RANK` in the environment is the same — see *Ranked by measured frame rate* |
| `--transition=<ms>` | how long the first frames after a move to another GPU, renderer or kernel driver dissolve from the last frame before it; the library's own is 250, and 0 is a cut — see *The veil, and what the screen shows across a move* |
| `--custom-titlebar` | draw the titlebar in the testbed instead of the library — see *Replacing the titlebar* |
| `--bare-titlebar` | the library's bar with none of its own controls in it (`FnlInitDesc::no_titlebar_controls`) |
| `--app-id=<id>`, `--app-name=<name>` | the program's identity to the desktop and the name to show (`FnlInitDesc::app_id`, `::app_name`) |
| `--second-window` | a second window on the same host, which `F10` shows and hides and `F12` changes |
| `--every-output` | a window on every output the first can be moved to and on each plugged in later, each its own picture and mode; `F10` hides and shows them all |
| `--view=<v>` | the other windows' picture from the start: `own`, `join` or `mirror`, as `F12` cycles it; `own-pattern`, `own` with the pattern in place of the cube |
| `--width=<pt>` | open at this presentable width in points, 320 to 7680 |
| `--fps=<n>` | hold the window to `<n>` presents a second, 1 to 1000, sleeping out the rest of each frame |
| `--freeze` | draw the scene at a fixed clock while the library's runs, so that the antialiasing modes frame one pose |
| `--shapes` | the shapes panel on from the first frame, where `O` toggles it |
| `--cursor-image` | the pointer over the scene as a picture of the program's; stderr says whether the backend shows it |
| `--frame-times` | where each frame's wall clock went, a line each half second on stderr |
| `--vsync` | present with vsync; off, capped at 360 fps, is the default, and `FNL_VSYNC=1` in the environment does the same for any program (*Vsync and present modes*) |
| `--no-vsync` | draw flat out, for measuring: no vsync and no cap, `FNL_VSYNC=0 FNL_MAX_FPS=0` for any program (*Vsync and present modes*) |
| `--echo-events` | print every event the library delivers, for a test harness — the library's own echo, which `FNL_ECHO_EVENTS=1` switches on for any program built on it |
| `--text-input` | text entry on at startup: with `--echo-events` each character a key types is a line of its own, a held key repeats, and Escape no longer closes the window, so close it from the titlebar — see *Text entry* |
| `--footprint-log` | this process's CPU, RAM and VRAM, the metrics panel's figures, on stderr twice a second as `footprint: ...`, for a harness that cannot read the screen — see *The metrics panel*. It asks for cost sampling, which counts the frames the panel draws at rest |
| `--frame-cpu-log` | the per-frame CPU figure (`fnl_frame_cpu_ms()`) on stderr twice a second as `frame cpu: ...`, without asking for cost sampling: the panel's own figures at rest — see *The metrics panel* |
| `--frame-stats-log` | the frame loop's totals (`fnl_frame_stats()`) and the rows they are made of (`fnl_frame_samples()`) on stderr twice a second as `frame stats: ...`, with the two figures the means are kept from; turns frame-stats counting on — see *The metrics panel* |
| `--reserve-log` | `fnl_titlebar_reserve()`'s answer for a caller's run, with the window's width, on stderr twice a second as `reserve: ...` |
| `--bench`, `--bench-run`, `--bench-<key>=<value>`, `--bench-replay=<record>`, `--bench-list` | the benchmark mode — see *Benchmarking* |
| `--licence` | the Ubuntu Font Licence and copyright notice the baked glyphs are under (`--license` is accepted too) |
| `-h`, `--help` | usage |

### Benchmarking

`fenestal-dev pace` measures the library's floor; the testbed's benchmark mode
measures a frame with an application in it, under options every one of which
is written down, and writes one JSON document per run
(`testbed/bench*.c`; the plan and its later phases are
`docs/benchmark-mode.md`).

**Each window is a lifetime.** The setup panel, every run and the results
are each `fnl_init()` to `fnl_shutdown()`, because half the options are a
window's at birth -- its size, scale, vsync, backend, renderer and GPU --
and because a window that ran before carries its history into the next run:
a tuned pacing controller, a GPU ranking that has already moved it. A
repeat is a run again, in a window of its own, and the repeats of one start
share a `series` id.

**One table, four readers.** `BENCH_OPTIONS` is the command line
(`--bench-<key>=<value>`), the panel's rows, the record's `options` object
and what a replay reads back; precedence is the defaults, then the replay,
then the command line, then the panel. A record holds every option, so a
replayed one at its default counts as not given, as it was not in the run
the record is of: the panel shows it as a default, and a priority at its
default is not asked of a process already nicer, which the system refuses.
The testbed's own options that a row sets in another way (`--scale`,
`--gpu`, `--no-vsync` and the rest), those a run never reads (`--footprint-log`,
`--second-window`) and those that change it and have no row (`--app-id=`,
`--bare-titlebar`, `--echo-events`) are refused beside `--bench` (`CLASH`,
`main.c`): a record that did not say what it ran under would not be one.
`--gpu-rank=`, `--gpu-driver=` and `--layout=` are taken: each sets a variable
the record's `platform.env` holds. The exit status is the worst of every series
the program ran: 1 for a usage error, a run or a panel that could not start, a
panel whose loop failed or a record not written, else 2 for a run that did not
complete, else 0.

**What is measured, and where.** A run's clock is a thread of the
program's, as `pace.c`'s is: it holds the settle (4 s: the pacing's
controllers wait out sixty presents), the warm-up, the measure and the
cool-down, publishes the phase in an atomic, reads the process's CPU across
the measure's two edges, the run's being the difference in user and system
time, and ends the window with `fnl_quit()`. Everything else is measured
on the render thread, in the callbacks: an interval is the time between two
`on_overlay` calls, which is the frame loop as an application sees it, and
the scene's `on_record` and the bench's own `on_overlay` are timed around
themselves. Each interval-ms the frames drawn and their rate, the library's
own figures (`fnl_fps()`, the two frame costs, the input latency), the
process's CPU and resident set and the GPU memory are a row of the series.
Under `redraw=every-frame` the overlay asks for the next frame from inside
the frame (`fnl_invalidate()`), so the window never rests; `at-rest` asks
for none and reads the cost sampling's five frames a second.

**What makes a run invalid, and what is only noted.** A run is `invalid`,
with each reason named, when something changed what was being measured
under it during the warm-up or the measure: the focus lost, a resize, a
scale, a window state or an output that was not asked for, a monitor plugged in
or out, a move to another GPU, the antialiasing mode, the scene's resolution or
the output's colour changed, a device lost, the present mode changing, a gap of
more than three intervals between two rows, or the GPU ranking measuring the
devices (fenestal.h, `FnlInitDesc::gpu_name`) -- which the run waits out when it
starts during the settle, and restarts the settle after. Events dropped count
whenever they are, and the scene's motion toggled by `F2` from the window's
start, since the measure inherits it. A run that drew no frame or took no row
while measuring is `invalid` too. One that did not reach its end is `aborted`:
Escape, a closed window, or a frame loop that ended in an error, which its
reasons name. What is only noted: no input during the measure
(so no latency), GPU memory the system will not say, a vsync the
present mode does not show, asked on or off, a ranking waited out before the
settle, and a series that reached its cap (`BENCH_SAMPLES_MAX` values; the frame
loop's rows, twelve a frame, reach it after some 87,000 frames) or ran out of
memory, whose figures then cover only the measure's start.

**The record**, `fenestal-bench/1`: keys end in their unit, a metric is
`{"value": x}` or the seven-figure distribution `{n, mean, min, p50, p95,
p99, max}` (nearest rank, so every figure was measured), and unknown is
`null`, never 0. It goes to `$XDG_STATE_HOME/fenestal/bench` (or the
platform's state directory, or `--bench-out`), one line on stderr says
where, and `--bench-emit` writes it whole on stderr between marker lines,
which is how it comes home from a machine reached only by a shell -- the
harness reads stderr alone.

**The frame loop's own account** is the record's `metrics.library`: the
totals of `fnl_frame_stats()` read at the measure's two ends and divided by
the frames drawn between them -- pace, fence, acquire, record, submit,
present, rebuild and draw per frame, the GPU's time per timed frame, the
share of frames whose slot the GPU had finished, and the display's cycles
and misses where the window server invites frames (Wayland; `null`
elsewhere, which is not the same as none missed). `scene-motion` runs the
scene's clock (`fnl_set_scene_motion()`), so every frame records again
rather than replaying its recording.

**The machine's conditions are options too** (the Load page, `bench_load.c`):
threads of background CPU load, each busy for its duty of every 10 ms slot,
from the warm-up to the end of the cool-down; the CPUs and nice of that load;
and the CPUs and nice of the whole program, set on the main thread before
`fnl_init()` so that every thread the library starts inherits them. The
record's `conditions` object is what was got, read back -- a nice below the
process's wants a privilege a desktop session seldom has, and a refusal is a
note, not a failure -- as is a raised nice the run cannot set back after,
which the runs after it in the same process then keep. On schenker, flat out
on Xorg (1445 fps, p99 0.81 ms, 1 % low 1184 alone): eight threads of load on
its eight CPUs leave the rate at 1424 and take the tail to p99 2.91 ms and
a 1 % low of 317; the same load at nice 19 gives 1572, 0.87 ms and 571; and
the load on CPUs 0-3 with the program on 4-7 gives 1627, 0.68 ms and 1398 --
faster than with no load at all, the busy cores plausibly keeping the package
out of its deep idle states. A load is not only a cost, which is why it is an
option and not a fixture.

**Each system sets what it has.** Windows has a mask of CPUs and a
priority class for the process, and a mask and a priority level for a
thread: the nice an option holds is mapped onto the nearest of the five
classes (idle 19, below normal 10, normal 0, above normal -10, high -20;
not realtime, which wants the administrator and starves the window
server's own threads), and the record says the nice of what was got. A
thread may only go on CPUs its process may use, and Windows refuses the
rest where Linux, whose masks are each thread's, does not: the load on
CPUs 0-1 with the program on 2-7 is refused and noted there, on 2-3 it is
granted. macOS has a nice for the whole process and no affinity at all,
so the program's nice is set and the rest refused and noted; FreeBSD's `cpuset`
is not asked for, and the same holds there. What the record read back on
schenker under Windows is itself a finding: a program the agent's scheduled task
starts runs at below normal, nice 10, unless the run asks for another class.

**The driver drawing** is the record's `platform.driver`: Vulkan's
`VK_KHR_driver_properties` name and version text where the device lists
it (chained only then: a struct of an extension it lacks is invalid), the
API version and the PCI ids. Direct3D 12's is DXGI's: the adapter's
description, which names the device and not the driver ("NVIDIA GeForce
GTX 1050 Ti", "Microsoft Basic Render Driver" for WARP), the user-mode
driver's version (32.0.15.8278), which `CheckInterfaceSupport` answers for
`IDXGIDevice` alone, the highest feature level of 11_0 to 12_1 the device
reaches and the PCI ids. Metal's driver is the system's and has no version of
its own, so it is the device's name, macOS's version and build (26.7.1,
25G241), whether its GPU family is Metal 3's (else the common family 3), and
no PCI ids.

**What the bench costs the frame it measures.** Its `on_overlay` is
0.01 ms a frame on schenker, and the frame a row is taken in up to 0.5 ms
more.

**Each drawn frame's own phases** come from the library's ring
(`fnl_frame_samples()`): the frame loop keeps the last 1024 drawn frames'
pace, fence, acquire, record, submit, present, rebuild and draw, pushed with
the totals' publish so it costs no lock of its own, and the bench drains it
every measured frame. The record has the distribution of five of them in
`metrics.library` -- `frame_pace_ms`, `frame_acquire_ms`,
`frame_present_ms`, `frame_draw_ms` and `frame_gpu_ms`, the GPU's time
being a column of the ring's too -- and, with the `frames` option, every
row in `library_frames`. On schenker the rows were the measure's 300 frames with
contiguous indices and none lost, and their means are the totals' to the
microsecond. What the means hid: Xorg's present call is 4.1 ms on average
and up to 6.4, and KMS's 3.8 ms is in the acquire instead.

**The GPU's time is a column of the ring too** (`FnlFrameSample::gpu_ms`),
though every renderer reads its timestamps frames after it drew them:
each names the frame it timed as it writes the pair (`app_gpu_timed()`,
the frame's index) and hands that back with the time once read, and the
render thread folds the times read in a turn into the rows still in the
ring at that turn's publish. A row the GPU timed waits for its time once
it has been presented -- a frame drawn and not presented has no index of
its own -- and holds back the rows after it, so a caller still reads them
in the order drawn -- for `GPU_HOLD_FRAMES` frames drawn after it or
`GPU_HOLD_S` since its latch, the poll having read one two or three frames
later -- and the loop's end lets every row go. So the bench does not keep
a row by when it drained it: it counts the rows handed over, the lost
included, and keeps those whose place falls between the measure's two
readings of the totals (`FnlFrameStats::frames`), draining on through the
cool-down and once more after the loop, which keeps the rows' means the
totals'. On schenker every measured frame had its time, on Vulkan,
Direct3D 12 and Metal alike, and the rows' mean was the totals'
to the microsecond. The output's
refresh rate is `fnl_output_refresh_mhz()` and the record's
`platform.refresh_hz` -- on Win32 the display configuration's signal
(`QueryDisplayConfig`'s `vSyncFreq`, 60.02 Hz on both laptops), which the
frame loop paces on there as elsewhere until it has measured the
period.

**When a frame reached the screen** is the display's own stamp, where the
backend hears one (`fnl_frame_shown()`, a ring like the frames'): KMS's
page-flip event, which carries the flip's token out as its `user_data`
(`flip_token`) -- the frame's index is the `flip_index` of the window whose flip
has it, since a host with two windows has one event queue on the node and either
thread may read the completion: the read, and the look without waiting that
licenses it, are one thread's at a time (`ev_lock`), and the window is found in
the host's own flip list, not in the registry the main thread frees -- and back
with the kernel's timestamp, for the flips the library makes -- the copy path;
and Wayland's `wp_presentation`, a feedback asked for just before each present
so it rides on that commit, answered on the main thread, sixteen slots in the
backend's state and no allocation, and a present that never committed voiding
its slot, since its feedback would otherwise stamp the next commit's frame. Both
are kept on CLOCK_MONOTONIC alone, the frame clock's, so no clock is converted.
And X11's Present extension, whose completions the backend selects on its
window (`x11_present_open()`, encoded by hand, the Generic Event
Extension's version asked first as its events need): the graphics API
presents on a connection of its own -- Mesa's WSI, by
PresentPixmap -- with that connection's serials, which count each swapchain's
presents from 1. So each frame is queued at `frame_request()` with its number
among its swapchain's (`present_ord`) and taken back by `frame_cancel()`, and a
completion is the queued frame of its serial's number, the frames ahead of it
never sent; a presenter that counts some other way is answered oldest first. The
queue goes with its swapchain; a skipped present stamps nothing, and a driver
that presents some other way answers none, the queue then letting its oldest go
at sixteen. The stamp is the server's `ust`, CLOCK_MONOTONIC's microseconds on
Linux, and the backend keeps each frame's push time beside it, since a present
the server carries out at once (vsync off, Mesa's `vblank_mode=0`, XWayland's
flip for a window resting between frames) completes with the vertical blank
before it, which read as every frame on the screen a millisecond before its
latch. With vsync off such a frame tears on and is stamped nothing; with vsync
on it is taken to go up at the first refresh after its present, where the period
is known, and that is its stamp.

**And where the driver or the system says so instead.** Vulkan's own
display path on KMS, whose flips Mesa makes, by `VK_EXT_present_timing`:
the KMS bridge asks for it (`VkBridge::driver_stamps`), the device
enables it with `present_id2` and `calibrated_timestamps` where it has all
three (Mesa 26.2's Intel driver does; NVIDIA's 580 has none), the
swapchain is made with it where the surface reports the first pixel out,
and each present the caller counts asks when its first pixel went out,
read back without waiting a frame later. Mesa's display path lists no
CLOCK_MONOTONIC domain, only the present stage's own clock, so that is
calibrated onto CLOCK_MONOTONIC by `vkGetCalibratedTimestampsKHR` at the
swapchain and again each second (`TIMING_CALIBRATE_S`). On schenker's
HD 630: every frame stamped, 16.661 ms apart on a 60.020 Hz panel, 20.7
ms from latch to screen with a 1.1 ms spread -- Mesa's display path keeps
a frame queued, where the copy path's own flips show one 6.5 ms after
its latch. Win32 by DXGI's frame statistics, Direct3D 12's: each
present's number (`GetLastPresentCount`) is
named with the frame's index, and each frame the newest number shown is
stamped with its vertical blank's QPC time, now_seconds()'s clock there
(`app_present_numbered()` and `app_present_number_shown()`, core's, which name
no API). Only the last frame shown is said, so a frame that came and went
between two looks has none; Direct3D 12's statistics are not asked while its
shown waiter asks them. A stamp from before its present is dropped here too:
WARP in the Windows 11 guest stamped frames minutes before they were drawn, and
its records have none. Metal by each drawable's presented time, whose handler
runs on a thread of Metal's and can outlive the App: it reaches no App,
only a box the blocks keep alive, which the render thread empties into
the ring once a frame; its clock, CACurrentMediaTime()'s, stops while the
machine sleeps, so it is moved onto CLOCK_MONOTONIC by the two read
together. Vulkan on the Mac by `VK_GOOGLE_display_timing`, the older
extension, which MoltenVK takes from the same drawables: it names no
clock, so the bridge that knows whose driver it is converts
(`VkBridge::driver_clock`; MoltenVK's is `mach_absolute_time()`'s, moved
onto CLOCK_MONOTONIC as Metal's is), and it is asked for only where
`VK_EXT_present_timing`, which names its clock, is not to be had. A
Vulkan swapchain of Windows' own says nothing: NVIDIA's 582.78 and
Intel's drivers there offer neither extension, only `VK_KHR_present_id`
and calibrated timestamps. So a Vulkan round on Windows has no stamps;
Direct3D 12's on the same window has.

| latch to screen p50, 60 Hz | |
|---|---|
| Win32, Direct3D 12, the four laptop GPUs | 19.8-20.3 ms |
| Win32, Direct3D 12, aspire's HD 530 in a window, its own swapchain | 36.9 ms |
| macOS, Metal, schenker (HD 630), three drawables | 69.4-70.2 ms |
| macOS, Metal, schenker (HD 630), two (`MT_DRAWABLES`, 2026-12-02) | 35.9-52.6 ms |
| macOS, Vulkan on MoltenVK, schenker (HD 630) | 65.0 ms |

**Direct3D 12's frames waited a refresh in the library, and wait one in
DWM where it composes them.** With vsync on its swapchain is made without
`ALLOW_TEARING` (`d3d_swapchain_flags()`; a live `fnl_set_vsync()` makes the
swapchain again, `d3d_swapchain_remake()`): the flag, there for vsync off, cost
aspire's 960M a refresh, 53.1-53.2 ms against 36.4 in two runs each, and changed
nothing elsewhere. PresentMon 2.6.0's trace (2026-10-30, eight seconds of the
bench each, the program alone) showed every path presenting about 0.3 ms after a
refresh, its GPU done 1 to 4 ms later, and Direct3D 12's frame shown a refresh
after a D3D11 swapchain's in the same mode -- through a D3D11 swapchain of its
own as well, so not Windows' present. It was the frame-latency object a count
ahead: the wait the first frame skips was taken back by a poll that comes
before the count does, every time, so two frames stood queued for the
window's life (`d3d_draw_frame()`, the take-back). One count taken once
took the refresh off on the 960M (36.4 to 19.8 ms); the take-back waits
now. The other refresh was DWM composing what it could have flipped, and
the cause was the library's again: a window's buffers are larger than the
window while its size changes (*A swapchain larger than the window*), and
on Win32 they stayed so. Windows flips onto a plane only a buffer the
window's size, fullscreen as well as in a window, and composes the rest:

| latch to screen p50, 60 Hz, vsync on | buffers larger | the window's size |
|---|---|---|
| Direct3D 12, HD 630, windowed | 36.8 ms, composed | 20.2 ms, flipped |
| Direct3D 12, HD 630, fullscreen | 36.8 ms, composed | 20.2 ms, flipped |
| Direct3D 12, 1050 Ti | 36.3 ms, composed | 19.8 ms, flipped |
| Direct3D 12, HD 530, fullscreen | 36.8 ms, composed | 20.3 ms, flipped |

So a window at rest gets buffers its own size (`app_buffer_at_rest()`):
half a second after its size last changed the loop rebuilds once, and a
drag still finds room in larger ones. Fullscreen had them larger for a
second reason: the output a window has is the work area on Win32, which a
fullscreen window is taller than, and it was rounded past itself; and a
window made fullscreen before Windows has said what the output is, as the
bench's is, had them rounded with no output at all. Every way here is 19.8
to 20.3 ms now, windowed and fullscreen, but one: Direct3D 12 in a window
on aspire's HD 530, composed with buffers the window's size, 36.9 ms,
where Direct3D 12 fullscreen is flipped without one. It is not the
format nor the buffer count: B8G8R8A8 in R8G8B8A8's place and two
buffers in three's, alone and together and with buffers the window's
size, were composed too. It is the driver's model: the HD 530's is
WDDM 2.1 on 31.0.101.2111 and on .2115, the last build Intel lists for
the 6th generation (installed on aspire, 2026-10-30: composed still),
where schenker's HD 630 is WDDM 3.1 and flips Direct3D 12 in a window.
Nothing of the library's swapchain decides it. Nothing was hybrid, the
copy between adapters PresentMon looks for.

**Where DWM composes it, Direct3D 12 keeps its own swapchain.** Nothing
tells before the first frames whether a window will be composed -- a
Direct3D 12 swapchain has no `IDXGISwapChainMedia` to ask -- and no
Direct3D 11 swapchain is offered any more (*Windows: no Direct3D 11
bridge*): the HD 530's window stays composed at 36.9 ms from latch to
screen, where a Direct3D 11 swapchain on the adapter was measured at
20.2. DXGI's statistics remain the frame-shown stamps' source
(`fnl_frame_shown()`), read whatever DWM does with the window. On
macOS, the pointer moved through the measure: 70.7 ms from the library's
read to the screen and 77.6 from the input.

The record joins the stamps on the frame's index: the
display's own cadence (`shown_interval_ms`), a frame's age on the screen
from its latch (`latch_to_shown_ms`), and an input's from when the library
read it (`input.read_to_shown_ms`) and from when it happened
(`input.to_shown_ms`, from `FnlEvent::input_age`). On schenker, the
1050 Ti, 60 Hz, pointer motion through the measure at 100 Hz:

| | frame on screen p50 | read to screen p50 / p95 |
|---|---|---|
| KMS, Vulkan copy path | 6.5 ms | 13.0 / 20.5 ms |
| weston, Vulkan | 13.7 ms | 18.7 / 25.7 ms |

And X11, Intel's GPU (2026-10-29): schenker's Xorg, shown interval p50
16.661 ms, p99 16.674, latch to screen 53.6 ms with Vulkan, whose Mesa
X11 WSI holds three frames ahead of the screen; this desk's XWayland,
Vulkan, 16.667 and 54.0.

**So on X11 a frame is held until the one before it is on the screen.**
Ahead of its latch, until the window server has answered for the last
frame presented -- the Present completion the backend pairs with it,
handed to core (`app_frame_answered()`) and waited on there
(`display_hold()`, where `FnlBackendVtbl::display_waits`: X11's alone) --
so it is latched, drawn and presented in the refresh that follows. Latch
to screen p50, every figure at 60 fps (2026-10-29): schenker's Xorg,
Intel's GPU, 53.7 ms as it was and 16.4 so;
NVIDIA's own driver 36.3 and 16.5; this desk's XWayland 54.0 and 16.5. Held
first by `VK_KHR_present_wait` on the last present, a frame or two
deep -- 33.1 ms with two let wait, 16.5 with one, and fullscreen with MSAA
at 3840x2160 on the RX 590 16.5 -- and left: asked every frame, Mesa's X11
WSI stalled the loop under ThreadSanitizer, the window lost in nine
rounds of ten, three of three passing with the hold off; and NVIDIA's
driver offers no such wait. The server's own answer is any renderer's,
and three rounds of three pass on it. The wait is bounded at a period for
each frame still owed and half a period more, to a tenth of a second: at
a period and a half, XWayland's hold began with three frames waiting,
each wait ran out before the last was shown, and the queue was never
drained, 47 ms; and a wait that runs out stops the hold until an answer
comes, so a server that answers nothing costs one. One frame let wait
leaves a frame no overlap with the one before, so one whose work outruns
the refresh would miss every other where a frame more would have kept
the rate; two waits in a row over `LATE_MISS_FACTOR` of the period are
taken for that, and two frames are let wait for two seconds, the gap
doubling after each try that misses again, to 64. Shown keeping the rate
on schenker's Xorg (2026-10-30, the HD 630, Vulkan, fullscreen with MSAA
and the scene moving, 6.5 ms of GPU a frame) under a fixed late-latch
hold of 12 ms, so 18.5 ms from latch to the frame done: 59.6 fps, every
shown frame 16.661 ms apart (p99 16.676), 21.2 ms from latch to screen --
two frames in flight, where one would have made every other refresh; the
1 % low of 34 is the tries at one frame, each a refresh missed. At a
16 ms hold the latch itself reaches into the next refresh and frames miss
(shown p99 33.3 ms). A late-latch hold of 14 ms fixed came to 2.3 ms from
latch to screen at 60 fps on a light frame: the hold is waiting, not
work. The period sample counts the wait
(`App::display_block`), or the period would read short with the acquire
no longer blocking; the parts line prints it as a part of its own. The slack the
controller measures counts that wait too (`late_latch_slack()` is given
`display_block + present_block`): with the acquire no longer blocking, the
present's block alone read near zero, the hold never started, and the
X11 figure stayed at `hold 0.00`. Not while rebuilds keep arriving
(`PACE_HOLDOVER`): a drag is held to the size handshake already, and the frame
between two sizes waiting for the one before cost this desk's XWayland its
border row, 44 fps where the shown waiter had made it 59; skipped there, 60 --
figures of the sweep's old count, which averaged lines picked by position;
counted over the press (2026-10-31), as `pace_sweep.c` counts (`frames_line()`),
the row reads 52 to 57.

**And on KMS's display path, by the driver's wait for the present.** There
the late latch held its 11.9 ms and the acquire after it still blocked
4.1: Mesa's display WSI kept one frame queued, and a frame waited a whole
refresh behind it. No window server answers there -- the flips are Mesa's,
read on its own thread from the descriptor the backend lends it, and a flip
event the backend took off that queue would be one Mesa never sees (*KMS: no
window server*) -- so the hold asks the renderer (`FnlRendererVtbl::shown_wait`)
wherever the backend gives no answers and frames are not invited, and Vulkan
answers on a display surface alone, by `vkWaitForPresentKHR` on its last
present. Mesa's display WSI completes that wait in its page flip's handler
(`wsi_display_present_complete()`, read on Mesa's main, 2026-12-04), so it
returns as the frame goes on the screen. Not on X11's surface, for the
stall above, nor on Win32's or the Mac's until measured there; and a wait
that runs out (100 ms, `DISPLAY_WAIT_MAX_S`) stops the hold on that
swapchain, with one line (`shown-wait-timeout` forces it). Measured on
elitebook (2026-12-04, RADV on a Radeon 760M, its panel at 1920x1200 and
60 Hz, `bench_sweep.c --hands`, three runs each, figures ± their spread):

| elitebook | latch→shown | read→shown | 1% low | acquire ms |
|---|---|---|---|---|
| X11, no manager | 4.5 ± 0.0 | 11.1 ± 0.1 | 55 | 0.04 |
| weston | 11.8 ± 0.1 | -- | 49 ± 3 | |
| KMS, vsync on, before | 20.8 ± 0.0 | 23.0 ± 0.0 | 57 | 4.07 |
| KMS, vsync on, held | 4.8 ± 0.0 | 11.3 ± 0.2 | 56 | 0.04 |
| KMS, vsync off, before | 32.8 ± 0.0 | 22.9 ± 0.2 | 57 | 16.14 |
| KMS, vsync off, held | 4.8 ± 0.0 | 11.4 ± 0.1 | 56 | 0.04 |

60 fps throughout, p99 17.4 to 17.7 ms, 4.9% of a core either way. The
vsync off rows are the second half (*Vsync off is FIFO on the display
path*): a FIFO the caller did not ask for was paced as no vsync at all.

From the input itself, weston and Vulkan again (2026-10-29): 24.5 / 30.1
ms, against 19.0 / 24.5 from the read in the same run -- 5.5 ms of
weston's delivery, which the read could not see.

**An event says how old its input is.** `FnlEvent::input_age` is how long
before the event's `time` the oldest input it carries happened: the
device's own stamp where the library shares its clock (*Input latency*),
0 where it does not, and 0 for what no hand did. An age and not a time,
and a float: it sits in the four bytes of padding after `type` on every
64-bit target, so `FnlEvent` keeps its size, which is the contract with a
caller's storage -- a double after the union would have grown it to 56
and wanted the minor bumped. An age is under `INPUT_AGE_MAX`, a second,
where a float's step is about a tenth of a microsecond.

weston's compositor frame is the refresh it adds. The stamps also say what
the callbacks' intervals smooth: Vulkan on weston misses a vblank now and
then (shown interval p99 33.3 ms), and every stamp was at a vblank.

**The tools around the record** are `tools/bench/schema.json`, the
record's definition, which `tools/drive/benchcheck.c` enforces with a validator
of the dozen keywords it uses (no dependency, one definition); and
`tools/drive/bench_report.c`, which reads a directory of records into a table a
row a series, mean and standard deviation over its complete runs, a run of one
marked an indication, and with `--html` a page of the same with its charts drawn
as SVG by the report, nothing loaded. `tools/drive/bench_sweep.c` runs the mode
in an environment as a round starts a program (`env_start()`) and keeps what
comes back -- on a laptop or the Mac through the agent, which relays stderr home
-- writing the tree's commit into the record (`run.commit`, `run.dirty`), which
the program cannot know. Its `--hands` move the pointer round a small circle
over the window through each measure, found by the bench's two flushed lines
around it (`bench: measuring`, `bench: measured`; Windows' C runtime buffers a
stderr that is a pipe, and the line came home after the measure): uinput on the
bare machines, the agents' motion on Windows and the Mac, with no hands on this
desk, whose portal reaches whatever is focused. `--sizes` runs an environment
once a presented area -- asked for in points and, on KMS, as a display mode, its
window being its output -- and `bench_report.c --fit` fits a frame's cost
against the area it drew: the fixed milliseconds at no pixels and the
milliseconds a megapixel adds, which one size cannot separate. A key added after
the first records is never required, which is the schema's additive rule applied
to the past: the records phase 1 made pass the check that phase 4 wrote.

**The panel is the mouse's through `fnl_claim()`** (*Replacing the
titlebar*): it claims its rectangle every frame, so a press on it is the
panel's and the scene around it still captures on a click. It keeps the
height of its longest page, so the buttons stay put as the page changes.
Every control has a key as well (Tab, the arrows, Enter, F5; R, B and Q on
the results), which is how a harness that cannot see works it. On Windows
(schenker, Direct3D 12) and macOS (Metal) a press on the panel is a
button event and no capture, and one on the scene beside it captures, as
on Linux: Win32's hit test answers the claim as client area. On macOS
the first click into a window that is not active, another program
frontmost, reaches the panel as well (`acceptsFirstMouse`, true outside
the content zone), and on the scene only activates the window.

First runs, on schenker booted from its stick (i7-7700HQ, GTX
1050 Ti and HD 630), 5 s measures, the testbed's scene: Xorg with no
window manager, Vulkan on the 1050 Ti, 60.0 fps, intervals p50 16.67 ms and
p99 17.0 ms; weston the same, p99 16.9 ms; KMS on the HD 630, p99 16.9 ms;
Xorg with vsync off 1436 fps on `IMMEDIATE`, intervals p50 0.69 ms; KMS with
vsync off stays on `FIFO`, which the record notes. The first run named a
renderer under a GPU ranking and found the ranking moving the window to
another renderer's entry (*Ranked by measured frame rate*: the name now
narrows the move).

### Opening a window

`fenestal-dev open [<lifetimes>]` (`tools/drive/open.c`) times `fnl_init()`,
the run to the second frame -- the first is out by then -- and
`fnl_shutdown()`, once for each of a process's lifetimes. The first is the
cold one, which loads the loaders and drivers and keeps them for the rest;
the later ones are what a GPU move or a device rebuild pays. It runs under
`tools/probe/bare_run.c` and `native_run.c`, and over ssh on a Mac. What
the frame costs once the window is up is the benchmark mode's; this is the
other half, and the one a program's user waits for. Measured 2026-11-27 on
schenker, 1280x720 points, release.

**Direct3D 12 asked the same adapter three times.** `choose_adapter()`
walked the adapters and made a device on each to see if it was one
(`D3D12CreateDevice` with no output), then `adapter_draws()` made the same
call again, and `high_performance_luid()` made a third on the adapters in
Windows' ranking. On the GTX 1050 Ti each is 120 ms: NVIDIA's driver loads
and goes with it, and a hybrid laptop's dGPU is woken for each. Of a warm
open of 509 ms on the Intel GPU, 440 was that walk. Now each adapter is
asked once, the ranking is read off `EnumAdapterByGpuPreference` without a
device (`preference_order()`), and the best-ranked adapter that drew
replaces the first, which is the same pick. **Keeping the probe's device
for the pick is slower:** a device that exists costs 310 ms on that GPU
against 120 for the level check, so the walk asks for none and the renderer
makes its own for the adapter it chose. Warm, a window to its first frame:
Intel 516 to 233 ms, NVIDIA about 1000 (it alternates between 660 and 1050,
the dGPU's power state between lifetimes) to 535.

**A swapchain is made at its buffers' size.** `CreateSwapChainForHwnd` took
0 x 0, the window's, and `d3d_window_images()` then resized it to
`app_buffer_room()`'s -- some 20 ms on Intel's driver, at every open, for
buffers the swapchain had just made. `swapchain_create()` now asks for the
size the images want (`d3d_window_buffer()`), and the first
`d3d_window_images()` skips the resize when the two agree.

**The overlay's states are built side by side.** A cold shader cache is 10
to 60 ms a state (MLAA's the longest) and 120 ms for the eight on Intel;
the states read their arguments and nothing else, and a device is
free-threaded, so seven go to threads and the eighth is the caller's.
Metal does the same for its twelve MSL stages and then its eight states
(`mt_functions_warm()`); a first launch there went from 170 to 147 ms.

**What is left, and not the library's.** The first lifetime on Windows is
1.1 s (Intel) to 1.4 s (NVIDIA) for Direct3D 12 and 1.2 to 0.8 s for
Vulkan: the drivers' first load, which the NVIDIA one pays again whenever
the dGPU has been powered down since its last window. Vulkan on the NVIDIA
GPU is 500 ms in `vkCreateDevice`; Vulkan's shutdown on Windows is 66 ms
of `vkDestroyInstance`, the loader letting go of the driver. On macOS
the first launch of a copied `libMoltenVK.dylib` is 4 s, once, in the
system's assessment of the new file, and not repeated for the same file.

**Ordering.** The glyph table's decode (5 ms) ran before the loader's
scan was started; it now follows it, so the two overlap: Linux's cold open
is 15 to 20 ms shorter (Intel 104 to 87 ms, NVIDIA 145 to 132), the warm
ones unchanged.

**KMS opened every node of /dev/input, and closed them one at a time.** The
window's open scans the device directory, and it opened, classified and closed
each node -- including the sound card's jack nodes, which report `EV_SYN` and
`EV_SND` and can be no keyboard, mouse, pad or tablet `device_kind()` names.
Opening one loads its driver and closing one unloads it: 4 to 8 ms each on
schenker, ten of them. The kernel's own record of a device,
`/sys/class/input/<node>/device/capabilities/ev`, is the bit set
`EVIOCGBIT(0)` answers, so a node reporting none of `EV_KEY`, `EV_REL` and
`EV_ABS` is now left unopened -- a proof and not a guess, as `device_kind()`
gave those a kind of zero anyway (a node the kernel keeps no attributes for
is opened as before). Twenty-four nodes became twelve. The whole of
`device_kind()`'s answer is in sysfs too -- `capabilities/key`, `rel`, `abs`
and `properties` beside `ev` -- so it is now asked there first
(`input_sysfs_kind()`), and a node with keys but no letters is left unopened
as well: on elitebook the rfkill and Video Bus nodes, 5.5 and 7.2 ms to close,
and the four nodes opened are the four read. A 32-bit program on a 64-bit
kernel would read the kernel's words in halves, so it opens every node.
The window's exit closed the rest one after another, and that is a probe
of each device in turn: twelve of them from three threads and the closing
one at once (`inputs_close_begin()`), which is a few of those 4 to 8 ms a thread
instead of their sum. Warm open 230 to 129 ms, shutdown 166 to 100 ms; the
cold open 275 to 157.

**The exit made a frame nobody would see.** On the display path the
swapchain's destroy put a frame of the backend's own on the output
(`kms_scanout_take()`), so that the plane would not be left showing a
framebuffer about to be removed -- and `kms_window_close()` restored the
console's own CRTC a few milliseconds later, over it. At the last window's
teardown, where the console's saved CRTC is a framebuffer and a mode of its own
(`crtc_restorable()`), the console is now what the output is given there
(`crtcs_restore()`), and the frame is not made, which is 32 ms of dumb buffers,
their clearing and a blocking commit; a dark output keeps it. What is left of
the exit is the driver's: `vkDestroySwapchainKHR` 33 ms on Mesa's display WSI,
`vkDestroySurfaceKHR` 12, the console's restore one vblank (17), and the
`vkDestroyInstance` that lets the loader go -- measured, not avoided.

**The display path's hold is the driver's wait for the present.** Its
present does not block (Mesa's display WSI returns once the flip is issued),
so the frame's state was latched a period before it was shown. An earlier try
fed the hold the *shown* stamps -- publishing `app_frame_answered()` from
`app_frame_shown()` and declaring `display_waits` -- and moved the wait from
the acquire to the hold with nothing gained end to end (read-to-shown 22.7 ms
against 23.2); a swapchain of 3 or 4 images instead of 2 was ignored by Mesa.
What does gain is the frame held until `vkWaitForPresentKHR` says the one
before it is on the screen (`FnlRendererVtbl::shown_wait`), and a FIFO the
caller did not ask for paced as one it did: read-to-shown 23.0 to 11.3 ms on
elitebook, latch-to-shown 20.8 to 4.8 (*So on X11 a frame is held*, its KMS
table).

**What is left of KMS's open and exit is amdgpu's plane change.** On elitebook
(2026-12-04, RADV, its panel at 1920x1200) the open's init went from 43 to 24
ms and the first frame still arrives about 50 ms after the call; the exit stays
99 to 149 ms. The console's frame and Mesa's are the same mode -- the restore is
a plane update, not a mode set, by the saved and live mode compared -- and yet
the blocking commit between them takes 49 ms each way, three refreshes, a
linear framebuffer for a tiled one. Made `NONBLOCK`, the restore returned in 15
ms and the exit took as long: the next commit waited for it. The panel has no
self-refresh (`psr_capability`, `replay_capability`: no sink support), so that
is not the three refreshes. Measured and left: the open and the exit wait on
the driver there, and what this library does before them is now quicker than
that wait rather than part of it.

On i915 the same changes took aspire's init (HD 530, 2026-12-04) from 304 to
329 ms down to 104 to 111, and schenker's (HD 630) from 109 to 122 down to
102 to 106; its exit went from 115 to 149 ms to 94 to 128. Both are counted
in refreshes there: the first frame is shown 133.4 ms after the call nearly
every time, eight refreshes at 60 Hz, before and after, and the exit is 78,
94, 111 or 128 ms. The init is the loader's warm-up on its thread
(`prewarm_main()`) with the drivers it loads, NVIDIA's among them, which the
main thread waits out. The devices' opens run beside it: schenker's USB
mouse takes 50 ms to open (usbhid wakes it), and a run with no input scan
at all had the same init, so they are not moved off the open. Each evdev
close is a grace period in the kernel's release (4 to 12 ms), which is why
`inputs_close_begin()` closes them side by side.

**The Vulkan pipelines are built side by side** (`build_pipelines()`), as
Direct3D 12's states are. The library's nine -- the overlay's, the text's and
the scene target's -- were made one after another as the device was built,
which is where a cold cache pays for their shaders: on KMS (2026-12-04,
release) 71 ms on schenker's HD 630 and 179 on its GTX 1050 Ti with no
shader cache, and on fpbox's lavapipe, which compiles them at every open
whatever its cache holds, 99 ms, MLAA's two 32 of it. Each builder now asks
for its pipelines into a batch, built at the end on a thread each, the first
on the caller's: a creation is free-threaded against one device and one
cache. fpbox's init went from 296 to 262 ms cold and from 238 to 196 warm,
schenker's cold one from 182 to 164 ms on Intel and from 310 to 171 on
NVIDIA; with a warm cache a GPU's driver compiles nothing there, and the
warm opens and the Pi's are as they were.

**The copy path's readback is made by the first frame that reads back**
(`ensure_readback()`). Where the device writes the scanout itself, nothing
reads the readback buffers but a snapshot or a frame whose direct copy was
given up, and they were made with every swapchain of the copy path: the Pi's
warm open went from 167 to 134 ms to its second frame, its init from 128 to
97, and its exit from 73 to 57. One is made before its frame's fence is
reset, which a drain would otherwise wait on for good.
`FNL_FAULT=kms-scan-refused` refuses the direct copy at a frame, the path
that now makes one: under the gc tree and the validation layer on the Pi
and fpbox, one line, then every frame read back, and nothing said.

**What is left of the open is the loader's and the drivers'.** The Vulkan
loader opens every installed driver at the first enumeration and keeps them:
on schenker 86 to 127 ms, NVIDIA's 86 to 104 of it, Intel's 4, hasvk's 6,
lavapipe's 13 and nouveau's 5 or 6 (`VK_LOADER_DRIVERS_DISABLE`, strace's
times), which the prewarm thread already runs beside the open and which only
the user's installation can make shorter. On FreeBSD a `dlopen` on that
thread holds rtld's lock, and the main thread's first call of a lazily bound
function waits for it; on fpbox the prewarm, lavapipe's LLVM, is the open's
longest part anyway. The output the window opens on is probed afresh
(`card_read_outputs()`), an EDID read, 41 ms of fpbox's open: left, as the
modes the window opens at are then the monitor's as it is, not as the last
hotplug found it.

**The exit wrote a cache it had read, and waited on the console.** On KMS
(2026-12-04, release, `fenestal-dev open`, four lifetimes each) the pipeline
cache was written at every exit, 25 to 125 ms of it on schenker: ANV lays its
entries out in another order each run, so the blob read and the blob kept
never compared equal (*The pipeline cache is persisted*). And the last
window's close set the console back by a blocking commit behind the
pointer's: the focus's move had taken the pointer off the cursor plane by a
commit of its own, NONBLOCK on the copy path, which left the CRTC busy, and
the restore waited a vblank behind it -- 33 ms of schenker's exit and 31 of
fpbox's. The console is now the close's first act (`console_back()`): the
pointer's mover stopped, the cursor plane emptied in the restore's own
commit (`KMS_COMMIT_NO_CURSOR`), and the commit not waited for, nothing of
the program's following it on the CRTC. A pointer that commit cannot take
-- vc4 lists no cursor plane in its atomic properties, and the legacy ioctl
put it there -- is taken off first, which leaves nothing pending; taken off
after the restore it waited out the restore's vblank and one of its own, 19
to 33 ms on the Pi. On the display path the restore is made as the
swapchain goes (`kms_scanout_take()`) and still waited for: Mesa's last flip
is pending there, and a commit that did not wait would be refused for it
(`EBUSY`) and wait all the same. Made as the copy path's swapchain goes too,
it waited in the same way for the backend's last flip -- 23 ms of the Pi's
exit and 11 of schenker's, the time the close no longer took -- and was not
kept. The
card's last close is the kernel's own restore of its console and a vblank,
16 to 24 ms, and the input devices now close on their threads while this
one lets the card go (`inputs_close_begin()`), where they were closed after
it. The exit, before and now (ms):

| | vsync | before | now |
|---|---|---|---|
| schenker HD 630 | on, the display path | 82 to 99 | 64 to 93 |
| | off | 78 | 45 to 48 |
| schenker GTX 1050 Ti | on | 67 to 83 | 50 to 58 |
| fpbox lavapipe | off | 61 | 42 to 45 |
| Pi 4 V3D | on, the display path | 63 to 80 | 63 to 80 |
| | off | 57 | 56 |

fpbox's with vsync is 33 ms, and schenker's GTX 1050 Ti's without 47 to 54.
What is left on the display path is the driver's: Mesa's swapchain destroy,
33 ms on schenker's HD 630 and 37 on the Pi, and the restore waited for
behind its last flip; on the Pi, which moves in whole refreshes, V3D's
teardown and the card's close are the rest.

**Not a bottleneck, measured.** A frame in steady state is at its floor: the
desk's is 0.12 ms of CPU a frame with 0.04 in the library's own record, and
a profile of it is RADV. Intel's HD 630 draws the library alone (no scene,
the pace instrument, 1280x720) in 0.22 ms of GPU, which is the window's
clear and the bar, a bandwidth cost. The Mac's `gpu span` reads 0.49 ms
there with vsync on and 2.4 flat out, because the span then includes
WindowServer's compositing of the frames before it: a figure to read at
vsync only.

## Source layout

```
include/fenestal/fenestal.h    the installed header: the whole portable surface
include/fenestal/fnl_vulkan.h  the Vulkan interop: what a caller records into
include/fenestal/fnl_d3d12.h   the Direct3D 12 interop
include/fenestal/fnl_metal.h   the Metal interop

src/core/      every platform's. Names no window server and no graphics API,
               which tools/check-layering.c checks rather than asserts, with
               no file excused: each backend's and each renderer's state is
               behind an opaque pointer of App's (backend_state,
               renderer_state).
  app.h          private state + the interface between translation units
  compiler.h     what GCC, Clang and MSVC disagree about
  thread.h       mutex, condvar with a bounded wait, one thread, the clock
  backend.h      the backend seam: what the core asks of a window server,
                 and the entries a backend with nothing to do there may name
  renderer.h     the renderer seam: what the core asks of a graphics API
  app.c          library lifetime: fnl_init/run/shutdown, the key bindings,
                 and what every backend publishes the same way -- size, focus,
                 output, the held keys, the captured pointer's reticle
  error.c        the two error tiers: recorded failures and the log sink
  frame.c        the frame loop: pacing, late latching, the off-screen skip
  events.c       the event queue, and the once-a-frame diff that posts the
                 library's own notifications
  echo.c         the event echo, inside fnl_poll_event(), for a harness
  draw.c         what the library draws for itself, and the published
                 window measurements
  decor.c        the client titlebar's layout, its hit test, and what a
                 left press, a drag and a release do in it
  controls.c     the titlebar's two checkboxes, its frame-rate spin box and its
                 antialiasing, output, GPU and size drop-downs
  overlay.c      every primitive, appended, and the palette
  text_measure.c UTF-8, the glyph table, the width of a string
  text_atlas.c   the glyph atlas decoded ahead of the renderer that wants it
  api_overlay.c  the public drawing calls, over the appenders
  api_state.c    the public knobs and the diagnostics
  metrics.c      the metrics panel, and the process's CPU, RAM and GPU
                 memory, sampled while it is shown
  rank.c         the GPU list ranked by measured frame rate, each entry
                 measured on each display and kept
  parts.c        what a frame's two cost figures are made of
                 (FNL_COST_PARTS=1)
  drivers.c      a GPU moved to another kernel driver with the window open
  fault.c        fault injection: the named sites a Debug tree forces
  mcp.c          the MCP port (*Driven from inside*), and json.c, the reader
                 of its requests
  mcp_path.h     the port's private directory, shared with the bridge
  dynlib.h       a runtime opened at run time rather than linked
  pixels.c       the pixel scene: a picture handed over from any thread,
                 where it goes, and its make on the CPU for a copy target;
                 pixels.h, what the renderers read of it

src/audio/     the audio streams, no window's: audio.c (the descriptor,
               the choice, the null stream and the watch over a service
               that falls quiet), and one file per sound service --
               pipewire.c, wasapi.c, coreaudio.c -- each opened at run time

src/backend/evdev_keys.h   evdev code to FnlKey: the table Wayland, X11 and
                           KMS share
src/backend/keymap.c       the layout, for text entry: keysyms to code points,
                           which level the modifiers select, and the dead
                           keys. Wayland, X11 and KMS share it too
src/backend/keymap_xkb.c   the reader for XKB's text keymaps, and the keysym
                           names they are written in; linked only where a
                           keymap arrives as text, which is Wayland and KMS,
                           whose files it follows the includes of
src/backend/keymap_rules.c the console's layout by name: xkeyboard-config's
                           rules, read for the files that make it. KMS alone
src/backend/keymap.h       their interface, which those three backends include
src/backend/keysym_table.h   keysyms and the code points they stand for, and
                             their names. Generated, and the one generated
                             file that is tracked; keysym_notice.txt is what
                             it travels under
src/backend/loop.h         the wait's descriptors, the wakeup and the
                           deadlines, which every backend with no character
                           delivery shares; loop_linux.h is Linux's epoll and
                           eventfd, loop_bsd.h/.c FreeBSD's poll() and pipe
src/backend/evdev_input.h  the kernel's input ABI: Linux's UAPI headers or
                           FreeBSD's evdev, which KMS and Wayland include
src/backend/clip_linux.h   a paste arriving from another program: what the
                           Wayland and X11 backends share of it
src/backend/wayland/   registry, xdg-shell, keyboard and pointer
  wl_dyn.*       libwayland-client, opened at run time
src/backend/x11/       ICCCM/EWMH, the pointer and the event loop
  x11_ext.c      the hand-encoded RandR, XKB, SYNC and Present requests, the
                 monitor list and the work area
  x11_keys.c     which key an event names, and what it types
  x11_clipboard.c  the CLIPBOARD selection, INCR included
  xcb_dyn.*      libxcb, opened at run time
src/backend/kms/       no window server: one output of the DRM node taken
                       whole, and the kernel's input devices read directly
  kms_atomic.c   the atomic commits
  kms_driver.c   an NVIDIA GPU moved between nouveau and NVIDIA's module;
                 Linux's alone, FreeBSD's KMS naming no-op entries
src/backend/win32/     window class, message loop, raw input, per-monitor DPI
  win32_rawin.c  raw input on a thread of its own, for the input's age
src/backend/cocoa/     the borderless window, its view and layer, the run
                       loop and its wakeup, text through NSTextInputClient;
                       Objective-C (DESIGN *macOS*)
                       Each has a <name>_state.h holding the handles no other
                       window server may see; only the backend's own files
                       and its bridges include it (surface_*.c)

src/renderer/vulkan/
  vk_state.h     the renderer's state, RendererState, behind App::renderer_state
  vk_internal.h  what the renderer's files share: prototypes, the push-constant
                 structs and the asserts that pin them
  device.c       instance, device choice, loss recovery, the seam's table and
                 the public Vulkan interop
  swapchain.c    the swapchain, what exists once per image of it, the
                 window's pass and depth, and retiring it all across a rebuild
  scene_target.c the scene's offscreen target: its passes, its images, the
                 fetch back onto the window and the MLAA filter
  pipeline.c     the persisted pipeline cache, the one pipeline shape and the
                 one render-pass shape, memory types, the instance buffers
  frame.c        recording, submit and present
  text.c         the atlas decode and upload, and the glyph pipeline
  overlay.c      the rectangle, stroke and image pipelines, and the flush
  pixels.c       the pixel scene's pipelines, buffers and copy target
  surface_*.c    the bridges: one per (backend, renderer) pair
  vk_load.c      the loader, opened at run time, filling vk_fns.h's pointers

src/renderer/d3d12/    Direct3D 12: device.c (the factory, adapter, device and
                       the seam), target.c (the swapchain's buffers and the
                       scene's targets), overlay.c, frame.c, pixels.c
                       (the pixel scene) and surface_win32.c, the bridge

src/renderer/metal/    Metal, in Objective-C: device.m (the device and the
                       seam), target.m (the drawables' size and the scene's
                       images), overlay.m (pipelines, atlas, arenas),
                       frame.m, pixels.m (the pixel scene), and
                       surface_cocoa.m, the bridge

testbed/
  main.c         the program, as a client of the library
  testbed.h      what the testbed's files share; it names no graphics API
  scene_<api>.*  the test pattern, as each renderer's client records it
  bench*.c       the benchmark mode (--bench, *Benchmarking*)
  proc.c         the process's CPU and memory, for --footprint-log and the
                 record, and the machine, for the record
  overlay.c      the keybindings panel, the status lines, the picture, the
                 shapes and the crosshair
  titlebar_custom.c    a whole replacement titlebar, drawn by the testbed
                       (--custom-titlebar)
  shaders/       Shader sources the testbed owns: the test pattern and the star

examples/        the API reference's snippets, each a complete program
demos/<name>/    a program to copy: main.c, a scene file per renderer it
                 draws with, their shaders and a CMakeLists.txt that also
                 configures on its own (demos/README.md)

tools/mkfont.c        bakes the glyph atlases at build time (FreeType is here)
tools/verifyfont.c    checks the bake against FreeType, texel by texel
tools/verifykeymap.c  checks the layout code against a keymap, and its parser
                      against that keymap damaged; run by every native build
tools/font_charset.h  which code points a size is baked for, shared by both
tools/font_codec.h    the blob's container format: encoder and decoder
tools/font_raster.h   FreeType in, coverage out: the one rasteriser the bake
                      and its check both call
tools/check-layering.c  the layering check; check-tables.c the tables that
                      have to agree, check-abidump.c and check-version-map.c
                      that the ABI baseline (tools/abi/, abidump.c) and
                      fenestal.map cover the headers
tools/headercheck.c   the public headers, compiled alone as C11 and as C++
tools/mkapidoc.c      the API reference, from the headers and examples/
tools/fuzz/           the fuzz harnesses and their corpus
tools/mcpbridge.c     fenestal-mcp: stdin and stdout to the MCP port's socket
tools/bench/          schema.json, the benchmark record's definition
tools/drive/          the harnesses that drive a built window with synthetic
                      input; artifacts land in build/drive/
tools/drive/stress.c    the correctness round, in every environment
tools/drive/round.c     the library's side of it, through the MCP port, and
                        mcp_client.c the port's client
tools/drive/env.c       the environments: what a round may ask of a window in
                        each, the process under test, and the aiming
tools/drive/harness.c   what the round's checks share: a check, its patience,
                        and the state read as fields
tools/drive/portal.c    the desktop's portals, RemoteDesktop first: the one way
                        in, for every environment on this desktop; hands.c
                        holds its session open (portal --serve)
tools/drive/x11q.c      what an X server can be asked about a window;
                               it drives nothing
tools/drive/bare.c      the bare machines, and agent.c the laptops and the Mac
                        (windows_agent.c, mac_agent.m)
tools/drive/uinput_hands.c  the bare machines' keyboard and mouse; kms_grab.c
                        what a display there scans out, input_hold.c a
                        machine's own input held through a round, buildids.c
                        its drivers' debug info
tools/drive/power.c     which system a laptop boots, and waking it
tools/drive/mcp_check.c  the MCP port's check; soak.c, signals.c and
                        selftest.c a long run, signals at random moments, and
                        each checker shown its own bug
tools/drive/screencast.c  the desktop recorded, over dbus.c as portal.c is
tools/drive/status.c    what was last run where: the ledger (ledger.c) read
                        back
tools/drive/bench_sweep.c  the benchmark mode in every environment;
                        benchcheck.c checks a record, benchkeep.c keeps
                        it, bench_report.c tabulates; benchc.c (bench) and
                        pacers.c (pace) are one environment's, run in it
tools/drive/options_wayland.sh  the Wayland build under the checkers, across
                                the command-line options
tools/drive/dev.c     fenestal-dev, built into every tree: one program
                      with a mode each, from the three files below
tools/drive/pace.c    its pace mode, the one that drives the *library*
                      instead: a caller asking for its own sizes
tools/drive/pace_sweep.c  runs that in every environment, at each rate, and
                      tabulates them
tools/drive/lifecycle.c  its lifecycle mode: the API called wrongly, then
                      many lifetimes in one process, what each holds
tools/drive/open.c    its open mode: windows opened and closed in one run,
                      and in what time
tools/probe/          what a machine was asked, kept as sources and most
                      built by hand, each one file; a Windows one by
                      `x86_64-w64-mingw32-gcc -O2 f.c -lgdi32 -luser32`.
                      The build makes bare_run, bare_checks, native_run,
                      native_nap, xkbdiff, screen_means and dissolve_means
tools/probe/waittest.c  how late a timed wait returns, by kind of wait
tools/probe/vmcost.c    what a clock read and a thread hand-off cost
tools/probe/cpubench.c  raw float throughput by thread count
tools/probe/dibtest.c   what a software present costs: the copy and the blit
tools/probe/sampler.c   a sampling profiler that needs no elevation
tools/probe/stacks.c    every thread's call stack, for a program that stopped
tools/probe/modes.c     a desktop's displays, adapters and rates; sets one
tools/probe/scale.c     a display's scale, as Settings has it; sets it
tools/probe/nap.c       sleep, a timer to wake by, and input once awake
tools/probe/native_nap.c  runs it on the laptop's desktop and watches the
                           machine go and come back
tools/probe/d3d12ts.c   where a Direct3D 12 list's first timestamp lands
                        against the work submitted ahead of it
tools/probe/keymapdump.c  the keymap for a layout, from the files or from a
                          compiled keymap's text; xkbdiff.c runs every
                          layout through both and prints what differs
tools/dxc.c, moltenvk.c, macos_sdk.c, msvc_sdk.c, freebsd_sysroot.c
                      what a tree wants, fetched once into the state
                      directory; vulkan_macos.c builds the Mac's loader and
                      validation layer there (fetchlib.c, fetchjson.c)
tools/gpu_driver.c    fenestal-gpu-driver: the NVIDIA GPU moved to its other
                      kernel driver, as root, built in every Linux tree
tools/mkdist.c        the source distribution: the build, docs/ and tools/
                      whole and the top-level .md, comments stripped, and
                      fenestal-commented.zip, the same with them;
                      --worktree (`./build.sh dist`) packs the working
                      tree as it stands, untracked files included
tools/mkkeysyms.c     regenerates src/backend/keysym_table.h from X11's
                      keysymdef.h; run by hand, a few times a decade
shaders/       Shader sources the library owns: the overlay's rectangles,
               strokes, text and images, the covering triangle, the fetch, the
               MLAA filter, the TAAU resolve and the PQ encode
protocols/     vendored Wayland protocol XML
fonts/ubuntu/  vendored Ubuntu Sans + Ubuntu Sans Mono, with the licence
cmake/mingw-w64-x86_64.cmake  the Windows cross-compile toolchain: a
                              UCRT-targeted compiler, probed for and refused
                              when it is msvcrt's
cmake/macos-x86_64.cmake, cmake/macos-arm64.cmake  the macOS cross
                              toolchains, one architecture each
cmake/linux-aarch64.cmake     the ARM Linux cross toolchain
cmake/freebsd-x86_64.cmake    the FreeBSD cross toolchain
cmake/windows-msvc-x86_64.cmake  the clang-cl cross toolchain
cmake/fenestal.pc.in          the pkg-config file
tools/bin2c.c                 a blob as a C array, for MSVC's stubs
tools/embed_text.cmake        a text file as a C string, for the MSL
tools/check-crt.cmake         the import-table check that the mingw tree
                              imports the UCRT and not msvcrt.dll
tools/macos_universal.c      joins the two macOS slices with lipo
docs/          the benchmarks, plans, and the reports drafted for upstream
CMakeLists.txt the build of one tree
build.sh       the build as one command: every tree, or one target and variant
run_all.sh     the release testbed twice at once, with the same options:
               Wayland and X11; it builds nothing
fenestal.map   the shared object's exported surface, as a version script
tsan.supp      ThreadSanitizer suppressions, with the reasoning for each, and
               tsan-lavapipe.supp, added to them where lavapipe draws
lsan.supp      LeakSanitizer suppressions, the same; valgrind.supp memcheck's
```

Includes are paths from `src/`: `#include "core/app.h"`, first in every `.c`.

### Two dispatch tables, not one

The backend and the renderer are separate tables. Vulkan runs on every
backend while a second graphics API would run on one of them; folded into one
table the cost is backends times renderers instead of backends plus
renderers.

What genuinely *is* a pair is the bridge — turning a native window into
something presentable. `create_surface` lives in the renderer table because
the object it produces belongs to the renderer and dies with it, and there is
one file per real pair. Vulkan's five each define one table (`VkBridge`):
`surface_wayland.c`, `surface_x11.c`, `surface_win32.c`, `surface_cocoa.c`,
and `surface_kms.c`, which does more than the others because a bare display
has no window to wrap (*KMS: no window server*). Direct3D 12 and Metal meet one
window server each, in a file with no table (`surface_win32.c`,
`surface_cocoa.m`). A table's `instance_extensions` is the list
of instance extensions the pair needs beside `VK_KHR_surface`: one required
for a window server, others asked for where offered, and five for a bare
display, none of them required. The renderer takes the table of the
backend that opened, since a Linux build has three (*One build per
operating system*).

What is deliberately *not* in the backend seam: no native handle, no "where is
the window on screen" (Wayland cannot say). Each would be a call that some
backend cannot answer. The pointer is warped for the MCP port alone
(`pointer_warp`), where the window server lets a client move it.

Six entries are declared properties rather than inferred. Every table states two
of them: `FnlBackendVtbl::grab_ring`, because the transparent resize margin is a
Wayland answer to a Wayland problem, and `FnlBackendVtbl::invites`, because
whether the window server invites frames decides which late-latch signal the
frame policy reads. The other four -- `display_waits`, `ack_when_shown`,
`is_output` and `outputs_fullscreen_only` -- are stated where they are true: one
left out reads as false.

**Every entry is named, including the ones a backend has nothing to do in.**
`backend.h` declares shared `backend_noop*` entries and
`backend_frame_wait_shown()` — the frame wait for a window server that
invites nothing, answered from the backend's own `window_on_screen` — and a
backend puts those in its table by name, so the core calls every entry
without testing it and a table says in its own text which ones do nothing.
`ack_release` is the exception: it is there where `ack_when_shown` is, which is
asked before it.

**When an entry can run is the seam's rule, not each backend's test.** Opening
is in two, a host's and a window's (`host_open()`, `window_open()`), and every
entry except `window_close()`, `host_close()` and `wakeup()` runs only between a
success of both and the start of `window_close()`, so a backend does not test
`App::backend_state` or its window there. Those three do: the closes are also
the failed-open path out of `fnl_init()`, and `wakeup()` may arrive from a
signal handler or another thread at any moment. The frame's entries —
`frame_wait`, `frame_request`, `frame_cancel`, `window_on_screen`,
`set_geometry`, `ack_configure`, `apply_scale`, `present_pixels`,
`present_window_renew`, `present_window_hold` and `flush` — are the render
thread's, which is joined before `window_close()` runs; the rest are the pump's,
but for those whose comment in `backend.h` names another thread
(`buffer_granularity`, `ack_release`, `host`, `modes`, `outputs`, the
`gpu_driver*` entries), and `absent()`, asked before anything is opened.

**What every backend would otherwise write three times is the core's.**
`request_size` is handed the *window* size in points, the bar already added,
and is reached only through `app_request_size()`, which refuses while the
window is fullscreen or maximized: `fnl_request_size_pt()` promises that, and a
window server cannot be relied on to decline by itself. The titlebar's hit
test (`deco_hit()`), what a left press, a drag and a release do in it
(`deco_press()`, `deco_drag()`, `deco_release()`), which shape the pointer
takes (`deco_cursor()`), and the publishing of a size, a focus change and an
output (`app_publish_size()`, `app_publish_focus()`, `app_publish_output()`)
are one implementation each, in `src/core/`. A backend translates its window
server's events into those calls and its answers into requests.

A size asked for beside leaving fullscreen or maximized is answered against
the state left, not refused against the state still in force: the toggles are
spent first (`app_drain_requests()`), and the size is owed
(`App::size_owed`) until the window server says the state is left, for up to
`SIZE_OWED_S`, a second; a state left later is the user's doing and no
answer to the ask. Run on 2026-12-03 on this desktop's X11 and GNOME's Wayland,
`gc`, through the port: maximized left with 900x600 beside it and fullscreen
with 1000x640 each came to that size once the state was left, X11 by way of a
frame at the restored size, Wayland in one configure. The deadline's side, a
state left more than a second later, has not been run.

### One build per operating system

One build per operating system -- Linux (`linux-x86_64-v2`, and its levels
and ARM twins), Windows (`win64-gcc-ucrt`, and its llvm-mingw and MSVC twins),
`freebsd-x86_64`, `macos-universal` -- holding every backend and
every renderer that system has, with the platform chosen in `fnl_init()`. The
first of the three steps below is built and driven: a Linux build has Wayland,
X11 and KMS, and the backend is chosen when the program starts. The second --
every runtime opened at run time, none linked -- and the third for Windows --
Direct3D 12 and Vulkan in one build, the renderer chosen on the open window --
are built and driven on this desktop, the bare machines, the Windows guests
(since retired) and the Windows laptops. The third, for macOS -- Metal and
Vulkan -- is built and driven too, Linux having Vulkan alone. What follows is
that design, and the order it was built in. One platform per build had a caller
shipping for Linux pick Wayland, X11 or KMS before it could know which one the
user's machine runs, and made a target and a set of trees for every pair.

| system  | backends          | renderers                    |
|---|---|---|
| Linux   | Wayland, X11, KMS | Vulkan                       |
| Windows | Win32             | Direct3D 12, Vulkan          |
| FreeBSD | Wayland, X11, KMS | Vulkan                       |
| macOS   | Cocoa             | Metal, Vulkan (on MoltenVK)  |

Linux and FreeBSD have a choice of backend; on Windows and macOS the choice
is the renderer's alone. Windows draws with Direct3D 12, on WARP where there
is no driver, and Vulkan.

**What fitted already.** Every call to a backend or a renderer goes through
its table, so choosing one at run time changes nothing per frame.
`FnlRenderer` has `FNL_RENDERER_DEFAULT`, `fnl_renderer()` and
`fnl_backend_name()` report the answer, and `FnlCallbacks` names no graphics
API -- a scene asks its interop header for what to record into -- so a
caller with a scene per renderer switches on `fnl_renderer()` inside
`on_record` and needs no callback of a new shape.

**The backends, as built.** `backend.h`'s `FNL_BACKENDS(X)` is the list
of what the build has, in the order tried: Wayland, X11, KMS, each there by
a `-DFNL_HAVE_<NAME>` that CMake passes with its sources. `FNL_BACKEND` at
configure is `linux` (or `freebsd`) for all three, the default, or one name
for a build of that one alone. `backend_choose_and_open()` (`app.c`) walks
the list:

- **`absent()` first**, from the environment alone: Wayland where
  `WAYLAND_DISPLAY` or `WAYLAND_SOCKET` is set, X11 where `DISPLAY` is, KMS
  where none of the three is. Wayland is not tried on the strength of
  `wl_display_connect(NULL)`'s own guess, `wayland-0`, which reaches the
  desktop's compositor from an ssh session or a console; and KMS is not
  tried in a session that has a window server, even one that refused,
  since the display is that server's and taking the console from under it
  is what nobody asked for.
- **Then it is opened**, its host and its first window (`backend_open_one()`).
  `FNL_ERR_NO_DISPLAY` is the one refusal stepped down from -- there is no
  window server here to speak to -- and every backend already returned it for
  that and, but for a server lost while the window waited for its first
  configure or its map, before its window existed: no compositor, a compositor
  without `xdg_wm_base`, no X connection, a DRM node in another program's hands.
  The two closes are the failure path, so what the refused one built is gone
  before the next starts. Any other failure ends `fnl_init()`, since the next
  backend would meet it too.
- **One line says what happened**: `backend: X11; passed over Wayland: no
  WAYLAND_DISPLAY`. `FNL_BACKEND=x11` in the environment names one
  instead -- `backend: X11, named by FNL_BACKEND` -- and a named backend
  that fails is a failed start, never a step down: a forced run that quietly
  ran another backend is a figure that lies. The harness names one for
  every round. `backend-no-display` is the fault site that makes a chosen
  backend refuse, so that the step down runs on a desktop that has both.

The bridges were chosen by file name in `CMakeLists.txt`, and each pair
defined the same symbols -- `create_surface` and the instance extensions in
each `surface_<backend>.c` -- one definition per build. A `VkBridge` is a
table of static functions, and the renderer
finds the one whose `backend` is `FnlBackendVtbl::id`, from a list made from
`FNL_BACKENDS(X)` as the core's is, so the two cannot disagree. Still one
file per real pair, and still the only files that see both halves.

Every backend's state is still `struct BackendState`, a definition in
each `<p>_state.h`, and a Linux build now links three. No translation unit
sees two, and `App::backend_state` is a pointer whose type is only completed
inside one backend's files; gcc's LTO, the one pass that sees them all at
once, compares pointer members without what they point to, and the sweep's
trees built without a warning from it or anything else. A tag of each
backend's own is the change to make if a checker ever objects.

**Measured** (2026-10-22). Every Linux environment, each named its
backend, passed its round with none failed: the two of this desktop at
`release`, `asan`, `tsan` and `gc` (58 to 80 checks), and the six of the
bare machine at `release` (43 to 66). Unforced, the choice is the one
`absent()` predicts:

| session | opened, and the line |
|---|---|
| this desktop, both variables | Wayland |
| this desktop, `WAYLAND_DISPLAY` unset | X11; passed over Wayland: no WAYLAND_DISPLAY |
| the bare machine, weston's socket alone | Wayland |
| the bare machine, Xorg's `DISPLAY` alone | X11; passed over Wayland |
| the bare machine, neither | KMS; passed over Wayland and X11 |
| this desktop, `FNL_FAULT=backend-no-display@1` | X11; passed over Wayland: Wayland refused (FNL_FAULT) |

`FNL_BACKEND=kms` on this desktop is refused at `open()` (the DRM node is
the compositor's) and ends `fnl_init()`, as a named backend should; a
name the build has not got is refused with the list it has.

**The link line.** Every runtime on the link line would make the program
fail to *load* where one is missing, before any fall-through could run: a
Windows guest with no Vulkan driver has no `vulkan-1.dll`, and a console
machine need have no `libwayland-client`. So what is not part of the system
is opened at run time, and a consumer links the system's own libraries and
nothing else:

- **Linux and FreeBSD**: `m`, `pthread` and `CMAKE_DL_LIBS` (nothing from
  glibc 2.34, where `dlopen` is libc's; `libdl` before it). `libvulkan.so.1`,
  `libwayland-client.so.0` and `libxcb.so.1` by `dlopen`.
- **Windows**: `user32`, `gdi32`, `ws2_32`, `d3d12`, `dxgi` and `dxguid`,
  all part of the system from Windows 10. `vulkan-1.dll` by
  `LoadLibraryEx`, from the program's directory or System32 and never the
  current one.
- **macOS**: AppKit, QuartzCore and Metal; MoltenVK by `dlopen` from beside
  the program (`@executable_path`), where `build.sh` puts it, or its bundle's
  `Frameworks`, a loader beside it first in either; else a
  loader the system has.

**The runtimes, as built.** One shim, `src/core/dynlib.h`, opens a library from
a list of names and finds its symbols; a library once opened is never closed,
since Mesa beneath every one of these leaves thread-locals and exit handlers
that outlive an unload, and each loader opens once per process and keeps its
answer, failure included. Every runtime is reached the same way: its header is
included first, with its prototypes; an X-macro list names every entry point the
code calls; each becomes a pointer of the prototype's own type (`__typeof__`, or
Vulkan's `PFN_` ones), and a `#define` puts the pointer in the name's place, so
not one call site changed and the compiler checks every call against the real
prototype. A function missed from a list is a call straight to the library,
which then fails to link in `fenestal-dev`, a program that links the library and
nothing else.

- **Vulkan** (`vk_fns.h`, `vk_load.c`): `vkGetInstanceProcAddr` from the
  loader, the global entries through it, and every instance and device
  entry through it again once the instance exists -- the loader's
  trampolines, which is one indirection more per call than a device's own
  table, for a render loop whose calls are counted in tens a frame. A
  window server's own entries (`vkCreateWaylandSurfaceKHR` and the rest)
  are asked for in its bridge at the call, since their prototypes need that
  server's headers. No loader, or no driver beneath it, is
  `FNL_ERR_NO_DEVICE`, which the renderer choice steps past.
- **xcb** (`xcb_dyn.h`, `xcb_dyn.c`): eighty, core xcb's and the extension
  plumbing `x11_ext.c` encodes its requests through; opened first thing in
  the backend's `host_open()`, so a machine without it is `FNL_ERR_NO_DISPLAY`
  before anything exists, and the backend choice steps past it.
- **Wayland** (`wl_dyn.h`, `wl_dyn.c`): eighteen, which with the inline
  requests of the system's protocol header and the generated ones is all
  libwayland-client is asked. What `wayland-scanner` writes also points at
  the core protocol's interface objects (`wl_surface_interface` and the
  rest) by name, from tables a static initialiser fills, which a library not
  yet opened cannot answer; so the build generates the core protocol's
  code itself, from the `wayland.xml` the installed headers were made from,
  and the library has hidden copies of its own. The version has to be the
  headers': their inline requests index those tables by opcode.
  libwayland compares interfaces by name, so its copies and these agree.

The invariant is "plus the system's own libraries"; a library something needs is
still a subprocess. A caller's Vulkan scene need not link the loader for its
`vkCmd*` either: `FnlVulkanGpu::get_instance_proc_addr` is the loader the
library opened (MoltenVK on a Mac), and the testbed's and the demos' scenes ask
it, with the instance, for every entry they call, each a pointer of the
function's own name under `VK_NO_PROTOTYPES`, so that a call not asked for is a
compile error and never an import. Linked, the testbed and `fenestal-minimal`
did not start at all on a Windows machine with no `vulkan-1.dll`, where the
library would have stepped past Vulkan to Direct3D 12. The device's entries are
asked of the instance and come back as the loader's trampolines, as the
library's own do; a scene heavy enough for the dispatch to show would ask
`vkGetDeviceProcAddr` instead. The cross trees still synthesise an import
library, a MoltenVK stub and, on ARM Linux, a `libvulkan.so.1` of empty
functions, for a caller that links the loader anyway.

Measured, 2026-10-28 at `96cd5b6`: the win64 programs import Windows' own
DLLs alone, the Linux ones libc and libm, the macOS ones the system's
frameworks. In the win10 guest, the testbed and `fenestal-minimal` started
from a folder beside a `vulkan-1.dll` that is no DLL -- the program's
folder is searched first, by the process and by `LoadLibraryExA`'s
default directories alike, so the system's loader is shadowed for both
and the guest's install is left alone (renaming it takes an
administrator, which guest control is not). Each said `no Vulkan loader:
vulkan-1.dll: not found (error 193)` once, drew on Direct3D 12 on WARP and
ran until stopped 40 s later; `vulkaninfo.exe` beside the same file found
no loader, which shows the shadow holds. A program started so writes its
GPU ranking without Vulkan's entries, so those files were deleted after.
The stress rounds the same day passed with the scenes on the pointers:
`x11-vulkan` (101 checks) and `win64-vulkan-vm` on win10 and win11 (87
each), each moving the window to
another GPU and back -- a new instance every time, the entries asked
again.

**Measured with each one missing**, 2026-10-28 on this desktop's GNOME:
`fenestal-pace`, which links libc alone, run under bubblewrap with the library
directory overlaid and the runtime deleted in the overlay, so `dlopen` meets a
missing file as a machine without it would. No Vulkan loader: `fnl_init()`
fails, one line naming it (`no Vulkan loader: libvulkan.so.1: ...`). No
`libwayland-client`: X11, `passed over Wayland`. No `libxcb` with X11 named: the
named one fails, one line naming the library. And no `libwayland-client` or no
`libxcb` with neither named: the backend opens, and then no renderer draws --
Mesa's Vulkan drivers and its drivers link both libraries themselves, so a
machine missing either has no Mesa that loads, and the line says `no Vulkan
driver would load`, not that none is installed. Each refusal is said once: the
loader's, asked again by the renderer after the GPU listing, and the driver's,
asked by both, are recorded quietly the second time (`fnl_fail_quiet()`); and a
list of names reports the first's reason, the runtime's own name, not a
fallback's (`fnl_lib_open()`).

**The choice is an order, not a measurement.** A benchmark at startup costs
the startup, answers differently from run to run, and leaves the harness and
the ledger unable to say what ran. A fixed order, a step down on failure,
and one correction -- and, where a ranking a caller asked for is kept, its first
entry's renderer ahead of the order (*Ranked by measured frame rate*):

- **Backend, on Linux**: Wayland, then X11, then KMS, as built above.
  Wayland first because on a Wayland desktop X11 is XWayland, a second
  server between the window and the compositor. A backend whose `open()`
  refuses has shown nothing, so the step down is free.
- **Renderer, on Windows**: Direct3D 12, then Vulkan. Direct3D 12 first
  because every Windows 10 has it, on WARP where there is no driver; Vulkan
  wants a vendor's driver, which the guests did not have.
- **Renderer, on macOS**: Metal, then Vulkan: one layer
  fewer, and MoltenVK may not be beside the program.
- **Renderer, on Linux**: Vulkan, the only one.
- **The correction**: a renderer whose best device is software -- lavapipe,
  llvmpipe, WARP -- ranks after one whose best device is hardware, as
  Direct3D 12's WARP does behind a hardware Vulkan device. It is asked of the
  GPU in use (`gpu_in_use_soft()`) and of what the later renderers' `list_gpus`
  answer.

Before the backend is opened only what the caller may be handed is decided; a
renderer is built on the open window. Vulkan answers presentation without a
surface (`vkGetPhysicalDevice*PresentationSupportKHR`, for Wayland, XCB and
Win32), which is how its GPUs are listed while another renderer draws. The
X11 window is made with the root visual, so that backend's window does not
wait on the choice. A failure after the window exists, in `create_instance`,
`create_surface` or `create_device_objects`, steps down to the next renderer on
the same window, the backend kept: closing it and opening another shows a window
that vanishes.
Device-loss recovery stays on the renderer chosen; changing graphics API mid-run
would hand the caller a different interop header between one `on_gpu_created`
and the next, which only a move to another renderer's GPU does, within the
caller's mask (*Moving to another renderer*). Each step down has a fault site
(`backend-no-display`, `renderer-refused`), so that it runs in a Debug tree.

**The caller's half.** `FnlInitDesc::renderers` is a mask of the renderers the
caller has a scene for, and the order runs over those. `renderer` keeps its
meaning: that one, or refused. With neither, a build of one
renderer takes it and a build of several refuses with `FNL_ERR_UNSUPPORTED`,
naming the field: a caller that wrote one scene must not be handed another API.
The caller's own order was considered and left out: a caller that prefers one
names it in `renderer`, and refused, calls `fnl_init()` again with the mask. The
testbed has a scene per renderer and declares every one its build has.

**The renderers, as built.** `renderer.h`'s `FNL_RENDERERS(X)` is the list
in the order above, each renderer there by a `-DFNL_HAVE_RENDERER_<NAME>`;
`FNL_RENDERER=all` at configure, the default, is every one the system has,
and one name builds that one alone. `fnl_init()` asks twice: before the
backend is opened, whether the caller may be handed any renderer of this build
(`renderer_check_choice()`), and once the window is open, which one
(`renderer_choose_and_build()`, `app.c`). `FNL_RENDERERS_ANY` is the mask
of a caller with no scene -- `fenestal-dev`'s three modes, the `hello` demo, the
snippets that draw only the overlay -- which any renderer will do for. Each
candidate is built whole on the open window -- instance, surface, device
-- or torn down as `app_teardown()` would, leaving no renderer behind, and
the next one starts; a failure for want of memory ends the start, since the
next would meet it too. One line says what happened: `renderer: Vulkan;
passed over Direct3D 12: <why>`, or `renderer: Direct3D 12, named by
FNL_RENDERER`. `renderer-refused` is the fault site that makes a candidate
refuse.

What a build of several needed of the renderers themselves: the four
entries the core called by name -- the two overlay flushes, the scissor and
`text_end()` -- became table entries, since each renderer defined them;
each interop call refuses an App another renderer draws, every one being
exported; and `fnl_renderer()` answers the App's renderer, the build's only
where it has one.

**The correction is made after the first build, and only where it lands on
software** (`renderer_correct()`). A renderer whose GPU in use is a
software rasteriser, with no GPU named, lists the candidates after it with
`list_gpus` -- the same listing a move uses -- and gives way to the first
that lists hardware: torn down, the other built on the same window, one
line, `Direct3D 12 would draw on software here (WARP …), and Vulkan has
hardware (AMD Radeon RX 590 …)`. A machine whose first renderer found
hardware lists nothing at startup, which is every machine but that one.
Where the other will not build, the first is built again on its software
(`renderer-refused@2` forces it: `Vulkan has hardware here … and would not
draw …; Direct3D 12 draws on software`). A named renderer or a named GPU is
never corrected. On Windows
Direct3D 12 comes first, whose WARP is the software device of a machine
with no driver, and a guest had no other: Vulkan there listed lavapipe,
and nothing changed.

**Measured** (2026-10-22, the second and third steps). The seventeen trees
built without a warning once one test was put in the form clang's
`-Wunreachable-code` reads as a constant on purpose. The shared object and
`fenestal-dev` need libc and libm alone on Linux and Windows' own DLLs
alone on Windows (`d3d12`, `dxgi`, `GDI32`, `KERNEL32`, `msvcrt`,
`USER32`); the testbed adds the Vulkan loader, for its own scene. The UCRT
tree's import lists were read off the built images on 2026-11-25: the
`api-ms-win-crt-*` contracts in `msvcrt`'s place -- `convert`,
`environment`, `filesystem`, `heap`, `locale`, `math`, `private`,
`runtime`, `stdio`, `string`, `time`, `utility` -- and not
`ucrtbase.dll` directly, with `d3d12`, `dxgi`, `GDI32`, `KERNEL32` and
`USER32` unchanged. Every
round passed with none failed, each saying the backend and the renderer it
was named: the bare environments on the aspire and on the thinkpad, Linux's
six; this desktop's two; and both renderers in both guests, 72 checks each.

And the third for Linux and macOS, with the Windows laptops beside it
(2026-10-22): every round passed with none failed, each saying its
backend and renderer -- this desktop's two, the six Linux environments on
the aspire and on the thinkpad, the Mac's two (Metal and Vulkan on
MoltenVK, 62 checks each), and on each laptop's Windows both renderers on
each of its two devices (the aspire's HD 530 and GTX 960M, 67 checks each;
schenker's HD 630 and GTX 1050 Ti, 68 each), each on the device it was
named. Unforced on the laptops the order took Direct3D 12, on the NVIDIA
GPU (*The startup inventory*).

Unforced elsewhere (2026-10-31, `1d987ac`). On the Mac the testbed opened
`renderer: Metal` on the HD 630 and listed MoltenVK after it,
in the order above. In both guests the first start opened Direct3D 12 on
WARP, the order's; the ranking then measured both entries there (win10
Direct3D 12 83.0 fps, Vulkan on lavapipe 79.0; win11 75.5 and 90.1), and
the next start opened on its first -- Direct3D 12 in win10, Vulkan in
win11. So with a ranking kept the order is the measured one, which on two
software devices a few frames apart may be either. `renderer-refused@1`
in the `win64 gc` tree stepped down in both (`renderer: Vulkan; passed
over Direct3D 12: ...`, and the other way in win11), and once the refused
renderer's GPUs were listed the window moved to its ranked first under
the live window.

A window takes the next renderer's surface after the first one's has
failed, not only after it drew (2026-10-31, `1d987ac`, the `gc` testbed on
schenker's HD 630, no renderer named): with `FNL_FAULT=framebuffers@1`
Vulkan's first build fails after its swapchain is made on the window and is
torn down. On both laptops' Windows the same fault
fails Vulkan's build after its flip-model swapchain is made on the
HWND, and Direct3D 12 takes the window (`renderer: Direct3D 12; passed
over Vulkan: FNL_FAULT: create_framebuffers`), at the start and again
when the ranked move back to Vulkan fails the same way; once Vulkan's GPUs
are listed with the fault spent, the window moves back to Vulkan's own
swapchain under the live window. And the other way round,
`FNL_FAULT=d3d12-after-swapchain@1` with no renderer named: Direct3D
12's build fails with its flip-model swapchain on the window, and Vulkan
takes the HWND and draws (`renderer: Vulkan; passed over
Direct3D 12: FNL_FAULT: after the swapchain`, aspire's HD 530 and GTX
960M); a later move to the 960M's Direct3D 12 lands on that window, a
dissolve with no black sample. On Cocoa, with
`FNL_FAULT=metal-after-layer@1` and no renderer named, Metal's build
fails with the window's `CAMetalLayer` given its device, and MoltenVK
takes the same NSWindow (`renderer: Vulkan; passed over Metal: FNL_FAULT:
after the layer`).

**Forcing it.** `FNL_BACKEND=x11` and `FNL_RENDERER=vulkan` in the environment,
spelt as the configure options spell them, take that one or fail, with no
step down, for the backend's reason above. `FNL_GPU` stays the device's (*The
startup inventory*). The backend's line and the renderer's say which was taken
and, on the same line, what named it or why every one above it was passed over.

**Builds and rounds.** At the move to one build per system (2026-10) the
targets were `linux`, `win64` and `macos`, and
`linux-arm64` and `macos-arm64` for the other processors, with the variants
they took then: six of the native target, three of Windows and two of each
macOS one, thirteen trees where there were forty-seven, and the ARM Linux
one's four where its compiler is. `freebsd` and `win64-msvc` came after
them, then one `macos` target that builds both processors' slices and joins
them; *Building* and `build.sh`
list what a tree is built as now. The cross trees take the shared bake
under `build/bake`. A configure option keeps a build of one platform
(`FNL_BACKEND` taking one name as well as `linux` or `freebsd`, and
`FNL_RENDERER` one as well as `all`) for a consumer who wants the smaller
library; the sweep builds only the full ones. The environments stay: each names
a tree and a platform, forced by the two variables, and the ledger records
the environment's name. A round starts nothing unforced; what each session takes
by itself is measured above.

**What every renderer costs in bytes** (2026-10-31, `c3b3aeb`, release):
little. The Linux shared object is 1.71 MB with three backends --
441 KB of code, 1.09 MB read-only -- and the arm64 one 1.70;
the Windows DLL 1.58 MB and the macOS dylib 1.40. Of the Linux one, 955 KB
is the font (the atlas 926 KB, its cells 29), and the shaders 29.6 KB of
SPIR-V, Vulkan's. On Windows the shaders are SPIR-V's 29.6 KB again and Direct3D
12's DXIL 153 KB, a signed container being five times the SPIR-V it is made
from; on macOS SPIR-V for MoltenVK and Metal's MSL, 15 KB. So the second
renderer of a system costs some 150 KB of shader on Windows, and the code that
draws with it; the font is half of every tree, whichever
renderers it has.

The steps, in this order, each leaving every round passing:

1. **The Linux backends in one build**, the renderer still chosen at configure:
   the bridge tables, the backend order and `FNL_BACKEND` at run time, the
   runtimes linked as now. A caller sees nothing change; eleven targets became
   seven, and forty-seven trees twenty-three. Built and driven.
2. **The runtimes loaded, not linked**, Linux first: Vulkan's table,
   xcb, then Wayland's redirect header. A build check joins the ABI's: the
   shared object's undefined symbols are the system's and nothing else
   (`--no-undefined`, at its link). Built and driven.
3. **Every renderer in one build per system**: the mask, the renderer order and
   its correction, the step down on the same window, `FNL_RENDERER`, and every
   scene of each example compiled in. Built and driven: `win64`, `linux` and
   `macos` for the seven targets of one renderer each, with an ABI baseline of
   the exports; the correction, left out then, is built since (above).

### Threading

The main thread owns the window server connection and all input; the render
thread owns everything the graphics API touches. In the core they share only the
block guarded by `App::lock`, the event queue and the long strings, each under a
lock of its own (`ev_lock`, `text_lock`), plus a few atomics; where a backend's
two threads meet, it has a lock for that (X11's `present_lock`, Win32's
`ack_lock`, KMS's `flip_lock`).

The main thread blocks in the backend's `pump()`; the render thread wakes it
through `wakeup()`. Traffic goes the other way too: the render thread requests
the frame callback and acks the configure just before the present, so both ride
on the commit the present performs.

On Wayland the epoll set must stay **level-triggered**:
`wl_display_read_events()` does one read rather than draining to `EAGAIN`, so
edge-triggered registration could leave buffered bytes arming no further edge.
The display is watched for room too, but only while the pump's flush has
found the socket full: level-triggered, `EPOLLOUT` on a socket with room
would end every wait at once, and without it a request the main thread
buffered -- a title, a size floor -- would wait for whatever woke it next.

On X11 "owns the connection" is literal: there are **two**, one per thread --
the window's own and the host's, which every window presents on -- and
a *reader* must not cross between them. See *Frame pacing and the off-screen
skip* for what a shared one costs.

The wakeup is an eventfd in an epoll set on the three Linux backends, and
closing those two descriptors turns on whether the caller took the process's
signals. `on_terminate()` reaches `app_wakeup()`, and a process-directed signal
lands on whichever thread the kernel picks — one that loaded the `App` pointer
before teardown cleared it could `write()` to a descriptor number since
recycled. So teardown puts the handlers back, clears the pointer and waits the
handlers out before the descriptors close; only where one is still running after
a second (stopped where it stands) are the two kept until process exit. Every
other caller has no such handler — until `install_signal_handlers()` stores one
that pointer is null — so its descriptors close with everything else.
Keeping them for every caller costs two descriptors per
`fnl_init`/`fnl_shutdown`, and a host embedding this — which opens and closes
windows for as long as it runs — is exactly the caller that would not hand a
library its signals. With another window open on the host, a window's teardown
leaves the handlers, moves the pointer to that window and waits the handlers
out.

Everything a `[any]`-thread public call answers about the window comes out of
one published block (`App::pub_*`), filled once a frame by the render thread
under the lock it already takes. What comes back describes the frame that was
last *built*, so a control hit-tested during a drag-resize is tested against
that frame's width — one frame of lag, and a set that is internally consistent.
Computing each answer from `App::extent`, `draw_margin`, `draw_scale120` and
`scene_extent` instead would be reading four render-thread fields from another
thread, which is undefined rather than merely stale — and a width and a height
could come from two different resizes.

The same rule covers the rest of the public readers. `fnl_output_name()` and
`fnl_gpu_name()` hand back per-thread snapshots taken under the lock, because
both buffers are rewritten by another thread and a `snprintf` over a longer name
leaves no NUL in the interval — an unterminated read, not a stale one. The
window-state bools read either a published copy under the lock or an atomic, and
so do `fnl_fps()`, `fnl_present_mode()` and `fnl_max_samples()`. A single bool
nothing else has to agree with looks like a safe exception and is not:
"harmless" describes the consequence, not the mechanism.

### The size field, and what it has to check

`FnlInitDesc`, `FnlWindowDesc`, `FnlCallbacks`, `FnlVulkanSetup` and
`FnlFrameStats` each begin with their own `sizeof`, which is the whole ABI
story for the shared build: an older caller passes a smaller
struct, the library reads only the fields that existed then and defaults the
rest, and a size it does not recognise is refused rather than read off the end
of the caller's object. `FnlFrameStats` is read the other way, the library
writing as many bytes as both sides know, so only a size too short for the field
itself is refused; the rest of this is the four a caller passes in.

Three things are checked, and the third is not obvious. Larger than this build
knows is `FNL_ERR_VERSION_MISMATCH`; smaller than the fields every version
has had -- `size` and the one after it, `size` alone of `FnlVulkanSetup` -- is
`FNL_ERR_INVALID_ARGUMENT`; and **the size has to be a whole number
of fields**, which is tested as a multiple of the struct's alignment. Every
`sizeof` is one, so that rejects only values no build ever produced — and the
copy takes `size` bytes, so one landing inside a field leaves that field partly
written. The first field past the floor is a function pointer in `FnlInitDesc`
and in `FnlCallbacks`: in the first, seventeen bytes gives the log callback one
byte of an address and seven zeroes, `fnl_set_log_fn()` installs it, and the
first line through the sink jumps into it. Worse than the read the other two
checks exist to prevent, and from the same caller-supplied number.

## The window

### Focus on launch

**A window asks for the keyboard as it opens.** One that arrives unfocused
from a launcher, a script or a test harness looks broken until it is clicked,
and the request is the caller's ordinary expectation. Each platform is asked
in its own way: X11 sends `_NET_ACTIVE_WINDOW` to the root, and sets the input
focus itself where no EWMH manager runs; Win32 calls `SetForegroundWindow()`
after the window is shown; Wayland asks through `xdg_activation_v1`, with a
token naming the app and the surface (`protocols/xdg-activation-v1.xml`);
Cocoa already made the window key and activated the application.

**The decision stays the window server's.** A launch that carries no user
action -- from a script, over ssh, from a background process -- may be refused
by focus-stealing prevention, and Mutter and Weston may ignore a Wayland
token that no user action backs. The window is still shown, and a click
focuses it. The request is made for every window, so a caller's second window
takes the keyboard as its first does.

### Decorations

**This library draws the window's frame.** There is one kind of window and no
mode to choose between: nothing in `FnlInitDesc` selects a frame, and
`fnl_init()` opens the same window on every backend. The bar is a title, four
buttons (two where the window is the output) and a drag strip, laid out in
`src/core/decor.c` and drawn in `src/core/draw.c` out of the overlay's own text,
rectangles and strokes.

Each window server has to be told to stay out of the way, and each is told
differently:

| | how the manager's frame goes |
|---|---|
| Wayland | nothing to remove — xdg-shell's own default is client-side, and `zxdg_decoration_manager_v1` is asked for that mode where it exists |
| X11 | `_MOTIF_WM_HINTS` with its decorations field zeroed, which every manager implements and which keeps the taskbar button, alt-tab and snap that an override-redirect window would cost |
| Win32 | `WM_NCCALCSIZE` returns the proposed rectangle unchanged (cut to the work area while maximized), so the window rectangle *is* the client rectangle; `WS_OVERLAPPEDWINDOW` stays, so the frame's behaviour outlives its drawing |
| Cocoa | a borderless `NSWindow` that keeps resizable and miniaturizable |

**One layout is the reason.** Six things are measured from a frame this library
draws: the bar itself, the grab ring, what `content_rect()` takes off the
window, the hit test, the size floor, and the strip `fnl_titlebar_reserve()`
hands back to a caller. A window wearing the manager's frame instead would need
a second set of all six kept in step by hand, and could only have one on some
backends — so the same program would look different depending on where
it ran. A window wearing no frame at all would need a third set, degenerate at
every one of those sites, for a case that in practice means fullscreen. One
window, one layout, every backend.

**Client-side is assumed, not negotiated**, and Wayland is where the assumption
can be refused. The backend asks `zxdg_decoration_manager_v1` for client-side
mode, but the protocol is explicit that the compositor's reply is what counts,
and there is no server-side layout here to switch to. A compositor that imposes
one gets a doubled titlebar; `decoration_configure` listens for exactly that and
says so through the log sink, which is the difference between a known limitation
and a mystery. Without the extension there is nothing to negotiate.

**Fullscreen is the one thing that takes the bar away**, and it is a state
rather than a mode — entered, left, and the bar is back on the way out. Every
site that needs to know asks `deco_client(fullscreen)`, and that single gate is
the point: a second reason to suppress the frame, should one ever arrive, has
one place to go instead of twenty. It takes the flag rather than reading
`App::is_fullscreen`, because the render thread asks about the state it latched
with the frame's size and not about whatever the input thread has since been
told.

### The titlebar controls

Beside the four window buttons the bar carries two checkboxes — `VSync` and
`Fs Upsample` (two buttons, and no `Fs Upsample`, where the window is the
output) — a frame-rate spin box, an antialiasing drop-down, an output
drop-down, a GPU drop-down and a size drop-down. The three antialiasing modes
are one drop-down because they
exclude each other, `No AA` is its first row and the way out of the others,
and a mode the renderer cannot draw (FSAA without a sample count worth having,
TAAU without a resolve) is a row left out; without the offscreen target the
box is dim and inert. Vsync is `fnl_set_vsync()`, the tick drawn from the knob
itself. They are the library's, drawn in `src/core/controls.c`, and the
test for whether a control belongs there is simple: **it turns a knob the
library already owns.** All of them do — `fnl_set_antialias()`,
`fnl_set_scene_size_px()`, `fnl_request_size_pt()` (`fnl_request_mode()` where
the window is the output), `fnl_request_output()`, `fnl_request_gpu()` — so
every application that wanted them would otherwise write the same code against
the same public calls. The frame-rate cap is the one knob with no public call:
the box writes `App::fps_cap_mhz`, the figure *The cap* gives the render thread.

They act through exactly those public calls -- all but the spin box and the GPU
list's *Recalibrate* row (*Ranked by measured frame rate*), which have none to
make -- and that is worth stating because it is what keeps the
arrangement honest: a control here has no privileged route into the library.
What follows a click is the ordinary
`FNL_EVENT_ANTIALIAS`, `FNL_EVENT_SCENE_SIZE`, `FNL_EVENT_RESIZE`,
`FNL_EVENT_OUTPUT` or `FNL_EVENT_GPU`, produced by the frame's own
diff (see *The event queue*) rather than posted by the control. So a change made
by the bar and one made by the application arrive identically, and neither can
be missed by a control forgetting to announce itself. The other way round
holds too: the antialiasing box names the mode the frame latched, and the
vsync box is drawn from the knob, so a mode or a vsync the application set
with `fnl_set_antialias()` or `fnl_set_vsync()` shows as it is.
The scaling box keeps a tick of its own, since the size it holds is the
drop-down's pick, which nothing else records. The spin box draws from
`App::fps_cap_mhz` for the same reason: the cap has no event and no other
recorder.

**The frame-rate spin box types an integer, 0 for no cap.** It stands after
the checkboxes, before the antialiasing box, so the cap and the `VSync` box
that replaces it with the display's pace read together. A click into it
takes the keyboard with the number in force ready to be replaced: the
first digit starts a new number, a later one appends, Backspace takes one back,
Up and Down step it, Return and Tab settle it and Escape drops it; no other
character or key is the field's. There are **no arrow buttons** -- too small to
hit, and their column cost the floor -- so a wheel notch over it steps the cap
instead (or the edit it is typing, while it holds the keyboard), a notch a step
(up raises it), and a smooth device's fractions are summed until a whole notch
arrives. `ctl_fps_text()` and `ctl_fps_key()` are routed from `app_text()`
and `app_key()`, and the wheel from `app_pointer_scroll()`, so the field
works on every backend whether or not the caller asked for text entry --
each backend whose character path gates on text entry (X11, Wayland, KMS,
Cocoa) computes it for the field's sake -- and a digit it takes never reaches
the caller's text (the key and scroll events go to the caller all the same).
Three digits, 0 to 999: every display's refresh is inside that.

**Vsync names the refresh in it, and turning vsync off comes back to the
cap.** While the display paces the loop the box shows the output's refresh,
rounded to whole hertz (`App::out_refresh_mhz`), and is drawn dim and inert:
the display is the cap, and the number is what it is pacing to. The cap
itself is left where it was, so `fnl_set_vsync(app, false)` -- by the box
or by the application -- restores the old setting with no separate save. An
edit still open when `fnl_set_vsync(app, true)` arrives is dropped rather
than committed, since the number it was typing is not the one the box then
names; a press on the VSync box settles the edit first, as any press outside
the digits does.

**The GPU box is always there.** Once the renderer has listed its GPUs a GPU
box stands before the size box, reading the GPU in use by its number (`GPU 2`)
and dropping a list of every GPU by number, name and kind, with its renderer
where the list has several and its frame rate where it is ranked; a pick is
`fnl_request_gpu()` (*Moving to another GPU*). With one GPU it is drawn dim and
does not open, as the size box with no size: the run, and the floor with it,
are then the same on every machine, and the bar says which GPU draws either
way. The number and not the name, because the box's width is the floor's: a box
wide enough for "GeForce GTX 1050 Ti" puts 181 points on it where "GPU 8" puts
69. The list is as wide as its widest row and hangs left from the box's right
edge.

**The output box is on every backend.** Before the GPU box stands an
output box naming the monitor the window is on, and its list is every
monitor: a pick is `fnl_request_output()`. On KMS that is the card's
outputs, the window taking the one picked at its preferred mode (*KMS*).
Under a window server the backend publishes its monitors and the one the
window is on whenever either changes (`app_publish_outputs()`) -- RandR's
monitors on X11, `wl_output`'s names on Wayland, `EnumDisplayMonitors` on
Win32, `NSScreen` on the Mac -- so the box follows a window dragged by its
bar, moved by the window server or by the API, with nothing of its own to
keep in step; a change is a frame owed, since two monitors alike in size
and scale change nothing else the frame compares. The move keeps the
window's size and state at the same offset into the new monitor's work
area, pulled inside it (`app_place_on_output()`, one rule for every
backend). X11 asks with `_NET_MOVERESIZE_WINDOW` as a pager, at
`StaticGravity`, where a manager may place an application's own
`ConfigureRequest` itself; a maximized or fullscreen window leaves the
state, moves and takes it again. Win32 moves a maximized window's
restored rectangle through its placement -- which is where a restore
lands -- and Windows does not move the window itself with it: measured on
2026-11-05 (Windows 11 26H2), a pick put the restored rectangle on the
other monitor, left the window maximized on the one it was on, and a
restore brought it to the picked one. So the state is left and taken
again there too: the restore follows the placement, which lands it on the
new monitor, and the maximize follows the restore. Wayland's clients place
nothing: the one output a client names is a fullscreen window's
(`xdg_toplevel.set_fullscreen`), and the bar is not shown in fullscreen, so
there the box only names and follows, drawn dim
(`outputs_fullscreen_only`), and `fnl_request_output()` moves a fullscreen
window alone. A fullscreen window on the Mac is a Space of its own, entered
and left through AppKit's animation, and is not moved.

Under a window server the box is **the one control that gives way.** Its
109 points on the run would put the floor past `CONTENT_MIN_W`;
so it joins the run where the window is wide enough for it beside the rest
(`ctl_output_in()`), and the floor is the run without it. On KMS it is
always there, and in the floor. Like every rectangle here it is a function
of the window width alone.

Measured on 2026-11-05 on X11, captured at three widths: the box is drawn
between the checkboxes and `GPU 1` at 740 points, is still drawn at 734,
and is gone at 732, where the GPU box has taken its place. The fourth
checkbox (TAAU, 2026-11-21) is 58 points of run -- measured in
`deco_min_window()`, and 614 against the 556 it was -- so those three widths
moved to 798, 792 and 790 by the same difference; re-measured on the screen
(2026-11-22) with the testbed's `--width`: drawn at 800 and at 792 and gone
at 790. The antialiasing drop-down then replaced the three antialiasing
checkboxes and a vsync checkbox joined (the run is 39 points narrower: two
checkboxes, 52 points and 16 characters, an antialiasing box and its gap, 69,
and the size box, against four checkboxes and the size box), so the floor was
575, 644 with the GPU box, and the output box **present at 753 and gone at
752**, the GPU box in its place, at the body advance of 8 points. Measured on
2026-11-27 on X11 through the MCP port's `controls` with the testbed's `--width`
(760 to 750 step by step; every width reads back as the window's own): the box
is listed at 760, 759, 758, 754 and 753 and not at 752, 751, 750 or 700; a
request for 600 or 500 opens at 644, the floor with the GPU box, and at 644 and
at 753 the controls' rectangles run from 11 to the window buttons with eight
points between each pair and no overlap. The frame-rate spin box (2026-11-30)
then adds 42 points to the run and so to every width above. Measured again the
same way on 2026-12-02: the output box listed at 800, 796 and 795 and not at
794 or 790, so it gives way below 795 (*The size floor*); at 795 the run is
11 to 637, eight points between each pair and twelve to the window buttons.

**The size list is derived, not shipped.** A hand-written list of resolutions
would be a product decision, and the library has no business having one. What
`controls.c` holds is a table of *standard* sizes filtered against two figures
the library already publishes — its own size floor and the room the output
actually has — so the list a user sees is a fact about their monitor. On a small
display it is short; where every entry is filtered away the box is drawn dim and
is inert rather than merely ineffective, which is the same rule the antialiasing
box follows on a renderer with no offscreen target. Where the window is the
output the list is the output's own modes instead, unfiltered but for the rows
that fit below the bar (*KMS*). A window too short for every size keeps the
largest that fit (`ctl_list()`), each row where a press reaches it. Run on
2026-12-03 on this desktop's X11, `gc`, through the port: at 1100x140 points
the list was seven of the sixteen sizes, 1400x1050 to 2560x1600, the last
row's foot at 153 points of the window's 174.

**The open list is modal, and that is the one thing owning it bought.** Every
drop-down convention consumes the click that dismisses it. A caller could not:
events are delivered alongside the library's own hit test rather than instead of
it, so a dismissing press in the presentable area *also* captured the pointer —
the cursor vanished and a reticle appeared, from a click that meant "never
mind". While the list is open, `ctl_modal()` routes every press to the controls
wherever it lands, and the dismissing one starts nothing: no capture, no drag.
Its event still goes to the caller, as every press's does.

The drop-down reaches below the bar, so it is hit-tested before the resize edges
and the presentable area — **drawn last, hit first** — and both halves of that
have to be arranged rather than assumed.

Hit first is the order `deco_hit()` tests in, which is every backend's hit
test: `ctl_modal()` ahead of the resize edges, the edges ahead of the bar. So a
press on the resize margin under an open list is the list's on every backend.
Drawn last is the interesting one, because "over" is an *append order* here:
the three streams are issued once each, by kind (see *Recording*), and whatever
was appended last is on top.
The bar is painted before `on_overlay` runs — so a list drawn with it is under
everything the application then draws, and the flush that stands at the top of
the list would only ever separate it from the bar, because at that point in the
frame the application has drawn nothing. That is not cosmetic while the list is
modal: a caller's panel over an invisible list swallows the click that would
have put it away.

So the list is a second entry point, `ctl_draw_popup()`, called from the end of
`draw_overlay()` after the callback — with the metrics and calibration panels,
what this library draws over a caller's drawing rather than under it. The flush
inside it is what puts the application's primitives underneath rather than
beside, and it flushes the glyphs too. Being the last appended into the frame's
text is not enough: the list's background is a rectangle, issued before that one
text draw, so the caller's text came out over it -- `fenestal-minimal`'s readout
read through the open GPU list. `text_end()` issues what was appended since it
last did, as the rectangles' flush does (`firstInstance`, or the buffer offset
on Metal), so the list costs the frame one text draw more while it is open.

A caller may leave any of the controls out (`FnlInitDesc::no_titlebar_controls`,
an `FNL_TITLEBAR_*` bit each; the testbed's `--bare-titlebar` is all of them).
One left out has no width, and the layout is built from the widths, so the run,
the hit test and the floor go with it; every figure in this section is the whole
run's. The window's own buttons have no bit. A caller that wants the bar to
itself replaces it outright, and then the library draws no controls either; that
is the next section.

### Replacing the titlebar

The bar above is the library's, and a caller can take it.
`fnl_titlebar_custom()` states a height and a width floor; from then on the
library draws no bar, the
caller draws whatever it likes across the top of the window, and the geometry
follows — `content_rect()` starts below the caller's bar, the window is resized
so the presentable area asked for is the one still there, and
`fnl_content_rect_pt()` reports it.

**What the library keeps is the behaviour, and that is the whole design.** A
press anywhere in the band still drags the window through the window server's
own interactive move; the resize edges still work; a double click still
maximizes; the drag still waits out `DECO_DRAG_SLOP` so a plain click does not
nudge the window. None of that is reachable from outside — `HTCAPTION`,
`_NET_WM_MOVERESIZE` and `xdg_toplevel.move` are answers a client gives its
window server, and a caller reimplementing the reachable half would get a bar
that behaved almost but not quite like every other window on the desktop.

So the seam is declarative. `fnl_titlebar_claim()` names a rectangle as the
caller's, and everything unclaimed in the band stays drag strip:

| a press lands on | zone | what happens |
|---|---|---|
| a claimed rectangle | `ZONE_CLIENT_ITEM` | the caller's event, and nothing else |
| anything else in the band | `ZONE_TITLEBAR` | drag, or double-click to maximize |
| the grab ring or margin | `ZONE_RESIZE` | the window server's resize |
| a claim below the bar (`fnl_claim()`) | `ZONE_CLIENT_ITEM` | the caller's event, and no capture |
| anything else below the bar | `ZONE_CONTENT` | the capture (*Pointer capture*) -- or the caller's event alone, as `ZONE_CLIENT_ITEM`, where `FnlInitDesc::content_is_ui` says the whole area is its interface |

**`fnl_claim()` is the same seam over the whole window**, for a panel drawn
over the scene -- the testbed's benchmark mode is one (`docs/benchmark-mode.md`)
-- that wants the mouse without the capture a click there would start. It
shares the list, and in a bar of the caller's it is `fnl_titlebar_claim()`.
Over the library's own bar it is inert: `deco_zone_at()` answers for the band
without reading claims, so the buttons, the controls and the drag strip stay
the library's whatever a caller claims. The rejected alternatives were the
library's controls made public, which are the bar's layout and act through
the library's own knobs (*The titlebar controls*), and a switch that turns
the capture off, which takes it from the whole window when the benchmark wants
a panel and a captured run in the same one. The list is published every
frame, whoever owns the bar, and the scan costs a motion in the presentable
area a lock and at most 64 comparisons, or one atomic read where nothing is
claimed (`App::pub_claim_any`). `fnl_claim_focus()` is a claim that takes a turn
at the keyboard as well: Tab and Shift+Tab move the focus among those
(`claim_focus_step()`), `FNL_EVENT_CLAIM_FOCUS` says where it landed, and the
ring around it is the caller's to draw.

**Claims are rebuilt every frame**, from inside `on_overlay`, beside the drawing
they describe. That is what keeps the hit test honest: the rectangle handed over
is computed by the same code that drew the control, so there is no frame in
which something is clickable where it is not shown, and a control that stops
being drawn stops being claimed in the same frame. Registering rectangles once
at startup is the bug this shape avoids — the window resizes, the controls move,
and the claims stay where they were. The list is swapped into `App::pub_claims`
under the lock the published figures already take, whole rather than
incrementally, so a hit test cannot catch it half-rebuilt. 64 per frame,
because this runs in the frame path where an allocation is a stall; past that
the extra is dropped with one line through the log sink.

`fnl_begin_move()` and `fnl_begin_resize()` are the imperative half, for a
caller that wants to decide for itself — a bar with its own gesture rules, or a
resize grip drawn down in the scene. They hand the pointer to the window server
from the press currently held, which is why they must be called from a press.

**A replacement bar owns the buttons too.** There is no minimize, maximize,
fullscreen or close in a bar the library did not draw, so `fnl_minimize()` and
`fnl_set_maximized()` join `fnl_set_fullscreen()` and `fnl_quit()` as public
calls. `fnl_titlebar_reserve()` refuses once the bar is the caller's: it lends a
run of the library's bar, and there is no longer one to lend.

**The floor is the one number the library cannot work out.** Its own
`DECO_MIN_W` comes off the button strip it drew; it cannot measure a bar it does
not draw, so a custom bar states its own width floor and gets no other
protection. The height floor is always the bar's own height, for the reason it
always was: a window shorter than its titlebar has no titlebar.

The window outline stays the library's either way. It is the window's edge and
not the bar's, and a black presentable area needs one to be seen against
whatever is behind it.

`testbed/titlebar_custom.c` is a worked replacement, run with
`--custom-titlebar`. It is written against `fenestal.h` and nothing else, which
is what makes it a check on the seam rather than a demonstration of it.

**A renderer that cannot draw the bar is refused, not degraded.** The titlebar
is built from the overlay's primitives, and `FnlRendererVtbl::draws_overlay`
says whether a renderer has them; a `false` there is `FNL_ERR_UNSUPPORTED` out
of `fnl_init()` with no window opened at all. It has to be refused there,
because the backend's caption is taken away at creation to make room for a bar
that would then never be drawn: a window with no caption from the window server
*and* none from here, and nothing to close it with but the keyboard.

### The presentable area and the grab ring

The window opens at whatever size gives a **1280x720 presentable area**; the
window comes out taller by the titlebar. Those are pixels on every backend
(`deco_default_window_pt()`, which divides them by the scale), where a size the
caller gives is points. The division rounds up to whole points, so where 1280
is not a whole number of them the area is a pixel over: on Win32 (schenker,
2026-12-02, a program that gives no size) 1280x720 at 125%, 1281x720 at 150%
and 1281x721 at 175%, which is as high as that 1920x1080 panel goes. On Win32 it is asked again once the window has a density
to divide by. On Wayland it is taken at the first configure
(`opening_scale120()`), ahead of which xdg-shell has the compositor say its
preferred scale; mutter then answers with the highest of its outputs, and where
nothing was said the highest of the outputs' own integer scales is the answer. A
window that then opens on a less dense output is that much smaller in its
pixels: a client cannot know which output it will be put on. A size the caller
gives is raised to the floor as it is at the open, the GPU box not yet in it
(*The size floor*); a default one, which past 186% would be under the floor the
box makes, to the 700 points a caller may always ask for (`CONTENT_MIN_W`), but
where the caller draws the bar or leaves the box out. Or the window opens at the
room there is, where that is less: on Wayland and X11 a window manager answers a
size it has no room for with another, and on Win32 and the Mac nothing does, so
there the library fits the opening window to its monitor's work area itself
(`win32_open()`, `cocoa_open()`). A panel of 1920x1080 at 150% is
1280x720 points before the taskbar, and the testbed, which asks for that many,
opened 1920x1131 pixels on it, the bottom of the window and its right-hand
border where no pointer reaches. It opens 1920x1008 there now, the work area,
with 1280x638 presentable. X11 with no manager is Win32's case and is fitted the
same way, before the map (`fit_opening()`): the Raspberry Pi's forced 1024x768
output opened the default 1280 wide, the maximize button and the right-hand
border past the screen's edge. Only the opening size: one asked for afterwards
is the caller's to have filtered against `fnl_output_size_pt()`.

The titlebar is the only thing the presentable area gives up: on the other three
sides it runs to the window's edges, exactly as it does in fullscreen. There is
deliberately no border. A border painted in the same black as the area itself
cannot be seen, so every point of it reads as an error instead — the crosshair
of a captured pointer stopping short of the window edge in windowed mode while
reaching it in fullscreen.

On Wayland the window is resized by a transparent ring **outside** it: the
surface is `DECO_GRAB` points bigger on every side, and
`xdg_surface.set_window_geometry` tells the compositor which rectangle is the
window, so it still positions, snaps and tiles by that. The ring is cleared to
zero and the swapchain composites pre-multiplied, so it is invisible; the opaque
region covers the window only. Fullscreen has no ring.

Putting the grab outside is what makes all four edges behave alike — there is
nothing to grab *inside* a titlebar — and it stops the resize strip from eating
into what the window presents.

X11, Win32 and Cocoa have no such separation: the window rectangle *is* the
window, and X11's and Win32's window managers own a resize border already. There
the edges are an **inner** `DECO_GRAB` margin, hit-tested by the same
`deco_hit()` and drawn over by the scene — the same target in the same place on
screen, on the other side of the line. `FnlBackendVtbl::grab_ring` is what says
which arrangement a backend wants; adding the ring unconditionally makes the
buffer twelve points larger than the window and offsets everything drawn in
window coordinates.

A titlebar press only becomes a window move once the pointer has travelled
`DECO_DRAG_SLOP`. Handing it to the window server on the press itself gives the
pointer away on every plain click, and leaves the press that started a drag
counting as the first half of a double click. The arming, the slop and the
double click are `deco_press()`, `deco_drag()` and `deco_release()` in
`src/core/decor.c`, once for every backend; what a backend adds is the request
its window server takes.

On Wayland that request wants the serial of the press that began it, and the
backend keeps the left button's apart from the last press of any button
(`left_serial` while `left_held`, read through `grab_serial()`). One serial for
every button is the simpler arrangement and is wrong during exactly the slop: a
second button pressed before the pointer has travelled far enough replaces the
serial, and the compositor drops a move that names a press which did not begin
the grab.

### The size floor: two figures, one enforced

**Advisory.** `CONTENT_MIN_W` x `CONTENT_MIN_H` is 700x480 logical points of
presentable area: the smallest size worth *offering*. It is what
`fnl_min_content_size_pt()` reports and what a caller filtering a list of sizes
should filter against. It is not a size the window refuses to go below.

**Enforced.** `deco_min_window()` is **686x34** points of window geometry (713
wide where the window is the output, whose run has an output box and a wider
mode box; 69 less, 617 and 644, until a renderer has listed its GPUs and the GPU
box joins; under a window server the output box is not in it, and gives way
below 795 instead -- *The titlebar controls*), and both figures come straight
off the decorations they protect:
the width is one point above where `ctl_run_x()` drops the controls' run — the
button strip (`DECO_MIN_W`, 157), the group gap and the run — and the height is
the titlebar itself. Below either, the window loses its controls, then the close
button, or the bar to grab. The title is not in it: it is the caller's string,
and one naming the platform and the device (`fnl_gpu_short_name()`) is half a
monitor wide, so a floor that held it would move with every `fnl_set_title()`
and refuse sizes worth having. The presentable area is allowed to be nothing at
all — `content_rect()` clamps it to a point — and that is the trade: a window
dragged to the floor is all chrome and no content, which is recoverable.
The frame-rate spin box is 42 points of every run above (its 34 and the gap
after it, at a body advance of 8), and what was measured was measured before it:
644 the floor and 753 where the output box joined. 686 is fourteen under
`CONTENT_MIN_W`. It and 795 are measured on X11 (2026-12-02, the testbed's
`--width` through the port's `controls`): 600, 685 and 686 all open at 686,
every control drawn from 11 to 528 and the window buttons at 540, and the
stress round's hand at the corner stops at 686 as well. 713, the window
that is the output, is the run's arithmetic and not measured.

Static asserts pin `DECO_MIN_*` to the constants they are derived from and
`CONTENT_MIN_*` above them; the run's width is the baked font's advance and
no constant, so `deco_min_window()` asserts at run time, in a Debug tree,
that the floor is no higher than `CONTENT_MIN_W` — above it,
`fnl_min_content_size_pt()` would offer an area the window refuses. Not where
the window is the output, whose size is its mode's and not the floor's to refuse
(its 713 is over 700).

The floor grows once after `open()`: the GPU box joins the run when the
renderer's first pick publishes its list, and the window server, told the
floor at open, is told it again then (`apply_size_bounds()` from
`fnl_init()`); missed, X11's manager held the window to 556. Measured by the
corner carried to the window's own left edge (a check the round owes, TODO.md):
683, and 644 once the titlebar's antialiasing became one box, on X11 for
both renderers and on Win32 on both laptops. Confirmed by a width sweep of
the testbed's `--width` (2026-11-22):
requesting 700 and 690 opened at those widths and 670 and 650 both clamped to
683, and at 683 the bar drew every control it should -- the four checkboxes it
then had, the GPU box, the size box and the four window buttons -- with no
overlap or truncation, the output box already given way. With no window manager
(bare X11) the library resizes its own window in steps of 16 pixels
(`MANUAL_WIDTH_STEP`) and keeps the floor to the step: 656 for the 644 it then
was, 688 for 686. On the Mac the borderless window is resizable, which
fullscreen needs, and AppKit's own edge resize took it to 43 points: it
holds the window's `minSize` and nothing else, which `hold_floor()` now
sets at open, with the scale and whenever the floor moves; 683 since.

The floor applies wherever there is a titlebar, the library's or a caller's,
which is every windowed frame. In fullscreen there is nothing to keep grabbable,
the size is the monitor's, and no floor is asked for.

*When* it applies differs by backend, and the difference is deliberate:

| | mechanism | behaviour |
|---|---|---|
| Wayland | `xdg_toplevel.set_min_size`, enforced again on the configure | the drag stops |
| X11 | `WM_NORMAL_HINTS`, honoured by the manager during the drag | the drag stops at exactly the floor (686x34 once the GPUs are listed) |
| Cocoa | `minSize` for AppKit's own edge resize, and the library's edge drag held to the same size (`cocoa_begin_resize()`) | the drag stops |
| Win32 | a timer grows the window back after the drag, armed from `WM_SIZE` and again from `apply_size_bounds` when the floor itself moves | the drag goes below and springs back |

`ptMinTrackSize` is deliberately **not** set on Win32. Bounding the resize means
the client's idea of its size and the window's can disagree while the size is
changing, and a titlebar is then painted into a window smaller than the floor.
Nothing bounds the drag, so the two cannot diverge; the
timer asks `GetAsyncKeyState` for the mouse button to tell a finished drag from
a paused one. `WM_EXITSIZEMOVE` is not usable for this — `WM_ENTERSIZEMOVE`
arrives reliably and its partner does not, and a bracket whose closing half can
go missing would leave the floor switched off for the window's life. One refused
grow-back is taken as the answer until the window is next seen at or above the
floor.

### Give-way rules

With the floor this low, every layout threshold above it is reachable, so each
one has to be a *give-way* rather than an assumption. The rule, throughout:

**buttons and the library's controls never yield (but for the output box under
a window server, below 795); the title yields to those; a caller's run yields to
all three; a reminder yields to what it reminds you of; everything yields to the
titlebar.**

So a narrowing window loses the caller's controls first, then the title, and
never the library's controls or the close button, which the floor holds. The
title goes before the controls because it is a label, already on the window
server's own lists, where a checkbox gone is a knob the user cannot reach.
The first three are the library's and are contract:
`fnl_titlebar_reserve()` answers false rather than handing back a rectangle that
would overlap what is already there, which is how a caller reads the rule
instead of inferring it. Calling it every frame from `on_overlay` is the
natural way to use it, so it stores the width only when it moved: the pump's
hit test reads the same word. Measured on 2026-11-05 through the testbed's
`--reserve-log`: with its title, a 120-point caller's run is invisible until
the window is about 1300 points wide -- the run yields to the title long
before the output box gives way at 734 (753 since the antialiasing box, 795
with the frame-rate spin box, by the run's arithmetic) -- and where it is
visible its left edge holds 855 points in from the window's right edge as the
window widens. The last two are a caller's own, and `testbed/overlay.c` is one
worked answer.

Every rectangle in the bar is a pure function of the window width and of a few
figures that hold from frame to frame (the title's width, the width reserved,
whether the GPUs are listed), which is what lets both threads compute it — the
render thread to draw and the input thread to hit-test — with no rectangle
shared between them, so a control can never be drawn where it cannot be clicked.

A layout figure derived from a measurement wants **re-measuring whenever
anything joins the row it is measured against**. Adding one control to the
titlebar group moves its give-way threshold by the control's full width, and
nothing looks wrong until the margin has been spent: the failure is silent right
up to the point where it is a collision.

Two thresholds are worth naming because their cost is not cosmetic, and both
come from the overlay's ordering invariant (see *Recording*): a rectangle meant
to sit *over* something has to flush first or it lands underneath. An open
drop-down reaching back over the help panel is one; the help panel colliding
with the status readout is the other, and there the help panel gives way — a
reminder that covers the thing it is reminding you about is worth less than
nothing.

### Scale

The scale is the desktop's: `wp_fractional_scale` on Wayland where available and
the output's integer scale otherwise, `GetDpiForWindow` on Win32, the `Xft.dpi`
resource on X11, `backingScaleFactor` on the Mac, and 100% on KMS, where a bare
output's millimetres are no better a guess than X11's below. It is carried as
**120ths** — 120 is 100%, 180 is 150% — because that is exact where a float is
not, and every layout figure is derived from it by integer arithmetic.

It is a **render scale**, not a DPI setting, and it holds in fullscreen as well
as windowed: the surface keeps whatever logical size it was given and only the
buffer behind it changes resolution.

A window moved to an output of another scale is rebuilt at that output's.
This desk with its 4K panel at 200% and the other monitor at 100%
(2026-12-02, the round's output section): fullscreen moved onto the 100%
monitor, the Wayland window went to 1920x1200 pixels and `scale 120`, and
back on the panel to 3840x2160 and `scale 240`, each with one resize at the
old scale before the new one came. X11 has one scale for every output, the
desktop's: Xwayland reported the 100% monitor at the panel's density, 1920x1200
points at 240, and no scale event came.

The testbed's `--scale=<n>`, from 1 to 8, overrides it, by the `FNL_SCALE120`
any program reads from its environment. On Wayland the **window keeps the size
it would have had** and only the buffer grows: `--scale=8` is a 1280x754-point
window over a 10336x6128 buffer, not a 160x124-point one. Sizing the window from
the override instead made a high scale open a window a fifth of the width asked
for. Below 1.0 is refused: the buffer would be smaller than the window stretched
over it, and everything the library draws is laid out in points and rounded to
whole pixels, so the decorations end up with fewer pixels than they have
features.

On X11 the scale is read from `Xft.dpi` on the root's `RESOURCE_MANAGER`, where
96 is 100%, and re-read on the `PropertyNotify` that says it changed.
Deliberately **not** derived from the monitor's physical size, which RandR does
report: a DPI computed from millimetres is right on a laptop panel and absurd on
a television that reports 160x90 mm.

**Mixed DPI is not expressible on X11.** `Xft.dpi` is one resource for the
screen, so a window crossing from a 1x monitor to a 2x one keeps the one scale;
Wayland, Win32 and the Mac each have a per-monitor answer. There is no
per-monitor figure to read and nothing to negotiate — the limitation is the
protocol's, not a choice here.

The pointer is the window server's, and its size is part of the scale. X11's
shapes come from the core cursor font, whose glyphs are fixed-size. At the
font's own size the glyph cursor is the server's own, made in two void
requests and costing no wait; at another scale the shape's two glyphs are
drawn into one double-height pixmap, read back in one reply and scaled by
nearest neighbour to the scale in force, and when the desktop's scale moves
every shape cut is dropped, the one shown cut again at once and the others as
they are next asked for (`cursors_rebuild()`). The alternative was libXcursor
or libxcb-cursor opened at run time, and neither can be told a size without Xlib
or a process-wide environment variable; scaling the font's own bitmap keeps the
backend "core xcb and nothing beside it". Wayland's cursors are the compositor's
and are already the scale's, Win32's and the Mac's are the system's and
likewise. KMS draws its own, at one size whatever `FNL_SCALE120` says.

Every scale that arrives from outside — `FNL_SCALE120` in the environment,
`Xft.dpi` out of the root's resource database, `wp_fractional_scale`'s
preference, `wl_output.scale`, Windows' DPI and the Mac's backing scale — is
first held to **`SCALE120_MIN` to `SCALE120_MAX`** in `app.h`, which is 0.5 to
8.0. All of them are somebody else's number and every layout figure is
multiplied by whichever comes out, so an absurd one is a signed overflow in
`create_swapchain()` rather than a window at an odd density — and at startup
there is no device yet whose ceiling the clamp below could cut it against. The
floor is 0.5 rather than the 1.0 this section refuses `--scale` below, because
0.5 is a figure the library itself may arrive at: the device clamp stops there.
A bound that refused what the library produces would be a bound in two minds.
All but one are clamped; X11's resource is refused outright, since a desktop
that publishes nothing already has 100% to fall back on.

A scale whose buffer is past the device's `maxImageExtent` is **cut back to one
that fits**, in `clamp_device_scale120()`, before the size it belongs to is
published. Cutting the *scale* rather than the *extent* is the point: the
overlay converts the allocated extent back to points, so clamping the extent
alone leaves the layout drawing for a window the buffer no longer matches —
every decoration too large, and a reticle clamped against the scale but drawn
against the extent running off the end of the buffer. The extent clamp remains
as the backstop for a ceiling that moves between the resolve and the build, and
it brings both axes down **proportionally**, one factor, because clamping them
independently distorts rather than losing detail evenly.

Only Wayland has a ceiling to bind. There the window is negotiated in points and
the scale multiplies the buffer behind it. On every other backend the window is
physical: its pixels are the server's (or the mode's), the buffer is exactly as
many of them whatever the scale, and the scale decides how many *points* that
is.

Layout runs in logical points throughout, so the overlay converts back from the
extent that was actually allocated — **rounding to nearest**, since `scale_pt()`
rounds on the way out and truncating on the way back loses a point whenever that
rounding went up.

The scale is resolved and published in the same locked update as the size, and
after that size is settled, since the device ceiling bounds the buffer.
Published a beat apart, the frame caught between them draws the new size at the
old scale.

### Outputs

`wl_surface.enter` / `leave` are tracked as a **set**, not as one current
output: a window straddles two monitors for as long as a drag between them
takes. The app follows whichever has the highest scale, and a tie keeps the
output already followed. A surface on no output at all keeps its last choice
rather than falling back to 1.0, so coming back costs no rebuild.

The tie is not only a drag's. The grab ring lies outside the window geometry,
so a window maximized against the edge a neighbour shares overhangs it by the
ring, and mutter enters the surface on both for as long as it is maximized --
and leaves and enters the neighbour again while it is. On this desk HDMI-1 is
left of DP-1, both at scale 1: a window maximized on HDMI-1 was entered on
DP-1 too, the registry's first won the tie, and the window reported DP-1's
3840 points for its 1920 (a `tsan` round of 2026-12-01, the window opened on
HDMI-1 by mutter; made again on 2026-12-02 by the port, fullscreen onto HDMI-1,
maximized, out of fullscreen). Kept, it reports HDMI-1.

That choice decides the scale where the compositor has no `wp_fractional_scale`,
the size bounds, and the output the window reports with its refresh and its mode
(the GPU ranking's display), and nothing else. `F11` names **no** output (a
fullscreen window's `fnl_request_output()` is the one that does):
`xdg_toplevel.set_fullscreen(NULL)` leaves the screen to the compositor, whose
answer for a straddling window is the one it is mostly on — which is also the
one it will restore to. Naming the followed output there is a category error:
between two monitors of equal scale the followed one is whichever the window
entered first, so a window dragged almost entirely onto the other screen would
fullscreen back onto the first, and leaving fullscreen restore it there.

The room a window has to fit inside comes from `xdg_toplevel.configure_bounds`
(xdg_wm_base v4 and up, with the output's mode standing in when the compositor
gives none), `_NET_WORKAREA` intersected with the monitor the window is on for
X11, `MONITORINFO::rcWork` on Win32, and the screen's `visibleFrame` on the Mac;
on KMS it is the mode. Bounds larger than the followed output's mode are
another output's and stand for nothing: mutter sends the work area of the
monitor a window's saved, unmaximized place is on, so a window fullscreened
onto HDMI-1 from DP-1, maximized and taken out of fullscreen was told DP-1's
3773x2134 while it filled HDMI-1's 1920x1166 (2026-12-02). The mode stands in
for those, as for none.

X11 monitor names and rectangles come from RandR 1.5 `RRGetMonitors` — the
connector, `HDMI-1`, the same string `wl_output` reports. A server without it
falls back to the screen, which on a multi-monitor display is the *bounding box*
of every monitor and overstates the room by whatever lies between them.

The X11 window's position is tracked rather than asked for. A reparenting
manager puts the client inside a frame, so a non-synthetic `ConfigureNotify`
carries coordinates relative to *that*, and `TranslateCoordinates` would be one
round trip per step of a drag. The frame is watched instead — its own
`ConfigureNotify` carries the root-relative origin — and the two are added.

**A change of output is an event**, `FNL_EVENT_OUTPUT` (0.9): diffed once a
frame in `events_post_state()` like the other notifications, by the name
and by the size, since two monitors alike in size are still two. The event
carries the size and not the name, which has no upper bound an event could
hold; `fnl_output_name()` is how it is read, as the clipboard's text is.
A monitor plugged in or out is `FNL_EVENT_OUTPUT_LIST`, by a generation the
published list carries (`App::out_list_gen`), since the output the window is on
may not have changed.

### Pointer capture

Five backends, five mechanisms, one model: the application owns where its
reticle is, and the pointer stops reporting a position and starts reporting
movement.

| | how |
|---|---|
| Wayland | locks the pointer, which then does not move at all, and `zwp_relative_pointer_v1` delivers relative motion, its unaccelerated delta taken |
| Win32 | clips the cursor to the window and takes deltas from raw input, because a clipped cursor stops moving at the edge |
| X11 | grabs the pointer confined to the window and takes each delta from the previous motion event's landing, warping the pointer back to the middle only once it has left the middle half of the window |
| Cocoa | detaches the cursor from the mouse (`CGAssociateMouseAndMouseCursorPosition`) and hides it, and the events' deltas are the movement (*macOS*) |
| KMS | hides the cursor it draws itself; evdev's relative motion is the movement, as it is when not captured, and for a device that reports positions their difference |

**The movement is the hand's where the system has it.** Wayland's
unaccelerated delta, Win32's raw input and KMS's evdev are the device's
counts before any pointer curve, which is what a camera turned by the mouse
wants: the same flick turns it the same angle however fast it was made.
X11 and Cocoa report the desktop pointer's accelerated movement and nothing
under it -- core X has positions alone, its raw motion being XInput 2's,
which the X11 backend does not encode, and AppKit's deltas are the cursor's
-- so there a caller's camera turns on the desktop's curve. A Wayland
compositor with no unaccelerated figure for a device sends zeros beside a
movement; the accelerated delta stands in, and the log says so once.

**The confinement goes with the focus; the capture does not.** Win32 lifts
its clip and shows the cursor, Cocoa associates the mouse again, X11
ungrabs and gives its window an arrow, and Wayland's compositor suspends a
persistent lock by itself; each takes it back with the focus, and the
reticle waits where it was. A confinement outlasting the focus holds the
pointer over a window the user switched away from: `ClipCursor` is global,
and an X grab is the server's. Ending the capture instead would make every
alt-tab a release. X11's grab can be refused at the focus-in while a
manager's switcher still holds the pointer; it is tried again at that
manager's keyboard ungrab and at the next motion over the window, and the
deltas start from where the grab found the pointer, not from where it was
left. A release while suspended puts nothing back: the pointer is the
user's, elsewhere.

There is deliberately no `fnl_warp_pointer()`: Wayland's core has no such
request, and `wp_pointer_warp_v1` is one the compositor may not offer and may
ignore (*Driven from inside*, whose port alone asks), so releasing a capture
there can only *hint* where the desktop cursor should reappear. X11 warps
exactly, so the cursor comes back precisely where the reticle was, and so do
Win32 (`SetCursorPos`), Cocoa and KMS, whose cursor is its own. On Win32 that is
not cosmetic: the hidden cursor moves by Windows' acceleration and stops
where the clip stops it, so left where it was it can stand on the bar or
an edge, and the next press there -- in a VirtualBox guest, one the
emulated mouse delivered late -- enters Windows' sizing loop. Measured
in the win10 guest on Direct3D 12, where the round pushed the hidden cursor
to the bar's top-left before F9: left there, two rounds of four lost the
window to that loop on the top edge, its first height the old one less the
y of the round's next report; put back at the reticle, the cursor came
back at (534, 241), in the scene, and eight rounds of eight passed, with
win11 and Vulkan beside them (2026-10-29). The X11
warp generates a motion event of its own, recognised by landing exactly on
the middle; that drops one genuine motion that happens to end there, which
is the standard trade.

**What the warp is not for.** The obvious arrangement — warp after every
motion, take the delta from the middle — is wrong, and wrong in a way a driven
harness cannot see. A warp is a *request*; the server runs it when it reaches
it, and every motion event already in flight when it was sent carries a
position from before that happened. Measured from the middle, each of those
re-counts the whole distance the ones before it already reported: a pump turn
that collected `n` motion events moves the reticle `(n+1)/2` times too far, and
`n` is however many that turn happened to collect. At one event per turn — what
a harness produces that drives one step and reads back — the
factor is exactly 1 and nothing looks wrong. At a 1000 Hz mouse and a 60 Hz
pump it is around 8, varying turn to turn: mouse-look far too fast, and
differently so every frame.

So the delta comes from the previous event's landing, where the positions
telescope and the arithmetic does not care when the warp lands. The warp is
then only what it was ever needed for — keeping a confined pointer away from
the window edge it would otherwise stop at. It goes out when the pointer leaves
the **middle half** of the window, and is flushed on the spot rather than at
the end of the pump: that leaves a quarter of the window in the direction of
travel as room for the events still in flight, and a warp sitting in the output
buffer behind a burst of motion is a warp the pointer spends that whole burst
travelling without. A confined pointer that reaches the edge reports nothing at
all, which is a reticle that stops dead mid-flick.

There is one way in, and no way out by the pointer. Clicking into the
presentable area captures and starts the reticle where the click was, unless the
caller claimed that point for a control of its own (`fnl_claim()`) or the whole
area is its interface (`FnlInitDesc::content_is_ui`); clicking the
titlebar does not. `F9` releases, and so do `fnl_release_pointer()` and exiting
-- and on Wayland a seat losing its pointer, and on Win32, where a process holds
one capture, another window's.
Splitting them that way means nothing the pointer does can end a capture by
accident, and nothing the keyboard does can start one over a window the user was
only pointing at. There is deliberately no call that *takes* the pointer: a
library that could grab it unprompted is one that will.

The Wayland lock is created with **no** region. A lock's region says where the
pointer must be for the lock to *engage*, not where it may then go — a locked
pointer does not move at all — so it would buy nothing. Bounding is the
reticle's business.

**The reticle is the core's, once for every backend**
(`app_reticle_start()`, `app_reticle_move()`, `app_reticle_clamp()` in
`src/core/app.c`); a backend supplies deltas in pixels and nothing else. It is
kept in fractional pixels, bounded to the area's last pixel on every side, and
published **rounded to the nearest pixel and only when that pixel changes** —
so a captured motion takes `App::lock` when the reticle moves on screen rather
than once per event, and a 1000 Hz mouse does not contend with the frame latch
a thousand times a second.

**Two units, and they are not interchangeable.** The reticle the library tracks
(`App::cur_px`) is in **pixels of the presentable area**, because that is the
space it is clamped in and the only one where "every pixel and no more" means
anything. `FNL_EVENT_RELATIVE` is in **logical points**, because every
*position* a caller is given is in points and a caller integrating deltas to
move its own reticle needs the same space. Wayland and Cocoa deliver points;
X11, Win32 and KMS deliver pixels and convert for the event. They are the same
number at 100% and nowhere else, which is what makes the mistake invisible until
it is not.

The size the reticle is clamped to has to be the one the render thread
actually draws, which is what `app_content_px_rect()` answers: both edges are
rounded after the titlebar and the grab ring have shifted them, so at 1.25 and
1.75 the span differs by a pixel from the same two edges without them.

The reticle is re-clamped on **every** configure, not only on a fullscreen
toggle: a drag-resize shrinks the area under it continuously, and a size picked
from a caller's own list does it in one step. Clamped and deliberately never
re-centred — what `App::cur_px` decides is where the *desktop* cursor is put
back when the capture ends, and the reticle a user is looking at is the
caller's, moved by the same deltas from its own copy. Moving one and not the
other makes them disagree: the caller's reticle stays where it was and the mouse
pointer reappears in the middle of the window. Only while captured; with the
pointer free the desktop owns the cursor.

A caller keeping a reticle of its own has the matching problem one level up,
and it is told in time: `FNL_EVENT_RESIZE` is posted ahead of the callbacks of
the first frame built at the new size, so a drain at the top of `on_overlay`
sees it before anything is drawn there. A position kept in pixels therefore
*can* be right — by re-clamping on every one of those events, and a caller that
misses one draws its crosshair outside the area, where it is clipped away:
a captured pointer with no cursor and no crosshair anywhere on screen.
`testbed/overlay.c` stores its crosshair as a *fraction* of the
presentable area instead, which needs no handling at all: a fraction means the
same thing at any size, so a fullscreen toggle, a drag-resize, a scale change
or a pick from the size list all leave the crosshair where it was relative to
the picture.

Capturing needs both Wayland protocols; without either the click is an ordinary
click. The lock alone is not worth taking: it freezes the pointer and the
reticle is moved by nothing but the relative reports, so locking without them
hides the cursor and draws a reticle that cannot move.

### The event queue

Input is a queue an application drains, not a callback it is called through:

```c
FnlEvent ev;
while (fnl_poll_event(app, &ev)) { ... }
```

`on_overlay` is where to drain it. That is the turn in which an application
lays out and draws what the input changed, so draining there answers a click
with the *same* frame rather than the one after it.

**A queue, because a callback costs every caller a lock.** A callback runs on
the pump's thread, and the state a click changes is the state the next frame
draws from — two threads with nothing between them. The library cannot lend its
own lock, since a caller's hit test would then contend with the frame latch, so
every caller would need one of its own. Draining in `on_overlay` collapses that
to one thread: input and drawing are the same turn, so there is nothing to
share. `testbed/overlay.c` is the worked case — its state has no lock, and is
atomic fields only because every window's render thread draws from the one set.

**One stream carries both halves.** Beyond input, the queue carries what the
*library* did — `FNL_EVENT_RESIZE`, `FNL_EVENT_SCALE`, `FNL_EVENT_WINDOW`,
`FNL_EVENT_ANTIALIAS`, `FNL_EVENT_SCENE_SIZE`, `FNL_EVENT_CAPTURE`,
`FNL_EVENT_OUTPUT`, `FNL_EVENT_OUTPUT_LIST`, `FNL_EVENT_GPU`, `FNL_EVENT_COLOR`,
and two that are no figure's change and are posted where they happen:
`FNL_EVENT_IMAGE_LOST` where the device goes (`app_event_post()`) and
`FNL_EVENT_CLAIM_FOCUS` where Tab moves the focus. A click on a titlebar control
and the antialiasing change it caused are one story, and splitting them across
two mechanisms would leave an application correlating them by hand.

The others are **diffed once a frame** in `events_post_state()` rather
than posted at each site that could cause one. The sites are spread across the
backends, the frame loop and the public setters, and a notification added at
each is one missed at the next that somebody adds — but every one of them shows
up in the figures the render thread publishes, so the diff runs there and cannot
be bypassed. The diff is taken as each frame's figures are published, ahead of
that frame's `on_record` and `on_overlay`: a change the window server made
arrives with the first frame built from it, and a change a caller makes from
inside a callback is reported on the frame after, which `fnl_poll_event()`
states rather than hides.

**Where to drain depends on what the input moves.** `on_overlay` is right for
anything the overlay draws, and a frame late for anything the scene draws,
because `on_record` has already run. A program whose input moves its scene
drains at the top of `on_record` and again in `on_overlay`; they are the same
thread. A waiting event brings a frame if either callback is registered.

**Motion coalesces; nothing else does.** Consecutive `FNL_EVENT_MOTION` collapse
to the newest position and consecutive `FNL_EVENT_RELATIVE` sum their deltas, so
a 1000 Hz mouse against a 60 Hz drain cannot flood the ring — and neither loses
anything, because the newest position and the total movement are what those two
events *mean*. Merging a button press with anything would lose an edge, so
nothing else is merged.

**Overflow drops the newest and says so.** Dropping the oldest loses the start
of a gesture and keeps its end, which is how a release arrives for a press
nobody saw. The count comes back as one `FNL_EVENT_LOST` in the stream, so a gap
is reported rather than inferred, and nothing goes in after the gap until the
ring is drained and it is reported. The ring holds 255 (256 slots, one kept
free), which is many frames of everything that does not coalesce. A diffed
notification is never in that count: one that finds no room, or a gap not yet
reported, is not dropped -- its diff stands and a later frame posts it
(`state_push()`). A clipboard's answer and `FNL_EVENT_IMAGE_LOST` are counted
and still come, after the report (`App::ev_clip_owed`, `ev_image_owed`): nothing
re-asks for either.

The queue has a mutex of its own rather than sharing `App::lock`. That one is
held across the frame's whole latch, and an input burst waiting on it would put
pointer latency behind the render thread's turn. It also starts a cache line
of its own in `App`, with the ring's indices: the pump takes it per event, and
sharing a line with atomics the render thread stores would have each thread
taking the line from the other.

**The input enums are pinned by value.** `FnlKey`, `FnlButton`, `FnlEventType`,
`FnlAntialias` and `FnlCursor` all write their numbers out. A caller stores
these in its own config and links against a shared object it did not compile,
so a value that moved because a member was inserted in the middle would
silently remap somebody's keybindings. Append, never insert, never renumber; a
type an application does not recognise is one from a newer library than its
header, and is ignored. `FnlButton` names left, middle and right; any other
button posts no event on any backend.

### Input latency

**From the hand to the drain.** `fnl_input_latency_ms()` is how long an
input takes to reach the caller: from when the key went down, the button,
the wheel or the pointer moved, to when `fnl_poll_event()` hands it over,
which is the input's arrival in the scene. It covers the window server's
delivery, the pump's wake and dispatch, and the wait in the queue for the
next drain, which on a window drawn on vsync is most of it. What comes
after -- the recording, the GPU, the present and the scan-out -- is the
frame's, and the two cost figures beside it say what that costs. Measured
to the photon instead it would want a signal of the present that only
Wayland's presentation-time gives, and what an input changes in the
picture is the caller's scene, not the library's.

**The start is the input's own stamp, where the library shares its
clock.** Each backend turns the stamp into an age at the moment it reads
the input (`app_input_age()`), from a clock of its own system and no
other, and core takes the age from now:

- Wayland's `wl_keyboard` and `wl_pointer` times, and the X server's, are
  milliseconds of `CLOCK_MONOTONIC`, wrapping in 32 bits; the age is the
  difference in 32 bits, from the middle of the stamp's millisecond
  (`loop_input_ms()`). The relative pointer's are microseconds.
- evdev's, under KMS, are `CLOCK_MONOTONIC` too, which `EVIOCSCLOCKID`
  already asks for the double-click (`loop_input_us()`).
- Win32's `GetMessageTime()` is on `GetTickCount()`'s clock, in its steps
  of about 16 ms whatever `timeBeginPeriod()` asks: one input reads as a
  whole number of steps, and a mean over many reads through, since both
  readings fall anywhere in theirs. So on Windows the time comes from raw
  input instead (below), and the tick is what is left where that will not
  run.
- Cocoa's `NSEvent.timestamp` is the system's uptime, as
  `NSProcessInfo.systemUptime` is, stamped as the pump dispatches it --
  a key, modifier, mouse or wheel event only (`is_input_event()`), as Win32
  stamps its key and mouse messages only (`is_input_msg()`): an AppKit- or
  system-defined event's age is not an input's.

Wayland does not say which clock its times are on. An age past a second
(`INPUT_AGE_MAX`), or below zero by more than the stamp's rounding, is
taken for a clock the library does not share, and that input counts from
when the pump read it, which leaves out only the server's delivery; in 2^32
milliseconds a foreign clock lands within the second by chance once in four
million. A stamp is the next input's that the backend hands in within 2 ms
(`INPUT_STAMP_FRESH`), one handler's work, so that an input with no stamp
of its own -- the motion a Wayland enter posts -- never takes another's.

**What counts, and once.** A key's press and release, a button, a wheel
step, a motion: what a hand did. Not a repeat, which the library or the
server times; not text or a composition, which the key that made it has
counted; and no notification. Coalesced motion counts each movement it
carries (`App::ev_born`): the newest alone would read short by however
long the queue held the rest.

**Published as the costs are.** The mean over the inputs handed over since
the last figure, published with the cost figures' window -- the frame-rate
window (`FPS_WINDOW`, 0.333 s) while frames are drawn, at once where there
was none, and at rest after a `COST_WINDOW`
(`events_latency_publish()`) -- into the draw state, so a
change re-records the frame that shows it; kept while no input arrives. A
re-record for it alone is a figures frame, as theirs is, and owes no
other. `--frame-times` logs each figure, `input 8.58 ms over 13 inputs, 13
stamped, longest 15.84`: how many were stamped says whether the server's
clock was the library's.

Measured on schenker under weston, the testbed on Vulkan on the GTX 1050
Ti, 60 Hz, by uinput: every input stamped; a key or a button 0.3 to 6 ms,
a wheel step 8 to 11, motion, plain or captured, 8 to 9 with the longest
at 15 to 17 -- half a period and one. An input that wakes a window at rest
is drained by the frame drawn for it at once; a stream of them, by frames
paced to the display, each waiting on average half a period for the
drain.

By kind elsewhere (2026-10-31, `1d987ac`, the testbed with
`--frame-times`, one kind at a time, an input every 0.3 s, so each wakes
a window at rest; each figure given to the kind echoed before it). On the
Mac, Metal on the HD 630, the agent's posted CGEvents, `NSEvent.timestamp`
against `systemUptime`: a key 1.78 ms (61 of 62 stamped), a wheel step 1.58 (23
of 23), a button 3.69 (39 of 39; the tail of 12 to 15 ms two presses in
one figure, a period apart), motion 3.02 -- half of it unstamped, the
agent's moves being a warp and a posted move of which one carries no
event of its own, read and not traced. Both clocks are the library's.
On aspire (the GTX 960M on NVK, 60 Hz, uinput, every input stamped, two
runs each), bare Xorg: a key 1.9 to 2.0 ms, a middle button 2.0, a wheel
step 1.4 to 1.7, motion 8.8 to 9.3; KMS by the copy path: a key 5.0 to
5.7, a button 4.3, a wheel step 2.7 to 3.0 (median 0.4, the drain with no
frame in the way), motion 8.7. Keys, buttons and steps a quarter second
apart are each drained by the frame drawn for it, which on the copy path
is a longer one; motion, a stream, waits half a period, as on weston and
the Pi. On this desktop (RADV, DP-1 at 60 Hz, the portal's hands, every
input stamped but the motion a Wayland enter posts): GNOME's Wayland a
key 0.85 ms, a button 1.56, a wheel step 0.59, motion 0.65; XWayland
2.18, 1.15, 0.43 and 2.29 -- mutter's and the X server's times on the
library's clock, each input drained by the frame drawn for it. On
aspire's Windows, both renderers on both GPUs: at rest 0.4 to 2.8 ms of
every kind, drawing at 60 Hz 7.5 to 9.5 ms -- half a period -- and the
renderers within 1.4 and 1.7 ms of each other in no one direction. The
drain is the frame loop's, which is the same under every renderer.

Whose clock the server stamps with, everywhere else, read off the rounds'
own `--frame-times` logs (2026-10-30 and 31, `build/drive/`): every input
of every kind the round's hands send counted, and how many came stamped.
Xorg on the bare machines, 507 of 507 and 509 of 509; XWayland on this
desktop's GNOME, 395 of 395 and 396 of 396; evdev under KMS, 740 of 741 to
744 of 744, on both kernel drivers; GNOME's Wayland, 233 of 242; weston,
278 to 285 of 304 to 307. So every server's clock is the library's, and
what goes unstamped is what the code says has no stamp of its own -- on Wayland
the motion an enter posts. A round's mean is no figure: it holds the inputs
around every resize, move and loss the round makes, and the longest is a
GPU move's.

Motion by kind, on the Raspberry Pi 4 (2026-10-31, `bench_sweep.c --hands`, the
testbed on Vulkan on the V3D, 20 measures of 30 moves each): on Xorg at 60
Hz 9.2 ms, 7.9 to 10.3; on KMS, its HDMI output forced on at 30 Hz, 16.5
ms, 15.2 to 17.5. Half a period and a millisecond on each, as on weston:
the wait for the next drain is the figure, wherever the stamp comes from.

**On Windows, raw input on a thread of its own** (`win32_rawin.c`). Raw
input carries no time, but a thread that does nothing else is woken by
each report as the system hands it over, so `now_seconds()` there is when
the report reached the process, to a fraction of a millisecond. The
window's thread, which pumps and dispatches everything else, reads the
message the report becomes later, and that wait is part of what is
measured. Each input message is matched to its report: a key by its
scancode, extended bit and direction, a button or the wheel by its
transition (by the device's button, which Windows swaps in the messages
and not the reports for a left-handed mouse), the oldest alike within two
tick steps of `GetMessageTime()`'s age (`TICK_SLACK`, 35 ms), and the same
key's before it spent. A `WM_MOUSEMOVE` takes every movement since the
last within that slack and counts each (`app_input_ages()`): the pump
waits in `GetMessage` and is woken by each move, so an older movement put
the pointer where this window was not -- another window, or the bar's drag
strip, which Windows answers with `WM_NCMOUSEMOVE`. A message with no
report keeps the tick's age; `--frame-times` says at close how many were
matched and how many were not (`raw input: 172 inputs matched to their
reports, 2 messages left to the tick`).

The process has one raw input registration a device, and the last made
wins, whoever made it; a removal is the process's too. So the thread
takes only a device the program has not registered for itself before the
window opened, gives back at close only a registration still its own,
and where it holds the raw mouse a captured pointer's motion, which was
read as `WM_INPUT` on the window, is handed from it (`FNL_WM_RAW`) and
drained ahead of every input message while captured, so a click lands
after the motion before it; where it does not, a capture registers on the
window as before. Only movement is handed on -- a button's report moves
nothing, and posted as motion of nought it would count as an input -- and
a report the queue has no room for is added to its newest, so the window
is handed the movement late and never short. The thread runs above
normal priority, since its time is the report's only while it is woken
at once. Not `RIDEV_INPUTSINK`: the reports reach the thread only while
one of the process's windows is in front, as the window's own did, so
nothing typed into another program reaches the library. A program that
registers raw input of its own after the window opened takes the device
from the thread, as it took it from the window before: its inputs then
keep the tick's age, and a capture, which asks the process who holds the
mouse, reads its motion from the process's registration pointed at the
window. One registration a device is all a process has, so it is the host's and
not a window's: `raw_point()` points it at the capturing window, and
`raw_give()` puts back the program's own, what it had when it last held the
device, when no window captures, so a window opening, closing or taking the
focus cannot take another's capture away. Seen on aspire (2026-10-31, a probe of
the library's that registers both devices on a window of its own, before
`fnl_init()` and after): a key typed into another program in front reaches
no report and counts no input; registered before, the library leaves both
devices to the program; after, the program takes them from the thread; and
the capture works in both. Before the give-back the program's mouse ended
at the first capture, for the life of the process.

Measured on schenker under Windows, the testbed on Vulkan on the GTX 1050
Ti, 60 Hz, driven by the agent's `SendInput` (which Windows hands to raw
input as it would a device's): 172 inputs matched, the 2 left to the tick
`WM_MOUSEMOVE`s Windows made with no report behind them; a key, a button
or a wheel step 0.2 to 0.6 ms once the window had drawn its first few, read
to the microsecond where the tick could say only 0 or 16; motion, plain or
captured, 7 to 10 ms with the longest at 14 to 17, as on weston. The
stress round there passed, capture included.

**What the thread costs, and why it stays registered.** It is woken by every
report, whether or not anything reads the age: at an 8 kHz mouse that is some
8% of a core, a figure reckoned from the wake rate when the code was read and
not measured. Registering only while the latency is counted or the pointer is
captured would spare it, and would coarsen every other input's age to the
tick's 16 ms steps, which is the figure this thread exists to replace; and the
ownership rules above would have to hold across each registration made and
given back. Kept as it is.

**The clock, read when the caller chooses.** Every stamp the library hands
over -- an event's `time` and `input_age`, a frame's `time`, a shown frame's
-- is on one clock, `now_seconds()` less the window's `started_at`, and
arrives after the fact. A program that keeps time by itself, a game ticking
at its own rate, has to put those stamps on its own clock, and a stamp alone
cannot say where that clock stood when it was taken. `fnl_time()` reads the
library's clock at the moment the caller asks, `[any]`, which needs nothing
but the subtraction: `started_at` is written before the window's threads
start and never again. Read beside the program's own clock, once, it is the
offset between the two, and from then on a key's moment (`time -
input_age`) or a frame's arrival on screen is a moment of the program's.

### Keys and focus

A key is delivered by physical **position**, not by what it prints. That is the
only thing evdev codes, Win32 scancodes and Cocoa virtual keycodes all convert
into without a keymap, and it is what a movement key wants: W is the forward key
on QWERTY and the same physical key on AZERTY, where it prints Z. Text entry
wants the opposite and gets it from `FNL_EVENT_TEXT`, which applies the layout:
see *Text entry*.

**The table is a keyboard, and every name in it is a place.** `FnlKey` is the
104-key board plus the key an ISO board has between left Shift and Z, each
named for what a US layout prints there: `FNL_KEY_Q` is the key right of Tab,
which an AZERTY board labels A. Beside it are the three speaker keys
(`FNL_KEY_VOLUME_DOWN`, `_UP`, `FNL_KEY_MUTE`), since a machine with no desktop
has nobody else to answer them. The other media keys, F13 and up (but a Mac's
F13 to F15, *macOS*) and the Japanese and Korean extras arrive as
`FNL_KEY_UNKNOWN`. Values are in the order the keys were added, because the enum
is append-only and a tidy order would have meant renumbering the sixteen it
began with.

On X11 a keycode is the evdev code plus 8 — the protocol reserves 0 to 7, and
the XKB `evdev` ruleset every Linux and BSD server has used since 2008 lays the
rest out in evdev order. So the two share one table,
`src/backend/evdev_keys.h`, and X11's translation is a subtraction in front of
it -- for a key whose XKB name, which the server gives whatever its keycodes, is
not one the backend knows (*X11: xcb, not Xlib*). The codes are written out
there rather than taken from `<linux/input-event-codes.h>`: on X11 they are the
server's numbering, which follows the kernel's by the ruleset's convention and
is no part of it.

Win32's table is set-1 scancodes in two halves, `SC_PLAIN` and `SC_EXTENDED`,
because a message's extended bit is half the code, and three things in it
are Windows' own doing. Pause and Num Lock arrive *swapped* in a message
relative to the wire, so the table is written the way the message spells them
and the focus-time seed skips both rather than ask `MapVirtualKey`, which
speaks the other dialect. The seed skips the keypad's digits, its point and its
Enter too: they share virtual-key codes with the navigation cluster and the
other Enter, so a held Up arrow would read as a held keypad 8 that no release
ever clears. Print Screen is a release with no press, because the
press is the shell's. And where right Alt is AltGr, Windows sends a left Ctrl
press ahead of it. Print Screen's row is the documented behaviour and
**unverified**.

**Shift is held as the person holds it, keypad or not.** A game takes Shift
with the keypad's digits as one chord, so `FnlKey` promises it: no Shift
release or press made up round a keypad key, and no keyboard's fake shift
taken for a Shift. Two things could break it. A PS/2 board sends E0 2A and
E0 AA, a left Shift with the extended prefix, round its navigation cluster:
Win32's `SC_EXTENDED` has no row at 0x2a or 0x36, so one that reached a
message would be `FNL_KEY_UNKNOWN`; the evdev backends name a key by the
kernel's keycode, and what the kernel's PS/2 driver makes of E0 2A is the
kernel's, with no PS/2 board here to see it.

And Windows itself, with Num Lock on, lets Shift go when a keypad key goes
down under it and presses it again when the key comes up, so that the
layout's keypad gives the navigation key. Seen on schenker (Windows 11
26300, 2026-12-08) by SendInput scancodes into a probe window of its own,
whose messages, raw input and key state were logged, and then into the
testbed: the release and the press are a `WM_KEYUP` and a `WM_KEYDOWN` of
the Shift held, scancode 0x2a or 0x36 and not extended, spelt as the real
ones are. Raw input knows them -- the keypad key's make code with
`VKey` Shift -- but the raw thread is the latency's and not always there.
The time tells them: the release made up carries the message time of the
keypad press queued behind it, and the press made up the keypad release's.
So `on_key_up()` peeks at the next key message without taking it, and a
Shift release the caller holds, followed at its own time by a keypad press
(or by the other Shift's release on its way to one), is hidden
(`BackendState::shift_hidden`); the next press of that Shift is the made-up
one and is dropped. A person who lets go of Shift while the keypad key is
down gets no press made up after it, so at the keypad key's release a
hidden Shift that `GetAsyncKeyState()` calls up is released there. A real
release a millisecond-exact step before a keypad press would be taken for
the made-up one and come late, at the keypad key's release.

The same probe showed why a program here never heard the second Shift: the
repeat bit is the virtual key's, both Shifts are `VK_SHIFT`, and the second
one down says it was down already. A Shift's press is now one the caller
does not hold yet, whatever the bit says, which also takes in the press
Windows makes up for the right Shift with both held (it lets that one go
with no message at all). Left, right, both, and a Shift let go under keypad
4, with Num Lock on and off, now reach the testbed as they were typed.

The three evdev paths make nothing up: on 2026-12-08 a uinput keyboard on this desk held left Shift, tapped
keypad 4, 6 and 8 and let go, with Num Lock on and then off, into the
testbed under `FNL_ECHO_EVENTS=1`, on X11 (Xwayland under KWin 6), on
Wayland (KWin) and on KMS (VT 8): each time one Shift press, the three
keypad keys as `KP4`, `KP6` and `KP8` down and up, and one Shift release,
the Num Lock LED read back from the device to say which state each pass
had.

Cocoa has no Num Lock to make anything up for: the keypad's digits are
digits, and the key in Num Lock's place is Clear, which the table names
`FNL_KEY_NUM_LOCK`. On schenker under macOS 26.7.1 (2026-12-08), the
testbed made frontmost through Accessibility and the keys posted as
`CGEvent`s at the HID tap -- Shift as a flags change with its side's
device bit, the keypad keys with the numeric-pad flag, as a keyboard's
arrive -- left, right and both Shifts round keypad 4, 6 and 8 and a Shift
let go under keypad 4, either side of a Clear, each reached the caller as
typed.

**Auto-repeat is delivered only to a text field.** Every binding this library
owns acts once a press, and a held F11 fullscreening thirty times a second would
be worse than useless. So a repeat is never a press: no binding acts on one, the
held set does not move, and with text entry off it is dropped. With it on it
reaches the caller as `FNL_EVENT_KEY` with `repeat` set. The titlebar's spin
box, while it has the keyboard, takes the repeats it edits by in either case,
and the caller hears none of those. Where each comes from: Win32 has them,
marked by bit 30 of the message; Cocoa's events carry `ARepeat`; KMS's kernel
sends them as a value of its own; X11 asks for XKB's detectable auto-repeat,
after which a repeat is a press with no release before it; and no Wayland
compositor measured sends any, so the backend makes them from
`wl_keyboard.repeat_info` with a deadline its pump folds into its wait. Where an
X server refuses the detectable flag (unverified), the release/press pair is
caught by the timestamp they share, which costs exactly one spurious release
event per repeat interval reaching the caller — no binding re-fires and the held
set stays right.

**A key's text repeats when the system would repeat the key, whether or not
`FnlKey` names it.** A yen key is `FNL_KEY_UNKNOWN` and still types a
character a held key should type again. The `FNL_EVENT_KEY` repeat is the
name's: it goes for a key `app_key_repeats()` says repeats, never for the
modifiers and locks, and never for `FNL_KEY_UNKNOWN`, which says nothing a
caller could act on. Win32's characters and AppKit's come round with the
system's repeat by themselves, and the X server repeats by its own per-key
setting; Wayland times its own repeats and KMS's kernel repeats every key,
modifiers too, so those two ask the layout for a key `FnlKey` does not
name (`keymap_key_repeats()`): not where a group's first level is a
modifier, a lock or an ISO level or group key -- what xkeyboard-config's
compat marks `repeat= False` -- and otherwise yes.

`fnl_key_down()` answers for every key, one key at a time. `FNL_KEY_W` held
says nothing about `FNL_KEY_UP`, so a caller that binds both to one action asks
twice. The held set is the only record: there is no movement mask beside it
for the two to disagree.

The held-key set is maintained from both ends of focus. Focus leaving clears it,
since the releases that would have arrived go to whoever gets focus next; focus
arriving seeds it from the keys the server reports as already down. One-shot
bindings deliberately do not fire for a key that was already down when focus
arrived. Neither end posts a key's event — a key that was already down is state
rather than something that happened — so `app_key_seed()` and
`app_keys_clear()` ask for a frame themselves when the set moves; a held-key
readout would otherwise wait for something unrelated to redraw it.

Nothing but the titlebar can show which window has the keyboard — there is no
manager's caption to change colour — so it dims: bar, title and button icons.

**The library's own keys are actions, and the caller binds them.** Six things
happen when a key goes down whatever the program does with it: the window
asks to close (Escape), goes fullscreen (F11), shows the metrics panel (F5),
stops the scene's clock (F2), lets a captured pointer go (F9) and moves the
keyboard focus (Tab, back with Shift). For a game those are six keys taken:
Escape is a pause key and the F-keys are commands. So each is an `FnlAction`,
bound to a key and a set of modifiers in one word per window
(`App::bindings`, `src/core/binding.c`), set by the descriptor or by
`fnl_set_binding()` from any thread and read on the pump. `app_key()` asks
`binding_acts()` of every action in the order the switch it replaced ran
them, so a key bound to two still runs both. The defaults are the old keys
with no modifier, and a binding with no modifier acts whatever is held, as
every key did; one with modifiers acts when exactly those are held, left or
right alike, which is what tells Ctrl+Q from Ctrl+Shift+Q. The focus is one
action and not two because Shift was always its direction: bound with no
modifier, or with modifiers that leave Shift out, Shift steers it, which
keeps Tab and Shift+Tab -- and Ctrl+Shift+Tab, which went back too -- as
they were. `fnl_set_metrics_key()` is the metrics action bound with no
modifier.

**An action's key is still an event.** The library posts the key of every
action it runs, as it always did, and a program that sets no binding sees
nothing change; a program that moves an action onto a chord of its own drops
that chord's press and the key's release itself. It has to follow the
modifiers through the queue to do so, in the queue's order: by the time a
frame drains it a quick Ctrl+Q has let go of Ctrl, so `fnl_key_down()`,
which answers for now, would let the chord through (`examples/game_keys.c`,
which does it). Escape's exception stays Escape's: while text entry is on or
the spin box has the keyboard, the close action does not run on Escape,
which cancels a field; bound to another key it runs.

### Text entry

`fnl_set_text_input()` switches it on, and while it is on a key press is
followed by `FNL_EVENT_TEXT` for each character it types — one code point an
event, as a number and as UTF-8. Held keys repeat, and `Escape` stops closing
the window, because it is what a text field cancels with. It is a mode rather
than a stream that is always there for those last two: both are right for a
field and wrong for a game, and only the caller knows which it is showing.

A flag first. All three effects are decisions the pump takes per key, read
from it, so the mode applies from the next key on — which is why the key that
opens a field does not also type into it. The change is forwarded as well
(`text_input_changed`), for what the backend holds: the compositor's input
method turned on or off on Wayland, a composition still up cancelled on
Win32 and macOS, a held accent dropped where the library composes.

**Windows and macOS do the work and the other three do not.** `WM_CHAR`
arrives with the layout, the dead keys and AltGr already applied; the backend's
share is pairing surrogates, and taking an input method's commit from its own
message (below). AppKit's `insertText:` has all of it applied. X11 and Wayland
hand over *keysyms*, and KMS key codes, and leave the layout to the client, and
the libraries that normally apply it are libX11 and libxkbcommon — neither of
which is on the link line. So `src/backend/keymap.c` is the part of them text
entry needs, once for all three:

- **Keysym to code point** is a table, `keysym_table.h`, generated from the
  comments in X11's `keysymdef.h` and tracked. Tracked because generating it at
  build time would make an X11 header a build dependency of the Wayland
  backend. It is two tables, and a translation unit gets one. The *values*
  are 16-bit `{sym, ucs}` pairs sorted by keysym and bisected, holding only
  what the number alone cannot answer: Latin-1 and Unicode keysyms are
  numbered as themselves, and the function block, where every Shift and arrow
  lives, prints nothing outside the keypad and is answered without looking —
  `tools/mkkeysyms.c` refuses to make a table those shortcuts are untrue of.
  The *names* are wanted only where a keymap arrives as text, so only
  `src/backend/keymap_xkb.c` includes them and a build of X11 alone carries
  none: one pooled string, and rows of two 16-bit fields, an offset into it and
  the keysym. Offsets rather than `const char *`, because a pointer per row
  is a load-time relocation per row in the shared object. Every spelling
  the header has is a row, the ones xorgproto deprecated in 2023 included
  -- `masculine` for `ordmasculine`, `guillemotleft` for `guillemetleft`
  -- because xkeyboard-config's files still write those, and so does a
  compositor's keymap: the first sweep of the layouts (below, *KMS*) read
  German's `»` and `«` as empty levels on their account. The table is made
  from the newest `keysymdef.h` to hand (xorgproto 2026.1, Arch's), which
  names `SSHARP` and `rightsingleanglequotemark` where Debian's 2025.1
  does not; a name the header lacks reads as nothing, so the newer header
  is the one to generate from.
- **Which level** is the X11 core protocol's rule plus the two things XKB added
  that a real layout cannot be typed without: a second pair of levels behind
  AltGr, and groups. A key's XKB *type* is read for its level count and,
  for a group key, the modifier that selects its second level -- nothing
  else. The four levels are
  taken to be plain, Shift, AltGr and AltGr+Shift; Caps Lock inverts Shift for
  a pair that is one letter in two cases and touches nothing else; Num Lock
  picks the keypad's digit.
- **The keymap itself** comes three ways. X11's is `GetKeyboardMapping` and
  `GetModifierMapping` from the core protocol — no XKB map request, which
  would be a good deal more hand-encoded protocol than the flag, the events and
  the key names already here. An XKB server keeps that core table in step with
  the layout, two groups of up to four levels in a column order its width
  decides (`x11_keymap_take()`), and puts the group in bits 13 and 14 of each
  key event. Wayland's is the *text* of an XKB keymap, read by a small tokeniser
  that takes `xkb_keycodes` and `xkb_symbols` and skips everything else by
  counting brackets. Both are read again when the server says the keymap
  changed. KMS's is nobody's: the console's names are resolved through
  xkeyboard-config's rules and its symbols files read by the same tokeniser,
  following their includes (*KMS: no window server*).

**Composing is two mechanisms, and which one runs depends on the desktop.**
Some text takes more than one key: an accent and then its letter, or whatever
an input method turns a run of keys into. What has been typed towards it and
is not yet text is the *composition*. It arrives as `FNL_EVENT_COMPOSE`, is
read with `fnl_compose_text()`, and ends as ordinary `FNL_EVENT_TEXT`.

- **On Wayland, the compositor's input method**, through `zwp_text_input_v3`:
  dead keys, Compose sequences and CJK entry, with the composition reported as
  it grows. It is enabled only while text entry is on *and* the protocol says
  the surface has its focus — left on for a game it would be composing the
  movement keys. It does not replace the key path and the two never overlap:
  a key the input method has no use for arrives as `wl_keyboard.key` and is
  typed through the layout as before; one it takes is never delivered as a key
  at all. So nothing is typed twice and nothing is reconciled. Its *release*
  may still be delivered, which is the one oddity a caller can see.
  `fnl_set_text_rect_pt()` says where the caret is, for the candidate list.
- **Otherwise, the library's own composer**, for dead keys only. An accent key
  is held in a `KeyCompose` and joined to the letter that follows; a space, or
  the accent again, types the accent itself; a letter it does not go on
  arrives bare. The table is Unicode's canonical compositions, by way of
  `tools/mkkeysyms.c`, which carries them — not a Compose file's, which is a
  list per locale with no derivation. This is all of composing on X11 and
  KMS, and on Wayland it is the fallback for a compositor with no input method.
  `FNL_NO_INPUT_METHOD=1` in the environment makes any compositor one of
  those: the protocol is left unbound, and text is typed through the layout
  and this composer. A diagnostic, read where the global is offered.
- **On Win32 and macOS the system composes** and the result arrives as
  text. Its composition in progress is reported as `FNL_EVENT_COMPOSE`, for
  the caller to draw (below).

**X11 only hears that the keymap changed if it asks XKB.** The backend calls
`XkbUseExtension` for detectable auto-repeat, and from that moment the server
stops sending it the core protocol's `MappingNotify`: an XKB client is expected
to select XKB's own events, and without them the layout read at startup is the
layout for the life of the window. So the backend selects (`xkb_ask()` in
`x11_ext.c`) `NewKeyboardNotify` and `MapNotify`, hand-encoded like the rest —
and `MapNotify` is selected by `affectMap` and `map`, not by `selectAll`, which
it ignores: with those at zero the request succeeds and no event is ever sent.
The events only mark the layout stale; it is read again by the next key that
types, because a layout change arrives as a burst of them and each read is a
round trip on the thread that pumps input — one, not two: both requests are sent
before either reply is collected.

What that leaves out, stated rather than hidden:

- **No Compose key and no input method on X11 or KMS.** Dead keys are composed;
  the multi-key sequences are not, and there is no XIM.
- **X11 reaches two layouts, not four.** The core table has columns for two
  groups; a key typed under a third falls back to the first.
- **Which bit is AltGr or Num Lock on Wayland is a convention**, `Mod5` and
  `Mod2`, which is xkeyboard-config's and is what every desktop's layouts are
  written to. X11 finds both by looking for the keysym among the modifier keys.
- **Caps Lock knows Latin, Greek and Cyrillic**, Turkish's two i's included.
  A script outside those types correctly and ignores it.

**The rules are checked on every native Linux and FreeBSD build** -- and on the
Pi for the ARM tree (`tools/probe/bare_checks.c`) -- by `tools/verifykeymap`:
the layout code against a keymap written to have every case in it — the four
levels, Caps and Num Lock, groups, a level left empty, every dead-key outcome —
and then its parser against that keymap truncated at each byte and damaged four
thousand ways, and the readers of xkeyboard-config's files against damaged
copies of those. It is the in-build check `verifyfont` is for the atlas, and
for the same reason: no round can ask these from outside, since a round types
on the desk it is given. Three of its cases are rules a round cannot reach: a
keysym *name* with no row in the table reads as an empty level where the keymap
is text, so names that print nothing have rows too -- `ISO_Level3_Shift`, by
which KMS knows AltGr; BackSpace and Escape take a held accent back, which needs
theirs; and a key with an empty level under a full one still prints with Shift.

**What has been driven.** `stress.c` types in every environment under
any layout: one character a key, Shift for its other case, nothing under Ctrl,
repeats while held, Escape left to the caller. The input method is driven on
Wayland through IBus's Unicode entry (`Ctrl+Shift+U`, hex, Space), which needs
no particular layout. The library's composer is driven on X11 by putting
`dead_acute` on a spare keycode for the length of the check. Windows' is
driven by switching the window itself to a layout that has a
dead key: the agent loads United States-International, which no Windows has
to have installed, and posts the window `WM_INPUTLANGCHANGEREQUEST`, as the
language bar would (the Mac's agent selects its US International - PC). Seen in
both Windows guests: the window follows it from another process and follows
it back — the key right of the semicolon typed `ä` under the layout the
guests started with, nothing after the switch, and `ä` again — and what arrives
is the layout's rules and not the library's: `é` after the accent and `ü`
after Shift's, but the accent and a space type U+0027 and never U+00B4, and
a letter it does not go on arrives *behind* the accent, U+0027 U+0078, where
the library's composer would have typed it bare. No composition is reported
between the two keys.

A real dead key from a real layout is driven wherever the window types
through this desktop's: the round switches GNOME's input source to German
with its dead keys under the running window (`CAP_DESK_LAYOUT`), types, and
switches back. On Wayland that is the compositor's input method, on X11 the
library's composer: both type nothing for the accent, `é` after it and `ù`
after Shift's, and the key is `´` again once the layout is back. Where
they differ is theirs to — the accent and a space are U+0027 through the
input method and U+00B4 from the library — so the check takes either.

The composer as Wayland's fallback is typed through in a window as well:
GNOME always has an input method, so the round is started with it left
unbound, `FNL_NO_INPUT_METHOD=1 build/linux/linux-x86_64-v2/release/stress
wayland-vulkan`. The desk's dead key is then held by the library, `composing
['´']`, the letter after it arrives accented, and an accent and a space type
U+00B4 where the input method types an apostrophe -- which is the check that
says whose composer answered. 50 checks, none failed, against the 53 with it
bound: the input method's own section was the one skipped.

**On Win32 the composition is the caller's to draw**, as on Wayland and
macOS: `WM_IME_SETCONTEXT` is answered without
`ISC_SHOWUICOMPOSITIONWINDOW`, `WM_IME_STARTCOMPOSITION` is the window's,
and `WM_IME_COMPOSITION` types what was committed and reports what is left
as `FNL_EVENT_COMPOSE`, in Wayland's order, and is not passed on -- so the
commit is never typed again as `WM_IME_CHAR`. Text entry switched off
cancels a composition still up. The caret (`fnl_set_text_rect_pt()`) is
handed over in client pixels each time it moves and again at
`WM_IME_STARTCOMPOSITION` (`imm_place()`): the candidate list is told to
keep off it (`ImmSetCandidateWindow`, `CFS_EXCLUDE`), in screen coordinates,
where other programs give that form the client's (unsettled; TODO.md) -- and the
composition window, never shown, is put at it as well
(`ImmSetCompositionWindow`), in client pixels, since an IME may place its
candidates by that one. `imm32.dll` is opened at run time (`imm_load()`), off
the link line.

**Not driven:** an input method's composition on Windows itself, where a
dead key is the layout's and composes nothing, and so where its candidate
list lands.

### The clipboard

Plain text as UTF-8, and nothing else: no images, no rich text, no drag and
drop. `fnl_clipboard_set()` offers a string. Reading is a request and an
answer — `fnl_clipboard_request()`, then `FNL_EVENT_CLIPBOARD`, then
`fnl_clipboard_text()` — because on Wayland and X11 the text is in another
program and has to be asked for. **A request is always answered**,
with a length of zero when there is no text; a path that forgot to would be a
paste that hangs.

**The other program is given three seconds, on Wayland and X11.** It may
hang, or die between two pieces, and neither sends anything; each piece that
arrives renews the wait and silence ends it. An answer cut short that way —
or past 64 MiB, or not text — is reported as an empty clipboard and not as
the part that arrived, which may end inside a character and is not what was
copied. Requests made while one is in flight share its answer. The assembled
paste is handed to the core as it is (`app_clipboard_take()`), not copied a
second time.

Neither the Wayland nor the X11 backend holds the bytes it offers. Offering is
a promise to hand them over when asked, which may be never or many times, so
the string lives in `App::clip_out` — the pump's alone from the moment it takes
it — for as long as the offer stands.

- **Wayland** is `wl_data_device`'s selection. A paste arrives down a pipe at
  the owner's pace, so its read end joins the epoll set and is read one chunk a
  turn until end of file; the pump never loops on another program's
  descriptor. This window's own selection is answered from the string
  directly: the long way round would have the compositor ask this pump to
  write to a pipe this pump is waiting to read. Which selection *is* this
  window's is read off the offer and not remembered from having asked: the
  source lists one mime type nobody else does, and an offer carrying it is
  ours come back. A compositor may drop `set_selection` without a word, and a
  window that believed its own request would then paste its own string over
  whatever was really copied; it is believed only until the sync sent after it
  returns (`clip_sync`), before which the offer is still the last one's. A
  second window of the program is answered from the same string. A request made
  after this window copied is answered from the string even while an earlier
  paste is still arriving: that one is dropped unanswered, since requests share
  one answer and the other owner's text is no answer to the later one. Offering
  writes with `SIGPIPE` blocked, since a reader that asked and then died would
  otherwise take this process with it, and never blocks: the reader is another
  program and a pipe holds 64 KiB, so one that asked and stopped reading is
  given a quarter of a second for the whole string and then left with what it
  took, rather than holding the pump. A client may set the selection only on the
  strength of an input event, so both calls belong in answer to a key press.
- **X11** is ICCCM's `CLIPBOARD` selection on the core protocol. Asking
  implements the receiving half of `INCR`, because a browser sends anything past
  a few hundred kilobytes that way and a paste that fails on a long page is not
  a paste. Offering refuses a string too large for one request rather than
  implement the sending half, which is a state machine per asker. An owner given
  up on at the deadline may still answer, so a request is stamped with the
  server's time -- read off a zero-length write to a property of the window's
  own, since ICCCM wants a time and not `CurrentTime`, and an owner may refuse
  one older than its ownership -- and an answer carrying another time (but not
  `CurrentTime`, from an owner that carries none back), or arriving on another
  of the paste properties, is a late one and ignored; the request after one
  given up is asked on the next of four, rotating, where the late owner's INCR
  pieces land unread -- two would come back onto a given-up owner's property
  after two give-ups. A request made after this window copied, while an earlier
  paste is still on its way, gives that paste up and asks again, of this window
  now the owner, so the one answer is what was copied, as on Wayland; a paste
  with no request after the copy keeps the answer it asked for. Ownership is
  taken at a server time too, read off a stamp of its own, since no event of the
  copy's reaches the backend to carry one. The stamps come back in the order
  written, so a copy and a paste in one turn take the selection before they ask
  for it, and only the latest of each acts: a copy made before the last one's
  stamp came back supersedes it, and a paste asked again waits for its new
  stamp. They are paired by counting, so a stamp that could never come back --
  the property's atom not interned -- is not written at all: the copy and the
  paste then act at once, at `CurrentTime`, rather than leave every stamp after
  it one behind and every paste to its deadline.
- **Win32** is `CF_UNICODETEXT`, synchronous: the clipboard there holds the
  bytes and not a promise of them. It is also one lock for the session, so
  opening it is tried a few times; and what is read is bounded by the block's
  own size rather than by a terminator another program was trusted to write.
  Its lines end in CRLF, which its edit controls want and its programs put,
  and the caller's in LF on every system (`fenestal.h`): an LF without its
  CR gains one on the way out and a CRLF loses the CR on the way in. A lone
  CR passes either way, as the other backends pass the owner's text, which
  there is LF by convention and is not rewritten.
- **Cocoa** is the general `NSPasteboard`, synchronous likewise, and **KMS** has
  no other program to share with: a paste is the string a window of this one
  offered last.

Driven against another program -- `xclip`, or the agent on the laptops and the
Mac -- in both directions, in every environment that has one. A 640 kB paste,
past one X property and past one pipe buffer, so that the incremental paths
carry it, has been driven in three environments; the round's is short (TODO.md).

### The pointer's shape

`fnl_set_cursor()` chooses the pointer's shape over what the caller draws: the
presentable area, and a titlebar or a run of one that is the caller's. It is
state rather than a region — it stays until the next call — because a region
would be the library holding a caller's layout, rebuilt every frame the way
`fnl_titlebar_claim()` rectangles are, for a question the caller already
answers each time `FNL_EVENT_MOTION` arrives.

**The library keeps three places.** Its own titlebar and controls show the
arrow, a resize edge shows its direction, and a captured pointer shows nothing.
`deco_cursor_is_callers()` is the one definition of where the caller's shape
applies, and `deco_cursor()` in `app.h` is the one precedence — capture, edge,
caller, arrow — whose answer each backend maps through its own tables.
Wayland, X11 and KMS use all of it, in a `cursor_update()` each (KMS's window
is the output, so its edges draw the arrow). Cocoa's `cursor_apply()` sets the
caller's shape, image and hidden state, the last as `NSCursor.invisibleCursor`,
and a capture keeps its `NSCursor hide` counter. Win32 takes the caller's
shape, its image and its hidden state from it (`cursor_apply()`): its edges are
answered from `WM_NCHITTEST` and drawn by Windows, a capture hides the cursor
through `ShowCursor`'s count, and the caller's own hidden request is
`SetCursor(NULL)`, the pointer off the window.

**Nine shapes, and the bound is X11.** Wayland asks the compositor for a named
shape and Win32 loads the system's, so either could offer dozens. X11's come
from the core cursor font, which has corners and single-axis double arrows but
no diagonal double arrow. The list is what every window server has without a
library (KMS, which draws its own, has three glyphs and shows the arrow for the
rest), and `FnlCursor` is append-only so that it can grow when that changes.

**There is no hidden shape.** Hiding the cursor is what a capture does, and a
pointer that is hidden but still free is one the user cannot find.

The call is `[any]`-thread and forwarded to the pump like the other knobs, and
it compares before it records: setting the shape every frame from `on_overlay`
is the natural thing to write, and each forwarded request is a wakeup of a pump
with nothing to do. On Wayland the change needs `wp_cursor_shape_v1`; without
it the cursor stays as the compositor left it. The Win32 half is `WM_SETCURSOR`
for the client area and the drag strip of a caller's own bar, with the edges
left to `DefWindowProc`.

### The pointer as an image

`fnl_set_cursor_image()` puts a picture of the caller's where the shape
would be. A program with a look of its own -- a game's pointer, a tool's
reticle -- otherwise hides nothing and draws its pointer in the frame,
which is a frame behind the hand at best: the window server's cursor is
moved by the server as the device reports, and the caller's is moved when
the next frame is shown. So the image goes to the window server, as its
own cursor would, and the library draws nothing.

**It is the shape's place and nothing more.** `deco_cursor()` answers
`image` beside the shape where the caller's shape applies, so the precedence
is the shape's -- capture, edge, caller, arrow -- and the library's titlebar
and edges keep theirs. A backend that cannot show images shows the shape,
which is why the call is an addition beside `fnl_set_cursor()` and not a
new `FnlCursor`: a caller sets both, and every backend has an answer.

**Wayland needs `wp_cursor_shape_v1` for it.** The image is a
`wl_surface` of the client's under `wl_pointer.set_cursor`, set again on
every enter as the shape is. Core `wl_pointer` has no way back to the
theme's cursor, so with the image on and no shape protocol the library's
own parts would wear the caller's picture; without the protocol the call
says false and the shape rules, as `fnl_set_cursor()` does there. The scale
is the compositor's to apply: the viewport's destination where there is a
viewporter, so an image drawn at 240 is half its pixels in points and
sharp at 200%, and the buffer scale where there is none, which takes a
whole scale or the image's own pixels. One surface for the seat, since the
cursor is the seat's; its buffer is made again when another window's
image, or another image, goes under the pointer.

**X11 needs RENDER, and takes the image pixel for pixel.** Core X has
only two-colour cursors; an ARGB one is RENDER's `CreateCursor` from a
picture of a 32-bit pixmap. The backend is core xcb alone (*Invariants*), so
the five requests are hand-encoded in `x11_ext.c` as the other extensions
are, and the a8r8g8b8 format is asked on the first image -- a program that
never sets one never asks. An X cursor has no scale of its own, so the image
is shown as its pixels; the caller passes the one it drew for
`fnl_scale120()`, as it would size anything else. The pixels go up in
bands, since the largest image is more than one request carries without
BIG-REQUESTS.

**The conversion is the caller's thread's.** The call premultiplies the
straight RGBA into the one word both servers take (`CursorImage`, wl_shm's
ARGB8888 and RENDER's a8r8g8b8) and forwards the copy like the other knobs,
latest wins. It compares a hash of the pixels and figures before it
copies, so setting the image every frame costs a hash of at most 256 KiB
and no wakeup.

**KMS puts the image on its cursor plane, cropped where larger.** The
plane is the library's own, drawn from glyph buffers made from text, so the
image is a fourth glyph (`KMS_GLYPH_IMAGE`) in a buffer the plane's size --
the driver's `DRM_CAP_CURSOR_WIDTH`/`HEIGHT`, 64 by 64 where it names none --
made once per image and taken by both the legacy ioctl and the atomic plane.
`CursorImage` is already the plane's premultiplied ARGB8888, and a bare
output has no scale, so the pixels go in as they are, as on X11. An image
larger than the plane (256 a side against a driver's 64) is cropped to it
from its top left where the hot spot falls inside that, else centred on it, and
one line says so: the alternative, the shape, would make the call's true a
lie for that image -- it answered before the pump saw the plane -- and the
part of the picture at the hot spot is the part that aims. A new image is a
new buffer; the one it replaced is kept until the plane shows another
(`image_old_*`), since removing a framebuffer a plane scans out switches
the plane off, and the mover thread is quiesced before either is touched,
since its commit names the framebuffer by number.

**Hiding the pointer is the caller's call.** `fnl_set_cursor_hidden()` asks
for no pointer over what the caller draws -- the area `fnl_set_cursor()`'s
shape covers -- and every backend already maps `DECO_CURSOR_HIDDEN`, which a
capture uses, so one rule in `deco_cursor()` covers Wayland, X11, Win32,
Cocoa and KMS alike. KMS in particular has no window server to take the
console's pointer away for a fullscreen window, so a game that wants it gone
asks; the library does not decide that from a window's state, which would
also take the pointer from a caller that wanted it.

**Win32 makes a cursor of its own with `CreateIconIndirect`**, from a 32-bit
top-down DIB section and a one-bit mask (the alpha cut at half, read only
where alpha cursors are not). Windows reads a cursor's alpha as straight,
as an icon file stores it, so the premultiplied colour is divided back out.
No scale: a cursor made so is shown pixel for pixel, as on X11, and the
caller passes the image drawn for `fnl_scale120()`. It goes up in
`cursor_apply()` where the shape would, and a replaced one is destroyed
only once another is up.

**Cocoa makes an `NSCursor` from an `NSImage` sized in points**: the
pixels in a bitmap rep tagged sRGB, the image `w * 120 / scale120` points
wide, so AppKit draws the rep at the backing's scale -- the same size on
every display and sharp on the one it was drawn for, as on Wayland with a
viewporter. The image's generation is part of what `cursor_apply()`
compares, so a new image under a still pointer is still sent.

On all three a buffer or cursor the system would not make is that image's
answer -- the shape is shown, one line says so, and that image is not asked
again -- and not a false for the next, so the call says true there from the
open.

### A second window

**Built, on all five backends.** This is the design and the ground it was
measured against, written down because it decides the shape of several things
that are built. What was built: the header's `FnlWindowDesc` and
`fnl_window_create()`, the core's `Host` split (`Host` holds the backend
vtable, the signal-installed flag, the window registry and the one renderer;
`App` carries its host and the registry's next link), the backend seam's split
on every backend — `host_open`/`host_close` and `window_open`/`window_close`,
with X11's, Win32's and Cocoa's halves apart, and Wayland's and KMS's host
halves (the one `wl_display`/card, the seat/inputs, the event loop) apart from
their windows' — and the per-window frame loop: `fnl_start()` starts every
window's render thread, `fnl_pump()` stops the windows whose close was asked
for and starts any the run created, and `fnl_stop()` joins them all.
`fnl_window_create()` opens the window rather than refusing; a second window
opens on all five backends. KMS opens it on a free output, the input routed by
the pointer (below); Wayland opens it on the one display, the seat's input
routed by enter and leave (below); Cocoa opens it on the one NSApplication,
each window with its own NSWindow, layer, delegate and render thread (below).
The window position (`x_pt`/`y_pt`) is honoured by X11, Win32 and Cocoa, and
ignored by Wayland (the compositor places) and KMS (a window is an output).
Built and exercised on this desktop (release, 2026-11-23): the single-window
rounds and the two-window check pass on `x11-vulkan`,
`win64-vulkan-native` and `win64-d3d12-native`, Win32's process-global
pointer calls -- the clip, the
show count and the raw mouse registration -- are the host's,
both windows draw the scene (the
testbed's scene state is per window, keyed by the app), and the harness's window
search picks between a process's several windows (`x11q_find()` now, by an
`index` into them, and `x11q_windows()` naming every one). Proving the second
window draws the scene found a fault on the main thread: a renderer may hold one
current context, and a window created after `fnl_init()` builds its own, leaving
that current in place of the first's — so `window_start()` enters each window's
renderer for its own `on_gpu_created`. KMS's second window is built (below): it
opens on a free output, drawn by the copy path, the pointer routing between
the windows. Wayland's is built below, the point of the design having been
routing one seat's events between windows. Cocoa's is built below on the
host's application, with what the table below names either moved to the window
or shown to be the process's by right.

**One window per app, and the app is already the handle.** The header's
scope once said it outright — "one window, created with the app" — and the API
has been shaped for that day without saying so: **130 of the 146 `FNL_API`
prototypes take an `FnlApp *`** (the door itself among them), every callback is
handed the app it runs for, and the 16 that take none are the ones with no
window in them at all (the version, the result and error strings, the log
level, the font notice and licence, the key names, the font and text metrics,
`fnl_image_destroy()`). What was missing is not a handle. It is the
*other* half of the object: `FnlApp` was then the window and the process at
once — one window-server connection, one pump, one set of signal handlers, one
device, one GPU ranking — so a second window was a second `fnl_init()` and a
second connection with the process's unchanged rights.

**The split is host and window.** Both halves already existed, mixed together in
one struct and a handful of file-scope variables; the design was to sort them,
not to invent them.

- **`Host`** — the program's: the window-server connection and the one pump
  (`wl_display` and its registry, X11's presentation connection and the one set
  its windows' connections are watched in, KMS's card and inputs, the thread's
  Win32 message queue, `NSApplication` and its run loop), the registry of
  windows, the signal handlers, and what the entries that are about the program
  rather than a window work on — `fnl_run()` and the three it is made of,
  `fnl_start()`, `fnl_pump()` and `fnl_stop()`.
- **`FnlApp`** — one window: everything it had then that is about *this*
  window, which is nearly everything the frame touches (below).

`fnl_init()` keeps its meaning as **host and first window**, so no caller, no
example and no round changes, and `fnl_window_create(FnlApp *sibling, const
FnlWindowDesc *, const FnlCallbacks *, FnlApp **out)` is the new door.
`FnlWindowDesc` is `FnlInitDesc`'s per-window half — the fields that describe
one window, behind the same `size` field, since a struct the caller fills grows
at its end. `fnl_quit()` narrows to closing the window it is given, and the run
ends when the last one has closed. Those four keep their signature and their
argument: an `FnlApp` carries the host it belongs to, so `fnl_pump()` is one
turn of the host that app lives on and dispatches for every window there.

**A window that closes is the caller's to give back, and the caller is told.**
The pump stops a window whose close was asked for — the render thread joined,
the last `on_gpu_lost` delivered — and answers `FNL_SKIPPED` only once every
window on the host has; with several windows the run goes on, and the window
that closed stays registered until `fnl_shutdown()`. The event queue cannot
carry that news: `FNL_EVENT_CLOSE` is drained on the window's render thread,
which is the thread the close stops, so a caller that reaps only from the
event misses it and leaves the window on screen with its last frame.
`fnl_is_closing(app)` is the question asked between two turns instead; it is
true from the request until the app is given back.

The backend seam split with it, and along a line the seam already drew:
`open` became `host_open` and `window_open`, `close` became `window_close`
and `host_close`, `pump`/`wakeup`/`check_error`/`absent`/`host` moved to the
host, and every entry that names a window's geometry, state, outputs, scale,
capture, clipboard or title stayed where it was. `FnlBackendVtbl`'s host
entries are `absent`, `host`, `host_open`, `host_close`, `pump`, `wakeup`,
`check_error` and the three `gpu_driver*`; the rest did not change. The
renderer seam does not split at all: `create_surface` and everything under
it is one window's — except, on Vulkan, the instance and the
device, which are the host's and are what `App::host->renderer_host` holds
(below).

**What was already per-window** is the evidence that the split was a sort and
not a rewrite. Each of these hung off `App` or `BackendState` and was touched by
nothing but its own window:

- the surface or window, its title, decorations, claims, the published size,
  scale, output and the frame statistics (`App::pub_*`);
- the event queue with its own lock (`App::ev_*`), so a burst in one window
  cannot wait behind another's frame;
- the frame policy — pacing, late latching, the off-screen skip, the veil;
- the render thread, `App::renderer_state`, the device (Vulkan's has become the
  host's since, below), the swapchain, the scene targets, the caller's images;
- the clipboard offer and the composition text, under a lock of their own;
- the held keys, the pointer, the capture, the text-input mode, the metrics
  panel, the titlebar's controls and claims.

And the dispatch was per-window wherever the API delivers an object:
`wnd_proc()` reads its `App` from `GWLP_USERDATA`, Wayland's listeners were
registered with the app as their `data`, and X11's `dispatch()` is handed the
App because each app reads *its own* connection. The split kept that where it
could — a Win32 message names its `HWND` and an `NSEvent` its window — and added
a lookup only where one connection now serves many windows (below).

**What was process-wide, and would have broken a second window.** Every row was
read at its site before the split, and reads as it did then; what is *not* in
this table was looked for and not found.

| where | what | what a second window did to it |
|---|---|---|
| `app.c` | `signal_app`, `signals_taken`, `prev_sig` | the second `fnl_init()` replaces the first's handler, and the first window's `fnl_quit()` from a signal is lost — the comment there already says "a second app asking replaces the first" |
| `app.c`, `frame.c` | `this_thread`, `app_renderer_state_ours()` | "the render thread" is a process-wide label; with one render thread per window each would read the other's as its own, and `fnl_vulkan_gpu()` and its twins would hand a caller `App::renderer_state` that is not its window's |
| `win32.c` | `RegisterClassExW(FNL_WNDCLASS)` | fails with `ERROR_CLASS_ALREADY_EXISTS`, so the second window's `open()` returns `FNL_ERR_NO_DISPLAY` and `fnl_init()` unwinds. `RAWIN_CLASS` already tolerates the error; `FNL_PRESENT_CLASS` logs and goes on |
| `win32.c` | the pump is a window's, and it ends on `WM_QUIT` | `WM_QUIT` is the thread's, not a window's, so one pump a window cannot end for one of them; and one message queue serving N windows wants a dispatch that finds each window's app by its `HWND`, which `wnd_proc()` already does |
| `win32_rawin.c` | one raw-input registration a usage, "the last made wins" | N windows starting a raw thread leave one holding the mouse and N−1 `has_mouse == false`, and the removal at one close is the process's. One thread a host is the answer, started by the first window |
| `win32.c` | `RegisterRawInputDevices` (one a device, the last made wins) | each window's open and capture re-points the process's mouse: the first window's capture then receives no `WM_INPUT` and its wheel echo is suppressed for events that go elsewhere. The registration is the host's now (`BackendHostState::raw_owned`), pointed at the capturing or frontmost window and given back to the program when no window wants it |
| `win32.c` | `ShowCursor` (a counter), `ClipCursor` (global) | two captures fight: the second `capture_apply(p, false)` gives back the first's confinement |
| `cocoa.m` | `NSApp.delegate` | the second window's delegate replaces the first's, and the first loses Command-Q, the Dock's Quit and `applicationDidHide`; one delegate a host that asks the frontmost window (its `front`) is the fix |
| `cocoa.m` | `left_held`, `left_down`, `pump_waiting`, `iso_swap` | window-drag and pump state at file scope: `pump_waiting` sends a wakeup to whichever app checks it, and `left_down` is whichever window's press was last |
| `metal/device.m` | `s_fn[]` | `mt_functions_forget()`, from one window's overlay creation, empties another's compiled stages |
| `vk_load.c` | the `fnl_vk*` entry table | refilled per instance; the loader's own entries are per device through its trampolines, but the table is single, and the file already requires that no two `vk_load_instance()` calls run at once |
| `kms/kms.c` | the card as master, `outputs[]`, `scan`, the grabbed inputs, `crtcs_save()` | one window is the whole card (below) |

**Not to be moved**, and deliberately so: `error.c`'s log sink (the process's,
and the caller sets it once), `text_measure.c`'s glyph table (a property of the
build, written once before any thread), `cocoa.m`'s `app_launched` (one
`NSApplication` a process), and X11's static `xcb_extension_t` objects — libxcb
caches each extension's reply *per connection* under the object's `global_id`,
so one object serves every connection correctly and a copy per window would only
change when the server is asked.

**On KMS a window is an output, and that is the model.** There is no window
server to place a second window with: the program holds the card as master
(`DRM_IOCTL_SET_MASTER` succeeding only while nobody else holds it) and one
output whole. So:

- **One master, many windows.** `card_fd` belongs to the host, and the host
  reads the card's outputs, at the open and as monitors come and go. A window
  is a *selection* — one output and one of its modes — and `KMS_SEL()`'s
  packing, `sel_want`, `mode_w`, the cursor plane and the copy path's `KmsScan`
  pair are the window's half of the state. The bridge reads the window's
  selection and lends the driver a lease of its output made on the host's
  `card_fd` (`kms_lease_make()`), or where none is made a dup of it
  (`fcntl(F_DUPFD_CLOEXEC)` in `surface_kms.c`).
- **A second window is a second output, never a second card.** It opens on an
  output no other window holds, at that output's preferred mode; two windows on
  one output, and a second window with every output taken, are refused with the
  reason said, since the model has no way to show both on one.
- **The inputs are the host's**, read and grabbed once. A second `EVIOCGRAB` of
  a keyboard already grabbed fails (EBUSY), which reads as "held by
  another program" and would be one window stealing the other's. So one
  seat is routed rather than read twice: the windows are laid left to right,
  each at its output's mode, and the pointer moves over them; the window whose
  output holds it has the pointer and the keyboard, and the focus follows it
  (`pointer_route()`, `focus_set()`). A window whose output is gone is in none
  of the desktop, nor is one whose close was asked for: its render thread is
  joined and its last frame stays on its output until `fnl_shutdown()`, and
  moved onto, it would take keys nobody drains; the pump gives its keyboard
  to a window still open (`in_reach()`). A captured pointer stays with its
  window and moves relative. The held-key set is the host's, so a key held
  across a focus change is not lost, and it is read afresh from every
  keyboard when one goes or drops events (`keys_reseed()`).
- **What the open found is the host's** (`crtcs_save()`, each CRTC an output was
  on, once): a window closing beside others gives its own output the console
  the open found there (`output_console_back()`, as an output a window moves
  off does) and leaves the others' lit, and `crtcs_restore()` brings the
  console back everywhere with the last one. Released under the plane, its
  buffers would otherwise take the CRTC down and leave that monitor with no
  signal.
- **`fnl_request_output()` and the output box changed meaning**: the box's list
  is the outputs no window holds, plus the one this window holds, and a window
  is moved only onto a free one; another window's output is not offered, and a
  request for it says so.
- **The direct-scanout display is one window's.** Two windows share the host's
  Vulkan device, and Mesa's display WSI faults anv when a display surface and a
  second swapchain share it, so a host of more than one window draws by the
  copy path (the frames into the backend's own buffers, which it flips), and a
  window already showing lets its display go (`surface_kms.c`). One window
  keeps the display path it had. A host that goes back to one window -- the
  second taken away -- does not take the display again: `kms_pump()` clears
  the flag once the count is one and nothing is opening, and asks for no
  surface to be made again: one presenting by copy is not remade
  (`vk_remake_surface()`), and a rebuild keeps the way its frames reach the
  output (`create_surface()`) until a move to another GPU decides it afresh, so
  the survivor stays on the copy path (*KMS's copy path is one-way*, below).

**Many monitors, and they come and go.** The outputs are the card's, as many
as it lists (32 slots, one per monitor ever seen), and each is a window's. A
third and a fourth window open, in turn, on the outputs no other holds, tiled
left to right for the pointer. A monitor unplugged moves every window that was
on it to an output still lit and held by no other, or leaves a window drawing
nothing until one comes (`kms_window_on_screen()`); one plugged back is the
output it was, and the window on it sets its mode again — all per window, in
`outputs_rescan()`. Mirroring and joining are the caller's, not the model's:
the library gives N windows on N outputs, and a program draws the same scene
in two (a mirror) or a part of one canvas in each (a join, the scene's pin
`fnl_set_scene_size_px()` spanning them); one surface across outputs is a
compositor's job and not this backend's. One card is a process's
(`SET_MASTER` succeeds for one holder), so outputs on a second card are not
taken; a multi-card desktop wants a model this does not have and is owed.

**Each window sets its own mode.** A window's mode is its selection's, set
from its own titlebar, its own `fnl_request_mode()` or its own MCP port, and
the copy path two windows draw by sets it on that window's CRTC alone. The set
is a commit queued with an event (`KMS_COMMIT_EVENT`, `scan_set_fit()`) and
waited out by its completion as a flip is, outside the card's commit lock:
waited out inside it, a mode set held every other window's flips and cursor
commits behind it for as long as the kernel took -- on DisplayPort, the link
trained again. What the kernel serialises between two CRTCs it still does
(amdgpu programs one commit at a time), so the other window may drop the
frames that find its flip still pending, but its render thread draws on
rather than waiting on the lock. Such a flip is late, not lost: it was given
up after 100 ms (`FLIP_WAIT_MS`), and the buffer still on the screen until it
landed was then the spare the next frame was drawn into -- a tear, and the
Samsung tore and stuttered as the iiyama's modes were walked beside it. A
flip is now taken for lost only after `FLIP_LOST_MS` (3 s, a link trained with
room); until then the frame is dropped, and a mode or format change waits it
out before it touches the buffers (`flip_settle()`). A set whose completion
takes more than half a second says how long, since no frame is shown
meanwhile. The MCP port's `process` reports the frames that reached the
screen, the longest step between two since the last ask and the program's
clock, from which a client reads the pacing without the asking's latency in
it (`App::shown_total`). On the display path, whose flips are Mesa's, those
are the driver's stamps (`VK_EXT_present_timing`), asked for while the port
is open as while a caller counts: without them `shown` stood still there,
and the first step on the copy path after it read as a gap of seconds.
With it, the walk of both outputs at once showed the rest: gaps of exactly
100 ms, and a rate halved under vsync, in a window
whose flip completion the other window's thread had read off the card --
routed to it, but between its look at the flag and its poll, so the card had
nothing left to wake it with and it slept to the deadline. The routing now
writes a byte to the window's own pipe (`flip_wake`), polled beside the
card. Measured again: no window runs below 95 % of its refresh in either
vsync, where 12 to 40 frames a second of 60 were read before, and with
neither output's mode moving, 20 s of each at vsync on and off show every
vblank -- the longest step one period, 14.27 ms at 70 Hz and 16.67 at 60.
What is left is one step of 70 to 200 ms in a window while the other
output's mode is set, which is the driver's one commit at a time and not
ours to take away. A tear seen
in the walk on the Samsung is the monitor's: 1280x1024 at 75 Hz with
vsync on tore by eye on the copy path and on Mesa's display path alike, one
frame flipped at every vblank on each, and at 60.02 Hz the copy path
showed it whole -- its scaler converts a rate not its panel's mid-picture
(2026-12-06). `crtc_lock` still makes two windows' sets one at a time,
since each chooses its CRTC under it -- and a CRTC another window chose and
waits to set in a joint commit counts as taken, since `set_join()` lets the
lock go while it gathers and that CRTC is still dark.
The commits still made blocking -- the console put back, a CRTC switched
off, the display path's pointer -- go without the card's commit lock
(`at_commit()`): the kernel has a blocking commit wait for each before it
rather than refuse, so only the non-blocking ones collide, and the other
window's flips no longer wait in the lock behind a mode set on an output
they do not touch. Where the kernel locks both CRTCs for it, they still wait
there. Not yet measured.

Two windows whose sets come together share one commit (`set_join()`,
`kms_atomic_set_many()`): a window owing a set says so before it draws
(`set_coming`), and a set that finds another on its way waits for it under
`crtc_lock`, the lock let go meanwhile, up to 50 ms
(`KMS_SET_GATHER_S`); whichever wait ends first commits every set gathered,
one token for all and each CRTC's completion routed by the CRTC the event
names (`flip_crtc`). Made one after the other, each set holds the other
output's flips behind it on amdgpu, a hitch on both; made together, the
kernel programs both at once. A joint commit refused is each window's own
again, and a set with nothing else coming waits for nothing. A part whose CRTC
scans out that timing already counts its frame as shown at the completion,
as a lone set's does. The two-output
walk (black, mirror view, native rates, blink off, three measures a mode,
2026-12-06) saw 17 hitches in 93 measures, 83 to 100 ms on the iiyama and
133 to 150 on the Samsung, each with the other output changing -- 20 before
-- and one joint commit: its walks change mode on their own clocks, which
rarely meet. Rejected: a set made the moment the other windows' pending
flips have landed (up to 50 ms waited), so that only the commit's time is
theirs and not a queued frame's as well. Measured in the same walk, no hitch
shorter; the kernel's programming is the hitch, and the frame saved is lost
in it. Nothing short of no mode set takes it away: a mode drawn at its size
and scaled by the plane at the monitor's own timing (`TODO.md`). The testbed's
`--every-output` opens a window on every output and on each plugged in later,
each with its own scene; `round`'s two-window program walks each window's
modes while the other's frames are counted and its mode is checked unmoved,
and then both at once (`section_modes_two()`).

**One pump, one wait.** The host blocks once, on the connection or the queue,
and dispatches what arrives to the window it belongs to. Win32, X11 and
Cocoa had the dispatch half — a message names its `HWND`, an xcb event comes
down its window's own connection, an `NSEvent` names its window — and each
backend's pump was a `while` over that queue with the app threaded in, so it
became a `while` with a lookup. Wayland is the one that changed shape: a second
`wl_display` would be a second connection and a second focus, so the host keeps
*one* `wl_display`, one registry, one seat, and a surface per window, and focus
and input route by the `wl_keyboard.enter`/`leave` the seat already delivers.
Two connections would work and were rejected: the compositor treats each as
another client, so the clipboard, the input method and the pointer each become
two.

**Built, and what the routing needed.** The listeners of the host's objects —
the registry, the seat, its keyboard and pointer, the outputs, the data device
and the text input — are registered with the `Host`, not a window: one
connection serves every window and outlives each of them, and a listener that
held one window's `App` would dangle when that window closed. What the seat's
events name is a surface, and `win_for_surface()` answers with the window that
owns it. The host keeps an *open list* rather than reading `Host::windows`:
`fnl_window_create()` links a window into the registry only after
`window_open()` returns, and a new window is mapped and focused inside
`create_window()`'s wait for its first configure — measured here, the keyboard
`enter` for the second window arrives in that same dispatch, before the
registry could know it. The keyboard's enter routes the focus (and the held
keys, seeded from the compositor's array, to that window), the pointer's enter
routes the pointer and the cursor, and repeat fires into `kb_window`.

The clipboard and the text input are the seat's, so their state is the host's:
one `wl_data_device`, one `zwp_text_input_v3`, the offer and the transfer, the
composition. A paste goes to the window that asked (`clip_waiter`), a copy of it
to any other that asked while it was coming (`clip_finish()`), and a selection
is answered from the window's string that set it (`clip_owner`), so either
window may copy and either may paste. The input method is enabled for the window
with the keyboard when that window asked for text (`ti_enabled_for`), and the
composition it delivers is that window's; a window that leaves the focus
disables it for the one before. The outputs are the host's and the *set each
window is on* is the window's (`on_output`, held by handle, since a departed
output's slot is renumbered), so each window follows its own sharpest monitor
and publishes its own names.

Measured on this desktop (release and asan, 2026-11-24, GNOME Shell 50.1,
RADV on an RX 590): F10 opening the second window, hiding it, and opening it
again four times — the focus line naming `window 2` then `window 1`, the F10
that hides it echoed with `area 800x600` and the one after with `area
1280x720`, the program alive throughout and clean under the Vulkan validation
layer. The testbed writes its own `window <n>: focus <0|1>` line for a harness,
because two windows drain on two render threads and their echo lines interleave
— the last `EV focus` is not the last focus event — and a compositor gives no
window list to read instead.

**What stays single, and is not a limitation.** Focus, pointer capture, the
clipboard offer and the text-input mode are one window's at a time, because the
desktop says so: one window has the keyboard, one program owns the selection,
one pointer is captured. The host routes them; each window's `FNL_EVENT_FOCUS`
says whose turn it is, and the held-key set moves with it. The device is not
one of these, but on Vulkan it is the host's (below): a window's own device is
what the other renderers still build, and what Vulkan built until a driver said
otherwise.

**Built: Cocoa's second window.** The split was already the design's and the
window's half was per-window — its NSWindow, view, layer, delegate and
press — so what remained were the pieces the table above names. The application
delegate is the host's and asks the frontmost window for a quit, a hide being
every window's; the key-up local monitor is one per window but a local monitor
sees the whole application's events, so it acts only on its own window's, or two
windows would deliver a release twice; the pump dispatches an event to the
window AppKit names in it, for the input stamp and a media key, with the pump's
own app as the fallback a windowless event takes; `pump_waiting` is the pump's
and `iso_swap` is the one keyboard's, correctly the process's; and a window the
caller placed (`x_pt`/`y_pt`, as Win32 honours it) opens there rather than
centred, so two windows of the testbed do not cover one another. Metal builds a
device a window, and one more process-wide table went with it: its
compiled-stage cache is the device's, in `RendererState`, since a second
window compiles for its own device on its own render thread and a function
must never be handed back from another. Two windows' GPU listings then found
MoltenVK's first instance unsafe to create twice at once: asked for it from
four threads in one process, one was created and three refused with
`VK_ERROR_EXTENSION_NOT_PRESENT` for `VK_KHR_surface` and `VK_EXT_metal_surface`
— its list of what it supports is built on first use and read half-made by
the others (measured on macOS 26.7.1; one thread alone creates it). The
library now makes one instance at a time, process-wide (`instance_lock`,
device.c), which is also what the instance entry-point load wanted. Driven on
the Mac over ssh (`macos-metal-native`, release, 2026-11-24): the single-window
round 98 checks and the two-window round 19, none failed — both windows
placed apart, the focus moving between them, the second drawing its scene,
taking the pointer and giving it back, F10 hiding and showing it and F12
cycling the view, the log clean. What that round found first was AppKit's own
drag handed a press it did not own: `performWindowDragWithEvent:` retained a
freed `NSEvent` (`EXC_BAD_ACCESS` in `objc_retain` from `cocoa_begin_move()`),
so the window owns the press until the button comes up (`left_down_set()`).

**The Vulkan device is the host's.** Measured on 2026-11-23 on schenker's
Intel HD 630 (driver 31.0.101.2145): a second Vulkan window losing its device
on each input event it took — focus, capture, release — and the driver faulting
(0xC0000005) on the fifth `vkCreateDevice` on that GPU. Two `VkDevice`s on one
GPU is what that driver does not survive; NVIDIA's on the same machine lost
nothing, and Direct3D 12 drew the same two windows on the same Intel GPU
through the round. So one `VkInstance` and one `VkDevice` with its one queue
are the host's: `VkHost`, in `src/renderer/vulkan/vk_state.h`, behind
`App::host->renderer_host`. The first window to arrive makes them and
publishes what it settled — the physical device, the queue family, the
GPU list, the extension list, the multisample count, and whether the device was
made with swapchain maintenance and the memory budget (`present_scale`,
`memory_budget`); each window after it borrows them, picking nothing and making
no device, and works the device's other features out again from the physical
device; and the last to leave gives them up. A window keeps what is its own: a
surface, a swapchain, its pipelines, its command pool and buffers. Following a
device a window does not own costs three things:

- **A loss is every window's.** The window that finds the device gone -- or,
  with another beside it, its surface (`recover_from_loss()`) -- records
  its generation in `VkHost::lost_gen`; each other window on that generation
  reads it in `lost()`, so every one destroys its own objects, and the last of
  them destroys the device. No window makes another until `VkHost::live` says
  none is still on the old one (`create_device_objects()` waits, bounded),
  because two devices on the GPU for however short a time is the fault above.
  The device made next is a new generation, which is what ends the loss.
- **The queue is one.** `vkQueueSubmit()`, `vkQueuePresentKHR()` and
  `vkQueueWaitIdle()` are externally synchronised per queue, and
  `vkDeviceWaitIdle()` is every queue's, so no file calls them directly:
  `vk_queue_submit()`, `vk_queue_present()`, `vk_queue_wait_idle()` and
  `vk_device_wait_idle()` (device.c) hold `VkHost::queue_lock` around them.
  `vk_frames_idle()` is the other half: it waits this window's fences and
  takes no lock, for every object only its own command buffers name -- a
  rebuild, a scale change, a cover's upload -- and a one-shot that is waited for
  waits a fence of its own (`end_oneshot()`), so one window's work does not
  stall another's frames. The queue's own waits are kept for what a frame does
  not own: the swapchain the presentation engine may still hold, and the
  fallbacks -- a lost device, a layout change submitted without a wait
  (`oneshot_pending`), the uploads table at its limit -- where no fence can
  answer.
- **A GPU is not moved to while a second window is open**: a move
  rebuilds the device, and the other window's scene is the caller's to lose.
  Refused where the wish is spent (`gpu_switch_owed()`), so that
  `fnl_request_gpu()` and the titlebar's box both take it, with one line said.
  While one is opening the wish stands, to be refused or made once it has.

And one thing it costs the checker: Mesa's per-device caches — the pipeline
cache's and `vk_meta`'s — are reached from two render threads at once for the
first time, and publish their keys under a `simple_mtx` TSan cannot see.
`tsan.supp` names the three functions the reports were in
(`object_keys_equal`, `cache_key_equal`, `radv_bind_dynamic_state`), checked
against `x11-vulkan`'s two-window check under tsan on this desk's RX 590.
Passing then (2026-11-23, 24): the two-window check on `x11-vulkan` and
`win64-vulkan-native@schenker` on both of its GPUs, three Intel rounds and
one NVIDIA round, 116 checks each; `x11-vulkan` under
asan; and the tsan round's own checks, its two-window check failing on the
harness's pointer sweep of a slow build and not on a check of the library's.
Wayland's was driven by hand (above). The check is `round_second()` now
(`tools/drive/round.c`): each window by a port of its own, in a round that
starts its program here; the round `stress` runs, over a program already
started, has none. Direct3D 12 and Metal still build a device a window, measured
green on the same Intel GPU; if a driver is found to want them shared,
`VkHost`'s shape is the one to follow.

**A calibration is the window's, the figures are the program's.** The ranking
file is one per backend per program (`gpu-rank-<prog>-<backend>.txt`), so two
windows on one display would measure the same entries twice into the same
lines. The rank is made the host's: the first window reads it and measures,
where a calibration is asked for, and a second window reads the same file and
opens on its first entry — its `App::rank_read_only`, which `app_rank_start()`
turns into `RANK_KEEP`, unless the environment asked for the order alone
(`RANK_ORDER`) — and neither measures nor writes it, nor aims again after the
open. Measuring is a move between GPUs, which a host of more than one refuses
(`gpu_switch_owed()`): a second window's opening ends a calibration under way
with what it measured, and no calibration starts until the host is one window
again. A host whose first window asked for no ranking (`RANK_OFF`) gives a
second none to read either.

**Rejected.** *N independent apps, one `fnl_init()` each* is the state before
the split, and it is not multi-window: the second connection acts with the
process's rights, Win32's second class registration fails, Wayland's second
client duplicates the clipboard and the input method, and the ranking, the log
sink and the signal handlers are each last-writer-wins. *One `FnlApp` owning N
swapchains* puts "which window" into every renderer entry — the flattening
that *Two dispatch tables* refused, one level down — and makes every
per-window field in `App` an array. *One device shared by the windows* was
rejected for exactly that cost — a swapchain per window, and a loss in one
taking the other's frames with it — and is now what Vulkan does, because a
driver measured losing the device it was given is worse than a rebuild every
window shares (above). *Letting the caller run N programs*, which is what
`run_all.sh` does today, is a harness answer and not a library one: no shared
input, clipboard subtlety or ranking, and no window that is dragged onto
another monitor.

**What the split cost outside the library.** The header's scope block changed
(it is the promise, and it is quoted above). `FNL_EVENT_*` needed no new
value, but the echo line (`echo.c`) carries no window, and the harness finds a
window by title and `_NET_WM_PID` — with two windows in one process a round
would drive the wrong one and report a full set of plausible failures, hence
`x11q_find()`'s index. `kms_grab.c` reads the first active
CRTC with a framebuffer when not told an output, and has to be told one
per window. `pace_sweep.c` and `bench_sweep.c` measure a program, one window at
a time, and stay that way. The ABI baseline gained the new functions and
`FnlWindowDesc` like any other change; nothing existing moved.

**What a second window leaves as it is, and why.** Two limits are kept, each
a cost of the shape above and not a fault in it:

- *KMS's copy path is one-way.* The display is one window's at a time, so a
  second window takes both onto the copy path (`create_surface()` lets a display
  held go, `acquire_display()` takes none); closing it leaves the survivor
  there, until a move to another GPU. It draws correctly, one copy and a page
  flip a frame behind the display path, and taking the display back means a
  surface and swapchain rebuild on a window that is not asking for one, with the
  driver's one-acquire-a-descriptor hazard on the other side of it. A program
  that wants the display path opens one window.
- *Win32's size hold is the window thread's.* `size_await()` waits inside
  `WM_SIZE` for the frame drawn at that size, and every window's messages are
  the one thread's, so a border drag on one window holds the others' input
  until its frame is shown -- a frame or two normally, `SIZE_AWAIT_MS` at
  most, and once only until a frame has answered a size again (`size_live`).
  A thread a window would take the hold off the others but gives the raw
  input, the clip and the show count back to the process's one queue, which
  the shared pump exists to avoid.

## The frame

### Frame pacing and the off-screen skip

FIFO throttles a present against the swapchain's own presentation history, so
the first present after a rebuild is never throttled. A drag-resize rebuilds on
every configure, which makes *every* present a first present and removes the
throttle entirely: left alone the loop rebuilds and commits several hundred
times a second.

On Wayland the render thread paces on `wl_surface.frame` instead, which belongs
to the surface and survives a rebuild. Every vsynced frame waits for the
invitation, not just the rebuilt ones — there the invitation is the throttle,
and a frame that skipped it would present as fast as it was drawn, the
compositor taking the newest. In a tearing mode only the rebuild is paced.

An invitation that never arrives is waited out for `FRAME_WAIT_S` and then the
frame is **skipped** rather than drawn anyway: a compositor stops inviting
because the window is minimized, covered or on another workspace, so a frame
drawn then is one nobody can see. Minimized, that is 0.0% of a core against 2.3%
visible at 60 Hz, and the FPS counter reads correctly the moment the window
comes back rather than climbing out of a hole.

Three things are still drawn uninvited. An unanswered configure, a resize or a
state change, since those are answers the window server is owed either way, and
with them any other rebuild, of the swapchain or of the scene's image. Anything
at all until the first invitation ever arrives — a compositor that never sends
them must not leave the window blank. And the moment right after a state change
was answered, for `TRANSITION_GRACE` seconds: leaving fullscreen, mutter goes
quiet for about 110 ms while it takes the window off the scanout plane, and
reading that silence as "nobody is watching" costs the transition another
timeout on top of it.

A rebuild answering something **urgent** (`App::want_urgent`) is never paced:
above all a change of toplevel state. The compositor holds its own frame, and
with it the next invitation, until it has a buffer at the size that state
implies — so waiting for an invitation there is waiting on something that is
waiting on you. A surface to be made again is urgent too, and where nothing
invites frames so are the focus, the lit titlebar button and a pointer captured
or let go. Each is a discrete event rather than the stream a drag-resize
produces, which is exactly why the same exemption cannot be extended to resize
configures without losing the throttle.

**Every backend but Wayland has no invitation to borrow, so the loop paces
itself**: a turn is held until a display period has passed since the previous
one. Nothing is given up for it. At most one frame a period reaches the screen,
so a frame that would have been the second in a period was going to be dropped
whole; what the wait collects instead is the configures that land during it, and
the second look answers with the newest size. It is the argument late latching
is built on, applied to a size rather than to input.

Which turns are spaced, and what the spacing is measured from, are two rules.

**Every vsynced turn is spaced, not only the rebuilding ones.** The `rebuild`
flag is read at the first look, and a turn becomes a rebuild at the *second*
one whenever a configure lands during the hold — which during a drag is most of
them. Gating on the flag leaves every one of those unpaced: at 235 configures a
second it takes the rebuild rate from 235 to about 190 rather than to 60. It is
the rule Wayland keeps by waiting on `wl_surface.frame` for every vsynced
frame; in a tearing mode only a rebuild is spaced, since there the user has
asked for frames as fast as the cap lets them be made (*Vsync and present
modes*). An urgent frame is never spaced, exactly as it is never paced, nor is a
turn let through for the estimate's sake (`period_probe()`, *Late latching*).

**The spacing is measured from the previous turn, not from the last rebuild.**
The anchor is the previous vsynced turn for as long as rebuilds keep arriving
(`PACE_HOLDOVER`, half a second), and the last rebuild — stale by then — once
they stop, which is what hands an idle window back to the FIFO throttle rather
than pacing it twice. Anchoring on the rebuild throughout is the alternative,
and it is wrong: a rebuilt swapchain has no presentation history, so the queue
stays refillable for as many frames as it has images — the same fact
`LATE_SLACK_SETTLE` exists for, read as a cost rather than as noise in a
measurement. The spacing lets go one period after the rebuild, the acquire does
not block because the queue is still not full, and the only thing left pacing
the loop is the late-latch hold — which is a *fraction* of the period by
construction. The loop then settles at period/hold, which is half again the
display rate. That needs a rebuild rate low enough to leave turns between the
rebuilds and high enough that the queue never fills, which is everything from a
couple a second up to the display rate: every rate an interactive drag passes
through. Both anchors are in the tables below.

**A recovery's swapchain takes its first frame unspaced.** The turn whose
rebuild finds the surface lost draws nothing, the next makes the surface and
the swapchain again (`device_recover()`), and the one after that is the first
to present to them: spaced, it waited a period from a turn that showed no
frame. Nothing is queued on a new swapchain, so the first turn `pace_space()`
sees after a recovery goes through while nothing has been presented since
(`App::pace_fresh`), once, so that a run of turns that present nothing is
spaced as before. A recovery slower than a period -- a GPU move, a device
lost -- leaves the anchor a period old and nothing to change; KMS's move
between its two paths is 2 ms, and its first frame on the display path, traced,
was presented 2 ms after the vblank it had 9 ms to make (*So vsync off takes
the copy path*, 2026-12-06, black).

**A held turn is anchored where its hold was due, not where it came back.**
No timed wait returns early, so an anchor read after the hold spaces every
turn by the period *plus the wait's lateness*, and a rebuild dated the same way
adds it again. So `pace_at` is the deadline when
the hold overran it by less than `PACE_LATE_MAX` (2 ms — more is a stall, and
the next turn is spaced from where it ended), and a rebuild made by a paced
turn dates from that turn's anchor rather than from its own clock read
(`App::pace_ran`). Which turn made the rebuild is asked, not inferred: dating
every rebuild that fell within a period of the last paced turn from that turn
was tried, and read 62–63 fps on X11 at 45 and 60 sizes a second. With both
rules, three sweeps of the table below read 60 on X11 in twenty of twenty-one
cells -- what is left there is the period estimate and a hold cut short,
which is meant to be early. `--frame-times` prints the estimate as `period`.
On Windows it is no looser: at 30 and 60 sizes a second, 16.53–16.69 ms on
schenker and 16.64–16.76 on aspire, with one cell there reaching 17.27. Where
the backend reports a refresh, the spacing is by the larger of that and the
estimate (below).

Safe in both directions, which is what makes it safe to leave on. An estimate
that runs long keeps the queue draining, so the acquire goes on not blocking and
the loop simply runs at the estimate. One that runs short lets the queue fill,
and the acquire re-establishes the true period itself.

A turn the spacing held is then excluded from the period estimate below, and
has to be: the hold is skipped on it and the acquire finds an image free at
once, so the figures sum to a few milliseconds rather than to a period.
Fed that, the estimate collapses towards it and takes the spacing with it —
measured at 13.4 ms against a true 16.68, and a window running at 70 fps
because that is what it is being spaced to.

**The period is measured** rather than given, out of figures the turn
already holds: what it held, what it waited on the device's fences, what its
present blocked for, what the frame itself cost, and on X11 what it waited
for the server to show the frame before -- printed as five parts of their
own, `held`, `display`, `device`, `present` and `cost`, whose mean is the
`period`. On a throttled turn those partition the period — 11.29 + 0 +
5.27 + 0.07 against a 16.67 ms frame, the server wait nought on that one.
Sampled only where each means what it says: not on a rebuild turn
nor in the `LATE_SLACK_SETTLE` frames after one or after a rest, where the
present is not throttled and the sum is short; not on a turn the spacing itself
held, for the reason above; not in a tearing mode, where nothing blocks; not
where the present is not timed (`App::present_block` negative, a software
device's for good); and not before the window has settled. A drag therefore
samples nothing and reads the estimate it settled on beforehand, which is the
intent. Nothing is spaced until an estimate exists, unless the window server has
said what a refresh is; see below.

**Before the window has settled the spacing borrows a period.** A drag begun
in a window's first second had no estimate to read and, sampling nothing,
got none for as long as it lasted: on the first laptop's NVIDIA device, which
blocks nowhere, a border held from the first second was 93 fps on a 60 Hz
panel and 62% of a core until the hand let go -- `frame 8.36 ms`, `pace
0.00`. So until the sixtieth present the spacing takes the mean of four
samples in a row that agree to a tenth, each between 2 and 50 ms
(`disp_period_early()`): a window still being mapped gives no four alike,
and a swapchain not yet throttled gives four under the floor. The first
sample of the settled window replaces it whole and is not averaged in,
because a borrowed period that was short would drop every true one as a
missed cycle and stand for good. Only the spacing, X11's display hold and the
wait at rest pace by it. The late-latch controllers still wait for the settled
window: a hold from a wrong period is a late frame, where spacing by one is safe
in both directions. With it the same drag is 50 fps and 36% of a core, `pace
6.38`, which is what a rested window gives; the second laptop's NVIDIA device is
57 either way, and the Intel devices, whose rebuild is longer than a period, are
where they were at 29 and 34. Lowering the sixty for every estimator is the
alternative and was not tried: it guards the late-latch delay as well. On
the build with it: the bare round, Wayland 53, X11 74, the two guests and
the first laptop 66 each and the second 63;
the minimal example's round, 19 each; AddressSanitizer and ThreadSanitizer on
the two native targets, 53 and 74; and a sweep in which the two local
environments read 59 to 62 in every cell and the laptops what they did. None
failed.

**And never by less than one refresh, where the window server says what
that is.** Every period above is *measured*, from what blocked, and a driver
that blocks on nothing makes the frame's own cost read as a period. On a bare
X server with lavapipe that was the whole loop: its software swapchain holds
no present to the display while it resizes, and with MIT-SHM off not even at
rest, so the estimate settled on the 7 ms a frame cost and spaced the window
to 140 fps on a 60 Hz panel -- 149 at 45 sizes a second and 2.4 cores, 152 at
rest with `noshm`. So the X11 backend reads each monitor's refresh off its
CRTC's mode (`x11_refresh_read()`, two RandR round trips on the pump's turn
after the monitor list, so opening waits no longer) and publishes the one
the window is on (`app_publish_refresh()`), as every backend now does its own.
`pace_period()` then spaces by the larger of the two, and a measured period
under `PACE_UNTHROTTLED`, 0.6, of the refresh is no period at all: the turn is
spaced by the refresh, and from the turn before even with no rebuild about,
since FIFO is not holding the loop between rebuilds either. The same where no
period is measured because the device's present never is
(`App::present_untimed`); anywhere else that has none yet the swapchain is left
to throttle (*Late latching*). Where FIFO does throttle the estimate already
sits at the refresh and nothing moves -- this desktop's X11 column reads 60 in
every cell as before, at the CPU it had. A backend that reports no refresh (a
screen that names no rate, a server without RandR) has the measured period
alone.

| sizes a second | before | after, MIT-SHM | after, `noshm` |
|---|---|---|---|
| idle | 60 fps, 54% | 60, 54% | 60, 65% |
| 5 | 76, 66% | 60, 56% | 60, 57% |
| 15 | 105, 123% | 60, 94% | 60, 79% |
| 30 | 139, 207% | 60, 123% | 60, 98% |
| 45 | 149, 245% | 60, 132% | 60, 106% |
| 60 | 126, 233% | 60, 140% | 60, 113% |
| 250 | hung, see *X11* | -- | 60, 114% |

The thinkpad, `x11-vulkan-bare`, a 1366x768 panel at 60.01 Hz. The border
row there was 32 fps at three cores either way: a drag of the testbed's corner
is lavapipe drawing the testbed's scene at every size, and the spacing has
nothing to take off that. What did was the scene's own arithmetic (*X11*,
*On lavapipe a frame is its pixels*): under `noshm`, 45 fps at 283%.

**The fence wait is part of the period, though it is no spare time.** It was
left out, as it is left out of the late-latch signal, on the reasoning that a
device behind should collapse the estimate and so switch the spacing off. But
where a FIFO swapchain is held to the display is the driver's choice, and
NVIDIA's on a hybrid laptop — a GTX 1050 Ti presenting through the Intel
device's panel, 582.78 — holds it in the fence: `wait 16.38`, `present 0.11`,
`gpu idle 0/31` on an empty scene at 60 fps. The sum there was the frame's
cost alone, a fifth of a millisecond; no period was learnt, nothing was spaced,
and the window ran at 72, 104 and 95 fps at 5, 15 and 30 sizes a second, which
is the "without" column of the table below on a machine that had the spacing.
With the wait counted (`App::device_block`) the same cells are 60, 55 and 56.
A device that really is behind now reads as a longer period, and spacing by
that is spacing by the rate the loop runs at anyway. The late-latch hold still
leaves the wait out, and on that device still settles at zero: there is no
block to spend.

**A sample half again the estimate is a missed cycle and is dropped**, which is
the rule `LATE_MISS_FACTOR` states and every period estimator in
`src/core/frame.c` keeps; the one exception is a run of them under an estimate
that says nothing blocks (`PERIOD_RELEARN_RUN`, *Late latching*). The sum cannot
tell a frame that missed its cycle from a longer period — the hold and the block
simply add up to twice as much — and this desktop drops 0.3–0.6% of cycles by
itself, each of which would fold a 33 ms sample in at 5%. Without the guard the
estimate sits anywhere between 16.65 and 17.10 ms against a true 16.68, and
spacing against a period 4% long is 57 fps on a 60 Hz display. With it the
estimate holds 16.63–16.73.

What it is worth, on X11 against a 59.95 Hz display, driving a 1280×720 testbed
window at a fixed configure rate: with no spacing at all, with the spacing
anchored on the rebuild, and as it is.

| configures/s | without | rebuild-anchored | turn-anchored |
|---|---|---|---|
| none (idle) | 60 fps, 2.1% of a core | unchanged | unchanged |
| 15 | 74 fps, 12% | 80 fps, 11.3% | **60 fps, 8.5%** |
| 60 | 117 fps, 16% | 82 fps, 14.8% | 60 fps, 13.8% |
| 120 | 115 fps, 22% | 60 fps, 14.3% | 60 fps, 14.2% |
| 235 | 235 fps, 43% | 60 fps, 14.0% | 60 fps, 14.0% |

And across all three environments, driven identically — a caller asking for
its own sizes from a thread of its own, an empty scene, frames presented and
per cent of one core. Each X11 and Win32 cell is rebuild-anchored →
turn-anchored:

| sizes/s | X11 | Wayland | Win32 |
|---|---|---|---|
| idle | 60 → 60, 2.3 → 2.5% | 60, 2.5% | 60 → 60, 2.7 → 2.8% |
| 5 | 70 → 59, 6.5 → 4.7% | 60, 3.1% | 71 → 60, 8.2 → 6.2% |
| 15 | 83 → 59, 12.6 → 8.5% | 60, 4.5% | 82 → 60, 12.5 → 12.0% |
| 30 | 71 → 59, 11.8% | 60, 6.3% | 75 → 60, 14.0 → 14.3% |
| 45 | 90 → 60, 13.5 → 14.0% | 60, 7.5% | 90 → 60, 17.1 → 17.3% |
| 60 | 60 → 60, 15.1 → 14.8% | 60, 8.6% | 62 → 59, 20.0 → 19.8% |
| 250 | 60 → 60, 15.5 → 14.6% | 60, 10.2% | 57 → 60, 32.3 → 32.6% |

Wayland is the control and is flat at 60 throughout: it waits on
`wl_surface.frame` for every vsynced frame and has no anchor to get wrong. That
is what says the rule is the anchor rather than anything about swapchains.
Win32's cost at 250 sizes a second is `SetWindowPos` re-entering the window
procedure once per *request*, which is the caller's rate rather than the
display's — see *Win32* below.

A rebuild costs 4.0 ms on X11, of which 3.6 is inside `vkCreateSwapchainKHR` and
0.07 is the depth attachment, with 0.02 for the views, semaphores and command
buffers and nothing measurable for the framebuffers or the hand-over to the
retired list — timers inside `recreate_swapchain()`, the mean of a hundred
rebuilds, `fenestal-dev pace` (`fenestal-pace` then) asking for 30 sizes a
second around 1000x654. So there is no cheaper rebuild to write and the count is
the only figure that can come down. The same build on Wayland is 0.47 ms, 0.39
of it the driver's call: what X11 pays for is the server's side of a new
swapchain, which is one more reason the spacing matters most where nothing
invites. At 60 configures a second it cannot: sixty configures need sixty
rebuilds, and what the spacing removes there is the second present in each
period rather than a rebuild. Above the display rate it removes the rebuilds
too, which is where the 43% goes. Win32 is the case that needs it most rather
than the same case: `WM_SIZE` comes out of the modal resize loop at
pointer-message rate, which is not the display's.

Every backend but Wayland has no invitation, so the skip is split across both
seams. `FnlBackendVtbl::window_on_screen` is the window server's half —
minimized or hidden, which Win32 answers from `IsIconic` and `IsWindowVisible`,
and which Wayland declines to answer because not inviting says it more
precisely. `FnlRendererVtbl::occluded` is the graphics API's half — *covered*,
which no window server but the Mac's reports. Either saying no is enough.
`backend_frame_wait_shown()`, the frame wait those backends name, has to *wait*
out `FRAME_WAIT_S` rather than return false at once: the loop answers a skip by
going straight round again, so a bare `return false` would spin on the
visibility test instead of on the present.

`vk_occluded()` answers false, which is the honest answer for a renderer with no
such report — Vulkan has nothing like `DXGI_STATUS_OCCLUDED` anywhere in WSI, so
it does not know and must not claim the window has gone. The one exception is
the Mac, where AppKit's occlusion state is the window server's own report and
MoltenVK's layer is Metal's: the bridge reads it there (`VkBridge::occluded`),
as Metal's does. On Wayland that costs
nothing. On Win32 under Vulkan a *covered* window goes on rendering while a
*minimized* one is parked by the backend half: a stated limitation rather than
a silent one. Direct3D 12 does report it, and the loop parks on that (*A
window nobody can see*).

X11's pump blocks on its windows' connections and the wakeup eventfd exactly as
Wayland's does on its one, and — like Wayland's — the wait is indefinite where
no deadline is owed. That costs a **second X connection**, and the two are the
same decision.

An epoll set is a claim that a socket with nothing to read means there is
nothing to do, and that claim only holds where the waiting thread is the sole
reader. Mesa's WSI *blocks* in whatever connection it is handed —
`xcb_wait_for_special_event`, once a frame in FIFO — and every ordinary event it
reads on the way to its own goes into xcb's decoded queue rather than staying in
the socket. Share one connection and there is a window, between the queued pass
finding nothing and `epoll_wait` blocking, in which an event taken by the other
reader leaves the socket empty and the queue full. Bounding the wait bounds that
but does not remove it, and what it costs is the last event of a gesture held
for the length of the bound: a pointer stopping short of where it was put down
and catching up a tenth of a second later.

So `BackendState::conn` is the window's and only the pump reads it, and
`BackendHostState::gfx` is handed to `VK_KHR_xcb_surface` and belongs to the
presentation engine — the *host's*, one for the program, since a host has one
renderer and so one presentation engine. The window is created on the first
and presented into through the second, which needs no arrangement: an X
resource id belongs to the server, not to the client that asked for it. The
cost is one descriptor, one `xcb_connect` at startup, and one rule — a
*reader* on either side must not cross over.

The host's and not the window's is the multi-window half. Mesa's X11 WSI
keeps state keyed by the `xcb_connection_t *` it was handed, XFixes regions
among it; a connection destroyed with its window and rebuilt by the next one
can come back at the same address, and the engine then names regions on a
display that is gone — measured on RADV as `X error 1 … request 137.5`
(XFixes) on the graphics connection and once `radv/amdgpu: Failed to allocate a
buffer: size 40802189312 bytes`, a 38 GiB size derived from the stale region. A
second window's own connection bought nothing in exchange: it was never read by
the pump, and there is one renderer to present with.

A write may cross over, with one duty: libxcb polls the socket for input
while it waits to send, and reads whatever has arrived into the decoded queue,
which opens the same window from the writing side. So whoever writes on
`conn` off the pump wakes the pump afterwards, and its turn drains the queue:
the sync counter's value is the only such write, set and flushed by
`x11_flush()` on the render thread and `x11_ack_release()` on the renderer's
waiter, and queued for the woken pump to send by `x11_frame_cancel()` and, where
a new swapchain discards the frame a value was kept for, `x11_frame_request()`.
The pump's own flush comes ahead of its queued pass for the same reason, never
between that pass and `epoll_wait`.

Two smaller consequences, both in `x11.c`. The graphics connection's ordinary
event queue has no reader of its own, so the pump drains it (`gfx_drain`) with
`xcb_poll_for_queued_event` — the form that cannot touch the socket. What lands
there is errors, worth a line each, and Present events orphaned when a swapchain
rebuild unregistered the special queue they were bound for; once per pump turn
is enough for the second, since a rebuild answers a resize or a state change,
which is an event, which is what woke the pump. And the graphics half goes last:
a window's surface is destroyed before `x11_window_close()` destroys the window,
and `x11_host_close()` disconnects once the last window has gone.

### At rest

**A frame that would show what the last one showed is not drawn.** The
recording cache already knew when that was -- the draw state compared equal,
no event was queued, `fnl_invalidate()` had not been called -- and presented
the command buffer it had, every refresh. On a GPU that cost 2-3% of a core.
On a software device it is the whole cost: the ThinkPad's lavapipe,
`fenestal-pace` at rest under `noshm`, spent 50% of a core rasterising the
same image across its four threads and the X server 31% taking each one in.
So `rest_owed()` (`src/core/frame.c`) asks, after the state is latched and
before anything is acquired, whether there is a change -- a rebuild, of the
swapchain or the scene's image, a configure to acknowledge, something urgent, a
recording no submitted frame has drawn -- and a turn with none draws nothing.
The window keeps what it shows; nothing about a presented image is withdrawn by
not presenting the next. The one server that does withdraw it is an X server
nobody composites, which keeps no window's contents and paints the background
over what was covered: there an `Expose` is an `fnl_invalidate()` (`x11.c`).

**The loop waits for a signal, or one period.** Nearly every change a frame
shows signals `App::cond`: a size, a scale, a state flip and quit did already,
and a queued event (`app_event()`), `fnl_invalidate()`, the output, the hovered
button and the reticle now do too. The period (`pace_period()`, or 1/60 s
where none is known) is the fallback for a change that signals nothing (a new
title), or one signalled between the decision and the wait: either waits as long
as it did for the next present. An event or an invalidate that landed there is
looked for ahead of the wait, which then does not start. The wait ends sooner at
a time `fnl_invalidate_in()` asked for (`rest_wait()`). A loop at rest waits on
one lock and a compare a period; the turn it wakes runs the published state and
the rest check, and draws and presents nothing.

**The frame that answers is drawn at once.** No spacing and no late-latch
hold: the swapchain's queue is empty, so it is shown at the next refresh
however late in the period it is submitted, and holding it would only risk
the one after. What would read the gap as a measurement is restarted there --
the frame-rate window, the spacing's anchor, the slack controller's settle, the
gap between invitations (`App::late_cb_floor`) -- so a rest is neither a slow
frame nor a long period.

**Three things keep a window drawing.** `REST_AFTER_PRESENTS`, 120: a window
does not rest until its period is learnt, or the first drag after a rest is
spaced by nothing where nothing announces the period (no refresh reported; see
the NVIDIA figures above). `REST_SETTLE`, up to `MAX_FRAMES_IN_FLIGHT` frames
after each change: a retired swapchain is freed only by submitted frames
counting it down, and so are a caller's images destroyed and their uploads.
They stop as soon as the renderer holds none of those
(`FnlRendererVtbl::retiring`), so a change that retired nothing is one
frame, not three. Vulkan's `vk_retiring()` asks for retired swapchains,
images and uploads; Direct3D 12's `d3d_images_held()` for the images and
uploads `d3d_images_retire()` keeps until the fence passes, which the
frames' slot waits let go -- its swapchain is resized in place after a
queue wait, so nothing else is held; and Metal holds nothing, an image
being released at once and its command buffers keeping it while they run.
A renderer that does not say draws all of them. A program whose picture changes
twelve times a second on fpbox's lavapipe presented 39.7 frames a second with
them and 16.6 without, every picture shown, at 5.5% of a core where it was 8.8
(*The scene as pixels, on a software device*). The same program on schenker,
the frames forced back by a switch in a throwaway build, 20 s a run,
alternated: Metal presented 39.7 and 40.0 a second with them and 16.9 and 16.5
without, at 6.2-6.4% of a core against 3.5-3.6 (14.4 against 34.8 on a second
level), and Direct3D 12 on the HD 630 39.7 and 39.2 against 16.8 and 16.9 --
what Vulkan on MoltenVK presents there, 17.1. The Metal round passed, 86
checks; the Direct3D 12 rounds on both GPUs failed the same drag and size-floor
checks with the entry and without it, five of 180 each time (2026-12-13). And a
queued event, as before, where there is a callback to drain it: a caller that
never drains
records every frame, as it always did.

What it is worth, `pace_sweep.c` before and after, the same programs on the same
machines: frames presented and per cent of one core. A size request is a
change, so a rate under the refresh is now drawn at about three frames a
request -- the one that shows it and `REST_SETTLE` after -- and not at 60.

| sizes/s | x11-vulkan | wayland-vulkan | bare@thinkpad, `noshm` |
|---|---|---|---|
| idle | 60, 2.3% → 0, 0.3% | 59, 2.5% → 0, 0.2% | 60, 54% → 0, 0.2% |
| 5 | 60, 4.3% → 20, 2.7% | 60, 3.0% → 20, 1.3% | 60, 57% → 30, 21% |
| 15 | 60, 7.2% → 20, 4.8% | 60, 4.0% → 30, 2.5% | 60, 79% → 30, 66% |
| 30 | 60, 9.7% → 60, 8.7% | 60, 5.8% → 60, 5.5% | 60, 98% → 60, 98% |
| 60 | 60, 13.2% → 60, 13.0% | 60, 8.0% → 60, 8.2% | 60, 113% → 60, 113% |
| 250 | 60, 14.2% → 60, 14.2% | 60, 9.5% → 60, 9.2% | 60, 114% → 60, 114% |

The thinkpad's X server took 31% of a core more at rest before, and nothing
after; `fenestal-pace` there had been 50% lavapipe's four rasteriser threads
re-drawing one image, of which a single thread does the work in 24%. The
schenker laptop at rest, 4.2% → 0.5%. From 30 sizes a second up every
frame shows a new size and nothing changes; the border rows are as they were.

**A rest silences `--frame-times`.** Its half-second line restarts with the
frame-rate window at every wake, so a window that drew a size and rested before
the next one printed no line while it was driven -- at 5 and 15 sizes a second
everywhere, and at every rate on Windows once its frames were held until shown.
The sweep averaged the lines it had, the settle's, and read 20 or 30 for any of
them, or 10 where the settle left one line. The 5 and 15
rows above were read that way; counted (`fnl_frame_stats()`, which
`fenestal-dev pace` prints for its drive and `pace_sweep.c` reads), they are 19
to 20 and 45 to 47 on every machine of 2026-10-30, three to four frames a size,
as the rule says. A rest now begins with a line for the frames drawn since the
wake (`rest_owed()`), so such a drive prints one a size. Cost sampling keeps the
window going (`fnl_set_cost_sampling()`), so the testbed under
`--footprint-log`, which turns it on, prints its lines through a drag.

It is also what a key costs. An unbound key was timed from the
portal to the echo, on a still window and then with the scene moving (the round
has no such check). Before, every window drew, and X11 read 32 ms where Wayland
read 16: the key waited out the X11 turn's spacing, hold and acquire before
anything recorded. Now, at rest and then moving, x11 12 and 12 ms, Wayland 11
and 16, the thinkpad 18 and 30. About 11 ms is the portal and the compositor,
and is in every figure. The thinkpad's moving one is lavapipe's frame:
`--frame-times` there, the testbed's scene moving at 1206x648, reads 26-27 ms a
frame and 38 fps, 28-30 ms and 35 fps under `noshm`, all of it in `present`
and none in pace or hold. A key that lands during one waits for the next
record, half a frame on average.

`fnl_fps()` keeps the rate the window last drew at, since a reading of zero
would be a change and draw a frame to show it. `--frame-times` prints `frame
at rest: 0 fps, nothing drawn` each half second instead of its usual line,
or how many frames were drawn to show the figures alone.

**What a frame costs is the figure for rendering, not the rate.** A window
that draws only when something changed draws at whatever rate its input
and its animation ask for, so `fnl_fps()` says how often, never how fast:
a still window and an idle GPU read the same as a struggling one. So the
library times each drawn frame instead, in two halves, as running means
(0.9 to the old, 0.1 to the new) over the frames drawn, kept while none is
and started again on another device. Each half spans the same thing on
every renderer, since the GPU ranking puts them in one list (*What a frame
costs, compared*, which has the measurement):

- **The GPU's**, from the frame's first command to the end of its
  drawing, the copy path's readback in it and a snapshot's copy not, by
  timestamps each renderer writes into the frame and reads back once the
  frame's own fence has signalled, never waited for (`app_gpu_time()`):
  Vulkan a query pool of two per swapchain image, at the top of the
  image's command buffer and after the copy path's readback -- the buffer
  is submitted again unrecorded while the draw state stands, so the reset
  is in it; Direct3D 12 a timestamp heap resolved into a
  readback buffer at the list's end, its second stamp ahead of a
  snapshot's copy; Metal the command buffer's `GPUStartTime` and
  `GPUEndTime`, read at the slot's wait and not in a completion handler,
  which could run after the App is gone, and not taken from a buffer that
  carries a snapshot's blit. A device that keeps no time
  (`timestampValidBits` 0) says -1.
- **The render thread's** CPU time, from the end of its waits for the
  device and the display to the return of the call that hands the frame
  over (`app_frame_mark()`): the submit, the present and KMS's copy path's
  readback and copy in it, a wait that blocks out. The late-latch cap's
  `late_cost` is nearly the same span in wall time, up to the present
  call, which the pacing needs; the figure falls back to a wall-clock mean
  (`App::wall_cost`) where the thread's CPU time is not known.

`fnl_frame_gpu_ms()` and `fnl_frame_cpu_ms()` read them from any thread;
the metrics panel shows both, and `1000 / max(gpu, cpu)` as the
rate the slower half allows, the CPU's being the whole turn's where that is
known (*The metrics panel*). Seen on this desktop: the testbed at rest on the
RX 590, GPU 0.07 ms, CPU 0.12 ms, max 8620 fps, under a counter that read 60.

**Published, and in the draw state.** A caller can only draw a figure from
`on_overlay`, which runs only once a frame is already being re-recorded, so
a figure the draw state does not carry is drawn whenever something else
happens to change: late, and after a move to another GPU not at all -- the
first GPU time arrives frames after the move, by which time the window was
at rest with a dash. So the two means are published (`app_cost_publish()`, with
the thread's whole turn for the panel) into the pair `fnl_frame_*_ms()` read and
the draw state latches, and a change re-records as `fps`'s does. Not every
frame's: a figure that moved with every frame would make every frame ask for the
next, and the window would never rest. While frames are drawn, once the
counter's window (`FPS_WINDOW`, 0.333 s); at once where a figure was unknown;
and once more after the window comes to rest, for the last frames' times. Those
are read when the frame is done, which a window at rest never reached by drawing
again, so every renderer answers a non-blocking poll for finished frames
(`gpu_time_poll`), asked every turn of the loop, at rest too. The frame drawn
at rest for the figures alone owes none of its own (`App::cost_counts`), or a
still window would draw five times a second for good. Measured on the RX
590 under GNOME, Wayland and Vulkan, at 0.5 s: the line moved twice
a second while the scene moved, and the testbed at rest, after a move to
lavapipe and back with no input after either, used 0.0 to 0.3 % of a core,
with both figures shown.

**Measured at rest only where the caller asks.** A window at rest draws
nothing, so the figures stay the last drawn frame's however long it rests.
A caller that shows them can keep them live: `fnl_set_cost_sampling()` has a
window at rest draw one frame every `COST_WINDOW` -- the recording it has,
or the overlay again where the published figures moved, which in practice
is every time, so it is one re-recorded frame five times a second -- and
every such frame counts (`App::cost_counts`). The frame-rate counter goes
on counting through the rest then, and reads what is drawn, five frames a
second; its window and the publishing are one (`fps_update()` says when a
window closed, and `app_cost_publish()` publishes with it), so the three
figures move in one re-record rather than two out of phase, and a change to
the counter alone is a change to the figures (`draw_state_update()` leaves
it out of what counts as moved). Neither that frame nor one drawn for
the figures alone restarts `REST_SETTLE`: nothing was retired, and three
frames a time would triple what sampling costs. Off by default, since a
window nobody is reading the figures of should not pay for them, and the
metrics panel shown does not turn it on (*The metrics panel*); the
testbed turns it on for `--footprint-log`, and for a benchmark run unless
its `cost-sampling` option is off (on by default). Measured on this
desktop, the testbed at rest with the panel up when the panel sampled:
at 0.5 s, 0.2 % of a core on the RX 590
and 13 % on lavapipe, whose frame is rasterised on the CPU; at 0.2 s, where
`fnl_fps()` reads 5 at rest and a steady 60 with the scene moving, 0.6 %
on Wayland Vulkan, 0.4 % on X11 Vulkan and 30 %
on lavapipe; with the panel down, 0.2 to 0.4 % throughout. `--frame-times`
keeps a half-second line on a clock of its own (`FRAME_TIMES_WINDOW`),
each with the frames its window drew: `pace_sweep.c`'s border row adds up the
lines that arrive under the press, to the one read that follows the release, and
divides by the time they span (`frames_line()`), so a rest inside a drag counts
as time with no frames.

### Late latching

The frame's state is sampled after most of the display period it will sit
through has already passed, so what finally appears is that much newer. On by
default; `--no-late-latch` disables it and `--late-latch=<ms>` pins the delay.

The hold is portable. How long to hold for is arrived at two different ways,
because the window servers do not offer the same signal, and
`FnlBackendVtbl::invites` picks between them.

**Where frames are invited (Wayland), the delay is probed for.** Creep it up,
and treat an invitation arriving two periods after the last as having crossed
the line. The invitations are quantised to the compositor's own frame, so a
commit that missed one is answered a whole period late — which is what a present
timestamp would say, without a wait the loop cannot be interrupted out of. Two
things took measuring to get right: the period estimate has to survive both
kinds of outlier, so only gaps that look like a period are averaged in; and a
single miss is not evidence, since compositor hiccups produce them at any delay.
The cap is `period - 2 ms - 1.5 × cost`, and it rather than the misses is
normally what stops the walk. Probing does not start until sixty presents
(`LATE_SETTLE_PRESENTS`) and then sixty steady gaps (`LATE_STABLE`) have gone
by, two seconds at 60 Hz, and only ordinary frames are delayed — a rebuild is
answering the compositor and goes out at once.

**The quantising is the compositor's, though, and not every one keeps it.**
weston holding a late commit for a FIFO barrier or a commit time -- as
NVIDIA's WSI asks, with both, of a FIFO swapchain, which a vsynced one was
when measured and still is where the surface has no `MAILBOX` -- answers it
a little late instead: on schenker's GTX 1050 Ti (580.178.04, 2026-10-19),
with `WAYLAND_DEBUG` beside `wp_presentation`'s own times, the screen's gaps
stayed 16.7 and 33.3 ms while the invitations' slid, 17.3, 18, 20, and 24 to
27 for a missed cycle, about the 1.5 periods a miss is read at. Averaged in,
the slide raised the period and the cap with the hold, which walked past the
period itself (17.7 ms) and drew `pace_sweep.c`'s draw row at 40 fps; a pinned
8 ms or no hold drew 60. So the gaps are also read as the measured
controller reads its turns: averaged (`App::late_turn`, the same weight)
against the period, longer by `LATE_SLIDE` and the hold is cut under its
ceiling. Only gaps inside that margin teach the period, and a longer one is
adopted only when nothing over `LATE_HOLD_MIN` is held, so a slower display
is still learnt. The margin is 3%, not `LATE_OVERRUN`'s tenth: a gap is
the frame rate, where a turn is not, and at a tenth the same row sawed
between 48 and 60. At 3% it held 59.6 and 59.8 fps in two 30 s runs, the hold at
10 to 12 ms; GNOME's draw row stayed at 60, its hold cut once from 14.3 ms
after a 58 fps half-second and creeping back.

**Where they are not (every backend but Wayland), the block is measured.** With
no invitation to wait on, the loop runs straight into `vkAcquireNextImageKHR`,
which does not return until the presentation engine releases an image — and how
long it sits there *is* the spare time in the display period. The delay is
`(held + blocked) × LATE_SLACK_SPEND`, which is 0.75; the remaining quarter is
headroom for a frame that costs more than the one measured. `late_latch_slack()`
in `src/core/frame.c` is the whole of it.

At the fixed point the delay is three times the block, since `d = 0.75(d + b)`
solves at `d = 3b`. Hold too long and the queue drains, the block reads zero and
the delay is cut by a quarter; and on a GPU-bound frame nothing is ever queued,
the acquire never blocks, and the same factor decays the delay to nothing —
correctly, because there the CPU's idle is the fence wait, which is the GPU
being behind rather than the display being ahead.

**That argument holds only while holding longer makes the block shorter, and
neither figure says whether it does.** Two things break it, and both read as
*more* slack the more is held. A hold that comes back late: the sum counts the
overshoot, so a wait that asked for 11 ms and took 25 argues for a longer one.
And a present that blocks on work rather than on the display, which no hold
shortens at all. Measured in the Windows guest, where both are true at once —
lavapipe's present is the rasteriser, and the wait was on a 15.6 ms tick — the
testbed ran at 30 fps with `--no-late-latch` and at 20 without it:

```
frame 33.52 ms: pace  0.01 ... present 33.35 (hold  0.00, 30 fps)   --no-late-latch
frame 57.70 ms: pace 41.56 ... present 17.54 (hold 25.23, 17 fps)
```

So held turns are read against what a turn costs with nothing held
(`App::late_base`: the hold, the block and the frame's own cost summed a turn,
averaged over the turns whose hold was zero, of which the first
`LATE_BASE_TURNS` are taken before anything is held).
Read as an average (`App::late_turn`) and never one at a time: on X11 a long
turn and a short one arrive as a pair with nothing wrong, 19.6 ms then 13.8,
and a rule that counted single turns past a tenth walked an 11 ms hold down to
1 ms inside five seconds. An average more than `LATE_OVERRUN` times the base
is holds lengthening turns, and the delay is cut under a ceiling that creeps
back, which is the probe's answer to a missed cycle. A delay under
`LATE_HOLD_MIN` is not waited for, so one cut far enough is no hold, and the
turns that follow are unheld ones that keep the base current. The same margin
the other way is a faster display, and the base follows the average down. The
margin is a tenth and not a half, because a missed cycle does not show as two
periods here: the drained queue lets the acquire through, and the turn is the
hold alone.

A software device is left out before any of that. Its present waits for the
frame to be drawn, so `App::present_block` stays unmeasured on a
`VK_PHYSICAL_DEVICE_TYPE_CPU` device and late latching is inert there, as it is
for any renderer that cannot measure the block. Inert means no hold only because
the figures start again with the device: where nothing invites, a rebuild of it,
a move's included, forgets the hold, its ceiling and the base
(`late_slack_forget()`, as a wake from sleep does). Kept, the hold a GPU had
learnt stood for good on the software device after it, where nothing measured
could cut it, and cost far more than its length. On schenker's KMS at
3840x2160@30, llvmpipe after NVIDIA's Vulkan held 13.8 ms a frame and drew 10
fps; with no hold it drew 30. The work was the same: a short wait each frame
with every core idle kept the CPU's own clock choice (HWP) at 1.1 GHz with four
cores' worth busy, at 5 W and with no limit reported, where llvmpipe started
there ran at 3.4 GHz, and holding the clock at 3.4 GHz gave the 30 fps back. The
GPU ranking measured the same slow state, 10 fps for Vulkan's software entry,
since a calibration moves to each; with the hold forgotten, two calibrations
there measured 38 and 32. That spread is the machine's: under its energy
preference `balance_performance` HWP drops the clock to 1.1 to 1.6 GHz for
seconds at a time under llvmpipe's load, still with no limit reported (llvmpipe
at 15 fps there), and under `performance` holds 3.4 GHz (30 fps throughout). A
figure for a CPU rasteriser is as steady as the machine's clock policy.

`App::present_block` therefore excludes every fence wait and includes the
present call as well as the acquire, because which of the two a driver blocks in
is the driver's business. On X11 the display hold's wait (`App::display_block`)
is added to it, since the spare time is spent there once the hold drains the
queue (`slack_learn()`). `present_block` is the renderer's measurement rather
than something the loop could time from outside `draw_frame()`, and that is the
whole reason it is a field on the contract. A renderer that cannot measure it
leaves it negative.

**A present that does its work on this thread is not all block.** KMS's copy
path presents inside `vkQueuePresentKHR`'s place: the device's fence is waited
out, the frame is read back and swizzled into the scanout buffer by the CPU,
and only the flip's wait for the vblank is the display's. Counted whole, that
span read as spare time the hold could spend, so the hold always aimed at
0.75 of the period and the draw work after it pushed the frame past the
vblank every few seconds -- 58.5 to 59.2 fps with a p99 of 33 ms against the
display path's 60.0 and 16.8. The backend measures the flip's wait into
`App::present_idle` (`scan_flip()`), the renderer takes the rest as the
device's block (`frame.c`), and the sums the controller uses still come to
the period. On schenker's eDP, NVIDIA drawing and copying onto it: 60.0 fps,
p99 16.9, the latch 9.9 ms before the frame was shown, against 13.8 before.

The measured controller ignores `LATE_SLACK_SETTLE` frames after a rebuild of
the swapchain or the scene's image, or a wake from rest. A new swapchain has no
presentation history, so it is not only the first present that goes out
unthrottled — the queue stays refillable for as many frames as it has images,
and every one reads a block of nearly zero. Eight frames is the most images a
swapchain here may have (`OVERLAY_MAX_IMAGES`).

`late_cost` — the frame's own cost, which the cap subtracts 1.5× of — must be
measured from the far side of the device waits, not from `App::latch_time`.
Where the throttle sits *between* the latch and the present, measuring from the
latch charges the whole display period to the frame, the cap goes negative,
clamps to zero, and the delay never leaves the floor.

Wayland does not use the measured signal because it has nothing to measure: the
frame callback is that backend's throttle and the acquire is not.
`--frame-times` said so outright, in its format then: `pace 16.4 wait 0.09`
on the Wayland build against `pace 11.5 wait 5.1` on X11.

Measured on a 59.95 Hz display, the testbed's scene: the hold removes about
11.5 ms of staleness from a 16.7 ms period, and the period does not move — frame
time is the same to within 0.06 ms with the hold on and off, and the sub-60
second count is the desktop's own noise floor either way. Both controllers
settle in the same band, one by crossing the edge and one never touching it.

Three alternatives were turned down and are worth not re-proposing. The
acquire's timestamp fed to the *probe*: a FIFO acquire is quantised only while
the queue is full, so hold long enough to drain it and the gap slides smoothly
instead of doubling — the signal goes soft exactly where it has to be sharp.
`VK_GOOGLE_display_timing`: a real per-present timestamp, implemented by Mesa on
X11 and broadly not by Windows drivers, so it solves half the problem in
exchange for a second controller to fall back to. `VK_KHR_present_wait`: a
stronger fact, answered by *blocking*, which is the one thing the invitation was
preferred for not doing.

**No period yet is not "unthrottled", except where it never will be.**
Where nothing invites, the loop spaces turns by the output's refresh when
the measured period is under `PACE_UNTHROTTLED` of it, since that is a
swapchain throttling nothing (`pace_period()`). With no period yet it did
the same, and on amdgpu's display path (this desktop's console, RADV,
60 Hz) that starved the measurement: spaced every turn, FIFO never fills,
and the few turns the spacing did not hold block for 3 to 9 ms, which is
what the period samples sum -- the early learner settled on 7.5 ms, the
estimate fell to about 2 ms and stayed, since a sample over 1.5 times the
estimate is dropped as a missed cycle, and the hold went to 0, late
latching off. `FNL_COST_PARTS`'s `period samples` line showed it. The
rule "no period, space every turn" is load-bearing in one place: a
software device's present waits for its rasteriser and is never sampled,
so there "no period yet" is for good, and the spacing is what holds
lavapipe on a bare X server to 60 rather than 135 (measured, the one time
the rule was dropped for all). So each renderer says which it is
(`App::present_untimed`, from what it already knew: Vulkan's
`phys_software`, Direct3D 12's WARP), the spacing
keeps the old rule there, and elsewhere leaves the swapchain to throttle
until a period is learnt. And the threshold is 0.6 of the refresh, not
0.9: the probe's deliberate miss puts a few short samples beside it,
which took a correct 16.5 ms estimate to 13.7 (0.82), under 0.9 and into
the same starvation; a swapchain that throttles nothing reads far under
(lavapipe's 7 ms, 0.42).

**An estimate that says nothing blocks is put right when the samples say
otherwise.** A swap may let a new window's presents through unthrottled for
a while and block for the refresh ever after. The sixty presents the
estimators wait out can end inside that burst, so the first settled sample
is the frame's own cost, about a millisecond, and it replaces the estimate
whole: under `PACE_UNTHROTTLED`, so the loop spaces every turn by the
refresh, which samples nothing, and the hold stays at 0. With the spacing
off, the swap would block a whole frame and the estimate still read the
millisecond, since every true sample is over `LATE_MISS_FACTOR` of it and is
dropped as a missed cycle. So two things, both only while the estimate is
under `PACE_UNTHROTTLED` of a reported refresh: eight samples in a row that
it would drop, agreeing with each other, replace it (`PERIOD_RELEARN_RUN`; a
missed cycle is one sample, never eight alike, and an estimate at the
refresh is never touched, so a device falling behind for a while is not
taken for a new display); and while the spacing holds every turn on a device
whose present is timed, a burst of eleven turns is let through unspaced
after 120 spaced ones, the gap doubling after each burst that changed
nothing to 3840 turns (`period_probe()`), so the swap can say it blocks.
Where the swap really never blocks, the probe's bursts are the cost: over a
20 s measure at 60 Hz such a window drew 1221 frames where the rate is 1200,
the extra 21 the bursts of eleven, and nothing else of it shows.

**Nor is a missed cycle taken for the period.** The first sample after
rest can span two refreshes, and the first settled one replaces the
estimate whole: one round of `pace_sweep.c`'s border row in four on this desk's
`x11-vulkan` (at `ee3e917`) learnt 33.20 ms there and spaced the whole
drag to it, 32 fps, since a rebuilt swapchain blocks on nothing and no
sample came to put it right. Where the output reports its refresh, a
sample over `LATE_MISS_FACTOR` of it is a missed cycle, and neither the
early learner nor the first settled sample takes it (`period_missed()`);
the estimate already learnt drops such samples as before. Not seen at
`d3e64bb` in six rounds, the rule stands on the path, not on a figure.

Measured after, 2026-10-28: amdgpu's display path, the estimate 14.9 to
16.9 ms over 45 s and the hold 4 to 11 ms, where it had been 2 ms and 0;
schenker's KMS, Intel's and NVIDIA's Vulkan at 16.6 ms with holds of 6 to 12 --
Intel's Vulkan on its own panel had learnt no period at all before, hold
0; GNOME's X11 Vulkan at 16.6; aspire's Windows, D3D12 and Vulkan on both
GPUs, the same as before the change; lavapipe on thinkpad's Xorg still
held to 60. The console's own dip every 21 s (below the library)
now costs frames of 17.8 to 18.5 ms rather than 21 to 25: the controller
backs off from a period it knows.

On the Mac, where Cocoa invites nothing and Metal measures every present,
the change was expected to alter nothing, and in frames it does not: two
`pace_sweep.c` sweeps on schenker's HD 630, its panel alone (2026-10-28 at
`dd53eff`, `docs/benchmarks.md`), draw every row at the rate the sweep of
2026-10-22 did, Metal and Vulkan alike -- 20 at 5 and 15 sizes a second
as `pace_sweep.c` then read them (45 to 47 at 15, counted: *At rest*), 60
from 30, 60 drawing and at the border. Their CPU agrees between them
and not with that sweep: Metal's at 30, 60 and 250 sizes a second is 20
to 36% and 69%, against 18, 25 and 60, while Vulkan's is within a few
points. That sweep is single and about 200 commits older, so the rise is
not placed on this change. Three sweeps back to back at one commit
(2026-10-31, `1d987ac`) say how far one moves: Metal's agree within 1.6
points of a core from 5 to 60 sizes a second and 7 at 250 (Vulkan's
within 1.4 and 0.9), at 19 to 30% from 30 to 60 and 58 to 65% at 250,
below Vulkan's at every rate, the frames the same in all three. So the
spread between the earlier sweeps is between sittings, not one sweep's
noise.

A third sitting at `a24e42f` lay between the two, 19 to 31% at 30 to 60
sizes a second and 56% at 250, below Vulkan's again, and a fourth sweep
of the same library a day later read 2026-10-22's, 18 to 24% and 51%.
Three on another day (2026-11-06, `e31d865`, macOS 26.7.1, both panels
lit where the earlier sweeps had one) say the sitting itself does not
drift: 5 and 15 agree within 0.5 points of a core, 30 and 45 within 1.9,
and 250 within 2.6, while the 60 cell moved 7.3 (23.7, 29.3, 31.0) as
October's 250 cell moved 7 -- the noise of a sweep is one cell's, and
which cell changes; the level does move between sittings, 250's 52.5 to
55.1 below October's 58 to 65.

### Vsync and present modes

A window presents without vsync, on the fastest mode the surface offers,
unless a caller changes it: `fnl_set_vsync()` is live, and a change lands at
the next frame. DXGI refuses a `ResizeBuffers` that adds or removes
`ALLOW_TEARING` (E_INVALIDARG), so Direct3D 12 makes the swapchain again when
the vsync changes, the flag following it as *Benchmarking*'s measurement wants
(`d3d_swapchain_remake()`); Vulkan's own swapchain carries the flag it was
made with, so a change there is a new swapchain as on any other window
server. On is `FNL_VSYNC=1` in the environment, read as a window opens, by
`fnl_init()` and `fnl_window_create()`, as `FNL_ECHO_EVENTS` is, or `--vsync` to
the testbed; `fenestal-dev pace` runs vsynced unless `--no-vsync`. Off asks for
the fastest mode the surface offers — `MAILBOX`, which does not tear, or
`IMMEDIATE` — and keeps it.

**On is FIFO, except where the window server invites frames.** There
(Wayland) every vsynced frame already waits for `wl_surface.frame` (*Frame
pacing and the off-screen skip*), so the invitation is the throttle, and on
is `MAILBOX` where the surface offers it: it does not tear, and the frame
the compositor takes is the newest. FIFO there is a second throttle, the
compositor's `wp_fifo_v1` barrier, and the loop can only be as fast as the
slower of the two. Measured 2026-11-29 on KWin 6.8.3, Mesa 26.3.1 RADV, three
outputs (99.98, 74.78 and 59.95 Hz): on the 74.78 Hz one the barrier was
released every 51 ms, and with it the invitations, so `fenestal-dev pace
--draw` drew 17 to 19 fps (`pace` 55 ms) and vkcube's FIFO 19 to 20, while
the same window under `MESA_VK_WSI_PRESENT_MODE=mailbox` drew 75.0 (`pace`
13.0 ms, `miss 0/38`); every `wp_presentation_feedback` there came back
`discarded`, on the other two outputs `presented`, and FIFO drew their full
rate. A compositor that never invites still waits `FRAME_WAIT_S` a frame,
so `MAILBOX` there is no flat-out loop. Every other backend keeps FIFO: its
present is the throttle.

**The cap.** Without vsync nothing paces the loop, and a window that draws a
frame in a tenth of a millisecond would present ten thousand a second and
keep a core and a GPU busy for nothing a display can show. So a frame drawn
without vsync waits for `FRAME_CAP_HZ` (360) since the last one
(`frame_cap_wait()`, the render thread's own `cap_at`): a high-resolution wait
(`fnl_cond_wait_for()`, the waitable timer on Windows), the schedule kept
where it ran a little long so the rate is the cap's and not a shade under it,
and woken early for a quit or an urgent change. Not a rebuild or an urgent
frame, which answer the window server, and not at rest, where the loop sleeps
anyway; vsynced frames are the display's. `FNL_MAX_FPS` in the environment
names another figure and `0` none, read with `FNL_VSYNC`; the titlebar's
spin box then changes it live, in whole hertz and never while vsync is on
(*The titlebar controls*). The figure is read by `env_number()`, not
`strtod()`, so a program that called `setlocale()` for a decimal comma still
reads `59.94`: run on 2026-12-03 under `de_DE.UTF-8` (`printf` writing
`59,94`), X11, `gc`, the cap was 60 with vsync off and the box read 60, and
`FNL_LATE_LATCH_MS=2,5` was refused with its line. `FNL_MAX_FPS` is how a
measurement is taken flat out, which is every figure here taken under
`fenestal-dev pace --draw --no-vsync` or a benchmark row with vsync off, and
those two set it themselves. What
a frame costs is `fnl_frame_gpu_ms()` and `fnl_frame_cpu_ms()`, vsync or
not.

**A program's own cap.** `fnl_set_max_fps()` is the same figure set by the
caller, in whole frames a second, `[any]`, for a program whose frame rate is
an option of its own; `fnl_max_fps()` reads it back, a fraction rounded. The
figure is kept in millihertz, as `FNL_MAX_FPS`'s fraction needs, and a
32-bit atomic in millihertz ends at 4,294,967 Hz, so `App::fps_cap_mhz` is
64 bits (`FnlAtomicU64`, `core/compiler.h`): every 32-bit figure is kept
exactly and read back as it was set. The 64-bit pair is lock-free on every
target, each a 64-bit processor -- `_InterlockedOr64` and
`_InterlockedExchange64` under MSVC, C11's atomics elsewhere, where the
build refuses a compiler that would call out to libatomic for them -- so it
puts nothing on the link line. A figure the GPU cannot reach is frames as
fast as it draws them, as `0` is. An edit open in the spin box is dropped,
since committing it later would put the person's figure over the program's.

The mode is chosen at each swapchain build, from what the surface offered when
the device was built, a rebuild after a loss included
(`choose_present_modes()`), so the status line always reports the mode the
swapchain was actually built with.

A tearing mode waits for the cap and nothing else, and so would never notice the
window leaving the screen. It falls back to the same wait once nothing has
invited it for `FRAME_WAIT_S`, or the backend or the renderer says the window is
not shown.

`FnlRendererVtbl::present_mode_matches()` asks "does the swapchain that exists
already present the way `vsync` asks", and a false is what makes the loop
rebuild. It is a call and not a comparison because what a present mode *is*
differs between graphics APIs — FIFO against MAILBOX here, a sync interval plus
a tearing flag elsewhere, a boolean on Metal. The loop only wants to know
whether it must act.

### Recording

Command buffers are generation-gated: one is re-recorded only when the
`FnlDrawState` it was built from actually changes, and a static screen is not
drawn at all (*At rest*). `FnlDrawState` holds three kinds of thing and
nothing else:

* what the library draws — the titlebar's inputs: focus, maximize, fullscreen,
  the hovered button, the title, the band's height and whose it is;
* what the library *knows* and draws — the outputs the surface is on and their
  size (which `FNL_EVENT_OUTPUT` also reports), the reticle, whether the metrics
  panel is shown and the figures it shows;
* what the frame is drawn from — the scene's size and antialiasing, its
  animation time, the temporal offset a jittered frame is accumulated at and the
  motion its history is reprojected by, and the veil.

Everything a caller *can* observe is covered by `user_gen`, which
`fnl_invalidate()` bumps. A field added here for the sake of a caller's widget
is a library keeping state about a program it cannot see.

**A queued event is a third reason to record**, and it has to be. An
application drains in `on_overlay`, `on_overlay` runs only from a re-record,
and most events move no field above: a key the library does not bind, a scroll,
a button release, a press on a rectangle a custom titlebar claimed, a pointer
crossing anything but the library's own buttons. Without this the state
compares equal, nothing records, and the event waits for something unrelated to
move the frame — while frames are drawn, for the FPS reading to move, which is
up to a third of a second and differs run to run, and on a window at rest for
nothing at all. `fnl_invalidate()` cannot close it either: the only place a
caller could call it from is the drain that is not running. It is the closed
chain `FnlDrawState::fps` documents for one field, generalised, and it takes the
same answer — give the loop a reason to record that the caller had no way to
supply. Gated on there being a callback to drain it — `on_overlay` or
`on_record`, either counts — so a caller with neither does not record for ever
on the first event; and it costs a still window nothing,
because a still window has an empty queue.

**Whether a turn draws is the core's; whether drawing calls `on_record` is
the renderer's.** Everything above decides to draw or to rest, the same for
every graphics API. A renderer that keeps a recording -- Vulkan's command
buffers -- re-records an image only when `record_gen` has moved past the
one it was recorded at -- under TAAU also when the frame slot, or whether the
history may follow, is not what it was recorded with (`frame_record()`) --
and submits it again otherwise. One that does not
records on every turn the core draws, and never on one it rests: Direct3D
12, which could keep a list per back buffer and does not, and Metal, whose
command buffer is used once. One list, reset each frame on the slot's allocator,
is the shape the D3D12 renderer shares the scene's and the overlay's drawing
with; a list kept per image would want Vulkan's retirement of what each names
across a resize, for a saving that recording a few dozen draws does not need.
The public promise is what both keep: `on_record` and `on_overlay` run at least
when something they draw from has moved, and how often beyond that is the
renderer's, said in its interop header. No seam entry carries the
difference, because nothing in the core would read it; a renderer that cannot
keep a recording still draws nothing on a turn the core rests.

`fnl_draw_state_eq()` compares field by field, not with `memcmp` — the struct
has padding that is never written, so a byte compare would re-record every
frame. A `_Static_assert` on `sizeof(FnlDrawState)` is the tripwire: adding a
field fails the build and forces a look at the comparison.

The overlay is three primitives — solid rectangles, antialiased strokes and
glyphs — and each is **one draw call for the whole frame**, but for what a panel
of the library's own or a caller's flush splits (below). Everything is
appended to per-image instance buffers while the layout runs (a frame slot's, on
Direct3D 12 and Metal), and drawn by kind at the end. The stroke stream is the
blended one, and carries the filled shapes that blend as well
(`ShapeInstance::shape_kind`): `fnl_overlay_rect_blend()`'s box, the rounded
rectangle, the disc and the gradient, each over the rectangles it is flushed
with and under the glyphs.

Each stream has a ceiling, and the ratio between them is the figure that
matters: 4096 glyphs, 1024 rectangles, 512 strokes, which is 264 KB an image and
2.1 MB across the eight. The library's own bar spends about 800 glyphs with
everything on, some thirty rectangles and twenty strokes, so what the ceilings
really size is the caller — and because every filled rectangle in this API is a
background, a caller building an interface spends them a panel, a row and a cell
at a time and reaches the rectangle ceiling first. An append past one draws
nothing and reports nothing (`fnl_overlay_counts()` says how full each is), so
headroom belongs where it will actually be needed; 256 rectangles, a sixteenth
of the glyphs, had it in the other place.

**What makes that legal is an invariant, and once the overlay is public it is
the caller's too: every filled rectangle is a *background*.** Nothing solid is
painted over a stroke or a glyph, so collecting the three streams and then
drawing rects, strokes, text puts each primitive exactly where drawing them in
call order would have. Within a stream, instance order is primitive order, which
Vulkan guarantees. `fnl_overlay_flush()` is the escape hatch, and it is why this
is three draws a frame rather than free.

The library itself flushes once, at the end of `draw_overlay()` -- and, while
its metrics panel, its drop-down or a calibration's panel is shown, ahead of
each, the glyphs too, so that the panel covers what came before it; the veil is
drawn after it all. A caller that needs its own layering inside that calls
`fnl_overlay_flush()`, and a caller that needs a scissor — the testbed's
crosshair is clipped to the presentable area — calls `fnl_overlay_clip()`;
`fnl_overlay_image()` flushes for itself. Either way a stream simply flushes
twice, the second picking up where the first stopped via `firstInstance`;
nothing is copied.

`fnl_overlay_clip()` flushes the rectangle and stroke streams itself, before it
changes the scissor, and it has to: a scissor is command state and applies to
the *draw*, not to the append, so a rectangle appended before the call would
otherwise be issued after it and come out clipped by a clip asked for
afterwards.

**Text is not clipped by it**, and that is the invariant's cost rather than an
omission. A caller's glyphs are one draw, so the only scissor they can
have is the one in force when that draw is issued, and the frame takes back a
clip left in force before it issues the glyphs, so a caller's clip never
reaches text. A layout that has to keep text inside a rectangle knows which
lines fall outside it and should not draw them. Splitting the glyph stream on
each clip change would fix it and would cost the property the stream exists for.

The rectangles do not blend. They stand in for a clear, and a clear writes;
blending them would composite each against the load-op clear rather than
replacing it. The one thing still drawn with `vkCmdClearAttachments` is the
transparent grab ring, which wants exactly that — a write of alpha zero, four
rectangles in one command, before anything else in the pass.

A re-record costs about 136 µs with the whole overlay up (RADV, Polaris), two
thirds of it the driver's command-buffer management rather than anything the
overlay does. At 60 Hz that is 0.8% of a frame, so the remaining lever is to
record less often rather than to record faster. Only the counts are baked into
the command stream — the instance *data* lives in host-visible buffers — so a
frame that only moved the crosshair could rewrite the data and reuse the
recording. That is deliberately not done: it trades a legible "the command
stream is unchanged" invariant for half a percent of a frame.

Two smaller things on the same path. The palette is authored in sRGB and
converted once when the surface format is resolved, rather than three `powf()`
per primitive per frame. A *caller's* colours are not a table and cannot be
converted once, so `to_surface()` memoises them instead: 64 entries by the
colour's hash, eight of them probed (`COLOR_MEMO`, `COLOR_PROBE`). Drawing
arrives in runs of a single colour, a panel and every row in it, but as often
in a pair that alternates — a label and its value down a readout — and one
entry missed every call of the second: `powf` was 1.4% of an unthrottled
frame with the testbed's panel up; and a window of panels uses a palette of
thirty in no order a small table can hold, which four entries missed on every
call. Keyed on the blend space and the target's SDR white rather than on the
window, since those and the colour are the whole of what the answer depends
on and a device-loss recovery can re-resolve the surface format under the same
`App`. Thread-local, since each window has a render thread of its own and so
it needs no lock. And the quads are four-vertex triangle strips whose corners
are the low two bits of `gl_VertexIndex`, not six-vertex lists indexing a local
array.

### Per-image instance buffers, and the fence a rebuilt swapchain forgets

Per-image instance buffers are **device-scoped, not swapchain-scoped**, because
a rebuild retires command buffers that still name them. There are
`OVERLAY_MAX_IMAGES` of them for that reason — the image count can change under
a rebuild, so they are sized for the ceiling rather than for the swapchain in
front of them — but they are *one* `VkDeviceMemory` and *one* mapping apiece,
strided, which is what `create_instance_buffers()` in
`src/renderer/vulkan/pipeline.c` does. Eight separate allocations and eight
separate permanent mappings per stream say nothing the one pair does not.

Everything that exists once per swapchain image is sized by the same ceiling:
the views, framebuffers, render-finished semaphores, command buffers and
`images_in_flight` are fixed `[OVERLAY_MAX_IMAGES]` members rather than
allocations, so a rebuild has no allocation of its own to fail and a retired
swapchain carries its arrays by value. A surface that wants more images than
the ceiling is refused, and `image_count` is set only after that check: two
images on one instance buffer is tearing that shows only under load. The
command buffers themselves outlive the swapchain: a retired chain's go back
to `cmd_spare` when it is destroyed, idle by then, and the next build takes
them before it allocates (`image_cmds_make()`), so a resize drag allocates
none past the first chain's unless the image count grows.
The desk's three checker rounds of 2026-12-02, each 35 to 41 resizes on
Wayland under the validation layer, drew with nothing said by the layer.

`images_in_flight` describes frames, not swapchain objects, so a rebuild
resets it — and resetting it to null is the mistake. The re-record guard skips
a null fence — correctly on a first swapchain, where nothing has been submitted,
and wrongly on a rebuilt one, where it is skipping a wait that is owed. (It also
skips a frame known done, `img_serial` against `done_serial`, so the serial is
seeded with the fence.)
`draw_frame()` waits on `in_flight[frame]`, which covers one of the two frame
slots; the other slot's submission can still be in flight. So for exactly one
frame per image after a resize, recording could write instances a retired
command buffer was still reading.

The array is therefore seeded with the *other* frame slot's fence rather than
with null, in `image_frames_reset()` in `src/renderer/vulkan/swapchain.c`,
which a swapchain made and a resize in place both call:

```c
VkFence seed = VK(a)->in_flight[(a->frame + MAX_FRAMES_IN_FLIGHT - 1) %
                                MAX_FRAMES_IN_FLIGHT];
```

Conservative, and it costs no stall: it is a frame that had to finish before
this one anyway. Null on the very first swapchain, since `create_sync()` has not
run yet. A `vkQueueWaitIdle` in `recreate_swapchain()` would also work and is
exactly what the retired-swapchain machinery exists to avoid; Windows alone
makes one, ahead of the first of a run of rebuilds, for Intel's driver
(*Measured on Windows itself*).

The cost of getting this wrong is invisible — one torn frame of glyph instances
during a drag-resize — and sync validation cannot see it at all, since it does
not track host writes to persistently mapped memory. Content putting anything
less forgiving on the same per-image pattern would make it visible.

Retired swapchains are freed once `MAX_FRAMES_IN_FLIGHT` further frames have
been submitted; a burst deeper than `MAX_RETIRED` forces an early flush.

**The caller's copies ride on the same guarantee.** A scene that writes host
memory the GPU reads each frame -- a mapped buffer of a frame's pixels a draw
samples -- has the overlay's problem, and the recording it lives in is kept
per image just as the overlay's is. So `FnlFrame` says which slot a recording
is for and how many there are (`slot`, `slot_count`), and the promise is the
one the overlay's arenas already stand on: `on_record` runs for a slot only
once every earlier submission of that slot has finished -- `frame_record()`
waits on `images_in_flight`, seeded as above across a rebuild -- so a copy a
slot, written there and nowhere else, is never written under a read. Under
Vulkan the slot is the image and the count `image_count`; under Direct3D 12
and Metal, which record anew every frame into the frame slot's allocator or
encoder after `wait_slot()`, it is that slot and `MAX_FRAMES_IN_FLIGHT`. Each
renderer sets `App::record_slot` and `record_slots` before it records, and
every `FnlFrame` built, the overlay's included, takes them from there. The
count follows the swapchain, and a retired chain's command buffers still
read the copies of slots past a smaller new count, so the caller keeps them
all until `on_gpu_lost`, as the overlay's buffers are kept to the ceiling.

**The presentation engine is a thread of its own on some drivers, and the
countdown does not see it.** `vkQueueWaitIdle` says the queue's work is done,
and the countdown says further frames were submitted, but neither says the
driver has finished handing an image to the server: Mesa's X11 present gives
each image to a thread of its own, and a swapchain destroyed before that
thread had attached the pixmap made Xorg answer `ShmAttach` and `DRI3
FenceFromFD` errors over two hundred rapid resizes on fpbox, with the SHM
path on (2026-11-30). So where the device has VK_EXT/KHR_swapchain_maintenance1
and the instance the surface maintenance extension it requires -- which the
X11 bridge names, and no other -- the extension is enabled for its present
fences, even where no swapchain is scaled, which is the other thing it is
for, and every present names a fence
from a per-frame-slot array (`VkSwapchainPresentFenceInfoKHR`). A retired
swapchain's handle is destroyed only once the fence its last present was
given has signalled: on the frame's thread where the destroy is made in
line, on the reaper where it is deferred. `FNL_FAULT("no-present-fence")`
turns it off, and a driver without the feature, or a bridge whose instance
has no surface maintenance, falls back to the countdown
and the queue idle.

The entry owns that fence from the hand-over on. Its slot in the array is
emptied at the hand-over and a fresh fence is made at that slot's next
present, so nothing waits, resets or destroys one the presentation engine
may still be about to signal -- a stale fence is the one a failed present
may never signal, and it never left its slot, which is what lets it be
destroyed and made again.

Each is freed as it expires, and **batching the drains was tried and turned
down**. The destroy needs a `vkQueueWaitIdle` — Vulkan 1.0 gives a present no
fence for the semaphores it waits, so queue idle is the only evidence a retired
`render_done[]` wait has retired, and the present fence above is about the
images — and a drag-resize retires one swapchain per configure, so that is one
full CPU/GPU rendezvous per frame for the length of a drag. (An entry a resize
in place retired has neither a swapchain nor a semaphore, and drains nothing:
`retired_owns_sync()`.) Holding expired entries until the whole set goes quiet
folds them into one drain per `MAX_RETIRED`, which is the obvious-looking win.

It buys nothing once the rebuild spacing (*Frame pacing and the off-screen
skip*) is in place, because that already bounds a drag to one rebuild per
display period, and at that rate a drain costs what an already-idle GPU costs:
157 ticks against 154 over ten seconds of dragging, at both 60 and 120
configures a second, which is the noise floor. The cost is not noise —
`MAX_RETIRED` swapchains alive through every drag instead of two, an image count
of colour buffers each, on the path whose answer to a failed allocation is to
rebuild again. A bound the design budgets for is not a bound to spend for
nothing.

`retired_destroy()` is safe on a half-built entry, and `destroy_swapchain()` is
the same function on the live one: whatever a build that stopped part-way did
not make is null, and destroying null does nothing. The command buffers are the
exception — `vkFreeCommandBuffers` with nothing to free is invalid usage — and
they are allocated all at once, so the first answers for the rest.

### A swapchain larger than the window

**A size costs a swapchain and a depth image, and some drivers allocate
slowly.** On the Raspberry Pi 4 under weston a resize of `fenestal-pace`
spent 21 ms of a 16.7 ms period rebuilding, timed around each step: 14 ms
in `vkCreateSwapchainKHR`, 6 ms making the depth image, 1.1 ms in the
drain before a retire. Every frame missed its refresh, took 33 ms, and so
always found a new size waiting: 30 fps from 30 sizes a second at three
quarters of a core, where the Pi's Xorg, rebuilding every other frame,
held 58. `perf` on the Pi put 88% of the program's time in the kernel: a
third in `memset`, under `dma_alloc_attrs` from the display driver's
buffer allocation, which Mesa makes for each swapchain image a compositor
might scan out; 7% in `clear_page`, the depth image's fresh pages. So the
cost is allocating and clearing memory per size, and weston's repaint
window has no part in it.

**The depth image outlives the swapchain** (`depth_ensure()`): kept while
the extent fits inside it, grown a 256-pixel step at a time when it does
not, since a framebuffer may be smaller than its attachments and the pass
clears depth over its render area alone. One grown out of goes with the
newest retired swapchain, the last entry to expire of those whose
framebuffers name it, or after a drain where none can take it. 6 ms a
size went to 0.01, and alone moved the Pi from 30 fps to 31.

**On Wayland the swapchain is larger than the window too.** A Wayland
surface leaves the extent to the client, so a swapchain may be any size,
and the surface's size is the viewport's destination: the window shows
the top-left `extent` of a larger image through the viewport's source
rectangle (`crop_apply()` in `wayland.c`), sent just before the present
whose commit carries the image. A size inside the images is then the
framebuffers and their command buffers, retired as a swapchain is, and no
new swapchain (`resize_in_place()`). The images are the window's size
rounded up a 256-pixel step (`app_buffer_room()`), never larger than the
output -- a window the output's size has images its own size, which a
compositor can put on a plane -- and made again when the window outgrows
them or falls under half of them. A swapchain said suboptimal is always
made again: weston changes its format feedback for a buffer it cannot
scan out, Mesa then says suboptimal until a new swapchain, and drawn into
in place the window rebuilt every frame and drew 30 fps at rest. The Pi
4 under weston, `pace_sweep.c`, frames presented and CPU:

| sizes/s | before | the depth image kept | and the swapchain |
|---|---|---|---|
| idle | 0, 0.3% | -- | 0, 0.3% |
| 15 | 44, 43% | -- | 48, 15% |
| 30 | 30, 73% | 32, 49% | 59, 21% |
| 60 | 30, 74% | 30, 50% | 60, 26% |
| 250 | 30, 77% | -- | 58, 27% |

The round passes on weston on the Pi, thinkpad and aspire (56, 46 and 65
checks). On schenker's HD 630 under weston, which keeps 60 either way,
it is the CPU that goes: 27.0% of a core from 30 sizes a second and
44.9% from 250 the commit before, 5.6 and 8.3% with it (`pace_sweep.c`,
2026-10-31, the two built side by side and run on one boot). It is what
the benchmarks' weston columns fell by between their sets, the Intel,
NVIDIA and NVK GPUs alike, and this desktop's GNOME under Vulkan less.

**Direct3D 12's buffers are made larger the same way**
(`d3d_window_images()`). `ResizeBuffers` is 18 ms a size on Intel's
driver; with the buffers larger than the window a size inside them is
drawn as it is, and `DXGI_SCALING_NONE` shows them from the window's
corner, one to one, and clips the rest. Not through `SetSourceSize`,
which was the first way tried: on a window's swapchain it stretches the
part it names over the whole buffer, and the testbed came out magnified
by 1792/1600 -- the buffer's width over the window's -- and cut off at
the right and the bottom. schenker's HD 630 and GTX 1050 Ti went from 45
and 53 fps from 30 sizes a second to 60 and 60, at 3 to 10% of a core.

**At rest the images are the window's size.** Larger ones are a drag's,
not a window's: Windows flips onto a plane only a buffer the window's
size, and composes the rest, a refresh more on every frame (schenker,
36.8 ms from latch to screen against 20.2; *Benchmarking*). So once a size
has stood `BUFFER_SETTLE_S`, half a second -- longer than the gaps between a
drag's sizes, a frame or two -- the loop rebuilds once
(`app_buffer_at_rest()`, `App::buffer_settled`), and the room and its test
answer the window's own size; the next size of a drag makes larger ones
again. A window's first images are made at rest, so a window never
resized has its own size from the start. One `ResizeBuffers` at the end
of a drag, 18 ms on Intel's driver, while nothing moves. On Wayland it
changes nothing measured (2026-10-30, the presentation feedback's
zero-copy flag counted over 720 frames, the bench's window held at
rounded images against settled ones): weston scans the larger image out
through the plane's crop as it does one the window's size, zero copy
either way on schenker's HD 630 and GTX 1050 Ti (11.9 and 13.2-13.4 ms
from latch to screen both ways), and GNOME composes a window whatever its
images (none zero copy, 34.7 ms both ways) and scans out a fullscreen one,
which has the output's size anyway (710 of 720, 7.9 ms). It is kept there
for a compositor that does what Windows does, at a swapchain a drag.

**Where an X11 device can present one to one, Vulkan keeps its
swapchain too.** The surface names the window's extent, so an image of
another size is out of date unless the present mode offers
`VK_KHR_swapchain_maintenance1` (or the EXT name) with one-to-one
scaling and minimum gravity on both axes, and the image lies inside
that mode's scaled extent. The create chains
`VkSwapchainPresentScalingCreateInfoKHR`, and `resize_in_place()` is
the one Wayland uses: `app_buffer_room()` while the size changes, the
window's own size at rest. Queried for the mode about to be used; a
mode without the bits leaves the capability for one that has them. A
device or a surface without them -- Intel's, in *Measured on Windows
itself* -- recreates the swapchain at each size. Win32 is not this path:
its bridge enables no surface maintenance extension, so Vulkan's own
swapchain is made again at each size (*Windows: no Direct3D 11 bridge*).
A swapchain made so that comes back out of date or suboptimal is the
driver's refusal, said once, and sizes recreate it from then on
(`FNL_FAULT=swapchain-scale-refused`). What a drag then costs is
unmeasured.

### Device and surface loss

`VK_ERROR_DEVICE_LOST` and `VK_ERROR_SURFACE_LOST_KHR` are both recoverable
rather than fatal. What survives either is the `VkInstance` and the native
window — and those are what tie the client to its window, so the window stays
mapped and the compositor sees a gap in the frames rather than a client going
away.

The two share one rebuild, differing only in whether the `VkSurfaceKHR` is
replaced first (after the swapchain that was using it, never before). A lost
surface takes the device with it, which is more than it strictly needs: the
swapchain format is resolved *from* the surface, and the render pass and the
pipelines are built on that format. Rebuilding the lot is the only version of
this that cannot be subtly wrong, for an event that happens approximately never.

Recovery probes the surface with a capability query before walking into the
rebuild: neither `pick_device()` nor `query_surface_info()` can report a lost
surface — they would read it as "no device can present" and "no formats" — so
the one call that can report it goes first. Not on a move, which lost nothing
and whose new surface the old device may not be asked about, nor where the
window has no surface (*Moving to another GPU*).

The frame path records the loss and unwinds to the top of the loop, where
nothing is half-recorded and no swapchain is half-retired. Recovery tears down
everything below the instance and builds it again through the *same* pair of
functions startup uses, so the two cannot come to disagree about what the set
contains. The physical device is re-picked rather than reused: a loss can mean
the GPU itself is gone.

Two details. Destroying objects is the one thing that stays legal on a lost
device, which is what makes the teardown safe — the idle waits on the way out
report the loss rather than blocking, and their results are ignored. And the
pipeline cache is *not* read back from a dead device: the read fails, and
writing the truncated result would poison the file for the next run.

**A rebuild that gives up half way has to say so.** The loop's only question is
`RENDERER(a)->lost(a)`, asked again the moment `recover_from_loss()` returns. On
a device loss that is free, since `device_lost` stays true until the last line.
On a surface loss it has to be arranged: once the surface is replaced its flag
comes down, and the device's goes up for the rest of the rebuild, so that both
clear together when it finishes. With neither raised, a
`create_device_objects()` that fails for a reason of its own reads to the loop
as "rebuilt" — `on_gpu_created` delivered against a device that has just been
nulled, and the next frame walking into `vkWaitForFences` on a null fence.

`App::cb_gpu_created` pairs the two callbacks: `on_gpu_lost` arrives once for
the loss, not once per rebuild attempt, and `on_gpu_created` only when there is
a device to hand back. Without it a driver stuck in a reset for a second calls
`on_gpu_lost` five times over, on a caller that has already destroyed its
pipelines. `wait_idle()` exists in the renderer seam for the same contract:
joining the render thread ends the CPU side and says nothing about the queue, so
a caller destroying pipelines in `on_gpu_lost` would be destroying objects a
command buffer may still be executing.

### Moving to another GPU

A window can be moved onto another GPU while it stays open
(`fnl_request_gpu()`, and the titlebar's GPU box). **The move is the loss
path, raised on purpose.** Everything a loss rebuilds is everything a new
GPU needs, every renderer already re-picks its device at that rebuild, and
the caller's half is already bracketed by `on_gpu_lost` and
`on_gpu_created` -- so a move is a wish and one flag: the render loop spends
the wish at the top of a turn (`gpu_switch_owed()`) once the veil lets it
(`app_veil_gate()`, *The veil, and what the screen shows across a move*), sets
`gpu_index` to the GPU's place in its renderer's own list
(`GpuEntry::local` + 1), raises `surface_lost`, and the next question the
loop asks is `lost()`. A path of its own would be a second rebuild to keep
in step with the first.

The surface goes with the device, because a driver leaves state of its own
on the window through it. Measured on Wayland: Mesa's WSI binds the
`wl_surface` to explicit sync the first time RADV sets the surface up, and
lavapipe's swapchain on the same `VkSurfaceKHR` then commits a `wl_shm`
buffer there -- `wp_linux_drm_syncobj_surface_v1` error 2,
`unsupported_buffer`, and the window gone. With the surface made again the
move runs both ways; on X11 it ran both ways either way.

**On Win32 a move presents into a window of its own.** A driver can claim
the window itself, not only the surface: aspire's Intel Vulkan driver
(31.0.101.2111, HD 530) sets a pixel format on the HWND -- 0 before it drew,
7 after, read with `GetPixelFormat()` -- and a window takes one pixel format
for its life, so NVIDIA's `vkCreateSwapchainKHR` on that window is
`VK_ERROR_NATIVE_WINDOW_IN_USE_KHR` however long it waits and whatever is
made again: ten tries a tenth of a second apart, and a new `VkInstance`,
each refused the same. NVIDIA to Intel ran, and schenker's HD 630 sets no
format that stands in NVIDIA's way; Direct3D 12 made the same move on the
same machine. So from the first move the frames go into a child window
filling the client area, made again at every move by the window's thread
(`present_window_renew` in the backend seam, which the renderer's recovery
calls between the surfaces): a fresh HWND has no driver's format on it. The
child passes every hit test to the window (`HTTRANSPARENT`), so input, the
cursor and the zones are the window's as before, and follows its client
area in `on_size()`, before the size is published. Not from the start:
everything measured on Windows was measured on the window itself, and a
window nobody moves keeps presenting there. The sizes after a move are the
child's. Driven on the first GPU moved to, fullscreen and back, maximize and
restore, and the border carried out with the frame looked at, on both laptops'
Windows, Direct3D 12 and Vulkan on each GPU, all held; `stress.c` has no such
check.

**On Wayland a move presents into a subsurface of its own.** A window
server can claim a surface's frames as well. Measured on GNOME Shell 50.1:
a window moved from RADV -- or from radeonsi, with no explicit sync on the
surface -- to lavapipe keeps showing the last hardware frame for the rest of
its life. Every lavapipe frame is reported presented and its buffers
released; none reaches the screen, and the way back to RADV is not shown
either. lavapipe on a fresh window draws, and so does the same move with
Mesa's commit timing off (`MESA_VK_WSI_DEBUG=nowlts`): it is the timed
commits of a `wl_shm` swapchain on a surface that had hardware frames. The
harness did not see it, since its round reads the echo and not the screen.
So from the first move the frames go into a desynchronized subsurface, made
again at every move (`wl_present_window_renew()`), as Win32's go into a child
window. The window's own surface keeps the role, the input, the outputs it
is on, the pointer lock and the fractional scale: its buffer is one
transparent `wl_shm` pixel its viewport stretches over the whole surface,
and the subsurface has an empty input region and a viewport of its own,
following the window's. What rides on the window's commit -- the ack, the
geometry, the viewport -- is committed after the present (`wl_flush()`): the
subsurface's frame is shown by its own commit, so the ack follows the frame
that answers it. The frame callback is the subsurface's, which the driver
commits. Without a viewporter the pixel cannot cover the window, and without
it, a subcompositor or `wl_shm` the frames stay where they were, said once.
Measured: Vulkan on RADV to lavapipe and back, each shown at once.

Driven (2026-10-22): `x11-vulkan` and `wayland-vulkan` between this
desktop's RX 590 and lavapipe, and `win64-d3d12-native` on both laptops,
each GPU in turn, through all three of its list -- the NVIDIA GPU, the
Intel one and WARP -- and back: 87, 66, 78 and 77 checks, none failed.
`x11-vulkan-bare` on both laptops' live keys, from the NVIDIA GPU through
the Intel one and lavapipe and back: 76 checks each, none failed; and
`wayland-vulkan-bare` there on weston, the same moves, 55 checks each,
none failed -- lavapipe's `wl_shm` frames after a hardware GPU's included,
on a surface made again.

**And the two surfaces present differently on weston, measured.** On
schenker's weston (the HD 630 driving the panel, the 1050 Ti drawing,
NVIDIA's 580.196.07, Vulkan, 60 Hz), a window opened on the 1050 Ti
presents into its own surface and one moved there presents into the
subsurface, and the benchmark's figures differ with it -- which is why a
run that measured the GPU ranking first (the ranking moves the window
through every GPU) read clean and one that opened on a kept ranking did
not, harness or not. Five seconds each, `fnl_frame_shown()`'s stamps:

| the 1050 Ti on weston | rate | missed refreshes | shown interval p99 | frame on screen p50 |
|---|---|---|---|---|
| opened there, its own surface | 59.2-59.6 fps | 3 | 33.31 ms | 13.6 ms |
| moved there, the subsurface | 60.0 fps | 0 | 16.67 ms | 21.2 ms |

The callbacks' intervals follow: p99 about 22 ms against 16.9. Neither is
simply better -- the window's own surface misses about one refresh in a
hundred, and the subsurface misses none and shows each frame some 7.5 ms
later. The Intel GPU, which drives the panel, is clean on its own surface
(p99 16.9 ms, 300 frames), so it is the frames that cross from one GPU to
the other; turning off the frame-stats counting and restarting weston
changed nothing.

**The own surface's misses are the client's commits, not weston's
repaint** (2026-10-30, weston's `timeline` and `drm-backend` debug
scopes beside a 10 s measure, 6 refreshes in about 600 with no new
frame). weston puts the window's buffer straight on an overlay plane of
the Intel display in every one of its 957 repaints -- only the background
goes through its renderer -- and its repaint, begun to posted, is about
a millisecond; it leaves its repaint loop 6.7 ms after a vblank when
nothing is committed, and a commit up to about 15 ms after the vblank
still reaches the next one. Each miss is a period with no commit at all:
the frame's pace (the late-latch hold and the wait for the frame
callback, 13.5 ms median) ran to 16 ms, and NVIDIA's
`vkQueuePresentKHR`, which is the PRIME copy, took up to 5 ms against
its 2.8 median, so the commit landed after the vblank it was for (21.5
ms after the one before, in the first).

**And the subsurface's later frames are the client's too.** weston puts
the subsurface's buffer on the same overlay plane and takes its commits
at the same 6.7 ms after the vblank -- steadier, p95 6.77 ms against the
own surface's 10.67 -- so what it adds is in the frame before the
commit: NVIDIA's swapchain on the subsurface makes the acquire wait for
an image (1.75 ms median, against 0.01 on the own surface), the late
latch counts that wait as the frame's cost and learns a shorter hold
(7.9 ms against 9.7), and the state is latched earlier by both: 18.5 ms
from latch to screen against 14.8 in the same session. Why NVIDIA's
driver holds the subsurface's images longer is its own.

**So the window keeps opening on its own surface.** The own surface misses a
refresh in one or two hundred where the GPU drawing does not drive the
panel, and is clean where it does; the subsurface misses none and costs 4 to
11 ms on every frame. Presenting into a subsurface from the start would pay
that on every frame of every window to save a rare miss that only a GPU
across PRIME shows, and the library does not yet know which GPU drives the
panel. GNOME is the one compositor of the two not measured so.

**The list is the pick's, and the index is its order.** Each renderer's
pick already walks every device it could draw on and logs a line per device
(*The startup inventory*); the same walk fills `App::gpu_list`
(`app_gpu_list_publish()`), so the list a caller reads, the `GPU n:` lines
and the numbering `gpu_index` and `FNL_GPU` count by cannot disagree. Each
entry carries its place in its renderer's part (`GpuEntry::local`), which is
what makes the move one assignment.
Vulkan lists the devices that can present to the surface, lavapipe
included where its ICD is installed; Direct3D 12 the adapters that make a
feature level 11_0 device, WARP among them; Metal every `MTLDevice`. The
kind comes from the API: Vulkan's device type, Metal's unified memory and
`removable`, and for Direct3D 12 software or not -- DXGI says nothing of
integrated and discrete short of a device per adapter at every rebuild, and
a guess from the memory it reports is wrong on APUs.

**On KMS the list is every GPU with a graphics queue, and each reaches the
output one of three ways.** The surface there is the panel's display, which
one device holds, so a list of the devices that can present to it would be
that device alone. Instead the bridge answers for each device
(`VkBridge::can_draw`), and `pick_device()` lists and numbers those, the
KMS surface reading an index by the same count (`wanted_device()`). A move
lets the held display go (`let_display_go()`) and decides the way afresh:

* the new device takes the display, where it will and the window is not HDR;
* else the copy path on a headless surface, where the device presents to
  one -- Intel's, NVK, and lavapipe but where its headless swapchain is
  more images than two (below, *The copy path stays on the headless
  surface*);
* else the copy path with **no surface at all** (`RendererState::
  surfaceless`): the window is two images of the renderer's own, taken in
  turn where a swapchain's would be acquired, with no semaphores, no
  present and the window pass ending in the copy's layout, the readback
  being the present. NVIDIA's own driver (580) needs this: beside an Intel
  panel it names no display (`vkGetDrmDisplayEXT`, `VK_ERROR_UNKNOWN`) and
  has no `VK_EXT_headless_surface`.

**The copy's own cost is the CPU copy.** What `present_copied()` hands the
backend is the readback: BGRA8 for an SDR 8-bit frame, which is the four
bytes of the scanout's XRGB8888 in the same order -- the alpha's place is
the X the display ignores. It was converted per pixel, a gather of three
bytes and a shift apiece, 2.1 million of them a frame at 1920x1080; a row is
now a `memcpy`, a whole frame one call where the pitches agree. Measured on
schenker's eDP with the GTX 1050 Ti drawing and copying onto it (the driver
below leaves it no display): the present 9.4 to 13.9 ms to 6.9, and the
process 34% of a core to 17. The 10-bit HDR orders and an RGBA8 readback are
still converted, which is a channel swap and a different word.

The headless surface stays ahead of no surface because it is the swapchain
every other backend has, the one the rest of the renderer was measured on;
the surfaceless window is for the driver that leaves no other way, and for an
HDR window, whose 10-bit PQ images no headless surface lists (`copy_surface()`).
The backend's half (`present_window_renew`) has the copy path's next frame set
its mode again, since the display path set the CRTC its own way in
between; the pointer's plane needed nothing, measured whole after a move
each way with nothing done for it. Measured on aspire and schenker: the
Intel GPU on the display, the NVIDIA GPU with no surface, lavapipe on a
headless one, and back. And with no surface for every GPU, forced
(`FNL_FAULT=kms-no-display,kms-no-headless`, the gc tree), on both
laptops booted with nouveau: Intel's, NVK's and llvmpipe each draw into
images of their own, the pointer drawn after every move. And the copy path
on either side of the display (`FNL_GPU=nvidia`, NVIDIA's own driver):
NVIDIA's images of its own, Intel's on the display, llvmpipe's headless
surface, NVIDIA's again, on both laptops, the mode set afresh by each copy
path after the display's and the pointer drawn after every move.

**A GPU that will not build is gone back from, once.** The loop keeps the
choice the old GPU was made by; when the rebuild on the new one leaves the
loss flag up, it puts that choice back and lets the next turn rebuild on
the old GPU, with one line saying why. A second failure is an ordinary loss
from there on. The move is said once, as `moving to GPU n: <name>`, and the
rebuild it raises is neither logged as a loss nor slept on: nothing has
been reset that a pause would wait out.

**`FNL_EVENT_GPU` is diffed, not posted.** `events_post_state()` compares
the GPU in use with the one last reported, as every other notification is
compared (*The event queue*) -- by name, renderer and place in the list,
since a list ordered again makes a caller's index stale, and not by a count
of changes, which a move that went back counts twice; and not while the veil
is up. A rebuild that lands on the same GPU, after a
loss or a failed move, posts nothing.

**The round moves it where there is a choice** (`section_gpus()` in
`tools/drive/round.c`): the list and the GPU in use off the MCP port's `state`,
then the box's row for the first other GPU (no software rasteriser under tsan),
and back by the port's `window`, by name or, where the two entries name one
device, by index; each move is waited for in the GPU `state` names (the
renderer, for such a pair), and the window must still draw after. It moves to
one other GPU, not to each, and looks at neither the `EV gpu` nor the `moving to
GPU n` line.

### Moving to another renderer

**The list spans every renderer the caller has a scene for.** Each entry
carries the renderer that listed it, so the one list holds Vulkan's GPUs
alone on Linux, Direct3D 12's and Vulkan's on Windows, Metal's and
MoltenVK's on a Mac, and a move to one of another renderer's is a move to
that renderer. `FnlInitDesc::renderers` says which renderers those are,
where `FnlInitDesc::renderer` names none: a caller that names one has
that scene alone, and its list is that renderer's whatever the mask says
(`renderer_scenes()`, read in `renderer_candidates()`'s order). And
`FNL_RENDERER` names only the one the window starts with: the list
still spans the rest, which is what lets every round of the harness, each
of which names its renderer, move across.

**The host's renderer is the one its windows draw on, and a move keeps it
so.** A successful move publishes the renderer moved to as the host's
(`Host::renderer`, atomic: the move is the render thread's), so a window
created after the move is built on that one and not on the one the host
left; `gpu_switch_owed()` refuses a move while a second window is open,
so no two windows of a host can be drawing different APIs.

**The window's renderer first, then the others in the order tried, for the
window's life** -- unless a ranking is kept, which orders the list by the
display's figures (*Ranked by measured frame rate*). `gpu_index` and `FNL_GPU`
count the starting renderer's own list, so they count this one; an index names
the same GPU across a move, so `FNL_EVENT_GPU`'s index and the titlebar's rows
mean what they meant. Each part is its renderer's: the drawing one's from its
own pick (`app_gpu_list_publish()`), the others' from a seam entry, `list_gpus`,
that lists without building -- the same entries in the same order as the pick,
so that an index into it is the `gpu_index` the pick will take, and with no
state of that renderer's, since `App::renderer_state` is the drawing one's.
Vulkan makes an instance of its own in a scratch state of its own, never
`App::renderer_state`, and asks each device whether a queue presents to the
window server with no surface (`VkBridge::presents`,
`vkGetPhysicalDevice*PresentationSupportKHR`; KMS's `can_draw`, a Mac's every
device); Direct3D 12 and Metal enumerate as their picks do. How the log names
and numbers them is *The startup inventory*'s.

**The others are listed after the first frame, on a thread of their own,
and timed.** Listing loads their drivers -- an instance of Vulkan's -- which the
window's first frame has no need
to wait for, and which on the render thread held the frame after it as
long; the line `<renderer> lists n GPUs here, in t ms` is the cost, said
where it is paid. The thread (`app_gpu_list_start()`) is joined with the
render thread, or before it by a swap, where moves to another kernel driver
are offered or a GPU came or went. Nothing it calls reads
`App::renderer_state`: Vulkan's instance is made in a state of its own,
which `make_instance()` and the bridges' `presents` are handed, and the list
is published only once that instance is gone, so no move to Vulkan can start
beside it. Measured: Vulkan's three on the laptops' Linux 36 to 54 ms; on
the laptops' Windows Vulkan's two 194 to 398 ms and Direct3D 12's three 14
to 456 ms; on the Mac Vulkan's one 30 ms and
Metal's 0. Deciding the renderer before `open()` instead would cost a
refused renderer's build before the window exists, about one listing
more for each one tried (2026-10-31, aspire's console, a probe of the
loader alone, each cold in a fresh process): a Vulkan
instance with the surface extensions, its devices enumerated and a
device made, 71 to 105 ms on NVIDIA's driver and 83 to 137 on nouveau,
where NVK wakes the GPU to enumerate it. The first cold instance after the
machine sat idle is a third over the rest. The list growing is an
`FNL_EVENT_GPU`, as a move is: the
event says to read the list again, and its length is compared beside the
GPU in use.

**A move to another renderer is a swap on the render thread.** The loop
raises it as any move (`gpu_switch_owed()`, `App::renderer_next`), the
caller is told `on_gpu_lost` while the old renderer still answers
`fnl_renderer()`, and then `renderer_swap()` tears the old one down as
`app_teardown()` would -- device objects, surface, instance -- renews the
backend's present window, as a move between two GPUs of one renderer
does, and builds the next with `renderer_build()`, the build `fnl_init()`
uses, on this thread, which then holds it. `on_gpu_created` follows, and
the caller asks `fnl_renderer()` which scene to build -- the testbed
already did, at every one. Where the next will not
build, the one before is built again in the same turn, on the GPU it had,
with one line (`renderer-move-refused` forces it); where that will not
either, `App::renderer_owed` holds it, nothing below the loop's top is
asked of a renderer that is not there, and the build is tried each turn.

**Driven (2026-10-23), every move across and back in each list.** This
desktop: X11 and Wayland, each started on Vulkan, release
and under ASan, TSan and the `gc` tree (98, 73, 99 and 74 checks, none
failed). Both laptops' Linux: X11, weston and KMS (87, 65 and
62 checks), KMS and weston under ASan and TSan. Both laptops' Windows,
each GPU, from Direct3D 12 and from Vulkan: five GPUs listed, 91 and 92
checks. The guests, WARP and lavapipe. The Mac: Metal to Vulkan on
MoltenVK and back, on one GPU, 77 checks. Not NVIDIA's own driver under
TSan, which cannot run on it (*Checking it*). The way back, forced
(`renderer-move-refused@1`, the gc tree, X11 here): the window drawn on
with the renderer it had, on the GPU it had, to the end of the round.

**Under the checkers a swap unloads drivers.** The loader unloads an ICD
with the last instance, and a swap destroys it. Lavapipe then leaves two
56-byte blocks its globals held, which LSan reports from an unknown
module, and its fence teardown races its own rasteriser threads
(`lp_fence_destroy()`, by its debug info) -- what the bare machines
already met when a round ended there. The asan and tsan rounds keep it loaded
(`LD_PRELOAD`, `bare_checker_env()` in `env.c`), a bare machine's and this
desktop's by the same script, and the tsan round reads `tsan-lavapipe.supp`
beside `tsan.supp`, the two joined as one file (`bare_tsan_supp()`). GCC's
symbolizer does not read
Ubuntu's `.dwz`-split debug info, so a key on the function is not to be
had here.

**What other threads read of the renderer is published.** `App::renderer`
is set before the render thread starts, and a swap writes it while that
thread runs. A reader on another thread -- `fnl_renderer()`,
`fnl_max_samples()`, `fnl_present_mode()` and the other `[any]` getters,
`fnl_set_antialias()`, the titlebar's controls from a press, the listing
thread -- takes `App::renderer_pub` instead (`renderer_any()`), which names
a table that is static. Nothing such a reader then calls reaches the
renderer's state: the sample count, the
present mode and the GPU's name are App's, which each renderer writes.

### Another kernel driver, with the window open

An NVIDIA GPU on Linux has two kernel drivers, nouveau (under Mesa's NVK)
and NVIDIA's own module, and the kernel moves it from one to the other
with no reboot: the one module unloaded, the other loaded by name.
Measured on schenker (GTX 1050 Ti, Arch's 7.2.11, NVIDIA 580.196.07, the
live stick's NVIDIA entry): nvidia to nouveau in 0.85 to 0.9 s and back in
1.9 s, four times each way, nothing in the kernel's log; from a GPU
nouveau had runtime-suspended as well; no reset between, which a GPU
before Turing has no GSP firmware to want. The other driver's packages
blacklist it, and the boot entry puts it on `modprobe.blacklist`; neither
stops a module loaded by name, only one loaded by alias.
`nvidia_drm.modeset=1` and `fbdev=1`, from the kernel's command line, are
in force again at each load, and the console stays on Intel's
framebuffer. A process holding a device node of the GPU stops the move
cleanly: modprobe says "in use" and nothing is taken.

**Each driver lets the GPU go its own way.** NVIDIA's module stays loaded
and the GPU is unbound from it through sysfs, and bound again the same way
(`driver_override`, then `bind`); nouveau is loaded and unloaded, by
`rmmod`, which unloads nouveau alone -- `modprobe -r` also unloads what
it alone used (`drm_gpuvm`, `drm_exec`, `gpu-sched`, `mxm-wmi`), which the
next move onto it loads again. Loading
NVIDIA's module was 1.7 s of the 1.9 s a move onto it took -- 90 MB,
compressed -- and bound again it takes 0.4 s: the move to nouveau is 0.52
s on schenker (1.16 on aspire, whose nouveau loads slower) and the move
back 0.55 s, where they were 0.85 and 1.9. Measured with something
holding the GPU open, a live Vulkan device on it:

* NVIDIA's unbind waits. "Attempting to remove device with non-zero usage
  count", and the write sleeps until the holder closes, the holder's
  device working as before meanwhile, then completes, and the GPU binds
  again and draws. A race lost is a stall, not damage.
* **nouveau's unbind panics the kernel** (7.2.11, a page fault in
  `nve0_bo_move_copy` under `nouveau_ttm_fini`, evicting the open
  device's buffers; schenker's `efi_pstore`). Its `modprobe -r` refuses
  instead, atomically, while anything holds the module.

So nouveau is never unbound, and the holders are looked for before
NVIDIA's unbind. That also settles the question of a move without root:
sysfs's `bind`, `unbind` and `driver_override` check nothing but the
file's mode, and handed to a group they would move the GPU unprivileged
(measured, 129 ms), but they would hand that group nouveau's unbind, a
kernel panic a check before it cannot rule out; and unloading a module
wants root. The helper stays root, behind a socket (below).

**Not a kernel module.** One of our own could not do the nouveau half
better: unloading is the `delete_module` system call and nothing a module
may call (it is not exported, nor is `kallsyms_lookup_name`, on 7.0), so a
module would unbind nouveau -- the panic -- or start `modprobe` as a root
process, which is the helper again. The one atomic gate there is, "no
holder and no new one", is that call's: it counts every open node, every
descriptor in flight between processes and every buffer another driver
imported (a dma-buf holds its exporter's module), where a scan of
`/proc/*/fd` sees only the first. What a module would add is the
privilege, which a root service gives as well, without a build for each
kernel, a signature for Secure Boot, or a crash in the kernel for a bug in
it. A patch to nouveau, refusing an unbind while a client is open, is the
change that would let nouveau stay loaded as NVIDIA's module does, and is
not ours to carry.

**One GPU, and the move never cut short.** A module unloaded is unloaded
from every GPU it drives, and which of two NVIDIA GPUs a name picks after
the move is the driver's order; so the move is offered only where the machine
has one NVIDIA GPU, and two are said and left alone. A helper killed between the
unload and the load would leave the GPU with no driver and skip its own
way back, so the library waits for a move to its end -- every wait in the
helper is bounded but the kernel's unload and NVIDIA's unbind -- and says
once that it is slow. Nor may a Ctrl-C at the terminal kill it, which
reaches the program's process group: the helper runs in a group of its own
and, from its lock on, ignores hangup, interrupt, terminate and a closed
pipe, in what it runs as well -- measured, SIGINT to the program's group as
it asked for a move, the program gone and the GPU on nouveau with its
nodes. SIGKILL is left, and a process the program started dies with the
program's session however it is grouped; so the library asks a service
instead, which is no process of the program's: systemd's socket
`/run/fenestal-gpu-driver.sock`, which the group `fenestal-gpu` may
connect to, a service a connection (`Accept=yes`) running the helper's
`serve`, which reads one request as a line, checks its words before
anything runs as root on them, and writes `status: <n>` after the
helper's lines. A move there outlives the program, and the service killed
halfway has an `OnFailure` unit, the helper's `rescue`, that binds a
driver to an NVIDIA GPU left on none: NVIDIA's module first where it is
loaded, 0.4 s, and nouveau first where it is not, the other where that one
will not bind. A move whose new driver
will not bind and whose old one will not bind again -- or that started
from none -- does the same before it fails, since that service ends well
and its `OnFailure` never runs; where that second try binds the driver
asked for, with its nodes, the move is made and says so.
Where there is no socket, or the account is not in its group yet,
the library goes through `sudo -n` -- as root, runs the helper itself -- and
says so. Either way the helper is given no environment but a fixed `PATH`, and
sets the same itself as root: its `execvp()` of the module tools would otherwise
search the caller's, which sudo keeps where its rules set no `secure_path`, and
a rule for the helper alone would be one for anything. It starts with its
signals at their defaults and none blocked, since `posix_spawn()` passes on an
ignored `SIGCHLD`, which would have every tool it waits for read as failed. A
process privileged by its file names `/usr/bin/sudo` by its path, and reads the
helper's and the socket's names by `secure_getenv()`. A move cut short anyway,
the GPU left on no driver, is put back like one that missed. Whether a move
landed is read off the list made again after it, not off the helper's status,
which a caller that reaps its own children takes. NVIDIA's persistence daemon
holds the GPU open by design: the helper stops it before it looks for holders,
and starts it again where the GPU is on NVIDIA's module at the end: a move
refused, or one onto it where the daemon is enabled.

`fenestal-gpu-driver` (`tools/gpu_driver.c`, built in every Linux tree) is
the move, as root: only an NVIDIA display device
bound to one of the two or to nothing, named by an address the helper
itself lists -- the sudoers rule passes any words, and a directory of the
account's own with a `vendor` and a `class` would have had root write
through its symlinks (measured on aspire, a file truncated) -- callers
taking turns on a lock in `/run` that only root may open, where one in a
world-readable file is a lock any account may hold; the
holders looked for first and named (`held: <pid> <name>`, status 2) -- on
nouveau its DRM nodes alone, since a program with NVIDIA's userspace
loaded holds `/dev/nvidiactl` and nothing of the GPU -- and named again
every three seconds while NVIDIA's unbind waits for one that came after
the look, which the library logs as each line arrives; the GPU let go and
taken, and its nodes made by udev and given their group before it
returns, waited for by name rather than by `udevadm settle`, which waits
for every event the machine has queued. It says how long each step took
(`let go`, `bound`, `nodes`). After a move onto NVIDIA's module it loads
nouveau beside it, the GPU kept off it by `driver_override`, so that the
next move onto nouveau binds and does not load; after answering, never in
the move's way. The harness copies it over root ssh from the tree the
machine's processor takes and runs it there for the one move
(`round --driver <machine> <driver>`, and `bare-run --driver`); `round --setup`
installs it as `/usr/local/sbin/fenestal-gpu-driver` with the socket's
three units, the group, and a sudoers rule for the account. The list the
library offers moves from is sysfs's, which anyone may read, and runs
nothing (`src/backend/kms/kms_driver.c`).

**The KMS backend's alone.** A move needs the GPU held by nothing, and a
window server can hold it where no client can let go: Xorg keeps
NVIDIA's open through its X driver for as long as it runs, and wlroots opens
every card. On KMS the program is the machine's only
display client -- the panel's card (Intel's) is its own, and the NVIDIA
card it closes at open when it has no output to give -- so the renderer is
all that holds the GPU. Where the NVIDIA card *is* the display's -- the
machine's one GPU, or `FNL_KMS_OUTPUT` naming an output wired to it -- the
backend holds it for the window's life, and lists no move at all, said
once at start, rather than offer one the helper refuses each time. Under a
window server the move is refused with a line, and the other driver's boot
entry is the way there, as it is for a round on Xorg or weston.

**The window stays; the renderer is built again.** What holds the GPU inside
the process is the renderer's, and a Vulkan instance destroyed lets it go,
every descriptor of both drivers (measured with a probe that reads
`/proc/self/fd` around `vkCreateInstance` and `vkDestroyInstance`). So the
move is a renderer swap (`renderer_swap()`) onto the renderer the list's
entry names, the driver changed between the teardown and the build, where
nothing of the renderer exists; the window, its surface's window and the
caller's state are kept, the window is drawn on another GPU while the move
runs where it can be (*Drawn across the move*, below) and the frames pause
for it where it cannot, and the caller's half is bracketed by `on_gpu_lost`
and `on_gpu_created` as any move is. The listing thread's instance is joined
first. A refusal -- the GPU held -- is the swap's own way back, onto the GPU
and renderer before. A move that lands elsewhere -- the build's pick matched
no GPU of the moved one's name and took another, or the build failed -- is
no move: the renderer is torn down, the GPU put back on the driver it left
(`app_gpu_driver_undo()`), and the window built again where it was: on the
renderer it was on before the move, by the choice that put it there
(`App::gpu_cross_from`, `gpu_back_*`), which is not the one it was drawn
across on -- a choice is an index into one renderer's list.

What is checked instead of trusted: before a move, with the renderer torn
down and the listing joined, the process must hold no `/dev/nvidia*` and
nothing of the GPU's (`gpu_driver_leftover()`, `gpu_driver_held()` with
`every_nvidia`). Where it does -- a library a caller loaded, say -- the move
is not made, said with the path, and no move is offered after it
(`app_gpu_drivers_pin()`); `FNL_FAULT=gpu-driver-leftover` forces it.
The descriptor says the driver is held and not by whom, so the line names
NVIDIA's libraries still mapped beside it, or that none is: a library
unloaded with its descriptor left open. And with the move entries gone
every entry behind them has a new number, so the list is said again.
NVML is such a holder: started, it opens `/dev/nvidiactl`, `nvidia0`,
`nvidia-uvm` and a capability node, and `nvmlShutdown()` closes them all
(schenker, 580.196); a caller that asks NVML anything shuts it down at
each `on_gpu_lost`, or the move is refused.

The move entries are named by Vulkan's GPU alone, and the list is listed
again once a move has landed, since a GPU's name and who can draw on it are
its driver's; never while a move runs, and not on the way back from one that
missed, where the list stands.

Within one renderer the pick publishes its list, and which of it is drawing, as
it makes the pick (`pick_device()`), so `fnl_gpu_current()` names the device
moved to as soon as it draws, and a request for the way back made the moment
the landing is seen is not refused. The x11 `asan` round on schenker, which
once failed there, passed three times of three with nothing waiting between the
landing and the ask (2026-12-02). Across renderers the list stands until the
window is on the GPU moved to: two entries can then name one device, the Mac's
Metal and Vulkan rows for its one GPU, and a client telling them apart by name
reads the old row as current for a moment after the swap.

**Asked for through the GPU list.** With FNL_GPU_DRIVER set the GPU that
can move is an entry more for each renderer the list spans, which is Vulkan
alone on Linux, `<GPU>, on <driver>`, which `fnl_request_gpu()`
and the titlebar's GPU box take like any other, and drawn after the move on
that GPU, by the name it keeps on either driver (NVK's "(NVK GP107)" cut).
With the GPU's own entries every driver is one entry of the list at once --
on schenker two for the GTX 1050 Ti, Vulkan on nvidia and on nouveau -- and
each of the GPU's rows in the GPU box names it alike, by that name and the
driver the row draws on ("NVIDIA GeForce GTX 1050 Ti on nouveau"). Each
keeps its number for the window's life, as every entry of the list does
across a move to another renderer: the driver the GPU was on when a move was
first offered has its row where the renderer lists the GPU, and the other
driver the move entry at the end, so while the GPU is away the GPU's row and
its move entry, the way back, trade places (`app_gpu_driver_entries()`). A
row is then mapped back by where the entry came from, not by counting the
parts, and the inventory lines number the GPU as the box does
(`gpu_number()`, app.c). Both laptops' renderers list the NVIDIA GPU first
on either driver; one that listed it elsewhere on the other would move its
row there with it. Eight entries (`GPU_LIST_MAX`) hold both laptops' lists,
three GPUs and the one move entry. A pick past the last entry a list holds is
carried in that last slot, so `fnl_gpu_current()` names the device drawing
where there are more than eight; the device it displaces is unlisted, which
is all a fixed list can say. The window is drawn across the move on Vulkan
(*Drawn across the move*). A landing that finds no GPU of the name withdraws
that driver's entry (`app_gpu_driver_unseen()`). A driver's name in
FNL_GPU_DRIVER binds it before the first frame; anything else (`switch`)
binds none, the GPU moved only to load NVIDIA's module and back
(`app_gpu_drivers_start()`) or by a ranking that opens on another driver.
Off by default, because the entries are moves a walk over the list would
make.

**Measured on schenker, KMS** (`tools/probe/drivermove.c`, which asks for
the entry itself, release tree): four moves, nvidia to nouveau and back
twice, the window drawn on the new driver each time and its titlebar in
the scanned-out frame after each -- 1.32 and 1.37 s to nouveau, 2.10 and
2.14 s back, each the helper's 0.85 and 1.9 s and the rest the renderer
built again; nothing in the kernel's log. On aspire (GTX 960M, the same
software, its stick's NVIDIA entry) the same, 1.70 to 1.81 s to nouveau
and 2.08 to 2.96 s back, the helper's part 1.5 and 1.9 s. Two things
stood in the way, and both cost every program, not only a move:

* *NVIDIA's userspace with its module unloaded.* Its Vulkan driver, and
  the implicit layer that loads it into every instance, try to load the
  module whenever they are loaded (`nvidia-modprobe`, refused while
  nouveau holds the GPU: "already bound to nouveau" in the kernel's log)
  and take about 2.5 s over it, with the load blocked or not. The first
  move took 30 s. With the module loaded and nothing bound to it they
  cost 30 ms an instance (two instances 352 ms on nouveau, 291 without
  NVIDIA's files), which keeping it loaded gives for nothing. Hiding the
  files instead -- copies of their directories mounted over them while
  nouveau is bound -- was tried and left: with the module kept loaded
  there is nothing to hide, and the mounts outlived a helper that died
  between making and taking them down.

  *Booted on nouveau, measured* (2026-10-25, both laptops on the keys'
  NVK entry, release). The module will not load at all while nouveau
  holds the GPU -- `modprobe nvidia` says "No such device", the kernel
  "No NVIDIA devices probed" -- so nothing keeps it loaded, and with
  NVIDIA's files in place each Vulkan instance tries
  again: nine tries of 0.85 s before the first frame, which came at 13.6
  s on aspire and 19.5 s on schenker, where the same start with the
  module loaded first drew at 3.6 s. With FNL_GPU_DRIVER on, from
  nouveau with the module not loaded, `app_gpu_drivers_start()` loads it
  by a move there and straight back, before any renderer (1.5 and 0.7 s
  on aspire): the first frame at 5.0 s, no try refused, and the first
  move onto NVIDIA's module 0.79 s where it was 2.28, a bind and not a
  load. The keys' NVK entry puts NVIDIA's Vulkan driver and layer
  aside at boot (`fenestal-nvidia-userspace`), and there the GPU
  moved to NVIDIA's module is listed by no Vulkan driver: that landing
  misses, is undone, and that renderer's move there is offered no more
  (`app_gpu_driver_unseen()`), since every later one would miss the same
  way. `round --driver` puts the files back as it moves the GPU,
  and nothing in the harness sets them aside again: the boot does.

  NVIDIA's module makes none of its nodes, and `nvidia-modprobe` takes
  one branch a call -- with `-u`, `-c 0` names a minor of UVM's -- so the
  helper makes `/dev/nvidia0` and `nvidiactl` (`-c 0 -c 255`), UVM's and
  modeset's a call each. On NVIDIA's entry its userspace has made them by
  then; booted on nouveau nothing had, and every move onto the module
  waited out `ready()` and went back.
* *The instance extensions asked once each.* Each asking opens every
  driver's library, and `make_instance()` asked for each optional
  extension apart -- about a dozen loads an instance. It asks once
  (`instance_exts()`), which took the move from 30 s to 10.

With both, and the drivers letting go each their own way, four moves in
a window each way (2026-10-23, release): schenker 1.14 to 1.35 s to
nouveau and 0.77 to 0.84 s back; aspire 1.58 and 0.73 s. The rest of a
move to nouveau is the renderer built on NVK. Forced in the gc tree on
schenker, `gpu-driver-missed` -- the build taken as landing elsewhere --
put the GPU back on NVIDIA's module in 0.57 s and the window on Intel's
GPU, drawing; `gpu-driver-refused` left the GPU where it was and the
window on Intel's.

The harness's rounds on another driver are KMS rounds
(`kms-vulkan-bare@schenker:nouveau`, a round per driver bare-hosts names
after the machine), every server stopped first. The harness then moves the GPU
to the driver the round is named for, as `round --driver` does by hand
(`bare_driver_move()`, from `bare_start()` in `env.c`; a move that fails is a
skipped round), puts the program on it with `FNL_GPU=nvidia` and offers the
move back with `FNL_GPU_DRIVER=switch` -- not under tsan, which skips a round
named for NVIDIA's own driver and moves no window there -- the sweep's words
and the machine's line in `bare-hosts` naming another over them; the round
checks the GPU's name says the driver (`--kernel-driver`). The GPU is left on
that driver after the round. The rounds measured here were made the same way
by hand: the GPU moved first, drawn on by `FNL_GPU`, `FNL_GPU_DRIVER=switch`
sent.
Run on schenker (2026-10-23, release): `:nouveau` 59 checks and `:nvidia` 62,
none failed, each rebinding first and drawing on that driver, the GPU box's walk
over every entry and back included, and, the move offered, the
box's last row taken by the round's hands, there and back
(the kernel's time, drawn across or the pause said, a move and not a loss, the
size kept; on schenker 0.51 s onto NVIDIA's module and 0.12 back, on aspire 0.42
and 0.74, every one drawn across); run again with each driver letting go its own
way, the same checks passed and the rebinds took 0.53 and 0.58 s, where they
took 0.82 and 1.89. Run once more after the review of the move (2026-10-23,
release, both laptops rebooted first), on aspire as well: the same counts on
each, none failed, the rebind onto nouveau 0.13 s on schenker and 0.73 on
aspire, onto NVIDIA's module 0.48 and 0.45; and four moves each way after them,
0.79 to 0.84 s a move on schenker and 0.96 to 1.41 on aspire, every one drawn
across.

### Drawn across the move

A move to another kernel driver with nothing drawn meanwhile freezes the
window for 0.8 to 1.35 s on schenker, the helper's half and then the
renderer built on the GPU moved.
The panel is never the GPU's that moves -- the KMS backend holds the card
it scans out on, and lists no move where that is an NVIDIA GPU's -- so the
window can go on drawing on another GPU while the move runs, Intel's on
the laptops: `renderer_swap()` builds Vulkan there first, whatever renderer the
move lands on, starts the move on a thread of its own (`mover`), and draws;
the render loop looks for its end each turn (`app_gpu_driver_poll()`) and
owes the swap onto the GPU moved, by its name, the move already made. The
caller sees two moves, each bracketed by `on_gpu_lost` and
`on_gpu_created`, and a request for another GPU in between waits for the
second. The window is closed only once a move under way has ended.

What draws across must hold nothing of the GPU, and an ordinary Vulkan
instance holds it: the loader loads every driver installed, and NVK and
NVIDIA's open the GPU at the instance (the probe around
`vkCreateInstance`, above). So an instance made across a move is made of
Mesa's drivers for Intel's and AMD's GPUs and its CPU rasteriser alone,
each of which opens no GPU of another vendor's -- never NVK, which opens
the GPU moved -- opened by the library and handed to the loader in its
exclusive mode, `VK_LUNARG_direct_driver_loading`, their instance extensions
asked of each driver directly, since the loader's own asking loads every driver
too. Every instance made until the move ends is one of these
(`App::gpu_cross`), a rebuild after a loss included; and their GPUs are
neither listed nor published, so the titlebar's list stays as it was.
The loader also loads the implicit layers, NVIDIA's among them, which
nothing per instance turns off; so the renderer built across is then
asked what it holds (`FnlBackendVtbl::gpu_driver_held`: a descriptor on
the GPU's own nodes, and on NVIDIA's module any `/dev/nvidia*`), and one
that holds anything is torn down, the move made as before with the frames
paused, and every later move with them. So is a loader without the
extension, a machine with none of those drivers, or a thread that will
not start: the pause is the fallback, said once, and nothing worse.
`FNL_FAULT=gpu-driver-uncrossed` forces it.

**Measured on schenker, KMS** (2026-10-23, release, `drivermove`, which
counts the frames drawn while a move is under way, and the moves asked of
the socket): the loader takes Mesa's drivers handed to it, and NVIDIA's
layer in that instance holds nothing of the GPU, so both moves were drawn
across. To nouveau, 0.84 s from the request to a frame on NVK, 13 frames
drawn meanwhile on Intel's GPU and 0.57 s the longest without one; back,
0.78 s, 34 frames and 0.15 s. The helper took 118 and 487 ms of those,
behind the frames, so what pauses is the renderer built on the GPU moved,
NVK's the slower; the swap onto Intel's is within the 0.15 s. With
nouveau not loaded ahead its bind took 495 ms, and loaded ahead 73. On
aspire (GTX 960M), two runs of a move each way: to nouveau 1.86 and
1.87 s, 78 and 50 frames, 0.30 and 0.78 s the longest without one; back
0.96 and 0.99 s, 33 frames each, 0.30 and 0.31 s. nouveau's bind there is
slow loaded ahead too, 1152 ms not and 715 ms loaded -- the GPU's own
start in nouveau, which logs the PRIVRING read faults it logs at every
bind on that GPU -- and all of it is behind the frames.

Those faults, `bus: MMIO read of 00000000 FAULT at 619444 [ PRIVRING ]`
three at a time at every resume of the GPU under nouveau and one at
`6013d4` at every bind, 76 in an hour of rounds, are the graphics
engine's init running a VBIOS script that reads a display register of a
GPU with no display (`gm107_gr_init_bios_2`; freedesktop bug 111392 on
the same GM107 laptops, harmless, no fix), never while the GPU idles, and
none of them a probe of ours: nouveau's card there has no connector to
probe. No knob skips the script -- `config=disp=0` was tried, and the
reader is the graphics engine's -- so `round --setup` quiets
nouveau's bus subdev on a machine with an NVIDIA GPU
(`/etc/modprobe.d/fenestal-nouveau.conf`, `debug=bus=fatal`), these faults
being all that subdev says there; measured on aspire, the bind
that always logged one logged none. Read when the module is loaded from
the root filesystem, which the helper's loads are; the keys' nouveau
entries load nouveau from the initramfs, so they carry the same option on
their command line (in the boot images' repository; put on the two keys
here by hand, in the ESP's entries and `/etc/fenestal/boot/options-*`, the
menu written again), and aspire booted on its nouveau entry logged no
fault.

**Where the pause goes** (2026-10-23, schenker, release; each swap says
what its build's three steps took, `rebuilt on … in 529 ms (instance 180,
surface 181, objects 169)`). The landing on NVK takes 530 to 560 ms: the
instance 180 to 200 ms, which is the loader's, every driver loaded; the
surface 180 to 190, which is NVK's first enumeration of its devices,
inside `vkGetDrmDisplayEXT`; the device 130 to 135; the pipelines 20 to
22; the swapchain 10 to 13. On NVIDIA's driver 102 to 110 ms (56 to 64,
4, 40 to 43), and the renderer drawn across, on Intel's GPU, 35 to 50 ms.
On aspire NVK's is 244 ms (179, 41, 24).
Every part of it is a driver's; the pipelines are no part of it, since
Mesa's and NVIDIA's own disk caches cover the compiles, and the library's cache
file, one a device (*The startup inventory, and `--gpu=<n>`*), saves the
rewrite each move cost. A move that misses pauses longer, 1.27 s on
schenker: the landing's build, the undo and the build back,
with nothing drawn across, since the landing is where the cross ends.

**Killed halfway, on schenker** (2026-10-23, release). The program
SIGKILLed 6 ms into a move to nouveau: the service made the move all the
same, 0.6 s, and ended well, the GPU on nouveau with its nodes; its one
complaint, in the journal, the status line it could not write. The
service frozen by its cgroup the moment the GPU had no driver -- inside
`rmmod nouveau`, on a move back -- and SIGKILLed: systemd failed it and
started the rescue, which bound NVIDIA's module 0.57 s after the kill;
the program, its move ended with no answer, found the GPU on none, undid
the move once the rescue let go of the lock -- NVIDIA's to nouveau, 0.5 s
-- and drew on Intel's GPU again, where it had been.

### Ranked by measured frame rate

**A GPU whose frames must be copied is ranked below one whose frames are not,
whatever it measures.** On KMS the window is an output, and only the device that
owns that output draws straight into what the display scans out; any other draws
offscreen and hands every frame to another device's scanout buffer
(`GpuEntry::direct`, set by the renderer that lists it). A frame rate cannot say
that, because both reach the panel's rate at any scene a laptop manages, and the
copy is a cost of the *path* rather than of a frame: on schenker's HDMI monitor,
the HD 630 that drives it at 60.0 fps with present 0.22 ms and 6.5 % of a core,
the GTX 1050 Ti that cannot at 58.4 to 60.1 with present 6.9 to 12.8 ms and 17 %
of a core, and a frame of 33 ms now and then as a copy overruns a vblank. So the
sort takes those two keys in that order -- direct first, then the measured rate
-- and breaks a tie between two entries of one renderer by the order that
renderer's pick takes its GPUs in (Vulkan's kind, an NVK GPU before Turing one
step below an integrated one), never by the order they were enumerated in,
which is the ICD manifests' and nothing the machine chose: a KMS window goes to
the GPU that owns its output without being told. (A start with a ranking kept
opens on the best figure first, which `ranked_id()` picks by the rate alone, and
moves once the list is whole.) A GPU named (`FNL_GPU`, `--gpu`) is not the
ranking's to refuse: a calibration measures every entry and comes back to the
one named (`aim()`, below), and the copy path stays reachable by naming it.

Which entry of the GPU list draws a program fastest is not a property any driver
reports. It is the program's scene's and the machine's: on schenker the GTX 1050
Ti under NVIDIA's driver against the same GPU under NVK at its boot clocks.
The kind a driver gives (discrete, integrated)
orders GPUs and says nothing of the rest; and a display's size and rate are part
of what a frame costs. So the list's order is measured (`src/core/rank.c`),
entry by entry and display by display -- and only where the caller asks for it:
`FNL_GPU_RANK=calibrate`, the testbed's `--gpu-rank=calibrate`, or the GPU box's
last row. A program that only opens a window measures nothing: a display with no
figures kept for it is ordered by each entry's best on any other, and with none
kept at all the window opens on the automatic pick. Measuring as soon as the
window was up was a benchmark's trade rather than a program's -- some four
seconds an entry, the window saying so and taking no input meanwhile -- and the
first program built on this library turned it off before it had a line of its
own. Asked for, the calibration takes every entry on the display the window is
on, once the list is whole -- every renderer listed since the last move to
another kernel driver, nothing moving -- and under `FNL_GPU_RANK=calibrate`
again, for the entries with no figure kept there, whenever the window is on
another display or the list has an entry it had not (`check_missing()`): a
display new to the program measures every entry on it, the first time the window
is there -- the window is never moved to another display to be measured; a GPU
new to it measures that GPU's entries. A GPU or a display taken away keeps its
figures, so nothing is measured when it comes back; an entry that would not draw
is kept at 0, or it would be tried again at every visit. The figures are a fixed
table (`RANK_MAX`), and a display key is minted per output and mode, so a
machine that changes modes or work areas over its life would fill it: a new
figure when it is full evicts the row of the display with the fewest figures
other than the one being written, so a lone stale key goes before any part of a
display still known by several, and the figure being measured is never the one
dropped. The window taken to another display while it is measured -- its own
unplugged, which on KMS moves it (*Monitors come and go*) -- ends the
calibration with what was measured where it was, the display it is on is asked
about afresh, and the window goes to that display's first entry, not left on the
one it was measuring. `FNL_GPU_RANK=calibrate` measures every entry on this
display again once, `keep` never measures, `order` orders the list and moves
nothing, and `off` reads no ranking, as unset does under
`FnlInitDesc::no_gpu_ranking`. The calibration visits the entries by the request
`fnl_request_gpu()` makes, the entries on the driver the GPU is on first and
then the moves, so the GPU moves once and back once; within each, the likeliest
to win first -- hardware before software, then by what each is known to do here
or elsewhere (`order_plan()`). On each it draws with the scene moving (F2's
clock, run by `App::calibrating` beside the caller's own setting and never
stored into it, so that an F2 or a `fnl_set_scene_motion()` made meanwhile is
not undone at the end), so a switch is measured as a frame in flight would meet
it, until the figure holds still: watched in quarter-second spans, it is settled
once two in a row agree within 5 % (the clocks have risen and the means caught
up), after 0.5 s and by 1.5 s whatever the spans say; and then sampled until the
running mean moves less than 3 % in a span, after 0.5 s and by 2 s. One settled
under half of the best measured on the display is kept at its steady span's
figure and not sampled: it decides nothing at the top of the list, and the
figure is low at worst for an entry that loses either way.

Every entry took the whole 1.5 and 2 s before (2026-11-01), which on this
desktop was 11 s for `texture`'s three entries. Logged a figure a frame over 4 s
from landing, the RX 590's two entries were flat from 0.5 s, a second's settle
and sample within a few percent of the 3.5 s figure, which itself spread 7 to 14
% between runs; llvmpipe climbed from 88 to some 430 fps over two seconds, a
sixth of the slower hardware entry throughout. Calibrated again, on X11 and on
Wayland: the hardware Vulkan entry in 1.0 to 1.1 s at 2855 to 3244 fps against
the old 3061 and 3087, the software entry in 1.4 to 2.4 s, and the same winner
every time. On schenker's KMS (2026-11-01, the `texture` demo,
`FNL_GPU_DRIVER=switch`, both codes from NVIDIA's own driver) the entries took
13 s where they took 32, ranked in the same order with figures within 1 to 4 %:
the HD 630's Vulkan first at 879 against 875 fps, the GTX 1050 Ti's Vulkan on
NVIDIA's driver second at 395 against 409, settled in 1.7 s -- NVIDIA's clocks
rising took longer than the minimum and far less than the 1.5 s cap -- and the
rest, all under half of the HD 630, kept at their settled figures, the two moves
to nouveau included (126 and 127 against 127 and 127).

Meanwhile the window says so, over everything it draws, the titlebar
included: a panel with the time left -- each entry still to measure at
what those of its group measured took, the entries on the driver the GPU
is on and those after a move to another, or before one has been at 1.7 s
(the least settle and sample, a span more of each, and a switch) and 1.8 s
more for a move (schenker, 2026-10-26, when every entry took the whole
settle and sample: 3.7 s an entry, 5.7 and 4.7 s after the move to
nouveau) -- a bar, and the entry being measured
(`app_rank_draw()`, after the titlebar's drop-down in `draw_overlay()`),
one width for the whole calibration -- the widest line any of its
entries will show, and at least 640 points -- since a panel sized to the
line on screen changed width with every entry's name.
And it takes no input (`app_rank_holds_input()`, read in core's input
entry points for every backend): a press would move it off the entry
measured, a key could close it. Presses, motion, scroll, characters and
repeats are dropped and no binding acts; a release goes only for a key or
a button whose press went, so one held before the calibration began is not
left held and none pressed during it reaches the caller as a release
alone. A window server's own close still closes it.

The figure is the frame's cost, 1000 / the larger of the GPU's
milliseconds (the renderers' timestamps) and the CPU's (the render
thread's CPU time, *What a frame costs, compared*), which the library
keeps at every frame for `fnl_frame_gpu_ms()` anyway.
Counting presents was the alternative: it needs vsync off, which tears on
a surface that offers no `MAILBOX` for the length of the calibration, and
on KMS's copy path it counts the copy as much as the GPU. The cost needs
neither and is the program's own scene at the window's size; it reads a
GPU kept at low clocks by a light scene as slower than it could be, which
for that scene it is.

The figures are kept per program and backend, in the user's cache
(`$XDG_CACHE_HOME/fenestal/gpu-rank-<program>-<backend>.txt`, under
`~/Library/Caches` on macOS and `%LOCALAPPDATA%` on Windows), one line a
figure, `<fps> <display> <entry>`, read at every start, and written
beside itself under a name with the process's id and renamed over: two
instances of a program share the file. A figure whose frames were copied
onto the display (KMS's copy path) is followed by `#copy <display>
<entry>`, a comment to a reader from before it, so the order taken at the
start puts the direct entries first, as the list does once it is whole;
by the rate alone a KMS start would open on the copy path's GPU and
move. A display is the output the window is on as the backend names it
and the mode it shows, `HDMI-A-1 3840x2160@30` -- KMS's mode, or a window
server's output size and rate as published: a frame's cost is its size's
(the copy path at 4K is four times 1080p's), and a monitor swapped on a
cable is the same connector at another mode, which the connector alone
would have given the old monitor's figures. So another mode, picked from the
titlebar or a monitor's own, is measured once, and a monitor swapped for
one at the same mode keeps the figures, which still hold.

On a window server the display is named the same way, from what the
backend publishes for its status line cut to the output it follows: the
model in brackets left off, and on Wayland the other outputs a window
straddles (`eDP-1 (LG Display 0x046D) + HDMI-A-1 (...)`), or every
crossing between two monitors was a calibration of a display nobody has.
The rate is RandR's on X11, the mode's dot clock over its total, and
`wl_output`'s current mode on Wayland. X11 reads its rates a pump turn after the
window opens, so at the start, where the GPU is picked, a rate not yet
said takes a kept display of that output and size; and figures kept @0,
by a first start that knew no rate, become the rate's once it is known
and none are kept for it, the file rewritten so -- or the output is
measured again under a second name. Wayland names no output before the
window is shown: the start orders by
each entry's best anywhere, nothing is measured until the window enters
an output, and it then goes to that display's first entry. The window,
not the display, is what is drawn there, so a figure is the window's size's on
that display -- 1280x720 on both of schenker's below.

Driven on schenker on 2026-10-26, nothing named, on its bare Xorg (no
window manager) and bare weston: the first start measured every entry on
the panel, `eDP-1 1920x1080@60`, and opened on the first, NVIDIA's Vulkan
(3621 and 3200 fps). The window dragged to the 4K HDMI monitor measured every
entry there, the NVIDIA entries read lower across to the Intel-driven output
(Vulkan's 967 and 883 fps); back on the panel the window returned to NVIDIA's
Vulkan, nothing measured either way; a window straddling the two measured
nothing. A second start on each opened on the first with nothing
measured. The GPU box listed the ranked entries with their figures and
the Recalibrate row. The GPU box
offers the calibration by hand too, an unnumbered row after the GPUs
("Recalibrate"), so a row is still its place in the list: every entry
on this display measured again now, and the figures of every other
display connected dropped, to be measured when the window is there -- under
`FNL_GPU_RANK=calibrate`, since with it unset nothing is measured unasked, and
the row is picked again there; a display not connected keeps its own
(`app_rank_recalibrate()`). Not where the ranking is kept or ordered alone or
off (`keep`, `order`, `off`), as a harness round's is, which would otherwise
click it as a GPU, nor with a second window open: under `keep`
on schenker's KMS the box lists its GPUs, ranked, and nothing after
them. Driven there by hand: eDP-1 measured once under
`eDP-1 1920x1080@60`, HDMI's 3840x2160@30 and 1920x1080@60 once each;
Recalibrate dropping the 24 figures of the connected displays, measuring
HDMI's again and eDP-1's at its next visit. An entry is keyed by its
renderer and its name cut to the GPU's (`app_gpu_short()`) -- a
software rasteriser by its kind alone -- and for the
GPU that can move to another kernel driver by the name it keeps on either
driver and the driver -- `vulkan|NVIDIA GeForce GTX 1050 Ti on nvidia` -- so
a key holds across the moves and NVK's names. Without FNL_GPU_DRIVER the list
names no driver, and that GPU's rows go by their own names: a ranking measured
with the moves offered has no figure for them, and one measured without keeps
one figure for the GPU, whichever driver it was on, the names alike once cut.

Driven on this desktop's GNOME, mutter placing the window (2026-10-28,
the RX 590, DP-1 and DVI-D-1): on Wayland a calibration of three entries
on DVI-D-1 in 11 s; on X11 three on DP-1 in 11 s at the start, a second
start measuring nothing and opening on the first entry, and the window
dragged onto DVI-D-1 measuring that display's three in 11 s, at its
rate (`DVI-D-1 1920x1200@60`). The start's line names the output X11
says before mutter places the window, which may not be the one it lands
on (`the window on DVI-D-1 1920x1200@0`, then shown on DP-1); the
ranking follows the window once it is shown, as it does a move. The
size in a window server's display is the output's area as published,
the panel and dock left out (`DP-1 3840x2134` on X11), so the dock moved
or hidden is a new display, measured once -- but on Wayland it is the
followed output's own mode (`DP-1 3840x2160`), published with its name
(`app_publish_output_mode()`). Wayland's area is
`xdg_toplevel.configure_bounds`, which the compositor sends for wherever
it reckons the window is, and that is another output's while the window
straddles two: keyed by it, this desktop kept four displays for its two
monitors (2026-11-01) -- `DP-1 3773x2134`, `DP-1 3840x2160` (the mode,
standing in after a move until bounds came), `DP-1 1920x1200` (DP-1's
name, DVI-D-1's bounds) and `DVI-D-1 1920x1200` -- and a window resized
across onto DVI-D-1 calibrated twice, once straddling and once there
whole. X11 takes the name and the area from the one monitor and never
mixed them.

**A display is acted on once the window has stayed on it.** The list is
ordered for the display the window is on at once, but what that sets
off -- a calibration of what is missing there, and the move to its first
entry -- waits until the window has been on that one output, at one
size and straddling no other, for a second (`RANK_QUIET`, `quiet()` in
`rank.c`). A window carried or stretched across monitors would otherwise
measure the output it is passing over, or move to another GPU in the
middle of the drag. A recalibration asked for from the GPU box does not
wait.

And on the other two laptops' sticks, the same day, nothing named but
the backend, a calibration and then a second start on each (every second
start measured nothing and opened on the first): aspire, on eDP-1 at
1920x1080, the HD 530's Vulkan first on KMS by a
hair (397 against the GTX 960M's 394), and the 960M's Vulkan first under
Xorg and weston (1950, 1625);
thinkpad, on LVDS-1 at 1366x768, lavapipe alone on KMS, Xorg and weston.

With a ranking the list is sorted by the figures for the window's display
in `gpu_merge()` (`app_rank_sort()`), the measured entries first, the copied
of them after every direct one, and the rest after them all in the same two and
the list's own order, one renderer's in its pick's -- an entry with no figure,
one that would not draw among them, is nothing to put the window on; each row of
the GPU box says its figure; a move to another display sorts it again, and
puts the window on that display's first entry -- where FNL_GPU_RANK is unset, or
a calibration has just ended there: under `keep`, which is for a run
whose moves between displays are checked as moves of the display alone, and
under `calibrate` on a display with nothing left to measure, it stays. The keys
hold across the moves to another driver, so the
order does too, and every entry keeps its number across them. A window that
names no GPU opens on the first entry it can make (`open_on()`): its renderer
tried first, its GPU asked for by the name its key holds -- which
`app_name_has()` matches with the vendors' "(R)" and "(TM)" in the driver's name
or left out, as the key leaves them -- and its kernel driver bound before any
renderer is built, where it names one the GPU is not on. A key it can make
(`makeable()`) names a kernel driver only with a move offered, and one of the
GPU's two, and is then not that GPU's key with none, kept by a run without the
moves: read the other way, either names a GPU no renderer lists, and the window
opens where the window server's pick puts it. Where the pick went elsewhere all
the same -- a software rasteriser's key names no GPU -- the window moves to the
first entry once the list is whole, by the request a click makes. An index
(`gpu_index`, a number in `FNL_GPU`) counts the ranked list the same way; a name
is matched as before. Both stand for the window's life (`App::rank_asked_name`,
`rank_asked_index`, kept apart from `gpu_want` and `gpu_index`, which
every move spends): a calibration's end, or the window on another
display, aims it again (`aim()`) -- at the first entry where nothing was
asked for, at the index's entry of the ranked list, and for a name back
to the entry it was on when the calibration began (`App::rank_land`, by
its key), never at the first, which the calibration's own moves would
otherwise have made the window's. A renderer named (`FNL_RENDERER`,
`FnlInitDesc::renderer`) narrows both to its own entries
(`App::renderer_named`): the first entry of the whole list may be another
renderer's, and a move there would draw with one nobody asked for, which
the name promises never happens. The pick's
inventory lines are held until the list is merged and
said with its numbers (`app_gpu_inventory()`), and once the other
renderers have listed theirs the whole list is said again, the moves
included (`GPU 4: <GPU>, on nouveau (discrete, Vulkan)`): a part joining
may move the entries said before it, which the numbers a harness clicks by
must follow. The harness sets `FNL_GPU_RANK=off` for every program it
starts, a round on a kernel driver's included: a round names the renderer it
tests, and the GPU where the machine's line gives one, and naming the renderer
is what tests each renderer's start. `order` -- the list ordered and
nothing moved, the window where the run's FNL_GPU puts it -- is for walking the
list as it is used, from every row to every other; the round has no such walk.

Under Windows, where no driver moves (2026-10-31, `1d987ac`,
`FNL_GPU_RANK=calibrate`): five entries in 21 and 22 s, each Vulkan entry
measured on its GPU's default way, through DXGI. schenker: Vulkan on the
GTX 1050 Ti 1,486 fps, Direct3D 12 on it 1,255, Intel's Vulkan 755,
Intel's Direct3D 12 725, WARP 99; aspire: Vulkan on the GTX 960M 1,641,
Direct3D 12 on it 1,408, Intel's Direct3D 12 862, Intel's Vulkan 609,
WARP 123. Both open on Vulkan on the NVIDIA GPU, the window moved back
there when the calibration ends, every move a swap of renderer where the
renderer changed. A file ranked before the way was folded into the GPU's
key holds rows of the old key in either case, `-d3d11|` and `-D3D11|` --
schenker's had the second, which the reader then kept and printed as
ranks 2 and 4 -- so the reader drops both spellings, as it does the rows of a
renderer no build has (`gl|`).

**A GPU plugged in or out** -- a dock's, an external one -- is heard on
KMS from the same uevents as a monitor (*Monitors come and go*): a DRM
card node added or removed, of any card, but for the GPU a move to
another kernel driver takes away and brings back, whose card goes and
comes with each move and whose landing lists again itself
(`app_gpu_driver_owns()`). The list is then made again from every
renderer at the render loop's next quiet turn (`app_gpu_hotplug_poll()`),
1.5 s after the render loop first sees it, since the kernel's uevent
comes before udev has given the new card's nodes their group -- the wait
begun again by each card heard during it, and one heard after it owed a
list of its own (`App::gpu_hotplug_gen`, a count and not a flag, with which a
second card heard in the wait would be spent unwaited for): by a
rebuild on the GPU in use, by its name, as a landing on another kernel
driver does. It stays owed while another window is open, as a
move is refused then. A GPU new to the list then has its entries
measured, under `FNL_GPU_RANK=calibrate`, as any entry with no figure is, and
one that went keeps its figures; a GPU in use that went is a lost device first,
answered on another. **Untested**: no GPU here can be plugged, and nothing has
driven it. On Linux the Wayland and X11 backends hear the same uevents on a
socket each opens for them (`loop_uevent_open()` in `src/backend/loop_linux.h`)
and act alike; FreeBSD's, Win32's and Cocoa's hear no GPU come or go.

### What a frame costs, compared

The ranking puts every renderer's entries in one list by
`fnl_frame_gpu_ms()` and `fnl_frame_cpu_ms()`, so each renderer's two spans
have to hold the same things. `docs/comparable-frame-costs.md` is the plan
that made the spans one, in phases.

**The measurement.** `FNL_COST_PARTS=1` beside `--frame-times`
(`src/core/parts.c`, every tree) adds lines after each frame line: the
render thread's CPU time over the spans the line gives in wall time, the
GPU span, cut by four bottom-of-pipe stamps on Vulkan, the display-period
samples and their parts, and on Linux the ten busiest threads' CPU a frame. The
testbed, its scene moving, vsync on, on these places (milliseconds a frame):

| place | Vulkan GPU | of it, the readback | drawn at |
|---|---|---|---|
| schenker KMS, GTX 1050 Ti, NVIDIA 580 | 1.79 | 1.28 | 60 |
| schenker KMS, NVK | 8.79 | 5.85 | 60 |
| thinkpad KMS, lavapipe | 19.7 | 1.8 | 30 |
| this desktop KMS 4K, RX 590 | 0.56 | none (its own output) | 60 |
| this desktop KMS 4K, lavapipe | 42.3 | 6.0 | 18 |
| this desktop Wayland 1280x720, RX 590 | 0.16 | none | 60 |

Direct3D 12's start stamp is the list's first `EndQuery`, and it is
written once the work ahead of it is done (`tools/probe/d3d12ts.c`,
2026-10-31): a list of large copies, the next list's start stamp, both
put on the CPU's clock by the queue's calibration beside a fence the CPU
waited on -- the start after the copies' end in every trial, 80 a GPU,
submitted apart or in one call: schenker's HD 630 by 0.006 to 0.019 ms
and GTX 1050 Ti by 0.000 to 0.015, aspire's HD 530 by 0.005 to 0.024 and
GTX 960M by 0.002 to 0.037. So D3D12's span holds no tail of the frame
before, as Vulkan's does not.

What did not differ, anywhere: a top-of-pipe stamp against a
bottom-of-pipe one at the span's start (0.002 to 0.06), a wait for the
window's image inside the span (none: the copy path has no image, RADV
and ANV showed none on their own outputs), and the end of the render
pass with its change of layout (at most 1%). The driver's threads did
little -- NVIDIA's Vulkan 0.15 -- except a software device's rasterisers,
which are its GPU and as busy as its span is long.

What did: **the copy path's readback, inside Vulkan's GPU span**, 72 % of
it on NVIDIA's driver and 66 % on NVK.

**The GPU half: the frame drawn, the copy path's readback in it.** The
copy path's readback is GPU work every frame on that path costs, and
the frame rate there is bound by it: drawn flat out on schenker's
console, Vulkan on the GTX 1050 Ti presented at 390 a second against the
1634 its figures allowed with the readback (1.29 ms) left out. So
Vulkan's end stamp follows the copy path's readback. A snapshot's copy,
once a move, is no part of drawing the frame: Vulkan's and D3D12's come
after the end stamp, and Metal, which cannot stamp around its own, does
not sample a frame that takes one (`slot_untimed` on Metal).

**The CPU half: the render thread's CPU time, to the present's return.** Every
renderer marks the end of its waits and the return of the call that hands the
frame over (`app_frame_mark()`), and the figure is the thread's CPU time between
them: the submit and the copy path's readback and copy are in it,
and a wait that blocks -- FIFO's in the present -- is not, wherever it falls.
The present can then be inside the span although
it is also the throttle, and every renderer's span ends at the same point.
The clock is `CLOCK_THREAD_CPUTIME_ID` on Linux, FreeBSD and macOS, a system
call of about a microsecond, two a frame; on Windows `QueryThreadCycleTime()`,
the time-stamp counter while the thread runs, turned into seconds at the
counter's rate measured against `QueryPerformanceCounter()` from the clock's
first reading (`GetThreadTimes()` counts 15.6 ms ticks; on aspire a 200 ms busy
loop reads 193.7 ms). Wherever the time is not known, the figure falls back to a
wall-clock mean over recording and submitting (`App::wall_cost`).
`late_cost` keeps that span for the pacing, which needs wall time. Both
means start again after every rebuild, a loss's included
(`app_frame_cost_reset()`), since another device's CPU figure can differ by the
whole copy.

Checked against a rate drawn, flat out: the predicted rate over the
rate presented is 1.40 on this desktop's Wayland and 1.46 on schenker's console
(`docs/benchmarks.md`). And the order the figures give is the order drawn, on
both machines.

The ranking file is versioned (`RANK_VERSION`, `v2` on its first line):
a file of another version is read as nothing measured and every entry is
measured again, since the halves changed under every entry kept.

### The veil, and what the screen shows across a move

A move to another GPU, renderer or kernel driver tears the renderer down
and builds another on the same window, and between the last frame of the
one and the first of the other the screen shows whatever the window
server or the kernel has. Read off the code before anything was done
about it:

| move | backend | between the two frames | because |
|---|---|---|---|
| GPU or renderer | X11, Cocoa | the last frame, frozen | the server keeps the pixmap |
| GPU or renderer | Wayland, after the first move | a transparent hole | `present_drop()` destroyed the old subsurface before the new had a frame |
| GPU or renderer | Win32, after the first move | whatever GDI last painted under the window | the frames never touch the redirection surface, and nothing painted the fresh child window |
| GPU, off the display path | KMS | black | `kms_scanout_take()` set a zeroed dumb buffer before the driver removed its framebuffers |
| kernel driver, drawn across | KMS | frames on Intel's GPU, then black for the landing | the renderer drawn across took the display, so the landing paid the take-back and a mode set, over NVK's 530 to 560 ms build |
| mode | KMS | black, then the monitor's own resync | the mode set itself |
| resize, fullscreen | window servers | continuous | nothing to hide |

The nagging blank was therefore a KMS hand-over with a deliberate black
frame in it, not a rendering cost. Three things answer it, in layers.

**The last frame is held wherever that is free.** Across a move to
another kernel driver the renderer drawn meanwhile takes the copy path
whatever it could take (`create_surface()` in `surface_kms.c`): the
backend's own pair of dumb buffers then stays on the output from the last
frame before the move to the first on the GPU moved, which lands by the
copy path too, so no display changes hands for the landing, no output is
taken back, and the mode the copy path's first frame sets after the
renew is the mode already set, which makes it a plane update and not a mode
set. The copy's cost, a few per cent of a core on the GPU with the panel,
is paid for the second the move takes. On Wayland the subsurface the
frames went into is kept under the one made at a renew until that one has
shown a frame -- the first callback asked of the new surface, answered
(`present_settle()`, `BackendState::present_old`) -- and at the first
renew the window's own surface keeps its last frame the same way, the
transparent pixel attached only then (`backing_owed`): a compositor keeps
on screen a buffer its client has destroyed, which GNOME was measured to
do when a window moved to lavapipe kept showing the last hardware frame
(*Moving to another GPU*), and weston as well (below). A second renew
within one move -- a surface or a device that would not build, and the
way back -- finds the subsurface made at the first still empty, so it
drops that one and keeps the one under it, which is still the last frame
on screen (`present_drop()`). X11 and Cocoa needed nothing.

**The frame is read back ahead of the move, and the new device dissolves
from it.** When a move is asked for, the next frame drawn reads itself
back (`App::snap_owed`, `app_snapshot_set()`): Vulkan records a copy of
the swapchain image into a host buffer after the window's pass, legally,
since the image is this frame's, acquired and not yet presented -- a
presented image is the presentation engine's until it is acquired again,
which is why the snapshot is not taken at the teardown -- and waits the
frame's fence once (`record_readback()`, with `TRANSFER_SRC` asked of
every swapchain whose surface allows it, which every one measured does;
the copy path's readback already has every frame); Direct3D 12 copies
the back buffer into a readback buffer and waits the slot's fence; Metal
blits the drawable into a shared buffer and waits the command buffer,
which is why the layer is no longer framebuffer-only. The gate
(`app_veil_gate()`, `VEIL_SNAP`) lets the move go once the frame is in
hand, `VEIL_STALL` after asking at the latest. What the backend can then
show through the gap it shows from that frame: the KMS take-back buffer
is filled with it rather than zeroed (`scan_fill()`), and the Win32 child
a move makes paints it in its erase until its first present
(`present_erase()`, a stretched top-down DIB). That erase is painted on
the window's thread as the child is made, synchronously and before the
old child is destroyed, and the mark that ends it
(`BackendState::present_presented`) is cleared on that thread before the
child exists: a child's GDI paint lands in the window's redirection
surface, which the frames never touch, so the surface under the old child
holds the erase of the move *before*, and the desktop shows it from the
old swapchain's going until the new child's first paint. Left to the
queue, that paint came one to four composed frames after the old child
went (measured below, under Vulkan), and marked from the render thread
once the renew returned, it raced the mark and lost it altogether under
Direct3D 12: the window showed the frame of the move before for the whole
build, 300 to 750 ms. The frame read back serves the one move it was
read for: it is let go when the next move is asked for, with no lift running,
and when the lift ends (`snapshot_drop()`), so a later gap with no frame of its
own -- a move whose readback failed or was not asked for, a KMS take-back at a
mode change or a loss -- shows black and not a frame from minutes
before. And it is owed at rest too: the gate marks the recording stale
as it asks, which the rest rule reads as a change, since a window that
shows nothing new draws no frame to read back -- the landing of a move
to another kernel driver comes from the mover's thread with nothing
changed, and would otherwise wait out `VEIL_STALL` into the black
fallback. The child's own surface is the other half of the same
problem: once a move's erase is in it, the desktop shows it whenever
that child's swapchain goes -- between the next move's teardown and its
renew, or through a loss's rebuild minutes later. So before any
swapchain on the frames' window goes, at a move, a loss or a swap of
renderer, the window's thread paints it with the gap's picture
(`FnlBackendVtbl::present_window_hold`, `present_hold()`): the frame read
back, which is the frame on screen, or black, which is the veil's, so
nothing is seen to change while the swapchain is up and nothing older
shows after. The renew and the hold are sent with a bound, and one the
render thread gave up on is not done when the window's thread comes to
it later -- a renew then would destroy the child the swapchain built
since is on -- so each is a ticket under `App::lock` (`ask_send()`),
taken by whichever thread comes first, and one the window's thread has
taken is waited for to the end, without a bound, since that thread is
then running it and not joining. The device built after the
move uploads it once, on first use (`App::snap_gen`), and draws it over
the whole window with the fetch's own shaders blended by one constant --
`VK_BLEND_FACTOR_CONSTANT_ALPHA` and its namesakes, `OMSetBlendFactor`
and `setBlendColor`, the alpha channel left as it is -- at
a weight that falls from 1 to 0 over `fnl_set_transition_ms()`'s length.
Direct3D 12's factor is the odd one: `D3D12_BLEND_BLEND_FACTOR` blends
each colour channel by the factor's own channel, and the constant-alpha
factor it has lately needs a feature check and an Agility SDK no Windows
10 ships, so the weight goes into all four channels there; with it in the
alpha alone, as the others take it, the cover drew nothing on both
laptops and on WARP, and every move cut (measured below)
(`FnlRendererVtbl::overlay_cover`, drawn last in `draw_overlay()`, after
the glyphs, scissored to the window as the ring is not the window's). No
shader was added: the fetch's, with a fourth blend state. So the screen
shows the last frame, frozen, for as long as the build takes, and the new
device's frames come up through it; on a still scene the two match and
nothing is seen to happen but the titlebar's device name. The cover and
the buffer the frame was read back into are let go once the veil is down
(`FnlRendererVtbl::cover_release`, asked after each submit at
`VEIL_NONE`): kept, they were some 33 MB each at 4K for the device's life.
Vulkan and Direct3D 12 drain first, once, as each drains to replace a
cover; Metal lets go at once, a frame in flight keeping what it
reads.

**Black is the fallback, and the veil makes it intentional.** Where no
frame could be read back -- a surface with no `TRANSFER_SRC`, an HDR frame,
whose pixels are not the snapshot's 8-bit rows, a window that drew no frame
to read -- the transition is black's
(`App::veil_black`): the window fades to black over the same length ahead of the
move, the gap is black whatever filled it, and the first frames fade up from
black, so the gap reads as the dark between two halves of one fade rather than a
window that went away. A new device that would not upload the frame lifts from
black alone, with no fade down before it. The veil is `FnlDrawState::veil`, 0 to
1 in steps of 1/255, computed by `veil_step()` in `src/core/frame.c` from a
phase and a clock (`App::veil_phase`, `veil_t0`) as `scene_time` is, so each
step is one re-record through the recording cache and the rest rule as they
stand, and a veil that stands costs nothing; the black is one filled box, two
points past the window on every side, through the shape pipeline, which blends
(`draw_veil()` in `draw.c`), so no renderer has a pipeline for it either.

The gate is one for both. `gpu_switch_owed()` lets a wish for another GPU
stand while the frame is read back, or the veil comes down, and spends
it then; the landing of a move drawn across goes through the same gate
from `app_gpu_driver_poll()`, so the frames drawn across are read back
before the swap onto the GPU moved, and the GPU moved dissolves from
them; and so does the rebuild a GPU plugged in or out owes
(`app_gpu_hotplug_poll()`). `device_recover()` arms the lift (`VEIL_ARMED`) for
a rebuild that followed the gate, and for a loss during a lift where the gap
showed the cover whole (`App::snap_shown`: the KMS take-back, the Win32 hold),
so that the first frame after it does not jump back from the whole cover to
where the lift had reached; where the window server kept the last frame,
the lift goes on. A loss outside a transition gets none: it had no frame
read back, and a cut to black from a frozen frame would be worse than
the frozen frame. The lift starts at the rebuilt device's first present rather
than at `on_gpu_created`, since the first frame on NVK is hundreds of
milliseconds away and the cover has to be up when it lands; nothing
else starts it -- `gpu_switch_owed()` runs every turn and lifts only for
a wish it spent, and `veil_lift()` leaves `VEIL_ARMED` alone. On Windows
the desktop shows that first frame 60 to 160 ms after it is presented --
a new child window's swapchain, which the compositor takes up late -- and
on the GTX 960M's Vulkan 220 ms, the second frame's acquire blocked
meanwhile, so the first third of the dissolve is not seen there, and on
that device most of it (measured below). Waiting for the first present to
be shown before the lift, through the present-wait and frame-statistics
signals the size handshake uses, was tried and changed nothing: both
answer before the compositor has the window, and a delay with no signal
behind it would be a constant of one desktop's. The lift stays at the
present. A wish that arrives while a lift runs starts over, with the lift held
where it stands for the frame read back (`App::veil_snap`), cover and all, so
that frame is the one on screen and the next device dissolves from it
with nothing seen to jump. A wish that turns out to be for nowhere lifts
what came down (`veil_lift()`), from where it stood -- and a frame read
back with no lift under it is let go rather than dissolved over a scene
that has moved on. A window that is not on screen has no lift: nobody
sees it, and the first present that would start it never comes while the
window is hidden, so the veil is let go (`veil_unseen()`) and the frames
come back without it -- on a turn the backend or the renderer says
hidden, or on Wayland, where both say shown, once nothing has invited a
frame for `VEIL_STALL`, since a compositor may take a tenth of a second
over a new surface's first frame -- and on the turns a minimized window
on Win32 or Cocoa idles for having no size. A move of a window the
backend or the renderer knows to be hidden is made at once, whichever of
the readback, the fade or the wait for its frame it was in
(`veil_hidden()`), with no frame to read back or fade. A loss
while a frame is read back from a lift held, where the gap showed the
cover whole, reads it back at the whole cover, which is what was last on
screen. A still window's move dissolves as a moving one's does: a kernel driver
move on KMS with the scene at rest (`tools/probe/dissolve.c --still`, the
scanout sampled by `screen_means.c`, 2026-10-31) went red to blue over
1.0 s with no black sample on schenker and on aspire, NVK's first frame
0.87 and 1.29 s after the request, and back to the Intel GPU over 1.0 and
1.1 s. `FNL_EVENT_GPU` follows the lift (`events_post_state()`), so a caller or
a round that reads the frame on it reads the frame and not the dissolve;
a hidden window's comes with the first turn it is shown, as every
notification of a hidden window does.
Not for a configure, a resize or a fullscreen toggle: the compositor owns
those and animates them, and the frames stay continuous.

`fnl_set_transition_ms()` sets the one length, 250 ms until it does, 0
the cut there was; the testbed takes `--transition=MS`. At 0 the last
frame is still read back, a frame's wait, since it is what the gap
shows where the library paints it, and a black there would be seen
before the swapchain goes where a driver presents through GDI (the
guests' lavapipe); it is never drawn over the new device's frames. The figure is
the length desktops give a window's own transitions -- GNOME's and
macOS's animate a window in and out in 200 to 300 ms -- and the window
is the thing that changes here: under about 150 ms a dissolve reads as a
flicker between two frames, past about 400 the new device looks slow to
arrive, and the move itself is already a second or more where it is
slow. It is a knob and not a constant for a caller who disagrees.

**Measured** (2026-10-24, release, this desktop, `tools/probe/dissolve.c`
under `tools/probe/dissolve_means.c`: a window whose area is red on the GPU it
opened on and blue on any other, a bar walking across it, the window
captured by `import` some ten times a second across a move and back). On
X11 with Vulkan, RX 590 to lavapipe at 600 ms: the area's mean went from
red (242, 42, 30) through eleven captures of purple to blue (30, 55, 242)
over 0.55 s, no capture black and none missing, and the GPU event 0.70 s
after the request with 38 frames drawn meanwhile; the way back at
1500 ms, blue to red over 1.5 s in twenty-four steps, the snapshot's bar
standing at one column while the cover was strong and the live bar
walking out from under it as the cover thinned, which is the dissolve
seen. On Wayland the same timings, 0.65 to 0.70 s to the event with 37 to 39
frames, the window there not capturable. On schenker's console, the
window on Intel's display path asked for the NVIDIA GPU on nouveau: the
frame read back, the renderer drawn across built on the copy path in 23
ms with the output not handed over, nouveau bound in 219 ms, NVK landed
in 539 ms, and the event 2.0 s after the request -- two dissolves of a
second, the cross's and the landing's -- with 78 frames drawn meanwhile;
back to Intel's display in 1.1 s with 63 frames. The display itself,
sampled there as root some ten times a second (`kms_grab.c` under
`tools/probe/screen_means.c`): red through the take-back of Intel's
display and the cross -- which is Intel's GPU again, so that dissolve is
red to red -- then red to blue in eleven steps over 0.96 s as NVK landed,
and blue to red over 0.98 s on the way back: sixty samples with the
window up, none black, none missing, none further than 0.27 s from the
one before. Aspire the same: nouveau bound in 777 ms, NVK landed in 309,
the event 3.0 s after the request with 115 frames drawn meanwhile, back
in 1.3 s with 62, and its display red to blue in ten steps over 0.96 s
and back over 1.06 s, five hundred samples and none black. That
is the blank the whole section is about, gone. And weston, on schenker,
Intel's GPU to NVK and back under a 1.5 s dissolve, read by weston's own
screenshooter eight times a second since the KMS grab cannot read its
tiled framebuffer: the window red until the dissolve began, thirteen
purple blends to blue, and the same back, not one picture of weston's
background between the old surface's last frame and the new one's first
-- so weston keeps a destroyed buffer on screen as GNOME does, and the
old subsurface held under the new one holds its frame there.

**Measured on Windows** (2026-10-24, release, both laptops and both
guests, the same probe reading the screen from inside: a thread of its
own blits the presentable area off the screen DC at the desktop's own
pace, 16.7 ms a sample, and classes the pixels, with the bar's column as
the sign of a frozen frame). What a capture between the move and the
first frame was owed to show: the child window's erase holds the frame
read back from the request to the first frame. It does, on the HD 630,
the GTX 1050 Ti, the HD 530 and the GTX 960M under Vulkan and under
Direct3D 12, and on WARP and lavapipe in the guests -- the bar standing
at its last live column from 20 to 55 ms after the request, which is the
readback and the renew, to the first frame on the new device, 0.3 to
1.2 s later; not one sample black, none further than 25 ms from the one
before (60 ms in the guests), and after the first new frame not one of
the old colour. Two things the same capture found and the rounds, which
read the echo, had not. The erase came from the move *before*: with the
mark that ends it cleared on the render thread after the renew returned,
and the child's first paint left to its queue, under Direct3D 12 the
fresh frame never painted on either laptop -- the window showed the first
move's frame, bar and all, until the first frame of the second move, 300
to 750 ms; under Vulkan the paint came 50 to 70 ms after the old child's
swapchain went, and the first move's frame showed in between for one to
four composed frames. Marked and painted on the window's thread as the
child is made, before the old one goes, neither shows: the fresh frame
stands from the renew to the first frame. And the Direct3D 12
cover drew nothing, the weight being in a channel its blend factor does
not read (above), so every move there cut from the frozen frame to the
new device's first frame; with the weight in all four channels it
dissolves as Vulkan's does. The dissolve as the screen shows it, after
both: on schenker the first frame on the GTX 1050 Ti presented 0.36 s
after the request under Vulkan and 0.79 s under Direct3D 12, the screen
leaving pure red 155 and 80 ms after that and reaching pure blue 150 ms
later still; back on the HD 630 the ramp runs 167 ms on screen under
either. Aspire the same under Direct3D 12 (the screen 60 ms behind the
first frame on the GTX 960M, the ramp 180 ms); under Vulkan the 960M's
second frame waits 205 ms in its acquire and the screen shows the new
device 220 ms after its first frame, when the lift is nine tenths done,
so two frames of the ramp's tail are all that shows. The guests: WARP's
first frame is on screen 76 ms after its present and the ramp runs 185
ms; lavapipe draws its first frame in 530 ms at that size in the guest,
so the lift there is one frame and a cut, as a 250 ms dissolve on a
2 fps device must be. Driven after both fixes, the same evening: both
laptops' Windows, Vulkan and Direct3D 12 on each GPU, 92 checks each on
schenker and 91 on aspire, none failed; both guests with each, 87 each,
none failed -- one `win11` Direct3D 12 round stopped before any move, in
its pointer-capture section, the window cycling through heights of 878,
358 and 5 points until the harness lost it, and passed when run again.

**Driven** (2026-10-24, release): every environment of this desktop and the two
guests, the GPU box's moves across and back in each -- X11 and Wayland with
Vulkan (101 and 73 checks), and `win10` and `win11` with each (87 each) --
none failed, each move's `EV gpu` arriving after its dissolve within the round's
wait. The Pi's console, 58 checks, the moves across V3D and lavapipe and back,
none failed. The laptops on their live keys: schenker's console on nouveau and
on NVIDIA's driver (72 checks each, the GPU box's move to the other kernel
driver and back in each, drawn across on the copy path), its bare X11 (91) and
weston (62); aspire's console on each driver (72 and 72); the ThinkPad's bare
X11, weston and console on lavapipe (69, 46 and 55) -- none failed, once the
harness knew the copy path's line for what it is. Aspire's Windows, Vulkan and
Direct3D 12 on the HD 530 and the GTX 960M, 91 checks each, the moves across the
two GPUs, WARP and the other renderer in each: none failed but one round's
restore-from-minimize rate, which read under the busy floor once and 22 %
against 14 % visible when run again -- that device's known stall, and nothing of
a move. Schenker's Windows the same four, 92 checks each, none failed. The Mac,
Metal to Vulkan on MoltenVK and back and the other way round, 77 checks each,
none failed: the drawable blitted into the snapshot and the cover drawn from it
under Metal, with the layer no longer framebuffer-only. What that costs a Metal
frame: `pace_sweep.c`'s draw row flat out on the Mac, 338 and 332 fps at 27.0
and 25.8 % of a core with the layer as it is, 333 fps at 27.2 % with it
framebuffer-only, which is nothing the measurement can tell apart.

**Measured across a lift** (2026-10-31, `tools/probe/dissolve.c`, its third
argument asking for the way back that far into the first move's lift; schenker,
Intel's HD 630 to NVK on the GTX 1050 Ti and back, a 1 s dissolve,
`FNL_GPU_RANK=off` so that no calibration moves the window meanwhile). On its
console (the scan-out sampled by `kms_grab.c`), the way back asked 0.51 s into
the lift: the last sample before it (177, 47, 172), the first after the readback
(190, 45, 156), then back to red over 1.0 s, the bar live throughout, no black.
On its bare Xorg (`import` through the forwarded socket, five a second) and on
its weston (weston's screenshooter, eight a second) the same: the blend held
where it stood at the readback -- (182, 51, 179) twice on Xorg, (183, 52, 177)
on weston -- then red over 1.0 and 1.1 s, Intel's first frame 0.24 and 0.05 s
after the way back, no picture black and none of weston's background. A loss
during the lift (`gc`, `FNL_FAULT=device-lost@140`, some 0.6 s in) on both: the
blend held through the rebuild, the bar still, then the lift went on to blue
from where its clock stood -- no black, nothing back to red -- which is the
"where the window server kept the last frame, the lift goes on" of the rule
above. A move that will not build on weston (`FNL_FAULT=create-surface@1`): the
last frame up 0.5 s with the bar standing, then live again on Intel, never a
hole. NVK's landing on aspire's console (the kernel driver move, the scene
moving): NVK's first frame 1.28 s after the request, then red to blue in nine
samples over 0.95 s and back over 0.8 s, none of 58 black. A loss during the
lift on the console's display path (`gc`, schenker, NVK's copy path to the HD
630 on its own panel, a 3 s dissolve, `device-lost@150` about a second in, at
(129, 50, 208)): the next three samples, 0.2 s of the rebuild, are the whole
cover -- the frame read back before the move, red, its bar where it stood -- and
the lift then runs again from it to blue over 3.0 s, no black and nothing older;
a loss just after the lift showed one black sample, the take-back, and never the
first move's frame. And a mode change after a move shows black, not the frame
read back for it (the Pi's forced HDMI-A-1, six modes; V3D to llvmpipe and back,
then eight changes between 1920x1080 and 1024x768): the two gaps a sample fell
in were black, the live frame at the new mode in the next, and no sample of the
way back's frame or a frozen one.

On both laptops' Windows (the same day, both renderers, Intel's GPU to
NVIDIA's and back, the screen read from inside some sixty times a
second): a second move shows nothing of the first's frame -- the gap
holds the frame on screen at the request, the bar frozen, until the
Intel GPU's first frame, no black; a way back asked during the lift holds
the blend where it stood, (186, 51, 175) through 0.65 s of the HD 630's
Direct3D 12 build, then red over 0.9 s; and a loss during the lift (`gc`,
`device-lost`) holds the frame at the loss through the rebuild, 1.0 and
1.35 s on schenker, then takes the lift again from the whole cover --
the frame read back before the move, its bar where it was -- to blue over
a second. A loss outside a transition is not black there either: DWM
keeps the child's last presented frame, the latest and never an older
one, frozen through the rebuild, so the hold's black is what a driver
presenting through GDI shows (the guests' lavapipe, below) and not a
GPU's flip-model swapchain. A minimized window's move is made at once
and `EV gpu` comes with the first frame after the restore, which is the
new GPU's, DWM's restore fading from the desktop straight to it -- but
for Vulkan on aspire's GTX 960M, whose own swapchain's frames reach the
Intel panel a refresh or more late: the fade goes to black for 0.08 s
first, the new swapchain's empty surface.

Not the child's erase, so no hold covers it (2026-11-01, aspire, the same
probe): the first frame shown, read back and painted under the child as
it was drawn, did not change a sample -- the fade still went to black, 11
samples -- and blue came when the second acquire returned, 0.21 s after
the first frame, as without it. Both GPUs' own Vulkan swapchains hold the
first frame through the restore so: on the HD 530 the area keeps the
desktop until then and cuts to the frame. Through DXGI, the 960M's
default way, the second frame is 4 ms after the first and the restore
fades into it. A move made while the window is minimized builds NVIDIA's
own swapchain at the minimized window's stub, 160x28, which the surface
clamps it to; the first frame shown is drawn into it, said suboptimal,
and the next is rebuilt, and none of it is seen.

The GTX 960M's Vulkan under Windows, again (2026-10-31, aspire, the same
probe, from the 960M's first frame to the first sample that differs from
the frozen frame): on its own swapchain 271 ms behind at a 1000 ms
dissolve and 247 ms at 250 ms, the second frame waiting some 200 ms in
its acquire, as on 2026-10-24 (220 and 205 ms); through DXGI, the
default, 107 and 46 ms, and no wait. Now that the lift starts at the
first present the whole of it is seen, a quarter second late on the own
swapchain -- the 250 ms ramp fifteen blend samples -- where on
2026-10-24 the same delay hid nine tenths of it. No sample black in any.

**A loss waits for the queue under Direct3D 12, as under Vulkan.** On
aspire a loss (`gc`, `device-lost`) ended the program six runs of seven:
an exception 0x87D the debug layer raises for "CORRUPTION: ... referenced
by GPU operations in-flight on Command Queue", and nothing catches --
read from two crash dumps, the first an `ID3D12Resource` released by
`destroy_device_objects()`, the second a pipeline state released by the
testbed's `on_gpu_lost`. Both waits for the queue were skipped once the
device was said lost; but a device only said so -- the fault site, a
present that failed on a live device -- still has frames in flight, and
on aspire more of them stayed in flight than on schenker's. The renderer
now waits whenever it has a device
(`d3d_seam_wait_idle()`): a removed one answers at once, since the wait
asks the device's removed reason. Measured after: 29 losses of 29 and 30
of 30 rebuilt on aspire's GTX 960M and HD 530 (`device-lost%25`, 150 s
each), and `win64-d3d12-native@aspire` on each GPU, 98 checks, none
failed.

On GNOME (the same day, this desktop, the Screenshot portal's pictures,
some three seconds apart). A move that will not build
(`FNL_FAULT=create-surface@1`) is taken back with the window whole and
its bar walking in both pictures, the first across the fault, never a
hole. A minimized window's move is made at once -- lavapipe's first
frame 0.08 s after the request, inside the minimize animation, while
GNOME still invited frames -- and its `EV gpu` comes on the next turn,
3.6 s on, the window still minimized: nothing tells a Wayland client it
is hidden, so the event waits for a turn, not for the window to be
shown. Its restore wants a click on the dock (GNOME's Eval is off, and a
client cannot unminimize itself), which the portal's pointer gives it
(2026-11-01, a probe of `tools/probe/dissolve.c`'s kind that minimizes
its window as it asks the move: its new icon found by differencing the
dock before the start and with the window minimized, and clicked, no
key sent). Moved to lavapipe while minimized and
restored 4.4 s after the move's `EV gpu`, the window's first picture
after the click is lavapipe's frame, whole, its bar walking, and the
ten after it the same until the way back turns it red: no picture of
the twelve has a black pixel inside the window. The pictures are some
2.4 s apart, so the restore's own animation is not sampled.

**Where a driver presents through GDI** (2026-10-31, the same probe
reading the screen from inside, sixteen to twenty-two milliseconds a
sample, transition 0). In both guests, WARP's Direct3D 12 to lavapipe's
Vulkan: the frame read back held, the bar frozen, 585 ms in win11 and
822 in win10, then lavapipe's frames, and back 42 ms; not one sample
black. lavapipe's first frame after a build is never seen, only its
second -- the read-back frame covers the first. A loss on lavapipe there
(`gc`, `FNL_FAULT=device-lost`): black from the next sample, 35 ms on,
through the rebuild, nothing older at any point; whether the black lands
before or after the old swapchain goes is closer than a sample.
A frozen frame is told from a live one by one full-resolution row across the
scene read twice, half a second apart, which must differ while the scene
moves -- the bar is narrower than `env_black_pct()`'s step.
The harness had the row's read and took it out unused; `env_black_pct()` is
read by the resize round alone: the round asks after a GPU move whether frames
are drawn, not what is shown.

### Composite alpha, and what pre-multiplied costs the blend state

The swapchain's composite alpha follows the grab ring, and is therefore decided
per build — the ring comes and goes with fullscreen, which forces a rebuild
anyway. Windowed on Wayland, the one backend with a ring, the ring is
transparent and the surface cannot claim to be opaque; fullscreen, or on
any other backend, there is no ring and every pixel is opaque.

Saying so matters beyond accuracy. A surface that declares itself opaque and
covers the output can be handed straight to a scanout plane, while one declaring
pre-multiplied alpha has to be blended. Claiming alpha that is not used asks
the compositor to keep a fullscreen window off the fast path for the sake of six
points of ring that are not there. The symptom to recognise is a window that
grows, snaps back and grows again going fullscreen — and that stops the moment
anything captures it, because recording a monitor forces the compositor to
composite.

The margin is therefore set before the *first* build too, not left at zero for
the render loop to correct.

Declaring pre-multiplied alpha makes the alpha channel the window's own
transparency rather than a spare byte, and **every pipeline that writes the
framebuffer has to keep it that way**. The factor to want is
`ONE`/`ONE_MINUS_SRC_ALPHA`: alpha composited "over", exactly as colour is.
Inside the window the destination is 1, so whatever the coverage puts in,
`1 - src.a` puts back; over the ring's zero it leaves the coverage, matching the
colour the blend has already multiplied by it.

`ONE`/`ZERO` *replaces* the destination with the fragment's alpha, and a
stroke's alpha is its coverage — so every antialiased fringe stamps a hole in
the window, deepest where the stroke covered least. It hides behind the opaque
region, which a compositor that honours it never blends through, so the window
looks right on the path that uses it and wrong on any path that goes by the
buffer alone. The signature to recognise is a stroke that is *too bright where
it is faintest*: that is an alpha bug, not a coverage bug.

The subpixel text path needs the same care one step removed. Its first output is
alpha 1 — there is no single coverage to put there, which is the point of the
second output — so the factors are `SRC1_ALPHA` / `ONE_MINUS_SRC1_ALPHA`, and
`shaders/text.frag` puts the pixel's overall coverage in the second output's
alpha for exactly this. The grayscale fallback writes coverage like the strokes
do.

### Configure handshake

xdg-shell's contract is that the commit following an `ack_configure` carries a
buffer of the acked size. The configure handler therefore only latches the
serial: the render thread acks it immediately before the present whose commit
carries that size. Acking on the event instead answers every configure with
whatever had already been drawn — continuously wrong during a resize, which is
what makes a window trail the pointer.

The toplevel states are double-buffered the same way. `xdg_toplevel.configure`
only records them; `xdg_surface.configure` applies them and publishes them to
the render thread in the same locked update as the size, so a frame can never
pair one configure's size with another's decoration state.

A size the app asked for itself is a special case. A compositor may answer a
self-chosen size with a configure echoing the size it still has, and adopting
that would undo the request before the buffer carrying it is drawn — so the
request stands against *those configures*, identified by the size they carry
(`req_from_w`/`req_from_h`, in the Wayland backend's own `BackendState`: no
other window server has the exchange), and the first configure of any other
size, the requested one included, spends it. Every echo and not only the first:
sway answers a client drawing at 20 frames a second (fpbox's llvmpipe) with two
or three before the new buffer reaches it, and the second put the old size back
(2026-12-02: a size asked of 1160 then 1280 points stayed at 1160, the 1280
never drawn). Taking "the next one" instead is wrong in a way only this
compositor shows: mutter answers a self-chosen size with **no configure at
all**, so the request sits pending indefinitely and is spent on whatever arrives
next — a focus change or leaving fullscreen resurrecting a size the user had
already replaced. Spent by a size that differs, it is spent there by the
configure that carries the size the window now has.

Only a floating window may choose its own size. Maximized, the compositor owns
it and would answer with the maximized size again, but not before the client had
rebuilt its swapchain for the size it asked for and committed a buffer of it.

### Where the time actually goes

`--frame-times`, a line each half second (`FRAME_TIMES_WINDOW`), on a clock of
its own; its `fps` is the counter's latest (`FPS_WINDOW`, a window of 333 ms,
the rate over the last `FPS_SPAN` of them, a second):

```
frame 16.66 ms: pace 11.41 fence 0.20 acquire 4.79 record 0.15 submit 0.09 present 0.02 rebuild 0.00 other 0.00 (draw 5.25, hold 11.24, 60 fps, gpu idle 31/31, miss 0/31, period 16.66)
```

Six phases, partitioning the loop between consecutive turns, the second
reported in its two parts, and what is left over:

* **pace** — the loop's own throttle: the invitation on Wayland, the wait for
  the display on X11, the loop's own spacing where nothing invites, the
  late-latch hold. In a tearing mode it is a rebuild's pacing and the frame
  cap, where one is set, and otherwise nothing.
* **wait** — blocked on the device. Every device wait the frame takes before it
  records, which on Vulkan is three: `vkWaitForFences` on the frame slot,
  `vkAcquireNextImageKHR`, and the per-image fence before a re-record. (The
  present fence's wait, where the device has one, falls in `submit`: TODO *The
  library*.) **This is where the GPU's own time appears**, because it is where
  the CPU sits out work already submitted — and it is the number the instrument
  exists for, since a frame rate cannot distinguish a slow GPU from a slow
  anything else. That last device wait sits inside the re-record branch and must
  still be counted here rather than in `record`: a device wait reported as
  recording is the instrument saying the CPU was busy when it was in fact
  blocked, and it grows exactly the phase a GPU-bound reading should be
  shrinking.

  The line gives it in two parts, **fence** and **acquire**, because one
  figure for both could not tell a GPU behind from a presentation engine
  behind, and on schenker's weston that was the question. `fence` is the
  device's fences -- `App::device_block`, which every renderer sets: the
  slot's fence, and Vulkan's per-image one -- and `acquire` the rest: the
  swapchain image on Vulkan, the drawable on Metal and the frame-latency object
  on Direct3D 12. Lines from before the split read `wait`, the two summed.
* **record** — building the command buffer, and zero on every frame the
  recording cache serves.
* **submit** — handing it to the queue: `vkResetFences`, `vkQueueSubmit`, and
  the ack and frame request that ride on the present's commit.
* **present** — the present call itself.
* **rebuild** — making a swapchain, or the scene's target at another size,
  and, turns later, retiring the swapchain before it, spread over the window's
  frames like the rest. Zero where neither is made again. It has a column
  because without one a resize on a slow driver is a 28 ms frame whose five
  other parts sum to four.
* **other** — the frame less `pace`, `draw` and `rebuild`, never below
  zero: the loop's time outside every part, a turn that drew nothing or
  the wait for the next size. Named for the same reason as `rebuild`, so
  that parts which do not add up to the frame say how far they fall short.

**The same figures as totals: `fnl_frame_stats()`.** The line is a
diagnostic -- text, averaged over a window that restarts at every rest, and
only while `frame_times` was asked for at init. A caller measuring itself
wants numbers it can subtract across exactly the span it measures, so the
loop also keeps running totals (`FnlFrameStats`, microseconds), counted at
the same sites from the first `fnl_set_frame_stats(true)` on and never
reset, copied out under `App::lock` once a drawn frame. Every clock read the
two need is gated on one flag set at the top of each turn, `App::timing`
(`frame_times` or the stats on), in the renderers too, so nothing is read
while both are off. Measured against the line on schenker over the same five
seconds, each phase's mean agrees within 0.01 ms on Xorg and KMS and 0.2 ms on
weston, whose windows of half a second do not line up with the measure; and
with the totals on, the testbed's flat-out rate on Xorg is the same as without
them, 1403 to 1437 fps against 1436 to 1445.

**`submit` is separate from `record` because one number was answering both
questions, and it answered neither.** Measured together the pair reads
`0.08 ms` on a window that records nothing at all — so `record` named a floor
that no amount of recording less could remove, and the 0.135 ms an actual
re-record costs was three quarters of a figure that never went to zero. Apart,
an idle window reads `record 0.00 submit 0.09` and a moving one `record 0.14
submit 0.09`: what the recording cache is worth, stated, and what a submit
costs whatever it is serving. The split needs no third clock read — `submit` is
the rest of the span `late_cost` is already measured over.

`hold` is not a phase of its own but a *part* of `pace`: the late-latch delay
currently in force, and zero in a tearing mode. It is reported because it is
otherwise the one figure in that mechanism with nothing to observe it by — a
delay doing its job and a delay doing nothing both look like a frame that
arrived on time.

Two counters, because the phases alone are ambiguous in exactly the ways that
matter.

**`gpu idle`** is how many frames arrived to find the device already drained. A
GPU that is genuinely busy and a GPU that finished long ago while the
presentation engine took its time are the same call blocking for the same
duration. It reads the status of the fence *this* frame is about to wait on —
the frame two back signals it — so it means "this frame will not have to wait
for the device", and it is a non-blocking read of a fence that is already there.
Sampling the *previous* slot's fence instead answers no whatever the device is
doing, since a pipelined renderer has that frame in flight by construction.
`idle 0/n` with a large `wait` is a GPU that really is taking that long;
`idle n/n` with a large `wait` is a present that will not retire.

**`miss`** is the counter `hold` cannot be read without: cycles missed over
frames measured. The hold buys freshness and the only thing it can cost is a
missed cycle. It is deliberately *not* the probe's own estimate — that exists
only on the frames the probe runs on, so it would vanish under
`--no-late-latch`, which is the floor the rest have to be read against. It needs
a signal quantised to the display, and the invitation is the only one it
reads, so it is `0/0` on every backend but Wayland: not measured, rather than
none missed. The present's own spacing does not substitute: a FIFO gap slides
smoothly instead of doubling once the queue is drained, so it would report no
misses and be wrong.

`draw` is the whole renderer call and `frame` the whole turn; the two gaps —
`draw` minus the four phases inside it, and `other` — are the loop's own
overhead, and reading as nearly nothing is what says the phases are drawn in the
right places. Summed and divided rather than smoothed, so the figure is a plain
mean over the reporting window.

Off by default: a diagnostic, not a metric.

**Whose instructions they are.** Counted with callgrind, which needs no
privilege where `perf` does, over 90 s of `fenestal-pace` (`fenestal-dev pace`
now) resizing X11 at 30 sizes a second, startup excluded (counters zeroed once
the window was up). `render_loop` is 83% of everything inclusive. Inside it,
`create_swapchain()` is 44% and `draw_frame()` 35%, both nearly all the
driver's -- the new swapchain for each size, and the submit. The library's
own recording is the remainder: the overlay's flush 6%, its text 2%, the
titlebar controls 3%, and the depth image, which each rebuild then made, 3%.
Nothing of the library's own is worth making faster for the CPU; what a resize
cost there was a swapchain per size (*A swapchain larger than the window* is
where that is avoided), and the frame budget is the GPU's and the compositor's
(`pace` above).

### The startup inventory, and `--gpu=<n>`

The inventory is logged once the renderer has picked, one line for each GPU of
that renderer, with the number the merged list gives it (`inventory_say()`; the
renderer named after the kind where the list spans several); and once the first
frame is up the whole list again, the other renderers' GPUs and the moves to
another kernel driver in it (`app_gpu_list_say()`):

```
GPU 1: AMD Radeon RX 590 GME (RADV POLARIS10) (discrete)
GPU 2: llvmpipe (LLVM 21.1.8, 256 bits) (software)
```

Only devices that can draw the window are listed -- that present to its surface,
or on KMS reach the output by the copy path -- because only those are indexable.
The type is printed rather than inferred from the name — a window rendering in
software has an explanation nobody would otherwise look for. Both the automatic
candidate and the indexed one come out of a single pass, so a machine with two
devices prints two lines whichever is asked for.

**NVK before Turing ranks after an integrated GPU.** On schenker (Clevo
P64: HD 630 beside a GTX 1050 Ti) under the live key, Mesa 26.2.4 offers
the NVIDIA GPU through NVK, which the ranking put first. Before Turing the
kernel has no GSP firmware to reclock with, so the GPU runs at its boot
clocks -- the testbed with its scene moving drew 24 fps there against 60 on
the HD 630 -- and NVK on that Pascal garbles every glyph for good after
maximize, fullscreen, back and restore: each glyph in its place and
colour, its texels shifted in blocks, as if the atlas were read with
another layout. The sequence was not the cause but its pauses: nouveau
runtime-suspends the discrete GPU after 5 s idle, and an optimal-tiling
image left in VRAM comes back from the resume with its texels in the
wrong places. `tools/probe/nvkatlas.c` shows it with nothing else -- an
image uploaded, 12 s idle, 261,090 of its 524,288 texels wrong -- and
never with `power/control` set to `on`, with 3 s idle, with
`NVK_DEBUG=gart`, or on the HD 630. The validation layer says nothing
over any of it. That is the kernel's (kernel 7.2.9; the report is drafted
in `docs/mesa-nvk-pascal.md`). `device_passed_over()` tells it by NVK's
own spelling, `(NVK GP107)`, and the PCI ID below Turing's 0x1e00, and
ranks such a device one below integrated, with a line saying so; a name
or an index still chooses it.

Chosen anyway, it keeps the glyph atlas out of VRAM
(`atlas_memory_type()`): the atlas is the one image of its own the library
uploads once and keeps, where every other is drawn each frame or lasts a move
(the cover). NVK allows the image all three of its memory types, and the atlas
goes in the first that is not `DEVICE_LOCAL`, system memory
(`HOST_VISIBLE|HOST_COHERENT|HOST_CACHED`). There the probe's image is whole
after 12 s and 20 s idle (`NVKATLAS_HOST=1`), and the testbed's keybindings
after 20 s differ from before in 0 pixels, against 5,392 of 61,200 with the
atlas in VRAM. Read over the bus it costs nothing measured: 4.05 ms a frame
uncapped against 4.02. Uploading again after a resume was the alternative, and
nothing in Vulkan says one happened. A device that allows the image no other
type keeps it in VRAM, with a warning. An image the caller made
(`fnl_image_create()`) is uploaded once as well and goes in VRAM all the same;
the caller's own Vulkan images are the caller's.

The resume costs time as well. The first event after an idle long enough
reaches the program in 1.86 s on that GPU, against 44 to 201 ms awake:
the frame that drains it waits for the GPU to power on. The harness waits
for it as for a checker tree, where a bare machine's discrete GPU is left
to runtime-suspend. Under weston it costs nothing more: weston presents
a frame drawn just before the GPU suspends within 40 ms of its fence.
`tools/probe/heldpresent.c` -- Mesa's WSI with nothing of the library,
the fence watched as a sync_file (a status query would itself wake the
GPU and read the fence's seqno) -- found so after the GPU suspended (3
rounds), after a swapchain made anew at another size (3), submitted the
moment `runtime_status` reads `suspending` (4, the acquire waiting 2.1 s
for the resume), and after a maximize or restore with the ack just before
the present (4), 165 ms at 1920x1080 being the copy to the HD 630 at
boot clocks; the fence signals within 2 ms of the submit each time. Run
again on Mesa 26.3.1, kernel 7.3.5 and weston 15 (2026-12-02), three rounds
after the GPU suspended: each frame presented 28 to 38 ms after its fence,
none held past the probe's 20 s, and none presented with its fence still
unseen -- the count the probe keeps for a frame weston would show before
NVK's fence had signalled.

Read once as weston holding such frames, and it was not. Weston rounds on
NVK lost the window after the restore from maximized (2026-10-16, "lost
the window at (640, 17)"), and a trace under `WAYLAND_DEBUG=client` showed
no `wl_pointer` event over 27 s of moves meant for the window, keys still
arriving, and two frames' `presented` 1.8 s after a key. Weston had two
outputs then, HDMI-A-1 right of the panel, and the harness's window sweep
went home by one -30000 move, which weston keeps on the output it began
on: once a row ran onto HDMI the pointer stayed there, and the probe's
own move into the window was the same single push. The sweep needed a
second row only because NVK, its GPU off, answered the first hit 1.86 s
late. The `presented` lines were Mesa's: the library asked for no
presentation feedback then, Mesa's WSI asks on a queue of its own that
only its own calls on the render thread dispatch, and `WAYLAND_DEBUG`
prints an event when it is dispatched -- so at the frame the key woke,
after the GPU's resume, and not when weston presented. Both failures and
the trace are that; the harness sweeps for no window now: it steers by the
window's own report of the pointer (`env_move_to()` in `tools/drive/env.c`). A
window lost on weston that is not this is `heldpresent`'s first
(`heldpresent-run`, `tools/probe/heldpresent_run.c`).

A number in `FNL_GPU` is a one-based index into that enumeration, which is
**not** the order `pick_device()` ranks them in (where a measured ranking is
kept, `FNL_GPU_RANK`, the index counts the ranked list instead) — the ranking
puts discrete ahead of integrated, and on a hybrid laptop the integrated GPU is
usually enumerated first. An index past the end warns and falls back rather than
failing to open a window: the caller asked for a different GPU, not for none.

The Vulkan side cannot rank a device before there is a surface to ask it
about, so the list does not exist until the window does: while
`fnl_init()` runs the log is the enumeration, and after it `fnl_gpu_count()` and
`fnl_gpu_name_at()` read it back.

The escape hatch matters more than the ranking. Which GPU a window should
present from is not a question this library can answer for its caller — a heavy
scene wants the fast device and will pay the cross-adapter present, a trivial
one wants the device that already owns the display.

**The index is not one device across programs, so there is a name.**
`NvOptimusEnablement` and `AmdPowerXpressRequestHighPerformance` are read
out of the **executable's** export table, so a library cannot carry them;
`testbed/main.c` has the two lines and no other program the build makes does.
Measured on a hybrid laptop (GTX 1050 Ti beside the HD 630 that drives the
panel, Windows 11, NVIDIA 582.78), what they move for a Vulkan program is
the *order*:

| program | exports | GPU 1 | GPU 2 | automatic |
|---|---|---|---|---|
| `fenestal-testbed` | yes | NVIDIA | Intel | NVIDIA |
| `fenestal-minimal`, `fenestal-pace` | no | Intel | NVIDIA | NVIDIA |

Eight starts of each gave the same order every time, with the validation
layer in front and with implicit layers off: it is the program and never
the start. The automatic choice is the discrete device either way, because
the ranking does not read the order. So the exports change nothing this
library decides and everything `--gpu=1` means, and an index copied from
one program's log to another's command line is the other device.

`FnlInitDesc::gpu_name` is the choice that holds: any part of the device's
name as the log prints it, ASCII letter case aside and with the vendors'
`(R)` and `(TM)` or without (`app_name_has()`), the first device that
carries it. A name nothing carries warns and falls back as an index past the
end does. With no name set the library reads `FNL_GPU` from the environment —
1 to 8 is an index, a number below 1 is warned of and ignored, anything else is
a name, so `1050` is a card and not the thousand-and-fiftieth — which is how a
program with no option for it is put on the other device, and how a round is.
The caller comes before the environment: a program that chose a device has a
reason the person starting it may not know.
The log says how it came out, `GPU in use: <name>` -- on Vulkan only where there
was a choice, on Direct3D 12 and Metal always.

On this desktop, whose second device is llvmpipe, `FNL_GPU=radeon` under
AddressSanitizer is the round as it always was, 74 checks on X11 and 53 on
Wayland with none failed. `FNL_GPU=llvmpipe` on X11 draws and passes
everything but the exit: 112 bytes in two blocks, allocated on llvmpipe's
own threads with no frame of this tree in the stack, which is that
driver's and not the choice's.

Direct3D 12 ranks as Vulkan does, the most capable first: its automatic
choice is the hardware adapter DXGI 1.6 ranks first for performance
(`EnumAdapterByGpuPreference`, *high performance*) -- the discrete GPU, or
the one Windows' graphics settings name for the program -- while its list,
and so a number in `FNL_GPU`, keeps `EnumAdapters1`'s order, the display's,
which puts the panel's integrated GPU first. Where DXGI has no such ranking
(before Windows 10 1803) the first hardware adapter is taken. On both
laptops `fenestal-pace` and `fenestal-minimal`, neither with the exports,
drew unforced on the NVIDIA GPU (the GTX 960M, the GTX 1050 Ti), where
`EnumAdapters1`'s first had put them on Intel.

**The pipeline cache is persisted, so shader compiles are paid once.** One
file a device, `fenestal.pipeline_cache-<uuid>` with the device's own
`pipelineCacheUUID`, named for the library rather than the caller: a driver
keys its entries by shader hash, so two Fenestal programs warm the same
cache, and a caller's own pipelines land in it through the interop. A
driver takes only a blob of its own UUID's, so one file for every device
held the last device's alone, and a window moved between NVK and NVIDIA's
driver (*Another kernel driver, with the window open*) began each build
cold and wrote the file at every move. It
lives in `$XDG_CACHE_HOME`, or `$HOME/.cache` where that is unset, and in
`%LOCALAPPDATA%` on Windows; with none of them set there is no file and
nothing else changes. It is written to a temporary file beside the target and
renamed over it, because another program shares the file and a reader must
find the old cache or the new one, never part of either. And it is not written
at all where the blob is the size that was loaded: a driver keeps an entry
for each pipeline it compiled, so a run that compiled nothing new has the size
it read, and leaves the file alone. Its bytes are no test of that: ANV lays
its entries out in another order each run, 2,198,143 bytes with a new hash at
each of six exits on schenker (2026-12-04), and compared so, the file was
written at every exit, 25 to 125 ms of it. The size and a hash are kept from
the read, rather than a copy of what can be megabytes, and the two say whether
another program saved the file meanwhile, which is merged in before the write
(`merge_cache_file()`), or this one's save would take it back out. Windows'
`rename()` replaces nothing, so there the target is removed first and a
reader may find none. What is read is bounded at 64 MiB
before the driver validates it: the file is only semi-trusted.

## The scene

### Render scale

The surface scale is the desktop's and covers the whole window. This is the
other one, and it is the caller's: **the scene may be rendered at fewer pixels
than the window has and stretched back over it.** The overlay is not — the
titlebar, the panels and the crosshair are drawn at the window's own resolution,
on top.

`fnl_set_scene_size_px()` sets it, which is why a resolution still means
something in fullscreen and maximized: the compositor owns the window there, so
the only thing left for a size to change is how many pixels the scene is shaded
with.

Two paths, picked on one test (`scene_resolve()`) — is a size pinned *and*
smaller than the presentable area, or an antialiasing mode in force?

* **No.** The scene is drawn straight into the swapchain across the presentable
  area. No offscreen image exists, nothing is sampled.
* **Yes.** A pass of its own renders into the scene image (`VK(a)->scene`) at
  that resolution -- the pin, or the area's own for a mode alone -- and the
  window's pass draws one triangle over the area with that image as its texture.
  The filter is a Catmull-Rom cubic (`blit.frag`) rather than a bilinear
  stretch: the sampler is still `VK_FILTER_LINEAR`, so the hardware
  decodes the `_SRGB` texels and interpolates in linear, and the sixteen texels
  cost nine fetches, the two middle weights of an axis being one bilinear tap;
  the negative lobe of the cubic is what a bilinear stretch rounds off. At 1:1
  -- an antialias mode at the scene's own size, where the fetch copies the image
  to the window -- the fraction is zero, the outer weights vanish and the
  result is the identity, so the shader takes the one tap for it.

  **What the cubic costs** (2026-11-22), the same method as the resolve's
  table in *Antialiasing*: the fetch is a per-output-pixel cost, so at a
  2560x1440 area it is a flat **+0.26 ms of GPU** whether the scene is native,
  pinned at half or at a quarter, and whether TAAU is on -- at native size the
  direct frame does not fetch at all (0.165 ms either way), while a TAAU frame
  there goes 0.576 to 0.829 ms; pinned at 1280x720 a direct frame goes 0.167 to
  0.427 and a TAAU one 0.249 to 0.514; pinned at 640x360, 0.143 to 0.401 and
  0.173 to 0.433. So the sixteen taps cost +0.26 ms over the one, which a mode
  at native size paid for a fetch that changes nothing. That figure is the
  sixteen-tap form's; the shader now takes nine fetches and one at 1:1, and
  measured so (2026-11-28, `x11-vulkan`, 2560x1380 presentable area, no
  antialiasing, the scene pinned, vsync off, three runs of ten at-rest GPU
  figures against a tree whose fetch is the one bilinear tap): **+0.06 ms** at
  half (0.12 to 0.18) and at a quarter (0.10 to 0.16). A separable
  row-then-column pass is six taps and a target of its own to write
  and read between them, so what it could reclaim is a third of 0.06 ms at the
  very most, and it is left out. At 1:1 the frame is the same as the bilinear
  fetch's to the bit: a 900x500 region read back with the scene frozen at
  native size under MLAA, FSAA and TAAU is identical in the two trees.

A pin larger than the area on either axis is **ignored, not fitted**: fitting it
means either distorting an aspect nobody asked to distort or picking a size
nobody chose. A pin *equal* to the area is native by another name — the
offscreen image and the fetch would both be identity — so `scene_pin_applies()`
refuses it, which is also the trap in benchmarking this: pinning the area's
exact size quietly measures the direct path twice.

The scene is scaled to fit, centred, aspect kept, so what is left over is the
render pass's own black clear showing as a bar on two sides. Keeping the aspect
is the app's to do precisely because the alternative was not: the other way to
put a 1280x720 signal on a 4K panel is to change the monitor's *mode*, and then
a mismatched aspect belongs to the monitor's own menu.

Changing the mode was considered and turned down. There is no Wayland protocol
for it, so it would be a compositor-specific side channel; on GNOME that means
`org.gnome.Mutter.DisplayConfig` over D-Bus, which is a dependency in a program
whose runtime dependencies are wayland-client and Vulkan, is GNOME-only, costs a
second of black screen each way, reflows every window on the monitor and does
not put them back, and has no revert timer if the process dies. What it would
have bought is scanning out 1280x720 with nothing for the compositor to do;
rendering small and scaling in-app keeps the buffer output-sized, which is what
keeps the surface eligible for direct scanout, and costs a fetch per screen
pixel instead — around 33 MB of writes at 4K.

### Antialiasing

Three modes, set with `fnl_set_antialias()`, and the difference between them
is the point of having all three. Each is built on the offscreen target, so
asking for one turns it on even at the window's own resolution — there has to
be an image to resolve into or to read.

Two calls tell before asking, and they are not the same question.
`fnl_offscreen_supported()` covers the render scale and the three modes
together: false means the renderer draws none of the four, which every one
here does, and it asks nothing of the device.
`fnl_max_samples()` is FSAA's further condition — 1 means this device offers no
sample count worth having, even where the target exists. A caller's control
for any of the three should be drawn dim rather than left to fail quietly.

**`FSAA` — multisampling.** The scene is rendered into a 4× multisampled colour
and depth pair and *resolved* into the image the rest of the frame reads. The
sample count is the best of 4× and 2× the device offers for both attachments at
once (`framebufferColorSampleCounts & framebufferDepthSampleCounts`); where it
offers neither, `fnl_max_samples()` reports 1 and asking for FSAA leaves the
window at `FNL_AA_NONE`.

The resolve is a subpass attachment, not a second pass: `pResolveAttachments`
names the single-sampled image and the hardware averages the samples as the pass
ends. The multisampled colour is never stored, so its store op is `DONT_CARE`
and it asks for transient, lazily allocated memory where the device has any.

Multisampling antialiases *primitive coverage* and nothing else: the rasterizer
takes several coverage samples per pixel, the fragment shader still runs once,
and the resolve averages what the triangle actually covered. That is why the
test pattern's star is drawn as **geometry** — 36 wedges, 216 vertices computed
from `gl_VertexIndex` with nothing bound — while the grid and the ramps are one
covering triangle and a fragment shader, and stay aliased under FSAA on purpose.
The contrast is the demonstration.

The resolve averages in **linear light**, which is worth knowing rather than
assuming: the scene image carries the surface's `_SRGB` format, and a resolve
averaging the stored bytes would be averaging encoded values — the classic way
multisampling comes out subtly wrong. Half coverage between the pattern's wedge
and gap lands where linear averaging predicts and nowhere near where sRGB
averaging would.

**`MLAA` — morphological, after the fact.** A pass at the scene's own resolution
reads the rendered image and writes another: it finds the stair-steps an edge
left behind, works out how much of each pixel the edge really covered, and
blends. It has no geometry and no coverage samples, so it works on everything in
the picture — including what a fragment shader drew, which multisampling cannot
touch.

At the scene's resolution and not the window's, deliberately: the filter looks
for steps in the scene's pixel grid, and run after the upscale it would be
reading a picture whose steps the stretch had already smeared.

Where it writes depends on whether there is an upscale at all. A scene pinned
smaller than its area is filtered in a pass of its own, into an image of its
own, ahead of the fetch that scales the result. A scene already the size of
the rectangle it lands on is filtered **straight into the window's pass**
(`mlaa_win_pipeline`, when `scene_mlaa_direct()` holds): an intermediate image
there would be fetched back texel for texel into the same format, a
full-resolution write and read that change nothing. So at native size MLAA
costs the filter and no second image.

That it changes nothing is measured and not only argued. The frozen frame
(`scene_time == 0`), taken out of the swapchain by Mesa's screenshot layer
from a build as it stands and from one with `scene_mlaa_direct()` made to
answer false, so that the same frame goes through the pass of its own: on X11
and on Wayland not one pixel differs outside the FPS readout, and both differ
from the unfiltered frame in the same fifteen thousand.

MLAA proper (Reshetov, 2009) is three passes with a precomputed area texture.
This is one pass that does the search directly — from each edge pixel it walks
along the edge in both directions until the edge stops, and takes the coverage
from where the pixel sits in that span. Same trapezoid area, computed rather
than stored, which is what FXAA's quality path does too.

What is lost against the three-pass version: the search is bounded at 12 steps,
the shapes at the ends are not classified, and diagonals get **nothing** — a 45°
edge steps every pixel, so every span is one pixel long and the weight
`clamp(0.5 - (0 + 0.5) / 1, 0, 0.5)` is exactly zero. The effect is graded
rather than a cliff, degrading monotonically from near-axis edges (where it is
*more* accurate than four coverage samples) to 45° (where it does nothing).
Closing that is SMAA's diagonal-pattern search, and it is a feature rather than
a fix.

**A span shorter than four is refused, and that rule is what makes the filter
safe to switch on.** The run's length is the only thing the coverage is derived
from, so a run of one carries no information and runs of two and three carry
almost none — yielding a quarter-strength blend chosen from noise. Where the
star's wedges converge, every span is two or three, and the result is speckle:
a *regular* staircase turned into an irregular one, which the eye reads as noise
where it read the regular one as a line. That is a loss even though the
individual pixels are closer to the truth. Four rather than three or five
because that is about where a staircase stops being visible as one.

An edge that never ends inside the search is left alone rather than blended flat
— a long unbroken step is a real feature of the picture.

`EDGE_THRESHOLD` is compared against **linear** luma, which makes it
perceptually lopsided: 0.045 of linear is an enormous step near black and a tiny
one near white, so the filter cannot see the pattern's dim grid lines and can
see its bright ones. FXAA and SMAA both threshold *relative* to the local
maximum with an absolute floor under it, and that is the change to make if the
filter is ever wanted on darker content. It is not made here because it changes
what the filter produces.

**TAAU — temporal upscaling.** The mode that makes a render scale worth having.
The scene is rasterised every frame at a subpixel offset that walks a fixed
Halton sequence -- `FnlDrawState::jitter_x`, reported to the caller as
`FnlFrame::jitter_x` because only the caller can put it in its projection -- and
a pass of its own resolves the frame against the frame before it, at the
scene's resolution and ahead of the fetch, as MLAA's does. Eight offsets is
where a 60 Hz accumulation has the detail back; the sequence is a table rather
than a running Halton because it is part of what the picture is, and a still
window keeps the image it converged on rather than gathering samples for ever.

The history is reprojected by the scene's motion -- `fnl_set_scene_motion_px()`,
in pixels of the scene, because the library never sees a camera and only the
caller can say how far the picture moved -- and then *clamped* to the range its
3x3 neighbourhood holds in this frame before it is mixed. The clamp is the
whole of the motion handling beyond the vector, and it is what still catches
what the vector gets wrong: moving content contributes what it left inside the
box and an edge the box cannot hold is dropped rather than smeared. So this is
temporal antialiasing that happens to sit at a smaller grid than the window,
with a reprojection of the history's lookup and not of the picture; it is not a
reprojecting upscale, and what moves fast is resolved at the scene's
resolution and no better.

**Where the scene's depth is kept**, the clamp has a second input: a
history sample whose *eye depth* is further from the pixel's own than
`TAAU_DEPTH_REJECT`, relative to it, is dropped as having moved across
a discontinuity. The eye depth is the reciprocal of the buffer's value,
which on a reverse-Z buffer is proportional to distance, so that the step
is one in metres; on the standard [0,1] depth the tree's own scenes use it
falls with distance and saturates far away, where the step is the coarser
one. The resolve writes the depth it compared against into a second colour
target beside its own, one a frame slot, which the next frame reads as the
depth history: half float (`R16_SFLOAT`, `R16_FLOAT`, `R16Float`), which
every device renders to and filters, and 2 bytes a pixel more for each of
the two slots. The colour's alpha would hold it for nothing and is rejected:
outside HDR it is eight bits, and a reverse-Z scene's depths all sit near
nought, where an eight-bit step is larger than the threshold and drops
nearly every history sample. Half float steps by some 1/2000 of a depth
down to 6e-5 and by under a third of the threshold at the 1e-5 the test
floors at. The colour's alpha is written 1, as the fetch writes it whatever
it reads. Every renderer keeps the depth for it: Vulkan stores it and leaves
it in the read-only layout its descriptor names, Direct3D 12 views it as an
SRV in the resolve's run, and Metal gives it `MTLTextureUsageShaderRead`. On
those two the depth was already an object a shader could read, so nothing
extra is allocated. On Vulkan it is otherwise a transient attachment --
stored by nothing, costing no memory -- so it is resident **only where
the mode is in force**: a size change builds the target resident when the
render thread's last draw says the mode is on, so a TAAU resize costs one
build and one drain; the first frame that wants the mode on a target built
without it rebuilds once, the one place this needs a drain; and a window
that never asks for the mode pays nothing. The single-sampled offscreen
pass exists twice for the same reason, differing only in whether the depth
is stored -- see *A pipeline per target*.

FSR 2's and DLSS's answer -- motion vectors, depth *and* a jittered projection
handed back by the caller, through an interop entry per renderer -- is the
feature; the depth, the jitter and one vector for the whole scene are here, and
a vector per pixel and the interop entry are what is still missing. The
library draws its own resolve from what is here (this section's TAAU); drawing a
*vendor* upscaler in its place is a caller's, through the per-renderer scene
seam (`fnl_vulkan_scene_cmd()` and its twins). MetalFX fits the Metal renderer
but wants a Mac this lab does not have (see *Never run on the hardware*), and
FSR 2 is the multi-session work TODO *After 1.0* scopes, behind the per-pixel
motion input both want and the compute shaders the tree has none of. DLSS's and
XeSS's upscalers are opaque vendor binaries, which the link invariant refuses.

Three of its consequences are frame-policy decisions and not details. The
jitter is in `FnlDrawState`, so a moving frame is *never* a cached recording
(*Recording*): the accumulation's whole input is new each frame. It
advances only while the scene moves, since a jitter that moved on a still frame
would be a draw state that always differs -- a window that never rests, which
*At rest* spends a whole section preventing. And while the scene moves the
history is mixed in only where `App::presents` moved by exactly one
(`app_taau_follows()`), so a pause whose frames were presented from their
recordings, a dropped present and a rebuilt device each start the accumulation
again rather than blending across the gap. The count does not move while nothing
is presented, so the turns a window is not seen in -- minimized, covered, left
uninvited -- are counted beside it (`app_frame_seq()`) and end the run as well;
a window at rest that is seen is not one of them, and goes on with the history
it had. A still scene's is mixed in whatever the count, since a window redrawn
for its figures would otherwise throw away the image it had converged on.

The resolve is two images, one a frame slot, and the pass writes its slot's
and mixes in the other's -- the frame before's result, which is what "follows"
means above. There is no copy into a history: the pass's external dependency
orders its write after every earlier read of the image (the fetch, and the next
frame's resolve) and a later read after the write, across submissions, since a
barrier's scope reaches the commands submitted before and after it on the
queue. A recording made under this mode is only reused in the slot it was made
in (`RendererState::img_slot`), because the sets name the images by slot --
nothing else in the renderer cares which slot a recording is submitted in --
and only at the history weight it baked (`img_taau_prev`). The
earlier design read a history per slot filled by a `vkCmdCopyImage`, which
meant a frame mixed in the result of the frame *two* before it against a motion
vector for one, and paid the copy measured below. The costs that follow were
taken with that copy. The Direct3D 12 and Metal resolves alternate two images
the same way, and copy nothing.

What it costs, measured (2026-11-22) in the conditions of the table below:
a pinned scene against a direct frame of the same pin, uncapped on `MAILBOX`,
motion off, the figure `frame.gpu_ms`'s p50 over an eight-second measure (the
benchmark record's own instrument, `tools/drive/bench_sweep.c`). The pin is
`--bench-scene-scale`, which holds the scene at the area divided by the
scale so the fetch upscales it -- the case this mode exists for. Two runs of
each RX 590 pair agreed to 0.01 ms.

On the AMD Radeon RX 590 GME (RADV POLARIS10) at a 2560x1440 area:

| scene | direct | TAAU | the resolve |
|---|---|---|---|
| native, 2560x1440 | 0.160 ms | 0.816 ms | +0.656 ms |
| pinned 1280x720 | 0.418 ms | 0.513 ms | +0.095 ms |
| pinned 640x360 | 0.403 ms | 0.433 ms | +0.030 ms |

Three things fall out. At native size the resolve is the whole cost -- +0.656
ms, about four times a direct frame -- because both the resolve and the fill
run at the window's own resolution and the fill is a full-resolution copy. At
a render scale that reverses: the direct frame is already the full-resolution
fetch, and the resolve, now at the scene's small size, adds **+0.095 ms at
half and +0.030 ms at a quarter**, a fraction of what it costs at native. So
the mode is cheapest exactly where it is worth having, which is what the
design expects of a pass that sits at the scene's resolution and a copy, ahead
of a fetch the unpinned case pays anyway. The re-record the accumulation
forces, read off the same records, is +0.008 ms of CPU a frame at native size.

On lavapipe the same method says what a software rasteriser pays for a
full-screen pass with sixteen taps: at 2560x1440 native the resolve is +203.5
ms (15.29 direct against 218.79 with TAAU), and pinned at half +19.5 ms
(130.79 against 150.32) -- the same shape, a hundredfold larger, and a figure
about software Vulkan rather than any GPU.

**The fill apart from the resolve** (2026-11-22): a second identical
`vkCmdCopyImage` added to `record_taau_copy`, both images already in TRANSFER
layouts so it changes nothing, and the delta against the one-copy build taken --
**0.097 ms of GPU at 2560x1440 and 0.033 at 1280x720**, two runs each agreeing.
So the resolve's +0.656 ms at native size is ~0.10 ms of history copy and ~0.55
of the full-screen pass, and its +0.095 at half is ~0.03 copy and ~0.065 pass:
the copy is a real share but the resolve dominates, which is the shape the
design expects of one full-screen pass and one copy.

**The depth comparison is free**, measured (2026-11-22) against the same pin
with `TAAU_DEPTH_REJECT` at nought -- which leaves the depth fetch and the
alpha write in place and turns off only the compare, so it prices the compare
and not the mode. Three runs each, interleaved so machine drift cannot pass for
a cost: at 1280x720 the reject at 0.02 read 0.512 ms and at nought 0.514 ms, a
0.002 ms difference in the wrong direction and inside the 0.496-0.515 spread of
one build alone. The comparison is a reciprocal and an absolute difference on
values the shader fetches anyway, and it does not register. The depth *fetch*
and the alpha *write* are another matter and are always paid under the mode --
they are inside the resolve's +0.095 ms at that pin above, not this figure.
Lavapipe, where the arithmetic is a hundredfold dearer, shows the same nothing
under a spread wider than any signal.

**Whether the depth rejection earns its keep** (2026-11-28). `demos/motion`
rebuilt with every figure a function of the frame count -- the cube turning
and the camera panning, a period of 128 frames and again of 512 (the second
at about the demo's own speed), the place in the loop and the jitter's index
written as white squares in the corner -- pinned at half the window under
TAAU, and read back through the MCP port: a frame is then the same frame in
every tree (1,372 repeated frames of one tree were identical in the window's
interior), and the references are the same sequence drawn at native size with
FSAA. Scored by the mean largest channel difference over a band of six pixels
round the cube's edge:

| `TAAU_DEPTH_REJECT` | period 128 | period 512 |
|---|---|---|
| 0 (no comparison) | 29.3 | 27.4 |
| 0.005 | 12.2 | 15.1 |
| 0.02 (the constant) | 13.5 | 17.4 |
| 0.1 | 29.3, to the bit | |
| the half-size scene stretched, no TAAU | 8.8 | 8.8 |
| native, no antialiasing | 3.9 | 4.0 |

Without the comparison the edge trails a dark band behind it, which is the
history of the background the cube has just left; at 0.02 the band is
mostly gone and a faint line remains; at 0.1 the comparison never fires on
this scene. The cube's faces are flat and every tree draws them alike, so
nothing here says what a tighter threshold costs on a surface at a grazing
angle, whose neighbouring pixels differ in depth by a good part of the figure:
0.005 reads cleaner on the cube and is not taken for that reason. The
constant stays at 0.02. What the table also says is that on content moving
this much TAAU's edges are no nearer the supersampled picture than a plain
stretch of the small scene is: the mode gathers detail in the interior and in
what holds still, and what moves is resolved at the scene's own resolution
(*the clamp*, above).

**What it looks like, on the demo** (2026-11-22): `demos/motion` at a scene
pinned to half the window (960x600 over 1920x1200), drifting under F2 with TAAU
toggled by F3, is **crisper with the mode on** than the plain bilinear stretch
of the small scene -- the cube's silhouette and face edges sharper, and holding
through the pan rather than smearing. The half-scale case is the one the mode is
for, and the demo applies `FnlFrame::jitter_x` to its projection, without
which the resolve would sample a jitter it does not need to undo and gather
nothing. The testbed's three scene files apply it too (the same subpixel
shift in their vertex stages' shared `ScenePush`), so the star there draws a
real TAAU picture.

**The star against MSAA and MLAA** (2026-11-22): the testbed's star with
`--freeze` -- the scene at a held pose while the library clock runs, so TAAU
gathers its jitter -- each mode set and its picture read back through the
portal, so all three frame the identical scene. FSAA and TAAU differ by a mean
1.9/255, FSAA and MLAA by 1.2/255, the difference at the edges alone. Over the
star disc TAAU has the fewest hard edge steps (3699 against FSAA's 5972 and
MLAA's 6266) and the most blended ones (6.0% against 4.5 and 4.6) -- the
smoothest edges, its thin rotating wedges cleaner than MLAA's, which show
stair-stepping at the tips. At a held 30 fps, where the star advances twice as
far per frame, TAAU stays clean as at 60 -- 2769 hard steps against 2411 and
6.3% blended against 5.9%, the small rise the bigger step predicts, with no
smearing or ghosting. One pose at native size on the RX 590.

On Direct3D 12 what has been measured is that it draws: the `win10` guest, on
WARP, wrote a `complete` record of 307 frames in 20 s (2026-11-22).

The resolve's order is the validation layer's business, and the layer is
silent on it (2026-11-22). An `asan` tree with Khronos' layer enabled in the
instance alone and sync and best-practices checks on, drawing the same moving
TAAU frames: 2395 frames on `x11-vulkan`, the record `complete`, and the log
holds no layer line. So the layout changes on either side of the fill the
history then had, and the write it made to the image the frame before wrote,
were each what those checks want. A round repeats the pick, not the layer's
silence under it: its antialiasing section (`round.c`) picks each of the box's
rows and reads the mode back from the state, and the TAAU frames under the layer
stay a measurement.

**What they cost.** AMD Radeon RX 590 GME (RADV POLARIS10), the Wayland build
at `--scale=2` — a 2584x1532 buffer over a 2560x1440 presentable area —
uncapped on `MAILBOX`, motion off, command buffer reused (`record 0.00`). The
mode and the pin are set through the public calls at start-up, the figure is
`--frame-times`' frames a second inverted, the median of the last six seconds
of an eight-second run, and every row was taken in one sitting, twice, the two
agreeing to within 0.01 ms:

| the scene is | ms/frame | on top of a direct frame |
|---|---|---|
| drawn straight into the window | 0.241 | — |
| into its own image and fetched back, 1:1 | 0.368 | +0.127 |
| multisampled 4× and resolved into it | 0.539 | +0.298 |
| filtered straight into the window's pass | 0.716 | +0.475 |
| filtered in a pass of its own, then fetched | 0.858 | +0.617 |
| held at 640x480, neither | 0.174 | −0.067 |
| held at 640x480, multisampled | 0.197 | −0.044 |
| held at 640x480, filtered | 0.230 | −0.011 |

The three modes are one setting with four values, so no row has two of them.
The 1:1 rows that go through the fetch are pinned a pixel short of the area,
2560x1439: an equal pin is refused (see *Render scale*) and would measure the
direct path twice. The fifth row is that pin with MLAA on, which is the only
way to put a full-size scene through the filter's own pass.

Four things fall out of that. The offscreen round trip is **not free** — a
full-resolution write the direct path never makes and a full-resolution bilinear
read after it — and at this size that is 53% on top of a direct frame before
either mode has done anything. Against that baseline multisampling costs +0.171
ms and the morphological filter +0.348 ms where it writes the window directly.
Filtering into an image of its own and fetching that back costs +0.490 ms
instead, so the direct route is worth 0.142 ms a frame at this size, which is
the copy it does not make. And the render scale is by a wide margin the most
effective of the three: either mode at 640x480 costs less than a direct frame
at full resolution, let alone the *unfiltered* offscreen path.

What is left on the table is inside `mlaa.frag`: the search takes two texture
fetches per step per direction (every one `textureLod` at level 0, since most
sit after an early return or in a loop, where an implicit derivative is
undefined), where FXAA's quality path samples the midpoint
between the two rows with a single bilinear tap and halves that. Not taken,
because it changes what the filter produces.

**The offscreen target is the one allocation a user gesture can make arbitrarily
large, so each part is built only when something asks for it, and degrades
rather than dies.** What comes with the size is the scene image, its depth and
their framebuffer — what every offscreen frame needs whatever the mode. The
multisampled pair, MLAA's image and TAAU's two are built by `scene_ensure_aa()`
the first time a frame wants them: at a 4K scene the pair and MLAA's are 276 MB
and 34 MB — the driver's own memory requirement for a 3840x2160 4× colour and
depth pair, 142.1 and 134.3 MB, and for one more colour image — and a window
that never picks a mode does not carry its images. The build runs on the render
thread ahead of the record decision, and bumps the record generation, because
whatever is cached was recorded without the new image. It needs no drain —
nothing recorded so far names an object that did not exist — but for Vulkan's
resident depth, above.

What is built stays until the target is replaced: by another resolution of
the scene, or by Vulkan's resident depth. Destroying is the half that needs
the window's frames drained, and a click on a control is not worth that, so a
mode left for another, or switched off under a pin, keeps its images.
Switched off with no pin the scene's resolution is native again, and the
whole target goes, with the drain.

A device that refuses the multisampled pair costs FSAA alone, one that
refuses MLAA's image costs MLAA alone, and one that refuses TAAU's images or a
depth it can read costs TAAU alone; the rest of the target stands. A
refusal of the scene image or its depth costs the whole target and the scene
is drawn straight into the window, which is the frame it would have drawn with
no mode on. Every refusal is one line through the log sink, and a refused
mode is remembered until the target is replaced, so a device with no room is
asked once per target rather than once per frame. The caller's request stands,
and a size that fits draws the mode again; at the size refused it is drawn as
none, and `fnl_antialias()`, `FNL_EVENT_ANTIALIAS`, the titlebar's box and the
testbed's status line say none, the whole target's refusal included. The
renderer answers for the mode each frame it draws (`app_aa_refused()`), and
that answer comes after the turn's state diff: the diff holds the event for a
newly asked mode, or a new size, to the turn the answer is in, or a mode
refused on the turn it was asked for would be reported on and then off. What
the frame got is also `FnlFrame::samples`, `scene_w_px` and `scene_h_px`, which
come of the objects. Run on 2026-12-03 on this desktop's X11, `gc`, through the
port with `scene-taau@1` and `scene-target@1` armed: the mode asked for and
refused at once posted no event, the state, the box (`No AA`) and the status
line read none, the log said the line once, and a resize brought `antialias
taau` back in all four; asked at one size and refused at the next, the event
was `antialias none`. MLAA at the window's own size builds no image
(`scene_mlaa_direct()`), so `scene-mlaa` wants a pinned scene, as above. The
same on schenker the same day, `gc`, alike on both: Direct3D 12 on the GTX
1050 Ti under Windows at 125 %, and Metal on the HD 630 under macOS.

### A pipeline per target

The scene's shaders are built once for each of the three places the scene can be
drawn — the window's pass, the offscreen pass, and the multisampled one. The
single-sampled offscreen pass is made twice, the same descriptor but for
whether the depth is stored: a frame whose mode does not read the depth
records into the one that does not store it, and the two are compatible with
the same pipelines because their attachments and dependencies are identical
— a change to either must change both. A
pipeline may only be bound inside a render pass *compatible* with the one it was
built against, and compatibility covers the sample count and — by the letter of
the spec, and as the validation layer enforces it — the subpass dependencies,
which the window's pass and the offscreen ones deliberately disagree on: the
offscreen passes have to order the fetch that follows them against the writes
they just made. Same shaders, same state, same cache entry; it costs a handle
apiece.

`FnlSceneTarget` is public for exactly this reason: a caller has to build one
pipeline per target at `on_gpu_created` time and index them by what `FnlFrame`
reports. Which one a frame uses is the library's to decide.

The scene's depth image is a single image, not one per swapchain image — the
scene is drawn once a frame into one target — so the clear at the head of its
pass aliases the writes at the tail of the last frame's. That needs the depth
*write* on both sides of its external dependency; leaving it out is a
`SYNC-HAZARD-WRITE-AFTER-WRITE` on the layout transition, once a frame.

The window's pass declares a dependency out as well, into the transfer
stage, although nothing in the frame samples what it draws. The copy path's
readback, and the snapshot ahead of a move, copy the image straight after
the pass (`record_readback()`), and without a dependency of its own the pass
gets the implicit one. That one's second scope is `BOTTOM_OF_PIPE`, which in
a second scope is no stage, so no barrier can chain on it and the copy is
not ordered after the pass's final layout change. Where the window is the
renderer's own images the readback's barrier changes no layout, so nothing
else orders the copy either, and the validation layer reports
`SYNC-HAZARD-READ-AFTER-WRITE` on it, once a frame. It was found by the asan
round on aspire's KMS with NVIDIA's own driver, the copy path there, and
was gone with the dependency (both of aspire's KMS drivers, 63 checks each,
no report). A present waits on the submit's semaphore, which the
dependency does not delay.

The swapchain's own depth attachment is likewise **one image for the whole
swapchain** (and for the next, *A swapchain larger than the window*), named by
every framebuffer, and it is the same arrangement that makes it safe: the
window's pass clears it and never stores it, so no frame reads what another
left, and the pass's external dependency names the depth stages and the depth
write on both sides, which orders each frame's clear after the last frame's
writes. One per swapchain image is the alternative, and it buys
nothing a cleared, never-stored attachment needs while costing the image count
in memory: a 2584x1532 image at `D32_SFLOAT` is 17,596,424 bytes by the driver's
own memory requirement — 16.8 MiB, a tenth more than the texels alone — so three
are 50.3 MiB against the one. It asks for transient memory where the device has
any. The per-frame clear is free: 0.2412 ms a frame against 0.2399 with the
load op flipped to `DONT_CARE`, three runs of each under the conditions of the
table in *Antialiasing*, and a difference inside their own spread — a
hierarchical-Z fast clear is what it should be.

### The scene as pixels, on a software device

On a software device the window's pass is the frame. lavapipe runs the
scene's fragment shader on the CPU, a pixel at a time, after clearing the
colour and the depth, and a scene that is a picture the program already has
pays that for every pixel of the window. The program measured is a
320x200 palette picture filtered to the window by an area filter. On fpbox
(a Celeron 847E, two cores at 1.1 GHz; FreeBSD 15.1, lavapipe with LLVM 19;
KMS's copy path at 2048x1152, 2026-12-12) its window pass took 160 ms. The
process held 193% of a core and showed about six frames a second against the
twelve its picture changes at.

**`FNL_TARGET_TRANSFER`: the scene is copied in.** A program that sets
`scene_transfer` (`FnlInitDesc`, `FnlWindowDesc`) is asked for this target
wherever it would otherwise be asked for `FNL_TARGET_DIRECT`: a software
device, SDR, no render scale and no antialiasing (`scene_transfer()` in
`frame.c`). Anywhere else nothing changes. Under it, `on_record` gets the
window's image outside any pass, in `TRANSFER_DST_OPTIMAL`
(`fnl_vulkan_scene_image()`), and fills the scene's rectangle with
`vkCmdCopyBufferToImage`. The window's pass is then the loading one
(`render_pass_load`). It keeps what the copies left, clears only around the
scene's rectangle (`clear_around_scene()`), clears no depth, and draws the
overlay. On lavapipe a copy is the queue thread's `memcpy`, and a shader is
a fragment invocation on the rasteriser's threads. The program makes its
picture on the CPU in any case: it has the rows, and SIMD a shader has no
better use of. On fpbox the frame fell from 160 ms to 8 (the scene's copy
2.7 ms, the window 2.5, the readback 2.9), and CPU to 64%.

**An image that keeps what was copied.** A recording runs again unrecorded
until something moves (*Recording*), and a picture that changes between
frames would make every frame a new one. Where the images are ones no
present takes away (the copy path, `present_copy`), an image still holds,
inside the scene's rectangle, what its slot's last copies left there. The
exception is where the overlay drew over it since. `fnl_vulkan_scene_image()`
says so with `kept`, and the program then copies only what changed since
that slot was last made. The library cannot know what changed; the program
can, and on fpbox the scene's part of the frame fell from 2.7 ms to 0.37.

**The overlay's ink.** The overlay draws over the scene's rectangle: the
window's border along its edges, a menu, the help card, a fade. Those
pixels are not what the copies left. Each overlay call records the box it
can draw in (`overlay_ink()`; `App::ink`, at most `INK_BOXES`, 16, a box that
does not fit merged into the one it grows least). The boxes inside the
rectangle are the next recording of that image's "lost" ones
(`fnl_vulkan_scene_lost()`), which it copies again with what changed. One
bounding box was tried first. The border alone reached all four edges, so
nothing was ever kept. A box must be as large as the quad its shader grows.
`shape.vert` grows a stroke's by its radius, the falloff and a pixel. An ink
box short of that left 140 pixels of a capsule's edge stale on the
scanout after the help card closed, found by the check below.

A recording whose copies cover only part of what its overlay then draws
over cannot run twice: the second run would copy the scene under only part
of the overlay and draw the overlay again over the rest, blending it twice.
Such a recording is marked to run once (`xfer_once`), and the next frame
records afresh. Where the lost boxes cover the new ink, the recording stays
cached and runs as often as nothing moves.

**The copy path copies out only what changed.** The copy path reads each
frame into the buffer the display flips next (*The copy path's frames are
written where they are shown*): 9 MB a frame at 2048x1152, and once the scene was
cheap, half the process's CPU in `memcpy`. Each scanout buffer keeps a list
of what changed since it was last written (`scan_dmg`, at most
`SCAN_DMG_MAX`, 32, a rectangle that does not fit merged by least growth). To
it go, at each recording, the rectangles the program says changed
(`fnl_vulkan_scene_damage()`, none said being the whole rectangle) and the
overlay's ink of this recording and the one before. The readback copies
only those. A buffer the frame cannot vouch for is copied whole: a new
import, a new size, or a recording before which the program said nothing.
The readback fell from 2.9 ms to 0.37.

| fpbox, the copy path at 2048x1152 | CPU, one core = 100% |
|---|---|
| `FNL_TARGET_DIRECT`, the scene's shader | 193% |
| `FNL_TARGET_TRANSFER`, every pixel copied | 64% |
| and only the rows that changed, made and copied | 49% |
| and kept images, with the lost boxes | 39% |
| and the copy-out's damage | 25% |
| and the overlay kept outside the scene | 14% |
| and solid rectangles cleared | 9% |
| and no frames after a change that retired nothing (*At rest*) | 5.5% |
| and two images of its own, not the headless four (and the program's silent audio no longer mixed) | 4.6% |

The same timeline of play in each, 30 s after a 6 s warm-up; a second level
reads 193% before and 5.5% after. Drawn at 60 frames a second
(`--frame-times`), every picture, it was six. In play its picture changes
twelve times a second, and it presents 16.6 frames a second, where the
frames drawn after each change made that 39.7.

**The overlay, kept where it is the same.** With the scene cheap, the
window's pass was 2.4 ms of a 3.7 ms frame, and it was the overlay
rasterised again: by scissoring it to one region at a time, the titlebar
1.2 ms, the border inside the scene's rectangle 0.5 and the draws' own
cost 0.3 (the clears around the scene, 0.03). Outside the scene's
rectangle a kept image already holds its last recording's overlay, and
that is what a frame of play draws again. Under the transfer target with
no grab ring the overlay is therefore logged, not recorded (`ovl_ops`,
`OvlOp`), and recorded once it is whole (`vk_overlay_replay()`): its
commands, its instances, the clears around the scene, the framebuffer's
size and a counter bumped by every upload behind a handle it names (the
atlas, a caller's image: `ovl_gen`) are hashed, and where the image is kept
and its last submitted recording's hash is this one, the clears can be left
out, the scissor cut to the scene's rectangle and only the runs of
instances whose quads reach into it drawn. This needs the transfer itself
confined to the scene. A caller given the image may clear it whole, as may
our own black fallback, so both take the full replay. The pixel scene's
own copies stay inside the rectangle. A log that fills
(`OVL_OPS_MAX`, 256) records the rest as it comes and keeps nothing, and so
does a cover, which reads back the whole frame. An overlay that did not
change also adds no ink to the copy-out's damage (`same_ink` in
`frame_damage()`), and the readback fell from 0.44 ms to 0.16. The window's
pass fell to 1.1 ms.

**Solid rectangles as clears.** What remained inside the scene's rectangle
was the border: three 1-pixel rectangles, one instanced draw, 0.8 ms, where
the pass with nothing drawn in it is 0.4. lavapipe's draw is a pass of the
rasteriser over every tile the quads touch; its clear is a fill. The
rectangle pipeline writes without blending, so in the logged overlay a
rectangle on whole pixels is a `vkCmdClearAttachments` of its colour cut to
the scissor (`record_rects()`), one call a run of one colour, and the rest
are drawn in their order between them, the later still winning where two
overlap. The window's pass fell to 0.56 ms. A clear and a draw may round a
colour on a tie differently: the line colour, 0.30, is 76.5 in eight bits,
and lavapipe's clear stores 76 where its draw stored 77 -- both within
the format's precision, and every rectangle of the logged overlay goes the
same way, so no frame mixes them.

**Checked by comparing, not by eye.** A one-off grab of the scanout against
the program's capture cannot tell which copy is wrong, and the faults here
are intermittent. A debug build therefore compared three things at every
recording: the program's buffer against a fresh full filter, the image
against that buffer (copied back), and the scanout buffer against a full
readback of the image before its flip. The first found the program's own
fault: its picture's triple buffer started with its middle and its writer
on the same buffer, so the picture changed during the filter. The third
found the short ink box. After both fixes, the help card opened and closed
six times on two levels and a two-minute demo left 800 frames with no pixel
different (2026-12-13).
The kept overlay was checked the same way: where a recording could keep
it, the rows outside the scene's rectangle were compared with the same
image's last readback, the overlay recorded in full in one run and kept in
another, through the help card, the metrics panel and the pointer over the
titlebar's controls: 200 such frames of the last build, none different,
with the scanout and image checks above clean beside them (2026-12-13).

### What changed, on every target

The copy path's damage (*The scene as pixels, on a software device*) needs
nothing of the copy target but the program's word on its scene, and two
more things take a frame's change: KMS's copy path on any device -- a GPU
takes it for vsync off, HDR's statement, a squeezed mode and a move between
drivers, and NVIDIA's own images always -- and a present, as the regions
that changed (`VK_KHR_incremental_present`). In Mesa's
Wayland WSI those are the buffer's damage, which a compositor repaints
rather than the window, and in its X11 WSI the Present extension's update
area; a driver that ignores them loses nothing. So every recording works its
change out wherever one of them takes it (`RendererState::dmg_on`):

- **The scene.** What the program told (`fnl_vulkan_scene_damage()`), taken
  under `FNL_TARGET_DIRECT` as under the copy target: the scene is drawn
  into its rectangle on the window, pixel for pixel. An offscreen target's
  scene is filtered onto the window, so a pixel of it is not one of the
  window's, and its rectangle is taken whole; so is every scene whose
  program said nothing.
- **The overlay.** Its ink (`App::ink`), this recording's and the last's,
  unless the two overlays hash the same. Where the overlay is not logged
  (anything but the copy target with no grab ring), each command is noted
  as it is recorded (`vk_overlay_note()`) for the hash alone.
- **Nothing else.** The window's clear, the grab ring and HDR's encode of
  the window are the same at one extent.

The pixel scene reports the placement and filter it drew, not a second
reading of the caller's settings. For a shader, a row either side of the
software filter's taps counts too: float and double can put a boundary on
opposite sides of a source row. A staging buffer keeps its filtered rows
even when the destination needs a full copy.

A recording is told against the last one only where both made the scene
the same way (`rec_mode`: the target and the antialiasing). A copy and a
shader, or two filters, may round a pixel apart -- lavapipe's clear and
draw of one colour differ by one in eight bits (above) -- so a change of
way is a change of all of it.

Each scanout buffer gathers what changed since it was written, as before,
and so does the present (`pres_dmg`), from the last present that succeeded:
the rest of the image is what that present showed, since every recording
draws all of it. A present that resubmits a recording, or whose recording
changed nothing, names no regions, which the extension reads as the whole
image; so does the first present of a swapchain, one after a refused
present, and one whose change was not known.

Measured on fpbox (lavapipe, KMS's copy path on its own two images), with
hourglass, whose scene reports its damage under either target, and the
scanout check of *The scene as pixels* -- the scanout against a full
readback at every recording: under `FNL_TARGET_DIRECT`, forced, 211 of 211
recordings told their scene and 209 of 211 scanout copies took their
change alone, some twenty small rectangles where they took the frame, and
200 scanout frames were checked with no pixel different; under the copy
target 300 of each check, none different. The copy target's cost did not
move: 4.1, 4.3, 4.3% of a core against 4.1, 4.3, 4.0 before on one level,
4.8, 4.7, 4.8 against 4.9, 4.1, 4.6 on the other, alternated, 30 s each
(2026-12-13). What a compositor saves by the regions was not measured.

### The pixel scene

A program whose picture is made on the CPU -- an emulator, a software
renderer, a game of the DOS era drawn a byte a pixel -- had to write the
same four things on every renderer to show it: a buffer a slot, a shader
that reads it through the palette, a pipeline for each target, and, for
the software device, the CPU's make of the same picture copied in
(*The scene as pixels, on a software device*). hourglass, the program this
was taken from, carried some two thousand lines for that across Vulkan,
Direct3D 12 and Metal. `pixel_scene` (`FnlInitDesc`, `FnlWindowDesc`) is
those lines once, in the library: `fnl_pixels_present()` hands a picture
over, and the renderer's `pixels_record` draws it where `on_record` would
be called (`app_scene_record()`, `core/pixels.c`). A program's own
`on_record` is optional there and runs first: a picture handed over from
it is the one that frame draws, where one handed over from `on_overlay` --
which runs after the scene is recorded -- waits a frame. That frame is the
latency of a program that makes its picture in the frame's callbacks; one
that makes it on a thread of its own, as hourglass does, has at most the
frame it lands before. A picture handed over from another thread asks for a
frame; one handed over from the window's own `on_record` does not, since the
frame recording it draws it, and asking would draw a second frame of the
same picture each time. It moves the recording generation instead, on the
render thread that owns it and before this recording is stamped, so that
the recordings Vulkan keeps for the other swapchain images, which hold an
older picture, are made again before they are shown.

**Three frames, no waiting.** The picture comes from whatever thread the
program makes it on, and the render thread must not wait for a copy of a
megabyte, nor the program for a frame. The program's thread copies into a
spare frame under a lock of its own and swaps it with the pending one under
a lock held for two pointers; the render thread swaps the pending one with
its own under that lock. A picture handed over while the render thread draws
replaces the pending one, which is the latest-wins a game wants: a frame
never shows a picture older than the newest at its start.

**A buffer, not a texture.** The picture is a byte a pixel through a
palette, which no sampler decodes, and the sharp area filter reads up to
sixteen texels a side. So the region a slot draws from is the palette in
linear light, then the pixels packed four to a word, read by
`shaders/pixels.frag` as a storage buffer (a raw view bound as a root
descriptor on Direct3D 12, so the scene never switches descriptor heaps
under the overlay's; a buffer on Metal).
The filter reads every texel it takes once per scene pixel, which for a
picture larger than the GPU's caches is many reads of it a frame, so the
region is kept in the GPU's own memory where it has any. On Vulkan it is in
memory the host writes and the device holds where the device has such a
type with room (`DEVICE_LOCAL` with `HOST_VISIBLE`: a discrete GPU's BAR),
and in plain host memory where not. Direct3D 12 has no such heap before
the Agility SDK's `GPU_UPLOAD`, so on an adapter that is not UMA the upload
heap's region is copied into a default-heap buffer in the same recording
(`CopyBufferRegion`, then a transition to a shader resource); a UMA
adapter reads the upload heap. Metal's buffer is shared on unified memory
and managed elsewhere, `didModifyRange` sending what changed to the GPU.
What is written of a picture, everywhere, is what changed since the
picture the slot holds (`pixels_region_update()`): the palette where it
changed and one span of rows, the first that changed to the last, told
apart by the hashes made as the picture was handed over -- all of it for
a game that redraws every row, a few rows for a menu over a still scene,
where the largest picture is 64 MiB a slot to write across the bus.
RGBA8 is the same region with a word a pixel and the sRGB decode in the
palette's place. Each slot has its own, written in its own recording, as
`FnlFrame::slot` promises a caller (*Per-image instance buffers*); a
slot's buffer is made again where a larger picture wants more, and on
Vulkan its descriptor with it, which no recording in flight can still name.

**The filter is in linear light, and the CPU's is the shader's.** SHARP
is each scene pixel the area-weighted mean of the picture's pixels it
covers -- exactly the nearest at a whole scale, blended along pixel edges
otherwise, which is what keeps a 320x200 picture crisp at 1080 rows where
nearest leaves uneven rows. The CPU's make for `FNL_TARGET_TRANSFER`
(`pixels_soft_draw()`) is the same arithmetic separated: a table of taps for
each column and each row of the rectangle, a source row filtered across once
and kept in a ring while the rows that want it are made, and a row whose taps
are the row above's copied. It encodes through a table of 2^14 steps of
linear light, fine enough that the darkest sRGB steps land apart, so the
copy matches the shader to within an 8-bit step. Of a frame only the rows
whose source rows' hashes changed since the slot's buffer was made are made
again, and those bands are what is copied and reported as damage.

**Placement is the library's, so the pointer can be mapped back.** The fit
(`fnl_pixels_set_fit()`) and the shape it takes -- 4:3 for a 320x200
picture of its day -- are applied with `fnl_pixel_aspect()`, so a KMS mode
the monitor stretches still shows the shape meant. The rectangle drawn is
noted each frame, and `fnl_pixels_at()` maps a window point through the
presentable area into the picture's own pixels: the one thing a game cannot
work out for itself without knowing where the library put the picture.

Not yet measured: no round has run a pixel scene. The figures of *The
scene as pixels, on a software device* are hourglass's own make, of which
this is a port; the library's want measuring on fpbox before they are
quoted for it.

### Colour

Overlay colours are authored in sRGB, named by an enum in `app.h`, and converted
once into `App::pal` by `app_palette_init()` as soon as the surface format is
resolved. When the target holds **linear light** (`linear_target`: an `_SRGB`
format, whose hardware encodes on write, or a float one, which holds what the
shader wrote) the palette is linearised first; on a UNORM surface it passes
through unchanged. The linearised palette is also multiplied by the target's
unit for SDR white (`FnlOutputColor::sdr_scale`), which is 1.0 on every output
but a scRGB one. A caller's colours do not come through the palette at all —
they arrive as `FnlColor` per call and are converted by `api_overlay.c`, and
memoised against the blend space and the unit together.

The surface format is chosen by **preference order** rather than by one name.
Asking only for `B8G8R8A8_SRGB` while the `linear_target` test recognises three
different `_SRGB` formats means a surface offering one of the other two, and no
BGRA, falls back to `formats[0]` and quietly takes the UNORM path — palette
unlinearised, text shader compensating for a blend space it is not in,
everything a shade off.

`testbed/shaders/scene.frag` linearises the colour it authors
**unconditionally**, each where it is chosen, composites in linear, and encodes
on the way out only when the hardware is not going to:

```glsl
vec3 c = lin(vec3(0.055));                              /* always */
...
out_color = vec4(pc.srgb != 0u ? c : enc(c), 1.0);
```

The obvious arrangement is the other one — linearise only when the surface will
re-encode. For a scene that *generates* every colour it draws the two are
exactly equivalent, because `enc(lin(c)) == c`. They stop being equivalent the
moment the scene **samples** anything: a sampler on an `_SRGB` image applies the
EOTF whatever the swapchain is, so `texture()` hands back linear light on both
paths, and the input-conditional rule would then composite linear samples
against sRGB-encoded generated colour. sRGB 0.5 is linear 0.214, and treating
0.214 as already encoded puts about a fifth of the light on the panel.

The reason to write it the correct way round while it makes no difference is
that the other way is a trap with no tripwire: it passes every check this
project has for as long as the scene stays procedural, and springs silently for
whoever adds the first texture. `blit.frag`, `mlaa.frag` and `taau.frag` need
nothing either way — they work in linear on an `_SRGB` surface and in encoded
values on a UNORM one. The scene's output is the only boundary that moves:
`scene.frag`'s, and the star's one shade, which `star.vert` converts the same
way once a vertex.

#### HDR: three spaces, one linear target

An HDR output is asked for and stepped down. `FnlInitDesc::want_color` names
one (`FNL_COLOR_EXTENDED_LINEAR` or `FNL_COLOR_PQ`); `FNL_COLOR` in the
environment names one and it is taken or the window fails; a renderer grants
the space its output offers, another HDR space where that is the one it has,
and SDR where it has none. `FnlFrame::color` and `fnl_output_color()` say what
was granted, and a move to another is `FNL_EVENT_COLOR`. The frame's copy of
it is latched where the palette is converted, and again at each swapchain
rebuild: a first swapchain is the build's own, so the first frames are
recorded before any rebuild has happened and a report left to the rebuild
alone would be zero — a scene multiplying by `sdr_scale` draws black until
the window is resized.

What every HDR path shares is that **the scene's target holds linear light** —
`linear_target`, the same flag an `_SRGB` surface sets — so a shader writes
linear values with no encoding of its own, as under SDR. Two figures come with
it (`FnlOutputColor`):

- `sdr_scale`, the multiple of SDR white that the target's own 1.0 is. It is
  1.0 wherever the target's white *is* SDR white — the sRGB path, macOS's
  extended range, the linear image a PQ output is composited in — and sdr
  white / 80 on a scRGB swapchain, whose 1.0 is 80 nits by definition. The
  library multiplies its palette and every `FnlColor` by it, and a scene's
  shader multiplies its output: it is what makes the API's unit — SDR white,
  the 1.0 a colour picker gives — mean the same thing on every output.
- `peak`, how many times SDR white the output can show, 1.0 on SDR. A scene
  tone-maps to it, or lets what is above clip.

**A target is only blended into where blending there is blending in linear
light.** sRGB's 8-bit and a float format are; PQ's code values are not, since
a composite in ST 2084 darkens every edge, so PQ exists only in the last pass,
which reads a linear image and writes the swapchain. That one rule decides
each platform's shape:

| output | the window's target | presentation |
|---|---|---|
| SDR | the swapchain, `_SRGB` 8-bit | none; the window's pass presents it |
| scRGB, Direct3D 12 | the swapchain, `R16G16B16A16_FLOAT` | the system's; no pass of ours |
| extended range, Metal | the drawable, `RGBA16Float` | the layer's EDR; no pass of ours |
| PQ, Vulkan | `present[]`, `R16G16B16A16_SFLOAT` | `encode.frag`: BT.2020, ST 2084 |
| PQ, KMS | `present[]`, `R16G16B16A16_SFLOAT` | `encode.frag`, then the copy path's `XRGB2101010` scanout |

So Direct3D 12 and Metal draw straight into the swapchain as SDR does, and only
the formats and the layer's colour space change; Vulkan's window pass writes
an image per swapchain image and a final pass encodes it. The encode pass
loads with `DONT_CARE`: its covering triangle writes every pixel a full
viewport names, so clearing the attachment first is a full-resolution write,
a frame's worth of bandwidth at 4K, that nothing reads. Under PQ the overlay
is drawn into that linear image with the scene — the same palette, the same
text shader, the same blends — and `encode.frag` is the one place ST 2084
exists. `VK_EXT_swapchain_colorspace` must be enabled for a Vulkan surface to
list PQ at all; the peak a PQ output is tone-mapped against is BT.2408's
203-nit graphics white into a 1000-nit master where the surface says nothing
of the panel, and the panel's own where a backend can read it — KMS publishes
its EDID's figure before the renderer settles, and writes the same one into
the connector's metadata. In every case the pipelines a caller builds are the
ones the scene layout reports — an `_SRGB` format where the hardware encodes,
a float one where it does not — and the shader's rule is the SDR one: write
linear light, and read `FnlFrame::color` for how far it may go.

Where it is not: X11 has no colour-management protocol, so a compositor
treats the window as sRGB; a surfaceless window no backend vouches for has
none either. On KMS it is there where the connector's EDID carries
the HDR static metadata block and the connector has `HDR_OUTPUT_METADATA`:
`VkBridge::display_hdr` is the backend answering, the renderer takes the copy
path and the pair it chooses itself, and the backend scans the readback out
in `XRGB2101010` with the connector told BT.2020, PQ and the peak (*KMS: no
window server*). Wayland has it only where the compositor's colour management
reaches Vulkan's WSI (Mesa's). The veil's snapshot is 8-bit and is
declined under HDR, so a move fades through black. What a display's HDR
state does mid-run — the user's switch in Windows' settings — is not
followed until the device is rebuilt. What is owed is in `TODO.md`.

The testbed's continuous ramp shows it (*The test pattern*).

### The test pattern

The scene has to draw *something* or none of the above is visible.
`testbed/shaders/scene.frag` is laid out in **scene pixels**, so what
is on screen is what the upscale made of it:

| | shows |
|---|---|
| one-pixel grid every 32, brighter every 128 | the filter, and the pixel grid itself |
| 36-wedge star, as geometry | where a resampler fails first, and the only thing FSAA can touch |
| a bar sweeping across, while the scene moves | tearing and pacing |
| grey ramp, 16-step ramp, six primaries at two levels | banding, and the transfer function |
| the continuous ramp's last quarter, on HDR | the output's headroom: it climbs above SDR white to the peak, and clamps on an SDR output |
| two-pixel border at the scene's edge | the scene's rectangle, so letterboxing is visible as a gap |

A second window may draw another picture instead, the demos' lit cube
(`other_scene()`), so that two windows do not show one pattern twice.

It **moves** by default and `F2` stops it. A still window is the one whose
draw state does not change, so it re-records nothing and comes to rest (*At
rest*); the animation clock lives in `FnlDrawState`, so stopping it is what
restores that comparison and starting it is what breaks it. `scene_time == 0`
is the one instant reproducible across runs and machines, which is what makes a
captured frame something a later capture can be compared against -- `F2` stops
the clock there.

## Audio

A game needs sound beside its window, and each system has one service worth
having: PipeWire on Linux and FreeBSD, WASAPI on Windows, Core Audio on
macOS. `fnl_audio_open()` (`src/audio/`) opens an output stream on the one
the system has, filled from a callback on the service's own thread. The
layer is the program's, not a window's: it needs no `FnlApp`, and a
program with two windows has one stream.

**Opened at run time, as every runtime not the system's.** PipeWire's
client library is opened by `fnl_lib_open()` and its entries taken by name,
and its structures and the format's pod are declared here, their
layout checked against PipeWire 1.6's headers (`pipewire.c`): nothing of
PipeWire's is on the link line or needed at build time, and a machine
without it opens the null stream. WASAPI's `ole32` and `avrt` are opened
the same way, so the Windows link line stays the one *Invariants* lists;
Core Audio's two frameworks are `dlopen`ed by path, since the macOS link
line is AppKit, QuartzCore and Metal alone.

**Pull, from the service's thread.** The callback is called with the
frames the service asks for, on PipeWire's real-time process thread
(`PW_STREAM_FLAG_RT_PROCESS`), on a thread of ours that WASAPI's event wakes
under MMCSS's "Pro Audio", and on Core Audio's render thread: no queue and
no second thread between the program's samples and the device, which is
the latency a game hears. The cost is the callback's rules -- no lock, no
allocation, no wait -- stated in the header. `skipped` is the frames the
service played as silence since the last call (an underrun, a device that
went), so a program that keeps time by the stream does not drift.

**Queued no deeper than two periods.** Every frame waiting ahead of the
device is heard that much later, so no backend fills more than it is
asked: PipeWire's process callback fills what the cycle requests, or a
period, never the buffer's whole size; Core Audio's render callback is
asked for one I/O buffer, set from the period wanted in the device's own
frames and within its range; WASAPI's buffer, which the engine may make
larger than asked, is filled on each event to two of the larger of the
engine's period and the program's -- one playing, one ready -- and not to
its end. A period below the engine's default of about 10 ms is Windows
10's `IAudioClient3`: asked where the program wants one and the stream is
at the engine's rate, since the engine resamples at its default period
alone, rounded to the engine's unit and held to the driver's range, the
period then read back, since another client may hold the engine at its
own. Refused, the stream is opened at the default period as before
(`FNL_FAULT=wasapi-no-short-period`).

**The null stream.** Where there is no service -- a console with no
PipeWire, a machine with no output -- the stream opens anyway, on a thread
of ours that keeps the same time and calls the callback with no buffer.
Closing wakes that thread rather than waiting out the requested period.
A game's clock that follows the stream keeps running, which is what a
silent machine wants; `no_fallback` asks for the failure instead. A WASAPI
device that goes away mid-stream is the same: the clock goes on for half a
second at a time while the default device is looked for again. PipeWire
and Core Audio move a stream to the next device themselves, but while no
output is left at all -- or the service itself has gone -- they call
nothing, and a clock that follows the stream would wait with them. A watch
thread per stream on those two (`audio.c`) sees the calls stop -- none for
a quarter of a second, or four periods, or a second after the open -- and
calls the callback as the null stream does, the gap since the last call
less the frames that call filled, reported as `skipped` until the service
calls again. The two never fill at once: each takes a turn by an atomic
counter, a turn taken only from 0,
and the service's real-time thread never waits for it -- a period it finds
the watch in is played as silence. The watch sleeps on its condition
between looks, four a second while the service calls.

**Mono and stereo only, at the rate asked.** Each service converts rate and
format for a shared-mode client, so the stream is opened at what the program
asked for, and the device's own figures stay the service's business. Mono is
spread to both channels by the library rather than asked of the service:
WASAPI's shared mode has no mono mix format, and Core Audio's default
unit plays one channel on the left alone (`audio.h`).

Not yet measured: no round opens a stream, and the latencies each service
reports are untried on the lab's machines.

## Text

The overlay is set in Ubuntu Sans Mono, with Ubuntu Sans baked alongside it for
UI chrome. `tools/mkfont` runs FreeType **during the build** and bakes coverage
atlases — one per surface scale in its `SCALES` table, each rasterised at that
scale's true ppem. The atlases go into `.rodata` as a binary blob via an
`.incbin` stub (C in the MSVC and macOS trees); the program picks the atlas
nearest the scale in force, uploads that one, and places quads. Nothing is
rasterised at run time and FreeType is not linked into the executable.

### Why one atlas per scale

At a ten-pixel cap height a stem is about one pixel wide and a crossbar about
one pixel thick, so what reaches the eye is a handful of coverage values and the
result depends entirely on grid-fitting the outline before filling it. That is
only valid for the pixel grid it was computed for — a big atlas filtered down is
the thing that reads wrong.

The ladder is {120, 150, 160, 180, 200, 210, 240}: mutter's and Windows'
scales up to 200%. 210 is 175%, a standard rung on both, without which 200
would serve and leave a 175% window's glyphs a tenth of a point wide of the
pen steps the layout computes. 160 is the 4:3 some fractional-scale
desktops ask for.

The cost is a surface on a scale not in the table: the glyphs come from the
nearest atlas while the pen steps are computed at the real scale, so a line sits
very slightly loose in its column. Between two rungs that is a few per cent.

**Past the ends of the ladder the rule changes**, because there is no near rung
to be slightly wrong about: the 2.0 atlas asked to serve a 3.0 surface draws
every glyph at two thirds the size the layout steps at. Cap height, which should
measure 10 pixels at any scale, came out 8 at 2.5x, 7 at 3x and 5 at 4x. So
beyond either end the text appender (`text_resampled()`, asked by
`src/core/overlay.c`) scales the quad to the size the layout wants — soft
rather than crisp, and the right size, which is the one thing worth trading
crisp edges for.

Scaling the quad also switches the subpixel path off, by pushing a texel step of
zero. Its three samples are the pixel's three emitters only while one texel
really is a third of a pixel across; a scaled quad breaks that and the fringes
would colour the text rather than sharpen it. At a step of zero all three
samples fall on the middle texel, which is the grayscale answer already — the
filter's weighted average of the three where ClearType ran, the unshifted
coverage where harmony did — so the shader's own arithmetic yields the
grayscale answer without a branch for it.

### Three details carry most of the quality

`tools/verifyfont` reproduces the bake and compares it texel by texel. The
two share the rasteriser — `tools/font_raster.h`, FreeType in and coverage
out, where they must agree to the bit — and nothing after it: where a cell
sits, which ranges a size carries and what borrows from what are worked out
twice, since a check that shared that arithmetic would prove nothing.

Every cell in the table is accounted for as one of four things — compared,
blank, absent by design, or failed — and the check fails on a glyph a size is
baked for that FreeType cannot load or render, on a glyph index no code point
reaches, and when the four do not add up to the table or nothing was compared
at all: a check that compared nothing has not passed. On the six-rung bake —
the one before 175% joined the ladder — it reads `29178 cells: 21666
compared, 96 blank, 7416 absent by design, 0 failed`; the seventh rung makes the
cells 34,041, and its line is owed a re-read. Where FreeType is built
without subpixel rendering -- its harmony path, `FT_Library_SetLcdFilter`
unimplemented -- an ASCII cell's ink can pass the monospace pen step by one
pixel; the check notes those cells rather than failing, since the bake still
matches the rasteriser bit for bit and the harmony bitmaps carry no filter
skirt to exclude. A check of its own walks the code
point index — which another check holds to the face — and fails if a code point
face 0 maps has neither a cell of its own nor one its size borrows, the
substitution these sets exist to prevent; on the same bake it reads `every code
point a face carries is drawn (21762 baked, 7416 borrowed, 0 substituted)`.

* **The outline is grid-aligned before it is filled.** The face's own hinting
  fits crossbars to a row but leaves vertical stems wherever the outline falls,
  so a one-pixel stem straddles two columns and reads as a grey smear. Shifting
  the outline left by the fraction its left edge sits above a pixel boundary
  takes the strongest stem column from 0.808 to 0.894 coverage. FreeType's
  autohinter snaps stems too and scores marginally better, but redraws the face
  6% heavier and 10% wider — enough to overflow the monospace pen step.
* **Coverage is never run through a transfer function.** It is a geometric area
  fraction, not a light level. On an `_SRGB` surface the hardware already blends
  in linear light, so the weight it wants is the coverage untouched; the UNORM
  fallback wants it *encoded* (`shaders/text.frag` derives why).
  What the shader does shape is the coverage itself, ahead of either: the ramp
  is narrowed and the stroke thinned (`CONTRAST`, `GAMMA`), since a correct ramp
  reads soft at a ten-pixel cap height.
* **Subpixel antialiasing** where the device offers `dualSrcBlend`. The atlas is
  rendered at `FT_RENDER_MODE_LCD` — three samples per pixel, one per emitter,
  through FreeType's FIR5 taps where its ClearType renderer is built and
  through its harmony shifts, which need no filter, where it is not — and the
  blend takes a separate weight per
  channel from a second fragment output. Without the feature the same shader
  compiles to a grayscale variant reading the middle of each pixel's three
  texels. `BGR` in `shaders/text.frag` is the one thing the program cannot
  detect: it is a property of the panel.

Two earlier attempts are worth naming so they are not re-proposed: a
signed-distance field, which cannot hold a one-pixel stem at an even weight or a
corner at all, and a hand-written scanline rasteriser with a vertical grid fit,
which came close enough to argue about and still read as a bitmap font.

### The blob

The atlases and the cell table are coded by `tools/font_codec.h` — one
definition shared by the tool that writes them, the tool that checks them, the
fuzz harness and the files that read them at run time (`text_atlas.c`,
`text_measure.c` and each renderer's atlas upload), because a format with two
implementations has two chances to be a different format. It is **LZ77 matches
and literals through an adaptive binary range coder**, in the LZMA style: a
match finder over a 64 KiB window, and every bit — match or literal, repeat
offset or new, each bit of a length, an offset or a byte — coded against one
adaptive probability, with a literal's chosen by the byte before it. A coverage
atlas is mostly nothing and what is left repeats: the same stem, bowl and serif
rasterised into hundreds of glyphs at one scale, and rows that repeat at one
distance. A run of zeros is a match at offset 1 with an overlapping copy, so
one format handles both.

Nothing may join the link line, so the coder is the project's own and small
enough to check by eye. What the alternatives make of the same 5,271,552 raw
atlas bytes — a measurement taken on an earlier, larger character set, which is
why its raw size is not the shipped one's:

| | coded | |
|---|---|---|
| the same matches packed into whole bytes (LZSS) | 1,424,799 | no entropy coding |
| zlib -9 | 1,340,097 | needs zlib |
| LZMA2 at the same 64 KiB window | 1,073,915 | needs liblzma |
| xz with a 1 MiB dictionary | 875,990 | needs liblzma |

An entropy-coded stage at an equal window is therefore worth about 350 KB and
a larger window about 200 KB more. The first is taken. The second is not: the
window is what the offset model and the encoder's working set are sized by.

What ships is 3,644,359 bytes of atlas for the seven scales, each
3072 texels wide, and 97,768 bytes of cell table beside it (2026-11-27,
`verifyfont` passing):

| scale | atlas | coded |
|---|---|---|
| 1.0 | 3072×546 | 317,542 |
| 1.25 | 3072×761 | 417,732 |
| 4/3 | 3072×872 | 450,090 |
| 1.5 | 3072×1051 | 521,260 |
| 5/3 | 3072×1255 | 590,049 |
| 1.75 | 3072×1359 | 620,642 |
| 2.0 | 3072×1759 | 727,044 |

That is 23,356,416 raw atlas bytes, coded to 16% of them overall and 13% at
2.0: a fuller atlas repeats more, so the wider set costs less per glyph than
its area alone would say. Before 175% (210) joined the ladder the six scales
were 3,023,717 bytes coded of 19,181,568 raw, and 83,183 of cell table; the
decode time has not been taken again. The shelf is 3072 texels wide so that no
atlas is taller than it is wide — 4096 is the smallest `maxImageDimension2D` a
Vulkan device may offer — and `mkfont` fails the bake rather than make one past
it.

**The decode time is the price, and it is several times what a byte-packed
codec costs.** Measured on the narrower bake, standalone on this machine, best
of five at `gcc -O2`, the decoder ran at about 19 MB/s at every scale, where
packing the same matches into whole bytes decoded in 0.49 ms at 1.0 up to
1.59 ms at 2.0. A range coder pays for every bit it produces, and the entropy
stage buys about half a megabyte of every binary that links the library with
it. The trade is taken because the cost is paid per atlas and only when the
scale changes — one atlas is live at a time — and a scale change already
rebuilds the image and waits out the window's frames. At that rate the 2.0
atlas's 727,044 bytes decode in about 38 ms. With the blob in it, the 0.5.0
`libfenestal.so` was 1,200,592 bytes on X11 and 1,267,328 on Wayland, and
`libfenestal.dll` 1,262,489; the wider bake, of six scales, put the Linux
release tree's `libfenestal.so` at 4,042,544.

It expands into a **scratch block, not into the mapping**, and that is the one
rule mapped memory has: never read back from it. `find_memory_type()` takes the
first `HOST_VISIBLE|HOST_COHERENT` type, which is uncached — write-combining,
whether it is across the bus or in system memory — so linear writes stream and
reads are single uncached transactions. This codec reads: a match is a copy
from what has just been written, and a run is a match at offset 1, so most of
the output comes back through those reads. Decoding in place runs the whole
expansion at uncached-read speed, and the cost scales with the atlas. Timed
inside `build_atlas()` on the X11 build for the narrower bake, the median of
five start-ups at each `--scale`, with the decoder pointed at the mapped
staging memory for the one column and at a zeroed scratch block, then copied,
for the other, the mapping ran at 4.0 to 5.0 MB/s and the scratch column at
14 to 17 MB/s.

The scratch column is the standalone decode above with the allocation and the
copy on top. The mapping costs three and a half to four times that — less of
a multiple than a byte-packed decoder shows, whose own arithmetic is nearly
free, and more milliseconds.

Not only a startup cost. `text_set_scale()` comes back through `build_atlas()`
on every scale change that takes another atlas — a window dragged between
monitors of different density — and it runs on the render thread, behind a
drain of the window's frames, with the frame waiting on it: at those rates the
2.0 atlas costs about 170 ms of stall in place of 44. The decode is therefore
started ahead, on a thread of its own (`text_atlas_prefetch()`,
`src/core/text_atlas.c`): by `fnl_init()` once the backend has the scale,
beside the renderer's build, and by `swapchain_adopt()` ahead of the drain. The
renderer's build takes the bytes (`text_atlas_take()`), and decodes them itself
where the guess missed.

Asking `find_memory_type()` for `HOST_CACHED` instead is the other way round and
the wrong one: the type is not guaranteed to exist, it is the slower side for
the device's own read during the copy, and the same helper serves the instance
buffers, which are written and never read and want exactly the memory this one
does not.

The cell table goes through the same codec. It is a `GlyphCell` per (scale,
size, glyph), and only `TEXT_UI` has absent ones, all past its Latin set — 7,416
of 29,178 cells on the six-scale bake — because the other two sizes bake
everything their face carries. As a braced initialiser that bake's was 399 KB of
`.rodata` no compressor ever sees, and coded it was 81 KB; the seven scales make
them 465 and 95. `text_load_cells()` in `src/core/text_measure.c` decodes it
once at startup, before the window exists — the decoration layout measures the
title while handling the first configure.

### Three tables decide the cost

`SCALES` is every scale mutter's and Windows' ladders reach up to 2.0 — 1, 5/4,
4/3, 3/2, 5/3, 7/4, 2 — so every scale a compositor is likely to name in that
range is exact. Nothing above 2.0 is baked.

`FACE[]` says which typeface each size is cut from. `TEXT_BODY` and `TEXT_LARGE`
are the monospaced face: everything the overlay composes is tabular, and
monospace is what makes columns line up. `TEXT_UI` is Ubuntu Sans, for chrome
that is prose rather than data — the titlebar title and the words of the GPU
calibration's panel (`app_rank_draw()`).

Both faces share one atlas per scale, because one atlas is uploaded at a time
and text in either has to be drawable in the same frame. The sans face's cmap
turned out to be a strict subset of the mono's, so the code point index covers
both.

`SIZE_RANGES` is what each size is baked **for**, as inclusive code point
ranges, and it is where the megabytes are. `TEXT_BODY` and `TEXT_LARGE` carry a
pair over the whole code space, which says *every code point the face maps*:
the bake walks face 0's cmap and rasterises each of its 1,621 code points at
both sizes. `TEXT_UI` is baked for Latin and punctuation and borrows the rest
from `TEXT_BODY`.

* `TEXT_LARGE` is 1.5x the cap height and so 2.25x the atlas area per glyph,
  and it carries everything `TEXT_BODY` does. It is not only for the
  frame-rate readout: the API hands a caller three sizes, a caller may set any
  string in any of them, and a size baked for the characters the library
  itself sets in it draws U+FFFD for everyone else's text. Baking the set wide
  is what makes any size draw any covered string crisp and on its own grid;
  lending the glyph from another size's cell and scaling it was rejected,
  because it is soft at 1.5x and puts two grids on one line.
* `TEXT_BODY` draws strings nothing here authors — an output's name comes from
  the compositor, a GPU's from the driver, a panel's from the caller — so it
  too carries every code point the faces map: Latin, Greek, Cyrillic and the
  rest of what Ubuntu Sans Mono holds, Latin Ext-B, polytonic Greek and the
  box-drawing and braille blocks included. The 1,621 code points at the two
  sizes and every rung of the ladder are most of the raw atlas (23.36 MB over
  the seven rungs), `TEXT_LARGE`'s the larger part.
* `TEXT_UI` is baked for U+0000–017F, U+2000–218F and U+FFFD only — Latin,
  punctuation and the replacement character — and **borrows the rest**. Beside
  the calibration panel's own English, the one string the library sets in it
  is the window title, which is `FnlInitDesc::title` and therefore a caller's,
  in whatever script that caller writes. A code point `TEXT_UI` lacks and
  `TEXT_BODY` has is drawn, and measured, with `TEXT_BODY`'s cell:
  `FONT_SIZE_FALLBACK`, applied in `cell_at()` in `src/core/text_measure.c`,
  so the pen and the measure cannot take different cells. A Cyrillic or Greek
  title therefore comes out in the mono face rather than as a row of
  replacement characters — which is what narrowing the set costs without a
  fallback. Borrowing is legitimate only because the two sizes share a cell, a
  cap height and a line, so the borrowed glyph sits on the borrower's baseline
  at its height; `verifyfont` checks that, and that a fallback is one step and
  never a chain.

`U+FFFD` is in every set deliberately. A code point no bundled face maps at
all — CJK, an emoji, an arrow — has no glyph index, so `cell_for()` hands back
the replacement character's cell and it draws as `���`: visible at a glance
rather than silently blank. `verifyfont` checks that every absence is exactly
where a set says it should be, that every code point face 0 maps is drawn at
every size (its own cell or a lent one), and that **U+FFFD has ink at every
size**: Ubuntu Sans carries no U+FFFD at all, so what got baked for `TEXT_UI`
is FreeType's own missing-glyph box, and in a face where that box is blank
every substitution would draw nothing.

### Measuring

The layout takes its grid from the typeface — `text_advance()`,
`text_height()` and the line step, `FONT_LINE_PT` — rather than from a step
chosen by the overlay. All three are
derived at the bake and land in a small generated `font_metrics.h` that `app.h`
includes, so the decoration layout gets constants folded in rather than calls
into the text code; the bulky tables stay in `font_data.h`, which only the
files that read them include — `src/core/overlay.c`,
`src/core/text_measure.c`, `src/core/text_atlas.c` and each renderer's atlas
upload (`src/renderer/vulkan/text.c`, and the others' `overlay.c` or `.m`).

A proportional face has no per-size advance, so its cells carry one each and
`text_advance()` answers 0 for `TEXT_UI` rather than a plausible-looking number.
`text_width()` resolves each code point through the same `cell_at()` the pen's
`cell_for()` does — one substitution path, not two, the fallback size included
— so the measure and the drawing cannot disagree about where a proportional
string ends.

`text_width()` returns the width to **reserve**: the widest any baked scale
would draw the string, converted back to points. Taking the advances at 1.0 is
wrong, because the pen walks the advances baked at the scale in force and each
of those is one glyph's advance rounded to a whole pixel — a sum of rounded
advances is not the rounded sum, and it runs *long* at every scale. Reserving
the widest costs a few points of slack at the other scales, which is the right
way round: a layout figure too small is a collision, one too large is a gap.

The title's width is kept as `App::title_w`, an atomic, because both threads
ask for it — the hit test on the input thread and `draw_decorations()` on the
render one — and `text_width()` walks every baked scale rather than the one in
force, wherever its per-thread memo (`width_memo`) misses. It is the width of
the title the frame *latched*, not of the one last set: taken in `fnl_init()`
or `fnl_window_create()`, before the window's render thread exists, and again
by that thread whenever the latched title changes (`draw_state_update()`).
`fnl_set_title()` does not measure. Measured there, the width ran a frame
ahead of the string drawn, and a shorter title set from `on_record` drew the
longer old one through the controls laid out for the new.

There is deliberately **no measure in pixels**, and the obvious implementation
of one is wrong. Nothing needs it: every string the overlay positions by
measurement is monospaced, and the title is drawn at a fixed margin and only
ever asked whether it *fits*. If content ever does want one, the monospaced case
is the trap — the pen rounds each point position on its own, deliberately, so
summing the cells' advances is a different distance and drifts by 8 px over a
25-character string at 4/3 and 5/3. Convert the point-space width once instead,
which is the distance the pen is approximating. The proportional case is the
other way round: there the cells *are* what the pen steps by, so summing them is
exact.

### Licence

`fonts/ubuntu/` holds Ubuntu Sans 1.006 and Ubuntu Sans Mono 1.100, from
Canonical's own releases. They are under the Ubuntu Font Licence 1.0, which is
neither OSI-approved nor DFSG-free and which requires derivatives — including a
subset baked into a glyph atlas — to be renamed. Condition 1 requires the
licence and the notice to travel with every copy of the font software, which the
baked atlas is a modified version of, so both are assembled into `.rodata`
beside the atlas, printed by `--licence`, and reachable through
`fnl_font_notice()` and `fnl_font_licence()`. For a library "every
copy" means every binary somebody else ships, and a host that cannot get at the
text cannot satisfy a condition it has inherited.

The atlas is named in that notice: **Fenestal Glyphs Sans** and **Fenestal
Glyphs Mono**. Condition 2 renames a modified version by how far it departs --
(b) one "Substantially Changed" takes a name clear of the original's, (c) one
that is not keeps it with "derivative X" appended -- and a fixed-size coverage
subset with no outlines is easily told from the faces it came from, so (b) is
the condition it meets. The atlas carries no name field of its own, which made
"nothing to rename" a possible reading; a name stated in the notice that
travels with every copy settles the question on any reading, where that one
would have rested on an argument, and the licence ends for a broken condition.
"Baked from Ubuntu Sans" stays, as acknowledgement, which condition 3 allows;
nothing calls the atlas by either face's name.

The tree's own terms are `LICENSE`'s -- MIT for the code, CC BY 4.0 for the
documentation, CC0 for `demos/` and `examples/`, which are written to be copied
out -- and `THIRD_PARTY_NOTICES.md` lists what is in it and not its own, the
font first.

## Backend notes

### Wayland

Protocol stubs are generated from the vendored XML in `protocols/`: xdg-shell,
xdg-decoration, cursor-shape, viewporter, fractional-scale, pointer-constraints,
pointer-warp, relative-pointer, presentation-time and text-input. No
`wayland-protocols` package is needed.

The native Wayland window **cannot be captured** by an ordinary client: GNOME
answers `org.gnome.Shell.Screenshot` with `AccessDenied`, and X11 grabbers
cannot see a Wayland surface at all. Two ways round it, and they answer
different questions — the Mesa screenshot layer takes the image out of the
swapchain, which is what the client *produced*, and the Screenshot portal shows
what the compositor *made of it*. See `tools/drive/README.md`, *Capturing a
frame* and *Driving a window*.

**GNOME advertises every global the backend binds**, so on this desk the
branches for a missing one run only where forced (`FNL_FAULT=no-viewporter`,
`FNL_NO_INPUT_METHOD=1`): `connect_display()` refuses a compositor without
`wl_compositor` or `xdg_wm_base`, and every other global is optional, `wl_seat`
too (no seat, no input). weston is where they run — `wayland-vulkan-bare`, on
the bare machine's VT with no panel around it (`tools/drive/bare.c`). The
backend says once, at open, which optional globals were not bound
(`log_unbound_globals()`, whose list leaves out `wl_seat`, `wl_output` and
pointer-warp, and text-input where `FNL_NO_INPUT_METHOD` declined it), and is
silent where every one was. weston 14.0.2 on the thinkpad leaves four:

    not bound, so their fallbacks are in use: cursor-shape, xdg-decoration,
    fractional-scale, text-input-v3

So there the arrow is the compositor's own, decorations are client-side by
xdg-shell's default rather than by asking, the scale is the outputs'
integer one, and text is typed through the library's composer. The round
then was 42 checks with none failed and seven not applicable, and 45 with
`--capture` on one output -- 49 across two, below -- where
`weston-screenshooter` (allowed under `--debug`) showed the titlebar, its
absence in fullscreen and its return; `asan`, `tsan` and `gc` were 42
each, none failed, under the validation layer.

A 1280x720 window does not fit a 1366x768 panel with room around it:
weston opened it about ninety pixels down, its bottom edge below the
screen, and a press aimed at the bottom grab ring was clamped onto the scene and
captured the pointer. So the harness aims at no place of the screen on weston:
it steers by the window's own report of the pointer (`env_move_to()`), and drags
neither the window nor its ring there. Until it did, a round took the window in
to 1066x514 first (the 1066 x 548 below), by its title and the ring's corner: at
that width the middle of the bar is one of the controls, which are
right-aligned and of fixed width, and a press there works the control and
moves nothing.

**Across two outputs.** weston places each output right of the last, in
the order it enabled them -- the kernel's connector order -- and nothing
a client is told says where; its scene graph does, under `--debug`
(`weston-debug scene-graph`): on the thinkpad LVDS-1 at 0,0 and HDMI-A-1 at
1366,0. Every output is on, and weston opens a window on the pointer's output.
The corner takes more than one push: a motion that would end where no output is
leaves the pointer on the output it began on, clamped, so from the second output
a push up and left stops at that output's corner: the way there is up to
the shared top edge and then left in steps narrower than any output.
A move to the other monitor and back ran as on GNOME: the output's name and size
followed the window there and back, told by `FNL_EVENT_OUTPUT`. 49 checks with
`--capture` on the panel, 48 with the round on HDMI-A-1, none failed either way.
The harness reads no scene graph and moves no window between weston's outputs.

**A suspend needs nothing here either, on lavapipe.** `fenestal-pace
--draw` on weston, started detached as on X11, and the thinkpad put to
sleep for a minute (`rtcwake -m mem -s 60`, deep, the kernel's entry and
exit logged): its frame lines read one half-second window at 15 fps
across the sleep -- the clock is `CLOCK_MONOTONIC`, which stops while
the machine does, so the minute itself is not in any window -- and 60 fps
on either side, with no rebuild, nothing logged, and weston's picture
after it the window whole. weston restores its outputs and goes on
sending frame callbacks; the library is told nothing and needs nothing.
On a GPU, which can be lost and was not: *A suspend with a GPU, on aspire*.

**On schenker weston scans the window out, and a client drawing flat out
waits for it.** `fenestal-pace --draw --no-vsync`, release, 1280x720 on
the panel's weston, frames a second:

| | schenker | aspire |
|---|---|---|
| weston, Intel GPU alone | 3,798 | -- |
| weston, NVIDIA (GTX 1050 Ti / 960M) | 181 to 304 | 1,281 to 1,318 |
| the same, weston forced to compose (`WESTON_FORCE_RENDERER=1`) | 766 to 778 | -- |
| Xorg, NVIDIA, the same hand-over to Intel | 1,426 | 1,643 |

The software is the same on both: NVIDIA's own driver, 580.178.04, weston
15.0.1 with the same `weston.ini`, one 1920x1080 output, kernel 7.2.11
and Mesa 26.2.5 from the live key. Both hand over the same buffers by
linux-dmabuf (`WAYLAND_DEBUG=client`): linear, `AR24`, 1292x766, stride
5376. A schenker frame spent 3.0 ms in the acquire, 2.3 in the present
call and 0.01 on the device's fences; aspire's 0.08, 0.65 and 0.00 (the
frame line's `fence` and `acquire`, *Where the time actually goes*). The
GPU is never behind: the frame waits for its swapchain to have an image
back.

What differs is weston's plan for the window. On both it tries the
NVIDIA buffer on overlay plane 44 (`weston-debug drm-backend`). On aspire
the kernel's atomic test refuses it, so weston composes; on schenker the
test passes and the client's buffer is scanned out as it stands -- the
presentation feedback's flags read 15, `ZERO_COPY` among them, where
aspire's read 7. A buffer on the plane is held until the flip that
replaces it: one buffer a refresh came back 20 to 30 ms after its commit
on schenker (15 to 20 on aspire, from weston's composition), the rest
within 0.5 ms, and NVIDIA's swapchain, at five images there to aspire's
three, ran dry each refresh and waited; the commits came in bursts with
gaps of 10 ms and more. Forced to compose, schenker's acquire fell to
0.15 ms and the rate rose fourfold. The remaining gap to aspire is the
present call, 1.0 ms against 0.65, which is NVIDIA's own and was left
there. So a plane weston offers -- worth having at the refresh, a copy
saved -- costs a client drawing flat out; at 60 Hz it costs nothing. The
display decides, not the library or weston's configuration: Kaby Lake's
accepts the overlay and Skylake's does not.

Two things it was not. schenker's CPU sat near 900 MHz through it: HWP
reading a thread that mostly waits, a consequence -- no PROCHOT, power or
thermal limit set or logged (`MSR_CORE_PERF_LIMIT_REASONS`, the thermal
status registers), both machines ask HWP alike, and pinned to 3.1 GHz the
rate went only from 303 to 361. And the GTX 1050 Ti was 30 to 37% busy,
stepping down from P0 to P5, where the 960M ran at 87%: little work, not
too much.

**The geometry and the scale ride the present, beside the ack.** Both are
double-buffered state, applied by whichever commit comes next,
and the next commit is not always this frame's. They were sent at the top
of the turn, ahead of the acquire and the recording, and the ack only
before the present; on schenker's Intel GPU under weston 15 a restore
from maximized lost the connection with

    xdg_surface geometry (1280 x 754) does not match the configured
    maximized state (1920 x 1080)

-- the restored geometry had reached the commit of a frame still answering
the maximized configure. lavapipe never drew fast enough to put a commit in
the gap. So `app_surface_sync()` is called by the renderer immediately
before the present, after which only that present's commit can carry
them -- or, where the frames have a surface of their own (*Moving to another
GPU*), the window's own commit in the flush behind it; three rounds on that
device and weston, none failed.

**And the ack goes first when the window leaves for floating.** The same
error came back on the thinkpad under ThreadSanitizer, lavapipe on two
threads: the weston round lost the window at the restore in four runs of
seven, with

    xdg_surface geometry (1066 x 548) does not match the configured
    maximized state (1366 x 768)

`WAYLAND_DEBUG=client` showed no commit between the restored geometry and
the error. Mesa's present had committed twice the frame before -- the
buffer with `wp_commit_timer_v1.set_timestamp` and a FIFO barrier, then an
empty commit waiting on it -- and weston held the empty one back to the
next vblank. weston 15 keeps no xdg_surface state in a held content
update: `set_window_geometry` waits in `next_geometry` for whichever update
is applied next, `ack_configure` sets the acked state the moment it
arrives (`libweston/desktop/xdg-shell.c`), and the maximized check runs as
an update is applied. The vblank fell after the geometry and before the
ack had arrived -- `app_surface_sync()` also flushed between the two -- so
the update held back from an older frame was applied with the new
geometry against the maximized state.

Nothing in this library can see a held update coming, so the two requests
are ordered so that weston may apply one without the other: the ack first
when the new state is floating (any geometry goes), the geometry first
when entering maximized or fullscreen from floating (the old state allows
the new size), the ack first from maximized into fullscreen and the
geometry first back again (fullscreen only bounds the size). The flush
comes after both. Eight runs of that round on the thinkpad, none failed.

### X11: xcb, not Xlib

The render thread is the reason. Mesa's WSI blocks in a connection once a frame
to present, so a connection is live on that thread whatever this library does.
It gets one of its own (see *Frame pacing and the off-screen skip*) — which
settles where the events go, not the thread-safety: the two connections are
still opened, flushed and torn down across threads. libxcb is thread-safe by
construction. Xlib is thread-safe only after `XInitThreads()`, and a library
that must call that before its host's first Xlib call is a library that has to
be initialised before anything else in the process.

It is also the extension Mesa implements natively: `VK_KHR_xcb_surface`, with
the Xlib one a wrapper that fetches the same xcb connection back out of an
Xlib `Display`.

**Core protocol only.** Every extension library — `xcb-randr`, `xcb-xkb`,
`xcb-icccm`, `xcb-cursor` — would be one more entry on somebody else's link
line. Two things follow, and both are paid rather than avoided.

*The extension requests are hand-encoded* against `xcbext.h`, which is the
interface the generated bindings are themselves written against
(`x11_ext.c`): RandR's `QueryVersion`, `SelectInput`, `GetMonitors`,
`GetScreenResourcesCurrent` and `GetCrtcInfo`; XKB's `UseExtension`,
`SelectEvents`, `GetNames` and `PerClientFlags`; SYNC's counter, for
`_NET_WM_SYNC_REQUEST`; Present's `QueryVersion` and `SelectInput`,
with the Generic Event Extension's version its events need; and RENDER's five
for a caller's image as the cursor (*The pointer as an image*).
What makes that safe is that every one is *asked* and not assumed — a server
without the extension answers nothing, a server that dislikes the encoding
answers an error and no reply, and both come back as a NULL that switches the
feature off and leaves a documented fallback in place. The worst a mis-encoded
request can do is cost what it was for: the monitors, which the whole screen
then stands in for, their changes or their refresh rates; the keyboard's key
names, its layout changes or its detectable auto-repeat; the manager's wait for
a frame; a shown stamp and what waits on one; the caller's picture, where its
shape is shown instead. Two ICCCM structures, `WM_NORMAL_HINTS` and `WM_HINTS`,
are laid out by hand for the same reason, and they are arrays of `CARD32` in the
specification.

*The cursors come from the core cursor font.* Themed X cursors live in Xcursor
files that `libXcursor` or `xcb-cursor` reads. The shapes this window ever
shows, a caller's image aside — the arrow, the eight resize edges and the eight
more a caller can ask for — are cut from the font the server has carried since
1987, so the pointer over an edge or a caller's text field is the right shape in
the wrong theme. That is the one visible difference from the other backends, and
it is what bounds `FnlCursor`: see *The pointer's shape*. The font's glyphs are
fixed-size, so off 100% each is rendered, read back and scaled to the size the
surface scale asks for (*Scale*) rather than staying 16 pixels on a 2x desktop.

**The frame.** `_MOTIF_WM_HINTS` with its decorations field zeroed is the
borderless-window convention every window manager implements: it predates EWMH,
it is what GTK and Qt use for their own client-side decorations, and it removes
the manager's titlebar and border without removing the window from the taskbar,
the alt-tab list or the snap layout — which is what an override-redirect window
would have cost. The X11 spelling of `WM_NCCALCSIZE`, and it fails the same way
if the manager declines.

A press on a resize edge, or a drag on the caption past `DECO_DRAG_SLOP`, is
handed to the manager as `_NET_WM_MOVERESIZE`. That buys the manager's own drag,
snap and edge resistance, which is worth having and is not worth reimplementing.

Where there is no EWMH manager at all — `_NET_SUPPORTING_WM_CHECK` unset, which
is a bare X server — there is nobody to hand it to, and the backend runs the
move or resize itself, a `ConfigureWindow` for a motion event and a size at a
time (below); fullscreen and maximize likewise become a rectangle this side
computes. Unreachable on any desktop worth running this on, and driven on one
machine that is nothing else: `x11-vulkan-bare` (tools/drive/README.md *And X11
with nobody managing it*), a ThinkPad Edge with Debian 13, Xorg 21.1.16 on a
1366x768 panel and lavapipe. The round there is 62 checks, none failed: the
caption's drag, the bottom-right edge, fullscreen and maximize in both orders
and back, and the keyboard focus, which with nobody to give it is the server's
PointerRoot. Maximize and fullscreen share one saved rectangle, the window with
neither on, so the geometry after either changes is whichever is still on and
the rectangle comes back only when neither is; restored as soon as one went off,
a maximized window left fullscreen at its restored size. Every edge and
corner has been dragged there, two steps in and two out: the edges not
dragged hold, the dragged ones follow the pointer, and the width moves in
the steps below.

With a second monitor -- a Samsung at 1920x1080 on its HDMI, right of the
panel -- the round is 65 checks on the panel and 64 on the Samsung, none
failed, and the move between them runs both ways: the window crosses, its
output and its room follow, and both come back. A monitor on a bare server is
only gone when somebody switches its output off, and nobody does. Pulled with
the window on it, the output reads `disconnected` and keeps its mode, its
place and its RandR monitor, so the library keeps naming it and the window
stays on a screen nobody can see; plugged back in, the picture returns with
nothing re-set. Switched off with `xrandr --output HDMI-1 --off`, as a desktop
would on a pull, the monitor leaves the list, and a window on it would be on
no screen at all with nobody to move it. So the backend does what a manager
would (`bring_on_screen()`, after each re-read of the list): a window that
touches no monitor goes onto the primary, centred in its room and no larger
than it, and a fullscreen or maximized one becomes that monitor's rectangle,
with the rectangle saved for leaving the state brought along too. On the
thinkpad, the testbed on the Samsung and the Samsung switched off: the window
from (1686, 163) to (43, 7) on the panel at 1280x754, one
`FNL_EVENT_OUTPUT` naming `LVDS1`, one log line; fullscreen, from the
Samsung's 1920x1080 to the panel's 1366x768, still fullscreen.

**Keys are named by XKB's key names**, read with one hand-encoded
`XkbGetNames` (`x11_key_names_ask()`), and not by the evdev code plus 8
alone. A server whose keycodes are not evdev's numbers the same keys
otherwise, and every XKB keymap names each key by where it sits -- `<AC01>`,
`<UP>` -- whatever its keycode or the layout. The names are re-read after
any XKB keyboard event, by the next key. With the thinkpad's server switched
to xfree86's keycodes under a running testbed (`setxkbmap -keycodes
xfree86`), twelve keys sent by their xfree86 codes -- Up at 98, Home at 97,
the right Control, Alt and keypad Enter among them -- were each named right,
where the subtraction would have named 98 the keypad's divide; switched
back, the same keys by evdev's codes, likewise. A server without XKB has no
names and keeps the subtraction, as does a key no name of which is known.

**A suspend needs nothing here, on lavapipe.** The testbed drawing its moving
scene, started detached on the thinkpad, and the machine put to sleep for a
minute (`rtcwake -m mem -s 60`, deep): its frame lines read one window at 0
fps across the sleep, one at 14 and then 47-53 fps as before, with no
rebuild, no lost device and nothing logged, and the frame captured after is
whole. Nothing tells this backend of a resume and nothing had to. What it
cannot say is a GPU's: lavapipe has no device to lose. A program run inside
the harness's ssh session does not survive the sleep -- the link is reset
and takes the program with it -- so a sleep is tested on one started
detached.

**No invitation to pace on.** There is no `wl_surface.frame` and no waitable
swapchain object, and FIFO present does not survive a swapchain rebuild, so the
frame loop spaces its own turns here, as on every backend but Wayland: see
*Frame pacing and the off-screen skip*, which has what that is worth. The
Present extension's completions, which the backend selects, encoded by hand, for
the shown stamp, the sync hold (below) and the frame loop's own hold
(`display_waits`, *Benchmarking*), are not taken as one: `invites` is false
here.

**lavapipe leaks a shared-memory segment per swapchain image, so run it with
`MESA_VK_WSI_DEBUG=noshm`.** Mesa's software swapchain hands each image to the
server through MIT-SHM -- `xcb_shm_attach`, a pixmap on the segment -- and its
teardown (`x11_image_finish()`) frees the pixmap and its own mapping but never
sends `xcb_shm_detach`, so the server holds every segment until the client
disconnects. Counted on the thinkpad at 250 sizes a second: the program's
`shmat` and `shmdt` within nine of each other every second and its swapchain
creates and destroys within three, while the segments marked for removal and
still attached once climbed 380 a second, to the system's 4096 in about 1,360
rebuilds. Past that every attach fails, Mesa's presents fail with them
(BadAccess on `ShmAttach`, BadDrawable on Present), and a destroy then waits on
a Present event that never comes; the window stopped with the render thread
behind the reaper's lock. Mesa's older X11 path had the same leak, fixed there
in 2019, and it is in Mesa 25.0.7, 25.2, 26.1 and 26.2 alike. Nothing in this
library can send the detach for it: the segment is the driver's. With `noshm`
Mesa sends each frame down the socket instead, nothing is attached, the same run
finishes, and on a panel and a CPU of 2010 it is the cheaper of the two
from 15 sizes a second up (see *Frame pacing*). It reaches only Mesa's software
path, so setting it where a GPU draws changes nothing. Left to the caller and
not set here: it is the process's environment, read by whatever else in it loads
Vulkan.

**And `noshm` tears unless the server is tear-free.** Each frame then
arrives as a `PutImage` into the window, which the server copies to the
screen when it comes and not at a refresh, so FIFO paces the frames and
says nothing about when they are seen. xorg-server 21.1's `modesetting`
driver has no `TearFree` and XLibre's has, which is fpbox's server (its
`Option "TearFree"`, from the round's `-configdir`, logs `TearFree:
enabled`); the thinkpad runs the Intel driver instead, SNA with
`TearFree` on (`/etc/X11/xorg.conf.d/20-intel.conf` there), and the tearing
is gone. The copy to the shadow buffer is the GPU's: `pace_sweep.c` read within
a sweep's spread of the `modesetting` figures, on the panel and on the
Samsung at 1920x1080 alike (60 fps from 30 sizes a second up, 98 to 117% of
a core; the border row 42 to 44 fps at 264 to 272%), and the round is 66
checks, none failed. That driver names the outputs `LVDS1` and `HDMI1`.
It offers no DRI3, and Mesa uses MIT-SHM only beside DRI3, so under it the
leak above cannot happen and `noshm` changes nothing: every frame is a
`PutImage` either way. It stays the documented mode, since it is what a
server with DRI3 needs.

**A drag run here moves the width in steps of 16 pixels.** Widening the
window by its edge showed noise down the new strip on every step, a few
pixels wide and gone by the next frame. It is Mesa's: under `noshm` its
present (`x11_present_to_x11_sw()`, on a thread of Mesa's own) sends each
row at the image's row pitch, not its width, and lavapipe pads a row to 64
bytes. A frame drawn at the old width that lands in a window already wider
shows its padding, which is uninitialised memory, beside the server's
black. Counted in captures taken straight after each step, the noisy
columns were the old width's distance to the next multiple of 16, two of
them after 1086 and ten after 1254. A width of whole 16-pixel steps has no
padding, so `manual_moveresize()` rounds to it (`MANUAL_WIDTH_STEP`): the
same captures then show the old frame and black, and nothing else. Keeping
old frames out of a widened window instead would mean destroying the
swapchain ahead of every step, since nothing else says when Mesa's thread
has sent one. The rounding is on every device, because the backend does not
know which one draws; a size the caller asks for is never rounded.

**And the strip a step uncovers is the bar carried on.** Until a frame of
the new size arrives -- one lavapipe frame, tens of milliseconds -- the
server shows the window's background there. Black alone made a slab across
the titlebar on every widening step. The background is a tile one pixel
wide (`background_update()`): the library's bar colour for the bar's
height, black below, remade when the bar, the focus or a window taller than
the tile asks. Read straight off the server after each of eight steps
outward on the right and eight on the bottom, the strip was bar colour for
exactly the bar's 34 rows and black below, and nothing else. A bar the
caller draws, or none, is black throughout. No frame can be there sooner:
an X11 surface's extent is the window's, so the frame for a size cannot
exist before the window has it.

**NVIDIA's swapchain can stick out of date, and a new size frees it.** On
schenker's GTX 1050 Ti with NVIDIA's 580.178.04, presenting through PRIME
onto the Intel GPU's screen on Xorg with no manager, 7 of 13 stress rounds
lost the window in the eight drag-resizes. The render loop rebuilt for
good: 21 swapchains in 0.4 s, each made at 1392x860, the size
`currentExtent` and the server both gave, and each acquire on each one
`VK_ERROR_OUT_OF_DATE_KHR` with the window holding still. No frame meant
no events, so the round found no window. `tools/probe/wsidrag.c` is the
rebuild with Vulkan and xcb alone, and it sticks the same way, 1 to 4 times
in 20 rounds of the same drags, once it rebuilds at each ConfigureNotify's
size as the library does; 60 rounds that took `currentExtent` and rebuilt
only when told out of date never stuck. Once stuck, nothing on the Vulkan
side frees it: the device idle, the retired swapchains destroyed, no
`oldSwapchain`, a new `VkSurfaceKHR`, half a second with none alive, or a
new X connection. A configure at the size the window has does not either.
The window a pixel wider freed it at the first rebuild, 7 of 7, and a
pixel wider and straight back, both sent at once, 4 of 4. So a run of
`SWAP_STALE_RUN` (8) swapchains out of date at their first acquire, each
at the surface's own extent, has the pump do that (`swap_stale_note()`,
`x11_nudge_size()`); the longest run that ended by itself over the
probe's rounds was three. The window ends at its own size, and a caller
sees at most one resize there and back. Not under a manager holding the
window maximized or fullscreen, which a configure would ask to let go.
Intel's GPU on the same probe never stuck, nor NVK on the same Xorg, nor
NVIDIA's driver on weston, so the other backends' entries do nothing.
`FNL_FAULT=stale-swapchain%300` forces it.

Sizes asked faster than that costs, it costs the frame rate. aspire's GTX
960M on the same driver, `pace_sweep.c` under bare X11: 50, 7 and 20 fps at
45, 60 and 250 sizes a second, where its Intel GPU and NVK on the same
server held 60 at each, and weston on the same driver 60. At sixty a
second the loop turns at the display's rate and presents 10 to 20 times
a second: each turn rebuilds (11 ms), most new swapchains are out of
date at their first acquire, and a run of eight -- a nudge -- comes about
every five seconds. What answers it is below.

It is what `pace_sweep.c`'s bare columns have measured since the laptops'
keys boot NVIDIA's own driver (the boot images' repository,
2026-10-18), the library's choice of device landing on it:
the border row read 60 fps on aspire and schenker that day, on Intel's
GPU or NVK, and 32 to 44 on every sweep after, the 60 row 6 to 31. Not
the library: the same build, 2026-10-29, both machines, Intel's GPU and
then NVIDIA's -- 60 sizes a second 61 and 59 fps against 37 and 11, the
border row 59 and 57 against
41 and 32. A bare column says its device (the ledger's `device`) and is
read with it.

**So with no manager the window takes one size at a time.** That backend
sizes its own window -- a step of a drag, a caller's size, fullscreen --
and nothing waited for a frame at the last size before the next. Measured
alone first (`tools/probe/wsidrag.c`, `WSIDRAG_RATE=60`), sizes that
reached the screen with a frame of their own, a second, on aspire's and
schenker's NVIDIA GPUs: 24 and 35 rebuilding at each configure, as the
library did; 44 and 56 rebuilding only when an acquire or a present says
out of date, at `currentExtent`, the alternative then named; 56 and
53 holding each size until a frame at the last had been presented, and
Intel's GPU 59 and 57 so, against 59. Held, then: `size_give()` keeps
the latest geometry asked for until the frame last presented is at the
size last given, to within the pixel a trip through points costs
(`size_shown()`) -- the render thread's flush records the extent and wakes
the pump -- or `SIZE_HOLD_S` (0.25) has gone by, for a frame that is not
owed; a move at the window's own size goes at once, unless a size is held, which
it then goes with. Win32's rule (`size_await()`), for the reason it has, and the
drawing at the size the program was told is kept, which rebuilding at
`currentExtent` would not. A manager holds the window to its sync request
instead (`_NET_WM_SYNC_REQUEST`, *X11: xcb, not Xlib*), so it is the unmanaged
window's alone. In the library, `pace_sweep.c` under bare Xorg, NVIDIA's own
driver: schenker 51, 60 and 60 fps at 45, 60 and 250 sizes a second, where it
was 49, 37 and 0; aspire 53, 56 and 60, where 33, 11 and 20; the border
row 58 and 49, where 41 and 32. Intel's GPU there is 60 at each rate and
59 and 57 in the border row, as before. `x11-vulkan-bare` passes the round on
both machines, 91 checks each (2026-10-29).

**On lavapipe a frame is its pixels, and the shader's arithmetic per
pixel.** The thinkpad, the testbed's scene moving at 1280x720: 37 fps on
lavapipe's four threads at 366% of a core, 15 fps on one
(`LP_NUM_THREADS=1`), about 65 ms of CPU a frame however it is split. Two
threads to four is the CPU's hyperthreads and buys 9 fps for 80% more of
it. Smaller windows follow the area, some 2 ms a frame and 26 ns a pixel;
the help panel's text is 2.5 ms of it, and the X server's copy 13% of a
core. Most of it was `scene.frag` linearising the colour its branches had
merged into, three `pow()` a pixel. Each colour is now linearised where it
is chosen, which leaves the driver's compiler constants to fold and the two
grey ramps one `pow()` each: 56 fps at 346%, 26 on one thread, 38 ms of
CPU a frame. The picture is the one it was: the still frame through
Mesa's screenshot layer, before and after, on lavapipe at 1280x754, is
the same bytes on an `_SRGB` surface, and on a `_UNORM` one
(`FNL_FAULT=unorm-surface`) 14,592 pixels of the colour bars differ by
one step of 255, the constants now rounded where they are folded. A
caller's scene on a software device pays for its arithmetic the same
way; the library's own share, the overlay and the copy, is a few
milliseconds of it.

**And the render scale does not pay there.** The scene pinned at 640x480 in
that window and stretched back over it, a third of the pixels, drew 40 fps
against 37 native before the shader change and 45 against 56 after:
`blit.frag` was one fetch then, but lavapipe decodes four `_SRGB` texels for
each bilinear tap and encodes the result, at every window pixel, and that costs
more than the scene it saves; the cubic's nine fetches (*Render scale*) are not
measured there. The stretch alone, 640x480 onto 1280x720 on four threads, the
median of 60 submit-and-waits in a program of its own (`tools/probe/stretch.c`):
15.8 ms drawn with that one fetch, 15.4 ms as `vkCmdBlitImage` with
`VK_FILTER_LINEAR`, and 7.1 and 6.2 ms in `_UNORM`; a clear of the same
image is 0.6 ms. So the blit is lavapipe's draw by another name, and the
cost is the sRGB conversion, half of it. Filtering the encoded values would
save that and is the mistake *Antialiasing* keeps the resolve from making,
so the render scale stays as it is, and on a software device it is not
the lever it is on a GPU.

**Opening costs three waits on the server.** Every request whose inputs are
known is sent before the first reply to any of them is taken, since a reply
taken early is a round trip of its own, and the calls are split into ask/take
pairs to make that possible (`x11_ext_ask()` / `x11_ext_take()`,
`x11_keymap_ask()` / `x11_keymap_take()`, `x11_work_area_ask()` /
`x11_work_area_take()`). One wave is the atoms, the extensions' data and the
longest request the server takes; one is every XKB and RandR request, the root's
properties and the keyboard mapping together; and the third is the monitors'
names, which are atoms that cannot be asked for until the monitor list has
arrived. Two things are shaped by it: RandR's events are selected on the root
window, which is known before there is a window of this client's, and
`_NET_WORKAREA` is read for a fixed number of desktops, so its length does not
have to be asked first. That is at 100%, where the arrow is the font's own glyph
and costs no wait (`cursor_load()`); at another scale it is cut from the font --
three round trips: the font's cell, the glyphs read back, and the cursor
confirmed (`cursor_scaled()`) -- when the pointer first enters, and not at the
open, the window showing its parent's cursor until then. The three end at the
map: the two connections' own setup, the wait for the map and the
`_NET_WM_STATE` read after it (`wait_for_map()`) are beside them, and the
monitors' refresh rates are read on the pump's turn.

**The pump spends once a turn what events ask for many times.** A RandR
notification or a `_NET_WORKAREA` change only marks the monitor list or the
work area stale (`outputs_stale`, `work_area_stale`); the pump re-reads once at
the end of its turn, however many events asked. Each re-read is a blocking
round trip on the thread that pumps input, and a monitor change arrives as a
burst. `Xft.dpi` is likewise read once, at the end of the turn that saw it
change (`scale_stale`), so `update_scale` resolves from the cached figure and
asks the server nothing.

**The pump flushes; handlers do not.** Every request made on the pump's thread
is queued and goes out before the wait and at the end of the turn, which is
one write per turn rather than one per handler. Opening and closing a window
aside, three sites flush for themselves: `recentre_pointer()`, whose warp cannot
sit behind a burst of motion (see *Pointer capture*), `update_scale`, which
`fnl_init()` calls ahead of the first pump turn, and the MCP port's warp of the
real pointer (`x11_pointer_warp()`, under `FNL_MCP_WARP=1`).

**And a manager waits for the frame at a new size: `_NET_WM_SYNC_REQUEST`.**
Without it mutter shows a new size at once with whatever the window last
drew -- stretched, or edged in black -- until the frame at the size lands,
which is what a resize by the border looked like on every X11 build, and
worst where frames land late. The backend advertises the protocol where
the server has SYNC, with a counter of its own (`x11_ext.c`, encoded by
hand; SyncInitialize's reply discarded unwaited, and the counter confirmed
by a SyncQueryCounter taken behind the monitors' names, so one the server
refused is never advertised). A request's value rides
the configure handshake the core already has for Wayland: published as the
size's serial once a ConfigureNotify that changes the size has come, or 50 ms
after the request where none does (`SYNC_CONFIGURE_WAIT`: a size the window
already has), so a frame at the old size cannot answer it -- and on every
publish from then until the counter has reached it, since a publish without a
serial clears a pending one -- so the loop draws that size even at rest; acked
by the frame that answers it, which clears the pending serial as Win32's and
Wayland's acks do; and the counter set by the flush after that frame's present,
never before, so the manager cannot see it first. Two first versions were wrong,
and the round said so: one dropped the value when the request and its configure
fell in different turns, and mutter waited out its own timeout on every step of
a drag (a 160x120 drag grew the window 26x19); the other left the serial pending
after the ack, so every frame acked and waited again, the window never rested,
and under ThreadSanitizer the drags lost the window in two rounds of three.

**Vulkan's present has to have been shown, not only made.** Mesa's X11 swapchain
hands every present to a thread of its own ("WSI swapchain queue",
`x11_manage_present_queue()` in 26.0.8's `wsi_common_x11.c`), so
`vkQueuePresentKHR` returns before the server has the frame and a counter set
after it still reached mutter first. So the frame that acks a configure waits to
be shown (`VK_KHR_present_wait`, every present carrying a `VK_KHR_present_id`)
before the flush, bounded at 34 ms, where the backend says the ack needs it
(`FnlBackendVtbl::ack_when_shown`: X11's, and Win32's, whose `size_await()` is
the same wait for the same reason). The instance may be a 1.0 one, the loader
having no more, so the features are asked through
`VK_KHR_get_physical_device_properties2`, enabled where the
loader lists it; without both, the renderer waits for nothing, and the backend's
own hold (below) is what there is. Measured in a round: 41 sync
requests, 707 waits that saw their frame shown -- median 6.6 ms, 90th percentile
15.6, longest 31.6 -- and two that answered `VK_ERROR_DEVICE_LOST` on a
swapchain being replaced, which the next frame is not; the result is not read,
and the counter goes then. Both X11 builds of the time passed the round under
the validation layer with sync and best-practice checks, and under
ThreadSanitizer three rounds of three.

**And the wait is a thread's, not the loop's.** Made on the render
thread, it held the loop until the frame was shown, which comes back some
4 ms after the refresh, and the frame after it was spaced a period from
the rebuild before that: a drag lost one refresh in five. `pace_sweep.c`'s
border row on this desk's `x11-vulkan` read 45 to 48 fps in six rounds,
against 58 and 59 with no wait at all -- and the artifact back. Two
cheaper changes were tried and left out, both at 48 to 50: no spacing on
the turn after a frame was shown, and no late-latch hold while rebuilds
arrive. So the frame that acks is handed to a thread of the renderer's
(the shown waiter, `shown_main()` in `vulkan/frame.c`), which waits for
it and then releases the ack itself (`FnlBackendVtbl::ack_release`); the
flush the render thread makes after the present keeps it meanwhile
(`App::ack_held`). The render thread waits for the waiter only before a
swapchain is retired or destroyed, which a wait must not name, and before
the next ack, so a value never goes out on another frame's word -- a drag
waits at neither, its next configure coming after the release. The waiter
is started at the first frame that acks and joined with the device; with
no thread to be had the wait is made in line, as it was. Measured in
three rounds of the border row: 59 and 60 fps, and 362 to 370 sizes in
the drag against 383 to 398 waited in line and 508 to 514 with no wait.
How fast the window follows a drag is the handshake's, about 30 sizes a
second, and stays so; what comes back is the frames between, drawn at
the rate again. `x11-vulkan` passes the round with it, under
ThreadSanitizer with a clean log, and both bare machines' Xorg do. The
validation layer, whose thread-safety check names two threads in one
swapchain's call, said nothing through the `asan` and `tsan` rounds of
`x11-vulkan` and `wayland-vulkan` (2026-11-28, the layer proved mapped).
These border figures are the pacing sweep's old count; counted over the press
(2026-10-31, two sweeps) `x11-vulkan` draws 52 to 57 fps through the drag.
Counted again at `7f03aca` (2026-11-28, `pace_sweep.c --border`, vsync on by
`FNL_VSYNC=1`): `x11-vulkan` 59 -- the gap is gone; with vsync off, as it
now is, 107. Direct3D 12's wait is made the same way (*Measured on Windows
itself*).

**And where the renderer holds no ack, the backend holds it until Present says
the frame was shown.** Vulkan without `present_wait` has no shown waiter
(`App::ack_held` false), so the counter was set by the flush right after the
present, before the server had the frame; mutter then sent the next size at
once, and the next frame waited for it. The `--frame-times` line's `other` (the
frame less its parts) named the gap. Now `x11_flush()` keeps the value owed for
the present just made until Present's CompleteNotify for that present's index
(`x11_sync_answered()`, from `x11_present_event()` on the main thread), bounded
at 100 ms (`SYNC_SHOWN_WAIT`) by the pump's timeout -- 34 ms, Vulkan's bound,
was measured too tight for this path: of 145 completions the median was 16.4 ms
and the worst 49.6, 2.8% past it; a cancelled present lets it go at once, and
the next ack supersedes a kept one. Only once the window has had one
completion (`present_live`): Mesa's software WSI under `noshm` presents by
PutImage and answers none, and a wait that runs out turns the hold off for the
window until a completion comes again, with one line. `x11-sync-at-swap` (a
Debug tree's fault site) releases at the flush as before. It ran out in
`x11-vulkan`'s stress round (2026-11-02, release and `gc` alike): once, at the
first press of the border drag after the window has been sized by other means,
the frame there 40 to 53 ms; and never in two `pace_sweep.c --border` sweeps
beside it, 1,390 sizes at 60 fps. Not matched to the wrong frame, not late:
completions were taken in order, and `FNL_X11_PRESENT_LOG=1` (a line for each
frame pushed, answered or taken back, and each kept value) showed the queue
holding about five frames that were never answered once the first swapchains had
been made again -- the presenter's serial starting over at 1 each time -- so
that every completion after was taken for a frame some five presents older: 19.8
ms after its push at the median before those rebuilds, 180 to 230 ms after
(2026-11-02, the stress round, 1,818 completions). The kept value's frame was
then answered five presents late and the 100 ms ran out; the shown stamps
(`fnl_frame_shown()`) and `app_frame_answered()` read the same queue. The steady
border drags resize in place and make no new swapchain, which is why they never
ran out. So a completion is matched by its serial: Mesa's X11 WSI numbers each
swapchain's presents from 1, the backend numbers its queued frames the same way,
restarting where the renderer says a chain began (`App::present_chain`, bumped
at each swapchain made and at a move to another renderer, whose presents start
at 1 again), where the frames still queued for the chain before are let go too,
their numbers being the new one's and Mesa dropping with a swapchain the
presents it has not sent (a value kept for one goes out then); and a completion
is the oldest queued frame of its number, the frames queued ahead of it dropped
as never sent. A presenter whose serials match none is taken in order as before;
once one has matched, a serial that matches none is a refused present's, or one
the chain before had sent, and is no queued frame's (`present_by_serial`,
cleared at a move to another renderer). The same round with it (2026-11-02): no
wait run out, 106 checks and none failed; of 2,926 completions the medians 14 to
33 ms after the push, the queue empty or one deep, and 8 frames dropped, at 7
swapchains made again. Read back as a caller reads them (`fenestal-dev pace`'s
`pace: shown` line, each `fnl_frame_shown()` stamp joined with its
`fnl_frame_samples()` row; 2026-11-02, this desk): `x11-vulkan` at 15 sizes a
second, 180 swapchains made, 566 of 566 presents stamped, the latch to the
screen 21.0 ms at the median and 21.4 at p95; at 60, 718 swapchains, 723
stamped, 6.4 and 23.0 -- a refresh or two, where the old match read five more.
Before the refresh was stamped, a frame at 15 sizes a second was stamped almost
never, 3 of 544, its match exact all the same: XWayland completes each flip 1 to
2 ms after the present with a stamp from the refresh before it. With vsync on
such a frame goes up at the first refresh after its present, so
`x11_present_event()` stamps it there -- the period the server's
own counter gives between two completions (held to 10 to 500 Hz), or the
output's mode where none has -- and with vsync off, where it tears on at once,
still stamps nothing. Measured again: `x11-vulkan` 576 of 577 at 15 and 718 of
718 at 60, 21.1 and 13.2 ms. On the bare machines' Xorg, at 15 and 60 sizes a
second (2026-11-02): Vulkan on the thinkpad 552 of 553 and 706 of 724, 17.4 and
16.2 ms; on aspire's NVIDIA GPU 539 of 539 and 704 of 706, 6.2 and 19.1; on the
Pi 559 of 559 and 630 of 720, 19.1 and 22.9. NVIDIA's presenter numbers each
swapchain's presents from 1 as Mesa's does: 828 completions matched by serial,
none dropped. A stamp before its frame's latch, seen in 4 runs of 9 on aspire at
60 (7.1 to 10.9 ms before), was a frame NVIDIA showed whose present it called
out of date: the completion came on the main thread before `vkQueuePresentKHR`
returned, the frame was taken back as never presented, and the next frame drew
under its index and was stamped a second time, the first stamp then joined with
the later frame. Now the backend's `frame_cancel()` sees the present answered
already and says so (`App::present_answered_anyway`), and the renderer, through
`app_frame_take_back()`, counts it as presented; and a frame's row
(`fnl_frame_samples()`) takes the presents before it for its index and is
presented where that count moved, so a refused one is drawn and not shown under
its own index rather than the one before. Six runs after: no stamp before its
latch, none twice, three refused presents counted. Wayland's
`surface_frame_cancel()` answers the same where it can: a feedback the
compositor said was shown before the take-back is a refused present shown, and
is counted; one not yet answered is marked taken back and stamps nothing, as
before, since a take-back comes before the compositor's repaint and cannot tell
a commit that went from one that did not. Neither WSI here makes the case:
Mesa's refuses before it commits, and NVIDIA's on aspire's weston refused no
present in three runs at 15 and 60 sizes a second, every frame presented and
stamped once.

The rebuild column of `--frame-times` at 60 sizes a second is 3.1-3.4 ms
on `x11-vulkan` and 0.7-0.8 on `wayland-vulkan`. A Vulkan resize not made in
place (*A swapchain larger than the window*) makes a swapchain, which on X11 is
*Frame pacing*'s 3.6 ms inside `vkCreateSwapchainKHR` -- the server's side of
new images, and two new WSI threads in place of the old (`WSI swapchain q` and
`e`, which a per-thread count sees come and go). On Wayland the swapchain is
cheap.

### KMS: no window server

One backend is none: a console, Linux's or FreeBSD's, where the program opens
the display's DRM node itself and takes one output whole. It is what an X server
with no window manager leaves out once more — the server — and it is the one
backend that runs where there is nothing to run under.

**The window is the output.** It opens at the connector's preferred
mode and is maximized from the first frame for its whole life:
`set_maximized` says maximized again, and minimize, move and resize do
nothing. So the titlebar offers neither minimize nor maximize — a button
that does nothing reads as a fault on a console — and fullscreen keeps the
group gap to close (`FnlBackendVtbl::is_output`, read by
`deco_button_rects()`; the floor stays the whole strip's, which no mode is
near). Fullscreen is the one state left, and it takes the titlebar away
and brings it back over the same mode. `grab_ring` is 0. The scale is 100%
unless the caller overrides it: a bare connector reports its millimetres,
a television reports them wrongly, and a density guessed from them would
be wrong where it matters most.

**Its size is a mode, and its output one of the card's.** Every connected
output of the card the program takes is read at open
(`card_read_outputs()`) as the kernel last probed it, at boot or at its
last hotplug, and only the one the window opens on is probed afresh, as
is one whose state the kernel does not know or that it holds connected
with no modes. A probe is an EDID read over DDC, and one of every
connector cost the open some 200 ms with a second monitor lit (343 to
368 ms warm, against 126 to 150 with HDMI off), for lists the kernel
already held. Each comes with its modes (`modes_read()`):
every one, largest first and of a size the fastest first, but two a list
would name alike -- one size, one refresh to the hundredth -- once, and
interlaced and doubled modes not at all, past 32 the smallest going but
never the preferred. The window opens at the preferred mode of
`FNL_KMS_OUTPUT`'s output (a name no card has refuses the open), else the
panel's, else the first; an interlaced preferred mode gives way to a
progressive one of its size where there is one. A window server
sizes a window by points; here a mode is chosen by value, refresh and all,
so the public calls are their own and not `fnl_request_size_pt()`, which
does nothing on KMS as it does nothing on any maximized window:
`fnl_mode_count()`, `fnl_mode_get()`, `fnl_mode_current()` and
`fnl_request_mode()` for the output the window is on,
`fnl_output_count()`, `fnl_output_name_at()` and `fnl_request_output()`
for which (elsewhere the mode list is empty and the outputs are the
window server's monitors, *The titlebar controls*). They name a mode by
value and an output by name, so a request
still means what it meant after the list changed. The titlebar's lists are
the same lists through the same calls: a mode box, "3840x2160 @ 30 Hz", in
place of the size box, and an output box beside it, both cut to the rows
that fit below the bar and slid to hold the one in force.

The output and the mode are one selection, packed in one word (`KMS_SEL`), so
the two threads never read the one without the other. The pump adopts it, hands
it over (`sel_want`), counts a surface remake (`app_surface_remake()`) and only
then publishes the size and the output; the render thread asks for the count at
the top of a turn and again after it latches the size (`surface_remake_owed()`),
so a latch that reads the new size goes round to the rebuild instead of building
a swapchain of that size on the old surface. That rebuild is what a display
surface refuses: on schenker's HDMI monitor, `vkCreateSwapchainKHR` answered
`VK_ERROR_INITIALIZATION_FAILED` at each switch to a smaller mode while the
order was publish, then count, since the publish's own signal woke the render
thread before the count moved; and the recovery's swapchain is the size the
surface names (`choose_extent()`, where the window is the output), not the size
last drawn. A display surface names its mode and its display, so on that path
the remake is the surface-loss rebuild (`remake_surface`, logged as what it is,
and without the reset's pause), device and the caller's `on_gpu_lost` and
`on_gpu_created` included, since the render pass is built on the surface's
format; another output is its display acquired in place of the one held, on the
same device (`take_display()`), the old released first. The copy path's headless
surface takes any extent: the swapchain follows the size as on a resize, and the
next frame makes dumb buffers of the new size, sets the mode
on the new connector and lets the old pair go. A pick leaves the scene's pin
alone: it is the scene's size, not the output's. So the titlebar has no `Fs
Upsample` box here (`ctl_check_shown()`) -- with no size list setting the pin it
could only hold the scene at the size already in force -- and
`fnl_set_scene_size_px()` is how a program pins one.

An output the window leaves shows the console again where the open found
the console on it (`kms_output_off()`, `console_for()`): its framebuffer and
mode from the open's save (`crtcs_save()`), set on the CRTC that drives the
output now, or on the copy path on one no other output holds, so a monitor the
window has passed over keeps a picture, the console's, as it does at the
window's close. Where the open found the output dark, where the console will
not come back -- the kernel refuses the set, logged -- or where the card has
fewer CRTCs than outputs and the console would hold the one the window now
wants, it goes dark instead, so the monitor says it has no picture rather
than holding the last frame. `FNL_FAULT=kms-console-back` forces the dark.
Dark on the copy path, its CRTC is switched off -- by the atomic commit,
or by `SETCRTC` with no framebuffer -- which also frees it for the next,
unless another window's frame is on it by then (`scan_shows_ours()`). On
the display path the connector's DPMS property is set off instead, which
leaves the connector bound to its CRTC: Mesa takes a connector's bound CRTC
when it lights it again but keeps the primary plane it chose the first time
(`wsi_display_select_plane()` returns the cached one whatever the CRTC),
so a connector unbound by `SETCRTC` got the first free CRTC beside its old
one's plane, and the kernel refused every swapchain after ("Invalid CRTC
for plane", then `VK_ERROR_INITIALIZATION_FAILED`). On schenker that was the
panel, moved to HDMI and back by the list and then unplugged while the window
was on it. Which CRTC drives an output is asked of the kernel at the time
(`connector_live_crtc()`), not read from the open's guess, and the copy path's
mode set chooses on the same terms under a host lock (`scan_crtc_pick()`):
what drives the connector now, else a CRTC the connector reaches that the
kernel shows unlit and no other output is driven by, else the open's guess
where no other output has it -- and a CRTC other than the one set still
scanning out the window's pair, or the one it retires, is darkened before
a pair is released (`scan_dark_elsewhere()`), so two CRTCs never end up lit
with one frame: with only one output lit at open both guess the same CRTC,
and Vulkan's driver picks its own for a display it sets -- on schenker, HDMI
came back on pipe A after the panel had held it, with B free. The cursor
follows the same answer: after a switch the pump looks for the new output's
CRTC every 50 ms, for 5 s, until the kernel names one (`cursor_recheck()`),
since the mode set is the render thread's and a pointer nobody moves would
leave the cursor on the guess. The other outputs keep what the console put
on them, and have it back once the window has been there and gone.

A selection that will not show is gone back from. On the copy path that is
the mode set failing (a CRTC busy, `EBUSY`, is a frame dropped and not a
refusal), or the new size's dumb buffers not to be had; on the display path, a
surface made again twice running for the same selection with no present since --
the swapchain lost its surface before a frame was out, twice, since once is what
schenker's HDMI output does at the first present after it is lit -- a mode
Vulkan does not list, or an output whose display the device will not take. A
display mode the kernel will not show is refused before any of that: Mesa
test-commits each image of a display swapchain as it makes it, so
`vkCreateSwapchainKHR` answers
`VK_ERROR_INITIALIZATION_FAILED` and a present never comes. On a
selection that is not the last to have shown, `create_swapchain()` reads
that as the surface lost (`RendererState::swapchain_refusal_lost`, set by the
bridge), so it is the same twice with nothing shown; otherwise the frame
would ask for that swapchain again every turn and hold the window on a
mode that will never show. The last selection to have shown keeps the
plain retry, since there is nothing to go back to. The render thread marks the
mode, or the whole output, refused, makes the last selection that showed
instead, and wakes the pump, which adopts that one, warns once and
publishes it; a refused mode or output leaves its list and is not chosen
again for the window's life. Unless the monitor had left the bus as it was lit,
which one waking from a dark output does, with no mode for the driver meanwhile:
a move there that came back for that is no refusal (`output_dropped()`, which
reads the connectors again), the mark is taken back, and the move is owed until
the monitor is there (`outputs_rescan()`, as one asked for while it is away), or
made again at once where it is back already -- twice a move asked for
(`KMS_DROP_TRIES`), and then it is refused. Met on `black` (2026-12-01): a move
back to HDMI-A-1 some 18 s after it went dark, three rounds of four, RADV
listing no mode where the leave came ahead of the new surface; waited out, three
rounds of three landed there and stayed.
`FNL_FAULT=kms-mode-refused` forces a refusal, `kms-output-dropped` that the
monitor left, and `kms-swapchain-refused` the swapchain's refusal: on schenker's
HDMI output (2026-10-18, `asan`), a mode and then the panel, each refused twice
and given up, the window back at 3840x2160 on HDMI.

**A mode the panel shows otherwise than it is drawn.** Setting a mode is half
of what reaches the panel; the monitor's scaler is the other half, and on
`black` (2026-12-06) it was the half that went wrong. Every mode of both
monitors set and showed -- 32 on the iiyama's DP-1, 29 on the Samsung's
HDMI-A-1, by the copy path and the display path, the bar hidden -- but two
things the kernel cannot see changed the picture:

- *The shape.* A monitor fills its panel with whatever mode it gets, so a
  1024x768 or 1280x1024 mode on the 16:9 iiyama, and anything but 1920x1200
  on the 16:10 Samsung, was stretched: circles drawn round were ellipses.
- *Overscan.* The Samsung showed its TV timings -- the 1080p, 720p, 576p and
  480p of CTA-861, which an HDMI EDID lists beside the computer's -- a few
  percent larger than its panel, the edges cut off, as a television does.
  Its EDID has a CTA-861 extension with no video capability block and does
  not say it underscans, so a sink of its kind may; the same sizes at the
  VESA timings it showed whole.

What the library does about each is the caller's choice, `FnlAspect` and
`FnlOverscan` (`fnl_set_aspect()`, `fnl_set_overscan()`, and
`FNL_KMS_ASPECT`/`FNL_KMS_OVERSCAN` for a program that makes neither call;
`--aspect=` and `--overscan=` in the testbed), and the defaults are the ones
that leave a picture whole and undistorted with nothing the caller must do:

- `FNL_ASPECT_SQUEEZE`: where a mode's shape is not the panel's -- the
  preferred mode's, the one its pixels are square at -- the window is the
  panel's shape grown from the mode along one edge, never shrunk (1365x768 in
  a 1024x768 mode on a 16:9 panel; `kms_sel_frame()`), and the primary
  plane's source is that frame and its destination the mode
  (`kms_atomic_set_src()`): the plane squeezes, the monitor stretches back by
  as much, and the panel is filled with square pixels. A shape within a
  pixel of the panel's (1366x768 on 1080p) is the panel's. Rejected: bars
  (letterboxing), which fill less than the panel, and a squeeze in the
  copy's blit, which costs a pass where the display engine's scaler is free.
  A display surface cannot ask for a scaled plane, so a squeezed mode takes
  the copy path whatever vsync asks (`kms_sel_fit_copy()`, `copy_for_fit`),
  and goes back to the display path when it is shown as it is with vsync on
  (`path_stale()`). The legacy `SETCRTC` scales nothing, so a card without
  atomic shows the mode stretched; a driver that refuses the scale --
  amdgpu's planes take far more than the 1.42 of 5:4 on 16:9 -- is said once
  (`scan_fit_refused()`, `FNL_FAULT=kms-fit-refused`), and that mode shows
  as `FNL_ASPECT_STRETCH` would for the window's life, the window resized to
  the mode as the pump hears of it. The pointer is kept in the frame's
  pixels and the cursor plane placed in the mode's, which the monitor then
  stretches as it does the frame. Wrong only for a monitor set to show a
  mode 1:1 or with bars, which no EDID says.
- `FNL_RATES_NATIVE` lists only the modes at the panel's own refresh: the
  preferred mode's within 1 % (59.94 and 60.32 Hz beside 59.95 are one
  rate a panel locks to), or, where the connector's `vrr_capable` is set,
  the EDID's vertical range, the one the kernel varies the refresh in
  (`output_fit_probe()`, `rate_off`). The default, since a monitor that
  converts a rate says so nowhere -- not in its EDID, whose range limits
  are its input's, nor over DDC/CI, which has no code for the panel's
  refresh -- and from this side its picture is the same either way, a
  frame flipped at each vblank: the Samsung here tears at 75 Hz on both
  paths (*Each window sets its own mode*). `FNL_RATES_ALL` offers every
  refresh, for a monitor whose panel runs at the rate it is sent, where 75
  Hz is a real gain, and for 50 Hz video. Neither monitor here is
  `vrr_capable`, so the range branch has not run on a monitor.
- `FNL_ASPECT_NATIVE` lists only the modes of the panel's shape;
  `FNL_ASPECT_STRETCH` sets the mode as it is, and `fnl_pixel_aspect()`
  says how wide a pixel is shown, for a scene that draws square itself.
- `FNL_OVERSCAN_PC_TIMING`: on an HDMI sink whose CTA-861 extension does not
  say it underscans the TV timings (`edid_scan()`: no video capability block,
  or one whose S_CE is not 2) and does not say it overscans computer timings
  (S_IT 1), each TV timing but the preferred mode -- told by its totals as
  well as its size (`TV_TIMINGS`), so a computer's 1920x1080 is not one -- is
  set at the same size and refresh by VESA's CVT with reduced blanking
  (`cvt_rb()`: the first version's blanking, the second's kilohertz clock
  step, so the refresh is the TV timing's within a millihertz or two) and
  then given blank lines, as many as the monitor allows of 130, 115, 106
  and 103 percent of the TV timing's lines -- within the EDID's range
  limits (`edid_in_range()`) and the highest line rate and pixel clock of
  the monitor's own modes (`listed_rates_cover()`) -- and kept as the TV
  timing where even the reduced blank alone is ruled out. A mode at least
  85 % of the panel's height (`KMS_TALL_PCT`) gets the reduced blank and no
  line more: the Samsung showed 1080p60 whole at 1111 lines in all and as
  noise -- one colour, dark vertical bars at its right -- at 1193 (106 %)
  and 1294 (115 %), and said over DDC/CI that all three were a computer's
  signal; 720p60 at 975 lines, 130 %, is shown whole (2026-12-06, by eye).
  Why only the near-native height fails is not known; one monitor's rule.
  The lines are what the monitor goes by. Measured on the Samsung SyncMaster over
  DDC/CI, which reports there whether it takes the signal for a computer's
  or a TV's (VCP 0xF2: 0 or 1, with its picture preset moving), confirmed by
  eye -- a frame on the mode's edge cut off at 1, whole at 0 -- each
  candidate set from the panel's own mode: neither the sync polarity nor
  the horizontal blank nor CVT, GTF or the second reduced blanking moves
  it, the line rate at the refresh does. At the reduced blank alone 720p60,
  576p50, 480p60 and 1080p50 stay TV signals; 720p60 is a computer's at 3 %
  more lines than the TV timing's, 576p50 at 6 %, 480p60 at 30 % (15 % is
  not enough), and 1080p60 and 720p50 at every count tried. 1080p50 is a TV
  signal at every count up to the range limit, 45 %, and a computer's at
  49 Hz, so that monitor knows it by its refresh and size and no timing at
  50 Hz is shown whole; it is set as computed. Normal blanking's sync
  polarity (-H +V) turned 1080p60 and 720p50 into TV signals, which is why
  the reduced blank's +H -V stays. DDC/CI's answer is the monitor's own
  vocabulary -- it has no MCCS scan-mode code (0xDA) -- and its bus is a
  device node a session may not open, so the library sets the timing by
  this rule and asks the monitor nothing. The preferred mode stays as the monitor declares it:
  it is the one it shows best, overscan or none. DisplayPort is left alone:
  neither monitor here overscans there, and a DP monitor's EDID is often a
  TV's in part. The display path sets only the connector's own timings, so
  such a mode takes the copy path as a squeezed one does; a driver that
  refuses the timing is said once and the TV timing set
  (`scan_pc_refused()`, `FNL_FAULT=kms-pc-timing-refused`). The atomic set
  walks the four ways in order (`scan_set_fit()`): both, the timing dropped,
  the squeeze dropped, both dropped, and what had to go is not asked again.
- `FNL_OVERSCAN_DROP` lists none of those TV timings; `FNL_OVERSCAN_KEEP`
  sets them as they are.

A change of either is spent on the pump's next turn (`kms_set_fit()`): a mode
in force that the choice now leaves out gives way to the preferred one, and
otherwise the same mode is set again where its frame or its timing moved. The
mode lists name a mode by its own size, which is what `fnl_request_mode()`
takes, whatever size the frame in it is. The window's size, refresh and the
pixel's width are published together, so `FNL_EVENT_OUTPUT` is posted for a
change of refresh alone, a mode set that keeps the size (`events_post_state()`,
the frame's `FnlDrawState::out_mhz`).

The same walk found one fault the library cannot see: at the end of the first
pass over DP-1's modes, at the small VESA modes, the iiyama said it had no
signal once while the kernel's state still named the mode lit, and amdgpu
logged a failed DisplayPort link training. The same modes set again on the
second pass showed. A failed link is what the connector's `link-status`
property exists to say, and amdgpu never sets it (it stays `GOOD`), so there
is nothing to read and nothing to retry on; the mode is not marked refused,
since the next set of it worked. i915 does set it: a DisplayPort link that
fails its training is `BAD`, with a hotplug naming the connector, and shows
nothing until a full mode set trains it again. A probed connector reads it
(`KMS_PROP_LINK`): with the modes it had, the window on it sets its mode again,
as on an output back from away; with others -- the slower link carries fewer,
and the EDID is the same, so `same_monitor()` alone would call it unchanged --
the slot is unplugged at once and the monitor taken as one plugged in again,
the window following it on its connector. Every atomic set puts `link-status`
back to `GOOD` where the connector has it, which is the full set the driver
retrains on; on a `GOOD` link it changes nothing. Never run: no link here has
failed its training. `round --modes all` walks every mode of every
output with the bar hidden, vsync off and on (`section_modes()`).

**Monitors come and go.** The kernel says a connector changed with a
uevent, `HOTPLUG=1` from the card's DRM device, on the netlink group
udev itself reads; the pump reads it there, which needs no library,
and reads the card's connectors again (`outputs_rescan()`). FreeBSD has
no such socket, and there devd says it instead, to any program on its own
(`/var/run/devd.seqpacket.pipe`): drm-kmod's notice of a hotplug is `system=DRM
subsystem=CONNECTOR type=HOTPLUG`, naming no card, so the card's connectors
are compared before a probe (`devd_read()`). Where devd does not answer,
or goes, they are read again every two seconds (`KMS_RESCAN_S`). An output
whose monitor went is marked gone (`outputs_gone`) and leaves both lists --
so is one whose connector the card no longer lists, as a DisplayPort MST
sink's goes with its monitor, while one the kernel will not read is left as
it was, since a failed read is not an unplug, and a uevent lost to an overrun
(`ENOBUFS`) is taken for one of ours; one that came is its old slot live again
where it is the same connector with the same modes, and a new slot otherwise,
so a monitor plugged back is the output it was and a request by its name
still means it. Slots are only ever added and never written once published,
so the render thread reads them without a lock: 32 of them, the open's and
one for each other monitor seen after. The window leaves an output that went
for the monitor on its connector now, where there is one and no other window
has it, and otherwise for the first still there, at its preferred mode;
with none left it stays, draws nothing (`kms_window_on_screen()`) and is
on the first that comes back. Its own output come back is a surface made
again -- the CRTC may have gone dark with the monitor -- and on the copy
path the next frame sets the mode afresh (`scan_resets`). A window moved
off a gone output whose new one refuses the mode goes back to the last that
showed only where that output is neither gone nor another window's since,
nor away where the window had left it -- its own output away keeps it, as
the rescan keeps a window on an output away; otherwise to the first free one,
with a surface asked for it, since the render thread has fallen back to the
old selection and the display path rebuilds only when asked.

**A monitor that leaves is away first.** The kernel's word that an
output went is not an unplug yet: the output is *away* (`outputs_away`),
still listed, the window still drawing there if it was, and gone only
once it has been away `KMS_AWAY_S`, 5 s, or `KMS_AWAY_LIT_S`, 2.5 s, if
a window was on it. Back within that with the modes it had, it is the
output it was and nothing is said beyond one line the first time; the
window's own is set again, as one back from gone is. Its modes are not all
that says which monitor it is: a slot keeps a hash of its EDID
(`KmsOutput::edid_id`), read again only where the modes differ, and the same
EDID with fewer modes -- a DisplayPort link trained down after a failure -- is
the same monitor, plugged in again at once, away or read connected throughout:
a slot's modes never change, and its own are ones the monitor no longer
offers, so it is a slot of its own, the window's mode chosen again there as on
a link that failed. One back with other modes from another EDID, or one read
connected throughout so -- an EDID changed with no unplug between, a KVM
switch's other monitor -- is another monitor in a slot of its own only if it
still answers so at the away time's end: a look before that, at a second
hotplug, decides nothing, and one read of an EDID gone wrong is no monitor at
all. Back with its own modes, the second was connected throughout and nothing
is set again (`away_changed`). A pass reads the clock once, so a slot judged
unexpired as its connector is read is not found expired by the look after
every read and made gone with no slot made for its monitor; and one away for
other modes whose connector could not be read at its time is given another
away's time, since its monitor stayed connected and sends no hotplug. A monitor
plugged back into its slot, back from away with the modes it had, or on a
link that failed and trained again at them, has a refusal of the output whole
lifted, since that was of what the slot showed then; its modes refused stay
so. A move asked for while an output is away is owed (`away_owed`) and made
when it is back, or dropped with a line if it is gone instead; the window
whose own output went goes to one neither gone nor away, or waits for one to
come back.
The pump wakes when an output's time is up and reads the connectors
again, so a return no uevent reports is still seen. Reading a connected one is
an EDID over DDC, 11 to 20 ms a monitor on the pump's thread, so a pass probes
only the connectors a uevent names (`CONNECTOR=`, sent where one changed) and
the away slots', and reads the rest as the kernel last probed them -- as many
as eight named in the uevents one wakeup reads; more, a uevent naming none, an
overrun, FreeBSD's devd and the open probe every one. A uevent naming a
property (`PROPERTY=`) is a property's change -- content protection, a
privacy screen -- and no monitor's, and probes nothing. The pass at an away
time's end probes the away slots' alone. Where nothing says a connector
changed -- FreeBSD without devd, or a Linux whose uevent socket could not be
had -- the connectors are compared every `KMS_RESCAN_S` by a signature read
with no probe: each one's connection and mode count, its EDID's bytes and its
link's state, and no other property, since this program's own commits move
those and a probe gives the same EDID a new blob. The signature kept is the
one read before the pass, so a monitor that comes while the pass reads is a
change at the next look.

That is because a monitor leaves the bus as it falls asleep and as it
wakes. On `black` (2026-10-26) the Samsung SyncMaster on HDMI-A-1, driven
as DVI, is gone for 2.4 s in every 16.7 s, from 18.6 s after its last
frame, for as long as it is dark; amdgpu's hotplug interrupt reports
each, and each return reads an EDID whose extension block is not there
(`EDID block 1 (tag 0x00) checksum is invalid`), which the kernel drops,
keeping the same 20 modes. The same with no fenestal at all -- a script
lighting it and turning it off -- and the same turned off either way,
`SETCRTC` with no framebuffer or DPMS. The iiyama on DP-3, dark for a
minute, never left; lit again, it was gone for 0.8 s from 3.7 s after,
then connected with no modes for 0.26 s, then back with its 39. Taken as
unplugs, the Samsung left the list for 2.4 s at a time and the round's
move to it for the GPU sections clicked into one of those gaps; and the
window, moved back to the iiyama after the GPU sections, was sent to the
Samsung by the iiyama waking, and stayed there 17 s, until another
monitor's uevent, since the read after the iiyama's last one found it
with no modes. The waits are over twice what was measured: a cable
pulled from a dark output leaves the list 5 s late, and a window whose
monitor is pulled waits 2.5 s to move.

Which monitor leaves, and when, is the monitor's own and even its input's.
The same Samsung on both its inputs at once -- HDMI-A-1 and DVI-D-1, each
input with an EDID of its own, the DVI one with the real size and serial
-- left from its HDMI input alone, and only while it slept: both inputs
dark, the HDMI one was gone on the same 18.6 s, 2.4 s and 16.7 s and the
DVI one never left in 70 s; either dark while the other had a picture,
neither left. The iiyama is the same on DP-1 as on DP-3: dark 100 s and
never gone, then gone 0.9 s from 3.7 s after it was lit again. With the
Samsung on DVI alone and the iiyama on DP-1, both KMS rounds pass whole,
the one line said for the iiyama waking after the GPU sections.

Driven (2026-10-18) on schenker by root writing `off` and `detect` to a
connector's `status` in sysfs, which sends the uevent a cable does
(`env_force_output()`, the round's `forced-hotplug`): the window's output
unplugged and it moves to the other, plugged back and it is listed again
as the one it was without the window moving, the other unplugged and it
comes home. The four rounds -- anv on the panel and on HDMI, NVK's copy
path on each -- pass whole, and by hand both unplugged at once (the window
waits) and then both back, at `release` and `asan` (the formats leak
below the only report). And with the cable, by hand, the window on HDMI:
pulled, and the window was on the panel at 1920x1080 at once; pushed back
in, HDMI listed again as the output it was, 32 modes, the window staying
on the panel; and pulled and pushed straight back, one unplug and one
plug, 3.5 s apart (the kernel's own wait for the monitor), the window
not moving. Nothing in the kernel's log, and the program left on Escape.

The force is the kernel's to deliver, and not every kernel does. On this
desktop's RX 580 (amdgpu, kernel 7.0.0-38) writing `off` and `detect` to
DVI-D-1's `status` sends no uevent at all -- `udevadm monitor -k -s drm`
saw none -- since every connector of that card is hotplug-capable, DRM
leaves output polling off there, and a forced status is queued as a
delayed event nothing sends; the window never moved, and a round's
unplug checks read a window that had not left. So the round listens for
the force's uevent (`env_force_output_heard()`) and skips the four checks
with that reason where none comes: three console rounds on `black` on
2026-10-24 skipped them so, and the thinkpad's i915 sends one for an `on`
and a `detect` of a connector with nothing on it.

The listening has a window of the write's own. DRM sends `change` events
for reasons that have nothing to do with the write -- a monitor's power
state, another connector's probe -- and a probe that watched for a few
seconds after it took one of those for the force's answer: on schenker's
i915 (2026-11-24) the section ran on a stray event, the window moved on
that event's rescan, and two checks the force never caused failed. So the
probe counts only an event whose kernel stamp falls between the write (0.3 s of
slack before it) and 1.5 s after it, both read off `/proc/uptime`'s clock, and a
forced status that sends nothing is heard as nothing. Measured there the same
day: eDP-1 written `off` and `detect` sent no drm event in 26 s, and HDMI-A-1 no
event in four writes of five, the one 5 ms after its write.

Driven (2026-10-18) through the titlebar's lists by uinput, at `release`
and `asan`, and in the round (`display-modes`): on schenker, anv driving
the panel (eDP-1, one mode) and an HDMI monitor (32 modes of more,
preferred 3840x2160 at 30 Hz) -- 3840x2160 at 24, 29.97 and 30 Hz,
1920x2160 at 60, 720x400 at 70, each there and back; the window to the
panel and back, the one left dark (`active=0` in the kernel's state) and
the cursor on whichever CRTC drives the new one; with the fault forced, a
mode and an output refused and the window back on HDMI at 3840x2160 with
the warning. The copy path on `vkms`'s output on the thinkpad
(`Virtual-1`, lavapipe), since none of the laptops' panels lists a second
mode: 1024x768 to 1280x720 and back, and to 2560x1600 and back; with the
fault forced, 1280x768 refused and the window kept at 1024x768. A refusal
the display itself makes, rather than a fault's, is not seen on these
machines: the kernel prunes a mode the hardware cannot drive before it
lists it (a connector's `mode_valid`), so every listed mode there showed.
What Mesa does with one is read from its WSI (`main`, 2026-10-18): the
test commit at the swapchain's making, above, and a commit that fails at
a present anyway answered `VK_ERROR_SURFACE_LOST_KHR`.

A panel lists one mode, its own, and no scaled ones are made up beside
it. The display path could not offer them: Mesa's `vkCreateDisplayModeKHR`
hands back a mode only where the connector already lists one like it, so
a 1280x720 on a 1920x1080 panel would be the copy path's alone, through
the kernel's panel fitter, and the lists would differ by path. What a
smaller mode would buy is fewer pixels drawn, and the scene's pin
(`fnl_set_scene_size_px()`) gives that on both paths without a mode set.

Two things on schenker were seen once and not again. One start of the
`asan` testbed on the HDMI output exited with "device lost", after a
`release` round on the panel: 25 starts since, 5 of them after the panel
in that order, were clean. And one round started on the panel, in a boot
four hours old, had the panel fail link training every 6.5 s from the
hotplug section on ("Failed to enable link training", i915) and failed
*exits on Escape* and *log is clean* ("surface lost"); in a fresh boot,
the rounds and 15 cycles of both outputs unplugged and back under the
testbed left nothing in the kernel's log.

With the frames drawn by an NVIDIA GPU (`FNL_GPU=nvidia`, NVK), which
drives neither output there, the same is the copy path onto the Intel
card's two: on schenker's GTX 1050 Ti both rounds -- started on HDMI and
on the panel -- pass whole, *log is clean* included; HDMI to 1920x1080 and
800x600, the window to the panel and back with the one left dark, the
cursor on each, the frames on each (pictured), and the forced refusals, at
`release` and `asan`. Aspire's GTX 960M has its panel alone, and its round
passes with the two sections skipped.

Three things there were Mesa's (26.2.4, and `main`), all in its display
WSI and all drafted for it in `docs/mesa-wsi-display.md`: the plane kept
for a connector given another CRTC, above, and two more. That HDMI output
lost its surface at the first presents after it was lit -- at open, and at
each arrival on it -- and was rebuilt once, failing *log is clean*: the
first presents at 3840x2160 wait out the mode set, some 140 ms there (the
first atomic commit's time, under strace), the third acquire timed out at
our 100 ms, and `wsi_display_acquire_next_image()` reports a timeout as
`VK_ERROR_SURFACE_LOST_KHR` and breaks the swapchain, since it tests its
timed wait's C11 `thrd_timedout` against `ETIMEDOUT` (fixed upstream by
e102ea9f, in 26.2.6). No ioctl failed, and
under gdb, slower, it did not happen. On a display surface the acquire
therefore waits 2 s (`ACQUIRE_TIMEOUT_DISPLAY_NS` in `frame.c`): long
enough for a mode set, and still a bound for a display that stops. With it
the rounds there are clean at `release`, both outputs; the copy path never
met it, since there the backend sets the mode and the headless acquire
does not wait on a display.

And under `asan` each display swapchain destroyed and surface queried
again leaves 64 bytes behind: `wsi_display_setup_crtc()` allocates
`connector->formats` again once the last swapchain on the connector has
set `crtc_id` to 0, over the array already there -- one forced
`surface-lost` on the panel shows it too. A mode or output switch is such
a rebuild, so an `asan` round on the display path that switches fails *log
is clean* and *exits on Escape* (LeakSanitizer's exit status) with one
report a switch, and nothing on this side can avoid it but keeping
swapchains alive.

**The display is Vulkan's where a device can drive it, and the
backend's where none can.** Three ways were open; one was rejected, and
the other two are tried in turn:

* *The driver's own list* (`vkGetPhysicalDeviceDisplayPropertiesKHR`),
  rejected. A driver that offers `VK_KHR_display` opens the primary node for
  itself, and it can set a mode only as master; a program running as a user gets
  master only by being the first to open the node, and the backend has
  to open it first to read the mode the window is. Two opens, one master.
* *`VK_EXT_acquire_drm_display`*, first. The backend opens the node first
  and so holds master; `DRM_IOCTL_SET_MASTER` is then a no-op that says
  so, and fails — `EACCES` — while an X server or a compositor has the
  card, which is the message a user gets. Mesa's WSI gives up the
  descriptor it opened for itself when that one is not master, so the
  bridge lends it a lease of the output made on the backend's
  (`kms_lease_make()`, below: *the display is kept on a lease*), and where
  none is made a `dup` of the backend's descriptor: one open file, so one
  master, and the driver may close its copy when the display is released
  without closing the backend's. One open file is also one event queue,
  which Mesa's WSI reads on a wait thread of its own for as long as it holds
  the copy (`wsi_display_wait_thread`, started at the first acquire that
  waits and stopped by `vkReleaseDisplayEXT`), and one set of client
  caps: the backend's descriptor carries `DRM_CLIENT_CAP_ATOMIC` from the
  open (`kms_atomic_enable()`), which the legacy calls it makes do not
  mind, and so does Mesa's view of the shared file. The queue is the
  hazard. A flip of the backend's still queued
  when the copy is lent -- the copy path's last, whose event
  is read only at the next frame without vsync -- is read by Mesa as one
  of its own images and its `user_data` -- then the window's address, today a
  token, where the driver's is an image's -- dereferenced
  (`wsi_display_page_flip_handler2`, Mesa 26.0.8: a segfault in RADV at
  `image->chain` on this desktop's console, at the move back to the
  display path); and the driver's last flip, in flight when the display was
  released and the thread stopped, counted as the backend's first,
  and the flip after it found the CRTC busy and the copy path was refused for
  good. A completion is now matched by its flip's token (`flip_complete()`) and
  a busy CRTC is a frame dropped, so the second is closed twice over; for the
  first, the backend waits its pending flip out and empties the queue
  before the descriptor can be lent (`present_window_renew`,
  `FLIP_DRAIN_MS`), and empties it again after each mode set, which the
  kernel completes only once every flip before it has
  (`events_drain()`). A lease gives the driver a descriptor with a queue of
  its own and closes the sharing for good, so the drains are the `dup`'s
  alone: a card with no atomic support, or a lease refused. The display is
  for a window alone: a host with a second draws by the copy path (*A second
  window*), and while the window that has it holds the `dup`, another
  window's copy path skips its frames, neither flipping nor setting a mode,
  until that display is let go at the remake the second window asks for or
  its window closes (`display_lent_elsewhere()`): the queue is the same one.
  `vkGetDrmDisplayEXT` names the display by the connector the backend chose,
  a hardware device is asked before a CPU one (a software device takes any
  descriptor it is lent), and the device that took it is
  the only one `pick_device()` may choose (`RendererState::surface_phys`),
  which asks no device more where the one holding the display already
  takes it. The mode is the one of that size with the nearest refresh -- and
  of a size and a refresh alike, the one at the selection's place in the
  kernel's order (`kms_vk_mode_rank()`), since Mesa's refresh counts no
  interlace and the kernel sorts 1080i60 before 1080p30 -- the plane one that
  can show the display and shows no other,
  and `vkReleaseDisplayEXT` hands it back before the instance goes. The display
  swapchain flips on vblank under FIFO, so the present is the throttle and
  `invites` is false, as everywhere but on Wayland.
* *A CPU copy into dumb buffers*, where no device will take the display.
  Feared as a second present path through the renderer seam, which every rule
  of *The frame* would have to hold for twice, and built without one: the
  bridge makes a `VK_EXT_headless_surface` instead, so acquire, present,
  rebuild and loss are the swapchain's as everywhere else
  (`RendererState::present_copy`). Each image's command buffer ends with a copy
  of it into a host-visible buffer, out of `PRESENT_SRC` and back; after the
  present the render thread waits for the frame's fence and hands the pixels to
  `FnlBackendVtbl::present_pixels`, the one seam entry it added. The backend
  copies them into a dumb buffer not on screen -- one of two, and a third
  where a frame is held behind a flip still pending -- and page-flips; the
  first frame sets the mode, so the console stays until there is a frame to
  replace it. Under vsync it waits for the flip's event, which makes
  it the throttle a FIFO present is; without it nothing waits and the flip
  is still the vblank's, the newest frame done before each vblank the one
  flipped, as a mailbox replaces one (*Vsync off holds the newest frame*,
  below). The readback's buffers are
  device-scoped and sized for the largest extent yet, for the per-image instance
  buffers' reason. The bridge's extensions are optional for this: it asks for
  the display set and the headless one together, and takes whichever way the
  loader and the devices allow, saying at open where it is the copy. A device
  that presents to no headless surface either copies from images of the
  renderer's own (*Moving to another GPU*). Where the device is the card's
  own GPU it writes the frames into the dumb buffers itself, and neither the
  readback nor the CPU's copy is made (*The copy path's frames are written
  where they are shown*).

**PQ is the copy path's, and the output is told what it shows.** An HDR
ask on an output that can show it takes the copy path whatever device
would have taken the display: the colour statement is the connector's,
and a display surface hands the frames to the driver, where none of it
reaches the kernel. The backend answers whether the output can take it —
`VkBridge::display_hdr` is `kms_display_hdr()`, which `hdr_available()`
asks before it lets a surfaceless window present PQ, and `surface_kms.c`
sets `present_copy` before the display is acquired. The answer is yes only
where the EDID's CTA-861 extension carries the HDR static metadata block
with ST 2084 among its EOTFs, and the connector has `HDR_OUTPUT_METADATA`
(`output_edid_probe()`, the EDID read from the connector's `EDID` property
blob). Every block the blob holds is walked, not the count its base block
gives: an HDMI 2.1 sink says one extension there for older sources and the
rest in its EEODB, which the kernel reads whole. The frames then go into
images of the renderer's own — a headless surface lists the driver's
formats, and none of them is a 10-bit PQ pair to encode into — and the
readback arrives ten bits a channel (`FnlPixelFormat::PIXELS_RGB10`).

The scanout pair follows the colour the renderer published: `XRGB2101010`
dumb buffers where it is PQ, `XRGB8888` where it is not, made again when the
answer changes (`scan_fourcc()`; the 10-bit one needs its fourcc, so it goes
by `ADDFB2`, where the 8-bit one keeps the legacy add). The two 10-bit
orders are the same bits the other way round — the readback's `A2B10G10R10`
has R in 9:0 and the scanout's `XRGB2101010` has it in 29:20 — so the copy
swizzles and never memcpys (`scan_row()`). With the mode that first shows a
10-bit pair the connector is told what it shows: `max bpc` 10, `Colorspace`
BT.2020 RGB, and an `HDR_OUTPUT_METADATA` blob of static metadata type 1 —
EOTF ST 2084, BT.2020's primaries and D65, the peak its EDID names (else a
1000-nit master) and a 0.0001 cd/m² minimum; an 8-bit pair takes the
metadata and the colorspace back (`scan_hdr_apply()`, `scan_hdr_clear()`).
Those properties go in the mode set's own commit (`KmsSetPart::conn_props`):
set alone, each is a blocking commit of its own, and a driver may make a mode
set of a change of colourimetry or of metadata from none to some, so as many as
three resyncs of the monitor could come before the one the set is. A commit
refused with them is made once more without, the statement written alone
first, so a property the driver will not take is not a timing or a squeeze
refused; the legacy set writes them alone. A window's close takes the statement
away before the console is put back, not after it on a console already shown
under BT.2020 and PQ. Not yet run on an HDR panel.
The peak is published with the window, before any renderer settles, and again
wherever its mode or output changes (`publish_mode()`), so a
scene tone-maps to the panel rather than to the 1000-nit default.

**The commits are atomic where the card has them.** `kms_atomic_enable()`
sets `DRM_CLIENT_CAP_ATOMIC` on the card's descriptor at open and reads each
CRTC's primary plane and the property ids a commit names by name
(`kms_atomic.c`), each object's property list read once for every name asked
of it (`at_props()`; a list a name was 889 ioctls for elitebook's card,
182 now). A mode set is then one `DRM_IOCTL_MODE_ATOMIC` -- not asked first
with `TEST_ONLY`: a commit the driver refuses applies nothing, so its refusal
already comes before the screen changes, and amdgpu's check is 13 ms of
bandwidth validation, paid twice where it was asked twice -- naming the
CRTC's `ACTIVE` and `MODE_ID` (a blob, freed once the commit has issued), the
connector's `CRTC_ID` and the plane's `CRTC_ID`, `FB_ID`, `SRC_*` and
`CRTC_*`; a page flip names the plane's `CRTC_ID` and `FB_ID` and moves the
second alone. The output a window leaves is unbound and switched off in one
commit, and the console's return at close is that same set. A driver with no
atomic -- nouveau without `nouveau.atomic=1` -- is found at open and keeps every
legacy `SETCRTC` and `PAGE_FLIP` this section describes, and a mode set or a
flip the atomic commit refuses is tried once more by the legacy call before it
is taken as refused.

The connector's other properties stay legacy sets: the PQ statement's three
(`scan_hdr_apply()`), and the display path's darkening of an output by setting
the connector's DPMS off, which keeps the connector bound to its CRTC, because
Mesa takes a bound connector's CRTC and the primary plane it chose first
(`kms_output_off()`); the atomic unbind lets the connector go with the CRTC.

The cursor has a commit of its own, over the cursor plane the open found on
the CRTC it drives (`drm_plane_type.CURSOR`, one a CRTC may show and no two
CRTCs the same). A shape and its place go as one commit naming the plane's
`CRTC_ID`, `FB_ID`, `SRC_*` and `CRTC_*`, the place the corner
`pointer - hot spot` the legacy ioctl took, so the hotspot cap
(`DRM_CLIENT_CAP_CURSOR_PLANE_HOTSPOT`) buys nothing and is not asked for.
A glyph's dumb buffer is wrapped in a framebuffer at its first show
(`DRM_IOCTL_MODE_ADDFB2`, ARGB8888) and both go at close, and the plane is
emptied by a commit of its own when the shape is hidden or the window leaves
the output. A CRTC with no cursor plane is the legacy `DRM_IOCTL_MODE_CURSOR`'s,
and so is a commit the kernel refuses, that once: a refusal can be a race with
the render thread's mode set, and `EBUSY`, a flip or a cursor commit still
pending on the CRTC, is no word about the plane. Three refused with none taken
between make the legacy ioctl the window's for its life (`cursor_legacy`), one
log line saying so.

**A move is the legacy ioctl's (2026-11-27).** On the display path the
commit is made synchronous, so that none of ours is left pending for Mesa's
NONBLOCK page flip to be refused on, which Mesa answers as a lost surface
(07807f3, 2026-11-24; the copy path flips through the backend's own lock, and
its cursor commits stay NONBLOCK) — and a synchronous commit waits for the
CRTC's flip. A move of a shape already on the plane was therefore shown at the
place the pointer had at a vblank, up to a frame and a half old under steady
motion, and the commit held the CRTC's modeset lock while it waited, with every
other commit of the card behind it. A move of an unchanged shape now goes as
`DRM_IOCTL_MODE_CURSOR` with `DRM_MODE_CURSOR_MOVE` alone. It is the legacy
cursor's fast path -- i915's `intel_legacy_cursor_update()` writes the plane
under vblank evasion and makes no commit at all -- and the core completes its
`flip_done` at once (`legacy_cursor_update`), which is exactly what a NONBLOCK
atomic commit cannot do and why one was not the answer. Measured on schenker's
eDP, the harness's hands circling the window: the pointer's motion 8.2 ms old,
mean, against 17.2, and the frame the latch reads it for shown 22.9 ms after the
event against 39.4. A MOVE-only call uses the plane's current framebuffer,
so a plane set atomically moves the same way; a driver that refuses it says
so once and every move after that is the synchronous commit, as before.

The MOVE is sent by the mover thread (`cursor_mover()`), as that commit is,
and not by the pump: it is fast only where the driver takes it
asynchronously. amdgpu does not while the primary plane leaves part of the
CRTC uncovered, which a mode change on the display path left behind until
the take-back set the mode (below). Measured on elitebook (2026-12-05,
kernel 7.3.7, 1 kHz uinput motion, the CRTC at 1920x1200): with a
1920x1080 plane on it, each MOVE took 33 ms, median, and amdgpu_dm's
tracepoints showed every cursor commit run the whole atomic check
(`async_update=0`), 49 in a second, the render thread's flips falling from
60 a second to 26; with the plane covering the CRTC, 0.05 ms, and all
1,001 cursor commits of the second left the check at its async return.
With a move a report on the pump, the cursor fell far behind the mouse and
the keys behind it. The pump posts the newest place and goes on; the
thread sends the newest it holds, no sooner than 2 ms after the last
(`CURSOR_MOVE_GAP_S`, *A move a report* below), so one a gap where the
driver keeps up and one each time a move comes back where it does not.
Where the legacy MOVE is refused, the copy path's moves are the pump's own,
NONBLOCK, as before.

**A move a report.** A mouse at 1 kHz, a uinput device moving the pointer
over the window (2026-12-04, release), keeps schenker's pump at 6.75% of a
core, 67 µs a report, and at 1% at 125 Hz; fpbox's at 5% and 1.25%, the
Pi's at 9.3%, when the pump still made the move. Of schenker's, the
cursor ioctl was a third and the wake from `epoll_wait` another, the reads
4% and the pump's own code 3. With the ioctl the mover's, elitebook at
1 kHz (2026-12-05, release, 1920x1200, three runs of 10 s each, the build
before against the one after): vsync off, the pump 6.5% before and 1.4%
after, the mover 6.4%; vsync on, 8.3% before and 1.1% after, the mover
8.0%. The two together cost about a point more than the pump did alone,
which is about what one more wake a report would cost, and the thread that
reads the keys spends a fifth to an eighth of what it did; every report
still makes its move (3,999 ioctls in 4 s, 0.05 ms median).

**Two milliseconds between moves, not one a refresh.** The plane shows the
place it holds once a refresh, so at 60 Hz all but one of a 1 kHz mouse's
moves in a refresh are never seen, and the mover's cost grows with the
mouse's rate. Of the two ways to bound it, one move a refresh, sent a
margin before the vblank, would cost least, but it needs a refresh clock
per CRTC (on the display path the flips are Mesa's, so the kernel's vblank
queries and a prediction), has no refresh to aim at under a variable one,
follows every mode and output change, and shows a whole frame late
whenever its timer is -- likeliest where a software rasteriser holds every
core, which is where the saving is wanted. The mover instead sends no
sooner than `CURSOR_MOVE_GAP_S`, 2 ms, after its last move, the newest
place each time, and is woken by a post only when it waits for work. A late
wake costs the pointer's age only its lateness there, not a frame.

Measured on elitebook (2026-12-05, release, the build before against the
one after, three runs of 10 s each). The age of the place on screen at each
refresh is read off amdgpu's cursor-update and vblank tracepoints on the
monotonic clock, a uinput feed moving the pointer one pixel a report and
logging each report's time: the latch taken 0.485 ms before each vblank
stamp (the 36 blanking lines of 1920x1200 at 60 Hz), the place there the
last update before it, its age the latch less the time of the report that
made it, 297 refreshes a run. At 1 kHz, a move a report showed a place
0.6 ms old, mean (p95 1.0, max 1.2), against 0.5 for the newest report --
next to nothing added; with the gap, 1.5 ms (p95 2.8, max 3.2), a
millisecond added on average and two at most, at 480 moves a second. The
mover's CPU, vsync off then on: 6.0% and 8.1% of a core a move a report,
3.5% and 4.7% with the gap, the pump 0.9 to 1.4% either way. At 4 kHz,
vsync on: 29.3% a move a report, 4,000 ioctls a second, against 4.7% and
484. On the Pi 4 at 1 kHz: 9.4% with vsync off and on, against 6.0% and
5.8%, the pump 5.3 and 5.0. A pointer's motion-to-photon time is mostly
the wait for the next refresh, half of one on average (8.3 ms at 60 Hz);
the gap adds a millisecond to it and takes the cost off the mouse's rate.

**No framebuffer is removed while a plane shows it, and the console is
given back at close.** The kernel removes a framebuffer that is shown by
disabling its plane (`atomic_remove_fb()`), and where the driver refuses a
CRTC with no primary plane -- amdgpu does -- by disabling the CRTC, which
on this desktop's AMD GPU fails as well: `atomic remove_fb failed with
-22`, a `WARNING` with a stack in the journal and the kernel tainted, once
per move away from Vulkan's display path and once per exit -- six in the
two runs of 2026-10-24 that also found the event queue above (kernel
7.0.0-38, Mesa 26.0.8). Mesa removes a display swapchain's framebuffers
as it destroys it, the one on screen included, so the bridge has the
backend take the output first (`VkBridge::scanout_take`,
`kms_scanout_take()`): a dumb buffer, with the last frame a move read back in it
or black (`scan_fill()`), set on the CRTC the driver chose, at the mode read off
that CRTC -- only a mode equal to the one set makes the set a plane update and
not a mode set, and the driver's pick of the selection's size may differ from
the backend's in its timings. Taken so, the connector stays bound to its CRTC,
which is the state Mesa's next swapchain handles (`kms_output_off()` says what
an unbound one does). Where the selection shown next is another mode of the
same output, the take sets that mode instead, and falls back to the CRTC's
where it is refused: Mesa page-flips onto a connector it has lit and sets a
mode only where the flip is refused, and amdgpu takes a smaller
framebuffer's flip. On elitebook (2026-12-05, read off
`/sys/kernel/debug/dri/1/state`) a switch to 1920x1080 with vsync on left
the CRTC at 1920x1200 with a 1920x1080 plane in its top left, unscaled,
where the copy path's own mode set showed the frame scaled, so the picture
moved at every vsync toggle. With the mode set by the take, the CRTC's mode
is the selection's at every step on both paths, a change of refresh alone
(60 to 40 Hz) included. At the last window's exit, where the open found a
framebuffer and a mode on that CRTC, the console is set back in that frame's
place (`crtc_restorable()`, *Opening a window*), ahead of the driver's removal,
and asked for again at the window's close, which finds it done unless the driver
has flipped a frame since. On schenker's eDP (i915, Mesa 26.3.1, kernel 7.3.5,
2026-12-01), the atomic commits read by `drm.debug=0x10` through nine exits: the
three before this set the panel's plane to no framebuffer and the console came
back 83 to 116 ms after the last flip, and the six after it went from the last
frame to the console's in 3 to 4 ms, with no flip of the driver's later. On
`black` the same day (amdgpu, RADV, two monitors lit, kernel 7.0.0-44) each of
three exits before logged `atomic remove_fb failed with -22` and the `WARNING`,
and none of three after. The backend's own pair is held to
the same rule: a change of size makes the new pair first and frees the old once
the new is on the plane (`scan_old`), and at the last window's close every CRTC
the open found lit is set back to what it showed then (`crtcs_save()`,
`crtcs_restore()`) -- a framebuffer's id names it to every client of the device,
the console's
included -- so the console is on screen before the backend's framebuffers
go, and the kernel's own restore at the last close finds it done; a CRTC
the console will not come back on is turned off, and that restore lights
it. A retired swapchain is freed only after further frames presented on
its successor (`vk_retire_tick()`), by when the successor's image is the
one shown.

That left one path, which two console rounds in three still met at the
move back between outputs: the output the window leaves goes dark by
DPMS, its CRTC inactive and the backend's black frame still on its plane,
and the take-back on the other output, at another size, retired that pair
and freed it -- a framebuffer shown, if only on a CRTC that is off, and
the same refusal. Equal sizes reuse the pair, which is why one round in
three logged nothing. So a pair is never freed while any CRTC shows one
of its buffers (`scan_shown_on()`): it is parked instead
(`scan_release()`), and freed once nothing shows it, or at close after
`crtcs_restore()`, its CRTC turned off first where nothing set that one
back. Measured on `black` (2026-10-24, HDMI-A-1 at 3840x2160 and DVI-D-1
at 1920x1200): three Vulkan rounds, each through the
output list and back, and no `remove_fb` failure, `WARNING` or taint in
the kernel's log, where two rounds of three had logged one before. What
amdgpu still logs, once a round, is `REG_WAIT timeout ...
program_formatter_reset_dig_resync_fifo` at a mode set, which the
console's own mode set at boot logs as well.

**Input is evdev, read by the backend.** Every `/dev/input/event*` the user
may open is classified by what it says it reports: a keyboard has the letters,
a mouse relative X and Y and a left button, a touchpad absolute axes and
a finger tool, and anything else absolute with a button is a tablet or a
touchscreen, mapped onto the output, or onto every window's side by side
where there are several. A node whose sysfs record names no key, relative
or absolute axis is not opened (*Opening a window*). A touchpad is read
as relative motion, a millimetre of finger to eight pixels, unaccelerated;
no tap, no two-finger scroll. The three laptops' pads all give a resolution
(schenker's 108 x 59 mm, aspire's 103 x 75, the thinkpad's 78 x 40), so a
stroke the pad's width is 866, 824 and 626 pixels, a little under half of
each panel. A uinput pad at each one's units a millimetre, dragged under
the testbed on KMS, moved the pointer exactly: 10 x 5 mm to 80 x 40 px on
schenker, 20 x 10 mm to 160 x 80 on aspire, 15 x 7 mm to 120 x 56 on the
thinkpad (2026-10-18). Nothing is accelerated: a curve is a policy, and
libinput's would be a library on the link line. `inotify` on `/dev/input`
finds a device plugged in later, on `IN_ATTRIB` as well as `IN_CREATE`,
since a new node is not the user's to open until udev has set its group;
FreeBSD, with no `inotify`, hears of a node made from devd (`system=DEVFS
subsystem=CDEV type=CREATE cdev=input/...`) and reads it at once and again
two seconds on, since devd's own rules may give it its group after the
notice; a card node made or gone is a GPU's hotplug, as Linux's uevent
is. A uinput keyboard made on fpbox typed into the window 0.3 s later,
three times in three, which a scan every two seconds does one time in seven;
without devd that scan is the rule (`KMS_RESCAN_S`).  `SYN_DROPPED` throws
the rest of the report away and reads the keys held and the buttons afresh
with `EVIOCGKEY`, the keys as focus arriving does on the other backends, and
a pad's or a tablet's axes with `EVIOCGABS`. Each device's buttons are its
own (`KmsInput::buttons`): a resync or an unplug releases what that device
held and nothing another still holds, a button two devices hold is one press
until both let go, and the kernel's repeat of a held button (value 2, on a
node that is a keyboard too) is no press. A press holds the pointer on its
window until the last button is up, as a window server's implicit grab does:
followed onto the next output mid-press, the release went to a window that
never saw the press and the first kept it for good. A window that loses the
pointer even so -- its output gone -- has its buttons released, and the one
that takes it at a close shows the cursor where it last had it. A relative
report moves the pointer from the window's own point, not from where the
last report left the desktop's: a window moved to another output, one to
its left given a narrower mode or closed, or a shorter output's last row,
would otherwise have the pointer jump. A tablet's tool leaving its reach
keeps the axes the report before it left (the wacom driver puts both at 0 in
that report), and a resync routes a tablet's place, before its buttons, only
with a press to come; the tool back in reach is no move from where it left,
so a captured view does not turn by the gap. A tablet's buttons, as its touch,
are held to the report's end, where its place is known: a puck lifted out of
reach with a button held releases it in the report that puts both axes at
0. A button a window releases as it loses the pointer is released on every
device that held it, or another device's release of it on the next window
would be taken for the first one's. With windows side by side the pointer
has somewhere to leave to: the window it leaves is sent `FNL_EVENT_LEAVE`,
which drops its titlebar's hover, and the one it reaches `FNL_EVENT_ENTER`; a
window alone on the display has no outside and gets neither. Only the window
with the pointer is sent motion and lights a hover: one moved to another
output meanwhile keeps its point for when the pointer comes back. The window
a close hands the keyboard to is one on screen where there is one, and so is
the one a rescan hands it to when the keyboard's window is left on no output;
an MCP warp into a window gives it the pointer and the keyboard as a device's
motion would; and only the keyboard's window drops the held accent as a field
closes. `IN_Q_OVERFLOW` on the input directory scans it whole, and so does a
device's removal: a node made again within one wait was announced before the
old one's descriptor failed, and taken for it. A keyboard whose grab is refused
is tried again at every scan, since its holder may let it go, and said once.

**The keyboards are grabbed** (`EVIOCGRAB`). The console's tty reads the
same devices, and a key that reached it as well would be typed into
whatever is logged in there — a getty, or a root shell. A grab is the one
way to keep it out that needs no tty of the program's own; the cost is
that the console switches nothing while the program runs, and that a
program that hangs keeps the keyboard until it is killed.

**The layout is read from xkeyboard-config's own files.** There is nobody
to hand over a keymap, so the console's is built from what names it --
`XKBLAYOUT`, `XKBVARIANT`, `XKBOPTIONS` and `XKBMODEL` in Debian's
`/etc/default/keyboard` or systemd's `/etc/vconsole.conf`, or the latter's
`KEYMAP` through systemd's `kbd-model-map`, which is what an Arch console
has -- the way libxkbcommon builds one for a compositor, with nothing run
and nothing linked (`src/backend/keymap_rules.c`). The names go through
`rules/evdev`, whose rows turn model, layout, variant and options into two
component chains, `evdev+aliases(qwertz)` and
`pc+de(nodeadkeys)+inet(evdev)`: a set of rows under a header that names
the columns matched and the component filled, a cell a literal, a `$set`
or `*`, `%l`, `%v`, `%m` and `%(v)` in a value the names, a value that
begins with `+` or `|` appended and one that does not the component while it is
empty, or put ahead of what was only appended, a set's first match its last
except where options are matched, and the unindexed `layout` column for one
layout and `layout[N]` for several -- libxkbcommon's reading (`rules.c`), which
the sweep below holds the reader to. Each piece of a chain is a section of a
file under `keycodes/` or `symbols/` that says `include "latin(type4)"` for
more, and `keymap_xkb.c`'s tokeniser, the one that reads a compositor's text,
follows those includes: the included section first, so the including
one's own keys land over it, which is `override`, what `+` means and what
every chain the rules write uses; `|` is `augment`, which fills only what
is empty; a `NoSymbol` leaves its level as it was under either, which is
how `eurosign(e)` adds a third level and keeps the two below; `replace`
starts a key over; `VoidSymbol` (`none`) fills a level with nothing, so
that what the base had there stays covered, where `NoSymbol` (`any`)
leaves it, and so does an `XF86*` media key, whose names are another
header's and type nothing; and `:2` on a piece puts it in the second
group. Of a key's type only the level count is read --
`type[Group1]="TWO_LEVEL"` on the key, or a section's `key.type` default -- and
only to cut the levels a type with fewer than four has no room for, which is
what the compiler does with them. A type named for a group is that group's alone
and the unindexed one every other group's, so a key can be two levels in one
group and four in the next; and a piece's types reach only its own
groups, never below the `:2` it was included at; the types, compat and geometry
files are not read at all, since a key's type decides nothing else here (*Text
entry*). Bounds, though the files are root's: fifteen levels of include
(libxkbcommon's own), 256 pieces and 32 files a parse, a megabyte a file and
four in all, and a name that would leave the root refused. A cycle is a depth
that runs out; a file or section not there contributes nothing and is
one line at open, naming it -- unless it is a layout's own, which is no
layout: a typo in `XKBLAYOUT` types nothing rather than `pc`'s few keys.
The modifiers are worked out from the keys held and the role the layout
gives each key's keysyms, group by group -- Shift, Control, Alt, Super,
Caps Lock, Num Lock and AltGr -- since nobody reports them, and the two
locks are toggles the backend keeps and writes to every keyboard's
lights -- read first from the first keyboard with lights of its own, since a
security key or a barcode reader is a keyboard too and answers with every
light off. A key whose plain level the layout leaves empty keeps its usual
code's role, and a group with nothing on a key takes the first group's,
as typing does; the group key's level is read from the modifiers held
before it, so the layout's own Alt under `grp:alts_toggle` does not switch
at every press. A held key repeats by the kernel's own repeat (value 2),
which goes through `app_key_repeat()` as every backend's does.

It had been `xkbcli compile-keymap`, run with a five-second bound and its
text read as a compositor's. That is libxkbcommon's tool, and on
2026-10-24 this desktop's testbed said `no keymap for layout de: xkbcli
did not run`: Debian and Ubuntu ship it in `libxkbcommon-tools`, which
nothing installs by default, and the harness had been installing it on
the laptops by hand; Arch ships it inside `libxkbcommon`. The data the
tool compiles is on every one of those machines regardless -- `xkb-data`
is a dependency of the package that writes `/etc/default/keyboard`, and
`xkeyboard-config` of Xorg and of libxkbcommon -- so the data is the
dependency now: `XKB_CONFIG_ROOT` where it is set (libxkbcommon's and
`xkbcomp`'s variable, which is how NixOS finds it), else
`/usr/share/X11/xkb`, else `/usr/share/xkeyboard-config-2`, else the two under
`/usr/local/share`, where FreeBSD's ports put them. Without the
rules file the components are what every PC model's rows come to;
without the data keys still arrive, text entry types nothing, and one
line says what was not found. Considered and left: opening libxkbcommon
itself at run time through `dynlib.h`, five entry points and an
afternoon, which moves the dependency rather than removing it -- the
library is a toolkit's, installed with GTK, Qt or a compositor and absent
on the console-only machine this backend is for, where the data is
present whenever the configuration file is; `xkbcomp` as a second tool,
which takes the component block but wants the rules read first, after
which nothing is left for it to do; the kernel's own table (`KDGKBENT`),
which wants a console tty the program is built not to have and is a
translation of the XKB one with gaps of its own; and a table of layouts
baked at build time, a shipped list of what is derived on the target
already.

`FNL_KMS_LAYOUT=de(nodeadkeys)` names the layout in the console's place,
`de(nodeadkeys),us` two groups and `de caps:none` the XKB options after a
space -- the four names as one line, the model staying `pc105`, since for
the keysyms it decides nothing but Apple's and Sun's own files; the
testbed's `--layout=` sets it. This backend's alone: under a window
server the layout is the session's, set where the session sets it, and a
program there with the variable in its environment is told so in one
line and types through the session's. The user's own `~/.config/xkb/`,
which libxkbcommon consults ahead of the system's tree, is not read: a
console machine's layout is the system's.

**Group keys.** The backend keeps the group itself, as it keeps the locks,
and a press of `ISO_Next_Group`, `ISO_Prev_Group`, `ISO_First_Group` or
`ISO_Last_Group` (or a `_Lock` of one; XKB's compat map makes every one a
lock) moves it, saying `KMS: typing in group 2 of 2, us`
(`keymap_group_key()`). Which press is one is where the type rule above
gives way: xkeyboard-config's `grp:` options put `ISO_Next_Group` on a
key's second level under another modifier than Shift --
`grp:alt_shift_toggle` writes Left Shift as `[Shift_L, ISO_Next_Group]`
of type `PC_ALT_LEVEL2`, so Shift alone is Shift and Alt+Shift switches --
and read by the four-level rule, Shift alone would switch. So the parser
keeps one thing of a key's type besides its level count: which modifier
selects its second level, Alt, Ctrl or Super for the three `PC_*_LEVEL2`
types and Shift for every other; and that is read for a group key alone.
`ISO_Group_Shift` and `Mode_switch`, which latch only while held, are not
acted on. The round's KMS environments start the program with the
console's layout, `us` and `grp:alt_shift_toggle` where the console's is one
group and not `us` (`bare_start()` in `env.c`), and check that the Y key types
`y` after Alt+Shift and the console's own letter after the next: passed on the
Pi (`de`, V3D) and the thinkpad (`de`, lavapipe) at the first run, and on
`black` (`de`, RADV and radeonsi) in four console rounds.

`ISO_Level3_Shift` prints nothing, so the keysym name table
(`tools/mkkeysyms.c`) had left it out, and `keymap_xkb.c` read right Alt
as an empty key: AltGr was Alt, a shortcut, and typed nothing. The table
keeps the name now and `verifykeymap` holds the symbols files' spelling
of the key (`level3(ralt_switch)`) to it. `verifykeymap` also writes a
miniature tree of its own -- an include chain, a named section beside a
default one, a cycle, a missing file, a key redefined by the includer,
the three merges, `:2`, rules with a `$set`, indexed columns and options
-- and resolves names against it, against the data of the machine it
builds on where that is there, and against damaged copies of both.
`tools/probe/keymapdump.c` prints the keymap for a layout either way,
from the files or from a compiled keymap's text, and `xkbdiff.c` runs
every layout and variant `rules/evdev.lst` names through both and prints
each key the two type differently. Run on 2026-10-24 on schenker
(xkeyboard-config 2.48, libxkbcommon 1.13.2's `xkbcli`): 598 pairs, none
differ, after the four defects the first run found -- the name table's
missing deprecated aliases, `VoidSymbol` read as a level left out, the
short spelling `U458` refused, and no cut to a type's levels -- each a
`verifykeymap` case now. Against X.Org's `xkbcomp` on this desktop 18
pairs still differ, every one `xkbcomp` cutting a merged key to the
levels the overriding file wrote where libxkbcommon keeps the base's, so
`xkbcli` is the reference and `xkbcomp` the stand-in where it is not
installed. The same day the three laptops' KMS rounds typed German's 23
sequences through the files, every check passing, and the override and
its refusals were seen in the log on two of them; and this desktop's own
console boot (amdgpu, `de` `nodeadkeys` in `/etc/default/keyboard`, the
configuration that had found no `xkbcli`) typed its 21 -- the acute and
grave key as spacing marks, the circumflex key its sign -- with Vulkan,
driven as a bare machine of the harness's. The round
types the console's layout where it has a table for it
(`known-layout`, `known_layout()` in `stress.c`): for `de`, seventeen keys
and chords -- y and z swapped, ß, the umlauts, the 102nd key's `<>|`,
AltGr's `@€{\`, Shift's `§/°` -- and six dead-key sequences, the acute
and grave on one key, the circumflex, an accent alone by Space or by the
same key twice, and a letter it does not go on. All 23 typed as the
legend says on all three of the thinkpad's servers: KMS; weston, which
shares the composer and gets the layout through `weston.ini`; and Xorg,
through `x11_keys.c`'s own XKB reading. A device there keeps the keymap it was
made with, which is the server's default, US -- left so, every key types its US
legend -- so `bare_up()` starts Xorg with an `InputClass` of
the console's layout for every keyboard, the round's uinput one among them
(`-configdir`), and gives the core keyboard the same by `setxkbmap`.

**The pointer is drawn on the cursor plane.** Nothing else draws one on a
bare output. A dumb buffer of the size the driver asks
(`DRM_CAP_CURSOR_WIDTH`, 64 by default), wrapped in a framebuffer, and one
atomic commit puts it on the CRTC's cursor plane, which moves without a frame
(*The commits are atomic where the card has them*, above, has the moves and the
legacy fallback). The CRTC is the one driving the connector, found once there is
one, which is the one Vulkan keeps. There is no theme to load shapes from, so
three are drawn from text in `kms.c` — the arrow, the I-beam and the
crosshair — and the rest of `FnlCursor` is the arrow, which says less and
nothing wrong. An output that refuses a cursor is said so once, and the
pointer is then not shown. A cursor goes on a lit CRTC only
(`crtc_lit()`): the copy path switches off the CRTC of an output it leaves,
and coming back the open's guess of a CRTC is off until the render
thread's mode set, where amdgpu refuses a cursor (`EINVAL`) -- which, taken
as the output's answer, hid the pointer for the window's life after the
window moved back to the display path. The recheck after a switch sets it once
a CRTC drives the output.
On `black` since (2026-10-24): no refusal logged, and the pointer seen in
the scanned-out frame after the move back, the arrow's 69 white and 50
black pixels where the echo put it.

The round looks at it (`drawn-pointer`, a capability KMS alone declares):
`kms_grab.c` sets the atomic client capability, which is what shows a
plane's `CRTC_X` and `CRTC_Y`, finds the cursor plane on the CRTC by its
`type`, reads the framebuffer the plane shows, and blends it over the
primary plane's picture. Pictured with the pointer at
a third and at two thirds of the window's width, the arrow's box held
exactly the glyph's 69 white and 50 black pixels where the echo said the
pointer was, and none at the other spot: 40 checks on the thinkpad, none
failed. The round takes it from the difference (`section_drawn()`): against a
picture with the pointer at neither spot, the box of the one it is at has 40
pixels changed or more and the other's fewer than 12.

**The clipboard is the program's own**: there is no other to share one with,
so a paste answers with what a window of it last copied, until that window
closes (`clip_owner`).

**On the thinkpad it is the copy.** Its Ironlake graphics no Vulkan
driver covers, and lavapipe (Mesa 25.0.7) answers `vkGetDrmDisplayEXT`
with `VK_ERROR_EXTENSION_NOT_PRESENT` and lists no display of its own: the
loader advertises `VK_KHR_display` and the acquire extension for the
machine's other drivers, and the entry-point names in lavapipe's library
are Mesa's shared tables, not support. So the line at open is

    KMS: no Vulkan device would take LVDS-1: vkGetDrmDisplayEXT on llvmpipe
    (LLVM 19.1.7, 128 bits) returned VK_ERROR_EXTENSION_NOT_PRESENT (-7);
    drawing offscreen and copying each frame onto LVDS-1

and the testbed draws its moving scene at 30 fps at 1366x734 under FIFO,
read off its own counter in a picture of the panel. The picture is the
framebuffer the CRTC is scanning out, read by root (`kms_grab.c`), which
is what the round takes as `composited`: 39 checks (40 with the
pointer's, above), none failed, five not applicable, the titlebar seen on
the screen itself, gone in fullscreen and back; `asan`, `tsan` and `gc`
are the same 39 each, none failed, under the validation layer, which is
the readback's barriers checked too.

Where the CPU may not map the framebuffer, the GPU reads it. amdgpu
refuses both `MAP_DUMB` and the mmap of the PRIME-exported dma-buf
(`EPERM`) for an image made in VRAM with no CPU access -- RADV's scanout
images on KMS, and mutter's -- so `kms_grab.c` then exports the image,
imports it with its format, modifier and every plane, and draws it into
an 8-bit framebuffer of its own to read back (`gpu_read()`), through
Mesa's EGL and GLES alone, opened by `dlopen()`, since NVIDIA's would be asked
about an AMD or Intel buffer. Drawn rather than read where it is: an imported
image need not be renderable, and mutter's 10-bit
XRGB2101010 scanout is incomplete as an attachment, while every image a
driver imports it samples. On this desktop, RADV's 3840x2160 scanout on
the console and mutter's under GNOME, 0.3 s a picture, and whole: the
copy is one GPU pass, so no flip lands in the middle of it as one can in
a mapped buffer read row by row.

`pace_sweep.c` has the thinkpad's three servers side by side, release, 12 s a
cell, CPU over 6 s of it, `MESA_VK_WSI_DEBUG=noshm` for Xorg and
`repaint-window=10` for weston (below):

| sizes/s | `bare@thinkpad` (Xorg) | `weston@thinkpad` | `kms@thinkpad` |
|---|---|---|---|
| idle | 0 fps, 0.3% | 0 fps, 0.2% | 0 fps, 0.2% |
| 5 | 20 fps, 21.4% | 20 fps, 22.5% | 0 fps, 0.2% |
| 15 | 20 fps, 67.1% | 30 fps, 70.5% | 0 fps, 0.3% |
| 30 | 60 fps, 97.6% | 60 fps, 120.4% | 0 fps, 0.3% |
| 60 | 60 fps, 106.3% | 60 fps, 140.3% | 0 fps, 0.5% |
| 250 | 60 fps, 117.0% | 60 fps, 141.2% | 0 fps, 1.8% |
| border | 42 fps, 270.8% | — | — |

The KMS column is the window that is its output: every size asked for is
refused, so nothing changes and nothing is drawn, and the column says only
that asking costs under 2% of a core at 250 a second. weston follows Xorg
up the rates on the same lavapipe, at a fifth more CPU at the top, and
at 15 a second it presents half as many frames again for the same CPU.
Neither has a border row: the harness drags no edge there.

**The copy path costs what Xorg's present costs.** `draw` is the row that
times a frame rather than a size: `fenestal-dev pace --draw` asks for every
frame and no size, so each is recorded and presented. Idle and draw, every
column, release:

| | idle | draw |
|---|---|---|
| `wayland-vulkan` | 0 fps, 0.3% | 59 fps, 6.3% |
| `x11-vulkan` | 0 fps, 0.3% | 60 fps, 6.2% |
| `@schenker` (GTX 1050 Ti) | 0 fps, 0.5% | 60 fps, 6.5% |
| `@aspire` (GTX 960M) | 0 fps, 1.0% | 60 fps, 6.2% |
| `bare@thinkpad` (Xorg, `noshm`) | 0 fps, 0.3% | 60 fps, 70.9% |
| `weston@thinkpad` | 0 fps, 0.2% | 60 fps, 61.8% |
| `kms@thinkpad` (copy path) | 0 fps, 0.2% | 60 fps, 68.7% |

On the thinkpad the copy path holds the panel's 60 Hz at 68.7% of a core,
against Xorg's 70.9% for a smaller window (1280x754 to the output's
1366x768): the readback, the fence wait and the flip cost no more than
Mesa's `noshm` present into an X server. Most of either is lavapipe's
frame, and weston's 61.8% is the same frame handed over as `wl_shm`.

**The display path, measured on the laptops (2026-11-05, `bench_sweep.c
--hands`, three runs a machine, Intel's GPU on its own panel at
1920x1080):** 60.0 fps with p99 16.8 ms and a 1% low of 59, where the
copy path's flips read 58.5 to 59.2 with p99 33 and a 1% low of 30;
2.70 to 2.73 ms of GPU and 0.6 to 0.7 of CPU a frame against the copy
path's 2.29 to 8.64 and 2.4 to 2.9; and 20.5 to 20.6 ms from latch to
screen against the copy's 8.7 to 12.7. The two ways trade: the queued
frame costs the display path the quickest present and buys it a cadence
with no doubled intervals and a quarter of the CPU, which is the
readback the copy pays. The GPUs differ with the way -- only Intel's
takes the display, since NVIDIA's 580 names none beside Intel's panel
(*Moving to another GPU*) -- so the GPU figures read as the device's
and the CPU and cadence as the path's.

A column measures the renderer and GPU it names, ranked machine or not:
every program the harness starts has `FNL_GPU_RANK=off` (`env.c`), and a KMS
column on a kernel driver `FNL_GPU=nvidia` with it (`pace_sweep.c`).

**Vsync off is FIFO on the display path.** Mesa's display WSI offers one
present mode: `wsi_display_surface_get_present_modes()` appends
`VK_PRESENT_MODE_FIFO_KHR` and nothing else (read on Mesa's main; the
WSI is common to Mesa's drivers, and `anv` is the one measured). Vsync off,
which is how a window starts, asks for MAILBOX, then IMMEDIATE, and keeps FIFO
where neither is offered (`choose_present_modes()`), so a display surface
presents at the refresh whatever `FNL_VSYNC` says. Measured by `fenestal-pace
--draw --no-vsync` (now `fenestal-dev pace`), which names the mode it ended on:
`kms@aspire` and `kms@schenker` 60 fps at 1.5 and 4.1% of a core, the 16.5 ms a
frame all in `wait` -- FIFO's acquire -- and none in the frame policy's pacing,
with `FIFO` on the closing line. The copy path is not held: its surface is a
headless one and the flip is the backend's, and `kms@thinkpad` reached
184 fps at 217% on lavapipe. `fnl_present_mode()` says `FIFO` on the
display path while `FNL_VSYNC` says off, which is the two answering
their own questions: what was asked for, and what the surface gave.

So the frame loop paces by the second (2026-12-04). Pacing by the first left
such a turn unpaced -- no late latch, no display hold, the period sat out in the
acquire -- so the window that starts with vsync off was the one that showed its
input latest, 32.8 ms from latch to screen on elitebook against 20.8 with vsync
on. The renderer says whether the swapchain in force waits for the display
(`FnlRendererVtbl::present_waits`: FIFO or FIFO_RELAXED, not on the copy path
or with no surface), and the loop paces a turn where it does as a vsynced one;
the swapchain's rebuild and the frame-rate cap still read what was asked for, so
a cap set under the refresh still holds. Measured in the table under *So on X11
a frame is held*: 4.8 ms with vsync off as with it on.

**So vsync off takes the copy path, and vsync on the display path.** Asked
for vsync off, `create_surface()` in `surface_kms.c` asks for no display
and draws on the headless surface. The frames then come at the rate the
frame-rate cap allows, as on a window server, and the newest at each vblank is
flipped (*Vsync off holds the newest frame*):
elitebook's testbed runs at 360 fps under the default cap, 144 under
`FNL_MAX_FPS=144`, and 2341 with no cap, against 60 on the display path
either way. A change of vsync while the window is open is a change of path
(`VkBridge::path_stale`). The swapchain reads as stale
(`vk_present_mode_matches()`), and its rebuild has the surface made again
(`recreate_swapchain()`), the display let go or taken back. Only a copy path
taken for vsync, or for a mode shown squeezed or at a computer's timing, goes
back to the display (`copy_for_vsync`, `copy_for_fit`), once neither holds and
no HDR ask would take the copy path again: one taken because no device takes
the display, for a second window or for HDR stays where it is. So does one
taken for vsync while a second window holds every window to the copy path
(`copy_held()`): asked anyway, the first vsync on in each window of two made
its surface again and rebuilt the device under both windows, only to find no
display to take -- one step of 67 to 83 ms in the window switched and 267 ms in
the other, on black (2026-12-06), where every later switch between vsync off
at 360, vsync on and no cap showed one refresh at a time. With `copy_held()`,
the same 36 switches in each window showed no device rebuilt and no step over
33.4 ms, one refresh missed -- 6 times in the 1.5 s after a switch and 4 in the
quiet 1.5 s after that. The move drains the backend's last flip before the
display is lent the node (`present_window_renew()`, as at a move between GPUs).
The descriptor Mesa is lent shares the open file's event queue, so a completion
still owed would be read by the driver's thread and handed to its handler
as an image of its own: RADV segfaulted there in `drmHandleEvent` at the
first move back, until the drain. Each move pays a mode set, amdgpu's 49 ms
plane change on elitebook (*What is left of KMS's open and exit*). The
readback this costs is the next paragraph's to avoid. An IMMEDIATE on the
display path would want `DRM_MODE_PAGE_FLIP_ASYNC` in Mesa's WSI, which it
does not have (26.0.8, main, 2026-10-24).

**A move between the paths keeps the device** (`path_switch_keep()`): the
GPU is the same either way, so the surface, the swapchain and the frame
slots that named it are made again and nothing else. Rebuilt whole, as a
surface lost is, the device cost one window alone on black (2026-12-06,
blink off, three switches each way on each monitor) 118 to 134 ms without a
frame drawn going to vsync on and 51 to 84 going off: traced, the device
torn down, every GPU listed again with llvmpipe, Mesa's display path reading
every connector, property and plane, the device and its objects made anew;
the kernel's commits were 0.5 and 0.75 ms. Kept, all 36 switches: 82 to 93
ms without a frame drawn to vsync on, 68 to 81 of them the display surface's
making, which is Mesa's; 10 to 42 going off, the keep 5 to 24 ms of it. On
the screen, one step of 83 to 100 ms going on and 67 to 83 going off; a
switch that keeps the path, the cap to none and back, shows one refresh at a
time. Where the new surface wants another queue or format, or is another
device's display, the device is made again on it as before. The device asks
for the driver's present stamps whichever way it is made on
(`VkBridge::driver_stamps_any`), the display path's swapchain alone asking
them of the surface, so that a device kept from the copy path still stamps
the display path's frames.

**Going to the copy path, the display path's frame stays up until the copy
path's first replaces it** (`vk_handover_begin()`). The output was taken
back before the driver's swapchain went (`kms_scanout_take()`), with a
frame of the backend's own, which is black unless a GPU move read the last
one back: traced on black, the driver's last frame, then a refresh of
black, then the copy path's first frame at the next. Now the swapchain,
the surface made on it and the display are set aside unreleased
(`VkBridge::display_keep`), the copy path's surface and swapchain are made
beside them, and its first frame takes the output by a commit that waits
for its vblank and asks for no event (`BackendState::set_quiet`): the
descriptor lent to the driver is still read by its thread, and an event of
ours read there is what RADV faulted on (`kms_present_window_renew()`).
Once that set is made, the driver's objects go and the display is
released, before the next frame's flip asks for an event. A set not made
in half a second -- refused, or a hold that drops every frame -- has the
backend's own frame take the output after all, as before. The bound is
time, not frames: with vsync off and no cap the testbed draws hundreds a
second and the hold shows only the vblank's, so eight frames ran out
before a set was tried, once in six switches. Traced (2026-12-06, black,
DP-1): the driver's last frame at 3 ms, the quiet set at 25 returning at
the vblank of 37 with the new frame, the driver's framebuffers removed
after it; no black, the driver's frame held one refresh longer instead. All
36 switches again: 10 to 34 ms without a frame drawn going off, the
fallback never taken.

The count of frames shown said 67 to 83 ms for that step, where the screen
showed 33: the driver's stamps come a frame or two after their presents
and went with its swapchain unread, and a mode set's completion reported
no frame shown. The set-aside swapchain's stamps are now read before the
copy path's first frame is shown (`vk_handover_stamps()`), with the count
of them owed and their time domain kept from it, which the next
swapchain's making resets. And a set on a CRTC already scanning out its
timing (`crtc_timing_same()`) counts its frame, at the vblank it returned
at or its completion's: it is a frame's change, shown at the next vblank
as the trace showed, where a set of another timing has the monitor sync
again and still counts none. All 36 switches, both monitors: 33 ms going
off, the trace's figure, and 83 to 100 going on, as before.

**Going back to the display path, the display is kept on a lease, and the
switch's own work is 2 ms.** The 83 to 100 ms going to vsync on were
Mesa's: each of its questions about a display found again --
`vkGetDrmDisplayEXT`, the planes, the surface's formats -- began by probing
every connector its descriptor shows, a detect and a read of the monitor's
EDID, 15 to 20 ms each on black's DisplayPort and 11 to 15 on its HDMI, five
of them to a switch (traced with stacks, 2026-12-06). Keeping what the
driver answered across the copy path was tried first and faulted: Mesa
frees a display it imported when it is released (`wsi_ReleaseDisplayEXT()`),
and the handle kept dangles. Keeping the display acquired instead needs the
driver's descriptor to be a file of its own, since its thread reads that
descriptor's events for as long as it holds a display, and on a duplicate of
the backend's those are the copy path's flips. So the driver is lent a lease
of the output -- its connector, the CRTC that drives it and that CRTC's
primary plane (`kms_lease_make()`; the call's flags take `O_CLOEXEC` and
refuse `O_RDWR`) -- a lessee whose events are its own and which sees the
leased connector alone; the backend, the lessor, still commits to all three.
That alone made the first switch 49 to 51 ms on DP-1 and 38 on HDMI-A-1. The
display set aside for vsync off is then parked (`display_let_go()`), kept
acquired, and taken back as it is (`acquire_display()`) where the output
still shows the selection it showed, on the CRTC it leased, at that
selection's own timing (`kms_lease_shows()`): Mesa's connector is still lit
for it and flips with no mode set, so after a squeeze's or a computer's
timing, which only the copy path sets, it is let go and found again. One
probe was left, Mesa choosing the CRTC again because its last swapchain on
the display went (`wsi_display_setup_crtc()`), and a thread asking for the
parked display's formats has it chosen at once (`crtc_ask()`). A swapchain
kept on the display to hold the choice would cost the mode's images, which
Mesa test-commits at the mode's size: two at black's 4K are 63 MiB, and one
of 64 pixels square fails that test and leaks the reference that holds the
choice. And the frame after every switch made the swapchain again before a
frame went to it: the rebuild that finds the path stale asks for the size
again, and the switch left that asked (`path_switch_keep()` now answers it,
as a whole rebuild does). Measured (2026-12-06, black, both monitors): the
switch's own work 2 ms going on and 1 going off. Going off, where every
switch missed a refresh, about one in ten still does, 6 and 8 in 80 over two
runs: the copy path's first frame, its set waiting for its vblank, lands one
late, which is owed (`TODO.md`). Going on, the first switch, which acquires,
is 50 to 67 ms on the screen, and after it two more waits each cost a
refresh. The turn that finds the path stale draws nothing, and the new
swapchain's first frame was spaced a period from it (*A recovery's swapchain
takes its first frame unspaced*). And the copy path's frame held for its
vblank (*Vsync off holds the newest frame*) was dropped at the switch, lest
its moment come onto the CRTC the display path is setting: where the switch
came in the last milliseconds before that vblank, the display path's first
frame could not be drawn by it either, and the vblank showed nothing new. It
is flipped at the switch instead, while the CRTC is still the copy path's,
and waited out with the flip before it (`kms_present_window_renew()`), and
at its moment where vsync went on after it was held (`kms_present_due()`).
40 switches each way on each monitor, with both against without the second:
a refresh missed going on at none of 78 switches, against 19 of 78, the
first left out; going off at 8 of 80 against 6, which neither touches.


**The copy path's frames are written where they are shown.** Where the
device that draws is a GPU, the backend's dumb buffers are its scanout
too: each is exported as a dma-buf (`kms_scan_dmabuf()`,
`DRM_IOCTL_PRIME_HANDLE_TO_FD`) and imported as a buffer's memory
(`VK_EXT_external_memory_dma_buf`), and the frame is copied by the device
into the one the backend flips next. The CPU's copy of the readback into the
dumb buffer is gone, 9 MB a frame at 1920x1200. The GPU may be the card's own
or another card's: NVIDIA drawing for the panel on Intel's card writes the
buffer across the bus, and the display reads what it wrote. NVIDIA's driver
(580) takes another card's buffer only as a dedicated allocation, and
refuses it otherwise with `VK_ERROR_OUT_OF_DEVICE_MEMORY`; every import is
dedicated, which Vulkan 1.1, that the import rests on, has every driver take.
A device with no DRM node of its own by `VK_EXT_physical_device_drm` is a
software rasteriser, whose import of a dma-buf would write through the
dma-buf's own mapping, with the CPU's caches between it and the display. It
writes through a mapping of each buffer that the bridge makes as the backend
makes its own (`kms_scan_map()`), imported as host memory
(`VK_EXT_external_memory_host`), which takes the readback's copy and the
CPU's in one. A GPU is not asked that way: its import pins the pages, and a
mapping of a DRM buffer has none to pin. Each buffer has a page past its
frame (`KMS_SCAN_SPARE`), the framebuffer its frame's rows alone: V3D asks
for 256 bytes beyond a buffer's size to import it, and refused, the Pi read
back. Its images may be the swapchain's or
the renderer's own, NVIDIA having no headless surface. The frame's bytes must
also be the buffer's: a BGRA8 frame into an XRGB8888 pair. HDR's 10-bit PQ
is converted by the CPU and keeps the readback. The buffer
changes from frame to frame and the image's command buffer is reused, so
the copy is a command buffer of its own, recorded each frame and submitted
with the image's (`scan_record()`). Recording it is 12 to 24 µs a frame on
schenker (2026-12-04), so one kept for each buffer and submitted again would
save 0.1% of a core at 60 Hz and under 1% at 360, and none is kept. The
backend chooses the buffer before
the submit (`kms_scan_direct()`, which is `kms_scan_begin()`'s choice:
one on no plane, no flip's and holding no frame) and flips it after the fence
(`kms_scan_direct_show()`), so nothing is written into a buffer on
screen. The release to `VK_QUEUE_FAMILY_EXTERNAL` after the copy, and the
take back before the next one, are what has the driver make the writes
visible to the display engine. An import that fails gives the direct copy
up for the device, with one line, and the frames are read back again;
`FNL_FAULT=kms-no-scan-import` forces that.
Measured on elitebook (Radeon 760M, 1920x1200, release, the testbed's CPU
share by its port):

| vsync, cap | read back | written in place |
|---|---|---|
| on (display path) | 60 fps, 4.5% | 60 fps, 4.3% |
| off, 360 | 360 fps, 19.8% | 360 fps, 6.7% |
| off, 144 | 144 fps, 12.2% | 144 fps, 4.1% |
| off, none | 793 fps, 36.6% | 2341 fps, 21.9% |

The scanout grabbed (`kms_grab`) is the frame. The validation layer said
nothing in the gc tree, and the asan tree ran ten moves between the paths
clean.

And on the two Intel laptops (2026-12-04, release, eDP 1920x1080 on i915,
NVIDIA 580, Mesa 26.3.1), the testbed by its port: the library before vsync
off took the copy path and the GPU wrote it, against now. Intel's vsync off
was then held on the display path at 60, and NVIDIA's frames, which take the
copy path always, were read back; Intel's vsync on is the display path in
both:

| | vsync, cap | before | now |
|---|---|---|---|
| schenker HD 630 | on | 60 fps, 5.9% | 60 fps, 6.1% |
| | off, 360 | 60 fps, 5.9% | 211 fps, 14.9% |
| | off, 144 | 60 fps, 6.2% | 144 fps, 11.6% |
| schenker GTX 1050 Ti | on | 60 fps, 14.3% | 60 fps, 5.2% |
| | off, 360 | 360 fps, 26.2% | 360 fps, 17.4% |
| | off, 144 | 144 fps, 17.9% | 144 fps, 8.8% |
| | off, none | 376 fps, 26.8% | 928 fps, 31.3% |
| aspire HD 530 | on | 60 fps, 7.3% | 60 fps, 7.3% |
| | off, 360 | 60 fps, 7.7% | 195 fps, 17.7% |
| | off, 144 | 60 fps, 7.4% | 144 fps, 13.7% |
| aspire GTX 960M | on | 60 fps, 14.4% | 60 fps, 4.7% |
| | off, 360 | 352 fps, 26.3% | 360 fps, 18.1% |
| | off, 144 | 144 fps, 18.6% | 144 fps, 8.4% |
| | off, none | 355 fps, 26.9% | 637 fps, 27.5% |

NVIDIA's CPU was the readback's copy, 2.1 ms a frame of 8 MB; written by the
GPU it is 0.45, and the copy across the bus is 2 ms of the GPU's. Intel's
copy path stops at 210 and 195 fps uncapped because the GPU does: 4.1 ms a
frame, of which the copy into the linear buffer is about 1.1. Its CPU, 0.65
to 0.8 ms a frame against elitebook's 0.1, is ANV and i915 (half of it the
kernel's): an execbuffer, the syncobj waits, and at the window pass's end a
resolve of the compressed image (`blorp_ccs_resolve`) and a batch buffer
mapped and unmapped each frame. `INTEL_DEBUG=noccs` takes 15% off that CPU
and adds to the GPU's time, so compression stays. The scanout grabbed under
NVIDIA's copy, vsync on and off, is the frame on both machines; the gc tree
under the validation layer and the asan tree ran it clean, and the forced
readback (`kms-no-scan-import`) with it. Ten moves between the paths on each
Intel GPU are clean. The 33 ms hiccup once seen on schenker's NVIDIA copy
path did not come back: ten runs of the readback and ten of the copy, 60.0
presents a second each. What is left of NVIDIA's CPU with vsync on, 6.9% of a
core on schenker by `perf` (2026-12-04, the testbed, kernel included), is
hardly the library's: it and the testbed are a tenth of the samples, the
text's drawing 3.7 of it, against 22% in NVIDIA's driver, 17 on a thread of
the driver's own and 28 in the kernel.

And on fpbox (FreeBSD 15.1, drm-kmod 6.12, drawn by lavapipe with LLVM 19)
and the Pi 4
(V3D 4.2 on vc4, Mesa 26.3.1), both on HDMI at 1920x1080 and 60 Hz
(2026-12-04, release, `fenestal-dev pace --draw`, median ms from latch to
screen and frames a second): fpbox uncapped went from 22.3 ms at 75 fps to
16.4 at 104, every refresh shown, 16.7 under the cap and 16.9 with vsync;
the Pi uncapped from 39.5 at 36 to 15.9 at 117, 476 to 479 refreshes of 480
shown, and 16.0 under the cap. Before, fpbox read back, a third of a core in
libc's `memcpy`, and the Pi read back and flipped as it came (*A flip taken
for a tearing one*, below). The Pi's vsync is the display path, which V3D
does not stamp: it has neither `VK_EXT_present_timing` nor
`VK_GOOGLE_display_timing`.

**The copy path stays on the headless surface.** The renderer's own images
end the window pass in the transfer layout, not the present layout, so they
skip ANV's resolve, and need no acquire and no present. Tried in the headless
surface's place wherever the GPU writes the scanout (2026-12-04, twice each):
elitebook's CPU uncapped went from 22 to 17% at the same 2300 fps, while
schenker's and aspire's Intel fell from 210 and 195 fps uncapped to 155,
their GPU time a frame up by 1.2 ms, and their CPU the same. The headless
swapchain has two images too, so the count is not it. Not taken: the
swapchain stays the one every other backend has.

Except for a software device whose headless swapchain is more images than
two: there the count is it. lavapipe's is at least four (`minImageCount`
4, Mesa with LLVM 19 on fpbox), each copied into on the CPU, and a scene
copied in (`FNL_TARGET_TRANSFER`) catches every image up on what changed.
`copy_surface()` therefore takes the renderer's own two where every device
that would draw is a CPU and its headless minimum is above two, and says
so. On fpbox a game whose picture changes twelve times a second fell from
4.9% of a core to 4.6, and on a second level from 6.1 to 5.5.

**No flip of the copy path tears.** The backend's own flip waits for the
vblank with vsync or without (`scan_flip()`). Vsync off on a window server is
`MAILBOX` where the surface offers it, which does not tear, and on KMS it is
the hold below, which is that: the newest frame done before each vblank,
nothing waiting.

An asynchronous flip (`DRM_MODE_PAGE_FLIP_ASYNC`) was the rejected
alternative, and was vsync off here until 2026-12-06: the frame out at once,
tearing as IMMEDIATE does, the flag on the atomic commit or the legacy flip.
It tore wherever a driver took it -- amdgpu, whose check passes a flip between
two dumb buffers of one size as fast, and on black's 4K panel the testbed's
sweeping bar showed the tear at 345 fps -- so the one backend whose vsync off
tore was KMS, on one driver. Where it was refused (`EINVAL` without
`async_page_flip`, and i915 on a linear buffer, schenker's eDP-1 on kernel
7.3.5 by the atomic commit and the legacy ioctl alike) and where it was taken
and shown at the vblank all the same (vc4, below), the backend fell back to
this hold, with a line, until the next mode set. What it bought was latency:
0.3 ms from latch to shown on elitebook's amdgpu, uncapped at 3636 fps, where
the hold shows a frame at the vblank after it is done, up to a refresh
later. Vulkan's display path is untouched: FIFO is what Mesa offers.

**Vsync off holds the newest frame.** Flipped at the vblank,
each frame as it came, vsync off showed the first frame done after a
vblank, a period old by the next, and dropped every frame done after it,
which found the flip pending. i915 is such a CRTC for the copy path on both
Intel laptops -- "pixel format XR24 / modifier 0x0 does not support async
flip", its KMS debug says: no asynchronous flip of a linear buffer, which a
dumb buffer is -- for the frames of its own GPU and NVIDIA's alike. So a
frame done well before the vblank is now held in the back buffer rather than
flipped (`scan_hold()`), where the loop is due back before the vblank's
margin by the steps it has taken lately. A held frame the next one cannot
be done in time to replace is flipped as it stands; otherwise the next frame
goes into a buffer of its own, a third where the two are taken (*A third
buffer where the hold is*, below), with the held one kept to fall back on,
and where the card makes no third, into the held one where it too is done
before the margin, and is dropped where not (`scan_hold_slot()`).
The vblank is the last vblank flip's stamp a refresh on, less the blanking --
the stamp is the vblank's end and a flip is taken at its start -- or the
kernel's count (`DRM_IOCTL_CRTC_GET_SEQUENCE`) where that stamp is a quarter
of a second old. A loop that does not come back in time, at rest or asleep
on the cap, has the frame flipped at the margin: `FnlBackendVtbl::present_due`
at `App::present_due_at`, which no wait of the frame loop sleeps past. In
bursts of pointer motion at the testbed, its scene stopped, every frame
flipped so was shown, eleven on each of schenker's GPUs. One held when the
window moves off the copy path is flipped then, while the CRTC is still the
copy path's, and waited out (`kms_present_window_renew()`): dropped, a switch
to vsync on in its last milliseconds left its vblank nothing new.

A skipped copy owes another turn before rest (`present_retry`). Where
that turn would otherwise sleep, the copy cannot be skipped on a prediction
of a newer frame: none is due. This reuses the recording and leaves the
retirement countdown alone. A held copy already has its flip deadline.

A frame drawn beside a held one, with time after it for one more, goes
without its copy into the scanout buffer (`scan_skip()`): copied every
frame, the copy cut the uncapped rate by half with NVIDIA's frames and by a
third with Intel's, whose frame with its copy takes 4.5 ms from its buffer to
its show against 2 for a step without. So two frames a refresh are copied:
the first after the vblank, held as the fallback, and the newest that makes
it. One copy a refresh, a step's slack in the fallback's place, kept the
rates (schenker: 495 fps on Intel, 1207 on NVIDIA) for a millisecond more
of age and no frame to fall back on; vsync off is asked for its latency, and
it was not taken. The steps are guessed from the longest of late, kept by 97%
a step (`hold_fold()`), and under the cap from none shorter than its period.
There a loop catches up after a long frame, its steps a cap's period and
then none: the longer of the last and a mean of eight showed the fallback, a
refresh old, at one refresh in four on schenker's Intel GPU, the peak at one
in eight, and with the cap's floor at none. A peak kept for half a second
instead copied so many frames more that aspire's NVIDIA GPU drew 576 a
second where this draws 884. The margin is 0.75 ms: at 0.25 one vblank in
ten went by without its flip on schenker, at 0.5 none on schenker or aspire.

From a frame's latch to the screen by `fenestal-dev pace --draw`, the
median and p95 in ms and the frames drawn a second (2026-12-04, release,
the copy path; 360 is the default cap):

| | vsync, cap | before | now |
|---|---|---|---|
| schenker HD 630 | off, none | 16.5 (17.2), 495 | 6.7 (7.5), 376 |
| | off, 360 | 15.8 (17.0), 360 | 8.0 (8.6), 358 |
| schenker GTX 1050 Ti | off, none | 16.9 (17.2), 1211 | 3.8 (4.3), 1103 |
| | off, 360 | 15.7 (17.1), 360 | 4.4 (5.7), 360 |
| aspire HD 530 | off, none | 16.4 (17.2), 431 | 7.2 (8.1), 324 |
| | off, 360 | 15.9 (17.2), 360 | 7.7 (8.6), 285 |
| aspire GTX 960M | off, none | 16.9 (17.2), 966 | 3.8 (4.6), 884 |
| | off, 360 | 15.8 (17.1), 360 | 4.5 (5.7), 360 |

Vsync on does not hold: 4.6 and 4.7 ms on the Intel GPUs, 6.0 and 5.9 with
NVIDIA's frames, as before. The testbed's CPU share and rate under the
default cap are the same before and after within the runs' spread (15% at
180 to 211 fps on schenker's Intel GPU, 17% at 360 on its NVIDIA, 16 to 17%
on aspire's two). The gc tree under the validation layer ran both GPUs of
both machines clean, uncapped and under the cap, and so did the asan tree
with NVIDIA's driver kept loaded, as the harness keeps it; the tsan tree
ran Intel's, and cannot run NVIDIA's (*NVIDIA's own driver is checked by
ASan and not by TSan*). Ten changes of vsync on each of schenker's GPUs are
clean.

Intel's own GPU still shows a frame sooner with vsync on, on the display
path, than with it off: 4.6 ms against 6.7, the difference its copy into the
linear buffer. A buffer that tears there is a tiled one, which the GPU would
make and the backend import, the other way round from the dumb buffers
(`TODO.md`).

**A third buffer where the hold is.** With two, one on the plane and the
other the held frame's or the pending flip's, a frame the next vblank could
not take -- the last flip still pending, or the held frame flipped in its
place -- had no buffer to go into and was dropped, and the frame after it
began a frame's time late: fpbox's lavapipe, 10.7 ms a frame, showed a new
frame at 257 vblanks of 360. Where the hold is in force the backend makes a
third (`scan_third()`; one the card will not make leaves the two), and a
frame done while the last flip is pending is held for the vblank after that
flip's (`scan_vblank_for()`). The flip's vblank is the first after it was
made, which may have come with its completion still to be read: fpbox's
arrives half a millisecond after it. The held frame's margin bounds the wait
for the next frame's copy (`present_copied()`, which spends
`app_present_due()` from inside its fence wait), so a copy still on the GPU
does not keep the held frame from its vblank. A frame flipped as it comes,
done in the third buffer while one is held, lets the held one go
(`kms_scan_show()`): flipped at its margin after the newer, it put the
screen back a frame -- 31 to 43 stamps out of order in 480 under the gc tree
and the validation layer on schenker's HD 630, and one with it let go.

**The fallback is copied where it alone can be the vblank's.** A frame for
the next vblank with nothing held and no flip pending is the one a wrong
skip falls back on (`scan_skip()`, `alone`): it is copied where a frame
after it still has the time to take its place, and goes without its copy
only where it would itself be the vblank's frame. Skipped as the others
are, it left 8 vblanks of 480 with no new frame on schenker's HD 630 and 12
on its GTX 1050 Ti; copied always, the Pi's V3D, 12 ms a frame at 60 Hz,
showed frames begun 20 ms before their vblank. A frame behind a pending
flip is not that fallback: copied into the buffer a third makes free, it
came straight after the copy the flip showed, and two copies in a row put
the loop more than a period behind the cap, which restarts the cap's
schedule (`frame_cap_wait()`) -- schenker's HD 630 drew 286 frames a
second under a cap of 360, and 358 with that frame skipped. fpbox drew 104
a second at a median of 16.4 ms from latch to screen so, and 95 at 15.1
with it copied, every refresh shown both ways. The same table as above,
with the third buffer and these rules (median ms and fps, uncapped and
under the cap, and vsync's median):

| | off, none | off, 360 | on |
|---|---|---|---|
| schenker HD 630 | 6.8, 373 | 7.9, 358 | 4.6 |
| schenker GTX 1050 Ti | 3.8, 1111 | 4.4, 360 | 6.0 |
| aspire HD 530 | 7.2, 328 | 7.8, 297 | 4.7 |
| aspire GTX 960M | 3.7, 920 | 4.4, 360 | 5.9 |

Every refresh had a new frame, 478 to 481 of 480, and the gc tree under the
validation layer ran schenker's two GPUs, fpbox and the Pi clean, vsync on
and off.

**A flip taken for a tearing one and shown at the vblank.** vc4 on the Pi 4
takes `DRM_MODE_PAGE_FLIP_ASYNC` and refuses nothing, and its completions
come on the refresh's grid, 1 to 17 ms after each flip: the flip waits for
the vblank, and vsync off showed the first frame done after each and dropped
the rest, as i915's vblank flips did before the hold. While vsync off asked
for the asynchronous flip, sixteen completions in a row each more than
0.5 ms after their flip -- a vblank flip made at a random moment completes
that close one time in thirty-three -- were taken for the CRTC's answer, and
it was held as one that refused the flip. With no asynchronous flip asked
for (*No flip of the copy path tears*), there is nothing to notice.

**FreeBSD's vblank stamps are rounded up to the millisecond.** drm-kmod
6.12's flip completions on fpbox carry their vblank's time rounded up to a
whole millisecond, which put the vblank as much later than it was, and a
held frame flipped at its margin of 0.75 ms after it, a refresh late. The
estimate is the earliest of the stamps (`scan_next_vblank()`), each carried
to the newest by whole refreshes and crept forward 50 µs at each -- far more
than a display's clock and the CPU's part by in a refresh, so that the
figure follows a display whose clock runs slower -- and a stamp more than
60 refreshes on starts it afresh. So does one more than 2 ms later than the
figure carried to it (`KMS_VB_RESEED_S`, twice the rounding): that figure is
another lattice's, the timing or the CRTC before a mode set, which the
earliest-of would keep and the creep take 166 refreshes to make up half a
refresh of at 60 Hz, each held frame flipped that much early. A legacy set
publishes its own vblank as the stamp, as an atomic one does.

**A held frame the CRTC is busy for is held again.** A flip at the hold's
margin can meet a commit still pending on the CRTC -- the copy path's cursor
commits are nonblocking and pend to the vblank -- and `EBUSY` then; the frame
is still the newest, and is held for the vblank after rather than dropped for
the one before it to stay on -- wherever it was flipped from: its margin, a
frame that came for the vblank it was held for, or a frame shown unheld
(`hold_again()`). No flip is submitted over one of ours still pending: vsync
switched on between a frame's buffer and its show waits it out, and a refusal
would clear the flag that flip's completion is owed to, the next frame then
copied into the buffer still on screen; a mode set finds it busy the same way.
A window that begins no frame takes back its `set_coming`, and wakes the sets
waiting for it, so none waits the gather out for a set that will not come. A
legacy set waits out the window's own flip too, as the atomic set does. Under a
cap, the loop's wait looks again at a frame held anew as it was shown, rather
than sleep past it to the cap's time. An atomic flip refused `EBUSY` is not
tried again as a legacy one, which is the same commit to an atomic driver. And a
frame whose show is a mode set, or the first of a new pair, goes past the
hold: the vblanks it reckons with are the old timing's, and one it drops
delays the set a refresh, another window's `set_join()` waiting on it.

**A flip's stamp is its vblank's.** Every flip of the copy path waits for
the vblank, and its completion's stamp is that vblank, which the hold counts
the next from (`flip_complete()`). amdgpu's completion of an asynchronous
flip carried the stamp of the vblank before it, which put the frames it
showed before their latch -- elitebook's uncapped median read -7.4 ms -- and
the submit stood for the moment while that flip was made.

**The console stops drawing.** The window takes one output; the console
stays on the others, and in text mode it keeps drawing there -- its cursor
blinks every 200 ms. On amdgpu each redraw is a commit of the card's, and
one in every so many held a vblank flip of the window's past its vblank, so
the frame before was shown a refresh more: the sweeping bar stuttered. On
black's RX 580 (the window on DP-1, the console on HDMI-A-1, 2026-12-06),
`fenestal-dev pace 0 8 --draw` showed a new frame at 452 to 475 of 480
refreshes with vsync off, its p95 from latch to shown 19 ms, and 462 to 471
with vsync on, whose display path is Mesa's. The misses fell 12, 13 or 25
refreshes apart, the blink's period, and each flip that missed was made 0.1
to 1.5 ms before its vblank, as many that made it were; the vblank estimate
was within 2 µs of the stamps, and a margin of 4 ms in place of 0.75 changed
nothing. With the blink off, or the VT in graphics mode, 480 of 480, p95
2.6 ms, vsync on 483 of 483. The asynchronous flip had hidden it.

A program started over ssh is one the console keeps drawing beside, and a
measurement of it there is the console's. The testbed alone on the Samsung
(HDMI-A-1, 1920x1200 at 59.95 Hz, vsync on, Mesa's display path; the
console on the iiyama at 60 Hz; 2026-12-06) stuttered by eye: traced, 133
of about 2,300 atomic commits blocked over 4 ms, to 18, every 200 or 217
ms -- 12 or 13 of its refreshes -- each block 0.17 ms shorter than the one
before, which is the two outputs' vblanks drifting apart at 0.05 Hz; and
with late latching off the same. With the blink off as root
(`/sys/class/graphics/fbcon/cursor_blink` 0) every half second was 16.68
ms and the stutter gone by eye. A round started over ssh on a desk whose
console is up switches the blink off for its length.

So the backend puts the program's own VT in graphics mode (`KDSETMODE
KD_GRAPHICS`) while it holds the card, as Xorg and weston put theirs, and
back to text at the host's close (`console_quiet()`, `console_loud()`): the
console then draws nothing, and its last picture stays on the outputs the
window does not take. The kernel lets a process set the mode of its
controlling terminal alone, so this is a program started on the console; one
started over ssh or by a service has no VT and changes nothing, nor does one
whose VT is in graphics mode already, which is another program's to put back.
SIGINT, SIGTERM and SIGHUP end in the close where the program asked for the
library's handlers (`FnlInitDesc::install_signal_handlers`, as the testbed
does; off by default) or has its own. A crash -- SIGSEGV, SIGBUS, SIGABRT,
SIGILL, SIGFPE -- ends in a handler that puts text mode back and hands the
signal on (`console_crash()`): to the handler before it, with the kernel's
context, so a sanitizer still reports, or else to the disposition before,
raised anew so the process still dies of it (on black, from VT 8: exit 139 and
134, the VT in text mode after each; on fpbox from ttyv9, FreeBSD 15.1,
signals 11, 6 and 4, likewise). So does every other signal whose default
action ends the process -- SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGPIPE, SIGALRM,
SIGUSR1, SIGUSR2, SIGTRAP, SIGSYS, SIGXCPU, SIGXFSZ, SIGVTALRM, SIGPROF,
Linux's SIGIO, SIGPWR and SIGSTKFLT, and SIGEMT where the system has one --
where that default is still its disposition when the VT goes to graphics mode:
a handler the program has is its own close's, or returns and the program runs
on (a seccomp emulation's SIGSYS), and a signal it ignores, nohup's SIGHUP, is
one it was asked to survive. Only the process that set the mode puts it back,
so a child forked without an exec, which inherits the handler, dies of its
signal and leaves the parent's VT as it was. The handlers cut out of the
backend, with a pipe for the VT, showed each case: SIGTERM and a write's
SIGPIPE ended in signals 15 and 13 with text mode asked for; a program's own
SIGTERM handler, an ignored SIGHUP and a forked child's SIGTERM asked for
nothing. It is raised whether a fault or a process sent it: `si_code` does not
tell them apart portably -- `SI_USER` is 0 on Linux and 0x10001 on FreeBSD --
and a handler that returned into what it took for a fault let fpbox's program
run on through a `kill -SEGV`. Blocked while the handler runs, the raised
signal is delivered as it returns, before a faulting instruction runs again.
The handler takes the flags of the one before it but `SA_RESETHAND` and
`SA_NODEFER`, so a stack overflow reaches it on the alternate stack a
sanitizer or the caller set (`SA_ONSTACK` is XSI's, hidden from glibc's POSIX
headers, so carried over rather than named), and a one-shot handler before it
is called with the default already back, as the kernel would call it. It takes
that handler's mask too, since it calls the handler itself, under the signals
the kernel blocked for its own. The real-time signals end a process by default
as well and are left out: glibc's `SIGRTMIN` is a call, not a constant a table
can hold, and nothing sends one to a program that is not waiting for it. A
handler before it that returns has either handed the signal on -- put another
disposition in its place, the default most often, for the fault to meet again
-- or taken it, as a JIT's guard page or a garbage collector's write barrier
does, and the program runs on: its own disposition still there as it returns.
Then ours goes back in and the console back to graphics mode, where text mode
had stayed, drawing over a running program, with the handler gone for the next
crash. Text mode still goes first, since a handler may never return -- a
sanitizer's report ends in `_exit()`, as many a program's own does -- but not
once the handler has taken that signal: a runtime that faults by design would
switch the mode twice a fault, and its fatal faults end by `abort()`, whose
SIGABRT is ours, or by handing on, which the handler sees as it returns and
puts text mode back then. Checked with the handlers cut out of the backend, a
pipe for the VT: a thousand faults a handler took switched the mode to text
and back once, and a NULL write after three of them, handed on, ended in
signal 11 with text mode asked for; a handler that called `_exit(3)` exited 3
after text mode. The handler is compiled for x86-64's first level whatever the
tree's `-march` (`CRASH_BASELINE`), and copies no struct: a SIGILL is most
often a binary built for more than the CPU it runs on, and at
`FNL_ARCH=x86-64-v3` gcc 16 copied the saved `struct sigaction` with AVX,
which on a v2 CPU faults again inside the handler, and the kernel ends a fault
on a blocked signal with the default action, the console still blank. A `ud2`
on a thread of its own -- the kernel's `ILL_ILLOPN`, as an AVX2 instruction on
a v2 CPU gives -- ended in exit 132, the VT in text mode. SIGKILL leaves the
console blank, as it leaves Xorg's and weston's; only a process of its own
watching the program's could put it back, which is what weston-launch and
seatd are for a compositor, and a library starts none. A process that ends
without the close -- `exit()` from a callback, or a `main` that returns without
`fnl_shutdown()` -- has text mode put back by an `atexit()` handler, registered
once a process with the VT's first graphics mode, since `atexit()` has no
removal; it does nothing once the close has forgotten the VT, nor in a forked
child, and a shared object's handler runs at its `dlclose()`. A tree built with
ASan or TSan also hands it to `__sanitizer_set_death_callback()`, for a report
that ends the process by an `_exit()` of its own, with no signal; only there,
since the runtime keeps one such callback a process and would lose a caller's.
A handler the caller set over ours is left at the close, and one that chains
to what it found calls ours; ours is then not put in again over it at the next
open, or each would call the other without end. Keys typed meanwhile on a
keyboard not grabbed -- the account not in group `input`, or the moment between
the mode and the grab -- went to the VT, which nothing read and graphics mode
hid; text mode comes back with them let go (`tcflush()`), not run by the shell
the program returns to -- where the program is the VT's foreground: a
background job's flush of its controlling terminal is answered with `SIGTTOU`,
which would stop it there in graphics mode with the keyboards grabbed, and its
shell has read what was typed. A handler before ours that returns from
`SIGABRT` is no recovery, since `abort()` puts the default back and raises it
again: the console stays in text mode. A wrap noted at a close is spent once
the signal is back at a default. On Linux a VT in
graphics mode under the kernel's automatic switching (`VT_AUTO`) is one the
kernel will not switch away from (`change_console()`): while the program runs,
a `chvt` or a display manager started from another session is refused -- the
kernel drops the switch rather than keep it, so `chvt`, waiting for it, waits
until a switch is asked again after the close; its own keys cannot ask, the
keyboards being grabbed. A program stopped by job control -- `Ctrl+Z` in the
ssh terminal that started it, or `SIGSTOP` -- keeps both: the VT stays in
graphics mode with its last frame, and the keyboards grabbed and dead, until it
is continued; no handler can put the console back for a stop, which the kernel
takes without one for `SIGSTOP` and which a `SIGTSTP` handler would have to
undo at every `SIGCONT`. Xorg and weston take `VT_PROCESS` and give the VT up
on request; this backend holds the card for the window's life and takes
nothing of the kind. Turning off the other
outputs was the rejected alternative: it reaches a program from ssh as well,
and blacks out a monitor the window was not asked onto. The harness's KMS
round, whose program is started over ssh, turns the blink off as root for the
round and puts it back after (`bare_console_blink()`).

**The live key on the same machine.** The thinkpad booted from
the generic live key, since retired for the hosts' own sticks -- Arch,
kernel 7.2.9, Mesa 26.2.4 with LLVM 23, Xorg 21.1.25, weston 15.0.1,
against Debian's 6.12, 25.0.7, 21.1.16 and 14.0.2
-- runs the three rounds as Debian does: Xorg 69 checks, weston 51, KMS
42 with `--capture`, none failed. Mesa 26.2.4's lavapipe has no display
either (`VK_ERROR_EXTENSION_NOT_PRESENT`), so KMS took the copy path
there too. One difference reached the harness: systemd 262 refuses a
`systemctl stop` naming a unit that is not loaded and then stops none of
those named, so weston, stopped beside Xorg's collected unit, held the
display; the harness stops each by itself (`bare_up()`, `bare_down()`,
`bare_weston()`).

**The display path, on schenker's Intel GPU.** The live key on a Clevo
P64 (Kaby Lake HD 630 beside a GTX 1050 Ti, the panel on `i915`'s card2,
nouveau's card1 with nothing connected) is the first machine where a
device takes the display: `anv` acquires eDP-1, no copy path, and the
round is 42 checks with `--capture`, none failed. NVK answers the
display queries with `VK_ERROR_OUT_OF_HOST_MEMORY` (vulkaninfo stops
there), and the library goes on to the next device. Two things in the
grab came with it: the panel is not card0, so `kms_grab.c` tries each
card; and `anv` scans out Y-tiled images (modifier 0x100000000000002),
which it now reads tile by tile, X tiling too, through GETFB2 (the old
GETFB refuses a framebuffer made with modifiers); a compressed layout --
weston's, Y tiling with CCS -- is refused by name. With two outputs the
first lit CRTC need not be the window's -- with the window on HDMI and the
console still on the panel it was the console's framebuffer, which does
not map (`ENODEV`) -- so the harness names the output the window is on
(`--output`), and the grab follows that connector to its CRTC; a CRTC left
off by DPMS still names its last framebuffer, and is passed over by its
atomic `ACTIVE`.

**The display path shows unfinished frames there.** With the scene moving,
the panel carries rows of frames the GPU has not finished: lines through
the star where its field is drawn and its wedges are not, and the help
panel's background and text missing across its first rows. At rest the
screen is whole, and three grabs of it agree, so it is the scanout and not
the grab. Eight grabs a setting:

| | star lines | panel rows |
|---|---|---|
| two images, as shipped | in 7 | damaged |
| the frame's fence waited before the present | in 0 | damaged |
| three images | in 0 | damaged |
| both | in 0 | rows 62 to 70 only |

The synchronisation layer finds no hazard in the library's commands, and
Mesa 26.2.4's display WSI attaches the render semaphore to the image's
dma-buf before its atomic commit and marks the images scanout. The
library's cursor is not it: with `kms-no-cursor` the counts are the same.
Nor does the program draw into the image on the screen -- an instrument
that learnt each image's framebuffer from the CRTC found none of 358
acquires handing back the one being scanned out.

So on a display plane the frame's own fence was waited for before the
present, and the swapchain made three images deep (both since taken out
again, below). That takes the star's lines from seven grabs of eight to none,
costs nothing `pace_sweep.c` can see (60 fps, 6.6% of a core, as on every other
GPU), and the round is 42 checks, none failed. What it leaves: a row or a
few of a frame finished before its flip that the display still shows
without the overlay over it -- the scene's ramp through the stats panel,
the sweep through the help panel's heading. Rows the GPU wrote and the
display has not seen are what a scanout image rendered through the
last-level cache, which the display engine does not snoop, would give;
that is the driver's to choose, not the library's, and it is owed to
Mesa. None of this is NVK's, whose frames under Xorg read
clean off the scanout in twelve grabs.

**The stray rows were the grab's.** `kms_grab.c` decoded the
framebuffer straight out of its mapping, slice by slice, for 3.6 s, and
the image it reads goes back into the swapchain and is drawn again many
times over: what it put together was rows of frames a whole cycle apart.
The steps say so. The testbed's sweep bar moves 8 px a frame at 60 Hz, and
a bar broken across rows is broken by 24 px on `anv` (three images) and
by 16 px on the NVIDIA copy path (two dumb buffers) -- one turn of the
buffers each, never one frame. And a grab that cannot race shows none:
the help panel's tiles alone (`x < 288`, rows 32 to 384, 12 slices of
Y tiling) read in 1.7 to 2.6 ms, kept only when the CRTC showed the same
framebuffer before and after, against the full grab, alternating in one
run on schenker's HD 630 with the scene moving:

| | grabs with stray rows in the help panel |
|---|---|
| full grab, decoded out of the mapping | 8 of 8 |
| the panel's tiles, 2.5 ms, steady | 0 of 8 (and 0 of 24 in a run of their own) |

A row counts as stray where more than 20 of its pixels differ from the
per-pixel median of the run's grabs. Mesa main (git 335d5698,
2026-10-17, `anv` alone in `/opt/mesa-git` on schenker's stick, chosen by
`VK_DRIVER_FILES`) gave the same 8 of 8 as 26.2.4 by the full grab,
which is the same finding: the rows in the help panel were the grab's
race, and the measures made it rarer. `kms_grab.c` now
copies the mapping out whole first, about 30 ms, and decodes the copy:
the same eight grabs with the scene moving have no stray row and no
broken bar, and the KMS round with `--capture` is 42 checks, none
failed, on schenker's HD 630 and GTX 1050 Ti. 30 ms is still two frames,
so a picture of a moving scene can yet be two of them, rarely.

**Nor is the fence wait the display's: the CRTC names a frame before it
is shown.** With each measure switched off in a build of its own, the
fast grab -- the help panel's tiles, and the stats panel's (`x < 352`,
rows 960 to 1088) the same way -- read with the scene moving on
schenker's HD 630:

| | help panel | stats panel |
|---|---|---|
| fence wait, three images (as shipped then) | 0 of 80 | 0 of 80 |
| no fence wait, three images | 6 of 160 | 4 of 160 |
| no fence wait, three images, Mesa main | 1 of 80 | 0 of 80 |
| fence wait, two images | 0 of 16 | 0 of 16 |
| neither | 0 of 16 | 0 of 16 |

The rows without the wait are the program's frame half made, and a
framebuffer watched from the moment GETCRTC names it changes under the
reads in every frame of 1801 -- but GETCRTC names the framebuffer of the
last *commit*, not the one being scanned out. The kernel's own events
(`i915:i915_request_add`, `dma_fence:dma_fence_signaled`,
`i915:intel_plane_update_arm`, on CLOCK_MONOTONIC beside the reads) put
it in order, the same for the testbed and for a plain Vulkan program on
`VK_KHR_display` presenting 1.3 ms before a vblank:

| ms | |
|---|---|
| 0.0 | the frame's request submitted |
| 0.8 | GETCRTC names its framebuffer |
| 1.2 | the framebuffer's pixels change under the reads |
| 3.4 | the request's fence signals |
| 3.45 | the plane armed (scanline 159): on screen at the next vblank |

The commit worker waits for the fence (`dma_fence_wait_start` on the
frame's own seqno) before it arms the plane, every frame; the implicit
sync `anv`'s WSI sets up -- the render semaphore's sync file imported
into the image's dma-buf before the atomic commit -- holds. What the
grabs read was a frame committed and not yet shown; with the library's
wait the commit comes after the GPU, so there was nothing to catch.
Nothing here is owed to Mesa, and neither the fence wait nor the third
image is needed for what reaches the panel. A grab of the CRTC's
framebuffer (`kms_grab.c`) is a grab of the last commit, which on a
display plane is the frame on screen only once its fence has signalled.

So both are gone again (2026-10-18). `pace_sweep.c` on the display path,
before and after: schenker's HD 630 60 fps at 7.0% of a core and 7.1%,
aspire's HD 530 at 3.3% and 4.1%. KMS rounds with `--capture`, 42 checks,
none failed: schenker on the HD 630 and the GTX 1050 Ti, aspire on the
HD 530 and the GTX 960M, the thinkpad on lavapipe. Without the wait a
grab of the moving scene can read a frame committed and still being
drawn; the round's captures are of the scene at rest.

**A frame from the other GPU comes by the copy path.** The bridge gave
the display to the first device that took it, and a surface on a
device's display is that device's alone, so with `FNL_GPU=nvidia` on
schenker the name found nothing to choose among and the program stayed on
the HD 630. Rendering on the GTX 1050 Ti and showing it on eDP-1 is the
copy path's job -- a headless surface, which NVK presents to, each image read
back and written into `i915`'s dumb buffer -- and nothing of it was lavapipe's
but one choice: `create_instance_buffers()` took the first
`HOST_VISIBLE|HOST_COHERENT` type, and on NVK that is the window onto VRAM,
which the CPU reads uncached. `tools/probe/kmscopy.c`, 1920x1080 B8G8R8A8,
medians of 20, ms, by glibc's `memcpy` as the copy path copies (streaming loads
would read the window faster, not usably so), the one pass first and so cold:

| NVK memory type | GPU copy into it | CPU read | into the dumb buffer | read and write in one pass |
|---|---|---|---|---|
| `DEVICE_LOCAL HOST_VISIBLE HOST_COHERENT` | 2.4 | 541 | 0.7 | 425 |
| `HOST_VISIBLE HOST_COHERENT HOST_CACHED` | 6.8 | 0.7 | 0.8 | 1.1 |

(the HD 630 itself: 5.4 to copy, 0.7 in one pass). So the readback asks
for a `HOST_CACHED` type first and takes the old one where a device has
none; a buffer the CPU only writes -- the overlay's and the text's
instances -- keeps the first, which is where writes are fastest. Still
coherent: nothing invalidates. And a device chosen by name is the only one
asked to take the display where a device carries the name; when it will
not, the frames go by the copy path, where `pick_device()` chooses among
all of them, and the log says which device refused. An index is read the
same way, as the device in that place of the driver's enumeration -- the
order the list of GPUs counts in, every device with a graphics queue
(`can_draw()`) -- so on schenker `FNL_GPU=1` is the GTX 1050 Ti by the
copy path and 2 the HD 630 on its display; a name or an index that
chooses nothing leaves the display to whichever device takes it. The KMS round
with `--capture`, 42 checks, none failed, on each of schenker with
`FNL_GPU=nvidia` (the GTX 1050 Ti, by the copy path), with `FNL_GPU=intel`
and with nothing named (the HD 630, its display path), aspire with
`FNL_GPU=nvidia` (a GTX 960M, NVK GM107) and the thinkpad (lavapipe);
under asan, 38 without the pictures, on schenker's NVIDIA and the
thinkpad. NVK refuses the display with `VK_ERROR_UNKNOWN`, which the log
now names. `pace_sweep.c`'s draw row, release, two sweeps agreeing:

| `kms@` | idle | draw |
|---|---|---|
| schenker, `FNL_GPU=nvidia` (copy path) | 0 fps, 0.2% | 60 fps, 16.2% |
| schenker, `FNL_GPU=intel` (its display) | 0 fps, 0.2% | 60 fps, 6.5% |
| aspire, `FNL_GPU=nvidia` (copy path) | 0 fps, 0.0% | 60 fps, 7.3% |

So the copy path holds the panel's 60 Hz from either NVIDIA GPU; on
schenker it costs ten points of a core more than the display path.

**NVIDIA's own driver takes neither path.** On schenker booted on
NVIDIA's legacy driver (580.178.04, closed kernel module, the GTX 1050
Ti), the KMS round with `FNL_GPU=nvidia` (2026-10-19) never reached that
GPU. It refuses eDP-1 as NVK does -- `vkGetDrmDisplayEXT` returns
`VK_ERROR_UNKNOWN`, the panel and HDMI being the Intel card's -- and it
is not among the devices that present to the copy path's headless
surface, which are the HD 630 and llvmpipe alone ("no GPU named
"nvidia" among the 2 that can present to this surface"). So the name
chose nothing, the program was on the HD 630, and the round stopped for
the wrong device. The same boot's Xorg and weston rounds were on the GTX
1050 Ti through PRIME offload with nothing configured: 68 checks and 47,
none failed. A KMS frame from NVIDIA's driver on a GPU with no output of
its own wanted a third way onto the output, and has it: the readback with no
surface (`RendererState::surfaceless`, *Moving to another GPU*).

**A suspend with a GPU, on aspire.** schenker hangs in suspend to RAM,
so the resume went to aspire's stick (HD 530 beside a GTX 960M, NVK
GM107): 30 s of deep sleep by the RTC (the boot images' tooling), the
program started detached, since the harness's ssh session does not
survive a sleep (*A suspend needs nothing here, on lavapipe*). Each of the four
places, `fenestal-pace --draw`:

| | across the sleep | after |
|---|---|---|
| KMS, `FNL_GPU=intel` (its display) | `surface lost -- rebuilding`, rebuilt on the HD 530 | 60 fps; the same again on a second sleep |
| KMS, `FNL_GPU=nvidia` (copy path) | nothing logged | 60 fps |
| weston, `FNL_GPU=intel` | nothing logged | 60 fps; the same again on a second sleep |
| weston, `FNL_GPU=nvidia` | nothing logged | 60 fps |

No device lost on either GPU. The testbed on KMS, its scene moving (F2
through `uinput_hands.c`), likewise on both: alive after, its frames
on eDP-1 whole and still moving. The display path loses its surface in
the resume and the swapchain rebuild takes it back; the copy
path, presenting to a headless surface, has nothing to lose.

**weston's repaint window, not the client, held it at 30.** With weston's
default `repaint-window` of 7 ms the draw row read 30 fps with
`--frame-times` putting 29.7 ms of each 33 ms frame in the wait for the
frame callback and 3.4 ms in the present. `WAYLAND_DEBUG=client` showed
the client committing 4 ms after each callback and the next callback
29.7 ms after the commit, Mesa's own callback carrying the server's same
timestamp as the library's -- so nothing on the client side waited twice.
weston's repaint of a full-window `wl_shm` buffer on Ironlake takes
7 to 8 ms; started 7 ms before the vblank, it misses every one.
`weston-presentation-shm`, whose buffer is small, holds 60 at the
default. By `repaint-window`, `--draw --no-late-latch`:

| `repaint-window` | 7 (weston's) | 8 | 9 | 10 | 12 | 15 |
|---|---|---|---|---|---|---|
| fps | 30 | 56 to 58 | 60 | 60 | 60 | 60 |

The harness's `weston.ini` sets 10 (`weston_ini()` in `bare.c`), the column
measuring the client and not a default sized for faster hardware; a caller on
weston on such a machine gets 30 unless that line is in its config, and
nothing a client does moves it.

### Win32

`src/backend/win32/win32.c` makes one claim: it is cross-compiled, with
mingw-w64 and with MSVC's toolchain (*Building Windows with MSVC*), and
**driven on Windows itself**, on laptops with GPUs of their own (*Measured on
Windows itself*). It was also driven in VirtualBox guests, whose frame was
lavapipe's; those were retired with their harness, and what they measured stays
below. What driving it found:

* **The maximized overhang.** Windows reads a size that fills the work
  area as "maximized" and puts the frame's overhang back — the window came out
  1515x1098 at (-8, -8) on a 1499x1082 work area — so `max_client_rect()`
  makes the client area the part of that rectangle on the work area and leaves
  the rest off the monitor. Under an auto-hidden taskbar the work area is the
  whole monitor, and one pixel is left on the bar's edge so that it still
  comes up there: schenker at 125% (2026-12-02), the testbed maximized with
  the bar set to hide, came out at (-7, -7) 1550x878 with a client area of
  1536x863 on a monitor of 1536x864.
* **A minimized window's size.** It is the stub of a title Windows no longer
  draws, 160 pixels wide, which was published as a resize to 160x1 and back.
  `publish_size()` asks `IsIconic()`.
* Print Screen arrives as a release with no press.
* **A timed wait.** Windows expires a timeout on the scheduler's tick, 15.6 ms
  unless the process raises it, which made every late-latch hold a missed
  cycle more often than not. Measured in the guest, 150 waits each: an 11 ms
  timeout on a `CONDITION_VARIABLE` came back after anything from 6.7 to
  30.7 ms, 13.4 on average, and a 1 ms one after 14.7; the same two on the
  timer below took 11.9 and 1.5, never more than 2.3 over. `FnlCond` is
  therefore an event beside a high-resolution waitable timer
  (`src/core/thread.h`) and not a
  `CONDITION_VARIABLE`: the timer is kernel32's, where `timeBeginPeriod` would
  have been winmm on the link line. Before Windows 10 1803 there is no such
  timer and the wait is the tick's; the overrun rule in *Late latching* is what
  keeps the hold off there. A Windows 11 guest says the same
  (`tools/probe/waittest.c`). The timer was created, and by mean and worst,
  in ms:

  | asked | `CONDITION_VARIABLE` | event + that timer | event + a plain timer |
  |---|---|---|---|
  | 1.0 | 11.70, 16.50 | 1.29, 2.38 | 11.79, 16.22 |
  | 4.0 | 11.81, 16.31 | 4.29, 5.20 | 11.75, 16.29 |
  | 11.0 | 16.39, 26.12 | 11.46, 12.53 | 16.58, 26.07 |
  | 12.5 | 19.80, 28.48 | 12.91, 14.38 | 19.57, 28.48 |

  And on hardware, which is the same answer with the guest's noise taken
  off it. Two laptops on Windows 11 26H2, mains, the timer created on
  both; the first laptop's figures, the second's within 0.05 of every
  mean:

  | asked | `CONDITION_VARIABLE` | event + that timer | event + a plain timer |
  |---|---|---|---|
  | 1.0 | 11.81, 16.15 | 1.19, 1.68 | 11.85, 16.31 |
  | 4.0 | 11.79, 16.25 | 4.21, 4.67 | 11.82, 16.30 |
  | 11.0 | 14.19, 25.63 | 11.25, 11.68 | 13.92, 25.65 |
  | 12.5 | 14.40, 27.67 | 12.74, 13.18 | 15.08, 28.14 |

  A quarter of a millisecond late and never 0.7, where the guest's worst
  was 1.9: the hold's lateness on Windows is the tick's or nothing.

  Never more than 1.9 over on the timer, and a plain waitable timer is the
  tick's as the condition variable is: it is the flag that buys the wait.

A captured pointer turns the view only from a device that reports relative
motion; a tablet or a virtual machine's pointer integration reports positions,
which raw input hands over as such and this backend does not use — measured in
the guest, where absolute reports moved a captured pointer not at all.

The window class asks for no redraw-on-resize style and no private device
context: the swapchain is the window's content, and the one thing painted
through GDI is what stands in its place across a device's rebuild or a move to
another GPU (`present_erase()`, *The veil, and what the screen shows across a
move*).

The output is published when the window lands on a different monitor, which
costs one `MonitorFromWindow` per step of a drag, and re-read under the same
handle only for what moves its numbers: a mode change (`WM_DISPLAYCHANGE`), a
work area that moved (`WM_SETTINGCHANGE` with `SPI_SETWORKAREA` — a taskbar
resized or sent to another edge), and a change of scale.

A captured pointer's raw counts are taken as pixels: the reticle moves by them,
and the caller is given them in points, as on every backend (`raw_motion()`).

**The scale is resolved once**, in `resolve_scale120()`, and every place that
wants it asks: the size the window is created at, the size published on every
`WM_SIZE`, and `update_scale()`. Three copies of that one line are three places
for `--scale` to reach or miss, and missing the first opens the window at the
monitor's density rather than the one asked for.

**`App::req` is spent from `FNL_WM_WAKEUP`, not only from the pump's turn.**
`fnl_pump()` calls `app_drain_requests()` after `BACKEND(a)->pump()` returns,
which on the other backends is once per turn. Here it can be never:
`DefWindowProc` runs an inner message loop for a titlebar drag or a border
resize, so `DispatchMessageW` does not come back until the button does, and
every `[any]`-thread knob waits with it — `fnl_set_fullscreen()`,
`fnl_request_size_pt()`, `fnl_release_pointer()`, `fnl_titlebar_custom()` and
the rest. Measured with a caller whose own thread asks for 700×500 mid-drag: the
window kept its size for the 8.3 s the drag lasted and took it on release. A
*posted* message is dispatched by that inner loop, so answering the wakeup there
is what puts the deferral back to one turn.

What it does not reach is `fnl_quit()`: `should_close` is tested at
`fnl_pump()`'s next turn, and ending an inner loop needs it to give up rather
than a request spent. Neither `PostQuitMessage(0)` nor
`SendMessageW(WM_CANCELMODE)` ends the loop. So a quit asked for mid-drag
lands when the button comes up. That is a stated limitation.

**A window nobody can see is parked, whoever says so.** The loop asks the
backend (minimized, hidden) and the renderer (a present that would be swallowed:
Direct3D 12's `DXGI_STATUS_OCCLUDED`). The backend's wait parked only what the
backend knew of, and Win32's answers at once for a window it counts as shown,
so a renderer's "occluded" with vsync off drew flat out, its presents returning
at once. The loop now takes the same bounded wait itself (`app_park()`,
`FRAME_WAIT_S`) when the renderer alone says so and no rebuild is owed -- a size
is still answered at once -- and the skip after it draws nothing while it stays
so. DXGI's "occluded" cannot be brought about on demand: a window covered by a
maximised one on schenker's Windows 11 went on presenting at 950 fps, and a
display turned off by `SC_MONITORPOWER` changed nothing that could be told from
here. So `FNL_FAULT=occluded` forces the renderer's answer, on any platform,
sampled once a turn: `fenestal-dev pace 0 6 --settle 1 --draw --no-vsync` on
this desktop's X11 Debug tree, 9,300 fps and 7.3 s of CPU in its 7 s as it is,
nothing drawn and 0.08 s under the fault.

### Measured on Windows itself

What follows was found by driving the Win32 build on Windows itself: in
VirtualBox guests (since retired) and on two Windows laptops with GPUs of
their own (`tools/drive/README.md` *Driving a window* is how).

**What a size request costs on Windows is the driver's two calls.** Timers
around each step of a rebuild, the mean of thirty at 30 sizes a second, in
milliseconds:

| | `vkCreateSwapchainKHR` | `vkDestroySwapchainKHR` | the drain before it |
|---|---|---|---|
| HD 630, first laptop | 15.6–17.0 | 9.5–10.7 | 1.8–2.4 |
| HD 530, second | 12.9–13.5 | 7.5–7.9 | 4.4–5.2 |
| GTX 1050 Ti, first | 17.3–18.2 | 0.1 | 0.3 |
| GTX 960M, second | 1.4–1.5 | 0.1–0.3 | 1.1 |

against 3.6 and 0.39 for the create on X11 and Wayland here. The surface
query, the views, the depth image and the framebuffers are under a tenth
of a millisecond together on all four, a millisecond for the depth image on
the first NVIDIA device. (Dragged by the border on the HD 630 the create is 43
to 47 ms, for a swapchain of 1600x942 pixels against the table's 1100x620 points
at most, and the drain 11 to 30 with the testbed's scene in the queue: fifteen
to twenty sizes a second, with more than a core busy. Unrested, 28 fps against
16 and no more sizes, half the frames being the old size's.) So on Intel a new
size is 25 to 30 ms inside the driver and the frame rate under a resize is one
over that, which is the 34 and 42 fps at thirty sizes a second; and nothing this
library does between the two calls is in it. Three things were tried:

- **the old swapchain destroyed before the new one is made**, with no
  `oldSwapchain` handed over: 13, 21, 0 and 27 fps on the four devices at
  thirty sizes a second, the create rising to 46 ms on the first NVIDIA
  one. Retiring is the cheap order and stays;
- **one image more than the driver's minimum**, which is 2 on all four:
  the same figures to the millisecond. And two images under FIFO is 60 fps
  idle on all four, which was the open question behind it;
- **the fence wait in the period estimate** (*The period is measured*,
  above), which is what the first laptop's NVIDIA column wanted.

After that last, a full sweep of each:

| sizes a second | HD 630 | GTX 1050 Ti | HD 530 | GTX 960M |
|---|---|---|---|---|
| idle | 60 fps, 3.4% | 60, 6.2% | 60, 2.6% | 60, 5.7% |
| 5 | 56, 14.1% | 60, 10.4% | 60, 10.1% | 60, 9.1% |
| 15 | 44, 34.9% | 55, 20.7% | 54, 33.1% | 60, 15.3% |
| 30 | 36, 65.1% | 56, 31.2% | 42, 56.5% | 54, 30.2% |
| 45 | 30, 76.0% | 40, 47.0% | 36, 77.8% | 59, 44.5% |
| 60 | 26, 85.4% | 34, 59.6% | 30, 78.6% | 54, 58.5% |
| 250 | 24, 83.8% | 3, 82.5% | 28, 84.0% | 10, 59.3% |

Nothing runs past the panel any more, and each column is its device's
create and destroy: the GTX 960M, whose create is a millisecond and a half,
is the one that holds. The two local environments are what they were, 59 to
61 in every cell. The bottom row is another thing. At 250 sizes a second
both NVIDIA devices turn the loop at its usual 55 to 60 a second and
present 3 and 10 of them: the window has a newer size by the time the
frame built for the last one reaches the present. That reading is the
frame lines' — the turns are there and the presents are not — and has not
been confirmed at the call; the Intel devices, which present what they
have, are at 24 and 28. The round on that build, with
captures: Wayland 56, X11 74, the two guests 69 each and the two laptops 66
each, none failed; AddressSanitizer and ThreadSanitizer on the two native
targets, 53 and 74 each; and validation with sync and best-practices on those
two and both laptops, 53, 74, 63 and 63, the layer loaded on each laptop.

**One size at a time, on Win32.** The bottom row was what it looked like.
The window procedure now holds a size until the frame drawn at it has been
presented (`size_await()` in `win32.c`, a quarter of a second at most): a
size is published with a serial, as a configure is on Wayland, the frame
that answers it acknowledges it through the seam's `ack_configure` and
`flush`, and the procedure waits for that, dispatching what other threads
send it meanwhile. Sizes that arrive faster than the driver rebuilds are
then never the window's, every rebuild ends in a present, and a caller's
requests coalesce in `App::req` while the last is drawn. A wait that times
out says so in the log and is the last until a frame has answered a size
again, so a window that is not drawing is not a window that stutters.

**And the retired swapchain is destroyed on a thread of its own, where
that is slow** (*the reaper*, `swapchain.c`): started the first time a
`vkDestroySwapchainKHR` is measured over 2 ms, which is the two Intel
devices and nothing else here. Vulkan lets it run beside the next
`vkCreateSwapchainKHR`, and Intel's driver does not survive that — four
runs of twelve at 250 sizes a second ended in `0xC0000374` or
`0xC0000005` inside it, none of fourteen with the two calls kept apart
(`g_swapchain_serial`, the process's and not a window's: two windows' calls are
as much beside each other). Kept apart, what is gained is the destroy done
while a frame is drawn: the middle of the Intel columns and not their end.

| sizes a second | HD 630 | GTX 1050 Ti | HD 530 | GTX 960M |
|---|---|---|---|---|
| idle | 60 fps, 2.9% | 60, 6.5% | 60, 2.6% | 60, 5.5% |
| 5 | 57, 14.8% | 60, 15.8% | 60, 13.8% | 60, 9.9% |
| 15 | 46, 34.6% | 57, 20.8% | 58, 35.6% | 59, 17.2% |
| 30 | 40, 68.2% | 55, 34.6% | 52, 57.0% | 53, 30.7% |
| 45 | 34, 74.4% | 50, 50.2% | 41, 81.2% | 60, 41.1% |
| 60 | 35, 72.9% | 46, 53.6% | 39, 83.0% | 60, 60.6% |
| 250 | 35, 72.9% | 49, 51.5% | 41, 80.4% | 60, 60.8% |

Against the table before it the bottom row is 24, 3, 28 and 10, and the
sixty row 26, 34, 30 and 54. What is left under 60 is the driver's create,
one a frame. The two local environments read 59 to 62 in every cell, as
before. On that build: the bare round with captures, Wayland 56, X11 74,
the two guests 69 each, the two laptops 66 each, and the laptops again on
their Intel devices, 66 each; the minimal example's round, 19 each;
AddressSanitizer and ThreadSanitizer on the two
native targets, 53 and 74; validation with sync and best-practices on both
laptops on each device, 63 four times with the layer loaded — which on the
Intel devices is the layer's thread checks watching the reaper. None
failed.

**Direct3D 12 is the comparison, and the extension that would avoid the
create is not on Intel.** The same sweep on the `win64` tree told
Direct3D 12, schenker's HD 630 at sixty sizes a second: Vulkan
`rebuild 26.4` ms a frame and 36 fps, Direct3D 12 `rebuild 18.3` and 50 --
`ResizeBuffers` resizes the swapchain in place and is slow on Intel too, only
less so; every other phase is under 0.2 ms on both. Vulkan on Win32 has no
in-place resize: a surface's extent is its window's, so a new size is a
new swapchain. `VK_EXT_swapchain_maintenance1` with
`VK_EXT_surface_maintenance1` would let one swapchain present into a
window of another size, one to one at a gravity, and skip the create
through a drag; `vulkaninfo` on schenker has NVIDIA's driver offering
both (one-to-one, every gravity) and Intel's, 101.2145, offering the
surface half with no scaling at all (`supportedPresentScaling` none) and
not the swapchain half. X11 has no DXGI, so there the same extension is
used where the device offers one to one and minimum gravity on both
axes (*A swapchain larger than the window*). Win32 does not take it.
So on Intel the create is the floor, and on NVIDIA only the GTX 1050
Ti, whose create is 17 ms, would gain -- the
960M's is 1.5. Skipping sizes during a drag instead would bring back the
frames drawn at the wrong size that *One size at a time* removed.

**A size is on the screen before its frame, whatever the API.** Windows
sends `WM_SIZE` after it has applied the size, so the desktop composes the
window at the new size with the old frame -- cut short when the window
shrank, beside black or the desktop when it grew -- until the frame drawn
for it is shown. `size_await()` holds the *next* size; it cannot hold the
one it is answering, and a Vulkan surface on Win32 takes no extent but
its window's, so no frame can be ready first. What is left to choose is
how long each size shows the wrong frame. Counted on schenker by
recording the desktop through Desktop Duplication (ffmpeg's `ddagrab`,
run on the laptop's desktop by the agent) while the agent drags the
corner 40 pixels a step at 60 Hz, in and out twice, and reading each
frame's colour bars against the window's edge -- frames of another size
than the window, of some 45, and the drag's frame rate:

| | GTX 1050 Ti | | HD 630 | |
|---|---|---|---|---|
| Vulkan | 24 | 26 fps, rebuild 22 ms | 35 | 12 fps, rebuild 82 ms |
| Direct3D 12, ack at `Present` | 41 | 39 fps | 39 | 35 fps |
| Direct3D 12, `DwmFlush` first | 28, 35, 32 | 26 to 29 | 25, 23, 25 | 23 to 26 |
| Direct3D 12, ack when shown | 15 to 25 | 15 to 16 | 19 to 21 | 15 to 18 |

The run-to-run drift is as large as some of those differences -- the
same build let through 15 three times in one hour and 21 and 25 the
next -- so what decided between two waits was three rounds of each,
interleaved: on the GTX 1050 Ti, 44, 43 and 42 with no wait, 27, 22 and
23 waiting until shown a vertical blank at a time, and 30, 30 and 31
polling the same statistics every half millisecond.

Direct3D 12's `Present` returns with the frame queued, and acked then the
size was released before the frame was on the screen, so the window ran
ahead of its frames: the faster resize made more frames of the wrong
size, not fewer. So the frame that acks a size now waits until the
swapchain's frame statistics count it shown (`wait_shown()` in
`d3d12/frame.c`), as Vulkan's waits on `VK_KHR_present_wait`. They report
it on the third vertical blank after the present, 36 to 49 ms, which
the drag paid in frames while the render thread made the wait: the border
row read 17 and 16 fps on schenker's two GPUs, 19 and 15 on aspire's. It
is the shown waiter's now, as on X11 (*X11: xcb, not Xlib*), and the
size still waits for its frame (`size_await()`): 50 and 50, 56 and 49
(2026-10-29). `pace_sweep.c`'s rates say the same, counted (*At rest*): from
30 sizes a second schenker's GTX 1050 Ti drew 16 fps at `8220d5a`, the
wait on the render thread, and 53 at `a24e42f`, its HD 630 45 and
aspire's two 50 and 60; a bisect puts the 16 at `a8904e3`, the wait's
own commit, against 53 just before it. Waited a blank at a time, which releases
the size just after one; polled instead, at half a millisecond on a
high-resolution timer or at `Sleep(1)`, it let through more, so the
moment of the release counts and not only its delay. `WaitForVBlank`
takes no timeout, so the time is read after each blank, and the wait
ends at three blanks or 60 ms; a swapchain that gives no statistics is
not asked again until it is made anew. Two cheaper signals were tried and
left out. The frame-latency object was already signalled every time
-- its count runs ahead after the waits a size skips -- so it waited 0 ms
and changed nothing. `DwmFlush` (from `dwmapi.dll`, loaded at run time,
so off the link line) returned in 5 to 25 ms and removed fewer: it
returns when the desktop has composed, not when it has composed this
frame.

Vulkan's rebuild on the HD 630, 82 ms a frame through this drag against
26 at sixty sizes a second in the sweep above, is the testbed's
`NvOptimusEnablement` export and not the drag. Timed inside the rebuild,
`vkCreateSwapchainKHR` alone is 50 to 80 ms there, the queue's drain
before a retire 8 to 18, and the reaper's lock up to 22; in the same
drag `fenestal-minimal`, which exports nothing, creates in 17 to 22 ms,
as `fenestal-pace` does at sixty sizes a second. The testbed built with
the export at 0, interleaved with it as built, two rounds each: the
median create 27 and 28 ms against 62 and 60, the drag 18 and 19 fps
against 11 and 11. So a program that asks NVIDIA's driver for the
discrete device and is then put on the Intel one, by `FNL_GPU` or the
caller, pays twice the create on every size; Direct3D 12's resize in
the same drag, export and all, was 26 ms.

**NVIDIA's MAILBOX on schenker is two frames a refresh.** Vsync off,
`fenestal-pace --draw --no-vsync` on the GTX 1050 Ti, driver 582.78:

| | fps | frame | where it goes |
|---|---|---|---|
| Vulkan, MAILBOX (vsync off's choice) | 116 to 122 | 8.3 ms | acquire and present, `fence` 0.01 |
| Vulkan, IMMEDIATE (a build preferring it, once) | 481 to 490 | 2.1 ms | `fence` 0.85, the GPU busy |
| Direct3D 12, sync interval 0 | 889 to 906 | 1.1 ms | `fence` 0.3 to 0.6 |

The MAILBOX frame is half the panel's period and the time moves between
the acquire (1.9 to 7.7 ms) and the present (0.6 to 6.1) while their sum
holds, so the driver's presentation paces it, not the GPU: the same card
draws 490 a second under IMMEDIATE and 900 under Direct3D 12. The surface
offers FIFO, FIFO_RELAXED, MAILBOX, IMMEDIATE and FIFO_LATEST_READY, and
vsync off takes MAILBOX where it is offered, because it does not tear
(`choose_present_modes()`). aspire's GTX 960M on the same driver drew 683
under MAILBOX, so the cap is not the driver's everywhere.

Not NVIDIA's present-method setting either (2026-11-01, both laptops,
driver 582.78, branch r582_73, read through NVAPI's driver settings).
The setting, `0x20D690F8`, which the driver names a present method for
Vulkan and lists with the values 0, 1 and 2, its default 2 (Auto; 0 is
native and 1 layered on DXGI, by NVIDIA Profile Inspector's users), is
unset on both, in the base and the global profile, and neither program
has a profile of its own, so both run Auto. Written into schenker's
global profile, 0 and then 1, MAILBOX drew 120.7 a second each time, as
unset (120.6), and the setting was deleted after. The same day, flat out
on each GPU's own swapchain:

| | GTX 1050 Ti (schenker) | GTX 960M (aspire) |
|---|---|---|
| Vulkan, MAILBOX | 120.6, 120.7 | 790.8, 793.5, the acquire 0.01 ms |
| Vulkan, IMMEDIATE (a build preferring it) | 501, 552 | 1,322, 1,337 |
| Direct3D 12, sync interval 0 | 863 | 1,368 |

So the same driver with the same setting paces MAILBOX at two frames a
refresh on the Pascal card and not on the Maxwell one: the hardware, or
what the driver does with it, and nothing a program or a profile chose.
Temperatures through these runs, every 2 s: the board's sensor 66 °C
idle and 78 at most, the GPU 53 to 60 at up to 96% load.

**A second monitor on the first laptop**, a Samsung at 1920x1080 on HDMI
to the right of the panel, at 100% where the panel is at 125%. The move
between monitors, which every Windows round had skipped, runs: 69 checks
and none skipped, the window reporting `DISPLAY2` and a room of 1920x1032
points there against 1536x816 at home, so the move is a change of scale
as well. With the window on that monitor from the start (which a round there can
no longer be pinned to, `TODO.md`) the round was 69 again on each device,
validation with sync and best-practices 66 on each with the layer loaded, and
the minimal example's round 19. The sweep on it, frames and CPU of a core:

| sizes a second | HD 630 | GTX 1050 Ti |
|---|---|---|
| idle | 60 fps, 3.1% | 60, 6.0% |
| 5 | 60, 12.8% | 59, 11.4% |
| 15 | 60, 29.7% | 60, 19.3% |
| 30 | 56, 52.8% | 56, 29.4% |
| 45 | 45, 81.5% | 51, 53.3% |
| 60 | 46, 82.3% | 52, 58.6% |
| 250 | 46, 79.9% | 56, 64.3% |

Better than the panel's columns at every rate that resizes, on one
machine and one driver: at 100% the same window is 1280 pixels wide and
not 1600, and what a swapchain costs to make goes with its size. That is
most of what stood between this laptop and the second, whose panel is at
100%.

**And that monitor at another rate than the panel's.** It offers 23 to 60 Hz
at its size (`tools/probe/modes.c` lists a desktop's displays, their adapter
and their rates, and puts one at a rate for the session); both it and the
panel are the Intel device's outputs. At 50 Hz beside the panel's 60 the
round holds on each device, started on the panel and moved across and
started on the monitor: 66 four times, none failed. The sweep on it:

| sizes a second | HD 630 | GTX 1050 Ti |
|---|---|---|
| idle | 60 fps, 4.4% | 50, 3.4% |
| 5 | 59, 12.8% | 50, 11.5% |
| 15 | 60, 31.2% | 48, 19.8% |
| 30 | 57, 54.4% | 50, 34.4% |
| 45 | 44, 80.4% | 47, 48.9% |
| 60 | 45, 76.0% | 46, 57.3% |
| 250 | 44, 83.0% | 50, 54.7% |

The two devices are held to different clocks. NVIDIA's present waits for the
monitor the window is on -- `frame 20.00 ms`, `wait 19.77`, and at 30 Hz
`frame 33.34 ms` and 30 fps, idle and at thirty sizes a second. Intel's waits
for the panel whichever monitor that is: `frame 16.66 ms` and 60 fps on the
monitor at 50 Hz and again at 30. So on the Intel device a window on a slower
monitor draws frames that monitor has no refresh for, one in six at 50 Hz
and one in two at 30; nothing in the round or the log says so, and what
becomes of them was not looked at. Nothing in the library takes the rate
for 60: the period is the one the present gives, and the spacing and the
late-latch hold follow it on both -- `hold 12.2` on Intel and none on
NVIDIA, whose wait is in the fence, as on the panel. One sweep each at 50
Hz and two cells each at 30.

**The panel at 150%.** A scale is a setting, so the first laptop's was moved
in Settings from 125 and the round run again. It is where the opening
window came to be fitted to the work area (*The presentable area and the
grab ring*): before that the round failed three checks on each device and
stopped at the twenty-second, every one of them a window with its corner
off the screen. Fitted, the window opens at all the room there is, which
leaves a round none: so one that found less than 300 by 220 points around
its window took it in by the border first, 1280x638 to 980x418 here, and that
was a check of its own. (The round now takes it in by the port's size knob, for
the corner's drag alone, where the window leaves less than 200 by 150 pixels of
the work area: `section_drag()` in `stress.c`.) 67 on each device, none
failed; and on the build with it the bare round is what it was everywhere
else, Wayland 53, X11 74, the guests 66 each and the second laptop 63, with
the minimal example's round 19 each. The sweep, on
the same panel:

| sizes a second | HD 630 | GTX 1050 Ti |
|---|---|---|
| idle | 60 fps, 3.4% | 60, 8.8% |
| 5 | 55, 14.6% | 58, 10.4% |
| 15 | 43, 41.4% | 56, 22.4% |
| 30 | 27, 62.7% | 53, 35.9% |
| 45 | 25, 71.3% | 52, 41.6% |
| 60 | 25, 64.3% | 41, 46.1% |
| 250 | 26, 72.1% | 42, 46.6% |

Under the 125% columns at every rate that resizes, the Intel one by a third:
the same points are more pixels, and what a swapchain costs to make goes
with its size. One sweep each, before the window was fitted, which a sweep's
own sizes are under.

**And at 175%, the most this panel is offered.** 1097x617 points, and the
window opens 1097x535 presentable and is taken in to 798x316. One check
failed there and was the round's: it dragged the window by the middle of
its bar, which at that width is the controls -- right-aligned, and no
narrower for the window being so -- and a press on them drags nothing. The
window is dragged by the title's end of its bar (`caption_x()` in `stress.c`),
and the round was 67 on each device, none failed. 200% is not a step
Settings has for it. The sweep there, and a hand on the border:

| sizes a second | HD 630 | GTX 1050 Ti |
|---|---|---|
| idle | 60 fps, 4.2% | 60, 7.3% |
| 5 | 55, 18.0% | 57, 16.1% |
| 15 | 36, 45.8% | 54, 28.9% |
| 30 | 22, 67.7% | 51, 32.5% |
| 45 | 22, 64.8% | 45, 37.2% |
| 60 | 21, 65.6% | 54, 41.9% |
| 250 | 21, 66.4% | 43, 40.6% |
| `border` | 16, 110.0% | 46, 41.9% |

**The scale is set from here, and every step of both panels has had its
round.** `tools/probe/scale.c` reads and writes a display's scale as
Settings does, through `DisplayConfigGetDeviceInfo` and
`DisplayConfigSetDeviceInfo` with two types that are in no header; the older
`SystemParametersInfo` pair answers on this Windows and means nothing -- the
same -2 at 125% and at 175%, and a set that is accepted and does not happen.
Both panels are offered 100 to 175%. On each device of each laptop, none failed:

| | 100% | 125% | 150% | 175% |
|---|---|---|---|---|
| first laptop | 66 | 66 | 67 | 67 |
| second | 63 | 64 | 64 | 64 |

The counts differ by the one check a window with no room adds, and the
second laptop's are its own by three throughout. The second's sweep at
175% is the first's over again, 21 fps on the HD 530 from thirty sizes a
second and 43 to 45 on the GTX 960M, `border` 21 and 48: at that scale the
two machines' panels are the same number of pixels to a window, which at
their own settings they were not.

**A suspend, and a laptop that comes back by itself.** `tools/probe/nap.c`
puts a machine to sleep with a waitable timer set to resume it. The first
time, on the first laptop -- S3, wake timers allowed on mains for the
purpose -- the timer woke it a minute later (the system log's wake source:
"possibly due to timer - nap.exe") and two minutes after that it slept
again, "System Idle". A machine a timer wakes is *unattended* until input
arrives: its displays stay off, and Windows puts it back to sleep after the
hidden "System unattended sleep timeout", 120 s on that laptop on mains and
on battery. Holding the system and the display on
(`SetThreadExecutionState`) kept it up and left the displays dark: the
request is honoured, and keeps a display on without turning one on. And
over ssh, in the services session, the display half is accepted and
ignored -- `powercfg /requests` lists the process under SYSTEM alone.

What ends the state is input. `nap` now sends a pointer move of a pixel and
back once it is awake, and is started on the desktop by the agent
(`tools/probe/native_nap.c`, through the agent's `spawn`, which leaves a
program running when the link goes and logs it to a file). With that and no
hold at all, the displays came on with the wake, the machine stayed up past
the two minutes, and the log has no sleep after it. Two things beside it
were the machine's and not the probe's: "Require a password on wakeup" was
on, so every resume stopped at the sign-in screen, which the agent cannot
pass -- now off on mains only; and its firewall drops ping, so only ssh
says whether it is up.

**And a window across it.** `native_nap.c --testbed` has `fenestal-testbed`
drawing, with `--frame-times`, before the machine sleeps, and the agent
asks after the window once it is back. On the first laptop's GTX 1050 Ti,
a minute asleep: the window was there and presenting at 60 fps, 16.66 ms a
frame, from the wake on, with no rebuild, no lost device and nothing in
the log but frame lines; the screens captured with it show the frame
whole. On the second laptop's GTX 960M the same, and its log shows where
the minute went: one present that took it (`present 31112.50`, two frames
in a window of 62 s), one line at 2 fps with a 381 ms wait on the device,
and 60 fps from the next. On the first no frame line spans the minute --
the lines either side read 16.66 ms -- and why the two clocks differ there
is not known. On the two Intel devices (`--gpu intel`) the window was
there and drawing after the wake as well, but at about 200 fps, FIFO and
vsync on, with `pace` and `hold` at zero -- in a window a second old when
the machine slept. Intel's FIFO blocks in the fence wait and nowhere else,
and in those two it did not block after the wake; the spacing had learnt
no period yet, so nothing held the loop. A window left ten seconds first,
on the HD 630: 60 fps before, two seconds of 0 to 900 fps across the
wake, and 60 after with the fence wait at 16.6 ms again -- but the
late-latch hold, 12 ms before, still at zero seventeen seconds on: the
stall across the wake read to the measured controller as holds
lengthening the turns, and each cut its ceiling, which creeps back at 0.3
ms a second. How the program is started is not it: `spawn` and `run`,
alternated four times with no suspend, read the same 60 fps.

**So a resume rebuilds the swapchain and learns the hold again**
(`app_resumed()`, from `WM_POWERBROADCAST` with `PBT_APMRESUMEAUTOMATIC` here
and from `NSWorkspaceDidWakeNotification` on macOS, and `frame_resumed()` on the
render thread, which logs `back from a sleep`). The display period is kept: the
wake's first turns would teach it nonsense, and spacing by the old one is safe
either way. The window a second old again, on each Intel device: 944 fps after
the wake on the HD 630 and 260 on the HD 530, then the rebuild, and 58 to 60 fps
from the next line with the hold back at 12 ms within a second. On the NVIDIA
devices, which needed none of it, the rebuild costs nothing to see: 60 fps
from the line after it, the GTX 960M's hold back at 12 ms within two
seconds and the GTX 1050 Ti's at none, as it is there. Not `RESUMESUSPEND`,
which comes only once a hand has been on the machine. The Linux backends
are not told of a resume and have needed nothing (*Wayland* and *X11*, on
lavapipe; *KMS: no window server*, on aspire's two GPUs, where the display
path's lost surface is the rebuild it always is). A second monitor, the lid
and a longer sleep are not tried.

**Intel's driver sometimes did not come back from a swapchain call, and
what prevents it is a rest.** About one start in twenty of `fenestal-pace`
on the HD 530 (31.0.101.2111), and once on the HD 630 (31.0.101.2145), the
frame's thread entered `vkCreateSwapchainKHR` or `vkDestroySwapchainKHR`
within the first few resizes of the window and stayed: the window stopped
drawing and the program did not end. Read off the stuck process with
`tools/probe/stacks.c`, which prints every thread's stack: the call waits
on a thread of the driver's own, one of those sits in
`D3DKMTWaitForSynchronizationObjectFromCpu`, and the window's thread, if
it resizes again, joins them inside the hook the driver has on the window.
It took the first rebuild after a pause, which is a swapchain with a
present still queued for the display. So the first of a run of rebuilds
lets the swapchain come to rest before it is replaced — the queue drained
and 20 ms for the refresh, in `recreate_swapchain()`, whenever the last
rebuild is more than a quarter of a second back — and with that none of
ninety starts stopped, and none of ninety with the rest before every
rebuild, against twelve of some two hundred and sixty without. Only the
first size of a resize pays it. The rule was first written on the
swapchain's age, and a second monitor found the hole in that: a window
moved to a monitor of another scale as it opened is a rebuild of a
swapchain a third of a second old, and one start in five of those
stopped on the HD 630. Dated from the last rebuild, none of twenty-five.
Looked for again with the rest taken out, on the HD 530 under a later
Windows build: none of eighty starts stopped whose first size came a third
of a second after the window opened, and the thirty-fifth did whose first
came after four seconds. That one's stacks are kept,
`docs/intel-swapchain-stall-stacks.txt`, beside the draft of a report to
Intel: the window's thread and one of the driver's wait on the same lock
inside `ig9icd64`, the window's by way of the driver's hook, and the
frame's thread waits in the create.
On the build with it, every round held: the bare one with captures,
Wayland 56, X11 74, the two guests 69 each, the first laptop 69 with its
second monitor and the second 66, and the
two again on their Intel devices; validation with sync and best-practices
on the two native targets and on both laptops on each device, the layer
loaded; AddressSanitizer and ThreadSanitizer on the two native targets;
and a pacing sweep of both local environments and of both devices of both
laptops, in which nothing stopped and no wait timed out. The laptops'
figures are the table's above to within a frame or two, and the local
ones 60 or 61 in every cell.

Four other arrangements left the rate where it was, which is why none is
in the tree: the window's thread kept out of a resize while a frame is in
the driver; the first swapchain made on the frame's thread; every posted
message pumped during the waits; and only the application's. The rounds
never met it: they resize by the border and by the size list. The line of a
wait that timed out (*One size at a time*, above) is what it looked like in a
log.

`tools/probe/native_run.c` found why a short run on Windows can print nothing,
which the guest was blamed for: with stderr a pipe, the C runtime there buffers
it four kilobytes at a time, where C promises it is not fully buffered. The
echo flushed each line and the library's own — the device inventory,
`--frame-times`, every warning — did not, so they arrived in blocks or at
exit, and a program that was killed took the last block with it. The
default sink now flushes after each line (`emit()` in `src/core/error.c`):
on the laptop the inventory arrives as the window opens and a frame line
every half second after it, where the first of either used to come sixteen
seconds in. A caller's own sink was never affected, and a program's own
`stdout` still is, so the probe closes the window and does not kill it.
Thirteen trees rebuilt for it without a warning, and the rounds held on all
five environments — Wayland 56, X11 74, the two guests 69 each and the
laptop 66, with captures — as did AddressSanitizer
and ThreadSanitizer on the two native targets (53 and 74 each) and
validation with sync and best-practices on those two and the laptop.
`fenestal-testbed.exe --frame-times` on that laptop is `frame 16.66 ms`, 60
fps, `hold 0.00`: the high-resolution wait holds on Windows 11 itself, and
the 17–25 fps is gone there.

**A lifetime gives back what it took, on Windows itself.**
`fenestal-dev lifecycle`, twenty lifetimes on each laptop: handles and USER
objects flat on all four devices, GDI objects flat on both Intel ones (11
and 10 throughout) -- and one higher per lifetime on both NVIDIA ones, 12
to 31 on the GTX 1050 Ti. That one is the driver's. `tools/probe/gdi.c`,
with no fenestal in it, makes a window, an instance, a device and a
swapchain and takes them down again: on the NVIDIA device each such
lifetime keeps one GDI object, on the Intel device none, and fifty
swapchains recreated on one live device -- what a resize makes -- keep
none. So it is one a device, which is one an `fnl_init()` and one a
device-loss recovery, and never one a resize; the lifecycle round allows
exactly that on an NVIDIA device and names it when it does.

**A captured click stays the scene's, wherever the hidden cursor is.** A
captured pointer was pushed to the top-left -- on Win32 the hidden
cursor is confined to the client area, so that is the bar and a resize
corner -- and pressed there. Before `deco_hit()` answered content while
captured, `WM_NCHITTEST` handed that press to the window manager, and no
button event reached the caller: a build without the change failed the round's
check, and with it both laptops passed (69 and 65 checks, none failed). The C
round has no such check.

### Windows: no Direct3D 11 bridge

**Every renderer presents through the API it draws with.** Two bridges
once took a window's frames another way on Win32: Vulkan drew into images
that were Direct3D 11 textures shared with a Direct3D 11 device on the
same adapter, which copied each frame into a DXGI swapchain and presented
it (`present_dxgi.c`); and Direct3D 12 took the window through a Direct3D
11 swapchain where DWM was measured composing its own (`present_d3d11.c`).
Both are removed, and `d3d11.dll` with them: no tree links Direct3D 11 or
loads it, and the link line is the system's own libraries as it was
(`d3d11.dll` was always loaded at run time). The Vulkan renderer's
external-memory and keyed-mutex extensions went with them, and so did
`FNL_VK_DXGI`, `FNL_D3D12_DXGI11`, the GPU box's second entry for a device
that could share, and the one value `fnl_gpu_via_at()` and
`fnl_renderer_via()` ever said, "D3D11"; the two getters stay for the 1.x
ABI and return "".

**What the removal costs, measured before it.**

- Vulkan on Win32 keeps its own swapchain, which is made anew at every
  size; Intel's driver takes 25 to 30 ms over one, 33 to 44 fps through a
  drag at three quarters of a core. Windows shows the frames a refresh
  later: PresentMon put the GTX 960M's own window composed by DWM at 73 ms
  from latch to screen and the GTX 1050 Ti's at 36, against 20 through
  DXGI on both; on the HD 630 the two ways were 36.7 ms composed against
  20.1 flipped. Flat out, the 960M's own swapchain made 774 fps against
  871 through DXGI.
- Direct3D 12 in a window on a WDDM 2.1 driver -- aspire's HD 530 --
  stays composed: 36.9 ms from latch to screen where the Direct3D 11
  swapchain was 20.2. Every other GPU measured flips Direct3D 12's own
  swapchain, so nothing changes there.
- Vulkan on Windows has no display-path stamps either way: NVIDIA's and
  Intel's drivers offer neither `VK_EXT_present_timing` nor
  `VK_GOOGLE_display_timing` on their own Win32 swapchain, so a round
  there is timed by the frame's own record alone.

**Two frames queued while a window is sized.** A window being sized has
buffers larger than it, which DWM composes, and a composed frame on
aspire's WDDM 2.1 display holds its buffer and the frame-latency object a
refresh longer than on schenker's. Direct3D 12 queues two while the window
is sized and one at rest (`app_buffer_at_rest()`): one queued, a drag drew
47 fps on the 960M, and two hold 60; back to one at rest leaves nothing
queued (20.1 ms from latch to screen after five seconds at two, as
without). Not the latency wait skipped while sizing, which held 60 too:
the late latch learns from that wait, and taught by frames that skipped it
it held nothing after -- 32 ms at rest against 19.8.

**A rank file from before a GPU was one key.** Its keys of the two ways
apart (`vulkan-D3D11|...`) are dropped as it is read (`src/core/rank.c`),
so a figure for a way no GPU is listed by any more is never ranked on.

### macOS: Cocoa, and Metal beside Vulkan

`src/backend/cocoa/cocoa.m` and `src/renderer/metal/` are driven by the round,
on the Mac (`macos-metal-native` and `macos-vulkan-native`;
tools/drive/README.md *Driving a window*): 64 checks with captures under each
tree, none failed, three not applicable in the first runs -- the move to
another monitor, with one there then; the drawn pointer, which is the window
server's; and a display mode from the titlebar, since the window server sizes
and places the window. The Mac has driven two panels since 2026-11-06 (below),
so the move is a check the round can run. Among them is
what the design assumed of AppKit: `miniaturize:` and `zoom:` on a borderless
window, its fullscreen on one, the resize loop and the drag, and the layer's
top-left gravity, the frame filling the window after eight resizes back to back
with none of it black. What follows is the design and the
reasons for it; what it still assumes and has not seen is in *Never run on the
hardware*. What the first runs showed, started over ssh with nothing else on the
desktop: a program started from an ssh session reaches the window server as the
logged-in user and opens its window; both trees found the HD 630 and presented,
the testbed at 48 to 52 frames a second under Metal and 55 to 58 under Vulkan on
MoltenVK, on a 60 Hz panel, before going to rest (the difference was the
timer's, below, and not the API's); and minimal's window reported its 960x600
area, scale 120 and "Built-in Display" with 1920x960 of room, the panel less the
menu bar and the Dock. MoltenVK says once for each strip pipeline that Metal
cannot turn primitive restart off, which reaches only an indexed strip, and the
overlay's are drawn without indices. Captured on the Mac (`screencapture` over
ssh, which the Screen Recording permission for
`/usr/libexec/sshd-keygen-wrapper` allows, granted by hand), both programs drew
what they draw elsewhere under Metal: the testbed's bar, controls, panels and
pattern, and minimal's textured cubes, depth-tested, at 57 frames a second. The
Mac is schenker, booted from a USB stick into macOS 26 (`power.c boot schenker
macos`), its HD 630 the device and its GTX 1050 Ti hidden, so a frame there is a
real GPU's and not a rasteriser's.

**The Mac drives two panels, from power-up.** Until 2026-11-06 the stick
drove one at a time: with the iiyama PL4071UH on its HDMI, the built-in
panel was black while macOS called it online, the main display and powered
(no display sleep), and unplugging the external brought it back. Both show
together now, and four things make that so, each needed. The firmware's
hidden *Primary IGFX Boot Display* is LFP, where its default lights the
external alone. An OpenCore driver of the lab's (`PipeOff.efi`, run before
macOS) switches off every pipe the firmware lit beside the built-in
panel's: Apple's Kaby Lake driver scans that panel out of a framebuffer
slot in stolen memory, and only slot 0, the firmware's boot pipe, shows a
picture there -- booted on the external, the panel trained its link, took
slot 1 and stayed black; with the panel dark the driver also raises its
supply, or macOS finds no EDID over AUX and drops it. `igfxagdc=0` is the
third: with AGDC on, an external plugged in later stops at *AGDC managing
Display* and never gets a pipe. `igfxonln=1 igfxonlnfbs=0x01` is the
fourth: on a display sleep the framebuffer driver asks the HDMI port for
its status over DisplayPort AUX, times out and frees it, where the list
holds framebuffer 1 online; WhateverGreen ignores the list without
`igfxonln`. tools/drive/README.md *Driving a window* says what each is and
how the stick is set up. Both have survived a display sleep with the
external attached, and an external plugged in after login shows beside the
panel. The external's 3840x2160 mode is 30 Hz over that port and has shown
artifacts when set at boot; 2560x1440 @60 is the mode kept, set with a
display configuration -- `CGDisplaySetDisplayMode()` reports success and
changes nothing. A maximized window moved from Built-in Display to
PL4071UH and back, maximized at each step and home again (2026-11-05,
read from the window's reports: the built-in was dark then, so there was
no picture on it to capture). With both lit, the round moved the window
between them and back under each renderer -- 95 checks under Metal
and Vulkan, none failed (2026-11-06).

**The window is borderless and the library draws all of it**, as on Win32.
A titled window with its bar made transparent was the alternative, and it
keeps a strip AppKit owns across the top of the content: a press there is a
window drag before the view hears of it, which is where the library's own
buttons are. So the style is borderless, resizable and miniaturizable, the
window says it can be key and main (borderless ones decline both by
default), and the edges are the inner margin `deco_hit()` already answers
for where a backend has no ring. A move is AppKit's own --
`performWindowDragWithEvent:`, handed the press, so it snaps and tiles as a
titlebar's would -- and a resize is the library's: no AppKit call resizes a
window from an edge it does not draw, so
`cocoa_begin_resize()` follows the pointer from the press until the release,
held at the floor, one `setFrame:` a step (AppKit has an edge resize of its own
beside it, held at `minSize`: *The size floor*). Maximize is AppKit's zoom and
fullscreen its own fullscreen, a space of its own with the menu bar and the
Dock gone.

**A key pressed inside AppKit's fullscreen animation is the window
server's.** The library says the new state at the will, and the did
comes 560 to 670 ms later; a key pressed between the two never reaches
the window -- its release, after the did, does -- so a caller or a hand
that answers the state at once has its key dropped by macOS. A round on
the Mac pressed its next F11 0.3 s after the state and lost one of eight,
one round in two, ending in fullscreen after an even number of presses
(2026-10-31, read off a log of every ask and notification with times:
the eighth press drew no ask at all). The round waits the animation out: after
each press for the state's event, and then until 0.9 s have passed with none
(`transition()` in `stress.c`). And a fullscreen asked for through the
library inside the animation, which AppKit ignores there, is kept and
settled from the did, or from a transition that failed, where the
window is not already so (`BackendState::fs_owed`, `fs_settle()`) -- asked 0.25
s later and not in the notification, which is still inside the animation, and
again every half second until the window is so, some two dozen times at most
(`fsSettleLater:`). A maximize asked for inside it is kept the same way
(`fs_max_owed`).

**Through AppKit's fullscreen transition the window server drops every
frame.** Between `windowWillEnterFullScreen` and `windowDidEnterFullScreen`
-- 600 to 670 ms on schenker, 560 the way out -- Metal's presented handler
reported every drawable but one with a `presentedTime` of 0, never shown,
and what the window showed was the last frame shown before the will. AppKit
resizes the window once, to the size it ends at, 57 ms after the will going
in and 11 going out, and sends no size between. A screen recording of the
testbed (`screencapture -v` on the Mac, frame by frame) showed what that
left: going in, the old 1280x754 frame standing in the corner of a screen
otherwise the window's background grey for 350 ms after the animation had
visibly ended; coming out, the full-screen frame cropped to the window for
500 ms. Nothing can be presented then, so the layer's gravity is what is
chosen: through the transition the held frame is stretched to the window
(`kCAGravityResize`, `layer_hold()`), which reads as AppKit's own zoom, and
pinned again at the did, or at a transition that failed. The size AppKit
resizes to is published at once like any other, so the first frame the
window server takes at the did is already at it. Pinned is
`kCAGravityBottomLeft`: an unflipped layer's top is its bottom edge, and
`kCAGravityTopLeft` held a frame at the window's bottom-left. A drag of the
corner holds the bar and the frame's top left still under the pointer, at
56 to 60 frames a second.

**The press is held until AppKit or the view says it ended.** The move is
asked for once the pointer is past the slop, a turn or more after the
mouse-down, and AppKit takes that mouse-down as late as that: a probe window
handed the press from its first drag event, from the turn after, or the
drag event itself moved under posted input alike. What AppKit's drag and
the resize loop keep is the release, so the caller is owed one: it is paid as
either call returns (`left_release()`), and what is still owed then at the next
move with no button down -- never at a drag, whose press is the one the move is
handed. Paid at a drag, the titlebar moved nothing: the press was gone by the
time the slop was passed.

**AppKit is the main thread's.** `fnl_init()` is refused on any other with
`FNL_ERR_INVALID_ARGUMENT`, which the seam's rule already implies for the
pump. The render thread touches no AppKit object: what it asks of the window is
two atomics the delegate keeps (`on_screen`, and `occluded` from the occlusion
state), and what it presents into is the view's `CAMetalLayer`, which any
thread may use. The layer is the backend's, made with the view and hosted
by it, so both graphics APIs present into the same object: Metal directly,
Vulkan through MoltenVK's `VK_EXT_metal_surface`.

**The wakeup is a pipe**, whose read end is a run-loop source in the common
modes. A write is the one thing a signal handler may do, which rules out
posting an event from `wakeup()` itself; and the common modes reach the
tracking loops of a drag, a resize and a menu, where the pump is not the one
waiting. In the pump's own wait the source posts an event that ends it and
`fnl_run()` drains; in any other loop it drains itself, as Win32's
`FNL_WM_WAKEUP` does inside its modal loops.

**The view can outlive its App by one turn of the loop.** A window ordered
out is an exit for its tracking area, and AppKit's dequeue monitor may
route it on a later turn -- after `fnl_shutdown()`, and in a process that
opens another lifetime, into that one's pump. So the view detaches before
the window goes: its area is removed and its `app` cleared, a view with no
App installs no area when AppKit asks it to update, and the pointer
handlers return on a view that has lost it. The alternative -- an area
kept until the view is deallocated -- faulted in `mouseExited:` through a
NULL App at 0x140, the field's offset, when the bench's repeats closed one
lifetime and opened the next (2026-11-05, schenker, the first three-run
Mac bench; EXC_BAD_ACCESS on the main thread).

**Keys are virtual key codes**, which name a key by its place on the board as
`FnlKey` does, so `MAC_KEYS` is the whole translation but for the volume keys
and mute, which AppKit delivers as a system-defined event (`cocoa_media_key()`).
A PC keyboard's keys land where macOS puts them: Insert on Help, Num Lock on the
keypad's Clear, Print Screen, Scroll Lock and Pause on F13 to F15. An ISO board
reports the key left of 1 and the one beside left Shift swapped against an ANSI
one, and they are swapped back (HIToolbox's `KBGetLayoutType`, asked by name so
that Carbon stays off the link line). A modifier is a `flagsChanged`, its side
in the flags' device-dependent bits, and Caps Lock reports the lock and not the
key, so each change is one press. AppKit sends no key release while Command
is held; a local monitor hands those to the window, for a key whose press the
view delivered. **Text is AppKit's**: in text entry the key goes through
`interpretKeyEvents`, whose `NSTextInputClient` answers are the composition
(marked text, which a dead key starts) and the committed text, and outside it a
key types nothing but in the titlebar's frame-rate box. The
client is a sink and keeps no text: every editing command it is sent is a key
the caller has already had, and the marked text is the whole document, so
`markedRange` is `{0, length}` while there is one. Focus lost, or text entry
switched off, discards a composition still up (`discardMarkedText`), as X11
and Wayland drop theirs. A held letter repeats and types each time, as
`fenestal.h` promises of text entry, which macOS's press-and-hold does not
do: it holds the repeats back to offer accents, and the round's held A typed
nothing for its first five. `ApplePressAndHoldEnabled` is registered off as
the program's default, so a user who set it either way still has their way,
and the accents are the dead keys'.

**The view is given the keys back** each time the window becomes key and
each time it enters or leaves fullscreen. AppKit's fullscreen leaves the
window itself the first responder; a key then reached nothing while clicks,
which find the view by where they land, went on arriving.

**The capture detaches the cursor from the mouse**
(`CGAssociateMouseAndMouseCursorPosition`) and hides it, and the events'
deltas are the movement; it is handed back while the window is not key, as
Win32's clip is, and the cursor is put back where the reticle is when it
ends. A click into the content takes the pointer, as everywhere: the first
click on a window that is not in front is accepted only where it would not --
over the bar, a resize edge, an open list, what the caller claimed
(`fnl_claim()`) or all of a `content_is_ui` window -- so that bringing the
window forward does not capture.

**The scale is the backing store's**, 1 or 2, so a library point is an AppKit
point unless `--scale` overrides it -- and then, as on Win32, the window's
pixels stay what AppKit gave and the library's points are those pixels at the
override.

**The layer is tagged sRGB**, which is what the frame's values are (extended
linear sRGB under HDR), and the window server matches them to the display's
profile. Untagged, they were shown as the panel's own colours, unconverted: the
bar's sRGB 41,41,46 came back from the screen as 45,45,49, and a wide-gamut
panel would oversaturate everything. MoltenVK tags the layer the same way from
the swapchain's colour space, so the two trees' pictures agree.

**Metal is recorded afresh for every frame**, as Direct3D 12 is: a
command buffer is used once. Every pipeline is made for the window's pass --
the drawable's `BGRA8Unorm_sRGB` (`RGBA16Float` under HDR), the window's
`Depth32Float`, one sample -- and the scene's images are the same format, so one
set of pipelines draws into both, MLAA's pass taking the scene's depth for that
reason only. TAAU's resolve is the exception: it samples that depth, so its pass
and its pipeline have none. A command buffer keeps every object it names alive
until it has run, so a target or an atlas replaced while a frame is in flight is
simply let go, where Direct3D 12 drains its queue; only the overlay's arenas,
which the CPU writes, wait for their frame slot. The layer's `nextDrawable` is
the throttle, as Vulkan's acquire is, and `displaySyncEnabled` is vsync. The
drawables are two, for the latency (a third lets the scene be recorded a refresh
early), and a window that is covered is the occlusion state's
to report, through the bridge, since the layer still hands out drawables
there that the window server never shows.

**A thread of the library's waits under the time-constraint policy** on
macOS (`fnl_thread_start()` in `core/thread.h`), for the reason Windows'
waits are on a high-resolution timer. The kernel coalesces an ordinary
thread's timer by a share of its interval -- the interval shifted right by
its tier's scale, capped per tier (`sysctl kern.timer_coalesce_tier*`):
measured on schenker from a program started over ssh, 1, 5 and 16.7 ms
waits came back 0.6, 2.4 and 7.2 ms late on average, alike for a condition
variable, `nanosleep` and `mach_wait_until`, and the testbed's 16.7 ms
spacing hold 3.5 to 4 late. That is past `PACE_LATE_MAX`, so each hold was
read as a stall and the next frame spaced from the late return: 46 to 52
frames a second on the 60 Hz panel, the same under Metal and under Vulkan.
Asking for the user-interactive class, which would cap the leeway at 1 ms
in a foreground application, moved nothing for one started from a shell;
`NSActivityLatencyCritical` moved nothing either. Under the time-constraint
policy -- aperiodic, a 5 ms share of a 10 ms constraint, preemptible, which
the kernel takes back from a thread that overruns it -- the same waits came
back 0.15 to 0.19 ms late, and both renderers drew 60 frames a second from
the first.

### Comparing the three

The claim the backends make is that a caller sees one window, so the
check worth running is the same sequence on more than one of them and a
comparison of what each *reports* — not of what the window server did, which is
allowed to differ. Two shapes, each made on Wayland, X11 and Win32:

*Driven*, by the one round that runs in every environment (see
tools/drive/README.md *Driving a window*). The
comparison that wants the window server's own account was made on X11, where a
window's rectangle can be asked for. Open, pick 800x600 from the size
drop-down, `F11` in and out, maximize and restore: the window rectangle and the
area the library published agreed at every step, and both round trips came back
to exactly 800x600 with no drift. The round asks the same of the size the window
opened at -- four `F11` cycles and the exact area after, a maximize and a
restore, a size asked for and the one it had -- and takes no row of the size
box but on KMS, where the rows are display modes.

*Undriven*, on those three, comparing the first state line at a range of
`--scale=`. It is the check for the Win32 sizing above: at 1.25 all three
report 1600x900 of area, where a creation size that missed the override
reports 1280x711. At 3.0 the two physical backends differ from Wayland, and
correctly — there the window stays 1280x754 *points* and only the buffer is
three times the size, so it fits the screen, while a physical window three
times as wide does not and the window manager clamps it.

## Checking it

There is no test target and no `install()`. Correctness is checked by the
checker variants; by what a native build runs -- `verifyfont`, `verifykeymap`,
the fuzz harnesses, the ABI and header checks, `check-layering.c` and
`check-tables.c`; and by `tools/drive/stress.c`, which drives a real window
with synthetic input in every environment that will run here. It needs a
desktop, which is part of why there is no test target.
`tools/drive/pace_sweep.c` is the performance half of the same idea.

```sh
R=build/linux/linux-x86_64-v2/release
$R/stress                    # every environment
$R/stress x11-vulkan         # one of them
$R/stress --variant tsan     # under a checker
$R/stress --capture          # opt in to pictures
```

The round, the pace instrument and everything else that drives a window are
described in `tools/drive/README.md`: how a window is driven, the ledger that
records what ran where, and what the harness has had to learn about each
desk. Below are the checks themselves.

```sh
# Vulkan validation in the library's instance alone, with the two checks
# that are off by default (VK_LOADER_LAYERS_ENABLE='*validation' puts it
# in every instance of the process)
FNL_VK_VALIDATION=1 VK_LAYER_VALIDATE_SYNC=1 \
VK_LAYER_VALIDATE_BEST_PRACTICES=1 \
  ./build/linux/linux-x86_64-v2/release/fenestal-testbed

# ThreadSanitizer; see tsan.supp for what is suppressed and why
./build.sh linux-x86_64-v2 tsan
TSAN_OPTIONS=suppressions=$PWD/tsan.supp \
  ./build/linux/linux-x86_64-v2/tsan/fenestal-testbed

# Address + UndefinedBehaviour, which share a build
./build.sh linux-x86_64-v2 asan
./build/linux/linux-x86_64-v2/asan/fenestal-testbed

# The public API called wrongly on purpose -- a NULL app at every entry
# point, descriptor sizes no build produced, overlay calls outside on_overlay,
# fnl_run() off its thread, fnl_shutdown() from a callback -- and then twenty
# lifetimes in one process, with descriptors and threads (handles and GDI/USER
# objects on Windows) after the last compared against after the first. Its
# first run found the wakeup eventfd and epoll set left open by every
# lifetime that installed the signal handlers; teardown now waits the
# handlers out and closes them.
FNL_BACKEND=x11 ./build/linux/linux-x86_64-v2/asan/fenestal-dev lifecycle 20

# SIGINT, SIGTERM and SIGHUP at random moments -- before the window is up,
# while frames run, and a second one into the teardown the first began --
# under a checker. A run passes on a clean exit within its bound and a log
# with no report. 30 runs each, both native platforms, asan and tsan: none
# failed.
build/linux/linux-x86_64-v2/release/signals x11-vulkan --variant tsan --runs 30

# Each checker made to see the bug it exists for, in the Debug trees a
# round runs here: FNL_SELFTEST=asan|ubsan|tsan|assert commits one at
# fnl_init(), and this fails on a checker that stays silent. Each Linux
# tree runs under X11 and under Wayland.
build/linux/linux-x86_64-v2/release/selftest

# Memcheck, for the uninitialised read ASan cannot see. Only on lavapipe:
# valgrind cannot follow a hardware driver. valgrind.supp holds what is the
# driver's own, each entry anchored on a frame inside it.
VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json FNL_BACKEND=x11 \
  valgrind --suppressions=valgrind.supp --error-exitcode=99 \
  ./build/linux/linux-x86_64-v2/gc/fenestal-testbed

# Two more static analysers, beside -fanalyzer below: clang's, on a throwaway
# Debug tree, and cppcheck. Both reported what is now fixed and nothing else.
# Clang's on the Windows code is a tree of its own (win64-clang-ucrt analyzer,
# below).
scan-build-21 --use-cc=clang-21 cmake -S . -B /tmp/sb \
  -DCMAKE_BUILD_TYPE=Debug \
  -DFNL_FONT_DIR=$PWD/build/linux/linux-x86_64-v2/release/generated
scan-build-21 --use-cc=clang-21 --status-bugs cmake --build /tmp/sb -j
cppcheck --std=c11 --enable=warning,portability,performance -D__GNUC__ \
  --include=/usr/include/wayland-util.h -Isrc -Iinclude -Itools \
  -Ibuild/linux/linux-x86_64-v2/release/generated \
  --suppress=missingIncludeSystem src/core/*.c src/backend/*.c \
  src/backend/wayland/*.c src/renderer/vulkan/*.c

# GCC's static analyser, and a link with every unreferenced section discarded.
# Both are compile- and link-time passes with no runtime behind them, which is
# why the mingw-w64 targets take them; win64-clang-ucrt's analyser is the Clang
# Static Analyzer, failing on any finding. The tsan tree is linked the gc way
# too.
./build.sh linux-x86_64-v2 analyzer
./build.sh win64-gcc-ucrt analyzer
./build.sh win64-clang-ucrt analyzer
./build.sh linux-x86_64-v2 gc
./build.sh win64-gcc-ucrt gc
./build.sh win64-clang-ucrt gc

# What gc discarded. Off by default: it runs to tens of thousands of lines over
# a sweep, of which about ten are this project's own functions.
FNL_GC_PRINT=1 ./build.sh linux-x86_64-v2 gc 2>&1 | grep "'\.text\.fnl"
```

**A driver's frames are named from its debug info, which the bare machines
are given.** The distributions strip their Vulkan drivers, so a report
through one reads `libvulkan_nouveau.so+0x41547e` and nothing more, and an
entry could key on the whole library -- every Vulkan call of ours. On
schenker's GTX 1050 Ti (NVK, Mesa 26.2.4) the Xorg round under
ThreadSanitizer failed on one such report in about one run in three: a
`free` on the render thread retiring a swapchain's images against the
`calloc` of the same block on the reaper's `vkDestroySwapchainKHR`. With
the driver's debug info fetched by build id from Arch's debuginfod, both
frames are `util_vma_heap_free()` (`src/util/vma.c`): the driver handing
GPU addresses back to its heap under the device's lock, a `simple_mtx`,
which is a bare futex TSan does not see. `tsan.supp` keys on that function,
Mesa's own list of free ranges and no memory of ours. libbacktrace, which
names frames for GCC's sanitizers, finds the info in
`/usr/lib/debug/.build-id/`, where `round --setup` puts it for
every installed driver; `round --status` names a driver still without it. Where
it is missing the frame stays unnamed and the report fails the round, as
before. With the entry, eleven Xorg rounds under ThreadSanitizer on NVK, none
failed; in one, `print_suppressions=1` showed the entry matching the
race.

The same holds for the Vulkan layers, and `--setup` fetches theirs too:
libgallium, the library every gallium driver is (iris, llvmpipe), and each
explicit layer's library. Arch's server holds x86-64 builds alone: the Pi 4
(Arch Linux ARM) has none of its own drivers there, and `--setup pi4`
(2026-12-01) read a 404 for every build id it asked -- libEGL_mesa,
libgallium, libvulkan_broadcom, libvulkan_lvp and the validation layer --
so its checkers' driver frames stay unnamed, as there is no ARM debuginfod
for the distribution to fetch from. The first KMS rounds under ThreadSanitizer
on schenker's GTX 1050 Ti on nouveau (Mesa 26.2.5, 2026-10-26) failed on a
handful of reports, every frame between TSan's and our Vulkan entry point
Mesa's, LLVM's or the validation layer's: NVK's descriptor table under its own
lock, lavapipe's compiles inside LLVM, and a lock-order inversion between two of
the validation layer's per-object locks -- the loader's variable the rounds then
set puts the layer in every instance of the process. A checker round now asks
for it with `FNL_VK_VALIDATION=1` instead, which names it in the library's
instance alone. `tsan.supp` keyed seven on the driver's function -- all met
through OpenGL, and gone with it -- and keys LLVM's on its library, which
nothing of ours calls, and says what that was checked against; with them, the
next round met three. Those three have no entry: each innermost frame is
inlined, and GCC's symbolizer (libbacktrace) names no inlined frame in those
libraries with the debug info installed, where binutils' `addr2line` names them
all from the same files -- so a key on the function would match nothing, and one
on the library would hide our own. The layer's info is large (708 MB
on Arch, libgallium's 366 MB), and a stick's persistent space, 3.5 GB free,
holds it.

**Why GCC's symbolizer names a driver's frame in one run and not the
next.** libbacktrace reads the list of loaded libraries once, at the
first frame it names, and never again: a driver the loader opens
after that stays `<null>` for the rest of the process, whatever debug
info is installed, and a `tsan.supp` entry keyed on its functions never
matches: lavapipe's `_mesa_hash_table_copy()`, named in one run of two,
and every innermost NVK frame on nouveau. Seen on schenker (2026-10-31):
`__sanitizer_symbolize_pc()` names `memcpy < blob_write_bytes` where NVK
was loaded before the first frame was named, and `<null>` once anything
was named before the `dlopen`. `external_symbolizer_path` changes
nothing, GCC's runtime never asking an external symbolizer while
libbacktrace is there; and `race:` matches the two accesses' stacks
alone, never where a thread or a block was made. So a bare machine's
`tsan` round preloads the open drivers behind TSan's runtime
(`bare_checker_env()` in `env.c`: `libvulkan_*`, `libgallium*`, `libEGL_mesa`;
not the validation layer, which exports the loader's own
entry points and preloaded takes the loader's place). Named so, the keys
already there match, and NVK's pipeline cache is added, which the
specification makes internally synchronised. With it,
`kms-vulkan-bare@schenker:nouveau` under `tsan` passed twice, a clean log,
and aspire's the same once. This desktop's
own `tsan` rounds go through neither driver, and meet none of it.

**And the validation layer brings reports of its own.** With it in the
library's instance, as a checker round puts it, this desktop's `tsan`
rounds met the layer's own object at a device build -- at `fnl_init`'s
and again at one a GPU move rebuilt -- on both backends: an operator
delete called inside libVkLayer_khronos_validation against the layer's
own `pthread_rwlock_unlock`, on a thread the layer made, our frame only
where the Vulkan call was made. The same rounds at `--validation off`
are clean (Wayland's 79 checks, none failed and no line in the log,
2026-11-29), so the reports are the layer's. Its frames are offsets into
the library with no names (Ubuntu's 1.4.341.0-1, BuildId 12fc6d7c8ae8),
which leaves the module as the key; `tsan.supp`'s last entry is it.

Under ThreadSanitizer a round is not to move the GPU to NVIDIA's own kernel
driver, as it is not to start on it: the window landed there
draws on NVIDIA's Vulkan driver, and the process died in TSan's
allocator (a SEGV, then "nested bug"): NVIDIA's own driver is checked by
ASan and not by TSan, below.
The harness keeps no round off it (`TODO.md`).

**NVIDIA's own driver is checked by ASan and not by TSan.** Its ICD is
closed, so there is no debug info to fetch and an entry can key only on
the library. Under AddressSanitizer, on schenker's GTX 1050 Ti
(580.178.04, 2026-10-19), it leaves 746 to 790 bytes at exit: the D-Bus
connection `vkCreateInstance` opens, and one or two of Present's special
events polled in `vkQueuePresentKHR`. The latter are allocated inside
libxcb, where malloc's fast unwinder stops, so the stack reaches the
driver only with `fast_unwind_on_malloc=0`. `bare_checker_env()` keeps the
ICD loaded, as it keeps lavapipe, and asks for the slow unwinder where
it does; `lsan.supp` keys on the driver's libraries, and
never on libxcb, which our X11 backend allocates through. With it the Xorg
and weston rounds pass under `asan`. ThreadSanitizer cannot run on this
driver at all: the driver's core library does not import `pthread_create` but
looks it up with `dlsym` on `libpthread.so.0`, which finds libc's and not
TSan's interceptor, so TSan has no state for the driver's threads, and
the first `calloc` on one is a SEGV inside TSan's allocator (gdb: the
thread's cache at `0x8`). The harness does not skip such a round (`TODO.md`);
`FNL_GPU=intel` on the same boot, the driver still loaded,
passes `tsan` on Xorg and weston.

**And NVK leaves 32 bytes at each device it builds.** A round's GPU moves
build two on it -- the move to it, and the rebuild after the loss -- and
the exit reports both, on either backend (2026-11-29). The frames are
offsets into Ubuntu's mesa-vulkan-drivers 26.0.8 libvulkan_nouveau.so
(BuildId c1f467b9eaf3), which has no debug info here, and read as an
unknown module until the driver was preloaded: the symbolizer's module
list is read before the loader opens it. `lsan.supp` keys on the module, which
wants the driver preloaded, beside lavapipe; this desktop's rounds preload
nothing (`start_local()` in `env.c`). A `/proc/<pid>/maps` snapshot of the run
named it first.

`build.sh` sets each sanitizer on the compile *and* on both linker variables:
the project links an archive and a shared object, and instrumenting only the
executable would leave nearly all the code out. The host tools -- `mkfont`,
`verifyfont`, `abidump`, `bin2c` -- carry `-fno-sanitize=all` because they run
*during* the build: an instrumented generator is slower for nothing and fails
the build on its own exit status. `verifykeymap` and the fuzz harnesses are
left instrumented (`SANITIZED` in their `fnl_host_tool()` lines).
`verifykeymap`'s second half feeds the parser damaged keymaps, each in an
allocation of exactly its own length, and a harness replays damaged input the
same way: a read a byte past the end is something only a checker sees; they
are quick and free what they take, so neither objection applies.

The `gc` link is worth explaining, because the grep is what makes it useful.
`-Wall` already catches an unused **static**, so the only dead code that can
hide is a non-static function declared in `app.h` and never called — and with
`-ffunction-sections` an uncalled one is a section nothing reaches. It prints
thousands of lines either way, almost all `.rodata.VK_*` enum-name strings the
Vulkan headers emit, which is why the filter is on `.text` and the library's
`fnl_` names; a dead function under another prefix it does not show. **Expect no
output.**

**Silence from a checker is only worth something if you know it was switched
on.** Sync validation reports nothing either when the code is correct or when
the setting was ignored, so it is worth confirming it bites: delete the render
pass's external subpass dependency and the same run produces ten
`SYNC-HAZARD-WRITE-AFTER-READ`. The same sentence applies to the analyser tree:
it is an ordinary incremental build, so a tool built into it once is never
recompiled and never re-warned about. Build it from scratch when the claim
matters.

Both `analyzer` trees report nothing, the host tools included. Three kinds of
buffer are zeroed to get there, each where the analyser cannot carry an
invariant that holds: the scratch block an atlas is decoded into
(`src/core/text_atlas.c`, and each renderer's where that missed: `text.c` in
Vulkan's, `overlay.c` and `overlay.m`) and `verifyfont`'s copies, because a
decode that succeeds has written every byte and `-fanalyzer` cannot follow that
through the range decoder, whose match copy reads back only what the same decode
wrote; and `mkfont`'s cell array, which a fill loop writes whole before the
dedup pass compares it. A `calloc` in place of a `malloc` costs nothing that
shows beside the decode, and is preferred to a pragma, which would hide the next
warning too. So any warning from those trees is a real finding.

The sanitizer trees say something only when a round is driven on them, and
the whole of it was once held from scratch — the three targets' trees
deleted, thirteen rebuilt in 162 s without a gcc warning — with
`monitor_work()` in `win32.c` and the `host` entry on the backend seam.
The round with `--capture` on the two native targets was 56
checks on Wayland and 74 on X11 under `asan`, under `tsan` and under the
validation layer with sync and best-practices on, none failed and none of
the three with a line in any log. The minimal example's round took it too, for
one picture — the library's bar on the second consumer's window, as the
compositor shows it — and was 20 checks wherever a composited picture could be
had and 19 on X11: at release everywhere, the guests included, and on the
native two under each sanitizer and the validation layer.

### Forcing the paths that never run

Fallbacks and recovery paths by definition never run on a machine that is
working, so nothing exercises them unless someone forces it. Most are named
fault sites (`src/core/fault.c`), switched on in a Debug tree -- `asan`,
`tsan` or `gc` -- by `FNL_FAULT` in the environment; a bare name fires every
time the site is reached, `@N` the Nth time only, `%N` every Nth and `*N` the
first N, and a list is comma-separated. Under `NDEBUG` every site is the
constant false. The rest are still one edit each.

```sh
FNL_FAULT='surface-lost@60,create-surface*3' FNL_BACKEND=x11 \
  ./build/linux/linux-x86_64-v2/asan/fenestal-testbed
FNL_FAULT=scene-ms FNL_BACKEND=x11 \
  ./build/linux/linux-x86_64-v2/asan/fenestal-dev lifecycle 6
```

`fenestal-dev lifecycle` is the program for the scene targets: its lifetimes
cycle through the four antialiasing modes and pin the scene size every other
time, so FSAA and TAAU come pinned and MLAA never does. The scaled MLAA image,
which only a scene smaller than its area has, is the one it does not reach: the
testbed's `--bench-run --bench-antialias=mlaa --bench-scene-scale=2` makes it.

| Path | Force it with | Expect |
|---|---|---|
| grayscale text (no `dualSrcBlend`) | `FNL_FAULT=no-dual-src` | legible text, no colour fringing |
| no multisampling | `FNL_FAULT=no-msaa` | FSAA inert, no multisampled pass built |
| no present stamps from the driver (Vulkan) | `FNL_FAULT=no-present-timing`, a Debug tree on KMS's display path or the Mac's MoltenVK | neither `VK_EXT_present_timing` nor `VK_GOOGLE_display_timing` enabled: the frames drawn as before and none stamped as shown, so no latch-to-screen figure there |
| no present fences from the driver (Vulkan) | `FNL_FAULT=no-present-fence`, a Debug tree on X11 with Mesa's SHM present | neither VK_EXT nor VK_KHR_swapchain_maintenance1 enabled, and a retired swapchain waited out by the countdown and the queue's drain alone: `ShmAttach` and `DRI3 FenceFromFD` errors from Xorg at a rapid resize, the path the fences remove |
| UNORM surface | `FNL_FAULT=unorm-surface` | the palette *not* linearised |
| no `wp_viewporter` | `FNL_FAULT=no-viewporter` | integer `set_buffer_scale`; `--scale=1.25` rounds **up** to 2.00 |
| no unaccelerated relative motion (Wayland) | `FNL_FAULT=wl-accelerated-relative`, a Debug tree on Wayland, the pointer captured | `relative motion: the compositor gives no unaccelerated delta; accelerated instead`, once; the reticle moved by the desktop's curve. Run 2026-11-03: `wayland-vulkan` on the `gc` tree, the line once and the round's 75 checks otherwise clean |
| the first backend finds no window server | `FNL_FAULT=backend-no-display@1` on a desktop with `WAYLAND_DISPLAY` and `DISPLAY` both set, `FNL_BACKEND` unset | `Wayland refused (FNL_FAULT)`, then `backend: X11; passed over Wayland: Wayland refused (FNL_FAULT)` and an X11 window |
| the first renderer will not draw here (a build of several) | `FNL_FAULT=renderer-refused@1` in a Debug `win64-gcc-ucrt` or `win64-clang-ucrt` tree, `FNL_RENDERER` unset | `renderer: Vulkan; passed over Direct3D 12: Direct3D 12 refused (FNL_FAULT)`, on the same window |
| a move to another kernel driver is refused | `FNL_FAULT=gpu-driver-refused` in a Debug tree with `FNL_GPU_DRIVER=switch`, then the GPU box onto `<GPU>, on <driver>` | drawn across first where it can be (`GPU driver: drawn on … while … moves to …`), then `GPU driver: … stays on … (FNL_FAULT)`, `Vulkan would not draw here (the GPU did not move); back to …`, and the window drawn again on the GPU it had; nothing run as root. Run on schenker, KMS, with `tools/probe/drivermove.c` in place of the box |
| a move to another kernel driver lands on another GPU | `FNL_FAULT=gpu-driver-missed`, the same | `Vulkan would not draw here (drawn on …, not on the GPU moved); back to …`, then `GPU driver: … back to …`, the GPU on the driver it left and the window drawn again where it was. Run on schenker, KMS, as above |
| a move to another kernel driver is not drawn across | `FNL_FAULT=gpu-driver-uncrossed`, the same | `GPU driver: not drawn across the move (FNL_FAULT)`, `GPU driver: the frames pause for this move and every later one`, and the move made as before, the window drawn on the GPU moved; the next move paused without asking. Run on schenker, KMS, gc tree, a move each way: 1.40 and 0.77 s without a frame |
| something of NVIDIA's driver is left in the process before a move | `FNL_FAULT=gpu-driver-leftover`, the same | `GPU driver: (FNL_FAULT) is open in this process with no renderer built, so … stays on …`, `GPU driver: no move offered from now on: …`, the window drawn again where it was, and the list without the move entry. Run on schenker, KMS, gc tree, the GPU on nouveau |
| a move to another renderer's GPU will not build | `FNL_FAULT=renderer-move-refused@1` in a Debug tree, then the GPU box onto another renderer's GPU | `… would not draw here (… refused (FNL_FAULT)); back to …`, and the window drawn again with the renderer and the GPU it had |
| KMS with no keymap data | `FNL_FAULT=kms-no-keymap` | one line, `no keymap for layout …`; keys arrive and text entry types nothing |
| KMS with no cursor plane | `FNL_FAULT=kms-no-cursor` | one line, `… so the pointer is not shown`; the round still aims by the echo |
| KMS's cursor plane refusing its commits | `FNL_FAULT=kms-cursor-legacy` | three refused with nothing taken, then `KMS: the cursor plane took no atomic commit (…); the legacy cursor ioctl is used`, once, and the pointer drawn by the legacy ioctl for that window's life |
| the glyph atlas outside VRAM | `FNL_FAULT=atlas-out-of-vram` | `the glyph atlas is in system memory: …` where the device allows one (NVK); `… is in VRAM, the only memory this device allows it …` where it does not (`anv` on the HD 630); the text unchanged either way |
| KMS with no device for the display | `FNL_FAULT=kms-no-display` | `KMS: FNL_FAULT: no device takes …; drawing offscreen and copying each frame onto …`, and the copy path on a device that has a display |
| KMS's copy path with no headless surface | `FNL_FAULT=kms-no-display,kms-no-headless` | `KMS: no headless surface for the GPU that will draw; it draws into images of its own`, and the frames by the copy path from the renderer's own images, as NVIDIA's own driver has them without the fault. Run under the fault on both laptops (gc, nouveau): Intel's, NVK and llvmpipe, each move |
| KMS's display path on a duplicate of the card's descriptor | `FNL_FAULT=kms-no-lease`, a Debug tree on KMS, vsync switched off and on | `KMS: … will not be leased (FNL_FAULT); the display path's driver is lent the card's descriptor`, once; the display released at each switch to vsync off and found again at each switch on, 83 to 100 ms as before the lease. Not yet run |
| KMS's copy path read back | `FNL_FAULT=kms-no-scan-import` | No `KMS: the GPU copies each frame into the scanout buffer itself`: the device is made without the dma-buf import, and each frame is read back and copied into the scanout buffer by the CPU. Run with vsync off on elitebook (gc, 2026-12-04): 1161 presents/s against 1611 written in place |
| KMS's direct copy refused at a frame | `FNL_FAULT=kms-scan-refused`, a Debug tree on KMS with vsync off, where the device writes the scanout | `KMS: the scanout buffer's import was refused; each frame is read back and copied into the scanout buffer`, once, and every frame after it read back: the readback made by the first frame that needs it (`ensure_readback()`), before that frame's fence is reset. Run on the Pi and fpbox (gc, the validation layer, 2026-12-04): the one line, and nothing from the layer |
| KMS with a mode or an output that will not show | `FNL_FAULT=kms-mode-refused`, and a mode or an output picked from the titlebar's lists | `KMS: … would not show WxH; back to … at WxH`, the lists' marks and the boxes back on what was, frames resume; on both paths |
| KMS with an output whose monitor leaves as it is lit | `FNL_FAULT=kms-mode-refused,kms-output-dropped`, and an output picked from the titlebar's list | `KMS: … left as it was lit; the window waits for it on …` and the move made again, twice, then `would not show`; frames throughout |
| KMS with a display mode whose swapchain the kernel refuses | `FNL_FAULT=kms-swapchain-refused`, and a mode or an output picked from the titlebar's lists | `the display refused a swapchain on its mode` twice, then `KMS: … would not show WxH; back to …`, frames resume; display path only |
| KMS with the console not given back to an output the window leaves | `FNL_FAULT=kms-console-back`, a Debug tree on KMS, an output picked from the titlebar's list | `KMS: … dark` in place of `KMS: … back to the console`: the output left with no signal, as before the console came back |
| KMS with a driver that will not squeeze a frame into a mode | `FNL_FAULT=kms-fit-refused`, a Debug tree on KMS, a mode of another shape than the panel's picked | `KMS: … would not squeeze WxH into WxH (the atomic commit); stretched to the panel instead`, once a mode; the window the mode's size from the next frame, `fnl_pixel_aspect()` the stretch's |
| KMS with a driver that will not take a computer's timing | `FNL_FAULT=kms-pc-timing-refused`, a Debug tree on KMS, a TV-timed mode picked on an HDMI monitor that overscans | `KMS: … would not take WxH at a computer's timing (…); at the TV timing, which it may overscan`, once a mode, and the mode shown at its TV timing |
| X11's sync value released at the flush, not when Present shows the frame | `FNL_FAULT=x11-sync-at-swap`, `x11-vulkan` in a Debug tree, the border dragged | the drag as before the hold: `pace_sweep.c --border` falls, frames with tens of ms of `other` |
| no refresh rate known on X11 | `FNL_FAULT=x11-refresh`, a Debug tree, `FNL_BACKEND=x11` | every monitor's rate 0, read as unknown: the frames paced by the measured period alone |
| no `FNL_STAMP` to take the clipboard's server time from (X11) | `FNL_FAULT=x11-clip-unstamped`, a Debug tree, `FNL_BACKEND=x11`, a copy and a paste | `the clipboard has no server time to stamp with; copy and paste at CurrentTime`, once; the selection taken and asked for at once, and every paste answered as before, none left to the deadline. Run 2026-11-03: `x11-vulkan`, `gc`, the line once and the round's clipboard checks and 107 others clean |
| a swapchain stuck out of date | `FNL_FAULT=stale-swapchain%300` | `every swapchain at the window's own size is out of date at once (0 in a row); the window's size is nudged` each time; on X11 the window a pixel wider and back, ending at its own size, frames continuing; elsewhere nothing more |
| the display hold's wait never answered (KMS's display path, Vulkan) | `FNL_FAULT=shown-wait-timeout`, a Debug tree on KMS with a device that takes the display | `Vulkan: present N not shown within 100 ms; no display hold on this swapchain`, once a swapchain; frames go on at the refresh, latched a frame earlier, until the next swapchain holds again |
| a swapchain larger than the window refused (X11, Vulkan) | `FNL_FAULT=swapchain-scale-refused`, a Debug tree, `FNL_BACKEND=x11`, the border dragged | `a swapchain larger than the window was refused (FNL_FAULT); sizes recreate it`, once; sizes recreate the swapchain from then on |
| text past the baked ladder | `--scale=3` | glyphs the size the layout wants, resampled and soft |
| device-loss recovery | `FNL_FAULT=device-lost%300` | `device lost -- rebuilding`, then `rebuilt on …`, frames resume |
| surface-loss recovery | `FNL_FAULT=surface-lost%300` | as above, and the `VkSurfaceKHR` is replaced |
| a frame whose recording fails (Vulkan) | `FNL_FAULT=frame-record%200`, a Debug tree | the frame dropped through `frame_bail()`: the swapchain made again, the window drawing on, no validation message. Run 2026-11-28: `fenestal-dev pace 0 8 --settle 1 --draw --no-vsync` on `x11-vulkan`, `asan`, under the layer, both sites armed: 5,288 presents with both sites firing (21 refused submits among them), the process clean |
| a frame whose submit is refused (Vulkan) | `FNL_FAULT=frame-submit%250`, a Debug tree | as above, from the far side of `vkResetFences`: the bail carries the fence, no fence wait left hanging |
| a rebuild that fails *after* the surface came back | `FNL_FAULT=surface-lost@60,recover-objects@1` | `device lost -- rebuilding` again next turn, until it takes |
| a `create_surface()` that refuses | `FNL_FAULT=surface-lost@60,create-surface*3` | `surface lost -- rebuilding` *n* more times, then `rebuilt on …` |
| the handle that call leaves behind | as above, and write a junk `VkSurfaceKHR` into `VK(a)->vk_surface` before failing — which is what the spec permits a driver to leave there | SIGSEGV inside `libvulkan` from `recover_from_loss`, on the retry's `vkDestroySurfaceKHR`. Which is why every bridge (`surface_*.c`) builds into a local and assigns only on success |
| the retired-swapchain early flush | `a->resized = true` every frame, `submitted = false` after `draw_frame()` | `retired_count` reaches `MAX_RETIRED` and `free_all_retired()` runs |
| a half-built retired entry | `FNL_FAULT=framebuffers@2`, and a resize | the next turn rebuilds again, and two submitted frames later `vk_retire_tick()` tears the entry down and the loop carries on |
| an offscreen target the device refuses | `FNL_FAULT=scene-target`, `scene-ms` or `scene-taau`, under `fenestal-dev lifecycle 6`; `scene-mlaa` under the testbed, as above | the first drops the whole target; `scene-ms` costs FSAA alone, `scene-taau` TAAU alone and `scene-mlaa` MLAA alone. One line through the log sink, once per target |
| no buffer for the caller's cursor image (Wayland) | `FNL_FAULT=wl-no-cursor-image`, a Debug tree on Wayland, the testbed's `--cursor-image` | `cursor image: no buffer for it; the shape instead`, and the shape over the content |
| no RENDER cursor for the caller's cursor image (X11) | `FNL_FAULT=x11-no-cursor-image`, a Debug tree, `FNL_BACKEND=x11`, the testbed's `--cursor-image` | `X11: no RENDER cursor; a cursor image is shown as the shape`, once |
| no cursor-plane buffer for the caller's cursor image (KMS) | `FNL_FAULT=kms-no-cursor-image`, a Debug tree, `FNL_BACKEND=kms`, the testbed's `--cursor-image` | `KMS: no buffer for the cursor image (…); the shape instead`, once an image, and the glyph over the content. Not run |
| no cursor made from the caller's cursor image (Win32) | `FNL_FAULT=win32-no-cursor-image`, a Debug `win64-gcc-ucrt` or `win64-clang-ucrt` tree, the testbed's `--cursor-image` | `Win32: no cursor made from the cursor image (error …); the shape instead`, once an image. Not run |
| no `NSCursor` made from the caller's cursor image (Cocoa) | `FNL_FAULT=cocoa-no-cursor-image`, the `macos gc` tree, the testbed's `--cursor-image` | `Cocoa: no cursor made from the cursor image; the shape instead`, once an image. Not run |
| the renderer says the window is not shown | `FNL_FAULT=occluded`, any Debug tree, under `fenestal-dev pace 0 6 --settle 1 --draw --no-vsync` | after the first frame nothing is drawn and the loop parks in `FRAME_WAIT_S` turns: 0.08 s of CPU in 7 s against 7.3 without, on this desktop's X11. Run |
| Direct3D 12 failed on a window with its swapchain on it | `FNL_FAULT=d3d12-after-swapchain@1`, a Debug `win64-gcc-ucrt` or `win64-clang-ucrt` tree, no renderer named and Direct3D 12 first | `renderer: Vulkan; passed over Direct3D 12: FNL_FAULT: after the swapchain`, and Vulkan's frames on the same window. Seen on aspire's HD 530 and GTX 960M (2026-10-31, `FNL_GPU_RANK=off`); a later move to the 960M's Direct3D 12 lands on that window too, and back to Vulkan, no sample black |
| Metal failed on a window with its layer given the device | `FNL_FAULT=metal-after-layer@1`, the `macos gc` tree, no renderer named | `renderer: Vulkan; passed over Metal: FNL_FAULT: after the layer`, MoltenVK drawing the same NSWindow (schenker, 2026-11-01) |
| a frame's Metal command buffer failed, the GPU still there | `FNL_FAULT=metal-cb-failed%120`, the `macos gc` tree, `FNL_RENDERER=metal` | `a frame's command buffer failed: FNL_FAULT`, once in the run, and every frame drawn as before: no loss, no rebuild. Run 2026-12-03 on schenker's HD 630 under macOS 26.7.1: the line once in twenty firings, about 130 frames a second through them, nothing lost or rebuilt. Most buffers are let go by `mt_gpu_time_poll()`, not `wait_slot()`, so both ask `mt_cb_lost()`: asked by the second alone, the site was never reached |
| input stamped by the tick alone on Windows (Win32) | `FNL_FAULT=win32-no-raw-thread`, a Debug `win64-gcc-ucrt` or `win64-clang-ucrt` tree on Windows, with `--frame-times` | `no raw input thread (FNL_FAULT); input latency is read in the tick's steps`, once; no `raw input:` tally at close, a key's `input` figure 0 or about 16 ms over one, and a capture registered on the window as before. Run 2026-11-03: `win64-vulkan-vm` on win10 and win11, `gc`, the line once and 91 checks otherwise clean each |
| no input method composition reported (Win32) | `FNL_FAULT=win32-no-imm32`, a Debug `win64-gcc-ucrt` or `win64-clang-ucrt` tree, a dead key typed | `no input method composition (FNL_FAULT): the system shows it in a window of its own`, once, and no `FNL_EVENT_COMPOSE`; the letter after it typed accented as before |
| no sound service (audio) | `FNL_FAULT=no-audio-service`, a Debug tree, after `fnl_init()` has read the variable, and `fnl_audio_open()` with `FNL_AUDIO_AUTO` | `audio: <service> would not open; the sound is dropped` and the null stream: the callback called with no buffer at the period's pace, and `fnl_audio_frames()` counting; with `no_fallback`, `FNL_ERR_UNSUPPORTED` |
| no short engine period (WASAPI) | `FNL_FAULT=wasapi-no-short-period`, a Debug Windows tree, and `fnl_audio_open()` asking a period below 10 ms (`period` 128 at 48 kHz) | `audio: WASAPI, 48000 Hz, ...` with the engine's default period, about 480 frames, where it was the short one, and no `a N-frame engine period` line; the tone plays as before. Not yet run |
| the sound service stops calling (PipeWire, Core Audio) | `FNL_FAULT=audio-service-quiet`, a Debug Linux or macOS tree, `examples/audio.c` on a working output | `audio: <service> has called nothing for <n> ms; the stream's clock goes on without it`, then `audio: <service> calls again` two seconds after the open; the example's seconds played keep counting through it, at the same pace, and the tone is silent for those two seconds. Not yet run |
| the loading pass refused | `FNL_FAULT=no-transfer-pass`, a Debug tree on software Vulkan in SDR with `scene_transfer` and no antialiasing or scaling | `FNL_TARGET_DIRECT` instead of `FNL_TARGET_TRANSFER`. Not yet run |
| the pixel scene's objects not made | `FNL_FAULT=pixels-refused`, a Debug tree, a program with `pixel_scene` (`examples/pixels.c`), on each renderer, and on Vulkan the software device too (`FNL_TARGET_TRANSFER`) | `pixels: refused (FNL_FAULT); the picture is black` at each device made, and a black scene with the overlay drawn over it -- on the copy path the image cleared black, not left as the image held it. Not yet run |
| any one of the out-of-memory unwinds | `LD_PRELOAD` a `malloc` that fails the *n*th allocation whose caller `dladdr` places inside `libfenestal`, and sweep *n* | a clean `FNL_ERR_OUT_OF_MEMORY` out of `fnl_init()`, or one of the documented tolerances — `vk_find_present_queue()`, at each of its four call sites, and the pipeline cache's read-back and write-out. Never a crash, and nothing left behind across repeated lifetimes |

Five parsers are worth fuzzing rather than reading, each load-bearing on
input this program does not author, and each has a harness in `tools/fuzz/`
behind libFuzzer's entry point: a compositor's keymap (`fuzz_keymap`), the
rules and console files KMS resolves a layout through (`fuzz_rules`), the
atlas streams (`fuzz_font`), the strings drawn (`fuzz_text`) and the MCP
port's requests (`fuzz_json`). Every native
tree builds them against `replay.c` and runs them on every build: the
committed corpus, then a fixed-seed run of damaged copies -- 3,000 keymaps,
3,000 rules files, 10,000 streams, 20,000 strings and 20,000 requests, a
few seconds together under ASan. The clang trees also build each
against libFuzzer (`fuzz_keymap_lf` and the rest) for a campaign, which the
build never runs:

```sh
build/linux/linux-x86_64-v2/clang/fuzz_keymap_lf -max_total_time=600 \
    tools/fuzz/corpus/keymap
```

The first, two minutes each from the committed corpus, ran 132,859 keymaps,
2,204,207 streams and 424,488 strings and found nothing. Below, the hand
campaigns that came before the harnesses, and what they established:

* **`keymap_parse_xkb()`**, the compositor's keymap as text, parsed on the
  thread that pumps input; every key it fills is then typed at every
  modifier, so a map full of nonsense is one `keymap_type()` survives too.

* **`font_decode()` in `tools/font_codec.h`**, the decoder every atlas and the
  cell table come through. 640,000 damaged inputs under ASan and UBSan, each of
  the six atlas streams then shipped and the cell table's in turn, with the
  input and the output allocated to exactly the lengths passed so that one byte
  either side is a report: one to eight bit-flips, the input cut short, the
  input run on with arbitrary bytes, arbitrary bytes throughout, and an output
  length shorter or longer than the stream encodes. No report, no write past
  the output, and no call that failed to return — the loop is bounded by the
  output length, and the slowest call under the sanitizers took a quarter of a
  second. **Not one of the 426,807 damaged streams decoded.** The format
  carries no checksum, but the decoder accepts only a stream it has consumed
  exactly and whose 32-bit code register has come back to zero, and damage
  leaves that register somewhere else: by construction about one damaged
  stream in four thousand million would pass, which is a by-product worth
  having and not a reason to trust a blob more than the executable it is
  linked into. The one thing that does slip through is a wrong *length* on a
  good stream: asked for up to 4096 bytes more than was encoded, 6 calls in
  106,856 succeeded, the flush bytes decoding as a symbol or two. The lengths
  are the generated header's, baked beside the stream, and `verifyfont`
  checks them. Beside that, 213,328 buffers of coverage-like bytes round-trip
  exactly through encode and decode.
* **`utf8_next()` and the glyph lookup**, which draw strings that come from the
  compositor and the driver. 300,000 hostile strings through `text_width()` at
  every size, and a run with overlong forms, surrogates, out-of-range code
  points, truncated sequences and lone continuation bytes installed into
  `gpu_name` and the output list so they reach `text_draw()` for real. Malformed
  input draws U+FFFD, which is what it is for.
* **`json_get()` and the rest** (`src/core/json.c`), the MCP port's requests
  (*Driven from inside*, below): another program's bytes on a socket.
  `fuzz_json` looks up and decodes every member the port asks for (a list of
  its own, which a new member wants a row in) at the top, in `params`, in its
  `arguments` and in the region, mode and size inside those; it walks a batch
  by the port's own `json_each()`, each element probed within its cut, and
  decodes a modifiers list by `json_strs()`, which `mods_parse()` is. The
  nesting is a count and not a recursion, so no depth of brackets reaches the
  stack.

### Driven from inside

`FNL_MCP=1` (or `true`, `on`, `yes`) in a program's environment opens a Model
Context Protocol server inside it, on a socket of its own:
`fenestal-<pid>.sock` in a directory only the user can change --
`$XDG_RUNTIME_DIR` or `$TMPDIR` where that is the user's, and otherwise a
`fenestal-<uid>` directory made 0700 below a shared sticky one, `/tmp` the
last (`%TEMP%` on Windows) -- or the path `FNL_MCP` names, a value with a
`/` or `\` in it. `0`, `false`, `off`, `no` and nothing are off; any other
word is refused with a line in the log, since taking it for a path would
make a file of that name in whatever directory the program started in. A
program opens it the same way by `FnlInitDesc::mcp_socket`, and a non-NULL
value there is the program's decision: the environment does not override
it, so `"0"` forbids the port, and only NULL leaves the choice to
`FNL_MCP` (*The program opens the port* below). A process given privileges
by its file -- setuid, setgid, a file capability -- ignores `FNL_MCP` and
`FNL_MCP_WARP` altogether, its environment being its caller's: Linux's
`AT_SECURE`, `issetugid()` on FreeBSD and macOS.

Every window of a program opens one, at the end of its own build: the first at
`fenestal-<pid>.sock` and the ones after it at `fenestal-<pid>-2.sock`, `-3`,
up to nine, each on the window it was opened for. So a client that drives two
windows opens two connections, one for each, and nothing reaches across from
one window's port to another's -- the port stays a thing of one `App`, its
pump and its render thread. A path `FNL_MCP` names is the program's own and is
not numbered: a second window then finds a program listening there and opens no
port, with a line in the log, which is what a `.mcp.json` naming a fixed socket
wants. A path the descriptor names is the same, and is not numbered either.

The framing is MCP's stdio transport, a JSON-RPC message a line (or a batch of
them, a JSON array), so a client that speaks stdio reaches it through a bridge,
`socat - UNIX-CONNECT:<path>`, or `fenestal-mcp` (`tools/mcpbridge.c`, built in
every tree, which finds the newest socket itself and runs where there is no
socat); README has the `.mcp.json` line. The bridge looks in the same private
directory -- `--dir` prints it, which is how the harness asks -- and takes
only a socket `lstat()` says is the caller's own, so a socket another local
user leaves in a shared directory is not an answer. A request before
`initialize` is answered with -32002 (`ping` apart), and `jsonrpc` must be
`"2.0"`. The port's tools:

| tool | what it is |
|---|---|
| `process` | the process's own figures: the CPU share of one core since the last call (tenths of a percent, sampled at most once a `METRICS_WINDOW`, -1 on the first and where the system will not say), its resident memory, and the frames the window has presented. A round that measures rather than watches reads these instead of a second program's `/proc` |
| `state` | the public getters, as one JSON object: backend, renderer, GPU, the present mode, whether the validation layer is in the process, how many windows the program has, the window, the content's rectangle and the titlebar in points, the content and the scene in pixels, scale, output, the flags, the keys held, where the pointer is (a device's motion as well as the port's), the title, the clipboard and the composition, the GPUs, outputs and modes the drop-downs list, frame rate and costs (`live` keeps them measured) |
| `events` | the event echo's lines (`src/core/echo.c`) for what the program polled since the last call: the newest 256, the older counted, none from before the client connected; `wait_ms` waits for the first line and then for its frame's batch, `until` for the first line that holds a text |
| `key` | a key by name (the schema lists them, aliases such as `Esc`, `Return`, `Ctrl` are taken): tap, press, release or `repeat`, with `modifiers` held round it |
| `text` | up to 4095 bytes of committed characters, paced to the queue's room, and the reply says how many arrived |
| `pointer` | move, press, release, click (`count` 2 or 3), scroll, `drag` (to_x, to_y, in steps), `relative` (a captured pointer's only motion), with `modifiers` |
| `capture` | the next frame presented, read back from the GPU, as a PNG shrunk to `max_width` after a `region` crop; a move to another GPU is waited out |
| `controls` | the library's titlebar controls and window buttons as rectangles in points, with a box's tick or the frame-rate box's number, and the rows of an open drop-down: what to click |
| `log` | the warnings and errors the library has logged, newest first, with the level the sink was handed: `count` of every one written and the last eight's `{level, text}`. A round reads this to know its log was clean, which the text on stderr cannot say -- a level is not in it, so a harness would have to know every line a good round prints by its text and call the rest a complaint |
| `window` | the knobs the titlebar and a caller have: fullscreen, maximized, minimize, antialias, title, vsync, metrics panel, text entry, GPU, output, mode, size, release the pointer, close |
| `fault` | `FNL_FAULT`'s grammar, armed while the program runs, the whole list or none of it; Debug trees (the tool is not listed in the others) |

What it is for: the harness reaches a window from outside, through the
portal, uinput on a bare machine, an agent on a laptop, and much
of `tools/drive/` is that crossing. From inside, a frame can be taken where
no screenshot can be had (the native Wayland window, KMS), input arrives
with no consent dialog and no question of focus, and a fault is armed at
the moment it is wanted rather than at start. An agent driving the testbed
needs nothing beside the program.

What it is not: the window server's side. Input put in where the backend
would put it never passed through the compositor, its focus or its keymap
-- `key` makes no character, which is the layout's and the backend's, and a
titlebar drag asks the window server for a move with no real press behind
it, which it may refuse -- and the picture is the frame as drawn, not as
composited, and has no cursor plane in it (`tools/drive/kms_grab.c` is the
scanout, run as root there). Only the KMS backend keeps a pointer of its own
that the port can move (`FnlBackendVtbl::pointer_warp`): there the cursor
follows. Under a window server the pointer is a person's, and the program is
told of a position the cursor does not show -- unless `FNL_MCP_WARP=1`, which
puts the real cursor there too (`xcb_warp_pointer`, `SetCursorPos`,
`CGWarpMouseCursorPosition`; read back on Windows and macOS by the agents'
`ptr`) and so is for a desktop nobody is using. Wayland has a request
for it only where the compositor offers `wp_pointer_warp_v1` (mutter and KWin
do, weston does not), and the compositor decides, under the enter's serial,
with the pointer inside the window and the point inside its surface. GNOME 50
ignored it for a window that had had no input, and honoured it -- the pointer
read back where it was put -- once the window had been clicked. KWin 6.8.3,
on schenker through a uinput mouse, answered at once with a `wl_pointer.motion`
at the surface point asked for (the window point and the grab ring), input or
none.

**The program opens the port and adds tools to it.** `FNL_MCP` is a fixture
from outside, which a harness sets; a program whose own tests drive it by
the port -- a game that loads a level, steps its clock and reads its state
back -- needs to open it itself and to answer what only it knows.
`FnlInitDesc::mcp_socket` takes `FNL_MCP`'s words. A value there is the
program's, and `FNL_MCP` is read only where it is NULL: a harness that
starts a program which leaves the choice open keeps the last say, and a
program that says `"0"` cannot have the port opened under it.
`fnl_mcp_add_tool()` adds a tool -- a name, a description, its arguments'
schema and a handler -- to the window's port,
which lists it after the library's and calls it like them, on the port's
thread, one call at a time. The handler is copied out of the table under the
port's lock and run with no lock held, so it may call any `[any]` function
of the window's, its own locks included, without an order to keep with the
library's; it answers through an opaque `FnlMcpReply` that wraps the content
being built, with `fnl_mcp_reply_text()` and `fnl_mcp_reply_image()`, the
latter the same PNG writer `capture` uses. The table is a fixed 32, so
adding is one copy under the lock and a call never allocates for the table.
A name is letters, digits, `_` and `-` and no name of the library's: the
port reads a called name into 32 bytes, and a name a library tool has would
never be reached. The schema is checked to be one JSON object and put on one
line, since a message is a line. Tools are a window's, as its port is, and
go with it; `mcp_close()` joins the port's thread, so a window's destruction
waits for a handler that is running. `fnl_mcp_socket()` says where the port
is, which a program prints for the agent that is to connect
(`examples/mcp_tools.c`).

A display that is off or locked -- KDE's idle blank -- sends a window no
frame callbacks, so nothing is drawn, `capture` and a waiting `events` time out
with a line that says so, and `state.shown` is still true: the library has no
way to ask a compositor whether it is drawing, and the port reports what the
library knows. `stress.c` stays the check on all of that; the port is the
check on what the library does with what it is handed, and the oracle beside
a round that drives from outside.

**A round on the port itself** (`round`, `tools/drive/round.c`, 2026-11-28)
takes that side of the seam as its own: the program is started here and its
port found by its pid, and every section asks the library rather than the
desktop -- `controls` for the titlebar's own rectangles instead of the layout
constants `stress.c` keeps, `key` and `pointer` for input instead of the portal
or uinput, `capture` for the frame instead of the compositor, and, in a Debug
tree, `fault` to arm a site *while the program runs*. That last is the one
`FNL_FAULT` cannot do: the recovery paths are forced one after another in one
lifetime -- `frame-record`, `frame-submit` and `device-lost`; the lost surface
is not among them -- each followed by a frame read back, so "the window drew on"
is a picture and not only a line. Its sections are the library's own: the keys,
the titlebar's controls, the window's knobs, the pointer and its capture, the
frame read back, a move to another GPU and another output, the log's warnings,
the forced faults, and, where round started the program itself on this machine,
a second window of a second program through the port that window opens for
itself. Thirty-three checks in about twenty seconds at release, and two minutes
for both backends and all four trees against `stress.c`'s half hour, since
nothing waits on a compositor's animation.

What it gives up is what the desktop does: a drag on the border, the
manager's minimize, a paste from another program, the composited picture.
Those stay in `stress.c`, which is the round for the window server. Three
things it had to learn, each of them the port's rather than the library's:
`key` Tap of F12 is the testbed's own binding and is echoed from the window
that receives it; a click's press and its release can fall either side of one
`events` call under a checker, so a check that counts them collects until it
has them; and a click that is not a double-click waits out
`DECO_DBLCLICK_MS` *before* pressing, which is why two `click` calls are two
clicks where a hand's two would be one.

The stress round is that seam put together (`stress`, `tools/drive/stress.c`,
2026-11-30): it starts the program, and the half only the window server can
answer is `env.c`'s -- the X server's rectangle, focus, work area and
properties through core xcb (`x11q.c`), a hand through the compositor's held
`portal --serve` session, and a picture read through ImageMagick's PPM
(`shot.c`). The text entry is there too: what a key, Shift, Space, Ctrl and
a held key's repeats type, and the composing paths each environment has --
the library's own on X11's spare keycode, the desk's layout through
gsettings, the compositor's input method, the bare machines' console layout
key by key with its dead sequences, and KMS's second group. The library's
checks are not written twice: `round` is run
against the same window's port (`--socket`, `--keep-alive`), and its count is
folded into the stress round's. The port serves one client, so the stress round
lets go of the port before round connects; the frame a picture check reads is
the port's own capture, because XWayland refuses `GetImage` on its root and a
window's own drawable can be a frame behind what is on screen. `x11-vulkan`
passes 64 checks and `wayland-vulkan` 45 with `--capture`, the composited
titlebar among them.

The bare machines are the same round with the outside half moved there. The
tree is staged (`bare_stage`), the program started over ssh with the server's
`DISPLAY`/`XAUTHORITY` or `WAYLAND_DISPLAY`/`XDG_RUNTIME_DIR`, and the port
reached by `round --connect`, whose command is the same ssh bridge: there is
no local socket to connect. A hand is `uinput-hands`, a keyboard and a mouse
made of uinput and run there as root -- made *before* the program, because a
bare display reads its keyboard at open and one made after it is the warning
and no input (the Pi's KMS backend found that). The X server is reached by its
socket forwarded to a loopback port (`x11_forward()` in `env.c`),
the remote cookie rewritten for that port, because the cookie's display
number and the address family are both part of the lookup. On the Pi that
is 31 checks for KMS, 54 for X11 with no manager and 41 for weston. Two
things it found on the way: Linux cuts a process's name to fifteen
characters, so `pkill -x fenestal-testbed` left the old program holding the
staged file; and **weston 15 with no shell named runs kiosk**, which
maximises every window and ignores `unset_maximized`, so the ini names
`shell=desktop` and round asks again for a request weston drops. Two more
came with the layout checks: a bare Xorg keeps the US keymap on the device
it opened, so `setxkbmap` after the start changes the core keyboard alone
and the console's layout is given to every keyboard by `-configdir` and an
InputClass; and XWayland's root warp is not a plain root warp -- a window's
own is, and a bare server's is used for the drags whose travel must not be
libinput's. The KMS round's pictures are the scanout, `kms_grab.c`: the
framebuffer mapped with `MAP_DUMB`'s fake offset used before `GEM_CLOSE`
(i915's mmap is refused otherwise), its tiled layout decoded, and where the
CPU may not map it -- i915's display path, amdgpu's VRAM -- exported and
read back by Mesa's EGL through `dlopen`, with the cursor plane blended in
by its ARGB. That is what `drawn-pointer` needs: the arrow's 119 pixels
where the echo says the pointer is and none at the other spot, seen on the
Pi (102) and schenker (119), 50 and 48 checks, none failed. On this desk
a round's drags, grab ring and wheel failed for stretches of 2026-11-30 and
12-01 as though mutter's portal took a relative motion and moved nothing.
It moved the pointer every time it was tried alone; the aim was wrong. The
port's `pointer_pt` was `App::ptr_x` as it stands, a surface point with
Wayland's grab ring in it, so the harness, which aims by it since the round
became C that day, put the pointer 6 pt inside where it meant to: a press
meant for the ring landed in the scene and captured the pointer, and every
motion after it went to the lock. The port speaks window points both ways
now (`pointer_to()`, `pointer_pt()` in `mcp.c`), and on 2026-12-02 -- the
failures there on every run before it -- the desk's two rounds pass, 80
and 110 checks. Why it came and went in those stretches was not seen.
FreeBSD is the same round with the system's own pieces: Xorg by daemon(8)
and a pidfile, `rc.conf`'s keymap as the XKB names, `vidcontrol` for the
VT, sway for weston (seatd-launch, a literal config, `grim` for the
pictures), and the portable `uinput-hands`; a FreeBSD machine's
forced-hotplug and KMS scanout are off its capabilities, since the one is
sysfs's and the other Linux's DRM ioctls, and its line's own environment
(`MESA_*`, `LP_*`, `VK_*`) is the program's. The round's `-configdir`
must carry the machine's, or name the modesetting driver itself: with
xf86-video-intel installed, a start without it has Xorg autoselect the
legacy DDX, and i915 faults on the GTT mapping it makes -- a kernel
panic (fpbox, 2026-11-30, twice). It names `TearFree` there too (*And
`noshm` tears unless the server is tear-free*), which fpbox has from XLibre
25.1 in xorg-server 21.1's place since 2026-12-05: that release's
modesetting has none. On fpbox that is x11-bare 69 checks, KMS 47 and
sway 50, the last with the two a floating view cannot do.

And on the Mac a synthesized key of virtual keycode 0 (A's place on the
board) never reaches an application, though every other key does and the
agent answers that it posted it (2026-11-30), so the text-entry checks
type S: what they are about is text entry, not the letter.

The laptops are `agent.c`'s, one line protocol for the two agents. The
Windows one is a scheduled task the laptop's user registers; the master ssh
forwards two loopback ports, the agent dials back and the program's stderr
comes down the second. The Mac's is the last command of a held ssh
connection, its stdin and stdout the line; the program itself is ssh's, as
round's `--ssh` starts one. `win64-vulkan-native` and
`win64-d3d12-native` pass 55 checks each, `macos-metal-native` and
`macos-vulkan-native` 55 each. Three things the laptops taught: a Mac's
pointer moves by absolute CGEvents, a relative nudge carrying only a
captured pointer's deltas, so a drag there is a warp a step at a time; a
program closed under a Mac's pointer makes the window server post a move of
its own, so the agent's note is written at its exit, or the next round
skips the machine it just drove; and a Windows agent's `alive` can refuse
the process it names, where a port that still answers cannot. round's own
`--agent` uses that code now, rather than a copy of it.

The Windows agent is C (`windows_agent.c`), built in both Windows trees as
`fenestal-agent.exe` and copied from the newest built here at each connection,
the last one moved aside to `.old` first: Windows renames an image a
process still runs and will not write over it. It replaced a PowerShell
script whose C# `Add-Type` compiled at every start. From `schtasks /run` it
greets in under a second, against 2.6 s for the script, and the testbed it
starts after a cold boot no longer shares the CPU with that compile: its
backend line 0.85 s after the task and its window 4.0 s, against 3.7 and
7.5 s (schenker, 2026-12-02, a cold boot each). The 24 to 29 s a first
testbed took to its window after a boot on 2026-12-01, with `C:\fenestal`
excluded from Defender, did not come back in either, and its cause is not
known. Set side by side on `win64-vulkan-native` the two agents failed the
same two checks, both the round's own: its size floor asked through the
port's `size`, which sizes the area under the bar, with the window's height
(`set_size()` in `stress.c` takes the bar off now).

A drag by a Windows agent is carried in the desktop's pixels, by absolute
moves: a relative `SendInput` is scaled by the user's pointer speed and
acceleration as a device's would be, and on schenker (speed 3 of 20, precision
on) a 150 px titlebar drag went 41 px and its way back next to nothing. Only a
captured pointer is nudged relatively, raw input counting what was sent, and
the agent knows one by the cursor confined to exactly the window's client area
(`clip_to()`): a window's move loop confines it too. `drag_at()` multiplies its
window points by the scale for that agent, a Mac's being in points already, and
the size floor's corner is brought inside the work area as well as the monitor,
since at 125% it was behind the taskbar, which took the press. The drag back,
the resize back and the hand at the floor had failed on both renderers and both
GPUs there, the same with Direct3D 12's retiring entry and without it; after
the three, `win64-vulkan-native` and `win64-d3d12-native` passed 90 checks on
each GPU (2026-12-13).

Beside them is the compositor's side, which nothing inside the window can reach:
`portal` (`tools/drive/portal.c`) speaks the session bus through a client of
this tree's own (`dbus.c`: EXTERNAL authentication, a method call matched to its
answer and, where a portal answers through a `org.freedesktop.portal.Request`,
the Response signal waited for by its path; an `a{sv}` of options written and
results read; SCM_RIGHTS for a descriptor). It makes the xdg desktop portal's
`org.freedesktop.portal.RemoteDesktop` session -- CreateSession,
SelectDevices, Start -- and injects through it, so a key and a motion go
through the compositor, and takes the frame the compositor drew from
Screenshot. That is what a desktop round's hands and its `--capture` pictures
are, with restore tokens kept so a desktop already granted is not asked twice.
ScreenCast is `--record`: its PipeWire stream, whose descriptor
`OpenPipeWireRemote` hands back over the bus, read by GStreamer into a Matroska
file -- `screencast.c`'s job too.

The wire format cost the most: an array's byte length is measured from its
first element and not from the length word; an empty `a{sv}` still carries
the eight-alignment pad after its length, which a body ending in one (a
session's OpenPipeWireRemote options) is short without; a dictionary built in
a buffer of its own and pasted after an object path is aligned to the wrong
origin; the SIGNATURE header field carries `g` whose value is the body's
signature; and a descriptor reaches a client only after it has answered
`NEGOTIATE_UNIX_FD` in its authentication -- so every body is built in one
buffer, and each of those was a bug before it was a rule.

`bench` (`tools/drive/benchc.c`) brings one environment's benchmark record
home the same way: the testbed emits it on stderr between two markers, and
the tool keeps it as `bench_sweep.c` keeps one, through the same code
(`benchkeep.c`): checked, stamped with the commit, written where the reports
read them, and a line in the ledger.

`pace` (`tools/drive/pacers.c`) is the same seam used for a measurement: the
program drives itself, and the port answers its rate (the display window's,
`TODO.md`) and what it took of the CPU. A run is its rates in the one
environment it is started in. `pace_sweep.c` reads the CPU through the port the
same way, and the frames from the count the program prints as it ends, or under
its `border` row from the `--frame-times` lines.

A round's port is a unix socket here, or a command that speaks the framing on
its standard input and output: `--command "ssh host <dir>/fenestal-mcp
<socket>"` reaches a window nothing here can connect to, and `--ssh host
--remote-dir <dir>` is that plus the start -- the program begun there with its
output into a file (`cd <dir>; nohup ./fenestal-testbed ... &`, a `;` and not a
`&&`, which would background the whole list and hold the ssh session open for as
long as the window lives), its pid echoed back, its socket named rather than
left to the bridge's "newest" -- a program that died leaves its own behind --
and the log fetched at the end, and while a forced fault's line is waited for,
so a check reads the same lines it would have read here.

How it stays out of the way: one thread of its own, which touches nothing
either of the window's threads own. Input goes into a mailbox that
`app_drain_requests()` empties on the pump's turn, after an
`app_wakeup()`, through the entries a backend would call: a motion is
`app_pointer_motion()` and `deco_drag()` after the backend's `pointer_warp`,
a captured pointer's `relative` is `app_pointer_relative()` and the
reticle's move. The capture is a post (`app_post()`) that sets `App::snap_owed`,
the readback a move already takes, on every renderer, and the frame comes
back through `app_snapshot_set()`, which keeps it as a cover only when a
veil is up; the events are copied as the program polls them, into a ring of
256 that drops its oldest, which is what a client that reads late wants.
A frame's pixels start at the window's own corner plus the transparent grab
ring a backend with no resize border of its own asks for (`grab_margin_px` in
`state`, and in the capture's note), so a window point is `margin + point *
scale120 / 120`. A move under way is waited out up to 8 s; an HDR swapchain or
one whose images cannot be copied from is a capture refused with the reason. A
call waits two seconds at most for the pump or for a frame. The PNG is Sub
filtered and deflated with fixed Huffman codes and a hash chain (no zlib on
the link line): a 1080p screen of this library's is under 200 KiB where
the stored form was 8 MB.

`tools/drive/mcp_check.c` is the check: run against a program started with
`FNL_MCP=1 --text-input`, over the socket or through `fenestal-mcp` over ssh,
it drives it as an agent would and says PASS or FAIL for each of twenty-three
things and two more for each GPU it can move to, and writes the ledger a line.
It has passed on schenker's KDE Wayland, KMS, Xorg and weston, on Windows 11
with Vulkan and Direct3D 12, and on macOS with Metal and Vulkan (MoltenVK).

`text` is cut into chunks of 100 code points, each posted when the queue
has half its room free: the queue drops what it cannot hold (*The event
queue*), and a call that answered "typed" over characters that never arrived
was the first thing the port's hardware run found. A client that goes away
leaves nothing held: the port knows what it pressed and releases it, a button
where the port last put the pointer. One client is served at a time, and one
that has asked nothing for 30 s gives way to one that is waiting. A click that
is not a double-click waits out `DECO_DBLCLICK_MS` after the last, since two
calls close together are the next of a run; `count` is how a double is asked
for.

It is a remote control of the window, so it is shut unless asked for, the socket
is the user's alone (mode 0600, set before `listen()`, in a directory only the
user can change), and a socket at the path is taken over only when nothing
answers a connect on it and it is the user's own: one a program is listening
on is refused, or stepped past where the path is numbered, another user's is
never unlinked, and the exit removes the file this program made, not one that
has since taken its place. On Windows the socket is
Winsock's `AF_UNIX`, there since 1803 and so on every Windows this runs on,
which is why `ws2_32` is on a consumer's link line; the file has no mode there,
`%TEMP%`, the default directory, is the user's by its ACL, and the exit's check
is that something is at the path. Seen there (schenker, 2026-12-02, a fixed
`FNL_MCP` path): a program killed with `taskkill /F` leaves its file, and the
next one takes the path over; a second started while the first listens says
the path has a program listening on it and shuts its port, the first logging
the probe's connection as a client come and gone. One per window, on the window it was opened
for: a program that opens a window for each run (`--bench`) has a port for each,
a client reconnects between them, and a capture during a run costs the run what
a readback does.

## Invariants

The short list, for anything touching this tree. Each is a rule; the section
named has the reason.

* **A consumer links `fenestal` plus the system's own libraries, and
  nothing else**: every runtime that is not the system's is opened at run
  time (*One build per operating system*), and the shared object's link
  says so (`--no-undefined`). A library something needs is run as a
  subprocess, not added to the link line — see *Building*, *X11: xcb, not Xlib*
  and *KMS: no window server*, whose layout is read from xkeyboard-config's
  files and whose DRM and evdev are ioctls against the kernel's own headers.
* **A push-constant or instance struct changes in three places at once**: the
  shader, the C struct and the `_Static_assert` that pins it. The instance
  structs are in `src/core/app.h`; the push-constant structs are in
  `src/renderer/vulkan/vk_internal.h`.
* **A field added to `FnlDrawState` is added to `fnl_draw_state_eq()`**, or the
  frame never re-records when it changes — see *Recording*.
* **`src/core/` names no window server, no DRM or evdev, and no graphics
  API**, not one file excused; `tools/check-layering.c` checks it — see
  *Source layout*. A backend's or a renderer's state lives behind
  `App::backend_state` or `App::renderer_state`, never in `App`.
* **What the backends do alike is written once, in `src/core/`**:
  the hit test, the press, the drag, the reticle, the size gate. A backend
  translates; it does not decide — see *Two dispatch tables*.
* **The pointer's shape has one precedence**, `deco_cursor()`'s: capture, then
  a resize edge, then the caller's shape, then the arrow — see *The pointer's
  shape*.
* **Every filled overlay rectangle is a background** — see *Recording*.
* **The Wayland epoll set stays level-triggered** — see *Threading*.
* **X11 has two connections, and a reader must not cross between them**; a
  write may — see *Frame pacing and the off-screen skip*.
* **Per-image instance buffers are device-scoped, not swapchain-scoped**, and
  `images_in_flight` is seeded with the previous frame slot's fence — see
  *Per-image instance buffers*.
* **A layout figure derived from a measurement wants re-measuring whenever
  anything joins the row it is measured against** — see *Give-way rules*.
* **Grep for the *writers* of a shared field, not its readers.** A gate written
  in one backend's vocabulary reads as a permanent zero in the others;
  `FnlBackendVtbl::invites` is that made into a seam entry — see *Two dispatch
  tables*.
