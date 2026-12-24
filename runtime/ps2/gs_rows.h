// Copyright 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Written for RecompArch: the rules for a pixel are gs.cpp's, which follow PCSX2 (see gs.h); how whole rows go through them is new.
// A part of gs.cpp, which includes it in its middle: triangles and boxes drawn a whole row at a time.
//
// WHAT THIS IS, IN PLAIN WORDS
// `Draw` in gs.cpp takes one pixel through all the tests. That is easy to follow and slow. Here each step is done for up to 128 neighbours before
// the next one begins: such loops the compiler turns into orders that do several pixels at once. Every pixel comes out as `Draw` makes it, to the bit;
// tests compare the two. What needs the pixels strictly one after the other (a shape that reads what it draws itself, say) still goes through `Draw`.
//
// Between a triangle's corners a value is a sum of whole numbers divided by the triangle's size, rounded down. Here it moves on by a fixed step from pixel to
// pixel instead: a number with 46 (depth: 64) binary places. Each step is rounded down, so the value may lag behind by up to 4,097 units of the last place. An exact
// value that isn't whole is at least 1 / size below the next whole number, and size is at most 2^33: adding those 4,097 units at the start never lifts a value
// over a whole number, and always makes up for the lag. So the whole part is the exact one.
constexpr int CHUNK = 128;
constexpr uint32_t PLACES = 46;
constexpr uint64_t LAG = 4097;
using Deep = unsigned __int128; // the depth: 64 bits before the point, 64 behind it (what is too much at the top falls off, there and back)

int64_t Down(int64_t v, int64_t by) { return v / by - (v % by < 0); } // rounded down
uint64_t Places(int64_t sum, int64_t size) // sum / size with PLACES binary places
{
    const int64_t whole = Down(sum, size);
    const uint64_t rest = (uint64_t)(sum - whole * size), first = (rest << 30) / (uint64_t)size, left = (rest << 30) % (uint64_t)size;
    return ((uint64_t)whole << PLACES) + (first << 16) + (left << 16) / (uint64_t)size;
}
Deep DeepPlaces(int64_t high, int64_t low, int64_t size) // (high * 65536 + low) / size
{
    const int64_t a = Down(high, size), under = (high - a * size) * 65536 + low, b = Down(under, size);
    const uint64_t n = (uint64_t)size, rest = (uint64_t)(under - b * size), r1 = (rest << 30) % n, r2 = (r1 << 30) % n;
    const uint64_t behind = (rest << 30) / n << 34 | (r1 << 30) / n << 4 | (r2 << 4) / n;
    return (Deep)((uint64_t)a * 65536 + (uint64_t)b) << 64 | behind;
}

// --- a row of pixels in the memory ---
struct Lines // where the pixels of one picture lie: only formats of 16 and 32 bits, and a base that begins a page
{
    const Pages::Kind* kind;
    uint32_t base, pages;
    bool half;
    void Set(uint32_t at, uint32_t width, uint32_t format)
    {
        kind = PAGES.format[format & 63].kind, base = at, pages = width >> (kind->page_x - 6);
        half = BitsSent(format) == 16;
    }
};
// Calls each(memory of the page, the table's row, first x inside the page, how many, how many were before)
template <class Each>
inline void InPages(Machine& m, const Lines& l, int32_t x, int32_t y, int n, const Each& each)
{
    const Pages::Kind& k = *l.kind;
    const uint32_t across = 1u << k.page_x;
    const uint16_t* const row = &k.at[(size_t)((uint32_t)y & ((1u << k.page_y) - 1)) << k.page_x];
    const uint32_t first = l.base / 32 + ((uint32_t)y >> k.page_y) * l.pages;
    for (int done = 0; done < n;)
    {
        const uint32_t at = (uint32_t)(x + done), in = at & (across - 1);
        const int some = std::min(n - done, (int)(across - in));
        each(&m.memory[(size_t)((first + (at >> k.page_x)) & (MEMORY / 8192 - 1)) * 8192], row + in, in, some, done);
        done += some;
    }
}
void ReadRow(Machine& m, const Lines& l, int32_t x, int32_t y, int n, uint32_t* out)
{
    InPages(m, l, x, y, n, [&](const uint8_t* p, const uint16_t* row, uint32_t in, int some, int done) {
        uint32_t* const to = out + done;
        int i = 0;
        if (l.half)
        {
            for (uint16_t v; i < some; i++)
                std::memcpy(&v, p + (row[i] >> 3), 2), to[i] = v;
            return;
        }
        if (in & 1)
            std::memcpy(to, p + (row[0] >> 3), 4), i = 1;
        for (; i + 1 < some; i += 2) // (an even pixel and the next one lie side by side)
            std::memcpy(to + i, p + (row[i] >> 3), 8);
        if (i < some)
            std::memcpy(to + i, p + (row[i] >> 3), 4);
    });
}
void WriteRow(Machine& m, const Lines& l, int32_t x, int32_t y, int n, const uint32_t* from)
{
    InPages(m, l, x, y, n, [&](uint8_t* p, const uint16_t* row, uint32_t in, int some, int done) {
        const uint32_t* const v = from + done;
        int i = 0;
        if (l.half)
        {
            for (; i < some; i++)
            {
                const uint16_t w = (uint16_t)v[i];
                std::memcpy(p + (row[i] >> 3), &w, 2);
            }
            return;
        }
        if (in & 1)
            std::memcpy(p + (row[0] >> 3), v, 4), i = 1;
        for (; i + 1 < some; i += 2)
            std::memcpy(p + (row[i] >> 3), v + i, 8);
        if (i < some)
            std::memcpy(p + (row[i] >> 3), v + i, 4);
    });
}
void FillRow(Machine& m, const Lines& l, int32_t x, int32_t y, int n, uint32_t v, uint32_t mask) // the same everywhere; mask: which bits of the words
{
    if (mask != (l.half ? 0xFFFFu : ~0u))
    {
        uint32_t some[CHUNK];
        for (int done = 0, now; done < n; done += now)
        {
            now = std::min(n - done, CHUNK);
            ReadRow(m, l, x + done, y, now, some);
            for (int i = 0; i < now; i++)
                some[i] = (some[i] & ~mask) | (v & mask);
            WriteRow(m, l, x + done, y, now, some);
        }
        return;
    }
    InPages(m, l, x, y, n, [&](uint8_t* p, const uint16_t* row, uint32_t in, int some, int) {
        int i = 0;
        if (l.half)
        {
            const uint16_t w = (uint16_t)v;
            for (; i < some; i++)
                std::memcpy(p + (row[i] >> 3), &w, 2);
            return;
        }
        const uint64_t two = v | (uint64_t)v << 32;
        if (in & 1)
            std::memcpy(p + (row[0] >> 3), &v, 4), i = 1;
        for (; i + 1 < some; i += 2)
            std::memcpy(p + (row[i] >> 3), &two, 8);
        if (i < some)
            std::memcpy(p + (row[i] >> 3), &v, 4);
    });
}

// --- the texture ---
struct Side // how a place in the texture is brought back into it: ((v, not under low, not over high) & bits) | more. All four ways of `Wrap` are that.
{
    int32_t low, high, bits, more;
    void Set(uint32_t mode, uint32_t size, uint32_t a, uint32_t b)
    {
        low = mode == 1 ? 0 : mode == 2 ? (int32_t)a : INT32_MIN, high = mode == 1 ? (int32_t)size - 1 : mode == 2 ? (int32_t)b : INT32_MAX;
        bits = mode == 0 ? (int32_t)size - 1 : mode == 3 ? (int32_t)a : -1, more = mode == 3 ? (int32_t)b : 0;
    }
    int32_t Most() const { return bits == -1 ? std::max(low, high) : bits | more; }
    int32_t operator()(int32_t v) const { return (std::max(std::min(v, high), low) & bits) | more; }
};
struct Texture
{
    Side u, v;
    const Pages::Kind* kind;
    uint32_t base, pages, format, shift, mask, how;
    int32_t scale_u, scale_v; // its size for places by S, T, Q
    bool with_alpha, by_table;
    const uint32_t* colors;   // the table's, whole
};
// The colours of the table as the texture's pixels find them, worked out when something that counts for it has changed.
const uint32_t* Colors(Machine& m, uint64_t tex0)
{
    const uint64_t key[2] = {(tex0 >> 51 & 0x3FF) | (uint64_t)m.table_changes << 16, m.reg[TEXA]};
    if (key[0] == m.colors_for[0] && key[1] == m.colors_for[1])
        return m.colors;
    m.colors_for[0] = key[0], m.colors_for[1] = key[1];
    const uint32_t first = Bits(tex0, 56, 5) * 16, colors = Bits(tex0, 51, 4);
    for (uint32_t p = 0; p < 256; p++)
        m.colors[p] = TableColor(m, first, colors, p);
    return m.colors;
}
bool Prepare(Machine& m, uint32_t context, Texture& t) // false: a kind that only `Draw` knows
{
    const uint64_t t0 = m.reg[TEX0_1 + context], c = m.reg[CLAMP_1 + context];
    t.format = Bits(t0, 20, 6), t.base = Bits(t0, 0, 14);
    const auto& f = PAGES.format[t.format];
    if (!f.kind || (t.format >= Z32 && (t.base & 31)))
        return false;
    t.kind = f.kind, t.shift = f.shift, t.mask = f.mask, t.pages = Bits(t0, 14, 6) >> (f.kind->page_x - 6);
    t.u.Set(Bits(c, 0, 2), Size(Bits(t0, 26, 4)), Bits(c, 4, 10), Bits(c, 14, 10));
    t.v.Set(Bits(c, 2, 2), Size(Bits(t0, 30, 4)), Bits(c, 24, 10), Bits(c, 34, 10));
    t.scale_u = 1 << Bits(t0, 26, 4), t.scale_v = 1 << Bits(t0, 30, 4);
    t.how = Bits(t0, 35, 2), t.with_alpha = t0 >> 34 & 1;
    t.by_table = ByTable(t.format);
    t.colors = t.by_table ? Colors(m, t0) : nullptr;
    return true;
}
void Texels(const Machine& m, const Texture& t, const int32_t* u, const int32_t* v, int n, uint32_t* out)
{
    const uint32_t px = t.kind->page_x, py = t.kind->page_y, mx = (1u << px) - 1, my = (1u << py) - 1;
    const uint16_t* const at = t.kind->at.data();
    const uint8_t* const memory = m.memory.data();
    const Side su = t.u, sv = t.v;
    for (int i = 0; i < n; i++)
    {
        const uint32_t x = (uint32_t)su(u[i]), y = (uint32_t)sv(v[i]), bit = at[(y & my) << px | (x & mx)];
        uint32_t w;
        std::memcpy(&w, memory + (((t.base + ((y >> py) * t.pages + (x >> px)) * 32) * 256 + (bit >> 5) * 4) & (MEMORY - 1)), 4);
        out[i] = w >> ((bit & 31) + t.shift) & t.mask;
    }
    if (t.by_table)
        for (int i = 0; i < n; i++)
            out[i] = t.colors[out[i]];
    else if (ColorsOf(t.format) != CT32)
        for (int i = 0; i < n; i++)
            out[i] = FromTexture(m, out[i], t.format);
}
void Places(const double* d, const double* q, int32_t scale, int n, int32_t* out) // which texel S and Q (or T and Q) mean, as in `Draw`
{
    const double by = scale;
    for (int i = 0; i < n; i++)
    {
        double v = d[i] * by / q[i];
        v = q[i] != 0 && v == v ? v : 0;
        v = v < -2147483648.0 ? -2147483648.0 : v;
        v = v > 2147483647.0 ? 2147483647.0 : v;
        const int32_t whole = (int32_t)v;
        out[i] = whole - ((double)whole > v); // (rounded down, not towards 0)
    }
}

// --- a shape's rows ---
struct Row // of up to CHUNK pixels: what a shape says about them
{
    alignas(32) uint32_t c[CHUNK];
    uint32_t z[CHUNK];
    int32_t u[CHUNK], v[CHUNK];
    uint8_t fog[CHUNK];
};
struct Shape
{
    const Attributes& a;
    Texture texture;
    Lines frame, depth;
    bool nothing; // no pixel gets through, whatever it is
};
bool Meet(uint32_t a, uint32_t a_pages, uint32_t b, uint32_t b_pages) // do two stretches of the memory (512 pages, round and round) share a page?
{
    return a_pages + b_pages > 512 || ((b - a) & 511) < a_pages || ((a - b) & 511) < b_pages;
}
// How many pages from its base on a picture takes up to this pixel, at most.
uint32_t PagesTo(const Pages::Kind& k, uint32_t pages, uint32_t x, uint32_t y) { return (y >> k.page_y) * pages + (x >> k.page_x) + 1; }
// False: this shape has to be drawn pixel by pixel. r: the pixels it may touch.
bool Prepare(Machine& m, Shape& s, const Area& r)
{
    const Attributes& a = s.a;
    s.nothing = !a.ztest || !a.pass_any() || (a.there && a.no_alpha);
    if (r.x0 >= r.x1 || r.y0 >= r.y1 || s.nothing)
        return s.nothing = true;
    if (m.one_by_one || !PAGES.format[a.format].kind)
        return false;
    s.frame.Set(a.base, a.width, a.format);
    const uint32_t x = (uint32_t)r.x1 - 1, y = (uint32_t)r.y1 - 1, first = (uint32_t)r.y0 >> s.frame.kind->page_y;
    const uint32_t from = a.base / 32 + first * s.frame.pages, count = PagesTo(*s.frame.kind, s.frame.pages, x, y) - first * s.frame.pages;
    uint32_t z_from = 0, z_count = 0;
    if (a.z())
    {
        if (!PAGES.format[a.zformat].kind)
            return false;
        s.depth.Set(a.zbase, a.width, a.zformat);
        const uint32_t z_first = (uint32_t)r.y0 >> s.depth.kind->page_y;
        z_from = a.zbase / 32 + z_first * s.depth.pages, z_count = PagesTo(*s.depth.kind, s.depth.pages, x, y) - z_first * s.depth.pages;
        if (Meet(from, count, z_from, z_count))
            return false;
    }
    if (a.texture)
    {
        Texture& t = s.texture;
        if (!Prepare(m, a.context, t))
            return false;
        const uint32_t t_from = t.base / 32, t_count = PagesTo(*t.kind, t.pages, (uint32_t)t.u.Most(), (uint32_t)t.v.Most()) + ((t.base & 31) != 0);
        if (Meet(from, count, t_from, t_count) || (a.zwrite && Meet(z_from, z_count, t_from, t_count)))
            return false;
    }
    return true;
}

void Textured(const Texture& t, const uint32_t* texel, uint32_t* color, int n) // the texture's colour with the shape's own
{
    if (t.how == 1 && t.with_alpha)
        return (void)std::memcpy(color, texel, (size_t)n * 4);
    alignas(32) uint32_t now[CHUNK];
    const uint8_t* const a = (const uint8_t*)texel;
    const uint8_t* const b = (const uint8_t*)color;
    uint8_t* const to = (uint8_t*)now;
    if (t.how == 1)
        std::memcpy(now, texel, (size_t)n * 4);
    else
        for (int i = 0; i < n * 4; i++)
        {
            const uint16_t v = (uint16_t)((uint16_t)(a[i] * b[i]) >> 7);
            to[i] = (uint8_t)(v > 255 ? 255 : v);
        }
    if (t.how >= 2) // highlight: the shape's alpha on top of the colours
        for (int i = 0; i < n; i++)
        {
            const uint32_t own = color[i] >> 24, ta = texel[i] >> 24;
            uint32_t v = 0;
            for (uint32_t k = 0; k < 24; k += 8)
                v |= std::min((now[i] >> k & 0xFF) + own, 255u) << k;
            now[i] = v | (t.how == 2 ? std::min(ta + own, 255u) : ta) << 24;
        }
    const uint32_t alpha = t.with_alpha ? 0xFF000000 : 0;
    for (int i = 0; i < n; i++)
        color[i] = (now[i] & (0xFFFFFF | alpha)) | (color[i] & 0xFF000000 & ~alpha);
}
void Blend(const Machine& m, const Attributes& a, uint32_t* color, const uint32_t* there, int n) // see `Draw`: (A - B) * C + D
{
    const uint64_t how = m.reg[ALPHA_1 + a.context];
    alignas(32) uint32_t by[CHUNK], now[CHUNK];
    static constexpr uint32_t NONE[CHUNK] = {};
    const uint32_t which = Bits(how, 4, 2), fixed = Bits(how, 32, 8) * 0x01010101u;
    for (int i = 0; i < n; i++)
        by[i] = which >= 2 ? fixed : ((which ? there[i] : color[i]) >> 24) * 0x01010101u;
    const uint32_t* const from[4] = {color, there, NONE, NONE};
    const uint8_t *const A = (const uint8_t*)from[Bits(how, 0, 2)], *const B = (const uint8_t*)from[Bits(how, 2, 2)], *const C = (const uint8_t*)by,
                  *const D = (const uint8_t*)from[Bits(how, 6, 2)];
    uint8_t* const to = (uint8_t*)now;
    // (A - B) * 128 and C * 4 fit into 16 bits each, and the upper half of their product is (A - B) * C / 128, rounded down.
    if (m.reg[COLCLAMP] & 1)
        for (int i = 0; i < n * 4; i++)
        {
            const int16_t v = (int16_t)(((int16_t)((A[i] - B[i]) * 128) * (int16_t)(C[i] * 4) >> 16) + D[i]);
            to[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        }
    else
        for (int i = 0; i < n * 4; i++)
            to[i] = (uint8_t)(((int16_t)((A[i] - B[i]) * 128) * (int16_t)(C[i] * 4) >> 16) + D[i]);
    const bool only_high = m.reg[PABE] & 1;
    for (int i = 0; i < n; i++)
    {
        const uint32_t take = only_high && !(color[i] >> 31) ? 0 : 0xFFFFFF;
        color[i] = (now[i] & take) | (color[i] & ~take);
    }
}
void DrawRow(Machine& m, const Shape& s, int32_t x, int32_t y, int n, Row& r) // `r` is used up
{
    const Attributes& a = s.a;
    alignas(32) uint32_t work[CHUNK], old[CHUNK], there[CHUNK], write[CHUNK], pass[CHUNK], deep[CHUNK];
    uint32_t* const c = r.c;
    if (a.texture)
        Texels(m, s.texture, r.u, r.v, n, work), Textured(s.texture, work, c, n);
    if (a.fog)
    {
        const uint32_t fog = Bits(m.reg[FOGCOL], 0, 24);
        for (int i = 0; i < n; i++)
        {
            const uint32_t f = r.fog[i], g = 256 - f, odd = 0xFF00FF; // (red and blue in one go: each product has 16 bits of its own)
            const uint32_t rb = (c[i] & odd) * f + (fog & odd) * g, gg = (c[i] >> 8 & 0xFF) * f + (fog >> 8 & 0xFF) * g;
            c[i] = (c[i] & 0xFF000000) | (rb >> 8 & odd) | (gg & 0xFF00);
        }
    }
    for (int i = 0; i < n; i++)
        pass[i] = deep[i] = ~0u, write[i] = ~a.keep;
    if (a.pass != 1)
    {
        const uint32_t ref = a.ref;
        const auto test = [&](auto is) {
            for (int i = 0; i < n; i++)
                work[i] = is(c[i] >> 24) ? ~0u : 0;
        };
        switch (a.pass)
        {
        case 2: test([=](uint32_t v) { return v < ref; }); break;
        case 3: test([=](uint32_t v) { return v <= ref; }); break;
        case 4: test([=](uint32_t v) { return v == ref; }); break;
        case 5: test([=](uint32_t v) { return v >= ref; }); break;
        case 6: test([=](uint32_t v) { return v > ref; }); break;
        case 7: test([=](uint32_t v) { return v != ref; }); break;
        default: std::fill_n(work, n, 0u);
        }
        const uint32_t colors_stay = a.fail == 3 ? (a.colors == CT32 ? 0x00FFFFFF : ~0u) : a.fail == 1 ? ~0u : 0, deep_stays = a.fail == 2 ? ~0u : 0;
        for (int i = 0; i < n; i++)
            pass[i] = a.fail ? ~0u : work[i], write[i] &= work[i] | colors_stay, deep[i] = work[i] | deep_stays;
    }
    ReadRow(m, s.frame, x, y, n, old);
    if (a.half)
        for (int i = 0; i < n; i++)
            there[i] = From16(old[i]) | (old[i] & 0x8000) << 16;
    else
        for (int i = 0; i < n; i++)
            there[i] = a.no_alpha ? (old[i] & 0xFFFFFF) | 0x80000000 : old[i];
    if (a.there)
        for (int i = 0; i < n; i++)
            pass[i] &= (there[i] >> 31) == (uint32_t)a.there_wanted ? ~0u : 0;
    if (a.z())
    {
        const uint32_t mask = a.zmost;
        ReadRow(m, s.depth, x, y, n, work);
        if (a.ztest == 2)
            for (int i = 0; i < n; i++)
                pass[i] &= r.z[i] >= (work[i] & mask) ? ~0u : 0;
        else if (a.ztest == 3)
            for (int i = 0; i < n; i++)
                pass[i] &= r.z[i] > (work[i] & mask) ? ~0u : 0;
        if (a.zwrite)
        {
            for (int i = 0; i < n; i++)
            {
                const uint32_t w = pass[i] & deep[i] & mask;
                work[i] = (work[i] & ~w) | (r.z[i] & w);
            }
            WriteRow(m, s.depth, x, y, n, work);
        }
    }
    uint32_t through = 0;
    for (int i = 0; i < n; i++)
        through -= pass[i], write[i] &= pass[i];
    if (!through)
        return;
    m.pixels += through;
    if (a.blend)
        Blend(m, a, c, there, n);
    const uint32_t mark = (m.reg[FBA_1 + a.context] & 1) ? 0x80000000 : 0;
    for (int i = 0; i < n; i++)
        work[i] = ((c[i] | mark) & write[i]) | (there[i] & ~write[i]);
    if (a.half)
        for (int i = 0; i < n; i++)
            work[i] = To16(work[i]);
    else if (a.no_alpha)
        for (int i = 0; i < n; i++)
            work[i] = (work[i] & 0xFFFFFF) | (old[i] & 0xFF000000);
    WriteRow(m, s.frame, x, y, n, work);
}
bool Fills(const Attributes& a) { return a.plain && a.ztest == 1; } // one colour and one depth for the whole row, and nothing to ask
void Filled(Machine& m, const Shape& s, int32_t x, int32_t y, int n, uint32_t color, uint32_t z)
{
    if (s.a.zwrite)
        FillRow(m, s.depth, x, y, n, z, s.a.zmost);
    FillRow(m, s.frame, x, y, n, color, ~0u);
    m.pixels += (uint32_t)n;
}

// --- triangles ---
struct Way // a value over a triangle: at its area's first pixel, and what it grows by to the right and down
{
    uint64_t at, right, down;
};
void TriangleRows(Machine& m, const Shape& s, const Area& r, const Vertex* const* v, const Vertex& last, int64_t size, const int64_t* first, const int64_t* right,
                  const int64_t* down, const int64_t* least)
{
    const Attributes& a = s.a;
    const auto sum = [&](const int64_t* by, auto part) { return part(*v[0]) * by[0] + part(*v[1]) * by[1] + part(*v[2]) * by[2]; };
    const auto way = [&](auto part) { return Way{Places(sum(first, part), size) + LAG, Places(sum(right, part), size), Places(sum(down, part), size)}; };
    Way color[4] = {}, fog{}, u{}, w{};
    const uint32_t flat = (uint32_t)last.rgba[0] | (uint32_t)last.rgba[1] << 8 | (uint32_t)last.rgba[2] << 16 | (uint32_t)last.rgba[3] << 24;
    if (a.smooth)
        for (int k = 0; k < 4; k++)
            color[k] = way([k](const Vertex& p) { return (int64_t)p.rgba[k]; });
    if (a.fog)
        fog = way([](const Vertex& p) { return (int64_t)p.fog; });
    if (a.texture && a.by_uv)
        u = way([](const Vertex& p) { return (int64_t)p.u; }), w = way([](const Vertex& p) { return (int64_t)p.v; });
    Deep z = 0, z_right = 0, z_down = 0;
    const bool one_z = v[0]->z == v[1]->z && v[1]->z == v[2]->z;
    if (a.z() && !one_z)
    {
        const auto deep = [&](const int64_t* by) {
            return DeepPlaces(sum(by, [](const Vertex& p) { return (int64_t)(p.z >> 16); }), sum(by, [](const Vertex& p) { return (int64_t)(p.z & 0xFFFF); }), size);
        };
        z = deep(first) + LAG, z_right = deep(right), z_down = deep(down);
    }
    const bool fill = Fills(a) && !a.smooth && (one_z || !a.z());
    const uint32_t flat_z = std::min(v[0]->z, a.zmost);
    const uint64_t row = (uint64_t)(r.x1 - r.x0);
    Row q;
    for (int32_t y = r.y0; y < r.y1 && Spend(m, row); y++)
    {
        // Which pixels of the row are inside: past the first one where a weight is large enough, before the first where another isn't any more.
        const int64_t rows = y - r.y0;
        int64_t from = 0, to = (int64_t)row, by[3];
        for (int n = 0; n < 3; n++)
        {
            by[n] = first[n] + rows * down[n];
            const int64_t lacks = least[n] - by[n];
            if (right[n] > 0)
            {
                if (lacks > 0)
                    from = std::max(from, (lacks + right[n] - 1) / right[n]);
            }
            else if (lacks > 0)
                to = 0;
            else if (right[n] < 0)
                to = std::min(to, lacks / right[n] + 1);
        }
        for (int64_t at = from; at < to; at += CHUNK)
        {
            const int n = (int)std::min<int64_t>(to - at, CHUNK);
            const int32_t x = r.x0 + (int32_t)at;
            if (fill)
            {
                Filled(m, s, x, y, n, flat, flat_z);
                continue;
            }
            const auto begin = [&](const Way& e) { return e.at + (uint64_t)rows * e.down + (uint64_t)at * e.right; };
            if (a.smooth)
            {
                uint64_t c0 = begin(color[0]), c1 = begin(color[1]), c2 = begin(color[2]), c3 = begin(color[3]);
                for (int i = 0; i < n; i++, c0 += color[0].right, c1 += color[1].right, c2 += color[2].right, c3 += color[3].right)
                    q.c[i] = (uint32_t)(c0 >> PLACES & 0xFF) | (uint32_t)(c1 >> (PLACES - 8) & 0xFF00) | (uint32_t)(c2 >> (PLACES - 16) & 0xFF0000) |
                             (uint32_t)(c3 >> (PLACES - 24) & 0xFF000000);
            }
            else
                std::fill_n(q.c, n, flat);
            if (a.z() && one_z)
                std::fill_n(q.z, n, flat_z);
            else if (a.z())
            {
                Deep d = z + z_down * (uint32_t)rows + z_right * (uint32_t)at;
                for (int i = 0; i < n; i++, d += z_right)
                    q.z[i] = std::min((uint32_t)(uint64_t)(d >> 64), a.zmost);
            }
            if (a.fog)
            {
                uint64_t f = begin(fog);
                for (int i = 0; i < n; i++, f += fog.right)
                    q.fog[i] = (uint8_t)(f >> PLACES);
            }
            if (a.texture && a.by_uv)
            {
                uint64_t f = begin(u), g = begin(w);
                for (int i = 0; i < n; i++, f += u.right, g += w.right)
                    q.u[i] = (int32_t)(f >> (PLACES + 4) & 0x3FFF), q.v[i] = (int32_t)(g >> (PLACES + 4) & 0x3FFF);
            }
            else if (a.texture)
            {
                double ds[CHUNK], dt[CHUNK], dq[CHUNK];
                const double b0 = (double)(by[0] + at * right[0]), b1 = (double)(by[1] + at * right[1]), b2 = (double)(by[2] + at * right[2]);
                const double r0 = (double)right[0], r1 = (double)right[1], r2 = (double)right[2]; // (whole numbers under 2^53: nothing is rounded)
                const double s0 = v[0]->s, s1 = v[1]->s, s2 = v[2]->s, t0 = v[0]->t, t1 = v[1]->t, t2 = v[2]->t, q0 = v[0]->q, q1 = v[1]->q, q2 = v[2]->q;
                for (int i = 0; i < n; i++)
                {
                    const double k = i, p0 = b0 + k * r0, p1 = b1 + k * r1, p2 = b2 + k * r2;
                    ds[i] = 0 + s0 * p0 + s1 * p1 + s2 * p2, dt[i] = 0 + t0 * p0 + t1 * p1 + t2 * p2, dq[i] = 0 + q0 * p0 + q1 * p1 + q2 * p2;
                }
                Places(ds, dq, s.texture.scale_u, n, q.u), Places(dt, dq, s.texture.scale_v, n, q.v);
            }
            DrawRow(m, s, x, y, n, q);
        }
    }
}

// --- boxes: everything but the place in the texture is the second corner's ---
void SpriteRows(Machine& m, const Shape& s, const Area& r, const Vertex& p0, const Vertex& p1)
{
    const Attributes& a = s.a;
    const uint32_t color = (uint32_t)p1.rgba[0] | (uint32_t)p1.rgba[1] << 8 | (uint32_t)p1.rgba[2] << 16 | (uint32_t)p1.rgba[3] << 24, z = std::min(p1.z, a.zmost);
    const int64_t w = p1.x - p0.x, h = p1.y - p0.y;
    const int width = r.x1 - r.x0;
    // u over the row, as in a triangle (both corners' u are 0 or more, and every pixel is between them)
    const int64_t size = std::abs(w) * 16, sign = w < 0 ? -1 : 1;
    uint64_t u_at = 0, u_right = 0;
    if (a.texture && a.by_uv)
        u_at = Places(sign * (p0.u * w + (p1.u - p0.u) * (int64_t)(r.x0 * 16 - p0.x)), size) + LAG, u_right = Places(sign * (p1.u - p0.u) * 16, size);
    Row q;
    for (int32_t y = r.y0; y < r.y1 && Spend(m, (uint64_t)width); y++)
    {
        if (Fills(a))
        {
            Filled(m, s, r.x0, y, width, color, z);
            continue;
        }
        const int64_t deep = y * 16 - p0.y;
        for (int at = 0; at < width; at += CHUNK)
        {
            const int n = std::min(width - at, CHUNK);
            std::fill_n(q.c, n, color), std::fill_n(q.z, n, z);
            if (a.fog)
                std::fill_n(q.fog, n, p1.fog);
            if (a.texture && a.by_uv)
            {
                uint64_t f = u_at + (uint64_t)at * u_right;
                for (int i = 0; i < n; i++, f += u_right)
                    q.u[i] = (int32_t)(f >> PLACES & 0x3FFF);
                std::fill_n(q.v, n, (int32_t)((p0.v * h + (p1.v - p0.v) * deep) / (h * 16)));
            }
            else if (a.texture)
            {
                double ds[CHUNK], dt[CHUNK], dq[CHUNK];
                const double dw = (double)w, dh = (double)h, begin = p0.s * dw, step = (double)p1.s - p0.s, off = (double)((r.x0 + at) * 16 - p0.x);
                const double t = (p0.t * dh + ((double)p1.t - p0.t) * (double)deep) * dw, all = p1.q * dw * dh;
                for (int i = 0; i < n; i++)
                    ds[i] = (begin + step * (off + (double)i * 16)) * dh, dt[i] = t, dq[i] = all;
                Places(ds, dq, s.texture.scale_u, n, q.u), Places(dt, dq, s.texture.scale_v, 1, q.v);
                std::fill_n(q.v, n, q.v[0]);
            }
            DrawRow(m, s, r.x0 + at, y, n, q);
        }
    }
}
