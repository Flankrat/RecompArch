// SPDX-License-Identifier: GPL-3.0-or-later
#include "n3ds_code.h"

#include "arm11_execute.h"

namespace n3ds
{
namespace
{
// Host code expects the host's usual rounding; compiled code its thread's. Around every call out.
class HostRounding
{
public:
    explicit HostRounding(ArmCtx* c) : m_c(c) { arm::vfp::LeaveHostFpu(); }
    ~HostRounding() { arm::vfp::SetHostFpu(m_c->fpscr); }
    HostRounding(const HostRounding&) = delete;
    HostRounding& operator=(const HostRounding&) = delete;

private:
    ArmCtx* m_c;
};
void TimeUp(ArmCtx* c)
{
    const HostRounding usual(c);
    code::Cpu(c).host->TimeUp(code::Cpu(c));
}
// Arithmetic on short vectors never touches memory
class NoMemory final : public Arm11Memory
{
    uint8_t Read8(uint32_t) override { return 0; }
    uint16_t Read16(uint32_t) override { return 0; }
    uint32_t Read32(uint32_t) override { return 0; }
    void Write8(uint32_t, uint8_t) override {}
    void Write16(uint32_t, uint16_t) override {}
    void Write32(uint32_t, uint32_t) override {}
};
}   // namespace

namespace code
{
uint32_t LoadSlow(ArmCtx* c, uint32_t address, uint32_t bytes)
{
    if ((address & 0xFFF) + bytes > 0x1000)   // half on the next page: one byte at a time
    {
        uint32_t value = 0;
        for (uint32_t i = 0; i < bytes; i++) value |= (uint32_t)Load<uint8_t>(c, address + i) << (8 * i);
        return value;
    }
    const HostRounding usual(c);
    return Cpu(c).host->Load(Cpu(c), address, bytes);
}
void StoreSlow(ArmCtx* c, uint32_t address, uint32_t bytes, uint32_t value)
{
    if ((address & 0xFFF) + bytes > 0x1000)
    {
        for (uint32_t i = 0; i < bytes; i++) Store<uint8_t>(c, address + i, (uint8_t)(value >> (8 * i)));
        return;
    }
    const HostRounding usual(c);
    Cpu(c).host->Store(Cpu(c), address, bytes, value);
}
void SystemCall(ArmCtx* c, uint32_t number)
{
    const HostRounding usual(c);
    Cpu(c).host->SystemCall(Cpu(c), number);
}
void VfpVector(ArmCtx* c, uint32_t instruction)
{
    NoMemory none;
    if (Arm11_Execute(Cpu(c), none, instruction) != Arm11Result::Done) Undefined(c, instruction, 0);
}
void Undefined(ArmCtx* c, uint32_t instruction, uint32_t address)
{
    arm::vfp::LeaveHostFpu();
    Cpu(c).host->Undefined(Cpu(c), instruction, address);
}
}   // namespace code

bool Arm11_Run(Arm11State& cpu, uint32_t stop)
{
    arm::vfp::SetHostFpu(cpu.fpscr);
    const bool arrived = arm_run(&cpu, stop);
    arm::vfp::LeaveHostFpu();
    return arrived;
}
void Arm11_Prepare(ArmCode& code) { code.tick = TimeUp; }
}   // namespace n3ds
