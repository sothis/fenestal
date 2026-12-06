#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Janos Sonntag
#
# Packs what CI uploads (.github/workflows/ci.yml), under stage/: each
# release tree as an archive for its operating system, and the source.
#
#   .github/stage.sh source      stage/fenestal-source-<commit>.zip: the
#                                build's commented source zip, renamed
#   .github/stage.sh common      stage/common: what every target's archive
#                                holds -- the public headers, the API
#                                reference, and the licence and notices the
#                                programs travel under; the source is an
#                                archive of its own
#   .github/stage.sh <tree>      stage/fenestal-<tree>-<commit>.tar.xz
#                                for linux-x86_64-v2, -v3 and -v4,
#                                linux-arm64 and freebsd-x86_64, .zip for
#                                win64-clang-ucrt, win64-gcc-ucrt,
#                                win64-msvc and macos-universal: common,
#                                the library, static and shared, in lib/,
#                                and the programs linked with the static
#                                one in bin/; the tree is build.sh's
#                                name, under build/<group>/
#
# The programs are the testbed, fenestal-dev and each demo, never a demo's
# -dyn twin, which wants the shared library beside it; on Linux, x86-64 at
# each level and ARM, the testbed and each demo are also there as an
# AppImage, a pelf AppBundle and a Flatpak bundle, on FreeBSD as a pelf
# AppBundle, and on macOS each program is an app bundle alone; build.sh
# made them all in the tree. A program the tree should have and has not
# fails the script: an archive missing one is a build that went wrong.
#
# tar for Linux, because the shared library is a file and two symlinks to
# it and the programs want their execute bit, and tar keeps both as they
# are; zip for Windows, whose programs want neither, and for macOS, made by
# ditto, which keeps both, as a Mac's downloads are. macos-universal is the
# universal tree, both processors' slices joined by build.sh, packed on a
# Mac.
set -eu
cd "$(dirname "$0")/.."

OUT=stage

COMMIT=$(printf '%.12s' "${GITHUB_SHA:-$(git rev-parse HEAD)}")

# The step's output, for the upload that follows it: a pattern would match
# one tree's archive under another's name.
said() {
    echo "stage.sh: $1"
    if [ -n "${GITHUB_OUTPUT:-}" ]; then
        echo "archive=$1" >> "$GITHUB_OUTPUT"
    fi
}

case ${1:-} in
common)
    rm -rf "$OUT/common"
    mkdir -p "$OUT/common/include"
    cp -R include/fenestal "$OUT/common/include/"
    cp -R build/api "$OUT/common/api"
    cp LICENSE THIRD_PARTY_NOTICES.md "$OUT/common/"
    exit 0 ;;
source)
    mkdir -p "$OUT"
    cp build/fenestal-commented.zip "$OUT/fenestal-source-$COMMIT.zip"
    said "$OUT/fenestal-source-$COMMIT.zip"
    exit 0 ;;
esac

TARGET=${1:?usage: .github/stage.sh source | common | <tree>}
TREE=build/${TARGET%%-*}/$TARGET/release
NAME=fenestal-$TARGET
DIR=$OUT/$NAME
EXE=
case $TARGET in
win64-*) EXE=.exe ;;
esac
if [ ! -d "$OUT/common" ]; then
    echo "stage.sh: no $OUT/common; .github/stage.sh common first" >&2
    exit 1
fi

rm -rf "$DIR"
mkdir -p "$DIR/lib" "$DIR/bin"
cp -R "$OUT/common/." "$DIR/"

# Each demo's folder names its program; none has a space in it.
DEMOS=
for d in demos/*/; do
    d=${d%/}
    DEMOS="$DEMOS ${d##*/}"
done

# ---- macOS: universal, and each program an app bundle ----------------------
# `./build.sh macos release` has already built both processors' slices,
# joined them into build/macos/macos-universal/release, and made each
# program there an app bundle beside it (tools/macpack.c): the program in
# Contents/MacOS, MoltenVK in Contents/Frameworks where it has a Vulkan
# scene, and the whole signed ad hoc by the Mac's codesign. This takes the
# bundles as they are, as the Linux packages are taken below, and zips them
# by ditto, which keeps the dylib's symlinks and the bundles' signatures. A
# bundle is packed on a Mac or not at all: one made elsewhere is not
# sealed.
if [ "$TARGET" = macos-universal ]; then
    X=$TREE
    if ! command -v ditto >/dev/null 2>&1; then
        echo "stage.sh: macos-universal is packed on a Mac: no ditto" \
             "here" >&2
        exit 1
    fi

    for f in "$X"/libfenestal.a "$X"/libfenestal*.dylib; do
        cp -P "$f" "$DIR/lib/"
    done

    for p in fenestal-testbed fenestal-dev $DEMOS; do
        if [ ! -d "$X/$p.app" ]; then
            echo "stage.sh: no $X/$p.app" >&2
            exit 1
        fi
        ditto "$X/$p.app" "$DIR/bin/$p.app"
    done

    cd "$OUT"
    rm -f "$NAME-$COMMIT.zip"
    ditto -c -k --keepParent "$NAME" "$NAME-$COMMIT.zip"
    said "$OUT/$NAME-$COMMIT.zip"
    exit 0
fi

# ---- Linux, Windows and FreeBSD ---------------------------------------------
# -P keeps the shared library's two names symlinks to the third. MSVC's
# archive and the DLL's import library are .lib, and named apart from each
# other (CMakeLists.txt).
if [ "$TARGET" = win64-msvc ]; then
    # A library a tree lacks is a failed pack, as a program is below.
    for f in libfenestal.dll fenestal.lib libfenestal-static.lib; do
        cp "$TREE/$f" "$DIR/lib/"
    done
elif [ "$TARGET" = win64-clang-ucrt ] ||
     [ "$TARGET" = win64-gcc-ucrt ]; then
    for f in libfenestal.a libfenestal.dll libfenestal.dll.a; do
        cp -P "$TREE/$f" "$DIR/lib/"
    done
else
    cp -P "$TREE/libfenestal.a" "$DIR/lib/"
    for f in "$TREE"/libfenestal.so*; do
        cp -P "$f" "$DIR/lib/"
    done
fi

for p in fenestal-testbed fenestal-dev $DEMOS; do
    cp "$TREE/$p$EXE" "$DIR/bin/"
done

# And on Linux the testbed and each demo as an AppImage, a pelf AppBundle
# and a Flatpak bundle, beside its program in bin/, as build.sh made them
# in the tree (tools/linuxpack.c), an x86-64 tree's named by its level; on
# FreeBSD as a pelf AppBundle alone.
FORMATS="AppImage sqfs.AppBundle flatpak"
case $TARGET in
linux-x86_64-*) ARCH=x86_64-${TARGET##*-} ;;
linux-arm64) ARCH=aarch64 ;;
freebsd-x86_64) ARCH=amd64 FORMATS=sqfs.AppBundle ;;
*) ARCH= ;;
esac
if [ -n "$ARCH" ]; then
    for p in fenestal-testbed $DEMOS; do
        for f in $FORMATS; do
            cp "$TREE/$p-$ARCH.$f" "$DIR/bin/"
        done
    done
fi

cd "$OUT"
case $TARGET in
win64-*)
    rm -f "$NAME-$COMMIT.zip"
    zip -qry "$NAME-$COMMIT.zip" "$NAME" ;;
*)
    tar -cJf "$NAME-$COMMIT.tar.xz" "$NAME" ;;
esac
said "$OUT/$(ls "$NAME-$COMMIT".*)"
