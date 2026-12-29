// SPDX-License-Identifier: GPL-3.0-or-later
#include "rsx_inside.h"

#include <algorithm>
#include <map>
#include <set>

namespace ps3::rsx
{
using lv2::Read;
using lv2::Write;

bool (*g_show)(uint32_t) = [](uint32_t) { return true; };
bool (*g_all_shown)() = [] { return true; };
uint64_t (*g_clock)() = [] { return uint64_t(0); };
uint64_t g_most_work = 1 << 28; // a program of 1,100 instructions on every pixel of 1280 x 720; up to about a minute of the PC's time, the slowest operations on all of it

namespace
{
constexpr uint32_t kMegabyte = 0x100000;
constexpr uint32_t kMainMemory = 0xFEED0001; // what "location" registers hold for the program's memory; 0xFEED0000: the RSX's own

uint16_t s_main[512]; // for each MiB of offsets which MiB of addresses, 0xFFFF: none
uint32_t s_registers[8][0x2000 / 4]; // of the eight units ("subchannels") commands can go to
uint64_t s_drawn_before = 0; // when the count of seen pixels was set back
uint32_t s_return = 0; // where a called list of commands goes back to; 0: not in one

// the 3D unit
enum : uint32_t
{
    kReference = 0x50, kLabelOffset = 0x64, kLabelWait = 0x68, kLabelWrite = 0x6C,
    kColour0Place = 0x194, kDepthPlace = 0x198, kColour1Place = 0x18C, kColour2Place = 0x1B4, kColour3Place = 0x1B8,
    kWidth = 0x200, kHeight = 0x204, kFormat = 0x208, kColour0Pitch = 0x20C, kColour0Offset = 0x210, kDepthOffset = 0x214, kColour1Offset = 0x218,
    kColour1Pitch = 0x21C, kTargets = 0x220, kDepthPitch = 0x22C, kColour2Pitch = 0x280, kColour2Offset = 0x288,
    kBeginEnd = 0x1808, kColourMask = 0x324, kScissorX = 0x8C0, kScissorY = 0x8C4,
    kCountAnew = 0x17C8, kCount = 0x17CC, kReport = 0x1800, kBackOffset = 0x1D6C, kBackWrite = 0x1D70, kTextureWrite = 0x1D74, kClearDepth = 0x1D8C, kClearColour = 0x1D90, kClear = 0x1D94,
};
} // namespace
uint32_t Reg(uint32_t unit, uint32_t method) { return s_registers[unit][method / 4]; }

void Missing(const char* what)
{
    static std::set<std::string> said;
    if (said.insert(what).second) lv2::Log(std::string("RSX, not there yet: ") + what);
}

// ---------------------------------------------------------------- pixels
uint32_t From565(uint32_t v)
{
    const uint32_t r = v >> 11 & 31, g = v >> 5 & 63, b = v & 31;
    return 0xFF000000 | (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
}
uint32_t To565(uint32_t v) { return (v >> 19 & 31) << 11 | (v >> 10 & 63) << 5 | (v >> 3 & 31); }
namespace
{
uint32_t SwapRedBlue(uint32_t v) { return (v & 0xFF00FF00) | (v >> 16 & 0xFF) | (v & 0xFF) << 16; }

} // namespace
// Commands come from the program, and their numbers may be anything: a pitch of 0 would let one command write the same line
// four billion times. More than this many pixels or bytes (four times the largest picture, 4096 x 4096) is no real command.
bool TooMuch(uint64_t width, uint64_t height)
{
    if (width * height <= 4 * 4096 * 4096) return false;
    Missing("a command on more than 64 million pixels");
    return true;
}

// The target's area, cut to the scissor. No target is larger than 4096 x 4096, whatever the registers say: what lies further out is nowhere
// (a line's pixels would come out in the next line, and the graphics card would be told to clear a rectangle of less than nothing)
Area Drawable()
{
    const auto cut = [](uint32_t a, uint32_t b) {
        const uint32_t from = std::max(a & 0xFFFF, b & 0xFFFF), to = std::min({ (a & 0xFFFF) + (a >> 16), (b & 0xFFFF) + (b >> 16), 4096u });
        return std::pair(from, std::max(from, to));
    };
    const auto [left, right] = cut(Reg(0, kWidth), Reg(0, kScissorX));
    const auto [top, bottom] = cut(Reg(0, kHeight), Reg(0, kScissorY));
    return { left, top, right, bottom };
}

// Memory as commands name it need not lie in one piece: if it doesn't, everything is meant
void TakeAt(uint32_t location, uint32_t offset, uint64_t size, bool only_look)
{
    if (!g_keep || !size) return;
    uint32_t at = Address(location, offset, size);
    if (!at) at = 0, size = 1ull << 32;
    only_look ? g_keep->look(at, size) : g_keep->take(at, size);
    if (!only_look) g_memory_changes++;
}

namespace
{
void Mark() // the program may wait for what is written now, and look at every picture then
{
    if (g_keep) g_keep->mark();
    g_memory_changes++;
}
// With the graphics card. False: it can't, or only parts of a colour are meant
bool ClearByCard(uint32_t what, const Area& a)
{
    const uint32_t format = Reg(0, kFormat), colour = format & 31, depth = format >> 5 & 7, targets = Reg(0, kTargets);
    CardDrawing c;
    c.width = std::min((Reg(0, kWidth) & 0xFFFF) + (Reg(0, kWidth) >> 16), 4096u), c.height = std::min((Reg(0, kHeight) & 0xFFFF) + (Reg(0, kHeight) >> 16), 4096u);
    c.area = a;
    if (what & 0xF0 && targets & 15)
    {
        if ((what & 0xF0) != 0xF0 || (Reg(0, kColourMask) & 0x01010101) != 0x01010101 || (colour != 3 && colour != 5 && colour != 8)) return false;
        c.small = colour == 3;
        const uint32_t places[4] = { kColour0Place, kColour1Place, kColour2Place, kColour3Place }, offsets[4] = { kColour0Offset, kColour1Offset, kColour2Offset, kColour2Offset + 4 };
        const uint32_t pitches[4] = { kColour0Pitch, kColour1Pitch, kColour2Pitch, kColour2Pitch + 4 };
        for (uint32_t t = 0; t < 4; t++)
        {
            if (!(targets >> t & 1)) continue;
            const uint32_t pitch = Reg(0, pitches[t]), line = c.width * (c.small ? 2 : 4);
            const uint32_t at = Address(Reg(0, places[t]), Reg(0, offsets[t]), uint64_t(pitch) * (c.height - 1) + line);
            if (!at || pitch < line) return false;
            c.colour[c.colours++].place = { at, pitch };
        }
    }
    if (what & 3 && (depth != 1 || what & 1)) // (16 bits of depth have no stencil)
    {
        if (depth != 1 && depth != 2) return false;
        c.has_depth = true, c.deep = depth == 2;
        const uint32_t pitch = Reg(0, kDepthPitch), line = c.width * (c.deep ? 4 : 2);
        const uint32_t at = Address(Reg(0, kDepthPlace), Reg(0, kDepthOffset), uint64_t(pitch) * (c.height - 1) + line);
        if (!at || pitch < line) return false;
        c.depth_place = { at, pitch };
    }
    if (!c.colours && !c.has_depth) return false;
    return g_keep->clear(c, Reg(0, kClearColour), Reg(0, kClearDepth), what & 1, what & 2);
}
void Clear(uint32_t what)
{
    const uint32_t format = Reg(0, kFormat), colour = format & 31, depth = format >> 5 & 7;
    if (format >> 12 & 15) Missing("smoothed edges (clearing only the first sample)");
    const bool swizzled = (format >> 8 & 15) == 2;
    const uint32_t wide = 1u << std::min(format >> 16 & 255, 31u), high = 1u << std::min(format >> 24, 31u);
    const Area a = Drawable();
    if (swizzled && (wide > 4096 || high > 4096 || a.right > wide || a.bottom > high)) return Missing("clearing a swizzled target of this size");
    const auto length = [&](uint32_t pitch, uint32_t size) { return swizzled ? uint64_t(wide) * high * size : uint64_t(pitch) * (a.bottom - 1) + uint64_t(a.right) * size; };
    const auto place = [&](uint32_t base, uint32_t pitch, uint32_t x, uint32_t y, uint32_t size) { return swizzled ? base + Swizzled(x, y, wide, high) * size : base + y * pitch + x * size; };
    if (a.left == a.right || a.top == a.bottom || TooMuch(a.right - a.left, a.bottom - a.top)) return;
    if (g_keep && !swizzled && ClearByCard(what, a)) return;

    if (what & 0xF0)
    {
        // red, green, blue, alpha: only those asked for and not masked
        const uint32_t mask_register = Reg(0, kColourMask);
        uint32_t mask = 0;
        if (what & 0x10 && mask_register & 0x00010000) mask |= 0x00FF0000;
        if (what & 0x20 && mask_register & 0x00000100) mask |= 0x0000FF00;
        if (what & 0x40 && mask_register & 0x00000001) mask |= 0x000000FF;
        if (what & 0x80 && mask_register & 0x01000000) mask |= 0xFF000000;
        const uint32_t value = Reg(0, kClearColour), targets = Reg(0, kTargets);
        const struct
        {
            uint32_t place, offset, pitch;
        } target[4] = { { kColour0Place, kColour0Offset, kColour0Pitch }, { kColour1Place, kColour1Offset, kColour1Pitch },
                        { kColour2Place, kColour2Offset, kColour2Pitch }, { kColour3Place, kColour2Offset + 4, kColour2Pitch + 4 } };
        const uint32_t size = colour == 3 ? 2 : 4;
        if (colour != 3 && colour != 4 && colour != 5 && colour != 8) Missing("clearing this colour format");
        else
            for (int t = 0; t < 4; t++)
            {
                if (!(targets >> t & 1)) continue;
                const uint32_t pitch = Reg(0, target[t].pitch), base = Address(Reg(0, target[t].place), Reg(0, target[t].offset), length(pitch, size));
                if (!base) continue;
                if (g_keep) g_keep->take(base, length(pitch, size)), g_memory_changes++;
                for (uint32_t y = a.top; y < a.bottom; y++)
                    for (uint32_t x = a.left; x < a.right; x++)
                    {
                        const uint32_t at = place(base, pitch, x, y, size);
                        if (size == 4) Write<uint32_t>(at, (Read<uint32_t>(at) & ~mask) | (value & mask));
                        else Write<uint16_t>(at, uint16_t((Read<uint16_t>(at) & ~To565(mask)) | (To565(value) & To565(mask))));
                    }
            }
    }
    if (what & 3)
    {
        const uint32_t size = depth == 1 ? 2 : 4, value = Reg(0, kClearDepth), pitch = Reg(0, kDepthPitch);
        const uint32_t mask = (what & 1 ? 0xFFFFFF00 : 0) | (what & 2 ? 0xFF : 0);
        const uint32_t base = Address(Reg(0, kDepthPlace), Reg(0, kDepthOffset), length(pitch, size));
        if (base && g_keep) g_keep->take(base, length(pitch, size)), g_memory_changes++;
        if (base && (depth == 1 || depth == 2))
            for (uint32_t y = a.top; y < a.bottom; y++)
                for (uint32_t x = a.left; x < a.right; x++)
                {
                    const uint32_t at = place(base, pitch, x, y, size);
                    if (size == 4) Write<uint32_t>(at, (Read<uint32_t>(at) & ~mask) | (value & mask));
                    else if (what & 1) Write<uint16_t>(at, uint16_t(value));
                }
    }
}

// ---------------------------------------------------------------- unit 1: memory from here to there
void Copy()
{
    const uint32_t length = Reg(1, 0x31C), lines = Reg(1, 0x320), format = Reg(1, 0x324), step_in = format & 255, step_out = format >> 8 & 255;
    const int32_t pitch_in = int32_t(Reg(1, 0x314)), pitch_out = int32_t(Reg(1, 0x318));
    if (!length || !lines || !step_in || !step_out || TooMuch(length / 4 + 16, lines)) return; // (starting a line takes time too)
    if (g_keep) // (a pitch may lead backwards: then all of it)
    {
        const auto whole = [&](int32_t pitch, uint32_t step) { return pitch < 0 ? uint64_t(1) << 32 : uint64_t(pitch) * (lines - 1) + uint64_t(length - 1) * step + 1; };
        TakeAt(Reg(1, 0x184), Reg(1, 0x30C), whole(pitch_in, step_in), true);
        TakeAt(Reg(1, 0x188), Reg(1, 0x310), whole(pitch_out, step_out));
    }
    for (uint32_t y = 0; y < lines; y++)
    {
        const uint32_t from = Address(Reg(1, 0x184), Reg(1, 0x30C) + y * uint32_t(pitch_in), uint64_t(length - 1) * step_in + 1);
        const uint32_t to = Address(Reg(1, 0x188), Reg(1, 0x310) + y * uint32_t(pitch_out), uint64_t(length - 1) * step_out + 1);
        if (!from || !to) return;
        if (step_in == 1 && step_out == 1) std::memmove(lv2::g_memory + to, lv2::g_memory + from, length);
        else
            for (uint32_t x = 0; x < length; x++) lv2::g_memory[to + x * step_out] = lv2::g_memory[from + x * step_in];
    }
}

// ---------------------------------------------------------------- unit 6: a picture from memory, scaled, into the 2D target of unit 3
void Scale()
{
    if (Reg(6, 0x198) != 0x313371C3) return Missing("scaling into a swizzled picture");
    const uint32_t to_format = Reg(3, 0x300), format = Reg(6, 0x300), pitch = Reg(6, 0x404) & 0xFFFF, origin = Reg(6, 0x404) >> 16 & 255;
    if (Reg(6, 0x304) != 3) return Missing("mixing pictures in 2D");
    if (Reg(6, 0x404) >> 24) Missing("smooth scaling in 2D (taking the nearest pixel)");
    const uint32_t size_in = format == 7 ? 2 : 4, size_out = to_format == 4 ? 2 : 4;
    if (format != 3 && format != 4 && format != 7 && format != 0xC && format != 0xD) return Missing("this picture format in 2D");
    if (to_format != 4 && to_format != 0xA && to_format != 0xB) return Missing("this target format in 2D");
    const int32_t clip_x = int16_t(Reg(6, 0x308)), clip_y = int16_t(Reg(6, 0x308) >> 16), clip_w = Reg(6, 0x30C) & 0xFFFF, clip_h = Reg(6, 0x30C) >> 16;
    const int32_t out_x = int16_t(Reg(6, 0x310)), out_y = int16_t(Reg(6, 0x310) >> 16), out_w = Reg(6, 0x314) & 0xFFFF, out_h = Reg(6, 0x314) >> 16;
    const int64_t step_x = int32_t(Reg(6, 0x318)), step_y = int32_t(Reg(6, 0x31C)); // 20 bits behind the point
    const int32_t in_w = Reg(6, 0x400) & 0xFFFF, in_h = Reg(6, 0x400) >> 16;
    const int64_t in_x = int64_t(Reg(6, 0x40C) & 0xFFFF) << 16, in_y = int64_t(Reg(6, 0x40C) >> 16) << 16; // 4 bits behind the point
    const uint32_t to_pitch = Reg(3, 0x304) >> 16;
    // "centre": a pixel's place is its middle, so half a step is added
    const int64_t half_x = origin == 1 ? step_x / 2 : 0, half_y = origin == 1 ? step_y / 2 : 0;
    if (TooMuch(uint64_t(std::min(out_w, clip_w)), uint64_t(std::min(out_h, clip_h)))) return;
    const int32_t left = std::max({ out_x, clip_x, 0 }), right = std::min(out_x + out_w, clip_x + clip_w), bottom = std::min(out_y + out_h, clip_y + clip_h);
    if (left >= right || bottom <= 0) return;
    // (to the end of the last line: a line may be longer than the way to the next one)
    TakeAt(Reg(6, 0x184), Reg(6, 0x408), uint64_t(pitch) * uint32_t(std::max(in_h, 1) - 1) + uint64_t(std::max(in_w, 1)) * size_in, true);
    TakeAt(Reg(3, 0x188), Reg(3, 0x30C), uint64_t(to_pitch) * uint32_t(bottom - 1) + uint64_t(right) * size_out);
    const uint32_t wide = uint32_t(right - left);
    static std::vector<uint32_t> places; // for each pixel of a line, which one of the picture's it shows
    static std::vector<uint8_t> line;    // as it goes to memory
    places.resize(wide), line.resize(size_t(wide) * size_out);
    for (uint32_t k = 0; k < wide; k++) places[k] = uint32_t(std::clamp(int32_t((in_x + half_x + (left - out_x + int64_t(k)) * step_x) >> 20), 0, std::max(in_w - 1, 0))) * size_in;
    const auto pixel = [=](const uint8_t* from, uint8_t* to) {
        uint32_t p;
        if (size_in == 2)
        {
            uint16_t two;
            std::memcpy(&two, from, 2);
            p = From565(Swap(two));
        }
        else std::memcpy(&p, from, 4), p = Swap(p);
        if (format == 0xC || format == 0xD) p = SwapRedBlue(p);
        if (format == 4 || format == 0xD) p |= 0xFF000000;
        if (size_out == 2)
        {
            const uint16_t two = Swap(uint16_t(To565(p)));
            std::memcpy(to, &two, 2);
        }
        else p = Swap(p), std::memcpy(to, &p, 4);
    };
    int32_t made = -1; // which of the picture's lines "line" shows
    for (int32_t y = std::max({ out_y, clip_y, 0 }); y < bottom; y++)
    {
        const int32_t v = std::clamp(int32_t((in_y + half_y + (y - out_y) * step_y) >> 20), 0, std::max(in_h - 1, 0));
        const uint32_t line_in = Reg(6, 0x408) + uint32_t(v) * pitch, line_out = Reg(3, 0x30C) + uint32_t(y) * to_pitch + uint32_t(left) * size_out;
        // Usually a line lies in memory in one piece, and one look is enough for all of it
        const uint32_t in = Address(Reg(6, 0x184), line_in, uint64_t(std::max(in_w, 1)) * size_in), out = Address(Reg(3, 0x188), line_out, uint64_t(wide) * size_out);
        if (in && out)
        {
            if (v != made)
                for (uint32_t k = 0; k < wide; k++) pixel(lv2::g_memory + in + places[k], line.data() + size_t(k) * size_out);
            made = v;
            std::memcpy(lv2::g_memory + out, line.data(), line.size());
            continue;
        }
        for (uint32_t k = 0; k < wide; k++)
        {
            const uint32_t from = Address(Reg(6, 0x184), line_in + places[k], size_in), to = Address(Reg(3, 0x188), line_out + k * size_out, size_out);
            if (!from || !to) return;
            pixel(lv2::g_memory + from, lv2::g_memory + to);
        }
    }
}

// ---------------------------------------------------------------- unit 5: pixels that stand among the commands
void Inline(uint32_t place, uint32_t value)
{
    const uint32_t format = Reg(3, 0x300);
    if (format != 0xA && format != 0xB) return Missing("pixels among the commands in this format");
    const uint32_t point = Reg(5, 0x304), out = Reg(5, 0x308), in = Reg(5, 0x30C), width = in & 0xFFFF;
    if (!width) return;
    const uint32_t x = place % width, y = place / width;
    if (x >= (out & 0xFFFF) || y >= (out >> 16)) return;
    const uint32_t at = Address(Reg(3, 0x188), Reg(3, 0x30C) + ((point >> 16) + y) * (Reg(3, 0x304) >> 16) + ((point & 0xFFFF) + x) * 4, 4);
    if (!at) return;
    if (g_keep) g_keep->take(at, 4), g_memory_changes++;
    Write<uint32_t>(at, value);
}

// ---------------------------------------------------------------- one register gets a value. False: it has to wait and will be tried again
bool Method(uint32_t unit, uint32_t method, uint32_t value)
{
    if (unit == 0 && method == kLabelWait) return Read<uint32_t>(kLabels + (Reg(0, kLabelOffset) & 0xFF0)) == value;
    if (unit == 7 && method == (kShow & 0x1FFC)) return Mark(), g_show(value);
    if (unit == 7 && method == (kWaitShown & 0x1FFC)) return g_all_shown();
    s_registers[unit][method / 4] = value;
    switch (unit)
    {
    case 0:
        switch (method)
        {
        case kReference: Mark(); Write<uint32_t>(kControl + 8, value); break;
        case kLabelWrite: Mark(); Write<uint32_t>(kLabels + (Reg(0, kLabelOffset) & 0xFF0), value); break;
        case kBackWrite: Mark(); Write<uint32_t>(kLabels + (Reg(0, kBackOffset) & 0xFF0), SwapRedBlue(value)); break; // it goes the way colours go
        case kTextureWrite: Mark(); Write<uint32_t>(kLabels + (Reg(0, kBackOffset) & 0xFF0), value); break;
        case kReport:
        {
            Mark();
            const uint32_t at = kReports + (value & 0x7FF0);
            Write<uint64_t>(at, g_clock());
            // Type 1: how many pixels were nearer than what was there before. They aren't counted yet: whatever was drawn counts as
            // seen, all over the target. A game that asks whether a thing is hidden draws it then, and nothing vanishes
            const Area a = Drawable();
            const uint32_t seen = value >> 24 == 1 && g_drawn != s_drawn_before ? (a.right - a.left) * (a.bottom - a.top) : 0;
            Write<uint32_t>(at + 8, seen);
            Write<uint32_t>(at + 12, 0);
            break;
        }
        case kCountAnew: s_drawn_before = g_drawn; break;
        case kBeginEnd: // (drawings while the count is off don't count)
        {
            const uint64_t before = g_drawn;
            Draw_Method(method, value);
            if (!(Reg(0, kCount) & 1)) s_drawn_before += g_drawn - before;
            break;
        }
        case kClear: Clear(value); break;
        default: Draw_Method(method, value); break;
        }
        break;
    case 1:
        if (method == 0x328) Copy();
        break;
    case 5:
        if (method >= 0x400) Inline((method - 0x400) / 4, value);
        break;
    case 6:
        if (method == 0x40C) Scale();
        break;
    }
    return true;
}
} // namespace

uint32_t Address(uint32_t location, uint32_t offset, uint64_t size)
{
    if (size == 0) return 0;
    if (location != kMainMemory) return offset < kLocalSize && size <= kLocalSize - offset ? kLocal + offset : 0;
    constexpr uint64_t all = sizeof s_main / sizeof *s_main * uint64_t(kMegabyte);
    if (offset >= all || size > all - offset) return 0;
    const uint32_t first = offset / kMegabyte, last = uint32_t((offset + size - 1) / kMegabyte);
    for (uint32_t k = first; k <= last; k++) // in one piece, or not at all
        if (s_main[k] == 0xFFFF || s_main[k] != uint32_t(s_main[first]) + (k - first)) return 0;
    const uint32_t at = uint32_t(s_main[first]) * kMegabyte + offset % kMegabyte;
    return lv2::Memory_Usable(at, size) ? at : 0;
}
void MapMain(uint32_t offset, uint32_t address, uint32_t size)
{
    for (uint32_t k = 0; k < size / kMegabyte && offset / kMegabyte + k < 512; k++) s_main[offset / kMegabyte + k] = uint16_t(address / kMegabyte + k);
}
void UnmapMain(uint32_t offset)
{
    if (offset / kMegabyte < 512) s_main[offset / kMegabyte] = 0xFFFF;
}
bool OffsetOf(uint32_t address, uint32_t& offset)
{
    if (address >= kLocal && address - kLocal < kLocalSize) return offset = address - kLocal, true;
    for (uint32_t k = 0; k < 512; k++)
        if (s_main[k] != 0xFFFF && s_main[k] == address / kMegabyte) return offset = k * kMegabyte + address % kMegabyte, true;
    return false;
}

void Reset()
{
    std::fill(std::begin(s_main), std::end(s_main), uint16_t(0xFFFF));
    std::memset(s_registers, 0, sizeof s_registers);
    s_registers[0][kColourMask / 4] = 0x01010101;
    s_registers[0][kScissorX / 4] = s_registers[0][kScissorY / 4] = 4096u << 16;
    s_registers[0][0x1828 / 4] = s_registers[0][0x182C / 4] = 0x1B02; // triangles are filled
    s_registers[0][0x1834 / 4] = 0x901, s_registers[0][0x1830 / 4] = 0x405;
    s_registers[0][0x368 / 4] = 0x1D01;
    s_registers[0][0x398 / 4] = 0x3F800000; // depth ends at 1
    s_registers[0][0xA6C / 4] = 0x201, s_registers[0][0x308 / 4] = 0x207;
    s_registers[0][0x314 / 4] = 0x10001, s_registers[0][0x320 / 4] = 0x80068006;
    s_registers[0][0x1D60 / 4] = 0x40;
    s_registers[0][kCount / 4] = 1;
    s_drawn_before = g_drawn;
    s_return = 0;
    // Memory the program gives back may hold a picture that is still on the card: it comes back while it can, and is forgotten
    lv2::g_memory_given = [](uint32_t address, uint32_t size) {
        if (g_keep) g_keep->take(address, size);
        g_memory_changes++;
    };
    Draw_Reset();
}

bool Run()
{
    bool did = false;
    for (int most = 0; most < 100000; most++) // (a list that jumps to itself is how programs let it wait)
    {
        const uint32_t get = Read<uint32_t>(kControl + 4), put = Read<uint32_t>(kControl);
        if (get == put)
        {
            // (it has caught up: a program that waits for that may write into pictures and textures now)
            if (did && g_keep) g_keep->doubt();
            g_memory_changes += did;
            return did;
        }
        const uint32_t at = Address(kMainMemory, get, 4);
        if (!at) return Missing("commands from memory that isn't open to it"), did;
        const uint32_t w = Read<uint32_t>(at);
        uint32_t next = get + 4;
        if ((w & 0xE0000003) == 0x20000000)
        {
            next = w & 0x1FFFFFFC;
            if (next == get) return did;
        }
        else if ((w & 3) == 2)
        {
            s_return = next;
            next = w & 0x1FFFFFFC;
        }
        else if (w == 0x00020000)
        {
            if (!s_return) return Missing("a return without a call"), did;
            next = s_return;
            s_return = 0;
        }
        else if (w)
        {
            const uint32_t count = w >> 18 & 0x7FF, unit = w >> 13 & 7, method = w & 0x1FFC;
            const uint32_t values = count ? Address(kMainMemory, get + 4, 4 * count) : at;
            if (!values) return Missing("commands from memory that isn't open to it"), did;
            for (uint32_t k = 0; k < count; k++)
            {
                const uint32_t m = w & 0x40000000 ? method : method + 4 * k;
                // (only the first number of a command can wait: programs send such commands with one number)
                if (m < 0x2000 && !Method(unit, m, Read<uint32_t>(values + 4 * k)) && k == 0) return did;
            }
            next += 4 * count;
        }
        Write<uint32_t>(kControl + 4, next);
        did = true;
    }
    return did;
}
} // namespace ps3::rsx
