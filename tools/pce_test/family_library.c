/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What tools/build_rom_code.py adds to a TurboGrafx-16 game's library (tools/library_cores/core_pce.py), for the family's test. */
#include "retro_mesen/pce_game.h"

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

const PceGame* pce_game(uint32_t abi);
EXPORT const PceGame* recomp_pce_game(uint32_t abi) { return pce_game(abi); }
