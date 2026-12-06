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
