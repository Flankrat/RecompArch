/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Z80's bus in BlastEm's consoles, for the interpreter and for recompiled code. */
#ifndef RECOMPARCH_SEGA_Z80_BUS_H
#define RECOMPARCH_SEGA_Z80_BUS_H

#include "sega_cpu.h"
#include "z80/z80_state.h"

/* BlastEm has functions of these names. */
#undef z80_run
#define z80_run recomp_z80_run
#define z80_reset recomp_z80_reset
#define z80_execute recomp_z80_execute

#define Z80_RAN(c) SEGA_COUNT_COMPILED(c)
#define Z80_PEEK(c, a) sega_z80_peek(c, (a) & 0xFFFF)
#define Z80_FETCH(c, a) sega_z80_rd(c, a)
/* Recompiled code only runs from memory that never makes the processor wait (sega_z80.c). */
#define Z80_FETCH_TIME(c, a) ((void)(a))
#define Z80_RD(c, a) sega_z80_rd(c, a)
#define Z80_RD_TIME(c, a) ((void)(a))
#define Z80_WR(c, a, v) sega_z80_wr(c, a, v)
#define Z80_IN(c, port) sega_z80_in(c, port)
#define Z80_OUT(c, port, v) sega_z80_out(c, port, v)
#define Z80_IDLE(c, n) ((void)(c), (void)(n))
#define Z80_INT_VECTOR(c) sega_z80_vector(c)

#endif
