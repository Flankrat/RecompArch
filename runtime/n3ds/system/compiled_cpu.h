// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A 3DS processor core for the console's system (Azahar's kernel and services, our clean copy of them:
// recomparch-azahar) that runs a program's compiled code, and Azahar's interpreter where there is none.
//
// Who holds the registers: m_state, or the interpreter while it runs. The kernel asks and changes them at any
// system call through the functions below, so they look at whoever runs now.
//
// How a thread switch works: a compiled function keeps nothing of the guest's on the host's stack
// (arm/arm_functions.h). The kernel therefore just puts another thread's registers into m_state, and the
// compiled functions return one after the other (ArmCtx::leave) until Run() starts again where the new
// thread is: behind a system call, or at the top of a loop. Compiled code has entries there.
#include <cstdint>
#include <memory>
#include <set>

#include "core/arm/arm_interface.h"
#include "n3ds/cpu/n3ds_code.h"

namespace Core
{
class System;
namespace FastInterp
{
class ARM_FastInterp;
}
}
namespace Kernel
{
class SVCContext;
}
namespace Memory
{
class MemorySystem;
}

namespace n3ds
{
// What ran how: for the report that says how native a game is
struct CompiledCpuCounts
{
    uint64_t compiled = 0;      // instructions
    uint64_t interpreted = 0;   // as the timer counts them (some instructions count for more than one)
    uint64_t handedOver = 0;    // times the interpreter was started
};

class CompiledCpu final : public Core::ARM_Interface, private Arm11Host
{
public:
    // code: the program's compiled functions (Arm11_Prepare and Add done). Must outlive the core
    CompiledCpu(Core::System& system, Memory::MemorySystem& memory, uint32_t id, std::shared_ptr<Core::Timing::Timer> timer, const ArmCode& code);
    ~CompiledCpu() override;

    const CompiledCpuCounts& Counts() const { return m_counts; }
    // Addresses the program jumped or called to that aren't compiled (bit 0: Thumb), for the next build
    // (recompile.py --missed)
    const std::set<uint32_t>& Missed() const { return m_missed; }
    // Test aid: every n-th round of Run() begins with one interpreted block even where code is compiled (0: never),
    // so the hand-over to the interpreter and back runs often, also inside LDREX ... STREX loops
    void SetHandOverEvery(uint32_t n) { m_handOverEvery = n; }

    void Run() override;
    void Step() override;
    void ClearInstructionCache() override;
    void InvalidateCacheRange(u32 start, std::size_t length) override;
    void ClearExclusiveState() override;
    void SetPageTable(const std::shared_ptr<Memory::PageTable>& table) override;
    void SetPC(u32 address) override;
    u32 GetPC() const override;
    u32 GetReg(int index) const override;
    void SetReg(int index, u32 value) override;
    u32 GetVFPReg(int index) const override;
    void SetVFPReg(int index, u32 value) override;
    u32 GetVFPSystemReg(VFPSystemRegister reg) const override;
    void SetVFPSystemReg(VFPSystemRegister reg, u32 value) override;
    u32 GetCPSR() const override;
    void SetCPSR(u32 cpsr) override;
    u32 GetCP15Register(CP15Register reg) const override;
    void SetCP15Register(CP15Register reg, u32 value) override;
    void SaveContext(ThreadContext& to) override;
    void LoadContext(const ThreadContext& from) override;
    void PrepareReschedule() override;
    bool HasSingleInstructionBreakAccuracy() override { return false; }

protected:
    std::shared_ptr<Memory::PageTable> GetPageTable() const override { return m_table; }

private:
    void SystemCall(Arm11State& cpu, uint32_t number) override;
    void TimeUp(Arm11State& cpu) override;
    uint32_t Load(Arm11State& cpu, uint32_t address, uint32_t bytes) override;
    void Store(Arm11State& cpu, uint32_t address, uint32_t bytes, uint32_t value) override;
    [[noreturn]] void Undefined(Arm11State& cpu, uint32_t instruction, uint32_t address) override;

    bool HasCode(uint32_t address) const { return m_compiledHere && m_code.Find(address); }
    void RunCompiled();
    void RunInterpreter();
    void PayTime();     // tells the timer what was run since the last time
    void Refill();      // new time from the timer, or everybody leaves
    void Interpret(bool begin);     // hands the registers to the interpreter, or takes them back
    void GiveReservation();         // the LDREX reservation goes to the interpreter with the registers
    void TakeReservation();         // and comes back from it

    Memory::MemorySystem& m_memory;
    const ArmCode& m_code;
    Arm11State m_state;
    uint32_t m_fpexc = 0;
    int32_t m_given = 0;            // m_state.ticks at the last PayTime
    bool m_halted = false;          // the kernel wants to choose a thread
    bool m_interpreting = false;    // the interpreter holds the registers
    bool m_first = false;           // it must run one block even if there is code for it
    bool m_compiledHere = false;    // the address space that is in place is the program's
    uint32_t m_handOverEvery = 0;   // SetHandOverEvery
    uint32_t m_rounds = 0;          // rounds of Run(), for it
    std::shared_ptr<Memory::PageTable> m_table, m_programTable;
    std::unique_ptr<Core::FastInterp::ARM_FastInterp> m_interpreter;
    std::unique_ptr<Kernel::SVCContext> m_calls;
    CompiledCpuCounts m_counts;
    std::set<uint32_t> m_missed;
};
}   // namespace n3ds
