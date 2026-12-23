/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What recompiled Z80 code (tools/z80/emit_blocks.py) needs besides z80_ops.h. */
#ifndef RECOMPARCH_Z80_BLOCKS_H
#define RECOMPARCH_Z80_BLOCKS_H

#include "z80_ops.h"

typedef struct Z80Block
{
    uint32_t addr;     /* where execution may enter                                    */
    void (*run)(Z80*); /* goes on from c->pc, comes back with c->pc where it stopped    */
    uint32_t first, size, crc; /* the program bytes it was made from                    */
} Z80Block;

/* Notes where the code stopped. */
#define Z80_HERE(at) (c->pc = (uint16_t)(at))

/* One more instruction is carried out by compiled code: a console that counts them defines this. */
#ifndef Z80_RAN
#define Z80_RAN(c) ((void)0)
#endif

/* Before every instruction: leave when the time is up, an interrupt is to be taken, or the bus has
 * noticed a change to compiled code (code_changed). The dispatcher outside sees to it; after
 * code_changed it sets that back to 0 and checks the CRCs of the functions concerned. */
#define Z80_CHECK(at)                                                                                        \
    if (c->cycles >= c->limit || z80_irq_ready(c) || c->code_changed)                                        \
    {                                                                                                        \
        Z80_HERE(at);                                                                                        \
        return;                                                                                              \
    }                                                                                                        \
    Z80_RAN(c);

#endif
