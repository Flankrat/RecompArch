# SPDX-License-Identifier: GPL-3.0-or-later
# pica_shader_check (main.cpp): compiled shader programs against Azahar's shader interpreter. Not part of the main
# build: Azahar isn't in it yet. Linux/clang, against an already built clean Azahar copy:
#   cmake -S tools/n3ds_test/pica_shader_check -B B -DAZ=<clean Azahar source> -DAZMADE=<its build's made/ folder>
#         -DAZLIB=<folder with librecomparch_azahar.a and its externals' .a> -DGEN=<file pica_shader.py compile wrote>
#   ninja -C B   (or make).   -DSANITIZE=ON: with the address and undefined-behaviour checkers (not in Azahar's library)
cmake_minimum_required(VERSION 3.25)
project(pica_shader_check LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
get_filename_component(TREE ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
add_executable(pica_shader_check main.cpp ${TREE}/runtime/n3ds/gpu/pica_compiled_shader.cpp ${GEN})
target_include_directories(pica_shader_check PRIVATE ${TREE}/runtime ${AZ}/src ${AZMADE})
target_include_directories(pica_shader_check SYSTEM PRIVATE ${AZ}/externals/boost ${AZ}/externals/nihstro/include
    ${AZ}/externals/fmt/include ${AZ}/externals/microprofile)
# the same definitions and floating point as the library: the generated code must round exactly as the interpreter
target_compile_definitions(pica_shader_check PRIVATE BOOST_ALL_NO_LIB BOOST_ASIO_DISABLE_CONCEPTS
    BOOST_NO_CXX98_FUNCTION_BASE CITRA_HAS_SSE42 MICROPROFILE_ENABLED=0 NDEBUG)
target_compile_options(pica_shader_check PRIVATE -O2 -msse4.2 -ffp-contract=off -Wall -Wno-unused-label -Wno-unused-variable)
option(SANITIZE "address and undefined-behaviour checkers" OFF)
if (SANITIZE)
    target_compile_options(pica_shader_check PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(pica_shader_check PRIVATE -fsanitize=address,undefined)
endif()
file(GLOB azlibs ${AZLIB}/*.a)
target_link_libraries(pica_shader_check PRIVATE -Wl,--start-group ${azlibs} -Wl,--end-group pthread)
