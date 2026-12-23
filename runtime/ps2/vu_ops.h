// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modified for RecompArch: what each instruction does follows PCSX2's vector unit interpreter
// (pcsx2/VUops.cpp and VUflags.cpp at commit af2896354507, GPL-3.0+), and its recompiler for the
// steps of the elementary functions (pcsx2/x86/microVU_Lower.inl); rewritten, on the exact numbers of
// ee_float.h. Checked against results recorded on a real PlayStation 2 (ps2autotests).
//
// WHAT THIS IS, IN PLAIN WORDS
// The PlayStation 2 has two vector units: small processors that calculate with four numbers at once.
// VU0 also takes orders from the main processor (its "coprocessor 2" instructions), VU1 feeds the
// graphics chip. Both run programs of their own, two instructions side by side: an "upper" one that
// calculates and a "lower" one that loads, stores, divides and branches.
//
// Here is the meaning of every instruction, one small function each, and nothing about time: when a
// result can be seen is the business of whoever calls them (vu.h; vu_built.h for programs built ahead).
#pragma once
#include <cstdint>

#include "ee_float4.h"

namespace vu
{
using ee::FloatResult;
using ee::U4;

union alignas(16) Vec
{
    uint32_t w[4]; // x y z w
    U4 v;
    int32_t sw[4];
    uint64_t d[2];
};

// Numbers of the control registers, as the main processor sees them after the 16 whole-number ones.
enum Control : uint32_t { STATUS = 16, MAC = 17, CLIP = 18, R = 20, I = 21, Q = 22, P = 23, TPC = 26, CMSAR0 = 27,
                          FBRST = 28, VPU_STAT = 29, CMSAR1 = 31 };

struct Unit
{
    Vec vf[32]; // vf[0] is always 0 0 0 1 (nothing writes it)
    Vec acc;
    uint32_t vi[16]; // 16 bits each; vi[0] is always 0
    uint32_t r, i, q, p;
    uint32_t status, mac, clip; // the flags as instructions can read them now
    U4 acc_over;                // all ones in the lanes where the accumulator came from an overflow

    // Results that are still on their way (the caller moves them on):
    uint32_t mac_new, clip_new, status_set; // of the latest calculation, CLIP, FSSET
    uint32_t q_new, div_flags, p_new;

    // Branches: 0 none, else how many instruction pairs until it happens.
    uint32_t branch, target, next_target;
    bool again;                 // a branch in the delay slot of another
    uint32_t pc;                // of the pair after the running one, in bytes
    // A branch right after an instruction that writes a whole-number register still sees the old value.
    uint32_t old_reg, old_value;
    int32_t old_left;

    uint8_t* mem;
    uint8_t* code;
    uint32_t mem_mask, code_mask; // size - 1: 4 KB (VU0) or 16 KB (VU1)
    Unit* other;                  // VU0: VU1, whose registers lie at 0x4000 of VU0's memory
    uint32_t top, itop;           // where the data unit (VIF) put the current batch
    void* user;
    void (*kick)(Unit& u, uint32_t address); // XGKICK: hands a list to the graphics chip
    void* kick_user;
};

// --- fields of an instruction word (the same in upper, lower and coprocessor form) ---
static constexpr uint32_t FT(uint32_t i) { return i >> 16 & 31; }
static constexpr uint32_t FS(uint32_t i) { return i >> 11 & 31; }
static constexpr uint32_t FD(uint32_t i) { return i >> 6 & 31; }
static constexpr uint32_t IT(uint32_t i) { return i >> 16 & 15; }
static constexpr uint32_t IS(uint32_t i) { return i >> 11 & 15; }
static constexpr uint32_t ID(uint32_t i) { return i >> 6 & 15; }
static constexpr bool Lane(uint32_t i, int n) { return i >> (24 - n) & 1; } // is lane n (x first) in the "dest" field
static constexpr uint32_t FSF(uint32_t i) { return i >> 21 & 3; }
static constexpr uint32_t FTF(uint32_t i) { return i >> 23 & 3; }
static constexpr uint32_t Imm11(uint32_t i) { return (uint32_t)((int32_t)(i << 21) >> 21); }
static constexpr uint32_t Imm15(uint32_t i) { return (i >> 10 & 0x7800) | (i & 0x7FF); }
static constexpr uint32_t Imm12(uint32_t i) { return (i >> 10 & 0x800) | (i & 0x7FF); }

static inline void SetVI(Unit& u, uint32_t n, uint32_t v)
{
    if (u.old_left <= 0 || u.old_reg != n) // (of several writes in a row the value before the first counts)
        u.old_reg = n, u.old_value = u.vi[n];
    u.old_left = 2;
    if (n)
        u.vi[n] = v & 0xFFFF;
}

#define VU_FN(name) static inline void op_##name(Unit& u, [[maybe_unused]] uint32_t i)

// --- calculations: always four lanes at once (ee_float4.h), then only what was asked for is kept ---
static inline U4 Lanes4(uint32_t i, uint32_t lanes = 0xF) // all ones in the lanes of the "dest" field
{
    const uint32_t d = i >> 21 & lanes;
    return (U4){0u - (d >> 3 & 1), 0u - (d >> 2 & 1), 0u - (d >> 1 & 1), 0u - (d & 1)};
}
enum class Calc { ADD, SUB, MUL, MADD, MSUB };
template <Calc C, bool TO_ACC> static inline void Fmac4(Unit& u, uint32_t i, U4 a, U4 b, uint32_t lanes)
{
    ee::Float4 r;
    if constexpr (C == Calc::ADD)
        r = ee::FAdd4(a, b);
    else if constexpr (C == Calc::SUB)
        r = ee::FAdd4(a, b ^ ee::FSIGN);
    else if constexpr (C == Calc::MUL)
        r = ee::FMul4(a, b);
    else
        r = ee::FMulAdd4(u.acc.v, u.acc_over, a, b, C == Calc::MSUB);
    const U4 where = Lanes4(i, lanes), zero = (U4)((r.v & ee::FEXP) == 0), sign = (U4)((ee::S4)r.v < 0);
    // MAC flags: zero, sign, underflow, overflow, four bits each, x highest
    u.mac_new = ee::Bits4(zero & where) | ee::Bits4(sign & where) << 4 | ee::Bits4(r.under & where) << 8 | ee::Bits4(r.over & where) << 12;
    if constexpr (TO_ACC)
    {
        u.acc.v = ee::Pick4(where, r.v, u.acc.v);
        u.acc_over = ee::Pick4(where, r.over, u.acc_over);
    }
    else if (FD(i))
        u.vf[FD(i)].v = ee::Pick4(where, r.v, u.vf[FD(i)].v);
}
template <Calc C, bool TO_ACC> static inline void Fmac(Unit& u, uint32_t i, const Vec& b) { Fmac4<C, TO_ACC>(u, i, u.vf[FS(i)].v, b.v, 0xF); }
static inline Vec All(uint32_t v) { return {.w = {v, v, v, v}}; }
#define VU_CALC(name, C, ACC)                                                    \
    VU_FN(name) { const Vec b = u.vf[FT(i)]; Fmac<Calc::C, ACC>(u, i, b); }      \
    VU_FN(name##x) { Fmac<Calc::C, ACC>(u, i, All(u.vf[FT(i)].w[0])); }          \
    VU_FN(name##y) { Fmac<Calc::C, ACC>(u, i, All(u.vf[FT(i)].w[1])); }          \
    VU_FN(name##z) { Fmac<Calc::C, ACC>(u, i, All(u.vf[FT(i)].w[2])); }          \
    VU_FN(name##w) { Fmac<Calc::C, ACC>(u, i, All(u.vf[FT(i)].w[3])); }          \
    VU_FN(name##i) { Fmac<Calc::C, ACC>(u, i, All(u.i)); }                       \
    VU_FN(name##q) { Fmac<Calc::C, ACC>(u, i, All(u.q)); }
VU_CALC(add, ADD, false)
VU_CALC(sub, SUB, false)
VU_CALC(mul, MUL, false)
VU_CALC(madd, MADD, false)
VU_CALC(msub, MSUB, false)
VU_CALC(adda, ADD, true)
VU_CALC(suba, SUB, true)
VU_CALC(mula, MUL, true)
VU_CALC(madda, MADD, true)
VU_CALC(msuba, MSUB, true)

// The two halves of a cross product: fs.yzx * ft.zxy
template <Calc C, bool TO_ACC> static inline void Cross(Unit& u, uint32_t i)
{
    const U4 a = u.vf[FS(i)].v, b = u.vf[FT(i)].v;
    Fmac4<C, TO_ACC>(u, i | 0xEu << 21, __builtin_shufflevector(a, a, 1, 2, 0, 3), __builtin_shufflevector(b, b, 2, 0, 1, 3), 0xE);
}
VU_FN(opmula) { Cross<Calc::MUL, true>(u, i); }
VU_FN(opmsub) { Cross<Calc::MSUB, false>(u, i); }

// Bigger and smaller compare the bits as signed whole numbers and set no flags.
static inline uint32_t Bigger(uint32_t a, uint32_t b)
{
    const int32_t x = (int32_t)a, y = (int32_t)b;
    return (x < 0 && y < 0) == (x > y) ? b : a;
}
static inline uint32_t Smaller(uint32_t a, uint32_t b) { return Bigger(a, b) == a ? b : a; }
template <uint32_t (*F)(uint32_t, uint32_t)> static inline void Pick(Unit& u, uint32_t i, const Vec& b)
{
    const Vec a = u.vf[FS(i)];
    for (int n = 0; n < 4 && FD(i); n++)
        if (Lane(i, n))
            u.vf[FD(i)].w[n] = F(a.w[n], b.w[n]);
}
#define VU_PICK(name, F)                                               \
    VU_FN(name) { const Vec b = u.vf[FT(i)]; Pick<F>(u, i, b); }       \
    VU_FN(name##x) { Pick<F>(u, i, All(u.vf[FT(i)].w[0])); }           \
    VU_FN(name##y) { Pick<F>(u, i, All(u.vf[FT(i)].w[1])); }           \
    VU_FN(name##z) { Pick<F>(u, i, All(u.vf[FT(i)].w[2])); }           \
    VU_FN(name##w) { Pick<F>(u, i, All(u.vf[FT(i)].w[3])); }           \
    VU_FN(name##i) { Pick<F>(u, i, All(u.i)); }
VU_PICK(max, Bigger)
VU_PICK(mini, Smaller)

// Writes the lanes of vf[ft] the word asks for.
template <typename F> static inline void EachLane(Unit& u, uint32_t i, F value)
{
    const Vec a = u.vf[FS(i)];
    for (int n = 0; n < 4 && FT(i); n++)
        if (Lane(i, n))
            u.vf[FT(i)].w[n] = value(a, n);
}
VU_FN(abs) { EachLane(u, i, [](const Vec& a, int n) { return a.w[n] & 0x7FFFFFFF; }); }
// To and from whole numbers with 0, 4, 12 or 15 bits after the point: the exponent moves by that much.
template <int BITS> static inline uint32_t ToFixed(uint32_t x)
{
    const int32_t e = (int32_t)ee::FExponent(x) + BITS - 127;
    if (ee::FIsZero(x) || e < 0)
        return 0;
    if (e >= 31)
        return (x & ee::FSIGN) ? 0x80000000u : 0x7FFFFFFFu;
    const uint32_t m = ee::FMantissa(x), v = e >= 23 ? m << (e - 23) : m >> (23 - e);
    return (x & ee::FSIGN) ? 0u - v : v;
}
template <int BITS> static inline uint32_t FromFixed(uint32_t x) { return x ? ee::FFromInt(x) - ((uint32_t)BITS << 23) : 0; }
#define VU_FIXED(n)                                                                              \
    VU_FN(ftoi##n) { EachLane(u, i, [](const Vec& a, int l) { return ToFixed<n>(a.w[l]); }); }   \
    VU_FN(itof##n) { EachLane(u, i, [](const Vec& a, int l) { return FromFixed<n>(a.w[l]); }); }
VU_FIXED(0)
VU_FIXED(4)
VU_FIXED(12)
VU_FIXED(15)

// Is x, y, z beyond +|w| or -|w|? Two bits each, pushed into a history of four judgements.
VU_FN(clip)
{
    const uint32_t w = u.vf[FT(i)].w[3];
    const int32_t limit = (int32_t)(ee::FIsZero(w) ? 0x007FFFFF : w & 0x7FFFFFFF);
    uint32_t bits = 0;
    for (int n = 0; n < 3; n++)
    {
        const uint32_t v = u.vf[FS(i)].w[n];
        bits |= (uint32_t)((int32_t)v > limit) << (n * 2);
        bits |= (uint32_t)((int32_t)(v ^ ee::FSIGN) > limit) << (n * 2 + 1);
    }
    u.clip_new = (u.clip_new << 6 | bits) & 0xFFFFFF;
}
VU_FN(nop) { (void)u; }

// --- the divider: its result goes to Q some cycles later ---
static inline void Divided(Unit& u, FloatResult r)
{
    u.q_new = r.v;
    u.div_flags = ((r.flags & ee::F_INVALID) ? 0x10 : 0) | ((r.flags & ee::F_DIVZERO) ? 0x20 : 0);
}
VU_FN(div) { Divided(u, ee::FDiv(u.vf[FS(i)].w[FSF(i)], u.vf[FT(i)].w[FTF(i)])); }
VU_FN(sqrt) { Divided(u, ee::FSqrt(u.vf[FT(i)].w[FTF(i)])); }
VU_FN(rsqrt) { Divided(u, ee::FRsqrt(u.vf[FS(i)].w[FSF(i)], u.vf[FT(i)].w[FTF(i)])); }
VU_FN(waitq) { (void)u; }

// --- whole numbers ---
VU_FN(iadd) { SetVI(u, ID(i), u.vi[IS(i)] + u.vi[IT(i)]); }
VU_FN(isub) { SetVI(u, ID(i), u.vi[IS(i)] - u.vi[IT(i)]); }
VU_FN(iand) { SetVI(u, ID(i), u.vi[IS(i)] & u.vi[IT(i)]); }
VU_FN(ior) { SetVI(u, ID(i), u.vi[IS(i)] | u.vi[IT(i)]); }
VU_FN(iaddi) { SetVI(u, IT(i), u.vi[IS(i)] + (uint32_t)((int32_t)(i << 21) >> 27)); }
VU_FN(iaddiu) { SetVI(u, IT(i), u.vi[IS(i)] + Imm15(i)); }
VU_FN(isubiu) { SetVI(u, IT(i), u.vi[IS(i)] - Imm15(i)); }

// --- moves ---
VU_FN(move) { EachLane(u, i, [](const Vec& a, int n) { return a.w[n]; }); }
VU_FN(mr32) { EachLane(u, i, [](const Vec& a, int n) { return a.w[(n + 1) & 3]; }); }
VU_FN(mfir) { const uint32_t v = (uint32_t)(int32_t)(int16_t)u.vi[IS(i)]; EachLane(u, i, [v](const Vec&, int) { return v; }); }
VU_FN(mtir) { SetVI(u, IT(i), u.vf[FS(i)].w[FSF(i)]); }
VU_FN(mfp) { const uint32_t v = u.p; EachLane(u, i, [v](const Vec&, int) { return v; }); }

// --- memory: addresses count 16 bytes each and wrap around ---
// VU0 finds VU1's registers at 0x4000: 32 vector ones, then the whole-number and control ones.
static inline uint32_t* OtherRegister(Unit& u, uint32_t at)
{
    const uint32_t n = at >> 4 & 31;
    if (!(at & 0x200))
        return u.other->vf[n].w;
    Unit& o = *u.other;
    uint32_t* const control[16] = {&o.status, &o.mac, &o.clip, nullptr, &o.r, &o.i, &o.q, &o.p};
    return n < 16 ? &o.vi[n] : control[n - 16];
}
static inline void ReadMem(Unit& u, uint32_t quad, uint32_t out[4])
{
    const uint32_t at = quad << 4 & 0xFFFF;
    if (u.other && (at & 0x4000))
    {
        const uint32_t* from = OtherRegister(u, at);
        for (int n = 0; n < 4; n++)
            out[n] = from && (n == 0 || !(at & 0x200)) ? from[n] : 0;
        return;
    }
    __builtin_memcpy(out, u.mem + (at & u.mem_mask), 16);
}
static inline uint32_t AsOneToTwo(uint32_t v) { return (v & 0x7FFFFF) | 0x3F800000; } // (register R: 23 bits)
// One of the whole-number or control registers. Each keeps only the bits it has, and register 0 none.
static inline void WriteOtherSingle(Unit& o, uint32_t n, uint32_t v)
{
    if (n < 16)
    {
        if (n)
            o.vi[n] = v & 0xFFFF;
        return;
    }
    switch (n)
    {
    case STATUS: o.status = v & 0xFFF; break;
    case MAC: o.mac = v & 0xFFFF; break;
    case CLIP: o.clip = o.clip_new = v & 0xFFFFFF; break;
    case R: o.r = AsOneToTwo(v); break;
    case I: o.i = v; break;
    case Q: o.q = v; break;
    case P: o.p = v; break;
    default: break; // no register, or none that can be written here
    }
}
static inline void WriteMem(Unit& u, uint32_t quad, uint32_t i, const uint32_t v[4])
{
    const uint32_t at = quad << 4 & 0xFFFF, reg = at >> 4 & 31;
    const bool outside = u.other && (at & 0x4000);
    if (outside && (at & 0x200)) // (the registers repeat up to 0x7FFF: only these bits say which one it is)
    {
        if (Lane(i, 0))
            WriteOtherSingle(*u.other, reg, v[0]);
        return;
    }
    if (outside && reg == 0) // vf0 never changes
        return;
    for (int n = 0; n < 4; n++)
        if (Lane(i, n))
        {
            if (outside)
                u.other->vf[reg].w[n] = v[n];
            else
                __builtin_memcpy(u.mem + (at & u.mem_mask) + n * 4, &v[n], 4);
        }
}
static inline void LoadVf(Unit& u, uint32_t i, uint32_t quad)
{
    uint32_t v[4];
    ReadMem(u, quad, v);
    for (int n = 0; n < 4 && FT(i); n++)
        if (Lane(i, n))
            u.vf[FT(i)].w[n] = v[n];
}
VU_FN(lq) { LoadVf(u, i, u.vi[IS(i)] + Imm11(i)); }
VU_FN(sq) { WriteMem(u, u.vi[IT(i)] + Imm11(i), i, u.vf[FS(i)].w); }
VU_FN(lqd) { SetVI(u, IS(i), u.vi[IS(i)] - 1); LoadVf(u, i, u.vi[IS(i)]); }
VU_FN(lqi) { LoadVf(u, i, u.vi[IS(i)]); SetVI(u, IS(i), u.vi[IS(i)] + 1); }
VU_FN(sqd) { SetVI(u, IT(i), u.vi[IT(i)] - 1); WriteMem(u, u.vi[IT(i)], i, u.vf[FS(i)].w); }
VU_FN(sqi) { WriteMem(u, u.vi[IT(i)], i, u.vf[FS(i)].w); SetVI(u, IT(i), u.vi[IT(i)] + 1); }
// (a load into a whole-number register makes the branch after it wait instead of seeing the old value)
static inline void LoadVi(Unit& u, uint32_t i, uint32_t quad)
{
    uint32_t v[4];
    ReadMem(u, quad, v);
    for (int n = 0; n < 4 && IT(i); n++)
        if (Lane(i, n))
            u.vi[IT(i)] = v[n] & 0xFFFF;
}
static inline void StoreVi(Unit& u, uint32_t i, uint32_t quad)
{
    const Vec v = All(u.vi[IT(i)]);
    WriteMem(u, quad, i, v.w);
}
VU_FN(ilw) { LoadVi(u, i, u.vi[IS(i)] + Imm11(i)); }
VU_FN(ilwr) { LoadVi(u, i, u.vi[IS(i)]); }
VU_FN(isw) { StoreVi(u, i, u.vi[IS(i)] + Imm11(i)); }
VU_FN(iswr) { StoreVi(u, i, u.vi[IS(i)]); }

// --- the random number register: 23 bits that move up, the new lowest one from bits 4 and 22 ---
VU_FN(rinit) { u.r = AsOneToTwo(u.vf[FS(i)].w[FSF(i)]); }
VU_FN(rxor) { u.r = AsOneToTwo(u.r ^ u.vf[FS(i)].w[FSF(i)]); }
VU_FN(rget) { const uint32_t v = u.r; EachLane(u, i, [v](const Vec&, int) { return v; }); }
VU_FN(rnext) { u.r = AsOneToTwo(u.r << 1 | ((u.r >> 4 ^ u.r >> 22) & 1)); op_rget(u, i); }

// --- reading and setting the flags ---
VU_FN(fsand) { if (IT(i)) u.vi[IT(i)] = u.status & Imm12(i); }
VU_FN(fseq) { if (IT(i)) u.vi[IT(i)] = u.status == Imm12(i); }
VU_FN(fsor) { if (IT(i)) u.vi[IT(i)] = u.status | Imm12(i); }
VU_FN(fsset) { u.status_set = Imm12(i) & 0xFC0; }
VU_FN(fmand) { if (IT(i)) u.vi[IT(i)] = u.mac & u.vi[IS(i)]; }
VU_FN(fmeq) { if (IT(i)) u.vi[IT(i)] = u.mac == u.vi[IS(i)]; }
VU_FN(fmor) { if (IT(i)) u.vi[IT(i)] = u.mac | u.vi[IS(i)]; }
VU_FN(fcand) { u.vi[1] = (u.clip & i & 0xFFFFFF) != 0; }
VU_FN(fceq) { u.vi[1] = u.clip == (i & 0xFFFFFF); }
VU_FN(fcor) { u.vi[1] = ((u.clip | i) & 0xFFFFFF) == 0xFFFFFF; }
VU_FN(fcset) { u.clip_new = i & 0xFFFFFF; }
VU_FN(fcget) { if (IT(i)) u.vi[IT(i)] = u.clip & 0xFFF; }

// --- branches: the pair after them always runs ---
static inline void Go(Unit& u, uint32_t to)
{
    if (u.branch == 1) // in the delay slot of another: one pair at the first target, then this one
        u.next_target = to & u.code_mask, u.again = true;
    else
        u.branch = 2, u.target = to & u.code_mask;
}
static inline int32_t Seen(const Unit& u, uint32_t n) { return (int16_t)(u.old_left > 0 && u.old_reg == n ? u.old_value : u.vi[n]); }
static inline uint32_t Near(const Unit& u, uint32_t i) { return u.pc + Imm11(i) * 8; }
static inline void LinkVi(Unit& u, uint32_t i)
{
    if (IT(i))
        u.vi[IT(i)] = ((u.branch == 1 ? u.target : u.pc) + 8) / 8 & 0xFFFF;
}
VU_FN(b) { Go(u, Near(u, i)); }
VU_FN(bal) { LinkVi(u, i), Go(u, Near(u, i)); }
VU_FN(jr) { Go(u, u.vi[IS(i)] * 8); }
VU_FN(jalr) { const uint32_t to = u.vi[IS(i)] * 8; LinkVi(u, i), Go(u, to); }
VU_FN(ibeq) { if (Seen(u, IT(i)) == Seen(u, IS(i))) Go(u, Near(u, i)); }
VU_FN(ibne) { if (Seen(u, IT(i)) != Seen(u, IS(i))) Go(u, Near(u, i)); }
VU_FN(ibltz) { if (Seen(u, IS(i)) < 0) Go(u, Near(u, i)); }
VU_FN(ibgtz) { if (Seen(u, IS(i)) > 0) Go(u, Near(u, i)); }
VU_FN(iblez) { if (Seen(u, IS(i)) <= 0) Go(u, Near(u, i)); }
VU_FN(ibgez) { if (Seen(u, IS(i)) >= 0) Go(u, Near(u, i)); }

// --- the way to the graphics chip and back from the data unit (VU1) ---
VU_FN(xgkick) { if (u.kick) u.kick(u, (u.vi[IS(i)] & 0x3FF) << 4); }
VU_FN(xtop) { SetVI(u, IT(i), u.top & 0x3FF); }
VU_FN(xitop) { SetVI(u, IT(i), u.itop & 0x3FF); }

// --- the elementary function unit (VU1): its result goes to P many cycles later ---
// Power series on the unit's own adder and multiplier, in this order; the order decides the last bits,
// and what comes out when a power is too big.
static inline uint32_t EAdd(uint32_t a, uint32_t b) { return ee::FAdd(a, b).v; }
static inline uint32_t EMul(uint32_t a, uint32_t b) { return ee::FMul(a, b).v; }
static inline uint32_t EDiv(uint32_t a, uint32_t b) { return ee::FDiv(a, b).v; }
inline constexpr uint32_t ONE = 0x3F800000;
static inline uint32_t SumOfSquares(const Vec& a) { return EAdd(EAdd(EMul(a.w[0], a.w[0]), EMul(a.w[1], a.w[1])), EMul(a.w[2], a.w[2])); }
VU_FN(esadd) { u.p_new = SumOfSquares(u.vf[FS(i)]); }
VU_FN(ersadd) { u.p_new = EDiv(ONE, SumOfSquares(u.vf[FS(i)])); }
VU_FN(eleng) { u.p_new = ee::FSqrt(SumOfSquares(u.vf[FS(i)])).v; }
VU_FN(erleng) { u.p_new = ee::FRsqrt(ONE, SumOfSquares(u.vf[FS(i)])).v; }
VU_FN(esum) { const Vec& a = u.vf[FS(i)]; u.p_new = EAdd(EAdd(EAdd(a.w[0], a.w[1]), a.w[2]), a.w[3]); }
VU_FN(ercpr) { u.p_new = EDiv(ONE, u.vf[FS(i)].w[FSF(i)]); }
VU_FN(esqrt) { u.p_new = ee::FSqrt(u.vf[FS(i)].w[FSF(i)]).v; }
VU_FN(ersqrt) { u.p_new = ee::FRsqrt(ONE, u.vf[FS(i)].w[FSF(i)]).v; }
VU_FN(waitp) { (void)u; }
// x * c0 + x^3 * c1 + x^5 * c2 ..., with `extra` added just before the last term. This order, and the
// coefficients of the arc tangent below, are the ones that give all recorded results of the console
// (vu/lower/efu); the published coefficients differ from them by one unit in the fourth and in pi / 4.
// Other coefficients one unit away fit the 16 recorded values as well.
template <int N> static inline uint32_t OddPowers(uint32_t x, const uint32_t (&c)[N], uint32_t extra)
{
    const uint32_t square = EMul(x, x);
    uint32_t power = x, sum = EMul(x, c[0]);
    for (int n = 1; n < N; n++)
    {
        power = EMul(power, square);
        if (n == N - 1)
            sum = EAdd(sum, extra);
        sum = EAdd(sum, EMul(power, c[n]));
    }
    return sum;
}
static inline uint32_t ArcTangent(uint32_t a, uint32_t b) // of a / b, by way of (a - b) / (a + b)
{
    constexpr uint32_t c[8] = {0x3F7FFFF5, 0xBEAAA61C, 0x3E4C40A6, 0xBE0E6C62, 0x3DC577DF, 0xBD6501C4, 0x3CB31652, 0xBB84D7E7};
    return OddPowers(EDiv(ee::FSub(a, b).v, EAdd(a, b)), c, 0x3F490FDA);
}
VU_FN(eatan) { u.p_new = ArcTangent(u.vf[FS(i)].w[FSF(i)], ONE); }
VU_FN(eatanxy) { u.p_new = ArcTangent(u.vf[FS(i)].w[1], u.vf[FS(i)].w[0]); }
VU_FN(eatanxz) { u.p_new = ArcTangent(u.vf[FS(i)].w[2], u.vf[FS(i)].w[0]); }
VU_FN(esin)
{
    constexpr uint32_t c[5] = {ONE, 0xBE2AAAA4, 0x3C08873E, 0xB94FB21F, 0x362E9C14};
    u.p_new = OddPowers(u.vf[FS(i)].w[FSF(i)], c, 0);
}
VU_FN(eexp) // e to the power of -x
{
    constexpr uint32_t c[6] = {0x3E7FFFA8, 0x3D0007F4, 0x3B29D3FF, 0x3933E553, 0x36B63510, 0x353961AC};
    const uint32_t x = u.vf[FS(i)].w[FSF(i)];
    uint32_t power = x, sum = EMul(x, c[0]);
    for (int n = 1; n < 6; n++)
    {
        power = EMul(power, x);
        if (n == 5)
            sum = EAdd(sum, ONE);
        sum = EAdd(sum, EMul(power, c[n]));
    }
    sum = EMul(sum, sum);
    u.p_new = EDiv(ONE, EMul(sum, sum));
}

#undef VU_FIXED
#undef VU_PICK
#undef VU_CALC
#undef VU_FN
} // namespace vu
