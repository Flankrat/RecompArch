// SPDX-License-Identifier: GPL-3.0-or-later
// ppu_run.h: how code of the PlayStation 3's main processor runs here, translated and not.
//
// tools/ps3/ppu_translate.py turns every console function it finds into a C++ function. What it didn't
// find (code reached only through an address worked out while the game runs) is interpreted. The two can
// call each other at any point, so a missed function costs speed, never correctness. How much was
// interpreted is counted, because the aim is none.
//
// CALLS AND RETURNS
// A console call becomes a C++ call. A return (blr) notes the address it wants to go to in Ppu::next and
// returns; the caller compares that with the place behind its call. Nearly always they agree. When they
// don't (longjmp, code that swaps stacks), every C++ function on the way returns too, down to Run(),
// which goes on at the wanted address. So such games need no special treatment.
//
// TIME
// Every instruction done is taken off Ppu::budget, translated or not, so guest time depends on the program
// alone. When the budget is used up, the thread stops at the next place that every loop and every call goes
// through: a branch backwards, or a call. g_ppu_out_of_time then lets others run and gives it a new budget.
#pragma once

#include "ppu_ops.h"

#include <atomic>
#include <cstddef>

namespace ps3
{
using PpuFunction = void (*)(Ppu&);
struct PpuFunctionEntry
{
    uint32_t address;
    PpuFunction function;
};

// The program's translated functions. Not while threads run.
void AddPpuFunctions(const PpuFunctionEntry* entries, size_t count);
PpuFunction FindPpuFunction(uint32_t address); // nullptr: not translated

// Does the console function at `address`, translated or interpreted. Afterwards c.next says where it wanted to return to.
void GoNext(Ppu& c); // (the address in c.next)
inline void Go(Ppu& c, uint32_t address)
{
    c.next = address;
    GoNext(c);
}
// The same, always interpreted; functions it calls run translated where they can
void InterpretNext(Ppu& c);
// Runs a thread from `address` until it returns to `stop` (an address nothing else uses)
void Run(Ppu& c, uint32_t address, uint32_t stop);

// What the console's system does (a later stage). Each may change c; an instruction that isn't one and a
// trap ("this must never happen") go to g_ppu_fault, after which the code goes on behind it.
enum class PpuFault
{
    Trap,
    NotAnInstruction,
};
extern void (*g_ppu_system_call)(Ppu& c);
extern void (*g_ppu_fault)(Ppu& c, uint32_t address, PpuFault fault);

extern void (*g_ppu_out_of_time)(Ppu& c);

// Functions of the console's system libraries that are done here (a later stage) have addresses in this
// range, where no program can be. All of them go to g_ppu_native, which finds the address in c.next.
constexpr uint32_t kPpuNativeFirst = 0xFFF80000, kPpuNativeLast = 0xFFFEFFFF;
extern void (*g_ppu_native)(Ppu& c);

extern std::atomic<uint64_t> g_ppu_interpreted; // instructions interpreted so far
extern void (*g_ppu_missed)(uint32_t address);  // if set: told each time interpreting begins, and where

inline bool TrapStrikesHere(const Ppu& c, uint32_t i) // tw, td, twi, tdi
{
    const uint64_t a = c.r[RA(i)];
    switch (i >> 26)
    {
    case 2: return TrapStrikes(RT(i), int64_t(a), SI(i));
    case 3: return TrapStrikes(RT(i), int32_t(a), int32_t(SI(i)));
    default:
        if (i & 0x80) return TrapStrikes(RT(i), int64_t(a), int64_t(c.r[RB(i)]));
        return TrapStrikes(RT(i), int32_t(a), int32_t(c.r[RB(i)]));
    }
}
} // namespace ps3

// ---- the words translated code is made of
// A jump to another function must not pile up C++ calls: a console loop may go through it for ever.
// (GCC does it by itself when optimising; games are built with clang.)
#if defined(__clang__)
#define PPU_TAIL [[clang::musttail]] return
#else
#define PPU_TAIL return
#endif
#define PPU_STOP_POINT \
    if (c.budget < 0) [[unlikely]] ps3::g_ppu_out_of_time(c);
#define PPU_JUMP(address) \
    { \
        c.next = address; \
        PPU_TAIL ps3::GoNext(c); \
    }
#define PPU_CALL(what, back) \
    { \
        c.lr = back; \
        what; \
        if (c.next != back) [[unlikely]] return; \
    }
#define PPU_RETURN \
    { \
        c.next = uint32_t(c.lr) & ~3u; \
        return; \
    }
