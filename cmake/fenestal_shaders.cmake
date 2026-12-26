# SPDX-License-Identifier: MIT
#
# Copyright (c) 2026 Janos Sonntag
#
# fnl_add_shaders(): a consumer's GLSL compiled for every renderer the
# library was built with, by the tools and on the conventions the library's
# own shaders take (DESIGN *One shader source*), so that a program with a
# scene per renderer writes one shader and none of the commands.
#
#     fnl_add_shaders(<name>
#         SHADERS <file>...         GLSL, its stage by its last extension:
#                                   .vert, .frag or .comp
#         [TARGETS <target>...]     each given the headers' directory and
#                                   built after them
#         [OUTPUT_DIR <dir>]        default <name>, and where relative, below
#                                   ${CMAKE_CURRENT_BINARY_DIR}
#         [RENDERERS <renderer>...] those the program has a scene for, of
#                                   the library's (FNL_RENDERERS); default
#                                   all of the library's
#         [DEPENDS <file>...])      what the shaders #include
#
# For each <file>, its name with each '.' an '_' as <var> (cube.vert is
# cube_vert):
#
#     vulkan  <file>.h       `const uint32_t <var>_spv[]`, SPIR-V by
#                            glslangValidator, validated where it can
#     d3d12   <file>.dxil.h  `<var>_dxil`, DXIL by dxc (FNL_DXC) from
#                            spirv-cross's HLSL, Y flipped, so the picture
#                            is Vulkan's as fnl_d3d12.h says
#     metal   <file>.msl.h   `static const char <var>_msl[]`, spirv-cross's
#                            MSL on FNL_MSL_FLAGS, compiled by the device
#
# <name> is a custom target that makes them, and <name>_DIR in the caller's
# scope is where. One target for every program that takes the headers: a
# custom command listed among the sources of two would run twice at once
# under make.
#
# Defined by the library's CMakeLists.txt and called from the directory that
# added it, so it reads what it needs from the cache alone: a variable of
# the library's directory is not seen from the caller's.

function(fnl_add_shaders name)
    cmake_parse_arguments(PARSE_ARGV 1 A ""
                          "OUTPUT_DIR" "SHADERS;TARGETS;RENDERERS;DEPENDS")
    if(A_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "fnl_add_shaders(${name}): unknown arguments "
                            "${A_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT A_SHADERS)
        message(FATAL_ERROR "fnl_add_shaders(${name}): no SHADERS")
    endif()
    # A relative one is the caller's build directory's, as a custom command's
    # output is; the directory and the include path would else be made below
    # its sources.
    set(_dir "${A_OUTPUT_DIR}")
    if(NOT _dir)
        set(_dir ${name})
    endif()
    get_filename_component(_dir "${_dir}" ABSOLUTE
                           BASE_DIR ${CMAKE_CURRENT_BINARY_DIR})
    # A renderer the library was built without has no scene to be handed,
    # and its tools may not be here: dxc is named only where it draws.
    set(_renderers "${FNL_RENDERERS}")
    if(A_RENDERERS)
        set(_renderers)
        foreach(_r IN LISTS A_RENDERERS)
            # A name that is no renderer's is a mistake, not a renderer
            # this build lacks: said, before it is an empty target and a
            # header not found.
            if(NOT _r MATCHES "^(vulkan|d3d12|metal)$")
                message(FATAL_ERROR "fnl_add_shaders(${name}): RENDERERS "
                                    "'${_r}' is none of vulkan, d3d12, metal")
            endif()
            if(_r IN_LIST FNL_RENDERERS)
                list(APPEND _renderers ${_r})
            endif()
        endforeach()
    endif()
    file(MAKE_DIRECTORY ${_dir})
    set(_xlate OFF)
    if(d3d12 IN_LIST _renderers OR metal IN_LIST _renderers)
        set(_xlate ON)
    endif()
    if(NOT FNL_SHADER_GLSLANG)
        message(FATAL_ERROR "fnl_add_shaders(${name}): no glslangValidator")
    endif()
    if(_xlate AND NOT FNL_SPIRV_CROSS)
        message(FATAL_ERROR "fnl_add_shaders(${name}): Direct3D 12 and "
                            "Metal take spirv-cross's translation, and "
                            "spirv-cross is not installed")
    endif()
    if(d3d12 IN_LIST _renderers AND NOT FNL_DXC)
        message(FATAL_ERROR "fnl_add_shaders(${name}): Direct3D 12 takes "
                            "DXIL, and FNL_DXC names no dxc")
    endif()

    set(_outs)
    set(_names)
    foreach(_s IN LISTS A_SHADERS)
        get_filename_component(_in ${_s} ABSOLUTE)
        get_filename_component(_file ${_s} NAME)
        # Named by its file name alone, so two of one name from two
        # directories would write one header twice.
        if(_file IN_LIST _names)
            message(FATAL_ERROR "fnl_add_shaders(${name}): two shaders are "
                                "named ${_file}; their headers would be one")
        endif()
        list(APPEND _names ${_file})
        get_filename_component(_ext ${_s} LAST_EXT)
        # glslang takes --vn verbatim, and `cube.vert_spv` is not a C name.
        string(REPLACE "." "_" _var ${_file})
        if(_ext STREQUAL ".vert")
            set(_profile vs_6_0)
        elseif(_ext STREQUAL ".frag")
            set(_profile ps_6_0)
        elseif(_ext STREQUAL ".comp")
            set(_profile cs_6_0)
        else()
            message(FATAL_ERROR "fnl_add_shaders(${name}): ${_s}: a stage "
                                "is .vert, .frag or .comp")
        endif()
        set(_out ${_dir}/${_file})
        if(vulkan IN_LIST _renderers)
            add_custom_command(
                OUTPUT ${_out}.h
                COMMAND ${FNL_SHADER_GLSLANG} -V ${FNL_SHADER_SPIRV_VAL}
                        ${_in} --vn ${_var}_spv -o ${_out}.h
                DEPENDS ${_in} ${A_DEPENDS}
                VERBATIM)
            list(APPEND _outs ${_out}.h)
        endif()
        if(_xlate)
            # The SPIR-V either translation is made from.
            add_custom_command(
                OUTPUT ${_out}.spv
                COMMAND ${FNL_SHADER_GLSLANG} -V ${_in} -o ${_out}.spv
                DEPENDS ${_in} ${A_DEPENDS}
                VERBATIM)
        endif()
        if(d3d12 IN_LIST _renderers)
            add_custom_command(
                OUTPUT ${_out}.dxil.h
                BYPRODUCTS ${_out}.hlsl
                COMMAND ${FNL_SPIRV_CROSS} ${_out}.spv --hlsl
                        --shader-model ${FNL_SHADER_HLSL_MODEL} --flip-vert-y
                        --output ${_out}.hlsl
                COMMAND ${FNL_DXC} -nologo -T ${_profile} -E main
                        -Vn ${_var}_dxil -Fh ${_out}.dxil.h ${_out}.hlsl
                DEPENDS ${_out}.spv ${FNL_DXC}
                VERBATIM)
            list(APPEND _outs ${_out}.dxil.h)
        endif()
        if(metal IN_LIST _renderers)
            add_custom_command(
                OUTPUT ${_out}.msl.h
                BYPRODUCTS ${_out}.msl
                COMMAND ${FNL_SPIRV_CROSS} ${_out}.spv ${FNL_MSL_FLAGS}
                        --output ${_out}.msl
                COMMAND ${CMAKE_COMMAND} -DIN=${_out}.msl -DOUT=${_out}.msl.h
                        -DVAR=${_var}_msl -P ${FNL_EMBED_TEXT}
                DEPENDS ${_out}.spv ${FNL_EMBED_TEXT}
                VERBATIM)
            list(APPEND _outs ${_out}.msl.h)
        endif()
    endforeach()

    # Empty where the library has none of the renderers asked for: the
    # program then has no scene to build, and the target makes nothing.
    add_custom_target(${name} DEPENDS ${_outs})
    foreach(_t IN LISTS A_TARGETS)
        target_include_directories(${_t} PRIVATE ${_dir})
        add_dependencies(${_t} ${name})
    endforeach()
    set(${name}_DIR ${_dir} PARENT_SCOPE)
endfunction()
