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

// void DSPSendMailToDSP(u32 mail)
PPC_OVERRIDE(DSPSendMailToDSP)
{
    DSP_SendMail(ctx.r[3]);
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
