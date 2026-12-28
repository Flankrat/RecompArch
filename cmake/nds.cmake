# SPDX-License-Identifier: GPL-3.0-or-later
# ---------------------------------------------------------------- Nintendo DS
# recomp_nds: melonDS's console part, brought over for the DS only (runtime/nds/melonds, see its
# README.txt), and RecompArch's side of it (runtime/nds). A library of its own, so that melonDS's
# file names, defines and warnings stay out of the rest. The hub (not the Android app) and recomparch_nds_test link it.
file(GLOB NDS_MELONDS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/runtime/nds/melonds/*.cpp ${CMAKE_SOURCE_DIR}/runtime/nds/melonds/NDSCart/*.cpp
     ${CMAKE_SOURCE_DIR}/runtime/nds/melonds/fatfs/*.c ${CMAKE_SOURCE_DIR}/runtime/nds/melonds/blip-buf/*.c)
file(GLOB NDS_OURS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/runtime/nds/*.cpp)
enable_language(C)
find_package(Threads REQUIRED)
add_library(recomp_nds STATIC EXCLUDE_FROM_ALL ${NDS_MELONDS} ${NDS_OURS})
target_include_directories(recomp_nds PUBLIC ${CMAKE_SOURCE_DIR}/runtime)
# (before runtime/: that has a version.h and a platform.h of its own)
target_include_directories(recomp_nds BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/runtime/nds/include ${CMAKE_SOURCE_DIR}/runtime/nds/melonds)
target_link_libraries(recomp_nds PUBLIC Threads::Threads ${CMAKE_DL_LIBS})   # (dlopen: a game's code as a library, nds_game_library.cpp)
# melonDS's own warnings aren't ours to fix, and it is written in C++17, where UTF-8 text is plain
# char; no multiply-add fusing, so that every PC gets the same bits
set_source_files_properties(${NDS_MELONDS} PROPERTIES COMPILE_OPTIONS "-w;$<$<COMPILE_LANGUAGE:CXX>:$<IF:$<BOOL:${MSVC_FRONTEND}>,/clang:-fno-char8_t,-fno-char8_t>>")
if(MSVC_FRONTEND)
    # (C++20, not c++latest as elsewhere: melonDS's headers don't compile as C++23)
    target_compile_options(recomp_nds PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/EHsc /utf-8> /clang:-ffp-contract=off /clang:-fno-strict-aliasing)
    target_compile_definitions(recomp_nds PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES)
else()
    target_compile_options(recomp_nds PRIVATE -ffp-contract=off -fno-strict-aliasing)
endif()

# recomp_nds_code(<target> <file.cpp> ...): a DS program's code as tools/nds_recomp.py writes it, built as runtime/nds
# needs it (melonDS's headers, its options; OBJECT, so that nothing of it is dropped at linking). The test's programs
# use it now, a game's code later (tools/build_nds_code.py).
function(recomp_nds_code target)
    add_library(${target} OBJECT EXCLUDE_FROM_ALL ${ARGN})
    target_include_directories(${target} PRIVATE ${CMAKE_SOURCE_DIR}/runtime)
    target_include_directories(${target} BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/runtime/nds/include ${CMAKE_SOURCE_DIR}/runtime/nds/melonds)
    # (generated: its warnings say nothing; the same bits on every PC, as recomp_nds)
    if(MSVC_FRONTEND)
        target_compile_options(${target} PRIVATE -w /EHsc /utf-8 /clang:-fno-char8_t /clang:-ffp-contract=off /clang:-fno-strict-aliasing)
        target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES)
    else()
        target_compile_options(${target} PRIVATE -w -fno-char8_t -ffp-contract=off -fno-strict-aliasing)
    endif()
endfunction()
