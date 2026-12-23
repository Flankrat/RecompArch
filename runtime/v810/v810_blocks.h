/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What recompiled V810 code (tools/v810/emit_blocks.py) needs besides v810_ops.h. */
#ifndef RECOMPARCH_V810_BLOCKS_H
#define RECOMPARCH_V810_BLOCKS_H

#include "v810_ops.h"

typedef struct V810Block
{
    uint32_t addr;             /* where execution may enter                                 */
    void (*run)(V810*);        /* goes on from c->pc, comes back with c->pc where it stopped */
    uint32_t first, size, crc; /* the program bytes it was made from                        */
} V810Block;

/* Before every instruction: leave when the time is up, an interrupt is to be taken or the address
 * trap is on. The dispatcher outside sees to it. */
#define V810_CHECK(at)                                                       \
    if (c->cycles >= c->limit || v810_irq_ready(c) || (c->psw & V810_AE))    \
    {                                                                        \
        c->pc = (at);                                                        \
        return;                                                              \
    }

#endif
