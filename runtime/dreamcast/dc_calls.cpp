// SPDX-License-Identifier: GPL-3.0-or-later
// dc_calls.cpp: see dc_calls.h
#include "dreamcast/dc_calls.h"

#include <algorithm>

DcCalls::DcCalls(DcMachine& machine) : m_(machine), host_(machine.BiosHost())
{
    m_.restore_entries = [this] { DcBiosStart_Entries(&host_); };
    m_.bios_call = [this](int call, DcBiosRegs& regs) {
        if (!system_ || !disc_) regs.r[0] = ~0u;    // not started yet
        else if (call == DC_CALL_DISC) DcBiosDisc_Call(disc_, &host_, &regs);
        else DcBiosSystem_Call(system_, &host_, call, &regs);
    };
}
DcCalls::~DcCalls()
{
    m_.restore_entries = nullptr, m_.bios_call = nullptr;
    DcBiosSystem_Free(system_);
    DcBiosDisc_Free(disc_);
}

int DcCalls::Start(const DcBiosProgram* program)
{
    DcBiosSystem_Free(system_);
    DcBiosDisc_Free(disc_);
    system_ = DcBiosSystem_New();
    disc_ = DcBiosDisc_New();
    m_.Reset();
    std::fill(m_.ram_.begin(), m_.ram_.end(), uint8_t(0));
    DcBiosRegs regs{};
    const int why = DcBiosStart_Run(&host_, program, &regs);
    m_.PrepareBios();                               // (after the program: this has recompiled pieces looked at again)
    m_.stopped = why != DC_START_OK;
    if (m_.stopped) return why;
    // What the console's own start-up sound leaves in the sound chip: timer A counts and asks its processor for a fast interrupt of
    // level 2. KallistiOS's sound driver relied on that until June 2026 (its commit 8690c6dd, which sets the same itself, says so):
    // without it the driver waits for its clock for ever, and every program built before then is silent.
    constexpr uint32_t SOUND = 0xA0700000;
    m_.Write(SOUND + 0x28A8, 0x18, 4), m_.Write(SOUND + 0x28AC, 0x50, 4), m_.Write(SOUND + 0x28B0, 0x08, 4);
    m_.Write(SOUND + 0x2890, 0xF6, 4), m_.Write(SOUND + 0x289C, 0x40, 4);
    // The other register bank is empty after Reset(), so there is nothing to swap; the PC's rounding follows in Run()
    std::copy(regs.r, regs.r + 16, m_.cpu.r);
    m_.cpu.sr = regs.sr & SH4_SR_MASK, m_.cpu.t = regs.sr & 1;
    m_.cpu.pr = regs.pr, m_.cpu.pc = regs.pc, m_.cpu.vbr = regs.vbr, m_.cpu.fpscr = regs.fpscr;
    return why;
}
