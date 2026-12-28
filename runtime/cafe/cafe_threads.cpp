// SPDX-License-Identifier: GPL-3.0-or-later
#include "cafe_threads.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <map>
#include <thread>
#include <unordered_map>

#include "../kernel/core_pace.h"
#include "../platform/fiber.h"
#include "cafe_loader.h"
#include "coreinit/coreinit_Scheduler.h"
#include "coreinit/coreinit_Thread.h"

using HostClock = std::chrono::steady_clock;
using ThreadState = OSThread_t::THREAD_STATE;

uint8* memory_base = nullptr;

namespace coreinit
{
extern CafeStaticVar<OSThreadQueue, 3> g_coreRunQueue;
void __OSRemoveThreadFromRunQueues(OSThread_t* thread);
void __OSThreadLoadContext(PPCContext* cpu, OSThread_t* thread);
void __OSThreadStoreContext(PPCContext* cpu, OSThread_t* thread);
}

namespace cafe
{
uint64 g_ticksSince2000 = 0;
#ifdef CAFE_CHECKS
void (*g_testGap)() = nullptr;
#endif

namespace
{
constexpr int kCores = Espresso::CORE_COUNT;
constexpr size_t kFiberStack = 256u << 20;   // as for GameCube/Wii threads: address space, not real memory
constexpr sint32 kQuantum = 45000;     // how long a thread keeps out others of its priority (Cemu's value)
constexpr sint32 kPublish = 2000;      // side by side: how often a core tells the others its clock
constexpr sint32 kCallCost = 60, kYieldCost = 200;
// A thread that gives up its turn again and again with nothing done in between only waits for something. Each time costs it
// twice the time then, up to 6 microseconds. Paper Mario Color Splash has three of them, 5.5 million times a second: changing
// from one to the next took all of the PC's time. Once it does some work the cost is the usual one again.
constexpr sint32 kNothingDone = 300, kMostYieldCost = 8000;
// The same for one that waits in a loop of its own, without giving up its turn: The Wonderful 101's workers look through their
// lists of jobs over and over, which took three quarters of the PC's time. Such a loop comes by with the same values in
// all registers again and again; one that works has a pointer or a count that moves on. And it asks nothing of the system in
// between: a thread that wakes another one and then does the same short piece of work, round after round, comes by with the
// same values too, and time taken from it there would let the other one see that work undone.
constexpr size_t kPlacesKept = 16;
// While it waits it gets little time at once, so that it comes by here again soon: a loop that asks for a mutex and gives it back
// each round takes the PC far longer than the guest.
constexpr sint32 kWaitingTurn = 400;
// And the same for one that sleeps for 3 or 8 microseconds, looks, and sleeps again: Tank! Tank! Tank! has several of them, which
// made 475,000 alarms a second. Each such sleep lasts at least twice as long as the one before, up to 50 microseconds; one that
// is longer anyway stays as it is, and once the thread has done something it sleeps as long as it asks for again.
constexpr uint64 kLittleDone = 1000, kLongestShortSleep = 62500;
constexpr sint32 kFirstSpinCost = 500;
constexpr int kSpins = 200;           // side by side: looks at the others' clocks before it sleeps
constexpr auto kMostLag = std::chrono::milliseconds(50);
constexpr uint64 Never = CorePace::Never;

struct GuestThread
{
    EspressoContext cpu{};            // its registers while it runs
    OSThread_t* thread = nullptr;
    void* fiber = nullptr;
    sint64 quantum = 0;
    std::array<uint64, kPlacesKept> places{};      // what was in its registers at its last stop points
    uint32 nextPlace = 0;
    uint32 asked = 0;                 // counts what it asks of the system (each takes the scheduler's lock)
    sint32 spinCost = 0;              // what a stop point costs it while it only waits
    uint64 worksSince = 0;            // the core's time when it last went on after giving up its turn
    sint32 yieldCost = kYieldCost;    // what giving up its turn costs it now
    uint64 shortestSleep = 0;         // in cycles, while it only sleeps and looks
    uint64 readyAt = 0;               // since when it can run, and the core that made it so (-1: an event)
    int readyBy = -1;
    uint32 interrupts = 1;            // 0 after OSDisableInterrupts: no other thread gets this core
    bool started = false;
};

struct Core
{
    int index = 0;
    GuestThread* current = nullptr;   // has the core until it waits, ends or has to make room
    GuestThread* gone = nullptr;      // has ended, but its fiber was still the running one
    void* dispatcher = nullptr;       // the fiber that chooses, one per host thread
    sint32 given = 0;                  // current's cycles_left when its time was last counted
    std::atomic<bool> attention{false};   // look for a better thread before the time is used up
    uint32 jitter = 0;
};

struct Coroutine                      // one that waits for its turn
{
    GuestThread* thread;
    void* fiber;
};

struct Job                            // HostWork
{
    std::function<void()> work, then;
    bool done = false;
};
struct Event
{
    void (*function)(void*);
    void* argument;
    const Job* job;                   // has to be done first (null: nothing)
};

SchedulerSettings s_settings;
CorePace s_pace;
Core s_cores[kCores];
std::map<uint32, Coroutine> s_coroutines;   // by guest address
std::mutex s_mutex;                   // the scheduler lock
std::condition_variable s_changed;    // side by side, and for what comes from other host threads
int s_sleepers = 0;
std::atomic<uint64> s_wanted{Never};  // the slowest core's clock a sleeper waits for
std::atomic<bool> s_stop{false};
bool s_stuck = false;
std::unordered_map<OSThread_t*, GuestThread*> s_threads;   // (never walked: its order is the PC's)
std::map<std::pair<uint64, EventId>, Event> s_events;
std::unordered_map<EventId, uint64> s_eventTimes;
EventId s_lastEvent = 0;
std::atomic<uint64> s_lastTick{0};
HostClock::time_point s_hostStart;    // the PC's time at guest time 0
HostClock::time_point s_heldSince;
bool s_held = false;                  // paused
bool s_started = false;               // guest time goes on: s_hostStart is set
std::deque<Job*> s_jobs;
std::condition_variable s_jobAdded;
std::thread s_worker;
std::atomic<bool> s_workerStop{false};
std::atomic<void (*)()> s_idleWork{nullptr};    // SetIdleWork
constexpr std::chrono::seconds kIdleStep{ 1 };

// Per host thread. A fiber can go on on another host thread than the one it stopped on, so these are
// only reached through calls: a compiler would otherwise keep their address across a switch.
thread_local Core* t_core = nullptr;      // whose guest thread runs here now (null: none)
thread_local int t_locked = 0;
thread_local uint64 t_event = Never;      // the time of the event being handled
[[gnu::noinline]] Core* ThisCore() { return t_core; }
[[gnu::noinline]] void SetThisCore(Core* core) { t_core = core; }
[[gnu::noinline]] int Locked() { return t_locked; }
[[gnu::noinline]] void SetLocked(int depth) { t_locked = depth; }
[[gnu::noinline]] uint64 EventTime() { return t_event; }
[[gnu::noinline]] void SetEventTime(uint64 at) { t_event = at; }

// It was at a stop point again as it had been before (CostOfWaiting)
bool OnlyWaits(const GuestThread& thread) { return thread.spinCost >= kFirstSpinCost; }

GuestThread* Current()
{
    Core* core = ThisCore();
    return core ? core->current : nullptr;
}
GuestThread* Find(OSThread_t* thread)
{
    const auto it = s_threads.find(thread);
    return it == s_threads.end() ? nullptr : it->second;
}

// In tests: time passes just where another core could get in between
void TestGap()
{
#ifdef CAFE_CHECKS
    if (g_testGap) g_testGap();
#endif
}

// ------------------------------------------------------------------ sleeping and waking host threads
void WakeSleepers()
{
    if (s_sleepers) s_changed.notify_all();
}
// Sleeps until something changes or the slowest core's clock reaches `wanted`; not at all if mayGoOn says
// that the wait is over already. The caller looks at its condition again afterwards, always.
// Everything it can wait for but the clocks changes under the lock, so no wake-up can fall between
// looking and sleeping. A clock moves without it: here s_wanted is set first and the condition looked at
// (again) after that, while a core sets its clock first and then looks at s_wanted (GoOn). One of the
// two sees the other.
template <class MayGoOn>
void Sleep(uint64 wanted, MayGoOn mayGoOn, const HostClock::time_point* until = nullptr)
{
    if (wanted != Never && s_pace.Slowest() < wanted) s_wanted = std::min(s_wanted.load(), wanted);
    if (mayGoOn()) return;
    s_sleepers++;
    std::unique_lock lock(s_mutex, std::adopt_lock);
    if (until) s_changed.wait_until(lock, *until);
    else s_changed.wait(lock);
    lock.release();
    s_sleepers--;
}
void SleepUntilChange(const HostClock::time_point* until = nullptr)
{
    Sleep(Never, [] { return false; }, until);
}
void AfterClockMoved()
{
    if (s_pace.Slowest() < s_wanted) return;
    s_wanted = Never;                 // (whoever still needs one sets it again)
    WakeSleepers();
}

// ------------------------------------------------------------------ guest time
// Counts what the core's thread has done since the last time.
uint64 CountQuietly(Core& core)
{
    GuestThread& thread = *core.current;
    const sint32 used = core.given - thread.cpu.cycles_left;
    core.given = thread.cpu.cycles_left;
    thread.quantum -= used;
    s_pace.Spend(core.index, (uint64)used);
    return (uint64)used;
}
void Count(Core& core)
{
    CountQuietly(core);
    AfterClockMoved();
}
void Give(Core& core, sint32 cycles)
{
    core.given = core.current->cpu.cycles_left = cycles;
}
void SetNextEvent()
{
    s_pace.EventAt(s_events.empty() ? Never : s_events.begin()->first.first);
}

// The PC's time at which the guest may be at `at`
HostClock::time_point HostTimeOf(uint64 at)
{
    const uint64 seconds = at / Espresso::CORE_CLOCK, rest = at % Espresso::CORE_CLOCK;
    return s_hostStart + std::chrono::seconds(seconds) + std::chrono::nanoseconds(rest * 1000000000ull / Espresso::CORE_CLOCK);
}
// The first event is due in guest time: may it happen now? If not, sleeps a while.
bool EventAllowed()
{
    const auto& [key, event] = *s_events.begin();
    if (event.job && !event.job->done)
    {
        SleepUntilChange();
        return false;
    }
    if (!s_settings.realTime) return true;
    const HostClock::time_point then = HostTimeOf(key.first), now = HostClock::now();
    if (now >= then)
    {
        // The PC was too slow: guest time simply falls behind, instead of a game that races to catch up.
        if (now - then > kMostLag) s_hostStart += now - then - kMostLag;
        return true;
    }
    SleepUntilChange(&then);
    return false;
}
void Fire()
{
    const auto first = s_events.begin();
    const auto [at, id] = first->first;
    const Event event = first->second;
    s_events.erase(first);
    s_eventTimes.erase(id);
    SetNextEvent();
    s_pace.Note(0xFFFF, (uint32)id, at);
    SetEventTime(at);
    event.function(event.argument);
    SetEventTime(Never);
    WakeSleepers();
}

// ------------------------------------------------------------------ who runs next
bool Allowed(const OSThread_t* thread, int core) { return thread->context.hasCoreAffinitySet((uint32)core); }
// When a thread in a core's run queue can start there: another core's wake-up takes a moment to arrive.
uint64 ReadyFor(const GuestThread& thread, int core)
{
    return thread.readyAt + (thread.readyBy < 0 || thread.readyBy == core ? 0 : s_pace.Get().wakeDelay);
}
struct Ready
{
    GuestThread* best = nullptr;      // the one to run at that time: lowest number, longest in the queue
    uint64 first = Never;             // the earliest any thread can start
    uint64 better = Never;            // the earliest a thread that `than` has to make room for can start
};
Ready LookThrough(int core, uint64 now, const OSThread_t* than = nullptr)
{
    Ready ready;
    for (OSThread_t* t = coreinit::g_coreRunQueue[core].head.GetPtr(); t; t = t->linkRun[core].next.GetPtr())
    {
        GuestThread* thread = Find(t);
        cemu_assert(thread);
        const uint64 at = ReadyFor(*thread, core);
        ready.first = std::min(ready.first, at);
        if (than && t->effectivePriority < than->effectivePriority) ready.better = std::min(ready.better, at);
        if (at <= now && (!ready.best || t->effectivePriority < ready.best->thread->effectivePriority)) ready.best = thread;
    }
    return ready;
}
void UpdateStart(int core)
{
    if (!s_cores[core].current) s_pace.StartAt(core, LookThrough(core, 0).first);
}
bool HasToMakeRoom(const Core& core)
{
    const GuestThread& thread = *core.current;
    if (&thread == core.gone) return true;       // (another core ended it)
    if (!thread.interrupts) return false;
    if (thread.thread->suspendCounter > 0 || !Allowed(thread.thread, core.index)) return true;
    const Ready ready = LookThrough(core.index, s_pace.Clock(core.index));
    if (!ready.best) return false;
    const sint32 theirs = ready.best->thread->effectivePriority, own = thread.thread->effectivePriority;
    return theirs < own || (theirs == own && thread.quantum <= 0);
}
// Two threads that wait for each other in step could stay in step for ever; a little variation in the
// time each gets ends that (Cemu's remedy and numbers, coreinit_Thread.cpp: Mario Party 10's start).
sint64 Quantum(Core& core)
{
    const uint32 now = core.jitter;
    core.jitter = (uint32)((uint64)now * 279470273ull % 0xFFFFFFFBull);
    return kQuantum + (now & 0x7F);
}
void PutOn(Core& core)
{
    s_pace.Begin(core.index, s_pace.Start(core.index));
    const uint64 now = s_pace.Clock(core.index);
    GuestThread* thread = LookThrough(core.index, now).best;
    cemu_assert(thread && !core.current);
    OSThread_t* t = thread->thread;
    core.current = thread;
    coreinit::__OSRemoveThreadFromRunQueues(t);
    t->state = ThreadState::STATE_RUNNING;
    if (!thread->started)
    {
        thread->started = true;
        coreinit::__OSThreadLoadContext(&thread->cpu.ppc, t);
        thread->cpu.ppc.msr = t->context.srr1;
    }
    thread->cpu.ppc.reserve = 0;      // (lwarx's hold on a word ends with the thread's turn)
    thread->cpu.core = (uint32)core.index;
    thread->interrupts = 1;
    thread->quantum = Quantum(core);
    thread->worksSince = now;
    t->context.upir = (uint32)core.index;
    t->quantumTicks = kQuantum;
    t->wakeUpTime = now / kCyclesPerTick;
    t->wakeUpCount = t->wakeUpCount + 1;
    s_pace.Note((uint32)core.index, memory_getVirtualOffsetFromPointer(t), now);
}
// The core's thread leaves it: to the end of the run queues if it could go on, else wherever it waits.
void TakeOff(Core& core)
{
    GuestThread* thread = core.current;
    core.current = nullptr;
    if (thread != core.gone)
    {
        OSThread_t* t = thread->thread;
        t->requestFlags = (OSThread_t::REQUEST_FLAG_BIT)(t->requestFlags & OSThread_t::REQUEST_FLAG_CANCEL);
        coreinit::__OSThreadStoreContext(&thread->cpu.ppc, t);   // (for the game to look at)
        if (t->state == ThreadState::STATE_RUNNING)
        {
            t->state = ThreadState::STATE_READY;
            thread->readyAt = s_pace.Clock(core.index);
            thread->readyBy = core.index;
            coreinit::__OSAddReadyThreadToRunQueue(t);
        }
    }
    UpdateStart(core.index);
    s_pace.Idle(core.index);          // (last: the others go by its clock until its next start is known)
    WakeSleepers();
}
void Free(GuestThread* thread)
{
    if (thread->fiber) Fiber_Delete(thread->fiber);
    std::erase_if(s_coroutines, [thread](const auto& entry) {
        if (entry.second.thread != thread) return false;
        Fiber_Delete(entry.second.fiber);
        return true;
    });
    delete thread;
}
void CoroutineFiber(void* argument)
{
    __OSUnlockScheduler();
    PPCContext& cpu = ((GuestThread*)argument)->cpu.ppc;
    // (a coroutine whose function returns starts it again: that is where its lr still points)
    for (const uint32 function = cpu.lr;;) CallGuest(cpu, function);
}

void GuestFiber(void* argument)
{
    GuestThread* thread = (GuestThread*)argument;
    __OSUnlockScheduler();            // (whoever switches to a guest fiber holds the lock)
    PPCContext& cpu = thread->cpu.ppc;
    CallGuest(cpu, cpu.srr0);
    coreinit::OSExitThread((sint32)cpu.r[3]);
    cemu_assert(!"a guest thread that has ended goes on");
}
void Resume(Core& core)
{
    GuestThread* thread = core.current;
    if (!thread->fiber)
    {
        thread->fiber = Fiber_Create(kFiberStack, GuestFiber, thread);
        cemu_assert(thread->fiber);
    }
    SetThisCore(&core);
    Fiber_Switch(thread->fiber);
    SetThisCore(nullptr);
}
void FreeGone(Core& core)
{
    if (!core.gone || core.gone == core.current) return;
    Free(core.gone);
    core.gone = nullptr;
}

// The whole of the scheduling, on a fiber of its own under the lock: for all cores in turn (own null),
// or for one of the three side by side.
void Dispatch(Core* own)
{
    __OSLockScheduler();
    while (!s_stop)
    {
        for (Core& core : s_cores)
            if (!own || own == &core) FreeGone(core);
        if (s_held)
        {
            SleepUntilChange();
            continue;
        }
        Core* core = own;
        if (!own)
        {
            const CorePace::Turn turn = s_pace.Next();
            if (turn.what == CorePace::What::Nothing) { s_stuck = s_stop = true; break; }
            if (turn.what == CorePace::What::Event)
            {
                if (EventAllowed()) Fire();
                continue;
            }
            core = &s_cores[turn.core];
        }
        else if (s_pace.EventDue())
        {
            if (EventAllowed()) Fire();
            continue;
        }
        else if (own->current && !s_pace.MayGoOn(own->index))
        {
            TestGap();
            Sleep(s_pace.NeededToGoOn(own->index), [&] { return s_pace.MayGoOn(own->index); });
            continue;
        }
        else if (!own->current && !s_pace.MayStart(own->index))
        {
            if (s_pace.Next().what == CorePace::What::Nothing) { s_stuck = s_stop = true; break; }
            TestGap();
            Sleep(std::min(s_pace.Start(own->index), s_pace.Event()), [&] { return s_pace.MayStart(own->index) || s_pace.EventDue(); });
            continue;
        }

        if (core->current && HasToMakeRoom(*core))
        {
            TakeOff(*core);
            continue;
        }
        if (!core->current)
        {
            PutOn(*core);
            WakeSleepers();
        }
        GuestThread& thread = *core->current;
        if (thread.quantum <= 0) thread.quantum = Quantum(*core);
        uint64 cycles = own ? kPublish : s_pace.Length(core->index);
        cycles = std::min(cycles, (uint64)thread.quantum);
        if (OnlyWaits(thread)) cycles = std::min(cycles, (uint64)kWaitingTurn);
        const uint64 now = s_pace.Clock(core->index), better = LookThrough(core->index, now, thread.thread).better;
        core->attention = better != Never;
        if (better != Never && better > now) cycles = std::min(cycles, better - now);
        Give(*core, (sint32)cycles);
        Resume(*core);
    }
    s_changed.notify_all();
    __OSUnlockScheduler();
}
void HostThread(Core* own)
{
    void* const fiber = Fiber_FromThread();
    for (Core& core : s_cores)
        if (!own || own == &core) core.dispatcher = fiber;
    Dispatch(own);
}

// Side by side, without the lock: counts the time and says whether the core may simply go on.
bool GoOn(Core& core)
{
    CountQuietly(core);
    TestGap();
    GuestThread& thread = *core.current;
    for (int spins = 0;; spins++)
    {
        const uint64 slowest = s_pace.Slowest();
        if (s_stop || core.attention || thread.quantum <= 0 || slowest >= s_wanted || slowest >= s_pace.Event()) return false;
        if (s_pace.MayGoOn(core.index)) break;
        if (spins == kSpins) return false;
#if defined(__x86_64__)
        __builtin_ia32_pause();
#elif defined(__aarch64__)
        __asm__ volatile("yield");
#endif
    }
    Give(core, (sint32)std::min<sint64>(OnlyWaits(thread) ? kWaitingTurn : kPublish, thread.quantum));
    return true;
}
// Back to the dispatcher; returns when the calling guest thread's turn comes again, maybe on another
// core. The lock is held before and after, however deep the guest had taken it.
void LetOthersRun()
{
    Core* core = ThisCore();
    cemu_assert(core);
    const int depth = Locked();
    SetLocked(1);
    Fiber_Switch(core->dispatcher);
    SetLocked(depth);
}
// The thread has to come by the dispatcher soon, whatever time it was given.
void StopSoon(Core& core)
{
    Count(core);
    Give(core, 0);
}

void Worker()
{
    std::unique_lock lock(s_mutex);
    for (;;)
    {
        if (!s_jobAdded.wait_for(lock, kIdleStep, [] { return s_workerStop || !s_jobs.empty(); }))
        {
            // (a second with nothing to do: the idle work, on this thread, so it never runs beside a work)
            if (void (*idle)() = s_idleWork.load())
            {
                lock.unlock();
                idle();
                lock.lock();
            }
            continue;
        }
        if (s_jobs.empty()) return;   // (not before what the game had asked for is done: it may be a save)
        Job* job = s_jobs.front();
        s_jobs.pop_front();
        lock.unlock();
        job->work();
        lock.lock();
        job->done = true;
        s_changed.notify_all();
    }
}
void JobDue(void* argument)
{
    std::unique_ptr<Job> job((Job*)argument);
    job->then();
}
EventId AddEventFor(uint64 cycles, void (*function)(void*), void* argument, const Job* job)
{
    cemu_assert_debug(Locked());
    const EventId id = ++s_lastEvent;
    s_events[{cycles, id}] = { function, argument, job };
    s_eventTimes[id] = cycles;
    SetNextEvent();
    // the calling thread's own time must not go past it
    if (Core* core = ThisCore(); core && core->current && cycles < s_pace.Clock(core->index) + (uint64)std::max(core->given, 0)) StopSoon(*core);
    WakeSleepers();
    return id;
}
}

// ------------------------------------------------------------------ for the console's functions
PPCContext* CpuOfCore(int core)
{
    GuestThread* thread = core >= 0 && core < kCores ? s_cores[core].current : nullptr;
    return thread ? &thread->cpu.ppc : nullptr;
}
void SayThreads(void (*say)(const char* line))
{
    std::lock_guard lock(s_mutex);
    std::vector<GuestThread*> all;
    for (const auto& [thread, guest] : s_threads) all.push_back(guest);
    std::sort(all.begin(), all.end(), [](const GuestThread* a, const GuestThread* b) { return a->thread < b->thread; });
    for (const GuestThread* guest : all)
    {
        const OSThread_t* t = guest->thread;
        const std::string who = std::format("thread {:08X} state {} suspended {} priority {} affinity {} waits in {:08X}", MEMPTR<const void>(t).GetMPTR(),
                                            (int)(OSThread_t::THREAD_STATE)t->state, (sint32)t->suspendCounter, (sint32)t->effectivePriority, t->context.getAffinity(),
                                            t->currentWaitQueue.GetMPTR());
        SayPlace(&guest->cpu.ppc, who.c_str(), say);
    }
}
PPCContext* CurrentCpu()
{
    GuestThread* thread = Current();
    return thread ? &thread->cpu.ppc : nullptr;
}
uint64 Cycles()
{
    if (EventTime() != Never) return EventTime();
    Core* core = ThisCore();
    if (!core) return 0;              // (before the first thread runs)
    return s_pace.Clock(core->index) + (uint64)(sint64)(core->given - core->current->cpu.cycles_left);
}
uint64 Ticks()
{
    const uint64 now = Cycles() / kCyclesPerTick;
    uint64 last = s_lastTick;
    while (last < now && !s_lastTick.compare_exchange_weak(last, now)) {}
    return std::max(last, now);
}
uint64 TicksToCycles(uint64 osTime)
{
    if (osTime <= g_ticksSince2000) return 0;
    const uint64 ticks = osTime - g_ticksSince2000;
    return ticks > (Never - 1) / kCyclesPerTick ? Never - 1 : ticks * kCyclesPerTick;
}
bool CoresAtTheSameTime(const std::string& setting, unsigned hostThreads)
{
    return setting == "auto" ? hostThreads >= 8 : setting == "side";
}
void CountAsked()
{
    if (GuestThread* thread = Current()) thread->asked++;
}
void AskedNothing()
{
    if (GuestThread* thread = Current()) thread->asked--;
}
uint64 SleepLength(uint64 ticks)
{
    Core* core = ThisCore();
    if (!core || !core->current) return ticks;
    GuestThread& thread = *core->current;
    if (Cycles() - thread.worksSince >= kLittleDone) thread.shortestSleep = 0;
    else thread.shortestSleep = std::clamp<uint64>(2 * thread.shortestSleep, kFirstSpinCost, kLongestShortSleep);
    return std::max(ticks, thread.shortestSleep / kCyclesPerTick);
}
void ChargeCall(PPCContext& cpu) { espresso(cpu).cycles_left -= kCallCost; }

// What a stop point costs the thread on top of its time: something once it has been there with the same registers
sint32 CostOfWaiting(GuestThread& thread, const PPCContext& cpu)
{
    // (r, f, lr, ctr and cr lie one behind the other; four sums side by side are several times faster than one)
    constexpr size_t kWords = (offsetof(PPCContext, cr) + sizeof cpu.cr) / 8;
    static_assert(offsetof(PPCContext, r) == 0 && kWords == 85);
    std::array<uint64, 4> sums{ thread.asked, 1, 2, 3 };
    for (size_t i = 0; i < kWords; i++)
    {
        uint64 word;
        memcpy(&word, (const uint8*)&cpu + 8 * i, 8);
        uint64& one = sums[i % 4];
        one = std::rotl((one ^ word) * 0x9E3779B97F4A7C15ull, 29);
    }
    uint64 sum = 0;
    for (const uint64 one : sums) sum = std::rotl((sum ^ one) * 0x9E3779B97F4A7C15ull, 29);
    if (std::find(thread.places.begin(), thread.places.end(), sum) != thread.places.end())
    {
        return thread.spinCost = std::clamp(2 * thread.spinCost, kFirstSpinCost, kMostYieldCost);
    }
    thread.places[thread.nextPlace++ % kPlacesKept] = sum;
    thread.spinCost /= 4;             // (it may work again, or be a list of jobs that changed)
    return 0;
}

void StopPoint(PPCContext& ctx)
{
    Core* core = ThisCore();
    if (Locked())                     // the game holds the scheduler lock itself: nobody else can run
    {
        CountQuietly(*core);
        Give(*core, kPublish);
        return;
    }
    // (no further than the next event: an alarm that wakes a thread on this core isn't kept waiting by one that only waits)
    if (const sint32 cost = CostOfWaiting(*core->current, ctx))
    {
        const uint64 now = Cycles(), event = s_pace.Event();
        espresso(ctx).cycles_left -= event > now ? (sint32)std::min<uint64>(cost, event - now) : 0;
    }
    if (s_settings.sideBySide && GoOn(*core)) return;
    const uint32 asked = core->current->asked;
    __OSLockScheduler();
    LetOthersRun();
    __OSUnlockScheduler();
    Current()->asked = asked;         // (that was us, not the game)
}
void SpinWait()
{
    PPCContext& cpu = *CurrentCpu();
    espresso(cpu).cycles_left -= kYieldCost;
    if (espresso(cpu).cycles_left < 0)
    {
        GuestThread* thread = Current();
        const uint32 interrupts = thread->interrupts;
        thread->interrupts = 0;
        StopPoint(cpu);
        thread->interrupts = interrupts;
    }
}
uint32 RunGuest(uint32 address)
{
    PPCContext& cpu = *CurrentCpu();
    const uint32 lr = cpu.lr;
    cpu.r[1] -= 16 * 4;               // (where PPCCallback.h put arguments beyond the eighth)
    cpu.lr = 0;
    CallGuest(cpu, address);
    cpu.r[1] += 16 * 4;
    cpu.lr = lr;
    return cpu.r[3];
}

EventId AddEvent(uint64 cycles, void (*function)(void*), void* argument)
{
    return AddEventFor(cycles, function, argument, nullptr);
}
uint64 CyclesFromOutside()
{
    uint64 latest = 0;
    for (const Core& core : s_cores) latest = std::max(latest, s_pace.Clock(core.index));
    if (!s_settings.realTime || !s_started) return latest;
    // A thread runs: guest time is where it is, which lies behind the PC's when the game is too much for this PC
    for (const Core& core : s_cores)
        if (core.current) return latest;
    // (when all cores wait, their clocks stand still. An event far in the past would look like a PC that
    // is much too slow, and guest time would be held back by as much: EventAllowed)
    const std::chrono::nanoseconds passed = HostClock::now() - s_hostStart;
    return std::max<uint64>(latest, (uint64)(std::chrono::duration<double>(passed).count() * Espresso::CORE_CLOCK));
}
void RemoveEvent(EventId id)
{
    const auto it = s_eventTimes.find(id);
    if (it == s_eventTimes.end()) return;
    s_events.erase({it->second, id});
    s_eventTimes.erase(it);
    SetNextEvent();
}
void HostWorkThen(uint64 cycles, std::function<void()> work, std::function<void()> then)
{
    __OSLockScheduler();
    if (!s_worker.joinable()) s_worker = std::thread(Worker);
    Job* job = new Job{ std::move(work), std::move(then) };
    s_jobs.push_back(job);
    s_jobAdded.notify_one();
    AddEventFor(Cycles() + cycles, JobDue, job, job);
    __OSUnlockScheduler();
}
bool LastWork() { return s_workerStop; }
void SetIdleWork(void (*idle)()) { s_idleWork = idle; }
void HostWork(uint64 cycles, const std::function<void()>& work)
{
    StackAllocator<coreinit::OSThreadQueue> queue;
    coreinit::OSThreadQueue* waiting = queue.GetPointer();
    coreinit::OSInitThreadQueue(waiting);
    __OSLockScheduler();
    HostWorkThen(cycles, work, [waiting] { waiting->wakeupEntireWaitQueue(false); });
    waiting->queueAndWait(coreinit::OSGetCurrentThread());
    __OSUnlockScheduler();
}

void SwitchCoroutine(uint32 from, uint32 to, bool known)
{
    if (from == to && known) return;
    __OSLockScheduler();              // (until the other side is running: nobody may take `from` before we left it)
    GuestThread* thread = Current();
    const auto next = s_coroutines.find(to);
    if (known && (next == s_coroutines.end() || next->second.thread != thread))
    {
        __OSUnlockScheduler();
        GameFailed("The game goes on with a coroutine that it copied, that has ended, or that belongs to another thread.");
    }
    void* fiber = nullptr;
    if (next != s_coroutines.end())
    {
        if (known) fiber = next->second.fiber;
        else Fiber_Delete(next->second.fiber);
        s_coroutines.erase(next);
    }
    if (!fiber) fiber = Fiber_Create(kFiberStack, CoroutineFiber, thread);
    cemu_assert(fiber);
    const auto [entry, isNew] = s_coroutines.try_emplace(from, Coroutine{ thread, thread->fiber });
    if (!isNew)
    {
        Fiber_Delete(entry->second.fiber);
        entry->second = { thread, thread->fiber };
    }
    thread->fiber = fiber;
    Fiber_Switch(fiber);
    __OSUnlockScheduler();
}
void ForgetCoroutine(uint32 coroutine)
{
    __OSLockScheduler();
    if (const auto it = s_coroutines.find(coroutine); it != s_coroutines.end())
    {
        Fiber_Delete(it->second.fiber);
        s_coroutines.erase(it);
    }
    __OSUnlockScheduler();
}

// ------------------------------------------------------------------ for coreinit_Thread.cpp
void NewThread(OSThread_t* thread)
{
    GuestThread*& entry = s_threads[thread];
    cemu_assert(!entry);
    entry = new GuestThread{};
    entry->thread = thread;
}
void ForgetThread(OSThread_t* thread)
{
    const auto it = s_threads.find(thread);
    if (it == s_threads.end()) return;
    GuestThread* gone = it->second;
    s_threads.erase(it);
    for (Core& core : s_cores)
        if (core.current == gone)
        {
            core.gone = gone;         // (mostly its own fiber is the one asking)
            core.attention = true;
            return;
        }
    Free(gone);
}
void ThreadReady(OSThread_t* thread, int core)
{
    GuestThread* guest = Find(thread);
    cemu_assert(guest);
    Core* here = ThisCore();
    if (EventTime() != Never || (here && here->current))   // (else TakeOff has set them)
    {
        guest->readyAt = Cycles();
        guest->readyBy = here ? here->index : -1;
    }
    s_cores[core].attention = true;
    UpdateStart(core);
    if (here && here->index == core && here->current) StopSoon(*here);
    WakeSleepers();
}
void ThreadTaken(int core)
{
    UpdateStart(core);
    WakeSleepers();                   // (another core may have waited for this one to start first)
}
void Attention(OSThread_t* thread)
{
    const GuestThread* guest = Find(thread);
    for (Core& core : s_cores)
        if (core.current && core.current == guest)
        {
            core.attention = true;
            if (ThisCore() == &core) StopSoon(core);
        }
}

// ------------------------------------------------------------------ starting and ending
SchedulerSettings SettingsFromEnvironment(SchedulerSettings settings)
{
    if (const char* way = getenv("RECOMP_SCHED"))
    {
        if (!strcmp(way, "parallel")) settings.sideBySide = true;
        else if (!strcmp(way, "turns")) settings.sideBySide = false;
        else LOG_WARN("RECOMP_SCHED={}: only turns and parallel are known", way);
    }
    if (const char* seed = getenv("RECOMP_SCHED_SEED")) settings.seed = strtoull(seed, nullptr, 0);
    return settings;
}
void StartThreads(uint8* base, const SchedulerSettings& settings)
{
    memory_base = base;
    s_settings = settings;
    s_pace.Reset({ .cores = kCores, .seed = settings.seed });
    for (int i = 0; i < kCores; i++)
    {
        s_cores[i].index = i;
        s_cores[i].jitter = 12345;    // (Cemu's start value, for every core)
        for (uint64 n = settings.seed % 1000; n; n--) Quantum(s_cores[i]);
    }
    s_stuck = false;                  // (s_stop: EndThreads. Somebody may have stopped the game already)
    s_lastTick = 0;
    ResetSystem();
    coreinit::g_coreinitStaticData.Allocate();
    coreinit::MapThreadExports();
    coreinit::InitializeSchedulerLock();
    coreinit::InitializeThread();
    coreinit::InitializeConcurrency();
}
bool RunThreads()
{
    __OSLockScheduler();
    s_hostStart = HostClock::now();
    if (s_held) s_heldSince = s_hostStart;   // (paused before it began)
    s_started = true;
    __OSUnlockScheduler();
    std::vector<std::thread> threads;
    if (s_settings.sideBySide)
        for (Core& core : s_cores) threads.emplace_back(HostThread, &core);
    else
        threads.emplace_back(HostThread, nullptr);
    for (std::thread& thread : threads) thread.join();
    return s_stuck;
}
void StopThreads()
{
    s_stop = true;
    __OSLockScheduler();
    s_changed.notify_all();
    if (Core* core = ThisCore()) StopSoon(*core);
    __OSUnlockScheduler();
}
void HoldThreads(bool hold)
{
    __OSLockScheduler();
    const HostClock::time_point now = HostClock::now();
    if (hold && !s_held) s_heldSince = now;
    if (!hold && s_held) s_hostStart += now - s_heldSince;    // (no time has passed for the game)
    s_held = hold;
    for (Core& core : s_cores) core.attention = true;
    s_changed.notify_all();
    __OSUnlockScheduler();
}
void FinishHostWork()
{
    if (s_worker.joinable())
    {
        { std::lock_guard lock(s_mutex); s_workerStop = true; }
        s_jobAdded.notify_all();
        s_worker.join();
        s_workerStop = false;
    }
}
void EndThreads()
{
    s_held = s_started = false;
    FinishHostWork();
    // (work that is no longer waited for: its event is still there, the list of those to do may not be)
    s_jobs.clear();
    for (const auto& [key, event] : s_events) delete event.job;
    for (const auto& [thread, guest] : s_threads) Free(guest);
    s_threads.clear();
    for (Core& core : s_cores)
    {
        core.current = nullptr;
        FreeGone(core);
    }
    s_events.clear();
    s_eventTimes.clear();
    s_lastEvent = 0;
    s_stop = false;
    s_wanted = Never;
    coreinit::g_coreinitStaticData.Deallocate();
}
uint64 DecisionHash() { return s_pace.Hash(); }
uint64 DecisionCount() { return s_pace.Decisions(); }
uint64 CoreCycles(int core) { return s_pace.Clock(core); }
}

// ------------------------------------------------------------------ the names Cemu's files use
void __OSLockScheduler(void*)
{
    if (cafe::Locked() == 0)
    {
        cafe::s_mutex.lock();
        cafe::SetLocked(1);
        if (cafe::Core* core = cafe::ThisCore(); core && core->current)
        {
            core->current->asked++;
            cafe::Count(*core);
        }
        return;
    }
    cafe::SetLocked(cafe::Locked() + 1);   // (only a game that took it itself, through the export)
}
void __OSUnlockScheduler(void*)
{
    cemu_assert_debug(cafe::Locked() > 0);
    cafe::SetLocked(cafe::Locked() - 1);
    if (cafe::Locked() == 0) cafe::s_mutex.unlock();
}
bool __OSHasSchedulerLock() { return cafe::Locked() > 0; }
bool __OSTryLockScheduler(void*)
{
    if (cafe::Locked() == 0 && !cafe::s_mutex.try_lock()) return false;
    cafe::SetLocked(cafe::Locked() + 1);
    return true;
}
void PPCCore_switchToSchedulerWithLock()
{
    cafe::TakeOff(*cafe::ThisCore());
    cafe::LetOthersRun();
}
void PPCCore_switchToScheduler()
{
    using namespace cafe;
    __OSLockScheduler();
    Core& core = *ThisCore();
    GuestThread& thread = *core.current;
    CountQuietly(core);
    const uint64 worked = s_pace.Clock(core.index) - thread.worksSince;
    thread.yieldCost = worked < (uint64)kNothingDone ? std::min(2 * thread.yieldCost, kMostYieldCost) : kYieldCost;
    thread.cpu.cycles_left -= thread.yieldCost;
    Count(core);                      // (the dispatcher takes the time as it stands)
    thread.worksSince = s_pace.Clock(core.index);
    PPCCore_switchToSchedulerWithLock();
    __OSUnlockScheduler();
}

uint8* PPCInterpreter_PushAndReturnStackPointer(sint32 offset)
{
    PPCContext& cpu = *cafe::CurrentCpu();
    return memory_base + (cpu.r[1] -= (uint32)offset);
}
void PPCInterpreterModifyStackPointer(sint32 offset) { cafe::CurrentCpu()->r[1] -= (uint32)offset; }

namespace coreinit
{
OSThread_t* OSGetCurrentThread()
{
    cafe::GuestThread* thread = cafe::Current();
    return thread ? thread->thread : nullptr;
}
sint32 OSGetCoreId()
{
    const cafe::Core* core = cafe::ThisCore();
    return core ? core->index : 1;    // (before the game runs: its main core)
}
uint32 OSIsInterruptEnabled()
{
    const cafe::GuestThread* thread = cafe::Current();
    return thread ? thread->interrupts : 0;
}
uint32 OSDisableInterrupts()
{
    cafe::GuestThread* thread = cafe::Current();
    if (!thread) return 0;
    const uint32 before = thread->interrupts;
    thread->interrupts = 0;
    return before;
}
uint32 OSRestoreInterrupts(uint32 interruptMask)
{
    cafe::GuestThread* thread = cafe::Current();
    if (!thread) return 0;
    const uint32 before = thread->interrupts;
    thread->interrupts = interruptMask;
    // a thread that had to wait for this moment gets the core at the next stop point
    if (cafe::Core* core = cafe::ThisCore(); !before && interruptMask && core->attention)
    {
        __OSLockScheduler();
        cafe::StopSoon(*core);
        __OSUnlockScheduler();
    }
    return before;
}
uint32 OSEnableInterrupts() { return OSRestoreInterrupts(1); }

void InitializeSchedulerLock()
{
    cafeExportRegister("coreinit", __OSLockScheduler, 0);
    cafeExportRegister("coreinit", __OSUnlockScheduler, 0);
    cafeExportRegister("coreinit", OSDisableInterrupts, 0);
    cafeExportRegister("coreinit", OSEnableInterrupts, 0);
    cafeExportRegister("coreinit", OSRestoreInterrupts, 0);
    cafeExportRegister("coreinit", OSIsInterruptEnabled, 0);
    cafeExportRegister("coreinit", OSGetCoreId, 0);
}
}
