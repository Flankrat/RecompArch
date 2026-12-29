// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modified for RecompArch: when the main processor waits for vector unit 0 follows PCSX2's
// pcsx2/VU0.cpp at commit af2896354507 (GPL-3.0+), rewritten; what the control registers keep is as
// recorded on a real PlayStation 2 (ps2autotests cpu/vu0_macro/transfer).
//
// The main processor's side of the vector units: moves, loads and stores of their registers, and the
// calculations it can order from unit 0 directly.
#include <algorithm>

#include "ee_ops.h"
#include "vu.h"

namespace ee
{
namespace
{
// The units run with the same clock as the main processor. They are only brought up to its time when
// it looks at them. Where the data units can start them too, the rest of the machine comes first.
void CatchUp(State& s, vu::Machine& m)
{
    if (s.bus.catch_up)
        s.bus.catch_up(s.bus.user);
    vu::CatchUp(m, s.cycles);
}
// Waits for a unit's program: to its end, or to the next pair that says "go on" (M bit). The main processor's
// clock goes on meanwhile. False (after a trap) when the program can't go on or never ends.
bool WaitFor(State& s, vu::Machine& m, uint32_t i, bool to_handover)
{
    if (m.running)
    {
        vu::RunToEnd(m, to_handover);
        s.cycles = std::max(s.cycles, m.cycles + m.main_ahead);
    }
    if (!m.problem || m.problem_told) // (it may have stopped earlier, while it caught up)
        return true;
    m.problem_told = true;
    s.trap(s, Trap::Unimplemented, i);
    return false;
}
bool WaitForVu0(State& s, uint32_t i, bool to_handover) { return WaitFor(s, *s.vu[0], i, to_handover); }
bool Ready(State& s, uint32_t i, bool to_handover)
{
    if (!s.vu[0])
        return s.trap(s, Trap::Unimplemented, i), false;
    // The whole machine first: VIF0 may have started a program meanwhile, which this instruction must see,
    // or stepped and compiled code read different values (how often somebody looks must make no difference).
    // A game does its sums with these instructions, one after the other: mostly there is nobody who could have done anything to the unit, and
    // then the rest of the machine isn't cut into slices of a few cycles, in which no block of a built program of unit 1 fits.
    if (s.vu[0]->running || !s.bus.vu0_alone || !s.bus.vu0_alone(s.bus.user))
        CatchUp(s, *s.vu[0]);
    return !(i & 1) || WaitForVu0(s, i, to_handover);
}
void StartUnit(State& s, vu::Machine& m, uint32_t address) { vu::StartAt(m, address, s.cycles); }
} // namespace

bool Vu1Runs(State& s)
{
    if (!s.vu[1])
        return false;
    CatchUp(s, *s.vu[1]);
    return s.vu[1]->running;
}

void op_qmfc2(State& s, uint32_t i)
{
    if (!Ready(s, i, false))
        return;
    Reg v;
    std::memcpy(&v, &s.vu[0]->vf[RD(i)], 16);
    Set128(s, RT(i), v);
}
void op_qmtc2(State& s, uint32_t i)
{
    if (Ready(s, i, true) && RD(i))
        std::memcpy(&s.vu[0]->vf[RD(i)], &s.r[RT(i)], 16);
}
void op_lqc2(State& s, uint32_t i)
{
    if (!Ready(s, 0, false))
        return;
    const Reg v = Load<Reg>(s, (s.r[RS(i)].w[0] + (uint32_t)SIMM(i)) & ~15u);
    if (RT(i))
        std::memcpy(&s.vu[0]->vf[RT(i)], &v, 16);
}
void op_sqc2(State& s, uint32_t i)
{
    if (!Ready(s, 0, false))
        return;
    Reg v;
    std::memcpy(&v, &s.vu[0]->vf[RT(i)], 16);
    Store<Reg>(s, (s.r[RS(i)].w[0] + (uint32_t)SIMM(i)) & ~15u, v);
}

void op_cfc2(State& s, uint32_t i)
{
    if (!Ready(s, i, false))
        return;
    const vu::Machine& m = *s.vu[0];
    uint32_t v = 0;
    switch (const uint32_t n = RD(i))
    {
    case vu::STATUS: v = m.status; break;
    case vu::MAC: v = m.mac; break;
    case vu::CLIP: v = m.clip; break;
    case 19: v = 0x2E30; break; // (reserved; so the console answers)
    case vu::R: v = m.r & 0x7FFFFF; break;
    case vu::I: v = m.i; break;
    case vu::Q: v = m.q; break;
    case 24: v = m.fbrst; break; // (reserved too, but keeps the bits written to it)
    case vu::TPC: v = m.pc >> 3; break;
    case vu::CMSAR0: v = m.cmsar0; break;
    case vu::VPU_STAT: CatchUp(s, *s.vu[0]), v = (uint32_t)m.running | (uint32_t)Vu1Runs(s) << 8; break;
    case vu::CMSAR1: v = m.cmsar1; break;
    default: v = n < 16 ? m.vi[n] : 0; // 28 (FBRST) reads as zero
    }
    Set32(s, RT(i), v);
}
void op_ctc2(State& s, uint32_t i)
{
    if (!Ready(s, i, true))
        return;
    vu::Machine& m = *s.vu[0];
    const uint32_t v = s.r[RT(i)].w[0];
    switch (const uint32_t n = RD(i))
    {
    case 0: break;
    case vu::STATUS: m.status = (m.status & 0x3F) | (v & 0xFC0); break;
    case vu::CLIP: m.clip = m.clip_new = v & 0xFFFFFF; break;
    case vu::R: m.r = vu::AsOneToTwo(v); break;
    case vu::I: m.i = v; break;
    case vu::Q: m.q = v; break;
    case 24: m.fbrst = v & 0x0C0C; break;
    case vu::CMSAR0: m.cmsar0 = v & 0xFFFF; break;
    case vu::FBRST: CatchUp(s, m); // force break and reset, bits 0 and 1 for unit 0, 8 and 9 for unit 1. What went wrong is over too
        for (int unit = 0; unit < 2; unit++)
            if (vu::Machine* u = s.vu[unit]; u && (v >> (unit * 8) & 3))
                u->running = false, u->ending = 0, u->branch = 0, u->problem = nullptr;
        break;
    case vu::CMSAR1:
        m.cmsar1 = v & 0xFFFF;
        if (vu::Machine* u = s.vu[1])
        {
            CatchUp(s, *u);
            if (WaitFor(s, *u, i, false)) // the console waits for the program that still runs
                StartUnit(s, *u, m.cmsar1 * 8);
        }
        break;
    default:
        if (n < 16)
            m.vi[n] = v & 0xFFFF;
    }
}

void op_vu0_macro(State& s, uint32_t i)
{
    if (!Ready(s, 0, false) || !WaitForVu0(s, i, false))
        return;
    vu::Machine& m = *s.vu[0];
    const uint32_t f = i & 63;
    if (f == 0x38) // vcallms: start a program at a fixed place
        StartUnit(s, m, (i >> 6 & 0x7FFF) * 8);
    else if (f == 0x39) // vcallmsr: at the place in CMSAR0
        StartUnit(s, m, m.cmsar0 * 8);
    else if (!vu::RunMacro(m, i))
        s.trap(s, Trap::Unimplemented, i);
}
} // namespace ee
