# SPDX-License-Identifier: GPL-3.0-or-later
# ---------------------------------------------------------------- SameBoy
# https://github.com/LIJI32/SameBoy (Expat licence, Copyright (c) Lior Halphon): the Game Boy and
# Game Boy Color hardware the recompiled games run on (runtime/gameboy/gb_exec.c), and the
# reference for both, as Dolphin is for GameCube/Wii.
#
# Only the source files named in sameboy-files.txt are downloaded, together (fetch_together.cmake), each
# checked against its SHA-256. Not the whole archive, on purpose: SameBoy's start-up programs (BootROMs/),
# Super Game Boy tables (Core/sgb.c) and border pictures (Core/graphics/) hold data that may go back
# to the consoles' own files, so they aren't used, downloaded or shipped. runtime/gameboy/sameboy_stub
# has what the core needs in their place, written for RecompArch.
#
# Gives the interface target recomp_sameboy (include folders, defines) and the static library
# recomp_sameboy_core. sm83_cpu.c isn't in the library: gb_exec.c includes it.
include(${CMAKE_CURRENT_LIST_DIR}/retro.cmake)
set(SAMEBOY_COMMIT ea667ad79aa28409f034b1fd6da7304e1844750d)
if(NOT FETCHCONTENT_BASE_DIR)
    set(FETCHCONTENT_BASE_DIR ${CMAKE_BINARY_DIR}/_deps)
endif()
set(SAMEBOY_DIR ${FETCHCONTENT_BASE_DIR}/sameboy-${SAMEBOY_COMMIT})
set(SAMEBOY_SOURCES "")
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/sameboy-files.txt SAMEBOY_FILES REGEX "^[0-9a-f]")
# (those that aren't there yet in one go; the loop checks each, and fetches by itself what is missing)
include(${CMAKE_CURRENT_LIST_DIR}/fetch_together.cmake)
set(sameboy_missing "")
foreach(line ${SAMEBOY_FILES})
    string(REGEX REPLACE "^[0-9a-f]+  " "" name "${line}")
    if(NOT EXISTS ${SAMEBOY_DIR}/${name})
        list(APPEND sameboy_missing ${name})
    endif()
endforeach()
recomp_fetch_together(https://github.com/LIJI32/SameBoy.git ${SAMEBOY_COMMIT} ${SAMEBOY_DIR} ${sameboy_missing})
foreach(line ${SAMEBOY_FILES})
    string(REGEX MATCH "^([0-9a-f]+)  (.+)$" _ "${line}")
    set(hash ${CMAKE_MATCH_1})
    set(name ${CMAKE_MATCH_2})
    set(have "")
    if(EXISTS ${SAMEBOY_DIR}/${name})
        file(SHA256 ${SAMEBOY_DIR}/${name} have)
    endif()
    if(NOT have STREQUAL hash)
        foreach(try RANGE 1 3)
            file(DOWNLOAD https://raw.githubusercontent.com/LIJI32/SameBoy/${SAMEBOY_COMMIT}/${name}
                 ${SAMEBOY_DIR}/${name} INACTIVITY_TIMEOUT 20 STATUS status TLS_VERIFY ON)
            list(GET status 0 failed)
            if(NOT failed)
                break()
            endif()
        endforeach()
        file(SHA256 ${SAMEBOY_DIR}/${name} have)
        if(NOT have STREQUAL hash)
            file(REMOVE ${SAMEBOY_DIR}/${name})
            message(FATAL_ERROR "SameBoy's ${name} couldn't be fetched, or isn't the expected one (${status})")
        endif()
    endif()
    # (Windows/stdio.c: vasprintf and the like, which Windows' C library lacks)
    if(name MATCHES "\\.c$" AND NOT name MATCHES "sm83_cpu\\.c$" AND (WIN32 OR NOT name MATCHES "^Windows/"))
        list(APPEND SAMEBOY_SOURCES ${SAMEBOY_DIR}/${name})
    endif()
endforeach()
set(RECOMP_SAMEBOY_LICENSE ${SAMEBOY_DIR}/LICENSE)

set(GAMEBOY_DIR ${CMAKE_CURRENT_LIST_DIR}/../runtime/gameboy)
add_library(recomp_sameboy INTERFACE)
# SYSTEM: its headers' warnings aren't ours to fix. Without the parts RecompArch has itself (debugger,
# rewind, cheat search) and without SameBoy's own waiting for real time (the host paces the game)
target_include_directories(recomp_sameboy SYSTEM INTERFACE ${SAMEBOY_DIR}/Core)
target_include_directories(recomp_sameboy INTERFACE ${GAMEBOY_DIR} ${GAMEBOY_DIR}/sameboy_stub)
target_compile_definitions(recomp_sameboy INTERFACE GB_INTERNAL GB_DISABLE_DEBUGGER GB_DISABLE_REWIND
    GB_DISABLE_CHEAT_SEARCH GB_DISABLE_TIMEKEEPING GB_VERSION="1.0.5" GB_COPYRIGHT_YEAR="2026" _GNU_SOURCE
    _USE_MATH_DEFINES)
if(WIN32)
    # (SameBoy's own small stand-ins for the POSIX headers Windows lacks)
    target_include_directories(recomp_sameboy SYSTEM INTERFACE ${SAMEBOY_DIR}/Windows)
    target_compile_definitions(recomp_sameboy INTERFACE random=rand _CRT_SECURE_NO_WARNINGS)
endif()
add_library(recomp_sameboy_core STATIC EXCLUDE_FROM_ALL ${SAMEBOY_SOURCES} ${GAMEBOY_DIR}/sameboy_stub/no_sgb.c)
target_link_libraries(recomp_sameboy_core PUBLIC recomp_sameboy)
target_compile_options(recomp_sameboy_core PRIVATE -w)
# (its C is GNU C11, whatever the driver)
if(MSVC)
    target_compile_options(recomp_sameboy INTERFACE $<$<COMPILE_LANGUAGE:C>:/clang:-std=gnu11>)
else()
    target_compile_options(recomp_sameboy INTERFACE $<$<COMPILE_LANGUAGE:C>:-std=gnu11>)
    target_link_libraries(recomp_sameboy INTERFACE m)
endif()

# The Game Boy family (runtime/gameboy) with the kit it shares (runtime/retro), for the program and
# its tests. A library of its own, so SameBoy's names and defines stay out of the rest
add_library(recomp_gameboy STATIC EXCLUDE_FROM_ALL ${GAMEBOY_DIR}/gb_exec.c ${GAMEBOY_DIR}/gb_console.c
    ${GAMEBOY_DIR}/gb_start.c ${GAMEBOY_DIR}/gb_family.cpp)
target_link_libraries(recomp_gameboy PRIVATE recomp_sameboy_core PUBLIC recomp_retro)
recomp_retro_options(recomp_gameboy)
