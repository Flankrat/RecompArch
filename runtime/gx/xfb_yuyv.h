// SPDX-License-Identifier: GPL-3.0-or-later
// The XFB's YUYV pixels as RGBA, for a frame the CPU wrote straight into RAM (Render_PresentRamXFB).
// Kept in a header of its own so tools/hw_test can check the edges (an odd width) without the renderer.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>

// YUYV (Y0 U Y1 V per two pixels, BT.601 studio range, integer formulas) to RGBA words (0xAABBGGRR,
// alpha opaque): `out` holds w * h words, row after row. Each 4-byte group gives two pixels sharing
// their colour differences. For an odd width the last pixel of a row takes the first half of a
// group whose second half would be a pixel past the row (and past the buffer on the last row), so
// only that one pixel is written.
inline void XfbYuyvToRgba(const uint8_t* src, uint32_t w, uint32_t h, uint32_t* out)
{
    auto limitToByte = [](int value) { return (uint32_t)std::clamp(value, 0, 255); };
    auto pixelFrom = [&limitToByte](int luma, int blueDifference, int redDifference) {
        const int scaledLuma = 298 * (luma - 16);
        const uint32_t red = limitToByte((scaledLuma + 409 * redDifference + 128) >> 8);
        const uint32_t green = limitToByte((scaledLuma - 100 * blueDifference - 208 * redDifference + 128) >> 8);
        const uint32_t blue = limitToByte((scaledLuma + 516 * blueDifference + 128) >> 8);
        return 0xFF000000u | (blue << 16) | (green << 8) | red;
    };
    for (uint32_t row = 0; row < h; row++)
        for (uint32_t column = 0; column < w; column += 2)
        {
            const uint8_t* yuyvPair = src + ((size_t)row * w + column) * 2;
            const int blueDifference = (int)yuyvPair[1] - 128, redDifference = (int)yuyvPair[3] - 128;
            uint32_t* output = out + (size_t)row * w + column;
            output[0] = pixelFrom(yuyvPair[0], blueDifference, redDifference);
            if (column + 1 < w) output[1] = pixelFrom(yuyvPair[2], blueDifference, redDifference);
        }
}
