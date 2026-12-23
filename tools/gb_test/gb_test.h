/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The programs recomparch_gb_test runs (made by make_tests.py) */
#ifndef GB_TEST_H
#define GB_TEST_H
#include "gbr_abi.h"

typedef struct GbTestGame
{
    const char* title;
    const char* file;                 /* in the roms folder */
    const GbrGame* (*code)(void);
} GbTestGame;

extern const GbTestGame g_games[];    /* ends with a row of zeros */
#endif
