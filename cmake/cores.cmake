# SPDX-License-Identifier: GPL-3.0-or-later
# The Xbox 360 and original Xbox cores, built by the main build with the pinned LLVM
# (-DRECOMP_BUILD_CORES=ON; batch 5 of the Xbox cores plan, Dec 19 2026).
#
# The cores keep their own CMake projects (cores/x360, cores/xbox: MIT, like their sources),
# because they are built differently from this program: the Xbox 360 core uses ReXGlue's packages
# (clang's GNU-style driver, C++23, the DLL C runtime) and the original Xbox core xboxrecomp's
# libraries, while this program uses clang-cl and the static C runtime. So each is an
# ExternalProject of this build: same build folder, same pinned LLVM (cmake/llvm-toolchain.cmake,
# tools/fetch_toolchain.py), built with `cmake --build` like everything else, no Visual Studio
# clang. The toolkits come from their official repositories at pinned commits, with RecompArch's
# patches applied (tools/fetch_cores.py, run once; CI caches them):
#   rexglue_sdk   ReXGlue SDK 0.15.0 from source -> <build>/cores/rexglue-install
#   core_x360     cores/x360 against it: recomparch_x360_check (the self-test) and every installed
#                 Xbox 360 game's program -> <RECOMP_OUT_DIR>/cores/x360/
#   core_xbox     cores/xbox with xboxrecomp 0.18.0 (Windows): recomparch_xbox_check and every
#                 Xbox game with recompiled code (cores/xbox/generate.py) -> <RECOMP_OUT_DIR>/cores/xbox/
#   cores         all of the above
# The self-tests stay in the build folder (<build>/cores/x360-build, <build>/cores/xbox-build);
# the games' programs go where the launcher starts them from, as before.
#
# RECOMP_CORE_GAMES picks the cores' games (recipe folder names; empty: every installed one).
# RECOMP_REXGLUE_SRC / RECOMP_XBOXRECOMP_SRC use another copy of a toolkit's source (it must
# already hold RecompArch's patches for ReXGlue; cores/xbox applies its own patches).
#
# Android (batch 12 of the Xbox cores plan): the Xbox 360 core only, built with the NDK of this
# build (its toolchain file, ABI and API level are passed on; the Android app's own library uses
# the NDK's clang too, not the pinned LLVM). ReXGlue is a set of shared libraries there that share
# C++ objects, so it uses the shared C++ library (libc++_shared.so, shipped with them); the app's
# own library keeps the static one, and only plain C (family.h) crosses between the two, as with
# the /MT program and ReXGlue's /MD DLLs on Windows. Each game's console family library
# (lib.../librecomparch_x360.so) needs codegen, whose tool must run on the build machine:
# RECOMP_REXGLUE_HOST_TOOL = rexglue from a Windows or Linux build of the same patched SDK
# (without it only the SDK, the self-test and the family code build, as in CI). The original
# Xbox core is not ported to Android (its x86 code and Windows memory tricks: DESIGN.md batch 12).

option(RECOMP_BUILD_CORES "Also build the Xbox 360 and original Xbox cores (cores/x360, cores/xbox) with the pinned LLVM" OFF)
if(NOT RECOMP_BUILD_CORES)
    return()
endif()
if(NOT RECOMP_PINNED_LLVM AND NOT ANDROID)
    message(FATAL_ERROR "RECOMP_BUILD_CORES needs the pinned LLVM (the windows-clang / linux-clang presets)")
endif()
include(ExternalProject)
find_package(Python3 3.10 COMPONENTS Interpreter REQUIRED)

set(RECOMP_CORE_GAMES "" CACHE STRING "Xbox 360 / Xbox games the cores build (recipe folder names, ;-separated); empty: every installed one")
set(RECOMP_REXGLUE_SRC "" CACHE PATH "ReXGlue SDK source with RecompArch's patches (empty: the one tools/fetch_cores.py fetched)")
set(RECOMP_XBOXRECOMP_SRC "" CACHE PATH "xboxrecomp source (empty: the one tools/fetch_cores.py fetched)")

# A toolkit's fetched folder (tools/fetch_cores.py --print-dir), or a clear stop when it isn't there
function(_recomp_core_source key out)
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/fetch_cores.py" --print-dir ${key}
                    OUTPUT_VARIABLE dir OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE rc)
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/fetch_cores.py" --check ${key}
                    OUTPUT_QUIET RESULT_VARIABLE missing)
    if(NOT rc EQUAL 0 OR NOT missing EQUAL 0)
        message(FATAL_ERROR "RECOMP_BUILD_CORES: the ${key} source isn't fetched (${dir}). Fetch it once:\n"
                            "    python tools/fetch_cores.py ${key}\nthen configure again.")
    endif()
    file(TO_CMAKE_PATH "${dir}" dir)
    set(${out} "${dir}" PARENT_SCOPE)
endfunction()

set(_cores "${CMAKE_BINARY_DIR}/cores")
# (a ;-list goes to the cores with | between the names: ExternalProject's LIST_SEPARATOR)
string(REPLACE ";" "|" _core_games "${RECOMP_CORE_GAMES}")
# A build without game code (RECOMP_BUILD_GAME_CODE=OFF: what a release packages, tools/
# package_all.ps1 -Publish) builds no Xbox / Xbox 360 game either, even one installed or
# recompiled in this checkout: the package gets the cores' runtime and the player's PC builds the
# game's library from their own disc (tools/build_xbox_code.py; batch 10). Android keeps its
# games (it sets RECOMP_BUILD_GAME_CODE off for the GameCube/Wii code only; batch 12 builds the
# Xbox 360 library there).
if(NOT RECOMP_BUILD_GAME_CODE AND NOT ANDROID)
    set(_core_no_games ON)
else()
    set(_core_no_games OFF)
endif()
set(_llvm "${RECOMP_LLVM_DIR}/bin")
if(CMAKE_HOST_WIN32)
    set(_exe .exe)
else()
    set(_exe "")
endif()
# every game's recipe and the patches: a change re-runs this configure (new folder names)
file(GLOB _core_patches CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/cores/x360/patches/rexglue/*.patch"
                                          "${CMAKE_SOURCE_DIR}/cores/xbox/patches/*.patch")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_core_patches} "${CMAKE_SOURCE_DIR}/tools/fetch_cores.py")

# ---- Xbox 360: ReXGlue SDK from source, then cores/x360 against it ----
# clang / clang++ of the pinned LLVM (ReXGlue builds with clang's GNU-style driver, also on
# Windows, as its own presets do), lld, and ReXGlue's own release flags (-march=x86-64-v2)
if(RECOMP_REXGLUE_SRC)
    file(TO_CMAKE_PATH "${RECOMP_REXGLUE_SRC}" _rexglue_src)
else()
    _recomp_core_source(rexglue _rexglue_src)
endif()
if(ANDROID)
    # the NDK's toolchain file with this build's ABI and API level (clang, lld and the sysroot
    # come from it), the shared C++ library (see the top of this file)
    set(RECOMP_REXGLUE_HOST_TOOL "" CACHE FILEPATH "Android: the ReXGlue codegen tool (rexglue) built for this machine, for the games' codegen")
    set(_x360_args
        -DCMAKE_BUILD_TYPE=Release
        "-DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}"
        "-DANDROID_ABI=${ANDROID_ABI}"
        "-DANDROID_PLATFORM=${ANDROID_PLATFORM}"
        -DANDROID_STL=c++_shared)
else()
    set(_x360_args
        -DCMAKE_BUILD_TYPE=Release
        "-DCMAKE_C_COMPILER=${_llvm}/clang${_exe}"
        "-DCMAKE_CXX_COMPILER=${_llvm}/clang++${_exe}"
        -DCMAKE_C_FLAGS=-march=x86-64-v2
        -DCMAKE_CXX_FLAGS=-march=x86-64-v2
        -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld
        -DCMAKE_SHARED_LINKER_FLAGS=-fuse-ld=lld
        -DCMAKE_MODULE_LINKER_FLAGS=-fuse-ld=lld)
    if(CMAKE_HOST_WIN32)
        list(APPEND _x360_args "-DCMAKE_RC_COMPILER=${_llvm}/llvm-rc.exe" "-DCMAKE_AR=${_llvm}/llvm-ar.exe")
    else()
        # (ReXGlue looks for ld.lld-20 / ld.lld on the PATH for its Linux links: the pinned one)
        list(APPEND _x360_args "-DCMAKE_AR=${_llvm}/llvm-ar" "-DCMAKE_RANLIB=${_llvm}/llvm-ranlib"
                               "-DREXGLUE_LLD=${_llvm}/ld.lld")
    endif()
endif()

ExternalProject_Add(rexglue_sdk
    SOURCE_DIR "${_rexglue_src}"
    BINARY_DIR "${_cores}/rexglue-build"
    INSTALL_DIR "${_cores}/rexglue-install"
    DOWNLOAD_COMMAND "" UPDATE_COMMAND ""
    CMAKE_GENERATOR Ninja
    CMAKE_ARGS ${_x360_args} -DREXGLUE_BUILD_TESTS=OFF "-DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>"
    # (always asked: Ninja then rebuilds only what changed, so a patched source is picked up)
    BUILD_ALWAYS ON)

ExternalProject_Add(core_x360
    SOURCE_DIR "${CMAKE_SOURCE_DIR}/cores/x360"
    BINARY_DIR "${_cores}/x360-build"
    DOWNLOAD_COMMAND "" UPDATE_COMMAND "" INSTALL_COMMAND ""
    CMAKE_GENERATOR Ninja
    CMAKE_ARGS ${_x360_args}
        "-DREXSDK_PREFIX=${_cores}/rexglue-install"
        "-DRECOMP_X360_OUT_DIR=${RECOMP_OUT_DIR}/cores/x360"
        "-DRECOMP_GAMES=${_core_games}"
        "-DRECOMP_CORE_NO_GAMES=${_core_no_games}"
        "-DRECOMP_REXGLUE_HOST_TOOL=${RECOMP_REXGLUE_HOST_TOOL}"
    LIST_SEPARATOR |
    DEPENDS rexglue_sdk
    BUILD_ALWAYS ON)
set(_core_targets core_x360)

# ---- original Xbox: cores/xbox with xboxrecomp ----
# Windows: clang-cl, lld-link, llvm-lib, llvm-mt, llvm-rc of the pinned LLVM (as this program's own
# build). Linux (batch 11): clang and lld of the pinned LLVM; xboxrecomp's POSIX runtime libraries
# (SDL2, OpenGL through libepoxy, OpenSSL) and the self-test build, the games' console family
# libraries not yet (cores/xbox/game.cmake says what is missing).
if(RECOMP_XBOXRECOMP_SRC)
    file(TO_CMAKE_PATH "${RECOMP_XBOXRECOMP_SRC}" _xboxrecomp_src)
elseif(WIN32 OR (UNIX AND NOT ANDROID AND NOT APPLE))
    _recomp_core_source(xboxrecomp _xboxrecomp_src)
endif()
if(UNIX AND NOT ANDROID AND NOT APPLE)
    ExternalProject_Add(core_xbox
        SOURCE_DIR "${CMAKE_SOURCE_DIR}/cores/xbox"
        BINARY_DIR "${_cores}/xbox-build"
        DOWNLOAD_COMMAND "" UPDATE_COMMAND "" INSTALL_COMMAND ""
        CMAKE_GENERATOR Ninja
        CMAKE_ARGS
            -DCMAKE_BUILD_TYPE=Release
            "-DCMAKE_C_COMPILER=${_llvm}/clang"
            "-DCMAKE_CXX_COMPILER=${_llvm}/clang++"
            -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld
            -DCMAKE_SHARED_LINKER_FLAGS=-fuse-ld=lld
            "-DCMAKE_AR=${_llvm}/llvm-ar"
            "-DCMAKE_RANLIB=${_llvm}/llvm-ranlib"
            "-DXBOXRECOMP_DIR=${_xboxrecomp_src}"
            "-DRECOMP_XBOX_OUT_DIR=${RECOMP_OUT_DIR}/cores/xbox"
            "-DRECOMP_GAMES=${_core_games}"
        LIST_SEPARATOR |
        BUILD_ALWAYS ON)
    list(APPEND _core_targets core_xbox)
endif()
if(WIN32)
    ExternalProject_Add(core_xbox
        SOURCE_DIR "${CMAKE_SOURCE_DIR}/cores/xbox"
        BINARY_DIR "${_cores}/xbox-build"
        DOWNLOAD_COMMAND "" UPDATE_COMMAND "" INSTALL_COMMAND ""
        CMAKE_GENERATOR Ninja
        CMAKE_ARGS
            -DCMAKE_BUILD_TYPE=Release
            "-DCMAKE_C_COMPILER=${_llvm}/clang-cl.exe"
            "-DCMAKE_CXX_COMPILER=${_llvm}/clang-cl.exe"
            "-DCMAKE_LINKER=${_llvm}/lld-link.exe"
            "-DCMAKE_AR=${_llvm}/llvm-lib.exe"
            "-DCMAKE_MT=${_llvm}/llvm-mt.exe"
            "-DCMAKE_RC_COMPILER=${_llvm}/llvm-rc.exe"
            "-DXBOXRECOMP_DIR=${_xboxrecomp_src}"
            "-DRECOMP_XBOX_OUT_DIR=${RECOMP_OUT_DIR}/cores/xbox"
            "-DRECOMP_GAMES=${_core_games}"
            "-DRECOMP_CORE_NO_GAMES=${_core_no_games}"
        LIST_SEPARATOR |
        BUILD_ALWAYS ON)
    list(APPEND _core_targets core_xbox)
endif()

add_custom_target(cores DEPENDS ${_core_targets})
if(ANDROID)
    message(STATUS "Cores: ${_core_targets} for Android ${ANDROID_ABI} with the NDK (ReXGlue ${_rexglue_src})")
else()
    message(STATUS "Cores: ${_core_targets} with the pinned LLVM ${RECOMP_LLVM_VERSION} (ReXGlue ${_rexglue_src})")
endif()
