#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Janos Sonntag
#
# The compiler launcher of the analyser tree clang builds (build.sh's
# analyzer variant on win64-clang-ucrt): each C file through the Clang Static
# Analyzer, its findings errors, and then compiled as it was given.
#
#   analyze-cc.sh <compiler> <arguments...>
#
# gcc's -fanalyzer is a flag on the compile, which writes the object as
# well; clang's --analyze writes a report and no object, so it is a run of
# its own before the compile, with the same arguments. Those include the
# object's -o, where the analysis writes nothing with its findings on
# stderr, and the compile then writes the object over it; and -c, which the
# analysis does not use, hence -Wno-unused-command-line-argument beside a
# -Werror.
#
# The checkers are clang's default set but unix.Stream, whose findings are
# the tree's reading loop -- fread() until it returns 0 -- which reads once
# more at the end of the file, where C's fread() returns 0 and does nothing
# else: correct, and the idiom of a dozen files.
set -eu
"$@" --analyze --analyzer-output text -Xclang -analyzer-werror \
    -Xclang -analyzer-disable-checker -Xclang unix.Stream \
    -Wno-unused-command-line-argument
exec "$@"
