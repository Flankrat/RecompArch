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

#endif
