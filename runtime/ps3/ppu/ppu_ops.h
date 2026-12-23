// SPDX-License-Identifier: GPL-3.0-or-later
// ppu_ops.h: what each instruction of the PlayStation 3's main processor (PPU) does.
//
// One function per instruction of ppu_isa.inc, given the thread's state and the instruction word.
// Translated code calls them with a word the compiler knows, so that taking the fields apart costs
// nothing and only the work is left; the interpreter calls the same ones. A game therefore can't
// behave differently because a piece of it had to be interpreted.
//
// Written from the public PowerPC User Instruction Set Architecture 2.02 and the AltiVec Programming
// Environments Manual. tools/ps3_test compares them with QEMU's PowerPC, which runs as a program of
// its own and is no part of this one. What QEMU can't settle is marked "unsettled": the estimates
// (fres, frsqrte, vrefp, vrsqrtefp, vexptefp, vlogefp give the full-precision result; the Cell's come
// from tables nobody has measured for us) and lvlx to stvrxl, which only the Cell has.
#pragma once

#include "ppu_state.h"

#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>

#define PPU_OP static inline __attribute__((always_inline)) void

namespace ps3
{
// ---------------------------------------------------------------- the parts of an instruction word
// (named as in the manuals; bit 0 is the leftmost)
constexpr uint32_t Bits(uint32_t i, int first, int last) { return (i >> (31 - last)) & ((2u << (last - first)) - 1); }
constexpr uint32_t RT(uint32_t i) { return Bits(i, 6, 10); } // also RS, FRT, VT
constexpr uint32_t RA(uint32_t i) { return Bits(i, 11, 15); }
constexpr uint32_t RB(uint32_t i) { return Bits(i, 16, 20); }
constexpr uint32_t RC(uint32_t i) { return Bits(i, 21, 25); } // FRC, VC
constexpr int64_t SI(uint32_t i) { return int16_t(i); }
constexpr uint64_t UI(uint32_t i) { return i & 0xFFFF; }
constexpr uint32_t SH6(uint32_t i) { return Bits(i, 16, 20) | (i & 2) << 4; }
constexpr uint32_t MB6(uint32_t i) { return Bits(i, 21, 25) | (i & 0x20); }

// ones from bit `from` to bit `to` of 64, around the end when from > to
constexpr uint64_t Mask64(uint32_t from, uint32_t to)
{
    const uint64_t a = ~0ull >> from, b = ~0ull << (63 - to);
    return from <= to ? a & b : a | b;
}

// ---------------------------------------------------------------- memory
// Addresses are 32 bits: a PS3 program lives below 4 GiB.
template <typename T> inline T Swap(T v)
{
    if constexpr (sizeof v == 2) return T(__builtin_bswap16(uint16_t(v)));
    else if constexpr (sizeof v == 4) return T(__builtin_bswap32(uint32_t(v)));
    else if constexpr (sizeof v == 8) return T(__builtin_bswap64(uint64_t(v)));
    else return v;
}
template <typename T> inline T Load(const Ppu& c, uint64_t address)
{
    T v;
    std::memcpy(&v, c.memory + uint32_t(address), sizeof v);
    return Swap(v);
}
template <typename T> inline void Store(Ppu& c, uint64_t address, T v)
{
    v = Swap(v);
    std::memcpy(c.memory + uint32_t(address), &v, sizeof v);
}
inline Vec LoadVec(const Ppu& c, uint64_t address)
{
    Vec v;
    v.d[1] = Load<uint64_t>(c, address);
    v.d[0] = Load<uint64_t>(c, address + 8);
    return v;
}
inline void StoreVec(Ppu& c, uint64_t address, const Vec& v)
{
    Store<uint64_t>(c, address, v.d[1]);
    Store<uint64_t>(c, address + 8, v.d[0]);
}
inline uint64_t OrZero(const Ppu& c, uint32_t n) { return n ? c.r[n] : 0; }
inline uint64_t AddressD(const Ppu& c, uint32_t i) { return OrZero(c, RA(i)) + uint64_t(SI(i)); }
inline uint64_t AddressDS(const Ppu& c, uint32_t i) { return OrZero(c, RA(i)) + uint64_t(SI(i) & ~3); }
inline uint64_t AddressX(const Ppu& c, uint32_t i) { return OrZero(c, RA(i)) + c.r[RB(i)]; }

// ---------------------------------------------------------------- flags
inline void Compare(Ppu& c, uint32_t field, bool less, bool greater)
{
    c.cr[field] = uint8_t((less ? kLess : greater ? kGreater : kEqual) | c.xer_so);
}
inline void Record(Ppu& c, uint64_t v) { Compare(c, 0, int64_t(v) < 0, int64_t(v) > 0); }
inline void Result(Ppu& c, uint32_t i, uint32_t reg, uint64_t v)
{
    c.r[reg] = v;
    if (i & 1) Record(c, v);
}
// XO form: the target, the overflow flag if the instruction asks for it, then CR0 (which shows it)
inline void ResultO(Ppu& c, uint32_t i, uint64_t v, bool overflow)
{
    if (i & 0x400)
    {
        c.xer_ov = overflow;
        c.xer_so |= uint8_t(overflow);
    }
    Result(c, i, RT(i), v);
}
// a + b + carry, all 64 bits; sets the carry flag
inline void AddCarrying(Ppu& c, uint32_t i, uint64_t a, uint64_t b, uint32_t carry)
{
    const unsigned __int128 wide = (unsigned __int128)a + b + carry;
    const uint64_t v = uint64_t(wide);
    c.xer_ca = uint8_t(wide >> 64);
    ResultO(c, i, v, ((a ^ v) & (b ^ v)) >> 63);
}
inline uint32_t ReadCr(const Ppu& c)
{
    uint32_t v = 0;
    for (int k = 0; k < 8; k++) v = v << 4 | c.cr[k];
    return v;
}
inline bool CrBit(const Ppu& c, uint32_t bit) { return c.cr[bit >> 2] >> (3 - (bit & 3)) & 1; }
inline void SetCrBit(Ppu& c, uint32_t bit, bool v)
{
    const uint8_t m = uint8_t(8 >> (bit & 3));
    c.cr[bit >> 2] = uint8_t(v ? c.cr[bit >> 2] | m : c.cr[bit >> 2] & ~m);
}

// ---------------------------------------------------------------- whole numbers
PPU_OP op_addi(Ppu& c, uint32_t i) { c.r[RT(i)] = OrZero(c, RA(i)) + uint64_t(SI(i)); }
PPU_OP op_addis(Ppu& c, uint32_t i) { c.r[RT(i)] = OrZero(c, RA(i)) + uint64_t(SI(i) * 65536); }
PPU_OP op_mulli(Ppu& c, uint32_t i) { c.r[RT(i)] = c.r[RA(i)] * uint64_t(SI(i)); }
// (these three have no overflow or record bit: the number fills the word)
PPU_OP op_subfic(Ppu& c, uint32_t i) { AddCarrying(c, i & ~0x401u, ~c.r[RA(i)], uint64_t(SI(i)), 1); }
PPU_OP op_addic(Ppu& c, uint32_t i) { AddCarrying(c, i & ~0x401u, c.r[RA(i)], uint64_t(SI(i)), 0); }
PPU_OP op_addic_rc(Ppu& c, uint32_t i) { AddCarrying(c, (i & ~0x401u) | 1, c.r[RA(i)], uint64_t(SI(i)), 0); }
PPU_OP op_ori(Ppu& c, uint32_t i) { c.r[RA(i)] = c.r[RT(i)] | UI(i); }
PPU_OP op_oris(Ppu& c, uint32_t i) { c.r[RA(i)] = c.r[RT(i)] | UI(i) << 16; }
PPU_OP op_xori(Ppu& c, uint32_t i) { c.r[RA(i)] = c.r[RT(i)] ^ UI(i); }
PPU_OP op_xoris(Ppu& c, uint32_t i) { c.r[RA(i)] = c.r[RT(i)] ^ UI(i) << 16; }
PPU_OP op_andi_rc(Ppu& c, uint32_t i) { Result(c, 1, RA(i), c.r[RT(i)] & UI(i)); }
PPU_OP op_andis_rc(Ppu& c, uint32_t i) { Result(c, 1, RA(i), c.r[RT(i)] & UI(i) << 16); }

template <typename T> inline void CompareAs(Ppu& c, uint32_t i, T a, T b) { Compare(c, RT(i) >> 2, a < b, a > b); }
// (bit 10, the last of RT, chooses 64 bits)
PPU_OP op_cmpi(Ppu& c, uint32_t i)
{
    if (RT(i) & 1) CompareAs<int64_t>(c, i, int64_t(c.r[RA(i)]), SI(i));
    else CompareAs<int32_t>(c, i, int32_t(c.r[RA(i)]), int32_t(SI(i)));
}
PPU_OP op_cmpli(Ppu& c, uint32_t i)
{
    if (RT(i) & 1) CompareAs<uint64_t>(c, i, c.r[RA(i)], UI(i));
    else CompareAs<uint32_t>(c, i, uint32_t(c.r[RA(i)]), uint32_t(UI(i)));
}
PPU_OP op_cmp(Ppu& c, uint32_t i)
{
    if (RT(i) & 1) CompareAs<int64_t>(c, i, int64_t(c.r[RA(i)]), int64_t(c.r[RB(i)]));
    else CompareAs<int32_t>(c, i, int32_t(c.r[RA(i)]), int32_t(c.r[RB(i)]));
}
PPU_OP op_cmpl(Ppu& c, uint32_t i)
{
    if (RT(i) & 1) CompareAs<uint64_t>(c, i, c.r[RA(i)], c.r[RB(i)]);
    else CompareAs<uint32_t>(c, i, uint32_t(c.r[RA(i)]), uint32_t(c.r[RB(i)]));
}

// Turning a 32-bit number works on two copies of it side by side, which is what the upper half of the
// result shows when the mask reaches around the end.
inline uint64_t Turn32(uint64_t v, uint32_t n)
{
    const uint32_t w = std::rotl(uint32_t(v), int(n & 31));
    return uint64_t(w) << 32 | w;
}
constexpr uint64_t Mask32(uint32_t i) { return Mask64(RC(i) + 32, Bits(i, 26, 30) + 32); }
PPU_OP op_rlwinm(Ppu& c, uint32_t i) { Result(c, i, RA(i), Turn32(c.r[RT(i)], RB(i)) & Mask32(i)); }
PPU_OP op_rlwnm(Ppu& c, uint32_t i) { Result(c, i, RA(i), Turn32(c.r[RT(i)], uint32_t(c.r[RB(i)])) & Mask32(i)); }
PPU_OP op_rlwimi(Ppu& c, uint32_t i) { Result(c, i, RA(i), (Turn32(c.r[RT(i)], RB(i)) & Mask32(i)) | (c.r[RA(i)] & ~Mask32(i))); }
inline uint64_t Turn64(Ppu& c, uint32_t i, uint64_t n) { return std::rotl(c.r[RT(i)], int(n & 63)); }
PPU_OP op_rldicl(Ppu& c, uint32_t i) { Result(c, i, RA(i), Turn64(c, i, SH6(i)) & Mask64(MB6(i), 63)); }
PPU_OP op_rldicr(Ppu& c, uint32_t i) { Result(c, i, RA(i), Turn64(c, i, SH6(i)) & Mask64(0, MB6(i))); }
PPU_OP op_rldic(Ppu& c, uint32_t i) { Result(c, i, RA(i), Turn64(c, i, SH6(i)) & Mask64(MB6(i), 63 - SH6(i))); }
PPU_OP op_rldimi(Ppu& c, uint32_t i)
{
    const uint64_t m = Mask64(MB6(i), 63 - SH6(i));
    Result(c, i, RA(i), (Turn64(c, i, SH6(i)) & m) | (c.r[RA(i)] & ~m));
}
PPU_OP op_rldcl(Ppu& c, uint32_t i) { Result(c, i, RA(i), Turn64(c, i, c.r[RB(i)]) & Mask64(MB6(i), 63)); }
PPU_OP op_rldcr(Ppu& c, uint32_t i) { Result(c, i, RA(i), Turn64(c, i, c.r[RB(i)]) & Mask64(0, MB6(i))); }

PPU_OP op_add(Ppu& c, uint32_t i)
{
    const uint64_t a = c.r[RA(i)], b = c.r[RB(i)], v = a + b;
    ResultO(c, i, v, ((a ^ v) & (b ^ v)) >> 63);
}
PPU_OP op_subf(Ppu& c, uint32_t i)
{
    const uint64_t a = c.r[RA(i)], b = c.r[RB(i)], v = b - a;
    ResultO(c, i, v, ((a ^ b) & (b ^ v)) >> 63);
}
PPU_OP op_neg(Ppu& c, uint32_t i)
{
    const uint64_t a = c.r[RA(i)];
    ResultO(c, i, 0 - a, a == 1ull << 63);
}
PPU_OP op_addc(Ppu& c, uint32_t i) { AddCarrying(c, i, c.r[RA(i)], c.r[RB(i)], 0); }
PPU_OP op_adde(Ppu& c, uint32_t i) { AddCarrying(c, i, c.r[RA(i)], c.r[RB(i)], c.xer_ca); }
PPU_OP op_addze(Ppu& c, uint32_t i) { AddCarrying(c, i, c.r[RA(i)], 0, c.xer_ca); }
PPU_OP op_addme(Ppu& c, uint32_t i) { AddCarrying(c, i, c.r[RA(i)], ~0ull, c.xer_ca); }
PPU_OP op_subfc(Ppu& c, uint32_t i) { AddCarrying(c, i, ~c.r[RA(i)], c.r[RB(i)], 1); }
PPU_OP op_subfe(Ppu& c, uint32_t i) { AddCarrying(c, i, ~c.r[RA(i)], c.r[RB(i)], c.xer_ca); }
PPU_OP op_subfze(Ppu& c, uint32_t i) { AddCarrying(c, i, ~c.r[RA(i)], 0, c.xer_ca); }
PPU_OP op_subfme(Ppu& c, uint32_t i) { AddCarrying(c, i, ~c.r[RA(i)], ~0ull, c.xer_ca); }
PPU_OP op_mullw(Ppu& c, uint32_t i)
{
    const int64_t v = int64_t(int32_t(c.r[RA(i)])) * int32_t(c.r[RB(i)]);
    ResultO(c, i, uint64_t(v), v != int32_t(v));
}
PPU_OP op_mulld(Ppu& c, uint32_t i)
{
    const __int128 v = (__int128)int64_t(c.r[RA(i)]) * int64_t(c.r[RB(i)]);
    ResultO(c, i, uint64_t(v), v != int64_t(v));
}
PPU_OP op_mulhw(Ppu& c, uint32_t i) { Result(c, i, RT(i), uint32_t((int64_t(int32_t(c.r[RA(i)])) * int32_t(c.r[RB(i)])) >> 32)); }
PPU_OP op_mulhwu(Ppu& c, uint32_t i) { Result(c, i, RT(i), (uint64_t(uint32_t(c.r[RA(i)])) * uint32_t(c.r[RB(i)])) >> 32); }
PPU_OP op_mulhd(Ppu& c, uint32_t i) { Result(c, i, RT(i), uint64_t(((__int128)int64_t(c.r[RA(i)]) * int64_t(c.r[RB(i)])) >> 64)); }
PPU_OP op_mulhdu(Ppu& c, uint32_t i) { Result(c, i, RT(i), uint64_t(((unsigned __int128)c.r[RA(i)] * c.r[RB(i)]) >> 64)); }
// Dividing by zero, or the one signed case whose result doesn't fit, leaves the result open; 0 here
template <typename T> inline void Divide(Ppu& c, uint32_t i)
{
    const T a = T(c.r[RA(i)]), b = T(c.r[RB(i)]);
    const bool bad = b == 0 || (std::is_signed_v<T> && b == T(-1) && a == std::numeric_limits<T>::min());
    const T v = bad ? T(0) : T(a / b);
    ResultO(c, i, sizeof(T) == 4 ? uint64_t(uint32_t(v)) : uint64_t(v), bad);
}
PPU_OP op_divw(Ppu& c, uint32_t i) { Divide<int32_t>(c, i); }
PPU_OP op_divwu(Ppu& c, uint32_t i) { Divide<uint32_t>(c, i); }
PPU_OP op_divd(Ppu& c, uint32_t i) { Divide<int64_t>(c, i); }
PPU_OP op_divdu(Ppu& c, uint32_t i) { Divide<uint64_t>(c, i); }

PPU_OP op_and_(Ppu& c, uint32_t i) { Result(c, i, RA(i), c.r[RT(i)] & c.r[RB(i)]); }
PPU_OP op_andc(Ppu& c, uint32_t i) { Result(c, i, RA(i), c.r[RT(i)] & ~c.r[RB(i)]); }
PPU_OP op_or_(Ppu& c, uint32_t i) { Result(c, i, RA(i), c.r[RT(i)] | c.r[RB(i)]); }
PPU_OP op_orc(Ppu& c, uint32_t i) { Result(c, i, RA(i), c.r[RT(i)] | ~c.r[RB(i)]); }
PPU_OP op_xor_(Ppu& c, uint32_t i) { Result(c, i, RA(i), c.r[RT(i)] ^ c.r[RB(i)]); }
PPU_OP op_nand(Ppu& c, uint32_t i) { Result(c, i, RA(i), ~(c.r[RT(i)] & c.r[RB(i)])); }
PPU_OP op_nor(Ppu& c, uint32_t i) { Result(c, i, RA(i), ~(c.r[RT(i)] | c.r[RB(i)])); }
PPU_OP op_eqv(Ppu& c, uint32_t i) { Result(c, i, RA(i), ~(c.r[RT(i)] ^ c.r[RB(i)])); }
PPU_OP op_extsb(Ppu& c, uint32_t i) { Result(c, i, RA(i), uint64_t(int64_t(int8_t(c.r[RT(i)])))); }
PPU_OP op_extsh(Ppu& c, uint32_t i) { Result(c, i, RA(i), uint64_t(int64_t(int16_t(c.r[RT(i)])))); }
PPU_OP op_extsw(Ppu& c, uint32_t i) { Result(c, i, RA(i), uint64_t(int64_t(int32_t(c.r[RT(i)])))); }
PPU_OP op_cntlzw(Ppu& c, uint32_t i) { Result(c, i, RA(i), uint64_t(std::countl_zero(uint32_t(c.r[RT(i)])))); }
PPU_OP op_cntlzd(Ppu& c, uint32_t i) { Result(c, i, RA(i), uint64_t(std::countl_zero(c.r[RT(i)]))); }

// Shift counts have one bit more than needed: a count at or past the width gives 0, or only the sign
PPU_OP op_slw(Ppu& c, uint32_t i)
{
    const uint32_t n = c.r[RB(i)] & 63;
    Result(c, i, RA(i), n < 32 ? uint32_t(c.r[RT(i)]) << n : 0);
}
PPU_OP op_srw(Ppu& c, uint32_t i)
{
    const uint32_t n = c.r[RB(i)] & 63;
    Result(c, i, RA(i), n < 32 ? uint32_t(c.r[RT(i)]) >> n : 0);
}
PPU_OP op_sld(Ppu& c, uint32_t i)
{
    const uint32_t n = c.r[RB(i)] & 127;
    Result(c, i, RA(i), n < 64 ? c.r[RT(i)] << n : 0);
}
PPU_OP op_srd(Ppu& c, uint32_t i)
{
    const uint32_t n = c.r[RB(i)] & 127;
    Result(c, i, RA(i), n < 64 ? c.r[RT(i)] >> n : 0);
}
// Keeping the sign; the carry flag says whether a negative number lost ones (for rounding towards 0)
template <typename T> inline void ShiftSigned(Ppu& c, uint32_t i, uint32_t n)
{
    using U = std::make_unsigned_t<T>;
    const T s = T(c.r[RT(i)]);
    const uint32_t last = sizeof(T) * 8 - 1;
    const T v = T(s >> (n > last ? last : n));
    c.xer_ca = s < 0 && (n > last || U(U(v) << n) != U(s));
    Result(c, i, RA(i), uint64_t(int64_t(v)));
}
PPU_OP op_sraw(Ppu& c, uint32_t i) { ShiftSigned<int32_t>(c, i, c.r[RB(i)] & 63); }
PPU_OP op_srawi(Ppu& c, uint32_t i) { ShiftSigned<int32_t>(c, i, RB(i)); }
PPU_OP op_srad(Ppu& c, uint32_t i) { ShiftSigned<int64_t>(c, i, c.r[RB(i)] & 127); }
PPU_OP op_sradi(Ppu& c, uint32_t i) { ShiftSigned<int64_t>(c, i, SH6(i)); }

// ---------------------------------------------------------------- condition register, special registers
template <typename F> inline void CrLogic(Ppu& c, uint32_t i, F f) { SetCrBit(c, RT(i), f(CrBit(c, RA(i)), CrBit(c, RB(i)))); }
PPU_OP op_crand(Ppu& c, uint32_t i) { CrLogic(c, i, [](bool a, bool b) { return a && b; }); }
PPU_OP op_crandc(Ppu& c, uint32_t i) { CrLogic(c, i, [](bool a, bool b) { return a && !b; }); }
PPU_OP op_cror(Ppu& c, uint32_t i) { CrLogic(c, i, [](bool a, bool b) { return a || b; }); }
PPU_OP op_crorc(Ppu& c, uint32_t i) { CrLogic(c, i, [](bool a, bool b) { return a || !b; }); }
PPU_OP op_crxor(Ppu& c, uint32_t i) { CrLogic(c, i, [](bool a, bool b) { return a != b; }); }
PPU_OP op_crnand(Ppu& c, uint32_t i) { CrLogic(c, i, [](bool a, bool b) { return !(a && b); }); }
PPU_OP op_crnor(Ppu& c, uint32_t i) { CrLogic(c, i, [](bool a, bool b) { return !(a || b); }); }
PPU_OP op_creqv(Ppu& c, uint32_t i) { CrLogic(c, i, [](bool a, bool b) { return a == b; }); }
PPU_OP op_mcrf(Ppu& c, uint32_t i) { c.cr[RT(i) >> 2] = c.cr[RA(i) >> 2]; }
PPU_OP op_mfcr(Ppu& c, uint32_t i) { c.r[RT(i)] = ReadCr(c); }
PPU_OP op_mtcrf(Ppu& c, uint32_t i)
{
    for (int k = 0; k < 8; k++)
        if (i >> (19 - k) & 1) c.cr[k] = uint8_t(c.r[RT(i)] >> (28 - 4 * k) & 15);
}

// The console's clock ticks 79,800,000 times a second. Here it follows the PC's; the console's system
// (a later stage) puts its own clock, which can be paused, in this place.
inline uint64_t (*g_timebase)() = [] {
    const auto ns = std::chrono::steady_clock::now().time_since_epoch() / std::chrono::nanoseconds(1);
    return uint64_t(ns / 10000 * 798 + ns % 10000 * 798 / 10000);
};
constexpr uint32_t kSprXer = 1, kSprLr = 8, kSprCtr = 9, kSprVrsave = 256, kSprTimebase = 268, kSprTimebaseUpper = 269;
constexpr uint32_t SprOf(uint32_t i) { return RA(i) | RB(i) << 5; }
inline void ReadTimebase(Ppu& c, uint32_t i) { c.r[RT(i)] = SprOf(i) == kSprTimebaseUpper ? g_timebase() >> 32 : g_timebase(); }
constexpr bool IsReadingTime(uint32_t i) // mftb, or mfspr from the same registers
{
    const uint32_t x = i >> 1 & 1023;
    return i >> 26 == 31 && (x == 371 || (x == 339 && (SprOf(i) == kSprTimebase || SprOf(i) == kSprTimebaseUpper)));
}
PPU_OP op_mftb(Ppu& c, uint32_t i) { ReadTimebase(c, i); }
PPU_OP op_mfspr(Ppu& c, uint32_t i)
{
    switch (SprOf(i))
    {
    case kSprXer: c.r[RT(i)] = uint32_t(c.xer_so) << 31 | uint32_t(c.xer_ov) << 30 | uint32_t(c.xer_ca) << 29 | c.xer_count; break;
    case kSprLr: c.r[RT(i)] = c.lr; break;
    case kSprCtr: c.r[RT(i)] = c.ctr; break;
    case kSprVrsave: c.r[RT(i)] = c.vrsave; break;
    case kSprTimebase:
    case kSprTimebaseUpper: ReadTimebase(c, i); break;
    default: c.r[RT(i)] = 0; break; // the others belong to the system; programs don't read them
    }
}
PPU_OP op_mtspr(Ppu& c, uint32_t i)
{
    const uint64_t v = c.r[RT(i)];
    switch (SprOf(i))
    {
    case kSprXer:
        c.xer_so = v >> 31 & 1;
        c.xer_ov = v >> 30 & 1;
        c.xer_ca = v >> 29 & 1;
        c.xer_count = v & 127;
        break;
    case kSprLr: c.lr = v; break;
    case kSprCtr: c.ctr = v; break;
    case kSprVrsave: c.vrsave = uint32_t(v); break;
    default: break;
    }
}

// ---------------------------------------------------------------- loads and stores
// name, what is moved, how the address is made; the _U ones ("with update") write the address back
#define PPU_LOAD(name, T, address) \
    PPU_OP op_##name(Ppu& c, uint32_t i) { c.r[RT(i)] = uint64_t(Load<T>(c, address(c, i))); }
#define PPU_LOAD_U(name, T, address) \
    PPU_OP op_##name(Ppu& c, uint32_t i) \
    { \
        const uint64_t ea = address(c, i); \
        const uint64_t v = uint64_t(Load<T>(c, ea)); \
        c.r[RA(i)] = ea; \
        c.r[RT(i)] = v; \
    }
#define PPU_STORE(name, T, address) \
    PPU_OP op_##name(Ppu& c, uint32_t i) { Store<T>(c, address(c, i), T(c.r[RT(i)])); }
#define PPU_STORE_U(name, T, address) \
    PPU_OP op_##name(Ppu& c, uint32_t i) \
    { \
        const uint64_t ea = address(c, i); \
        Store<T>(c, ea, T(c.r[RT(i)])); \
        c.r[RA(i)] = ea; \
    }
PPU_LOAD(lbz, uint8_t, AddressD) PPU_LOAD(lhz, uint16_t, AddressD) PPU_LOAD(lha, int16_t, AddressD) PPU_LOAD(lwz, uint32_t, AddressD)
PPU_LOAD(lwa, int32_t, AddressDS) PPU_LOAD(ld, uint64_t, AddressDS)
PPU_LOAD(lbzx, uint8_t, AddressX) PPU_LOAD(lhzx, uint16_t, AddressX) PPU_LOAD(lhax, int16_t, AddressX) PPU_LOAD(lwzx, uint32_t, AddressX)
PPU_LOAD(lwax, int32_t, AddressX) PPU_LOAD(ldx, uint64_t, AddressX)
PPU_LOAD_U(lbzu, uint8_t, AddressD) PPU_LOAD_U(lhzu, uint16_t, AddressD) PPU_LOAD_U(lhau, int16_t, AddressD) PPU_LOAD_U(lwzu, uint32_t, AddressD)
PPU_LOAD_U(ldu, uint64_t, AddressDS)
PPU_LOAD_U(lbzux, uint8_t, AddressX) PPU_LOAD_U(lhzux, uint16_t, AddressX) PPU_LOAD_U(lhaux, int16_t, AddressX) PPU_LOAD_U(lwzux, uint32_t, AddressX)
PPU_LOAD_U(lwaux, int32_t, AddressX) PPU_LOAD_U(ldux, uint64_t, AddressX)
PPU_STORE(stb, uint8_t, AddressD) PPU_STORE(sth, uint16_t, AddressD) PPU_STORE(stw, uint32_t, AddressD) PPU_STORE(std, uint64_t, AddressDS)
PPU_STORE(stbx, uint8_t, AddressX) PPU_STORE(sthx, uint16_t, AddressX) PPU_STORE(stwx, uint32_t, AddressX) PPU_STORE(stdx, uint64_t, AddressX)
PPU_STORE_U(stbu, uint8_t, AddressD) PPU_STORE_U(sthu, uint16_t, AddressD) PPU_STORE_U(stwu, uint32_t, AddressD) PPU_STORE_U(stdu, uint64_t, AddressDS)
PPU_STORE_U(stbux, uint8_t, AddressX) PPU_STORE_U(sthux, uint16_t, AddressX) PPU_STORE_U(stwux, uint32_t, AddressX) PPU_STORE_U(stdux, uint64_t, AddressX)
#undef PPU_LOAD
#undef PPU_LOAD_U
#undef PPU_STORE
#undef PPU_STORE_U
// the other byte order
PPU_OP op_lhbrx(Ppu& c, uint32_t i) { c.r[RT(i)] = Swap(Load<uint16_t>(c, AddressX(c, i))); }
PPU_OP op_lwbrx(Ppu& c, uint32_t i) { c.r[RT(i)] = Swap(Load<uint32_t>(c, AddressX(c, i))); }
PPU_OP op_ldbrx(Ppu& c, uint32_t i) { c.r[RT(i)] = Swap(Load<uint64_t>(c, AddressX(c, i))); }
PPU_OP op_sthbrx(Ppu& c, uint32_t i) { Store<uint16_t>(c, AddressX(c, i), Swap(uint16_t(c.r[RT(i)]))); }
PPU_OP op_stwbrx(Ppu& c, uint32_t i) { Store<uint32_t>(c, AddressX(c, i), Swap(uint32_t(c.r[RT(i)]))); }
PPU_OP op_stdbrx(Ppu& c, uint32_t i) { Store<uint64_t>(c, AddressX(c, i), Swap(c.r[RT(i)])); }
PPU_OP op_lmw(Ppu& c, uint32_t i)
{
    uint64_t ea = AddressD(c, i);
    for (uint32_t n = RT(i); n < 32; n++, ea += 4) c.r[n] = Load<uint32_t>(c, ea);
}
PPU_OP op_stmw(Ppu& c, uint32_t i)
{
    uint64_t ea = AddressD(c, i);
    for (uint32_t n = RT(i); n < 32; n++, ea += 4) Store<uint32_t>(c, ea, uint32_t(c.r[n]));
}
// Strings: bytes into the low halves of registers from RT on; after r31 comes r0
inline void LoadString(Ppu& c, uint32_t reg, uint64_t ea, uint32_t bytes)
{
    for (uint32_t n = 0; n < bytes; n++)
    {
        uint64_t& r = c.r[(reg + n / 4) & 31];
        if (n % 4 == 0) r = 0;
        r |= uint64_t(Load<uint8_t>(c, ea + n)) << (24 - 8 * (n % 4));
    }
}
inline void StoreString(Ppu& c, uint32_t reg, uint64_t ea, uint32_t bytes)
{
    for (uint32_t n = 0; n < bytes; n++) Store<uint8_t>(c, ea + n, uint8_t(c.r[(reg + n / 4) & 31] >> (24 - 8 * (n % 4))));
}
PPU_OP op_lswi(Ppu& c, uint32_t i) { LoadString(c, RT(i), OrZero(c, RA(i)), RB(i) ? RB(i) : 32); }
PPU_OP op_lswx(Ppu& c, uint32_t i) { LoadString(c, RT(i), AddressX(c, i), c.xer_count); }
PPU_OP op_stswi(Ppu& c, uint32_t i) { StoreString(c, RT(i), OrZero(c, RA(i)), RB(i) ? RB(i) : 32); }
PPU_OP op_stswx(Ppu& c, uint32_t i) { StoreString(c, RT(i), AddressX(c, i), c.xer_count); }

template <typename T> inline void LoadReserved(Ppu& c, uint32_t i)
{
    const uint32_t ea = uint32_t(AddressX(c, i));
    const T raw = __atomic_load_n(reinterpret_cast<T*>(c.memory + ea), __ATOMIC_RELAXED);
    c.reserved_value = raw;
    c.reserved_address = ea;
    c.reserved_size = sizeof(T);
    c.r[RT(i)] = Swap(raw);
}
template <typename T> inline void StoreConditional(Ppu& c, uint32_t i)
{
    const uint32_t ea = uint32_t(AddressX(c, i));
    bool stored = false;
    if (c.reserved_size == sizeof(T) && c.reserved_address == ea)
    {
        T expected = T(c.reserved_value);
        stored = __atomic_compare_exchange_n(reinterpret_cast<T*>(c.memory + ea), &expected, Swap(T(c.r[RT(i)])), false,
                                             __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    }
    c.reserved_size = 0;
    c.cr[0] = uint8_t((stored ? kEqual : 0) | c.xer_so);
}
PPU_OP op_lwarx(Ppu& c, uint32_t i) { LoadReserved<uint32_t>(c, i); }
PPU_OP op_ldarx(Ppu& c, uint32_t i) { LoadReserved<uint64_t>(c, i); }
PPU_OP op_stwcx(Ppu& c, uint32_t i) { StoreConditional<uint32_t>(c, i); }
PPU_OP op_stdcx(Ppu& c, uint32_t i) { StoreConditional<uint64_t>(c, i); }

PPU_OP op_dcbz(Ppu& c, uint32_t i) { std::memset(c.memory + (uint32_t(AddressX(c, i)) & ~127u), 0, 128); }
PPU_OP op_dcbst(Ppu&, uint32_t) {} // the caches are the PC's business
PPU_OP op_dcbf(Ppu&, uint32_t) {}
PPU_OP op_dcbt(Ppu&, uint32_t) {}
PPU_OP op_dcbtst(Ppu&, uint32_t) {}
PPU_OP op_icbi(Ppu&, uint32_t) {}
// What other threads and the SPUs may see in which order (bit 10 set: lwsync, the lighter one)
PPU_OP op_sync(Ppu&, uint32_t i)
{
    if (RT(i) & 1) __atomic_thread_fence(__ATOMIC_ACQ_REL);
    else __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
PPU_OP op_eieio(Ppu&, uint32_t) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
PPU_OP op_isync(Ppu&, uint32_t) { __atomic_thread_fence(__ATOMIC_ACQUIRE); }

// ---------------------------------------------------------------- floating point
constexpr uint64_t kSignBit = 1ull << 63;
constexpr uint64_t kInfinity = 0x7FF0000000000000ull;
constexpr uint64_t kQuietBit = 0x0008000000000000ull;
constexpr uint64_t kDefaultNaN = 0x7FF8000000000000ull;
inline bool IsNaN(uint64_t u) { return (u & ~kSignBit) > kInfinity; }

// Single-precision numbers in memory are double-precision ones in registers. Both ways go bit by bit: the
// PC's own conversion changes the pattern of a "signalling" not-a-number, which programs copy around.
inline uint64_t Widen(uint32_t s)
{
    if ((s & 0x7F800000u) == 0x7F800000u && (s & 0x7FFFFFu)) return uint64_t(s & 0x80000000u) << 32 | kInfinity | uint64_t(s & 0x7FFFFFu) << 29;
    return std::bit_cast<uint64_t>(double(std::bit_cast<float>(s)));
}
// stfs doesn't round: it takes the bits that fit (the manual's "single format conversion" for stores)
inline uint32_t Narrow(uint64_t d)
{
    const uint32_t e = uint32_t(d >> 52) & 0x7FF;
    if (e > 896 || (d << 1) == 0) return uint32_t(d >> 32 & 0xC0000000u) | uint32_t(d >> 29 & 0x3FFFFFFFu);
    if (e < 874) return uint32_t(d >> 32 & 0x80000000u); // the manual leaves these open; too small for any bit
    const uint64_t m = (d & 0xFFFFFFFFFFFFFull) | 1ull << 52;
    return uint32_t(d >> 32 & 0x80000000u) | uint32_t(m >> (29 + 897 - e));
}
PPU_OP op_lfs(Ppu& c, uint32_t i) { c.f[RT(i)].u = Widen(Load<uint32_t>(c, AddressD(c, i))); }
PPU_OP op_lfsx(Ppu& c, uint32_t i) { c.f[RT(i)].u = Widen(Load<uint32_t>(c, AddressX(c, i))); }
PPU_OP op_lfd(Ppu& c, uint32_t i) { c.f[RT(i)].u = Load<uint64_t>(c, AddressD(c, i)); }
PPU_OP op_lfdx(Ppu& c, uint32_t i) { c.f[RT(i)].u = Load<uint64_t>(c, AddressX(c, i)); }
PPU_OP op_stfs(Ppu& c, uint32_t i) { Store<uint32_t>(c, AddressD(c, i), Narrow(c.f[RT(i)].u)); }
PPU_OP op_stfsx(Ppu& c, uint32_t i) { Store<uint32_t>(c, AddressX(c, i), Narrow(c.f[RT(i)].u)); }
PPU_OP op_stfd(Ppu& c, uint32_t i) { Store<uint64_t>(c, AddressD(c, i), c.f[RT(i)].u); }
PPU_OP op_stfdx(Ppu& c, uint32_t i) { Store<uint64_t>(c, AddressX(c, i), c.f[RT(i)].u); }
PPU_OP op_stfiwx(Ppu& c, uint32_t i) { Store<uint32_t>(c, AddressX(c, i), uint32_t(c.f[RT(i)].u)); }
#define PPU_UPDATING(name, plain, address) \
    PPU_OP op_##name(Ppu& c, uint32_t i) \
    { \
        const uint64_t ea = address(c, i); \
        op_##plain(c, i); \
        c.r[RA(i)] = ea; \
    }
PPU_UPDATING(lfsu, lfs, AddressD) PPU_UPDATING(lfsux, lfsx, AddressX) PPU_UPDATING(lfdu, lfd, AddressD) PPU_UPDATING(lfdux, lfdx, AddressX)
PPU_UPDATING(stfsu, stfs, AddressD) PPU_UPDATING(stfsux, stfsx, AddressX) PPU_UPDATING(stfdu, stfd, AddressD) PPU_UPDATING(stfdux, stfdx, AddressX)
#undef PPU_UPDATING

// Moving and changing the sign: bits only, not-a-numbers too
inline void FloatBits(Ppu& c, uint32_t i, uint64_t u)
{
    c.f[RT(i)].u = u;
    if (i & 1) c.cr[1] = uint8_t(c.fpscr >> 28);
}
// The result of a calculation. A PC and a phone each pick another pattern when it isn't a number,
// so that case is settled here, by the PowerPC's rule: the first operand that isn't a number, made
// quiet; if there is none, always the same pattern.
inline void FloatResult(Ppu& c, uint32_t i, double v, uint64_t a, uint64_t b, uint64_t x = 0)
{
    uint64_t u = std::bit_cast<uint64_t>(v);
    if (IsNaN(u)) [[unlikely]] u = IsNaN(a) ? a | kQuietBit : IsNaN(b) ? b | kQuietBit : IsNaN(x) ? x | kQuietBit : kDefaultNaN;
    FloatBits(c, i, u);
}
// The same for a single-precision instruction, whose not-a-numbers keep only the bits a single has
constexpr uint64_t kSingleBits = 0xFFFFFFFFE0000000ull;
inline void SingleResult(Ppu& c, uint32_t i, double v, uint64_t a, uint64_t b, uint64_t x = 0)
{
    FloatResult(c, i, v, a & (IsNaN(a) ? kSingleBits : ~0ull), b & (IsNaN(b) ? kSingleBits : ~0ull), x & (IsNaN(x) ? kSingleBits : ~0ull));
}
// A single-precision instruction rounds the exact result once. Calculating in double and rounding again
// is wrong when the first rounding lands exactly halfway between two single-precision numbers. So an
// inexact double gets its last bit set ("round to odd"), after which the second rounding can't go
// wrong. `error` gives (exact result - v), or anything of its sign.
template <typename E> inline double ToSingle(double v, E error)
{
    uint64_t u = std::bit_cast<uint64_t>(v);
    const uint64_t size = u & ~kSignBit;
    if (((u & 0x1FFFFFFF) == 0x10000000 || size < 0x3810000000000000ull) && !(u & 1) && size) [[unlikely]]
    {
        const double e = error();
        if (e > 0 || e < 0) u = (e > 0) == (v > 0) ? u | 1 : u - 1;
    }
    return double(float(std::bit_cast<double>(u)));
}
inline double AddError(double a, double b, double s)
{
    const double t = s - a;
    return (a - (s - t)) + (b - t);
}
inline double FusedError(double a, double x, double b, double v)
{
    if (v == b) return a == 0 || x == 0 ? 0 : (a < 0) == (x < 0) ? 1 : -1; // the product may be too small for a double
    const double p = a * x, low = std::fma(a, x, -p), s = p + b;
    return ((s - v) + AddError(p, b, s)) + low;
}
#define PPU_FPR(n) \
    const double n = c.f[R##n(i)].d; \
    const uint64_t n##u = c.f[R##n(i)].u
PPU_OP op_fadd(Ppu& c, uint32_t i) { PPU_FPR(A); PPU_FPR(B); FloatResult(c, i, A + B, Au, Bu); }
PPU_OP op_fsub(Ppu& c, uint32_t i) { PPU_FPR(A); PPU_FPR(B); FloatResult(c, i, A - B, Au, Bu); }
PPU_OP op_fmul(Ppu& c, uint32_t i) { PPU_FPR(A); PPU_FPR(C); FloatResult(c, i, A * C, Au, Cu); }
PPU_OP op_fdiv(Ppu& c, uint32_t i) { PPU_FPR(A); PPU_FPR(B); FloatResult(c, i, A / B, Au, Bu); }
PPU_OP op_fsqrt(Ppu& c, uint32_t i) { PPU_FPR(B); FloatResult(c, i, std::sqrt(B), Bu, Bu); }
PPU_OP op_fadds(Ppu& c, uint32_t i)
{
    PPU_FPR(A); PPU_FPR(B);
    const double v = A + B;
    SingleResult(c, i, ToSingle(v, [&] { return AddError(A, B, v); }), Au, Bu);
}
PPU_OP op_fsubs(Ppu& c, uint32_t i)
{
    PPU_FPR(A); PPU_FPR(B);
    const double v = A - B;
    SingleResult(c, i, ToSingle(v, [&] { return AddError(A, -B, v); }), Au, Bu);
}
PPU_OP op_fmuls(Ppu& c, uint32_t i)
{
    PPU_FPR(A); PPU_FPR(C);
    const double v = A * C;
    SingleResult(c, i, ToSingle(v, [&] { return std::fma(A, C, -v); }), Au, Cu);
}
PPU_OP op_fdivs(Ppu& c, uint32_t i)
{
    PPU_FPR(A); PPU_FPR(B);
    const double v = A / B;
    SingleResult(c, i, ToSingle(v, [&] { return std::fma(-v, B, A) * (B < 0 ? -1.0 : 1.0); }), Au, Bu);
}
PPU_OP op_fsqrts(Ppu& c, uint32_t i)
{
    PPU_FPR(B);
    const double v = std::sqrt(B);
    SingleResult(c, i, ToSingle(v, [&] { return std::fma(-v, v, B); }), Bu, Bu);
}
PPU_OP op_fres(Ppu& c, uint32_t i) { PPU_FPR(B); SingleResult(c, i, double(float(1.0 / B)), Bu, Bu); } // unsettled
PPU_OP op_frsqrte(Ppu& c, uint32_t i) { PPU_FPR(B); FloatResult(c, i, 1.0 / std::sqrt(B), Bu, Bu); } // unsettled
// A finished fused result, to be turned around afterwards. ARM's compilers make -(a * c + b) one instruction
// that calculates -a * c - b, and that gives +0 where the PowerPC gives -0. This keeps the two steps apart.
template <typename T> inline T Finished(T v)
{
#if defined(__aarch64__)
    __asm__("" : "+w"(v));
#endif
    return v;
}
// a * c + sign * b in one rounding; `negate` turns the finished result around (never a not-a-number)
inline void Fused(Ppu& c, uint32_t i, double sign, bool negate, bool single)
{
    PPU_FPR(A); PPU_FPR(B); PPU_FPR(C);
    const double exact = Finished(std::fma(A, C, sign * B));
    const double v = single ? ToSingle(exact, [&] { return FusedError(A, C, sign * B, exact); }) : exact;
    if (single) SingleResult(c, i, negate ? -v : v, Au, Bu, Cu);
    else FloatResult(c, i, negate ? -v : v, Au, Bu, Cu);
}
#undef PPU_FPR
PPU_OP op_fmadd(Ppu& c, uint32_t i) { Fused(c, i, 1, false, false); }
PPU_OP op_fmsub(Ppu& c, uint32_t i) { Fused(c, i, -1, false, false); }
PPU_OP op_fnmadd(Ppu& c, uint32_t i) { Fused(c, i, 1, true, false); }
PPU_OP op_fnmsub(Ppu& c, uint32_t i) { Fused(c, i, -1, true, false); }
PPU_OP op_fmadds(Ppu& c, uint32_t i) { Fused(c, i, 1, false, true); }
PPU_OP op_fmsubs(Ppu& c, uint32_t i) { Fused(c, i, -1, false, true); }
PPU_OP op_fnmadds(Ppu& c, uint32_t i) { Fused(c, i, 1, true, true); }
PPU_OP op_fnmsubs(Ppu& c, uint32_t i) { Fused(c, i, -1, true, true); }
PPU_OP op_frsp(Ppu& c, uint32_t i) { SingleResult(c, i, double(float(c.f[RB(i)].d)), c.f[RB(i)].u, 0); }

PPU_OP op_fmr(Ppu& c, uint32_t i) { FloatBits(c, i, c.f[RB(i)].u); }
PPU_OP op_fneg(Ppu& c, uint32_t i) { FloatBits(c, i, c.f[RB(i)].u ^ kSignBit); }
PPU_OP op_fabs(Ppu& c, uint32_t i) { FloatBits(c, i, c.f[RB(i)].u & ~kSignBit); }
PPU_OP op_fnabs(Ppu& c, uint32_t i) { FloatBits(c, i, c.f[RB(i)].u | kSignBit); }
PPU_OP op_fsel(Ppu& c, uint32_t i) { FloatBits(c, i, c.f[RA(i)].d >= 0 ? c.f[RC(i)].u : c.f[RB(i)].u); }

// To a whole number. `mode`: 0 nearest (halves to the even one), 1 towards zero, 2 up, 3 down, as the last
// two bits of FPSCR
inline double RoundWhole(double v, uint32_t mode)
{
    switch (mode & 3)
    {
    case 0:
    {
        const double down = std::floor(v), rest = v - down;
        return rest > 0.5 || (rest == 0.5 && std::fmod(down, 2.0) != 0) ? down + 1 : down;
    }
    case 1: return std::trunc(v);
    case 2: return std::ceil(v);
    default: return std::floor(v);
    }
}
// Held inside the range; a not-a-number gives the smallest
template <typename T> inline T ToWhole(double v, uint32_t mode)
{
    v = RoundWhole(v, mode);
    constexpr double limit = sizeof(T) == 4 ? 2147483648.0 : 9223372036854775808.0;
    if (!(v >= -limit)) return std::numeric_limits<T>::min();
    if (v >= limit) return std::numeric_limits<T>::max();
    return T(v);
}
// (fctiw leaves the upper half of the register open)
PPU_OP op_fctiw(Ppu& c, uint32_t i) { FloatBits(c, i, uint32_t(ToWhole<int32_t>(c.f[RB(i)].d, c.fpscr))); }
PPU_OP op_fctiwz(Ppu& c, uint32_t i) { FloatBits(c, i, uint32_t(ToWhole<int32_t>(c.f[RB(i)].d, 1))); }
PPU_OP op_fctid(Ppu& c, uint32_t i) { FloatBits(c, i, uint64_t(ToWhole<int64_t>(c.f[RB(i)].d, c.fpscr))); }
PPU_OP op_fctidz(Ppu& c, uint32_t i) { FloatBits(c, i, uint64_t(ToWhole<int64_t>(c.f[RB(i)].d, 1))); }
PPU_OP op_fcfid(Ppu& c, uint32_t i) { FloatBits(c, i, std::bit_cast<uint64_t>(double(int64_t(c.f[RB(i)].u)))); }
PPU_OP op_fcmpu(Ppu& c, uint32_t i)
{
    const double a = c.f[RA(i)].d, b = c.f[RB(i)].d;
    c.cr[RT(i) >> 2] = a < b ? kLess : a > b ? kGreater : a == b ? kEqual : kSummary;
}
PPU_OP op_fcmpo(Ppu& c, uint32_t i) { op_fcmpu(c, i); }
constexpr uint32_t Nibble(uint32_t k) { return 0xF0000000u >> (4 * k); }
PPU_OP op_mffs(Ppu& c, uint32_t i) { FloatBits(c, i, c.fpscr); }
PPU_OP op_mtfsf(Ppu& c, uint32_t i)
{
    for (uint32_t k = 0; k < 8; k++)
        if (i >> (24 - k) & 1) c.fpscr = (c.fpscr & ~Nibble(k)) | (uint32_t(c.f[RB(i)].u) & Nibble(k));
}
PPU_OP op_mtfsfi(Ppu& c, uint32_t i)
{
    const uint32_t k = RT(i) >> 2;
    c.fpscr = (c.fpscr & ~Nibble(k)) | Bits(i, 16, 19) << (28 - 4 * k);
}
PPU_OP op_mtfsb0(Ppu& c, uint32_t i) { c.fpscr &= ~(0x80000000u >> RT(i)); }
PPU_OP op_mtfsb1(Ppu& c, uint32_t i) { c.fpscr |= 0x80000000u >> RT(i); }
PPU_OP op_mcrfs(Ppu& c, uint32_t i) { c.cr[RT(i) >> 2] = uint8_t(c.fpscr >> (28 - 4 * (RA(i) >> 2)) & 15); }

// ---------------------------------------------------------------- vectors
#define PPU_VEC_AB const Vec a = c.v[RA(i)], b = c.v[RB(i)]
#define PPU_VEC_ABC const Vec a = c.v[RA(i)], b = c.v[RB(i)], x = c.v[RC(i)]
#define PPU_VEC_B const Vec b = c.v[RB(i)]
#define PPU_EACH(n) for (int k = 0; k < n; k++)

PPU_OP op_lvx(Ppu& c, uint32_t i) { c.v[RT(i)] = LoadVec(c, AddressX(c, i) & ~15ull); }
PPU_OP op_lvxl(Ppu& c, uint32_t i) { op_lvx(c, i); }
PPU_OP op_stvx(Ppu& c, uint32_t i) { StoreVec(c, AddressX(c, i) & ~15ull, c.v[RT(i)]); }
PPU_OP op_stvxl(Ppu& c, uint32_t i) { op_stvx(c, i); }
// one part, at the place its address has within a quadword; the manual leaves the other parts open, here they stay
PPU_OP op_lvebx(Ppu& c, uint32_t i) { const uint64_t ea = AddressX(c, i); c.v[RT(i)].byte(int(ea & 15)) = Load<uint8_t>(c, ea); }
PPU_OP op_lvehx(Ppu& c, uint32_t i) { const uint64_t ea = AddressX(c, i) & ~1ull; c.v[RT(i)].half(int(ea & 15) / 2) = Load<uint16_t>(c, ea); }
PPU_OP op_lvewx(Ppu& c, uint32_t i) { const uint64_t ea = AddressX(c, i) & ~3ull; c.v[RT(i)].word(int(ea & 15) / 4) = Load<uint32_t>(c, ea); }
PPU_OP op_stvebx(Ppu& c, uint32_t i) { const uint64_t ea = AddressX(c, i); Store<uint8_t>(c, ea, c.v[RT(i)].byte(int(ea & 15))); }
PPU_OP op_stvehx(Ppu& c, uint32_t i) { const uint64_t ea = AddressX(c, i) & ~1ull; Store<uint16_t>(c, ea, c.v[RT(i)].half(int(ea & 15) / 2)); }
PPU_OP op_stvewx(Ppu& c, uint32_t i) { const uint64_t ea = AddressX(c, i) & ~3ull; Store<uint32_t>(c, ea, c.v[RT(i)].word(int(ea & 15) / 4)); }
PPU_OP op_lvsl(Ppu& c, uint32_t i) { const int n = int(AddressX(c, i) & 15); PPU_EACH(16) c.v[RT(i)].byte(k) = uint8_t(n + k); }
PPU_OP op_lvsr(Ppu& c, uint32_t i) { const int n = int(AddressX(c, i) & 15); PPU_EACH(16) c.v[RT(i)].byte(k) = uint8_t(16 - n + k); }
// The Cell's own, for data that isn't at a multiple of 16: the part from the address to the end of its
// quadword goes to the left end of the register (lvlx), the part before it to the right end (lvrx), the
// rest is zero. A program ors the two together.
PPU_OP op_lvlx(Ppu& c, uint32_t i)
{
    const uint64_t ea = AddressX(c, i);
    Vec v{};
    for (int k = 0; k < 16 - int(ea & 15); k++) v.byte(k) = Load<uint8_t>(c, ea + uint32_t(k));
    c.v[RT(i)] = v;
}
PPU_OP op_lvrx(Ppu& c, uint32_t i)
{
    const uint64_t ea = AddressX(c, i), start = ea & ~15ull;
    const int n = int(ea & 15);
    Vec v{};
    PPU_EACH(n) v.byte(16 - n + k) = Load<uint8_t>(c, start + uint32_t(k));
    c.v[RT(i)] = v;
}
PPU_OP op_stvlx(Ppu& c, uint32_t i)
{
    const uint64_t ea = AddressX(c, i);
    for (int k = 0; k < 16 - int(ea & 15); k++) Store<uint8_t>(c, ea + uint32_t(k), c.v[RT(i)].byte(k));
}
PPU_OP op_stvrx(Ppu& c, uint32_t i)
{
    const uint64_t ea = AddressX(c, i), start = ea & ~15ull;
    const int n = int(ea & 15);
    PPU_EACH(n) Store<uint8_t>(c, start + uint32_t(k), c.v[RT(i)].byte(16 - n + k));
}
PPU_OP op_lvlxl(Ppu& c, uint32_t i) { op_lvlx(c, i); }
PPU_OP op_lvrxl(Ppu& c, uint32_t i) { op_lvrx(c, i); }
PPU_OP op_stvlxl(Ppu& c, uint32_t i) { op_stvlx(c, i); }
PPU_OP op_stvrxl(Ppu& c, uint32_t i) { op_stvrx(c, i); }
PPU_OP op_dst(Ppu&, uint32_t) {} // "I'll soon read this": nothing to do
PPU_OP op_dstst(Ppu&, uint32_t) {}
PPU_OP op_dss(Ppu&, uint32_t) {}
PPU_OP op_mfvscr(Ppu& c, uint32_t i) { Vec v{}; v.word(3) = c.vscr; c.v[RT(i)] = v; }
PPU_OP op_mtvscr(Ppu& c, uint32_t i) { c.vscr = c.v[RB(i)].word(3) & (kVscrSaturated | kVscrFlush); }

// A number held inside T's range; leaves a mark in VSCR when it had to be
template <typename T> inline T Saturate(Ppu& c, int64_t v)
{
    constexpr int64_t low = std::numeric_limits<T>::min(), high = std::numeric_limits<T>::max();
    if (v < low || v > high) c.vscr |= kVscrSaturated;
    return T(v < low ? low : v > high ? high : v);
}
#define PPU_LANES(name, field, n, expression) \
    PPU_OP op_##name(Ppu& c, uint32_t i) { PPU_VEC_AB; Vec& t = c.v[RT(i)]; PPU_EACH(n) t.field[k] = expression; }
PPU_LANES(vaddubm, b, 16, uint8_t(a.b[k] + b.b[k])) PPU_LANES(vadduhm, h, 8, uint16_t(a.h[k] + b.h[k])) PPU_LANES(vadduwm, w, 4, a.w[k] + b.w[k])
PPU_LANES(vsububm, b, 16, uint8_t(a.b[k] - b.b[k])) PPU_LANES(vsubuhm, h, 8, uint16_t(a.h[k] - b.h[k])) PPU_LANES(vsubuwm, w, 4, a.w[k] - b.w[k])
PPU_LANES(vaddcuw, w, 4, uint32_t((uint64_t(a.w[k]) + b.w[k]) >> 32)) PPU_LANES(vsubcuw, w, 4, uint32_t(a.w[k] >= b.w[k]))
PPU_LANES(vaddubs, b, 16, Saturate<uint8_t>(c, int64_t(a.b[k]) + b.b[k])) PPU_LANES(vadduhs, h, 8, Saturate<uint16_t>(c, int64_t(a.h[k]) + b.h[k]))
PPU_LANES(vadduws, w, 4, Saturate<uint32_t>(c, int64_t(a.w[k]) + b.w[k])) PPU_LANES(vaddsbs, sb, 16, Saturate<int8_t>(c, int64_t(a.sb[k]) + b.sb[k]))
PPU_LANES(vaddshs, sh, 8, Saturate<int16_t>(c, int64_t(a.sh[k]) + b.sh[k])) PPU_LANES(vaddsws, sw, 4, Saturate<int32_t>(c, int64_t(a.sw[k]) + b.sw[k]))
PPU_LANES(vsububs, b, 16, Saturate<uint8_t>(c, int64_t(a.b[k]) - b.b[k])) PPU_LANES(vsubuhs, h, 8, Saturate<uint16_t>(c, int64_t(a.h[k]) - b.h[k]))
PPU_LANES(vsubuws, w, 4, Saturate<uint32_t>(c, int64_t(a.w[k]) - b.w[k])) PPU_LANES(vsubsbs, sb, 16, Saturate<int8_t>(c, int64_t(a.sb[k]) - b.sb[k]))
PPU_LANES(vsubshs, sh, 8, Saturate<int16_t>(c, int64_t(a.sh[k]) - b.sh[k])) PPU_LANES(vsubsws, sw, 4, Saturate<int32_t>(c, int64_t(a.sw[k]) - b.sw[k]))
#define PPU_THREE(name, field, n, T) \
    PPU_LANES(vmax##name, field, n, a.field[k] > b.field[k] ? a.field[k] : b.field[k]) \
    PPU_LANES(vmin##name, field, n, a.field[k] < b.field[k] ? a.field[k] : b.field[k]) \
    PPU_LANES(vavg##name, field, n, T((int64_t(a.field[k]) + b.field[k] + 1) >> 1))
PPU_THREE(ub, b, 16, uint8_t) PPU_THREE(uh, h, 8, uint16_t) PPU_THREE(uw, w, 4, uint32_t)
PPU_THREE(sb, sb, 16, int8_t) PPU_THREE(sh, sh, 8, int16_t) PPU_THREE(sw, sw, 4, int32_t)
#undef PPU_THREE
// products of every second part, twice as wide: the manual's "even" counts from the left, so it is odd here
PPU_LANES(vmuleub, h, 8, uint16_t(a.b[2 * k + 1] * b.b[2 * k + 1])) PPU_LANES(vmuloub, h, 8, uint16_t(a.b[2 * k] * b.b[2 * k]))
PPU_LANES(vmulesb, sh, 8, int16_t(a.sb[2 * k + 1] * b.sb[2 * k + 1])) PPU_LANES(vmulosb, sh, 8, int16_t(a.sb[2 * k] * b.sb[2 * k]))
PPU_LANES(vmuleuh, w, 4, uint32_t(a.h[2 * k + 1]) * b.h[2 * k + 1]) PPU_LANES(vmulouh, w, 4, uint32_t(a.h[2 * k]) * b.h[2 * k])
PPU_LANES(vmulesh, sw, 4, a.sh[2 * k + 1] * b.sh[2 * k + 1]) PPU_LANES(vmulosh, sw, 4, a.sh[2 * k] * b.sh[2 * k])
PPU_LANES(vsum4ubs, w, 4, Saturate<uint32_t>(c, int64_t(b.w[k]) + a.b[4 * k] + a.b[4 * k + 1] + a.b[4 * k + 2] + a.b[4 * k + 3]))
PPU_LANES(vsum4sbs, sw, 4, Saturate<int32_t>(c, int64_t(b.sw[k]) + a.sb[4 * k] + a.sb[4 * k + 1] + a.sb[4 * k + 2] + a.sb[4 * k + 3]))
PPU_LANES(vsum4shs, sw, 4, Saturate<int32_t>(c, int64_t(b.sw[k]) + a.sh[2 * k] + a.sh[2 * k + 1]))
PPU_LANES(vsum2sws, sw, 4, k & 1 ? 0 : Saturate<int32_t>(c, int64_t(b.sw[k]) + a.sw[k] + a.sw[k + 1]))
PPU_LANES(vsumsws, sw, 4, k ? 0 : Saturate<int32_t>(c, int64_t(b.sw[0]) + a.sw[0] + a.sw[1] + a.sw[2] + a.sw[3]))
#define PPU_LANES3(name, field, n, expression) \
    PPU_OP op_##name(Ppu& c, uint32_t i) { PPU_VEC_ABC; Vec& t = c.v[RT(i)]; PPU_EACH(n) t.field[k] = expression; }
PPU_LANES3(vmhaddshs, sh, 8, Saturate<int16_t>(c, ((a.sh[k] * b.sh[k]) >> 15) + x.sh[k]))
PPU_LANES3(vmhraddshs, sh, 8, Saturate<int16_t>(c, ((a.sh[k] * b.sh[k] + 0x4000) >> 15) + x.sh[k]))
PPU_LANES3(vmladduhm, h, 8, uint16_t(uint32_t(a.h[k]) * b.h[k] + x.h[k]))
PPU_LANES3(vmsumubm, w, 4, x.w[k] + uint32_t(a.b[4 * k] * b.b[4 * k] + a.b[4 * k + 1] * b.b[4 * k + 1] + a.b[4 * k + 2] * b.b[4 * k + 2] + a.b[4 * k + 3] * b.b[4 * k + 3]))
PPU_LANES3(vmsummbm, w, 4, x.w[k] + uint32_t(a.sb[4 * k] * b.b[4 * k] + a.sb[4 * k + 1] * b.b[4 * k + 1] + a.sb[4 * k + 2] * b.b[4 * k + 2] + a.sb[4 * k + 3] * b.b[4 * k + 3]))
PPU_LANES3(vmsumuhm, w, 4, x.w[k] + uint32_t(a.h[2 * k]) * b.h[2 * k] + uint32_t(a.h[2 * k + 1]) * b.h[2 * k + 1])
PPU_LANES3(vmsumuhs, w, 4, Saturate<uint32_t>(c, int64_t(x.w[k]) + uint32_t(a.h[2 * k]) * b.h[2 * k] + uint32_t(a.h[2 * k + 1]) * b.h[2 * k + 1]))
PPU_LANES3(vmsumshm, w, 4, x.w[k] + uint32_t(a.sh[2 * k] * b.sh[2 * k]) + uint32_t(a.sh[2 * k + 1] * b.sh[2 * k + 1]))
PPU_LANES3(vmsumshs, sw, 4, Saturate<int32_t>(c, int64_t(x.sw[k]) + a.sh[2 * k] * b.sh[2 * k] + a.sh[2 * k + 1] * b.sh[2 * k + 1]))
PPU_LANES3(vsel, d, 2, (a.d[k] & ~x.d[k]) | (b.d[k] & x.d[k]))
PPU_LANES(vand, d, 2, a.d[k] & b.d[k]) PPU_LANES(vandc, d, 2, a.d[k] & ~b.d[k]) PPU_LANES(vor, d, 2, a.d[k] | b.d[k])
PPU_LANES(vxor, d, 2, a.d[k] ^ b.d[k]) PPU_LANES(vnor, d, 2, ~(a.d[k] | b.d[k]))
// each part by its own count
PPU_LANES(vrlb, b, 16, std::rotl(a.b[k], b.b[k] & 7)) PPU_LANES(vrlh, h, 8, std::rotl(a.h[k], b.h[k] & 15)) PPU_LANES(vrlw, w, 4, std::rotl(a.w[k], int(b.w[k] & 31)))
PPU_LANES(vslb, b, 16, uint8_t(a.b[k] << (b.b[k] & 7))) PPU_LANES(vslh, h, 8, uint16_t(a.h[k] << (b.h[k] & 15))) PPU_LANES(vslw, w, 4, a.w[k] << (b.w[k] & 31))
PPU_LANES(vsrb, b, 16, uint8_t(a.b[k] >> (b.b[k] & 7))) PPU_LANES(vsrh, h, 8, uint16_t(a.h[k] >> (b.h[k] & 15))) PPU_LANES(vsrw, w, 4, a.w[k] >> (b.w[k] & 31))
PPU_LANES(vsrab, sb, 16, int8_t(a.sb[k] >> (b.b[k] & 7))) PPU_LANES(vsrah, sh, 8, int16_t(a.sh[k] >> (b.h[k] & 15))) PPU_LANES(vsraw, sw, 4, a.sw[k] >> (b.w[k] & 31))
// the whole register: by 0-7 bits, by whole bytes
PPU_OP op_vsl(Ppu& c, uint32_t i) { PPU_VEC_AB; c.v[RT(i)].q = a.q << (b.b[0] & 7); }
PPU_OP op_vsr(Ppu& c, uint32_t i) { PPU_VEC_AB; c.v[RT(i)].q = a.q >> (b.b[0] & 7); }
PPU_OP op_vslo(Ppu& c, uint32_t i) { PPU_VEC_AB; c.v[RT(i)].q = a.q << (b.b[0] & 0x78); }
PPU_OP op_vsro(Ppu& c, uint32_t i) { PPU_VEC_AB; c.v[RT(i)].q = a.q >> (b.b[0] & 0x78); }

PPU_OP op_vperm(Ppu& c, uint32_t i)
{
    PPU_VEC_ABC;
    Vec t;
    PPU_EACH(16) t.b[k] = x.b[k] & 16 ? b.byte(x.b[k] & 15) : a.byte(x.b[k] & 15);
    c.v[RT(i)] = t;
}
PPU_OP op_vsldoi(Ppu& c, uint32_t i)
{
    PPU_VEC_AB;
    const int n = int(RC(i) & 15);
    c.v[RT(i)].q = n ? a.q << (8 * n) | b.q >> (128 - 8 * n) : a.q;
}
PPU_OP op_vspltb(Ppu& c, uint32_t i) { const uint8_t s = c.v[RB(i)].byte(int(RA(i) & 15)); PPU_EACH(16) c.v[RT(i)].b[k] = s; }
PPU_OP op_vsplth(Ppu& c, uint32_t i) { const uint16_t s = c.v[RB(i)].half(int(RA(i) & 7)); PPU_EACH(8) c.v[RT(i)].h[k] = s; }
PPU_OP op_vspltw(Ppu& c, uint32_t i) { const uint32_t s = c.v[RB(i)].word(int(RA(i) & 3)); PPU_EACH(4) c.v[RT(i)].w[k] = s; }
constexpr int32_t Signed5(uint32_t v) { return int32_t(v << 27) >> 27; }
PPU_OP op_vspltisb(Ppu& c, uint32_t i) { PPU_EACH(16) c.v[RT(i)].sb[k] = int8_t(Signed5(RA(i))); }
PPU_OP op_vspltish(Ppu& c, uint32_t i) { PPU_EACH(8) c.v[RT(i)].sh[k] = int16_t(Signed5(RA(i))); }
PPU_OP op_vspltisw(Ppu& c, uint32_t i) { PPU_EACH(4) c.v[RT(i)].sw[k] = Signed5(RA(i)); }
#define PPU_MERGE(name, part, n, from) \
    PPU_OP op_##name(Ppu& c, uint32_t i) { PPU_VEC_AB; Vec t; PPU_EACH(n) { t.part(2 * k) = a.part(k + from); t.part(2 * k + 1) = b.part(k + from); } c.v[RT(i)] = t; }
PPU_MERGE(vmrghb, byte, 8, 0) PPU_MERGE(vmrglb, byte, 8, 8) PPU_MERGE(vmrghh, half, 4, 0) PPU_MERGE(vmrglh, half, 4, 4)
PPU_MERGE(vmrghw, word, 2, 0) PPU_MERGE(vmrglw, word, 2, 2)
#undef PPU_MERGE
// half as wide: a's parts on the left, b's on the right (so b's come first here)
#define PPU_PACK(name, to, from, n, convert) \
    PPU_OP op_##name(Ppu& c, uint32_t i) { PPU_VEC_AB; Vec t; PPU_EACH(n) { t.to[k] = convert(b.from[k]); t.to[k + n] = convert(a.from[k]); } c.v[RT(i)] = t; }
#define PPU_INTO(T) [&](int64_t v) { return Saturate<T>(c, v); }
// colours: 8-8-8-8 bits to 1-5-5-5 and back
constexpr uint16_t PackPixel(uint32_t v) { return uint16_t((v >> 9 & 0xFC00) | (v >> 6 & 0x3E0) | (v >> 3 & 0x1F)); }
constexpr uint32_t UnpackPixel(uint16_t v) { return (v & 0x8000 ? 0xFF000000u : 0) | uint32_t(v & 0x7C00) << 6 | uint32_t(v & 0x3E0) << 3 | (v & 0x1Fu); }
PPU_PACK(vpkuhum, b, h, 8, uint8_t) PPU_PACK(vpkuwum, h, w, 4, uint16_t) PPU_PACK(vpkuhus, b, h, 8, PPU_INTO(uint8_t)) PPU_PACK(vpkuwus, h, w, 4, PPU_INTO(uint16_t))
PPU_PACK(vpkshus, b, sh, 8, PPU_INTO(uint8_t)) PPU_PACK(vpkswus, h, sw, 4, PPU_INTO(uint16_t)) PPU_PACK(vpkshss, sb, sh, 8, PPU_INTO(int8_t))
PPU_PACK(vpkswss, sh, sw, 4, PPU_INTO(int16_t)) PPU_PACK(vpkpx, h, w, 4, PackPixel)
#undef PPU_PACK
#undef PPU_INTO
PPU_OP op_vupkhsb(Ppu& c, uint32_t i) { PPU_VEC_B; PPU_EACH(8) c.v[RT(i)].sh[k] = b.sb[k + 8]; }
PPU_OP op_vupklsb(Ppu& c, uint32_t i) { PPU_VEC_B; PPU_EACH(8) c.v[RT(i)].sh[k] = b.sb[k]; }
PPU_OP op_vupkhsh(Ppu& c, uint32_t i) { PPU_VEC_B; PPU_EACH(4) c.v[RT(i)].sw[k] = b.sh[k + 4]; }
PPU_OP op_vupklsh(Ppu& c, uint32_t i) { PPU_VEC_B; PPU_EACH(4) c.v[RT(i)].sw[k] = b.sh[k]; }
PPU_OP op_vupkhpx(Ppu& c, uint32_t i) { PPU_VEC_B; PPU_EACH(4) c.v[RT(i)].w[k] = UnpackPixel(b.h[k + 4]); }
PPU_OP op_vupklpx(Ppu& c, uint32_t i) { PPU_VEC_B; PPU_EACH(4) c.v[RT(i)].w[k] = UnpackPixel(b.h[k]); }

// ---- vector floating point: single precision throughout
constexpr uint32_t kQuietBit32 = 0x00400000u, kDefaultNaN32 = 0x7FC00000u;
inline bool IsNaN32(uint32_t u) { return (u & 0x7FFFFFFFu) > 0x7F800000u; }
inline uint32_t Flush(const Ppu& c, uint32_t u) { return (c.vscr & kVscrFlush) && !(u & 0x7F800000u) ? u & 0x80000000u : u; }
inline float VecInput(const Ppu& c, uint32_t u) { return std::bit_cast<float>(Flush(c, u)); }
inline uint32_t VecResult(const Ppu& c, float v, uint32_t a, uint32_t b, uint32_t x)
{
    const uint32_t u = std::bit_cast<uint32_t>(v);
    if (IsNaN32(u)) [[unlikely]] return IsNaN32(a) ? a | kQuietBit32 : IsNaN32(b) ? b | kQuietBit32 : IsNaN32(x) ? x | kQuietBit32 : kDefaultNaN32;
    return Flush(c, u);
}
template <typename F> inline void VecFloat2(Ppu& c, uint32_t i, F f)
{
    PPU_VEC_AB;
    PPU_EACH(4) c.v[RT(i)].w[k] = VecResult(c, f(VecInput(c, a.w[k]), VecInput(c, b.w[k])), a.w[k], b.w[k], 0);
}
template <typename F> inline void VecFloat1(Ppu& c, uint32_t i, F f)
{
    PPU_VEC_B;
    PPU_EACH(4) c.v[RT(i)].w[k] = VecResult(c, f(VecInput(c, b.w[k])), b.w[k], 0, 0);
}
PPU_OP op_vaddfp(Ppu& c, uint32_t i) { VecFloat2(c, i, [](float a, float b) { return a + b; }); }
PPU_OP op_vsubfp(Ppu& c, uint32_t i) { VecFloat2(c, i, [](float a, float b) { return a - b; }); }
// (+0 counts as larger than -0; with a not-a-number the result is one)
PPU_OP op_vmaxfp(Ppu& c, uint32_t i)
{
    VecFloat2(c, i, [](float a, float b) { return a != a || b != b ? a + b : a == b ? (std::signbit(a) ? b : a) : a > b ? a : b; });
}
PPU_OP op_vminfp(Ppu& c, uint32_t i)
{
    VecFloat2(c, i, [](float a, float b) { return a != a || b != b ? a + b : a == b ? (std::signbit(a) ? a : b) : a < b ? a : b; });
}
// a * c + b, and -(a * c - b), rounded once
PPU_OP op_vmaddfp(Ppu& c, uint32_t i)
{
    PPU_VEC_ABC;
    PPU_EACH(4) c.v[RT(i)].w[k] = VecResult(c, std::fmaf(VecInput(c, a.w[k]), VecInput(c, x.w[k]), VecInput(c, b.w[k])), a.w[k], b.w[k], x.w[k]);
}
PPU_OP op_vnmsubfp(Ppu& c, uint32_t i)
{
    PPU_VEC_ABC;
    PPU_EACH(4) c.v[RT(i)].w[k] = VecResult(c, -Finished(std::fmaf(VecInput(c, a.w[k]), VecInput(c, x.w[k]), -VecInput(c, b.w[k]))), a.w[k], b.w[k], x.w[k]);
}
PPU_OP op_vrefp(Ppu& c, uint32_t i) { VecFloat1(c, i, [](float b) { return 1.0f / b; }); }                       // unsettled
PPU_OP op_vrsqrtefp(Ppu& c, uint32_t i) { VecFloat1(c, i, [](float b) { return 1.0f / std::sqrt(b); }); }      // unsettled
PPU_OP op_vexptefp(Ppu& c, uint32_t i) { VecFloat1(c, i, [](float b) { return float(std::exp2(double(b))); }); } // unsettled
PPU_OP op_vlogefp(Ppu& c, uint32_t i) { VecFloat1(c, i, [](float b) { return float(std::log2(double(b))); }); }  // unsettled
inline float RoundWholeF(float v, uint32_t mode) { return std::copysign(float(RoundWhole(double(v), mode)), v); }
PPU_OP op_vrfin(Ppu& c, uint32_t i) { VecFloat1(c, i, [](float b) { return RoundWholeF(b, 0); }); }
PPU_OP op_vrfiz(Ppu& c, uint32_t i) { VecFloat1(c, i, [](float b) { return RoundWholeF(b, 1); }); }
PPU_OP op_vrfip(Ppu& c, uint32_t i) { VecFloat1(c, i, [](float b) { return RoundWholeF(b, 2); }); }
PPU_OP op_vrfim(Ppu& c, uint32_t i) { VecFloat1(c, i, [](float b) { return RoundWholeF(b, 3); }); }
// to and from whole numbers with RA's count of bits after the point
constexpr float PowerOfTwo(uint32_t n) { return std::bit_cast<float>((127 + n) << 23); }
PPU_OP op_vcfux(Ppu& c, uint32_t i) { PPU_VEC_B; PPU_EACH(4) c.v[RT(i)].f[k] = float(b.w[k]) / PowerOfTwo(RA(i)); }
PPU_OP op_vcfsx(Ppu& c, uint32_t i) { PPU_VEC_B; PPU_EACH(4) c.v[RT(i)].f[k] = float(b.sw[k]) / PowerOfTwo(RA(i)); }
template <typename T> inline void VecToWhole(Ppu& c, uint32_t i)
{
    PPU_VEC_B;
    constexpr double low = double(std::numeric_limits<T>::min()), high = double(std::numeric_limits<T>::max());
    PPU_EACH(4)
    {
        const double v = std::trunc(double(VecInput(c, b.w[k])) * PowerOfTwo(RA(i)));
        if (v < low || v > high) c.vscr |= kVscrSaturated;
        c.v[RT(i)].w[k] = v != v ? 0 : v < low ? uint32_t(std::numeric_limits<T>::min()) : v > high ? uint32_t(std::numeric_limits<T>::max()) : uint32_t(T(v));
    }
}
PPU_OP op_vctuxs(Ppu& c, uint32_t i) { VecToWhole<uint32_t>(c, i); }
PPU_OP op_vctsxs(Ppu& c, uint32_t i) { VecToWhole<int32_t>(c, i); }

// ---- comparing: all ones or all zeros per part; asked to, CR6 says "all" (8) or "none" (2)
inline void VecCompared(Ppu& c, uint32_t i, const Vec& t)
{
    c.v[RT(i)] = t;
    if (i & 0x400) c.cr[6] = uint8_t(((t.d[0] & t.d[1]) == ~0ull ? 8 : 0) | ((t.d[0] | t.d[1]) == 0 ? 2 : 0));
}
#define PPU_COMPARE(name, field, n, T, expression) \
    PPU_OP op_##name(Ppu& c, uint32_t i) { PPU_VEC_AB; Vec t; PPU_EACH(n) t.field[k] = (expression) ? T(~T(0)) : T(0); VecCompared(c, i, t); }
PPU_COMPARE(vcmpequb, b, 16, uint8_t, a.b[k] == b.b[k]) PPU_COMPARE(vcmpequh, h, 8, uint16_t, a.h[k] == b.h[k]) PPU_COMPARE(vcmpequw, w, 4, uint32_t, a.w[k] == b.w[k])
PPU_COMPARE(vcmpgtub, b, 16, uint8_t, a.b[k] > b.b[k]) PPU_COMPARE(vcmpgtuh, h, 8, uint16_t, a.h[k] > b.h[k]) PPU_COMPARE(vcmpgtuw, w, 4, uint32_t, a.w[k] > b.w[k])
PPU_COMPARE(vcmpgtsb, b, 16, uint8_t, a.sb[k] > b.sb[k]) PPU_COMPARE(vcmpgtsh, h, 8, uint16_t, a.sh[k] > b.sh[k]) PPU_COMPARE(vcmpgtsw, w, 4, uint32_t, a.sw[k] > b.sw[k])
PPU_COMPARE(vcmpeqfp, w, 4, uint32_t, VecInput(c, a.w[k]) == VecInput(c, b.w[k])) PPU_COMPARE(vcmpgefp, w, 4, uint32_t, VecInput(c, a.w[k]) >= VecInput(c, b.w[k]))
PPU_COMPARE(vcmpgtfp, w, 4, uint32_t, VecInput(c, a.w[k]) > VecInput(c, b.w[k]))
#undef PPU_COMPARE
// inside -b to b? The top two bits say above / below; CR6 only says "all inside"
PPU_OP op_vcmpbfp(Ppu& c, uint32_t i)
{
    PPU_VEC_AB;
    Vec t;
    PPU_EACH(4)
    {
        const float p = VecInput(c, a.w[k]), q = VecInput(c, b.w[k]);
        t.w[k] = (p <= q ? 0 : 0x80000000u) | (p >= -q ? 0 : 0x40000000u);
    }
    c.v[RT(i)] = t;
    if (i & 0x400) c.cr[6] = (t.d[0] | t.d[1]) == 0 ? 2 : 0;
}
#undef PPU_LANES
#undef PPU_LANES3
#undef PPU_EACH
#undef PPU_VEC_AB
#undef PPU_VEC_ABC
#undef PPU_VEC_B

// ---------------------------------------------------------------- control flow helpers
// Whether a bc / bclr / bcctr goes (BO says how, BI which condition bit); counts CTR down if asked to
inline __attribute__((always_inline)) bool BranchTaken(Ppu& c, uint32_t i)
{
    const uint32_t bo = RT(i);
    bool go = true;
    if (!(bo & 4))
    {
        c.ctr--;
        go = (c.ctr != 0) != bool(bo & 2);
    }
    return go && ((bo & 16) || CrBit(c, RA(i)) == bool(bo & 8));
}
// Whether a tw / td / twi / tdi strikes: programs use it as "this must never happen"
inline bool TrapStrikes(uint32_t to, int64_t a, int64_t b)
{
    return ((to & 16) && a < b) || ((to & 8) && a > b) || ((to & 4) && a == b) || ((to & 2) && uint64_t(a) < uint64_t(b))
        || ((to & 1) && uint64_t(a) > uint64_t(b));
}
} // namespace ps3
