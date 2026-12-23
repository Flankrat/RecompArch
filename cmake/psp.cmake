# SPDX-License-Identifier: GPL-3.0-or-later
# The PSP (families/psp): PPSSPP's parts as the console, in recomparch_psp, the library the program loads
# (runtime/family/family.h). Only with -DRECOMP_BUILD_PSP=ON, because PPSSPP's source has to be fetched first
# (python tools/psp/fetch_ppsspp.py). Without it there is no such target, and the program is built without this console.
if(RECOMP_BUILD_PSP AND NOT TARGET recomparch_psp)
    add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../families/psp ${CMAKE_BINARY_DIR}/families/psp)
endif()
