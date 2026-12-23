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

/* Before every instruction: leave when the time is up, an interrupt is to be taken, the address trap is on, or
 * the bus has noticed a change to compiled code (code_changed). The dispatcher outside sees to it; after
 * code_changed it sets that back to 0 and enters a function only if its bytes still have its CRC. A console whose
 * compiled code all lies in a cartridge never sets it.
 *
 * So a program that writes over itself runs the new instruction at once, interpreted or compiled. The real chip
 * may go on with the old one while that is in its instruction cache; which one it keeps isn't modelled, and a
 * program that wants the new one has to clear the cache anyway. */
#define V810_CHECK(at)                                                                          \
    if (c->cycles >= c->limit || v810_irq_ready(c) || (c->psw & V810_AE) || c->code_changed)    \
    {                                                                                           \
        c->pc = (at);                                                                           \
        return;                                                                                 \
    }

#endif
