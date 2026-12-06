// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>

// HLE of the AX DSP microcode: the Wii version (ax.cpp) and, for a GameCube game, the
// GameCube one (ax_gc.cpp), which the AX_ functions hand over to.
void AX_Reset();
void AX_SetUCodeCRC(uint32_t crc);
void AX_ProcessCommandList(uint32_t addr, uint16_t sizeWords);

// the polyphase resampling coefficients (the DSP ROM's table), nullptr if there are none
const int16_t* AX_Coeffs();

// GameCube AX (ax_gc.cpp)
void AXGC_Reset();
void AXGC_SetUCodeCRC(uint32_t crc);
void AXGC_ProcessCommandList(uint32_t addr, uint16_t sizeWords);
