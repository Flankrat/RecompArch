// SPDX-License-Identifier: GPL-3.0-or-later
// (the native layer's state about the game's code is kept per program: game_addrs.h)
#define PPC_OVERRIDE_MODE PER_PROGRAM
// The disc layer's low level, natively (docs/fully-native.md: the disc / DVD layer).
//
// The SDK's DVD library reads the disc through the drive interface (DI, 0xCC006000): dvdlow.c's
// Read writes the read command (0xA8000000, the disc offset / 4, the length), the RAM address
// and length, starts the DMA and arms a 10 s (20 s past 10 MB) timeout alarm; when the drive is
// done it interrupts, and __DVDInterruptHandler reads the status register (0x00: transfer done,
// error, break, each with its mask bit), acknowledges what came, looks at the cover register
// (0x04) when a reset or a cover check is pending, starts the next command of a command list
// (a read split in two, a seek) or calls the library's callback. Games streaming from the disc
// made thousands of these register accesses a second (Rebel Strike 5,000, TimeSplitters Future
// Perfect 1,400).
//
// Natively the same steps run here against the runtime's DI (DI_Read32 / DI_Write32), with the
// library's own variables (its small data; its block: the command list at +0, the timeout alarm
// at +0x68, the last read's "current" and "previous" positions at +0xB8 / +0xC4) and the game's
// own OSGetTime / __OSGetSystemTime, OSCancelAlarm / OSSetAlarm, DVDLowSeek, OSClearContext /
// OSSetCurrentContext and callbacks, on a stack frame of the size the library's handler makes
// (its exception context lives in it). Read's builds (21 GameCube games, the 2001-2002 SDKs' and
// the first SDK's) and the handler's four are taken, checked by hash (24 games: 2003-2005,
// 2001-2002, Melee's, Pikmin's and Rogue Leader's, and Luigi's Mansion's); any other runs the
// game's. RECOMP_NO_NATIVE_DVD: the game's own (a test aid).
#include "hw.h"
#include "../kernel/memory.h"
#include "../game_addrs.h"
#include "../cpu/code_shape.h"
#include "../cpu/cpu.h"
#include "../log.h"

#include <cstdlib>
#include <iterator>

namespace {

// The known builds (cpu/code_shape.h). What varies: the bl targets, the library's block and the
// timeout handler's address (lis/addi), small-data offsets (r13).
// Read: the 2003-2005 SDKs'; the 2001-2002 SDKs' (Melee, Pikmin, Rogue Leader, ...), the same code
// with its epilogue scheduled otherwise (words 63-66); and the first SDK's (Luigi's Mansion), the
// 2001-2002 build without StopAtNextInt (two words fewer from word 11 on)
constexpr CodeShape kRead(68,
    "11h 13-16h 17b 18h 21h 32h 40b 41-42h 46b 53b 54-55h 59b", 0xd59775524acb4cbb, 0x6697e1968f0e57c0);
constexpr CodeShape kReadEarly(68,
    "11h 13-16h 17b 18h 21h 32h 40b 41-42h 46b 53b 54-55h 59b", 0xddc59dc66212146e, 0x763cc8cf8c0cedc5);
constexpr CodeShape kReadFirst(66,
    "11-14h 15b 16h 19h 30h 38b 39-40h 44b 51b 52-53h 57b", 0x2df47ee138c86770, 0x80a966087006865b);
constexpr CodeShape kDvdIrq0(184,
    "1h 6h 8h 11b 12h 14-15h 22h 27h 29h 47h 49b 53h 56b 58h 62h 84h 91h 95h 111h 118h 124h 129h 132h 137b 142h "
    "145h 148b 158h 160b 162b 165h 168h 174h 176b 178b", 0x081bffaac0ec8d52, 0xb976355e13fdcf4f);
constexpr CodeShape kDvdIrq1(189,
    "1h 6h 12b 13h 16b 17h 19-20h 27h 32h 34h 52h 56h 59b 61h 65h 86h 93h 97h 113h 120h 126h 131h 134h 139b 144h "
    "147h 150b 160h 162b 164b 167h 170h 176h 178b 180b", 0xfa9dd9b5e83fbb8b, 0xbe4207a57903cb22);
constexpr CodeShape kDvdIrq2(189,
    "1h 6h 12b 13h 16b 17h 19-20h 27h 32h 34h 52h 56h 59b 61h 65h 86h 93h 97h 113h 120h 126h 131h 134h 139b 144h "
    "147h 150b 160h 162b 164b 167h 170h 176h 178b 180b", 0x574819539d136033, 0x90087ed3e25df194);

// The first SDK's (Luigi's Mansion): build 2 with a second alarm (block +0x90) cancelled after
// the timeout at the start, no StopAtNextInt (no break asked for on the next interrupt) and
// OSGetTime for the time; 3 words fewer, the rest the same
constexpr CodeShape kDvdIrq3(186,
    "1h 6h 12b 14b 15h 18b 19h 21-22h 30h 49h 53h 56b 58h 62h 83h 90h 94h 110h 117h 123h 128h 131h 136b 141h 144h "
    "147b 157h 159b 161b 164h 167h 173h 175b 177b", 0xb927a2fe1da45f8e, 0xa4e07401bfdb8888);
constexpr CodeShape kLowRead(166,
    "7-8h 17h 24h 28b 30h 33h 40b 51b 79h 83b 97b 99h 102h 122h 125b 143h 147b 148-149h 153b 159b", 0x5be7163cfe628888, 0x3e09d2eaa35cc662);

uint32_t BlTarget(uint32_t at)
{
    const uint32_t bl = Read32(at);
    return at + (uint32_t)(((int32_t)(bl << 6)) >> 6 & ~3);
}

// The address a lis (word hi) and the addi after it (word lo) build
uint32_t LisAddi(uint32_t f, uint32_t hi, uint32_t lo)
{
    return (Read32(f + 4 * hi) << 16) + (uint32_t)(int16_t)(Read32(f + 4 * lo) & 0xFFFF);
}

// A small-data variable's address from the load/store at word i of the function at f
uint32_t Sda(const PPCContext& ctx, uint32_t f, uint32_t i)
{
    return (uint32_t)ctx.r[13] + (uint32_t)(int16_t)(Read32(f + 4 * i) & 0xFFFF);
}

// A game function called from here, with up to five arguments; its result (r3, and r4 for a
// 64-bit one)
uint64_t CallGame(PPCContext& ctx, uint8_t* base, uint32_t fn, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0,
                  uint32_t d = 0, uint32_t e = 0)
{
    const uint32_t lr = ctx.lr;
    ctx.r[3] = a;
    ctx.r[4] = b;
    ctx.r[5] = c;
    ctx.r[6] = d;
    ctx.r[7] = e;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, fn);
    ctx.lr = lr;
    return ((uint64_t)(uint32_t)ctx.r[3] << 32) | (uint32_t)ctx.r[4];
}

bool NoNative() { return getenv("RECOMP_NO_NATIVE_DVD") != nullptr; }

// Read's variables and calls
struct ReadVars
{
    int state = -1;
    uint32_t stopAtNextInt = 0, callback = 0, lastWasRead = 0, issuedHi = 0, issuedLo = 0, lastLength = 0;
    uint32_t alarm = 0, getTime = 0, cancelAlarm = 0, setAlarm = 0, handler20 = 0, handler10 = 0;
} s_read;

// One build of __DVDInterruptHandler: its words and, by word index, where each of its variables'
// loads or stores and each of its calls is
struct IrqShape
{
    const CodeShape* code;
    uint16_t frame;     // its stack frame's size
    bool cancelFirst;   // the timeout alarm cancelled on every interrupt (the 2001-2002 SDKs), not only on a cause
    uint8_t lastWasRead, finishedLo, finishedHi, firstRead, stopAtNextInt, resetRequired, resetEndHi, resetEndLo,
        resetCoverCb, waitingCover, breaking, nextCommand, callback;
    uint8_t time, cancelAlarm, read, seek, clearContext, setContext;
    bool alarm2;        // a second alarm (block +0x90) cancelled after the timeout at the start (the first SDK)
};
// (stopAtNextInt 0: the build has no StopAtNextInt)
// 0: 2003-2005 (16 games); 1: 2001-2002 (Sunshine, Animal Crossing, Clone Wars, 4x4 Evolution 2);
// 2: Melee's, Pikmin's and Rogue Leader's (build 1 with another ending); 3: the first SDK's
// (Luigi's Mansion). Their block (the command list) is at words 1 and 6 in all four
const IrqShape kIrqShapes[] = {
    { &kDvdIrq0, 752, false, 8, 12, 14, 15, 22, 47, 58, 62, 84, 95, 118, 124, 165, 11, 49, 137, 148, 160, 162 },
    { &kDvdIrq1, 744, true, 13, 17, 19, 20, 27, 52, 61, 65, 86, 97, 120, 126, 167, 16, 12, 139, 150, 162, 164 },
    { &kDvdIrq2, 744, true, 13, 17, 19, 20, 27, 52, 61, 65, 86, 97, 120, 126, 167, 16, 12, 139, 150, 162, 164 },
    { &kDvdIrq3, 744, true, 15, 19, 21, 22, 0, 49, 58, 62, 83, 94, 117, 123, 164, 18, 12, 136, 147, 159, 161, true },
};

// __DVDInterruptHandler's variables and calls in this game
struct IrqVars
{
    int state = -1;
    const IrqShape* shape = nullptr;
    uint32_t block = 0;
    uint32_t lastWasRead = 0, finishedHi = 0, finishedLo = 0, firstRead = 0, stopAtNextInt = 0, resetRequired = 0;
    uint32_t resetEndHi = 0, resetEndLo = 0, resetCoverCb = 0, waitingCover = 0, breaking = 0, nextCommand = 0, callback = 0;
    uint32_t systemTime = 0, cancelAlarm = 0, read = 0, seek = 0, clearContext = 0, setContext = 0;
} s_irq;

} // namespace

// static void Read(void* addr, u32 length, u32 offset, DVDLowCallback callback)
PPC_OVERRIDE(Read)
{
    ReadVars& v = s_read;
    if (v.state < 0)
    {
        const uint32_t f = GameAddr(GA::Read);
        const bool first = f && !NoNative() && CodeIs(f, kReadFirst);
        v.state = f && !NoNative() && (first || CodeIs(f, kRead) || CodeIs(f, kReadEarly));
        if (v.state)
        {
            // (word indices of the later builds; the first SDK's are 2 fewer from word 13 on)
            const uint32_t d = first ? 2 : 0;
            v.stopAtNextInt = first ? 0 : Sda(ctx, f, 11);   // (the first SDK's Read leaves it alone)
            v.callback = Sda(ctx, f, 13 - d);
            v.lastWasRead = Sda(ctx, f, 16 - d);
            v.issuedLo = Sda(ctx, f, 18 - d);
            v.issuedHi = Sda(ctx, f, 21 - d);
            v.lastLength = Sda(ctx, f, 32 - d);
            v.alarm = LisAddi(f, 14 - d, 15 - d) + 0x68;
            v.getTime = BlTarget(f + 4 * (17 - d));
            v.cancelAlarm = BlTarget(f + 4 * (40 - d));
            v.setAlarm = BlTarget(f + 4 * (46 - d));
            v.handler20 = LisAddi(f, 41 - d, 42 - d);
            v.handler10 = LisAddi(f, 54 - d, 55 - d);
        }
        LOG_INFO("native DVD: Read {}", v.state ? (first ? "natively (the first SDK's)" : "natively") : "stays the game's");
    }
    if (!v.state)
    {
        PPC_ORIGINAL(Read);
        return;
    }
    const uint32_t addr = (uint32_t)ctx.r[3], length = (uint32_t)ctx.r[4], offset = (uint32_t)ctx.r[5],
                   callback = (uint32_t)ctx.r[6];
    if (v.stopAtNextInt) Write32(v.stopAtNextInt, 0);
    Write32(v.callback, callback);
    Write32(v.lastWasRead, 1);
    const uint64_t now = CallGame(ctx, base, v.getTime);   // OSGetTime: LastReadIssued
    Write32(v.issuedLo, (uint32_t)now);
    Write32(v.issuedHi, (uint32_t)(now >> 32));
    // the read command, its RAM address and length, the DMA started
    DI_Write32(0x08, 0xA8000000);
    DI_Write32(0x0C, offset >> 2);
    DI_Write32(0x10, length);
    DI_Write32(0x14, addr);
    DI_Write32(0x18, length);
    Write32(v.lastLength, length);
    DI_Write32(0x1C, 3);
    // the timeout: 20 s for a read past 10 MB, else 10 s (OSSecondsToTicks: bus clock / 4 a second)
    const bool big = length > 0xA00000;
    const uint32_t ticks = (Read32(0x800000F8) >> 2) * (big ? 20 : 10);
    CallGame(ctx, base, v.cancelAlarm, v.alarm);
    CallGame(ctx, base, v.setAlarm, v.alarm, 0, 0, ticks, big ? v.handler20 : v.handler10);
}

// void __DVDInterruptHandler(__OSInterrupt interrupt, OSContext* context)
PPC_OVERRIDE(__DVDInterruptHandler)
{
    IrqVars& v = s_irq;
    if (v.state < 0)
    {
        const uint32_t f = GameAddr(GA::__DVDInterruptHandler);
        v.state = 0;
        for (const IrqShape& sh : kIrqShapes)
            if (f && !NoNative() && CodeIs(f, *sh.code))
            {
                v.shape = &sh;
                v.state = 1;
                v.block = LisAddi(f, 1, 6);
                v.lastWasRead = Sda(ctx, f, sh.lastWasRead);
                v.finishedLo = Sda(ctx, f, sh.finishedLo);
                v.finishedHi = Sda(ctx, f, sh.finishedHi);
                v.firstRead = Sda(ctx, f, sh.firstRead);
                v.stopAtNextInt = sh.stopAtNextInt ? Sda(ctx, f, sh.stopAtNextInt) : 0;
                v.resetRequired = Sda(ctx, f, sh.resetRequired);
                v.resetEndHi = Sda(ctx, f, sh.resetEndHi);
                v.resetEndLo = Sda(ctx, f, sh.resetEndLo);
                v.resetCoverCb = Sda(ctx, f, sh.resetCoverCb);
                v.waitingCover = Sda(ctx, f, sh.waitingCover);
                v.breaking = Sda(ctx, f, sh.breaking);
                v.nextCommand = Sda(ctx, f, sh.nextCommand);
                v.callback = Sda(ctx, f, sh.callback);
                v.systemTime = BlTarget(f + 4 * sh.time);
                v.cancelAlarm = BlTarget(f + 4 * sh.cancelAlarm);
                v.read = BlTarget(f + 4 * sh.read);
                v.seek = BlTarget(f + 4 * sh.seek);
                v.clearContext = BlTarget(f + 4 * sh.clearContext);
                v.setContext = BlTarget(f + 4 * sh.setContext);
                break;
            }
        if (v.state)
            LOG_INFO("native DVD: __DVDInterruptHandler natively (build {})", v.shape - kIrqShapes);
        else
            LOG_INFO("native DVD: __DVDInterruptHandler stays the game's");
    }
    if (!v.state)
    {
        PPC_ORIGINAL(__DVDInterruptHandler);
        return;
    }
    const uint32_t context = (uint32_t)ctx.r[4];
    // the handler's stack frame (744 or 752 bytes, as the library's): its exception context at +16
    const uint32_t sp = (uint32_t)ctx.r[1], frame = sp - v.shape->frame, exc = frame + 16;
    Write32(frame, sp);   // (the back chain)
    ctx.r[1] = frame;

    if (v.shape->cancelFirst) CallGame(ctx, base, v.cancelAlarm, v.block + 0x68);   // (the 2001-2002 SDKs: the timeout, always)
    if (v.shape->alarm2) CallGame(ctx, base, v.cancelAlarm, v.block + 0x90);        // (and the first SDK's second alarm)
    uint32_t cause = 0;   // 1 transfer done, 2 error, 4 cover closed, 8 break
    if (Read32(v.lastWasRead))
    {
        const uint64_t now = CallGame(ctx, base, v.systemTime);   // LastReadFinished
        Write32(v.finishedLo, (uint32_t)now);
        Write32(v.finishedHi, (uint32_t)(now >> 32));
        Write32(v.firstRead, 0);
        for (uint32_t i = 0; i < 12; i += 4)   // (the previous position = the current one)
            Write32(v.block + 0xB8 + i, Read32(v.block + 0xC4 + i));
        if (v.stopAtNextInt && Read32(v.stopAtNextInt) == 1) cause |= 8;
    }
    Write32(v.lastWasRead, 0);
    if (v.stopAtNextInt) Write32(v.stopAtNextInt, 0);

    // the status register: an interrupt counts where its mask bit (one below it) is set
    const uint32_t sr = DI_Read32(0x00), mask = sr & 0x2A, intr = (sr & 0x54) & (mask << 1);
    if (intr & 0x40) cause |= 8;   // break
    if (intr & 0x10) cause |= 1;   // transfer complete
    if (intr & 0x04) cause |= 2;   // error
    if (cause)
    {
        Write32(v.resetRequired, 0);
        if (!v.shape->cancelFirst) CallGame(ctx, base, v.cancelAlarm, v.block + 0x68);   // the timeout
    }
    DI_Write32(0x00, intr | mask);   // (acknowledged, the masks kept)

    // the cover register: right after a reset (200 ms), its interrupt is the reset's; with a
    // cover check waiting, a closed cover counts; else it is cleared
    bool afterReset = false;
    if (Read32(v.resetRequired))
    {
        const uint64_t now = CallGame(ctx, base, v.systemTime);
        const uint64_t end = ((uint64_t)Read32(v.resetEndHi) << 32) | Read32(v.resetEndLo);
        const uint32_t ms200 = (uint32_t)((((uint64_t)(Read32(0x800000F8) >> 2) * 0x10624DD3u) >> 32) >> 6) * 200;
        afterReset = (int64_t)(now - end) < (int64_t)ms200;
    }
    if (afterReset)
    {
        const uint32_t cvr = DI_Read32(0x04);
        if ((cvr & 4) & ((cvr << 1) & 4))
        {
            if (const uint32_t cb = Read32(v.resetCoverCb)) CallGame(ctx, base, cb, 4);
            Write32(v.resetCoverCb, 0);
        }
        DI_Write32(0x04, DI_Read32(0x04));
    }
    else if (Read32(v.waitingCover))
    {
        const uint32_t cvr = DI_Read32(0x04), cmask = cvr & 2, cintr = (cvr & 4) & ((cvr << 1) & 4);
        if (cintr & 4) cause |= 4;
        DI_Write32(0x04, cintr | cmask);
        Write32(v.waitingCover, 0);
    }
    else
        DI_Write32(0x04, 0);

    if ((cause & 8) && !Read32(v.breaking)) cause &= ~8u;   // (a break nobody asked for)
    if (cause & 1)
    {
        // the command list's next command (a read's second half, a seek): started, and that's all
        const uint32_t n = Read32(v.nextCommand), cmd = v.block + n * 20;
        const int32_t kind = (int32_t)Read32(cmd);
        if (kind == 1 || kind == 2)
        {
            Write32(v.nextCommand, n + 1);
            if (kind == 1)
                CallGame(ctx, base, v.read, Read32(cmd + 4), Read32(cmd + 8), Read32(cmd + 12), Read32(cmd + 16));
            else
                CallGame(ctx, base, v.seek, Read32(cmd + 12), Read32(cmd + 16));
            ctx.r[1] = sp;
            return;
        }
        Write32(v.block, 0xFFFFFFFF);   // (the list done)
        Write32(v.nextCommand, 0);
    }
    CallGame(ctx, base, v.clearContext, exc);
    CallGame(ctx, base, v.setContext, exc);
    if (cause)
    {
        const uint32_t cb = Read32(v.callback);
        Write32(v.callback, 0);
        if (cb) CallGame(ctx, base, cb, cause);
        Write32(v.breaking, 0);
    }
    CallGame(ctx, base, v.clearContext, exc);
    CallGame(ctx, base, v.setContext, context);
    ctx.r[1] = sp;
}

// BOOL DVDLowRead(void* addr, u32 length, u32 offset, DVDLowCallback callback): the length into the
// DI's length register, the current read noted (the block's Curr: +196 address, +200 length,
// +204 offset), then without the drive workaround (WorkAroundType 0) the command list emptied and
// Read; with it (1) on the first read DoJustRead. The workaround's other cases (a read near the
// last one: split, delayed by an alarm) run the game's code, as before (it is told apart before
// anything is written). One build in 25 GameCube games
PPC_OVERRIDE(DVDLowRead)
{
    static int state = -1;
    static uint32_t workAround, firstRead, nextCommand, block, read, justRead;
    PROGRAM_STATICS(state, workAround, firstRead, nextCommand, block, read, justRead);   // (game_addrs.h: per program)
    if (state < 0)
    {
        const uint32_t f = GameAddr(GA::DVDLowRead);
        state = f && !NoNative() && CodeIs(f, kLowRead);
        if (state)
        {
            workAround = Sda(ctx, f, 17);
            firstRead = Sda(ctx, f, 33);
            nextCommand = Sda(ctx, f, 24);
            block = LisAddi(f, 7, 8);
            read = BlTarget(f + 4 * 28);
            justRead = BlTarget(f + 4 * 40);
        }
        LOG_INFO("native DVD: DVDLowRead {}", state ? "natively" : "stays the game's");
    }
    const uint32_t type = state ? Read32(workAround) : 2;
    if (!(type == 0 || (type == 1 && Read32(firstRead))))
    {
        PPC_ORIGINAL(DVDLowRead);
        return;
    }
    const uint32_t addr = (uint32_t)ctx.r[3], length = (uint32_t)ctx.r[4], offset = (uint32_t)ctx.r[5],
                   callback = (uint32_t)ctx.r[6];
    DI_Write32(0x18, length);
    Write32(block + 196, addr);
    Write32(block + 200, length);
    Write32(block + 204, offset);
    const uint32_t sp = (uint32_t)ctx.r[1];
    Write32(sp - 64, sp);
    ctx.r[1] = sp - 64;   // (a frame of the library's size for the calls)
    if (type == 0)
    {
        Write32(block, 0xFFFFFFFF);   // (the command list: empty)
        Write32(nextCommand, 0);
        CallGame(ctx, base, read, addr, length, offset, callback);
    }
    else
        CallGame(ctx, base, justRead, addr, length, offset, callback);
    ctx.r[1] = sp;
    ctx.r[3] = 1;
}

// ---- dvd.c's stateBusy, its disc reads natively: the command block's next piece read with
// DVDLowRead (native too). The library's state machine runs stateBusy for every command it
// issues; for a read (DVD_COMMAND_READ / BSREAD) it touches the cover register
// (__DIRegs[1] = __DIRegs[1]), works out the piece (at most 0x80000 bytes of what is left;
// Luigi's Mansion's 0x600000) and starts it with cbForStateBusy to call back. Rebel Strike
// streams its data that way (some 400 reads a second). The streaming audio's status requests
// (commands 9-12, which Star Fox Adventures and Rebel Strike make every few frames) are native
// too: the same touch, then DVDLowRequestAudioStatus. The other commands (disc ID, seeks,
// audio, inquiry, ...) run the game's code: their cases are told apart through the library's
// jump table before anything is done. Three builds, checked by hash: the 2003-2005
// SDK's (200 words; a zero-length read goes straight to its callback, which stays the game's),
// Thousand-Year Door's (208 words: a 17th command) and the 2001-2002 SDKs' (176 words: Melee,
// Luigi's Mansion).
namespace {
constexpr CodeShape kStateBusy(200,
    "1h 3h 6h 10-11h 19h 22h 25b 30-33h 42b 47h 57-58h 65b 70h 72h 74b 76-77h 78b 80-81h 82b 88h 91h 93h 95h 97b "
    "99h 101h 103h 107b 112h 114h 118b 123h 126-127h 131b 136h 138h 140b 145h 147h 149b 154h 156h 158b 163h 165h "
    "167b 172h 174h 177b 182h 185h 188b 190-192h", 0xc6d1790ea31b071d, 0xdcdd1884c53240ab);
constexpr CodeShape kStateBusyEarly(176,
    "1h 3h 6h 10-11h 19h 22h 25b 30h 40-41h 48b 53h 55h 57b 59-60h 61b 63-64h 65b 71h 74h 76h 78h 80b 82h 84h 86h "
    "90b 95h 97h 101b 106h 109-110h 114b 119h 121h 123b 128h 130h 132b 137h 139h 141b 146h 148h 150b 155h 157h "
    "160b 165h 168h 171b", 0x11b936ea0a9768a0, 0x3b302b513d77434d);

// The 2004-2005 SDK's (Thousand-Year Door): one more command (17 cases), the same otherwise
constexpr CodeShape kStateBusy17(208,
    "1h 3h 6h 10-11h 19h 22h 25b 30-33h 42b 47h 57-58h 65b 70h 72h 74b 76-77h 78b 80-81h 82b 88h 91h 93h 95h 97b "
    "99h 101h 103h 107b 112h 114h 118b 123h 126-127h 131b 136h 138h 140b 145h 147h 149b 154h 156h 158b 163h 165h "
    "167b 172h 174h 177b 182h 185h 188b 193h 195h 196b 198-200h", 0x19bd4b73d7e1491b, 0x511c6f15cc780d97);

struct BusyBuild
{
    const CodeShape* code;
    uint16_t readAt;          // the read commands' case (the jump table's target for 1 and 4)
    bool zeroCheck;           // (the case first checks for a zero length)
    uint16_t cbHi, cbLo;      // cbForStateBusy's lis/addi in that case
    uint16_t lowRead;         // its DVDLowRead call
    uint16_t chunkAt;         // the lis of the largest piece (0x80000; Luigi's Mansion's 0x600000)
};
const BusyBuild kBusyBuilds[] = {
    { &kStateBusy, 27, true, 57, 58, 65, 47 },
    { &kStateBusyEarly, 27, false, 40, 41, 48, 30 },
    { &kStateBusy17, 27, true, 57, 58, 65, 47 },
};

struct
{
    int state = -1;
    const BusyBuild* build = nullptr;
    uint32_t at = 0, self = 0, lastState = 0, jumpTable = 0, cb = 0, lowRead = 0, chunk = 0x80000, cases = 16;
} s_busy;
} // namespace

// A field of a DVD command block where it can be read or written: the block may be in a paging
// game's virtual memory (Rebel Strike's at 7F812E04), and then the field is where its page table has
// it now. 0: not in memory. The callers look all their fields up before they do anything and
// leave the call to the game's own code when one is missing: a page fault runs the game's pager,
// which can put out the page of a field looked up a moment ago (cpu.h Cpu_MmuLookup).
uint32_t BlockField(const PPCContext& ctx, uint32_t block, uint32_t off, bool write)
{
    uint32_t at = 0;
    return Cpu_MmuLookup(ctx, block + off, 4, write, at) ? at : 0u;
}

// Whether a case of stateBusy at t is one of the audio status ones, the same 9 words in every
// build: the cover interrupt's register written back (through r4 or r5: words 2 and 4), the
// callback's address (words 3 and 5), the subcommand (word 6), DVDLowRequestAudioStatus called
// and the branch out (word 8)
constexpr CodeShape kAudioStatusCase(9, "2x 3h 4x 5h 6-8x", 0xb0821a42e25a7877, 0x865f3328e9959f08);
bool AudioStatusCase(uint32_t t, uint32_t& subcmd, uint32_t& cb)
{
    const uint32_t audio = GameAddr(GA::DVDLowRequestAudioStatus);
    if (!audio) return false;
    const uint32_t w2 = Read32(t + 8), w4 = Read32(t + 16), w6 = Read32(t + 24);
    if ((w2 != 0x38A36000 && w2 != 0x38836000) || (w4 != 0x90050004 && w4 != 0x90040004) ||
        (Read32(t + 32) & 0xFC000003) != 0x48000000 || BlTarget(t + 28) != audio || !CodeIs(t, kAudioStatusCase))
        return false;
    if (w6 == 0x38600000) subcmd = 0;
    else if ((w6 & 0xFFFF0000) == 0x3C600000 && (w6 & 0xFFFF) <= 3) subcmd = (w6 & 0xFFFF) << 16;
    else return false;
    cb = (Read32(t + 12) << 16) + (uint32_t)(int16_t)(Read32(t + 20) & 0xFFFF);
    return true;
}

// static void stateBusy(DVDCommandBlock* block)
PPC_OVERRIDE(stateBusy)
{
    auto& v = s_busy;
    if (v.state < 0)
    {
        v.state = 0;
        const uint32_t f = GameAddr(GA::stateBusy);
        for (const BusyBuild& b : kBusyBuilds)
            if (f && !NoNative() && CodeIs(f, *b.code))
            {
                v.build = &b;
                v.at = f;
                v.self = LisAddi(f, 1, 3);         // (LastState = stateBusy)
                v.lastState = Sda(ctx, f, 6);
                v.jumpTable = LisAddi(f, 10, 11);
                v.cb = LisAddi(f, b.cbHi, b.cbLo);
                v.lowRead = BlTarget(f + 4 * b.lowRead);
                v.chunk = (Read32(f + 4 * b.chunkAt) & 0xFFFF) << 16;
                v.cases = (Read32(f + 4 * 8) & 0xFFFF) + 1;   // (cmplwi r0,N: the jump table's last case)
                v.state = 1;
                break;
            }
        LOG_INFO("native DVD: stateBusy's reads {}", v.state ? "natively" : "stay the game's");
    }
    if (!v.state)   // (not a build we know, or RECOMP_NO_NATIVE_DVD: the game's own; v.build is unset)
    {
        PPC_ORIGINAL(stateBusy);
        return;
    }
    const uint32_t block = (uint32_t)ctx.r[3];
    const uint32_t cmdAt = BlockField(ctx, block, 8, false), offsetAt = BlockField(ctx, block, 16, false),
                   lengthAt = BlockField(ctx, block, 20, false), addrAt = BlockField(ctx, block, 24, false),
                   sizeAt = BlockField(ctx, block, 28, true), doneAt = BlockField(ctx, block, 32, false);
    const uint32_t cmd = cmdAt ? Read32(cmdAt) : 99;
    const uint32_t target = cmd < v.cases ? Read32(v.jumpTable + 4 * cmd) : 0;
    uint32_t subcmd = 0, audioCb = 0;
    if (target && target != v.at + 4 * v.build->readAt && AudioStatusCase(target, subcmd, audioCb))
    {
        // the streaming audio's status (commands 9-12): the cover register touched, then
        // DVDLowRequestAudioStatus(subcmd, cbForStateBusy) (native too)
        Write32(v.lastState, v.self);
        DI_Write32(0x04, DI_Read32(0x04));
        const uint32_t sp = (uint32_t)ctx.r[1];
        Write32(sp - 8, sp);
        ctx.r[1] = sp - 8;
        CallGame(ctx, base, GameAddr(GA::DVDLowRequestAudioStatus), subcmd, audioCb);
        ctx.r[1] = sp;
        return;
    }
    if (target != v.at + 4 * v.build->readAt || !offsetAt || !lengthAt || !addrAt || !sizeAt || !doneAt ||
        (v.build->zeroCheck && Read32(lengthAt) == 0))
    {
        static int told = 0;   // (the first few commands left to the game's code, for checking)
        PROGRAM_STATICS(told);   // (game_addrs.h: told again in another program)
        if (told < 4)
        {
            told++;
            LOG_INFO("native DVD: stateBusy: command {} (block {:08x}) runs the game's code", cmd, block);
        }
        PPC_ORIGINAL(stateBusy);
        return;
    }
    Write32(v.lastState, v.self);
    DI_Write32(0x04, DI_Read32(0x04));   // (the cover register written back: its interrupt bits acknowledged)
    const uint32_t done = Read32(doneAt), left = Read32(lengthAt) - done;
    const uint32_t size = left > v.chunk ? v.chunk : left;
    Write32(sizeAt, size);
    const uint32_t sp = (uint32_t)ctx.r[1];
    Write32(sp - 8, sp);
    ctx.r[1] = sp - 8;   // (the library's frame for the call)
    const uint32_t addr = Read32(addrAt), offset = Read32(offsetAt);
    CallGame(ctx, base, v.lowRead, addr + done, size, offset + done, v.cb);
    ctx.r[1] = sp;
}

// ---- DVDLowRequestAudioStatus(u32 subcmd, DVDLowCallback cb) (dvdlow.c): the streaming audio's
// status asked of the drive (command 0xE2, subcmd: error, play address, start, length), its
// callback kept, a 10 s timeout alarm set (OSCreateAlarm / OSSetAlarm, the game's own). Games
// that stream their music from the disc (Star Fox Adventures, Rebel Strike) ask it every
// few frames. Two builds (21 and 3 games, the second's epilogue scheduled otherwise), checked
// by hash: Callback and StopAtNextInt in small data (words 6, 9), the alarm and its
// handler by lis/addi (11/14, 22/23)
namespace {
constexpr CodeShape kAudioStatus0(35, "6h 9h 11h 14h 21b 22-23h 27b", 0x5f848bf54afdae9d, 0xc6f6799a849332d9);
constexpr CodeShape kAudioStatus1(35, "6h 9h 11h 14h 21b 22-23h 27b", 0xf2a84844b6fc7a1a, 0x5d6fceb895874ff6);

struct
{
    int state = -1;
    uint32_t callback = 0, stopAtNext = 0, alarm = 0, handler = 0, create = 0, set = 0;
} s_audio;
} // namespace

PPC_OVERRIDE(DVDLowRequestAudioStatus)
{
    auto& v = s_audio;
    if (v.state < 0)
    {
        v.state = 0;
        const uint32_t f = GameAddr(GA::DVDLowRequestAudioStatus);
        if (f && !NoNative() && (CodeIs(f, kAudioStatus0) ||
                                 CodeIs(f, kAudioStatus1)))
        {
            v.callback = Sda(ctx, f, 6);
            v.stopAtNext = Sda(ctx, f, 9);
            v.alarm = LisAddi(f, 11, 14);
            v.handler = LisAddi(f, 22, 23);
            v.create = BlTarget(f + 4 * 21);
            v.set = BlTarget(f + 4 * 27);
            v.state = 1;
        }
        LOG_INFO("native DVD: DVDLowRequestAudioStatus {}", v.state ? "natively" : "stays the game's");
    }
    if (!v.state)
    {
        PPC_ORIGINAL(DVDLowRequestAudioStatus);
        return;
    }
    const uint32_t subcmd = (uint32_t)ctx.r[3], cb = (uint32_t)ctx.r[4];
    Write32(v.callback, cb);
    Write32(v.stopAtNext, 0);
    DI_Write32(0x08, 0xE2000000u | subcmd);   // (the command: audio status)
    DI_Write32(0x1C, 1);                      // (started, no DMA)
    const uint32_t sp = (uint32_t)ctx.r[1];
    Write32(sp - 24, sp);
    ctx.r[1] = sp - 24;   // (the library's frame for the calls)
    CallGame(ctx, base, v.create, v.alarm);
    const uint32_t ticks = (Read32(0x800000F8) >> 2) * 10;   // (10 s: the bus clock / 4 ticks a second)
    CallGame(ctx, base, v.set, v.alarm, 0, 0, ticks, v.handler);   // (OSTime in r5:r6, r4 skipped)
    ctx.r[1] = sp;
    ctx.r[3] = 1;
}

// ---- dvd.c's cbForStateBusy, its common cases natively: the callback the DI interrupt handler
// calls when a command issued by stateBusy ends. For a transfer that ended well (intType 1, no
// cancel pending) of a read (commands 1, 4, 5, 14, or the one the library keeps in small data)
// it adds what the piece moved (its size less the DI's length register, what is left) to the
// block's transferred count, then either issues the next piece (stateBusy, native) or ends the
// block (executing = the library's dummy block, state 0, the block's callback with the count,
// then stateReady for the next command). For the streaming audio's status (commands 9-12) the
// result is the DI's immediate register (times 4 for the play / start address, 10 and 11), and
// the block ends the same way with it. Everything else (errors, timeouts, cancels, disc change,
// other commands) runs the game's code: told apart before anything is read or written.
// Three builds, checked by hash (below); static and unnamed: tools/sdk_libs.py EXACT.
// Rebel Strike makes some 400 of these a second; the 2003-2005 SDK's build (398 words):
namespace {
constexpr CodeShape kCbBusy(398,
    "3h 6h 9h 14-15b 17b 19h 22h 27h 32b 33-34h 35b 38-39h 43-44h 48-49h 52h 54h 63h 70b 76h 78h 80h 81b 83h 93h "
    "101h 112h 115h 117h 126h 133b 138-139h 142h 144h 146-147h 156h 163b 167h 177h 185h 190b 193h 203b 205h "
    "211-212h 217h 222h 230h 233h 243h 246h 253b 255h 258h 268h 277b 280h 282h 284h 286h 289b 292h 301b 303h 306h "
    "314b 316h 319h 324b 325-326h 327b 329h 332h 335h 338h 341h 346h 350h 353-354h 363h 370b 376h 379h 387b "
    "389-390h 391b", 0xf399539e1d7f42ec, 0x337cdd27f83ed705);

// The 2001-2002 SDKs' (Melee, Star Fox Adventures: 373 words; the read commands are 1, 4, 5 and
// 14 only, the dummy block at +128; words 370-371, the epilogue's mtlr and addi, in either order) and the 2004-2005 SDK's (Thousand-Year Door, Pokemon XD: 406
// words, with a 17th command, 16, of its own, left to the game's code)
constexpr CodeShape kCbBusyEarly(373,
    "3h 6h 9h 14-15b 17b 19h 22h 27h 32b 33-34h 35b 38-39h 43-44h 48-49h 52h 54h 63h 70b 76h 78h 80h 81b 83h 86h "
    "89h 92h 95h 106h 109h 111h 120h 127b 132-133h 136h 138h 140-141h 150h 157b 161h 164h 167h 170h 173h 178b "
    "181h 191b 193h 196h 199h 202h 205h 208h 218h 221h 228b 230h 233h 243h 252b 255h 257h 259h 261h 264b 267h "
    "276b 278h 281h 289b 291h 294h 299b 300-301h 302b 304h 307h 310h 313h 316h 321h 325h 328-329h 338h 345b 351h "
    "354h 362b 364-365h 366b 370-371x", 0xcfa8932a1bf80810, 0x3f754462b37d6a41);
constexpr CodeShape kCbBusy17(406,
    "3h 6h 11-12b 14b 16h 19h 26b 27-28h 29b 32-33h 37-38h 42-43h 46h 48h 57h 64b 70h 72h 74h 75b 77h 87h 95h "
    "106h 109h 111h 120h 127b 132-133h 136h 139-140h 148b 150h 153h 155h 157-158h 167h 174b 178h 188h 196h 201b "
    "204h 214b 216h 222-223h 228h 233h 241h 244h 254h 257h 264b 266h 269h 279h 288b 291h 293h 295h 297h 300b 303h "
    "312b 314h 317h 325b 327h 332b 333-334h 335b 337h 340h 343h 346h 349h 354h 358h 361-362h 371h 378b 384h 387h "
    "395b 397-398h 399b", 0xde8700ecafc213ec, 0x02bc2cdd9528e318);

// A build, its variables and calls by word index (small data: executing, CurrCommand, the extra
// read command (0: none), NumInternalRetry, Canceling; the bl's of stateBusy and stateReady; the
// library's block's lis/addi and the addi that makes the dummy block from it)
struct CbBusyBuild
{
    const CodeShape* code;
    uint16_t hi, lo, executing, curCmd, immCmd, retry, canceling, stateBusy, stateReady, dummyAt;
};
const CbBusyBuild kCbBusyBuilds[] = {
    { &kCbBusy, 3, 6, 9, 19, 93, 138, 139, 190, 203, 192 },
    { &kCbBusyEarly, 3, 6, 9, 19, 0, 132, 133, 178, 191, 180 },
    { &kCbBusy17, 3, 6, 95, 16, 87, 132, 150, 201, 214, 203 },
};

struct
{
    int state = -1;
    uint32_t executing = 0, curCmd = 0, retry = 0, canceling = 0, immCmd = 0, dummy = 0, stateBusy = 0,
             stateReady = 0;
} s_cbBusy;
} // namespace

// static void cbForStateBusy(u32 intType)
PPC_OVERRIDE(cbForStateBusy)
{
    auto& v = s_cbBusy;
    if (v.state < 0)
    {
        v.state = 0;
        const uint32_t f = GameAddr(GA::cbForStateBusy);
        for (const CbBusyBuild& b : kCbBusyBuilds)
            if (f && !NoNative() && CodeIs(f, *b.code))
            {
                // (DummyCommandBlock: the library's block + the addi's offset, 64 or 128)
                v.dummy = LisAddi(f, b.hi, b.lo) + (uint32_t)(int16_t)(Read32(f + 4 * b.dummyAt) & 0xFFFF);
                v.executing = Sda(ctx, f, b.executing);
                v.curCmd = Sda(ctx, f, b.curCmd);
                v.immCmd = b.immCmd ? Sda(ctx, f, b.immCmd) : 0;
                v.retry = Sda(ctx, f, b.retry);
                v.canceling = Sda(ctx, f, b.canceling);
                v.stateBusy = BlTarget(f + 4 * b.stateBusy);
                v.stateReady = BlTarget(f + 4 * b.stateReady);
                v.state = 1;
                break;
            }
        LOG_INFO("native DVD: cbForStateBusy's common cases {}", v.state ? "natively" : "stay the game's");
    }
    const uint32_t intType = (uint32_t)ctx.r[3];
    const uint32_t cmd = v.state ? Read32(v.curCmd) : 0;
    // (3 and 15, a disc change, and 16, Thousand-Year Door's own command, have paths of their
    // own before these: always the game's)
    const bool other = cmd == 3 || cmd >= 15;
    const bool read = !other && (cmd == 1 || cmd == 4 || cmd == 5 || cmd == 14 || (v.immCmd && cmd == Read32(v.immCmd)));
    const bool audio = !other && !read && cmd >= 9 && cmd <= 12;
    if (!v.state || intType != 1 || Read32(v.canceling) || !(read || audio))
    {
        PPC_ORIGINAL(cbForStateBusy);
        return;
    }
    const uint32_t block = Read32(v.executing);
    const uint32_t doneAt = BlockField(ctx, block, 32, true), sizeAt = BlockField(ctx, block, 28, false),
                   lengthAt = BlockField(ctx, block, 20, false), stateAt = BlockField(ctx, block, 12, true),
                   cbAt = BlockField(ctx, block, 40, false);
    if (!doneAt || !sizeAt || !lengthAt || !stateAt || !cbAt)
    {
        PPC_ORIGINAL(cbForStateBusy);
        return;
    }
    uint32_t result;
    if (read)
    {
        Write32(doneAt, Read32(doneAt) + Read32(sizeAt) - DI_Read32(0x18));   // (what the piece moved)
        result = Read32(doneAt);
    }
    else
    {
        const uint32_t imm = DI_Read32(0x20);
        result = (cmd == 10 || cmd == 11) ? imm << 2 : imm;   // (the play / start address, in words)
    }
    Write32(v.retry, 0);   // (NumInternalRetry)
    const uint32_t sp = (uint32_t)ctx.r[1];
    Write32(sp - 24, sp);
    ctx.r[1] = sp - 24;   // (the library's frame for the calls)
    if (read && result != Read32(lengthAt))
        CallGame(ctx, base, v.stateBusy, block);   // the next piece
    else
    {
        Write32(v.executing, v.dummy);
        Write32(stateAt, 0);   // (DVD_STATE_END)
        const uint32_t cb = Read32(cbAt);
        if (cb) CallGame(ctx, base, cb, result, block);
        CallGame(ctx, base, v.stateReady);
    }
    ctx.r[1] = sp;
}

// ---- DVDCheckDisk(void) (dvd.c): whether a disc is in, from the library's state and, when it is idle
// or the cover was opened (states 0 and 8 by its jump table), the DI's cover register (0x04: the
// cover's interrupt or open bit set means no disc). Batman Begins asks every frame (some 51 cover
// register reads a second). The 2003-2005 build (15 games), checked by hash (small-data
// offsets, bl targets and the lis/addi pairs masked). The state as the SDK works it out (fatal
// error -1, pausing 8, no command or the dummy one 0, else the command's), then its own jump
// table says which answer: "TRUE", "FALSE" or the cover check (the targets at words 36, 38 and
// 40). A state outside the table runs the game's code.
namespace {
constexpr CodeShape kCheckDisk(62, "4b 5h 10h 15h 20-21h 30-31h 49h 55b", 0xc9f789bb43e26dc0, 0x202fcd7c10876fe1);
struct
{
    int state = -1;   // -1: not checked; 0: not this build; 1: it is
    uint32_t fatal = 0, pausing = 0, executing = 0, dummy = 0, table = 0, waiting = 0, f = 0;
} s_checkDisk;
}

// BOOL DVDCheckDisk(void)
PPC_OVERRIDE(DVDCheckDisk)
{
    auto& v = s_checkDisk;
    if (v.state < 0)
    {
        const uint32_t f = GameAddr(GA::DVDCheckDisk);
        v.state = f && !NoNative() && CodeIs(f, kCheckDisk);
        if (v.state)
        {
            v.f = f;
            v.fatal = Sda(ctx, f, 5);       // FatalErrorFlag
            v.pausing = Sda(ctx, f, 10);    // PausingFlag
            v.executing = Sda(ctx, f, 15);  // executing
            v.dummy = LisAddi(f, 20, 21);   // DummyCommandBlock
            v.table = LisAddi(f, 30, 31);   // the switch's jump table
            v.waiting = Sda(ctx, f, 49);    // (a cover check's other condition: a flag of the library's)
        }
        LOG_INFO("native DVD: DVDCheckDisk {}", v.state ? "natively" : "stays the game's");
    }
    if (!v.state)
    {
        PPC_ORIGINAL(DVDCheckDisk);
        return;
    }
    int32_t state;
    if (Read32(v.fatal)) state = -1;
    else if (Read32(v.pausing)) state = 8;
    else
    {
        const uint32_t cmd = Read32(v.executing);
        state = (cmd == 0 || cmd == v.dummy) ? 0 : (int32_t)Read32(cmd + 12);
    }
    const uint32_t idx = (uint32_t)(state + 1);
    const uint32_t target = idx <= 12 ? Read32(v.table + 4 * idx) : 0;
    if (target == v.f + 4 * 36)
        ctx.r[3] = 1;
    else if (target == v.f + 4 * 38)
        ctx.r[3] = 0;
    else if (target == v.f + 4 * 40)
    {
        const uint32_t cover = DI_Read32(0x04);
        ctx.r[3] = ((cover >> 2) & 1) || (cover & 1) ? 0 : Read32(v.waiting) ? 0 : 1;
    }
    else
        PPC_ORIGINAL(DVDCheckDisk);   // (a state the table doesn't send to one of those: the game's code)
}

// Another program in main.dol's place (game_addrs.h): its DVD library's functions are checked again there, not
// called at the old program's addresses
ON_PROGRAM_SWITCH(NativeDvdProgramSwitched)
{
    s_read = decltype(s_read){};
    s_irq = decltype(s_irq){};
    s_busy = decltype(s_busy){};
    s_audio = decltype(s_audio){};
    s_cbBusy = decltype(s_cbBusy){};
    s_checkDisk = decltype(s_checkDisk){};
}
