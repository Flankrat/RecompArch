/* SPDX-License-Identifier: MIT */
/* vr4300_fpu.h: the VR4300's floating-point unit.
 *
 * The numbers are ordinary IEEE 754, but the unit gives up on what it finds hard and asks the system for help: a
 * denormal or quiet-NaN input, a result too small for a normal number (unless "flush" is on), and a conversion
 * out of range raise "unimplemented operation". Its NaNs also mark "signalling" the opposite way from today's
 * processors, and its own NaN result is 7FBFFFFF. The rules below follow ares, which measured them on the
 * console (ISC licence, see LICENSE-ares; ares/n64/cpu/interpreter-fpu.cpp, commit 99a40a48).
 *
 * The arithmetic itself is the host's, run in the game's rounding mode, with the host's own record of what
 * happened (inexact, overflow...). Everything else is done on the bits, so x86-64 and ARM64 give the same.
 *
 * Every n64_f... function returns 1 when an exception was asked for; the destination is unchanged then. */
#ifndef RECOMPARCH_N64_VR4300_FPU_H
#define RECOMPARCH_N64_VR4300_FPU_H
#include "vr4300.h"

/* what happened, in the order of FCR31's fields (cause is << 12, enable << 7, flag << 2) */
#define N64_FP_INEXACT 1u
#define N64_FP_UNDERFLOW 2u
#define N64_FP_OVERFLOW 4u
#define N64_FP_DIVZERO 8u
#define N64_FP_INVALID 16u
#define N64_FP_UNIMPL 32u
#define N64_FCR31_FS 0x01000000u
#define N64_FCR31_C 0x00800000u
#define N64_FCR31_MASK 0x0183FFFFu

/* ---- registers ---- */
/* With Status.FR clear there are 16 registers of 64 bits (the even ones), and an odd number names the upper half
 * of the one before it in loads and moves; arithmetic ignores the odd bit of its first source. */
N64_INLINE uint32_t n64_fs(const N64Cpu* s, uint32_t n) { return s->status & N64_ST_FR ? n : n & ~1u; }
N64_INLINE uint32_t n64_fget32(const N64Cpu* s, uint32_t n)
{
    if (s->status & N64_ST_FR) return (uint32_t)s->f[n];
    return (uint32_t)(s->f[n & ~1u] >> ((n & 1) * 32));
}
N64_INLINE void n64_fput32(N64Cpu* s, uint32_t n, uint32_t v)
{
    uint32_t sh = 0;
    if (!(s->status & N64_ST_FR)) { sh = (n & 1) * 32; n &= ~1u; }
    s->f[n] = (s->f[n] & ~(0xFFFFFFFFull << sh)) | (uint64_t)v << sh;
}

/* ---- the host's floating-point unit, without its headers ---- */
#if defined(__x86_64__) || defined(_M_X64)
N64_INLINE uint32_t n64_host_fp_begin(uint32_t rm)
{
    static const uint8_t mode[4] = { 0, 3, 2, 1 };   /* nearest, to zero, up, down -> x86's numbers */
    uint32_t old, now;
    __asm__ volatile("stmxcsr %0" : "=m"(old));
    now = 0x1F80u | (uint32_t)mode[rm] << 13;
    __asm__ volatile("ldmxcsr %0" : : "m"(now));
    return old;
}
N64_INLINE uint32_t n64_host_fp_end(uint32_t old)
{
    uint32_t got;
    __asm__ volatile("stmxcsr %0" : "=m"(got));
    __asm__ volatile("ldmxcsr %0" : : "m"(old));
    /* x86: bit 0 invalid, 2 divide by zero, 3 overflow, 4 underflow, 5 inexact */
    return (got >> 5 & 1) | (got >> 4 & 1) << 1 | (got >> 3 & 1) << 2 | (got >> 2 & 1) << 3 | (got & 1) << 4;
}
N64_INLINE float n64_host_sqrtf(float v) { __asm__ volatile("sqrtss %1, %0" : "=x"(v) : "x"(v)); return v; }
N64_INLINE double n64_host_sqrt(double v) { __asm__ volatile("sqrtsd %1, %0" : "=x"(v) : "x"(v)); return v; }
#elif defined(__aarch64__) || defined(_M_ARM64)
N64_INLINE uint32_t n64_host_fp_begin(uint32_t rm)
{
    static const uint8_t mode[4] = { 0, 3, 1, 2 };
    uint64_t old, zero = 0;
    __asm__ volatile("mrs %0, fpcr" : "=r"(old));
    __asm__ volatile("msr fpcr, %0\n\tmsr fpsr, %1" : : "r"((uint64_t)mode[rm] << 22), "r"(zero));
    return (uint32_t)old;
}
N64_INLINE uint32_t n64_host_fp_end(uint32_t old)
{
    uint64_t got;
    __asm__ volatile("mrs %0, fpsr" : "=r"(got));
    __asm__ volatile("msr fpcr, %0" : : "r"((uint64_t)old));
    /* ARM: bit 0 invalid, 1 divide by zero, 2 overflow, 3 underflow, 4 inexact */
    return (uint32_t)((got >> 4 & 1) | (got >> 3 & 1) << 1 | (got >> 2 & 1) << 2 | (got >> 1 & 1) << 3 | (got & 1) << 4);
}
N64_INLINE float n64_host_sqrtf(float v) { __asm__ volatile("fsqrt %s0, %s1" : "=w"(v) : "w"(v)); return v; }
N64_INLINE double n64_host_sqrt(double v) { __asm__ volatile("fsqrt %d0, %d1" : "=w"(v) : "w"(v)); return v; }
#else
#error "x86-64 or ARM64"
#endif

/* ---- causes, flags and exceptions ---- */
N64_INLINE int n64_fp_unimpl(N64Cpu* s)
{
    s->fcr31 |= N64_FP_UNIMPL << 12;
    return n64_fault(s, N64_EXC_FP);
}
/* Notes what happened; 1 when the game asked to be told about one of them. */
N64_INLINE int n64_fp_note(N64Cpu* s, uint32_t what)
{
    uint32_t enabled = s->fcr31 >> 7 & 31;
    s->fcr31 |= what << 12 | (what & ~enabled) << 2;
    return what & enabled ? n64_fault(s, N64_EXC_FP) : 0;
}
N64_INLINE void n64_fp_start(N64Cpu* s) { s->fcr31 &= ~(63u << 12); }

/* ---- bits of a number ---- */
N64_INLINE int n64_nan32(uint32_t v) { return (v & 0x7FFFFFFFu) > 0x7F800000u; }
N64_INLINE int n64_nan64(uint64_t v) { return (v & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull; }
N64_INLINE int n64_snan32(uint32_t v) { return n64_nan32(v) && (v >> 22 & 1); }
N64_INLINE int n64_snan64(uint64_t v) { return n64_nan64(v) && (v >> 51 & 1); }
N64_INLINE int n64_denorm32(uint32_t v) { return !(v & 0x7F800000u) && (v & 0x007FFFFFu); }
N64_INLINE int n64_denorm64(uint64_t v) { return !(v & 0x7FF0000000000000ull) && (v & 0x000FFFFFFFFFFFFFull); }

/* An operand the unit refuses, or a signalling NaN. */
#define N64_DEFINE_CHECKS(bits, utype, qnan, minnormal, sign)                                                   \
    N64_INLINE int n64_fp_in##bits(N64Cpu* s, utype a, utype b)                                                 \
    {                                                                                                           \
        if ((n64_nan##bits(a) && !n64_snan##bits(a)) || (n64_nan##bits(b) && !n64_snan##bits(b)) ||             \
            n64_denorm##bits(a) || n64_denorm##bits(b)) return n64_fp_unimpl(s);                                \
        if (n64_nan##bits(a) || n64_nan##bits(b)) return n64_fp_note(s, N64_FP_INVALID);                        \
        return 0;                                                                                               \
    }                                                                                                           \
    /* After the host's arithmetic: `seen` is what it recorded. */                                              \
    N64_INLINE int n64_fp_out##bits(N64Cpu* s, uint32_t seen, utype* v)                                         \
    {                                                                                                           \
        if (n64_denorm##bits(*v) || (seen & N64_FP_UNDERFLOW))                                                  \
        {                                                                                                       \
            if (!(s->fcr31 & N64_FCR31_FS) || (s->fcr31 >> 7 & (N64_FP_INEXACT | N64_FP_UNDERFLOW)))            \
                return n64_fp_unimpl(s);                                                                        \
            seen |= N64_FP_UNDERFLOW | N64_FP_INEXACT;                                                          \
        }                                                                                                       \
        if (seen && n64_fp_note(s, seen)) return 1;                                                             \
        if (n64_nan##bits(*v)) *v = qnan;                                                                       \
        else if (n64_denorm##bits(*v))                                                                          \
        {                                                                                                       \
            uint32_t rm = s->fcr31 & 3;                                                                         \
            int neg = (*v & sign) != 0;                                                                         \
            *v = (rm == 2 && !neg) || (rm == 3 && neg) ? (*v & sign) | minnormal : *v & sign;                   \
        }                                                                                                       \
        return 0;                                                                                               \
    }
N64_DEFINE_CHECKS(32, uint32_t, 0x7FBFFFFFu, 0x00800000u, 0x80000000u)
N64_DEFINE_CHECKS(64, uint64_t, 0x7FF7FFFFFFFFFFFFull, 0x0010000000000000ull, 0x8000000000000000ull)

N64_INLINE float n64_tof(uint32_t v) { float f; __builtin_memcpy(&f, &v, 4); return f; }
N64_INLINE double n64_tod(uint64_t v) { double f; __builtin_memcpy(&f, &v, 8); return f; }
N64_INLINE uint32_t n64_off(float f) { uint32_t v; __builtin_memcpy(&v, &f, 4); return v; }
N64_INLINE uint64_t n64_ofd(double f) { uint64_t v; __builtin_memcpy(&v, &f, 8); return v; }

/* ---- arithmetic ---- */
/* The operands and the result are volatile so that the compiler does the sum between the two lines that set and
 * read the host's mode, and not before or after. */
#define N64_DEFINE_ARITH(name, bits, ftype, utype, tof, off, expr)                                              \
    N64_NOINLINE int name(N64Cpu* s, uint32_t fd, uint32_t fs, uint32_t ft)                                     \
    {                                                                                                           \
        utype a = (utype)s->f[n64_fs(s, fs)], b = (utype)s->f[ft], v;                                           \
        n64_fp_start(s);                                                                                        \
        if (n64_fp_in##bits(s, a, b)) return 1;                                                                 \
        uint32_t old = n64_host_fp_begin(s->fcr31 & 3);                                                         \
        volatile ftype vx = tof(a), vy = tof(b);                                                                \
        ftype x = vx, y = vy;                                                                                   \
        volatile ftype r = expr;                                                                                \
        uint32_t seen = n64_host_fp_end(old);                                                                   \
        (void)y;                                                                                                \
        v = off(r);                                                                                             \
        if (n64_fp_out##bits(s, seen, &v)) return 1;                                                            \
        s->f[fd] = v;                                                                                           \
        return 0;                                                                                               \
    }
N64_DEFINE_ARITH(n64_add_s, 32, float, uint32_t, n64_tof, n64_off, x + y)
N64_DEFINE_ARITH(n64_sub_s, 32, float, uint32_t, n64_tof, n64_off, x - y)
N64_DEFINE_ARITH(n64_mul_s, 32, float, uint32_t, n64_tof, n64_off, x * y)
N64_DEFINE_ARITH(n64_div_s, 32, float, uint32_t, n64_tof, n64_off, x / y)
N64_DEFINE_ARITH(n64_add_d, 64, double, uint64_t, n64_tod, n64_ofd, x + y)
N64_DEFINE_ARITH(n64_sub_d, 64, double, uint64_t, n64_tod, n64_ofd, x - y)
N64_DEFINE_ARITH(n64_mul_d, 64, double, uint64_t, n64_tod, n64_ofd, x * y)
N64_DEFINE_ARITH(n64_div_d, 64, double, uint64_t, n64_tod, n64_ofd, x / y)

/* one operand: the same, with the operand checked once */
#define N64_DEFINE_UNARY(name, inbits, outbits, itype, iu, tof, otype, ou, off, expr)                           \
    N64_NOINLINE int name(N64Cpu* s, uint32_t fd, uint32_t fs)                                                  \
    {                                                                                                           \
        iu a = (iu)s->f[n64_fs(s, fs)];                                                                         \
        ou v;                                                                                                   \
        n64_fp_start(s);                                                                                        \
        if (n64_fp_in##inbits(s, a, 0)) return 1;                                                               \
        uint32_t old = n64_host_fp_begin(s->fcr31 & 3);                                                         \
        volatile itype vx = tof(a);                                                                             \
        itype x = vx;                                                                                           \
        volatile otype r = expr;                                                                                \
        uint32_t seen = n64_host_fp_end(old);                                                                   \
        v = off(r);                                                                                             \
        if (n64_fp_out##outbits(s, seen, &v)) return 1;                                                         \
        s->f[fd] = v;                                                                                           \
        return 0;                                                                                               \
    }
N64_DEFINE_UNARY(n64_sqrt_s, 32, 32, float, uint32_t, n64_tof, float, uint32_t, n64_off, n64_host_sqrtf(x))
N64_DEFINE_UNARY(n64_sqrt_d, 64, 64, double, uint64_t, n64_tod, double, uint64_t, n64_ofd, n64_host_sqrt(x))
N64_DEFINE_UNARY(n64_cvt_s_d, 64, 32, double, uint64_t, n64_tod, float, uint32_t, n64_off, (float)x)
N64_DEFINE_UNARY(n64_cvt_d_s, 32, 64, float, uint32_t, n64_tof, double, uint64_t, n64_ofd, (double)x)

/* sign changes: only bits, but the operand rules are the same */
#define N64_DEFINE_SIGN(name, bits, utype, expr)                                                                \
    N64_INLINE int name(N64Cpu* s, uint32_t fd, uint32_t fs)                                                    \
    {                                                                                                           \
        utype a = (utype)s->f[n64_fs(s, fs)], v;                                                                \
        n64_fp_start(s);                                                                                        \
        if (n64_fp_in##bits(s, a, 0)) return 1;                                                                 \
        v = expr;                                                                                               \
        if (n64_fp_out##bits(s, 0, &v)) return 1;                                                               \
        s->f[fd] = v;                                                                                           \
        return 0;                                                                                               \
    }
N64_DEFINE_SIGN(n64_abs_s, 32, uint32_t, a & 0x7FFFFFFFu)
N64_DEFINE_SIGN(n64_neg_s, 32, uint32_t, a ^ 0x80000000u)
N64_DEFINE_SIGN(n64_abs_d, 64, uint64_t, a & 0x7FFFFFFFFFFFFFFFull)
N64_DEFINE_SIGN(n64_neg_d, 64, uint64_t, a ^ 0x8000000000000000ull)
N64_INLINE void n64_mov_fmt(N64Cpu* s, uint32_t fd, uint32_t fs) { s->f[fd] = s->f[n64_fs(s, fs)]; }

/* ---- whole numbers to floating point ---- */
#define N64_DEFINE_FROM_INT(name, bits, ftype, off, itype, islong)                                              \
    N64_NOINLINE int name(N64Cpu* s, uint32_t fd, uint32_t fs)                                                  \
    {                                                                                                           \
        itype a = (itype)s->f[n64_fs(s, fs)];                                                                   \
        n64_fp_start(s);                                                                                        \
        if (islong && ((int64_t)a >= 0x0080000000000000ll || (int64_t)a < -0x0080000000000000ll))               \
            return n64_fp_unimpl(s);                                                                            \
        uint32_t old = n64_host_fp_begin(s->fcr31 & 3);                                                         \
        volatile itype vx = a;                                                                                  \
        itype x = vx;                                                                                           \
        volatile ftype r = (ftype)x;                                                                            \
        uint32_t seen = n64_host_fp_end(old);                                                                   \
        if (seen && n64_fp_note(s, seen)) return 1;                                                             \
        s->f[fd] = off(r);                                                                                      \
        return 0;                                                                                               \
    }
N64_DEFINE_FROM_INT(n64_cvt_s_w, 32, float, n64_off, int32_t, 0)
N64_DEFINE_FROM_INT(n64_cvt_d_w, 64, double, n64_ofd, int32_t, 0)
N64_DEFINE_FROM_INT(n64_cvt_s_l, 32, float, n64_off, int64_t, 1)
N64_DEFINE_FROM_INT(n64_cvt_d_l, 64, double, n64_ofd, int64_t, 1)

/* ---- floating point to whole numbers ---- */
/* On the bits, in rounding mode rm (0 nearest, 1 to zero, 2 up, 3 down): the same on every host.
 * a: a normal number or zero, below 2^63. */
N64_INLINE int64_t n64_round_bits(uint64_t a, uint32_t rm, int* inexact)
{
    int neg = (int)(a >> 63);
    int e = (int)(a >> 52 & 0x7FF) - 1075;   /* value = m * 2^e */
    uint64_t m = (a & 0x000FFFFFFFFFFFFFull) | (a >> 52 & 0x7FF ? 0x0010000000000000ull : 0);
    uint64_t q, rest, half;
    *inexact = 0;
    if (e >= 0) q = m << e;
    else
    {
        int n = -e;
        if (n > 63) { q = 0; rest = m != 0; half = 2; }   /* far below a half */
        else { q = m >> n; rest = m & ((1ull << n) - 1); half = 1ull << (n - 1); }
        if (rest)
        {
            *inexact = 1;
            if (rm == 0 ? rest > half || (rest == half && (q & 1)) : rm == 2 ? !neg : rm == 3 ? neg : 0) q++;
        }
    }
    return neg ? -(int64_t)q : (int64_t)q;
}
/* `is_double`: the source's kind; `is_long`: the result's. */
N64_NOINLINE int n64_to_int(N64Cpu* s, uint32_t fd, uint32_t fs, int is_double, int is_long, uint32_t rm)
{
    uint64_t a = s->f[n64_fs(s, fs)];
    int inexact;
    n64_fp_start(s);
    if (is_double ? n64_denorm64(a) || (a >> 52 & 0x7FF) == 0x7FF
                  : n64_denorm32((uint32_t)a) || ((uint32_t)a >> 23 & 0xFF) == 0xFF) return n64_fp_unimpl(s);
    if (!is_double) a = n64_ofd((double)n64_tof((uint32_t)a));   /* exact */
    /* out of range before rounding: |a| >= 2^53 for a long, outside [-2^31, 2^31) for a word */
    if (is_long ? (a & 0x7FFFFFFFFFFFFFFFull) >= 0x4340000000000000ull
                : (a & 0x7FFFFFFFFFFFFFFFull) >= 0x41E0000000000000ull && a != 0xC1E0000000000000ull) return n64_fp_unimpl(s);
    int64_t v = n64_round_bits(a, rm, &inexact);
    if (!is_long && v != (int32_t)v) return n64_fp_unimpl(s);     /* ... and after it */
    if (inexact && n64_fp_note(s, N64_FP_INEXACT)) return 1;
    s->f[fd] = is_long ? (uint64_t)v : (uint32_t)v;
    return 0;
}

/* ---- comparisons ---- */
/* cond is the instruction's low four bits: 1 = true when unordered, 2 = when equal, 4 = when less,
 * 8 = any NaN is an error (else only a signalling one). */
#define N64_DEFINE_CMP(name, bits, utype, tof)                                                                  \
    N64_INLINE int name(N64Cpu* s, uint32_t cond, uint32_t fs, uint32_t ft)                                     \
    {                                                                                                           \
        utype a = (utype)s->f[n64_fs(s, fs)], b = (utype)s->f[ft];                                              \
        int yes;                                                                                                \
        n64_fp_start(s);                                                                                        \
        if (n64_nan##bits(a) || n64_nan##bits(b))                                                               \
        {                                                                                                       \
            if (((cond & 8) || n64_snan##bits(a) || n64_snan##bits(b)) && n64_fp_note(s, N64_FP_INVALID)) return 1; \
            yes = cond & 1;                                                                                     \
        }                                                                                                       \
        else yes = ((cond & 2) && tof(a) == tof(b)) || ((cond & 4) && tof(a) < tof(b));                         \
        s->fcr31 = yes ? s->fcr31 | N64_FCR31_C : s->fcr31 & ~N64_FCR31_C;                                      \
        return 0;                                                                                               \
    }
N64_DEFINE_CMP(n64_cmp_s, 32, uint32_t, n64_tof)
N64_DEFINE_CMP(n64_cmp_d, 64, uint64_t, n64_tod)

/* ---- control registers ---- */
#define N64_FCR0 0x00000A00u   /* implementation 0x0A, revision 0 */
N64_INLINE uint64_t n64_cfc1(const N64Cpu* s, uint32_t reg)
{
    return reg == 31 ? (uint64_t)(int64_t)(int32_t)s->fcr31 : reg == 0 ? N64_FCR0 : 0;
}
N64_INLINE int n64_ctc1(N64Cpu* s, uint32_t reg, uint64_t v)
{
    if (reg != 31) return 0;
    s->fcr31 = (uint32_t)v & N64_FCR31_MASK;
    uint32_t cause = s->fcr31 >> 12 & 63, enable = (s->fcr31 >> 7 & 31) | N64_FP_UNIMPL;
    return cause & enable ? n64_fault(s, N64_EXC_FP) : 0;
}
/* a combination the unit doesn't have (cvt.s.s, round.w.l ...) */
N64_INLINE int n64_fp_reserved(N64Cpu* s) { n64_fp_start(s); return n64_fp_unimpl(s); }

#endif
