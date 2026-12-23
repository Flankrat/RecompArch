// SPDX-License-Identifier: GPL-3.0-or-later
// (the native layer's state about the game's code is kept per program: game_addrs.h)
#define PPC_OVERRIDE_MODE PER_PROGRAM
// The controllers layer's serial interface, natively (docs/fully-native.md: the controllers / SI
// layer).
//
// The SDK's SI library (SIBios.c) talks to the controller ports through the serial interface
// (0xCC006400): __SITransfer starts a command on a channel (the bytes through the I/O buffer at
// 0x80, the lengths and channel in the communication status register 0x34), and
// SIInterruptHandler takes the interrupts: a transfer complete (its CompleteTransfer copies the
// answer out of the I/O buffer, notes the error and the time; the next queued packet is started;
// the transfer's callback called; a port whose type is still "busy" asked again) and the
// controllers' polled input ready (SIGetResponseRaw takes each channel's two input words; once
// every polled channel has answered recently, the RDST handlers run: PAD's sampling). Games that
// probe their empty ports (Pokemon XD) made thousands of these register accesses a second.
//
// Natively the same steps run here against the runtime's SI (SI_Read32 / SI_Write32), with the
// library's own variables (Si: +68 the channel, +72 the poll register, +76/+80 the input length and
// buffer, +84 the callback, +88 the four types; the packets block: four 32-byte packets, their
// alarms at +128, the RDST handlers at +416, the input's VI lines at +480; the transfer and type
// times; the input buffers) and the game's own OS calls, VIGetCurrentLine, SITransfer and
// callbacks. The GameCube builds are taken, checked by hash (SIInterruptHandler and its
// CompleteTransfer, __SITransfer: 16 games of 2003-2005 and 6 of 2001-2002, whose Si block starts
// 68 bytes later; SIGetResponseRaw: 21), and the Wii SDK's SIInterruptHandler, CompleteTransfer and
// __SITransfer (two builds, 17 programs: native_si_wii.inc; SIGetResponseRaw's work done inside the
// handler, the packets block laid out otherwise); any other runs the game's. RECOMP_NO_NATIVE_SI:
// the game's own (a test aid).
#include "hw.h"
#include "../kernel/memory.h"
#include "../game_addrs.h"
#include "../cpu/code_shape.h"
#include "../cpu/cpu.h"
#include "../log.h"

#include <cstdlib>
#include <iterator>

namespace {

// The known builds (cpu/code_shape.h). What varies: the bl targets,
// the library's blocks' addresses (lis/addi) and the small-data offsets (r13)
constexpr CodeShape kSiIrq(209,
    "3-4h 9-10h 17b 34b 50b 56b 98h 104h 107h 111b 116b 125b", 0xcc98dd9dc2c3ec71, 0x7a9fae684f01506d);
constexpr CodeShape kSiComplete(191, "12h 16h 20b 22-23h 165b 167-168h", 0x192d4a62a6622fb5, 0x17d080450c7ac831);
constexpr CodeShape kSiTransfer(131, "1h 11h 12b 16b 117b", 0x7ac96bad8d8287a0, 0x5fee40c0b551bd38);
// The 2001-2002 builds (Melee, Sunshine, Star Fox Adventures, Animal Crossing, Clone Wars,
// 4x4 Evolution 2): the same code, but the library's Si block starts at its channel field (+68 in
// the later builds' block), so every Si field is 68 lower in their loads and stores
constexpr CodeShape kSiIrq2(209,
    "3-4h 9-10h 17b 34b 50b 56b 98h 104h 107h 111b 116b 125b", 0x09d590d7e6a9627e, 0xc0bbb96cbe98ab37);
constexpr CodeShape kSiComplete2(191, "12h 16h 20b 22-23h 165b 167-168h", 0xd1a0758143e8c384, 0x8c784da83a526c64);
// (Melee's: its epilogue scheduled otherwise, mtlr before the register restores, words 186-189)
constexpr CodeShape kSiCompleteMelee(191, "12h 16h 20b 22-23h 165b 167-168h", 0xa04c55f0cae62108, 0x541600c416797cf1);
constexpr CodeShape kSiTransfer2(131, "1h 11h 12b 16b 117b", 0xbfdd8a06fb1ad57d, 0xa889d23d3924467c);
constexpr CodeShape kSiResponse(53, "1h 5h 9b 17h 19h 26b", 0x66f52e1c3ab0b049, 0x9ee4cbc1d1fd0e47);

// The Wii SDK's SIInterruptHandler, CompleteTransfer and __SITransfer (two builds each)
#include "native_si_wii.inc"

constexpr uint32_t kCsr = 0x34, kSr = 0x38, kBuf = 0x80;   // SI registers (offsets from 0xCC006400)

uint32_t BlTarget(uint32_t at)
{
    const uint32_t bl = Read32(at);
    return at + (uint32_t)(((int32_t)(bl << 6)) >> 6 & ~3);
}

uint32_t LisAddi(uint32_t f, uint32_t hi, uint32_t lo)
{
    return (Read32(f + 4 * hi) << 16) + (uint32_t)(int16_t)(Read32(f + 4 * lo) & 0xFFFF);
}

// A game function called from here: up to six arguments and a 64-bit seventh (r9:r10); its result
// (r3, and r4 for a 64-bit one)
uint64_t CallGame(PPCContext& ctx, uint8_t* base, uint32_t fn, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0,
                  uint32_t d = 0, uint32_t e = 0, uint32_t g = 0, uint64_t h = 0)
{
    const uint32_t lr = ctx.lr;
    ctx.r[3] = a;
    ctx.r[4] = b;
    ctx.r[5] = c;
    ctx.r[6] = d;
    ctx.r[7] = e;
    ctx.r[8] = g;
    ctx.r[9] = (uint32_t)(h >> 32);
    ctx.r[10] = (uint32_t)h;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, fn);
    ctx.lr = lr;
    return ((uint64_t)(uint32_t)ctx.r[3] << 32) | (uint32_t)ctx.r[4];
}

bool NoNative() { return getenv("RECOMP_NO_NATIVE_SI") != nullptr; }

// The library's state, from its functions' code
struct SiVars
{
    int irq = -1, transfer = -1, response = -1;
    // SIInterruptHandler (with its CompleteTransfer)
    uint32_t si = 0, packets = 0, xferTime = 0, typeTime = 0, typeCmd = 0, getTypeCb = 0;
    uint32_t systemTime = 0, siTransferFn = 0, cancelAlarm = 0, currentLine = 0, responseFn = 0, lowTransferFn = 0;
    // __SITransfer
    uint32_t siT = 0, disableT = 0, restoreT = 0;
    // SIGetResponseRaw
    uint32_t inputs = 0, types = 0, disableR = 0, restoreR = 0;
    // Where the builds differ (the GameCube builds' values; the Wii SDK's set by its scan): the
    // types' place in Si (si + 88: after the callback; the Wii's one word further), the alarms'
    // place and size in the packets block, the handler's frame, the input's VI lines and the RDST
    // handlers in the packets block
    uint32_t typesOff = 88, alarmOff = 128, alarmStride = 40, frameSize = 72, vcountOff = 480, handlersOff = 416;
    // The Wii SDK's SIInterruptHandler does SIGetResponseRaw's work itself: its inputs and their
    // flags in the packets block, its own OSDisableInterrupts / OSRestoreInterrupts calls
    bool inlineResponse = false;
    uint32_t inputsOff = 0, validOff = 0, disableI = 0, restoreI = 0;
} s_si;

// The SDK's CompleteTransfer: the transfer acknowledged, its answer copied out of the I/O buffer,
// its error (a port that didn't answer is "no response" unless a type check is under way) or its
// time noted; the channel free again. Returns the channel's error bits (0: none)
uint32_t CompleteTransfer(PPCContext& ctx, uint8_t* base)
{
    const SiVars& v = s_si;
    const uint32_t si = v.si;
    const uint32_t csr = SI_Read32(kCsr);
    uint32_t sr = SI_Read32(kSr);
    SI_Write32(kCsr, (csr | 0x80000000) & ~1u);   // TCINT acknowledged, TSTART off
    const int32_t chan = (int32_t)Read32(si + 68);
    if (chan == -1) return sr;
    const uint64_t now = CallGame(ctx, base, v.systemTime);
    Write32(v.xferTime + 8 * (uint32_t)chan, (uint32_t)(now >> 32));
    Write32(v.xferTime + 8 * (uint32_t)chan + 4, (uint32_t)now);
    const uint32_t bytes = Read32(si + 76);
    uint32_t input = Read32(si + 80), i = 0;
    for (; i < bytes / 4; i++, input += 4) Write32(input, SI_Read32(kBuf + 4 * i));
    if (const uint32_t rest = bytes & 3)
    {
        const uint32_t word = SI_Read32(kBuf + 4 * i);
        for (uint32_t k = 0; k < rest; k++) Write8(input + k, (uint8_t)(word >> ((3 - k) * 8)));
    }
    if (SI_Read32(kCsr) & 0x20000000)   // COMERR
    {
        sr = (sr >> (8 * (3 - (uint32_t)chan))) & 0xF;
        const uint32_t type = si + v.typesOff + 4 * (uint32_t)chan;
        if ((sr & 8) && !(Read32(type) & 0x80)) Write32(type, 8);   // SI_ERROR_NO_RESPONSE
        if (sr == 0) sr = 4;   // SI_ERROR_COLLISION
    }
    else
    {
        const uint64_t t = CallGame(ctx, base, v.systemTime);
        Write32(v.typeTime + 8 * (uint32_t)chan, (uint32_t)(t >> 32));
        Write32(v.typeTime + 8 * (uint32_t)chan + 4, (uint32_t)t);
        sr = 0;
    }
    Write32(si + 68, 0xFFFFFFFF);
    return sr;
}

} // namespace

// static void SIInterruptHandler(__OSInterrupt interrupt, OSContext* context)
PPC_OVERRIDE(SIInterruptHandler)
{
    SiVars& v = s_si;
    if (v.irq < 0)
    {
        const uint32_t f = GameAddr(GA::SIInterruptHandler);
        const uint32_t complete = f ? BlTarget(f + 4 * 17) : 0;
        // the 2003-2005 build, or the 2001-2002 one (its Si address 68 past the later builds' base)
        const bool later = f && CodeIs(f, kSiIrq) && CodeIs(complete, kSiComplete);
        const bool early = f && !later && CodeIs(f, kSiIrq2) &&
                           (CodeIs(complete, kSiComplete2) || CodeIs(complete, kSiCompleteMelee));
        // the Wii SDK's (build A or B, its CompleteTransfer the same build)
        const bool wii = f && !later && !early &&
                         ((CodeIs(f, kSiIrqWiiA) && CodeIs(complete, kSiCompleteWiiA)) ||
                          (CodeIs(f, kSiIrqWiiB) && CodeIs(complete, kSiCompleteWiiB)));
        v.irq = !NoNative() && (later || early || wii);
        if (v.irq && wii)
        {
            // (by word index in both Wii builds; Si's address from its channel field, so the
            // native code's offsets are the later GameCube builds')
            v.packets = LisAddi(f, 6, 10);
            v.si = LisAddi(f, 15, 16) - 68;
            v.getTypeCb = LisAddi(f, 102, 106);
            v.typeCmd = (uint32_t)ctx.r[13] + (uint32_t)(int16_t)(Read32(f + 4 * 110) & 0xFFFF);
            v.systemTime = BlTarget(f + 4 * 37);
            v.lowTransferFn = BlTarget(f + 4 * 53);
            v.cancelAlarm = BlTarget(f + 4 * 59);
            v.siTransferFn = BlTarget(f + 4 * 118);
            v.currentLine = BlTarget(f + 4 * 123);
            v.disableI = BlTarget(f + 4 * 139);
            v.restoreI = BlTarget(f + 4 * 150);
            v.xferTime = LisAddi(complete, 18, 21);
            v.typeTime = LisAddi(complete, 170, 172);
            v.typesOff = 92;   // (Si +24)
            v.alarmOff = 192, v.alarmStride = 48, v.frameSize = 80;
            v.inlineResponse = true;
            v.inputsOff = 384, v.validOff = 416, v.vcountOff = 432, v.handlersOff = 448;
        }
        else if (v.irq)
        {
            v.packets = LisAddi(f, 3, 9);
            v.si = LisAddi(f, 4, 10) - (early ? 68 : 0);   // (the native code uses the later builds' offsets)
            v.getTypeCb = LisAddi(f, 98, 104);
            v.typeCmd = (uint32_t)ctx.r[13] + (uint32_t)(int16_t)(Read32(f + 4 * 107) & 0xFFFF);
            v.systemTime = BlTarget(f + 4 * 34);
            v.lowTransferFn = BlTarget(f + 4 * 50);
            v.cancelAlarm = BlTarget(f + 4 * 56);
            v.siTransferFn = BlTarget(f + 4 * 111);
            v.currentLine = BlTarget(f + 4 * 116);
            v.responseFn = BlTarget(f + 4 * 125);
            v.xferTime = LisAddi(complete, 22, 23);
            v.typeTime = LisAddi(complete, 167, 168);
        }
        LOG_INFO("native SI: SIInterruptHandler {}",
                 v.irq ? (early ? "natively (the 2001-2002 build)" : wii ? "natively (the Wii SDK's)" : "natively") : "stays the game's");
    }
    if (!v.irq)
    {
        PPC_ORIGINAL(SIInterruptHandler);
        return;
    }
    const uint32_t interrupt = (uint32_t)ctx.r[3], context = (uint32_t)ctx.r[4];
    // a stack frame of the library's size (72 bytes; the Wii's 80), so calls from here have one
    const uint32_t sp = (uint32_t)ctx.r[1], frame = sp - v.frameSize;
    Write32(frame, sp);
    ctx.r[1] = frame;
    const uint32_t si = v.si, packets = v.packets;
    const uint32_t reg = SI_Read32(kCsr);

    if ((reg & 0xC0000000) == 0xC0000000)   // a transfer complete (TCINT with its mask)
    {
        const int32_t chan = (int32_t)Read32(si + 68);
        const uint32_t sr = CompleteTransfer(ctx, base);
        const uint32_t callback = Read32(si + 84);
        Write32(si + 84, 0);
        // the next queued packet whose time has come: started (and its alarm cancelled)
        int32_t c = chan;
        for (int i = 0; i < 4; i++)
        {
            c = (c + 1) % 4;
            const uint32_t p = packets + 32 * (uint32_t)c;
            if ((int32_t)Read32(p) == -1) continue;
            const uint64_t now = CallGame(ctx, base, v.systemTime);
            const int64_t fire = (int64_t)(((uint64_t)Read32(p + 24) << 32) | Read32(p + 28));
            if ((int64_t)now < fire) continue;
            if ((uint32_t)(CallGame(ctx, base, v.lowTransferFn, Read32(p), Read32(p + 4), Read32(p + 8), Read32(p + 12),
                                    Read32(p + 16), Read32(p + 20)) >> 32))   // __SITransfer
            {
                CallGame(ctx, base, v.cancelAlarm, packets + v.alarmOff + v.alarmStride * (uint32_t)c);
                Write32(p, 0xFFFFFFFF);
            }
            break;
        }
        if (callback) CallGame(ctx, base, callback, (uint32_t)chan, sr, context);
        SI_Write32(kSr, SI_Read32(kSr) & (0x0F000000u >> (8 * (uint32_t)chan)));   // (the channel's errors cleared)
        // a port whose type is still "busy" (a type check started while a transfer ran): asked again
        const uint32_t type = si + v.typesOff + 4 * (uint32_t)chan;
        if (Read32(type) == 0x80 && (int32_t)Read32(packets + 32 * (uint32_t)chan) == -1 && (int32_t)Read32(si + 68) != chan)
        {
            const uint32_t perUs = (uint32_t)(((uint64_t)0x431BDE83u * (Read32(0x800000F8) >> 2)) >> 32) >> 15;
            CallGame(ctx, base, v.siTransferFn, (uint32_t)chan, v.typeCmd, 1, type, 3, v.getTypeCb, (uint64_t)((perUs * 65) >> 3));
        }
    }
    if ((reg & 0x18000000) == 0x18000000)   // the polled input is ready (RDSTINT with its mask)
    {
        const uint32_t lineNow = (uint32_t)(CallGame(ctx, base, v.currentLine) >> 32) + 1;   // VIGetCurrentLine() + 1
        const uint32_t poll = Read32(si + 72), x = (poll >> 16) & 0x3FF;
        const uint32_t vcounts = packets + v.vcountOff;
        for (uint32_t i = 0; i < 4; i++)
        {
            bool got;
            if (v.inlineResponse)
            {
                // the Wii SDK's: SIGetResponseRaw's steps here (its error check with interrupts
                // off; the channel's two input words, if it has them, into the packets block)
                const uint32_t enabled = (uint32_t)(CallGame(ctx, base, v.disableI) >> 32);
                const uint32_t sr = SI_Read32(kSr) >> (8 * (3 - i));
                const uint32_t type = si + v.typesOff + 4 * i;
                if ((sr & 8) && !(Read32(type) & 0x80)) Write32(type, 8);   // no response
                CallGame(ctx, base, v.restoreI, enabled);
                got = (sr & 0x20) != 0;   // RDST
                if (got)
                {
                    Write32(packets + v.inputsOff + 8 * i, SI_Read32(12 * i + 4));
                    Write32(packets + v.inputsOff + 8 * i + 4, SI_Read32(12 * i + 8));
                    Write32(packets + v.validOff + 4 * i, 1);
                }
            }
            else
                got = (uint32_t)(CallGame(ctx, base, v.responseFn, i) >> 32) != 0;
            if (got) Write32(vcounts + 4 * i, lineNow);
        }
        bool ready = true;
        for (uint32_t i = 0; i < 4 && ready; i++)
        {
            if (!(poll & (0x80u >> i))) continue;
            const uint32_t vc = Read32(vcounts + 4 * i);
            if (vc == 0 || vc + (x >> 1) < lineNow) ready = false;
        }
        if (ready)
        {
            for (uint32_t i = 0; i < 4; i++) Write32(vcounts + 4 * i, 0);
            for (uint32_t i = 0; i < 4; i++)
                if (const uint32_t h = Read32(packets + v.handlersOff + 4 * i)) CallGame(ctx, base, h, interrupt, context);
        }
    }
    ctx.r[1] = sp;
}

// static BOOL __SITransfer(s32 chan, void* output, u32 outputBytes, void* input, u32 inputBytes, SICallback callback)
PPC_OVERRIDE(__SITransfer)
{
    SiVars& v = s_si;
    if (v.transfer < 0)
    {
        const uint32_t f = GameAddr(GA::__SITransfer);
        const bool later = f && CodeIs(f, kSiTransfer);
        const bool early = f && !later && CodeIs(f, kSiTransfer2);   // (2001-2002)
        // the Wii SDK's (build A or B): the same steps, Si from its channel field as the early build
        const bool wii = f && !later && !early &&
                         (CodeIs(f, kSiTransferWiiA) || CodeIs(f, kSiTransferWiiB));
        v.transfer = !NoNative() && (later || early || wii);
        if (v.transfer && wii)
        {
            v.siT = LisAddi(f, 12, 13) - 68;
            v.disableT = BlTarget(f + 4 * 11);
            v.restoreT = BlTarget(f + 4 * 16);
        }
        else if (v.transfer)
        {
            v.siT = LisAddi(f, 1, 11) - (early ? 68 : 0);
            v.disableT = BlTarget(f + 4 * 12);
            v.restoreT = BlTarget(f + 4 * 16);
        }
        LOG_INFO("native SI: __SITransfer {}",
                 v.transfer ? (early ? "natively (the 2001-2002 build)" : wii ? "natively (the Wii SDK's)" : "natively") : "stays the game's");
    }
    if (!v.transfer)
    {
        PPC_ORIGINAL(__SITransfer);
        return;
    }
    const uint32_t chan = (uint32_t)ctx.r[3], output = (uint32_t)ctx.r[4], outBytes = (uint32_t)ctx.r[5],
                   input = (uint32_t)ctx.r[6], inBytes = (uint32_t)ctx.r[7], callback = (uint32_t)ctx.r[8];
    const uint32_t si = v.siT;
    const uint32_t enabled = (uint32_t)(CallGame(ctx, base, v.disableT) >> 32);
    if ((int32_t)Read32(si + 68) != -1)   // (a transfer under way)
    {
        CallGame(ctx, base, v.restoreT, enabled);
        ctx.r[3] = 0;
        return;
    }
    SI_Write32(kSr, SI_Read32(kSr) & (0x0F000000u >> (8 * chan)));
    Write32(si + 68, chan);
    Write32(si + 84, callback);
    Write32(si + 76, inBytes);
    Write32(si + 80, input);
    for (uint32_t i = 0; i < (outBytes + 3) / 4; i++) SI_Write32(kBuf + 4 * i, Read32(output + 4 * i));
    uint32_t csr = SI_Read32(kCsr);
    csr |= 0x80000000;   // TCINT (acknowledged)
    csr = (csr & ~0x40000000u) | (callback ? 0x40000000u : 0);   // TCINTMSK
    csr = (csr & ~0x007F0000u) | (((outBytes == 128 ? 0 : outBytes) & 0x7F) << 16);
    csr = (csr & ~0x00007F00u) | (((inBytes == 128 ? 0 : inBytes) & 0x7F) << 8);
    csr = (csr & ~6u) | ((chan << 1) & 6) | 1;   // the channel; TSTART
    SI_Write32(kCsr, csr);
    CallGame(ctx, base, v.restoreT, enabled);
    ctx.r[3] = 1;
}

// BOOL SIGetResponseRaw(s32 chan)
PPC_OVERRIDE(SIGetResponseRaw)
{
    SiVars& v = s_si;
    if (v.response < 0)
    {
        const uint32_t f = GameAddr(GA::SIGetResponseRaw);
        v.response = f && !NoNative() && CodeIs(f, kSiResponse);
        if (v.response)
        {
            v.inputs = LisAddi(f, 1, 5);
            v.types = LisAddi(f, 17, 19);
            v.disableR = BlTarget(f + 4 * 9);
            v.restoreR = BlTarget(f + 4 * 26);
        }
        LOG_INFO("native SI: SIGetResponseRaw {}", v.response ? "natively" : "stays the game's");
    }
    if (!v.response)
    {
        PPC_ORIGINAL(SIGetResponseRaw);
        return;
    }
    const uint32_t chan = (uint32_t)ctx.r[3];
    const uint32_t enabled = (uint32_t)(CallGame(ctx, base, v.disableR) >> 32);
    const uint32_t sr = SI_Read32(kSr) >> (8 * (3 - chan));
    if ((sr & 8) && !(Read32(v.types + 4 * chan) & 0x80)) Write32(v.types + 4 * chan, 8);   // no response
    CallGame(ctx, base, v.restoreR, enabled);
    if (sr & 0x20)   // RDST: the channel's two input words
    {
        Write32(v.inputs + 448 + 8 * chan, SI_Read32(12 * chan + 4));
        Write32(v.inputs + 452 + 8 * chan, SI_Read32(12 * chan + 8));
        Write32(v.inputs + 432 + 4 * chan, 1);
        ctx.r[3] = 1;
    }
    else
        ctx.r[3] = 0;
}

// u32 SISetXY(u32 x, u32 y) (SIBios.c): the serial interface's polling, its lines between polls
// (x) and polls a field (y), put in the library's copy of the poll register (Si.poll: its other
// bits, the ports' enables, kept) and written to the SI (0xCC006430). SISetSamplingRate calls it,
// and the VI retrace (SIRefreshSamplingRate) every time the video mode may have changed: some 58
// SI writes a second in nearly every game. The new poll value is returned. Two builds that write
// the register (21 GameCube games; 13 Wii games through the 0xCD006430 mirror), checked by
// hash: Si's lis/addi (its poll at +4) masked; the first SDK's SISetXY doesn't write it
namespace {
constexpr CodeShape kSetXY0(27, "7b 8-9h 20b", 0xbe29be336954cdfe, 0x4f16125dad9f05b6);
constexpr CodeShape kSetXY1(23, "7b 8h 10h 16b", 0x9703ed7c43b5c8ce, 0xe38d1a58be63ff4c);
}

PPC_OVERRIDE(SISetXY)
{
    static int state = -1;
    static uint32_t pollVar = 0;
    PROGRAM_STATICS(state, pollVar);   // (game_addrs.h: checked again in another program)
    if (state < 0)
    {
        const uint32_t f = GameAddr(GA::SISetXY);
        state = 0;
        if (f && !getenv("RECOMP_NO_NATIVE_SI"))
        {
            if (CodeIs(f, kSetXY0)) state = 1, pollVar = LisAddi(f, 8, 9) + 4;
            else if (CodeIs(f, kSetXY1)) state = 1, pollVar = LisAddi(f, 8, 10) + 4;
        }
        LOG_INFO("native SI: SISetXY {}", state ? "natively" : "stays the game's");
    }
    if (!state)
    {
        PPC_ORIGINAL(SISetXY);
        return;
    }
    const uint32_t poll = (((uint32_t)ctx.r[3] << 16) & 0xFFFF0000u) | (((uint32_t)ctx.r[4] << 8) & 0xFFFFFF00u);
    const uint32_t v = (Read32(pollVar) & 0xFC0000FFu) | poll;   // (the ports' enables and the VBlank copy kept)
    Write32(pollVar, v);
    SI_Write32(0x30, v);
    ctx.r[3] = v;
}

// void SISetSamplingRate(u32 msec) (SIBios.c): the controllers' sampling rate, 0-11 ms, kept
// (SamplingRate, small data) and turned into the poll register's lines and count from the
// library's table for the TV format (NTSC, MPAL and EURGB60 share one, PAL has its own at +48),
// the lines doubled when the VI runs at double clock (its clock select, 0xCC00206C, bit 0), then
// SISetXY (native). The VI retrace calls it (through SIRefreshSamplingRate) when the video mode
// may have changed: some 58 reads of the VI clock register a second in nearly every game. A TV
// format the library doesn't know (it reports it and uses rate 0) runs the game's code; the
// format is asked first (VIGetTvFormat, the game's own, no side effects). Three builds
// (GameCube: 21 games; Wii: 8 and 5), checked by hash: the table's lis/addi, SamplingRate
// and the calls by word index
namespace {
constexpr CodeShape kSamplingRate0(57, "8-9h 12b 13h 15b 32b 47b 49b", 0x7e9ecfc46f055874, 0x23826743b106fe1c);
constexpr CodeShape kSamplingRate1(54, "5-6h 12b 13h 15b 32b 44b 46b", 0x8f4ca5b952d65e39, 0xf8934e4c0b5188cb);
constexpr CodeShape kSamplingRate2(53, "5-6h 12b 13h 15b 31b 43b 45b", 0x018b435f22b9f799, 0x82c747e603ccdef7);

struct RateBuild
{
    const CodeShape* code;
    uint16_t hi, lo, rate, tvFormat, setXY;
};
const RateBuild kRateBuilds[] = {
    { &kSamplingRate0, 8, 9, 13, 15, 47 },
    { &kSamplingRate1, 5, 6, 13, 15, 44 },
    { &kSamplingRate2, 5, 6, 13, 15, 43 },
};
}

PPC_OVERRIDE(SISetSamplingRate)
{
    static int state = -1;
    static uint32_t tableAddr = 0, rateVar = 0, tvFormat = 0, setXY = 0;
    PROGRAM_STATICS(state, tableAddr, rateVar, tvFormat, setXY);   // (game_addrs.h: checked again in another program)
    if (state < 0)
    {
        state = 0;
        const uint32_t f = GameAddr(GA::SISetSamplingRate);
        for (const RateBuild& b : kRateBuilds)
            if (f && !NoNative() && CodeIs(f, *b.code))
            {
                tableAddr = LisAddi(f, b.hi, b.lo);
                rateVar = (uint32_t)ctx.r[13] + (uint32_t)(int16_t)(Read32(f + 4 * b.rate) & 0xFFFF);   // (stw rX,d(r13))
                tvFormat = BlTarget(f + 4 * b.tvFormat);
                setXY = BlTarget(f + 4 * b.setXY);
                state = 1;
                break;
            }
        LOG_INFO("native SI: SISetSamplingRate {}", state ? "natively" : "stays the game's");
    }
    if (!state)
    {
        PPC_ORIGINAL(SISetSamplingRate);
        return;
    }
    const uint32_t msec = (uint32_t)ctx.r[3] > 11 ? 11 : (uint32_t)ctx.r[3];
    const uint32_t sp = (uint32_t)ctx.r[1];
    Write32(sp - 32, sp);
    ctx.r[1] = sp - 32;   // (the library's frame for the calls)
    const uint32_t tv = (uint32_t)(CallGame(ctx, base, tvFormat) >> 32);
    if (tv != 0 && tv != 1 && tv != 2 && tv != 5)   // (a format the library reports: the game's code)
    {
        ctx.r[1] = sp;
        ctx.r[3] = msec;
        PPC_ORIGINAL(SISetSamplingRate);
        return;
    }
    Write32(rateVar, msec);
    const uint32_t xy = tableAddr + (tv == 1 ? 48 : 0) + msec * 4;
    const uint32_t factor = (VI_Read16(0x6C) & 1) ? 2 : 1;   // (the VI's double clock: twice the lines)
    CallGame(ctx, base, setXY, factor * Read16(xy), Read8(xy + 2));
    ctx.r[1] = sp;
}

// Another program in main.dol's place (game_addrs.h): its SI library's functions are checked again there, not
// called at the old program's addresses
ON_PROGRAM_SWITCH(NativeSiProgramSwitched)
{
    s_si = decltype(s_si){};
}
