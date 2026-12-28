// SPDX-License-Identifier: GPL-3.0-or-later
// cellPngDec and cellJpgDec: PNG and JPEG files into pixels, as programs load their textures. The reading itself is in ../loader/picture_file.
// Functions, structures and error numbers from PSL1GHT's pngdec/pngdec.h and jpgdec/jpgdec.h (MIT, commit 44970be).
//
// A program makes a decoder, opens a file in it (by name, in memory, or handed over piece by piece by a function of its own), asks how
// large the picture is, says in which form it wants the pixels, and gets them. All is done at once here; it takes guest time.
#include "../loader/picture_file.h"
#include "../lv2/lv2.h"

#include <algorithm>
#include <cstring>
#include <map>

namespace ps3::lv2
{
namespace
{
// (the two libraries' errors are the same but for the number in front; Jpeg() says which is meant)
constexpr uint32_t kPng = 0x80611200, kJpeg = 0x80611100;
constexpr uint32_t kHeader = 1, kFormat = 2, kArgument = 3, kOrder = 4, kFatal = 6, kOpenFile = 7;
constexpr size_t kMostFile = 64 << 20;
constexpr uint32_t kGrey = 1, kRgb = 2, kPalette = 4, kGreyAlpha = 9, kRgba = 10, kArgb = 20; // forms of pixels

struct Wish // how the program wants the pixels
{
    uint32_t form = kArgb, alpha = 0xFF, scale = 1, lines = 0;
    bool fixed_alpha = false, from_bottom = false;
    uint32_t width = 0, height = 0; // what comes out
};
struct Stream : Wish
{
    bool jpeg = false;
    std::vector<uint8_t> file;
    PictureFile picture; // (without its pixels: those belong to the one call that decodes)
    bool header = false, set = false;
};
std::map<uint32_t, bool> s_decoders; // and which kind
std::map<uint32_t, Stream> s_streams;
uint32_t s_next = 0;
uint32_t s_room = 0; // a page for what we hand to functions of the program

uint32_t Error(bool jpeg, uint32_t which) { return (jpeg ? kJpeg : kPng) | which; }
Stream* Find(uint32_t decoder, uint32_t stream, bool jpeg)
{
    const auto d = s_decoders.find(decoder);
    const auto s = s_streams.find(stream);
    return d == s_decoders.end() || d->second != jpeg || s == s_streams.end() || s->second.jpeg != jpeg ? nullptr : &s->second;
}
uint32_t PartsOf(uint32_t form) { return form == kGrey || form == kPalette ? 1 : form == kGreyAlpha ? 2 : form == kRgb ? 3 : 4; }

template <bool J> uint32_t Create(uint32_t answer, uint32_t in, uint32_t out)
{
    if (!Memory_Usable(answer, 4) || !Memory_Usable(in, 28)) return Error(J, kArgument);
    const uint32_t id = 0x100 + 4 * s_next++;
    s_decoders[id] = J;
    Write<uint32_t>(answer, id);
    if (out) Write<uint32_t>(out, 0); // the library's version. This isn't the console's, so it has none of its numbers
    return kOk;
}
template <bool J> uint32_t Destroy(uint32_t decoder)
{
    const auto d = s_decoders.find(decoder);
    if (d == s_decoders.end() || d->second != J) return Error(J, kArgument);
    s_decoders.erase(d);
    return kOk;
}
// source: from where (0 a file, 1 memory), the name, 64 bits of offset, size (0: all), address, size
uint32_t OpenAny(Ppu& c, bool jpeg, uint32_t decoder, uint32_t answer, uint32_t source, uint32_t opened, uint32_t control)
{
    const auto d = s_decoders.find(decoder);
    if (d == s_decoders.end() || d->second != jpeg || !Memory_Usable(answer, 4) || !Memory_Usable(source, 32)) return Error(jpeg, kArgument);
    Stream s;
    s.jpeg = jpeg;
    const uint32_t from = Read<uint32_t>(source);
    if (control && Memory_Usable(control, 8) && Read<uint32_t>(control))
    {
        // the program hands it over: each time we say how much we have used, and it says where the next piece lies
        const uint32_t function = Read<uint32_t>(control), argument = Read<uint32_t>(control + 4);
        if (!s_room) s_room = Memory_NewStack(0x10000);
        if (!s_room) return Error(jpeg, kFatal);
        const uint32_t used = s_room, piece = s_room + 16;
        for (uint32_t size = 0; s.file.size() < kMostFile && !PictureFileEnd(s.file.data(), s.file.size());)
        {
            Write<uint32_t>(used, size);
            Write<uint32_t>(piece, 0), Write<uint32_t>(piece + 4, 0);
            CallProgram(c, function, { used, piece, argument });
            const uint32_t at = Read<uint32_t>(piece);
            size = Read<uint32_t>(piece + 4);
            if (!size) break;
            if (!Memory_Usable(at, size)) return Error(jpeg, kFormat);
            s.file.insert(s.file.end(), g_memory + at, g_memory + at + size);
        }
    }
    else if (from == 0)
    {
        s.file = Files_Whole(ReadText(Read<uint32_t>(source + 4)), kMostFile);
        if (s.file.empty()) return Error(jpeg, kOpenFile);
        const uint64_t offset = Read<uint64_t>(source + 8);
        const uint32_t size = Read<uint32_t>(source + 16);
        s.file.erase(s.file.begin(), s.file.begin() + int64_t(std::min<uint64_t>(offset, s.file.size())));
        if (size && size < s.file.size()) s.file.resize(size);
        Sleep(Now() + kUnitsPerSecond / 10000 + s.file.size() * (kUnitsPerSecond / 50'000'000)); // (as reading a file does: lv2_files.cpp)
    }
    else if (from == 1)
    {
        const uint32_t at = Read<uint32_t>(source + 20), size = Read<uint32_t>(source + 24);
        if (!size || size > kMostFile || !Memory_Usable(at, size)) return Error(jpeg, kArgument);
        s.file.assign(g_memory + at, g_memory + at + size);
    }
    else return Error(jpeg, kArgument);
    const uint32_t id = 0x100 + 4 * s_next++;
    s_streams[id] = std::move(s);
    Write<uint32_t>(answer, id);
    if (opened) Write<uint32_t>(opened, 0);
    return kOk;
}
template <bool J, bool Ext> void Open(Ppu& c)
{
    const auto r = [&](int k) { return uint32_t(c.r[k]); };
    AnswerError(c, OpenAny(c, J, r(3), r(4), r(5), r(6), Ext ? r(7) : 0));
}
template <bool J> uint32_t Close(uint32_t decoder, uint32_t stream)
{
    if (!Find(decoder, stream, J)) return Error(J, kArgument);
    s_streams.erase(stream);
    return kOk;
}

uint32_t FormOf(const PictureFile& p) // as the file has it
{
    if (p.kind == PictureFile::Kind::Jpeg) return p.parts == 1 ? kGrey : 3; // (3: brightness and two colours)
    static constexpr uint32_t kForms[7] = { kGrey, 0, kRgb, kPalette, kGreyAlpha, 0, kRgba };
    return kForms[p.colour_type];
}
template <bool J> uint32_t Header(uint32_t decoder, uint32_t stream, uint32_t info)
{
    Stream* const s = Find(decoder, stream, J);
    if (!s || !Memory_Usable(info, J ? 16 : 28)) return Error(J, kArgument);
    if (!ReadPictureHeader(s->file.data(), s->file.size(), s->picture) || (s->picture.kind == PictureFile::Kind::Jpeg) != J) return Error(J, kHeader);
    const PictureFile& p = s->picture;
    s->header = true;
    Write<uint32_t>(info, p.width);
    Write<uint32_t>(info + 4, p.height);
    Write<uint32_t>(info + 8, p.parts);
    Write<uint32_t>(info + 12, FormOf(p));
    if (J) return kOk;
    Write<uint32_t>(info + 16, p.depth);
    Write<uint32_t>(info + 20, p.interlaced);
    Write<uint32_t>(info + 24, p.see_through ? 0x10 : 0); // which extra pieces are in the file (the others' bits aren't in PSL1GHT)
    return kOk;
}
uint32_t PngExtHeader(uint32_t decoder, uint32_t stream, uint32_t info, uint32_t more)
{
    if (more) Write<uint64_t>(more, 0);
    return Header<false>(decoder, stream, info);
}
uint32_t JpegExtHeader(uint32_t decoder, uint32_t stream, uint32_t info, uint32_t more)
{
    const uint32_t e = Header<true>(decoder, stream, info);
    if (e == kOk && more) Write<uint64_t>(more, 0), Write<uint32_t>(more + 8, 16); // (what the library needs for itself: nothing)
    return e;
}

uint32_t SetParameters(bool jpeg, uint32_t decoder, uint32_t stream, uint32_t in, uint32_t out)
{
    Stream* const s = Find(decoder, stream, jpeg);
    if (!s || !Memory_Usable(in, jpeg ? 24 : 28) || !Memory_Usable(out, 40)) return Error(jpeg, kArgument);
    if (!s->header) return Error(jpeg, kOrder);
    const uint32_t upside = Read<uint32_t>(in + (jpeg ? 12 : 4));
    s->form = Read<uint32_t>(in + (jpeg ? 16 : 8));
    if (s->form != kGrey && s->form != kRgb && s->form != kPalette && s->form != kGreyAlpha && s->form != kRgba && s->form != kArgb) return Error(jpeg, kArgument);
    if (s->form == kPalette) Log("cellPngDec, not there yet: a palette's numbers as they are (grey comes instead)");
    s->from_bottom = upside == 1;
    if (jpeg)
    {
        s->scale = Read<uint32_t>(in + 4);
        if (s->scale != 1 && s->scale != 2 && s->scale != 4 && s->scale != 8) return Error(jpeg, kArgument);
        s->fixed_alpha = true, s->alpha = Read<uint8_t>(in + 20);
    }
    else
    {
        if (Read<uint32_t>(in + 12) != 8) Log("cellPngDec, not there yet: pixels with other than 8 bits a colour (8 come instead)");
        s->fixed_alpha = Read<uint32_t>(in + 20) == 1, s->alpha = Read<uint32_t>(in + 24) & 255;
    }
    s->width = (s->picture.width + s->scale - 1) / s->scale, s->height = (s->picture.height + s->scale - 1) / s->scale;
    s->set = true, s->lines = 0;
    const uint32_t parts = PartsOf(s->form);
    Write<uint64_t>(out, uint64_t(s->width) * parts);
    Write<uint32_t>(out + 8, s->width);
    Write<uint32_t>(out + 12, s->height);
    Write<uint32_t>(out + 16, parts);
    if (jpeg) Write<uint32_t>(out + 20, upside), Write<uint32_t>(out + 24, s->form), Write<uint32_t>(out + 28, s->scale);
    else Write<uint32_t>(out + 20, 8), Write<uint32_t>(out + 24, upside), Write<uint32_t>(out + 28, s->form);
    Write<uint32_t>(out + 32, 0);
    return kOk;
}
template <bool J> uint32_t Set(uint32_t decoder, uint32_t stream, uint32_t in, uint32_t out) { return SetParameters(J, decoder, stream, in, out); }
// The same, and the picture comes in strips of so many lines
template <bool J> uint32_t ExtSet(uint32_t decoder, uint32_t stream, uint32_t in, uint32_t out, uint32_t strips_in, uint32_t strips_out)
{
    const uint32_t e = SetParameters(J, decoder, stream, in, out);
    if (e != kOk || !strips_in || !strips_out) return e;
    Stream& s = s_streams[stream];
    // PNG: how, how many. JPEG: a place for its own use, how (0: in squares of 8 or 16 lines), how many
    const uint32_t count = Read<uint32_t>(strips_in + (J ? 8 : 4)), step = J && Read<uint32_t>(strips_in + 4) == 0 ? 16 : 1;
    s.lines = std::clamp(count * step, 1u, s.height);
    Write<uint64_t>(strips_out, uint64_t(s.width) * PartsOf(s.form));
    Write<uint32_t>(strips_out + 8, s.lines);
    if (J) Write<uint32_t>(strips_out + 12, 16), Write<uint32_t>(strips_out + 16, 16);
    return kOk;
}

// One line in the form the program wants
void PutLine(const Wish& s, const PictureFile& picture, uint32_t y, uint32_t to)
{
    const uint32_t from = s.from_bottom ? s.height - 1 - y : y, parts = PartsOf(s.form);
    for (uint32_t x = 0; x < s.width; x++)
    {
        uint32_t sum[4] = {}, n = 0; // (made smaller: the average of what becomes one pixel)
        for (uint32_t v = from * s.scale; v < std::min((from + 1) * s.scale, picture.height); v++)
            for (uint32_t u = x * s.scale; u < std::min((x + 1) * s.scale, picture.width); u++, n++)
                for (uint32_t k = 0; k < 4; k++) sum[k] += picture.pixels[(size_t(v) * picture.width + u) * 4 + k];
        const auto part = [&](uint32_t k) { return uint8_t((sum[k] + n / 2) / n); };
        const uint8_t r = part(0), g = part(1), b = part(2), a = s.fixed_alpha ? uint8_t(s.alpha) : part(3);
        uint8_t* const p = g_memory + to + x * parts;
        const uint8_t grey = r == g && g == b ? r : uint8_t((r * 299 + g * 587 + b * 114 + 500) / 1000);
        switch (s.form)
        {
        case kArgb: p[0] = a, p[1] = r, p[2] = g, p[3] = b; break;
        case kRgba: p[0] = r, p[1] = g, p[2] = b, p[3] = a; break;
        case kRgb: p[0] = r, p[1] = g, p[2] = b; break;
        case kGreyAlpha: p[1] = a; [[fallthrough]];
        default: p[0] = grey;
        }
    }
}
// show: a function of the program that gets the picture strip by strip; first: where the first strip goes
uint32_t DecodeAny(Ppu& c, bool jpeg, uint32_t decoder, uint32_t stream, uint32_t data, uint32_t control, uint32_t info, uint32_t show, uint32_t first)
{
    const Stream* const s = Find(decoder, stream, jpeg);
    if (!s || !Memory_Usable(control, 8) || !Memory_Usable(info, jpeg ? 12 : 16)) return Error(jpeg, kArgument);
    if (!s->set) return Error(jpeg, kOrder);
    const uint64_t pitch = Read<uint64_t>(control);
    // The wishes and the pixels are this call's own from here on: a function of the program that gets a strip may read the header again,
    // wish for something else or close the file
    const Wish wish = *s;
    const uint32_t line = wish.width * PartsOf(wish.form);
    PictureFile picture;
    if (!ReadPicture(s->file.data(), s->file.size(), picture)) return Error(jpeg, kFormat);
    Self().c.budget -= int64_t(picture.width) * picture.height * 20; // (about 0.01 s for a million pixels: unsettled)
    const uint32_t function = show && Memory_Usable(show, 8) ? Read<uint32_t>(show) : 0;
    if (!function)
    {
        // (a pitch of more than all memory first: times the lines it could wrap round to something small)
        if (pitch < line || pitch > UINT32_MAX || !Memory_Usable(data, pitch * (wish.height - 1) + line)) return Error(jpeg, kArgument);
        for (uint32_t y = 0; y < wish.height; y++) PutLine(wish, picture, y, uint32_t(data + y * pitch));
    }
    else
    {
        if (!s_room) s_room = Memory_NewStack(0x10000);
        if (!s_room) return Error(jpeg, kFatal);
        const uint32_t about = s_room + 0x100, next = s_room + 0x200, argument = Read<uint32_t>(show + 4);
        uint32_t to = first && Memory_Usable(first, 4) ? Read<uint32_t>(first) : data;
        const uint32_t strip = wish.lines ? wish.lines : wish.height;
        for (uint32_t y = 0; y < wish.height; y += strip)
        {
            const uint32_t lines = std::min(strip, wish.height - y);
            if (!Memory_Usable(to, uint64_t(line) * lines)) return Error(jpeg, kArgument);
            for (uint32_t k = 0; k < lines; k++) PutLine(wish, picture, y + k, to + k * line);
            std::memset(g_memory + about, 0, 72);
            Write<uint64_t>(about, line), Write<uint32_t>(about + 8, wish.height), Write<uint64_t>(about + 16, 0), Write<uint32_t>(about + 24, y);
            Write<uint64_t>(about + 32, line), Write<uint32_t>(about + 40, lines);
            if (jpeg) Write<uint32_t>(about + 44, PartsOf(wish.form)), Write<uint32_t>(about + 48, to);
            else Write<uint32_t>(about + 44, 8), Write<uint32_t>(about + 48, PartsOf(wish.form)), Write<uint32_t>(about + 52, y + lines), Write<uint32_t>(about + 56, 0), Write<uint32_t>(about + 60, to);
            Write<uint32_t>(next, to);
            CallProgram(c, function, { about, next, argument });
            if (!Find(decoder, stream, jpeg)) return Error(jpeg, kArgument); // (the program is free to close it)
            to = Read<uint32_t>(next);
        }
    }
    if (jpeg) Write<uint32_t>(info, 0), Write<uint32_t>(info + 4, wish.height), Write<uint32_t>(info + 8, 0);
    else Write<uint32_t>(info, picture.see_through ? 0x10 : 0), Write<uint32_t>(info + 4, 0), Write<uint32_t>(info + 8, 0), Write<uint32_t>(info + 12, 0);
    return kOk;
}
template <bool J, bool Ext> void Decode(Ppu& c)
{
    const auto r = [&](int k) { return uint32_t(c.r[k]); };
    AnswerError(c, DecodeAny(c, J, r(3), r(4), r(5), r(6), r(7), Ext ? r(8) : 0, Ext ? r(9) : 0));
}
} // namespace

void Pictures_Start()
{
    s_decoders.clear(), s_streams.clear();
    s_next = s_room = 0;
    AddLibrary({ { "cellPngDec", 0x157D30C5, LV2_CALL(Create<false>) }, { "cellPngDec", 0x48436B2D, LV2_CALL(Create<false>) }, { "cellPngDec", 0x820DAE1A, LV2_CALL(Destroy<false>) },
                 { "cellPngDec", 0xD2BC5BFD, Open<false, false> }, { "cellPngDec", 0x0C515302, Open<false, true> }, { "cellPngDec", 0x5B3D1FF1, LV2_CALL(Close<false>) },
                 { "cellPngDec", 0x9CCDCC95, LV2_CALL(Header<false>) }, { "cellPngDec", 0x8B33F863, LV2_CALL(PngExtHeader) }, { "cellPngDec", 0xE97C9BD4, LV2_CALL(Set<false>) },
                 { "cellPngDec", 0x9E9D7D42, LV2_CALL(ExtSet<false>) }, { "cellPngDec", 0x2310F155, Decode<false, false> }, { "cellPngDec", 0x726FC1D0, Decode<false, true> } });
    AddLibrary({ { "cellJpgDec", 0xA7978F59, LV2_CALL(Create<true>) }, { "cellJpgDec", 0xD8EA91F8, LV2_CALL(Destroy<true>) }, { "cellJpgDec", 0x976CA5C2, Open<true, false> },
                 { "cellJpgDec", 0xA9F703E3, Open<true, true> }, { "cellJpgDec", 0x9338A07A, LV2_CALL(Close<true>) }, { "cellJpgDec", 0x6D9EBCCF, LV2_CALL(Header<true>) },
                 { "cellJpgDec", 0xB91EB3D2, LV2_CALL(JpegExtHeader) }, { "cellJpgDec", 0xE08F3910, LV2_CALL(Set<true>) }, { "cellJpgDec", 0x65CBBB16, LV2_CALL(ExtSet<true>) },
                 { "cellJpgDec", 0xAF8BB012, Decode<true, false> }, { "cellJpgDec", 0x716F8792, Decode<true, true> } });
}
} // namespace ps3::lv2
