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

// ---- the only functions of the console the compiled code calls ----
// Built into the program (tests, standalone), they are called directly. Built as a game's own library
// (NDS_GAME_LIBRARY: nds_game_library.h), they are reached through this table, which the program hands
// over when it loads the library; everything else the code uses is inline in melonDS's headers.
#define NDS_HOST_CALLS(X)                                                                                  \
    X(Read8_9, ARMv5, DataRead8, (u32 a, u32* v), (a, v)) X(Read16_9, ARMv5, DataRead16, (u32 a, u32* v), (a, v)) \
    X(Read32_9, ARMv5, DataRead32, (u32 a, u32* v), (a, v)) X(Read32S_9, ARMv5, DataRead32S, (u32 a, u32* v), (a, v)) \
    X(Write8_9, ARMv5, DataWrite8, (u32 a, u8 v), (a, v)) X(Write16_9, ARMv5, DataWrite16, (u32 a, u16 v), (a, v)) \
    X(Write32_9, ARMv5, DataWrite32, (u32 a, u32 v), (a, v)) X(Write32S_9, ARMv5, DataWrite32S, (u32 a, u32 v), (a, v)) \
    X(JumpTo_9, ARMv5, JumpTo, (u32 a), (a)) X(FillPipeline_9, ARMv5, FillPipeline, (), ())                    \
    X(Read8_7, ARMv4, DataRead8, (u32 a, u32* v), (a, v)) X(Read16_7, ARMv4, DataRead16, (u32 a, u32* v), (a, v)) \
    X(Read32_7, ARMv4, DataRead32, (u32 a, u32* v), (a, v)) X(Read32S_7, ARMv4, DataRead32S, (u32 a, u32* v), (a, v)) \
    X(Write8_7, ARMv4, DataWrite8, (u32 a, u8 v), (a, v)) X(Write16_7, ARMv4, DataWrite16, (u32 a, u16 v), (a, v)) \
    X(Write32_7, ARMv4, DataWrite32, (u32 a, u32 v), (a, v)) X(Write32S_7, ARMv4, DataWrite32S, (u32 a, u32 v), (a, v)) \
    X(JumpTo_7, ARMv4, JumpTo, (u32 a), (a)) X(FillPipeline_7, ARMv4, FillPipeline, (), ())                    \
    X(AddCycles_CDI_7, ARMv4, AddCycles_CDI, (), ()) X(AddCycles_CD_7, ARMv4, AddCycles_CD, (), ())
namespace nds_host
{
using namespace melonDS;
#define NDS_HOST_MORE(...) __VA_OPT__(, ) __VA_ARGS__     // (a list's further parameters, after the processor)
struct Calls
{
#define X(name, cls, member, params, args) void (*name)(cls* NDS_HOST_MORE params);
    NDS_HOST_CALLS(X)
#undef X
    void (*MonitorARM9Jump)(NDS*, u32);
};
#ifdef NDS_GAME_LIBRARY
extern const Calls* calls;   // nds_game_library.h: set when the program loads the library
#define X(name, cls, member, params, args) inline void name(cls* cpu NDS_HOST_MORE params) { calls->name(cpu NDS_HOST_MORE args); }
NDS_HOST_CALLS(X)
#undef X
inline void MonitorARM9Jump(NDS& nds, u32 a) { calls->MonitorARM9Jump(&nds, a); }
#else
#define X(name, cls, member, params, args) inline void name(cls* cpu NDS_HOST_MORE params) { cpu->cls::member args; }
NDS_HOST_CALLS(X)
#undef X
inline void MonitorARM9Jump(NDS& nds, u32 a) { nds.MonitorARM9Jump(a); }
#endif
}   // namespace nds_host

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
    if constexpr (store) nds_host::AddCycles_CD_7(Seven(cpu));
    else nds_host::AddCycles_CDI_7(Seven(cpu));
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
    nds_host::MonitorARM9Jump(cpu->NDS, to);
    if (!thumb) return Fetch9(cpu, to, true) + Fetch9(cpu, to + 4, false);
    return to & 2 ? Fetch9(cpu, to - 2, true) + Fetch9(cpu, to + 2, false) : Fetch9(cpu, to, true);
}
template <bool thumb> inline s32 Near7(ARM* cpu, u32 to)
{
    cpu->CodeRegion = to >> 24;
    cpu->CodeCycles = (s32)(to >> 15);
    return Code7(cpu, thumb ? 0 : 2) + Code7(cpu, thumb ? 1 : 3);
}

#define NDS_READ(cpuclass, which, bits, seq, address)                      \
    [&] { uint32_t value; nds_host::Read##bits##seq##_##which(static_cast<cpuclass*>(cpu), (address), &value); return value; }()
// Where what the compiled code reads lies in melonDS's objects: a game library is only used with the same (nds_game_library.h)
inline uint64_t Layout()
{
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winvalid-offsetof"
    const uint64_t parts[] = { sizeof(ARM), sizeof(ARMv5), sizeof(ARMv4), sizeof(NDS), offsetof(ARM, R), offsetof(ARM, CPSR),
                               offsetof(ARM, Cycles), offsetof(ARM, NextInstr), offsetof(ARMv5, ITCMSize), offsetof(ARMv5, PU_Map),
                               offsetof(NDS, ARM9Timestamp), offsetof(NDS, ARM7Timestamp), offsetof(NDS, ARM7MemTimings), offsetof(NDS, JIT),
                               sizeof(NdsCode), offsetof(NdsCode, counts), offsetof(NdsCode, changed) };
#pragma clang diagnostic pop
    uint64_t h = kNdsCodeHashStart;
    for (const uint64_t p : parts) h = (h ^ p) * kNdsCodeHashFactor;
    return h;
}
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
