/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What recompiled HuC6280 code (tools/huc6280/emit_blocks.py) needs besides huc6280_ops.h, and the rules for its memory map.
 *
 * The processor sees 64 KB in eight windows of 8 KB; each shows one bank of the card, the console's memory or its chips. So a
 * function is named by where execution enters it (addr) and by the place in the card its byte comes from (place). No function
 * reaches over the end of a window. Before entering one, the console looks what is mapped there now: huc6280_block_fits.
 *
 * WHILE a function runs, the program may map another bank into its window (TAM, or a write some cards take as a choice of bank).
 * The console notices and sets c->code_changed: the function then stops before its next instruction, with everything written back,
 * and is looked up again. The chip reads nothing ahead, so that is early enough. */
#ifndef RECOMPARCH_HUC6280_BLOCKS_H
#define RECOMPARCH_HUC6280_BLOCKS_H

#include "huc6280_ops.h"

typedef struct Huc6280Block
{
    uint32_t addr, place;      /* where execution may enter; the same as a place in the card      */
    void (*run)(Huc6280*);     /* goes on from c->pc, comes back with c->pc where it stopped      */
    uint32_t first, size, crc; /* the program bytes it was made from, as addresses                */
} Huc6280Block;

/* Whether the function's window shows its bank now. where(user, address): the place in the card whose byte the processor
 * would read there, or 0xFFFFFFFF if it's none. */
static inline int huc6280_block_fits(const Huc6280Block* b, uint32_t (*where)(void* user, uint32_t addr), void* user)
{
    return where(user, b->addr) == b->place;
}

/* Reads n bytes of the program that were known when it was compiled */
static inline void huc6280_known(Huc6280* c, uint32_t a, uint32_t n) { HUC6280_KNOWN(c, a, n); }

/* Notes where the code stopped. */
#define HUC6280_HERE(at) (c->pc = (uint16_t)(at))

/* Before every instruction: leave when the time is up, somebody asks for an interrupt, or the program isn't what it was. The
 * dispatcher outside sees to it, and sets code_changed back to 0. */
#define HUC6280_CHECK(at)                                                                                    \
    if (c->cycles >= c->limit || c->interrupt || c->code_changed)                                            \
    {                                                                                                        \
        HUC6280_HERE(at);                                                                                    \
        return;                                                                                              \
    }

#endif
