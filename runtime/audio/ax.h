// Copyright 2026 Flankrat
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

// The AX DSP microcode, emulated at a high level: Dolphin's AX HLE (ax_gc.cpp: GameCube,
// ax.cpp: Wii). hw/dsp.cpp calls these when the game boots AX and sends it command lists.

// Starts the microcode again (fresh state), as at a boot.
void AX_Reset();
// The CRC of the microcode the game uploaded: picks the AX version (Dolphin's UCode CRC).
void AX_SetUCodeCRC(uint32_t crc);
// Runs one command list (its physical address and size in 16-bit words).
void AX_ProcessCommandList(uint32_t addr, uint16_t sizeWords);
