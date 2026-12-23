/* SPDX-License-Identifier: GPL-3.0-or-later */
/* How recompiled NES code (tools/nes/recompile.py) reaches the console that runs it: include this, m6502_blocks.h and then
 * the recompiled file. The code may lie in the program or in a library of its own; it calls the console through the three
 * functions its M6502's `user` begins with. The console: nes_machine.h. */
#ifndef RECOMPARCH_NES_CODE_H
#define RECOMPARCH_NES_CODE_H

#include "m6502/m6502_state.h"

typedef struct NesCodeBus
{
    uint32_t (*read)(M6502* c, uint32_t addr); /* one cycle each, whatever happens in it */
    uint32_t (*opcode)(M6502* c, uint32_t addr); /* a read of an instruction's first byte */
    void (*write)(M6502* c, uint32_t addr, uint32_t value);
} NesCodeBus;

typedef struct NesMachineTime /* in the processor's cycles, those included in which a memory copy holds it */
{
    uint64_t all, compiled, in_ram;  /* in_ram: interpreted, because the code lies in RAM */
    uint64_t entries, own_bank;      /* times compiled code was entered; and switched away the bank it ran in */
} NesMachineTime;

struct M6502Block;
#ifdef NES_CODE /* a file of recompiled code */
#define M6502_RD(c, a) (((const NesCodeBus*)(c)->user)->read(c, a))
#define M6502_WR(c, a, v) (((const NesCodeBus*)(c)->user)->write(c, a, v))
#define M6502_KNOWN(c, a, v) ((void)(v), (void)((const NesCodeBus*)(c)->user)->read(c, a))
#define M6502_RD_OPCODE(c, a) (((const NesCodeBus*)(c)->user)->opcode(c, a))
#define M6502_KNOWN_OPCODE(c, a, v) ((void)(v), (void)((const NesCodeBus*)(c)->user)->opcode(c, a))
#include "m6502/m6502_blocks.h"
#endif
#endif
