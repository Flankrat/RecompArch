// SPDX-License-Identifier: GPL-3.0-or-later
// Post-processing (postprocess.h), following Dolphin's VideoCommon/PostProcessing.cpp: the same
// shader header, uniform block, built-in values, option format and passes (the colour
// correction pass into an intermediate texture, then the user's shader), so Dolphin's shaders
// and any written for Dolphin run unchanged. Differences, and why:
// - The pictures are drawn at the XFB's size (the internal resolution), and the backend scales
//   the result into the window as before (Gfx_Present); Dolphin draws straight into the window.
//   So a shader's target and window resolution are its source's here.
// - Textures are sampler2D, not sampler2DArray (no stereoscopic 3D layers yet): texture() and
//   friends get wrappers taking Dolphin's float3 coordinates (the layer is dropped).
// - The intermediate texture is RGBA8, not RGBA16F (the backends have no float targets); the
//   colour correction pass writes gamma-space colours there, as Dolphin's does for SDR.
// - HDR output isn't there, so hdr_output and linear_space_output are 0.
#include "postprocess.h"
#include "gfx.h"
#include "glsl_hlsl.h"
#include "graphics_mods.h"
#include "hires.h"
#include "native_shader.h"
#include "shader_language.h"
#include "../config.h"
#include "../log.h"
#include "../cpu/cpu.h"   // (GuestTimeFreeze)
#include "../platform/platform.h"
#include "../platform/utf8_path.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace fs = std::filesystem;

namespace
{
// ------------------------------------------------------------------ the shaders' text
struct BuiltInShader
{
    const char* name;
    const unsigned char* data;
    size_t size;
};
#include "postprocess_shaders.inc"   // (kBuiltInShaders: cmake/postprocess_shaders.cmake)

// (Dolphin's s_default_pixel_shader_name. With no shader picked only this pass runs, as in
// Dolphin, which then never draws its s_empty_pixel_shader.)
const char kColorCorrection[] = "default_pre_post_process";

fs::path UserShaderDir() { return Platform_UserDir() / "shaders"; }
fs::path IniPath() { return Platform_UserDir() / "postprocess.ini"; }
// paths to and from UTF-8 text (names in config.ini and the log; an #include in a player's shader can
// be in another encoding)
std::string Utf8(const fs::path& p)
{
    std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}
fs::path FromUtf8(const std::string& s) { return PathFromForeign(s); }

// A shader's text: the user's .glsl of that name, else the built-in one (Dolphin's
// LoadShaderFromFile: the user's Shaders folder, then Sys). false: neither has it.
bool LoadCode(const std::string& name, std::string& code)
{
    std::error_code ec;
    fs::path user = UserShaderDir() / FromUtf8(name + ".glsl");
    if (fs::is_regular_file(user, ec))
    {
        std::ifstream f(user, std::ios::binary);
        std::ostringstream ss;
        ss << f.rdbuf();
        code = ss.str();
        return true;
    }
    for (const BuiltInShader& s : kBuiltInShaders)
        if (name == s.name)
        {
            code.assign((const char*)s.data, s.size);
            return true;
        }
    return false;
}

std::string Trim(std::string_view s)
{
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string_view::npos ? std::string() : std::string(s.substr(a, b - a + 1));
}
std::string Lower(std::string s)
{
    for (char& ch : s) ch = (char)tolower((unsigned char)ch);
    return s;
}
// Dolphin's TryParse for bools: true / false / 1 / 0 (any case)
bool ParseBool(const std::string& v, bool& out)
{
    std::string l = Lower(Trim(v));
    if (l == "true" || l == "1") out = true;
    else if (l == "false" || l == "0") out = false;
    else return false;
    return true;
}
// Dolphin's TryParseVector: comma-separated values; false (and nothing changed) if one isn't a number
template <typename T>
bool ParseVector(const std::string& v, std::vector<T>& out)
{
    std::vector<T> r;
    std::stringstream ss(v);
    std::string item;
    while (std::getline(ss, item, ','))
    {
        item = Trim(item);
        char* end = nullptr;
        T x;
        if constexpr (std::is_same_v<T, float>) x = strtof(item.c_str(), &end);
        else x = (T)strtol(item.c_str(), &end, 0);
        if (item.empty() || *end) return false;
        r.push_back(x);
    }
    out = std::move(r);
    return true;
}

// ------------------------------------------------------------------ options
// The [configuration] block of a shader (Dolphin's PostProcessingConfiguration::LoadOptions):
// sections [OptionBool], [OptionRangeFloat], [OptionRangeInteger] of key = value lines. Kept
// by option name, as Dolphin's std::map: the uniform block lists them in that order.
std::map<std::string, PPOption> ParseOptions(const std::string& code)
{
    std::map<std::string, PPOption> options;
    const std::string start = "[configuration]", end = "[/configuration]";
    size_t a = code.find(start), b = code.find(end);
    if (a == std::string::npos || b == std::string::npos) return options;
    std::istringstream in(code.substr(a + start.size(), b - a - start.size()));
    struct Section
    {
        std::string type;
        std::vector<std::pair<std::string, std::string>> lines;
    };
    std::vector<Section> sections;
    std::string line;
    while (std::getline(in, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (line[0] == '[')
        {
            size_t e = line.find(']');
            if (e != std::string::npos) sections.push_back({ line.substr(1, e - 1), {} });
        }
        else if (!sections.empty())
        {
            // (Dolphin's IniFile::ParseLine: key = value, trimmed, quotes around the value dropped)
            size_t eq = line.find('=');
            std::string key = Trim(line.substr(0, eq)), value = eq == std::string::npos ? "" : Trim(line.substr(eq + 1));
            if (value.size() >= 2 && value.front() == '"' && value.back() == '"') value = value.substr(1, value.size() - 2);
            if (!(key.empty() && value.empty())) sections.back().lines.emplace_back(key, value);
        }
    }
    for (const Section& s : sections)
    {
        PPOption o;
        if (s.type == "OptionBool") o.type = PPOption::Type::Bool;
        else if (s.type == "OptionRangeFloat") o.type = PPOption::Type::Float;
        else if (s.type == "OptionRangeInteger") o.type = PPOption::Type::Integer;
        for (const auto& [key, value] : s.lines)
        {
            if (key == "GUIName") o.guiName = value;
            else if (key == "OptionName") o.name = value;
            else if (key == "DependentOption") o.dependent = value;
            else if (key == "MinValue" || key == "MaxValue" || key == "DefaultValue" || key == "StepAmount")
            {
                std::vector<float>* f = key == "MinValue" ? &o.floatMin : key == "MaxValue" ? &o.floatMax
                                      : key == "DefaultValue" ? &o.floatValues : &o.floatStep;
                std::vector<int>* i = key == "MinValue" ? &o.intMin : key == "MaxValue" ? &o.intMax
                                    : key == "DefaultValue" ? &o.intValues : &o.intStep;
                if (o.type == PPOption::Type::Bool) ParseBool(value, o.boolValue);
                else if (o.type == PPOption::Type::Integer)
                {
                    ParseVector(value, *i);
                    if (i->size() > 4) i->resize(4);
                }
                else
                {
                    ParseVector(value, *f);
                    if (f->size() > 4) f->resize(4);
                }
            }
        }
        options[o.name] = o;
    }
    return options;
}

// postprocess.ini: [<shader>-options] sections of name = value lines (Dolphin keeps them in
// Dolphin.ini the same way). Read whole, as sections of lines in file order.
using Ini = std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>>;
std::mutex s_iniLock;
Ini ReadIni()
{
    Ini ini;
    std::ifstream f(IniPath());
    std::string line;
    while (std::getline(f, line))
    {
        line = Trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[' && line.back() == ']') ini.push_back({ line.substr(1, line.size() - 2), {} });
        else if (size_t eq = line.find('='); eq != std::string::npos && !ini.empty())
            ini.back().second.emplace_back(Trim(line.substr(0, eq)), Trim(line.substr(eq + 1)));
    }
    return ini;
}

// The saved values over the shader's defaults (Dolphin's LoadOptionsConfiguration)
void ApplySaved(const std::string& shader, std::map<std::string, PPOption>& options)
{
    Ini ini;
    {
        std::lock_guard g(s_iniLock);
        ini = ReadIni();
    }
    const std::string section = shader + "-options";
    for (const auto& [name, lines] : ini)
        if (name == section)
            for (const auto& [key, value] : lines)
            {
                auto it = options.find(key);
                if (it == options.end()) continue;
                PPOption& o = it->second;
                // (a list of another length than the shader's is taken as it is, as Dolphin)
                if (o.type == PPOption::Type::Bool) ParseBool(value, o.boolValue);
                else if (o.type == PPOption::Type::Integer) ParseVector(value, o.intValues);
                else ParseVector(value, o.floatValues);
            }
}

std::atomic<uint32_t> s_optionsGen{ 1 };   // bumped when postprocess.ini changes

// ------------------------------------------------------------------ the shaders' GLSL
// What Dolphin's backends put before every shader (VideoBackends/Vulkan/ShaderCompiler.cpp
// SHADER_HEADER): the resources' places, and HLSL's names. API_D3D whatever the backend, since all of
// ours keep Direct3D's way up.
const char kShaderHeaderNames[] = R"(#define ATTRIBUTE_LOCATION(x) layout(location = x)
#define FRAGMENT_OUTPUT_LOCATION(x) layout(location = x)
#define FRAGMENT_OUTPUT_LOCATION_INDEXED(x, y) layout(location = x, index = y)
#define VARYING_LOCATION(x) layout(location = x)
#define API_D3D 1
#define float2 vec2
#define float3 vec3
#define float4 vec4
#define uint2 uvec2
#define uint3 uvec3
#define uint4 uvec4
#define int2 ivec2
#define int3 ivec3
#define int4 ivec4
#define frac fract
#define lerp mix
)";

// The header for a stage and the textures its shader has (bit i: texture i). On the way to HLSL
// (glsl_hlsl.h) and on Vulkan it is Vulkan's GLSL: a uniform block in b0, samplers t0/s0 and up, or
// native_shader.h's bindings. OpenGL gets the driver's own GLSL.
std::string ShaderHeader(GfxStage stage, uint32_t textures)
{
    std::string s = "#version 450 core\n";
    const bool vulkanRules = g_shaderLanguage != ShaderLanguage::GlslOpenGL;
    if (ShaderIsGlsl())
        s += std::format("//@ stage={} inputs=0 textures={:x} xf=0\n", stage == GfxStage::Vertex ? "vertex" : "pixel",
                         textures | (textures ? kNativeCombinedSamplers : 0u));
    else
        s += "#extension GL_ARB_shading_language_include : enable\n";   // (ExpandIncludes for the others)
    s += kShaderHeaderNames;
    const int block = stage == GfxStage::Vertex ? 0 : 1;   // (the quad's constants go to both stages)
    if (g_shaderLanguage == ShaderLanguage::HLSL)
        s += "#define UBO_BINDING(packing, x) layout(packing, set = 0, binding = (x - 1))\n"
             "#define SAMPLER_BINDING(x) layout(set = 1, binding = x)\n";
    else if (vulkanRules)
        s += std::format("#define UBO_BINDING(packing, x) layout(packing, set = 0, binding = {})\n"
                         "#define SAMPLER_BINDING(x) layout(set = 0, binding = (3 + x))\n", block);
    else
        s += std::format("#define UBO_BINDING(packing, x) layout(packing, binding = {})\n"
                         "#define SAMPLER_BINDING(x) layout(binding = x)\n", block);
    if (vulkanRules) s += "#define gl_VertexID gl_VertexIndex\n#define gl_InstanceID gl_InstanceIndex\n";
    // (OpenGL: a program of one stage declares its built-in outputs)
    else if (stage == GfxStage::Vertex) s += "out gl_PerVertex { vec4 gl_Position; };\n";
    return s;
}

// #include "file" (or <file>) replaced by the file in the user's Shaders folder, as Dolphin's
// ShaderIncluder reads it: neither a driver nor native_shader.cpp takes includes. A file that isn't
// there stays an #include, which the compiler then reports.
std::string ExpandIncludes(const std::string& glsl, int depth = 0)
{
    if (glsl.find("#include") == std::string::npos || depth > 8) return glsl;
    std::istringstream lines(glsl);
    std::string out;
    for (std::string line; std::getline(lines, line);)
    {
        const size_t start = line.find_first_not_of(" \t");
        if (start != std::string::npos && line.compare(start, 8, "#include") == 0)
        {
            const size_t open = line.find_first_of("\"<", start + 8);
            const size_t close = open == std::string::npos ? open : line.find_first_of("\">", open + 1);
            if (close != std::string::npos)
                if (std::ifstream f(UserShaderDir() / FromUtf8(line.substr(open + 1, close - open - 1)), std::ios::binary); f)
                {
                    std::ostringstream text;
                    text << f.rdbuf();
                    out += ExpandIncludes(text.str(), depth + 1) + "\n";
                    continue;
                }
        }
        out += line + "\n";
    }
    return out;
}

// A std140 uniform block's layout as members are added (the offsets SPIR-V and so the HLSL
// cbuffer get): scalars on 4 bytes, two-component vectors on 8, three and four on 16
struct Std140
{
    uint32_t size = 0;
    uint32_t Add(uint32_t components)
    {
        uint32_t align = components == 1 ? 4 : components == 2 ? 8 : 16;
        size = (size + align - 1) & ~(align - 1);
        uint32_t at = size;
        size += components * 4;
        return at;
    }
};

// Where each built-in value is in the block (Dolphin's BuiltinUniforms)
struct Builtins
{
    uint32_t resolution, targetResolution, windowResolution, stereoViews, srcRect, srcLayer, time, graphicsApi,
        intermediary, resampling, correctColorSpace, gameColorSpace, correctGamma, gameGamma, sdrGammaSRGB,
        sdrCustomGamma, linearOutput, hdrOutput, hdrPaperWhite, hdrSdrWhite;
};

// The uniform block (Dolphin's GetUniformBufferHeader) and where its members are; options:
// the user shader's (nullptr: the colour correction pass's block, which has none)
std::string UniformBlock(const std::map<std::string, PPOption>* options, Builtins& b, std::vector<uint32_t>& optionAt,
                         uint32_t& size)
{
    Std140 l;
    std::string s = "UBO_BINDING(std140, 1) uniform PSBlock {\n";
    auto add = [&](const char* decl, uint32_t components) {
        s += std::format("  {};\n", decl);
        return l.Add(components);
    };
    b.resolution = add("float4 resolution", 4);
    b.targetResolution = add("float4 target_resolution", 4);
    b.windowResolution = add("float4 window_resolution", 4);
    b.stereoViews = add("int2 stereo_views", 2);
    b.srcRect = add("float4 src_rect", 4);
    b.srcLayer = add("int src_layer", 1);
    b.time = add("uint time", 1);
    b.graphicsApi = add("int graphics_api", 1);
    b.intermediary = add("int intermediary_buffer", 1);
    b.resampling = add("int resampling_method", 1);
    b.correctColorSpace = add("int correct_color_space", 1);
    b.gameColorSpace = add("int game_color_space", 1);
    b.correctGamma = add("int correct_gamma", 1);
    b.gameGamma = add("float game_gamma", 1);
    b.sdrGammaSRGB = add("int sdr_display_gamma_sRGB", 1);
    b.sdrCustomGamma = add("float sdr_display_custom_gamma", 1);
    b.linearOutput = add("int linear_space_output", 1);
    b.hdrOutput = add("int hdr_output", 1);
    b.hdrPaperWhite = add("float hdr_paper_white_nits", 1);
    b.hdrSdrWhite = add("float hdr_sdr_white_nits", 1);
    optionAt.clear();
    if (options)
    {
        s += "\n";
        // each option padded out to four components, as Dolphin does
        uint32_t unused = 1;
        for (const auto& [name, o] : *options)
        {
            uint32_t count = o.type == PPOption::Type::Bool ? 1
                           : o.type == PPOption::Type::Integer ? (uint32_t)std::max<size_t>(1, o.intValues.size())
                                                               : (uint32_t)std::max<size_t>(1, o.floatValues.size());
            const char* base = o.type == PPOption::Type::Float ? "float" : "int";
            optionAt.push_back(add(count == 1 ? std::format("{} {}", base, name).c_str()
                                              : std::format("{}{} {}", base, count, name).c_str(),
                                   count));
            for (uint32_t i = count; i < 4; i++) add(std::format("{} ubo_align_{}_", base, unused++).c_str(), 1);
        }
    }
    s += "};\n\n";
    size = (l.size + 15) & ~15u;
    return s;
}

// The pixel shader's header after the uniform block (Dolphin's GetHeader), with sampler2D
// instead of sampler2DArray: Dolphin's shaders sample with float3 coordinates (x, y, layer),
// so texture(), textureLod(), textureOffset(), texelFetch() and textureSize() take those and
// drop the layer (the wrappers are defined before the macros that send the calls to them)
const char kPixelHeader[] = R"(SAMPLER_BINDING(0) uniform sampler2D samp0;
SAMPLER_BINDING(1) uniform sampler2D samp1;
SAMPLER_BINDING(2) uniform sampler2D samp2;
VARYING_LOCATION(0) in float3 v_tex0;
FRAGMENT_OUTPUT_LOCATION(0) out float4 ocol0;

float4 _pp_texture(sampler2D s, float3 c) { return texture(s, c.xy); }
float4 _pp_texture(sampler2D s, float2 c) { return texture(s, c); }
float4 _pp_textureLod(sampler2D s, float3 c, float l) { return textureLod(s, c.xy, l); }
float4 _pp_textureLod(sampler2D s, float2 c, float l) { return textureLod(s, c, l); }
float4 _pp_texelFetch(sampler2D s, int3 c, int l) { return texelFetch(s, c.xy, l); }
float4 _pp_texelFetch(sampler2D s, int2 c, int l) { return texelFetch(s, c, l); }
int3 _pp_textureSize(sampler2D s, int l) { return int3(textureSize(s, l), 1); }
#define texture(s, c) _pp_texture(s, c)
#define textureLod(s, c, l) _pp_textureLod(s, c, l)
#define texelFetch(s, c, l) _pp_texelFetch(s, c, l)
#define textureSize(s, l) _pp_textureSize(s, l)
#define textureOffset(s, c, o) textureOffset(s, (c).xy, o)

float4 Sample() { return texture(samp0, v_tex0); }
float4 SampleLocation(float2 location) { return texture(samp0, float3(location, float(v_tex0.z))); }
// (stereoscopic 3D: layer 1, the right eye, is samp2; without stereo it's the same picture)
float4 SampleLayer(int layer) { return layer == 0 ? texture(samp0, v_tex0.xy) : texture(samp2, v_tex0.xy); }
#define SampleOffset(offset) textureOffset(samp0, v_tex0, offset)

float2 GetTargetResolution() { return target_resolution.xy; }
float2 GetInvTargetResolution() { return target_resolution.zw; }
float2 GetWindowResolution() { return window_resolution.xy; }
float2 GetInvWindowResolution() { return window_resolution.zw; }
float2 GetResolution() { return resolution.xy; }
float2 GetInvResolution() { return resolution.zw; }
float2 GetCoordinates() { return v_tex0.xy; }
float GetLayer() { return v_tex0.z; }
uint GetTime() { return time; }
void SetOutput(float4 color) { ocol0 = color; }

#define GetOption(x) (x)
#define OptionEnabled(x) ((x) != 0)
#define OptionDisabled(x) ((x) == 0)

)";

// Dolphin's GetVertexShaderBody (no geometry shader, D3D: nothing flipped): the full-screen
// triangle of vertices 0-2 (the fourth of our quad strip is off screen)
const char kVertexBody[] = R"(VARYING_LOCATION(0) out float3 v_tex0;
#define id gl_VertexID
#define opos gl_Position
void main() {
  v_tex0 = float3(float((id << 1) & 2), float(id & 2), 0.0f);
  opos = float4(v_tex0.xy * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
  v_tex0 = float3(src_rect.xy + (src_rect.zw * v_tex0.xy), float(src_layer));
}
)";

// ------------------------------------------------------------------ compiled passes (GPU thread)
struct Pass
{
    bool ok = false;
    GfxShader* vs = nullptr;
    GfxShader* ps = nullptr;
    Builtins at{};
    std::vector<uint32_t> optionAt;              // (in the options' order)
    std::map<std::string, PPOption> options;     // the shader's, with their defaults
    uint32_t size = 0;
};
std::unordered_map<std::string, Pass> s_passes;   // by shader name (kColorCorrection: that pass)

GfxShader* Compile(GfxStage stage, const std::string& glsl, const std::string& what)
{
    std::string hlsl, error;
    std::vector<uint8_t> code;
    if (ShaderIsGlsl())   // (native shaders: no HLSL in between)
    {
        if (Gfx_CompileShader(stage, ExpandIncludes(glsl), "main", code, error)) return Gfx_CreateShader(stage, code);
        LOG_ERROR("post-processing: {} doesn't compile:\n{}", what, error);
        return nullptr;
    }
    if (!Glsl_ToHlsl(stage, glsl, UserShaderDir(), hlsl, error))
    {
        LOG_ERROR("post-processing: {} doesn't compile:\n{}", what, error);
        return nullptr;
    }
    if (!Gfx_CompileShader(stage, hlsl, "main", code, error))
    {
        LOG_ERROR("post-processing: {} doesn't compile for this backend:\n{}\n--- the HLSL:\n{}", what, error, hlsl);
        return nullptr;
    }
    return Gfx_CreateShader(stage, code);
}

// The pass for a shader, compiled the first time it's asked for (Dolphin's CompilePixelShader /
// CompileVertexShader: the vertex shader gets the same uniform block). nullptr: it doesn't
// exist or doesn't compile (said once in the log).
const Pass* GetPass(const std::string& name)
{
    auto it = s_passes.find(name);
    if (it != s_passes.end()) return it->second.ok ? &it->second : nullptr;
    Pass& p = s_passes[name];
    const bool user = name != kColorCorrection;
    std::string code;
    if (!LoadCode(name, code))
    {
        LOG_ERROR("post-processing: no shader named {} (built in, or {}.glsl in {})", name, name, Utf8(UserShaderDir()));
        return nullptr;
    }
    // (the game's time stands still while this compiles, as for its own shaders: renderer.cpp)
    GuestTimeFreeze freeze;
    auto t0 = std::chrono::steady_clock::now();
    if (user) p.options = ParseOptions(code);
    std::string block = UniformBlock(user ? &p.options : nullptr, p.at, p.optionAt, p.size);
    p.ps = Compile(GfxStage::Pixel, ShaderHeader(GfxStage::Pixel, 7) + block + kPixelHeader + code, name);
    p.vs = p.ps ? Compile(GfxStage::Vertex, ShaderHeader(GfxStage::Vertex, 0) + block + kVertexBody, name + " (vertex shader)") : nullptr;
    p.ok = p.vs && p.ps;
    if (p.ok)
        LOG_INFO("post-processing: {} ready ({} options, {} ms)", name, p.options.size(),
                 std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
    return p.ok ? &p : nullptr;
}

// The constants of a pass (Dolphin's FillUniformBuffer), into buf
void FillConstants(const Pass& p, const std::map<std::string, PPOption>* values, GfxTexture* src, GfxTexture* dst,
                   bool intermediary, std::vector<uint8_t>& buf)
{
    static const auto start = std::chrono::steady_clock::now();
    const Config& c = g_config;
    buf.assign(p.size, 0);
    auto f = [&](uint32_t at, std::initializer_list<float> v) { memcpy(buf.data() + at, v.begin(), v.size() * 4); };
    auto i = [&](uint32_t at, std::initializer_list<int32_t> v) { memcpy(buf.data() + at, v.begin(), v.size() * 4); };
    const float sw = (float)src->w, sh = (float)src->h, dw = (float)dst->w, dh = (float)dst->h;
    f(p.at.resolution, { sw, sh, 1.0f / sw, 1.0f / sh });
    f(p.at.targetResolution, { dw, dh, 1.0f / dw, 1.0f / dh });
    f(p.at.windowResolution, { dw, dh, 1.0f / dw, 1.0f / dh });   // (drawn at the picture's size: see the top)
    i(p.at.stereoViews, { 1, 1 });
    f(p.at.srcRect, { 0.0f, 0.0f, 1.0f, 1.0f });
    i(p.at.srcLayer, { 0 });
    uint32_t ms = (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    memcpy(buf.data() + p.at.time, &ms, 4);
    // (Dolphin's APIType: OpenGL 0, D3D 1, Vulkan 2)
    const GfxBackend* b = Gfx_Active();
    const std::string api = b ? b->id : "";
    i(p.at.graphicsApi, { api == "opengl" ? 0 : api == "vulkan" ? 2 : 1 });
    i(p.at.intermediary, { intermediary ? 1 : 0 });
    i(p.at.resampling, { 0 });   // (Dolphin's Output Resampling: Default)
    i(p.at.correctColorSpace, { c.correctColorSpace ? 1 : 0 });
    i(p.at.gameColorSpace, { std::clamp(c.gameColorSpace, 0, 2) });
    i(p.at.correctGamma, { c.correctGamma ? 1 : 0 });
    f(p.at.gameGamma, { c.gameGamma });
    i(p.at.sdrGammaSRGB, { c.sdrDisplayGammaSRGB ? 1 : 0 });
    f(p.at.sdrCustomGamma, { c.sdrDisplayCustomGamma });
    i(p.at.linearOutput, { 0 });
    i(p.at.hdrOutput, { 0 });
    f(p.at.hdrPaperWhite, { 200.0f });   // (Dolphin's default paper white; no HDR here)
    f(p.at.hdrSdrWhite, { 80.0f });
    if (!values) return;
    size_t k = 0;
    for (const auto& [name, o] : *values)
    {
        if (k >= p.optionAt.size()) break;
        uint8_t* at = buf.data() + p.optionAt[k++];
        if (o.type == PPOption::Type::Bool)
        {
            int32_t v = o.boolValue ? 1 : 0;
            memcpy(at, &v, 4);
        }
        else if (o.type == PPOption::Type::Integer)
            memcpy(at, o.intValues.data(), std::min<size_t>(o.intValues.size(), 4) * 4);
        else
            memcpy(at, o.floatValues.data(), std::min<size_t>(o.floatValues.size(), 4) * 4);
    }
}

// One pass: src (t0 linear, t1 point, as Dolphin's samplers) into dst, filling it; right: the
// right eye's picture for SampleLayer(1) (t2; stereoscopic 3D), else src again
void Draw(const Pass& p, const std::vector<uint8_t>& constants, GfxTexture* src, GfxTexture* dst, GfxTexture* right = nullptr)
{
    Gfx_SetRenderTarget(dst, nullptr);
    Gfx_SetViewport(0, 0, (float)dst->w, (float)dst->h);
    Gfx_SetScissor(0, 0, (int)dst->w, (int)dst->h);
    GfxDraw d;
    d.vs = p.vs;
    d.ps = p.ps;
    d.topology = GfxTopology::QuadStrip;
    d.depth.func = 7;
    d.vsConstants = constants.data();
    d.vsConstantsSize = (uint32_t)constants.size();
    d.numTextures = 3;
    d.textures[0] = d.textures[1] = src;
    d.textures[2] = right ? right : src;
    d.samplers[0].minLinear = d.samplers[0].magLinear = d.samplers[0].mipLinear = 1;
    d.samplers[2] = d.samplers[0];
    Gfx_DrawQuad(d);
}

GfxTexture* Target(GfxTexture*& t, uint32_t w, uint32_t h)
{
    if (!t || t->w != w || t->h != h)
    {
        Gfx_Release(t);
        t = Gfx_CreateTexture(w, h, 1, GfxFormat::RGBA8, GfxTex_RenderTarget);
    }
    return t;
}

GfxTexture* s_out = nullptr;            // what's shown
GfxTexture* s_intermediary = nullptr;   // the colour correction's result, before the user's shader
GfxTexture* s_intermediaryR = nullptr;  // ... of the right eye (stereoscopic 3D: Anaglyph / Passive)

// The folder of the stereo mode's shaders (Dolphin's PostProcessing::LoadShader sub_dir:
// Anaglyph or Passive), "" for the others; and its shader when none is picked (Dolphin's
// default when the mode is chosen)
std::string StereoDir(int mode) { return mode == 3 ? "Anaglyph/" : mode == 4 ? "Passive/" : ""; }
std::string StereoDefault(int mode) { return mode == 3 ? "dubois" : mode == 4 ? "horizontal" : ""; }
std::string s_valuesShader;             // the shader s_values are for
uint32_t s_valuesGen = 0;
std::map<std::string, PPOption> s_values;   // its options with their values
std::vector<uint8_t> s_constants;
}   // namespace

std::vector<std::string> PostProcess_ShaderList(int stereoMode)
{
    // (the stereo mode's folder of shaders, or the shaders outside those folders)
    const std::string dir = StereoDir(stereoMode);
    std::vector<std::string> names;
    for (const BuiltInShader& s : kBuiltInShaders)
    {
        std::string n = s.name;
        if (dir.empty() ? n.find('/') == std::string::npos : n.rfind(dir, 0) == 0) names.push_back(n.substr(dir.size()));
    }
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(UserShaderDir() / dir, ec))
        if (e.path().extension() == ".glsl") names.push_back(Utf8(e.path().stem()));
    names.erase(std::remove(names.begin(), names.end(), kColorCorrection), names.end());
    std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) { return Lower(a) < Lower(b); });
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

std::vector<PPOption> PostProcess_LoadOptions(const std::string& shader)
{
    std::string code;
    if (shader.empty() || !LoadCode(shader, code)) return {};
    std::map<std::string, PPOption> options = ParseOptions(code);
    ApplySaved(shader, options);
    std::vector<PPOption> list;
    for (auto& [name, o] : options) list.push_back(std::move(o));
    return list;
}

// (Dolphin's SaveOptionsConfiguration: bools True / False, lists comma-separated)
void PostProcess_SaveOptions(const std::string& shader, const std::vector<PPOption>& options)
{
    std::lock_guard g(s_iniLock);
    Ini ini = ReadIni();
    const std::string section = shader + "-options";
    auto it = std::find_if(ini.begin(), ini.end(), [&](const auto& s) { return s.first == section; });
    if (it == ini.end()) it = ini.insert(ini.end(), { section, {} });
    it->second.clear();
    for (const PPOption& o : options)
    {
        std::string v;
        if (o.type == PPOption::Type::Bool) v = o.boolValue ? "True" : "False";
        else if (o.type == PPOption::Type::Integer)
            for (size_t i = 0; i < o.intValues.size(); i++) v += std::format("{}{}", i ? ", " : "", o.intValues[i]);
        else
            for (size_t i = 0; i < o.floatValues.size(); i++) v += std::format("{}{}", i ? ", " : "", o.floatValues[i]);
        it->second.emplace_back(o.name, v);
    }
    std::string text = "; post-processing shader options (Dolphin's <shader>-options sections)\n";
    for (const auto& [name, lines] : ini)
    {
        text += std::format("\n[{}]\n", name);
        for (const auto& [k, v] : lines) text += std::format("{} = {}\n", k, v);
    }
    fs::path path = IniPath(), tmp = path;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << text;
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec) LOG_WARN("post-processing: couldn't save {}: {}", Utf8(path), ec.message());
    s_optionsGen++;
}

void PostProcess_OptionsChanged() { s_optionsGen++; }

// (Dolphin's PostProcessing::BlitFromTexture: the colour correction pass when it's on, into an
// intermediate texture if the user's shader follows; then the user's shader)
GfxTexture* PostProcess_Apply(GfxTexture* src, GfxTexture* right)
{
    // test aids, over the settings at the first frame: RECOMP_PP_SHADER=<name>,
    // RECOMP_COLOR_CORRECTION=<color space 0-2> (both corrections on, with that colour space)
    static const bool testAids = [] {
        if (const char* s = getenv("RECOMP_PP_SHADER")) g_config.postProcessingShader = s;
        if (const char* s = getenv("RECOMP_COLOR_CORRECTION"))
        {
            g_config.correctColorSpace = g_config.correctGamma = true;
            g_config.gameColorSpace = std::clamp(atoi(s), 0, 2);
        }
        // RECOMP_PP_TEST_ALL=1: compile every shader there is now, and log which don't
        if (getenv("RECOMP_PP_TEST_ALL"))
        {
            std::vector<std::string> all = PostProcess_ShaderList(), failed;
            all.push_back(kColorCorrection);
            for (const std::string& n : all)
                if (!GetPass(n)) failed.push_back(n);
            LOG_INFO("post-processing test: {} of {} shaders compile{}", all.size() - failed.size(), all.size(),
                     failed.empty() ? "" : "; not: " + [&] {
                         std::string s;
                         for (const std::string& n : failed) s += (s.empty() ? "" : ", ") + n;
                         return s;
                     }());
        }
        return true;
    }();
    (void)testAids;
    const Config& c = g_config;
    // in the Anaglyph / Passive stereo modes the effect is one of that folder's shaders (Dolphin's
    // default for the mode when none is picked), and it gets both eyes' pictures
    const int stereo = right ? std::clamp(c.stereoMode, 0, 4) : 0;
    const std::string dir = StereoDir(stereo);
    std::string name = c.postProcessingShader;
    if (!dir.empty()) name = dir + (name.empty() ? StereoDefault(stereo) : name);
    // (an effect that isn't one of the mode's: its default, so both eyes are still put together)
    if (!dir.empty() && !GetPass(name)) name = dir + StereoDefault(stereo);
    const Pass* user = name.empty() ? nullptr : GetPass(name);
    const Pass* correct = c.correctColorSpace || c.correctGamma ? GetPass(kColorCorrection) : nullptr;
    if (!user && !correct) return src;
    if (user && (name != s_valuesShader || s_valuesGen != s_optionsGen))
    {
        // the shader's options with what postprocess.ini says now
        s_values = user->options;
        ApplySaved(name, s_values);
        s_valuesShader = name;
        s_valuesGen = s_optionsGen;
    }
    GfxTexture* out = Target(s_out, src->w, src->h);
    if (!out) return src;
    GfxTexture* from = src;
    GfxTexture* fromR = right;
    if (correct)
    {
        GfxTexture* to = user ? Target(s_intermediary, src->w, src->h) : out;
        if (!to) return src;
        FillConstants(*correct, nullptr, from, to, user != nullptr, s_constants);
        Draw(*correct, s_constants, from, to);
        from = to;
        // (the right eye's too, for the stereo shader that follows: each corrected on its own)
        if (right && user)
            if (GfxTexture* toR = Target(s_intermediaryR, right->w, right->h))
            {
                Draw(*correct, s_constants, right, toR);
                fromR = toR;
            }
    }
    if (user)
    {
        FillConstants(*user, &s_values, from, out, false, s_constants);
        Draw(*user, s_constants, from, out, fromR);
    }
    return out;
}

// ------------------------------------------------------------------ graphics mods' materials

namespace
{
// Dolphin's GeneratePostProcessUniformOutput: the built-in values, then the material's properties
std::string MaterialBlock(const GraphicsModMaterial& m)
{
    return "UBO_BINDING(std140, 1) uniform PSBlock {\n"
           "\tvec4 source_resolution;\n\tvec4 target_resolution;\n\tvec4 window_resolution;\n\tvec4 source_region;\n"
           "\tint source_layer;\n\tint source_layer_pad1;\n\tint source_layer_pad2;\n\tint source_layer_pad3;\n"
           "\tuint time;\n\tuint time_pad1;\n\tuint time_pad2;\n\tuint time_pad3;\n"
           "\tint graphics_api;\n\tint graphics_api_pad1;\n\tint graphics_api_pad2;\n\tint graphics_api_pad3;\n"
           "\tuint efb_scale;\n\tuint efb_scale_pad1;\n\tuint efb_scale_pad2;\n\tuint efb_scale_pad3;\n" +
           m.uniforms + "};\n";
}

// Which of the shader's samplers the material gives a texture (Dolphin's MaterialResource
// preprocessor settings, HAS_SAMPLER_<n>), and HAS_<name> for those (ShaderResource.cpp
// CompilePixelShader); with `declare`, the samplers too: samp_<name>, a sampler2D,
// sampler2DArray or samplerCube as the shader's sampler type says, at binding 1 + n (Dolphin's
// are at 8 + n, after the game's 8; here the copy is 0 and the rest are free)
std::string MaterialSamplers(const GraphicsModMaterial& m, bool declare)
{
    std::string s;
    for (size_t i = 0; i < m.samplers.size(); i++)
    {
        const GraphicsModMaterial::Sampler& smp = m.samplers[i];
        s += std::format("#define HAS_SAMPLER_{} {}\n", i, smp.file.empty() ? 0 : 1);
        const char* type = smp.type == 2 ? "samplerCube" : smp.type == 0 ? "sampler2DArray" : "sampler2D";
        if (declare) s += std::format("SAMPLER_BINDING({}) uniform {} samp_{};\n", i + 1, type, smp.name);
        s += std::format("#if HAS_SAMPLER_{} == 1\n#define HAS_{} 1\n#endif\n", i, smp.name);
    }
    return s;
}

// Dolphin's GeneratePostProcessingVertexShader (no geometry shader; the backends flip what Vulkan
// needs themselves, as for the other utility quads). The samplers' HAS_ defines are there too;
// the samplers themselves only in the pixel shader (no utility vertex shader here reads textures)
std::string MaterialVertexShader(const GraphicsModMaterial& m)
{
    std::string s = ShaderHeader(GfxStage::Vertex, 0) + MaterialBlock(m) + MaterialSamplers(m, false);
    s += "#define HAS_COLOR_0 0\n#define HAS_COLOR_1 0\n#define HAS_NORMAL 0\n#define HAS_BINORMAL 0\n#define HAS_TANGENT 0\n"
         "#define HAS_TEXTURE_COORD_0 1\n";
    for (int i = 1; i < 8; i++) s += std::format("#define HAS_TEXTURE_COORD_{} 0\n", i);
    s += "struct DolphinVertexInput\n{\n\tvec4 position;\n\tvec3 texture_coord_0;\n};\n\n"
         "struct DolphinVertexOutput\n{\n\tvec4 position;\n\tvec3 texture_coord_0;\n};\n\n"
         "void dolphin_process_emulated_vertex(in DolphinVertexInput vertex_input, out DolphinVertexOutput vertex_output)\n{\n"
         "\tvertex_output.position = vertex_input.position;\n\tvertex_output.texture_coord_0 = vertex_input.texture_coord_0;\n}\n";
    if (m.vertex.empty())
        s += "void process_vertex(in DolphinVertexInput vertex_input, out DolphinVertexOutput vertex_output)\n{\n"
             "\tdolphin_process_emulated_vertex(vertex_input, vertex_output);\n}\n";
    else
        s += m.vertex + "\n";
    s += "VARYING_LOCATION(0) out vec3 v_tex0;\n"
         "void main()\n{\n\tDolphinVertexInput vertex_input;\n"
         "\tvec3 vert = vec3(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2), 0.0f);\n"
         "\tvertex_input.position = vec4(vert.xy * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);\n"
         "\tvertex_input.texture_coord_0 = vec3(source_region.xy + (source_region.zw * vert.xy), 0.0f);\n"
         "\tDolphinVertexOutput vertex_output;\n\tprocess_vertex(vertex_input, vertex_output);\n"
         "\tgl_Position = vertex_output.position;\n\tv_tex0 = vertex_output.texture_coord_0;\n}\n";
    return s;
}

// Dolphin's GeneratePostProcessingPixelShader, with samp0 a sampler2D: Dolphin's is a
// sampler2DArray read with (x, y, layer) coordinates, so the calls take those and drop the layer,
// as the post-processing shaders' header does (kPixelHeader)
std::string MaterialPixelShader(const GraphicsModMaterial& m)
{
    // (texture 0 is the copy, then the material's)
    const uint32_t textures = (2u << std::min<size_t>(m.samplers.size(), 7)) - 1;
    std::string s = ShaderHeader(GfxStage::Pixel, textures) + MaterialBlock(m);
    s += "SAMPLER_BINDING(0) uniform sampler2D samp0;\n"
         "VARYING_LOCATION(0) in float3 v_tex0;\n"
         "FRAGMENT_OUTPUT_LOCATION(0) out vec4 ocol0;\n"
         "float4 _pp_texture(sampler2D s, float3 c) { return texture(s, c.xy); }\n"
         "float4 _pp_texture(sampler2D s, float2 c) { return texture(s, c); }\n"
         "float4 _pp_textureLod(sampler2D s, float3 c, float l) { return textureLod(s, c.xy, l); }\n"
         "float4 _pp_textureLod(sampler2D s, float2 c, float l) { return textureLod(s, c, l); }\n"
         "float4 _pp_texelFetch(sampler2D s, int3 c, int l) { return texelFetch(s, c.xy, l); }\n"
         "float4 _pp_texelFetch(sampler2D s, int2 c, int l) { return texelFetch(s, c, l); }\n"
         "int3 _pp_textureSize(sampler2D s, int l) { return int3(textureSize(s, l), 1); }\n"
         // (a material's cube map and array samplers: the same calls, passed on unchanged, so
         // the macros below, which every texture() call goes through, have an overload for them)
         "float4 _pp_texture(samplerCube s, float3 c) { return texture(s, c); }\n"
         "float4 _pp_texture(sampler2DArray s, float3 c) { return texture(s, c); }\n"
         "float4 _pp_textureLod(samplerCube s, float3 c, float l) { return textureLod(s, c, l); }\n"
         "float4 _pp_textureLod(sampler2DArray s, float3 c, float l) { return textureLod(s, c, l); }\n"
         "float4 _pp_texelFetch(sampler2DArray s, int3 c, int l) { return texelFetch(s, c, l); }\n"
         "int2 _pp_textureSize(samplerCube s, int l) { return textureSize(s, l); }\n"
         "int3 _pp_textureSize(sampler2DArray s, int l) { return textureSize(s, l); }\n"
         "#define texture(s, c) _pp_texture(s, c)\n"
         "#define textureLod(s, c, l) _pp_textureLod(s, c, l)\n"
         "#define texelFetch(s, c, l) _pp_texelFetch(s, c, l)\n"
         "#define textureSize(s, l) _pp_textureSize(s, l)\n"
         "struct DolphinFragmentInput\n{\n\tvec3 tex0;\n\n};\n\n"
         "struct DolphinFragmentOutput\n{\n\tvec4 main;\n};\n\n"
         "void dolphin_process_emulated_fragment(in DolphinFragmentInput frag_input, out DolphinFragmentOutput frag_output)\n{\n"
         "\tfrag_output.main = texture(samp0, frag_input.tex0);\n}\n";
    s += MaterialSamplers(m, true) + "\n";
    s += m.pixel + "\n";
    s += "void main()\n{\n\tDolphinFragmentInput frag_input;\n\tfrag_input.tex0 = v_tex0;\n"
         "\tDolphinFragmentOutput frag_output;\n\tprocess_fragment(frag_input, frag_output);\n\tocol0 = frag_output.main;\n}\n";
    return s;
}

struct MaterialShaders
{
    GfxShader* vs = nullptr;
    GfxShader* ps = nullptr;
    std::vector<GfxTexture*> textures;   // the material's samplers' (GraphicsModMaterial::samplers)
};
// 1x1 magenta of each sampler type ([type]: 0 2D array, 1 2D, 2 cube map): a sampler with no
// texture or one that can't be read
GfxTexture* s_invalidTexture[3] = {};

// Dolphin's CreateInvalidColorTexture / CreateInvalidArrayTexture / CreateInvalidCubemapTexture
// (Resources/InvalidTextures.cpp): the shader's sampler type needs a texture of that kind
GfxTexture* InvalidTexture(uint8_t type)
{
    if (type > 2) type = 1;
    if (!s_invalidTexture[type])
    {
        const uint8_t magenta[4] = { 255, 0, 255, 255 };
        const void* faces[6] = { magenta, magenta, magenta, magenta, magenta, magenta };
        s_invalidTexture[type] = type == 1 ? Gfx_CreateTexture(1, 1, 1, GfxFormat::RGBA8, 0, faces)
                               : type == 2 ? Gfx_CreateLayered(1, 1, 1, 6, GfxFormat::RGBA8, GfxTex_CubeMap, faces)
                                           : Gfx_CreateLayered(1, 1, 1, 1, GfxFormat::RGBA8, GfxTex_Array, faces);
    }
    return s_invalidTexture[type];
}
std::unordered_map<std::string, MaterialShaders> s_materials;   // by GraphicsModMaterial::key (null: doesn't compile)
std::vector<uint8_t> s_materialConstants;
}   // namespace

bool PostProcess_DrawMaterial(const GraphicsModMaterial& m, GfxTexture* src, GfxTexture* dst, uint32_t efbScale)
{
    auto it = s_materials.find(m.key);
    if (it == s_materials.end())
    {
        // (compiled the first time; the game's time stands still meanwhile, as for its own shaders)
        GuestTimeFreeze freeze;
        MaterialShaders sh;
        sh.ps = Compile(GfxStage::Pixel, MaterialPixelShader(m), "graphics mod material " + m.key);
        sh.vs = sh.ps ? Compile(GfxStage::Vertex, MaterialVertexShader(m), "graphics mod material " + m.key + " (vertex shader)") : nullptr;
        if (!sh.vs) sh.ps = nullptr;   // (both or neither; shaders are kept for the program's life)
        if (sh.ps) LOG_INFO("graphics mods: material {} ready", m.key);
        // its textures (Dolphin loads them with the material: TextureAndSamplerResource)
        for (const GraphicsModMaterial::Sampler& smp : m.samplers)
        {
            GfxTexture* t = nullptr;
            if (smp.type == 1)
            {
                t = smp.file.empty() ? nullptr : HiRes_TextureFromBytes(smp.file);
                if (!smp.file.empty() && !t)
                    LOG_WARN("graphics mods: material {}: the texture for samp_{} couldn't be read (not a .png or .dds "
                             "RecompArch reads); it samples magenta", m.key, smp.name);
            }
            else if (!smp.file.empty())
            {
                // a cube map or 2D array: only from a .dds (Dolphin's LoadTextureDataFromFile)
                std::string why;
                t = HiRes_LayeredFromBytes(smp.file, smp.type == 2, why);
                if (!t)
                    LOG_WARN("graphics mods: material {}: the {} for samp_{} couldn't be read ({}); it samples magenta", m.key,
                             smp.type == 2 ? "cube map" : "texture array", smp.name, why);
            }
            sh.textures.push_back(t ? t : InvalidTexture(smp.type));
        }
        it = s_materials.emplace(m.key, sh).first;
    }
    if (!it->second.ps) return false;
    // the uniforms as Dolphin's ApplyMaterialToCacheEntry fills them: the source and the target
    // are the copy's size (it's drawn over in place), the whole of it, layer 0, no time
    struct
    {
        float sourceRes[4], targetRes[4], windowRes[4], sourceRect[4];
        int32_t layer[4];
        uint32_t time[4];
        int32_t api[4];
        uint32_t efbScale[4];
    } u{};
    const float w = (float)src->w, h = (float)src->h;
    const float res[4] = { w, h, 1.0f / w, 1.0f / h };
    memcpy(u.sourceRes, res, sizeof(res));
    memcpy(u.targetRes, res, sizeof(res));
    memcpy(u.windowRes, res, sizeof(res));
    u.sourceRect[2] = u.sourceRect[3] = 1.0f;
    u.efbScale[0] = efbScale;
    s_materialConstants.resize(sizeof(u) + m.values.size());
    memcpy(s_materialConstants.data(), &u, sizeof(u));
    if (!m.values.empty()) memcpy(s_materialConstants.data() + sizeof(u), m.values.data(), m.values.size());
    Gfx_SetRenderTarget(dst, nullptr);
    Gfx_SetViewport(0, 0, (float)dst->w, (float)dst->h);
    Gfx_SetScissor(0, 0, (int)dst->w, (int)dst->h);
    GfxDraw d;
    d.vs = it->second.vs;
    d.ps = it->second.ps;
    d.topology = GfxTopology::QuadStrip;
    d.depth.func = 7;
    d.vsConstants = s_materialConstants.data();
    d.vsConstantsSize = (uint32_t)s_materialConstants.size();
    d.numTextures = 1;
    d.textures[0] = src;   // (a point sampler, as Dolphin's)
    // the material's textures with their samplers, after it (Dolphin's ApplyMaterialToCacheEntry
    // binds each at its sampler_index); all levels a texture has
    for (size_t i = 0; i < m.samplers.size() && i < it->second.textures.size(); i++)
    {
        const GraphicsModMaterial::Sampler& smp = m.samplers[i];
        GfxSampler& g = d.samplers[1 + i];
        g.u = (GfxAddress)smp.wrapU;
        g.v = (GfxAddress)smp.wrapV;
        g.minLinear = smp.minLinear;
        g.magLinear = smp.magLinear;
        g.mipLinear = smp.mipLinear;
        g.maxLod = 15.0f;
        d.textures[1 + i] = it->second.textures[i];
        d.numTextures = (uint32_t)(2 + i);
    }
    Gfx_DrawQuad(d);
    return true;
}
