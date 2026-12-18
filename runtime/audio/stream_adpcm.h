// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Modified for RecompArch (used here under GPL-2.0-or-later; see CREDITS.md): ported from Dolphin's
// Source/Core/Core/HW/StreamADPCM.h, without the save-state code.
//
// The GameCube disc drive's streaming audio (DTK, "disc track"): music a game plays straight
// off the disc through the AI, not through the DSP. It is 4-bit ADPCM in 32-byte blocks of
// 28 stereo samples: two header bytes (left, right: predictor in the high nibble, shift in
// the low) and 28 bytes of one nibble per channel.
#pragma once
#include <cstdint>

namespace StreamADPCM
{
constexpr int ONE_BLOCK_SIZE = 32;
constexpr int SAMPLES_PER_BLOCK = 28;

class ADPCMDecoder
{
public:
    // a new track: the prediction history starts again from silence
    void ResetFilter();
    // one block into 28 stereo samples (pcm: left, right, left, ... in host order)
    void DecodeBlock(int16_t* pcm, const uint8_t* adpcm);

private:
    int32_t m_histl1 = 0, m_histl2 = 0, m_histr1 = 0, m_histr2 = 0;
};
}   // namespace StreamADPCM
