// SPDX-License-Identifier: GPL-3.0-or-later
// The RSX's vertex and pixel programs as GLSL. Each instruction becomes a few lines that do what rsx_shaders.cpp does for it, in
// the same order; that file says where the instructions' layout and meaning come from.
#include "card.h"

#include <algorithm>
#include <bit>
#include <cstdarg>
#include <cstdio>

namespace ps3::rsx::card
{
namespace
{
constexpr uint32_t Part(uint32_t word, int low, int bits) { return word >> low & ((1u << bits) - 1); }
void Add(std::string& to, const char* format, ...)
{
    char line[2048];
    va_list list;
    va_start(list, format);
    std::vsnprintf(line, sizeof line, format, list);
    va_end(list);
    to += line;
}
std::string Say(const char* format, ...)
{
    char line[2048];
    va_list list;
    va_start(list, format);
    std::vsnprintf(line, sizeof line, format, list);
    va_end(list);
    return line;
}
constexpr char kPart[] = "xyzw";

// Not a number: "min" and "max" may give either side for it, so the choices are spelled out where the console's answer is known
const char kBoth[] = R"(
#define kInfinity uintBitsToFloat(0x7F800000u)
#define kNan uintBitsToFloat(0x7FC00000u)
float Held(float v) { return v > 0.0 ? min(v, 1.0) : 0.0; }
vec4 Held(vec4 v) { return vec4(Held(v.x), Held(v.y), Held(v.z), Held(v.w)); }
float Log2(float x) { return x == 0.0 ? -kInfinity : x > 0.0 ? log2(x) : kNan; }
float Root(float x) { return x == 0.0 ? ((floatBitsToUint(x) >> 31) != 0u ? -kInfinity : kInfinity) : x > 0.0 ? inversesqrt(x) : kNan; }
float Power(float x, float y) { return exp2(y * Log2(x)); }
vec4 Light(float x, float y, float w)
{
    float shine = w == 0.0 && y == y ? 1.0 : Power(max(y, 0.0), clamp(w, -127.99609375, 127.99609375));
    return vec4(1.0, max(x, 0.0), x > 0.0 ? shine : 0.0, 1.0);
}
)";
// Four tests at once: 1 less, 2 equal, 4 greater than zero, any mixture
std::string Test(uint32_t test, const std::string& v)
{
    static const char* const kNames[] = { "", "lessThan", "equal", "lessThanEqual", "greaterThan", "notEqual", "greaterThanEqual" };
    if (test == 0) return "bvec4(false)";
    if (test == 7) return "bvec4(true)";
    return Say("%s(%s, vec4(0.0))", kNames[test], v.c_str());
}
std::string Compare(uint32_t order, const char* a, const char* b) // in the order of the set-if operations
{
    static const char* const kNames[] = { "lessThan", "greaterThanEqual", "equal", "", "greaterThan", "lessThanEqual", "notEqual" };
    if (order == 3) return "vec4(0.0)";
    if (order == 7) return "vec4(1.0)";
    return Say("vec4(%s(%s, %s))", kNames[order], a, b);
}
std::string CornerCompare(uint32_t order) // in a vertex program "not a number" on either side gives "not a number"
{
    const std::string v = Compare(order, "a", "b");
    return order == 3 || order == 7 ? v : "mix(" + v + ", vec4(kNan), NoNumber(a, b))";
}
std::string Swizzle(const uint8_t (&s)[4])
{
    if (s[0] == 0 && s[1] == 1 && s[2] == 2 && s[3] == 3) return "";
    return { '.', kPart[s[0]], kPart[s[1]], kPart[s[2]], kPart[s[3]] };
}

// ---------------------------------------------------------------- vertex programs
struct VertexWriter
{
    const VertexUnit& unit;
    std::string& to;
    bool jumps = false;
    static constexpr uint32_t kEnd = 512;

    std::string Condition(const std::array<uint32_t, 4>& w) const
    {
        uint8_t s[4];
        for (int k = 0; k < 4; k++) s[k] = uint8_t(Part(w[0], 8 - 2 * k, 2));
        return Test(Part(w[0], 10, 3), Say("cc%u%s", w[0] >> 25 & 1, Swizzle(s).c_str()));
    }
    std::string Source(const std::array<uint32_t, 4>& w, int n) const
    {
        const uint32_t s = n == 0 ? Part(w[1], 0, 8) << 9 | w[2] >> 23 : n == 1 ? Part(w[2], 6, 17) : Part(w[2], 0, 6) << 11 | w[3] >> 21;
        std::string v;
        switch (s & 3)
        {
        case 1: v = Say("r[%u]", Part(s, 2, 6)); break;
        case 2: v = Say("v%u", Part(w[1], 8, 4)); break;
        case 3:
        {
            const uint32_t index = Part(w[1], 12, 10);
            if (w[3] & 2) v = Say("Picked(%u + a%u.%c)", index, w[0] >> 24 & 1, kPart[w[0] & 3]);
            else v = index < 512 ? Say("c[%u]", index) : "vec4(0.0)";
            break;
        }
        default: v = "vec4(0.0)"; break;
        }
        uint8_t swizzle[4];
        for (int k = 0; k < 4; k++) swizzle[k] = uint8_t(Part(s, 14 - 2 * k, 2));
        v += Swizzle(swizzle);
        if (w[0] >> (21 + n) & 1) v = "abs(" + v + ")";
        return s >> 16 & 1 ? "-" + v : v;
    }
    static bool IsJump(uint32_t scalar) { return scalar == 0x09 || scalar == 0x0B || scalar == 0x0C || scalar == 0x11; }

    // One instruction. "next" is set where a jump is taken
    bool One(uint32_t at)
    {
        const auto& w = unit.code[at];
        const uint32_t vector = Part(w[1], 22, 5), scalar = Part(w[1], 27, 5);
        if (w[0] >> 27 & 1 || vector >= 0x18) return false;
        Add(to, "{ // %u\n", at);
        if (vector || scalar)
        {
            Add(to, "precise vec4 a = %s, b = %s, c_ = %s;\n", Source(w, 0).c_str(), Source(w, 1).c_str(), Source(w, 2).c_str());
        }
        const char* v = nullptr;
        std::string made;
        switch (vector)
        {
        case 0x00: break;
        case 0x01: v = "a"; break;
        case 0x02: v = "a * b"; break;
        case 0x03: v = "a + c_"; break;
        case 0x04: v = "a * b + c_"; break;
        case 0x05: v = "vec4(a.x * b.x + a.y * b.y + a.z * b.z)"; break;
        case 0x06: v = "vec4(a.x * b.x + a.y * b.y + a.z * b.z + b.w)"; break;
        case 0x07: v = "vec4(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w)"; break;
        case 0x08: v = "vec4(1.0, a.y * b.y, a.z, b.w)"; break;
        case 0x09: v = "mix(mix(b, a, lessThan(a, b)), vec4(kNan), NoNumber(a, b))"; break;
        case 0x0A: v = "mix(mix(b, a, greaterThan(a, b)), vec4(kNan), NoNumber(a, b))"; break;
        case 0x0B: case 0x0C: made = CornerCompare(vector - 0x0B); break;
        case 0x0D: case 0x0F: v = "floor(a)"; break;
        case 0x0E: v = "a - floor(a)"; break;
        case 0x16: v = "mix(a, vec4(greaterThan(a, vec4(0.0))) - vec4(lessThan(a, vec4(0.0))), equal(a, a))"; break;
        case 0x17: v = "floor(a + 0.5)"; break;
        default: made = CornerCompare(vector - 0x10 + 2); break;
        }
        if (vector) Add(to, "precise vec4 v = %s;\n", v ? v : made.c_str());
        const char* s = nullptr;
        switch (scalar)
        {
        case 0x00: case 0x09: case 0x0B: case 0x0C: case 0x11: break;
        case 0x01: s = "c_"; break;
        case 0x02: s = "vec4(1.0 / c_.x)"; break;
        case 0x03: s = "vec4(Near(1.0 / c_.x))"; break;
        case 0x04: s = "vec4(Root(c_.x))"; break;
        case 0x05: s = "vec4(exp2(floor(c_.x)), c_.x - floor(c_.x), exp2(c_.x), 1.0)"; break;
        case 0x06: s = "Split(abs(c_.x))"; break;
        case 0x07: s = "Light(c_.x, c_.y, c_.w)"; break;
        case 0x0D: s = "vec4(Log2(c_.x))"; break;
        case 0x0E: s = "vec4(exp2(c_.x))"; break;
        case 0x0F: s = "vec4(sin(c_.x))"; break;
        case 0x10: s = "vec4(cos(c_.x))"; break;
        default: return false;
        }
        if (s) Add(to, "precise vec4 s = %s;\n", s);

        const uint32_t which = w[0] >> 25 & 1;
        if (w[0] >> 13 & 1 || (IsJump(scalar) && scalar != 0x11)) Add(to, "bvec4 p = %s;\n", Condition(w).c_str());
        const uint32_t target = Part(Part(w[2], 0, 6) << 11 | w[3] >> 21, 8, 9), third = Part(w[2], 0, 6) << 11 | w[3] >> 21;
        if (IsJump(scalar)) Add(to, "uint next = %uu;\n", w[3] & 1 ? kEnd : at + 1);
        // (the last instruction ends the program, wherever it jumps)
        const bool last = w[3] & 1;
        if (scalar == 0x09 && !last) Add(to, "if (any(p)) next = %uu;\n", target);
        if (scalar == 0x0B) Add(to, last ? "" : "if (any(p)) { if (depth == 8) { bad = true; at = %uu; break; } back[depth++] = next; next = %uu; }\n", kEnd, target);
        if (scalar == 0x0C) Add(to, "if (any(p)) { if (depth == 0) { at = %uu; break; } %s }\n", kEnd, last ? "" : "next = back[--depth];");
        if (scalar == 0x11 && !last) Add(to, "if ((booleans >> %u & 1u) == %uu) next = %uu;\n", Part(third, 2, 5), Part(third, 7, 1), target);

        const bool conditional = w[0] >> 13 & 1, to_condition = w[0] >> 29 & 1, saturate = w[0] >> 26 & 1, vector_out = w[0] >> 30 & 1;
        const uint32_t output = Part(w[3], 2, 5), vector_mask = Part(w[3], 13, 4), scalar_mask = Part(w[3], 17, 4);
        const auto write = [&](const std::string& where, const std::string& from, uint32_t mask) {
            std::string parts;
            for (int k = 0; k < 4; k++)
                if (mask >> (3 - k) & 1) parts += kPart[k];
            if (parts.empty()) return;
            if (!conditional) Add(to, "%s.%s = %s.%s;\n", where.c_str(), parts.c_str(), from.c_str(), parts.c_str());
            else
                for (char part : parts) Add(to, "if (p.%c) %s.%c = %s.%c;\n", part, where.c_str(), part, from.c_str(), part);
        };
        if (vector)
        {
            const uint32_t reg = Part(w[0], 15, 6);
            if (saturate) Add(to, "precise vec4 vh = Held(v);\n");
            const std::string from = saturate ? "vh" : "v";
            if (vector == 0x0D || vector == 0x17) write(Say("a%u", reg & 1), "Address(v)", vector_mask);
            else if (reg != 63) write(Say("r[%u]", reg), from, vector_mask);
            if (vector_out && output < 16) write(Say("o%u", output), from, vector_mask);
            if (to_condition) write(Say("cc%u", which), from, vector_mask);
        }
        if (s)
        {
            const uint32_t reg = Part(w[3], 7, 6);
            if (saturate) Add(to, "precise vec4 sh = Held(s);\n");
            const std::string from = saturate ? "sh" : "s";
            if (reg != 63) write(Say("r[%u]", reg), from, scalar_mask);
            if (!vector_out && output < 16) write(Say("o%u", output), from, scalar_mask);
            if (to_condition) write(Say("cc%u", which), from, scalar_mask);
        }
        if (IsJump(scalar)) Add(to, "at = next;\n");
        Add(to, "}\n");
        return true;
    }
};
} // namespace

bool VertexText(const VertexUnit& unit, uint32_t planes, bool cut_depth, Points points, std::string& to)
{
    to = "#version 450\nlayout(std140, set = 0, binding = 0) uniform Block { vec4 c[512]; vec4 stretch, move; float near, far; uint booleans; float point_size; };\n";
    for (int k = 0; k < 16; k++) Add(to, "layout(location = %d) in vec4 v%d;\n", k, k);
    for (int k = 1; k < 16; k++) Add(to, "layout(location = %d) out vec4 p%d;\n", k - 1, k);
    int cuts = cut_depth ? 2 : 0;
    for (int n = 0; n < 6; n++) cuts += (planes >> 4 * n & 3) != 0;
    to += "out gl_PerVertex { precise vec4 gl_Position;";
    if (points != Points::None) to += " float gl_PointSize;";
    if (cuts) Add(to, " float gl_ClipDistance[%d];", cuts);
    to += " };\n";
    to += kBoth;
    to += R"(precise vec4 r[64], o0, o1, o2, o3, o4, o5, o6, o7, o8, o9, o10, o11, o12, o13, o14, o15;
vec4 cc0, cc1;
ivec4 a0, a1;
bvec4 NoNumber(vec4 a, vec4 b) { return greaterThan(max(floatBitsToUint(a) & 0x7FFFFFFFu, floatBitsToUint(b) & 0x7FFFFFFFu), uvec4(0x7F800000u)); }
vec4 Picked(int n) { return n >= 0 && n < 512 ? c[n] : vec4(0.0); }
ivec4 Address(vec4 v) { return ivec4(mix(vec4(0.0), clamp(v, -1e6, 1e6), equal(v, v))); }
float Near(float v) { float whole = clamp(abs(v), uintBitsToFloat(0x1F800000u), uintBitsToFloat(0x5F7FFFFFu)); return (floatBitsToUint(v) >> 31) != 0u ? -whole : whole; }
vec4 Split(float v)
{
    if (!(v > 0.0 && v < kInfinity)) return vec4(Log2(v), v == v ? 1.0 : v, Log2(v), 1.0);
    int e;
    float rest = 2.0 * frexp(v, e);
    return vec4(float(e - 1), rest, log2(v), 1.0);
}
void main()
{
for (int k = 0; k < 64; k++) r[k] = vec4(0.0);
cc0 = cc1 = vec4(0.0), a0 = a1 = ivec4(0);
bool bad = false;
)";
    for (int k = 0; k < 16; k++) Add(to, "o%d = vec4(0.0, 0.0, 0.0, 1.0);\n", k);

    // which instructions can be reached, and where something may jump to
    VertexWriter writer{ unit, to };
    std::vector<uint8_t> seen(512), target(512);
    std::vector<uint32_t> open{ unit.start };
    if (unit.start >= 512) return false;
    target[unit.start] = 1;
    while (!open.empty())
    {
        uint32_t at = open.back();
        open.pop_back();
        for (; !seen[at];)
        {
            seen[at] = 1;
            const auto& w = unit.code[at];
            const uint32_t scalar = Part(w[1], 27, 5);
            const bool last = w[3] & 1;
            if (VertexWriter::IsJump(scalar))
            {
                writer.jumps = true;
                if (scalar != 0x0C && !last)
                {
                    const uint32_t there = Part(Part(w[2], 0, 6) << 11 | w[3] >> 21, 8, 9);
                    target[there] = 1;
                    open.push_back(there);
                }
                if (!last && at + 1 < 512) target[at + 1] = 1;
                if ((scalar == 0x09 || scalar == 0x0C) && Part(w[0], 10, 3) == 7) break; // always goes elsewhere
            }
            if (last) break;
            if (++at >= 512) return false; // runs out of its memory
        }
    }
    if (!writer.jumps)
    {
        for (uint32_t at = unit.start;; at++)
        {
            if (!writer.One(at)) return false;
            if (unit.code[at][3] & 1) break;
        }
    }
    else
    {
        // GLSL knows no jumps: every stretch without one is a case, and a loop goes to the next until the end is reached
        Add(to, "uint at = %uu, back[8];\nint depth = 0, steps = 0;\nwhile (at != 512u && steps < 65536)\nswitch (at)\n{\n", unit.start);
        for (uint32_t begin = 0; begin < 512; begin++)
        {
            if (!target[begin] || !seen[begin]) continue;
            Add(to, "case %uu:\n{\n", begin);
            uint32_t at = begin;
            for (;; at++)
            {
                if (at != begin && target[at])
                {
                    Add(to, "at = %uu;\n", at); // the next stretch begins
                    break;
                }
                if (!writer.One(at)) return false;
                if (VertexWriter::IsJump(Part(unit.code[at][1], 27, 5))) break; // (it has said where to go on)
                if (unit.code[at][3] & 1)
                {
                    to += "at = 512u;\n";
                    break;
                }
            }
            Add(to, "steps += %u;\nbreak;\n}\n", at - begin + 1);
        }
        to += "default: at = 512u; bad = true; break;\n}\nif (steps >= 65536) bad = true;\n";
    }
    for (int k = 1; k < 16; k++) Add(to, "p%d = o%d;\n", k, k);
    int cut = 0;
    for (int n = 0; n < 6; n++)
        if (const uint32_t how = planes >> 4 * n & 3) Add(to, "gl_ClipDistance[%d] = %so%d.%c;\n", cut++, how == 2 ? "" : "-", n < 3 ? 5 : 6, kPart[1 + n % 3]);
    to += "precise vec4 place = vec4(o0.xyz * stretch.xyz + o0.w * move.xyz, o0.w);\n";
    if (cut_depth) Add(to, "gl_ClipDistance[%d] = o0.z * stretch.w + o0.w * (move.w - near);\ngl_ClipDistance[%d] = o0.w * (far - move.w) - o0.z * stretch.w;\n", cut, cut + 1);
    if (points != Points::None) Add(to, "gl_PointSize = %s;\n", points == Points::OneSize ? "point_size" : "o6.x >= 1.0 ? min(o6.x, 8192.0) : 1.0");
    to += "gl_Position = bad ? vec4(kNan) : place;\n}\n"; // (a triangle with such a corner isn't drawn)
    return true;
}

// ---------------------------------------------------------------- pixel programs
namespace
{
constexpr uint32_t kKill = 0x12, kTexture = 0x17, kTextureProjected = 0x18, kTextureSlopes = 0x19, kTextureLevel = 0x2F, kTextureBias = 0x31;
bool ReadsTexture(uint32_t op) { return (op >= kTexture && op <= kTextureSlopes) || op == kTextureLevel || op == kTextureBias; }

struct PixelWriter
{
    const CardDrawing& c;
    const PixelProgram& program;
    PixelText& out;
    std::string& to = out.text;
    // A register holds four numbers, or eight half as precise. Most programs use each in one way: then it is four floats, or
    // twice four. Only those used in both are kept as bits.
    uint32_t full[2] = {}, half[2] = {}; // a bit per register
    uint32_t written = 0;                // instructions, so that programs that jump about cleverly don't grow without end
    static constexpr uint64_t kEndless = 1ull << 48; // counted no further: loops in each other would come round to a small number
    int loops = 0;
    bool together = true; // all four neighbours are here: the card may compare them

    void Uses(uint32_t index, bool is_half)
    {
        const uint32_t n = is_half ? index / 2 : index;
        (is_half ? half : full)[n / 32] |= 1u << n % 32;
    }
    bool Full(uint32_t n) const { return full[n / 32] >> n % 32 & 1; }
    bool Half(uint32_t n) const { return half[n / 32] >> n % 32 & 1; }
    std::string Register(uint32_t index, bool is_half) const
    {
        const uint32_t n = is_half ? index / 2 : index;
        if (Full(n) && Half(n)) return is_half ? Say("FromHalves(b%u.%s)", n, index & 1 ? "zw" : "xy") : Say("uintBitsToFloat(b%u)", n);
        return is_half ? Say("h%u", index) : Say("r%u", index);
    }
    std::string Source(const PixelInstruction& i, int n)
    {
        const PixelSource& s = i.source[n];
        std::string v;
        switch (s.kind)
        {
        case PixelSource::Register: v = Register(s.index, s.half); break;
        case PixelSource::Constant: v = Say("k[%u]", uint32_t(out.constants.size() - 1)); break;
        case PixelSource::Input:
            v = i.input < 15 ? Say("in%u", i.input) : "vec4(0.0)";
            if (i.no_perspective) v = "(" + v + " * gl_FragCoord.w)";
            break;
        default: return "vec4(0.0)";
        }
        v += Swizzle(s.swizzle);
        if (s.absolute) v = "abs(" + v + ")";
        return s.negative ? "-" + v : v;
    }
    std::string Condition(const PixelInstruction& i) const { return Test(i.condition, "cc" + Swizzle(i.condition_swizzle)); }

    bool Texture(const PixelInstruction& i)
    {
        const uint32_t n = i.unit;
        Add(to, "vec4 at = %s;\n", Source(i, 0).c_str());
        if (i.op == kTextureProjected) to += "at.xyz /= at.w;\n";
        Add(to, "vec2 uv = at.xy * scale[%u].xy;\n", n);
        // Ways to leave the picture that Vulkan hasn't got (5 to 8): the place is held or mirrored before the card sees it, and how much
        // the texture is shrunk comes from where it was
        const uint32_t (&wrap)[2] = c.texture[n].wrap;
        const bool held = c.texture[n].there && (wrap[0] >= 5 || wrap[1] >= 5);
        if (held)
        {
            to += "vec2 was = uv;\n";
            for (int k = 0; k < 2; k++)
            {
                const char part = kPart[k];
                if (wrap[k] == 5) Add(to, "uv.%c = clamp(uv.%c, 0.0, most[%u].%c);\n", part, part, n, part);
                if (wrap[k] == 6) Add(to, "uv.%c = abs(uv.%c);\n", part, part);
                if (wrap[k] == 7) Add(to, "uv.%c = max(abs(uv.%c), most[%u].%c);\n", part, part, n, kPart[k + 2]);
                if (wrap[k] == 8) Add(to, "uv.%c = clamp(abs(uv.%c), most[%u].%c, most[%u].%c);\n", part, part, n, kPart[k + 2], n, part);
            }
        }
        std::string how;
        if (i.op == kTextureLevel) how = Say("textureLod(t%u, uv, at.w)", n);
        else if (i.op == kTextureSlopes) how = Say("textureGrad(t%u, uv, (%s).xy * scale[%u].xy, (%s).xy * scale[%u].xy)", n, Source(i, 1).c_str(), n, Source(i, 2).c_str(), n);
        else if (together && !held) how = i.op == kTextureBias ? Say("texture(t%u, uv, at.w)", n) : Say("texture(t%u, uv)", n);
        else how = Say(held ? "textureGrad(t%u, uv, dFdx(was)%s, dFdy(was)%s)" : "textureGrad(t%u, uv, dFdx(uv)%s, dFdy(uv)%s)", n, i.op == kTextureBias ? " * exp2(at.w)" : "", i.op == kTextureBias ? " * exp2(at.w)" : "");
        Add(to, "vec4 v = Mapped(%s, %u);\n", how.c_str(), n);
        if (i.twice_minus_one) to += "v = 2.0 * v - 1.0;\n";
        return true;
    }
    bool Calculate(const PixelInstruction& i)
    {
        const char* v = nullptr;
        std::string made;
        switch (i.op)
        {
        case 0x01: v = "a"; break;
        case 0x02: v = "a * b"; break;
        case 0x03: v = "a + b"; break;
        case 0x04: v = "a * b + c"; break;
        case 0x05: v = "vec4(dot(a.xyz, b.xyz))"; break;
        case 0x06: v = "vec4(dot(a, b))"; break;
        case 0x07: v = "vec4(1.0, a.y * b.y, a.z, b.w)"; break;
        case 0x08: v = "mix(b, a, lessThan(a, b))"; break;
        case 0x09: v = "mix(b, a, greaterThan(a, b))"; break;
        case 0x0A: made = Compare(0, "a", "b"); break;
        case 0x0B: made = Compare(1, "a", "b"); break;
        case 0x0C: made = Compare(5, "a", "b"); break;
        case 0x0D: made = Compare(4, "a", "b"); break;
        case 0x0E: made = Compare(6, "a", "b"); break;
        case 0x0F: made = Compare(2, "a", "b"); break;
        case 0x10: v = "a - floor(a)"; break;
        case 0x11: v = "floor(a)"; break;
        case 0x15: v = "dFdxFine(a)"; break;
        case 0x16: v = "dFdyFine(a)"; break;
        case 0x1A: v = "vec4(1.0 / a.x)"; break;
        case 0x1B: v = "vec4(Root(a.x))"; break;
        case 0x1C: v = "vec4(exp2(a.x))"; break;
        case 0x1D: v = "vec4(Log2(a.x))"; break;
        case 0x1E: v = "Light(a.x, a.y, a.w)"; break;
        case 0x1F: v = "a * b + (1.0 - a) * c"; break;
        case 0x20: v = "vec4(1.0)"; break;
        case 0x21: v = "vec4(0.0)"; break;
        case 0x22: v = "vec4(cos(a.x))"; break;
        case 0x23: v = "vec4(sin(a.x))"; break;
        case 0x24: v = "vec4(uintBitsToFloat(packHalf2x16(AsHalf(a).xy)))"; break;
        case 0x25: v = "unpackHalf2x16(floatBitsToUint(a.x)).xyxy"; break;
        case 0x26: v = "vec4(Power(a.x, b.x))"; break;
        case 0x27: v = "vec4(uintBitsToFloat(packUnorm4x8(Held(a))))"; break;
        case 0x28: v = "unpackUnorm4x8(floatBitsToUint(a.x))"; break;
        case 0x2E: v = "vec4(dot(a.xy, b.xy) + c.x)"; break;
        case 0x38: v = "vec4(dot(a.xy, b.xy))"; break;
        case 0x39: v = "vec4(a.xyz * Root(dot(a.xyz, a.xyz)), a.w)"; break;
        case 0x3A: v = "a / b.x"; break;
        case 0x3B: v = "a * Root(b.x)"; break;
        default: return false;
        }
        Add(to, "vec4 a = %s, b = %s, c = %s;\n", Source(i, 0).c_str(), Source(i, 1).c_str(), Source(i, 2).c_str());
        Add(to, "vec4 v = %s;\n", v ? v : made.c_str());
        return true;
    }
    void Write(const PixelInstruction& i)
    {
        static const char* const kScales[8] = { "1", "2", "4", "8", "1", "0.5", "0.25", "0.125" };
        if (i.scale) Add(to, "v *= float(%s);\n", kScales[i.scale]);
        if (i.saturate) to += "v = Held(v);\n";
        if (i.precision == 1) to += "v = AsHalf(v);\n";
        else if (i.precision == 2) to += "v = mix(vec4(0.0), floor(clamp(v, -2.0, 2047.0 / 1024.0) * 1024.0 + 0.5) / 1024.0, equal(v, v));\n";
        const bool conditional = i.condition != 7;
        if (conditional) Add(to, "bvec4 p = %s;\n", Condition(i).c_str());
        std::string parts;
        for (int k = 0; k < 4; k++)
            if (i.mask >> k & 1) parts += kPart[k];
        if (parts.empty()) return;
        const auto write = [&](const std::string& where, const std::string& from) {
            if (!conditional) Add(to, "%s.%s = %s.%s;\n", where.c_str(), parts.c_str(), from.c_str(), parts.c_str());
            else
                for (char part : parts) Add(to, "if (p.%c) %s.%c = %s.%c;\n", part, where.c_str(), part, from.c_str(), part);
        };
        if (i.sets_condition) write("cc", "v");
        if (i.no_register) return;
        const uint32_t n = i.half ? i.register_ / 2 : i.register_;
        if (!(Full(n) && Half(n))) return write(i.half ? Say("h%u", i.register_) : Say("r%u", i.register_), i.half ? "AsHalf(v)" : "v");
        if (!i.half) return write(Say("b%u", n), "floatBitsToUint(v)");
        to += "v = AsHalf(v);\n"; // (what is packed fits exactly then, however the card rounds)
        for (int k = 0; k < 4; k++)
        {
            if (!(i.mask >> k & 1)) continue;
            if (conditional) Add(to, "if (p.%c) ", kPart[k]);
            const char word = kPart[(i.register_ & 1) * 2 + k / 2], part = kPart[k];
            if (k & 1) Add(to, "b%u.%c = (b%u.%c & 0xFFFFu) | packHalf2x16(vec2(v.%c, 0.0)) << 16;\n", n, word, n, word, part);
            else Add(to, "b%u.%c = (b%u.%c & 0xFFFF0000u) | packHalf2x16(vec2(v.%c, 0.0));\n", n, word, n, word, part);
        }
    }
    size_t Find(uint32_t place, size_t from) const
    {
        const auto p = std::lower_bound(program.code.begin() + ptrdiff_t(from), program.code.end(), place, [](const PixelInstruction& i, uint32_t at) { return i.place < at; });
        return size_t(p - program.code.begin());
    }
    bool Block(size_t at, size_t stop, int depth, uint64_t& work)
    {
        if (depth > 64) return false;
        while (at < stop)
        {
            const PixelInstruction& i = program.code[at];
            if (++written > 20000) return false;
            work++;
            if (i.flow)
            {
                const size_t after = Find(i.after, at + 1);
                const std::string yes = i.condition == 7 ? "true" : "any(" + Condition(i) + ")";
                const bool before = together;
                switch (i.op)
                {
                case 0:
                    Add(to, "if (%s) %s;\n", yes.c_str(), loops ? "break" : "return");
                    if (i.condition != 7) together = false;
                    at++;
                    break;
                case 2:
                {
                    const size_t otherwise = std::min(Find(i.otherwise, at + 1), after);
                    if (i.condition != 7) together = false;
                    Add(to, "if (%s)\n{\n", yes.c_str());
                    if (!Block(at + 1, otherwise, depth + 1, work)) return false;
                    to += "}\n";
                    if (otherwise < after)
                    {
                        to += "else\n{\n";
                        if (!Block(otherwise, after, depth + 1, work)) return false;
                        to += "}\n";
                    }
                    // (behind it all four go on together again, unless one of them has left a loop or the program inside)
                    if (before && !loops && !Leaves(at + 1, after)) together = true;
                    at = after;
                    break;
                }
                case 3:
                case 4:
                {
                    uint64_t once = 1;
                    if (i.condition != 7 || Leaves(at + 1, after)) together = false;
                    Add(to, "if (%s)\nfor (int n%d = 0; n%d < %u; n%d++)\n{\n", yes.c_str(), depth, depth, i.count, depth);
                    loops++;
                    if (!Block(at + 1, after, depth + 1, once)) return false;
                    loops--;
                    to += "}\n";
                    work = std::min(work + once * i.count, kEndless);
                    if (before && !loops) together = true;
                    at = after;
                    break;
                }
                default: return false;
                }
                continue;
            }
            at++;
            const bool constant = std::any_of(std::begin(i.source), std::end(i.source), [](const PixelSource& s) { return s.kind == PixelSource::Constant; });
            if (constant) out.constants.push_back(i.constant);
            if (i.op == 0 || i.op == 0x3D || i.op == 0x3E) continue;
            if (i.op == kKill)
            {
                Add(to, "if (%s) killed = true;\n", i.condition == 7 ? "true" : ("any(" + Condition(i) + ")").c_str());
                continue;
            }
            to += "{\n";
            if (ReadsTexture(i.op) ? !Texture(i) : !Calculate(i)) return false;
            Write(i);
            to += "}\n";
        }
        return true;
    }
    bool Leaves(size_t from, size_t to_) const // is there a "leave the loop" in between
    {
        return std::any_of(program.code.begin() + ptrdiff_t(from), program.code.begin() + ptrdiff_t(std::max(from, to_)), [](const PixelInstruction& i) { return i.flow && i.op == 0; });
    }
};
} // namespace

bool Translate(const CardDrawing& c, PixelText& out)
{
    out = {};
    const PixelProgram& program = *c.pixel;
    std::string body;
    PixelWriter w{ c, program, out };
    for (const PixelInstruction& i : program.code)
    {
        if (i.flow) continue;
        if (!i.no_register && i.op != kKill) w.Uses(i.register_, i.half);
        for (const PixelSource& s : i.source)
            if (s.kind == PixelSource::Register) w.Uses(s.index, s.half);
    }
    const auto result = [&](uint32_t which) { return which == 0 ? 0u : c.half_result ? 2 * (which + 1) : which + 1; }; // the first in register 0, the others in 2, 3 and 4
    w.Uses(0, c.half_result);
    for (int t = 0; t < c.colours; t++) w.Uses(result(c.colour[t].index), c.half_result);
    if (c.own_depth) w.Uses(1, false);
    if (!w.Block(0, program.code.size(), 0, out.work)) return false;
    body.swap(out.text);

    std::string& to = out.text;
    to = "#version 450\nlayout(std140, set = 0, binding = 1) uniform Block { vec4 scale[16]; vec4 most[16]; uvec4 remap[4]; uvec4 alpha;";
    if (!out.constants.empty()) Add(to, " vec4 k[%zu];", out.constants.size());
    to += " };\n";
    for (uint32_t n = 0; n < 16; n++)
        if (program.units >> n & 1) Add(to, "layout(set = 0, binding = %u) uniform sampler2D t%u;\n", n + 2, n);
    const auto from = [](uint32_t i) { return i <= 2 ? i : i == 3 ? 5 : i == 13 ? 6 : i + 3; }; // which of the vertex program's outputs
    for (uint32_t i = 1; i < 14; i++)
    {
        if (!(program.inputs >> i & 1)) continue;
        const char* const flat = i <= 2 && c.flat ? "flat " : "";
        Add(to, "layout(location = %u) %sin vec4 p%u;\n", from(i) - 1, flat, from(i));
        if (i <= 2 && c.two_sides) Add(to, "layout(location = %u) %sin vec4 p%u;\n", i + 1, flat, i + 2);
    }
    for (int t = 0; t < c.colours; t++) Add(to, "layout(location = %d) out vec4 out%d;\n", t, t);
    to += kBoth;
    to += R"(vec4 FromHalves(uvec2 b) { return vec4(unpackHalf2x16(b.x), unpackHalf2x16(b.y)); }
// To the nearest number half precision has, ties to even. By hand: NVIDIA's driver takes "pack, then unpack" for doing nothing
vec4 AsHalf(vec4 v)
{
    uvec4 b = floatBitsToUint(v), m = b & 0x7FFFFFFFu;
    uvec4 usual = (m + 0xFFFu + (m >> 13 & 1u)) & ~0x1FFFu;
    uvec4 small = floatBitsToUint(roundEven(uintBitsToFloat(m) * 16777216.0) / 16777216.0);
    uvec4 r = mix(usual, small, lessThan(m, uvec4(0x38800000u)));
    r = mix(r, uvec4(0x7F800000u), greaterThanEqual(m, uvec4(0x477FF000u)));
    r = mix(r, m, greaterThan(m, uvec4(0x7F800000u)));
    return uintBitsToFloat(r | (b & 0x80000000u));
}
vec4 Mapped(vec4 v, int n)
{
    uint m = remap[n >> 2][n & 3];
    float from[4] = { v.w, v.x, v.y, v.z };
    vec4 to;
    for (int k = 0; k < 4; k++)
    {
        uint kind = m >> (14 - 2 * k) & 3u;
        to[k == 3 ? 3 : 2 - k] = kind == 0u ? 0.0 : kind == 1u ? 1.0 : from[m >> (6 - 2 * k) & 3u];
    }
    return to;
}
vec4 cc = vec4(0.0);
bool killed = false;
)";
    for (uint32_t n = 0; n < 64; n++)
    {
        if (w.Full(n) && w.Half(n)) Add(to, "uvec4 b%u = uvec4(0u);\n", n);
        else if (w.Full(n)) Add(to, "vec4 r%u = vec4(0.0);\n", n);
        else if (w.Half(n)) Add(to, "vec4 h%u = vec4(0.0), h%u = vec4(0.0);\n", 2 * n, 2 * n + 1);
    }
    std::string inputs;
    for (uint32_t i = 0; i < 15; i++)
    {
        if (!(program.inputs >> i & 1)) continue;
        Add(to, "vec4 in%u;\n", i);
        if (i == 0) inputs += "in0 = gl_FragCoord;\n";
        else if (i == 14) inputs += "in14 = vec4(gl_FrontFacing ? 1.0 : -1.0);\n";
        else if (c.sprites >> i & 1) Add(inputs, "in%u = vec4(gl_PointCoord, 0.0, 1.0);\n", i);
        else if (i <= 2) Add(inputs, c.two_sides ? "in%u = Held(gl_FrontFacing ? p%u : p%u);\n" : "in%u = Held(p%u);\n", i, i, i + 2);
        else Add(inputs, "in%u = p%u;\n", i, from(i));
    }
    to += "void Run()\n{\n" + body + "}\nvoid main()\n{\n" + inputs + "Run();\nif (killed) discard;\n";
    const auto colour = [&](uint32_t which) { return w.Register(result(which), c.half_result); };
    Add(to, "uint solid = uint(floor(Held(%s.w) * 255.0 + 0.5));\nif ((alpha.x >> (solid < alpha.y ? 0 : solid == alpha.y ? 1 : 2) & 1u) == 0u) discard;\n", colour(0).c_str());
    for (int t = 0; t < c.colours; t++) Add(to, "out%d = Held(%s);\n", t, colour(c.colour[t].index).c_str());
    if (c.own_depth) Add(to, "gl_FragDepth = Held(%s.z);\n", w.Register(1, false).c_str());
    to += "}\n";
    return true;
}
} // namespace ps3::rsx::card
