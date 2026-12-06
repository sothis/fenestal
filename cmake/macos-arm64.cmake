# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Janos Sonntag
#
# Cross-compile the library and the examples for macOS on Apple's own
# processors, on Linux: cmake/macos-x86_64.cmake with the architecture
# changed, and nothing else.
#
#   ./build.sh bake                  # the font, where no build has made it
#   ./build.sh macos                 # builds both slices and joins them;
#                                    # this is the arm64 slice, spelled out:
#
#   cmake -S . -B build/macos/macos-arm64/release \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/macos-arm64.cmake \
#         -DFNL_MACOS_SDK=$(build/<group>/<tree>/<variant>/macos_sdk --path) \
#         -DFNL_GENERATED_DIR=$PWD/build/bake/generated
#   cmake --build build/macos/macos-arm64/release -j
#
# CMake's probe projects read this file again, so the architecture is set
# here and not passed: a -D would reach the main project alone.

set(FNL_MACOS_ARCH arm64)
include(${CMAKE_CURRENT_LIST_DIR}/macos-x86_64.cmake)
