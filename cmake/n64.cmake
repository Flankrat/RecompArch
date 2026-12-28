# SPDX-License-Identifier: GPL-3.0-or-later
# The Nintendo 64 (runtime/n64), a console family in a library beside the program (cmake/library_consoles.cmake names this file):
#   n64_machine                    the console without a window: ares's hardware (cmake/ares-n64.cmake) and RecompArch's VR4300
#   recomparch_n64                 the family
#   recomparch_n64_console_test    the console with a program of our own, interpreted and compiled (tools/n64_console_test)
include_guard(GLOBAL)
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
include(${CMAKE_CURRENT_LIST_DIR}/ares-n64.cmake)
set(N64_ROOT ${CMAKE_CURRENT_LIST_DIR}/..)
set(N64_DIR ${N64_ROOT}/runtime/n64)
set(N64_GEN ${CMAKE_BINARY_DIR}/n64)
file(MAKE_DIRECTORY ${N64_GEN})
file(GLOB N64_TOOLS CONFIGURE_DEPENDS ${N64_ROOT}/tools/mips/*.py ${N64_ROOT}/tools/n64/*.py)

# The processor's interpreter, from the same table as the recompiler
add_custom_command(OUTPUT ${N64_GEN}/n64_interp.c
    COMMAND ${Python3_EXECUTABLE} ${N64_ROOT}/tools/n64/recompile.py --interpreter ${N64_GEN}/n64_interp.c
    DEPENDS ${N64_TOOLS} VERBATIM)

add_library(n64_machine STATIC EXCLUDE_FROM_ALL ${N64_DIR}/n64_console.cpp ${N64_DIR}/n64_processor.cpp ${N64_DIR}/n64_play.c ${N64_GEN}/n64_interp.c)
recomp_ares_options(n64_machine)
target_include_directories(n64_machine PUBLIC ${N64_ROOT}/runtime ${N64_DIR})
target_link_libraries(n64_machine PUBLIC recomp_ares_n64)

function(recomp_n64_options target)
    target_include_directories(${target} PRIVATE ${N64_GEN} ${N64_DIR} ${N64_ROOT}/runtime)
    if(MSVC)
        target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/EHsc> /utf-8)
        target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    endif()
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
        RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR}
        LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR})
endfunction()

# The family
add_library(recomparch_n64 SHARED EXCLUDE_FROM_ALL ${N64_DIR}/n64_family.cpp ${N64_ROOT}/runtime/retro/retro_family.cpp
            ${N64_ROOT}/runtime/retro/retro_code.c)
recomp_n64_options(recomparch_n64)
target_link_libraries(recomparch_n64 PRIVATE n64_machine)
if(LINUX)
    file(CONFIGURE OUTPUT ${N64_GEN}/exports.map CONTENT "{ global: ra_family_get; ra_family_build; local: *; };\n" @ONLY)
    target_link_options(recomparch_n64 PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL -Wl,--version-script=${N64_GEN}/exports.map)
endif()

# ---- tests
if(WIN32 OR LINUX)
    set(N64_TEST_GAME ${N64_GEN}/test/game_1000_80001000_code_0.c ${N64_GEN}/test/game_1000_80001000_table.c ${N64_GEN}/test/game_index.c)
    add_custom_command(OUTPUT ${N64_TEST_GAME}
        COMMAND ${Python3_EXECUTABLE} ${N64_ROOT}/tools/n64_console_test/make_hardware.py --library ${N64_GEN}/test
        DEPENDS ${N64_TOOLS} ${N64_ROOT}/tools/n64_console_test/make_hardware.py ${N64_ROOT}/tools/n64_console_test/hardware.inc VERBATIM)
    add_executable(recomparch_n64_console_test ${N64_ROOT}/tools/n64_console_test/main.cpp ${N64_TEST_GAME})
    recomp_n64_options(recomparch_n64_console_test)
    target_link_libraries(recomparch_n64_console_test PRIVATE n64_machine)
endif()
