// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Modified for RecompArch (used here under GPL-2.0-or-later; see CREDITS.md): ported from Dolphin's
// Source/Core/Core/HW/StreamADPCM.cpp (the decoder unchanged; no save states, our types).
//
// Adapted from in_cube by hcs & destop
#include "stream_adpcm.h"

#include <algorithm>

namespace StreamADPCM
{
// one 4-bit sample: the predictor (q >> 4) weighs the last two outputs, the shift (q & 15)
// scales the nibble
static int16_t ADPDecodeSample(int32_t bits, int32_t q, int32_t& hist1, int32_t& hist2)
{
    int32_t hist = 0;
    switch (q >> 4)
    {
    case 0: hist = 0; break;
    case 1: hist = hist1 * 0x3c; break;
    case 2: hist = hist1 * 0x73 - hist2 * 0x34; break;
    case 3: hist = hist1 * 0x62 - hist2 * 0x37; break;
    }
    hist = std::clamp((hist + 0x20) >> 6, -0x200000, 0x1fffff);

    int32_t cur = (((int16_t)(bits << 12) >> (q & 0xf)) << 6) + hist;

    hist2 = hist1;
    hist1 = cur;

    cur >>= 6;
    cur = std::clamp(cur, -0x8000, 0x7fff);
    return (int16_t)cur;
}

void ADPCMDecoder::ResetFilter()
{
    m_histl1 = m_histl2 = m_histr1 = m_histr2 = 0;
}

void ADPCMDecoder::DecodeBlock(int16_t* pcm, const uint8_t* adpcm)
{
    for (int i = 0; i < SAMPLES_PER_BLOCK; i++)
    {
        uint8_t b = adpcm[i + (ONE_BLOCK_SIZE - SAMPLES_PER_BLOCK)];
        pcm[i * 2] = ADPDecodeSample(b & 0xf, adpcm[0], m_histl1, m_histl2);
        pcm[i * 2 + 1] = ADPDecodeSample(b >> 4, adpcm[1], m_histr1, m_histr2);
    }
}
}   // namespace StreamADPCM
