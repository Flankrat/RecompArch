// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>

// Queue a mail from the DSP to the CPU. interrupt: the CPU gets a DSP interrupt for it, delayTicks
// scheduler ticks from now when no mail is waiting ahead of it, else when the CPU reads the mail
// ahead of it.
void DSP_PushMail(uint32_t mail, bool interrupt, uint64_t delayTicks);
void DSP_RaiseInterrupt();   // the DSP interrupts the CPU (DSPINT) now

// Nintendo's own DSP ucode (Dolphin's "Zelda"; hw/dsp_zelda.cpp): which games a ucode CRC is
// (nullptr: not one of them), start it (its greeting mails), and a mail from the CPU.
enum class DSPZeldaResult { None, NewUCode, Reset };
const char* DSPZelda_Version(uint32_t crc);
void DSPZelda_Start(uint32_t crc);
DSPZeldaResult DSPZelda_HandleMail(uint32_t mail);
void DSP_SetAISampleRate(uint32_t rate);   // the audio DMA's output rate (32000 or 48000), from AI_Write32

// A GameCube's audio RAM (16 MiB): filled by ARAM DMA, read by the DSP for sound samples.
constexpr uint32_t kAramSize = 0x01000000;
uint8_t* DSP_ARAM();

// The DSP library's mail functions done natively (the native sound layer's step 2,
// audio/native_dsp.cpp, docs/fully-native.md 2b): the same as the game's own DSPSendMailToDSP,
// DSPCheckMailToDSP, DSPCheckMailFromDSP and DSPReadMailFromDSP, which read and write the
// mailbox registers, but as calls into the DSP (its native mixer, or the DSP program it runs)
// instead of hardware register accesses.
// the CPU's mail to the DSP, both halves. direct (the native sound layer's step 3, hw/dsp.cpp):
// when this mail completes an audio frame for a native mixer, end the frame here, without the
// DSP's "done" mail and interrupt, while the game's sound task is its only DSP task (the caller
// sees the game's DSPAddTask calls: DSP_TaskAdded). axResume: the caller can run the AX
// library's (or the sound task's) resume callback; true when this mail ended an AX frame so, and the caller runs it.
// skipSync: nothing has to answer the Wii AX microcode's per-frame DSP_SYNC (the sound task's
// request callback is missing or only returns, as AX's own), so a direct frame leaves it out
bool DSP_SendMail(uint32_t mail, bool direct = false, bool axResume = false, bool skipSync = false);
void DSP_TaskAdded();               // the game added a DSP task (DSPAddTask)
bool DSP_DirectFrameEnd();          // (dsp_zelda.cpp) a frame of JAudio's ends without the DSP's mail
uint64_t DSP_DirectFrames();
// The game's first DSPAddTask (native_dsp.cpp). DSP_TakeYield: when the DSP's pending interrupt
// is the AX microcode's DSP_YIELD or DSP_SYNC for that, the only task, does the task manager's
// part (acknowledge, take the mail, for the yield answer "continue") and returns the task, with
// the offset of the callback the caller (native_irq.cpp) then runs (res_cb 0x2C, req_cb 0x34);
// else 0 and nothing changes. DSP_NativeYields: how many. RECOMP_AX_DIRECT=0: off.
void DSP_SetSoundTask(uint32_t task);
uint32_t DSP_TakeYield(uint32_t* callbackOffset);
// Another program in main.dol's place (audio/native_dsp.cpp's ON_PROGRAM_SWITCH): the old
// program's DSPAddTask count and sound task are forgotten, the new one's own are counted
void DSP_ProgramSwitched();
// The same for JAudio's own task manager (its "prior" task, DSPAddPriorTask): its microcode's
// DSP_FRAME_END (answered "continue", no callback) and DSP_SYNC (the request callback).
uint32_t DSP_TakeJAudioMail(uint32_t prior, uint32_t* callbackOffset);
uint32_t DSP_PriorTask();   // (audio/native_dsp.cpp: JAudio's DSPAddPriorTask's task, 0 if none)
uint64_t DSP_NativeYields();
bool DSP_InDirectAxFrame();         // (audio/ax.cpp) mixing an AX frame that ends without the task manager        // the frames ended so (native_report.txt)
void DSP_AramDmaFinish();           // (native_dsp.cpp) the ARAM copy under way done now (busy off, ARINT)
bool DSP_LleActive();               // the DSP runs at the instruction level (no native mixer)
bool DSP_MailToDspPending();        // the DSP hasn't taken the CPU's mail yet
bool DSP_MailFromDspPending();      // the DSP has a mail for the CPU
uint32_t DSP_TakeMail();            // the DSP's mail (high half, then low half: that takes it)
uint64_t DSP_NativeMailCalls();     // how many of those calls the game made (native_report.txt)
// Whether a saved sound program (the install's dsp_ucode/<crc>_<address>.bin) is one a native
// mixer plays (Ector CRC, hw/dsp.cpp NativeMixerFor); one that isn't runs recompiled
bool DSP_HasNativeMixer(const std::string& binPath);
