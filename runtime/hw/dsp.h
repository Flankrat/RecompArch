// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>

void DSP_PushMail(uint32_t mail, bool interrupt, uint64_t delayTicks);
void DSP_RaiseInterrupt();   // the DSP interrupts the CPU (DSPINT) now

// Nintendo's own DSP ucode (Dolphin's "Zelda"; hw/dsp_zelda.cpp): which games a ucode CRC is
// (nullptr: not one of them), start it (its greeting mails), and a mail from the CPU.
enum class DSPZeldaResult { None, NewUCode, Reset };
const char* DSPZelda_Version(uint32_t crc);
void DSPZelda_Start(uint32_t crc);
DSPZeldaResult DSPZelda_HandleMail(uint32_t mail);
void DSP_SetAISampleRate(uint32_t rate);

// A GameCube's audio RAM (16 MiB): filled by ARAM DMA, read by the DSP for sound samples.
constexpr uint32_t kAramSize = 0x01000000;
uint8_t* DSP_ARAM();

// The DSP library's mail functions done natively (the native sound layer's step 2,
// audio/native_dsp.cpp, docs/fully-native.md 2b): the same as the game's own DSPSendMailToDSP,
// DSPCheckMailToDSP, DSPCheckMailFromDSP and DSPReadMailFromDSP, which read and write the
// mailbox registers, but as calls into the DSP (its native mixer, or the DSP program it runs)
// instead of hardware register accesses.
void DSP_SendMail(uint32_t mail);   // the CPU's mail to the DSP, both halves
bool DSP_MailToDspPending();        // the DSP hasn't taken the CPU's mail yet
bool DSP_MailFromDspPending();      // the DSP has a mail for the CPU
uint32_t DSP_TakeMail();            // the DSP's mail (high half, then low half: that takes it)
uint64_t DSP_NativeMailCalls();     // how many of those calls the game made (native_report.txt)
