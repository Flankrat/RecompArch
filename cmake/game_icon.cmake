# SPDX-License-Identifier: GPL-3.0-or-later
# recomparch_game_icon(<target> <install dir> <out dir>): gives a game's program the game's own
# picture as its icon (tools/game_icon.py: an Xbox 360 game's title picture, the Xbox
# executable's $$XTIMAGE, a GameCube/Wii banner; a plain grey disc when it has none to read). Used by the cores' programs (cores/x360,
# cores/xbox); the GameCube/Wii program gets it from tools/build_generated.py instead.
# The picture is made at configure time into <out dir> (in the build folder: it is the game's
# own picture, never committed). Windows: in the exe as resource 1 (enable_language(RC) at the
# top of the calling project: CMake doesn't allow it inside a function); elsewhere next to
# the program as <program>.png. Without Python the default icon stays.
function(recomparch_game_icon target install out)
    get_filename_component(root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(NOT Python3_Interpreter_FOUND)
        message(STATUS "${target}: no Python, so no icon from the game")
        return()
    endif()
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${root}/tools/game_icon.py" "${install}" "${out}" --or-placeholder
                    RESULT_VARIABLE r OUTPUT_VARIABLE o ERROR_VARIABLE e OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(r OR NOT EXISTS "${out}/icon.ico")
        message(STATUS "${target}: no icon from the game (${e})")
        return()
    endif()
    message(STATUS "${target}: ${o}")
    if(WIN32)
        file(CONFIGURE OUTPUT "${out}/app_icon.rc" CONTENT "1 ICON \"${out}/icon.ico\"\n")
        target_sources(${target} PRIVATE "${out}/app_icon.rc")
        # rebuilt when the icon changes (the resource compiler's dependencies don't name it)
        set_source_files_properties("${out}/app_icon.rc" TARGET_DIRECTORY ${target}
                                    PROPERTIES OBJECT_DEPENDS "${out}/icon.ico")
    else()
        # (a target of its own, not a POST_BUILD step: the Xbox 360 core calls this from the
        # folder above the game's project, and a step can only be added in the target's own folder)
        add_custom_target(${target}_icon ALL
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${out}/icon.png" "$<TARGET_FILE_DIR:${target}>/$<TARGET_FILE_BASE_NAME:${target}>.png"
            VERBATIM)
        add_dependencies(${target}_icon ${target})
    endif()
endfunction()
