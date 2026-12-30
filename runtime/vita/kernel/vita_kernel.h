// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The PlayStation Vita's threads and locks for a recompiled program: a run queue of our own.
//
// Written from VitaSDK's public headers (names, numbers and meaning of the functions), from what THREADS.md
// says every family has to keep, and from how VitaSDK's samples behave.
//
// How the order comes about. The three cores a game may use take turns on ONE host thread. Each has a clock that
// counts what its code did, never the PC's time, and the core that is furthest behind goes next. So the same
// program with the same input runs in exactly the same order on every PC, busy or quiet: Hash() shows it.
// On a core the most urgent thread runs (the smallest priority number), first come first served among equals.
// A thread that is put aside for a more urgent one goes to the front of its equals.
//
// How a thread is changed. No guest thread has a host stack: compiled code keeps nothing of the program's there
// (runtime/arm/arm_functions.h, ArmCtx::leave). Here a thread's registers are put away and another's taken.
//
// The cores' clocks are up to a slice apart. So whoever wakes a thread may be behind the moment it went to sleep: it goes on from
// that moment then (Wish::since), or the program would see time run backwards.
//
// Callbacks: functions of the program that belong to a thread and run in it when somebody notified them, but only while the
// thread asks for it (a function whose name ends in CB) or waits in such a function. What the thread did or waited for is put aside meanwhile
// (Pause); it keeps its place in the queue, and what it gets there in the meantime is given to it afterwards.
//
// Message pipes: bytes in a row that threads put in and take out. How whole and partial transfers, looks without taking and the order of
// those who wait work together is what Vita3K found out (kernel/src/sync_primitives.cpp, class MsgPipe, 187b09e, GPL-2.0-or-later); the code is ours.
//
// A thread that runs on a core it may no longer use goes to another one at once.
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "vita/cpu/vita_code.h"
#include "vita/vita_game.h"
#include "vita_memory.h"

namespace vita
{
// Numbers from VitaSDK's psp2/kernel/error.h (MIT). (Seven of them were read in Vita3K's kernel/types.h first; they are the same)
enum VitaError : uint32_t
{
    kErrorGeneral = 0x80020001,             // (ours for: this function isn't there yet)
    kErrorInvalidArgument = 0x80020005,
    kErrorIllegalAddress = 0x80020006,
    kErrorIllegalSize = 0x8002000B,
    kErrorIllegalType = 0x8002000C,
    kErrorIllegalCount = 0x8002000F,
    kErrorBlock = 0x80024700,
    kErrorNoMemory = 0x8002710B,
    kErrorWaitTimeout = 0x80028005,
    kErrorWaitDelete = 0x80028006,
    kErrorWaitCancel = 0x80028007,
    kErrorUnknownThread = 0x80028021,
    kErrorIllegalThread = 0x80028022,
    kErrorIllegalPriority = 0x80028023,
    kErrorDormant = 0x80028027,
    kErrorNotDormant = 0x80028028,
    kErrorSemaphore = 0x80028100,
    kErrorUnknownSemaphore = 0x80028101,
    kErrorSemaphoreZero = 0x80028102,
    kErrorSemaphoreFull = 0x80028103,
    kErrorMutex = 0x80028140,               // a mutex; + 0x40: the same for a light one. + 3: locked too often
    kErrorUnknownMutex = 0x80028141,
    kErrorUnknownLightMutex = 0x80028181,
    kErrorUnknownCallback = 0x800280A1,
    kErrorUnknownEventFlag = 0x800280E1,
    kErrorEventFlagTaken = 0x800280E2,      // somebody waits already, and only one may
    kErrorEventFlagNo = 0x800280E3,         // asked without waiting, and it isn't so
    kErrorCondition = 0x800281A0,           // a condition variable; + 0x20: a light one
    kErrorUnknownCondition = 0x800281A1,
    kErrorUnknownLightCondition = 0x800281C1,
    kErrorUnknownPipe = 0x80028221,
    kErrorPipeFull = 0x80028222,            // asked without waiting, and it would have to; + 1: nothing there
};

class VitaKernel final : public VitaHost
{
public:
    static constexpr int kCores = 3;                    // the fourth is the system's
    static constexpr uint64_t kCyclesPerUs = 333;       // what a game gets unless it asks for more; an instruction counts as one
    static constexpr uint64_t kSlice = 10000;           // how long one core goes before the next one's turn
    static constexpr uint64_t kWakeDelay = 1000;        // from a wake-up to the thread's start
    static constexpr uint64_t kBeat = 333000000ull * 1001 / 60000;  // the screen's: 59.94 a second
    static constexpr uint64_t kNever = ~0ull;
    static constexpr uint32_t kThreadEnd = 0xFFFFFFF0;  // where a thread's function returns to. No program has code there

    enum class End { Exited, Deadlock, NoCode, Undefined, NoMemory, HostStop };     // HostStop: System::pace said so

    explicit VitaKernel(const VitaGame& game, const ArmModule& code);
    ~VitaKernel() override;

    // folder: memory/ of recompile.py's output ("" when the game brings its bytes itself). Then Run() until the program ends
    bool Load(const std::string& folder);
    End Run();
    int ExitCode() const { return m_exitCode; }
    const std::string& Problem() const { return m_problem; }    // for End other than Exited
    uint32_t MissedCode() const { return m_missed; }            // End::NoCode: where the program went. Bit 0: Thumb code
    uint64_t Hash() const { return m_hash; }                    // of every decision who runs when
    uint64_t Switches() const { return m_switches; }

    // ---- for the system's functions (vita_functions.cpp) ----
    struct Object;
    struct Thread;
    struct Wish                          // what a thread waits for, and how it can end
    {
        Thread* thread = nullptr;
        Object* object = nullptr;           // null: only for a time
        int asks = 0;                       // how much of a lock or semaphore, which bits of an event flag
        uint32_t mode = 0;                  // of an event flag
        uint32_t answer = 0;                // address of a word that is told how it ended (exit status, bits), or 0
        uint32_t result = 0;                // what the function gives back if it gets what it wants
        uint32_t late = 0;                  // and what if the time is up
        uint32_t timeLeft = 0;              // address of the time it was ready to wait, or 0
        uint64_t since = 0;                 // when it went to sleep, or was told that its time is up: it goes on no earlier
        uint64_t until = kNever;
        std::function<void()> then;         // nobody woke it: done right before it goes on
        std::function<bool(uint32_t& result)> ready;        // of a Moment: is it here? What it changes when it says yes is done by then; result: what the call returns (0 unless set)
        bool callbacks = false;             // its callbacks may run meanwhile
        bool over = false;                  // it has ended while a callback ran, with `result`
        // of a message pipe; `answer` is told how many bytes have gone through so far
        uint32_t buffer = 0, size = 0, left = 0;
        bool sends = false, whole = false, look = false;    // all of it or go on waiting; take nothing out
    };
    struct Pause                            // what a thread did when a callback of its came
    {
        ArmCtx registers;
        std::unique_ptr<Wish> wait;
        int callback = 0;
    };
    struct Thread
    {
        enum State { Dormant, Ready, Running, Waiting };
        int id = 0;
        std::string name;
        State state = Dormant;
        int priority = 160, firstPriority = 160;
        uint32_t cores = 7;                 // a bit for each it may run on
        uint32_t entry = 0, stack = 0, stackSize = 0, tls = 0;
        uint64_t readyAt = kNever;          // Ready: from when on. Waiting: when it has waited long enough
        uint64_t order = 0;                 // among equals: the smaller one first
        std::unique_ptr<Wish> wait;      // exactly when Waiting
        std::unique_ptr<Pause> pause;       // exactly while a callback runs
        int exitStatus = 0;
        int core = -1;
        std::vector<uint32_t> starts;       // the main thread: starts still to be run
        std::function<void()> ended;        // a thread of the system's: called each time its function has come back
        ArmCtx registers{};
    };
    struct Object
    {
        enum Kind { Mutex, LightMutex, Semaphore, ThreadEnd, EventFlag, Condition, LightCondition, Pipe, Moment } kind = Mutex;
        int id = 0;
        std::string name;
        bool byPriority = false, recursive = false;
        int owner = 0;                      // a thread's id, which nobody gets a second time (its place in the PC's memory would be)
        int count = 0, most = 0;
        int lock = 0;                       // a condition variable's mutex
        uint32_t attributes = 0, bits = 0, firstBits = 0;
        std::deque<Wish*> waiting;       // as they came. A message pipe's all send or all receive
        std::deque<uint8_t> bytes;          // what is in a message pipe; `most` fit
    };
    struct Callback { int id = 0; std::string name; int thread = 0; uint32_t function = 0, common = 0; int count = 0, argument = 0; };

    VitaMemory memory;
    Thread& Current() { return *m_current; }
    Thread* FindThread(int id);             // 0: the current one
    uint64_t Now() const;                   // microseconds of the running core's clock
    uint64_t Cycles() const { return m_cores[m_core].clock; }
    bool HasEnded() const { return m_ended; }
    int NewThread(const std::string& name, uint32_t entry, int priority, uint32_t stackSize, uint32_t cores);
    uint32_t StartThread(Thread& t, uint32_t size, uint32_t argument);
    uint32_t DeleteThread(Thread& t);
    void ExitThread(int status, bool forget);
    void ExitProcess(int code);
    void Delay(uint64_t us);
    void SleepUntil(uint64_t cycles, uint32_t result = 0, std::function<void()> then = nullptr);    // the running thread, until this moment of the clock
    uint32_t SetPriority(Thread& t, int priority);
    void SetCores(Thread& t, uint32_t cores);

    Object& NewObject(Object::Kind kind, const std::string& name, uint32_t attributes);
    Object* FindObject(int id, Object::Kind kind);
    uint32_t DeleteObject(Object& o);
    // How each of these ends is what the function gives back; if the thread has to wait it is told later
    uint32_t Lock(Object& o, int count, uint32_t timeout, bool tryOnly);
    uint32_t Unlock(Object& o, int count);
    uint32_t WaitSemaphore(Object& o, int count, uint32_t timeout, bool tryOnly);
    uint32_t Signal(Object& o, int count);
    uint32_t WaitThreadEnd(Thread& t, uint32_t status, uint32_t timeout);
    uint32_t SetBits(Object& o, uint32_t bits);
    uint32_t WaitBits(Object& o, uint32_t bits, uint32_t mode, uint32_t answer, uint32_t timeout, bool tryOnly);
    uint32_t WaitCondition(Object& o, uint32_t timeout);
    uint32_t SignalCondition(Object& o, bool all, int onlyThread = 0);
    uint32_t Transfer(Object& o, bool send, uint32_t buffer, uint32_t size, uint32_t mode, uint32_t answer, uint32_t timeout, bool tryOnly);
    void CancelPipe(Object& o);
    // For the system's own parts. The running thread goes on when ready() says yes: at once, or when Look finds it so. Look asks everybody, in the order they came
    uint32_t WaitUntil(Object& moment, std::function<bool()> ready);
    uint32_t WaitFor(Object& moment, std::function<bool(uint32_t& result)> ready);      // the same, but ready() may set what the call returns (an error: it ended without its work)
    void Look(Object& moment);
    // Once, at this moment of the clock (or as soon after it as the cores have got there), with no thread running. A new one takes the old one's place
    void At(uint64_t cycles, std::function<void()> what) { m_alarmAt = cycles, m_alarm = std::move(what); }
    std::map<uint32_t, int> lightObjects;   // address of the program's work area -> object

    int NewCallback(const std::string& name, uint32_t function, uint32_t common);   // the current thread's
    Callback* FindCallback(int id);
    void Notify(Callback& c, int argument);
    void DeleteCallback(int id) { m_callbacks.erase(id); }
    bool AnyCallback(const Thread& t) const;                // does one wait to be run?

    // VitaHost
    void SystemFunction(VitaCpu& cpu, uint32_t number) override;
    void TimeUp(VitaCpu& cpu) override;
    [[noreturn]] void Undefined(VitaCpu& cpu, uint32_t instruction, uint32_t address) override;

    struct System;                          // what the functions keep: files, blocks of memory, the picture
    System& Sys() { return *m_system; }

private:
    struct Core { uint64_t clock = 0; Thread* thread = nullptr; };
    using Function = uint32_t (*)(VitaKernel&, VitaCpu&);
    static Function FindFunction(const char* name);
    friend struct VitaFunctions;

    Thread* Pick(int core, uint64_t* start) const;
    Thread* MoreUrgent(int core) const;
    uint64_t NextInterest(int core) const;
    void Dispatch(int core, uint64_t start);
    void PutAside(Core& core, bool toFront);
    void MakeReady(Thread& t, uint64_t at);
    uint32_t Wait(Object* o, int asks, uint32_t timeout, uint32_t late);
    void Stop(Wish& w);                  // takes it out of the queue it is in, and says how much time was left
    void Wake(Wish& w, uint32_t result);
    void TakeLockBack(Wish& w, uint32_t result);
    static Wish* First(const Object& o);
    void PipeIn(Object& o, Wish& w, size_t n), PipeOut(Object& o, Wish& w, size_t n), PipeFill(Object& o, Wish& w), PipeTold(const Wish& w);
    static bool PipeDone(const Wish& w) { return w.whole ? !w.left : w.left < w.size; }
    void Send(Object& o, Wish& w), Receive(Object& o, Wish& w), ServePipe(Object& o);
    void Interrupt(Thread& t);
    bool NextCallback(Thread& t);
    void CallbackDone(Thread& t);
    void PayTime();
    void Serve(Object& o);
    void Finish(Thread& t, int status);
    void Fail(End end, const std::string& why);
    bool PaceTo(uint64_t clock);            // tells the host each beat of the screen up to then. False: the host wants the end

    const VitaGame& m_game;
    ArmCode m_code;
    std::vector<Function> m_functions;      // by number, from the first import's on
    std::vector<bool> m_told, m_callbacksToo;       // (its name ends in CB)
    std::unique_ptr<System> m_system;
    std::map<int, std::unique_ptr<Thread>> m_threads;
    std::map<int, std::unique_ptr<Object>> m_objects;
    std::map<Thread*, Object*> m_ends;      // who waits for a thread's end
    std::map<int, Callback> m_callbacks;
    std::function<void()> m_after;          // to be done when the running thread has been put away
    bool m_interrupt = false;               // the running thread's callbacks are due when its registers have been put away
    bool m_moves = false;                   // the running thread may no longer be on this core
    Core m_cores[kCores + 1];               // the last one is the system's: only its clock counts, while an alarm (At) is dealt with
    int m_core = 0;
    uint64_t m_alarmAt = kNever;            // see At
    std::function<void()> m_alarm;
    uint64_t m_nextBeat = kBeat;            // the first beat the host wasn't told of yet
    Thread* m_current = nullptr;
    VitaCpu m_cpu;
    int32_t m_given = 0;
    bool m_ended = false, m_asleep = false;         // asleep: it was said that every thread waits
    End m_end = End::Exited;
    int m_exitCode = 0;
    uint32_t m_missed = 0;
    std::string m_problem;
    int m_nextId = 0x40010001;
    uint64_t m_order = 1ull << 32, m_front = 1ull << 32;
    uint64_t m_hash = 0xCBF29CE484222325ull, m_switches = 0;
};
}   // namespace vita
