// SPDX-License-Identifier: GPL-3.0-or-later
// Threads, whose turn it is, time (see lv2.h).
#include "lv2.h"

#include "../../kernel/core_pace.h"
#include "../../platform/fiber.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>

namespace ps3::lv2
{
namespace
{
constexpr int kPpuCores = 2;         // the main processor's two threads
constexpr int kCores = kPpuCores + 6; // and the six helper processors (SPUs), which only take threads of their own kind
constexpr int kSpuTurns = 160;       // so many turns (about a millisecond) an SPU thread keeps its processor while others wait for one
constexpr uint32_t kThreadStop = 0xFFFFFFF0; // where a thread's first function returns to
constexpr size_t kHostStack = 8 << 20;       // for the C++ calls the program's calls become; only touched pages cost memory

CorePace s_pace;
std::vector<std::unique_ptr<Thread>> s_threads;
std::vector<Thread*> s_ready; // in the order in which they run: by priority, then by arrival
Thread* s_running[kCores] = {};
Thread* s_self = nullptr;     // whose turn it is
int64_t s_turn = 0;           // the budget it started with
std::multimap<uint64_t, std::function<void()>> s_events; // what happens by itself, by time, then in order of asking
uint64_t s_event_time = 0;    // while one of them happens
void* s_scheduler = nullptr;  // the fiber that hands out turns
uint32_t s_next_id = 1;
bool s_over = false;
Outcome s_outcome;
// the program's thread-local variables: how they start out
uint32_t s_tls_address = 0, s_tls_file_size = 0, s_tls_size = 0;

void Switch() { Fiber_Switch(s_scheduler); }

void Insert(Thread& t, bool in_front)
{
    auto at = s_ready.begin();
    while (at != s_ready.end() && ((*at)->priority < t.priority || (!in_front && (*at)->priority == t.priority))) ++at;
    s_ready.insert(at, &t);
    t.state = Thread::State::Ready;
}
void MakeReady(Thread& t, uint64_t at)
{
    t.ready_at = at;
    t.deadline = kNever;
    Insert(t, false);
}

void ThreadMain(void* argument)
{
    Thread& t = *static_cast<Thread*>(argument);
    Run(t.c, t.c.next, kThreadStop);
    EndThread(t.c.r[3]);
}

// A better thread is ready than the one whose turn it is
bool ShouldGiveWay()
{
    const auto first = std::find_if(s_ready.begin(), s_ready.end(), [](const Thread* t) { return !t->spu; });
    return first != s_ready.end() && (*first)->priority < s_self->priority;
}
void OutOfTime(Ppu&) { Switch(); }

// The slice is over or the thread waits: back to the scheduler, which comes back here in time
void SystemCallDone()
{
    if (s_self->c.budget < 0 || ShouldGiveWay()) Switch();
}

uint64_t EarliestDeadline()
{
    uint64_t at = s_events.empty() ? kNever : s_events.begin()->first;
    for (const auto& t : s_threads)
        if (t->state == Thread::State::Waiting) at = std::min(at, t->deadline);
    return at;
}
void DeadlinesDue(uint64_t now)
{
    // those with the same deadline in the order in which they were made: always the same
    for (const auto& t : s_threads)
        if (t->state == Thread::State::Waiting && t->deadline <= now)
        {
            if (t->list) std::erase(*t->list, t.get());
            t->list = nullptr;
            t->result = kTimedOut;
            MakeReady(*t, t->deadline);
        }
}

// ---- what comes from outside: standing still, ending. s_outside says that there is something to look at
std::atomic<bool> s_outside{ false };
std::mutex s_lock;
std::condition_variable s_told;
bool s_hold = false, s_stop = false; // under s_lock
constexpr std::chrono::milliseconds kToFinishSaving{ 2000 };

using PcClock = std::chrono::steady_clock;
PcClock::time_point s_stopped; // when StopProgram came; under s_lock
PcClock::time_point s_pc_start; // when guest time 0 was, or would have been; moved on by every halt
bool s_pc_started = false;

// Before guest time `at` goes on: waits while the program is held and, in real time, until the PC's clock is there.
// false: the program is to end.
bool GoOn(uint64_t at)
{
    if (!g_options.real_time && !s_outside.load(std::memory_order_relaxed)) return true;
    PcClock::time_point now = PcClock::now();
    if (!s_pc_started) s_pc_start = now, s_pc_started = true;
    const auto passed = std::chrono::nanoseconds(uint64_t(double(at) * 1e9 / double(kUnitsPerSecond)));
    if (g_options.real_time && now - (s_pc_start + passed) > std::chrono::milliseconds(100)) s_pc_start = now - passed; // too slow: no hurry to make up for it
    const bool wait = g_options.real_time && s_pc_start + passed - now > std::chrono::milliseconds(1);
    if (!wait && !s_outside.load(std::memory_order_relaxed)) return true;
    std::unique_lock lock(s_lock);
    for (;;)
    {
        if (s_stop) return Files_BeingSaved(at) && PcClock::now() < s_stopped + kToFinishSaving;
        if (s_hold)
        {
            const PcClock::time_point since = PcClock::now();
            s_told.wait(lock, [] { return s_stop || !s_hold; });
            s_pc_start += PcClock::now() - since;
            continue;
        }
        if (!g_options.real_time || PcClock::now() >= s_pc_start + passed) return true;
        s_told.wait_until(lock, s_pc_start + passed);
    }
}

// Which ready thread each idle core takes next. The one that can start first; of those that can start at the
// same time, the first in line. A thread goes on at once on the core it ran on, elsewhere it takes a
// moment. (Taking simply the first in line would start a thread that becomes ready later before its time.)
Thread* s_next[kCores] = {};
void PickThreads()
{
    std::fill(s_next, s_next + kCores, nullptr);
    for (int core = 0; core < kCores; core++)
        if (!s_running[core]) s_pace.StartAt(core, kNever);
    for (int round = 0; round < kCores; round++)
    {
        uint64_t best = kNever;
        int best_core = -1;
        Thread* best_thread = nullptr;
        for (Thread* t : s_ready)
        {
            if (std::find(s_next, s_next + kCores, t) != s_next + kCores) continue;
            for (int core = t->spu ? kPpuCores : 0; core < (t->spu ? kCores : kPpuCores); core++)
            {
                if (s_running[core] || s_next[core]) continue;
                const uint64_t at = std::max(s_pace.Clock(core), t->ready_at + (t->core == core ? 0 : s_pace.Get().wakeDelay));
                if (at < best) best = at, best_core = core, best_thread = t;
            }
        }
        if (!best_thread) return;
        s_next[best_core] = best_thread;
        s_pace.StartAt(best_core, best);
    }
}

void HandOutTurns()
{
    while (!s_over)
    {
        PickThreads();
        s_pace.EventAt(EarliestDeadline());
        const CorePace::Turn turn = s_pace.Next();
        if (turn.what == CorePace::What::Nothing)
        {
            if (!GoOn(0)) // (a program that got stuck because it was told to stop has only been stopped)
            {
                s_outcome.end = End::Exited;
                s_outcome.stopped = true;
                return;
            }
            s_outcome.end = End::Stuck;
            s_outcome.message = "Every thread of the program waits for something that will never come.";
            return;
        }
        if ((g_options.until > 0 && double(turn.at) >= g_options.until * double(kUnitsPerSecond)) || !GoOn(turn.at))
        {
            s_outcome.end = End::Exited;
            s_outcome.stopped = true;
            return;
        }
        Files_Tick(turn.at); // (only now it is that late)
        if (turn.what == CorePace::What::Event)
        {
            s_event_time = turn.at;
            DeadlinesDue(turn.at);
            while (!s_events.empty() && s_events.begin()->first <= turn.at)
            {
                const auto what = std::move(s_events.begin()->second);
                s_events.erase(s_events.begin());
                try
                {
                    what();
                }
                catch (const BadAddress&)
                {
                    Log("a device stopped: the memory it works with isn't there any more");
                }
            }
            continue;
        }
        const int core = turn.core;
        if (!s_running[core])
        {
            s_running[core] = s_next[core];
            std::erase(s_ready, s_next[core]);
            s_running[core]->state = Thread::State::Running;
            s_running[core]->core = core;
            s_pace.Begin(core, turn.at);
        }
        Thread& t = *s_running[core];
        s_pace.Note(1, t.id << 4 | uint32_t(core), turn.at);
        s_turn = int64_t(s_pace.Length(core));
        t.c.budget = s_turn;
        s_self = &t;
        Fiber_Switch(t.fiber);
        s_self = nullptr;
        s_pace.Spend(core, uint64_t(s_turn - t.c.budget));
        t.c.reserved_size = 0; // others may have written since: lwarx has to be done again
        if (t.state != Thread::State::Running)
        {
            s_running[core] = nullptr;
            s_pace.Idle(core);
            if (t.state == Thread::State::Ended)
            {
                Fiber_Delete(t.fiber);
                Memory_FreeStack(t.stack);
                if (!t.joinable) std::erase_if(s_threads, [&](const auto& p) { return p.get() == &t; });
            }
        }
        else if (t.spu)
        {
            // all six are busy and another one has been waiting: after a while they take turns
            if (++t.turns < kSpuTurns || std::count(s_running + kPpuCores, s_running + kCores, nullptr) ||
                std::none_of(s_ready.begin(), s_ready.end(), [&](const Thread* r) { return r->spu && r->priority <= t.priority && r->ready_at <= s_pace.Clock(core); }))
                continue;
            s_running[core] = nullptr;
            s_pace.Idle(core);
            t.turns = 0;
            t.ready_at = s_pace.Clock(core);
            Insert(t, false);
        }
        else if (!std::count(s_running, s_running + kPpuCores, nullptr) && std::any_of(s_ready.begin(), s_ready.end(), [&](const Thread* r) {
                     return !r->spu && r->priority < t.priority && r->ready_at <= s_pace.Clock(core);
                 }))
        {
            s_running[core] = nullptr;
            s_pace.Idle(core);
            t.ready_at = s_pace.Clock(core);
            Insert(t, true);
        }
    }
}
} // namespace

Thread& Self() { return *s_self; }
Thread* Threads_Current() { return s_self; }
uint64_t Now() { return s_self ? s_pace.Clock(s_self->core) + uint64_t(s_turn - s_self->c.budget) : s_event_time; }

uint32_t Wait(WaitList& list, uint64_t deadline)
{
    Thread& t = *s_self;
    list.push_back(&t);
    t.list = &list;
    t.deadline = deadline;
    t.state = Thread::State::Waiting;
    Switch();
    return t.result;
}
void Sleep(uint64_t deadline)
{
    Thread& t = *s_self;
    t.list = nullptr;
    t.deadline = deadline;
    t.state = Thread::State::Waiting;
    Switch();
}
void Yield()
{
    // Behind its equals: one of them that has to change cores first takes a moment longer, and this thread,
    // which could go on at once, would have the turn back before it. So it is ready when the last of them can start.
    Thread& t = *s_self;
    uint64_t at = Now();
    for (const Thread* r : s_ready)
        if (r->spu == t.spu && r->priority <= t.priority) at = std::max(at, r->ready_at + (r->core == t.core ? 0 : s_pace.Get().wakeDelay));
    MakeReady(t, at);
    Switch();
}
Thread* First(const WaitList& list, Order order)
{
    if (list.empty()) return nullptr;
    if (order == Order::Arrival) return list.front();
    return *std::min_element(list.begin(), list.end(), [](const Thread* a, const Thread* b) { return a->priority < b->priority; });
}
void At(uint64_t time, std::function<void()> what) { s_events.emplace(time, std::move(what)); }
void Wake(Thread& t, uint32_t result)
{
    if (t.list) std::erase(*t.list, &t);
    t.list = nullptr;
    t.result = result;
    MakeReady(t, Now());
}

Thread* NewThread(uint32_t code, uint32_t toc, uint64_t argument, int priority, uint32_t stack_size, bool joinable, const std::string& name)
{
    stack_size = std::max(stack_size, 0x4000u);
    // the thread-local variables lie above the stack, in the same piece: r13 points 0x7000 behind their start (the 64-bit PowerPC ABI)
    const uint32_t tls = (s_tls_size + 0x10 + 15) & ~15u, all = (stack_size + tls + 0xFFFF) & ~0xFFFFu;
    const uint32_t stack = Memory_NewStack(all);
    if (stack == 0) return nullptr;
    auto t = std::make_unique<Thread>();
    t->id = s_next_id++;
    t->name = name;
    t->priority = priority;
    t->stack = stack;
    t->stack_size = all - tls;
    t->tls = stack + all - tls;
    t->joinable = joinable;
    if (s_tls_size) std::memcpy(g_memory + t->tls, g_memory + s_tls_address, s_tls_file_size);
    t->c.memory = g_memory;
    t->c.r[1] = t->tls - 0x80; // room for the first function to save its return address in
    t->c.r[2] = toc;
    t->c.r[3] = argument;
    t->c.r[13] = t->tls + 0x7000;
    t->c.next = code;
    t->c.vscr = kVscrFlush;
    t->fiber = Fiber_Create(kHostStack, ThreadMain, t.get());
    if (!t->fiber)
    {
        Memory_FreeStack(stack);
        return nullptr;
    }
    Thread* const made = t.get();
    s_threads.push_back(std::move(t));
    MakeReady(*made, s_self ? Now() : 0);
    return made;
}

Thread* NewSpuThread(void (*main)(void*), void* argument, int priority, const std::string& name)
{
    auto t = std::make_unique<Thread>();
    t->id = s_next_id++;
    t->name = name;
    t->priority = priority;
    t->spu = t->ours = true;
    t->fiber = Fiber_Create(1 << 20, main, argument);
    if (!t->fiber) return nullptr;
    Thread* const made = t.get();
    s_threads.push_back(std::move(t));
    MakeReady(*made, Now());
    return made;
}
void SliceOver() { Switch(); }
void KillThread(Thread& t)
{
    if (t.list) std::erase(*t.list, &t);
    std::erase(s_ready, &t);
    for (int core = 0; core < kCores; core++)
        if (s_running[core] == &t)
        {
            s_running[core] = nullptr;
            s_pace.Idle(core);
        }
    Fiber_Delete(t.fiber);
    std::erase_if(s_threads, [&](const auto& p) { return p.get() == &t; });
}

void EndThread(uint64_t value)
{
    Thread& t = *s_self;
    t.exit_value = value;
    while (!t.joiners.empty()) Wake(*t.joiners.front());
    t.state = Thread::State::Ended;
    const bool last = std::none_of(s_threads.begin(), s_threads.end(), [](const auto& p) { return !p->ours && p->state != Thread::State::Ended; });
    if (last) EndProgram(End::Exited, 0, "");
    Switch();
    std::abort(); // (nobody comes back here)
}
void EndProgram(End end, int code, const std::string& message)
{
    s_over = true;
    s_outcome.end = end;
    s_outcome.code = code;
    s_outcome.message = message;
    Switch(); // the scheduler looks at s_over next
    std::abort();
}

uint64_t CallProgram(Ppu& c, uint32_t descriptor, std::initializer_list<uint64_t> arguments)
{
    const uint64_t lr = c.lr, toc = c.r[2], stack = c.r[1];
    const uint32_t next = c.next;
    uint32_t k = 3;
    for (uint64_t a : arguments) c.r[k++] = a;
    c.r[1] -= 0x100;
    c.r[2] = Read<uint32_t>(descriptor + 4);
    Run(c, Read<uint32_t>(descriptor), kThreadStop - 16);
    c.lr = lr;
    c.next = next;
    c.r[1] = stack;
    c.r[2] = toc;
    return c.r[3];
}

// ---------------------------------------------------------------- what programs call
namespace
{
Thread* Find(uint64_t id)
{
    for (const auto& t : s_threads)
        if (t->id == id && !t->spu) return t.get();
    return nullptr;
}
uint32_t Create(uint32_t answer, uint32_t descriptor, uint64_t argument, int32_t priority, uint64_t stack_size, uint64_t flags, uint32_t name)
{
    if (priority < 0 || priority > 3071 || stack_size > 0x4000000) return kInvalid;
    if (!Memory_Usable(descriptor, 8) || !Memory_Usable(answer, 8)) return kBadAddress;
    const Thread* const t = NewThread(Read<uint32_t>(descriptor), Read<uint32_t>(descriptor + 4), argument, priority, uint32_t(stack_size), flags & 1, ReadText(name, 28));
    if (!t) return kNoMemory;
    Write<uint64_t>(answer, t->id);
    return kOk;
}
void Exit(Ppu& c) { EndThread(c.r[3]); }
uint32_t GetId(uint32_t answer)
{
    Write<uint64_t>(answer, Self().id);
    return kOk;
}
uint32_t Join(uint64_t id, uint32_t answer)
{
    Thread* const t = Find(id);
    if (!t) return kNoSuchId;
    if (t == &Self()) return kDeadlock;
    if (!t->joinable || t->taken) return kInvalid;
    t->taken = true;
    if (t->state != Thread::State::Ended) Wait(t->joiners, kNever);
    const uint64_t value = t->exit_value;
    std::erase_if(s_threads, [&](const auto& p) { return p.get() == t; });
    if (answer) Write<uint64_t>(answer, value);
    return kOk;
}
uint32_t Detach(uint64_t id)
{
    Thread* const t = Find(id);
    if (!t) return kNoSuchId;
    if (!t->joinable) return kInvalid;
    if (t->taken) return kBusy;
    t->joinable = false;
    if (t->state == Thread::State::Ended) std::erase_if(s_threads, [&](const auto& p) { return p.get() == t; });
    return kOk;
}
uint32_t JoinState(uint32_t answer)
{
    Write<uint32_t>(answer, Self().joinable);
    return kOk;
}
uint32_t SetPriority(uint64_t id, int32_t priority)
{
    Thread* const t = Find(id);
    if (!t) return kNoSuchId;
    if (priority < 0 || priority > 3071) return kInvalid;
    t->priority = priority;
    if (t->state == Thread::State::Ready)
    {
        std::erase(s_ready, t);
        Insert(*t, false);
    }
    return kOk;
}
uint32_t GetPriority(uint64_t id, uint32_t answer)
{
    const Thread* const t = Find(id);
    if (!t) return kNoSuchId;
    Write<int32_t>(answer, t->priority);
    return kOk;
}
uint32_t Rename(uint64_t id, uint32_t name)
{
    Thread* const t = Find(id);
    if (!t) return kNoSuchId;
    t->name = ReadText(name, 28);
    return kOk;
}
uint32_t StackInformation(uint32_t answer)
{
    Write<uint32_t>(answer, Self().stack);
    Write<uint32_t>(answer + 4, Self().stack_size);
    return kOk;
}
uint32_t YieldCall()
{
    Yield();
    return kOk;
}
// Calls a function the first time only: the word is 0 until then. Who comes while it still runs waits for its end
// (unsettled: PSL1GHT doesn't say so, but what the function sets up can't be used before).
struct RunningOnce
{
    uint32_t thread;
    WaitList waiting;
};
std::map<uint32_t, RunningOnce> s_once; // by the word's address
void Once(Ppu& c)
{
    const uint32_t word = uint32_t(c.r[3]);
    const uint32_t function = uint32_t(c.r[4]);
    if (Read<uint32_t>(word) == 0)
    {
        Read<uint64_t>(function); // (it is there)
        Write<uint32_t>(word, 1);
        s_once[word] = { Self().id, {} };
        CallProgram(c, function, {});
        WaitList& waiting = s_once[word].waiting;
        while (!waiting.empty()) Wake(*waiting.front());
        s_once.erase(word);
    }
    else if (const auto running = s_once.find(word); running != s_once.end() && running->second.thread != Self().id) Wait(running->second.waiting, kNever);
    AnswerError(c, kOk);
}

// ---- time
uint32_t Usleep(uint32_t microseconds)
{
    if (microseconds == 0) Yield();
    else Sleep(After(microseconds));
    return kOk;
}
uint32_t SleepCall(uint32_t seconds)
{
    if (seconds == 0) Yield();
    else Sleep(Now() + seconds * kUnitsPerSecond); // (even the longest fits into 64 bits)
    return kOk;
}
void SystemTime(Ppu& c) { Answer(c, uint64_t(double(Now()) * 1e6 / double(kUnitsPerSecond))); }
uint64_t s_date = 0; // the PC's clock when the program started, in seconds since 1970
uint32_t CurrentTime(uint32_t seconds, uint32_t nanoseconds)
{
    const uint64_t now = Now();
    if (!s_date) s_date = g_options.seed || !g_options.real_time ? 1'000'000'000 : uint64_t(std::time(nullptr));
    Write<uint64_t>(seconds, s_date + now / kUnitsPerSecond);
    Write<uint64_t>(nanoseconds, now % kUnitsPerSecond * 5 / 8);
    return kOk;
}
void TimebaseFrequency(Ppu& c) { Answer(c, kTimebasePerSecond); }
uint64_t Timebase()
{
    const uint64_t now = Now();
    return now / kUnitsPerSecond * kTimebasePerSecond + now % kUnitsPerSecond * kTimebasePerSecond / kUnitsPerSecond;
}
} // namespace

void Threads_Start()
{
    AddCalls({ { 43, LV2_CALL(YieldCall) }, { 44, LV2_CALL(Join) }, { 45, LV2_CALL(Detach) }, { 46, LV2_CALL(JoinState) }, { 47, LV2_CALL(SetPriority) },
               { 48, LV2_CALL(GetPriority) }, { 49, LV2_CALL(StackInformation) }, { 56, LV2_CALL(Rename) }, { 141, LV2_CALL(Usleep) },
               { 142, LV2_CALL(SleepCall) }, { 145, LV2_CALL(CurrentTime) }, { 147, TimebaseFrequency } });
    AddLibrary({ { "sysPrxForUser", 0x24A1EA07, LV2_CALL(Create) }, { "sysPrxForUser", 0xAFF080A4, Exit }, { "sysPrxForUser", 0x350D454E, LV2_CALL(GetId) },
                 { "sysPrxForUser", 0xA3E3BE68, Once }, { "sysPrxForUser", 0x8461E528, SystemTime } });
}

void Threads_SetTls(uint32_t address, uint32_t file_size, uint32_t size)
{
    s_tls_address = address;
    s_tls_file_size = file_size;
    s_tls_size = size;
}
void Threads_AfterCall() { SystemCallDone(); }

void HoldProgram(bool hold)
{
    std::lock_guard lock(s_lock);
    s_hold = hold;
    s_outside = s_hold || s_stop;
    s_told.notify_all();
}
bool Threads_Stopping()
{
    if (!s_outside.load(std::memory_order_relaxed)) return false;
    std::lock_guard lock(s_lock);
    return s_stop;
}
void StopProgram()
{
    std::lock_guard lock(s_lock);
    if (!s_stop) s_stopped = PcClock::now();
    s_stop = s_outside = true;
    s_told.notify_all();
}

Outcome Threads_Run()
{
    CorePace::Settings settings;
    settings.cores = kCores;
    settings.seed = g_options.seed;
    // (Threads made before the first turn are ready at time 0)
    s_pace.Reset(settings);
    g_timebase = Timebase;
    g_ppu_out_of_time = OutOfTime;
    s_scheduler = Fiber_FromThread();
    HandOutTurns();
    s_outcome.hash = s_pace.Hash();
    uint64_t last = 0;
    for (int core = 0; core < kCores; core++) last = std::max(last, s_pace.Clock(core));
    s_outcome.guest_seconds = double(last) / double(kUnitsPerSecond);
    return s_outcome;
}
} // namespace ps3::lv2
