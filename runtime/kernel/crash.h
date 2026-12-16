// SPDX-License-Identifier: GPL-2.0-only
// Crash and hang diagnostics: host code to guest function mapping, register and thread
// dumps, and the watchdog that reports a game that stopped making frames.
#pragma once
#include "../cpu/ppc_context.h"
#include <cstdint>
#include <string>

// Platform crash handler setup (platform/*/crash.cpp)
void Crash_Init();
// Builds the host-to-guest function map from the selected release's code
void Crash_BuildMap();
// The guest address of the main.dol function whose host code holds this address (0: none)
uint32_t Crash_GuestFunctionForHost(uintptr_t rip);
// The recompiled function at a host code address, for reports: "fn_803FA280 strcpy",
// "fn_80012340", "sora_melee: name" or "sora_melee+0x1a40" (a module's), "(program code)"
// outside the recompiled code
std::string Crash_GuestLabelForHost(uintptr_t rip);
// Host code range of the recompiled functions (0 when there are none):
uintptr_t Crash_FirstHostFunction();    // lowest one
uintptr_t Crash_LastHostFunction();     // highest one
// Logs a guest register set
void Crash_DumpContext(const PPCContext& ctx);
// Logs the guest OS's threads
void Crash_DumpThreads();
// Starts the hang watchdog
void Crash_StartWatchdog();
// The watchdog's verdict on a look that found no new frame: the game waits for the host on
// purpose (guest time moved less than a tenth of a second since the previous look: shaders
// compiling, say), or it shows no frames (a possible hang, reported in full). With no previous
// look there is nothing to compare, so the first look is always a frameless one.
enum class WatchdogLook { TimeStoodStill, Frameless };
inline WatchdogLook Crash_JudgeFramelessLook(bool hadPreviousLook, uint64_t previousTb, uint64_t nowTb, uint64_t tbPerSecond)
{
    return hadPreviousLook && nowTb - previousTb < tbPerSecond / 10 ? WatchdogLook::TimeStoodStill : WatchdogLook::Frameless;
}
// The recompiled guest functions on the calling thread's host stack, innermost first
// (approximate, like a crash report's): for logging where something odd happened.
int Crash_GuestCallers(uint32_t* out, int max);
// Platform parts (platform/*/crash.cpp): the guest PC samplers, whether the game thread is
// known to them, one sample of where it runs (host address), the graphics thread's crash
// handling, a memory watch (--watch) and the sampling profiler (--profile)
void Crash_StartSamplers();
bool Crash_GuestThreadKnown();
uintptr_t Crash_SampleGuestPC();
void Crash_SetGxThread();
void Crash_SetWatch(uint32_t addr);
void Crash_StartProfiler(int startSec, int durationSec);
// Watches the calling thread, which owns the window `window` (the hub's, or the game's inside
// the hub): if it stops answering window messages for 5 seconds ("Not responding"), its
// stack goes to the log and a "hang" crash report is made, once per run. who: for the log
// ("hub", "game window"). Windows; elsewhere nothing.
void Crash_WatchWindowThread(void* window, const char* who);
