// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch; what the calls do in odd cases follows Play! (BSD-2-Clause), whose notice is kept:
// Copyright (c) 2006-2026, Jean-Philip Desjardins (Play!)
//
// Programs of a disc's own on the PlayStation 2's second processor ("modules", .irx).
//
// WHAT THIS IS, IN PLAIN WORDS
// A bought disc brings small programs for the console's second processor: its sound driver above all, often its own way to load files. They can't
// be answered from a list, every studio's are different, so they really run here: the processor is interpreted (runtime/mips/r3000a_interp.h), and
// the small operating system they call (threads, semaphores, interrupts, timers, memory, the wire to the main processor) is ours. On the console
// that part lies in the ROM; nothing of it is here or needed.
//
// How a module calls it: it holds a list "from library so-and-so I want functions 4, 7 and 12", with two empty instructions for each. The loader
// fills them in: a jump when another module offers the library, else a system call that names ours (iop_library.cpp answers by library and number).
// A function that isn't here is written down (Side::missing) and gives an error, never a made-up success.
//
// Time: this processor runs eight times slower than the main one and in turns with it on the same PC thread, by the console's time (Run). While all
// its threads wait, time jumps to the next thing that is due.
//
// Follows Play! at commit fcca0c4a (Source/iop/IopBios.cpp, Iop_Th*, Iop_Sysmem, Iop_Loadcore, Iop_Modload, Iop_Intrman, Iop_Timrman, Iop_Vblank,
// Iop_SifMan, Iop_SifCmd, Iop_Cdvdman, Iop_Sysclib; notice in data/licenses/play.txt): numbers, structures and odd cases; written new.
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ps2 { struct Module; }

namespace iop
{
class Side;
struct Processor; // the registers (iop_modules.cpp)

class Modules
{
public:
    explicit Modules(Side& side);
    ~Modules();
    static bool Refused(const std::string& name); // a library of the console's own that isn't here: a disc's newer version of it doesn't run either
    static constexpr int64_t MAIN_CYCLES = 8, CYCLES_A_SECOND = 36864000; // of the main processor for each of this one's

    // Puts a module into memory, links it and lets a thread of its own begin it. Its number, or an error below 0. `done` is called with the number and
    // what its start gave back, once that is through.
    int32_t Load(const ps2::Module& m, const std::string& name, const std::vector<uint8_t>& arguments, std::function<void(int32_t number, uint32_t result)> done);
    int32_t Find(const std::string& name) const; // a loaded module's number, or -202
    void Run(int64_t until);                     // this processor's cycles since the start
    int64_t Next() const;                        // when something is due by itself (now: a thread runs)
    bool Any() const { return !modules_.empty(); }
    void Picture(bool begins);                   // the pause between two pictures begins or ends

    // The wire
    bool Serves(uint32_t service, uint32_t* server, uint32_t* buffer, uint32_t* other_buffer) const;
    bool Request(const uint32_t* w); // a call of the main processor to a server of a module's. False: it isn't one
    bool Command(uint32_t at);       // any other packet: a module may have asked for it
    void Ended(const uint32_t* w);   // the main processor has answered a call of a module's

    void Interrupt(int line);        // the hardware asks for it (a transfer is through ...)

private:
    friend struct Bus;
    enum Status : uint32_t { RUN = 1, READY = 2, WAIT = 4, SUSPENDED = 8, DORMANT = 0x10 };
    enum Why : uint32_t { NOTHING = 0, SLEEP = 1, DELAY = 2, SEMAPHORE = 3, EVENT = 4, MESSAGE = 5, POOL = 6, BLOCKS = 7, PICTURE_BEGIN = 20, PICTURE_END = 21, DRIVE = 22, STARTED = 23 };
    struct Registers // of a thread that isn't running
    {
        uint32_t r[32]{}, hi = 0, lo = 0, pc = 0, npc = 0, slot = 0, pend_reg = 0, pend_val = 0, status = 1;
    };
    struct Thread
    {
        uint32_t status = 0, attr = 0, option = 0, entry = 0, stack = 0, stack_size = 0, gp = 0, priority = 0, first_priority = 0, wakeups = 0;
        Why why = NOTHING;
        uint32_t id = 0;                         // of what it waits for
        uint32_t bits = 0, mode = 0, to = 0;     // for an event: which, how, where the answer goes. For a pool: how much
        int64_t due = 0;                         // DELAY
        Registers regs;
        std::function<void(uint32_t)> ended;     // a module's start is through
    };
    struct Semaphore { bool used = false; uint32_t attr = 0, option = 0; int32_t first = 0, most = 0, count = 0; };
    struct Event { bool used = false; uint32_t attr = 0, option = 0, first = 0, bits = 0; };
    struct Box { bool used = false; uint32_t attr = 0, option = 0; std::deque<uint32_t> messages; };
    struct Pool { bool used = false; uint32_t attr = 0, option = 0, at = 0, size = 0, block = 0; std::map<uint32_t, uint32_t> taken; }; // block: of equal ones
    struct Handler { uint32_t func = 0, arg = 0, gp = 0; };
    struct PictureHandler { uint32_t end, priority, func, arg, gp; };
    struct Alarm { int64_t due; uint32_t func, arg, gp; };
    struct Timer
    {
        bool taken = false, runs = false;
        uint32_t source = 1, scale = 1, mode = 0, target = 0;
        uint32_t held = 0;                       // the count while it stands
        int64_t since = 0;
        Handler at_target, at_end;
        int64_t told = 0;                        // up to here its interrupts are given
    };
    struct Call // of the module's code, as an interrupt's handler
    {
        uint32_t func, a[4], gp;
        std::function<void(uint32_t)> after;
    };
    struct Loaded { std::string name; uint16_t version = 0; uint32_t at = 0, size = 0, entry = 0, gp = 0; bool there = false; };
    struct Server { uint32_t service, at; };
    struct Library { std::string name; uint16_t version; uint32_t table; };

    // --- processor and threads (iop_modules.cpp) ---
    void Step();                          // a stretch of instructions, until limit_
    void Trapped();                       // the processor has gone to its exception handler
    void Broken(const std::string& why);  // the running thread did something it can't: it ends
    void SaveTo(Registers& r) const;
    void LoadFrom(const Registers& r);
    int32_t NewThread(uint32_t attr, uint32_t option, uint32_t entry, uint32_t stack_size, uint32_t priority);
    int32_t Start(uint32_t id, uint32_t a0, uint32_t a1, const std::vector<uint8_t>* copied);
    void EndThread(uint32_t id);
    void Wait(Why why, uint32_t id = 0);  // the running thread waits; it gets 0 back when it is woken by MakeReady
    void MakeReady(uint32_t id, uint32_t result = 0);
    void Unqueue(uint32_t id);
    void Schedule();
    bool FirstWaiting(Why why, uint32_t id, bool by_priority, uint32_t& thread) const;
    int32_t Wake(uint32_t id);
    int32_t SignalSemaphore(uint32_t id);
    int32_t SetEvent(uint32_t id, uint32_t bits);
    static bool Matches(Event& e, uint32_t bits, uint32_t mode, uint32_t& seen);
    void TryPools(uint32_t id, Why why);
    uint32_t TakeFrom(Pool& p, uint32_t size);
    void CallBack(uint32_t func, uint32_t gp, uint32_t a0, uint32_t a1 = 0, uint32_t a2 = 0, std::function<void(uint32_t)> after = {});
    bool BeginCall();                     // an interrupt's handler begins, when one waits and it may
    void Due();                           // everything whose time has come
    int64_t NextDue() const;              // when that is the next time, whether somebody runs or not
    bool Idle() const;                    // nobody runs or could
    int64_t TimerTick(const Timer& t) const;
    uint32_t TimerCount(const Timer& t) const;
    int64_t TimerDue(const Timer& t, bool* end) const;
    void TimerSet(Timer& t, uint32_t count);
    uint32_t ReadChip(uint32_t address);
    void WriteChip(uint32_t address, uint32_t v, uint32_t size);

    // --- memory ---
    uint32_t Word(uint32_t at) const;
    uint8_t Byte(uint32_t at) const;
    void PutWord(uint32_t at, uint32_t v);
    void PutByte(uint32_t at, uint8_t v);
    std::string TextAt(uint32_t at, uint32_t most = 256) const;
    uint32_t A(int n) const;              // the running call's argument n

    // --- the libraries (iop_library.cpp) ---
    void Answer(uint32_t code);           // the system call in a stub
    bool Sysmem(uint32_t n, uint32_t& v);
    bool Loadcore(uint32_t n, uint32_t& v);
    bool Modload(uint32_t n, uint32_t& v);
    bool ThreadBase(uint32_t n, uint32_t& v);
    bool Semaphores(uint32_t n, uint32_t& v);
    bool Events(uint32_t n, uint32_t& v);
    bool Boxes(uint32_t n, uint32_t& v);
    bool Pools(uint32_t n, uint32_t& v, bool equal);
    bool Interrupts(uint32_t n, uint32_t& v);
    bool Timers(uint32_t n, uint32_t& v);
    bool PicturePause(uint32_t n, uint32_t& v);
    bool Transfers(uint32_t n, uint32_t& v);
    bool Texts(uint32_t n, uint32_t& v);
    bool Print(uint32_t n, uint32_t& v);
    bool Files(uint32_t n, uint32_t& v);
    bool Wire(uint32_t n, uint32_t& v);
    bool Commands(uint32_t n, uint32_t& v);
    bool Drive(uint32_t n, uint32_t& v);
    bool Heaps(uint32_t n, uint32_t& v);
    std::string Format(uint32_t format, const std::function<uint32_t()>& next) const;
    void SendDma(uint32_t list, uint32_t count);
    void SendPacket(uint32_t at, uint32_t size);
    void Post(std::vector<uint32_t> packet);
    uint32_t StartDrive(uint32_t reason, int64_t cycles);

    static int LibraryOf(const std::string& name); // -1: not one of ours

    Side& side_;
    std::unique_ptr<Processor> cpu_;
    int64_t limit_ = 0, quiet_until_ = 0; // (the second: everybody waits, and nothing is due before)
    std::vector<Thread> threads_;                // by number; 0 unused
    std::map<uint32_t, std::deque<uint32_t>> ready_;
    uint32_t current_ = 0;
    bool in_call_ = false, busy_ = false;
    Registers under_call_;
    std::function<void(uint32_t)> after_call_;
    std::deque<Call> calls_;
    std::vector<Semaphore> semaphores_;
    std::vector<Event> events_;
    std::vector<Box> boxes_;
    std::vector<Pool> pools_;
    std::vector<Loaded> modules_;
    std::vector<Library> libraries_;             // offered by modules
    std::map<int, Handler> handlers_;            // by interrupt line
    uint64_t line_on_ = 0, line_waits_ = 0;
    std::vector<PictureHandler> picture_handlers_;
    std::vector<Alarm> alarms_;
    Timer timers_[6];
    std::map<uint32_t, uint32_t> chips_;         // registers nobody here gives a meaning, as they were written
    struct Transfer { uint32_t address = 0, blocks = 0, control = 0; int64_t due = 0; } transfers_[16];
    uint32_t transfer_control_[4]{};

    // The wire
    std::vector<Server> servers_;
    std::map<uint32_t, std::deque<std::vector<uint32_t>>> requests_; // by queue
    std::map<uint32_t, std::vector<uint32_t>> served_;               // by server: the call that is under way
    uint32_t registers_[32]{};
    struct Listener { uint32_t func = 0, arg = 0, gp = 0; };
    std::map<uint32_t, Listener> listeners_;     // by the command's number
    uint32_t listener_table_ = 0, packet_slot_ = 0;
    uint32_t token_ = 0;
    int64_t order_ = 0;                          // who began to wait first

    // The drive
    int64_t drive_due_ = 0;
    uint32_t drive_reason_ = 0, drive_callback_ = 0, drive_callback_gp_ = 0, drive_error_ = 0, stream_at_ = 0, stream_store_ = 0;
};
} // namespace iop
