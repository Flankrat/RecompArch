# SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
# RecompArch: the original Xbox core (recipes whose "core" is core_xbox).
#
# Built on xboxrecomp (github.com/sp00nznet/xboxrecomp, MIT; its APU library is from xemu,
# LGPL-2.1-or-later): its Python pipeline turns a game's default.xbe (x86) into C, and its
# runtime libraries supply the Xbox kernel, D3D8 on D3D11, DirectSound, the APU and input.
# Its own CMake project, like cores/x360, which the main build builds with the pinned LLVM's
# clang-cl (cmake/cores.cmake, -DRECOMP_BUILD_CORES=ON; MSVC's cl works but can be very slow on
# the generated code):
#
#   python tools/fetch_cores.py xboxrecomp      (the pinned toolkit, patches/ applied)
#   python cores/xbox/generate.py <game> --toolkit <that folder: fetch_cores.py --print-dir xboxrecomp>
#   cmake --preset windows-clang -DRECOMP_BUILD_CORES=ON && cmake --build --preset windows-clang --target cores
#
# By hand: cmake -S cores/xbox -B <build> -G Ninja -DCMAKE_BUILD_TYPE=Release
#          -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DXBOXRECOMP_DIR=<xboxrecomp clone>
#
# recomparch_xbox_check is always built (the toolkit's libraries build and link here,
# without any game). Every recipe with "core": "core_xbox" whose recompiled code exists
# (cores/xbox/generate.py <game>) gets its program and its console family library
# (cores/xbox/game.cmake), built into out/cores/xbox/: RecompArch's hub child loads the library
# (out/cores/xbox/<program>/recomparch_xbox.dll) and plays the game in its own process, or
# starts the program when the library isn't there (or RECOMP_XBOX_FAMILY=0).
cmake_minimum_required(VERSION 3.20)
project(RecompArchXbox C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

get_filename_component(RECOMPARCH_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(XBOXRECOMP_DIR "" CACHE PATH "The xboxrecomp toolkit (a clone of github.com/sp00nznet/xboxrecomp)")
if(NOT XBOXRECOMP_DIR OR NOT EXISTS "${XBOXRECOMP_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "XBOXRECOMP_DIR must point at a clone of github.com/sp00nznet/xboxrecomp (v0.18.0 is known to build)")
endif()

set(RECOMP_GAMES "" CACHE STRING "Xbox games to build (recipe folder names, ;-separated); empty: every one with recompiled code")
set(RECOMP_XBOX_OUT_DIR "${RECOMPARCH_ROOT}/out/cores/xbox" CACHE PATH "Folder the games' programs are built into")
# Where generate.py put each game's recompiled C (<this>/<game>/gen/), and where the installed
# games are (<release id>/default.xbe; the program's icon only). A player's hub keeps both in
# the game's own folder (tools/build_xbox_code.py, batch 10).
set(RECOMP_XBOX_GEN_ROOT "${RECOMPARCH_ROOT}/out/xbox" CACHE PATH "Folder holding <game>/gen/ (cores/xbox/generate.py)")
set(RECOMP_GAME_INSTALL_DIR "${RECOMPARCH_ROOT}/game" CACHE PATH "Folder holding the installed games' <release id> folders")
# A player's build (tools/build_xbox_code.py, from the build kit next to RecompArch.exe): only the
# listed game's console family library, no program, self-test or icon
option(RECOMP_CORE_PLAYER_BUILD "Build only the games' console family libraries (a player's build kit)" OFF)
# No game at all (a release's own build: cmake/cores.cmake sets it when RECOMP_BUILD_GAME_CODE is off)
option(RECOMP_CORE_NO_GAMES "Build no game, even one with recompiled code" OFF)

# Vulkan's headers (vulkan/vulkan_core.h) for the graphics-card renderer, gpu/: from the main build
# (cmake/cores.cmake), or in a player's build kit beside this file (tools/stage_build_kit.py)
set(RECOMP_VULKAN_HEADERS "" CACHE PATH "Folder holding vulkan/vulkan_core.h (Khronos' Vulkan-Headers, include/)")
if(NOT RECOMP_VULKAN_HEADERS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vulkan-headers/vulkan/vulkan_core.h")
    set(RECOMP_VULKAN_HEADERS "${CMAKE_CURRENT_SOURCE_DIR}/vulkan-headers")
endif()
if(RECOMP_VULKAN_HEADERS AND NOT EXISTS "${RECOMP_VULKAN_HEADERS}/vulkan/vulkan_core.h")
    message(FATAL_ERROR "RECOMP_VULKAN_HEADERS: no vulkan/vulkan_core.h in ${RECOMP_VULKAN_HEADERS}")
elseif(NOT RECOMP_VULKAN_HEADERS)
    message(STATUS "cores/xbox: no Vulkan headers (RECOMP_VULKAN_HEADERS): games get the software renderer only")
endif()

add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX)
if(NOT WIN32)
    # A game is one shared library here (game.cmake): everything position-independent, and only the
    # library's entry visible from outside (its names, SDL-free as it is, include Win32 ones).
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    set(CMAKE_C_VISIBILITY_PRESET hidden)
    # What clang-cl does on Windows without being asked: the runtime and the recompiled code read
    # the guest's memory through pointers of whatever type an instruction uses.
    add_compile_options(-fno-strict-aliasing -fwrapv)
    # The guest's registers are thread-local variables. In a library that is loaded while a program
    # runs, finding them takes a call; TLS descriptors make it a short one that keeps the registers
    # (with toolkit patch 0015: once per function).
    include(CheckCCompilerFlag)
    check_c_compiler_flag(-mtls-dialect=gnu2 RECOMP_HAS_TLSDESC)
    if(RECOMP_HAS_TLSDESC)
        add_compile_options(-mtls-dialect=gnu2)
    endif()
    # Pictures, sound and pads come from RecompArch: xboxrecomp needs no SDL2 (the hub has an SDL3
    # of its own in the same process), no OpenGL and no OpenSSL (toolkit patch 0012).
    set(XBOXRECOMP_HOSTED ON)
endif()
# XInput's import library: the Windows SDK's xinput.lib is XInput 1.4 (xinput1_4.dll, part of
# Windows 8 and later); MinGW-w64's libxinput.a is XInput 1.3 (xinput1_3.dll, only from the old
# DirectX redistributable, missing on a clean Windows), so the MinGW build (a player's kit,
# cmake/llvm-mingw-toolchain.cmake) names 1.4 itself
if(MINGW)
    set(RECOMP_XINPUT_LIB xinput1_4)
else()
    set(RECOMP_XINPUT_LIB xinput)
endif()
# The generated C is best compiled with clang-cl (Visual Studio's "C++ Clang Compiler for
# Windows"): MSVC's optimizer can run for half an hour or more on a single generated file
# (it did on Sonic Riders' DirectSound code), which clang-cl compiles in seconds.
if(MSVC AND NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
    message(WARNING "cores/xbox: building with MSVC's cl; some generated files can take very long. "
                    "Configure with -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl instead.")
endif()

# the licences the games' programs need next to them; tools/package.ps1 ships the folder.
# Not in a player's build: only the game's library is made, the hub keeps it in
# games/<Name>/game_code/ and its own licenses/ folder already has these (as for cores/x360).
if(NOT RECOMP_CORE_PLAYER_BUILD)
    configure_file("${XBOXRECOMP_DIR}/LICENSE" "${RECOMP_XBOX_OUT_DIR}/licenses/xboxrecomp-LICENSE.txt" COPYONLY)
    if(EXISTS "${XBOXRECOMP_DIR}/LICENSES/LGPL-2.1.txt")
        configure_file("${XBOXRECOMP_DIR}/LICENSES/LGPL-2.1.txt" "${RECOMP_XBOX_OUT_DIR}/licenses/xemu-apu-LGPL-2.1.txt" COPYONLY)
    endif()
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/toolkit/LICENSES/ADPCM-XQ.txt" "${RECOMP_XBOX_OUT_DIR}/licenses/ADPCM-XQ-LICENSE.txt" COPYONLY)
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/LICENSE" "${RECOMP_XBOX_OUT_DIR}/licenses/RecompArch-xbox-LICENSE.txt" COPYONLY)
    # nxdk's MIT text: kernel/xk_group5.c holds nxdk's table of display modes
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/kernel/NXDK-MIT.txt" "${RECOMP_XBOX_OUT_DIR}/licenses/nxdk-MIT-LICENSE.txt" COPYONLY)
endif()
# Indirect-call feedback (xboxrecomp src/kernel/icall_feedback.c) in the toolkit's libraries
# and every game: the program records where the game's indirect calls go (host/main.c writes
# it into the game's folder) and generate.py feeds it back into the next build, so calls into
# code the static sweep missed get recompiled functions. Costs an 8 MB table and a compare
# per indirect call.
add_compile_definitions(RECOMP_ICALL_FEEDBACK)
# RecompArch's fixes to the toolkit, kept as patches in cores/xbox/patches/ (each says what it
# fixes and why) until upstream has them. Each is applied to the clone once with git: one that
# is already in (it reverses cleanly) is left alone, and one that applies neither way stops
# the configure, so a build never mixes a patched and an unpatched toolkit by surprise.
file(GLOB RECOMP_XBOX_PATCHES "${CMAKE_CURRENT_SOURCE_DIR}/patches/*.patch")
list(SORT RECOMP_XBOX_PATCHES)
# A toolkit fetched by tools/fetch_cores.py has every patch in already (its .recomparch-source
# names them, and its folder name is a hash of them): nothing to apply, and no git needed (a
# player's build kit has none; batch 10)
if(EXISTS "${XBOXRECOMP_DIR}/.recomparch-source")
    set(RECOMP_XBOX_PATCHES "")
    message(STATUS "cores/xbox: the toolkit was fetched with its patches (${XBOXRECOMP_DIR}/.recomparch-source)")
else()
    find_package(Git QUIET)
endif()
foreach(p IN LISTS RECOMP_XBOX_PATCHES)
    get_filename_component(pname "${p}" NAME)
    if(NOT GIT_FOUND)
        message(FATAL_ERROR "cores/xbox: git is needed to apply ${pname} to the toolkit")
    endif()
    execute_process(COMMAND "${GIT_EXECUTABLE}" apply --reverse --check "${p}"
                    WORKING_DIRECTORY "${XBOXRECOMP_DIR}" RESULT_VARIABLE already OUTPUT_QUIET ERROR_QUIET)
    if(NOT already EQUAL 0)
        execute_process(COMMAND "${GIT_EXECUTABLE}" apply "${p}"
                        WORKING_DIRECTORY "${XBOXRECOMP_DIR}" RESULT_VARIABLE applied ERROR_VARIABLE why)
        if(NOT applied EQUAL 0)
            message(FATAL_ERROR "cores/xbox: ${pname} doesn't apply to ${XBOXRECOMP_DIR}: ${why}")
        endif()
        message(STATUS "cores/xbox: applied ${pname} to the toolkit")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${p}")
endforeach()
# (The toolkit takes any xbox_d3d8 target its host has instead of adding its own D3D8 layer. A game
# here brings the console's graphics library with it, as recompiled code, so an empty one does:
# src/d3d isn't built, and tools/fetch_cores.py doesn't fetch it.)
add_library(xbox_d3d8 INTERFACE)
add_subdirectory("${XBOXRECOMP_DIR}" xboxrecomp)

# RecompArch's own kernel functions and the seam that chooses, for each import of a game, between
# them and the toolkit's (kernel/xk_seam.h; toolkit patch 0050 asks it)
add_library(recomparch_xbox_kernel STATIC kernel/xk_seam.c kernel/xk_numbers.c kernel/xk_console.c kernel/xk_host.c
            kernel/xk_group1.c kernel/xk_group2.c kernel/xk_group3.c kernel/xk_group4.c
            kernel/xk_group5.c kernel/xk_group6.c)
target_include_directories(recomparch_xbox_kernel PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/kernel")
target_link_libraries(recomparch_xbox_kernel PUBLIC xboxrecomp)

if(NOT RECOMP_CORE_PLAYER_BUILD)
    # No game needed: the toolkit's libraries build and link with this project (a player's build
    # makes only its game's library: none of these checks)
    add_executable(recomparch_xbox_check selftest/main.c selftest/kernel_twin.c selftest/mmio.c)
    # (every runtime library, as a game links them, through xboxrecomp's umbrella target, so CI shows
    # they build and link here with the pinned compiler; on Linux with SDL2, OpenGL and OpenSSL: batch 11)
    target_link_libraries(recomparch_xbox_check PRIVATE recomparch_xbox_kernel xboxrecomp)
    if(WIN32)
        target_link_libraries(recomparch_xbox_check PRIVATE d3d11 dxgi dxguid d3dcompiler ${RECOMP_XINPUT_LIB} winmm)
    endif()
    target_include_directories(recomparch_xbox_check PRIVATE "${XBOXRECOMP_DIR}/src/input" "${XBOXRECOMP_DIR}/src")
    # The fixes of patches 0023 and 0024, on the two files they change alone
    add_executable(recomparch_xbox_fixes_check selftest/console_fixes.c
        "${XBOXRECOMP_DIR}/src/kernel/nv2a_pb_scan.c" "${XBOXRECOMP_DIR}/src/apu/apu_dsp.c")
    target_include_directories(recomparch_xbox_fixes_check PRIVATE "${XBOXRECOMP_DIR}/src" "${XBOXRECOMP_DIR}/src/apu" "${XBOXRECOMP_DIR}/src/kernel")
    if(NOT WIN32)
        target_link_libraries(recomparch_xbox_fixes_check PRIVATE m)
    endif()
    # The graphics chip's "done" (toolkit patch 0032) with a command list of our own, through the
    # runtime's memory, registers and pushbuffer thread as a game has them
    add_executable(recomparch_xbox_signal_check selftest/gpu_signal.c)
    target_link_libraries(recomparch_xbox_signal_check PRIVATE xboxrecomp)
    if(WIN32)
        target_link_libraries(recomparch_xbox_signal_check PRIVATE d3d11 dxgi dxguid d3dcompiler ${RECOMP_XINPUT_LIB} winmm)
    endif()
    target_include_directories(recomparch_xbox_signal_check PRIVATE "${XBOXRECOMP_DIR}/src")
    # The order of a title's threads on a busy PC, kept by the runtime itself (selftest/order.c)
    add_executable(recomparch_xbox_order_check selftest/order.c)
    target_link_libraries(recomparch_xbox_order_check PRIVATE xboxrecomp)
    if(UNIX AND NOT APPLE)
        # (it holds a thread right after the runtime has signalled, and before and after it sleeps)
        target_compile_definitions(recomparch_xbox_order_check PRIVATE ORDER_HOLDS_HOST_CALLS)
        target_link_options(recomparch_xbox_order_check PRIVATE -Wl,--wrap=SetEvent -Wl,--wrap=Win32CompatWaitBegin -Wl,--wrap=Win32CompatWaitEnd)
    endif()
    if(NOT WIN32)
        # The waits of the toolkit's POSIX layer, which that order stands on (selftest/waits.c)
        add_executable(recomparch_xbox_wait_check selftest/waits.c)
        target_link_libraries(recomparch_xbox_wait_check PRIVATE xboxrecomp)
        target_include_directories(recomparch_xbox_wait_check PRIVATE "${XBOXRECOMP_DIR}/src")
        if(NOT APPLE)
            # (it sets the clock that the waits look at)
            target_compile_definitions(recomparch_xbox_wait_check PRIVATE WAITS_HAVE_A_CLOCK)
            target_link_options(recomparch_xbox_wait_check PRIVATE -Wl,--wrap=clock_gettime)
        endif()
    endif()
    if(WIN32)
        target_link_libraries(recomparch_xbox_order_check PRIVATE d3d11 dxgi dxguid d3dcompiler ${RECOMP_XINPUT_LIB} winmm)
    endif()
    target_include_directories(recomparch_xbox_order_check PRIVATE "${XBOXRECOMP_DIR}/src/input" "${XBOXRECOMP_DIR}/src")
    # Group 6 (the console's memory, kernel/xk_group6.c) and its own test program, which brings stand-ins
    # for what the program provides (xk_ram, xk_pages_show/hide/rights, the two locks, xk_mem, xk_note).
    # Run: recomparch_xbox_group6_test [all|rules|round2|round3|round4|random|threads] [calls] [seed].
    # (In recomparch_xbox_kernel too, but it can't be chosen yet: the program's side needs one store of RAM
    # shown page by page, which the toolkit's layout doesn't have; kernel/xk_host.c, kernel/xk_seam.c.)
    add_executable(recomparch_xbox_group6_test kernel/xk_group6.c kernel/xk_group6_test.c)
    target_compile_definitions(recomparch_xbox_group6_test PRIVATE XK_GROUP6_CHECK)
    if(MSVC)
        # (Microsoft's C library calls some standard functions the test program uses unsafe; the library file
        # itself needs nothing, and with llvm-mingw's C library the test needs nothing either)
        target_compile_definitions(recomparch_xbox_group6_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    if(NOT WIN32)
        find_package(Threads REQUIRED)
        target_link_libraries(recomparch_xbox_group6_test PRIVATE Threads::Threads)
    endif()
    # Textures outside the console's memory through the software rasteriser alone (patch 0031)
    set(_k "${XBOXRECOMP_DIR}/src/kernel")
    add_executable(recomparch_xbox_texture_check selftest/faulty_textures.c
        ${_k}/nv2a_pb_exec.c ${_k}/nv2a_vsh_interp.c ${_k}/nv2a_combiner.c ${_k}/nv2a_flip_hold.c)
    target_include_directories(recomparch_xbox_texture_check PRIVATE "${_k}" "${XBOXRECOMP_DIR}/src")
    if(NOT WIN32)
        find_package(Threads REQUIRED)
        target_link_libraries(recomparch_xbox_texture_check PRIVATE m Threads::Threads)
    endif()
    # The software renderer's fast way of filling triangles against its plain one, bit for bit (patch 0060;
    # the program includes nv2a_pb_exec.c itself)
    add_executable(recomparch_xbox_fill_check selftest/fill_check.c
        ${_k}/nv2a_vsh_interp.c ${_k}/nv2a_combiner.c ${_k}/nv2a_flip_hold.c)
    target_include_directories(recomparch_xbox_fill_check PRIVATE "${_k}" "${XBOXRECOMP_DIR}/src")
    if(NOT WIN32)
        target_link_libraries(recomparch_xbox_fill_check PRIVATE m Threads::Threads)
    endif()
endif()
# The console family library's own code and the boot compiled without any game too (CI has no
# game): a change that breaks them is caught there, not only on a PC with a game set up. (Not
# linked: the boot needs a game's recompiled code.) Not in a player's build.
if(NOT RECOMP_CORE_PLAYER_BUILD)
    if(WIN32)
        add_library(recomparch_xbox_family_compile OBJECT host/family.c host/boot.c)
    else()
        add_library(recomparch_xbox_family_compile OBJECT host/family_posix.c host/boot.c)
    endif()
    target_compile_definitions(recomparch_xbox_family_compile PRIVATE RX_TITLE="compile check" RX_RELEASE="none")
    target_include_directories(recomparch_xbox_family_compile PRIVATE "${RECOMPARCH_ROOT}/runtime/family"
                               "${CMAKE_CURRENT_SOURCE_DIR}/host" "${XBOXRECOMP_DIR}/include")
    target_link_libraries(recomparch_xbox_family_compile PRIVATE recomparch_xbox_kernel xboxrecomp)
endif()

# The graphics-card renderer compiled without a game, on every system, and the program that plays a
# captured frame through it (gpu/replay; make_test_capture.py makes a frame with no game data in it).
if(RECOMP_VULKAN_HEADERS AND NOT RECOMP_CORE_PLAYER_BUILD)
    set(_k "${XBOXRECOMP_DIR}/src/kernel")
    add_executable(recomparch_xbox_replay gpu/replay/nv2a_replay.c gpu/nv2a_vk.c
        ${_k}/nv2a_pb_exec.c ${_k}/nv2a_vsh_interp.c ${_k}/nv2a_combiner.c ${_k}/nv2a_flip_hold.c)
    target_compile_definitions(recomparch_xbox_replay PRIVATE NV2A_REPLAY_GPU)
    target_include_directories(recomparch_xbox_replay PRIVATE "${RECOMP_VULKAN_HEADERS}" "${_k}" "${XBOXRECOMP_DIR}/src")
    if(NOT WIN32)
        find_package(Threads REQUIRED)
        target_link_libraries(recomparch_xbox_replay PRIVATE m Threads::Threads ${CMAKE_DL_LIBS})
    endif()
endif()

include(game.cmake)
# the programs' icons from their games (RecompArch's cmake/game_icon.cmake); the resource
# compiler for them on Windows (not allowed inside the function). A player's build makes no
# program, so it needs neither.
if(NOT RECOMP_CORE_PLAYER_BUILD)
    include("${RECOMPARCH_ROOT}/cmake/game_icon.cmake")
    if(WIN32)
        enable_language(RC)
    endif()
endif()

# the recipes of this core
file(GLOB recipes CONFIGURE_DEPENDS "${RECOMPARCH_ROOT}/recipes/*/*/recipe.json")
foreach(json ${recipes})
    file(READ "${json}" j)
    string(JSON core ERROR_VARIABLE no_core GET "${j}" core)
    if(no_core OR NOT core STREQUAL "core_xbox")
        continue()
    endif()
    get_filename_component(dir "${json}" DIRECTORY)
    get_filename_component(game "${dir}" NAME)
    if(RECOMP_CORE_NO_GAMES OR (RECOMP_GAMES AND NOT game IN_LIST RECOMP_GAMES))
        continue()
    endif()
    recomparch_xbox_game("${dir}")
endforeach()
