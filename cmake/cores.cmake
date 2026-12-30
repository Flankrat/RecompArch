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

# (OFF: no original Xbox core at all)
option(RECOMP_CORE_XBOX "Build the original Xbox core (cores/xbox) too" ON)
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

# A sub-build's own build folder remembers the source folder it was set up for (its CMakeCache.txt:
# CMAKE_HOME_DIRECTORY, and the settings this file passes on). The toolkits' fetched folders are
# named by a hash of their pinned commit and patches (tools/fetch_cores.py: rexglue-sdk-0.15.0-<hash>),
# so every new patch moves the source to a new folder, and CMake then refuses the old build folder
# ("The current CMakeCache.txt directory ... is different than the directory ... where
# CMakeCache.txt was created" / "source does not match the source used to generate cache"). That
# stopped every existing build after every ReXGlue patch, and each developer had to move
# <build>/rexglue_sdk-prefix and <build>/cores/rexglue-build aside by hand (twice in one day in
# batches 10 and 11). So each configure of this project looks first: a sub-build folder whose
# cache names another source (or another value of a setting checked below) is removed together
# with its ExternalProject step stamps, and that sub-build starts fresh. It would be rebuilt in
# full anyway (every compile command names the old folder); only the refusal is avoided. A
# folder that matches is left alone, so an unchanged source still builds incrementally.
#   _recomp_core_fresh_build(<name> <build folder> <the source folder it must be set up for>
#                            [<CACHE_VARIABLE>=<value it must have> ...])
function(_recomp_core_fresh_build name bld src)
    set(cache "${bld}/CMakeCache.txt")
    if(NOT EXISTS "${cache}")
        return()
    endif()
    set(want "CMAKE_HOME_DIRECTORY=${src}" ${ARGN})
    set(stale "")
    foreach(pair IN LISTS want)
        string(FIND "${pair}" "=" eq)
        string(SUBSTRING "${pair}" 0 ${eq} key)
        math(EXPR vstart "${eq} + 1")
        string(SUBSTRING "${pair}" ${vstart} -1 expected)
        file(STRINGS "${cache}" line REGEX "^${key}:[A-Z]+=" LIMIT_COUNT 1)
        if(NOT line)
            continue()   # (a setting the folder's cache never had: nothing to compare)
        endif()
        string(REGEX REPLACE "^[^=]*=" "" have "${line}")
        # (paths: the same folder spelled with another slash or drive letter case is the same)
        file(TO_CMAKE_PATH "${have}" have_n)
        file(TO_CMAKE_PATH "${expected}" expected_n)
        if(CMAKE_HOST_WIN32)
            string(TOLOWER "${have_n}" have_n)
            string(TOLOWER "${expected_n}" expected_n)
        endif()
        if(NOT have_n STREQUAL expected_n)
            list(APPEND stale "${key} (was ${have}, now ${expected})")
        endif()
    endforeach()
    if(stale)
        string(REPLACE ";" "; " stale_text "${stale}")
        message(STATUS "Cores: ${name}'s build folder was set up for another ${stale_text}: starting it afresh")
        file(REMOVE_RECURSE "${bld}" "${CMAKE_BINARY_DIR}/${name}-prefix")
    endif()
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

# Windows: the cores' code (ReXGlue's SDK, both cores, the games' libraries) is built for
# x86_64-w64-mingw32 with the pinned clang, LLVM's libc++ and the MinGW-w64 headers and import
# libraries (cmake/llvm-mingw-toolchain.cmake), not against Visual Studio's C++ library and the
# Windows SDK. A player's PC builds each game's library the same way from the build kit, and all
# of that may be shipped, so players install nothing (tools/build_xbox_code.py). The program
# itself stays clang-cl / the MSVC ABI: the two meet only through family.h's C interface.
# OFF: the cores against Visual Studio's C++ library as before (a developer's comparison build).
# The sysroot comes from tools/fetch_toolchain.py --mingw (fetched once into the toolchain cache
# that holds the pinned LLVM, which also gets compiler-rt's builtins for the target).
if(WIN32 AND NOT ANDROID)
    option(RECOMP_CORES_MINGW "Windows: build the Xbox cores for x86_64-w64-mingw32 (libc++, MinGW-w64), no Visual Studio C++ library" ON)
else()
    set(RECOMP_CORES_MINGW OFF)
endif()
if(RECOMP_CORES_MINGW)
    get_filename_component(_mingw_cache "${RECOMP_LLVM_DIR}" DIRECTORY)
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/fetch_toolchain.py" --mingw --cache "${_mingw_cache}"
                    OUTPUT_VARIABLE _mingw_out RESULT_VARIABLE rc)
    string(STRIP "${_mingw_out}" _mingw_out)
    string(REGEX REPLACE ".*\n" "" _mingw_dir "${_mingw_out}")   # (its last line: the folder)
    if(NOT rc EQUAL 0 OR NOT EXISTS "${_mingw_dir}/include/c++/v1")
        message(FATAL_ERROR "RECOMP_CORES_MINGW: the MinGW-w64 sysroot isn't there (${_mingw_out}). Fetch it once:\n"
                            "    python tools/fetch_toolchain.py --mingw --cache ${_mingw_cache}\n"
                            "then configure again (or -DRECOMP_CORES_MINGW=OFF for Visual Studio's C++ library).")
    endif()
    file(TO_CMAKE_PATH "${_mingw_dir}" _mingw_dir)
    set(_mingw_args -DCMAKE_BUILD_TYPE=Release
                    "-DCMAKE_TOOLCHAIN_FILE=${CMAKE_SOURCE_DIR}/cmake/llvm-mingw-toolchain.cmake"
                    "-DRECOMP_LLVM_DIR=${RECOMP_LLVM_DIR}" "-DRECOMP_MINGW_DIR=${_mingw_dir}")
    # (and the toolchain file's own hash: its flags are taken only when a build folder is first set
    # up, so a changed file starts the sub-builds afresh too)
    file(SHA256 "${CMAKE_SOURCE_DIR}/cmake/llvm-mingw-toolchain.cmake" _mingw_tc_hash)
    string(SUBSTRING "${_mingw_tc_hash}" 0 12 _mingw_tc_hash)
    # One C++ library for the whole hub (owner ruling Dec 21): ReXGlue's DLLs, its codegen tool and
    # every game's library use libc++ from one shared rexcxx.dll (ReXGlue patch 0060: libc++,
    # libunwind and ReXGlue's host allocator together, so every operator new / delete of the
    # process, libc++'s own included, ends in the same allocator), instead of a static copy in each.
    # OFF: libc++ linked statically into each binary, as PR #42 first did (for a game exported as a
    # program of its own, which carries its C++ library with it, and for comparisons).
    option(RECOMP_CORES_SHARED_CXX "Windows MinGW cores: one shared C++ library (rexcxx.dll) instead of a static libc++ in each DLL" ON)
    if(RECOMP_CORES_SHARED_CXX)
        list(APPEND _mingw_args -DREXGLUE_SHARED_CXX_RUNTIME=ON)
        set(_mingw_cxx shared-cxx)
    else()
        list(APPEND _mingw_args -DREXGLUE_SHARED_CXX_RUNTIME=OFF)
        set(_mingw_cxx static-cxx)
    endif()
    set(_cores_mode "mingw ${_mingw_dir} ${_mingw_tc_hash} ${_mingw_cxx}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/cmake/llvm-mingw-toolchain.cmake")
else()
    set(_cores_mode "default")
endif()
if(RECOMP_PATH_FLAGS)   # (such flags are taken only when a build folder is first set up)
    string(APPEND _cores_mode " short-paths")
endif()
# The sub-builds of the other mode can't be reused (another compiler target and C++ library, which
# CMake fixes when a build folder is first set up): a change of mode starts them afresh.
if(EXISTS "${_cores}/toolchain.txt")
    file(READ "${_cores}/toolchain.txt" _cores_was)
    if(NOT _cores_was STREQUAL _cores_mode)
        message(STATUS "Cores: the toolchain changed (${_cores_was} -> ${_cores_mode}): starting the cores' builds afresh")
        foreach(_sub rexglue-build rexglue-install x360-build xbox-build)
            file(REMOVE_RECURSE "${_cores}/${_sub}")
        endforeach()
        foreach(_sub rexglue_sdk core_x360 core_xbox)
            file(REMOVE_RECURSE "${CMAKE_BINARY_DIR}/${_sub}-prefix")
        endforeach()
    endif()
endif()
file(WRITE "${_cores}/toolchain.txt" "${_cores_mode}")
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
    if(RECOMP_PATH_FLAGS)
        list(APPEND _x360_args "-DCMAKE_C_FLAGS=${RECOMP_PATH_FLAGS}" "-DCMAKE_CXX_FLAGS=${RECOMP_PATH_FLAGS}")
    endif()
elseif(RECOMP_CORES_MINGW)
    # (the toolchain file takes the flags this way: CMAKE_CXX_FLAGS would replace its -stdlib=libc++)
    set(_x360_args ${_mingw_args} "-DRECOMP_MINGW_FLAGS=-march=x86-64-v2${RECOMP_PATH_FLAGS}")
else()
    set(_x360_args
        -DCMAKE_BUILD_TYPE=Release
        "-DCMAKE_C_COMPILER=${_llvm}/clang${_exe}"
        "-DCMAKE_CXX_COMPILER=${_llvm}/clang++${_exe}"
        "-DCMAKE_C_FLAGS=-march=x86-64-v2${RECOMP_PATH_FLAGS}"
        "-DCMAKE_CXX_FLAGS=-march=x86-64-v2${RECOMP_PATH_FLAGS}"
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

_recomp_core_fresh_build(rexglue_sdk "${_cores}/rexglue-build" "${_rexglue_src}")
ExternalProject_Add(rexglue_sdk
    SOURCE_DIR "${_rexglue_src}"
    BINARY_DIR "${_cores}/rexglue-build"
    INSTALL_DIR "${_cores}/rexglue-install"
    DOWNLOAD_COMMAND "" UPDATE_COMMAND ""
    CMAKE_GENERATOR Ninja
    CMAKE_ARGS ${_x360_args} -DREXGLUE_BUILD_TESTS=OFF "-DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>"
    # (always asked: Ninja then rebuilds only what changed, so a patched source is picked up)
    BUILD_ALWAYS ON)

_recomp_core_fresh_build(core_x360 "${_cores}/x360-build" "${CMAKE_SOURCE_DIR}/cores/x360"
                         "REXSDK_PREFIX=${_cores}/rexglue-install")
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
# build). Linux: clang and lld of the pinned LLVM; xboxrecomp's POSIX runtime, hosted (nothing but
# the C library: toolkit patch 0012).
if(NOT RECOMP_CORE_XBOX)
    message(STATUS "Cores: the original Xbox core is off (RECOMP_CORE_XBOX)")
elseif(RECOMP_XBOXRECOMP_SRC)
    file(TO_CMAKE_PATH "${RECOMP_XBOXRECOMP_SRC}" _xboxrecomp_src)
elseif(WIN32 OR (UNIX AND NOT ANDROID AND NOT APPLE))
    _recomp_core_source(xboxrecomp _xboxrecomp_src)
endif()
if(RECOMP_CORE_XBOX AND UNIX AND NOT ANDROID AND NOT APPLE)
    _recomp_core_fresh_build(core_xbox "${_cores}/xbox-build" "${CMAKE_SOURCE_DIR}/cores/xbox"
                             "XBOXRECOMP_DIR=${_xboxrecomp_src}")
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
            "-DRECOMP_VULKAN_HEADERS=${vulkan_headers_SOURCE_DIR}/include"
            "-DRECOMP_GAMES=${_core_games}"
            "-DRECOMP_CORE_NO_GAMES=${_core_no_games}"
        LIST_SEPARATOR |
        BUILD_ALWAYS ON)
    list(APPEND _core_targets core_xbox)
endif()
if(RECOMP_CORE_XBOX AND WIN32)
    _recomp_core_fresh_build(core_xbox "${_cores}/xbox-build" "${CMAKE_SOURCE_DIR}/cores/xbox"
                             "XBOXRECOMP_DIR=${_xboxrecomp_src}")
    if(RECOMP_CORES_MINGW)
        set(_xbox_tools ${_mingw_args})
    else()
        set(_xbox_tools
            -DCMAKE_BUILD_TYPE=Release
            "-DCMAKE_C_COMPILER=${_llvm}/clang-cl.exe"
            "-DCMAKE_CXX_COMPILER=${_llvm}/clang-cl.exe"
            "-DCMAKE_LINKER=${_llvm}/lld-link.exe"
            "-DCMAKE_AR=${_llvm}/llvm-lib.exe"
            "-DCMAKE_MT=${_llvm}/llvm-mt.exe"
            "-DCMAKE_RC_COMPILER=${_llvm}/llvm-rc.exe")
    endif()
    ExternalProject_Add(core_xbox
        SOURCE_DIR "${CMAKE_SOURCE_DIR}/cores/xbox"
        BINARY_DIR "${_cores}/xbox-build"
        DOWNLOAD_COMMAND "" UPDATE_COMMAND "" INSTALL_COMMAND ""
        CMAKE_GENERATOR Ninja
        CMAKE_ARGS
            ${_xbox_tools}
            "-DXBOXRECOMP_DIR=${_xboxrecomp_src}"
            "-DRECOMP_XBOX_OUT_DIR=${RECOMP_OUT_DIR}/cores/xbox"
            "-DRECOMP_VULKAN_HEADERS=${vulkan_headers_SOURCE_DIR}/include"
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
