// SPDX-License-Identifier: GPL-3.0-or-later
// The generated shaders in GLSL (runtime/gx/shader_language.h): every recorded shader key, both
// ubershaders and the utility quad's shaders (quad_shaders.h), post-processing (post_processing.cpp), in both dialects and in each setting that changes the text, compiled with glslang.
// Vulkan's go the way the program compiles them (native_shader.cpp, from several threads at once);
// OpenGL's are parsed with OpenGL's rules, since there the player's driver is the compiler.
// It also checks that turning GLSL on and off leaves the HLSL, Direct3D 11's text, as it was.
//
// Usage: recomparch_native_shader_test [folder with vs_keys.bin and ps_keys.bin] [every Nth key]
//   defaults: data/shadercache, 7
#include "native_shader.h"
#include "quad_shaders.h"
#include "shader_language.h"
#include "shadergen.h"
#include "ubershader.h"

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <thread>

// post_processing.cpp
extern std::function<void(GfxStage, const std::string&)> g_postProcessingShader;
int PostProcessingTexts();

static std::atomic<int> g_checks{ 0 }, g_fails{ 0 };

static void Check(bool ok, const std::string& what, const std::string& why = "")
{
    g_checks++;
    if (!ok && g_fails++ < 10) printf("FAIL %s: %s\n", what.c_str(), why.c_str());
}

struct Source
{
    GfxStage stage;
    std::string name, text;
};

template <typename Key>
static std::vector<Key> ReadKeys(const std::string& path)
{
    std::vector<Key> keys;
    if (FILE* f = fopen(path.c_str(), "rb"))
    {
        for (Key key; fread(&key, sizeof(key), 1, f) == 1;) keys.push_back(key);
        fclose(f);
    }
    return keys;
}

// A setting's shaders, as this moment's language and switches write them
static std::vector<Source> Generate(const std::vector<VSKey>& vs, const std::vector<PSKey>& ps, size_t every)
{
    std::vector<Source> sources;
    sources.push_back({ GfxStage::Vertex, "vertex ubershader", GenerateUberVertexShader() });
    sources.push_back({ GfxStage::Pixel, "pixel ubershader", GenerateUberPixelShader() });
    for (size_t i = 0; i < vs.size(); i += every) sources.push_back({ GfxStage::Vertex, "vs key " + std::to_string(i), GenerateVertexShader(vs[i]) });
    for (size_t i = 0; i < ps.size(); i += every)
    {
        PSKey key = ps[i];   // (the renderer gives every pixel shader the run's lighting setting)
        key.flags = (key.flags & ~(uint32_t)PSF_PIXEL_LIGHTING) | (g_pixelLighting ? PSF_PIXEL_LIGHTING : 0);
        sources.push_back({ GfxStage::Pixel, "ps key " + std::to_string(i), GeneratePixelShader(key) });
    }
    for (const char* entry : { "vsmain", "psclear", "pspokecolor", "pspokedepth", "psblit", "psreinterp", "pscopy" })
        sources.push_back({ *entry == 'v' ? GfxStage::Vertex : GfxStage::Pixel, std::string("utility quad ") + entry, QuadShaderText(entry) });
    for (const char* entry : { "psreinterpms", "psresolvedepth" })
        for (uint32_t samples : { 2u, 4u, 8u })
            sources.push_back({ GfxStage::Pixel, std::string("utility quad ") + entry + " x" + std::to_string(samples), QuadShaderText(entry, samples) });
    // what recorded keys seldom have: console-exact sampling, z freeze, dithering, every kind of fog
    for (uint32_t n = 0; n < 128 && !ps.empty(); n++)
    {
        PSKey key = ps[(n * 977) % ps.size()];
        key.numTevStages = 1 + n % 16;
        key.numTexGens = n % 9;
        key.numIndStages = n % 5;
        key.fogType = n % 32;
        key.zTexType = n % 16;
        key.perPixelDepth = (n >> 2) & 1;
        key.pixelFormat = n & 1;
        key.flags = ((n & 1) ? PSF_MANUAL_SAMPLING : 0) | ((n & 2) ? PSF_ZFREEZE | PSF_DITHER : 0) | ((n & 8) ? PSF_EARLY_Z : 0) |
                    ((n & 16) ? PSF_LOGIC_HELP | (12u << PSF_LOGIC_SHIFT) : 0) | (g_pixelLighting ? PSF_PIXEL_LIGHTING : 0);
        sources.push_back({ GfxStage::Pixel, "made-up ps key " + std::to_string(n), GeneratePixelShader(key) });
    }
    return sources;
}

static void CompileForVulkan(const Source& source)
{
    std::vector<uint8_t> code;
    std::string error;
    const bool ok = Native_CompileGlsl(source.stage, source.text, true, code, error);
    Check(ok, "Vulkan, " + source.name, error);
    if (!ok) return;
    Check(Native_CodeValid(code) && Native_Header(code).payloadBytes % 4 == 0, "code of " + source.name);
    // (the utility quad makes its vertices itself)
    const bool readsVertices = source.stage == GfxStage::Vertex && source.name.find("quad") == std::string::npos;
    Check((Native_Header(code).shaderInterface.vertexInputs != 0) == readsVertices, "vertex inputs of " + source.name);
    code.pop_back();
    Check(Native_IsCode(code) && !Native_CodeValid(code), "cut-off code of " + source.name);
}

static void ParseForOpenGL(const Source& source)
{
    glslang::TShader shader(source.stage == GfxStage::Vertex ? EShLangVertex : EShLangFragment);
    const char* text = source.text.c_str();
    shader.setStrings(&text, 1);
    const bool ok = shader.parse(GetDefaultResources(), 450, ECoreProfile, false, true, EShMsgDefault);
    Check(ok, "OpenGL, " + source.name, ok ? "" : shader.getInfoLog());
    // (glslang takes Vulkan's descriptor sets in OpenGL's GLSL; drivers don't have to)
    Check(source.text.find("(set = ") == std::string::npos && source.text.find(", set = ") == std::string::npos, "OpenGL without descriptor sets, " + source.name);
}

int main(int argc, char** argv)
{
    const std::string folder = argc > 1 ? argv[1] : "data/shadercache";
    const size_t every = argc > 2 ? (size_t)std::max(1, atoi(argv[2])) : 7;
    const std::vector<VSKey> vs = ReadKeys<VSKey>(folder + "/vs_keys.bin");
    const std::vector<PSKey> ps = ReadKeys<PSKey>(folder + "/ps_keys.bin");
    Check(!vs.empty() && !ps.empty(), "the key lists in " + folder);
    glslang::InitializeProcess();

    static const char* const kInterpolation[] = { "", "centroid " };
    for (int setting = 0; setting < 6; setting++)
    {
        g_pixelLighting = setting & 1;
        g_gxClipDistance = setting < 4;
        g_gxScalarTevMask = setting == 3;
        g_glslDualSource = setting != 2;
        g_interpModifier = kInterpolation[setting == 4];
        const std::vector<Source> hlslBefore = Generate(vs, ps, every * 5);
        for (ShaderLanguage language : { ShaderLanguage::GlslVulkan, ShaderLanguage::GlslOpenGL })
        {
            g_shaderLanguage = language;
            std::vector<Source> sources = Generate(vs, ps, every);
            if (setting == 0)
            {
                g_postProcessingShader = [&](GfxStage stage, const std::string& text) {
                    sources.push_back({ stage, "post-processing quad " + std::to_string(sources.size()), text });
                };
                Check(PostProcessingTexts() >= 40, "the built-in post-processing effects");
            }
            std::atomic<size_t> next{ 0 };
            std::vector<std::thread> threads;
            for (unsigned t = 0; t < std::clamp(std::thread::hardware_concurrency(), 2u, 8u); t++)
                threads.emplace_back([&] {
                    for (size_t i; (i = next++) < sources.size();)
                        language == ShaderLanguage::GlslVulkan ? CompileForVulkan(sources[i]) : ParseForOpenGL(sources[i]);
                });
            for (std::thread& thread : threads) thread.join();
        }
        g_shaderLanguage = ShaderLanguage::HLSL;
        const std::vector<Source> hlslAfter = Generate(vs, ps, every * 5);
        for (size_t i = 0; i < hlslBefore.size(); i++)
        {
            Check(hlslBefore[i].text == hlslAfter[i].text, "HLSL unchanged, " + hlslBefore[i].name);
            Check(!Native_IsGlsl(hlslAfter[i].text) && hlslAfter[i].text.find("@{") == std::string::npos, "HLSL without marks, " + hlslAfter[i].name);
        }
    }
    printf("native_shader_test: %d checks, %d failed\n", g_checks.load(), g_fails.load());
    return g_fails ? 1 : 0;
}
