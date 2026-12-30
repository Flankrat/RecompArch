# SPDX-License-Identifier: GPL-3.0-or-later
# ---------------------------------------------------------------- mGBA
# https://mgba.io (MPL-2.0), downloaded at configure time: the Game Boy Advance core of the
# integrated GBA (runtime/hw/gba_core.cpp), Dolphin's "GBA (Integrated)" controller port device.
# Built as Dolphin's Externals/mGBA does: the library only (LIBMGBA_ONLY: no frontends, no
# outside dependencies), at the commit Dolphin's submodule pins. Windows, Linux and Android (the
# app's GBA settings: SettingsActivity; its picture is drawn into the game's, as on the PC).
include(FetchContent)
set(LIBMGBA_ONLY ON)
FetchContent_Declare(mgba
    URL https://github.com/mgba-emu/mgba/archive/0b40863f64d0940f333fa1c638e75f86f8a26a33.tar.gz
    URL_HASH SHA256=9b59ed1422914f605ce912e9cafcd84d1c5b1bf9abcf0fef1b49e1d810f6f5e5
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
# (FetchContent_Populate + add_subdirectory, for EXCLUDE_FROM_ALL on CMake before 3.28)
if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD)
endif()
FetchContent_GetProperties(mgba)
if(NOT mgba_POPULATED)
    FetchContent_Populate(mgba)
    # (its own directory, out of "all": only what RecompArch links is built)
    add_subdirectory(${mgba_SOURCE_DIR} ${mgba_BINARY_DIR} EXCLUDE_FROM_ALL)
endif()
# opening ROMs and the BIOS from files (Dolphin's ENABLE_VFS / ENABLE_DIRECTORIES)
target_compile_definitions(mgba PUBLIC ENABLE_VFS ENABLE_DIRECTORIES)
# zlib's crc32 (Dolphin's HAVE_CRC32): the program already has it (nod, the mod archives'
# zlib), and mGBA's own copy of it would be a second one
target_compile_definitions(mgba PRIVATE HAVE_CRC32)
# (its zlib.h: the mod archives' zlib, cmake/mod_deps.cmake, built first)
target_include_directories(mgba PRIVATE ${RECOMP_DEPS_INSTALL}/include)
add_dependencies(mgba recomp_zlib)
target_link_libraries(mgba ${RECOMP_ZLIB_LIB})   # (plain: mGBA's own calls are)
if(NOT MSVC)
    target_compile_options(mgba PRIVATE -Wno-unused-parameter -Wno-unused-result -Wno-unused-variable)
else()
    # (clang-cl: mGBA's C sets these MSVC-only switches; its warnings aren't ours to fix)
    # (its own -gdwarf puts debug information with the build's folders into the .exe itself: none)
    target_compile_options(mgba PRIVATE -Wno-unused-command-line-argument -Wno-everything /clang:-g0)
endif()
set(RECOMP_MGBA_LICENSE ${mgba_SOURCE_DIR}/LICENSE)
