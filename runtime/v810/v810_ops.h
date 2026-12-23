/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What V810 instructions compute, for the interpreter and for recompiled code (both written out by
 * tools/v810). Plain C, no library calls: a player's game code is built from it as well.
 *
 * The console's bus header comes first and defines, for addresses as the program computed them (already
 * even, or a multiple of four, where the access needs it):
 *   V810_RD8/RD16/RD32(c, addr), V810_WR8/WR16/WR32(c, addr, value)
 *   V810_FETCH(c, addr)      a halfword of the program, for the interpreter
 * and may define
 *   V810_IN8.., V810_OUT8..  the I/O space; without them it is the memory (as on the Virtual Boy)
 *   V810_CACHE(c, value)     CHCW was written: the instruction cache is switched, cleared or dumped
 * An access happens at the moment c->cycles says; waiting for slow memory is added by the bus. */
#ifndef RECOMPARCH_V810_OPS_H
#define RECOMPARCH_V810_OPS_H

#include "v810_state.h"

#ifndef V810_IN8
#define V810_IN8(c, a) V810_RD8(c, a)
#define V810_IN16(c, a) V810_RD16(c, a)
#define V810_IN32(c, a) V810_RD32(c, a)
#define V810_OUT8(c, a, v) V810_WR8(c, a, v)
#define V810_OUT16(c, a, v) V810_WR16(c, a, v)
#define V810_OUT32(c, a, v) V810_WR32(c, a, v)
#endif
#ifndef V810_CACHE
#define V810_CACHE(c, v) ((void)0)
#endif
/* V810_HALT_STOPS(c): whether a processor in HALT stops now. Default: at once. The Virtual Boy (vb_bus.h) follows Beetle VB,
 * whose processor goes on with the instructions behind HALT until the time to the next event is up, and only then stops
 * (v810_oploop.inc looks at Halted only between two runs of its inner loop); the console sets c->halt_wait there.
 * Not modelled: Beetle's CHECK_HALTED, which after MUL, DIV, the float group, TRAP and exceptions jumps the clock straight to
 * the next event when the processor is halted but not yet waiting (only reachable when such an instruction follows HALT). */
#ifndef V810_HALT_STOPS
#define V810_HALT_STOPS(c) 1
#endif

/* ---- time ----
 * As Beetle VB's accurate V810 counts it (libretro/beetle-vb-libretro 3d8052c, mednafen/hw_cpu/v810: v810_oploop.inc,
 * v810_cpu.cpp RDOP/RDCACHE/BRANCH_ALIGN_CHECK and the float and bit string functions), the console's base emulator.
 * The Virtual Boy's buses are 16 bits wide everywhere, so a word takes two accesses. Bit strings: so many per word and
 * so many once, from NEC's tables as MAME quotes them (src/devices/cpu/v810/v810.cpp, "Table 5-12" and "5-13"). */
#define V810_T_ONE 1
#define V810_T_JUMP 3
#define V810_T_MUL 13
#define V810_T_DIV 38
#define V810_T_DIVU 36
#define V810_T_CMPF 7 /* the float group: 1, and its own time on top (FPU subops) */
#define V810_T_CVT_WS 6
#define V810_T_CVT_SW 9
#define V810_T_TRNC_SW 8
#define V810_T_ADDF 9
#define V810_T_SUBF 12
#define V810_T_MULF 8
#define V810_T_DIVF 44
#define V810_T_XB 2
#define V810_T_XH 2
#define V810_T_REV 2
#define V810_T_MPYHW 9
#define V810_T_CAXI 26
#define V810_T_MASK 1
#define V810_T_SYSREG 1
#define V810_T_TRAP 15
#define V810_T_RETI 10
#define V810_T_BITS_WORD 6
#define V810_T_SEARCH_WORD 3
#define V810_T_BITS_ONCE 26

/* c->pipe: what the last instruction was (Beetle's "lastop"). A load behind a load is quicker, a store behind a store
 * slower; LONG (multiplication, division, the float group) hides a load's wait altogether. IN and OUT count apart. */
enum { V810_AFTER_OTHER, V810_AFTER_LONG, V810_AFTER_LOAD, V810_AFTER_STORE, V810_AFTER_IN, V810_AFTER_OUT };

static inline void v810_time(V810* c, uint32_t clocks)
{
    c->cycles += clocks;
    c->pipe = V810_AFTER_OTHER;
}
static inline void v810_time_long(V810* c, uint32_t clocks)
{
    c->cycles += clocks;
    c->pipe = V810_AFTER_LONG;
}
/* A taken jump; with the cache on, a target in the second half of a word costs one more. */
static inline void v810_time_jump(V810* c, uint32_t to)
{
    c->cycles += V810_T_JUMP + ((c->chcw & 2u) && (to & 2u));
    c->pipe = V810_AFTER_OTHER;
}
/* bytes: 1, 2 or 4. A word is two accesses on the 16-bit bus. */
static inline void v810_time_load(V810* c, uint32_t bytes)
{
    c->cycles += 1 + (c->pipe == V810_AFTER_LONG ? 0 : c->pipe == V810_AFTER_LOAD ? (bytes == 4 ? 3 : 1) : (bytes == 4 ? 4 : 2));
    c->pipe = V810_AFTER_LOAD;
}
static inline void v810_time_store(V810* c, uint32_t bytes)
{
    c->cycles += 1 + (c->pipe == V810_AFTER_STORE ? (bytes == 4 ? 3 : 1) : 0);
    c->pipe = V810_AFTER_STORE;
}
static inline void v810_time_in(V810* c, uint32_t bytes)
{
    c->cycles += bytes == 4 ? 5 : 3;
    c->pipe = V810_AFTER_IN;
}
static inline void v810_time_out(V810* c, uint32_t bytes)
{
    c->cycles += 1 + (c->pipe == V810_AFTER_OUT ? (bytes == 4 ? 3 : 1) : 0);
    c->pipe = V810_AFTER_OUT;
}

/* Only the cache's effect on time is modelled: which addresses it holds, not their bytes (the program is always read from
 * memory), and CHCW's dump and restore commands (Beetle: CacheDump/CacheRestore, writing the cache to memory and back) do
 * nothing here, neither their memory accesses nor their time. Only CHCW's clear command is followed.
 * Fetching a halfword of the program. With the cache off the first halfword of an instruction comes for free and
 * the second costs 2 (`off`); with it on, a halfword whose word is in the cache costs nothing, and a word that has to
 * come in costs 3 (Beetle's RDOP and RDCACHE: 2, and 1 more for the second access of the 16-bit bus). */
static inline void v810_fetch_time(V810* c, uint32_t addr, uint32_t off)
{
    if (c->chcw & 2u)
    {
        const uint32_t line = addr >> 3 & 127, half = 1u << (addr >> 2 & 1), tag = addr >> 10;
        if (c->cache_tag[line] != tag)
            c->cache_tag[line] = tag, c->cache_valid[line] = 0;
        if (!(c->cache_valid[line] & half))
            c->cycles += 3, c->cache_valid[line] |= (uint8_t)half;
    }
    else
        c->cycles += off;
}
/* Both halfwords of the instruction at addr (4 or 2 bytes). */
static inline void v810_fetch_insn(V810* c, uint32_t addr, uint32_t size)
{
    v810_fetch_time(c, addr, 0);
    if (size == 4)
        v810_fetch_time(c, addr + 2, 2);
}

/* ---- exceptions and interrupts ---- */
static inline uint32_t v810_irq_ready(const V810* c)
{
    return c->irq && !(c->psw & (V810_NP | V810_EP | V810_ID)) && c->irq > (c->psw >> 16);
}

/* `from`: where the program goes on afterwards. */
static inline void v810_raise(V810* c, uint32_t code, uint32_t handler, uint32_t from)
{
    if (c->psw & V810_NP) /* a third one: note it at address 0 and stop for good */
    {
        V810_WR32(c, 0u, 0xFFFF0000u | code);
        V810_WR32(c, 4u, v810_get_psw(c));
        V810_WR32(c, 8u, from);
        c->pc = from;
        c->fatal = 1;
        return;
    }
    if (c->psw & V810_EP)
    {
        c->ecr = (c->ecr & 0xFFFFu) | code << 16;
        c->fepsw = v810_get_psw(c);
        c->fepc = from;
        c->psw |= V810_NP;
        handler = 0xFFFFFFD0u;
    }
    else
    {
        c->ecr = (c->ecr & 0xFFFF0000u) | code;
        c->eipsw = v810_get_psw(c);
        c->eipc = from;
        c->psw |= V810_EP;
    }
    c->psw = (c->psw | V810_ID) & ~V810_AE;
    c->pc = handler;
}

/* Takes the interrupt the console asks for, if the program lets it in. */
static inline int v810_interrupt(V810* c)
{
    uint32_t level = c->irq - 1u;
    if (!v810_irq_ready(c))
        return 0;
    c->halted = 0;
    v810_raise(c, 0xFE00u | level << 4, 0xFFFFFE00u | level << 4, c->pc);
    c->psw = (c->psw & 0xFFFFu) | (level < 15 ? level + 1 : 15) << 16;
    return 1;
}

static inline void v810_reti(V810* c)
{
    if (c->psw & V810_NP)
    {
        c->pc = c->fepc & ~1u;
        v810_set_psw(c, c->fepsw);
    }
    else
    {
        c->pc = c->eipc & ~1u;
        v810_set_psw(c, c->eipsw);
    }
}

static inline void v810_ldsr(V810* c, uint32_t n, uint32_t v)
{
    switch (n)
    {
    case 0: c->eipc = v & ~1u; break;
    case 1: c->eipsw = v & (V810_PSW_KEPT | 15u); break;
    case 2: c->fepc = v & ~1u; break;
    case 3: c->fepsw = v & (V810_PSW_KEPT | 15u); break;
    case 5: v810_set_psw(c, v); break;
    case 24:
        c->chcw = v & 2u;
        if ((v & 0x31u) == 1u) /* clear lines (v >> 20) on, (v >> 8) of them (Beetle: CacheClear) */
        {
            uint32_t i, start = v >> 20 & 0xFFFu, count = v >> 8 & 0xFFFu;
            for (i = 0; i < count && i + start < 128u; i++)
                c->cache_tag[i + start] = 0, c->cache_valid[i + start] = 0;
        }
        V810_CACHE(c, v);
        break;
    case 25: c->adtre = v & ~1u; break;
    default: break; /* ECR, PIR and TKCW can only be read */
    }
}

static inline uint32_t v810_stsr(const V810* c, uint32_t n)
{
    switch (n)
    {
    case 0: return c->eipc;
    case 1: return c->eipsw;
    case 2: return c->fepc;
    case 3: return c->fepsw;
    case 4: return c->ecr;
    case 5: return v810_get_psw(c);
    case 6: return 0x5346u; /* which processor: a V810 */
    case 7: return 0xE0u;   /* how floats are rounded: to the nearest, fixed */
    case 24: return c->chcw;
    case 25: return c->adtre;
    case 30: return 4u;
    default: return 0;
    }
}

/* ---- whole numbers ---- */
static inline uint32_t v810_zs(V810* c, uint32_t v)
{
    c->z = v == 0;
    c->s = (uint8_t)(v >> 31);
    return v;
}
static inline uint32_t v810_logic(V810* c, uint32_t v)
{
    c->ov = 0;
    return v810_zs(c, v);
}
static inline uint32_t v810_add(V810* c, uint32_t a, uint32_t b)
{
    uint32_t v = a + b;
    c->cy = v < a;
    c->ov = (uint8_t)((~(a ^ b) & (a ^ v)) >> 31);
    return v810_zs(c, v);
}
static inline uint32_t v810_sub(V810* c, uint32_t a, uint32_t b)
{
    uint32_t v = a - b;
    c->cy = a < b;
    c->ov = (uint8_t)(((a ^ b) & (a ^ v)) >> 31);
    return v810_zs(c, v);
}
/* Shifts: only the lowest five bits of the distance count; the carry is the last bit pushed out. */
static inline uint32_t v810_shl(V810* c, uint32_t a, uint32_t n)
{
    n &= 31;
    c->cy = n ? a >> (32 - n) & 1 : 0;
    return v810_logic(c, a << n);
}
static inline uint32_t v810_shr(V810* c, uint32_t a, uint32_t n)
{
    n &= 31;
    c->cy = n ? a >> (n - 1) & 1 : 0;
    return v810_logic(c, a >> n);
}
static inline uint32_t v810_sar(V810* c, uint32_t a, uint32_t n)
{
    n &= 31;
    c->cy = n ? a >> (n - 1) & 1 : 0;
    return v810_logic(c, (uint32_t)((int32_t)a >> n));
}
/* 64 bits: the upper half to r30; the lower is returned, and the only one zero and sign look at. */
static inline uint32_t v810_mul(V810* c, uint32_t a, uint32_t b)
{
    int64_t v = (int64_t)(int32_t)a * (int32_t)b;
    c->r[30] = (uint32_t)((uint64_t)v >> 32);
    c->ov = v != (int32_t)v;
    return v810_zs(c, (uint32_t)v);
}
static inline uint32_t v810_mulu(V810* c, uint32_t a, uint32_t b)
{
    uint64_t v = (uint64_t)a * b;
    c->r[30] = (uint32_t)(v >> 32);
    c->ov = v >> 32 != 0;
    return v810_zs(c, (uint32_t)v);
}
/* The remainder goes to r30, the quotient is returned. The divisor isn't 0 (semantics.py). */
static inline uint32_t v810_div(V810* c, uint32_t a, uint32_t b)
{
    c->ov = a == 0x80000000u && b == 0xFFFFFFFFu;
    if (c->ov) /* the one quotient that doesn't fit */
    {
        c->r[30] = 0;
        return v810_zs(c, a);
    }
    c->r[30] = (uint32_t)((int32_t)a % (int32_t)b);
    return v810_zs(c, (uint32_t)((int32_t)a / (int32_t)b));
}
static inline uint32_t v810_divu(V810* c, uint32_t a, uint32_t b)
{
    c->ov = 0;
    c->r[30] = a % b;
    return v810_zs(c, a / b);
}
static inline uint32_t v810_condition(const V810* c, uint32_t n)
{
    uint32_t v;
    switch (n & 7)
    {
    case 0: v = c->ov; break;
    case 1: v = c->cy; break;
    case 2: v = c->z; break;
    case 3: v = c->cy | c->z; break;
    case 4: v = c->s; break;
    case 5: v = 1; break;
    case 6: v = c->s ^ c->ov; break;
    default: v = (c->s ^ c->ov) | c->z; break;
    }
    return v ^ (n >> 3 & 1);
}
static inline uint32_t v810_reverse(uint32_t v)
{
    v = (v >> 1 & 0x55555555u) | (v & 0x55555555u) << 1;
    v = (v >> 2 & 0x33333333u) | (v & 0x33333333u) << 2;
    v = (v >> 4 & 0x0F0F0F0Fu) | (v & 0x0F0F0F0Fu) << 4;
    v = (v >> 8 & 0x00FF00FFu) | (v & 0x00FF00FFu) << 8;
    return v >> 16 | v << 16;
}

/* ---- bit strings ----
 * r30:r27 where the source starts (word address : bit), r29:r26 the destination, r28 how many bits.
 * Each call does the part that lies in one word, moves the registers on and says whether the string
 * is done, so that interrupts get in between. */

/* n: 8 OR, 9 AND, 10 XOR, 11 MOV, 12-15 the same with the source turned over. Upwards only. */
static inline int v810_bits(V810* c, uint32_t n)
{
    uint32_t from = c->r[27] & 31, to = c->r[26] & 31, left = c->r[28];
    uint32_t src, dst, v, mask, count = 32 - to;
    c->r[30] &= ~3u, c->r[29] &= ~3u, c->r[27] = from, c->r[26] = to;
    if (left == 0)
    {
        v810_time(c, V810_T_BITS_ONCE);
        return 1;
    }
    if (count > left)
        count = left;
    mask = (count == 32 ? 0xFFFFFFFFu : (1u << count) - 1) << to;

    src = V810_RD32(c, c->r[30]) >> from;
    if (from + count > 32)
        src |= V810_RD32(c, c->r[30] + 4) << (32 - from);
    src <<= to;
    if (n & 4)
        src = ~src;
    dst = V810_RD32(c, c->r[29]);
    switch (n & 3)
    {
    case 0: v = dst | src; break;
    case 1: v = dst & src; break;
    case 2: v = dst ^ src; break;
    default: v = src; break;
    }
    V810_WR32(c, c->r[29], (dst & ~mask) | (v & mask));

    c->r[30] += (from + count) >> 5 << 2;
    c->r[27] = (from + count) & 31;
    c->r[29] += (to + count) >> 5 << 2;
    c->r[26] = (to + count) & 31;
    c->r[28] = left - count;
    v810_time(c, count == left ? V810_T_BITS_WORD + V810_T_BITS_ONCE : V810_T_BITS_WORD);
    return count == left;
}

/* n: bit 0 downwards, bit 1 look for a 1 (else a 0). r29 counts the bits passed over. When one is
 * found, r30:r27 name the bit BEFORE it and r28 still counts it: so Beetle VB (v810_cpu.cpp,
 * Do_BSTR_Search) and MAME (opBSU_search) have it. The Sacred Tech Scroll can be read as the bit after. */
static inline int v810_search(V810* c, uint32_t n)
{
    uint32_t bit = c->r[27] & 31, word, last = n & 1 ? 0u : 31u;
    uint32_t step = n & 1 ? 31u : 1u, next = n & 1 ? 0u - 4u : 4u; /* one bit on; one word on */
    c->r[30] &= ~3u, c->r[27] = bit;
    c->z = 1;
    if (c->r[28] == 0)
    {
        v810_time(c, V810_T_BITS_ONCE);
        return 1;
    }
    word = V810_RD32(c, c->r[30]);
    if (!(n & 2))
        word = ~word;
    v810_time(c, V810_T_SEARCH_WORD);
    for (;;)
    {
        if (word >> bit & 1)
        {
            c->z = 0;
            if (bit == 31u - last) /* back over the edge of the word */
                c->r[30] -= next;
            c->r[27] = (bit - step) & 31;
            break;
        }
        if (bit == last)
            c->r[30] += next;
        c->r[27] = bit = (bit + step) & 31;
        c->r[29]++;
        if (--c->r[28] == 0)
            break;
        if (bit == 31u - last)
            return 0; /* the next word is another round's */
    }
    c->cycles += V810_T_BITS_ONCE;
    return 1;
}

/* ---- floats ----
 * Worked out with whole numbers, so that every build gives the same bits whatever the PC's own float
 * unit is set to. The V810 knows ordinary numbers and zero; everything else is refused. Results are
 * rounded to the nearest, ties to the even one; what is too small becomes zero. */

static inline int v810_f_odd(uint32_t v) /* not a number the V810 calculates with */
{
    uint32_t e = v >> 23 & 0xFF;
    return e == 255 || (e == 0 && (v & 0x7FFFFFu));
}

/* Zero is never "negative", even as -0 (Beetle VB, SetFPUOPNonFPUFlags: seen on the console). */
static inline uint32_t v810_f_flags(V810* c, uint32_t v)
{
    c->z = (v & 0x7FFFFFFFu) == 0;
    c->s = c->cy = !c->z && v >> 31;
    c->ov = 0;
    return v;
}

/* m * 2^(e - 157), 1.0 being m = 2^30, e = 127; the lowest bit of m also stands for anything
 * below it. Returns 0 or the exception. */
static inline uint32_t v810_f_round(V810* c, uint32_t sign, int e, uint32_t m, uint32_t* out)
{
    uint32_t low;
    if (m == 0)
    {
        *out = v810_f_flags(c, sign);
        return 0;
    }
    while (!(m >> 30))
        m <<= 1, e--;
    low = m & 0x7F;
    m = (m + 0x40) >> 7;
    if (low == 0x40)
        m &= ~1u;
    if (m >> 24)
        m >>= 1, e++;
    if (low)
        c->psw |= V810_FPR;
    if (e <= 0)
    {
        c->psw |= V810_FUD | V810_FPR;
        *out = v810_f_flags(c, sign);
        return 0;
    }
    if (e >= 255) /* the exponent wraps by 192 (Mednafen's V810), so a handler can still tell what it was */
    {
        c->psw |= V810_FOV;
        *out = v810_f_flags(c, sign | (uint32_t)(e - 192) << 23 | (m & 0x7FFFFFu));
        return 0xFF64;
    }
    *out = v810_f_flags(c, sign | (uint32_t)e << 23 | (m & 0x7FFFFFu));
    return 0;
}

static inline uint32_t v810_addf(V810* c, uint32_t a, uint32_t b, uint32_t* out)
{
    uint32_t ma, mb, gap;
    int e;
    if (v810_f_odd(a) || v810_f_odd(b))
    {
        c->psw |= V810_FRO;
        return 0xFF60;
    }
    if ((a & 0x7FFFFFFFu) < (b & 0x7FFFFFFFu))
    {
        uint32_t t = a;
        a = b, b = t;
    }
    e = (int)(a >> 23 & 0xFF);
    if (!(b & 0x7FFFFFFFu)) /* + 0 */
    {
        *out = v810_f_flags(c, (a & 0x7FFFFFFFu) ? a : a & b);
        return 0;
    }
    ma = ((a & 0x7FFFFFu) | 0x800000u) << 6;
    mb = ((b & 0x7FFFFFu) | 0x800000u) << 6;
    gap = (uint32_t)e - (b >> 23 & 0xFF);
    mb = gap >= 31 ? 1 : (mb >> gap) | ((mb & ((1u << gap) - 1)) != 0);
    if ((a ^ b) >> 31)
    {
        ma -= mb;
        if (ma == 0)
            a = 0; /* equal numbers cancel to +0 */
    }
    else
        ma += mb;
    return v810_f_round(c, a & 0x80000000u, e + 1, ma, out);
}

static inline uint32_t v810_subf(V810* c, uint32_t a, uint32_t b, uint32_t* out)
{
    return v810_addf(c, a, b ^ 0x80000000u, out);
}

static inline uint32_t v810_mulf(V810* c, uint32_t a, uint32_t b, uint32_t* out)
{
    uint32_t sign = (a ^ b) & 0x80000000u;
    uint64_t m;
    if (v810_f_odd(a) || v810_f_odd(b))
    {
        c->psw |= V810_FRO;
        return 0xFF60;
    }
    if (!(a & 0x7FFFFFFFu) || !(b & 0x7FFFFFFFu))
    {
        *out = v810_f_flags(c, sign);
        return 0;
    }
    m = (uint64_t)((a & 0x7FFFFFu) | 0x800000u) * ((b & 0x7FFFFFu) | 0x800000u); /* 2^46 .. 2^48 */
    return v810_f_round(c, sign, (int)(a >> 23 & 0xFF) + (int)(b >> 23 & 0xFF) - 126,
                        (uint32_t)(m >> 17) | ((m & 0x1FFFF) != 0), out);
}

static inline uint32_t v810_divf(V810* c, uint32_t a, uint32_t b, uint32_t* out)
{
    uint32_t sign = (a ^ b) & 0x80000000u, ma, mb, q;
    if (v810_f_odd(a) || v810_f_odd(b))
    {
        c->psw |= V810_FRO;
        return 0xFF60;
    }
    if (!(b & 0x7FFFFFFFu))
    {
        if (!(a & 0x7FFFFFFFu))
        {
            c->psw |= V810_FIV;
            return 0xFF70;
        }
        c->psw |= V810_FZD;
        return 0xFF68;
    }
    if (!(a & 0x7FFFFFFFu))
    {
        *out = v810_f_flags(c, sign);
        return 0;
    }
    ma = (a & 0x7FFFFFu) | 0x800000u;
    mb = (b & 0x7FFFFFu) | 0x800000u;
    q = (uint32_t)(((uint64_t)ma << 30) / mb); /* above 2^29, below 2^31 */
    q |= ((uint64_t)q * mb != (uint64_t)ma << 30);
    return v810_f_round(c, sign, (int)(a >> 23 & 0xFF) - (int)(b >> 23 & 0xFF) + 127, q, out);
}

/* a - b, only its flags; the exact difference decides, however small */
static inline uint32_t v810_cmpf(V810* c, uint32_t a, uint32_t b)
{
    int32_t x, y;
    if (v810_f_odd(a) || v810_f_odd(b))
    {
        c->psw |= V810_FRO;
        return 0xFF60;
    }
    x = a >> 31 ? -(int32_t)(a & 0x7FFFFFFFu) : (int32_t)a;
    y = b >> 31 ? -(int32_t)(b & 0x7FFFFFFFu) : (int32_t)b;
    c->z = x == y;
    c->s = c->cy = x < y;
    c->ov = 0;
    return 0;
}

static inline uint32_t v810_cvt_ws(V810* c, uint32_t v, uint32_t* out)
{
    uint32_t sign = v & 0x80000000u, m = sign ? 0u - v : v;
    if (m >> 31)
        return v810_f_round(c, sign, 158, 0x40000000u, out); /* only -2^31 */
    return v810_f_round(c, sign, 157, m, out);
}

static inline uint32_t v810_f_to_word(V810* c, uint32_t v, uint32_t* out, int nearest)
{
    int e = (int)(v >> 23 & 0xFF) - 127;
    uint32_t m = (v & 0x7FFFFFu) | 0x800000u, rest = 0, n;
    if (v810_f_odd(v))
    {
        c->psw |= V810_FRO;
        return 0xFF60;
    }
    if (e >= 31 && v != 0xCF000000u) /* -2^31 still fits */
    {
        c->psw |= V810_FIV;
        return 0xFF70;
    }
    if (!(v & 0x7FFFFFFFu))
        n = 0;
    else if (e >= 23)
        n = m << (e - 23);
    else
    {
        uint32_t down = e < -1 ? 25 : (uint32_t)(23 - e); /* 1..25; below a half all is the same */
        uint32_t half = 1u << (down - 1);
        n = m >> down;
        rest = m & ((1u << down) - 1);
        if (nearest && (rest > half || (rest == half && (n & 1))))
            n++;
    }
    if (rest)
        c->psw |= V810_FPR;
    n = v >> 31 ? 0u - n : n;
    c->ov = 0;
    *out = v810_zs(c, n);
    return 0;
}
static inline uint32_t v810_cvt_sw(V810* c, uint32_t v, uint32_t* out)
{
    return v810_f_to_word(c, v, out, 1);
}
static inline uint32_t v810_trnc_sw(V810* c, uint32_t v, uint32_t* out)
{
    return v810_f_to_word(c, v, out, 0);
}

#endif
