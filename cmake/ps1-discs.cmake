# SPDX-License-Identifier: GPL-3.0-or-later
# ---------------------------------------------------------------- PlayStation discs
# recomp_ps1_discs: a player's disc image as a PlayStation disc (runtime/ps1/ps1_image.h), on the reader that all disc
#   consoles share; part of the PlayStation's family. The hub installs programs only so far.
# recomparch_ps1_disc_test: its test, with discs made on the spot (tools/ps1_test/image_main.cpp)
# Included after cmake/beetle-psx.cmake (its targets) and cmake/disc.cmake.
if(TARGET recomp_ps1)
    add_library(recomp_ps1_discs STATIC EXCLUDE_FROM_ALL runtime/ps1/ps1_image.cpp)
    target_include_directories(recomp_ps1_discs PUBLIC runtime)
    target_link_libraries(recomp_ps1_discs PUBLIC recomp_disc)
    target_link_libraries(recomp_ps1 PRIVATE recomp_ps1_discs)
    add_executable(recomparch_ps1_disc_test tools/ps1_test/image_main.cpp)
    target_compile_definitions(recomparch_ps1_disc_test PRIVATE PS1_TEST_PROGRAM="${PS1_TEST_DIR}/game-O2")
    target_link_libraries(recomparch_ps1_disc_test PRIVATE recomp_ps1_discs recomp_ps1_core)
    if(MSVC_FRONTEND)
        target_compile_options(recomp_ps1_discs PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_options(recomparch_ps1_disc_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_ps1_disc_test PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_options(recomparch_ps1_disc_test PRIVATE -static-libstdc++ -static-libgcc)
    endif()
    set_target_properties(recomparch_ps1_disc_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                          RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()
