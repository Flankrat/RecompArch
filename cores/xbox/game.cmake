# SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
# recomparch_xbox_game(<recipe folder>): one original Xbox game, built twice from one set of objects:
#   <app_name>/recomparch_xbox.dll         its console family library: RecompArch's hub child loads
#                                          it and plays the game in its own process (host/family.c,
#                                          runtime/family/family.h; batch 6 of the Xbox cores plan)
#   <app_name>.exe                         its own program: the core's standalone entry, a
#                                          developer's tool since batch 8 retired the pad bridge
#                                          (runtime/external.h RECOMP_DEV_OWN_PROGRAM)
# The library is per game: it holds the game's recompiled code together with xboxrecomp's
# runtime, because the guest's registers are the runtime's thread-local variables, which the
# generated code reads directly and which can't be shared between two libraries on Windows.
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
    # Linux (batch 11 of the Xbox cores plan): xboxrecomp's runtime builds there (the self-test,
    # CMakeLists.txt), the games' console family libraries not yet. What they need (also in
    # docs/adding-a-game.md, "Original Xbox on Linux"): boot.c and family.c
    # (Win32 today) on xboxrecomp's POSIX layer (its SIGSEGV MMIO entry xbox_PosixMmioFault, no
    # dbghelp, a cooperative pause), a present hook and a pad hook on the POSIX side of
    # xboxrecomp (fb_present_sdl.c, win32_compat.c's XInputGetState), xboxrecomp's SDL2 kept
    # apart from the hub's SDL3 in one process, and the library built position-independent as
    # <app_name>_family/recomparch_xbox.so.
    if(NOT WIN32)
        message(STATUS "Xbox game ${game}: skipped on this system (the original Xbox core's games are Windows-only for now)")
        return()
    endif()
    file(READ "${dir}/recipe.json" j)
    string(JSON app_name GET "${j}" app_name)
    string(JSON app_title GET "${j}" app_title)
    string(JSON release GET "${j}" releases 0 id)
    if(NOT app_name MATCHES "^[A-Za-z][A-Za-z0-9_]*$")
        message(FATAL_ERROR "${game}: app_name '${app_name}' must start with a letter and hold only letters, digits and _")
    endif()
    set(gen "${RECOMP_XBOX_GEN_ROOT}/${game}/gen")
    if(NOT EXISTS "${gen}/recomp_funcs.h")
        message(STATUS "Xbox game ${game}: no recompiled code (run: python cores/xbox/generate.py ${game}), skipped")
        return()
    endif()
    message(STATUS "Xbox game ${game}: program ${app_name}, console family library ${app_name}/recomparch_xbox.dll")

    file(GLOB gen_sources CONFIGURE_DEPENDS "${gen}/*.c")
    file(GLOB hook_sources CONFIGURE_DEPENDS "${dir}/hooks/*.c")
    set(host "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/host")

    # the game's code and the boot, compiled once for both
    add_library(${app_name}_code OBJECT
        "${host}/boot.c"
        # xboxrecomp's generic overrides table and diagnostics (unchanged template)
        "${XBOXRECOMP_DIR}/templates/new-game/src/recomp_manual.c"
        ${gen_sources} ${hook_sources})
    target_compile_definitions(${app_name}_code PRIVATE RX_TITLE="${app_title}" RX_RELEASE="${release}")
    target_include_directories(${app_name}_code PRIVATE "${gen}" "${XBOXRECOMP_DIR}/include" "${host}")
    # (xboxrecomp's include folders and definitions; nothing is linked into an object library)
    target_link_libraries(${app_name}_code PRIVATE recomparch_xbox_kernel xboxrecomp)
    if(MSVC)
        target_compile_options(${app_name}_code PRIVATE /bigobj)
    endif()

    # ---- the program (not in a player's build: the hub plays the library below; batch 10)
    if(NOT RECOMP_CORE_PLAYER_BUILD)
        # (xboxrecomp's own window and controllers: XInput, as xboxrecomp reads them)
        add_executable(${app_name} WIN32
            "${host}/main.c"
            $<TARGET_OBJECTS:${app_name}_code>)
        target_compile_definitions(${app_name} PRIVATE RX_TITLE="${app_title}" RX_RELEASE="${release}")
        target_include_directories(${app_name} PRIVATE "${XBOXRECOMP_DIR}/include" "${host}")
        target_link_libraries(${app_name} PRIVATE recomparch_xbox_kernel xboxrecomp d3d11 dxgi dxguid d3dcompiler ${RECOMP_XINPUT_LIB} winmm dbghelp)
        if(MSVC)
            target_link_options(${app_name} PRIVATE /LARGEADDRESSAWARE)
            target_compile_options(${app_name} PRIVATE $<$<COMPILE_LANGUAGE:C>:/bigobj>)   # not for the icon's .rc
        endif()
        # next to RecompArch's launcher (out/cores/xbox/), where it starts the program from;
        # $<0:> keeps a multi-config generator from adding Release/ or Debug/
        set_target_properties(${app_name} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${RECOMP_XBOX_OUT_DIR}$<0:>")
        # the program's icon: the title picture in the game's own default.xbe
        recomparch_game_icon(${app_name} "${RECOMP_GAME_INSTALL_DIR}/${release}" "${CMAKE_BINARY_DIR}/icons/${game}")
    endif()

    # ---- the console family library (RecompArch's hub child loads it: runtime/external.h)
    add_library(${app_name}_family SHARED
        "${host}/family.c"
        $<TARGET_OBJECTS:${app_name}_code>)
    target_compile_definitions(${app_name}_family PRIVATE RX_TITLE="${app_title}" RX_RELEASE="${release}")
    # the graphics-card renderer (gpu/nv2a_vk.c, toolkit patch 0021; the player's setting [xbox]
    # renderer chooses). Only Vulkan's headers are needed: nothing is linked, Vulkan is loaded at run time.
    if(RECOMP_VULKAN_HEADERS)
        target_sources(${app_name}_family PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/gpu/nv2a_vk.c")
        target_compile_definitions(${app_name}_family PRIVATE RECOMP_XBOX_VULKAN)
        target_include_directories(${app_name}_family PRIVATE "${RECOMP_VULKAN_HEADERS}"
                                   "${XBOXRECOMP_DIR}/src/kernel" "${XBOXRECOMP_DIR}/src")
    endif()
    # (family.h: RecompArch's family interface, MIT like this core)
    target_include_directories(${app_name}_family PRIVATE "${XBOXRECOMP_DIR}/include" "${RECOMPARCH_ROOT}/runtime/family" "${host}")
    target_link_libraries(${app_name}_family PRIVATE recomparch_xbox_kernel xboxrecomp d3d11 dxgi dxguid d3dcompiler ${RECOMP_XINPUT_LIB} winmm dbghelp)
    # (PREFIX "": recomparch_xbox.dll, not the MinGW name librecomparch_xbox.dll, when it is built
    # with the MinGW toolchain, cmake/llvm-mingw-toolchain.cmake, as a player's kit does)
    set_target_properties(${app_name}_family PROPERTIES
        PREFIX ""
        OUTPUT_NAME recomparch_xbox
        RUNTIME_OUTPUT_DIRECTORY "${RECOMP_XBOX_OUT_DIR}/${app_name}$<0:>"
        # (its import library stays in the build folder: nothing links against it)
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/family-lib/${app_name}$<0:>")
endfunction()
