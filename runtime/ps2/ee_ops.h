// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modified for RecompArch: what each instruction does follows PCSX2's interpreter (pcsx2/MMI.cpp,
// R5900OpcodeImpl.cpp and FPU.cpp at commit af2896354507, GPL-3.0+), rewritten; the odd corners
// taken from it are marked "PCSX2:". Checked against results recorded on a real PlayStation 2
// (ps2autotests; tools/ps2_test).
//
// WHAT THIS IS, IN PLAIN WORDS
// The meaning of every instruction of the PlayStation 2's main processor, one small function each.
// Code built from a game's disc calls these functions with the instruction word as a constant, and
// the compiler boils each call down to the few machine instructions it needs. The interpreter
// (ee_interp.h) calls the very same functions for code nobody could build ahead, so the two can't
// come to different results.
//
// Functions by kind (the flow column of tools/mips/r5900.py):
//   PLAIN    void op_x(State&, i)
//   TRAP     void op_x(State&, i)     may call State::trap, which may change s.pc
//   BRANCH   bool op_x(State&, i)     true: taken. The caller runs the delay slot and jumps
//   LIKELY   bool op_x(State&, i)     as BRANCH, the delay slot only when taken
//   JUMPREG  uint32_t op_x(State&, i) the address to go to
// Links (jal, jalr, bltzal...) are the caller's: it knows the address (Link below).
#pragma once
#include <cstdint>
#include <cstring>

#include "ee_float.h"

struct MipsCode; // the tables of compiled code (runtime/mips/mips_code.h)
namespace vu
{
struct Machine;
}

namespace ee
{
// A 128-bit register, seen as lanes of any size. Ordinary instructions use and write only d[0] and
// leave the upper half alone, as the hardware does.
union alignas(16) Reg
{
    uint64_t d[2];
    int64_t sd[2];
    uint32_t w[4];
    int32_t sw[4];
    uint16_t h[8];
    int16_t sh[8];
    uint8_t b[16];
    int8_t sb[16];
};

enum class Trap
{
    Syscall,
    Break,
    TrapIf,       // tge, teq... whose condition holds
    Overflow,     // add, addi, sub... whose result doesn't fit (addu and friends never trap)
    Eret,
    Unimplemented // an instruction this version can't run yet; `word` says which
};

struct State;

// What the processor sees of the machine. RAM and scratchpad are plain memory; everything else
// (hardware registers, BIOS, VU memory) goes through the two calls. size: 1, 2, 4, 8 or 16 bytes.
struct Bus
{
    uint8_t* ram = nullptr;     // 32 MB
    uint8_t* scratch = nullptr; // 16 KB at 0x70000000
    void* user = nullptr;
    void (*read)(void* user, uint32_t address, void* out, uint32_t size) = nullptr;
    void (*write)(void* user, uint32_t address, const void* in, uint32_t size) = nullptr;
    void (*catch_up)(void* user) = nullptr; // the rest of the machine does what it has to until the processor's time
    bool (*vu0_alone)(void* user) = nullptr; // true: nothing in the rest of the machine can touch vector unit 0 before the processor does something
};
inline constexpr uint32_t RAM_SIZE = 32u << 20, SCRATCH_SIZE = 16u << 10;

struct State
{
    Reg r[32];     // r[0] is always zero (writes to it are dropped)
    Reg hi, lo;    // the upper half is the second multiplier's
    uint32_t sa;   // shift amount of qfsrv, in bytes
    uint32_t f[32], acc, fcr31;
    bool acc_over; // the accumulator came from an overflow (see FMulAdd)
    uint32_t cop0[32];
    uint32_t pc;
    int64_t cycles;
    int64_t limit;    // compiled code comes back to the caller at this cycle at the latest (0: at once)
    int64_t steady;   // for loops that wait (EeWait in ee_mips.h): until when what their round has read stays as it is
    // Compiled code's part (runtime/mips/mips_state.h, mips_code.h):
    uint8_t* code_ok;     // which functions still match what is in memory
    uint32_t* code_move;  // how far each piece lies from where it was built for
    uint32_t interp_next; // not used here
    MipsCode* code;
    uint64_t interpreted; // instructions the interpreter ran
    Bus bus;
    vu::Machine* vu[2]; // the vector units (nullptr: not there, their instructions trap)
    void* user;
    void (*trap)(State& s, Trap what, uint32_t word);
};

// --- fields of an instruction word ---
static constexpr uint32_t RS(uint32_t i) { return (i >> 21) & 31; }
static constexpr uint32_t RT(uint32_t i) { return (i >> 16) & 31; }
static constexpr uint32_t RD(uint32_t i) { return (i >> 11) & 31; }
static constexpr uint32_t SA(uint32_t i) { return (i >> 6) & 31; }
static constexpr uint32_t UIMM(uint32_t i) { return i & 0xFFFF; }
static constexpr int32_t SIMM(uint32_t i) { return (int16_t)(i & 0xFFFF); }
static constexpr uint64_t Sext(uint32_t v) { return (uint64_t)(int64_t)(int32_t)v; }

static inline void Set64(State& s, uint32_t n, uint64_t v)
{
    if (n)
        s.r[n].d[0] = v;
}
static inline void Set32(State& s, uint32_t n, uint32_t v) { Set64(s, n, Sext(v)); }
static inline void Set128(State& s, uint32_t n, const Reg& v)
{
    if (n)
        s.r[n] = v;
}
static inline void Link(State& s, uint32_t n, uint32_t pc) { Set64(s, n, Sext(pc + 8)); }

// --- memory ---
// The first two gigabytes are the program's (0x0..., and 0x2... / 0x3... past the cache), 0x7... is the
// scratchpad, 0x8... and 0xA... the kernel's view of the same memory.
static inline uint8_t* Direct(State& s, uint32_t address)
{
    if ((address >> 28) == 7)
        return s.bus.scratch + (address & (SCRATCH_SIZE - 1));
    const uint32_t p = address & 0x1FFFFFFF;
    return p < RAM_SIZE ? s.bus.ram + p : nullptr;
}
// The same with the rare third view (0x3...), which compiled loads and stores leave to the slow way.
static inline uint8_t* Plain(State& s, uint32_t address)
{
    return address >> 28 == 3 && (address & 0x0FFFFFFF) < RAM_SIZE ? s.bus.ram + (address & 0x0FFFFFFF) : Direct(s, address);
}
// The rare way out, kept apart so that every load and store stays small in compiled code.
[[gnu::noinline, gnu::cold]] static inline void ReadElsewhere(State& s, uint32_t address, void* out, uint32_t size)
{
    if (const uint8_t* p = Plain(s, address))
        std::memcpy(out, p, size);
    else
    {
        const int64_t before = s.steady;
        s.steady = 0; // (a register: whoever answers knows better)
        s.bus.read(s.bus.user, address, out, size);
        s.steady = before < s.steady ? before : s.steady;
    }
}
[[gnu::noinline, gnu::cold]] static inline void WriteElsewhere(State& s, uint32_t address, const void* in, uint32_t size)
{
    if (uint8_t* p = Plain(s, address))
        std::memcpy(p, in, size);
    else
        s.bus.write(s.bus.user, address, in, size);
}
// An address that isn't a multiple of the size is an error on the console. That error isn't raised here;
// the low bits are dropped, so an access never reaches past the end of a memory.
template <typename T> static inline T Load(State& s, uint32_t address)
{
    T v;
    address &= ~(uint32_t)(sizeof(T) - 1);
    if (const uint8_t* p = Direct(s, address))
        std::memcpy(&v, p, sizeof(T));
    else
        ReadElsewhere(s, address, &v, sizeof(T));
    return v;
}
template <typename T> static inline void Store(State& s, uint32_t address, const T& v)
{
    address &= ~(uint32_t)(sizeof(T) - 1);
    if (uint8_t* p = Direct(s, address))
        std::memcpy(p, &v, sizeof(T));
    else
        WriteElsewhere(s, address, &v, sizeof(T));
}
static inline uint32_t Address(const State& s, uint32_t i) { return s.r[RS(i)].w[0] + (uint32_t)SIMM(i); }

// Shorthand for the many instructions of the same shape. RS_/RT_: the low 64 bits of the sources.
#define EE_FN(name) static inline void op_##name(State& s, uint32_t i)
#define EE_COND(name, cond) \
    static inline bool op_##name(State& s, uint32_t i) \
    { \
        const int64_t a = s.r[RS(i)].sd[0], b = s.r[RT(i)].sd[0]; \
        (void)b; \
        return cond; \
    }
#define EE_ALU32(name, expr) \
    EE_FN(name) \
    { \
        const uint32_t a = s.r[RS(i)].w[0], b = s.r[RT(i)].w[0], sa = SA(i); \
        (void)a, (void)b, (void)sa; \
        Set32(s, RD(i), (uint32_t)(expr)); \
    }
#define EE_ALU64(name, expr) \
    EE_FN(name) \
    { \
        const uint64_t a = s.r[RS(i)].d[0], b = s.r[RT(i)].d[0]; \
        const uint32_t sa = SA(i); \
        (void)a, (void)b, (void)sa; \
        Set64(s, RD(i), (uint64_t)(expr)); \
    }

// --- branches and jumps ---
EE_COND(beq, a == b)
EE_COND(bne, a != b)
EE_COND(blez, a <= 0)
EE_COND(bgtz, a > 0)
EE_COND(bltz, a < 0)
EE_COND(bgez, a >= 0)
EE_COND(beql, a == b)
EE_COND(bnel, a != b)
EE_COND(blezl, a <= 0)
EE_COND(bgtzl, a > 0)
EE_COND(bltzl, a < 0)
EE_COND(bgezl, a >= 0)
EE_COND(bltzal, a < 0)
EE_COND(bgezal, a >= 0)
EE_COND(bltzall, a < 0)
EE_COND(bgezall, a >= 0)
static inline uint32_t op_jr(State& s, uint32_t i) { return s.r[RS(i)].w[0]; }
static inline uint32_t op_jalr(State& s, uint32_t i) { return s.r[RS(i)].w[0]; }

// --- whole numbers ---
EE_FN(addiu) { Set32(s, RT(i), s.r[RS(i)].w[0] + (uint32_t)SIMM(i)); }
EE_FN(daddiu) { Set64(s, RT(i), s.r[RS(i)].d[0] + (uint64_t)(int64_t)SIMM(i)); }
EE_FN(slti) { Set64(s, RT(i), s.r[RS(i)].sd[0] < (int64_t)SIMM(i)); }
EE_FN(sltiu) { Set64(s, RT(i), s.r[RS(i)].d[0] < (uint64_t)(int64_t)SIMM(i)); }
EE_FN(andi) { Set64(s, RT(i), s.r[RS(i)].d[0] & UIMM(i)); }
EE_FN(ori) { Set64(s, RT(i), s.r[RS(i)].d[0] | UIMM(i)); }
EE_FN(xori) { Set64(s, RT(i), s.r[RS(i)].d[0] ^ UIMM(i)); }
EE_FN(lui) { Set32(s, RT(i), UIMM(i) << 16); }
EE_ALU32(sll, b << sa)
EE_ALU32(srl, b >> sa)
EE_ALU32(sra, (int32_t)b >> sa)
EE_ALU32(sllv, b << (a & 31))
EE_ALU32(srlv, b >> (a & 31))
EE_ALU32(srav, (int32_t)b >> (a & 31))
EE_ALU32(addu, a + b)
EE_ALU32(subu, a - b)
EE_ALU64(and, a & b)
EE_ALU64(or, a | b)
EE_ALU64(xor, a ^ b)
EE_ALU64(nor, ~(a | b))
EE_ALU64(slt, (int64_t)a < (int64_t)b)
EE_ALU64(sltu, a < b)
EE_ALU64(daddu, a + b)
EE_ALU64(dsubu, a - b)
EE_ALU64(dsllv, b << (a & 63))
EE_ALU64(dsrlv, b >> (a & 63))
EE_ALU64(dsrav, (int64_t)b >> (a & 63))
EE_ALU64(dsll, b << sa)
EE_ALU64(dsrl, b >> sa)
EE_ALU64(dsra, (int64_t)b >> sa)
EE_ALU64(dsll32, b << (sa + 32))
EE_ALU64(dsrl32, b >> (sa + 32))
EE_ALU64(dsra32, (int64_t)b >> (sa + 32))
EE_FN(movz)
{
    if (s.r[RT(i)].d[0] == 0)
        Set64(s, RD(i), s.r[RS(i)].d[0]);
}
EE_FN(movn)
{
    if (s.r[RT(i)].d[0] != 0)
        Set64(s, RD(i), s.r[RS(i)].d[0]);
}

// Additions that trap when the result doesn't fit; the register is then left as it was.
template <typename T> static inline void Checked(State& s, uint32_t i, uint32_t n, T a, T b, bool subtract)
{
    T v;
    if (subtract ? __builtin_sub_overflow(a, b, &v) : __builtin_add_overflow(a, b, &v))
        s.trap(s, Trap::Overflow, i);
    else
        Set64(s, n, (uint64_t)(int64_t)v);
}
EE_FN(add) { Checked<int32_t>(s, i, RD(i), s.r[RS(i)].sw[0], s.r[RT(i)].sw[0], false); }
EE_FN(addi) { Checked<int32_t>(s, i, RT(i), s.r[RS(i)].sw[0], SIMM(i), false); }
EE_FN(sub) { Checked<int32_t>(s, i, RD(i), s.r[RS(i)].sw[0], s.r[RT(i)].sw[0], true); }
EE_FN(dadd) { Checked<int64_t>(s, i, RD(i), s.r[RS(i)].sd[0], s.r[RT(i)].sd[0], false); }
EE_FN(daddi) { Checked<int64_t>(s, i, RT(i), s.r[RS(i)].sd[0], SIMM(i), false); }
EE_FN(dsub) { Checked<int64_t>(s, i, RD(i), s.r[RS(i)].sd[0], s.r[RT(i)].sd[0], true); }

// --- multiplier and divider. `half`: 0 the first one, 1 the second (mult1...), in the upper half of
// HI and LO. Results are 32 bits, sign-extended, also those of the unsigned forms. ---
static inline void SetHiLo(State& s, uint32_t half, uint32_t hi, uint32_t lo)
{
    s.lo.d[half] = Sext(lo);
    s.hi.d[half] = Sext(hi);
}
static inline void Multiply(State& s, uint32_t i, uint32_t half, bool is_signed, bool accumulate)
{
    const Reg &a = s.r[RS(i)], &b = s.r[RT(i)];
    uint64_t v = is_signed ? (uint64_t)((int64_t)a.sw[0] * b.sw[0]) : (uint64_t)a.w[0] * b.w[0];
    if (accumulate)
        v += (uint64_t)s.hi.w[half * 2] << 32 | s.lo.w[half * 2];
    SetHiLo(s, half, (uint32_t)(v >> 32), (uint32_t)v);
    Set64(s, RD(i), s.lo.d[half]);
}
// Dividing by zero gives -1 (or 1 for a negative number) and the dividend as the rest.
static inline void DivideWords(int32_t a, int32_t b, uint32_t& quotient, uint32_t& rest)
{
    if (b == 0)
        quotient = a < 0 ? 1u : ~0u, rest = (uint32_t)a;
    else if (b == -1)
        quotient = 0u - (uint32_t)a, rest = 0; // also -2^31 / -1, which a PC traps on
    else
        quotient = (uint32_t)(a / b), rest = (uint32_t)(a % b);
}
static inline void Divide(State& s, uint32_t i, uint32_t half, uint32_t lane, bool is_signed)
{
    const Reg &a = s.r[RS(i)], &b = s.r[RT(i)];
    uint32_t q, r;
    if (is_signed)
        DivideWords(a.sw[lane], b.sw[lane], q, r);
    else if (b.w[lane] == 0)
        q = ~0u, r = a.w[lane];
    else
        q = a.w[lane] / b.w[lane], r = a.w[lane] % b.w[lane];
    SetHiLo(s, half, r, q);
}
EE_FN(mult) { Multiply(s, i, 0, true, false); }
EE_FN(multu) { Multiply(s, i, 0, false, false); }
EE_FN(mult1) { Multiply(s, i, 1, true, false); }
EE_FN(multu1) { Multiply(s, i, 1, false, false); }
EE_FN(madd) { Multiply(s, i, 0, true, true); }
EE_FN(maddu) { Multiply(s, i, 0, false, true); }
EE_FN(madd1) { Multiply(s, i, 1, true, true); }
EE_FN(maddu1) { Multiply(s, i, 1, false, true); }
EE_FN(div) { Divide(s, i, 0, 0, true); }
EE_FN(divu) { Divide(s, i, 0, 0, false); }
EE_FN(div1) { Divide(s, i, 1, 0, true); }
EE_FN(divu1) { Divide(s, i, 1, 0, false); }
EE_FN(mfhi) { Set64(s, RD(i), s.hi.d[0]); }
EE_FN(mflo) { Set64(s, RD(i), s.lo.d[0]); }
EE_FN(mfhi1) { Set64(s, RD(i), s.hi.d[1]); }
EE_FN(mflo1) { Set64(s, RD(i), s.lo.d[1]); }
EE_FN(mthi) { s.hi.d[0] = s.r[RS(i)].d[0]; }
EE_FN(mtlo) { s.lo.d[0] = s.r[RS(i)].d[0]; }
EE_FN(mthi1) { s.hi.d[1] = s.r[RS(i)].d[0]; }
EE_FN(mtlo1) { s.lo.d[1] = s.r[RS(i)].d[0]; }
EE_FN(mfsa) { Set64(s, RD(i), s.sa); }
EE_FN(mtsa) { s.sa = s.r[RS(i)].w[0] & 15; } // four bits, as the console reads them back
EE_FN(mtsab) { s.sa = (s.r[RS(i)].w[0] & 15) ^ (UIMM(i) & 15); }
EE_FN(mtsah) { s.sa = ((s.r[RS(i)].w[0] & 7) ^ (UIMM(i) & 7)) << 1; }

// --- loads and stores ---
EE_FN(lb) { Set64(s, RT(i), (uint64_t)(int64_t)Load<int8_t>(s, Address(s, i))); }
EE_FN(lbu) { Set64(s, RT(i), Load<uint8_t>(s, Address(s, i))); }
EE_FN(lh) { Set64(s, RT(i), (uint64_t)(int64_t)Load<int16_t>(s, Address(s, i))); }
EE_FN(lhu) { Set64(s, RT(i), Load<uint16_t>(s, Address(s, i))); }
EE_FN(lw) { Set32(s, RT(i), Load<uint32_t>(s, Address(s, i))); }
EE_FN(lwu) { Set64(s, RT(i), Load<uint32_t>(s, Address(s, i))); }
EE_FN(ld) { Set64(s, RT(i), Load<uint64_t>(s, Address(s, i))); }
EE_FN(lq) { Set128(s, RT(i), Load<Reg>(s, Address(s, i) & ~15u)); }
EE_FN(sb) { Store<uint8_t>(s, Address(s, i), s.r[RT(i)].b[0]); }
EE_FN(sh) { Store<uint16_t>(s, Address(s, i), s.r[RT(i)].h[0]); }
EE_FN(sw) { Store<uint32_t>(s, Address(s, i), s.r[RT(i)].w[0]); }
EE_FN(sd) { Store<uint64_t>(s, Address(s, i), s.r[RT(i)].d[0]); }
EE_FN(sq) { Store<Reg>(s, Address(s, i) & ~15u, s.r[RT(i)]); }
// The unaligned pairs: "left" fills the register's upper bytes up to the address, "right" the lower
// bytes from it.
EE_FN(lwl)
{
    const uint32_t at = Address(s, i), n = 24 - (at & 3) * 8, m = Load<uint32_t>(s, at & ~3u);
    Set32(s, RT(i), m << n | (s.r[RT(i)].w[0] & ((1u << n) - 1)));
}
EE_FN(lwr)
{
    const uint32_t at = Address(s, i), n = (at & 3) * 8, m = Load<uint32_t>(s, at & ~3u);
    if (n == 0) // a whole word: extended like lw
        Set32(s, RT(i), m);
    else if (RT(i)) // else the upper half stays
        s.r[RT(i)].w[0] = m >> n | (s.r[RT(i)].w[0] & ~(~0u >> n));
}
EE_FN(ldl)
{
    const uint32_t at = Address(s, i), n = 56 - (at & 7) * 8;
    const uint64_t m = Load<uint64_t>(s, at & ~7u);
    Set64(s, RT(i), m << n | (s.r[RT(i)].d[0] & ((1ull << n) - 1)));
}
EE_FN(ldr)
{
    const uint32_t at = Address(s, i), n = (at & 7) * 8;
    const uint64_t m = Load<uint64_t>(s, at & ~7u);
    Set64(s, RT(i), n == 0 ? m : m >> n | (s.r[RT(i)].d[0] & ~(~0ull >> n)));
}
EE_FN(swl)
{
    const uint32_t at = Address(s, i), n = 24 - (at & 3) * 8, m = Load<uint32_t>(s, at & ~3u);
    Store<uint32_t>(s, at & ~3u, s.r[RT(i)].w[0] >> n | (m & ~(~0u >> n)));
}
EE_FN(swr)
{
    const uint32_t at = Address(s, i), n = (at & 3) * 8, m = Load<uint32_t>(s, at & ~3u);
    Store<uint32_t>(s, at & ~3u, s.r[RT(i)].w[0] << n | (m & ((1u << n) - 1)));
}
EE_FN(sdl)
{
    const uint32_t at = Address(s, i), n = 56 - (at & 7) * 8;
    const uint64_t m = Load<uint64_t>(s, at & ~7u);
    Store<uint64_t>(s, at & ~7u, s.r[RT(i)].d[0] >> n | (m & ~(~0ull >> n)));
}
EE_FN(sdr)
{
    const uint32_t at = Address(s, i), n = (at & 7) * 8;
    const uint64_t m = Load<uint64_t>(s, at & ~7u);
    Store<uint64_t>(s, at & ~7u, s.r[RT(i)].d[0] << n | (m & ((1ull << n) - 1)));
}
EE_FN(cache) { (void)s, (void)i; } // memory is always up to date here
EE_FN(pref) { (void)s, (void)i; }
EE_FN(sync) { (void)s, (void)i; }

// --- the multimedia set: the same small calculation on every lane of a 128-bit register ---
// EE_LANES: d.<lane>[n] = expr for every n, with a = rs, b = rt.
#define EE_LANES(name, lane, count, expr) \
    EE_FN(name) \
    { \
        const Reg a = s.r[RS(i)], b = s.r[RT(i)]; \
        const uint32_t sa = SA(i); \
        (void)a, (void)b, (void)sa; \
        Reg d; \
        for (int n = 0; n < count; n++) \
            d.lane[n] = (expr); \
        Set128(s, RD(i), d); \
    }
template <typename T> static constexpr T Clamp(int64_t v, int64_t low, int64_t high)
{
    return (T)(v < low ? low : v > high ? high : v);
}
static constexpr int8_t ClampB(int64_t v) { return Clamp<int8_t>(v, -0x80, 0x7F); }
static constexpr int16_t ClampH(int64_t v) { return Clamp<int16_t>(v, -0x8000, 0x7FFF); }
static constexpr int32_t ClampW(int64_t v) { return Clamp<int32_t>(v, INT32_MIN, INT32_MAX); }
EE_LANES(paddb, b, 16, (uint8_t)(a.b[n] + b.b[n]))
EE_LANES(paddh, h, 8, (uint16_t)(a.h[n] + b.h[n]))
EE_LANES(paddw, w, 4, a.w[n] + b.w[n])
EE_LANES(psubb, b, 16, (uint8_t)(a.b[n] - b.b[n]))
EE_LANES(psubh, h, 8, (uint16_t)(a.h[n] - b.h[n]))
EE_LANES(psubw, w, 4, a.w[n] - b.w[n])
EE_LANES(paddsb, sb, 16, ClampB(a.sb[n] + b.sb[n]))
EE_LANES(paddsh, sh, 8, ClampH(a.sh[n] + b.sh[n]))
EE_LANES(paddsw, sw, 4, ClampW((int64_t)a.sw[n] + b.sw[n]))
EE_LANES(psubsb, sb, 16, ClampB(a.sb[n] - b.sb[n]))
EE_LANES(psubsh, sh, 8, ClampH(a.sh[n] - b.sh[n]))
EE_LANES(psubsw, sw, 4, ClampW((int64_t)a.sw[n] - b.sw[n]))
EE_LANES(paddub, b, 16, Clamp<uint8_t>(a.b[n] + b.b[n], 0, 0xFF))
EE_LANES(padduh, h, 8, Clamp<uint16_t>(a.h[n] + b.h[n], 0, 0xFFFF))
EE_LANES(padduw, w, 4, Clamp<uint32_t>((int64_t)a.w[n] + b.w[n], 0, 0xFFFFFFFF))
EE_LANES(psubub, b, 16, Clamp<uint8_t>(a.b[n] - b.b[n], 0, 0xFF))
EE_LANES(psubuh, h, 8, Clamp<uint16_t>(a.h[n] - b.h[n], 0, 0xFFFF))
EE_LANES(psubuw, w, 4, Clamp<uint32_t>((int64_t)a.w[n] - b.w[n], 0, 0xFFFFFFFF))
EE_LANES(padsbh, h, 8, (uint16_t)(n < 4 ? a.h[n] - b.h[n] : a.h[n] + b.h[n]))
EE_LANES(pcgtb, b, 16, a.sb[n] > b.sb[n] ? 0xFF : 0)
EE_LANES(pcgth, h, 8, a.sh[n] > b.sh[n] ? 0xFFFF : 0)
EE_LANES(pcgtw, w, 4, a.sw[n] > b.sw[n] ? ~0u : 0)
EE_LANES(pceqb, b, 16, a.b[n] == b.b[n] ? 0xFF : 0)
EE_LANES(pceqh, h, 8, a.h[n] == b.h[n] ? 0xFFFF : 0)
EE_LANES(pceqw, w, 4, a.w[n] == b.w[n] ? ~0u : 0)
EE_LANES(pmaxh, sh, 8, a.sh[n] > b.sh[n] ? a.sh[n] : b.sh[n])
EE_LANES(pmaxw, sw, 4, a.sw[n] > b.sw[n] ? a.sw[n] : b.sw[n])
EE_LANES(pminh, sh, 8, a.sh[n] < b.sh[n] ? a.sh[n] : b.sh[n])
EE_LANES(pminw, sw, 4, a.sw[n] < b.sw[n] ? a.sw[n] : b.sw[n])
EE_LANES(pabsh, sh, 8, ClampH(b.sh[n] < 0 ? -b.sh[n] : b.sh[n]))
EE_LANES(pabsw, sw, 4, ClampW(b.sw[n] < 0 ? -(int64_t)b.sw[n] : b.sw[n]))
EE_LANES(pand, d, 2, a.d[n] & b.d[n])
EE_LANES(por, d, 2, a.d[n] | b.d[n])
EE_LANES(pxor, d, 2, a.d[n] ^ b.d[n])
EE_LANES(pnor, d, 2, ~(a.d[n] | b.d[n]))
EE_LANES(psllh, h, 8, (uint16_t)(b.h[n] << (sa & 15)))
EE_LANES(psrlh, h, 8, (uint16_t)(b.h[n] >> (sa & 15)))
EE_LANES(psrah, sh, 8, (int16_t)(b.sh[n] >> (sa & 15)))
EE_LANES(psllw, w, 4, b.w[n] << sa)
EE_LANES(psrlw, w, 4, b.w[n] >> sa)
EE_LANES(psraw, sw, 4, b.sw[n] >> sa)
EE_LANES(psllvw, d, 2, Sext(b.w[n * 2] << (a.w[n * 2] & 31)))
EE_LANES(psrlvw, d, 2, Sext(b.w[n * 2] >> (a.w[n * 2] & 31)))
EE_LANES(psravw, d, 2, Sext((uint32_t)(b.sw[n * 2] >> (a.w[n * 2] & 31))))
// Rearranging lanes
EE_LANES(pextlb, b, 16, (n & 1 ? a : b).b[n / 2])
EE_LANES(pextlh, h, 8, (n & 1 ? a : b).h[n / 2])
EE_LANES(pextlw, w, 4, (n & 1 ? a : b).w[n / 2])
EE_LANES(pextub, b, 16, (n & 1 ? a : b).b[8 + n / 2])
EE_LANES(pextuh, h, 8, (n & 1 ? a : b).h[4 + n / 2])
EE_LANES(pextuw, w, 4, (n & 1 ? a : b).w[2 + n / 2])
EE_LANES(ppacb, b, 16, (n < 8 ? b : a).b[n * 2 % 16])
EE_LANES(ppach, h, 8, (n < 4 ? b : a).h[n * 2 % 8])
EE_LANES(ppacw, w, 4, (n < 2 ? b : a).w[n * 2 % 4])
EE_LANES(pcpyld, d, 2, (n ? a : b).d[0])
EE_LANES(pcpyud, d, 2, (n ? b : a).d[1])
EE_LANES(pcpyh, h, 8, b.h[n & 4])
EE_LANES(pinth, h, 8, n & 1 ? a.h[4 + n / 2] : b.h[n / 2])
EE_LANES(pinteh, h, 8, (n & 1 ? a : b).h[n & 6])
EE_LANES(pexeh, h, 8, b.h[(n & 1) ? n : n ^ 2])
EE_LANES(prevh, h, 8, b.h[n ^ 3])
EE_LANES(pexch, h, 8, b.h[(n & 3) == 1 || (n & 3) == 2 ? n ^ 3 : n])
EE_LANES(pexew, w, 4, b.w[(n & 1) ? n : n ^ 2])
EE_LANES(pexcw, w, 4, b.w[n == 1 || n == 2 ? n ^ 3 : n])
EE_LANES(prot3w, w, 4, b.w[n == 3 ? 3 : (n + 1) % 3])
EE_LANES(pext5, w, 4,
         (b.w[n] & 0x1F) << 3 | (b.w[n] & 0x3E0) << 6 | (b.w[n] & 0x7C00) << 9 | (b.w[n] & 0x8000) << 16)
EE_LANES(ppac5, w, 4,
         (b.w[n] >> 3 & 0x1F) | (b.w[n] >> 6 & 0x3E0) | (b.w[n] >> 9 & 0x7C00) | (b.w[n] >> 16 & 0x8000))
// How many bits after the sign bit equal it, for the two low words; the upper half stays.
EE_FN(plzcw)
{
    const uint32_t a0 = s.r[RS(i)].w[0], a1 = s.r[RS(i)].w[1];
    auto count = [](uint32_t v) -> uint32_t { return (uint32_t)__builtin_clrsb((int32_t)v); };
    Set64(s, RD(i), (uint64_t)count(a1) << 32 | count(a0));
}
// The 256 bits rs:rt shifted right by SA bytes, the low half of it.
EE_FN(qfsrv)
{
    uint8_t both[32];
    std::memcpy(both, &s.r[RT(i)], 16);
    std::memcpy(both + 16, &s.r[RS(i)], 16);
    Reg d;
    std::memcpy(&d, both + s.sa, 16);
    Set128(s, RD(i), d);
}
EE_FN(pmfhi) { Set128(s, RD(i), s.hi); }
EE_FN(pmflo) { Set128(s, RD(i), s.lo); }
EE_FN(pmthi) { s.hi = s.r[RS(i)]; }
EE_FN(pmtlo) { s.lo = s.r[RS(i)]; }
EE_FN(pmfhl)
{
    const Reg hi = s.hi, lo = s.lo;
    Reg d = s.r[RD(i)];
    switch (SA(i))
    {
    case 0: // .lw
        d.w[0] = lo.w[0], d.w[1] = hi.w[0], d.w[2] = lo.w[2], d.w[3] = hi.w[2];
        break;
    case 1: // .uw
        d.w[0] = lo.w[1], d.w[1] = hi.w[1], d.w[2] = lo.w[3], d.w[3] = hi.w[3];
        break;
    case 2: // .slw: HI:LO as one number, kept within 32 bits
        for (int n = 0; n < 2; n++)
            d.sd[n] = ClampW((int64_t)((uint64_t)hi.w[n * 2] << 32 | lo.w[n * 2]));
        break;
    case 3: // .lh
        for (int n = 0; n < 8; n++)
            d.h[n] = (n & 2 ? hi : lo).h[(n & 4) + (n & 1) * 2];
        break;
    case 4: // .sh
        for (int n = 0; n < 8; n++)
            d.sh[n] = ClampH((n & 2 ? hi : lo).sw[(n & 4) / 2 + (n & 1)]);
        break;
    default:
        break;
    }
    Set128(s, RD(i), d);
}
EE_FN(pmthl)
{
    if (SA(i) != 0)
        return;
    const Reg a = s.r[RS(i)];
    s.lo.w[0] = a.w[0], s.hi.w[0] = a.w[1], s.lo.w[2] = a.w[2], s.hi.w[2] = a.w[3];
}
// rd after the parallel multiplications: the words LO0 HI0 LO2 HI2.
static inline void SetFromHiLo(State& s, uint32_t i)
{
    const Reg d = {.w = {s.lo.w[0], s.hi.w[0], s.lo.w[2], s.hi.w[2]}};
    Set128(s, RD(i), d);
}
EE_FN(pmultw)
{
    const Reg a = s.r[RS(i)], b = s.r[RT(i)];
    for (uint32_t n = 0; n < 2; n++)
    {
        const uint64_t v = (uint64_t)((int64_t)a.sw[n * 2] * b.sw[n * 2]);
        SetHiLo(s, n, (uint32_t)(v >> 32), (uint32_t)v);
    }
    SetFromHiLo(s, i);
}
EE_FN(pmultuw)
{
    const Reg a = s.r[RS(i)], b = s.r[RT(i)];
    for (uint32_t n = 0; n < 2; n++)
    {
        const uint64_t v = (uint64_t)a.w[n * 2] * b.w[n * 2];
        SetHiLo(s, n, (uint32_t)(v >> 32), (uint32_t)v);
    }
    SetFromHiLo(s, i);
}
EE_FN(pmadduw)
{
    const Reg a = s.r[RS(i)], b = s.r[RT(i)];
    for (uint32_t n = 0; n < 2; n++)
    {
        const uint64_t v = ((uint64_t)s.hi.w[n * 2] << 32 | s.lo.w[n * 2]) + (uint64_t)a.w[n * 2] * b.w[n * 2];
        SetHiLo(s, n, (uint32_t)(v >> 32), (uint32_t)v);
    }
    SetFromHiLo(s, i);
}
// PCSX2: the signed word forms don't carry from LO into HI, and HI is off in a way that a division by
// 2^32 - 1 reproduces; pmaddw's low half also adds 0x70000000 for some values of rt.
EE_FN(pmaddw)
{
    const Reg a = s.r[RS(i)], b = s.r[RT(i)];
    for (uint32_t n = 0; n < 2; n++)
    {
        const int32_t x = a.sw[n * 2], y = b.sw[n * 2];
        const int64_t product = (int64_t)x * y;
        int64_t high = (int64_t)((uint64_t)product + ((uint64_t)s.hi.w[n * 2] << 32));
        if (n == 0 && ((y & 0x7FFFFFFF) == 0 || (y & 0x7FFFFFFF) == 0x7FFFFFFF) && x != y)
            high = (int64_t)((uint64_t)high + 0x70000000u);
        SetHiLo(s, n, (uint32_t)(high / 4294967295LL), (uint32_t)product + s.lo.w[n * 2]);
    }
    SetFromHiLo(s, i);
}
EE_FN(pmsubw)
{
    const Reg a = s.r[RS(i)], b = s.r[RT(i)];
    for (uint32_t n = 0; n < 2; n++)
    {
        const int64_t product = (int64_t)a.sw[n * 2] * b.sw[n * 2];
        const int64_t high = (int64_t)(((uint64_t)s.hi.w[n * 2] << 32) - (uint64_t)product);
        SetHiLo(s, n, (uint32_t)(high / 4294967295LL), s.lo.w[n * 2] - (uint32_t)product);
    }
    SetFromHiLo(s, i);
}
// Eight halfword products; numbers 0 1 4 5 go to LO, 2 3 6 7 to HI.
static inline uint32_t& Product(State& s, int n) { return (n & 2 ? s.hi : s.lo).w[(n & 4) / 2 + (n & 1)]; }
EE_FN(pmulth)
{
    const Reg a = s.r[RS(i)], b = s.r[RT(i)];
    for (int n = 0; n < 8; n++)
        Product(s, n) = (uint32_t)(a.sh[n] * b.sh[n]);
    SetFromHiLo(s, i);
}
EE_FN(pmaddh)
{
    const Reg a = s.r[RS(i)], b = s.r[RT(i)];
    for (int n = 0; n < 8; n++)
        Product(s, n) += (uint32_t)(a.sh[n] * b.sh[n]);
    SetFromHiLo(s, i);
}
EE_FN(pmsubh)
{
    const Reg a = s.r[RS(i)], b = s.r[RT(i)];
    for (int n = 0; n < 8; n++)
        Product(s, n) -= (uint32_t)(a.sh[n] * b.sh[n]);
    SetFromHiLo(s, i);
}
// PCSX2: the odd words of HI and LO, which the manual calls undefined, hold the first product
// (phmadh) or its opposite bits (phmsbh).
EE_FN(phmadh)
{
    const Reg a = s.r[RS(i)], b = s.r[RT(i)];
    for (int n = 0; n < 8; n += 2)
    {
        const uint32_t first = (uint32_t)(a.sh[n + 1] * b.sh[n + 1]);
        Product(s, n) = first + (uint32_t)(a.sh[n] * b.sh[n]);
        Product(s, n + 1) = first;
    }
    SetFromHiLo(s, i);
}
EE_FN(phmsbh)
{
    const Reg a = s.r[RS(i)], b = s.r[RT(i)];
    for (int n = 0; n < 8; n += 2)
    {
        const uint32_t first = (uint32_t)(a.sh[n + 1] * b.sh[n + 1]);
        Product(s, n) = first - (uint32_t)(a.sh[n] * b.sh[n]);
        Product(s, n + 1) = ~first;
    }
    SetFromHiLo(s, i);
}
EE_FN(pdivw)
{
    Divide(s, i, 0, 0, true);
    Divide(s, i, 1, 2, true);
}
EE_FN(pdivuw)
{
    Divide(s, i, 0, 0, false);
    Divide(s, i, 1, 2, false);
}
EE_FN(pdivbw) // four words by one halfword
{
    const Reg a = s.r[RS(i)];
    const int16_t b = s.r[RT(i)].sh[0];
    for (int n = 0; n < 4; n++)
        DivideWords(a.sw[n], b, s.lo.w[n], s.hi.w[n]);
}

// --- system control ---
inline constexpr uint32_t COP0_COUNT = 9, COP0_STATUS = 12, COP0_EPC = 14, COP0_ERROR_EPC = 30, STATUS_IE = 1, STATUS_EXL = 2, STATUS_ERL = 4, STATUS_EIE = 0x10000;
EE_FN(mfc0) { Set32(s, RT(i), RD(i) == COP0_COUNT ? (uint32_t)s.cycles : s.cop0[RD(i)]); }
EE_FN(mtc0) { s.cop0[RD(i)] = s.r[RT(i)].w[0]; }
EE_FN(ei) { (void)i, s.cop0[COP0_STATUS] |= STATUS_EIE; }
EE_FN(di) { (void)i, s.cop0[COP0_STATUS] &= ~STATUS_EIE; }
// The address translation table: games run with the BIOS's fixed one, which Direct() has built in.
EE_FN(tlbr) { (void)s, (void)i; }
EE_FN(tlbwi) { (void)s, (void)i; }
EE_FN(tlbwr) { (void)s, (void)i; }
EE_FN(tlbp) { (void)s, (void)i; }
EE_FN(syscall) { s.trap(s, Trap::Syscall, i); }
EE_FN(break) { s.trap(s, Trap::Break, i); }
EE_FN(eret) { s.trap(s, Trap::Eret, i); }
#define EE_TRAPIF(name, cond) \
    EE_FN(name) \
    { \
        const int64_t a = s.r[RS(i)].sd[0], b = s.r[RT(i)].sd[0], imm = SIMM(i); \
        (void)b, (void)imm; \
        if (cond) \
            s.trap(s, Trap::TrapIf, i); \
    }
EE_TRAPIF(tge, a >= b)
EE_TRAPIF(tgeu, (uint64_t)a >= (uint64_t)b)
EE_TRAPIF(tlt, a < b)
EE_TRAPIF(tltu, (uint64_t)a < (uint64_t)b)
EE_TRAPIF(teq, a == b)
EE_TRAPIF(tne, a != b)
EE_TRAPIF(tgei, a >= imm)
EE_TRAPIF(tgeiu, (uint64_t)a >= (uint64_t)imm)
EE_TRAPIF(tlti, a < imm)
EE_TRAPIF(tltiu, (uint64_t)a < (uint64_t)imm)
EE_TRAPIF(teqi, a == imm)
EE_TRAPIF(tnei, a != imm)

// --- the floating-point unit (the numbers themselves: ee_float.h) ---
// Control register 31: C the last comparison; I, D, O, U what the last calculation ran into, and the
// same again as "since last cleared" bits.
inline constexpr uint32_t FCR_C = 0x800000, FCR_I = 0x20000, FCR_D = 0x10000, FCR_O = 0x8000, FCR_U = 0x4000,
                          FCR_SI = 0x40, FCR_SD = 0x20, FCR_SO = 0x10, FCR_SU = 0x08;
EE_COND(bc1f, ((void)a, !(s.fcr31 & FCR_C)))
EE_COND(bc1t, ((void)a, (s.fcr31 & FCR_C) != 0))
EE_COND(bc1fl, ((void)a, !(s.fcr31 & FCR_C)))
EE_COND(bc1tl, ((void)a, (s.fcr31 & FCR_C) != 0))
static inline uint32_t FlagOU(State& s, FloatResult r) // add, sub, mul and their relatives
{
    s.fcr31 &= ~(FCR_O | FCR_U);
    if (r.flags & F_OVER)
        s.fcr31 |= FCR_O | FCR_SO;
    if (r.flags & F_UNDER)
        s.fcr31 |= FCR_U | FCR_SU;
    return r.v;
}
static inline uint32_t FlagID(State& s, FloatResult r) // div, sqrt, rsqrt
{
    s.fcr31 &= ~(FCR_I | FCR_D);
    if (r.flags & F_INVALID)
        s.fcr31 |= FCR_I | FCR_SI;
    if (r.flags & F_DIVZERO)
        s.fcr31 |= FCR_D | FCR_SD;
    return r.v;
}
static inline void SetAcc(State& s, FloatResult r)
{
    s.acc = FlagOU(s, r);
    s.acc_over = (r.flags & F_OVER) != 0;
}
#define FS_ s.f[RD(i)]
#define FT_ s.f[RT(i)]
#define FD_ s.f[SA(i)]
EE_FN(mfc1) { Set32(s, RT(i), FS_); }
EE_FN(mtc1) { FS_ = s.r[RT(i)].w[0]; }
EE_FN(cfc1) { Set32(s, RT(i), RD(i) >= 16 ? (s.fcr31 & 0x0083C078) | 0x01000001 : 0x2E30); }
EE_FN(ctc1)
{
    if (RD(i) == 31)
        s.fcr31 = s.r[RT(i)].w[0];
}
EE_FN(lwc1) { FT_ = Load<uint32_t>(s, Address(s, i)); }
EE_FN(swc1) { Store<uint32_t>(s, Address(s, i), FT_); }
EE_FN(add_s) { FD_ = FlagOU(s, FAdd(FS_, FT_)); }
EE_FN(sub_s) { FD_ = FlagOU(s, FSub(FS_, FT_)); }
EE_FN(mul_s) { FD_ = FlagOU(s, FMul(FS_, FT_)); }
EE_FN(adda_s) { SetAcc(s, FAdd(FS_, FT_)); }
EE_FN(suba_s) { SetAcc(s, FSub(FS_, FT_)); }
EE_FN(mula_s) { SetAcc(s, FMul(FS_, FT_)); }
EE_FN(madd_s) { FD_ = FlagOU(s, FMulAdd(s.acc, s.acc_over, FS_, FT_, false)); }
EE_FN(msub_s) { FD_ = FlagOU(s, FMulAdd(s.acc, s.acc_over, FS_, FT_, true)); }
EE_FN(madda_s) { SetAcc(s, FMulAdd(s.acc, s.acc_over, FS_, FT_, false)); }
EE_FN(msuba_s) { SetAcc(s, FMulAdd(s.acc, s.acc_over, FS_, FT_, true)); }
EE_FN(div_s) { FD_ = FlagID(s, FDiv(FS_, FT_)); }
EE_FN(sqrt_s) { FD_ = FlagID(s, FSqrt(FT_)); }
EE_FN(rsqrt_s) { FD_ = FlagID(s, FRsqrt(FS_, FT_)); }
EE_FN(mov_s) { FD_ = FS_; }
EE_FN(abs_s) { FD_ = FlagOU(s, {FS_ & 0x7FFFFFFF, F_GOOD}); }
EE_FN(neg_s) { FD_ = FlagOU(s, {FS_ ^ FSIGN, F_GOOD}); }
// Bigger and smaller compare the bits as signed whole numbers, so denormals keep their order.
static inline uint32_t FBigger(uint32_t a, uint32_t b)
{
    const int32_t x = (int32_t)a, y = (int32_t)b;
    return (x < 0 && y < 0) == (x > y) ? b : a;
}
EE_FN(max_s) { FD_ = FlagOU(s, {FBigger(FS_, FT_), F_GOOD}); }
EE_FN(min_s) { FD_ = FlagOU(s, {FBigger(FS_, FT_) == FS_ ? FT_ : FS_, F_GOOD}); }
EE_FN(cvt_w_s) { FD_ = FToInt(FS_); }
EE_FN(cvt_s_w) { FD_ = FFromInt(FS_); }
static inline void SetC(State& s, bool c) { s.fcr31 = c ? s.fcr31 | FCR_C : s.fcr31 & ~FCR_C; }
EE_FN(c_f_s) { (void)i, SetC(s, false); }
EE_FN(c_eq_s) { SetC(s, FOrder(FS_) == FOrder(FT_)); }
EE_FN(c_lt_s) { SetC(s, FOrder(FS_) < FOrder(FT_)); }
EE_FN(c_le_s) { SetC(s, FOrder(FS_) <= FOrder(FT_)); }

// --- vector unit 0 as a coprocessor (ee_vu.cpp) ---
void op_qmfc2(State& s, uint32_t i);
void op_cfc2(State& s, uint32_t i);
void op_qmtc2(State& s, uint32_t i);
void op_ctc2(State& s, uint32_t i);
void op_lqc2(State& s, uint32_t i);
void op_sqc2(State& s, uint32_t i);
void op_vu0_macro(State& s, uint32_t i);
bool Vu1Runs(State& s);
// Coprocessor 0's condition is "all DMA channels asked about are done": of the ones that D_PCR names, D_STAT has
// every bit (none named, or no such unit: yes). Coprocessor 2's is "VU1 runs".
static inline bool TransfersDone(State& s)
{
    if (!s.bus.read)
        return true;
    const uint32_t done = Load<uint32_t>(s, 0x1000E010), asked = Load<uint32_t>(s, 0x1000E020);
    return !(asked & ~done & 0x3FF);
}
EE_COND(bc0f, ((void)a, !TransfersDone(s)))
EE_COND(bc0t, ((void)a, TransfersDone(s)))
EE_COND(bc0fl, ((void)a, !TransfersDone(s)))
EE_COND(bc0tl, ((void)a, TransfersDone(s)))
EE_COND(bc2f, ((void)a, !Vu1Runs(s)))
EE_COND(bc2t, ((void)a, Vu1Runs(s)))
EE_COND(bc2fl, ((void)a, !Vu1Runs(s)))
EE_COND(bc2tl, ((void)a, Vu1Runs(s)))

#undef FS_
#undef FT_
#undef FD_
#undef EE_TRAPIF
#undef EE_LANES
#undef EE_ALU32
#undef EE_ALU64
#undef EE_COND
#undef EE_FN
} // namespace ee
