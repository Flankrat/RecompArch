/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_system.h: the console's own system as native code (ps1_system.c). */
#ifndef RECOMPARCH_PS1_SYSTEM_H
#define RECOMPARCH_PS1_SYSTEM_H

#include "ps1_bus.h"
#include "ps1_play.h"

int ps1_system(MipsState* s); /* a Ps1System (ps1_join_api.h) */
int ps1_system_has_handler(MipsState* s); /* 0: the program has put its own at 80000080, so every exception is its business */
void ps1_system_start(MipsState* s, void (*text)(char)); /* after power-on; text: what the program prints, may be NULL */
void ps1_system_resume(MipsState* s); /* back into the interrupted program */
int ps1_system_unknown(unsigned table, unsigned n); /* 1: the program made this call (table 0-2: A, B, C) and nobody has written it */
const Ps1UnknownCall* ps1_system_unknown_call(unsigned i); /* ps1_play.h */

#endif
