/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What tools/build_rom_code.py puts beside a game's code: the one function its library exports. Here for the library of
 * recomparch_n64_family_test's game. N64_TEST_OLD: a library that no program version of today can use. */
#include "n64_library.h"

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

const N64Game* n64_game(uint32_t abi);
EXPORT const N64Game* recomp_n64_game(uint32_t abi)
{
#ifdef N64_TEST_OLD
    abi++;
#endif
    return n64_game(abi);
}
