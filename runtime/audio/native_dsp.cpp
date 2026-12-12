// SPDX-License-Identifier: GPL-2.0-only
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

// Calls a game function from the runtime with one argument, the game's registers kept (as
// input/wpad_hle.cpp's CallGuest): its own stack frame below the caller's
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
PPC_OVERRIDE(DSPSendMailToDSP)
{
    // (only where the runtime sees the game's DSPAddTask calls: another task turns it off)
    const bool direct = GameAddr(GA::DSPAddTask) != 0;
    const uint32_t resume = GameAddr(GA::__AXDSPResumeCallback);
    if (DSP_SendMail(ctx.r[3], direct, resume != 0))
        CallGame(ctx, base, resume, 0);   // (its task argument: unused by AX)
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
    PPC_ORIGINAL(DSPAddTask);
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
PPC_OVERRIDE(AIGetDMAStartAddr)
{
    ctx.r[3] = (((uint32_t)DSP_Read16(0x30) << 16) & 0x03FF0000) | (DSP_Read16(0x32) & 0xFFE0);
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
PPC_OVERRIDE(__AI_SRC_INIT)
{
    const uint32_t v = AI_Read32(0x00);
    AI_Write32(0x00, (v & ~0x3u) | 0x20);   // (bit 5 resets the counter; bit 1 AFR 0 = 32 kHz; bit 0 stopped)
}
