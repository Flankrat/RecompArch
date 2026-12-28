// SPDX-License-Identifier: GPL-3.0-or-later
// dc_draw.cpp: draws a scene pixel by pixel into the console's video memory, and shows video memory
// as a picture. It is the reference for renderers on a graphics card and gives the same pixels on every machine (nothing but +, -,
// *, / and comparisons on floats, rounded to nearest), however many threads share the work: each draws some rows of the picture, and
// no dot depends on another one.
//
// What the chip does per pixel: the nearest opaque or punch-through surface wins; see-through surfaces
// are then blended over it from back to front, sorted for every pixel (unless the program says it has
// sorted them). A shadow volume is a closed shape that isn't drawn: a dot of a surface is inside when an odd number of the volume's
// triangles lies in front of it. Inside, the surface is darker (register 0074), or takes the second set of colours and textures the
// program sent with it. Left out so far: bump maps, mip levels below the first, the second accumulation buffer.
#ifdef __clang__
#pragma STDC FENV_ACCESS ON         // DcDraw switches the PC's rounding and back: no sum may slip out in between
#endif
#include <algorithm>
#include <array>
#include <cstring>

#include "dreamcast/dc_machine.h"
#include "dreamcast/dc_workers.h"

namespace
{
constexpr uint32_t PVR_PARAM_BASE = 0x20, PVR_REGION_BASE = 0x2C, PVR_FB_R_CTRL = 0x44, PVR_FB_W_CTRL = 0x48, PVR_FB_W_STRIDE = 0x4C,
                   PVR_FB_R_START = 0x50, PVR_FB_R_SIZE = 0x5C, PVR_FB_W_START = 0x60, PVR_CLIP_X = 0x68, PVR_CLIP_Y = 0x6C,
                   PVR_BACK_Z = 0x88, PVR_BACK = 0x8C, PVR_SORT = 0x98, PVR_FOG_TABLE_COLOUR = 0xB0, PVR_FOG_VERTEX_COLOUR = 0xB4,
                   PVR_FOG_DENSITY = 0xB8, PVR_STRIDE = 0xE4, PVR_VIDEO = 0xE8, PVR_PALETTE_FORM = 0x108, PVR_PUNCH_ALPHA = 0x11C,
                   PVR_SHADOW = 0x74, PVR_PARAM_CFG = 0x7C, PVR_FOG_TABLE = 0x200, PVR_PALETTE = 0x1000;

struct Colour { float a, r, g, b; };

float Clamp1(float f) { return f > 0 ? (f < 1 ? f : 1) : 0; }
int ToByte(float f) { return int(Clamp1(f) * 255.0f + 0.5f); }

// The picture, for all threads. Each only touches its own rows.
struct Picture
{
    int w, h;
    std::vector<Colour> colour;
    std::vector<float> depth;
    std::vector<int> head, crossed;                 // where a dot's list of Fragment or Crossing begins; -1: it has none
    std::vector<Colour> inside;                     // solid surfaces: how the dot would look inside a volume, where one crosses it
};
struct Area { int x0, y0, x1, y1; };
// What one thread needs to draw its rows
struct Canvas
{
    const DcMachine& m;
    const int w;
    std::vector<Colour>& colour;
    std::vector<float>& depth;
    struct Fragment { float z; uint32_t order; uint32_t tsp; Colour c; int next; };
    std::vector<Fragment> fragments;
    std::vector<int>& head;
    // Where the volumes' triangles lie in front of or behind a dot: for each dot a list, the last one sent first
    struct Crossing { float z; uint32_t volume; int next; };
    std::vector<Crossing> crossings;
    std::vector<int>& crossed;
    bool volumes = false;                           // this list has some: `crossed` counts
    std::vector<uint8_t> kinds;                     // of each volume: 1 or 2 (dc_ta.h), and 4 when any triangle in front is enough
    std::vector<Colour>& inside;
    Area area;                                      // where triangles may draw right now
    const size_t share;                             // of DC_FRAGMENT_LIMIT, for this thread
    bool full = false;                              // it is used up: this area must be done in smaller parts
    Canvas(const DcMachine& machine, Picture& p, const Area& rows, size_t share_)
        : m(machine), w(p.w), colour(p.colour), depth(p.depth), head(p.head), crossed(p.crossed), inside(p.inside), area(rows), share(share_) {}
    // (one dot alone may use all of it: then it always fits)
    size_t limit() const { return (area.x1 - area.x0) * (area.y1 - area.y0) > 1 ? share : DC_FRAGMENT_LIMIT; }
    uint32_t reg(uint32_t at) const { return m.pvr[at / 4]; }
};

// ---- textures
constexpr std::array<uint32_t, 1024> SPREAD = [] {      // bits 0123 to positions 0 2 4 6
    std::array<uint32_t, 1024> out{};
    for (uint32_t v = 0; v < 1024; v++)
        for (int i = 0; i < 10; i++) out[v] |= (v >> i & 1) << (2 * i);
    return out;
}();
uint32_t Spread(uint32_t v) { return SPREAD[v & 1023]; }
// 0 to TOP as 0 to 1
template <uint32_t TOP> constexpr std::array<float, TOP + 1> PART = [] {
    std::array<float, TOP + 1> out{};
    for (uint32_t i = 0; i <= TOP; i++) out[i] = float(i) / float(TOP);
    return out;
}();
// Where a texel lies in a "twiddled" texture: the bits of v and u take turns, v first; what one side
// has more than the other goes on top
uint32_t Twiddle(uint32_t u, uint32_t v, uint32_t w, uint32_t h)
{
    const uint32_t side = std::min(w, h), mask = side - 1;
    const uint32_t square = Spread(v & mask) | Spread(u & mask) << 1;
    return square + (w > h ? u / side : v / side) * side * side;
}
Colour From16(uint32_t v, int form)
{
    switch (form)
    {
    case 0: return {float(v >> 15 & 1), PART<31>[v >> 10 & 31], PART<31>[v >> 5 & 31], PART<31>[v & 31]};
    case 1: return {1, PART<31>[v >> 11 & 31], PART<63>[v >> 5 & 63], PART<31>[v & 31]};
    default: return {PART<15>[v >> 12 & 15], PART<15>[v >> 8 & 15], PART<15>[v >> 4 & 15], PART<15>[v & 15]};
    }
}
Colour From32(uint32_t v)
{
    return {PART<255>[v >> 24], PART<255>[v >> 16 & 255], PART<255>[v >> 8 & 255], PART<255>[v & 255]};
}

struct Texture
{
    const Canvas& c;
    uint32_t at, book, w, h, stride, tsp;           // book: a compressed texture's 256 blocks
    int form;
    bool vq, twiddled, strided;
    uint32_t bank = 0;
    Texture(const Canvas& canvas, uint32_t tsp_, uint32_t tcw) : c(canvas), tsp(tsp_)
    {
        w = 8u << (tsp >> 3 & 7), h = 8u << (tsp & 7);
        form = int(tcw >> 27 & 7);
        vq = tcw >> 30 & 1;
        const bool palette = form == 5 || form == 6;
        twiddled = palette || !(tcw >> 26 & 1);
        strided = !twiddled && (tcw >> 25 & 1);
        stride = strided ? (c.reg(PVR_STRIDE) & 31) * 32 : w;
        at = book = (tcw & 0x1FFFFF) << 3;          // (the book stays in front of all sizes, whichever is used)
        if (palette) bank = form == 5 ? (tcw >> 21 & 63) << 4 : (tcw >> 25 & 3) << 8;
        if ((tcw >> 31) && twiddled)                // smaller copies lie before the full size one
        {
            h = w;
            uint32_t texels = 0;
            for (uint32_t s = w / 2; s; s /= 2) texels += s * s;
            // (a few texels stand in front, so that every size starts at an address of its own)
            at += vq ? (texels / 4 + 1) : form == 5 ? (texels + 3) / 2 : form == 6 ? texels + 3 : texels * 2 + 6;
        }
    }
    uint32_t read16(uint32_t a) const { a &= 0x7FFFFE; return c.m.vram[a] | c.m.vram[a + 1] << 8; }
    uint32_t texel16(uint32_t u, uint32_t v) const
    {
        if (vq)                                     // a book of 256 blocks of 2x2 texels, then one byte a block
        {
            const uint32_t i = twiddled ? Twiddle(u / 2, v / 2, w / 2, h / 2) : (v / 2) * (stride / 2) + u / 2;
            const uint32_t block = c.m.vram[(at + 2048 + i) & 0x7FFFFF];
            return read16(book + block * 8 + ((v & 1) | (u & 1) << 1) * 2);
        }
        return read16(at + (twiddled ? Twiddle(u, v, w, h) : v * stride + u) * 2);
    }
    Colour palette(uint32_t i) const
    {
        const uint32_t v = c.m.pvr[(PVR_PALETTE + (i & 1023) * 4) / 4], f = c.reg(PVR_PALETTE_FORM) & 3;
        return f == 3 ? From32(v) : From16(v & 0xFFFF, int(f));
    }
    Colour texel(int u, int v) const
    {
        auto wrap = [](int x, int size, bool clamp, bool flip) {
            if (clamp) return std::clamp(x, 0, size - 1);
            const int t = x & (size - 1);
            return flip && (x & size) ? size - 1 - t : t;
        };
        u = wrap(u, int(w), tsp >> 16 & 1, tsp >> 18 & 1);
        v = wrap(v, int(h), tsp >> 15 & 1, tsp >> 17 & 1);
        switch (form)
        {
        case 3:                                     // two texels share their colour difference
        {
            const uint32_t y0 = texel16(uint32_t(u) & ~1u, uint32_t(v)), y1 = texel16(uint32_t(u) | 1, uint32_t(v));
            const float y = float((u & 1 ? y1 : y0) >> 8), cb = float(int(y0 & 255) - 128), cr = float(int(y1 & 255) - 128);
            return {1, Clamp1((y + cr * 1.375f) / 255.0f), Clamp1((y - cb * 0.34375f - cr * 0.6875f) / 255.0f), Clamp1((y + cb * 1.71875f) / 255.0f)};
        }
        case 5:
        {
            const uint32_t i = Twiddle(uint32_t(u), uint32_t(v), w, h);
            return palette(bank | (c.m.vram[(at + i / 2) & 0x7FFFFF] >> (i & 1 ? 4 : 0) & 15));
        }
        case 6: return palette(bank | c.m.vram[(at + Twiddle(uint32_t(u), uint32_t(v), w, h)) & 0x7FFFFF]);
        case 0: case 1: case 2: return From16(texel16(uint32_t(u), uint32_t(v)), form);
        default: return {1, 1, 1, 1};
        }
    }
    Colour sample(float u, float v) const
    {
        auto whole = [](float f) { const int i = int(f); return f < float(i) ? i - 1 : i; };
        auto sane = [](float f) { return f > -65536.0f && f < 65536.0f ? f : 0.0f; };
        const float x = sane(u * float(w)), y = sane(v * float(h));
        if (!(tsp >> 13 & 3)) return texel(whole(x), whole(y));
        const float x0 = x - 0.5f, y0 = y - 0.5f;
        const int iu = whole(x0), iv = whole(y0);
        const float fu = x0 - float(iu), fv = y0 - float(iv);
        const Colour a = texel(iu, iv), b = texel(iu + 1, iv), d = texel(iu, iv + 1), e = texel(iu + 1, iv + 1);
        auto mix = [&](float p, float q, float r, float s) { return (p * (1 - fu) + q * fu) * (1 - fv) + (r * (1 - fu) + s * fu) * fv; };
        return {mix(a.a, b.a, d.a, e.a), mix(a.r, b.r, d.r, e.r), mix(a.g, b.g, d.g, e.g), mix(a.b, b.b, d.b, e.b)};
    }
};

// ---- one pixel
float FogAmount(const Canvas& c, float z)           // from the table: 128 steps over distance 1/256 to 1
{
    const uint32_t density = c.reg(PVR_FOG_DENSITY);
    float scale = float(density >> 8 & 255) / 128.0f;
    for (int e = int8_t(density & 255); e > 0; e--) scale *= 2;
    for (int e = int8_t(density & 255); e < 0; e++) scale /= 2;
    float w = z * scale;
    w = w > 1 ? (w < 255.9999f ? w : 255.9999f) : 1;
    int e = 0;
    while (w >= 2) w /= 2, e++;
    const float place = (w - 1) * 16;
    const int i = int(place);
    const uint32_t entry = c.reg(PVR_FOG_TABLE + uint32_t(e * 16 + i) * 4);
    const float f = place - float(i), near_value = float(entry >> 8 & 255), next = float(entry & 255);
    return (near_value * (1 - f) + next * f) / 255.0f;
}

Colour Shade(const Canvas& c, const DcBatch& b, uint32_t tsp, const Texture* tex, const float base[4], const float offset[4], float u, float v, float z)
{
    Colour p = {(tsp >> 20 & 1) ? base[0] : 1.0f, base[1], base[2], base[3]};
    if (tex)
    {
        Colour t = tex->sample(u, v);
        if (tsp >> 19 & 1) t.a = 1;
        switch (tsp >> 6 & 3)
        {
        case 0: p = t; break;
        case 1: p = {t.a, p.r * t.r, p.g * t.g, p.b * t.b}; break;
        case 2: p = {p.a, t.r * t.a + p.r * (1 - t.a), t.g * t.a + p.g * (1 - t.a), t.b * t.a + p.b * (1 - t.a)}; break;
        case 3: p = {p.a * t.a, p.r * t.r, p.g * t.g, p.b * t.b}; break;
        }
        if (b.has_offset()) p.r = Clamp1(p.r + offset[1]), p.g = Clamp1(p.g + offset[2]), p.b = Clamp1(p.b + offset[3]);
    }
    const uint32_t fog = tsp >> 22 & 3;
    if (fog != 2)
    {
        const Colour f = From32(c.reg(fog == 1 ? PVR_FOG_VERTEX_COLOUR : PVR_FOG_TABLE_COLOUR));
        const float k = fog == 1 ? (b.has_offset() ? offset[0] : 0) : FogAmount(c, z);
        if (fog == 3) p = {k, f.r, f.g, f.b};
        else p.r = p.r * (1 - k) + f.r * k, p.g = p.g * (1 - k) + f.g * k, p.b = p.b * (1 - k) + f.b * k;
    }
    return p;
}

Colour Blend(uint32_t tsp, Colour s, Colour d)
{
    // the two that nearly every surface uses, without the choices below: replace, and see-through by the surface's alpha
    if (tsp >> 26 == (1 << 3 | 0)) return {Clamp1(s.a), Clamp1(s.r), Clamp1(s.g), Clamp1(s.b)};
    if (const float k = 1 - s.a; tsp >> 26 == (4 << 3 | 5))
        return {Clamp1(s.a * s.a + d.a * k), Clamp1(s.r * s.a + d.r * k), Clamp1(s.g * s.a + d.g * k), Clamp1(s.b * s.a + d.b * k)};
    auto factor = [&](uint32_t mode, Colour other) -> Colour {
        switch (mode)
        {
        case 0: return {0, 0, 0, 0};
        case 1: return {1, 1, 1, 1};
        case 2: return other;
        case 3: return {1 - other.a, 1 - other.r, 1 - other.g, 1 - other.b};
        case 4: return {s.a, s.a, s.a, s.a};
        case 5: return {1 - s.a, 1 - s.a, 1 - s.a, 1 - s.a};
        case 6: return {d.a, d.a, d.a, d.a};
        default: return {1 - d.a, 1 - d.a, 1 - d.a, 1 - d.a};
        }
    };
    const Colour fs = factor(tsp >> 29 & 7, d), fd = factor(tsp >> 26 & 7, s);
    return {Clamp1(s.a * fs.a + d.a * fd.a), Clamp1(s.r * fs.r + d.r * fd.r), Clamp1(s.g * fs.g + d.g * fd.g), Clamp1(s.b * fs.b + d.b * fd.b)};
}

bool Nearer(uint32_t mode, float z, float old)
{
    switch (mode)
    {
    case 0: return false;
    case 1: return z < old;
    case 2: return z == old;
    case 3: return z <= old;
    case 4: return z > old;
    case 5: return z != old;
    case 6: return z >= old;
    default: return true;
    }
}

enum Pass { Opaque, Punch, Sorted, InOrder };

// Whether a surface at depth z is inside the volumes there. One after the other, as they were sent: a volume of kind 1 adds what is
// inside it, one of kind 2 takes it away again. (That is how the chip's bit for a dot goes on through the list, from Flycast's
// SetMVS_Mode, core/rend/gles/gldraw.cpp; facts only, no code of it is here.)
bool Inside(const Canvas& c, size_t dot, float z)
{
    int i = c.volumes ? c.crossed[dot] : -1;
    // From the last volume to the first: the first of them, going back, that this depth is inside of decides
    while (i >= 0)
    {
        const uint32_t volume = c.crossings[size_t(i)].volume, kind = c.kinds[volume];
        uint32_t in_front = 0;
        for (; i >= 0 && c.crossings[size_t(i)].volume == volume; i = c.crossings[size_t(i)].next) in_front += c.crossings[size_t(i)].z > z;
        if ((kind & 3) && (kind & 4 ? in_front > 0 : in_front & 1)) return (kind & 3) == 1;
    }
    return false;
}

// The dots of a triangle: at(place in the picture, its three weights, depth) for each. `everywhere`: without edges
template <class At> void Dots(const Canvas& c, uint32_t cull, const DcVertex* v, bool everywhere, At at)
{
    const float ax = v[1].x - v[0].x, ay = v[1].y - v[0].y, bx = v[2].x - v[0].x, by = v[2].y - v[0].y;
    const float area = ax * by - bx * ay;           // above zero: clockwise on the screen (y points down)
    if (!(area > 0 || area < 0)) return;
    if (!everywhere && ((cull == 2 && area < 0) || (cull == 3 && area > 0))) return;
    for (int i = 0; i < 3; i++)
        if (!(v[i].x > -1e6f && v[i].x < 1e6f && v[i].y > -1e6f && v[i].y < 1e6f)) return;
    int x0 = c.area.x0, y0 = c.area.y0, x1 = c.area.x1, y1 = c.area.y1;
    if (!everywhere)
    {
        x0 = std::max(x0, int(std::min({v[0].x, v[1].x, v[2].x})) - 1), x1 = std::min(x1, int(std::max({v[0].x, v[1].x, v[2].x})) + 2);
        y0 = std::max(y0, int(std::min({v[0].y, v[1].y, v[2].y})) - 1), y1 = std::min(y1, int(std::max({v[0].y, v[1].y, v[2].y})) + 2);
    }
    const float turn = area > 0 ? 1.0f : -1.0f;
    // a pixel on an edge two triangles share belongs to exactly one of them: the one it is the top or left edge of
    struct Edge
    {
        float x, y, ex, ey, slope;                  // slope: how far the edge goes sideways in one row
        bool inside(float px, float py) const
        {
            const float side = ex * (py - y) - ey * (px - x);
            return side > 0 || (side == 0 && (ey < 0 || (ey == 0 && ex > 0)));
        }
    } edge[3];
    for (int i = 0; i < 3; i++)
    {
        const DcVertex &p = v[i], &q = v[(i + 1) % 3];
        const float ex = (q.x - p.x) * turn, ey = (q.y - p.y) * turn;
        edge[i] = {p.x, p.y, ex, ey, ey < 0 || ey > 0 ? ex / ey : 0};
    }
    // Along a row each edge has the triangle on one side of one place, and that stays so when inside() rounds (each of its steps goes
    // up with x or stays, or goes down or stays). So the place is guessed, and inside() itself moves the guess to the exact dot.
    auto narrow = [&](const Edge& e, float py, int& from, int& to) {
        if (from >= to) return;
        if (!(e.ey < 0 || e.ey > 0)) return void(e.inside(float(from) + 0.5f, py) || (to = from));
        const float guess = e.x + (py - e.y) * e.slope;
        int x = guess > float(from) ? guess < float(to) ? int(guess) : to : from;
        if (e.ey > 0)                               // inside: up to somewhere
        {
            while (x > from && !e.inside(float(x - 1) + 0.5f, py)) x--;
            while (x < to && e.inside(float(x) + 0.5f, py)) x++;
            to = x;
        }
        else                                        // inside: from somewhere on
        {
            while (x < to && !e.inside(float(x) + 0.5f, py)) x++;
            while (x > from && e.inside(float(x - 1) + 0.5f, py)) x--;
            from = x;
        }
    };
    // a surface with one depth has exactly that everywhere: the three weights below don't add up to 1 in the last digit, and
    // surfaces at the same depth (every 2D picture) would show through each other dot by dot
    const bool one_depth = v[0].z == v[1].z && v[1].z == v[2].z;
    for (int y = y0; y < y1; y++)
    {
        const float py = float(y) + 0.5f, dy = py - v[0].y;
        int from = x0, to = x1;
        for (int i = 0; i < 3 && !everywhere; i++) narrow(edge[i], py, from, to);
        for (int x = from; x < to; x++)
        {
            const float px = float(x) + 0.5f, dx = px - v[0].x;
            const float k1 = (dx * by - bx * dy) / area, k2 = (ax * dy - dx * ay) / area, k0 = 1 - k1 - k2;
            const float z = one_depth ? v[0].z : v[0].z * k0 + v[1].z * k1 + v[2].z * k2;
            if (!at(size_t(y) * c.w + x, k0, k1, k2, z)) return;
        }
    }
}

// The volumes of a list, for c.area: c.crossings
void Volumes(Canvas& c, const DcScene& scene, int which)
{
    c.crossings.clear(), c.kinds.clear();
    c.volumes = !scene.lists[which].empty();
    if (!c.volumes) return;
    for (int y = c.area.y0; y < c.area.y1; y++) std::fill_n(c.crossed.begin() + ptrdiff_t(y) * c.w + c.area.x0, c.area.x1 - c.area.x0, -1);
    c.kinds.push_back(0);
    const size_t limit = c.limit();
    for (const DcBatch& b : scene.lists[which])
    {
        const uint32_t kind = b.isp >> 29 & 3;
        // (a batch that ends a volume without saying that it is the last one: a single open surface, everything behind it is inside)
        if (kind && !b.two_sets()) c.kinds.back() |= 4;
        const uint32_t volume = uint32_t(c.kinds.size()) - 1;
        for (uint32_t i = 0; i < b.count && !c.full; i += 3)
            Dots(c, b.isp >> 27 & 3, &scene.vertices[b.first + i], false, [&](size_t dot, float, float, float, float z) {
                if (c.crossings.size() >= limit) return c.full = true, false;
                c.crossings.push_back({z, volume, c.crossed[dot]});
                c.crossed[dot] = int(c.crossings.size()) - 1;
                return true;
            });
        if (kind == 1 || kind == 2) c.kinds.back() |= uint8_t(kind), c.kinds.push_back(0);
    }
}

// `everywhere`: the background, a plane behind everything. tex: the textures outside and inside volumes; v2: the corners' second set
void Triangle(Canvas& c, const DcBatch& b, const DcVertex* v, const DcInside* v2, const Texture* const tex[2], Pass pass, bool everywhere = false)
{
    const uint32_t mode = b.isp >> 29, shadow = c.reg(PVR_SHADOW);
    const bool write_depth = !(b.isp >> 26 & 1), darker = shadow >> 8 & 1;
    const bool changes = b.shadowed() && c.volumes && (darker || b.two_sets());        // can look different inside a volume
    const size_t limit = c.limit();
    Dots(c, b.isp >> 27 & 3, v, everywhere, [&](size_t dot, float k0, float k1, float k2, float z) {
        float& depth = c.depth[dot];
        // (see-through surfaces only need to be in front of the solid ones when the chip sorts them)
        if (!everywhere && !(pass == Sorted ? z >= depth : pass == Punch ? Nearer(6, z, depth) : Nearer(mode, z, depth))) return true;
        // values change evenly along the surface, not along the screen: weigh them by nearness
        const float w0 = v[0].z * k0, w1 = v[1].z * k1, w2 = v[2].z * k2, sum = w0 + w1 + w2;
        const bool flat = !(sum > 0 || sum < 0);
        const float m0 = flat ? k0 : w0 / sum, m1 = flat ? k1 : w1 / sum, m2 = flat ? k2 : w2 / sum;
        const auto shade = [&](const auto* p, uint32_t tsp, const Texture* t) {
            float base[4], offset[4] = {}, tu = 0, tv = 0;
            for (int i = 0; i < 4; i++) base[i] = Clamp1(p[0].base[i] * m0 + p[1].base[i] * m1 + p[2].base[i] * m2);
            for (int i = 0; i < 4 && b.has_offset(); i++) offset[i] = Clamp1(p[0].offset[i] * m0 + p[1].offset[i] * m1 + p[2].offset[i] * m2);
            if (t) tu = p[0].u * m0 + p[1].u * m1 + p[2].u * m2, tv = p[0].v * m0 + p[1].v * m1 + p[2].v * m2;
            return Shade(c, b, tsp, t, base, offset, tu, tv, z);
        };
        const auto shade_inside = [&](Colour s) {
            if (!darker) return shade(v2, b.tsp2, tex[1]);
            const float k = float(shadow & 255) / 256.0f;
            return s.r *= k, s.g *= k, s.b *= k, s;
        };
        Colour s = shade(v, b.tsp, tex[0]);
        const uint32_t tsp2 = changes && !darker ? b.tsp2 : b.tsp;
        uint32_t tsp = b.tsp;
        if (pass == Punch && ToByte(s.a) < int(c.reg(PVR_PUNCH_ALPHA) & 255)) return true;
        Colour& d = c.colour[dot];
        // see-through surfaces: each dot of them is inside or not. Solid ones: what stands behind the last one doesn't count, so both
        // ways are kept until the depth is final
        if (pass == Sorted || pass == InOrder)
        {
            if (changes && Inside(c, dot, z)) s = shade_inside(s), tsp = tsp2;
        }
        else if (c.volumes && c.crossed[dot] >= 0)
        {
            Colour& other = c.inside[dot];
            const Colour o = changes ? shade_inside(s) : s;
            other = everywhere ? o : Blend(tsp2, o, other);
        }
        if (pass == Sorted)
        {
            if (c.fragments.size() >= limit) return c.full = true, false;
            int& first = c.head[dot];
            c.fragments.push_back({z, uint32_t(c.fragments.size()), tsp, s, first});
            first = int(c.fragments.size()) - 1;
            return true;
        }
        d = everywhere ? s : Blend(tsp, s, d);
        if (everywhere || write_depth) depth = z;
        return true;
    });
}

uint32_t To16(const Colour& c, int form, uint32_t k)
{
    const uint32_t a = uint32_t(ToByte(c.a)), r = uint32_t(ToByte(c.r)), g = uint32_t(ToByte(c.g)), b = uint32_t(ToByte(c.b));
    switch (form)
    {
    case 0: return (k & 0x80) << 8 | (r >> 3) << 10 | (g >> 3) << 5 | b >> 3;
    case 1: return (r >> 3) << 11 | (g >> 2) << 5 | b >> 3;
    case 2: return (a >> 4) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | b >> 4;
    default: return (a >= (k >> 8 & 0xFF) ? 0x8000u : 0) | (r >> 3) << 10 | (g >> 3) << 5 | b >> 3;
    }
}

// Some rows of the picture: `whole`. Returns the most see-through dots that were kept at once
size_t DrawRows(const DcMachine& m, const DcScene& scene, Picture& picture, const Area& whole, size_t share)
{
    auto reg = [&](uint32_t at) { return m.pvr[at / 4]; };
    Canvas c(m, picture, whole, share);
    size_t most_fragments = 0;

    // the background: three corners somewhere in the list memory
    const auto background = [&] {
        const uint32_t tag = reg(PVR_BACK), size = (tag >> 24 & 7) + 3;
        uint32_t at = (reg(PVR_PARAM_BASE) & 0xF00000) + ((tag >> 3 & 0x1FFFFF) << 2);
        auto next = [&] { uint32_t v; std::memcpy(&v, &m.vram[DcVram32(at)], 4); at += 4; return v; };
        auto real = [&] { const uint32_t v = next(); float f; std::memcpy(&f, &v, 4); return f; };
        DcBatch b;
        b.isp = next(), b.tsp = next(), b.tcw = next();
        b.control = (b.isp >> 25 & 1) << 3 | (b.isp >> 24 & 1) << 2 | (tag >> 27 & 1) << 7;     // (it can be in shadow too)
        at += (tag & 7) * size * 4;
        DcVertex v[3];
        float z;
        std::memcpy(&z, &m.pvr[PVR_BACK_Z / 4], 4);
        for (DcVertex& p : v)
        {
            const uint32_t start = at;
            p.x = real(), p.y = real(), next();
            p.z = z > 0 && z < 1e30f ? z : 0;
            if (b.textured())
            {
                if (b.isp >> 22 & 1) next();
                else p.u = real(), p.v = real();
            }
            const Colour f = From32(next());
            p.base[0] = f.a, p.base[1] = f.r, p.base[2] = f.g, p.base[3] = f.b;
            at = start + size * 4;
        }
        const Texture tex(c, b.tsp, b.tcw);
        const Texture* const both[2] = {b.textured() ? &tex : nullptr, nullptr};
        Triangle(c, b, v, nullptr, both, Opaque, true);
    };

    auto list = [&](int which, Pass pass) {
        for (const DcBatch& b : scene.lists[which])
        {
            const Texture tex(c, b.tsp, b.tcw), tex2(c, b.tsp2, b.tcw2);
            const Texture* const both[2] = {b.textured() ? &tex : nullptr, b.textured() ? &tex2 : nullptr};
            for (uint32_t i = 0; i < b.count && !c.full; i += 3)
                Triangle(c, b, &scene.vertices[b.first + i], b.two_sets() ? &scene.inside[b.inside + i] : nullptr, both, pass);
        }
    };
    // has the program sorted its see-through surfaces itself? (said per tile or for the whole picture)
    // The tiles' table: six words a tile, the first with the flag (bit 29) and the table's end (bit 31), the fourth where the tile's
    // see-through list is (bit 31: it has none). The first tile with such a list tells: KallistiOS begins with one that draws nothing.
    const auto tiles_say = [&] {
        for (uint32_t at = reg(PVR_REGION_BASE), n = 0;; at += 24, n++)
        {
            uint32_t head, see_through;
            std::memcpy(&head, &m.vram[DcVram32(at)], 4), std::memcpy(&see_through, &m.vram[DcVram32(at + 12)], 4);
            if (!(see_through >> 31) || head >> 31 || n == 64 * 64) return bool(head >> 29 & 1);
        }
    };
    const bool sorted_already = reg(PVR_PARAM_CFG) >> 21 & 1 ? tiles_say() : reg(PVR_SORT) & 1;
    // To sort, every see-through dot must be kept until all are known, and there is no end to how many
    // surfaces lie over each other; volumes have the same trouble with their triangles. The chip works tile by tile; here the
    // picture is done in one go when its dots fit, else in halves, and those in halves again. Nothing is left out: the dots don't
    // depend on each other, and one dot alone always fits (a list has room for a million triangles).
    static_assert(DC_FRAGMENT_LIMIT > (32u << 20) / 32);
    const auto in_parts = [&](auto collect, auto finish) {      // collect: may find that the area is too large (c.full)
        std::vector<Area> todo{whole};
        while (!todo.empty())
        {
            const Area a = c.area = todo.back();
            todo.pop_back();
            c.full = false;
            collect();
            const int wide = a.x1 - a.x0, high = a.y1 - a.y0;
            if (c.full && wide * high > 1)
            {
                Area p = a, q = a;
                if (high > 1) p.y1 = q.y0 = a.y0 + high / 2;
                else p.x1 = q.x0 = a.x0 + wide / 2;
                todo.push_back(p), todo.push_back(q);
                continue;
            }
            c.full = false;
            finish(a);
        }
        c.area = whole;
    };
    in_parts([&] { Volumes(c, scene, DC_LIST_OPAQUE_VOLUME); }, [&](const Area& a) {
        background();
        list(DC_LIST_OPAQUE, Opaque);
        list(DC_LIST_PUNCH, Punch);
        for (int y = a.y0; y < a.y1 && !c.crossings.empty(); y++)
            for (int x = a.x0; x < a.x1; x++)
                if (const size_t i = size_t(y) * c.w + x; c.crossed[i] >= 0 && Inside(c, i, c.depth[i])) c.colour[i] = c.inside[i];
    });
    std::vector<int> order;
    in_parts([&] {
        Volumes(c, scene, DC_LIST_TRANSLUCENT_VOLUME);
        if (c.full || sorted_already) return;
        c.fragments.clear();
        for (int y = c.area.y0; y < c.area.y1; y++) std::fill_n(c.head.begin() + ptrdiff_t(y) * c.w + c.area.x0, c.area.x1 - c.area.x0, -1);
        list(DC_LIST_TRANSLUCENT, Sorted);
        most_fragments = std::max(most_fragments, c.fragments.size());
    }, [&](const Area& a) {
        if (sorted_already) return list(DC_LIST_TRANSLUCENT, InOrder);
        for (int y = a.y0; y < a.y1; y++)
            for (int x = a.x0; x < a.x1; x++)
            {
                const size_t i = size_t(y) * c.w + x;
                if (c.head[i] < 0) continue;
                order.clear();
                for (int f = c.head[i]; f >= 0; f = c.fragments[f].next) order.push_back(f);
                std::sort(order.begin(), order.end(), [&](int l, int r) {       // farthest first; equals as they were sent
                    const auto &s = c.fragments[l], &t = c.fragments[r];
                    return s.z != t.z ? s.z < t.z : s.order < t.order;
                });
                for (int f : order) c.colour[i] = Blend(c.fragments[f].tsp, c.fragments[f].c, c.colour[i]);
            }
    });

    return most_fragments;
}
} // namespace

void DcDraw(DcMachine& m)
{
    const uint64_t host = sh4_host_fpu_enter(0);    // the PC may be in the program's rounding mode
    auto reg = [&](uint32_t at) { return m.pvr[at / 4]; };
    DcScene scene;
    m.ta.Take(reg(PVR_PARAM_BASE) & 0xF00000, scene);
    const int x1 = int(reg(PVR_CLIP_X) >> 16 & 0x7FF), y1 = int(reg(PVR_CLIP_Y) >> 16 & 0x3FF);
    const int x0 = int(reg(PVR_CLIP_X) & 0x7FF), y0 = int(reg(PVR_CLIP_Y) & 0x3FF);
    const int w = std::min(x1, 1279) + 1, h = std::min(y1, 1023) + 1;
    const size_t dots = size_t(w) * h;
    const bool dark = !scene.lists[DC_LIST_OPAQUE_VOLUME].empty(), volumes = dark || !scene.lists[DC_LIST_TRANSLUCENT_VOLUME].empty();
    Picture c{w, h, std::vector<Colour>(dots), std::vector<float>(dots), std::vector<int>(dots, -1), std::vector<int>(volumes ? dots : 0, -1), std::vector<Colour>(dark ? dots : 0)};

    if (const int helpers = m.draw_threads > 0 ? m.draw_threads - 1 : DcWorkers::Helpers(); !m.workers || (m.draw_threads > 0 && m.workers->Threads() != helpers + 1))
        m.workers = std::make_shared<DcWorkers>(helpers);
    // twice as many pieces as threads: a crowded one doesn't keep all others waiting
    const int threads = m.workers->Threads(), pieces = threads > 1 ? std::min(threads * 2, h) : 1;
    std::vector<size_t> most(size_t(pieces), 0);
    m.workers->Run(pieces, [&](int i) {
        const uint64_t mode = sh4_host_fpu_enter(0);
        most[size_t(i)] = DrawRows(m, scene, c, Area{0, h * i / pieces, w, h * (i + 1) / pieces}, DC_FRAGMENT_LIMIT / size_t(threads));
        sh4_host_fpu_leave(mode);
    });
    for (const size_t n : most) m.most_fragments = std::max(m.most_fragments, n);

    // into video memory, in the form the program asked for
    const uint32_t control = reg(PVR_FB_W_CTRL), start = reg(PVR_FB_W_START), stride = (reg(PVR_FB_W_STRIDE) & 0x1FF) * 8;
    const int form = int(control & 7);
    const bool to_texture = start >> 24 & 1;        // textures lie across both chips
    auto put = [&](uint32_t at, uint32_t v, uint32_t bytes) {
        for (uint32_t i = 0; i < bytes; i++) m.vram[to_texture ? (at + i) & 0x7FFFFF : DcVram32(at + i)] = uint8_t(v >> i * 8);
    };
    const uint32_t bytes = form < 4 ? 2 : form == 4 ? 3 : 4;
    const auto rows = [&](int from, int to) {
        for (int y = std::max(from, y0); y < to; y++)
            for (int x = x0; x < c.w; x++)
            {
                const Colour& p = c.colour[size_t(y) * c.w + x];
                const uint32_t at = (start & 0xFFFFFC) + uint32_t(y) * stride + uint32_t(x) * bytes;
                if (form < 4) put(at, To16(p, form, control >> 8 & 0xFFFF), 2);
                else put(at, uint32_t(ToByte(p.a)) << 24 | uint32_t(ToByte(p.r)) << 16 | uint32_t(ToByte(p.g)) << 8 | uint32_t(ToByte(p.b)), bytes);
            }
    };
    // (rows that lie over each other in memory go one after the other: the last one stays)
    if (uint64_t(w) * bytes <= stride && uint64_t(h) * stride <= 8u << 20)
        m.workers->Run(pieces, [&](int i) {
            const uint64_t mode = sh4_host_fpu_enter(0);
            rows(h * i / pieces, h * (i + 1) / pieces);
            sh4_host_fpu_leave(mode);
        });
    else rows(0, h);
    sh4_host_fpu_leave(host);
}

// Video memory as the television gets it: the area the display registers describe
void DcMachine::ShowFrame()
{
    if (!frame) return;
    const uint32_t control = pvr[PVR_FB_R_CTRL / 4], size = pvr[PVR_FB_R_SIZE / 4], start = pvr[PVR_FB_R_START / 4] & 0x7FFFFC;
    const int form = int(control >> 2 & 3);         // 0 555, 1 565, 2 888 in three bytes, 3 888 in four
    const uint32_t bytes = form < 2 ? 2 : form == 2 ? 3 : 4, words = (size & 0x3FF) + 1;
    const int height = int(size >> 10 & 0x3FF) + 1, width = int(words * 4 / bytes);
    const uint32_t line = (words + (size >> 20 & 0x3FF) - 1) * 4;
    std::vector<uint32_t> out(size_t(width) * height, 0xFF000000u);
    const bool on = (control & 1) && !(pvr[PVR_VIDEO / 4] >> 3 & 1);
    for (int y = 0; y < height && on; y++)
        for (int x = 0; x < width; x++)
        {
            const uint32_t at = start + uint32_t(y) * line + uint32_t(x) * bytes;
            uint32_t v = 0;
            for (uint32_t i = 0; i < bytes; i++) v |= uint32_t(vram[DcVram32(at + i)]) << i * 8;
            const uint32_t low = control >> 4 & 7;  // what fills the bits the short forms don't have
            uint32_t r, g, b;
            if (form == 0) r = (v >> 10 & 31) << 3 | low, g = (v >> 5 & 31) << 3 | low, b = (v & 31) << 3 | low;
            else if (form == 1) r = (v >> 11 & 31) << 3 | low, g = (v >> 5 & 63) << 2 | (low & 3), b = (v & 31) << 3 | low;
            else r = v >> 16 & 255, g = v >> 8 & 255, b = v & 255;
            out[size_t(y) * width + x] = 0xFF000000u | r << 16 | g << 8 | b;
        }
    frame(out.data(), width, height);
}
