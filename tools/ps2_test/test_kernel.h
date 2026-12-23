// SPDX-License-Identifier: GPL-3.0-or-later
//
// Just enough PlayStation 2 around the main processor to run small test programs: threads,
// semaphores, interrupts. Files, pads and memory cards are answered by runtime/ps2/iop.h. Written for the tests; the
// family's own system replacement comes in a later stage. No system files are involved.
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "ps2/ee_mips.h"
#include "ps2/hardware.h"
#include "ps2/iop.h"
#include "ps2/ps2_elf.h"
#include "ps2/vu.h"

class TestMachine
{
public:
    TestMachine();
    ~TestMachine();
    TestMachine(const TestMachine&) = delete;
    // Runs the program until it ends. False when it got stuck or did something unknown (`problem`).
    // `compiled`: the program's code as tools/ps2/ee_translate.py wrote it, or nullptr.
    bool Run(const ps2::Program& program, const MipsPiece* compiled, uint64_t max_instructions);

    // The vector units' programs, built by tools/ps2/vu_translate.py, or nullptr. `vu_started`: every program
    // that was started and isn't built: the unit, where it starts and what its memory held.
    void UseVuPrograms(const vu::Library* library) { vu_[0].library = vu_[1].library = library; }
    std::set<std::pair<std::pair<int, uint32_t>, std::vector<uint8_t>>> vu_started;
    int64_t VuPairs(bool built) const { return built ? vu_[0].pairs_built + vu_[1].pairs_built : vu_[0].pairs_stepped + vu_[1].pairs_stepped; }

    // Called whenever a picture is ready: the program shows another one than before (it wrote DISPFB1 or 2) or begins to wait for
    // the pause between two (it wrote CSR, but answered neither SIGNAL nor FINISH). These are places in the program, not times, so two runs can be compared. False ends the run.
    std::function<bool(const hw::Machine&, uint32_t which)> shown;
    const hw::Machine& Hardware() const { return hw_; }
    uint32_t Peek32(uint32_t address) { return U32(address); } // a word of the program's memory, for tests

    iop::Side io; // set its folder, cards and pads before Run
    std::string output, problem;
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
        bool dma;
    };

    static void Unbuilt(vu::Machine& m, uint32_t start);
    static void Trapped(ee::State& s, ee::Trap what, uint32_t word);
    static void ReadHardware(void* user, uint32_t address, void* out, uint32_t size);
    static void WriteHardware(void* user, uint32_t address, const void* in, uint32_t size);
    static void CatchUp(void* user) { hw::Run(((TestMachine*)user)->hw_, ((TestMachine*)user)->s_.cycles); }
    bool Answer(); // calls the program's handlers for interrupts that wait; false when there are none
    void CallHandlers(bool dma, uint32_t cause);
    void Syscall(int32_t number);
    void Fail(const std::string& why);
    void Loop(uint32_t end_pc);
    uint32_t CallGuest(uint32_t func, uint32_t a0, uint32_t a1);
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
    int64_t max_ = 0;
    bool done_ = false, in_interrupt_ = false;
    std::vector<Thread> threads_; // by id; 0 unused
    std::vector<Semaphore> semas_;
    std::map<int32_t, std::deque<uint32_t>> ready_;
    uint32_t current_ = 0, heap_end_ = 0, settings_ = 0;
    std::vector<Handler> handlers_; // in the order they are called
    uint32_t handler_id_ = 0;
    std::map<uint32_t, uint32_t> own_syscalls_, sif_regs_;
    uint64_t pictures_ = 0; // half pictures the I/O processor's side has been told of
};
