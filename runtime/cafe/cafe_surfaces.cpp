// SPDX-License-Identifier: GPL-3.0-or-later
// The questions of cafe_surfaces.h, passed on to cafe_tiles.h.
#include "cafe_surfaces.h"

#include <algorithm>
#include <atomic>

#include "log.h"

namespace cafe::surfaces
{
namespace
{
constexpr uint32_t kSpecialLinear = 16;     // GX2_TILE_MODE_LINEAR_SPECIAL: rows, as mode 0
constexpr uint32_t kMostLevels = 14;
// The Wii U's graphics memory: 2 channels, 4 banks, 256 bytes in one channel before the next one's turn.
constexpr tiles::Chip kChip{ 2, 4, 256, 2048, 2048, false };

// The message for something odd, once for each number up to 63.
bool FirstTime(std::atomic<uint64_t>& seen, uint32_t number) { return !(seen.fetch_or(1ull << (number & 63)) >> (number & 63) & 1); }

uint32_t KnownFormat(uint32_t format)
{
    if (tiles::ElementBits(format)) return format;
    // (the upper bits say how a texel is read, not how it is stored; some numbers exist only as 0x8.., floating point)
    for (const uint32_t stored : { format & 0x3F, (format & 0x3F) | 0x800 })
        if (tiles::ElementBits(stored)) return stored;
    static std::atomic<uint64_t> seen;
    if (FirstTime(seen, format)) LOG_WARN("A game's picture has the unknown format {:#x}; it is taken for one of 32 bits", format);
    return 0x1A;
}
// The nearest mode whose layout is known; `known` false for one that isn't.
tiles::Mode ModeOf(uint32_t mode, bool& known)
{
    known = true;
    if (mode == kSpecialLinear) return tiles::Mode::Linear;
    mode &= 15;
    if (mode < 5 || mode == 7 || mode == 12 || mode == 13) return (tiles::Mode)mode;
    known = false;
    return IsThick(mode) ? tiles::Mode::Tiled2DThick : tiles::Mode::Tiled2D;
}
tiles::Picture PictureOf(const Surface& s)
{
    bool known;
    tiles::Picture p{};
    p.format = KnownFormat(s.format);
    p.shape = (tiles::Shape)(s.shape & 7);
    p.mode = ModeOf(s.mode, known);
    if (static std::atomic<uint64_t> seen; !known && FirstTime(seen, s.mode))
        LOG_WARN("A game's picture is stored in a way that isn't known yet (tile mode {}); it will look wrong", s.mode);
    // (games ask about pictures they haven't filled in yet)
    p.width = std::max(s.width, 1u);
    p.height = std::max(s.height, 1u);
    p.depth = std::max(s.depth, 1u);
    if (p.shape == tiles::Shape::D1 || p.shape == tiles::Shape::D2 || p.shape == tiles::Shape::D2Samples) p.depth = 1;
    if (p.shape == tiles::Shape::Cube) p.depth = (p.depth + 5) / 6 * 6;
    p.samples = 1u << std::min(s.aa, 3u);
    p.levels = p.samples > 1 ? 1 : kMostLevels;
    p.isDepthBuffer = s.isDepthBuffer;
    p.isShown = s.isShown;
    // a depth buffer or several samples where the chip isn't known to have them: taken as the plain picture
    tiles::Level level;
    if (p.isDepthBuffer && tiles::DescribeLevel(kChip, p, 0, level) == tiles::Answer::NotSupported) p.isDepthBuffer = false;
    if (p.samples > 1 && tiles::DescribeLevel(kChip, p, 0, level) == tiles::Answer::NotSupported)
    {
        if (static std::atomic<uint64_t> seen; FirstTime(seen, s.mode)) LOG_WARN("A game's picture has {} samples in tile mode {}, which isn't known; only one of them counts", p.samples, s.mode);
        p.samples = 1;
    }
    return p;
}
}

tiles::Level KnownLevel(uint32_t mode, uint32_t elementBits, uint32_t width, uint32_t height, uint32_t slices)
{
    bool known;
    tiles::Level level{};
    level.mode = ModeOf(mode, known);
    level.elementBits = elementBits;
    level.width = width;
    level.height = height;
    level.sliceStep = IsThick((uint32_t)level.mode) ? 4 : 1;
    level.slices = (std::max(slices, 1u) + level.sliceStep - 1) / level.sliceStep * level.sliceStep;
    level.bytes = (uint64_t)width * height * level.slices * (elementBits / 8);
    level.startAlign = kChip.groupBytes;
    level.widthStep = level.heightStep = 1;
    return level;
}

tiles::Level LevelOf(const Surface& surface, uint32_t level)
{
    const tiles::Picture p = PictureOf(surface);
    tiles::Level out{};
    if (surface.mode == kSpecialLinear)       // (made for the processor alone: no size is rounded for the chip, on no level)
    {
        const uint32_t side = std::max(tiles::ElementSide(p.format), 1u);
        const auto elements = [&](uint32_t pixels) { return (std::max(pixels >> std::min(level, 31u), 1u) + side - 1) / side; };
        const bool flat = p.shape == tiles::Shape::D1 || p.shape == tiles::Shape::D1Array;
        out = KnownLevel(surface.mode, tiles::ElementBits(p.format), elements(p.width), flat ? 1 : elements(p.height), p.shape == tiles::Shape::D3 ? p.depth >> std::min(level, 31u) : p.depth);
        out.startAlign = 1;
        return out;
    }
    if (tiles::DescribeLevel(kChip, p, level, out) == tiles::Answer::Fine) return out;
    static std::atomic<uint64_t> seen;
    if (FirstTime(seen, p.format))
        LOG_WARN("A game's picture can't be stored as it says: format {:#x}, {} x {} x {}, tile mode {}, level {}", surface.format, surface.width, surface.height, surface.depth, surface.mode, level);
    // (one row of mode 1, as wide as the chip lets such a row be: narrower ones aren't levels the tiles code holds)
    const uint32_t bits = tiles::ElementBits(p.format);
    return KnownLevel(1, bits, std::max(64u, kChip.groupBytes / std::max(bits / 8, 1u)), 1, 1);
}

uint32_t LevelStart(const Surface& surface, uint32_t level)
{
    uint64_t start = 0;
    if (level < 2 || tiles::LevelStart(kChip, PictureOf(surface), level, start) != tiles::Answer::Fine) return 0;
    return (uint32_t)start;
}

Slice SliceOf(const Surface& surface, uint32_t image, uint32_t mips, uint32_t level, uint32_t slice)
{
    const tiles::Level stored = LevelOf(surface, level);
    const uint32_t together = IsThick((uint32_t)stored.mode) ? 4 : 1;
    const uint32_t bytes = (uint32_t)(stored.bytes / std::max(stored.slices, 1u)) * together;
    return { (level ? mips + LevelStart(surface, level) : image) + slice / together * bytes, bytes, slice % together };
}

uint32_t ElementAt(const tiles::Level& level, Turns turns, uint32_t x, uint32_t y, uint32_t slice)
{
    if (x >= level.width || y >= level.height || slice >= level.slices) return 0;
    return (uint32_t)tiles::ElementOffset(kChip, level, false, 1, { x, y, slice, 0, turns.channel, turns.bank });
}

bool CopyOut(const tiles::Level& level, Turns turns, uint32_t slice, uint32_t width, uint32_t height, const void* memory, void* rows, size_t stride)
{
    if (tiles::CopyOut(kChip, level, false, 1, { 0, 0, slice, 0, turns.channel, turns.bank }, width, height, (const uint8_t*)memory, level.bytes, (uint8_t*)rows, stride)) return true;
    if (static std::atomic<uint64_t> seen; FirstTime(seen, (uint32_t)level.mode))
        LOG_WARN("A game's picture could not be read: {} x {} of {} x {}, slice {} of {}, tile mode {}", width, height, level.width, level.height, slice, level.slices, (int)level.mode);
    return false;
}

bool CopyIn(const tiles::Level& level, Turns turns, uint32_t slice, uint32_t width, uint32_t height, void* memory, const void* rows, size_t stride)
{
    if (tiles::CopyIn(kChip, level, false, 1, { 0, 0, slice, 0, turns.channel, turns.bank }, width, height, (uint8_t*)memory, level.bytes, (const uint8_t*)rows, stride)) return true;
    if (static std::atomic<uint64_t> seen; FirstTime(seen, (uint32_t)level.mode))
        LOG_WARN("A game's picture could not be written: {} x {} of {} x {}, slice {} of {}, tile mode {}", width, height, level.width, level.height, slice, level.slices, (int)level.mode);
    return false;
}
}
