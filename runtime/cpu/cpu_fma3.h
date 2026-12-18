// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Whether this x86-64 processor can run a game library of the "fma3" variant (tools/
// build_game_dll.py builds one on a PC whose processor has FMA3: -mfma, which lets the compiler
// use AVX and FMA instructions anywhere in it). One rule for both sides: the program asks it
// before loading a library (game_dll.cpp), and the build asks it through a small probe library
// that build_game_dll.py compiles from this same header with the build's own clang. So it needs
// no header of its own (the probe is built freestanding) and no compiler option (the program is
// built without -mxsave): the two instructions are written out.
//
// The rule: CPUID leaf 1 reports FMA (ECX bit 12), OSXSAVE (bit 27) and AVX (bit 28), and the
// system saves the SSE and AVX registers on a thread switch (XGETBV of register 0: bits 1 and
// 2). Without OSXSAVE, XGETBV itself is not allowed, so it is asked last.
//
// Other processors (ARM64) never get the question: their libraries have no such variant.
#if defined(__x86_64__) || defined(_M_X64)
inline bool GameDll_CpuHasFma3()
{
    unsigned a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0u), "c"(0u));
    if (a < 1) return false;   // (no leaf 1)
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1u), "c"(0u));
    const unsigned need = (1u << 12) | (1u << 27) | (1u << 28);   // FMA, OSXSAVE, AVX
    if ((c & need) != need) return false;
    unsigned lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0u));
    (void)b, (void)d, (void)hi;
    return (lo & 6u) == 6u;   // SSE and AVX register state
}
#endif
