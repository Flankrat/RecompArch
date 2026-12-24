# SPDX-License-Identifier: GPL-3.0-or-later
# ---------------------------------------------------------------- the Game Boy Advance family
# runtime/gameboy/gba_*: the Game Boy Advance as a console of the hub, on mGBA (cmake/mgba.cmake, which must
# be included before), with the kit the small consoles share (cmake/retro.cmake). A library of its own, so
# mGBA's names and defines stay out of the rest. The GameCube link's (runtime/hw/gba_core.cpp) isn't in it.
include_guard(GLOBAL)
include(${CMAKE_CURRENT_LIST_DIR}/retro.cmake)

set(GBA_DIR ${CMAKE_SOURCE_DIR}/runtime/gameboy)
add_library(recomp_gba STATIC EXCLUDE_FROM_ALL ${GBA_DIR}/gba_exec.c ${GBA_DIR}/gba_console.c ${GBA_DIR}/gba_family.cpp)
target_include_directories(recomp_gba PRIVATE ${GBA_DIR})
target_link_libraries(recomp_gba PRIVATE mgba PUBLIC recomp_retro)
recomp_retro_options(recomp_gba)
if(MSVC)
    target_compile_options(recomp_gba PRIVATE $<$<COMPILE_LANGUAGE:C>:/clang:-std=gnu11>)
else()
    target_compile_options(recomp_gba PRIVATE $<$<COMPILE_LANGUAGE:C>:-std=gnu11>)
    target_link_libraries(recomp_gba PRIVATE m)
endif()

# recomparch_gba_family_test: the family driven by a made-up hub (tools/gba_test/family_main.cpp), with programs of
# our own (family_programs.py), compiled into libraries as a player's PC does it, and interpreted
function(recomp_gba_family_test out_dir)
    set(dir ${CMAKE_BINARY_DIR}/gba_family_test)
    set(tools ${CMAKE_SOURCE_DIR}/tools)   # (no "..": Ninja would take it for another file)
    execute_process(COMMAND ${Python3_EXECUTABLE} ${tools}/gba_test/family_programs.py --out ${dir} COMMAND_ERROR_IS_FATAL ANY)
    file(GLOB arm CONFIGURE_DEPENDS ${tools}/arm/*.py)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${tools}/gba_test/family_programs.py
                 ${tools}/gba_test/make_tests.py ${tools}/gameboy/gba_build.py ${tools}/gameboy/gba_recomp.py ${arm})
    file(STRINGS ${dir}/programs.txt programs)
    add_executable(recomparch_gba_family_test ${tools}/gba_test/family_main.cpp)
    foreach(p ${programs})
        file(GLOB code ${dir}/code/${p}/*.c)
        add_library(recomparch_gba_family_${p} MODULE ${code})
        target_include_directories(recomparch_gba_family_${p} PRIVATE ${GBA_DIR} ${CMAKE_SOURCE_DIR}/runtime)
        target_compile_options(recomparch_gba_family_${p} PRIVATE -w)
        set_target_properties(recomparch_gba_family_${p} PROPERTIES PREFIX "" OUTPUT_NAME ${p}
                              LIBRARY_OUTPUT_DIRECTORY ${dir}/lib LIBRARY_OUTPUT_DIRECTORY_RELEASE ${dir}/lib
                              LIBRARY_OUTPUT_DIRECTORY_RELWITHDEBINFO ${dir}/lib)
        add_dependencies(recomparch_gba_family_test recomparch_gba_family_${p})
    endforeach()
    target_include_directories(recomparch_gba_family_test PRIVATE ${CMAKE_SOURCE_DIR}/runtime)
    target_compile_definitions(recomparch_gba_family_test PRIVATE GBA_FAMILY_TEST="${dir}" GBA_LIBRARY_END="${CMAKE_SHARED_MODULE_SUFFIX}")
    target_link_libraries(recomparch_gba_family_test PRIVATE recomp_gba mgba)
    recomp_retro_options(recomparch_gba_family_test)
    if(NOT MSVC)
        target_link_options(recomparch_gba_family_test PRIVATE -static-libstdc++ -static-libgcc)
        target_link_libraries(recomparch_gba_family_test PRIVATE pthread dl)
    endif()
    set_target_properties(recomparch_gba_family_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${out_dir}
                          RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${out_dir} RUNTIME_OUTPUT_DIRECTORY_RELEASE ${out_dir})
endfunction()
