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
