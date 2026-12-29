# SPDX-License-Identifier: GPL-3.0-or-later
# The consoles whose family is a library beside the program (runtime/install/library_consoles.h). One line each:
#
#   recomp_library_console(<console> <its file in cmake/> <the library's target> <the header with its row>)
#
# The file is included here (Windows and Linux only). If there is no such file yet (the console's family isn't merged, only its row)
# or it makes no target (its source isn't there, or it is switched off),
# the program is built without that console and never shows it. Else the program's build builds the library too, the
# console's row goes into the program, and out/library_consoles.txt names the library for the packages (tools/package.ps1,
# tools/package_linux_hub.sh). What the library needs besides goes to ${RECOMP_OUT_DIR}/console_files/<console>/.
set(_library_console_includes "")
set(_library_console_names "")
set(_library_console_files "")
# (in every such library: which version of the program it was built with, runtime/family/library_build.cpp. Compiled once and
# by itself, so that it doesn't matter where and with which options a console builds its own files)
if(WIN32 OR LINUX)
    add_library(recomp_library_build OBJECT runtime/family/library_build.cpp ${RECOMP_VERSION_CPP})
    target_include_directories(recomp_library_build PRIVATE runtime)
    set_target_properties(recomp_library_build PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden)
    add_dependencies(recomp_library_build recomp_version)
endif()
# (GitHub's tests build the consoles on machines of their own, .github/ci/parts.py: there the program needn't wait for the libraries,
# which it only loads while running. Never for a package: it would have consoles without their library)
option(RECOMP_LIBRARIES_APART "Building the program doesn't build the consoles' libraries too (for GitHub's tests)" OFF)
function(recomp_library_console console file target row)
    if(NOT (WIN32 OR LINUX))
        return()
    endif()
    if(NOT EXISTS ${CMAKE_SOURCE_DIR}/cmake/${file})
        message(STATUS "${console}: cmake/${file} isn't there, so the program is built without this console")
        return()
    endif()
    include(cmake/${file})
    if(NOT TARGET ${target})
        message(STATUS "${console}: ${target} isn't built, so the program is built without this console")
        return()
    endif()
    target_sources(${target} PRIVATE $<TARGET_OBJECTS:recomp_library_build>)
    # the hub plays it; a program for one game has no games of other consoles
    if(NOT GAME_COUNT GREATER 1)
        return()
    endif()
    if(RECOMP_LIBRARIES_APART)
        add_custom_target(${target}_apart ALL DEPENDS ${target})   # (it still belongs to a build of everything)
    else()
        add_dependencies(RecompArch ${target})
    endif()
    set(_library_console_includes "${_library_console_includes}#include \"${CMAKE_SOURCE_DIR}/${row}\"\n" PARENT_SCOPE)
    set(_library_console_names "${_library_console_names}&kLibraryConsole_${console}, " PARENT_SCOPE)
    set(_library_console_files "${_library_console_files}${console} $<TARGET_FILE_NAME:${target}>\n" PARENT_SCOPE)
endfunction()

# ---- the consoles
recomp_library_console(saturn saturn.cmake recomparch_saturn runtime/saturn/saturn_console.h)
recomp_library_console(dc dreamcast.cmake recomparch_dreamcast runtime/dreamcast/dc_console.h)
recomp_library_console(ps2 ps2.cmake recomparch_ps2 runtime/ps2/ps2_console.h)
recomp_library_console(ws ws.cmake recomparch_ws runtime/retro_mesen/ws_console.h)
recomp_library_console(pce pce.cmake recomparch_pce runtime/retro_mesen/pce_console.h)
recomp_library_console(sms sms.cmake recomparch_sms runtime/retro_mesen/sms_console.h)
recomp_library_console(gg sms.cmake recomparch_gg runtime/retro_mesen/sms_console.h)
recomp_library_console(sg sms.cmake recomparch_sg runtime/retro_mesen/sms_console.h)
recomp_library_console(ps3 ps3.cmake recomparch_ps3 runtime/ps3/ps3_console.h)
recomp_library_console(vita vita.cmake recomparch_vita runtime/vita/vita_console.h)
recomp_library_console(wiiu cafe.cmake recomparch_wiiu runtime/cafe/wiiu_console.h)
recomp_library_console(n3ds n3ds.cmake recomparch_n3ds runtime/n3ds/n3ds_console.h)
recomp_library_console(psp psp.cmake recomparch_psp runtime/psp/psp_console.h)
recomp_library_console(n64 n64.cmake recomparch_n64 runtime/n64/n64_row.h)

# (a made-up one, for tests: tools/library_console_test. Never in a package)
option(RECOMP_MADEUP_CONSOLE "Also build a made-up console, to test consoles whose family is a library" OFF)
if(RECOMP_MADEUP_CONSOLE)
    file(COPY ${CMAKE_SOURCE_DIR}/tools/library_console_test/core_madeup.py DESTINATION ${CMAKE_SOURCE_DIR}/tools/library_cores)
    recomp_library_console(madeup ../tools/library_console_test/madeup.cmake recomparch_madeup tools/library_console_test/madeup_console.h)
else()
    file(REMOVE ${CMAKE_SOURCE_DIR}/tools/library_cores/core_madeup.py)
endif()

# ----
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/library_consoles/library_consoles_made.inc
     CONTENT "// Generated by cmake/library_consoles.cmake\n${_library_console_includes}#define RECOMP_LIBRARY_CONSOLES ${_library_console_names}\n" @ONLY)
file(GENERATE OUTPUT ${RECOMP_OUT_DIR}/library_consoles.txt CONTENT "${_library_console_files}")
