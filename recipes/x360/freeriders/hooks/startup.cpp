// SPDX-License-Identifier: MIT (recipes/x360/LICENSE)
// Sonic Free Riders: a start-up race in the game's own code, closed. RecompArch's own code.
//
// What the game does: early at start the game makes a manager of five worker threads (its
// constructor 8222CF98; the manager's address is kept at 83E52F50 from the constructor's first
// lines on). For each worker i (0..4) it, in this order:
//   1. creates the worker's thread suspended, points it at the worker body (8222CD98) with the
//      worker's record (manager +4 + 48 * i; record +44 = i) and gives it a processor;
//   2. starts it (the thread object's vtable +8: resumes the thread);
//   3. only then stores the worker's helper object in the manager's slot i (manager +248 + 4 * i).
// The worker body, as soon as it runs, takes its lock, then reads slot i and calls the helper's
// vtable +8 through it. When the worker gets there before step 3, slot i still holds the
// allocator's fill (0xBEBEBEBE), the "vtable" read from there is 0, and the worker reads guest
// address 0 + 8: a crash at "guest base + 8" (host address 0x100000008), in 8222CD98+0x30d,
// with nothing on screen yet.
//
// Why only some runs, and why Linux: it is a race between two threads that the game's order of
// steps leaves open, and that the console in practice always settles the same way (the main
// thread's step 3 is a few instructions and a short call; a resumed thread has to be dispatched
// first). In the recompiled game both are ordinary host threads and the host's scheduler decides:
// on Linux (WSL, software Vulkan keeping every core busy) the worker won in about 1 run in 3;
// on Windows it was never seen, but nothing there forbids it either, so the fix is not Linux-only.
//
// The fix: the worker body waits, before it starts, until the main thread has filled its slot
// (SlotReady below), checking every 50 microseconds, for at most 5 s. That restores the order the
// game was written for, and costs nothing when the slot is already filled (most runs): one read.
// RECOMP_FR_STARTUP_WAIT=0 turns the wait off (an early start is still logged), to see the race;
// RECOMP_FR_STARTUP_TRACE=1 logs what each worker finds in its slot.
#include <rex/ppc/hook.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "kinect.h"

using namespace fr;

namespace {
constexpr u32 kWorkerManager = 0x83E52F50;   // -> the worker manager (set first by 8222CF98)
constexpr u32 kManagerSlots = 248;           // manager +248 + 4 * i: worker i's helper object
constexpr u32 kRecordIndex = 44;             // worker record +44: the worker's number i
constexpr u32 kWorkers = 5;

bool WaitOn() {
  static const bool on = [] {
    const char* v = std::getenv("RECOMP_FR_STARTUP_WAIT");
    return !(v && std::strcmp(v, "0") == 0);
  }();
  return on;
}

// Before step 3 the slot holds whatever the game's allocator left in the new manager: the fill
// 0xBEBEBEBE in every run seen (Dec 21 2026, trace runs frl_c0_*: worker 0 or 1 read slot BEBEBEBE,
// whose first word is 0, then 0 + 8: the crash). The helpers the game stores are heap objects
// (FFCAxxxx) whose vtable lies in the game's own image (821A9C48). So the slot is ready when it
// is neither 0 nor the fill and the object it points at has a vtable inside the image
// (82000000-83FFFFFF). The fill itself is never followed; any other value is read as the game
// would read it a moment later anyway.
constexpr u32 kAllocatorFill = 0xBEBEBEBE;
bool SlotReady(u8* base, u32 manager, u32 index) {
  const u32 helper = Load32(base, manager + kManagerSlots + 4 * index);
  if (helper == 0 || helper == kAllocatorFill) return false;
  const u32 vtable = Load32(base, helper);
  return vtable >= 0x82000000u && vtable < 0x84000000u;
}
}  // namespace

// 8222CD98 (r3 -> {thread object, worker record}): a worker's body; it runs until the game ends.
REX_EXTERN(__imp__sub_8222CD98);
REX_HOOK_RAW(sub_8222CD98) {
  const u32 args = ctx.r3.u32;
  const u32 record = args ? Load32(base, args + 4) : 0;
  const u32 manager = Load32(base, kWorkerManager);
  const u32 index = record ? Load32(base, record + kRecordIndex) : kWorkers;
  if (std::getenv("RECOMP_FR_STARTUP_TRACE")) {   // (what each worker finds when it starts)
    const u32 helper = manager && index < kWorkers ? Load32(base, manager + kManagerSlots + 4 * index) : 0;
    Logf(RA_LOG_INFO, "Free Riders: trace: worker %u (record %08X, manager %08X): slot %08X", index, record, manager, helper);
  }
  if (manager && index < kWorkers && !SlotReady(base, manager, index)) {
    if (!WaitOn()) {
      Logf(RA_LOG_WARN, "Free Riders: worker %u started before its slot was filled (start-up race; not waiting: RECOMP_FR_STARTUP_WAIT=0)", index);
    } else {
      const auto t0 = std::chrono::steady_clock::now();
      const auto limit = t0 + std::chrono::seconds(5);
      bool ready = false;
      while (!(ready = SlotReady(base, manager, index)) && std::chrono::steady_clock::now() < limit)
        std::this_thread::sleep_for(std::chrono::microseconds(50));
      const long long us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
      if (ready)
        Logf(RA_LOG_INFO, "Free Riders: worker %u started before its slot was filled; waited %lld us for it (start-up race)", index, us);
      else
        Logf(RA_LOG_WARN, "Free Riders: worker %u: its slot is still empty after %lld us; going on", index, us);
    }
  }
  __imp__sub_8222CD98(ctx, base);
}
