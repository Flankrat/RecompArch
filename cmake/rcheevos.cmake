# SPDX-License-Identifier: GPL-3.0-or-later
# rcheevos (https://github.com/RetroAchievements/rcheevos, MIT): RetroAchievements' own library
# for achievements in emulators, as Dolphin, DuckStation and PCSX2 use it. The runtime
# (rc_client: login, the game's set, testing achievements against memory every frame), the
# server API and the disc hashing that identifies a game (rhash). Built from the release's
# sources, pinned by its commit; RecompArch makes the server calls itself (platform/http.h).
# runtime/achievements/achievements.h uses it.
FetchContent_Declare(rcheevos
    GIT_REPOSITORY https://github.com/RetroAchievements/rcheevos.git
    GIT_TAG 1433173220a7eaede6a9ed7a18e94117be1821e0   # v12.5.0
    GIT_SHALLOW FALSE
    SOURCE_SUBDIR no_cmake)   # (sources only: it has no CMake build of its own)
FetchContent_MakeAvailable(rcheevos)
enable_language(C)
file(GLOB RECOMP_RCHEEVOS_SOURCES ${rcheevos_SOURCE_DIR}/src/*.c ${rcheevos_SOURCE_DIR}/src/rapi/*.c
                               ${rcheevos_SOURCE_DIR}/src/rcheevos/*.c ${rcheevos_SOURCE_DIR}/src/rhash/*.c)
list(FILTER RECOMP_RCHEEVOS_SOURCES EXCLUDE REGEX "/rc_libretro[.]c$")   # (RetroArch's cores only)
add_library(recomp_rcheevos STATIC ${RECOMP_RCHEEVOS_SOURCES})
target_include_directories(recomp_rcheevos PUBLIC ${rcheevos_SOURCE_DIR}/include PRIVATE ${rcheevos_SOURCE_DIR}/src)
target_compile_definitions(recomp_rcheevos PUBLIC RC_STATIC)
if(MSVC_FRONTEND)
    target_compile_definitions(recomp_rcheevos PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(recomp_rcheevos PRIVATE /W0)
else()
    set_target_properties(recomp_rcheevos PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_compile_options(recomp_rcheevos PRIVATE -w)
endif()
set(RECOMP_RCHEEVOS_LICENSE ${rcheevos_SOURCE_DIR}/LICENSE)
