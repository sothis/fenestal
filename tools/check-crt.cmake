# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Janos Sonntag
#
# A Windows image imports the Universal CRT, and neither msvcrt.dll, nor the
# Visual C++ runtime, nor a DLL of the compiler's. Run by the build after the
# DLL and each program it ships are linked, the mingw tree's and the MSVC
# tree's way:
#
#   cmake -DOBJDUMP=<objdump> -DFILE=<image> -P tools/check-crt.cmake
#   cmake -DMSVC=ON -DFILE=<image> -P tools/check-crt.cmake
#
# A compiler configured for msvcrt -- Ubuntu's mingw-w64 is -- would build
# and run; the difference is what its printf does with %zu and which
# runtime a reader's machine must have. build.sh refuses such a compiler
# before configuring, and this is the check that the tree under it did not
# slip through.
#
# A runtime of the compiler's own -- libwinpthread-1.dll, libgcc_s_seh-1.dll
# -- is no part of Windows and is in no archive of ours, so the loader looks
# for it in the current directory and along PATH and runs what it finds
# there. Any import named as mingw names a library is one, but for
# libfenestal.dll and the address sanitizer's, which lie beside the program.
#
# The MSVC tree links vcruntime statically (CMakeLists.txt, *The runtime*),
# and one target given the DLL's is an image that wants the redistributable.
# Read as the import table's own strings, so that it wants no tool: neither
# dumpbin nor an objdump is on every machine that builds that tree.

if(MSVC)
    if(NOT FILE)
        message(FATAL_ERROR "check-crt: FILE must be named")
    endif()
    file(STRINGS ${FILE} _rt REGEX "^(VCRUNTIME|MSVCP)[0-9]+[_0-9D]*\\.dll$")
    if(_rt)
        message(FATAL_ERROR "${FILE} imports the Visual C++ runtime (${_rt}), "
                            "which is no part of Windows")
    endif()
    file(STRINGS ${FILE} _ucrt LIMIT_COUNT 1
         REGEX "^(api-ms-win-crt-|ucrtbase)")
    if(NOT _ucrt)
        message(FATAL_ERROR "${FILE} imports no Universal CRT DLL")
    endif()
    return()
endif()

if(NOT OBJDUMP OR NOT FILE)
    message(FATAL_ERROR "check-crt: OBJDUMP and FILE must both be named")
endif()

execute_process(COMMAND ${OBJDUMP} -p ${FILE}
                OUTPUT_VARIABLE _imports ERROR_VARIABLE _imports
                RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "check-crt: ${OBJDUMP} -p ${FILE} failed: ${_imports}")
endif()

if(_imports MATCHES "DLL Name: msvcrt")
    message(FATAL_ERROR
        "${FILE} imports msvcrt.dll: this mingw-w64 compiler does not target "
        "the Universal CRT, and the tree links ucrtbase")
endif()
string(REGEX MATCHALL "DLL Name: lib[^\r\n]*" _foreign "${_imports}")
list(FILTER _foreign EXCLUDE REGEX "lib(fenestal\\.dll|clang_rt\\.)")
if(_foreign)
    message(FATAL_ERROR
        "${FILE} imports a runtime that is no part of Windows and lies "
        "nowhere beside it: ${_foreign}")
endif()
if(NOT _imports MATCHES "DLL Name: ucrtbase" AND
   NOT _imports MATCHES "DLL Name: api-ms-win-crt-")
    message(FATAL_ERROR
        "${FILE} imports no Universal CRT DLL: the imports are\n${_imports}")
endif()
