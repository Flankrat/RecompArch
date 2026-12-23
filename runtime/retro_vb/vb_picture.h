// SPDX-License-Identifier: GPL-3.0-or-later
// vb_picture.h: the Virtual Boy's two one-colour pictures made into one picture for a screen. Default: the left
// eye alone, in red, as the console's own colour. The rest are choices. When the hub shows two-eye pictures
// itself (cores-design SCREENS.md), it gets vb::Eye directly and this file is only for the standalone case.
#pragma once

#include <cstdint>
#include <vector>

namespace vb
{

enum class View
{
    kFlat,       // one eye, 384x224
    kSideBySide, // both, 768x224: 3D screens, headsets
    kGlasses,    // both in one, a colour each: red/blue or red/cyan glasses
};

struct PictureOptions
{
    View view = View::kFlat;
    uint32_t color = 0xFF0000;                               // 0xRRGGBB of the brightest dot; not for kGlasses
    uint32_t left_glass = 0xFF0000, right_glass = 0x0000FF;  // where both have a part of a colour, the brighter wins
    bool swap_eyes = false;                                  // flat: the right eye's picture
};

struct Picture
{
    int width = 0, height = 0;
    std::vector<uint32_t> pixels; // 0xFFRRGGBB
};

// left, right: vb::Eye(console, 0 and 1)
void MakePicture(const uint8_t* left, const uint8_t* right, const PictureOptions& options, Picture& out);

} // namespace vb
