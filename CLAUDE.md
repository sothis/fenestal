# CLAUDE.md

Guidance for Claude Code (claude.ai/code) when working in this repository.

**Fenestal** is a portable C11 library — a window, a device, a swapchain, a
render thread and a text overlay, wrapped around a scene that is the caller's.
Its backends are Wayland, X11, Win32, Cocoa (macOS, cross-compiled here and
driven on a Mac over ssh) and KMS -- a console with no window server, on
Linux and FreeBSD, the window being the output; its renderers are Direct3D
12, Metal and Vulkan; and a
platform is one of each, such as Vulkan on X11. The GPU is the device that
draws, hardware or a software rasteriser. A build has every backend its
system has -- on Linux and FreeBSD, Wayland, X11 and KMS, the one a program
opens chosen at `fnl_init()` or named by `FNL_BACKEND` in its
environment -- and every renderer its system has, chosen the same way or named
by `FNL_RENDERER` (DESIGN *One build per operating system*); every runtime that
is not the system's is opened at run time, never linked. It makes
`libfenestal.a` and a shared object, with `testbed/` as the application the
library is developed with.

The seam is the `on_record` callback, and `on_record_window` for what a program
draws over the finished scene; see `testbed/scene_vulkan.c`.

`demos/` holds the programs to copy (`demos/README.md`), each a folder
whose `CMakeLists.txt` configures on its own (`add_subdirectory` on this
tree, `fenestal::static` and `fenestal::fenestal`) and is also added by the
top-level build, so every tree builds each demo through a consumer's own
lines. They came from the `fenestal-demo` repository with their history
(merge `eac0ad1`); that repository is retired. `examples/*.c` are the API
reference's snippets.

`DESIGN.md` is the spec — it records the measurements, the rejected
alternatives, and the reasoning behind nearly every constant. Read the relevant
section before changing behaviour it describes. A comment's `DESIGN *Name*`
names a section there. `README.md` is only the user's introduction: build,
consume, the API reference, compatibility; detail goes in `DESIGN.md`.

`TODO.md` is what is owed rather than what is known: defects found by reading,
reports to send and checks that can be run on the machines here. A question it
lists is answered in `DESIGN.md`, with the measurement, and then taken off the
list; hardware the lab does not have is recorded in `DESIGN.md` *Compatibility*,
*Never run on the hardware*, and is not a to-do.

## Working agreement

- **Do not configure, build, run, or capture unless asked in that turn.** That
  includes `cmake --build`, `./build.sh`, launching a program, screenshots,
  and the sanitizer / `-fanalyzer` trees. Edit and reason; the user drives
  verification.
- Commit directly to the checked-out branch when asked. Push by hand and
  only when asked: one remote, `origin`, fetched from the NAS
  (`CLAUDE.local.md` says where) and pushed to two URLs, the NAS first and
  then the public `sothis/fenestal`, so a bare `git push` sends `main` to
  both (`remote.origin.push` names `main` alone). GitHub gets `main` and
  nothing else but a release's `v*` tag -- never `history`, `--all` or
  `--mirror`; the local `pre-push` hook refuses any ref but `main` there, a tag
  too, which is the user's word to push (`--no-verify`). GitHub's CI
  (`.github/workflows/ci.yml`) builds each target's release tree on a
  push to `main` and on a pull request -- every Linux-buildable tree on
  the Ubuntu runner, by the cross compiles `./build.sh` runs here, and
  macOS on a Mac runner, against its Xcode's SDK, since Apple's SDK
  reaches no other machine; each target is a job of its
  own, fed by two that build no target, the fetched toolchains and the
  baked font. A push to a branch builds no checker tree and opens no
  window; the scheduled or hand-asked run, and a `v*` tag, build the
  checker and clang trees and run none of them. A tag publishes the
  release only once those have passed.
  This tree's own work takes no PR flow — do not propose one;
  pull requests are how others send changes (`CONTRIBUTING.md`).

## Build

```sh
./build.sh                        # every tree, release, and the v2 clang
./build.sh all                    # those and every checker tree
./build.sh linux                  # a group: each of its trees, release --
                                  # Wayland, X11 and KMS, drawn with Vulkan
./build.sh linux-x86_64-v2        # one tree: x86-64 at the baseline
./build.sh linux-x86_64-v3        # x86-64-v3 (AVX2), release alone
./build.sh linux-x86_64-v4        # x86-64-v4 (AVX-512), release alone
./build.sh linux-arm64            # the Linux tree for the Raspberry Pi 4,
                                  # cross-compiled; release, asan, tsan
                                  # and gc
./build.sh win64                  # each Windows tree: Win32 on the UCRT,
                                  # drawn with Direct3D 12 and Vulkan
./build.sh win64-gcc-ucrt         # by mingw-w64's gcc
./build.sh win64-clang-ucrt       # by llvm-mingw's clang
./build.sh win64-msvc             # cl.exe on Windows, or clang-cl cross
                                  # here against the CRT and the SDK
./build.sh macos                  # macos-universal: Cocoa, drawn with
                                  # Metal, Vulkan on MoltenVK; both
                                  # processors' slices, joined by lipo;
                                  # release and gc
./build.sh macos-x86_64           # one slice alone (macos-arm64 the other)
./build.sh freebsd                # freebsd-x86_64: Wayland, X11 and KMS --
                                  # natively, or cross here on a sysroot
./build.sh linux asan             # each tree of the group that takes it
./build.sh linux-x86_64-v2 asan   # that tree, that checker
./build.sh linux-x86_64-v2 clang  # that tree, built by clang
./build.sh dist                   # the two source zips alone, from the
                                  # working tree as it stands
./build.sh bake                   # the baked font alone, which every
                                  # cross tree takes
```

Every tree lands under **`build/<group>/<tree>/<variant>`**, the group being
the tree's name up to its first dash (`build/linux/linux-x86_64-v2/release`).
The groups are `linux`, `win64`, `macos` and `freebsd`, and a group named
builds each of its trees this host can, saying which it skipped and why. The
trees are `linux-x86_64-v2`, `linux-x86_64-v3`, `linux-x86_64-v4`,
`linux-arm64`, `win64-gcc-ucrt`, `win64-clang-ucrt`, `win64-msvc`,
`macos-x86_64`, `macos-arm64`, `macos-universal` and `freebsd-x86_64`; the
old names `win64-gcc` and `win64-clang` are refused with the new ones, and
`linux-x86_64` alone with the three levels. Variants are `release`, `clang`,
`asan`, `tsan`, `analyzer` and `gc`, each tree taking the ones it can
(below). Each tree holds `libfenestal.a` (or
`libfenestal-static.lib` under MSVC), the shared object and two programs --
`fenestal-testbed` and `fenestal-dev`, the development instruments, whose
modes are `pace`, `lifecycle` and `open` -- and each demo's two, `<name>` and
`<name>-dyn`, as `.dll` and `.exe` in the Windows trees.

- **x86-64 Linux is three trees, one for each level of the instruction
  set.** `linux-x86_64-v2` is the baseline and takes every variant; it is
  the tree the harness drives, and the one a command here names.
  `linux-x86_64-v3` (AVX2) and `linux-x86_64-v4` (AVX-512) are the same
  source compiled for newer
  processors (`FNL_ARCH`), release alone: their checkers would be the
  baseline's. Their host tools take no `-march`, so either builds on a
  machine that cannot run it, and their font is the baseline's bake where
  one is there (it is the same bytes). Each of the three marks what it links
  with its level (`FNL_ARCH_LINK`), so on an older processor -- this desktop,
  for v3 and v4 -- glibc's loader refuses it. Each has its archive and its
  packages, named by level (`fenestal-testbed-x86_64-v3.AppImage`).

- **`linux-arm64` is the Linux tree for 64-bit ARM** (the Pi 4), built
  here by Ubuntu's `aarch64-linux-gnu-gcc` with its own glibc
  (`cmake/linux-aarch64.cmake`); the runtimes' headers are the host's,
  and nothing links the loader. It takes
  release, asan, tsan and gc, and a checker round there runs on the Pi's
  own sanitizer runtimes, never Ubuntu's cross ones (`bare_send()` in
  `bare.c` says why); the sweep builds it where that compiler is
  installed and says it skipped it where not. The cross compiler's own
  sanitizer runtimes are packages of their own (`libasan`, `libubsan`,
  `libtsan` for aarch64): a host with the compiler alone skips the ARM
  `asan` and `tsan` trees with one line and `all` still builds its release
  and `gc`, and a tree asked for by name says so and exits. It takes the
  shared bake as the other cross trees do. It builds
  `verifykeymap` and the fuzz harnesses for ARM and runs none:
  `tools/probe/bare_checks.c` runs them on the Pi, from the commands the
  tree writes to `generated/checks.txt`. DESIGN *Cross-compiling for ARM
  Linux*.

- **A Linux or FreeBSD tree has Wayland, X11 and KMS.** A program opens
  the first its session has -- Wayland where `WAYLAND_DISPLAY` is set, X11
  where `DISPLAY` is, KMS where neither is -- stepping past one whose
  `open()` says `FNL_ERR_NO_DISPLAY`, and logs `backend: <Name>`;
  `FNL_BACKEND=x11` in its environment opens that one or fails. The
  harness names one for every round, and so should a command run by hand
  here, since this desktop has both variables. The old per-backend
  target names are refused with the new one. `-DFNL_BACKEND=x11` after
  the target builds one backend alone (`linux` and `freebsd` are the
  defaults), and `-DFNL_RENDERER=vulkan` one renderer alone (`all` is the
  default).
- **Every tree has every renderer its system has**: Direct3D 12 and Vulkan
  on Windows, Vulkan on Linux and FreeBSD, Metal and Vulkan (on
  MoltenVK) on macOS. A program passes the renderers it has a
  scene for (`FnlInitDesc::renderers`; `FNL_RENDERERS_ANY` for none), and
  `fnl_init()` tries them in the build's order on the open window, stepping past
  one that fails, and logs `renderer: <Name>`; `FNL_RENDERER=vulkan` in its
  environment draws with that one or fails. The harness names one for
  every round, as it names the backend. The old per-renderer target names
  are refused with the new one. `FNL_GPU` in a program's environment is
  the *device*.
- A bare `./build.sh` sweeps every tree this host can build, **release
  trees and the `clang` trees alone** (eleven builds here, macOS's two
  slices as two): on Linux `linux-x86_64-v2` (and its `clang` tree),
  `linux-x86_64-v3`, `linux-x86_64-v4`, `linux-arm64` (where its compiler
  is), `win64-gcc-ucrt` (where a UCRT gcc is), `win64-clang-ucrt` (where
  llvm-mingw is), `win64-msvc` (where clang-cl and the MSVC SDK are),
  `macos-universal` and `freebsd-x86_64` (against the sysroot); on FreeBSD
  `freebsd-x86_64`; on Windows the three Windows trees; on a Mac the macOS
  tree, where a bake has been placed for it to take (CI hands one over; a
  bare Mac checkout builds none and says so). **`./build.sh all` adds every
  checker tree** (twenty-five builds here), `release` first within each
  tree, the checker trees taking its baked font; a cross tree takes — or
  makes once — the shared bake under `build/bake`, so no tree waits on
  another's build — and a tree whose compiler or runtime is missing is
  skipped with one line. A sweep stops at the first failure, and so does a
  group.
- **A `tsan` tree is linked as a `gc` tree** (`--gc-sections`), so `all`
  builds no `gc` tree beside one: `linux-x86_64-v2`, `linux-arm64` with its
  runtimes and native `freebsd-x86_64` build `gc` only when asked by name
  (a group asked for `gc` builds it too) -- the
  uninstrumented Debug program memcheck and a `gc` round want. DESIGN
  *Building*.
- **A cross target takes a bake; no other target's build comes first.**
  `tools/mkfont` links FreeType and runs *during* the build, so a cross
  build would compile it for Windows and then fail to run it. The
  `fenestal_bake` target (via `./build.sh bake`) makes the bake alone, into
  `build/bake/generated`, from which every cross tree takes the four
  files and verifyfont's stamp; a fresh `build/linux/linux-x86_64-v2/release`
  bake is taken when that one is missing, and a cross build makes a bake when
  neither is there. A native target bakes in its `release` and
  `analyzer` trees; its `clang`, `asan`, `tsan` and `gc` trees take the
  release tree's bake when it is there and fresh (`FNL_FONT_DIR`), else
  the shared one, and bake their own when neither is.
- **mingw-w64 is two targets, one for each compiler.** `win64-gcc-ucrt` is
  mingw-w64's gcc (`find_mingw_gcc()` in `build.sh`; Arch's `mingw-w64-gcc`
  here; on Ubuntu, which has none, Debian's unpacked into `/opt` or
  `~/.local/opt` as `mingw-w64-ucrt-gcc`, as CI does by
  `.github/mingw-ucrt-gcc.sh`), which has **no sanitizer runtimes**: it takes
  `release`, `analyzer` (gcc's `-fanalyzer`, without its file-descriptor checks,
  whose POSIX model reads every Winsock socket as leaked) and `gc`.
  `win64-clang-ucrt` is llvm-mingw's clang (`find_llvm_mingw()`): it takes
  `release`, `asan` (AddressSanitizer and UBSan, whose runtimes llvm-mingw ships
  as DLLs beside the program), `analyzer` -- the Clang Static Analyzer, run over
  each file before its compile by `tools/analyze-cc.sh` as the compiler
  launcher, in a Debug tree so `FNL_ASSERT`'s invariants hold it -- and `gc`.
  Neither has `tsan` (LLVM has no ThreadSanitizer for Windows) or `clang`. Both
  `gc` trees carry UBSan in trap mode, which needs no runtime: the one runtime
  check `win32.c` runs under. `build.sh` always passes the chosen compiler's
  `FNL_MINGW_PREFIX`, so one named in the environment for the other target
  cannot leak in. **Both must target the Universal CRT** — MSYS2's UCRT64,
  Arch's `mingw-w64-gcc` or llvm-mingw's UCRT release; Ubuntu's is msvcrt's and
  is refused, as is a configure that names one. `tools/check-crt.cmake` then
  proves the built image imports the UCRT and not `msvcrt.dll`. llvm-mingw links
  with lld, whose MinGW driver has no relocatable link, so the archive's one
  object needs binutils' PE `ld` and `objcopy` beside it (`FNL_MINGW_LD`,
  `FNL_MINGW_OBJCOPY`, found by `build.sh`), and that tree has no LTO: binutils'
  ld cannot run it.
- **`win64-msvc` is the same system built by MSVC's own toolchain** -- by
  cl.exe natively on Windows with Ninja and the Visual Studio environment
  set, and from Linux by **clang-cl**, `lld-link`, `llvm-lib`, `llvm-rc`
  and `llvm-mt`, against the CRT and the Windows SDK that
  `tools/msvc_sdk.c --fetch` splats once through xwin
  (`~/.local/state/fenestal/msvc-sdk/`, pinned by SHA-256). It takes
  `release` and `gc`. MSVC has no assembler for the `.incbin` stubs
  (C arrays instead), no relocatable link and no objcopy, so
  `fenestal::static` keeps its internal symbols global there; the DLL still
  exports the API alone through the same `.def`. Its static archive is
  `libfenestal-static.lib`, its import library `fenestal.lib`. The debug CRT
  is not redistributable and is not in the splat, so **every configuration
  of the cross tree links the release runtime** (`CMAKE_MSVC_RUNTIME_LIBRARY`),
  static but for the UCRT, as in a native tree (`FNL_MSVC_RUNTIME`; the
  objects are `/Zl`, so the archive takes the consumer's runtime), and that
  tree `#embed`s its font and licence stubs rather than run a PE `bin2c`
  (`FNL_EMBED_C`). The SDK's headers and libraries reach clang-cl by
  `INCLUDE`/`LIB` and, for the build itself, through `fenestal_usage`.
  DESIGN *Building Windows with MSVC*, *Cross-compiling the MSVC tree*. CI
  builds the cross one on Linux, as here; no cl.exe is exercised there.
- Counts: `linux-x86_64-v2` six variants, `linux-x86_64-v3` and
  `linux-x86_64-v4` one each, `linux-arm64` four where its compiler is,
  `win64-gcc-ucrt` three, `win64-clang-ucrt` four, `win64-msvc` two,
  `freebsd-x86_64` four natively and two cross, and the macOS trees two,
  `macos-universal` building both slices. `./build.sh all` builds the ones
  its host has, but for `gc` beside `tsan`.
- **The macOS tree is cross-compiled here**, by clang-21 and `ld64.lld`
  (`lld-21`) against Apple's SDK, which `tools/macos_sdk.c --fetch` copies once
  from the Mac (schenker's stick, `ssh schenker-mac`) into
  `~/.local/state/fenestal/macos-sdk/`; it takes the shared bake as the
  Windows tree does and takes `release` and `gc`, the Debug tree there
  (`-dead_strip` where a GNU linker takes `--gc-sections`). `src/backend/cocoa/`
  and `src/renderer/metal/` are **Objective-C under ARC**; the archive's one
  object is made from the library's bitcode (`llvm-link`, `opt`'s internalize),
  since `ld64.lld` has no `-r`. MoltenVK goes beside the programs
  (`tools/moltenvk.c`), where the library opens it and hands it to the
  examples' Vulkan scenes. DESIGN *Cross-compiling for macOS*, *macOS*.
  **`macos-universal` builds both processors' slices** -- the trees
  `macos-x86_64` and `macos-arm64`, each of which can also be named alone,
  one architecture each since the archive is one module of bitcode, the
  arm64 toolchain file the x86-64 one included with `FNL_MACOS_ARCH` set --
  and joins every library and program with `lipo` into
  `build/macos/macos-universal/<variant>` (`tools/macos_universal.c`). That
  joined tree is the one the harness drives on the one Intel Mac here, whose
  x86-64 slice it runs. Its release tree also holds each program as
  `<program>.app` (`tools/macpack.c`, after the join, here and on CI's Mac
  alike), MoltenVK in a bundle with a Vulkan scene; signed ad hoc by `codesign`
  on a Mac and here by `rcodesign` (apple-codesign, pinned under the state
  directory). `.github/stage.sh` takes them into the archive as they are. DESIGN
  *macOS app bundles*.
- **FreeBSD is native on that system and cross-compiled from this one**,
  with the base system's clang either way -- natively, and here by
  clang-21 told the target by its triple plus `ld.lld`
  (`cmake/freebsd-x86_64.cmake`) against a sysroot
  `tools/freebsd_sysroot.c --fetch` unpacks once from the 15.1 release's
  `base.txz` and its own package repository, both pinned by SHA-256
  (`~/.local/state/fenestal/freebsd-sysroot/`). It has Wayland, X11 and
  KMS and Vulkan. libdrm's headers are made to the `drm/`
  spelling the sources use; its evdev is the input
  (`src/backend/evdev_input.h`); its event loop is `poll()` and a pipe
  (`src/backend/loop_bsd.c`), not epoll and eventfd. There is no netlink
  uevent socket and no inotify, so KMS hears of its outputs and of
  `/dev/input` from devd's socket (`devd_read()`), rescanning on a
  deadline where devd does not answer, and the NVIDIA/nouveau move is
  Linux's alone. **Native it takes `release`, `asan`, `tsan` and `gc`; cross,
  `release` and `gc`**, the sysroot having no sanitizer runtime. CI builds
  the cross tree on Linux, as here, and the harness drives that tree on
  fpbox as a bare machine -- `x11-vulkan-bare`, `kms-vulkan-bare` and
  `wayland-vulkan-bare`, on sway there, FreeBSD having no weston (`bare.c`,
  DESIGN *Driven from inside*). Only `release` has been run there: the
  sanitizers want a native tree, and DESIGN *Compatibility* records them
  as never run. DESIGN *Cross-compiling for FreeBSD*.
- **`clang` is the release build compiled by clang** (`clang-21`, or
  `FNL_CLANG`), optimised, with `-Wthread-safety` and `-Werror`
  (`FNL_WERROR`). It is what makes warning-clean under clang a check.
- **Optimised builds are hardened** (`FNL_HARDEN`, on by default):
  `-fhardened` where gcc has it, and otherwise each part the compiler takes
  that links without a new library. `analyzer` turns it off. The Debug
  checker trees do not get it.
- **`-DFNL_DEV_TOOLS=OFF` after the target leaves out the MCP port and the
  development variables**, for a program handed to its users (DESIGN
  *Building*): `mcp_none.c` in `mcp.c`'s place, and `dev_env()` NULL.
  `build.sh` says ON for every tree otherwise, the harness driving through
  the port. A function of `mcp.c`'s that another file calls is in
  `mcp_none.c` too, and a variable that only a developer needs is read with
  `dev_env()`, never `getenv()`. CI's weekly run builds one tree so.
- `CMAKE_BUILD_TYPE` **defaults to Release** (cache-`FORCE`d only when nothing
  was chosen, so the checker trees' `Debug` still wins) and the compiler is
  **pinned to gcc** before `project()` -- to clang on a FreeBSD host, whose
  base system has no gcc. Both are deliberate; `CC=clang` wins,
  and the `clang` variant passes it.
  `analyzer` chooses no build type where gcc runs it, so that one is the
  checker tree that is optimised; `win64-clang-ucrt`'s is Debug (above).
- **A build that succeeds packs `build/fenestal.zip`** (`tools/mkdist.c`,
  run by `build.sh` and not by CMake, where the host has zlib's headers;
  a host without them packs nothing and says so), comments stripped, and
  `build/fenestal-commented.zip`, the same files with them; a pack that
  fails fails the build. Those take the git index's files, read from
  disk; `./build.sh dist` packs both alone, with no build, from the
  working tree as it stands -- untracked files in, deleted ones out,
  modes from disk (`mkdist --worktree`).
  Its manifest is an allowlist (`NEEDED` there): `docs/`, `tools/` and
  the top-level `*.md` go in whole, and
  any other new top-level file is out until it gets a row.
- **A Linux release tree, x86-64 at each level or `linux-arm64`, also
  holds the Linux packages**: the testbed and each demo as
  `<program>-<arch>.AppImage`, `<program>-<arch>.sqfs.AppBundle` (pelf's)
  and `<program>-<arch>.flatpak` beside the program (`x86_64-v2`,
  `x86_64-v3`, `x86_64-v4` -- `linuxpack --level` -- and `aarch64`), never a
  `-dyn` twin or `fenestal-dev`. `build.sh` makes them after the build
  (`linux_packages()`) with `tools/linuxpack.c`, nothing of the program's
  processor run, so the ARM tree's are made here too: one squashfs image
  (`mksquashfs`) after AppImage's type2-runtime and after pelf's runtime -- cut
  out of a pinned `pelf` binary, its `.pbundle_runtime_info` section added by
  the tool, the hash `b3sum`'s -- and the Flatpak by `flatpak build-finish`,
  `build-export` and `build-bundle` over a build directory written in
  `build-init`'s place, on `org.freedesktop.Platform//25.08`. Runtimes are
  pinned by SHA-256 under `~/.local/state/fenestal/` (`appimage/`,
  `pelf/`), each chosen by the program's ELF header. A host without a
  format's programs packs none of it and says so; a runtime that fails to
  arrive fails the build. `.github/stage.sh` puts them in the Linux
  archives' `bin/`. DESIGN *Linux packages*.
- **A `freebsd-x86_64` release tree holds pelf AppBundles alone**,
  `<program>-amd64.sqfs.AppBundle` (`freebsd_packages()`, the same tool,
  which tells the program by its `EI_OSABI`). pelf publishes no FreeBSD
  runtime, so `linuxpack` builds its noEmbed edition once from pelf 196's
  source -- Go's module proxy, checked by its module sum -- with a pinned
  Go for the host, five changes in six edits (`PELF_FIXES`: a pool under
  `/tmp` of the run's own, an extended attribute ZFS refuses, `nodev`,
  `fusermount3`, a missing tool's message, and the import they want; each
  must find its text exactly
  once), and pins the result by SHA-256, the build being reproducible; the
  Go work directory is removed after.
  That runtime runs the machine's `squashfuse` and `unsquashfs` (FreeBSD's
  `fusefs-squashfuse` and `squashfs-tools`), mounting where `fusefs` is
  loaded and `vfs.usermount=1`, extracting where not. DESIGN *FreeBSD
  AppBundles*.
- **A build that succeeds is followed by `tools/check-layering.c`**, once
  for a sweep, and a violation fails `build.sh` with the trees built. So are
  `tools/check-tables.c` -- every `FnlKey` in the key tables and
  `KEY_NAMES`, every event, button and cursor named or mapped, and every
  `FnlDrawState` field compared in `fnl_draw_state_eq()` -- `check-abidump.c`,
  `check-version-map.c` and `mkapidoc.c` (*Invariants*, below). Each is a host
  tree's tool, built where it runs; a host that built none says so and
  goes unchecked.
- `./run_all.sh` starts the release testbed twice at once with the same
  arguments -- the Linux tree on Wayland and X11 -- and builds nothing.
- Clean means `rm -rf build`. `build/` is one gitignore entry for every tree,
  and `build.sh` has no clean mode. It also takes `build/drive/` (the
  harness's logs and pictures) and `build/run/` (`run_all.sh`'s logs).

### Running and driving

- **The X11 backend can be run and driven here** (`FNL_BACKEND=x11` on
  the `linux-x86_64-v2` tree). It is a real X11 window on
  XWayland, so `xwininfo -root -tree` finds it and `import -window <id>`
  captures it. `tools/drive/stress.c` is the round, and it drives every
  environment rather than one: the trees this desktop builds, and every way of
  running them (`CATALOG` in `env.c`), each below; every one names its
  renderer to the program by `FNL_RENDERER`, and every Linux one its
  backend by `FNL_BACKEND`.
  Unlike the native Wayland window this one can be captured directly,
  which makes it the cheapest way to *look* at a frame.
  The Win32 environments have a Direct3D 12 twin, the same tree told
  `FNL_RENDERER=d3d12` -- `win64-clang-ucrt`'s, or `win64-gcc-ucrt`'s where that
  one has the round's variant or `FNL_DRIVE_WIN64` names it:
  `win64-vulkan-native` and `win64-d3d12-native`. Its shaders are DXIL from
  Microsoft's `dxc` (`tools/dxc.c`, pinned, which `build.sh` names as
  `FNL_DXC`).
- **And on a Windows laptop with a GPU of its own, over ssh.**
  `win64-vulkan-native` is a Windows desktop asked by an agent
  (`tools/drive/agent.c`): the same agent, which there also sends
  the input (`SendInput`) and starts the program, because a laptop has
  no other way to be driven. One ssh connection carries the
  files and forwards the laptop's loopback home, and a scheduled task
  (`fenestal-agent`) puts the agent on the desktop. What both machines ask
  of the agent goes through `agent.c`; add a question there, not to one
  agent. The machines are `FNL_DRIVE_NATIVE`'s, named as `~/.ssh/config`
  names them, or else the lines of `~/.local/state/fenestal/native-hosts`,
  so a bare round drives the laptop. A machine's
  GPUs go after its name there (`schenker intel nvidia`) and are a round
  each, `win64-vulkan-native@schenker:intel`; a target on the command line
  is an environment and as much of `@machine:device` as narrows it. It asks
  first: a laptop a hand was on in the last two minutes
  (`FNL_DRIVE_NATIVE_BUSY`), or one that is off, locked or logged out, is a
  skipped environment. `round --status <name>` says how a machine is set up and
  `--setup <name>` does what can be done from here;
  `tools/drive/native-windows.md` is the rest. `VK_*`, `FNL_VK_*`, `FNL_GPU`,
  `FNL_FAULT`, `MESA_*` and `LP_*` in the environment reach the program there,
  so the validation layer goes in front of a round as it does on this desktop.
  `FNL_GPU=intel` (or `nvidia`) puts the program on that device, whichever
  program it is: an index does not, because the order follows the executable.
  The round checks the device it drew on is the one named, and
  `FNL_DRIVE_NATIVE_OUTPUT` pins it to a monitor as `FNL_DRIVE_OUTPUT` does
  here (`FNL_DRIVE_MAC_OUTPUT` on a Mac, `FNL_DRIVE_BARE_OUTPUT` on a bare
  machine; `pin_var()` in `env.c`). `pace_sweep.c` has a column for each
  laptop, and
  `build/<group>/<tree>/<variant>/native-run` (tools/probe/native_run.c) runs
  one program there and prints what it says.
- **And on a Mac, over ssh.** `macos-metal-native`,
  and `macos-vulkan-native` are the macOS tree, told
  each renderer, on schenker
  booted into macOS (`power boot schenker macos`), driven as the laptop
  is by an agent of their own (`tools/drive/agent.c`, `mac_agent.m`, built
  here by the cross toolchain and copied over each round). ssh is the
  whole way in: a program started from an ssh session reaches the window
  server, so the agent is the last command of one session and the program
  of another, whose stderr is the echo. Input is posted `CGEvent`s and the
  picture is `screencapture`, matched to sRGB on the Mac, by ColorSync.
  Both want grants to `/usr/libexec/sshd-keygen-wrapper` that only a hand
  on the Mac can give -- Accessibility and Screen Recording, in System
  Settings' Privacy -- and a round that finds either missing is a skipped
  environment naming which.
  The machines are `FNL_DRIVE_MAC`'s or `~/.local/state/fenestal/mac-hosts`
  lines; input within two minutes that was not the agent's
  (`FNL_DRIVE_MAC_BUSY`) is a hand and a skipped environment. `pace_sweep.c` has
  a column for each renderer there (`metal@schenker-mac`,
  `vulkan@schenker-mac`). What this desk's environment hands a Windows program
  reaches a Mac's too, with `MTL_*` and `MVK_*`.
- **And on X11 with no window manager, on a Linux machine of its own.**
  `x11-vulkan-bare` is the `linux-x86_64-v2` binary, under `FNL_BACKEND=x11`,
  copied over ssh to another
  machine's Xorg, with no window manager or desktop there, which is where
  `x11.c`'s unmanaged paths run, and no environment on this desktop
  reaches them (`tools/drive/bare.c`).
  Xorg is started there as root (`:9`, VT 7, unit `fenestal-xorg`) and left
  up; its socket is forwarded here, so `x11q.c` asks it questions
  and warps its pointer, and uinput presses and types (below). The machines are
  `FNL_DRIVE_BARE`'s or `~/.local/state/fenestal/bare-hosts` lines (`name
  user@address`), and a name the variable gives alone takes its address
  from that file; `--setup`, `--status`, `--up` and `--down` take a name.
  Kernel drivers after a machine's address there (`schenker
  user@schenker nouveau nvidia`) are a KMS round each,
  `kms-vulkan-bare@schenker:nouveau`, which moves the GPU to that driver
  first and back after. `round --driver <name> <driver>` moves it by hand, the
  servers stopped, by `fenestal-gpu-driver` (`tools/gpu_driver.c`, built in
  every Linux tree and copied over) as root with no reboot, and puts back
  NVIDIA's Vulkan and layer files, which the keys' nouveau entry puts aside at
  boot. The move from a live window is the library's own (`FNL_GPU_DRIVER`),
  KMS's alone; under Xorg or weston the boot entry chooses the driver (DESIGN
  *Another kernel driver, with the window open*). A bare round drives it as it
  drives the laptops, every variant, the checkers' runtimes shipped with the
  program; one with a console login there active in the last two minutes
  (`FNL_DRIVE_BARE_BUSY`) is a skipped environment. `pace_sweep.c` has a column
  for each (`bare@fpbox`): where lavapipe draws, the figures are the pacing's
  and the CPU's, not a GPU's. The program is handed the `KEY=VALUE`
  words of its line in `bare-hosts`, and this desk's `VK_*`, `FNL_VK_*`,
  `FNL_GPU`, `FNL_FAULT`, `MESA_*` and `LP_*` (`FORWARD_BARE` in `env.c`);
  `MESA_VK_WSI_DEBUG=noshm` is the mode to run it in (DESIGN *X11: xcb, not
  Xlib*: Mesa's MIT-SHM path leaks; Xorg there is the Intel
  driver with TearFree, which `noshm` needs). `tools/probe/bare_run.c`
  runs one program there and prints what it says, on KMS with
  `--kms` or on weston with `--weston` (`heldpresent-run`,
  `tools/probe/heldpresent_run.c`, builds that probe and runs it so), the GPU
  moved to a kernel driver first with `--driver`. Its
  outputs are laid out by the harness, the panel first and the rest to
  its right (`x_arrange()`). This desktop booted into `fenestal-console` is one
  more, `FNL_DRIVE_BARE="black user@black" FNL_DRIVE_BARE_BUSY=0` for a round
  (tools/drive/README.md), and never in `bare-hosts`.
  A machine booted from its stick (an Arch ISO for each host that touches
  nothing installed) is driven the same way: `DISTROS` in `bare.c` tells
  Arch, FreeBSD and Debian apart by `/etc/os-release` -- the package manager,
  the packages and Xorg's path. The images the bare machines boot -- the lab
  hosts' persistent sticks and the Pi's SD card; a new machine is a new host
  there -- and the tooling that powers, updates and reflashes them are the boot
  images' repository's, private and no part of this tree; its builds never run
  under this tree's `build/`. Where it and this tree's checkout are is
  `CLAUDE.local.md`'s. The Raspberry Pi 4 (`pi4`, Arch Linux ARM, in
  `bare-hosts`) is one more: `tree_for()` in `bare.c` sends a machine the tree
  its `uname -m` takes, `linux-arm64` there, and an environment with no tree for
  it is skipped with the reason. With no monitor, its HDMI-A-1 is forced on by
  the kernel's line.
- **And on the same machine with weston, or with nothing.**
  `wayland-vulkan-bare` is the same binary, as `wayland`, on that machine's
  weston, started by root as a login session of the account's on the same
  VT (unit `fenestal-weston`, socket `wayland-fenestal`, no panel, no
  lock, unaccelerated pointer, a 10 ms repaint window -- at weston's 7 the
  Ironlake GPU there misses every vblank): a compositor that offers less
  than GNOME, so the Wayland backend's fallbacks for a missing global run
  there, and the library says at open which globals it found unbound.
  The round moves between no monitors there: a compositor places the window.
  `kms-vulkan-bare` is the same binary, as `kms`, with neither server up, so
  it opens the DRM node first and has the panel; lavapipe has no display,
  so there it runs the copy path (a headless surface, read back and
  page-flipped), and its picture is the scanned-out framebuffer
  (`kms_grab`, run there by root, `tools/drive/kms_grab.c`). Only one of
  Xorg and weston runs at a time; asking for either stops the other, and the KMS
  round stops both. Their input, and the bare Xorg's, is uinput
  (`uinput_hands.c`, run there as root), devices the kernel offers like any
  others: it reaches that machine and nothing of this one. `--weston <name>`
  starts weston (sway on FreeBSD) by hand; `--setup` also puts the account in
  group `input` and, where the distribution has them, `video` and `render` -- an
  Xorg round's VT switch leaves no active seat session, and logind then takes
  the DRM nodes' ACLs away -- and loads `uinput` at boot, sends the kernel's
  messages to VT 12 (`setlogcons`; nouveau on aspire logs a fault each time the
  GPU wakes), quiets nouveau's bus subdev on a machine with an NVIDIA GPU
  (`debug=bus=fatal`, by modprobe.d: those faults are a VBIOS script's reads,
  DESIGN *Drawn across the move*), and fetches the debug info of every installed
  Vulkan driver and layer by build id (DESIGN: a
  checker then names the driver's frames, which `tsan.supp` keys on).
  The KMS window cannot be resized, so the round's size sections
  declare `resizable` and are skipped there. `pace_sweep.c` has a column for
  each, `weston@aspire` and `kms@aspire`, beside `bare@aspire`.
- **Never use XTEST here — not in the harness, not in a throwaway script.**
  XWayland runs with `-enable-ei-portal`, so each process's first
  XTEST input raises a RemoteDesktop consent dialog the user has to
  click, and until they do no X client gets pointer input. Every environment
  on this desktop is driven through the portal session instead, which holds
  a saved token: `tools/drive/env.c` (`env_tap()`, `env_scroll()`,
  `env_drag()`, `env_key()`), over `hands.c` and `portal --serve`.
  `import -window` can return a stale frame; believe the event echo over a
  capture.
- **The harness types into the desktop, so it asks first.** A portal key goes
  to whatever the compositor has focused. `env.c` checks before
  every key (`guard()` and `ours()`: the X server's focus and
  `_NET_ACTIVE_WINDOW` together on X11, the library's own `active` on
  Wayland) and sends none, with a line, if it cannot show the key is going
  to the window under test; an agent's window is asked the same way, and a bare
  machine, which has no desktop to type into, is not asked. Do not send keys
  through `hands.c` directly; that bypasses it. The rounds also overwrite the
  clipboard, and switch GNOME's keyboard layout to German with dead keys for a
  few keys and back (`gsettings_set()` and `desk_restore()` in `stress.c`),
  restored at exit as well.
- **A round holds the machine's own input** (`tools/drive/input_hold.c`):
  its keyboards, mice and touchpads, from the program's start to the
  round's end however it ends -- grabbed as root by evdev on this desktop
  (by the key `root-key` in the state directory names) and the bare
  machines, which the portal's and
  uinput's input never comes through, and by the agents' hooks and event
  tap on the Windows laptops and the Mac, which let the agent's own events
  through. Ctrl+Alt+Escape (Control+Option+Escape on a Mac) gives it back
  and stops the sweep after the round; the grab ends with the harness, and
  after 30 minutes regardless. `FNL_DRIVE_HOLD=0` holds nothing.
- **The harness waits on evidence, and only asks for the focus.** A check
  reads the key it sent in the echo (`env_mark()`, `env_since()`).
  `x11q_focus()` sends `_NET_ACTIVE_WINDOW` and nothing else: a
  `SetInputFocus` beside it makes the X server say "focused" about a window
  the compositor sends no key to, which is what the lost keys were.
- **And from inside, by MCP** (`src/core/mcp.c`): `FNL_MCP=1` (or a socket
  path; `0`, `false`, `off`, `no` are off, any other word refused) opens a
  Model Context Protocol server in the program on
  `$XDG_RUNTIME_DIR/fenestal-<pid>.sock` (`socat - UNIX-CONNECT:<path>`
  bridges a stdio client) with `state`, `process`, `events`, `key`, `text`,
  `pointer`, `touch`, `pad`, `capture`, `record`, `controls`, `window`, `log`
  and, Debug, `fault`.
  Input goes in where the backend's would -- KMS's cursor follows it -- so it is
  no check on the window server's side. One client at a time; what it left
  pressed is released when it goes. Windows too, on Winsock's `AF_UNIX`
  (`ws2_32`), where `fenestal-mcp` (built in every tree) is the socat.
  `tools/drive/mcp_check.c <env> --socket|--command` is the check, run by
  hand against a testbed started with `FNL_MCP=1 --text-input`. `round`
  (`tools/drive/round.c`) is the round in C, built in every tree the
  Windows one included: the library's side of the seam, in fifteen seconds,
  where `stress.c` is the window server's. It takes
  `--ssh host --remote-dir dir` for a window on another machine,
  `--command` for one reached through a bridge, and `--socket`/`--connect`
  (with `--log` and `--keep-alive`) for a program another program started;
  `--env` names it in the
  ledger, `--output` pins it to a monitor, `--skip` writes a skipped line and
  exits 3, `--pass NAME=VALUE` hands the program a word (a checker's
  `LD_PRELOAD`) and not the round a sanitizer, and `--status <machine>` and
  `--stage <machine> [--variant v]` are a machine's facts and the tree's program
  copied to it (`tools/drive/bare.c`). `stress` (`tools/drive/stress.c`) is that
  round over every environment, the window server's half in C and round over the
  same window's port; Linux's two desktops and the bare machines run it, the
  bare ones with `uinput-hands` (`tools/drive/uinput_hands.c`) driving them, and
  the laptops and the Mac through their agents (`tools/drive/agent.c`, one line
  protocol for `windows_agent.c` -- `fenestal-agent.exe`, built in the Windows
  trees -- and `mac_agent.m`; round's `--agent` is that
  code too). DESIGN *Driven from inside*.
- **The event echo is the library's** (`src/core/echo.c`, inside
  `fnl_poll_event()`): `FnlInitDesc::echo_events`, or `FNL_ECHO_EVENTS=1` in
  the environment for a program with no flag. The harness sets the variable
  for whatever it starts, so a program with nothing in it for the harness
  can still be driven. A new `FnlEventType` or `FnlKey` wants a line there.
- The native Wayland window **cannot** be captured: GNOME refuses the screenshot
  API to non-sandboxed callers. Driving it goes through the RemoteDesktop and
  Screenshot portals — see tools/drive/README.md *Driving a window*. That needs
  a one-time consent: `build/linux/linux-x86_64-v2/release/portal --consent`,
  and `--status` to see whether it is held. The token lives in
  `~/.local/state/fenestal/` and survives `rm -rf build`; without it every
  desktop environment of `stress.c` is skipped with the reason rather than
  opening a dialog in the middle of a timed round. Composited captures are a
  *second* portal, and one the client cannot persist — whether it asks is the
  desktop's stored permission. On this machine it is already granted and
  `--capture` costs no dialog, only time (measured: a 51 s Wayland round
  against 37 s), so turn it on when the question is what the compositor did
  with the frame. It is off by default for the machine where it would ask.
- There is no test target and no `install()`. Correctness is the checker
  variants, the in-build `verifyfont` and `verifykeymap` steps, the fuzz
  harnesses in `tools/fuzz/` (replayed over their corpus on every native
  build, and on the Pi for the ARM tree by `tools/probe/bare_checks.c`;
  the clang trees also build them against libFuzzer), and
  `tools/drive/stress.c` — one
  round over every environment,
  where a check declares what it *needs*
  (`CAP_SERVER_RECT`, `CAP_WM_PROPS`, `CAP_UNMINIMIZE` and the rest in `env.h`)
  and never tests an environment by name. Add checks there, not to a
  per-environment file. Those need a desktop, which is part of why there is no
  test target. A `tsan` round runs under `tsan.supp`, which the harness names
  for it, and every checker round (`asan`, `tsan`, `gc`) under the validation
  layer, which a check proves is loaded (`--validation off` declines; a release
  round whose environment named the layer stops, failed, where it is not).
  The library's round first checks that a Linux program opened the backend it
  was named and that the state names one and a renderer.
  `tools/drive/options_wayland.sh` is beside the round and not in it: the
  Wayland build's options under the checkers, with no portal.
  `/checkers` runs the checker builds with the known false positives accounted
  for; `/capture` takes a frame and reads pixel values off it correctly.
- **What was run where is `tools/drive/status.c`.** Every round and sweep
  appends a line to `~/.local/state/fenestal/ledger.jsonl`
  (`tools/drive/ledger.c`): commit, environment, variant, layer, GPU,
  result. `status.c` prints the latest of each with how many commits old it
  is, and `never` where an environment is owed one. Read it before quoting
  a figure as current; a new instrument records through `ledger.c`.
  `FNL_DRIVE_LEDGER` names another file, and set to nothing writes none.
- **Performance is `tools/drive/pace_sweep.c`.** It runs `fenestal-dev pace` — a
  caller that asks for its own sizes from a thread of its own, built into
  every tree — in every desktop environment the harness has a column for —
  Wayland and X11, each with every renderer it runs — at a sweep of rates and
  tabulates frames presented and CPU. One instrument across them is the
  point: a pacing figure in one environment alone reads as "this client is
  fast". Takes a target, `--variant` and `--rates`; a cell is a dozen seconds by
  default, so a sweep of every column is tens of minutes. A
  laptop the harness knows is a column more, started and sampled by the agent
  there. Its last row, `border`, is the one the harness drives: a corner of
  `fenestal-testbed`'s window held and carried in and out, since the harness
  finds a window by its echo and `fenestal-dev` drains no events. The latest
  full set, with the stress round's, is `docs/benchmarks.md`.
- **A frame with an application in it is `tools/drive/bench_sweep.c`**: the
  testbed's benchmark mode (`--bench`, DESIGN *Benchmarking*) run in an
  environment as a round starts a program, its `fenestal-bench/1` records
  brought home on stderr, checked by `tools/drive/benchcheck.c` against
  `tools/bench/schema.json`, kept in the state directory's `bench/` and
  written to the ledger; `tools/drive/bench_report.c` makes the tables,
  `--compare`s two and with `--html` draws them, and `--fit` reads a
  `--sizes` sweep into a frame's fixed cost and its cost a megapixel.
  Every environment: this
  desk's, the bare machines', the laptops' and the Mac's;
  `--hands` moves the pointer through each measure, for the latency rows,
  everywhere but this desk. Arguments after `--` go to the program
  (`--bench-<key>=<value>`).

## House style

`.clang-format` encodes what follows, but the tree predates it and was not
formatted with it — treat it as a reference and a check on new code, not as
something to run over the tree. `.claude/hooks/style-check.sh` checks the
mechanical part on uncommitted lines only: C, shader and CMake sources, the
shell scripts, and the scripts under `tools/`. There is no Python in the
tree. `clang-format` and `clang-tidy` are installed (21.1.8); each has been run,
check-only, and neither run is clean: `clang-format` would change some 9,900
lines, 3,650 of them beyond whitespace, mostly deliberate alignment, and
`clang-tidy` printed 66 findings over the three trees, each read at its site and
none a defect. Each file's header says what its run said, and for `clang-tidy`
that list is the baseline: a finding not on it is new.

- **Tabs indent C, Objective-C, GLSL and the linker script**, a tab four
  columns wide (`.editorconfig`), one tab a level; continuation lines take
  tabs for every four columns and spaces for the rest, so a line looks as it
  did at any width of four. CMake, shell, PowerShell and YAML indent
  with four spaces and carry no tab, as bovnar's do.
  Wrap at 80 columns, a tab counted as four, in prose as well as in code.
- Allman braces for function *definitions*; K&R everywhere inside. Single
  statement bodies commonly go unbraced.
- `/* ... */` comments only — no `//` in C sources. **Comments explain why, not
  what**: a non-obvious decision carries the constraint that forced it and the
  alternative that was rejected, in as few lines as that takes. Do not narrate
  history — no "this used to", no "change N", no bug post-mortems. If a fact is
  load-bearing for a future edit, state it as a rule.
- `snake_case` functions and variables, `UPPER_SNAKE` macros and file-scope
  const tables, `PascalCase` typedef'd structs and enums. Functions are prefixed
  by subsystem: `deco_`, `surface_`, `text_`, `overlay_`, `vk_`,
  `create_`/`destroy_`.
- **`#include "core/app.h"` first in every `.c`**, ahead of any libc header — it
  pins `_POSIX_C_SOURCE 200809L`. Per-TU includes follow.
- Two-tier error handling: a recorded `FnlResult` for the unrecoverable (no
  window, no GPU, no memory), and `bool`/NULL plus one line through the log sink
  for anything degradable. Nothing calls `exit()`.
- Range-check untrusted input as division on a known-good size
  (`count <= (size - off) / stride`), never a multiplication that can wrap.
- British spelling in prose (`--licence`, with `--license` accepted).
- **Every source file opens with its licence**, as `LICENSE` sets out:
  `SPDX-License-Identifier: MIT` and `Copyright (c) 2026 Janos Sonntag`
  inside the opening comment (a comment of its own above a `#version` or a
  first line of text), after a shebang, and in `demos/` and `examples/`
  `CC0-1.0` with `Written in 2026 by Janos Sonntag and dedicated to the
  public domain.` in its place. Documentation (`docs/`, the Markdown) is CC
  BY 4.0 by directory and carries no tag. A file holding material this
  project did not write adds an `SPDX-FileComment` naming whose it is
  (`keysym_table.h`, from `mkkeysyms.c`), and the material gets a section
  in `THIRD_PARTY_NOTICES.md`. `mkdist` puts the licence lines back
  into every file it strips.
- The tree is **warning-clean** under the shared set in `CMakeLists.txt`
  (`-Wall -Wextra -Wshadow -Wstrict-prototypes -Wdouble-promotion -Wformat=2`
  and more), generated protocol stubs included, **under gcc and under clang
  alike** -- every tree gcc builds and the `clang` trees build with
  `-Werror` (`build.sh`). Keep it that way.
- A recovery or fallback path is forced by a named fault site,
  `FNL_FAULT("name")`, listed in `src/core/fault.c` and switched on by
  `FNL_FAULT` in a Debug tree's environment (DESIGN *Forcing the paths that
  never run*). Under `NDEBUG` it is the constant false. A new fallback wants
  a site and a row there, not a hand edit.
- `FNL_ASSERT` is for an invariant no input can break. In a Debug tree a
  failure logs one line and calls `abort()`, the one exception to "nothing
  calls `exit()`"; under `NDEBUG` it is nothing. What a caller or a peer can
  get wrong goes through the two error tiers in every build instead.
- Lock discipline is checked by clang's `-Wthread-safety`: `FnlMutex` is a
  capability, so a lock not released on some path fails the `clang` trees,
  and a function that expects a lock held says so with `FNL_REQUIRES`
  (`core/compiler.h`; no-ops under gcc). Never lock and unlock under two
  separate tests of one flag. Fields are not annotated: clang 21 does not
  bind a struct member's `guarded_by` to its instance in C.

## Invariants

- **A consumer links `fenestal` plus the system's own libraries, and nothing
  else** — `m`+`pthread` (and `CMAKE_DL_LIBS`, nothing from glibc 2.34) on
  Linux, `user32`+`gdi32`+`ws2_32`+`d3d12`+`dxgi`+`dxguid` (a static library
  of interface ids) on Windows, AppKit (`-framework Cocoa`)+QuartzCore+Metal on
  macOS. Every runtime that is not the system's -- the Vulkan loader,
  `libwayland-client`, `libxcb`, `libpipewire-0.3` -- is opened at run time
  through `src/core/dynlib.h`, its entry points reached through pointers that
  a `#define` puts in each name's place (`vk_fns.h`, `wl_dyn.h`, `xcb_dyn.h`)
  or a table in its one file (`PW_SYM` in `pipewire.c`), so a machine without
  one still loads the program and steps past what wanted it. The sound and
  the pads add nothing to the link line either: WASAPI's `ole32` and `avrt`,
  XInput, and macOS's AudioToolbox, CoreAudio and GameController are opened
  the same way, each by its own file.
  **A new call into one of them wants a row in that list**; missed, it fails the
  shared object's link (`--no-undefined`) and `fenestal-dev`'s. A caller's own
  Vulkan scene needs no loader either: it asks
  `FnlVulkanGpu::get_instance_proc_addr` for its entries, as the examples' do
  under `VK_NO_PROTOTYPES` (a caller that links one anyway has, in a cross tree,
  the import library or MoltenVK stub synthesised from the sources). KMS adds
  nothing: its DRM and evdev are ioctls and its layout is read from
  xkeyboard-config's files. The X11 entry is *core* xcb and nothing
  beside it, which is why that backend hand-encodes the extension requests it
  needs and lays out two ICCCM structures itself. The Wayland core protocol's
  interface objects are the library's own, generated from the installed
  `wayland.xml`. FreeType and glslangValidator are tools this project *runs* at
  build time and never links. When something needs a library, the escape hatch
  is a subprocess, not a new entry on the link line.
- **The API is 1.2, stable since 1.0** (`fenestal.h` *stability*, DESIGN
  *Compatibility*).
  From 1.0 only additions are made, at the source and at the binary: a
  program built against 1.x runs against every later 1.y, `fnl_init()`
  accepts a header whose minor is not above the library's, and the shared
  object's symbols are versioned by the release that added them
  (`fenestal.map`, a node per minor, no wildcard; `libfenestal.so.1`). Enum
  values are appended, descriptors grow at their end behind `size` and a
  field placed in tail padding is refused. The build compares the ABI and the
  export list against `tools/abi/fenestal-1*` and from 1.0 fails on anything
  but an addition (`tools/abi/check.cmake`); `tools/check-abidump.c`,
  `tools/abi/types.c` and `tools/check-version-map.c` make sure the baseline
  covers every field, type, constant and name. A removal or a change waits
  for 2.0 and a deprecation before it. The version lives in the header and
  in `project()`, and configure refuses a mismatch. `CHANGELOG.md` gets a
  line for anything a caller would notice.
  MSVC is supported for the Windows tree, with one relaxation: no objcopy
  means the static archive keeps its internals global (DESIGN *Building
  Windows with MSVC*).
- **The API reference is generated** (`tools/mkapidoc.c`, run by `build.sh`
  into `build/api/index.html`) from the headers, with `examples/*.c` as its
  examples. A new `FNL_API` function wants a comment directly above it, a thread
  tag, and a caller in a program the build makes -- an example, the testbed,
  a demo, `fenestal-dev`'s three modes or `tools/headercheck.c` (`CALLERS`
  in `tools/mkapidoc.c`) -- or `build.sh` fails; a snippet names what it
  shows in its first comment (`Shows: ...`).
- **`fenestal::static` exports the API and nothing else.** The archive is one
  partially linked object with every non-`FNL_API` symbol made local; the
  list is read from the headers at configure. A program linking it must be
  free to name its own `app_event`, which `fenestal-dev` does -- unless the
  compiler is MSVC, whose archive keeps them global (DESIGN *Building
  Windows with MSVC*), and whose `fenestal-dev` therefore skips that check.
  On Windows the objects are `-mcmodel=small`, or mingw's `.refptr` slots
  break the localisation (DESIGN *Building*).
- `src/core/app.h` holds all shared state, constants and core's cross-TU
  prototypes, plus `_Static_assert`s locking the instance structs against the
  shaders; the Vulkan renderer's own prototypes and the push-constant structs
  with their asserts are in `src/renderer/vulkan/vk_internal.h`. **Changing a
  push-constant or instance struct means updating the shader, the C struct and
  the assert together** — see `/shader-sync`. `FnlDrawState` is pinned the same
  way for a different reason: a field added there and forgotten in
  `fnl_draw_state_eq()` is a frame that never re-records when that field
  changes. (It is prefixed because `<windows.h>` declares `DrawState`.)
- Threading: main thread owns the window server and input, render thread owns
  everything the graphics API touches. They share only what `App::lock` guards,
  the event queue and the long strings (`ev_lock`, `text_lock`) and a few
  atomics. The Wayland epoll set must stay **level-triggered** —
  `wl_display_read_events()` does one read, not a drain.
- **The renderer can change under a live window**: a GPU of another
  renderer in the list is a swap on the render thread (`renderer_swap()`),
  which writes `App::renderer` and frees its state. Off the render thread
  read `renderer_any()`, never `RENDERER(a)`, and nothing it calls may
  reach `App::renderer_state`. A renderer's `list_gpus` must list as its
  pick does, in the same order, on a thread that is not the render thread
  and with no state of the renderer drawing.
  DESIGN *Moving to another renderer*.
- Per-image instance buffers are **device-scoped, not swapchain-scoped**, so a
  rebuild retires command buffers that still name them. `images_in_flight` is
  seeded with the previous frame slot's fence for exactly that reason — see
  DESIGN *Per-image instance buffers*.
- Every filled overlay rectangle is a **background**. Rectangles, then strokes,
  then text, each one draw for the whole frame; anything that must sit over
  something else flushes first. See DESIGN *Recording*.
- Colour: `testbed/shaders/scene.frag` linearises generated colour
  unconditionally, composites in linear, and encodes on output only when
  `pc.srgb == 0`. A sampler on an `_SRGB` image returns linear regardless of
  surface format.
- Client-side decorations are assumed, not negotiated. Known, logged limitation.
- **On Win32, on macOS, and on X11 with no window manager, a window opens no
  larger than its monitor's work area** (`win32_open()`, `cocoa_open()`, x11.c's
  `fit_opening()`):
  nothing there declines a size, so the library gives the answer a window
  manager would have. A round that wants room around its window asks for a
  smaller one through the port first (`set_size()` in `stress.c`).
- **On Win32 a size is held until its frame is shown** (`size_await()`),
  and the retired swapchain is destroyed on a thread of its own where the
  driver is slow at it (*the reaper*, `swapchain.c`) -- never beside
  `vkCreateSwapchainKHR`, which Intel's driver does not survive. A wait on
  the window's thread dispatches sent messages and takes nothing off the
  queue. DESIGN *Measured on Windows itself* has the measurements and what
  was tried and left out.
- **Input is a queue, not a callback.** `fnl_poll_event()`, drained from
  `on_overlay` — and from `on_record` first when input moves the scene, since
  that callback runs earlier in the frame; there is no `on_event`. The same
  stream carries the library's own notifications (resize, scale, window state,
  antialias, scene size, capture, output, its HDR, the output list, colour,
  GPU), which are **diffed once a frame** in `events_post_state()` rather than
  posted per site — add a new one there, not at the site that causes it.
  Positions coalesce -- motion, relative motion, a pen's reading of the same
  flags, a contact's move -- and nothing else does; no position steps past a
  press, a lift or a pen's change of flags (`queue_merge_slot()`).
  `FnlKey`/`FnlButton`/`FnlEventType`/`FnlAntialias`/`FnlCursor` values are
  pinned: append, never insert, never renumber.
- **Text is a mode, and the layout is ours on three backends of five.**
  `fnl_set_text_input()` turns on `FNL_EVENT_TEXT`, key repeats and a live
  Escape together; all three are read per key from one atomic, and the pump
  is told only for what its backend holds (`text_input_changed`: the input
  method, a composition, a held accent). Win32 delivers characters, and so
  does Cocoa, through AppKit's input method (`NSTextInputClient`). X11 and
  Wayland deliver keysyms and KMS key codes alone, and `src/backend/keymap.c`
  applies the layout for all three without libxkbcommon or libX11, dead keys
  included (`keymap_type()`, from a generated table; no Compose key).
  Wayland's keymap arrives as text, which `src/backend/keymap_xkb.c` parses;
  only that file carries keysym names. KMS's is built by `keymap_rules.c` from
  the console's names through xkeyboard-config's rules and symbols files,
  whose includes the same parser follows; `FNL_KMS_LAYOUT=de(nodeadkeys)`
  (the testbed's `--layout=`) names a layout in the console's place there
  and nowhere else -- under a window server the session's layout applies
  and core says so in one line. KMS keeps the layout group itself and
  switches it on a group key (`keymap_group_key()`). A key's XKB type is
  read by its name (`TYPES` in `keymap_xkb.c`, X11 asking the server's own):
  its level count, what Caps Lock does on it, and which modifier selects a
  group key's second level, so Alt+Shift switches and Shift alone does not.
  On Wayland the compositor's input method comes first, through
  `zwp_text_input_v3`, and the two never overlap: a key it consumes is never
  delivered as a key. `FNL_NO_INPUT_METHOD=1` leaves it unbound, and a round
  started with that types through the library's composer instead. A repeat
  goes through `app_key_repeat()`, never `app_key()`: no binding may act on
  one.
- **X11 hears about a keymap change only through XKB's own events.** Having
  called `XkbUseExtension`, the client is no longer sent core `MappingNotify`;
  `xkb_ask()` selects `NewKeyboardNotify` and `MapNotify` instead, and
  `MapNotify` is selected by `affectMap`/`map`, not by `selectAll`. Lose
  either and the layout read at startup is the layout for the window's life.
  The events only set `keymap_stale`; the end of the turn reloads.
- **Strings too long for an event are fetched, not carried.** The composition
  and the clipboard arrive as `FNL_EVENT_COMPOSE` / `FNL_EVENT_CLIPBOARD` with a
  length, and `fnl_compose_text()` / `fnl_clipboard_text()` copy them out under
  `App::text_lock`. A clipboard request is *always* answered with an event,
  empty when there is no text — a backend path that returns without calling
  `app_clipboard_deliver()` is a paste that hangs. The owner is another program,
  so the Wayland and X11 backends keep a deadline (`ClipIn::deadline` in
  `src/backend/clip_linux.h`, renewed per piece) and report a transfer cut short
  as *no text*, never as the part that arrived. Nothing on the pump thread may
  block on another program's descriptor: Wayland's `clip_write()` is
  non-blocking with a bounded wait.
- **Layout rules are pinned by `tools/verifykeymap.c`**, run in every native
  Linux and FreeBSD build. A change to `keymap.c` or to what
  `tools/mkkeysyms.c` emits wants a case there; a keysym *name* missing from
  the table reads as an empty level where the keymap is text (Wayland, KMS).
- **`-fanalyzer` loses a heap pointer stored through a `void *` callback
  argument, and one stored inside a loop.** Both read as leaks at the store.
  The Wayland listeners therefore keep their strings in fixed buffers, and the
  paste reads one chunk per pump turn. Restructure; do not suppress.
- **A key is a row in four places**: `FnlKey` in `fenestal.h`,
  `src/backend/evdev_keys.h` (Wayland, X11 and KMS share it; X11's is the same
  code plus 8, where the server names no key), `SC_PLAIN` / `SC_EXTENDED` in
  `win32.c` and `MAC_KEYS` in `cocoa.m` -- and a name in `KEY_NAMES` in
  `src/core/echo.c`, or the harness sees "unknown". The held set
  is sized by `KEY_HELD_WORDS`, and an assert says when it is outgrown.
- **The pointer's shape has one owner per zone.** `deco_cursor()` is the
  precedence for every backend: capture, then a resize edge, then the caller's
  shape where `deco_cursor_is_callers()` says `fnl_set_cursor()` applies. Each
  backend only maps the answer through its own table (on Win32 Windows draws
  the edge arrows itself, so `cursor_apply()` reads the shape alone). A new
  `FnlCursor` is a row in each backend's table, and X11's core cursor font is
  what limits the list.
- **What the backends do alike is written once, in core.** The hit test
  (`deco_hit()`), the left-press dispatch (`deco_press()`, `deco_drag()`),
  hover, pointer input (`app_pointer_motion/button/scroll()`), the
  size/scale/focus/output publish (`app_publish_*`, with the configure serial
  under the same lock), a close request (`app_close_requested()`), which keys
  repeat (`app_key_repeats()`), the size request's floor, the captured
  pointer's reticle (`app_reticle_*`) and the entries a backend has nothing
  to do for (`backend_noop*`) live in `src/core/decor.c` and `app.c`. A
  backend that grows its own copy of one has started the drift those replaced.
- **The titlebar's controls are the library's** (`src/core/controls.c`): two
  checkboxes -- one where the window is the output, which leaves out Fs
  Upsample -- the frame-rate spin box and the antialiasing, output, GPU and size
  drop-downs, acting through the same public knobs a caller would use, so the
  event that reports a change comes from the frame's diff either way. The size
  list is *derived* from the output and the floor, never a shipped table. While
  a list is open, and the library's bar it drops from is shown, `ctl_modal()`
  makes every press the controls', which is what lets the dismissing click
  start nothing.
- **The titlebar is replaceable, and the split is picture/behaviour.**
  `fnl_titlebar_custom()` hands the drawing to the caller; the library keeps the
  hit test, the drag, the double-click and the resize edges, driven off
  `fnl_titlebar_claim()` rectangles that are **rebuilt every frame** from
  `on_overlay`. Claims registered once go stale the first time the window
  resizes. `deco_client()` asks whether there is a bar at all, `deco_bar_h()`
  how tall, and `App::deco_custom` whether *we* paint it — reaching for
  `DECO_TITLEBAR_H` at a geometry site is right for the library's bar and
  silently wrong for every caller's.
- Layout figures derived from a measurement want **re-measuring whenever
  anything joins the row they are measured against**.
- **Grep for the *writers* of a shared field, not its readers.** A gate written
  in one backend's vocabulary reads as a permanent zero in the others, and
  nothing fails, warns or degrades. `FnlBackendVtbl::invites` and
  `window_on_screen` are that lesson made into seam entries.
- `tools/` targets carry `-fno-sanitize=all` because they run *during* the
  build. Do not remove it. The exceptions are `verifykeymap` and the fuzz
  harnesses (`SANITIZED` in their `fnl_host_tool()` lines): what they look
  for -- an over-read in damaged input -- is only found when a checker is
  watching. Running during the build is also why a cross build cannot
  bake its own font: it takes the shared bake, which `build.sh` wires up
  as `FNL_GENERATED_DIR`. `FNL_FONT_DIR` is the same loan for the font
  alone, between trees of one native target.

## Source layout

`src/` is layered, and each directory means what it says — checked, not
asserted: no `.c` in `src/core/` names a window server, the kernel's DRM and
evdev, or a graphics API at all, and no file is excused: a backend's state and a
renderer's are each behind an opaque pointer of `App`'s -- `App::backend_state`
for the backend (`<p>_state.h`), `App::renderer_state` for the renderer
(`src/renderer/vulkan/vk_state.h`, reached as `VK(a)->field`).

```
src/core/              the lifetime, the two error tiers, the frame policy,
                       the client titlebar's layout and behaviour, the text
                       measure, and the two seams (backend.h, renderer.h) plus
                       the compiler and threading shims
src/audio/             the audio streams: the system's sound service, no
                       window's, naming no window server or graphics API;
                       mixer.c the voices mixed into a stream
src/pad/               the gamepads and joysticks, the program's: pad.c the
                       slots and the events, and a reader per system on a
                       thread of its own (evdev, XInput, GameController),
                       naming no window server or graphics API
src/backend/           what the backends with no character delivery share
                       and none owns: the layout (keymap*.c), evdev's key
                       table and input ABI (evdev_keys.h, evdev_input.h),
                       the event loop (loop.h, loop_linux.h, loop_bsd.*)
                       and a paste's (clip_linux.h)
src/backend/wayland/   \
src/backend/x11/        > one per window server; each names no graphics API
src/backend/win32/     /
src/backend/cocoa/    /  (Objective-C: AppKit has no C interface)
src/backend/kms/       no window server: the DRM node and evdev, and no
                       graphics API either
src/renderer/vulkan/   \
src/renderer/d3d12/     > one per graphics API; it names no window server,
src/renderer/metal/    /  except the bridges (surface_*.c), the one place
                          that must see both halves (Metal's are .m)
```

`tools/check-layering.c` turns that into a check rather than a claim --
`build.sh` runs it after every build that succeeds -- and it counts two
ambiguous prefixes in columns of their own rather than resolving them: `VK_`
is Vulkan's constants and Win32's virtual keys, and `WM_` is Win32's messages
and X11's ICCCM atoms.

Includes are paths from `src/`: `#include "core/app.h"`.

## Generated files — never edit

Two generated things are tracked, each made by a tool run by hand:
`src/backend/keysym_table.h`, by `tools/mkkeysyms.c` from X11's `keysymdef.h`
(`keysym_notice.txt` beside it is the notice it travels under), and the brand
kit under `docs/brand/` but `BRAND.md` -- logos, icons, pictograms, marketing
pictures -- by `tools/mkbrand.c` from `fonts/ubuntu/` (DESIGN *The programs'
icons*). Regenerate them; the builds take the icons from the kit.

Everything in `build/<group>/<tree>/<variant>/generated/` is generated and
untracked:
`*-client-protocol.h` and `*-protocol.c` from `wayland-scanner`, `<shader>.h`
SPIR-V arrays from `glslangValidator`, their translations from `spirv-cross` in
`hlsl/` and `msl/` (DESIGN *One shader source*), and `font_data.h` /
`font_metrics.h` / `font_atlas.S` / `font_atlas.bin` / `font_cells.bin` from
`tools/mkfont` (a tree that borrows its bake has `font_borrowed.S` and no blobs
of its own). The testbed's shader headers are generated beside it, in
`testbed/`, and the cross tree's `vulkan-1.def`, `libvulkan-1.a` and
`generated/fenestal.def` are written at configure. Edit the sources:
`protocols/*.xml`, `shaders/*`, `testbed/shaders/*`, `tools/mkfont.c`.
