// SPDX-License-Identifier: GPL-3.0-or-later
// Post-processing and graphics mods' materials (runtime/gx/postprocess.cpp, included whole so its
// shader texts are in reach) in native GLSL: every built-in effect, and a made-up material with a 2D
// texture, an array and a cube map, both stages, handed to the test (main.cpp) through a stand-in for
// the backend. No game or recording draws a material in a test run, so this is their only check.
#include "gx/postprocess.cpp"

#include <functional>

std::function<void(GfxStage, const std::string& text)> g_postProcessingShader;   // main.cpp: each one's text

Config g_config;
namespace fs = std::filesystem;
std::filesystem::path Platform_UserDir() { return fs::temp_directory_path() / "recomparch_native_shader_test"; }
void Timebase_Freeze() {}
void Timebase_Thaw() {}
void Log_Write(int level, const std::string& text) { if (level >= 2) printf("%s\n", text.c_str()); }
GfxTexture* HiRes_TextureFromBytes(const std::string&) { return nullptr; }
GfxTexture* HiRes_LayeredFromBytes(const std::string&, bool, std::string&) { return nullptr; }
const GfxBackend* Gfx_Active() { return nullptr; }
bool Gfx_CompileShader(GfxStage stage, const std::string& source, const char*, std::vector<uint8_t>& code, std::string&)
{
    g_postProcessingShader(stage, source);
    code.assign(4, 0);
    return true;
}
GfxShader* Gfx_CreateShader(GfxStage, std::vector<uint8_t>&) { return reinterpret_cast<GfxShader*>(1); }
GfxTexture* Gfx_CreateTexture(uint32_t, uint32_t, uint32_t, GfxFormat, uint32_t, const void* const*) { return nullptr; }
GfxTexture* Gfx_CreateLayered(uint32_t, uint32_t, uint32_t, uint32_t, GfxFormat, uint32_t, const void* const*) { return nullptr; }
void Gfx_Release(GfxTexture*) {}
void Gfx_SetRenderTarget(GfxTexture*, GfxTexture*) {}
void Gfx_SetViewport(float, float, float, float) {}
void Gfx_SetScissor(int, int, int, int) {}
void Gfx_DrawQuad(const GfxDraw&) {}

// Hands every text to g_postProcessingShader in the current language; the number of effects
int PostProcessingTexts()
{
    // #include: a file of the user's Shaders folder that includes another
    std::error_code ignored;
    fs::create_directories(UserShaderDir(), ignored);
    // (its name isn't UTF-8: the bytes of an old editor's file; on Windows the letter they stand for, and
    // on macOS too, whose disks take UTF-8 names only)
    std::ofstream(UserShaderDir() / "outer.inc") << "#include <inn\xE9r.inc>\nfloat4 Outer() { return Inner() * 0.5; }\n";
#ifdef _WIN32
    const fs::path inner = L"inn\x00E9r.inc";
#elif defined(__APPLE__)
    const fs::path inner = PathFromUtf8("inn\xC3\xA9r.inc");
#else
    const fs::path inner = "inn\xE9r.inc";
#endif
    std::ofstream(UserShaderDir() / inner) << "float4 Inner() { return Sample(); }\n";
    s_passes.clear();
    int effects = 0;
    for (const BuiltInShader& shader : kBuiltInShaders)
        if (GetPass(shader.name)) effects++;
    Builtins at{};
    std::vector<uint32_t> optionAt;
    uint32_t size = 0;
    Compile(GfxStage::Pixel, ShaderHeader(GfxStage::Pixel, 7) + UniformBlock(nullptr, at, optionAt, size) + kPixelHeader +
                                 "  #include \"outer.inc\"\nvoid main() { SetOutput(Outer()); }\n", "an effect with #include");
    GraphicsModMaterial material;
    material.uniforms = "\tfloat STRENGTH;\n";
    material.samplers = { { "flat", 1, "x" }, { "layers", 0, "x" }, { "sky", 2, "x" }, { "none", 1, "" } };
    material.pixel = "void process_fragment(in DolphinFragmentInput frag_input, out DolphinFragmentOutput frag_output)\n{\n"
                     "    frag_output.main = texture(samp0, frag_input.tex0) * STRENGTH + texture(samp_flat, frag_input.tex0.xy)\n"
                     "        + textureLod(samp_layers, frag_input.tex0, 0.0) + texture(samp_sky, frag_input.tex0)\n"
                     "        + texelFetch(samp0, int3(1, 2, 0), 0) / float(textureSize(samp_sky, 0).x + textureSize(samp_layers, 0).z);\n}\n";
    Compile(GfxStage::Pixel, MaterialPixelShader(material), "a material");
    Compile(GfxStage::Vertex, MaterialVertexShader(material), "a material (vertex shader)");
    return effects;
}
