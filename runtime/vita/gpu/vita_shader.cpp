// SPDX-License-Identifier: GPL-3.0-or-later
// Where the fields of an instruction and of a GXP file's head lie, and what a move does: Vita3K (187b09e, GPL-2.0-or-later: shader/src/usse_translator_entry.cpp,
// shader/src/usse_decode_helpers.cpp, shader/src/translator/data.cpp, shader/src/translator/special.cpp, shader/include/shader/usse_types.h,
// gxm/include/gxm/types.h; as CREDITS.md lists them). The code is ours. SPIR-V: Khronos' specification.
//
// The sampling instruction's field places: the same table (its SMP line) and usse_decode_helpers.cpp (how src0's bank is numbered). One fact,
// no code, from Vita3K's shader/src/translator/texture.cpp: the sampling's second source names the register that holds the texture's words.
// The rest of what the fields mean for our own shaders is our reading (see Sample). Which registers hold which texture: our own stand-in layout, vita_shader.h.
//
// Only moves and samplings: so nothing has to be computed. Going through the program, a list says for every register which value lies in it, and at the end the
// output registers' values are the result.
//
// Assumed: a vertex program's position is in its first four output registers. A fragment program whose head says "native color" leaves its color in
// the first four output registers, as it moved it there: here as four floats. A program that doesn't say so is refused, and so is
// one that reads a register nobody has written.
#include "vita_shader.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <map>

namespace vita
{
namespace
{
constexpr uint32_t kNative = 1u << 6, kDefaultBuffer = 14;     // a flag of the head; the default uniform buffer's number

class Reader        // of the file: nothing outside it is read
{
public:
    explicit Reader(std::span<const uint8_t> d) : m_data(d) {}
    template <class T> T At(uint64_t at)
    {
        T v{};
        if (at + sizeof v > m_data.size()) fine = false;
        else std::memcpy(&v, m_data.data() + at, sizeof v);
        return v;
    }
    bool fine = true;

private:
    std::span<const uint8_t> m_data;
};

// SPIR-V in the order its specification asks for
struct Module
{
    std::vector<uint32_t> names, types, code;
    uint32_t next = 1;
    static void Add(std::vector<uint32_t>& to, uint32_t what, std::initializer_list<uint32_t> words)
    {
        to.push_back((uint32_t)(words.size() + 1) << 16 | what);
        to.insert(to.end(), words);
    }
    uint32_t Type(uint32_t what, std::initializer_list<uint32_t> words)         // (declares one: its number comes first)
    {
        const uint32_t id = next++;
        types.push_back((uint32_t)(words.size() + 2) << 16 | what);
        types.push_back(id);
        types.insert(types.end(), words);
        return id;
    }
    uint32_t Made(std::vector<uint32_t>& to, uint32_t what, uint32_t type, std::initializer_list<uint32_t> words)     // (has a type and a value)
    {
        const uint32_t id = next++;
        to.push_back((uint32_t)(words.size() + 3) << 16 | what);
        to.push_back(type);
        to.push_back(id);
        to.insert(to.end(), words);
        return id;
    }
};
enum : uint32_t { OpMemoryModel = 14, OpEntryPoint = 15, OpExecutionMode = 16, OpCapability = 17, OpTypeVoid = 19, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23,
                  OpTypeImage = 25, OpTypeSampledImage = 27, OpImageSampleExplicitLod = 88, OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypePointer = 32, OpTypeFunction = 33, OpConstant = 43, OpFunction = 54, OpFunctionEnd = 56, OpVariable = 59,
                  OpLoad = 61, OpStore = 62, OpAccessChain = 65, OpDecorate = 71, OpMemberDecorate = 72, OpCompositeConstruct = 80, OpCompositeExtract = 81, OpFAdd = 129,
                  OpFMul = 133, OpLabel = 248, OpReturn = 253 };
enum : uint32_t { kConstant = 0, kInput = 1, kUniform = 2, kOutput = 3, kPush = 9 };                                                   // storage classes
enum : uint32_t { kBufferBlock = 3, kBlock = 2, kArrayStride = 6, kBuiltIn = 11, kNonWritable = 24, kLocation = 30, kBinding = 33, kSet = 34, kOffset = 35 };    // decorations

enum Bank { Temporary, Output, Primary, Secondary, kBanks };

struct Translation
{
    Module m;
    uint32_t f32, u32, vec4, buffer = 0, push = 0;
    std::map<uint32_t, uint32_t> numbers;                       // constants
    std::array<std::array<uint32_t, 128>, kBanks> holds{};      // which value lies in a register; 0: nobody wrote it
    uint32_t uniforms = 0, uniformsAt = 0;                      // how many, and from which secondary register on
    bool fragment = false;
    uint32_t named = 0, sampled = 0;                            // textures the file names by a sampler parameter; those it samples
    std::array<uint32_t, kTextures> images{};                   // the variable of each texture sampled
    uint32_t sampledImage = 0, vec2 = 0, zero = 0;

    // Texture n's image with its sampler, made the first time it is sampled
    uint32_t Image(uint32_t n)
    {
        if (!sampledImage)
        {
            const uint32_t image = m.Type(OpTypeImage, {f32, 1, 0, 0, 0, 1, 0});        // two coordinates, no depth, no layers, one sample, sampled, any form
            sampledImage = m.Type(OpTypeSampledImage, {image}), vec2 = m.Type(OpTypeVector, {f32, 2});
            zero = m.Made(m.types, OpConstant, f32, {0});
        }
        if (!images[n])
        {
            if (!pointers.count(~0u)) pointers[~0u] = m.Type(OpTypePointer, {kConstant, sampledImage});
            images[n] = m.Made(m.types, OpVariable, pointers[~0u], {kConstant});
            Module::Add(m.names, OpDecorate, {images[n], kSet, 1});
            Module::Add(m.names, OpDecorate, {images[n], kBinding, n});
        }
        return images[n];
    }

    Translation() { f32 = m.Type(OpTypeFloat, {32}), u32 = m.Type(OpTypeInt, {32, 0}), vec4 = m.Type(OpTypeVector, {f32, 4}); }
    uint32_t Number(uint32_t n)
    {
        uint32_t& id = numbers[n];
        return id ? id : id = m.Made(m.types, OpConstant, u32, {n});
    }
    uint32_t From(uint32_t what, uint32_t kind, uint32_t n)     // the n-th float of a block (of the push constants: of its two fours)
    {
        const uint32_t pointer = PointerTo(kind);
        const uint32_t at = kind == kPush ? m.Made(m.code, OpAccessChain, pointer, {what, Number(n / 4), Number(n % 4)}) : m.Made(m.code, OpAccessChain, pointer, {what, Number(0), Number(n)});
        return m.Made(m.code, OpLoad, f32, {at});
    }
    std::map<uint32_t, uint32_t> pointers;
    uint32_t PointerTo(uint32_t kind)
    {
        uint32_t& id = pointers[kind];
        return id ? id : id = m.Type(OpTypePointer, {kind, f32});
    }
    uint32_t Held(Bank b, uint32_t n)
    {
        if (n >= holds[b].size()) return 0;
        uint32_t& v = holds[b][n];
        if (!v && b == Secondary && n >= uniformsAt && n - uniformsAt < uniforms) v = From(buffer, kUniform, n - uniformsAt);
        return v;
    }
};

std::string Hex(uint64_t v)
{
    char text[24];
    std::snprintf(text, sizeof text, "%016llx", (unsigned long long)v);
    return text;
}

// A sampling instruction (SMP), as OUR OWN shaders use it; where its fields lie: Vita3K's table (usse_translator_entry.cpp). What each field means
// here is our reading of the field's name, for our own test shaders, and is refused wherever we aren't sure: two coordinates (dim 1) as floats
// (coordinate type 0) from src0, no level of detail given (lod mode 0), four floats back (result type 0, count 0) into four registers from dest on,
// texture by src1, a secondary register of the stand-in layout (vita_shader.h). The texel arrives as red, green, blue, alpha. Without an end bit.
std::string Sample(Translation& t, uint64_t v)
{
    const auto bits = [v](int high, int low) { return (uint32_t)(v >> low & ((1ull << (high - low + 1)) - 1)); };
    if (!t.fragment) return "a vertex program that samples a texture";
    if (bits(58, 56)) return "a sampling under a condition";
    if (bits(55, 55) || bits(52, 51)) return "a sampling with skipping, a start of waiting or packing";
    if (bits(47, 46) || bits(45, 44)) return "a sampling into another form than four floats";
    if (bits(43, 42) != 1) return "a sampling with other than two coordinates";
    if (bits(41, 40)) return "a sampling with a level of detail";
    if (bits(38, 37)) return "a sampling with this sb mode";
    if (bits(36, 35)) return "a sampling with coordinates that aren't floats";
    if (bits(49, 49) || bits(31, 30) != 3) return "a sampling whose texture isn't in a secondary register";
    // Which texture: the stand-in layout. The file must name it, and the uniforms must end before the textures' registers
    const uint32_t state = bits(13, 7);
    if (state < kSamplerFirst || (state - kSamplerFirst) % 4) return "a sampling from a register that holds no texture";
    const uint32_t n = (state - kSamplerFirst) / 4;
    if (!(t.named >> n & 1)) return "a sampling of a texture the file doesn't name";
    if ((uint64_t)t.uniformsAt + t.uniforms > kSamplerFirst) return "uniforms that reach into the textures' registers";
    static constexpr Bank kSource[4] = {Temporary, Primary, Output, Secondary};        // (without, with the bank's extension bit)
    const Bank from = kSource[bits(50, 50) * 2 + bits(34, 34)], to = bits(39, 39) ? Primary : Temporary;
    const uint32_t source = bits(20, 14), dest = bits(27, 21);
    if (source + 2 > 128 || dest + 4 > (to == Temporary ? 120u : 128u)) return "a sampling behind the last register";
    const uint32_t x = t.Held(from, source), y = t.Held(from, source + 1);
    if (!x || !y) return "a register nobody has written";
    Module& m = t.m;
    const uint32_t image = t.Image(n);
    const uint32_t loaded = m.Made(m.code, OpLoad, t.sampledImage, {image}), place = m.Made(m.code, OpCompositeConstruct, t.vec2, {x, y});
    const uint32_t texel = m.Made(m.code, OpImageSampleExplicitLod, t.vec4, {loaded, place, 2, t.zero});         // (2: a level of detail follows; level 0)
    for (uint32_t i = 0; i < 4; i++) t.holds[to][dest + i] = m.Made(m.code, OpCompositeExtract, t.f32, {texel, i});
    t.sampled |= 1u << n;
    return "";
}

// One instruction. "": done, and `last` says whether the program ends with it
std::string Step(Translation& t, uint64_t v, bool& last)
{
    const auto bits = [v](int high, int low) { return (uint32_t)(v >> low & ((1ull << (high - low + 1)) - 1)); };
    if (bits(63, 59) == 0b11100) return Sample(t, v);
    if (bits(63, 59) == 0b11111 && bits(54, 52) == 0 && bits(40, 38) == 0b101) return "";       // nothing
    if (bits(63, 59) != 0b00111) return "an instruction that isn't there yet";
    if (bits(58, 56)) return "a move under a condition";
    if (bits(47, 46)) return "a move that compares";
    if (bits(42, 40) != 5) return "a move of something else than floats";
    if (bits(52, 52)) return "a move that waits";
    // Destination and source are counted in pairs of registers, and one move takes a pair. With a count it goes on with the next pair
    static constexpr Bank kFrom[4] = {Temporary, Output, Primary, Secondary};
    if (bits(51, 51) || bits(33, 32) == 3) return "a move to another kind of register";
    if (bits(49, 49)) return "a move from another kind of register";
    const Bank to = kFrom[bits(33, 32)], from = kFrom[bits(31, 30)];
    const uint32_t mask = bits(27, 24), order = bits(38, 35), turns = bits(45, 44) + 1, dest = 2 * bits(23, 18), source = 2 * bits(11, 6);
    if (mask & 12) return "a move of more than a pair";
    if (order > 4) return "a move in this order of components";              // (0 to 3: this one for all, 4: each its own)
    for (uint32_t turn = 0; turn < turns; turn++)
    {
        uint32_t values[2] = {};
        for (uint32_t i = 0; i < 2; i++)
        {
            const uint32_t n = source + 2 * turn + (order == 4 ? i : order), at = dest + 2 * turn + i;
            if (!(mask >> i & 1)) continue;
            if ((from == Temporary && n >= 120) || (to == Temporary && at >= 120)) return "a move of the inner registers";
            if (at >= 128 || n >= 128) return "a move behind the last register";
            if (!(values[i] = t.Held(from, n))) return "a register nobody has written";
        }
        for (uint32_t i = 0; i < 2; i++)
            if (values[i]) t.holds[to][dest + 2 * turn + i] = values[i];
    }
    last = bits(50, 50);
    return "";
}
}   // namespace

bool TranslateShader(std::span<const uint8_t> program, std::span<const ShaderAttribute> attributes, std::vector<uint32_t>& spirv, std::string& why, uint32_t* textures)
{
    const auto no = [&why](std::string text) { return why = std::move(text), false; };
    Reader file(program);
    if (file.At<uint32_t>(0) != 0x00505847 || program.size() < 156) return no("not a shader file");
    const uint32_t flags = file.At<uint32_t>(20), buffers = file.At<uint32_t>(24), count = file.At<uint32_t>(60);
    const uint64_t start = 64 + (uint64_t)file.At<uint32_t>(64);
    const bool fragment = flags & 1;
    if (file.At<uint32_t>(68)) return no("a part that runs before all others");
    if (file.At<uint32_t>(112)) return no("numbers of its own");
    if (flags & (1u << 3 | 1u << 4 | 1u << 5)) return no("leaving out pixels, a depth of its own, or the place on a point");
    if (fragment && !(flags & kNative)) return no("a color that still has to be put into the surface's form");

    Translation t;
    t.fragment = fragment;
    // Its textures: sampler parameters (a list of 16-byte entries; category in the low half of byte 4, resource index in the word at 12, cube bit in byte 7: Vita3K's gxm/include/gxm/types.h, SceGxmProgramParameter and is_sampler_cube)
    const uint32_t parameters = file.At<uint32_t>(36);
    const uint64_t entries = 40 + (uint64_t)file.At<uint32_t>(40);
    if (parameters > 4096) return no("this many parameters");
    for (uint32_t k = 0; k < parameters && file.fine; k++)
    {
        const uint64_t at = entries + 16 * (uint64_t)k;
        if ((file.At<uint8_t>(at + 4) & 15) != 2) continue;         // (2: a sampler)
        const uint32_t n = file.At<uint32_t>(at + 12);
        if (file.At<uint8_t>(at + 7) >> 4 & 1) return no("a cube texture");
        if (n >= kTextures) return no("a texture behind the sixteenth");
        t.named |= 1u << n;
    }
    if (!file.fine) return no("parameters outside it");
    Module& m = t.m;
    const uint32_t nothing = m.Type(OpTypeVoid, {}), function = m.Type(OpTypeFunction, {nothing}), begin = m.next++;
    std::vector<uint32_t> interface;
    if ((t.uniforms = file.At<uint32_t>(100)) != 0)
    {
        if (!(buffers >> 2 * kDefaultBuffer & 1)) return no("uniforms that don't come in registers");
        const uint32_t containers = file.At<uint32_t>(144);
        const uint64_t list = 148 + (uint64_t)file.At<uint32_t>(148);
        uint32_t k = 0;
        while (file.fine && k < containers && file.At<uint16_t>(list + 8 * (uint64_t)k) != kDefaultBuffer) k++;
        if (!file.fine || k == containers) return no("uniforms without a place");
        t.uniformsAt = file.At<uint16_t>(list + 8 * (uint64_t)k + 4);
        const uint32_t array = m.Type(OpTypeRuntimeArray, {t.f32}), block = m.Type(OpTypeStruct, {array}), pointer = m.Type(OpTypePointer, {kUniform, block});
        t.buffer = m.Made(m.types, OpVariable, pointer, {kUniform});
        Module::Add(m.names, OpDecorate, {array, kArrayStride, 4});
        Module::Add(m.names, OpDecorate, {block, kBufferBlock});
        Module::Add(m.names, OpMemberDecorate, {block, 0, kOffset, 0});
        Module::Add(m.names, OpMemberDecorate, {block, 0, kNonWritable});
        Module::Add(m.names, OpDecorate, {t.buffer, kSet, 0});
        Module::Add(m.names, OpDecorate, {t.buffer, kBinding, fragment ? 1u : 0u});
    }
    if (!fragment)
    {
        const uint32_t block = m.Type(OpTypeStruct, {t.vec4, t.vec4}), pointer = m.Type(OpTypePointer, {kPush, block});
        t.push = m.Made(m.types, OpVariable, pointer, {kPush});
        Module::Add(m.names, OpDecorate, {block, kBlock});
        for (uint32_t n = 0; n < 2; n++) Module::Add(m.names, OpMemberDecorate, {block, n, kOffset, 16 * n});
        const uint32_t input = attributes.empty() ? 0 : m.Type(OpTypePointer, {kInput, t.vec4});
        for (uint32_t n = 0; n < attributes.size(); n++)
        {
            const uint32_t variable = m.Made(m.types, OpVariable, input, {kInput}), value = m.Made(m.code, OpLoad, t.vec4, {variable});
            Module::Add(m.names, OpDecorate, {variable, kLocation, n});
            interface.push_back(variable);
            for (uint32_t i = 0; i < attributes[n].count && i < 4; i++)
            {
                if (attributes[n].place + i >= 128) return no("an attribute behind the last register");
                t.holds[Primary][attributes[n].place + i] = m.Made(m.code, OpCompositeExtract, t.f32, {value, i});
            }
        }
    }
    bool last = false;
    for (uint32_t n = 0; !last; n++)
    {
        if (n == count) return no("no end");
        const uint64_t v = file.At<uint64_t>(start + 8 * (uint64_t)n);
        if (!file.fine) return no("code behind its end");
        if (const std::string what = Step(t, v, last); !what.empty()) return no(what + " (" + Hex(v) + ")");
    }
    if (!file.fine) return no("a head that points outside it");

    uint32_t result[4];
    for (uint32_t i = 0; i < 4; i++)
        if (!(result[i] = t.Held(Output, i))) return no(fragment ? "a color nobody has written" : "a position nobody has written");
    if (!fragment)
        for (uint32_t i = 0; i < 3; i++)        // place * factor + w * what to add
        {
            const uint32_t factor = t.From(t.push, kPush, i), more = t.From(t.push, kPush, 4 + i);
            const uint32_t a = m.Made(m.code, OpFMul, t.f32, {result[i], factor}), b = m.Made(m.code, OpFMul, t.f32, {result[3], more});
            result[i] = m.Made(m.code, OpFAdd, t.f32, {a, b});
        }
    const uint32_t pointer = m.Type(OpTypePointer, {kOutput, t.vec4}), out = m.Made(m.types, OpVariable, pointer, {kOutput});
    const uint32_t whole = m.Made(m.code, OpCompositeConstruct, t.vec4, {result[0], result[1], result[2], result[3]});
    Module::Add(m.code, OpStore, {out, whole});
    if (textures) *textures = t.sampled;
    if (fragment) Module::Add(m.names, OpDecorate, {out, kLocation, 0});
    else Module::Add(m.names, OpDecorate, {out, kBuiltIn, 0});
    interface.push_back(out);

    const uint32_t main = m.next++;
    spirv = {0x07230203, 0x00010000, 0, m.next, 0};
    Module::Add(spirv, OpCapability, {1});                      // Shader
    Module::Add(spirv, OpMemoryModel, {0, 1});                  // Logical, GLSL450
    spirv.push_back((uint32_t)(5 + interface.size()) << 16 | OpEntryPoint);
    spirv.insert(spirv.end(), {fragment ? 4u : 0u, main, 0x6E69616D, 0});     // "main"
    spirv.insert(spirv.end(), interface.begin(), interface.end());
    if (fragment) Module::Add(spirv, OpExecutionMode, {main, 7});       // OriginUpperLeft
    spirv.insert(spirv.end(), m.names.begin(), m.names.end());
    spirv.insert(spirv.end(), m.types.begin(), m.types.end());
    Module::Add(spirv, OpFunction, {nothing, main, 0, function});
    Module::Add(spirv, OpLabel, {begin});
    spirv.insert(spirv.end(), m.code.begin(), m.code.end());
    Module::Add(spirv, OpReturn, {});
    Module::Add(spirv, OpFunctionEnd, {});
    return true;
}
}   // namespace vita
