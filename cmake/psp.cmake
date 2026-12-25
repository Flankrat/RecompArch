# SPDX-License-Identifier: GPL-3.0-or-later
# The PSP (families/psp): PPSSPP's parts as the console, in recomparch_psp, the library the program loads
# (runtime/family/family.h). Their source isn't in this repository: tools/psp/fetch_ppsspp.py fetches one commit of it into
# the toolchain cache, without the parts that are left out. Needs Python and git; the network only the first time.
# -DRECOMP_BUILD_PSP=OFF: the program is built without this console, and nothing is fetched.
option(RECOMP_BUILD_PSP "Build the PSP (families/psp; PPSSPP's source is fetched once)" ON)
if(RECOMP_BUILD_PSP AND NOT TARGET recomparch_psp)
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    if(NOT PPSSPP_DIR)
        execute_process(COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/../tools/psp/fetch_ppsspp.py
                        OUTPUT_VARIABLE PPSSPP_DIR OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE failed)
        if(failed)
            message(FATAL_ERROR "PPSSPP's source couldn't be fetched (tools/psp/fetch_ppsspp.py; it needs git and, the first time, the network)")
        endif()
    endif()
    # (only the library belongs to the program; the players without a window are for tests: recomparch_psp_parts below)
    add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../families/psp ${CMAKE_BINARY_DIR}/families/psp EXCLUDE_FROM_ALL)

    # What tools/tests/test_psp_console.py plays with, in one folder: RECOMP_PSP_PARTS=<build folder>/psp_parts
    set(PSP_PARTS ${CMAKE_BINARY_DIR}/psp_parts)
    set_target_properties(psp_play psp_family_play PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${PSP_PARTS}
        RUNTIME_OUTPUT_DIRECTORY_RELEASE ${PSP_PARTS} RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${PSP_PARTS})
    add_custom_target(recomparch_psp_parts
        COMMAND ${CMAKE_COMMAND} -E make_directory ${PSP_PARTS}/console_files/psp
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:recomparch_psp> ${PSP_PARTS}/
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PPSSPP_DIR}/assets/compat.ini ${PSP_PARTS}/console_files/psp/compat.ini
        DEPENDS psp_play psp_family_play recomparch_psp VERBATIM)
endif()
