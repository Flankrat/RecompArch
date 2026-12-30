// SPDX-License-Identifier: GPL-3.0-or-later
// PNG and JPEG files into pixels, for the console's own decoders (../libs/pictures.cpp). Written from the public standards (PNG: ISO/IEC
// 15948 and RFC 1950/1951; JPEG: ITU-T T.81 and JFIF). Files come from games and may be damaged: everything in them is checked, and a
// file that ends early gives what was there.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ps3
{
struct PictureFile
{
    enum class Kind { None, Png, Jpeg } kind = Kind::None;
    uint32_t width = 0, height = 0;
    uint32_t parts = 0; // JPEG: 1 or 3 (4: CMYK, which isn't read). PNG: colours in the file: 1 grey or palette, 2 grey and alpha, 3, 4
    uint32_t depth = 8; // PNG: bits a colour
    uint8_t colour_type = 0; // PNG's own number: 0 grey, 2 colour, 3 palette, 4 grey with alpha, 6 colour with alpha
    bool interlaced = false;
    bool see_through = false;    // PNG: one colour, or entries of the palette, are (tRNS)
    std::vector<uint8_t> pixels; // red, green, blue, alpha, line by line from the top (only ReadPicture)
};
constexpr uint32_t kMostPictureSide = 8192; // no texture of the console is larger than 4096

bool ReadPictureHeader(const uint8_t* file, size_t size, PictureFile& to); // false: neither of the two, or nothing one could show
bool ReadPicture(const uint8_t* file, size_t size, PictureFile& to);       // the same with its pixels
// Where the file ends, if all of it is here; 0: more has to come (or it is neither of the two: then there is no use in waiting)
size_t PictureFileEnd(const uint8_t* file, size_t size);
} // namespace ps3
