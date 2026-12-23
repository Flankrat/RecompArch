/* SPDX-License-Identifier: GPL-3.0-or-later */
/* recomparch_md_test_library: a Genesis game library with no code in it, for recomparch_md_family_test.
 * The test tells it which game file it claims to be made from (md_test_library_claim) before the family
 * loads it, so the family's checks of the library (md_family.cpp: the program version, the file's size
 * and CRC-32) can each be seen to work. Both load the same file, so they share this one copy of s_game. */
#include "retro_sega/sega_library.h"

#include <stddef.h>

#ifdef _WIN32
#define TEST_EXPORT __declspec(dllexport)
#else
#define TEST_EXPORT __attribute__((visibility("default")))
#endif

static SegaGame s_game = { SEGA_LIBRARY_ABI, 0, 0, 0, 0, NULL, NULL };

/* abi: the program version the library says it was made for; size, crc32: the game file's */
TEST_EXPORT void md_test_library_claim(uint32_t abi, uint32_t size, uint32_t crc32)
{
    s_game.abi = abi;
    s_game.rom_size = size;
    s_game.rom_crc32 = crc32;
}

TEST_EXPORT const SegaGame* recomp_sega_game(uint32_t abi, const SegaHost* host)
{
    (void)abi;    /* (answers whatever it is asked: the family's own check of s_game.abi is what is tested) */
    (void)host;
    return &s_game;
}
