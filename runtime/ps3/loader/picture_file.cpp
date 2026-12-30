// SPDX-License-Identifier: GPL-3.0-or-later
#include "picture_file.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace ps3
{
namespace
{
uint32_t Big32(const uint8_t* p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
uint32_t Big16(const uint8_t* p) { return uint32_t(p[0]) << 8 | p[1]; }

// ---------------------------------------------------------------- "deflate" (RFC 1951)
struct Codes // canonical Huffman codes: how many there are of each length, and what they stand for, in order
{
    uint16_t count[16] = {}, symbol[320] = {};
    bool Set(const uint8_t* lengths, int n)
    {
        std::fill(std::begin(count), std::end(count), uint16_t(0));
        for (int k = 0; k < n; k++) count[lengths[k]]++;
        int left = 1;
        for (int length = 1; length < 16; length++)
            if ((left = left * 2 - count[length]) < 0) return false; // more codes than fit
        uint16_t at[16] = {};
        for (int length = 1; length < 15; length++) at[length + 1] = uint16_t(at[length] + count[length]);
        for (int k = 0; k < n; k++)
            if (lengths[k]) symbol[at[lengths[k]]++] = uint16_t(k);
        count[0] = 0;
        return true;
    }
};
struct Unpacker
{
    const uint8_t* in;
    size_t size, at = 0;
    std::vector<uint8_t>& out;
    size_t most;
    uint32_t held = 0;
    int bits = 0;
    bool over = false; // read behind the end

    uint32_t Bits(int n)
    {
        while (bits < n)
        {
            if (at >= size) return over = true, 0;
            held |= uint32_t(in[at++]) << bits;
            bits += 8;
        }
        const uint32_t v = held & ((1u << n) - 1);
        held >>= n, bits -= n;
        return v;
    }
    int Symbol(const Codes& c)
    {
        int code = 0, first = 0, place = 0;
        for (int length = 1; length < 16; length++)
        {
            code |= int(Bits(1));
            if (over) return -1;
            const int count = c.count[length];
            if (code - count < first) return c.symbol[place + (code - first)];
            place += count, first = (first + count) * 2, code *= 2;
        }
        return -1;
    }
    bool Block(const Codes& letters, const Codes& distances)
    {
        static constexpr uint16_t kLength[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
        static constexpr uint8_t kLengthBits[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
        static constexpr uint16_t kDistance[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
        for (;;)
        {
            const int s = Symbol(letters);
            if (s < 0) return false;
            if (s < 256)
            {
                if (out.size() >= most) return true; // (more than the picture needs)
                out.push_back(uint8_t(s));
                continue;
            }
            if (s == 256) return true;
            if (s > 285) return false;
            const size_t length = kLength[s - 257] + Bits(kLengthBits[s - 257]);
            const int d = Symbol(distances);
            if (d < 0 || d > 29) return false;
            const size_t distance = kDistance[d] + Bits(d < 2 ? 0 : d / 2 - 1);
            if (over || distance > out.size()) return false;
            for (size_t k = 0; k < length && out.size() < most; k++) out.push_back(out[out.size() - distance]);
        }
    }
    void Run()
    {
        for (bool last = false; !last && !over && out.size() < most;)
        {
            last = Bits(1);
            const uint32_t kind = Bits(2);
            if (over || kind == 3) return;
            if (kind == 0)
            {
                held = 0, bits = 0; // to the next whole byte
                if (size - at < 4) return;
                size_t n = in[at] | in[at + 1] << 8;
                at += 4;
                n = std::min({ n, size - at, most - out.size() });
                out.insert(out.end(), in + at, in + at + n);
                at += n;
                continue;
            }
            Codes letters, distances;
            uint8_t lengths[320] = {};
            int n = 288, m = 30;
            if (kind == 1)
            {
                for (int k = 0; k < 288; k++) lengths[k] = k < 144 ? 8 : k < 256 ? 9 : k < 280 ? 7 : 8;
                std::fill(lengths + 288, lengths + 318, uint8_t(5));
            }
            else
            {
                n = int(Bits(5)) + 257, m = int(Bits(5)) + 1;
                const int k = int(Bits(4)) + 4;
                static constexpr uint8_t kOrder[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
                uint8_t first[19] = {};
                for (int j = 0; j < k; j++) first[kOrder[j]] = uint8_t(Bits(3));
                Codes how;
                if (n > 286 || over || !how.Set(first, 19)) return;
                for (int j = 0; j < n + m;)
                {
                    const int s = Symbol(how);
                    if (s < 0) return;
                    if (s < 16)
                    {
                        lengths[j++] = uint8_t(s);
                        continue;
                    }
                    if (s == 16 && j == 0) return;
                    const uint8_t v = s == 16 ? lengths[j - 1] : 0;
                    const int times = s == 16 ? 3 + int(Bits(2)) : s == 17 ? 3 + int(Bits(3)) : 11 + int(Bits(7));
                    if (j + times > n + m) return;
                    for (int t = 0; t < times; t++) lengths[j++] = v;
                }
            }
            if (!letters.Set(lengths, n) || !distances.Set(lengths + n, m) || !Block(letters, distances)) return;
        }
    }
};

// ---------------------------------------------------------------- PNG
constexpr uint8_t kPngStart[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
bool IsPng(const uint8_t* f, size_t size) { return size >= 8 && !std::memcmp(f, kPngStart, 8); }
struct PngChunks
{
    const uint8_t *palette = nullptr, *alpha = nullptr;
    uint32_t colours = 0, alphas = 0;
    std::vector<uint8_t> packed;
};
bool ReadPng(const uint8_t* f, size_t size, PictureFile& to, PngChunks* all)
{
    if (size < 33 || Big32(f + 8) != 13 || std::memcmp(f + 12, "IHDR", 4)) return false;
    to.kind = PictureFile::Kind::Png;
    to.width = Big32(f + 16), to.height = Big32(f + 20), to.depth = f[24], to.colour_type = f[25], to.interlaced = f[28] == 1;
    static constexpr uint8_t kParts[7] = { 1, 0, 3, 1, 2, 0, 4 };
    if (!to.width || !to.height || to.width > kMostPictureSide || to.height > kMostPictureSide || to.colour_type > 6 || !kParts[to.colour_type] || f[26] || f[27] || f[28] > 1) return false;
    to.parts = kParts[to.colour_type];
    const uint32_t d = to.depth, c = to.colour_type;
    if (!(d == 8 || (d == 16 && c != 3) || ((d == 1 || d == 2 || d == 4) && (c == 0 || c == 3)))) return false;
    for (size_t at = 33; size - at >= 8;)
    {
        const uint32_t length = Big32(f + at);
        const uint8_t* const name = f + at + 4;
        const size_t there = std::min<size_t>(length, size - at - 8);
        const auto is = [&](const char* n) { return !std::memcmp(name, n, 4); };
        if (is("IEND")) break;
        if (is("tRNS")) to.see_through = c == 0 || c == 2 || c == 3;
        if (all)
        {
            if (is("PLTE")) all->palette = name + 4, all->colours = uint32_t(std::min<size_t>(there / 3, 256));
            if (is("tRNS")) all->alpha = name + 4, all->alphas = uint32_t(there);
            if (is("IDAT")) all->packed.insert(all->packed.end(), name + 4, name + 4 + there);
        }
        else if (is("IDAT")) break; // (what is about colours stands before)
        if (there < length || size - at - 8 - length < 4) break;
        at += 12 + size_t(length);
    }
    return true;
}
// One picture (interlaced: one of its seven) out of the unpacked bytes, its pixels put where `place` says
template <typename Place> size_t PngPass(const PictureFile& p, const PngChunks& all, const std::vector<uint8_t>& plain, size_t at, uint32_t width, uint32_t height, uint8_t* to, Place place)
{
    if (!width || !height) return at;
    const size_t bits = size_t(p.depth) * p.parts, line = (width * bits + 7) / 8, step = std::max<size_t>(bits / 8, 1);
    std::vector<uint8_t> before(line), now(line);
    for (uint32_t y = 0; y < height && at < plain.size(); y++)
    {
        const uint8_t how = plain[at++];
        const size_t there = std::min(line, plain.size() - at);
        std::fill(now.begin(), now.end(), uint8_t(0));
        std::memcpy(now.data(), plain.data() + at, there);
        at += there;
        for (size_t k = 0; k < line; k++)
        {
            const int a = k >= step ? now[k - step] : 0, b = before[k], c = k >= step ? before[k - step] : 0;
            int add = 0;
            switch (how)
            {
            case 1: add = a; break;
            case 2: add = b; break;
            case 3: add = (a + b) / 2; break;
            case 4:
            {
                const int e = a + b - c, da = std::abs(e - a), db = std::abs(e - b), dc = std::abs(e - c);
                add = da <= db && da <= dc ? a : db <= dc ? b : c;
                break;
            }
            }
            now[k] = uint8_t(now[k] + add);
        }
        for (uint32_t x = 0; x < width; x++)
        {
            uint32_t v[4] = {}; // as they stand in the file
            for (uint32_t k = 0; k < p.parts; k++)
                v[k] = p.depth == 8 ? now[x * step + k] : p.depth == 16 ? Big16(&now[x * step + 2 * k]) : now[x * bits / 8] >> (8 - bits - x * bits % 8) & ((1u << bits) - 1);
            const auto eight = [&](uint32_t k) { return uint8_t(p.depth == 16 ? v[k] >> 8 : p.depth == 8 ? v[k] : v[k] * 255 / ((1u << p.depth) - 1)); };
            uint8_t* const out = place(x, y);
            out[3] = 255;
            switch (p.colour_type)
            {
            case 0: case 4:
                out[0] = out[1] = out[2] = eight(0);
                if (p.colour_type == 4) out[3] = eight(1);
                else if (all.alphas >= 2 && v[0] == Big16(all.alpha)) out[3] = 0;
                break;
            case 3:
                for (int k = 0; k < 3; k++) out[k] = v[0] < all.colours ? all.palette[3 * v[0] + uint32_t(k)] : 0;
                if (v[0] < all.alphas) out[3] = all.alpha[v[0]];
                break;
            default:
                for (uint32_t k = 0; k < 3; k++) out[k] = eight(k);
                if (p.colour_type == 6) out[3] = eight(3);
                else if (all.alphas >= 6 && v[0] == Big16(all.alpha) && v[1] == Big16(all.alpha + 2) && v[2] == Big16(all.alpha + 4)) out[3] = 0;
            }
        }
        (void)to;
        before.swap(now);
    }
    return at;
}
bool PngPixels(const uint8_t* f, size_t size, PictureFile& p)
{
    PngChunks all;
    if (!ReadPng(f, size, p, &all) || all.packed.size() < 2) return false;
    if (p.colour_type == 3 && !all.colours) return false;
    const size_t line = (size_t(p.width) * p.depth * p.parts + 7) / 8 + 1;
    std::vector<uint8_t> plain;
    Unpacker u{ all.packed.data(), all.packed.size(), 2, plain, (line + 8) * (p.height + 8) }; // (two bytes in front, and what checks it at the end isn't looked at)
    u.Run();
    if (plain.empty()) return false;
    p.pixels.assign(size_t(p.width) * p.height * 4, 0);
    uint8_t* const to = p.pixels.data();
    if (!p.interlaced)
    {
        PngPass(p, all, plain, 0, p.width, p.height, to, [&](uint32_t x, uint32_t y) { return to + (size_t(y) * p.width + x) * 4; });
        return true;
    }
    static constexpr uint8_t kFrom[7][4] = { { 0, 0, 8, 8 }, { 4, 0, 8, 8 }, { 0, 4, 4, 8 }, { 2, 0, 4, 4 }, { 0, 2, 2, 4 }, { 1, 0, 2, 2 }, { 0, 1, 1, 2 } }; // first x, y, steps
    size_t at = 0;
    for (const auto& s : kFrom)
        at = PngPass(p, all, plain, at, (p.width + s[2] - 1 - s[0]) / s[2], (p.height + s[3] - 1 - s[1]) / s[3], to,
                     [&](uint32_t x, uint32_t y) { return to + (size_t(s[1] + y * s[3]) * p.width + s[0] + x * s[2]) * 4; });
    return true;
}

// ---------------------------------------------------------------- JPEG: one pass over the picture or several ("progressive")
constexpr uint8_t kZigzag[64] = { 0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
                                  35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 };
constexpr int kMostScans = 100; // encoders make about 10. Each goes over the whole picture, however few bytes it has: a small file could ask for hours
struct Jpeg
{
    const uint8_t* f;
    size_t size;
    PictureFile& p;
    size_t at = 2;

    uint16_t quantity[4][64] = {};
    struct Table
    {
        uint8_t count[17] = {}, symbol[256] = {};
        bool there = false;
    } dc[4] = {}, ac[4] = {};
    struct Part
    {
        uint8_t id = 0, h = 1, v = 1, q = 0, dc = 0, ac = 0;
        uint32_t wide = 0, high = 0; // in blocks, whole units
        int before = 0;
        std::vector<int16_t> blocks; // 64 numbers each
    } part[3] = {};
    int most_h = 1, most_v = 1;
    bool progressive = false, rgb = false, framed = false;
    uint32_t restart = 0;

    // bits of the scan
    uint32_t held = 0;
    int bits = 0;
    bool over = false;
    int run = 0; // blocks without anything still to come (progressive)

    int Bit()
    {
        if (!bits)
        {
            if (at >= size) return over = true, 0;
            held = f[at];
            if (held == 0xFF)
            {
                if (at + 1 >= size || f[at + 1] != 0) return over = true, 0; // a mark: the scan's data ends here
                at++;
            }
            at++;
            bits = 8;
        }
        return int(held >> --bits & 1);
    }
    int Bits(int n)
    {
        int v = 0;
        while (n--) v = v * 2 + Bit();
        return v;
    }
    int Signed(int n) // n bits; those that begin with 0 are below zero
    {
        const int v = Bits(n);
        return n && v < 1 << (n - 1) ? v - (1 << n) + 1 : v;
    }
    int Symbol(const Table& t)
    {
        int code = 0, first = 0, place = 0;
        for (int length = 1; length <= 16; length++)
        {
            code |= Bit();
            if (over) return 0;
            const int count = t.count[length];
            if (code - count < first) return t.symbol[(place + code - first) & 255];
            place += count, first = (first + count) * 2, code *= 2;
        }
        return over = true, 0;
    }

    void Block(Part& c, int16_t* b, int from, int to, int high, int low)
    {
        if (!progressive || (from == 0 && high == 0))
        {
            if (from == 0) c.before = int(uint32_t(c.before) + uint32_t(Signed(Symbol(dc[c.dc]) & 15))), b[0] = int16_t(uint32_t(c.before) << low); // (a damaged file may add up without end: it wraps)
            if (progressive) return; // (of the first number and the others one pass has only the one kind)
        }
        else if (from == 0)
        {
            if (Bit()) b[0] |= int16_t(1 << low);
            return;
        }
        const Table& t = ac[c.ac];
        if (high == 0) // the numbers for the first time
        {
            if (run) return void(run--);
            for (int k = std::max(from, 1); k <= to && !over; k++)
            {
                const int s = Symbol(t), zeros = s >> 4, n = s & 15;
                if (n)
                {
                    k += zeros;
                    const int v = Signed(n);
                    if (k <= 63) b[kZigzag[k]] = int16_t(v * (1 << low));
                }
                else if (zeros == 15) k += 15;
                else
                {
                    if (progressive) run = (1 << zeros) - 1 + (zeros ? Bits(zeros) : 0);
                    return;
                }
            }
            return;
        }
        // one more bit for each: those that are something already get it on the way
        const int one = 1 << low;
        const auto finer = [&](int16_t& v) {
            if (Bit() && !(v & one)) v = int16_t(v + (v > 0 ? one : -one));
        };
        int k = from;
        if (!run)
            for (; k <= to && !over; k++)
            {
                const int s = Symbol(t);
                int zeros = s >> 4, v = 0;
                if (s & 15) v = Bit() ? one : -one;
                else if (zeros < 15)
                {
                    run = (1 << zeros) + (zeros ? Bits(zeros) : 0);
                    break;
                }
                for (; k <= to && !over; k++)
                {
                    int16_t& now = b[kZigzag[k]];
                    if (now) finer(now);
                    else if (zeros-- == 0)
                    {
                        now = int16_t(v);
                        break;
                    }
                }
            }
        if (run)
        {
            for (; k <= to && !over; k++)
                if (int16_t& now = b[kZigzag[k]]) finer(now);
            run--;
        }
    }
    void Scan(const uint8_t* s, uint32_t length)
    {
        const uint32_t n = s[0];
        if (n < 1 || n > 3 || length < 4 + 2 * n) return;
        Part* which[3] = {};
        for (uint32_t k = 0; k < n; k++)
        {
            for (uint32_t j = 0; j < p.parts; j++)
                if (part[j].id == s[1 + 2 * k]) which[k] = &part[j];
            if (!which[k]) return;
            which[k]->dc = s[2 + 2 * k] >> 4 & 3, which[k]->ac = s[2 + 2 * k] & 3;
        }
        const int from = progressive ? s[1 + 2 * n] : 0, to = progressive ? s[2 + 2 * n] : 63, high = progressive ? s[3 + 2 * n] >> 4 : 0, low = progressive ? s[3 + 2 * n] & 15 : 0;
        if (from > to || to > 63 || low > 13 || high > 13 || (progressive && from && n != 1)) return;
        const auto start = [&] {
            for (Part& c : part) c.before = 0;
            bits = 0, run = 0, over = false;
        };
        start();
        const uint32_t unit_w = uint32_t(8 * most_h), unit_h = uint32_t(8 * most_v);
        uint32_t across = (p.width + unit_w - 1) / unit_w, down = (p.height + unit_h - 1) / unit_h;
        if (n == 1) // a scan of one part has only the blocks that are in the picture
        {
            const Part& c = *which[0];
            across = (((p.width * c.h + uint32_t(most_h) - 1) / uint32_t(most_h)) + 7) / 8;
            down = (((p.height * c.v + uint32_t(most_v) - 1) / uint32_t(most_v)) + 7) / 8;
        }
        uint32_t left = restart;
        for (uint32_t y = 0; y < down; y++)
            for (uint32_t x = 0; x < across; x++)
            {
                if (restart && !left)
                {
                    // to the mark behind this piece
                    while (at + 1 < size && !(f[at] == 0xFF && f[at + 1] != 0 && f[at + 1] != 0xFF)) at++;
                    if (at + 1 >= size || (f[at + 1] & 0xF8) != 0xD0) return;
                    at += 2;
                    start();
                    left = restart;
                }
                if (over && !restart) return;
                if (n == 1)
                {
                    if (!over) Block(*which[0], &which[0]->blocks[64 * (size_t(y) * which[0]->wide + x)], from, to, high, low);
                }
                else
                    for (uint32_t k = 0; k < n; k++)
                        for (uint32_t v = 0; v < which[k]->v; v++)
                            for (uint32_t h = 0; h < which[k]->h; h++)
                                if (!over) Block(*which[k], &which[k]->blocks[64 * (size_t(y * which[k]->v + v) * which[k]->wide + x * which[k]->h + h)], from, to, high, low);
                left -= restart != 0;
            }
    }

    bool Header(bool whole)
    {
        int scans = 0;
        if (size < 4 || f[0] != 0xFF || f[1] != 0xD8) return false;
        p.kind = PictureFile::Kind::Jpeg;
        bool jfif = false;
        while (at + 4 <= size)
        {
            if (f[at] != 0xFF || f[at + 1] == 0 || f[at + 1] == 0xFF)
            {
                at++;
                continue;
            }
            const uint8_t mark = f[at + 1];
            at += 2;
            if (mark == 0xD9) break;
            if (mark == 0x01 || (mark >= 0xD0 && mark <= 0xD8)) continue;
            const uint32_t length = Big16(f + at);
            if (length < 2 || length > size - at) break;
            const uint8_t* const s = f + at + 2;
            uint32_t n = length - 2;
            at += length;
            if (mark == 0xE0 && n >= 5 && !std::memcmp(s, "JFIF", 5)) jfif = true;
            else if (mark == 0xEE && n >= 12 && !std::memcmp(s, "Adobe", 5)) rgb = !jfif && s[11] == 0;
            else if (mark == 0xDD && n >= 2) restart = Big16(s);
            else if (mark == 0xDB)
                for (const uint8_t* t = s; n >= 65;)
                {
                    const uint32_t wide = t[0] >> 4 ? 2 : 1;
                    if (n < 1 + 64 * wide) break;
                    for (uint32_t k = 0; k < 64; k++) quantity[t[0] & 3][kZigzag[k]] = uint16_t(wide == 2 ? Big16(t + 1 + 2 * k) : t[1 + k]);
                    t += 1 + 64 * wide, n -= 1 + 64 * wide;
                }
            else if (mark == 0xC4)
                for (const uint8_t* t = s; n >= 17;)
                {
                    Table& to = (t[0] >> 4 ? ac : dc)[t[0] & 3];
                    uint32_t all = 0;
                    for (uint32_t k = 1; k <= 16; k++) all += to.count[k] = t[k];
                    if (all > 256 || n < 17 + all) return false;
                    std::memcpy(to.symbol, t + 17, all);
                    to.there = true;
                    t += 17 + all, n -= 17 + all;
                }
            else if (mark == 0xC0 || mark == 0xC1 || mark == 0xC2)
            {
                if (framed || n < 6 || s[0] != 8 || n < 6u + 3u * s[5]) return false;
                progressive = mark == 0xC2;
                p.height = Big16(s + 1), p.width = Big16(s + 3), p.parts = s[5];
                if (!p.width || !p.height || p.width > kMostPictureSide || p.height > kMostPictureSide || (p.parts != 1 && p.parts != 3)) return false;
                for (uint32_t k = 0; k < p.parts; k++)
                {
                    part[k].id = s[6 + 3 * k], part[k].h = s[7 + 3 * k] >> 4, part[k].v = s[7 + 3 * k] & 15, part[k].q = s[8 + 3 * k] & 3;
                    if (part[k].h < 1 || part[k].h > 4 || part[k].v < 1 || part[k].v > 4) return false;
                }
                if (p.parts == 1) part[0].h = part[0].v = 1;
                for (const Part& c : part) most_h = std::max<int>(most_h, c.h), most_v = std::max<int>(most_v, c.v);
                framed = true;
                if (!whole) return true;
                for (uint32_t k = 0; k < p.parts; k++)
                {
                    Part& c = part[k];
                    c.wide = (p.width + 8 * uint32_t(most_h) - 1) / (8 * uint32_t(most_h)) * c.h;
                    c.high = (p.height + 8 * uint32_t(most_v) - 1) / (8 * uint32_t(most_v)) * c.v;
                    c.blocks.assign(size_t(c.wide) * c.high * 64, 0);
                }
            }
            else if (mark >= 0xC3 && mark <= 0xCF && mark != 0xC8 && mark != 0xCC) return false; // other ways to pack, which nobody uses
            else if (mark == 0xDA)
            {
                if (!framed) return false;
                if (++scans > kMostScans) break; // (what is there so far is the picture)
                if (n >= 1) Scan(s, n);
            }
        }
        return framed;
    }

    // From frequencies to pixels, as the standard writes it: a sum of cosines along the lines, then down
    static void Pixels(const int16_t* b, const uint16_t* q, uint8_t* to, size_t pitch)
    {
        static const std::array<float, 64> kCosine = [] {
            std::array<float, 64> c;
            for (int x = 0; x < 8; x++)
                for (int u = 0; u < 8; u++) c[size_t(x * 8 + u)] = float(std::cos((2 * x + 1) * u * 3.14159265358979323846 / 16) * (u ? 0.5 : 0.35355339059327376));
            return c;
        }();
        float half[64];
        for (int v = 0; v < 8; v++)
        {
            bool only_first = true;
            for (int u = 1; u < 8; u++) only_first = only_first && !b[v * 8 + u];
            for (int x = 0; x < 8; x++)
            {
                float sum = float(b[v * 8] * q[v * 8]) * kCosine[size_t(x * 8)];
                for (int u = 1; u < 8 && !only_first; u++) sum += float(b[v * 8 + u] * q[v * 8 + u]) * kCosine[size_t(x * 8 + u)];
                half[v * 8 + x] = sum;
            }
        }
        for (int x = 0; x < 8; x++)
            for (int y = 0; y < 8; y++)
            {
                float sum = 0;
                for (int v = 0; v < 8; v++) sum += half[v * 8 + x] * kCosine[size_t(y * 8 + v)];
                to[size_t(y) * pitch + size_t(x)] = uint8_t(std::clamp(int(std::floor(sum + 128.5f)), 0, 255));
            }
    }
    bool Finish()
    {
        std::vector<uint8_t> plane[3];
        for (uint32_t k = 0; k < p.parts; k++)
        {
            Part& c = part[k];
            plane[k].resize(size_t(c.wide) * c.high * 64);
            for (uint32_t y = 0; y < c.high; y++)
                for (uint32_t x = 0; x < c.wide; x++) Pixels(&c.blocks[64 * (size_t(y) * c.wide + x)], quantity[c.q], &plane[k][(size_t(y) * c.wide * 8 + x) * 8], size_t(c.wide) * 8);
        }
        p.pixels.resize(size_t(p.width) * p.height * 4);
        // A part that was made smaller is made larger again with straight lines between the middles of its pixels
        const auto sample = [&](uint32_t k, uint32_t x, uint32_t y) {
            const Part& c = part[k];
            const size_t pitch = size_t(c.wide) * 8;
            if (c.h == most_h && c.v == most_v) return float(plane[k][y * pitch + x]);
            const uint32_t w = (p.width * c.h + uint32_t(most_h) - 1) / uint32_t(most_h), h = (p.height * c.v + uint32_t(most_v) - 1) / uint32_t(most_v);
            const float fx = std::clamp((float(x) + 0.5f) * float(c.h) / float(most_h) - 0.5f, 0.f, float(w - 1)), fy = std::clamp((float(y) + 0.5f) * float(c.v) / float(most_v) - 0.5f, 0.f, float(h - 1));
            const uint32_t x0 = uint32_t(fx), y0 = uint32_t(fy), x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
            const float a = fx - float(x0), b = fy - float(y0);
            const auto at_ = [&](uint32_t u, uint32_t v) { return float(plane[k][v * pitch + u]); };
            return (at_(x0, y0) * (1 - a) + at_(x1, y0) * a) * (1 - b) + (at_(x0, y1) * (1 - a) + at_(x1, y1) * a) * b;
        };
        const auto byte = [](float v) { return uint8_t(std::clamp(int(std::floor(v + 0.5f)), 0, 255)); };
        for (uint32_t y = 0; y < p.height; y++)
            for (uint32_t x = 0; x < p.width; x++)
            {
                uint8_t* const to = &p.pixels[(size_t(y) * p.width + x) * 4];
                to[3] = 255;
                const float a = sample(0, x, y);
                if (p.parts == 1) to[0] = to[1] = to[2] = byte(a);
                else
                {
                    const float b = sample(1, x, y), c = sample(2, x, y);
                    if (rgb) to[0] = byte(a), to[1] = byte(b), to[2] = byte(c);
                    else to[0] = byte(a + 1.402f * (c - 128)), to[1] = byte(a - 0.344136f * (b - 128) - 0.714136f * (c - 128)), to[2] = byte(a + 1.772f * (b - 128));
                }
            }
        return true;
    }
};
} // namespace

bool ReadPictureHeader(const uint8_t* file, size_t size, PictureFile& to)
{
    to = {};
    if (IsPng(file, size)) return ReadPng(file, size, to, nullptr);
    return Jpeg{ file, size, to }.Header(false);
}
bool ReadPicture(const uint8_t* file, size_t size, PictureFile& to)
{
    to = {};
    if (IsPng(file, size)) return PngPixels(file, size, to);
    Jpeg j{ file, size, to };
    return j.Header(true) && j.Finish();
}
size_t PictureFileEnd(const uint8_t* f, size_t size)
{
    if (IsPng(f, size))
    {
        for (size_t at = 8; size - at >= 12;)
        {
            const size_t length = Big32(f + at);
            if (size - at - 12 < length) return 0;
            const bool last = !std::memcmp(f + at + 4, "IEND", 4);
            at += 12 + length;
            if (last) return at;
        }
        return 0;
    }
    if (size >= 2 && f[0] == 0xFF && f[1] == 0xD8)
        for (size_t at = 2; at + 1 < size;)
        {
            if (f[at] != 0xFF || f[at + 1] == 0 || f[at + 1] == 0xFF || (f[at + 1] >= 0xD0 && f[at + 1] < 0xD9)) at++;
            else if (f[at + 1] == 0xD9) return at + 2;
            else if (at + 4 > size) return 0;
            else at += 2 + size_t(Big16(f + at + 2)); // (past what a mark holds: a small picture may be in there)
        }
    return 0;
}
} // namespace ps3
