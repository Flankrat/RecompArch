// SPDX-License-Identifier: GPL-3.0-or-later
// Drawing triangles as the RSX does, on the PC's processor and into the console's own memory: corners are read, run
// through the vertex program, cut to what can be seen, filled 2 x 2 pixels at a time with the pixel program, tested
// against the depth picture and mixed into the target.
//
// This is the slow, plain way. It needs no graphics card, gives the same bytes on every PC, and a program can read the
// result back at once. The fast way (translated for the graphics card) is to be measured against it.
//
// Register numbers and values: PSL1GHT's rsx/nv40.h, rsx/gcm_sys.h and librsx (MIT, commit 44970be); the kinds of numbers
// corners are made of: envytools' rnndb/graph/nv_3ddefs.xml (MIT, commit f102b823). What an operation means where these
// only name it: OpenGL 2.1, whose names and numbers they use. Not said anywhere, chosen here, "unsettled": corners are
// rounded to 1/256 of a pixel, depth to the nearest step, colours between corners stay between 0 and 1, the parts of a
// one-byte texture nobody writes, that x comes first where the bits of x and y take turns, which way round is
// "front" (this way PSL1GHT's sample rsxtest_bump, which leaves out all backs, shows its things from the outside), that
// the mark which starts a strip anew counts only in lists of numbers (OpenGL's rule since 3.1), that a target without
// alpha counts as solid when colours are mixed, and what "mirrored once, then held" (wrap 8) shows at its outer edge: half the border, as OpenGL's
// "clamp" does.
#include "rsx_inside.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <unordered_map>

namespace ps3::rsx
{
namespace
{
enum : uint32_t
{
    kFormat = 0x208, kColour0Pitch = 0x20C, kColour0Offset = 0x210, kDepthOffset = 0x214, kColour1Offset = 0x218, kColour1Pitch = 0x21C,
    kTargets = 0x220, kDepthPitch = 0x22C, kColour2Pitch = 0x280, kColour2Offset = 0x288, kColour0Place = 0x194, kDepthPlace = 0x198,
    kColour1Place = 0x18C, kColour2Place = 0x1B4, kColour3Place = 0x1B8,
    kAlphaTest = 0x304, kAlphaOrder = 0x308, kAlphaLimit = 0x30C, kBlend = 0x310, kBlendFrom = 0x314, kBlendTo = 0x318, kBlendColour = 0x31C,
    kBlendHow = 0x320, kColourMask = 0x324, kStencilBack = 0x328, kStencilFront = 0x348, kFlat = 0x368, kBlendOthers = 0x36C, kMaskOthers = 0x370,
    kLogic = 0x374, kDepthBounds = 0x380, kLineWidth = 0x3B8, kDepthNear = 0x394, kDepthFar = 0x398, kPixelProgram = 0x8E4, kViewX = 0xA00, kViewY = 0xA04, kMove = 0xA20,
    kStretch = 0xA30, kPushFill = 0xA68, kDepthOrder = 0xA6C, kDepthWrite = 0xA70, kDepthTest = 0xA74, kPushSlope = 0xA78, kPushSteps = 0xA7C,
    kCode = 0xB80, kTwoSides = 0x142C, kCutPlanes = 0x1478, kStipple = 0x147C, kInput3 = 0x1500, kArray = 0x1680, kInputScaled = 0xA80, kInput2Whole = 0x1900, kInput4Whole = 0x1980, kFirstIndex = 0x173C, kArrayFormat = 0x1740,
    kBeginEnd = 0x1808, kIndex16 = 0x180C, kIndex32 = 0x1810, kBatch = 0x1814, kInline = 0x1818, kIndexOffset = 0x181C, kIndexPlace = 0x1820,
    kIndexBatch = 0x1824, kFillFront = 0x1828, kFillBack = 0x182C, kCullWhich = 0x1830, kFrontIs = 0x1834, kCull = 0x183C, kTexturePitch = 0x1840,
    kInput2 = 0x1880, kInputBytes = 0x1940, kTexture = 0x1A00, kInput4 = 0x1C00, kPixelControl = 0x1D60, kDepthControl = 0x1D78, kWindow = 0x1D88,
    kRestart = 0x1DAC, kRestartIndex = 0x1DB0, kCodeAt = 0x1E9C, kCodeStart = 0x1EA0, kConstantAt = 0x1EFC, kConstants = 0x1F00, kGamma = 0x1FEC,
    kInputs = 0x1FF0, kOutputs = 0x1FF4, kBooleans = 0x1FF8, kPointSize = 0x1EE0, kSprites = 0x1EE8,
};
constexpr uint32_t kMostCorners = 1 << 22; // of one drawing; more is no real one
constexpr uint32_t kMostDifferent = 1 << 20; // of them that aren't the same: each takes 300 bytes of the PC's memory
uint32_t R(uint32_t method) { return Reg(0, method); }
float F(uint32_t method) { return std::bit_cast<float>(R(method)); }

VertexUnit s_vertex;
uint32_t s_code_word = 0;
Four s_now[16]; // an input that no array feeds has this value
uint32_t s_kind = 0; // what is being drawn; 0: nothing. 1 points, 2 lines, 3 a loop of them, 4 a strip; from 5 on triangles
int Shape() { return s_kind == 1 ? 1 : s_kind < 5 ? 2 : 3; } // how many corners each has
float PointSize(float v) { return v >= 1 ? std::min(v, 8192.f) : 1; } // (what is no number is 1, too)
float LineWidth() { return std::max(float(R(kLineWidth) & 0x1FF) / 8, 1.f); } // (eighths of a pixel; 0 before a program sets it)
bool PointsHaveSizes() { return R(kOutputs) >> 5 & 1; } // the vertex program says how large each one is
struct Corner
{
    Four in[16];
};
constexpr uint64_t kCut = 1ull << 32; // stands in the list where a strip starts anew
std::vector<uint64_t> s_indices;
std::vector<Corner> s_given; // corners that stand among the commands
std::vector<uint32_t> s_inline;

uint64_t s_work = 0; // what is left for this drawing

// ---------------------------------------------------------------- textures
struct Level
{
    uint32_t at, width, height, pitch;
    uint64_t length; // in memory
};
struct TextureUnit
{
    bool there = false;
    uint32_t format = 0, levels = 0, remap = 0, wrap[2] = {}, smaller = 0, larger = 0, order = 7;
    bool swizzled = false, in_pixels = false;
    float least = 0, most = 0, bias = 0;
    Four border{};
    Level level[13];
} s_textures[16];
enum : uint32_t { kB8 = 1, kA1R5G5B5, kA4R4G4B4, kR5G6B5, kA8R8G8B8, kDxt1, kDxt23, kDxt45, kG8B8 = 11, kR6G5B5 = 15, kDepth24, kDepth16 = 18, kOne16 = 20, kTwo16, kR5G5B5A1 = 23, kFourHalves = 26, kFourFloats, kOneFloat, kD1R5G5B5, kD8R8G8B8, kTwoHalves };

uint32_t BytesOf(uint32_t format) // of a pixel; 0: not there yet
{
    switch (format)
    {
    case kB8: return 1;
    case kA1R5G5B5: case kA4R4G4B4: case kR5G6B5: case kG8B8: case kR6G5B5: case kR5G5B5A1: case kD1R5G5B5: case kDepth16: case kOne16: return 2;
    case kA8R8G8B8: case kD8R8G8B8: case kOneFloat: case kTwoHalves: case kDepth24: case kTwo16: return 4;
    case kFourHalves: return 8;
    case kFourFloats: return 16;
    default: return 0;
    }
}
// Numbers that are finer than a byte: these come out of Unpack as they are, the others from 0 to 255
bool HasFloats(uint32_t format) { return (format >= kDepth24 && format <= kTwo16) || (format >= kFourHalves && format <= kOneFloat) || format == kTwoHalves; }
bool IsDepth(uint32_t format) { return format == kDepth24 || format == kDepth16; }
float FromHalf(uint32_t h)
{
    const uint32_t sign = (h & 0x8000) << 16, power = h >> 10 & 31, part = h & 0x3FF;
    if (power == 0) return std::bit_cast<float>(sign | std::bit_cast<uint32_t>(float(part) / 16777216));
    return std::bit_cast<float>(sign | (power == 31 ? 0xFF : power + 112) << 23 | part << 13);
}
uint32_t ToHalf(float f) // to the nearest, and to the even one of two; too large: infinite
{
    const uint32_t bits = std::bit_cast<uint32_t>(f), sign = bits >> 16 & 0x8000, size = bits & 0x7FFFFFFF;
    if (size > 0x7F800000) return sign | 0x7E00;
    if (size >= 0x477FF000) return sign | 0x7C00;
    if (size < 0x38800000) return sign | uint32_t(std::nearbyint(std::bit_cast<float>(size) * 16777216));
    return sign | ((size - 0x38000000 + 0xFFF + (size >> 13 & 1)) >> 13);
}
} // namespace
// Where a pixel of a "swizzled" picture lies: the bits of x and y take turns, as long as both have some
uint32_t Swizzled(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    uint32_t place = 0, bit = 0;
    for (uint32_t k = 0; (1u << k) < width || (1u << k) < height; k++)
    {
        if ((1u << k) < width) place |= (x >> k & 1) << bit++;
        if ((1u << k) < height) place |= (y >> k & 1) << bit++;
    }
    return place;
}
namespace
{
void OpenTexture(uint32_t n)
{
    TextureUnit& t = s_textures[n];
    t = {};
    const uint32_t base = kTexture + 32 * n, format = R(base + 4), wrap = R(base + 8), control = R(base + 12), filter = R(base + 20);
    if (!(control >> 31)) return;
    if ((format >> 4 & 15) != 2 || format >> 2 & 1) return Missing("textures that aren't flat pictures");
    t.format = format >> 8 & 0x1F;
    t.swizzled = !(format >> 13 & 1);
    t.in_pixels = format >> 14 & 1;
    t.remap = R(base + 16);
    t.wrap[0] = wrap & 15, t.wrap[1] = wrap >> 8 & 15, t.order = wrap >> 28 & 7;
    t.smaller = filter >> 16 & 15, t.larger = filter >> 24 & 15;
    if (filter >> 28) Missing("textures with a sign");
    const int32_t bias = int32_t((filter & 0x1FFF) << 19) >> 19; // (12 bits and a sign, eight of them behind the point)
    t.bias = float(bias) / 256;
    t.least = float(control >> 19 & 0xFFF) / 256, t.most = float(control >> 7 & 0xFFF) / 256;
    const uint32_t border = R(base + 28);
    t.border = { float(border >> 16 & 255) / 255, float(border >> 8 & 255) / 255, float(border & 255) / 255, float(border >> 24) / 255 };
    const bool blocks = t.format >= kDxt1 && t.format <= kDxt45;
    const uint32_t bytes = BytesOf(t.format), place = (format & 3) == 2 ? 0xFEED0001 : 0xFEED0000, pitch = R(kTexturePitch + 4 * n) & 0xFFFF;
    if (!bytes && !blocks) return Missing(("textures of format " + std::to_string(t.format)).c_str());
    uint32_t width = R(base + 24) >> 16, height = R(base + 24) & 0xFFFF, offset = R(base);
    if (!width || !height || width > 4096 || height > 4096) return Missing("a texture of this size");
    if (t.swizzled && !blocks && (!std::has_single_bit(width) || !std::has_single_bit(height))) return Missing("a swizzled texture whose size is no power of two");
    const uint32_t wanted = std::clamp(format >> 16 & 15, 1u, 13u);
    for (; t.levels < wanted; t.levels++)
    {
        Level& l = t.level[t.levels];
        const uint32_t columns = blocks ? (width + 3) / 4 : width, lines = blocks ? (height + 3) / 4 : height;
        const uint32_t size = blocks ? t.format == kDxt1 ? 8 : 16 : bytes;
        l = { 0, width, height, t.swizzled ? columns * size : pitch, 0 };
        l.length = uint64_t(l.pitch) * (lines - 1) + columns * size;
        l.at = Address(place, offset, l.length);
        if (!l.at)
        {
            if (t.levels == 0) return Missing("a texture in memory that isn't open");
            break;
        }
        if (g_keep) g_keep->look(l.at, l.length);
        offset += l.pitch * lines;
        if (width == 1 && height == 1)
        {
            t.levels++;
            break;
        }
        width = std::max(width / 2, 1u), height = std::max(height / 2, 1u);
    }
    t.there = true;
}
Four Unpack(uint32_t format, const uint8_t* p)
{
    const uint32_t two = uint32_t(p[0]) << 8 | p[1];
    const auto four = [&](int k) { return std::bit_cast<float>(uint32_t(p[k]) << 24 | uint32_t(p[k + 1]) << 16 | uint32_t(p[k + 2]) << 8 | p[k + 3]); };
    switch (format)
    {
    case kFourHalves: // (that red comes first is unsettled, as are the parts of a texture of one number that nobody writes)
    {
        Four v;
        for (size_t k = 0; k < 4; k++) v[k] = FromHalf(uint32_t(p[2 * k]) << 8 | p[2 * k + 1]);
        return v;
    }
    case kTwoHalves: return { FromHalf(two), FromHalf(uint32_t(p[2]) << 8 | p[3]), FromHalf(two), FromHalf(uint32_t(p[2]) << 8 | p[3]) };
    case kDepth24: { const float v = float(double(uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | p[2]) / 0xFFFFFF); return { v, v, v, v }; }
    case kDepth16: case kOne16: { const float v = float(two) / 65535; return { v, v, v, v }; }
    case kTwo16: { const float v = float(two) / 65535, w = float(uint32_t(p[2]) << 8 | p[3]) / 65535; return { v, w, v, w }; }
    case kR6G5B5: return { float(two >> 10) * (255.f / 63), float(two >> 5 & 31) * (255.f / 31), float(two & 31) * (255.f / 31), 255 };
    case kR5G5B5A1: return { float(two >> 11) * (255.f / 31), float(two >> 6 & 31) * (255.f / 31), float(two >> 1 & 31) * (255.f / 31), two & 1 ? 255.f : 0.f };
    case kD1R5G5B5: return { float(two >> 10 & 31) * (255.f / 31), float(two >> 5 & 31) * (255.f / 31), float(two & 31) * (255.f / 31), 255 };
    case kFourFloats: return { four(0), four(4), four(8), four(12) };
    case kOneFloat: return { four(0), four(0), four(0), four(0) };
    case kB8: return Four{ float(p[0]), float(p[0]), float(p[0]), float(p[0]) };
    case kG8B8: return { float(p[0]), float(p[0]), float(p[1]), float(p[1]) };
    case kA8R8G8B8: return { float(p[1]), float(p[2]), float(p[3]), float(p[0]) };
    case kD8R8G8B8: return { float(p[1]), float(p[2]), float(p[3]), 255 };
    case kA1R5G5B5: return { float(two >> 10 & 31) * (255.f / 31), float(two >> 5 & 31) * (255.f / 31), float(two & 31) * (255.f / 31), two >> 15 ? 255.f : 0.f };
    case kA4R4G4B4: return { float(two >> 8 & 15) * 17, float(two >> 4 & 15) * 17, float(two & 15) * 17, float(two >> 12) * 17 };
    default: return { float(two >> 11) * (255.f / 31), float(two >> 5 & 63) * (255.f / 63), float(two & 31) * (255.f / 31), 255 };
    }
}
Four Block(uint32_t format, const uint8_t* p, uint32_t x, uint32_t y) // 4 x 4 pixels in 8 or 16 bytes, the lowest byte first
{
    const uint8_t* const colours = format == kDxt1 ? p : p + 8;
    const uint32_t c0 = colours[0] | colours[1] << 8, c1 = colours[2] | colours[3] << 8, pick = colours[4 + y] >> 2 * x & 3;
    const auto part = [&](uint32_t c, int k) { return k == 0 ? float(c >> 11) / 31 : k == 1 ? float(c >> 5 & 63) / 63 : float(c & 31) / 31; };
    Four v{};
    v[3] = 1;
    const bool four = format != kDxt1 || c0 > c1;
    for (int k = 0; k < 3; k++)
    {
        const float a = part(c0, k), b = part(c1, k);
        v[size_t(k)] = pick == 0 ? a : pick == 1 ? b : four ? (pick == 2 ? (2 * a + b) / 3 : (a + 2 * b) / 3) : pick == 2 ? (a + b) / 2 : 0;
    }
    if (!four && pick == 3) v[3] = 0;
    if (format == kDxt23) v[3] = float(p[y * 2 + x / 2] >> 4 * (x & 1) & 15) / 15;
    if (format == kDxt45)
    {
        const float a = p[0], b = p[1];
        uint64_t bits = 0;
        for (int k = 0; k < 6; k++) bits |= uint64_t(p[2 + k]) << 8 * k;
        const uint32_t n = uint32_t(bits >> 3 * (4 * y + x) & 7);
        v[3] = (n == 0 ? a : n == 1 ? b : p[0] > p[1] ? (float(8 - n) * a + float(n - 1) * b) / 7 : n == 6 ? 0 : n == 7 ? 255 : (float(6 - n) * a + float(n - 1) * b) / 5) / 255;
    }
    return v;
}
// Which pixel is meant where the coordinates leave the picture; -1: the border's colour
int32_t Wrap(uint32_t how, int64_t at, int32_t size)
{
    const auto turn = [](int64_t a, int64_t n) { return ((a % n) + n) % n; };
    switch (how)
    {
    case 1: return int32_t(turn(at, size));
    case 2:
    {
        const int64_t k = turn(at, 2 * int64_t(size));
        return int32_t(k < size ? k : 2 * int64_t(size) - 1 - k);
    }
    case 4: case 5: return at < 0 || at >= size ? -1 : int32_t(at);
    case 6: case 7: case 8:
        if (at < 0) at = -1 - at;
        return at < size ? int32_t(at) : how == 6 ? size - 1 : -1;
    default: return int32_t(std::clamp<int64_t>(at, 0, size - 1));
    }
}
// far: the third coordinate. A picture of depths answers whether what lies there is seen from the light: 1 or 0, by its order (that the
// coordinate stands on the left of it, as in OpenGL, is unsettled)
Four Pixel(const TextureUnit& t, const Level& l, int64_t x, int64_t y, float far = 0)
{
    const int32_t u = Wrap(t.wrap[0], x, int32_t(l.width)), v = Wrap(t.wrap[1], y, int32_t(l.height));
    if (u < 0 || v < 0) return t.border;
    const uint8_t* const p = lv2::g_memory + l.at;
    if (t.format >= kDxt1 && t.format <= kDxt45)
        return Block(t.format, p + uint32_t(v) / 4 * l.pitch + uint32_t(u) / 4 * (t.format == kDxt1 ? 8 : 16), uint32_t(u) & 3, uint32_t(v) & 3);
    const uint32_t bytes = BytesOf(t.format);
    Four c = Unpack(t.format, p + (t.swizzled ? Swizzled(uint32_t(u), uint32_t(v), l.width, l.height) * bytes : uint32_t(v) * l.pitch + uint32_t(u) * bytes));
    if (!HasFloats(t.format))
        for (float& f : c) f /= 255;
    if (IsDepth(t.format))
    {
        const float held = std::clamp(far == far ? far : 0.f, 0.f, 1.f), seen = float(t.order >> (held < c[0] ? 0 : held == c[0] ? 1 : 2) & 1);
        c = { seen, seen, seen, seen };
    }
    return c;
}
Four OneLevel(const TextureUnit& t, const Level& l, const Four& place, bool smooth)
{
    float x = place[0], y = place[1];
    if (t.in_pixels) x *= float(l.width) / float(t.level[0].width), y *= float(l.height) / float(t.level[0].height);
    else x *= float(l.width), y *= float(l.height);
    const auto sane = [](float f) { return f == f ? std::clamp(f, -1e9f, 1e9f) : 0.f; };
    x = sane(x), y = sane(y);
    if (!smooth)
    {
        // (with the nearest pixel, "clamp" is always one of the picture's: the place is held inside)
        const auto inside = [](uint32_t how, float f, uint32_t size) {
            const int64_t n = int64_t(std::floor(f)), end = size;
            return how == 5 ? std::clamp<int64_t>(n, 0, end - 1) : how == 8 ? std::clamp<int64_t>(n, -end, end - 1) : n;
        };
        return Pixel(t, l, inside(t.wrap[0], x, l.width), inside(t.wrap[1], y, l.height), place[2]);
    }
    // "Clamp" (5, and 8 behind its mirror) holds the place, not the pixel, inside the picture: at the edge itself half of what is seen is border
    const auto held = [](uint32_t how, float f, uint32_t size) { return how == 5 ? std::clamp(f, 0.f, float(size)) : how == 8 ? std::clamp(f, -float(size), float(size)) : f; };
    x = held(t.wrap[0], x, l.width), y = held(t.wrap[1], y, l.height);
    const float left = std::floor(x - 0.5f), top = std::floor(y - 0.5f), a = x - 0.5f - left, b = y - 0.5f - top;
    const int64_t u = int64_t(left), v = int64_t(top);
    const Four p = Pixel(t, l, u, v, place[2]), q = Pixel(t, l, u + 1, v, place[2]), r = Pixel(t, l, u, v + 1, place[2]), s = Pixel(t, l, u + 1, v + 1, place[2]);
    Four c;
    for (size_t k = 0; k < 4; k++) c[k] = (p[k] * (1 - a) + q[k] * a) * (1 - b) + (r[k] * (1 - a) + s[k] * a) * b;
    return c;
}
Four Sample(uint32_t unit, const Four& place, float detail)
{
    const TextureUnit& t = s_textures[unit];
    if (!t.there) return { 0, 0, 0, 1 };
    detail = std::clamp(detail == detail ? detail + t.bias : 0, t.least, std::max(t.least, t.most));
    Four c;
    if (detail <= 0) c = OneLevel(t, t.level[0], place, t.larger != 1);
    else
    {
        const bool smooth = t.smaller != 1 && t.smaller != 3 && t.smaller != 5;
        const float last = float(t.levels - 1);
        if (t.smaller < 3 || t.smaller > 6 || last == 0) c = OneLevel(t, t.level[0], place, smooth);
        else if (t.smaller < 5) c = OneLevel(t, t.level[size_t(std::min(std::floor(detail + 0.5f), last))], place, smooth);
        else
        {
            const float whole = std::min(std::floor(detail), last), part = whole == last ? 0 : detail - whole;
            c = OneLevel(t, t.level[size_t(whole)], place, smooth);
            if (part > 0)
            {
                const Four d = OneLevel(t, t.level[size_t(whole) + 1], place, smooth);
                for (size_t k = 0; k < 4; k++) c[k] = c[k] * (1 - part) + d[k] * part;
            }
        }
    }
    // each part of the answer: nothing, everything, or one of the picture's parts (0 alpha, 1 red, 2 green, 3 blue)
    const Four from = { c[3], c[0], c[1], c[2] };
    Four v;
    for (uint32_t k = 0; k < 4; k++)
    {
        const uint32_t kind = t.remap >> (14 - 2 * k) & 3, which = t.remap >> (6 - 2 * k) & 3; // here blue, green, red, alpha
        v[k == 3 ? 3 : 2 - k] = kind == 0 ? 0 : kind == 1 ? 1 : from[which];
    }
    return v;
}
void SizeOfUnit(uint32_t unit, float& width, float& height)
{
    const TextureUnit& t = s_textures[unit];
    width = height = 1;
    if (t.there && !t.in_pixels) width = float(t.level[0].width), height = float(t.level[0].height);
}

// ---------------------------------------------------------------- where the picture goes
struct Target
{
    uint32_t at = 0, pitch = 0, mask = 0, index = 0;
    bool blend = false;
};
struct Drawing // everything that stays the same for all triangles between "begin" and "end"
{
    PixelProgram program;
    Area area;
    Target colour[4];
    int colours = 0;
    uint32_t colour_format = 0, depth_at = 0, depth_pitch = 0;
    uint32_t log_width = 0, log_height = 0;
    bool swizzled = false, deep = false; // deep: 24 bits of depth and 8 of stencil, else 16 of depth
    bool depth_test = false, depth_write = false, stencil = false, own_depth = false, half_result = false;
    float near_ = 0, far_ = 1;
    bool stopped = false; // too much work
    uint32_t sprites = 0; // the pixel program's inputs that say where in a point a pixel lies; and the point there is just now
    float sprite_left = 0, sprite_top = 0, sprite_size = 1;
} d;

uint32_t PlaceOf(uint32_t at, uint32_t pitch, uint32_t x, uint32_t y, uint32_t bytes)
{
    return d.swizzled ? at + Swizzled(x, y, 1u << d.log_width, 1u << d.log_height) * bytes : at + y * pitch + x * bytes;
}
uint32_t ColourBytes() { return d.colour_format == 3 ? 2 : d.colour_format == 11 ? 8 : 4; }
bool OpenTargets()
{
    const uint32_t format = R(kFormat);
    d.area = Drawable();
    // the part of the target that corners are stretched over also ends the picture
    const auto cut = [](uint32_t& from, uint32_t& to, uint32_t view) {
        if (!(view >> 16)) return;
        from = std::max(from, view & 0xFFFF), to = std::max(from, std::min(to, (view & 0xFFFF) + (view >> 16)));
    };
    cut(d.area.left, d.area.right, R(kViewX));
    cut(d.area.top, d.area.bottom, R(kViewY));
    d.area.right = std::min(d.area.right, 4096u), d.area.bottom = std::min(d.area.bottom, 4096u);
    if (d.area.left >= d.area.right || d.area.top >= d.area.bottom) return false;
    if (format >> 12 & 15) Missing("smoothed edges (drawing only one sample)");
    d.colour_format = format & 31;
    d.swizzled = (format >> 8 & 15) == 2;
    d.log_width = format >> 16 & 255, d.log_height = format >> 24;
    if (d.swizzled && (d.log_width > 12 || d.log_height > 12 || d.area.right > 1u << d.log_width || d.area.bottom > 1u << d.log_height)) return Missing("a swizzled target of this size"), false;
    const uint32_t bytes = ColourBytes();
    const auto open = [&](uint32_t place, uint32_t offset, uint32_t pitch, uint32_t size) {
        return Address(place, offset, d.swizzled ? uint64_t(size) << (d.log_width + d.log_height) : uint64_t(pitch) * (d.area.bottom - 1) + uint64_t(d.area.right) * size);
    };
    d.colours = 0;
    if (d.colour_format != 3 && d.colour_format != 5 && d.colour_format != 8 && d.colour_format != 11) Missing(("drawing into colour format " + std::to_string(d.colour_format)).c_str());
    else
    {
        const uint32_t places[4] = { kColour0Place, kColour1Place, kColour2Place, kColour3Place }, offsets[4] = { kColour0Offset, kColour1Offset, kColour2Offset, kColour2Offset + 4 };
        const uint32_t pitches[4] = { kColour0Pitch, kColour1Pitch, kColour2Pitch, kColour2Pitch + 4 };
        // Several targets, each with a colour of its own from the pixel program, only when bit 4 says so. Without it the
        // first colour goes to the one that is named, by the rules for the first (tiny3D draws into the second alone)
        const bool several = R(kTargets) >> 4 & 1;
        for (uint32_t n = 0; n < 4; n++)
        {
            if (!(R(kTargets) >> n & 1) || (!several && d.colours)) continue;
            Target t;
            t.pitch = R(pitches[n]);
            t.at = open(R(places[n]), R(offsets[n]), t.pitch, bytes);
            t.index = several ? n : 0;
            if (t.index == 0)
            {
                const uint32_t m = R(kColourMask);
                t.mask = (m >> 16 & 1) | (m >> 8 & 1) << 1 | (m & 1) << 2 | (m >> 24 & 1) << 3;
                t.blend = R(kBlend) & 1;
            }
            else
            {
                const uint32_t m = R(kMaskOthers) >> 4 * n; // alpha first
                t.mask = (m >> 1 & 1) | (m >> 2 & 1) << 1 | (m >> 3 & 1) << 2 | (m & 1) << 3;
                t.blend = R(kBlendOthers) >> n & 1;
            }
            if (t.at && t.mask) d.colour[d.colours++] = t;
        }
    }
    d.deep = (format >> 5 & 7) == 2;
    d.depth_pitch = R(kDepthPitch);
    d.depth_test = R(kDepthTest) & 1;
    d.depth_write = d.depth_test && R(kDepthWrite) & 1;
    d.stencil = R(kStencilFront) & 1 && d.deep;
    d.depth_at = d.depth_test || d.stencil ? open(R(kDepthPlace), R(kDepthOffset), d.depth_pitch, d.deep ? 4 : 2) : 0;
    if (!d.depth_at) d.depth_test = d.depth_write = d.stencil = false;
    d.near_ = F(kDepthNear), d.far_ = F(kDepthFar);
    return d.colours || d.depth_at;
}
bool Ordered(uint32_t order, uint32_t a, uint32_t b) // OpenGL's never, less, equal, ... from 0x200 on
{
    return (order & 7) >> (a < b ? 0 : a == b ? 1 : 2) & 1;
}
uint32_t StencilAfter(uint32_t what, uint32_t old, uint32_t reference)
{
    switch (what)
    {
    case 0: return 0;
    case 0x150A: return ~old & 255;
    case 0x1E01: return reference & 255;
    case 0x1E02: return std::min(old + 1, 255u);
    case 0x1E03: return old ? old - 1 : 0;
    case 0x8507: return (old + 1) & 255;
    case 0x8508: return (old - 1) & 255;
    default: return old;
    }
}
// Tests a pixel's depth and stencil, and with "write" stores what comes of it
bool DepthPasses(uint32_t x, uint32_t y, float z, bool front, bool write)
{
    if (!d.depth_at) return true;
    const uint32_t at = PlaceOf(d.depth_at, d.depth_pitch, x, y, d.deep ? 4 : 2), most = d.deep ? 0xFFFFFF : 0xFFFF;
    const uint32_t old = d.deep ? lv2::Read<uint32_t>(at) : lv2::Read<uint16_t>(at), old_depth = d.deep ? old >> 8 : old;
    const uint32_t depth = uint32_t(std::floor(double(z > 0 ? std::min(z, 1.f) : 0) * most + 0.5));
    const bool nearer = !d.depth_test || Ordered(R(kDepthOrder), depth, old_depth);
    bool pass = nearer;
    uint32_t stencil = old & 255;
    if (d.stencil)
    {
        const uint32_t side = !front && R(kStencilBack) & 1 ? kStencilBack : kStencilFront; // enable, write mask, order, reference, read mask, three results
        const uint32_t reference = R(side + 12), read = R(side + 16), may = R(side + 4) & 255;
        const bool holds = Ordered(R(side + 8), reference & read & 255, stencil & read);
        pass = holds && nearer;
        const uint32_t next = StencilAfter(R(side + (!holds ? 20 : !nearer ? 24 : 28)), stencil, reference);
        stencil = (stencil & ~may) | (next & may);
    }
    if (write)
    {
        const uint32_t kept = pass && d.depth_write ? depth : old_depth, now = d.deep ? kept << 8 | stencil : kept;
        if (now != old) d.deep ? lv2::Write<uint32_t>(at, now) : lv2::Write<uint16_t>(at, uint16_t(now));
    }
    return pass;
}
float Factor(uint32_t what, size_t k, const Four& from, const Four& to, const Four& fixed)
{
    switch (what)
    {
    case 0: return 0;
    case 1: return 1;
    case 0x300: return from[k];
    case 0x301: return 1 - from[k];
    case 0x302: return from[3];
    case 0x303: return 1 - from[3];
    case 0x304: return to[3];
    case 0x305: return 1 - to[3];
    case 0x306: return to[k];
    case 0x307: return 1 - to[k];
    case 0x308: return k == 3 ? 1 : std::min(from[3], 1 - to[3]);
    case 0x8001: return fixed[k];
    case 0x8002: return 1 - fixed[k];
    case 0x8003: return fixed[3];
    case 0x8004: return 1 - fixed[3];
    default: return 1;
    }
}
float Limited(float v) { return v > 0 ? std::min(v, 1.f) : 0; }
Four Colour(uint32_t v) { return { float(v >> 16 & 255) / 255, float(v >> 8 & 255) / 255, float(v & 255) / 255, float(v >> 24) / 255 }; }
void Put(const Target& t, uint32_t x, uint32_t y, Four c)
{
    const bool small = d.colour_format == 3, halves = d.colour_format == 11; // (halves: no limits, brighter than white is the point of them)
    const uint32_t at = PlaceOf(t.at, t.pitch, x, y, ColourBytes()), old = halves ? 0 : small ? From565(lv2::Read<uint16_t>(at)) : lv2::Read<uint32_t>(at);
    if (!halves)
        for (float& f : c) f = Limited(f);
    if (t.blend)
    {
        const Four to = halves ? Unpack(kFourHalves, lv2::g_memory + at) : Colour(d.colour_format == 5 ? old | 0xFF000000 : old), fixed = Colour(R(kBlendColour));
        Four mixed;
        for (size_t k = 0; k < 4; k++)
        {
            const int half = k == 3 ? 16 : 0;
            const float a = c[k] * Factor(R(kBlendFrom) >> half & 0xFFFF, k, c, to, fixed), b = to[k] * Factor(R(kBlendTo) >> half & 0xFFFF, k, c, to, fixed);
            switch (R(kBlendHow) >> half & 0xFFFF)
            {
            case 0x8007: mixed[k] = std::min(c[k], to[k]); break;
            case 0x8008: mixed[k] = std::max(c[k], to[k]); break;
            case 0x800A: mixed[k] = a - b; break;
            case 0x800B: mixed[k] = b - a; break;
            default: mixed[k] = a + b; break;
            }
        }
        for (size_t k = 0; k < 4; k++) c[k] = halves ? mixed[k] : Limited(mixed[k]);
    }
    if (halves)
    {
        for (uint32_t k = 0; k < 4; k++)
            if (t.mask >> k & 1) lv2::Write<uint16_t>(at + 2 * k, uint16_t(ToHalf(c[k])));
        return;
    }
    const auto step = [&](size_t k, float most) { return uint32_t(std::floor(c[k] * most + 0.5f)); };
    if (small)
    {
        const uint32_t was = To565(old);
        uint32_t now = step(0, 31) << 11 | step(1, 63) << 5 | step(2, 31);
        const uint32_t mask = (t.mask & 1 ? 0xF800 : 0) | (t.mask & 2 ? 0x07E0 : 0) | (t.mask & 4 ? 0x001F : 0);
        now = (was & ~mask) | (now & mask);
        lv2::Write<uint16_t>(at, uint16_t(now));
        return;
    }
    const uint32_t mask = (t.mask & 1 ? 0xFF0000 : 0) | (t.mask & 2 ? 0xFF00 : 0) | (t.mask & 4 ? 0xFF : 0) | (t.mask & 8 ? 0xFF000000 : 0);
    lv2::Write<uint32_t>(at, (old & ~mask) | ((step(3, 255) << 24 | step(0, 255) << 16 | step(1, 255) << 8 | step(2, 255)) & mask));
}

// ---------------------------------------------------------------- triangles
struct Seen // a corner after the vertex program
{
    Four out[16];
};
struct Place // on the screen
{
    int64_t x, y; // in 1/256 of a pixel
    double z, one_over_w;
};
// Pixels whose middle lies inside belong to the triangle; on an edge, only on its left and top ones. So two triangles
// that share an edge never draw a pixel twice and never leave one out.
void Fill(const Seen (&c)[3], const Place (&p)[3], bool front, const Seen& flat)
{
    const int64_t area = (p[1].x - p[0].x) * (p[2].y - p[0].y) - (p[2].x - p[0].x) * (p[1].y - p[0].y);
    if (area == 0) return;
    const int64_t sign = area > 0 ? 1 : -1;
    const auto between = [](int64_t from, int64_t to, uint32_t least, uint32_t most, uint32_t& first, uint32_t& last) {
        first = uint32_t(std::clamp<int64_t>(from >> 8, least, most)) & ~1u, last = uint32_t(std::clamp<int64_t>((to >> 8) + 1, least, most));
    };
    uint32_t left, right, top, bottom;
    between(std::min({ p[0].x, p[1].x, p[2].x }), std::max({ p[0].x, p[1].x, p[2].x }), d.area.left, d.area.right, left, right);
    between(std::min({ p[0].y, p[1].y, p[2].y }), std::max({ p[0].y, p[1].y, p[2].y }), d.area.top, d.area.bottom, top, bottom);

    int64_t step_x[3], step_y[3], rest[3], edge[3]; // how far from the edge opposite to each corner
    for (int k = 0; k < 3; k++)
    {
        const Place &a = p[(k + 1) % 3], &b = p[(k + 2) % 3];
        step_x[k] = -(b.y - a.y) * sign, step_y[k] = (b.x - a.x) * sign;
        rest[k] = -(step_x[k] * a.x + step_y[k] * a.y);
        edge[k] = step_x[k] > 0 || (step_x[k] == 0 && step_y[k] > 0) ? 0 : 1;
    }
    const double whole = double(area * sign);
    double push = 0;
    if (R(kPushFill) & 1 && Shape() == 3)
    {
        double across = 0, down = 0;
        for (int k = 0; k < 3; k++) across += p[k].z * double(step_x[k]) * 256 / whole, down += p[k].z * double(step_y[k]) * 256 / whole;
        push = std::max(std::fabs(across), std::fabs(down)) * F(kPushSlope) + double(F(kPushSteps)) / (d.deep ? 16777215 : 65535);
    }
    const bool behind = !front && R(kTwoSides) & 1, clamp_depth = R(kDepthControl) >> 4 & 1;
    const double low = std::min(d.near_, d.far_), high = std::max(d.near_, d.far_);
    const uint32_t inputs = d.program.inputs;
    const Samplers samplers = { Sample, SizeOfUnit };
    static Quad q;
    for (uint32_t y = top; y < bottom; y += 2)
    {
        if (!Work((right - left + 1) / 2)) return void(d.stopped = true);
        for (uint32_t x = left; x < right; x += 2)
        {
            uint32_t covered = 0;
            double part[4][3];
            float z[4] = {};
            for (uint32_t n = 0; n < 4; n++)
            {
                const uint32_t px = x + (n & 1), py = y + (n >> 1);
                bool inside = px >= d.area.left && px < d.area.right && py >= d.area.top && py < d.area.bottom;
                for (int k = 0; k < 3; k++)
                {
                    const int64_t e = step_x[k] * (int64_t(px) * 256 + 128) + step_y[k] * (int64_t(py) * 256 + 128) + rest[k];
                    inside = inside && e >= edge[k];
                    part[n][k] = double(e) / whole;
                }
                double depth = part[n][0] * p[0].z + part[n][1] * p[1].z + part[n][2] * p[2].z;
                // What is in front of or behind everything is cut off first. Only then is the depth pushed, and held to what can be stored
                if (!clamp_depth && !(depth >= low - 1e-7 && depth <= high + 1e-7)) inside = false;
                depth = std::clamp(depth + push, clamp_depth ? low : 0, clamp_depth ? high : 1);
                z[n] = float(depth);
                if (inside) covered |= 1u << n;
            }
            if (!covered) continue;
            if (!d.own_depth && !d.stencil) // nothing to work out where something nearer is already
                for (uint32_t n = 0; n < 4; n++)
                    if (covered >> n & 1 && !DepthPasses(x + (n & 1), y + (n >> 1), z[n], front, false)) covered &= ~(1u << n);
            if (!covered) continue;
            for (uint32_t n = 0; n < 4; n++)
            {
                double share[3], sum = 0;
                for (int k = 0; k < 3; k++) sum += share[k] = part[n][k] * p[k].one_over_w;
                q.one_over_w[n] = float(sum);
                for (uint32_t i = 0; i < 15; i++)
                {
                    if (!(inputs >> i & 1)) continue;
                    if (i == 0) q.in[0][n] = { float(x + (n & 1)) + 0.5f, float(y + (n >> 1)) + 0.5f, z[n], float(sum) };
                    else if (i == 14) q.in[14][n].fill(front ? 1.f : -1.f);
                    else if (d.sprites >> i & 1) // where in the point it is, from its upper left corner on
                        q.in[i][n] = { float((float(x + (n & 1)) + 0.5f - d.sprite_left) / d.sprite_size), float((float(y + (n >> 1)) + 0.5f - d.sprite_top) / d.sprite_size), 0, 1 };
                    else
                    {
                        const uint32_t from = i <= 2 ? behind ? i + 2 : i : i == 3 ? 5 : i == 13 ? 6 : i + 3;
                        for (size_t k = 0; k < 4; k++)
                        {
                            float v;
                            if (i <= 2 && R(kFlat) == 0x1D00) v = flat.out[from][k];
                            else v = float((share[0] * c[0].out[from][k] + share[1] * c[1].out[from][k] + share[2] * c[2].out[from][k]) / sum);
                            q.in[i][n][k] = i <= 2 ? Limited(v) : v;
                        }
                    }
                }
            }
            if (!RunPixelProgram(d.program, q, samplers)) return void(d.stopped = true);
            for (uint32_t n = 0; n < 4; n++)
            {
                if (!((covered & ~q.killed) >> n & 1)) continue;
                const uint32_t px = x + (n & 1), py = y + (n >> 1);
                const Four first = RegisterValue(q, 0, d.half_result, int(n));
                if (R(kAlphaTest) & 1 && !Ordered(R(kAlphaOrder), uint32_t(std::floor(Limited(first[3]) * 255 + 0.5f)), R(kAlphaLimit) & 255)) continue;
                const float depth = d.own_depth ? std::bit_cast<float>(q.registers[1][2][n]) : z[n];
                if (!DepthPasses(px, py, depth, front, true)) continue;
                for (int t = 0; t < d.colours; t++)
                {
                    const uint32_t which = d.colour[t].index; // the first in register 0, the others in 2, 3 and 4
                    Put(d.colour[t], px, py, which == 0 ? first : RegisterValue(q, d.half_result ? 2 * (which + 1) : which + 1, d.half_result, int(n)));
                }
            }
        }
    }
}
// Cuts off what lies behind the eye, too far beside the picture for our numbers, or beyond the program's own planes: for each plane, a
// corner's distance from it says whether it stays. What is left, in corners[the result], and where it is on the screen. false: nothing
constexpr double kFar = 16384;
bool Cut(Seen (&corners)[2][16], int& count, int& now, Place (&places)[16])
{
    constexpr double kNear = 1. / (1 << 20);
    const int least = count; // corners it has to keep: a triangle three, a line two, a point one
    const double move_x = F(kMove), move_y = F(kMove + 4), stretch_x = F(kStretch), stretch_y = F(kStretch + 4);
    const uint32_t planes = R(kCutPlanes);
    const auto distance = [&](const Seen& s, int plane) -> double {
        const double x = s.out[0][0], y = s.out[0][1], w = s.out[0][3];
        switch (plane)
        {
        case 0: return w - kNear;
        case 1: return kFar * w + (stretch_x * x + move_x * w);
        case 2: return kFar * w - (stretch_x * x + move_x * w);
        case 3: return kFar * w + (stretch_y * y + move_y * w);
        case 4: return kFar * w - (stretch_y * y + move_y * w);
        default:
        {
            const int n = plane - 5;
            const uint32_t how = planes >> 4 * n & 3;
            if (!how) return 1;
            const double v = s.out[n < 3 ? 5 : 6][size_t(1 + n % 3)];
            return how == 2 ? v : -v;
        }
        }
    };
    now = 0;
    for (int k = 0; k < count; k++)
        for (float f : corners[0][k].out[0])
            if (!std::isfinite(f)) return false;
    for (int plane = 0; plane < 11; plane++)
    {
        if (plane >= 5 && !(planes >> 4 * (plane - 5) & 3)) continue;
        const Seen* const from = corners[now];
        Seen* const to = corners[now ^ 1];
        int n = 0;
        for (int k = 0; k < count; k++)
        {
            const Seen &s = from[k], &t = from[(k + 1) % count];
            const double ds = distance(s, plane), dt = distance(t, plane);
            if (n + 2 > int(std::size(corners[0]))) return false; // (a true cut adds one corner at most: 14 in all)
            if (ds >= 0) to[n++] = s;
            if (least < 3 && k + 1 == count) continue; // (a line doesn't come back to where it began)
            if ((ds >= 0) != (dt >= 0))
            {
                const double part = ds / (ds - dt);
                Seen& m = to[n++];
                for (size_t i = 0; i < 16; i++)
                    for (size_t j = 0; j < 4; j++) m.out[i][j] = float(s.out[i][j] + (double(t.out[i][j]) - s.out[i][j]) * part);
            }
        }
        count = n, now ^= 1;
        if (count < least) return false;
    }
    for (int k = 0; k < count; k++)
    {
        const Four& o = corners[now][k].out[0];
        const double i = 1 / double(o[3]);
        const double x = std::clamp(o[0] * stretch_x * i + move_x, -kFar, kFar), y = std::clamp(o[1] * stretch_y * i + move_y, -kFar, kFar);
        if (!std::isfinite(x) || !std::isfinite(y)) return false; // the program's own numbers for where on the screen make no sense
        places[k] = { int64_t(std::floor(x * 256 + 0.5)), int64_t(std::floor(y * 256 + 0.5)), double(o[2]) * F(kStretch + 8) * i + F(kMove + 8), i };
    }
    return true;
}
void Triangle(const Seen& a, const Seen& b, const Seen& c)
{
    if (d.stopped || !Work(16)) return void(d.stopped = true);
    Seen corners[2][16];
    Place places[16];
    int count = 3, now = 0;
    corners[0][0] = a, corners[0][1] = b, corners[0][2] = c;
    if (!Cut(corners, count, now, places)) return;
    int64_t area = 0;
    for (int k = 0; k < count; k++)
    {
        const Place &s = places[k], &t = places[(k + 1) % count];
        area += s.x * t.y - t.x * s.y;
    }
    // y counts downwards, so what goes round against the clock for whoever looks at it has a negative area
    const bool front = (area < 0) == (R(kFrontIs) != 0x900);
    if (R(kCull) & 1)
    {
        const uint32_t which = R(kCullWhich);
        if (which == 0x408 || (which == 0x404 && front) || (which == 0x405 && !front)) return;
    }
    if (R(front ? kFillFront : kFillBack) != 0x1B02) Missing("triangles as lines or points (filling them)");
    for (int k = 1; k + 1 < count && !d.stopped; k++) Fill({ corners[now][0], corners[now][k], corners[now][k + 1] }, { places[0], places[k], places[k + 1] }, front, c);
}

// A line is drawn as OpenGL has it without smoothing: for a flat one each column of pixels it goes through, as many high as it is wide; for a
// steep one the lines of the picture. That is a figure of four corners. (A point is a square around its place.)
void Box(const Seen& a, const Seen& b, const Place (&p)[4], const Seen& flat)
{
    Fill({ a, b, b }, { p[0], p[1], p[2] }, true, flat);
    if (!d.stopped) Fill({ a, b, a }, { p[0], p[2], p[3] }, true, flat);
}
void Line(const Seen& a, const Seen& b)
{
    if (d.stopped || !Work(16)) return void(d.stopped = true);
    Seen corners[2][16];
    Place p[16];
    int count = 2, now = 0;
    corners[0][0] = a, corners[0][1] = b;
    if (!Cut(corners, count, now, p)) return;
    const bool steep = std::llabs(p[1].y - p[0].y) > std::llabs(p[1].x - p[0].x);
    const int64_t half = int64_t(std::lround(LineWidth() * 128)), dx = steep ? half : 0, dy = steep ? 0 : half;
    const auto beside = [&](const Place& q, int side) { return Place{ q.x + side * dx, q.y + side * dy, q.z, q.one_over_w }; };
    Box(corners[now][0], corners[now][1], { beside(p[0], -1), beside(p[1], -1), beside(p[1], 1), beside(p[0], 1) }, b);
}
void Point(const Seen& a)
{
    if (d.stopped || !Work(16)) return void(d.stopped = true);
    Seen corners[2][16];
    Place p[16];
    int count = 1, now = 0;
    corners[0][0] = a;
    if (!Cut(corners, count, now, p)) return;
    const float size = PointSize(PointsHaveSizes() ? a.out[6][0] : F(kPointSize));
    const int64_t half = int64_t(std::lround(size * 128));
    d.sprite_left = float(double(p[0].x - half) / 256), d.sprite_top = float(double(p[0].y - half) / 256), d.sprite_size = size;
    const auto beside = [&](int x, int y) { return Place{ p[0].x + x * half, p[0].y + y * half, p[0].z, p[0].one_over_w }; };
    Box(a, a, { beside(-1, -1), beside(1, -1), beside(1, 1), beside(-1, 1) }, a);
}

// ---------------------------------------------------------------- corners
struct Array
{
    uint32_t place, offset, stride, size, kind;
};
uint32_t BytesOfPart(uint32_t kind)
{
    switch (kind)
    {
    case 1: case 3: case 5: return 2;
    case 2: return 4;
    case 0: case 4: case 7: return 1;
    default: return 0;
    }
}
Four ReadInput(uint32_t at, uint32_t kind, uint32_t size)
{
    Four v = { 0, 0, 0, 1 };
    for (uint32_t k = 0; k < size && k < 4; k++)
        switch (kind)
        {
        case 0: v[k == 3 ? 3 : 2 - k] = float(lv2::Read<uint8_t>(at + k)) / 255; break; // blue first
        case 1: v[k] = std::max(float(int16_t(lv2::Read<uint16_t>(at + 2 * k))) / 32767, -1.f); break;
        case 2: v[k] = std::bit_cast<float>(lv2::Read<uint32_t>(at + 4 * k)); break;
        case 3: v[k] = FloatFromHalf(lv2::Read<uint16_t>(at + 2 * k)); break;
        case 4: v[k] = float(lv2::Read<uint8_t>(at + k)) / 255; break;
        case 5: v[k] = float(int16_t(lv2::Read<uint16_t>(at + 2 * k))); break;
        case 7: v[k] = float(lv2::Read<uint8_t>(at + k)); break;
        }
    return v;
}
bool ReadCorner(const Array (&arrays)[16], uint32_t index, Corner& corner)
{
    for (uint32_t n = 0; n < 16; n++)
    {
        corner.in[n] = s_now[n];
        const Array& a = arrays[n];
        if (!a.size) continue;
        const uint64_t offset = a.offset + uint64_t(index) * a.stride;
        const uint32_t at = offset >> 32 ? 0 : Address(a.place, uint32_t(offset), a.size * BytesOfPart(a.kind));
        if (!at) return false;
        corner.in[n] = ReadInput(at, a.kind, a.size);
    }
    return true;
}
// Corners among the commands: for each, what every input in use needs, one behind the other
void SplitInline(const Array (&arrays)[16])
{
    uint32_t words = 0;
    for (const Array& a : arrays) words += (a.size * BytesOfPart(a.kind) + 3) / 4;
    if (!words) return;
    for (size_t at = 0; at + words <= s_inline.size(); at += words)
    {
        Corner corner;
        size_t k = at;
        for (uint32_t n = 0; n < 16; n++)
        {
            corner.in[n] = s_now[n];
            const Array& a = arrays[n];
            if (!a.size) continue;
            if (a.kind != 2)
            {
                Missing("corners among the commands made of anything but floats");
                return;
            }
            corner.in[n] = { 0, 0, 0, 1 };
            for (uint32_t j = 0; j < a.size; j++, k++)
                if (j < 4) corner.in[n][j] = std::bit_cast<float>(s_inline[k]);
        }
        s_given.push_back(corner);
    }
}

// ---------------------------------------------------------------- the same for the graphics card
// Between the console's memory and the lists; only where may be drawn. Back go only the pixels that aren't as they were
// ("before"): targets may lie in each other's memory, and one's old pixels must not cover another's new ones.
void Pictures(CardDrawing& c, const CardDrawing* before)
{
    const auto line = [&](std::vector<uint32_t>& list, const std::vector<uint32_t>* old, uint32_t at, uint32_t pitch, uint32_t bytes) {
        if (!old) list.assign(size_t(c.width) * c.height, 0);
        for (uint32_t y = d.area.top; y < d.area.bottom; y++)
            for (uint32_t x = d.area.left; x < d.area.right; x++)
            {
                const uint32_t p = PlaceOf(at, pitch, x, y, bytes);
                const size_t k = size_t(y) * c.width + x;
                uint32_t& v = list[k];
                if (!old) v = bytes == 2 ? lv2::Read<uint16_t>(p) : lv2::Read<uint32_t>(p);
                else if (v == (*old)[k]) continue;
                else if (bytes == 2) lv2::Write<uint16_t>(p, uint16_t(v));
                else lv2::Write<uint32_t>(p, v);
            }
    };
    for (int t = 0; t < d.colours; t++) line(c.colour[t].pixels, before ? &before->colour[t].pixels : nullptr, d.colour[t].at, d.colour[t].pitch, c.small ? 2 : 4);
    if (d.depth_at) line(c.depth, before ? &before->depth : nullptr, d.depth_at, d.depth_pitch, d.deep ? 4 : 2);
}
// A name for a texture's pixels: how they lie there, and a number worked out from the bytes, which is kept until something may have changed
uint64_t NumberOf(uint32_t at, uint64_t length)
{
    static std::unordered_map<uint64_t, uint64_t> known;
    static uint64_t changes = 0;
    if (changes != g_memory_changes || known.size() > 4096) known.clear(), changes = g_memory_changes;
    const auto [place, fresh] = known.try_emplace(uint64_t(at) << 32 | uint32_t(length), 0);
    if (!fresh) return place->second;
    // (four lanes of FNV-1a's kind, eight bytes at a time)
    uint64_t lane[4] = { 0xCBF29CE484222325, 0x9E3779B97F4A7C15, 0xC2B2AE3D27D4EB4F, 0x165667B19E3779F9 };
    const uint8_t* p = lv2::g_memory + at;
    const auto mix = [](uint64_t a, uint64_t b) { return std::rotl((a ^ b) * 0x9FB21C651E98DF25, 29); };
    uint64_t left = length;
    for (; left >= 32; left -= 32, p += 32)
    {
        uint64_t v[4];
        std::memcpy(v, p, 32);
        for (int k = 0; k < 4; k++) lane[k] = mix(lane[k], v[k]);
    }
    for (; left; left--, p++) lane[left & 3] = mix(lane[left & 3], *p);
    uint64_t all = length;
    for (uint64_t l : lane) all = mix(all, l), all ^= all >> 32;
    return place->second = all;
}
bool Usable(uint32_t at, uint64_t size) { return at >= kLocal && at - kLocal < kLocalSize ? size <= kLocalSize - (at - kLocal) : at && lv2::Memory_Usable(at, size); }
// Targets as they stay on the card: whole, not only where may be drawn. False: these can't
bool Places(CardDrawing& c)
{
    if (d.swizzled) return false;
    const uint32_t wide = Reg(0, 0x200), high = Reg(0, 0x204); // from, how many
    c.width = std::min((wide & 0xFFFF) + (wide >> 16), 4096u), c.height = std::min((high & 0xFFFF) + (high >> 16), 4096u);
    if (d.area.right > c.width || d.area.bottom > c.height) return false;
    const auto fits = [&](const CardPlace& p, uint32_t bytes) { return p.pitch >= c.width * bytes && Usable(p.at, uint64_t(p.pitch) * (c.height - 1) + uint64_t(c.width) * bytes); };
    for (int t = 0; t < d.colours; t++)
        if (c.colour[t].place = { d.colour[t].at, d.colour[t].pitch }; !fits(c.colour[t].place, d.colour_format == 3 ? 2 : 4)) return false;
    c.has_depth = d.depth_at != 0, c.depth_place = { d.depth_at, d.depth_pitch };
    return !c.has_depth || fits(c.depth_place, d.deep ? 4 : 2);
}
enum Kind { kWithPictures, kNamed, kNamedWithPixels }; // everything; only the targets' places and the textures' names, pixels where the card doesn't know a name; or always
void Gather(CardDrawing& c, Kind kind) // all but the corners
{
    c.vertex = &s_vertex, c.pixel = &d.program;
    if (kind == kWithPictures) c.width = d.area.right, c.height = d.area.bottom;
    c.area = d.area;
    c.small = d.colour_format == 3, c.solid = d.colour_format == 5, c.colours = d.colours;
    for (int t = 0; t < d.colours; t++) c.colour[t].index = d.colour[t].index, c.colour[t].mask = d.colour[t].mask, c.colour[t].blend = d.colour[t].blend;
    if (kind == kWithPictures) Pictures(c, nullptr);
    c.deep = d.deep, c.depth_test = d.depth_test, c.depth_write = d.depth_write, c.stencil = d.stencil, c.depth_order = R(kDepthOrder) & 7;
    for (int k = 0; k < 2; k++)
    {
        const uint32_t side = k && R(kStencilBack) & 1 ? kStencilBack : kStencilFront;
        c.side[k] = { R(side + 4) & 255, R(side + 8) & 7, R(side + 12) & 255, R(side + 16) & 255, R(side + 20), R(side + 24), R(side + 28) };
    }
    for (uint32_t k = 0; k < 3; k++) c.stretch[k] = F(kStretch + 4 * k), c.move[k] = F(kMove + 4 * k);
    c.near_ = std::min(d.near_, d.far_), c.far_ = std::max(d.near_, d.far_);
    c.clamp_depth = R(kDepthControl) >> 4 & 1;
    // (a depth is stored from 0 to 1, so ends further out hold nothing back; Vulkan wants them inside)
    if (c.clamp_depth) c.near_ = std::clamp(c.near_, 0.f, 1.f), c.far_ = std::clamp(c.far_, 0.f, 1.f);
    c.two_sides = R(kTwoSides) & 1, c.flat = R(kFlat) == 0x1D00, c.front_clockwise = R(kFrontIs) == 0x900;
    c.shape = Shape(), c.line_width = LineWidth(), c.point_size = PointSize(F(kPointSize)), c.point_sizes = PointsHaveSizes(), c.sprites = d.sprites;
    if (R(kCull) & 1 && c.shape == 3) c.cull_front = R(kCullWhich) == 0x408 || R(kCullWhich) == 0x404, c.cull_back = R(kCullWhich) == 0x408 || R(kCullWhich) == 0x405;
    c.planes = R(kCutPlanes);
    c.push = R(kPushFill) & 1 && c.shape == 3, c.push_slope = F(kPushSlope), c.push_steps = F(kPushSteps);
    c.blend_from = R(kBlendFrom), c.blend_to = R(kBlendTo), c.blend_how = R(kBlendHow), c.blend_colour = Colour(R(kBlendColour));
    c.alpha_test = R(kAlphaTest) & 1, c.alpha_order = R(kAlphaOrder) & 7, c.alpha_limit = R(kAlphaLimit) & 255;
    c.half_result = d.half_result, c.own_depth = d.own_depth;
    for (uint32_t n = 0; n < 16; n++)
    {
        const TextureUnit& t = s_textures[n];
        if (!(d.program.units >> n & 1) || !t.there) continue;
        CardTexture& to = c.texture[n];
        to.there = true, to.in_pixels = t.in_pixels, to.remap = t.remap, to.smaller = t.smaller, to.larger = t.larger;
        to.wrap[0] = t.wrap[0], to.wrap[1] = t.wrap[1], to.least = t.least, to.most = t.most, to.bias = t.bias, to.border = t.border;
        const uint32_t levels = t.smaller < 3 || t.smaller > 6 ? 1 : t.levels;
        to.levels.clear(), to.name.clear();
        if (kind != kWithPictures)
        {
            const auto key = [&](uint64_t v) { to.name.append(reinterpret_cast<const char*>(&v), sizeof v); };
            key(t.format | uint64_t(t.swizzled) << 8 | uint64_t(levels) << 16);
            for (uint32_t k = 0; k < levels; k++) key(uint64_t(t.level[k].width) << 32 | t.level[k].height), key(t.level[k].pitch), key(NumberOf(t.level[k].at, t.level[k].length));
        }
        const bool known = kind == kNamed && g_keep->known(to.name);
        for (uint32_t k = 0; k < levels; k++)
        {
            const Level& l = t.level[k];
            CardTexture::Level& picture = to.levels.emplace_back(CardTexture::Level{ l.width, l.height, {} });
            if (known) continue;
            picture.pixels.reserve(size_t(l.width) * l.height);
            for (uint32_t y = 0; y < l.height; y++)
                for (uint32_t x = 0; x < l.width; x++)
                {
                    const Four v = Pixel(t, l, x, y);
                    uint32_t packed = 0;
                    for (size_t j = 0; j < 4; j++) packed |= uint32_t(std::floor(Limited(v[j]) * 255 + 0.5f)) << 8 * j;
                    picture.pixels.push_back(packed);
                }
        }
    }
}

void Draw()
{
    s_work = g_most_work;
    d.stopped = false;
    const bool given = !s_given.empty() || !s_inline.empty();
    if (s_indices.empty() && !given) return;
    if (!OpenTargets()) return;
    g_drawn++;
    if (R(kLogic) & 1) Missing("mixing colours bit by bit");
    if (R(kDepthBounds) & 1) Missing("limits of depth");
    if (R(kStipple) & 1) Missing("triangles with a pattern of holes");
    if (R(kGamma) & 1) Missing("colours made brighter when written");
    const uint32_t code = R(kPixelProgram), place = (code & 3) == 2 ? 0xFEED0001 : 0xFEED0000, offset = code & ~3u;
    // (how long the program is shows only while reading it: so much of what follows as is there. Memory is opened in whole MiB)
    uint32_t there = 1 << 17;
    if (!Address(place, offset, there)) there = std::min(there, 0x100000 - (offset & 0xFFFFF));
    if (!Address(place, offset, there) || !ReadPixelProgram(Address(place, offset, there), there, d.program)) return Missing("a pixel program that can't be read");
    d.half_result = !(R(kPixelControl) & 0x40);
    d.own_depth = (R(kPixelControl) & 0xE) == 0xE;
    d.sprites = s_kind == 1 && R(kSprites) & 1 ? (R(kSprites) >> 8 & 0x3FF) << 4 : 0; // (coordinate 0 is input 4)
    if (Shape() < 3 && R(0x3BC) & 1) Missing("smoothed lines (they are drawn with hard edges)");
    for (uint32_t n = 0; n < 16; n++)
        if (d.program.units >> n & 1) OpenTexture(n);
    s_vertex.start = R(kCodeStart);
    s_vertex.booleans = R(kBooleans);

    Array arrays[16];
    for (uint32_t n = 0; n < 16; n++)
    {
        const uint32_t f = R(kArrayFormat + 4 * n), at = R(kArray + 4 * n);
        arrays[n] = { at >> 31 ? 0xFEED0001 : 0xFEED0000, at & 0x7FFFFFFF, f >> 8 & 255, f >> 4 & 15, f & 15 };
        if (!(R(kInputs) >> n & 1)) arrays[n].size = 0;
        if (!arrays[n].size) continue;
        if (f >> 16) Missing("corners' numbers that change only now and then");
        if (!BytesOfPart(arrays[n].kind) || arrays[n].size > 4) Missing("this kind of numbers for corners"), arrays[n].size = 0;
    }
    if (!s_inline.empty()) SplitInline(arrays);
    if (given)
    {
        s_indices.resize(s_given.size());
        for (uint32_t k = 0; k < s_given.size(); k++) s_indices[k] = k;
    }

    // Goes through the list: "corner" turns a corner's number into the place of what is known about it, "triangle" gets three of those
    bool fine = true;
    const auto walk = [&](const auto& corner, const auto& triangle) {
        std::vector<uint32_t> piece;
        for (size_t k = 0; k < s_indices.size() && fine && !d.stopped;)
        {
            piece.clear();
            for (; k < s_indices.size() && fine; k++)
            {
                if (s_indices[k] == kCut)
                {
                    k++;
                    break;
                }
                piece.push_back(corner(uint32_t(s_indices[k])));
            }
            if (!fine) break;
            const size_t n = piece.size();
            const auto& i = piece;
            switch (s_kind)
            {
            case 1: for (size_t j = 0; j < n; j++) triangle(i[j], i[j], i[j]); break; // (points and lines go the same way: as triangles whose last corners are one)
            case 2: for (size_t j = 0; j + 1 < n; j += 2) triangle(i[j], i[j + 1], i[j + 1]); break;
            case 3: case 4:
                for (size_t j = 0; j + 1 < n; j++) triangle(i[j], i[j + 1], i[j + 1]);
                if (s_kind == 3 && n > 1) triangle(i[n - 1], i[0], i[0]);
                break;
            case 5: for (size_t j = 0; j + 2 < n; j += 3) triangle(i[j], i[j + 1], i[j + 2]); break;
            case 6: for (size_t j = 0; j + 2 < n; j++) j & 1 ? triangle(i[j + 1], i[j], i[j + 2]) : triangle(i[j], i[j + 1], i[j + 2]); break;
            case 7: for (size_t j = 1; j + 1 < n; j++) triangle(i[0], i[j], i[j + 1]); break;
            case 10: for (size_t j = 1; j + 1 < n; j++) triangle(i[j], i[j + 1], i[0]); break; // (the last one's colour counts where it is flat; a polygon's is its first: OpenGL)
            case 8: for (size_t j = 0; j + 3 < n; j += 4) triangle(i[j], i[j + 1], i[j + 3]), triangle(i[j + 1], i[j + 2], i[j + 3]); break;
            case 9: for (size_t j = 0; j + 3 < n; j += 2) triangle(i[j], i[j + 1], i[j + 3]), triangle(i[j + 2], i[j], i[j + 3]); break;
            default: Missing("a kind of drawing there isn't"); break;
            }
        }
    };
    // each corner is worked out once, however many triangles it belongs to
    std::unordered_map<uint32_t, uint32_t> known;
    const auto read = [&](uint32_t index, Corner& c) {
        if (known.size() > kMostDifferent) return Missing("a drawing with more than a million different corners"), fine = false;
        if (given) c = s_given[index];
        else if (!ReadCorner(arrays, index, c)) return Missing("corners in memory that isn't open"), fine = false;
        return true;
    };

    // Numbers with a point, in the target or in a texture, are not on the card yet: these drawings are done here
    bool floats = d.colours && d.colour_format == 11;
    for (uint32_t n = 0; n < 16; n++) floats = floats || (d.program.units >> n & 1 && s_textures[n].there && HasFloats(s_textures[n].format));

    // Nor does a card get numbers that are none, or endless: Vulkan doesn't say what comes of them
    const auto no_number = [](uint32_t method, uint32_t count) {
        for (uint32_t k = 0; k < count; k++)
            if (!std::isfinite(F(method + 4 * k))) return true;
        return false;
    };
    const bool here = floats || no_number(kDepthNear, 1) || no_number(kDepthFar, 1) || no_number(kStretch, 3) || no_number(kMove, 3)
                      || (R(kPushFill) & 1 && (no_number(kPushSlope, 1) || no_number(kPushSteps, 1)));

    static CardDrawing card, before; // (their lists keep their memory)
    bool by_card = false;
    if (g_card || g_keep)
    {
        card = {};
        walk(
            [&](uint32_t index) -> uint32_t {
                const auto [k, fresh] = known.try_emplace(index, uint32_t(card.corners.size()));
                if (!fresh) return k->second;
                Corner c;
                if (!read(index, c)) return 0;
                std::copy(std::begin(c.in), std::end(c.in), card.corners.emplace_back().begin());
                return k->second;
            },
            [&](uint32_t a, uint32_t b, uint32_t c) { card.triangles.insert(card.triangles.end(), { a, b, c }); });
        if (fine && card.triangles.empty()) return;
        if (fine && g_keep && !here && Places(card))
        {
            Gather(card, kNamed);
            if (g_keep->draw(card)) return;
            if (card.again) // (the card has thrown textures away, some of this drawing's among them)
            {
                Gather(card, kNamedWithPixels);
                if (g_keep->draw(card)) return;
            }
        }
        if (g_keep)
        {
            const auto take = [&](uint32_t at, uint32_t pitch, uint32_t bytes) {
                g_keep->take(at, d.swizzled ? uint64_t(bytes) << (d.log_width + d.log_height) : uint64_t(pitch) * (d.area.bottom - 1) + uint64_t(d.area.right) * bytes);
            };
            for (int t = 0; t < d.colours; t++) take(d.colour[t].at, d.colour[t].pitch, ColourBytes());
            if (d.depth_at) take(d.depth_at, d.depth_pitch, d.deep ? 4 : 2);
            g_memory_changes++;
        }
        if (fine && g_card && !here)
        {
            Gather(card, kWithPictures);
            for (int t = 0; t < card.colours; t++) before.colour[t].pixels = card.colour[t].pixels;
            before.depth = card.depth, before.width = card.width, before.height = card.height, before.small = card.small;
            by_card = g_card(card);
        }
        if (by_card)
        {
            Pictures(card, &before);
            if (!g_card_check) return;
            // for the test: what is in memory now is the card's answer. Then everything back, and the same on the processor
            Pictures(card, nullptr);
            Pictures(before, &card);
        }
        fine = true, known.clear();
    }

    std::vector<Seen> seen;
    walk(
        [&](uint32_t index) -> uint32_t {
            const auto [k, fresh] = known.try_emplace(index, uint32_t(seen.size()));
            if (!fresh) return k->second;
            Corner c;
            seen.emplace_back();
            if (read(index, c) && (!Work(16) || !RunVertexProgram(s_vertex, c.in, seen.back().out))) fine = false;
            return k->second;
        },
        [&](uint32_t a, uint32_t b, uint32_t c) { Shape() == 1 ? Point(seen[a]) : Shape() == 2 ? Line(seen[a], seen[b]) : Triangle(seen[a], seen[b], seen[c]); });
    if (by_card && !d.stopped)
    {
        static CardDrawing processor;
        processor = {};
        Gather(processor, kWithPictures);
        g_card_check(card, processor);
    }
}
void Add(uint64_t index)
{
    if (s_indices.size() < kMostCorners) s_indices.push_back(index);
    else Missing("a drawing with more than four million corners");
}
// A number from a list: the mark is what stands in the list, before the first corner's number is added (OpenGL's rule for
// drawing from a base; Mesa's nouveau, nv30_vbo.c, MIT, hands both to the chip as they are, for lists in memory and among the commands)
void AddFromList(uint32_t index)
{
    Add(R(kRestart) & 1 && index == R(kRestartIndex) ? kCut : uint64_t(index + R(kFirstIndex)));
}
void Input(uint32_t n, const Four& v)
{
    s_now[n] = v;
    if (n != 0 || !s_kind) return;
    // input 0 comes last and makes a corner of all that was set
    if (s_given.size() >= kMostCorners / 16) return Missing("a drawing with too many corners among the commands");
    Corner c;
    std::copy(std::begin(s_now), std::end(s_now), c.in);
    s_given.push_back(c);
}
} // namespace

bool (*g_card)(CardDrawing&) = nullptr;
const CardKeep* g_keep = nullptr;
uint64_t g_memory_changes = 0, g_drawn = 0;
void (*g_card_check)(const CardDrawing&, const CardDrawing&) = nullptr;

bool Work(uint64_t amount)
{
    if (s_work >= amount) return s_work -= amount, true;
    s_work = 0;
    Missing("a drawing that takes this much work (the rest of it is left out)");
    return false;
}

void Draw_Reset()
{
    s_vertex = {};
    s_code_word = s_kind = 0;
    for (Four& v : s_now) v = { 0, 0, 0, 1 };
    s_indices.clear(), s_given.clear(), s_inline.clear();
}

void Draw_Method(uint32_t method, uint32_t value)
{
    switch (method)
    {
    case kBeginEnd:
        if (value)
        {
            s_kind = value;
            s_indices.clear(), s_given.clear(), s_inline.clear();
            break;
        }
        if (s_kind) Draw();
        s_kind = 0;
        return;
    case kBatch:
        for (uint32_t k = 0; k <= value >> 24; k++) Add((value & 0xFFFFFF) + k);
        return;
    case kIndexBatch:
    {
        const uint32_t how = R(kIndexPlace), size = how >> 4 & 1 ? 2 : 4, count = (value >> 24) + 1;
        const uint32_t at = Address(how & 1 ? 0xFEED0001 : 0xFEED0000, R(kIndexOffset) + (value & 0xFFFFFF) * size, uint64_t(count) * size);
        if (!at) return Missing("a list of corners in memory that isn't open");
        for (uint32_t k = 0; k < count; k++) AddFromList(size == 2 ? lv2::Read<uint16_t>(at + 2 * k) : lv2::Read<uint32_t>(at + 4 * k));
        return;
    }
    case kIndex16: AddFromList(value & 0xFFFF), AddFromList(value >> 16); return;
    case kIndex32: AddFromList(value); return;
    case kInline:
        if (s_inline.size() < kMostCorners / 16) s_inline.push_back(value); // (a corner takes 500 bytes of the PC's memory, and may be one word here)
        else Missing("a drawing with too many corners among the commands");
        return;
    case kCodeAt: s_code_word = 0; return;
    case kDepthControl: // bit 0 cuts what is nearer or farther than everything, bit 4 holds its depth instead, bit 8 is about corners behind the eye
        if (!(value & 0x11)) Missing("depth that is neither cut nor held at the ends (it is cut)");
        return;
    }
    const auto f = [&](uint32_t back) { return F(method - 4 * back); };
    // numbers of 16 bits with a sign, two to a word, the first in the lower half; "scaled": from -1 to 1
    const auto whole = [](std::array<uint32_t, 2> words, float scale) {
        Four v;
        for (size_t k = 0; k < 4; k++) v[k] = std::max(float(int16_t(words[k / 2] >> 16 * (k & 1))) / scale, scale == 1 ? -32768.f : -1.f);
        return v;
    };
    if (method >= kCode && method < kCode + 128)
    {
        // four words are one instruction; the place moves on by itself
        const uint32_t slot = R(kCodeAt) + s_code_word / 4;
        if (slot < std::size(s_vertex.code)) s_vertex.code[slot][s_code_word % 4] = value;
        s_code_word++;
    }
    else if (method >= kConstants && method < kConstants + 128)
    {
        const uint32_t k = (method - kConstants) / 4, n = R(kConstantAt) + k / 4;
        if (n < std::size(s_vertex.constants)) s_vertex.constants[n][k % 4] = std::bit_cast<float>(value);
    }
    else if (method >= kInput4 && method < kInput4 + 256 && method % 16 == 12) Input((method - kInput4) / 16, { f(3), f(2), f(1), f(0) });
    else if (method >= kInput3 && method < kInput3 + 256 && method % 16 == 8) Input((method - kInput3) / 16, { f(2), f(1), f(0), 1 });
    else if (method >= kInput2 && method < kInput2 + 128 && method % 8 == 4) Input((method - kInput2) / 8, { f(1), f(0), 0, 1 });
    else if (method >= kInput4Whole && method < kInput4Whole + 128 && method % 8 == 4) Input((method - kInput4Whole) / 8, whole({ R(method - 4), value }, 1));
    else if (method >= kInputScaled && method < kInputScaled + 128 && method % 8 == 4) Input((method - kInputScaled) / 8, whole({ R(method - 4), value }, 32767));
    else if (method >= kInput2Whole && method < kInput2Whole + 64)
    {
        const Four v = whole({ value, 0 }, 1);
        Input((method - kInput2Whole) / 4, { v[0], v[1], 0, 1 });
    }
    else if (method >= kInputBytes && method < kInputBytes + 64)
        Input((method - kInputBytes) / 4, { float(value & 255) / 255, float(value >> 8 & 255) / 255, float(value >> 16 & 255) / 255, float(value >> 24) / 255 });
}
} // namespace ps3::rsx
