// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Where the pictures a game makes lie in its memory, asked in the numbers games and the graphics chip's registers use.
// cafe_tiles.h knows how the chip stores a picture; this is what the graphics files (cemu/) ask, and it always has an
// answer: what the chip's rules don't cover is reported once and treated as the nearest thing they do cover.
#include <cstddef>
#include <cstdint>

#include "cafe_tiles.h"

namespace cafe::surfaces
{
struct Surface
{
    uint32_t format, shape, mode;           // GX2SurfaceFormat, GX2SurfaceDim, GX2TileMode
    uint32_t width, height, depth;          // of level 0, in pixels; depth: slices, layers, or 6 per cube
    uint32_t aa = 0;                        // GX2AAMode: 0 to 3 for 1, 2, 4 or 8 samples
    bool isDepthBuffer = false, isShown = false;
};

// One level as it lies in memory. Sizes in elements: a pixel, or a block of 4 x 4 of them in the BC formats.
tiles::Level LevelOf(const Surface& surface, uint32_t level);
// The same for a level whose stored size the caller knows already (a copy command names it).
tiles::Level KnownLevel(uint32_t mode, uint32_t elementBits, uint32_t width, uint32_t height, uint32_t slices);
// Where a level from 1 up starts in the memory the levels share, in bytes. 0 for level 0, which has its own.
uint32_t LevelStart(const Surface& surface, uint32_t level);

// Where one slice of a level lies. Thick tiles hold four slices together: those four have the same place, and
// `inGroup` says which of them it is.
struct Slice { uint32_t start, bytes, inGroup; };
Slice SliceOf(const Surface& surface, uint32_t image, uint32_t mips, uint32_t level, uint32_t slice);

// Which of the memory's channels and banks come first, from a surface's `swizzle`.
struct Turns { uint32_t channel, bank; };
constexpr Turns TurnsOf(uint32_t swizzle) { return { swizzle >> 8 & 1, swizzle >> 9 & 3 }; }
constexpr bool IsThick(uint32_t mode) { return mode == 3 || mode == 7 || mode == 11 || mode == 13 || mode == 15; }

// Bytes from the level's start to one element.
uint32_t ElementAt(const tiles::Level& level, Turns turns, uint32_t x, uint32_t y, uint32_t slice);
// Copies the upper left `width` x `height` elements of a slice to plain rows, `stride` bytes apart, or back.
// False, and a message the first time, if the level hasn't got them.
bool CopyOut(const tiles::Level& level, Turns turns, uint32_t slice, uint32_t width, uint32_t height, const void* memory, void* rows, size_t stride);
bool CopyIn(const tiles::Level& level, Turns turns, uint32_t slice, uint32_t width, uint32_t height, void* memory, const void* rows, size_t stride);
}
