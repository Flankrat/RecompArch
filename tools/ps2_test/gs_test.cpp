// SPDX-License-Identifier: GPL-3.0-or-later
//
// The graphics chip (runtime/ps2/gs.h) on packets put together here: where pixels lie in its memory, what
// each test and mixing step does to a pixel, and first whole pictures. The expected values follow from the rules; the numbers
// of the memory's layout are single entries of PCSX2's tables (pcsx2/GS/GSTables.cpp, GPL-3.0+).
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "ps2/gs.h"

void Check(bool ok, const std::string& what);

namespace
{
using namespace gs;
enum Kind : uint64_t { POINT, LINE, STRIP_LINE, TRIANGLE, STRIP, FAN, SPRITE, SMOOTH = 8, TEXTURE = 16, FOGGED = 32, BLEND = 64, BY_UV = 256, CONTEXT_2 = 512 };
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
        Check(same && s.m.table[four ? 48 + 5 : 5] == 0x8007FA05, std::string("graphics, a texture of ") + (four ? "16" : "256") + " colours");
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

// Anything may be sent. It must stay inside the memory (the sanitizer build looks).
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
    for (size_t at = 0; at < junk.size();)
        at += Packet(m, 1, &junk[at], junk.size() - at), Answer(m, 3); // (or a second SIGNAL would hold it up for ever)
    m.pmode = 3, m.dispfb[0] = rng(), m.display[0] = rng(), m.dispfb[1] = CT16 << 15 | 63 << 9, m.display[1] = 639ull << 32 | 223ull << 44;
    (void)Shown(m, 0);
    Check(Shown(m, 1).pixels.size() == 640 * 224, "graphics, the size of the picture that is shown");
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
void TestGraphics()
{
    Memory();
    Shapes();
    PixelTests();
    Textures();
    Transfers();
    Anything();
    const gs::Picture p = FirstPicture();
    uint32_t sum = 0;
    for (const uint32_t v : p.pixels)
        sum = sum * 31 + v;
    std::printf("graphics: the first picture, %u x %u, sum %08x\n", p.width, p.height, sum);
    Check(p.width == 320 && p.height == 224 && p.pixels[100 * p.width + 10] != p.pixels[100 * p.width + 160], "graphics, the first picture is empty");
}
