/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_cards.h: the console's calls for memory cards (ps1_cards.c), as ps1_system.c uses them. */
#ifndef RECOMPARCH_PS1_CARDS_H
#define RECOMPARCH_PS1_CARDS_H

#include "ps1_bus.h"

void ps1_cards_start(void); /* after power-on */
/* A call of table 0 (A) or 1 (B): 1 done, 2 s->pc stays (the program waits in the call), 0 not one of these */
int ps1_cards_call(MipsState* s, uint32_t table, uint32_t n);
/* At every vertical blank, again and again until it says 0: the next event to set off */
int ps1_cards_event(uint32_t* cls, uint32_t* spec);

/* The console has one list of open files for both devices, 2 to 15 (0 and 1 are the program's text). `slot`: which card, or the disc */
enum { PS1_ON_DISC = 2 };
typedef struct Ps1File { uint32_t used, slot, first, size, pos, mode, error; } Ps1File;
Ps1File* ps1_file(uint32_t fd); /* NULL: not open */
uint32_t ps1_file_new(uint32_t slot, uint32_t first, uint32_t size, uint32_t mode); /* 0: all are in use */
void ps1_file_error(uint32_t error); /* what call B(54) answers */

#endif
