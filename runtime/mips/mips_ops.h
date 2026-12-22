/* SPDX-License-Identifier: GPL-3.0-or-later */
/* mips_ops.h: the R3000A's less obvious instructions as plain functions on numbers, used by the
 * code tools/mips/semantics.py writes. The interpreter (r3000a_interp.h) has its own on purpose, so
 * the two check each other. Written for RecompArch from the processor's public description. */
#ifndef RECOMPARCH_MIPS_OPS_H
#define RECOMPARCH_MIPS_OPS_H

#include "mips_state.h"

/* ADD / SUB: whether the signed result doesn't fit */
static inline int mips_add_overflows(uint32_t a, uint32_t b)
{
    const uint32_t r = a + b;
    return (int)(((a ^ r) & (b ^ r)) >> 31);
}
static inline int mips_sub_overflows(uint32_t a, uint32_t b)
{
    const uint32_t r = a - b;
    return (int)(((a ^ b) & (a ^ r)) >> 31);
}

/* LWL / LWR on a little-endian processor: the word that holds the address, merged into the register */
static inline uint32_t mips_lwl(uint32_t old, uint32_t word, uint32_t addr)
{
    const unsigned up = 24 - 8 * (addr & 3);
    return (old & ((1u << up) - 1)) | word << up;
}
static inline uint32_t mips_lwr(uint32_t old, uint32_t word, uint32_t addr)
{
    const unsigned down = 8 * (addr & 3);
    return (old & ~(0xFFFFFFFFu >> down)) | word >> down;
}
/* SWL / SWR: the word in memory with the register's part put in */
static inline uint32_t mips_swl(uint32_t mem, uint32_t value, uint32_t addr)
{
    const unsigned down = 24 - 8 * (addr & 3);
    return (mem & ~(0xFFFFFFFFu >> down)) | value >> down;
}
static inline uint32_t mips_swr(uint32_t mem, uint32_t value, uint32_t addr)
{
    const unsigned up = 8 * (addr & 3);
    return (mem & ((1u << up) - 1)) | value << up;
}

/* DIV: no exception for a zero divisor or for the one quotient that doesn't fit; the R3000A leaves
 * these values */
static inline void mips_div(uint32_t a, uint32_t b, uint32_t* hi, uint32_t* lo)
{
    if (b == 0) { *hi = a; *lo = (a >> 31) ? 1u : 0xFFFFFFFFu; }
    else if (a == 0x80000000u && b == 0xFFFFFFFFu) { *hi = 0; *lo = a; }
    else { *hi = (uint32_t)((int32_t)a % (int32_t)b); *lo = (uint32_t)((int32_t)a / (int32_t)b); }
}
static inline void mips_divu(uint32_t a, uint32_t b, uint32_t* hi, uint32_t* lo)
{
    if (b == 0) { *hi = a; *lo = 0xFFFFFFFFu; }
    else { *hi = a % b; *lo = a / b; }
}

/* a store of part of a word; a console whose hardware registers can tell brings its own */
#ifndef MIPS_SWL
#define MIPS_SWL(s, addr, value, left) \
    MIPS_ST32(s, (addr) & ~3u, mips_swl(MIPS_LD32(s, (addr) & ~3u, left), value, addr), left)
#define MIPS_SWR(s, addr, value, left) \
    MIPS_ST32(s, (addr) & ~3u, mips_swr(MIPS_LD32(s, (addr) & ~3u, left), value, addr), left)
#endif

#endif
