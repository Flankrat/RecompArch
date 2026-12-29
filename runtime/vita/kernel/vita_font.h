// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Letters for programs that write with the console's fonts (vita_font.cpp): a reader of TrueType files, and what the two libraries keep between calls.
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <vector>

namespace vita
{
// A letter as it lies on the line: left and top say where its picture begins, from the pen to the right and from the line up
struct LetterImage { int left = 0, top = 0, width = 0, height = 0; std::vector<uint8_t> cover; };        // cover: 0 to 255, how much of a pixel is inside

class TrueType
{
public:
    static constexpr int kMost = 1024;                          // pixels: a larger letter isn't drawn
    bool Open(std::vector<uint8_t> bytes);                      // false: it is no TrueType file, or one without outlines or Unicode
    uint32_t Glyph(uint32_t letter) const;                      // 0: there is no such letter in it
    int Advance(uint32_t glyph) const;                          // this and the next ones in the font's own units
    int Pair(uint32_t left, uint32_t right) const;              // how much closer these two stand (below 0), or further apart
    int Units() const { return (int)m_units; }                  // in the height of a line's letters
    int Ascender() const { return m_ascender; }
    int Descender() const { return m_descender; }
    uint32_t Count() const { return m_glyphs; }
    LetterImage Draw(uint32_t glyph, double across, double up) const;       // pixels for one unit

private:
    struct Table { uint32_t at = 0, size = 0; };
    struct Line { double x0, y0, x1, y1; };
    struct Matrix { double a = 1, b = 0, c = 0, d = 1, x = 0, y = 0; };
    uint32_t U8(size_t at) const;
    uint32_t U16(size_t at) const;
    int S16(size_t at) const { return (int16_t)U16(at); }
    uint32_t U32(size_t at) const;
    Table Find(const char* tag) const;
    void Outline(uint32_t glyph, const Matrix& to, std::vector<Line>& out, int& budget) const;

    std::vector<uint8_t> m_bytes;
    size_t m_start = 0, m_map = 0;
    Table m_places, m_shapes, m_widths, m_pairs;
    uint32_t m_units = 0, m_glyphs = 0, m_widthCount = 0;
    int m_ascender = 0, m_descender = 0;
    bool m_longPlaces = false;
};

struct VitaFonts
{
    struct Library { float across = 0, up = 0; uint32_t other = 0; };       // dots an inch; the letter in place of one that isn't there
    struct Font { uint32_t library = 0; std::shared_ptr<const TrueType> letters; float across = 0, up = 0; uint32_t drawn = ~0u; LetterImage image; };     // size in points; the letter drawn last
    std::map<uint32_t, Library> libraries;
    std::map<uint32_t, Font> fonts;
    std::shared_ptr<const TrueType> own;
    bool looked = false, told = false;                          // the free font was looked for; a font in a format of the console's was asked for
    uint32_t next = 0x46500000;                                 // (handles are addresses on the console: these are nobody's)
};
}   // namespace vita
