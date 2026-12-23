// SPDX-License-Identifier: GPL-3.0-or-later
// The RSX's vertex and pixel programs, run one instruction after the other on the PC's processor. Slow and plain
// on purpose: this is what a faster way (translating them for the PC's graphics card) will be compared with.
//
// The layout of the instructions, the numbers of operations and registers: the descriptions at the top of
// PSL1GHT's shader compiler (common/librsxcgc/common/rsx_vp_ucode.c and rsx_fp_ucode.h, commit 44970be, Apache-2.0).
// Facts only, no code taken. What the operations do: OpenGL's public extensions NV_vertex_program, NV_vertex_program2,
// NV_vertex_program3, NV_fragment_program and NV_fragment_program2, whose operations have the same names.
//
// Results must be the same on every PC. So nothing here uses the C++ library's exp, log or sin, which
// differ between systems: those are worked out with plain sums and products below.
#include "rsx_inside.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace ps3::rsx
{
namespace
{
constexpr float kInfinity = std::numeric_limits<float>::infinity(), kNan = std::numeric_limits<float>::quiet_NaN();
constexpr double kLog2 = 0.693147180559945309417, kHalfPi = 1.57079632679489661923;

float Exp2(float x)
{
    if (x != x) return x;
    if (x >= 128) return kInfinity;
    if (x < -150) return 0;
    const double n = std::floor(double(x) + 0.5), f = (double(x) - n) * kLog2;
    double sum = 1, part = 1;
    for (int k = 1; k < 16; k++) sum += part *= f / k;
    return float(std::ldexp(sum, int(n)));
}
float Log2(float x)
{
    if (x == 0) return -kInfinity;
    if (!(x > 0)) return kNan;
    if (x == kInfinity) return x;
    int e;
    double m = std::frexp(double(x), &e);
    if (m < 0.70710678118654752440) m *= 2, e--;
    const double s = (m - 1) / (m + 1), square = s * s;
    double sum = 0, power = s;
    for (int k = 1; k < 32; k += 2, power *= square) sum += power / k;
    return float(e + 2 * sum / kLog2);
}
float Sine(float x, int quarters) // of x plus so many quarter turns
{
    if (!(std::fabs(x) < 1e9f)) return kNan;
    const double n = std::floor(double(x) / kHalfPi + 0.5), r = double(x) - n * kHalfPi, square = r * r;
    const int64_t quarter = int64_t(n) + quarters;
    double sum = 0, part = quarter & 1 ? 1 : r;
    for (int k = quarter & 1 ? 1 : 2; k < 22; k += 2)
    {
        sum += part;
        part *= -square / (k * (k + 1));
    }
    return float(quarter & 2 ? -sum : sum);
}
float ReciprocalRoot(float x) { return x < 0 || x != x ? kNan : x == 0 ? std::copysign(kInfinity, x) : float(1 / std::sqrt(double(x))); }
float Power(float x, float y) // as the operation is defined: 2 to the (y times log2 x)
{
    return Exp2(y * Log2(x));
}
Four Light(float x, float y, float w)
{
    const float most = 128 - 1.f / 256, shine = w == 0 && y == y ? 1 : Power(std::max(y, 0.f), std::clamp(w, -most, most)); // (0 to the 0 is 1)
    return { 1, std::max(x, 0.f), x > 0 ? shine : 0.f, 1 };
}
float Between0And1(float v) { return v > 0 ? std::min(v, 1.f) : 0; } // (not a number becomes 0)

// Tests: 1 less, 2 equal, 4 greater than zero, any mixture; not a number passes only "always" and "not equal"
bool Holds(uint32_t test, float v)
{
    if (test == 7) return true;
    if (v != v) return test == 5;
    return test >> (v < 0 ? 0 : v == 0 ? 1 : 2) & 1;
}
bool Compare(uint32_t order, float a, float b) // in the order of the set-if operations
{
    switch (order)
    {
    case 0: return a < b;
    case 1: return a >= b;
    case 2: return a == b;
    case 3: return false;
    case 4: return a > b;
    case 5: return a <= b;
    case 6: return a != b;
    default: return true;
    }
}
// The same in a vertex program: "not a number" on either side gives "not a number" (NV_vertex_program2; pixel programs say no, or yes for "not equal")
float CornerCompare(uint32_t order, float a, float b) { return order != 3 && order != 7 && (a != a || b != b) ? kNan : float(Compare(order, a, b)); }
constexpr uint32_t Part(uint32_t word, int low, int bits) { return word >> low & ((1u << bits) - 1); }
} // namespace

uint32_t HalfFromFloat(float v)
{
    const uint32_t b = std::bit_cast<uint32_t>(v), sign = b >> 16 & 0x8000, e = b >> 23 & 255;
    const uint32_t m = b & 0x7FFFFF;
    if (e == 255) return sign | 0x7C00 | (m ? 0x200 : 0);
    if (e < 102) return sign;
    // the bits behind the last one that stays decide: more than half up, exactly half to the even one
    const uint32_t shift = e < 113 ? 126 - e : 13, whole = e < 113 ? m | 0x800000 : (e - 112) << 23 | m;
    const uint32_t kept = whole >> shift, rest = whole & ((1u << shift) - 1), middle = 1u << (shift - 1);
    const uint32_t rounded = kept + (rest > middle || (rest == middle && kept & 1));
    return sign | std::min(rounded, 0x7C00u);
}
float FloatFromHalf(uint32_t h)
{
    const uint32_t sign = (h & 0x8000) << 16, e = h >> 10 & 31, m = h & 0x3FF;
    if (e == 31) return std::bit_cast<float>(sign | 0x7F800000 | m << 13);
    if (e) return std::bit_cast<float>(sign | (e + 112) << 23 | m << 13);
    const float v = float(m) / 16777216;
    return sign ? -v : v;
}

// ---------------------------------------------------------------- vertex programs
// One instruction keeps two units busy, one for four numbers at once and one for a single number (its result
// goes to every place). Both read their operands before either writes.
bool RunVertexProgram(const VertexUnit& unit, const Four (&in)[16], Four (&out)[16])
{
    Four r[64] = {}, condition[2] = {};
    int32_t address[2][4] = {};
    uint32_t back[8], depth = 0, at = unit.start;
    for (Four& o : out) o = { 0, 0, 0, 1 };
    for (int steps = 0; steps < 65536; steps++) // (a program that never ends would hold everything up)
    {
        if (!Work(1)) return false;
        if (at >= std::size(unit.code)) return Missing("a vertex program that runs out of its memory"), false;
        const auto& w = unit.code[at];
        uint32_t next = at + 1;
        const uint32_t vector = Part(w[1], 22, 5), scalar = Part(w[1], 27, 5);
        const uint32_t bits[3] = { Part(w[1], 0, 8) << 9 | w[2] >> 23, Part(w[2], 6, 17), Part(w[2], 0, 6) << 11 | w[3] >> 21 };
        const auto source = [&](int n) -> Four {
            const uint32_t s = bits[n];
            Four v{};
            switch (s & 3)
            {
            case 1: v = r[Part(s, 2, 6)]; break;
            case 2: v = in[Part(w[1], 8, 4)]; break;
            case 3:
            {
                int32_t index = int32_t(Part(w[1], 12, 10));
                if (w[3] & 2) index += address[w[0] >> 24 & 1][w[0] & 3];
                if (index >= 0 && index < int32_t(std::size(unit.constants))) v = unit.constants[index];
                break;
            }
            }
            Four result;
            for (int k = 0; k < 4; k++)
            {
                float f = v[Part(s, 14 - 2 * k, 2)];
                if (w[0] >> (21 + n) & 1) f = std::fabs(f);
                result[size_t(k)] = s >> 16 & 1 ? -f : f;
            }
            return result;
        };
        const uint32_t test = Part(w[0], 10, 3), which = w[0] >> 25 & 1;
        const auto passes = [&](int k) { return Holds(test, condition[which][Part(w[0], 8 - 2 * k, 2)]); };
        const auto any = [&] { return passes(0) || passes(1) || passes(2) || passes(3); }; // what jumps, calls and returns ask
        if (w[0] >> 27 & 1) Missing("inputs picked by an address register in vertex programs");

        Four a{}, b{}, c{}, v{}, s{};
        if (vector || scalar) a = source(0), b = source(1), c = source(2);
        const float x = c[0];
        switch (vector)
        {
        case 0x00: break;
        case 0x01: v = a; break;
        case 0x02: for (int k = 0; k < 4; k++) v[k] = a[k] * b[k]; break;
        case 0x03: for (int k = 0; k < 4; k++) v[k] = a[k] + c[k]; break;
        case 0x04: for (int k = 0; k < 4; k++) v[k] = a[k] * b[k] + c[k]; break;
        case 0x05: v.fill(a[0] * b[0] + a[1] * b[1] + a[2] * b[2]); break;
        case 0x06: v.fill(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + b[3]); break;
        case 0x07: v.fill(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]); break;
        case 0x08: v = { 1, a[1] * b[1], a[2], b[3] }; break;
        case 0x09: for (int k = 0; k < 4; k++) v[k] = a[k] != a[k] || a[k] < b[k] ? a[k] : b[k]; break;
        case 0x0A: for (int k = 0; k < 4; k++) v[k] = a[k] != a[k] || a[k] > b[k] ? a[k] : b[k]; break;
        case 0x0B: case 0x0C: for (int k = 0; k < 4; k++) v[k] = CornerCompare(vector - 0x0B, a[k], b[k]); break;
        case 0x0D: for (int k = 0; k < 4; k++) v[k] = std::floor(a[k]); break; // to an address register
        case 0x0E: for (int k = 0; k < 4; k++) v[k] = a[k] - std::floor(a[k]); break;
        case 0x0F: for (int k = 0; k < 4; k++) v[k] = std::floor(a[k]); break;
        case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15:
            for (int k = 0; k < 4; k++) v[k] = CornerCompare(vector - 0x10 + 2, a[k], b[k]);
            break;
        case 0x16: for (int k = 0; k < 4; k++) v[k] = a[k] == a[k] ? float((a[k] > 0) - (a[k] < 0)) : a[k]; break;
        case 0x17: for (int k = 0; k < 4; k++) v[k] = std::floor(a[k] + 0.5f); break; // rounded, to an address register
        case 0x18: Missing("adding to an address register in vertex programs"); break;
        case 0x19: Missing("textures in vertex programs"); break;
        default: Missing("an unknown operation in a vertex program"); break;
        }
        switch (scalar)
        {
        case 0x00: break;
        case 0x01: s = c; break;
        case 0x02: s.fill(1 / x); break;
        case 0x03: // never quite nothing, never quite everything
        {
            const float i = 1 / x, small = std::bit_cast<float>(0x1F800000u), large = std::bit_cast<float>(0x5F7FFFFFu);
            s.fill(std::copysign(std::clamp(std::fabs(i), small, large), i));
            break;
        }
        case 0x04: s.fill(ReciprocalRoot(x)); break;
        case 0x05: s = { Exp2(std::floor(x)), x - std::floor(x), Exp2(x), 1 }; break;
        case 0x06: // the exponent, what is left (1 to 2), and both together
        {
            int e = 0;
            const float whole = std::fabs(x), rest = whole > 0 && whole < kInfinity ? 2 * std::frexp(whole, &e) : whole == whole ? 1 : x;
            s = { whole > 0 && whole < kInfinity ? float(e - 1) : Log2(whole), rest, Log2(whole), 1 };
            break;
        }
        case 0x07: s = Light(c[0], c[1], c[3]); break;
        case 0x0D: s.fill(Log2(x)); break;
        case 0x0E: s.fill(Exp2(x)); break;
        case 0x0F: s.fill(Sine(x, 0)); break;
        case 0x10: s.fill(Sine(x, 1)); break;
        case 0x09: case 0x0B: // go to, call
            if (!any()) break;
            if (scalar == 0x0B)
            {
                if (depth == std::size(back)) return Missing("calls nested too deep in a vertex program"), false;
                back[depth++] = next;
            }
            next = Part(bits[2], 8, 9);
            break;
        case 0x11: // go to, if one of 32 switches is on (or off)
            if ((unit.booleans >> Part(bits[2], 2, 5) & 1) == Part(bits[2], 7, 1)) next = Part(bits[2], 8, 9);
            break;
        case 0x0C:
            if (!any()) break;
            if (!depth) return true;
            next = back[--depth];
            break;
        default: Missing("an unknown operation in a vertex program"); break;
        }

        const bool conditional = w[0] >> 13 & 1, to_condition = w[0] >> 29 & 1, saturate = w[0] >> 26 & 1, vector_out = w[0] >> 30 & 1;
        const uint32_t output = Part(w[3], 2, 5), vector_mask = Part(w[3], 13, 4), scalar_mask = Part(w[3], 17, 4);
        const bool branch = scalar == 0x09 || scalar == 0x0B || scalar == 0x0C || scalar == 0x11;
        bool pass[4];
        for (int k = 0; k < 4; k++) pass[k] = !conditional || passes(k);
        const auto write = [&](Four& to, const Four& from, uint32_t mask) {
            for (int k = 0; k < 4; k++)
                if (mask >> (3 - k) & 1 && pass[k]) to[k] = saturate ? Between0And1(from[k]) : from[k];
        };
        if (vector)
        {
            const uint32_t to = Part(w[0], 15, 6);
            if (vector == 0x0D || vector == 0x17)
            {
                for (int k = 0; k < 4; k++)
                    if (vector_mask >> (3 - k) & 1 && pass[k]) address[to & 1][k] = v[k] == v[k] ? int32_t(std::clamp(v[k], -1e6f, 1e6f)) : 0;
            }
            else if (to != 63) write(r[to], v, vector_mask);
            if (vector_out && output < 16) write(out[output], v, vector_mask);
            if (to_condition) write(condition[which], v, vector_mask);
        }
        if (scalar && !branch)
        {
            const uint32_t to = Part(w[3], 7, 6);
            if (to != 63) write(r[to], s, scalar_mask);
            if (!vector_out && output < 16) write(out[output], s, scalar_mask);
            if (to_condition) write(condition[which], s, scalar_mask);
        }
        if (w[3] & 1) return true;
        at = next;
    }
    Missing("a vertex program that doesn't end");
    return false;
}

// ---------------------------------------------------------------- pixel programs
namespace
{
constexpr uint32_t kKill = 0x12, kTexture = 0x17, kTextureProjected = 0x18, kTextureSlopes = 0x19, kTextureLevel = 0x2F, kTextureBias = 0x31;
bool ReadsTexture(uint32_t op) { return (op >= kTexture && op <= kTextureSlopes) || op == kTextureLevel || op == kTextureBias; }
uint32_t SourcesOf(uint32_t op) // how many operands it has: a constant counts only where one is read
{
    switch (op)
    {
    case 0x00: case 0x12: case 0x20: case 0x21: case 0x3D: case 0x3E: return 0;
    case 0x01: case 0x10: case 0x11: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17: case 0x18: case 0x1A: case 0x1B: case 0x1C:
    case 0x1D: case 0x1E: case 0x22: case 0x23: case 0x24: case 0x25: case 0x27: case 0x28: case 0x29: case 0x2A: case 0x2F: case 0x31: case 0x39: case 0x3C: return 1;
    case 0x04: case 0x19: case 0x1F: case 0x2E: return 3;
    default: return 2;
    }
}
} // namespace

bool ReadPixelProgram(uint32_t address, uint32_t bytes_there, PixelProgram& program)
{
    program = {};
    const auto word = [&](uint32_t n) { return std::rotl(lv2::Read<uint32_t>(address + 4 * n), 16); }; // (its halves lie swapped)
    const uint32_t words = std::min(bytes_there / 4, 4u * 8192);
    for (uint32_t at = 0; at + 4 <= words;)
    {
        const uint32_t w[4] = { word(at), word(at + 1), word(at + 2), word(at + 3) };
        PixelInstruction i{};
        i.place = at;
        at += 4;
        i.last = w[0] & 1;
        i.register_ = uint8_t(Part(w[0], 1, 6));
        i.half = w[0] >> 7 & 1;
        i.sets_condition = w[0] >> 8 & 1;
        i.mask = uint8_t(Part(w[0], 9, 4));
        i.input = uint8_t(Part(w[0], 13, 4));
        i.unit = uint8_t(Part(w[0], 17, 4));
        i.twice_minus_one = w[0] >> 21 & 1;
        i.precision = uint8_t(Part(w[0], 22, 2));
        i.op = uint8_t(Part(w[0], 24, 6));
        i.no_register = w[0] >> 30 & 1;
        i.saturate = w[0] >> 31;
        i.condition = uint8_t(Part(w[1], 18, 3));
        for (int k = 0; k < 4; k++) i.condition_swizzle[k] = uint8_t(Part(w[1], 21 + 2 * k, 2));
        i.flow = w[2] >> 31;
        if (i.flow)
        {
            i.otherwise = w[2] & 0x7FFFFFFF;
            i.after = w[3];
            i.count = Part(w[2], 2, 8);
        }
        else
        {
            i.scale = uint8_t(Part(w[2], 28, 3));
            i.no_perspective = w[3] >> 31;
            bool constant = false;
            for (uint32_t n = 0; n < 3; n++)
            {
                PixelSource& s = i.source[n];
                const uint32_t b = w[n + 1];
                s.kind = n < SourcesOf(i.op) ? PixelSource::Kind(b & 3) : PixelSource::None;
                s.index = uint8_t(Part(b, 2, 6));
                s.half = b >> 8 & 1;
                for (int k = 0; k < 4; k++) s.swizzle[k] = uint8_t(Part(b, 9 + 2 * k, 2));
                s.negative = b >> 17 & 1;
                s.absolute = b >> (n == 0 ? 29 : 18) & 1;
                if (s.kind == PixelSource::Input) program.inputs |= 1u << i.input;
                if (s.kind == PixelSource::Constant) constant = true;
            }
            if (constant)
            {
                if (at + 4 > words) return false;
                for (uint32_t k = 0; k < 4; k++) i.constant[k] = std::bit_cast<float>(word(at + k));
                at += 4;
            }
            // (which input is read may move with a loop's index: 0x7FC, or 0 in programs written by hand, is "it doesn't")
            const uint32_t moved = Part(w[3], 19, 11);
            if (moved != 0 && moved != 0x7FC && std::any_of(std::begin(i.source), std::end(i.source), [](const PixelSource& s) { return s.kind == PixelSource::Input; }))
                Missing("inputs picked by a loop's index in pixel programs");
            if (ReadsTexture(i.op)) program.units |= 1u << i.unit;
            if (i.op == kKill) program.kills = true;
        }
        program.code.push_back(i);
        if (i.last) return true;
    }
    return false;
}

Four RegisterValue(const Quad& q, uint32_t index, bool half, int pixel)
{
    Four v;
    for (uint32_t k = 0; k < 4; k++)
        if (half)
        {
            const uint32_t two = q.registers[index >> 1][(index & 1) * 2 + k / 2][pixel];
            v[k] = FloatFromHalf(k & 1 ? two >> 16 : two & 0xFFFF);
        }
        else v[k] = std::bit_cast<float>(q.registers[index][k][pixel]);
    return v;
}

namespace
{
struct PixelRun
{
    const PixelProgram& program;
    Quad& q;
    const Samplers& samplers;
    uint32_t left_loop = 0; // pixels that have left the innermost loop
    int steps = 0;
    bool over = false;    // nothing more of this program is run
    bool endless = false; // and the whole drawing has to stop

    size_t Find(uint32_t place, size_t from) const // the instruction that stands there; the end if there is none
    {
        const auto p = std::lower_bound(program.code.begin() + ptrdiff_t(from), program.code.end(), place, [](const PixelInstruction& i, uint32_t at) { return i.place < at; });
        return size_t(p - program.code.begin());
    }
    Four Source(const PixelInstruction& i, int n, int pixel) const
    {
        const PixelSource& s = i.source[n];
        Four v{};
        switch (s.kind)
        {
        case PixelSource::Register: v = RegisterValue(q, s.index, s.half, pixel); break;
        case PixelSource::Constant: v = i.constant; break;
        case PixelSource::Input:
            v = q.in[i.input][pixel];
            if (i.no_perspective) // what the hardware has before it divides by 1 / w
                for (float& f : v) f *= q.one_over_w[pixel];
            break;
        case PixelSource::None: return v;
        }
        Four result;
        for (size_t k = 0; k < 4; k++)
        {
            float f = v[s.swizzle[k]];
            if (s.absolute) f = std::fabs(f);
            result[k] = s.negative ? -f : f;
        }
        return result;
    }
    bool Passes(const PixelInstruction& i, int k, int pixel) const { return Holds(i.condition, q.condition[pixel][i.condition_swizzle[k]]); }
    bool Any(const PixelInstruction& i, int pixel) const { return Passes(i, 0, pixel) || Passes(i, 1, pixel) || Passes(i, 2, pixel) || Passes(i, 3, pixel); }

    void Texture(const PixelInstruction& i, Four (&v)[4])
    {
        Four place[4];
        float detail[4] = {};
        for (int p = 0; p < 4; p++)
        {
            place[p] = Source(i, 0, p);
            if (i.op == kTextureProjected)
                for (int k = 0; k < 3; k++) place[p][k] /= place[p][3];
        }
        if (i.op == kTextureLevel)
            for (int p = 0; p < 4; p++) detail[p] = place[p][3];
        else
        {
            float width, height;
            samplers.size(i.unit, width, height);
            float right[2], down[2];
            if (i.op == kTextureSlopes)
            {
                const Four r = Source(i, 1, 0), d = Source(i, 2, 0);
                right[0] = r[0], right[1] = r[1], down[0] = d[0], down[1] = d[1];
            }
            else
                for (int k = 0; k < 2; k++) right[k] = place[1][k] - place[0][k], down[k] = place[2][k] - place[0][k];
            const auto square = [&](const float (&d)[2]) { return d[0] * width * d[0] * width + d[1] * height * d[1] * height; };
            const float longest = std::max(square(right), square(down)); // (squared: half its logarithm)
            const float level = longest > 0 ? 0.5f * Log2(longest) : -100;
            for (int p = 0; p < 4; p++) detail[p] = level + (i.op == kTextureBias ? place[p][3] : 0);
        }
        for (int p = 0; p < 4; p++)
        {
            v[p] = samplers.sample(i.unit, place[p], detail[p]);
            if (i.twice_minus_one)
                for (float& f : v[p]) f = 2 * f - 1;
        }
    }
    static uint32_t Pack8(float v) { return uint32_t(std::floor(Between0And1(v) * 255 + 0.5f)); }
    Four Calculate(const PixelInstruction& i, int pixel) const
    {
        const Four a = Source(i, 0, pixel), b = Source(i, 1, pixel), c = Source(i, 2, pixel);
        Four v{};
        switch (i.op)
        {
        case 0x01: v = a; break;
        case 0x02: for (int k = 0; k < 4; k++) v[k] = a[k] * b[k]; break;
        case 0x03: for (int k = 0; k < 4; k++) v[k] = a[k] + b[k]; break;
        case 0x04: for (int k = 0; k < 4; k++) v[k] = a[k] * b[k] + c[k]; break;
        case 0x05: v.fill(a[0] * b[0] + a[1] * b[1] + a[2] * b[2]); break;
        case 0x06: v.fill(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]); break;
        case 0x07: v = { 1, a[1] * b[1], a[2], b[3] }; break;
        case 0x08: for (int k = 0; k < 4; k++) v[k] = a[k] < b[k] ? a[k] : b[k]; break;
        case 0x09: for (int k = 0; k < 4; k++) v[k] = a[k] > b[k] ? a[k] : b[k]; break;
        case 0x0A: for (int k = 0; k < 4; k++) v[k] = a[k] < b[k]; break;
        case 0x0B: for (int k = 0; k < 4; k++) v[k] = a[k] >= b[k]; break;
        case 0x0C: for (int k = 0; k < 4; k++) v[k] = a[k] <= b[k]; break;
        case 0x0D: for (int k = 0; k < 4; k++) v[k] = a[k] > b[k]; break;
        case 0x0E: for (int k = 0; k < 4; k++) v[k] = a[k] != b[k]; break;
        case 0x0F: for (int k = 0; k < 4; k++) v[k] = a[k] == b[k]; break;
        case 0x10: for (int k = 0; k < 4; k++) v[k] = a[k] - std::floor(a[k]); break;
        case 0x11: for (int k = 0; k < 4; k++) v[k] = std::floor(a[k]); break;
        case 0x1A: v.fill(1 / a[0]); break;
        case 0x1B: v.fill(ReciprocalRoot(a[0])); break;
        case 0x1C: v.fill(Exp2(a[0])); break;
        case 0x1D: v.fill(Log2(a[0])); break;
        case 0x1E: v = Light(a[0], a[1], a[3]); break;
        case 0x1F: for (int k = 0; k < 4; k++) v[k] = a[k] * b[k] + (1 - a[k]) * c[k]; break;
        case 0x20: v.fill(1); break;
        case 0x21: v.fill(0); break;
        case 0x22: v.fill(Sine(a[0], 1)); break;
        case 0x23: v.fill(Sine(a[0], 0)); break;
        case 0x24: v.fill(std::bit_cast<float>(HalfFromFloat(a[0]) | HalfFromFloat(a[1]) << 16)); break;
        case 0x25:
        {
            const uint32_t w = std::bit_cast<uint32_t>(a[0]);
            const float low = FloatFromHalf(w & 0xFFFF), high = FloatFromHalf(w >> 16);
            v = { low, high, low, high };
            break;
        }
        case 0x26: v.fill(Power(a[0], b[0])); break;
        case 0x27: v.fill(std::bit_cast<float>(Pack8(a[0]) | Pack8(a[1]) << 8 | Pack8(a[2]) << 16 | Pack8(a[3]) << 24)); break;
        case 0x28:
        {
            const uint32_t w = std::bit_cast<uint32_t>(a[0]);
            for (int k = 0; k < 4; k++) v[k] = float(w >> 8 * k & 255) / 255;
            break;
        }
        case 0x2E: v.fill(a[0] * b[0] + a[1] * b[1] + c[0]); break;
        case 0x38: v.fill(a[0] * b[0] + a[1] * b[1]); break;
        case 0x39:
        {
            const float f = ReciprocalRoot(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
            v = { a[0] * f, a[1] * f, a[2] * f, a[3] };
            break;
        }
        case 0x3A: for (int k = 0; k < 4; k++) v[k] = a[k] / b[0]; break;
        case 0x3B: for (int k = 0; k < 4; k++) v[k] = a[k] * ReciprocalRoot(b[0]); break;
        default: Missing("an operation in a pixel program"); break;
        }
        return v;
    }
    void Write(const PixelInstruction& i, int pixel, Four v)
    {
        static constexpr float kScales[8] = { 1, 2, 4, 8, 1, 0.5f, 0.25f, 0.125f };
        for (int k = 0; k < 4; k++)
        {
            if (!(i.mask >> k & 1) || !Passes(i, k, pixel)) continue;
            // (packed numbers are only patterns of bits: nothing may be done to them)
            float f = i.scale ? v[k] * kScales[i.scale] : v[k];
            if (i.saturate) f = Between0And1(f);
            if (i.precision == 1) f = FloatFromHalf(HalfFromFloat(f));
            else if (i.precision == 2) f = f == f ? std::floor(std::clamp(f, -2.f, 2047.f / 1024) * 1024 + 0.5f) / 1024 : 0; // 12 bits, ten behind the point
            v[k] = f;
        }
        const Four before = q.condition[pixel];
        for (int k = 0; k < 4; k++)
        {
            if (!(i.mask >> k & 1) || !Holds(i.condition, before[i.condition_swizzle[k]])) continue;
            if (i.sets_condition) q.condition[pixel][size_t(k)] = v[size_t(k)];
            if (i.no_register) continue;
            if (i.half)
            {
                uint32_t& two = q.registers[i.register_ >> 1][(i.register_ & 1) * 2 + k / 2][pixel];
                const uint32_t h = HalfFromFloat(v[size_t(k)]);
                two = k & 1 ? (two & 0xFFFF) | h << 16 : (two & 0xFFFF0000) | h;
            }
            else q.registers[i.register_][k][pixel] = std::bit_cast<uint32_t>(v[size_t(k)]);
        }
    }

    // Runs the instructions from "at" up to "stop" for the pixels in "who"
    void Block(size_t at, size_t stop, uint32_t who, int depth)
    {
        if (depth > 64) return Missing("a pixel program nested too deep"), void(over = true); // (NV_fragment_program2 asks for 48)
        while (at < stop && !over)
        {
            const uint32_t active = who & ~left_loop;
            if (!active) return;
            if (++steps > 65536) return Missing("a pixel program that doesn't end"), void(over = endless = true);
            const PixelInstruction& i = program.code[at];
            if (!Work(i.flow ? 1 + i.count : ReadsTexture(i.op) ? 16 : 1)) return void(over = endless = true); // (a loop's turns cost something even when nothing is in it)
            if (i.flow)
            {
                uint32_t yes = 0;
                for (int p = 0; p < 4; p++)
                    if (active >> p & 1 && Any(i, p)) yes |= 1u << p;
                const size_t after = Find(i.after, at + 1);
                switch (i.op)
                {
                case 0: left_loop |= yes; at++; break;
                case 2:
                {
                    const size_t otherwise = std::min(Find(i.otherwise, at + 1), after);
                    if (yes) Block(at + 1, otherwise, yes, depth + 1);
                    if (active & ~yes) Block(otherwise, after, active & ~yes, depth + 1);
                    at = after;
                    break;
                }
                case 3:
                case 4:
                {
                    const uint32_t outside = left_loop;
                    for (uint32_t n = 0; n < i.count && (yes & ~left_loop) && !over; n++) Block(at + 1, after, yes, depth + 1);
                    left_loop = outside;
                    at = after;
                    break;
                }
                default: Missing("calls in a pixel program"); over = true; break;
                }
                continue;
            }
            at++;
            if (i.op == 0 || i.op == 0x3D || i.op == 0x3E) continue; // nothing to do, or hints for the hardware
            if (i.op == kKill)
            {
                for (int p = 0; p < 4; p++)
                    if (active >> p & 1 && Any(i, p)) q.killed |= 1u << p;
                continue;
            }
            Four v[4];
            if (ReadsTexture(i.op)) Texture(i, v);
            else if (i.op == 0x15 || i.op == 0x16) // the difference to the neighbour on the right, or below
            {
                const int step = i.op == 0x15 ? 1 : 2;
                for (int p = 0; p < 4; p++)
                {
                    const Four here = Source(i, 0, p & ~step), there = Source(i, 0, p | step);
                    for (int k = 0; k < 4; k++) v[p][k] = there[k] - here[k];
                }
            }
            else
                for (int p = 0; p < 4; p++)
                    if (active >> p & 1) v[p] = Calculate(i, p);
            for (int p = 0; p < 4; p++)
                if (active >> p & 1) Write(i, p, v[p]);
        }
    }
};
} // namespace

bool RunPixelProgram(const PixelProgram& program, Quad& q, const Samplers& samplers)
{
    std::memset(q.registers, 0, sizeof q.registers);
    for (Four& c : q.condition) c = {};
    q.killed = 0;
    PixelRun run{ program, q, samplers };
    run.Block(0, program.code.size(), 15, 0);
    return !run.endless;
}
} // namespace ps3::rsx
