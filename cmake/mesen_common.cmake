# SPDX-License-Identifier: GPL-3.0-or-later
# retro_mesen_common: the few of MesenCE's helper files that both of its consoles here use (the SNES, cmake/mesen.cmake, and the
# NES, cmake/mesen_nes.cmake): the save-state writer, miniz (zip), and two text helpers. They need nothing of either console.
# Built ONCE and linked into both: when each console's library had its own copy, the program held every miniz function
# (mz_*) and Serializer's functions twice, and the linker silently took whichever came first. Both lists in mesen.cmake and
# mesen_nes.cmake still name these files (each downloads what it needs on its own); include this file after the fetch.
set(MESEN_COMMON_CPP Utilities/HexUtilities.cpp Utilities/Serializer.cpp Utilities/UTF8Util.cpp Utilities/miniz.cpp)
set(MESEN_COMMON_REGEX "Utilities/(HexUtilities|Serializer|UTF8Util|miniz)\\.cpp$") # to take them out of the consoles' lists
if(NOT TARGET retro_mesen_common)
    set(mesen_common_src "")
    foreach(name IN LISTS MESEN_COMMON_CPP)
        list(APPEND mesen_common_src ${MESEN_DIR}/${name})
    endforeach()
    add_library(retro_mesen_common STATIC EXCLUDE_FROM_ALL ${mesen_common_src})
    target_include_directories(retro_mesen_common PRIVATE ${MESEN_DIR}/Core ${MESEN_DIR} ${MESEN_DIR}/Utilities)
    set_target_properties(retro_mesen_common PROPERTIES CXX_STANDARD 20)
    set_source_files_properties(${mesen_common_src} PROPERTIES COMPILE_OPTIONS "-w") # MesenCE's text as it is
    if(MSVC_FRONTEND)
        target_compile_options(retro_mesen_common PRIVATE /EHsc /utf-8)
        target_compile_definitions(retro_mesen_common PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
    endif()
endif()
