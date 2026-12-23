/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What recompiled V30MZ code (tools/v30mz/emit_blocks.py) needs besides v30mz_ops.h. */
#ifndef RECOMPARCH_V30MZ_BLOCKS_H
#define RECOMPARCH_V30MZ_BLOCKS_H

#include "v30mz_ops.h"

/* The same bytes can be reached with several pairs of segment and offset, and the offset is in the code (calls
 * save it, branches add to it). So a block fits where both its 20-bit address and its offset do. Its bytes can run
 * over the end of memory (first + size above FFFFF) and go on at 0: a CRC and a look at writes have to wrap there. */
typedef struct V30Block
{
    uint32_t addr;             /* where execution may enter, 20 bits                       */
    uint16_t ip;               /* and its offset                                           */
    void (*run)(V30*);         /* goes on from c->ip, comes back with c->ip where it stopped */
    uint32_t first, size, crc; /* the program bytes it was made from                       */
} V30Block;

/* When the interpreter has to go on: the time is up, an interrupt may have to be taken, every instruction is to be
 * followed by a trap, or the bus has noticed a change to compiled code (code_changed). */
#define V30_STOP(c) ((c)->cycles >= (c)->limit || ((c)->irq && (c)->intf) || (c)->tf || (c)->code_changed)

/* Before every instruction. The dispatcher outside sees to the reason; after code_changed it sets that back to 0
 * and checks the CRCs of the functions concerned. */
#define V30_CHECK(at)     \
    if (V30_STOP(c))      \
    {                     \
        c->ip = (at);     \
        return;           \
    }

/* May recompiled code be entered now? Not between two rounds of a repeated instruction, and not while MOV CS has
 * given CS another value than the segment the program is read from: a branch would leave that segment. */
static inline int v30_can_enter(const V30* c)
{
    return !V30_STOP(c) && !c->halted && !c->repeating && c->q_cs == c->s[V30_CS];
}
static inline int v30_is_at(const V30* c, const V30Block* b)
{
    return b->ip == c->ip && b->addr == v30_code_addr(c);
}

#endif
