// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_cafe_test: checks how a Wii U game's threads are run on three cores (runtime/cafe,
// runtime/kernel/core_pace.h), without a game. The "guest" threads are C++ functions that do what
// recompiled code does: they count their instructions (ESPRESSO_SPEND), use big-endian guest memory
// and call the console's functions.
//
// Every scenario runs taking turns (with several seeds) and side by side, once on a quiet PC and once
// with twice as many busy host threads as the PC has processors. What is checked in each: nothing gets
// lost (updates, wake-ups), nobody starves, and the guest never notices how busy the PC is.
// Usage: recomparch_cafe_test [--quiet | --busy] [--seeds=n] [--load=n] [name of one scenario]. --seeds:
// how many orders to try when taking turns (3); --load: how many busy threads. Every failed check is
// printed; the exit status is zero only when there were none.
#include "../test_harness/test_harness.h"

#include "cafe/cafe_base.h"
#include "cafe/cafe_pad.h"
#include "cafe/cafe_sound.h"
#include "cafe/coreinit/coreinit_Atomic.h"
#include "cafe/coreinit/coreinit_Alarm.h"
#include "cafe/coreinit/coreinit_MessageQueue.h"
#include "cafe/coreinit/coreinit_OSScreen.h"
#include "cafe/cafe_screen.h"
#include "cafe/coreinit/coreinit_Spinlock.h"
#include "cafe/coreinit/coreinit_Thread.h"
#include "cafe/coreinit/coreinit_Time.h"
#include "kernel/core_pace.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

using namespace coreinit;

// ---- what the files under test need from the rest of the program
[[noreturn]] void Fatal(const std::string& text)
{
    std::printf("FATAL: %s\n", text.c_str());
    std::fflush(stdout);
    std::_Exit(1);
}
// CHECK that shows both values
#define CHECK_EQ(got, want)                                                                          \
    do {                                                                                             \
        const auto got_ = (got);                                                                     \
        const auto want_ = (want);                                                                   \
        if (!(got_ == want_)) std::printf("in %s: ", __func__);                                     \
        CHECK(got_ == want_);                                                                        \
        if (!(got_ == want_)) std::printf("    %s: got %s, want %s\n", #got, std::format("{}", got_).c_str(), std::format("{}", want_).c_str()); \
    } while (0)

// ---- guest side helpers
// (not __restrict, as recompiled code has them: these functions call the console's without passing base on)
#define GUEST(name) static void name(PPCContext& ctx, uint8_t* base)
static uint8_t* s_memory;
static constexpr uint32 kShared = 0x10000000;       // words the scenarios use
static constexpr uint32 kObjects = 0x10010000;      // OSThread_t, queues, stacks, handed out from here
static uint32 s_next;
template <class T> static T* Make(uint32 count = 1)
{
    const uint32 at = (s_next + 63) & ~63u;
    s_next = at + (uint32)sizeof(T) * count;
    memset(s_memory + at, 0, sizeof(T) * count);
    return (T*)(s_memory + at);
}
static uint32 Address(const void* p) { return memory_getVirtualOffsetFromPointer(p); }
static uint32 Word(uint32 index) { return ld32n(s_memory, kShared + 4 * index); }

static OSThread_t* MakeThread(uint32 cores, int priority, PPCFunc function, uint32 argument = 0, bool start = true, uint32 attributes = 0)
{
    OSThread_t* thread = Make<OSThread_t>();
    constexpr uint32 kStack = 0x4000;
    uint8* stack = Make<uint8>(kStack);
    CHECK(OSCreateThread(thread, cafe::MakeCallable(function), (sint32)argument, nullptr, stack + kStack, kStack, priority, cores | attributes));
    if (start) OSResumeThread(thread);
    return thread;
}
// n instructions of computing with nothing in them
#define WORK(n)                                                               \
    do {                                                                      \
        for (sint32 left_ = (sint32)(n); left_ > 0; left_ -= 50) { ctx.ctr = (uint32)left_; ESPRESSO_SPEND(50); } \
    } while (0)

static cafe::SchedulerSettings s_settings;
static void Begin(bool realTime = false)
{
    s_settings.realTime = realTime;
    memset(s_memory + kShared, 0, 0x1000);
    s_next = kObjects;
    cafe::StartThreads(s_memory, s_settings);
    InitializeSpinlock();
    InitializeMessageQueue();
    InitializeAlarm();
}
// Runs until every thread waits for good or has ended.
static void Run() { cafe::RunThreads(); }
static void End() { cafe::EndThreads(); }

// ---- lost updates: three cores change one word, and words behind each kind of lock
static OSMutex* s_mutexUsed;
static OSFastMutex* s_fastMutex;
static OSSpinLock* s_spinLock;
static OSSpinLock* s_hardSpinLock;
static OSSemaphore* s_semaphore;
static void AddOne(uint8_t* base, uint32 index, uint32 between, PPCContext& ctx)
{
    const uint32 value = ld32n(base, kShared + 4 * index);
    WORK(between);                       // (a stop point can fall in here)
    st32n(base, kShared + 4 * index, value + 1);
}
GUEST(Updates)
{
    const uint32 times = ctx.r[3];
    for (uint32 i = 0; i < times; i++)
    {
        do
        {
            espresso_lwarx(ctx, base, kShared);
            ctx.r[5] = ld32n(base, kShared) + 1;
            ESPRESSO_SPEND(5);
            espresso_stwcx(ctx, base, kShared, ctx.r[5]);
        } while (!ctx.cr[2]);
        OSLockMutex(s_mutexUsed); AddOne(base, 1, i % 7 * 50, ctx); OSUnlockMutex(s_mutexUsed);
        OSFastMutex_Lock(s_fastMutex); AddOne(base, 2, i % 5 * 50, ctx); OSFastMutex_Unlock(s_fastMutex);
        OSAcquireSpinLock(s_spinLock); AddOne(base, 3, i % 3 * 50, ctx); OSReleaseSpinLock(s_spinLock);
        OSUninterruptibleSpinLock_Acquire(s_hardSpinLock); AddOne(base, 4, i % 4 * 50, ctx); OSUninterruptibleSpinLock_Release(s_hardSpinLock);
        OSWaitSemaphore(s_semaphore); AddOne(base, 5, i % 6 * 50, ctx); OSSignalSemaphore(s_semaphore);
        ESPRESSO_SPEND(20);
    }
}
static void LostUpdates()
{
    Begin();
    OSInitMutex(s_mutexUsed = Make<OSMutex>());
    OSFastMutex_Init(s_fastMutex = Make<OSFastMutex>(), nullptr);
    OSInitSpinLock(s_spinLock = Make<OSSpinLock>());
    OSInitSpinLock(s_hardSpinLock = Make<OSSpinLock>());
    OSInitSemaphore(s_semaphore = Make<OSSemaphore>(), 1);
    constexpr uint32 kTimes = 400, kThreads = 9;
    // on every core alone, and free to move between all three
    for (uint32 i = 0; i < kThreads; i++) MakeThread(i < 6 ? 1u << i % 3 : 7u, 16 + (int)(i % 2), Updates, kTimes);
    Run();
    for (uint32 i = 0; i < 6; i++) CHECK_EQ(Word(i), kTimes * kThreads);
    End();
}

// ---- lost wake-ups: two threads on different cores answer each other; a queue that is always full or
// empty; wake-ups that come before the sleeper sleeps; a condition variable
static OSEvent* s_ask;
static OSEvent* s_answer;
static OSMessageQueue* s_queue;
static OSCond* s_cond;
static constexpr uint32 kRounds = 2000;
GUEST(Asker)
{
    for (uint32 i = 0; i < kRounds; i++)
    {
        OSSignalEvent(s_ask);
        OSWaitEvent(s_answer);
        st32n(base, kShared, i + 1);
        WORK(i % 13 * 50);
    }
}
GUEST(Answerer)
{
    for (uint32 i = 0; i < kRounds; i++)
    {
        OSWaitEvent(s_ask);
        WORK(i % 11 * 50);
        OSSignalEvent(s_answer);
    }
}
GUEST(Sender)
{
    StackAllocator<OSMessage> message;
    for (uint32 i = 0; i < kRounds; i++)
    {
        message->message = i;
        OSSendMessage(s_queue, message.GetPointer(), OS_MESSAGE_BLOCK);
        if (i % 50 < 10) WORK(300);
    }
}
GUEST(Receiver)
{
    StackAllocator<OSMessage> message;
    uint32 inOrder = 0;
    for (uint32 i = 0; i < kRounds; i++)
    {
        OSReceiveMessage(s_queue, message.GetPointer(), OS_MESSAGE_BLOCK);
        inOrder += message->message == i;
        if (i % 50 >= 40) WORK(300);
    }
    st32n(base, kShared + 4, inOrder);
}
GUEST(CondWaiter)
{
    OSLockMutex(s_mutexUsed);
    for (uint32 seen = 0; seen < kRounds;)
    {
        while (ld32n(base, kShared + 8) == seen) OSWaitCond(s_cond, s_mutexUsed);
        seen = ld32n(base, kShared + 8);
    }
    st32n(base, kShared + 4 * (3 + ctx.r[3]), 1);
    OSUnlockMutex(s_mutexUsed);
}
GUEST(CondSignaller)
{
    for (uint32 i = 0; i < kRounds; i++)
    {
        OSLockMutex(s_mutexUsed);
        st32n(base, kShared + 8, i + 1);
        OSSignalCond(s_cond);
        OSUnlockMutex(s_mutexUsed);
        WORK(i % 9 * 50);
    }
}
// The sleeper is told before it sleeps: every kind that remembers has to let it through.
GUEST(EarlyTeller)
{
    OSSignalEvent(s_ask);
    OSSignalSemaphore(s_semaphore);
    OSResumeThread((OSThread_t*)(base + ctx.r[3]));
}
GUEST(LateSleeper)
{
    OSWaitEvent(s_ask);
    OSWaitSemaphore(s_semaphore);
    st32n(base, kShared + 40, 1);
}
static void LostWakeUps()
{
    Begin();
    OSInitEvent(s_ask = Make<OSEvent>(), OSEvent::EVENT_STATE::STATE_NOT_SIGNALED, OSEvent::EVENT_MODE::MODE_AUTO);
    OSInitEvent(s_answer = Make<OSEvent>(), OSEvent::EVENT_STATE::STATE_NOT_SIGNALED, OSEvent::EVENT_MODE::MODE_AUTO);
    MakeThread(1, 16, Asker);
    MakeThread(4, 16, Answerer);
    OSInitMessageQueue(s_queue = Make<OSMessageQueue>(), Make<OSMessage>(3), 3);
    MakeThread(2, 16, Sender);
    MakeThread(1, 17, Receiver);
    OSInitMutex(s_mutexUsed = Make<OSMutex>());
    OSInitCond(s_cond = Make<OSCond>());
    for (uint32 i = 0; i < 3; i++) MakeThread(1u << i, 18, CondWaiter, i);
    MakeThread(7, 18, CondSignaller);
    Run();
    CHECK_EQ(Word(0), kRounds);
    CHECK_EQ(Word(1), kRounds);
    for (uint32 i = 0; i < 3; i++) CHECK_EQ(Word(3 + i), 1u);
    End();

    Begin();
    OSInitEvent(s_ask = Make<OSEvent>(), OSEvent::EVENT_STATE::STATE_NOT_SIGNALED, OSEvent::EVENT_MODE::MODE_AUTO);
    OSInitSemaphore(s_semaphore = Make<OSSemaphore>(), 0);
    OSThread_t* sleeper = MakeThread(4, 16, LateSleeper, 0, false);
    MakeThread(1, 16, EarlyTeller, Address(sleeper));
    Run();
    CHECK_EQ(Word(10), 1u);
    End();
}

// ---- starvation: threads of the highest priority keep two cores busy without ever waiting, while one
// of the lowest works on the third (GitHub issue 46's shape: there, guest priorities had become host
// priorities, and on a busy PC the low one hardly ran). It has to need the same guest time as alone.
static constexpr uint32 kJob = 3000000;
GUEST(HighSpinner)
{
    while (!ld32n(base, kShared)) ESPRESSO_SPEND(3);
    st32n(base, kShared + 4 + 4 * ctx.r[3], 1);
}
GUEST(LowWorker)
{
    const uint64 before = cafe::Cycles();
    WORK(kJob);
    st32n(base, kShared + 16, (uint32)(cafe::Cycles() - before));
    st32n(base, kShared, 1);
}
// One that only waits, in a loop of its own, comes by with the same registers each time: it costs the PC much less than its guest
// time would. Those that work have to get theirs as ever: one that counts, and one that does the same again and again but asks
// something of the system each round.
static uint64 s_looks, s_rounds;
GUEST(OnlyWaits)
{
    const bool mutex = ctx.r[3] != 0;    // (looks under a mutex nobody else wants: that asks nothing of the system either)
    for (bool done = false; !done;)
    {
        if (mutex) OSLockMutex(s_mutexUsed);
        done = ld32n(base, kShared + 36) != 0;
        if (mutex) OSUnlockMutex(s_mutexUsed);
        s_looks++;
        ESPRESSO_SPEND(10);
    }
}
// One that sleeps for a moment and looks, again and again, only waits too: its sleeps get longer, up to 62500 cycles. One that works
// in between sleeps as long as it asked for.
GUEST(SleepsAndLooks)
{
    while (!ld32n(base, kShared + 36)) { s_looks++; OSSleepTicks(100); ESPRESSO_SPEND(10); }
}
GUEST(SleepsAndWorks)
{
    const uint64 before = cafe::Cycles();
    for (uint32 i = 0; i < 1000; i++) { WORK(8000); OSSleepTicks(100); }
    st32n(base, kShared + 40, (uint32)(cafe::Cycles() - before));
    st32n(base, kShared + 36, 1);
}
GUEST(SameAgain)
{
    const uint64 before = cafe::Cycles();
    for (s_rounds = 0; s_rounds < 2000; s_rounds++)
    {
        WORK(5000);
        if (ctx.r[3]) coreinit::OSAddAtomic((std::atomic<uint32be>*)(base + kShared + 44), 1);
        else OSSignalSemaphore(s_semaphore);
    }
    st32n(base, kShared + 40, (uint32)(cafe::Cycles() - before));
    st32n(base, kShared + 36, 1);
}
// Two of the same priority on one core: both get about half, and a lower one gets nothing till they end
GUEST(Sharer)
{
    const uint32 index = ctx.r[3];
    while (!ld32n(base, kShared + 32))
    {
        st32n(base, kShared + 20 + 4 * index, ld32n(base, kShared + 20 + 4 * index) + 1);
        ESPRESSO_SPEND(50);
        if (ld32n(base, kShared + 20) + ld32n(base, kShared + 24) >= 40000) st32n(base, kShared + 32, 1);
    }
}
GUEST(Below) { st32n(base, kShared + 28, ld32n(base, kShared + 20) + ld32n(base, kShared + 24)); }
// Mario Kart 8's loading screen on a slow PC: one thread (the keeper) holds a fast mutex whenever it waits, and takes it again right
// after giving it back; another of lower priority on the same core wants it too. It gets it, though not before it was passed over
// for long, and then more quickly the next times. Nobody else is held up by that: not when the one passed over is suspended, not
// for more than a few milliseconds when it can't run for another reason, and not where the keeper only tries.
static constexpr uint32 kMillisecond = 62156, kKeeperRounds = 1000;
static uint32 s_keeperRounds;
static OSThread_t* s_wanter;
static std::atomic<uint32> s_turns, s_wantersDone, s_keptFor, s_longestWait, s_inside;
static uint32 s_suspendAt;
static void Inside(uint32 cycles) { CHECK_EQ(s_inside++, 0u); if (cycles) OSSleepTicks(cycles); CHECK_EQ(--s_inside, 0u); }
GUEST(Keeper)       // argument: how many it waits for; more than 15: with TryLock
{
    (void)base;
    const uint32 wanters = ctx.r[3] & 15;
    const bool tries = ctx.r[3] > 15;
    uint32 round = 0;
    OSFastMutex_Lock(s_fastMutex);
    for (; round < kKeeperRounds && s_wantersDone < wanters; round++)
    {
        Inside(kMillisecond);
        const bool suspends = s_suspendAt && round == s_suspendAt;
        if (suspends) OSSuspendThread(s_wanter);
        OSFastMutex_Unlock(s_fastMutex);
        WORK(1000);
        const uint64 before = cafe::Cycles();
        if (tries) CHECK(OSFastMutex_TryLock(s_fastMutex));       // (nobody else had this core since)
        else OSFastMutex_Lock(s_fastMutex);
        const uint32 took = (uint32)(cafe::Cycles() - before);
        s_longestWait = std::max(s_longestWait.load(), took);
        if (suspends)
        {
            s_keptFor = took;
            Inside(20 * kMillisecond);
            OSResumeThread(s_wanter);
        }
    }
    OSFastMutex_Unlock(s_fastMutex);
    s_keeperRounds = round;
}
GUEST(Wanter)       // argument: how many times
{
    (void)base;
    OSSleepTicks(kMillisecond / 2);
    for (uint32 i = ctx.r[3]; i; i--)
    {
        OSFastMutex_Lock(s_fastMutex);
        OSFastMutex_Lock(s_fastMutex);                  // (it is really its own: it can be taken twice)
        OSFastMutex_Unlock(s_fastMutex);
        Inside(i % 4 ? 0 : kMillisecond / 8);
        s_turns++;
        OSFastMutex_Unlock(s_fastMutex);
        CHECK(s_fastMutex->owner != OSGetCurrentThread());
        WORK(500);
    }
    s_wantersDone++;
}
GUEST(Between)      // while the keeper has the mutex and the wanter waits for it: works for 100 ms, so that the wanter can't run
{
    (void)base;
    OSSleepTicks(60 * kMillisecond);
    while (s_fastMutex->owner.IsNull() || s_fastMutex->owner == s_wanter || s_wanter->state != OSThread_t::THREAD_STATE::STATE_WAITING || s_wanter->waitingForFastMutex != s_fastMutex)
        OSSleepTicks(kMillisecond / 3);
    WORK(100 * 1243125);
    s_wantersDone++;
}
static uint32 KeepAndWant(uint32 keeper, std::initializer_list<std::pair<int, uint32>> wanters)    // the keeper's rounds
{
    Begin();
    s_turns = s_wantersDone = s_keptFor = s_longestWait = s_inside = 0;
    OSFastMutex_Init(s_fastMutex = Make<OSFastMutex>(), nullptr);
    MakeThread(1, 16, Keeper, keeper + (uint32)wanters.size());
    for (const auto& [priority, turns] : wanters)
        if (turns) s_wanter = MakeThread(1, priority, Wanter, turns);
        else MakeThread(1, priority, Between);
    Run();
    CHECK(s_fastMutex->owner == nullptr && s_fastMutex->lockCount == 0 && s_fastMutex->threadQueueSmall.isEmpty());
    CHECK_EQ(s_wantersDone.load(), (uint32)wanters.size());
    End();
    return s_keeperRounds;
}
// Who goes first while a thread is noted as passed over. The hog holds the mutex by TryLock, which lets nobody go first, until one or two
// others are noted; then it asks with Lock, as the keeper does.
enum { kLimit, kAgain, kTwice, kLowCameFirst, kHighCameFirst, kSuspended, kMadeAnew };
static OSThread_t* s_high;
static OSThread_t* s_low;
static OSThread_t* s_busy;
static std::atomic<uint32> s_stage;
static std::string s_whoHadIt;                 // who had the mutex, from when the hog asks with Lock (written by its owner)
static void Hog(uint32 rounds)
{
    for (; rounds; rounds--) { OSSleepTicks(kMillisecond); OSFastMutex_Unlock(s_fastMutex); CHECK(OSFastMutex_TryLock(s_fastMutex)); }
}
GUEST(Hogger)       // argument: which case
{
    (void)base;
    const uint32 what = ctx.r[3];
    OSFastMutex_Lock(s_fastMutex);
    OSResumeThread(what == kHighCameFirst || what == kTwice ? s_high : s_low);
    Hog(70);                                // (noted after 50 ms and a little)
    if (what == kLimit || what == kAgain)
    {
        // gives it back, but its core has other work: the noted one can't run
        OSFastMutex_Unlock(s_fastMutex);
        s_stage = 1;
        const uint64 from = cafe::Cycles();
        while (s_stage == 1 && cafe::Cycles() - from < (what == kLimit ? 50 : 100) * 1243125) WORK(5000);
        s_stage = 2;
        return;
    }
    if (what == kTwice)
    {
        // both times its core is busy for 4 ms: together more than one note allows, but the second time it is noted anew
        s_whoHadIt.clear();
        for (OSThread_t* busy : { s_busy, s_low })
        {
            Hog(3);
            OSSleepTicks(kMillisecond / 2);
            OSResumeThread(busy);
            OSSleepTicks(kMillisecond / 2);
            OSFastMutex_Unlock(s_fastMutex);
            OSFastMutex_Lock(s_fastMutex);
            s_whoHadIt += '.';
        }
        OSFastMutex_Unlock(s_fastMutex);
        return;
    }
    if (what == kMadeAnew)
    {
        // the game makes the noted one anew while it waits, and that fails (there is no priority 40): it is gone, and nobody lets it go first
        constexpr uint32 kStack = 0x4000;
        CHECK(!OSCreateThread(s_low, cafe::MakeCallable(Wanter), 1, nullptr, Make<uint8>(kStack) + kStack, kStack, 40, 1));
        OSFastMutex_Unlock(s_fastMutex);
        const uint64 before = cafe::Cycles();
        OSFastMutex_Lock(s_fastMutex);
        s_longestWait = (uint32)(cafe::Cycles() - before);
        OSFastMutex_Unlock(s_fastMutex);
        return;
    }
    if (what == kSuspended) OSSuspendThread(s_low);
    else
    {
        // the other one comes; if it is the lower one, the higher one can't run from now on, or it would always be woken before it
        if (what == kHighCameFirst) OSResumeThread(s_busy);
        OSSleepTicks(kMillisecond);
        OSResumeThread(what == kHighCameFirst ? s_low : s_high);
        Hog(70);
        if (what == kLowCameFirst)
        {
            OSSleepTicks(kMillisecond / 2);     // (until it waits again)
            OSResumeThread(s_busy);
        }
        OSSleepTicks(kMillisecond);
    }
    s_whoHadIt.clear();
    for (uint32 i = 0; i < 70 && s_whoHadIt.find(what == kSuspended ? 'l' : 'h') == s_whoHadIt.npos; i++)
    {
        OSFastMutex_Unlock(s_fastMutex);
        OSFastMutex_Lock(s_fastMutex);
        s_whoHadIt += '.';
        if (what == kSuspended && !i) OSResumeThread(s_low);
        OSSleepTicks(kMillisecond);
    }
    OSFastMutex_Unlock(s_fastMutex);
}
GUEST(Wants)        // argument: its letter; plus 256: twice
{
    (void)base;
    for (uint32 times = 1 + (ctx.r[3] >> 8); times; times--)
    {
        OSFastMutex_Lock(s_fastMutex);
        s_whoHadIt += (char)ctx.r[3];
        s_stage = 3;
        OSSleepTicks(kMillisecond);
        OSFastMutex_Unlock(s_fastMutex);
        OSSleepTicks(kMillisecond / 2);         // (the hog's turn)
    }
}
GUEST(Occupies)     // the higher one's core: for 4 ms, or (argument) until the lower one has the mutex
{
    (void)base;
    const uint64 from = cafe::Cycles();
    while (ctx.r[3] ? s_stage != 3 : cafe::Cycles() - from < 4 * 1243125) WORK(5000);
}
GUEST(Tries)        // on another core: has the mutex for a moment (argument: cycles) again and again
{
    (void)base;
    while (!s_stage) OSSleepTicks(kMillisecond / 4);
    while (s_stage == 1)
    {
        if (OSFastMutex_TryLock(s_fastMutex)) { WORK(ctx.r[3]); OSFastMutex_Unlock(s_fastMutex); }
        WORK(200000);
    }
}
GUEST(Asks)         // argument: again and again; what it waited, all together
{
    (void)base;
    while (!s_stage) OSSleepTicks(kMillisecond / 4);
    do
    {
        const uint64 before = cafe::Cycles();
        OSFastMutex_Lock(s_fastMutex);
        s_longestWait += (uint32)(cafe::Cycles() - before);
        if (!ctx.r[3]) s_stage = 2;
        WORK(1000);
        OSFastMutex_Unlock(s_fastMutex);
        WORK(100000);
    } while (s_stage == 1);
}
static void WhoGoesFirst(uint32 what)
{
    Begin();
    s_stage = s_longestWait = 0;
    s_whoHadIt.clear();
    OSFastMutex_Init(s_fastMutex = Make<OSFastMutex>(), nullptr);
    const bool two = what == kLowCameFirst || what == kHighCameFirst;
    s_high = two || what == kTwice ? MakeThread(4, 18, Wants, what == kTwice ? 256 + 'h' : 'h', false) : nullptr;
    s_busy = two || what == kTwice ? MakeThread(4, 17, Occupies, what == kHighCameFirst, false) : nullptr;
    s_low = what == kTwice ? MakeThread(4, 17, Occupies, 0, false) : MakeThread(two ? 2 : 1, 19, Wants, 'l', false);
    if (what == kLimit || what == kAgain) { MakeThread(2, 16, Tries, what == kLimit ? 100 : 20000); MakeThread(4, 16, Asks, what == kAgain); }
    MakeThread(1, 16, Hogger, what);
    Run();
    CHECK(s_fastMutex->owner == nullptr && s_fastMutex->lockCount == 0 && s_fastMutex->threadQueueSmall.isEmpty());
    End();
}
static void PassedOver()
{
    s_suspendAt = 0;
    uint32 rounds = KeepAndWant(0, { { 17, 1 } });
    CHECK(rounds >= 40 && rounds < 70);                                  // (a round is about a millisecond)
    rounds = KeepAndWant(0, { { 17, 100 } });
    CHECK_EQ(s_turns.load(), 100u);
    CHECK(rounds >= 40 && rounds < 400);
    // three of them, one with a higher priority than the others: all get their turns
    rounds = KeepAndWant(0, { { 18, 20 }, { 17, 20 }, { 18, 20 } });
    CHECK_EQ(s_turns.load(), 60u);
    CHECK(rounds < 600);
    // suspended by the keeper, at any moment: the mutex is free then, and the keeper gets it at once
    for (s_suspendAt = 45; s_suspendAt < 65; s_suspendAt++)
    {
        rounds = KeepAndWant(0, { { 17, 5 } });
        CHECK(rounds < 200);
        CHECK(s_keptFor < 1243125 / 2);
    }
    s_suspendAt = 0;
    // ready to run, but there is always something more important to do: the keeper waits for it a little, once
    rounds = KeepAndWant(0, { { 17, 0 }, { 18, 5000 } });
    CHECK(s_longestWait > 1243125 && s_longestWait < 8 * 1243125);
    // the keeper only tries: it gets it each time, as ever
    rounds = KeepAndWant(16, { { 17, 1 } });
    CHECK_EQ(rounds, kKeeperRounds);
    // the noted one can't run, while a third thread has the mutex for a moment again and again: one that asks waits its few milliseconds, no more
    // (side by side it may be less: when it comes just while the third has it, it gets it after that one)
    WhoGoesFirst(kLimit);
    CHECK(s_longestWait < 8 * 1243125);
    CHECK(s_settings.sideBySide || s_longestWait > 1243125);
    // the same, but it asks again and again for 100 ms: the few milliseconds are for all of that together. (The rest is what the third one takes.)
    WhoGoesFirst(kAgain);
    CHECK(s_longestWait < 25 * 1243125);
    // noted, suspended while the hog asks once, and awake again: it is still noted, and doesn't have to be passed over for long once more
    WhoGoesFirst(kSuspended);
    CHECK(s_whoHadIt.starts_with(".l") || s_whoHadIt.starts_with("..l"));
    WhoGoesFirst(kMadeAnew);
    CHECK(s_longestWait < 1243125 / 2 && s_whoHadIt.empty());
    // two on other cores are passed over: the one with the higher priority is noted, whichever came first. (Only taking turns: side by
    // side they may take the mutex between the hog's giving it back and its trying.)
    if (s_settings.sideBySide) return;
    WhoGoesFirst(kLowCameFirst);
    CHECK_EQ(s_whoHadIt.substr(0, 1), "h");
    WhoGoesFirst(kTwice);
    CHECK_EQ(s_whoHadIt, std::string("h.h."));
    WhoGoesFirst(kHighCameFirst);                                        // (it can't run until the lower one had it, but then it is next)
    CHECK(s_whoHadIt.starts_with("lh") || s_whoHadIt.starts_with("l.h"));
}
static void Starvation()
{
    // the setting: only "auto" looks at the PC
    CHECK(cafe::CoresAtTheSameTime("auto", 8) && cafe::CoresAtTheSameTime("auto", 28) && !cafe::CoresAtTheSameTime("auto", 6));
    CHECK(cafe::CoresAtTheSameTime("side", 1) && !cafe::CoresAtTheSameTime("turns", 28) && !cafe::CoresAtTheSameTime("", 28));

    Begin();
    MakeThread(1, 0, HighSpinner, 0);
    MakeThread(4, 0, HighSpinner, 1);
    MakeThread(2, 31, LowWorker);
    Run();
    CHECK_EQ(Word(1) + Word(2), 2u);
    CHECK(Word(4) >= kJob && Word(4) < kJob + kJob / 100);
    End();

    for (const uint32 kind : { 0u, 1u, 2u, 3u })
    {
        const uint32 atomic = kind & 1;
        Begin();
        s_looks = 0;
        OSInitSemaphore(s_semaphore = Make<OSSemaphore>(), 0);
        OSInitMutex(s_mutexUsed = Make<OSMutex>());
        MakeThread(1, 16, OnlyWaits, kind >> 1);
        MakeThread(2, 16, SameAgain, atomic);
        Run();
        CHECK_EQ(s_rounds, (uint64)2000);
        CHECK(Word(10) >= 2000 * 5000 && Word(10) < 2000 * 5000 / 100 * 103);
        CHECK(s_looks < Word(10) / 10 * 7 / 10);
        CHECK_EQ(Word(11), atomic * 2000);
        End();
    }

    Begin();
    s_looks = 0;
    MakeThread(1, 16, SleepsAndLooks);
    MakeThread(2, 16, SleepsAndWorks);
    Run();
    constexpr uint32 kAsked = 1000 * (8000 + 100 * 20);
    CHECK(Word(10) >= kAsked && Word(10) < kAsked + kAsked / 5);     // (side by side it starts again a little later each time)
    CHECK(s_looks > 50 && s_looks < Word(10) / 62500 + 20);
    End();

    Begin();
    MakeThread(2, 20, Below);
    MakeThread(2, 16, Sharer, 0);
    MakeThread(2, 16, Sharer, 1);
    Run();
    CHECK(Word(5) > 16000 && Word(6) > 16000);
    CHECK(Word(7) >= 40000);
    End();
}

// ---- the cores stay close together: no core ever sees another one's clock further ahead of its own than
// the window and the last step allow, and OSGetTime never goes back from one core to the next
static std::atomic<uint64> s_clockOf[3], s_latest;
static std::atomic<uint32> s_tooFar, s_backwards;
GUEST(Watch)
{
    (void)base;
    constexpr uint64 kFurthest = 25000 + 2 * 10000;
    for (uint32 i = 0; i < 20000; i++)
    {
        for (int other = 0; other < 3; other++)
            if (s_clockOf[other].load() > cafe::Cycles() + kFurthest) s_tooFar++;
        s_clockOf[ctx.r[3]] = cafe::Cycles();
        const uint64 before = s_latest;
        const uint64 now = OSGetTime();
        if (now < before) s_backwards++;
        s_latest = now;
        ESPRESSO_SPEND(100);
    }
    s_clockOf[ctx.r[3]] = 0;
}
static void CloseTogether()
{
    Begin();
    for (auto& clock : s_clockOf) clock = 0;
    s_latest = 0;
    s_tooFar = s_backwards = 0;
    for (uint32 i = 0; i < 3; i++) MakeThread(1u << i, 16, Watch, i);
    Run();
    CHECK_EQ(s_tooFar.load(), 0u);
    CHECK_EQ(s_backwards.load(), 0u);
    End();
}

// ---- the starter's race: a thread starts a helper on another core and only then, a few hundred
// instructions on, writes what the helper needs. On the console the helper always comes too late to
// see it missing (GitHub issue 41's shape). The helper has to be asleep for that: one that is awake and finds
// the semaphore signalled goes on at once, on the console too. So it starts the starter itself: that begins
// a wakeDelay later at the earliest, when the helper waits.
static OSThread_t* s_helper;
static OSThread_t* s_starter;
static uint32 s_tooEarly;
static uint64 s_starts;
GUEST(Helper)
{
    OSResumeThread(s_starter);
    for (;;)
    {
        OSWaitSemaphore(s_semaphore);
        if (ld32n(base, kShared) != ld32n(base, kShared + 4)) s_tooEarly++;
        s_starts++;
        OSSignalEvent(s_answer);
    }
}
GUEST(Starter)
{
    for (uint32 round = 1; round <= 3000; round++)
    {
        st32n(base, kShared, round);
        OSSignalSemaphore(s_semaphore);
        WORK(500);
        st32n(base, kShared + 4, round);
        OSWaitEvent(s_answer);
        WORK(round % 17 * 100);
    }
}
GUEST(Heater) { WORK(20000000); }
static void StartersRace()
{
    Begin();
    s_tooEarly = 0;
    s_starts = 0;
    OSInitSemaphore(s_semaphore = Make<OSSemaphore>(), 0);
    OSInitEvent(s_answer = Make<OSEvent>(), OSEvent::EVENT_STATE::STATE_NOT_SIGNALED, OSEvent::EVENT_MODE::MODE_AUTO);
    s_starter = MakeThread(2, 16, Starter, 0, false);
    s_helper = MakeThread(4, 10, Helper);
    MakeThread(1, 16, Heater);          // (the third core is busy too: it must not matter)
    Run();
    CHECK_EQ(s_starts, (uint64)3000);
    CHECK_EQ(s_tooEarly, 0u);
    End();
}

// ---- no overtaking: a boss wakes a first helper, does something else, and wakes a second one on another
// core, which uses what the first one writes at its very beginning. 5000 cycles lie between them; a PC that
// wakes the second one's host thread sooner must not turn them round.
static OSSemaphore* s_two[2];
static OSThread_t* s_after[2];          // whom each of the two starts, when it is about to wait itself
static uint32 s_overtaken;
GUEST(FirstHelper)
{
    OSResumeThread(s_after[0]);
    for (;;)
    {
        OSWaitSemaphore(s_two[0]);
        st32n(base, kShared + 4, ld32n(base, kShared));
        OSSignalEvent(s_ask);
    }
}
GUEST(SecondHelper)
{
    OSResumeThread(s_after[1]);
    for (;;)
    {
        OSWaitSemaphore(s_two[1]);
        if (ld32n(base, kShared + 4) != ld32n(base, kShared)) s_overtaken++;
        s_starts++;
        OSSignalEvent(s_answer);
    }
}
GUEST(HelpersBoss)
{
    for (uint32 round = 1; round <= 1000; round++)
    {
        st32n(base, kShared, round);
        OSSignalSemaphore(s_two[0]);
        WORK(5000);
        OSSignalSemaphore(s_two[1]);
        OSWaitEvent(s_ask);
        OSWaitEvent(s_answer);
    }
}
static void NoOvertaking()
{
    Begin();
    s_overtaken = 0;
    s_starts = 0;
    for (OSSemaphore*& semaphore : s_two) OSInitSemaphore(semaphore = Make<OSSemaphore>(), 0);
    for (OSEvent** event : { &s_ask, &s_answer }) OSInitEvent(*event = Make<OSEvent>(), OSEvent::EVENT_STATE::STATE_NOT_SIGNALED, OSEvent::EVENT_MODE::MODE_AUTO);
    s_after[1] = MakeThread(1, 16, HelpersBoss, 0, false);
    s_after[0] = MakeThread(4, 16, SecondHelper, 0, false);
    MakeThread(2, 16, FirstHelper);
    Run();
    CHECK_EQ(s_starts, (uint64)1000);
    CHECK_EQ(s_overtaken, 0u);
    End();
}

// ---- who runs: priorities, order of arrival, a better thread takes over, no thread gets in while
// interrupts are off, suspending and moving a thread that runs on another core
static std::string s_order;
GUEST(Letter) { s_order += (char)ctx.r[3]; }
GUEST(WakesThere) { MakeThread(2, 5, Letter, 'Y'); }
GUEST(Boss)
{
    MakeThread(2, 20, Letter, 'c');
    MakeThread(2, 18, Letter, 'a');
    MakeThread(2, 20, Letter, 'd');
    MakeThread(2, 18, Letter, 'b');
    s_order += '1';
    MakeThread(2, 5, Letter, 'X');      // better than this thread: at once
    s_order += '2';
    const uint32 before = OSDisableInterrupts();
    MakeThread(1, 5, WakesThere);       // on another core, and that one wakes a better thread for this core
    WORK(200000);
    s_order += '3';
    OSRestoreInterrupts(before);
    WORK(100);
}
// lwarx's hold on a word ends when another thread gets the core, even if the word is the same again
GUEST(Holder)
{
    espresso_lwarx(ctx, base, kShared);
    espresso_stwcx(ctx, base, kShared, 1);
    const uint32 kept = ctx.cr[2];
    espresso_lwarx(ctx, base, kShared);
    OSYieldThread();
    espresso_stwcx(ctx, base, kShared, 5);
    st32n(base, kShared + 4, kept * 2 + ctx.cr[2]);
}
// (it counts in a register, as recompiled loops do: else it looks like one that only waits)
GUEST(Endless) { for (;;) { ctx.r[5] = ld32n(base, kShared + 4 * ctx.r[3]) + 1; st32n(base, kShared + 4 * ctx.r[3], ctx.r[5]); ESPRESSO_SPEND(10); } }
GUEST(NoteCore)
{
    const uint32 slot = ctx.r[3];
    while (!ld32n(base, kShared + 60)) { st32n(base, kShared + 4 * slot, 1u << OSGetCoreId()); ESPRESSO_SPEND(10); }
}
static OSThread_t* s_other;
GUEST(Manager)
{
    WORK(100000);
    OSSuspendThread(s_other);
    WORK(100000);
    st32n(base, kShared + 4, ld32n(base, kShared));
    WORK(100000);
    st32n(base, kShared + 8, ld32n(base, kShared));      // the same: it stands still
    OSThread_t* mover = MakeThread(1, 16, NoteCore, 5);
    WORK(50000);
    st32n(base, kShared + 12, ld32n(base, kShared + 20));
    OSSetThreadAffinity(mover, 4);
    WORK(100000);
    st32n(base, kShared + 16, ld32n(base, kShared + 20));
    st32n(base, kShared + 60, 1);
}
GUEST(Sleepy)      // sleeps, and has the core at once when its time comes
{
    const uint64 before = OSGetTime();
    OSSleepTicks(1000);
    st32n(base, kShared + 80, (uint32)(OSGetTime() - before));
}
static void WhoRuns()
{
    Begin();
    s_order.clear();
    MakeThread(2, 16, Boss);
    Run();
    CHECK_EQ(s_order, std::string("1X23Yabcd"));
    End();

    Begin();
    MakeThread(2, 16, Holder);
    Run();
    CHECK_EQ(Word(0), 1u);
    CHECK_EQ(Word(1), 2u);
    End();

    Begin();
    s_other = MakeThread(1, 16, Endless, 0);
    MakeThread(2, 16, Manager);
    Run();
    CHECK(Word(1) > 1000);
    CHECK_EQ(Word(1), Word(2));
    CHECK_EQ(Word(3), 1u);
    CHECK_EQ(Word(4), 4u);
    End();

    Begin();
    MakeThread(2, 16, Heater);
    MakeThread(2, 10, Sleepy);
    Run();
    CHECK(Word(20) >= 1000 && Word(20) < 1000u + (s_settings.sideBySide ? 1500 : 100));   // (up to a window and a step later, or just a step)
    End();
}

// ---- time: sleeping, alarms, waits that give up, joining, ending, a thread's memory used again
static uint32 s_alarms;
static uint64 s_alarmFirst, s_alarmLast;
GUEST(OnAlarm)
{
    (void)base;
    if (!s_alarms++) s_alarmFirst = OSGetTime();
    s_alarmLast = OSGetTime();
    ctx.r[3] = 0;
}
GUEST(ReturnsSeven) { ctx.r[3] = ctx.r[3] + 7; }
static uint32 s_freed;
GUEST(Deallocator) { (void)base; s_freed += ctx.r[3] != 0; }
GUEST(TimeKeeper)
{
    StackAllocator<OSEvent> never;
    OSInitEvent(never.GetPointer(), OSEvent::EVENT_STATE::STATE_NOT_SIGNALED, OSEvent::EVENT_MODE::MODE_AUTO);
    uint64 before = OSGetTime();
    st32n(base, kShared, OSWaitEventWithTimeout(never.GetPointer(), 2000000));   // 2 ms
    st32n(base, kShared + 4, (uint32)(OSGetTime() - before));
    StackAllocator<OSAlarm_t> alarm;
    OSCreateAlarm(alarm.GetPointer());
    before = OSGetTime();
    OSSetPeriodicAlarm(alarm.GetPointer(), before + 1000, 1000, cafe::MakeCallable(OnAlarm));
    OSSleepTicks(100500);
    OSCancelAlarm(alarm.GetPointer());
    st32n(base, kShared + 8, (uint32)(OSGetTime() - before));
    OSSleepTicks(5000);
    uint32 total = 0;
    OSThread_t* again = Make<OSThread_t>();
    uint8* stack = Make<uint8>(0x2000);
    StackAllocator<uint32be> result;
    for (uint32 i = 0; i < 50; i++)      // the same OSThread_t, over and over
    {
        OSCreateThread(again, cafe::MakeCallable(ReturnsSeven), (sint32)i, nullptr, stack + 0x2000, 0x2000, 10 + (int)(i % 12), 1u << i % 3);
        OSSetThreadDeallocator(again, base + cafe::MakeCallable(Deallocator));
        OSResumeThread(again);
        OSJoinThread(again, result.GetPointer());
        total += *result.GetPointer();
    }
    st32n(base, kShared + 12, total);
    // made, never started, made again; and ended while detached
    OSCreateThread(again, cafe::MakeCallable(ReturnsSeven), 0, nullptr, stack + 0x2000, 0x2000, 10, 1);
    OSCreateThread(again, cafe::MakeCallable(Letter), 'z', nullptr, stack + 0x2000, 0x2000, 10, 1 | OSThread_t::ATTR_DETACHED);
    OSResumeThread(again);
    OSSleepTicks(5000);
    st32n(base, kShared + 16, OSIsThreadTerminated(again));
}
static void Time()
{
    Begin();
    s_alarms = s_freed = 0;
    s_order.clear();
    MakeThread(2, 16, TimeKeeper);
    Run();
    const uint32 twoMs = (uint32)(Espresso::TIMER_CLOCK / 500);
    CHECK_EQ(Word(0), 0u);
    CHECK(Word(1) >= twoMs * 97 / 100 && Word(1) <= twoMs);       // (Cemu's 98%)
    CHECK_EQ(s_alarms, 100u);
    CHECK(s_alarmLast - s_alarmFirst > 98000 && s_alarmLast - s_alarmFirst < 100500);
    CHECK(Word(2) >= 100500 && Word(2) < 103000);
    CHECK_EQ(Word(3), 49u * 50 / 2 + 350);
    CHECK_EQ(s_freed, 50u);
    CHECK_EQ(s_order, std::string("z"));
    CHECK_EQ(Word(4), 1u);
    End();
}

// ---- a screen shows sixty pictures a second, however often a program flips, and always the last one
static constexpr uint32 kFlips = 500, kLastColour = 0x12345600;
GUEST(Hurried)
{
    (void)ctx;
    uint8* buffers = Make<uint8>(OSScreenGetBufferSizeEx(OSSCREEN_TV));
    OSScreenSetBufferEx(OSSCREEN_TV, Address(buffers));
    OSScreenEnableEx(OSSCREEN_TV, 1);
    const uint64 before = OSGetTime();
    for (uint32 i = 0; i < kFlips; i++)
    {
        OSScreenFlipBuffersEx(OSSCREEN_TV);
        OSSleepTicks(Espresso::TIMER_CLOCK / 1000);
    }
    st32n(base, kShared, (uint32)((OSGetTime() - before) * 1000 / Espresso::TIMER_CLOCK));
    OSScreenClearBufferEx(OSSCREEN_TV, kLastColour);
    OSScreenFlipBuffersEx(OSSCREEN_TV);
    OSSleepTicks(Espresso::TIMER_CLOCK / 50);
}
static void ScreenPace()
{
    Begin();
    cafe::ForgetPictures();
    InitializeOSScreen();
    MakeThread(2, 16, Hurried);
    Run();
    const uint32 most = Word(0) * 60 / 1000 + 3;                  // (Word(0): milliseconds; the first, the last, and one begun)
    cafe::Picture picture;
    CHECK(cafe::TakePicture(cafe::Screen::Television, picture));
    CHECK(Word(0) >= kFlips * 97 / 100);
    CHECK(picture.number <= most && picture.number + 6 >= most);
    CHECK(picture.pixels[0] == 0x12 && picture.pixels[1] == 0x34 && picture.pixels[2] == 0x56);
    End();
}

// ---- many threads that wander over all cores, all the time (a fiber goes on on other host threads)
GUEST(Wanderer)
{
    uint32 number = ctx.r[3] + 1, sum = 0;
    for (uint32 i = 0; i < 300; i++)
    {
        number = number * 1103515245u + 12345u;
        const uint32 before = number;
        switch (number >> 16 & 3)
        {
        case 0: OSYieldThread(); break;
        case 1: OSSleepTicks(number >> 20 & 255); break;
        case 2: OSLockMutex(s_mutexUsed); WORK(number >> 20 & 1023); OSUnlockMutex(s_mutexUsed); break;
        default: WORK(number >> 18 & 4095);
        }
        sum += before == number && OSGetCurrentThread() && cafe::CurrentCpu() == &ctx;
    }
    OSLockMutex(s_mutexUsed);
    st32n(base, kShared, ld32n(base, kShared) + sum);
    OSUnlockMutex(s_mutexUsed);
}
static void Wander()
{
    Begin();
    OSInitMutex(s_mutexUsed = Make<OSMutex>());
    for (uint32 i = 0; i < 24; i++) MakeThread(7, 14 + (int)(i % 4), Wanderer, i);
    Run();
    CHECK_EQ(Word(0), 24u * 300);
    End();
}

// ---- the same program goes exactly the same way every time when the cores take turns, whatever the PC
// does; work on a host thread that takes now long, now short, changes nothing either
static int s_hostDelay;
GUEST(FileReader)
{
    for (uint32 i = 0; i < 20; i++)
    {
        const uint64 before = cafe::Cycles();
        cafe::HostWork(400000 + i * 1000, [&] {
            if (s_hostDelay) std::this_thread::sleep_for(std::chrono::microseconds(i * 7919 % s_hostDelay));
            st32n(base, kShared + 4, ld32n(base, kShared + 4) + i);
        });
        if (cafe::Cycles() - before >= 400000 + i * 1000) st32n(base, kShared + 8, ld32n(base, kShared + 8) + 1);
        WORK(3000);
    }
}
static uint64 HashOfARun(int hostDelay)
{
    Begin();
    s_hostDelay = hostDelay;
    OSInitMutex(s_mutexUsed = Make<OSMutex>());
    OSInitEvent(s_ask = Make<OSEvent>(), OSEvent::EVENT_STATE::STATE_NOT_SIGNALED, OSEvent::EVENT_MODE::MODE_AUTO);
    OSInitEvent(s_answer = Make<OSEvent>(), OSEvent::EVENT_STATE::STATE_NOT_SIGNALED, OSEvent::EVENT_MODE::MODE_AUTO);
    MakeThread(1, 16, Asker);
    MakeThread(4, 16, Answerer);
    for (uint32 i = 0; i < 8; i++) MakeThread(7, 14 + (int)(i % 4), Wanderer, i);
    MakeThread(2, 12, FileReader);
    Run();
    CHECK_EQ(Word(1), 190u);
    CHECK_EQ(Word(2), 20u);
    CHECK(s_settings.sideBySide || cafe::DecisionCount() > 5000);
    const uint64 hash = cafe::DecisionHash();
    End();
    return hash;
}
static void SameEveryTime()
{
    const uint64 first = HashOfARun(0);
    if (s_settings.sideBySide)
    {
        HashOfARun(3000);     // (side by side promises nothing about the order, only the results)
        return;
    }
    CHECK_EQ(HashOfARun(0), first);
    CHECK_EQ(HashOfARun(3000), first);
    const cafe::SchedulerSettings before = s_settings;
    s_settings.seed += 1000003;
    CHECK(HashOfARun(0) != first);
    s_settings = before;
}

// ---- with the PC's clock: guest time never runs ahead of it, and stopping from outside works
GUEST(LongSleeper)
{
    for (uint32 i = 0; i < 10; i++) { OSSleepTicks(Espresso::TIMER_CLOCK / 100); st32n(base, kShared, i + 1); }
}
static void RealTime()
{
    Begin(true);
    MakeThread(2, 16, LongSleeper);
    const auto before = std::chrono::steady_clock::now();
    Run();
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - before).count();
    CHECK_EQ(Word(0), 10u);
    CHECK(took >= 0.099);
    std::printf("    100 ms of guest time took %.1f ms\n", took * 1000);
    End();

    Begin(true);
    for (uint32 i = 0; i < 3; i++) MakeThread(1u << i, 16, Endless, i);
    std::thread stopper([] { std::this_thread::sleep_for(std::chrono::milliseconds(50)); cafe::StopThreads(); });
    CHECK_EQ(cafe::RunThreads(), false);
    stopper.join();
    End();
}

// ---- calls as recompiled code makes them: through the registers
static void Exports()
{
    Begin();
    const PPCFunc get = cafe::FindExport("coreinit", "OSGetCoreId"), affinity = cafe::FindExport("coreinit", "OSGetThreadAffinity");
    CHECK(get && affinity && !cafe::FindExport("coreinit", "OSNoSuchThing"));
    OSThread_t* thread = MakeThread(5, 16, Letter, 'e', false);
    EspressoContext cpu{};
    cpu.ppc.r[3] = Address(thread);
    affinity(cpu.ppc, s_memory);
    CHECK_EQ(cpu.ppc.r[3], 5u);
    CHECK(cpu.cycles_left < 0);          // (a call takes guest time)
    CHECK_EQ((uint32)ld32n(s_memory, Address(thread) + 0x320), 0x74487244u);   // "tHrD", big-endian
    End();
}

// ---- core_pace.h by itself
static void Pace()
{
    CorePace pace;
    pace.Reset({ .cores = 3, .window = 100, .slice = 50, .wakeDelay = 10 });
    CHECK(pace.Next().what == CorePace::What::Nothing);
    pace.StartAt(1, 40);
    pace.StartAt(2, 40);
    CHECK_EQ(pace.Next().core, 1);       // of two at the same time, the first
    CHECK(pace.MayStart(1));             // nobody is busy: no need to wait for anyone
    pace.Begin(0, 5);
    CHECK_EQ(pace.Next().core, 0);
    CHECK(!pace.MayStart(1));            // core 0 has not got that far
    CHECK_EQ(pace.Behind(), (uint64)5);
    pace.Spend(0, 135);
    CHECK(pace.MayGoOn(0));              // to 100 after core 1's start, which has not happened yet
    pace.Spend(0, 1);
    CHECK(!pace.MayGoOn(0) && pace.MayStart(1));
    pace.StartAt(2, 39);
    CHECK(!pace.MayStart(1) && pace.MayStart(2));        // core 2, idle as well, comes first
    pace.Begin(2, 39);
    CHECK(!pace.MayStart(1));
    pace.Spend(2, 1);
    CHECK(pace.MayStart(1));
    pace.Reset(pace.Get());
    pace.StartAt(1, 40);
    pace.StartAt(2, 40);
    pace.Begin(0, 5);
    pace.Spend(0, 35);
    CHECK(pace.MayStart(1));
    pace.EventAt(40);
    CHECK(pace.Next().what == CorePace::What::Event && pace.EventDue() && !pace.MayStart(1));
    pace.StartAt(2, 39);
    CHECK(!pace.EventDue());             // (core 2 comes first)
    pace.StartAt(2, 40);
    CHECK(pace.EventDue());
    pace.EventAt(60);
    CHECK_EQ(pace.Length(0), (uint64)20);         // up to the event, not over it
    pace.EventAt(CorePace::Never);
    pace.StartAt(2, CorePace::Never);
    pace.Begin(1, 40);
    pace.Spend(0, 100);
    CHECK(pace.MayGoOn(0) && pace.MayGoOn(1));
    pace.Spend(0, 1);
    CHECK(!pace.MayGoOn(0));
    CHECK_EQ(pace.NeededToGoOn(0), (uint64)41);
    pace.Spend(1, 1);
    CHECK(pace.MayGoOn(0));
    pace.Idle(1);
    CHECK_EQ(pace.Slowest(), pace.Clock(0));
    pace.Begin(1, 3);
    CHECK_EQ(pace.Clock(1), (uint64)41);          // a clock never goes back
}

// Side by side the dangerous moments are a few instructions long and seldom hit; this makes them longer.
// A press that is over before the game looks is still told, once; one that is held stays
static void ShortPresses()
{
    cafe::ForgetPad();
    cafe::PadState pressed, touched;
    pressed.buttons = cafe::kPadMinus;
    pressed.leftX = 0.5f;
    touched.buttons = cafe::kPadA;
    touched.touched = true;
    touched.touchX = 0.25f;
    touched.touchY = 0.75f;
    cafe::SetPad(pressed);
    cafe::SetPad({});
    cafe::PadState seen = cafe::TakePad();
    CHECK(seen.buttons == cafe::kPadMinus && !seen.touched && seen.leftX == 0);      // (a stick is where it is now)
    CHECK(cafe::TakePad().buttons == 0);
    cafe::SetPad(touched);
    cafe::SetPad({});
    seen = cafe::TakePad();
    CHECK(seen.buttons == cafe::kPadA && seen.touched && seen.touchX == 0.25f && seen.touchY == 0.75f);
    seen = cafe::TakePad();
    CHECK(seen.buttons == 0 && !seen.touched);
    cafe::SetPad(pressed);
    CHECK(cafe::TakePad().buttons == cafe::kPadMinus && cafe::TakePad().buttons == cafe::kPadMinus);
    cafe::SetPad({});
    CHECK(cafe::TakePad().buttons == 0);
    // (held over several of the PC's looks, one of them after the game's: once let go, it is not told again)
    for (const cafe::PadState& held : { pressed, touched })
    {
        cafe::SetPad(held);
        CHECK(cafe::TakePad().buttons == held.buttons);
        cafe::SetPad(held);
        cafe::SetPad({});
        seen = cafe::TakePad();
        CHECK(seen.buttons == 0 && !seen.touched);
    }
    cafe::SetPad(pressed);
    cafe::ForgetPad();
    cafe::SetPad({});
    CHECK(cafe::TakePad().buttons == 0);
}

// The GamePad's sound beside the television's (cafe_sound.h), with tones of our own: a copy is left out, a sound of its own is
// mixed in, whatever the channels, and never a jump, a lost block or one more
namespace
{
struct Tones
{
    cafe::SoundMixer mixer;
    std::vector<std::vector<int16_t>> blocks;      // what went on to the host
    uint32_t channels = 0;
    int time = 0;
    static double Tone(int at, double hertz) { return std::sin(at * hertz * 2 * 3.14159265358979 / 48000); }
    // plays 3 ms blocks for so many milliseconds; both give left and right of one moment, at full scale 1
    template <class T, class P> void Play(int ms, T&& television, P&& pad, uint32_t tvChannels = 2, uint32_t padChannels = 2)
    {
        const auto block = [&](auto&& sound, uint32_t count) {
            std::vector<int16_t> b(144 * count);
            for (int i = 0; i < 144; i++)
            {
                const auto [left, right] = sound(time + i);
                b[i * count] = (int16_t)(left * 32767);
                if (count > 1) b[i * count + 1] = (int16_t)(right * 32767);
            }
            return b;
        };
        const auto out = [&](int device, const int16_t* s, uint32_t frames, uint32_t c) {
            CHECK(device == cafe::kTelevision && frames == 144);
            blocks.emplace_back(s, s + frames * c);
            channels = c;
        };
        for (int block3 = 0; block3 < ms / 3; block3++, time += 144)
        {
            const std::vector<int16_t> t = block(television, tvChannels), p = block(pad, padChannels);
            mixer.Take(cafe::kTelevision, t.data(), 144, tvChannels, out);
            mixer.Take(cafe::kGamePad, p.data(), 144, padChannels, out);
        }
    }
    // the loudest difference between what went on in the last ms and this sound
    template <class S> double Off(int ms, S&& sound) const
    {
        double most = 0;
        const int count = ms / 3;
        for (int b = 0; b < count; b++)
            for (int i = 0; i < 144; i++)
            {
                const auto [left, right] = sound(time - (count - b) * 144 + i);
                const std::vector<int16_t>& got = blocks[blocks.size() - count + b];
                most = std::max(most, std::abs(got[i * channels] / 32767.0 - left));
                if (channels > 1) most = std::max(most, std::abs(got[i * channels + 1] / 32767.0 - right));
            }
        return most;
    }
};
}

static void PadsSound()
{
    using Sides = std::pair<double, double>;
    constexpr double kNear = 0.0002, kLoud = cafe::kPadLoudness;
    const auto tv = [](int i) { return Sides{ 0.2 * Tones::Tone(i, 440), 0.1 * Tones::Tone(i, 660) }; };
    const auto copy = [&](int i) { const Sides t = tv(i); return Sides{ 3.4 * t.first, 3.4 * t.second }; };       // (New Super Mario Bros. U's)
    const auto own = [](int i) { return Sides{ 0.5 * Tones::Tone(i, 300), 0.5 * Tones::Tone(i, 300) }; };
    const auto nothing = [](int) { return Sides{ 0, 0 }; };
    const auto with = [](auto a, auto b, double loud) { return [=](int i) { const Sides x = a(i), y = b(i); return Sides{ x.first + loud * y.first, x.second + loud * y.second }; }; };

    CHECK(cafe::PadSoundFrom("off") == cafe::PadSound::Off && cafe::PadSoundFrom("mix") == cafe::PadSound::Mixed);
    CHECK(cafe::PadSoundFrom("auto") == cafe::PadSound::Automatic && cafe::PadSoundFrom("") == cafe::PadSound::Automatic);
    {   // a copy, louder: not a sample changes, from the first on; then a sound of its own is heard, silence between keeps that; and back
        Tones t;
        t.Play(900, tv, copy);
        CHECK(t.blocks.size() == 300 && t.Off(900, tv) < kNear && !t.mixer.OwnSound());
        t.Play(900, tv, own);
        CHECK(t.mixer.OwnSound() && t.Off(300, with(tv, own, kLoud)) < kNear);
        t.Play(3000, tv, nothing);
        CHECK(t.mixer.OwnSound() && t.Off(300, tv) < kNear);
        t.Play(150, tv, own);
        CHECK(t.Off(150, with(tv, own, kLoud)) < kNear);           // (its first word isn't cut off)
        t.Play(1500, tv, copy);
        CHECK(!t.mixer.OwnSound() && t.Off(300, tv) < kNear);
        // no block more or less, and no jump where one goes over into another (all tones go through 0 there)
        CHECK(t.blocks.size() == 300 + 300 + 1000 + 50 + 500);
        double step = 0;
        for (size_t b = 1; b < t.blocks.size(); b++) step = std::max(step, std::abs(t.blocks[b][0] - t.blocks[b - 1][286]) / 32767.0);
        CHECK(step < 0.06);
    }
    {   // the pad alone, the television silent
        Tones t;
        t.Play(60, nothing, own);
        CHECK(!t.mixer.OwnSound());                               // (too early to say)
        t.Play(600, nothing, own);
        CHECK(t.mixer.OwnSound() && t.Off(300, with(nothing, own, kLoud)) < kNear);
    }
    {   // a copy in mono is a copy, also of a sound that comes from one side only
        Tones t;
        const auto side = [](int i) { return Sides{ 0.3 * Tones::Tone(i, 440), 0 }; };
        const auto mono = [](int i) { return Sides{ 0.3 * Tones::Tone(i, 440), 0.3 * Tones::Tone(i, 440) }; };
        t.Play(900, side, mono);
        CHECK(!t.mixer.OwnSound() && t.Off(900, side) < kNear);
        t.Play(900, side, own);
        CHECK(t.mixer.OwnSound());
        t.Play(3000, side, mono);
        CHECK(!t.mixer.OwnSound());
    }
    {   // a copy that ends in rounding, too soft to hear, doesn't become a sound of its own
        Tones t;
        const auto hum = [](int i) { return Sides{ 20.0 / 32767 * Tones::Tone(i, 300), 20.0 / 32767 * Tones::Tone(i, 300) }; };
        t.Play(900, tv, copy);
        t.Play(6000, nothing, hum);
        CHECK(!t.mixer.OwnSound() && t.Off(6000, nothing) < kNear);
    }
    {   // off and always, changed while it plays; and too loud a sum stops at the top instead of turning over
        Tones t;
        t.mixer.Set(cafe::PadSound::Off);
        t.Play(600, tv, own);
        CHECK(t.Off(600, tv) < kNear);
        t.mixer.Set(cafe::PadSound::Mixed);
        t.Play(600, tv, copy);
        CHECK(t.Off(300, with(tv, copy, kLoud)) < kNear);
        const auto loud = [](int) { return Sides{ 0.9, -0.9 }; };
        t.Play(300, loud, loud);
        CHECK(t.Off(90, [](int) { return Sides{ 1, -1 }; }) < kNear);
    }
    {   // the television with six channels or one, the pad with six or one
        Tones t;
        t.mixer.Set(cafe::PadSound::Mixed);
        t.Play(300, tv, own, 6, 1);
        CHECK(t.channels == 6 && t.Off(90, with(tv, own, kLoud)) < kNear);
        for (int c = 2; c < 6; c++) CHECK(t.blocks.back()[c] == 0);
        t.Play(300, tv, own, 1, 6);
        CHECK(t.channels == 1 && t.Off(90, with(tv, own, kLoud)) < kNear);
    }
    {   // without a GamePad's block the television's goes on all the same; a GamePad's alone keeps no time
        cafe::SoundMixer mixer;
        std::vector<int> firsts;
        const auto out = [&](int, const int16_t* s, uint32_t, uint32_t) { firsts.push_back(s[0]); };
        const int16_t one[2] = { 1, 1 }, two[4] = { 2, 2, 2, 2 }, pad[2] = { 9000, 9000 };
        mixer.Set(cafe::PadSound::Mixed);
        mixer.Take(cafe::kGamePad, pad, 1, 2, out);
        mixer.Take(cafe::kTelevision, one, 1, 2, out);
        mixer.Take(cafe::kTelevision, two, 2, 2, out);
        mixer.Take(cafe::kGamePad, pad, 1, 2, out);               // (of another length: not mixed)
        mixer.Take(cafe::kGamePad, pad, 1, 2, out);
        CHECK((firsts == std::vector<int>{ 1, 2 }));
    }
}

static void PauseNow()
{
    thread_local uint32 random = (uint32)std::hash<std::thread::id>()(std::this_thread::get_id()) | 1;
    random = random * 1664525u + 1013904223u;
    const uint32 choice = random >> 16;
    if (choice % 64 == 0) std::this_thread::sleep_for(std::chrono::microseconds(choice % 97));
    else if (choice % 8 == 0) std::this_thread::yield();
}

int main(int argc, char** argv)
{
#ifndef _WIN32
    void* m = mmap(nullptr, 0x100000000ull, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) return std::printf("cannot reserve guest memory\n"), 1;
    s_memory = (uint8_t*)m;
#else
    s_memory = (uint8_t*)VirtualAlloc(nullptr, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS);
    if (!s_memory || !VirtualAlloc(s_memory + cafe::kSystemArea, cafe::kSystemAreaEnd - cafe::kSystemArea, MEM_COMMIT, PAGE_READWRITE) ||
        !VirtualAlloc(s_memory + kShared, 0x1000000, MEM_COMMIT, PAGE_READWRITE))
        return std::printf("cannot reserve guest memory\n"), 1;
#endif
    bool quiet = true, busy = true;
    const char* only = nullptr;
    int turnSeeds = 3;
    unsigned loadThreads = 2 * std::max(1u, std::thread::hardware_concurrency());
    for (int i = 1; i < argc; i++)
    {
        const std::string option = argv[i];
        if (option == "--quiet") busy = false;
        else if (option == "--busy") quiet = false;
        else if (option.starts_with("--seeds=")) turnSeeds = std::atoi(argv[i] + 8);
        else if (option.starts_with("--load=")) loadThreads = (unsigned)std::atoi(argv[i] + 7);
        else only = argv[i];
    }
    static constexpr struct { const char* name; void (*run)(); } kScenarios[] = {
        { "lost-updates", LostUpdates }, { "lost-wake-ups", LostWakeUps }, { "starvation", Starvation }, { "passed-over", PassedOver },
        { "close-together", CloseTogether }, { "starters-race", StartersRace }, { "no-overtaking", NoOvertaking }, { "who-runs", WhoRuns }, { "time", Time }, { "wander", Wander },
        { "same-every-time", SameEveryTime }, { "real-time", RealTime }, { "exports", Exports },
        { "screen-pace", ScreenPace },
    };
    Pace();
    ShortPresses();
    PadsSound();
    for (int loaded = !quiet; loaded <= (int)busy; loaded++)
    {
        std::atomic<bool> stop{false};
        std::vector<std::thread> load;
        if (loaded)
            for (unsigned i = 0; i < loadThreads; i++)
                load.emplace_back([&] { for (volatile uint64 n = 0; !stop;) n = n + 1; });
        // turns with seeds 0, 1, ..., then side by side, then (quiet) that with pauses in the worst places
        for (int way = 0; way <= turnSeeds + (loaded ? 0 : 1); way++)
        {
            s_settings = {};
            s_settings.sideBySide = way >= turnSeeds;
            cafe::g_testGap = way > turnSeeds ? PauseNow : nullptr;
            s_settings.seed = (uint64)way;
            std::printf("%s, %s", loaded ? "busy PC" : "quiet PC", !s_settings.sideBySide ? "taking turns" : cafe::g_testGap ? "side by side with pauses\n" : "side by side\n");
            if (!s_settings.sideBySide) std::printf(", seed %d\n", way);
            for (const auto& scenario : kScenarios)
            {
                if (only && strcmp(only, scenario.name)) continue;
                const auto before = std::chrono::steady_clock::now();
                std::fflush(stdout);
                scenario.run();
                std::printf("  %-16s %6.0f ms\n", scenario.name, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - before).count());
            }
        }
        stop = true;
        for (std::thread& thread : load) thread.join();
    }
    return TestSummary();
}
