// SPDX-License-Identifier: GPL-3.0-or-later
// Unit wiiu-addr: where the picture elements of a Wii U texture lie in memory.
// "rule N" below is the line with that number in DESIGN.md, which names the public source of each rule.
#include "cafe_tiles.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <string_view>

namespace cafe::tiles
{
namespace
{
constexpr uint32_t kTileSide = 8;
constexpr uint32_t kTileArea = kTileSide * kTileSide;
constexpr uint32_t kThick = 4;             // slices in a tile of the thick modes
constexpr uint32_t kLargestSide = 8192;    // rule 12
constexpr uint32_t kMostLevels = 14;
constexpr uint32_t kStoredLimit = 65536;   // no stored size comes near it; keeps products inside 64 bits
constexpr uint64_t kNowhere = std::numeric_limits<uint64_t>::max();

// How a mode lays tiles out. Several modes share a kind and differ only in the thickness.
enum class Kind : uint8_t { Rows, Tiles, Fields, TurningFields, Unknown };

Kind KindOf(Mode mode)
{
    switch (mode)
    {
    case Mode::Linear:
    case Mode::LinearAligned: return Kind::Rows;
    case Mode::Tiled1D:
    case Mode::Tiled1DThick: return Kind::Tiles;
    case Mode::Tiled2D:
    case Mode::Tiled2DThick: return Kind::Fields;
    case Mode::Tiled3D:
    case Mode::Tiled3DThick: return Kind::TurningFields;
    default: return Kind::Unknown;
    }
}

bool IsThick(Mode mode)
{
    return mode == Mode::Tiled1DThick || mode == Mode::Tiled2DThick || mode == Mode::Tiled3DThick;
}

Mode ThinOf(Mode mode)
{
    switch (mode)
    {
    case Mode::Tiled1DThick: return Mode::Tiled1D;
    case Mode::Tiled2DThick: return Mode::Tiled2D;
    case Mode::Tiled3DThick: return Mode::Tiled3D;
    default: return mode;
    }
}

bool IsOneOf(uint32_t value, std::initializer_list<uint32_t> allowed)
{
    return std::find(allowed.begin(), allowed.end(), value) != allowed.end();
}

uint32_t Log2(uint32_t powerOfTwo) { return static_cast<uint32_t>(std::countr_zero(powerOfTwo)); }

uint64_t RoundUp(uint64_t value, uint64_t step) { return (value + step - 1) / step * step; }

// The order of the elements inside a tile: from bit 0 of an element's number up, which bit of x or y
// goes there. Rules 13 to 15 and 31.
std::string_view OrderInTile(uint32_t elementBytes, bool isDepthBuffer)
{
    if (isDepthBuffer)
        return "x0y0x1y1x2y2";
    switch (elementBytes)
    {
    case 1: return "x0x1x2y1y0y2";
    case 2: return "x0x1x2y0y1y2";
    case 4: return "x0x1y0x2y1y2";
    case 8: return "x0y0x1x2y1y2";
    default: return "y0x0x1x2y1y2";
    }
}

// `z` is the slice inside a thick tile; each has 64 numbers of its own, one slice after the other (rule 32).
uint32_t NumberInTile(std::string_view order, uint32_t x, uint32_t y, uint32_t z)
{
    uint32_t number = z * kTileArea;
    for (size_t i = 0; i + 1 < order.size(); i += 2)
    {
        const uint32_t axis = order[i] == 'x' ? x : y;
        number |= ((axis >> (order[i + 1] - '0')) & 1u) << (i / 2);
    }
    return number;
}

// What follows from the chip, the mode, the element's size and the samples alone, before any picture size.
struct Grid
{
    Kind kind = Kind::Unknown;
    bool thick = false;
    bool isDepthBuffer = false;
    bool laterBankRule = false;
    uint32_t elementBytes = 0;
    uint32_t samples = 1;
    uint32_t thickness = 1;
    uint32_t groupShift = 0, channelShift = 0, bankShift = 0;
    uint32_t tileBytes = 0;                // all samples and slices of one tile
    uint32_t partBytes = 0, parts = 1;     // what of a tile stays together, and how many such pieces there are
    uint32_t widthStep = 1, heightStep = 1;    // without what a screen asks for
    uint32_t startAlign = 1;

    uint32_t Channels() const { return 1u << channelShift; }
    uint32_t Banks() const { return 1u << bankShift; }
    bool HasFields() const { return kind == Kind::Fields || kind == Kind::TurningFields; }
};

Answer MakeGrid(const Chip& chip, Mode mode, uint32_t elementBytes, uint32_t samples, bool isDepthBuffer, Grid& out)
{
    if (!IsOneOf(chip.channels, {1, 2, 4, 8}) || !IsOneOf(chip.banks, {4, 8}) || !IsOneOf(chip.groupBytes, {256, 512}))
        return Answer::NotSupported;
    if (!IsOneOf(elementBytes, {1, 2, 4, 8, 16}) || !IsOneOf(samples, {1, 2, 4, 8}))
        return Answer::BadPicture;

    Grid grid;
    grid.kind = KindOf(mode);
    grid.thick = IsThick(mode);
    grid.isDepthBuffer = isDepthBuffer;
    grid.laterBankRule = chip.laterBankRule;
    grid.elementBytes = elementBytes;
    grid.samples = samples;
    grid.thickness = grid.thick ? kThick : 1;
    grid.groupShift = Log2(chip.groupBytes);
    grid.channelShift = Log2(chip.channels);
    grid.bankShift = Log2(chip.banks);
    grid.tileBytes = kTileArea * grid.thickness * elementBytes * samples;
    grid.partBytes = grid.tileBytes;

    if (grid.kind == Kind::Unknown)
        return Answer::NotSupported;
    if (grid.thick && samples > 1)                         // rule 23
        return Answer::BadPicture;
    if (samples > 1 && !grid.HasFields())
        return Answer::NotSupported;
    if (grid.thick && isDepthBuffer)
        return Answer::NotSupported;

    switch (grid.kind)
    {
    case Kind::Rows:                                       // rule 5; mode 0 rounds nothing (rule 29)
        if (mode == Mode::Linear)
            break;
        grid.widthStep = std::max(64u, chip.groupBytes / elementBytes);
        grid.startAlign = std::max(256u, chip.groupBytes);     // rule 9
        break;
    case Kind::Tiles:                                      // rule 6, 25
        grid.widthStep = std::max(kTileSide, kTileSide * chip.groupBytes / grid.tileBytes);
        grid.heightStep = kTileSide;
        grid.startAlign = std::max(256u, chip.groupBytes);     // rule 9
        break;
    default:                                               // rule 7, 25
        // No picture is stored that way (rule 34); only a level somebody else made up can ask for it.
        if (grid.thick && grid.tileBytes > chip.rowBytes)
            return Answer::NotSupported;
        if (!grid.thick && grid.tileBytes > chip.splitBytes)   // rule 22
        {
            // A part smaller than a group would leave holes in the lanes; no source shows one.
            if (chip.splitBytes < chip.groupBytes || !std::has_single_bit(chip.splitBytes))
                return Answer::NotSupported;
            grid.partBytes = chip.splitBytes;
            grid.parts = grid.tileBytes / chip.splitBytes;
        }
        grid.widthStep = std::max(kTileSide * chip.banks, kTileSide * chip.groupBytes * chip.banks / grid.tileBytes);
        grid.heightStep = kTileSide * chip.channels;
        // Rules 9 and 33. Rule 9's other bound, the bytes of one field, is never larger than what one width step holds.
        grid.startAlign = grid.widthStep * grid.heightStep / kTileArea * grid.partBytes;
        break;
    }
    out = grid;
    return Answer::Fine;
}

uint64_t LevelBytes(const Grid& grid, uint32_t width, uint32_t height, uint32_t slices)
{
    return uint64_t{width} * height * slices * grid.elementBytes * grid.samples;
}

// True if `level` is a level this grid can hold. Levels may come from anywhere, so nothing in them is taken for granted.
bool Holds(const Grid& grid, const Level& level)
{
    if (level.width == 0 || level.height == 0 || level.slices == 0)
        return false;
    if (level.width > kStoredLimit || level.height > kStoredLimit || level.slices > kStoredLimit)
        return false;
    if (level.width % grid.widthStep != 0 || level.height % grid.heightStep != 0 || level.slices % grid.thickness != 0)
        return false;
    return level.bytes == LevelBytes(grid, level.width, level.height, level.slices);
}

bool GridOf(const Chip& chip, const Level& level, bool isDepthBuffer, uint32_t samples, Grid& grid)
{
    if (level.elementBits % 8 != 0)
        return false;
    return MakeGrid(chip, level.mode, level.elementBits / 8, samples, isDepthBuffer, grid) == Answer::Fine && Holds(grid, level);
}

bool TurnsAllowed(const Grid& grid, const Place& place)
{
    return !grid.HasFields() || (place.channelTurn < grid.Channels() && place.bankTurn < grid.Banks());
}

uint32_t Bit(uint32_t value, uint32_t bit) { return (value >> bit) & 1u; }

// Rule 17. `tx` and `ty` count tiles, so bit 0 here is bit 3 of the element's x or y.
uint32_t ChannelOf(const Grid& grid, uint32_t tx, uint32_t ty)
{
    switch (grid.channelShift)
    {
    case 1: return Bit(tx ^ ty, 0);
    case 2: return (Bit(tx, 1) ^ Bit(ty, 0)) | (Bit(tx, 0) ^ Bit(ty, 1)) << 1;
    case 3:
        return (Bit(tx, 2) ^ Bit(ty, 0)) | (Bit(tx, 1) ^ Bit(tx, 2) ^ Bit(ty, 1)) << 1 | (Bit(tx, 0) ^ Bit(ty, 2)) << 2;
    default: return 0;
    }
}

uint32_t BankOf(const Grid& grid, uint32_t tx, uint32_t ty)
{
    const uint32_t fieldRow = ty >> grid.channelShift;
    const uint32_t later = grid.laterBankRule ? 1 : 0;
    if (grid.bankShift == 2)
        return (Bit(tx, 0) ^ Bit(fieldRow, 1)) | (Bit(tx, 1) ^ Bit(fieldRow, 0) ^ (later & Bit(tx, 2))) << 1;
    return (Bit(tx, 0) ^ Bit(fieldRow, 2)) | (Bit(tx, 1) ^ Bit(fieldRow, 1) ^ Bit(fieldRow, 2)) << 1 |
           (Bit(tx, 2) ^ Bit(fieldRow, 0) ^ (later & Bit(tx, 3))) << 2;
}

// Rule 18: an offset inside a lane, with room made for the numbers of the channel and the bank.
uint64_t Spread(const Grid& grid, uint64_t inLane)
{
    const uint64_t low = (uint64_t{1} << grid.groupShift) - 1;
    return (inLane & low) | (inLane & ~low) << (grid.channelShift + grid.bankShift);
}

// Finds tiles in one level. `slab` is the slice divided by the thickness.
class TileFinder
{
public:
    TileFinder(const Grid& grid, const Level& level, uint32_t slab, uint32_t channelTurn, uint32_t bankTurn)
        : grid_(grid), slab_(slab), channelTurn_(channelTurn), bankTurn_(bankTurn),
          tilesPerRow_(level.width / kTileSide), tilesPerSlab_(uint64_t{tilesPerRow_} * (level.height / kTileSide))
    {
        if (grid.kind == Kind::Fields)                     // rule 20
            bankTurn_ += (grid.Banks() / 2 - 1) * slab;
        else if (grid.kind == Kind::TurningFields)         // rules 27 and 36: what is too much for the channel goes to the bank
        {
            channelTurn_ += (grid.Channels() < 4 ? 1 : grid.Channels() / 2 - 1) * slab;
            bankTurn_ += channelTurn_ / grid.Channels();
        }
    }

    // Bytes from the level's start to the start of one part of a tile.
    uint64_t Start(uint32_t tx, uint32_t ty, uint32_t part) const
    {
        if (!grid_.HasFields())                            // rule 16
            return (slab_ * tilesPerSlab_ + uint64_t{ty} * tilesPerRow_ + tx) * grid_.tileBytes;

        const uint32_t fieldShift = grid_.channelShift + grid_.bankShift;
        const uint64_t field = uint64_t{ty >> grid_.channelShift} * (tilesPerRow_ >> grid_.bankShift) + (tx >> grid_.bankShift);
        const uint64_t slabInLane = part + uint64_t{grid_.parts} * slab_;     // rule 22
        const uint64_t inLane = (slabInLane * (tilesPerSlab_ >> fieldShift) + field) * grid_.partBytes;

        const uint32_t channel = (ChannelOf(grid_, tx, ty) ^ channelTurn_) & (grid_.Channels() - 1);
        const uint32_t bank = (BankOf(grid_, tx, ty) ^ bankTurn_ ^ (grid_.Banks() / 2 + 1) * part) & (grid_.Banks() - 1);
        return Spread(grid_, inLane) + (uint64_t{bank << grid_.channelShift | channel} << grid_.groupShift);
    }

private:
    const Grid& grid_;
    uint32_t slab_;
    uint32_t channelTurn_, bankTurn_;
    uint32_t tilesPerRow_;
    uint64_t tilesPerSlab_;
};

// Rule 21: bytes from a tile's start, before the tile is cut into parts and lanes.
uint32_t OffsetInTile(const Grid& grid, uint32_t number, uint32_t sample)
{
    if (grid.isDepthBuffer)
        return (number * grid.samples + sample) * grid.elementBytes;
    return sample * (grid.tileBytes / grid.samples) + number * grid.elementBytes;
}

uint64_t RowOffset(const Grid& grid, const Level& level, uint32_t x, uint32_t y, uint32_t slice)
{
    return ((uint64_t{slice} * level.height + y) * level.width + x) * grid.elementBytes;
}

// The 64 elements of one tile in one slice and one sample: which part each lies in, and how far from that part's start.
struct TilePlan
{
    std::array<uint32_t, kTileArea> part;
    std::array<uint64_t, kTileArea> offset;
    bool onePart = true;

    TilePlan(const Grid& grid, uint32_t slice, uint32_t sample)
    {
        const std::string_view order = OrderInTile(grid.elementBytes, grid.isDepthBuffer);
        for (uint32_t i = 0; i < kTileArea; ++i)
        {
            const uint32_t inTile = OffsetInTile(grid, NumberInTile(order, i % kTileSide, i / kTileSide, slice % grid.thickness), sample);
            part[i] = inTile / grid.partBytes;
            offset[i] = grid.HasFields() ? Spread(grid, inTile % grid.partBytes) : inTile;
            onePart = onePart && part[i] == part[0];
        }
    }
};

template <uint32_t Bytes, bool Out, typename Memory, typename Rows>
void MoveElement(Memory* memory, Rows* rows)
{
    if constexpr (Out)
        std::memcpy(rows, memory, Bytes);
    else
        std::memcpy(memory, rows, Bytes);
}

struct Rectangle
{
    uint32_t left, top, right, bottom;     // right and bottom are one past the end
};

template <uint32_t Bytes, bool Out, typename Memory, typename Rows>
void MoveTiles(const TileFinder& finder, const TilePlan& plan, const Rectangle& area, Memory* memory, Rows* rows, size_t stride)
{
    for (uint32_t ty = area.top / kTileSide; ty <= (area.bottom - 1) / kTileSide; ++ty)
    {
        const uint32_t firstY = std::max(area.top, ty * kTileSide), endY = std::min(area.bottom, (ty + 1) * kTileSide);
        for (uint32_t tx = area.left / kTileSide; tx <= (area.right - 1) / kTileSide; ++tx)
        {
            const uint32_t firstX = std::max(area.left, tx * kTileSide), endX = std::min(area.right, (tx + 1) * kTileSide);
            const uint64_t start = finder.Start(tx, ty, plan.part[0]);
            Rows* row = rows + (firstY - area.top) * stride + size_t{firstX - area.left} * Bytes;
            if (plan.onePart && endX - firstX == kTileSide)
            {
                for (uint32_t y = firstY; y < endY; ++y, row += y < endY ? stride : 0)
                {
                    const uint64_t* offsets = &plan.offset[(y % kTileSide) * kTileSide];
                    for (uint32_t i = 0; i < kTileSide; ++i)
                        MoveElement<Bytes, Out>(memory + start + offsets[i], row + size_t{i} * Bytes);
                }
                continue;
            }
            for (uint32_t y = firstY; y < endY; ++y, row += y < endY ? stride : 0)
                for (uint32_t x = firstX; x < endX; ++x)
                {
                    const uint32_t i = (y % kTileSide) * kTileSide + x % kTileSide;
                    const uint64_t from = plan.part[i] == plan.part[0] ? start : finder.Start(tx, ty, plan.part[i]);
                    MoveElement<Bytes, Out>(memory + from + plan.offset[i], row + size_t{x - firstX} * Bytes);
                }
        }
    }
}

template <bool Out, typename Memory, typename Rows>
bool Copy(const Chip& chip, const Level& level, bool isDepthBuffer, uint32_t samples, const Place& corner, uint32_t width,
          uint32_t height, Memory* memory, uint64_t memoryBytes, Rows* rows, size_t stride)
{
    Grid grid;
    if (!GridOf(chip, level, isDepthBuffer, samples, grid) || !TurnsAllowed(grid, corner))
        return false;
    if (corner.x > level.width || width > level.width - corner.x || corner.y > level.height || height > level.height - corner.y)
        return false;
    if (corner.slice >= level.slices || corner.sample >= samples || memoryBytes < level.bytes)
        return false;
    if (width == 0 || height == 0)
        return true;
    if (memory == nullptr || rows == nullptr)
        return false;
    // Rows that overlap, or end beyond the address space, can't be what the caller means.
    const size_t rowBytes = size_t{width} * grid.elementBytes;
    if (height > 1 && (stride < rowBytes || stride > (std::numeric_limits<size_t>::max() - rowBytes) / (height - 1)))
        return false;

    if (grid.kind == Kind::Rows)
    {
        for (uint32_t y = 0; y < height; ++y)
        {
            auto* place = memory + RowOffset(grid, level, corner.x, corner.y + y, corner.slice);
            if constexpr (Out)
                std::memcpy(rows + y * stride, place, rowBytes);
            else
                std::memcpy(place, rows + y * stride, rowBytes);
        }
        return true;
    }

    const TileFinder finder(grid, level, corner.slice / grid.thickness, corner.channelTurn, corner.bankTurn);
    const TilePlan plan(grid, corner.slice, corner.sample);
    const Rectangle area{corner.x, corner.y, corner.x + width, corner.y + height};
    switch (grid.elementBytes)
    {
    case 1: MoveTiles<1, Out>(finder, plan, area, memory, rows, stride); break;
    case 2: MoveTiles<2, Out>(finder, plan, area, memory, rows, stride); break;
    case 4: MoveTiles<4, Out>(finder, plan, area, memory, rows, stride); break;
    case 8: MoveTiles<8, Out>(finder, plan, area, memory, rows, stride); break;
    default: MoveTiles<16, Out>(finder, plan, area, memory, rows, stride); break;
    }
    return true;
}

// Whether a depth buffer of this format is one piece per element in a known order.
bool IsKnownDepth(uint32_t format) { return IsOneOf(format, {0x005, 0x80E, 0x011, 0x811, 0x81C}); }

// The height in pixels that counts (rule 35).
uint32_t HeightOf(const Picture& picture)
{
    return picture.shape == Shape::D1 || picture.shape == Shape::D1Array ? 1 : picture.height;
}

// The mode of the picture as a whole: thick tiles with fields only if one fits in a bank's row (rule 34).
Mode ModeOf(const Chip& chip, const Picture& picture, uint32_t elementBytes)
{
    // Rule 38: depth buffers in modes 3 and 7 are stored thin. Several samples there stay refused by MakeGrid (rule 23).
    if (picture.isDepthBuffer && picture.samples == 1 && (picture.mode == Mode::Tiled1DThick || picture.mode == Mode::Tiled2DThick))
        return ThinOf(picture.mode);
    // Rule 39: a depth buffer in mode 13 is the same depth buffer in mode 12, with any number of samples.
    if (picture.isDepthBuffer && picture.mode == Mode::Tiled3DThick)
        return ThinOf(picture.mode);
    const bool thickFields = picture.mode == Mode::Tiled2DThick || picture.mode == Mode::Tiled3DThick;
    // The other two conditions leave what MakeGrid refuses as it is.
    const bool becomesThin = thickFields && kTileArea * kThick * elementBytes > chip.rowBytes && picture.samples == 1 && !picture.isDepthBuffer;
    return becomesThin ? ThinOf(picture.mode) : picture.mode;
}

Answer CheckPicture(const Picture& picture)
{
    if (ElementBits(picture.format) == 0 || picture.shape > Shape::D2SamplesArray || picture.mode > Mode::Tiled3BThick)
        return Answer::BadPicture;
    if (picture.width == 0 || HeightOf(picture) == 0 || picture.depth == 0 || picture.levels == 0 || picture.levels > kMostLevels)
        return Answer::BadPicture;
    if (picture.width > kLargestSide || HeightOf(picture) > kLargestSide || picture.depth > kLargestSide)
        return Answer::BadPicture;
    if (!IsOneOf(picture.samples, {1, 2, 4, 8}))
        return Answer::BadPicture;

    const Shape shape = picture.shape;
    if ((shape == Shape::D1 || shape == Shape::D2 || shape == Shape::D2Samples) && picture.depth != 1)
        return Answer::BadPicture;
    if (shape == Shape::Cube && picture.depth % 6 != 0)
        return Answer::BadPicture;
    if (picture.samples > 1)
    {
        const bool flat = shape == Shape::D2 || shape == Shape::D2Array || shape == Shape::D2Samples || shape == Shape::D2SamplesArray;
        // Rule 39a: a depth buffer asked for in mode 12 or 13 may also be a D3 picture with several samples.
        const bool turningDepth = picture.isDepthBuffer && (picture.mode == Mode::Tiled3D || picture.mode == Mode::Tiled3DThick);
        if (!(flat || (turningDepth && shape == Shape::D3)) || picture.levels > 1)
            return Answer::BadPicture;
    }
    if (picture.isDepthBuffer && !IsKnownDepth(picture.format))
        return Answer::NotSupported;
    return Answer::Fine;
}

// Rule 2.
uint32_t SideOfLevel(uint32_t side, uint32_t level) { return level == 0 ? side : std::bit_ceil(std::max(1u, side >> level)); }
}

uint32_t ElementBits(uint32_t format)
{
    switch (format)
    {
    case 0x001: case 0x101: case 0x201: case 0x301:                 // 8
    case 0x002:                                                     // 4 4
        return 8;
    case 0x005: case 0x105: case 0x205: case 0x305: case 0x806:     // 16
    case 0x007: case 0x107: case 0x207: case 0x307:                 // 8 8
    case 0x008: case 0x00A: case 0x00B: case 0x00C:                 // 5 6 5, 5 5 5 1, 4 4 4 4, 1 5 5 5
        return 16;
    case 0x10D: case 0x30D: case 0x80E:                             // 32
    case 0x00F: case 0x10F: case 0x20F: case 0x30F: case 0x810:     // 16 16
    case 0x011: case 0x111: case 0x811:                             // 24 8
    case 0x816:                                                     // 11 11 10
    case 0x019: case 0x119: case 0x219: case 0x319:                 // 10 10 10 2
    case 0x01A: case 0x11A: case 0x21A: case 0x31A: case 0x41A:     // 8 8 8 8
    case 0x01B: case 0x11B:                                         // 2 10 10 10
        return 32;
    case 0x11C: case 0x81C:                                         // 32 and 8, 24 unused
    case 0x11D: case 0x31D: case 0x81E:                             // 32 32
    case 0x01F: case 0x11F: case 0x21F: case 0x31F: case 0x820:     // 16 16 16 16
    case 0x031: case 0x431: case 0x034: case 0x234:                 // BC1, BC4
        return 64;
    case 0x122: case 0x322: case 0x823:                             // 32 32 32 32
    case 0x032: case 0x432: case 0x033: case 0x433:                 // BC2, BC3
    case 0x035: case 0x235:                                         // BC5
        return 128;
    default: return 0;
    }
}

uint32_t ElementSide(uint32_t format)
{
    const uint32_t kind = format & 0x3F;
    return ElementBits(format) != 0 && kind >= 0x31 && kind <= 0x35 ? 4 : 1;
}

Answer DescribeLevel(const Chip& chip, const Picture& picture, uint32_t level, Level& out)
{
    if (level >= picture.levels)
        return Answer::BadPicture;
    if (const Answer checked = CheckPicture(picture); checked != Answer::Fine)
        return checked;

    const uint32_t elementBytes = ElementBits(picture.format) / 8;
    const uint32_t side = ElementSide(picture.format);
    const uint32_t width = (SideOfLevel(picture.width, level) + side - 1) / side;
    const uint32_t height = (SideOfLevel(HeightOf(picture), level) + side - 1) / side;
    // Rules 3 and 4.
    uint32_t slices = picture.depth;
    if (level > 0)
        slices = picture.shape == Shape::D3 ? SideOfLevel(picture.depth, level) : std::bit_ceil(picture.depth);

    Mode mode = Mode::Linear;
    Grid grid;
    const auto use = [&](Mode next) {
        mode = next;
        return MakeGrid(chip, mode, elementBytes, picture.samples, picture.isDepthBuffer, grid);
    };
    // The picture's own mode first: if that one isn't supported, no level is. Level 0 keeps it (rule 28).
    Answer answer = use(ModeOf(chip, picture, elementBytes));
    if (level > 0 && answer == Answer::Fine && grid.thick && slices < kThick)      // rule 26
        answer = use(ThinOf(mode));
    if (level > 0 && answer == Answer::Fine && grid.HasFields() && (width < grid.widthStep || height < grid.heightStep))    // rule 10
        answer = use(grid.thick ? Mode::Tiled1DThick : Mode::Tiled1D);
    if (answer != Answer::Fine)
        return answer;
    // Rule 37: a shown picture's width step is at least 32 in every mode, with the mode this level ended up in.
    const uint32_t widthStep = picture.isShown ? std::max(32u, grid.widthStep) : grid.widthStep;

    Level result{};
    result.mode = mode;
    result.elementBits = elementBytes * 8;
    result.width = static_cast<uint32_t>(RoundUp(width, widthStep));
    result.height = static_cast<uint32_t>(RoundUp(height, grid.heightStep));
    result.slices = static_cast<uint32_t>(RoundUp(slices, grid.thickness));
    result.bytes = LevelBytes(grid, result.width, result.height, result.slices);
    result.startAlign = grid.startAlign;
    result.widthStep = widthStep;
    result.heightStep = grid.heightStep;
    result.sliceStep = grid.thickness;
    if (result.bytes > std::numeric_limits<uint32_t>::max())
        return Answer::BadPicture;
    out = result;
    return Answer::Fine;
}

Answer LevelStart(const Chip& chip, const Picture& picture, uint32_t level, uint64_t& start)
{
    Level current;
    if (const Answer answer = DescribeLevel(chip, picture, level, current); answer != Answer::Fine)
        return answer;
    uint64_t place = 0;
    for (uint32_t before = 1; before < level; ++before)
    {
        Level earlier;
        if (const Answer answer = DescribeLevel(chip, picture, before, earlier); answer != Answer::Fine)
            return answer;
        place = RoundUp(place, earlier.startAlign) + earlier.bytes;
    }
    place = RoundUp(place, current.startAlign);
    if (place + current.bytes > std::numeric_limits<uint32_t>::max())
        return Answer::BadPicture;
    start = place;
    return Answer::Fine;
}

uint64_t ElementOffset(const Chip& chip, const Level& level, bool isDepthBuffer, uint32_t samples, const Place& place)
{
    Grid grid;
    if (!GridOf(chip, level, isDepthBuffer, samples, grid) || !TurnsAllowed(grid, place))
        return kNowhere;
    if (place.x >= level.width || place.y >= level.height || place.slice >= level.slices || place.sample >= samples)
        return kNowhere;
    if (grid.kind == Kind::Rows)
        return RowOffset(grid, level, place.x, place.y, place.slice);

    const std::string_view order = OrderInTile(grid.elementBytes, isDepthBuffer);
    const uint32_t inTile = OffsetInTile(grid, NumberInTile(order, place.x, place.y, place.slice % grid.thickness), place.sample);
    const TileFinder finder(grid, level, place.slice / grid.thickness, place.channelTurn, place.bankTurn);
    const uint64_t start = finder.Start(place.x / kTileSide, place.y / kTileSide, inTile / grid.partBytes);
    return start + (grid.HasFields() ? Spread(grid, inTile % grid.partBytes) : inTile);
}

bool CopyOut(const Chip& chip, const Level& level, bool isDepthBuffer, uint32_t samples, const Place& from, uint32_t width, uint32_t height,
             const uint8_t* memory, uint64_t memoryBytes, uint8_t* rows, size_t stride)
{
    return Copy<true>(chip, level, isDepthBuffer, samples, from, width, height, memory, memoryBytes, rows, stride);
}

bool CopyIn(const Chip& chip, const Level& level, bool isDepthBuffer, uint32_t samples, const Place& to, uint32_t width, uint32_t height,
            uint8_t* memory, uint64_t memoryBytes, const uint8_t* rows, size_t stride)
{
    return Copy<false>(chip, level, isDepthBuffer, samples, to, width, height, memory, memoryBytes, rows, stride);
}
}
