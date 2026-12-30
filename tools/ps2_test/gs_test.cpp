// SPDX-License-Identifier: GPL-3.0-or-later
//
// The graphics chip (runtime/ps2/gs.h) on packets put together here: where pixels lie in its memory, what
// each test and mixing step does to a pixel, and first whole pictures. The expected values follow from the rules; the numbers
// of the memory's layout are single entries of PCSX2's tables (pcsx2/GS/GSTables.cpp, GPL-3.0+).
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <tuple>
#include <vector>

#include "ps2/gs.h"

void Check(bool ok, const std::string& what);

namespace
{
using namespace gs;
enum Kind : uint64_t { POINT, LINE, STRIP_LINE, TRIANGLE, STRIP, FAN, SPRITE, SMOOTH = 8, TEXTURE = 16, FOGGED = 32, BLEND = 64, BY_UV = 256, CONTEXT_2 = 512 };
constexpr uint32_t AT_BLOCK = 1024, TO_BLOCK = 12288;
constexpr uint32_t RED = 0x800000FF, GREEN = 0x8000FF00, BLUE = 0x80FF0000, WHITE = 0x80FFFFFF, CLEAR = 0x80402010;

struct Screen // 64 x 64 pixels, the depth buffer behind it, a texture at block 1024
{
    Machine m;
    std::vector<uint8_t> packet;
    static constexpr uint32_t Z_BASE = 128, TEXTURE_AT = 1024, TABLE_AT = 2048;
    explicit Screen(uint32_t format = CT32)
    {
        Reset(m);
        Set(FRAME_1, (uint64_t)format << 24 | 1 << 16);
        Set(ZBUF_1, Z_BASE / 32), Set(TEST_1, 1 << 16 | 1 << 17); // (always)
        Set(SCISSOR_1, (uint64_t)63 << 48 | 63 << 16);
        Set(XYOFFSET_1, (uint64_t)(2048 * 16) << 32 | 2048 * 16);
        Set(COLCLAMP, 1);
        Set(PRIM, SPRITE), Color(CLEAR), At(0, 0), At(64, 64);
        Send();
    }
    void Quad(uint64_t lo, uint64_t hi)
    {
        packet.resize(packet.size() + 16);
        std::memcpy(&packet[packet.size() - 16], &lo, 8), std::memcpy(&packet[packet.size() - 8], &hi, 8);
    }
    // The registers go in by packet, one row each: "A+D", a value and which register it is for.
    std::vector<std::pair<uint64_t, uint64_t>> rows;
    void Set(uint32_t reg, uint64_t v) { rows.push_back({v, reg}); }
    void Color(uint32_t c, float q = 1)
    {
        uint32_t bits;
        std::memcpy(&bits, &q, 4);
        Set(RGBAQ, c | (uint64_t)bits << 32);
    }
    void At(double x, double y, uint32_t z = 0) { Set(XYZ2, (uint64_t)((x + 2048) * 16) | (uint64_t)((y + 2048) * 16) << 16 | (uint64_t)z << 32); }
    void Send()
    {
        Quad(rows.size() | 1 << 15 | 1ull << 60, AD);
        for (auto [v, reg] : rows)
            Quad(v, reg);
        rows.clear();
        for (size_t at = 0; at < packet.size();)
            at += Packet(m, 2, &packet[at], packet.size() - at);
        packet.clear();
    }
    void Box(uint32_t c, double x0, double y0, double x1, double y1, uint32_t z = 0, uint64_t more = 0) { Set(PRIM, SPRITE | more), Color(c), At(x0, y0, z), At(x1, y1, z), Send(); }
    uint32_t Pixel(uint32_t x, uint32_t y, uint32_t format = CT32) const { return ReadPixel(m, 0, 1, format, x, y); }
    // A picture for the chip's memory, sent the way games do.
    void Upload(uint32_t base, uint32_t width, uint32_t format, uint32_t x, uint32_t y, uint32_t w, uint32_t h, std::vector<uint8_t> data)
    {
        data.resize((data.size() + 15) & ~size_t(15));
        Set(BITBLTBUF, (uint64_t)base << 32 | (uint64_t)width << 48 | (uint64_t)format << 56);
        Set(TRXPOS, (uint64_t)x << 32 | (uint64_t)y << 48), Set(TRXREG, w | (uint64_t)h << 32), Set(TRXDIR, 0), Send();
        Quad(data.size() / 16 | 1 << 15 | 2ull << 58, 0);
        packet.insert(packet.end(), data.begin(), data.end());
        size_t at = 0;
        while (at < packet.size())
            at += Packet(m, 1, &packet[at], packet.size() - at);
        packet.clear();
    }
};
void Is(uint32_t got, uint32_t want, const std::string& what)
{
    char t[64];
    std::snprintf(t, sizeof t, ": %08x, wanted %08x", got, want);
    Check(got == want, "graphics, " + what + t);
}

void Memory()
{
    struct Shape { Format format; uint32_t w, h, bits; } const shapes[] = {
        {CT32, 64, 32, 32}, {CT24, 64, 32, 24}, {CT16, 64, 64, 16}, {CT16S, 64, 64, 16}, {T8, 128, 64, 8}, {T4, 128, 128, 4}, {T8H, 64, 32, 8}, {T4HL, 64, 32, 4},
        {T4HH, 64, 32, 4}, {Z32, 64, 32, 32}, {Z24, 64, 32, 24}, {Z16, 64, 64, 16}, {Z16S, 64, 64, 16}};
    Machine m;
    Reset(m);
    for (const Shape& s : shapes) // a page holds every pixel once, and nothing lands outside of it
    {
        std::memset(m.memory.data(), 0, m.memory.size());
        const uint32_t all = s.bits == 32 ? ~0u : (1u << s.bits) - 1;
        const auto value = [&](uint32_t x, uint32_t y) { return (x * 2654435761u ^ y * 40503u ^ x * y * 97u) & all; };
        for (uint32_t y = 0; y < s.h; y++)
            for (uint32_t x = 0; x < s.w; x++)
                WritePixel(m, 96, s.w / 64, s.format, x, y, value(x, y));
        bool same = true, outside = false;
        for (uint32_t y = 0; y < s.h; y++)
            for (uint32_t x = 0; x < s.w; x++)
                same &= ReadPixel(m, 96, s.w / 64, s.format, x, y) == value(x, y);
        for (uint32_t n = 0; n < 1 << 16; n++)
            outside |= m.memory[n] && (n < 96 * 256 || n >= 128 * 256);
        Check(same && !outside, "graphics, a page of format " + std::to_string(s.format));
    }
    // Single places: which byte (or 4 bits) of the memory a pixel is.
    struct Spot { Format format; uint32_t x, y, block, pixel; } const spots[] = {
        {CT32, 5, 3, 0, 27}, {CT32, 8 + 7, 7, 1, 63}, {CT32, 40, 16, 25, 0}, {CT16, 9, 2, 0, 35}, {CT16, 16, 0, 2, 0}, {CT16, 48, 56, 31, 0}, {CT16S, 32, 0, 16, 0},
        {CT16S, 0, 16, 8, 0}, {CT16S, 0, 32, 4, 0}, {T8, 1, 0, 0, 4}, {T8, 0, 2, 0, 33}, {T8, 15, 15, 0, 255}, {T8, 16, 16, 3, 0}, {T4, 31, 0, 0, 110}, {T4, 0, 2, 0, 65},
        {T4, 0, 4, 0, 192}, {T4, 32, 16, 3, 0}, {Z32, 0, 0, 24, 0}, {Z16, 0, 0, 24, 0}, {Z16S, 32, 0, 8, 0}};
    for (const Spot& s : spots)
    {
        const uint32_t bits = s.format == T4 ? 4 : s.format == T8 ? 8 : s.format == CT32 || s.format == Z32 ? 32 : 16;
        std::memset(m.memory.data(), 0, 8192);
        WritePixel(m, 0, 2, s.format, s.x, s.y, 1);
        const uint32_t bit = s.block * 2048 + s.pixel * bits;
        Is(m.memory[bit / 8], 1u << (bit & 7), "where pixel " + std::to_string(s.x) + ", " + std::to_string(s.y) + " of format " + std::to_string(s.format) + " lies");
    }
    m.memory[MEMORY - 1] = 0;
    WritePixel(m, 16383, 1, CT32, 7, 7, 0x12345678), WritePixel(m, 16383, 63, T8, 2047, 2047, 1);
    Is(m.memory[MEMORY - 1], 0x12, "the last byte of the memory");
}

void Shapes()
{
    {
        Screen s;
        Is(s.Pixel(0, 0), CLEAR, "a cleared picture"), Is(s.Pixel(63, 63), CLEAR, "its last pixel");
        s.Box(RED, 10, 20, 12, 21);
        Check(s.Pixel(10, 20) == RED && s.Pixel(11, 20) == RED && s.Pixel(12, 20) == CLEAR && s.Pixel(10, 21) == CLEAR && s.Pixel(9, 20) == CLEAR && s.Pixel(10, 19) == CLEAR,
              "graphics, a box ends before its lower right corner");
        s.Box(GREEN, 30.0625, 30, 31.0625, 31); // begins just behind pixel 30
        Check(s.Pixel(30, 30) == CLEAR && s.Pixel(31, 30) == GREEN && s.Pixel(32, 30) == CLEAR, "graphics, sixteenths of a pixel");
        s.Set(SCISSOR_1, (uint64_t)41 << 48 | (uint64_t)40 << 32 | 41 << 16 | 40);
        s.Box(BLUE, 0, 0, 64, 64);
        Check(s.Pixel(40, 40) == BLUE && s.Pixel(41, 41) == BLUE && s.Pixel(39, 40) == CLEAR && s.Pixel(42, 41) == CLEAR && s.Pixel(41, 42) == CLEAR, "graphics, only the window that is allowed");
    }
    {   // four triangles round a crooked middle, each adding 0x40: every pixel of the square is drawn once, none twice
        Screen s;
        s.Box(0x80000000, 0, 0, 64, 64);
        s.Set(ALPHA_1, 0 | 2 << 2 | 2 << 4 | 1 << 6 | (uint64_t)0x80 << 32); // new * 1 + old
        s.Set(PRIM, FAN | BLEND), s.Color(0x80404040);
        s.At(23.3125, 31.4375);
        for (const auto& [x, y] : {std::pair{4., 4.}, {60., 4.}, {60., 60.}, {4., 60.}, {4., 4.}})
            s.At(x, y);
        s.Send();
        uint32_t wrong = 0;
        for (uint32_t y = 0; y < 64; y++)
            for (uint32_t x = 0; x < 64; x++)
                wrong += s.Pixel(x, y) != (x >= 4 && x < 60 && y >= 4 && y < 60 ? 0x80404040 : 0x80000000);
        Is(wrong, 0, "pixels between neighbouring triangles");
        Check(s.m.triangles == 4, "graphics, a fan's triangles");
    }
    {   // colours change evenly from corner to corner; without that the last corner's counts. A strip turns every other triangle
        Screen s;
        s.Set(PRIM, STRIP | SMOOTH);
        s.Color(0x80000000), s.At(0, 0), s.Color(0x800000A0), s.At(32, 0), s.Color(0x80A00000), s.At(0, 32), s.Color(0x80A000A0), s.At(32, 32), s.Send();
        Check(s.Pixel(0, 0) == 0x80000000 && s.Pixel(16, 0) == 0x80000050 && s.Pixel(0, 16) == 0x80500000 && s.Pixel(31, 31) == 0x809B009B, "graphics, colours between the corners");
        s.Set(PRIM, TRIANGLE), s.Color(RED), s.At(0, 0), s.Color(GREEN), s.At(8, 0), s.Color(BLUE), s.At(0, 8), s.Send();
        Is(s.Pixel(1, 1), BLUE, "one colour for a triangle");
        s.Set(PRIM, STRIP), s.Color(RED), s.At(40, 40), s.At(48, 40), s.Set(XYZ3, (uint64_t)((40 + 2048) * 16) | (uint64_t)((48 + 2048) * 16) << 16), s.At(48, 48), s.Send();
        Check(s.Pixel(41, 41) == CLEAR && s.Pixel(47, 47) == RED, "graphics, a corner that doesn't draw");
    }
    {
        Screen s;
        s.Set(PRIM, LINE), s.Color(RED), s.At(5, 5), s.At(9, 5), s.At(20, 20), s.At(17, 23), s.Set(PRIM, POINT), s.At(30, 7), s.Send();
        Check(s.Pixel(4, 5) == CLEAR && s.Pixel(5, 5) == RED && s.Pixel(8, 5) == RED && s.Pixel(9, 5) == CLEAR, "graphics, a line");
        Check(s.Pixel(20, 20) == RED && s.Pixel(18, 22) == RED && s.Pixel(17, 23) == CLEAR && s.Pixel(30, 7) == RED && s.Pixel(31, 7) == CLEAR, "graphics, a slanted line and a point");
    }
}

void PixelTests()
{
    for (const uint32_t format : {Z32, Z24, Z16, Z16S}) // nearer is bigger
    {
        Screen s;
        s.Set(ZBUF_1, (uint64_t)Screen::Z_BASE / 32 | (format & 15) << 24);
        s.Box(RED, 0, 0, 8, 8, 0x5000);
        s.Set(TEST_1, 1 << 16 | 2 << 17); // at least as near
        s.Box(GREEN, 0, 0, 4, 8, 0x4FFF), s.Box(BLUE, 0, 0, 2, 8, 0x5000);
        s.Set(TEST_1, 1 << 16 | 3 << 17); // nearer
        s.Box(WHITE, 0, 0, 1, 8, 0x5000), s.Box(GREEN, 7, 0, 8, 8, 0x5001);
        Check(s.Pixel(0, 0) == BLUE && s.Pixel(2, 0) == RED && s.Pixel(7, 0) == GREEN, "graphics, what is behind stays hidden, depth format " + std::to_string(format));
        Is(ReadPixel(s.m, Screen::Z_BASE, 1, format, 7, 7), 0x5001, "the depth that is kept");
        s.Set(TEST_1, 1 << 16), s.Box(WHITE, 0, 0, 8, 8, ~0u);
        Is(s.Pixel(5, 5), RED, "the depth test that nothing passes");
        s.Set(TEST_1, 1 << 16 | 1 << 17), s.Set(ZBUF_1, (uint64_t)Screen::Z_BASE / 32 | (format & 15) << 24 | 1ull << 32), s.Box(WHITE, 0, 0, 8, 8, 9);
        Is(ReadPixel(s.m, Screen::Z_BASE, 1, format, 7, 7), 0x5001, "a depth buffer that isn't to be written");
        s.Set(ZBUF_1, (uint64_t)Screen::Z_BASE / 32 | (format & 15) << 24), s.Box(WHITE, 0, 0, 8, 8, 0x12345678);
        Is(ReadPixel(s.m, Screen::Z_BASE, 1, format, 7, 7), format == Z32 ? 0x12345678 : format == Z24 ? 0xFFFFFF : 0xFFFF, "a depth that is too great for its format");
    }
    {
        Screen s;
        s.Set(FOGCOL, 0xFF0000), s.Set(FOG, (uint64_t)64 << 56), s.Box(RED, 0, 0, 4, 4, 0, FOGGED);
        Is(s.Pixel(1, 1), 0x80BF003F, "a quarter of the colour, the rest fog");
        // The second set of registers, with a picture of its own
        s.Set(FRAME_1 + 1, 1 << 16 | Screen::TEXTURE_AT / 32), s.Set(SCISSOR_1 + 1, (uint64_t)63 << 48 | 63 << 16), s.Set(XYOFFSET_1 + 1, (uint64_t)(2048 * 16) << 32 | 2048 * 16);
        s.Set(ZBUF_1 + 1, Screen::Z_BASE / 32), s.Set(TEST_1 + 1, 1 << 16 | 1 << 17), s.Box(GREEN, 8, 8, 12, 12, 0, CONTEXT_2);
        Is(ReadPixel(s.m, Screen::TEXTURE_AT, 1, CT32, 9, 9), GREEN, "drawn with the second set of registers"), Is(s.Pixel(9, 9), CLEAR, "and not with the first");
        // A packet whose number of registers is 0 has 16
        s.Quad(1 | 1 << 15, 0xEFFFFFFFFFFFFFFF);
        for (int n = 0; n < 15; n++)
            s.Quad(~0ull, FOGCOL);
        s.Quad(0x123456, FOGCOL);
        Is((uint32_t)Packet(s.m, 2, s.packet.data(), s.packet.size()), 17 * 16, "16 registers"), Is((uint32_t)s.m.reg[FOGCOL], 0x123456, "the last of them");
    }
    for (uint32_t how = 0; how < 8; how++) // alpha 0x7F, 0x80 and 0x81 against 0x80
    {
        const uint32_t passes[8] = {0, 7, 1, 3, 2, 6, 4, 5};
        for (uint32_t n = 0; n < 3; n++)
        {
            Screen s;
            s.Set(TEST_1, 1 | how << 1 | 0x80 << 4 | 1 << 16 | 1 << 17);
            s.Box((0x7F + n) << 24 | 0x112233, 0, 0, 8, 8, 5);
            Is(s.Pixel(3, 3) != CLEAR, passes[how] >> n & 1, "alpha test " + std::to_string(how));
        }
    }
    const uint32_t color[4] = {CLEAR, 0x01112233, CLEAR, 0x80112233}, depth[4] = {0, 0, 5, 0}; // what gets through when the test fails
    for (uint32_t what = 0; what < 4; what++)
    {
        Screen s;
        s.Set(TEST_1, 1 | what << 12 | 1 << 16 | 1 << 17), s.Box(0x01112233, 0, 0, 8, 8, 5);
        Is(s.Pixel(3, 3), color[what], "after a failed alpha test " + std::to_string(what));
        Is(ReadPixel(s.m, Screen::Z_BASE, 1, Z32, 3, 3), depth[what], "the depth after a failed alpha test " + std::to_string(what));
    }
    {   // only where the picture's alpha has its highest bit, or hasn't
        Screen s;
        s.Box(0x7F000000, 0, 0, 4, 8);
        s.Set(TEST_1, 1 << 14 | 1 << 15 | 1 << 16 | 1 << 17), s.Box(RED, 0, 0, 8, 4);
        s.Set(TEST_1, 1 << 14 | 1 << 16 | 1 << 17), s.Box(GREEN, 0, 4, 8, 8);
        Check(s.Pixel(0, 0) == 0x7F000000 && s.Pixel(4, 0) == RED && s.Pixel(0, 4) == GREEN && s.Pixel(4, 4) == CLEAR, "graphics, the test of the picture's alpha");
    }
    {   // mixing with what is there: (new - old) * alpha + old, too big, and cut off instead of held
        Screen s;
        s.Set(ALPHA_1, 0 | 1 << 2 | 0 << 4 | 1 << 6);
        s.Box(0x40FF8000, 0, 0, 8, 8, 0, BLEND);
        Is(s.Pixel(1, 1), 0x409F5008, "half of each");
        s.Set(ALPHA_1, 0 | 2 << 2 | 1 << 4 | 1 << 6), s.Box(0x40FF8000, 0, 0, 8, 8, 0, BLEND); // times the picture's own alpha, which is 0x40
        Is(s.Pixel(1, 1), 0x40FF9008, "too bright is held");
        s.Set(COLCLAMP, 0), s.Set(ALPHA_1, 2 | 0 << 2 | 2 << 4 | 1 << 6 | (uint64_t)0x80 << 32), s.Box(0x40010203, 0, 0, 8, 8, 0, BLEND);
        Is(s.Pixel(1, 1), 0x40FE8E05, "the picture less the colour");
        s.Set(ALPHA_1, 0 | 2 << 2 | 2 << 4 | 1 << 6 | (uint64_t)0x80 << 32), s.Box(0x40020000, 0, 0, 8, 8, 0, BLEND);
        Is(s.Pixel(1, 1), 0x40008E05, "or starts again at 0");
        s.Set(PABE, 1), s.Box(0x7F010101, 0, 0, 8, 8, 0, BLEND);
        Is(s.Pixel(1, 1), 0x7F010101, "no mixing without the alpha's highest bit");
        s.Set(FBA_1, 1), s.Set(FRAME_1, 1 << 16 | 0x00FF00FFull << 32), s.Box(0x01AABBCC, 0, 0, 8, 8);
        Is(s.Pixel(1, 1), 0x8101BB01, "bits that are to be left alone");
    }
    for (const uint32_t format : {CT24, CT16, CT16S}) // fewer bits
    {
        Screen s(format);
        s.Box(0xFFC8A498, 0, 0, 8, 8);
        Is(s.Pixel(2, 2, format), format == CT24 ? 0xC8A498 : 0xE693, "a colour in format " + std::to_string(format));
        s.Set(ALPHA_1, 0 | 2 << 2 | 1 << 4 | 1 << 6), s.Box(0x00080808, 0, 0, 8, 8, 0, BLEND); // (the alpha that is there: 0x80)
        Is(s.Pixel(2, 2, format), format == CT24 ? 0xD0ACA0 : 0x6AB4, "mixing in format " + std::to_string(format));
    }
}

void Textures()
{
    const auto tex0 = [](uint32_t format, uint32_t how, bool alpha, uint32_t table = 0, uint32_t load = 0, uint32_t place = 0) {
        return (uint64_t)Screen::TEXTURE_AT | (format == T8 || format == T4 ? 2ull : 1ull) << 14 | (uint64_t)format << 20 | 4ull << 26 | 4ull << 30 | (uint64_t)alpha << 34 |
               (uint64_t)how << 35 | (uint64_t)Screen::TABLE_AT << 37 | (uint64_t)table << 51 | (uint64_t)place << 56 | (uint64_t)load << 61;
    };
    const auto draw = [](Screen& s, uint32_t c, int u0 = 0) { // 16 x 16 texels, one to a pixel
        s.Set(PRIM, SPRITE | TEXTURE | BY_UV), s.Color(c), s.Set(UV, (uint64_t)(u0 * 16)), s.At(8, 8), s.Set(UV, (uint64_t)((u0 + 16) * 16) | 256 << 16), s.At(24, 24), s.Send();
    };
    std::vector<uint8_t> plain;
    for (uint32_t n = 0; n < 256; n++)
        for (const uint32_t v : {n & 15, n >> 4, 0x20u, 0x40u})
            plain.push_back((uint8_t)v);
    {
        Screen s;
        s.Upload(Screen::TEXTURE_AT, 1, CT32, 0, 0, 16, 16, plain);
        s.Set(TEX0_1, tex0(CT32, 1, true));
        draw(s, WHITE);
        Check(s.Pixel(8, 8) == 0x40200000 && s.Pixel(23, 8) == 0x4020000F && s.Pixel(8 + 3, 8 + 9) == 0x40200903 && s.Pixel(24, 8) == CLEAR, "graphics, a texture as it is");
        draw(s, WHITE, 5); // over its right edge
        Is(s.Pixel(8 + 12, 8), 0x40200001, "a texture that goes on at its beginning");
        s.Set(CLAMP_1, 1), draw(s, WHITE, 5);
        Is(s.Pixel(8 + 12, 8), 0x4020000F, "or stays at its edge");
        s.Set(CLAMP_1, 2 | 4 << 4 | 9 << 14), draw(s, WHITE);
        Check(s.Pixel(8, 8) == 0x40200004 && s.Pixel(23, 8) == 0x40200009, "graphics, a part of a texture");
        s.Set(CLAMP_1, 3 | 3 << 4 | 8 << 14), draw(s, WHITE);
        Is(s.Pixel(8 + 6, 8), 0x4020000A, "a part of a texture, again and again");
        s.Set(CLAMP_1, 0);
        for (uint32_t how = 0; how < 4; how++) // colour ff ff ff and alpha 40 with the texel 03 09 20, alpha 40
        {
            const uint32_t c = 0x40FFFFFF, r = how == 0 ? 5 : how == 1 ? 3 : 5 + 0x40, g = how == 0 ? 17 : how == 1 ? 9 : 17 + 0x40, b = how == 0 ? 63 : how == 1 ? 32 : 63 + 0x40,
                           a = how == 0 ? 0x20 : how == 2 ? 0x80 : 0x40;
            s.Set(TEX0_1, tex0(CT32, how, true)), draw(s, c);
            Is(s.Pixel(8 + 3, 8 + 9), a << 24 | b << 16 | g << 8 | r, "a texture with a colour, way " + std::to_string(how));
        }
        s.Set(TEX0_1, tex0(CT32, 1, false)), draw(s, 0x7FFFFFFF);
        Is(s.Pixel(8, 8), 0x7F200000, "a texture whose alpha doesn't count");
        // By s, t and q: the far end twice as far away, so the middle of the picture shows the first third.
        s.Set(TEX0_1, tex0(CT32, 1, true)), s.Set(PRIM, STRIP | TEXTURE);
        const auto corner = [&s](float a, float b, float q, double x, double y) {
            uint32_t w[2];
            std::memcpy(&w[0], &a, 4), std::memcpy(&w[1], &b, 4);
            s.Color(WHITE, q), s.Set(ST, w[0] | (uint64_t)w[1] << 32), s.At(x, y);
        };
        corner(0, 0, 1, 0, 0), corner(0.5f, 0, 0.5f, 48, 0), corner(0, 1, 1, 0, 16), corner(0.5f, 0.5f, 0.5f, 48, 16), s.Send();
        Is(s.Pixel(24, 0), 0x40200005, "a texture that goes into the distance");
        Check(s.m.left_out == 0, "graphics, something was left out");
        s.Set(TEX1_1, 0x20), s.Box(WHITE, 0, 0, 1, 1, 0, TEXTURE);
        Check(s.m.left_out == 1, "graphics, a filter isn't there yet, and is counted");
    }
    for (const bool four : {false, true}) // a colour table, itself a small picture in an order of its own
    {
        Screen s;
        std::vector<uint8_t> table, texture;
        const uint32_t count = four ? 16 : 256;
        for (uint32_t place = 0; place < count; place++)
        {
            const uint32_t n = four ? place : (place & 0xE7) | (place & 8) << 1 | (place & 16) >> 1; // (of 256, the second and third eight are swapped)
            for (const uint32_t v : {n, 255 - n, 7u, 0x80u})
                table.push_back((uint8_t)v);
        }
        for (uint32_t n = 0; n < (four ? 128u : 256u); n++)
            texture.push_back((uint8_t)(four ? (n * 2 & 15) | (n * 2 + 1 & 15) << 4 : n));
        s.Upload(Screen::TABLE_AT, 1, CT32, 0, 0, four ? 8 : 16, four ? 2 : 16, table);
        s.Upload(Screen::TEXTURE_AT, 2, four ? T4 : T8, 0, 0, 16, 16, texture);
        s.Set(TEX0_1, tex0(four ? T4 : T8, 1, true, CT32, 1, four ? 3 : 0)), draw(s, WHITE);
        bool same = true;
        for (uint32_t n = 0; n < 256; n++)
            same &= s.Pixel(8 + n % 16, 8 + n / 16) == (0x80070000 | (255 - (n & (count - 1))) << 8 | (n & (count - 1)));
        Check(same && s.m.table[four ? 48 + 5 : 5] == 0xFA05 && s.m.table[256 + (four ? 48 + 5 : 5)] == 0x8007, std::string("graphics, a texture of ") + (four ? "16" : "256") + " colours");
        const uint32_t before = s.Pixel(9, 8);
        s.Box(0, 0, 0, 1, 1);
        std::memset(&s.m.memory[Screen::TABLE_AT * 256], 0, 1024);
        s.Set(TEX0_1, tex0(four ? T4 : T8, 1, true, CT32, 0, four ? 3 : 0)), draw(s, WHITE);
        Is(s.Pixel(9, 8), before, "a colour table stays loaded");
    }
    {   // the alpha that a texture of 16 bits doesn't have
        Screen s;
        s.Upload(Screen::TEXTURE_AT, 1, CT16, 0, 0, 16, 16, [] {
            std::vector<uint8_t> v(512);
            v[2] = 0x1F, v[5] = 0x80, v[7] = 0xFC; // black, red, black with alpha, blue with alpha
            return v;
        }());
        s.Set(TEXA, 0x11 | 1 << 15 | 0x99ull << 32), s.Set(TEX0_1, tex0(CT16, 1, true)), draw(s, WHITE);
        Check(s.Pixel(8, 8) == 0 && s.Pixel(9, 8) == 0x110000F8 && s.Pixel(10, 8) == 0x99000000 && s.Pixel(11, 8) == 0x99F80000, "graphics, alpha for textures without one");
    }
}

void Transfers()
{
    std::mt19937 rng(5);
    for (const uint32_t format : {CT32, CT24, CT16, CT16S, T8, T4, T8H, T4HL, T4HH, Z32, Z24, Z16, Z16S}) // in, across and out again; the parts come in any size
    {
        Screen s;
        const uint32_t w = 24, h = 10, bits = format == CT24 || format == Z24 ? 24 : (format & 15) == 0xB || format == T8 ? 8 : format == T4 || format == T4HL || format == T4HH ? 4 :
                                                format == CT32 || format == Z32 ? 32 : 16;
        std::vector<uint8_t> data(w * h * bits / 8);
        for (auto& v : data)
            v = (uint8_t)rng();
        s.Upload(Screen::TEXTURE_AT, 2, format, 3, 7, w, h, data);
        s.Set(BITBLTBUF, (uint64_t)Screen::TEXTURE_AT | 2 << 16 | (uint64_t)format << 24 | (uint64_t)Screen::TEXTURE_AT << 32 | 2ull << 48 | (uint64_t)format << 56);
        s.Set(TRXPOS, 3 | 7 << 16 | 5ull << 32 | 8ull << 48 | 3ull << 59), s.Set(TRXDIR, 2); // onto itself: from the other end
        s.Set(TRXPOS, 5 | 8 << 16), s.Set(TRXDIR, 1), s.Send();
        std::vector<uint8_t> back = ReadBack(s.m);
        Check(back.size() == ((data.size() + 15) & ~size_t(15)) && !std::memcmp(back.data(), data.data(), data.size()), "graphics, a picture sent, moved and fetched, format " + std::to_string(format));
        Check(ReadBack(s.m).empty(), "graphics, a picture is fetched once");
    }
    // The three ways to write registers in a packet, whole and cut into rows of 16 bytes.
    for (const bool cut : {false, true})
    {
        Screen s;
        s.Quad(3 | 1ull << 46 | (uint64_t)TRIANGLE << 47 | 2ull << 60, XYZ2 << 4 | RGBAQ);
        for (const auto& [x, y] : {std::pair{0, 0}, {16, 0}, {0, 16}})
            s.Quad(0x11ull | 0x22ull << 32, 0x33 | 0x80ull << 32), s.Quad((uint64_t)((x + 2048) * 16) | (uint64_t)((y + 2048) * 16) << 32, 77);
        s.Quad(1 | 1 << 15 | 1ull << 58 | 5ull << 60, NOP << 16 | XYZ2 << 12 | XYZ2 << 8 | RGBAQ << 4 | PRIM); // two to a row
        s.Quad(SPRITE, GREEN), s.Quad((uint64_t)(2080 * 16) | (uint64_t)(2080 * 16) << 16, (uint64_t)(2084 * 16) | (uint64_t)(2084 * 16) << 16), s.Quad(0, 0);
        const size_t size = s.packet.size();
        size_t at = 0;
        while (at < size)
            at += Packet(s.m, 0, &s.packet[at], cut ? 16 : size - at);
        Check(s.Pixel(2, 2) == 0x80332211 && ReadPixel(s.m, Screen::Z_BASE, 1, Z32, 2, 2) == 77 && s.Pixel(32, 32) == GREEN && s.Pixel(36, 36) == CLEAR && !s.m.path[0].inside,
              cut ? "graphics, a packet in parts" : "graphics, a packet");
        s.Quad(0 | 1 << 15, 0), s.Quad(0, 0);
        Check(Packet(s.m, 0, &s.packet[size], 32) == 16, "graphics, a packet stops at its end");
    }
}

// --- rules that are easily missed (each once was wrong here, or a fault in it went unnoticed) ---
constexpr uint64_t DEPTH_ALWAYS = 1 << 16 | 1 << 17, NEVER = 1 | 0 << 1, NO_DEPTH_WRITE = 1ull << 32;
uint64_t FogAt(double x, double y, uint32_t z, uint32_t fog) // XYZF2
{
    return (uint64_t)((x + 2048) * 16) | (uint64_t)((y + 2048) * 16) << 16 | (uint64_t)z << 32 | (uint64_t)fog << 56;
}
uint64_t Pair(float a, float b)
{
    uint64_t v = 0;
    std::memcpy(&v, &a, 4), std::memcpy((char*)&v + 4, &b, 4);
    return v;
}
void PixelRules()
{
    const std::pair<uint32_t, uint32_t> alike[] = {{Z32, CT32}, {Z24, CT24}, {Z16, CT16}, {Z16S, CT16S}};
    for (const auto& [depth, color] : alike) // a picture in a depth format: the same colours, mixed the same way
    {
        uint32_t got[2][2];
        for (int n = 0; n < 2; n++)
        {
            const uint32_t format = n ? color : depth;
            Screen s(format);
            s.Box(0xFFC8A498, 0, 0, 8, 8), got[n][0] = s.Pixel(2, 2, format);
            s.Set(ALPHA_1, 0 | 2 << 2 | 1 << 4 | 1 << 6), s.Box(0x00080808, 0, 0, 8, 8, 0, BLEND), got[n][1] = s.Pixel(2, 2, format);
        }
        Check(got[0][0] == got[1][0] && got[0][1] == got[1][1], "graphics, a picture in depth format " + std::to_string(depth));
    }
    for (const uint32_t format : {CT24, Z24}) // no alpha is stored: a test of it lets nothing through, whatever it asks for
        for (const uint64_t wants : {0, 1})
        {
            Screen s(format);
            s.Set(TEST_1, DEPTH_ALWAYS | 1 << 14 | wants << 15), s.Box(RED, 0, 0, 8, 8, 5);
            Check(s.Pixel(1, 1, format) == (CLEAR & 0xFFFFFF) && ReadPixel(s.m, Screen::Z_BASE, 1, Z32, 1, 1) == 0, "graphics, the test of an alpha that isn't there");
        }
    for (const uint32_t format : {CT32, CT24, CT16, CT16S}) // "colour only" after a failed alpha test: with 16 bits the alpha goes with it
    {
        Screen s(format);
        s.Box(0, 0, 0, 8, 8), s.Set(TEST_1, DEPTH_ALWAYS | NEVER | 3 << 12), s.Box(0xFF0000F8, 0, 0, 8, 8, 5);
        Is(s.Pixel(1, 1, format), format == CT32 || format == CT24 ? 0xF8 : 0x801F, "colour only, format " + std::to_string(format));
        Is(ReadPixel(s.m, Screen::Z_BASE, 1, Z32, 1, 1), 0, "and no depth");
    }
    {
        Screen s;
        s.Box(0x00102030, 0, 0, 8, 8);
        s.Set(TEST_1, DEPTH_ALWAYS | 1 << 14 | 1 << 15), s.Box(RED, 0, 0, 8, 8, 5);
        Check(s.Pixel(1, 1) == 0x00102030 && ReadPixel(s.m, Screen::Z_BASE, 1, Z32, 1, 1) == 0, "graphics, the picture's alpha refuses the depth, too");
        // (0 - what is there) * 1/128 + colour: a product below 0 is rounded down, not towards 0
        s.Set(TEST_1, DEPTH_ALWAYS), s.Box(0x00010101, 0, 0, 8, 8), s.Set(ALPHA_1, 2 | 1 << 2 | 2 << 4 | 0 << 6 | 1ull << 32), s.Box(0x00808080, 0, 0, 8, 8, 0, BLEND);
        Is(s.Pixel(1, 1), 0x007F7F7F, "a product below 0");
        // PABE asks the alpha that comes, not the one that is there
        s.Set(PABE, 1), s.Set(ALPHA_1, 0 | 2 << 2 | 2 << 4 | 1 << 6 | 0x80ull << 32);
        s.Box(0xFF101010, 0, 0, 8, 8), s.Box(0x7F010101, 0, 0, 8, 8, 0, BLEND), Is(s.Pixel(1, 1), 0x7F010101, "no mixing: the alpha that comes is small");
        s.Box(0x80010101, 0, 0, 8, 8, 0, BLEND), Is(s.Pixel(1, 1), 0x80020202, "mixing: the alpha that comes is great");
        // the tests of the second set of registers
        s.Set(FRAME_1 + 1, 1 << 16), s.Set(SCISSOR_1 + 1, (uint64_t)63 << 48 | 63 << 16), s.Set(XYOFFSET_1 + 1, (uint64_t)(2048 * 16) << 32 | 2048 * 16);
        s.Set(ZBUF_1 + 1, Screen::Z_BASE / 32 | NO_DEPTH_WRITE), s.Set(TEST_1 + 1, DEPTH_ALWAYS | NEVER), s.Box(GREEN, 0, 0, 8, 8, 0, CONTEXT_2);
        Is(s.Pixel(1, 1), 0x80020202, "the second set's own tests");
        s.Set(TEST_1, DEPTH_ALWAYS | NEVER), s.Set(TEST_1 + 1, DEPTH_ALWAYS), s.Box(GREEN, 0, 0, 8, 8, 0, CONTEXT_2), Is(s.Pixel(1, 1), GREEN, "and not the first one's");
        // PRMODECONT 0: what a shape has beside its kind comes from PRMODE
        s.Set(TEST_1, DEPTH_ALWAYS), s.Set(PABE, 0), s.Set(PRMODECONT, 0), s.Set(PRMODE, BLEND), s.Box(0x80010001, 0, 0, 8, 8), Is(s.Pixel(1, 1), 0x8001FF01, "PRMODE's mixing");
        s.Set(PRMODE, 0), s.Box(RED, 0, 0, 8, 8, 0, BLEND), Is(s.Pixel(1, 1), RED, "PRMODE without mixing");
    }
    {   // what is the same at all corners is the same between them; a crooked triangle makes fractions
        Screen s;
        s.Box(0, 0, 0, 64, 64);
        s.Set(ZBUF_1, Screen::Z_BASE / 32), s.Set(PRIM, TRIANGLE | FOGGED | SMOOTH), s.Color(0xFFFFFFFF), s.Set(FOGCOL, 0);
        s.Set(FOG, 200ull << 56), s.At(0, 0, 0xFFFFFFFF), s.At(49, 3, 0xFFFFFFFF), s.At(7, 47, 0xFFFFFFFF), s.Send();
        uint32_t drawn = 0, wrong = 0;
        for (uint32_t y = 0; y < 64; y++)
            for (uint32_t x = 0; x < 64; x++)
                if (const uint32_t v = s.Pixel(x, y))
                    drawn++, wrong += v != 0xFFC7C7C7 || ReadPixel(s.m, Screen::Z_BASE, 1, Z32, x, y) != 0xFFFFFFFF;
        Check(drawn > 1000 && !wrong, "graphics, fog, colour and depth that don't change: " + std::to_string(wrong) + " of " + std::to_string(drawn) + " do");
        // fog between two corners, and of a box: the second corner's
        s.Set(PRIM, STRIP | FOGGED), s.Color(0xFFFFFFFF);
        for (const auto& [x, y, f] : {std::tuple{0, 0, 0u}, {16, 0, 160u}, {0, 16, 0u}, {16, 16, 160u}})
            s.Set(XYZF2, FogAt(x, y, 0, f));
        s.Send(), Is(s.Pixel(4, 3) & 0xFF, 255 * 40 >> 8, "fog a quarter of the way"), Is(s.Pixel(12, 9) & 0xFF, 255 * 120 >> 8, "fog three quarters of the way");
        s.Set(PRIM, SPRITE | FOGGED), s.Set(XYZF2, FogAt(0, 0, 0, 0)), s.Set(XYZF2, FogAt(8, 8, 0, 200)), s.Send(), Is(s.Pixel(1, 1) & 0xFF, 199, "the fog of a box");
        // between whole steps the fog is cut off, not rounded up: 4/16 of 255 is 63.75, so 63 (review #147's planted fault "fog rounds up")
        s.Set(PRIM, STRIP | FOGGED);
        for (const auto& [x, y, f] : {std::tuple{24, 0, 0u}, {40, 0, 255u}, {24, 16, 0u}, {40, 16, 255u}})
            s.Set(XYZF2, FogAt(x, y, 0, f));
        s.Send(), Is(s.Pixel(28, 3) & 0xFF, 255 * 63 >> 8, "fog between two whole steps");
    }
    {   // the packed forms of a corner: where its fog lies, and the bit that says "don't draw"
        Screen s;
        s.Set(FOGCOL, 0), s.Set(PRIM, POINT | FOGGED), s.Color(0xFFFFFFFF), s.Send();
        const auto corner = [&s](uint32_t reg, int x, uint64_t hi) { s.Quad(1 | 1 << 15 | 1ull << 60, reg), s.Quad((uint64_t)((x + 2048) * 16) | (uint64_t)(2048 * 16) << 32, hi), s.Send(); };
        corner(XYZF2, 1, 100ull << 36 | 0x123456 << 4), Is(s.Pixel(1, 0) & 0xFF, 255 * 100 >> 8, "the fog of a packed corner");
        Is(ReadPixel(s.m, Screen::Z_BASE, 1, Z32, 1, 0), 0x123456, "its depth");
        corner(XYZF2, 2, 100ull << 36 | 1ull << 47), corner(XYZ2, 3, 1ull << 47), Check(s.Pixel(2, 0) == CLEAR && s.Pixel(3, 0) == CLEAR, "graphics, a packed corner that doesn't draw");
        corner(XYZ2, 3, 0), Check(s.Pixel(3, 0) != CLEAR, "graphics, a packed corner that draws");
    }
    {   // the output begins inside the memory's picture
        Screen s;
        s.Box(RED, 20, 30, 21, 31);
        s.m.pmode = 2, s.m.dispfb[1] = 1 << 9 | 20ull << 32 | 30ull << 43, s.m.display[1] = 7ull << 32 | 3ull << 44;
        const Picture p = Shown(s.m, 1);
        Check(p.width == 8 && p.height == 4 && p.pixels[0] == (RED | 0xFF000000) && p.pixels[1] == (CLEAR | 0xFF000000) && p.pixels[8] == (CLEAR | 0xFF000000), "graphics, where the output begins");
    }
}

void TextureRules()
{
    constexpr uint32_t AT = Screen::TEXTURE_AT, TABLE = Screen::TABLE_AT;
    // 16 x 16 texels unless said otherwise, decal, with alpha
    const auto tex0 = [](uint32_t format, uint64_t more = 0, uint32_t width = 2, uint32_t size = 4) {
        return (uint64_t)AT | width << 14 | (uint64_t)format << 20 | (uint64_t)size << 26 | (uint64_t)size << 30 | 1ull << 34 | 1ull << 35 | more;
    };
    const auto table = [](uint32_t base, uint32_t format, uint64_t place, uint64_t load, bool row = false) {
        return (uint64_t)base << 37 | (uint64_t)format << 51 | (uint64_t)row << 55 | place << 56 | load << 61;
    };
    const auto texel = [](Screen& s, uint32_t u, uint32_t v = 0) { // that a box of one pixel shows
        s.Set(UV, u * 16 | v * 16 << 16), s.Box(WHITE, 0, 0, 1, 1, 0, TEXTURE | BY_UV);
        return s.Pixel(0, 0);
    };
    for (const auto& [format, stored, want] : {std::tuple{Z32, 0x12345678u, 0x12345678u}, {Z24, 0x7C1Fu, 0x55007C1Fu}, {Z16, 0x7C1Fu, 0x55F800F8u}, {Z16S, 0xFC1Fu, 0x99F800F8u}})
    {
        Screen s;
        WritePixel(s.m, AT, 1, format, 3, 0, stored), s.Set(TEXA, 0x55 | 0x99ull << 32), s.Set(TEX0_1, tex0(format, 0, 1));
        Is(texel(s, 3), want, "a texture in depth format " + std::to_string(format));
    }
    {   // black without alpha, 24 bits
        Screen s;
        WritePixel(s.m, AT, 1, CT24, 1, 0, 1), s.Set(TEXA, 0x55 | 1 << 15), s.Set(TEX0_1, tex0(CT24, 0, 1));
        Check(texel(s, 0) == 0 && texel(s, 1) == 0x55000001, "graphics, black is clear, with 24 bits");
    }
    const auto place16 = [](uint32_t n) { return std::pair{(n & 7) | (n >> 1 & 8), (n >> 5) * 2 + (n >> 3 & 1)}; }; // where a square table has colour n
    {   // 512 places for colours of 16 bits: two tables of 256 beside each other, and a small one far behind
        Screen s;
        for (uint32_t n = 0; n < 256; n++)
        {
            const auto [x, y] = place16(n);
            WritePixel(s.m, TABLE, 1, CT16, x, y, n), WritePixel(s.m, TABLE + 4, 1, CT16S, x, y, 0x8000 | n);
            WritePixel(s.m, AT, 2, T8, n & 15, n >> 4, n);
        }
        s.Set(TEX0_1, tex0(T8, table(TABLE, CT16, 0, 1))), s.Set(TEX0_1, tex0(T8, table(TABLE + 4, CT16S, 16, 1))), s.Send();
        Check(s.m.table[0x35] == 0x35 && s.m.table[256 + 0x35] == 0x8035, "graphics, two tables of 256 colours of 16 bits");
        s.Set(TEXA, 0x55 | 0x99ull << 32), Is(texel(s, 5, 3), 0x9900 << 16 | (0x35 >> 5) << 11 | (0x35 & 31) << 3, "the second of two tables");
        s.Set(TEX0_1, tex0(T8, table(TABLE, CT16, 0, 0))), Is(texel(s, 5, 3), 0x5500 << 16 | (0x35 >> 5) << 11 | (0x35 & 31) << 3, "the first of two tables");
        s.Set(TEX0_1, tex0(T4, table(TABLE, CT16, 31, 1))), s.Send(), Check(s.m.table[496 + 7] == 7 && s.m.table[240 + 7] == 0xF7, "graphics, the last place for a table of 16 colours");
    }
    {   // colours of 32 bits: a table of 256 that begins later leaves its first ones out, and behind the end the last 16 are used again
        Screen s;
        for (uint32_t n = 0; n < 256; n++)
        {
            const auto [x, y] = place16(n);
            WritePixel(s.m, TABLE, 1, CT32, x, y, 0x77000000 | n * 0x10101), WritePixel(s.m, AT, 2, T8, n & 15, n >> 4, n);
            WritePixel(s.m, TABLE + 32, 5, CT32, 32 + n, 7, 0x66000000 | n);
        }
        s.Set(TEX0_1, tex0(T8, table(TABLE, CT32, 2, 1))), s.Send(), Check(s.m.table[0x1F] == 0 && s.m.table[0x20] == 0x2020, "graphics, a table that begins later");
        Is(texel(s, 5, 1), 0x77353535, "its place counts"), Is(texel(s, 5, 15), 0x77F5F5F5, "behind its end");
        s.Set(TEXA, 0x55), s.Set(TEX0_1, tex0(T8, table(TABLE, CT24, 0, 1))), Is(texel(s, 5, 1), 0x77151515, "a table of 24 bits keeps its alpha");
        s.Set(TEXCLUT, 5 | 2 << 6 | 7 << 12), s.Set(TEX0_1, tex0(T8, table(TABLE + 32, CT32, 2, 1, true))), Is(texel(s, 5, 1), 0x66000015, "a table in one row");
        // TEX2 loads a table as TEX0 does, and leaves the rest of TEX0 alone
        s.Set(TEX2_1, (uint64_t)T8 << 20 | table(TABLE, CT32, 0, 1)), Is(texel(s, 5, 3), 0x77353535, "a table loaded by TEX2");
        // no table without a texture that uses it
        s.Set(TEX0_1, tex0(CT32, table(TABLE + 32, CT32, 0, 3))), s.Send();
        Check(s.m.table[0x15] == 0x1515 && s.m.table_base[1] == 0, "graphics, a texture without a table loads one");
    }
    {   // too bright is held, colour and alpha
        Screen s;
        WritePixel(s.m, AT, 1, CT32, 0, 0, 0xC0F0F0F0);
        for (const uint64_t how : {2, 3})
        {
            s.Set(TEX0_1, (tex0(CT32, 0, 1) ^ 1ull << 35) | how << 35), s.Set(UV, 0), s.Box(0x60FFFFFF, 0, 0, 1, 1, 0, TEXTURE | BY_UV);
            Is(s.Pixel(0, 0), how == 2 ? 0xFFFFFFFF : 0xC0FFFFFF, "a highlight that is too bright");
        }
    }
    {   // one texel to a pixel, on a crooked triangle and on a box whose size is no power of two
        Screen s;
        for (uint32_t n = 0; n < 4096; n++)
            WritePixel(s.m, AT, 1, CT32, n % 64, n / 64, 0x80000000 | n / 64 << 8 | n % 64);
        s.Set(TEX0_1, tex0(CT32, 0, 1, 6));
        for (const bool box : {false, true})
        {
            s.Box(0, 0, 0, 64, 64), s.Set(PRIM, (box ? SPRITE : TRIANGLE) | TEXTURE | BY_UV), s.Color(WHITE);
            const std::pair<uint32_t, uint32_t> corners[] = {{0, 0}, {49, box ? 47 : 3}, {7, 47}};
            for (int n = 0; n < (box ? 2 : 3); n++)
                s.Set(UV, corners[n].first * 16 | corners[n].second * 16 << 16), s.At(corners[n].first, corners[n].second);
            s.Send();
            uint32_t drawn = 0, wrong = 0;
            for (uint32_t y = 0; y < 64; y++)
                for (uint32_t x = 0; x < 64; x++)
                    if (const uint32_t v = s.Pixel(x, y))
                        drawn++, wrong += v != (0x80000000 | y << 8 | x);
            Check(drawn > 1000 && !wrong, "graphics, one texel to a pixel: " + std::to_string(wrong) + " of " + std::to_string(drawn) + " show the one beside");
        }
        // by s, t, q: a box takes the second corner's q, and a place far away is wrapped, not held
        s.Set(PRIM, SPRITE | TEXTURE), s.Color(WHITE, 1), s.Set(ST, Pair(0, 0)), s.At(0, 0), s.Color(WHITE, 0.5f), s.Set(ST, Pair(0.125f, 0.125f)), s.At(16, 16), s.Send();
        Is(s.Pixel(4, 8), 0x80000804, "the q of a box");
        s.Set(PRIM, POINT | TEXTURE), s.Color(WHITE, 1), s.Set(ST, Pair(5000 + 3 / 64.f, 0)), s.At(1, 1), s.Send(), Is(s.Pixel(1, 1), 0x80000003, "a place far away");
        s.Color(WHITE, 0), s.Set(ST, Pair(1, 1)), s.At(1, 1), s.Send(), Is(s.Pixel(1, 1), 0x80000000, "a place divided by 0");
        s.Set(TEX0_1, tex0(CT32, 0, 1, 11)), Is(texel(s, 5, 5), 0x80000000, "a texture that says it is larger than 1,024");
    }
}

void TransferRules()
{
    Screen s;
    // Depth formats turn two bits of the whole block number round, so a base between two pages counts as well
    WritePixel(s.m, AT_BLOCK + 8, 1, Z32, 0, 0, 0x12345678), Is(ReadPixel(s.m, AT_BLOCK + 16, 1, CT32, 0, 0), 0x12345678, "a depth buffer that begins inside a page");
    WritePixel(s.m, AT_BLOCK, 1, T8, 0, 64, 0x5A), Is(ReadPixel(s.m, AT_BLOCK, 2, T8, 0, 0), 0x5A, "a width of less than one page");
    WritePixel(s.m, 16383, 1, CT32, 0, 32, 0x87654321), Is(ReadPixel(s.m, 31, 1, CT32, 0, 0), 0x87654321, "a page behind the memory's end");
    // Beyond 2,048 a transfer goes on at 0, to and from the memory and inside it
    std::vector<uint8_t> data;
    for (uint32_t n = 0; n < 64; n++)
        data.push_back((uint8_t)(n + 1));
    s.Upload(AT_BLOCK, 32, CT32, 2040, 0, 16, 1, data);
    Is(ReadPixel(s.m, AT_BLOCK, 32, CT32, 7, 0), 0x403F3E3D, "sent over the right edge");
    s.Upload(8192, 1, CT32, 0, 2046, 4, 4, data);
    Is(ReadPixel(s.m, 8192, 1, CT32, 3, 1), 0x403F3E3D, "sent over the lower edge");
    s.Set(BITBLTBUF, AT_BLOCK | 32 << 16 | (uint64_t)TO_BLOCK << 32 | 1ull << 48), s.Set(TRXPOS, 2040), s.Set(TRXREG, 16 | 1ull << 32), s.Set(TRXDIR, 2), s.Send();
    Is(ReadPixel(s.m, TO_BLOCK, 1, CT32, 15, 0), 0x403F3E3D, "moved from over the edge");
    s.Set(TRXDIR, 1), s.Send();
    const std::vector<uint8_t> back = ReadBack(s.m);
    Check(back == data, "graphics, fetched from over the edge");
    // A transfer keeps the registers it began with
    s.Set(BITBLTBUF, (uint64_t)TO_BLOCK << 32 | 1ull << 48), s.Set(TRXPOS, 0), s.Set(TRXREG, 8 | 2ull << 32), s.Set(TRXDIR, 0), s.Send();
    s.Quad(1 | 1 << 15 | 2ull << 58, 0), s.Quad(0x1111111111111111, 0x1111111111111111), s.Send();
    s.Set(TRXREG, 2 | 1ull << 32), s.Set(BITBLTBUF, 0), s.Set(TRXPOS, 99ull << 32), s.Send();
    s.Quad(3 | 1 << 15 | 2ull << 58, 0);
    for (int n = 0; n < 3; n++)
        s.Quad(0x2222222222222222, 0x2222222222222222);
    s.Send();
    Check(ReadPixel(s.m, TO_BLOCK, 1, CT32, 3, 0) == 0x11111111 && ReadPixel(s.m, TO_BLOCK, 1, CT32, 7, 1) == 0x22222222 && s.m.moving == 3, "graphics, registers changed in the middle of a transfer");
}

// What somebody asks right after a packet, by himself or with the chip on a thread of its own.
void AskedAtOnce()
{
    for (const bool apart : {false, true})
    {
        const std::string how = apart ? ", the chip on a thread of its own" : "";
        Screen s;
        Share(s.m, apart ? 2 : 0, apart);
        s.m.pmode = 1, s.m.dispfb[0] = 1 << 9, s.m.display[0] = 63ull << 32 | 63ull << 44, s.m.smode2 = 0;
        for (const uint32_t c : {RED, GREEN, BLUE})
        {
            s.Box(c, 0, 0, 64, 64); // (so little that nobody has begun with it)
            const Picture p = Shown(s.m, 0);
            Check(p.pixels.size() == 64 * 64 && std::all_of(p.pixels.begin(), p.pixels.end(), [&](uint32_t v) { return v == (c | 0xFF000000); }), "graphics, what is shown has everything that was sent before" + how);
        }
        for (const uint64_t next : {0, 2}) // a transfer to the main processor that nobody fetched, and then another one
        {
            s.Set(BITBLTBUF, 1 << 16 | 1024ull << 32 | 1ull << 48), s.Set(TRXPOS, 0), s.Set(TRXREG, 8 | 2ull << 32), s.Set(TRXDIR, 1), s.Send();
            const bool was = s.m.hands_out;
            s.Set(TRXDIR, next), s.Send();
            Check(was && !s.m.hands_out && ReadBack(s.m).empty(), "graphics, pixels that nobody fetched are gone with the next transfer" + how);
        }
    }
}

// A few bytes can ask for millions of pixels: whoever runs the chip can say when it is enough.
void Limit()
{
    Screen s;
    s.m.limit = 100000, s.m.work = 0;
    s.Set(SCISSOR_1, 2047ull << 48 | 2047 << 16);
    for (int n = 0; n < 1000; n++)
        s.Set(PRIM, SPRITE), s.Set(XYZ2, 0), s.Set(XYZ2, 0xFFFFFFFF), s.Set(PRIM, TRIANGLE), s.Set(XYZ2, 0), s.Set(XYZ2, 0xFFFF), s.Set(XYZ2, 0xFFFF0000);
    s.Set(BITBLTBUF, 1 << 16 | 1ull << 48), s.Set(TRXREG, 2048 | 2048ull << 32);
    for (int n = 0; n < 1000; n++)
        s.Set(TRXDIR, 2);
    s.Set(TRXDIR, 1), s.Send();
    Check(ReadBack(s.m).size() == 2048 * 2048 * 4, "graphics, bytes that are waited for come even beyond the limit");
    Check(s.m.pixels < 110000 && s.m.left_out >= 2900, "graphics, a stop for drawings without end");
    s.Set(SCISSOR_1, (uint64_t)63 << 48 | 63 << 16), s.Box(RED, 0, 0, 8, 8), Check(s.Pixel(1, 1) != RED, "graphics, nothing is drawn beyond the limit");
    s.m.work = 0, s.Box(GREEN, 0, 0, 8, 8), Is(s.Pixel(1, 1), GREEN, "drawing goes on once there is time again");
    Reset(s.m), Check(s.m.limit == 100000 && s.m.work == 0, "graphics, a reset keeps the limit");
    // Somebody waits for the end: from then on nothing is drawn, also after a reset.
    static bool stopped;
    stopped = false;
    Screen t;
    t.m.stop = [](const void* user) { return *static_cast<const bool*>(user); }, t.m.stop_user = &stopped;
    t.Box(GREEN, 0, 0, 8, 8), stopped = true, t.Box(RED, 0, 0, 8, 8), Is(t.Pixel(1, 1), GREEN, "nothing is drawn once it is to stop");
    ResetRegisters(t.m), Check(t.m.stop && t.m.stop_user == &stopped, "graphics, a reset keeps the way to stop");
}

// Shapes of one colour without texture have a way of their own through the chip, and all values between corners are divided by the area in a
// fast way: both must keep to the rules.
void Quick()
{
    Screen s;
    s.Set(FRAME_1, 1 << 16 | 0xFF00FF00ull << 32), s.Box(0x44332211, 0, 0, 8, 8);
    Is(s.Pixel(1, 1), (CLEAR & 0xFF00FF00) | 0x00330011, "a box where some bits are kept");
    s.Set(FRAME_1, 1 << 16), s.Set(FBA_1, 1), s.Box(0x01332211, 8, 0, 16, 8), Is(s.Pixel(9, 1), 0x81332211, "a box whose alpha gets its upper bit");
    s.Set(FBA_1, 0), s.Set(PRIM, POINT), s.Color(RED), s.At(63, 63), s.At(63, 5), s.At(5, 63), s.At(64, 7), s.At(7, 64), s.Send();
    Check(s.Pixel(63, 63) == RED && s.Pixel(63, 5) == RED && s.Pixel(5, 63) == RED, "graphics, points in the window's last row and column");
    const auto depth = [&](uint32_t x, uint32_t y) { return ReadPixel(s.m, Screen::Z_BASE, 1, Z32, x, y); };
    s.Box(RED, 0, 0, 64, 64, 7), s.Set(TEST_1, 0), s.Box(GREEN, 0, 0, 64, 64, 9), Is(depth(3, 3), 7, "no depth is written while its test is off");
    // What is the same at all corners is the same in between, whatever the area.
    s.Set(TEST_1, 1 << 16 | 1 << 17);
    uint32_t wrong = 0;
    for (int w = 1; w <= 61; w += 3)
        for (int h = 2; h <= 62; h += 5)
        {
            s.Box(CLEAR, 0, 0, 64, 64), s.Set(PRIM, TRIANGLE | SMOOTH), s.Color(0xFFFEFDFB);
            s.At(0, 0, 0xFEDCBA98), s.At(w + 0.3125, 0, 0xFEDCBA98), s.At(0, h + 0.6875, 0xFEDCBA98), s.Send();
            for (uint32_t y = 0; y < 64; y++)
                for (uint32_t x = 0; x < 64; x++)
                    wrong += s.Pixel(x, y) != CLEAR && (s.Pixel(x, y) != 0xFFFEFDFB || depth(x, y) != 0xFEDCBA98);
        }
    Is(wrong, 0, "pixels that differ in shapes with the same colour and depth at all corners");
    // The depth between the corners, exactly: 1/64 of the way for each pixel.
    s.Set(PRIM, TRIANGLE), s.At(0, 0, 0x10000001), s.At(64, 0, 0x10000001 + 64 * 0x00012345), s.At(0, 64, 0x10000001 + 64 * 0x00000777), s.Send();
    Is(depth(10, 0), 0x10000001 + 10 * 0x00012345, "a depth between two corners"), Is(depth(10, 20), 0x10000001 + 10 * 0x00012345 + 20 * 0x00000777, "and between three");
}

// Anything may be sent. It must stay inside the memory (the sanitizer build looks).
constexpr uint64_t SUM_OF_ANYTHING = 0x95EB7FCC02B20623;
void Anything()
{
    std::mt19937_64 rng(20261223);
    Machine m;
    Reset(m);
    for (int n = 0; n < 60000; n++)
    {
        uint32_t reg = (uint32_t)rng() & 0x7F;
        uint64_t v = rng();
        if (n % 3 == 0)
            reg = XYZ2, v &= ~0xC000C000ull; // (or hardly anything would be drawn)
        if (reg == SCISSOR_1 || reg == SCISSOR_1 + 1) // a small window: only for the time it takes
            v = (v & 0x07C007C007C007C0) | 0x000F0000000F0000 | (v & 0x07C007C0) << 16 | (v & 0x07C000000000) << 16;
        if (reg == TRXREG)
            v &= 0x3F0000003F;
        Write(m, reg, v);
        if (reg == TRXDIR)
            (void)ReadBack(m);
    }
    std::vector<uint8_t> junk(1 << 16);
    for (auto& b : junk)
        b = (uint8_t)rng();
    // The same junk to one whose chip works on a thread of its own, once with an answer after every packet and once with hardly any: what the
    // program can see is the same after each.
    for (const int seldom : {1, 7})
    {
        Machine here, apart;
        Reset(here), Reset(apart), Share(apart, 2, true);
        here.limit = apart.limit = 3u << 20;
        std::mt19937_64 parts(seldom);
        const auto same = [&] {
            bool yes = here.told == apart.told && here.signal == apart.signal && here.label == apart.label && here.halted == apart.halted && here.hands_out == apart.hands_out;
            for (int n = 0; n < 3; n++)
                yes &= here.path[n].tag == apart.path[n].tag && here.path[n].registers == apart.path[n].registers && here.path[n].loops == apart.path[n].loops &&
                       here.path[n].field == apart.path[n].field && here.path[n].inside == apart.path[n].inside;
            return yes;
        };
        bool all = true;
        int marks = 0;
        for (int n = 0; n < 3000 && all; n++)
        {
            // Packets of the usual shapes with anything in them, cut anywhere; now and then a register that the program notices.
            std::vector<uint64_t> p;
            const uint64_t kind = parts() % 8 == 0 ? parts() % 4 : parts() % 3, fields = 1 + parts() % 16, loops = parts() % 12;
            p.push_back(loops | (parts() % 4 ? 1ull << 15 : 0) | (parts() % 2) << 46 | (parts() % 0x7FF) << 47 | kind << 58 | (fields & 15) << 60), p.push_back(parts());
            const uint64_t groups = kind >= 2 ? loops : kind == 1 ? (loops * fields + 1) / 2 : loops * fields;
            for (uint64_t g = 0; g < groups; g++)
            {
                constexpr uint64_t some[8] = {0x60, 0x61, 0x62, TRXDIR, TRXDIR, BITBLTBUF, TRXREG, 0x3F};
                const uint64_t to = parts() % 4 ? parts() % 0x4C : some[parts() % 8];
                p.push_back(to == TRXREG ? parts() & 0x3F0000003F : to >= SCISSOR_1 && to <= SCISSOR_1 + 1 ? 63ull << 16 | 63ull << 48 : parts()), p.push_back(to);
            }
            const uint8_t* const data = (const uint8_t*)p.data();
            const uint32_t way = (uint32_t)(parts() % 3);
            for (size_t at = 0; at < p.size() * 8 && all;)
            {
                const size_t part = std::min<size_t>(p.size() * 8 - at, 16 * (1 + parts() % 40)), used = Packet(here, way, data + at, part);
                all = Packet(apart, way, data + at, part) == used && same();
                marks += here.told != 0;
                at += used;
                if (!used || parts() % seldom == 0)
                    Answer(here, 3), Answer(apart, 3), all &= same();
                if (here.hands_out && parts() % 2)
                    all &= ReadBack(here) == ReadBack(apart);
            }
            if (parts() % 50 == 0)
                NextPicture(here), NextPicture(apart);
        }
        Finish(apart);
        Check(all && marks > 100 && here.memory == apart.memory && here.work == apart.work && here.triangles == apart.triangles && here.pixels == apart.pixels && !std::memcmp(here.reg, apart.reg, sizeof here.reg),
              "the chip on a thread of its own, " + std::to_string(marks) + " marks");
    }
    for (size_t at = 0; at < junk.size();)
        at += Packet(m, 1, &junk[at], junk.size() - at), Answer(m, 3); // (or a second SIGNAL would hold it up for ever)
    // Every kind of drawing in every kind of picture has left something here. The number is what the plain, slow way of drawing gave (each
    // pixel by itself, every register read anew): faster ways must give the same memory.
    uint64_t sum = 0xCBF29CE484222325ull;
    for (const uint8_t b : m.memory)
        sum = (sum ^ b) * 0x100000001B3ull;
    char text[17];
    std::snprintf(text, sizeof text, "%016llx", (unsigned long long)sum);
    Check(sum == SUM_OF_ANYTHING, std::string("graphics, the memory after random packets: ") + text);
    m.pmode = 3, m.dispfb[0] = rng(), m.display[0] = rng(), m.dispfb[1] = CT16 << 15 | 63 << 9, m.display[1] = 639ull << 32 | 223ull << 44;
    (void)Shown(m, 0);
    m.smode2 = 0; // (the random packets may have left anything)
    Check(Shown(m, 1).pixels.size() == 640 * 224, "graphics, the size of the picture that is shown");
    // Interlaced: with every second line of a whole picture (1), or with all lines of one that is only half as high (3).
    m.smode2 = 1, m.display[1] = 639ull << 32 | 447ull << 44;
    const size_t second = Shown(m, 1).pixels.size();
    m.smode2 = 3;
    Check(second == 640 * 448 && Shown(m, 1).pixels.size() == 640 * 224, "graphics, half pictures that are whole in memory, and ones that aren't");
    std::printf("graphics: %llu triangles and %llu pixels of random packets\n", (unsigned long long)m.triangles, (unsigned long long)m.pixels);
}
} // namespace

// A first whole picture: a turned cube with a checkered texture before a sky, near parts hiding far ones, a glass pane over it.
gs::Picture FirstPicture()
{
    constexpr uint32_t W = 320, H = 224, DEPTH = 32 * 40, TEXTURE_AT = 32 * 80;
    Screen s;
    s.Set(FRAME_1, (W / 64) << 16), s.Set(ZBUF_1, DEPTH / 32), s.Set(SCISSOR_1, (uint64_t)(H - 1) << 48 | (W - 1) << 16), s.Set(TEST_1, 1 << 16 | 1 << 17);
    s.Set(PRIM, STRIP | SMOOTH);
    s.Color(0x80602000), s.At(0, 0), s.At(W, 0), s.Color(0x80E0C090), s.At(0, H), s.At(W, H), s.Send();
    std::vector<uint8_t> checks;
    for (uint32_t n = 0; n < 256; n++)
        for (int k = 0; k < 4; k++)
            checks.push_back((n / 4 ^ n / 64) & 1 ? 0x80 : 0x30);
    s.Upload(TEXTURE_AT, 1, CT32, 0, 0, 16, 16, checks);
    s.Set(TEX0_1, TEXTURE_AT | 1ull << 14 | 4ull << 26 | 4ull << 30), s.Set(TEST_1, 1 << 16 | 2 << 17);
    const uint32_t colors[6] = {0x804040FF, 0x8040FF40, 0x80FF4040, 0x8040FFFF, 0x80FFFF40, 0x80FF40FF};
    for (uint32_t side = 0; side < 6; side++)
    {
        s.Set(PRIM, STRIP | TEXTURE | SMOOTH);
        for (uint32_t n = 0; n < 4; n++)
        {
            double p[3];
            p[side / 2] = side & 1 ? 1 : -1, p[(side / 2 + 1) % 3] = n & 1 ? 1 : -1, p[(side / 2 + 2) % 3] = n & 2 ? 1 : -1;
            const double x = p[0] * 0.8 - p[2] * 0.6, z = p[0] * 0.6 + p[2] * 0.8, y = p[1] * 0.8 - z * 0.6, far = p[1] * 0.6 + z * 0.8 + 5, q = 1 / far;
            const float tex[2] = {(float)((n & 1) * q), (float)((n >> 1) * q)};
            uint64_t st;
            std::memcpy(&st, tex, 8);
            s.Color(colors[side], (float)q), s.Set(ST, st), s.At(160 + (int)(x * q * 300 * 16) / 16.0, 112 + (int)(y * q * 300 * 16) / 16.0, (uint32_t)(q * 0x1000000));
        }
        s.Send();
    }
    s.Set(ALPHA_1, 0 | 1 << 2 | 0 << 4 | 1 << 6), s.Box(0x40FFFFFF, 170, 20, 290, 200, ~0u, BLEND);
    s.m.pmode = 1, s.m.dispfb[0] = (W / 64) << 9, s.m.display[0] = (uint64_t)(W * 2 - 1) << 32 | (uint64_t)(H - 1) << 44 | 1 << 23;
    return gs::Shown(s.m, 0);
}
// Whole rows (gs_rows.h) against pixel by pixel: random shapes with random registers, all memory and the counters must be the same.
static void TestRows()
{
    uint64_t pixels = 0;
    bool same = true, same_c = true;
    Machine a, b, c; // (c: over several threads, gs_crew.h, and with the chip on one of its own, gs_behind.h: that gets everything in packets)
    b.one_by_one = true;
    Share(c, 3, true);
    std::vector<uint64_t> packet;
    const auto send = [&] {
        if (packet.empty())
            return;
        const uint64_t tag[2] = {packet.size() / 2 | 1 << 15 | 1ull << 60, 14}; // (each group names its register itself)
        packet.insert(packet.begin(), tag, tag + 2);
        Check(Packet(c, 0, (const uint8_t*)packet.data(), packet.size() * 8) == packet.size() * 8, "all of a packet of registers is used");
        packet.clear();
    };
    constexpr uint32_t ANYWHERE = 100, NEAR = 60; // (NEAR: picture, depth and texture lie 0 to 8 pages apart, and boxes fill their pages up to the edge)
    for (uint32_t scene = 0; scene < ANYWHERE + NEAR && same; scene++)
    {
        std::mt19937_64 r(scene);
        const auto pick = [&](std::initializer_list<uint64_t> l) { return l.begin()[r() % l.size()]; };
        const auto put = [&](uint32_t reg, uint64_t v) { Write(a, reg, v), Write(b, reg, v), packet.push_back(v), packet.push_back(reg); };
        const auto real = [](float f) { uint32_t v; std::memcpy(&v, &f, 4); return (uint64_t)v; };
        Reset(a), Reset(b), Reset(c);
        a.limit = b.limit = c.limit = r() % 4 ? 1u << 24 : r() % 200000;
        for (size_t n = 0; n < MEMORY; n += 8)
        {
            const uint64_t v = r();
            std::memcpy(&a.memory[n], &v, 8);
        }
        b.memory = a.memory, std::copy(a.memory.begin(), a.memory.end(), c.memory.begin());
        put(TEXA, r()), put(FOGCOL, r()), put(PABE, r() % 8 == 0), put(COLCLAMP, r() % 4 != 0);
        const uint64_t home = r() % 512;
        for (int shape = 0; scene >= ANYWHERE && shape < 40 && same; shape++)
        {
            const uint64_t f = (home + r() % 3) & 511, y = r() % 3 * 32, w = 1 + r() % 2;
            const auto beside = [&] { return (f + r() % 17 + 504) & 511; };
            put(FRAME_1, f | w << 16 | pick({CT32, CT32, CT24, CT16, CT16S, Z32, Z24, Z16}) << 24), put(ZBUF_1, beside() | pick({0, 1, 2, 10}) << 24 | (uint64_t)(r() % 3 == 0) << 32);
            put(TEST_1, 1 << 16 | pick({1, 1, 2, 3}) << 17), put(SCISSOR_1, (w * 64 - 1) << 16 | y << 32 | (y + 32 + r() % 64) << 48), put(XYOFFSET_1, 0), put(FBA_1, 0);
            put(TEX0_1, ((beside() * 32 + (r() % 2 ? 0 : r() % 32)) & 16383) | (1 + r() % 2) << 14 | pick({CT32, CT24, CT16, CT16S, T8, T4, T8H, T4HL, T4HH, Z32, Z24, Z16, Z16S}) << 20 | (5 + r() % 3) << 26 |
                            (5 + r() % 3) << 30 | 1ull << 34 | (r() & 1) << 35 | 1ull << 61);
            put(CLAMP_1, r() % 2 ? 0 : r() % 4 | r() % 4 << 2 | r() % 128 << 4 | r() % 128 << 14 | r() % 128 << 24 | r() % 128 << 34);
            put(PRIM, SPRITE | TEXTURE | BY_UV);
            for (int k = 0; k < 3; k++)
            {
                const uint64_t u = r() % 40 * 16, v = r() % 40 * 16;
                put(RGBAQ, 0x80808080), put(UV, u | v << 16), put(XYZ2, y * 16 << 16 | r() % 3 << 32), put(UV, (u + 1024) | (v + 1024) << 16), put(XYZ2, w * 1024 | (y + 128) * 16 << 16 | r() % 3 << 32);
            }
            put(PRIM, SPRITE), put(TEST_1, 1 << 16 | 1 << 17); // plain boxes from any pixel on
            for (int k = 0; k < 2; k++)
            {
                const uint64_t x = r() % 60;
                put(RGBAQ, r() & 0xFFFFFFFF), put(XYZ2, x * 16 | (y + k * 5) * 16 << 16 | (r() & 0xFFFFFFFF) << 32), put(XYZ2, (x + 1 + r() % 60) * 16 | (y + k * 5 + 4) * 16 << 16 | (r() & 0xFFFFFFFF) << 32);
            }
            if (r() % 4 == 0)
                send(), Finish(c), same_c = same_c && a.memory == c.memory;
            same = a.memory == b.memory;
        }
        for (int shape = 0; scene < ANYWHERE && shape < 14; shape++)
        {
            if (shape % 3 == 0)
            {
                put(FRAME_1, pick({0, 0, r() % 512}) | pick({4, 10, 10, 1}) << 16 | pick({CT32, CT32, CT24, CT16, CT16S, Z32}) << 24 | pick({0, 0, 0xFF000000, r() & 0xFFFFFFFF}) << 32);
                put(ZBUF_1, pick({140, 140, r() % 512}) | pick({0, 0, 1, 2}) << 24 | (uint64_t)(r() % 4 == 0) << 32);
                put(TEST_1, (r() % 3 ? 0 : r() & 0x3FFF) | (r() % 6 ? 0 : (r() & 3) << 14) | 1 << 16 | pick({0, 1, 1, 2, 2, 2, 3}) << 17);
                put(SCISSOR_1, (uint64_t)(r() % 100) | 639ull << 16 | (uint64_t)(r() % 100) << 32 | (uint64_t)(100 + r() % 348) << 48);
                put(TEX0_1, pick({9216 + r() % 4096, 9216 + r() % 4096, r() % 4480}) | pick({1, 2, 4, 8}) << 14 | pick({CT32, CT24, CT16, CT16S, T8, T8, T4, T8H, T4HL, T4HH, Z16}) << 20 | pick({3, 5, 7, 8, 11}) << 26 |
                                pick({3, 5, 7, 8, 11}) << 30 | (r() & 1) << 34 | (r() & 3) << 35 | (r() % 16384) << 37 | pick({CT32, CT32, CT16, CT16S}) << 51 | (r() % 3 ? 0 : r() % 32) << 56 | 1ull << 61);
                put(CLAMP_1, r() % 2 ? 0 : r()), put(TEXA, r()), put(ALPHA_1, r() % 2 ? 0x44 | (r() & 0xFF) << 32 : r()), put(FBA_1, r() % 8 == 0);
            }
            if (r() % 4 == 0)
                put(TEXA, r());
            if (r() % 3 == 0) // a picture comes in, in parts of any size
            {
                put(BITBLTBUF, pick({0, r() % 16384, (r() % 512) * 32}) << 32 | pick({1, 2, 10}) << 48 | pick({CT32, CT24, CT16, CT16S, T8, T4, T8H, Z32, Z16, Z16S}) << 56);
                put(TRXPOS, (r() % 2 ? r() % 2048 : r() % 64) << 32 | (r() % 2 ? r() % 2048 : r() % 64) << 48), put(TRXREG, (1 + r() % 200) | (1 + r() % 30) << 32), put(TRXDIR, 0);
                for (uint64_t left = r() % 1500; left;)
                {
                    const uint64_t some = std::min<uint64_t>(left, 1 + r() % 40);
                    std::vector<uint8_t> data((some + 1) * 16);
                    for (uint8_t& v : data)
                        v = (uint8_t)r();
                    const uint64_t tag[2] = {some | 1 << 15 | 2ull << 58, 0};
                    std::memcpy(data.data(), tag, 16);
                    const size_t cut = r() % 2 ? data.size() : 16 * (1 + r() % (some + 1)); // (a packet may come in two halves)
                    send();
                    for (Machine* m : {&a, &b, &c})
                        Check(Packet(*m, 2, data.data(), cut) == cut && Packet(*m, 2, data.data() + cut, data.size() - cut) == data.size() - cut, "all of a packet is used");
                    left -= some;
                }
            }
            const uint64_t kind = pick({TRIANGLE, TRIANGLE, STRIP, FAN, SPRITE, SPRITE, LINE});
            put(PRIM, kind | (r() & 1) << 3 | (r() & 1) << 4 | (uint64_t)(r() % 4 == 0) << 5 | (uint64_t)(r() % 3 == 0) << 6 | (r() & 1) << 8);
            const uint64_t size = pick({60, 700, 5000, 12000, 65535}), x0 = r() % 9000, y0 = r() % 6000, z = r() & 0xFFFFFFFF;
            const bool one_z = r() & 1, whole = r() & 1; // (whole pixels: edges go through their corners)
            const uint64_t keep = whole ? 0xFFF0 : 0xFFFF;
            for (int n = 0; n < 5; n++)
            {
                put(RGBAQ, (r() & 0xFFFFFFFF) | real(r() % 30 ? 0.1f + (float)(r() % 1000) / 300 : 0) << 32), put(ST, real((float)(r() % 3000) / 1000 - 1) | real((float)(r() % 3000) / 1000 - 1) << 32);
                put(UV, (r() & 0x3FFF) | (r() & 0x3FFF) << 16), put(FOG, r());
                put(XYZ2, (std::min<uint64_t>(x0 + r() % size, 65535) & keep) | (std::min<uint64_t>(y0 + r() % size, 65535) & keep) << 16 | (one_z ? z : r() & 0xFFFFFFFF) << 32);
            }
        }
        same = a.memory == b.memory && a.pixels == b.pixels && a.work == b.work && a.left_out == b.left_out && a.moving == b.moving && a.at_x == b.at_x && a.at_y == b.at_y;
        send(), Finish(c);
        same_c = same_c && a.memory == c.memory && a.pixels == c.pixels && a.work == c.work && a.left_out == c.left_out && a.moving == c.moving && a.at_x == c.at_x && a.at_y == c.at_y;
        Check(same_c, "several threads draw the same, scene " + std::to_string(scene));
        same_c = true;
        Check(same, "rows and single pixels draw the same, scene " + std::to_string(scene));
        pixels += a.pixels;
    }
    std::printf("graphics: %llu pixels drawn by rows and one by one\n", (unsigned long long)pixels);
    // A box that takes its texture from what it draws, one pixel to the left: the first pixel runs through the row. And a table whose colours change
    // with TEXA alone, between two boxes.
    for (Machine* m : {&a, &b})
    {
        Reset(*m);
        for (uint32_t n = 0; n < 256 * 4; n++)
            WritePixel(*m, 0, 4, CT32, n % 256, n / 256, n * 0x01020305u), WritePixel(*m, 9216, 4, T8, n % 256, n / 256, n), WritePixel(*m, 9472, 1, CT16, n % 64, n / 64, n * 77);
        const auto box = [&](uint64_t more, uint32_t y, uint32_t u) {
            Write(*m, PRIM, SPRITE | TEXTURE | BY_UV | more);
            Write(*m, UV, u * 16 | (y & 3) * 16 << 16), Write(*m, XYZ2, 1 * 16 | y * 16 << 16);
            Write(*m, UV, (u + 200) * 16 | ((y & 3) + 1) * 16 << 16), Write(*m, XYZ2, 201 * 16 | (y + 1) * 16 << 16);
        };
        Write(*m, FRAME_1, 4 << 16), Write(*m, TEST_1, 1 << 17), Write(*m, SCISSOR_1, 255ull << 16 | 255ull << 48);
        Write(*m, TEX0_1, 4 << 14 | 8ull << 26 | 8ull << 30 | 1ull << 34 | 1ull << 35), box(0, 2, 0);
        Write(*m, TEX0_1, 9216 | 4 << 14 | (uint64_t)T8 << 20 | 8ull << 26 | 8ull << 30 | 1ull << 34 | 1ull << 35 | 9472ull << 37 | (uint64_t)CT16 << 51 | 1ull << 61);
        Write(*m, TEXA, 0x40ull << 32 | 0x20), box(0, 40, 0);
        Write(*m, TEXA, 0x7Full << 32 | 0x11), box(0, 41, 0);
    }
    Check(a.memory == b.memory && ReadPixel(a, 0, 4, CT32, 200, 2) == ReadPixel(a, 0, 4, CT32, 0, 2), "a box that reads what it draws");
    const uint32_t before = ReadPixel(a, 0, 4, CT32, 5, 40) >> 24, after = ReadPixel(a, 0, 4, CT32, 5, 41) >> 24;
    Check((before == 0x20 || before == 0x40) && after == (before == 0x20 ? 0x11u : 0x7Fu), "the table's colours follow TEXA");
    // A shape of which no pixel can pass takes its time all the same.
    for (const bool box : {false, true})
    {
        int64_t took[2];
        for (const uint32_t passes : {0u, 1u})
        {
            Screen s;
            const uint64_t work = s.m.work, drawn = s.m.pixels;
            s.Set(TEST_1, 1 << 16 | passes << 17);
            if (box)
                s.Box(RED, 0, 0, 64, 64);
            else
                s.Set(PRIM, TRIANGLE), s.Color(RED), s.At(0, 0), s.At(64, 0), s.At(0, 64), s.Send();
            took[passes] = (int64_t)(s.m.work - work);
            Check((s.m.pixels > drawn) == (passes == 1), "a shape that passes, or doesn't");
        }
        Check(took[0] == took[1] && took[0] >= 64 * 64, std::string(box ? "a box" : "a triangle") + " that never passes costs its time: " + std::to_string(took[0]) + ", " + std::to_string(took[1]));
    }
    // A picture that is shown with a width of nothing: one unit wide, four of them make a pixel
    Reset(a);
    a.pmode = 1, a.dispfb[0] = 10 << 9, a.display[0] = 3ull << 23 | 99ull << 44;
    const Picture none = Shown(a, 0);
    Check(!none.width && none.height == 100 && none.pixels.empty(), "a picture without a width");
    // A picture that is shown from the middle of its memory, over the right edge back to the left
    Reset(a);
    for (uint32_t x = 0; x < 2048; x++)
        WritePixel(a, 0, 32, CT32, x, 5, x), WritePixel(a, 0, 32, CT32, x, 6, x + 5000);
    a.pmode = 1, a.dispfb[0] = 32 << 9 | (uint64_t)1900 << 32 | 5ull << 43, a.display[0] = (uint64_t)299 << 32 | 1ull << 44;
    const Picture p = Shown(a, 0);
    bool right = p.width == 300 && p.height == 2;
    for (uint32_t n = 0; right && n < 600; n++)
        right = p.pixels[n] == (0xFF000000 | (((1900 + n % 300) & 2047) + n / 300 * 5000));
    Check(right, "a picture that goes round the edge");
}
// A shape waits to be drawn (gs_crew.h), and a transfer comes to memory it has to do with: its picture, its depth or its texture. The shape has to be drawn
// first. Every time the memory must be what it is without threads.
static void TestWaiting()
{
    Machine plain, crew;
    Share(crew, 3);
    constexpr uint64_t PICTURE = 0, DEPTH = 64, TEXELS = 128; // pages; each is two pages wide
    int tried = 0;
    const auto run = [&](const char* what, uint64_t to, uint32_t format, uint32_t left, uint32_t top, uint32_t x, uint32_t y, bool between, bool waits) {
        for (Machine* m : {&plain, &crew})
        {
            Reset(*m);
            const auto put = [&](uint32_t reg, uint64_t v) { Write(*m, reg, v); };
            const auto box = [&](uint32_t colour) {
                put(PRIM, SPRITE | TEXTURE | BY_UV), put(RGBAQ, colour), put(UV, 0), put(XYZ2, left * 16 | top * 16 << 16 | 0x1234ull << 32);
                put(UV, 32 * 16 | 32 * 16 << 16), put(XYZ2, (left + 32) * 16 | (top + 16) * 16 << 16 | 0x1234ull << 32);
            };
            for (uint32_t n = 0; n < 128 * 64; n++)
                WritePixel(*m, TEXELS * 32, 2, CT32, n % 128, n / 128, n * 0x01010101u | 0x80000000);
            put(FRAME_1, PICTURE | 2 << 16), put(ZBUF_1, DEPTH), put(TEST_1, 1 << 16 | 1 << 17), put(SCISSOR_1, 127ull << 16 | 127ull << 48);
            put(TEX0_1, TEXELS * 32 | 2 << 14 | 7ull << 26 | 6ull << 30 | 1ull << 34 | 1ull << 35);
            // 32 x 16 pixels come in, in two halves; with `between` the shape comes between them, when the first half was free to go.
            put(BITBLTBUF, (to * 32) << 32 | 2ull << 48 | (uint64_t)format << 56), put(TRXPOS, (uint64_t)x << 32 | (uint64_t)y << 48), put(TRXREG, 32 | 16ull << 32);
            if (!between)
                box(0x80808080);
            put(TRXDIR, 0);
            for (int half = 0; half < 2; half++)
            {
                uint64_t packet[2 + 128] = {64 | 1 << 15 | 2ull << 58, 0};
                std::fill(packet + 2, packet + 130, 0x5555555500000000ull * (half + 1) | 0x77);
                Check(Packet(*m, 2, (const uint8_t*)packet, sizeof packet) == sizeof packet, "all of a transfer is used");
                if (between && !half)
                    box(0x80808080);
            }
            Finish(*m);
        }
        const std::string which = std::string(what) + " at " + std::to_string(x) + ", " + std::to_string(y) + (between ? ", the shape between two halves" : "");
        Check(plain.memory == crew.memory, "a transfer to " + which + " waits for the shape");
        // (and is the case one at all: does the order matter here?)
        uint32_t still = 0;
        for (uint32_t n = 0; n < 32 * 16; n++)
            still += ReadPixel(plain, (uint32_t)to * 32, 2, format, x + n % 32, y + n / 32) == 0x77;
        Check((still > 0) == waits, "what the transfer brought, " + which + ": " + std::to_string(still)), tried++;
    };
    for (const bool between : {false, true})
        for (const uint32_t left : {8u, 80u}) // in the first and the second page of a row, and in the second row of pages
            for (const uint32_t top : {4u, 40u})
            {
                run("its picture", PICTURE, CT32, left, top, left, top, between, true);
                run("its depth", DEPTH, Z32, left, top, left, top, between, true);
                run("its texture", TEXELS, CT32, left, top, 0, 0, between, true);
            }
    std::printf("graphics: %d transfers to where a shape waits\n", tried);
}
void TestGraphics()
{
    TestRows();
    TestWaiting();
    Memory();
    Shapes();
    PixelTests();
    Textures();
    Transfers();
    PixelRules();
    TextureRules();
    TransferRules();
    AskedAtOnce();
    Limit();
    Quick();
    Anything();
    const gs::Picture p = FirstPicture();
    uint32_t sum = 0;
    for (const uint32_t v : p.pixels)
        sum = sum * 31 + v;
    std::printf("graphics: the first picture, %u x %u, sum %08x\n", p.width, p.height, sum);
    Check(p.width == 320 && p.height == 224 && p.pixels[100 * p.width + 10] != p.pixels[100 * p.width + 160], "graphics, the first picture is empty");
}
