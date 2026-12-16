// SPDX-License-Identifier: GPL-2.0-only
#include "../gx/gx_stats.h"
// Guest-time events and the timer thread that tells the game thread when one is due.
#include "scheduler.h"
#include "threads.h"
#include "../cpu/cpu.h"
#include "../platform/platform.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <thread>
#include <vector>

void Crash_SampleSlowGuest();   // platform/*/crash.cpp (RECOMP_SLOW_SAMPLE)

// A registered kind of event
struct EventType
{
    const char* name;
    SchedCallback cb;
    bool lazy;   // the timer thread doesn't wake the game for it (Sched_RegisterEvent)
};

// A scheduled occurrence of an event (game thread only)
struct Pending
{
    int event;           // index into s_types
    uint64_t tb;         // due at this timebase value
    uint64_t userdata;   // handed to the callback
};

static std::vector<EventType> s_types;
static std::vector<Pending> s_pending;
// The deadlines, read by the timer thread (the decrementer's counts too while it is armed):
static std::atomic<uint64_t> s_nextDeadline{ ~0ull };   // the next event of any kind
static std::atomic<uint64_t> s_timerDeadline{ ~0ull };  // the next one the timer thread wakes the game for
// Wakes the timer thread (a deadline changed) and the game thread's idle wait
static PlatformEvent* s_timerWake = nullptr;
static PlatformEvent* s_idleWake = nullptr;

int Sched_RegisterEvent(const char* name, SchedCallback cb, bool lazy)
{
    s_types.push_back({ name, cb, lazy });
    return (int)s_types.size() - 1;
}

// Works the two deadlines out again from the pending events and the decrementer, and wakes the
// timer thread when it has to look at them
static void RecomputeDeadlines()
{
    uint64_t next = ~0ull, hard = ~0ull;
    for (const Pending& p : s_pending)
    {
        // the earliest of all, and the earliest one the timer thread wakes the game for
        if (p.tb < next) next = p.tb;
        if (p.tb < hard && !s_types[p.event].lazy) hard = p.tb;
    }
    // the decrementer's interrupt counts as both while it is armed
    bool armed = false;
    const uint64_t dec = Dec_Deadline(&armed);
    if (armed && dec < next) next = dec;
    if (armed && dec < hard) hard = dec;
    uint64_t oldAny = s_nextDeadline.exchange(next);
    bool earlierLazy = next < oldAny && next < hard;   // (a lazy event sooner than the timer waits for)
    // (the timer thread spins only for these: TimerThread)
    next = hard;
    uint64_t old = s_timerDeadline.exchange(next);
    // a changed deadline that is earlier, or replaces the due one consumed (the timer thread
    // waits for that after raising it, and must look at the next one right away: TimerThread);
    // or a lazy event became the soonest
    if ((next != old && (next < old || old <= Timebase_Now())) || earlierLazy)
    {
        if (s_timerWake) s_timerWake->Set();
    }
}

void Sched_ScheduleAt(int event, uint64_t tb, uint64_t userdata)
{
    s_pending.push_back({ event, tb, userdata });
    RecomputeDeadlines();
}

void Sched_ScheduleIn(int event, uint64_t ticks, uint64_t userdata) { Sched_ScheduleAt(event, Timebase_Now() + ticks, userdata); }

void Sched_Cancel(int event)
{
    std::erase_if(s_pending, [&](const Pending& p) { return p.event == event; });
    RecomputeDeadlines();
}

// The poll hooks: called first whenever due events are processed (game thread), ahead of any
// event
static std::vector<void (*)()> s_pollHooks;
void Sched_AddPollHook(void (*fn)()) { s_pollHooks.push_back(fn); }

void Sched_RunDue(uint64_t upTo)
{
    for (void (*fn)() : s_pollHooks) fn();
    bool ran = false;
    // the time is read once: the events due by then (capped by upTo) run, each told how late it
    // is from that time
    const uint64_t limit = std::min(Timebase_Now(), upTo);
    for (;;)
    {
        // the earliest event due by the limit; the first scheduled of equal ones
        auto due = s_pending.end();
        for (auto it = s_pending.begin(); it != s_pending.end(); ++it)
            if (it->tb <= limit && (due == s_pending.end() || it->tb < due->tb)) due = it;
        if (due == s_pending.end()) break;
        // taken out before its callback runs, which may schedule it again
        const Pending p = *due;
        s_pending.erase(due);
        ran = true;
        s_types[p.event].cb(p.userdata, (int64_t)(limit - p.tb));
    }
    // This runs at every interrupt check, so the deadlines are worked out again only when
    // something changed: an event ran, or the decrementer was set or disarmed since last time
    static uint64_t lastDec = ~0ull;
    static bool lastArmed = false;
    bool armed = false;
    const uint64_t dec = Dec_Deadline(&armed);
    if (ran || dec != lastDec || armed != lastArmed)
    {
        lastDec = dec;
        lastArmed = armed;
        RecomputeDeadlines();
    }
}

void Sched_Kick() { RecomputeDeadlines(); }

// Guest time moves again after Timebase_Freeze: the timer thread may be waiting for a deadline
// it worked out while time stood still, so it looks again
void Sched_TimeResumed()
{
    if (s_timerWake) s_timerWake->Set();
}

void Sched_WakeIdle()
{
    if (s_idleWake) s_idleWake->Set();
}

// Idle skipping, as Dolphin's (Core/CoreTiming.cpp Idle, with Throttle keeping emulated time
// to real time): the game idles, and its next event is less than SKIP_MAX away, so guest
// time moves on to it at once (Timebase_Skip) instead of the timer thread spinning to it on
// a host core (it spins for waits under 1 ms: TimerThread). Guest time gets ahead of real
// time by at most AHEAD_MAX; the next time the game idles with nothing near, it is paid back
// (Timebase_Repay: guest time stands still until real time is there), so the game runs at
// real speed on average. RECOMP_NO_IDLE_SKIP=1 turns it off.
static constexpr uint64_t SKIP_MAX_US = 1000, AHEAD_MAX_US = 4000;
static const bool s_idleSkip = !getenv("RECOMP_NO_IDLE_SKIP");

static bool s_inIdleWait = false;
bool Sched_InIdleWait() { return s_inIdleWait; }

void Sched_IdleWait()
{
    struct InIdle { InIdle() { s_inIdleWait = true; } ~InIdle() { s_inIdleWait = false; } } inIdle;
    for (int pass = 0; pass < 1000; pass++)
    {
        // what is due now may raise the interrupt the game waits for
        Sched_RunDue();
        Irq_Update();
        if (g_ppcIrqPending) return;
        if (s_idleSkip)
        {
            uint64_t next = s_nextDeadline.load(), now = Timebase_Now();
            if (next != ~0ull && next > now && next - now <= SKIP_MAX_US * TB_FREQ / 1000000 &&
                Timebase_Ahead() + (next - now) <= AHEAD_MAX_US * TB_FREQ / 1000000)
            {
                Timebase_Skip(next - now);
                continue;   // it's due now
            }
            Timebase_Repay();   // waiting for real: the time skipped is paid back first
        }
        GameWaitTimer idle(GameWait::Idle);   // (Show graphics statistics: the game thread's idle time)
        // until something wakes it (an interrupt raised), 2 ms at most
        if (s_idleWake) s_idleWake->Wait(2);
    }
}

// Host time in timebase units -> the precise timer's 100 ns units (no header: the timer thread
// and the unit test use it). Converted as whole seconds plus the remainder, so no product can
// overflow. A wait over kMaxHns is clamped to it (100 years: never reached in practice, and
// small enough that a platform can turn it into signed 64-bit nanoseconds and add it to the
// clock's current reading without overflowing either).
uint64_t Sched_TimerWaitHns(uint64_t ticks)
{
    constexpr uint64_t kHnsPerSec = 10000000;
    constexpr uint64_t kMaxHns = kHnsPerSec * 3600 * 24 * 365 * 100;
    const uint64_t secs = ticks / TB_FREQ;
    if (secs >= kMaxHns / kHnsPerSec) return kMaxHns;
    const uint64_t hns = secs * kHnsPerSec + (ticks % TB_FREQ) * kHnsPerSec / TB_FREQ;
    return std::min(hns, kMaxHns);
}

// The timer thread's wait: one wait for the whole of `ticks` (host time, timebase units),
// ended early only by the timer wake (a deadline changed, or guest time resumed)
static void WaitTicks(uint64_t ticks)
{
    Platform_TimerWait(*s_timerWake, Sched_TimerWaitHns(ticks));
}

// How long the timer thread sleeps before it looks again (host time, timebase units; no
// header: the timer thread and the unit test use it). untilNext: the time until the next
// ordinary event, untilAny: until the next event of any kind (sooner when a lazy one comes
// first), early: how far ahead of an ordinary event to wake for the spin that takes it the
// rest of the way. Only the ordinary deadline is moved up by that margin: a lazy event gets
// no spin, so it is slept to exactly. (Taking the margin off a lazy event under 200 us away
// left nothing to sleep, and the thread turned round every microsecond reading the clock.)
uint64_t Sched_TimerSleepTicks(uint64_t untilNext, uint64_t untilAny, uint64_t early)
{
    const uint64_t forOrdinary = untilNext > early ? untilNext - early : 0;
    return std::min(forOrdinary, untilAny);
}

// Raises the game's interrupt check when an event is due
static void TimerThread()
{
    Platform_TimerThreadSetup();
    Thread_SetName("Scheduler timer");
    const bool slowSample = getenv("RECOMP_SLOW_SAMPLE") != nullptr;
    uint64_t sampledFor = ~0ull;   // (the deadline already sampled once)
    for (;;)
    {
        const uint64_t next = s_timerDeadline.load(), now = Timebase_Now();   // (the next one the game is woken for)
        uint64_t lazy = s_nextDeadline.load();   // (a lazy event's, when it is sooner)
        // Nothing scheduled at all: wait for a schedule (RecomputeDeadlines sets the wake as
        // soon as a deadline appears, the old one being "never"), with no timeout
        if (lazy == ~0ull)
        {
            s_timerWake->Wait(0xFFFFFFFFu);
            continue;
        }
        // Only lazy events still to come (a deadline of "never" reads as due in host time):
        // wait for a schedule, or for the lazy one to come due, then look again
        if (next == ~0ull && lazy > now)
        {
            WaitTicks(Timebase_HostTicksUntil(lazy));
            continue;
        }
        // (in host time: guest time may stand still for a while, Timebase_Repay)
        uint64_t left = Timebase_HostTicksUntil(next);
        if (next <= now || lazy <= now)
        {
            // (with RECOMP_SLOW_SAMPLE set: an event overdue by more than 3 ms and still not
            // run gets one sample of where the game thread is)
            const uint64_t due = std::min(next, lazy);
            if (slowSample && now - due > TB_FREQ * 3 / 1000 && sampledFor != due)
            {
                sampledFor = due;
                Crash_SampleSlowGuest();
            }
            // the game's next interrupt check runs it; an idle game is woken for it
            g_ppcIrqPending = 1;
            if (s_idleWake) s_idleWake->Set();
            // then wait 0.5 ms at most: RecomputeDeadlines sets the timer wake, which ends
            // this wait as soon as the guest has run it, so a next event due a few
            // microseconds on isn't missed by the timer's late wake-up
            Platform_TimerWait(*s_timerWake, 5000);
            continue;
        }
        // The next event under a millisecond away: spin to it instead of a timer wait, which
        // Windows wakes ~0.4-0.8 ms late (as Dolphin's PrecisionTimer::SleepUntil does,
        // Source/Core/Common/Timer.cpp: a waitable timer for most of a wait, a spin for the
        // last ~1 ms). A game waiting on IOS has a request and its reply microseconds apart
        // (taken 8 us after the game sends it, answered ~70 us later): each paid that delay
        // twice, ~1.4 ms per request, and Brawl's first-boot save (~28,600 writes of 512
        // bytes) took 75 s instead of ~4. (Spinning on the game thread instead slowed the
        // game; spinning only while it idles left the save at ~22 s.)
        // A lazy event (Sched_RegisterEvent) gets no spin: a timer wait, which wakes it up to
        // ~0.5-1 ms late. The DSP's slices every 26 us kept this thread spinning on a host core;
        // woken this way the DSP catches up on what it is owed (hw/dsp.cpp LleAccrue)
        // Linux and Android wait precisely (Platform_TimerThreadSetup sets the timer slack to
        // 1 ns: a condition-variable wait wakes some 50-100 us late), so the spin there is only
        // for the last 200 us: a phone runs out of cores and battery first, and a spin of up to
        // 1 ms before every VI, audio and disc event kept this thread busy for much of its time
#ifdef _WIN32
        constexpr uint64_t kSpinUnderUs = 1000;
#else
        constexpr uint64_t kSpinUnderUs = 200;
#endif
        if (left < TB_FREQ * kSpinUnderUs / 1000000)
        {
            // (until it's due, or the deadline changes: then the loop looks again). Spun on the
            // host counter, to the host time it is due at: Timebase_Now updates a word every
            // thread shares (it keeps guest time monotonic), and two of those per turn of this
            // loop kept that cache line bouncing between this core and the game thread's
            static const uint64_t freq = Platform_PerfFrequency();
            const uint64_t until = Platform_PerfCounter() + std::min(left, Timebase_HostTicksUntil(lazy)) * freq / TB_FREQ;
            while (s_timerDeadline.load(std::memory_order_relaxed) == next && s_nextDeadline.load(std::memory_order_relaxed) == lazy &&
                   Platform_PerfCounter() < until)
                std::this_thread::yield();
            continue;
        }
#ifdef _WIN32
        const uint64_t early = 0;   // (Windows sleeps the whole way; the spin covers its late wake-up)
#else
        // (waking that much before an ordinary event: the rest is the short spin above, so the
        // event is on time)
        const uint64_t early = TB_FREQ * kSpinUnderUs / 1000000;
#endif
        WaitTicks(Sched_TimerSleepTicks(left, Timebase_HostTicksUntil(lazy), early));
    }
}

// Makes the two wake events, once (no header: Sched_Init, and the unit test, which looks at the
// timer thread's wake decision without starting that thread)
void Sched_MakeWakeEvents()
{
    if (!s_timerWake) s_timerWake = new PlatformEvent();
    if (!s_idleWake) s_idleWake = new PlatformEvent();
}

void Sched_Init()
{
    Sched_MakeWakeEvents();
    std::thread(TimerThread).detach();
}
