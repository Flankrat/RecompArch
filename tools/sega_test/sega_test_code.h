/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SEGA_TEST_CODE_H
#define SEGA_TEST_CODE_H
#include "sega_cpu.h"
/* The test program's recompiled code (code.c): used by consoles opened from now on, or not. */
void sega_test_use_code(int on);
/* The same for the small Z80 program of probes.c (make_code.py, own_z80): 0 not, 1 all of it, 2 without the
 * instructions that change; 3: busy_z80's, without its ld a,n. */
void sega_test_use_own_z80(int how);
extern const unsigned char own_z80[256], busy_z80[256];
/* probes.c: two 68000 functions that start at place, shorter and longer bytes long (never run) */
void sega_test_use_two_starts(unsigned place, unsigned shorter, unsigned longer);
/* probes.c: a "recompiled" function for the size bytes at a place in rom that makes BlastEm give up, when armed. */
void sega_test_use_giving_up(const unsigned char* rom, unsigned place, unsigned size);
extern int sega_test_armed;

/* probes.c; gives the number of failures. */
int sega_test_probes(const unsigned char* rom, unsigned size);
#endif
