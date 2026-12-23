/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_bus.h: the PlayStation as recompiled code sees it (runtime/mips/mips_state.h says what a console
 * supplies). Included by the code of a game's library and by the core's side (ps1_join.h). The
 * registers and system registers are the core's own, so its interpreter can take over at any
 * instruction; main memory is read and written directly, everything else goes through `bus`.
 *
 * The waits (loads, the multiplier, the instruction cache) follow the core's processor,
 * cpu.c and cpu_run.h of Beetle PSX, which come from Mednafen: Copyright (C) 2011-2016 Mednafen Team, GPL-2.0-or-later. */
#ifndef RECOMPARCH_PS1_BUS_H
#define RECOMPARCH_PS1_BUS_H

#include <stdint.h>
#ifdef PS1_GAME_LIBRARY /* (a game's library is built without a C library: tools/build_rom_code.py) */
#define memcpy __builtin_memcpy
#else
#include <string.h>
#endif

#define MIPS_STATE_FROM_CONSOLE
typedef struct MipsState MipsState;

typedef struct Ps1Bus
{
    /* anything that isn't main memory; size in bytes, `left` as in mips_state.h */
    uint32_t (*load)(MipsState*, uint32_t addr, unsigned size, int left);
    void (*store)(MipsState*, uint32_t addr, uint32_t value, unsigned size, int left);
    void (*code_written)(MipsState*, uint32_t addr);
    /* the geometry coprocessor */
    uint32_t (*gte_read)(MipsState*, unsigned reg, int left); /* reg: 0-31 data, 32-63 control */
    void (*gte_write)(MipsState*, unsigned reg, uint32_t value, int left);
    void (*gte_run)(MipsState*, uint32_t command, int left);
    void (*cache_fill)(MipsState*, uint32_t addr); /* an instruction that isn't in the cache: from there to the line's end */
    void (*gte_wait)(MipsState*, int left); /* until the geometry coprocessor has done its command */
} Ps1Bus;

struct MipsState
{
    uint32_t* r; /* the core's 32 registers, then LO and HI */
    uint32_t* cop0;
    uint8_t* ram;
    uint32_t ram_mask;
    uint8_t* scratchpad; /* the processor's own 1 KB */
    uint32_t pc, npc, slot, pend_reg, pend_val, interp_next;
    int64_t cycles, limit;
    uint8_t* code_ok;
    uint32_t* code_move;
    const uint8_t* line_used; /* the code map (mips_code.h) */
    struct MipsCode* code;
    const Ps1Bus* bus;
    const uint32_t* cache; /* the core's instruction cache: for each of 1024 words where it comes from, then the word */
    int64_t hilo_ready; /* when the multiplier will be done */
    int32_t load_wait; /* what is left of the last load's time, for the instructions that overlap it */
    int32_t ahead; /* how many of the next block's cycles overlap that load */
    uint64_t compiled; /* cycles spent in compiled code */
    uint64_t interpreted; /* instructions the interpreter ran */
    uint32_t over; /* a load on its way when compiled code left for an address only the run knew: 0x40 | its register, 0x80: just begun */
    int32_t over_wait; /* and what is left of its time */
};

#define R32(n) (s->r[n])
#define W32(n, v) (s->r[n] = (uint32_t)(v))
#define MIPS_LO (s->r[32])
#define MIPS_HI (s->r[33])

/* Main memory answers after a few cycles; the processor goes on with what doesn't need the value (MIPS_OVERLAP). The
 * numbers here and below are the core's (cpu.c, cpu_run.h), so compiled code takes the time its interpreter takes. */
#ifndef PS1_LOAD_WAIT
#define PS1_LOAD_WAIT 5
#endif
#define PS1_IS_RAM(a) (((a) & 0x1FFFFFFFu) < 0x800000u && ((a) >> 29 == 0 || (a) >> 29 == 4 || (a) >> 29 == 5))

/* memory holds little-endian values, as every machine this runs on */
#define PS1_LOAD(bits, bytes)                                                          \
    static inline uint32_t ps1_ld##bits(MipsState* s, uint32_t a, int left)            \
    {                                                                                  \
        if (PS1_IS_RAM(a))                                                             \
        {                                                                              \
            uint##bits##_t v;                                                          \
            memcpy(&v, s->ram + (a & s->ram_mask), bytes);                             \
            s->cycles += s->load_wait = PS1_LOAD_WAIT;                                 \
            return v;                                                                  \
        }                                                                              \
        return s->bus->load(s, a, bytes, left);                                        \
    }                                                                                  \
    static inline void ps1_st##bits(MipsState* s, uint32_t a, uint32_t value, int left) \
    {                                                                                  \
        if (PS1_IS_RAM(a))                                                             \
        {                                                                              \
            const uint##bits##_t v = (uint##bits##_t)value;                            \
            memcpy(s->ram + (a & s->ram_mask), &v, bytes);                             \
            if (s->line_used[(a & s->ram_mask) >> 4]) s->bus->code_written(s, a);      \
            return;                                                                    \
        }                                                                              \
        s->bus->store(s, a, value, bytes, left);                                       \
    }
PS1_LOAD(8, 1)
PS1_LOAD(16, 2)
PS1_LOAD(32, 4)

#define MIPS_LD8(s, a, left) ps1_ld8(s, a, left)
#define MIPS_LD16(s, a, left) ps1_ld16(s, a, left)
#define MIPS_LD32(s, a, left) ps1_ld32(s, a, left)
#define MIPS_ST8(s, a, v, left) ps1_st8(s, a, v, left)
#define MIPS_ST16(s, a, v, left) ps1_st16(s, a, v, left)
#define MIPS_ST32(s, a, v, left) ps1_st32(s, a, v, left)

/* the scratchpad is part of the processor and answers at once */
#define PS1_IS_SCRATCHPAD(a) (((a) & 0x7FFFFC00u) == 0x1F800000u)
#define MIPS_LOAD_ALONE(s, a) ((void)((s)->cycles += PS1_IS_SCRATCHPAD(a) ? 0 : 2))
static inline void ps1_overlap(MipsState* s, int32_t n)
{
    if (n > s->load_wait) n = s->load_wait;
    s->load_wait -= n;
    s->cycles -= n;
}
#define MIPS_OVERLAP(s, n) ps1_overlap(s, n)
/* Where the overlap goes on in the next block, that block takes it off what it charges. (Not before: if the program is left
 * just there, a device's clock would run backwards.) */
static inline void ps1_overlap_ahead(MipsState* s, int32_t n)
{
    s->ahead = n < s->load_wait ? n : s->load_wait;
    s->load_wait = 0;
}
static inline void ps1_ahead(MipsState* s, int32_t cost)
{
    const int32_t n = s->ahead < cost ? s->ahead : cost;
    s->ahead -= n;
    s->cycles -= n;
}
#define MIPS_OVERLAP_AHEAD(s, n) ps1_overlap_ahead(s, n)
#define MIPS_CYCLES(s, n) ((void)((s)->cycles += (n)), (n) > 0 && (s)->ahead ? ps1_ahead(s, n) : (void)0)
#define MIPS_OVERLAP_END(s) ((void)((s)->load_wait = 0))
/* The same where a function returns or is called through a pointer: the code that is entered next has a list of what its first
 * instructions name, and takes off those up to the one that names the load's register. */
static inline void ps1_overlap_left(MipsState* s, uint32_t reg, uint32_t fresh)
{
    s->over = s->load_wait > 0 ? 0x40 | reg | fresh << 7 : 0;
    s->over_wait = s->load_wait;
    s->load_wait = 0;
}
static inline uint32_t ps1_overlap_take(MipsState* s)
{
    const uint32_t over = s->over;
    s->over = 0;
    return over;
}
#define MIPS_OVERLAP_LEFT(s, reg, fresh) ps1_overlap_left(s, reg, fresh)
#define MIPS_OVERLAP_TAKE(s) ps1_overlap_take(s)
#define MIPS_OVERLAP_HERE(s, over, addr, named, here, n) ps1_overlap_here(s, over, addr, named, here, n)
/* a word for the geometry coprocessor: there a cycle earlier than others, and nothing overlaps it */
static inline uint32_t ps1_ld32_cop2(MipsState* s, uint32_t a, int left)
{
    const uint32_t v = ps1_ld32(s, a, left);
    if (s->load_wait) s->cycles--;
    s->load_wait = 0;
    return v;
}
#define MIPS_LD32_COP2(s, a, left) ps1_ld32_cop2(s, a, left)
#define MIPS_COP2_WAIT(s, left) (s)->bus->gte_wait(s, left)

/* The multiplier works by itself; its time depends on how many bits the first number has. */
static inline void ps1_mult_busy(MipsState* s, uint32_t bits, int left)
{
    s->hilo_ready = s->cycles - left + (bits < 0x800u ? 7 : bits < 0x100000u ? 10 : 14);
}
#define MIPS_MULT_BUSY(s, a, left) ps1_mult_busy(s, (a) ^ (uint32_t)((int32_t)(a) >> 31), left)
#define MIPS_MULTU_BUSY(s, a, left) ps1_mult_busy(s, a, left)
#define MIPS_DIV_BUSY(s, left) ((void)((s)->hilo_ready = (s)->cycles - (left) + 37))
static inline void ps1_hilo_wait(MipsState* s, int left)
{
    const int64_t wait = s->hilo_ready - (s->cycles - left);
    if (wait == 1) s->hilo_ready--; /* (the last cycle overlaps) */
    if (wait <= 1) return;
    s->load_wait = s->load_wait > wait ? s->load_wait - (int32_t)wait : 0;
    s->cycles += wait;
}
#define MIPS_HILO_WAIT(s, left) ps1_hilo_wait(s, left)

/* 1024 words of instructions, four to a line; a miss reads from the word that is wanted to the line's end */
#define MIPS_IS_CACHED(s, a) ((s)->cache[((a) & 0xFFCu) >> 1] == (a))
/* (as emit.py's _overlap_ahead counts for an address it knows) */
static inline void ps1_overlap_here(MipsState* s, uint32_t over, uint32_t addr, const uint32_t* named, int here, int count)
{
    int32_t n = 0;
    int i, fresh = over >> 7 & 1;
    for (i = 0; i < count; i++, fresh = 0)
    {
        const uint32_t a = addr + 4 * (uint32_t)i;
        if (fresh) continue;
        if (i < here && (i == 0 || !(a & 15)) && !MIPS_IS_CACHED(s, a)) break;
        n++;
        if (named[i] >> (over & 31) & 1) break;
    }
    s->ahead = n < s->over_wait ? n : s->over_wait;
}
#define MIPS_CACHE_LINE(s, a) \
    do { if (!MIPS_IS_CACHED(s, a)) (s)->bus->cache_fill(s, a); } while (0)
#define MIPS_CACHE_LINE_AFTER_LOAD(s, a) \
    do { const int32_t w = (s)->load_wait; MIPS_CACHE_LINE(s, a); (s)->load_wait = w; } while (0)

/* SWL, SWR: only the bytes that change are written, nothing is read. In main memory the word can be read without anybody
 * noticing; a hardware register gets what the processor would send. */
static inline void ps1_swl(MipsState* s, uint32_t a, uint32_t v, int left)
{
    const uint32_t word = a & ~3u;
    if ((a & 3) == 3) ps1_st32(s, word, v, left);
    else if ((a & 3) == 1) ps1_st16(s, word, v >> 16, left);
    else if ((a & 3) == 0) ps1_st8(s, word, v >> 24, left);
    else { ps1_st16(s, word, v >> 8 & 0xFFFFu, left); ps1_st8(s, word + 2, v >> 24, left); }
}
static inline void ps1_swr(MipsState* s, uint32_t a, uint32_t v, int left)
{
    if ((a & 3) == 0) ps1_st32(s, a, v, left);
    else if ((a & 3) == 2) ps1_st16(s, a, v & 0xFFFFu, left);
    else if ((a & 3) == 3) ps1_st8(s, a, v & 0xFFu, left);
    else { ps1_st8(s, a, v & 0xFFu, left); ps1_st16(s, a + 1, v >> 8 & 0xFFFFu, left); }
}
#define MIPS_SWL(s, a, v, left) ps1_swl(s, a, v, left)
#define MIPS_SWR(s, a, v, left) ps1_swr(s, a, v, left)

#define MIPS_COP2_READ(s, reg, left) (s)->bus->gte_read(s, reg, left)
#define MIPS_COP2_WRITE(s, reg, value, left) (s)->bus->gte_write(s, reg, value, left)
#define MIPS_COP2_CTRL_READ(s, reg, left) (s)->bus->gte_read(s, (reg) + 32, left)
#define MIPS_COP2_CTRL_WRITE(s, reg, value, left) (s)->bus->gte_write(s, (reg) + 32, value, left)
#define MIPS_COP2_OP(s, word, left) (s)->bus->gte_run(s, word, left)

#define MIPS_CODE_PTR(s, a, len) (PS1_IS_RAM(a) ? (s)->ram + ((a) & (s)->ram_mask) : (uint8_t*)0)
#define MIPS_CODE_LINE(a) (((a) & 0x1FFFFFu) >> 4)
#define MIPS_CODE_LINES (0x200000u >> 4)

#include "mips_state.h"

#endif
