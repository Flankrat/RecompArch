# SPDX-License-Identifier: GPL-3.0-or-later
# recomp_vb: the Virtual Boy (runtime/retro_vb: Beetle VB's chips around RecompArch's V810) as a family of the hub, and
# recomparch_vb_family_test. Python writes the processor's interpreter out when it is built.
include_guard(GLOBAL)

include(${CMAKE_CURRENT_LIST_DIR}/retro.cmake)
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
set(VB_DIR ${CMAKE_CURRENT_LIST_DIR}/..)
set(VB_GEN ${CMAKE_BINARY_DIR}/vb)
file(MAKE_DIRECTORY ${VB_GEN})
file(GLOB VB_TOOLS CONFIGURE_DEPENDS ${VB_DIR}/tools/v810/*.py)
add_custom_command(OUTPUT ${VB_GEN}/v810_interp.inc
    COMMAND ${Python3_EXECUTABLE} ${VB_DIR}/tools/v810/gen_interp.py ${VB_GEN}/v810_interp.inc
    DEPENDS ${VB_TOOLS} VERBATIM)

set(VB_SOURCES vb_family vb_console vb_vip vb_vsu vb_timer vb_pad vb_picture blip/Blip_Buffer)
list(TRANSFORM VB_SOURCES REPLACE "(.+)" "${VB_DIR}/runtime/retro_vb/\\1.cpp")
add_library(recomp_vb STATIC EXCLUDE_FROM_ALL ${VB_SOURCES} ${VB_GEN}/v810_interp.inc)
target_include_directories(recomp_vb PRIVATE ${VB_GEN})
target_link_libraries(recomp_vb PUBLIC recomp_retro)
recomp_retro_options(recomp_vb)

if(WIN32 OR LINUX OR MACOS)
    # recomparch_vb_family_test: the family driven by a made-up hub, interpreted and with a library of compiled code
    file(GLOB VB_TEST_TOOLS CONFIGURE_DEPENDS ${VB_DIR}/tools/vb/*.py ${VB_DIR}/tools/vb_test/*.py)
    set(VB_TEST_LIBRARY ${VB_GEN}/library_01C00.c ${VB_GEN}/library_3FFFF.c ${VB_GEN}/library_index.c)
    add_custom_command(OUTPUT ${VB_GEN}/vb_family_game.inc ${VB_TEST_LIBRARY}
        COMMAND ${Python3_EXECUTABLE} ${VB_DIR}/tools/vb_test/make_family.py ${VB_GEN}/vb_family_game.inc ${VB_GEN}
        DEPENDS ${VB_TOOLS} ${VB_TEST_TOOLS} VERBATIM)
    add_executable(recomparch_vb_family_test ${VB_DIR}/tools/vb_test/family_main.cpp ${VB_GEN}/vb_family_game.inc)
    target_include_directories(recomparch_vb_family_test PRIVATE ${VB_DIR}/runtime ${VB_GEN})
    target_link_libraries(recomparch_vb_family_test PRIVATE recomp_vb)
    recomp_retro_options(recomparch_vb_family_test)
    if(NOT WIN32)
        target_link_libraries(recomparch_vb_family_test PRIVATE pthread dl)
    endif()
    # (the libraries stay in the build folder: out/ is what gets packed)
    foreach(kind game old)
        add_library(vb_family_test_${kind} MODULE EXCLUDE_FROM_ALL ${VB_DIR}/tools/vb_test/family_library.c ${VB_TEST_LIBRARY})
        target_include_directories(vb_family_test_${kind} PRIVATE ${VB_DIR}/runtime)
        add_dependencies(recomparch_vb_family_test vb_family_test_${kind})
    endforeach()
    # (both are made of the same written-out files: one after the other)
    add_dependencies(vb_family_test_old vb_family_test_game)
    target_compile_definitions(vb_family_test_old PRIVATE VB_TEST_OLD)
    target_compile_definitions(recomparch_vb_family_test PRIVATE VB_TEST_LIBRARY="$<TARGET_FILE:vb_family_test_game>"
                               VB_TEST_LIBRARY_OLD="$<TARGET_FILE:vb_family_test_old>")
    set_target_properties(recomparch_vb_family_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                          RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()
