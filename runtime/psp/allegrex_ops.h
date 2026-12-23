// SPDX-License-Identifier: GPL-3.0-or-later
// The few integer instructions of the PSP's processor (Allegrex) that need more than one C operator.
// Plain functions on numbers: tools/mips/allegrex.py writes code that calls them.
#pragma once
#include <stdint.h>

// How many zero bits a number starts with; 32 for zero
static inline uint32_t al_clz(uint32_t v)
{
    uint32_t n = 32;
    for (uint32_t step = 16; step; step >>= 1)
        if (v >> step) { n -= step; v >>= step; }
    return n - v;
}
// The bits in the opposite order
static inline uint32_t al_bitrev(uint32_t v)
{
    v = ((v >> 1) & 0x55555555u) | ((v & 0x55555555u) << 1);
    v = ((v >> 2) & 0x33333333u) | ((v & 0x33333333u) << 2);
    v = ((v >> 4) & 0x0F0F0F0Fu) | ((v & 0x0F0F0F0Fu) << 4);
    v = ((v >> 8) & 0x00FF00FFu) | ((v & 0x00FF00FFu) << 8);
    return (v >> 16) | (v << 16);
}
// The two bytes of each half swapped / all four bytes reversed
static inline uint32_t al_wsbh(uint32_t v) { return ((v & 0xFF00FF00u) >> 8) | ((v & 0x00FF00FFu) << 8); }
static inline uint32_t al_wsbw(uint32_t v) { v = al_wsbh(v); return (v >> 16) | (v << 16); }
static inline uint32_t al_rotr(uint32_t v, uint32_t n) { n &= 31; return n ? (v >> n) | (v << (32 - n)) : v; }
// HI:LO plus or minus a 64-bit product (signed or not only differs in how the product is made)
static inline uint64_t al_mul(uint32_t a, uint32_t b, int is_signed)
{
    return is_signed ? (uint64_t)((int64_t)(int32_t)a * (int64_t)(int32_t)b) : (uint64_t)a * b;
}
// Dividing by zero raises nothing; a PSP leaves these values (PPSSPP, Core/MIPS/Interpreter.cpp)
static inline void al_divu(uint32_t a, uint32_t b, uint32_t* hi, uint32_t* lo)
{
    if (b == 0) { *hi = a; *lo = a <= 0xFFFFu ? 0xFFFFu : 0xFFFFFFFFu; }
    else { *hi = a % b; *lo = a / b; }
}
