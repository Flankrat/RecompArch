/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What tools/build_rom_code.py puts beside a game's code: the one function its library exports. Here for the library of
 * recomparch_ws_family_test's game. WS_TEST_OLD: a library that no program version of today can use. */
#include "retro_mesen/ws_library.h"

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

#ifdef WS_TEST_RULES /* the second game's */
#define ws_library ws_rules
#endif
const WsGame* ws_library(uint32_t abi);
EXPORT const WsGame* recomp_ws_game(uint32_t abi)
{
#ifdef WS_TEST_OLD
    abi++;
#endif
    return ws_library(abi);
}
