# SPDX-License-Identifier: GPL-3.0-or-later
# The pinned LLVM building for x86_64-w64-mingw32 (MinGW-w64 + LLVM's libc++): the Xbox and
# Xbox 360 cores' code a player builds, with nothing installed (no Visual Studio, no Build Tools).
#
# Why: the cores' code is C++ that needs a C++ standard library, a C runtime, Windows headers and
# import libraries. Microsoft's (the MSVC STL's vcruntime side, the UCRT headers, the Windows
# SDK) may not be shipped, so a player would have to install Visual Studio's Build Tools. The
# MinGW-w64 headers, its CRT start-up code and import libraries, and LLVM's libc++ / libunwind
# may be shipped (MinGW-w64: ZPL / public domain / MIT-style; libc++, libunwind, compiler-rt:
# Apache-2.0 WITH LLVM-exception), so RecompArch ships them in the build kit (tools/mingw, from
# llvm-mingw's release pinned in tools/fetch_toolchain.py) and the kit's own clang builds against
# them. The program at run time uses the C runtime Windows itself carries (the UCRT, part of
# Windows 10 and later) and rexcxx.dll (libc++ and libunwind, one shared copy; see below) shipped
# beside the ReXGlue SDK's DLLs.
#
# Only the cores' code is built this way: RecompArch.exe itself stays clang-cl / the MSVC ABI. The
# two meet only through runtime/family/family.h's C interface (ra_family_get), so their C++
# libraries never have to match.
#
# Input (cache variables or -D):
#   RECOMP_LLVM_DIR    folder with bin/clang(.exe) (the pinned LLVM; the kit's tools/llvm)
#   RECOMP_MINGW_DIR   the MinGW-w64 sysroot: include/, x86_64-w64-mingw32/lib and /bin
#                      (tools/fetch_toolchain.py --mingw; the kit's tools/mingw)
# The clang resource folder must hold lib/windows/libclang_rt.builtins-x86_64.a (compiler-rt's
# builtins for this target); fetch_toolchain puts it there beside the pinned clang.

if(NOT RECOMP_LLVM_DIR AND DEFINED ENV{RECOMP_LLVM_DIR})
    set(RECOMP_LLVM_DIR "$ENV{RECOMP_LLVM_DIR}")
endif()
if(NOT RECOMP_MINGW_DIR AND DEFINED ENV{RECOMP_MINGW_DIR})
    set(RECOMP_MINGW_DIR "$ENV{RECOMP_MINGW_DIR}")
endif()
if(NOT RECOMP_LLVM_DIR OR NOT RECOMP_MINGW_DIR)
    message(FATAL_ERROR "cmake/llvm-mingw-toolchain.cmake needs RECOMP_LLVM_DIR and RECOMP_MINGW_DIR")
endif()
file(TO_CMAKE_PATH "${RECOMP_LLVM_DIR}" RECOMP_LLVM_DIR)
file(TO_CMAKE_PATH "${RECOMP_MINGW_DIR}" RECOMP_MINGW_DIR)
set(RECOMP_LLVM_DIR "${RECOMP_LLVM_DIR}" CACHE PATH "The pinned LLVM (bin/clang)")
set(RECOMP_MINGW_DIR "${RECOMP_MINGW_DIR}" CACHE PATH "The MinGW-w64 sysroot (tools/fetch_toolchain.py --mingw)")
# try_compile projects get the same two folders
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES RECOMP_LLVM_DIR RECOMP_MINGW_DIR)

if(CMAKE_HOST_WIN32)
    set(_rm_exe .exe)
else()
    set(_rm_exe "")
endif()
set(_rm_bin "${RECOMP_LLVM_DIR}/bin")

# Not a cross build in CMake's sense when the build machine is Windows: the programs built here
# (ReXGlue's codegen tool) run on it, and the cores' CMake files treat CMAKE_CROSSCOMPILING as
# "can't run what it builds".
if(NOT CMAKE_HOST_WIN32)
    set(CMAKE_SYSTEM_NAME Windows)
    set(CMAKE_SYSTEM_PROCESSOR x86_64)
endif()

set(CMAKE_C_COMPILER "${_rm_bin}/clang${_rm_exe}")
set(CMAKE_CXX_COMPILER "${_rm_bin}/clang++${_rm_exe}")
set(CMAKE_ASM_COMPILER "${_rm_bin}/clang${_rm_exe}")
set(CMAKE_C_COMPILER_TARGET x86_64-w64-mingw32)
set(CMAKE_CXX_COMPILER_TARGET x86_64-w64-mingw32)
set(CMAKE_ASM_COMPILER_TARGET x86_64-w64-mingw32)
set(CMAKE_SYSROOT "${RECOMP_MINGW_DIR}")
set(CMAKE_AR "${_rm_bin}/llvm-ar${_rm_exe}" CACHE FILEPATH "" FORCE)
set(CMAKE_RANLIB "${_rm_bin}/llvm-ranlib${_rm_exe}" CACHE FILEPATH "" FORCE)
# llvm-rc acts as windres when its file is called llvm-windres (fetch_toolchain makes that link)
if(EXISTS "${_rm_bin}/llvm-windres${_rm_exe}")
    set(CMAKE_RC_COMPILER "${_rm_bin}/llvm-windres${_rm_exe}" CACHE FILEPATH "" FORCE)
endif()

# libc++ / libunwind / compiler-rt instead of libstdc++ / libgcc, LLD as the linker.
# -fms-extensions: ReXGlue's SEH scopes (rex/ppc/seh.h) use __try / __except, which clang
# accepts for MinGW targets with it and implements with Windows' own table-based SEH (the same
# __C_specific_handler the MSVC target uses).
# RECOMP_MINGW_FLAGS: more compile flags for every language (e.g. -march=x86-64-v2). Pass flags
# that way, not with CMAKE_C_FLAGS / CMAKE_CXX_FLAGS on the command line: those replace the
# *_INIT values below, and without -stdlib=libc++ clang looks for libstdc++.
set(RECOMP_MINGW_FLAGS "${RECOMP_MINGW_FLAGS}" CACHE STRING "More compile flags for the MinGW build (e.g. -march=x86-64-v2)")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES RECOMP_MINGW_FLAGS)
# Microsoft's DirectX-Headers (MIT; <sysroot>/directx, fetch_toolchain puts them there) before
# MinGW-w64's own D3D12 headers, which lag behind: ReXGlue's Direct3D 12 code uses
# ID3D12GraphicsCommandList9, D3D12_COMPARISON_FUNC_NONE and other newer names.
set(_rm_dx "")
if(EXISTS "${RECOMP_MINGW_DIR}/directx/d3d12.h")
    set(_rm_dx "-isystem \"${RECOMP_MINGW_DIR}/directx\"")
endif()
# RECOMP_CLANG_RESOURCE_DIR: clang's resource folder (its headers, compiler-rt's builtins), for a
# clang started from another folder than its own (the player's build: tools/build_xbox_code.py
# links the kit's clang into the game's work folder under the names the build needs)
set(RECOMP_CLANG_RESOURCE_DIR "${RECOMP_CLANG_RESOURCE_DIR}" CACHE PATH "clang's resource folder, when clang isn't in its own folder")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES RECOMP_CLANG_RESOURCE_DIR)
set(_rm_res "")
if(RECOMP_CLANG_RESOURCE_DIR)
    file(TO_CMAKE_PATH "${RECOMP_CLANG_RESOURCE_DIR}" _rm_res_dir)
    set(_rm_res "\"-resource-dir=${_rm_res_dir}\"")
endif()
set(CMAKE_C_FLAGS_INIT "-fms-extensions ${_rm_res} ${_rm_dx} ${RECOMP_MINGW_FLAGS}")
set(CMAKE_CXX_FLAGS_INIT "-stdlib=libc++ -fms-extensions ${_rm_res} ${_rm_dx} ${RECOMP_MINGW_FLAGS}")
set(CMAKE_ASM_FLAGS_INIT "${RECOMP_MINGW_FLAGS}")
# resource scripts (version information): llvm-windres preprocesses with the same clang, which
# needs the sysroot's headers (winresrc.h) and the target
set(CMAKE_RC_FLAGS_INIT "--target=pe-x86-64 -I \"${RECOMP_MINGW_DIR}/include\"")
# The C++ library. What links ReXGlue's shared C++ runtime (rex::cxx, rexcxx.dll: an SDK built with
# REXGLUE_SHARED_CXX_RUNTIME, cmake/cores.cmake RECOMP_CORES_SHARED_CXX, the default) takes libc++
# and libunwind from it alone: the target passes -nostdlib++ -unwindlib=none on, which win over
# the flags below. That is the hub's case: ReXGlue's DLLs, its codegen tool and every game's library
# share one copy. Everything else (and everything, with a static SDK) links libc++ and libunwind
# statically (-static-libstdc++ -static-libgcc, which clang applies to libc++ / libunwind too),
# never LLVM's own libc++.dll: ReXGlue replaces operator new / delete with forwarders to its host
# allocator, which that DLL would bypass for the strings and containers it builds itself (Windows
# DLLs don't interpose symbols as ELF does), and the allocator then refuses to free them. rexcxx
# holds the forwarders itself (ReXGlue patch 0060); static, each binary's libc++ calls that
# binary's forwarders. Exceptions cross DLLs either way (Windows' SEH unwinder; type_info compares
# by name).
set(RECOMP_MINGW_LINK_FLAGS "${RECOMP_MINGW_LINK_FLAGS}" CACHE STRING "More link flags for the MinGW build")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES RECOMP_MINGW_LINK_FLAGS)
# --gc-sections: unused COMDAT sections (inline functions and templates nobody calls, most of a
# static libc++'s) are dropped, as MSVC's release links do (/OPT:REF); about a quarter of each of
# ReXGlue's DLLs. Other sections (static constructors, exports) are always kept.
set(_rm_link "-fuse-ld=lld -stdlib=libc++ -rtlib=compiler-rt -unwindlib=libunwind -static-libstdc++ -static-libgcc -Wl,--gc-sections ${_rm_res} ${RECOMP_MINGW_LINK_FLAGS}")
set(CMAKE_EXE_LINKER_FLAGS_INIT "${_rm_link}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${_rm_link}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${_rm_link}")

# look for libraries and headers only in the sysroot; programs on the build machine
set(CMAKE_FIND_ROOT_PATH "${RECOMP_MINGW_DIR}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)
