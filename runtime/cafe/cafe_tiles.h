// SPDX-License-Identifier: GPL-3.0-or-later
// Unit wiiu-addr: where the picture elements of a Wii U texture lie in memory. Only what callers see.
// Names, types and layout here are RecompArch's own. The numbers of Mode, Shape and the formats are fixed
// by the console's graphics API; they stand in wut's gx2/enum.h (zlib licence) and, for the modes and
// formats, in AMD's register lists (r600d.h, MIT).
#pragma once
#include <cstddef>
#include <cstdint>

namespace cafe::tiles
{
// An "element" is what is stored as one piece: a pixel, or a block of 4 x 4 pixels in the BC formats.
// Every width, height, x and y below counts elements unless it says pixels.

enum class Mode : uint8_t
{
    Linear = 0, LinearAligned = 1,
    Tiled1D = 2, Tiled1DThick = 3,
    Tiled2D = 4, Tiled2DThin2 = 5, Tiled2DThin4 = 6, Tiled2DThick = 7,
    Tiled2B = 8, Tiled2BThin2 = 9, Tiled2BThin4 = 10, Tiled2BThick = 11,
    Tiled3D = 12, Tiled3DThick = 13, Tiled3B = 14, Tiled3BThick = 15,
};
enum class Shape : uint8_t { D1 = 0, D2 = 1, D3 = 2, Cube = 3, D1Array = 4, D2Array = 5, D2Samples = 6, D2SamplesArray = 7 };

// How the graphics chip's memory is set up. The caller knows the console's values and passes them.
// Values other than the ones listed here give NotSupported.
struct Chip
{
    uint32_t channels;               // 1, 2, 4 or 8
    uint32_t banks;                  // 4 or 8
    uint32_t groupBytes;             // 256 or 512: bytes in one channel before the next one's turn
    uint32_t rowBytes;               // bytes in one row of a bank; only looked at in modes 7 and 13:
                                     // with a tile larger than it, the whole picture is stored in mode 4 or 12
    uint32_t splitBytes;             // most bytes of one tile's samples that stay together; only looked at in modes 4 and 12,
                                     // where it is a power of two and at least groupBytes if a tile is larger than it
    bool laterBankRule;              // of the two public rules for choosing a bank: false R600's, true the later R700 one
};

struct Picture
{
    uint32_t format;                 // GX2SurfaceFormat's number
    Shape shape;
    Mode mode;                       // for level 0; "default" was replaced by a real mode before
    uint32_t width, height;          // of level 0, in pixels; at most 8192. The height of D1 and D1Array
                                     // doesn't count, it is taken as 1
    uint32_t depth;                  // of level 0: slices of a D3 picture, layers of an array, 6 per cube; otherwise 1
    uint32_t levels;                 // 1 to 14; 1 if there are several samples
    uint32_t samples;                // 1, 2, 4 or 8 (not the API's code for it)
    bool isDepthBuffer;              // used as a depth buffer; in modes 3, 7 and 13 it is stored in mode 2, 4 or 12
    bool isShown;                    // copied to a screen (GX2_SURFACE_USE_SCAN_BUFFER): every level's width step is
                                     // at least 32 elements, in every mode
};

// One level of a picture as it lies in memory.
struct Level
{
    Mode mode;                       // the one this level really has; small levels from 1 up can have a simpler one
    uint32_t elementBits;            // 8 to 128
    uint32_t width, height, slices;  // stored, with what is added for alignment
    uint64_t bytes;                  // all slices and samples
    uint32_t startAlign;             // the level's address is a multiple of this, in bytes
    uint32_t widthStep, heightStep, sliceStep;       // the stored sizes are multiples of these
};

enum class Answer : uint8_t { Fine, BadPicture, NotSupported };

// Bits of one element; 0 for a number that isn't a format, and for NV12 (0x081), which has no single element.
uint32_t ElementBits(uint32_t format);
// Pixels along each side of an element: 1, or 4 in the BC formats.
uint32_t ElementSide(uint32_t format);

// Fills `out` only when the answer is Fine. A level that doesn't fit 32 bits of address is a BadPicture.
Answer DescribeLevel(const Chip& chip, const Picture& picture, uint32_t level, Level& out);

// Level 0 has a memory area of its own; levels 1 and up share a second one. Where `level` starts in its area, in bytes.
// Fills `start` only when the answer is Fine.
Answer LevelStart(const Chip& chip, const Picture& picture, uint32_t level, uint64_t& start);

// One place in a level. `channelTurn` and `bankTurn` shift which channel and bank come first (part of a texture's
// "swizzle"; 0 to channels - 1 and 0 to banks - 1; without effect in modes 0 to 3).
struct Place
{
    uint32_t x, y, slice, sample;
    uint32_t channelTurn, bankTurn;
};
// Bytes from the level's start to the first byte of that element. The place must lie inside the level's stored size.
// UINT64_MAX if it doesn't, if a turn is out of range, or if `level` is none that DescribeLevel gives for this chip.
uint64_t ElementOffset(const Chip& chip, const Level& level, bool isDepthBuffer, uint32_t samples, const Place& place);

// Copies a rectangle of one slice between the level's memory and plain rows, `stride` bytes apart, top row first.
// `memory` is the level's start and holds `memoryBytes`; nothing outside it is touched. False, and nothing copied, if
// the rectangle or the slice doesn't lie inside the level, or the memory is too small. The Place's x and y are the
// rectangle's corner. Also false where ElementOffset gives UINT64_MAX, for null pointers, and if rows would overlap
// (`stride` smaller than a row, with more than one row). An empty rectangle inside the level is true. `memory` counts
// as too small if it is smaller than the whole level.
bool CopyOut(const Chip& chip, const Level& level, bool isDepthBuffer, uint32_t samples, const Place& from, uint32_t width, uint32_t height,
             const uint8_t* memory, uint64_t memoryBytes, uint8_t* rows, size_t stride);
bool CopyIn(const Chip& chip, const Level& level, bool isDepthBuffer, uint32_t samples, const Place& to, uint32_t width, uint32_t height,
            uint8_t* memory, uint64_t memoryBytes, const uint8_t* rows, size_t stride);
}
