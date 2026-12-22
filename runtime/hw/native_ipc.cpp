// SPDX-License-Identifier: GPL-3.0-or-later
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
#include "../cpu/code_shape.h"
#include "../cpu/cpu.h"
#include "../log.h"

#include <cstdlib>

namespace {

// IPCReadReg and IPCWriteReg: the register's offset added to 0xCD000000, one load or one store
// (cpu/code_shape.h)
constexpr CodeShape kRead(4, "", 0xcbabbcabf0c88305, 0x7e3316b1ad3cf6f5);
constexpr CodeShape kWrite(4, "", 0x8c0d989c794716e7, 0x177a77f633ed9b53);

// Whether the function at f is the accessor `code` (once, logged)
bool Known(int& state, uint32_t f, const CodeShape& code, const char* name)
{
    if (state < 0)
    {
        state = f && !getenv("RECOMP_NO_NATIVE_IPC") && CodeIs(f, code);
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
// iosFree and callbacks. One build, checked by hash (sdk_libs.py EXACT names them): Brawl's,
// Mario Kart Wii's, Black Knight's (and IpcReplyHandler also Super Paper Mario's, Zero Gravity's
// and Excite Truck's). By word index in that build:
namespace {

constexpr CodeShape kIpcIrq(107,
    "8b 14b 16b 21b 25b 29h 33h 34b 37h 40h 43-44h 46b 48b 52b 53-55h 66-68h 71h 74h 77-79h 82b 83-86h 88-90h 94h "
    "96b 100b", 0x55e0e7c48f399713, 0xb8f6d86cd0a107ad);
// (the later SDK's, Donkey Kong Country Returns: the same code with the two lis before the
// acknowledgement, words 19 and 20, in the other order; either is taken)
constexpr CodeShape kIpcReply(150,
    "9b 14b 18b 19-20u 24b 46b 57b 60b 73b 90b 98h 101h 104h 106h 110h 115b 117b 124b 126b 127h 129b 132b 134b "
    "138b 141b", 0x04422283d70571b2, 0x5834c53408aa79e7);

// The SDK's later IPCInterruptHandler (Super Paper Mario, Zero Gravity, Excite Truck): the same, but
// a request sent that was IOS_IoctlvReboot's (its +40 set) is noted as the reboot to wake (the
// reboot flag and its request: words 78-81)
constexpr CodeShape kIpcIrq1(110,
    "8b 14b 16b 21b 25b 29h 33h 34b 37h 40h 43-44h 46b 48b 52b 53-55h 66-68h 71h 74h 77h 79h 81-82h 85b 86-89h "
    "91-93h 97h 99b 103b", 0x0eb783d42ded8899, 0xd9854ddcd752e23e);

// Donkey Kong Country Returns' IPCInterruptHandler: Brawl's steps (its variables at the same
// words), with the acknowledgement's two lis in the other order and a request queue of 48
// entries instead of 16 (the next index wrapped with a division by 3, words 84-99)
constexpr CodeShape kIpcIrqQ48(112,
    "8b 14b 16b 21b 25b 29h 33h 34b 37h 40h 43-44h 46b 48b 52b 53-55h 66-67h 77h 79h 82b 83h 85-86h 90h 92h 95h "
    "101b 105b", 0x4b313faabc1ce1a2, 0xa238a9df9d3499a1);

// Xenoblade Chronicles' IPCInterruptHandler: Brawl's steps and variables at the same words (a
// 16-entry queue, no reboot request noted when sent), with the acknowledgement's two lis in the
// other order (words 26-27, as Donkey Kong Country Returns') and the request sent at the end
// scheduled otherwise (words 83-95: the queue's absolute halves masked at 83, 85, 86, 90). It
// wasn't named before (sdk_libs.py EXACT now names it), so the IOS link's acknowledgements
// were the game's own stores to 0xCD000030 (Xenoblade "hw HLW 0 420" in a 47 s boot)
constexpr CodeShape kIpcIrqX(107,
    "8b 14b 16b 21b 25b 29h 33h 34b 37h 40h 43-44h 46b 48b 52b 53-55h 66-67h 77h 79h 82b 83-86h 90h 95h 96b 100b", 0x8be75d8552f33104, 0xd678765b4a6b3acb);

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
        v.irq = on && CodeIs(f, kIpcIrq);
        if (on && !v.irq && CodeIs(f, kIpcIrq1)) v.irq = 1, v.irqNotesReboot = true;
        if (on && !v.irq && CodeIs(f, kIpcIrqQ48)) v.irq = 1, v.queueSize = 48;
        if (on && !v.irq && CodeIs(f, kIpcIrqX)) v.irq = 1;   // (Xenoblade's: Brawl's steps)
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
                  (CodeIs(f, kIpcReply));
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
