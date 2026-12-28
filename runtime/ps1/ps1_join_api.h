/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_join_api.h: what the family's own code calls in the patched core (ps1_join.h). */
#ifndef RECOMPARCH_PS1_JOIN_API_H
#define RECOMPARCH_PS1_JOIN_API_H

#include "ps1_bus.h"

/* Asked before every instruction or function the dispatcher starts: 1 when it did the work itself (a system
 * call; it has set s->pc and s->cycles), 0 to let the program run. */
typedef int (*Ps1System)(MipsState* s);

int ps1_join_init(Ps1System system); /* once the core has its memory; `system` may be NULL */
void ps1_join_free(void);
int ps1_join_add(const MipsPiece* piece);
MipsState* ps1_join_state(void);
void ps1_join_written(uint32_t addr, uint32_t bytes); /* memory changed without the processor (DMA) */
void ps1_join_flush(void); /* FlushCache: nobody goes on with instructions that memory no longer holds */
void ps1_join_start(uint32_t pc);
uint32_t ps1_join_pc(void); /* where the processor is, between two frames */

/* Memory as a system call sees it, for one byte or for a word at a multiple of 4: main memory, or the scratchpad (some programs
 * keep their stack there, or read a sector into it). Anywhere else a call reads 0 and writes nothing. */
static inline uint8_t* ps1_memory(MipsState* s, uint32_t a)
{
    static uint32_t nowhere;
    if (PS1_IS_RAM(a)) return s->ram + (a & s->ram_mask);
    if (PS1_IS_SCRATCHPAD(a)) return s->scratchpad + (a & 0x3FF);
    nowhere = 0;
    return (uint8_t*)&nowhere;
}

#endif
