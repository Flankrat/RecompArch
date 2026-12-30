// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Modified for RecompArch: see gs.h.
#include "gs.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace gs
{
static void Settle(Machine& m);                                // everything the crew has is drawn
static void Set(Machine& m, uint32_t number, uint64_t value);  // `Write`, for whoever does the chip's work just now
static size_t Take(Machine& m, Path& p, const uint8_t* data, size_t size); // `Packet`, the same
namespace
{
constexpr uint32_t Bits(uint64_t v, uint32_t at, uint32_t count) { return (uint32_t)(v >> at & ((1ull << count) - 1)); }

// --- where a pixel lies ---
// The memory is cut into pages of 8 KB, a page into 32 blocks, a block into 4 columns; in each the neighbours in the
// picture are kept together, so that what is drawn at once is read at once. All of it is an order of the bits of x and y.
struct Layout
{
    uint32_t bits;               // that a pixel takes
    uint32_t page_x, page_y;     // size of a page and a block, as shifts
    uint32_t block_x, block_y;
};
Layout LayoutOf(uint32_t format)
{
    switch (format)
    {
    case CT16: case CT16S: case Z16: case Z16S: return {16, 6, 6, 4, 3};
    case T8: return {8, 7, 6, 4, 4};
    case T4: return {4, 7, 7, 5, 4};
    default: return {32, 6, 5, 3, 3};
    }
}
uint32_t Block(uint32_t format, uint32_t x, uint32_t y)
{
    switch (format)
    {
    case CT16: case Z16: case T4: return (y & 1) | (x & 1) << 1 | (y & 2) << 1 | (x & 2) << 2 | (y & 4) << 2;
    case CT16S: case Z16S: return (y & 1) | (x & 1) << 1 | (y & 4) | (y & 2) << 2 | (x & 2) << 3;
    default: return (x & 1) | (y & 1) << 1 | (x & 2) << 1 | (y & 2) << 2 | (x & 4) << 2;
    }
}
uint32_t InBlock(uint32_t bits, uint32_t x, uint32_t y) // counted in pixels
{
    const uint32_t turned = ((y >> 1 ^ y >> 2) & 1) << 2; // (T8 and T4: the halves of a column change places)
    switch (bits)
    {
    case 16: return (x & 8) >> 3 | (x & 1) << 1 | (y & 1) << 2 | (x & 2) << 2 | (x & 4) << 2 | (y & 6) << 4;
    case 8: return (y & 2) >> 1 | (x & 8) >> 2 | (x & 1) << 2 | (y & 1) << 3 | (x & 2) << 3 | ((x ^ turned) & 4) << 3 | (y & 12) << 4;
    case 4:
        return (y & 2) >> 1 | (x & 8) >> 2 | (x & 16) >> 2 | (x & 1) << 3 | (y & 1) << 4 | (x & 2) << 4 | ((x ^ turned) & 4) << 4 | (y & 12) << 5;
    default: return (x & 1) | (y & 1) << 1 | (x & 6) << 1 | (y & 6) << 3;
    }
}
struct Place
{
    uint32_t byte, shift, mask; // the pixel's bits in the 32-bit word there
};
Place WorkOutPlace(uint32_t base, uint32_t width, uint32_t format, uint32_t x, uint32_t y)
{
    const Layout l = LayoutOf(format);
    const uint32_t pages = width >> (l.page_x - 6); // of a row (0: all rows of pages fall on the first one)
    const uint32_t page = (y >> l.page_y) * pages + (x >> l.page_x);
    const uint32_t in_page = Block(format, x >> l.block_x & ((1u << (l.page_x - l.block_x)) - 1), y >> l.block_y & ((1u << (l.page_y - l.block_y)) - 1));
    const uint32_t block = (base + page * 32 + in_page) ^ (format >= Z32 ? 0x18 : 0); // (depth: two bits of the sum are turned round)
    const uint32_t pixel = InBlock(l.bits, x & ((1u << l.block_x) - 1), y & ((1u << l.block_y) - 1));
    const uint32_t bit = pixel * l.bits, byte = (block * 256 + bit / 32 * 4) & (MEMORY - 1);
    switch (format)
    {
    case CT24: case Z24: return {byte, 0, 0xFFFFFF};
    case T8H: return {byte, 24, 0xFF};
    case T4HL: return {byte, 24, 0xF};
    case T4HH: return {byte, 28, 0xF};
    default: return {byte, bit & 31, l.bits == 32 ? ~0u : (1u << l.bits) - 1};
    }
}
// Every pixel that is drawn, sent or shown asks for its place, so where a page's pixels lie is worked out once for each kind of page.
struct Pages
{
    struct Kind
    {
        uint32_t page_x, page_y;  // its size, as shifts
        std::vector<uint16_t> at; // by row, then column: the pixel's first bit, counted from the page's
    } kind[7];
    struct { const Kind* kind; uint32_t shift, mask; } format[64] = {};
    Pages()
    {
        static constexpr uint8_t SAME[7][6] = {{CT32, CT24, T8H, T4HL, T4HH, CT32}, {CT16, CT16, CT16, CT16, CT16, CT16}, {CT16S, CT16S, CT16S, CT16S, CT16S, CT16S},
                                               {T8, T8, T8, T8, T8, T8}, {T4, T4, T4, T4, T4, T4}, {Z32, Z24, Z32, Z32, Z32, Z32}, {Z16, Z16, Z16, Z16, Z16, Z16}};
        // (Z16S isn't in the list: it is rare, and worked out each time)
        for (uint32_t n = 0; n < 7; n++)
        {
            Kind& k = kind[n];
            const Layout l = LayoutOf(SAME[n][0]);
            k.page_x = l.page_x, k.page_y = l.page_y;
            for (uint32_t y = 0; y < 1u << l.page_y; y++)
                for (uint32_t x = 0; x < 1u << l.page_x; x++)
                {
                    const Place p = WorkOutPlace(0, 64, SAME[n][0], x, y);
                    k.at.push_back((uint16_t)(p.byte * 8 + p.shift));
                }
            for (const uint8_t f : SAME[n])
            {
                const Place p = WorkOutPlace(0, 64, f, 0, 0);
                format[f] = {&k, f == SAME[n][0] ? 0 : p.shift, p.mask};
            }
        }
    }
} const PAGES;
Place PlaceOf(uint32_t base, uint32_t width, uint32_t format, uint32_t x, uint32_t y)
{
    const auto& f = PAGES.format[format & 63];
    if (!f.kind || (format >= Z32 && (base & 31))) // (depth turns bits of the sum with `base`: only a whole page's base leaves the rest alone)
        return WorkOutPlace(base, width, format, x, y);
    const Pages::Kind& k = *f.kind;
    const uint32_t page = (y >> k.page_y) * (width >> (k.page_x - 6)) + (x >> k.page_x);
    const uint32_t bit = k.at[(y & ((1u << k.page_y) - 1)) << k.page_x | (x & ((1u << k.page_x) - 1))];
    return {((base + page * 32) * 256 + (bit >> 5) * 4) & (MEMORY - 1), (bit & 31) + f.shift, f.mask};
}
inline uint32_t Get(const Machine& m, const Place& p)
{
    uint32_t v;
    std::memcpy(&v, &m.memory[p.byte], 4);
    return v >> p.shift & p.mask;
}
inline void Put(Machine& m, const Place& p, uint32_t v)
{
    uint32_t old;
    std::memcpy(&old, &m.memory[p.byte], 4);
    old = (old & ~(p.mask << p.shift)) | (v & p.mask) << p.shift;
    std::memcpy(&m.memory[p.byte], &old, 4);
}
uint32_t BitsSent(uint32_t format) // of a pixel in a transfer
{
    switch (format)
    {
    case CT24: case Z24: return 24;
    case CT16: case CT16S: case Z16: case Z16S: return 16;
    case T8: case T8H: return 8;
    case T4: case T4HL: case T4HH: return 4;
    default: return 32;
    }
}
bool Known(uint32_t format)
{
    switch (format)
    {
    case CT32: case CT24: case CT16: case CT16S: case T8: case T4: case T8H: case T4HL: case T4HH: case Z32: case Z24: case Z16: case Z16S: return true;
    default: return false;
    }
}

// --- colours: always 8 bits each, 0xAABBGGRR ---
uint32_t From16(uint32_t v) { return (v & 0x1F) << 3 | (v & 0x3E0) << 6 | (v & 0x7C00) << 9; }
uint32_t To16(uint32_t c) { return (c >> 3 & 0x1F) | (c >> 6 & 0x3E0) | (c >> 9 & 0x7C00) | (c >> 16 & 0x8000); }
uint32_t ColorsOf(uint32_t format) { return format >= Z32 ? format & 15 : format; } // a depth format holds the same colours as the one without Z
uint32_t FromTexture(uint64_t texa, uint32_t v, uint32_t format) // the alpha that isn't stored comes from TEXA
{
    format = ColorsOf(format);
    const bool black_is_clear = texa >> 15 & 1;
    if (format == CT24)
        return (v & 0xFFFFFF) | (black_is_clear && !(v & 0xFFFFFF) ? 0 : Bits(texa, 0, 8)) << 24;
    if (format == CT16 || format == CT16S)
        return From16(v) | (v & 0x8000 ? Bits(texa, 32, 8) : black_is_clear && !(v & 0x7FFF) ? 0 : Bits(texa, 0, 8)) << 24;
    return v;
}

// The colour table has 512 places of 16 bits. A colour of 16 bits takes one; one of 32 bits takes two, the upper half 256
// places behind the lower one. CSA, in steps of 16, says where a table begins, so that several fit (PCSX2's GSClut.cpp).
bool ByTable(uint32_t format) { return (format & 7) == 3 || (format & 7) == 4; }
bool Whole(uint32_t colors) { return colors == CT32 || colors == CT24; } // (a table of 24 bits is one of 32: nothing is cut off)
void BeforeRead(Machine& m, uint32_t from, uint32_t pages); // what waits to be drawn there is drawn
void LoadTable(Machine& m, uint64_t tex0)
{
    const uint32_t base = Bits(tex0, 37, 14), format = Bits(tex0, 51, 4), load = Bits(tex0, 61, 3), texture = Bits(tex0, 20, 6);
    // Without a table to use, the order to load one is ignored, and which one was loaded last isn't touched either.
    if (!ByTable(texture) || !load || load > 5 || (load >= 4 && m.table_base[load & 1] == base))
        return;
    if (load >= 2)
        m.table_base[load & 1] = base;
    const bool whole = Whole(format), row = tex0 >> 55 & 1; // row: the colours lie side by side, at the place in TEXCLUT
    if (!whole && format != CT16 && format != CT16S)
        return;
    BeforeRead(m, base / 32, row ? 512 : 2);
    m.table_changes++;
    const uint32_t count = (texture & 7) == 3 ? 256 : 16, first = Bits(tex0, 56, whole ? 4 : 5) * 16;
    for (uint32_t n = 0; n < count; n++)
    {
        uint32_t x = (n & 7) | (count == 256 ? n >> 1 & 8 : 0), y = count == 256 ? (n >> 5) * 2 + (n >> 3 & 1) : n >> 3, width = 1;
        if (row)
            width = Bits(m.reg[TEXCLUT], 0, 6), x = Bits(m.reg[TEXCLUT], 6, 6) * 16 + n, y = Bits(m.reg[TEXCLUT], 12, 10);
        const uint32_t v = ReadPixel(m, base, width, whole ? (uint32_t)CT32 : format, x, y);
        // 256 whole colours fill the table: when they are to begin later, the first ones are left out, the others stay where they are.
        const uint32_t at = whole && count == 256 && !row ? n : first + n;
        if (!whole)
            m.table[at & 511] = (uint16_t)v;
        else if (at >= first && at < 256)
            m.table[at] = (uint16_t)v, m.table[at + 256] = (uint16_t)(v >> 16);
    }
}

// --- textures ---
int32_t Wrap(int32_t v, uint32_t mode, uint32_t size, uint32_t low, uint32_t high)
{
    switch (mode)
    {
    case 0: return v & (int32_t)(size - 1);
    case 1: return std::clamp(v, 0, (int32_t)size - 1);
    case 2: return std::max(std::min(v, (int32_t)high), (int32_t)low);
    default: return (v & (int32_t)low) | (int32_t)high;
    }
}
uint32_t Size(uint32_t power) { return power > 10 ? 1 : 1u << power; } // (more than 1,024 isn't there: PCSX2 takes 1)
uint32_t TableColor(const Machine& m, uint32_t first, uint32_t colors, uint32_t p) // the table begins at `first`; p is what the texture holds
{
    if (!Whole(colors))
        return FromTexture(m.reg[TEXA], m.table[(first + p) & 511], colors);
    const uint32_t at = std::min((first & 0xF0) + (p & 0xF0), 240u) + (p & 15); // (the last 16 again and again, not the first ones)
    return m.table[at] | (uint32_t)m.table[at + 256] << 16;
}
uint32_t Texel(const Machine& m, uint32_t context, int32_t u, int32_t v)
{
    const uint64_t t = m.reg[TEX0_1 + context], c = m.reg[CLAMP_1 + context];
    const uint32_t format = Bits(t, 20, 6);
    u = Wrap(u, Bits(c, 0, 2), Size(Bits(t, 26, 4)), Bits(c, 4, 10), Bits(c, 14, 10));
    v = Wrap(v, Bits(c, 2, 2), Size(Bits(t, 30, 4)), Bits(c, 24, 10), Bits(c, 34, 10));
    const uint32_t p = ReadPixel(m, Bits(t, 0, 14), Bits(t, 14, 6), format, (uint32_t)u, (uint32_t)v);
    if (!ByTable(format))
        return FromTexture(m.reg[TEXA], p, format);
    return TableColor(m, Bits(t, 56, 5) * 16, Bits(t, 51, 4), p);
}

// --- one pixel through all the tests into the memory ---
struct Attributes // of the primitive, with the registers of its context taken apart once for all its pixels
{
    bool smooth, texture, fog, blend, by_uv;
    uint32_t context;
    int32_t left, right, top, bottom; // the last pixels inside
    uint32_t format, base, width, colors, keep;
    bool half, no_alpha;
    uint32_t pass, ref, fail; // the test of the alpha; pass 1: every one
    bool there, there_wanted; // the test of the alpha that is there
    uint32_t zbase, zformat, zmost, ztest; // ztest: 0 nothing passes, 1 everything, 2 as near or nearer, 3 nearer
    bool zwrite;
    bool plain; // nothing but a colour into a picture of 32 bits, and depth: what clears a picture and most shapes without texture
    bool z() const { return zwrite || ztest >= 2; }
    bool pass_any() const { return pass || fail; }
};
Attributes AttributesOf(const Machine& m)
{
    const uint64_t p = (m.reg[PRMODECONT] & 1) ? m.reg[PRIM] : m.reg[PRMODE];
    Attributes a{(p & 8) != 0, (p & 16) != 0, (p & 32) != 0, (p & 64) != 0, (p & 256) != 0, Bits(p, 9, 1)};
    const uint32_t k = a.context;
    const uint64_t scissor = m.reg[SCISSOR_1 + k], test = m.reg[TEST_1 + k], frame = m.reg[FRAME_1 + k], zbuf = m.reg[ZBUF_1 + k];
    a.left = (int32_t)Bits(scissor, 0, 11), a.right = (int32_t)Bits(scissor, 16, 11);
    a.top = (int32_t)Bits(scissor, 32, 11), a.bottom = (int32_t)Bits(scissor, 48, 11);
    a.format = Bits(frame, 24, 6), a.base = Bits(frame, 0, 9) * 32, a.width = Bits(frame, 16, 6), a.keep = Bits(frame, 32, 32);
    a.colors = ColorsOf(a.format), a.half = a.colors == CT16 || a.colors == CT16S, a.no_alpha = a.colors == CT24;
    a.pass = test & 1 ? Bits(test, 1, 3) : 1, a.ref = Bits(test, 4, 8), a.fail = Bits(test, 12, 2);
    a.there = test >> 14 & 1, a.there_wanted = test >> 15 & 1;
    a.zformat = 0x30 | Bits(zbuf, 24, 4), a.zbase = Bits(zbuf, 0, 9) * 32;
    a.zmost = a.zformat == Z32 ? ~0u : a.zformat == Z24 ? 0xFFFFFF : 0xFFFF;
    const bool depth = test >> 16 & 1; // (without the test there is no writing either)
    a.ztest = depth ? Bits(test, 17, 2) : 1, a.zwrite = depth && !(zbuf >> 32 & 1);
    a.plain = !a.texture && !a.fog && !a.blend && a.pass == 1 && !a.there && !(m.reg[FBA_1 + k] & 1) && a.format == CT32 && !a.keep;
    return a;
}
struct Fragment
{
    int32_t rgba[4], fog, u, v; // (u, v: the texel). Fog, texel, s, t, q and depth are only there when the primitive uses them
    uint32_t z;
    double s, t, q; // only what they are to each other counts
};
inline bool Near(const Machine& m, const Attributes& a, const Place& at, uint32_t z) // does it pass the test of the depth?
{
    if (a.ztest < 2)
        return a.ztest;
    const uint32_t old = Get(m, at);
    return a.ztest == 2 ? z >= old : z > old;
}
inline void Plain(Machine& m, const Attributes& a, int32_t x, int32_t y, uint32_t z, uint32_t color) // see Attributes::plain
{
    if (a.z())
    {
        const Place at = PlaceOf(a.zbase, a.width, a.zformat, (uint32_t)x, (uint32_t)y);
        if (!Near(m, a, at, z))
            return;
        if (a.zwrite)
            Put(m, at, z);
    }
    m.pixels++;
    std::memcpy(&m.memory[PlaceOf(a.base, a.width, CT32, (uint32_t)x, (uint32_t)y).byte], &color, 4);
}
uint32_t Word(const int32_t* c) { return (uint32_t)c[0] | (uint32_t)c[1] << 8 | (uint32_t)c[2] << 16 | (uint32_t)c[3] << 24; }
void Draw(Machine& m, const Attributes& a, int32_t x, int32_t y, const Fragment& f)
{
    if (x < a.left || x > a.right || y < a.top || y > a.bottom)
        return;
    const uint32_t z = std::min(f.z, a.zmost);
    if (!a.ztest)
        return;
    if (a.plain)
        return Plain(m, a, x, y, z, Word(f.rgba));
    const uint32_t k = a.context, colors = a.colors;
    if (a.there && a.no_alpha) // The test of an alpha that isn't there: nothing passes. Tried on a console by PCSX2's
        return;                // team (GSRendererSW.cpp, "When the format is 24bit").
    int32_t c[4] = {f.rgba[0], f.rgba[1], f.rgba[2], f.rgba[3]};
    if (a.texture)
    {
        const uint64_t t = m.reg[TEX0_1 + k];
        const auto place = [&](double d, uint32_t power) {
            const double texel = f.q != 0 ? d * (double)(1u << power) / f.q : 0;
            return texel == texel ? (int32_t)std::floor(std::clamp(texel, -2147483648.0, 2147483647.0)) : 0;
        };
        const int32_t u = a.by_uv ? f.u : place(f.s, Bits(t, 26, 4)), v = a.by_uv ? f.v : place(f.t, Bits(t, 30, 4));
        const uint32_t texel = Texel(m, k, u, v), how = Bits(t, 35, 2);
        const bool with_alpha = t >> 34 & 1;
        const int32_t own = c[3], ta = (int32_t)(texel >> 24);
        for (int n = 0; n < 3; n++)
        {
            const int32_t tc = (int32_t)(texel >> (8 * n) & 0xFF), mixed = std::min(tc * c[n] >> 7, 255);
            c[n] = how == 0 ? mixed : how == 1 ? tc : std::min(mixed + own, 255);
        }
        if (with_alpha) // modulate, decal, highlight, highlight 2
            c[3] = how == 0 ? std::min(ta * own >> 7, 255) : how == 2 ? std::min(ta + own, 255) : ta;
    }
    if (a.fog)
        for (int n = 0; n < 3; n++)
            c[n] = (c[n] * f.fog + (int32_t)Bits(m.reg[FOGCOL], (uint32_t)n * 8, 8) * (256 - f.fog)) >> 8;

    bool color = true, alpha = true, depth = a.zwrite;
    if (a.pass != 1)
    {
        const int32_t ref = (int32_t)a.ref;
        const bool pass[8] = {false, true, c[3] < ref, c[3] <= ref, c[3] == ref, c[3] >= ref, c[3] > ref, c[3] != ref};
        if (!pass[a.pass])
            switch (a.fail) // what still gets through
            {
            case 0: return;
            case 1: depth = false; break;
            case 2: color = alpha = false; break;
            default: // the colour without the alpha; that only a picture of 32 bits can do, the others write both (GSRegs.h, GetAFAIL)
                depth = false, alpha = colors != CT32;
            }
    }
    const Place at = PlaceOf(a.base, a.width, a.format, (uint32_t)x, (uint32_t)y);
    const uint32_t stored = Get(m, at);
    const uint32_t there = a.half ? From16(stored) | (stored & 0x8000) << 16 : a.no_alpha ? stored | 0x80000000 : stored;
    if (a.there && (there >> 31) != (uint32_t)a.there_wanted)
        return;
    if (a.z())
    {
        const Place zat = PlaceOf(a.zbase, a.width, a.zformat, (uint32_t)x, (uint32_t)y);
        if (!Near(m, a, zat, z))
            return;
        if (depth)
            Put(m, zat, z);
    }
    m.pixels++;
    if (!color)
        return;

    if (a.blend && (!(m.reg[PABE] & 1) || c[3] >= 128))
    {
        // (A - B) * C + D, each picked from: the new colour, the one that is there, 0
        const uint64_t how = m.reg[ALPHA_1 + k];
        const int32_t by = Bits(how, 4, 2) == 0 ? c[3] : Bits(how, 4, 2) == 1 ? (int32_t)(there >> 24) : (int32_t)Bits(how, 32, 8);
        for (int n = 0; n < 3; n++)
        {
            const int32_t from[4] = {c[n], (int32_t)(there >> (8 * n) & 0xFF), 0, 0};
            const int32_t v = ((from[Bits(how, 0, 2)] - from[Bits(how, 2, 2)]) * by >> 7) + from[Bits(how, 6, 2)];
            c[n] = (m.reg[COLCLAMP] & 1) ? std::clamp(v, 0, 255) : v & 0xFF;
        }
    }
    if (m.reg[FBA_1 + k] & 1)
        c[3] |= 0x80;
    uint32_t now = Word(c), keep = a.keep;
    if (!alpha)
        keep |= 0xFF000000;
    now = (now & ~keep) | (there & keep);
    Put(m, at, a.half ? To16(now) : now);
}

// --- what is drawn. A pixel belongs to a shape when its upper left corner does: edges on the left and on top count,
// those on the right and at the bottom don't, so neighbours never draw a pixel twice.
// Between the corners a value is the corners' values times their weights, which are whole numbers, divided once at the end.
// So it is exact, and what is the same at all corners is the same everywhere between them.
struct Weights // what all weights of a pixel make together: the same for the whole shape, so dividing by it is prepared once
{
    int64_t all;
    double part;
    explicit Weights(int64_t a) : all(a), part(1.0 / (double)a) {}
    int64_t Share(int64_t v) const // v / all, exactly, for v from 0 to 2^53
    {
        int64_t n = (int64_t)((double)v * part);
        const int64_t rest = v - n * all; // (the product is rounded: it can be one off)
        return n - (rest < 0) + (rest >= all);
    }
};
Fragment Mix(const Vertex* const* v, const int64_t* by, uint32_t count, const Weights& w, const Vertex& last, const Attributes& a)
{
    Fragment f; // (only what this primitive uses is worked out)
    const auto mixed = [&](auto part) {
        int64_t sum = 0;
        for (uint32_t n = 0; n < count; n++)
            sum += part(*v[n]) * by[n];
        return sum;
    };
    for (int k = 0; k < 4; k++)
        f.rgba[k] = a.smooth ? (int32_t)w.Share(mixed([k](const Vertex& p) { return (int64_t)p.rgba[k]; })) : last.rgba[k];
    f.z = 0;
    if (a.z())
    {
        const int64_t high = mixed([](const Vertex& p) { return (int64_t)(p.z >> 16); }), low = mixed([](const Vertex& p) { return (int64_t)(p.z & 0xFFFF); });
        const int64_t whole = w.Share(high); // (the depth in two halves: its product wouldn't fit)
        f.z = (uint32_t)((whole << 16) + w.Share(((high - whole * w.all) << 16) + low));
    }
    if (a.fog)
        f.fog = (int32_t)w.Share(mixed([](const Vertex& p) { return (int64_t)p.fog; }));
    if (a.texture && a.by_uv)
    {
        f.u = (int32_t)(w.Share(mixed([](const Vertex& p) { return (int64_t)p.u; })) >> 4);
        f.v = (int32_t)(w.Share(mixed([](const Vertex& p) { return (int64_t)p.v; })) >> 4);
    }
    else if (a.texture)
    {
        f.s = f.t = f.q = 0;
        for (uint32_t n = 0; n < count; n++)
        {
            const double part = (double)by[n];
            f.s += v[n]->s * part, f.t += v[n]->t * part, f.q += v[n]->q * part;
        }
    }
    return f;
}
// Drawing costs time by the pixels that are looked at, and a few bytes can ask for millions of them. Is there any left?
bool Spend(Machine& m, uint64_t pixels)
{
    if (m.stop && m.stop(m.stop_user))
        return false;
    m.work += pixels;
    if (!m.limit || m.work <= m.limit)
        return true;
    m.left_out++;
    return false;
}
// The same for a whole shape: how many of its rows may be drawn.
int32_t Allowed(Machine& m, uint64_t row, int32_t rows)
{
    if (rows <= 0 || (m.stop && m.stop(m.stop_user)))
        return 0;
    if (!m.limit || m.work + row * (uint64_t)rows <= m.limit)
        return m.work += row * (uint64_t)rows, rows;
    const int32_t some = row && m.work <= m.limit ? (int32_t)((m.limit - m.work) / row) : 0;
    m.work += row * (uint64_t)(some + 1), m.left_out++;
    return some;
}
int32_t Up(int32_t v) { return (v + 15) >> 4; } // the first whole pixel from here on
struct Area { int32_t x0, y0, x1, y1; };
Area Inside(const Attributes& a, int32_t x0, int32_t y0, int32_t x1, int32_t y1) // (x1, y1: not any more)
{
    return {std::max(Up(x0), a.left), std::max(Up(y0), a.top), std::min(Up(x1), a.right + 1), std::min(Up(y1), a.bottom + 1)};
}
#include "gs_rows.h" // triangles and boxes by whole rows
#include "gs_crew.h" // and by several threads
void BeforeRead(Machine& m, uint32_t from, uint32_t pages)
{
    if (m.crew && !m.crew->Free(from, pages, false))
        Settle(m);
}
void DrawJob(Machine& m, Job& j, uint64_t pixels) // now, or by the threads
{
    const int32_t rows = Allowed(m, (uint64_t)(j.r.x1 - j.r.x0), j.r.y1 - j.r.y0);
    if (!rows)
        return;
    if (m.crew)
        return m.crew->Add(m, j, j.r.y0, j.r.y0 + rows, pixels);
    Drawn d{m.memory.data()};
    Rows(d, j, j.r.y0, j.r.y0 + rows), m.pixels += d.pixels;
}

void Triangle(Machine& m, const Attributes& a, const Vertex& p0, const Vertex& p1, const Vertex& p2)
{
    const Vertex* v[3] = {&p0, &p1, &p2};
    int64_t area = (int64_t)(p1.x - p0.x) * (p2.y - p0.y) - (int64_t)(p1.y - p0.y) * (p2.x - p0.x);
    m.triangles++;
    if (!area)
        return;
    if (area < 0)
        std::swap(v[1], v[2]), area = -area;
    const auto [x_low, x_high] = std::minmax({p0.x, p1.x, p2.x});
    const auto [y_low, y_high] = std::minmax({p0.y, p1.y, p2.y});
    const Area r = Inside(a, x_low, y_low, x_high + 1, y_high + 1);
    const uint64_t row = (uint64_t)std::max(0, r.x1 - r.x0);
    // How far a pixel lies inside of the side opposite of corner n, times that side's length, is the weight of that corner. It grows by
    // the same step from pixel to pixel. From `least` on the pixel belongs to the triangle.
    int64_t step[3], least[3], first[3], down[3];
    for (int n = 0; n < 3; n++)
    {
        const Vertex &from = *v[(n + 1) % 3], &to = *v[(n + 2) % 3];
        const int64_t dx = to.x - from.x, dy = to.y - from.y;
        step[n] = -dy * 16, least[n] = dy < 0 || (dy == 0 && dx > 0) ? 0 : 1;
        first[n] = dx * (r.y0 * 16 - from.y) - dy * (r.x0 * 16 - from.x), down[n] = dx * 16;
    }
    Job j;
    j.s.a = a, j.r = r;
    if (Prepare(m, j.s, r))
    {
        if (j.s.nothing)
            return (void)Allowed(m, row, r.y1 - r.y0); // (it takes its time all the same)
        std::copy_n(first, 3, j.first), std::copy_n(step, 3, j.right), std::copy_n(down, 3, j.down), std::copy_n(least, 3, j.least);
        SetTriangle(j, v, p2, area);
        return DrawJob(m, j, (uint64_t)area / 512);
    }
    Settle(m);
    const Weights w(area);
    for (int32_t y = r.y0; y < r.y1 && Spend(m, row); y++)
    {
        int64_t by[3];
        for (int n = 0; n < 3; n++)
            by[n] = first[n] + (int64_t)(y - r.y0) * down[n];
        bool been = false;
        for (int32_t x = r.x0; x < r.x1; x++, by[0] += step[0], by[1] += step[1], by[2] += step[2])
            if (by[0] >= least[0] && by[1] >= least[1] && by[2] >= least[2])
                Draw(m, a, x, y, Mix(v, by, 3, w, p2, a)), been = true;
            else if (been) // (a row leaves a triangle only once)
                break;
    }
}
void Sprite(Machine& m, const Attributes& a, const Vertex& p0, const Vertex& p1)
{
    const Area r = Inside(a, std::min(p0.x, p1.x), std::min(p0.y, p1.y), std::max(p0.x, p1.x), std::max(p0.y, p1.y));
    const int64_t w = p1.x - p0.x, h = p1.y - p0.y; // (never 0 below: there would be no pixel)
    const uint64_t row = (uint64_t)std::max(0, r.x1 - r.x0);
    Job j;
    j.s.a = a, j.r = r;
    if (Prepare(m, j.s, r))
    {
        if (j.s.nothing)
            return (void)Allowed(m, row, r.y1 - r.y0);
        SetBox(j, p0, p1);
        return DrawJob(m, j, row * (uint64_t)(r.y1 - r.y0));
    }
    Settle(m);
    for (int32_t y = r.y0; y < r.y1 && Spend(m, row); y++)
        for (int32_t x = r.x0; x < r.x1; x++)
        {
            const int64_t across = x * 16 - p0.x, down = y * 16 - p0.y;
            Fragment f;
            for (int k = 0; k < 4; k++)
                f.rgba[k] = p1.rgba[k];
            f.z = p1.z, f.fog = p1.fog; // everything but the place in the texture is the second corner's
            if (a.texture && !a.by_uv)
            {
                const double dw = (double)w, dh = (double)h; // (multiplied by both, so that nothing is divided before the end)
                f.s = (p0.s * dw + ((double)p1.s - p0.s) * (double)across) * dh, f.t = (p0.t * dh + ((double)p1.t - p0.t) * (double)down) * dw;
                f.q = p1.q * dw * dh;
            }
            else if (a.texture)
                f.u = (int32_t)((p0.u * w + (p1.u - p0.u) * across) / (w * 16)), f.v = (int32_t)((p0.v * h + (p1.v - p0.v) * down) / (h * 16));
            Draw(m, a, x, y, f);
        }
}
void Line(Machine& m, const Attributes& a, const Vertex& p0, const Vertex& p1)
{
    const Vertex* v[2] = {&p0, &p1};
    const int32_t dx = p1.x - p0.x, dy = p1.y - p0.y, steps = (std::max(std::abs(dx), std::abs(dy)) + 15) >> 4;
    if (!steps)
        return;
    Settle(m);
    const Weights w(steps);
    for (int32_t n = 0; n < steps && Spend(m, 1); n++) // (the last pixel is the next line's first)
    {
        const double t = (double)n / steps;
        const int64_t by[2] = {steps - n, n};
        Draw(m, a, (int32_t)std::floor((p0.x + dx * t) / 16 + 0.5), (int32_t)std::floor((p0.y + dy * t) / 16 + 0.5), Mix(v, by, 2, w, p1, a));
    }
}
void Kick(Machine& m, bool draw)
{
    const uint32_t kind = Bits(m.reg[PRIM], 0, 3), needed[8] = {1, 2, 2, 3, 3, 3, 2, 1};
    const uint32_t want = needed[kind];
    m.corner[m.corners++] = m.now;
    if (m.corners < want)
        return;
    const Attributes a = AttributesOf(m);
    if (draw && kind < 7)
    {
        const uint32_t k = a.context, frame = Bits(m.reg[FRAME_1 + k], 24, 6), texture = Bits(m.reg[TEX0_1 + k], 20, 6);
        const uint64_t t1 = m.reg[TEX1_1 + k];
        m.left_out += (a.texture && (t1 & 0x1FC)) || (m.reg[DTHE] & 1) || (m.reg[SCANMSK] & 2) ||
                      (((m.reg[PRMODECONT] & 1) ? m.reg[PRIM] : m.reg[PRMODE]) & 128); // filters, dithering, half pictures, soft edges
        // Positions count from the corner of a much larger area.
        Vertex p[3];
        for (uint32_t n = 0; n < want; n++)
        {
            p[n] = m.corner[n];
            p[n].x -= (int32_t)Bits(m.reg[XYOFFSET_1 + k], 0, 16), p[n].y -= (int32_t)Bits(m.reg[XYOFFSET_1 + k], 32, 16);
        }
        if (!Spend(m, 1))
            ; // (counted there)
        else if (!Known(frame) || BitsSent(frame) < 16 || (a.texture && !Known(texture)))
            m.left_out++;
        else if (want == 3)
            Triangle(m, a, p[0], p[1], p[2]);
        else if (kind == 6)
            Sprite(m, a, p[0], p[1]);
        else if (want == 2)
            Line(m, a, p[0], p[1]);
        else
        {
            const Vertex* const v[1] = {&p[0]};
            const int64_t by[1] = {1};
            Settle(m);
            Draw(m, a, (p[0].x + 8) >> 4, (p[0].y + 8) >> 4, Mix(v, by, 1, Weights(1), p[0], a));
        }
    }
    switch (kind) // what stays for the next one
    {
    case 2: m.corner[0] = m.corner[1], m.corners = 1; break;
    case 4: m.corner[0] = m.corner[1], m.corner[1] = m.corner[2], m.corners = 2; break;
    case 5: m.corner[1] = m.corner[2], m.corners = 2; break;
    default: m.corners = 0;
    }
}

// --- transfers ---
struct Transfer
{
    uint32_t from, from_width, from_format, to, to_width, to_format, from_x, from_y, to_x, to_y, width, height;
};
Transfer TransferOf(const Machine& m)
{
    const uint64_t b = m.transfer[0], p = m.transfer[1], s = m.transfer[2];
    return {Bits(b, 0, 14), Bits(b, 16, 6), Bits(b, 24, 6), Bits(b, 32, 14), Bits(b, 48, 6), Bits(b, 56, 6), Bits(p, 0, 11), Bits(p, 16, 11), Bits(p, 32, 11),
            Bits(p, 48, 11), Bits(s, 0, 12), Bits(s, 32, 12)};
}
void Receive(Machine& m, const uint8_t* data, size_t size)
{
    const Transfer t = TransferOf(m);
    if (m.moving != 1)
        return;
    const uint32_t bits = BitsSent(t.to_format), step = std::max(1u, bits / 8);
    // Pixels that are sent as they are stored go in by whole rows.
    const bool rows = !m.one_by_one && !(t.to & 31) && PAGES.format[t.to_format].kind && (bits == 32 || bits == 16 || t.to_format == T8);
    Lines lines{};
    if (rows)
        lines.Set(t.to, t.to_width, t.to_format);
    if (m.crew && !m.crew->FreeForTransfer(m, t.to, t.to_width, LayoutOf(t.to_format).page_x, LayoutOf(t.to_format).page_y, t.to_x, t.to_y, t.width, t.height))
        Settle(m);
    while (size && m.moving == 1)
    {
        const uint32_t x = (t.to_x + m.at_x) & 2047, y = (t.to_y + m.at_y) & 2047;
        if (const int n = rows && !m.part_size ? (int)std::min({(uint32_t)(size / step), t.width - m.at_x, 2048 - x, (uint32_t)CHUNK}) : 0; n > 0)
        {
            uint32_t v[CHUNK];
            if (bits == 8)
                InPages(m.memory.data(), lines, (int32_t)x, (int32_t)y, n, [&](uint8_t* p, const uint16_t* row, uint32_t, int some, int done) {
                    for (int i = 0; i < some; i++)
                        p[row[i] >> 3] = data[done + i];
                });
            else
            {
                if (bits == 32)
                    std::memcpy(v, data, (size_t)n * 4);
                else
                    for (int i = 0; i < n; i++)
                        v[i] = data[i * 2] | (uint32_t)data[i * 2 + 1] << 8;
                WriteRow(m.memory.data(), lines, (int32_t)x, (int32_t)y, n, v);
            }
            data += (uint32_t)n * step, size -= (uint32_t)n * step;
            if ((m.at_x += (uint32_t)n) == t.width)
                m.at_x = 0, m.at_y++;
            if (m.at_y == t.height)
                m.moving = 3;
            continue;
        }
        m.part[m.part_size++] = *data++, size--;
        if (m.part_size < step)
            continue;
        uint32_t v = 0;
        std::memcpy(&v, m.part, step);
        m.part_size = 0;
        for (uint32_t n = 0; n < (bits == 4 ? 2 : 1) && m.moving == 1; n++, v >>= 4)
        {
            WritePixel(m, t.to, t.to_width, t.to_format, (t.to_x + m.at_x) & 2047, (t.to_y + m.at_y) & 2047, v);
            if (++m.at_x == t.width)
                m.at_x = 0, m.at_y++;
            if (m.at_y == t.height)
                m.moving = 3;
        }
    }
}
void StartTransfer(Machine& m)
{
    m.transfer[0] = m.reg[BITBLTBUF], m.transfer[1] = m.reg[TRXPOS], m.transfer[2] = m.reg[TRXREG];
    const Transfer t = TransferOf(m);
    m.moving = 3, m.at_x = m.at_y = m.part_size = 0;
    const uint32_t kind = Bits(m.reg[TRXDIR], 0, 2);
    if (kind == 3 || !t.width || !t.height)
        return;
    if ((kind != 1 && !Known(t.to_format)) || (kind != 0 && !Known(t.from_format)))
    {
        m.left_out++;
        return;
    }
    if (kind != 2)
    {
        m.moving = kind + 1;
        return;
    }
    Settle(m);
    const uint32_t order = Bits(m.transfer[1], 59, 2); // from which corner, for areas that overlap
    for (uint32_t row = 0; row < t.height && Spend(m, t.width); row++)
        for (uint32_t col = 0; col < t.width; col++)
        {
            const uint32_t x = (order & 2) ? t.width - 1 - col : col, y = (order & 1) ? t.height - 1 - row : row;
            WritePixel(m, t.to, t.to_width, t.to_format, (t.to_x + x) & 2047, (t.to_y + y) & 2047,
                       ReadPixel(m, t.from, t.from_width, t.from_format, (t.from_x + x) & 2047, (t.from_y + y) & 2047));
        }
}

// --- packets ---
void Mark(uint32_t& mark, uint64_t v) { mark = (mark & ~(uint32_t)(v >> 32)) | ((uint32_t)v & (uint32_t)(v >> 32)); } // (only the bits its upper half names)
uint64_t Low(const uint8_t* p) { uint64_t v; std::memcpy(&v, p, 8); return v; }
void Packed(Machine& m, uint32_t number, const uint8_t* p) // 16 bytes for one register, handily spread for the sender
{
    const uint64_t lo = Low(p), hi = Low(p + 8);
    switch (number)
    {
    case PRIM: return Set(m, PRIM, lo & 0x7FF);
    case RGBAQ:
    {
        uint32_t q;
        std::memcpy(&q, &m.q, 4);
        return Set(m, RGBAQ, (lo & 0xFF) | (lo >> 24 & 0xFF00) | (hi & 0xFF) << 16 | (hi >> 32 & 0xFF) << 24 | (uint64_t)q << 32);
    }
    case ST:
        std::memcpy(&m.q, p + 8, 4);
        return Set(m, ST, lo);
    case UV: return Set(m, UV, (lo & 0x3FFF) | (lo >> 32 & 0x3FFF) << 16);
    case XYZF2: case XYZF3:
        return Set(m, number == XYZF3 || (hi >> 47 & 1) ? XYZF3 : XYZF2, (lo & 0xFFFF) | (lo >> 32 & 0xFFFF) << 16 | (hi >> 4 & 0xFFFFFF) << 32 | (hi >> 36 & 0xFF) << 56);
    case XYZ2: case XYZ3:
        return Set(m, number == XYZ3 || (hi >> 47 & 1) ? XYZ3 : XYZ2, (lo & 0xFFFF) | (lo >> 32 & 0xFFFF) << 16 | (hi & 0xFFFFFFFF) << 32);
    case FOG: return Set(m, FOG, (hi >> 36 & 0xFF) << 56);
    case AD: return Set(m, (uint32_t)hi & 0x7F, lo);
    case NOP: return;
    default: return Set(m, number, lo);
    }
}
} // namespace

uint32_t ReadPixel(const Machine& m, uint32_t base, uint32_t width, uint32_t format, uint32_t x, uint32_t y)
{
    return Get(m, PlaceOf(base, width, format, x, y));
}
void WritePixel(Machine& m, uint32_t base, uint32_t width, uint32_t format, uint32_t x, uint32_t y, uint32_t v)
{
    Put(m, PlaceOf(base, width, format, x, y), v);
}

#include "gs_behind.h" // and the chip on a thread of its own
void Settle(Machine& m)
{
    if (m.crew)
        m.crew->Finish(m);
}
void Share(Machine& m, int helpers, bool apart)
{
    Finish(m);
    m.behind = nullptr;
    m.crew = helpers > 0 ? std::make_shared<Crew>(helpers) : nullptr;
    if (m.crew)
        m.crew->Memory(m.memory.data());
    if (apart)
        try { m.behind = std::make_shared<Behind>(); }
        catch (const std::system_error&) {} // the PC gives no more threads: the program does it itself
}
void Finish(Machine& m)
{
    if (m.behind)
        m.behind->Wait(m);
    Settle(m);
}
void Reset(Machine& m)
{
    Finish(m);
    m.memory.assign(MEMORY, 0);
    if (m.crew)
        m.crew->Memory(m.memory.data());
    ResetRegisters(m);
}
void ResetRegisters(Machine& m)
{
    Finish(m);
    const std::shared_ptr<Crew> crew = m.crew;
    const std::shared_ptr<Behind> behind = m.behind;
    std::vector<uint8_t> memory = std::move(m.memory);
    const uint64_t limit = m.limit;
    const auto stop = m.stop;
    const void* const user = m.stop_user;
    const bool one_by_one = m.one_by_one;
    m = {};
    m.memory = std::move(memory), m.limit = limit, m.stop = stop, m.stop_user = user, m.one_by_one = one_by_one, m.crew = crew, m.behind = behind;
    m.reg[PRMODECONT] = 1;
    m.moving = 3;
    m.q = 1;
}
void NextPicture(Machine& m)
{
    if (m.behind)
        m.behind->NextPicture(m);
    else
        m.work = 0;
}
void Answer(Machine& m, uint32_t bits)
{
    Finish(m);
    m.told &= ~bits;
    if (!(bits & 1) || !m.halted)
        return;
    m.halted = false;
    Set(m, SIGNAL, m.held); // the one that had to wait
}
void Write(Machine& m, uint32_t number, uint64_t value)
{
    Finish(m);
    Set(m, number, value);
}
void Set(Machine& m, uint32_t number, uint64_t value)
{
    number &= 0x7F;
    m.reg[number] = value;
    const auto position = [&](uint32_t z) { m.now.x = (int32_t)Bits(value, 0, 16), m.now.y = (int32_t)Bits(value, 16, 16), m.now.z = z; };
    switch (number)
    {
    case PRIM: m.corners = 0; break;
    case RGBAQ:
        for (uint32_t n = 0; n < 4; n++)
            m.now.rgba[n] = (uint8_t)(value >> (8 * n));
        std::memcpy(&m.now.q, (const uint8_t*)&value + 4, 4);
        break;
    case ST: std::memcpy(&m.now.s, &value, 4), std::memcpy(&m.now.t, (const uint8_t*)&value + 4, 4); break;
    case UV: m.now.u = (int32_t)Bits(value, 0, 14), m.now.v = (int32_t)Bits(value, 16, 14); break;
    case FOG: m.now.fog = (uint8_t)(value >> 56); break;
    case XYZF2: case XYZF3:
        m.now.fog = (uint8_t)(value >> 56);
        position(Bits(value, 32, 24)), Kick(m, number == XYZF2);
        break;
    case XYZ2: case XYZ3: position((uint32_t)(value >> 32)), Kick(m, number == XYZ2); break;
    case TEX0_1: case TEX0_2: LoadTable(m, value); break;
    case TEX2_1: case TEX2_2: // only the format and the colour table of TEX0
    {
        constexpr uint64_t PART = 0x3Full << 20 | ~0ull << 37;
        uint64_t& tex0 = m.reg[number - TEX2_1 + TEX0_1];
        tex0 = (tex0 & ~PART) | (value & PART);
        LoadTable(m, tex0);
        break;
    }
    case TRXDIR:
        StartTransfer(m);
        if (m.hands_out != (m.moving == 2)) // (only written when it changes: the program may be reading it. When it does change, the program waits)
            m.hands_out = !m.hands_out;
        break;
    case HWREG: Receive(m, (const uint8_t*)&value, 8); break;
    case SIGNAL:
        if (m.told & 1)
        {
            m.halted = true, m.held = value;
            break;
        }
        m.told |= 1;
        Mark(m.signal, value);
        break;
    case FINISH: m.told |= 2; break;
    case LABEL: Mark(m.label, value); break;
    default: break;
    }
}
size_t Take(Machine& m, Path& p, const uint8_t* data, size_t size)
{
    size_t used = 0;
    while (size - used >= 16 && !m.halted)
    {
        const uint8_t* const q = data + used;
        used += 16;
        const uint32_t kind = Bits(p.tag, 58, 2), fields = Bits(p.tag, 60, 4) ? Bits(p.tag, 60, 4) : 16;
        const auto next = [&] { return (uint32_t)(p.registers >> (p.field * 4) & 15); };
        const auto step = [&] {
            if (++p.field == fields)
                p.field = 0, p.loops--;
        };
        if (!p.inside)
        {
            p.tag = Low(q), p.registers = Low(q + 8);
            p.loops = Bits(p.tag, 0, 15), p.field = 0, p.inside = true;
            m.q = 1;
            if (p.loops && (p.tag >> 46 & 1) && Bits(p.tag, 58, 2) == 0)
                Set(m, PRIM, Bits(p.tag, 47, 11));
        }
        else if (kind >= 2) // a picture
        {
            const uint32_t some = (uint32_t)std::min<size_t>(p.loops, (size - used) / 16 + 1);
            Receive(m, q, (size_t)some * 16), p.loops -= some, used += (size_t)(some - 1) * 16;
        }
        else if (kind == 0)
            Packed(m, next(), q), step();
        else
            for (int n = 0; n < 2 && p.loops; n++, step())
                if (const uint32_t to = next(); to != AD && to != NOP)
                    Set(m, to, Low(q + n * 8));
        if (!p.loops)
        {
            p.inside = false;
            if (p.tag >> 15 & 1)
                break;
        }
    }
    return used;
}
// Follows a packet without doing what it says: how far it is taken, and where the way is then. False: it may do something that the program can notice at once
// (SIGNAL, FINISH and LABEL, or pixels for the main processor), so it can't be left for later.
bool Follow(Path& p, const uint8_t* data, size_t size, size_t& used)
{
    for (used = 0; size - used >= 16;)
    {
        const uint32_t kind = Bits(p.tag, 58, 2), fields = Bits(p.tag, 60, 4) ? Bits(p.tag, 60, 4) : 16;
        if (!p.inside)
        {
            p.tag = Low(data + used), p.registers = Low(data + used + 8), used += 16;
            p.loops = Bits(p.tag, 0, 15), p.field = 0, p.inside = true;
        }
        else
        {
            const uint64_t left = kind >= 2 ? p.loops : (uint64_t)p.loops * fields - p.field, groups = std::min<uint64_t>((size - used) / 16, kind == 1 ? (left + 1) / 2 : left);
            if (kind == 0)
                for (uint32_t n = 0; n < fields; n++)
                    if ((p.registers >> (n * 4) & 15) == AD) // (every so many groups there is one that names its register itself)
                        for (uint64_t g = (n + fields - p.field) % fields; g < groups; g += fields)
                        {
                            const uint8_t* const q = data + used + g * 16;
                            if (const uint32_t to = q[8] & 0x7F; (to >= SIGNAL && to <= LABEL) || (to == TRXDIR && (q[0] & 3) == 1))
                                return false;
                        }
            used += (size_t)groups * 16;
            if (kind >= 2)
                p.loops -= (uint32_t)groups;
            else
            {
                const uint64_t done = std::min<uint64_t>(left, kind == 1 ? groups * 2 : groups) + p.field;
                p.loops -= (uint32_t)(done / fields), p.field = (uint32_t)(done % fields);
            }
        }
        if (!p.loops)
        {
            p.inside = false;
            if (p.tag >> 15 & 1)
                break;
        }
    }
    return true;
}
size_t Packet(Machine& m, uint32_t number, const uint8_t* data, size_t size)
{
    Path& p = m.path[number % 3];
    if (!m.behind || m.halted)
        return Take(m, p, data, size);
    Path to = p;
    size_t used = 0;
    if (m.hands_out || !Follow(to, data, size, used))
    {
        m.behind->Wait(m);
        return Take(m, p, data, size);
    }
    m.behind->Add(m, p, data, used), p = to;
    return used;
}
std::vector<uint8_t> ReadBack(Machine& m)
{
    std::vector<uint8_t> out;
    if (!m.hands_out)
        return out;
    Finish(m);
    m.moving = 3, m.hands_out = false;
    const Transfer t = TransferOf(m);
    const uint32_t bits = BitsSent(t.from_format);
    const uint32_t count = t.width * t.height;
    const bool enough = Spend(m, count);
    if (!enough)
        out.resize(((size_t)count * bits + 7) / 8); // (whoever asked waits for this many bytes)
    for (uint32_t n = 0; enough && n < count; n++)
    {
        const uint32_t v = ReadPixel(m, t.from, t.from_width, t.from_format, (t.from_x + n % t.width) & 2047, (t.from_y + n / t.width) & 2047);
        if (bits == 4 && (n & 1))
            out.back() |= (uint8_t)(v << 4);
        else
            for (uint32_t k = 0; k < std::max(bits, 8u); k += 8)
                out.push_back((uint8_t)(v >> k));
    }
    out.resize((out.size() + 15) & ~size_t(15));
    return out;
}

Picture Shown(const Machine& m, uint32_t circuit)
{
    Picture p{};
    circuit &= 1;
    if (!(m.pmode >> circuit & 1))
        return p;
    const uint64_t from = m.dispfb[circuit], d = m.display[circuit];
    const uint32_t base = Bits(from, 0, 9) * 32, width = Bits(from, 9, 6), format = Bits(from, 15, 5), x0 = Bits(from, 32, 11), y0 = Bits(from, 43, 11);
    if (!Known(format) || BitsSent(format) < 16)
        return p;
    p.width = (Bits(d, 32, 12) + 1) / (Bits(d, 23, 4) + 1), p.height = (Bits(d, 44, 11) + 1) / (Bits(d, 27, 2) + 1);
    if ((m.smode2 & 3) == 3) // interlaced, and each half picture shows every line of the memory: there are only half as many as the television has
        p.height /= 2;
    p.pixels.resize((size_t)p.width * p.height);
    const bool half = BitsSent(format) == 16, rows = PAGES.format[format].kind && x0 + p.width <= 2048; // (else a row goes round to the left side)
    Lines lines;
    if (rows)
        lines.Set(base, width, format);
    Finish(const_cast<Machine&>(m)); // (what waits to be drawn belongs to it)
    uint8_t* const memory = const_cast<uint8_t*>(m.memory.data()); // (it is only read)
    for (uint32_t y = 0; y < p.height; y++)
    {
        uint32_t* const to = p.pixels.data() + (size_t)y * p.width; // (a program can ask for a width of 0: there are no pixels then)
        if (rows)
            ReadRow(memory, lines, (int32_t)x0, (int32_t)((y0 + y) & 2047), (int)p.width, to);
        for (uint32_t x = 0; !rows && x < p.width; x++)
            to[x] = ReadPixel(m, base, width, format, (x0 + x) & 2047, (y0 + y) & 2047);
        for (uint32_t x = 0; x < p.width; x++)
            to[x] = (half ? From16(to[x]) : to[x]) | 0xFF000000;
    }
    return p;
}
} // namespace gs
