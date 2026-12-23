// SPDX-License-Identifier: GPL-3.0-or-later
#include "vb_picture.h"

#include <utility>

#include "vb_console.h"

namespace vb
{
namespace
{

// The console's brightness is light (twice as long lit is twice as much); a screen wants it as the power 1/2.2,
// here times 65535. Written out so that every PC and phone gives the same colours.
const uint16_t kForScreen[256] = {
    0, 5279, 7235, 8699, 9914, 10972, 11921, 12786, 13586, 14333, 15036, 15702, 16335, 16941, 17521, 18079,
    18617, 19138, 19641, 20130, 20605, 21067, 21517, 21956, 22385, 22804, 23215, 23616, 24010, 24396, 24775, 25147,
    25512, 25872, 26225, 26573, 26915, 27253, 27585, 27913, 28236, 28555, 28869, 29179, 29486, 29789, 30088, 30383,
    30676, 30964, 31250, 31533, 31812, 32089, 32363, 32634, 32902, 33168, 33431, 33692, 33950, 34206, 34460, 34712,
    34961, 35208, 35453, 35696, 35938, 36177, 36414, 36650, 36884, 37116, 37346, 37574, 37801, 38027, 38250, 38472,
    38693, 38912, 39130, 39346, 39561, 39774, 39986, 40197, 40406, 40614, 40821, 41027, 41231, 41434, 41636, 41837,
    42036, 42235, 42432, 42628, 42824, 43018, 43211, 43403, 43594, 43784, 43973, 44161, 44348, 44534, 44720, 44904,
    45087, 45270, 45451, 45632, 45812, 45991, 46170, 46347, 46524, 46699, 46875, 47049, 47222, 47395, 47567, 47738,
    47909, 48078, 48247, 48416, 48583, 48750, 48917, 49082, 49247, 49411, 49575, 49738, 49900, 50062, 50223, 50384,
    50543, 50703, 50861, 51019, 51177, 51334, 51490, 51646, 51801, 51956, 52110, 52263, 52416, 52569, 52721, 52872,
    53023, 53173, 53323, 53473, 53621, 53770, 53918, 54065, 54212, 54358, 54504, 54650, 54795, 54940, 55084, 55227,
    55371, 55513, 55656, 55798, 55939, 56080, 56221, 56361, 56501, 56640, 56779, 56918, 57056, 57194, 57331, 57468,
    57604, 57741, 57876, 58012, 58147, 58281, 58416, 58550, 58683, 58816, 58949, 59082, 59214, 59346, 59477, 59608,
    59739, 59869, 59999, 60129, 60258, 60387, 60516, 60644, 60772, 60900, 61028, 61155, 61281, 61408, 61534, 61660,
    61785, 61911, 62036, 62160, 62284, 62409, 62532, 62656, 62779, 62902, 63024, 63147, 63269, 63390, 63512, 63633,
    63754, 63874, 63995, 64115, 64235, 64354, 64473, 64592, 64711, 64830, 64948, 65066, 65183, 65301, 65418, 65535};

struct Colors
{
    uint32_t of[256];
    explicit Colors(uint32_t rgb)
    {
        for (int i = 0; i < 256; i++)
        {
            of[i] = 0xFF000000u;
            for (int shift = 0; shift < 24; shift += 8)
                of[i] |= (kForScreen[i] * (rgb >> shift & 0xFF) / 65535) << shift;
        }
    }
};

uint32_t Brighter(uint32_t a, uint32_t b) // channel by channel
{
    uint32_t v = 0xFF000000u;
    for (int shift = 0; shift < 24; shift += 8)
    {
        const uint32_t x = a >> shift & 0xFF, y = b >> shift & 0xFF;
        v |= (x > y ? x : y) << shift;
    }
    return v;
}

} // namespace

void MakePicture(const uint8_t* left, const uint8_t* right, const PictureOptions& options, Picture& out)
{
    if (options.swap_eyes)
        std::swap(left, right);
    out.width = options.view == View::kSideBySide ? 2 * kColumns : kColumns;
    out.height = kLines;
    out.pixels.resize((size_t)out.width * out.height);
    const Colors first(options.view == View::kGlasses ? options.left_glass : options.color);
    const Colors second(options.view == View::kGlasses ? options.right_glass : options.color);
    for (int y = 0; y < kLines; y++)
    {
        const uint8_t *l = left + y * kColumns, *r = right + y * kColumns;
        uint32_t* to = &out.pixels[(size_t)y * out.width];
        for (int x = 0; x < kColumns; x++)
        {
            to[x] = options.view == View::kGlasses ? Brighter(first.of[l[x]], second.of[r[x]]) : first.of[l[x]];
            if (options.view == View::kSideBySide)
                to[kColumns + x] = second.of[r[x]];
        }
    }
}

} // namespace vb
