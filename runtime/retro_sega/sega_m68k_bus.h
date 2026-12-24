/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The 68000's bus in BlastEm's consoles, for the interpreter and for recompiled code. */
#ifndef RECOMPARCH_SEGA_M68K_BUS_H
#define RECOMPARCH_SEGA_M68K_BUS_H

#include "sega_cpu.h"

#define M68K_SR_WRITTEN(c) sega_m68k_sr_written(c)
/* BlastEm has functions of these names. */
#undef m68k_reset
#define m68k_reset recomp_m68k_reset

#include "m68k/m68k_state.h"

#define M68K_RAN(c) SEGA_COUNT_COMPILED(c)

#define M68K_RD16(c, a, fc) sega_m68k_rd16(c, a)
#define M68K_RD8(c, a, fc) sega_m68k_rd8(c, a)
#define M68K_WR16(c, a, v, fc) sega_m68k_wr16(c, a, v)
#define M68K_WR8(c, a, v, fc) sega_m68k_wr8(c, a, v)
#define M68K_IFETCH(c, a) sega_m68k_rd16(c, a)
/* Recompiled code only runs from cartridge ROM (sega_m68k.c sees to it), which never makes the
 * processor wait. Only the place is noted: what is left on the bus can be read from nowhere. */
#define M68K_IFETCH_TIME(c, a) ((void)(((SegaCpuBus*)(c)->user)->fetched = (a)))
#define M68K_IDLE(c, n) ((void)(c), (void)(n))
#define M68K_TAS(c, a, fc) sega_m68k_tas(c, a)
#define M68K_IACK(c, level) sega_m68k_iack(c, level)
#define M68K_RESET_LINE(c) sega_m68k_reset_line(c)

#endif
