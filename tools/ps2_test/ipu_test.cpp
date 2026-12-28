// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch.
//
// The film decoder (runtime/ps2/ipu.*). The films here are our own: a moving picture made from a formula (ps2_film.h says how), packed once with
// ffmpeg. A small player, written from the standard (ISO/IEC 13818-2), plays them the way a game does: it gives the decoder its orders one by one
// and puts the squares together itself. What comes out must look like the formula, so no picture has to be kept to compare with.
#include "ps2/hardware.h"
#include "ps2_film.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <utility>
#include <vector>

void Check(bool ok, const std::string& what); // main.cpp

namespace
{
using Bytes = std::vector<uint8_t>;
struct Picture
{
    int kind = 0;
    Bytes light, blue, red;
};
struct Film
{
    int width = 0, height = 0;
    std::vector<Picture> pictures; // in the order they are shown
    std::string trouble;
    uint32_t squares = 0, differences = 0;
};
constexpr uint32_t O_IDEC = 1u << 28, O_BDEC = 2u << 28, O_VDEC = 3u << 28, O_FDEC = 4u << 28, O_SETIQ = 5u << 28, O_CSC = 7u << 28, O_PACK = 8u << 28, O_SETTH = 9u << 28;

// The decoder with a feeder: gives it the stream from a place on, some groups at a time.
struct Feeder
{
    ipu::Unit u;
    const Bytes* data = nullptr;
    size_t next = 0;
    std::minstd_rand dice{1};
    Bytes out;
    int stuck = 0;
    Feeder() { ipu::Reset(u); }
    void From(const Bytes& d, size_t bit)
    {
        data = &d, next = bit / 128 * 16;
        ipu::Order(u, (uint32_t)(bit % 128));
    }
    bool Feed()
    {
        uint32_t some = std::min(ipu::Room(u), (uint32_t)(dice() % 5 + 1));
        bool any = false;
        for (; some && next < data->size(); some--, next += 16, any = true)
        {
            uint8_t group[16]{};
            std::memcpy(group, data->data() + next, std::min<size_t>(16, data->size() - next));
            ipu::Put(u, group, 1);
        }
        return any;
    }
    bool Do(uint32_t order)
    {
        out.clear(), stuck = 0;
        ipu::Order(u, order);
        while (u.busy && stuck < 100)
        {
            ipu::Step(u, next < data->size());
            uint8_t groups[8 * 16];
            const uint32_t got = dice() % 3 ? ipu::Take(u, groups, dice() % 8 + 1) : 0;
            out.insert(out.end(), groups, groups + got * 16);
            stuck = u.waits && !got && !Feed() ? stuck + 1 : 0;
        }
        for (uint8_t group[16]; ipu::Take(u, group, 1);)
            out.insert(out.end(), group, group + 16);
        return !u.busy && !u.wrong;
    }
    uint32_t Answer() { return (uint32_t)ipu::Read(u, 0); }
};
struct Header // the headers are read here, from the bytes
{
    const Bytes& d;
    size_t at;
    uint32_t Get(uint32_t n)
    {
        uint32_t v = 0;
        for (; n; n--, at++)
            v = v << 1 | (at >> 3 < d.size() ? d[at >> 3] >> (7 - (at & 7)) & 1 : 0);
        return v;
    }
};

struct Player
{
    const Bytes& d;
    Film film;
    Feeder f;
    Picture before, after, now;
    bool have_before = false, have_after = false, mpeg2 = false, frame_only = true;
    int kind = 0, codes[2][2]{}, whole[2]{};
    uint32_t settings = 0, skip = 0;
    int moves[2][2]{}; // [before, after][x, y]
    explicit Player(const Bytes& data) : d(data) {}

    bool Go(uint32_t order) { return f.Do(order | std::exchange(skip, 0)); }
    uint32_t Bits(uint32_t n)
    {
        if (!Go(O_FDEC))
            return 0;
        skip = n;
        return f.Answer() >> (32 - n);
    }
    static int Dot(const Bytes& p, int w, int h, int x, int y) { return p[(size_t)(std::clamp(y, 0, h - 1) * w + std::clamp(x, 0, w - 1))]; }
    static void Fetch(const Bytes& from, int w, int h, int x, int y, int mx, int my, int size, int* to, bool add)
    {
        for (int j = 0; j < size; j++)
            for (int i = 0; i < size; i++)
            {
                const int a = x + i + (mx >> 1), b = y + j + (my >> 1), hx = mx & 1, hy = my & 1;
                const int v = (Dot(from, w, h, a, b) + Dot(from, w, h, a + hx, b) + Dot(from, w, h, a, b + hy) + Dot(from, w, h, a + hx, b + hy) + 2) >> 2;
                to[j * size + i] = add ? (to[j * size + i] + v + 1) >> 1 : v;
            }
    }
    void Square(int at, uint32_t from, const int16_t* change, bool alone)
    {
        const int w = film.width, h = film.height, x = at % (w / 16) * 16, y = at / (w / 16) * 16;
        int light[256]{}, blue[64]{}, red[64]{};
        if (!alone)
            for (int which = 0, any = 0; which < 2; which++)
                if (from & (which ? 4 : 8))
                {
                    const Picture& p = which ? after : before;
                    const int mx = moves[which][0] * (whole[which] ? 2 : 1), my = moves[which][1] * (whole[which] ? 2 : 1), cx = mx / 2, cy = my / 2;
                    Fetch(p.light, w, h, x, y, mx, my, 16, light, any);
                    Fetch(p.blue, w / 2, h / 2, x / 2, y / 2, cx, cy, 8, blue, any), Fetch(p.red, w / 2, h / 2, x / 2, y / 2, cx, cy, 8, red, any);
                    any = 1;
                }
        const auto put = [&](Bytes& to, int width, int px, int py, int size, const int* base, const int16_t* more) {
            for (int j = 0; j < size; j++)
                for (int i = 0; i < size; i++)
                    to[(size_t)((py + j) * width + px + i)] = (uint8_t)std::clamp(base[j * size + i] + (more ? more[j * size + i] : 0), 0, 255);
        };
        put(now.light, w, x, y, 16, light, change);
        put(now.blue, w / 2, x / 2, y / 2, 8, blue, change ? change + 256 : nullptr), put(now.red, w / 2, x / 2, y / 2, 8, red, change ? change + 320 : nullptr);
        film.squares++;
    }
    bool Move(int which)
    {
        for (int t = 0; t < 2; t++)
        {
            if (!Go(O_VDEC | 2u << 26))
                return false;
            const int code = (int16_t)f.Answer(), size = codes[which][t] - 1, range = 16 << size;
            int by = code;
            if (size && code)
            {
                by = ((std::abs(code) - 1) << size) + (int)Bits((uint32_t)size) + 1;
                by = code < 0 ? -by : by;
            }
            int& m = moves[which][t];
            m += by;
            m = m < -range ? m + 2 * range : m >= range ? m - 2 * range : m;
        }
        return true;
    }
    bool Slice(size_t begin, int row)
    {
        f.From(d, begin), skip = 0;
        uint32_t scale = Bits(5);
        while (Bits(1))
            Bits(8);
        const int across = film.width / 16, all = across * (film.height / 16);
        int at = row * across - 1;
        bool fresh = true, reset = true;
        uint32_t last = 0;
        std::memset(moves, 0, sizeof moves);
        for (;;)
        {
            int further = 0;
            for (uint32_t v = 35; v >= 34;)
            {
                if (!Go(O_VDEC))
                    return false;
                v = f.Answer() & 0xFFFF;
                further += v == 34 ? 0 : v == 35 ? 33 : (int)v;
            }
            if (at + further >= all)
                return false;
            for (at++; --further; at++)
                if (!fresh)
                {
                    if (kind == 2)
                        std::memset(moves, 0, sizeof moves), last = 8;
                    Square(at, last, nullptr, false), reset = true;
                }
            fresh = false;
            if (!Go(O_VDEC | 1u << 26))
                return false;
            const uint32_t what = f.Answer() & 0xFFFF;
            const bool alone = what & 1;
            if (!frame_only && !alone && (what & 12))
                if (Bits(2) != 2)
                    return false; // (moves by half pictures: not in the films here)
            const bool fields = !frame_only && (what & 3) && Bits(1);
            if (what & 16)
                scale = Bits(5);
            if (kind == 2 && !(what & 8))
                std::memset(moves, 0, sizeof moves);
            if ((what & 8) && !Move(0))
                return false;
            if ((what & 4) && !Move(1))
                return false;
            if (alone)
                std::memset(moves, 0, sizeof moves);
            last = alone ? 0 : kind == 2 ? 8 : what & 12;
            const int16_t* change = nullptr;
            if (what & 3)
            {
                if (!Go(O_BDEC | (uint32_t)alone << 27 | (uint32_t)(alone && reset) << 26 | (uint32_t)fields << 25 | scale << 16) || f.out.size() != 768)
                    return false;
                change = (const int16_t*)f.out.data(), reset = false, film.differences += !alone;
            }
            if (!alone)
                reset = true;
            Square(at, last, change, alone);
            if (!change && !Go(O_FDEC))
                return false;
            if (change ? f.u.start_code : !(f.Answer() >> 9)) // (without a change nobody has looked for the row's end)
                return true;
        }
    }
    void Finish()
    {
        if (now.light.empty())
            return;
        now.kind = kind;
        if (kind == 3)
            film.pictures.push_back(now);
        else
        {
            if (have_after)
                film.pictures.push_back(after);
            have_after = true, after = now;
        }
        now = {};
    }
    void Weights(int which, size_t at)
    {
        f.From(d, at);
        if (!f.Do(O_SETIQ | (uint32_t)which << 27))
            film.trouble += " weights";
    }
    void Run()
    {
        // The weights a stream doesn't name are the standard's.
        Bytes usual;
        for (const uint8_t v : {8,  16, 16, 19, 16, 19, 22, 22, 22, 22, 22, 22, 26, 24, 26, 27, 27, 27, 26, 26, 26, 26, 27, 27, 27, 29, 29, 29, 34, 34, 34, 29,
                                29, 29, 27, 27, 29, 29, 32, 32, 34, 34, 37, 38, 37, 35, 35, 34, 35, 38, 38, 40, 40, 40, 48, 48, 46, 46, 56, 56, 58, 69, 69, 83})
            usual.push_back(v);
        usual.resize(128, 16);
        for (size_t p = 0; p + 4 < d.size() && film.trouble.empty(); p++)
        {
            if (d[p] || d[p + 1] || d[p + 2] != 1)
                continue;
            const uint32_t code = d[p + 3];
            Header h{d, (p + 4) * 8};
            if (code == 0xB3)
            {
                film.width = (int)h.Get(12), film.height = (int)h.Get(12), mpeg2 = false;
                h.Get(8 + 18 + 1 + 10 + 1);
                for (int which = 0; which < 2; which++)
                    if (h.Get(1))
                        Weights(which, h.at), h.at += 512;
                    else
                    {
                        f.From(usual, (size_t)which * 512);
                        f.Do(O_SETIQ | (uint32_t)which << 27);
                    }
            }
            else if (code == 0)
            {
                Finish();
                h.Get(10), kind = (int)h.Get(3), h.Get(16);
                settings = (uint32_t)kind << 24 | (mpeg2 ? 0 : 1u << 23), frame_only = true;
                for (int which = 0; which < 2 && kind > which + 1; which++)
                    whole[which] = (int)h.Get(1), codes[which][0] = codes[which][1] = (int)h.Get(3);
                if (kind != 3)
                    before = after, have_before = have_after;
            }
            else if (code == 0xB5)
            {
                const uint32_t which = h.Get(4);
                mpeg2 = true;
                if (which == 8)
                {
                    whole[0] = whole[1] = 0;
                    for (auto& c : codes)
                        c[0] = (int)h.Get(4), c[1] = (int)h.Get(4);
                    const uint32_t exact = h.Get(2);
                    if (h.Get(2) != 3)
                        film.trouble += " half pictures";
                    h.Get(1), frame_only = h.Get(1), h.Get(1);
                    settings = (uint32_t)kind << 24 | exact << 16 | h.Get(1) << 22;
                    settings |= h.Get(1) << 21, settings |= h.Get(1) << 20;
                }
            }
            else if (code < 0xB0)
            {
                if (now.light.empty())
                    now.light.resize((size_t)(film.width * film.height)), now.blue.resize(now.light.size() / 4), now.red.resize(now.light.size() / 4);
                ipu::Set(f.u, settings);
                if (!Slice(h.at, (int)code - 1))
                    film.trouble += " picture " + std::to_string(film.pictures.size()) + " of kind " + std::to_string(kind) + ", row " + std::to_string(code) + (f.stuck ? " stuck" : "");
            }
        }
        Finish();
        if (have_after)
            film.pictures.push_back(after);
    }
};
Film PlayFilm(Bytes data) // (also for tools)
{
    data.insert(data.end(), {0, 0, 1, 0xB7, 0, 0, 0, 0}); // the end of a film
    Player p(data);
    p.Run();
    return p.film;
}

// The picture the films were made of, dot by dot.
int Formula(int which, int x, int y, int t)
{
    if (which)
        return (int)std::lround(128 + 45 * (which == 1 ? std::sin((x + y + 2 * t) / 11.0) : std::cos((x - y + t) / 8.0)));
    const int a = x + 3 * t;
    return (int)std::lround(126 + 55 * std::sin(a / 7.0) * std::cos(y / 9.0) + ((a / 12 + y / 10) & 1 ? 22 : -22) + (((y + t) & 1) && x > 40 ? 18 : 0));
}
void TestFilms()
{
    const struct { const char* name; Bytes data; double light, colour; uint32_t differences, sum; } films[] = {
        {"the ordinary way", Bytes(std::begin(FILM_PLAIN), std::end(FILM_PLAIN)), 2.6, 1.6, 55, 1636812138u},
        {"the other tables", Bytes(std::begin(FILM_OTHER), std::end(FILM_OTHER)), 1.3, 0.9, 58, 2620479249u},
        {"MPEG-1", Bytes(std::begin(FILM_OLD), std::end(FILM_OLD)), 2.6, 1.6, 57, 3221484415u}};
    for (const auto& f : films)
    {
        const Film film = PlayFilm(f.data);
        const std::string name = std::string("a film, ") + f.name + ": ";
        Check(film.trouble.empty() && film.pictures.size() == 5 && film.squares == 80, name + std::to_string(film.pictures.size()) + " pictures, " + std::to_string(film.squares) + " squares" + film.trouble);
        double off[3]{};
        uint32_t sum = 2166136261; // the exact dots: the standard's last bit of care (what keeps rounding from adding up) shows only here
        for (int t = 0; t < (int)film.pictures.size(); t++)
            for (int which = 0; which < 3; which++)
            {
                const Picture& p = film.pictures[(size_t)t];
                const Bytes& got = which == 0 ? p.light : which == 1 ? p.blue : p.red;
                const int size = which ? 32 : 64;
                for (const uint8_t v : got)
                    sum = (sum ^ v) * 16777619;
                for (int n = 0; n < size * size; n++)
                    off[which] += std::abs(got[(size_t)n] - Formula(which, n % size, n / size, t)) / (double)(size * size) / 5;
            }
        const std::string is = std::to_string(off[0]) + ", " + std::to_string(off[1]) + ", " + std::to_string(off[2]);
        Check(off[0] < f.light && off[1] < f.colour && off[2] < f.colour && film.differences == f.differences, name + "far from what it was made of: " + is + ", squares with differences: " + std::to_string(film.differences));
        Check(sum == f.sum, name + "the exact dots: " + std::to_string(sum));
    }
}

struct Writer // bits, the first one on top
{
    Bytes d;
    size_t n = 0;
    void Put(uint32_t v, uint32_t bits)
    {
        for (; bits; bits--, n++)
        {
            if (n % 8 == 0)
                d.push_back(0);
            d.back() |= (uint8_t)((v >> (bits - 1) & 1) << (7 - n % 8));
        }
    }
};
// Where the first picture's first row of squares begins (behind the row's scale and the bit after it), its scale and its settings.
size_t FirstRow(const Bytes& d, uint32_t& scale)
{
    for (size_t p = 0;; p++)
        if (!d[p] && !d[p + 1] && d[p + 2] == 1 && d[p + 3] == 1)
            return scale = d[p + 4] >> 3, (p + 4) * 8 + 6;
}
// One order for a whole row that ends in colours, against the same squares one by one, and the colours made of them.
void TestRows()
{
    Bytes data(std::begin(FILM_PLAIN), std::end(FILM_PLAIN));
    uint32_t scale = 0;
    const size_t row = FirstRow(data, scale); // (IDEC wants the first square's kind first: it skips the bit that says "one further")
    Feeder one, many;
    for (Feeder* f : {&one, &many})
        for (int which = 0; which < 2; which++) // flat weights; the row is only compared with itself
        {
            const Bytes flat(64, 20);
            f->From(flat, 0), f->Do(O_SETIQ | (uint32_t)which << 27);
            ipu::Set(f->u, 1u << 24);
        }
    many.From(data, row);
    const bool ran = many.Do(O_IDEC | scale << 16 | 1);
    Bytes whole = many.out;
    Check(ran && many.u.start_code && whole.size() == 4096 && (ipu::Read(many.u, 3) >> 8 & 0xFFFFFF) == 1, "a row in one order: " + std::to_string(whole.size()));
    one.From(data, row);
    Bytes parts;
    uint32_t skip = 0;
    for (int n = 0; n < 4; n++)
    {
        one.Do(O_VDEC | skip), Check(one.Answer() == 0x10001, "one square further");
        one.Do(O_VDEC | 1u << 26);
        if (one.Answer() == 0x20011)
            one.Do(O_FDEC), scale = one.Answer() >> 27, skip = 5;
        one.Do(O_BDEC | 1u << 27 | (uint32_t)!n << 26 | scale << 16 | skip), skip = 0;
        const Bytes square = one.out;
        Bytes eight(384);
        for (size_t k = 0; k < 384; k++)
            eight[k] = square[k * 2];
        Feeder make;
        make.From(eight, 0), make.Do(O_CSC | 1);
        parts.insert(parts.end(), make.out.begin(), make.out.end());
    }
    Check(one.u.start_code, "the row's end behind the last square");
    Check(parts == whole, "a row in one order is the same as square by square: " + std::to_string(parts.size()));
}
void TestColours()
{
    const auto run = [](Feeder& f, const Bytes& in, uint32_t order) {
        f.From(in, 0);
        f.Do(order);
        return f.out;
    };
    // Black, white, a grey, pure red as the standard writes it; worked out by hand from the console's steps.
    const struct { uint8_t light, blue, red; uint32_t is; } known[] = {{16, 128, 128, 0x80000000}, {235, 128, 128, 0x80FFFFFF}, {126, 128, 128, 0x80808080}, {81, 90, 240, 0x800000FE}, {0, 128, 128, 0x80000000}, {255, 128, 128, 0x80FFFFFF}};
    for (const auto& k : known)
    {
        Bytes square(384, k.light);
        std::fill_n(square.begin() + 256, 64, k.blue), std::fill_n(square.begin() + 320, 64, k.red);
        Feeder f;
        const Bytes out = run(f, square, O_CSC | 1);
        uint32_t v = 0;
        if (out.size() == 1024)
            std::memcpy(&v, &out[500], 4);
        char t[64];
        std::snprintf(t, sizeof t, "%x, not %x", v, k.is);
        Check(v == k.is, std::string("a colour: ") + t);
    }
    // Every dot of brightness has its own place, four share a colour.
    Bytes square(384, 128);
    square[5 * 16 + 9] = 200, square[256 + 3 * 8 + 6] = 255;
    Feeder f;
    const Bytes out = run(f, square, O_CSC | 1);
    int odd = 0, strong = 0;
    for (size_t n = 0; n < 256; n++)
        odd += out[n * 4 + 1] > 200, strong += out[n * 4 + 2] > 200;
    Check(out.size() == 1024 && odd == 1 && out[(5 * 16 + 9) * 4 + 1] > 200 && strong == 5 && out[(6 * 16 + 12) * 4 + 2] > 200 && out[(7 * 16 + 13) * 4 + 2] > 200, "where dots lie: " + std::to_string(odd) + ", " + std::to_string(strong));
    // Dark dots are seen through.
    f.Do(O_SETTH | 0x40 | 0x90 << 16);
    Bytes grey(384, 128);
    grey[0] = 30, grey[1] = 235;
    const Bytes seen = run(f, grey, O_CSC | 1);
    Check(!seen[0] && !seen[3] && seen[7] == 0x80 && seen[11] == 0x40, "dark dots are seen through");
    f.Do(O_SETTH);
    // 16 bits a dot, with and without the pattern; and the nearest of 16 colours.
    Bytes dots;
    for (int n = 0; n < 256; n++)
        for (const uint8_t v : {(uint8_t)n, (uint8_t)100, (uint8_t)(255 - n), (uint8_t)(n & 1 ? 0x40 : 0x80)})
            dots.push_back(v);
    const Bytes plain = run(f, dots, O_PACK | 1u << 27 | 1), spread = run(f, dots, O_PACK | 3u << 26 | 1);
    const auto at = [](const Bytes& b, size_t n) { return n * 2 + 1 < b.size() ? b[n * 2] | b[n * 2 + 1] << 8 : -1; };
    Check(plain.size() == 512 && at(plain, 99) == (99 >> 3 | 100 >> 3 << 5 | 156 >> 3 << 10 | 0x8000) && at(plain, 16) == (2 | 12 << 5 | 239 >> 3 << 10), "16 bits a dot");
    Check(at(spread, 16) == ((16 + 2) >> 3 | 102 >> 3 << 5 | 241 >> 3 << 10) && at(spread, 0) == (0 | 96 >> 3 << 5 | 251 >> 3 << 10), "16 bits a dot, spread");
    Bytes table;
    for (int k = 0; k < 16; k++)
        table.push_back((uint8_t)(k * 2)), table.push_back(0);
    f.From(table, 0), f.Do(6u << 28);
    Bytes reds(1024, 0);
    for (size_t n = 0; n < 256; n++)
        reds[n * 4] = (uint8_t)n;
    const Bytes numbers = run(f, reds, O_PACK | 1);
    Check(numbers.size() == 128 && numbers[0] == 0 && numbers[8 * 7 + 7] == 0x77 && numbers[127] == 0xFF && numbers[8 * 3 + 4] == 0x33, "the nearest of 16 colours");
}
// Codes of the tables a film's program asks for one by one, and what the registers say in between.
void TestCodes()
{
    Writer w;
    w.Put(1, 3), w.Put(1, 11), w.Put(8, 11), w.Put(24, 11), w.Put(1, 1); // (three bits before) none; 33 more; 33; 1
    Feeder f;
    f.From(w.d, 3);
    Check(ipu::Read(f.u, 2) == 3 && ipu::Room(f.u) == 8, "a place in the first group");
    f.Do(O_VDEC);
    Check(f.u.wrong && (ipu::Read(f.u, 1) & 0x4000) && !f.Answer(), "a code that doesn't exist");
    f.Do(O_VDEC | 11);
    const uint32_t more = f.Answer();
    f.Do(O_VDEC);
    const uint32_t far = f.Answer();
    f.Do(O_VDEC);
    Check(more == 0xB0023 && far == 0xB0021 && f.Answer() == 0x10001 && !(ipu::Read(f.u, 1) & 0x4000) && (ipu::Read(f.u, 2) & 0x7F) == 3 + 11 + 11 + 11 + 1, "how many squares further");
    Writer m;
    m.Put(1, 1), m.Put(0b0011, 4), m.Put(0b010, 3), m.Put(0b00000011001, 11), m.Put(0, 1), m.Put(0b10, 2), m.Put(0b11, 2), m.Put(0b000011, 6), m.Put(0, 32);
    f.From(m.d, 0);
    const uint32_t want[] = {0x10000, 0x4FFFE, 0x30001, 0xBFFF0, 0x10000, 0x20001, 0x2FFFF, 0x6001A};
    const uint32_t ask[] = {2, 2, 2, 2, 3, 3, 3, 1};
    ipu::Set(f.u, 3u << 24);
    for (int n = 0; n < 8; n++)
    {
        f.Do(O_VDEC | ask[n] << 26);
        Check(f.Answer() == want[n], "a code, number " + std::to_string(n) + ": " + std::to_string(f.Answer()));
    }
}
// A square with one block written by hand: a flat grey, then coefficients that all have to be spelled out.
Writer SpelledOut(const std::vector<int>& levels, bool old)
{
    Writer w;
    for (int block = 0; block < 6; block++)
    {
        block < 4 ? w.Put(0b100, 3) : w.Put(0, 2); // as bright as before
        if (!block)
            for (const int v : levels)
            {
                w.Put(1, 6), w.Put(0, 6); // "spelled out", no zeros before it
                if (!old)
                    w.Put((uint32_t)v & 0xFFF, 12);
                else if (std::abs(v) < 128)
                    w.Put((uint32_t)v & 0xFF, 8);
                else
                    w.Put(v < 0 ? 0x80 : 0, 8), w.Put((uint32_t)v & 0xFF, 8);
            }
        w.Put(0b10, 2);
    }
    return w;
}
void TestLongCodes()
{
    const auto play = [](const Writer& w, bool old, uint32_t scale) {
        Feeder f;
        f.From(Bytes(64, 8), 0), f.Do(O_SETIQ);
        ipu::Set(f.u, 1u << 24 | (uint32_t)old << 23);
        f.From(w.d, 0);
        const bool through = f.Do(O_BDEC | 3u << 26 | scale << 16);
        return through && f.out.size() == 768 ? f.out : Bytes();
    };
    // Both ways to write a big number mean the same. (Odd numbers with an odd sum, so that neither standard's rounding changes one.)
    const std::vector<int> some = {201, -151, 3};
    const Bytes now = play(SpelledOut(some, false), false, 1), before = play(SpelledOut(some, true), true, 1);
    int16_t dots[2] = {};
    if (!now.empty())
        std::memcpy(dots, now.data(), 4);
    Check(!now.empty() && now == before && dots[0] != dots[1], "numbers spelled out, in both standards");
    // A block can be longer than what the decoder and its store hold together: it reads on while more comes.
    std::vector<int> all;
    for (int n = 0; n < 63; n++)
        all.push_back(n & 1 ? -5 : 7);
    const Writer longest = SpelledOut(all, false);
    Check(longest.n > 10 * 128 + 200 && !play(longest, false, 1).empty(), "a block of " + std::to_string(longest.n) + " bits");
}
// Some films end with zeros and no start code. Only when no more is to come does that count as the end.
void TestLastZeros()
{
    Writer w = SpelledOut({}, false);
    w.Put(0, 32 - w.n % 8);
    for (const uint32_t kind : {O_BDEC, O_IDEC})
    {
        Writer d;
        if (kind == O_IDEC)
            d.Put(1, 1);
        for (size_t n = 0; n < w.n; n++)
            d.Put(w.d[n / 8] >> (7 - n % 8) & 1, 1);
        d.d.resize(16);
        ipu::Unit u;
        ipu::Reset(u), ipu::Set(u, 1u << 24), ipu::Order(u, 0), ipu::Put(u, d.d.data(), 1);
        ipu::Order(u, kind | 3u << 26 | 1u << 16);
        uint8_t groups[128];
        for (int n = 0; n < 200; n++)
            ipu::Step(u, true), ipu::Take(u, groups, 8);
        const bool waits = u.busy && u.waits;
        ipu::Step(u, false);
        for (int n = 0; n < 5 && u.busy; n++)
            ipu::Step(u, false);
        Check(waits && !u.busy && u.start_code && !u.wrong, "zeros at the end of a film: " + std::to_string(waits) + std::to_string(u.busy));
    }
}
// Through the registers, as a program does it: a list brings the film in two pieces, another transfer carries the colours away.
void TestRegisters()
{
    using namespace hw;
    std::vector<uint8_t> ram(32u << 20), scratch(16u << 10), vu_memory(0x10000);
    vu::Machine vu[2];
    Machine h;
    vu::Reset(vu[0], 0, &vu_memory[0x4000], &vu_memory[0]), vu::Reset(vu[1], 1, &vu_memory[0xC000], &vu_memory[0x8000]);
    vu[0].other = &vu[1];
    hw::Reset(h, ram.data(), scratch.data(), &vu[0], &vu[1]);
    int64_t now = 0;
    const auto put = [&](uint32_t a, uint32_t v) { Run(h, now), Write(h, a, &v, 4), now += 20; };
    const auto get = [&](uint32_t a) { uint64_t v = 0; Run(h, now), Read(h, a, &v, 8), now += 20; return v; };
    constexpr uint32_t CMD = 0x10002000, CTRL = 0x10002010, BP = 0x10002020, FROM = 0x1000B000, TO = 0x1000B400;
    Bytes data(std::begin(FILM_PLAIN), std::end(FILM_PLAIN));
    data.resize((data.size() + 15) & ~15u);
    std::memcpy(&ram[0x10000], data.data(), data.size());
    uint32_t scale = 0;
    const size_t row = FirstRow(data, scale);
    const uint32_t groups = (uint32_t)data.size() / 16, first = (uint32_t)(row / 128), half = first + 5;
    const uint32_t list[8] = {(half - first) | 3u << 28, 0x10000 + first * 16, 0, 0, groups - half, 0x10000 + half * 16, 0, 0}; // REF, REFE
    std::memcpy(&ram[0x8000], list, 32);
    put(0x1000E000, 1), put(CTRL, 1u << 30), put(0x1000F000, 0xFFFF);
    // The weights by hand, straight into the store.
    for (int k = 0; k < 4; k++)
    {
        const Bytes flat(16, 20);
        Run(h, now), Write(h, 0x10007010, flat.data(), 16);
    }
    Check((get(CTRL) & 15) == 4 && get(BP) == 0x400, "four groups in the store");
    put(CMD, O_SETIQ), now += 1000;
    Check(!(get(CTRL) >> 31) && (get(0x1000F000) & 0x100) && !(get(CTRL) & 15), "an order is through, and says so");
    put(0x1000F000, 0x100), put(CTRL, 1u << 24), put(CMD, (uint32_t)(row % 128)); // BCLR
    put(TO + 0x20, 0), put(TO + 0x30, 0x8000), put(TO, 0x105);
    put(FROM + 0x10, 0x40000), put(FROM + 0x20, 256), put(FROM, 0x100);
    put(0x1000F000, 0x100), put(CMD, O_IDEC | scale << 16 | 1);
    Check((get(CTRL) >> 31) && get(CMD) >> 63 && !(get(0x1000F000) & 0x100), "it is at work");
    now += 100000;
    const uint64_t ctrl = get(CTRL);
    Feeder same;
    const Bytes flat(64, 20);
    same.From(flat, 0), same.Do(O_SETIQ), ipu::Set(same.u, 1u << 24), same.From(data, row), same.Do(O_IDEC | scale << 16 | 1);
    Check(!(ctrl >> 31) && (ctrl & 0x8000) && !(get(FROM) & 0x100) && !get(FROM + 0x20) && get(FROM + 0x10) == 0x41000 && (get(0x1000E010) & 8) && same.out.size() == 4096 && !std::memcmp(&ram[0x40000], same.out.data(), 4096),
          "a row through both transfers");
    // The program stops the transfer that brings data, and can tell how far the film was read: what is left in the store counts back.
    const uint64_t bp = get(BP), chcr = get(TO);
    Check((chcr & 0x100) || get(TO + 0x20) == 0, "the transfer waits for room");
    put(TO, (uint32_t)chcr & ~0x100u);
    const size_t place = (size_t)(get(TO + 0x10) - 0x10000) * 8 - ((bp >> 8 & 15) + (bp >> 16 & 3)) * 128 + (bp & 127);
    Check(place + 24 <= data.size() * 8 && !data[place / 8] && !data[place / 8 + 1] && data[place / 8 + 2] == 1, "where it is in the film: " + std::to_string(place) + ", " + std::to_string(bp));
    // An order that waits at the end of the film goes on when the transfer is stopped.
    Writer last = SpelledOut({}, false);
    last.d.resize(16), std::memcpy(&ram[0x9000], last.d.data(), 16);
    put(CMD, 0), put(TO + 0x10, 0x9000), put(TO + 0x20, 1), put(TO, 0x100), put(FROM + 0x10, 0x50000), put(FROM + 0x20, 48), put(FROM, 0x100), put(CMD, O_BDEC | 3u << 26 | 1u << 16);
    now += 20000;
    Check(!(get(CTRL) >> 31) && !(get(FROM) & 0x100) && (get(CTRL) & 0x8000), "the last square of a film, with nothing but zeros behind it");
    put(FROM + 0x20, 0), put(0x1000E010, 8), put(FROM, 0x100);
    Check(!(get(FROM) & 0x100) && (get(0x1000E010) & 8), "a transfer of nothing is over at once");
}
// Broken films: whatever comes, every order ends or waits, and nothing is read or written where it doesn't belong (for the sanitizers).
void TestBrokenFilms()
{
    std::minstd_rand dice(7);
    uint32_t through = 0;
    for (int round = 0; round < 3000; round++)
    {
        Bytes d(std::begin(FILM_OTHER), std::end(FILM_OTHER));
        for (uint32_t n = dice() % 40; n; n--)
            d[dice() % d.size()] = (uint8_t)dice();
        if (round % 3 == 0)
            for (uint8_t& b : d)
                b = (uint8_t)(dice() >> 8);
        Feeder f;
        f.dice.seed((uint32_t)round + 1);
        ipu::Set(f.u, (uint32_t)dice() << 8 ^ (uint32_t)dice());
        f.From(d, dice() % (d.size() * 8));
        for (int k = 0; k < 6; k++)
        {
            const uint32_t order = (uint32_t)dice() << 16 ^ (uint32_t)dice();
            f.Do((order & 0x0FFFF03F) | (dice() % 9 + 1) << 28);
            through += !f.u.busy;
            Check(f.out.size() < 4u << 20 && f.u.in.size() <= 64 * 16, "a broken film stays small");
        }
    }
    Check(through > 9000, "broken films: orders that ended: " + std::to_string(through));
}
} // namespace
void TestIpu()
{
    TestFilms();
    TestRows();
    TestColours();
    TestCodes();
    TestLongCodes();
    TestLastZeros();
    TestRegisters();
    TestBrokenFilms();
}
