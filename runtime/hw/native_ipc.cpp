// SPDX-License-Identifier: GPL-2.0-or-later
// (the native layer's state about the game's code is kept per program: game_addrs.h)
#define PPC_OVERRIDE_MODE PER_PROGRAM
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
    PROGRAM_STATICS(state);   // (game_addrs.h: checked again in another program)
    if (!Known(state, GameAddr(GA::IPCReadReg), kRead, "IPCReadReg"))
    {
        PPC_ORIGINAL(IPCReadReg);
        return;
    }
    ctx.r[3] = HLW_Read32(((uint32_t)ctx.r[3] << 2) & 0x3FC);   // (the register's offset, as the hardware block sees it)
}

// ---- The IPC library's interrupt handlers (ipcMain.c / ipcclt.c): IPCInterruptHandler takes the
// IOS link's interrupt: a reply (Y2: IpcReplyHandler) and an acknowledgement (Y1: the next queued
// request sent); both acknowledge the interrupt with a store of their own to 0xCD000030, one per
// IOS reply (Brawl about 2,000 a second). Natively they run here, against the runtime's IOS link,
// with the library's own variables (the request queue, the outstanding count, the reboot
// request) and the game's own DCInvalidateRange, OSWakeupThread, context and profiling calls,
// iosFree and callbacks. One build, checked word for word (sdk_libs.py EXACT names them): Brawl's,
// Mario Kart Wii's, Black Knight's (and IpcReplyHandler also Super Paper Mario's, Zero Gravity's
// and Excite Truck's). By word index in that build:
namespace {

constexpr uint32_t kBlM = 0xFC000003;
#define W(x) { x, ~0u }
#define M(x) { x, 0xFFFF0000 }
#define B { 0x48000001, kBlM }
const uint32_t kIpcIrq[][2] = {
    W(0x9421FFF0), W(0x7C0802A6), W(0x90010014), W(0x93E1000C), W(0x7C9F2378), W(0x93C10008), W(0x7C7E1B78), W(0x38600001), B,
    W(0x70600014), W(0x28000014), W(0x40820010), W(0x7FC3F378), W(0x7FE4FB78), B, W(0x38600001), B, W(0x70600022),
    W(0x28000022), W(0x40820148), W(0x38600001), B, W(0x546006B6), W(0x38600001), W(0x60040002), B, W(0x3C004000),
    W(0x3C60CD00), W(0x90030030), M(0x83ED0000), W(0x2C1F0001), W(0x40800010), W(0x3BFF0001), M(0x93ED0000), B,
    W(0x2C1F0000), W(0x40810104), M(0x800D0000), W(0x2C000000), W(0x41820038), M(0x806D0000), W(0x38000000), W(0x90030004),
    M(0x806D0000), M(0x900D0000), W(0x3863002C), B, W(0x38600001), B, W(0x546006B6), W(0x38600001), W(0x60040008), B,
    M(0x3C800000), M(0x38640000), M(0x80840000), W(0x80030004), W(0x7C002040), W(0x4080000C), W(0x7C040050), W(0x48000010),
    W(0x7C040050), W(0x7C000034), W(0x5400D97E), W(0x2C000000), W(0x40820090), M(0x3C600000), M(0x38630000), M(0x80030000),
    W(0x5400103A), W(0x7C630214), M(0x80830000), W(0x2C040000), W(0x41820070), M(0x80040000), W(0x2C000000), W(0x41820010),
    M(0x806D0000), M(0x38030000), M(0x900D0000), W(0x3C848000), W(0x38600000), B, M(0x3CE00000), M(0x806D0000),
    M(0x38C70000), M(0x80870000), W(0x80A60008), M(0x38030000), M(0x900D0000), M(0x38840000), W(0x38050001), W(0x38600001),
    W(0x5400073E), M(0x90870000), W(0x90060008), B, W(0x546006B6), W(0x38600001), W(0x60040001), B, W(0x80010014),
    W(0x83E1000C), W(0x83C10008), W(0x7C0803A6), W(0x38210010), W(0x4E800020) };
const uint32_t kIpcReply[][2] = {
    W(0x9421FD20), W(0x7C0802A6), W(0x38600002), W(0x900102E4), W(0x93E102DC), W(0x93C102D8), W(0x7C9E2378), W(0x93A102D4),
    W(0x938102D0), B, W(0x2C030000), W(0x4182020C), W(0x3FE38000), W(0x38600001), B, W(0x546006B6), W(0x38600001),
    W(0x60040004), B, W(0x3C004000), W(0x3C60CD00), W(0x90030030), W(0x7FE3FB78), W(0x38800020), B, W(0x801F0008),
    W(0x2C000006), W(0x41820054), W(0x40800010), W(0x2C000003), W(0x41820014), W(0x48000140), W(0x2C000008), W(0x40800138),
    W(0x48000070), W(0x807F000C), W(0x2C030000), W(0x4182000C), W(0x3C038000), W(0x48000008), W(0x38000000), W(0x901F000C),
    W(0x809F0004), W(0x2C040000), W(0x4081010C), W(0x807F000C), B, W(0x48000100), W(0x807F0018), W(0x2C030000),
    W(0x4182000C), W(0x3C038000), W(0x48000008), W(0x38000000), W(0x901F0018), W(0x807F0010), W(0x809F0014), B,
    W(0x807F0018), W(0x809F001C), B, W(0x480000C8), W(0x807F0018), W(0x2C030000), W(0x4182000C), W(0x3C638000),
    W(0x48000008), W(0x38600000), W(0x907F0018), W(0x809F0010), W(0x801F0014), W(0x7C040214), W(0x54041838), B,
    W(0x3B800000), W(0x3BA00000), W(0x48000044), W(0x807F0018), W(0x7C63E82E), W(0x2C030000), W(0x4182000C), W(0x3C038000),
    W(0x48000008), W(0x38000000), W(0x807F0018), W(0x7C03E92E), W(0x807F0018), W(0x7C83EA14), W(0x7C63E82E), W(0x80840004),
    B, W(0x3B9C0001), W(0x3BBD0008), W(0x807F0010), W(0x801F0014), W(0x7C030214), W(0x7C1C0040), W(0x4180FFB0),
    M(0x800D0000), W(0x2C000000), W(0x4182002C), M(0x800D0000), W(0x7C00F840), W(0x40820020), M(0x806D0000), W(0x38000000),
    M(0x900D0000), W(0x2C030001), W(0x4080000C), W(0x38030001), M(0x900D0000), W(0x801F0020), W(0x2C000000), W(0x41820048),
    W(0x38610008), B, W(0x38610008), B, W(0x819F0020), W(0x807F0004), W(0x809F0024), W(0x7D8903A6), W(0x4E800421),
    W(0x38610008), B, W(0x7FC3F378), B, M(0x806D0000), W(0x7FE4FB78), B, W(0x4800000C), W(0x387F002C), B,
    W(0x38600001), B, W(0x546006B6), W(0x38600001), W(0x60040008), B, W(0x809F0008), W(0x7FE3FB78), B, W(0x800102E4),
    W(0x83E102DC), W(0x83C102D8), W(0x83A102D4), W(0x838102D0), W(0x7C0803A6), W(0x382102E0), W(0x4E800020) };

// The SDK's later IPCInterruptHandler (Super Paper Mario, Zero Gravity, Excite Truck): the same, but
// a request sent that was IOS_IoctlvReboot's (its +40 set) is noted as the reboot to wake (the
// reboot flag and its request: words 78-81)
const uint32_t kIpcIrq1[][2] = {
    W(0x9421FFF0), W(0x7C0802A6), W(0x90010014), W(0x93E1000C), W(0x7C9F2378), W(0x93C10008), W(0x7C7E1B78), W(0x38600001), B,
    W(0x70600014), W(0x28000014), W(0x40820010), W(0x7FC3F378), W(0x7FE4FB78), B, W(0x38600001), B, W(0x70600022),
    W(0x28000022), W(0x40820154), W(0x38600001), B, W(0x546006B6), W(0x38600001), W(0x60040002), B, W(0x3C004000),
    W(0x3C60CD00), W(0x90030030), M(0x83ED0000), W(0x2C1F0001), W(0x40800010), W(0x3BFF0001), M(0x93ED0000), B, W(0x2C1F0000),
    W(0x40810110), M(0x800D0000), W(0x2C000000), W(0x41820038), M(0x806D0000), W(0x38000000), W(0x90030004), M(0x806D0000), M(0x900D0000),
    W(0x3863002C), B, W(0x38600001), B, W(0x546006B6), W(0x38600001), W(0x60040008), B, M(0x3C800000),
    M(0x38640000), M(0x80840000), W(0x80030004), W(0x7C002040), W(0x4080000C), W(0x7C040050), W(0x48000010), W(0x7C040050), W(0x7C000034),
    W(0x5400D97E), W(0x2C000000), W(0x4082009C), M(0x3C600000), M(0x38630000), M(0x80030000), W(0x5400103A), W(0x7C630214), M(0x80830000),
    W(0x2C040000), W(0x4182007C), M(0x80040000), W(0x2C000000), W(0x4182001C), M(0x806D0000), W(0x38000001), M(0x900D0000), W(0x3803FFFF),
    M(0x908D0000), M(0x900D0000), W(0x3C848000), W(0x38600000), B, M(0x3CE00000), M(0x806D0000), M(0x38C70000), M(0x80870000),
    W(0x80A60008), M(0x38030000), M(0x900D0000), M(0x38840000), W(0x38050001), W(0x38600001), W(0x5400073E), M(0x90870000), W(0x90060008),
    B, W(0x546006B6), W(0x38600001), W(0x60040001), B, W(0x80010014), W(0x83E1000C), W(0x83C10008), W(0x7C0803A6),
    W(0x38210010), W(0x4E800020),
};
static_assert(std::size(kIpcIrq1) == 110);

// Donkey Kong Country Returns' IPCInterruptHandler: Brawl's steps (its variables at the same
// words), with the acknowledgement's two lis in the other order and a request queue of 48
// entries instead of 16 (the next index wrapped with a division by 3, words 84-99)
const uint32_t kIpcIrqQ48[][2] = {
    W(0x9421FFF0), W(0x7C0802A6), W(0x90010014), W(0x93E1000C), W(0x7C9F2378), W(0x93C10008), W(0x7C7E1B78), W(0x38600001), B,
    W(0x70600014), W(0x28000014), W(0x40820010), W(0x7FC3F378), W(0x7FE4FB78), B, W(0x38600001), B, W(0x70600022),
    W(0x28000022), W(0x4082015C), W(0x38600001), B, W(0x546006B6), W(0x38600001), W(0x60040002), B, W(0x3C60CD00),
    W(0x3C004000), W(0x90030030), M(0x83ED0000), W(0x2C1F0001), W(0x40800010), W(0x3BFF0001), M(0x93ED0000), B, W(0x2C1F0000),
    W(0x40810118), M(0x800D0000), W(0x2C000000), W(0x41820038), M(0x806D0000), W(0x38000000), W(0x90030004), M(0x806D0000), M(0x900D0000),
    W(0x3863002C), B, W(0x38600001), B, W(0x546006B6), W(0x38600001), W(0x60040008), B, M(0x3C800000),
    M(0x38640000), M(0x80840000), W(0x80030004), W(0x7C002040), W(0x4080000C), W(0x7C040050), W(0x48000010), W(0x7C040050), W(0x7C000034),
    W(0x5400D97E), W(0x2C000000), W(0x408200A4), M(0x3C600000), M(0x38630000), W(0x80030008), W(0x5400103A), W(0x7C630214), W(0x80830010),
    W(0x2C040000), W(0x41820084), W(0x80040028), W(0x2C000000), W(0x41820010), M(0x806D0000), W(0x3803FFFF), M(0x900D0000), W(0x3C848000),
    W(0x38600000), B, M(0x3D000000), W(0x3C60AAAB), M(0x38E80000), M(0x80880000), W(0x80C70008), W(0x38A3AAAB), W(0x38040001),
    M(0x806D0000), W(0x38C60001), M(0x90080000), W(0x7C853016), W(0x3803FFFF), M(0x900D0000), W(0x38600001), W(0x5484D97E), W(0x1C040030),
    W(0x7C003050), W(0x90070008), B, W(0x546006B6), W(0x38600001), W(0x60040001), B, W(0x80010014), W(0x83E1000C),
    W(0x83C10008), W(0x7C0803A6), W(0x38210010), W(0x4E800020),
};
static_assert(std::size(kIpcIrqQ48) == 112);

// Xenoblade Chronicles' IPCInterruptHandler: Brawl's steps and variables at the same words (a
// 16-entry queue, no reboot request noted when sent), with the acknowledgement's two lis in the
// other order (words 26-27, as Donkey Kong Country Returns') and the request sent at the end
// scheduled otherwise (words 83-95: the queue's absolute halves masked at 83, 85, 86, 90). It
// wasn't named before (sdk_libs.py EXACT now names it), so the IOS link's acknowledgements
// were the game's own stores to 0xCD000030 (Xenoblade "hw HLW 0 420" in a 47 s boot)
const uint32_t kIpcIrqX[][2] = {
    W(0x9421FFF0), W(0x7C0802A6), W(0x90010014), W(0x93E1000C), W(0x7C9F2378), W(0x93C10008), W(0x7C7E1B78), W(0x38600001), B,
    W(0x70600014), W(0x28000014), W(0x40820010), W(0x7FC3F378), W(0x7FE4FB78), B, W(0x38600001), B, W(0x70600022),
    W(0x28000022), W(0x40820148), W(0x38600001), B, W(0x546006B6), W(0x38600001), W(0x60040002), B, W(0x3C60CD00),
    W(0x3C004000), W(0x90030030), M(0x83ED0000), W(0x2C1F0001), W(0x40800010), W(0x3BFF0001), M(0x93ED0000), B,
    W(0x2C1F0000), W(0x40810104), M(0x800D0000), W(0x2C000000), W(0x41820038), M(0x806D0000), W(0x38000000), W(0x90030004),
    M(0x806D0000), M(0x900D0000), W(0x3863002C), B, W(0x38600001), B, W(0x546006B6), W(0x38600001), W(0x60040008), B,
    M(0x3C800000), M(0x38640000), M(0x80840000), W(0x80030004), W(0x7C002040), W(0x4080000C), W(0x7C040050), W(0x48000010),
    W(0x7C040050), W(0x7C000034), W(0x5400D97E), W(0x2C000000), W(0x40820090), M(0x3C600000), M(0x38630000), W(0x80030008),
    W(0x5400103A), W(0x7C630214), W(0x80830010), W(0x2C040000), W(0x41820070), W(0x80040028), W(0x2C000000), W(0x41820010),
    M(0x806D0000), W(0x3803FFFF), M(0x900D0000), W(0x3C848000), W(0x38600000), B, M(0x3CE00000), M(0x806D0000),
    M(0x38C70000), M(0x80870000), W(0x80A60008), W(0x3803FFFF), W(0x38640001), M(0x90670000), W(0x38850001), W(0x5484073E),
    W(0x90860008), W(0x38600001), M(0x900D0000), B, W(0x546006B6), W(0x38600001), W(0x60040001), B, W(0x80010014),
    W(0x83E1000C), W(0x83C10008), W(0x7C0803A6), W(0x38210010), W(0x4E800020),
};
static_assert(std::size(kIpcIrqX) == 107);
#undef W
#undef M
#undef B
static_assert(std::size(kIpcIrq) == 107 && std::size(kIpcReply) == 150);

bool MatchesN(uint32_t f, const uint32_t (*table)[2], size_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if ((Read32(f + 4 * i) & table[i][1]) != table[i][0]) return false;
    return true;
}

// The later SDK's IpcReplyHandler (Donkey Kong Country Returns): the same code, but the two lis
// before the acknowledgement (the register block's 0xCD00 and the value's 0x4000, words 19 and
// 20) in the other order
bool ReplyIsLaterBuild(uint32_t f)
{
    for (uint32_t i = 0; i < std::size(kIpcReply); i++)
    {
        const uint32_t j = i == 19 ? 20 : i == 20 ? 19 : i;   // (the swapped pair)
        if ((Read32(f + 4 * i) & kIpcReply[j][1]) != kIpcReply[j][0]) return false;
    }
    return true;
}

uint32_t BlAt(uint32_t f, uint32_t word)
{
    const uint32_t at = f + 4 * word, bl = Read32(at);
    return at + (uint32_t)(((int32_t)(bl << 6)) >> 6 & ~3);
}

uint32_t SdaAt(const PPCContext& ctx, uint32_t f, uint32_t word)
{
    return (uint32_t)ctx.r[13] + (uint32_t)(int16_t)(Read32(f + 4 * word) & 0xFFFF);
}

uint32_t CallGame(PPCContext& ctx, uint8_t* base, uint32_t fn, uint32_t a = 0, uint32_t b = 0)
{
    const uint32_t lr = ctx.lr;
    ctx.r[3] = a;
    ctx.r[4] = b;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, fn);
    ctx.lr = lr;
    return (uint32_t)ctx.r[3];
}

// The link's control register's command bits, the acknowledgement bits kept (IPCWriteReg(1,
// (IPCReadReg(1) & 0x30) | bits))
void Ctrl(uint32_t bits) { HLW_Write32(0x04, (HLW_Read32(0x04) & 0x30) | bits); }

struct IpcVars
{
    int irq = -1, reply = -1;
    bool irqNotesReboot = false;   // (the later build: a reboot request noted when sent)
    uint32_t queueSize = 16;       // (the request queue's entries: 48 in Donkey Kong Country Returns')
    // IPCInterruptHandler
    uint32_t replyFn = 0, count = 0, profAck = 0, reboot = 0, rebootReq = 0, wakeupI = 0, queue = 0;
    // IpcReplyHandler
    uint32_t dcInv = 0, rebootR = 0, rebootWant = 0, countR = 0, clear = 0, set = 0, hid = 0, iosFree = 0, wakeupR = 0, profReply = 0;
} s_ipc;

} // namespace

// void IPCInterruptHandler(__OSInterrupt interrupt, OSContext* context)
PPC_OVERRIDE(IPCInterruptHandler)
{
    IpcVars& v = s_ipc;
    if (v.irq < 0)
    {
        const uint32_t f = GameAddr(GA::IPCInterruptHandler);
        const bool on = f && !getenv("RECOMP_NO_NATIVE_IPC");
        v.irq = on && MatchesN(f, kIpcIrq, std::size(kIpcIrq));
        if (on && !v.irq && MatchesN(f, kIpcIrq1, std::size(kIpcIrq1))) v.irq = 1, v.irqNotesReboot = true;
        if (on && !v.irq && MatchesN(f, kIpcIrqQ48, std::size(kIpcIrqQ48))) v.irq = 1, v.queueSize = 48;
        if (on && !v.irq && MatchesN(f, kIpcIrqX, std::size(kIpcIrqX))) v.irq = 1;   // (Xenoblade's: Brawl's steps)
        if (v.irq)
        {
            v.replyFn = BlAt(f, 14);
            v.count = SdaAt(ctx, f, 29);
            v.profAck = BlAt(f, 34);
            v.reboot = SdaAt(ctx, f, 37);
            v.rebootReq = SdaAt(ctx, f, 40);
            v.wakeupI = BlAt(f, 46);
            v.queue = (Read32(f + 4 * 53) << 16) + (uint32_t)(int16_t)(Read32(f + 4 * 54) & 0xFFFF);
        }
        LOG_INFO("native IPC: IPCInterruptHandler {}", v.irq ? "natively" : "stays the game's");
    }
    if (!v.irq)
    {
        PPC_ORIGINAL(IPCInterruptHandler);
        return;
    }
    const uint32_t interrupt = (uint32_t)ctx.r[3], context = (uint32_t)ctx.r[4];
    const uint32_t sp = (uint32_t)ctx.r[1], frame = sp - 16;
    Write32(frame, sp);
    ctx.r[1] = frame;
    if ((HLW_Read32(0x04) & 0x14) == 0x14) CallGame(ctx, base, v.replyFn, interrupt, context);   // a reply (Y2)
    if ((HLW_Read32(0x04) & 0x22) == 0x22)   // the request taken (Y1): the next queued one sent
    {
        Ctrl(2);
        HLW_Write32(0x30, 0x40000000);   // (the interrupt acknowledged)
        int32_t n = (int32_t)Read32(v.count);
        if (n < 1)
        {
            n++;
            Write32(v.count, (uint32_t)n);
            CallGame(ctx, base, v.profAck);
        }
        if (n > 0)
        {
            bool go = true;
            if (Read32(v.reboot))   // (IOS_IoctlvReboot's request answered: its thread woken)
            {
                Write32(Read32(v.rebootReq) + 4, 0);
                Write32(v.reboot, 0);
                CallGame(ctx, base, v.wakeupI, Read32(v.rebootReq) + 44);
                Ctrl(8);
            }
            const uint32_t q = v.queue, sent = Read32(q), queued = Read32(q + 4);
            const uint32_t idle = queued >= sent ? (queued == sent) : queued - sent;
            uint32_t req = 0;
            if (idle) go = false;
            else if (!(req = Read32(q + 16 + 4 * Read32(q + 8))))
                go = false;
            if (go)
            {
                if (Read32(req + 40))
                {
                    if (v.irqNotesReboot)   // (the later build: this is the reboot, to wake on its answer)
                    {
                        Write32(v.reboot, 1);
                        Write32(v.rebootReq, req);
                    }
                    Write32(v.count, Read32(v.count) - 1);
                }
                HLW_Write32(0x00, req + 0x80000000);   // (its physical address)
                Write32(v.count, Read32(v.count) - 1);
                Write32(q, Read32(q) + 1);
                Write32(q + 8, (Read32(q + 8) + 1) % v.queueSize);
                Ctrl(1);   // X1: send
            }
        }
    }
    ctx.r[1] = sp;
}

// static void IpcReplyHandler(__OSInterrupt interrupt, OSContext* context)
PPC_OVERRIDE(IpcReplyHandler)
{
    IpcVars& v = s_ipc;
    if (v.reply < 0)
    {
        const uint32_t f = GameAddr(GA::IpcReplyHandler);
        v.reply = f && !getenv("RECOMP_NO_NATIVE_IPC") &&
                  (MatchesN(f, kIpcReply, std::size(kIpcReply)) || ReplyIsLaterBuild(f));
        if (v.reply)
        {
            v.dcInv = BlAt(f, 24);
            v.rebootR = SdaAt(ctx, f, 98);
            v.rebootWant = SdaAt(ctx, f, 101);
            v.countR = SdaAt(ctx, f, 104);
            v.clear = BlAt(f, 115);
            v.set = BlAt(f, 117);
            v.hid = SdaAt(ctx, f, 127);
            v.iosFree = BlAt(f, 129);
            v.wakeupR = BlAt(f, 132);
            v.profReply = BlAt(f, 141);
        }
        LOG_INFO("native IPC: IpcReplyHandler {}", v.reply ? "natively" : "stays the game's");
    }
    if (!v.reply)
    {
        PPC_ORIGINAL(IpcReplyHandler);
        return;
    }
    const uint32_t context = (uint32_t)ctx.r[4];
    const uint32_t reply = HLW_Read32(0x08);   // ARMMSG: the request answered
    if (!reply) return;
    // its stack frame (736 bytes): the exception context at +8
    const uint32_t sp = (uint32_t)ctx.r[1], frame = sp - 736, exc = frame + 8;
    Write32(frame, sp);
    ctx.r[1] = frame;
    const uint32_t req = reply + 0x80000000;   // (virtual)
    Ctrl(4);
    HLW_Write32(0x30, 0x40000000);
    CallGame(ctx, base, v.dcInv, req, 32);
    auto virt = [](uint32_t a) { return a ? a + 0x80000000 : 0; };
    switch (Read32(req + 8))   // the command: its buffers made virtual and fetched fresh
    {
    case 3:   // read
        Write32(req + 12, virt(Read32(req + 12)));
        if ((int32_t)Read32(req + 4) > 0) CallGame(ctx, base, v.dcInv, Read32(req + 12), Read32(req + 4));
        break;
    case 6:   // ioctl
        Write32(req + 24, virt(Read32(req + 24)));
        CallGame(ctx, base, v.dcInv, Read32(req + 16), Read32(req + 20));
        CallGame(ctx, base, v.dcInv, Read32(req + 24), Read32(req + 28));
        break;
    case 7:   // ioctlv: the vectors, then each vector's buffer
        Write32(req + 24, virt(Read32(req + 24)));
        CallGame(ctx, base, v.dcInv, Read32(req + 24), (Read32(req + 16) + Read32(req + 20)) << 3);
        for (uint32_t i = 0; i < Read32(req + 16) + Read32(req + 20); i++)
        {
            const uint32_t e = Read32(req + 24) + 8 * i;
            Write32(e, virt(Read32(e)));
            const uint32_t e2 = Read32(req + 24) + 8 * i;
            CallGame(ctx, base, v.dcInv, Read32(e2), Read32(e2 + 4));
        }
        break;
    default:
        break;
    }
    if (Read32(v.rebootR) && Read32(v.rebootWant) == req)
    {
        const int32_t n = (int32_t)Read32(v.countR);
        Write32(v.rebootR, 0);
        if (n < 1) Write32(v.countR, (uint32_t)(n + 1));
    }
    if (const uint32_t cb = Read32(req + 32))   // an async request: its callback, then freed
    {
        CallGame(ctx, base, v.clear, exc);
        CallGame(ctx, base, v.set, exc);
        CallGame(ctx, base, Read32(req + 32), Read32(req + 4), Read32(req + 36));
        CallGame(ctx, base, v.clear, exc);
        CallGame(ctx, base, v.set, context);
        CallGame(ctx, base, v.iosFree, Read32(v.hid), req);
        (void)cb;
    }
    else   // a waiting thread: woken
        CallGame(ctx, base, v.wakeupR, req + 44);
    Ctrl(8);
    CallGame(ctx, base, v.profReply, req, Read32(req + 8));
    ctx.r[1] = sp;
}

// void IPCWriteReg(u32 reg, u32 val)
PPC_OVERRIDE(IPCWriteReg)
{
    static int state = -1;
    PROGRAM_STATICS(state);   // (game_addrs.h: checked again in another program)
    if (!Known(state, GameAddr(GA::IPCWriteReg), kWrite, "IPCWriteReg"))
    {
        PPC_ORIGINAL(IPCWriteReg);
        return;
    }
    HLW_Write32(((uint32_t)ctx.r[3] << 2) & 0x3FC, (uint32_t)ctx.r[4]);
}

// Another program in main.dol's place (game_addrs.h): its IPC functions are checked again there, not
// called at the old program's addresses
ON_PROGRAM_SWITCH(NativeIpcProgramSwitched)
{
    s_ipc = decltype(s_ipc){};
}
