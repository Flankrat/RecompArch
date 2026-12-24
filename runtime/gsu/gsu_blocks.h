/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Super FX (GSU) as recompiled code sees it (tools/gsu/emit_blocks.py): its registers and flags, and what the code asks
 * of the console. Stage B, first slice: register and flow instructions only (the emitter lists them); everything else stays
 * with MesenCE's interpreter. Written from the chip's published description; behaviour checked against MesenCE's Gsu.
 *
 * The chip reads one byte ahead: the instruction it runs is the byte read before (buf), and while it runs, the next one is
 * read at R15. A function made for the instruction at address A is entered with r[15] == A + 1 and buf == the byte at A,
 * and with no prefix pending (alt1, alt2, with, src and dst all 0). Where it stops, the same holds for the next one. */
#ifndef RECOMPARCH_GSU_BLOCKS_H
#define RECOMPARCH_GSU_BLOCKS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GsuRegs
{
    uint16_t r[16];
    uint8_t z, c, s, ov;      /* SFR's flags */
    uint8_t alt1, alt2, with; /* prefixes: ALT1/2/3 and WITH (the "B" flag) */
    uint8_t src, dst;         /* FROM / TO registers (0 when none was given) */
    uint8_t buf;              /* the byte read ahead: the next instruction */
    uint8_t running;          /* STOP clears it */
    uint8_t pbr;              /* program bank */
    uint64_t cycles, limit;   /* the chip's clock (MesenCE's CycleCount); a function leaves before an instruction once
                               * cycles >= limit, as MesenCE's Gsu::Run stops calling Exec */
    void* user;               /* the console's */
} GsuRegs;

/* The console gives these. gsu_fetch: the chip reads the byte at (pbr, at) ahead, and its clock goes on for as long as that
 * takes (cache or program; the console knows which); the byte is returned. gsu_peek: the byte, and nothing else. */
uint8_t gsu_fetch(GsuRegs* g, uint16_t at);
uint8_t gsu_peek(GsuRegs* g, uint16_t at);

typedef struct GsuBlock
{
    uint32_t addr;          /* pbr << 16 | address of the first instruction */
    void (*run)(GsuRegs*);
} GsuBlock;

#ifndef GSU_AFTER
/* After each instruction, with what R15 and the byte read ahead are now (the struct's own are kept only where the code
 * leaves): tests trace here. */
#define GSU_AFTER(g, r15, buf) ((void)0)
#endif

/* Before every instruction: leave when the time is up, with R15 and the byte read ahead as the chip has them then. */
#define GSU_CHECK(r15_now, buf_now)                                                                           \
    if (g->cycles >= g->limit)                                                                                \
    {                                                                                                         \
        g->r[15] = (uint16_t)(r15_now);                                                                       \
        g->buf = (uint8_t)(buf_now);                                                                          \
        return;                                                                                               \
    }

/* What most instructions do at their end: no prefix pending (MesenCE: ResetFlags) */
#define GSU_DONE() (g->alt1 = g->alt2 = g->with = g->src = g->dst = 0)

#ifdef __cplusplus
}
#endif
#endif
