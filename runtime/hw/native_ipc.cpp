// SPDX-License-Identifier: GPL-2.0-only
// The Wii's IOS link, natively (docs/fully-native.md: the IOS / IPC layer).
//
// A Wii game talks to IOS (the disc, the NAND, the Wii Remotes' Bluetooth, the network) through
// the IPC registers at 0xCD000000: the request's address in PPCMSG, the doorbell and its
// acknowledgements in PPCCTRL, the reply in ARMMSG, the interrupt flags. The SDK's IPC library
// reads and writes them only through two accessors, IPCReadReg(reg) and IPCWriteReg(reg, value)
// (ipcMain.c: __IPCRegs[reg]), which __ios_Ipc2 calls to send a request and IPCInterruptHandler /
// IpcReplyHandler to take its reply. Brawl made about 15,000 of these register accesses a second.
//
// Natively the two accessors reach the runtime's IOS link (hw/hollywood.cpp HLW_Read32 /
// HLW_Write32) directly, with the same values and side effects (a doorbell write still starts
// the request, an acknowledgement still clears its bit). Their 4 words are the same in every Wii
// game seen (13: Brawl, Mario Kart Wii, Donkey Kong Country Returns, Super Paper Mario, ...) and
// are checked; any other code runs the game's. RECOMP_NO_NATIVE_IPC: the game's own (a test aid).
#include "hw.h"
#include "../kernel/memory.h"
#include "../game_addrs.h"
#include "../cpu/cpu.h"
#include "../log.h"

#include <cstdlib>

namespace {

// IPCReadReg: slwi r0,r3,2; lis r3,0xCD00; lwzx r3,r3,r0; blr. IPCWriteReg: the same with stwx r4
constexpr uint32_t kRead[] = { 0x5460103A, 0x3C60CD00, 0x7C63002E, 0x4E800020 };
constexpr uint32_t kWrite[] = { 0x5460103A, 0x3C60CD00, 0x7C83012E, 0x4E800020 };

// Whether the function at f is the accessor whose words are w (once, logged)
bool Known(int& state, uint32_t f, const uint32_t* w, const char* name)
{
    if (state < 0)
    {
        state = 0;
        if (f && !getenv("RECOMP_NO_NATIVE_IPC"))
        {
            state = 1;
            for (uint32_t i = 0; i < 4; i++)
                if (Read32(f + 4 * i) != w[i]) state = 0;
        }
        LOG_INFO("native IPC: {} {}", name, state ? "natively" : "stays the game's");
    }
    return state == 1;
}

} // namespace

// u32 IPCReadReg(u32 reg)
PPC_OVERRIDE(IPCReadReg)
{
    static int state = -1;
    if (!Known(state, GameAddr(GA::IPCReadReg), kRead, "IPCReadReg"))
    {
        PPC_ORIGINAL(IPCReadReg);
        return;
    }
    ctx.r[3] = HLW_Read32(((uint32_t)ctx.r[3] << 2) & 0x3FC);   // (the register's offset, as the hardware block sees it)
}

// void IPCWriteReg(u32 reg, u32 val)
PPC_OVERRIDE(IPCWriteReg)
{
    static int state = -1;
    if (!Known(state, GameAddr(GA::IPCWriteReg), kWrite, "IPCWriteReg"))
    {
        PPC_ORIGINAL(IPCWriteReg);
        return;
    }
    HLW_Write32(((uint32_t)ctx.r[3] << 2) & 0x3FC, (uint32_t)ctx.r[4]);
}
