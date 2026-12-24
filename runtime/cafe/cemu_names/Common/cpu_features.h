// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What this PC's processor can do, asked once.
struct CpuFeatures
{
    struct
    {
        bool ssse3 = false, sse4_1 = false, avx2 = false;
    } x86;
    CpuFeatures()
    {
#if defined(__x86_64__)
        // (not __builtin_cpu_supports: it needs a library of the compiler's that isn't linked on Windows)
        unsigned most, a, b, c, d, low, high;
        const auto ask = [&](unsigned leaf) { __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(leaf), "c"(0u)); };
        ask(0);
        most = a;
        if (most < 1) return;
        ask(1);
        x86.ssse3 = c >> 9 & 1;
        x86.sse4_1 = c >> 19 & 1;
        if (most < 7 || !(c >> 27 & 1) || !(c >> 28 & 1)) return;     // (OSXSAVE, AVX)
        __asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0u));
        if ((low & 6) != 6) return;                                  // (the PC's system keeps the wide registers)
        ask(7);
        x86.avx2 = b >> 5 & 1;
#endif
    }
};
inline const CpuFeatures g_CPUFeatures;
