// SPDX-License-Identifier: GPL-2.0-or-later
// The guest-time scheduler (runtime/kernel/scheduler.cpp): events run earliest first (the
// first scheduled of equal ones), only those due by min(now, upTo), each told how late it is
// from that capped time (read once per Sched_RunDue); lazy and non-lazy events; cancelling; an
// event scheduled from a callback; the timer thread's wait. The timer thread is not started.
#include "kernel_test.h"
#include "cpu/cpu.h"
#include "gx/gx_stats.h"
#include "kernel/scheduler.h"
#include "platform/platform.h"

#include <cstdint>
#include <vector>

// scheduler.cpp's functions with no header (the timer thread's arithmetic)
uint64_t Sched_TimerWaitHns(uint64_t ticks);
uint64_t Sched_TimerSleepTicks(uint64_t untilNext, uint64_t untilAny, uint64_t early);
void Sched_MakeWakeEvents();

// ---- the clock and the rest of what scheduler.cpp calls, made up
static uint64_t s_now = 1000;            // guest time (Timebase_Now)
static uint64_t s_advancePerRead = 0;    // guest time moving on as it is read
uint64_t Timebase_Now()
{
    const uint64_t t = s_now;
    s_now += s_advancePerRead;
    return t;
}
void Timebase_Skip(uint64_t ticks) { s_now += ticks; }
uint64_t Timebase_Ahead() { return 0; }
void Timebase_Repay() {}
uint64_t Timebase_HostTicksUntil(uint64_t tb) { return tb > s_now ? tb - s_now : 0; }
uint64_t Dec_Deadline(bool* armed)
{
    *armed = false;
    return 0;
}
// (the idle wait's interrupt test: counted, and it raises the check flag so the wait ends)
int g_ktIrqUpdates = 0;
void Irq_Update()
{
    g_ktIrqUpdates++;
    g_ppcIrqPending = 1;
}
void Crash_SampleSlowGuest() {}
// the platform's events: Set is counted (the timer thread's wake decision)
int g_ktEventSets = 0;
PlatformEvent::PlatformEvent() : impl(nullptr) {}
PlatformEvent::~PlatformEvent() {}
void PlatformEvent::Set() { g_ktEventSets++; }
void PlatformEvent::Wait(uint32_t) {}
void Platform_TimerThreadSetup() {}
void Platform_TimerWait(PlatformEvent&, uint64_t) {}
uint64_t Platform_PerfCounter() { return 0; }
uint64_t Platform_PerfFrequency() { return 1; }
void Thread_SetName(const char*) {}
namespace gxstats
{
bool g_on = false;
void AddWait(GameWait, double) {}
}

namespace
{
// what the callbacks saw
struct Ran
{
    int who;
    uint64_t userdata;
    int64_t late;
};
std::vector<Ran> s_ran;
int s_evA, s_evB, s_evLazy, s_evChain;
void CbA(uint64_t ud, int64_t late) { s_ran.push_back({ 0, ud, late }); }
void CbB(uint64_t ud, int64_t late) { s_ran.push_back({ 1, ud, late }); }
void CbLazy(uint64_t ud, int64_t late) { s_ran.push_back({ 2, ud, late }); }
// schedules event A again, due at once (a callback rescheduling itself, as VI and audio do)
void CbChain(uint64_t ud, int64_t late)
{
    s_ran.push_back({ 3, ud, late });
    if (ud) Sched_ScheduleAt(s_evA, s_now - 5, 99);
}

// nothing pending, the clock at `now`
void Reset(uint64_t now)
{
    s_ran.clear();
    s_now = now;
    s_advancePerRead = 0;
    for (int e : { s_evA, s_evB, s_evLazy, s_evChain }) Sched_Cancel(e);
}

void Ordering()
{
    // ---- earliest first, whatever the order they were scheduled in; equal ones in schedule order
    Reset(1000);
    Sched_ScheduleAt(s_evA, 900, 1);
    Sched_ScheduleAt(s_evB, 500, 2);
    Sched_ScheduleAt(s_evA, 700, 3);
    Sched_ScheduleAt(s_evB, 700, 4);
    Sched_ScheduleAt(s_evA, 1500, 5);   // not due yet
    Sched_RunDue();
    CHECK_EQ(s_ran.size(), (size_t)4);
    if (s_ran.size() == 4)
    {
        CHECK_EQ(s_ran[0].userdata, 2u);
        CHECK_EQ(s_ran[1].userdata, 3u);
        CHECK_EQ(s_ran[2].userdata, 4u);
        CHECK_EQ(s_ran[3].userdata, 1u);
        CHECK_EQ(s_ran[0].who, 1);
        CHECK_EQ(s_ran[3].who, 0);
        // lateness from now (1000)
        CHECK_EQ(s_ran[0].late, (int64_t)500);
        CHECK_EQ(s_ran[1].late, (int64_t)300);
        CHECK_EQ(s_ran[3].late, (int64_t)100);
    }
    // the one not due runs once its time comes, late by how far past it now is
    s_ran.clear();
    s_now = 1600;
    Sched_RunDue();
    CHECK_EQ(s_ran.size(), (size_t)1);
    if (s_ran.size() == 1)
    {
        CHECK_EQ(s_ran[0].userdata, 5u);
        CHECK_EQ(s_ran[0].late, (int64_t)100);
    }
    s_ran.clear();
    Sched_RunDue();
    CHECK_EQ(s_ran.size(), (size_t)0);

    // ---- the upTo cap: only events due by upTo run, late from upTo (not from now)
    Reset(2000);
    Sched_ScheduleAt(s_evA, 1200, 1);
    Sched_ScheduleAt(s_evA, 1500, 2);
    Sched_ScheduleAt(s_evA, 1800, 3);
    Sched_RunDue(1500);
    CHECK_EQ(s_ran.size(), (size_t)2);
    if (s_ran.size() == 2)
    {
        CHECK_EQ(s_ran[0].userdata, 1u);
        CHECK_EQ(s_ran[0].late, (int64_t)300);   // 1500 - 1200
        CHECK_EQ(s_ran[1].userdata, 2u);
        CHECK_EQ(s_ran[1].late, (int64_t)0);     // due exactly at upTo
    }
    // an upTo past now is capped by now
    s_ran.clear();
    Sched_RunDue(5000);
    CHECK_EQ(s_ran.size(), (size_t)1);
    if (s_ran.size() == 1)
    {
        CHECK_EQ(s_ran[0].userdata, 3u);
        CHECK_EQ(s_ran[0].late, (int64_t)200);   // 2000 - 1800
    }

    // ---- the time is read once per call: guest time moving on while callbacks run neither
    // makes more events due in the same call nor changes the lateness
    Reset(3000);
    Sched_ScheduleAt(s_evA, 2900, 1);
    Sched_ScheduleAt(s_evA, 3005, 2);   // due only once the clock has moved on
    s_advancePerRead = 10;
    Sched_RunDue();
    CHECK_EQ(s_ran.size(), (size_t)1);
    if (s_ran.size() == 1) CHECK_EQ(s_ran[0].late, (int64_t)100);
    s_advancePerRead = 0;
    s_ran.clear();
    Sched_RunDue();   // (now 3010 or more)
    CHECK_EQ(s_ran.size(), (size_t)1);
    if (s_ran.size() == 1) CHECK_EQ(s_ran[0].userdata, 2u);

    // ---- lazy events run like any other when due, in time order with the rest
    Reset(4000);
    Sched_ScheduleAt(s_evLazy, 3900, 7);
    Sched_ScheduleAt(s_evB, 3950, 8);
    Sched_ScheduleAt(s_evLazy, 4100, 9);
    Sched_RunDue();
    CHECK_EQ(s_ran.size(), (size_t)2);
    if (s_ran.size() == 2)
    {
        CHECK_EQ(s_ran[0].who, 2);
        CHECK_EQ(s_ran[0].late, (int64_t)100);
        CHECK_EQ(s_ran[1].who, 1);
        CHECK_EQ(s_ran[1].late, (int64_t)50);
    }

    // ---- cancel removes every pending occurrence of that event, and only that event
    Reset(5000);
    Sched_ScheduleAt(s_evA, 4000, 1);
    Sched_ScheduleAt(s_evB, 4100, 2);
    Sched_ScheduleAt(s_evA, 4200, 3);
    Sched_Cancel(s_evA);
    Sched_RunDue();
    CHECK_EQ(s_ran.size(), (size_t)1);
    if (s_ran.size() == 1) CHECK_EQ(s_ran[0].who, 1);

    // ---- cancel keeps the order of the events it leaves: three survivors due at the same
    // time, with a cancelled event queued between them, run in the order they were scheduled
    Reset(5000);
    Sched_ScheduleAt(s_evB, 4100, 1);
    Sched_ScheduleAt(s_evA, 4100, 2);   // cancelled below
    Sched_ScheduleAt(s_evB, 4100, 3);
    Sched_ScheduleAt(s_evA, 4100, 4);   // cancelled below
    Sched_ScheduleAt(s_evB, 4100, 5);
    Sched_Cancel(s_evA);
    Sched_RunDue();
    CHECK_EQ(s_ran.size(), (size_t)3);
    if (s_ran.size() == 3)
    {
        CHECK_EQ(s_ran[0].userdata, 1u);
        CHECK_EQ(s_ran[1].userdata, 3u);
        CHECK_EQ(s_ran[2].userdata, 5u);
    }

    // ---- ScheduleIn is relative to now
    Reset(6000);
    Sched_ScheduleIn(s_evA, 50, 1);
    s_now = 6040;
    Sched_RunDue();
    CHECK_EQ(s_ran.size(), (size_t)0);
    s_now = 6070;
    Sched_RunDue();
    CHECK_EQ(s_ran.size(), (size_t)1);
    if (s_ran.size() == 1) CHECK_EQ(s_ran[0].late, (int64_t)20);

    // ---- an event a callback schedules, already due by the call's time, runs in the same
    // call (late from that same time)
    Reset(7000);
    Sched_ScheduleAt(s_evChain, 6900, 1);
    Sched_RunDue();
    CHECK_EQ(s_ran.size(), (size_t)2);
    if (s_ran.size() == 2)
    {
        CHECK_EQ(s_ran[0].who, 3);
        CHECK_EQ(s_ran[1].who, 0);
        CHECK_EQ(s_ran[1].userdata, 99u);
        CHECK_EQ(s_ran[1].late, (int64_t)5);
    }
}

// the timer thread's wait: the whole time in one wait, in 100 ns units, with no 100 ms cap;
// exact for ordinary times and clamped (not wrapped) for huge ones
void TimerWaitUnits()
{
    const uint64_t f = TB_FREQ;
    CHECK_EQ(Sched_TimerWaitHns(0), 0ull);
    CHECK_EQ(Sched_TimerWaitHns(f / 1000), 10000ull);           // 1 ms
    CHECK_EQ(Sched_TimerWaitHns(f / 5), 2000000ull);            // 200 ms
    CHECK_EQ(Sched_TimerWaitHns(f * 3600), 36000000000ull);     // an hour, in one wait
    const uint64_t odd = 123456789ull;
    CHECK_EQ(Sched_TimerWaitHns(odd), odd * 10000000ull / f);
    // huge waits (an event years away, or "never") clamp to 100 years instead of wrapping
    const uint64_t cap = 10000000ull * 3600 * 24 * 365 * 100;
    CHECK_EQ(Sched_TimerWaitHns(~0ull), cap);
    CHECK_EQ(Sched_TimerWaitHns(~0ull / 2), cap);
    const uint64_t fifty = 10000000ull * 3600 * 24 * 365 * 50;   // 50 years: not clamped
    CHECK_EQ(Sched_TimerWaitHns(f * 3600 * 24 * 365 * 50), fifty);
    CHECK_EQ(cap <= (uint64_t)INT64_MAX / 100, true);            // fits signed 64-bit ns
}

// how long the timer thread sleeps: the wake-early margin (for the spin) comes off the next
// ordinary event's time only; a lazy event that comes first is slept to exactly
void TimerSleep()
{
    const uint64_t us = TB_FREQ / 1000000, margin = 200 * us;
    // a lazy event under the margin away, the ordinary one far off: sleep until the lazy one
    // (taking the margin off it left 0, and the thread turned round every microsecond)
    CHECK_EQ(Sched_TimerSleepTicks(1000 * us, 100 * us, margin), 100 * us);
    CHECK_EQ(Sched_TimerSleepTicks(5000 * us, 150 * us, margin), 150 * us);
    // a lazy event between (ordinary - margin) and the ordinary event: the spin's wake comes first
    CHECK_EQ(Sched_TimerSleepTicks(1000 * us, 900 * us, margin), 800 * us);
    // no lazy event sooner (the next of any kind is the ordinary one): wake the margin early
    CHECK_EQ(Sched_TimerSleepTicks(1000 * us, 1000 * us, margin), 800 * us);
    // an ordinary event within the margin: no sleep (the spin takes it from here)
    CHECK_EQ(Sched_TimerSleepTicks(150 * us, 150 * us, margin), 0ull);
    // no margin (Windows): the sooner of the two
    CHECK_EQ(Sched_TimerSleepTicks(1000 * us, 100 * us, 0), 100 * us);
    CHECK_EQ(Sched_TimerSleepTicks(1000 * us, 3000 * us, 0), 1000 * us);
}

// how many times the platform's events were Set while `action` ran (here only the timer thread's
// wake is: scheduling and cancelling never touch the idle wake)
template <class F> int SetsDuring(F action)
{
    const int before = g_ktEventSets;
    action();
    return g_ktEventSets - before;
}

// The timer thread's wake decision, made each time the deadlines are worked out again after a
// schedule or a cancel: it is woken when its deadline (the next ordinary event) moves earlier,
// when its deadline moves after the old one had already come due (it raised that one and waits
// for the next), or when a lazy event becomes the soonest of all
void WakeDecision()
{
    Sched_MakeWakeEvents();   // (the wake events, with no timer thread)
    Reset(10000);             // nothing pending: both deadlines "never"
    // an ordinary event where there was none (earlier than "never")
    CHECK_EQ(SetsDuring([] { Sched_ScheduleAt(s_evA, 11000, 1); }), 1);
    // an earlier ordinary event wakes it; a later one does not
    CHECK_EQ(SetsDuring([] { Sched_ScheduleAt(s_evB, 10500, 2); }), 1);
    CHECK_EQ(SetsDuring([] { Sched_ScheduleAt(s_evA, 12000, 3); }), 0);
    // the due deadline consumed: B's 10500 has come due (now 10600); with it gone the deadline
    // is later (11000), and that wakes it
    s_now = 10600;
    CHECK_EQ(SetsDuring([] { Sched_Cancel(s_evB); }), 1);
    // the same move to a later deadline while the old one is still ahead: no wake
    Sched_ScheduleAt(s_evB, 10800, 4);
    CHECK_EQ(SetsDuring([] { Sched_Cancel(s_evB); }), 0);
    // an old deadline exactly at now counts as consumed
    Sched_ScheduleAt(s_evB, 10700, 5);
    s_now = 10700;
    CHECK_EQ(SetsDuring([] { Sched_Cancel(s_evB); }), 1);
    // a lazy event sooner than everything wakes it; a lazy one later than the next ordinary
    // event (11000) does not
    CHECK_EQ(SetsDuring([] { Sched_ScheduleAt(s_evLazy, 10750, 6); }), 1);
    CHECK_EQ(SetsDuring([] { Sched_ScheduleAt(s_evLazy, 11500, 7); }), 0);
    // only lazy events left: the timer's deadline is "never" (no wake as it goes there: it is
    // later), so an ordinary event however far off is earlier than it and wakes it
    CHECK_EQ(SetsDuring([] { Sched_Cancel(s_evA); }), 0);
    CHECK_EQ(SetsDuring([] { Sched_ScheduleAt(s_evA, 900000, 8); }), 1);
    Reset(0);
}
}  // namespace

void SchedulerSuite()
{
    s_evA = Sched_RegisterEvent("A", CbA);
    s_evB = Sched_RegisterEvent("B", CbB);
    s_evLazy = Sched_RegisterEvent("lazy", CbLazy, true);
    s_evChain = Sched_RegisterEvent("chain", CbChain);
    CHECK_EQ(s_evA, 0);
    CHECK_EQ(s_evB, 1);
    CHECK_EQ(s_evLazy, 2);
    Ordering();
    TimerWaitUnits();
    TimerSleep();
    WakeDecision();
}
