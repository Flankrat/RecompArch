# SPDX-License-Identifier: MIT (cores/x360/LICENSE)
# recomparch_x360_game(<recipe folder>): one Xbox 360 game's program.
#
# The recipe (recipes/x360/<game>/):
#   recipe.json       title, app_name (the program's name: letters, digits, _), app_title and
#                     the releases: { "id": install folder (the title ID), "name": "USA", ... }
#   manifest.toml     optional: what the game's codegen needs beyond the defaults (function
#                     boundaries, jump tables, ...; ReXGlue's manifest sections [entrypoint.*])
#   hooks/*.cpp       optional: the game's own code (replaced functions, control changes)
#
# Built twice from one set of objects (ReXGlue compiles the recompiled code once, as an OBJECT
# library both link):
#   <app_name>/recomparch_x360.dll          its console family library (Windows): RecompArch's hub
#                                           child loads it and plays the game in its own process
#                                           (host/x360_family.cpp, runtime/family/family.h; batch 7)
#   <app_name>.exe                          the game's own program: the core's standalone entry,
#                                           a developer's tool since batch 8 retired the pad bridge
#                                           (runtime/external.h RECOMP_DEV_OWN_PROGRAM)
# The first release that is installed (game/<id>/default.xex) is built. ReXGlue's project
# for it is written to <build>/games/<game>/ and added; codegen runs as part of the build
# and writes the recompiled code there (generated/default/), never into the repo.
function(recomparch_x360_game dir)
    get_filename_component(game "${dir}" NAME)
    file(READ "${dir}/recipe.json" j)
    string(JSON app_name GET "${j}" app_name)
    string(JSON app_title GET "${j}" app_title)
    if(NOT app_name MATCHES "^[A-Za-z][A-Za-z0-9_]*$")
        message(FATAL_ERROR "${game}: app_name '${app_name}' must start with a letter and hold only letters, digits and _")
    endif()

    # the first installed release
    string(JSON nrel LENGTH "${j}" releases)
    set(xex "")
    if(nrel GREATER 0)
        math(EXPR last "${nrel} - 1")
        foreach(i RANGE ${last})
            string(JSON rid GET "${j}" releases ${i} id)
            if(EXISTS "${RECOMP_GAME_INSTALL_DIR}/${rid}/default.xex")
                set(xex "${RECOMP_GAME_INSTALL_DIR}/${rid}/default.xex")
                string(JSON rname GET "${j}" releases ${i} name)
                break()
            endif()
        endforeach()
    endif()
    if(NOT xex)
        message(STATUS "Xbox 360 game ${game}: no release installed (${RECOMP_GAME_INSTALL_DIR}/<id>/default.xex), skipped")
        return()
    endif()
    message(STATUS "Xbox 360 game ${game}: ${rname} release, ${xex}")

    # ReXGlue's project: <app_name>_manifest.toml next to its CMakeLists.txt
    set(proj "${CMAKE_BINARY_DIR}/games/${game}")
    set(RX_NAME "${app_name}")
    set(RX_TITLE "${app_title}")
    # the program's names before (the recipe's "old_app_names", e.g. FreeRidersRecomp before
    # RecompArch_FreeRiders, Dec 2026) as C strings, each followed by a comma: main.cpp.in
    # takes over the per-user folder ReXGlue kept under an old name
    set(RX_OLD_NAMES "")
    string(JSON nold ERROR_VARIABLE old_err LENGTH "${j}" old_app_names)
    if(NOT old_err AND nold GREATER 0)
        math(EXPR lastold "${nold} - 1")
        foreach(k RANGE ${lastold})
            string(JSON oldname GET "${j}" old_app_names ${k})
            string(APPEND RX_OLD_NAMES "\"${oldname}\", ")
        endforeach()
    endif()
    # the recipe's "program_settings" (ReXGlue settings the game needs, "scope.name=value") as C
    # strings, each followed by a comma: the console family library passes them to ReXGlue on
    # every start, as RecompArch passes them to the program (runtime/external.cpp)
    set(RX_PROGRAM_SETTINGS "")
    string(JSON nset ERROR_VARIABLE set_err LENGTH "${j}" program_settings)
    if(NOT set_err AND nset GREATER 0)
        math(EXPR lastset "${nset} - 1")
        foreach(k RANGE ${lastset})
            string(JSON setting GET "${j}" program_settings ${k})
            if(setting MATCHES "[\"\\\\]")
                message(FATAL_ERROR "${game}: program_settings entry '${setting}' holds a quote or backslash")
            endif()
            string(APPEND RX_PROGRAM_SETTINGS "\"${setting}\", ")
        endforeach()
    endif()
    set(RX_XEX "${xex}")
    set(RX_HOOKS_DIR "${dir}/hooks")
    # (the recipe's own code is optional, but ReXGlue wants every folder named to it to be there)
    set(RX_HOOK_FOLDER "")
    if(IS_DIRECTORY "${dir}/hooks")
        set(RX_HOOK_FOLDER ", \"${dir}/hooks\"")
    endif()
    set(RX_OUT_DIR "${RECOMP_X360_OUT_DIR}")
    set(RX_HOST_DIR "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/host")
    set(RX_FAMILY_DIR "${RECOMPARCH_ROOT}/runtime/family")   # (family.h, MIT)
    # the family library's run path on Linux: its own folder, the one above, and the kit's SDK
    set(RX_FAMILY_RPATH "$ORIGIN;$ORIGIN/..")
    if(RECOMP_X360_FAMILY_RPATH)
        string(APPEND RX_FAMILY_RPATH ";${RECOMP_X360_FAMILY_RPATH}")
    endif()
    set(RX_MANIFEST_EXTRA "")
    if(EXISTS "${dir}/manifest.toml")
        file(READ "${dir}/manifest.toml" RX_MANIFEST_EXTRA)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dir}/manifest.toml")
    endif()
    file(GLOB RX_HOOK_SOURCES CONFIGURE_DEPENDS "${dir}/hooks/*.cpp")
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/templates/manifest.toml.in" "${proj}/${app_name}_manifest.toml" @ONLY)
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/templates/CMakeLists.txt.in" "${proj}/CMakeLists.txt" @ONLY)
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/templates/main.cpp.in" "${proj}/src/main.cpp" @ONLY)
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/templates/hooks.cpp.in" "${proj}/src/${app_name}_hooks.cpp" @ONLY)
    configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/templates/family.cpp.in" "${proj}/src/family.cpp" @ONLY)
    add_subdirectory("${proj}" "${CMAKE_BINARY_DIR}/games-build/${game}")
    # the program's icon: the game's own title picture (no program on Android,
    # nor in a player's build)
    if(NOT ANDROID AND NOT RECOMP_CORE_PLAYER_BUILD)
        get_filename_component(install "${xex}" DIRECTORY)
        recomparch_game_icon(${app_name} "${install}" "${CMAKE_BINARY_DIR}/games/${game}/icon")
    endif()
endfunction()
