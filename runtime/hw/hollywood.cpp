// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Hollywood's registers the PPC sees at 0xCD000000: the IPC mailbox and control register to the
// Starlet (IOS), the Broadway/Starlet interrupt flags and masks, GPIO and the resets register.
// Ported from Dolphin's Core/HW/WII_IPC.cpp (GPL-2.0-or-later). Modified for RecompArch:
// switch-style HLW_Read32/HLW_Write32 entry points instead of MMIO tables, the guest-timebase
// scheduler instead of CoreTiming, interrupts updated at once on PPC writes, the PPC flag and
// mask registers readable, a Starlet timer at 0x10, a mask write with the Broadway bit resetting
// only the IPC state, and GPIO and the resets register stored without owner masks, eject or
// drive reset.
#include "hw.h"
#include "../cpu/cpu.h"
#include "../ios/ios.h"
#include "../kernel/scheduler.h"
#include "../log.h"

#include <cstdlib>

namespace
{
// PPC interrupt flag bits
constexpr uint32_t kIrqBroadway = 1u << 30;   // the IPC interrupt for the PPC
constexpr uint32_t kIrqStarlet = 1u << 31;    // the IPC interrupt for the Starlet

constexpr uint32_t kGpioSlotIn = 1u << 7;     // a disc is in the drive

// The IPC control register's bits, and how the PPC sees them
struct CtrlRegister
{
    bool X1 = false, X2 = false, Y1 = false, Y2 = false;
    bool IX1 = false, IX2 = false, IY1 = false, IY2 = false;

    uint32_t ppc() const
    {
        return (X1 ? 1u : 0u) | (Y2 ? 2u : 0u) | (Y1 ? 4u : 0u) | (X2 ? 8u : 0u) | (IY1 ? 16u : 0u) | (IY2 ? 32u : 0u);
    }
    // a PPC write: X1, X2, IY1 and IY2 take the value; a 1 on Y1 or Y2 acknowledges (clears) it
    void ppc(uint32_t v)
    {
        X1 = v & 1;
        X2 = (v >> 3) & 1;
        IY1 = (v >> 4) & 1;
        IY2 = (v >> 5) & 1;
        if (v & 4) Y1 = false;
        if (v & 2) Y2 = false;
    }
};

// (the state's names are Dolphin's WiiIPC members, with s_ for m_)
CtrlRegister s_ctrl;
uint32_t s_ppc_msg = 0, s_arm_msg = 0;
uint32_t s_ppc_irq_flags = 0, s_ppc_irq_masks = 0;
uint32_t s_arm_irq_flags = 0, s_arm_irq_masks = 0;
uint32_t s_gpio_out = 0, s_gpio_dir = 0;
uint32_t s_resets = 0xFFFFFFFF;   // a clear bit holds a device in reset: all running
int s_event_type_update_interrupts = -1;

// The PPC message trace (test aid RECOMP_IOS_TRACE), looked up at the first PPC message write
// and kept from then on: Android's start-up code sets RECOMP_* variables from a system property
// after the library has loaded, so a lookup at load time would never see it there
bool IosTraceOn()
{
    static const bool on = getenv("RECOMP_IOS_TRACE") != nullptr;
    return on;
}

// the Y and X bits with their enables raise the Broadway and Starlet flags; the PPC's line is
// any flag that is unmasked
void UpdateInterrupts()
{
    if ((s_ctrl.Y1 && s_ctrl.IY1) || (s_ctrl.Y2 && s_ctrl.IY2)) s_ppc_irq_flags |= kIrqBroadway;
    if ((s_ctrl.X1 && s_ctrl.IX1) || (s_ctrl.X2 && s_ctrl.IX2)) s_ppc_irq_flags |= kIrqStarlet;
    PI_SetInterrupt(INT_CAUSE_WII_IPC, (s_ppc_irq_flags & s_ppc_irq_masks) != 0);
}
}   // namespace

uint32_t HLW_Read32(uint32_t off)
{
    switch (off)
    {
    case 0x00: return s_ppc_msg;
    case 0x04: return s_ctrl.ppc();
    case 0x08: return s_arm_msg;
    case 0x10: return (uint32_t)(Timebase_Now() * 243 / 128 / 60);   // the Starlet's timer
    case 0x30: return s_ppc_irq_flags;
    case 0x34: return s_ppc_irq_masks;
    case 0x38: return s_arm_irq_flags;
    case 0x3C: return s_arm_irq_masks;
    case 0x64: return 0xFFFFFFFF;   // AHBPROT: no access restrictions
    case 0xC0: case 0xE0: return s_gpio_out;
    case 0xC4: case 0xE4: return s_gpio_dir;
    case 0xC8: case 0xE8: return kGpioSlotIn;   // GPIO inputs: the disc is always in
    case 0x180: case 0x1CC: case 0x1D0: case 0x214: return 0;
    case 0x194: return s_resets;
    default:
        LOG_WARN("Hollywood: read of unknown register {:#x}", off);
        return 0;
    }
}

void HLW_Write32(uint32_t off, uint32_t v)
{
    switch (off)
    {
    case 0x00:
        s_ppc_msg = v;
        if (IosTraceOn()) LOG_INFO("Hollywood: PPC message {:08x}", v);
        break;
    case 0x04:
        s_ctrl.ppc(v);
        // writing Y1 or Y2 with its enable on raises the Broadway flag, even as it clears the bit
        if (((v & 4) && s_ctrl.IY1) || ((v & 2) && s_ctrl.IY2)) s_ppc_irq_flags |= kIrqBroadway;
        if (s_ctrl.X1) IOS_EnqueueRequest(s_ppc_msg);
        IOS_UpdateIPC();
        UpdateInterrupts();
        break;
    case 0x30:
        s_ppc_irq_flags &= ~v;
        IOS_UpdateIPC();
        UpdateInterrupts();
        break;
    case 0x34:
        s_ppc_irq_masks = v;
        if (v & kIrqBroadway)
        {
            // the IPC side starts over; the mask stays as written
            s_ctrl = CtrlRegister();
            s_ppc_msg = 0;
            s_arm_msg = 0;
            s_ppc_irq_flags = 0;
        }
        IOS_UpdateIPC();
        UpdateInterrupts();
        break;
    case 0x38: s_arm_irq_flags &= ~v; break;
    case 0x3C: s_arm_irq_masks = v; break;
    case 0xC0: case 0xE0: s_gpio_out = v; break;
    case 0xC4: case 0xE4: s_gpio_dir = v; break;
    case 0x194: s_resets = v; break;
    case 0x18: case 0x24: case 0x180: case 0x1CC: case 0x1D0: break;
    default:
        LOG_WARN("Hollywood: write of {:08x} to unknown register {:#x}", v, off);
        break;
    }
}

// IOS took the PPC's request: Y2, and the interrupt a little later (Dolphin's hardware figure)
void IPC_GenerateAck()
{
    s_ctrl.Y2 = true;
    Sched_ScheduleIn(s_event_type_update_interrupts, 100);
}

// IOS has a reply for the PPC at addr: Y1, and the interrupt a little later
void IPC_GenerateReply(uint32_t addr)
{
    s_arm_msg = addr;
    s_ctrl.Y1 = true;
    Sched_ScheduleIn(s_event_type_update_interrupts, 100);
}

void IPC_Init()
{
    s_event_type_update_interrupts = Sched_RegisterEvent("IPCInterrupt", [](uint64_t, int64_t) { UpdateInterrupts(); });
    s_ppc_irq_masks |= kIrqBroadway;
}

// IOS may send its next ack or reply: the PPC has taken the last one
bool IPC_IsReady()
{
    return !s_ctrl.Y1 && !s_ctrl.Y2 && !(s_ppc_irq_flags & kIrqBroadway);
}

void IPC_ClearX1()
{
    s_ctrl.X1 = false;
}

// The IPC link for the hang watchdog (kernel/crash.cpp), read from its own thread while the game
// runs: a snapshot, enough to tell an acknowledgement or reply the PPC never took from one
// that never came
std::string IPC_DebugState()
{
    return std::format("control X1 {} X2 {} Y1 {} Y2 {} IY1 {} IY2 {}; PPC message {:08x}, ARM message {:08x}; "
                       "PPC interrupt flags {:08x}, mask {:08x}",
                       (int)s_ctrl.X1, (int)s_ctrl.X2, (int)s_ctrl.Y1, (int)s_ctrl.Y2, (int)s_ctrl.IY1, (int)s_ctrl.IY2,
                       s_ppc_msg, s_arm_msg, s_ppc_irq_flags, s_ppc_irq_masks);
}
