// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch; what the orders do follows Play! (BSD-2-Clause) and PCSX2 (GPL-3.0+, GPL-2.0+), see ipu.h:
// Copyright (c) 2006-2026, Jean-Philip Desjardins (Play!)
// Copyright 2002-2026 PCSX2 Dev Team
#include "ipu.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ipu
{
namespace
{
enum Kind : uint32_t { BCLR, IDEC, BDEC, VDEC, FDEC, SETIQ, SETVQ, CSC, PACK, SETTH };
constexpr uint32_t STORE = 8; // groups that fit in the store before and after the decoder
constexpr int64_t SQUARE_CYCLES = 512, SHORT_CYCLES = 16;

// --- the standard's code tables: code, its length in bits, what it means ---
struct Code { uint16_t code; uint8_t bits; uint16_t means; };
constexpr uint16_t STOP = 0xFFFE, ESCAPE = 0xFFFF; // else: how many zeros come before it << 8 | value
// Coefficients: those of both tables, only of table B-14, only of table B-15.
constexpr Code COEFFICIENTS[] = {
    {0x7, 5, 0x301}, {0x7, 6, 0x501}, {0x1, 6, ESCAPE}, {0x1F, 12, 0x1101}, {0x1E, 12, 0x602}, {0x1C, 12, 0x303}, {0x1A, 12, 0x1201},
    {0x19, 12, 0x1301}, {0x17, 12, 0x1401}, {0x16, 12, 0x1501}, {0x15, 12, 0x702}, {0x12, 12, 0x403}, {0x11, 12, 0x802}, {0x1F, 13, 0x1601},
    {0x1E, 13, 0x1701}, {0x1D, 13, 0x1801}, {0x1C, 13, 0x1901}, {0x1B, 13, 0x1A01}, {0x16, 13, 0x106}, {0x15, 13, 0x107}, {0x14, 13, 0x205},
    {0x13, 13, 0x304}, {0x12, 13, 0x503}, {0x11, 13, 0x902}, {0x10, 13, 0xA02}, {0x1F, 14, 0x10}, {0x1E, 14, 0x11}, {0x1D, 14, 0x12},
    {0x1C, 14, 0x13}, {0x1B, 14, 0x14}, {0x1A, 14, 0x15}, {0x19, 14, 0x16}, {0x18, 14, 0x17}, {0x17, 14, 0x18}, {0x16, 14, 0x19}, {0x15, 14, 0x1A},
    {0x14, 14, 0x1B}, {0x13, 14, 0x1C}, {0x12, 14, 0x1D}, {0x11, 14, 0x1E}, {0x10, 14, 0x1F}, {0x1F, 15, 0x108}, {0x1E, 15, 0x109}, {0x1D, 15, 0x10A},
    {0x1C, 15, 0x10B}, {0x1B, 15, 0x10C}, {0x1A, 15, 0x10D}, {0x19, 15, 0x10E}, {0x18, 15, 0x20}, {0x17, 15, 0x21}, {0x16, 15, 0x22},
    {0x15, 15, 0x23}, {0x14, 15, 0x24}, {0x13, 15, 0x25}, {0x12, 15, 0x26}, {0x11, 15, 0x27}, {0x10, 15, 0x28}, {0x1F, 16, 0x1B01},
    {0x1E, 16, 0x1C01}, {0x1D, 16, 0x1D01}, {0x1C, 16, 0x1E01}, {0x1B, 16, 0x1F01}, {0x1A, 16, 0xB02}, {0x19, 16, 0xC02}, {0x18, 16, 0xD02},
    {0x17, 16, 0xE02}, {0x16, 16, 0xF02}, {0x15, 16, 0x1002}, {0x14, 16, 0x603}, {0x13, 16, 0x10F}, {0x12, 16, 0x110}, {0x11, 16, 0x111},
    {0x10, 16, 0x112}};
constexpr Code COEFFICIENTS_0[] = {
    {0x3, 2, 0x1}, {0x2, 2, STOP}, {0x3, 3, 0x101}, {0x5, 4, 0x201}, {0x4, 4, 0x2}, {0x6, 5, 0x401}, {0x5, 5, 0x3}, {0x6, 6, 0x102}, {0x5, 6, 0x601},
    {0x4, 6, 0x701}, {0x7, 7, 0x801}, {0x6, 7, 0x4}, {0x5, 7, 0x901}, {0x4, 7, 0x202}, {0x27, 8, 0xA01}, {0x26, 8, 0x5}, {0x25, 8, 0x103},
    {0x24, 8, 0x302}, {0x23, 8, 0xB01}, {0x22, 8, 0xC01}, {0x21, 8, 0x6}, {0x20, 8, 0xD01}, {0xF, 10, 0x402}, {0xE, 10, 0xE01}, {0xD, 10, 0xF01},
    {0xC, 10, 0x104}, {0xB, 10, 0x203}, {0xA, 10, 0x7}, {0x9, 10, 0x502}, {0x8, 10, 0x1001}, {0x1D, 12, 0x8}, {0x1B, 12, 0x105}, {0x18, 12, 0x9},
    {0x14, 12, 0x204}, {0x13, 12, 0xA}, {0x10, 12, 0xB}, {0x1A, 13, 0xC}, {0x19, 13, 0xD}, {0x18, 13, 0xE}, {0x17, 13, 0xF}};
constexpr Code COEFFICIENTS_1[] = {
    {0x2, 2, 0x1}, {0x6, 3, 0x2}, {0x2, 3, 0x101}, {0x7, 4, 0x3}, {0x6, 4, STOP}, {0x1D, 5, 0x5}, {0x1C, 5, 0x4}, {0x6, 5, 0x102}, {0x5, 5, 0x201},
    {0x6, 6, 0x401}, {0x5, 6, 0x6}, {0x4, 6, 0x7}, {0x7C, 7, 0x9}, {0x7B, 7, 0x8}, {0x7A, 7, 0xA01}, {0x79, 7, 0x103}, {0x78, 7, 0x901},
    {0x7, 7, 0x202}, {0x6, 7, 0x601}, {0x5, 7, 0x801}, {0x4, 7, 0x701}, {0xFF, 8, 0xF}, {0xFE, 8, 0xE}, {0xFD, 8, 0x402}, {0xFC, 8, 0x203},
    {0xFB, 8, 0xD}, {0xFA, 8, 0xC}, {0x27, 8, 0x104}, {0x26, 8, 0x302}, {0x25, 8, 0xC01}, {0x24, 8, 0xD01}, {0x23, 8, 0xA}, {0x22, 8, 0xB},
    {0x21, 8, 0xB01}, {0x20, 8, 0x105}, {0x7, 9, 0xF01}, {0x5, 9, 0xE01}, {0x4, 9, 0x502}, {0xD, 10, 0x1001}, {0xC, 10, 0x204}};
constexpr Code CODED_BLOCKS[] = {
    {0x7, 3, 0x3C}, {0xD, 4, 0x4}, {0xC, 4, 0x8}, {0xB, 4, 0x10}, {0xA, 4, 0x20}, {0x13, 5, 0xC}, {0x12, 5, 0x30}, {0x11, 5, 0x14}, {0x10, 5, 0x28},
    {0xF, 5, 0x1C}, {0xE, 5, 0x2C}, {0xD, 5, 0x34}, {0xC, 5, 0x38}, {0xB, 5, 0x1}, {0xA, 5, 0x3D}, {0x9, 5, 0x2}, {0x8, 5, 0x3E}, {0xF, 6, 0x18},
    {0xE, 6, 0x24}, {0xD, 6, 0x3}, {0xC, 6, 0x3F}, {0x17, 7, 0x5}, {0x16, 7, 0x9}, {0x15, 7, 0x11}, {0x14, 7, 0x21}, {0x13, 7, 0x6}, {0x12, 7, 0xA},
    {0x11, 7, 0x12}, {0x10, 7, 0x22}, {0x1F, 8, 0x7}, {0x1E, 8, 0xB}, {0x1D, 8, 0x13}, {0x1C, 8, 0x23}, {0x1B, 8, 0xD}, {0x1A, 8, 0x31},
    {0x19, 8, 0x15}, {0x18, 8, 0x29}, {0x17, 8, 0xE}, {0x16, 8, 0x32}, {0x15, 8, 0x16}, {0x14, 8, 0x2A}, {0x13, 8, 0xF}, {0x12, 8, 0x33},
    {0x11, 8, 0x17}, {0x10, 8, 0x2B}, {0xF, 8, 0x19}, {0xE, 8, 0x25}, {0xD, 8, 0x1A}, {0xC, 8, 0x26}, {0xB, 8, 0x1D}, {0xA, 8, 0x2D}, {0x9, 8, 0x35},
    {0x8, 8, 0x39}, {0x7, 8, 0x1E}, {0x6, 8, 0x2E}, {0x5, 8, 0x36}, {0x4, 8, 0x3A}, {0x7, 9, 0x1F}, {0x6, 9, 0x2F}, {0x5, 9, 0x37}, {0x4, 9, 0x3B},
    {0x3, 9, 0x1B}, {0x2, 9, 0x27}, {0x1, 9, 0x0}};
constexpr Code DC_SIZE_LIGHT[] = {
    {0x0, 2, 1}, {0x1, 2, 2}, {0x4, 3, 0}, {0x5, 3, 3}, {0x6, 3, 4}, {0xE, 4, 5}, {0x1E, 5, 6}, {0x3E, 6, 7}, {0x7E, 7, 8}, {0xFE, 8, 9},
    {0x1FE, 9, 10}, {0x1FF, 9, 11}};
constexpr Code DC_SIZE_COLOUR[] = {
    {0x0, 2, 0}, {0x1, 2, 1}, {0x2, 2, 2}, {0x6, 3, 3}, {0xE, 4, 4}, {0x1E, 5, 5}, {0x3E, 6, 6}, {0x7E, 7, 7}, {0xFE, 8, 8}, {0x1FE, 9, 9},
    {0x3FE, 10, 10}, {0x3FF, 10, 11}};
// VDEC's tables. How many squares further (34: filling, 35: 33 more and another code follows).
constexpr Code FURTHER[] = {
    {1, 1, 1}, {3, 3, 2}, {2, 3, 3}, {3, 4, 4}, {2, 4, 5}, {3, 5, 6}, {2, 5, 7}, {7, 7, 8}, {6, 7, 9}, {11, 8, 10}, {10, 8, 11}, {9, 8, 12}, {8, 8, 13},
    {7, 8, 14}, {6, 8, 15}, {23, 10, 16}, {22, 10, 17}, {21, 10, 18}, {20, 10, 19}, {19, 10, 20}, {18, 10, 21}, {35, 11, 22}, {34, 11, 23}, {33, 11, 24},
    {32, 11, 25}, {31, 11, 26}, {30, 11, 27}, {29, 11, 28}, {28, 11, 29}, {27, 11, 30}, {26, 11, 31}, {25, 11, 32}, {24, 11, 33}, {15, 11, 34}, {8, 11, 35}};
// The kind of a square: 1 stands alone, 2 has differences, 4 and 8 come from the picture after and before, 16 has a new scale.
constexpr Code KIND_I[] = {{1, 1, 1}, {1, 2, 0x11}};
constexpr Code KIND_P[] = {{1, 1, 0xA}, {1, 2, 2}, {1, 3, 8}, {3, 5, 1}, {2, 5, 0x1A}, {1, 5, 0x12}, {1, 6, 0x11}};
constexpr Code KIND_B[] = {{2, 2, 0xC}, {3, 2, 0xE}, {2, 3, 4}, {3, 3, 6}, {2, 4, 8}, {3, 4, 0xA}, {3, 5, 1}, {2, 5, 0x1E}, {3, 6, 0x1A}, {2, 6, 0x16}, {1, 6, 0x11}};
constexpr Code MOVE[] = { // (the last bit is the sign, but for 0)
    {1, 1, 0}, {1, 2, 1}, {1, 3, 2}, {1, 4, 3}, {3, 6, 4}, {5, 7, 5}, {4, 7, 6}, {3, 7, 7}, {11, 9, 8}, {10, 9, 9}, {9, 9, 10},
    {17, 10, 11}, {16, 10, 12}, {15, 10, 13}, {14, 10, 14}, {13, 10, 15}, {12, 10, 16}};
constexpr Code MOVE_LITTLE[] = {{0, 1, 0}, {2, 2, 1}, {3, 2, 0xFFFF}};

constexpr uint8_t SCALES[32] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 18, 20, 22, 24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 72, 80, 88, 96, 104, 112};
// Where the n-th coefficient belongs: from corner to corner, and the other order for pictures of two halves.
constexpr uint8_t ZIGZAG[64] = {0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
                                35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
constexpr uint8_t OTHER[64] = {0, 8, 16, 24, 1, 9, 2, 10, 17, 25, 32, 40, 48, 56, 57, 49, 41, 33, 26, 18, 3, 11, 4, 12, 19, 27, 34, 42, 50, 58, 35, 43,
                               51, 59, 20, 28, 5, 13, 6, 14, 21, 29, 36, 44, 52, 60, 37, 45, 53, 61, 22, 30, 7, 15, 23, 31, 38, 46, 54, 62, 39, 47, 55, 63};

struct Found { uint16_t means; uint8_t bits; }; // (bits 0: there is no such code)
// A table by the next N bits.
template <int N> struct Quick
{
    std::array<Found, 1u << N> at{};
    template <size_t M> void Add(const Code (&codes)[M])
    {
        for (const Code& c : codes)
            std::fill_n(at.begin() + ((size_t)c.code << (N - c.bits)), 1u << (N - c.bits), Found{c.means, c.bits});
    }
    template <size_t M> explicit Quick(const Code (&codes)[M]) { Add(codes); }
    Quick() = default;
};
// Coefficients have up to 16 bits; those with more than 10 begin with seven zeros.
struct Coefficients
{
    std::array<Found, 1024> begin{};
    std::array<Found, 512> rest{};
    template <size_t M> void Add(const Code (&codes)[M])
    {
        for (const Code& c : codes)
        {
            const size_t first = (size_t)c.code << (16 - c.bits), many = (size_t)1 << (16 - c.bits);
            if (c.bits <= 10)
                std::fill_n(begin.begin() + (first >> 6), many >> 6, Found{c.means, c.bits});
            else
                std::fill_n(rest.begin() + first, many, Found{c.means, c.bits});
        }
    }
    Found Get(uint32_t next16) const { return next16 < 512 ? rest[next16] : begin[next16 >> 6]; }
};
struct Tables
{
    Coefficients coefficients[2];
    Quick<9> coded{CODED_BLOCKS}, light{DC_SIZE_LIGHT};
    Quick<10> colour{DC_SIZE_COLOUR}, move{MOVE};
    Quick<11> further{FURTHER};
    Quick<6> kind[3]{Quick<6>(KIND_I), Quick<6>(KIND_P), Quick<6>(KIND_B)};
    Quick<2> little{MOVE_LITTLE};
    int32_t wave[8][8]; // [which wave][where], 4096 = 1
    Tables()
    {
        for (Coefficients& c : coefficients)
            c.Add(COEFFICIENTS);
        coefficients[0].Add(COEFFICIENTS_0), coefficients[1].Add(COEFFICIENTS_1);
        for (int k = 0; k < 8; k++)
            for (int n = 0; n < 8; n++)
                wave[k][n] = (int32_t)std::lround(4096 * (k ? 0.5 : std::sqrt(0.125)) * std::cos((2 * n + 1) * k * 3.14159265358979323846 / 16));
    }
};
const Tables& T()
{
    static const Tables tables;
    return tables;
}

// --- the data, bit by bit ---
// Reads ahead without using anything up; Keep says that what was read is used. Behind the end are zeros, and `empty` says that somebody took them.
struct Bits
{
    Unit& u;
    size_t at = u.bit, end = u.in.size() * 8;
    bool empty = false;
    size_t Left() const { return end > at ? end - at : 0; }
    uint32_t Peek(uint32_t n) const // 1 to 32
    {
        uint64_t v = 0;
        const size_t first = at >> 3, have = u.in.size();
        for (size_t k = 0; k < 5; k++)
            v = v << 8 | (first + k < have ? u.in[first + k] : 0);
        return (uint32_t)(v >> (40 - (at & 7) - n)) & (uint32_t)(0xFFFFFFFFull >> (32 - n));
    }
    void Skip(uint32_t n) { at += n, empty |= at > end; }
    uint32_t Get(uint32_t n)
    {
        const uint32_t v = Peek(n);
        Skip(n);
        return v;
    }
    template <int N> Found Look(const Quick<N>& table)
    {
        const Found f = table.at[Peek(N)];
        if (!f.bits)
            empty |= Left() < (size_t)N; // (perhaps it is one, when the rest is there)
        Skip(f.bits);
        return f;
    }
    void Keep()
    {
        const size_t groups = std::min(at >> 7, u.in.size() / 16);
        u.in.erase(u.in.begin(), u.in.begin() + (ptrdiff_t)groups * 16);
        u.bit = (uint32_t)(at - groups * 128);
        u.looked_at = 0;
    }
};
int64_t Wait(Unit& u, const Bits* b = nullptr) // the step is tried again later
{
    if (b)
        u.looked_at = (uint32_t)std::min(b->at >> 7, u.in.size() / 16);
    u.waits = true;
    return 0;
}
int64_t Done(Unit& u)
{
    u.busy = false, u.looked_at = 0;
    return SHORT_CYCLES;
}
int64_t Wrong(Unit& u)
{
    u.wrong = true;
    return Done(u);
}

// --- one block of 8 x 8 ---
// From waves to dots: first along the lines, then down the columns. (12 bits behind the point; 4 are kept in between.)
void ToDots(const int32_t (&waves)[64], int16_t* dots, int32_t least)
{
    const auto& wave = T().wave;
    int32_t half[64]{}, sum[64]{};
    for (int y = 0; y < 8; y++)
        for (int k = 0; k < 8; k++)
            if (const int32_t v = waves[y * 8 + k])
                for (int x = 0; x < 8; x++)
                    half[y * 8 + x] += v * wave[k][x];
    for (int k = 0; k < 8; k++)
    {
        bool any = false;
        for (int x = 0; x < 8; x++)
            half[k * 8 + x] = (half[k * 8 + x] + 128) >> 8, any |= half[k * 8 + x] != 0;
        if (any)
            for (int y = 0; y < 8; y++)
                for (int x = 0; x < 8; x++)
                    sum[y * 8 + x] += half[k * 8 + x] * wave[k][y];
    }
    for (int n = 0; n < 64; n++)
        dots[n] = (int16_t)std::clamp((sum[n] + 0x8000) >> 16, least, 255);
}
int32_t Within(int32_t v) { return std::clamp(v, -2048, 2047); }
enum class Got { ALL, TOO_LITTLE, NONSENSE };
Got Block(Unit& u, Bits& b, uint32_t which, bool alone)
{
    const Tables& t = T();
    const bool mpeg1 = u.settings >> 23 & 1, table1 = alone && !mpeg1 && (u.settings >> 21 & 1);
    const uint8_t* const order = u.settings >> 20 & 1 ? OTHER : ZIGZAG;
    const int32_t scale = u.settings >> 22 & 1 ? SCALES[u.scale] : (int32_t)u.scale * 2;
    const auto& weights = u.weights[alone ? 0 : 1];
    int32_t waves[64]{}, sum = 0;
    uint32_t n = 0;
    int32_t brightness = 0;
    const uint32_t colour = which < 4 ? 0 : which - 3;
    if (alone)
    {
        const Found size = colour ? b.Look(t.colour) : b.Look(t.light);
        int32_t change = 0;
        if (size.means)
        {
            change = (int32_t)b.Get(size.means);
            if (!(change >> (size.means - 1)))
                change -= (1 << size.means) - 1;
        }
        if (b.empty)
            return Got::TOO_LITTLE;
        brightness = (int16_t)(u.before[colour] + change);
        sum = waves[0] = Within(brightness * (8 >> (u.settings >> 16 & 3)));
        n = 1;
    }
    for (bool first = !alone;; n++, first = false)
    {
        Found f = first && b.Peek(1) ? Found{1, 1} : t.coefficients[table1].Get(b.Peek(16));
        if (!f.bits)
        {
            b.empty |= b.Left() < 16;
            return b.empty ? Got::TOO_LITTLE : Got::NONSENSE;
        }
        b.Skip(f.bits);
        if (f.means == STOP && !b.empty)
            break;
        int32_t level;
        if (f.means == ESCAPE)
        {
            n += b.Get(6);
            if (mpeg1)
            {
                level = (int8_t)b.Get(8);
                if (!(level & 0x7F))
                    level = (int32_t)b.Get(8) + 2 * level;
            }
            else
                level = (int32_t)(b.Get(12) ^ 0x800) - 0x800;
        }
        else
        {
            n += f.means >> 8, level = f.means & 0xFF;
            if (b.Get(1))
                level = -level;
        }
        if (b.empty)
            return Got::TOO_LITTLE;
        if (n > 63)
            return Got::NONSENSE;
        const int32_t sign = level > 0 ? 1 : level < 0 ? -1 : 0;
        int32_t v = (2 * level + (alone ? 0 : sign)) * weights[order[n]] * scale / 32;
        if (mpeg1 && v && !(v & 1))
            v -= sign;
        sum += waves[order[n]] = Within(v);
    }
    if (!mpeg1 && !(sum & 1))
        waves[63] ^= 1;
    if (alone)
        u.before[colour] = brightness;
    ToDots(waves, &u.square[which * 64], alone ? 0 : -256);
    return Got::ALL;
}
void ForgetBefore(Unit& u) { u.before.fill(128 << (u.settings >> 16 & 3)); }

// --- whole squares ---
void Send(Unit& u, const void* data, size_t size)
{
    if (u.out_at == u.out.size())
        u.out.clear(), u.out_at = 0;
    u.out.insert(u.out.end(), (const uint8_t*)data, (const uint8_t*)data + size);
}
const int16_t* Line(const Unit& u, int y, int half) // eight dots of brightness of the square's line y
{
    const int block = (u.fields ? y & 1 : y >> 3) * 2 + half, row = u.fields ? y >> 1 : y & 7;
    return &u.square[(size_t)(block * 64 + row * 8)];
}
using Dots = std::array<std::array<uint8_t, 4>, 256>; // red, green, blue, how much of it is seen
void SendShort(Unit& u, const Dots& dots, bool spread, bool by_number) // 16 bits a dot, or the number of the nearest of 16 colours
{
    constexpr int8_t some[4][4] = {{-4, 0, -3, 1}, {2, -2, 3, -1}, {-3, 1, -4, 0}, {3, -1, 2, -2}};
    std::array<uint16_t, 256> v;
    for (size_t n = 0; n < 256; n++)
    {
        const int more = spread ? some[n >> 4 & 3][n & 3] : 0;
        const auto five = [&](int k) { return (uint32_t)std::clamp(dots[n][(size_t)k] + more, 0, 255) >> 3; };
        v[n] = (uint16_t)(five(0) | five(1) << 5 | five(2) << 10 | (uint32_t)(dots[n][3] == 0x40) << 15);
    }
    if (!by_number)
        return Send(u, v.data(), 512);
    std::array<uint8_t, 128> numbers{};
    for (size_t n = 0; n < 256; n++)
    {
        int best = 1 << 30;
        uint32_t which = 0;
        for (uint32_t k = 0; k < 16; k++)
        {
            int far = 0;
            for (int s = 0; s < 15; s += 5)
            {
                const int d = (v[n] >> s & 31) - (u.colours[k] >> s & 31);
                far += d * d;
            }
            if (far < best)
                best = far, which = k;
        }
        numbers[n / 2] |= (uint8_t)(which << (n & 1) * 4);
    }
    Send(u, numbers.data(), 128);
}
// Brightness and colours (one value for four dots) to red, green and blue: BT.601 with the console's own whole-number steps.
void SendColours(Unit& u, const uint8_t* light, const uint8_t* blue, const uint8_t* red, bool turned)
{
    Dots dots;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++)
        {
            const int at = (y >> 1) * 8 + (x >> 1), b = blue[at] - 128, r = red[at] - 128, l = 0x95 * std::max(0, light[y * 16 + x] - 16) >> 6;
            const auto part = [&](int colour) { return (uint8_t)std::clamp((l + colour + 1) >> 1, 0, 255); };
            std::array<uint8_t, 4> d = {part(0xCC * r >> 6), part((-0x68 * r >> 6) + (-0x32 * b >> 6)), part(0x102 * b >> 6), 0x80};
            const uint8_t most = std::max({d[0], d[1], d[2]});
            if (most < u.dark[0])
                d = {};
            else if (most < u.dark[1])
                d[3] = 0x40;
            if (turned)
                d[0] ^= 0x80, d[1] ^= 0x80, d[2] ^= 0x80;
            dots[(size_t)(y * 16 + x)] = d;
        }
    if (u.order >> 27 & 1)
        SendShort(u, dots, u.order >> 26 & 1, false);
    else
        Send(u, dots.data(), sizeof dots);
}
void SendSquare(Unit& u)
{
    if (u.order >> 28 == BDEC) // numbers of 16 bits, for the program to add up
    {
        for (int y = 0; y < 16; y++)
            Send(u, Line(u, y, 0), 16), Send(u, Line(u, y, 1), 16);
        return Send(u, &u.square[256], 256);
    }
    uint8_t light[256], colour[128];
    for (int y = 0; y < 16; y++)
        for (int half = 0; half < 2; half++)
            std::copy_n(Line(u, y, half), 8, light + y * 16 + half * 8);
    std::copy_n(&u.square[256], 128, colour);
    SendColours(u, light, colour, colour + 64, u.order >> 25 & 1);
}

// --- the orders ---
enum Stage { BEGIN, HEAD, BLOCKS, CARRY, FURTHER_ON, BEHIND, ZEROS };
bool Gather(Unit& u, size_t size) // `size` bytes from the data, as many as there are; true: all there
{
    Bits b{u};
    while (u.gathered.size() < size && b.Left() >= 8)
        u.gathered.push_back((uint8_t)b.Get(8));
    b.Keep();
    return u.gathered.size() == size;
}
int64_t StepSquare(Unit& u, bool more) // IDEC, BDEC
{
    Bits b{u};
    const bool film = u.order >> 28 == IDEC, alone = film || (u.order >> 27 & 1);
    switch (u.stage)
    {
    case BEGIN:
        b.Skip(u.order & 0x3F);
        if (b.empty)
            return Wait(u, &b);
        b.Keep();
        u.scale = u.order >> 16 & 31, u.fields = !film && (u.order >> 25 & 1);
        if (film || (u.order >> 26 & 1))
            ForgetBefore(u);
        u.stage = HEAD;
        return SHORT_CYCLES;
    case HEAD: // what kind of square it is
    {
        if (film)
        {
            const Found kind = b.Look(T().kind[0]);
            const bool fields = kind.bits && (u.order >> 24 & 1) && b.Get(1);
            const uint32_t scale = kind.means & 0x10 ? b.Get(5) : u.scale;
            if (b.empty)
                return Wait(u, &b);
            if (!kind.bits)
                return Wrong(u);
            u.fields = fields, u.scale = scale, u.coded = 0x3F;
        }
        else if (alone)
            u.coded = 0x3F;
        else
        {
            const Found coded = b.Look(T().coded);
            if (b.empty)
                return Wait(u, &b);
            if (!coded.bits)
                return Wrong(u);
            u.coded = coded.means;
        }
        b.Keep();
        u.square.fill(0), u.block = 0, u.stage = BLOCKS;
        return SHORT_CYCLES;
    }
    case BLOCKS:
        for (; u.block < 6; u.block++)
        {
            if (!(u.coded >> (5 - u.block) & 1))
                continue;
            Bits one{u};
            const Got got = Block(u, one, (uint32_t)u.block, alone);
            if (got == Got::TOO_LITTLE)
                return Wait(u, &one);
            one.Keep();
            if (got == Got::NONSENSE)
                return Wrong(u);
        }
        SendSquare(u);
        u.stage = CARRY;
        return SQUARE_CYCLES;
    case CARRY: // until the rest fits into the store
        if ((u.out.size() - u.out_at) / 16 > STORE)
            return Wait(u);
        u.stage = film ? FURTHER_ON : BEHIND, u.count = 0;
        return SHORT_CYCLES;
    case FURTHER_ON: // the next square, or the end of the row
    {
        const Found f = b.Look(T().further);
        if (b.empty && (f.bits || more || b.Left() < 8 || b.Peek(8)))
            return Wait(u, &b);
        if (f.bits)
            b.Keep();
        else
            u.stage = BEHIND;
        if (f.bits && f.means < 34)
        {
            if (u.count + f.means > 1)
                ForgetBefore(u);
            u.stage = HEAD;
        }
        else if (f.means == 35)
            u.count += 33;
        return SHORT_CYCLES;
    }
    case BEHIND: // eight zeros mean that a start code comes
        if (b.Left() < 8)
            return film || more ? Wait(u, &b) : Done(u);
        if (b.Peek(8))
            return Done(u);
        b.at = (b.at + 7) & ~(size_t)7;
        b.Keep();
        u.stage = ZEROS;
        [[fallthrough]];
    default:
    {
        Bits z{u};
        while (z.Left() >= 24 && !z.Peek(24))
            z.Skip(8);
        const bool enough = z.Left() >= 24;
        const uint32_t next = z.Peek(24);
        z.Keep();
        if (!enough && more)
            return Wait(u);
        (!enough || next == 1 ? u.start_code : u.wrong) = true; // (some films end with the zeros alone)
        return Done(u);
    }
    }
}
int64_t StepCode(Unit& u) // VDEC: one code of a table
{
    Bits b{u};
    b.Skip(u.order & 0x3F);
    const Tables& t = T();
    const uint32_t picture = u.settings >> 24 & 7;
    Found f{};
    switch (u.order >> 26 & 3)
    {
    case 0: f = b.Look(t.further); break;
    case 1:
        if (picture < 4)
            f = b.Look(t.kind[std::max(picture, 1u) - 1]);
        else if (picture == 4 && b.Get(1))
            f = {1, 1};
        break;
    case 2:
        f = b.Look(t.move);
        if (f.means)
        {
            f.bits++;
            if (b.Get(1))
                f.means = (uint16_t)-f.means;
        }
        break;
    default: f = b.Look(t.little);
    }
    if (b.empty)
        return Wait(u, &b);
    b.Keep();
    u.answer = f.means | (uint32_t)f.bits << 16;
    return f.bits ? Done(u) : Wrong(u);
}
int64_t StepSquares(Unit& u) // CSC, PACK: squares that the program has put together itself
{
    const bool pack = u.order >> 28 == PACK;
    if (u.stage == CARRY)
    {
        if ((u.out.size() - u.out_at) / 16 > STORE)
            return Wait(u);
        u.stage = BEGIN;
    }
    if (u.count == (u.order & 0x7FF))
        return Done(u);
    if (!Gather(u, pack ? 1024 : 384))
        return Wait(u);
    if (pack)
    {
        Dots dots;
        std::memcpy(dots.data(), u.gathered.data(), sizeof dots);
        SendShort(u, dots, u.order >> 26 & 1, !(u.order >> 27 & 1));
    }
    else
        SendColours(u, u.gathered.data(), &u.gathered[256], &u.gathered[320], false);
    u.gathered.clear();
    u.count++, u.stage = CARRY;
    return SQUARE_CYCLES;
}
} // namespace

void Reset(Unit& u)
{
    const auto weights0 = u.weights[0], weights1 = u.weights[1];
    const auto colours = u.colours;
    u = {};
    u.weights[0] = weights0, u.weights[1] = weights1, u.colours = colours;
    ForgetBefore(u);
}
uint32_t Inside(const Unit& u) { return u.touched ? std::min((uint32_t)u.in.size() / 16, 2u) : 0; }
uint32_t Room(const Unit& u)
{
    const uint32_t have = (uint32_t)u.in.size() / 16 - std::max(Inside(u), u.looked_at);
    return have < STORE ? STORE - have : 0;
}
void Put(Unit& u, const void* groups, uint32_t count)
{
    u.in.insert(u.in.end(), (const uint8_t*)groups, (const uint8_t*)groups + count * 16);
    u.waits = false;
}
uint32_t Ready(const Unit& u) { return (uint32_t)std::min<size_t>((u.out.size() - u.out_at) / 16, STORE); }
uint32_t Take(Unit& u, void* groups, uint32_t most)
{
    const uint32_t some = std::min(most, Ready(u));
    if (some)
        std::memcpy(groups, &u.out[u.out_at], some * 16), u.out_at += some * 16, u.waits = false;
    return some;
}
void Set(Unit& u, uint32_t v)
{
    u.settings = v & 0x07F30000;
    if ((u.settings >> 16 & 3) == 3) // (there is no such exactness)
        u.settings ^= 0x20000;
}
bool Order(Unit& u, uint32_t v)
{
    u.order = v, u.last = v >> 28;
    u.wrong = u.start_code = false;
    u.stage = BEGIN, u.count = 0, u.gathered.clear(), u.looked_at = 0;
    u.busy = true, u.waits = false;
    if (u.last == BCLR || u.last == SETTH) // (what the program does next may bring data already)
        Step(u, false);
    return !u.busy;
}
uint64_t Read(const Unit& u, uint32_t which)
{
    const uint32_t inside = Inside(u), store = (uint32_t)u.in.size() / 16 - inside;
    Bits b{const_cast<Unit&>(u)}; // (it only looks)
    switch (which)
    {
    case 0: return (uint64_t)u.busy << 63 | (u.last == VDEC || u.last == FDEC ? u.answer : b.Peek(32));
    case 1:
        return u.settings | std::min(store, 15u) | Ready(u) << 4 | u.coded << 8 | (uint32_t)u.wrong << 14 | (uint32_t)u.start_code << 15 | (uint32_t)u.busy << 31;
    case 2: return u.bit | std::min(store, 15u) << 8 | inside << 16;
    default: return (uint64_t)(u.busy || b.Left() < 32) << 63 | (u.busy ? 0 : b.Peek(32));
    }
}
int64_t Step(Unit& u, bool more)
{
    if (!u.busy)
        return 0;
    const uint32_t kind = u.order >> 28;
    if (kind != BCLR && kind < SETTH)
        u.touched = true;
    switch (kind)
    {
    case BCLR:
        u.in.clear(), u.bit = u.order & 0x7F, u.touched = false;
        return Done(u);
    case IDEC: case BDEC: return StepSquare(u, more);
    case VDEC: return StepCode(u);
    case FDEC:
    {
        Bits b{u};
        b.Skip(u.order & 0x3F);
        if (b.Left() < 32)
            return Wait(u, &b);
        u.answer = b.Peek(32);
        b.Keep();
        return Done(u);
    }
    case SETIQ:
        if (u.stage == BEGIN)
        {
            Bits b{u};
            b.Skip(u.order & 0x3F);
            if (b.empty)
                return Wait(u, &b);
            b.Keep();
            u.stage = HEAD;
        }
        if (!Gather(u, 64))
            return Wait(u);
        // They always come from corner to corner, and belong to places. (Play! and PCSX2 count them by the picture's own order instead. That is the same but
        // for pictures with the other order, where it isn't what the standard says; nobody has measured what the console does then.)
        for (size_t n = 0; n < 64; n++)
            u.weights[u.order >> 27 & 1][ZIGZAG[n]] = u.gathered[n];
        return Done(u);
    case SETVQ:
        if (!Gather(u, 32))
            return Wait(u);
        std::memcpy(u.colours.data(), u.gathered.data(), 32);
        return Done(u);
    case CSC: case PACK: return StepSquares(u);
    case SETTH: u.dark[0] = u.order & 0x1FF, u.dark[1] = u.order >> 16 & 0x1FF; return Done(u);
    default: return Wrong(u); // (there is no such order)
    }
}
} // namespace ipu
