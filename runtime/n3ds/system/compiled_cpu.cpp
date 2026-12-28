// SPDX-License-Identifier: GPL-3.0-or-later
// The way the interpreter is asked and the time is counted follow Azahar's own cores: src/core/arm/fastinterp/
// fastinterp.cpp and handlers/arm_misc.inc (Swi), 47578f8.
#include "n3ds/system/compiled_cpu.h"

#include <algorithm>

#include "common/assert.h"
#include "core/arm/fastinterp/fastinterp.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "core/hle/kernel/svc.h"
#include "core/memory.h"

namespace n3ds
{
namespace
{
constexpr uint32_t kThumb = 1u << 5;            // CPSR's T bit
constexpr uint32_t kNowhere = 0xFFFFFFF0;       // no program has code there: Arm11_Run never "arrives"
struct NotCompiled {};                          // thrown by Undefined, caught by RunCompiled
}   // namespace

CompiledCpu::CompiledCpu(Core::System& system, Memory::MemorySystem& memory, uint32_t id, std::shared_ptr<Core::Timing::Timer> timer,
                         const ArmCode& code)
    : ARM_Interface(id, timer), m_memory(memory), m_code(code),
      m_interpreter(std::make_unique<Core::FastInterp::ARM_FastInterp>(system, memory, id, timer)),
      m_calls(std::make_unique<Kernel::SVCContext>(system))
{
    m_state.code = &m_code;
    m_state.host = this;
    m_interpreter->SetStopCheck(
        [](void* who, u32 pc)
        {
            CompiledCpu& me = *static_cast<CompiledCpu*>(who);
            if (!me.m_first) return me.HasCode(pc);
            me.m_first = false;
            return false;
        },
        this);
}
CompiledCpu::~CompiledCpu() = default;

// ---- running ----
void CompiledCpu::Run()
{
    m_halted = false;
    while (!m_halted && timer->GetDowncount() > 0)
    {
        if (m_handOverEvery && ++m_rounds % m_handOverEvery == 0) m_first = true;
        if (!m_first && HasCode(m_state.r[15])) RunCompiled();
        else RunInterpreter();
    }
}

void CompiledCpu::Step()
{
    Interpret(true);
    m_interpreter->Step();
    Interpret(false);
}

void CompiledCpu::RunCompiled()
{
    m_state.leave = 0;
    m_given = m_state.ticks = 0;
    Refill();
    try
    {
        Arm11_Run(m_state, kNowhere);
        if (!m_state.leave) m_missed.insert(m_state.r[15]);     // (it went there by itself, and nothing is compiled there)
    }
    catch (const NotCompiled&)
    {
        m_first = true;
    }
    PayTime();
}

void CompiledCpu::RunInterpreter()
{
    const s64 before = timer->GetDowncount();
    m_counts.handedOver++;
    Interpret(true);
    m_interpreter->Run();
    Interpret(false);
    m_first = false;
    m_counts.interpreted += static_cast<uint64_t>(std::max<s64>(before - timer->GetDowncount(), 0));
}

void CompiledCpu::Interpret(bool begin)
{
    ThreadContext registers;
    if (begin)
    {
        SaveContext(registers);
        m_interpreter->LoadContext(registers);
        m_interpreter->SetCP15Register(CP15_THREAD_UPRW, m_state.threadLocalUser);
        m_interpreter->SetCP15Register(CP15_THREAD_URO, m_state.threadLocal);
        GiveReservation();
        m_interpreting = true;
    }
    else
    {
        m_state.threadLocalUser = m_interpreter->GetCP15Register(CP15_THREAD_UPRW);
        m_state.threadLocal = m_interpreter->GetCP15Register(CP15_THREAD_URO);
        m_interpreter->SaveContext(registers);
        m_interpreting = false;
        LoadContext(registers);
        TakeReservation();
    }
}

// The LDREX reservation goes along with the thread's registers, so an LDREX ... STREX with a hand-over inside it still
// succeeds (clearing it here made such a loop retry for ever). Only one side holds it at a time. The interpreter's
// STREX also wants the word unchanged since the LDREX: it gets the value the word has now, which compiled code (it
// checks the address alone) can't have seen change. Thread switches still clear both (ClearExclusiveState).
void CompiledCpu::GiveReservation()
{
    Core::FastInterp::ARM_FastInterp::Reservation r{};
    if (m_state.exclusive)
    {
        const uint32_t a = m_state.exclusiveAddress;
        const uint32_t n = m_state.exclusiveBytes;
        r.addr = a;
        r.size = (u8)n;
        r.value = n == 1 ? m_memory.Read8(a) : n == 2 ? m_memory.Read16(a) : n == 4 ? m_memory.Read32(a) : m_memory.Read64(a);
        r.valid = true;
    }
    m_interpreter->SetExclusive(r);
    m_state.CancelExclusive();
}
void CompiledCpu::TakeReservation()
{
    const auto r = m_interpreter->GetExclusive();
    m_state.exclusive = r.valid;
    m_state.exclusiveAddress = r.addr;
    m_state.exclusiveBytes = r.size;
    m_interpreter->ClearExclusiveState();
}

void CompiledCpu::PayTime()
{
    const int64_t used = (int64_t)m_given - m_state.ticks;
    m_given = m_state.ticks;
    if (used <= 0) return;
    m_counts.compiled += (uint64_t)used;
    timer->AddTicks((u64)used);
}

void CompiledCpu::Refill()
{
    const s64 left = timer->GetDowncount();
    if (m_halted || left <= 0) m_state.leave = 1;
    m_given = m_state.ticks = (int32_t)std::clamp<s64>(left, 0, 1 << 30);
}

void CompiledCpu::TimeUp(Arm11State&)
{
    PayTime();
    Refill();
}

void CompiledCpu::SystemCall(Arm11State&, uint32_t number)
{
    PayTime();
    // ARM's SVC carries 24 bits, Thumb's 8; the console's kernel (and Azahar's interpreter, handle_Swi) reads only the
    // low byte, and Azahar refuses numbers from 180 up: `svc 0x010028` is GetSystemTick
    m_calls->CallSVC(number & 0xFF);    // may load another thread's registers (LoadContext sets leave)
    Refill();
}

uint32_t CompiledCpu::Load(Arm11State&, uint32_t address, uint32_t bytes)
{
    return bytes == 1 ? m_memory.Read8(address) : bytes == 2 ? m_memory.Read16(address) : m_memory.Read32(address);
}
void CompiledCpu::Store(Arm11State&, uint32_t address, uint32_t bytes, uint32_t value)
{
    if (bytes == 1) m_memory.Write8(address, (u8)value);
    else if (bytes == 2) m_memory.Write16(address, (u16)value);
    else m_memory.Write32(address, value);
}

// The interpreter knows a few instructions the recompiler refuses, and says it in Azahar's way if not
void CompiledCpu::Undefined(Arm11State& cpu, uint32_t instruction, uint32_t address)
{
    ASSERT_MSG(address != 0, "vector instruction {:08X} isn't known", instruction);
    cpu.r[15] = address | (cpu.r[15] & 1u);
    throw NotCompiled{};
}

// ---- what the kernel asks ----
void CompiledCpu::PrepareReschedule()
{
    m_halted = true;
    m_interpreter->PrepareReschedule();
}
void CompiledCpu::ClearInstructionCache() { m_interpreter->ClearInstructionCache(); }
void CompiledCpu::InvalidateCacheRange(u32 start, std::size_t length) { m_interpreter->InvalidateCacheRange(start, length); }
void CompiledCpu::ClearExclusiveState()
{
    m_state.CancelExclusive();
    m_interpreter->ClearExclusiveState();
}
void CompiledCpu::SetPageTable(const std::shared_ptr<Memory::PageTable>& table)
{
    if (m_table == table) return;
    m_table = table;
    // The first address space is the program's own: the console's system is Azahar's, not a program
    if (table && !m_programTable) m_programTable = table;
    m_compiledHere = table && table == m_programTable;
    m_state.readPages = m_state.writePages = table ? table->GetPointerArray().data() : nullptr;
    m_interpreter->SetPageTable(table);
    m_state.leave = 1;
}

void CompiledCpu::SaveContext(ThreadContext& to)
{
    if (m_interpreting) return m_interpreter->SaveContext(to);
    std::copy_n(m_state.r, 15, to.cpu_registers.begin());
    to.cpu_registers[15] = m_state.r[15] & ~1u;
    to.cpsr = GetCPSR();
    std::copy_n(m_state.s, 64, to.fpu_registers.begin());
    to.fpscr = m_state.fpscr;
    to.fpexc = m_fpexc;
}
void CompiledCpu::LoadContext(const ThreadContext& from)
{
    if (m_interpreting) return m_interpreter->LoadContext(from);
    std::copy_n(from.cpu_registers.begin(), 16, m_state.r);
    m_state.r[15] &= ~1u;
    SetCPSR(from.cpsr);
    std::copy_n(from.fpu_registers.begin(), 64, m_state.s);
    m_state.fpscr = from.fpscr;
    m_fpexc = from.fpexc;
    m_state.leave = 1;
}

void CompiledCpu::SetPC(u32 address)
{
    if (m_interpreting) return m_interpreter->SetPC(address);
    m_state.r[15] = address;
    m_state.leave = 1;
}
u32 CompiledCpu::GetPC() const { return m_interpreting ? m_interpreter->GetPC() : m_state.r[15] & ~1u; }
u32 CompiledCpu::GetReg(int index) const
{
    if (m_interpreting) return m_interpreter->GetReg(index);
    return index == 15 ? m_state.r[15] & ~1u : m_state.r[index];
}
void CompiledCpu::SetReg(int index, u32 value)
{
    if (m_interpreting) m_interpreter->SetReg(index, value);
    else if (index == 15) SetPC(value | (m_state.r[15] & 1u));
    else m_state.r[index] = value;
}
u32 CompiledCpu::GetVFPReg(int index) const { return m_interpreting ? m_interpreter->GetVFPReg(index) : m_state.s[index]; }
void CompiledCpu::SetVFPReg(int index, u32 value)
{
    if (m_interpreting) m_interpreter->SetVFPReg(index, value);
    else m_state.s[index] = value;
}
u32 CompiledCpu::GetVFPSystemReg(VFPSystemRegister reg) const
{
    if (m_interpreting) return m_interpreter->GetVFPSystemReg(reg);
    return reg == VFP_FPSCR ? m_state.fpscr : reg == VFP_FPEXC ? m_fpexc : 0;
}
void CompiledCpu::SetVFPSystemReg(VFPSystemRegister reg, u32 value)
{
    if (m_interpreting) m_interpreter->SetVFPSystemReg(reg, value);
    else if (reg == VFP_FPSCR) m_state.fpscr = value;
    else if (reg == VFP_FPEXC) m_fpexc = value;
}
u32 CompiledCpu::GetCPSR() const
{
    if (m_interpreting) return m_interpreter->GetCPSR();
    return arm_cpsr_word(&m_state) | (m_state.r[15] & 1u ? kThumb : 0);
}
void CompiledCpu::SetCPSR(u32 cpsr)
{
    if (m_interpreting) return m_interpreter->SetCPSR(cpsr);
    arm_set_cpsr_word(&m_state, cpsr, 0xFFFFFFFF);
    m_state.r[15] = (m_state.r[15] & ~1u) | (cpsr & kThumb ? 1u : 0u);
}
u32 CompiledCpu::GetCP15Register(CP15Register reg) const
{
    if (m_interpreting) return m_interpreter->GetCP15Register(reg);
    return reg == CP15_THREAD_UPRW ? m_state.threadLocalUser : reg == CP15_THREAD_URO ? m_state.threadLocal : 0;
}
void CompiledCpu::SetCP15Register(CP15Register reg, u32 value)
{
    if (m_interpreting) m_interpreter->SetCP15Register(reg, value);
    else if (reg == CP15_THREAD_UPRW) m_state.threadLocalUser = value;
    else if (reg == CP15_THREAD_URO) m_state.threadLocal = value;
}
}   // namespace n3ds
