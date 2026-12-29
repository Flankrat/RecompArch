// SPDX-License-Identifier: GPL-3.0-or-later
// The console's two libraries for letters, ScePgf (sceFont...) and ScePvf (scePvf...), with which a program writes in the console's own fonts, or in one
// of its own. The console's fonts aren't here: a free TrueType font takes their place (System::fontFile), whichever of them is asked for. This file reads
// that format (its public description: Apple's TrueType reference manual, Microsoft's OpenType specification) and draws the letters, without hinting.
// Written from VitaSDK's public headers and from how vita2d (MIT) calls these functions.
//
// Assumed: the default size is 10.125 points at 128 dots an inch, 18 pixels, as vita2d asks for; what scePvfSetEM is given is kept to itself; edges and
// advances are whole pixels; fonts in the console's own two formats aren't read: a program that brings one along gets the free font in its place.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <utility>

#include "vita_font.h"
#include "vita_system.h"

namespace vita
{
// ------------------------------------------------------------------ a TrueType file. All its numbers are checked: what isn't in the file reads as 0
uint32_t TrueType::U8(size_t at) const { return at < m_bytes.size() ? m_bytes[at] : 0; }
uint32_t TrueType::U16(size_t at) const { return U8(at) << 8 | U8(at + 1); }
uint32_t TrueType::U32(size_t at) const { return U16(at) << 16 | U16(at + 2); }

TrueType::Table TrueType::Find(const char* tag) const
{
    const uint32_t count = U16(m_start + 4);
    for (uint32_t i = 0; i < count; i++)
    {
        const size_t at = m_start + 12 + 16 * (size_t)i;
        if (at + 16 > m_bytes.size()) break;
        const uint32_t from = U32(at + 8), size = U32(at + 12);
        if (!std::memcmp(&m_bytes[at], tag, 4) && from <= m_bytes.size() && size <= m_bytes.size() - from) return {from, size};
    }
    return {};
}

bool TrueType::Open(std::vector<uint8_t> bytes)
{
    m_bytes = std::move(bytes), m_start = 0;
    if (U32(0) == 0x74746366) m_start = U32(12);                // 'ttcf', several fonts in a file: the first one
    if (U32(m_start) != 0x00010000 && U32(m_start) != 0x74727565) return false;
    const Table head = Find("head"), most = Find("maxp"), lines = Find("hhea"), map = Find("cmap");
    m_places = Find("loca"), m_shapes = Find("glyf"), m_widths = Find("hmtx"), m_pairs = Find("kern");
    if (head.size < 54 || most.size < 6 || lines.size < 36 || map.size < 4 || !m_places.size || !m_shapes.size || !m_widths.size) return false;
    m_units = U16(head.at + 18), m_longPlaces = U16(head.at + 50) != 0, m_glyphs = U16(most.at + 4);
    m_ascender = S16(lines.at + 4), m_descender = S16(lines.at + 6), m_widthCount = U16(lines.at + 34);
    if (m_units < 16 || m_units > 16384 || !m_glyphs || !m_widthCount) return false;
    m_map = 0;
    for (uint32_t i = 0; i < U16(map.at + 2) && 4 + 8 * i + 8 <= map.size; i++)
    {
        const uint32_t maker = U16(map.at + 4 + 8 * i), kind = U16(map.at + 6 + 8 * i), from = U32(map.at + 8 + 8 * i);
        if (from < map.size && (maker == 0 || (maker == 3 && kind == 1)) && U16(map.at + from) == 4) m_map = map.at + from;     // Unicode, in the common form
    }
    return m_map != 0;
}

uint32_t TrueType::Glyph(uint32_t letter) const
{
    if (letter > 0xFFFF) return 0;
    const uint32_t twice = U16(m_map + 6) & ~1u;
    const size_t ends = m_map + 14, starts = ends + twice + 2, adds = starts + twice, places = adds + twice;
    for (uint32_t i = 0; i < twice; i += 2)
    {
        if (letter > U16(ends + i)) continue;
        const uint32_t first = U16(starts + i), place = U16(places + i);
        if (letter < first) return 0;
        uint32_t glyph = letter;
        if (place && !(glyph = U16(places + i + place + 2 * (size_t)(letter - first)))) return 0;
        glyph = (glyph + U16(adds + i)) & 0xFFFF;
        return glyph < m_glyphs ? glyph : 0;
    }
    return 0;
}

int TrueType::Advance(uint32_t glyph) const { return (int)U16(m_widths.at + 4 * (size_t)std::min(glyph, m_widthCount - 1)); }

int TrueType::Pair(uint32_t left, uint32_t right) const
{
    if (m_pairs.size < 18 || U16(m_pairs.at) || U16(m_pairs.at + 8) >> 8 || !(U16(m_pairs.at + 8) & 1)) return 0;       // (one plain list, across)
    const uint32_t wanted = left << 16 | right;
    for (uint32_t low = 0, high = std::min(U16(m_pairs.at + 10), (m_pairs.size - 18) / 6); low < high;)
    {
        const uint32_t middle = (low + high) / 2, there = U32(m_pairs.at + 18 + 6 * (size_t)middle);
        if (there == wanted) return S16(m_pairs.at + 18 + 6 * (size_t)middle + 4);
        if (there < wanted) low = middle + 1;
        else high = middle;
    }
    return 0;
}

// The outline as straight lines, in the font's units. to: how the parts of a letter are put together. budget: parts it may have in all
void TrueType::Outline(uint32_t glyph, const Matrix& to, std::vector<Line>& out, int& budget) const
{
    if (glyph >= m_glyphs || --budget < 0) return;
    const size_t entry = m_longPlaces ? 4 : 2;
    if ((glyph + 2) * entry > m_places.size) return;
    const auto place = [&](uint32_t n) { return m_longPlaces ? U32(m_places.at + 4 * (size_t)n) : 2 * U16(m_places.at + 2 * (size_t)n); };
    const uint32_t from = place(glyph), end = place(glyph + 1);
    if (from >= end || end > m_shapes.size || end - from < 12) return;          // (no outline: a space)
    size_t at = m_shapes.at + from;
    const size_t last = m_shapes.at + end;
    const int contours = S16(at);
    at += 10;
    if (contours < 0)
    {
        for (uint32_t flags = 0x20; flags & 0x20 && at + 4 <= last && budget > 0;)
        {
            flags = U16(at);
            const uint32_t part = U16(at + 2);
            at += 4;
            Matrix m;
            if (flags & 1) m.x = S16(at), m.y = S16(at + 2), at += 4;
            else m.x = (int8_t)U8(at), m.y = (int8_t)U8(at + 1), at += 2;
            if (!(flags & 2)) m.x = m.y = 0;                    // (joined at a point, which our fonts don't do: laid over each other)
            const auto next = [&] { const double v = S16(at) / 16384.0; at += 2; return v; };
            if (flags & 8) m.a = m.d = next();
            else if (flags & 0x40) m.a = next(), m.d = next();
            else if (flags & 0x80) m.a = next(), m.b = next(), m.c = next(), m.d = next();
            Outline(part, {m.a * to.a + m.b * to.c, m.a * to.b + m.b * to.d, m.c * to.a + m.d * to.c, m.c * to.b + m.d * to.d,
                           m.x * to.a + m.y * to.c + to.x, m.x * to.b + m.y * to.d + to.y}, out, budget);
        }
        return;
    }
    const size_t ends = at;
    const uint32_t points = contours ? U16(ends + 2 * (size_t)(contours - 1)) + 1 : 0;
    at += 2 * (size_t)contours;
    at += 2 + U16(at);                                          // (its program for small sizes)
    struct Point { double x, y; bool on; };
    std::vector<uint8_t> flags;
    while (flags.size() < points)
    {
        if (at >= last) return;
        const uint8_t f = (uint8_t)U8(at++);
        for (uint32_t n = f & 8 ? U8(at++) + 1 : 1; n && flags.size() < points; n--) flags.push_back(f);
    }
    std::vector<Point> p(points);
    for (int axis = 0; axis < 2; axis++)
    {
        const uint8_t small = axis ? 4 : 2, same = axis ? 0x20 : 0x10;
        int v = 0;
        for (uint32_t i = 0; i < points; i++)
        {
            if (at > last) return;
            if (flags[i] & small) v += flags[i] & same ? (int)U8(at) : -(int)U8(at), at++;
            else if (!(flags[i] & same)) v += S16(at), at += 2;
            (axis ? p[i].y : p[i].x) = v, p[i].on = flags[i] & 1;
        }
    }
    if (at > last) return;
    for (Point& q : p) q = {q.x * to.a + q.y * to.c + to.x, q.x * to.b + q.y * to.d + to.y, q.on};
    for (uint32_t n = 0, first = 0; n < (uint32_t)contours; n++)
    {
        const uint32_t stop = U16(ends + 2 * (size_t)n) + 1;
        if (stop > points || stop < first) return;
        const uint32_t count = stop - first;
        const Point* const c = p.data() + first;
        first = stop;
        if (count < 2) continue;
        // Two points in a row that aren't on the line have one on it half way between them
        const auto half = [](const Point& a, const Point& b) { return Point{(a.x + b.x) / 2, (a.y + b.y) / 2, true}; };
        const Point begin = c[0].on ? c[0] : c[count - 1].on ? c[count - 1] : half(c[0], c[count - 1]);
        Point here = begin;
        const auto curve = [&](const Point& over, const Point& to2)
        {
            constexpr int kSteps = 8;
            for (int i = 1; i <= kSteps; i++)
            {
                const double t = i / (double)kSteps, u = 1 - t;
                const Point next{u * u * here.x + 2 * u * t * over.x + t * t * to2.x, u * u * here.y + 2 * u * t * over.y + t * t * to2.y, true};
                out.push_back({i == 1 ? here.x : out.back().x1, i == 1 ? here.y : out.back().y1, next.x, next.y});
            }
            here = to2;
        };
        for (uint32_t i = 0; i < count; i++)
        {
            if (c[i].on) { out.push_back({here.x, here.y, c[i].x, c[i].y}), here = c[i]; continue; }
            const Point& after = i + 1 < count ? c[i + 1] : begin;
            curve(c[i], after.on ? after : half(c[i], after));
        }
        out.push_back({here.x, here.y, begin.x, begin.y});
    }
}

// Every line adds to each row it crosses how much of what lies right of it is inside; summed up along the row that is the letter
LetterImage TrueType::Draw(uint32_t glyph, double across, double up) const
{
    LetterImage image;
    std::vector<Line> lines;
    int budget = 32;
    Outline(glyph, {}, lines, budget);
    if (lines.empty()) return image;
    double left = 1e9, right = -1e9, top = -1e9, bottom = 1e9;
    for (Line& l : lines)
    {
        l = {l.x0 * across, l.y0 * up, l.x1 * across, l.y1 * up};
        left = std::min({left, l.x0, l.x1}), right = std::max({right, l.x0, l.x1}), bottom = std::min({bottom, l.y0, l.y1}), top = std::max({top, l.y0, l.y1});
    }
    if (!(right - left < kMost) || !(top - bottom < kMost) || std::abs(left) > 4 * kMost || std::abs(top) > 4 * kMost) return image;
    image.left = (int)std::floor(left), image.top = (int)std::ceil(top);
    image.width = std::max((int)std::ceil(right) - image.left, 0), image.height = std::max(image.top - (int)std::floor(bottom), 0);
    const int stride = image.width + 2;
    std::vector<double> sum((size_t)stride * (size_t)image.height);
    for (const Line& l : lines)
    {
        double x0 = l.x0 - image.left, y0 = image.top - l.y0, x1 = l.x1 - image.left, y1 = image.top - l.y1, sign = 1;
        if (y0 == y1) continue;
        if (y0 > y1) std::swap(x0, x1), std::swap(y0, y1), sign = -1;
        const double lean = (x1 - x0) / (y1 - y0);
        for (int row = std::max((int)std::floor(y0), 0); row < image.height && row < y1; row++)
        {
            const double from = std::max(y0, (double)row), to = std::min(y1, row + 1.0);
            if (to <= from) continue;
            double a = std::clamp(x0 + (from - y0) * lean, 0.0, (double)image.width), b = std::clamp(x0 + (to - y0) * lean, 0.0, (double)image.width);
            if (a > b) std::swap(a, b);
            for (int column = (int)a; column <= image.width; column++)
            {
                const double low = std::max(a, (double)column), high = std::min(b, column + 1.0);
                const double part = sign * (to - from) * (b > a ? (high - low) / (b - a) : 1), into = (low + high) / 2 - column;
                sum[(size_t)row * stride + column] += part * (1 - into);
                sum[(size_t)row * stride + column + 1] += part * into;
                if (high >= b) break;
            }
        }
    }
    image.cover.resize((size_t)image.width * (size_t)image.height);
    for (int y = 0; y < image.height; y++)
    {
        double inside = 0;
        for (int x = 0; x < image.width; x++)
        {
            inside += sum[(size_t)y * stride + x];
            image.cover[(size_t)y * image.width + x] = (uint8_t)(std::min(std::abs(inside), 1.0) * 255 + 0.5);
        }
    }
    return image;
}

namespace
{
using K = VitaKernel;
using C = VitaCpu;

constexpr uint32_t kBadLibrary = 0x80460002, kBadArgument = 0x80460003, kCantOpen = 0x80460005, kTooMany = 0x80460009;      // SCE_FONT_ERROR_, SCE_PVF_ERROR_
constexpr float kPoints = 10.125f, kDots = 128;
constexpr size_t kMostFonts = 18, kLargestFont = 32 << 20;      // (SCE_PVF_MAX_OPEN; bytes)
constexpr char kName[] = "Rounded M+ 1c", kStyle[] = "Regular";

uint32_t Arg(K& k, const C& c, int n) { return n < 4 ? c.r[n] : k.memory.Read<uint32_t>(c.r[13] + 4 * (uint32_t)(n - 4)); }
float Float(const C& c, int n) { return std::bit_cast<float>(c.s[n]); }
int Fixed(double v) { return (int)std::lround(v * 64); }        // 26 bits, and 6 behind the point

VitaFonts& Fonts(K& k)
{
    if (!k.Sys().fonts) k.Sys().fonts = std::make_shared<VitaFonts>();
    return *k.Sys().fonts;
}
VitaFonts::Library* LibraryOf(K& k, uint32_t id)
{
    const auto it = Fonts(k).libraries.find(id);
    return it == Fonts(k).libraries.end() ? nullptr : &it->second;
}
VitaFonts::Font* FontOf(K& k, uint32_t id)
{
    const auto it = Fonts(k).fonts.find(id);
    return it == Fonts(k).fonts.end() ? nullptr : &it->second;
}
// What a function answers that also writes whether it went well: `value`, or nothing
uint32_t Answer(K& k, uint32_t to, uint32_t error, uint32_t value = 0)
{
    k.memory.Write(to, error);
    return error ? 0 : value;
}

// The free font, read once
std::shared_ptr<const TrueType> TheFont(K& k)
{
    VitaFonts& all = Fonts(k);
    if (std::exchange(all.looked, true)) return all.own;
    std::vector<uint8_t> bytes;
    if (const std::string& name = k.Sys().fontFile; !name.empty())
    {
        std::ifstream in(std::filesystem::path(std::u8string(name.begin(), name.end())), std::ios::binary);
        bytes.assign(std::istreambuf_iterator<char>(in), {});
    }
    auto font = std::make_shared<TrueType>();
    if (font->Open(std::move(bytes))) all.own = std::move(font);
    else k.Sys().Tell("The program writes with the console's own font. The free font that takes its place isn't in this copy of RecompArch, so there is no text.");
    return all.own;
}

uint32_t NewLibrary(K& k, C& c)
{
    if (!k.memory.Has(c.r[0], 0x1C)) return Answer(k, c.r[1], kBadArgument);
    if (!TheFont(k)) return Answer(k, c.r[1], kCantOpen);
    VitaFonts& all = Fonts(k);
    const uint32_t id = all.next += 4;
    all.libraries[id] = {kDots, kDots, '_'};
    return Answer(k, c.r[1], 0, id);
}
uint32_t EndLibrary(K& k, C& c)
{
    if (!Fonts(k).libraries.erase(c.r[0])) return kBadLibrary;
    std::erase_if(Fonts(k).fonts, [&](const auto& f) { return f.second.library == c.r[0]; });
    return 0;
}
uint32_t OpenAs(K& k, uint32_t library, std::shared_ptr<const TrueType> letters, uint32_t error)
{
    VitaFonts& all = Fonts(k);
    if (!LibraryOf(k, library)) return Answer(k, error, kBadLibrary);
    if (!letters) return Answer(k, error, kCantOpen);
    if (all.fonts.size() >= kMostFonts) return Answer(k, error, kTooMany);
    const uint32_t id = all.next += 4;
    all.fonts[id] = {library, std::move(letters), kPoints, kPoints, ~0u, {}};
    return Answer(k, error, 0, id);
}
uint32_t OpenFont(K& k, C& c) { return c.r[1] ? Answer(k, c.r[3], kBadArgument) : OpenAs(k, c.r[0], TheFont(k), c.r[3]); }        // (there is one: number 0)
uint32_t OpenShared(K& k, C& c) { return OpenAs(k, c.r[0], TheFont(k), c.r[1]); }
std::shared_ptr<const TrueType> Theirs(K& k, std::vector<uint8_t> bytes)
{
    auto font = std::make_shared<TrueType>();
    if (font->Open(std::move(bytes))) return font;
    if (!std::exchange(Fonts(k).told, true)) k.Sys().Say("[vita] a font in one of the console's own formats: the free one takes its place\n");
    return TheFont(k);
}
template <int Error> uint32_t OpenFile(K& k, C& c)
{
    const std::string name = k.memory.Text(c.r[1], 1024);
    std::vector<uint8_t> bytes;
    if (!name.rfind("sa0:", 0)) return OpenAs(k, c.r[0], TheFont(k), Arg(k, c, Error));      // where the console keeps its own
    if (!VitaReadFile(k, name, kLargestFont, bytes)) return Answer(k, Arg(k, c, Error), kCantOpen);
    return OpenAs(k, c.r[0], Theirs(k, std::move(bytes)), Arg(k, c, Error));
}
template <int Error> uint32_t OpenMemory(K& k, C& c)
{
    const uint8_t* const from = c.r[2] && c.r[2] <= kLargestFont ? static_cast<const uint8_t*>(k.memory.At(c.r[1], c.r[2])) : nullptr;
    if (!from) return Answer(k, Arg(k, c, Error), kBadArgument);
    return OpenAs(k, c.r[0], Theirs(k, {from, from + c.r[2]}), Arg(k, c, Error));
}
uint32_t CloseFont(K& k, C& c) { return Fonts(k).fonts.erase(c.r[0]) ? 0 : kBadArgument; }
uint32_t FlushFont(K& k, C& c) { return FontOf(k, c.r[0]) ? 0 : kBadArgument; }

// ---- which fonts there are: one, and it is what everybody looks for ----
uint32_t CountFonts(K& k, C& c) { return Answer(k, c.r[1], LibraryOf(k, c.r[0]) ? 0 : kBadLibrary, 1); }
uint32_t FindFont(K& k, C& c) { return Answer(k, c.r[2], LibraryOf(k, c.r[0]) ? 0 : kBadLibrary, 0); }

// SceFontStyle (168 bytes) and ScePvfFontStyleInfo (216)
bool WriteStyle(K& k, uint32_t at, bool pvf, const VitaFonts::Library& library, float across, float up)
{
    uint8_t* const to = static_cast<uint8_t*>(k.memory.At(at, pvf ? 216 : 168));
    if (!to) return false;
    std::memset(to, 0, pvf ? 216 : 168);
    const float sizes[4] = {across, up, library.across, library.up}, weight = 400;
    const uint16_t kinds[6] = {1, 1, 0, 2, 0, 0};               // without serifs, regular; no variant of it; Latin
    if (!pvf) std::memcpy(to, sizes, sizeof sizes), std::memcpy(to + 16, &weight, 4), std::memcpy(to + 20, kinds, sizeof kinds), std::memcpy(to + 32, kName, sizeof kName);
    else std::memcpy(to, &weight, 4), std::memcpy(to + 4, kinds, sizeof kinds), std::memcpy(to + 16, kName, sizeof kName), std::memcpy(to + 80, kStyle, sizeof kStyle);
    return true;
}
template <bool Pvf> uint32_t ListFonts(K& k, C& c)              // library, where to, how many there is room for
{
    const VitaFonts::Library* const l = LibraryOf(k, c.r[0]);
    if (!l) return kBadLibrary;
    return (int)c.r[2] < 1 || WriteStyle(k, c.r[1], Pvf, *l, kPoints, kPoints) ? 0 : kBadArgument;
}
template <bool Pvf> uint32_t StyleByNumber(K& k, C& c)          // (PGF has something unknown before the number)
{
    const VitaFonts::Library* const l = LibraryOf(k, c.r[0]);
    if (!l) return kBadLibrary;
    return !c.r[Pvf ? 2 : 3] && WriteStyle(k, c.r[1], Pvf, *l, kPoints, kPoints) ? 0 : kBadArgument;
}

// ---- sizes ----
uint32_t SetEm(K& k, C& c) { return LibraryOf(k, c.r[0]) ? 0 : kBadLibrary; }
bool Sensible(float v) { return v > 0 && v < 10000; }
uint32_t SetResolution(K& k, C& c)
{
    VitaFonts::Library* const l = LibraryOf(k, c.r[0]);
    if (!l) return kBadLibrary;
    if (!Sensible(Float(c, 0)) || !Sensible(Float(c, 1))) return kBadArgument;
    l->across = Float(c, 0), l->up = Float(c, 1);
    for (auto& [id, f] : Fonts(k).fonts)
        if (f.library == c.r[0]) f.drawn = ~0u;
    return 0;
}
uint32_t SetSize(K& k, C& c)
{
    VitaFonts::Font* const f = FontOf(k, c.r[0]);
    if (!f || !Sensible(Float(c, 0)) || !Sensible(Float(c, 1))) return kBadArgument;
    f->across = Float(c, 0), f->up = Float(c, 1), f->drawn = ~0u;
    return 0;
}
uint32_t SetOther(K& k, C& c)
{
    VitaFonts::Library* const l = LibraryOf(k, c.r[0]);
    if (!l) return kBadLibrary;
    l->other = c.r[1];
    return 0;
}
// Pixels and points of the library's resolution. The answer is a number with a point: in s0
template <bool Up, bool ToPixels> uint32_t Convert(K& k, C& c)
{
    const VitaFonts::Library* const l = LibraryOf(k, c.r[0]);
    const float dots = l ? Up ? l->up : l->across : 72;
    c.s[0] = std::bit_cast<uint32_t>(l ? ToPixels ? Float(c, 0) * dots / 72 : Float(c, 0) * 72 / dots : 0.0f);
    k.memory.Write<uint32_t>(c.r[1], l ? 0 : kBadLibrary);
    return c.r[0];
}

// ---- letters ----
struct Scale { double across, up; };                            // pixels for one of the font's units
Scale ScaleOf(const VitaFonts::Font& f, const VitaFonts::Library& l)
{
    return {(double)f.across * l.across / 72 / f.letters->Units(), (double)f.up * l.up / 72 / f.letters->Units()};
}
// One letter as it is asked for: its picture, and how far the next one is. A letter the font hasn't got is another one (sceFontSetAltCharacterCode)
struct Letter { const LetterImage* image = nullptr; int advance = 0, down = 0; };
Letter LetterOf(K& k, uint32_t font, uint32_t code)
{
    VitaFonts::Font* const f = FontOf(k, font);
    const VitaFonts::Library* const l = f ? LibraryOf(k, f->library) : nullptr;
    if (!l) return {};
    code &= 0xFFFF;
    uint32_t glyph = f->letters->Glyph(code);
    if (!glyph) glyph = f->letters->Glyph(l->other);
    const Scale s = ScaleOf(*f, *l);
    if (f->drawn != glyph) f->image = f->letters->Draw(glyph, s.across, s.up), f->drawn = glyph;
    return {&f->image, (int)std::lround(f->letters->Advance(glyph) * s.across), (int)std::lround(f->letters->Units() * s.up)};
}
void WriteMetrics(uint8_t* to, const Letter& l)                 // ScePvfIGlyphMetricsInfo, and the same ten numbers in SceFontCharInfo
{
    const LetterImage& i = *l.image;
    const int v[10] = {i.width, i.height, i.top, i.top - i.height, i.left, i.top, -i.width / 2, 0, l.advance, l.down};
    for (int n = 0; n < 10; n++)
    {
        const int fixed = v[n] * 64;
        std::memcpy(to + 4 * n, &fixed, 4);
    }
}
template <bool Pvf> uint32_t LetterInfo(K& k, C& c)
{
    const Letter l = LetterOf(k, c.r[0], c.r[1]);
    uint8_t* const to = static_cast<uint8_t*>(k.memory.At(c.r[2], Pvf ? 0x40 : 0x3C));
    if (!l.image || !to) return kBadArgument;
    std::memset(to, 0, Pvf ? 0x40 : 0x3C);
    const LetterImage& i = *l.image;
    const int pvf[5] = {i.width, i.height, i.width, i.left, i.top}, pgf[4] = {i.width, i.height, i.left, i.top};
    if (Pvf) std::memcpy(to, pvf, sizeof pvf);
    else std::memcpy(to, pgf, sizeof pgf);
    WriteMetrics(to + (Pvf ? 20 : 16), l);
    return 0;
}
uint32_t LetterSize(K& k, C& c)
{
    const Letter l = LetterOf(k, c.r[0], c.r[1]);
    return l.image && k.memory.Write(c.r[2], (uint32_t)l.image->width | (uint32_t)l.image->height << 16) ? 0 : kBadArgument;
}
// Into the program's picture. PGF is told where the letter's upper left corner goes, PVF where the pen stands, on the line the letters stand on
template <bool Pvf, bool Clip> uint32_t DrawLetter(K& k, C& c)
{
    const Letter l = LetterOf(k, c.r[0], c.r[1]);
    uint32_t v[6];                                              // SceFontGlyphImage, ScePvfUserImageBufferRec: format, place in 64ths, width and height, bytes in a line, address
    if (!l.image || !k.memory.Has(c.r[2], sizeof v)) return kBadArgument;
    std::memcpy(v, k.memory.At(c.r[2], sizeof v), sizeof v);
    const int width = (int)(v[3] & 0xFFFF), height = (int)(v[3] >> 16), pitch = (int)(v[4] & 0xFFFF);
    const int bits = v[0] < 2 ? 4 : v[0] == 2 ? 8 : v[0] == 3 ? 24 : 32;
    if (v[0] > 4 || (Pvf && v[0] != 0 && v[0] != 2) || (width * bits + 7) / 8 > pitch) return kBadArgument;
    if (!width || !height || l.image->cover.empty()) return 0;
    uint8_t* const to = static_cast<uint8_t*>(k.memory.At(v[5], (uint32_t)pitch * (uint32_t)height));
    if (!to) return kBadArgument;
    const int64_t x0 = ((int64_t)(int32_t)v[1] >> 6) + (Pvf ? l.image->left : 0), y0 = ((int64_t)(int32_t)v[2] >> 6) - (Pvf ? l.image->top : 0);
    int64_t left = 0, top = 0, right = width, bottom = height;
    if (Clip)
    {
        left = std::max<int64_t>((int32_t)Arg(k, c, 3), 0), top = std::max<int64_t>((int32_t)Arg(k, c, 4), 0);
        right = std::min<int64_t>(right, (int64_t)(int32_t)Arg(k, c, 3) + Arg(k, c, 5)), bottom = std::min<int64_t>(bottom, (int64_t)(int32_t)Arg(k, c, 4) + Arg(k, c, 6));
    }
    for (int64_t y = std::max(top, y0); y < std::min(bottom, y0 + l.image->height); y++)
        for (int64_t x = std::max(left, x0); x < std::min(right, x0 + l.image->width); x++)
        {
            const uint8_t cover = l.image->cover[(size_t)((y - y0) * l.image->width + (x - x0))];
            uint8_t* const at = to + y * pitch + x * bits / 8;
            if (bits > 4) std::memset(at, cover, (size_t)bits / 8);
            else if ((x & 1) != (int64_t)v[0]) *at = (uint8_t)((*at & 0x0F) | (cover & 0xF0));      // (of two pixels in a byte the first one is the lower half; format 1: the upper one)
            else *at = (uint8_t)((*at & 0xF0) | cover >> 4);
        }
    return 0;
}
uint32_t IsThere(K& k, C& c)
{
    const VitaFonts::Font* const f = FontOf(k, c.r[0]);
    return f && f->letters->Glyph(c.r[1] & 0xFFFF);
}
uint32_t PairInfo(K& k, C& c)
{
    const VitaFonts::Font* const f = FontOf(k, c.r[0]);
    const VitaFonts::Library* const l = f ? LibraryOf(k, f->library) : nullptr;
    if (!l || !k.memory.Has(c.r[3], 16)) return kBadArgument;
    const uint32_t left = f->letters->Glyph(c.r[1] & 0xFFFF), right = f->letters->Glyph(c.r[2] & 0xFFFF);
    const float closer = left && right ? (float)(f->letters->Pair(left, right) * ScaleOf(*f, *l).across) : 0;
    const uint32_t v[4] = {(uint32_t)Fixed(closer), 0, std::bit_cast<uint32_t>(closer), 0};
    std::memcpy(k.memory.At(c.r[3], 16), v, sizeof v);
    return 0;
}

// The largest a letter can be, by the font's own lines
template <bool Pvf> uint32_t FontInfo(K& k, C& c)
{
    const VitaFonts::Font* const f = FontOf(k, c.r[0]);
    const VitaFonts::Library* const l = f ? LibraryOf(k, f->library) : nullptr;
    constexpr uint32_t kSize = Pvf ? 0x130 : 0x108;
    uint8_t* const to = static_cast<uint8_t*>(k.memory.At(c.r[1], kSize));
    if (!l || !to) return kBadArgument;
    std::memset(to, 0, kSize);
    const Scale s = ScaleOf(*f, *l);
    const double em = f->letters->Units(), above = f->letters->Ascender(), below = f->letters->Descender();
    const double v[10] = {em * s.across, (above - below) * s.up, above * s.up, below * s.up, 0, above * s.up, 0, 0, em * s.across, em * s.up};
    for (int n = 0; n < 10; n++)
    {
        const int fixed = Fixed(v[n]);
        const float number = (float)v[n];
        std::memcpy(to + 4 * n, &fixed, 4), std::memcpy(to + 40 + 4 * n, &number, 4);
    }
    const uint32_t count = f->letters->Count();
    if (Pvf) std::memcpy(to + 80, &count, 4);
    else
    {
        const uint16_t size[2] = {(uint16_t)std::ceil(v[0]), (uint16_t)std::ceil(v[1])};
        std::memcpy(to + 80, size, 4), std::memcpy(to + 84, &count, 4);
        to[260] = 4;                                            // bits a pixel, as the console's fonts have them
    }
    WriteStyle(k, c.r[1] + (Pvf ? 84 : 92), Pvf, *l, f->across, f->up);
    return 0;
}

constexpr VitaNamed kFont[] = {
    {"sceFontNewLib", NewLibrary}, {"sceFontDoneLib", EndLibrary}, {"sceFontOpen", OpenFont}, {"sceFontOpenUserFile", OpenFile<3>}, {"sceFontOpenUserMemory", OpenMemory<3>},
    {"sceFontClose", CloseFont}, {"sceFontFlush", FlushFont}, {"sceFontGetNumFontList", CountFonts}, {"sceFontFindOptimumFont", FindFont}, {"sceFontFindFont", FindFont},
    {"sceFontGetFontList", ListFonts<false>}, {"sceFontGetFontInfoByIndexNumber", StyleByNumber<false>}, {"sceFontGetFontInfo", FontInfo<false>},
    {"sceFontSetResolution", SetResolution}, {"sceFontSetAltCharacterCode", SetOther}, {"sceFontGetCharInfo", LetterInfo<false>}, {"sceFontGetCharImageRect", LetterSize},
    {"sceFontGetCharGlyphImage", DrawLetter<false, false>}, {"sceFontGetCharGlyphImage_Clip", DrawLetter<false, true>},
    {"sceFontPixelToPointH", Convert<false, false>}, {"sceFontPixelToPointV", Convert<true, false>}, {"sceFontPointToPixelH", Convert<false, true>}, {"sceFontPointToPixelV", Convert<true, true>},
    {"scePvfNewLib", NewLibrary}, {"scePvfDoneLib", EndLibrary}, {"scePvfOpen", OpenFont}, {"scePvfOpenUserFile", OpenFile<3>}, {"scePvfOpenUserFileWithSubfontIndex", OpenFile<4>},
    {"scePvfOpenUserMemory", OpenMemory<3>}, {"scePvfOpenUserMemoryWithSubfontIndex", OpenMemory<4>},
    {"scePvfOpenDefaultJapaneseFontOnSharedMemory", OpenShared}, {"scePvfOpenDefaultLatinFontOnSharedMemory", OpenShared},
    {"scePvfClose", CloseFont}, {"scePvfFlush", FlushFont}, {"scePvfGetNumFontList", CountFonts}, {"scePvfFindOptimumFont", FindFont}, {"scePvfFindFont", FindFont},
    {"scePvfGetFontList", ListFonts<true>}, {"scePvfGetFontInfoByIndexNumber", StyleByNumber<true>}, {"scePvfGetFontInfo", FontInfo<true>},
    {"scePvfSetEM", SetEm}, {"scePvfSetResolution", SetResolution}, {"scePvfSetCharSize", SetSize}, {"scePvfSetAltCharacterCode", SetOther}, {"scePvfIsElement", IsThere},
    {"scePvfGetCharInfo", LetterInfo<true>}, {"scePvfGetCharImageRect", LetterSize}, {"scePvfGetKerningInfo", PairInfo},
    {"scePvfGetCharGlyphImage", DrawLetter<true, false>}, {"scePvfGetCharGlyphImage_Clip", DrawLetter<true, true>},
    {"scePvfPixelToPointH", Convert<false, false>}, {"scePvfPixelToPointV", Convert<true, false>}, {"scePvfPointToPixelH", Convert<false, true>}, {"scePvfPointToPixelV", Convert<true, true>},
};
}   // namespace

std::span<const VitaNamed> VitaFont() { return kFont; }
}   // namespace vita
