// SPDX-License-Identifier: GPL-3.0-or-later
// In the place of MesenCE's SNES/DSP/DspInterpolation.h, which holds the sound chip's own table and is never downloaded:
// the smoothing with weights of our own (snes/snes_smooth.h).
#pragma once
#include "mesen_rest.h"

class DspInterpolation
{
public:
    static int16_t Gauss(int32_t position, int16_t* samples, uint8_t at) // samples: a ring of 12, `at` is the oldest
    {
        static const struct Ready
        {
            SnesSmooth weights;
            Ready() { snes_smooth_prepare(&weights); }
        } ready;
        const uint32_t first = ((uint32_t)position >> 12) + at;
        const int16_t four[4] = {samples[first % 12], samples[(first + 1) % 12], samples[(first + 2) % 12], samples[(first + 3) % 12]};
        return (int16_t)snes_smooth(&ready.weights, (uint32_t)position & 0xFFF, four);
    }
    // MesenCE's other ways to smooth aren't taken over
    static int16_t Cubic(int32_t position, int16_t* samples, uint8_t at) { return Gauss(position, samples, at); }
    static int16_t Sinc(int32_t position, int16_t* samples, uint8_t at) { return Gauss(position, samples, at); }
};
