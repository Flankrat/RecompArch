# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.21)   # presets version 3 (CMakePresets.json) need 3.21

# macOS: the oldest version the program runs on (what the pinned LLVM's own programs need, and
# tools/build_game_dll.py MACOS_MIN for the games' code: keep them equal). Before project(),
# which hands it to the compiler. Ignored on other systems.
set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "Oldest macOS the program runs on")

# Build with the presets in CMakePresets.json: clang-cl + Ninja on Windows, clang + Ninja on
# Linux (clang only: Microsoft's cl is not supported). The runtime keeps its platform code in
# runtime/platform/. Linux: SDL3, dxvk-native (Direct3D 11 over Vulkan), vkd3d-shader
# (see docs/linux.md). Windows: Win32 windowing, Direct3D 11, XInput (SDL3 for other pads), XAudio2
project(RecompArch LANGUAGES CXX)
if(WIN32)
    enable_language(RC)   # the program's icon (data/icons/recomparch.rc)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(LINUX ON)
    # C is needed by several of the bundled libraries
    enable_language(C)
endif()
# macOS on Apple silicon (docs/macos.md): the Linux build's desktop side (SDL3, runtime/platform/
# linux) with the Android build's ARM64 rules and its only renderer, Vulkan, which runs on Apple's
# Metal through MoltenVK. No Direct3D (dxvk needs geometry shaders, which Metal doesn't have): the
# hub's window is drawn with SDL's renderer (runtime/ui/ui_gfx.h). Experimental.
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(MACOS ON)
    enable_language(C)
    if(NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64")
        message(FATAL_ERROR "RecompArch for macOS builds for Apple silicon (arm64) only, not ${CMAKE_SYSTEM_PROCESSOR}")
    endif()
    # the same two rules as on Android, for the same reasons (below)
    add_compile_options(-ffp-contract=off -fsigned-char)
    link_libraries(iconv)   # (disc.cpp's file names; part of the C library on Linux)
endif()
# Linux: libstdc++ inside the programs, so they run on systems with an older one. (macOS has
# libc++ as part of the system, and its linker refuses these.)
if(LINUX)
    set(RECOMP_STATIC_CXX -static-libstdc++ -static-libgcc)
else()
    set(RECOMP_STATIC_CXX "")
endif()
# Android (the NDK's toolchain file sets ANDROID; arm64-v8a): the game's core as a shared library
# the Kotlin app (android/) loads, with the Vulkan renderer, AAudio, and the app's window and
# controllers (runtime/platform/android). No desktop hub (the app has its own screens) and no
# Sentry; the disc installer when nod for Android is given (RECOMP_NOD_ANDROID).
if(ANDROID)
    enable_language(C)
    # as on x86-64: no multiply-add fusing (ARM64 clang fuses by default, rounding once where
    # the console and the PC round twice) and a signed char (ARM64's is unsigned by default).
    # The game's code library is built the same way (tools/build_game_dll.py --target android).
    add_compile_options(-ffp-contract=off -fsigned-char)
    set(RECOMP_BUILD_GAME_CODE OFF CACHE BOOL "" FORCE)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()
# RelWithDebInfo has /Ob1 with cl's options: only functions that say "inline" are put into their callers, so templates and small
# members of classes stay calls. /Ob2 leaves the choice to the compiler, as Release and the other systems have it. For every
# target from here on, the consoles' libraries too (the program alone had it once, and they ran much slower for it)
if(MSVC)
    add_compile_options($<$<AND:$<COMPILE_LANGUAGE:C,CXX>,$<CONFIG:RelWithDebInfo>>:/Ob2>)
    # Microsoft's <atomic> says of every function that it needs CMPXCHG16B. clang doesn't put such a function into one that may
    # run without it, so each load and store of a std::atomic was a call. Windows itself needs that instruction since 8.1
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86_64")
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-mcx16>)
    endif()
endif()

include(cmake/build_paths.cmake)   # (before anything that is compiled)

# The games: the recipes, recipes/<console>/<game>/recipe.json (tools/recipes.py; the folder
# name <game> is the game's short name and must be unique). RECOMP_GAMES picks which are built
# in: empty builds every game into one exe (the installed disc's game ID picks one at run
# time, runtime/region.cpp); one name makes that game's standalone program (named after the
# game, no game list in the launcher). There is no default single game.
# game_registry.cpp (generated below) holds the game table and every game's releases.
# RECOMP_APP_NAME/TITLE name the program (exe, log, data folder, launcher window); empty
# means: the game's app_name/app_title (recipe.json) for a standalone build, else RecompArch.
# Only recipes whose "core" this project builds (core_gc_wii) are recompiled here. Xbox 360
# recipes (core_x360) have their own project, cores/x360 (Clang, ReXGlue SDK), and original
# Xbox recipes (core_xbox) cores/xbox (xboxrecomp): each such game is its own program. The
# launcher still lists them (RECOMP_EXTERNAL_CORES): it installs them from the disc image and
# starts their program, which lives in cores/<console>/ next to this exe (runtime/external.cpp).
# They are separate executables because that is how the cores were first built (when
# RecompArch was GPL-2.0-or-later and the Xbox 360 runtime's Apache-2.0 code could not join
# it); under GPL-3.0-or-later no licence keeps them apart, so they can move into this program.
set(RECOMP_GAMES "" CACHE STRING "Games to build in (recipe folder names, ;-separated); empty: all of them")
set(RECOMP_APP_NAME "" CACHE STRING "Name of the exe, log file and data folder (empty: automatic)")
set(RECOMP_APP_TITLE "" CACHE STRING "Title of the launcher window (empty: automatic)")
# where the programs and tools are built (tools/package_all.ps1 builds each game's program
# in its own folder, so the development build's out/ isn't overwritten)
set(RECOMP_OUT_DIR "${CMAKE_SOURCE_DIR}/out" CACHE PATH "Folder the programs and tools are built into")
set(RECOMP_SUPPORTED_CORES core_gc_wii)
set(RECOMP_EXTERNAL_CORES core_x360 core_xbox)
file(GLOB ALL_RECIPES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/recipes/*/*/recipe.json)
set(GAME_JSONS "")
set(SUPPORTED_JSONS "")
set(seen_games "")
foreach(json ${ALL_RECIPES})
    get_filename_component(dir ${json} DIRECTORY)
    get_filename_component(g ${dir} NAME)
    if(g IN_LIST seen_games)
        message(FATAL_ERROR "two recipes are named ${g}: recipe folder names must be unique across consoles")
    endif()
    list(APPEND seen_games ${g})
    file(READ ${json} j)
    string(JSON core ERROR_VARIABLE no_core GET "${j}" core)
    if(no_core OR NOT (core IN_LIST RECOMP_SUPPORTED_CORES OR core IN_LIST RECOMP_EXTERNAL_CORES))
        message(STATUS "Recipe ${g}: core '${core}' is not supported by this build, skipped")
        continue()
    endif()
    if(core IN_LIST RECOMP_SUPPORTED_CORES)
        list(APPEND SUPPORTED_JSONS ${json})   # for the address names, built in or not (below)
    endif()
    if(RECOMP_GAMES AND NOT g IN_LIST RECOMP_GAMES)
        continue()
    endif()
    list(APPEND GAME_JSONS ${json})
endforeach()
foreach(g ${RECOMP_GAMES})
    if(NOT g IN_LIST seen_games)
        message(FATAL_ERROR "RECOMP_GAMES: no recipes/<console>/${g}/recipe.json (recipes: ${seen_games})")
    endif()
endforeach()
if(NOT GAME_JSONS)
    message(FATAL_ERROR "no games: no recipes/<console>/<game>/recipe.json with a supported core is selected")
endif()
list(LENGTH GAME_JSONS GAME_COUNT)
set(GAME_REGISTRY ${CMAKE_BINARY_DIR}/game/game_registry.cpp)
set(REG "// Generated by CMake from recipes/*/*/recipe.json: the games in this exe and their releases.\n")
string(APPEND REG "#include \"game.h\"\n#include \"install/releases.h\"\n\n#include <iterator>\n\n")
string(APPEND REG "namespace\n{\n// disc titles: high word 0x00010000, low word the game ID's leading four ASCII bytes\n")
string(APPEND REG "constexpr uint64_t TitleId(const char* id)\n{\n    return (uint64_t(0x00010000) << 32) | (uint64_t(uint8_t(id[0])) << 24) | (uint64_t(uint8_t(id[1])) << 16) |\n           (uint64_t(uint8_t(id[2])) << 8) | uint64_t(uint8_t(id[3]));\n}\n}   // namespace\n\n")
set(REG_GAMES "")
set(REG_RELEASES "")
set(REG_MODS "")
set(GAME_NAMES "")
set(EXTERNAL_GAMES "")
# the consoles of the games in this exe (recipes/<console>/<game>): parts of the program that
# only matter for one console are left out of a build without its games (app_info.h)
foreach(c gc wii x360 xbox)
    set(APP_HAS_${c} false)
endforeach()
# (the small consoles' games need no recipe: the hub plays them, runtime/install/rom_games.h)
if(GAME_COUNT GREATER 1 AND NOT ANDROID)
    set(APP_HAS_gb true)
    set(APP_HAS_gba true)
    set(APP_HAS_nes true)
    set(APP_HAS_snes true)
    set(APP_HAS_md true)
    set(APP_HAS_vb true)
    set(APP_HAS_ps1 true)
    set(APP_HAS_nds true)
else()
    set(APP_HAS_gb false)
    set(APP_HAS_gba false)
    set(APP_HAS_nes false)
    set(APP_HAS_snes false)
    set(APP_HAS_md false)
    set(APP_HAS_vb false)
    set(APP_HAS_ps1 false)
    set(APP_HAS_nds false)
endif()
foreach(json ${GAME_JSONS})
    get_filename_component(dir ${json} DIRECTORY)
    get_filename_component(id ${dir} NAME)
    get_filename_component(console_dir ${dir} DIRECTORY)
    get_filename_component(game_console ${console_dir} NAME)
    set(APP_HAS_${game_console} true)
    file(READ ${json} j)
    string(JSON title GET "${j}" title)
    string(JSON relnames GET "${j}" release_names)
    string(JSON core GET "${j}" core)
    string(JSON nrel LENGTH "${j}" releases)
    list(APPEND GAME_NAMES "${id}")
    # its folder in the hub (games/<folder>/, runtime/game_folder.h): app_name without its
    # "RecompArch_" start (RecompArch_BlackKnight: BlackKnight), or, for a name of the older
    # kind (a player's own recipe made before Dec 2026), without its "Recomp" end
    # (BlackKnightRecomp: BlackKnight), so a game keeps its folder through the rename
    # (tools/recipes.py hub_folder does the same)
    string(JSON game_app GET "${j}" app_name)
    if(game_app MATCHES "^RecompArch_(.+)$")
        set(folder "${CMAKE_MATCH_1}")
    else()
        string(REGEX REPLACE "Recomp$" "" folder "${game_app}")
    endif()
    set(GAME_FOLDER_${id} "${folder}")   # (the game code library goes there in a hub, below)
    if(core IN_LIST RECOMP_EXTERNAL_CORES)
        # another core's game: its program (cores/<console>/<app_name>) and its releases from
        # recipe.json ("id": install folder, "name", "title_id": hex, empty while unknown)
        string(JSON console GET "${j}" console)
        string(JSON app_name GET "${j}" app_name)
        string(APPEND REG "namespace game_${id}\n{\n")
        # optional "program_settings": ["<setting>=<value>", ...], settings its program needs
        # for this game (GameInfo::programSettings: one per line)
        set(psettings "nullptr")
        string(JSON nps ERROR_VARIABLE ps_err LENGTH "${j}" program_settings)
        if(NOT ps_err AND nps GREATER 0)
            set(psettings "\"")
            math(EXPR lastps "${nps} - 1")
            foreach(k RANGE ${lastps})
                string(JSON s GET "${j}" program_settings ${k})
                string(APPEND psettings "${s}\\n")
            endforeach()
            string(APPEND psettings "\"")
        endif()
        # optional "body_actions": ["<Xbox control>=<what it does>", ...], a Kinect game's
        # motion controls as Xbox controller controls (GameInfo::bodyActions, the Input tab)
        set(bactions "nullptr")
        string(JSON nba ERROR_VARIABLE ba_err LENGTH "${j}" body_actions)
        if(NOT ba_err AND nba GREATER 0)
            string(APPEND REG "const char* const BodyActions[] = {")
            math(EXPR lastba "${nba} - 1")
            foreach(k RANGE ${lastba})
                string(JSON s GET "${j}" body_actions ${k})
                if(s MATCHES "[\"\\\\]")
                    message(FATAL_ERROR "${id}: body_actions entry '${s}' holds a quote or backslash")
                endif()
                string(APPEND REG " \"${s}\",")
            endforeach()
            string(APPEND REG " nullptr };\n")
            set(bactions "BodyActions")
        endif()
        string(APPEND REG "extern const GameInfo Info = { \"${id}\", \"${title}\", \"${relnames}\", 0, \"\", nullptr, 0, nullptr, \"${core}\", \"cores/${console}/${app_name}\", \"${game_console}\", \"${folder}\", false, false, ${psettings}, ${bactions} };\n")
        string(APPEND REG "const GameRelease Releases[] = {\n")
        math(EXPR last "${nrel} - 1")
        foreach(k RANGE ${last})
            string(JSON rid GET "${j}" releases ${k} id)
            string(JSON rname GET "${j}" releases ${k} name)
            string(JSON tid ERROR_VARIABLE no_tid GET "${j}" releases ${k} title_id)
            if(no_tid OR NOT tid)
                set(tid "0")
            elseif(NOT tid MATCHES "^[0-9A-Fa-f]+$")
                message(FATAL_ERROR "${id}: release ${rid}: title_id '${tid}' is not hexadecimal")
            else()
                set(tid "0x${tid}")
            endif()
            string(APPEND REG "    { \"${rid}\", \"${rname}\", ${tid}, \"\", \"\", \"\", \"\", \"\", 0, nullptr, 0, &Info },\n")
            string(APPEND REG_RELEASES "    &game_${id}::Releases[${k}],\n")
        endforeach()
        string(APPEND REG "};\n}   // namespace game_${id}\n\n")
        string(APPEND REG_GAMES "    &game_${id}::Info,\n")
        list(APPEND EXTERNAL_GAMES ${id})
        continue()
    endif()
    string(JSON gb GET "${j}" gamebanana_id)
    string(JSON motion GET "${j}" motion_profile)
    # each game in its own namespace; releases.inc and mod_regions.inc are its C++ data
    string(APPEND REG "namespace game_${id}\n{\nconst std::pair<const char*, const char*> ModRegions[] = {\n#include \"${dir}/mod_regions.inc\"\n};\n")
    # optional "input_actions": the game's names for the 12 Wii Remote button bindings
    # (the settings show them); without it the settings use the buttons' own names
    set(actions_ptr "nullptr")
    string(JSON nact ERROR_VARIABLE act_err LENGTH "${j}" input_actions)
    if(NOT act_err AND nact EQUAL 12)
        string(APPEND REG "const char* const InputActions[12] = {")
        foreach(k RANGE 11)
            string(JSON a GET "${j}" input_actions ${k})
            string(APPEND REG " \"${a}\",")
        endforeach()
        string(APPEND REG " };\n")
        set(actions_ptr "InputActions")
    endif()
    # optional "controller": "gamecube": a Wii game played with a GameCube controller by default
    string(JSON ctrl ERROR_VARIABLE ctrl_err GET "${j}" controller)
    set(gc_ctrl "false")
    if(NOT ctrl_err AND ctrl STREQUAL "gamecube")
        set(gc_ctrl "true")
    endif()
    string(APPEND REG "extern const GameInfo Info = { \"${id}\", \"${title}\", \"${relnames}\", ${gb}, \"${motion}\", ModRegions, std::size(ModRegions), ${actions_ptr}, \"${core}\", \"\", \"${game_console}\", \"${folder}\", false, ${gc_ctrl} };\n")
    string(APPEND REG "#include \"${dir}/releases.inc\"\n}   // namespace game_${id}\n\n")
    string(APPEND REG_GAMES "    &game_${id}::Info,\n")
    math(EXPR last "${nrel} - 1")
    foreach(k RANGE ${last})
        string(APPEND REG_RELEASES "    &game_${id}::Releases[${k}],\n")
        # a mod release ("base": the disc it is made from, like Project+): the launcher offers
        # to set it up from the mod's download (tools/mod_release.py), linking to its "site"
        string(JSON mbase ERROR_VARIABLE no_base GET "${j}" releases ${k} base)
        if(NOT no_base AND mbase)
            string(JSON mid GET "${j}" releases ${k} game_id)
            string(JSON mname GET "${j}" releases ${k} name)
            string(JSON msite ERROR_VARIABLE no_site GET "${j}" releases ${k} site)
            if(no_site)
                set(msite "")
            endif()
            string(APPEND REG_MODS "    { \"${mid}\", \"${mbase}\", \"${mname}\", \"${msite}\", &game_${id}::Info },\n")
        endif()
    endforeach()
endforeach()
# the program's name: set explicitly, the standalone game's own, or RecompArch
set(APP_NAME "${RECOMP_APP_NAME}")
set(APP_TITLE "${RECOMP_APP_TITLE}")
# the names the program had before (the recipe's "old_app_names", e.g. BlackKnightRecomp before
# RecompArch_BlackKnight, Dec 2026): on its first start the renamed program takes over what the
# old name left (its data folder, log; runtime/app_rename.h). ";"-separated, empty for the hub.
set(APP_OLD_NAMES "")
if(GAME_COUNT EQUAL 1)
    file(READ ${GAME_JSONS} j)
    string(JSON game_app_name GET "${j}" app_name)
    string(JSON game_app_title GET "${j}" app_title)
    if(NOT APP_NAME)
        set(APP_NAME "${game_app_name}")
    endif()
    if(NOT APP_TITLE)
        set(APP_TITLE "${game_app_title}")
    endif()
    if(APP_NAME STREQUAL game_app_name)
        string(JSON nold ERROR_VARIABLE old_err LENGTH "${j}" old_app_names)
        if(NOT old_err AND nold GREATER 0)
            math(EXPR lastold "${nold} - 1")
            foreach(k RANGE ${lastold})
                string(JSON oldname GET "${j}" old_app_names ${k})
                list(APPEND APP_OLD_NAMES "${oldname}")
            endforeach()
        endif()
    endif()
endif()
if(NOT APP_NAME)
    set(APP_NAME "RecompArch")
endif()
if(NOT APP_TITLE)
    set(APP_TITLE "RecompArch")
endif()
string(APPEND REG "extern const GameInfo* const kGames[] = {\n${REG_GAMES}};\nextern const size_t kGameCount = std::size(kGames);\n\n")
string(APPEND REG "extern const GameRelease* const kReleases[] = {\n${REG_RELEASES}};\nextern const size_t kReleaseCount = std::size(kReleases);\n")
# (one empty entry at the end: an array can't be empty when no game has a mod release)
string(APPEND REG "\nextern const ModRelease kModReleases[] = {\n${REG_MODS}    {},\n};\nextern const size_t kModReleaseCount = std::size(kModReleases) - 1;\n")
file(CONFIGURE OUTPUT ${GAME_REGISTRY} CONTENT "${REG}")
configure_file(${CMAKE_SOURCE_DIR}/cmake/app_info.h.in ${CMAKE_BINARY_DIR}/game/app_info.h @ONLY)
include_directories(BEFORE ${CMAKE_BINARY_DIR}/game)
message(STATUS "Games built in: ${GAME_NAMES} (program: ${APP_NAME})")

# The program builds with clang only: clang-cl on Windows, clang on Linux. Microsoft's cl is
# not supported (the game's code library is clang's too, and the runtime has clang-only code,
# e.g. the host setjmp of a game's own task switch in runtime/cpu/ppc_context.h).
if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")   # (nor "AppleClang", Xcode's: another compiler)
    message(FATAL_ERROR "RecompArch builds with clang (clang-cl on Windows), not ${CMAKE_CXX_COMPILER_ID}: "
                        "use a preset of CMakePresets.json (windows-clang, linux-clang)")
endif()
# The supported compiler is the LLVM release pinned in tools/fetch_toolchain.py, the one that
# also builds players' game code (cmake/llvm-toolchain.cmake, the windows-clang and linux-clang
# presets). The *-system presets take any clang: a different version may work, but only the
# pin is tested; an older one is warned about here.
file(STRINGS "${CMAKE_SOURCE_DIR}/tools/fetch_toolchain.py" _pin REGEX "^LLVM_VERSION = '[0-9.]+'")
if(MACOS)   # (its own pin: tools/fetch_toolchain.py says why)
    file(STRINGS "${CMAKE_SOURCE_DIR}/tools/fetch_toolchain.py" _pin REGEX "^LLVM_VERSION_MACOS = '[0-9.]+'")
endif()
string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" RECOMP_PINNED_LLVM_VERSION "${_pin}")
if(RECOMP_REQUIRE_PINNED_LLVM AND NOT CMAKE_CXX_COMPILER_VERSION VERSION_EQUAL RECOMP_PINNED_LLVM_VERSION)
    # a preset that uses the pin, on a build folder configured before with another clang (a
    # toolchain file only counts on a folder's first configure)
    message(FATAL_ERROR "This build folder (${CMAKE_BINARY_DIR}) was set up with clang "
                        "${CMAKE_CXX_COMPILER_VERSION} (${CMAKE_CXX_COMPILER}), but the preset now uses the "
                        "pinned LLVM ${RECOMP_PINNED_LLVM_VERSION}. Move the build folder away (or configure "
                        "into a new one with -B) and configure again.")
elseif(NOT ANDROID AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS RECOMP_PINNED_LLVM_VERSION)
    # (Android keeps the NDK's clang, which comes paired with the NDK's system headers and C++
    # library: tools/package_android.sh)
    message(WARNING "clang ${CMAKE_CXX_COMPILER_VERSION} is older than the pinned LLVM "
                    "${RECOMP_PINNED_LLVM_VERSION} (tools/fetch_toolchain.py) that the project is built and "
                    "tested with: not supported, at your own risk. The windows-clang / linux-clang presets "
                    "use the pinned one.")
endif()
message(STATUS "Compiler: clang ${CMAKE_CXX_COMPILER_VERSION} (pinned LLVM: ${RECOMP_PINNED_LLVM_VERSION})")
# MSVC_FRONTEND: clang-cl (MSVC-style flags) rather than clang
set(MSVC_FRONTEND "${MSVC}")
set(CLANG ON)

# Visual Studio 2026 is recommended; 2022 (MSVC 19.30) is the oldest supported: clang-cl
# passes on the Visual Studio library version it builds against
if(MSVC_FRONTEND)
    set(RECOMP_MSVC_VERSION ${CMAKE_CXX_SIMULATE_VERSION})
    if(RECOMP_MSVC_VERSION VERSION_LESS 19.30)
        message(FATAL_ERROR "This build needs the libraries of Visual Studio 2022 (MSVC 19.30) at least, "
                            "but clang-cl uses MSVC ${RECOMP_MSVC_VERSION}. "
                            "Install Visual Studio 2026 or its Build Tools with C++ support.")
    endif()
endif()

# ==== Disc image installer (nod) ====
# Disc images are read through nod (https://github.com/encounter/nod), which is licensed
# under both Apache-2.0 and MIT; we use it under MIT. CMake fetches a prebuilt package of it
# at configure time. The package is built from our fork https://github.com/Flankrat/nod
# (branch user-keys): nod release 2.0.0-alpha.12 minus the built-in Wii common keys. The
# player provides the key (runtime/install/player_key.h); RecompArch includes no console keys.
include(FetchContent)
# Films (runtime/platform/film_codec.h): by the decoder of the player's own system; none is shipped
if(ANDROID)
    set(RECOMP_FILM_CODEC ${CMAKE_SOURCE_DIR}/runtime/platform/android/film_codec.cpp)
    set(RECOMP_FILM_CODEC_LIBS mediandk)
elseif(WIN32)
    set(RECOMP_FILM_CODEC ${CMAKE_SOURCE_DIR}/runtime/platform/win32/film_codec.cpp)
    set(RECOMP_FILM_CODEC_LIBS mfuuid wmcodecdspuuid strmiids ole32)
else()
    set(RECOMP_FILM_CODEC ${CMAKE_SOURCE_DIR}/runtime/platform/linux/film_codec.cpp)
    set(RECOMP_FILM_CODEC_LIBS ${CMAKE_DL_LIBS})
endif()
include(cmake/rcheevos.cmake)   # RetroAchievements (the installer hashes discs with it too)
include(cmake/shadercross.cmake)   # glslang + SPIRV-Cross: Dolphin's post-processing shaders
set(NOD_VERSION v2.0.0-alpha.12.userkeys.1)
if(WIN32)
    FetchContent_Declare(nod_prebuilt
        URL https://github.com/Flankrat/nod/releases/download/${NOD_VERSION}/libnod-windows-x86_64.tar.gz
        URL_HASH SHA256=384796ed53f474b0da8cbf7db1689ac9702868515f1e8cae0390717e5c6ae170
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
elseif(LINUX)
    FetchContent_Declare(nod_prebuilt
        URL https://github.com/Flankrat/nod/releases/download/${NOD_VERSION}/libnod-linux-x86_64.tar.gz
        URL_HASH SHA256=8243b6f7e17917cc6087c9f8571ca7da22f2509050c7e21837467100e2f5c6c0
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
elseif(MACOS)
    # The fork's releases have no macOS package yet, and upstream's has the console keys built in,
    # so it can't be used: the fork is built from its source first (docs/macos.md, .github/
    # workflows/macos.yml) and its install folder given here.
    set(RECOMP_NOD_MACOS "" CACHE PATH "libnod for macOS arm64, built from Flankrat/nod: its install folder (with lib/cmake/nod)")
    if(NOT RECOMP_NOD_MACOS)
        message(FATAL_ERROR "macOS: -DRECOMP_NOD_MACOS=<install folder of Flankrat/nod ${NOD_VERSION}> is needed (docs/macos.md)")
    endif()
endif()
# Encrypted discs and programs with the player's own key files (runtime/install/player_key.h). Off:
# the program asks for no keys and leaves its own decryption out; only games that aren't encrypted
# install (GameCube, Xbox, and dumps that are already decrypted).
option(RECOMP_PLAYER_KEYS "Read encrypted games with key files the player supplies" ON)
if(NOT RECOMP_PLAYER_KEYS)
    add_compile_definitions(RECOMP_PLAYER_KEYS=0)
endif()
# GameTDB's game titles, built in (titles.inc, for install/title_db.cpp; cmake/titles.cmake)
include(cmake/titles.cmake)
include(cmake/pose.cmake)   # webcam body tracking: ONNX Runtime and the pose models (batch 14)
set_source_files_properties(runtime/install/title_db.cpp PROPERTIES INCLUDE_DIRECTORIES ${CMAKE_BINARY_DIR}/install)
# (the list of the consoles whose family is a library: written by cmake/library_consoles.cmake, included at the end)
set_source_files_properties(runtime/install/library_consoles.cpp PROPERTIES INCLUDE_DIRECTORIES ${CMAKE_BINARY_DIR}/library_consoles)
if(WIN32 OR LINUX OR MACOS)
    if(MACOS)
        set(nod_prebuilt_SOURCE_DIR ${RECOMP_NOD_MACOS})
    else()
        FetchContent_MakeAvailable(nod_prebuilt)
    endif()
    find_package(nod REQUIRED CONFIG PATHS ${nod_prebuilt_SOURCE_DIR} NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)

    # which files are SNES games (rom_games.cpp asks it). A library of its own: the targets around it force compat.h, C++, into every file
    add_library(recomp_snes_cartridge STATIC EXCLUDE_FROM_ALL runtime/snes/snes_cartridge.c)
    add_library(recomp_installer STATIC runtime/install/install.cpp runtime/install/verify.cpp runtime/install/releases.cpp
                              runtime/install/local_games.cpp runtime/install/title_db.cpp runtime/install/xbox_disc.cpp
                              runtime/install/rom_games.cpp runtime/install/rom_sets.cpp runtime/install/library_consoles.cpp
                              runtime/install/wii_key.cpp runtime/install/player_key.cpp runtime/install/key_setup.cpp runtime/install/xex_plain.cpp
                              runtime/install/player_bios.cpp runtime/install/player_key_named.cpp runtime/install/tested_games.cpp runtime/install/game_file.cpp
                              runtime/install/folder_games.cpp ${GAME_REGISTRY})
    # encrypted games of the library consoles, made readable while they are installed (runtime/install/locked_games.h). Each console's
    # module says what a file is in every build; the decryption itself is only in one with RECOMP_PLAYER_KEYS
    target_sources(recomp_installer PRIVATE runtime/install/locked_games.cpp runtime/install/game_licence.cpp runtime/install/ps3_plain.cpp
                                            runtime/install/vita_plain.cpp runtime/install/wiiu_plain.cpp runtime/install/wiiu_plain_key.cpp
                                            runtime/install/n3ds_plain.cpp runtime/n3ds/loader/n3ds_program.cpp
                                            runtime/install/psp_plain.cpp runtime/install/psp_npdrm/npdrm.cpp)
    if(RECOMP_PLAYER_KEYS)
        include(cmake/psp_decrypt.cmake)   # recomp_psp_decrypt and recomp_aes
        target_sources(recomp_installer PRIVATE runtime/install/vita_decrypt/vita_self_decrypt.cpp runtime/install/wiiu_crypto.cpp
                                                runtime/install/n3ds_crypto.cpp)
        target_link_libraries(recomp_installer PRIVATE recomp_psp_decrypt recomp_aes)
    endif()
    target_include_directories(recomp_installer PRIVATE runtime/install)
    target_include_directories(recomp_installer PUBLIC runtime)
    target_link_libraries(recomp_installer PUBLIC nod::nod_static recomp_rcheevos recomp_snes_cartridge recomp_disc)
    # recomparch_key_test: the player's console keys and Xbox 360 executables stored decrypted
    # (install/player_key.h, xex_plain.h), with keys and executables made up in the test. Its _off
    # twin is the same as a build with RECOMP_PLAYER_KEYS=OFF has it (every use of that switch is in
    # those two files), so both are built and run everywhere.
    if(WIN32)
        set(_key_test_sha1 runtime/platform/win32/sha1.cpp)
    else()
        set(_key_test_sha1 runtime/platform/linux/sha1.cpp)
    endif()
    foreach(t recomparch_key_test recomparch_key_test_off)
        add_executable(${t} tools/key_test/main.cpp tools/key_test/bios.cpp runtime/install/player_bios.cpp runtime/install/player_key.cpp runtime/install/key_setup.cpp runtime/install/xex_plain.cpp
                            runtime/install/player_key_named.cpp ${_key_test_sha1})
        target_include_directories(${t} PRIVATE runtime)
        target_compile_definitions(${t} PRIVATE RECOMP_KEY_TEST)   # a made-up key's hash in the table
        if(WIN32)
            target_link_libraries(${t} PRIVATE bcrypt)
            target_compile_definitions(${t} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
        endif()
        if(MSVC_FRONTEND)
            target_compile_options(${t} PRIVATE /EHsc /std:c++latest /utf-8)
        endif()
        set_target_properties(${t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                              RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                              RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    endforeach()
    if(RECOMP_PLAYER_KEYS)
        target_compile_definitions(recomparch_key_test_off PRIVATE RECOMP_PLAYER_KEYS=0)
    endif()
    # PSP programs (runtime/install/psp_plain.h, PSP-KEYS-DESIGN.md): a plain BOOT.BIN and the player's own
    # decrypted copy work in every build. recomp_psp_decrypt is PPSSPP's decryption (libkirk, PrxDecrypter.cpp;
    # GPL, see CREDITS.md) with every built-in key removed: the values come by name from the player's key file.
    # It is built only with RECOMP_PLAYER_KEYS=ON. recomparch_psp_key_test (made-up values only) runs in both
    # builds: with OFF it checks that decryption is reported as not supported.
    if(RECOMP_PLAYER_KEYS)
        include(cmake/psp_decrypt.cmake)   # recomp_psp_decrypt (families/psp uses the same file) and recomp_aes
    endif()
    # (psp_npdrm: PSP downloaded games, JPCSP's steps with the keys removed; see runtime/install/psp_npdrm.h)
    add_executable(recomparch_psp_key_test tools/psp_key_test/main.cpp tools/psp_key_test/save_test.cpp
                   tools/psp_key_test/save_keys_test.cpp families/psp/save_keys.cpp
                   runtime/install/psp_plain.cpp runtime/install/psp_save_crypt.cpp
                   tools/psp_key_test/npdrm_test.cpp runtime/install/psp_npdrm/npdrm.cpp
                   runtime/install/player_key_named.cpp runtime/install/player_key.cpp ${_key_test_sha1})
    target_include_directories(recomparch_psp_key_test PRIVATE runtime/install runtime)
    if(RECOMP_PLAYER_KEYS)
        target_link_libraries(recomparch_psp_key_test PRIVATE recomp_psp_decrypt)
    endif()
    if(WIN32)
        target_link_libraries(recomparch_psp_key_test PRIVATE bcrypt)
        target_compile_definitions(recomparch_psp_key_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    endif()
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_psp_key_test PRIVATE /EHsc /std:c++latest /utf-8)
    endif()
    set_target_properties(recomparch_psp_key_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                             RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                             RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    # PS3 programs, downloads and locked disc images (runtime/install/ps3_plain.h, PS3-DESIGN.md section 8): a plain
    # ELF and a fake SELF work in every build; all decryption in ps3_plain.cpp/ps3_aes.h stands inside
    # RECOMP_PLAYER_KEYS. recomparch_ps3_key_test (made-up values only) and its _off twin (as a build with
    # RECOMP_PLAYER_KEYS=OFF has it: nothing decrypts) are built and run everywhere.
    foreach(t recomparch_ps3_key_test recomparch_ps3_key_test_off)
        add_executable(${t} tools/ps3_key_test/main.cpp runtime/install/ps3_plain.cpp runtime/install/player_key_named.cpp
                            runtime/install/player_key.cpp ${_key_test_sha1})
        target_include_directories(${t} PRIVATE runtime/install runtime)
        if(WIN32)
            target_link_libraries(${t} PRIVATE bcrypt)
            target_compile_definitions(${t} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
        endif()
        if(MSVC_FRONTEND)
            target_compile_options(${t} PRIVATE /EHsc /std:c++latest /utf-8)
        endif()
        set_target_properties(${t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                              RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                              RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    endforeach()
    target_compile_definitions(recomparch_ps3_key_test_off PRIVATE RECOMP_PLAYER_KEYS=0)
    # recomparch_psp_save_check KEYFILE SAVEFOLDER [GAMEKEY]: checks a real PSP save against the save code with the
    # player's own key file (tools/psp_save_check/main.cpp; prints results only). Built, not run, by CI: it needs real files.
    if(RECOMP_PLAYER_KEYS)
        add_executable(recomparch_psp_save_check tools/psp_save_check/main.cpp runtime/install/psp_save_crypt.cpp
                       runtime/install/psp_plain.cpp runtime/install/player_key_named.cpp runtime/install/player_key.cpp
                       ${_key_test_sha1})
        target_include_directories(recomparch_psp_save_check PRIVATE runtime/install runtime)
        target_link_libraries(recomparch_psp_save_check PRIVATE recomp_psp_decrypt)
        if(WIN32)
            target_link_libraries(recomparch_psp_save_check PRIVATE bcrypt)
            target_compile_definitions(recomparch_psp_save_check PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
        endif()
        if(MSVC_FRONTEND)
            target_compile_options(recomparch_psp_save_check PRIVATE /EHsc /std:c++latest /utf-8)
        endif()
        set_target_properties(recomparch_psp_save_check PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    endif()
    # PS Vita games (runtime/install/vita_plain.h, VITA-DESIGN.md 11a): the player's Vita key file plus each game's own
    # licence file (runtime/install/game_licence.h), used once at install. The steps are Vita3K's (GPL-2.0-or-later, see
    # CREDITS.md) with every key removed: runtime/install/vita_decrypt/. recomparch_vita_key_test uses made-up values,
    # licences and programs only; its _off twin is the program as RECOMP_PLAYER_KEYS=OFF builds it (nothing decrypted,
    # nothing asked for).
    foreach(t recomparch_vita_key_test recomparch_vita_key_test_off)
        set(_vita_src tools/vita_key_test/main.cpp runtime/install/vita_plain.cpp runtime/install/game_licence.cpp
                      runtime/install/player_key_named.cpp runtime/install/player_key.cpp)
        if(RECOMP_PLAYER_KEYS AND t STREQUAL "recomparch_vita_key_test")
            list(APPEND _vita_src runtime/install/vita_decrypt/vita_self_decrypt.cpp)
        endif()
        add_executable(${t} ${_vita_src})
        target_include_directories(${t} PRIVATE runtime/install runtime)
        target_compile_definitions(${t} PRIVATE RECOMP_VITA_KEY_TEST)   # (the test's own encrypter, never in the program)
        if(RECOMP_PLAYER_KEYS AND t STREQUAL "recomparch_vita_key_test")
            target_link_libraries(${t} PRIVATE recomp_aes)
        else()
            target_compile_definitions(${t} PRIVATE RECOMP_PLAYER_KEYS=0)
        endif()
        if(WIN32)
            target_compile_definitions(${t} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
        endif()
        if(MSVC_FRONTEND)
            target_compile_options(${t} PRIVATE /EHsc /std:c++latest /utf-8)
        endif()
        set_target_properties(${t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                              RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                              RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    endforeach()
    # 3DS games (runtime/install/n3ds_plain.h, N3DS-KEYS-DESIGN.md): an encrypted .cxi, card image or package is stored
    # as a plain .cxi at install with the player's 3DS key file. n3ds_crypto.cpp (AES modes over recomp_aes, and the key
    # scrambler) is built only with RECOMP_PLAYER_KEYS=ON. recomparch_n3ds_key_test (made-up values only) and its _off twin (as a build with
    # RECOMP_PLAYER_KEYS=OFF has it: nothing decrypted, the neutral refusal) are built and run everywhere.
    foreach(t recomparch_n3ds_key_test recomparch_n3ds_key_test_off)
        add_executable(${t} tools/n3ds_key_test/main.cpp runtime/install/n3ds_plain.cpp runtime/n3ds/loader/n3ds_program.cpp
                            runtime/install/player_key_named.cpp runtime/install/player_key.cpp ${_key_test_sha1})
        target_include_directories(${t} PRIVATE runtime/install runtime)
        if(WIN32)
            target_link_libraries(${t} PRIVATE bcrypt)
            target_compile_definitions(${t} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
        endif()
        if(MSVC_FRONTEND)
            target_compile_options(${t} PRIVATE /EHsc /std:c++latest /utf-8)
        endif()
        set_target_properties(${t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                              RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                              RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    endforeach()
    if(RECOMP_PLAYER_KEYS)
        target_sources(recomparch_n3ds_key_test PRIVATE runtime/install/n3ds_crypto.cpp)
        target_link_libraries(recomparch_n3ds_key_test PRIVATE recomp_aes)
        target_compile_definitions(recomparch_n3ds_key_test_off PRIVATE RECOMP_PLAYER_KEYS=0)
    endif()
    include(cmake/wiiu_keys.cmake)   # Wii U games (runtime/install/wiiu_plain.h): two tests and recomparch_wiiu_install
    if(WIN32)
        target_compile_definitions(recomp_installer PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
        target_sources(recomp_installer PRIVATE runtime/platform/win32/sha1.cpp)
        # (the Rust standard library nod is built with waits on addresses: WaitOnAddress)
        target_link_libraries(recomp_installer PUBLIC synchronization)
    else()
        target_compile_options(recomp_installer PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_sources(recomp_installer PRIVATE runtime/platform/linux/sha1.cpp)
        target_link_libraries(recomp_installer PUBLIC pthread dl m)
    endif()
    if(MSVC_FRONTEND)
        target_compile_options(recomp_installer PRIVATE /EHsc /utf-8)
        # nod's bundled C dependencies were built for the DLL C runtime (msvcrt), while this
        # project links the static one
        target_link_options(recomp_installer INTERFACE /NODEFAULTLIB:msvcrt /IGNORE:4217)
    endif()

    # recomparch_install <image>: installs game/extracted/DATA before the first build_generated.py
    add_executable(recomparch_install tools/recomparch_install/main.cpp)
    target_link_libraries(recomparch_install PRIVATE recomp_installer)
    if(WIN32)
        target_sources(recomparch_install PRIVATE data/icons/recomparch.rc)   # RecompArch's icon
    endif()
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_install PRIVATE /EHsc /utf-8)
    endif()
    set_target_properties(recomparch_install PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_rom_test: the small consoles' game files (runtime/install/rom_games.h) from file to
    # installed game, with made-up files
    add_executable(recomparch_rom_test tools/rom_test/main.cpp tools/rom_test/sets.cpp tools/rom_test/folders.cpp)
    target_link_libraries(recomparch_rom_test PRIVATE recomp_installer)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_rom_test PRIVATE /EHsc /utf-8 /std:c++latest)
    endif()
    set_target_properties(recomparch_rom_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                              RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                              RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_locked_test: encrypted games of the library consoles from the player's file to the installed game
    # (runtime/install/locked_games.h), with games, keys and licences made up in the test. (It brings its own list of library consoles,
    # so it tests all of them whichever this build makes, and the Vita module's own encrypter, which the program doesn't have.)
    add_executable(recomparch_locked_test tools/locked_test/main.cpp tools/locked_test/ps3.cpp tools/locked_test/vita.cpp
                                          tools/locked_test/wiiu.cpp tools/locked_test/n3ds.cpp tools/locked_test/psp.cpp)
    target_include_directories(recomparch_locked_test PRIVATE runtime/install)
    target_link_libraries(recomparch_locked_test PRIVATE recomp_installer)
    if(RECOMP_PLAYER_KEYS)
        target_sources(recomparch_locked_test PRIVATE runtime/install/vita_decrypt/vita_self_decrypt.cpp)
        target_compile_definitions(recomparch_locked_test PRIVATE RECOMP_VITA_KEY_TEST)
        target_link_libraries(recomparch_locked_test PRIVATE recomp_psp_decrypt recomp_aes)
    endif()
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_locked_test PRIVATE /EHsc /utf-8 /std:c++latest)
    endif()
    set_target_properties(recomparch_locked_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    include(cmake/mod_deps.cmake)   # the mod libraries: recomp_archive, recomp_json, recomp_xdelta

    # recomparch_wiimote_test: checks the real Wii Remote report decoding against made-up
    # reports, and which player each remote is, without a remote (tools/wiimote_test)
    add_executable(recomparch_wiimote_test tools/wiimote_test/main.cpp tools/wiimote_test/ports.cpp runtime/input/wiimote_report.cpp)
    target_include_directories(recomparch_wiimote_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_wiimote_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_wiimote_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_wiimote_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_wiimote_test PRIVATE ${RECOMP_STATIC_CXX})
        target_link_libraries(recomparch_wiimote_test PRIVATE pthread)
    endif()
    set_target_properties(recomparch_wiimote_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_pad_test: checks the GameCube controller status of the PAD HLE (tools/pad_test)
    add_executable(recomparch_pad_test tools/pad_test/main.cpp runtime/input/pad_status.cpp)
    target_include_directories(recomparch_pad_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_pad_test PRIVATE /EHsc /utf-8)
    endif()
    set_target_properties(recomparch_pad_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_ps2_test: checks the PlayStation 2 family's groundwork (tools/ps2_test): the main
    # processor's and the vector units' instructions and floating point, the readers of its program files
    add_executable(recomparch_ps2_test tools/ps2_test/main.cpp runtime/ps2/system.cpp tools/ps2_test/vu_test.cpp
                                       tools/ps2_test/gs_test.cpp tools/ps2_test/hw_test.cpp tools/ps2_test/card_test.cpp
                                       tools/ps2_test/module_test.cpp runtime/ps2/iop_modules.cpp runtime/ps2/iop_library.cpp runtime/ps2/spu2.cpp runtime/ps2/found_code.cpp
                                       tools/ps2_test/iop_test.cpp runtime/ps2/iop.cpp runtime/ps2/iop_disc.cpp runtime/ps2/sound.cpp runtime/ps2/memory_card.cpp runtime/ps2/gs.cpp runtime/ps2/gif.cpp
                                       tools/ps2_test/ipu_test.cpp runtime/ps2/ipu.cpp runtime/ps2/vif.cpp runtime/ps2/hardware.cpp runtime/ps2/ee_interp.cpp runtime/ps2/ee_vu.cpp runtime/ps2/vu.cpp
                                       runtime/ps2/ps2_elf.cpp)
    target_include_directories(recomparch_ps2_test PRIVATE runtime tools/ps2_test)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_ps2_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_ps2_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_features(recomparch_ps2_test PRIVATE cxx_std_20)
        target_link_options(recomparch_ps2_test PRIVATE ${RECOMP_STATIC_CXX})
        target_link_libraries(recomparch_ps2_test PRIVATE ${CMAKE_DL_LIBS})
        set_target_properties(recomparch_ps2_test PROPERTIES ENABLE_EXPORTS ON) # (compiled test programs call back into it)
    endif()
    set_target_properties(recomparch_ps2_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_config_test: checks that config.ini paths keep the program folder portable
    # (relative inside the folder, tools/config_test); also the table of consoles (runtime/consoles.h)
    # and the credits the hub shows (runtime/credits.h), and the table of settings (runtime/settings_table.h)
    # (on Windows with the program's manifest: UTF-8 as its code page, which the paths go through)
    add_executable(recomparch_config_test tools/config_test/main.cpp runtime/config.cpp runtime/family/family_settings.cpp
                                          runtime/consoles.cpp runtime/credits.cpp runtime/settings_table.cpp runtime/ui/found_games.cpp
                                          runtime/ui/game_status.cpp runtime/install/tested_games.cpp
                                          runtime/install/game_file.cpp runtime/install/library_consoles.cpp)
    target_compile_definitions(recomparch_config_test PRIVATE TEST_CREDITS_FILE="${CMAKE_SOURCE_DIR}/CREDITS.md")
    if(WIN32)
        target_sources(recomparch_config_test PRIVATE data/windows/recomparch.manifest)
    endif()
    target_include_directories(recomparch_config_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_config_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_config_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_config_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_config_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_config_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_tas_test: black-box checks of the TAS script runtime against its behaviour spec,
    # with a stand-in for the rest of the program and its own five game address names
    # (tools/tas_test/game_addr_names.inc, ahead of the build's generated one)
    add_executable(recomparch_tas_test tools/tas_test/main.cpp runtime/tas/tas.cpp)
    target_include_directories(recomparch_tas_test BEFORE PRIVATE tools/tas_test)
    target_include_directories(recomparch_tas_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_tas_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_tas_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_tas_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_tas_test PRIVATE ${RECOMP_STATIC_CXX})
        target_link_libraries(recomparch_tas_test PRIVATE pthread)
    endif()
    set_target_properties(recomparch_tas_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_gecko_test: runs the Gecko code engine on a made-up memory (tools/gecko_test)
    add_executable(recomparch_gecko_test tools/gecko_test/main.cpp runtime/gecko/gecko_engine.cpp
                                         runtime/gecko/gecko_list.cpp)
    target_include_directories(recomparch_gecko_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_gecko_test PRIVATE /EHsc /utf-8 /std:c++latest)
    else()
        target_link_options(recomparch_gecko_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_gecko_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_saturn_test: the Saturn family's parts on programs of our own (tools/saturn_test);
    # programs_aot.cpp is made by tools/scu_dsp.py from the .dsp files beside it
    add_executable(recomparch_saturn_test tools/saturn_test/main.cpp tools/saturn_test/programs_aot.cpp
                                          runtime/saturn/scu_dsp.cpp)
    target_include_directories(recomparch_saturn_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_saturn_test PRIVATE /EHsc /utf-8 /std:c++latest)
    else()
        target_link_options(recomparch_saturn_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_saturn_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_save_file_test: putting a new save in the old one's place (runtime/platform/save_file.h) while the program itself or
    # another one has it open, on a full disk, and ended at any moment (tools/save_file_test)
    add_executable(recomparch_save_file_test tools/save_file_test/main.cpp)
    target_include_directories(recomparch_save_file_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_save_file_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_save_file_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_options(recomparch_save_file_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_save_file_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_gci_test: checks the .gci memory card folder on made-up saves (tools/gci_test)
    # (with save import and export, whose restore of the old file on a failed write it checks too)
    add_executable(recomparch_gci_test tools/gci_test/main.cpp tools/gci_test/stubs.cpp runtime/hw/gci_folder.cpp
                                       runtime/save_import.cpp runtime/save_export.cpp)
    target_include_directories(recomparch_gci_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_gci_test PRIVATE /EHsc /utf-8 /std:c++latest)
    else()
        target_link_options(recomparch_gci_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_gci_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_nand_test: checks the Wii NAND folder behind /dev/fs (the host layer, Dolphin's FS
    # proxy, the boot contents: SYSCONF, setting.txt, WiiConnect24) in a temporary folder,
    # /dev/di's boot state (the data partition open) and the file names disc.cpp reports
    # (tools/nand_test)
    add_executable(recomparch_nand_test tools/nand_test/main.cpp runtime/ios/nand_host.cpp runtime/ios/fs_common.cpp
                                        runtime/ios/fs_proxy.cpp runtime/ios/fs_files.cpp runtime/ios/device.cpp
                                        runtime/ios/version_info.cpp runtime/ios/sysconf.cpp
                                        runtime/ios/settings_handler.cpp runtime/ios/nand_init.cpp
                                        runtime/ios/di.cpp runtime/ios/disc.cpp)
    target_include_directories(recomparch_nand_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_nand_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_nand_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_nand_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_nand_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_nand_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_ios_test: checks the IOS request framework (fd table, buffer checks, an IOS
    # reload), /dev/es's views and title lists, STM's event hook across a reload and the DI reply
    # timing, with a made-up scheduler, IPC and guest memory (tools/ios_test)
    add_executable(recomparch_ios_test tools/ios_test/main.cpp runtime/ios/ios.cpp runtime/ios/es.cpp
                                       runtime/ios/stm.cpp runtime/ios/di.cpp runtime/ios/di_backend.cpp
                                       runtime/ios/device.cpp runtime/ios/fs_proxy.cpp runtime/ios/fs_common.cpp
                                       runtime/ios/fs_files.cpp runtime/ios/nand_host.cpp
                                       runtime/ios/version_info.cpp runtime/ios/dev_sdio.cpp)
    target_include_directories(recomparch_ios_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_ios_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_ios_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_ios_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_ios_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_ios_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_figures_test: a player's own figure files on the emulated Skylanders portal and
    # Disney Infinity base, with made-up files, and the choice of a real one (tools/figures_test)
    add_executable(recomparch_figures_test tools/figures_test/main.cpp tools/figures_test/made_up_libusb.cpp
                                           runtime/ios/usb/figures.cpp runtime/ios/usb/libusb_device.cpp
                                           runtime/ios/usb/libusb_utils.cpp
                                           runtime/ios/usb/real_portal.cpp
                                           runtime/ios/usb/usb_utils.cpp
                                           runtime/ios/usb/figure_names.cpp
                                           runtime/ios/usb/figure_file.cpp runtime/ios/usb/usb_common.cpp
                                           runtime/ios/usb/emulated/skylander.cpp
                                           runtime/ios/usb/emulated/skylander_figure.cpp
                                           runtime/ios/usb/emulated/infinity.cpp)
    # (libusb's header only: its functions are the test's own; cmake/libusb.cmake, read further down)
    target_include_directories(recomparch_figures_test PRIVATE runtime $<TARGET_PROPERTY:usb,INTERFACE_INCLUDE_DIRECTORIES>)
    target_compile_definitions(recomparch_figures_test PRIVATE __LIBUSB__)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_figures_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_figures_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_figures_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_figures_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    if(WIN32)
        target_link_libraries(recomparch_figures_test PRIVATE cfgmgr32)   # (USB device names: usb_utils.cpp)
    endif()
    set_target_properties(recomparch_figures_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_kernel_test: checks the guest kernel's parts that run on their own: GuestFormat
    # (the guest printf), the scheduler's event order and timer-thread decisions, the OS
    # overrides' checks and the hang watchdog's verdict, with made-up guest memory and clock
    # (tools/kernel_test)
    add_executable(recomparch_kernel_test tools/kernel_test/main.cpp tools/kernel_test/guest_format_test.cpp
                                          tools/kernel_test/scheduler_test.cpp tools/kernel_test/hle_os_test.cpp
                                          tools/kernel_test/watchdog_test.cpp
                                          runtime/kernel/hle_os.cpp runtime/kernel/scheduler.cpp)
    target_include_directories(recomparch_kernel_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        # /EHs /EHc- (undoing the default /EHsc's "c"): the tests catch the fatal-error exception
        # thrown through the overrides, which are extern "C"; with "c" the compiler takes those
        # to never throw and drops the test's handler
        target_compile_options(recomparch_kernel_test PRIVATE /EHs /EHc- /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_kernel_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_kernel_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_kernel_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_kernel_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_film_test: films (runtime/cafe/cafe_film_decoder.h) by the system's decoder, with streams made on the spot
    add_executable(recomparch_film_test tools/film_test/main.cpp runtime/cafe/cafe_film_decoder.cpp ${RECOMP_FILM_CODEC})
    target_include_directories(recomparch_film_test PRIVATE runtime)
    target_link_libraries(recomparch_film_test PRIVATE ${RECOMP_FILM_CODEC_LIBS})
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_film_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_film_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_film_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_film_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_film_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_cafe_test: checks how a Wii U game's threads are run on three cores (runtime/cafe,
    # runtime/kernel/core_pace.h) on a quiet and on a busy PC, with threads and guest memory of its
    # own (tools/cafe_test). CAFE_CHECKS: Cemu's debug assertions in the files that come from it
    file(GLOB_RECURSE RECOMP_CAFE_SOURCES CONFIGURE_DEPENDS runtime/cafe/*.cpp)
    list(FILTER RECOMP_CAFE_SOURCES EXCLUDE REGEX "/runtime/cafe/(cemu/|cafe_(family|library|graphics|vk_picture|shader_cache|surfaces|tiles|sound_libs)[.]cpp$)")
    if(WIN32)
        set(RECOMP_CAFE_FIBER runtime/platform/win32/fiber.cpp runtime/platform/win32/stack_reserve.cpp)
    else()
        set(RECOMP_CAFE_FIBER runtime/platform/linux/fiber.cpp)
    endif()
    find_package(Threads REQUIRED)
    file(GLOB RECOMP_CAFE_INTERPRETER CONFIGURE_DEPENDS runtime/cpu/interp/*.cpp)
    add_executable(recomparch_cafe_test tools/cafe_test/main.cpp ${RECOMP_CAFE_SOURCES}
                                        ${RECOMP_CAFE_INTERPRETER} ${RECOMP_CAFE_FIBER} ${RECOMP_FILM_CODEC})
    target_include_directories(recomparch_cafe_test PRIVATE runtime)
    target_link_libraries(recomparch_cafe_test PRIVATE ${RECOMP_FILM_CODEC_LIBS})
    target_compile_definitions(recomparch_cafe_test PRIVATE CAFE_CHECKS CAFE_NO_GRAPHICS)
    # (Cemu writes the console's magic numbers as 'tHrD')
    target_compile_options(recomparch_cafe_test PRIVATE -Wno-multichar -Wno-invalid-offsetof)
    target_link_libraries(recomparch_cafe_test PRIVATE Threads::Threads)
    add_dependencies(recomparch_cafe_test recomp_zlib)          # (cafe_zlib.cpp; cmake/mod_deps.cmake)
    target_include_directories(recomparch_cafe_test PRIVATE ${RECOMP_DEPS_INSTALL}/include)
    target_link_libraries(recomparch_cafe_test PRIVATE ${RECOMP_ZLIB_LIB})
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_cafe_test PRIVATE /EHsc /utf-8 /std:c++latest /FI${CMAKE_SOURCE_DIR}/runtime/cpu/host_fma.h)
        target_compile_definitions(recomparch_cafe_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        # (SHELL: CMake drops the second of two equal options otherwise)
        target_compile_options(recomparch_cafe_test PRIVATE "SHELL:-include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h"
                                                            "SHELL:-include ${CMAKE_SOURCE_DIR}/runtime/cpu/host_fma.h")
        target_link_options(recomparch_cafe_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_cafe_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_hw_test: drives the hardware register blocks (DSP, AI, VI, EXI, Hollywood, PI/MI
    # and the register dispatcher, SI) through register sequences, with a made-up scheduler and
    # guest memory (tools/hw_test)
    add_executable(recomparch_hw_test tools/hw_test/main.cpp runtime/hw/dsp.cpp runtime/hw/vi.cpp
                                      runtime/hw/exi.cpp runtime/hw/hollywood.cpp runtime/hw/mmio.cpp
                                      runtime/hw/si.cpp runtime/hw/gci_folder.cpp runtime/input/pad_status.cpp
                                      runtime/cpu/code_shape.cpp)
    target_include_directories(recomparch_hw_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_hw_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_hw_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_hw_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_hw_test PRIVATE ${RECOMP_STATIC_CXX})
        target_link_libraries(recomparch_hw_test PRIVATE pthread)
    endif()
    set_target_properties(recomparch_hw_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                               RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                               RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_n3ds_test: the start of the Nintendo 3DS family (runtime/n3ds): the ARM11's own
    # instructions and the game file loader, on made-up files (tools/n3ds_test). Nothing in
    # RecompArch uses runtime/n3ds yet
    add_executable(recomparch_n3ds_test tools/n3ds_test/main.cpp tools/n3ds_test/cpu_test.cpp tools/n3ds_test/loader_test.cpp
                                        tools/n3ds_test/rules_test.cpp runtime/arm/arm_functions.cpp
                                        runtime/arm/arm_vfp.cpp runtime/n3ds/cpu/arm11_execute.cpp
                                        runtime/n3ds/loader/n3ds_program.cpp)
    target_include_directories(recomparch_n3ds_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_n3ds_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_n3ds_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_options(recomparch_n3ds_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_n3ds_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_n3ds_unpack: takes a 3DS game file apart for the recompiler (tools/n3ds/recompile.py)
    add_executable(recomparch_n3ds_unpack tools/n3ds_unpack/main.cpp runtime/n3ds/loader/n3ds_program.cpp)
    target_include_directories(recomparch_n3ds_unpack PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_n3ds_unpack PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_n3ds_unpack PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_options(recomparch_n3ds_unpack PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_n3ds_unpack PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_steam_test: checks "Add to Steam" (Steam's shortcuts.vdf) on made-up Steam
    # folders (tools/steam_test)
    add_executable(recomparch_steam_test tools/steam_test/main.cpp runtime/steam_shortcuts.cpp)
    target_include_directories(recomparch_steam_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_steam_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_link_libraries(recomparch_steam_test PRIVATE advapi32)
    else()
        target_link_options(recomparch_steam_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_steam_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_app_rename_test: checks that a renamed program takes over what its old name
    # left (data folder, log, crash markers) on made-up folders (tools/app_rename_test)
    add_executable(recomparch_app_rename_test tools/app_rename_test/main.cpp runtime/app_rename.cpp)
    target_include_directories(recomparch_app_rename_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_app_rename_test PRIVATE /EHsc /utf-8 /std:c++latest)
    else()
        target_link_options(recomparch_app_rename_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_app_rename_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                       RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                       RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_child_test: the priority of the programs the hub starts, a build below normal and a
    # game as usual, through the real platform code, starting itself as the child (tools/child_test)
    if(WIN32)
        add_executable(recomparch_child_test tools/child_test/main.cpp runtime/platform/win32/platform.cpp)
        target_link_libraries(recomparch_child_test PRIVATE winmm user32 gdi32 shell32 ole32 advapi32)
    else()
        add_executable(recomparch_child_test tools/child_test/main.cpp runtime/platform/linux/platform.cpp runtime/app_rename.cpp)
        target_include_directories(recomparch_child_test PRIVATE ${CMAKE_BINARY_DIR}/game)   # (app_info.h)
        target_link_libraries(recomparch_child_test PRIVATE SDL3::SDL3 pthread)
    endif()
    target_include_directories(recomparch_child_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_child_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_child_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_child_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_child_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_child_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_rom_build_test: what the hub says about a small console's compiled game: not built, damaged, of another
    # version, up to date (runtime/cpu/rom_build.h, tools/rom_build_test)
    add_executable(recomparch_rom_build_test tools/rom_build_test/main.cpp runtime/cpu/rom_build.cpp)
    target_include_directories(recomparch_rom_build_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_rom_build_test PRIVATE /EHsc /utf-8 /std:c++latest)
    else()
        target_link_options(recomparch_rom_build_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    target_link_libraries(recomparch_rom_build_test PRIVATE ${CMAKE_DL_LIBS})
    set_target_properties(recomparch_rom_build_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                      RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                      RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_gamedll_test: the stamp reader the load check and "Build all" read a game
    # library's variant with (fma3 or plain), on made-up files, and the program's fused
    # multiply-add (on Windows also with the C library's software fma forced) (tools/gamedll_test)
    add_executable(recomparch_gamedll_test tools/gamedll_test/main.cpp runtime/cpu/game_dll_stamp.cpp)
    target_include_directories(recomparch_gamedll_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_gamedll_test PRIVATE /EHsc /utf-8 /std:c++latest)
    else()
        target_link_options(recomparch_gamedll_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_gamedll_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    if(WIN32)
        # recomparch_gamedll_probe.dll: a valid library whose DllMain writes down the loading thread's
        # error mode; the test loads it quietly and checks the mode (tools/gamedll_test/mode_probe.cpp).
        # Only for the test: tools/package.ps1 copies named libraries, never this one.
        add_library(recomparch_gamedll_probe SHARED tools/gamedll_test/mode_probe.cpp)
        if(NOT MSVC_FRONTEND)
            target_link_options(recomparch_gamedll_probe PRIVATE ${RECOMP_STATIC_CXX})
        endif()
        set_target_properties(recomparch_gamedll_probe PROPERTIES PREFIX ""
                                                       RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                       RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                       RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
        add_dependencies(recomparch_gamedll_test recomparch_gamedll_probe)
    endif()
    # recomparch_gamedll_swap1 and 2: one library built as two versions, for the test's rebuild (the
    # second takes the first one's place while that is loaded; tools/gamedll_test/swap_probe.cpp)
    foreach(version 1 2)
        set(probe recomparch_gamedll_swap${version})
        add_library(${probe} SHARED tools/gamedll_test/swap_probe.cpp)
        target_compile_definitions(${probe} PRIVATE SWAP_VERSION=${version})
        set_target_properties(${probe} PROPERTIES PREFIX "" SUFFIX ".lib${version}"
                              RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR} LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                              RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                              RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
        add_dependencies(recomparch_gamedll_test ${probe})
    endforeach()
    target_link_libraries(recomparch_gamedll_test PRIVATE ${CMAKE_DL_LIBS})

    # recomparch_gb_test: recompiled Game Boy code (tools/gameboy, runtime/gameboy) against SameBoy's
    # interpreter, compared after every instruction, on programs made here (tools/gb_test)
    include(cmake/sameboy.cmake)
    find_package(Python3 3.10 COMPONENTS Interpreter)
    if(Python3_FOUND)
        set(GB_TEST_DIR ${CMAKE_BINARY_DIR}/gb_test)
        set(RECOMP_GB_TEST_ROMS "" CACHE PATH "recomparch_gb_test: a folder with other free test programs, instead of the ones made here")
        execute_process(COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/gb_test/make_tests.py --out ${GB_TEST_DIR}
                        --roms=${RECOMP_GB_TEST_ROMS} COMMAND_ERROR_IS_FATAL ANY)
        file(GLOB GB_TEST_CODE ${GB_TEST_DIR}/code/*.c)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS tools/gb_test/make_tests.py
                     tools/gameboy/gb_recomp.py tools/gameboy/sm83.py)
        add_executable(recomparch_gb_test tools/gb_test/main.c runtime/gameboy/gb_exec.c runtime/gameboy/gb_start.c
                                          runtime/retro/retro_code.c ${GB_TEST_CODE})
        target_include_directories(recomparch_gb_test PRIVATE tools/gb_test)
        target_compile_definitions(recomparch_gb_test PRIVATE GB_TEST_ROMS="${GB_TEST_DIR}/roms")
        target_link_libraries(recomparch_gb_test PRIVATE recomp_sameboy_core)
        target_compile_options(recomparch_gb_test PRIVATE -w)
        # recomparch_gb_family_test: the Game Boy family driven by a made-up hub (tools/gb_test)
        add_executable(recomparch_gb_family_test tools/gb_test/family_main.cpp)
        # recomparch_retro_test: the kit the small consoles share (runtime/retro), by itself
        add_executable(recomparch_retro_test tools/retro_test/main.cpp runtime/retro/retro_code.c)
        target_link_libraries(recomparch_gb_family_test PRIVATE recomp_gameboy recomp_sameboy_core)
        # recomparch_save_rest_test: the same kit on a made-up console that is stopped, reset or ended in the middle of a save
        add_executable(recomparch_save_rest_test tools/save_rest_test/main.cpp)
        target_link_libraries(recomparch_save_rest_test PRIVATE recomp_retro)
        foreach(t recomparch_gb_family_test recomparch_retro_test recomparch_save_rest_test)
            target_include_directories(${t} PRIVATE runtime)
            if(MSVC_FRONTEND)
                target_compile_options(${t} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/EHsc /utf-8 /std:c++latest>)
            else()
                target_link_options(${t} PRIVATE ${RECOMP_STATIC_CXX})
                target_link_libraries(${t} PRIVATE pthread dl)
            endif()
        endforeach()
        set_target_properties(recomparch_gb_test recomparch_gb_family_test recomparch_retro_test recomparch_save_rest_test PROPERTIES
                              RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                              RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                              RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    endif()

    # recomparch_ps1_family_test: the PlayStation family (runtime/ps1) driven by a made-up hub, with our own game
    # (tools/tests/ps1/game.c, compiled in programs.zip beside it)
    include(cmake/beetle-psx.cmake)
    set(PS1_TEST_DIR ${CMAKE_BINARY_DIR}/ps1_test)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS tools/tests/ps1/programs.zip)
    file(ARCHIVE_EXTRACT INPUT ${CMAKE_SOURCE_DIR}/tools/tests/ps1/programs.zip DESTINATION ${PS1_TEST_DIR} PATTERNS "game-O2" "irqpad-O2")
    add_executable(recomparch_ps1_family_test tools/ps1_test/family_main.cpp)
    target_include_directories(recomparch_ps1_family_test PRIVATE runtime)
    target_compile_definitions(recomparch_ps1_family_test PRIVATE PS1_TEST_PROGRAM="${PS1_TEST_DIR}/game-O2" PS1_TEST_HANDLER="${PS1_TEST_DIR}/irqpad-O2")
    target_link_libraries(recomparch_ps1_family_test PRIVATE recomp_ps1)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_ps1_family_test PRIVATE /EHsc /utf-8 /std:c++latest)
    else()
        target_link_options(recomparch_ps1_family_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_ps1_family_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_v810_test: the Virtual Boy's processor (tools/v810, runtime/v810): arithmetic,
    # exceptions, and recompiled code against the interpreter on programs made here
    # (tools/v810_test); then the whole console (runtime/retro_vb) on four programs of our own
    # (tools/vb_test). Interpreter, programs and recompiled code are written out by Python at build time.
    find_package(Python3 3.10 COMPONENTS Interpreter)
    if(Python3_FOUND)
        set(V810_GEN ${CMAKE_BINARY_DIR}/v810)
        file(MAKE_DIRECTORY ${V810_GEN})
        set(V810_TOOLS ${CMAKE_SOURCE_DIR}/tools/v810/isa.py ${CMAKE_SOURCE_DIR}/tools/v810/semantics.py)
        add_custom_command(OUTPUT ${V810_GEN}/v810_interp.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/v810/gen_interp.py ${V810_GEN}/v810_interp.inc
            DEPENDS ${V810_TOOLS} ${CMAKE_SOURCE_DIR}/tools/v810/gen_interp.py VERBATIM)
        add_custom_command(OUTPUT ${V810_GEN}/v810_programs.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/v810_test/make_tests.py ${V810_GEN}/v810_programs.inc
            DEPENDS ${V810_TOOLS} ${CMAKE_SOURCE_DIR}/tools/v810/emit_blocks.py ${CMAKE_SOURCE_DIR}/tools/v810/flow.py
                    ${CMAKE_SOURCE_DIR}/tools/v810_test/make_tests.py VERBATIM)
        add_custom_command(OUTPUT ${V810_GEN}/vb_programs.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/vb_test/make_programs.py ${V810_GEN}/vb_programs.inc
            DEPENDS ${V810_TOOLS} ${CMAKE_SOURCE_DIR}/tools/v810/emit_blocks.py ${CMAKE_SOURCE_DIR}/tools/v810/flow.py
                    ${CMAKE_SOURCE_DIR}/tools/vb_test/asm.py ${CMAKE_SOURCE_DIR}/tools/vb_test/programs.py
                    ${CMAKE_SOURCE_DIR}/tools/vb_test/make_programs.py VERBATIM)
        add_executable(recomparch_v810_test tools/v810_test/main.cpp ${V810_GEN}/v810_interp.inc
                       ${V810_GEN}/v810_programs.inc tools/vb_test/vb_test.cpp ${V810_GEN}/vb_programs.inc
                       runtime/retro_vb/vb_console.cpp runtime/retro_vb/vb_vip.cpp runtime/retro_vb/vb_vsu.cpp
                       runtime/retro_vb/vb_timer.cpp runtime/retro_vb/vb_pad.cpp runtime/retro_vb/vb_picture.cpp
                       runtime/retro_vb/blip/Blip_Buffer.cpp)
        target_include_directories(recomparch_v810_test PRIVATE runtime tools/v810_test ${V810_GEN})
        if(MSVC_FRONTEND)
            target_compile_options(recomparch_v810_test PRIVATE /EHsc /utf-8 /std:c++latest)
            target_compile_definitions(recomparch_v810_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        else()
            target_link_options(recomparch_v810_test PRIVATE ${RECOMP_STATIC_CXX})
        endif()
        set_target_properties(recomparch_v810_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    endif()

    # recomparch_m68k_test: the 68000 of the Genesis and the Saturn's sound side (tools/m68k, runtime/m68k):
    # arithmetic, and recompiled code against the interpreter, access by access, on programs made
    # here (tools/m68k_test). Both are written out by Python at build time.
    find_package(Python3 3.10 COMPONENTS Interpreter)
    if(Python3_FOUND)
        set(M68K_GEN ${CMAKE_BINARY_DIR}/m68k)
        file(MAKE_DIRECTORY ${M68K_GEN})
        set(M68K_TOOLS ${CMAKE_SOURCE_DIR}/tools/m68k/isa.py ${CMAKE_SOURCE_DIR}/tools/m68k/semantics.py)
        add_custom_command(OUTPUT ${M68K_GEN}/m68k_interp.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/m68k/gen_interp.py ${M68K_GEN}/m68k_interp.inc
            DEPENDS ${M68K_TOOLS} ${CMAKE_SOURCE_DIR}/tools/m68k/gen_interp.py VERBATIM)
        add_custom_command(OUTPUT ${M68K_GEN}/m68k_programs.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/m68k_test/make_tests.py ${M68K_GEN}/m68k_programs.inc
            DEPENDS ${M68K_TOOLS} ${CMAKE_SOURCE_DIR}/tools/m68k/emit_blocks.py ${CMAKE_SOURCE_DIR}/tools/m68k/flow.py
                    ${CMAKE_SOURCE_DIR}/tools/m68k_test/make_tests.py VERBATIM)
        add_executable(recomparch_m68k_test tools/m68k_test/main.cpp ${M68K_GEN}/m68k_interp.inc
                       ${M68K_GEN}/m68k_programs.inc)
        target_include_directories(recomparch_m68k_test PRIVATE runtime tools/m68k_test ${M68K_GEN})
        if(MSVC_FRONTEND)
            target_compile_options(recomparch_m68k_test PRIVATE /EHsc /utf-8 /std:c++latest)
            target_compile_definitions(recomparch_m68k_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        else()
            target_link_options(recomparch_m68k_test PRIVATE ${RECOMP_STATIC_CXX})
        endif()
        set_target_properties(recomparch_m68k_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    endif()

    # recomparch_z80_test: the Z80 of the Genesis, Master System and Game Gear (tools/z80, tools/cpu8,
    # runtime/z80), checked the way recomparch_m68k_test checks the 68000 (tools/z80_test)
    if(Python3_FOUND)
        set(Z80_GEN ${CMAKE_BINARY_DIR}/z80)
        file(MAKE_DIRECTORY ${Z80_GEN})
        set(Z80_TOOLS ${CMAKE_SOURCE_DIR}/tools/z80/isa.py ${CMAKE_SOURCE_DIR}/tools/z80/semantics.py)
        add_custom_command(OUTPUT ${Z80_GEN}/z80_interp.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/z80/gen_interp.py ${Z80_GEN}/z80_interp.inc
            DEPENDS ${Z80_TOOLS} ${CMAKE_SOURCE_DIR}/tools/z80/gen_interp.py VERBATIM)
        add_custom_command(OUTPUT ${Z80_GEN}/z80_programs.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/z80_test/make_tests.py ${Z80_GEN}/z80_programs.inc
            DEPENDS ${Z80_TOOLS} ${CMAKE_SOURCE_DIR}/tools/z80/emit_blocks.py ${CMAKE_SOURCE_DIR}/tools/z80/flow.py
                    ${CMAKE_SOURCE_DIR}/tools/cpu8/blocks.py ${CMAKE_SOURCE_DIR}/tools/z80_test/make_tests.py VERBATIM)
        add_executable(recomparch_z80_test tools/z80_test/main.cpp ${Z80_GEN}/z80_interp.inc
                       ${Z80_GEN}/z80_programs.inc)
        target_include_directories(recomparch_z80_test PRIVATE runtime tools/z80_test ${Z80_GEN})
        if(MSVC_FRONTEND)
            target_compile_options(recomparch_z80_test PRIVATE /EHsc /utf-8 /std:c++latest)
            target_compile_definitions(recomparch_z80_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        else()
            target_link_options(recomparch_z80_test PRIVATE ${RECOMP_STATIC_CXX})
        endif()
        set_target_properties(recomparch_z80_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    endif()

    # recomparch_spc700_test, recomparch_w65816_test: the SNES's sound and main processors (tools/spc700,
    # tools/w65816, tools/cpu8 and their runtime/ folders), checked the same way
    if(Python3_FOUND)
        foreach(cpu spc700 w65816)
            set(CPU_GEN ${CMAKE_BINARY_DIR}/${cpu})
            file(MAKE_DIRECTORY ${CPU_GEN})
            set(CPU_TOOLS ${CMAKE_SOURCE_DIR}/tools/${cpu}/isa.py ${CMAKE_SOURCE_DIR}/tools/${cpu}/semantics.py
                          ${CMAKE_SOURCE_DIR}/tools/cpu8/text.py)
            add_custom_command(OUTPUT ${CPU_GEN}/${cpu}_interp.inc
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/${cpu}/gen_interp.py ${CPU_GEN}/${cpu}_interp.inc
                DEPENDS ${CPU_TOOLS} ${CMAKE_SOURCE_DIR}/tools/${cpu}/gen_interp.py VERBATIM)
            add_custom_command(OUTPUT ${CPU_GEN}/${cpu}_programs.inc
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/${cpu}_test/make_tests.py ${CPU_GEN}/${cpu}_programs.inc
                DEPENDS ${CPU_TOOLS} ${CMAKE_SOURCE_DIR}/tools/${cpu}/emit_blocks.py ${CMAKE_SOURCE_DIR}/tools/${cpu}/flow.py
                        ${CMAKE_SOURCE_DIR}/tools/cpu8/blocks.py ${CMAKE_SOURCE_DIR}/tools/${cpu}_test/make_tests.py VERBATIM)
            add_executable(recomparch_${cpu}_test tools/${cpu}_test/main.cpp ${CPU_GEN}/${cpu}_interp.inc
                           ${CPU_GEN}/${cpu}_programs.inc)
            target_include_directories(recomparch_${cpu}_test PRIVATE runtime tools tools/${cpu}_test ${CPU_GEN})
            if(MSVC_FRONTEND)
                target_compile_options(recomparch_${cpu}_test PRIVATE /EHsc /utf-8 /std:c++latest)
                target_compile_definitions(recomparch_${cpu}_test PRIVATE _CRT_SECURE_NO_WARNINGS)
            else()
                target_link_options(recomparch_${cpu}_test PRIVATE ${RECOMP_STATIC_CXX})
            endif()
            set_target_properties(recomparch_${cpu}_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                         RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                         RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
        endforeach()
    endif()

    # recomparch_snes_test: the SNES's cartridges (runtime/snes), against what the recompiler's reader says (tools/snes)
    if(Python3_FOUND)
        set(SNES_GEN ${CMAKE_BINARY_DIR}/snes)
        file(MAKE_DIRECTORY ${SNES_GEN})
        add_custom_command(OUTPUT ${SNES_GEN}/snes_recipes.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/snes_test/make_tests.py ${SNES_GEN}/snes_recipes.inc
            DEPENDS ${CMAKE_SOURCE_DIR}/tools/snes_test/make_tests.py ${CMAKE_SOURCE_DIR}/tools/snes/cartridge.py VERBATIM)
        add_executable(recomparch_snes_test tools/snes_test/main.cpp runtime/snes/snes_cartridge.c runtime/snes/snes_smooth.c
                       runtime/snes/smooth4.c ${SNES_GEN}/snes_recipes.inc)
        target_include_directories(recomparch_snes_test PRIVATE runtime ${SNES_GEN})
        if(MSVC_FRONTEND)
            target_compile_options(recomparch_snes_test PRIVATE /EHsc /utf-8)
        else()
            target_link_options(recomparch_snes_test PRIVATE ${RECOMP_STATIC_CXX})
        endif()
        set_target_properties(recomparch_snes_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    endif()

    # recomparch_snes_machine_test: a whole SNES (runtime/retro_mesen) with programs of our own
    if(Python3_FOUND)
        include(cmake/mesen.cmake)
    endif()
    # retro_mesen is missing when MesenCE's files couldn't be fetched (cmake/mesen.cmake warned): the test is left out
    if(Python3_FOUND AND TARGET retro_mesen)
        file(GLOB SNES_PARTS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tools/snes/*.py ${CMAKE_SOURCE_DIR}/tools/cpu8/*.py
             ${CMAKE_SOURCE_DIR}/tools/w65816/*.py ${CMAKE_SOURCE_DIR}/tools/spc700/*.py ${CMAKE_SOURCE_DIR}/tools/gsu/*.py)
        add_custom_command(OUTPUT ${SNES_GEN}/machine_programs.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/snes_test/make_machine.py ${SNES_GEN}/machine_programs.inc
            DEPENDS ${CMAKE_SOURCE_DIR}/tools/snes_test/make_machine.py ${SNES_PARTS} VERBATIM)
        add_executable(recomparch_snes_machine_test tools/snes_test/machine_test.cpp ${SNES_GEN}/machine_programs.inc)
        target_include_directories(recomparch_snes_machine_test PRIVATE runtime ${SNES_GEN})
        set_target_properties(recomparch_snes_machine_test PROPERTIES CXX_STANDARD 20)
        target_link_libraries(recomparch_snes_machine_test PRIVATE retro_mesen)
        if(MSVC_FRONTEND)
            target_compile_options(recomparch_snes_machine_test PRIVATE /EHsc /utf-8)
            target_compile_definitions(recomparch_snes_machine_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        else()
            target_link_options(recomparch_snes_machine_test PRIVATE ${RECOMP_STATIC_CXX})
        endif()
        set_target_properties(recomparch_snes_machine_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    endif()

    # recomparch_smooth4_test: the SNES sound chip's smoothing (runtime/snes/smooth4.c), against its formula
    add_executable(recomparch_smooth4_test tools/snes_test/smooth4_test.c runtime/snes/smooth4.c)
    target_include_directories(recomparch_smooth4_test PRIVATE runtime/snes)
    if(NOT MSVC_FRONTEND)
        target_link_libraries(recomparch_smooth4_test PRIVATE m)
    endif()
    set_target_properties(recomparch_smooth4_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_snes_boot_test: how a SNES game sends its first sound program (runtime/snes/snes_boot.c)
    add_executable(recomparch_snes_boot_test tools/snes_test/snes_boot_test.c runtime/snes/snes_boot.c)
    target_include_directories(recomparch_snes_boot_test PRIVATE runtime/snes)
    set_target_properties(recomparch_snes_boot_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_sega_test: the Genesis (runtime/retro_sega) with a test program of its own, interpreted,
    # recompiled, saved and loaded (tools/sega_test)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)   # (its processors are written out by Python)
    include(cmake/blastem.cmake)
    set(SEGA_GEN ${CMAKE_BINARY_DIR}/sega_test)
    file(MAKE_DIRECTORY ${SEGA_GEN})
    add_custom_command(OUTPUT ${SEGA_GEN}/game.inc ${SEGA_GEN}/genesis_rom.inc
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/sega_test/make_code.py
                ${CMAKE_SOURCE_DIR}/tools/sega_test/genesis.bin ${SEGA_GEN}/game.inc ${SEGA_GEN}/genesis_rom.inc
        DEPENDS ${M68K_TOOLS} ${Z80_TOOLS} ${CMAKE_SOURCE_DIR}/tools/m68k/emit_blocks.py
                ${CMAKE_SOURCE_DIR}/tools/m68k/flow.py ${CMAKE_SOURCE_DIR}/tools/z80/emit_blocks.py
                ${CMAKE_SOURCE_DIR}/tools/z80/flow.py ${CMAKE_SOURCE_DIR}/tools/cpu8/blocks.py
                ${CMAKE_SOURCE_DIR}/tools/sega_test/make_code.py ${CMAKE_SOURCE_DIR}/tools/sega_test/genesis.bin
        VERBATIM)
    add_executable(recomparch_sega_test tools/sega_test/main.c tools/sega_test/code.c tools/sega_test/probes.c
                   ${SEGA_GEN}/game.inc ${SEGA_GEN}/genesis_rom.inc)
    target_include_directories(recomparch_sega_test PRIVATE tools/sega_test ${SEGA_GEN})
    target_link_libraries(recomparch_sega_test PRIVATE retro_sega)
    set_target_properties(recomparch_sega_test PROPERTIES C_STANDARD 11 C_EXTENSIONS ON
                                                 RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                 RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    if(MSVC_FRONTEND)
        target_compile_definitions(recomparch_sega_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(recomparch_sega_test PRIVATE m)
    endif()
    # recomparch_md_family_test: the Genesis family driven by a made-up hub, with the same program
    add_executable(recomparch_md_family_test tools/sega_test/family_main.cpp ${SEGA_GEN}/genesis_rom.inc)
    target_include_directories(recomparch_md_family_test PRIVATE runtime ${SEGA_GEN})
    target_link_libraries(recomparch_md_family_test PRIVATE recomp_genesis)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_md_family_test PRIVATE /EHsc /utf-8 /std:c++latest)
    else()
        target_link_options(recomparch_md_family_test PRIVATE ${RECOMP_STATIC_CXX})
        target_link_libraries(recomparch_md_family_test PRIVATE m pthread dl)
    endif()
    set_target_properties(recomparch_md_family_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                      RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                      RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    # recomparch_md_test_library: a game library without code that names whatever game file the family
    # test tells it, so the test sees which libraries the family uses (tools/sega_test/test_library.c)
    add_library(recomparch_md_test_library MODULE tools/sega_test/test_library.c)
    target_include_directories(recomparch_md_test_library PRIVATE runtime)
    set_target_properties(recomparch_md_test_library PROPERTIES C_VISIBILITY_PRESET hidden PREFIX ""
                                                      LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                      LIBRARY_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                      LIBRARY_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    add_dependencies(recomparch_md_family_test recomparch_md_test_library)
    target_compile_definitions(recomparch_md_family_test PRIVATE MD_TEST_LIBRARY="$<TARGET_FILE:recomparch_md_test_library>")

    # recomparch_m6502_test, recomparch_nes_test: the NES's 6502 (tools/m6502, runtime/m6502), checked as
    # recomparch_z80_test checks the Z80, and its cartridges: reading .nes files, recompiled code from
    # switched banks (tools/nes, runtime/nes)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)   # (the hub's NES has its processor written out by Python)
    if(Python3_FOUND)
        set(M6502_GEN ${CMAKE_BINARY_DIR}/m6502)
        file(MAKE_DIRECTORY ${M6502_GEN})
        set(M6502_TOOLS ${CMAKE_SOURCE_DIR}/tools/m6502/isa.py ${CMAKE_SOURCE_DIR}/tools/m6502/semantics.py)
        set(M6502_EMIT ${M6502_TOOLS} ${CMAKE_SOURCE_DIR}/tools/m6502/emit_blocks.py ${CMAKE_SOURCE_DIR}/tools/m6502/flow.py
                       ${CMAKE_SOURCE_DIR}/tools/cpu8/blocks.py)
        add_custom_command(OUTPUT ${M6502_GEN}/m6502_interp.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/m6502/gen_interp.py ${M6502_GEN}/m6502_interp.inc
            DEPENDS ${M6502_TOOLS} ${CMAKE_SOURCE_DIR}/tools/m6502/gen_interp.py VERBATIM)
        add_custom_command(OUTPUT ${M6502_GEN}/m6502_programs.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/m6502_test/make_tests.py ${M6502_GEN}/m6502_programs.inc
            DEPENDS ${M6502_EMIT} ${CMAKE_SOURCE_DIR}/tools/m6502_test/make_tests.py VERBATIM)
        add_custom_command(OUTPUT ${M6502_GEN}/nes_tests.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/nes_test/make_tests.py ${M6502_GEN}/nes_tests.inc
            DEPENDS ${M6502_EMIT} ${CMAKE_SOURCE_DIR}/tools/nes/nes_file.py ${CMAKE_SOURCE_DIR}/tools/nes/cartridge.py
                    ${CMAKE_SOURCE_DIR}/tools/nes_test/make_tests.py VERBATIM)
        add_custom_target(recomparch_m6502_interp DEPENDS ${M6502_GEN}/m6502_interp.inc) # made once, for both
        add_executable(recomparch_m6502_test tools/m6502_test/main.cpp ${M6502_GEN}/m6502_programs.inc)
        add_executable(recomparch_nes_test tools/nes_test/main.cpp runtime/nes/nes_file.c ${M6502_GEN}/nes_tests.inc)
        target_include_directories(recomparch_m6502_test PRIVATE runtime tools/m6502_test ${M6502_GEN})
        target_include_directories(recomparch_nes_test PRIVATE runtime tools/nes_test ${M6502_GEN})
        # recomparch_nes_machine_test: a whole NES (runtime/retro_mesen) with a game of our own
        include(cmake/mesen_nes.cmake)
        # the SNES family and its test (it has an NES beside it). (Without a network the NES's files above stop the configure already)
        if(NOT TARGET retro_mesen)
            message(FATAL_ERROR "MesenCE's files for the SNES couldn't be fetched (see the warning above)")
        endif()
        include(cmake/snes_family.cmake)
        add_custom_command(OUTPUT ${M6502_GEN}/nes_machine_test.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/nes_test/make_machine.py ${M6502_GEN}/nes_machine_test.inc
            DEPENDS ${M6502_EMIT} ${CMAKE_SOURCE_DIR}/tools/nes/nes_file.py ${CMAKE_SOURCE_DIR}/tools/nes/cartridge.py
                    ${CMAKE_SOURCE_DIR}/tools/nes/recompile.py ${CMAKE_SOURCE_DIR}/tools/nes_test/make_machine.py VERBATIM)
        add_executable(recomparch_nes_machine_test tools/nes_test/machine_test.cpp ${M6502_GEN}/nes_machine_test.inc)
        target_include_directories(recomparch_nes_machine_test PRIVATE ${M6502_GEN})
        target_link_libraries(recomparch_nes_machine_test PRIVATE retro_mesen_nes)
        # recomparch_nes_family_test: the NES family driven by a made-up hub
        add_custom_command(OUTPUT ${M6502_GEN}/nes_family_game.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/nes_test/make_machine.py --family ${M6502_GEN}/nes_family_game.inc
            DEPENDS ${CMAKE_SOURCE_DIR}/tools/nes_test/make_machine.py VERBATIM)
        add_executable(recomparch_nes_family_test tools/nes_test/family_main.cpp ${M6502_GEN}/nes_family_game.inc)
        target_include_directories(recomparch_nes_family_test PRIVATE runtime ${M6502_GEN})
        target_link_libraries(recomparch_nes_family_test PRIVATE recomp_nes)
        if(NOT WIN32)
            target_link_libraries(recomparch_nes_family_test PRIVATE pthread dl)
        endif()
        foreach(test recomparch_m6502_test recomparch_nes_test recomparch_nes_machine_test recomparch_nes_family_test)
            add_dependencies(${test} recomparch_m6502_interp)
            if(MSVC_FRONTEND)
                target_compile_options(${test} PRIVATE /utf-8 $<$<COMPILE_LANGUAGE:CXX>:/EHsc> $<$<COMPILE_LANGUAGE:CXX>:/std:c++latest>)
                target_compile_definitions(${test} PRIVATE _CRT_SECURE_NO_WARNINGS)
            else()
                target_link_options(${test} PRIVATE ${RECOMP_STATIC_CXX})
            endif()
            set_target_properties(${test} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
        endforeach()
    endif()

    # recomparch_v30mz_test: the WonderSwan's processor (tools/v30mz, runtime/v30mz), checked the way
    # recomparch_m68k_test checks the 68000 (tools/v30mz_test)
    if(Python3_FOUND)
        set(V30MZ_GEN ${CMAKE_BINARY_DIR}/v30mz)
        file(MAKE_DIRECTORY ${V30MZ_GEN})
        set(V30MZ_TOOLS ${CMAKE_SOURCE_DIR}/tools/v30mz/isa.py ${CMAKE_SOURCE_DIR}/tools/v30mz/semantics.py)
        add_custom_command(OUTPUT ${V30MZ_GEN}/v30mz_interp.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/v30mz/gen_interp.py ${V30MZ_GEN}/v30mz_interp.inc
            DEPENDS ${V30MZ_TOOLS} ${CMAKE_SOURCE_DIR}/tools/v30mz/gen_interp.py VERBATIM)
        add_custom_command(OUTPUT ${V30MZ_GEN}/v30mz_programs.inc
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/v30mz_test/make_tests.py ${V30MZ_GEN}/v30mz_programs.inc
            DEPENDS ${V30MZ_TOOLS} ${CMAKE_SOURCE_DIR}/tools/v30mz/emit_blocks.py ${CMAKE_SOURCE_DIR}/tools/v30mz/flow.py
                    ${CMAKE_SOURCE_DIR}/tools/cpu8/blocks.py ${CMAKE_SOURCE_DIR}/tools/v30mz_test/make_tests.py VERBATIM)
        add_executable(recomparch_v30mz_test tools/v30mz_test/main.cpp ${V30MZ_GEN}/v30mz_interp.inc
                       ${V30MZ_GEN}/v30mz_programs.inc)
        target_include_directories(recomparch_v30mz_test PRIVATE runtime tools/v30mz_test ${V30MZ_GEN})
        if(MSVC_FRONTEND)
            target_compile_options(recomparch_v30mz_test PRIVATE /EHsc /utf-8 /std:c++latest)
            target_compile_definitions(recomparch_v30mz_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        else()
            target_link_options(recomparch_v30mz_test PRIVATE ${RECOMP_STATIC_CXX})
        endif()
        set_target_properties(recomparch_v30mz_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
        # recomparch_ws_machine_test: a whole WonderSwan (runtime/retro_mesen, cmake/mesen_ws.cmake) with a program of our own
        include(cmake/mesen_ws.cmake)
        add_executable(recomparch_ws_machine_test tools/ws_test/machine_test.cpp)
        target_link_libraries(recomparch_ws_machine_test PRIVATE retro_mesen_ws)
        if(MSVC_FRONTEND)
            target_compile_options(recomparch_ws_machine_test PRIVATE /EHsc /utf-8 /std:c++latest)
            target_compile_definitions(recomparch_ws_machine_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        else()
            target_link_options(recomparch_ws_machine_test PRIVATE ${RECOMP_STATIC_CXX})
        endif()
        set_target_properties(recomparch_ws_machine_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    endif()

    # recomparch_family_test: the console-family plumbing (runtime/family/family_core.cpp) driven
    # by a made-up family: table checks, picking, launch order, the hub's commands (tools/family_test);
    # and the layouts of consoles with two screens (runtime/family/screens.cpp)
    add_executable(recomparch_family_test tools/family_test/main.cpp tools/family_test/screens_test.cpp
                   runtime/family/family_core.cpp runtime/family/screens.cpp runtime/family/screens_draw.cpp)
    target_include_directories(recomparch_family_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_family_test PRIVATE /EHsc /utf-8 /std:c++latest)
    else()
        target_link_options(recomparch_family_test PRIVATE ${RECOMP_STATIC_CXX})
        target_link_libraries(recomparch_family_test PRIVATE pthread)
    endif()
    set_target_properties(recomparch_family_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_hub_game_test: how the hub ends the game it plays (runtime/ui/hub_game.cpp), with a
    # made-up process and clock: the time to save, the end by force, Play and Reset meanwhile
    # (tools/hub_game_test)
    add_executable(recomparch_hub_game_test tools/hub_game_test/main.cpp runtime/ui/hub_game.cpp)
    target_include_directories(recomparch_hub_game_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_hub_game_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_hub_game_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_hub_game_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_hub_game_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_hub_game_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_link_test: what comes in over the network, with a made-up one: motion servers that send broken or
    # endless data (runtime/input/dsu_client.cpp), and the RetroAchievements account (tools/link_test)
    add_executable(recomparch_link_test tools/link_test/main.cpp runtime/input/dsu_client.cpp runtime/achievements/account.cpp)
    target_include_directories(recomparch_link_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_link_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_link_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_link_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_link_test PRIVATE ${RECOMP_STATIC_CXX})
        target_link_libraries(recomparch_link_test PRIVATE pthread)
    endif()
    set_target_properties(recomparch_link_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_library_console_test: loading a console family from a library, with made-up libraries, and what the player is
    # told of one that is missing, of another version or broken (runtime/family/family_library.h, tools/library_console_test)
    set(_library_test ${CMAKE_BINARY_DIR}/library_console_test)
    add_executable(recomparch_library_console_test tools/library_console_test/main.cpp runtime/family/family_library.cpp
                                                   runtime/family/family_core.cpp)
    target_compile_definitions(recomparch_library_console_test PRIVATE TEST_LIBRARIES="${_library_test}")
    foreach(kind good old table empty broken)
        add_library(recomparch_test_${kind} SHARED tools/library_console_test/library.cpp)
        target_compile_definitions(recomparch_test_${kind} PRIVATE TEST_${kind}=1)
        # (hidden, as the consoles' own libraries are: else a Mac joins its inline variables, the save gate, with the program's)
        set_target_properties(recomparch_test_${kind} PROPERTIES CXX_VISIBILITY_PRESET hidden RUNTIME_OUTPUT_DIRECTORY ${_library_test}
            RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${_library_test} RUNTIME_OUTPUT_DIRECTORY_RELEASE ${_library_test}
            LIBRARY_OUTPUT_DIRECTORY ${_library_test})
        add_dependencies(recomparch_library_console_test recomparch_test_${kind})
    endforeach()
    foreach(t recomparch_library_console_test recomparch_test_good recomparch_test_old recomparch_test_table recomparch_test_empty
              recomparch_test_broken)
        target_include_directories(${t} PRIVATE runtime)
        if(MSVC_FRONTEND)
            target_compile_options(${t} PRIVATE /EHsc /utf-8 /std:c++latest)
        else()
            target_link_options(${t} PRIVATE ${RECOMP_STATIC_CXX})
        endif()
    endforeach()
    if(NOT WIN32)
        target_link_libraries(recomparch_library_console_test PRIVATE ${CMAKE_DL_LIBS})
    endif()
    set_target_properties(recomparch_library_console_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_gc_adapter_test: only a GameCube/Wii game with a port on Auto or the adapter opens
    # the GameCube Controller Adapter or shows its notices; the real gc_adapter.cpp on a made-up
    # USB/HID layer (tools/gc_adapter_test)
    add_executable(recomparch_gc_adapter_test tools/gc_adapter_test/main.cpp runtime/input/gc_adapter.cpp)
    target_include_directories(recomparch_gc_adapter_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_gc_adapter_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_gc_adapter_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_gc_adapter_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_gc_adapter_test PRIVATE ${RECOMP_STATIC_CXX})
        target_link_libraries(recomparch_gc_adapter_test PRIVATE pthread)
    endif()
    set_target_properties(recomparch_gc_adapter_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                       RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                       RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_nds_test: the Nintendo DS (runtime/nds, cmake/nds.cmake) with small programs written
    # for it: answers, pictures, sound, saves, damaged files, the family on a made-up host (tools/nds_test)
    include(cmake/nds.cmake)
    add_executable(recomparch_nds_test tools/nds_test/main.cpp tools/nds_test/save_test.cpp)
    # (view_test.cpp and navi_test.cpp read melonDS's headers: built as runtime/nds needs them)
    recomp_nds_code(recomp_nds_test_view tools/nds_test/view_test.cpp tools/nds_test/navi_test.cpp)
    # (where runtime/nds/library is, whatever folder the test is started from: Ninja passes __FILE__ as a relative path)
    target_compile_definitions(recomp_nds_test_view PRIVATE RECOMPARCH_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_link_libraries(recomparch_nds_test PRIVATE recomp_nds recomp_nds_test_view)
    # its part "compiled code": the test programs' code compiled ahead of time by tools/nds_recomp.py
    # (tools/nds_test/make_code.py, run when the build is configured); without Python the part is left out
    find_package(Python3 3.10 COMPONENTS Interpreter)
    if(Python3_FOUND)
        set(NDS_TEST_CODE ${CMAKE_BINARY_DIR}/nds_test_code)
        execute_process(COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/nds_test/make_code.py --out ${NDS_TEST_CODE}
                        OUTPUT_QUIET COMMAND_ERROR_IS_FATAL ANY)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS tools/nds_test/make_code.py tools/nds_test/programs.inc
                     tools/nds_recomp.py tools/nds_rom.py)
        file(GLOB_RECURSE NDS_TEST_CODE_CPP ${NDS_TEST_CODE}/*.cpp)
        recomp_nds_code(recomp_nds_test_code ${NDS_TEST_CODE_CPP})
        target_link_libraries(recomparch_nds_test PRIVATE recomp_nds_test_code)
        target_include_directories(recomparch_nds_test PRIVATE ${NDS_TEST_CODE})
        target_compile_definitions(recomparch_nds_test PRIVATE RECOMPARCH_NDS_TEST_CODE)
    endif()
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_nds_test PRIVATE /EHsc /utf-8 /std:c++latest)
    else()
        target_link_options(recomparch_nds_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_nds_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_ps3_test: the PlayStation 3 family's first parts (runtime/ps3): the reader of program
    # files, on files made up in the test, and the main processor's instructions, compared with recorded
    # results from QEMU (tools/ps3_test). Only this test uses them so far; the hub doesn't.
    add_executable(recomparch_ps3_test tools/ps3_test/ppu_cases.cpp tools/ps3_test/file_test.cpp
                                       runtime/ps3/loader/ps3_file.cpp runtime/ps3/loader/sfo.cpp runtime/ps3/ppu/ppu_run.cpp)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_ps3_test PRIVATE /EHsc /utf-8 /std:c++latest)
    else()
        target_link_options(recomparch_ps3_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_ps3_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_ps3_run: runs a PlayStation 3 program without a window on our version of the console's
    # system (runtime/ps3/lv2, libs, rsx), interpreted. For tests and for trying things out; not part of a package.
    file(GLOB RECOMP_PS3_LV2_SOURCES CONFIGURE_DEPENDS runtime/ps3/lv2/*.cpp runtime/ps3/libs/*.cpp runtime/ps3/rsx/*.cpp)
    add_executable(recomparch_ps3_run tools/ps3_run/main.cpp ${RECOMP_PS3_LV2_SOURCES} runtime/ps3/loader/ps3_file.cpp runtime/ps3/loader/sfo.cpp runtime/ps3/loader/picture_file.cpp
                                      runtime/ps3/ppu/ppu_run.cpp $<IF:$<BOOL:${WIN32}>,runtime/platform/win32/fiber.cpp,runtime/platform/linux/fiber.cpp>
                                      $<$<BOOL:${WIN32}>:runtime/platform/win32/stack_reserve.cpp>)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_ps3_run PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_ps3_run PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_options(recomparch_ps3_run PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_ps3_run PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                               RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                               RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_save_backup_test: the save backups (runtime/save_backup.cpp) on made-up saves: when one
    # is made, what is in it, the newest five, failed and cut-short copies (tools/save_backup_test)
    add_executable(recomparch_save_backup_test tools/save_backup_test/main.cpp runtime/save_backup.cpp)
    target_include_directories(recomparch_save_backup_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_save_backup_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_save_backup_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_options(recomparch_save_backup_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_save_backup_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_save_guard_test: Stop waits for the save of an Xbox or Xbox 360 game, and its last whole save is copied
    # (runtime/save_guard.cpp): a program of its own that saves is stopped and killed again and again
    add_executable(recomparch_save_guard_test tools/save_guard_test/main.cpp runtime/save_guard.cpp runtime/save_backup.cpp)
    target_include_directories(recomparch_save_guard_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_save_guard_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_save_guard_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_options(recomparch_save_guard_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_save_guard_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_motion_test: Kinect input made from the controls (runtime/motion, batch 9 prep):
    # the NUI skeleton frame's layout, every race action and its pose, the two-skeleton cap, the
    # menu hand cursor, voice buttons, smoothing and the depth picture (tools/motion_test)
    # Batch 13 adds the real-Kinect side (tools/motion_test/sensor_test.cpp): the depth
    # conversions, the skeleton built from a pose and depth, the slot cap with a sensor, and the
    # off-by-default rule (no driver loaded, no pose model opened while the mode is Controller),
    # on made-up sensor pictures through a made-up driver.
    file(GLOB RECOMP_MOTION_SOURCES CONFIGURE_DEPENDS runtime/motion/*.cpp)
    # (no camera in the tests: the "none" backend; pictures come from files)
    recomp_motion_sources(RECOMP_MOTION_SOURCES none)
    add_executable(recomparch_motion_test tools/motion_test/main.cpp tools/motion_test/sensor_test.cpp ${RECOMP_MOTION_SOURCES})
    target_include_directories(recomparch_motion_test PRIVATE runtime)
    recomp_pose_target(recomparch_motion_test)
    find_package(Threads REQUIRED)
    target_link_libraries(recomparch_motion_test PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_motion_test PRIVATE /EHsc /utf-8 /std:c++latest)
    else()
        target_link_options(recomparch_motion_test PRIVATE ${RECOMP_STATIC_CXX})
        target_link_libraries(recomparch_motion_test PRIVATE pthread)
    endif()
    set_target_properties(recomparch_motion_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_camera_test: webcam body tracking without a webcam (batch 14, tools/camera_test):
    # the picture converters, the MediaPipe pre/post-processing, the pose model on a recorded
    # picture (CC0) when ONNX Runtime and the models were downloaded, the skeleton, the filters,
    # the race actions from a body, the two-skeleton cap with a camera player, and the camera
    # rules: in Controller mode no camera or model code runs.
    add_executable(recomparch_camera_test tools/camera_test/main.cpp ${RECOMP_MOTION_SOURCES})
    target_include_directories(recomparch_camera_test PRIVATE runtime)
    target_compile_definitions(recomparch_camera_test PRIVATE RECOMP_CAMERA_TEST_DATA="${CMAKE_SOURCE_DIR}/tools/camera_test")
    recomp_pose_target(recomparch_camera_test)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_camera_test PRIVATE /EHsc /utf-8 /std:c++latest)
    else()
        target_link_options(recomparch_camera_test PRIVATE ${RECOMP_STATIC_CXX})
        target_link_libraries(recomparch_camera_test PRIVATE pthread)
    endif()
    set_target_properties(recomparch_camera_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_patch: applies the patches mods bring (BPS, UPS, IPS, xdelta) with the
    # program's own code; tools/patches.py runs it for xdelta patches (tools/recomparch_patch)
    # recomparch_patch_test: checks that code on made-up data (tools/patch_test)
    foreach(t recomparch_patch recomparch_patch_test)
        if(t STREQUAL "recomparch_patch")
            add_executable(${t} tools/recomparch_patch/main.cpp runtime/mods/patch_apply.cpp)
        else()
            add_executable(${t} tools/patch_test/main.cpp runtime/mods/patch_apply.cpp runtime/mods/file_map.cpp)
        endif()
        target_include_directories(${t} PRIVATE runtime)
        target_link_libraries(${t} PRIVATE recomp_xdelta)
        if(MSVC_FRONTEND)
            target_compile_options(${t} PRIVATE /EHsc /utf-8 /std:c++latest)
            target_compile_definitions(${t} PRIVATE _CRT_SECURE_NO_WARNINGS)
        else()
            target_link_options(${t} PRIVATE ${RECOMP_STATIC_CXX})
        endif()
        set_target_properties(${t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    endforeach()

    # recomparch_mods_test: checks the mod overlay of the disc layer on a synthetic disc (tools/mods_test)
    if(WIN32)
        set(RECOMP_PLATFORM_DIR runtime/platform/win32)
    else()
        set(RECOMP_PLATFORM_DIR runtime/platform/linux)
    endif()
    set(RECOMP_IMAGE_DECODE ${RECOMP_PLATFORM_DIR}/image_decode.cpp)
    if(MACOS)
        set(RECOMP_IMAGE_DECODE runtime/platform/macos/image_decode.cpp)
    endif()
    add_executable(recomparch_mods_test tools/mods_test/main.cpp runtime/ios/disc.cpp runtime/mods/mods.cpp
                                 runtime/install/releases.cpp runtime/install/local_games.cpp runtime/install/title_db.cpp
                                 runtime/install/verify.cpp
                                 ${GAME_REGISTRY}
                                 runtime/game_folder.cpp runtime/config.cpp runtime/family/family_settings.cpp
                                 runtime/mods/mod_install.cpp runtime/mods/gamebanana.cpp runtime/net/http.cpp
                                 runtime/mods/patch_apply.cpp runtime/mods/image_patch.cpp runtime/mods/file_map.cpp
                                 tools/mods_test/no_locked_games.cpp runtime/install/install.cpp runtime/install/xbox_disc.cpp runtime/install/wii_key.cpp
                                 runtime/install/player_key.cpp runtime/install/xex_plain.cpp runtime/install/rom_games.cpp
                                 runtime/install/rom_sets.cpp runtime/install/game_file.cpp runtime/install/library_consoles.cpp
                                 runtime/install/player_key_named.cpp ${RECOMP_PLATFORM_DIR}/http.cpp ${RECOMP_IMAGE_DECODE}
                                 ${RECOMP_PLATFORM_DIR}/sha1.cpp)
    # nod: --install --image applies a whole-image patch for real
    target_link_libraries(recomparch_mods_test PRIVATE recomp_archive recomp_json recomp_xdelta nod::nod_static recomp_rcheevos recomp_snes_cartridge recomp_disc)
    target_include_directories(recomparch_mods_test PRIVATE runtime)
    target_compile_definitions(recomparch_mods_test PRIVATE RECOMP_MODS_TEST_DATA="${CMAKE_SOURCE_DIR}/tools/mods_test/data")
    if(WIN32)
        target_link_libraries(recomparch_mods_test PRIVATE winhttp bcrypt shell32 windowscodecs ole32 synchronization)
        target_compile_definitions(recomparch_mods_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(recomparch_mods_test PRIVATE dl pthread m)   # as recomp_installer: nod needs them
        if(MACOS)
            target_link_libraries(recomparch_mods_test PRIVATE "-framework CoreFoundation" "-framework CoreGraphics" "-framework ImageIO")
        endif()
        target_link_options(recomparch_mods_test PRIVATE ${RECOMP_STATIC_CXX})   # as the game: runs on older systems
        target_compile_options(recomparch_mods_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
    endif()
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_mods_test PRIVATE /EHsc /std:c++latest /utf-8)
    endif()
    set_target_properties(recomparch_mods_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})

    # recomparch_damaged_test: damaged discs, banners, saves, mods and recordings, made on the spot,
    # through the runtime's readers (tools/damaged_test)
    # recomparch_fuzz: the same kind of files with random damage, for a given time (tools/fuzz)
    set(RECOMP_READER_SOURCES runtime/install/xbox_disc.cpp runtime/install/game_file.cpp runtime/install/xex_plain.cpp
                              runtime/install/player_key.cpp runtime/install/player_key_named.cpp
                              runtime/ui/game_art.cpp runtime/gx/texture_decode.cpp runtime/gx/graphics_mods.cpp
                              runtime/save_import.cpp runtime/hw/gci_folder.cpp runtime/mods/code_mods.cpp
                              runtime/mods/patch_apply.cpp runtime/ios/disc.cpp ${RECOMP_PLATFORM_DIR}/sha1.cpp)
    # (library.cpp asks rom_games.cpp whether a file is a small console's game)
    add_executable(recomparch_damaged_test tools/damaged_test/main.cpp runtime/ui/library.cpp
                                           runtime/install/rom_games.cpp runtime/install/rom_sets.cpp runtime/install/library_consoles.cpp
                                           runtime/install/folder_games.cpp ${RECOMP_READER_SOURCES})
    target_link_libraries(recomparch_damaged_test PRIVATE recomp_snes_cartridge recomp_disc)
    add_executable(recomparch_fuzz tools/fuzz/fuzz.cpp tools/fuzz/archive.cpp tools/fuzz/disc_image.cpp ${RECOMP_READER_SOURCES}
                                   runtime/gx/hires.cpp runtime/mods/mods.cpp runtime/mods/mod_install.cpp
                                   runtime/mods/gamebanana.cpp runtime/mods/file_map.cpp runtime/gecko/gecko_engine.cpp
                                   runtime/gecko/gecko_list.cpp runtime/steam_shortcuts.cpp
                                   runtime/config.cpp runtime/family/family_settings.cpp runtime/install/library_consoles.cpp)
    if(WIN32)
        # (the fuzz program with RecompArch's manifest, UTF-8 as the code page, as the readers run in
        # the program; the damaged_test without, as on Windows before 1903)
        target_sources(recomparch_fuzz PRIVATE data/windows/recomparch.manifest)
    endif()
    # (Linux: with the sanitizers when the compiler has them, so a read past a buffer is seen)
    if(NOT WIN32)
        include(CMakePushCheckState)
        include(CheckCXXSourceRuns)
        cmake_push_check_state()
        set(CMAKE_REQUIRED_FLAGS "-fsanitize=address,undefined")
        check_cxx_source_runs("int main() { return 0; }" RECOMP_HAVE_SANITIZERS)
        cmake_pop_check_state()
    endif()
    foreach(t recomparch_damaged_test recomparch_fuzz)
        target_include_directories(${t} PRIVATE runtime ${CMAKE_BINARY_DIR}/gx)   # gx: graphic_mods.inc
        target_link_libraries(${t} PRIVATE recomp_json recomp_xdelta recomp_archive)   # (recomp_archive: zlib)
        if(WIN32)
            target_link_libraries(${t} PRIVATE bcrypt shell32)
            target_compile_definitions(${t} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
        else()
            target_link_libraries(${t} PRIVATE dl pthread m)
            target_link_options(${t} PRIVATE ${RECOMP_STATIC_CXX})
            target_compile_options(${t} PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
            if(RECOMP_HAVE_SANITIZERS)
                target_compile_options(${t} PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=undefined)
                target_link_options(${t} PRIVATE -fsanitize=address,undefined)
            endif()
        endif()
        if(MSVC_FRONTEND)
            target_compile_options(${t} PRIVATE /EHsc /std:c++latest /utf-8)
        endif()
        set_target_properties(${t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    endforeach()
elseif(ANDROID)
    # The installer with nod built for Android (the fork's C library cross-built with the NDK:
    # cmake with the NDK's toolchain file and Rust's aarch64-linux-android target, installed to a
    # folder, as the fork's release workflow does for Windows/Linux). Without it: the game list
    # and checks only (platform/android/no_disc.cpp answers "no disc images").
    set(RECOMP_NOD_ANDROID "" CACHE PATH "libnod for Android arm64: its install folder (with lib/cmake/nod); empty: no installer")
    set(RECOMP_INSTALL_COMMON runtime/install/verify.cpp runtime/install/releases.cpp runtime/install/local_games.cpp
                           runtime/install/title_db.cpp runtime/install/tested_games.cpp
                           runtime/install/xbox_disc.cpp runtime/install/player_key.cpp runtime/install/xex_plain.cpp
                           runtime/install/player_key_named.cpp runtime/install/rom_games.cpp runtime/install/rom_sets.cpp runtime/install/library_consoles.cpp
                           runtime/install/game_file.cpp runtime/install/locked_games.cpp ${GAME_REGISTRY}
                           runtime/platform/linux/sha1.cpp)
    if(RECOMP_NOD_ANDROID)
        find_package(nod REQUIRED CONFIG PATHS ${RECOMP_NOD_ANDROID} NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
        add_library(recomp_installer STATIC ${RECOMP_INSTALL_COMMON} runtime/install/install.cpp runtime/install/wii_key.cpp)
        target_link_libraries(recomp_installer PUBLIC nod::nod_static log dl m)
        message(STATUS "Android: disc installer with nod from ${RECOMP_NOD_ANDROID}")
    else()
        add_library(recomp_installer STATIC ${RECOMP_INSTALL_COMMON} runtime/platform/android/no_disc.cpp)
        message(STATUS "Android: no disc installer (RECOMP_NOD_ANDROID not set)")
    endif()
    target_include_directories(recomp_installer PUBLIC runtime)
    target_link_libraries(recomp_installer PUBLIC recomp_rcheevos)
    target_compile_options(recomp_installer PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
    include(cmake/mod_deps.cmake)
endif()

include(cmake/monocypher.cmake)   # signed updates: recomp_monocypher, their test and the signing program

# ==== SDL3 ====
# SDL3 comes from https://libsdl.org (zlib licence), downloaded at configure time. On Linux it
# is a shared library that gives the program its
# window, input, audio and dialogs. Windows: linked statically, only its gamepad support, for
# PlayStation, Switch and other non-XInput controllers (HIDAPI and DirectInput drivers; Xbox
# controllers stay on XInput, platform/win32/input.cpp), and its audio recording (the GameCube
# Microphone, audio/mic_in.cpp).
if(WIN32 OR LINUX OR MACOS)
    if(WIN32)
        enable_language(C)
        set(SDL_SHARED OFF CACHE BOOL "" FORCE)
        set(SDL_STATIC ON CACHE BOOL "" FORCE)
        # (audio stays on for recording: the GameCube Microphone, audio/mic_in.cpp; the game's
        # sound still goes out through XAudio2)
        set(SDL_AUDIO ON CACHE BOOL "" FORCE)
        foreach(sub VIDEO RENDER GPU CAMERA DIALOG POWER SENSOR HAPTIC TRAY)
            set(SDL_${sub} OFF CACHE BOOL "" FORCE)
        endforeach()
    else()
        set(SDL_SHARED ON CACHE BOOL "" FORCE)
        set(SDL_STATIC OFF CACHE BOOL "" FORCE)
    endif()
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(SDL3
        URL https://github.com/libsdl-org/SDL/releases/download/release-3.4.18/SDL3-3.4.18.tar.gz
        URL_HASH SHA256=9c75cf16330322c217dedd2e0609f1124f1b54b8633e763467b4684d0f4334a3
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
    FetchContent_MakeAvailable(SDL3)
endif()

# ==== Linux libraries ====
# Linux downloads are pinned by release and by hash, the same as nod and ImGui. The shared
# libraries land beside the program in the build folder, and tools/package_linux.sh bundles
# them into the AppImage.
# SDL3 — zlib — declared above
# dxvk-native — zlib — Direct3D 11 implemented over Vulkan (https://github.com/doitsujin/dxvk)
#   Steam Runtime build. For the MinGW headers it ships, see include/dxvk/README.md in the
#   package: they are LGPL-2.1+, yet hold nothing except data structure definitions
# vkd3d-shader — LGPL-2.1+ — HLSL to DXBC for the program, linked statically
#   (https://gitlab.winehq.org/wine/vkd3d)
# Vulkan-Headers (headers only, from Khronos, under MIT or Apache-2.0 terms): needed by the
# Vulkan backend on every platform and by the vkd3d-shader build on Linux and Android
if(WIN32 OR LINUX OR ANDROID OR MACOS)
    FetchContent_Declare(vulkan_headers
        URL https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/vulkan-sdk-1.4.341.0.tar.gz
        URL_HASH SHA256=d73bc5036b6556b741f6985ff600ca720308c5f2850e4a43ceb498bd3de069e7
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE
        SOURCE_SUBDIR none)   # (no such folder: headers only, nothing to add as a subproject)
    FetchContent_MakeAvailable(vulkan_headers)
endif()
if(TARGET recomparch_ps3_run)
    # recomparch_ps3_card_run: the same with the part that draws triangles with the graphics card (runtime/ps3/rsx/card: the
    # RSX's small programs through GLSL and glslang to SPIR-V, Vulkan loaded while running). --card-check draws each with both and compares.
    get_target_property(RECOMP_PS3_RUN_SOURCES recomparch_ps3_run SOURCES)
    file(GLOB RECOMP_PS3_CARD_SOURCES CONFIGURE_DEPENDS runtime/ps3/rsx/card/*.cpp)
    add_executable(recomparch_ps3_card_run ${RECOMP_PS3_RUN_SOURCES} ${RECOMP_PS3_CARD_SOURCES})
    target_compile_definitions(recomparch_ps3_card_run PRIVATE PS3_CARD)
    target_include_directories(recomparch_ps3_card_run SYSTEM PRIVATE ${vulkan_headers_SOURCE_DIR}/include)
    target_link_libraries(recomparch_ps3_card_run PRIVATE glslang::glslang glslang::glslang-default-resource-limits)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_ps3_card_run PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_ps3_card_run PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_libraries(recomparch_ps3_card_run PRIVATE ${CMAKE_DL_LIBS})
        target_link_options(recomparch_ps3_card_run PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_ps3_card_run PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()
if(MACOS)
    # MoltenVK (Apache-2.0): Vulkan on Apple's Metal, loaded at run time through SDL (platform/linux/
    # platform.cpp Platform_Init). Here already because vkd3d's configure wants a Vulkan to link
    # with, for a part of it the program doesn't use
    FetchContent_Declare(moltenvk
        URL https://github.com/KhronosGroup/MoltenVK/releases/download/v1.4.2/MoltenVK-macos.tar
        URL_HASH SHA256=f95765a6229cb7b915990a2890ce12ebe36a730b021545d3d52ae69ce4c4024e
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE
        SOURCE_SUBDIR none)
    FetchContent_MakeAvailable(moltenvk)
    file(GLOB_RECURSE RECOMP_MOLTENVK_LIB ${moltenvk_SOURCE_DIR}/libMoltenVK.dylib)
    file(GLOB RECOMP_MOLTENVK_LICENSE ${moltenvk_SOURCE_DIR}/LICENSE ${moltenvk_SOURCE_DIR}/MoltenVK/LICENSE)
    list(GET RECOMP_MOLTENVK_LIB 0 RECOMP_MOLTENVK_LIB)
    list(GET RECOMP_MOLTENVK_LICENSE 0 RECOMP_MOLTENVK_LICENSE)
    get_filename_component(RECOMP_MOLTENVK_DIR ${RECOMP_MOLTENVK_LIB} DIRECTORY)
endif()
if(LINUX OR ANDROID OR MACOS)
    if(LINUX)
        # (the archive holds one usr/ folder, which becomes the source folder)
        FetchContent_Declare(dxvk_native
            URL https://github.com/doitsujin/dxvk/releases/download/v3.1.1/dxvk-native-3.1.1-steamrt-sniper.tar.gz
            URL_HASH SHA256=506fa1ea5bb6ce9a89e11436f7ab5191bc0196e8a577e0cf0b16a45bbc9991b7
            DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
        FetchContent_MakeAvailable(dxvk_native)
        set(DXVK_LIBS ${dxvk_native_SOURCE_DIR}/lib/libdxvk_d3d11.so.0 ${dxvk_native_SOURCE_DIR}/lib/libdxvk_dxgi.so.0)
        add_library(dxvk INTERFACE)
        target_include_directories(dxvk SYSTEM INTERFACE ${dxvk_native_SOURCE_DIR}/include/dxvk)
        target_link_libraries(dxvk INTERFACE ${DXVK_LIBS})
    endif()
    # autotools build; tools: bison, flex and Perl's JSON module. It also needs Vulkan and SPIR-V
    # headers newer than old distributions ship (Khronos, Apache-2.0/MIT;
    # the Vulkan ones are declared below, for Windows too).
    FetchContent_Declare(spirv_headers
        URL https://github.com/KhronosGroup/SPIRV-Headers/archive/refs/tags/vulkan-sdk-1.4.341.0.tar.gz
        URL_HASH SHA256=cab0a654c4917e16367483296b44cdb1d614e3120c721beafcd37e3a8580486c
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE
        SOURCE_SUBDIR none)
    FetchContent_MakeAvailable(spirv_headers)
    include(ExternalProject)
    set(VKD3D_MAKE make)
    set(VKD3D_QUIET "")
    # (Android: cross-compiled with the NDK's clang for its target)
    if(ANDROID)
        set(VKD3D_HOST --host=aarch64-linux-android)
        set(VKD3D_CC "${CMAKE_C_COMPILER} --target=${CMAKE_C_COMPILER_TARGET}")
        set(VKD3D_TOOLS AR=${CMAKE_AR} RANLIB=${CMAKE_RANLIB})
    elseif(MACOS)
        # (configure runs the compiler itself: Apple's headers and the oldest macOS, which CMake
        # otherwise passes. ar and ranlib by name: Apple's tools and LLVM's name them differently)
        set(VKD3D_HOST "")
        # macOS's Perl has JSON::PP but not the JSON module vkd3d's scripts name: a stand-in of the
        # same name that hands everything on to JSON::PP
        file(WRITE ${CMAKE_BINARY_DIR}/perl/JSON.pm
             "package JSON;\nuse JSON::PP ();\nour @ISA = ('JSON::PP');\nsub import { JSON::PP->export_to_level(1, @_) }\n1;\n")
        set(VKD3D_ENV ${CMAKE_COMMAND} -E env PERL5LIB=${CMAKE_BINARY_DIR}/perl)
        set(VKD3D_CC "${CMAKE_C_COMPILER} -isysroot ${CMAKE_OSX_SYSROOT} -mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}")
        set(VKD3D_TOOLS AR=${CMAKE_AR} RANLIB=${CMAKE_RANLIB} LDFLAGS=-L${RECOMP_MOLTENVK_DIR})
        # (Apple's make 3.81 and bison 2.3 are too old for vkd3d: Homebrew's, `brew install make bison`)
        find_program(RECOMP_GNU_MAKE gmake HINTS /opt/homebrew/bin REQUIRED)
        find_program(RECOMP_BISON bison PATHS /opt/homebrew/opt/bison/bin NO_DEFAULT_PATH REQUIRED)
        list(APPEND VKD3D_TOOLS BISON=${RECOMP_BISON})
        set(VKD3D_MAKE ${RECOMP_GNU_MAKE})
        set(VKD3D_QUIET " -w")   # (its headers and Apple's warn about each other, 100 MB of log)
    else()
        set(VKD3D_HOST "")
        set(VKD3D_CC ${CMAKE_C_COMPILER})
        set(VKD3D_TOOLS "")
    endif()
    ExternalProject_Add(vkd3d_build
        # (2.1: 2.0 added HLSL's SV_ClipDistance, which GX's depth clipping needs: shadergen.h)
        URL https://dl.winehq.org/vkd3d/source/vkd3d-2.1.tar.xz
        URL_HASH SHA256=7510146aff2adfb4ae07ab890701a607e5ff7c66e57100cfc9f630ec92eeda6a
        # its own folders per release: with the archive's times below, files an older
        # release's build generated (hlsl.tab.c from hlsl.y) look newer than the new
        # sources and make would keep them (1.19 -> 2.1 failed to compile that way)
        PREFIX vkd3d-2.1
        # the archive's own file times: with the extraction time on every file, make would
        # see the generated build files as out of date and run autotools again
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        CONFIGURE_COMMAND ${VKD3D_ENV} <SOURCE_DIR>/configure ${VKD3D_HOST} --disable-tests --disable-demos
                          --disable-doxygen-doc --enable-static --without-ncurses --without-opengl
                          --without-xcb --with-spirv-tools=no "CC=${VKD3D_CC}" ${VKD3D_TOOLS}
                          "CFLAGS=-O2 -fPIC -fno-lto${RECOMP_PATH_FLAGS}${VKD3D_QUIET}"
                          "CPPFLAGS=-I${vulkan_headers_SOURCE_DIR}/include -I${spirv_headers_SOURCE_DIR}/include"
        BUILD_COMMAND ${VKD3D_ENV} ${VKD3D_MAKE} -j8
        INSTALL_COMMAND ""
        BUILD_BYPRODUCTS <BINARY_DIR>/.libs/libvkd3d-shader.a)
    ExternalProject_Get_Property(vkd3d_build SOURCE_DIR BINARY_DIR)
    file(MAKE_DIRECTORY ${SOURCE_DIR}/include)   # (an include path must exist before the build)
    add_library(vkd3d_shader INTERFACE)
    add_dependencies(vkd3d_shader vkd3d_build)
    target_include_directories(vkd3d_shader SYSTEM INTERFACE ${SOURCE_DIR}/include)
    target_link_libraries(vkd3d_shader INTERFACE ${BINARY_DIR}/.libs/libvkd3d-shader.a m)
    if(NOT ANDROID)   # (Android's libc has threads built in)
        target_link_libraries(vkd3d_shader INTERFACE pthread)
    endif()
endif()
# Windows: vkd3d-shader for the Vulkan and OpenGL backends, loaded at run time from
# libvkd3d-shader-1.dll next to the program (gx/vkd3d_util.h). MSVC can't build it: the DLL is
# built with MinGW-w64 (tools/build_vkd3d_windows.sh) and given here; the same release's
# headers come from its source archive. Without the DLL the program builds and runs as before
# (Direct3D 11), and its Vulkan and OpenGL say the DLL is missing.
if(WIN32)
    FetchContent_Declare(vkd3d_src
        URL https://dl.winehq.org/vkd3d/source/vkd3d-2.1.tar.xz   # (the DLL's release: keep equal)
        URL_HASH SHA256=7510146aff2adfb4ae07ab890701a607e5ff7c66e57100cfc9f630ec92eeda6a
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE
        SOURCE_SUBDIR none)   # headers only
    FetchContent_MakeAvailable(vkd3d_src)
    set(RECOMP_VKD3D_DLL "" CACHE FILEPATH "libvkd3d-shader-1.dll (MinGW-w64 build, tools/build_vkd3d_windows.sh) to copy next to the program: Vulkan and OpenGL on Windows")
endif()

# ---------------------------------------------------------------- Dear ImGui (launcher / hub, in-game notices)
# https://github.com/ocornut/imgui (MIT), downloaded at configure time. The docking build (the
# same release with multi-viewports): while a game renders in the hub's window, the hub's
# dialogs and menus open as windows of their own over it (ui/launcher.cpp).
if(WIN32 OR LINUX OR MACOS)
    FetchContent_Declare(imgui
        URL https://github.com/ocornut/imgui/archive/refs/tags/v1.92.9b-docking.tar.gz
        URL_HASH SHA256=90ded916bd57db2e0e171b6b098940a47c6f5042725dcdc67fb19940ca8bfdcc
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
    FetchContent_MakeAvailable(imgui)
    if(MACOS)   # (no Direct3D there: SDL's renderer, runtime/ui/ui_gfx.h)
        set(RECOMP_IMGUI_HUB_BACKEND imgui_impl_sdlrenderer3)
    else()
        set(RECOMP_IMGUI_HUB_BACKEND imgui_impl_dx11)
    endif()
    add_library(imgui STATIC ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp
                             ${imgui_SOURCE_DIR}/imgui_tables.cpp ${imgui_SOURCE_DIR}/imgui_widgets.cpp
                             ${imgui_SOURCE_DIR}/backends/${RECOMP_IMGUI_HUB_BACKEND}.cpp)
    # the in-game overlay's renderers for the Vulkan and OpenGL backends (ui/overlay.h):
    # ImGui's Vulkan one with its functions loaded through ours (IMGUI_IMPL_VULKAN_NO_PROTOTYPES),
    # its OpenGL 3 one with its own small loader
    target_sources(imgui PRIVATE ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
    if(NOT MACOS)   # (its OpenGL stops at 4.1; the backend needs 4.5)
        target_sources(imgui PRIVATE ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
    endif()
    target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
    target_include_directories(imgui SYSTEM PUBLIC ${vulkan_headers_SOURCE_DIR}/include)
    target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
    # the platform side of ImGui: Win32 messages on Windows, SDL 3 events everywhere else
    if(WIN32)
        set(RECOMP_IMGUI_PLATFORM_BACKEND_SOURCE ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp)
    else()
        set(RECOMP_IMGUI_PLATFORM_BACKEND_SOURCE ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp)
        target_link_libraries(imgui PUBLIC SDL3::SDL3)
        if(LINUX)
            target_link_libraries(imgui PUBLIC dxvk)
        endif()
    endif()
    target_sources(imgui PRIVATE ${RECOMP_IMGUI_PLATFORM_BACKEND_SOURCE})
endif()

# recomparch_compositor_test: made-up frames through the compositor the Xbox and Xbox 360 games' pictures
# take (runtime/family/compositor*.cpp), with the overlay: screenshots and notices (tools/compositor_test)
if(WIN32 OR LINUX)
    if(WIN32)
        set(RECOMP_COMPOSITOR_SOURCE runtime/family/compositor.cpp)
    else()
        set(RECOMP_COMPOSITOR_SOURCE runtime/family/compositor_vulkan.cpp)
    endif()
    add_executable(recomparch_compositor_test tools/compositor_test/main.cpp ${RECOMP_COMPOSITOR_SOURCE}
                                              runtime/family/frame_shot.cpp runtime/ui/overlay.cpp)
    target_include_directories(recomparch_compositor_test PRIVATE runtime)
    target_compile_definitions(recomparch_compositor_test PRIVATE RECOMP_HAS_OVERLAY)
    target_link_libraries(recomparch_compositor_test PRIVATE imgui)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_compositor_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_compositor_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(recomparch_compositor_test PRIVATE d3d11 dxgi d3dcompiler dxguid)
    else()
        target_compile_options(recomparch_compositor_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_compositor_test PRIVATE ${RECOMP_STATIC_CXX})
        target_link_libraries(recomparch_compositor_test PRIVATE pthread dl)
    endif()
    set_target_properties(recomparch_compositor_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                       RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                       RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_second_window_test: the window for a console's second screen (runtime/platform/second_window.h), opened,
# read back, pressed and closed (tools/second_window_test)
if(WIN32 OR LINUX)
    if(WIN32)
        add_executable(recomparch_second_window_test tools/second_window_test/main.cpp runtime/platform/win32/second_window.cpp
                                                     runtime/platform/win32/progress_dialog.cpp)
        target_link_libraries(recomparch_second_window_test PRIVATE d2d1 d3d11 dxgi dxguid user32 gdi32 ole32 uuid)
    else()
        add_executable(recomparch_second_window_test tools/second_window_test/main.cpp runtime/platform/linux/second_window.cpp)
        target_link_libraries(recomparch_second_window_test PRIVATE SDL3::SDL3 pthread)
    endif()
    target_include_directories(recomparch_second_window_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_second_window_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_second_window_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_second_window_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_second_window_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_second_window_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                       RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                       RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_mods_ui_test: checks the Mods tab (runtime/ui/mods_ui.cpp, compiled into the test)
# against its behaviour spec, with stand-ins for everything it calls outside itself and the real
# Dear ImGui core (no backend) built with ImGui's test-engine hooks so the test can find and click
# controls (tools/mods_ui_test). Defined here rather than beside recomparch_mods_test because it
# needs ImGui's sources, fetched just above.
if(WIN32 OR LINUX OR MACOS)
    add_executable(recomparch_mods_ui_test tools/mods_ui_test/main.cpp tools/mods_ui_test/stand_ins.cpp
                                    ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp
                                    ${imgui_SOURCE_DIR}/imgui_tables.cpp ${imgui_SOURCE_DIR}/imgui_widgets.cpp)
    target_include_directories(recomparch_mods_ui_test PRIVATE runtime runtime/ui ${imgui_SOURCE_DIR})
    target_compile_definitions(recomparch_mods_ui_test PRIVATE IMGUI_DISABLE_OBSOLETE_FUNCTIONS IMGUI_ENABLE_TEST_ENGINE)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_mods_ui_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_mods_ui_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_mods_ui_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_mods_ui_test PRIVATE ${RECOMP_STATIC_CXX})
        target_link_libraries(recomparch_mods_ui_test PRIVATE pthread)
    endif()
    set_target_properties(recomparch_mods_ui_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                      RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                      RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_platform_test: the platform layer's small pieces (tools/platform_test): sdl_gamepad.h's
# SDL pad -> PadState mapping through stand-ins for the three SDL calls (only SDL's headers are
# used), which player slot each PC controller has (the system's input.cpp on made-up controllers),
# the SHA-1 / MD5 wrappers against known digests and their file edge cases, and on Linux
# compat.h's stand-ins for MSVC functions and keys.h. Defined here, after SDL3, for its headers.
# (Linux's md5.cpp uses rcheevos' MD5, so it links recomp_rcheevos.)
if(WIN32 OR LINUX OR MACOS)
    if(WIN32)
        set(RECOMP_PLATFORM_TEST_DIR runtime/platform/win32)
    else()
        set(RECOMP_PLATFORM_TEST_DIR runtime/platform/linux)
    endif()
    add_executable(recomparch_platform_test tools/platform_test/main.cpp tools/platform_test/ports_test.cpp
                                            ${RECOMP_PLATFORM_TEST_DIR}/sha1.cpp ${RECOMP_PLATFORM_TEST_DIR}/md5.cpp)
    target_include_directories(recomparch_platform_test PRIVATE runtime tools/platform_test)
    target_link_libraries(recomparch_platform_test PRIVATE SDL3::Headers recomp_rcheevos)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_platform_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_platform_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(recomparch_platform_test PRIVATE bcrypt imgui)   # (win32/input.cpp drives the menus too)
    else()
        target_compile_options(recomparch_platform_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_include_directories(recomparch_platform_test PRIVATE ${rcheevos_SOURCE_DIR}/src)   # (linux/md5.cpp: rhash/md5.h)
        # (the test makes compat.h's _wfopen show the mode string it passes to fopen: it stands in for fopen)
        target_link_options(recomparch_platform_test PRIVATE ${RECOMP_STATIC_CXX})
        if(NOT MACOS)   # (its linker has no --wrap: those checks are left out there, main.cpp)
            target_link_options(recomparch_platform_test PRIVATE -Wl,--wrap=fopen)
        endif()
    endif()
    set_target_properties(recomparch_platform_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                       RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                       RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_image_test: the colours of the PNG files the program writes and reads (tools/image_test),
# with the system's own reader and writer. A program of its own: Linux's need the real SDL3, for which
# recomparch_platform_test has stand-ins.
if(WIN32 OR LINUX)
    if(WIN32)
        add_executable(recomparch_image_test tools/image_test/main.cpp runtime/platform/win32/image.cpp)
        target_link_libraries(recomparch_image_test PRIVATE windowscodecs ole32)
    else()
        add_executable(recomparch_image_test tools/image_test/main.cpp runtime/platform/linux/image.cpp)
        target_link_libraries(recomparch_image_test PRIVATE SDL3::SDL3)
        target_link_options(recomparch_image_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    target_include_directories(recomparch_image_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_image_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_image_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    endif()
    set_target_properties(recomparch_image_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_hub_pipe_test: the hub and its game as two real processes with the real pipes (runtime/platform/<os>/
# platform.cpp, runtime/log.cpp, runtime/hub_link.cpp, runtime/hub_gone.cpp): a hub that crashes doesn't take the game along before it
# has saved, and a game that hangs then is ended, but never in the middle of a save (tools/hub_pipe_test)
if(WIN32 OR LINUX OR MACOS)
    set(HUB_PIPE_TEST tools/hub_pipe_test/main.cpp tools/hub_pipe_test/fakes.cpp runtime/log.cpp runtime/hub_link.cpp runtime/hub_gone.cpp)
    if(WIN32)
        add_executable(recomparch_hub_pipe_test ${HUB_PIPE_TEST} runtime/platform/win32/platform.cpp)
        target_link_libraries(recomparch_hub_pipe_test PRIVATE user32 shell32 winmm)
    else()
        add_executable(recomparch_hub_pipe_test ${HUB_PIPE_TEST} runtime/platform/linux/platform.cpp
                                                runtime/platform/linux/crash.cpp)
        target_link_libraries(recomparch_hub_pipe_test PRIVATE SDL3::SDL3 pthread)
        target_compile_options(recomparch_hub_pipe_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_hub_pipe_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    target_include_directories(recomparch_hub_pipe_test PRIVATE runtime ${CMAKE_BINARY_DIR}/game)   # (app_info.h)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_hub_pipe_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_hub_pipe_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    endif()
    set_target_properties(recomparch_hub_pipe_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_host_info_test: a Linux / Android crash report's "Computer:" lines (tools/host_info_test,
# runtime/platform/linux/host_info.cpp) are whole: no NUL byte from a char array std::format wrote
# whole (libc++, Android's, does; built with -stdlib=libc++ the test catches it).
if(LINUX)
    add_executable(recomparch_host_info_test tools/host_info_test/main.cpp runtime/platform/linux/host_info.cpp)
    target_include_directories(recomparch_host_info_test PRIVATE runtime)
    target_link_libraries(recomparch_host_info_test PRIVATE ${CMAKE_DL_LIBS})
    set_target_properties(recomparch_host_info_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                        RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                        RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_stack_test (Windows only): a thread or game fiber that runs out of stack still gets its
# crash handler, and a big unprobed frame just works (runtime/platform/win32/stack_reserve.h)
if(WIN32)
    add_executable(recomparch_stack_test tools/stack_test/main.cpp runtime/platform/win32/fiber.cpp
                                         runtime/platform/win32/stack_reserve.cpp runtime/platform/win32/host_info.cpp)
    target_include_directories(recomparch_stack_test PRIVATE runtime)
    target_compile_options(recomparch_stack_test PRIVATE /EHsc /utf-8 /std:c++latest)
    target_compile_definitions(recomparch_stack_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    set_target_properties(recomparch_stack_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_minidump_test: the player's folder and name taken out of a minidump and of a report's texts
# (runtime/minidump_private.cpp), on made-up ones and, on Windows, a real one of a copy of itself in a made-up user folder
if(WIN32 OR LINUX OR MACOS)
    add_executable(recomparch_minidump_test tools/minidump_test/main.cpp runtime/minidump_private.cpp)
    target_include_directories(recomparch_minidump_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_minidump_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_minidump_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(recomparch_minidump_test PRIVATE dbghelp user32 shell32)
    else()
        target_link_options(recomparch_minidump_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_minidump_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_cng_test (Windows only): the SHA-1 / MD5 wrappers' failure paths with the CNG hash calls
# replaced by ones that fail on demand (tools/platform_test/cng_*). The two wrappers are compiled through
# one-line files that include cng_fault.h first, so the replacement applies to this test's copy only.
if(WIN32)
    add_executable(recomparch_cng_test tools/platform_test/cng_test.cpp tools/platform_test/cng_fake.cpp
                                       tools/platform_test/cng_sha1.cpp tools/platform_test/cng_md5.cpp)
    target_include_directories(recomparch_cng_test PRIVATE runtime tools/platform_test)
    target_compile_options(recomparch_cng_test PRIVATE /EHsc /utf-8 /std:c++latest)
    target_compile_definitions(recomparch_cng_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(recomparch_cng_test PRIVATE bcrypt)
    set_target_properties(recomparch_cng_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_gx_fifo_test: the command processor's FIFO, its breakpoint and the FIFO reset
# (runtime/gx/gx_fifo.cpp, #included whole) driven by the register sequences games write
# (tools/gx_fifo_test)
if(WIN32 OR LINUX OR MACOS)
    add_executable(recomparch_gx_fifo_test tools/gx_fifo_test/main.cpp)
    target_include_directories(recomparch_gx_fifo_test PRIVATE runtime runtime/gx)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_gx_fifo_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_gx_fifo_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_gx_fifo_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_gx_fifo_test PRIVATE ${RECOMP_STATIC_CXX})
        target_link_libraries(recomparch_gx_fifo_test PRIVATE pthread)
    endif()
    set_target_properties(recomparch_gx_fifo_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                      RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                      RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_irq_test: the native interrupt dispatcher and handlers (runtime/audio/native_irq.cpp,
# #included whole) on a made-up OS: they take no more of the interrupted thread's stack than the
# console's, also nested (tools/irq_test, with address names of its own ahead of the build's)
if(WIN32 OR LINUX OR MACOS)
    add_executable(recomparch_irq_test tools/irq_test/main.cpp runtime/cpu/code_shape.cpp)
    target_include_directories(recomparch_irq_test BEFORE PRIVATE tools/irq_test)
    target_include_directories(recomparch_irq_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_irq_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_irq_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_irq_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_irq_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_irq_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_mmu_test: the disc and graphics natives (runtime/hw/native_dvd.cpp, runtime/gx/native_gx.cpp,
# #included whole) in a made-up game that pages its memory: never a page fault inside a native
# (tools/mmu_test, with address names of its own ahead of the build's)
if(WIN32 OR LINUX)
    add_executable(recomparch_mmu_test tools/mmu_test/main.cpp tools/mmu_test/gx.cpp runtime/cpu/code_shape.cpp)
    target_include_directories(recomparch_mmu_test BEFORE PRIVATE tools/mmu_test)
    target_include_directories(recomparch_mmu_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_mmu_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_mmu_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_mmu_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_mmu_test PRIVATE -static-libstdc++ -static-libgcc)
    endif()
    set_target_properties(recomparch_mmu_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_irq_time_test: when interrupts are taken inside a handler that switches them on
# (runtime/kernel/threads.cpp ppc_check_irq, #included whole), with a clock of its own (tools/irq_time_test)
if(WIN32 OR LINUX OR MACOS)
    add_executable(recomparch_irq_time_test tools/irq_time_test/main.cpp)
    target_include_directories(recomparch_irq_time_test BEFORE PRIVATE tools/irq_time_test)
    target_include_directories(recomparch_irq_time_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_irq_time_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_irq_time_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_irq_time_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_irq_time_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_irq_time_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_hot_code_test: pieces for code a game loads its own way (runtime/cpu/hot_code.cpp,
# #included whole), with a stand-in for the compiler (tools/hot_code_test)
if(WIN32 OR LINUX)
    add_executable(recomparch_hot_code_test tools/hot_code_test/main.cpp)
    target_include_directories(recomparch_hot_code_test BEFORE PRIVATE tools/hot_code_test)
    target_include_directories(recomparch_hot_code_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_hot_code_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_hot_code_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_hot_code_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_hot_code_test PRIVATE -static-libstdc++ -static-libgcc)
    endif()
    set_target_properties(recomparch_hot_code_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_module_code_test: which code runs for a linked module (runtime/cpu/cpu.cpp, #included
# whole), with stand-ins for the rest of the program and the SDK's linker (tools/module_code_test)
if(WIN32 OR LINUX)
    add_executable(recomparch_module_code_test tools/module_code_test/main.cpp)
    target_include_directories(recomparch_module_code_test BEFORE PRIVATE tools/module_code_test)
    target_include_directories(recomparch_module_code_test PRIVATE runtime)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_module_code_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_module_code_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_module_code_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_module_code_test PRIVATE -static-libstdc++ -static-libgcc)
    endif()
    set_target_properties(recomparch_module_code_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                  RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_renderer_test: the renderer (runtime/gx/renderer.cpp, #included whole so its file-private
# state is reachable) against recording stand-ins for the graphics backend, memory, config and the
# other subsystems it calls (tools/renderer_test): texture lookup incl. EFB copies, EFB peeks, bypass
# and display paths. Files it writes go to RENDERER_TEST_DIR or the system temp folder.
if(WIN32 OR LINUX OR MACOS)
    add_executable(recomparch_renderer_test tools/renderer_test/main.cpp tools/renderer_test/fakes.cpp)
    target_include_directories(recomparch_renderer_test PRIVATE runtime runtime/gx tools/renderer_test)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_renderer_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_renderer_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_renderer_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_renderer_test PRIVATE ${RECOMP_STATIC_CXX})
        target_link_libraries(recomparch_renderer_test PRIVATE pthread)
    endif()
    set_target_properties(recomparch_renderer_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                       RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                       RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_native_shader_test: every recorded shader key in GLSL, compiled with glslang
# (tools/native_shader_test; runtime/gx/shader_language.h).
if(WIN32 OR LINUX OR MACOS)
    add_executable(recomparch_native_shader_test tools/native_shader_test/main.cpp
        tools/native_shader_test/post_processing.cpp runtime/gx/native_shader.cpp runtime/gx/glsl_hlsl.cpp
        runtime/gx/quad_shaders.cpp
        runtime/gx/shader_language.cpp runtime/gx/shadergen.cpp runtime/gx/ubershader.cpp)
    target_include_directories(recomparch_native_shader_test PRIVATE runtime runtime/gx ${CMAKE_BINARY_DIR}/gx)
    target_link_libraries(recomparch_native_shader_test PRIVATE recomp_shadercross)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_native_shader_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_native_shader_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomparch_native_shader_test PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
        target_link_options(recomparch_native_shader_test PRIVATE ${RECOMP_STATIC_CXX})
        target_link_libraries(recomparch_native_shader_test PRIVATE pthread)
    endif()
    set_target_properties(recomparch_native_shader_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                            RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                            RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# ---------------------------------------------------------------- Sentry (sending reports)
# https://github.com/getsentry/sentry-native (MIT), downloaded at configure time. Only sends
# a report to the developers when the player presses Send (runtime/report_send.cpp: a crash
# report, or the launcher's "Report this game"); nothing is sent otherwise. No crash backend
# (the program's own handler makes the reports, kernel/crash.cpp; a minidump goes as a file)
# and no automatic sessions. Windows sends with Sentry's WinHTTP transport. Linux has none
# built in (SENTRY_TRANSPORT none): Sentry's curl transport would link libcurl into the
# program, which then wouldn't start without it, so report_send.cpp gives Sentry its own
# transport, which posts through the libcurl the program loads when needed
# (platform/linux/http.cpp). Android, the same with its own transport too, which posts through
# the app (platform/android/http.cpp).
# RECOMPARCH_SENTRY_DSN: the project reports go to (a DSN only allows sending events to it,
# so it is in the program, as Sentry intends); empty: no sending (the SENTRY_DSN environment
# variable still sets one, for a test).
set(RECOMPARCH_SENTRY_DSN
    "https://3450cb9aec53d0ccc0c5bb522cc2e329@o4512537928597504.ingest.us.sentry.io/4512537940525056"
    CACHE STRING "where the program sends the reports a player chooses to send (empty: none)")
if(WIN32 OR LINUX OR ANDROID OR MACOS)
    set(SENTRY_BACKEND none CACHE STRING "" FORCE)
    set(SENTRY_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(SENTRY_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(SENTRY_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    if(NOT WIN32)
        set(SENTRY_TRANSPORT none CACHE STRING "" FORCE)   # report_send.cpp's own transport
    endif()
    FetchContent_Declare(sentry
        URL https://github.com/getsentry/sentry-native/releases/download/0.17.7/sentry-native.zip
        URL_HASH SHA256=abd241373670bcdc35d8ecf8e557dd1555eb38e1e65e3925fdbe36265b9438bf
        DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
    FetchContent_MakeAvailable(sentry)
    # with clang-cl, sentry builds with -Werror -Wall, and a newer clang's warnings in its own
    # header (-Wc++-keyword: its C code naming wchar_t) would stop the build: warnings stay warnings
    if(MSVC AND CMAKE_C_COMPILER_ID STREQUAL "Clang")
        target_compile_options(sentry PRIVATE -Wno-error)
    endif()
endif()

# recomparch_crash_report_test: the texts of a crash report as the program writes them (runtime/crash_report.cpp):
# which game, and nowhere the name of the player's account
if(WIN32 OR LINUX)
    add_executable(recomparch_crash_report_test tools/crash_report_test/main.cpp runtime/crash_report.cpp runtime/consoles.cpp
                                                runtime/minidump_private.cpp)
    target_include_directories(recomparch_crash_report_test PRIVATE runtime ${CMAKE_BINARY_DIR}/game)   # (app_info.h)
    target_link_libraries(recomparch_crash_report_test PRIVATE recomp_installer)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_crash_report_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_crash_report_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(recomparch_crash_report_test PRIVATE user32 shell32)
    else()
        target_link_options(recomparch_crash_report_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_crash_report_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                          RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                          RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# recomparch_report_test: what is really sent when a player sends a report (runtime/report_send.cpp), caught
# on this computer and searched for names. The program's own address isn't compiled in: nothing goes to Sentry
if(WIN32 OR LINUX)
    add_executable(recomparch_report_test tools/report_test/main.cpp runtime/report_send.cpp runtime/minidump_private.cpp)
    target_include_directories(recomparch_report_test PRIVATE runtime ${CMAKE_BINARY_DIR}/game)
    target_compile_definitions(recomparch_report_test PRIVATE RECOMP_SENTRY_DSN="")
    target_link_libraries(recomparch_report_test PRIVATE sentry::sentry)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_report_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_report_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(recomparch_report_test PRIVATE user32 ws2_32)
    else()
        target_link_options(recomparch_report_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_report_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()

# The program holds no game code: each game's code is a library (game_code/<game>.dll, .so
# on Linux) built from the player's own disc (runtime/cpu/game_dll.cpp loads it; the
# launcher builds it, runtime/cpu/game_build.cpp). Here: game_addr_names.inc, the union of
# every recipe's address names (the GA enum), and, for a development build, the library of
# each game whose code tools/build_generated.py has already made in generated/<game>/.
set(ADDR_NAMES "")
set(GENERATED_GAMES "")
file(MAKE_DIRECTORY ${CMAKE_SOURCE_DIR}/generated)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/generated)
# The GA enum (runtime/game_addrs.h) holds the address names of EVERY recipe of this core,
# also games not built in: shared runtime code names game functions (e.g. the PAD HLE's
# PADRead, only in Zero Gravity's list; the sword motion's functions, only in Black Knight's),
# and must compile in every standalone build. A name the running game doesn't have is 0
# (runtime/region.cpp), so its override is simply never called.
foreach(json ${SUPPORTED_JSONS})
    get_filename_component(dir ${json} DIRECTORY)
    file(STRINGS ${dir}/game_addrs.txt lines)
    foreach(line ${lines})
        string(REGEX MATCH "^[A-Za-z_][A-Za-z0-9_]*" name "${line}")
        if(name AND NOT name IN_LIST ADDR_NAMES)
            list(APPEND ADDR_NAMES ${name})
        endif()
    endforeach()
endforeach()
# ...and the names the runtime overrides that no recipe here has (found in local recipes)
file(STRINGS ${CMAKE_SOURCE_DIR}/recipes/runtime_names.txt lines)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/recipes/runtime_names.txt)
foreach(line ${lines})
    string(REGEX MATCH "^[A-Za-z_][A-Za-z0-9_]*" name "${line}")
    if(name AND NOT name IN_LIST ADDR_NAMES)
        list(APPEND ADDR_NAMES ${name})
    endif()
endforeach()
# ...and the SDK names of the SDK masters (recipes/sdk_masters/*.txt, one game per SDK build):
# a recipe leaves out the SDK addresses the build's own search finds (tools/game_addrs.py
# finder_fill, tools/recipe_guard.py), so its game_addrs.txt alone no longer names them all
file(GLOB SDK_MASTERS ${CMAKE_SOURCE_DIR}/recipes/sdk_masters/*.txt)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${SDK_MASTERS} ${CMAKE_SOURCE_DIR}/recipes/sdk_masters)
foreach(master ${SDK_MASTERS})
    file(STRINGS ${master} lines)
    foreach(line ${lines})
        string(REGEX MATCH "^[A-Za-z_][A-Za-z0-9_]*" name "${line}")
        if(name AND NOT name IN_LIST ADDR_NAMES)
            list(APPEND ADDR_NAMES ${name})
        endif()
    endforeach()
endforeach()
foreach(json ${GAME_JSONS})
    get_filename_component(dir ${json} DIRECTORY)
    get_filename_component(id ${dir} NAME)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/generated/${id})
    if(EXISTS ${CMAKE_SOURCE_DIR}/generated/${id}/sources.txt)
        list(APPEND GENERATED_GAMES ${id})
    endif()
endforeach()
set(NAMES_INC "")
foreach(name ${ADDR_NAMES})
    string(APPEND NAMES_INC "GAME_ADDR_NAME(${name})\n")
endforeach()
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/game/game_addr_names.inc CONTENT "${NAMES_INC}")
if(GENERATED_GAMES)
    message(STATUS "Game code built with the program (generated/<game>/ is there): ${GENERATED_GAMES}")
else()
    message(STATUS "No game code here yet: the program builds it from the installed disc (launcher), "
                   "or run tools/build_generated.py and build again")
endif()
if(EXTERNAL_GAMES)
    message(STATUS "Games played from their console family library (cores/x360, cores/xbox): ${EXTERNAL_GAMES}")
endif()

if(NOT WIN32 AND NOT LINUX AND NOT ANDROID AND NOT MACOS)
    message(STATUS "The runtime builds for Windows, Linux, macOS and Android only: skipped on ${CMAKE_SYSTEM_NAME}")
    return()
endif()

# ---------------------------------------------------------------- runtime
# shared sources plus one platform's code
# from runtime/platform/ (picked below)
file(GLOB_RECURSE RUNTIME_SOURCES CONFIGURE_DEPENDS runtime/*.cpp)
# (runtime/retro_vb: the Virtual Boy, a library of its own: cmake/vb.cmake)
list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/retro_vb/")
# (consoles in preparation: only the tests use these files today. A folder that isn't there yet does no harm.
# A console that gets a library of its own stays in this list: its own .cmake file names its files, and
# without the line here they would be built into the program as well)
foreach(console arm dreamcast n3ds n64 ps2 ps3 psp vita)
    list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/${console}/")
endforeach()
list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/(install|platform)/")
# (libraries of their own: cmake/retro.cmake, cmake/sameboy.cmake, cmake/blastem.cmake, cmake/beetle-psx.cmake)
list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/(retro|gameboy|retro_sega|ps1)/")
# (the Kinect driver library's own files: cmake/kinect.cmake)
list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/motion/kinect_driver/")
# (consoles on MesenCE's chips: libraries of their own, cmake/mesen.cmake, snes_family.cmake and mesen_nes.cmake)
list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/retro_mesen/")
# (the Saturn family is a library of its own: cmake/saturn.cmake)
list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/saturn/")
# (the disc image reader is a library of its own, recomp_disc: cmake/disc.cmake. Only it knows where libchdr lies)
list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/disc/")
# compiled into each game's library, not into the program (tools/build_game_dll.py)
list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/(game|hot)_dll_support[.]cpp$")
# (built into each console's library: cmake/library_consoles.cmake)
list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/family/library_build[.]cpp$")
# the Nintendo DS: a library of its own (cmake/nds.cmake), linked further below
list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/nds/")
# the Wii U's system: a library of its own (cmake/cafe.cmake), and recomparch_cafe_test
list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/cafe/")
if(WIN32)
    file(GLOB PLATFORM_SOURCES CONFIGURE_DEPENDS runtime/platform/win32/*.cpp)
elseif(ANDROID)
    # Android: the POSIX files of platform/linux, and platform/android for what SDL does there
    file(GLOB PLATFORM_SOURCES CONFIGURE_DEPENDS runtime/platform/android/*.cpp)
    list(FILTER PLATFORM_SOURCES EXCLUDE REGEX "/no_disc[.]cpp$")   # (in recomp_installer)
    foreach(f platform fiber memory net md5 host_info crash image_decode)   # (http: platform/android's)
        list(APPEND PLATFORM_SOURCES ${CMAKE_SOURCE_DIR}/runtime/platform/linux/${f}.cpp)
    endforeach()
    # the desktop hub and its dialogs (the app has its own screens); the game list's pictures
    # (ui/game_art.cpp: disc banners, no UI of its own) are the app's too, as is what both say about
    # a game and about the files in a folder
    list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/ui/|/runtime/install_ui[.]cpp$")
    foreach(f game_art game_status found_games)
        list(APPEND RUNTIME_SOURCES ${CMAKE_SOURCE_DIR}/runtime/ui/${f}.cpp)
    endforeach()
elseif(MACOS)
    # macOS: platform/linux, except what platform/macos has its own version of and the HLSL
    # compiler's Direct3D face (d3dcompiler.cpp: the D3D11 backend's)
    file(GLOB PLATFORM_SOURCES CONFIGURE_DEPENDS runtime/platform/linux/*.cpp runtime/platform/macos/*.cpp)
    list(FILTER PLATFORM_SOURCES EXCLUDE REGEX "/linux/(bluetooth|host_info|image_decode|d3dcompiler)[.]cpp$")
else()
    file(GLOB PLATFORM_SOURCES CONFIGURE_DEPENDS runtime/platform/linux/*.cpp)
endif()
# (sha1.cpp is already compiled into recomp_installer; film_codec.cpp belongs to the consoles' libraries that play films)
list(FILTER PLATFORM_SOURCES EXCLUDE REGEX "/(sha1|film_codec)[.]cpp$")
# linux/md5.cpp includes rcheevos' rhash/md5.h (Deutsch's MD5; Linux and Android): its folder for that file only
set_source_files_properties(runtime/platform/linux/md5.cpp PROPERTIES INCLUDE_DIRECTORIES ${rcheevos_SOURCE_DIR}/src)
list(APPEND RUNTIME_SOURCES ${PLATFORM_SOURCES})
# the webcam's capture backend for this platform (runtime/motion, batch 14)
if(WIN32)
    recomp_motion_sources(RUNTIME_SOURCES win32)
elseif(ANDROID)
    recomp_motion_sources(RUNTIME_SOURCES android)
elseif(LINUX)
    recomp_motion_sources(RUNTIME_SOURCES v4l2)
else()
    recomp_motion_sources(RUNTIME_SOURCES none)
endif()
# Dolphin's DSP core and interpreter (runtime/audio/dsp_lle, the DSP emulated at the instruction
# level): their includes are Dolphin's ("Common/...", "Core/DSP/..."), rooted at that folder, for
# those files only
file(GLOB_RECURSE DSP_LLE_SOURCES CONFIGURE_DEPENDS runtime/audio/dsp_lle/*.cpp)
set_source_files_properties(${DSP_LLE_SOURCES} PROPERTIES INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/runtime/audio/dsp_lle)
# (the recompiled boot ROM is built as a game library's programs are: against aot/dll_shim's own
# versions of a few of those headers, which come first)
set_source_files_properties(${CMAKE_SOURCE_DIR}/runtime/audio/dsp_lle/aot/dsp_rom_aot.cpp PROPERTIES INCLUDE_DIRECTORIES
    "${CMAKE_SOURCE_DIR}/runtime/audio/dsp_lle/aot/dll_shim;${CMAKE_SOURCE_DIR}/runtime/audio/dsp_lle")
# The AX HLE (Dolphin's, runtime/audio/ax*.cpp) uses the DSP core's sample accelerator
# (Core/DSP/DSPAccelerator.h), whose includes are rooted there too
set_source_files_properties(${CMAKE_SOURCE_DIR}/runtime/audio/ax.cpp ${CMAKE_SOURCE_DIR}/runtime/audio/ax_gc.cpp
    PROPERTIES INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/runtime/audio/dsp_lle)
# The game's renderers (gx/gfx.h's backends), all in the one program and chosen when the game
# starts (Display > GameCube / Wii > Backend, as Dolphin's; Auto takes the first one this
# computer can use): Windows and Linux Direct3D 11 (Linux: on dxvk-native), Vulkan and
# OpenGL 4.5 (SPIR-V shaders); Android Vulkan. Each draws the in-game overlay (ui/overlay.h) with
# ImGui's renderer for its API, where ImGui is built (not Android).
# The hub's own window draws with Direct3D 11 on Windows and Linux either way.
if(ANDROID OR MACOS)   # (macOS: through MoltenVK)
    set(RECOMP_GFX_BACKENDS vulkan)
elseif(WIN32)
    set(RECOMP_GFX_BACKENDS d3d11 vulkan opengl)
else()
    set(RECOMP_GFX_BACKENDS d3d11 vulkan opengl)
endif()
if(NOT "d3d11" IN_LIST RECOMP_GFX_BACKENDS)
    list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/gx/(gfx_d3d11|video_d3d11)[.]cpp$")
endif()
if(NOT "vulkan" IN_LIST RECOMP_GFX_BACKENDS)
    list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/gx/gfx_vulkan[.]cpp$")
endif()
if(NOT "opengl" IN_LIST RECOMP_GFX_BACKENDS)
    list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/gx/gfx_opengl[.]cpp$")
endif()
if(ANDROID)   # (no ImGui: no in-game overlay, ui/overlay.h)
    list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "/runtime/ui/overlay[.]cpp$")
endif()
message(STATUS "Game renderers: ${RECOMP_GFX_BACKENDS}")
if(ANDROID)
    add_library(RecompArch SHARED ${RUNTIME_SOURCES})   # librecomparch.so, for the app
else()
    add_executable(RecompArch ${RUNTIME_SOURCES})
endif()
foreach(gfx ${RECOMP_GFX_BACKENDS})
    string(TOUPPER ${gfx} GFX)
    target_compile_definitions(RecompArch PRIVATE RECOMP_GFX_HAS_${GFX})   # (gx/gfx_backend.cpp's list)
endforeach()
if(NOT ANDROID)
    target_compile_definitions(RecompArch PRIVATE RECOMP_HAS_OVERLAY)   # (ui/overlay.h)
endif()
if(MACOS)
    target_compile_definitions(RecompArch PRIVATE RECOMP_UI_SDL)   # (ui/ui_gfx.h)
endif()
# runtime/cpu/host_fma.h first in every C++ file of the program: the program's own fused
# multiply-add (the same bits on every machine, also where the C library's fma is a software
# routine) is then the one the interpreter and FloatRules.h's shared single-precision rule
# compile with, in every file alike (FLOATRULES_FMA). Joined forms (/FI<file>, -include<file>):
# CMake drops a repeated separate "-include", and Linux has one for compat.h already.
if(MSVC_FRONTEND)
    target_compile_options(RecompArch PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/FI${CMAKE_SOURCE_DIR}/runtime/cpu/host_fma.h>)
else()
    target_compile_options(RecompArch PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-include${CMAKE_SOURCE_DIR}/runtime/cpu/host_fma.h>)
endif()
target_include_directories(RecompArch SYSTEM PRIVATE ${vulkan_headers_SOURCE_DIR}/include)
if(WIN32)
    target_include_directories(RecompArch SYSTEM PRIVATE ${vkd3d_src_SOURCE_DIR}/include)
    # (the backends load the DLL: gx/vkd3d_util.cpp); copied next to the program when given
    if(RECOMP_VKD3D_DLL)
        add_custom_command(TARGET RecompArch POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${RECOMP_VKD3D_DLL} ${RECOMP_OUT_DIR}/libvkd3d-shader-1.dll
            COMMAND ${CMAKE_COMMAND} -E make_directory ${RECOMP_OUT_DIR}/licenses
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${vkd3d_src_SOURCE_DIR}/LICENSE ${RECOMP_OUT_DIR}/licenses/vkd3d-shader-LICENSE.txt
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${vkd3d_src_SOURCE_DIR}/COPYING ${RECOMP_OUT_DIR}/licenses/vkd3d-shader-COPYING.txt
            VERBATIM)
        message(STATUS "vkd3d-shader for Vulkan/OpenGL: ${RECOMP_VKD3D_DLL}")
    else()
        message(STATUS "vkd3d-shader for Vulkan/OpenGL: none given (RECOMP_VKD3D_DLL): those two say it is missing")
    endif()
endif()
target_include_directories(RecompArch PRIVATE runtime runtime/cpu)
# Dolphin's post-processing shaders, built in (postprocess_shaders.inc, for gx/postprocess.cpp)
include(cmake/postprocess_shaders.cmake)
# Dolphin's graphics mods, built in (graphic_mods.inc, for gx/graphics_mods.cpp)
include(cmake/graphic_mods.cmake)
target_include_directories(RecompArch PRIVATE ${CMAKE_BINARY_DIR}/gx)
# mGBA, for the integrated GBA (hw/gba_core.cpp; cmake/mgba.cmake): every platform, as in
# Dolphin (its USE_MGBA is on for Android too)
include(cmake/mgba.cmake)
target_link_libraries(RecompArch PRIVATE mgba)
if(NOT ANDROID)
    # recomparch_gba_save_test: a GBA cartridge's save file, also on a disk that takes nothing more (tools/gba_save_test)
    add_executable(recomparch_gba_save_test tools/gba_save_test/main.cpp runtime/hw/gba_save.cpp)
    target_include_directories(recomparch_gba_save_test PRIVATE runtime)
    target_compile_definitions(recomparch_gba_save_test PRIVATE RECOMP_HAS_MGBA)
    target_link_libraries(recomparch_gba_save_test PRIVATE mgba)
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_gba_save_test PRIVATE /EHsc /utf-8 /std:c++latest)
    else()
        target_link_options(recomparch_gba_save_test PRIVATE ${RECOMP_STATIC_CXX})
    endif()
    set_target_properties(recomparch_gba_save_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                     RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()
# the Game Boy (runtime/gameboy, cmake/sameboy.cmake), the Game Boy Advance (cmake/gba.cmake, on mGBA), the Genesis (runtime/retro_sega,
# cmake/blastem.cmake) and the PlayStation (runtime/ps1, cmake/beetle-psx.cmake); not in the Android app yet
if(NOT ANDROID)
    include(cmake/beetle-psx.cmake)
    include(cmake/gba.cmake)
    include(cmake/vb.cmake)
    target_link_libraries(RecompArch PRIVATE recomp_gameboy recomp_gba recomp_nes recomp_snes recomp_genesis recomp_vb recomp_ps1)
    # the Nintendo DS (runtime/nds, cmake/nds.cmake); a game's compiled code is a library of its own
    # (tools/build_rom_code.py core_nds), without one it plays interpreted. (The tests above may have made recomp_nds already)
    if(NOT TARGET recomp_nds)
        include(cmake/nds.cmake)
    endif()
    target_link_libraries(RecompArch PRIVATE recomp_nds)
endif()
target_compile_definitions(RecompArch PRIVATE RECOMP_HAS_MGBA)
# recomparch_gba_test: recompiled Game Boy Advance code (tools/gameboy/gba_recomp.py, runtime/gameboy/gba_exec.c)
# against mGBA's own processor loop, compared after every instruction, on programs made here (tools/gba_test)
if(NOT ANDROID AND Python3_FOUND)
    recomp_gba_family_test(${RECOMP_OUT_DIR})   # (recomparch_gba_family_test: the family driven by a made-up hub)
    set(GBA_TEST_DIR ${CMAKE_BINARY_DIR}/gba_test)
    set(RECOMP_GBA_TEST_ROMS "" CACHE PATH "recomparch_gba_test: a folder with other free test programs, compared too")
    execute_process(COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/gba_test/make_tests.py --out ${GBA_TEST_DIR} --seeds 3
                    --also=${RECOMP_GBA_TEST_ROMS} COMMAND_ERROR_IS_FATAL ANY)
    file(GLOB GBA_TEST_CODE ${GBA_TEST_DIR}/code/*.c)
    file(GLOB GBA_TEST_TOOLS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tools/arm/*.py)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS tools/gba_test/make_tests.py
                 tools/gameboy/gba_recomp.py ${GBA_TEST_TOOLS})
    add_executable(recomparch_gba_test tools/gba_test/main.c runtime/gameboy/gba_exec.c runtime/retro/retro_code.c ${GBA_TEST_CODE})
    target_include_directories(recomparch_gba_test PRIVATE tools/gba_test runtime/gameboy)
    target_compile_definitions(recomparch_gba_test PRIVATE GBA_TEST_ROMS="${GBA_TEST_DIR}/roms")
    target_link_libraries(recomparch_gba_test PRIVATE mgba)
    target_compile_options(recomparch_gba_test PRIVATE -w)
    set_target_properties(recomparch_gba_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                              RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                              RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()
if(NOT ANDROID)
    # libusb, for Wii USB passthrough (ios/usb/libusb_device.cpp, cmake/libusb.cmake); __LIBUSB__
    # turns the passthrough code on, as Dolphin's CMake does
    include(cmake/libusb.cmake)
    target_link_libraries(RecompArch PRIVATE usb)
    target_compile_definitions(RecompArch PRIVATE __LIBUSB__)
    if(WIN32)
        target_link_libraries(RecompArch PRIVATE cfgmgr32)   # (USB device names: usb_utils.cpp)
    endif()
    # The Kinect driver library (batch 13, cmake/kinect.cmake): built with the program, never
    # linked into it; the program loads it only when the player chose a Kinect for a game
    if(WIN32 OR (UNIX AND NOT APPLE))
        include(cmake/kinect.cmake)
        add_dependencies(RecompArch recomparch_kinect)
    endif()
endif()
# A development build also builds the library of each game whose code is in generated/,
# into <out>/game_code/ where the program looks for it, with the same script the launcher
# uses on a player's PC (tools/build_game_dll.py: Visual Studio's or the PATH's clang).
# Incremental: only changed files are compiled again (a second or so when nothing changed).
# Off for the program that gets published (tools/package_all.ps1 -Publish): its folder must
# hold no game code, so none is built next to it.
option(RECOMP_BUILD_GAME_CODE "Also build each game's code library from generated/<game>/" ON)
find_package(Python3 3.10 COMPONENTS Interpreter)
if(GENERATED_GAMES AND RECOMP_BUILD_GAME_CODE)
    if(Python3_FOUND)
        if(WIN32)
            set(GAME_LIB_EXT .dll)
        elseif(MACOS)
            set(GAME_LIB_EXT .dylib)
        else()
            set(GAME_LIB_EXT .so)
        endif()
        foreach(id ${GENERATED_GAMES})
            # where the program looks for it (runtime/cpu/game_dll.cpp GameDll_Path): a program
            # with several games (the hub) in the game's own folder, games/<folder>/game_code/
            if(GAME_COUNT GREATER 1 AND GAME_FOLDER_${id})
                set(lib_dir ${RECOMP_OUT_DIR}/games/${GAME_FOLDER_${id}}/game_code)
            else()
                set(lib_dir ${RECOMP_OUT_DIR}/game_code)
            endif()
            add_custom_target(game_code_${id} ALL
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/build_game_dll.py --game ${id}
                        --out ${lib_dir}/${id}${GAME_LIB_EXT} --objs ${CMAKE_BINARY_DIR}/game_code/${id}.objs
                WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                COMMENT "Game code library: ${id}"
                USES_TERMINAL VERBATIM)
        endforeach()
    else()
        message(WARNING "Python 3.10+ not found: the game code libraries aren't built (tools/build_game_dll.py)")
    endif()
endif()
# version string: the text the program displays for its version, made again each build
set(RECOMP_VERSION_CPP ${CMAKE_BINARY_DIR}/recomp_version.cpp)
add_custom_target(recomp_version
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DVERSION_OUT=${RECOMP_VERSION_CPP}
            -P ${CMAKE_SOURCE_DIR}/tools/version.cmake
    BYPRODUCTS ${RECOMP_VERSION_CPP} VERBATIM)
target_sources(RecompArch PRIVATE ${RECOMP_VERSION_CPP})
add_dependencies(RecompArch recomp_version)
# the stamp a game code library made from these sources has (tools/code_stamp.py), so the
# launcher can tell an older one and offer to build it again; checked on every build, the
# file is only rewritten when a stamp changed. Without Python: an empty table (no check).
set(RECOMP_CODE_STAMPS_CPP ${CMAKE_BINARY_DIR}/code_stamps.cpp)
if(Python3_FOUND)
    add_custom_target(recomp_code_stamps
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/code_stamp.py --cpp ${RECOMP_CODE_STAMPS_CPP}
        BYPRODUCTS ${RECOMP_CODE_STAMPS_CPP} VERBATIM)
    add_dependencies(RecompArch recomp_code_stamps)
    if(NOT EXISTS ${RECOMP_CODE_STAMPS_CPP})   # (a source must exist when the build is generated)
        execute_process(COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/code_stamp.py --cpp ${RECOMP_CODE_STAMPS_CPP})
    endif()
else()
    file(WRITE ${RECOMP_CODE_STAMPS_CPP} "struct CodeStamp { const char* game; const char* stamp; };\n"
                                      "extern const CodeStamp g_codeStamps[] = { { nullptr, nullptr } };\n")
endif()
target_sources(RecompArch PRIVATE ${RECOMP_CODE_STAMPS_CPP})
# the same for the small consoles' games (tools/build_rom_code.py, runtime/cpu/rom_build.cpp)
set(RECOMP_ROM_STAMPS_CPP ${CMAKE_BINARY_DIR}/rom_stamps.cpp)
if(Python3_FOUND)
    add_custom_target(recomp_rom_stamps
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/build_rom_code.py --stamps-cpp ${RECOMP_ROM_STAMPS_CPP}
        BYPRODUCTS ${RECOMP_ROM_STAMPS_CPP} VERBATIM)
    add_dependencies(RecompArch recomp_rom_stamps)
    if(NOT EXISTS ${RECOMP_ROM_STAMPS_CPP})
        execute_process(COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/build_rom_code.py --stamps-cpp ${RECOMP_ROM_STAMPS_CPP})
    endif()
else()
    file(WRITE ${RECOMP_ROM_STAMPS_CPP} "struct RomStamp { const char* core; const char* stamp; };\n"
                                       "extern const RomStamp g_romStamps[] = { { nullptr, nullptr } };\n")
endif()
target_sources(RecompArch PRIVATE ${RECOMP_ROM_STAMPS_CPP})
if(WIN32)
    # hid + setupapi: real Wii Remotes (runtime/platform/win32/hid.cpp); bthprops: connecting them
    # (runtime/platform/win32/bluetooth.cpp); SDL3: non-XInput controllers; ws2_32: the DSU
    # motion client's UDP socket (runtime/platform/win32/net.cpp); winusb: a GameCube adapter
    # given the WinUSB driver with Zadig (runtime/platform/win32/usb.cpp); opengl32: WGL, the
    # OpenGL backend's window context (runtime/platform/win32/window.cpp)
    target_link_libraries(RecompArch PRIVATE recomp_installer imgui recomp_archive recomp_json recomp_xdelta winhttp windowscodecs bcrypt d3d11 dxgi d3dcompiler xinput SDL3::SDL3-static winmm ole32 uuid shell32 xaudio2 dbghelp hid setupapi bthprops ws2_32 winusb opengl32 d2d1)
elseif(ANDROID)
    # log: logcat; android: the app's surface; aaudio: sound (Vulkan is loaded at run time)
    target_link_libraries(RecompArch PRIVATE recomp_installer recomp_archive recomp_json recomp_xdelta vkd3d_shader log android aaudio dl m
                                         camera2ndk mediandk)   # (the webcam: runtime/motion/camera_capture_android.cpp)
    # every symbol defined (a shared library otherwise links with missing ones)
    target_link_options(RecompArch PRIVATE -Wl,--no-undefined)
else()
    target_link_libraries(RecompArch PRIVATE recomp_installer imgui recomp_archive recomp_json recomp_xdelta SDL3::SDL3 vkd3d_shader pthread dl)
    if(LINUX)
        target_link_libraries(RecompArch PRIVATE dxvk)
    else()   # macOS: decoding pictures (platform/macos/image_decode.cpp)
        target_link_libraries(RecompArch PRIVATE "-framework CoreFoundation" "-framework CoreGraphics" "-framework ImageIO")
    endif()
endif()
target_link_libraries(RecompArch PRIVATE recomp_monocypher)   # signed updates (runtime/update/)
# the webcam's pose estimator: ONNX Runtime's headers (its library is loaded at run time, never
# linked: runtime/motion/pose_onnx.cpp; cmake/pose.cmake)
recomp_pose_target(RecompArch)
# sending reports the player chooses to send (runtime/report_send.cpp)
target_link_libraries(RecompArch PRIVATE sentry::sentry)
# post-processing shaders, GLSL to HLSL (runtime/gx/glsl_hlsl.cpp)
target_link_libraries(RecompArch PRIVATE recomp_shadercross)
target_compile_definitions(RecompArch PRIVATE RECOMP_SENTRY_DSN="${RECOMPARCH_SENTRY_DSN}")
# out/ is where the packaging scripts and the shader cache look for the program
if(ANDROID)
    set(APP_NAME recomparch)   # (librecomparch.so; the app's log and files keep RecompArch's names)
endif()
set_target_properties(RecompArch PROPERTIES OUTPUT_NAME ${APP_NAME} LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
# RecompArch-Updater: installs an update the hub downloaded, while the hub is closed
# (tools/recomparch_updater/main.cpp, runtime/ui/updater.h); built with the program and
# shipped next to it. No libraries beside it: it must run whatever an update has replaced already.
if(NOT ANDROID)   # (the app updates as an app does)
add_executable(RecompArch-Updater WIN32 tools/recomparch_updater/main.cpp runtime/update/apply.cpp)
target_include_directories(RecompArch-Updater PRIVATE runtime)
target_link_libraries(RecompArch-Updater PRIVATE recomp_json)
if(WIN32)
    target_sources(RecompArch-Updater PRIVATE data/icons/recomparch.rc)   # RecompArch's icon
elseif(LINUX)
    target_link_options(RecompArch-Updater PRIVATE ${RECOMP_STATIC_CXX})
endif()
if(MSVC_FRONTEND)
    target_compile_options(RecompArch-Updater PRIVATE /EHsc /utf-8)
endif()
set_target_properties(RecompArch-Updater PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                                    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                                    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
add_dependencies(RecompArch RecompArch-Updater)
endif()
# the licences of the libraries inside the program, gathered next to it in out/licenses
# (tools/package.ps1 ships that folder with the program)
set(RECOMP_LICENSES ${CMAKE_BINARY_DIR}/licenses)
file(DOWNLOAD https://raw.githubusercontent.com/encounter/nod/v2.0.0-alpha.12/LICENSE-MIT
     ${RECOMP_LICENSES}/nod-LICENSE-MIT.txt
     EXPECTED_HASH SHA256=544ffe9befaefa6b59ab1fdde58789069ba7c1b65432bdea273a16b2117909b7)
file(DOWNLOAD https://raw.githubusercontent.com/nlohmann/json/v3.12.0/LICENSE.MIT
     ${RECOMP_LICENSES}/nlohmann-json-LICENSE.MIT.txt
     EXPECTED_HASH SHA256=46a65cffd1ea955132d95a8dd921640714a8d6b537d2e4e482d31145ae95b603)
add_custom_command(TARGET RecompArch POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${RECOMP_OUT_DIR}/licenses
    COMMAND ${CMAKE_COMMAND} -E copy ${RECOMP_LICENSES}/nod-LICENSE-MIT.txt ${RECOMP_LICENSES}/nlohmann-json-LICENSE.MIT.txt
            ${RECOMP_OUT_DIR}/licenses/
    # the boot ROM font the runtime gives GameCube games is drawn from DejaVu Sans (runtime/hw/exi.cpp)
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/runtime/hw/rom_font_LICENSE.txt ${RECOMP_OUT_DIR}/licenses/rom-font-DejaVu-LICENSE.txt
    # and the font it gives Dreamcast programs from DejaVu and Noto Sans CJK (runtime/dreamcast/dc_font.cpp)
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/runtime/dreamcast/dc_font_LICENSE.txt ${RECOMP_OUT_DIR}/licenses/dreamcast-font-LICENSE.txt
    COMMAND ${CMAKE_COMMAND} -E copy ${RECOMP_DEPS_PREFIX}/libarchive/src/recomp_libarchive/COPYING ${RECOMP_OUT_DIR}/licenses/libarchive-COPYING.txt
    COMMAND ${CMAKE_COMMAND} -E copy ${RECOMP_DEPS_PREFIX}/zlib/src/recomp_zlib/LICENSE ${RECOMP_OUT_DIR}/licenses/zlib-LICENSE.txt
    COMMAND ${CMAKE_COMMAND} -E copy ${RECOMP_RCHEEVOS_LICENSE} ${RECOMP_OUT_DIR}/licenses/rcheevos-LICENSE.txt
    COMMAND ${CMAKE_COMMAND} -E copy ${RECOMP_MONOCYPHER_LICENSE} ${RECOMP_OUT_DIR}/licenses/Monocypher-LICENCE.txt
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/runtime/disc/libchdr_LICENSES.txt ${RECOMP_OUT_DIR}/licenses/libchdr-LICENSES.txt
    COMMAND ${CMAKE_COMMAND} -E copy ${RECOMP_GLSLANG_LICENSE} ${RECOMP_OUT_DIR}/licenses/glslang-LICENSE.txt
    COMMAND ${CMAKE_COMMAND} -E copy ${RECOMP_SPIRV_CROSS_LICENSE} ${RECOMP_OUT_DIR}/licenses/SPIRV-Cross-LICENSE-MIT.txt
    COMMAND ${CMAKE_COMMAND} -E copy ${RECOMP_DEPS_PREFIX}/xz/src/recomp_lzma/COPYING.0BSD ${RECOMP_OUT_DIR}/licenses/liblzma-COPYING.0BSD.txt
    COMMAND ${CMAKE_COMMAND} -E copy ${xdelta_SOURCE_DIR}/xdelta3/COPYING ${RECOMP_OUT_DIR}/licenses/xdelta3-COPYING.txt
    # (the Apache-2.0 xdelta3's licence from older builds: that version isn't in the program any more)
    COMMAND ${CMAKE_COMMAND} -E rm -f ${RECOMP_OUT_DIR}/licenses/xdelta3-LICENSE.txt
    VERBATIM)
# mGBA's licence (MPL-2.0), with the program that has it in (cmake/mgba.cmake)
if(RECOMP_MGBA_LICENSE)
    add_custom_command(TARGET RecompArch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy ${RECOMP_MGBA_LICENSE} ${RECOMP_OUT_DIR}/licenses/mGBA-LICENSE.txt
        VERBATIM)
endif()
# SameBoy's licence (Expat), likewise (cmake/sameboy.cmake)
if(RECOMP_SAMEBOY_LICENSE AND NOT ANDROID)
    add_custom_command(TARGET RecompArch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy ${RECOMP_SAMEBOY_LICENSE} ${RECOMP_OUT_DIR}/licenses/SameBoy-LICENSE.txt
        VERBATIM)
endif()
# BlastEm's (GPL-3.0-or-later), likewise (cmake/blastem.cmake)
if(RECOMP_BLASTEM_LICENSE AND NOT ANDROID)
    add_custom_command(TARGET RecompArch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy ${RECOMP_BLASTEM_LICENSE} ${RECOMP_OUT_DIR}/licenses/BlastEm-COPYING.txt
        VERBATIM)
endif()
# The Virtual Boy's: whose files it is made from (Beetle VB, GPL-2.0-or-later; Blip_Buffer, LGPL-2.1), and the LGPL's text
if(NOT ANDROID)
    add_custom_command(TARGET RecompArch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${RECOMP_OUT_DIR}/licenses
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/data/licenses/Beetle-VB.txt ${RECOMP_OUT_DIR}/licenses/
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/runtime/nds/melonds/blip-buf/license.txt ${RECOMP_OUT_DIR}/licenses/blip_buf-LICENSE.txt
        VERBATIM)
endif()
# Beetle PSX's (GPL-2.0) and that of libretro's helpers in it (MIT), likewise (cmake/beetle-psx.cmake)
if(RECOMP_BEETLE_PSX_LICENSE AND NOT ANDROID)
    add_custom_command(TARGET RecompArch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy ${RECOMP_BEETLE_PSX_LICENSE} ${RECOMP_OUT_DIR}/licenses/Beetle-PSX-COPYING.txt
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/runtime/ps1/core/libretro-common-LICENSE.txt ${RECOMP_OUT_DIR}/licenses/
        VERBATIM)
endif()
# melonDS's (GPL-3.0) and that of the free BIOS built into it (FreeBIOS, BSD-2-Clause), likewise (runtime/nds/melonds, cmake/nds.cmake)
if(NOT ANDROID)
    add_custom_command(TARGET RecompArch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/runtime/nds/melonds/LICENSE ${RECOMP_OUT_DIR}/licenses/melonDS-LICENSE.txt
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/runtime/nds/melonds/freebios/drastic_bios_readme.txt ${RECOMP_OUT_DIR}/licenses/FreeBIOS-LICENSE.txt
        VERBATIM)
endif()
# The NES's and the SNES's (cmake/mesen_nes.cmake, mesen.cmake): MesenCE's licence (GPL-3.0) and where its source is, blip_buf's (LGPL-2.1; the same
# library and text as melonDS's copy) and magic_enum's notice (MIT), likewise
if(RECOMP_MESEN_LICENSE AND NOT ANDROID)
    add_custom_command(TARGET RecompArch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${RECOMP_OUT_DIR}/licenses
        COMMAND ${CMAKE_COMMAND} -E copy ${RECOMP_MESEN_LICENSE} ${RECOMP_OUT_DIR}/licenses/MesenCE-LICENSE.txt
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/data/licenses/MesenCE-SOURCE.txt ${RECOMP_OUT_DIR}/licenses/
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/runtime/nds/melonds/blip-buf/license.txt ${RECOMP_OUT_DIR}/licenses/blip_buf-LICENSE.txt
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/data/licenses/magic_enum-LICENSE.txt ${RECOMP_OUT_DIR}/licenses/
        VERBATIM)
endif()
# vkd3d-shader's (LGPL-2.1-or-later): its notice and the licence's text, where it is linked into the program (Windows has it as a
# library beside the program: above)
if(LINUX OR ANDROID)
    add_custom_command(TARGET RecompArch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${RECOMP_OUT_DIR}/licenses
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_BINARY_DIR}/vkd3d-2.1/src/vkd3d_build/LICENSE ${RECOMP_OUT_DIR}/licenses/vkd3d-shader-LICENSE.txt
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_BINARY_DIR}/vkd3d-2.1/src/vkd3d_build/COPYING ${RECOMP_OUT_DIR}/licenses/vkd3d-shader-COPYING.txt
        VERBATIM)
endif()
# libusb's licence (LGPL-2.1), likewise (cmake/libusb.cmake)
if(RECOMP_LIBUSB_LICENSE)
    add_custom_command(TARGET RecompArch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy ${RECOMP_LIBUSB_LICENSE} ${RECOMP_OUT_DIR}/licenses/libusb-COPYING.txt
        VERBATIM)
endif()
if(NOT ANDROID)   # (not in the Android library)
    add_custom_command(TARGET RecompArch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy ${sdl3_SOURCE_DIR}/LICENSE.txt ${RECOMP_OUT_DIR}/licenses/SDL3-LICENSE.txt
        COMMAND ${CMAKE_COMMAND} -E copy ${imgui_SOURCE_DIR}/LICENSE.txt ${RECOMP_OUT_DIR}/licenses/imgui-LICENSE.txt
        VERBATIM)
endif()
# sentry-native (MIT) on every platform, with what it builds into the program: mpack (MIT; its
# notice is the head of sentry's vendor/mpack.h, written out here as a file of its own) and its
# stack unwinder: on Linux its copy of libunwind (MIT), on Android libunwindstack-ndk (Apache-2.0,
# from the Android Open Source Project; sentry always builds it in on Android)
if(sentry_SOURCE_DIR)
    file(READ ${sentry_SOURCE_DIR}/vendor/mpack.h _recomp_mpack_head LIMIT 4000)
    string(FIND "${_recomp_mpack_head}" "*/" _recomp_mpack_end)
    string(SUBSTRING "${_recomp_mpack_head}" 0 ${_recomp_mpack_end} _recomp_mpack_notice)
    file(WRITE ${RECOMP_LICENSES}/sentry-mpack-LICENSE.txt
         "mpack, as sentry-native 0.17.7 includes it (vendor/mpack.h, vendor/mpack.c):\n\n${_recomp_mpack_notice}*/\n")
    set(_recomp_sentry_unwinder "")
    if(ANDROID)
        set(_recomp_sentry_unwinder COMMAND ${CMAKE_COMMAND} -E copy
            ${sentry_SOURCE_DIR}/external/libunwindstack-ndk/LICENSE ${RECOMP_OUT_DIR}/licenses/libunwindstack-LICENSE.txt)
    elseif(LINUX)
        set(_recomp_sentry_unwinder COMMAND ${CMAKE_COMMAND} -E copy
            ${sentry_SOURCE_DIR}/vendor/libunwind/COPYING ${RECOMP_OUT_DIR}/licenses/libunwind-COPYING.txt)
    endif()
    add_custom_command(TARGET RecompArch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${RECOMP_OUT_DIR}/licenses
        COMMAND ${CMAKE_COMMAND} -E copy ${sentry_SOURCE_DIR}/LICENSE ${RECOMP_OUT_DIR}/licenses/sentry-native-LICENSE.txt
        COMMAND ${CMAKE_COMMAND} -E copy ${RECOMP_LICENSES}/sentry-mpack-LICENSE.txt ${RECOMP_OUT_DIR}/licenses/
        ${_recomp_sentry_unwinder}
        VERBATIM)
endif()
# nod's Rust crates (built into nod's library): their list and licence texts, made from nod's
# Cargo.lock for the features its CMake build uses (data/licenses/nod-crates.txt, see its head)
add_custom_command(TARGET RecompArch POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${RECOMP_OUT_DIR}/licenses
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/data/licenses/nod-crates.txt ${RECOMP_OUT_DIR}/licenses/nod-crates.txt
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/data/licenses/ps3-libsce.txt ${CMAKE_SOURCE_DIR}/data/licenses/vita-decrypt.txt
            ${CMAKE_SOURCE_DIR}/data/licenses/psp-decrypt.txt ${CMAKE_SOURCE_DIR}/data/licenses/small-parts.txt ${RECOMP_OUT_DIR}/licenses/
    VERBATIM)
# a built-in game's options under their own licence (recipes/<console>/<game>/options/LICENSE,
# e.g. Melee's Slippi codes, GPL-3.0): shipped next to the others as <game>-options-LICENSE.txt
foreach(json ${GAME_JSONS})
    get_filename_component(dir ${json} DIRECTORY)
    get_filename_component(id ${dir} NAME)
    if(EXISTS ${dir}/options/LICENSE)
        add_custom_command(TARGET RecompArch POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy ${dir}/options/LICENSE ${RECOMP_OUT_DIR}/licenses/${id}-options-LICENSE.txt
            VERBATIM)
    endif()
endforeach()
if(WIN32)
    target_compile_definitions(RecompArch PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()
# The program's icon: RecompArch's own (data/icons), in the exe on Windows (resource 1: the
# file's icon, the launcher's window) and next to the program as recomparch.png elsewhere.
# No game picture goes into the program (it comes from the disc): a game's own icon is made
# when its code is built (tools/game_icon.py via tools/build_generated.py) and put next to
# its library as game_code/<game>.ico/.png, where its game window loads it
# (GameDll_IconPath); without one the game window shows RecompArch's.
if(WIN32)
    # (and its manifest: UTF-8 as the program's code page, data/windows/recomparch.manifest)
    target_sources(RecompArch PRIVATE data/icons/recomparch.rc data/windows/recomparch.manifest)
    set_source_files_properties(data/icons/recomparch.rc PROPERTIES
                                OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/data/icons/recomparch.ico")
else()
    add_custom_command(TARGET RecompArch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/data/icons/recomparch.png"
                "$<TARGET_FILE_DIR:RecompArch>/recomparch.png"
        VERBATIM)
endif()
if(MSVC_FRONTEND)
    target_compile_options(RecompArch PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/EHsc> $<$<COMPILE_LANGUAGE:CXX>:/std:c++latest>
                           $<$<COMPILE_LANGUAGE:CXX>:/utf-8> $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:RelWithDebInfo>>:/Ob2>)
    target_compile_options(RecompArch PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wno-unused-function>
                           $<$<COMPILE_LANGUAGE:CXX>:-Wno-unused-variable>)
    # a windowed program: no command prompt window opens with it (players don't need one; the
    # log is in RecompArch.log / RecompArch-hub.log). main() stays the entry point. --console
    # shows the log in a console again (Platform_OpenConsole); output redirected by whoever
    # starts it (the hub's game, test scripts) still arrives.
    target_link_options(RecompArch PRIVATE /STACK:268435456 /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
endif()
if(NOT WIN32)
    # compat.h: defines the Microsoft runtime functions the code calls; strict aliasing is off
    # because the code reads values through other types
    target_compile_options(RecompArch PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h
                           -fno-strict-aliasing -Wno-unused-function -Wno-unused-variable)
endif()
if(LINUX)
    # static C++ runtime: runs on systems with old libstdc++
    target_link_options(RecompArch PRIVATE ${RECOMP_STATIC_CXX})
    # a GNU build ID in the exe (Android's toolchain adds one by itself): crash reports name the
    # build by it, and Sentry finds the debug file uploaded for that build with it
    # (runtime/platform/modules.h, tools/sentry_symbols.py)
    target_link_options(RecompArch PRIVATE -Wl,--build-id=sha1)
    # SDL3 and dxvk are looked for in the program's own folder (out/, the AppImage)
    set_target_properties(RecompArch PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
    add_custom_command(TARGET RecompArch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_SONAME_FILE:SDL3-shared> ${DXVK_LIBS} $<TARGET_FILE_DIR:RecompArch>
        VERBATIM)
endif()
if(MACOS)
    # SDL3 and MoltenVK lie beside the program, where it looks for them (@loader_path: the folder
    # of the file that loads them, macOS's $ORIGIN); in the app bundle (tools/package_macos.py) in
    # Contents/Frameworks, the place Apple gives libraries there
    set(_macos_rpath "@loader_path;@loader_path/../Frameworks")
    set_target_properties(RecompArch PROPERTIES BUILD_RPATH "${_macos_rpath}" INSTALL_RPATH "${_macos_rpath}"
                                                BUILD_WITH_INSTALL_RPATH ON)
    add_custom_command(TARGET RecompArch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_SONAME_FILE:SDL3-shared> ${RECOMP_MOLTENVK_LIB} $<TARGET_FILE_DIR:RecompArch>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${RECOMP_MOLTENVK_LICENSE} ${RECOMP_OUT_DIR}/licenses/MoltenVK-LICENSE.txt
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/data/macos/licenses/MoltenVK-parts.txt ${RECOMP_OUT_DIR}/licenses/MoltenVK-parts.txt
        # (vkd3d-shader is linked in: LGPL-2.1-or-later)
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_BINARY_DIR}/vkd3d-2.1/src/vkd3d_build/LICENSE ${RECOMP_OUT_DIR}/licenses/vkd3d-shader-LICENSE.txt
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_BINARY_DIR}/vkd3d-2.1/src/vkd3d_build/COPYING ${RECOMP_OUT_DIR}/licenses/vkd3d-shader-COPYING.txt
        VERBATIM)
endif()

# The Xbox 360 and original Xbox cores (cores/x360, cores/xbox) with the pinned LLVM, when
# -DRECOMP_BUILD_CORES=ON (cmake/cores.cmake; their toolkits: python tools/fetch_cores.py)
include(cmake/cores.cmake)
# The disc image reader the CD, GD-ROM and DVD consoles share (runtime/disc), its test, and its part of recomparch_fuzz
include(cmake/disc.cmake)
# PlayStation discs on that reader, and their test (runtime/ps1/ps1_image.h)
include(cmake/ps1-discs.cmake)
# The Saturn family's library (runtime/saturn): on Windows and Linux it comes with cmake/library_consoles.cmake below
if(ANDROID)
    include(cmake/saturn.cmake)
endif()
# The consoles whose family is a library beside the program, and their list for the program and the packages
include(cmake/library_consoles.cmake)
