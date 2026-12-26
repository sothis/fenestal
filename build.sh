#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Janos Sonntag
#
# The build, as one command.
#
#   ./build.sh                        every tree this host can build,
#                                     release, and the linux clang tree
#   ./build.sh all                    those and every checker tree
#   ./build.sh linux                  each Linux tree, release: Wayland,
#                                     X11 and KMS, drawn with Vulkan --
#                                     linux-x86_64-v2, -v3 and -v4 and
#                                     linux-arm64, each where it can be
#   ./build.sh linux-x86_64-v2        that tree alone: x86-64 at the
#                                     baseline every machine here runs
#   ./build.sh linux-x86_64-v3        the same for x86-64-v3 (AVX2), and
#   ./build.sh linux-x86_64-v4        x86-64-v4 (AVX-512): release alone
#   ./build.sh linux-arm64            the Linux tree for 64-bit ARM (the
#                                     Raspberry Pi), cross-compiled
#   ./build.sh win64                  each Windows tree: Win32 on the
#                                     Universal CRT, drawn with Direct3D 12
#                                     and Vulkan --
#   ./build.sh win64-gcc-ucrt         by mingw-w64's gcc,
#   ./build.sh win64-clang-ucrt       by llvm-mingw's clang, and
#   ./build.sh win64-msvc             by MSVC natively, or by clang-cl
#                                     from Linux
#   ./build.sh macos                  the macOS tree: Cocoa drawn with
#                                     Metal, and Vulkan on MoltenVK; both
#                                     processors' slices, joined into one
#                                     set of universal binaries
#                                     (macos-universal; macos-x86_64 and
#                                     macos-arm64 build one slice alone)
#   ./build.sh freebsd                FreeBSD (freebsd-x86_64), native or
#                                     cross-compiled from Linux: Wayland,
#                                     X11 and KMS, drawn with Vulkan
#   ./build.sh linux asan             each tree of that group that takes
#                                     that checker
#   ./build.sh linux-x86_64-v2 clang  that tree, built by clang
#   ./build.sh linux-x86_64-v2 asan -DFNL_VERIFY_FONT=OFF
#   ./build.sh linux-x86_64-v2 release -DFNL_BACKEND=x11 -DFNL_RENDERER=vulkan
#                                     one backend and one renderer alone,
#                                     into the same tree: a consumer's
#                                     smaller build
#   ./build.sh dist                   build/fenestal.zip and
#                                     fenestal-commented.zip alone, from
#                                     the working tree as it stands
#   ./build.sh bake                   build/bake/generated: tools/mkfont
#                                     and verifyfont alone, which a cross
#                                     tree takes instead of baking its own
#
# Anything after the target and the variant goes to the configure step, and
# goes *last*, so a flag on the command line overrides one this script chose.
# A group's flags go to each of its trees.
#
# A Linux tree has every Linux backend, and the one a program opens is
# chosen when it starts -- or named, FNL_BACKEND=x11 in its environment;
# and every tree has every renderer its system has, chosen the same way or
# named by FNL_RENDERER=vulkan (DESIGN *One build per operating system*).
#
# Every tree lands under build/<group>/<tree>/<variant> -- the group being
# the tree's name up to its first dash, build/linux/linux-x86_64-v2/release
# -- and a successful build is followed by checks of the source -- the
# layering (tools/check-layering.c), the tables (tools/check-tables.c), the
# ABI dump against the headers (tools/check-abidump.c), the version script
# (tools/check-version-map.c) and the API reference (tools/mkapidoc.c),
# each a host tree's tool -- a host that builds none goes unchecked with a
# line -- any of which fails it -- and leaves
# build/fenestal.zip and build/fenestal-commented.zip beside them
# (tools/mkdist.c, where the host has zlib's headers). A Linux release
# tree, x86-64 at each level and ARM, also gets the testbed and each demo
# as an AppImage, a pelf AppBundle and a Flatpak bundle beside its program
# (tools/linuxpack.c, each format where the host has the programs it
# wants; an x86-64 tree's are named by its level, as
# <program>-x86_64-v3.AppImage), a FreeBSD release tree the same programs
# as pelf AppBundles alone, and the macOS release tree each program as an
# app bundle (tools/macpack.c, signed ad hoc by codesign or rcodesign).
# There is no run step and no clean mode: `rm -rf build` is something to
# type deliberately.
#
# Arguments are assembled with `set -- ... "$@"` and never by concatenation:
# a -D whose value contains a space (the sanitizer flags do) would be split by
# the shell and its second half would reach cmake as a stray source path.
set -eu
cd "$(dirname "$0")"

# After the cd, so the sweep can re-enter this script however `$0` was spelt.
SELF="$PWD/${0##*/}"

# mingw-w64's gcc has no sanitizer runtimes: -fsanitize=address, =undefined
# and =thread all fail at the link with `cannot find -lasan` and the like, so
# win64-gcc-ucrt takes release, analyzer and gc. llvm-mingw ships ASan and
# UBSan (as DLLs) and no TSan, LLVM having none for Windows, so
# win64-clang-ucrt takes release, asan, analyzer and gc. Neither takes
# `clang`: win64-clang-ucrt is already clang, with -Werror, and the rule
# that variant checks -- warning-clean under clang -- is about the code.
#
# The macOS tree is clang's from the start and cross-compiled, and takes
# release and gc: LLVM's sanitizer runtimes for Darwin are not part of the
# Linux toolchain that builds it, and gcc's analyser does not target
# Darwin. gc is the Debug tree there, for FNL_ASSERT and the fault sites,
# its dead code stripped by ld64's -dead_strip where a GNU linker takes
# --gc-sections.
#
# The ARM Linux tree takes release and the two checkers that run, asan and
# tsan -- on the Pi's own sanitizer runtimes, never the cross compiler's
# (tools/drive/bare.c says why, where it stages them) -- and gc. Not
# clang, which would want an ARM sysroot of its own, nor analyzer, whose
# findings are the source's and the native tree's already.
#
# The x86-64 trees above the baseline take release alone: they are the
# baseline's code compiled for a newer instruction set, and what a checker
# or the clang tree finds is the source's, which linux-x86_64-v2's find.
#
# A function because the sweep skips these pairs and the single-tree path
# refuses them out loud, and the two must not disagree.
refused() {
    case "$1:$2" in
        win64-gcc-ucrt:asan|win64-gcc-ucrt:tsan|win64-gcc-ucrt:clang)
            return 0 ;;
        win64-clang-ucrt:tsan|win64-clang-ucrt:clang) return 0 ;;
        win64-msvc:release|win64-msvc:gc) return 1 ;;
        win64-msvc:*) return 0 ;;
        macos-*:release|macos-*:gc) return 1 ;;
        macos-*:*) return 0 ;;
        freebsd-x86_64:release|freebsd-x86_64:asan|freebsd-x86_64:tsan|\
        freebsd-x86_64:gc) return 1 ;;
        freebsd-x86_64:*) return 0 ;;
        linux-arm64:release|linux-arm64:asan|linux-arm64:tsan|\
        linux-arm64:gc) return 1 ;;
        linux-arm64:*) return 0 ;;
        linux-x86_64-v3:release|linux-x86_64-v4:release) return 1 ;;
        linux-x86_64-v3:*|linux-x86_64-v4:*) return 0 ;;
    esac
    return 1
}

# Whether a full sweep builds this target's tsan tree: the x86-64 Linux
# one, the ARM one where its runtimes are, FreeBSD's where it is the host.
builds_tsan() {
    case $1 in
        linux-x86_64-v2) return 0 ;;
        linux-arm64) have_arm64_sanitizer ;;
        freebsd-x86_64) have_freebsd ;;
        *) return 1 ;;
    esac
}

# Whether Ubuntu's aarch64 cross gcc is here, for the ARM Linux tree: g++
# as well, for the public headers' C++ check. The sweep builds that tree
# where it is and says it skipped it where it is not -- a compiler a machine
# that builds the rest may lack, as the x86-64 Linux tree's clang variant
# may lack its own.
have_arm64() {
    command -v aarch64-linux-gnu-gcc >/dev/null 2>&1 &&
        command -v aarch64-linux-gnu-g++ >/dev/null 2>&1
}

# Whether the ARM checker trees have a sanitizer runtime to link: the cross
# gcc's own libasan, libubsan and libtsan, which are separate packages on
# Debian and absent when only the compiler is installed. A checker tree
# without them never configures, so the sweep says so and builds the tree's
# release and gc alone rather than stopping at the first missing runtime.
have_arm64_sanitizer() {
    have_arm64 || return 1
    aarch64-linux-gnu-gcc -print-file-name=libasan.a |
        grep -q '^/' 2>/dev/null || return 1
    aarch64-linux-gnu-gcc -print-file-name=libubsan.a |
        grep -q '^/' 2>/dev/null || return 1
    aarch64-linux-gnu-gcc -print-file-name=libtsan.a |
        grep -q '^/' 2>/dev/null || return 1
}

# The clang the clang trees use: FNL_CLANG, else clang-21 (the version that
# matches the installed clang-tidy and clang-format), else plain clang.
find_clang() {
    for c in "${FNL_CLANG:-}" clang-21 clang; do
        [ -n "$c" ] && command -v "$c" >/dev/null 2>&1 && {
            command -v "$c"; return 0; }
    done
    return 1
}

# ---- the host --------------------------------------------------------------
# A sweep builds what this machine can: the cross trees on Linux, the native
# trees on FreeBSD, Windows and macOS. One tree asked for by name is still
# checked by its own target case, below.
host_windows() {
    case "$(uname -s)" in
        MINGW*|MSYS*|CYGWIN*|Windows_NT) return 0 ;;
    esac
    return 1
}

have_freebsd() {
    [ "$(uname -s)" = FreeBSD ]
}

# Whether this host can build the FreeBSD tree at all: on the system
# itself, or from Linux with a sysroot and the tools its toolchain file
# names. `--status` and not `--path`, which fetches: a sweep downloads
# nothing for a target it would otherwise skip.
have_freebsd_x() {
    have_freebsd && return 0
    command -v "${FNL_CLANG:-clang-21}" >/dev/null 2>&1 || return 1
    have_tool ld.lld ld.lld-21 || return 1
    find_llvm_objcopy >/dev/null 2>&1 || return 1
    fetchtool freebsd_sysroot --status >/dev/null 2>&1
}

# The sysroot the FreeBSD tree links against from a Linux host, fetched
# once by tools/freebsd_sysroot.c -- base.txz and the ports' headers and
# .pc files. --path fetches it on a machine without one, and one with no
# way to get it says so instead of building.
find_freebsd_sysroot() {
    fetchtool freebsd_sysroot --path 2>/dev/null || return 1
}

have_msvc() {
    command -v cl >/dev/null 2>&1 || command -v cl.exe >/dev/null 2>&1
}

# The MSVC CRT and the Windows SDK, splatted once by tools/msvc_sdk.c:
# what clang-cl needs of Visual Studio on a machine that has none.
find_msvc_sdk() {
    fetchtool msvc_sdk --path 2>/dev/null || return 1
}

# Whether the MSVC tree can be built at all here: by cl on Windows, and
# from Linux by clang-cl, by the name the toolchain file derives from clang's,
# with the LLVM tools it names and that SDK, there already (--status).
have_msvc_x() {
    have_msvc && return 0
    _c="${FNL_CLANG:-clang-21}"
    case $_c in
    *clang-[0-9]*) _cl="${_c%clang-*}clang-cl-${_c##*clang-}" ;;
    *clang) _cl="${_c%clang}clang-cl" ;;
    *) return 1 ;;
    esac
    command -v "$_cl" >/dev/null 2>&1 || return 1
    for _t in lld-link llvm-lib llvm-rc llvm-mt llvm-dlltool; do
        have_tool "$_t-21" "$_t" || return 1
    done
    fetchtool msvc_sdk --status >/dev/null 2>&1
}

# The mingw trees link the Universal CRT, not msvcrt.dll: a compiler built
# for it ships mingw-w64's headers configured for the UCRT, whose _mingw.h
# defines _UCRT and names the runtime's __MSVCRT_VERSION__ 0xE00. That is a
# header's to say, not a builtin macro's, so the probe includes it.
# Ubuntu's mingw is built for msvcrt and answers neither; MSYS2's UCRT64,
# Arch's mingw-w64-gcc and llvm-mingw's UCRT release do.
#
# win64-gcc-ucrt's compiler: a UCRT gcc, FNL_MINGW_PREFIX where it names
# one -- by path and prefix, as the toolchain file takes it -- else either
# usual name in any directory of PATH: every one, since llvm-mingw's clang
# answers to the same names and may come first. Last, one a machine keeps
# beside llvm-mingw, in /opt or ~/.local/opt as mingw-w64-ucrt-gcc/bin, with
# the UCRT binutils under the same prefix: where the distribution has no
# UCRT gcc -- Ubuntu 26.04 has the UCRT's headers and binutils and not its
# gcc, which Debian's gcc-mingw-w64-ucrt64 unpacked there is.
find_mingw_gcc() {
    for c in "${FNL_MINGW_PREFIX:+${FNL_MINGW_PREFIX}gcc}"; do
        [ -n "$c" ] && [ -x "$c" ] || continue
        cc_is_clang "$c" && continue
        ucrt_compiler "$c" && { printf '%s\n' "$c"; return 0; }
    done
    old_ifs=$IFS
    IFS=:
    for d in $PATH; do
        IFS=$old_ifs
        for n in x86_64-w64-mingw32ucrt-gcc x86_64-w64-mingw32-gcc; do
            c=${d:-.}/$n
            [ -x "$c" ] || continue
            cc_is_clang "$c" && continue
            ucrt_compiler "$c" && { printf '%s\n' "$c"; return 0; }
        done
    done
    IFS=$old_ifs
    for d in /opt/mingw-w64-ucrt-gcc/bin \
             "${HOME:-/nonexistent}/.local/opt/mingw-w64-ucrt-gcc/bin"
    do
        for n in x86_64-w64-mingw32ucrt-gcc x86_64-w64-mingw32-gcc; do
            c=$d/$n
            [ -x "$c" ] || continue
            ucrt_compiler "$c" && { printf '%s\n' "$c"; return 0; }
        done
    done
    return 1
}

# Whether a mingw-w64 compiler targets the Universal CRT, which is a
# header's answer: see find_mingw_gcc.
ucrt_compiler() {
    "$1" -E -dM -include _mingw.h -x c /dev/null 2>/dev/null |
        grep -qE '^#define (_UCRT|__MSVCRT_VERSION__ 0x[Ee]00)'
}

# The prefix a compiler is named by, as the toolchain file takes it:
# /path/x86_64-w64-mingw32-gcc -> /path/x86_64-w64-mingw32-.
mingw_prefix_of() {
    printf '%s\n' "${1%gcc}"
}

# The configure is told the compiler chosen here by its prefix, always: the
# toolchain file's own probe takes the first of the usual names on PATH,
# which for win64-gcc-ucrt may be llvm-mingw's clang, and llvm-mingw keeps a
# sysroot of its own that only its prefix finds.
say_mingw_prefix() {
    FNL_MINGW_PREFIX=$(mingw_prefix_of "$1")
    export FNL_MINGW_PREFIX
    # One named as an argument goes to the configure after this one and wins
    # there, so it is this target's compiler or nothing: the environment's
    # may be the other target's and is passed over, an argument is asked for.
    # By the file, not the spelling: MSYS2 and a Windows path name one alike.
    if [ -n "${NAMED_MINGW_PREFIX:-}" ] &&
       ! [ "${NAMED_MINGW_PREFIX}gcc" -ef "$1" ]; then
        echo "build.sh: -DFNL_MINGW_PREFIX=$NAMED_MINGW_PREFIX is not a UCRT" \
             "compiler $TARGET takes ($TARGET found $FNL_MINGW_PREFIX)" >&2
        exit 1
    fi
}

# Whether a Windows target's compiler is here, and for win64-clang-ucrt what
# llvm-mingw's clang wants beside it (need_mingw_binutils).
have_win64() {
    case $1 in
    win64-gcc-ucrt) find_mingw_gcc >/dev/null 2>&1 ;;
    win64-clang-ucrt)
        find_llvm_mingw >/dev/null 2>&1 &&
            find_mingw_ld >/dev/null 2>&1 &&
            find_mingw_objcopy >/dev/null 2>&1 ;;
    esac
}

# Whether the configure will have Direct3D 12 in its renderers: Windows' set
# is all of them, or the last -DFNL_RENDERER= among the flags after the
# target and variant. Only a set with the renderer compiles DXIL and wants
# dxc, and fetching one for a -DFNL_RENDERER=vulkan tree would fail a build
# that never uses it (CMakeLists.txt demands FNL_DXC where d3d12 is).
want_d3d12() {
    renderers=all
    for a in "$@"; do
        case $a in
        -DFNL_RENDERER=*) renderers=${a#*=} ;;
        esac
    done
    case $renderers in
    all|d3d12) return 0 ;;
    *) return 1 ;;
    esac
}

cc_is_clang() {
    "$1" --version 2>/dev/null | grep -qi clang
}

# win64-clang-ucrt's compiler: llvm-mingw's UCRT release and nothing else.
# FNL_MINGW_PREFIX where it names one, else where CI unpacks it (/opt) and
# where a machine keeps its own (~/.local/opt).
LLVM_MINGW_CC=x86_64-w64-mingw32-gcc
find_llvm_mingw() {
    home=${HOME:-/nonexistent}/.local/opt
    for c in "${FNL_MINGW_PREFIX:+${FNL_MINGW_PREFIX}gcc}" \
             "/opt/llvm-mingw/bin/$LLVM_MINGW_CC" \
             "$home/llvm-mingw/bin/$LLVM_MINGW_CC"; do
        [ -n "$c" ] && [ -x "$c" ] || continue
        cc_is_clang "$c" && ucrt_compiler "$c" &&
            { printf '%s\n' "$c"; return 0; }
    done
    return 1
}

# The Windows target's compiler, and what to say where it is missing.
win64_compiler() {
    case $TARGET in
    win64-gcc-ucrt) find_mingw_gcc ;;
    win64-clang-ucrt) find_llvm_mingw ;;
    esac
}
win64_missing() {
    if [ "$TARGET" = win64-clang-ucrt ]; then
        echo "build.sh: win64-clang-ucrt needs llvm-mingw's UCRT release:" >&2
        echo "          /opt/llvm-mingw, ~/.local/opt/llvm-mingw or" >&2
        echo "          FNL_MINGW_PREFIX" >&2
    else
        echo "build.sh: win64-gcc-ucrt needs a UCRT-targeted mingw-w64 gcc:" >&2
        echo "          MSYS2's UCRT64, Arch's mingw-w64-gcc, one in" >&2
        echo "          /opt or ~/.local/opt as mingw-w64-ucrt-gcc/bin, or" >&2
        echo "          FNL_MINGW_PREFIX" >&2
    fi
    exit 1
}

# clang's MinGW link is lld's, and lld's MinGW driver has no -r; llvm-objcopy
# takes no --keep-global-symbols on COFF either. So the clang UCRT tree's
# archive, one object with the API its only globals, needs binutils' PE ld
# and objcopy. They know nothing of the CRT: the UCRT64 toolchain's or a
# host's msvcrt-flavoured ones do. FNL_MINGW_LD and FNL_MINGW_OBJCOPY name
# them; a tool that answers LLD is not one.
find_mingw_ld() {
    for t in "${FNL_MINGW_LD:-}" x86_64-w64-mingw32-ld; do
        [ -n "$t" ] || continue
        p=$(command -v "$t" 2>/dev/null) || continue
        "$p" --version 2>/dev/null | grep -qi 'LLD\|LLVM' && continue
        printf '%s\n' "$p"
        return 0
    done
    return 1
}

find_mingw_objcopy() {
    for t in "${FNL_MINGW_OBJCOPY:-}" x86_64-w64-mingw32-objcopy; do
        [ -n "$t" ] || continue
        p=$(command -v "$t" 2>/dev/null) || continue
        "$p" --version 2>/dev/null | grep -qi 'LLD\|LLVM' && continue
        printf '%s\n' "$p"
        return 0
    done
    return 1
}

need_mingw_binutils() {
    echo "build.sh: the UCRT compiler found is clang (llvm-mingw), whose" >&2
    echo "          lld has no relocatable link; the archive needs" >&2
    echo "          binutils' PE ld and objcopy (binutils-mingw-w64, or" >&2
    echo "          MSYS2's binutils package)." >&2
    exit 1
}

# lipo, for joining the two macOS slices. LLVM's name carries the version
# here, as the toolchain file's other tools do.
find_lipo() {
    for l in "${FNL_LIPO:-}" llvm-lipo-21 llvm-lipo lipo; do
        [ -n "$l" ] && command -v "$l" >/dev/null 2>&1 && {
            command -v "$l"; return 0; }
    done
    return 1
}

# Whether any of these tools is on PATH. The macOS toolchain file probes
# each by these names (its `_names`), so the answer here is the same one the
# configure would give.
have_tool() {
    for t in "$@"; do
        command -v "$t" >/dev/null 2>&1 && return 0
    done
    return 1
}

# The LLVM tool the macOS toolchain file would take: FNL_LLVM_<NAME> from the
# environment first, then the names its foreach probes -- llvm-<tool>-21 and
# llvm-<tool>, with opt-21 for opt. That foreach in
# cmake/macos-x86_64.cmake is the list; the two are kept together.
have_llvm_tool() {
    _var=$1
    _tool=$2
    eval "_path=\${FNL_LLVM_${_var}:-}"
    if [ -n "$_path" ]; then
        [ -x "$_path" ]
        return
    fi
    if [ "$_tool" = opt ]; then
        have_tool llvm-opt-21 llvm-opt opt-21
    else
        have_tool "llvm-${_tool}-21" "llvm-${_tool}"
    fi
}

# Whether the macOS tree can be built here: Apple's SDK, copied once from a
# Mac by tools/macos_sdk.c, and the tools its toolchain files name -- the
# compiler and the C++ driver it derives, the six LLVM tools it probes, and
# ld64.lld, which its -fuse-ld=lld has clang drive for a Mach-O target. The
# configure refuses with a line naming what is missing; the sweep asks the
# same things first, so a host without them skips it with a line
# instead of failing after the ones before it built.
have_macos() {
    fetchtool macos_sdk --path >/dev/null 2>&1 || return 1
    _c="${FNL_CLANG:-clang-21}"
    command -v "$_c" >/dev/null 2>&1 || return 1
    # The C++ driver, as the toolchain's regex derives it: clang-N ->
    # clang++-N, clang -> clang++.
    case $_c in
    *clang-[0-9]*) _cxx="${_c%clang-*}clang++-${_c##*clang-}" ;;
    *clang) _cxx="${_c%clang}clang++" ;;
    *) _cxx=clang++ ;;
    esac
    command -v "$_cxx" >/dev/null 2>&1 || return 1
    for _t in ar ranlib install-name-tool link opt nm; do
        _v=$(printf '%s' "$_t" | tr 'a-z-' 'A-Z_')
        have_llvm_tool "$_v" "$_t" || return 1
    done
    have_tool ld64.lld-21 ld64.lld || return 1
    return 0
}

# llvm-objcopy, which the FreeBSD archive's --keep-global-symbols needs:
# base's elftoolchain objcopy does not take it.
find_llvm_objcopy() {
    for o in "${FNL_OBJCOPY:-}" llvm-objcopy llvm-objcopy-21 \
             llvm-objcopy21 llvm-objcopy20 llvm-objcopy19 llvm-objcopy18; do
        [ -n "$o" ] && command -v "$o" >/dev/null 2>&1 && {
            command -v "$o"; return 0; }
    done
    # FreeBSD's devel/llvm installs its tools under /usr/local/llvm<ver>/bin,
    # which PATH need not name. bin/ alone: a man page or a directory's
    # name would otherwise be taken for the tool.
    p=$(find /usr/local -type f -path '*/bin/llvm-objcopy*' 2>/dev/null |
        head -n 1)
    [ -n "$p" ] && { printf '%s\n' "$p"; return 0; }
    return 1
}

# ---- the baked font --------------------------------------------------------
# tools/mkfont's output is the same bytes in every native tree, so a tree may
# take a release tree's instead of baking its own. Whether that tree's bake
# can be lent: all four files are there, verifyfont as it stands now passed
# on them since they were written, and none of what the bake reads is newer
# than they are. mkfont writes the files before verifyfont reads them, and a
# borrower checks nothing, so a bake whose check failed or was turned off
# (FNL_VERIFY_FONT) is not lent; nor is a stale one, an old atlas under new
# sources. The answer then is no: a native tree bakes its own, and a cross
# tree, which cannot, takes the one ensure_bake() makes.
font_ready() {
    for f in font_data.h font_metrics.h font_atlas.bin font_cells.bin; do
        [ -f "$1/$f" ] || return 1
    done
    [ -n "$(find "$1/font_verified.stamp" -newer "$1/font_atlas.bin" \
            -newer tools/verifyfont.c 2>/dev/null)" ] || return 1
    for src in tools/mkfont.c tools/font_charset.h tools/font_codec.h \
               tools/font_raster.h \
               fonts/ubuntu/UbuntuSans-Regular.ttf \
               fonts/ubuntu/UbuntuSansMono-Regular.ttf; do
        [ -n "$(find "$1/font_atlas.bin" -newer "$src" 2>/dev/null)" ] \
            || return 1
    done
    return 0
}

# ---- baking the font alone -------------------------------------------------
# tools/mkfont links FreeType and runs during the build, so a cross build
# cannot make the bake: the host makes one and every target takes it, the
# bytes being the same in each. One build/bake tree, made by `./build.sh
# bake` or on demand, so no target waits on another target's full build for
# its font.
BAKE_DIR="$PWD/build/bake"
BAKE_GEN="$BAKE_DIR/generated"

# Every build is as wide as the machine: a count beside -j, since the
# FreeBSD tree builds with the base system's make, whose -j takes an
# argument and without one runs a job at a time.
JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null) || JOBS=
[ -n "$JOBS" ] || JOBS=2

make_bake() {
    cmake -S . -B "$BAKE_DIR" -DCMAKE_BUILD_TYPE=Release \
          -DFNL_VERIFY_FONT=ON || exit 1
    cmake --build "$BAKE_DIR" --target fenestal_bake -j "$JOBS" || exit 1
    if ! font_ready "$BAKE_GEN"; then
        echo "build.sh: the bake is not there or did not pass verifyfont" >&2
        exit 1
    fi
}

# The bake a cross tree takes: the one under build/bake when it is fresh,
# else the x86-64 Linux release tree's, which is the same bytes, and else a
# new one.
ensure_bake() {
    font_ready "$BAKE_GEN" && return 0
    if font_ready "$PWD/build/linux/linux-x86_64-v2/release/generated"; then
        BAKE_GEN="$PWD/build/linux/linux-x86_64-v2/release/generated"
        return 0
    fi
    printf '\n==> baking the font for every tree that takes one\n'
    make_bake
}

# ---- the layering ----------------------------------------------------------
# Neither the compiler nor the linker objects when src/core/ names a window
# server, so the script that counts is run here, where every build passes.
# After the build and not before it: a tree that compiles is still wanted
# while the reference that failed this is being found.
#
# A property of the checkout as the zip is, so the sweep's children skip it
# on the same variable and the sweep asks once. The same two quiet ways out
# as dist(), for the same reasons; a violation fails the script.
# The newest build of the host tool $1, in any tree of this host's, the top of
# build and build/host; nothing where that is older than one of the sources
# that follow: it is stale, and run as it stands would check, pack or fetch by
# an old rule.
newest_tool() {
    nt=$(ls -t build/*/*/release/"$1" build/*/*/gc/"$1" \
             build/*/*/clang/"$1" build/*/*/asan/"$1" \
             build/*/*/tsan/"$1" build/"$1" \
             build/host/"$1" 2>/dev/null | head -n 1)
    [ -n "$nt" ] && [ -x "$nt" ] || return 0
    shift
    for nt_src; do
        case $nt_src in
        *.c) if [ "$nt_src" -nt "$nt" ]; then return 0; fi ;;
        esac
    done
    printf '%s\n' "$nt"
}

# Where the DXIL compiler is: the one FNL_DXC names, or tools/dxc.c's, which
# fetches a Linux host's. A Windows host has no asset of that tool's to fetch,
# so it names its own, and is told so here rather than by a failed link.
dxc_path() {
    if [ -n "${FNL_DXC:-}" ]; then
        printf '%s\n' "$FNL_DXC"
        return 0
    fi
    if host_windows; then
        echo "build.sh: a Windows build names its own dxc: set FNL_DXC to" >&2
        echo "          dxc.exe's path (tools/dxc.c fetches a Linux host's)" >&2
        return 1
    fi
    fetchtool dxc --path
}

layering() {
    if [ "${FNL_NO_DIST:-}" = 1 ]; then
        return 0
    fi
    if [ ! -f tools/check-layering.c ]; then
        return 0
    fi
    # A checker built by one of the host's trees: the tools are built where
    # they run, and a tree of another processor's binary cannot be run
    # here.
    checker() {
        tool="$1"
        shift
        b=$(newest_tool "$tool" "tools/$tool.c")
        if [ -n "$b" ]; then
            "$b" "$@"
            return $?
        fi
        echo "build.sh: no $tool built: it went unchecked" >&2
        return 0
    }
    checker check-layering
    # The tables no compiler compares: keys, events, cursors, and the fields
    # of FnlDrawState against fnl_draw_state_eq(). Same terms as the layering.
    checker check-tables
    # The ABI dump against the headers (every public field and constant is
    # named there) and the version script against the API's names.
    checker check-abidump
    checker check-version-map
    # The API reference, build/api/index.html, made from the headers; it
    # fails on a function with no comment, no thread tag or no caller.
    checker mkapidoc --quiet
}

# ---- the fetch tools --------------------------------------------------------
# dxc, the MSVC SDK, the FreeBSD and macOS SDKs, MoltenVK, the Linux
# packages' runtimes and the macOS bundles: a built tool from one of the
# host's trees, as the checkers and the packer are found. A configure-time
# question (--path) and a fetch (--fetch, --into) both go through them.
# The sources a fetch tool is made of: its own file over fetchlib, and the
# two JSON readers, which are tools/drive's. A table and not a pattern
# because a target job on CI, or a host that has not built a Linux tree,
# makes the one it needs with cc alone.
fetchtool_sources() {
    case $1 in
    dxc | msvc_sdk | macos_sdk | moltenvk | macos_universal | linuxpack | \
    macpack)
        echo "tools/$1.c tools/fetchlib.c" ;;
    freebsd_sysroot | vulkan_macos)
        # json.c's floor() is a call under clang where gcc folds it.
        echo "tools/$1.c tools/fetchlib.c tools/fetchjson.c tools/drive/json.c" \
             "-Itools/drive -lm" ;;
    *) return 1 ;;
    esac
}

fetchtool() {
    ft_name="$1"
    shift
    # The newest of the trees' and the one kept in build/host; one older than
    # its source has moved on without it, a pin in it above all, and is made
    # again.
    # shellcheck disable=SC2046
    b=$(newest_tool "$ft_name" $(fetchtool_sources "$ft_name"))
    if [ -n "$b" ]; then
        "$b" "$@"
        return $?
    fi
    # None built: made here, as the gather job makes it, where a C compiler
    # is -- the other way to a fetch tool is a script, and there is none.
    ft_src=$(fetchtool_sources "$ft_name") || {
        echo "build.sh: no $ft_name built: ./build.sh linux-x86_64-v2" \
             "makes one" >&2
        return 127; }
    command -v cc >/dev/null 2>&1 || {
        echo "build.sh: no $ft_name built, and no cc to make one" >&2
        return 127; }
    mkdir -p build/host
    # shellcheck disable=SC2086
    cc -O2 -o build/host/"$ft_name" $ft_src || return 127
    build/host/"$ft_name" "$@"
}

# ---- the source zip --------------------------------------------------------
# A function here and not a CMake target, because what goes in is a property
# of the checkout and not of any one tree: the sweep sets FNL_NO_DIST=1 for
# its children and packs once, after the last.
#
# Three ways out. A tree unpacked from the zip is not the top of a git
# checkout -- it may sit inside one, under build/ -- and the packer's
# candidates are `git ls-files`, so for that tree silence is right. A
# machine without a built packer -- a host with no zlib headers -- gets
# one line and a build that still succeeded. A *failure* from mkdist fails
# the script: the manifest has gone stale against the tree.
have_packer() {
    [ -n "$(newest_tool mkdist tools/mkdist.c)" ]
}

# The packer a host tree built.
packer() {
    b=$(newest_tool mkdist tools/mkdist.c)
    if [ -n "$b" ]; then
        "$b" "$@"
        return $?
    fi
    echo "build.sh: no mkdist built: it went unpacked" >&2
    return 127
}

dist() {
    if [ "${FNL_NO_DIST:-}" = 1 ]; then
        return 0
    fi
    # Not by comparing paths: MSYS2 spells the same directory C:/... from git
    # and /c/... from pwd. The prefix is empty exactly at the top of a
    # checkout.
    if [ "$(git rev-parse --is-inside-work-tree 2>/dev/null)" != true ] ||
       [ -n "$(git rev-parse --show-prefix 2>/dev/null)" ]; then
        return 0
    fi
    if ! have_packer; then
        echo "build.sh: no mkdist built, so no build/fenestal.zip" >&2
        return 0
    fi
    packer || exit $?
    packer --keep-comments -o build/fenestal-commented.zip || exit $?
}

# ---- dist: the source zips alone -------------------------------------------
# Both archives and no build, packed from the working tree as it stands:
# untracked files in, deleted ones out, each file's mode its own
# (mkdist --worktree), so a dirty checkout packs as it is on disk. Asked
# for, so where a build's pack is silent this one fails and says why.
if [ "${1:-}" = dist ]; then
    if [ $# -gt 1 ]; then
        echo "build.sh: dist takes no arguments" >&2
        exit 1
    fi
    # The test dist() makes, and not a comparison of paths: MSYS2 spells the
    # same directory C:/... from git and /c/... from pwd.
    if [ "$(git rev-parse --is-inside-work-tree 2>/dev/null)" != true ] ||
       [ -n "$(git rev-parse --show-prefix 2>/dev/null)" ]; then
        echo "build.sh: dist packs a git checkout's working tree, and" \
             "this is not the top of one" >&2
        exit 1
    fi
    if ! have_packer; then
        echo "build.sh: no mkdist built, so no dist zips" >&2
        exit 1
    fi
    packer --worktree || exit $?
    packer --worktree --keep-comments -o build/fenestal-commented.zip ||
        exit $?
    exit 0
fi

# ---- bake: the font alone, for every tree that cannot make it --------------
if [ "${1:-}" = bake ]; then
    if [ $# -gt 1 ]; then
        echo "build.sh: bake takes no arguments" >&2
        exit 1
    fi
    make_bake
    exit 0
fi

# ---- no arguments, or a group: every tree this host can build -------------
# A Linux host builds every cross tree -- the ARM one, the Windows ones, the
# macOS one and FreeBSD against its sysroot -- and x86-64 at each level; a
# FreeBSD host builds its own tree; a Windows host builds the mingw UCRT64
# trees and the MSVC one; a macOS host builds the macOS tree. A tree whose
# compiler or sysroot is not here is skipped with one line, never a failure
# -- as linux-arm64 has been.
#
# A group -- linux, win64, macos, freebsd, the first part of each tree's
# name and the directory its trees are under -- is the same loop over that
# group's trees alone, for the one variant asked for (release when none
# is), each told the flags after it. A tree of the group that does not
# take the variant is passed over with a line, and a group none of whose
# trees could be built here fails.
#
# Release comes first within a target because the checker trees and the
# clang tree take its baked font, and linux-x86_64-v2 before the levels
# above it, which take its bake as well. A cross tree takes -- or makes --
# the shared one under build/bake, so no target waits on another's full
# build.
#
# Bare, it builds each target's release tree and the clang tree, as a push's
# CI builds the release ones: nearly every other tree is a checker, worth its
# build when it is going to be run or a release is near, and `all` is those.
#
# One re-entry per tree and not a loop around the body: each tree assembles
# its own configure line with `set --`, and POSIX sh has one argument list.
#
# It stops at the first failure. Nearly all of the code is shared, so going
# on would print the same error once for every tree after it.
SWEEP=
MODE=
if [ $# -eq 0 ]; then
    SWEEP="release clang"
    MODE=sweep
elif [ "$1" = all ]; then
    if [ $# -gt 1 ]; then
        echo "build.sh: all takes no further arguments" >&2
        exit 1
    fi
    shift
    SWEEP="release clang asan tsan analyzer gc"
    MODE=sweep
fi
if [ "$MODE" = sweep ]; then
    case "$(uname -s)" in
    FreeBSD)
        targets="freebsd-x86_64" ;;
    MINGW*|MSYS*|CYGWIN*|Windows_NT)
        targets="win64-gcc-ucrt win64-clang-ucrt win64-msvc" ;;
    Darwin)
        targets="macos-universal" ;;
    *)
        targets="linux-x86_64-v2 linux-x86_64-v3 linux-x86_64-v4"
        targets="$targets linux-arm64"
        targets="$targets win64-gcc-ucrt win64-clang-ucrt win64-msvc"
        targets="$targets macos-universal freebsd-x86_64" ;;
    esac
fi
case ${1:-} in
linux|win64|macos|freebsd)
    GROUP=$1
    shift
    case $GROUP in
    linux)
        targets="linux-x86_64-v2 linux-x86_64-v3 linux-x86_64-v4"
        targets="$targets linux-arm64" ;;
    win64) targets="win64-gcc-ucrt win64-clang-ucrt win64-msvc" ;;
    macos) targets="macos-universal" ;;
    freebsd) targets="freebsd-x86_64" ;;
    esac
    SWEEP=release
    case ${1:-} in
    release|clang|asan|tsan|analyzer|gc) SWEEP=$1; shift ;;
    -*|'') ;;
    *)
        echo "build.sh: unknown variant '$1'" >&2
        echo "          release | clang | asan | tsan | analyzer | gc" >&2
        exit 1 ;;
    esac
    MODE=group ;;
esac

# Whether a tree can be built on this host at all, and a line saying why not
# where it cannot: the sweep and a group pass over it. A tree asked for by
# name is refused by its own case below instead.
can_build() {
    case $1 in
    linux-arm64)
        have_arm64 || {
            printf '\n==> linux-arm64 skipped: no aarch64-linux-gnu-gcc\n'
            return 1; } ;;
    win64-gcc-ucrt)
        have_win64 win64-gcc-ucrt || {
            printf '\n==> win64-gcc-ucrt skipped: no UCRT mingw-w64 gcc'
            printf ' (FNL_MINGW_PREFIX)\n'
            return 1; } ;;
    win64-clang-ucrt)
        have_win64 win64-clang-ucrt || {
            printf '\n==> win64-clang-ucrt skipped: no llvm-mingw, or no'
            printf ' PE ld and objcopy of binutils beside it\n'
            return 1; } ;;
    win64-msvc)
        have_msvc_x || {
            printf '\n==> win64-msvc skipped: no cl, and no clang-cl'
            printf ' with its LLVM tools and the MSVC SDK'
            printf ' (tools/msvc_sdk.c --fetch)\n'
            return 1; } ;;
    freebsd-x86_64)
        # Native where it is the host, and cross-compiled from a Linux
        # one, which is what the sysroot and clang are for.
        have_freebsd || have_freebsd_x || {
            printf '\n==> freebsd-x86_64 skipped: not a FreeBSD host, and no'
            printf ' clang, lld, llvm-objcopy and sysroot'
            printf ' (tools/freebsd_sysroot.c --fetch)\n'
            return 1; } ;;
    macos-*)
        have_macos || {
            printf '\n==> %s skipped: no macOS SDK or LLVM tools' "$1"
            printf ' (tools/macos_sdk.c --fetch)\n'
            return 1; }
        # The tree takes a bake rather than making one (tools/mkfont
        # runs during the build): a cross build makes the shared one, and
        # a Mac, which has no tree to make it with, is handed one first, so
        # a sweep there skips it with the reason.
        { [ "$(uname -s)" != Darwin ] ||
          font_ready "$PWD/build/bake/generated" ||
          font_ready "$PWD/build/linux/linux-x86_64-v2/release/generated"
        } || {
            printf '\n==> %s skipped: no bake to lend' "$1"
            printf ' (build/bake/generated, from ./build.sh bake)\n'
            return 1; }
        # The universal tree joins both slices.
        [ "$1" != macos-universal ] || find_lipo >/dev/null 2>&1 || {
            printf '\n==> macos-universal skipped: no lipo\n'
            return 1; } ;;
    esac
    return 0
}

if [ -n "$MODE" ]; then
    built=0
    for target in $targets; do
        can_build "$target" || continue
        for variant in $SWEEP; do
            # A sweep passes over a pair the tree does not take without a
            # word, there being many; a group was asked for this variant.
            if refused "$target" "$variant"; then
                if [ "$MODE" = group ]; then
                    printf '\n==> %s %s skipped: not a variant that tree' \
                           "$target" "$variant"
                    printf ' takes\n'
                fi
                continue
            fi
            # A cross tree links the sysroot's libraries and has none of
            # the runtimes a checker needs, and the analyser's findings are
            # the Linux tree's.
            if [ "$target" = freebsd-x86_64 ] && ! have_freebsd &&
               { [ "$variant" = asan ] || [ "$variant" = tsan ]; }; then
                printf '\n==> freebsd-x86_64 %s skipped:' "$variant"
                printf ' no FreeBSD runtime here\n'
                continue
            fi
            # The ARM cross gcc ships without its sanitizer runtimes where
            # only the compiler was installed; a checker tree would not
            # configure, and release and gc still build.
            if [ "$target" = linux-arm64 ] &&
               { [ "$variant" = asan ] || [ "$variant" = tsan ]; } &&
               ! have_arm64_sanitizer; then
                printf '\n==> linux-arm64 %s skipped:' "$variant"
                printf ' no sanitizer runtime for aarch64\n'
                continue
            fi
            # The tsan tree links as the gc one does, so where a sweep
            # builds it a gc tree beside it adds only an uninstrumented
            # Debug program, which is asked for by name or by group.
            if [ "$MODE" = sweep ] && [ "$variant" = gc ] &&
               builds_tsan "$target"; then
                printf '\n==> %s gc: linked so in the tsan tree\n' "$target"
                continue
            fi
            # The clang tree is the release one compiled by clang: a host
            # without one skips it rather than failing the sweep.
            if [ "$variant" = clang ] && ! find_clang >/dev/null 2>&1; then
                printf '\n==> %s clang skipped: no clang' "$target"
                printf ' (clang-21 or FNL_CLANG)\n'
                continue
            fi
            printf '\n==> %s %s\n' "$target" "$variant"
            FNL_NO_DIST=1 "$SELF" "$target" "$variant" "$@"
            built=$((built + 1))
        done
    done
    if [ "$MODE" = group ] && [ "$built" -eq 0 ]; then
        echo "build.sh: no $GROUP tree takes $SWEEP on this host" >&2
        exit 1
    fi
    layering
    dist
    exit 0
fi

TARGET=$1; shift
case $TARGET in
    linux-x86_64-v2|linux-x86_64-v3|linux-x86_64-v4|linux-arm64|\
    win64-gcc-ucrt|win64-clang-ucrt|win64-msvc|\
    macos-universal|macos-x86_64|macos-arm64|freebsd-x86_64) ;;
    win64-gcc|win64-clang)
        # Named by the runtime they link now, beside win64-msvc's.
        echo "build.sh: the mingw-w64 trees are named by the CRT they" >&2
        echo "          link now: ./build.sh $TARGET-ucrt, into" >&2
        echo "          build/win64/$TARGET-ucrt" >&2
        exit 1 ;;
    linux-x86_64)
        echo "build.sh: x86-64 Linux is a tree for each level:" >&2
        echo "          linux-x86_64-v2 (the baseline), linux-x86_64-v3," >&2
        echo "          linux-x86_64-v4, or ./build.sh linux for each" >&2
        exit 1 ;;
    wayland-vulkan|x11-vulkan|kms-vulkan|linux-vulkan|\
    win64-vulkan|win64-d3d12|\
    macos-metal|macos-vulkan)
        # The names the trees had when each was one platform or one
        # renderer; said rather than refused bare, since the hand still
        # types them.
        echo "build.sh: one tree has every backend and renderer of its" \
             "system now: ./build.sh ${TARGET%%-*}" >&2
        echo "          FNL_BACKEND and FNL_RENDERER=${TARGET#*-} in a" \
             "program's environment name one of each" >&2
        exit 1 ;;
    *)
        echo "build.sh: unknown target '$TARGET'" >&2
        echo "          linux | linux-x86_64-v2 | linux-x86_64-v3 |" \
             "linux-x86_64-v4 | linux-arm64 |" >&2
        echo "          win64 | win64-gcc-ucrt | win64-clang-ucrt |" \
             "win64-msvc |" >&2
        echo "          macos | macos-universal | macos-x86_64 |" \
             "macos-arm64 |" >&2
        echo "          freebsd | freebsd-x86_64 | all | dist | bake" >&2
        exit 1 ;;
esac

VARIANT=release
case ${1:-} in
    release|clang|asan|tsan|analyzer|gc) VARIANT=$1; shift ;;
    -*|'') ;;
    # Neither a variant nor a flag: a misspelt variant, which would
    # otherwise build release and reach cmake as a source path.
    *)
        echo "build.sh: unknown variant '$1'" >&2
        echo "          release | clang | asan | tsan | analyzer | gc" >&2
        exit 1 ;;
esac

# The ARM checker trees need the cross gcc's own sanitizer runtimes, which
# Debian ships as packages of their own: a host with the compiler alone has
# no libasan to link and the tree never configures. The sweep skips those
# two and this says why, as the refused pairs below do.
if [ "$TARGET" = linux-arm64 ] &&
   { [ "$VARIANT" = asan ] || [ "$VARIANT" = tsan ]; } &&
   ! have_arm64_sanitizer; then
    echo "build.sh: $TARGET $VARIANT needs libasan/libubsan/libtsan for" >&2
    echo "          aarch64 (gcc-aarch64-linux-gnu's sanitizer runtimes)," >&2
    echo "          which are not installed. The tree takes release and gc." >&2
    exit 1
fi

if refused "$TARGET" "$VARIANT"; then
    case $TARGET in
    macos-*)
        echo "build.sh: the macOS tree is built by clang, cross, and" >&2
        echo "          takes release and gc: no Darwin sanitizer" >&2
        echo "          runtime or analyser here." >&2
        exit 1 ;;
    win64-msvc)
        echo "build.sh: the MSVC tree takes release and gc: no" >&2
        echo "          sanitizer or analyser tree is wired for cl." >&2
        exit 1 ;;
    freebsd-x86_64)
        echo "build.sh: the FreeBSD tree takes release, asan, tsan and" >&2
        echo "          gc: its release already uses clang, and the" >&2
        echo "          analyser's findings are the Linux tree's." >&2
        exit 1 ;;
    linux-arm64)
        echo "build.sh: the ARM Linux tree takes release, asan, tsan" >&2
        echo "          and gc: no ARM sysroot for clang, and the" >&2
        echo "          analyser's findings are the native tree's." >&2
        exit 1 ;;
    linux-x86_64-v3|linux-x86_64-v4)
        echo "build.sh: $TARGET takes release alone: its checkers" >&2
        echo "          and clang tree are linux-x86_64-v2's, the same" >&2
        echo "          source at the baseline." >&2
        exit 1 ;;
    esac
    if [ "$TARGET" = win64-clang-ucrt ]; then
        echo "build.sh: win64-clang-ucrt takes release, asan, analyzer" >&2
        echo "          and gc: LLVM has no ThreadSanitizer for Windows," >&2
        echo "          and its release is clang's already." >&2
    else
        echo "build.sh: win64-gcc-ucrt takes release, analyzer and gc:" >&2
        echo "          mingw-w64's gcc has no sanitizer runtime, and" >&2
        echo "          clang's tree is win64-clang-ucrt." >&2
    fi
    exit 1
fi

# Every tree under its group, the first part of its name.
GROUP=${TARGET%%-*}
DIR="build/$GROUP/$TARGET/$VARIANT"

# The macOS tree is one directory of universal binaries: the two
# one-architecture slices are built into build/macos/macos-x86_64 and
# build/macos/macos-arm64, and tools/macos_universal.c joins their
# libraries and programs with lipo into build/macos/macos-universal. One
# slice is one architecture, since the archive is made from one module of
# bitcode (DESIGN *Cross-compiling for macOS*), so the slices are
# configures of their own, and each a tree that can be asked for alone.
# The flags after the variant go to both, as they would to either slice
# alone. A sweep's child skips the source checks, which the sweep asks
# once.

# Each program of the joined release tree as an app bundle beside it, here
# and on CI's Mac alike (tools/macpack.c), which .github/stage.sh puts in
# the macOS archive's bin/: the testbed, fenestal-dev and each demo, never
# a -dyn twin, which wants the shared library beside it. MoltenVK goes in
# a bundle whose program has a Vulkan scene: the testbed and each demo
# with a scene_vulkan.c. hello draws nothing and fenestal-dev's modes draw
# nothing; without the runtime they list the Vulkan GPUs no less and step
# past it, as any Mac without one does. Signed ad hoc, by codesign on a
# Mac and by the pinned rcodesign elsewhere (macpack --fetch).
macos_packages() {
    mp_version=$(sed -n 's/^project(fenestal VERSION \([0-9.]*\).*/\1/p' \
                 CMakeLists.txt)
    set --
    for mp_p in fenestal-testbed fenestal-dev demos/*/; do
        mp_p=${mp_p%/}
        mp_p=${mp_p##*/}
        [ -f "$DIR/$mp_p" ] || continue
        case $mp_p in
        fenestal-dev) ;;
        fenestal-testbed)
            [ -f testbed/scene_vulkan.c ] && set -- "$@" --vulkan ;;
        *)
            [ -f "demos/$mp_p/scene_vulkan.c" ] && set -- "$@" --vulkan ;;
        esac
        set -- "$@" "$mp_p"
    done
    fetchtool macpack --into "$DIR" --version "$mp_version" \
        --icon docs/brand/icon/macos/fenestal.icns \
        --doc LICENSE --doc THIRD_PARTY_NOTICES.md "$@"
}

# Whether the joined tree is whole, bundles and all, and newer than what it is
# made from: the copy, lipo and the signatures would otherwise be paid by every
# sweep. The slices' libraries, programs and snippets are what is asked, since
# a configure writes its own files in each every time. .joined is written last
# and goes with the tree when it is made again.
joined_fresh() {
    [ -f "$DIR/.joined" ] || return 1
    for jf_s in macos-x86_64 macos-arm64; do
        [ -z "$(find "build/macos/$jf_s/$VARIANT" -maxdepth 1 -type f \
                    \( -name '*.a' -o -name '*.dylib' -o -perm -u+x \) \
                    -newer "$DIR/.joined")" ] || return 1
        [ ! -d "build/macos/$jf_s/$VARIANT/snippets" ] ||
            [ -z "$(find "build/macos/$jf_s/$VARIANT/snippets" -type f \
                        -perm -u+x -newer "$DIR/.joined")" ] || return 1
    done
    [ -z "$(find tools/macos_universal.c tools/macpack.c tools/fetchlib.c \
                docs/brand/icon/macos LICENSE THIRD_PARTY_NOTICES.md \
                CMakeLists.txt build.sh -newer "$DIR/.joined")" ]
}

if [ "$TARGET" = macos-universal ]; then
    if ! LIPO=$(find_lipo); then
        echo "build.sh: the macOS tree joins both processors' slices and" \
             "needs lipo (llvm-lipo-21, llvm-lipo or FNL_LIPO)" >&2
        exit 1
    fi
    printf '\n==> macos-x86_64 %s\n' "$VARIANT"
    FNL_NO_DIST=1 "$SELF" macos-x86_64 "$VARIANT" "$@"
    printf '\n==> macos-arm64 %s\n' "$VARIANT"
    FNL_NO_DIST=1 "$SELF" macos-arm64 "$VARIANT" "$@"
    if joined_fresh; then
        printf '\n==> macos-universal %s, joined already\n' "$VARIANT"
    else
        printf '\n==> macos-universal %s joined\n' "$VARIANT"
        FNL_LIPO=$LIPO fetchtool macos_universal \
            --variant "$VARIANT" \
            --x86 "build/macos/macos-x86_64/$VARIANT" \
            --arm "build/macos/macos-arm64/$VARIANT" --out "$DIR"
        if [ "$VARIANT" = release ]; then
            macos_packages
        fi
        : > "$DIR/.joined"
    fi
    if [ "${FNL_NO_DIST:-}" != 1 ]; then
        layering
        dist
    fi
    exit 0
fi

# ---- the checker flags, innermost so a command-line -D still wins ----------
# Both linker variables, because this project links an archive and a shared
# object: the executable one alone would leave libfenestal uninstrumented.
case $VARIANT in
release)
    # Said rather than left to the option's default, so a tree configured
    # when native was the default comes back to x86-64-v2; native is
    # `./build.sh <tree> release -DFNL_NATIVE_ARCH=ON`, which goes last
    # and wins. The build type too: CMake's MSVC platform defaults a
    # single-config tree to Debug, and this variant is the release one.
    set -- -DFNL_NATIVE_ARCH=OFF -DCMAKE_BUILD_TYPE=Release "$@" ;;
clang)
    # Optimised, as release is, so clang's optimiser and its warnings see the
    # code gcc's do; -Werror because warning-clean under clang is a rule and
    # this tree is what checks it. The compiler is passed every time, so the
    # cache never keeps another one -- CMake starts the cache over when it
    # differs from what the tree was configured with.
    if ! CLANG=$(find_clang); then
        echo "build.sh: the clang tree needs clang (clang-21 or FNL_CLANG)" >&2
        exit 1
    fi
    # And clang++ for the public headers' C++ check, which g++ passes on
    # what clang++ refuses: a type declared in an anonymous union.
    CLANGXX=$(printf '%s' "$CLANG" |
              sed 's/clang\(-[0-9]*\)\{0,1\}$/clang++\1/')
    set -- "-DCMAKE_C_COMPILER=$CLANG" "-DCMAKE_ASM_COMPILER=$CLANG" \
           "-DCMAKE_CXX_COMPILER=$CLANGXX" \
           -DFNL_NATIVE_ARCH=OFF -DFNL_WERROR=ON "$@" ;;
asan)
    SAN="-fsanitize=address,undefined"
    set -- -DCMAKE_BUILD_TYPE=Debug -DFNL_NATIVE_ARCH=OFF \
           "-DCMAKE_C_FLAGS=$SAN -fno-omit-frame-pointer" \
           "-DCMAKE_EXE_LINKER_FLAGS=$SAN" \
           "-DCMAKE_SHARED_LINKER_FLAGS=$SAN" "$@" ;;
tsan)
    # The gc variant's link too, -Wl,--gc-sections over a section for each
    # function and datum, so a full sweep needs no gc tree where it builds
    # this one. Not in asan's: the globals it registers are referred to by
    # the registration, and stay where the link should discard them.
    TSAN_C="-fsanitize=thread -ffunction-sections -fdata-sections"
    TSAN_LINK="-fsanitize=thread -Wl,--gc-sections"
    set -- -DCMAKE_BUILD_TYPE=Debug -DFNL_NATIVE_ARCH=OFF \
           "-DCMAKE_C_FLAGS=$TSAN_C" \
           "-DCMAKE_EXE_LINKER_FLAGS=$TSAN_LINK" \
           "-DCMAKE_SHARED_LINKER_FLAGS=$TSAN_LINK" "$@" ;;
analyzer)
    # clang has no -fanalyzer: its tree runs the Clang Static Analyzer over
    # each file before the compile, by a launcher (tools/analyze-cc.sh), and
    # the flags are emptied of a gcc tree's. A Debug tree, so FNL_ASSERT is
    # there: fnl_assert_fail() does not return, and each assertion is an
    # invariant the analyser then holds the code to.
    if [ "$TARGET" = win64-clang-ucrt ]; then
        AN_LAUNCH=$PWD/tools/analyze-cc.sh
        # On Windows CMake and Ninja are native programs, which run no
        # script by its MSYS path: the launcher is MSYS2's sh, given the
        # script, both by their Windows names (a list, to CMake).
        if host_windows && command -v cygpath >/dev/null 2>&1; then
            AN_SH=$(cygpath -m "$(command -v sh)")
            AN_LAUNCH="$AN_SH;$(cygpath -m "$AN_LAUNCH")"
        fi
        set -- -DCMAKE_BUILD_TYPE=Debug -DFNL_NATIVE_ARCH=OFF -DFNL_HARDEN=OFF \
               "-DCMAKE_C_FLAGS=" \
               "-DCMAKE_C_COMPILER_LAUNCHER=$AN_LAUNCH" "$@"
    else
    # And on Windows without the file descriptor checks: their model is
    # POSIX's socket(), an int that fails as -1 and goes by close(), where
    # Winsock's is a SOCKET that fails as INVALID_SOCKET and goes by
    # closesocket(), so every checked socket reads as unchecked and every
    # closed one as leaked. Nothing there is a POSIX descriptor.
    AN_C=-fanalyzer
    if [ "$TARGET" = win64-gcc-ucrt ]; then
        for w in leak use-without-check double-close use-after-close \
                 access-mode-mismatch phase-mismatch type-mismatch; do
            AN_C="$AN_C -Wno-analyzer-fd-$w"
        done
    fi
    set -- -DFNL_NATIVE_ARCH=OFF -DFNL_HARDEN=OFF \
           "-DCMAKE_C_FLAGS=$AN_C" "-DCMAKE_C_COMPILER_LAUNCHER=" "$@"
    fi ;;
gc)
    # --gc-sections is the check: the tree has to link with every
    # unreferenced section discarded. --print-gc-sections is the report, and
    # opt-in because nearly all of it is the Vulkan headers' constants.
    #
    # An environment variable and not a pipe through grep: dash has no
    # `pipefail`, so a filter would hand `set -e` its own exit status and a
    # failing build would report success.
    if [ "${FNL_GC_PRINT:-}" = 1 ]; then
        GC_PRINT=" -Wl,--print-gc-sections"
    else
        GC_PRINT=
    fi
    # The cross tree's one runtime check, in trap mode, which needs no
    # runtime library: mingw-w64 has none, and this is otherwise the only
    # tree in which win32.c runs under any checker. A trap is an illegal
    # instruction, which a round reports as a crash.
    GC_C="-ffunction-sections -fdata-sections"
    GC_LINK="-Wl,--gc-sections$GC_PRINT"
    case $TARGET in
    win64-gcc-ucrt|win64-clang-ucrt)
        GC_C="$GC_C -fsanitize=undefined -fsanitize-trap=all" ;;
    win64-msvc) GC_C=; GC_LINK="/OPT:REF /OPT:ICF" ;;
    # Mach-O keeps each function apart already; ld64 strips by -dead_strip.
    # The linker named again: these flags take the place of the toolchain
    # file's _INIT ones, which are what choose lld.
    macos-*) GC_C=; GC_LINK="-fuse-ld=lld -Wl,-dead_strip" ;;
    # And the same on FreeBSD: clang told a FreeBSD target still drives the
    # host's GNU ld unless lld is named, and lld is what reads a FreeBSD
    # image's notes. Native, base's lld is already the default.
    freebsd-x86_64) GC_LINK="-fuse-ld=lld -Wl,--gc-sections$GC_PRINT" ;;
    esac
    set -- -DCMAKE_BUILD_TYPE=Debug -DFNL_NATIVE_ARCH=OFF \
           "-DCMAKE_C_FLAGS=$GC_C" \
           "-DCMAKE_EXE_LINKER_FLAGS=$GC_LINK" \
           "-DCMAKE_SHARED_LINKER_FLAGS=$GC_LINK" \
           "$@" ;;
esac

# A -DFNL_MINGW_PREFIX= given as an argument is what the configure will take,
# so the UCRT pre-checks read it as they read the environment's.
for _a in "$@"; do
    case $_a in
    -DFNL_MINGW_PREFIX=*)
        FNL_MINGW_PREFIX=${_a#*=}
        NAMED_MINGW_PREFIX=$FNL_MINGW_PREFIX
        export FNL_MINGW_PREFIX
        ;;
    esac
done

# ---- what every tree is told ------------------------------------------------
# The instruction set: the processor's baseline (CMakeLists.txt's FNL_ARCH),
# or the level an x86-64 Linux tree is named for, said rather than left to
# the cache, so a tree once configured for another comes back to its own;
# `./build.sh <tree> release -DFNL_ARCH=...` goes last and wins. And
# warnings as errors in every tree gcc builds and in llvm-mingw's, as the
# clang tree has them: warning-clean under both compilers is the rule, and
# only a failure makes it one. Said OFF where the compiler is another, so
# no tree keeps a stale ON; the clang variant's ON comes after this.
case $TARGET in
linux-*|win64-gcc-ucrt|win64-clang-ucrt) WERROR=ON ;;
*) WERROR=OFF ;;
esac
case $TARGET in
linux-x86_64-v3|linux-x86_64-v4) ARCH=x86-64-${TARGET##*-} ;;
*) ARCH= ;;
esac
set -- "-DFNL_ARCH=$ARCH" -DFNL_TUNE= -DFNL_WERROR=$WERROR "$@"

# ---- the target flags ------------------------------------------------------
# The backend and the renderer are always named, so no tree depends on
# what the cache default was on the day it was configured.
case $TARGET in
linux-x86_64-*)
    set -- -DFNL_BACKEND=linux -DFNL_RENDERER=all "$@" ;;
win64-gcc-ucrt|win64-clang-ucrt)
    # On Windows itself this is MSYS2's UCRT64 gcc or llvm-mingw, native; on
    # Linux a cross compiler, and must be UCRT too. Both link ucrtbase and not
    # msvcrt.dll, which is what tools/check-crt.cmake proves.
    if host_windows; then
        UCRT=$(win64_compiler) || win64_missing
        say_mingw_prefix "$UCRT"
        # The resource compiler beside the C compiler, as the toolchain file
        # names it from Linux: CMake's own search takes the first windres on
        # PATH, which under MSYS2 is binutils', and that one preprocesses
        # with a gcc an llvm-mingw tree does not have.
        RC="${UCRT%gcc}windres"
        [ -e "$RC" ] || [ -e "$RC.exe" ] || RC=
        # And the C++ compiler's name from the MSYS path, which ends in gcc:
        # cygpath's Windows one ends in gcc.exe, and made gcc.exeg++.
        CXX_W="${UCRT%gcc}g++"
        # CMake is a native program here, and an MSYS path is not one it
        # reads. The resource compiler's by forward slashes: CMake writes it
        # into a file of its own unnormalised, where a backslash is an
        # escape.
        if command -v cygpath >/dev/null 2>&1; then
            UCRT=$(cygpath -w "$UCRT")
            CXX_W=$(cygpath -w "$CXX_W")
            [ -z "$RC" ] || RC=$(cygpath -m "$RC")
        fi
        [ -z "$RC" ] || set -- "-DCMAKE_RC_COMPILER=$RC" "$@"
        if want_d3d12 "$@"; then
            DXC=$(dxc_path) || exit 1
            set -- "-DFNL_DXC=$DXC" "$@"
        fi
        if cc_is_clang "$UCRT"; then
            GNU_LD=$(find_mingw_ld) || need_mingw_binutils
            GNU_OBJCOPY=$(find_mingw_objcopy) || need_mingw_binutils
            if command -v cygpath >/dev/null 2>&1; then
                GNU_LD=$(cygpath -w "$GNU_LD")
                GNU_OBJCOPY=$(cygpath -w "$GNU_OBJCOPY")
            fi
            set -- "-DFNL_MINGW_LD=$GNU_LD" \
                   "-DCMAKE_OBJCOPY=$GNU_OBJCOPY" "$@"
        fi
        set -- "-DCMAKE_C_COMPILER=$UCRT" \
               "-DCMAKE_CXX_COMPILER=$CXX_W" \
               "-DCMAKE_ASM_COMPILER=$UCRT" \
               -DFNL_RENDERER=all "$@"
    else
        UCRT=$(win64_compiler) || win64_missing
        say_mingw_prefix "$UCRT"
        # mkfont links FreeType and runs *during* the build; compiled for
        # Windows it would not run, so the host bakes and this tree takes
        # it: build/bake's, or a Linux release tree's, or a new one.
        WIN64_CROSS=1
        ensure_bake
        HOST_GEN="$BAKE_GEN"
        # Direct3D 12's shaders are DXIL, which Microsoft's dxc compiles
        # and signs; tools/dxc.c fetches the pinned release once, for a
        # set that has the renderer.
        if want_d3d12 "$@"; then
            DXC=$(dxc_path) || exit 1
            set -- "-DFNL_DXC=$DXC" "$@"
        fi
        if cc_is_clang "$UCRT"; then
            GNU_LD=$(find_mingw_ld) || need_mingw_binutils
            GNU_OBJCOPY=$(find_mingw_objcopy) || need_mingw_binutils
            set -- "-DFNL_MINGW_LD=$GNU_LD" \
                   "-DCMAKE_OBJCOPY=$GNU_OBJCOPY" "$@"
        fi
        set -- -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake \
               -DFNL_RENDERER=all "-DFNL_GENERATED_DIR=$HOST_GEN" "$@"
    fi ;;
win64-msvc)
    # A native Windows build with cl: no ASM stubs (tools/bin2c.c makes C
    # arrays), no partial link (fenestal::static keeps its globals), and
    # Ninja, so build/<group>/<tree>/<variant> stays one flat directory.
    # From a Linux host: clang-cl with lld against the MSVC CRT and the
    # Windows SDK, which is the same tree -- MSVC's front end, MSVC's
    # runtime -- built by LLVM's tools.
    if host_windows; then
        if ! have_msvc; then
            echo "build.sh: win64-msvc needs cl on PATH (vcvars64 or the" >&2
            echo "          Visual Studio developer prompt)" >&2
            exit 1
        fi
        if want_d3d12 "$@"; then
            DXC=$(dxc_path) || exit 1
            set -- "-DFNL_DXC=$DXC" "$@"
        fi
        set -- -G Ninja -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl \
               -DFNL_RENDERER=all "$@"
    else
        MSVC_SDK=$(find_msvc_sdk) || {
            echo "build.sh: $TARGET cross-compiles against the MSVC CRT" \
                 "and the" >&2
            echo "          Windows SDK, and there is none:" >&2
            echo "          ./build.sh linux-x86_64-v2, then" \
                 "build/linux/linux-x86_64-v2/release/msvc_sdk --fetch" >&2
            exit 1; }
        find_clang >/dev/null 2>&1 || {
            echo "build.sh: the MSVC tree cross-compiles with clang-cl," \
                 "and no clang is here (clang-21 or FNL_CLANG)" >&2
            exit 1; }
        # The same bake as every cross tree, and for its reason: mkfont
        # runs during the build and this one would compile it for Windows.
        WIN64_CROSS=1
        ensure_bake
        HOST_GEN="$BAKE_GEN"
        if want_d3d12 "$@"; then
            DXC=$(dxc_path) || exit 1
            set -- "-DFNL_DXC=$DXC" "$@"
        fi
        # And in the environment: a test project try_compile makes as a
        # whole -- the LTO check's -- re-runs the toolchain file without
        # the caller's -D or CMAKE_TRY_COMPILE_PLATFORM_VARIABLES, and the
        # file's own search finds a tool only in a release tree or
        # build/host, where the checkers job has neither.
        FNL_MSVC_ROOT=$MSVC_SDK
        export FNL_MSVC_ROOT
        set -- -DCMAKE_TOOLCHAIN_FILE=cmake/windows-msvc-x86_64.cmake \
               "-DFNL_MSVC_ROOT=$MSVC_SDK" -DFNL_RENDERER=all \
               "-DFNL_GENERATED_DIR=$HOST_GEN" "$@"
    fi ;;
freebsd-x86_64)
    # On FreeBSD itself: the base system's clang and LLVM's objcopy, the
    # archive's --keep-global-symbols not being elftoolchain's. From a Linux
    # host: the same clang by triple, lld, and a sysroot fetched once.
    if have_freebsd; then
        OBJCOPY=$(find_llvm_objcopy) || {
            echo "build.sh: the FreeBSD archive needs llvm-objcopy" >&2
            echo "          (devel/llvm, or FNL_OBJCOPY)" >&2
            exit 1; }
        set -- -DCMAKE_C_COMPILER=clang -DCMAKE_ASM_COMPILER=clang \
               -DCMAKE_CXX_COMPILER=clang++ "-DCMAKE_OBJCOPY=$OBJCOPY" \
               -DFNL_BACKEND=freebsd -DFNL_RENDERER=all "$@"
    else
        case $VARIANT in
        release|gc) ;;
        *)
            echo "build.sh: cross-compiled, the FreeBSD tree takes release" \
                 "and gc: no FreeBSD sanitizer runtime or analyser here." >&2
            echo "          On a FreeBSD machine the native tree takes" \
                 "release, asan, tsan and gc." >&2
            exit 1 ;;
        esac
        SYSROOT=$(find_freebsd_sysroot) || {
            echo "build.sh: $TARGET needs a FreeBSD sysroot, and there is" \
                 "none:" >&2
            echo "          ./build.sh linux-x86_64-v2, then" \
                 "build/linux/linux-x86_64-v2/release/freebsd_sysroot" \
                 "--fetch" >&2
            exit 1; }
        OBJCOPY=$(find_llvm_objcopy) || {
            echo "build.sh: the FreeBSD archive needs llvm-objcopy" >&2
            echo "          (llvm-21's tools, or FNL_OBJCOPY)" >&2
            exit 1; }
        # The same bake as the other cross trees, and for the same reason:
        # mkfont runs during the build and this one would compile it for
        # FreeBSD.
        ensure_bake
        HOST_GEN="$BAKE_GEN"
        # And in the environment, as the MSVC tree's SDK root is: the LTO
        # check's test project re-runs the toolchain file without the -D,
        # and the file's own search finds a freebsd_sysroot tool only in a
        # release tree or build/host, where the checkers job has neither.
        FNL_FREEBSD_SYSROOT=$SYSROOT
        export FNL_FREEBSD_SYSROOT
        set -- -DCMAKE_TOOLCHAIN_FILE=cmake/freebsd-x86_64.cmake \
               "-DFNL_FREEBSD_SYSROOT=$SYSROOT" \
               "-DCMAKE_OBJCOPY=$OBJCOPY" \
               -DFNL_BACKEND=freebsd -DFNL_RENDERER=all \
               "-DFNL_GENERATED_DIR=$HOST_GEN" "$@"
    fi ;;
macos-x86_64|macos-arm64)
    # The same bake as the Windows trees, for the same reason, and Apple's
    # SDK, copied once from a Mac (tools/macos_sdk.c). One toolchain file
    # for each processor, the arm64 one the x86-64 one included.
    ensure_bake
    HOST_GEN="$BAKE_GEN"
    SDK=$(fetchtool macos_sdk --path)
    # In the environment too, for the LTO check's test project (freebsd).
    FNL_MACOS_SDK=$SDK
    export FNL_MACOS_SDK
    TOOLCHAIN=cmake/$TARGET.cmake
    set -- "-DCMAKE_TOOLCHAIN_FILE=$TOOLCHAIN" \
           "-DFNL_MACOS_SDK=$SDK" -DFNL_RENDERER=all \
           "-DFNL_GENERATED_DIR=$HOST_GEN" "$@" ;;
linux-arm64)
    # The same bake again; the compiler is Ubuntu's aarch64 gcc
    # (cmake/linux-aarch64.cmake says which packages).
    ensure_bake
    HOST_GEN="$BAKE_GEN"
    if ! have_arm64; then
        echo "build.sh: $TARGET needs gcc-aarch64-linux-gnu and" >&2
        echo "          g++-aarch64-linux-gnu" >&2
        exit 1
    fi
    set -- -DCMAKE_TOOLCHAIN_FILE=cmake/linux-aarch64.cmake \
           -DFNL_BACKEND=linux -DFNL_RENDERER=all \
           "-DFNL_GENERATED_DIR=$HOST_GEN" "$@" ;;
esac

# ---- whose font ------------------------------------------------------------
# A native checker tree takes its own target's release bake when that can be
# lent -- and an x86-64 Linux tree above the baseline, release too, takes
# linux-x86_64-v2's -- else the shared one under build/bake, and bakes its
# own when neither is there -- so one tree asked for on a clean checkout
# still builds unaided. Release is the preferred lender. The analyser tree
# always bakes: it is where -fanalyzer reads mkfont.c and verifyfont.c.
#
# Always passed, empty included, or a tree would go on borrowing from a
# lender its cache remembers and the disk no longer has.
#
# Empty in a cross tree, whose bake is FNL_GENERATED_DIR's: a remembered
# FNL_FONT_DIR would take its place.
borrow=false
case $TARGET:$VARIANT in
linux-x86_64-v3:release|linux-x86_64-v4:release)
    # The baseline's, which is the same bytes: a level above it is the
    # library compiled for another instruction set, and its tools are not.
    borrow=true ;;
macos-*:*|linux-arm64:*|*:release|*:analyzer)
    borrow=false ;;
win64-*:*)
    # The cross tree borrows FNL_GENERATED_DIR's bake; the native UCRT64
    # tree on Windows is a native checker's, and takes its own release.
    [ "${WIN64_CROSS:-}" = 1 ] && borrow=false || borrow=true ;;
*)
    borrow=true ;;
esac
if [ -n "${FNL_FONT_DIR:-}" ]; then
    # Named by the caller, as a CI job that brought the bake from the Linux
    # tree does. Goes first, so the caller's -D on the command line wins.
    set -- "-DFNL_FONT_DIR:PATH=$FNL_FONT_DIR" "$@"
elif [ "$borrow" = true ]; then
    case $TARGET in
    linux-x86_64-*) LENDER_TREE=linux-x86_64-v2 ;;
    *) LENDER_TREE=$TARGET ;;
    esac
    LENDER="$PWD/build/$GROUP/$LENDER_TREE/release/generated"
    if font_ready "$LENDER"; then
        set -- "-DFNL_FONT_DIR:PATH=$LENDER" "$@"
    elif font_ready "$BAKE_GEN"; then
        # The shared bake, for a job that builds trees with no release tree
        # of their own beside them.
        set -- "-DFNL_FONT_DIR:PATH=$BAKE_GEN" "$@"
    else
        set -- -DFNL_FONT_DIR:PATH= "$@"
    fi
else
    set -- -DFNL_FONT_DIR:PATH= "$@"
fi

cmake -S . -B "$DIR" "$@"
cmake --build "$DIR" -j "$JOBS"
# MoltenVK beside the macOS programs, which is what Vulkan is on a Mac
# (tools/moltenvk.c). A fetch that fails fails the build, as a pack that
# fails does.
if [ "$GROUP" = macos ]; then
    fetchtool moltenvk --into "$DIR"
fi
# The testbed and each demo packed beside its program, in a Linux release
# tree, x86-64 at each level and ARM alike (tools/linuxpack.c): an
# AppImage, a pelf AppBundle and a Flatpak bundle. Never a -dyn twin, which
# wants the shared library beside it, nor fenestal-dev, an instrument. A
# program the tree did not build -- a demo with none of its renderers in a
# smaller build -- is not packed. The runtimes are fetched and pinned, and
# a fetch or a pack that fails fails the build, as MoltenVK's does. Each
# format wants programs of the host's: a host without them packs that
# format not at all and says so, as one without zlib's headers packs no
# zip.
linux_packages() {
    lp_formats=
    lp_missing() {
        echo "build.sh: no $1, so no $2 in $DIR" >&2
    }
    if command -v mksquashfs >/dev/null 2>&1; then
        lp_formats=appimage
        if ! command -v zstd >/dev/null 2>&1; then
            lp_missing zstd AppBundles
        elif ! command -v b3sum >/dev/null 2>&1; then
            lp_missing b3sum AppBundles
        else
            lp_formats=$lp_formats,appbundle
        fi
    else
        lp_missing "mksquashfs (squashfs-tools)" "AppImages or AppBundles"
    fi
    if command -v flatpak >/dev/null 2>&1; then
        lp_formats=${lp_formats:+$lp_formats,}flatpak
    else
        lp_missing flatpak "Flatpak bundles"
    fi
    lp_pack
}
# Whether every package wanted of program $1 is there and newer than all it
# is made from: the packing takes some 18 s a tree, which a sweep that
# relinked nothing would pay for each.
lp_fresh() {
    for lp_f in $(printf '%s' "$lp_formats" | tr , ' '); do
        case $lp_f in
        appimage) lp_e=AppImage ;;
        appbundle) lp_e=sqfs.AppBundle ;;
        *) lp_e=$lp_f ;;
        esac
        lp_any=
        for lp_o in "$DIR/$1"-*".$lp_e"; do
            [ -f "$lp_o" ] || return 1
            lp_any=y
            [ -z "$(find "$DIR/$1" docs/brand/icon/linux/hicolor LICENSE \
                        THIRD_PARTY_NOTICES.md CMakeLists.txt build.sh \
                        tools/linuxpack.c tools/fetchlib.c \
                        -newer "$lp_o")" ] || return 1
        done
        [ -n "$lp_any" ] || return 1
    done
}
# The testbed and each demo the tree built, packed in $lp_formats.
lp_pack() {
    [ -n "$lp_formats" ] || return 0
    set --
    for lp_p in fenestal-testbed demos/*/; do
        lp_p=${lp_p%/}
        lp_p=${lp_p##*/}
        if [ -f "$DIR/$lp_p" ] && ! lp_fresh "$lp_p"; then
            set -- "$@" "$lp_p"
        fi
    done
    [ $# -gt 0 ] || return 0
    lp_version=$(sed -n 's/^project(fenestal VERSION \([0-9.]*\).*/\1/p' \
                 CMakeLists.txt)
    # An x86-64 tree's are named by its level, the three being the same
    # processor's.
    case $TARGET in
    linux-x86_64-*) set -- --level "${TARGET##*-}" "$@" ;;
    esac
    fetchtool linuxpack --into "$DIR" --version "$lp_version" \
        --formats "$lp_formats" --icons docs/brand/icon/linux/hicolor \
        --doc LICENSE \
        --doc THIRD_PARTY_NOTICES.md "$@"
}
# And in a FreeBSD release tree, native or cross, the same programs as pelf
# AppBundles alone, around a runtime linuxpack builds once from pelf's
# source with a pinned Go, since pelf publishes none for FreeBSD: AppImage's
# runtime and Flatpak are Linux's. The host wants mksquashfs and b3sum, as
# a Linux tree's AppBundles do, and not zstd, which only takes the Linux
# runtimes out of pelf's binary.
freebsd_packages() {
    lp_formats=
    if ! command -v mksquashfs >/dev/null 2>&1; then
        echo "build.sh: no mksquashfs (squashfs-tools)," \
             "so no AppBundles in $DIR" >&2
    elif ! command -v b3sum >/dev/null 2>&1; then
        echo "build.sh: no b3sum, so no AppBundles in $DIR" >&2
    else
        lp_formats=appbundle
    fi
    lp_pack
}
if [ "$VARIANT" = release ]; then
    case $TARGET in
    linux-*) linux_packages ;;
    freebsd-x86_64) freebsd_packages ;;
    esac
fi
layering
dist
