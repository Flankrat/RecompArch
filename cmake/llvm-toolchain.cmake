# SPDX-License-Identifier: GPL-3.0-or-later
# The pinned LLVM for building the program (the windows-clang and linux-clang presets).
#
# One compiler everywhere: the program, CI, releases and the game code players build all use
# the LLVM release pinned in tools/fetch_toolchain.py (LLVM_VERSION, by version and SHA-256).
# This file reads the version from there, so bumping the pin moves the program's build too.
# The compiler set comes from `python tools/fetch_toolchain.py --developer`,
# which unpacks it into <cache>/llvm-<version>-<windows|linux|macos>-dev/. The cache is
# $RECOMP_TOOLCHAIN_CACHE when set, else build/toolchain-cache in this checkout;
# -DRECOMP_LLVM_DIR=<folder with bin/clang> points at another copy of the same release.
#
# On Windows only the compiler, linker and tools change: Visual Studio's C++ library and the
# Windows SDK still come from a Visual Studio developer environment (tools/dev_build.ps1 sets
# one up), as before.
#
# On macOS too only the compiler and its tools change: headers, C++ library and linker are Xcode's
# (or its command line tools'), which only the people building the program need, never players.
#
# For a compiler of your own, use the windows-clang-system / linux-clang-system presets
# instead (not supported when older than the pin: CMakeLists.txt warns).

get_filename_component(_recomp_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
file(STRINGS "${_recomp_root}/tools/fetch_toolchain.py" _recomp_pin REGEX "^LLVM_VERSION = '[0-9.]+'")
if(CMAKE_HOST_APPLE)   # (its own pin: tools/fetch_toolchain.py says why)
    file(STRINGS "${_recomp_root}/tools/fetch_toolchain.py" _recomp_pin REGEX "^LLVM_VERSION_MACOS = '[0-9.]+'")
endif()
string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" RECOMP_LLVM_VERSION "${_recomp_pin}")
if(NOT RECOMP_LLVM_VERSION)
    message(FATAL_ERROR "cmake/llvm-toolchain.cmake: no LLVM_VERSION in tools/fetch_toolchain.py")
endif()

if(CMAKE_HOST_WIN32)
    set(_recomp_plat windows)
    set(_recomp_exe .exe)
elseif(CMAKE_HOST_APPLE)
    set(_recomp_plat macos)
    set(_recomp_exe "")
else()
    set(_recomp_plat linux)
    set(_recomp_exe "")
endif()

if(NOT RECOMP_LLVM_DIR)
    if(DEFINED ENV{RECOMP_TOOLCHAIN_CACHE} AND NOT "$ENV{RECOMP_TOOLCHAIN_CACHE}" STREQUAL "")
        set(_recomp_cache "$ENV{RECOMP_TOOLCHAIN_CACHE}")
    else()
        set(_recomp_cache "${_recomp_root}/build/toolchain-cache")
    endif()
    file(TO_CMAKE_PATH "${_recomp_cache}/llvm-${RECOMP_LLVM_VERSION}-${_recomp_plat}-dev" RECOMP_LLVM_DIR)
endif()
set(RECOMP_LLVM_DIR "${RECOMP_LLVM_DIR}" CACHE PATH "The pinned LLVM's developer folder (tools/fetch_toolchain.py --developer)")
set(RECOMP_LLVM_VERSION "${RECOMP_LLVM_VERSION}" CACHE INTERNAL "")

set(_recomp_bin "${RECOMP_LLVM_DIR}/bin")
if(NOT EXISTS "${_recomp_bin}/clang${_recomp_exe}")
    message(FATAL_ERROR
        "The pinned LLVM ${RECOMP_LLVM_VERSION} is not in ${RECOMP_LLVM_DIR}.\n"
        "Fetch it once (LLVM's release archive; Python 3.14 or newer, or the zstd command):\n"
        "    python tools/fetch_toolchain.py --developer\n"
        "then configure again. (Or use the *-system presets with a compiler of your own.)")
endif()

# the toolchain's own tools first: CMake also looks for llvm-lib / llvm-ar, clang-scan-deps,
# llvm-rc ... beside the compiler
list(PREPEND CMAKE_PROGRAM_PATH "${_recomp_bin}")
if(CMAKE_HOST_WIN32)
    set(CMAKE_C_COMPILER "${_recomp_bin}/clang-cl.exe")
    set(CMAKE_CXX_COMPILER "${_recomp_bin}/clang-cl.exe")
    set(CMAKE_LINKER "${_recomp_bin}/lld-link.exe" CACHE FILEPATH "" FORCE)
    set(CMAKE_MT "${_recomp_bin}/llvm-mt.exe" CACHE FILEPATH "" FORCE)
    set(CMAKE_AR "${_recomp_bin}/llvm-lib.exe" CACHE FILEPATH "" FORCE)
else()
    set(CMAKE_C_COMPILER "${_recomp_bin}/clang")
    set(CMAKE_CXX_COMPILER "${_recomp_bin}/clang++")
    set(CMAKE_AR "${_recomp_bin}/llvm-ar" CACHE FILEPATH "" FORCE)
    set(CMAKE_RANLIB "${_recomp_bin}/llvm-ranlib" CACHE FILEPATH "" FORCE)
endif()
if(CMAKE_HOST_APPLE)
    # Apple's SDK of the Xcode in use: LLVM's own clang doesn't look for one by itself, and CMake 4
    # no longer names one either
    if(NOT CMAKE_OSX_SYSROOT)
        execute_process(COMMAND xcrun --sdk macosx --show-sdk-path OUTPUT_VARIABLE _recomp_sdk
                        OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE _recomp_xcrun)
        if(NOT _recomp_xcrun EQUAL 0 OR NOT IS_DIRECTORY "${_recomp_sdk}")
            message(FATAL_ERROR "No macOS SDK found: building the program needs Xcode or its command line tools "
                                "(xcode-select --install)")
        endif()
        set(CMAKE_OSX_SYSROOT "${_recomp_sdk}" CACHE PATH "Apple's macOS SDK")
    endif()
    # Apple's linker (the default) signs what it links; Apple silicon runs nothing unsigned
endif()
set(RECOMP_PINNED_LLVM ON CACHE INTERNAL "configured through cmake/llvm-toolchain.cmake")
