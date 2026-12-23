/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ps1_bus.h: the PlayStation as recompiled code sees it (runtime/mips/mips_state.h says what a console
 * supplies). Included by the code of a game's library and by the core's side (ps1_join.h). The
 * registers and system registers are the core's own, so its interpreter can take over at any
 * instruction; main memory is read and written directly, everything else goes through `bus`. */
#ifndef RECOMPARCH_PS1_BUS_H
#define RECOMPARCH_PS1_BUS_H

#include <stdint.h>
#include <string.h>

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
} Ps1Bus;

struct MipsState
{
    uint32_t* r; /* the core's 32 registers, then LO and HI */
    uint32_t* cop0;
    uint8_t* ram;
    uint32_t ram_mask;
    uint32_t pc, npc, slot, pend_reg, pend_val, interp_next;
    int64_t cycles, limit;
    uint8_t* code_ok;
    uint32_t* code_move;
    const uint8_t* line_used; /* the code map (mips_code.h) */
    struct MipsCode* code;
    const Ps1Bus* bus;
    uint64_t compiled; /* cycles spent in compiled code */
    uint64_t interpreted; /* instructions the interpreter ran */
};

#define R32(n) (s->r[n])
#define W32(n, v) (s->r[n] = (uint32_t)(v))
#define MIPS_LO (s->r[32])
#define MIPS_HI (s->r[33])

/* Main memory answers after a few cycles; the processor goes on with what doesn't need the value.
 * This is what the core counts for a load nothing overlaps; its interpreter also counts the overlap. */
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
            s->cycles += PS1_LOAD_WAIT;                                                \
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
