# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Janos Sonntag

cmake_minimum_required(VERSION 3.18)

# gcc unless told otherwise, and before project() because that is when the
# compiler is detected. CC is checked by hand: it is only consulted during
# project(), so an unguarded default would shadow `CC=clang cmake ...`.
# Windows is left to CMake's own default, which is MSVC there; FreeBSD has
# clang in its base system and gcc only as a port.
if(NOT DEFINED CMAKE_C_COMPILER AND NOT DEFINED ENV{CC})
    if(CMAKE_HOST_SYSTEM_NAME STREQUAL "FreeBSD")
        set(CMAKE_C_COMPILER clang)
    elseif(NOT CMAKE_HOST_WIN32)
        set(CMAKE_C_COMPILER gcc)
    endif()
endif()

# ASM is for the generated .incbin stubs that carry the font blob and the
# licence text into .rodata. MSVC has no assembler that takes them and
# embeds the same blobs as generated C arrays instead (tools/bin2c.c), so
# the language is enabled only where an assembler is what makes them.
project(fenestal VERSION 1.2.0 LANGUAGES C)
if(NOT MSVC)
    enable_language(ASM)
endif()
# And on macOS Objective-C, for the two directories that speak to AppKit and
# Metal (src/backend/cocoa/, src/renderer/metal/) and the GameController
# reader (src/pad/gamecontroller.m), which have no C interface. Nothing else in
# the tree is Objective-C.
if(APPLE)
    enable_language(OBJC)
    set(CMAKE_OBJC_STANDARD 11)
    set(CMAKE_OBJC_STANDARD_REQUIRED ON)
endif()

# The ARM Linux cross build's Wayland, xcb and Vulkan headers are the host's
# (DESIGN *Cross-compiling for ARM Linux*), and CMake passes /usr/include
# with -isystem, ahead of the target's own glibc. Ubuntu's cross gcc searches
# /usr/include after its glibc, so the order costs nothing there; Arch's does
# not search it at all, and <stdint.h> would come from the host's. Find the
# host's headers after the target's instead, as Ubuntu's order does.
if(CMAKE_CROSSCOMPILING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND CMAKE_C_IMPLICIT_INCLUDE_DIRECTORIES /usr/include)
    list(APPEND CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES /usr/include)
    add_compile_options(-idirafter /usr/include)
endif()

# Every Windows target of this directory and below -- the demos too, when
# this tree adds them; a demo configured on its own compiles its own
# sources without them, and none needs them. Here and not as the
# toolchain file's CMAKE_C_FLAGS_INIT, which a -DCMAKE_C_FLAGS replaces
# (build.sh's checker trees pass one). A cross Windows tree builds no host
# tool; a native one builds them for Windows and runs them there.
#
#   _WIN32_WINNT / WINVER  Windows 10. SetProcessDpiAwarenessContext and
#                          GetDpiForWindow arrive in 1607 and mingw's headers
#                          hide them behind this.
#   __USE_MINGW_ANSI_STDIO mingw's own printf and not the C runtime's, which
#                          on msvcrt predates C99 and prints %zu as "zu".
#                          mingw's alone: MSVC's UCRT is C99's already, and
#                          the macro means nothing to it. It must precede
#                          <stdio.h>, which a -D does.
if(WIN32)
    add_compile_definitions(_WIN32_WINNT=0x0A00 WINVER=0x0A00)
    if(MINGW)
        add_compile_definitions(__USE_MINGW_ANSI_STDIO=1)
    endif()
endif()
# The mingw tree links the Universal CRT, whose printf is C99's, and not
# msvcrt.dll: a compiler configured for it ships mingw-w64's headers for the
# UCRT, whose _mingw.h says so (or names the runtime's version). That is the
# header's to say and not a builtin macro's, so the probe includes it.
# build.sh refuses one that does not; this catches a cmake run that did not
# come through build.sh.
if(MINGW AND NOT MSVC)
    include(CheckCSourceCompiles)
    check_c_source_compiles("
        #include <_mingw.h>
        #if !defined(_UCRT) && \
            !(defined(__MSVCRT_VERSION__) && __MSVCRT_VERSION__ >= 0xE00)
        #error not the Universal CRT
        #endif
        int main(void) { return 0; }" FNL_MINGW_UCRT)
    if(NOT FNL_MINGW_UCRT)
        message(FATAL_ERROR
            "this mingw-w64 compiler targets msvcrt, and the tree links "
            "the Universal CRT: use a UCRT gcc (MSYS2's UCRT64, Arch's "
            "mingw-w64-gcc) for win64-gcc-ucrt, llvm-mingw's UCRT release "
            "for win64-clang-ucrt, or FNL_MINGW_PREFIX")
    endif()
endif()

# The version is said twice, here for the shared object's name and in
# fenestal.h for a caller's FNL_VERSION, and the two must not disagree.
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/include/fenestal/fenestal.h _ver
     REGEX "^#define FNL_VERSION_(MAJOR|MINOR|PATCH) ")
string(REGEX REPLACE ".*MAJOR ([0-9]+).*MINOR ([0-9]+).*PATCH ([0-9]+).*"
       "\\1.\\2.\\3" _hver "${_ver}")
if(NOT _hver STREQUAL PROJECT_VERSION)
    message(FATAL_ERROR "fenestal.h says ${_hver} and CMakeLists.txt says "
                        "${PROJECT_VERSION}; change both together")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
# MSVC has C11 from VS 16.8 (19.28); CMake passes the switch itself only from
# 3.21, and the tree configures from 3.18. Said here so a 3.18 configure is
# C11 too, which every _Static_assert in it needs. C's alone: a resource
# script (the programs' icon) is compiled with the same options, and rc and
# llvm-rc refuse them.
if(MSVC)
    add_compile_options($<$<COMPILE_LANGUAGE:C>:/std:c11>)
    # The testbed, the harness's pace mode and two examples keep state in C11
    # atomics, which MSVC takes only behind this switch, from 19.35, and a
    # pointer's from 19.38: the floor (DESIGN *Building Windows with MSVC*).
    # The library itself uses compiler.h's _Interlocked* shim and needs
    # nothing. clang's MSVC front end has them already and does not know the
    # switch.
    if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
        add_compile_options($<$<COMPILE_LANGUAGE:C>:/experimental:c11atomics>)
    endif()
endif()

# The default build type, whether the fixtures are built and whether the
# demos are added are a project's to decide and not a dependency's.
# Compared by hand because PROJECT_IS_TOP_LEVEL is CMake 3.21.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(FNL_IS_TOP_LEVEL TRUE)
else()
    set(FNL_IS_TOP_LEVEL FALSE)
endif()

# The runtime (MSVC). Visual C++'s own (vcruntime) is linked statically and the
# Universal CRT, which is a part of Windows, by its DLLs: VCRUNTIME140.dll
# is the redistributable's, and nothing built here asks a machine for it.
# /MT is both static; naming the one library in the other's place is the
# split Microsoft documents as the hybrid CRT. In a tree of its own it is
# every program's, the demos' too; below another project only the DLL's
# (fenestal_shared), the programs being that project's. A Debug tree by
# cl.exe has the debug runtime, the cross one none (its toolchain file).
if(MSVC)
    set(_rt_d "$<$<CONFIG:Debug>:Debug>")
    set(_rt_l "$<$<CONFIG:Debug>:d>")
    if(CMAKE_CROSSCOMPILING)
        set(_rt_d "")
        set(_rt_l "")
    endif()
    set(FNL_MSVC_RUNTIME "MultiThreaded${_rt_d}")
    set(FNL_MSVC_RUNTIME_LINK /NODEFAULTLIB:libucrt${_rt_l}.lib
                              /DEFAULTLIB:ucrt${_rt_l}.lib)
    set(FNL_MSVC_RUNTIME_LIBS /DEFAULTLIB:libcmt${_rt_l}.lib
                              /DEFAULTLIB:oldnames.lib)
    if(FNL_IS_TOP_LEVEL)
        if(NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
            set(CMAKE_MSVC_RUNTIME_LIBRARY "${FNL_MSVC_RUNTIME}")
        endif()
        add_link_options(${FNL_MSVC_RUNTIME_LINK})
    endif()
endif()

# ---- Backends and renderers ----------------------------------------------
# A backend is the window system (Wayland, X11, KMS, Win32, Cocoa), a
# renderer the graphics API (Vulkan, Direct3D 12, Metal), and a
# platform one of each, such as Vulkan on X11. A build has every backend
# and every renderer its system has, the platform chosen at fnl_init():
# DESIGN *One build per operating system*.
#
# A setting a caller may name: with -D, in the cache, or by a plain set()
# before the add_subdirectory() that brings this file in, which
# set(... CACHE ...) alone would drop at a tree's first configure and honour
# from its second (CMP0126 is newer than this file's minimum). The plain
# value goes into the cache, which fnl_add_shaders() reads.
macro(fnl_setting name type default doc)
    if(DEFINED ${name} AND NOT DEFINED CACHE{${name}})
        set(_fnl_given "${${name}}")
        set(${name} "${_fnl_given}" CACHE ${type} "${doc}")
    else()
        set(${name} "${default}" CACHE ${type} "${doc}")
    endif()
endmacro()

# The names these options had are refused rather than read: a tree
# configured with one of them, left at its old default, has it dropped
# from the cache, and any other value is an error naming the new option.
foreach(_old_new FNL_PLATFORM:FNL_BACKEND:linux FNL_GPU:FNL_RENDERER:all)
    string(REPLACE ":" ";" _on "${_old_new}")
    list(GET _on 0 _old)
    list(GET _on 1 _new)
    list(GET _on 2 _default)
    if(DEFINED CACHE{${_old}})
        if(NOT "$CACHE{${_old}}" STREQUAL _default)
            message(FATAL_ERROR "${_old} is ${_new} now: -D${_new}="
                                "$CACHE{${_old}}")
        endif()
        unset(${_old} CACHE)
    endif()
endforeach()

# Linux and FreeBSD have three backends -- two window servers and none, the
# bare display (kms) -- and a build has all three by default (linux, or
# freebsd on that system), the one to open chosen from the session's
# environment. A single name builds that one alone, for a consumer that
# wants the smaller library and the shorter link line. Windows and macOS
# have one each: the cache is forced to that one, so a -DFNL_BACKEND=x11
# there builds the system's own and every reader of the cache agrees with
# what was built.
#
# FNL_BACKENDS is the list the rest of this file reads. Its order is not
# the order they are tried in, which is backend.h's (FNL_BACKENDS(X)).
if(CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
    set(_fnl_backend_default freebsd)
    set(_fnl_backend_says "freebsd, wayland, x11 or kms")
else()
    set(_fnl_backend_default linux)
    set(_fnl_backend_says "linux, wayland, x11 or kms")
endif()
fnl_setting(FNL_BACKEND STRING "${_fnl_backend_default}"
            "Backend: ${_fnl_backend_says}, win32 or cocoa")
set_property(CACHE FNL_BACKEND PROPERTY STRINGS linux freebsd wayland x11 kms
             win32 cocoa)
if(WIN32)
    # Forced in the cache as well as here: a normal variable alone would
    # leave the cache saying 'linux' (the default every target starts with)
    # while the build made win32, and a consumer reading the cache would see
    # a backend this tree does not have.
    set(FNL_BACKEND win32 CACHE STRING "Backend: win32" FORCE)
elseif(APPLE)
    set(FNL_BACKEND cocoa CACHE STRING "Backend: cocoa" FORCE)
elseif(CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
    if(NOT FNL_BACKEND MATCHES "^(freebsd|wayland|x11|kms)$")
        message(FATAL_ERROR
            "FNL_BACKEND is '${FNL_BACKEND}'; this target takes "
            "freebsd, wayland, x11 or kms")
    endif()
elseif(NOT FNL_BACKEND MATCHES "^(linux|wayland|x11|kms)$")
    message(FATAL_ERROR
        "FNL_BACKEND is '${FNL_BACKEND}'; this target takes linux, "
        "wayland, x11 or kms")
endif()
if(FNL_BACKEND STREQUAL linux OR FNL_BACKEND STREQUAL freebsd)
    set(FNL_BACKENDS wayland x11 kms)
else()
    set(FNL_BACKENDS ${FNL_BACKEND})
endif()
message(STATUS "Fenestal backends: ${FNL_BACKENDS}")

# The renderers a system has, in the order fnl_init() tries them (the
# code's order is renderer.h's, FNL_RENDERERS(X)): Windows Direct3D 12 and
# Vulkan; macOS Metal and Vulkan on MoltenVK; Linux Vulkan.
# FNL_RENDERER names one of them, or `all` for every one, the default. A
# cache variable all the same: it is what a consumer names to ask for a
# renderer, and asking for one this system lacks is refused here and not
# at the link.
#
# Windows draws with Direct3D 12, on WARP where there is no driver, and
# with Vulkan.
if(FNL_BACKEND STREQUAL win32)
    set(_fnl_system_renderers d3d12 vulkan)
elseif(FNL_BACKEND STREQUAL cocoa)
    set(_fnl_system_renderers metal vulkan)
else()
    set(_fnl_system_renderers vulkan)
endif()
fnl_setting(FNL_RENDERER STRING all
            "Renderer: all (every one this system has), vulkan, d3d12 or metal")
set_property(CACHE FNL_RENDERER PROPERTY STRINGS all vulkan d3d12 metal)
# FNL_RENDERERS is the list the rest of this file reads, and in the cache so
# that a consumer's directory, which added this one, can read it too: its
# scenes are one per renderer.
if(FNL_RENDERER STREQUAL all)
    set(FNL_RENDERERS "${_fnl_system_renderers}" CACHE INTERNAL
        "The build's renderers")
elseif(FNL_RENDERER IN_LIST _fnl_system_renderers)
    set(FNL_RENDERERS "${FNL_RENDERER}" CACHE INTERNAL
        "The build's renderers")
else()
    string(REPLACE ";" ", " _have "${_fnl_system_renderers}")
    message(FATAL_ERROR
        "FNL_RENDERER is '${FNL_RENDERER}'; FNL_BACKEND=${FNL_BACKEND} "
        "takes all or one of ${_have}")
endif()
list(LENGTH FNL_RENDERERS FNL_RENDERER_COUNT)
message(STATUS "Fenestal renderers: ${FNL_RENDERERS}")

# tools/mkfont links FreeType and runs during the build. A cross build cannot
# run it, and a checker tree beside a release tree of its own target need not:
# the bake is the same bytes. Either takes the four baked files from another
# tree's generated directory instead.
#
# Two variables because they say two things. FNL_GENERATED_DIR is the cross
# build's, and also means no host tool runs here at all. FNL_FONT_DIR lends
# the font and nothing else, so verifykeymap still builds and runs.
fnl_setting(FNL_GENERATED_DIR PATH ""
            "A host build's generated directory, for a cross build")
fnl_setting(FNL_FONT_DIR PATH ""
            "Another tree's generated directory, to take the baked font from")
# A consumer that adds this tree for a cross build need name none where this
# checkout has baked: the shared bake (`./build.sh bake`), else the baseline
# tree's, each taken as build.sh's font_ready() takes it -- whole, verified
# since it was baked, and baked since its sources last changed. Found again
# at every configure and not cached, so a bake made later is taken.
if(CMAKE_CROSSCOMPILING AND NOT FNL_GENERATED_DIR)
    set(_b ${CMAKE_CURRENT_SOURCE_DIR}/build)
    set(_s ${CMAKE_CURRENT_SOURCE_DIR})
    foreach(_g ${_b}/bake/generated
            ${_b}/linux/linux-x86_64-v2/release/generated)
        set(_whole TRUE)
        foreach(_f font_data.h font_metrics.h font_atlas.bin font_cells.bin
                font_verified.stamp)
            if(NOT EXISTS ${_g}/${_f})
                set(_whole FALSE)
            endif()
        endforeach()
        if(_whole)
            foreach(_f ${_g}/font_atlas.bin ${_s}/tools/verifyfont.c)
                if(NOT ${_g}/font_verified.stamp IS_NEWER_THAN ${_f})
                    set(_whole FALSE)
                endif()
            endforeach()
            foreach(_f tools/mkfont.c tools/font_charset.h tools/font_codec.h
                    tools/font_raster.h fonts/ubuntu/UbuntuSans-Regular.ttf
                    fonts/ubuntu/UbuntuSansMono-Regular.ttf)
                if(NOT ${_g}/font_atlas.bin IS_NEWER_THAN ${_s}/${_f})
                    set(_whole FALSE)
                endif()
            endforeach()
        endif()
        if(_whole)
            set(FNL_GENERATED_DIR ${_g})
            message(STATUS "the font: baked in ${_g}")
            break()
        endif()
    endforeach()
endif()
if(CMAKE_CROSSCOMPILING AND NOT FNL_GENERATED_DIR)
    message(FATAL_ERROR
        "Cross-compiling needs -DFNL_GENERATED_DIR=<host build>/generated, "
        "because tools/mkfont must run on the build machine. Configure and "
        "build for the host first, then point at its generated directory -- "
        "build.sh does this for you, and names the tree it expects.")
endif()
if(FNL_FONT_DIR)
    set(FNL_FONT_FROM "${FNL_FONT_DIR}")
else()
    set(FNL_FONT_FROM "${FNL_GENERATED_DIR}")
endif()
if(FNL_FONT_FROM)
    # The .incbin stub below names these files, so the path has to be whole.
    get_filename_component(FNL_FONT_FROM "${FNL_FONT_FROM}" ABSOLUTE)
endif()

# ---- Build configuration / optimization -----------------------------------
# An empty CMAKE_BUILD_TYPE means no -O flag at all, so Release is the default
# for a single-config generator. FORCEd only when nothing was chosen.
get_property(_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(FNL_IS_TOP_LEVEL AND NOT _multi_config AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS
                 Debug Release RelWithDebInfo MinSizeRel)
    message(STATUS
        "No CMAKE_BUILD_TYPE set; defaulting to Release (-O3 -DNDEBUG)")
endif()
# Release is -O3 everywhere gcc and clang build it, and clang-cl is clang:
# its /O2 is clang's -O2, so -O3 is asked for behind /clang:, after it, where
# the later one wins. cl itself has nothing above /O2.
if(MSVC AND CMAKE_C_COMPILER_ID STREQUAL "Clang" AND
   NOT CMAKE_C_FLAGS_RELEASE MATCHES "/clang:-O3")
    string(APPEND CMAKE_C_FLAGS_RELEASE " /clang:-O3")
endif()

# The instruction set the library is compiled for. Empty FNL_ARCH is the
# processor's baseline, the oldest the project runs on, so that a binary
# runs on every machine it is driven on: x86-64-v2 on x86-64 --
# SSE4.2 and POPCNT, every CPU since about 2009, this project's Sandy Bridge
# desktop included -- and on 64-bit ARM the Raspberry Pi 4's Cortex-A72,
# armv8-a with CRC and no crypto extension, tuned for that core. A Mac's
# ARM slice keeps Apple's own, the M1, which every such Mac is. A value is
# the -march for a newer baseline (x86-64-v3, armv8.2-a+...), FNL_TUNE the
# -mtune beside it, and "none" the compiler's default. FNL_NATIVE_ARCH=ON
# is the machine doing the build (-march=native), whose binary may not run
# on an older CPU; nor may one linked where the C library is itself compiled
# for a newer level, whatever is named here. DESIGN *Building* has that, and
# what the choice measured.
option(FNL_NATIVE_ARCH "Optimize for the host CPU (-march=native)" OFF)
fnl_setting(FNL_ARCH STRING ""
    "-march for the library when FNL_NATIVE_ARCH is off: empty for the \
processor's baseline, none for the compiler's default")
fnl_setting(FNL_TUNE STRING ""
    "-mtune beside FNL_ARCH: empty for the baseline's (cortex-a72 on 64-bit \
ARM, none on x86-64)")

# -DFNL_VERIFY_FONT=OFF skips the check on the bake; see verifyfont below.
option(FNL_VERIFY_FONT "Check the baked font atlases against FreeType" ON)

# -DFNL_DEV_TOOLS=OFF leaves out what a finished program has no use for: the
# MCP port (src/core/mcp_none.c stands in for mcp.c) and the environment
# variables read with dev_env() (core/app.h). The API is the same.
option(FNL_DEV_TOOLS "The MCP port and the development variables" ON)

# Link-time optimisation, where supported. The check is an LTO try-compile and
# build.sh configures on every invocation, so the answer is cached -- keyed on
# the compiler, so CC=clang or a new gcc asks again. A change to CMAKE_C_FLAGS
# alone does not; delete FNL_IPO_KEY from the cache for that.
set(_ipo_key "${CMAKE_C_COMPILER}|${CMAKE_C_COMPILER_VERSION}")
if(NOT DEFINED FNL_IPO_OK OR NOT "${FNL_IPO_KEY}" STREQUAL "${_ipo_key}")
    include(CheckIPOSupported)
    if(MINGW AND CMAKE_C_COMPILER_ID MATCHES "Clang")
        # lld's MinGW driver has no -r, so the archive's partial link is
        # binutils' ld, which cannot run LLVM's LTO; and clang's MinGW
        # target takes no -ffat-lto-objects, so a slim LTO object would
        # leave that link no machine code. This target has no LTO.
        set(_ipo_ok FALSE)
        set(_ipo_msg "clang's MinGW target has no LTO (binutils' ld)")
    else()
        check_ipo_supported(RESULT _ipo_ok OUTPUT _ipo_msg)
    endif()
    set(FNL_IPO_OK "${_ipo_ok}" CACHE INTERNAL "Whether LTO is available")
    set(FNL_IPO_MSG "${_ipo_msg}" CACHE INTERNAL "Why LTO is unavailable")
    set(FNL_IPO_KEY "${_ipo_key}" CACHE INTERNAL "Compiler FNL_IPO_OK is for")
endif()

include(CheckCCompilerFlag)

# __FILE__ reaches the binary through the VKR macro, and with it the directory
# this tree was built in. The macro only: debug info keeps its real paths, so
# a debugger still finds the sources without being told where they are. MSVC
# ignores an unknown option with a warning, which a flag probe counts as
# success, so its probes are not asked.
# Probed only where a probe means something: a normal variable set before a
# check_* call shadows what the probe caches, so the feature would read FALSE
# whatever the compiler took.
set(FNL_PREFIX_MAP)
if(NOT MSVC)
    check_c_compiler_flag("-fmacro-prefix-map=/a=/b" FNL_HAS_MACRO_PREFIX_MAP)
else()
    set(FNL_HAS_MACRO_PREFIX_MAP FALSE)
    # cl.exe has no such option; clang-cl hands one on to clang.
    if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
        set(FNL_PREFIX_MAP
            "/clang:-fmacro-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}/=")
    endif()
endif()
if(FNL_HAS_MACRO_PREFIX_MAP)
    set(FNL_PREFIX_MAP "-fmacro-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}/=")
endif()

# An imported target is visible in the directory that made it and below, not
# above -- so as a subdirectory, the consumer's target would inherit one
# through fenestal_static and be unable to see it. Each dependency handed on
# (Threads::Threads) is therefore made GLOBAL, but only when this file is
# what created it: CMake refuses to promote a target from another directory,
# and a consumer that already found the package has it in scope anyway.
macro(fnl_find_global package target)
    if(TARGET ${target})
        find_package(${package} REQUIRED)
    else()
        find_package(${package} REQUIRED)
        set_target_properties(${target} PROPERTIES IMPORTED_GLOBAL TRUE)
    endif()
endmacro()

# The library opens the Vulkan loader at run time (src/renderer/vulkan/
# vk_load.c) and links none, so that a machine without one still runs the
# program with another renderer; Vulkan::Vulkan is its headers. A caller's
# Vulkan scene needs no loader either: FnlVulkanGpu hands out the one the
# library opened, and the examples' scenes ask it for every entry. A caller
# may still link the loader, and in a cross tree what it links is made below.
#
# Cross-compiling there is no Vulkan to find: on Windows the loader ships as
# vulkan-1.dll with the driver, on a Mac Vulkan is MoltenVK, shipped beside
# the program (tools/moltenvk.c), on ARM Linux the loader is the Pi's own,
# and no sysroot has a library to link it by. Both halves are made here.
#
#   the headers  are the host's, symlinked into a staging directory. A plain
#                -I/usr/include would put glibc's headers ahead of the
#                target's.
#   the library  is synthesised from a list of every vk* identifier in the
#                sources, so it cannot go stale: a .def that dlltool makes an
#                import library of on Windows, on macOS a text stub (.tbd)
#                of libMoltenVK.dylib, which ld64.lld links against as it
#                links the SDK's own, and on Linux a shared object of empty
#                functions named libvulkan.so.1. A name the loader does not
#                export costs nothing unless referenced.
#
# FNL_HOST_INCLUDE is where the host's headers are looked for: /usr/include
# on a Linux build machine. A Mac has none there, so a Mac building the
# macOS tree names the ones it fetched -- Homebrew's vulkan-headers in
# .github/workflows/ci.yml.
fnl_setting(FNL_HOST_INCLUDE PATH /usr/include
            "The build machine's headers, for a cross tree's Vulkan ones")
if(NOT vulkan IN_LIST FNL_RENDERERS)
    # Neither the loader nor its headers: Direct3D 12's runtime is d3d12 and
    # dxgi, which mingw-w64 has, and Metal's is the SDK's framework.
elseif(CMAKE_CROSSCOMPILING)
    find_path(FNL_VULKAN_INCLUDE_DIR vulkan/vulkan.h
              PATHS ${FNL_HOST_INCLUDE} NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    set(_vkstage ${CMAKE_CURRENT_BINARY_DIR}/vulkan-include)
    file(MAKE_DIRECTORY ${_vkstage})
    foreach(_d vulkan vk_video)
        if(EXISTS ${FNL_VULKAN_INCLUDE_DIR}/${_d})
            file(CREATE_LINK ${FNL_VULKAN_INCLUDE_DIR}/${_d} ${_vkstage}/${_d}
                 SYMBOLIC)
        endif()
    endforeach()

    # The library's sources, the testbed's, the snippets' and the demos',
    # which a consumer copies: one that links this rather than asking
    # FnlVulkanGpu for its entries finds theirs in it. GLOB_RECURSE because
    # the sources are nested; the count check below is what says so if this
    # ever matches nothing.
    #
    # FNL_VULKAN_SCAN is the same for a consumer, whose program calls entry
    # points this tree never names: globs, as a CMake list, set before the
    # add_subdirectory() that brings this file in.
    fnl_setting(FNL_VULKAN_SCAN STRING ""
                "Globs of consumer sources to scan for Vulkan entry points")
    file(GLOB_RECURSE _vk_srcs
         ${CMAKE_CURRENT_SOURCE_DIR}/src/*.c
         ${CMAKE_CURRENT_SOURCE_DIR}/examples/*.c
         ${CMAKE_CURRENT_SOURCE_DIR}/testbed/*.c
         ${CMAKE_CURRENT_SOURCE_DIR}/demos/*.c
         ${FNL_VULKAN_SCAN})
    set(_vk_syms "")
    foreach(_f ${_vk_srcs})
        file(STRINGS ${_f} _lines REGEX "vk[A-Z][A-Za-z0-9]*")
        foreach(_l ${_lines})
            string(REGEX MATCHALL "vk[A-Z][A-Za-z0-9]*" _m "${_l}")
            list(APPEND _vk_syms ${_m})
        endforeach()
    endforeach()
    list(REMOVE_DUPLICATES _vk_syms)
    list(SORT _vk_syms)
    list(LENGTH _vk_syms _n)
    if(_n LESS 20)
        message(FATAL_ERROR
            "only ${_n} Vulkan entry points found in the sources -- the glob "
            "above is not matching them. A library built from that links, "
            "and fails at the first call.")
    endif()

    if(WIN32)
        set(_def "LIBRARY vulkan-1.dll\nEXPORTS\n")
        foreach(_sym ${_vk_syms})
            string(APPEND _def "    ${_sym}\n")
        endforeach()
        file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/vulkan-1.def "${_def}")
        # llvm-dlltool defaults to i386, which is no machine for this tree's
        # import library; GNU dlltool in the mingw tree is target-prefixed
        # and needs nothing said.
        set(_dlltool_m)
        if(CMAKE_DLLTOOL MATCHES "llvm-dlltool")
            set(_dlltool_m -m i386:x86-64)
        endif()
        execute_process(
            COMMAND ${CMAKE_DLLTOOL} ${_dlltool_m}
                    -d ${CMAKE_CURRENT_BINARY_DIR}/vulkan-1.def
                    -l ${CMAKE_CURRENT_BINARY_DIR}/libvulkan-1.a
            RESULT_VARIABLE _dlltool_rc)
        if(NOT _dlltool_rc EQUAL 0)
            message(FATAL_ERROR
                "dlltool could not build the Vulkan import library")
        endif()
        message(STATUS "Synthesised libvulkan-1.a from ${_n} entry points")
        add_library(Vulkan::Vulkan STATIC IMPORTED GLOBAL)
        set_target_properties(Vulkan::Vulkan PROPERTIES
            IMPORTED_LOCATION ${CMAKE_CURRENT_BINARY_DIR}/libvulkan-1.a
            INTERFACE_INCLUDE_DIRECTORIES ${_vkstage})
    elseif(NOT APPLE)
        # The loader's soname, so a program records libvulkan.so.1 and the
        # machine's loader answers it. The toolchain file turns off the
        # build RPATH, or the stub's directory would be named in every
        # program.
        set(_stub_c "")
        foreach(_sym ${_vk_syms})
            string(APPEND _stub_c "void ${_sym}(void) {}\n")
        endforeach()
        set(_stubdir ${CMAKE_CURRENT_BINARY_DIR}/vulkan-stub)
        file(MAKE_DIRECTORY ${_stubdir})
        file(WRITE ${_stubdir}/vulkan.c.in "${_stub_c}")
        execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        ${_stubdir}/vulkan.c.in ${_stubdir}/vulkan.c)
        # execute_process gets none of what CMake adds to a link: the target,
        # the sysroot and the linker a cross toolchain file chose are said
        # here, or this machine's linker would make a stub for this machine.
        set(_stub_x)
        if(CMAKE_C_COMPILER_TARGET)
            list(APPEND _stub_x --target=${CMAKE_C_COMPILER_TARGET})
        endif()
        if(CMAKE_SYSROOT)
            list(APPEND _stub_x --sysroot=${CMAKE_SYSROOT})
        endif()
        separate_arguments(_stub_ld UNIX_COMMAND "${CMAKE_EXE_LINKER_FLAGS}")
        execute_process(
            COMMAND ${CMAKE_C_COMPILER} ${_stub_x} ${_stub_ld}
                    -shared -fPIC -nostdlib
                    -Wl,-soname,libvulkan.so.1
                    -o ${_stubdir}/libvulkan.so ${_stubdir}/vulkan.c
            RESULT_VARIABLE _stub_rc)
        if(NOT _stub_rc EQUAL 0)
            message(FATAL_ERROR "could not build the Vulkan loader's stub")
        endif()
        message(STATUS "Synthesised libvulkan.so from ${_n} entry points")
        add_library(Vulkan::Vulkan SHARED IMPORTED GLOBAL)
        set_target_properties(Vulkan::Vulkan PROPERTIES
            IMPORTED_LOCATION ${_stubdir}/libvulkan.so
            IMPORTED_SONAME libvulkan.so.1
            INTERFACE_INCLUDE_DIRECTORIES ${_vkstage})
    else()
        # Mach-O's names carry a leading underscore. MoltenVK is linked
        # directly, with no loader between (tools/moltenvk.c says why), and
        # found beside the program (@rpath, set to the program's own
        # directory), where build.sh puts it, or in an app bundle's
        # Frameworks, where an application's dylibs go.
        set(_syms "")
        foreach(_sym ${_vk_syms})
            if(_syms)
                string(APPEND _syms ", ")
            endif()
            string(APPEND _syms "_${_sym}")
        endforeach()
        set(_tbd ${CMAKE_CURRENT_BINARY_DIR}/libMoltenVK.tbd)
        file(WRITE ${_tbd}.in "--- !tapi-tbd
tbd-version:     4
targets:         [ x86_64-macos, arm64-macos ]
install-name:    '@rpath/libMoltenVK.dylib'
current-version: 1
compatibility-version: 1
exports:
  - targets:     [ x86_64-macos, arm64-macos ]
    symbols:     [ ${_syms} ]
...
")
        execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        ${_tbd}.in ${_tbd})
        message(STATUS "Synthesised libMoltenVK.tbd from ${_n} entry points")
        add_library(Vulkan::Vulkan UNKNOWN IMPORTED GLOBAL)
        set(_rpaths "-Wl,-rpath,@executable_path"
                    "-Wl,-rpath,@executable_path/../Frameworks")
        set_target_properties(Vulkan::Vulkan PROPERTIES
            IMPORTED_LOCATION ${_tbd}
            INTERFACE_INCLUDE_DIRECTORIES ${_vkstage}
            INTERFACE_LINK_OPTIONS "${_rpaths}")
    endif()
else()
    # The loader is opened at run time and never linked (vulkan/vk_load.c),
    # so the headers are all a tree needs. A native find that has them and no
    # library -- MSYS2's vulkan-headers with no .lib -- still builds; the
    # header-only target is otherwise the same seam.
    find_package(Vulkan QUIET)
    if(NOT TARGET Vulkan::Vulkan)
        find_path(FNL_VULKAN_INCLUDE_DIR vulkan/vulkan.h
                  HINTS ${Vulkan_INCLUDE_DIR} REQUIRED)
        add_library(Vulkan::Vulkan INTERFACE IMPORTED GLOBAL)
        set_target_properties(Vulkan::Vulkan PROPERTIES
            INTERFACE_INCLUDE_DIRECTORIES ${FNL_VULKAN_INCLUDE_DIR})
        message(STATUS "Vulkan headers only: ${FNL_VULKAN_INCLUDE_DIR}")
    endif()
endif()
if(NOT WIN32)
    # The render thread. Windows has CreateThread; see src/core/thread.h.
    fnl_find_global(Threads Threads::Threads)
endif()
# pkg-config for the Linux and macOS trees' headers, and for a native
# mingw tree's FreeType. MSVC finds FreeType with CMake's own module and
# needs none of the others.
if(NOT MSVC)
    find_package(PkgConfig REQUIRED)
endif()
# For their headers: each runtime is opened at run time (src/core/dynlib.h)
# and none is linked, so that a machine without one still loads the
# program and steps past what needed it.
if(wayland IN_LIST FNL_BACKENDS)
    pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET GLOBAL
                      wayland-client)
endif()
if(x11 IN_LIST FNL_BACKENDS)
    # Core xcb and nothing beside it: the backend hand-encodes the extension
    # requests it wants, because each xcb-* library would be another entry on
    # a consumer's link line. src/backend/x11/x11_ext.c has the encoding.
    pkg_check_modules(XCB REQUIRED IMPORTED_TARGET GLOBAL xcb)
endif()
# FreeBSD's libdrm installs its headers under <prefix>/include/libdrm,
# named drm.h and not drm/drm.h as the sources write them. A forwarding
# directory gives them the Linux spelling; Linux itself needs none of it,
# its /usr/include/drm being the kernel's own UAPI.
if(kms IN_LIST FNL_BACKENDS AND CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
    pkg_check_modules(LIBDRM REQUIRED IMPORTED_TARGET GLOBAL libdrm)
    set(_drmff ${CMAKE_CURRENT_BINARY_DIR}/generated/drm)
    file(MAKE_DIRECTORY ${_drmff})
    foreach(_h drm.h drm_mode.h drm_fourcc.h)
        file(WRITE ${_drmff}/${_h}.in "#include <${_h}>\n")
        execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        ${_drmff}/${_h}.in ${_drmff}/${_h})
    endforeach()
    set(FNL_DRM_INCLUDE_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
endif()
# FreeType is a *build* dependency: linked into tools/mkfont, never into the
# library, and not wanted at all by a tree that borrows its bake.
if(NOT FNL_FONT_FROM)
    if(MSVC)
        find_package(Freetype REQUIRED)
    else()
        pkg_check_modules(FREETYPE REQUIRED IMPORTED_TARGET freetype2)
    endif()
endif()

# ---- Generated files ------------------------------------------------------
set(FNL_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
file(MAKE_DIRECTORY ${FNL_GEN_DIR})

# Everything generated that the library's objects wait for: the shader
# headers and the verify stamps. Listed as sources of the object library.
set(FNL_GEN_FILES)

# ---- Wayland protocol code generation -------------------------------------
# From the vendored XML in protocols/, so the build needs no system-installed
# wayland-protocols.
if(wayland IN_LIST FNL_BACKENDS)
    find_program(WAYLAND_SCANNER wayland-scanner)
    if(NOT WAYLAND_SCANNER)
        message(FATAL_ERROR
            "wayland-scanner not found (install the 'wayland' package)")
    endif()
endif()

function(wayland_protocol name)
    set(xml ${CMAKE_CURRENT_SOURCE_DIR}/protocols/${name}.xml)
    add_custom_command(
        OUTPUT ${FNL_GEN_DIR}/${name}-client-protocol.h
        COMMAND ${WAYLAND_SCANNER} client-header ${xml}
                ${FNL_GEN_DIR}/${name}-client-protocol.h
        DEPENDS ${xml} VERBATIM)
    add_custom_command(
        OUTPUT ${FNL_GEN_DIR}/${name}-protocol.c
        COMMAND ${WAYLAND_SCANNER} private-code ${xml}
                ${FNL_GEN_DIR}/${name}-protocol.c
        DEPENDS ${xml} VERBATIM)
    list(APPEND FNL_PROTO_SRCS
         ${FNL_GEN_DIR}/${name}-protocol.c
         ${FNL_GEN_DIR}/${name}-client-protocol.h)
    set(FNL_PROTO_SRCS ${FNL_PROTO_SRCS} PARENT_SCOPE)
endfunction()

if(wayland IN_LIST FNL_BACKENDS)
    wayland_protocol(xdg-shell)
    wayland_protocol(xdg-activation-v1)
    wayland_protocol(xdg-decoration-unstable-v1)
    wayland_protocol(cursor-shape-v1)
    wayland_protocol(tablet-v2)
    wayland_protocol(viewporter)
    wayland_protocol(fractional-scale-v1)
    wayland_protocol(pointer-constraints-unstable-v1)
    wayland_protocol(relative-pointer-unstable-v1)
    wayland_protocol(pointer-warp-v1)
    wayland_protocol(text-input-unstable-v3)
    wayland_protocol(presentation-time)
    wayland_protocol(xdg-toplevel-icon-v1)
    wayland_protocol(color-management-v1)

    # And the core protocol's interfaces -- wl_surface_interface and the
    # rest -- as the library's own, hidden, copies: libwayland-client is
    # opened at run time (src/backend/wayland/wl_dyn.c), and the tables
    # above point at these by name, which a library not yet loaded cannot
    # answer. From the XML the installed headers were made from, not a
    # vendored one: the headers' inline requests index these tables by
    # opcode, so the two must be the same version. libwayland compares
    # interfaces by name, so its own copies and these agree.
    pkg_get_variable(_wl_datadir wayland-client pkgdatadir)
    # A cross tree's pkg-config reports the target's prefix, which is the
    # sysroot's here and nobody else's.
    if(_wl_datadir AND CMAKE_SYSROOT AND
       NOT EXISTS ${_wl_datadir}/wayland.xml AND
       EXISTS ${CMAKE_SYSROOT}${_wl_datadir}/wayland.xml)
        set(_wl_datadir ${CMAKE_SYSROOT}${_wl_datadir})
    endif()
    if(NOT _wl_datadir OR NOT EXISTS ${_wl_datadir}/wayland.xml)
        message(FATAL_ERROR "wayland.xml not found under '${_wl_datadir}' "
                            "(wayland-client's pkgdatadir)")
    endif()
    add_custom_command(
        OUTPUT ${FNL_GEN_DIR}/wayland-core-protocol.c
        COMMAND ${WAYLAND_SCANNER} private-code ${_wl_datadir}/wayland.xml
                ${FNL_GEN_DIR}/wayland-core-protocol.c
        DEPENDS ${_wl_datadir}/wayland.xml VERBATIM)
    list(APPEND FNL_PROTO_SRCS ${FNL_GEN_DIR}/wayland-core-protocol.c)
endif()

# ---- Shader codegen -------------------------------------------------------
# GLSL becomes SPIR-V at build time, embedded as a C array: no .spv to ship.
# FindVulkan sets the variable only on CMake >= 3.21, hence the PATH search.
if(NOT Vulkan_GLSLANG_VALIDATOR_EXECUTABLE)
    find_program(Vulkan_GLSLANG_VALIDATOR_EXECUTABLE glslangValidator)
endif()
if(NOT Vulkan_GLSLANG_VALIDATOR_EXECUTABLE)
    message(FATAL_ERROR
        "glslangValidator not found (install glslang / the Vulkan SDK)")
endif()
# Every module the library and the testbed embed goes through SPIRV-Tools'
# validator as it is written: glslang checks the GLSL, and this checks what
# it made of it, which is what the driver is handed. Only where this glslang
# was built with SPIRV-Tools, which its --help says.
execute_process(COMMAND ${Vulkan_GLSLANG_VALIDATOR_EXECUTABLE} --help
                OUTPUT_VARIABLE _glslang_help ERROR_VARIABLE _glslang_help)
set(FNL_SPIRV_VAL)
if(_glslang_help MATCHES "--spirv-val")
    set(FNL_SPIRV_VAL --spirv-val)
else()
    message(STATUS "glslang has no --spirv-val; SPIR-V goes unvalidated")
endif()

# ---- Shader translation ----------------------------------------------------
# One source per shader: the GLSL above, for Vulkan. Direct3D 12 and Metal
# get spirv-cross's translation of its SPIR-V, made here and checked as it
# is made -- HLSL by glslang's HLSL front end. MSL has no compiler off a Mac,
# and is checked by being made: spirv-cross refuses what Metal cannot
# express. A Vulkan tree has no use for either and translates where
# spirv-cross is installed, as a check that a shader edit has not left the
# other two APIs behind. DESIGN *One shader source*.
#
# The conventions the renderers rely on: the push-constant block is named
# `Push` and becomes a `cbuffer Push` (HLSL) or `constant Push&
# [[buffer(0)]]` (MSL); a vertex input at
# location N is TEXCOORDN in HLSL and [[attribute(N)]] in MSL; a binding is
# its own number in MSL; and HLSL and MSL flip Y at the end of each vertex
# stage, since Direct3D's and Metal's clip space points up where Vulkan's
# points down.
find_program(FNL_SPIRV_CROSS spirv-cross)
if(FNL_SPIRV_CROSS)
    set(FNL_SHADER_XLATE ON)
    file(MAKE_DIRECTORY ${FNL_GEN_DIR}/spv ${FNL_GEN_DIR}/hlsl
                        ${FNL_GEN_DIR}/msl)
elseif(NOT FNL_RENDERERS STREQUAL "vulkan")
    message(FATAL_ERROR "every renderer but Vulkan draws with spirv-cross's "
                        "translation of the shaders, and spirv-cross is not "
                        "installed")
else()
    set(FNL_SHADER_XLATE OFF)
    message(STATUS "spirv-cross not found; shaders are not translated for "
                   "Direct3D and Metal")
endif()
set(FNL_HLSL_MODEL 60)
# MSL 2.1, which every Mac that has macOS 13 takes; compiled by the device at
# run time, since only Xcode has Metal's offline compiler. The flags are the
# conventions above, and a consumer translating its own shaders for Metal
# passes the same: in the cache, for the reason FNL_EMBED_TEXT is below.
set(FNL_MSL_FLAGS --msl --msl-version 20100 --flip-vert-y
    --msl-decoration-binding CACHE INTERNAL
    "spirv-cross's flags for a shader the Metal renderer's conventions take")
# Direct3D 12 loads DXIL, compiled from the translation by Microsoft's dxc
# for Linux, whose validator signs it (tools/dxc.c fetches it, pinned, and
# build.sh names it here). A tool the build runs, like glslangValidator, and
# never linked. DESIGN *One shader source*.
if(d3d12 IN_LIST FNL_RENDERERS)
    fnl_setting(FNL_DXC FILEPATH "" "Microsoft's dxc: dxc --path")
    # Unnamed, the one tools/dxc.c fetched on this host, found where it puts
    # it by the version it pins -- read from it, so there is one pin -- as a
    # consumer adding this tree would otherwise have to ask it.
    # Cached, since fnl_add_shaders() reads it in the consumer's scope; but
    # a value this search chose (`_FNL_DXC_FOUND`) is searched for again, so
    # the next pin is found, where one the user named is kept.
    if(FNL_DXC AND FNL_DXC STREQUAL "${_FNL_DXC_FOUND}")
        set(FNL_DXC "" CACHE FILEPATH "Microsoft's dxc: dxc --path" FORCE)
    endif()
    if(NOT FNL_DXC AND NOT CMAKE_HOST_WIN32)
        file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/tools/dxc.c _dxc_v
             REGEX "^#define VERSION \"")
        string(REGEX REPLACE "^#define VERSION \"([^\"]+)\".*" "\\1"
               _dxc_v "${_dxc_v}")
        if(NOT "$ENV{XDG_STATE_HOME}" STREQUAL "")
            set(_st "$ENV{XDG_STATE_HOME}/fenestal")
        else()
            set(_st "$ENV{HOME}/.local/state/fenestal")
        endif()
        # As tools/dxc.c's ready(): dxc and the validator that signs what
        # it makes, without which Direct3D 12 refuses the shaders.
        set(_dx "${_st}/dxc/${_dxc_v}/x")
        if(_dxc_v AND EXISTS "${_dx}/bin/dxc" AND
           EXISTS "${_dx}/lib/libdxil.so")
            set(FNL_DXC "${_dx}/bin/dxc" CACHE FILEPATH
                "Microsoft's dxc: dxc --path" FORCE)
            set(_FNL_DXC_FOUND "${FNL_DXC}" CACHE INTERNAL "")
            message(STATUS "dxc: ${FNL_DXC}, tools/dxc.c's")
        endif()
    endif()
    if(NOT FNL_DXC OR NOT EXISTS ${FNL_DXC})
        message(FATAL_ERROR "the Direct3D 12 renderer draws with DXIL that "
                            "dxc compiles, and FNL_DXC names no dxc: "
                            "-DFNL_DXC=$(build/<group>/<tree>/<variant>/"
                            "dxc --path)")
    endif()
    file(MAKE_DIRECTORY ${FNL_GEN_DIR}/dxil)
endif()
# The script that embeds a translation as a C string, for a consumer that
# translates its own shaders the same way. In the cache because a variable
# set here is not seen by the directory that added this one.
set(FNL_EMBED_TEXT ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_text.cmake
    CACHE INTERNAL "Embeds a text file as a C string: cmake -P")
# fnl_add_shaders(), a consumer's shaders made as the library's are. It is
# called from the directory that added this one and so reads the cache
# alone: the three that are this directory's variables are copied there.
set(FNL_SHADER_GLSLANG "${Vulkan_GLSLANG_VALIDATOR_EXECUTABLE}"
    CACHE INTERNAL "glslangValidator, for fnl_add_shaders()")
set(FNL_SHADER_SPIRV_VAL "${FNL_SPIRV_VAL}"
    CACHE INTERNAL "glslang's validation flag where it has one")
set(FNL_SHADER_HLSL_MODEL "${FNL_HLSL_MODEL}"
    CACHE INTERNAL "the shader model the HLSL translation targets")
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/fenestal_shaders.cmake)

# embed_shader(<name> <var> [<out> <define>])
# shaders/<name> as `const uint32_t <var>[]` in generated/<name>.h. The two
# optional arguments compile it again under -D<define>, into <out>.h.
#
# Translated as well where spirv-cross is: generated/hlsl/<stem>.<stage>, and
# generated/msl/<stem>.<stage> with its `static const char
# <stem>_<stage>_msl[]` in a header beside it. The stem is <out> without the
# stage, its dots made underscores -- text.frag.lcd is text_lcd.frag.
function(embed_shader name var)
    set(out ${name})
    set(define)
    if(ARGC GREATER 3)
        set(out ${ARGV2})
        set(define -D${ARGV3})
    endif()
    set(src ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${name})
    add_custom_command(
        OUTPUT ${FNL_GEN_DIR}/${out}.h
        COMMAND ${Vulkan_GLSLANG_VALIDATOR_EXECUTABLE} -V ${FNL_SPIRV_VAL}
                ${define} ${src}
                --vn ${var} -o ${FNL_GEN_DIR}/${out}.h
        DEPENDS ${src} VERBATIM)
    list(APPEND FNL_GEN_FILES ${FNL_GEN_DIR}/${out}.h)

    if(FNL_SHADER_XLATE)
        string(REGEX REPLACE "^.*\\." "" stage ${name})
        string(REPLACE ".${stage}" "" stem ${out})
        string(REPLACE "." "_" stem ${stem})
        set(spv  ${FNL_GEN_DIR}/spv/${stem}.${stage}.spv)
        set(hlsl ${FNL_GEN_DIR}/hlsl/${stem}.${stage})
        set(msl  ${FNL_GEN_DIR}/msl/${stem}.${stage})
        # Made under .new names and renamed into place only once every
        # check has passed: a make that stopped at a check would otherwise
        # leave the outputs newer than the shader, and the next one would
        # not run the check again. The .new names are not BYPRODUCTS: they
        # do not survive the rule, and Ninja takes a declared output that
        # is missing for a dirty one -- every build would rerun every
        # translation. What does survive is listed.
        add_custom_command(
            OUTPUT ${hlsl} ${msl}.h
            BYPRODUCTS ${spv} ${hlsl}.spv ${msl}
            COMMAND ${Vulkan_GLSLANG_VALIDATOR_EXECUTABLE} -V ${define}
                    ${src} -o ${spv}
            COMMAND ${FNL_SPIRV_CROSS} ${spv} --hlsl
                    --shader-model ${FNL_HLSL_MODEL} --flip-vert-y
                    --output ${hlsl}.new
            COMMAND ${Vulkan_GLSLANG_VALIDATOR_EXECUTABLE} -V -D -e main
                    -S ${stage} ${hlsl}.new -o ${hlsl}.spv
            COMMAND ${FNL_SPIRV_CROSS} ${spv} ${FNL_MSL_FLAGS}
                    --output ${msl}.new
            COMMAND ${CMAKE_COMMAND} -DIN=${msl}.new -DOUT=${msl}.h.new
                    -DVAR=${stem}_${stage}_msl
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_text.cmake
            COMMAND ${CMAKE_COMMAND} -E rename ${hlsl}.new ${hlsl}
            COMMAND ${CMAKE_COMMAND} -E rename ${msl}.new ${msl}
            COMMAND ${CMAKE_COMMAND} -E rename ${msl}.h.new ${msl}.h
            DEPENDS ${src} ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_text.cmake
            COMMENT "Translating ${out} for Direct3D and Metal"
            VERBATIM)
        list(APPEND FNL_GEN_FILES ${hlsl} ${msl}.h)
        # And signed DXIL for Direct3D 12, as a byte array named
        # <stem>_<stage>_dxil, the entry spirv-cross names `main`.
        if(d3d12 IN_LIST FNL_RENDERERS)
            if(stage STREQUAL vert)
                set(profile vs_6_0)
            else()
                set(profile ps_6_0)
            endif()
            set(dxil ${FNL_GEN_DIR}/dxil/${stem}.${stage}.h)
            add_custom_command(
                OUTPUT ${dxil}
                COMMAND ${FNL_DXC} -nologo -T ${profile} -E main
                        -Vn ${stem}_${stage}_dxil -Fh ${dxil} ${hlsl}
                DEPENDS ${hlsl} ${FNL_DXC}
                COMMENT "Compiling ${out} to DXIL"
                VERBATIM)
            list(APPEND FNL_GEN_FILES ${dxil})
        endif()
    endif()
    set(FNL_GEN_FILES ${FNL_GEN_FILES} PARENT_SCOPE)
endfunction()

# ---- Warnings -------------------------------------------------------------
# One set, for the library, the examples and the host tools alike. Absent on
# purpose: -Wcast-qual (fires only inside the generated Wayland headers) and
# -Wswitch-enum (the VkResult and present-mode switches have a default:).
# MSVC's set is its own: its C compiler takes none of the GNU spellings, and
# /W3 with /utf-8 is what the testbed and the examples are read with. The
# tree is warning-clean under gcc and clang; MSVC is not held to /WX by
# default, its warning set not having been gone over yet.
if(MSVC)
    set(FNL_WARNINGS /W3 /utf-8)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
    set(FNL_WARNINGS -Wall -Wextra
                    -Wshadow -Wpointer-arith -Wstrict-prototypes
                    -Wmissing-prototypes -Wold-style-definition
                    -Wredundant-decls -Wwrite-strings -Wundef -Wvla
                    -Wdouble-promotion -Wformat=2
                    -Wmissing-field-initializers -Wsign-compare)
    # Warning-clean is a rule under clang as under gcc. -Wthread-safety reads
    # the FNL_GUARDED_BY/FNL_REQUIRES annotations (core/compiler.h), which
    # are no-ops elsewhere; gcc has no such analysis, so there it is simply
    # not asked for.
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
        list(APPEND FNL_WARNINGS -Wthread-safety -Wconditional-uninitialized
                                 -Wcomma -Wunreachable-code -Wloop-analysis
                                 -Wimplicit-fallthrough -Wassign-enum)
    endif()
    # gcc's, beyond -Wall -Wextra, each clean on this tree when it was added.
    # Tried and left out, for a reason that is the tree's and not the
    # warning's: -Wjump-misses-init (204 hits, every one a `goto fail` past a
    # declaration, which is the unwind style here), -Wformat-truncation=2 (it
    # also warns on calls whose length is checked, which level 1 in -Wall
    # does not), -Wlogical-op (EAGAIN || EWOULDBLOCK, which POSIX lets
    # differ) and -Wcast-align=strict (casts into the mapped overlay arena,
    # aligned by construction and pinned by an assert in app.h).
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        list(APPEND FNL_WARNINGS -Wnull-dereference -Wduplicated-cond
                                 -Wduplicated-branches -Wformat-overflow=2
                                 -Wstringop-overflow=4 -Walloca)
    endif()
endif()
# Every tree gcc builds here, llvm-mingw's and the clang trees have this ON
# (build.sh), which is what makes the rule a check: a warning there fails the
# build. The FreeBSD, macOS and clang-cl trees have it OFF. Off by default,
# because a consumer's newer compiler must not fail on a warning nobody here
# has seen.
option(FNL_WERROR "Treat warnings as errors" OFF)
if(FNL_WERROR)
    if(MSVC)
        list(APPEND FNL_WARNINGS /WX)
    else()
        list(APPEND FNL_WARNINGS -Werror)
    endif()
endif()

# ---- Host tools -----------------------------------------------------------
# Programs that run *during* the build. -fno-sanitize=all keeps them out of
# whatever CMAKE_C_FLAGS instruments the tree with: an instrumented generator
# is slower for nothing and fails the build on its own exit status. They get
# no -march=native and no LTO either, which are applied per target below.
#
# SANITIZED after the name leaves a tool in: for one whose whole purpose is to
# run the library's code on hostile input, where the checker is the detector.
#
# Not host tools in CMake's sense: a cross build would compile them for the
# target, which is why a cross tree runs none of them.
if(NOT MSVC)
    check_c_compiler_flag("-fno-sanitize=all" FNL_HAS_NO_SANITIZE)
else()
    set(FNL_HAS_NO_SANITIZE FALSE)
endif()
function(fnl_host_tool name)
    set(_srcs ${ARGN})
    list(FIND _srcs SANITIZED _sanitized)
    list(REMOVE_ITEM _srcs SANITIZED)
    add_executable(${name} ${_srcs})
    # C only: fuzz_text assembles the font stub, where a C warning draws a
    # "not valid for assembler" note (fenestal_objects' reason).
    if(MSVC)
        # No /O2 in Debug: cl refuses it beside the /RTC1 CMake's MSVC
        # Debug flags carry, and the gc tree's host tools are meant to be
        # unoptimised anyway.
        target_compile_options(${name} PRIVATE
            $<$<NOT:$<CONFIG:Debug>>:/O2>
            $<$<COMPILE_LANGUAGE:C>:${FNL_WARNINGS}>)
        # The DLL runtime, CMake's default: a FreeType from a package
        # manager is built against that one, and none of these is shipped.
        if(NOT CMAKE_CROSSCOMPILING)
            set_target_properties(${name} PROPERTIES MSVC_RUNTIME_LIBRARY
                "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
        endif()
    else()
        target_compile_options(${name} PRIVATE -O2
                               $<$<COMPILE_LANGUAGE:C>:${FNL_WARNINGS}>)
    endif()
    if(FNL_HAS_NO_SANITIZE AND _sanitized EQUAL -1)
        target_compile_options(${name} PRIVATE -fno-sanitize=all)
        target_link_options(${name} PRIVATE -fno-sanitize=all)
    endif()
endfunction()

# cl has no assembler that takes the .incbin stubs, and a macOS archive is
# made from the library's objects as bitcode, which an assembler object is
# not: both take C arrays instead, by one of two routes. tools/bin2c.c
# writes them, and it runs on the machine that compiles it -- which a cross
# Windows tree cannot do, its bin2c being a PE. That tree takes clang's
# #embed, as the Mac's does. Where bin2c runs it runs at build time, so
# that a borrowed bake's re-bake over there is still what rebuilds here.
# The grammar is
#   bin2c <out.c> <symbol> <file> <nul|-> ...
set(FNL_EMBED_C FALSE)
if(APPLE OR (MSVC AND CMAKE_CROSSCOMPILING))
    set(FNL_EMBED_C TRUE)
endif()
if((MSVC AND NOT CMAKE_CROSSCOMPILING) OR APPLE)
    fnl_host_tool(bin2c tools/bin2c.c)
    function(fnl_bin2c out)
        set(_args)
        set(_deps)
        while(ARGN)
            list(POP_FRONT ARGN _sym _file _nul)
            list(APPEND _args ${_sym} ${_file} ${_nul})
            list(APPEND _deps ${_file})
        endwhile()
        add_custom_command(
            OUTPUT ${out}
            COMMAND bin2c ${out} ${_args}
            DEPENDS bin2c ${_deps} VERBATIM)
    endfunction()
endif()

# ---- Baked font -----------------------------------------------------------
# The overlay's glyphs are rasterised by FreeType during the build, once per
# surface scale, and the coverage goes into the library as a blob. See
# tools/mkfont.c and src/renderer/vulkan/text.c.
#
# The blob is .incbin'd rather than compiled as a C array, which would be
# megabytes of initialiser for the compiler to chew through.
set(FNL_FONT_HDRS ${FNL_GEN_DIR}/font_data.h ${FNL_GEN_DIR}/font_metrics.h)

# Marking the stack non-executable is an ELF note; a PE assembler rejects the
# directive, and PE keeps that bit in the image header anyway.
#
# And so is what the code was compiled for: the shadow stack and the branch
# targets of x86-64, the signed returns and the branch targets of ARM. A
# linker keeps that mark where every object it is given has it, so a stub that
# holds data alone and says nothing takes it off the library and off every
# program linked with it. Asked of the preprocessor: one bake is lent to
# trees of two processors. tools/mkfont.c writes the same two.
if(WIN32)
    set(FNL_GNU_STACK "")
else()
    set(FNL_GNU_STACK "    .section .note.GNU-stack,\"\",%progbits
#if defined(__ELF__) && (defined(__x86_64__) || defined(__aarch64__))
    .section .note.gnu.property,\"a\",%note
    .balign 8
    .long 4, 16, 5
    .asciz \"GNU\"
#if defined(__x86_64__)
    .long 0xc0000002, 4, 3, 0
#else
    .long 0xc0000000, 4, 3, 0
#endif
#endif
")
endif()

# On macOS the blobs are C, not assembler: the archive is made from the
# library's objects as LLVM bitcode (*The archive*, below), which an
# .incbin stub is not, and a symbol it defines would be one global more.
# #embed is C23's, which clang takes in C11 as an extension and is quick
# about; the stub says so to itself, so that the warning stays on
# elsewhere. Aligned to four, as the assembler's .balign is. A blob given a
# terminator is text, and typed as the C that reads it declares it.
set(FNL_EMBED_PROLOGUE "/* Generated by CMakeLists.txt -- do not edit. */
#pragma clang diagnostic ignored \"-Wc23-extensions\"
")
function(fnl_embed_c out)
    set(_c "${FNL_EMBED_PROLOGUE}")
    while(ARGN)
        list(POP_FRONT ARGN _sym _file _nul)
        if(_nul)
            set(_type "char")
        else()
            set(_type "unsigned char")
        endif()
        string(APPEND _c "_Alignas(4) const ${_type} ${_sym}[] = {
#embed \"${_file}\"
")
        if(_nul)
            string(APPEND _c ", 0")
        endif()
        string(APPEND _c "\n};\n")
    endwhile()
    file(WRITE ${out}.in "${_c}")
    execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${out}.in ${out})
endfunction()

if(FNL_FONT_FROM)
    # Borrowed. The headers are copied by a build rule and the stub names the
    # lender's blobs where they lie, so a re-bake over there rebuilds here.
    #
    # The stub has a name of its own: mkfont's font_atlas.S is an output of
    # the bake, and a tree that goes back to baking must not find this one in
    # its place, newer than everything and naming files that may be gone.
    foreach(_f font_data.h font_metrics.h font_atlas.bin font_cells.bin)
        if(NOT EXISTS ${FNL_FONT_FROM}/${_f})
            message(FATAL_ERROR
                "no ${_f} in ${FNL_FONT_FROM}; FNL_FONT_DIR and "
                "FNL_GENERATED_DIR name a completed native build's generated "
                "directory")
        endif()
    endforeach()
    set(FNL_FONT_BINS ${FNL_FONT_FROM}/font_atlas.bin
                      ${FNL_FONT_FROM}/font_cells.bin)
    set(FNL_FONT_STUB ${FNL_GEN_DIR}/font_borrowed.S)
    if(FNL_EMBED_C)
        set(FNL_FONT_STUB ${FNL_GEN_DIR}/font_borrowed.c)
        fnl_embed_c(${FNL_FONT_STUB}
                    font_atlas_blob ${FNL_FONT_FROM}/font_atlas.bin ""
                    font_cells_blob ${FNL_FONT_FROM}/font_cells.bin "")
    elseif(MSVC)
        set(FNL_FONT_STUB ${FNL_GEN_DIR}/font_borrowed.c)
        fnl_bin2c(${FNL_FONT_STUB}
                  font_atlas_blob ${FNL_FONT_FROM}/font_atlas.bin -
                  font_cells_blob ${FNL_FONT_FROM}/font_cells.bin -)
    endif()
    # Staged and installed with copy_if_different, as every file written at
    # configure is: file(WRITE) alone bumps the mtime and a re-configure would
    # then reassemble the stub and relink everything. Not where the stub is
    # C: that one is a build rule of its own.
    if(NOT FNL_EMBED_C AND NOT MSVC)
        file(WRITE ${FNL_GEN_DIR}/font_borrowed.S.in
"/* Generated by CMakeLists.txt -- do not edit. */
    .section .rodata
    .globl font_atlas_blob
    .balign 4
font_atlas_blob:
    .incbin \"${FNL_FONT_FROM}/font_atlas.bin\"
    .globl font_cells_blob
    .balign 4
font_cells_blob:
    .incbin \"${FNL_FONT_FROM}/font_cells.bin\"
${FNL_GNU_STACK}")
        execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        ${FNL_FONT_STUB}.in ${FNL_FONT_STUB})
    endif()
    foreach(_h font_data.h font_metrics.h)
        add_custom_command(
            OUTPUT ${FNL_GEN_DIR}/${_h}
            COMMAND ${CMAKE_COMMAND} -E copy
                    ${FNL_FONT_FROM}/${_h} ${FNL_GEN_DIR}/${_h}
            DEPENDS ${FNL_FONT_FROM}/${_h} VERBATIM)
    endforeach()
else()
    fnl_host_tool(mkfont
                  tools/mkfont.c tools/font_charset.h tools/font_codec.h
                  tools/font_raster.h)
    # The stack note mkfont writes into its stub, which a Windows assembler
    # refuses: the same host test that empties FNL_GNU_STACK above.
    if(WIN32)
        target_compile_definitions(mkfont PRIVATE FNL_NO_GNU_STACK)
    endif()
    if(MSVC)
        target_link_libraries(mkfont PRIVATE Freetype::Freetype)
    else()
        target_link_libraries(mkfont PRIVATE PkgConfig::FREETYPE m)
    endif()

    # Order matters: mkfont's FACE[] indexes these, and face 0 -- the
    # monospaced one -- is what the code point index and the metrics come off.
    set(FONT_TTF
        ${CMAKE_CURRENT_SOURCE_DIR}/fonts/ubuntu/UbuntuSansMono-Regular.ttf
        ${CMAKE_CURRENT_SOURCE_DIR}/fonts/ubuntu/UbuntuSans-Regular.ttf)
    set(FNL_FONT_BINS ${FNL_GEN_DIR}/font_atlas.bin
                      ${FNL_GEN_DIR}/font_cells.bin)
    # cl has no assembler for the .incbin stub, and a macOS archive is made
    # from the library's objects as bitcode, which an assembler object is
    # not: both take the arrays bin2c makes from the blobs.
    if(MSVC OR APPLE)
        set(FNL_FONT_STUB ${FNL_GEN_DIR}/font_atlas.c)
    else()
        set(FNL_FONT_STUB ${FNL_GEN_DIR}/font_atlas.S)
    endif()
    # mkfont writes each under a .new name and renames them all at the end,
    # as the shader rule does and for its reason. Those names are not
    # BYPRODUCTS: missing is normal for them, and Ninja would rerun the bake
    # on every build (the shader rule says it at length).
    if(MSVC OR APPLE)
        # mkfont still writes its assembler stub, which neither an MSVC
        # build nor a macOS archive can take: the arrays are made from the
        # blobs in the same rule. The stub itself survives and is listed.
        add_custom_command(
            OUTPUT ${FNL_FONT_HDRS} ${FNL_FONT_STUB} ${FNL_FONT_BINS}
            BYPRODUCTS ${FNL_GEN_DIR}/font_atlas.S
            COMMAND mkfont ${FONT_TTF} ${FNL_GEN_DIR}
            COMMAND bin2c ${FNL_FONT_STUB}
                    font_atlas_blob ${FNL_GEN_DIR}/font_atlas.bin -
                    font_cells_blob ${FNL_GEN_DIR}/font_cells.bin -
            DEPENDS mkfont bin2c ${FONT_TTF} VERBATIM)
    else()
        add_custom_command(
            OUTPUT ${FNL_FONT_HDRS} ${FNL_FONT_STUB} ${FNL_FONT_BINS}
            COMMAND mkfont ${FONT_TTF} ${FNL_GEN_DIR}
            DEPENDS mkfont ${FONT_TTF} VERBATIM)
    endif()
endif()

# font_metrics.h is included by app.h and so by every translation unit, here
# and in the verify tools. One target owns the rule that makes it and the
# others depend on that target: an output listed as a source of several
# targets is a rule each may run, and in a parallel build they collide.
add_custom_target(fenestal_font DEPENDS ${FNL_FONT_HDRS})

# ---- the licence, in the binary --------------------------------------------
# The baked atlas is a Modified Version of the Ubuntu font software under the
# UFL, renamed Fenestal Glyphs in COPYRIGHT.txt as its condition 2(b) asks,
# and its condition 1 has every copy carry the copyright notice and the
# licence text. A binary handed on without the repo would not, so both are
# .incbin'd, with a NUL so each reads as a string; --licence prints them.
set(FONT_LICENCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/fonts/ubuntu)
set(FNL_LICENCE_STUB ${FNL_GEN_DIR}/font_licence.S)
if(FNL_EMBED_C)
    set(FNL_LICENCE_STUB ${FNL_GEN_DIR}/font_licence.c)
    fnl_embed_c(${FNL_LICENCE_STUB}
                ubuntu_copyright_txt ${FONT_LICENCE_DIR}/COPYRIGHT.txt 1
                ubuntu_licence_txt ${FONT_LICENCE_DIR}/LICENCE.txt 1)
elseif(MSVC)
    set(FNL_LICENCE_STUB ${FNL_GEN_DIR}/font_licence.c)
    fnl_bin2c(${FNL_LICENCE_STUB}
              ubuntu_copyright_txt ${FONT_LICENCE_DIR}/COPYRIGHT.txt nul
              ubuntu_licence_txt ${FONT_LICENCE_DIR}/LICENCE.txt nul)
endif()
if(NOT FNL_EMBED_C AND NOT MSVC)
    file(WRITE ${FNL_GEN_DIR}/font_licence.S.in
"/* Generated by CMakeLists.txt -- do not edit. */
    .section .rodata
    .globl ubuntu_copyright_txt
ubuntu_copyright_txt:
    .incbin \"${FONT_LICENCE_DIR}/COPYRIGHT.txt\"
    .byte 0
    .globl ubuntu_licence_txt
ubuntu_licence_txt:
    .incbin \"${FONT_LICENCE_DIR}/LICENCE.txt\"
    .byte 0
${FNL_GNU_STACK}")
    execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${FNL_GEN_DIR}/font_licence.S.in
                    ${FNL_GEN_DIR}/font_licence.S)
endif()

# verifyfont re-runs the whole rasterisation through FreeType and compares
# the blob texel by texel, on every build that re-bakes. Only where the bake
# ran: a borrowing tree's bake was checked by the tree that lent it, and
# build.sh lends none without font_verified.stamp newer than its atlas
# (font_ready()).
if(NOT FNL_FONT_FROM)
    fnl_host_tool(verifyfont
                  tools/verifyfont.c tools/font_charset.h tools/font_codec.h
                  tools/font_raster.h)
    target_include_directories(verifyfont PRIVATE ${FNL_GEN_DIR})
    if(MSVC)
        target_link_libraries(verifyfont PRIVATE Freetype::Freetype)
    else()
        target_link_libraries(verifyfont PRIVATE PkgConfig::FREETYPE m)
    endif()
    add_dependencies(verifyfont fenestal_font)

    if(FNL_VERIFY_FONT)
        add_custom_command(
            OUTPUT ${FNL_GEN_DIR}/font_verified.stamp
            COMMAND verifyfont ${FONT_TTF} ${FNL_GEN_DIR}
            COMMAND ${CMAKE_COMMAND} -E touch
                    ${FNL_GEN_DIR}/font_verified.stamp
            DEPENDS verifyfont ${FNL_GEN_DIR}/font_data.h ${FNL_FONT_BINS}
            COMMENT "Verifying baked font atlases against FreeType"
            VERBATIM)
        list(APPEND FNL_GEN_FILES ${FNL_GEN_DIR}/font_verified.stamp)
    endif()
endif()

# The bake and nothing else, for build.sh's `bake` and for a cross tree that
# lends itself one: a host configure builds just these outputs, so no tree
# waits on a full build of another target for the baked font. A borrowing
# tree has nothing to bake.
if(FNL_FONT_FROM)
    add_custom_target(fenestal_bake)
else()
    set(_bake_deps ${FNL_FONT_HDRS} ${FNL_FONT_BINS} ${FNL_FONT_STUB})
    if(FNL_VERIFY_FONT)
        list(APPEND _bake_deps ${FNL_GEN_DIR}/font_verified.stamp)
    endif()
    add_custom_target(fenestal_bake DEPENDS ${_bake_deps})
endif()

# verifykeymap and the fuzz harnesses below run the library's own code on
# hostile input. A native Linux or FreeBSD tree builds and runs them; a cross
# tree of either builds them for its target and runs none, and the Pi does
# run linux-arm64's, from the commands every tree that builds them writes to
# generated/checks.txt (tools/probe/bare_checks.c): the same programs,
# arguments and counts as the build's, in one place. Not Windows or macOS,
# whose backends apply no keymap of the library's.
set(FNL_CHECKS_BUILT FALSE)
set(FNL_CHECKS_RUN FALSE)
if(NOT FNL_BACKEND MATCHES "^(win32|cocoa)$")
    set(FNL_CHECKS_BUILT TRUE)
    if(NOT FNL_GENERATED_DIR)
        set(FNL_CHECKS_RUN TRUE)
    endif()
endif()
set(FNL_CHECK_LINES "")

# verifykeymap asks keymap.c about a keymap with every case in it, then feeds
# its parser that keymap damaged: the part of text entry no round can cover
# from outside, since a round types on whatever desk it is given. It also
# resolves names through a miniature xkeyboard-config tree it writes, and
# through the build machine's own where that is there, the way the KMS
# backend does (keymap_rules.c). On every build of the three backends that
# apply a keymap, and run where the build can run it. Instrumented where the
# tree is: a read past a damaged keymap's end is only seen by a checker, and
# the tool is quick and frees what it takes.
#
# No graphics API's headers: app.h names none, so the tool builds on a
# machine with only one renderer's.
if(FNL_CHECKS_BUILT)
    fnl_host_tool(verifykeymap SANITIZED tools/verifykeymap.c
                  src/backend/keymap.c src/backend/keymap_xkb.c
                  src/backend/keymap_rules.c)
    target_include_directories(verifykeymap PRIVATE ${FNL_GEN_DIR}
                               ${CMAKE_CURRENT_SOURCE_DIR}/src
                               ${CMAKE_CURRENT_SOURCE_DIR}/include)
    add_dependencies(verifykeymap fenestal_font)
    string(APPEND FNL_CHECK_LINES "verifykeymap\n")
endif()
if(FNL_CHECKS_RUN)
    add_custom_command(
        OUTPUT ${FNL_GEN_DIR}/keymap_verified.stamp
        COMMAND verifykeymap
        COMMAND ${CMAKE_COMMAND} -E touch ${FNL_GEN_DIR}/keymap_verified.stamp
        DEPENDS verifykeymap
        COMMENT "Verifying the layout code against a keymap and the files"
        VERBATIM)
    list(APPEND FNL_GEN_FILES ${FNL_GEN_DIR}/keymap_verified.stamp)
endif()

# ---- The headers, as C11 and as C++ ---------------------------------------
# Compiled alone and never linked, once as C11 and once per C++ standard, all
# pedantic and warning-free. A C++ compiler is looked for and not required:
# without one the C++ half says so and is skipped.
include(CheckLanguage)
check_language(CXX)
if(MSVC)
    set(_hc_inc /I${CMAKE_CURRENT_SOURCE_DIR}/include)
else()
    set(_hc_inc -I${CMAKE_CURRENT_SOURCE_DIR}/include)
endif()
if(vulkan IN_LIST FNL_RENDERERS)
    get_target_property(_vk_inc Vulkan::Vulkan INTERFACE_INCLUDE_DIRECTORIES)
    foreach(_d ${_vk_inc})
        if(MSVC)
            list(APPEND _hc_inc /I${_d})
        elseif(CMAKE_CROSSCOMPILING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # The host's directory, which -I would put ahead of the target's
            # glibc; the check gets none of the targets' compile options.
            list(APPEND _hc_inc -idirafter ${_d})
        else()
            list(APPEND _hc_inc -I${_d})
        endif()
    endforeach()
    if(MSVC)
        list(APPEND _hc_inc /DFNL_CHECK_VULKAN)
    else()
        list(APPEND _hc_inc -DFNL_CHECK_VULKAN)
    endif()
endif()
# <d3d12.h> is the Windows tree's alone, where the renderer is.
if(d3d12 IN_LIST FNL_RENDERERS)
    if(MSVC)
        list(APPEND _hc_inc /DFNL_CHECK_D3D12)
    else()
        list(APPEND _hc_inc -DFNL_CHECK_D3D12)
    endif()
endif()
set(_hc_src ${CMAKE_CURRENT_SOURCE_DIR}/tools/headercheck.c)
# The types of every field and the prototype of every function, as C11
# assertions (tools/abi/types.c): C's _Generic, so the C compile alone.
set(_hc_types ${CMAKE_CURRENT_SOURCE_DIR}/tools/abi/types.c)
if(MSVC)
    # /Zs is syntax-only. MSVC has no C++11 mode; its C++14 is the oldest.
    set(_hc_flags /nologo /Zs /W3)
    # The target and the SDK, for the same reason the clang branch names
    # them: a custom command gets none of them, and a cross clang-cl would
    # check the headers against this machine's.
    set(_hc_on)
    if(CMAKE_C_COMPILER_TARGET)
        list(APPEND _hc_on --target=${CMAKE_C_COMPILER_TARGET})
    endif()
    if(FNL_MSVC_CRT AND FNL_MSVC_SDK)
        # -imsvc and not /I: the SDK's own headers warn about their own
        # casing and pragmas, which is not this tree's to answer for.
        foreach(_d ${FNL_MSVC_CRT}/include ${FNL_MSVC_SDK}/include/ucrt
                ${FNL_MSVC_SDK}/include/shared ${FNL_MSVC_SDK}/include/um)
            list(APPEND _hc_inc -imsvc ${_d})
        endforeach()
    endif()
    set(_hc_cmds COMMAND ${CMAKE_C_COMPILER} ${_hc_on} /std:c11 ${_hc_flags}
                  ${_hc_inc} ${_hc_src}
                 COMMAND ${CMAKE_C_COMPILER} ${_hc_on} /std:c11 ${_hc_flags}
                  ${_hc_inc} ${_hc_types})
    if(CMAKE_CXX_COMPILER)
        foreach(_std 14 17 20)
            list(APPEND _hc_cmds COMMAND ${CMAKE_CXX_COMPILER} ${_hc_on} /TP
                 /std:c++${_std} ${_hc_flags} ${_hc_inc} ${_hc_src})
        endforeach()
    else()
        message(STATUS "No C++ compiler: the headers are checked as C11 only")
    endif()
else()
    set(_hc_flags -fsyntax-only -pedantic-errors -Wall -Wextra -Werror)
    # A custom command gets none of CMake's own target and sysroot flags, and
    # a cross tree's clang is the host's: without these it checks the headers
    # for Linux, against the host's libc. One set for the three languages,
    # which name the same target and the same root.
    set(_hc_c_on)
    set(_hc_cxx_on)
    if(CMAKE_C_COMPILER_TARGET)
        set(_hc_c_on --target=${CMAKE_C_COMPILER_TARGET})
        set(_hc_cxx_on --target=${CMAKE_CXX_COMPILER_TARGET})
    endif()
    if(CMAKE_OSX_SYSROOT)
        list(APPEND _hc_c_on -isysroot ${CMAKE_OSX_SYSROOT})
        list(APPEND _hc_cxx_on -isysroot ${CMAKE_OSX_SYSROOT})
    elseif(CMAKE_SYSROOT)
        list(APPEND _hc_c_on --sysroot=${CMAKE_SYSROOT})
        list(APPEND _hc_cxx_on --sysroot=${CMAKE_SYSROOT})
    endif()
    set(_hc_cmds COMMAND ${CMAKE_C_COMPILER} ${_hc_c_on} -std=c11
                  ${_hc_flags} ${_hc_inc} -x c ${_hc_src}
                 COMMAND ${CMAKE_C_COMPILER} ${_hc_c_on} -std=c11
                  ${_hc_flags} ${_hc_inc} -x c ${_hc_types})
    if(CMAKE_CXX_COMPILER)
        foreach(_std 11 14 17 20)
            list(APPEND _hc_cmds COMMAND ${CMAKE_CXX_COMPILER} ${_hc_cxx_on}
                 -std=c++${_std} ${_hc_flags} ${_hc_inc} -x c++ ${_hc_src})
        endforeach()
    else()
        message(STATUS "No C++ compiler: the headers are checked as C11 only")
    endif()
endif()
# And as Objective-C under ARC against the SDK, where fnl_metal.h's types
# are Metal's own and its fields __unsafe_unretained.
if(APPLE)
    list(APPEND _hc_cmds COMMAND ${CMAKE_OBJC_COMPILER}
         --target=${CMAKE_OBJC_COMPILER_TARGET}
         -isysroot ${CMAKE_OSX_SYSROOT} -std=c11 -fobjc-arc ${_hc_flags}
         ${_hc_inc} -x objective-c ${_hc_src})
endif()
add_custom_command(
    OUTPUT ${FNL_GEN_DIR}/headers_checked.stamp
    ${_hc_cmds}
    COMMAND ${CMAKE_COMMAND} -E touch ${FNL_GEN_DIR}/headers_checked.stamp
    DEPENDS ${_hc_src} ${_hc_types}
            ${CMAKE_CURRENT_SOURCE_DIR}/include/fenestal/fenestal.h
            ${CMAKE_CURRENT_SOURCE_DIR}/include/fenestal/fnl_vulkan.h
            ${CMAKE_CURRENT_SOURCE_DIR}/include/fenestal/fnl_metal.h
            ${CMAKE_CURRENT_SOURCE_DIR}/include/fenestal/fnl_d3d12.h
    COMMENT "Compiling the public headers as C11 and C++11 to C++20"
    VERBATIM)
list(APPEND FNL_GEN_FILES ${FNL_GEN_DIR}/headers_checked.stamp)

# ---- The ABI, against its baseline ----------------------------------------
# tools/abidump prints the public structs' sizes and offsets and every enum
# constant; with the export list (fenestal.syms) it is compared against
# tools/abi/ on every native build, so a header edit that moves what a
# compiled caller depends on fails here. tools/abi/check.cmake says what to
# do about a difference. A cross build cannot run the dump; the layout is the
# same on both 64-bit ABIs the project targets, and the native trees hold it.
# A baseline per renderer set: the interop headers and the exports differ. The
# layout holds fenestal.h's and Metal's whatever the build, Vulkan's where
# the set has it and Direct3D 12's where it has that -- one of four
# (fenestal-<major> with Vulkan's, -metal with Metal's alone, -d3d12 with
# Direct3D 12's and not Vulkan's, -d3d12-vulkan with both);
# the exports are one list per set -- fenestal-<major> for Vulkan alone,
# -d3d12 and -metal for one each, and -<set> for a system's several
# (d3d12-vulkan, metal-vulkan). The portable part is in each, and a change to
# it updates each. The major is the project's: the baselines are renamed, and
# a new set made, when it goes up, and a configure that finds none says so.
# The export list is compared in every tree, cross trees included: it is
# written at configure from the headers, and needs no host tool. The layout
# dump is the native trees' alone, as above.
set(_abi_dir ${CMAKE_CURRENT_SOURCE_DIR}/tools/abi)
# The layout baseline is keyed by what the dump holds: Metal's structs
# are in every one, Vulkan's where the set has it, Direct3D 12's where
# it has that. The exports are one list per set, as below.
set(_abi_base fenestal-${PROJECT_VERSION_MAJOR})
if(d3d12 IN_LIST FNL_RENDERERS)
    if(vulkan IN_LIST FNL_RENDERERS)
        set(_abi_layout ${_abi_base}-d3d12-vulkan)
    else()
        set(_abi_layout ${_abi_base}-d3d12)
    endif()
elseif(vulkan IN_LIST FNL_RENDERERS)
    set(_abi_layout ${_abi_base})
else()
    set(_abi_layout ${_abi_base}-metal)
endif()
if(FNL_RENDERER_COUNT GREATER 1)
    # Named for the set, in the order fnl_init() tries them: Windows'
    # d3d12-vulkan, macOS' metal-vulkan.
    string(JOIN "-" _fnl_abi_set ${FNL_RENDERERS})
    set(_abi_syms ${_abi_base}-${_fnl_abi_set})
elseif(vulkan IN_LIST FNL_RENDERERS)
    set(_abi_syms ${_abi_base})
else()
    set(_abi_syms ${_abi_base}-${FNL_RENDERERS})
endif()
# A missing baseline is a configure error and not a custom command's failure
# on the first build: the file's name says what to make.
foreach(_f ${_abi_syms}.syms ${_abi_layout}.abi)
    if(NOT FNL_GENERATED_DIR OR _f MATCHES "\\.syms$")
        if(NOT EXISTS ${_abi_dir}/${_f})
            message(FATAL_ERROR "No ABI baseline tools/abi/${_f}: this is "
                    "major ${PROJECT_VERSION_MAJOR}, so create it from a "
                    "build's generated/fenestal.abi or fenestal.syms "
                    "(tools/abi/check.cmake)")
        endif()
    endif()
endforeach()
if(NOT FNL_GENERATED_DIR)
    fnl_host_tool(abidump tools/abidump.c)
    target_include_directories(abidump PRIVATE
                               ${CMAKE_CURRENT_SOURCE_DIR}/include)
    if(vulkan IN_LIST FNL_RENDERERS)
        target_include_directories(abidump SYSTEM PRIVATE
            $<TARGET_PROPERTY:Vulkan::Vulkan,INTERFACE_INCLUDE_DIRECTORIES>)
        target_compile_definitions(abidump PRIVATE FNL_ABI_VULKAN)
    endif()
    if(d3d12 IN_LIST FNL_RENDERERS)
        target_compile_definitions(abidump PRIVATE FNL_ABI_D3D12)
    endif()
    add_custom_command(
        OUTPUT ${FNL_GEN_DIR}/abi_checked.stamp
        BYPRODUCTS ${FNL_GEN_DIR}/fenestal.abi
        COMMAND abidump ${FNL_GEN_DIR}/fenestal.abi
        COMMAND ${CMAKE_COMMAND} -DMAJOR=${PROJECT_VERSION_MAJOR}
                -DABI=${FNL_GEN_DIR}/fenestal.abi
                -DSYMS=${FNL_GEN_DIR}/fenestal.syms
                -DBASE_ABI=${_abi_dir}/${_abi_layout}.abi
                -DBASE_SYMS=${_abi_dir}/${_abi_syms}.syms
                -P ${_abi_dir}/check.cmake
        COMMAND ${CMAKE_COMMAND} -E touch ${FNL_GEN_DIR}/abi_checked.stamp
        DEPENDS abidump ${FNL_GEN_DIR}/fenestal.syms
                ${_abi_dir}/${_abi_layout}.abi ${_abi_dir}/${_abi_syms}.syms
                ${_abi_dir}/check.cmake
        COMMENT "Checking the public ABI against tools/abi"
        VERBATIM)
    list(APPEND FNL_GEN_FILES ${FNL_GEN_DIR}/abi_checked.stamp)
else()
    add_custom_command(
        OUTPUT ${FNL_GEN_DIR}/syms_checked.stamp
        COMMAND ${CMAKE_COMMAND} -DMAJOR=${PROJECT_VERSION_MAJOR}
                -DSYMS=${FNL_GEN_DIR}/fenestal.syms
                -DBASE_SYMS=${_abi_dir}/${_abi_syms}.syms
                -P ${_abi_dir}/check.cmake
        COMMAND ${CMAKE_COMMAND} -E touch ${FNL_GEN_DIR}/syms_checked.stamp
        DEPENDS ${FNL_GEN_DIR}/fenestal.syms ${_abi_dir}/${_abi_syms}.syms
                ${_abi_dir}/check.cmake
        COMMENT "Checking the export list against tools/abi"
        VERBATIM)
    list(APPEND FNL_GEN_FILES ${FNL_GEN_DIR}/syms_checked.stamp)
endif()

# ---- Fuzz harnesses ---------------------------------------------------------
# The parsers that take another program's bytes, each behind libFuzzer's entry
# point (tools/fuzz/). Every native tree builds each against replay.c and runs
# it over the committed corpus and a fixed-seed run of damaged copies, so the
# DESIGN's campaigns are a regression net and not a paragraph. Instrumented
# where the tree is, as verifykeymap is and for its reason.
#
# The clang trees also build each against libFuzzer, with ASan and UBSan, for
# a campaign: built so that they keep compiling, never run by the build.
#
#   build/linux/linux-x86_64-v2/clang/fuzz_keymap_lf -max_total_time=600 \
#       tools/fuzz/corpus/keymap
#
# FNL_FUZZ_RUNS scales the damaged copies; the counts below are what keeps
# the asan tree's run to a few seconds a harness.
set(FNL_FUZZ_RUNS 1 CACHE STRING "Multiplier on the in-build fuzz runs")
set(FNL_FUZZ_DIR ${CMAKE_CURRENT_SOURCE_DIR}/tools/fuzz)
if(FNL_CHECKS_BUILT)
    set(_fuzz_keymap_src tools/fuzz/fuzz_keymap.c src/backend/keymap.c
                         src/backend/keymap_xkb.c)
    set(_fuzz_rules_src  tools/fuzz/fuzz_rules.c src/backend/keymap.c
                         src/backend/keymap_xkb.c src/backend/keymap_rules.c)
    set(_fuzz_font_src   tools/fuzz/fuzz_font.c)
    set(_fuzz_text_src   tools/fuzz/fuzz_text.c src/core/text_measure.c
                         src/core/text_glyphs.c src/core/error.c
                         ${FNL_FONT_STUB})
    set(_fuzz_json_src   tools/fuzz/fuzz_json.c src/core/json.c)
    set(_fuzz_edid_src   tools/fuzz/fuzz_edid.c
                         src/backend/kms/kms_edid.c)
    set(_fuzz_keymap_runs 3000)
    set(_fuzz_rules_runs  3000)
    set(_fuzz_font_runs   10000)
    set(_fuzz_text_runs   20000)
    set(_fuzz_json_runs   20000)
    set(_fuzz_edid_runs   20000)

    set(_fuzz_lf FALSE)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
        # A probe of its own: libFuzzer brings main(), so the stock flag
        # check's program would define it twice.
        set(CMAKE_REQUIRED_FLAGS -fsanitize=fuzzer)
        check_c_source_compiles("
            #include <stddef.h>
            #include <stdint.h>
            int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n);
            int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
            { return d && n ? 0 : 0; }" FNL_HAS_LIBFUZZER_MAIN)
        unset(CMAKE_REQUIRED_FLAGS)
        set(_fuzz_lf ${FNL_HAS_LIBFUZZER_MAIN})
    endif()

    foreach(_h keymap rules font text json edid)
        fnl_host_tool(fuzz_${_h} SANITIZED ${_fuzz_${_h}_src}
                      tools/fuzz/replay.c)
        if(_h MATCHES "^(json|text|edid)$" AND NOT MSVC)
            # json_num() asks isfinite(), which FreeBSD's libc has in libm,
            # and a character's resampling floorf(), and the EDID's exp2().
            target_link_libraries(fuzz_${_h} PRIVATE m)
        endif()
        if(_h MATCHES "^edid$")
            if(FNL_DRM_INCLUDE_DIR)
                target_include_directories(fuzz_${_h} PRIVATE
                    ${FNL_DRM_INCLUDE_DIR})
            endif()
            if(LIBDRM_INCLUDE_DIRS)
                target_include_directories(fuzz_${_h} PRIVATE
                    ${LIBDRM_INCLUDE_DIRS})
            endif()
        endif()
        set(_targets fuzz_${_h})
        # Built for a hand to run, and so this tree's own alone.
        if(_fuzz_lf AND FNL_IS_TOP_LEVEL)
            add_executable(fuzz_${_h}_lf ${_fuzz_${_h}_src})
            set(_san -fsanitize=fuzzer,address,undefined)
            target_compile_options(fuzz_${_h}_lf PRIVATE -O1 -g ${_san}
                                   $<$<COMPILE_LANGUAGE:C>:${FNL_WARNINGS}>)
            target_link_options(fuzz_${_h}_lf PRIVATE ${_san})
            list(APPEND _targets fuzz_${_h}_lf)
        endif()
        foreach(_t ${_targets})
            target_include_directories(${_t} PRIVATE ${FNL_GEN_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/src
                ${CMAKE_CURRENT_SOURCE_DIR}/tools
                ${CMAKE_CURRENT_SOURCE_DIR}/include)
            add_dependencies(${_t} fenestal_font)
        endforeach()

        math(EXPR _runs "${_fuzz_${_h}_runs} * ${FNL_FUZZ_RUNS}")
        string(APPEND FNL_CHECK_LINES
               "fuzz_${_h} corpus/${_h} -runs=${_runs}\n")
        if(NOT FNL_CHECKS_RUN)
            continue()
        endif()
        file(GLOB _corpus CONFIGURE_DEPENDS ${FNL_FUZZ_DIR}/corpus/${_h}/*)
        add_custom_command(
            OUTPUT ${FNL_GEN_DIR}/fuzz_${_h}.stamp
            COMMAND fuzz_${_h} ${FNL_FUZZ_DIR}/corpus/${_h} -runs=${_runs}
            COMMAND ${CMAKE_COMMAND} -E touch ${FNL_GEN_DIR}/fuzz_${_h}.stamp
            DEPENDS fuzz_${_h} ${_corpus}
            COMMENT "Fuzzing ${_h}: the corpus and ${_runs} damaged copies"
            VERBATIM)
        list(APPEND FNL_GEN_FILES ${FNL_GEN_DIR}/fuzz_${_h}.stamp)
    endforeach()
endif()
if(FNL_CHECKS_BUILT)
    # A program and its arguments a line, the corpus as a path under the
    # directory the programs are run from; staged, as every file written
    # at configure is, so that a re-configure touches nothing.
    file(WRITE ${FNL_GEN_DIR}/checks.txt.in "${FNL_CHECK_LINES}")
    execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${FNL_GEN_DIR}/checks.txt.in ${FNL_GEN_DIR}/checks.txt)
endif()

embed_shader(text.vert text_vert_spv)
embed_shader(text.frag text_frag_spv)
# Twice from one source: the subpixel variant needs dual-source blending, an
# optional device feature, so text.c picks between them at pipeline creation.
embed_shader(text.frag text_frag_lcd_spv text.frag.lcd SUBPIXEL)
embed_shader(shape.vert shape_vert_spv)
embed_shader(shape.frag shape_frag_spv)
embed_shader(rect.vert rect_vert_spv)
embed_shader(rect.frag rect_frag_spv)
# A caller's picture placed at a rectangle, on every renderer. See
# shaders/image.vert and fnl_overlay_image().
embed_shader(image.vert image_vert_spv)
embed_shader(image.frag image_frag_spv)
# One covering triangle, and the fetch that puts the scene image back on the
# window. See src/renderer/vulkan/frame.c.
embed_shader(fullscreen.vert fullscreen_vert_spv)
embed_shader(blit.frag blit_frag_spv)
# The window's linear image into a PQ swapchain: HDR's last pass on Vulkan,
# and the one place ST 2084 exists. See shaders/encode.frag.
embed_shader(encode.frag encode_frag_spv)
# A post-process over the finished scene. See DESIGN.md's *Antialiasing*.
embed_shader(mlaa.frag mlaa_frag_spv)
# The supersampled scene onto its resolution: the area filter
# fnl_set_supersample() resolves through. See DESIGN *Supersampling*.
embed_shader(ssaa.frag ssaa_frag_spv)
# The scene onto the window, resolved against the frames before it, at the
# offset each was rasterised at: FNL_AA_TAAU, which every renderer draws
# (FnlRendererVtbl::temporal_upscale).
embed_shader(taau.frag taau_frag_spv)
# The program's picture, filtered into the scene: fenestal.h *the pixel
# scene*, drawn by every renderer from shaders/fullscreen.vert.
embed_shader(pixels.frag pixels_frag_spv)

# ---- The checkout's own checks ----------------------------------------------
# The layering, the tables, the API reference, the source zips and the
# keysym table no compiler compares (tools/check-layering.c,
# tools/check-tables.c, tools/check-abidump.c, tools/check-version-map.c,
# tools/mkapidoc.c, tools/mkdist.c, tools/mkkeysyms.c), built for the host
# that runs them: build.sh runs them after a build that succeeds, from
# build/<group>/<tree>/<variant>/, where four levels up is the tree's top.
# A cross tree and a Windows host build none of them, and a consumer's
# build only the one the build itself runs.
if(NOT CMAKE_CROSSCOMPILING AND NOT WIN32)
    # The name has a dash in both halves, where the others take an
    # underscore in the target's.
    add_executable(check_version_map tools/check-version-map.c)
    set_target_properties(check_version_map PROPERTIES OUTPUT_NAME
                          check-version-map)
    target_compile_options(check_version_map PRIVATE ${FNL_WARNINGS}
                           ${FNL_PREFIX_MAP})
    # It runs during the build, after the shared object's link, so it is
    # uninstrumented as every tool that does is: a checker tree's own report
    # from it would fail that link.
    if(FNL_HAS_NO_SANITIZE)
        target_compile_options(check_version_map PRIVATE -fno-sanitize=all)
        target_link_options(check_version_map PRIVATE -fno-sanitize=all)
    endif()
endif()
if(NOT CMAKE_CROSSCOMPILING AND NOT WIN32 AND FNL_IS_TOP_LEVEL)
    foreach(_t layering tables abidump)
        add_executable(check_${_t} tools/check-${_t}.c)
        set_target_properties(check_${_t} PROPERTIES OUTPUT_NAME
                              check-${_t})
        target_compile_options(check_${_t} PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
    endforeach()
    add_executable(mkapidoc tools/mkapidoc.c)
    target_compile_options(mkapidoc PRIVATE ${FNL_WARNINGS}
                           ${FNL_PREFIX_MAP})
    # Run by hand, a few times a decade, to regenerate the tracked table.
    add_executable(mkkeysyms tools/mkkeysyms.c)
    target_compile_options(mkkeysyms PRIVATE ${FNL_WARNINGS}
                           ${FNL_PREFIX_MAP})
    # The packs are zlib's deflate; a host without the headers builds no
    # mkdist and packs nothing, and build.sh says so.
    find_package(ZLIB QUIET)
    if(ZLIB_FOUND)
        add_executable(mkdist tools/mkdist.c)
        target_link_libraries(mkdist PRIVATE ZLIB::ZLIB)
        target_compile_options(mkdist PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
    endif()
    # The brand kit (docs/brand), run by hand as mkkeysyms is: HarfBuzz
    # shapes and draws its type, rsvg-convert, run, makes its PNGs, and
    # libpng reads the app icon's back for the C header of its pixels. A
    # host without either's headers builds none; the kit is tracked.
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(HARFBUZZ QUIET IMPORTED_TARGET harfbuzz)
        pkg_check_modules(LIBPNG QUIET IMPORTED_TARGET libpng)
    endif()
    if(HARFBUZZ_FOUND AND LIBPNG_FOUND)
        add_executable(mkbrand tools/mkbrand.c tools/fetchlib.c)
        target_link_libraries(mkbrand PRIVATE PkgConfig::HARFBUZZ
                              PkgConfig::LIBPNG m)
        target_compile_options(mkbrand PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
    endif()
    # The fetch tools: the pinned downloads and archives of the cross
    # trees, and the Linux and macOS packagers, built where they run;
    # build.sh compiles one with cc alone on a host that has built none.
    # The two JSON readers are tools/drive's.
    add_executable(dxc tools/dxc.c tools/fetchlib.c)
    add_executable(msvc_sdk tools/msvc_sdk.c tools/fetchlib.c)
    add_executable(macos_sdk tools/macos_sdk.c tools/fetchlib.c)
    add_executable(moltenvk tools/moltenvk.c tools/fetchlib.c)
    add_executable(macos_universal tools/macos_universal.c tools/fetchlib.c)
    add_executable(linuxpack tools/linuxpack.c tools/fetchlib.c)
    add_executable(macpack tools/macpack.c tools/fetchlib.c)
    add_executable(freebsd_sysroot tools/freebsd_sysroot.c tools/fetchlib.c
                   tools/fetchjson.c tools/drive/json.c)
    add_executable(vulkan_macos tools/vulkan_macos.c tools/fetchlib.c
                   tools/fetchjson.c tools/drive/json.c)
    foreach(_t freebsd_sysroot vulkan_macos)
        target_include_directories(${_t} PRIVATE tools/drive)
        # json.c's floor() is a call under clang where gcc folds it.
        target_link_libraries(${_t} PRIVATE m)
    endforeach()
    foreach(_t dxc msvc_sdk macos_sdk moltenvk macos_universal linuxpack macpack
             freebsd_sysroot vulkan_macos)
        target_compile_options(${_t} PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
    endforeach()
endif()

# ---- The library ----------------------------------------------------------
# Layered: src/core names no window server and no graphics API, and
# tools/check-layering.c is the check that it does not.
#
# keymap.c is what the Linux backends share for text entry: both window
# servers hand over keysyms and leave the layout to the client, and the bare
# display has nobody to apply one. Windows and macOS deliver characters and
# have no use for it. keymap_xkb.c reads a keymap as text, which is how
# Wayland sends one and how xkeyboard-config keeps them; keymap_rules.c
# turns the console's names into those files, which only KMS has to.
if(FNL_BACKEND STREQUAL win32)
    set(FNL_BACKEND_SOURCES src/backend/win32/win32.c
                            src/backend/win32/win32_rawin.c)
elseif(FNL_BACKEND STREQUAL cocoa)
    set(FNL_BACKEND_SOURCES src/backend/cocoa/cocoa.m)
else()
    set(FNL_BACKEND_SOURCES src/backend/keymap.c)
    if(wayland IN_LIST FNL_BACKENDS OR kms IN_LIST FNL_BACKENDS)
        list(APPEND FNL_BACKEND_SOURCES src/backend/keymap_xkb.c)
    endif()
    if(wayland IN_LIST FNL_BACKENDS)
        list(APPEND FNL_BACKEND_SOURCES src/backend/wayland/wayland.c
                                        src/backend/wayland/wl_output_hdr.c
                                        src/backend/wayland/wl_dyn.c)
    endif()
    if(x11 IN_LIST FNL_BACKENDS)
        list(APPEND FNL_BACKEND_SOURCES src/backend/x11/xcb_dyn.c
                                        src/backend/x11/x11.c
                                        src/backend/x11/x11_ext.c
                                        src/backend/x11/x11_keys.c
                                        src/backend/x11/x11_clipboard.c)
    endif()
    if(kms IN_LIST FNL_BACKENDS)
        list(APPEND FNL_BACKEND_SOURCES src/backend/keymap_rules.c
                                        src/backend/kms/kms.c
                                        src/backend/kms/kms_edid.c
                                        src/backend/kms/kms_atomic.c)
        # The NVIDIA/nouveau move is Linux's: sysfs, systemd's socket and
        # the module loader's tree. FreeBSD's KMS vtable names no-op entries.
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            list(APPEND FNL_BACKEND_SOURCES src/backend/kms/kms_driver.c)
        endif()
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
        # poll()/pipe for the pump, the Linux header's epoll/eventfd being
        # that system's alone.
        list(APPEND FNL_BACKEND_SOURCES src/backend/loop_bsd.c)
    endif()
endif()

# The bridge is a (backend, renderer) pair and a translation unit of its
# own, so that choosing it is a file name here and not an #ifdef in a file
# that would then need both backends' headers: one for each backend the
# build has, each a table the renderer looks up by the backend that opened
# (VkBridge).
set(_fnl_vk_bridges)
foreach(_p IN LISTS FNL_BACKENDS)
    list(APPEND _fnl_vk_bridges src/renderer/vulkan/surface_${_p}.c)
endforeach()
# Every renderer the build has, each its own directory; a build of several
# links them side by side, each behind its table (renderer.h,
# FNL_RENDERERS(X)). The *_dyn.c and vk_load.c files open each runtime at
# run time.
set(FNL_RENDERER_SOURCES)
if(WIN32 AND (d3d12 IN_LIST FNL_RENDERERS OR vulkan IN_LIST FNL_RENDERERS))
    # What DXGI says of the window's monitor, which both renderers ask.
    list(APPEND FNL_RENDERER_SOURCES src/renderer/d3d12/output.c)
endif()
if(d3d12 IN_LIST FNL_RENDERERS)
    list(APPEND FNL_RENDERER_SOURCES src/renderer/d3d12/device.c
                                     src/renderer/d3d12/frame.c
                                     src/renderer/d3d12/target.c
                                     src/renderer/d3d12/overlay.c
                                     src/renderer/d3d12/pixels.c
                                     src/renderer/d3d12/surface_win32.c)
endif()
if(metal IN_LIST FNL_RENDERERS)
    list(APPEND FNL_RENDERER_SOURCES src/renderer/metal/device.m
                                     src/renderer/metal/frame.m
                                     src/renderer/metal/target.m
                                     src/renderer/metal/overlay.m
                                     src/renderer/metal/pixels.m
                                     src/renderer/metal/surface_cocoa.m)
endif()
if(vulkan IN_LIST FNL_RENDERERS)
    list(APPEND FNL_RENDERER_SOURCES src/renderer/vulkan/device.c
                                     src/renderer/vulkan/vk_load.c
                                     src/renderer/vulkan/swapchain.c
                                     src/renderer/vulkan/scene_target.c
                                     src/renderer/vulkan/pipeline.c
                                     src/renderer/vulkan/frame.c
                                     src/renderer/vulkan/text.c
                                     src/renderer/vulkan/overlay.c
                                     src/renderer/vulkan/pixels.c
                                     ${_fnl_vk_bridges})
endif()

if(FNL_DEV_TOOLS)
    set(_fnl_mcp src/core/mcp.c)
else()
    set(_fnl_mcp src/core/mcp_none.c)
endif()
set(FNL_CORE_SOURCES
    src/core/app.c src/core/error.c src/core/frame.c
    src/core/decor.c src/core/text_measure.c src/core/text_atlas.c
    src/core/text_glyphs.c src/core/glyph_atlas.c
    src/core/draw.c
    src/core/overlay.c src/core/api_overlay.c src/core/api_state.c
    src/core/icon.c
    src/core/events.c src/core/controls.c src/core/echo.c
    src/core/fault.c src/core/drivers.c src/core/env.c src/core/rank.c
    src/core/parts.c src/core/metrics.c src/core/json.c src/core/binding.c
    ${_fnl_mcp} src/core/pixels.c src/core/prepare.c src/core/watch.c
    src/core/readback.c)

# The audio streams (fenestal.h *audio*): the system's own service, its
# runtime opened at run time so nothing joins the link line, and a null
# stream that keeps time where there is none; and the voices mixed into a
# stream (*audio voices*), the same on every system.
set(FNL_AUDIO_SOURCES src/audio/audio.c src/audio/mixer.c)
if(WIN32)
    list(APPEND FNL_AUDIO_SOURCES src/audio/wasapi.c)
elseif(APPLE)
    list(APPEND FNL_AUDIO_SOURCES src/audio/coreaudio.c)
else()
    list(APPEND FNL_AUDIO_SOURCES src/audio/pipewire.c)
endif()

# The gamepads and joysticks (fenestal.h *gamepads and joysticks*): the
# slots and the events, the same on every system, and the system's reader --
# evdev on Linux and FreeBSD, XInput on Windows, GameController on macOS --
# each opened at run time, so nothing joins the link line.
set(FNL_PAD_SOURCES src/pad/pad.c)
if(WIN32)
    list(APPEND FNL_PAD_SOURCES src/pad/xinput.c)
elseif(APPLE)
    list(APPEND FNL_PAD_SOURCES src/pad/gamecontroller.m)
else()
    list(APPEND FNL_PAD_SOURCES src/pad/evdev.c)
endif()

set(FNL_SOURCES
    ${FNL_CORE_SOURCES} ${FNL_AUDIO_SOURCES} ${FNL_PAD_SOURCES}
    ${FNL_BACKEND_SOURCES}
    ${FNL_RENDERER_SOURCES}
    ${FNL_FONT_STUB} ${FNL_LICENCE_STUB}
    ${FNL_PROTO_SRCS} ${FNL_GEN_FILES})

# Built once into an OBJECT library and linked into both an archive and a
# shared object, so the two cannot differ in sources or flags. Position
# independent because the shared build needs it; that costs the static build
# a register on x86-64, which is cheaper than compiling everything twice.
add_library(fenestal_objects OBJECT ${FNL_SOURCES})
add_dependencies(fenestal_objects fenestal_font)
set_target_properties(fenestal_objects PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    # The objects are the DLL's and the archive's. Compiled for the static
    # runtime they call it by its plain names, which the DLL runtime's import
    # libraries answer too, and /Zl names neither in the object: the archive
    # links into a /MD program as into a /MT one, with that program's runtime
    # and not a second beside it.
    set_target_properties(fenestal_objects PROPERTIES
                          MSVC_RUNTIME_LIBRARY "${FNL_MSVC_RUNTIME}")
    target_compile_options(fenestal_objects PRIVATE
                           $<$<COMPILE_LANGUAGE:C>:/Zl>)
endif()
# FNL_BUILD turns FNL_API into an export, and the visibility preset is what
# makes that mean something: without it every symbol is exported anyway.
#
# Not on Windows, where an export is a directive compiled into the object and
# these objects are the archive's as well: a program linking fenestal::static
# would export the whole API from its own image. There the objects are built
# plain and the DLL's exports are a list -- see fenestal.def below.
if(WIN32)
    target_compile_definitions(fenestal_objects PRIVATE FNL_STATIC)
else()
    target_compile_definitions(fenestal_objects PRIVATE FNL_BUILD)
endif()
if(NOT FNL_DEV_TOOLS)
    target_compile_definitions(fenestal_objects PRIVATE FNL_NO_DEV_TOOLS)
endif()
set_target_properties(fenestal_objects PROPERTIES C_VISIBILITY_PRESET hidden
                      OBJC_VISIBILITY_PRESET hidden)
# The Objective-C is ARC's: AppKit's and Metal's objects are owned by the
# compiler's rules, and the C state holds them as owned `void *` where it
# must (src/backend/cocoa/cocoa_state.h).
if(APPLE)
    target_compile_options(fenestal_objects PRIVATE
                           $<$<COMPILE_LANGUAGE:OBJC>:-fobjc-arc>)
endif()
# mingw's default code model reaches extern data through a .refptr.<name>
# pointer slot in a COMDAT section, and a program holds one slot per name:
# the linker keeps one copy and discards the rest. The archive makes our
# symbols local (below), so the library's slot for, say, __stack_chk_guard
# is then discarded in favour of the program's while our code still points
# into it -- every stack canary reads garbage, and __stack_chk_fail recurses
# until the stack is gone. The small model addresses data directly, which a
# DLL or an executable under 2 GB, which is every one, can. mingw's alone:
# MSVC makes no .refptr slots, and its archive is not localised (below).
if(MINGW)
    target_compile_options(fenestal_objects PRIVATE
                           $<$<COMPILE_LANGUAGE:C>:-mcmodel=small>)
endif()
target_compile_options(fenestal_objects PRIVATE
                       $<$<COMPILE_LANGUAGE:C,OBJC>:${FNL_PREFIX_MAP}>)
# What a consumer of either library inherits -- the public headers and the
# system's libraries -- on a target of its own. Not by linking the object
# library: an object library linked directly hands over its objects as well,
# and the archive is built from one partially linked object instead (below).
add_library(fenestal_usage INTERFACE)
target_include_directories(fenestal_usage INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_link_libraries(fenestal_objects PUBLIC fenestal_usage)
# tools/ for font_codec.h, the blob's container format: written by mkfont and
# decoded here, and one definition is how the two cannot drift.
target_include_directories(fenestal_objects PRIVATE ${FNL_GEN_DIR}
                           ${CMAKE_CURRENT_SOURCE_DIR}/src
                           ${CMAKE_CURRENT_SOURCE_DIR}/tools)
if(FNL_DRM_INCLUDE_DIR)
    # FreeBSD's <drm/drm.h> forwarding headers (the libdrm include itself is
    # added with the backend's below).
    target_include_directories(fenestal_objects PRIVATE
                               ${FNL_DRM_INCLUDE_DIR})
endif()
# The runtimes are each one's headers here, and none is on the link line:
# what is not part of the system is opened at run time (src/core/dynlib.h),
# so a machine missing one still loads the program and steps past the
# backend or the renderer that wanted it. What a consumer links is the system's
# own: libc's dlopen (CMAKE_DL_LIBS: nothing from glibc 2.34, libdl before
# it), m and pthread on Linux; user32, gdi32, ws2_32 and Direct3D 12's DLLs,
# part of every Windows 10, on Windows; the frameworks on macOS.
function(fnl_headers_of target)
    target_include_directories(fenestal_objects SYSTEM PRIVATE
        $<TARGET_PROPERTY:${target},INTERFACE_INCLUDE_DIRECTORIES>)
    target_compile_options(fenestal_objects PRIVATE
        $<TARGET_PROPERTY:${target},INTERFACE_COMPILE_OPTIONS>)
endfunction()
foreach(_g IN LISTS FNL_RENDERERS)
    string(TOUPPER ${_g} _G)
    target_compile_definitions(fenestal_objects PRIVATE FNL_HAVE_RENDERER_${_G})
endforeach()
if(NOT WIN32)
    # MSVC has no separate math library; its CRT carries it.
    target_link_libraries(fenestal_usage INTERFACE m)
    target_link_libraries(fenestal_usage INTERFACE ${CMAKE_DL_LIBS})
endif()
if(d3d12 IN_LIST FNL_RENDERERS)
    # The runtime and DXGI; dxguid for the interface ids, a static library.
    target_link_libraries(fenestal_usage INTERFACE d3d12 dxgi dxguid)
elseif(WIN32)
    # DXGI alone, for what it says of the monitor (d3d12/output.c).
    target_link_libraries(fenestal_usage INTERFACE dxgi dxguid)
endif()
if(metal IN_LIST FNL_RENDERERS)
    # The framework, which is the runtime: a Mac has Metal as it has AppKit.
    target_link_libraries(fenestal_usage INTERFACE "-framework Metal")
endif()
if(vulkan IN_LIST FNL_RENDERERS)
    fnl_headers_of(Vulkan::Vulkan)
    # And a consumer's, since fnl_vulkan.h includes <vulkan/vulkan.h>: the
    # headers come with the library and the loader with nothing, as a scene
    # reaches Vulkan through FnlVulkanGpu::get_instance_proc_addr. Read now
    # rather than named by a generator expression, which a consumer's
    # directory would evaluate where the imported target may not be seen.
    get_target_property(_vk_usage_inc Vulkan::Vulkan
                        INTERFACE_INCLUDE_DIRECTORIES)
    if(_vk_usage_inc)
        target_include_directories(fenestal_usage SYSTEM INTERFACE
                                   ${_vk_usage_inc})
    endif()
endif()
if(NOT FNL_BACKEND MATCHES "^(win32|cocoa)$")
    # Each define puts the backend in backend.h's list (FNL_BACKENDS(X)).
    # PRIVATE because nothing a consumer compiles sees that header. KMS adds
    # nothing beside the render thread: the DRM node and evdev are ioctls
    # against the kernel's UAPI headers on Linux and libdrm's on FreeBSD,
    # and the layout is read from xkeyboard-config's files.
    target_link_libraries(fenestal_usage INTERFACE Threads::Threads)
    foreach(_p IN LISTS FNL_BACKENDS)
        string(TOUPPER ${_p} _P)
        target_compile_definitions(fenestal_objects PRIVATE FNL_HAVE_${_P})
    endforeach()
    if(wayland IN_LIST FNL_BACKENDS)
        fnl_headers_of(PkgConfig::WAYLAND_CLIENT)
    endif()
    if(x11 IN_LIST FNL_BACKENDS)
        fnl_headers_of(PkgConfig::XCB)
    endif()
    if(kms IN_LIST FNL_BACKENDS AND FNL_DRM_INCLUDE_DIR)
        fnl_headers_of(PkgConfig::LIBDRM)
    endif()
elseif(FNL_BACKEND STREQUAL cocoa)
    # AppKit for the window and the events, QuartzCore for the CAMetalLayer
    # the frame goes into -- under Vulkan too, which MoltenVK draws through
    # it. The backend is picked out of backend.h by __APPLE__.
    target_link_libraries(fenestal_usage INTERFACE Threads::Threads
                          "-framework Cocoa" "-framework QuartzCore")
else()
    # user32 for the window, the message loop and the DPI calls; gdi32
    # because a window class wants a cursor; ws2_32 for the MCP port's
    # AF_UNIX socket (src/core/mcp.c). No pthread: see core/thread.h.
    target_link_libraries(fenestal_usage INTERFACE user32 gdi32 ws2_32)
    if(FNL_MSVC_CRT AND FNL_MSVC_SDK)
        # The CRT's and the SDK's own, when the tree is cross-compiled by
        # clang-cl (cmake/windows-msvc-x86_64.cmake). A consumer gets them
        # as it gets the SDK's frameworks on macOS: the target's runtime is
        # part of the sysroot, and a -DCMAKE_C_FLAGS would take a flag's
        # place but not this one.
        foreach(_d ${FNL_MSVC_CRT}/include ${FNL_MSVC_SDK}/include/ucrt
                ${FNL_MSVC_SDK}/include/shared ${FNL_MSVC_SDK}/include/um)
            target_include_directories(fenestal_usage SYSTEM INTERFACE ${_d})
        endforeach()
        foreach(_d ${FNL_MSVC_CRT}/lib/x64 ${FNL_MSVC_SDK}/lib/ucrt/x64
                ${FNL_MSVC_SDK}/lib/um/x64)
            target_link_options(fenestal_usage INTERFACE /libpath:${_d})
        endforeach()
    endif()
endif()

# The exported surface, read out of the public headers at configure time:
# every prototype marked FNL_API. One list for the archive's globals below
# and the DLL's exports further down, so the two cannot differ. A header
# edit re-runs the configure, so a new entry point cannot be missed.
set(FNL_API_SYMBOLS)
set(_fnl_interop)
foreach(_g IN LISTS FNL_RENDERERS)
    list(APPEND _fnl_interop fnl_${_g}.h)
endforeach()
foreach(_h fenestal.h ${_fnl_interop})
    set(_hp ${CMAKE_CURRENT_SOURCE_DIR}/include/fenestal/${_h})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_hp})
    file(READ ${_hp} _text)
    # From the start of a line, where every prototype puts it: unanchored,
    # `#  define FNL_API` matches too and runs on into the next prototype.
    # A newline rather than file(STRINGS), so a prototype may still wrap.
    # An optional FNL_DEPRECATED("...") between FNL_API and the return type
    # is a macro call of its own: left in, the match stops at its '(' and the
    # prototype's name is never read.
    string(REGEX MATCHALL
        "\nFNL_API( FNL_DEPRECATED\\(\"[^\"]*\"\\))?[^;(]*\\(" _protos
        "${_text}")
    foreach(_proto IN LISTS _protos)
        if(_proto MATCHES "(fnl_[a-z0-9_]+)[ \t\r\n]*\\($")
            list(APPEND FNL_API_SYMBOLS ${CMAKE_MATCH_1})
        endif()
    endforeach()
endforeach()
string(REPLACE ";" "\n" _syms "${FNL_API_SYMBOLS}")
file(GENERATE OUTPUT ${FNL_GEN_DIR}/fenestal.syms CONTENT "${_syms}\n")

# ---- The archive: one object, with the API its only globals ---------------
# Linked into one relocatable object first and then every symbol that is not
# the API made local, so a program linking fenestal::static meets fnl_* and
# nothing else: no app_event, create_swapchain or text_width of ours to
# collide with one of its own, or worse, to be silently interposed by it.
# The shared object needs none of this; its exports are the version script's
# and the visibility preset's.
#
# Where gcc's LTO built the objects, the partial link is the LTO link
# (-flinker-output=nolto-rel): the archive carries code optimised across the
# library's files, as the shared object does, and no IR -- which is also why
# it no longer needs fat objects to be linkable by another compiler. Other
# compilers link the machine code and drop whatever IR rode along.
#
# binutils' PE ld, for clang's MinGW tree alone: lld's MinGW driver, which
# llvm-mingw links with, has no -r. build.sh finds it, and the objcopy to
# match, and passes both.
fnl_setting(FNL_MINGW_LD FILEPATH "" "binutils' PE ld, for clang's MinGW")
if(MSVC)
    # No relocatable link and no objcopy: the archive is the objects
    # themselves, and the internals a consumer could collide with are
    # global in it. The DLL's surface is still the API alone, through the
    # .def below. The one relaxation the MSVC tree takes; DESIGN says so.
    add_library(fenestal_static STATIC $<TARGET_OBJECTS:fenestal_objects>)
    add_library(fenestal_shared SHARED $<TARGET_OBJECTS:fenestal_objects>)
    set_target_properties(fenestal_static fenestal_shared PROPERTIES
                          LINKER_LANGUAGE C)
    # Its objects name no runtime (/Zl, above), so the link does.
    target_link_options(fenestal_shared PRIVATE ${FNL_MSVC_RUNTIME_LIBS}
                        ${FNL_MSVC_RUNTIME_LINK})
else()
set(FNL_PARTIAL
    ${CMAKE_CURRENT_BINARY_DIR}/fenestal_partial${CMAKE_C_OUTPUT_EXTENSION})
set(_fnl_r_lto -fno-lto)
if(FNL_IPO_OK AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
    set(_cfg "$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,")
    string(APPEND _cfg "$<CONFIG:MinSizeRel>>")
    set(_on "-flto=auto$<SEMICOLON>-flinker-output=nolto-rel")
    set(_fnl_r_lto "$<IF:${_cfg},${_on},-fno-lto>")
endif()
#
# Mach-O has no such pair: ld64.lld makes no relocatable object and there is
# no objcopy for the symbols. So on macOS the library's objects are LLVM
# bitcode (-flto=full, below), and the archive's one object is made from
# that: merged into one module by llvm-link, every symbol but the API made
# internal by opt -- and the code no longer reached dropped -- and compiled
# to machine code, optimised as one unit as gcc's partial link is. The
# Objective-C classes go internal with the rest: the runtime finds them
# through their sections, never by symbol.
if(APPLE)
    set(_mt_opt "$<IF:$<CONFIG:Debug>,-O0,-O3>")
    add_custom_command(
        OUTPUT ${FNL_PARTIAL}
        COMMAND ${FNL_LLVM_LINK} $<TARGET_OBJECTS:fenestal_objects>
                -o ${FNL_PARTIAL}.bc
        COMMAND ${FNL_LLVM_OPT} -passes=internalize,globaldce
                -internalize-public-api-file=${FNL_GEN_DIR}/fenestal.syms
                ${FNL_PARTIAL}.bc -o ${FNL_PARTIAL}.int.bc
        COMMAND ${CMAKE_C_COMPILER} --target=${CMAKE_C_COMPILER_TARGET}
                -isysroot ${CMAKE_OSX_SYSROOT} ${_mt_opt}
                -c ${FNL_PARTIAL}.int.bc -o ${FNL_PARTIAL}
        COMMAND ${CMAKE_COMMAND} -E remove ${FNL_PARTIAL}.bc
                ${FNL_PARTIAL}.int.bc
        DEPENDS fenestal_objects $<TARGET_OBJECTS:fenestal_objects>
                ${FNL_GEN_DIR}/fenestal.syms
        COMMENT "Linking the archive's one object, the API its only globals"
        COMMAND_EXPAND_LISTS VERBATIM)
    target_compile_options(fenestal_objects PRIVATE
                           $<$<COMPILE_LANGUAGE:C,OBJC>:-flto=full>)
elseif(MINGW AND CMAKE_C_COMPILER_ID MATCHES "Clang")
    # llvm-mingw links with lld's MinGW driver, which has no -r, and
    # llvm-objcopy takes no --keep-global-symbols on COFF: the archive's
    # one object is binutils' ld and objcopy's. Neither knows the CRT, so
    # the msvcrt-flavoured ones a Linux host has will do.
    #
    # Unnamed, each is found as build.sh finds it -- by binutils' name for
    # the target, refused where it answers as LLVM's -- so that a consumer
    # adding this tree names neither. CMAKE_OBJCOPY is llvm-mingw's own
    # unless one was named, and is replaced the same way.
    function(fnl_binutils_pe out tool)
        # The usual path last: llvm-mingw's bin on PATH has an lld by
        # binutils' name, which find_program() would stop at.
        foreach(_cand ${${out}} x86_64-w64-mingw32-${tool}
                /usr/bin/x86_64-w64-mingw32-${tool})
            if(IS_ABSOLUTE "${_cand}")
                set(_p "${_cand}")
            else()
                unset(_fnl_pe_found CACHE)
                find_program(_fnl_pe_found ${_cand})
                set(_p "${_fnl_pe_found}")
                unset(_fnl_pe_found CACHE)
            endif()
            if(NOT _p OR NOT EXISTS "${_p}")
                continue()
            endif()
            execute_process(COMMAND ${_p} --version OUTPUT_VARIABLE _v
                            ERROR_QUIET)
            string(TOUPPER "${_v}" _v)
            if(NOT _v MATCHES "LLD|LLVM")
                set(${out} "${_p}" PARENT_SCOPE)
                return()
            endif()
        endforeach()
        set(${out} "" PARENT_SCOPE)
    endfunction()
    fnl_binutils_pe(FNL_MINGW_LD ld)
    set(_fnl_objcopy ${CMAKE_OBJCOPY})
    fnl_binutils_pe(_fnl_objcopy objcopy)
    if(NOT FNL_MINGW_LD OR NOT _fnl_objcopy)
        message(FATAL_ERROR
            "clang's MinGW link is lld's, which has no relocatable link: "
            "the archive's one object needs binutils' PE ld and objcopy, "
            "x86_64-w64-mingw32-ld and -objcopy on PATH, or "
            "-DFNL_MINGW_LD=... -DCMAKE_OBJCOPY=...")
    endif()
    message(STATUS "binutils: ${FNL_MINGW_LD}, ${_fnl_objcopy}")
    add_custom_command(
        OUTPUT ${FNL_PARTIAL}
        COMMAND ${FNL_MINGW_LD} -r $<TARGET_OBJECTS:fenestal_objects>
                -o ${FNL_PARTIAL}.r
        COMMAND ${_fnl_objcopy} --wildcard -R .llvm.lto
                --keep-global-symbols=${FNL_GEN_DIR}/fenestal.syms
                ${FNL_PARTIAL}.r ${FNL_PARTIAL}
        COMMAND ${CMAKE_COMMAND} -E remove ${FNL_PARTIAL}.r
        DEPENDS fenestal_objects $<TARGET_OBJECTS:fenestal_objects>
                ${FNL_GEN_DIR}/fenestal.syms
        COMMENT "Linking the archive's one object, the API its only globals"
        COMMAND_EXPAND_LISTS VERBATIM)
else()
# clang's AddressSanitizer gives every ELF object a hidden common symbol,
# ___asan_globals_registered, the flag each module constructor tests before
# registering __start_asan_globals..__stop_asan_globals. Made local it is a
# common symbol with no storage, which the program's link places at its
# alignment, 0x8, and every constructor reads that address before main.
# Kept global, it merges with the program's own as in a link of the
# objects, so the range is registered once. A name the object lacks (gcc's
# sanitizer, or none) is ignored.
#
# FNL_ARCH_LINK marks this object with the level it is compiled for, so that
# a program linked with the archive says that it needs it. A property, since
# it is chosen with the instruction set, below.
add_custom_command(
    OUTPUT ${FNL_PARTIAL}
    COMMAND ${CMAKE_C_COMPILER} -r -nostdlib ${_fnl_r_lto}
            $<TARGET_PROPERTY:fenestal_objects,FNL_ARCH_LINK>
            $<TARGET_OBJECTS:fenestal_objects> -o ${FNL_PARTIAL}.r
    COMMAND ${CMAKE_OBJCOPY} --wildcard -R .gnu.lto_*
            -R .gnu.debuglto_* -R .llvm.lto
            --keep-global-symbols=${FNL_GEN_DIR}/fenestal.syms
            --keep-global-symbol=___asan_globals_registered
            ${FNL_PARTIAL}.r ${FNL_PARTIAL}
    COMMAND ${CMAKE_COMMAND} -E remove ${FNL_PARTIAL}.r
    DEPENDS fenestal_objects $<TARGET_OBJECTS:fenestal_objects>
            ${FNL_GEN_DIR}/fenestal.syms
    COMMENT "Linking the archive's one object, the API its only globals"
    COMMAND_EXPAND_LISTS VERBATIM)
endif()
set_source_files_properties(${FNL_PARTIAL} PROPERTIES
                            EXTERNAL_OBJECT TRUE GENERATED TRUE)

add_library(fenestal_static STATIC ${FNL_PARTIAL})
# On Windows the DLL is linked from the archive's one object, not from the
# library's objects: its exports are a .def list (below), which gcc's LTO
# plugin does not count as a reference, so an LTO link of the slim objects
# drops every API function and leaves each export at address 0, with no
# error. The partial link is machine code with the API global, which the
# .def names like any object's. The archive makes that object first: a
# custom command's output in two independent targets is run twice at once
# by a parallel Makefile build.
if(WIN32)
    add_library(fenestal_shared SHARED ${FNL_PARTIAL})
    add_dependencies(fenestal_shared fenestal_static)
    set_target_properties(fenestal_shared PROPERTIES LINKER_LANGUAGE C)
else()
    add_library(fenestal_shared SHARED $<TARGET_OBJECTS:fenestal_objects>)
endif()
endif()
foreach(_t fenestal_static fenestal_shared)
    target_link_libraries(${_t} PUBLIC fenestal_usage)
    if(MSVC)
        # The static archive and the DLL's import library would both be
        # fenestal.lib, the archive's name from its OUTPUT_NAME and the
        # import library's from the default import prefix; the archive takes
        # a name of its own, libfenestal-static.lib. The DLL is
        # libfenestal.dll, as the mingw tree's is, and the import library
        # fenestal.lib, which is what an MSVC consumer writes.
        if("${_t}" STREQUAL "fenestal_static")
            set_target_properties(${_t} PROPERTIES PREFIX "lib"
                                  OUTPUT_NAME fenestal-static)
        else()
            set_target_properties(${_t} PROPERTIES PREFIX "lib"
                                  OUTPUT_NAME fenestal)
        endif()
    else()
        set_target_properties(${_t} PROPERTIES OUTPUT_NAME fenestal)
    endif()
endforeach()
set_target_properties(fenestal_static PROPERTIES LINKER_LANGUAGE C)
# Without FNL_STATIC a consumer of the archive gets dllimport on Windows,
# against symbols in its own image. Carried by the target so nobody has to
# remember it.
target_compile_definitions(fenestal_static INTERFACE FNL_STATIC)
# Before 1.0 a minor release may break the one before it, so the soname
# carries the minor too (libfenestal.so.0.9); from 1.0 the major alone
# (libfenestal.so.1).
if(PROJECT_VERSION_MAJOR EQUAL 0)
    set(_fnl_soversion 0.${PROJECT_VERSION_MINOR})
else()
    set(_fnl_soversion ${PROJECT_VERSION_MAJOR})
endif()
set_target_properties(fenestal_shared PROPERTIES
                      VERSION ${PROJECT_VERSION} SOVERSION ${_fnl_soversion})
# Every symbol the shared object takes from outside resolved at its own
# link, against the system's libraries alone: a runtime called directly
# rather than through its loader (src/core/dynlib.h) fails here, where the
# archive would leave it to a program that may link that runtime itself and
# never notice. ELF only: a DLL is resolved whole by its nature, and ld64
# has the same rule by default. Not under a sanitizer, whose runtime clang
# leaves a shared object to take from the program, wherever a consumer named
# it: in the flags, or as options of the directory that added this one.
get_directory_property(_fnl_cc_opts COMPILE_OPTIONS)
get_directory_property(_fnl_ld_opts LINK_OPTIONS)
set(_fnl_opts "${CMAKE_C_FLAGS};${CMAKE_SHARED_LINKER_FLAGS}")
list(APPEND _fnl_opts ${_fnl_cc_opts} ${_fnl_ld_opts})
if(NOT WIN32 AND NOT APPLE AND NOT "${_fnl_opts}" MATCHES "-fsanitize=")
    target_link_options(fenestal_shared PRIVATE "LINKER:--no-undefined")
endif()
# Whitelist the exported surface; fenestal.map says why the visibility preset
# is not enough. GNU-style linkers only. LINK_DEPENDS so editing the map
# relinks.
include(CheckLinkerFlag)
if(NOT MSVC)
    # MSVC's linker ignores the flag with a warning CMake's probe does not
    # catch, so it is asked of the GNU-style linkers alone.
    # The committed map names every function of every interop header, which
    # a tree of one renderer does not define, and lld refuses a name it does
    # not find (GNU ld does not). So the tree links against the map cut to
    # its own FNL_API_SYMBOLS: the same nodes and order, a line kept only
    # where this tree has the function. The committed map is still the one
    # tools/check-version-map.c proves against the headers.
    set(_map_src ${CMAKE_CURRENT_SOURCE_DIR}/fenestal.map)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_map_src})
    file(STRINGS ${_map_src} _map_lines)
    set(_map_out)
    foreach(_l IN LISTS _map_lines)
        if(_l MATCHES "^[ \t]*(fnl_[a-z0-9_]+);[ \t]*$")
            if(NOT "${CMAKE_MATCH_1}" IN_LIST FNL_API_SYMBOLS)
                continue()
            endif()
        endif()
        string(APPEND _map_out "${_l}\n")
    endforeach()
    # Staged with copy_if_different, as every file written at configure is:
    # build.sh configures on every run, and a map rewritten each time is a
    # shared object linked again, and every program on it, for nothing.
    file(WRITE ${FNL_GEN_DIR}/fenestal.map.in "${_map_out}")
    execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${FNL_GEN_DIR}/fenestal.map.in ${FNL_GEN_DIR}/fenestal.map)
    set(_vs "-Wl,--version-script=${FNL_GEN_DIR}/fenestal.map")
    check_linker_flag(C "${_vs}" _has_version_script)
    if(_has_version_script)
        target_link_options(fenestal_shared PRIVATE "${_vs}")
        set_target_properties(fenestal_shared PROPERTIES
            LINK_DEPENDS ${FNL_GEN_DIR}/fenestal.map)
        # The linker applied it: every fnl_* the object exports carries the
        # node the map puts it in (tools/check-version-map.c). ELF only, and
        # a host tree's alone: a cross tree builds no tool to run.
        if(NOT WIN32 AND NOT APPLE AND TARGET check_version_map)
            add_dependencies(fenestal_shared check_version_map)
            add_custom_command(TARGET fenestal_shared POST_BUILD
                COMMAND $<TARGET_FILE:check_version_map>
                        --root ${CMAKE_CURRENT_SOURCE_DIR}
                        --so $<TARGET_FILE:fenestal_shared>
                        ${FNL_GEN_DIR}/fenestal.map
                COMMENT "Checking the shared object's symbol versions"
                VERBATIM)
        elseif(NOT WIN32 AND NOT APPLE)
            message(STATUS "Cross-compiled: the shared object's symbol "
                           "versions go unchecked")
        endif()
    endif()
endif()
# The runtime a program brings with it, in what this tree links itself.
# mingw's gcc emulates _Thread_local in libgcc's emutls.o, whose locks are
# winpthreads', and takes the DLL of either unless told otherwise: neither
# is part of Windows and nothing ships them, so the loader would look for
# them in the current directory and along PATH, and take whatever file of
# that name it finds. Whole and not libgcc alone, whose option leaves the
# locks to the driver's own -lpthread. gcc's flag; llvm-mingw and MSVC link
# no such runtime.
#
# Not handed on with the library: a C++ program on the shared libstdc++ would
# have two copies of the emulation, and std::call_once keeps its state in
# one of them. README says what a consumer's own link wants.
set(FNL_RUNTIME_LINK)
if(MINGW AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
    set(FNL_RUNTIME_LINK -static)
endif()
# The DLL's exports: the same list as the archive's globals.
if(WIN32)
    set(_def "EXPORTS\n")
    foreach(_sym IN LISTS FNL_API_SYMBOLS)
        string(APPEND _def "    ${_sym}\n")
    endforeach()
    file(GENERATE OUTPUT ${FNL_GEN_DIR}/fenestal.def CONTENT "${_def}")
    # link.exe wants a module-definition file named by /DEF: and refuses it
    # as a bare input (LNK1107); mingw's ld takes it as the input it is.
    if(MSVC)
        target_link_options(fenestal_shared PRIVATE
                            "/DEF:${FNL_GEN_DIR}/fenestal.def")
    else()
        target_link_options(fenestal_shared PRIVATE ${FNL_GEN_DIR}/fenestal.def)
    endif()
    set_property(TARGET fenestal_shared APPEND PROPERTY
                 LINK_DEPENDS ${FNL_GEN_DIR}/fenestal.def)
    target_link_options(fenestal_shared PRIVATE ${FNL_RUNTIME_LINK})
endif()
# The names a consumer writes: fenestal::fenestal is the shared object and
# fenestal::static the archive. Namespaced because CMake treats a name with
# `::` as a target and nothing else, so a typo fails at configure where a bare
# `fenestal` that matched no target would reach the linker as -l.
add_library(fenestal ALIAS fenestal_shared)
add_library(fenestal::fenestal ALIAS fenestal_shared)
add_library(fenestal::static ALIAS fenestal_static)
# The headers alone, for a program that reads the API's types and constants
# and calls nothing -- a planner or a packer that links no window system,
# built for the target as the library is (in a cross tree a tool the build
# runs on its host is a project of its own): the include directories
# fenestal_usage hands on (Vulkan's for fnl_vulkan.h, the SDK's under
# clang-cl), and none of its libraries.
add_library(fenestal_headers INTERFACE)
target_include_directories(fenestal_headers INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_include_directories(fenestal_headers SYSTEM INTERFACE
    $<TARGET_PROPERTY:fenestal_usage,INTERFACE_SYSTEM_INCLUDE_DIRECTORIES>)
add_library(fenestal::headers ALIAS fenestal_headers)

# ---- A pkg-config file for a build that is not CMake's ---------------------
# The supported way in is add_subdirectory() above, and nothing is installed.
# A project that builds with its own Makefile still needs the include path and
# the archive's private dependencies written down somewhere, and that is what
# pkg-config is for. This one is written into the build tree beside the library
# and installs nothing, so the rule above holds:
#
#     PKG_CONFIG_PATH=<this dir> pkg-config --cflags --libs fenestal
#     PKG_CONFIG_PATH=<this dir> pkg-config --static --libs fenestal
#
# The two libraries have the same name, so --static is what brings the system
# libraries an archive does not carry. The Unix trees only: a Windows
# consumer links what CMake hands it, and a Mac one wants the frameworks by
# name. CMAKE_DL_LIBS is empty on glibc 2.34 and on FreeBSD, which is why
# the flag is written from it and not spelled -ldl.
if(NOT WIN32 AND NOT APPLE)
    set(_fnl_pc_vk_inc "")
    if(vulkan IN_LIST FNL_RENDERERS AND _vk_usage_inc)
        list(JOIN _vk_usage_inc " -I" _fnl_pc_vk_inc)
        set(_fnl_pc_vk_inc " -I${_fnl_pc_vk_inc}")
    endif()
    set(FNL_PC_LIBS "-lm -lpthread")
    if(CMAKE_DL_LIBS)
        list(JOIN CMAKE_DL_LIBS " -l" _fnl_dl)
        string(APPEND FNL_PC_LIBS " -l${_fnl_dl}")
    endif()
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/cmake/fenestal.pc.in
                   ${CMAKE_CURRENT_BINARY_DIR}/fenestal.pc @ONLY)
endif()

# ---- The example ----------------------------------------------------------
# A client of the library: it includes only the public headers, and linking
# it is what proves they stand alone. It compiles its own shaders with its
# own loop and not embed_shader(), because a caller is not expected to reuse
# this file's functions and this is what one would have to write.
set(TESTBED_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/testbed)
file(MAKE_DIRECTORY ${TESTBED_GEN_DIR})
set(TESTBED_SHADER_HDRS)
# One header per shader for every renderer the build has, each a name of its
# own so that all of them can sit in one directory: <shader>.h for Vulkan's
# SPIR-V (`<var>_spv`), .dxil.h for
# Direct3D 12's DXIL (`<var>_dxil`) and .msl.h for Metal's MSL (`<var>_msl`).
foreach(_s scene.vert scene.frag star.vert star.frag interface.frag)
    # glslang takes --vn verbatim, and `scene.vert_spv` is not an identifier.
    string(REPLACE "." "_" _var ${_s})
    set(_in ${CMAKE_CURRENT_SOURCE_DIR}/testbed/shaders/${_s})
    set(_spv ${TESTBED_GEN_DIR}/${_s}.spv)
    if(vulkan IN_LIST FNL_RENDERERS)
        add_custom_command(
            OUTPUT ${TESTBED_GEN_DIR}/${_s}.h
            COMMAND ${Vulkan_GLSLANG_VALIDATOR_EXECUTABLE} -V
                    ${FNL_SPIRV_VAL} ${_in}
                    --vn ${_var}_spv -o ${TESTBED_GEN_DIR}/${_s}.h
            DEPENDS ${_in}
            VERBATIM)
        list(APPEND TESTBED_SHADER_HDRS ${TESTBED_GEN_DIR}/${_s}.h)
    endif()
    if(NOT FNL_RENDERERS STREQUAL "vulkan")
        # The SPIR-V every translation is made from.
        add_custom_command(
            OUTPUT ${_spv}
            COMMAND ${Vulkan_GLSLANG_VALIDATOR_EXECUTABLE} -V ${_in}
                    -o ${_spv}
            DEPENDS ${_in}
            VERBATIM)
    endif()
    if(d3d12 IN_LIST FNL_RENDERERS)
        # To HLSL by spirv-cross, flipped in Y as the library's are, and to
        # signed DXIL by dxc.
        set(_hlsl ${TESTBED_GEN_DIR}/${_s}.hlsl)
        if(_s MATCHES "vert$")
            set(_profile vs_6_0)
        else()
            set(_profile ps_6_0)
        endif()
        add_custom_command(
            OUTPUT ${TESTBED_GEN_DIR}/${_s}.dxil.h
            BYPRODUCTS ${_hlsl}
            COMMAND ${FNL_SPIRV_CROSS} ${_spv} --hlsl
                    --shader-model ${FNL_HLSL_MODEL} --flip-vert-y
                    --output ${_hlsl}
            COMMAND ${FNL_DXC} -nologo -T ${_profile} -E main
                    -Vn ${_var}_dxil -Fh ${TESTBED_GEN_DIR}/${_s}.dxil.h
                    ${_hlsl}
            DEPENDS ${_spv} ${FNL_DXC}
            VERBATIM)
        list(APPEND TESTBED_SHADER_HDRS ${TESTBED_GEN_DIR}/${_s}.dxil.h)
    endif()
    if(metal IN_LIST FNL_RENDERERS)
        # To MSL by spirv-cross, on the library's conventions
        # (FNL_MSL_FLAGS) -- Y flipped, so the picture is Vulkan's -- and
        # embedded as text, which the device compiles at run time.
        set(_msl ${TESTBED_GEN_DIR}/${_s}.msl)
        add_custom_command(
            OUTPUT ${TESTBED_GEN_DIR}/${_s}.msl.h
            BYPRODUCTS ${_msl}
            COMMAND ${FNL_SPIRV_CROSS} ${_spv} ${FNL_MSL_FLAGS}
                    --output ${_msl}
            COMMAND ${CMAKE_COMMAND} -DIN=${_msl}
                    -DOUT=${TESTBED_GEN_DIR}/${_s}.msl.h -DVAR=${_var}_msl
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_text.cmake
            DEPENDS ${_spv} ${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_text.cmake
            VERBATIM)
        list(APPEND TESTBED_SHADER_HDRS ${TESTBED_GEN_DIR}/${_s}.msl.h)
    endif()
endforeach()

# A scene per renderer the build has, each the one file that names its graphics
# API -- in Objective-C for Metal, which has no C interface -- and
# SCENE_HAS_<API> for each, which is how main.c knows which it may be
# handed (FnlInitDesc::renderers) and dispatches on fnl_renderer().
set(TESTBED_SOURCES testbed/main.c testbed/overlay.c testbed/proc.c
                    testbed/titlebar_custom.c
                    testbed/bench.c testbed/bench_options.c
                    testbed/bench_panel.c testbed/bench_stats.c
                    testbed/bench_json.c testbed/bench_record.c
                    testbed/bench_load.c)
set(TESTBED_DEFINES)
foreach(_g IN LISTS FNL_RENDERERS)
    string(TOUPPER ${_g} _G)
    if(_g STREQUAL metal)
        list(APPEND TESTBED_SOURCES testbed/scene_metal.m)
    else()
        list(APPEND TESTBED_SOURCES testbed/scene_${_g}.c)
    endif()
    list(APPEND TESTBED_DEFINES SCENE_HAS_${_G})
endforeach()

add_executable(fenestal_testbed ${TESTBED_SOURCES} ${TESTBED_SHADER_HDRS})
target_include_directories(fenestal_testbed PRIVATE ${TESTBED_GEN_DIR}
                           ${CMAKE_CURRENT_SOURCE_DIR}/testbed
                           ${CMAKE_CURRENT_SOURCE_DIR}/docs/brand/icon/c)
set_target_properties(fenestal_testbed PROPERTIES OUTPUT_NAME fenestal-testbed)
# Windows subsystem, so Windows opens no console beside the window. On the
# example and not the library: which subsystem a consumer's executable is
# built for is the consumer's choice. It takes the streams away -- see
# use_parent_console() in testbed/main.c, and DESIGN *Cross-compiling for
# Windows*.
if(WIN32)
    set_target_properties(fenestal_testbed PROPERTIES WIN32_EXECUTABLE TRUE)
    # mingw's crt2.o defines mainCRTStartup beside WinMainCRTStartup; MSVC's
    # GUI subsystem asks for WinMain, and this program has main().
    if(MSVC)
        target_link_options(fenestal_testbed PRIVATE /ENTRY:mainCRTStartup)
    endif()
endif()
target_compile_definitions(fenestal_testbed PRIVATE ${TESTBED_DEFINES})
target_link_libraries(fenestal_testbed PRIVATE fenestal_static)
if(APPLE)
    target_compile_options(fenestal_testbed PRIVATE
                           $<$<COMPILE_LANGUAGE:OBJC>:-fobjc-arc>)
endif()
# llvm-mingw's AddressSanitizer is a DLL every instrumented image imports
# (libclang_rt.asan_dynamic-x86_64.dll), kept in its sysroot's bin/: put
# beside the programs, so the tree runs as it is copied to Windows.
if(MINGW AND CMAKE_C_COMPILER_ID STREQUAL "Clang" AND
   CMAKE_C_FLAGS MATCHES "-fsanitize=[^ ]*address")
    get_filename_component(_cc_dir "${CMAKE_C_COMPILER}" DIRECTORY)
    find_file(FNL_ASAN_DLL libclang_rt.asan_dynamic-x86_64.dll
              HINTS "${_cc_dir}/../x86_64-w64-mingw32/bin" "${_cc_dir}"
              NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
    if(FNL_ASAN_DLL)
        file(COPY "${FNL_ASAN_DLL}" DESTINATION "${CMAKE_BINARY_DIR}")
    else()
        message(WARNING "no libclang_rt.asan_dynamic-x86_64.dll beside "
                        "${CMAKE_C_COMPILER}: the programs will not start "
                        "on Windows without it beside them")
    endif()
endif()

# ---- The development instruments -------------------------------------------
# fenestal-dev, one program with a mode each (tools/drive/dev.c):
#
#   pace       tools/drive/pace.c, run by tools/drive/pace_sweep.c: a window
#              resized from a thread of its own, its frames counted
#   lifecycle  tools/drive/lifecycle.c: the public API called wrongly on
#              purpose, then opened and closed many times in one process
#              with what each lifetime holds counted
#   open       tools/drive/open.c: what a window costs to its first frame,
#              the cold open and the warm ones
#
# Built with every tree because the measurements that matter are taken
# under the sanitizers, the trees a hand-written compile line gets wrong;
# nothing in the build runs it. A consumer that takes no interop
# header, so linking it proves the plain-window half of the link line, which
# the testbed cannot, and lifecycle.c's functions named as the library's
# internals prove the archive exports only the API.
add_executable(fenestal_dev tools/drive/dev.c tools/drive/pace.c
               tools/drive/lifecycle.c tools/drive/open.c)
set_target_properties(fenestal_dev PROPERTIES OUTPUT_NAME fenestal-dev)
target_link_libraries(fenestal_dev PRIVATE fenestal_static)
# A console program on Windows, unlike the testbed: its whole output is the
# lines on stdout and stderr, and the GUI subsystem would take them from the
# runner.
target_compile_options(fenestal_dev PRIVATE ${FNL_WARNINGS} ${FNL_PREFIX_MAP})

# ---- The harness ----------------------------------------------------------
# round, stress, the sweeps and the probes (tools/drive/targets.cmake): this
# tree's own, and so not a consumer's targets.
if(FNL_IS_TOP_LEVEL)
    include(${CMAKE_CURRENT_SOURCE_DIR}/tools/drive/targets.cmake)
endif()

# ---- What the Windows images import -----------------------------------------
# The UCRT the tree was configured for is the one the images import:
# msvcrt.dll in an import table is a compiler that slipped through, and
# tools/check-crt.cmake fails the build; so is a compiler's own runtime, which
# no machine but the builder's has. MSVC's is the UCRT by construction and the
# Visual C++ runtime by its DLL unless the link says otherwise, so there the
# check is that no image imports that one.
set(FNL_CRT_CHECK)
if(MSVC)
    set(FNL_CRT_CHECK -DMSVC=ON)
elseif(MINGW AND CMAKE_OBJDUMP)
    set(FNL_CRT_CHECK -DOBJDUMP=${CMAKE_OBJDUMP})
elseif(MINGW)
    # A hand-configured tree without objdump would otherwise carry the proof's
    # absence as silence.
    message(WARNING "no objdump for this mingw tree: the Universal CRT import "
                    "check is not made (set CMAKE_OBJDUMP)")
endif()
if(FNL_CRT_CHECK)
    set(_crt_checked fenestal_shared)
    # A consumer's own choice of MSVC's runtime is no fault of its images.
    if(NOT MSVC OR
       (FNL_IS_TOP_LEVEL AND NOT CMAKE_MSVC_RUNTIME_LIBRARY MATCHES "DLL"))
        list(APPEND _crt_checked fenestal_testbed fenestal_dev)
    endif()
    foreach(_t IN LISTS _crt_checked)
        add_custom_command(TARGET ${_t} POST_BUILD
            COMMAND ${CMAKE_COMMAND} ${FNL_CRT_CHECK}
                    -DFILE=$<TARGET_FILE:${_t}>
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/check-crt.cmake
            COMMENT "Checking ${_t} imports Windows' own DLLs alone")
    endforeach()
endif()

# ---- The MCP bridge -----------------------------------------------------------
# fenestal-mcp, stdin and stdout to the port's socket (tools/mcpbridge.c): what
# `socat - UNIX-CONNECT:<path>` is, for an MCP client's `command` on a machine
# that has no socat. Links nothing of the library, and Winsock on Windows.
add_executable(fenestal_mcp tools/mcpbridge.c)
set_target_properties(fenestal_mcp PROPERTIES OUTPUT_NAME fenestal-mcp)
if(WIN32)
    # fenestal_usage, which has ws2_32 and, cross-compiled by clang-cl, the
    # CRT's and the SDK's directories.
    target_link_libraries(fenestal_mcp PRIVATE fenestal_usage)
endif()
target_compile_options(fenestal_mcp PRIVATE ${FNL_WARNINGS} ${FNL_PREFIX_MAP})


# ---- The API reference's examples -----------------------------------------
# examples/*.c, each a complete consumer of the installed headers,
# built and linked in every tree and never run by the build: an example in
# the reference (tools/mkapidoc.c) that stops compiling fails here first.
file(GLOB FNL_SNIPPETS CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/examples/*.c
     ${CMAKE_CURRENT_SOURCE_DIR}/examples/*.m)
# scene_<api>.c draws with that API, and is built where the build has that
# renderer; Metal's is scene_metal.m, Objective-C, and a tree without the
# language skips it.
foreach(_api vulkan d3d12 metal)
    if(NOT _api IN_LIST FNL_RENDERERS)
        list(REMOVE_ITEM FNL_SNIPPETS
             ${CMAKE_CURRENT_SOURCE_DIR}/examples/scene_${_api}.c
             ${CMAKE_CURRENT_SOURCE_DIR}/examples/scene_${_api}.m)
    endif()
endforeach()
set(FNL_SNIPPET_TARGETS)
foreach(_src ${FNL_SNIPPETS})
    get_filename_component(_name ${_src} NAME_WE)
    add_executable(fnl_snippet_${_name} ${_src})
    set_target_properties(fnl_snippet_${_name} PROPERTIES
                          OUTPUT_NAME snippet-${_name}
                          RUNTIME_OUTPUT_DIRECTORY
                          ${CMAKE_CURRENT_BINARY_DIR}/snippets)
    target_link_libraries(fnl_snippet_${_name} PRIVATE fenestal_static)
    target_compile_options(fnl_snippet_${_name} PRIVATE ${FNL_WARNINGS}
                           ${FNL_PREFIX_MAP})
    if(APPLE)
        target_compile_options(fnl_snippet_${_name} PRIVATE
                               $<$<COMPILE_LANGUAGE:OBJC>:-fobjc-arc>)
    endif()
    list(APPEND FNL_SNIPPET_TARGETS fnl_snippet_${_name})
endforeach()

# A stub only names what it .incbin's, so the assembler has to be told to
# look again when those files change.
set_source_files_properties(${FNL_FONT_STUB} PROPERTIES
                            OBJECT_DEPENDS "${FNL_FONT_BINS}")
set_source_files_properties(${FNL_LICENCE_STUB} PROPERTIES
    OBJECT_DEPENDS
    "${FONT_LICENCE_DIR}/COPYRIGHT.txt;${FONT_LICENCE_DIR}/LICENCE.txt")

# ---- Optimization flags (applied on top of the build-type -O level) --------
# clang-cl takes clang's own options behind /clang:, which is how its tree
# gets the -march the others have; cl itself has none.
if(MSVC AND CMAKE_C_COMPILER_ID STREQUAL "Clang")
    set(_arch_pfx "/clang:")
else()
    set(_arch_pfx "")
endif()
set(_arch_flags "")
# What the library is compiled with, and the programs this tree builds for a
# person to run: the testbed, fenestal-dev, the MCP bridge and the demos,
# below. Empty where the compiler has nothing to say it with.
set(FNL_ARCH_FLAGS "")
# The link option that marks their files with that level: glibc's loader,
# from 2.33, refuses a marked one on a processor below it ("CPU ISA level is
# lower than required"), and starts an unmarked one, which dies of SIGILL at
# its first such instruction. The linker's and not gcc's -mneeded, which the
# archive's LTO link turns into the mark of the first level.
set(FNL_ARCH_LINK "")
set(_arch "")
if(MSVC AND NOT _arch_pfx)
    # cl's /arch: names instruction set extensions (AVX2), not the
    # microarchitecture levels -march names, and it has no native form; an
    # unknown option is a warning, which a flag probe counts as success.
    # MSVC's default is the answer.
elseif(FNL_NATIVE_ARCH)
    set(_arch_flags "${_arch_pfx}-march=native")
else()
    set(_arch "${FNL_ARCH}")
    set(_tune "${FNL_TUNE}")
    if(_arch STREQUAL "")
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
            set(_arch "x86-64-v2")
        elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$"
               AND NOT APPLE)
            set(_arch "armv8-a+crc")
            if(_tune STREQUAL "")
                set(_tune "cortex-a72")
            endif()
        endif()
    endif()
    if(_arch AND NOT _arch STREQUAL "none")
        list(APPEND _arch_flags "${_arch_pfx}-march=${_arch}")
    endif()
    if(_tune AND NOT _tune STREQUAL "none")
        list(APPEND _arch_flags "${_arch_pfx}-mtune=${_tune}")
    endif()
endif()
if(_arch_flags)
    # Probed under a name of its own: a cached answer for one value is no
    # answer for the next.
    string(JOIN " " _arch_str ${_arch_flags})
    string(MAKE_C_IDENTIFIER "FNL_HAS_ARCH_${_arch_str}" _arch_ok)
    check_c_compiler_flag("${_arch_str}" ${_arch_ok})
    if(${_arch_ok})
        set(FNL_ARCH_FLAGS ${_arch_flags})
        target_compile_options(fenestal_objects PRIVATE ${FNL_ARCH_FLAGS})
        message(STATUS "Instruction set: ${_arch_str}")
        # A level by its name alone: -march=native and a processor's have
        # none. lld has no such option and only warns of it, which a probe
        # counts as success, so a warning is an error in this one.
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
           _arch MATCHES "^x86-64-v[234]$")
            string(MAKE_C_IDENTIFIER "FNL_HAS_MARK_${_arch}" _mark_ok)
            check_linker_flag(C "-Wl,--fatal-warnings,-z,${_arch}" ${_mark_ok})
            if(${_mark_ok})
                set(FNL_ARCH_LINK "-Wl,-z,${_arch}")
                set_target_properties(fenestal_objects PROPERTIES
                                      FNL_ARCH_LINK "${FNL_ARCH_LINK}")
            else()
                message(STATUS "The linker has no -z ${_arch}: nothing built "
                               "here says that it needs that level")
            endif()
        endif()
    else()
        message(WARNING "${_arch_str} unsupported; the compiler's default")
    endif()
endif()

# LTO for optimised configs only. Per-config properties and not a guard on
# CMAKE_BUILD_TYPE, which is empty under a multi-config generator -- exactly
# where "not Debug" cannot be decided at configure time. Not on macOS, whose
# objects are bitcode in every configuration (*The archive*): CMake's thin
# LTO would contradict the full LTO the merge is made from.
# Not under MSVC. Its /GL objects hold intermediate language, not machine code,
# and the static archive is these objects as they are: a consumer's link with
# another cl, clang-cl or lld-link cannot finish them. The DLL would keep LTCG
# only from these same objects, so it goes too -- the cost is the DLL's speed.
if(MSVC)
    message(STATUS "Link-time optimisation off: the static archive is made of "
                   "the objects, and /GL objects link only with the same cl")
elseif(FNL_IPO_OK AND NOT APPLE)
    foreach(_cfg RELEASE RELWITHDEBINFO MINSIZEREL)
        set_target_properties(fenestal_objects PROPERTIES
                              INTERPROCEDURAL_OPTIMIZATION_${_cfg} TRUE)
    endforeach()
    # gcc's archive is the output of an LTO link (the partial link above),
    # machine code and no IR, so its objects need no machine code of their
    # own. Another compiler's partial link takes the machine code and drops
    # the IR, so there the objects carry both: fat. A compile option so that
    # it lands after CMake's own -fno-fat-lto-objects and wins.
    check_c_compiler_flag("-ffat-lto-objects" _has_fat_lto)
    if(_has_fat_lto AND NOT CMAKE_C_COMPILER_ID STREQUAL "GNU")
        target_compile_options(fenestal_objects PRIVATE
                               $<$<COMPILE_LANGUAGE:C>:-ffat-lto-objects>)
    endif()
else()
    message(STATUS "Link-time optimisation unavailable: ${FNL_IPO_MSG}")
endif()

# ---- Hardening, for optimised configurations ------------------------------
# -fhardened where the compiler has it (gcc 14 and later, glibc targets): one
# switch for _FORTIFY_SOURCE=3, the stack protector, stack-clash and CET
# protection, zeroed automatic variables, PIE and a read-only GOT. Where it
# does not -- mingw's gcc, and clang -- the parts that compiler takes, each
# checked, and each check links, so a part that would need a library on the
# link line (mingw's libssp) is left out rather than added: the link line is
# an invariant.
#
# Optimised configurations only: fortification needs -O, and the Debug
# checker trees fill automatic variables with a pattern instead, so an
# uninitialised read is loud where it is looked for and not a quiet zero.
# The analyser tree turns it off (build.sh) to keep reading the code it has
# always read. Not on the host tools: they run during the build and ship
# nowhere. The demos built here are shipped and get it below; one configured
# on its own is a consumer's program, and its hardening the consumer's.
option(FNL_HARDEN "Harden optimised builds (-fhardened, or its parts)" ON)
include(CheckCSourceCompiles)
set(FNL_HARDEN_C)
set(FNL_HARDEN_EXE_LINK)
set(FNL_HARDEN_SO_LINK)
if(FNL_HARDEN)
if(MSVC)
    # Its own set: control-flow guard at compile and link, and the image
    # flags cl.exe's linker takes. /GS, the stack protector, is on by
    # default.
    set(FNL_HARDEN_C /guard:cf)
    set(FNL_HARDEN_EXE_LINK /guard:cf /DYNAMICBASE /NXCOMPAT
                            /HIGHENTROPYVA)
    set(FNL_HARDEN_SO_LINK ${FNL_HARDEN_EXE_LINK})
    message(STATUS "Hardening (optimised builds): ${FNL_HARDEN_C}")
else()
    set(CMAKE_REQUIRED_FLAGS "-O2")
    # Probed with -Werror: mingw's gcc takes -fhardened and only warns that
    # the target has none of it, which a probe without it counts as yes and
    # a -Werror tree then fails on. -Wno-hardened, because Ubuntu's gcc
    # notes its own _FORTIFY_SOURCE under it (below), which is no refusal.
    set(_req "${CMAKE_REQUIRED_FLAGS}")
    set(CMAKE_REQUIRED_FLAGS "${_req} -Werror -Wno-hardened")
    check_c_compiler_flag("-fhardened" FNL_HAS_FHARDENED_CLEAN)
    set(CMAKE_REQUIRED_FLAGS "${_req}")
    if(FNL_HAS_FHARDENED_CLEAN)
        set(FNL_HARDEN_C -fhardened)
        set(FNL_HARDEN_EXE_LINK -fhardened)
        # Ubuntu's gcc passes -D_FORTIFY_SOURCE=3 itself at -O, and
        # -fhardened then says on every file that it left fortification
        # alone. Silenced only when what the toolchain set is already level
        # 3; anything less and the note is left to be read. Nothing else in
        # this tree sets one of -fhardened's parts by hand, which is the
        # only other thing -Whardened reports.
        check_c_source_compiles("
            #if !defined(_FORTIFY_SOURCE) || _FORTIFY_SOURCE < 3
            #error not fortified
            #endif
            int main(void) { return 0; }" FNL_FORTIFY_PREDEFINED)
        if(FNL_FORTIFY_PREDEFINED)
            list(APPEND FNL_HARDEN_C -Wno-hardened)
        endif()
    else()
        # An argument clang takes and then ignores for the target -- the
        # stack-clash probe on Darwin -- is a warning on every file, so the
        # probe fails on it there; and gcc's for a part it has nothing of on
        # the target, mingw's, likewise, which a -Werror tree fails on.
        if(CMAKE_C_COMPILER_ID MATCHES "Clang")
            set(CMAKE_REQUIRED_FLAGS
                "-O2 -Werror=unused-command-line-argument")
        else()
            set(CMAKE_REQUIRED_FLAGS "-O2 -Werror")
        endif()
        foreach(_f -fstack-protector-strong -fstack-clash-protection
                   -fcf-protection=full -ftrivial-auto-var-init=zero)
            string(MAKE_C_IDENTIFIER "FNL_HAS_CLEAN${_f}" _var)
            check_c_compiler_flag("${_f}" ${_var})
            if(${_var})
                list(APPEND FNL_HARDEN_C ${_f})
            endif()
        endforeach()
        # Undefined first: a toolchain that predefines it would otherwise
        # draw a redefinition warning on every file. Both in the flags, which
        # CMake puts after CMAKE_REQUIRED_DEFINITIONS: a level named there
        # was undefined again and the test compiled with none.
        foreach(_level 3 2)
            string(CONCAT _src "#include <string.h>\n"
                   "int main(int c, char **v) { char b[8]; "
                   "memcpy(b, v[0], (unsigned)c); return b[0]; }")
            set(CMAKE_REQUIRED_FLAGS
                "-O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=${_level}")
            check_c_source_compiles("${_src}" FNL_FORTIFY_LINKS${_level})
            if(FNL_FORTIFY_LINKS${_level})
                list(APPEND FNL_HARDEN_C -U_FORTIFY_SOURCE
                                         -D_FORTIFY_SOURCE=${_level})
                break()
            endif()
        endforeach()
    endif()
    unset(CMAKE_REQUIRED_FLAGS)
    if(WIN32)
        set(_ld_parts -Wl,--dynamicbase -Wl,--nxcompat
                      -Wl,--high-entropy-va)
    else()
        set(_ld_parts -Wl,-z,relro -Wl,-z,now)
    endif()
    foreach(_f ${_ld_parts})
        string(MAKE_C_IDENTIFIER "FNL_HAS${_f}" _var)
        check_linker_flag(C "${_f}" ${_var})
        if(${_var})
            list(APPEND FNL_HARDEN_SO_LINK ${_f})
            if(NOT FNL_HAS_FHARDENED_CLEAN)
                list(APPEND FNL_HARDEN_EXE_LINK ${_f})
            endif()
        endif()
    endforeach()
    # Two that -fhardened does not have, and an ARM tree has neither by
    # default: return addresses signed and branch targets marked, which an
    # older core runs as no-ops, and read-only data outside the code's own
    # segment, without which the font and the shaders are executable.
    if(NOT WIN32 AND NOT APPLE)
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
            check_c_compiler_flag("-mbranch-protection=standard"
                                  FNL_HAS_BRANCH_PROTECTION)
            if(FNL_HAS_BRANCH_PROTECTION)
                list(APPEND FNL_HARDEN_C -mbranch-protection=standard)
            endif()
        endif()
        check_linker_flag(C "-Wl,-z,separate-code" FNL_HAS_SEPARATE_CODE)
        if(FNL_HAS_SEPARATE_CODE)
            list(APPEND FNL_HARDEN_SO_LINK -Wl,-z,separate-code)
            list(APPEND FNL_HARDEN_EXE_LINK -Wl,-z,separate-code)
        endif()
    endif()
    message(STATUS "Hardening (optimised builds): ${FNL_HARDEN_C}")
endif()
endif()
# -fhardened makes a program position independent itself, and leaves its
# other link options out where -pie is named beside it. Where the parts are
# taken one by one it is asked for by the property, which CMake honours at
# the link after this check alone: clang's default on FreeBSD is a fixed
# address.
set(FNL_HARDEN_PIE FALSE)
if(FNL_HARDEN AND NOT WIN32 AND NOT APPLE AND NOT FNL_HAS_FHARDENED_CLEAN)
    include(CheckPIESupported)
    check_pie_supported(LANGUAGES C)
    if(CMAKE_C_LINK_PIE_SUPPORTED)
        set(FNL_HARDEN_PIE TRUE)
    endif()
endif()
# The other side of the zeroing above: in an unoptimised tree -- every
# checker tree but the analyser's -- an automatic variable read before it is
# written holds a repeated 0xFE byte pattern, which is a wild pointer, a
# negative count or a NaN, and so is loud. Not in a consumer's Debug build,
# where it would change behaviour nobody asked about: the top-level build
# only.
if(NOT MSVC)
    check_c_compiler_flag("-ftrivial-auto-var-init=pattern"
                          FNL_HAS_INIT_PATTERN)
else()
    set(FNL_HAS_INIT_PATTERN FALSE)
endif()
set(FNL_INIT_PATTERN)
if(FNL_HAS_INIT_PATTERN AND FNL_IS_TOP_LEVEL)
    set(FNL_INIT_PATTERN -ftrivial-auto-var-init=pattern)
endif()
set(_fnl_debug "$<CONFIG:Debug>")
target_compile_options(fenestal_objects PRIVATE
    "$<${_fnl_debug}:$<$<COMPILE_LANGUAGE:C,OBJC>:${FNL_INIT_PATTERN}>>")
foreach(_t fenestal_testbed fenestal_dev)
    target_compile_options(${_t} PRIVATE
        "$<${_fnl_debug}:${FNL_INIT_PATTERN}>")
endforeach()

set(_fnl_opt "$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,")
string(APPEND _fnl_opt "$<CONFIG:MinSizeRel>>")
target_compile_options(fenestal_objects PRIVATE
    "$<${_fnl_opt}:$<$<COMPILE_LANGUAGE:C,OBJC>:${FNL_HARDEN_C}>>")
target_link_options(fenestal_shared PRIVATE
    "$<${_fnl_opt}:${FNL_HARDEN_SO_LINK}>" ${FNL_ARCH_LINK})
# A program this tree builds for a person to run: the library's hardening and
# instruction set, and a runtime that comes with it.
function(fnl_program name)
    target_compile_options(${name} PRIVATE
        "$<${_fnl_opt}:${FNL_HARDEN_C}>" ${FNL_ARCH_FLAGS})
    target_link_options(${name} PRIVATE
        "$<${_fnl_opt}:${FNL_HARDEN_EXE_LINK}>" ${FNL_ARCH_LINK}
        ${FNL_RUNTIME_LINK})
    if(FNL_HARDEN_PIE)
        set_target_properties(${name} PROPERTIES
                              POSITION_INDEPENDENT_CODE ON)
    endif()
endfunction()
foreach(_t fenestal_testbed fenestal_dev fenestal_mcp)
    fnl_program(${_t})
endforeach()

# The drive tools too, which are no host tools: some run as root on another
# machine, and one takes its orders from a socket. No instruction set here:
# they are built for the machine that runs them.
foreach(_t ${_drive_tools})
    target_compile_options(${_t} PRIVATE
        "$<${_fnl_opt}:${FNL_HARDEN_C}>")
    target_link_options(${_t} PRIVATE
        "$<${_fnl_opt}:${FNL_HARDEN_EXE_LINK}>")
    if(FNL_HARDEN_PIE)
        set_target_properties(${_t} PROPERTIES
                              POSITION_INDEPENDENT_CODE ON)
    endif()
endforeach()

# ---- As a dependency, and the example that is one ---------------------------
# No install() and no package config: the supported way in is
# add_subdirectory() and fenestal::static or fenestal::fenestal. It needs
# nothing installed, and it is the only path that works for the cross target,
# whose import library is synthesised at configure.
#
# Inside somebody else's project the two fixtures are built only when asked
# for by name: a consumer's `make` should not spend an LTO link on them.
if(NOT FNL_IS_TOP_LEVEL)
    set_target_properties(fenestal_testbed fenestal_dev fenestal_mcp
                          ${FNL_SNIPPET_TARGETS}
                          PROPERTIES EXCLUDE_FROM_ALL TRUE)
endif()

# Scoped to C and Objective-C on the object library: it also assembles the
# .incbin stubs, and each C-only warning would draw a "not valid for
# assembler" note there.
target_compile_options(fenestal_objects PRIVATE
                       $<$<COMPILE_LANGUAGE:C,OBJC>:${FNL_WARNINGS}>)
target_compile_options(fenestal_testbed PRIVATE
                       ${FNL_WARNINGS} ${FNL_PREFIX_MAP})

# Each demo under demos/ configures on its own and pulls this tree in, as a
# consumer's project does. Added here as well, every folder with a
# CMakeLists.txt, so that every tree builds them through a consumer's own
# lines; last, so that they see the finished targets; and only at the top
# level, because reached from a demo this file must not reach back. Found
# rather than listed: a new demo is a new folder and nothing else.
if(FNL_IS_TOP_LEVEL)
    file(GLOB _fnl_demos CONFIGURE_DEPENDS
         ${CMAKE_CURRENT_SOURCE_DIR}/demos/*/CMakeLists.txt)
    set(_crt_stamps)
    foreach(_demo ${_fnl_demos})
        get_filename_component(_dir ${_demo} DIRECTORY)
        add_subdirectory(${_dir})
        # What the testbed gets, for the demo's programs too, from here and
        # not from its own lines: configured on its own a demo is a
        # consumer's program, whose hardening and instruction set are the
        # consumer's, and built here it is shipped.
        get_property(_ts DIRECTORY ${_dir} PROPERTY BUILDSYSTEM_TARGETS)
        foreach(_t ${_ts})
            get_target_property(_type ${_t} TYPE)
            if(NOT _type STREQUAL "EXECUTABLE")
                continue()
            endif()
            fnl_program(${_t})
            # By a stamp: a POST_BUILD command is added in the directory that
            # made the target and nowhere else. MSVC's runtime by its DLL, where
            # the configure asked for it, is no fault here either.
            if(FNL_CRT_CHECK AND NOT
               (MSVC AND CMAKE_MSVC_RUNTIME_LIBRARY MATCHES "DLL"))
                set(_stamp ${FNL_GEN_DIR}/${_t}.imports)
                add_custom_command(OUTPUT ${_stamp}
                    COMMAND ${CMAKE_COMMAND} ${FNL_CRT_CHECK}
                            -DFILE=$<TARGET_FILE:${_t}>
                            -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/check-crt.cmake
                    COMMAND ${CMAKE_COMMAND} -E touch ${_stamp}
                    DEPENDS ${_t} tools/check-crt.cmake
                    COMMENT "Checking ${_t} imports Windows' own DLLs alone"
                    VERBATIM)
                list(APPEND _crt_stamps ${_stamp})
            endif()
        endforeach()
    endforeach()
    if(_crt_stamps)
        add_custom_target(fenestal_demo_imports ALL DEPENDS ${_crt_stamps})
    endif()
endif()

# The programs' icon on Windows: the brand kit's .ico as each executable's
# first icon group, which Explorer shows for the file and the window class
# takes for the taskbar (win32.c's program_icon_found()). Every program this
# tree builds for a person to open -- the testbed, fenestal-dev and each
# demo, found from its directory -- and not the tools; a demo configured on
# its own goes without, being a consumer's program. The script is written
# here, so its path to the icon is absolute; it is an object library of its
# own because a target's compile options reach its resource compiler too,
# and windres refuses the warnings the programs are built with. The icon is
# named as the script's dependency: windres reports no includes. macOS's
# bundles take the .icns (tools/macpack.c) and the Linux packages the
# hicolor PNGs (tools/linuxpack.c).
if(WIN32)
    set(_fnl_ico
        ${CMAKE_CURRENT_SOURCE_DIR}/docs/brand/icon/windows/fenestal.ico)
    set(_fnl_icon_rc ${FNL_GEN_DIR}/fenestal-icon.rc)
    file(CONFIGURE OUTPUT ${_fnl_icon_rc}
         CONTENT "1 ICON \"${_fnl_ico}\"\n" @ONLY)
    set_source_files_properties(${_fnl_icon_rc} PROPERTIES
                                OBJECT_DEPENDS ${_fnl_ico})
    add_library(fenestal_icon OBJECT ${_fnl_icon_rc})
    set(_fnl_icon_targets fenestal_testbed fenestal_dev)
    if(FNL_IS_TOP_LEVEL)
        foreach(_demo ${_fnl_demos})
            get_filename_component(_dir ${_demo} DIRECTORY)
            get_property(_ts DIRECTORY ${_dir} PROPERTY BUILDSYSTEM_TARGETS)
            foreach(_t ${_ts})
                get_target_property(_type ${_t} TYPE)
                if(_type STREQUAL "EXECUTABLE")
                    list(APPEND _fnl_icon_targets ${_t})
                endif()
            endforeach()
        endforeach()
    endif()
    foreach(_t ${_fnl_icon_targets})
        target_sources(${_t} PRIVATE $<TARGET_OBJECTS:fenestal_icon>)
    endforeach()
endif()
