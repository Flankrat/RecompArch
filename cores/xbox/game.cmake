# SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
# recomparch_xbox_game(<recipe folder>): one original Xbox game's program.
#
# The recipe (recipes/xbox/<game>/):
#   recipe.json   title, app_name (the program's name: letters, digits, _), app_title, the
#                 releases ({ "id": install folder, "name", "title_id" }) and optional
#                 "extra_sections": the XBE's code sections besides .text that the pipeline
#                 must also translate (the XDK libraries the game links: D3D, DSOUND, ...)
#   hooks/*.c     optional: the game's own code (replaced functions)
#
# The recompiled code is made by cores/xbox/generate.py <game> (xboxrecomp's Python
# pipeline, from the installed game/<release id>/default.xbe) into out/xbox/<game>/gen/ in
# the repo: it is the game's own code turned into C, so it never goes into the repo itself
# (out/ is ignored). A game without it is skipped with a message.
function(recomparch_xbox_game dir)
    get_filename_component(game "${dir}" NAME)
    file(READ "${dir}/recipe.json" j)
    string(JSON app_name GET "${j}" app_name)
    string(JSON app_title GET "${j}" app_title)
    string(JSON release GET "${j}" releases 0 id)
    if(NOT app_name MATCHES "^[A-Za-z][A-Za-z0-9_]*$")
        message(FATAL_ERROR "${game}: app_name '${app_name}' must start with a letter and hold only letters, digits and _")
    endif()
    set(gen "${RECOMPARCH_ROOT}/out/xbox/${game}/gen")
    if(NOT EXISTS "${gen}/recomp_funcs.h")
        message(STATUS "Xbox game ${game}: no recompiled code (run: python cores/xbox/generate.py ${game}), skipped")
        return()
    endif()
    message(STATUS "Xbox game ${game}: program ${app_name}")

    file(GLOB gen_sources CONFIGURE_DEPENDS "${gen}/*.c")
    file(GLOB hook_sources CONFIGURE_DEPENDS "${dir}/hooks/*.c")
    add_executable(${app_name} WIN32
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/host/main.c"
        # controllers from RecompArch's pad bridge (its XInputGetState / XInputSetState)
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/host/pad_bridge.c"
        # the picture inside RecompArch's window (cores/bridge/recomparch_embed.h, patches/0006)
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/host/embed_present.c"
        # xboxrecomp's generic overrides table and diagnostics (unchanged template)
        "${XBOXRECOMP_DIR}/templates/new-game/src/recomp_manual.c"
        ${gen_sources} ${hook_sources})
    target_compile_definitions(${app_name} PRIVATE RX_TITLE="${app_title}" RX_RELEASE="${release}")
    target_include_directories(${app_name} PRIVATE "${gen}" "${XBOXRECOMP_DIR}/include" "${RECOMPARCH_ROOT}/cores/bridge")
    target_link_libraries(${app_name} PRIVATE xboxrecomp d3d11 dxgi dxguid d3dcompiler xinput winmm dbghelp)
    if(MSVC)
        target_link_options(${app_name} PRIVATE /LARGEADDRESSAWARE)
        target_compile_options(${app_name} PRIVATE $<$<COMPILE_LANGUAGE:C>:/bigobj>)   # not for the icon's .rc
    endif()
    # next to RecompArch's launcher (out/cores/xbox/), where it starts the program from;
    # $<0:> keeps a multi-config generator from adding Release/ or Debug/
    set_target_properties(${app_name} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${RECOMP_XBOX_OUT_DIR}$<0:>")
    # the program's icon: the title picture in the game's own default.xbe
    recomparch_game_icon(${app_name} "${RECOMPARCH_ROOT}/game/${release}" "${CMAKE_BINARY_DIR}/icons/${game}")
endfunction()
