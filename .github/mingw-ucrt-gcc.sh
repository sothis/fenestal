#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Janos Sonntag
#
# The win64-gcc-ucrt tree's compiler on CI's Ubuntu 26.04 (.github/workflows/
# ci.yml): a mingw-w64 gcc for the Universal CRT, in /opt/mingw-w64-ucrt-gcc,
# where build.sh's find_mingw_gcc() looks.
#
#   .github/mingw-ucrt-gcc.sh [<directory>]   (/opt/mingw-w64-ucrt-gcc)
#
# FNL_DEB_CACHE names a directory the packages are kept in between runs
# (CI's cache): one there that matches its pin is taken, and what is
# downloaded is put there, so snapshot.debian.org is asked only when the
# pins change.
#
# Ubuntu has the UCRT's headers and binutils (mingw-w64-ucrt64-dev,
# binutils-mingw-w64-x86-64-ucrt, which the job installs) and no UCRT gcc.
# Debian's gcc-mingw-w64-ucrt64 is one, and is not installed: it replaces
# the base package Ubuntu's own mingw gcc is built on. It is unpacked
# instead, its prefixed binutils names linked to Ubuntu's and its target
# directory to Ubuntu's sysroot; the compiler finds both relative to
# itself. From snapshot.debian.org, which keeps a version where the
# archive drops it, each package checked against its pin.
set -eu

D=${1:-/opt/mingw-w64-ucrt-gcc}
SNAP=https://snapshot.debian.org/archive/debian/20260817T203319Z
POOL=$SNAP/pool/main/g/gcc-mingw-w64
T=x86_64-w64-mingw32ucrt

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cache=${FNL_DEB_CACHE:-}
while read -r f sha; do
    if [ -n "$cache" ] && [ -f "$cache/$f" ] &&
       echo "$sha  $cache/$f" | sha256sum -c --status -; then
        cp "$cache/$f" "$work/$f"
    else
        curl -fsSL --retry 3 --max-time 600 -o "$work/$f" "$POOL/$f"
        if [ -n "$cache" ]; then
            mkdir -p "$cache"
            cp "$work/$f" "$cache/$f"
        fi
    fi
    echo "$sha  $work/$f" | sha256sum -c -
done <<EOF
gcc-mingw-w64-ucrt64_16.2.0-1+29_amd64.deb 314b42ebd36a43d5688db359d6900327afbf2697149379f4ca07e854bb846c10
g++-mingw-w64-ucrt64_16.2.0-1+29_amd64.deb 8f68945ad4f8d692717dd1c1fe2440431b305feee46177540a3048b525d86350
gcc-mingw-w64-ucrt64-runtime_16.2.0-1+29_amd64.deb 84c5cbaf9ec3bbdbcbfbc162c8c8d9fc2ee0312b212518ccacb40f5d49e80c96
EOF

rm -rf "$D" "$work/x"
mkdir -p "$D" "$work/x"
for f in "$work"/*.deb; do
    dpkg-deb -x "$f" "$work/x"
done
mv "$work/x/usr/bin" "$work/x/usr/lib" "$D/"
for t in ar as dlltool ld ld.bfd nm objcopy objdump ranlib readelf strip \
         windres windmc; do
    ln -sfn "/usr/bin/$T-$t" "$D/bin/$T-$t"
done
ln -sfn "/usr/$T" "$D/$T"
"$D/bin/$T-gcc" --version | head -n 1
