# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Janos Sonntag
#
# The harness's programs and the probes: round, stress, the sweeps, the
# agents' helpers and the rest of tools/drive and tools/probe. Included by
# CMakeLists.txt at the top level alone, in its scope: inside somebody else's
# project these are neither built by its `make` nor names in its namespace,
# where `round`, `pace`, `bench`, `status` and `power` are a consumer's to
# have. Paths are the tree's top's, as they are there.

# ---- The round through the port ------------------------------------------------
# round: a testbed started here, driven through the MCP port (tools/drive/
# round.c). It links nothing of the library and speaks the port's socket, so
# it is the harness that needs no window server, no portal and no consent.
# Built in every tree: on Windows it starts the .exe itself (CreateProcess)
# and joins its AF_UNIX port through Winsock.
# --ssh and --command are POSIX's (a remote machine is reached by ssh); a
# Windows round drives its own.
add_executable(round tools/drive/round.c tools/drive/mcp_client.c
                     tools/drive/bare.c tools/drive/ledger.c
                     tools/fetchlib.c)
if(NOT WIN32)
    # The agent on a Windows laptop, over ssh (tools/drive/agent.c): POSIX's,
    # as ssh is; a Windows round drives its own window.
    target_sources(round PRIVATE tools/drive/agent.c)
endif()
# pace: one cell of the pacing measurement, read through the port
# (tools/drive/pacers.c) -- where pace-sweep sweeps the whole matrix.
add_executable(pace tools/drive/pacers.c tools/drive/mcp_client.c)
# bench: one environment's benchmark run, its records brought home
# (tools/drive/benchc.c) -- where bench-sweep drives every environment.
add_executable(bench tools/drive/benchc.c tools/drive/benchkeep.c
                     tools/drive/benchcheck.c tools/drive/json.c
                     tools/drive/ledger.c tools/drive/mcp_client.c)
set(_drive_tools round pace bench)
if(WIN32)
    target_link_libraries(round PRIVATE ws2_32)
    target_link_libraries(pace PRIVATE ws2_32)
    target_link_libraries(bench PRIVATE ws2_32)
    # fenestal-agent: what a Windows desktop is asked by a harness on another
    # machine, and the hands there (tools/drive/windows_agent.c). agent.c
    # copies it from this tree to the laptop each round and the scheduled
    # task starts it on the desktop.
    add_executable(fenestal_agent tools/drive/windows_agent.c)
    set_target_properties(fenestal_agent PROPERTIES
                          OUTPUT_NAME fenestal-agent)
    target_link_libraries(fenestal_agent PRIVATE ws2_32 user32 gdi32)
    target_compile_options(fenestal_agent PRIVATE ${FNL_WARNINGS}
                           ${FNL_PREFIX_MAP})
    list(APPEND _drive_tools fenestal_agent)
    if(MSVC AND FNL_MSVC_CRT AND FNL_MSVC_SDK)
        # The CRT's and the SDK's own headers and libraries, which
        # fenestal_usage hands the library's targets: a drive tool is this
        # tree's program too, and in a cross tree nothing else has them --
        # INCLUDE and LIB live only in the configure's environment, which a
        # later `cmake --build` does not inherit.
        foreach(_t ${_drive_tools})
            foreach(_d ${FNL_MSVC_CRT}/include ${FNL_MSVC_SDK}/include/ucrt
                    ${FNL_MSVC_SDK}/include/shared ${FNL_MSVC_SDK}/include/um)
                target_include_directories(${_t} SYSTEM PRIVATE ${_d})
            endforeach()
            foreach(_d ${FNL_MSVC_CRT}/lib/x64 ${FNL_MSVC_SDK}/lib/ucrt/x64
                    ${FNL_MSVC_SDK}/lib/um/x64)
                target_link_options(${_t} PRIVATE /libpath:${_d})
            endforeach()
        endforeach()
    endif()
else()
    # The record's check and the JSON it reads want libm, which MSVC's and
    # mingw's runtimes carry inside.
    target_link_libraries(bench PRIVATE m)
    # portal: the compositor's own account of a window, over the session bus
    # (tools/drive/portal.c, dbus.c) -- what the port cannot ask, since the
    # port is inside the window and this is outside it. The session bus is
    # POSIX's, so it is not built on Windows.
    add_executable(portal tools/drive/portal.c tools/drive/dbus.c)
    list(APPEND _drive_tools portal)
    # stress: the round over every environment (tools/drive/stress.c):
    # the outside half here and the library's checks from `round` over the
    # same window's port. Linux's host only -- its hands are the portal's,
    # its X server's answers are core xcb's, and its pictures go through
    # ImageMagick -- so a cross tree builds none.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET PkgConfig::XCB
       AND NOT CMAKE_CROSSCOMPILING)
        add_executable(stress tools/drive/stress.c tools/drive/env.c
                       tools/drive/hands.c tools/drive/shot.c
                       tools/drive/harness.c tools/drive/x11q.c
                       tools/drive/bare.c tools/drive/agent.c
                       tools/fetchlib.c tools/drive/ledger.c
                       tools/drive/mcp_client.c)
        target_link_libraries(stress PRIVATE PkgConfig::XCB m)
        target_compile_options(stress PRIVATE ${FNL_WARNINGS} ${FNL_PREFIX_MAP})
        list(APPEND _drive_tools stress)
        # status: what was last run where, from the rounds' ledger
        # (tools/drive/status.c). It reads the lines round.c and benchc.c
        # write, and lists the environments a round would drive today, so
        # it shares the stress round's matrix.
        add_executable(status tools/drive/status.c tools/drive/env.c
                       tools/drive/hands.c tools/drive/x11q.c
                       tools/drive/bare.c tools/drive/agent.c
                       tools/fetchlib.c
                       tools/drive/mcp_client.c)
        target_link_libraries(status PRIVATE PkgConfig::XCB m)
        target_compile_options(status PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
        list(APPEND _drive_tools status)
        # selftest: each checker tree's committed bug asked of it and looked
        # for (tools/drive/selftest.c) -- the testbed of every Debug tree,
        # with FNL_SELFTEST, on both of this desktop's backends.
        add_executable(selftest tools/drive/selftest.c
                       tools/drive/mcp_client.c)
        target_compile_options(selftest PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
        list(APPEND _drive_tools selftest)
        # signals and soak: the termination at a random moment, many times,
        # and the long run watched for growth (tools/drive/signals.c,
        # soak.c), on one of this desktop's own environments; soak leaves a
        # line in the ledger (tools/drive/ledger.c, the one writer).
        foreach(_t signals soak)
            add_executable(${_t} tools/drive/${_t}.c tools/drive/env.c
                           tools/drive/hands.c tools/drive/x11q.c
                           tools/drive/bare.c tools/drive/agent.c
                           tools/fetchlib.c
                           tools/drive/mcp_client.c tools/drive/ledger.c)
            target_link_libraries(${_t} PRIVATE PkgConfig::XCB m)
            target_compile_options(${_t} PRIVATE ${FNL_WARNINGS}
                                   ${FNL_PREFIX_MAP})
            list(APPEND _drive_tools ${_t})
        endforeach()
        # pace-sweep: the pacing matrix, every environment the round would
        # drive, each rate measured by the program itself (tools/drive/
        # pace_sweep.c), its table in one place and a line a column in the
        # ledger.
        add_executable(pace_sweep tools/drive/pace_sweep.c tools/drive/env.c
                       tools/drive/hands.c tools/drive/x11q.c
                       tools/drive/bare.c tools/drive/agent.c
                       tools/fetchlib.c
                       tools/drive/mcp_client.c tools/drive/ledger.c
                       tools/drive/logtail.c)
        set_target_properties(pace_sweep PROPERTIES OUTPUT_NAME pace-sweep)
        target_link_libraries(pace_sweep PRIVATE PkgConfig::XCB m)
        target_compile_options(pace_sweep PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
        list(APPEND _drive_tools pace_sweep)
        # bench-check: a fenestal-bench/1 record against tools/bench/
        # schema.json (tools/drive/benchcheck_main.c, benchcheck.c and
        # json.c), for the benchmark sweep and by hand.
        add_executable(benchcheck tools/drive/benchcheck_main.c
                       tools/drive/benchcheck.c tools/drive/json.c
                       tools/drive/mcp_client.c)
        set_target_properties(benchcheck PROPERTIES OUTPUT_NAME bench-check)
        target_link_libraries(benchcheck PRIVATE m)
        target_compile_options(benchcheck PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
        list(APPEND _drive_tools benchcheck)
        # bench-sweep: the benchmark matrix -- the testbed's own mode run in
        # each environment a round would drive, its records brought home,
        # checked (benchcheck.c) and kept, a line each in the ledger
        # (tools/drive/bench_sweep.c).
        add_executable(bench_sweep tools/drive/bench_sweep.c
                       tools/drive/benchkeep.c
                       tools/drive/env.c tools/drive/hands.c
                       tools/drive/x11q.c tools/drive/bare.c
                       tools/fetchlib.c
                       tools/drive/agent.c tools/drive/mcp_client.c
                       tools/drive/ledger.c tools/drive/logtail.c
                       tools/drive/benchcheck.c tools/drive/json.c)
        set_target_properties(bench_sweep PROPERTIES OUTPUT_NAME bench-sweep)
        target_link_libraries(bench_sweep PRIVATE PkgConfig::XCB m)
        target_compile_options(bench_sweep PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
        list(APPEND _drive_tools bench_sweep)
        # bench-report: the tables, the comparison, the fit and the page
        # (tools/drive/bench_report.c), reading the records the sweep and
        # bench keep.
        add_executable(bench_report tools/drive/bench_report.c
                       tools/drive/benchcheck.c tools/drive/json.c
                       tools/drive/mcp_client.c)
        set_target_properties(bench_report PROPERTIES OUTPUT_NAME bench-report)
        target_link_libraries(bench_report PRIVATE m)
        target_compile_options(bench_report PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
        list(APPEND _drive_tools bench_report)
        # mcp-check: the port's own check, against a running program
        # (tools/drive/mcp_check.c), over a socket or a command's pipes.
        add_executable(mcp_check tools/drive/mcp_check.c
                       tools/drive/json.c tools/drive/mcp_client.c
                       tools/drive/ledger.c)
        set_target_properties(mcp_check PROPERTIES OUTPUT_NAME mcp-check)
        target_link_libraries(mcp_check PRIVATE m)
        target_compile_options(mcp_check PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
        list(APPEND _drive_tools mcp_check)
        # The probe tools that need nothing of the library, the window
        # server's own programs and a shell only, built where the hand-built
        # probes land (tools/probe): xkbdiff, the KMS keymap's reader
        # against the tool's (tools/probe/xkbdiff.c); screen-means, what a
        # bare machine's display scans out (screen_means.c, beside
        # kms_grab); and dissolve-means, the dissolve window's captures
        # (dissolve_means.c, read by shot.c).
        add_executable(xkbdiff tools/probe/xkbdiff.c)
        add_executable(screen_means tools/probe/screen_means.c)
        set_target_properties(screen_means PROPERTIES OUTPUT_NAME
                              screen-means)
        # bare-run and bare-checks: one program run on a bare machine and
        # read as it runs, and the tree's generated checks run there
        # (bare.c's staging and ssh).
        add_executable(bare_run tools/probe/bare_run.c tools/drive/bare.c
                       tools/fetchlib.c
                       tools/drive/mcp_client.c)
        set_target_properties(bare_run PROPERTIES OUTPUT_NAME bare-run)
        target_include_directories(bare_run PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/tools/drive
                                   ${CMAKE_CURRENT_SOURCE_DIR}/tools)
        # native-run and nap: a program run on a laptop's desktop through
        # its agent, and the suspend-and-wake probe (agent.c's install,
        # `runall` relay, spawn, find and close).
        add_executable(native_run tools/probe/native_run.c
                       tools/drive/agent.c tools/drive/mcp_client.c)
        # power: which system a laptop boots, a reboot into it, and waking
        # one that is off (tools/drive/power.c).
        add_executable(power tools/drive/power.c tools/drive/mcp_client.c)
        # screencast: the ScreenCast portal and GStreamer, a recording of
        # the desktop (tools/drive/screencast.c), over dbus.c as the input
        # portal's tool is.
        if(TARGET PkgConfig::XCB)
            add_executable(screencast tools/drive/screencast.c
                           tools/drive/dbus.c tools/drive/mcp_client.c)
            target_compile_options(screencast PRIVATE ${FNL_WARNINGS}
                                   ${FNL_PREFIX_MAP})
            list(APPEND _drive_tools screencast)
        endif()
        target_compile_options(power PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
        list(APPEND _drive_tools power)
        set_target_properties(native_run PROPERTIES OUTPUT_NAME native-run)
        target_include_directories(native_run PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/tools/drive)
        add_executable(native_nap tools/probe/native_nap.c
                       tools/drive/agent.c tools/drive/mcp_client.c)
        set_target_properties(native_nap PROPERTIES OUTPUT_NAME native-nap)
        target_include_directories(native_nap PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/tools/drive)
        add_executable(bare_checks tools/probe/bare_checks.c
                       tools/drive/bare.c tools/fetchlib.c
                       tools/drive/mcp_client.c tools/drive/ledger.c)
        set_target_properties(bare_checks PROPERTIES OUTPUT_NAME bare-checks)
        target_include_directories(bare_checks PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/tools/drive
                                   ${CMAKE_CURRENT_SOURCE_DIR}/tools)
        # heldpresent-run: tools/probe/heldpresent.c built by the host's
        # own wayland-scanner and gcc, outside the build since it links the
        # loader and libwayland-client, and run on a bare machine's weston
        # through bare-run (tools/probe/heldpresent_run.c).
        add_executable(heldpresent_run tools/probe/heldpresent_run.c)
        set_target_properties(heldpresent_run PROPERTIES OUTPUT_NAME
                              heldpresent-run)
        add_executable(dissolve_means tools/probe/dissolve_means.c
                       tools/drive/shot.c)
        set_target_properties(dissolve_means PROPERTIES OUTPUT_NAME
                              dissolve-means)
        target_include_directories(dissolve_means PRIVATE
                                   ${CMAKE_CURRENT_SOURCE_DIR}/tools/drive)
        # Not in _drive_tools: the probes run by hand and not during the
        # build, so the checkers' -fno-sanitize does not apply to them.
        foreach(_t xkbdiff screen_means dissolve_means bare_run bare_checks
                 native_run native_nap heldpresent_run)
            target_compile_options(${_t} PRIVATE ${FNL_WARNINGS}
                                   ${FNL_PREFIX_MAP})
        endforeach()
    endif()
    # uinput-hands: the keyboard, the mouse, the touchscreen and the
    # gamepad a bare machine is driven with, made there as root
    # (tools/drive/uinput_hands.c). Staged by `round --stage` and the
    # stress round. FreeBSD's /dev/uinput takes the same structs, its own
    # header and ioctl encodings.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL
       "FreeBSD")
        add_executable(uinput_hands tools/drive/uinput_hands.c)
        set_target_properties(uinput_hands PROPERTIES OUTPUT_NAME uinput-hands)
        target_compile_options(uinput_hands PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
        list(APPEND _drive_tools uinput_hands)
        # input-hold: the machine's own keyboards, mice and touchpads held
        # away from it for a round (tools/drive/input_hold.c), run as root
        # by ssh on this desk and staged to a bare machine beside the hands
        # that drive it. The same ioctls on both systems, their own macros.
        add_executable(input_hold tools/drive/input_hold.c)
        set_target_properties(input_hold PROPERTIES OUTPUT_NAME input-hold)
        target_compile_options(input_hold PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
        list(APPEND _drive_tools input_hold)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # build-ids: a bare machine's Vulkan drivers and layers with their
        # build ids and whether each one's debug info is there, read by the
        # machine itself (tools/drive/buildids.c) -- the harness prints
        # what a checker lacks and fetches the rest from a debuginfod
        # server with fetchlib.
        add_executable(build_ids tools/drive/buildids.c)
        set_target_properties(build_ids PROPERTIES OUTPUT_NAME build-ids)
        target_compile_options(build_ids PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
        list(APPEND _drive_tools build_ids)
        # kms-grab: what a bare display is scanning out, read by root there
        # (tools/drive/kms_grab.c): with no compositor nobody else can take
        # the picture the KMS round's "composited" checks read. Linux's DRM
        # ioctls only; FreeBSD's DRM encodes them its own way, and that is
        # not read there yet.
        add_executable(kms_grab tools/drive/kms_grab.c)
        target_compile_options(kms_grab PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
        list(APPEND _drive_tools kms_grab)
        # fenestal-gpu-driver: an NVIDIA GPU moved between nouveau and
        # NVIDIA's module with no reboot (tools/gpu_driver.c), run as root
        # there: installed behind its socket by `round --setup` and copied
        # over for a move by `round --driver`, from the tree the machine's
        # processor takes. Linux's sysfs and modules only.
        add_executable(gpu_driver tools/gpu_driver.c)
        set_target_properties(gpu_driver PROPERTIES
                              OUTPUT_NAME fenestal-gpu-driver)
        target_compile_options(gpu_driver PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
        list(APPEND _drive_tools gpu_driver)
        # driverkill: that helper's service killed halfway through a move,
        # for its rescue to be seen (tools/probe/driverkill.c), copied to
        # the machine and run there as root by hand.
        add_executable(driverkill tools/probe/driverkill.c)
        target_compile_options(driverkill PRIVATE ${FNL_WARNINGS}
                               ${FNL_PREFIX_MAP})
    endif()
endif()
target_compile_options(round PRIVATE ${FNL_WARNINGS} ${FNL_PREFIX_MAP})
target_compile_options(pace PRIVATE ${FNL_WARNINGS} ${FNL_PREFIX_MAP})
target_compile_options(bench PRIVATE ${FNL_WARNINGS} ${FNL_PREFIX_MAP})
# The fetches a bare machine's debug info take: tools/fetchlib.h, one
# directory above the drive tools'.
foreach(_t ${_drive_tools})
    target_include_directories(${_t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tools)
endforeach()
if(FNL_HAS_NO_SANITIZE)
    # They run during a round, not inside the program under test.
    foreach(_t ${_drive_tools})
        target_compile_options(${_t} PRIVATE -fno-sanitize=all)
        target_link_options(${_t} PRIVATE -fno-sanitize=all)
    endforeach()
endif()
