// SPDX-License-Identifier: GPL-3.0-or-later
// dc_font.cpp: the font behind the console's font call. A console has one in its own memory; ours is drawn
// from two free fonts by tools/dreamcast/font.py, which describes its form, the order of the letters and
// how the two .inc files are packed. This is the other half: it unpacks them, once, when the first
// machine is made (about 4 million dots, some hundredths of a second).
#include "dreamcast/dc_machine.h"

#include <mutex>

// (each under its font's own licence: dc_font_LICENSE.txt)
static const char DEJAVU[] =
#include "dreamcast/dc_font_dejavu.inc"
    ;
static const char NOTO[] =
#include "dreamcast/dc_font_noto.inc"
    ;

namespace
{
// Bits from the text: an adaptive binary range coder. Guess k says how likely the next bit is 0, in 2048ths.
class Unpacker
{
public:
    explicit Unpacker(const char* text) : text_(text) { for (int i = 0; i < 4; i++) code_ = code_ << 8 | Byte(); }

    int Bit(size_t k)
    {
        uint16_t& p = guess_[k];
        const uint32_t part = (range_ >> 11) * p;
        const int b = code_ >= part;
        if (b) code_ -= part, range_ -= part, p = uint16_t(p - (p >> 4));
        else range_ = part, p = uint16_t(p + ((2048 - p) >> 4));
        while (range_ < 1u << 24) code_ = code_ << 8 | Byte(), range_ <<= 8;
        return b;
    }

private:
    uint32_t Byte()                                 // five characters are four bytes; zeros behind the end
    {
        if (!left_)
        {
            word_ = 0, left_ = 4;
            if (*text_) for (int i = 0; i < 5; i++, text_++) word_ = word_ * 85 + uint32_t(*text_ - 35 - (*text_ > '?') - (*text_ > '\\'));
        }
        return word_ >> 8 * --left_ & 0xFF;
    }

    const char* text_;
    uint32_t code_ = 0, range_ = 0xFFFFFFFF, word_ = 0;
    int left_ = 0;
    std::vector<uint16_t> guess_ = std::vector<uint16_t>(3 * 32768 + 1, uint16_t(1024));
};

// One file's letters, laid over what `out` already holds
void Unpack(const char* text, uint8_t* out)
{
    struct Group { int count, w, h; };
    Unpacker bits(text);
    for (const Group& g : {Group{288, 12, 24}, Group{7056 + 22, 24, 24}, Group{129, 32, 32}})
        for (int letter = 0; letter < g.count; letter++, out += g.w * g.h / 8)
        {
            if (!bits.Bit(3 * 32768)) continue;     // not in this file
            uint32_t above = 0, above2 = 0;         // the rows before, the leftmost dot in bit w - 1
            for (int y = 0; y < g.h; y++)
            {
                uint32_t row = 0;
                // the guess: 4 dots before this one, 6 of the row above (2 to the left, 3 to the right), 5 of the one above that
                const uint64_t a = uint64_t(above) << 3, b = uint64_t(above2) << 2;
                for (int x = 0; x < g.w; x++)
                {
                    const int right = g.w - 1 - x;
                    const size_t k = (row & 15) << 11 | (a >> right & 63) << 5 | (b >> right & 31);
                    const uint32_t dot = uint32_t(bits.Bit(size_t(g.w / 12 - 1) * 32768 + k));
                    row = row << 1 | dot;
                    // the pictures (32 dots wide) stand on their heads and mirrored
                    const int at = g.w == 32 ? g.w * g.h - 1 - (y * g.w + x) : y * g.w + x;
                    if (dot) out[at / 8] |= uint8_t(0x80 >> at % 8);
                }
                above2 = above, above = row;
            }
        }
}
}

const std::vector<uint8_t>& DcFont()
{
    static std::vector<uint8_t> font;
    static std::once_flag once;
    std::call_once(once, [] {
        font.resize(DC_FONT_SIZE + 16);             // (as the machine's other memories: an access may start on the last byte)
        Unpack(DEJAVU, font.data());
        Unpack(NOTO, font.data());
    });
    return font;
}
