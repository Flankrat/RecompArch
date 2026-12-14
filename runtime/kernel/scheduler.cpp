// SPDX-License-Identifier: GPL-2.0-only
#include "../gx/gx_stats.h"
#include "scheduler.h"
#include "threads.h"
#include "../cpu/cpu.h"
#include "../log.h"
#include "../platform/platform.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

struct EventType
{
    const char* name;
    SchedCallback cb;
    bool lazy;   // the timer thread doesn't wake the game for it (Sched_RegisterEvent)
};

struct Pending
{
    int event;
    uint64_t tb;
    uint64_t userdata;
};

static std::vector<EventType> s_types;
static std::vector<Pending> s_pending;      // guest-thread only
static std::atomic<uint64_t> s_nextDeadline{ ~0ull };   // the next event of any kind (idle skipping)
static std::atomic<uint64_t> s_timerDeadline{ ~0ull };  // the next one the timer thread wakes the game for
static PlatformEvent* s_timerWake = nullptr;
static PlatformEvent* s_idleWake = nullptr;

int Sched_RegisterEvent(const char* name, SchedCallback cb, bool lazy)
{
    s_types.push_back({ name, cb, lazy });
    return (int)s_types.size() - 1;
}

static void Recompute()
{
    uint64_t next = ~0ull, hard = ~0ull;
    for (auto& p : s_pending)
    {
        if (p.tb < next) next = p.tb;
        if (p.tb < hard && !s_types[p.event].lazy) hard = p.tb;
    }
    bool armed;
    uint64_t dec = Dec_Deadline(&armed);
    if (armed && dec < next) next = dec;
    if (armed && dec < hard) hard = dec;
    uint64_t oldAny = s_nextDeadline.exchange(next);
    bool earlierLazy = next < oldAny && next < hard;   // (a lazy event sooner than the timer waits for)
    // (the timer thread spins only for these: TimerThread)
    next = hard;
    uint64_t old = s_timerDeadline.exchange(next);
    // an earlier deadline, or the due one consumed (the timer thread waits for that after
    // raising it, and must look at the next one right away: scheduler.cpp TimerThread)
    if (s_timerWake && ((next != old && (next < old || old <= Timebase_Now())) || earlierLazy))
        s_timerWake->Set();
}

void Sched_ScheduleAt(int event, uint64_t tb, uint64_t userdata)
{
    s_pending.push_back({ event, tb, userdata });
    Recompute();
}

void Sched_ScheduleIn(int event, uint64_t ticks, uint64_t userdata)
{
    Sched_ScheduleAt(event, Timebase_Now() + ticks, userdata);
}

void Sched_Cancel(int event)
{
    for (size_t i = 0; i < s_pending.size();)
    {
        if (s_pending[i].event == event)
            s_pending.erase(s_pending.begin() + i);
        else
            i++;
    }
    Recompute();
}

// Hooks run on the game thread before due events (e.g. completions from I/O threads).
static std::vector<void (*)()> s_pollHooks;
void Sched_AddPollHook(void (*fn)()) { s_pollHooks.push_back(fn); }

void Sched_RunDue(uint64_t upTo)
{
    for (auto fn : s_pollHooks) fn();
    uint64_t now = std::min(Timebase_Now(), upTo);
    bool ran = false;
    for (;;)
    {
        int best = -1;
        for (size_t i = 0; i < s_pending.size(); i++)
            if (s_pending[i].tb <= now && (best < 0 || s_pending[i].tb < s_pending[best].tb))
                best = (int)i;
        if (best < 0)
            break;
        Pending p = s_pending[best];
        s_pending.erase(s_pending.begin() + best);
        s_types[p.event].cb(p.userdata, (int64_t)(now - p.tb));
        ran = true;
    }
    // The deadlines only change when an event ran (scheduling and cancelling recompute them
    // themselves) or the decrementer's did (taken, or written: Dec_Write kicks too). This runs
    // on every interrupt check and idle pass, so working them out again each time was a good
    // part of the game thread's time on the scheduler
    static uint64_t lastDec = 0;
    static bool lastArmed = false;
    bool armed;
    uint64_t dec = Dec_Deadline(&armed);
    if (ran || dec != lastDec || armed != lastArmed)
    {
        lastDec = dec;
        lastArmed = armed;
        Recompute();
    }
}

void Sched_Kick()
{
    Recompute();
}

// Guest time moves again after Timebase_Freeze: the timer thread may be waiting for a deadline
// it worked out while time stood still, so it looks again
void Sched_TimeResumed()
{
    if (s_timerWake) s_timerWake->Set();
}

void Sched_WakeIdle()
{
    if (s_idleWake)
        s_idleWake->Set();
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
    // Run anything already due; otherwise sleep until the timer thread or a
    // hardware completion signals us.
    for (int spins = 0; spins < 1000; spins++)
    {
        Sched_RunDue();
        Irq_Update();
        if (g_ppcIrqPending)
            return;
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
        s_idleWake->Wait(2);
    }
}

// Late events made the game's audio replay stale buffers (stutter) and could delay VI
// interrupts, so the waits are precise (platform: a high-resolution timer).
static void WaitTicks(uint64_t ticks)
{
    Platform_TimerWait(*s_timerWake, ticks * 10000000ull / TB_FREQ);   // 100 ns units
}

static void TimerThread()
{
    Platform_TimerThreadSetup();
    for (;;)
    {
        uint64_t next = s_timerDeadline.load();
        uint64_t lazy = s_nextDeadline.load();   // (a lazy event's, when it is sooner)
        uint64_t now = Timebase_Now();
        // (in host time: guest time may stand still for a while, Timebase_Repay)
        uint64_t left = Timebase_HostTicksUntil(next);
        if (next <= now || lazy <= now)
        {
            // RECOMP_SLOW_SAMPLE diagnostics: the game thread has not taken a due event for >3 ms
            static const bool sample = getenv("RECOMP_SLOW_SAMPLE") != nullptr;
            if (sample)
            {
                static uint64_t sampledFor = 0;
                if (now - next > TB_FREQ * 3 / 1000 && sampledFor != next)
                {
                    sampledFor = next;
                    void Crash_SampleSlowGuest();
                    Crash_SampleSlowGuest();
                }
            }
            g_ppcIrqPending = 1;
            s_idleWake->Set();
            // wait for the guest to consume it (or a new earlier deadline); Recompute wakes
            // this wait as soon as the guest has run it, so a next event due a few
            // microseconds on isn't missed by the timer's late wake-up
            WaitTicks(TB_FREQ / 2000);   // 0.5 ms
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
        WaitTicks(std::min(left, Timebase_HostTicksUntil(lazy)));
#else
        // (waking that much early: the rest is the short spin above, so the event is on time)
        WaitTicks(std::min(left - TB_FREQ * kSpinUnderUs / 1000000, Timebase_HostTicksUntil(lazy)));
#endif
    }
}

void Sched_Init()
{
    s_timerWake = new PlatformEvent();
    s_idleWake = new PlatformEvent();
    std::thread(TimerThread).detach();
}
