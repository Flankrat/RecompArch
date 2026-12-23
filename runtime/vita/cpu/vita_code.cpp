// SPDX-License-Identifier: GPL-3.0-or-later
#include "vita_code.h"

namespace vita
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
}   // namespace

namespace code
{
void SystemFunction(ArmCtx* c, uint32_t number)
{
    const HostRounding usual(c);
    Cpu(c).host->SystemFunction(Cpu(c), number);
}
void Undefined(ArmCtx* c, uint32_t instruction, uint32_t address)
{
    arm::vfp::LeaveHostFpu();
    Cpu(c).host->Undefined(Cpu(c), instruction, address);
}
}   // namespace code

bool Vita_Run(VitaCpu& cpu, uint32_t stop)
{
    arm::vfp::SetHostFpu(cpu.fpscr);
    const bool arrived = arm_run(&cpu, stop);
    arm::vfp::LeaveHostFpu();
    return arrived;
}
void Vita_Prepare(ArmCode& code) { code.tick = TimeUp; }
}   // namespace vita
