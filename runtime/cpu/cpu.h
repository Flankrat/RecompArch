// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "ppc_context.h"

#include <string>
#include <utility>
#include <vector>

// MSR[EE]: external interrupts (and the decrementer) are enabled
constexpr uint32_t MSR_EE = 0x8000;
// Timebase ticks per second: bus clock / 4. A Wii's bus runs at 243 MHz (60.75 MHz); a
// GameCube's at 162 MHz (40.5 MHz), set by Timebase_SetFrequency when a GameCube disc boots.
inline uint64_t TB_FREQ = 243000000ull / 4;
// Change the tick rate, keeping the timebase continuous (no jump in game time).
void Timebase_SetFrequency(uint64_t ticksPerSecond);
// The timebase value boot set (the real date, kernel/boot.cpp); 0 before. For measuring
// "time since boot" on the host side (TAS scripts).
inline uint64_t g_tbBootValue = 0;
// The game pages memory with the MMU (Dolphin's MMU = True, main.cpp): the interpreter
// translates its accesses like the game's recompiled code does (ppc_mmu_ea)
inline bool g_mmuGame = false;
// dcbz into 0x80000000-0x80007FFF is skipped (Dolphin's LowDCBZHack: Cars 2, Disney Infinity;
// main.cpp). The recompiled code has it built in (tools/recomp.py low_dcbz_hack); this is the
// interpreter's.
inline bool g_lowDcbz = false;
inline bool g_mmuDolphin = false;   // Dolphin's settings say MMU (main.cpp); g_mmuGame can also come from SDR1

// Where the bytes at ea (at most a page's) are reached now, without running any of the game's code:
// directly (the BAT areas), or in a paging game through its BATs and page table as they stand
// (mmu_lookup.h). False: the page isn't in, or this game doesn't page. For the native layers: a page
// fault runs the game's pager, which can put another page out and let other threads run, so a
// native function looks up everything it touches before it does anything, and leaves the
// call to the game's own code, whose accesses fault where the game expects it, when a page is
// missing. What it returns holds until game code runs again.
bool Cpu_MmuLookup(const PPCContext& ctx, uint32_t ea, uint32_t bytes, bool write, uint32_t& at);

// Builds the function tables of the selected release's code and starts the time base (main.cpp)
void Cpu_Init();
// addr is in the code of a module that is linked now and runs recompiled (tools/rel_modules.py)
bool Cpu_IsRecompiledModuleCode(uint32_t addr);
// addr is in the code of a linked module that runs recompiled: its name and the address
// it was recompiled at (stand-in address, tools/rel_modules.py)
bool Cpu_ModuleStandIn(uint32_t addr, const char** name, uint32_t* standIn);
// main.dol's code at addr, reached with lr, is a place a call returns to rather than a
// function start: it comes right after a bl, and lr comes after a bl to somewhere else (a
// longjmp-like jump that restored a saved lr, or an exception's return); discovered.cpp
// doesn't note those for the build. (A recompiled module's return points: cpu.cpp
// ModuleReturnPoint, run by a piece compiled while playing, hot_code.h HotCode_FindModule.)
bool Cpu_IsReturnPoint(uint32_t addr, uint32_t lr);
// The game's code library's continuations (tools/recomp.py: the rest of a function from a
// return point a longjmp-like jump lands on; nullptr: none)
void Cpu_SetContinuations(const PPCContinuation* list);
// The function a guest code address is in, by the recipe's symbols, for crash and hang
// reports: "OSReport+0x1c", "sora_melee: ftEntry::update+0x8" for a module recompiled for any
// load address, "sora_melee+0x1a40" when it has no name there; "" when nothing is known
std::string Cpu_GuestFunctionLabel(uint32_t addr);
// The same from a name table (PPCFuncName) with addresses as the table has them: "name+0x1c",
// or "" when addr is in none of its functions
std::string Cpu_NameLabel(const PPCFuncName* names, uint32_t count, uint32_t addr);
// main.dol's code as the build had it (boot.cpp, after loading it): what ppc_icbi compares
// memory with, to find instructions the game patched while playing
void Cpu_SetOriginalCode(uint32_t addr, const uint8_t* data, uint32_t size);
// The code of a program the game runs from virtual memory (below 0x80000000), as built (boot.cpp:
// Rogue Squadron II/III's program inside main.dol), and a word of it (false: not in it). For
// the native layers' code checks (gx/native_gx.cpp Code32), since those pages never reach guest memory
void Cpu_SetVirtualCode(uint32_t addr, const uint8_t* data, uint32_t size);
bool Cpu_VirtualCode32(uint32_t addr, uint32_t& word);
// a code address as code runs at it: a physical one in the cached mirror (| 0x80000000),
// except in a game's virtual memory when it runs recompiled code there (cpu.cpp)
uint32_t Cpu_CodeAddr(uint32_t a);
// interpreter.cpp: runs the patched instruction at addr (and what it branches to) until
// the code comes back to addr + 4 (true) or returns from the function to ret, the return
// address it was called with (false; a hook that replaces the rest of the function)
bool Interp_RunPatch(PPCContext& ctx, uint8_t* base, uint32_t addr, uint32_t ret);
// Runs a game-written exception vector until its rfi returns to lr (kernel/threads.cpp).
void Interp_RunVector(PPCContext& ctx, uint8_t* base, uint32_t entry);
// Drops the interpreter's copy of an instruction cache line (~0u: all of them); interpreter.cpp
void Interp_ICacheInvalidate(uint32_t ea);
// Another program (a disc's second executable) is in main.dol's place: main.dol's
// recompiled code isn't used for it (cpu.cpp; it is interpreted, or is a recompiled
// executable of the release's)
bool Cpu_MainReplaced();
// The recompiled code module linked at addr now and where addr is in it as it was recompiled
// (a module that always loads at one place: addr itself; one recompiled for any load address:
// its stand-in address, Cpu_ModuleStandIn); false if no recompiled module is linked there (or
// the one there differs from it, which the interpreter runs). The release's one module recompiled
// at its link address (out/<ID>/rso_*: Black Knight's HOME menu, Zero Gravity's _MAIN.REL) is
// "rso" (tools/hot_entry.py RSO_MODULE)
bool Cpu_ModuleAt(uint32_t addr, const char** name, uint32_t* at);
// A count that moves on whenever what the program knows about the code modules in memory may
// have changed (a module linked, unlinked, moved, found to differ or patched): what was learned
// from Cpu_ModuleAt about an address holds while it stays the same (hot_code.cpp HotCode_Escape)
uint32_t Cpu_ModuleGeneration();

// The time base: started from the host's counter (Cpu_Init), read, and set (kernel/boot.cpp)
void Timebase_Start();
uint64_t Timebase_Now();
void Timebase_Set(uint64_t v);
// Idle skipping (kernel/scheduler.cpp): guest time moved on by ticks while the game idles, how
// far it is ahead of host time, and paying that back (time stands still until host time is
// there again)
void Timebase_Skip(uint64_t ticks);
uint64_t Timebase_Ahead();
void Timebase_Repay();
uint64_t Timebase_HostTicksUntil(uint64_t tb);
// Emulation speed in percent of real time (10-1000; Dolphin's Emulation Speed): game time,
// and so the game, runs that much faster or slower, with no jump when it changes
void Timebase_SetSpeed(uint32_t percent);
uint32_t Timebase_Speed();
// Guest time stopped while the graphics thread stalls on host work the console's GPU never does
// (a shader compiled with the game waiting): Dolphin's emulated time doesn't move then either
// (CoreTiming::Idle waits for the GPU thread, Fifo::FlushGpu, before time goes on). Nested
// calls are fine; any thread. Without it a 1 s compile is 1 s of game time with the GPU
// silent, and Twilight Princess's draw-done watchdog (JFWDrawDoneAlarm) gave the frame up and hung.
// (Each time the game reads the clock meanwhile it is a tick later all the same, for 1 ms at most: game_clock.h)
void Timebase_Freeze();
void Timebase_Thaw();
bool Timebase_Frozen();
struct GuestTimeFreeze
{
    GuestTimeFreeze() { Timebase_Freeze(); }
    ~GuestTimeFreeze() { Timebase_Thaw(); }
    GuestTimeFreeze(const GuestTimeFreeze&) = delete;
    GuestTimeFreeze& operator=(const GuestTimeFreeze&) = delete;
};

// The decrementer, counted against the time base (cpu.cpp): its current count; the value and
// link register of the most recent write (for reports); a write that starts a countdown; whether
// it has run out; acknowledging its exception; and the time-base value it runs out at, with an
// out flag (may be null) saying whether it is counting at all.
// Dec_Read is ppc_mfspr's answer for DEC: its deadline minus the time base. Dec_Write is mtdec
// (kernel/scheduler.cpp writes it too), Dec_Expired is asked by kernel/threads.cpp, and
// Dec_Deadline (the armed flag through *armedFlag) by kernel/crash.cpp and kernel/scheduler.cpp.
uint32_t Dec_Read();
extern uint32_t g_lastDecWrite, g_lastDecWriteLr;   // the last mtdec and where it came from
void Dec_Write(uint32_t ticks);
bool Dec_Expired();
void Dec_Ack();
uint64_t Dec_Deadline(bool* armedFlag);

// The interpreter (interpreter.cpp): run guest code from an entry address, or finish a function
// from an address inside it until it returns to returnAddress
extern "C" void Interp_Run(PPCContext& ctx, uint8_t* base, uint32_t entryAddress);   // a call of its own: returns when it returns
void Interp_RunRest(PPCContext& ctx, uint8_t* base, uint32_t functionAddress, uint32_t returnAddress);
