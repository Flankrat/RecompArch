// SPDX-License-Identifier: GPL-3.0-or-later
// Tests runtime/cafe/cafe_surfaces.cpp: what the Wii U's graphics files are told about pictures in a game's memory.
// Exit status: 0 when everything is right. Run by tools/tests/test_cafe_surfaces.py.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "cafe/cafe_surfaces.h"

static int s_messages = 0;
void Log_Write(int level, const std::string&) { s_messages += level > 1; }

using namespace cafe;
using namespace cafe::surfaces;
namespace
{
int s_wrong = 0;
void Check(const char* what, uint64_t got, uint64_t expected)
{
    if (got == expected) return;
    s_wrong++;
    std::printf("%s: %llu instead of %llu\n", what, (unsigned long long)got, (unsigned long long)expected);
}
constexpr uint32_t kRgba8 = 0x1A, kBc3 = 0x33, kNv12 = 0x81;
enum : uint32_t { kD2 = 1, kD3 = 2, kArray = 5 };

void Sizes()
{
    // a level 0 smaller than the chip's big tiles still has their size
    const tiles::Level small = LevelOf({ kRgba8, kD2, 4, 16, 16, 1 }, 0);
    Check("16 x 16: mode", (uint64_t)small.mode, 4);
    Check("16 x 16: width", small.width, 32);
    Check("16 x 16: height", small.height, 16);
    Check("16 x 16: bytes", small.bytes, 2048);
    Check("16 x 16: start multiple", small.startAlign, 2048);
    // rows without gaps, and what a screen's picture needs instead
    Check("rows: width", LevelOf({ kRgba8, kD2, 0, 854, 480, 1 }, 0).width, 854);
    Check("shown rows: width", LevelOf({ kRgba8, kD2, 0, 854, 480, 1, 0, false, true }, 0).width, 864);
    // GX2's own number for rows (16) is no mode of the chip
    const tiles::Level special = LevelOf({ kBc3, kD2, 16, 100, 60, 1, 0, false, true }, 1);
    Check("mode 16: mode", (uint64_t)special.mode, 0);
    Check("mode 16: width", special.width, 13);
    Check("mode 16: height", special.height, 8);
    Check("mode 16: bytes", special.bytes, 13 * 8 * 16);
    // where the levels start in the memory they share
    const uint32_t starts[] = { 0, 0, 524288, 655360, 688128, 696320 };
    for (uint32_t level = 0; level < 6; level++) Check("a level's start", LevelStart({ kRgba8, kD2, 0, 854, 480, 1 }, level), starts[level]);
    // four slices together don't work for elements of 128 bits
    Check("128 bits: mode", (uint64_t)LevelOf({ 0x823, kD3, 7, 64, 64, 8 }, 0).mode, 4);
    // a picture of 8 bits with a half size one behind it is stored as one of 8 bits
    Check("NV12: bits", LevelOf({ kNv12, kD2, 4, 64, 64, 1 }, 0).elementBits, 8);
}
void Odd()
{
    // pictures nobody has filled in yet have some size: callers divide by it
    for (const uint32_t mode : { 0u, 1u, 2u, 3u, 4u, 7u, 16u, 32u })
    {
        const tiles::Level level = LevelOf({ 0, 0, mode, 0, 0, 0 }, 0);
        Check("nothing filled in: has a size", level.width && level.height && level.slices && level.bytes && level.startAlign && level.widthStep && level.heightStep, 1);
    }
    // a way of storing that isn't known: said once, then taken for the nearest
    s_messages = 0;
    for (int n = 0; n < 3; n++) Check("mode 5: taken for", (uint64_t)LevelOf({ kRgba8, kD2, 5, 64, 64, 1 }, 0).mode, 4);
    Check("mode 11: taken for", (uint64_t)LevelOf({ kRgba8, kD3, 11, 64, 64, 8 }, 0).mode, 7);
    Check("messages", s_messages, 2);
}
void Slices()
{
    const Surface array{ kRgba8, kArray, 4, 64, 64, 4 };
    const Slice second = SliceOf(array, 0x1000000, 0x2000000, 0, 1);
    Check("slice 1: start", second.start, 0x1000000 + 16384);
    Check("slice 1: bytes", second.bytes, 16384);
    Check("slice 1 of level 1: start", SliceOf(array, 0x1000000, 0x2000000, 1, 1).start, 0x2000000 + 4096);
    const Slice thick = SliceOf({ kRgba8, kD3, 7, 64, 64, 8 }, 0x1000000, 0x2000000, 0, 6);
    Check("slice 6 of fours: start", thick.start, 0x1000000 + 65536);
    Check("slice 6 of fours: which", thick.inGroup, 2);
}
void Places()
{
    const tiles::Level level = LevelOf({ kRgba8, kArray, 4, 64, 64, 3 }, 0);
    Check("the first element", ElementAt(level, {}, 0, 0, 0), 0);
    Check("the first element of slice 1", ElementAt(level, {}, 0, 0, 1), 16896);
    Check("another channel first", ElementAt(level, TurnsOf(0x100), 0, 0, 0), 256);
    Check("another bank first", ElementAt(level, TurnsOf(0x200), 0, 0, 0), 512);
    Check("outside", ElementAt(level, {}, 64, 0, 0), 0);
}
void Copies()
{
    // from every way of storing to every other and back, with sizes that fill no tile
    struct Way { uint32_t mode, shape, depth, slice; };
    const Way ways[] = { { 0, kD2, 1, 0 }, { 1, kArray, 2, 1 }, { 16, kD2, 1, 0 }, { 2, kArray, 2, 1 }, { 3, kD3, 4, 3 }, { 4, kArray, 3, 2 }, { 7, kD3, 8, 5 } };
    const uint32_t formats[] = { 0x01, 0x07, 0x1A, 0x81E, 0x823 };
    for (uint32_t format : formats)
        for (const Way& from : ways)
            for (const Way& to : ways)
            {
                const tiles::Level c = LevelOf({ format, from.shape, from.mode, 37, 21, from.depth }, 0), d = LevelOf({ format, to.shape, to.mode, 37, 21, to.depth }, 0);
                const size_t row = 37 * c.elementBits / 8, stride = row + 5;
                std::vector<uint8_t> plain(stride * 21), back(plain.size(), 0xEE);
                for (size_t n = 0; n < plain.size(); n++) plain[n] = (uint8_t)(n * 31 + n / 251);
                // (as a copy command names them: the stored size only)
                const tiles::Level a = KnownLevel((uint32_t)c.mode, c.elementBits, c.width, c.height, c.slices), b = KnownLevel((uint32_t)d.mode, d.elementBits, d.width, d.height, d.slices);
                Check("the size of a level known already", a.bytes, c.bytes);
                std::vector<uint8_t> first(a.bytes), second(b.bytes), between(row * 21);
                const Turns turns = TurnsOf(0x500);
                bool fine = CopyIn(a, turns, from.slice, 37, 21, first.data(), plain.data(), stride);
                fine = fine && CopyOut(a, turns, from.slice, 37, 21, first.data(), between.data(), row);
                fine = fine && CopyIn(b, turns, to.slice, 37, 21, second.data(), between.data(), row);
                fine = fine && CopyOut(b, turns, to.slice, 37, 21, second.data(), back.data(), stride);
                Check("a copy's answer", fine, 1);
                size_t wrong = 0;
                for (size_t n = 0; n < plain.size(); n++) wrong += back[n] != (n % stride < row ? plain[n] : 0xEE);
                Check("wrong bytes after a copy", wrong, 0);
            }
    // rows of a length of the game's own: only mode 0 has them (mode 1 rounds a row to 64 elements or the chip's
    // group, so a mode 1 level 3 wide can't be stored and is refused)
    uint8_t three[3 * 3 * 4], out[3 * 3 * 4] = {};
    for (size_t n = 0; n < sizeof three; n++) three[n] = (uint8_t)(n + 1);
    Check("rows of 3", CopyOut(KnownLevel(0, 32, 3, 3, 1), {}, 0, 3, 3, three, out, 12) && !memcmp(three, out, sizeof out), 1);
    Check("rows of 3: the second", ElementAt(KnownLevel(0, 32, 3, 3, 1), {}, 0, 1, 0), 12);
    Check("mode 1, 3 wide: refused", ElementAt(KnownLevel(1, 32, 3, 3, 1), {}, 0, 1, 0), 0xFFFFFFFFu);
    // the level given for a picture that can't be stored as it says (one row of mode 1) is one the tiles code takes
    for (const uint32_t bits : { 8u, 16u, 32u, 128u })
        Check("one row of mode 1: usable", ElementAt(KnownLevel(1, bits, std::max(64u, 256u / (bits / 8)), 1, 1), {}, 1, 0, 0), bits / 8);
    // more than there is: refused, and nothing is touched
    const tiles::Level level = KnownLevel(4, 32, 32, 16, 1);
    std::vector<uint8_t> memory(level.bytes), rows(33 * 17 * 4, 7);
    Check("too wide", CopyIn(level, {}, 0, 33, 16, memory.data(), rows.data(), 33 * 4), 0);
    Check("too high", CopyIn(level, {}, 0, 32, 17, memory.data(), rows.data(), 33 * 4), 0);
    Check("no such slice", CopyIn(level, {}, 1, 32, 16, memory.data(), rows.data(), 33 * 4), 0);
    Check("untouched", memory == std::vector<uint8_t>(level.bytes), 1);
}
}

int main()
{
    Sizes();
    Odd();
    Slices();
    Places();
    std::thread other(Copies);      // (the graphics thread and a game's helper copy at the same time)
    Copies();
    other.join();
    if (!s_wrong) std::puts("all right");
    return s_wrong != 0;
}
