# SPDX-License-Identifier: MIT (cores/x360/LICENSE)
# RecompArch: the Xbox 360 core (recipes whose "core" is core_x360).
#
# Built on the ReXGlue SDK 0.15 (github.com/rexglue/rexglue-sdk, BSD-3-Clause, derived from
# Xenia): its codegen turns a title's default.xex into C++, and its runtime supplies the 360
# kernel, XAM, the Xenos GPU (D3D12 / Vulkan), XMA audio and input. It stays a CMake project of
# its own (ReXGlue's packages use clang's GNU-style driver, C++23 and the DLL C runtime, while
# the program uses clang-cl and the static one), but the main build builds it, and the SDK from
# its pinned source with RecompArch's patches (patches/rexglue), with the pinned LLVM:
#
#   python tools/fetch_cores.py rexglue            (the pinned ReXGlue source, patched)
#   cmake --preset windows-clang -DRECOMP_BUILD_CORES=ON && cmake --build --preset windows-clang --target cores
#
# (cmake/cores.cmake). By hand, against an installed SDK:
#   cmake -S cores/x360 -B <build> -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang
#         -DCMAKE_CXX_COMPILER=clang++ -DREXSDK_PREFIX=<installed SDK> [-DRECOMP_GAMES=<game>]
#
# The SDK: an installed one (find_package; REXSDK_PREFIX points at its folder, e.g. what the
# main build installs, or an unpacked release zip's win-amd64 folder), or its source with
# REXSDK_DIR.
#
# Every recipe recipes/<console>/<game>/recipe.json with "core": "core_x360" whose game is
# installed (game/<release id>/default.xex) gets a program: cores/x360/game.cmake writes a
# ReXGlue project for it into the build folder (manifest, CMakeLists, host sources) and
# adds it. A game that isn't installed is skipped with a message. recomparch_x360_check
# is always built: it shows that the compiler and the SDK work, without any game.
cmake_minimum_required(VERSION 3.25)
project(RecompArchX360 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(RECOMPARCH_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(RECOMP_GAMES "" CACHE STRING "Xbox 360 games to build (recipe folder names, ;-separated); empty: every installed one")
set(REXSDK_PREFIX "" CACHE PATH "Folder of an installed ReXGlue SDK (holds lib/cmake/rexglue)")
set(REXSDK_DIR "" CACHE PATH "ReXGlue SDK source folder, to build it with this project instead")
# The games' programs go where RecompArch's launcher starts them from: cores/x360/ next to
# its exe, which the main build puts in out/ (runtime/external.cpp)
set(RECOMP_X360_OUT_DIR "${RECOMPARCH_ROOT}/out/cores/x360" CACHE PATH "Folder the games' programs are built into")
# Where the installed games are: <this>/<release id>/default.xex (the repo's game/ folder; a
# player's hub has each game in games\<Name>\game\<release id>\, tools/build_xbox_code.py)
set(RECOMP_GAME_INSTALL_DIR "${RECOMPARCH_ROOT}/game" CACHE PATH "Folder holding the installed games' <release id> folders")
# A player's build (tools/build_xbox_code.py, from the build kit next to RecompArch.exe; batch 10):
# only the listed game's console family library, no program, self-test or icon. The SDK is the
# one the release ships (REXSDK_PREFIX).
option(RECOMP_CORE_PLAYER_BUILD "Build only the games' console family libraries (a player's build kit)" OFF)
# Linux, a player's build: where the game's library will sit (games/<Name>/game_code/) is not next
# to ReXGlue's .so files, so its run path also names the kit's SDK, relative to the library
# ($ORIGIN/../../../cores/x360/sdk/lib; tools/build_xbox_code.py passes it). A developer's build
# has them one folder up, which the run path has always had.
set(RECOMP_X360_FAMILY_RPATH "" CACHE STRING "Linux: more run path entries of the games' console family libraries")
# No game at all (a release's own build: the program holds no game code; cmake/cores.cmake sets
# it when RECOMP_BUILD_GAME_CODE is off), only the SDK and the self-test
option(RECOMP_CORE_NO_GAMES "Build no game, even an installed one" OFF)

if(REXSDK_DIR)
    add_subdirectory("${REXSDK_DIR}" rexglue-sdk)
else()
    if(REXSDK_PREFIX)
        list(PREPEND CMAKE_PREFIX_PATH "${REXSDK_PREFIX}")
    endif()
    # (a cross build's toolchain, e.g. the NDK's, looks for packages only inside its sysroot; the
    # SDK built for the target, and the packages it finds itself, are outside it)
    if(CMAKE_CROSSCOMPILING)
        set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)
    endif()
    find_package(rexglue 0.15 REQUIRED CONFIG)
endif()

# Cross builds (Android, batch 12): the SDK's own codegen tool is built for the target and
# can't run on the build machine, so the games' codegen runs a build of it for this machine
# instead (RECOMP_REXGLUE_HOST_TOOL: rexglue from a Linux/Windows build of the same patched SDK;
# the recompiled C++ it writes is the same on every host).
set(RECOMP_REXGLUE_HOST_TOOL "" CACHE FILEPATH "The ReXGlue codegen tool (rexglue) built for this machine, for cross builds")
if(RECOMP_REXGLUE_HOST_TOOL)
    if(NOT EXISTS "${RECOMP_REXGLUE_HOST_TOOL}")
        message(FATAL_ERROR "RECOMP_REXGLUE_HOST_TOOL: ${RECOMP_REXGLUE_HOST_TOOL} doesn't exist")
    endif()
    set_target_properties(rex::rexglue PROPERTIES IMPORTED_LOCATION "${RECOMP_REXGLUE_HOST_TOOL}"
        IMPORTED_LOCATION_RELEASE "${RECOMP_REXGLUE_HOST_TOOL}" IMPORTED_LOCATION_RELWITHDEBINFO "${RECOMP_REXGLUE_HOST_TOOL}")
elseif(CMAKE_CROSSCOMPILING)
    message(STATUS "Cross build without RECOMP_REXGLUE_HOST_TOOL: games' codegen can't run here (the self-test and the family code still build)")
endif()

# the licences the games' programs need next to them (the SDK's third-party ones, ReXGlue's
# notice, and this core's MIT licence); tools/package.ps1 ships the folder with each game.
# Not in a player's build: it makes only the game's library, which the hub keeps in
# games/<Name>/game_code/ (tools/build_xbox_code.py moves it there), and the hub's own folder
# already carries these licences (licenses/rexglue/, RecompArch-cores-x360-LICENSE.txt), so a
# copy per built game would be one more thing kept that a GameCube/Wii build doesn't keep.
if(NOT RECOMP_CORE_PLAYER_BUILD)
    if(REXSDK_PREFIX AND EXISTS "${REXSDK_PREFIX}/licenses")
        file(COPY "${REXSDK_PREFIX}/licenses/" DESTINATION "${RECOMP_X360_OUT_DIR}/licenses")
        if(EXISTS "${REXSDK_PREFIX}/bin/rexglue-NOTICE.txt")
            file(COPY "${REXSDK_PREFIX}/bin/rexglue-NOTICE.txt" DESTINATION "${RECOMP_X360_OUT_DIR}/licenses")
        endif()
    endif()
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/LICENSE" "${RECOMP_X360_OUT_DIR}/licenses/RecompArch-x360-LICENSE.txt" COPYONLY)
endif()

if(NOT RECOMP_CORE_PLAYER_BUILD)
    # No game needed: the compiler and the SDK work
    add_executable(recomparch_x360_check selftest/main.cpp)
    target_link_libraries(recomparch_x360_check PRIVATE rex::sdk)
    target_include_directories(recomparch_x360_check PRIVATE host)
    rexglue_configure_target(recomparch_x360_check)
    # Plays our own test program (tools/x360_test) from its console family library, as the hub does, without a
    # window or a graphics card (selftest/family_play.cpp). It needs nothing of ReXGlue's: only family.h
    add_executable(recomparch_x360_play selftest/family_play.cpp)
    target_compile_features(recomparch_x360_play PRIVATE cxx_std_20)
    target_include_directories(recomparch_x360_play PRIVATE "${RECOMPARCH_ROOT}/runtime/family")
    find_package(Threads REQUIRED)
    target_link_libraries(recomparch_x360_play PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    # No game needed either: the console family's shared code (host/x360_family.cpp, batch 7)
    # compiles against this SDK and family.h, also where no game is installed (CI). Each game's
    # library (templates/family.cpp.in) links the same file with its recompiled code.
    add_library(recomparch_x360_family_compile OBJECT host/x360_family.cpp)
    target_link_libraries(recomparch_x360_family_compile PRIVATE rex::sdk)
    target_include_directories(recomparch_x360_family_compile PRIVATE host "${RECOMPARCH_ROOT}/runtime/family")
    rexglue_apply_target_settings(recomparch_x360_family_compile)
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

file(GLOB recipes CONFIGURE_DEPENDS "${RECOMPARCH_ROOT}/recipes/*/*/recipe.json")
set(found_games "")
foreach(json ${recipes})
    get_filename_component(dir "${json}" DIRECTORY)
    get_filename_component(game "${dir}" NAME)
    file(READ "${json}" j)
    string(JSON core ERROR_VARIABLE no_core GET "${j}" core)
    if(no_core OR NOT core STREQUAL "core_x360")
        continue()
    endif()
    list(APPEND found_games ${game})
    if(RECOMP_CORE_NO_GAMES OR (RECOMP_GAMES AND NOT game IN_LIST RECOMP_GAMES))
        continue()
    endif()
    if(CMAKE_CROSSCOMPILING AND NOT RECOMP_REXGLUE_HOST_TOOL)
        message(STATUS "Xbox 360 game ${game}: skipped (a cross build needs RECOMP_REXGLUE_HOST_TOOL for its codegen)")
        continue()
    endif()
    recomparch_x360_game("${dir}")
endforeach()
foreach(g ${RECOMP_GAMES})
    if(NOT g IN_LIST found_games)
        message(FATAL_ERROR "RECOMP_GAMES: ${g} is not an Xbox 360 recipe (core_x360 recipes: ${found_games})")
    endif()
endforeach()
