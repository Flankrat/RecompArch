// SPDX-License-Identifier: GPL-3.0-or-later
// Tests of cafe_tiles. Usage: tiles_test [--help | --speed | --answers]. Returns 0 if everything holds.
// Build: clang++ -std=c++20 -O1 -g -Wall -Wextra -fsanitize=address,undefined cafe_tiles.cpp tiles_test.cpp -o tiles_test
#include "cafe_tiles.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <random>
#include <string_view>
#include <tuple>
#include <vector>

using namespace cafe::tiles;

namespace
{
int g_checks = 0;
int g_failures = 0;

template <typename... Args>
void Expect(bool holds, const char* text, Args... args)
{
    ++g_checks;
    if (holds)
        return;
    if (++g_failures <= 40)
    {
        std::printf("FAILED: ");
        if constexpr (sizeof...(args) == 0)
            std::printf("%s", text);
        else
            std::printf(text, args...);
        std::printf("\n");
    }
}

constexpr uint64_t kNowhere = UINT64_MAX;

// The same numbers on every run, 32 bits at a time.
struct Random
{
    std::mt19937 engine{20261223};
    uint32_t operator()() { return static_cast<uint32_t>(engine()); }
};

Chip MakeChip(uint32_t channels, bool later = false, uint32_t banks = 4, uint32_t group = 256, uint32_t split = 2048)
{
    return Chip{channels, banks, group, 2048, split, later};
}

Picture Flat(uint32_t format, Mode mode, uint32_t width, uint32_t height)
{
    return Picture{format, Shape::D2, mode, width, height, 1, 1, 1, false, false};
}

uint64_t At(const Chip& chip, const Level& level, uint32_t x, uint32_t y, uint32_t slice = 0, uint32_t sample = 0, uint32_t samples = 1,
            bool depth = false, uint32_t channelTurn = 0, uint32_t bankTurn = 0)
{
    return ElementOffset(chip, level, depth, samples, Place{x, y, slice, sample, channelTurn, bankTurn});
}

void ExpectAt(uint64_t got, uint64_t wanted, const char* what)
{
    Expect(got == wanted, "%s: got %llu, wanted %llu", what, static_cast<unsigned long long>(got), static_cast<unsigned long long>(wanted));
}

// Numbers worked out by hand from radeon_span.c (places) and radeon_surface.c (sizes).
void TestByHand()
{
    Level level;
    const Chip two = MakeChip(2), twoLater = MakeChip(2, true), four = MakeChip(4);
    const Picture screen = Flat(0x01A, Mode::Tiled2D, 1280, 720);
    Expect(DescribeLevel(two, screen, 0, level) == Answer::Fine, "1280 x 720 mode 4");
    Expect(level.width == 1280 && level.height == 720 && level.bytes == 3686400 && level.startAlign == 2048, "its size");
    Expect(level.widthStep == 32 && level.heightStep == 16 && level.sliceStep == 1 && level.mode == Mode::Tiled2D, "its steps");
    ExpectAt(At(two, level, 0, 0), 0, "0,0");
    ExpectAt(At(two, level, 1, 0), 4, "1,0: x0 is bit 0");
    ExpectAt(At(two, level, 0, 1), 16, "0,1: y0 is bit 2");
    ExpectAt(At(two, level, 4, 0), 32, "4,0: x2 is bit 3");
    ExpectAt(At(two, level, 7, 7), 252, "7,7");
    ExpectAt(At(two, level, 8, 0), 768, "8,0: bank 1, channel 1");
    ExpectAt(At(two, level, 16, 0), 1024, "16,0: bank 2, channel 0");
    ExpectAt(At(two, level, 24, 0), 1792, "24,0: bank 3, channel 1");
    ExpectAt(At(two, level, 0, 8), 256, "0,8: bank 0, channel 1");
    ExpectAt(At(two, level, 0, 16), 82944, "0,16: field 40, bank 2");
    ExpectAt(At(two, level, 0, 32), 164352, "0,32: field 80, bank 1");
    ExpectAt(At(two, level, 32, 0), 2048, "32,0: field 1, bank 0 by R600's rule");
    ExpectAt(At(twoLater, level, 32, 0), 3072, "32,0: field 1, bank 2 by the later rule");
    ExpectAt(At(two, level, 0, 0, 0, 0, 1, false, 1, 3), 1792, "0,0 with channel turn 1, bank turn 3");
    ExpectAt(At(two, level, 8, 0, 0, 0, 1, false, 1, 0), 512, "8,0 with channel turn 1");

    Expect(DescribeLevel(four, screen, 0, level) == Answer::Fine && level.height == 736 && level.heightStep == 32, "four channels: 736 high");
    ExpectAt(At(four, level, 8, 0), 1536, "four channels 8,0: bank 1, channel 2");
    ExpectAt(At(four, level, 16, 0), 2304, "four channels 16,0: bank 2, channel 1");

    Expect(DescribeLevel(two, Flat(0x01A, Mode::Tiled1D, 1280, 720), 0, level) == Answer::Fine && level.startAlign == 256, "mode 2");
    ExpectAt(At(two, level, 8, 0), 256, "mode 2: 8,0");
    ExpectAt(At(two, level, 0, 8), 40960, "mode 2: 0,8");
    ExpectAt(At(two, level, 0, 0, 0, 0, 1, false, 1, 3), 0, "mode 2: turns do nothing");

    Picture depth = Flat(0x80E, Mode::Tiled1D, 1280, 720);
    depth.isDepthBuffer = true;
    Expect(DescribeLevel(two, depth, 0, level) == Answer::Fine, "depth buffer");
    ExpectAt(At(two, level, 0, 1, 0, 0, 1, true), 8, "depth 0,1: y0 is bit 1");
    ExpectAt(At(two, level, 2, 0, 0, 0, 1, true), 16, "depth 2,0: x1 is bit 2");
    ExpectAt(At(two, level, 4, 0, 0, 0, 1, true), 64, "depth 4,0: x2 is bit 4");

    struct Size { Mode mode; uint32_t channels, width, height, storedWidth, storedHeight; };
    for (const Size& s : {Size{Mode::Linear, 2, 854, 480, 854, 480}, Size{Mode::LinearAligned, 2, 854, 480, 896, 480},
                          Size{Mode::Tiled1D, 2, 854, 480, 856, 480}, Size{Mode::Tiled2D, 2, 854, 480, 864, 480},
                          Size{Mode::Tiled2D, 2, 1920, 1080, 1920, 1088}, Size{Mode::Tiled2D, 4, 1920, 1080, 1920, 1088},
                          Size{Mode::Tiled1D, 4, 1920, 1080, 1920, 1080}, Size{Mode::Tiled2D, 4, 640, 480, 640, 480}})
    {
        const Answer answer = DescribeLevel(MakeChip(s.channels), Flat(0x01A, s.mode, s.width, s.height), 0, level);
        Expect(answer == Answer::Fine && level.width == s.storedWidth && level.height == s.storedHeight, "size %u x %u in mode %d: %u x %u",
               s.width, s.height, static_cast<int>(s.mode), level.width, level.height);
    }
    Picture shown = Flat(0x01A, Mode::Tiled1D, 854, 480);
    shown.isShown = true;
    Expect(DescribeLevel(two, shown, 0, level) == Answer::Fine && level.width == 864 && level.widthStep == 32, "shown: step 32 in mode 2 too");

    // 256 x 256 with all levels: level 3 is the last one a field (32 x 16) fits in.
    Picture chain = Flat(0x01A, Mode::Tiled2D, 256, 256);
    chain.levels = 9;
    const uint64_t starts[] = {0, 0, 65536, 81920, 86016, 87040, 87296, 87552, 87808};
    for (uint32_t i = 0; i < 9; ++i)
    {
        uint64_t start = kNowhere;
        Expect(LevelStart(two, chain, i, start) == Answer::Fine && DescribeLevel(two, chain, i, level) == Answer::Fine, "level %u", i);
        ExpectAt(start, starts[i], "start of a level");
        Expect(level.mode == (i <= 3 ? Mode::Tiled2D : Mode::Tiled1D), "mode of level %u", i);
    }

    Expect(DescribeLevel(two, Flat(0x031, Mode::Tiled1D, 10, 10), 0, level) == Answer::Fine && level.width == 8 && level.bytes == 512, "BC1 10 x 10");
    Picture bc = Flat(0x031, Mode::Tiled1D, 100, 60);
    bc.levels = 3;
    Expect(DescribeLevel(two, bc, 1, level) == Answer::Fine && level.width == 16 && level.height == 8, "BC1 100 x 60, level 1: 64 x 32 pixels");

    Picture odd = Flat(0x01A, Mode::Tiled1D, 100, 100);
    odd.levels = 2;
    Expect(DescribeLevel(two, odd, 1, level) == Answer::Fine && level.width == 64 && level.height == 64, "level 1 of 100 x 100 is stored as 64 x 64");

    // From here on the rules rest on AMD's library for the next chips alone.
    Expect(DescribeLevel(two, Flat(0x01F, Mode::Tiled1D, 16, 16), 0, level) == Answer::Fine, "64 bits");
    ExpectAt(At(two, level, 1, 0), 8, "64 bits 1,0: x0 is bit 0");
    ExpectAt(At(two, level, 0, 1), 16, "64 bits 0,1: y0 is bit 1");
    ExpectAt(At(two, level, 2, 0), 32, "64 bits 2,0: x1 is bit 2");
    ExpectAt(At(two, level, 0, 2), 128, "64 bits 0,2: y1 is bit 4");
    Expect(DescribeLevel(two, Flat(0x823, Mode::Tiled1D, 16, 16), 0, level) == Answer::Fine, "128 bits");
    ExpectAt(At(two, level, 0, 1), 16, "128 bits 0,1: y0 is bit 0");
    ExpectAt(At(two, level, 1, 0), 32, "128 bits 1,0: x0 is bit 1");
    ExpectAt(At(two, level, 2, 0), 64, "128 bits 2,0: x1 is bit 2");
    Picture layers = Flat(0x01A, Mode::Tiled2D, 64, 64);
    layers.shape = Shape::D2Array;
    layers.depth = 3;
    Expect(DescribeLevel(two, layers, 0, level) == Answer::Fine && level.bytes == 49152, "three layers");
    ExpectAt(At(two, level, 0, 0, 1), 16896, "layer 1: bank 1");

    Picture samples = Flat(0x01A, Mode::Tiled2D, 64, 64);
    samples.samples = 4;
    Expect(DescribeLevel(two, samples, 0, level) == Answer::Fine && level.bytes == 65536 && level.startAlign == 8192, "four samples");
    ExpectAt(At(two, level, 0, 0, 0, 1, 4), 2048, "sample 1 of a colour");
    ExpectAt(At(two, level, 1, 0, 0, 0, 4), 4, "1,0, sample 0 of a colour");
    ExpectAt(At(two, level, 0, 0, 0, 1, 4, true), 4, "sample 1 of a depth");
    ExpectAt(At(two, level, 1, 0, 0, 0, 4, true), 16, "1,0, sample 0 of a depth");
    samples = Flat(0x01A, Mode::Tiled2D, 32, 16);
    samples.samples = 8;
    const Chip smallSplit = MakeChip(2, false, 4, 256, 1024);
    Expect(DescribeLevel(smallSplit, samples, 0, level) == Answer::Fine && level.bytes == 16384, "eight samples in two parts");
    ExpectAt(At(smallSplit, level, 0, 0, 0, 4, 8), 9728, "sample 4: second part, bank 3");

    Picture volume = Flat(0x001, Mode::Tiled1DThick, 8, 8);
    volume.shape = Shape::D3;
    volume.depth = 4;
    Expect(DescribeLevel(two, volume, 0, level) == Answer::Fine && level.bytes == 256 && level.sliceStep == 4, "thick tile");
    ExpectAt(At(two, level, 0, 0, 1), 64, "thick: z0 is bit 6");
    ExpectAt(At(two, level, 4, 0, 0), 4, "thick: x2 is bit 2");

    // Thick levels: with fewer than 4 slices they become thin, and smaller than a field they lose the fields.
    volume = Flat(0x01A, Mode::Tiled2DThick, 256, 64);
    volume.shape = Shape::D3;
    volume.depth = 8;
    volume.levels = 4;
    const Mode modes[] = {Mode::Tiled2DThick, Mode::Tiled2DThick, Mode::Tiled2D, Mode::Tiled1D};
    const uint32_t slices[] = {8, 4, 2, 1};
    for (uint32_t i = 0; i < 4; ++i)
        Expect(DescribeLevel(two, volume, i, level) == Answer::Fine && level.mode == modes[i] && level.slices == slices[i], "thick level %u: mode %d, %u slices", i,
               static_cast<int>(level.mode), level.slices);
    volume.width = 32;
    Expect(DescribeLevel(two, volume, 1, level) == Answer::Fine && level.mode == Mode::Tiled1DThick && level.slices == 4, "small thick level: mode 3");
}

// The console's own numbers, from ANSWERS.md. A4 is answer 4 there, A+ its section "Also found by the comparison".
struct Stored { Mode mode; uint32_t width, height, slices; uint64_t bytes, start; uint32_t startAlign, widthStep, heightStep; };
constexpr uint32_t kAny = UINT32_MAX;      // a number the answer doesn't give

void ExpectStored(const char* what, const Picture& picture, uint32_t number, const Stored& wanted)
{
    const Chip chip = MakeChip(2);
    Level level{};
    uint64_t start = 0;
    const bool fine = DescribeLevel(chip, picture, number, level) == Answer::Fine && LevelStart(chip, picture, number, start) == Answer::Fine;
    const auto same = [](uint64_t got, uint64_t asked) { return asked == kAny || got == asked; };
    Expect(fine && level.mode == wanted.mode && level.width == wanted.width && level.height == wanted.height && level.slices == wanted.slices &&
               same(level.bytes, wanted.bytes) && same(start, wanted.start) && same(level.startAlign, wanted.startAlign) &&
               same(level.widthStep, wanted.widthStep) && same(level.heightStep, wanted.heightStep),
           "%s, level %u: mode %d, %u x %u x %u, %llu bytes, start %llu, multiple %u, steps %u x %u", what, number, static_cast<int>(level.mode), level.width,
           level.height, level.slices, static_cast<unsigned long long>(level.bytes), static_cast<unsigned long long>(start), level.startAlign, level.widthStep,
           level.heightStep);
}

Picture Shaped(Shape shape, uint32_t format, Mode mode, uint32_t width, uint32_t height, uint32_t depth, uint32_t levels = 1)
{
    return Picture{format, shape, mode, width, height, depth, levels, 1, false, false};
}

void TestAnswers()
{
    using M = Mode;
    const Chip chip = MakeChip(2);
    Level level;

    // A1: level 0 keeps its mode.
    ExpectStored("A1 16 x 16", Flat(0x01A, M::Tiled2D, 16, 16), 0, {M::Tiled2D, 32, 16, 1, 2048, 0, 2048, 32, 16});
    ExpectStored("A1 33 x 16", Flat(0x01A, M::Tiled2D, 33, 16), 0, {M::Tiled2D, 64, 16, 1, kAny, 0, kAny, 32, 16});
    ExpectStored("A1 64 x 1", Flat(0x01A, M::Tiled2D, 64, 1), 0, {M::Tiled2D, 64, 16, 1, kAny, 0, kAny, 32, 16});
    ExpectStored("A1 0x001", Flat(0x001, M::Tiled2D, 1, 1), 0, {M::Tiled2D, 128, 16, 1, kAny, 0, kAny, 128, 16});
    ExpectStored("A1 0x806", Flat(0x806, M::Tiled2D, 50, 201), 0, {M::Tiled2D, 64, 208, 1, kAny, 0, 2048, 64, 16});
    ExpectStored("A1 0x823 cube", Shaped(Shape::Cube, 0x823, M::Tiled2D, 1, 1, 6), 0, {M::Tiled2D, 32, 16, 6, 49152, 0, 8192, 32, 16});
    ExpectStored("A1 mode 7", Shaped(Shape::D3, 0x007, M::Tiled2DThick, 4, 2, 8), 0, {M::Tiled2DThick, 32, 16, 8, 8192, 0, 4096, 32, 16});
    ExpectStored("A1 mode 12", Shaped(Shape::Cube, 0x122, M::Tiled3D, 20, 80, 6), 0, {M::Tiled3D, 32, 80, 6, kAny, 0, kAny, 32, 16});

    // A2: mode 0 rounds nothing.
    Picture picture = Flat(0x01A, M::Linear, 854, 480);
    picture.levels = 6;
    const Stored wide[] = {{M::Linear, 854, 480, 1, 1639680, 0, 1, 1, 1}, {M::Linear, 512, 256, 1, kAny, 0, 1, 1, 1},      {M::Linear, 256, 128, 1, kAny, 524288, 1, 1, 1},
                           {M::Linear, 128, 64, 1, kAny, 655360, 1, 1, 1}, {M::Linear, 64, 32, 1, kAny, 688128, 1, 1, 1}, {M::Linear, 32, 16, 1, kAny, 696320, 1, 1, 1}};
    for (uint32_t i = 0; i < std::size(wide); ++i)
        ExpectStored("A2 854 x 480", picture, i, wide[i]);
    picture = Flat(0x01A, M::Linear, 100, 60);
    picture.levels = 5;
    ExpectStored("A2 100 x 60", picture, 3, {M::Linear, 16, 8, 1, kAny, 10240, 1, 1, 1});
    ExpectStored("A2 100 x 60", picture, 4, {M::Linear, 8, 4, 1, kAny, 10752, 1, 1, 1});
    picture.format = 0x031;
    ExpectStored("A2 BC1", picture, 0, {M::Linear, 25, 15, 1, 3000, 0, 1, 1, 1});
    ExpectStored("A2 BC1", picture, 1, {M::Linear, 16, 8, 1, kAny, 0, 1, 1, 1});
    ExpectStored("A2 BC1", picture, 2, {M::Linear, 8, 4, 1, kAny, 1024, 1, 1, 1});
    ExpectStored("A2 BC1", picture, 3, {M::Linear, 4, 2, 1, kAny, 1280, 1, 1, 1});
    picture = Shaped(Shape::D3, 0x01A, M::Linear, 100, 60, 5, 3);
    ExpectStored("A2 D3", picture, 1, {M::Linear, 64, 32, 2, kAny, 0, 1, 1, 1});
    ExpectStored("A2 D3", picture, 2, {M::Linear, 32, 16, 1, kAny, 16384, 1, 1, 1});

    // A2, A3: layers as given at level 0, a power of two above.
    for (const M mode : {M::Linear, M::Tiled2D})
        for (const auto& [shape, layers, above] : {std::tuple{Shape::D2Array, 5u, 8u}, {Shape::D2Array, 3u, 4u}, {Shape::Cube, 6u, 8u}})
        {
            picture = Shaped(shape, 0x01A, mode, 128, 64, layers, 2);
            ExpectStored("A3 layers", picture, 0, {mode, 128, 64, layers, kAny, 0, kAny, kAny, kAny});
            ExpectStored("A3 layers", picture, 1, {mode, 64, 32, above, kAny, 0, kAny, kAny, kAny});
        }

    // A4 to A6: depth buffers.
    picture = Flat(0x80E, M::Linear, 64, 64);
    picture.isDepthBuffer = true;
    ExpectStored("A4 mode 0", picture, 0, {M::Linear, 64, 64, 1, 16384, 0, 1, 1, 1});
    picture.mode = M::LinearAligned;
    ExpectStored("A4 mode 1", picture, 0, {M::LinearAligned, 64, 64, 1, 16384, 0, 256, 64, 1});
    for (const uint32_t format : {0x011u, 0x811u, 0x80Eu})
        for (const M mode : {M::Tiled1D, M::Tiled2D})
        {
            picture.format = format, picture.mode = mode;
            Expect(DescribeLevel(chip, picture, 0, level) == Answer::Fine && level.elementBits == 32 && level.bytes == 16384, "A5 a depth buffer of 32 bits");
            ExpectAt(At(chip, level, 1, 0, 0, 0, 1, true), 4, "A5 1,0");
            ExpectAt(At(chip, level, 0, 1, 0, 0, 1, true), 8, "A5 0,1");
        }
    picture.format = 0x81C;
    ExpectStored("A6 0x81C", picture, 0, {M::Tiled2D, 64, 64, 1, 32768, 0, 4096, 32, 16});
    Expect(DescribeLevel(chip, picture, 0, level) == Answer::Fine, "A6");
    ExpectAt(At(chip, level, 1, 0, 0, 0, 1, true), 8, "A6 1,0");
    ExpectAt(At(chip, level, 0, 1, 0, 0, 1, true), 16, "A6 0,1");
    for (const bool depth : {true, false})
    {
        picture.mode = M::Tiled1D, picture.isDepthBuffer = depth;
        Expect(DescribeLevel(chip, picture, 0, level) == Answer::Fine, "A6 mode 2");
        const uint64_t inTile[2][6] = {{8, 32, 64, 16, 128, 256}, {8, 32, 128, 16, 64, 256}};
        for (uint32_t i = 0; i < 3; ++i)
        {
            ExpectAt(At(chip, level, 1u << i, 0, 0, 0, 1, depth), inTile[depth ? 1 : 0][i], "A6 mode 2, x");
            ExpectAt(At(chip, level, 0, 1u << i, 0, 0, 1, depth), inTile[depth ? 1 : 0][3 + i], "A6 mode 2, y");
        }
    }

    // A7: a shown picture.
    picture = Flat(0x01A, M::Linear, 854, 480);
    picture.isShown = true;
    ExpectStored("A7 854 x 480", picture, 0, {M::Linear, 864, 480, 1, 1658880, 0, 1, 32, 1});
    picture = Flat(0x001, M::Linear, 101, 60);
    picture.isShown = true;
    picture.levels = 5;
    ExpectStored("A7 0x001", picture, 0, {M::Linear, 128, 60, 1, kAny, 0, 1, 32, 1});
    ExpectStored("A7 0x001", picture, 4, {M::Linear, 32, 4, 1, kAny, kAny, 1, 32, 1});
    picture.format = 0x031;
    ExpectStored("A7 BC1", picture, 0, {M::Linear, 32, 15, 1, kAny, 0, 1, 32, 1});
    // A7 as corrected after round 2 (rule 37): a step of at least 32 in every mode and on every level; steps of 32 or more stay.
    picture = Flat(0x01A, M::Tiled1D, 854, 480);
    picture.isShown = true;
    ExpectStored("A7c 854 x 480 mode 2", picture, 0, {M::Tiled1D, 864, 480, 1, 1658880, 0, 256, 32, 8});
    picture.width = 1280, picture.height = 720;
    ExpectStored("A7c 1280 x 720 mode 2", picture, 0, {M::Tiled1D, 1280, 720, 1, 3686400, 0, 256, 32, 8});
    picture = Flat(0x01A, M::Tiled1D, 27, 674);
    picture.isShown = true, picture.levels = 2;
    ExpectStored("A7c 27 x 674 mode 2", picture, 1, {M::Tiled1D, 32, 512, 1, 65536, 0, kAny, 32, kAny});
    picture = Shaped(Shape::Cube, 0x031, M::Tiled2D, 499, 241, 6, 4);
    picture.isShown = true;
    ExpectStored("A7c BC1 cube mode 4", picture, 3, {M::Tiled1D, 32, 8, 8, 16384, kAny, kAny, 32, kAny});
    for (const uint32_t depth : {1u, 8u, 100u, 511u})
    {
        picture = Shaped(Shape::D3, 0x820, M::Tiled3DThick, 810, 650, depth, 9);
        picture.isShown = true;
        ExpectStored("A7c 0x820 D3 mode 13", picture, 8, {M::Tiled1D, 32, 8, 1, 2048, kAny, kAny, 32, kAny});
    }
    for (const M mode : {M::Linear, M::LinearAligned, M::Tiled1D, M::Tiled2D, M::Tiled1DThick, M::Tiled2DThick, M::Tiled3D, M::Tiled3DThick})
        for (const uint32_t format : {0x001u, 0x01Au, 0x01Fu, 0x823u, 0x031u})
        {
            picture = Shaped(Shape::D3, format, mode, 101, 60, 9, 7);
            for (uint32_t l = 0; l < picture.levels; ++l)
            {
                Level shown, plain;
                picture.isShown = false;
                Expect(DescribeLevel(chip, picture, l, plain) == Answer::Fine, "A7c not shown");
                picture.isShown = true;
                const uint32_t step = std::max(32u, plain.widthStep);
                Expect(DescribeLevel(chip, picture, l, shown) == Answer::Fine && shown.mode == plain.mode && shown.widthStep == step &&
                           shown.width == (plain.width + step - 1) / step * step && shown.height == plain.height && shown.slices == plain.slices &&
                           shown.startAlign == plain.startAlign && shown.heightStep == plain.heightStep,
                       "A7c: format %x, mode %d, level %u: step %u, width %u", format, static_cast<int>(mode), l, shown.widthStep, shown.width);
            }
        }
    picture = Flat(0x001, M::Tiled1D, 101, 60);
    for (const bool shown : {false, true})
    {
        picture.isShown = shown;
        ExpectStored("A7 0x001 mode 2: step 32 with and without", picture, 0, {M::Tiled1D, 128, 64, 1, kAny, 0, kAny, 32, 8});
    }

    // A8, A13: where slices lie. 64 x 64 elements of 32 bits; every slice has 16384 bytes.
    const auto volume = [&](M mode) {
        Expect(DescribeLevel(chip, Shaped(Shape::D3, 0x01A, mode, 64, 64, 32), 0, level) == Answer::Fine && level.mode == mode, "a volume");
    };
    volume(M::Tiled2D);
    ExpectAt(At(chip, level, 0, 0, 1), 16896, "A8 mode 4, slice 1");
    ExpectAt(At(chip, level, 0, 0, 2), 33792, "A8 mode 4, slice 2");
    volume(M::Tiled2DThick);
    for (const auto& [z, wanted] : {std::pair{4u, 66048u}, {8u, 132096u}, {12u, 198144u}, {16u, 262144u}})
        ExpectAt(At(chip, level, 0, 0, z), wanted, "A8 mode 7");
    ExpectAt(At(chip, level, 1, 0), 4, "A10 mode 7: 1,0,0");
    ExpectAt(At(chip, level, 0, 1), 16, "A10 mode 7: 0,1,0");
    ExpectAt(At(chip, level, 4, 0), 32, "A10 mode 7: 4,0,0");
    ExpectAt(At(chip, level, 0, 0, 1), 2048, "A10 mode 7: 0,0,1");
    volume(M::Tiled3D);
    for (uint32_t z = 0; z < 9; ++z)
        ExpectAt(At(chip, level, 0, 0, z), z * 16384 + z % 8 * 256, "A13 mode 12, a slice");
    const uint32_t places[3][4] = {{768, 256, 1024, 5120}, {512, 0, 1280, 5376}, {256, 768, 1536, 5632}};
    for (uint32_t z = 0; z < 3; ++z)
    {
        const uint64_t slice = uint64_t{z} * 16384;
        ExpectAt(At(chip, level, 8, 0, z), slice + places[z][0], "A13 mode 12: 8,0");
        ExpectAt(At(chip, level, 0, 8, z), slice + places[z][1], "A13 mode 12: 0,8");
        ExpectAt(At(chip, level, 16, 0, z), slice + places[z][2], "A13 mode 12: 16,0");
        ExpectAt(At(chip, level, 0, 16, z), slice + places[z][3], "A13 mode 12: 0,16");
        ExpectAt(At(chip, level, 0, 0, z, 0, 1, false, 1, 0), slice + 256 + uint64_t{z} * 256, "A13 mode 12 with channel turn 1");
        ExpectAt(At(chip, level, 0, 0, z, 0, 1, false, 0, 1), slice + 512 + uint64_t{z} * 256, "A13 mode 12 with bank turn 1");
    }
    volume(M::Tiled3DThick);
    for (uint32_t z = 0; z <= 16; z += 4)
        ExpectAt(At(chip, level, 0, 0, z), z * 16384 + z * 64, "A13 mode 13, a slice");

    // A10: the order in a thick tile; x = 1, 2, 4, y = 1, 2, 4, z = 1, 2.
    struct Thick { uint32_t format; uint64_t bytes[8]; };
    for (const Thick& thick : {Thick{0x001, {1, 2, 4, 16, 8, 32, 64, 128}}, Thick{0x007, {2, 4, 8, 16, 32, 64, 128, 256}},
                               Thick{0x01A, {4, 8, 32, 16, 64, 128, 256, 512}}, Thick{0x01F, {8, 32, 64, 16, 128, 256, 512, 1024}},
                               Thick{0x823, {32, 64, 128, 16, 256, 512, 1024, 2048}}})
    {
        Expect(DescribeLevel(chip, Shaped(Shape::D3, thick.format, M::Tiled1DThick, 64, 64, 8), 0, level) == Answer::Fine, "A10 mode 3");
        for (uint32_t bits = 0; bits < 256; ++bits)        // every place in the tile, by adding up
        {
            uint64_t wanted = 0;
            for (uint32_t i = 0; i < 8; ++i)
                wanted += (bits >> i & 1) != 0 ? thick.bytes[i] : 0;
            ExpectAt(At(chip, level, bits & 7, bits >> 3 & 7, bits >> 6), wanted, "A10 mode 3, a place in a tile");
        }
    }

    // A11: a thick tile larger than a bank's row.
    picture = Shaped(Shape::D3, 0x823, M::Tiled2DThick, 64, 64, 8, 2);
    ExpectStored("A11 mode 7", picture, 0, {M::Tiled2D, 64, 64, 8, 524288, 0, 8192, 32, 16});
    ExpectStored("A11 mode 7", picture, 1, {M::Tiled2D, 32, 32, 4, kAny, 0, kAny, 32, 16});
    picture.mode = M::Tiled3DThick;
    ExpectStored("A11 mode 13", picture, 0, {M::Tiled3D, 64, 64, 8, 524288, 0, 8192, 32, 16});
    picture.depth = 2;
    ExpectStored("A11 mode 13, two slices", picture, 0, {M::Tiled3D, 64, 64, 2, kAny, 0, kAny, 32, 16});

    // A12: the height of D1 doesn't count.
    for (const uint32_t height : {0u, 1u, 20u, UINT32_MAX})
    {
        ExpectStored("A12 mode 2", Shaped(Shape::D1, 0x01A, M::Tiled1D, 64, height, 1), 0, {M::Tiled1D, 64, 8, 1, kAny, 0, kAny, kAny, 8});
        ExpectStored("A12 mode 4", Shaped(Shape::D1, 0x01A, M::Tiled2D, 64, height, 1), 0, {M::Tiled2D, 64, 16, 1, kAny, 0, kAny, 32, 16});
        ExpectStored("A12 array", Shaped(Shape::D1Array, 0x01A, M::Linear, 64, height, 3, 2), 0, {M::Linear, 64, 1, 3, kAny, 0, 1, 1, 1});
        ExpectStored("A12 array", Shaped(Shape::D1Array, 0x01A, M::Linear, 64, height, 3, 2), 1, {M::Linear, 32, 1, 4, kAny, 0, 1, 1, 1});
    }

    // A+: start multiples with 2, 4 and 8 samples; few slices in thick modes.
    struct Sampled { uint32_t format, startAlign[3]; };
    for (const Sampled& s : {Sampled{0x01A, {4096, 8192, 16384}}, Sampled{0x01F, {8192, 16384, 16384}}, Sampled{0x823, {16384, 16384, 16384}}})
        for (uint32_t i = 0; i < 3; ++i)
        {
            picture = Flat(s.format, M::Tiled2D, 64, 64);
            picture.samples = 2u << i;
            ExpectStored("A+ samples", picture, 0, {M::Tiled2D, 64, 64, 1, uint64_t{4096} * picture.samples * (ElementBits(s.format) / 8), 0, s.startAlign[i], 32, 16});
        }
    for (const M mode : {M::Tiled1DThick, M::Tiled2DThick})
        ExpectStored("A+ two slices", Shaped(Shape::D3, 0x01A, mode, 64, 64, 2), 0, {mode, 64, 64, 4, 65536, 0, kAny, kAny, kAny});
    ExpectStored("A+ D2 in mode 7", Flat(0x01A, M::Tiled2DThick, 64, 64), 0, {M::Tiled2DThick, 64, 64, 4, 65536, 0, kAny, kAny, kAny});

    // A15 (rule 38): depth buffers in modes 7 and 3 are stored in modes 4 and 2, slices one by one, in the depth buffers' order.
    picture = Flat(0x80E, M::Tiled2DThick, 64, 64);
    picture.isDepthBuffer = true;
    ExpectStored("A15 mode 7", picture, 0, {M::Tiled2D, 64, 64, 1, 16384, 0, 2048, 32, 16});
    Expect(DescribeLevel(chip, picture, 0, level) == Answer::Fine && level.sliceStep == 1, "A15 mode 7: thin");
    ExpectAt(At(chip, level, 1, 0, 0, 0, 1, true), 4, "A15 mode 7: 1,0");
    ExpectAt(At(chip, level, 0, 1, 0, 0, 1, true), 8, "A15 mode 7: 0,1");
    ExpectAt(At(chip, level, 4, 0, 0, 0, 1, true), 64, "A15 mode 7: 4,0");
    picture.mode = M::Tiled1DThick;
    ExpectStored("A15 mode 3", picture, 0, {M::Tiled1D, 64, 64, 1, 16384, 0, 256, kAny, kAny});
    Expect(DescribeLevel(chip, picture, 0, level) == Answer::Fine && level.sliceStep == 1, "A15 mode 3: thin");
    for (uint32_t i = 0; i < 3; ++i)
    {
        ExpectAt(At(chip, level, 1u << i, 0, 0, 0, 1, true), uint64_t{4} << (2 * i), "A15 mode 3: x = 1, 2, 4 at 4, 16, 64");
        ExpectAt(At(chip, level, 0, 1u << i, 0, 0, 1, true), uint64_t{8} << (2 * i), "A15 mode 3: y = 1, 2, 4 at 8, 32, 128");
    }
    picture = Shaped(Shape::D3, 0x80E, M::Tiled1DThick, 64, 64, 8);
    picture.isDepthBuffer = true;
    ExpectStored("A15 D3 mode 3", picture, 0, {M::Tiled1D, 64, 64, 8, 131072, 0, kAny, kAny, kAny});
    Expect(DescribeLevel(chip, picture, 0, level) == Answer::Fine, "A15 D3 mode 3");
    ExpectAt(At(chip, level, 0, 0, 1, 0, 1, true), 16384, "A15 D3 mode 3: slice 1");

    // A18 (rule 39): a depth buffer asked for in mode 13 is stored exactly as the same depth buffer asked for in mode 12.
    const auto deep = [](Shape shape, uint32_t format, uint32_t width, uint32_t height, uint32_t depth, uint32_t levels = 1, uint32_t samples = 1) {
        Picture p = Shaped(shape, format, M::Tiled3DThick, width, height, depth, levels);
        p.isDepthBuffer = true, p.samples = samples;
        return p;
    };
    // Each case is asked in mode 13 and in mode 12; both must give the numbers, thin (slice step 1).
    const auto both = [&](const char* what, Picture p, uint32_t number, const Stored& wanted) {
        for (const M mode : {M::Tiled3DThick, M::Tiled3D})
        {
            p.mode = mode;
            ExpectStored(what, p, number, wanted);
            Expect(DescribeLevel(chip, p, number, level) == Answer::Fine && level.sliceStep == 1, "%s, level %u, asked in mode %d: slice step 1", what, number,
                   static_cast<int>(mode));
        }
    };
    both("A18 0x80E D3 2 x 2 x 1", deep(Shape::D3, 0x80E, 2, 2, 1), 0, {M::Tiled3D, 32, 16, 1, 2048, 0, 2048, 32, 16});
    both("A18 0x811 D3 978 x 621 x 1", deep(Shape::D3, 0x811, 978, 621, 1), 0, {M::Tiled3D, 992, 624, 1, 2476032, 0, 2048, kAny, kAny});
    both("A18 0x811 D3 1247 x 293 x 8", deep(Shape::D3, 0x811, 1247, 293, 8), 0, {M::Tiled3D, 1248, 304, 8, 12140544, 0, 2048, kAny, kAny});
    picture = deep(Shape::D3, 0x80E, 64, 64, 8, 14);
    both("A18 0x80E D3 64 x 64 x 8", picture, 0, {M::Tiled3D, 64, 64, 8, 131072, 0, 2048, 32, 16});
    both("A18 0x80E D3 64 x 64 x 8", picture, 1, {M::Tiled3D, 32, 32, 4, 16384, kAny, 2048, kAny, kAny});
    both("A18 0x80E D3 64 x 64 x 8", picture, 2, {M::Tiled1D, 16, 16, 2, 2048, kAny, 256, 8, 8});
    both("A18 0x80E D3 64 x 64 x 8", picture, 3, {M::Tiled1D, 8, 8, 1, 256, kAny, kAny, kAny, kAny});
    both("A18 0x80E D3 64 x 64 x 8", picture, 4, {M::Tiled1D, 8, 8, 1, 256, kAny, kAny, kAny, kAny});
    for (uint32_t l = 0; l < picture.levels; ++l)      // LevelStart with isDepthBuffer: mode 13 as mode 12
    {
        Picture twelve = picture;
        twelve.mode = M::Tiled3D;
        uint64_t a = 1, b = 2;
        Expect(LevelStart(chip, picture, l, a) == Answer::Fine && LevelStart(chip, twelve, l, b) == Answer::Fine && a == b, "A18 LevelStart of level %u as in mode 12", l);
    }
    picture = deep(Shape::D3, 0x005, 64, 64, 8, 14);
    both("A18 0x005 D3 64 x 64 x 8", picture, 0, {M::Tiled3D, 64, 64, 8, 65536, 0, 2048, 64, 16});
    both("A18 0x005 D3 64 x 64 x 8", picture, 1, {M::Tiled1D, 32, 32, 4, 8192, kAny, 256, 16, 8});
    picture = deep(Shape::D3, 0x81C, 64, 64, 8, 14);
    both("A18 0x81C D3 64 x 64 x 8", picture, 0, {M::Tiled3D, 64, 64, 8, 262144, 0, 4096, 32, 16});
    both("A18 0x81C D3 64 x 64 x 8", picture, 1, {M::Tiled3D, 32, 32, 4, 32768, kAny, 4096, kAny, kAny});
    both("A18 0x011 D3 64 x 64 x 8", deep(Shape::D3, 0x011, 64, 64, 8, 14), 0, {M::Tiled3D, 64, 64, 8, 131072, 0, 2048, kAny, kAny});
    picture = deep(Shape::D2Array, 0x80E, 64, 64, 6, 14);
    both("A18 0x80E D2Array of 6", picture, 0, {M::Tiled3D, 64, 64, 6, 98304, 0, kAny, kAny, kAny});
    both("A18 0x80E D2Array of 6", picture, 1, {M::Tiled3D, 32, 32, 8, 32768, kAny, kAny, kAny, kAny});
    both("A18 0x80E cube", deep(Shape::Cube, 0x80E, 64, 64, 6, 14), 0, {M::Tiled3D, 64, 64, 6, 98304, 0, kAny, kAny, kAny});
    picture = deep(Shape::D2, 0x80E, 64, 64, 1, 14);
    both("A18 0x80E D2", picture, 0, {M::Tiled3D, 64, 64, 1, 16384, 0, kAny, kAny, kAny});
    both("A18 0x80E D2", picture, 1, {M::Tiled3D, 32, 32, 1, 4096, kAny, kAny, kAny, kAny});
    picture = deep(Shape::D3, 0x80E, 810, 650, 8, 14);
    both("A18 0x80E D3 810 x 650 x 8", picture, 0, {M::Tiled3D, 832, 656, 8, 17465344, 0, kAny, kAny, kAny});
    both("A18 0x80E D3 810 x 650 x 8", picture, 3, {M::Tiled3D, 128, 128, 1, 65536, kAny, kAny, kAny, kAny});
    both("A18 0x80E D3 810 x 650 x 8", picture, 6, {M::Tiled1D, 16, 16, 1, 1024, kAny, 256, kAny, kAny});
    picture = deep(Shape::D3, 0x80E, 100, 60, 4);
    picture.isShown = true;
    both("A18 shown 0x80E D3 100 x 60 x 4", picture, 0, {M::Tiled3D, 128, 64, 4, 131072, 0, 2048, 32, 16});
    both("A18 2 samples 0x80E D3 64 x 64 x 8", deep(Shape::D3, 0x80E, 64, 64, 8, 1, 2), 0, {M::Tiled3D, 64, 64, 8, 262144, 0, 4096, kAny, kAny});
    both("A18 2 samples 0x80E D2Array of 6", deep(Shape::D2Array, 0x80E, 64, 64, 6, 1, 2), 0, {M::Tiled3D, 64, 64, 6, 196608, 0, 4096, kAny, kAny});

    // A18 places: x, y, slice, channelTurn, bankTurn, byte. Asked in mode 13 and in mode 12, with isDepthBuffer.
    struct Spot { uint32_t x, y, z, channelTurn, bankTurn; uint64_t byte; };
    const auto spots = [&](const char* what, Picture p, uint32_t number, std::initializer_list<Spot> list) {
        for (const M mode : {M::Tiled3DThick, M::Tiled3D})
        {
            p.mode = mode;
            Expect(DescribeLevel(chip, p, number, level) == Answer::Fine, "%s: level", what);
            for (const Spot& s : list)
                Expect(At(chip, level, s.x, s.y, s.z, 0, 1, true, s.channelTurn, s.bankTurn) == s.byte, "%s, asked in mode %d: (%u,%u,%u) turns %u %u at %llu, got %llu", what,
                       static_cast<int>(mode), s.x, s.y, s.z, s.channelTurn, s.bankTurn, static_cast<unsigned long long>(s.byte),
                       static_cast<unsigned long long>(At(chip, level, s.x, s.y, s.z, 0, 1, true, s.channelTurn, s.bankTurn)));
        }
    };
    picture = deep(Shape::D3, 0x80E, 64, 64, 8, 14);
    spots("A18 places 0x80E", picture, 0,
          {{1, 0, 0, 0, 0, 4}, {0, 1, 0, 0, 0, 8}, {4, 0, 0, 0, 0, 64}, {8, 0, 0, 0, 0, 768}, {0, 8, 0, 0, 0, 256}, {16, 0, 0, 0, 0, 1024}, {0, 16, 0, 0, 0, 5120},
           {0, 0, 1, 0, 0, 16640}, {0, 0, 2, 0, 0, 33280}, {0, 0, 3, 0, 0, 49920}, {0, 0, 4, 0, 0, 66560}, {0, 0, 7, 0, 0, 116480}, {8, 0, 1, 0, 0, 16896},
           {0, 8, 1, 0, 0, 16384}, {0, 0, 0, 1, 0, 256}, {0, 0, 1, 1, 0, 16896}, {0, 0, 0, 0, 1, 512}, {0, 0, 1, 0, 1, 17152}});
    spots("A18 places 0x80E level 1", picture, 1, {{0, 0, 1, 0, 0, 4352}, {8, 0, 0, 0, 0, 768}});
    spots("A18 places 0x005", deep(Shape::D3, 0x005, 64, 64, 8, 14), 0, {{1, 0, 0, 0, 0, 2}, {0, 1, 0, 0, 0, 4}, {4, 0, 0, 0, 0, 32}, {0, 0, 1, 0, 0, 8448}});
    spots("A18 places 0x81C", deep(Shape::D3, 0x81C, 64, 64, 8, 14), 0, {{1, 0, 0, 0, 0, 8}, {0, 1, 0, 0, 0, 16}, {0, 0, 1, 0, 0, 33024}});
    // A18: a level a caller fills in by itself in mode 13 with isDepthBuffer is refused; the mode 12 one the answer gives is not.
    Expect(DescribeLevel(chip, deep(Shape::D3, 0x80E, 64, 64, 8), 0, level) == Answer::Fine && level.mode == M::Tiled3D, "A18 the answer's level");
    ExpectAt(At(chip, level, 0, 0, 1, 0, 1, true), 16640, "A18 the answer's level, filled in again by the caller");
    for (const uint32_t samples : {1u, 2u})
    {
        const Level made{M::Tiled3DThick, 32, 64, 64, 8, uint64_t{131072} * samples, 2048, 32, 16, 4};
        std::vector<uint8_t> memory(made.bytes), rows(size_t{64} * 64 * 4);
        ExpectAt(At(chip, made, 0, 0, 1, 0, samples, true), kNowhere, "A18 a mode 13 level filled in by the caller with isDepthBuffer");
        Expect(!CopyOut(chip, made, true, samples, Place{}, 64, 64, memory.data(), memory.size(), rows.data(), 256) &&
                   !CopyIn(chip, made, true, samples, Place{}, 64, 64, memory.data(), memory.size(), rows.data(), 256),
               "A18 no copies with a mode 13 level filled in by the caller with isDepthBuffer");
        if (samples == 1)       // the same level as a texture is a good one: it is isDepthBuffer that is refused
            Expect(At(chip, made, 0, 0, 1, 0, 1, false) != kNowhere, "A18 the same mode 13 level as a texture");
    }

    // A16: samples of a depth buffer with stencil lie side by side.
    picture = Flat(0x811, M::Tiled2D, 64, 64);
    picture.isDepthBuffer = true, picture.samples = 4, picture.shape = Shape::D2Samples;
    Expect(DescribeLevel(chip, picture, 0, level) == Answer::Fine, "A16");
    ExpectAt(At(chip, level, 0, 0, 0, 1, 4, true), 4, "A16 sample 1");
    ExpectAt(At(chip, level, 1, 0, 0, 0, 4, true), 16, "A16 1,0");
    ExpectAt(At(chip, level, 0, 1, 0, 0, 4, true), 32, "A16 0,1");

    // A17: small levels after answer 11.
    picture = Shaped(Shape::D3, 0x823, M::Tiled2DThick, 64, 64, 8, 4);
    ExpectStored("A17", picture, 1, {M::Tiled2D, 32, 32, 4, kAny, 0, kAny, kAny, kAny});
    ExpectStored("A17", picture, 2, {M::Tiled1D, 16, 16, 2, kAny, 65536, kAny, kAny, kAny});
    ExpectStored("A17", picture, 3, {M::Tiled1D, 8, 8, 1, kAny, 73728, kAny, kAny, kAny});
}

void Fill(std::vector<uint8_t>& bytes, uint32_t seed)
{
    std::minstd_rand random(seed + 1);
    for (uint8_t& b : bytes)
        b = static_cast<uint8_t>(random() >> 8);
}

// Every element of the level has bytes of its own inside the level, and together they fill it: no holes, no overlap.
void TestOwnPlaces(const Chip& chip, const Level& level, bool depth, uint32_t samples, uint32_t channelTurn, uint32_t bankTurn)
{
    const uint32_t size = level.elementBits / 8;
    std::vector<uint8_t> taken(level.bytes / size, 0);
    uint64_t outside = 0, twice = 0;
    for (uint32_t slice = 0; slice < level.slices; ++slice)
        for (uint32_t sample = 0; sample < samples; ++sample)
            for (uint32_t y = 0; y < level.height; ++y)
                for (uint32_t x = 0; x < level.width; ++x)
                {
                    const uint64_t place = At(chip, level, x, y, slice, sample, samples, depth, channelTurn, bankTurn);
                    if (place % size != 0 || place / size >= taken.size())
                        ++outside;
                    else if (taken[place / size]++ != 0)
                        ++twice;
                }
    Expect(outside == 0 && twice == 0, "mode %d, %u bits, %u samples, %u x %u x %u: %llu outside, %llu twice", static_cast<int>(level.mode),
           level.elementBits, samples, level.width, level.height, level.slices, static_cast<unsigned long long>(outside),
           static_cast<unsigned long long>(twice));
    Expect(std::count(taken.begin(), taken.end(), 0) == 0, "holes");
}

// Copies against ElementOffset, a round trip, and that nothing beside the rectangle changes. The buffers have exactly
// the size that is promised, so the address checker sees every byte too many.
void TestCopies(const Chip& chip, const Level& level, bool depth, uint32_t samples, const Place& corner, uint32_t width, uint32_t height)
{
    const uint32_t size = level.elementBits / 8;
    const size_t row = size_t{width} * size, stride = row + corner.x % 5;
    const size_t total = stride * (height - 1) + row;
    std::vector<uint8_t> memory(level.bytes), picture(total), back(total, 0);
    Fill(memory, width);
    Fill(picture, height);
    const std::vector<uint8_t> before = memory;

    Expect(CopyOut(chip, level, depth, samples, corner, width, height, memory.data(), memory.size(), back.data(), stride), "CopyOut");
    bool same = true;
    std::vector<uint8_t> expected = before;
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x)
        {
            const uint64_t place = ElementOffset(chip, level, depth, samples,
                                                 Place{corner.x + x, corner.y + y, corner.slice, corner.sample, corner.channelTurn, corner.bankTurn});
            same = same && std::memcmp(&before[place], &back[y * stride + x * size], size) == 0;
            std::memcpy(&expected[place], &picture[y * stride + x * size], size);
        }
    Expect(same, "CopyOut and ElementOffset differ: mode %d, %u bits", static_cast<int>(level.mode), level.elementBits);

    Expect(CopyIn(chip, level, depth, samples, corner, width, height, memory.data(), memory.size(), picture.data(), stride), "CopyIn");
    Expect(memory == expected, "CopyIn: mode %d, %u bits", static_cast<int>(level.mode), level.elementBits);
    std::fill(back.begin(), back.end(), uint8_t{0});
    Expect(CopyOut(chip, level, depth, samples, corner, width, height, memory.data(), memory.size(), back.data(), stride), "CopyOut again");
    same = true;
    for (uint32_t y = 0; y < height; ++y)
        same = same && std::memcmp(&picture[y * stride], &back[y * stride], row) == 0;
    Expect(same, "round trip: mode %d, %u bits", static_cast<int>(level.mode), level.elementBits);
}

void TestLevel(const Chip& chip, const Level& level, bool depth, uint32_t samples, Random& random, bool places)
{
    const auto below = [&random](uint32_t limit) { return random() % limit; };
    Expect(level.width % level.widthStep == 0 && level.height % level.heightStep == 0 && level.slices % level.sliceStep == 0, "steps");
    Expect(level.bytes % level.startAlign == 0, "a level ends where another one may start");
    if (places)
        TestOwnPlaces(chip, level, depth, samples, below(chip.channels), below(chip.banks));
    Place corner{below(level.width), below(level.height), below(level.slices), below(samples), below(chip.channels), below(chip.banks)};
    TestCopies(chip, level, depth, samples, corner, 1 + below(level.width - corner.x), 1 + below(level.height - corner.y));
    corner.x = corner.y = 0;
    TestCopies(chip, level, depth, samples, corner, level.width, level.height);
}

// Stage 1: the two sample programs' pictures.
void TestScreens(Random& random)
{
    for (const auto& [width, height] : {std::pair{1280u, 720u}, {854u, 480u}, {1920u, 1080u}, {640u, 480u}})
        for (const Mode mode : {Mode::Linear, Mode::LinearAligned, Mode::Tiled1D, Mode::Tiled2D})
            for (const uint32_t channels : {2u, 4u})
                for (const bool later : {false, true})
                    for (const bool depth : {false, true})
                    {
                        const Chip chip = MakeChip(channels, later);
                        Picture picture = Flat(depth ? 0x80E : 0x01A, mode, width, height);
                        picture.isDepthBuffer = depth;
                        picture.isShown = !depth && later;
                        Level level;
                        Expect(DescribeLevel(chip, picture, 0, level) == Answer::Fine && level.mode == mode, "screen %u x %u", width, height);
                        TestLevel(chip, level, depth, 1, random, true);
                    }
    // Every turn: each gives another place for the first tile, all of them inside the first field.
    for (const uint32_t channels : {2u, 4u})
    {
        const Chip chip = MakeChip(channels);
        Level level;
        Expect(DescribeLevel(chip, Flat(0x01A, Mode::Tiled2D, 64, 64), 0, level) == Answer::Fine, "small screen");
        for (uint32_t c = 0; c < channels; ++c)
            for (uint32_t b = 0; b < 4; ++b)
            {
                ExpectAt(At(chip, level, 0, 0, 0, 0, 1, false, c, b), (b * channels + c) * 256, "a turn");
                TestOwnPlaces(chip, level, false, 1, c, b);
            }
        ExpectAt(At(chip, level, 0, 0, 0, 0, 1, false, channels, 0), kNowhere, "channel turn too large");
        ExpectAt(At(chip, level, 0, 0, 0, 0, 1, false, 0, 4), kNowhere, "bank turn too large");
    }
}

bool IsThickMode(Mode mode) { return mode == Mode::Tiled1DThick || mode == Mode::Tiled2DThick || mode == Mode::Tiled3DThick; }

bool SameLevel(const Level& a, const Level& b)
{
    return a.mode == b.mode && a.elementBits == b.elementBits && a.width == b.width && a.height == b.height && a.slices == b.slices && a.bytes == b.bytes &&
           a.startAlign == b.startAlign && a.widthStep == b.widthStep && a.heightStep == b.heightStep && a.sliceStep == b.sliceStep;
}

// Rule 39: a depth buffer asked for in mode 13 answers exactly as asked for in mode 12: the level, its start (with isDepthBuffer),
// and the places of some elements in it, turns and samples included.
void ExpectAsMode12(const Chip& chip, const Picture& picture, uint32_t number, const Level& level, uint64_t start, Random& random)
{
    Picture twelve = picture;
    twelve.mode = Mode::Tiled3D;
    Level other{};
    uint64_t otherStart = kNowhere;
    const bool fine = DescribeLevel(chip, twelve, number, other) == Answer::Fine && LevelStart(chip, twelve, number, otherStart) == Answer::Fine;
    Expect(fine && SameLevel(level, other) && start == otherStart, "mode 13 depth buffer, level %u: mode %d %u x %u x %u, mode 12 gives mode %d %u x %u x %u", number,
           static_cast<int>(level.mode), level.width, level.height, level.slices, static_cast<int>(other.mode), other.width, other.height, other.slices);
    Expect(level.mode != Mode::Tiled3DThick && level.sliceStep == 1, "mode 13 depth buffer, level %u: thin", number);
    if (!fine)
        return;
    for (int i = 0; i < 8; ++i)
    {
        const Place place{random() % level.width, random() % level.height, random() % level.slices, random() % picture.samples, random() % chip.channels,
                          random() % chip.banks};
        const uint64_t a = ElementOffset(chip, level, true, picture.samples, place), b = ElementOffset(chip, other, true, picture.samples, place);
        Expect(a == b && a != kNowhere, "mode 13 depth buffer, level %u: place (%u,%u,%u) differs from mode 12", number, place.x, place.y, place.slice);
    }
}

// Stages 2 to 4: random pictures of every kind, all their levels.
void TestPictures(Random& random, int count)
{
    const uint32_t formats[] = {0x001, 0x007, 0x008, 0x01A, 0x80E, 0x811, 0x81C, 0x01F, 0x81E, 0x823, 0x031, 0x033, 0x035};
    const Mode modes[] = {Mode::Linear, Mode::LinearAligned, Mode::Tiled1D, Mode::Tiled2D, Mode::Tiled1DThick, Mode::Tiled2DThick, Mode::Tiled3D, Mode::Tiled3DThick};
    const auto pick = [&random](const auto& from) { return from[random() % std::size(from)]; };
    int fine = 0;
    for (int i = 0; i < count; ++i)
    {
        const Chip chip{1u << random() % 4, 4u << random() % 2, 256u << random() % 2, 1024u << random() % 3, 512u << random() % 4, random() % 2 == 0};
        Picture picture{};
        picture.format = pick(formats);
        picture.mode = pick(modes);
        picture.shape = static_cast<Shape>(random() % 8);
        const uint32_t most = random() % 4 == 0 ? 300 : 70;
        picture.width = 1 + random() % most;
        picture.height = 1 + random() % most;
        const uint32_t height = picture.shape == Shape::D1 || picture.shape == Shape::D1Array ? 1 : picture.height;
        picture.depth = 1;
        if (picture.shape == Shape::Cube)
            picture.depth = 6u << random() % 2;
        else if (picture.shape == Shape::D3 || picture.shape == Shape::D1Array || picture.shape == Shape::D2Array || picture.shape == Shape::D2SamplesArray)
            picture.depth = 1 + random() % 9;
        picture.samples = picture.shape >= Shape::D2Samples ? 1u << random() % 4 : 1;
        const Mode sampledModes[] = {Mode::Tiled2D, Mode::Tiled2D, Mode::Tiled3D, Mode::Tiled3DThick};
        if (picture.samples > 1)
            picture.mode = pick(sampledModes);
        picture.levels = picture.samples > 1 ? 1 : 1 + random() % 10;
        // Depth buffers in modes 3 and 7 are stored thin (rule 38), in mode 13 as in mode 12 (rule 39).
        picture.isDepthBuffer = (picture.format == 0x80E || picture.format == 0x811 || picture.format == 0x81C) && random() % 2 == 0;
        if (picture.samples > 1 && picture.mode == Mode::Tiled3DThick && !picture.isDepthBuffer)
            picture.mode = Mode::Tiled3D;          // several samples in thick tiles: only a depth buffer in mode 13 has them
        // Rule 39a: a depth buffer in mode 12 or 13 may be a D3 picture with several samples.
        const bool turning = picture.mode == Mode::Tiled3D || picture.mode == Mode::Tiled3DThick;
        if (picture.isDepthBuffer && turning && picture.shape == Shape::D3 && most == 70 && random() % 3 == 0)
            picture.samples = 2u << random() % 3, picture.levels = 1;
        picture.isShown = random() % 8 == 0;

        uint64_t end = 0;
        for (uint32_t l = 0; l < picture.levels; ++l)
        {
            Level level;
            uint64_t start = kNowhere;
            const Answer answer = DescribeLevel(chip, picture, l, level);
            Expect(answer == Answer::Fine, "picture %d level %u: format %x mode %d answers %d", i, l, picture.format, static_cast<int>(picture.mode), static_cast<int>(answer));
            if (answer != Answer::Fine)
                break;
            ++fine;
            Expect(LevelStart(chip, picture, l, start) == Answer::Fine && start % level.startAlign == 0, "start of level %u", l);
            Expect(start == end, "levels follow without gaps");
            end = l == 0 ? 0 : start + level.bytes;
            const uint32_t side = ElementSide(picture.format);
            Expect(uint64_t{level.width} * side >= std::max(1u, picture.width >> l) && uint64_t{level.height} * side >= std::max(1u, height >> l),
                   "a level holds its picture");
            Expect(level.elementBits == ElementBits(picture.format), "bits");
            const bool thick = picture.mode == Mode::Tiled2DThick || picture.mode == Mode::Tiled3DThick;
            const bool large = thick && level.elementBits / 8 * 256 > chip.rowBytes;
            const bool thickDepth = picture.isDepthBuffer && IsThickMode(picture.mode);
            if (picture.isDepthBuffer && picture.mode == Mode::Tiled3DThick)
                ExpectAsMode12(chip, picture, l, level, start, random);
            Expect(l > 0 || (level.mode == picture.mode) == !(large || thickDepth), "level 0 keeps its mode, unless a thick tile is too large or it is a depth buffer");
            Expect(!(large || thickDepth) || level.sliceStep == 1, "no thick level when a thick tile is too large or in a depth buffer");
            TestLevel(chip, level, picture.isDepthBuffer, picture.samples, random, level.bytes <= 1u << 20);
        }
    }
    std::printf("random pictures: %d, levels: %d\n", count, fine);
}

void TestRefusals()
{
    const Chip chip = MakeChip(2);
    Level level;
    uint64_t start = 12345;
    const Picture good = Flat(0x01A, Mode::Tiled2D, 64, 64);
    const auto answer = [&](auto change, const Chip& with, uint32_t l = 0) {
        Picture picture = good;
        change(picture);
        return DescribeLevel(with, picture, l, level);
    };
    const auto bad = [&](auto change, const char* what) { Expect(answer(change, chip) == Answer::BadPicture, "should be BadPicture: %s", what); };
    const auto open = [&](auto change, const char* what) { Expect(answer(change, chip) == Answer::NotSupported, "should be NotSupported: %s", what); };

    for (const uint32_t format : {0u, 0x081u, 0x003u, 0x41Bu, 0x81Au, 0x1000001u, UINT32_MAX})
    {
        bad([format](Picture& p) { p.format = format; }, "format");
        Expect(ElementBits(format) == 0 && ElementSide(format) == 1, "bits of no format");
    }
    bad([](Picture& p) { p.width = 0; }, "width 0");
    bad([](Picture& p) { p.height = 0; }, "height 0");
    bad([](Picture& p) { p.depth = 0; }, "depth 0");
    bad([](Picture& p) { p.levels = 0; }, "no levels");
    bad([](Picture& p) { p.levels = 15; }, "15 levels");
    bad([](Picture& p) { p.width = 8193; }, "too wide");
    bad([](Picture& p) { p.width = p.height = UINT32_MAX; }, "far too large");
    bad([](Picture& p) { p.samples = 3; }, "3 samples");
    bad([](Picture& p) { p.samples = 0; }, "0 samples");
    bad([](Picture& p) { p.samples = 4, p.levels = 2; }, "samples and levels");
    bad([](Picture& p) { p.shape = static_cast<Shape>(8); }, "shape 8");
    bad([](Picture& p) { p.mode = static_cast<Mode>(16); }, "mode 16");
    bad([](Picture& p) { p.shape = Shape::Cube, p.depth = 5; }, "5 sides");
    bad([](Picture& p) { p.depth = 2; }, "D2 with depth");
    bad([](Picture& p) { p.shape = Shape::D2Array, p.width = p.height = 8192, p.depth = 16; }, "exactly 4 GiB");
    bad([](Picture& p) { p.shape = Shape::D3, p.format = 0x823, p.width = p.height = p.depth = 8192; }, "8 TiB");
    Expect(answer([](Picture& p) { p.shape = Shape::D2Array, p.width = p.height = 8192, p.depth = 15; }, chip) == Answer::Fine, "just below 4 GiB");
    Expect(answer([](Picture&) {}, chip, 1) == Answer::BadPicture, "level that isn't there");

    for (const int mode : {5, 6, 8, 9, 10, 11, 14, 15})
        open([mode](Picture& p) { p.mode = static_cast<Mode>(mode); }, "a mode without a source");
    open([](Picture& p) { p.samples = 2, p.mode = Mode::Tiled1D; }, "samples in mode 2");
    open([](Picture& p) { p.isDepthBuffer = true; }, "a colour as a depth buffer");
    for (const uint32_t format : {0x80Eu, 0x81Cu})
    {
        // Rule 39: a depth buffer in mode 13 is no longer refused; it answers as in mode 12, also with several samples (levels 1).
        for (const uint32_t samples : {1u, 2u, 4u, 8u})
            for (const Shape shape : {Shape::D2, Shape::D3})
            {
                Picture asked = good;
                asked.format = format, asked.mode = Mode::Tiled3DThick, asked.isDepthBuffer = true, asked.samples = samples, asked.shape = shape;
                Picture twelve = asked;
                twelve.mode = Mode::Tiled3D;
                Level mine{}, theirs{};
                Expect(DescribeLevel(chip, asked, 0, mine) == Answer::Fine && DescribeLevel(chip, twelve, 0, theirs) == Answer::Fine && SameLevel(mine, theirs) &&
                           mine.mode == Mode::Tiled3D,
                       "a depth buffer in mode 13, %u samples, shape %d: as in mode 12", samples, static_cast<int>(shape));
            }
        bad([format](Picture& p) { p.format = format, p.mode = Mode::Tiled3DThick, p.isDepthBuffer = true, p.samples = 2, p.levels = 14; },
            "samples of a mode 13 depth buffer with 14 levels");
        bad([format](Picture& p) { p.format = format, p.mode = Mode::Tiled3DThick, p.isDepthBuffer = true, p.samples = 2, p.shape = Shape::Cube, p.depth = 6; },
            "samples of a mode 13 depth buffer in a cube");
        // Rule 39a is for depth buffers in modes 12 and 13 only: D3 with several samples stays BadPicture elsewhere.
        for (const Mode mode : {Mode::Tiled2D, Mode::Tiled1DThick, Mode::Tiled2DThick})
            bad([format, mode](Picture& p) { p.format = format, p.mode = mode, p.isDepthBuffer = true, p.samples = 2, p.shape = Shape::D3, p.depth = 4; },
                "D3 samples of a depth buffer in mode 4, 3 or 7");
        bad([](Picture& p) { p.mode = Mode::Tiled3D, p.samples = 2, p.shape = Shape::D3, p.depth = 4; }, "D3 samples of a texture in mode 12");
        // Rule 38: modes 3 and 7 are answered, as modes 2 and 4; a level made up in a thick mode for a depth buffer is still refused.
        for (const Mode mode : {Mode::Tiled1DThick, Mode::Tiled2DThick})
            Expect(answer([mode, format](Picture& p) { p.format = format, p.mode = mode, p.isDepthBuffer = true; }, chip) == Answer::Fine, "a depth buffer in mode 3 or 7");
        bad([format](Picture& p) { p.format = format, p.mode = Mode::Tiled2DThick, p.isDepthBuffer = true, p.samples = 2, p.shape = Shape::D2Samples; },
            "samples of a depth buffer in thick tiles");
    }
    ExpectAt(ElementOffset(chip, Level{Mode::Tiled1DThick, 32, 64, 64, 4, 65536, 256, 8, 8, 4}, true, 1, Place{0, 0, 0, 0, 0, 0}), kNowhere,
             "a made-up thick level for a depth buffer");
    bad([](Picture& p) { p.format = 0x823, p.mode = Mode::Tiled2DThick, p.samples = 2; }, "samples in thick tiles");
    ExpectAt(At(chip, Level{Mode::Tiled2DThick, 128, 32, 16, 4, 32768, 32768, 32, 16, 4}, 0, 0), kNowhere, "a made-up level with too large tiles");
    for (const Chip& odd : {Chip{3, 4, 256, 2048, 2048, false}, Chip{0, 0, 0, 0, 0, false}, Chip{2, 2, 256, 2048, 2048, false},
                            Chip{2, 4, 300, 2048, 2048, false}, Chip{2, 4, 256, 2048, 100, false}})
        Expect(answer([](Picture&) {}, odd) == Answer::NotSupported, "odd chip");

    Picture broken = good;
    broken.format = 0;
    Expect(LevelStart(chip, broken, 0, start) == Answer::BadPicture && start == 12345, "start untouched");

    Expect(DescribeLevel(chip, good, 0, level) == Answer::Fine, "good");
    std::vector<uint8_t> memory(level.bytes, 7), rows(level.bytes, 9);
    const auto copy = [&](Place corner, uint32_t w, uint32_t h, uint64_t bytes, size_t stride) {
        const bool out = CopyOut(chip, level, false, 1, corner, w, h, memory.data(), bytes, rows.data(), stride);
        const bool in = CopyIn(chip, level, false, 1, corner, w, h, memory.data(), bytes, rows.data(), stride);
        return out || in;
    };
    Expect(!copy({1, 0, 0, 0, 0, 0}, 64, 64, level.bytes, 256), "too wide");
    Expect(!copy({0, 0, 0, 0, 0, 0}, UINT32_MAX, 1, level.bytes, 256), "far too wide");
    Expect(!copy({0, UINT32_MAX, 0, 0, 0, 0}, 1, 2, level.bytes, 256), "far below");
    Expect(!copy({0, 0, 1, 0, 0, 0}, 1, 1, level.bytes, 256), "no such slice");
    Expect(!copy({0, 0, 0, 1, 0, 0}, 1, 1, level.bytes, 256), "no such sample");
    Expect(!copy({0, 0, 0, 0, 2, 0}, 1, 1, level.bytes, 256), "no such turn");
    Expect(!copy({0, 0, 0, 0, 0, 0}, 64, 64, level.bytes - 1, 256), "memory too small");
    Expect(!copy({0, 0, 0, 0, 0, 0}, 64, 64, level.bytes, 255), "rows overlap");
    Expect(!copy({0, 0, 0, 0, 0, 0}, 64, 64, level.bytes, SIZE_MAX), "stride wraps around");
    Expect(copy({64, 64, 0, 0, 0, 0}, 0, 0, level.bytes, 0), "nothing to copy");
    Expect(std::count(memory.begin(), memory.end(), 7) == static_cast<std::ptrdiff_t>(memory.size()), "nothing written");
    ExpectAt(At(chip, level, 64, 0), kNowhere, "outside to the right");
    ExpectAt(At(chip, level, 0, 64), kNowhere, "outside below");
}

// Any numbers at all: no crash, and nothing outside the memory (the checkers watch).
void TestAnything(Random& random, int count)
{
    const auto number = [&random]() -> uint32_t {
        switch (random() % 6)
        {
        case 0: return random();
        case 1: return 1u << random() % 32;
        case 2: return (1u << random() % 32) - 1;
        case 3: return 0;
        default: return random() % 65;
        }
    };
    const uint32_t formats[] = {0x01A, 0x001, 0x823, 0x031, 0x80E};
    std::vector<uint8_t> memory(1u << 16), rows(1u << 16);
    int copied = 0;
    for (int i = 0; i < count; ++i)
    {
        Chip chip{1u << random() % 4, 4u << random() % 2, 256u << random() % 2, 2048, 2048, random() % 2 == 0};
        if (random() % 4 == 0)
            chip = Chip{number(), number(), number(), number(), number(), random() % 2 == 0};
        Picture picture{random() % 4 == 0 ? number() : formats[random() % 5], static_cast<Shape>(random() % 9), static_cast<Mode>(random() % 18), number(), number(),
                        random() % 4 != 0 ? 1 : number(), random() % 4 != 0 ? 1 : number(), random() % 4 != 0 ? 1 : number(), random() % 4 == 0, random() % 4 == 0};
        const uint32_t levelNumber = random() % 2 == 0 ? 0 : number();
        Level level{static_cast<Mode>(random() % 18), number(), number(), number(), number(), number(), number(), number(), number(), number()};
        uint64_t start = 0;
        const Answer first = DescribeLevel(chip, picture, levelNumber, level);
        const Answer second = LevelStart(chip, picture, levelNumber, start);
        Expect(second != Answer::Fine || (first == Answer::Fine && start + level.bytes <= UINT32_MAX), "start without a level");
        if (first == Answer::Fine && random() % 3 == 0)    // a real level with one number spoilt
        {
            uint32_t* const spoil[] = {&level.elementBits, &level.width, &level.height, &level.slices};
            *spoil[random() % 4] = number();
            if (random() % 2 == 0)
                level.bytes = uint64_t{level.width} * level.height * level.slices * (level.elementBits / 8);
        }
        uint32_t samples = random() % 2 == 0 ? picture.samples : number();
        Place place{number(), number(), random() % 2 == 0 ? 0 : number(), random() % 2 == 0 ? 0 : number(), random() % 2 == 0 ? 0 : number(), random() % 2 == 0 ? 0 : number()};
        const bool depth = random() % 4 == 0;
        const uint64_t offset = ElementOffset(chip, level, depth, samples, place);
        Expect(offset == kNowhere || offset + level.elementBits / 8 <= level.bytes, "an offset outside the level");

        uint32_t width = number(), height = number();
        size_t stride = random() % 2 == 0 ? size_t{width} * 16 : number();
        if (random() % 2 == 0 && level.width != 0 && level.height != 0 && level.slices != 0)    // a rectangle that has a chance
        {
            place = Place{random() % level.width, random() % level.height, random() % level.slices, 0, 0, 0};
            width = random() % 65, height = random() % 65;
            stride = size_t{width} * 16;
            samples = 1;
        }
        // The caller answers for the rows; keep those honest and let everything else be nonsense.
        if (height > 0 && (stride > rows.size() || uint64_t{stride} * (height - 1) + uint64_t{width} * 16 > rows.size()))
            continue;
        copied += CopyOut(chip, level, depth, samples, place, width, height, memory.data(), memory.size(), rows.data(), stride) ? 1 : 0;
        copied += CopyIn(chip, level, depth, samples, place, width, height, memory.data(), memory.size(), rows.data(), stride) ? 1 : 0;
    }
    std::printf("nonsense: %d rounds, %d copies went through\n", count, copied);
}

void Speed()
{
    const Chip chip = MakeChip(2, true);
    Level level;
    if (DescribeLevel(chip, Flat(0x01A, Mode::Tiled2D, 1920, 1080), 0, level) != Answer::Fine)
        return;
    std::vector<uint8_t> memory(level.bytes, 1), rows(size_t{1920} * 1080 * 4, 2);
    const Place corner{};
    const auto time = [](auto&& work) {
        std::vector<double> all;
        for (int i = 0; i < 101; ++i)
        {
            const auto begin = std::chrono::steady_clock::now();
            work();
            all.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count());
        }
        std::sort(all.begin(), all.end());
        return std::pair{all[50], all.back()};
    };
    const auto [out, worstOut] = time([&] { CopyOut(chip, level, false, 1, corner, 1920, 1080, memory.data(), memory.size(), rows.data(), 7680); });
    const auto [in, worstIn] = time([&] { CopyIn(chip, level, false, 1, corner, 1920, 1080, memory.data(), memory.size(), rows.data(), 7680); });
    std::printf("1920 x 1080, 32 bits, mode 4, 101 runs: CopyOut %.2f ms (worst %.2f), CopyIn %.2f ms (worst %.2f)\n", out, worstOut, in, worstIn);
}
}

int main(int argc, char** argv)
{
    const std::string_view option = argc > 1 ? argv[1] : "";
    if (option == "--help")
    {
        std::puts("tiles_test: tests of cafe_tiles; 0 if all hold.\n  --speed  only measure the copies of a 1920 x 1080 picture (build with -O2)\n"
                  "  --answers  only the console's numbers from ANSWERS.md");
        return 0;
    }
    if (option == "--speed")
    {
        Speed();
        return 0;
    }
    if (option == "--answers")
    {
        TestAnswers();
        std::printf("%d checks, %d failed\n", g_checks, g_failures);
        return g_failures == 0 ? 0 : 1;
    }
    Random random;
    TestByHand();
    TestAnswers();
    TestRefusals();
    TestScreens(random);
    TestPictures(random, 3000);
    TestAnything(random, 2000000);
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
