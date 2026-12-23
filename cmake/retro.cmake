# SPDX-License-Identifier: GPL-3.0-or-later
# ---------------------------------------------------------------- the small consoles' shared kit
# runtime/retro: finding a game's compiled code and noting what is missing (retro_code), and what
# makes a console a family of the hub (retro_family). Each console's library links recomp_retro.
include_guard(GLOBAL)

# How these libraries' C++ is compiled, on every system
function(recomp_retro_options target)
    if(MSVC)
        target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/EHsc /utf-8 /std:c++latest>)
        target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_features(${target} PRIVATE cxx_std_20)
    endif()
endfunction()

set(RETRO_DIR ${CMAKE_CURRENT_LIST_DIR}/../runtime/retro)
add_library(recomp_retro STATIC EXCLUDE_FROM_ALL ${RETRO_DIR}/retro_code.c ${RETRO_DIR}/retro_family.cpp)
target_include_directories(recomp_retro PUBLIC ${CMAKE_CURRENT_LIST_DIR}/../runtime)
recomp_retro_options(recomp_retro)
