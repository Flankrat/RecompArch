/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What tools/build_rom_code.py puts beside a game's code: the one function its library exports. Here for the library of
 * recomparch_snes_family_test's game. SNES_TEST_OLD: a library that no program version of today can use. */
#include "retro_mesen/snes_game.h"

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

const SnesGame* snes_library(uint32_t abi, const SnesCodeBus* bus);
EXPORT const SnesGame* recomp_snes_game(uint32_t abi, const SnesCodeBus* bus)
{
#ifdef SNES_TEST_OLD
    abi++;
#endif
    return snes_library(abi, bus);
}
