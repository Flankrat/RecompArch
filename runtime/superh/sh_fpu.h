// SPDX-License-Identifier: GPL-3.0-or-later
// sh_fpu.h: the SH-4's floating point, on raw register bits. Include after the console's bus header
// (which includes sh_state.h).
//
// How it stays exact and fast: a single or double operation of the SH-4 is an IEEE operation, so
// the host's own instruction gives the same bits, as long as the host rounds the same way and treats
// denormals the same way. sh4_host_fpu_enter sets that from FPSCR; the console calls it when it
// starts running guest code and sh4_host_fpu_set in SH_FPSCR_WRITTEN, and sh4_host_fpu_leave before
// host code runs. Compile what includes this with -ffp-contract=off (a product and a sum must not
// be merged). With clang the pragma below does the rest, for everything that follows in the file that
// includes this: nothing is worked out ahead with another rounding, and no operation is left out
// because its result isn't used (it may have set a flag). Other compilers: -frounding-math.
//
// FPSCR's flags (inexact, underflow, overflow, division by zero, invalid; they stay until the program
// clears them) are the host's own: it collects the same five, at no cost. While guest code runs, the
// true value is cpu->fpscr with sh4_host_fpu_flags() added. sh4_host_fpu_keep adds them; SH_FPSCR_READ
// has to be that, and whoever ends or interrupts guest code calls it before the host's setting changes.
//
// What differs from the host is handled here: which NaN comes out (always the same one), conversion
// to integers (held at the limits), and the instructions the SH-4 only approximates (FIPR, FTRV,
// FSRRA, FSCA).
#pragma once
#ifdef __clang__
#pragma STDC FENV_ACCESS ON
#endif
#include <math.h>
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
#define SH_HOST_X86 1
#include <xmmintrin.h>
#elif defined(__aarch64__)
#define SH_HOST_X86 0
#else
#error "sh_fpu.h: add this host's rounding and denormal modes"
#endif

// Not like the console: FPSCR's cause bits (the last operation's own exceptions) are what the program wrote,
// and an exception the program has enabled isn't raised. A NaN that goes into an operation sets the invalid
// flag, also the quiet one that makes no exception on the SH-4 (a PC takes that one for signalling).
// With DN set, a result that rounding lifts to the smallest normal number is kept on a PC and
// becomes 0 on ARM, which decides before it rounds.
// FPSCR.RM 0 = to nearest, 1 = towards zero (2, 3 are reserved); DN = denormals count as zero.
static inline void sh4_host_fpu_set(uint32_t fpscr)
{
#if SH_HOST_X86
    // all exceptions masked; rounding in bits 13-14; flush results (15) and operands (6) to zero
    _mm_setcsr(0x1F80u | ((fpscr & 3) == 1 ? 0x6000u : 0u) | ((fpscr & SH_FPSCR_DN) ? 0x8040u : 0u));
#else
    uint64_t v = ((fpscr & 3) == 1 ? 3ull << 22 : 0) | ((fpscr & SH_FPSCR_DN) ? 1ull << 24 : 0);
    __asm__ volatile("msr fpcr, %0\n\tmsr fpsr, xzr" : : "r"(v));
#endif
}
// The flags the host has collected since sh4_host_fpu_set, as FPSCR's bits 2 to 6
static inline uint32_t sh4_host_fpu_flags(void)
{
    __asm__ volatile("" : : : "memory");         // (what was computed before this has been stored, so it is done)
#if SH_HOST_X86
    const unsigned s = _mm_getcsr();
    return (s & 0x01) << 6 | (s & 0x04) << 3 | (s & 0x08) << 1 | (s & 0x10) >> 1 | (s & 0x20) >> 3;
#else
    uint64_t s;
    __asm__ volatile("mrs %0, fpsr" : "=r"(s));
    return (uint32_t)((s & 1) << 6 | (s & 2) << 4 | (s & 4) << 2 | (s & 8) | (s & 16) >> 2);
#endif
}
static inline void sh4_host_fpu_keep(ShCpu* cpu) { SH_FPSCR |= sh4_host_fpu_flags(); }
// Host code in the middle of guest code (a device's register, a system call, an event) computes too, and
// that sets the same flags: sh4_host_fpu_mark before it and sh4_host_fpu_back after it leave the program's
// flags as they were. The rounding isn't touched.
static inline uint32_t sh4_host_fpu_mark(void)
{
    __asm__ volatile("" : : : "memory");
#if SH_HOST_X86
    return _mm_getcsr() & 0x3Fu;
#else
    uint64_t s;
    __asm__ volatile("mrs %0, fpsr" : "=r"(s));
    return (uint32_t)s;
#endif
}
static inline void sh4_host_fpu_back(uint32_t mark)
{
    __asm__ volatile("" : : : "memory");
#if SH_HOST_X86
    const unsigned s = _mm_getcsr();             // (reading costs less than writing, and mostly nothing has changed)
    if (SH_UNLIKELY((s & 0x3Fu) != mark)) _mm_setcsr((s & ~0x3Fu) | mark);
#else
    uint64_t s;
    __asm__ volatile("mrs %0, fpsr" : "=r"(s));
    if (SH_UNLIKELY((uint32_t)s != mark)) __asm__ volatile("msr fpsr, %0" : : "r"((uint64_t)mark));
#endif
}
static inline void sh4_host_fpu_invalid(void)    // sets the invalid flag
{
#if SH_HOST_X86
    _mm_setcsr(_mm_getcsr() | 1);
#else
    uint64_t s;
    __asm__ volatile("mrs %0, fpsr\n\torr %0, %0, #1\n\tmsr fpsr, %0" : "=&r"(s));
#endif
}
// Before guest code: returns the host's own setting, to be given back to sh4_host_fpu_leave.
static inline uint64_t sh4_host_fpu_enter(uint32_t fpscr)
{
    uint64_t old;
#if SH_HOST_X86
    old = _mm_getcsr();
#else
    uint64_t flags;
    __asm__ volatile("mrs %0, fpcr\n\tmrs %1, fpsr" : "=r"(old), "=r"(flags));
    old = (old & 0xFFFFFFFFu) | flags << 32;
#endif
    sh4_host_fpu_set(fpscr);
    return old;
}
static inline void sh4_host_fpu_leave(uint64_t old)
{
#if SH_HOST_X86
    _mm_setcsr((unsigned)old);
#else
    __asm__ volatile("msr fpcr, %0\n\tmsr fpsr, %1" : : "r"(old & 0xFFFFFFFFu), "r"(old >> 32));
#endif
}

#define SH_NAN32 0x7FBFFFFFu               // the one NaN the SH-4 makes (its quiet NaNs have the top
#define SH_NAN64 0x7FF7FFFFFFFFFFFFull     // mantissa bit clear, the other way round from a PC's)

static inline float sh_f32(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static inline double sh_f64(uint64_t b) { double f; memcpy(&f, &b, 8); return f; }
static inline uint32_t sh_b32(float f)
{
    uint32_t b;
    memcpy(&b, &f, 4);
    return SH_UNLIKELY((b & 0x7FFFFFFFu) > 0x7F800000u) ? SH_NAN32 : b;
}
static inline uint64_t sh_b64(double f)
{
    uint64_t b;
    memcpy(&b, &f, 8);
    return SH_UNLIKELY((b & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull) ? SH_NAN64 : b;
}

#define SH_FP2(name, sign) \
    static inline uint32_t name##32(uint32_t a, uint32_t b) { return sh_b32(sh_f32(a) sign sh_f32(b)); } \
    static inline uint64_t name##64(uint64_t a, uint64_t b) { return sh_b64(sh_f64(a) sign sh_f64(b)); }
SH_FP2(sh_fadd, +)
SH_FP2(sh_fsub, -)
SH_FP2(sh_fmul, *)
SH_FP2(sh_fdiv, /)
#undef SH_FP2
static inline uint32_t sh_feq32(uint32_t a, uint32_t b) { return sh_f32(a) == sh_f32(b); }
static inline uint32_t sh_feq64(uint64_t a, uint64_t b) { return sh_f64(a) == sh_f64(b); }
static inline uint32_t sh_fgt32(uint32_t a, uint32_t b) { return sh_f32(a) > sh_f32(b); }
static inline uint32_t sh_fgt64(uint64_t a, uint64_t b) { return sh_f64(a) > sh_f64(b); }
static inline uint32_t sh_fsqrt32(uint32_t a) { return sh_b32(__builtin_sqrtf(sh_f32(a))); }
static inline uint64_t sh_fsqrt64(uint64_t a) { return sh_b64(__builtin_sqrt(sh_f64(a))); }
static inline uint32_t sh_fmac32(uint32_t x, uint32_t y, uint32_t add) { return sh_b32(fmaf(sh_f32(x), sh_f32(y), sh_f32(add))); }
static inline uint32_t sh_float32(uint32_t v) { return sh_b32((float)(int32_t)v); }
static inline uint64_t sh_float64(uint32_t v) { return sh_b64((double)(int32_t)v); }
static inline uint64_t sh_fcnvsd(uint32_t v) { return sh_b64((double)sh_f32(v)); }
static inline uint32_t sh_fcnvds(uint64_t v) { return sh_b32((float)sh_f64(v)); }
// Conversion to an integer drops the fraction whatever RM says; too large values stop at the limits.
// A NaN gives 80000000. Both of these are invalid; a dropped fraction is not inexact, as it is on a PC,
// so this is done with whole numbers.
static inline uint32_t sh_ftrc64(uint64_t v)
{
    const uint32_t e = (uint32_t)(v >> 52) & 0x7FF, negative = (uint32_t)(v >> 63);
    const uint64_t m = (v & 0xFFFFFFFFFFFFFull) | 0x10000000000000ull;
    if (e < 1023) return 0;                      // less than 1
    if (SH_UNLIKELY(e > 1054 || (e == 1054 && !(negative && (uint32_t)(m >> 21) == 0x80000000u))))
    {
        sh4_host_fpu_invalid();
        return negative || (v << 1) > 0xFFE0000000000000ull ? 0x80000000u : 0x7FFFFFFFu;
    }
    const uint32_t whole = (uint32_t)(m >> (1075 - e));
    return negative ? 0u - whole : whole;
}
static inline uint32_t sh_ftrc32(uint32_t v)
{
    const uint32_t e = (v >> 23) & 0xFF, negative = v >> 31, m = (v & 0x7FFFFFu) | 0x800000u;
    if (e < 127) return 0;
    if (SH_UNLIKELY(e >= 158 && v != 0xCF000000u))
    {
        sh4_host_fpu_invalid();
        return negative || (v << 1) > 0xFF000000u ? 0x80000000u : 0x7FFFFFFFu;
    }
    const uint32_t whole = e >= 150 ? m << (e - 150) : m >> (150 - e);
    return negative ? 0u - whole : whole;
}

// The approximations. The SH-4's exact bits aren't documented (the manual gives error limits); these
// work in double precision and round once at the end. Nothing here is copied from a console: FSCA's
// table inside the chip is replaced by one we work out. A console may override SH_FSRRA / SH_FSCA.
#ifndef SH_FSRRA
#define SH_FSRRA(v) sh_b32((float)(1.0 / __builtin_sqrt((double)sh_f32(v))))
#endif
static inline uint32_t sh_fsrra(uint32_t v) { return SH_FSRRA(v); }

// FSCA: sine and cosine of an angle in 1/65536 turns. SH_FSCA(cpu, angle, &sin_bits, &cos_bits)
#ifndef SH_FSCA
#define SH_FSCA(cpu, angle, s, c) sh_fsca_math(angle, s, c)
#endif
// The sine of a quarter turn in 0x4000 steps, each rounded to the nearest float. Worked out here with
// the usual series and not by sin(): C libraries differ in the last bit, and Windows' gives
// -0.99999994 for cos(pi) while the PC rounds towards zero, as it does for most games. This way every
// machine gets the same numbers. (64 KB for each source file that uses it: a console can define
// SH_FSCA to share one.)
static inline const uint32_t* sh_sine_quarter(void)
{
    static uint32_t table[0x4001];
    static int ready;
    if (__atomic_load_n(&ready, __ATOMIC_ACQUIRE)) return table;
    uint64_t old = sh4_host_fpu_enter(0);
    for (int i = 0; i <= 0x4000; i++)
    {
        const int by_cosine = i > 0x2000;            // past an eighth: the cosine of what is left
        const double x = (by_cosine ? 0x4000 - i : i) * (3.14159265358979323846 / 32768.0);
        double r = 1;
        for (int k = by_cosine ? 18 : 17; k > 1; k -= 2) r = 1 - r * (x * x) / (k * (k - 1));
        table[i] = sh_b32((float)(by_cosine ? r : x * r));
    }
    sh4_host_fpu_leave(old);
    __atomic_store_n(&ready, 1, __ATOMIC_RELEASE);
    return table;
}
static inline uint32_t sh_sine(uint32_t angle)
{
    const uint32_t k = angle & 0x3FFF, v = sh_sine_quarter()[angle & 0x4000 ? 0x4000 - k : k];
    return v && (angle & 0x8000) ? v | 0x80000000u : v;      // (half a turn gives +0)
}
static inline void sh_fsca_math(uint32_t angle, uint32_t* s, uint32_t* c)
{
    *s = sh_sine(angle);
    *c = sh_sine(angle + 0x4000);
}
static inline void sh_fsca(ShCpu* cpu, uint32_t n)
{
    uint32_t s, c;
    SH_FSCA(cpu, SH_FPUL, &s, &c);
    SH_FR(n) = s;
    SH_FR(n + 1) = c;
}

// A pair of registers for 64-bit FMOV: an odd number is the other bank's pair
static inline uint32_t* sh_pair(ShCpu* cpu, uint32_t n) { return n & 1 ? &SH_XF(n & 14) : &SH_FR(n); }
// A double: the even register holds the upper half
static inline uint64_t sh_get_dr(const ShCpu* cpu, uint32_t n) { n &= 14; return ((uint64_t)SH_FR(n) << 32) | SH_FR(n + 1); }
static inline void sh_set_dr(ShCpu* cpu, uint32_t n, uint64_t v) { n &= 14; SH_FR(n) = (uint32_t)(v >> 32); SH_FR(n + 1) = (uint32_t)v; }

static inline void sh_fipr(ShCpu* cpu, uint32_t n, uint32_t m)
{
    double v = 0;
    for (int i = 0; i < 4; i++) v += (double)sh_f32(SH_FR(n + i)) * sh_f32(SH_FR(m + i));
    SH_FR(n + 3) = sh_b32((float)v);
}
static inline void sh_ftrv(ShCpu* cpu, uint32_t n)
{
    uint32_t out[4];
    for (int row = 0; row < 4; row++)
    {
        double v = 0;
        for (int i = 0; i < 4; i++) v += (double)sh_f32(SH_XF(row + i * 4)) * sh_f32(SH_FR(n + i));
        out[row] = sh_b32((float)v);
    }
    for (int i = 0; i < 4; i++) SH_FR(n + i) = out[i];
}
