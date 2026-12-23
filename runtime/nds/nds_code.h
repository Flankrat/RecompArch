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
//
// A game's own library (NDS_GAME_LIBRARY, nds_game_library.h) is built on the player's PC without any C
// or C++ library and without melonDS: it sees melonDS's objects through library/nds_view.h, the fields
// listed in NDS_VIEW_FIELDS below at the places this program has them, and calls the rest (NDS_HOST_CALLS).
#include "arm/arm_ops.h"
#include "arm/arm_v5te.h"

#include <stddef.h>
#include <stdint.h>

struct NdsCodeCounts { uint64_t compiled[2] = {}, interpreted[2] = {}; };   // instructions, by processor (ARM9, ARM7)

#ifdef NDS_GAME_LIBRARY
#include "library/nds_view.h"
#else
#include "nds_code_hook.h"

#include "NDS.h"
#include "ARM.h"

#include <memory>
#endif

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

// FNV-1a over the ranges' words, the same in tools/nds_recomp.py
constexpr uint64_t kNdsCodeHashStart = 0xCBF29CE484222325ull, kNdsCodeHashFactor = 0x100000001B3ull;

#ifndef NDS_GAME_LIBRARY
struct NdsCode : NdsCodeHook
{
    virtual ~NdsCode() = default;
    static std::unique_ptr<NdsCode> Make(melonDS::NDS& nds, const NdsCodeModule& module);
    NdsCodeCounts counts;
    bool changed = false;           // compiled code was written over: leave, and look again
};

// Every field of melonDS's objects (and of NdsCode) that compiled code reads or writes: X(class, its type,
// the type a game's library sees, name, array sizes). A field the code needs that isn't here doesn't
// compile in a library. library/nds_view_<target>.h is written from this list (recomparch_nds_test
// --write-view), and the test's part "library view" fails while the one in the repository differs.
#define NDS_VIEW_ARM(X, cls)                                                                                         \
    X(cls, u32, u32, R, [16]) X(cls, u32, u32, CPSR, ) X(cls, s32, s32, Cycles, ) X(cls, u32, u32, NextInstr, [2])   \
    X(cls, u8, u8, Halted, ) X(cls, u8, u8, IRQ, ) X(cls, u32, u32, CodeRegion, ) X(cls, s32, s32, CodeCycles, )   \
    X(cls, s32, s32, DataCycles, ) X(cls, melonDS::NDS&, melonDS::NDS&, NDS, )
#define NDS_VIEW_FIELDS(X)                                                                                           \
    NDS_VIEW_ARM(X, ARM) NDS_VIEW_ARM(X, ARMv4) NDS_VIEW_ARM(X, ARMv5)                                               \
    X(ARMv5, u32, u32, ITCMSize, ) X(ARMv5, s32, s32, RegionCodeCycles, ) X(ARMv5, u8*, u8*, PU_Map, )               \
    X(ARMv5, u8, u8, MemTimings, [0x100000][4])                                                                      \
    X(ARMJIT, NdsCodeHook*, ::NdsCode*, Code, )                                                                     \
    X(NDS, u64, u64, ARM9Timestamp, ) X(NDS, u64, u64, ARM9Target, ) X(NDS, u64, u64, ARM7Timestamp, )              \
    X(NDS, u64, u64, ARM7Target, ) X(NDS, u8, u8, ARM7MemTimings, [0x20000][4]) X(NDS, melonDS::ARMJIT, ARMJIT, JIT, ) \
    X(NdsCode, NdsCodeCounts, NdsCodeCounts, counts, ) X(NdsCode, bool, bool, changed, )
// ... and the classes, in the order the view declares them
#define NDS_VIEW_CLASSES(X) X(ARM) X(ARMv4) X(ARMv5) X(ARMJIT) X(NDS) X(NdsCode)
#endif

// ---- the only functions of the console the compiled code calls ----
// Built into the program (tests, standalone), they are called directly. Built as a game's own library
// (NDS_GAME_LIBRARY: nds_game_library.h), they are reached through this table, which the program hands
// over when it loads the library; everything else the code does is reading and writing the fields of
// NDS_VIEW_FIELDS and the inline functions below.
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

// The processor as what it is (in a library's view the classes aren't derived from ARM: the same object, read
// at the places this program has its fields)
#ifdef NDS_GAME_LIBRARY
template <class T> inline T* As(ARM* cpu) { return reinterpret_cast<T*>(cpu); }
template <class T> inline const T* As(const ARM* cpu) { return reinterpret_cast<const T*>(cpu); }
#else
template <class T> inline T* As(ARM* cpu) { return static_cast<T*>(cpu); }
template <class T> inline const T* As(const ARM* cpu) { return static_cast<const T*>(cpu); }
#endif
inline ARMv5* Nine(ARM* cpu) { return As<ARMv5>(cpu); }
inline ARMv4* Seven(ARM* cpu) { return As<ARMv4>(cpu); }
inline s32 Most(s32 a, s32 b) { return a > b ? a : b; }   // (std::max without the C++ library)

// ARMv5::CodeRead32's time
inline s32 Fetch9(const ARMv5* cpu, u32 at, bool branch)
{
    if (at < cpu->ITCMSize) return 1;
    const s32 t = cpu->RegionCodeCycles;
    return t != 0xFF ? t : branch || !(at & 0x1F) ? kCachedLine : 1;
}
// The code half of AddCycles_*: `ahead` is what r15 reads as
inline s32 Code9(const ARM* cpu, u32 ahead) { return ahead & 2 ? 0 : Fetch9(As<ARMv5>(cpu), ahead, false); }
inline s32 Data9(const ARM* cpu, s32 code)
{
    const s32 data = cpu->DataCycles;
    return Most(code + data - 6, Most(code, data));
}
// ARMv5::AddCycles_CDI (ARM.h), the same sum
inline void AddCyclesCDI9(ARM* cpu)
{
    const s32 code = (cpu->R[15] & 0x2) ? 0 : cpu->CodeCycles, data = cpu->DataCycles;
    cpu->Cycles += Most(code + data - 6, Most(code, data));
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
    [&] { uint32_t value; nds_host::Read##bits##seq##_##which(nds_code::As<cpuclass>(cpu), (address), &value); return value; }()
// Where what the compiled code reads lies in melonDS's objects (NDS_VIEW_FIELDS): a game library is only used
// with the same (nds_game_library.h); its view says what it was built for
#ifdef NDS_GAME_LIBRARY
inline uint64_t Layout() { return NDS_VIEW_LAYOUT; }
#else
inline uint64_t Layout()
{
    uint64_t h = kNdsCodeHashStart;
    const auto mix = [&h](uint64_t part) { h = (h ^ part) * kNdsCodeHashFactor; };
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winvalid-offsetof"
#define NDS_VIEW_SIZE(cls) mix(sizeof(cls));
#define NDS_VIEW_OFFSET(cls, real, view, name, dims) mix(offsetof(cls, name));
    NDS_VIEW_CLASSES(NDS_VIEW_SIZE)
    NDS_VIEW_FIELDS(NDS_VIEW_OFFSET)
#undef NDS_VIEW_SIZE
#undef NDS_VIEW_OFFSET
#pragma clang diagnostic pop
    return h;
}
#endif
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
