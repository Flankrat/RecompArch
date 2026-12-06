// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// Crash reports, the watchdog and the sampling profilers (kernel/crash.cpp, and the
// platform parts in platform/*/crash.cpp).
#include "../cpu/ppc_context.h"
#include <cstdint>
#include <string>

void Crash_Init();                      // installs the fault handler (platform)
void Crash_BuildMap();                  // host code address -> guest function table
uint32_t Crash_GuestFunctionForHost(uintptr_t rip);   // main.dol's function there (0: none, or a module's)
// The recompiled function at a host code address, for reports: "fn_803FA280 strcpy",
// "fn_80012340", "sora_melee: name" or "sora_melee+0x1a40" (a module's), "(program code)"
// outside the recompiled code
std::string Crash_GuestLabelForHost(uintptr_t rip);
uintptr_t Crash_FirstHostFunction();    // lowest recompiled function (offsets in reports)
uintptr_t Crash_LastHostFunction();     // highest one
void Crash_DumpContext(const PPCContext& c);
void Crash_DumpThreads();
void Crash_StartWatchdog();

// platform
void Crash_StartSamplers();             // RECOMP_SLOW_SAMPLE/RECOMP_IRQ_STALLS; remembers the guest thread
bool Crash_GuestThreadKnown();
uintptr_t Crash_SampleGuestPC();        // where the guest thread is right now
void Crash_SetGxThread();               // called on the GX thread (--profile-gx)
void Crash_SetWatch(uint32_t addr);     // --watch: log writes to a guest page
// The recompiled guest functions on the calling thread's host stack, innermost first
// (approximate, like a crash report's): for logging where something odd happened.
int Crash_GuestCallers(uint32_t* out, int max);
void Crash_StartProfiler(int startSec, int durationSec);
// Watches the calling thread, which owns the window `window` (the hub's, or the game's inside
// the hub): if it stops answering window messages for 5 seconds ("Not responding"), its
// stack goes to the log and a "hang" crash report is made, once per run. who: for the log
// ("hub", "game window"). Windows; elsewhere nothing.
void Crash_WatchWindowThread(void* window, const char* who);
