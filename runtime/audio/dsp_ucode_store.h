// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// The DSP microcode a game uploads, saved for the build: the fully native mode recompiles each one
// into the game's code library (tools/dsp_recomp.py --freestanding, tools/build_generated.py), as
// recomp_discovered.txt brings code the interpreter ran into the next build. Saved once per
// microcode, in the installed game's data folder: dsp_ucode/<CRC-32>_<IRAM word address>.bin,
// the words big-endian, as the game uploads them (the CRC-32 is of those bytes, as
// tools/dsp_recomp.py and aot/dsp_aot.cpp compute it). Both DSP paths save: the high-level one
// (hw/dsp.cpp, when the game boots a microcode through the ROM) and the instruction-level one
// (dsp_lle, on every code DMA).
#include <cstdint>

void DspUcode_Save(const uint8_t* bigEndianWords, uint32_t bytes, uint16_t iramWord);
