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
// Not there yet: callbacks, event flags, condition variables, message pipes, changing a thread's cores.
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
// Numbers from VitaSDK's headers (MIT) and Vita3K's kernel/types.h
enum VitaError : uint32_t
{
    kErrorGeneral = 0x80020001,             // (ours for: this function isn't there yet)
    kErrorInvalidArgument = 0x80020005,
    kErrorIllegalAddress = 0x80020006,
    kErrorIllegalSize = 0x8002000B,
    kErrorIllegalCount = 0x8002000F,
    kErrorBlock = 0x80024700,
    kErrorNoMemory = 0x8002710B,
    kErrorWaitTimeout = 0x80028005,
    kErrorWaitDelete = 0x80028006,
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

    enum class End { Exited, Deadlock, NoCode, Undefined, NoMemory };

    explicit VitaKernel(const VitaGame& game, const ArmModule& code);
    ~VitaKernel() override;

    // folder: memory/ of recompile.py's output. Then Run() until the program ends
    bool Load(const std::string& folder);
    End Run();
    int ExitCode() const { return m_exitCode; }
    const std::string& Problem() const { return m_problem; }    // for End other than Exited
    uint64_t Hash() const { return m_hash; }                    // of every decision who runs when
    uint64_t Switches() const { return m_switches; }

    // ---- for the system's functions (vita_functions.cpp) ----
    struct Object;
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
        uint32_t late = 0;                  // what it is told then
        Object* waitsFor = nullptr;
        int asks = 0;                       // how much of a lock or semaphore it wants
        std::function<void()> then;         // Waiting, and nobody woke it: done right before it goes on
        uint32_t timeLeft = 0;              // address of the time it was ready to wait, or 0
        int exitStatus = 0;
        int core = -1;
        std::vector<uint32_t> starts;       // the main thread: starts still to be run
        ArmCtx registers{};
    };
    struct Object
    {
        enum Kind { Mutex, LightMutex, Semaphore, ThreadEnd } kind = Mutex;
        int id = 0;
        std::string name;
        bool byPriority = false, recursive = false;
        int owner = 0;                      // a thread's id, which nobody gets a second time (its place in the PC's memory would be)
        int count = 0, most = 0;
        std::deque<Thread*> waiting;        // as they came
    };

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

    Object& NewObject(Object::Kind kind, const std::string& name, uint32_t attributes);
    Object* FindObject(int id, Object::Kind kind);
    uint32_t DeleteObject(Object& o);
    // How each of these ends is what the function gives back; if the thread has to wait it is told later
    uint32_t Lock(Object& o, int count, uint32_t timeout, bool tryOnly);
    uint32_t Unlock(Object& o, int count);
    uint32_t WaitSemaphore(Object& o, int count, uint32_t timeout, bool tryOnly);
    uint32_t Signal(Object& o, int count);
    uint32_t WaitThreadEnd(Thread& t, uint32_t status, uint32_t timeout);
    std::map<uint32_t, int> lightMutexes;   // address of the program's work area -> object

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
    void Wake(Thread& t, uint32_t result);
    void PayTime();
    void Serve(Object& o);
    void Finish(Thread& t, int status);
    void Fail(End end, const std::string& why);

    const VitaGame& m_game;
    ArmCode m_code;
    std::vector<Function> m_functions;      // by number, from the first import's on
    std::vector<bool> m_told;
    std::unique_ptr<System> m_system;
    std::map<int, std::unique_ptr<Thread>> m_threads;
    std::map<int, std::unique_ptr<Object>> m_objects;
    std::map<Thread*, Object*> m_ends;      // who waits for a thread's end
    Core m_cores[kCores];
    int m_core = 0;
    Thread* m_current = nullptr;
    VitaCpu m_cpu;
    int32_t m_given = 0;
    bool m_ended = false;
    End m_end = End::Exited;
    int m_exitCode = 0;
    std::string m_problem;
    int m_nextId = 0x40010001;
    uint64_t m_order = 1ull << 32, m_front = 1ull << 32;
    uint64_t m_hash = 0xCBF29CE484222325ull, m_switches = 0;
};
}   // namespace vita
