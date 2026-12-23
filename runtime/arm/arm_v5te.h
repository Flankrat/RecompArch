/* SPDX-License-Identifier: GPL-3.0-or-later */
/* arm_v5te.h: what the instructions that ARMv5TE added to ARMv4T compute.
 *
 * The Nintendo DS's main processor (ARM946E-S) is an ARMv5TE; its second one and the Game Boy
 * Advance's (ARM7TDMI) are ARMv4T. The code tools/arm/v5te.py writes for the new instructions
 * calls these functions. They work on plain numbers: no processor state, no memory, no globals,
 * so any console's generated code and any test can use them. C and C++.
 *
 * "Sticky overflow": ARMv5TE has a fifth flag, Q (bit 27 of CPSR). The saturating instructions
 * and the 16-bit multiply-adds set it when a result didn't fit and never clear it; the game
 * clears it itself. A function that can overflow gets `int* q` and writes 1 there when it did.
 *
 * Written from the ARM Architecture Reference Manual's definitions and checked against
 * qemu-arm (tools/tests/test_arm_v5te.py). No emulator code in here.
 */
#ifndef RECOMP_ARM_V5TE_H
#define RECOMP_ARM_V5TE_H

#include <stdint.h>

/* The low (0) or high (1) half of a register as a signed number */
static inline int32_t arm_half(uint32_t v, int high)
{
    const uint32_t h = high ? v >> 16 : v & 0xFFFFu;
    return (int32_t)(h ^ 0x8000u) - 0x8000;
}

/* CLZ: how many zero bits stand before the first one (32 for zero) */
static inline uint32_t arm_clz(uint32_t v)
{
    return v ? (uint32_t)__builtin_clz(v) : 32u;
}

/* A 64-bit sum brought back into 32 signed bits: the nearest value that fits (saturated) */
static inline uint32_t arm_saturate(int64_t v, int* q)
{
    if (v > INT32_MAX) { *q = 1; return 0x7FFFFFFFu; }
    if (v < INT32_MIN) { *q = 1; return 0x80000000u; }
    return (uint32_t)(int32_t)v;
}

/* QADD, QSUB: a + b, a - b, saturated */
static inline uint32_t arm_qadd(uint32_t a, uint32_t b, int* q)
{
    return arm_saturate((int64_t)(int32_t)a + (int32_t)b, q);
}
static inline uint32_t arm_qsub(uint32_t a, uint32_t b, int* q)
{
    return arm_saturate((int64_t)(int32_t)a - (int32_t)b, q);
}

/* QDADD, QDSUB: a + 2b, a - 2b. The doubling saturates by itself first, and that alone sets Q */
static inline uint32_t arm_qdadd(uint32_t a, uint32_t b, int* q)
{
    return arm_qadd(a, arm_qadd(b, b, q), q);
}
static inline uint32_t arm_qdsub(uint32_t a, uint32_t b, int* q)
{
    return arm_qsub(a, arm_qadd(b, b, q), q);
}

/* An addition that wraps as usual but notes a signed overflow in Q (SMLAxy, SMLAWy) */
static inline uint32_t arm_add_note(uint32_t a, uint32_t b, int* q)
{
    const uint32_t r = a + b;
    if ((~(a ^ b) & (a ^ r)) >> 31) *q = 1;
    return r;
}

/* SMULxy: 16 x 16 bits, x and y choose the halves. Always fits: -32768 * -32768 is 2^30 */
static inline uint32_t arm_smulxy(uint32_t m, uint32_t s, int x, int y)
{
    return (uint32_t)(arm_half(m, x) * arm_half(s, y));
}

/* SMULWy: 32 x 16 bits, the upper 32 of the 48-bit product. The shift is done on the unsigned
 * pattern so it doesn't depend on how a compiler shifts negative numbers. */
static inline uint32_t arm_smulwy(uint32_t m, uint32_t s, int y)
{
    return (uint32_t)((uint64_t)((int64_t)(int32_t)m * arm_half(s, y)) >> 16);
}

/* SMLALxy: a 16 x 16 product added to a 64-bit number held in two registers (wraps, no Q) */
static inline uint64_t arm_smlalxy(uint32_t lo, uint32_t hi, uint32_t m, uint32_t s, int x, int y)
{
    return (((uint64_t)hi << 32) | lo) + (uint64_t)((int64_t)arm_half(m, x) * arm_half(s, y));
}

#endif /* RECOMP_ARM_V5TE_H */
