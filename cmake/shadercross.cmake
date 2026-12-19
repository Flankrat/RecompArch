# SPDX-License-Identifier: GPL-3.0-or-later
# Post-processing shaders (runtime/gx/postprocess.cpp) are written in Dolphin's GLSL format, and
# are compiled the way Dolphin compiles shaders for its Vulkan and D3D backends: GLSL to SPIR-V
# with glslang, then SPIR-V to HLSL with SPIRV-Cross (runtime/gx/glsl_hlsl.cpp), which every
# backend then compiles like any other shader (Gfx_CompileShader).
#
# glslang (https://github.com/KhronosGroup/glslang, BSD-3-Clause and friends): the GLSL front end
# and SPIR-V generator only (no HLSL input, no spirv-opt, no tools). Its SPIRV/hex_float.h is
# SPIRV-Tools' header under Apache-2.0, which is not compatible with version 2 of the GPL (this
# program is GPL-2.0-or-later and stays usable under version 2), so it's replaced at
# download by cmake/glslang/hex_float.h (the little of it glslang uses, written for RecompArch),
# and bitutils.h, which only that header included, by an empty file (glslang's CMake lists it).
# Apache-2.0 code stays out of the main program (see CONTRIBUTING.md).
set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
set(ENABLE_PCH OFF CACHE BOOL "" FORCE)
set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(glslang
    URL https://github.com/KhronosGroup/glslang/archive/refs/tags/vulkan-sdk-1.4.341.0.tar.gz
    URL_HASH SHA256=18cdf7d40a39001dde842c6a1338b2c9321ac5e487139b9d52b4b9c666da3c86
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    PATCH_COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_LIST_DIR}/glslang/hex_float.h SPIRV/hex_float.h
          COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_LIST_DIR}/glslang/bitutils.h SPIRV/bitutils.h)
#
# SPIRV-Cross (https://github.com/KhronosGroup/SPIRV-Cross, Apache-2.0 OR MIT, used under MIT):
# its core and the GLSL and HLSL writers only, static.
set(SPIRV_CROSS_CLI OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_SHARED OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_STATIC ON CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_MSL OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_CPP OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_REFLECT OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_C_API OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_UTIL OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
set(SPIRV_CROSS_FORCE_PIC ON CACHE BOOL "" FORCE)   # (linked into the Android .so)
FetchContent_Declare(spirv_cross
    URL https://github.com/KhronosGroup/SPIRV-Cross/archive/refs/tags/vulkan-sdk-1.4.341.0.tar.gz
    URL_HASH SHA256=b2665ac9ddb65ff75a7ca2f6d410e73da443692742a1e3a5b7728ca6069a400c
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
FetchContent_MakeAvailable(glslang spirv_cross)
if(NOT MSVC_FRONTEND)
    set_target_properties(glslang glslang-default-resource-limits PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

# what runtime/gx/glsl_hlsl.cpp links
add_library(recomp_shadercross INTERFACE)
target_link_libraries(recomp_shadercross INTERFACE glslang::glslang glslang::glslang-default-resource-limits
                                                   spirv-cross-core spirv-cross-glsl spirv-cross-hlsl)
set(RECOMP_GLSLANG_LICENSE ${glslang_SOURCE_DIR}/LICENSE.txt)
set(RECOMP_SPIRV_CROSS_LICENSE ${spirv_cross_SOURCE_DIR}/LICENSES/MIT.txt)
