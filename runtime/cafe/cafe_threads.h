// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Runs a Wii U game's threads: three guest cores, each with its own clock (../kernel/core_pace.h), on
// one host thread ("taking turns") or on three ("side by side"). Which guest thread runs next follows
// from the guest's state alone: its priorities, its run queues (coreinit/coreinit_Thread.cpp, from
// Cemu) and guest time. Guest threads are fibers, never host threads, and a guest priority never
// becomes a host priority, so a busy PC makes a game slow but not wrong.
//
// Where a thread can stop: at a jump backwards once its time is used up (ESPRESSO_SPEND ->
// ppc_check_irq), and inside the console's functions that wait. A guest thread that became ready is
// never lost: it sits in its cores' run queues from that moment, and an idle core looks there before
// it sleeps, under the same lock.
#include "cafe_base.h"
#include <string>

struct OSThread_t;

namespace cafe
{
struct SchedulerSettings
{
    bool sideBySide = false;      // three host threads instead of one (CoresAtTheSameTime)
    bool realTime = true;         // events wait for the PC's clock (off: as fast as the PC can, tests)
    uint64 seed = 0;              // CorePace::Settings::seed
};
// RECOMP_SCHED=turns|parallel and RECOMP_SCHED_SEED=n, for finding faults; else what is given
SchedulerSettings SettingsFromEnvironment(SchedulerSettings settings);

// Sets everything up for a game whose memory is at base (4 GB). One game at a time.
void StartThreads(uint8* base, const SchedulerSettings& settings);
// Runs the cores until StopThreads or until no guest thread can ever run again. Returns true for the
// latter: every thread waits and nothing is due (or all have ended).
bool RunThreads();
void StopThreads();               // from any thread, a guest's too
void HoldThreads(bool hold);       // pause: all guest cores stop where they can, and guest time with them; any thread
// What the setting "cores" means for this game (its title id, or 0) on a PC that can run so many threads at once: true for side
// by side. As in Cemu it is the usual way where the PC has four cores
bool CoresAtTheSameTime(const std::string& setting, uint64 title, unsigned hostThreads);
// After RunThreads: does what the game had asked for and is not done yet (HostWork). EndThreads does it too.
void FinishHostWork();
void EndThreads();                // after RunThreads: gives everything back

#ifdef CAFE_CHECKS
extern void (*g_testGap)();       // called side by side where a wake-up could fall between two steps
#endif
uint64 DecisionHash();            // taking turns: the same for two runs that went the same way
uint64 DecisionCount();
uint64 CoreCycles(int core);

// -- for the console's functions --
PPCContext* CurrentCpu();         // the calling guest thread's registers (null outside of one)
PPCContext* CpuOfCore(int core);  // the registers of the guest thread that has this core, from any host thread (null: none); for crash reports
// For the log when the program has crashed: each core's registers, and which functions had called each other. From any thread
// (on Windows the report is written by one of its own); neither allocates nor locks (cafe_cpu.cpp)
void SayWhereGuestIs(void (*say)(const char* line));
void SayPlace(const PPCContext* cpu, const char* who, void (*say)(const char* line));       // (one thread's part of it)
void SayThreads(void (*say)(const char* line));    // every guest thread: its state, what queue it waits in, and where it is; for a game that hangs
uint64 Cycles();                  // guest time now: the calling core's, or the event's being handled
uint64 Ticks();                   // the same as the console counts it, for all cores: never goes back
constexpr uint64 kCyclesPerTick = Espresso::CORE_CLOCK / Espresso::TIMER_CLOCK;
extern uint64 g_ticksSince2000;   // OSGetTime's value at the start
uint64 TicksToCycles(uint64 osTime);
// Recompiled code's stop point (ppc_check_irq): the thread's time is used up.
void StopPoint(PPCContext& cpu);
// Waiting for another core without letting another thread of this one run
void SpinWait();
// Calls a guest function on the calling thread, arguments in its registers; returns its r3.
uint32 RunGuest(uint32 address);

// Something at a moment in guest time (an alarm, a picture). The function runs under the scheduler
// lock, on no guest thread, and must not wait. All three under the scheduler lock.
using EventId = uint64;
EventId AddEvent(uint64 cycles, void (*function)(void*), void* argument);
void RemoveEvent(EventId id);
uint64 CyclesFromOutside();       // now (before the start: 0), for something the player did: for AddEvent from a thread of the PC
// Work the PC may take a while for (a file): `work` runs on a host thread of its own while the guest
// thread that called waits. The guest sees it done after `cycles`, however long it really took.
void HostWork(uint64 cycles, const std::function<void()>& work);
// The same without waiting: `then` runs as an event does, after `cycles`. Works are done one after the
// other, in the order they were asked for.
void HostWorkThen(uint64 cycles, std::function<void()> work, std::function<void()> then);
// The game has ended; works it had asked for before are still done (what it saves), then no more.
bool LastWork();
// `idle` runs on the works' thread whenever it has had nothing to do for a second, never beside a work, until the
// game ends. Null: nothing. (Tidying that must happen even when the game asks for nothing more: removed saves.)
void SetIdleWork(void (*idle)());

// -- coroutines: several stacks of calls that take turns within one guest thread --
// Goes from the coroutine at guest address `from` to the one at `to`, whose registers are loaded already.
// known: `to` was left by a switch before and goes on from there; otherwise it starts at its lr.
// Comes back when something switches to `from`.
void SwitchCoroutine(uint32 from, uint32 to, bool known);
void ForgetCoroutine(uint32 coroutine);      // the game makes a new one in its place

// -- for coreinit_Thread.cpp, all under the scheduler lock --
void NewThread(OSThread_t* thread);
void ForgetThread(OSThread_t* thread);
void ThreadReady(OSThread_t* thread, int core);   // now in that core's run queue
void ThreadTaken(int core);                       // no longer in it
void Attention(OSThread_t* thread);               // its core looks again at its next stop point
}

// The scheduler lock (coreinit_Scheduler.h) and, holding it, letting the next thread run: the caller's
// goes on when its turn comes again (or, waiting, when something woke it).
void PPCCore_switchToSchedulerWithLock();
void PPCCore_switchToScheduler();
