# SPDX-License-Identifier: GPL-3.0-or-later
# recomp_snes: the SNES as a family of the hub (runtime/retro_mesen/snes_family.cpp) on retro_mesen (cmake/mesen.cmake), and
# recomparch_snes_family_test. Include it behind cmake/mesen.cmake and cmake/mesen_nes.cmake, only if(TARGET retro_mesen).
include_guard(GLOBAL)

# The SNES and the NES both bring classes of these names, with other contents (runtime/retro_mesen/mesen_rest.h and
# mesen_shared.h). In one program the linker would keep one of each and hand it to both consoles. So the SNES's get names of their
# own here. Once mesen_rest.h takes mesen_shared.h, this list can go.
set(SNES_OWN_NAMES BatteryManager CheatManager Debugger Emulator EmuSettings NotificationManager RewindManager RomInfo VideoDecoder
    VideoRenderer)
foreach(name IN LISTS SNES_OWN_NAMES)
    target_compile_definitions(retro_mesen PRIVATE ${name}=Snes${name})
endforeach()

include(${CMAKE_CURRENT_LIST_DIR}/retro.cmake)
add_library(recomp_snes STATIC EXCLUDE_FROM_ALL ${CMAKE_SOURCE_DIR}/runtime/retro_mesen/snes_family.cpp)
target_link_libraries(recomp_snes PRIVATE retro_mesen PUBLIC recomp_retro)
recomp_retro_options(recomp_snes)

if(WIN32 OR LINUX OR MACOS)
    # recomparch_snes_family_test: the SNES family driven by a made-up hub, interpreted and with a library of compiled code, and
    # with an NES beside it in the same program
    set(SNES_FAMILY_GEN ${CMAKE_BINARY_DIR}/snes_family)
    file(MAKE_DIRECTORY ${SNES_FAMILY_GEN})
    file(GLOB snes_family_parts CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tools/snes/*.py ${CMAKE_SOURCE_DIR}/tools/cpu8/*.py
         ${CMAKE_SOURCE_DIR}/tools/w65816/*.py ${CMAKE_SOURCE_DIR}/tools/spc700/*.py)
    add_custom_command(OUTPUT ${SNES_FAMILY_GEN}/snes_family_game.inc ${SNES_FAMILY_GEN}/library_004.c
                              ${SNES_FAMILY_GEN}/library_007.c ${SNES_FAMILY_GEN}/library_index.c
                              ${SNES_FAMILY_GEN}/copied/library_004.c ${SNES_FAMILY_GEN}/copied/library_007.c ${SNES_FAMILY_GEN}/copied/library_index.c
                              ${SNES_FAMILY_GEN}/held/library_004.c ${SNES_FAMILY_GEN}/held/library_005.c ${SNES_FAMILY_GEN}/held/library_007.c
                              ${SNES_FAMILY_GEN}/held/library_index.c
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/snes_test/make_family.py ${SNES_FAMILY_GEN}/snes_family_game.inc ${SNES_FAMILY_GEN}
        DEPENDS ${CMAKE_SOURCE_DIR}/tools/snes_test/make_family.py ${CMAKE_SOURCE_DIR}/tools/snes_test/make_machine.py ${snes_family_parts}
        VERBATIM)
    add_custom_command(OUTPUT ${SNES_FAMILY_GEN}/nes_family_game.inc
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/nes_test/make_machine.py --family ${SNES_FAMILY_GEN}/nes_family_game.inc
        DEPENDS ${CMAKE_SOURCE_DIR}/tools/nes_test/make_machine.py VERBATIM)
    add_executable(recomparch_snes_family_test ${CMAKE_SOURCE_DIR}/tools/snes_test/family_main.cpp
                   ${SNES_FAMILY_GEN}/snes_family_game.inc ${SNES_FAMILY_GEN}/nes_family_game.inc)
    target_include_directories(recomparch_snes_family_test PRIVATE ${CMAKE_SOURCE_DIR}/runtime ${SNES_FAMILY_GEN})
    target_link_libraries(recomparch_snes_family_test PRIVATE recomp_snes recomp_nes)
    if(WIN32)
        target_compile_options(recomparch_snes_family_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_snes_family_test PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
    else()
        target_compile_features(recomparch_snes_family_test PRIVATE cxx_std_20)
        target_link_libraries(recomparch_snes_family_test PRIVATE pthread dl)
    endif()
    # (the libraries stay in the build folder: out/ is what gets packed)
    set(snes_family_files_game library_004.c library_007.c library_index.c)
    set(snes_family_files_old ${snes_family_files_game})
    set(snes_family_files_copied copied/library_004.c copied/library_007.c copied/library_index.c)
    set(snes_family_files_held held/library_004.c held/library_005.c held/library_007.c held/library_index.c)
    foreach(kind game old copied held)
        list(TRANSFORM snes_family_files_${kind} PREPEND ${SNES_FAMILY_GEN}/)
        add_library(snes_family_test_${kind} MODULE ${CMAKE_SOURCE_DIR}/tools/snes_test/family_library.c ${snes_family_files_${kind}})
        target_include_directories(snes_family_test_${kind} PRIVATE ${CMAKE_SOURCE_DIR}/runtime ${CMAKE_SOURCE_DIR}/runtime/retro_mesen)
        set_target_properties(snes_family_test_${kind} PROPERTIES EXCLUDE_FROM_ALL ON)
        add_dependencies(recomparch_snes_family_test snes_family_test_${kind})
    endforeach()
    target_compile_definitions(snes_family_test_old PRIVATE SNES_TEST_OLD)
    target_compile_definitions(recomparch_snes_family_test PRIVATE SNES_TEST_LIBRARY="$<TARGET_FILE:snes_family_test_game>"
                               SNES_TEST_LIBRARY_OLD="$<TARGET_FILE:snes_family_test_old>"
                               SNES_TEST_LIBRARY_COPIED="$<TARGET_FILE:snes_family_test_copied>"
                               SNES_TEST_LIBRARY_HELD="$<TARGET_FILE:snes_family_test_held>")
    set_target_properties(recomparch_snes_family_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                          RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()
