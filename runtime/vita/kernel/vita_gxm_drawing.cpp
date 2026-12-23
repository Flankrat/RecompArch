// SPDX-License-Identifier: GPL-3.0-or-later
// The console's graphics library, second part: what a program says about its shaders, surfaces and textures, how it wants things drawn, and
// the draws themselves, which are written down in their scene for the renderer (VitaGraphics::draw).
// Names, numbers and structures: VitaSDK's public headers. How a finished shader file (GXP) is laid out, that uniforms go into it by whole words,
// and that equal programs are made only once is what Vita3K found out (gxm/include/gxm/types.h, modules/SceGxm/SceGxm.cpp, 187b09e,
// GPL-2.0-or-later); the code is ours.
//
// Assumed: the shader patcher's own memory and the program's functions for it aren't used, nothing is patched. A color surface's words are ours
// but for the texture at its end; a program that looks into one instead of asking sees other numbers than on the console.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#include "vita_gxm.h"
#include "vita_system.h"

namespace vita
{
const VitaGraphics::Program* VitaGraphics::FindProgram(uint32_t handle) const
{
    for (const auto& [at, p] : patchers)
        if (const auto it = p.programs.find(handle); it != p.programs.end()) return &it->second;
    return nullptr;
}

namespace
{
using K = VitaKernel;
using C = VitaCpu;
using G = VitaGraphics;

enum : uint32_t { kOff = 0x805B0000, kNoMemory = 0x805B0002, kValue = 0x805B0003, kPointer = 0x805B0004, kAlignment = 0x805B0005, kNoScene = 0x805B0006, kNoProgram = 0x805B0008, kReserve = 0x805B000B };

G& Of(K& k) { return *k.Sys().graphics; }
uint32_t Arg(K& k, const C& c, int n) { return n < 4 ? c.r[n] : k.memory.Read<uint32_t>(c.r[13] + 4 * (uint32_t)(n - 4)); }
uint32_t Word(K& k, uint32_t at) { return k.memory.Read<uint32_t>(at); }
float Float(const C& c, int n) { return std::bit_cast<float>(c.s[n]); }         // floats come in the floating-point registers, counted by themselves

// ---- shaders: what a GXP file says about itself ----
// Its words: 0 "GXP", 2 size, 5 flags, 9 number of parameters, 10 where they are (from here), 25 words in the default uniform buffer
bool IsShader(K& k, uint32_t at) { return at && k.memory.Has(at, 156) && Word(k, at) == 0x00505847; }
uint32_t CheckShader(K& k, C& c) { return !c.r[0] ? (uint32_t)kPointer : IsShader(k, c.r[0]) ? 0 : (uint32_t)kNoProgram; }
template <uint32_t Offset, uint32_t Times = 1> uint32_t ShaderWord(K& k, C& c) { return IsShader(k, c.r[0]) ? Word(k, c.r[0] + Offset) * Times : 0; }
template <uint32_t Bit> uint32_t ShaderFlag(K& k, C& c) { return IsShader(k, c.r[0]) ? Word(k, c.r[0] + 20) >> Bit & 1 : 0; }
// A parameter is 16 bytes: where its name is (from here); category, type, components, container (4 bits each), semantic, its number; elements; place
uint32_t ParameterAt(K& k, uint32_t shader, uint32_t n)
{
    if (!IsShader(k, shader) || n >= Word(k, shader + 36)) return 0;
    const uint32_t at = shader + 40 + Word(k, shader + 40) + 16 * n;
    return k.memory.Has(at, 16) ? at : 0;
}
uint32_t Parameter(K& k, C& c) { return ParameterAt(k, c.r[0], c.r[1]); }
uint32_t ParameterByName(K& k, C& c)
{
    const std::string name = k.memory.Text(c.r[1]);
    for (uint32_t n = 0, at; (at = ParameterAt(k, c.r[0], n)) != 0; n++)
        if (k.memory.Text(at + Word(k, at)) == name) return at;
    return 0;
}
uint32_t ParameterBySemantic(K& k, C& c)
{
    for (uint32_t n = 0, at; c.r[1] && (at = ParameterAt(k, c.r[0], n)) != 0; n++)
        if (k.memory.Read<uint8_t>(at + 6) == c.r[1] && k.memory.Read<uint8_t>(at + 7) == c.r[2]) return at;
    return 0;
}
uint32_t ParameterIndex(K& k, C& c)
{
    const uint32_t first = ParameterAt(k, c.r[0], 0);
    return first && c.r[1] >= first ? (c.r[1] - first) / 16 : ~0u;
}
uint32_t ParameterName(K& k, C& c) { return c.r[0] ? c.r[0] + Word(k, c.r[0]) : 0; }
template <uint32_t Byte, uint32_t Shift, uint32_t Mask> uint32_t ParameterBits(K& k, C& c) { return k.memory.Read<uint8_t>(c.r[0] + Byte) >> Shift & Mask; }
template <uint32_t Byte> uint32_t ParameterWord(K& k, C& c) { return Word(k, c.r[0] + Byte); }

uint16_t Half(float f)
{
    // Nearest, ties to even; too large is infinity
    const uint32_t v = std::bit_cast<uint32_t>(f), sign = v >> 16 & 0x8000;
    const float size = std::fabs(f);
    if (f != f) return (uint16_t)(sign | 0x7E00);
    if (size >= 65520.0f) return (uint16_t)(sign | 0x7C00);
    int exponent = size > 0 ? std::max(std::ilogb(size), -14) : -14;
    int mantissa = (int)std::nearbyint(std::ldexp(size, 10 - exponent));
    if (mantissa == 2048) mantissa = 1024, exponent++;
    return (uint16_t)(sign | (mantissa < 1024 ? (uint32_t)mantissa : (uint32_t)(exponent + 15) << 10 | ((uint32_t)mantissa - 1024)));
}
uint32_t SetUniform(K& k, C& c)
{
    // buffer, parameter, first component, how many, floats
    const uint32_t buffer = c.r[0], p = c.r[1], first = c.r[2], count = c.r[3], from = Arg(k, c, 4);
    if (!buffer || !from || !k.memory.Has(p, 16)) return kPointer;
    const uint32_t bits = k.memory.Read<uint16_t>(p + 4), type = bits >> 4 & 15, wide = std::max(bits >> 8 & 15, 1u), many = Word(k, p + 8);
    if ((bits & 15) != 1 || type > 8 || type == 2) return kValue;
    if (count > 0x10000 || (count && !k.memory.Has(from, 4 * count))) return kPointer;
    const uint32_t bytes = type == 0 || type == 3 || type == 4 ? 4 : type >= 7 ? 1 : 2;
    // A single one lies as it is; elements of an array begin at whole words, of floats with more than one component at every second one
    const uint32_t element = many > 1 ? wide == 1 ? 4 : (wide * bytes + (type < 2 ? 7 : 3)) & ~(type < 2 ? 7u : 3u) : 0;
    for (uint32_t i = 0; i < count; i++)
    {
        const uint32_t n = first + i, at = buffer + 4 * Word(k, p + 12) + (element ? n / wide * element + n % wide * bytes : wide == 1 ? n * 4 : n * bytes);
        const float v = k.memory.Read<float>(from + 4 * i);
        const auto whole = [&](double low, double high) { return (int64_t)std::clamp(v != v ? 0.0 : std::trunc((double)v), low, high); };
        bool there = false;
        switch (type)
        {
        case 0: there = k.memory.Write(at, v); break;
        case 1: there = k.memory.Write(at, Half(v)); break;
        case 3: there = k.memory.Write(at, (uint32_t)whole(0, 4294967295.0)); break;
        case 4: there = k.memory.Write(at, (int32_t)whole(-2147483648.0, 2147483647.0)); break;
        case 5: there = k.memory.Write(at, (uint16_t)whole(0, 65535)); break;
        case 6: there = k.memory.Write(at, (int16_t)whole(-32768, 32767)); break;
        case 7: there = k.memory.Write(at, (uint8_t)whole(0, 255)); break;
        default: there = k.memory.Write(at, (int8_t)whole(-128, 127));
        }
        if (!there) return kPointer;
    }
    return 0;
}

// ---- the shader patcher: it makes the programs a context takes ----
G::Patcher* PatcherAt(K& k, uint32_t handle)
{
    const auto it = Of(k).patchers.find(handle);
    return it == Of(k).patchers.end() ? nullptr : &it->second;
}
uint32_t CreatePatcher(K& k, C& c)
{
    G& g = Of(k);
    if (!g.on) return kOff;
    if (!k.memory.Has(c.r[0], 68) || !k.memory.Has(c.r[1], 4)) return kPointer;
    const uint32_t h = g.NewHandle();
    if (!h) return kNoMemory;
    g.patchers[h].userData = Word(k, c.r[0]);
    k.memory.Write(c.r[1], h);
    return 0;
}
uint32_t DestroyPatcher(K& k, C& c)
{
    G& g = Of(k);
    const G::Patcher* p = PatcherAt(k, c.r[0]);
    if (!p) return kPointer;
    for (const auto& [h, program] : p->programs) g.freeHandles[h] = 0;
    for (const auto& [h, code] : p->registered) g.freeHandles[h] = 0;
    g.patchers.erase(c.r[0]);
    g.freeHandles[c.r[0]] = 0;
    return 0;
}
uint32_t SetPatcherData(K& k, C& c)
{
    G::Patcher* p = PatcherAt(k, c.r[0]);
    if (p) p->userData = c.r[1];
    return p ? 0 : (uint32_t)kPointer;
}
uint32_t PatcherData(K& k, C& c)
{
    const G::Patcher* p = PatcherAt(k, c.r[0]);
    return p ? p->userData : 0;
}
uint32_t Register(K& k, C& c)
{
    G& g = Of(k);
    G::Patcher* p = PatcherAt(k, c.r[0]);
    if (!p || !c.r[1] || !k.memory.Has(c.r[2], 4)) return kPointer;
    if (!IsShader(k, c.r[1])) return kValue;
    const uint32_t h = g.NewHandle();
    if (!h) return kNoMemory;
    p->registered[h] = c.r[1];
    k.memory.Write(h, c.r[1]);              // (GetProgramFromId has no patcher to ask)
    k.memory.Write(c.r[2], h);
    return 0;
}
template <bool Force> uint32_t Unregister(K& k, C& c)
{
    G::Patcher* p = PatcherAt(k, c.r[0]);
    const auto it = p ? p->registered.find(c.r[1]) : std::map<uint32_t, uint32_t>::iterator{};
    if (!p || it == p->registered.end()) return kPointer;
    if (!Force && std::any_of(p->programs.begin(), p->programs.end(), [&](const auto& q) { return q.second.code == it->second; })) return 0x805B000C;      // PROGRAM_IN_USE
    Of(k).freeHandles[it->first] = 0;
    p->registered.erase(it);
    return 0;
}
uint32_t ProgramFromId(K& k, C& c)
{
    for (const auto& [h, p] : Of(k).patchers)
        if (const auto it = p.registered.find(c.r[0]); it != p.registered.end()) return it->second;
    return 0;
}
uint32_t Make(K& k, G::Patcher& patcher, G::Program&& made, uint32_t to)
{
    if (!k.memory.Has(to, 4)) return kPointer;
    for (auto& [h, p] : patcher.programs)
        if (p.Same(made)) return p.uses++, k.memory.Write(to, h), 0;
    const uint32_t h = Of(k).NewHandle();
    if (!h) return kNoMemory;
    patcher.programs[h] = std::move(made);
    k.memory.Write(to, h);
    return 0;
}
uint32_t MakeVertex(K& k, C& c)
{
    // patcher, id, attributes, how many, streams, how many, where to
    G::Patcher* p = PatcherAt(k, c.r[0]);
    const uint32_t count = c.r[3], streams = Arg(k, c, 4), streamCount = Arg(k, c, 5);
    if (!p || !p->registered.count(c.r[1])) return kPointer;
    if (count > 16 || streamCount > 16) return kValue;
    if ((count && !k.memory.Has(c.r[2], 8 * count)) || (streamCount && !k.memory.Has(streams, 4 * streamCount))) return kPointer;
    G::Program made;
    made.code = p->registered[c.r[1]];
    if (Word(k, made.code + 20) & 1) return kValue;
    for (uint32_t i = 0; i < 2 * count; i++) made.attributes.push_back(Word(k, c.r[2] + 4 * i));
    for (uint32_t i = 0; i < streamCount; i++) made.streams.push_back(Word(k, streams + 4 * i));
    for (uint32_t i = 0; i < count; i++)
        if ((made.attributes[2 * i] & 0xFFFF) >= streamCount || (made.attributes[2 * i + 1] & 0xFF) > 10 || !(made.attributes[2 * i + 1] >> 8 & 0xFF) || (made.attributes[2 * i + 1] >> 8 & 0xFF) > 4) return kValue;
    return Make(k, *p, std::move(made), Arg(k, c, 6));
}
uint32_t MakeFragment(K& k, C& c)
{
    // patcher, id, output format, multisampling, blending, vertex shader, where to
    G::Patcher* p = PatcherAt(k, c.r[0]);
    const uint32_t blend = Arg(k, c, 4);
    if (!p || !p->registered.count(c.r[1])) return kPointer;
    if (c.r[2] > 8 || c.r[3] > 2) return kValue;
    if (blend && !k.memory.Has(blend, 4)) return kPointer;
    G::Program made;
    made.fragment = true;
    made.code = p->registered[c.r[1]];
    if (!(Word(k, made.code + 20) & 1)) return kValue;
    made.output = c.r[2];
    made.samples = c.r[3];
    made.blends = blend != 0;
    made.blend = blend ? Word(k, blend) : 0;
    made.vertexCode = Arg(k, c, 5);
    return Make(k, *p, std::move(made), Arg(k, c, 6));
}
uint32_t MakeMask(K& k, C& c)
{
    G::Patcher* p = PatcherAt(k, c.r[0]);
    G::Program made;
    made.fragment = made.maskOnly = true;
    return p ? Make(k, *p, std::move(made), c.r[1]) : (uint32_t)kPointer;
}
G::Program* ProgramOf(K& k, const C& c, bool fragment)
{
    G::Patcher* p = PatcherAt(k, c.r[0]);
    const auto it = p ? p->programs.find(c.r[1]) : std::map<uint32_t, G::Program>::iterator{};
    return p && it != p->programs.end() && it->second.fragment == fragment ? &it->second : nullptr;
}
template <bool Fragment> uint32_t AddUse(K& k, C& c)
{
    G::Program* p = ProgramOf(k, c, Fragment);
    if (p) p->uses++;
    return p ? 0 : (uint32_t)kPointer;
}
template <bool Fragment> uint32_t Uses(K& k, C& c)
{
    const G::Program* p = ProgramOf(k, c, Fragment);
    return p && k.memory.Write(c.r[2], p->uses) ? 0 : (uint32_t)kPointer;
}
template <bool Fragment> uint32_t Release(K& k, C& c)
{
    G::Program* p = ProgramOf(k, c, Fragment);
    if (!p) return kPointer;
    if (--p->uses) return 0;
    PatcherAt(k, c.r[0])->programs.erase(c.r[1]);
    Of(k).freeHandles[c.r[1]] = 0;
    return 0;
}
uint32_t CodeOf(K& k, C& c)
{
    const G::Program* p = Of(k).FindProgram(c.r[0]);
    return p ? p->code : 0;
}
uint32_t Nothing(K&, C&) { return 0; }

// ---- textures: four words that the program may also write itself. Their bits are in VitaSDK's SceGxmTexture ----
template <uint32_t Type> uint32_t InitTexture(K& k, C& c)
{
    const uint32_t data = c.r[1], format = c.r[2], width = c.r[3], height = Arg(k, c, 4), last = Arg(k, c, 5);        // last: mipmaps, or bytes from line to line
    constexpr bool kSquare = Type == 0 || Type == 2, kStrided = Type == 6;
    if (!k.memory.Has(c.r[0], 16)) return kPointer;
    if (!width || !height || width > 4096 || height > 4096 || (!kStrided && last > 13)) return kValue;
    if (data & 3) return kAlignment;
    if (kSquare && (!std::has_single_bit(width) || !std::has_single_bit(height))) return kValue;
    if (kStrided && (last & 3 || last < 4 || last > 131072)) return kValue;
    uint32_t w[4] = {2u << 3 | 2u << 6 | (format >> 31) << 31, 0, data, (format >> 12 & 7) << 28 | 1u << 31};
    if (kStrided)
    {
        const uint32_t stride = last / 4 - 1;
        w[0] |= (stride & 7) << 9 | (stride >> 3 & 0x3FF) << 17 | (stride >> 13) << 1;
    }
    else w[0] |= (std::max(last, 1u) - 1) << 17 | 31u << 21;
    w[1] = (kSquare ? (uint32_t)std::countr_zero(height) | (uint32_t)std::countr_zero(width) << 16 : (height - 1) | (width - 1) << 12) | (format >> 24 & 31) << 24 | Type << 29;
    std::memcpy(k.memory.At(c.r[0], 16), w, 16);
    return 0;
}
template <int Index, int Shift, uint32_t Mask, int Up = 0> uint32_t TextureBits(K& k, C& c) { return (Word(k, c.r[0] + 4 * Index) >> Shift & Mask) << Up; }
template <int Index, int Shift, uint32_t Mask, int Up = 0> uint32_t SetTextureBits(K& k, C& c)
{
    const uint32_t at = c.r[0] + 4 * Index;
    if (!c.r[0] || !k.memory.Has(c.r[0], 16)) return kPointer;
    if (c.r[1] & ~(Mask << Up)) return kValue;
    k.memory.Write(at, (Word(k, at) & ~(Mask << Shift)) | (c.r[1] >> Up) << Shift);
    return 0;
}
uint32_t TextureFormat(K& k, C& c)
{
    const uint32_t a = Word(k, c.r[0]), b = Word(k, c.r[0] + 4), d = Word(k, c.r[0] + 12);
    return (a >> 31) << 31 | (b >> 24 & 31) << 24 | (d >> 28 & 7) << 12;
}
template <bool Width> uint32_t TextureSize(K& k, C& c)
{
    const uint32_t w = Word(k, c.r[0] + 4), type = w >> 29;
    return type == 0 || type == 2 ? 1u << (w >> (Width ? 16 : 0) & 15) : (w >> (Width ? 12 : 0) & 0xFFF) + 1;
}
uint32_t TextureData(K& k, C& c) { return Word(k, c.r[0] + 8) & ~3u; }
uint32_t SetTextureData(K& k, C& c)
{
    if (!c.r[0] || !k.memory.Has(c.r[0], 16)) return kPointer;
    if (c.r[1] & 3) return kAlignment;
    k.memory.Write(c.r[0] + 8, (Word(k, c.r[0] + 8) & 3) | c.r[1]);
    return 0;
}
uint32_t TextureType(K& k, C& c) { return Word(k, c.r[0] + 4) & 0xE0000000; }

// ---- surfaces a scene is drawn into ----
// A color surface, ours: data, format, kind (type and scaling), width and height, stride, clip, register size; then its picture as a texture
uint32_t InitColor(K& k, C& c)
{
    // surface, format, type, scaling, register size, width, height, stride in pixels, data
    const uint32_t width = Arg(k, c, 5), height = Arg(k, c, 6), stride = Arg(k, c, 7), data = Arg(k, c, 8);
    if (!c.r[0] || !k.memory.Has(c.r[0], 48)) return kPointer;
    if (!width || width > 4096 || !height || height > 4096 || c.r[3] > 1 || c.r[2] & ~0x0C000000u || c.r[2] == 0x0C000000) return kValue;
    if (stride & 1) return kAlignment;
    if (stride < width || data & 3) return kValue;
    const uint32_t words[12] = {data, c.r[1], c.r[2] | c.r[3] | 0x80000000, width | height << 16, stride, 0, (width - 1) | (height - 1) << 16, Arg(k, c, 4)};
    std::memcpy(k.memory.At(c.r[0], 48), words, 48);
    return 0;
}
uint32_t InitNoColor(K& k, C& c)
{
    if (!c.r[0] || !k.memory.Has(c.r[0], 48)) return kPointer;
    std::memset(k.memory.At(c.r[0], 48), 0, 48);
    return 0;
}
template <int Index> uint32_t ColorWord(K& k, C& c) { return Word(k, c.r[0] + 4 * Index); }
template <uint32_t Mask> uint32_t ColorKind(K& k, C& c) { return Word(k, c.r[0] + 8) & Mask; }
uint32_t ColorThere(K& k, C& c) { return Word(k, c.r[0] + 8) >> 31; }
uint32_t SetColorData(K& k, C& c) { return c.r[1] & 3 ? (uint32_t)kValue : k.memory.Write(c.r[0], c.r[1]) ? 0 : (uint32_t)kPointer; }
uint32_t SetColorClip(K& k, C& c)
{
    k.memory.Write(c.r[0] + 20, (c.r[1] & 0xFFFF) | c.r[2] << 16);
    k.memory.Write(c.r[0] + 24, (c.r[3] & 0xFFFF) | Arg(k, c, 4) << 16);
    return 0;
}
uint32_t ColorClip(K& k, C& c)
{
    const uint32_t low = Word(k, c.r[0] + 20), high = Word(k, c.r[0] + 24);
    k.memory.Write(c.r[1], low & 0xFFFF), k.memory.Write(c.r[2], low >> 16), k.memory.Write(c.r[3], high & 0xFFFF), k.memory.Write(Arg(k, c, 4), high >> 16);
    return 0;
}
// A depth and stencil surface, as VitaSDK has it: control (format, type, stride in tiles less one, forced load and store), depth, stencil, what is there at first
uint32_t InitDepth(K& k, C& c)
{
    if (!c.r[0] || !k.memory.Has(c.r[0], 20)) return kPointer;
    if (!c.r[3] || c.r[3] & 31) return kValue;
    const uint32_t words[5] = {c.r[1] | c.r[2] | 1, Arg(k, c, 4), Arg(k, c, 5), 0x3F800000, 0x100 | (c.r[3] / 32) << 16};
    std::memcpy(k.memory.At(c.r[0], 20), words, 20);
    return 0;
}
uint32_t InitNoDepth(K& k, C& c)
{
    const uint32_t words[5] = {0, 0, 0, 0x3F800000, 0x100};
    if (!c.r[0] || !k.memory.Has(c.r[0], 20)) return kPointer;
    std::memcpy(k.memory.At(c.r[0], 20), words, 20);
    return 0;
}
uint32_t DepthThere(K& k, C& c) { return Word(k, c.r[0]) & 1; }
uint32_t SetFirstDepth(K& k, C& c) { k.memory.Write(c.r[0] + 12, c.s[0]); return 0; }
uint32_t FirstDepth(K& k, C& c) { c.s[0] = Word(k, c.r[0] + 12); return c.r[0]; }
uint32_t SetFirstStencil(K& k, C& c) { k.memory.Write(c.r[0] + 16, (uint8_t)c.r[1]); return 0; }
uint32_t FirstStencil(K& k, C& c) { return k.memory.Read<uint8_t>(c.r[0] + 16); }
template <uint32_t Bit> uint32_t SetForced(K& k, C& c)
{
    k.memory.Write(c.r[0], (Word(k, c.r[0]) & ~Bit) | (c.r[1] & Bit));
    return 0;
}
template <uint32_t Mask> uint32_t DepthBits(K& k, C& c) { return Word(k, c.r[0]) & Mask; }
uint32_t DepthStride(K& k, C& c) { return (Word(k, c.r[0] + 16) >> 16) * 32; }

// ---- how things are drawn ----
G::State* StateOf(K& k, uint32_t context)
{
    const auto it = Of(k).contexts.find(context);
    return it == Of(k).contexts.end() ? nullptr : &it->second.state;
}
template <auto Field> uint32_t Set(K& k, C& c)
{
    if (G::State* s = StateOf(k, c.r[0])) s->*Field = c.r[1];
    return 0;
}
template <auto Field, int Side> uint32_t SetSide(K& k, C& c)
{
    if (G::State* s = StateOf(k, c.r[0])) (s->*Field)[Side] = c.r[1];
    return 0;
}
template <int Side> uint32_t SetStencil(K& k, C& c)
{
    if (G::State* s = StateOf(k, c.r[0])) s->stencil[Side] = {c.r[1], c.r[2], c.r[3], Arg(k, c, 4), Arg(k, c, 5) & 0xFF, Arg(k, c, 6) & 0xFF};
    return 0;
}
template <int Side> uint32_t SetBias(K& k, C& c)
{
    if (G::State* s = StateOf(k, c.r[0])) s->depthBias[Side][0] = (int)c.r[1], s->depthBias[Side][1] = (int)c.r[2];
    return 0;
}
uint32_t SetViewport(K& k, C& c)
{
    if (G::State* s = StateOf(k, c.r[0]))
        for (int i = 0; i < 6; i++) s->viewport[i] = Float(c, i);
    return 0;
}
uint32_t SetWClamp(K& k, C& c)
{
    if (G::State* s = StateOf(k, c.r[0])) s->wClamp = Float(c, 0);
    return 0;
}
uint32_t SetClip(K& k, C& c)
{
    if (G::State* s = StateOf(k, c.r[0]))
        for (int i = 0; i < 5; i++) s->clip[i] = Arg(k, c, i + 1);
    return 0;
}
uint32_t SetWhole(K& k, C& c)
{
    G::State* s = StateOf(k, c.r[0]);
    if (!s) return 0;
    const float x = 0.5f * (float)(c.r[1] + 1), y = 0.5f * (float)(c.r[2] + 1), viewport[6] = {x, x, y, -y, 0.5f, 0.5f};
    const uint32_t clip[5] = {0x80000000, 0, 0, c.r[1], c.r[2]};
    std::copy(viewport, viewport + 6, s->viewport);
    std::copy(clip, clip + 5, s->clip);
    return 0;
}
uint32_t SetStream(K& k, C& c)
{
    G::State* s = StateOf(k, c.r[0]);
    if (!s) return kPointer;
    if (c.r[1] > 15) return kValue;
    s->streams[c.r[1]] = c.r[2];
    return 0;
}
template <int Side> uint32_t SetTexture(K& k, C& c)
{
    G::State* s = StateOf(k, c.r[0]);
    const void* from = k.memory.At(c.r[2], 16);
    if (!s || !c.r[2] || !from) return kPointer;
    if (c.r[1] > 15) return kValue;
    std::memcpy(s->textures[Side][c.r[1]], from, 16);
    return 0;
}
template <int Side> uint32_t SetBuffer(K& k, C& c)
{
    G::State* s = StateOf(k, c.r[0]);
    if (!s) return kPointer;
    if (c.r[1] > 13) return kValue;
    s->buffers[Side][c.r[1]] = c.r[2];
    return 0;
}
template <int Side> uint32_t SetUniforms(K& k, C& c)
{
    G::State* s = StateOf(k, c.r[0]);
    if (s) s->uniforms[Side] = c.r[1];
    return s ? 0 : (uint32_t)kPointer;
}
uint32_t UniformBytes(K& k, uint32_t handle)
{
    const G::Program* p = Of(k).FindProgram(handle);
    return p && p->code && IsShader(k, p->code) ? 4 * Word(k, p->code + 100) : 0;
}
// A place for the default uniform buffer of the program that is set, in the ring the context was given
template <int Side> uint32_t Reserve(K& k, C& c)
{
    G& g = Of(k);
    const auto it = g.contexts.find(c.r[0]);
    if (it == g.contexts.end() || !k.memory.Has(c.r[1], 4)) return kPointer;
    G::Context& x = it->second;
    if (!x.state.program[Side]) return kNoProgram;
    const uint32_t size = UniformBytes(k, x.state.program[Side]);
    if (size > x.ringSize[Side]) return kReserve;
    if (x.ringUsed[Side] + size > x.ringSize[Side]) x.ringUsed[Side] = 0;       // (what lies there was copied by its draws)
    const uint32_t at = size ? x.ring[Side] + x.ringUsed[Side] : 0;
    x.ringUsed[Side] += size;
    x.state.uniforms[Side] = at;
    k.memory.Write(c.r[1], at);
    return 0;
}
uint32_t AddDraw(K& k, const C& c, uint32_t count, uint32_t instances)
{
    G& g = Of(k);
    const auto it = g.contexts.find(c.r[0]);
    const uint32_t format = c.r[2] & 0xFF000000, indices = c.r[3];
    if (it == g.contexts.end() || !indices) return kPointer;
    if (!it->second.inScene) return kNoScene;
    const G::State& s = it->second.state;
    if (!g.FindProgram(s.program[0]) || !g.FindProgram(s.program[1])) return kNoProgram;
    if (c.r[1] & ~0x1C000000u || c.r[1] > 0x14000000 || format > 0x01000000 || count > 0x1000000) return kValue;
    if (count && !k.memory.Has(indices, count * (format ? 4 : 2))) return kPointer;
    if (!count || !instances) return 0;
    G::Draw d;
    d.state = s;
    d.shape = c.r[1];
    d.indexFormat = format;
    d.firstVertex = c.r[2] & 0xFFFFFF;          // (vitaGL uses the lower bits for this, says Vita3K)
    d.indices = indices;
    d.count = count;
    d.instances = instances;
    for (int side = 0; side < 2; side++)
        if (const uint32_t size = UniformBytes(k, s.program[side]))
            if (const void* from = s.uniforms[side] ? k.memory.At(s.uniforms[side], size) : nullptr)
            {
                d.uniforms[side].resize(size / 4);
                std::memcpy(d.uniforms[side].data(), from, size);
            }
    it->second.scene.draws.push_back(std::move(d));
    return 0;
}
uint32_t DrawIndexed(K& k, C& c) { return AddDraw(k, c, Arg(k, c, 4), 1); }
uint32_t DrawInstanced(K& k, C& c)
{
    const uint32_t count = Arg(k, c, 4), wrap = Arg(k, c, 5);
    return wrap ? AddDraw(k, c, wrap, count / wrap) : (uint32_t)kValue;
}

using S = G::State;
constexpr VitaNamed kDrawing[] = {
    {"sceGxmProgramCheck", CheckShader}, {"sceGxmProgramGetSize", ShaderWord<8>}, {"sceGxmProgramGetType", ShaderFlag<0>}, {"sceGxmProgramIsDiscardUsed", ShaderFlag<3>},
    {"sceGxmProgramIsDepthReplaceUsed", ShaderFlag<4>}, {"sceGxmProgramIsSpriteCoordUsed", ShaderFlag<5>}, {"sceGxmProgramGetDefaultUniformBufferSize", ShaderWord<100, 4>},
    {"sceGxmProgramGetParameterCount", ShaderWord<36>}, {"sceGxmProgramGetParameter", Parameter}, {"sceGxmProgramFindParameterByName", ParameterByName},
    {"sceGxmProgramFindParameterBySemantic", ParameterBySemantic}, {"sceGxmProgramParameterGetIndex", ParameterIndex}, {"sceGxmProgramParameterGetName", ParameterName},
    {"sceGxmProgramParameterGetCategory", ParameterBits<4, 0, 15>}, {"sceGxmProgramParameterGetType", ParameterBits<4, 4, 15>}, {"sceGxmProgramParameterGetComponentCount", ParameterBits<5, 0, 15>},
    {"sceGxmProgramParameterGetContainerIndex", ParameterBits<5, 4, 15>}, {"sceGxmProgramParameterGetSemantic", ParameterBits<6, 0, 255>}, {"sceGxmProgramParameterGetSemanticIndex", ParameterBits<7, 0, 15>},
    {"sceGxmProgramParameterIsSamplerCube", ParameterBits<7, 4, 1>}, {"sceGxmProgramParameterGetArraySize", ParameterWord<8>}, {"sceGxmProgramParameterGetResourceIndex", ParameterWord<12>},
    {"sceGxmSetUniformDataF", SetUniform}, {"sceGxmVertexProgramGetProgram", CodeOf}, {"sceGxmFragmentProgramGetProgram", CodeOf},
    {"sceGxmShaderPatcherCreate", CreatePatcher}, {"sceGxmShaderPatcherDestroy", DestroyPatcher}, {"sceGxmShaderPatcherSetUserData", SetPatcherData}, {"sceGxmShaderPatcherGetUserData", PatcherData},
    {"sceGxmShaderPatcherRegisterProgram", Register}, {"sceGxmShaderPatcherUnregisterProgram", Unregister<false>}, {"sceGxmShaderPatcherForceUnregisterProgram", Unregister<true>},
    {"sceGxmShaderPatcherGetProgramFromId", ProgramFromId}, {"sceGxmShaderPatcherCreateVertexProgram", MakeVertex}, {"sceGxmShaderPatcherCreateFragmentProgram", MakeFragment},
    {"sceGxmShaderPatcherCreateMaskUpdateFragmentProgram", MakeMask}, {"sceGxmShaderPatcherAddRefVertexProgram", AddUse<false>}, {"sceGxmShaderPatcherAddRefFragmentProgram", AddUse<true>},
    {"sceGxmShaderPatcherGetVertexProgramRefCount", Uses<false>}, {"sceGxmShaderPatcherGetFragmentProgramRefCount", Uses<true>}, {"sceGxmShaderPatcherReleaseVertexProgram", Release<false>},
    {"sceGxmShaderPatcherReleaseFragmentProgram", Release<true>}, {"sceGxmShaderPatcherGetHostMemAllocated", Nothing}, {"sceGxmShaderPatcherGetBufferMemAllocated", Nothing},
    {"sceGxmShaderPatcherGetVertexUsseMemAllocated", Nothing}, {"sceGxmShaderPatcherGetFragmentUsseMemAllocated", Nothing},
    {"sceGxmTextureInitSwizzled", InitTexture<0>}, {"sceGxmTextureInitCube", InitTexture<2>}, {"sceGxmTextureInitLinear", InitTexture<3>}, {"sceGxmTextureInitTiled", InitTexture<4>},
    {"sceGxmTextureInitSwizzledArbitrary", InitTexture<5>}, {"sceGxmTextureInitLinearStrided", InitTexture<6>}, {"sceGxmTextureGetType", TextureType}, {"sceGxmTextureGetFormat", TextureFormat},
    {"sceGxmTextureGetWidth", TextureSize<true>}, {"sceGxmTextureGetHeight", TextureSize<false>}, {"sceGxmTextureGetData", TextureData}, {"sceGxmTextureSetData", SetTextureData},
    {"sceGxmTextureGetVAddrMode", TextureBits<0, 3, 7>}, {"sceGxmTextureSetVAddrMode", SetTextureBits<0, 3, 7>}, {"sceGxmTextureGetUAddrMode", TextureBits<0, 6, 7>}, {"sceGxmTextureSetUAddrMode", SetTextureBits<0, 6, 7>},
    {"sceGxmTextureGetMipFilter", TextureBits<0, 9, 1, 9>}, {"sceGxmTextureSetMipFilter", SetTextureBits<0, 9, 1, 9>}, {"sceGxmTextureGetMinFilter", TextureBits<0, 10, 3>},
    {"sceGxmTextureSetMinFilter", SetTextureBits<0, 10, 3>}, {"sceGxmTextureGetMagFilter", TextureBits<0, 12, 3>}, {"sceGxmTextureSetMagFilter", SetTextureBits<0, 12, 3>},
    {"sceGxmTextureGetLodBias", TextureBits<0, 21, 63>}, {"sceGxmTextureSetLodBias", SetTextureBits<0, 21, 63>}, {"sceGxmTextureGetGammaMode", TextureBits<0, 27, 3, 27>}, {"sceGxmTextureSetGammaMode", SetTextureBits<0, 27, 3, 27>},
    {"sceGxmTextureGetPalette", TextureBits<3, 0, 0x3FFFFFF, 6>}, {"sceGxmTextureSetPalette", SetTextureBits<3, 0, 0x3FFFFFF, 6>},
    {"sceGxmColorSurfaceInit", InitColor}, {"sceGxmColorSurfaceInitDisabled", InitNoColor}, {"sceGxmColorSurfaceIsEnabled", ColorThere}, {"sceGxmColorSurfaceGetData", ColorWord<0>},
    {"sceGxmColorSurfaceSetData", SetColorData}, {"sceGxmColorSurfaceGetFormat", ColorWord<1>}, {"sceGxmColorSurfaceGetType", ColorKind<0x0C000000>}, {"sceGxmColorSurfaceGetScaleMode", ColorKind<1>},
    {"sceGxmColorSurfaceGetStrideInPixels", ColorWord<4>}, {"sceGxmColorSurfaceSetClip", SetColorClip}, {"sceGxmColorSurfaceGetClip", ColorClip},
    {"sceGxmDepthStencilSurfaceInit", InitDepth}, {"sceGxmDepthStencilSurfaceInitDisabled", InitNoDepth}, {"sceGxmDepthStencilSurfaceIsEnabled", DepthThere},
    {"sceGxmDepthStencilSurfaceSetBackgroundDepth", SetFirstDepth}, {"sceGxmDepthStencilSurfaceGetBackgroundDepth", FirstDepth}, {"sceGxmDepthStencilSurfaceSetBackgroundStencil", SetFirstStencil},
    {"sceGxmDepthStencilSurfaceGetBackgroundStencil", FirstStencil}, {"sceGxmDepthStencilSurfaceSetForceLoadMode", SetForced<2>}, {"sceGxmDepthStencilSurfaceGetForceLoadMode", DepthBits<2>},
    {"sceGxmDepthStencilSurfaceSetForceStoreMode", SetForced<4>}, {"sceGxmDepthStencilSurfaceGetForceStoreMode", DepthBits<4>}, {"sceGxmDepthStencilSurfaceGetFormat", DepthBits<0x036EE000>},
    {"sceGxmDepthStencilSurfaceGetStrideInSamples", DepthStride},
    {"sceGxmSetVertexProgram", SetSide<&S::program, 0>}, {"sceGxmSetFragmentProgram", SetSide<&S::program, 1>}, {"sceGxmSetVertexStream", SetStream}, {"sceGxmSetVertexTexture", SetTexture<0>},
    {"sceGxmSetFragmentTexture", SetTexture<1>}, {"sceGxmSetVertexUniformBuffer", SetBuffer<0>}, {"sceGxmSetFragmentUniformBuffer", SetBuffer<1>},
    {"sceGxmSetVertexDefaultUniformBuffer", SetUniforms<0>}, {"sceGxmSetFragmentDefaultUniformBuffer", SetUniforms<1>},
    {"sceGxmReserveVertexDefaultUniformBuffer", Reserve<0>}, {"sceGxmReserveFragmentDefaultUniformBuffer", Reserve<1>},
    {"sceGxmSetFrontDepthFunc", SetSide<&S::depthFunc, 0>}, {"sceGxmSetBackDepthFunc", SetSide<&S::depthFunc, 1>}, {"sceGxmSetFrontDepthWriteEnable", SetSide<&S::depthWrite, 0>},
    {"sceGxmSetBackDepthWriteEnable", SetSide<&S::depthWrite, 1>}, {"sceGxmSetFrontFragmentProgramEnable", SetSide<&S::fragments, 0>}, {"sceGxmSetBackFragmentProgramEnable", SetSide<&S::fragments, 1>},
    {"sceGxmSetFrontPolygonMode", SetSide<&S::polygons, 0>}, {"sceGxmSetBackPolygonMode", SetSide<&S::polygons, 1>}, {"sceGxmSetFrontStencilRef", SetSide<&S::stencilRef, 0>},
    {"sceGxmSetBackStencilRef", SetSide<&S::stencilRef, 1>}, {"sceGxmSetFrontPointLineWidth", SetSide<&S::lineWidth, 0>}, {"sceGxmSetBackPointLineWidth", SetSide<&S::lineWidth, 1>},
    {"sceGxmSetFrontLineFillLastPixelEnable", SetSide<&S::lastPixel, 0>}, {"sceGxmSetBackLineFillLastPixelEnable", SetSide<&S::lastPixel, 1>},
    {"sceGxmSetFrontStencilFunc", SetStencil<0>}, {"sceGxmSetBackStencilFunc", SetStencil<1>}, {"sceGxmSetFrontDepthBias", SetBias<0>}, {"sceGxmSetBackDepthBias", SetBias<1>},
    {"sceGxmSetTwoSidedEnable", Set<&S::twoSided>}, {"sceGxmSetCullMode", Set<&S::cull>}, {"sceGxmSetViewportEnable", Set<&S::viewportOff>}, {"sceGxmSetWBufferEnable", Set<&S::wBuffer>},
    {"sceGxmSetWClampEnable", Set<&S::wClampOn>}, {"sceGxmSetWClampValue", SetWClamp}, {"sceGxmSetViewport", SetViewport}, {"sceGxmSetRegionClip", SetClip},
    {"sceGxmSetDefaultRegionClipAndViewport", SetWhole}, {"sceGxmDraw", DrawIndexed}, {"sceGxmDrawInstanced", DrawInstanced},
};
}   // namespace

std::span<const VitaNamed> VitaGxmDrawing() { return kDrawing; }
}   // namespace vita
