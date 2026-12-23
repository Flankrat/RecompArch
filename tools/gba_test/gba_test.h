/* SPDX-License-Identifier: GPL-3.0-or-later */
/* gba_test.h: the programs recomparch_gba_test compares, listed by a file made at build time
 * (make_tests.py, or for other programs its --also) */
#ifndef GBA_TEST_H
#define GBA_TEST_H
#include "gba_abi.h"

typedef struct GbaTestGame
{
    const char* title;
    const char* file;
    GbaGetGame code;        /* as the program builds it */
    GbaGetGame every;       /* the same code, stopping after every instruction */
} GbaTestGame;
extern const GbaTestGame g_games[];   /* ends with title NULL */
#endif
