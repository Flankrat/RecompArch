# SPDX-License-Identifier: GPL-3.0-or-later
# recomparch_ws: the WonderSwan and WonderSwan Color (runtime/retro_mesen/ws_*: MesenCE's chips around RecompArch's V30MZ) as a
# family of the hub, a library beside the program (cmake/library_consoles.cmake names this file), and recomparch_ws_family_test.
# MesenCE's files are fetched when the build is set up (cmake/mesen_ws.cmake); Python writes the processor's interpreter.
include_guard(GLOBAL)

include(${CMAKE_CURRENT_LIST_DIR}/retro.cmake)
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
set(WS_DIR ${CMAKE_CURRENT_LIST_DIR}/..)
if(NOT TARGET retro_mesen_ws) # (recomparch_ws_machine_test may have made it already)
    set(V30MZ_GEN ${CMAKE_BINARY_DIR}/v30mz)
    file(MAKE_DIRECTORY ${V30MZ_GEN})
    file(GLOB WS_CPU_TOOLS CONFIGURE_DEPENDS ${WS_DIR}/tools/v30mz/*.py)
    add_custom_command(OUTPUT ${V30MZ_GEN}/v30mz_interp.inc
        COMMAND ${Python3_EXECUTABLE} ${WS_DIR}/tools/v30mz/gen_interp.py ${V30MZ_GEN}/v30mz_interp.inc
        DEPENDS ${WS_CPU_TOOLS} VERBATIM)
    include(${CMAKE_CURRENT_LIST_DIR}/mesen_ws.cmake)
endif()

add_library(recomp_ws STATIC EXCLUDE_FROM_ALL ${WS_DIR}/runtime/retro_mesen/ws_family.cpp)
target_link_libraries(recomp_ws PUBLIC recomp_retro PRIVATE retro_mesen_ws)
recomp_retro_options(recomp_ws)
set_target_properties(recomp_ws recomp_retro retro_mesen_ws PROPERTIES POSITION_INDEPENDENT_CODE ON)

# the library beside the program: it exports ra_family_get and nothing else
add_library(recomparch_ws SHARED ${WS_DIR}/runtime/retro_mesen/ws_library_main.cpp)
target_link_libraries(recomparch_ws PRIVATE recomp_ws ${CMAKE_DL_LIBS})
recomp_retro_options(recomparch_ws)
if(NOT WIN32)
    target_link_libraries(recomparch_ws PRIVATE pthread)
    target_link_options(recomparch_ws PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL -Wl,--no-undefined)
endif()
set_target_properties(recomparch_ws PROPERTIES CXX_VISIBILITY_PRESET hidden RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR}
    LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR})
# whose files it is made from (MesenCE's licence itself and magic_enum's notice come with the NES, CMakeLists.txt)
add_custom_command(TARGET recomparch_ws POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${RECOMP_OUT_DIR}/licenses
    COMMAND ${CMAKE_COMMAND} -E copy ${WS_DIR}/data/licenses/MesenCE-WonderSwan.txt ${RECOMP_OUT_DIR}/licenses/ VERBATIM)

# recomparch_ws_family_test: the family driven by a made-up hub, interpreted and with a library of compiled code
set(WS_TEST_GEN ${CMAKE_BINARY_DIR}/ws)
file(MAKE_DIRECTORY ${WS_TEST_GEN})
file(GLOB WS_TEST_TOOLS CONFIGURE_DEPENDS ${WS_DIR}/tools/ws/*.py ${WS_DIR}/tools/ws_test/*.py ${WS_DIR}/tools/v30mz/*.py)
set(WS_TEST_LIBRARY ${WS_TEST_GEN}/library_008.c ${WS_TEST_GEN}/library_00F.c ${WS_TEST_GEN}/library_index.c)
set(WS_TEST_RULES 000 004 007 00C 00F index)
list(TRANSFORM WS_TEST_RULES REPLACE "(.+)" "${WS_TEST_GEN}/rules_\\1.c")
add_custom_command(OUTPUT ${WS_TEST_GEN}/ws_family_game.inc ${WS_TEST_LIBRARY} ${WS_TEST_RULES}
    COMMAND ${Python3_EXECUTABLE} ${WS_DIR}/tools/ws_test/make_family.py ${WS_TEST_GEN}/ws_family_game.inc ${WS_TEST_GEN}
    DEPENDS ${WS_TEST_TOOLS} VERBATIM)
add_executable(recomparch_ws_family_test ${WS_DIR}/tools/ws_test/family_main.cpp ${WS_TEST_GEN}/ws_family_game.inc)
target_include_directories(recomparch_ws_family_test PRIVATE ${WS_DIR}/runtime ${WS_TEST_GEN})
target_link_libraries(recomparch_ws_family_test PRIVATE recomp_ws)
recomp_retro_options(recomparch_ws_family_test)
if(NOT WIN32)
    target_link_libraries(recomparch_ws_family_test PRIVATE pthread dl)
endif()
# (the libraries stay in the build folder: out/ is what gets packed)
foreach(kind game old rules)
    set(files ${WS_TEST_LIBRARY})
    if(kind STREQUAL "rules")
        set(files ${WS_TEST_RULES})
    endif()
    add_library(ws_family_test_${kind} MODULE EXCLUDE_FROM_ALL ${WS_DIR}/tools/ws_test/family_library.c ${files})
    target_include_directories(ws_family_test_${kind} PRIVATE ${WS_DIR}/runtime ${WS_DIR}/runtime/retro_mesen)
    add_dependencies(recomparch_ws_family_test ws_family_test_${kind})
endforeach()
# (all are made by the same step: one after the other)
add_dependencies(ws_family_test_old ws_family_test_game)
add_dependencies(ws_family_test_rules ws_family_test_old)
target_compile_definitions(ws_family_test_old PRIVATE WS_TEST_OLD)
target_compile_definitions(ws_family_test_rules PRIVATE WS_TEST_RULES)
target_compile_definitions(recomparch_ws_family_test PRIVATE WS_TEST_LIBRARY="$<TARGET_FILE:ws_family_test_game>"
                           WS_TEST_LIBRARY_OLD="$<TARGET_FILE:ws_family_test_old>"
                           WS_TEST_LIBRARY_RULES="$<TARGET_FILE:ws_family_test_rules>")
set_target_properties(recomparch_ws_family_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                      RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
