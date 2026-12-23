// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// nds_code.h: a Nintendo DS game's own code, compiled ahead of time.
//
// tools/nds_recomp.py turns each function of a game into one C++ function; this header is what that
// C++ needs, nds_code.cpp finds the right function while the game runs. It works on the state of
// melonDS's processors, instruction for instruction and cycle for cycle as its interpreter
// (melonds/ARM*.cpp, CP15.cpp, commit 068ef39) would: whatever isn't compiled is left to that
// interpreter in the middle of everything, and nothing in the game can tell the two apart.
//
//   bool f(ARM* cpu, uint32_t at)    goes on at instruction `at` until the function is left, the
//                                    processor's turn is over or something needs attention.
//     true   the processor is ready for its next instruction, wherever that is
//     false  the same, and that instruction must be interpreted (or `at` isn't in this function)
//
// Registers stay in melonDS's ARM object; N Z C V are local while a function runs (PACK puts them
// back). Every instruction can be entered: a turn may end behind any of them.
#include "nds_code_hook.h"

#include "NDS.h"
#include "ARM.h"
#include "arm/arm_ops.h"
#include "arm/arm_v5te.h"

#include <cstddef>
#include <memory>

struct NdsCodeRange { uint32_t address, bytes; };
struct NdsCodeFunction
{
    bool (*run)(melonDS::ARM* cpu, uint32_t at);
    uint8_t cpu;                    // 9 or 7
    bool thumb;
    const NdsCodeRange* ranges;     // the bytes it was made from, by address
    uint32_t rangeCount;
    uint64_t hash;                  // ... and what they were: code at an address can change (overlays)
};
struct NdsCodeModule { const NdsCodeFunction* functions; size_t count; };

struct NdsCodeCounts { uint64_t compiled[2] = {}, interpreted[2] = {}; };   // instructions, by processor (ARM9, ARM7)

struct NdsCode : NdsCodeHook
{
    virtual ~NdsCode() = default;
    static std::unique_ptr<NdsCode> Make(melonDS::NDS& nds, const NdsCodeModule& module);
    NdsCodeCounts counts;
    bool changed = false;           // compiled code was written over: leave, and look again
};

// FNV-1a over the ranges' words, the same in tools/nds_recomp.py
constexpr uint64_t kNdsCodeHashStart = 0xCBF29CE484222325ull, kNdsCodeHashFactor = 0x100000001B3ull;

namespace nds_code
{
using namespace melonDS;
constexpr s32 kCachedLine = 3;      // kCodeCacheTiming in CP15.cpp: a jump, or the start of 32 bytes

inline ARMv5* Nine(ARM* cpu) { return static_cast<ARMv5*>(cpu); }
inline ARMv4* Seven(ARM* cpu) { return static_cast<ARMv4*>(cpu); }

// ARMv5::CodeRead32's time
inline s32 Fetch9(const ARMv5* cpu, u32 at, bool branch)
{
    if (at < cpu->ITCMSize) return 1;
    const s32 t = cpu->RegionCodeCycles;
    return t != 0xFF ? t : branch || !(at & 0x1F) ? kCachedLine : 1;
}
// The code half of AddCycles_*: `ahead` is what r15 reads as
inline s32 Code9(const ARM* cpu, u32 ahead) { return ahead & 2 ? 0 : Fetch9(static_cast<const ARMv5*>(cpu), ahead, false); }
inline s32 Data9(const ARM* cpu, s32 code)
{
    const s32 data = cpu->DataCycles;
    return std::max(code + data - 6, std::max(code, data));
}
inline s32 Code7(const ARM* cpu, u32 kind) { return cpu->NDS.ARM7MemTimings[cpu->CodeCycles][kind]; }
template <bool store> inline s32 Data7(ARM* cpu)
{
    if constexpr (store) Seven(cpu)->ARMv4::AddCycles_CD();
    else Seven(cpu)->ARMv4::AddCycles_CDI();
    const s32 t = cpu->Cycles;
    cpu->Cycles = 0;
    return t;
}
// How long A_MUL and its kin take on the ARM7. least: with the smallest factor; sign: negative factors are small too
inline s32 Multiply7(u32 rs, s32 least, bool sign)
{
    for (u32 mask = 0xFFFFFF00u; mask; mask <<= 8, least++)
        if (!(rs & mask) || (sign && (rs & mask) == mask)) return least;
    return least;
}
inline s32 ThumbMultiply7(u32 v) { return v & 0xFF000000u ? 4 : v & 0x00FF0000u ? 3 : v & 0x0000FF00u ? 2 : 1; }

// A jump inside a function, to the same state: JumpTo without fetching what is known. -1: do it the long way
template <bool thumb> inline s32 Near9(ARM* c, u32 to)
{
    ARMv5* cpu = Nine(c);
    if (!(cpu->PU_Map[to >> 12] & 0x04)) return -1;
    cpu->RegionCodeCycles = cpu->MemTimings[to >> 12][0];
    cpu->NDS.MonitorARM9Jump(to);
    if (!thumb) return Fetch9(cpu, to, true) + Fetch9(cpu, to + 4, false);
    return to & 2 ? Fetch9(cpu, to - 2, true) + Fetch9(cpu, to + 2, false) : Fetch9(cpu, to, true);
}
template <bool thumb> inline s32 Near7(ARM* cpu, u32 to)
{
    cpu->CodeRegion = to >> 24;
    cpu->CodeCycles = (s32)(to >> 15);
    return Code7(cpu, thumb ? 0 : 2) + Code7(cpu, thumb ? 1 : 3);
}

#define NDS_READ(cpuclass, bits, seq, address)                      \
    [&] { uint32_t value; static_cast<cpuclass*>(cpu)->cpuclass::DataRead##bits##seq((address), &value); return value; }()
inline bool Attention(const ARM* cpu, const NdsCode& code)
{
    return cpu->Halted || (cpu->IRQ && !(cpu->CPSR & 0x80)) || code.changed;
}
}   // namespace nds_code

// ---- what the generated functions are made of ----
#define NDS_BEGIN(which)                                                                          \
    auto& nds = cpu->NDS; auto& code = static_cast<NdsCode&>(*nds.JIT.Code); (void)code;          \
    auto& now = nds.which##Timestamp; const auto& end = nds.which##Target;                        \
    uint32_t fN = cpu->CPSR >> 31, fZ = cpu->CPSR >> 30 & 1, fC = cpu->CPSR >> 29 & 1, fV = cpu->CPSR >> 28 & 1; \
    int32_t cy = 0; uint32_t ran = 0
#define NDS_PACK() (cpu->CPSR = (cpu->CPSR & 0x0FFFFFFFu) | fN << 31 | fZ << 30 | fC << 29 | fV << 28)
#define NDS_DONE(which, more) { NDS_PACK(); code.counts.compiled[which] += ran; return more; }
// To the next instruction, unless the turn is over; after an access to memory also if that changed something
#define NDS_NEXT(leave) { now += cy; if (now >= end) goto leave; }
#define NDS_NEXT_MEM(leave) { if (nds_code::Attention(cpu, code)) { cpu->Cycles = cy; goto leave; } now += cy; if (now >= end) goto leave; }

#define ARM_R(n) (cpu->R[n])
#define ARM_N fN
#define ARM_Z fZ
#define ARM_C fC
#define ARM_V fV
#define ARM_SET_Q() ((void)(cpu->CPSR |= 0x08000000u))
