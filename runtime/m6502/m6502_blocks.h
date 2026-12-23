/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What recompiled 6502 code (tools/m6502/emit_blocks.py) needs besides m6502_ops.h, and the
 * rules for cartridges that show different code at the same address.
 *
 * A function is named by where execution enters it (addr) and by the place in the cartridge's
 * program its byte comes from (place). Before entering one, the console looks what is mapped now:
 * m6502_block_fits. For code in RAM the place says nothing; there it compares the CRC-32 of the bytes.
 * It enters none while c->interrupt or c->jammed is set (m6502_step does what follows then), and looks
 * none up where the cartridge shows nothing (0xFFFFFFFF): the table of a game without any recompiled
 * code has one row with that place and no function.
 *
 * WHILE a function runs, the program may switch its own bank away or write over itself. The bus
 * notices both, since every access goes through it, and sets c->code_changed: the function then stops
 * before its next instruction, with everything written back, and is looked up again. A 6502 reads
 * nothing ahead, so that is early enough. (The one instruction that writes before it has read all
 * of itself is JSR; it looks for itself.) */
#ifndef RECOMPARCH_M6502_BLOCKS_H
#define RECOMPARCH_M6502_BLOCKS_H

#include "m6502_ops.h"

typedef struct M6502Block
{
    uint32_t addr, place;      /* where execution may enter; the same as a place in the cartridge */
    void (*run)(M6502*);       /* goes on from c->pc, comes back with c->pc where it stopped      */
    uint32_t first, size, crc; /* the program bytes it was made from, as addresses                */
} M6502Block;

/* Whether the console shows the whole function's place now. where(user, address): the place in the
 * cartridge whose byte the processor would read there, or 0xFFFFFFFF if it's none. It looks at the first
 * byte and at every 1 KB border: NES 2.0 mapper 347 has one at CC00, where the program ends and RAM begins. */
static inline int m6502_block_fits(const M6502Block* b, uint32_t (*where)(void* user, uint32_t addr), void* user)
{
    const uint32_t shift = b->place - b->addr, last = b->first + b->size - 1;
    uint32_t a = b->first;
    for (;;)
    {
        if (where(user, a) != a + shift)
            return 0;
        a = (a | 0x3FF) + 1;
        if (a > last)
            return 1;
    }
}

/* Notes where the code stopped. */
#define M6502_HERE(at) (c->pc = (uint16_t)(at))

/* Before every instruction: leave when the time is up, an interrupt follows, or the program isn't
 * what it was. The dispatcher outside sees to it, and sets code_changed back to 0. */
#define M6502_CHECK(at)                                                                                      \
    if (c->cycles >= c->limit || c->interrupt || c->code_changed)                                            \
    {                                                                                                        \
        M6502_HERE(at);                                                                                      \
        return;                                                                                              \
    }

#endif
