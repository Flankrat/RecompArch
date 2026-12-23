# SPDX-License-Identifier: GPL-3.0-or-later
# The PSP (families/psp): PPSSPP's parts as the console, as
#   recomparch_psp      the console family's library the program loads (runtime/family/family.h)
#   psp_play            the console without a window, for tests
# Only with -DRECOMP_BUILD_PSP=ON: PPSSPP's source has to be fetched first (python tools/psp/fetch_ppsspp.py). Without it there is no
# target, and the program is built without this console.
if(RECOMP_BUILD_PSP)
    if(NOT TARGET recomp_psp_base)
        add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../families/psp ${CMAKE_BINARY_DIR}/families/psp)
    endif()
    set_target_properties(recomparch_psp PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
        RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR} LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR})
    # what the library reads beside the program, and PPSSPP's licence
    add_custom_command(TARGET recomparch_psp POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${RECOMP_OUT_DIR}/console_files/psp ${RECOMP_OUT_DIR}/licenses
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${RECOMP_PSP_SOURCE}/assets/compat.ini ${RECOMP_OUT_DIR}/console_files/psp/compat.ini
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${RECOMP_PSP_SOURCE}/LICENSE.TXT ${RECOMP_OUT_DIR}/licenses/PPSSPP.txt VERBATIM)
endif()
