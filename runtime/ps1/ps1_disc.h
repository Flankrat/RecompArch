/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_disc.h: the console's calls for files on the disc (ps1_disc.c), as ps1_system.c uses them. */
#ifndef RECOMPARCH_PS1_DISC_H
#define RECOMPARCH_PS1_DISC_H

#include "ps1_bus.h"

#define PS1_DISC_BACK 0x80001020u /* where a program that was started by another returns to: ps1_disc_program_ended */
#define PS1_DISC_STOP 0x80001030u /* where the console stays when there is nothing left to run */

void ps1_disc_start(void); /* after power-on */
/* As ps1_cards_call. Asked first: a name or a handle that isn't the disc's is left to the cards */
int ps1_disc_call(MipsState* s, uint32_t table, uint32_t n);
void ps1_disc_program_ended(MipsState* s);

#endif
