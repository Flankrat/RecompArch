// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch.
//
// The PlayStation 2 as one object: the main processor with its vector units, the hardware around it, and our own replacement of its system.
//
// WHAT THIS IS, IN PLAIN WORDS
// On the console a small system in the ROM looks after a program's threads, semaphores and interrupts; a program asks it with "system calls".
// This answers those calls with code of our own, so nobody needs the console's ROM. Files, pads, memory cards and sound hang on the second
// processor: iop.h answers for it. `Load` puts a program into memory, `RunPicture` runs it for one half picture (60 a second of the console's
// time), and whoever shows the game takes the picture, the sound and the pads in between. The tests (tools/ps2_test) run this same object.
//
// Which calls there are and what they take is what PS2SDK's libraries use (ee/kernel, AFL-2.0; facts only, no code); how they behave in odd
// cases follows results recorded on a real console (ps2autotests, kernel/ee, ISC). No system files are involved.
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "ps2/ee_mips.h"
#include "ps2/found_code.h"
#include "ps2/hardware.h"
#include "ps2/iop.h"
#include "ps2/ps2_elf.h"
#include "ps2/vu.h"

namespace ps2
{
class System
{
public:
    System();
    ~System();
    System(const System&) = delete;
    // Runs the program until it ends. False when it got stuck or did something unknown (`problem`).
    // `compiled`: the program's code as tools/ps2/ee_translate.py wrote it, or nullptr.
    bool Run(const ps2::Program& program, const MipsPiece* compiled, uint64_t max_instructions);
    // The same in steps. Load: false when there is no memory for it (`problem`). RunPicture: until the next half picture begins; false when the
    // program has ended or got stuck (`problem` says why; empty: it ended by itself). In steps or in one go, a program does exactly the same.
    bool Load(const ps2::Program& program, const MipsPiece* const* compiled, size_t pieces);
    bool RunPicture();

    // The vector units' programs, built by tools/ps2/vu_translate.py, or nullptr. `vu_started`: every program
    // that was started and isn't built: the unit, where it starts and what its memory held.
    void UseVuPrograms(const vu::Library* library) { vu_[0].library = vu_[1].library = library; }
    static vu::Library Together(std::span<const vu::Library* const> parts, std::vector<const vu::Piece*>& all); // several as one; `all` has to stay
    std::set<std::pair<std::pair<int, uint32_t>, std::vector<uint8_t>>> vu_started;
    int64_t VuPairs(bool built) const { return built ? vu_[0].pairs_built + vu_[1].pairs_built : vu_[0].pairs_stepped + vu_[1].pairs_stepped; }

    // Called whenever a picture is ready: the program shows another one than before (it wrote DISPFB1 or 2) or begins to wait for
    // the pause between two (it wrote CSR, but answered neither SIGNAL nor FINISH). These are places in the program, not times, so two runs can be compared. False ends the run.
    std::function<bool(const hw::Machine&, uint32_t which)> shown;
    const hw::Machine& Hardware() const { return hw_; }
    uint32_t Peek32(uint32_t address) { return U32(address); } // a word of the program's memory, for tests

    iop::Side io; // set its folder (or disc), cards and pads before Run
    std::string name; // what the program was started as ("cdrom0:\\MAIN.ELF;1"): its first argument, by which it knows where its files are. "": none
    std::string output, problem;
    // `end` is asked again and again, wherever the program is, also inside an interrupt handler: true ends the program there (`Stopped`). Always from
    // the thread that runs the console. `cut` is for the graphics chip in the middle of a long drawing: true, and nothing more is drawn. The chip
    // may have a thread of its own (Threads), so `cut` may only look at what several threads may look at, and never wait. nullptr: it draws to the end.
    void Ask(bool (*end)(const void* user), bool (*cut)(const void* user), const void* user) { ask_ = end, ask_user_ = user, hw_.chip.stop = cut, hw_.chip.stop_user = user; }
    bool Stopped() const { return stopped_; }
    // For tests. AskAnew: registers that are read again and again are worked out every time (the result must be the same). `collect`: `missed` and
    // `vu_started` are filled; they grow with the program, so whoever only plays one switches it off.
    void AskAnew(bool on) { hw_.ask_anew = on; }
    void Threads(int helpers) { gs::Share(hw_.chip, helpers > 1 ? helpers - 1 : helpers, helpers > 1); } // the graphics chip gets so many threads more; what comes out is the same
    bool collect = true;
    FoundCode* found = nullptr; // where the interpreter begins is noted there, with the code
    uint64_t interpreted = 0, instructions = 0;
    std::map<uint32_t, uint64_t> missed; // where the interpreter had to start, and how often

private:
    struct Context // what a thread switch exchanges
    {
        ee::Reg r[32], hi, lo;
        uint32_t sa, f[32], acc, fcr31, pc;
        bool acc_over;
    };
    enum Status { RUN = 1, READY = 2, WAIT = 4, SUSPEND = 8, DORMANT = 16 };
    struct Thread
    {
        uint32_t status = 0, func = 0, stack = 0, stack_size = 0, gp = 0, attr = 0, option = 0;
        int32_t priority = 0, initial_priority = 0, wakeups = 0;
        uint32_t wait_type = 0, wait_id = 0; // 1 asleep, 2 a semaphore
        Context context{};
    };
    struct Semaphore
    {
        int32_t count, max, init;
        uint32_t attr, option;
        std::deque<uint32_t> waiting;
    };
    struct Handler
    {
        uint32_t id, cause, func, arg;
        bool dma, off;
    };
    struct Alarm
    {
        uint32_t id, lines, func, arg, gp;
        int64_t due;
    };

    static void Unbuilt(vu::Machine& m, uint32_t start);
    static void Jumped(vu::Machine& m, uint32_t start, uint32_t to);
    static void Trapped(ee::State& s, ee::Trap what, uint32_t word);
    static void ReadHardware(void* user, uint32_t address, void* out, uint32_t size);
    static void WriteHardware(void* user, uint32_t address, const void* in, uint32_t size);
    static void CatchUp(void* user) { hw::Run(((System*)user)->hw_, ((System*)user)->s_.cycles); }
    bool Answer(); // calls the program's handlers for interrupts that wait, and for alarms that are due; false when there are none
    int64_t NextAlarm() const;
    // Status says so too: a library function that may not be called from a handler looks there (its bit IE), and does nothing then.
    void InInterrupt(bool yes) { in_interrupt_ = yes, s_.cop0[ee::COP0_STATUS] = (s_.cop0[ee::COP0_STATUS] & ~ee::STATUS_IE) | (yes ? 0 : ee::STATUS_IE); }
    void CallHandlers(bool dma, uint32_t cause);
    void Syscall(int32_t number);
    void Fail(const std::string& why);
    void Loop(uint32_t end_pc, uint64_t until = ~0ull); // `until`: leaves when so many half pictures have begun
    void Idle();                 // no thread can run: time passes until something wakes one
    uint32_t CallGuest(uint32_t func, uint32_t a0, uint32_t a1, uint32_t a2 = 0);
    Context Save() const;
    void Restore(const Context& c);
    void MakeReady(uint32_t id);
    void Leave(uint32_t status); // the running thread stops being the running one
    void Schedule();             // the first thread of the best priority runs
    void Signal(uint32_t id);
    int32_t StartThread(uint32_t id, uint32_t arg);
    int32_t EndThread(uint32_t id);
    int32_t Wakeup(uint32_t id);
    // The I/O processor's side
    uint8_t* Place(uint32_t address, uint32_t size); // so many bytes of memory from there on, or nullptr
    void HalfPictures();
    void SifTransfer(uint32_t list, uint32_t count);
    void Interrupts(); // hands waiting commands to the program's handler

    uint32_t U32(uint32_t address) { return ee::Load<uint32_t>(s_, address); }
    void Put32(uint32_t address, uint32_t v) { ee::Store<uint32_t>(s_, address, v); }
    uint32_t Arg(int n) const { return s_.r[4 + n].w[0]; }

    ee::State s_{};
    std::vector<uint8_t> ram_, scratch_, hardware_, vu_memory_;
    vu::Machine vu_[2];
    hw::Machine hw_;
    bool (*ask_)(const void* user) = nullptr;
    const void* ask_user_ = nullptr;
    int64_t max_ = INT64_MAX, idle_from_ = 0;
    int calls_ = 0; // of the program's code from here that are under way, one inside the other
    bool done_ = false, stopped_ = false, in_interrupt_ = false;
    std::vector<Thread> threads_; // by id; 0 unused
    std::vector<Semaphore> semas_;
    std::map<int32_t, std::deque<uint32_t>> ready_;
    uint32_t current_ = 0, heap_end_ = 0, settings_ = 0;
    uint8_t new_code_ = 0; // how often the program has said that there is new code (for `found`)
    std::vector<Handler> handlers_; // in the order they are called
    std::vector<Alarm> alarms_;
    uint32_t handler_id_ = 0, alarm_id_ = 0;
    uint32_t vsync_flag_[2]{}; // where the next pause between two pictures is noted: a one, and CSR (0: nowhere)
    uint8_t settings2_[128]{};
    std::map<uint32_t, uint32_t> sif_regs_;
    uint64_t pictures_ = 0; // half pictures the I/O processor's side has been told of
};
} // namespace ps2
