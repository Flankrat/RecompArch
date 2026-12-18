// SPDX-License-Identifier: GPL-2.0-or-later
// (the native layer's state about the game's code is kept per program: game_addrs.h)
#define PPC_OVERRIDE_MODE PER_PROGRAM
// The native sound layer, step 2 (docs/fully-native.md 2b): the Nintendo SDK's DSP library mail
// functions as native calls. The game's own DSPSendMailToDSP, DSPCheckMailToDSP,
// DSPCheckMailFromDSP and DSPReadMailFromDSP read and write the DSP's mailbox registers
// (0xCC005000-0xCC005006), one register access each half of a mail. Every sound system talks to
// its DSP program through them: AX sends each audio frame's command list as two mails and waits
// for the DSP to take each one, JAudio and the DSP task manager (__DSPHandler, __DSP_exec_task,
// __DSP_boot_task) the same. Here they call the DSP directly (hw/dsp.h DSP_SendMail and the
// others): its native mixer, or the DSP program it runs, gets the mail as it would from the
// registers, so both paths behave the same, without the hardware register round trip.
//
// The build makes these names the runtime's only where the game's sound layer is "ready"
// (tools/native_layers.py: the DSP library named by its code, nothing else touching the DSP's
// registers; out/<ID>/native_names.json), so a game with code of its own on the DSP's registers
// keeps the game's functions.
#include "../hw/dsp.h"
#include "../hw/hw.h"
#include "../game_addrs.h"
#include "../log.h"
#include "../kernel/memory.h"

#include <format>

// Calls a game function from the runtime with one argument, the game's registers kept (as
// input/wpad_hle.cpp's RunRecompiledCallback): its own stack frame below the caller's
static void CallGame(PPCContext& ctx, uint8_t* base, uint32_t func, uint32_t r3)
{
    PPCContext saved = ctx;
    ctx.r[1] -= 0x100;
    ctx.r[3] = r3;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, func);
    ctx = saved;
}

// void DSPSendMailToDSP(u32 mail)
// Step 3: an audio frame ends with its last mail (hw/dsp.h direct); an AX game's when the runtime
// also knows its AX resume callback (__AXDSPResumeCallback, named by its code where the sound layer is
// ready): the native mixer has mixed it already, so instead of the DSP's "done" interrupt and the
// game's task manager calling it later, the callback runs now. It marks AX ready, so the audio
// interface's next request (__AXOutAiCallback) starts the next frame at once.
// The game's first DSP task (DSPAddTask): the sound task while it is the only one. Its request
// callback is read from it (DSPTaskInfo, dsp.h: req_cb at 0x34)
static uint32_t s_soundTask = 0;

PPC_OVERRIDE(DSPSendMailToDSP)
{
    // (only where the runtime sees the game's DSPAddTask calls: another task turns it off)
    const bool direct = GameAddr(GA::DSPAddTask) != 0;
    // Only AX's resume callback runs here, inside the game's own call that sent the mail: it
    // starts AX's next frame. MusyX's (TTYD's dspResumeCallback) runs the synthesizer's frame
    // callback unless that is the one running, and then clears the audio interface's pending
    // request without serving it: called from inside that callback (the one sending this mail),
    // an audio tick that came during it would be lost. On the hardware it runs after the
    // callback, from the DSP's interrupt, so MusyX keeps the task manager
    const uint32_t resume = GameAddr(GA::__AXDSPResumeCallback);
    // (the Wii microcode's DSP_SYNC can be left out when nothing answers it: the task has no
    // request callback, or one that only returns, as AX's own __AXDSPRequestCallback: a lone blr)
    const uint32_t req = s_soundTask ? Read32(s_soundTask + 0x34) : 0;
    const bool skipSync = !s_soundTask || req == 0 || Read32(req) == 0x4E800020;
    if (DSP_SendMail(ctx.r[3], direct, resume != 0, skipSync))
        CallGame(ctx, base, resume, s_soundTask);   // (the task, as the task manager passes it)
}

// void DSPAssertInt(void): the CPU's interrupt to the DSP (control register bit 1), which JAudio
// sends after every command (DSPSendCommands2); the other interrupt bits (0x08 AI, 0x20 ARAM,
// 0x80 DSP) are written as 0, which leaves them pending, as dsp.c does
PPC_OVERRIDE(DSPAssertInt)
{
    DSP_Write16(0x0A, (uint16_t)((DSP_Read16(0x0A) & ~0xA8) | 2));
}

// DSPTaskInfo* DSPAddTask(DSPTaskInfo* task): the game's own, counted (hw/dsp.h DSP_TaskAdded)
PPC_OVERRIDE(DSPAddTask)
{
    DSP_TaskAdded();
    if (!s_soundTask)
    {
        s_soundTask = ctx.r[3];
        DSP_SetSoundTask(s_soundTask);
        const uint32_t res = Read32(s_soundTask + 0x2C), ax = GameAddr(GA::__AXDSPResumeCallback);
        LOG_INFO("DSP: sound task {:08x}: resume callback {:08x}{}", s_soundTask, res,
                 ax ? (res == ax ? " (AX's)" : std::format(" (AX's is {:08x})", ax)) : "");
    }
    else
    {
        // (another task: frames go through the game's task manager from now on, hw/dsp.cpp)
        static int more = 0;
        PROGRAM_STATICS(more);   // (game_addrs.h: counted again in another program)
        if (++more <= 8)
            LOG_INFO("DSP: another task added: {:08x} (iram {:08x}, {} bytes)", ctx.r[3], Read32(ctx.r[3] + 0x0C),
                     Read32(ctx.r[3] + 0x10));
    }
    PPC_ORIGINAL(DSPAddTask);
}

// DSPTaskInfo* DSPAddPriorTask(DSPTaskInfo* task): JAudio's own task manager's sound task,
// kept for native_irq.cpp's answer to its mails (DSP_PriorTask)
static uint32_t s_priorTask = 0;
uint32_t DSP_PriorTask() { return s_priorTask; }
PPC_OVERRIDE(DSPAddPriorTask)
{
    if (!s_priorTask)
        LOG_INFO("DSP: JAudio's sound task {:08x}", ctx.r[3]);
    s_priorTask = ctx.r[3];
    PPC_ORIGINAL(DSPAddPriorTask);
}

// u32 DSPCheckMailToDSP(void): 1 while the DSP hasn't taken the CPU's last mail
PPC_OVERRIDE(DSPCheckMailToDSP)
{
    ctx.r[3] = DSP_MailToDspPending() ? 1 : 0;
}

// u32 DSPCheckMailFromDSP(void): 1 when the DSP has a mail for the CPU
PPC_OVERRIDE(DSPCheckMailFromDSP)
{
    ctx.r[3] = DSP_MailFromDspPending() ? 1 : 0;
}

// u32 DSPReadMailFromDSP(void): the DSP's mail, taken
PPC_OVERRIDE(DSPReadMailFromDSP)
{
    ctx.r[3] = DSP_TakeMail();
}

// ---- Step 4: the audio interface's DMA and the ARAM DMA (docs/fully-native.md 2b)
// The AI and AR libraries (ai.c, ar.c) program two DMA engines through the DSP block's
// registers: the audio DMA that plays a mixed buffer (0x30/0x32 its address, 0x36 its length
// and enable bit, 0x3A the blocks it has left) and the ARAM DMA that copies between main
// memory and the audio RAM (0x20-0x2A, busy bit 0x200 of the control register). Here they
// call the register handlers directly, in the order and with the values the library writes
// (hw/dsp.cpp DSP_Read16/DSP_Write16: the same state, the same events, the same interrupts
// when a buffer has played or a copy is done), without a hardware register access each. The
// interrupt handlers (__AIDHandler, __ARHandler, __DSPHandler) stay the game's: each one is
// the console's way of calling the game's callback, the audio tick a PC port would have too.

// void AIInitDMA(u32 start_addr, u32 length): the next buffer to play (32-byte blocks)
PPC_OVERRIDE(AIInitDMA)
{
    const uint32_t start = ctx.r[3], length = ctx.r[4];
    DSP_Write16(0x30, (uint16_t)((DSP_Read16(0x30) & 0xFC00) | (start >> 16)));
    DSP_Write16(0x32, (uint16_t)((DSP_Read16(0x32) & 0x001F) | (start & 0xFFFF)));
    DSP_Write16(0x36, (uint16_t)((DSP_Read16(0x36) & 0x8000) | ((length >> 5) & 0xFFFF)));
}

// void AIStartDMA(void) / void AIStopDMA(void): the audio DMA's enable bit
PPC_OVERRIDE(AIStartDMA)
{
    DSP_Write16(0x36, (uint16_t)(DSP_Read16(0x36) | 0x8000));
}
PPC_OVERRIDE(AIStopDMA)
{
    DSP_Write16(0x36, (uint16_t)(DSP_Read16(0x36) & ~0x8000));
}

// u32 AIGetDMABytesLeft(void), AIGetDMAStartAddr(void), AIGetDMALength(void),
// BOOL AIGetDMAEnableFlag(void)
PPC_OVERRIDE(AIGetDMABytesLeft)
{
    ctx.r[3] = (uint32_t)(DSP_Read16(0x3A) & 0x7FFF) << 5;
}
// (the high half's mask is the SDK's: the GameCube's 0x03FF0000, the RVL SDK's 0x1FFF0000; read
// once per program from the game's own function, its rlwimi's mask bits MB..ME; at file scope so
// another program in main.dol's place reads its own: NativeDspProgramSwitched)
static uint32_t s_aiStartMask = 0;   // (0: not read yet)
static uint32_t AiStartMask()
{
    uint32_t& mask = s_aiStartMask;
    if (mask) return mask;
    mask = 0x03FF0000;
    if (const uint32_t f = GameAddr(GA::AIGetDMAStartAddr))
        for (uint32_t a = f; a < f + 4 * 12; a += 4)
        {
            const uint32_t w = Read32(a);
            if (w == 0x4E800020) break;
            if ((w >> 26) == 20)   // rlwimi rA,rS,SH,MB,ME
            {
                const uint32_t mb = (w >> 6) & 31, me = (w >> 1) & 31;
                if (mb <= me) mask = (0xFFFFFFFFu >> mb) & (0xFFFFFFFFu << (31 - me));
                break;
            }
        }
    return mask;
}
PPC_OVERRIDE(AIGetDMAStartAddr)
{
    ctx.r[3] = (((uint32_t)DSP_Read16(0x30) << 16) & AiStartMask()) | (DSP_Read16(0x32) & 0xFFE0);
}
PPC_OVERRIDE(AIGetDMALength)
{
    ctx.r[3] = (uint32_t)(DSP_Read16(0x36) & 0x7FFF) << 5;
}
PPC_OVERRIDE(AIGetDMAEnableFlag)
{
    ctx.r[3] = (DSP_Read16(0x36) >> 15) & 1;
}

// void ARStartDMA(u32 type, u32 mainmem_addr, u32 aram_addr, u32 length): type 0 main memory
// to ARAM, 1 back; the copy is done when the length's low half is written (hw/dsp.cpp 0x2A)
PPC_OVERRIDE(ARStartDMA)
{
    const uint32_t type = ctx.r[3], mm = ctx.r[4], aram = ctx.r[5], length = ctx.r[6];
    DSP_Write16(0x20, (uint16_t)((DSP_Read16(0x20) & 0xFC00) | (mm >> 16)));
    DSP_Write16(0x22, (uint16_t)((DSP_Read16(0x22) & 0x001F) | (mm & 0xFFFF)));
    DSP_Write16(0x24, (uint16_t)((DSP_Read16(0x24) & 0xFC00) | (aram >> 16)));
    DSP_Write16(0x26, (uint16_t)((DSP_Read16(0x26) & 0x001F) | (aram & 0xFFFF)));
    DSP_Write16(0x28, (uint16_t)((DSP_Read16(0x28) & ~0x8000) | ((type << 15) & 0x8000)));
    DSP_Write16(0x28, (uint16_t)((DSP_Read16(0x28) & 0xFC00) | (length >> 16)));
    DSP_Write16(0x2A, (uint16_t)((DSP_Read16(0x2A) & 0x001F) | (length & 0xFFFF)));
}

// u32 ARGetDMAStatus(void): the ARAM DMA's busy bit (0x200 of the control register)
PPC_OVERRIDE(ARGetDMAStatus)
{
    ctx.r[3] = DSP_Read16(0x0A) & 0x200;
}

// void __AI_SRC_INIT(void): at boot (AIInit, and when the game changes the DSP's sample rate)
// the AI library syncs the audio interface's sample-rate converter: it starts the stream at
// 32 kHz, waits for the sample counter (AI 0x08) to tick, switches to 48 kHz, waits for the
// next tick, times the gap with OSGetTime and loops until it lands in the window it expects,
// then stops the stream (ai.c). On the console that is a hardware timing calibration; here the
// counter is our own, so its only lasting effect is the control register it leaves: the
// stream stopped at 32 kHz with the sample counter reset. That is written in one go instead of
// a busy loop of a few thousand register reads.
static void SrcInit()
{
    const uint32_t v = AI_Read32(0x00);
    AI_Write32(0x00, (v & ~0x3u) | 0x20);   // (bit 5 resets the counter; bit 1 AFR 0 = 32 kHz; bit 0 stopped)
}
PPC_OVERRIDE(__AI_SRC_INIT)
{
    SrcInit();
}

// ---- The audio interface's streaming and rate functions (ai.c), natively: the disc stream's
// volume, trigger, sample counter, play state and rate, and the DSP's output rate, as fields of
// the AI registers (0x00 control: bit 0 playing, 1 stream at 48 kHz, 5 counter reset, 6 DSP at
// 32 kHz; 0x04 volume: left in bits 0-7, right in 8-15; 0x08 sample counter; 0x0C trigger).
// What they set at boot (AIInit: volumes 0, trigger 0, counter reset, stream at 48 kHz, DSP at
// 32 kHz) and when a game starts or stops a disc stream, without a register access each.
static uint32_t AiField(uint32_t off, int shift, uint32_t mask) { return (AI_Read32(off) >> shift) & mask; }
static void AiSetField(uint32_t off, int shift, uint32_t mask, uint32_t v)
{
    AI_Write32(off, (AI_Read32(off) & ~(mask << shift)) | ((v & mask) << shift));
}

static uint32_t StreamVolLeft() { return AiField(0x04, 0, 0xFF); }
static uint32_t StreamVolRight() { return AiField(0x04, 8, 0xFF); }
static uint32_t StreamPlayState() { return AiField(0x00, 0, 1); }
static uint32_t StreamSampleRate() { return AiField(0x00, 1, 1); }   // (1: 48 kHz)
static uint32_t DspSampleRate() { return AiField(0x00, 6, 1) ^ 1; }  // (0: 32 kHz, AI_SAMPLERATE_32KHZ)

// void AISetStreamPlayState(u32 state)
static void SetStreamPlayState(uint32_t state)
{
    if (state == StreamPlayState()) return;
    if (StreamSampleRate() == 0 && state == 1)
    {
        // (starting a 32 kHz stream syncs the rate converter first, volumes muted meanwhile)
        const uint32_t l = StreamVolRight(), r = StreamVolLeft();   // (ai.c swaps them too)
        AiSetField(0x04, 8, 0xFF, 0);
        AiSetField(0x04, 0, 0xFF, 0);
        SrcInit();
        AiSetField(0x00, 5, 1, 1);
        AiSetField(0x00, 0, 1, 1);
        AiSetField(0x04, 0, 0xFF, l);
        AiSetField(0x04, 8, 0xFF, r);
        return;
    }
    AiSetField(0x00, 0, 1, state);
}

PPC_OVERRIDE(AIGetStreamSampleCount) { ctx.r[3] = AI_Read32(0x08); }
PPC_OVERRIDE(AIResetStreamSampleCount) { AI_Write32(0x00, (AI_Read32(0x00) & ~0x20u) | 0x20); }
PPC_OVERRIDE(AISetStreamTrigger) { AI_Write32(0x0C, ctx.r[3]); }
PPC_OVERRIDE(AIGetStreamTrigger) { ctx.r[3] = AI_Read32(0x0C); }
PPC_OVERRIDE(AIGetStreamPlayState) { ctx.r[3] = StreamPlayState(); }
PPC_OVERRIDE(AIGetStreamSampleRate) { ctx.r[3] = StreamSampleRate(); }
PPC_OVERRIDE(AIGetDSPSampleRate) { ctx.r[3] = DspSampleRate(); }
PPC_OVERRIDE(AISetStreamVolLeft) { AiSetField(0x04, 0, 0xFF, ctx.r[3]); }
PPC_OVERRIDE(AISetStreamVolRight) { AiSetField(0x04, 8, 0xFF, ctx.r[3]); }
PPC_OVERRIDE(AIGetStreamVolLeft) { ctx.r[3] = StreamVolLeft(); }
PPC_OVERRIDE(AIGetStreamVolRight) { ctx.r[3] = StreamVolRight(); }
PPC_OVERRIDE(AISetStreamPlayState) { SetStreamPlayState(ctx.r[3]); }

// void AISetDSPSampleRate(u32 rate): 32 kHz (0) syncs the rate converter, keeping the stream's
// rate and play state, volumes muted meanwhile
PPC_OVERRIDE(AISetDSPSampleRate)
{
    const uint32_t rate = ctx.r[3];
    if (rate == DspSampleRate()) return;
    AI_Write32(0x00, AI_Read32(0x00) & ~0x40u);
    if (rate != 0) return;
    const uint32_t l = StreamVolLeft(), r = StreamVolRight(), play = StreamPlayState(), afr = StreamSampleRate();
    AiSetField(0x04, 0, 0xFF, 0);
    AiSetField(0x04, 8, 0xFF, 0);
    SrcInit();
    AiSetField(0x00, 5, 1, 1);
    AiSetField(0x00, 1, 1, afr);
    AiSetField(0x00, 0, 1, play);
    AI_Write32(0x00, AI_Read32(0x00) | 0x40);
    AiSetField(0x04, 0, 0xFF, l);
    AiSetField(0x04, 8, 0xFF, r);
}

// void __AI_set_stream_sample_rate(u32 rate): the disc stream's rate, the rate converter
// synced, the DSP's rate bit and the play state kept
PPC_OVERRIDE(__AI_set_stream_sample_rate)
{
    const uint32_t rate = ctx.r[3];
    if (rate == StreamSampleRate()) return;
    const uint32_t play = StreamPlayState(), l = StreamVolLeft(), r = StreamVolRight();
    AiSetField(0x04, 8, 0xFF, 0);
    AiSetField(0x04, 0, 0xFF, 0);
    const uint32_t dspSrc = AI_Read32(0x00) & 0x40;
    AiSetField(0x00, 6, 1, 0);
    SrcInit();
    AI_Write32(0x00, AI_Read32(0x00) | dspSrc);
    AiSetField(0x00, 5, 1, 1);
    AiSetField(0x00, 1, 1, rate);
    SetStreamPlayState(play);
    AiSetField(0x04, 0, 0xFF, l);
    AiSetField(0x04, 8, 0xFF, r);
}

// ---- The OS's boot of the DSP (OSAudioSystem.c), natively
// __OSInitAudioSystem (OSInit, once at boot): sets the ARAM's size register, resets the DSP,
// takes its ROM's greeting, copies 32 bytes to the start of ARAM twice (the DSP's init code's
// work), lets the DSP run its init program, takes its "ready" mail (0x8054_4348), and halts and
// resets it again. The same register handlers in the same order; the waits that poll the
// hardware are the runtime's (an ARAM copy is finished at once, DSP_AramDmaFinish), and its
// fixed delay (OSGetTick) is left out. The DSP's init program is the runtime's (hw/dsp.cpp
// SetUCode INIT): main memory at 0x81000000, which the OS borrows for it and puts back, is left
// as it is. With the DSP at the instruction level (a sound program with no native mixer) the
// game's own runs: its waits need the DSP's own time.
static void WaitMailFromDsp()
{
    for (int i = 0; i < 100000 && !(DSP_Read16(0x04) & 0x8000); i++) {}
}
static void ResetDsp()
{
    DSP_Write16(0x0A, 0x8AC);
    DSP_Write16(0x0A, DSP_Read16(0x0A) | 1);
    for (int i = 0; i < 100000 && (DSP_Read16(0x0A) & 1); i++) {}
}
PPC_OVERRIDE(__OSInitAudioSystem)
{
    if (DSP_LleActive())
    {
        PPC_ORIGINAL(__OSInitAudioSystem);
        return;
    }
    DSP_Write16(0x12, 0x43);
    ResetDsp();
    DSP_Write16(0x00, 0);
    // (the ROM's greeting: taken)
    for (int i = 0; i < 100000 && ((((uint32_t)DSP_Read16(0x04) << 16) | DSP_Read16(0x06)) & 0x80000000); i++) {}
    for (int copy = 0; copy < 2; copy++)
    {
        DSP_Write32(0x20, 0x01000000);
        DSP_Write32(0x24, 0);
        DSP_Write32(0x28, 0x20);
        DSP_AramDmaFinish();
        DSP_Write16(0x0A, DSP_Read16(0x0A));   // (ARINT acknowledged: written back)
    }
    DSP_Write16(0x0A, DSP_Read16(0x0A) & ~0x800);   // (the init program runs)
    for (int i = 0; i < 1000000 && (DSP_Read16(0x0A) & 0x400); i++) {}
    DSP_Write16(0x0A, DSP_Read16(0x0A) & ~4);
    WaitMailFromDsp();
    const uint32_t ready = ((uint32_t)DSP_Read16(0x04) << 16) | DSP_Read16(0x06);
    if (ready != 0x80544348) LOG_WARN("DSP: boot: the init program's mail is {:08x}, not 80544348", ready);
    DSP_Write16(0x0A, DSP_Read16(0x0A) | 4);
    ResetDsp();
}

// __OSStopAudioSystem (OSResetSystem): stops the audio DMA, waits for the DSP's DMA and an ARAM
// copy to end, resets the DSP and takes its greeting
PPC_OVERRIDE(__OSStopAudioSystem)
{
    if (DSP_LleActive())
    {
        PPC_ORIGINAL(__OSStopAudioSystem);
        return;
    }
    DSP_Write16(0x0A, 0x804);
    DSP_Write16(0x36, DSP_Read16(0x36) & ~0x8000);
    DSP_AramDmaFinish();
    DSP_Write16(0x0A, 0x8AC);
    DSP_Write16(0x00, 0);
    for (int i = 0; i < 100000 && ((((uint32_t)DSP_Read16(0x04) << 16) | DSP_Read16(0x06)) & 0x80000000); i++) {}
    DSP_Write16(0x0A, DSP_Read16(0x0A) | 1);
    for (int i = 0; i < 100000 && (DSP_Read16(0x0A) & 1); i++) {}
}

// Another program in main.dol's place (game_addrs.h): the old program's sound tasks are gone with
// its code; the new one's first DSPAddTask / DSPAddPriorTask is its sound task
ON_PROGRAM_SWITCH(NativeDspProgramSwitched)
{
    s_soundTask = 0;
    s_priorTask = 0;
    s_aiStartMask = 0;   // (AIGetDMAStartAddr's mask: read again from the new program's function)
    DSP_ProgramSwitched();   // (hw/dsp.cpp's DSPAddTask count and sound task: the new program's own)
}
