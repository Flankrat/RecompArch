/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What tools/build_rom_code.py puts beside a game's code: the one function its library exports. Here for the library of
 * recomparch_vb_family_test's game. VB_TEST_OLD: a library that no program version of today can use. */
#include "retro_vb/vb_library.h"

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

const VbGame* vb_library(uint32_t abi);
EXPORT const VbGame* recomp_vb_game(uint32_t abi)
{
#ifdef VB_TEST_OLD
    abi++;
#endif
    return vb_library(abi);
}
