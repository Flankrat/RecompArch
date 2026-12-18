// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// One row of a picture (RGBA8) into the GameCube/Wii XFB's YUYV: two pixels in four bytes, Y0 U
// Y1 V, U and V from the pair's average, as Dolphin's XFB encoder (VideoCommon
// TextureConversionShader.cpp WriteXFBEncoder: its constants from hardware tests, applied to
// colours 0..1 and divided by 256, the result stored as a byte). renderer.cpp WriteRamCopy
// writes display copies into RAM with it (the games Dolphin runs with XFBToTextureEnable off);
// tools/tests/test_xfb_encode.py checks it. An odd last pixel pairs with itself.
#include <algorithm>
#include <cmath>
#include <cstdint>

inline uint8_t XfbEncodeComponent(float r, float g, float b, float kr, float kg, float kb, float kw)
{
    // round(dot(colour, k) + k.w) / 256, to a byte as a render target stores it (x 255, rounded)
    const float v = std::round(r * kr + g * kg + b * kb + kw) / 256.0f;
    return (uint8_t)std::clamp(std::lround(v * 255.0f), 0L, 255L);
}

inline void XfbEncodeRow(const uint8_t* rgba, uint32_t w, uint8_t* yuyv)
{
    for (uint32_t x = 0; x < w; x += 2)
    {
        const uint8_t* p0 = rgba + x * 4;
        const uint8_t* p1 = rgba + std::min(x + 1, w - 1) * 4;
        const float r0 = p0[0] / 255.0f, g0 = p0[1] / 255.0f, b0 = p0[2] / 255.0f;
        const float r1 = p1[0] / 255.0f, g1 = p1[1] / 255.0f, b1 = p1[2] / 255.0f;
        const float ra = (r0 + r1) * 0.5f, ga = (g0 + g1) * 0.5f, ba = (b0 + b1) * 0.5f;
        yuyv[x * 2 + 0] = XfbEncodeComponent(r0, g0, b0, 66, 129, 25, 16);      // Y0
        yuyv[x * 2 + 1] = XfbEncodeComponent(ra, ga, ba, -38, -74, 112, 128);   // U
        yuyv[x * 2 + 2] = XfbEncodeComponent(r1, g1, b1, 66, 129, 25, 16);      // Y1
        yuyv[x * 2 + 3] = XfbEncodeComponent(ra, ga, ba, 112, -94, -18, 128);   // V
    }
}
