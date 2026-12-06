#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Janos Sonntag
#
# The release windows at once -- one per backend this desktop runs: the
# Linux tree twice, told to open Wayland and X11 (FNL_BACKEND). Each is told
# its renderer (FNL_RENDERER), as a round's program is: never left to the
# library's choice.
#
#   ./run_all.sh                      both, no options
#   ./run_all.sh --frame-times        both, with that option each
#   ./run_all.sh --scale=2 --no-late-latch
#
# Every argument is passed to both, which is the point of the script: the
# comparisons worth making are the same option on both backends at the same
# moment on the same desktop and the same GPU. There is no way to give one
# window an option and another a different one, and there should not be --
# that is two terminals, and they are one command each.
#
# Which window is which: press F1 in each. The panel's Platform line names
# the pair, "Vulkan on Wayland" against "Vulkan on X11". Nothing else tells
# them apart on screen -- the caption and the WM_CLASS are the same twice
# over, and the X11 one is an XWayland client.
#
# Deliberately not a mode of build.sh, which says why in its own header:
# starting the binary is a decision rather than a build stage. So this builds
# nothing either. A missing tree is an error naming the command that would fix
# it, because a run script that quietly built first is a run script that can
# take a minute to show a window.
set -eu
cd "$(dirname "$0")"

# The harness's names for the two, which the logs are named for. Each ends
# in the renderer it is told to draw with, as FNL_RENDERER spells it.
TARGETS="wayland-vulkan x11-vulkan"
OUT=build/run

# The tree both run from: the Linux one has every backend.
BINARY=build/linux/linux-x86_64-v2/release/fenestal-testbed

if [ ! -f "$BINARY" ]; then
    echo "run_all.sh: no release binary -- ./build.sh linux-x86_64-v2" >&2
    exit 1
fi

# Nothing here checks DISPLAY or WAYLAND_DISPLAY, and that is deliberate: each
# program already fails with the better message -- it knows which backend it
# was told to open, and which renderer -- and that message lands in its log,
# which is what the report at the bottom prints for a window that did not
# survive.

mkdir -p "$OUT"

# One log per window rather than two streams into this terminal. Not
# tidiness: --frame-times writes a line a second per window, and two of them
# interleaved with no way to tell which is which describe nothing. Both
# streams go to the file, since the library logs to stderr and the startup
# inventory with it.
#
# The target and its pid are kept together as one "target:pid" word, because a
# POSIX shell has no arrays and two lists that must stay in step are two lists
# that can fall out of it.
running=
for t in $TARGETS; do
    log="$OUT/$t.log"
    FNL_BACKEND=${t%%-*} FNL_RENDERER=${t#*-} \
        "$BINARY" "$@" >"$log" 2>&1 &
    running="$running $t:$!"
    echo "run_all.sh: $t is pid $! -- $log"
done

# Ctrl-C at this terminal already reaches both: they are in this script's
# process group and the tty signals the group, not the leader. The kill is for
# the other way in -- a TERM sent to the script alone -- and every pid left in
# `running` is one the loop below has not yet reaped: each is taken out as its
# wait returns, so a pid the system has already given to something else is
# never signalled. A failure here is a window that has already gone and is not
# worth a word.
stopping=0
trap 'stopping=1
      for j in $running; do kill "${j#*:}" 2>/dev/null || true; done' INT TERM

# Wait for both rather than for the first, so closing one window leaves the
# other alone -- which is the whole reason to start them together.
rc=0
for j in $running; do
    t=${j%%:*}
    # After a signal, a child that takes no TERM must not hang the wait: a
    # watchdog kills it after a grace, and is killed the moment the child is
    # reaped, so it can only fall on the pid before that -- and while the
    # child is unreaped its pid is not the system's to reuse. Armed only
    # while stopping: a child running normally is waited for as long as it
    # runs.
    dog=""
    if [ "$stopping" -ne 0 ]; then
        ( sleep 5; kill -9 "${j#*:}" 2>/dev/null ) >/dev/null 2>&1 &
        dog=$!
    fi
    status=0
    wait "${j#*:}" || status=$?
    if [ "$stopping" -ne 0 ]; then
        # A trapped signal ends `wait` at once without reaping the child:
        # wait again, under the dog (armed now if the signal came during the
        # first), so the child is reaped or killed before its pid is dropped.
        if [ -z "$dog" ]; then
            ( sleep 5; kill -9 "${j#*:}" 2>/dev/null ) >/dev/null 2>&1 &
            dog=$!
        fi
        wait "${j#*:}" 2>/dev/null || true
    fi
    if [ -n "$dog" ]; then
        kill "$dog" 2>/dev/null || true
    fi
    remaining=""
    for k in $running; do
        [ "$k" = "$j" ] || remaining="$remaining $k"
    done
    running=$remaining
    if [ "$stopping" -eq 0 ] && [ "$status" -ne 0 ]; then
        rc=1
        echo "run_all.sh: $t exited $status, and its log ends:" >&2
        tail -n 10 "$OUT/$t.log" >&2 || true
    fi
done
exit "$rc"
