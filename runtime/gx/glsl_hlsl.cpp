// SPDX-License-Identifier: GPL-3.0-or-later
// GLSL to SPIR-V with glslang, SPIR-V to HLSL with SPIRV-Cross (glsl_hlsl.h). The glslang part
// follows Dolphin's VideoCommon/Spirv.cpp (CompileShaderToSPV): GLSL 4.50 core, Vulkan rules,
// one shader linked into a program of its own to get its SPIR-V.
#include "glsl_hlsl.h"

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <SPIRV/GlslangToSpv.h>
#include <spirv_hlsl.hpp>

#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>

namespace
{
std::mutex s_lock;   // (glslang's process-wide state: one compile at a time is plenty here)

// #include "name": the file from includeDir (Dolphin's ShaderIncluder, which reads the user's
// Shaders folder; the shaders built in include nothing)
class DirIncluder : public glslang::TShader::Includer
{
public:
    explicit DirIncluder(std::filesystem::path dir) : m_dir(std::move(dir)) {}
    IncludeResult* includeLocal(const char* name, const char*, size_t) override { return Load(name); }
    IncludeResult* includeSystem(const char* name, const char*, size_t) override { return Load(name); }
    void releaseInclude(IncludeResult* r) override
    {
        if (!r) return;
        delete static_cast<std::string*>(r->userData);
        delete r;
    }

private:
    IncludeResult* Load(const char* name)
    {
        if (m_dir.empty()) return nullptr;
        std::string n = name;
        std::filesystem::path p = m_dir / std::u8string(n.begin(), n.end());   // (the name is UTF-8)
        std::ifstream f(p, std::ios::binary);
        if (!f) return nullptr;
        std::ostringstream ss;
        ss << f.rdbuf();
        auto* text = new std::string(ss.str());
        std::u8string resolved = p.u8string();
        return new IncludeResult(std::string(resolved.begin(), resolved.end()), text->data(), text->size(), text);
    }
    std::filesystem::path m_dir;
};
}   // namespace

bool Glsl_ToHlsl(GfxStage stage, const std::string& glsl, const std::filesystem::path& includeDir, std::string& hlsl,
                 std::string& error)
{
    std::lock_guard g(s_lock);
    static bool init = glslang::InitializeProcess();   // (left for the process's end: Dolphin's atexit)
    if (!init)
    {
        error = "glslang couldn't start";
        return false;
    }
    // GLSL to SPIR-V
    const EShLanguage lang = stage == GfxStage::Vertex ? EShLangVertex : EShLangFragment;
    glslang::TShader shader(lang);
    const char* src = glsl.c_str();
    int len = (int)glsl.size();
    shader.setStringsWithLengths(&src, &len, 1);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
    const EShMessages messages = (EShMessages)(EShMsgDefault | EShMsgSpvRules | EShMsgVulkanRules);
    DirIncluder includer(includeDir);
    if (!shader.parse(GetDefaultResources(), 450, ECoreProfile, false, true, messages, includer))
    {
        error = shader.getInfoLog();
        return false;
    }
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(messages))
    {
        error = program.getInfoLog();
        return false;
    }
    std::vector<uint32_t> spirv;
    spv::SpvBuildLogger logger;
    glslang::SpvOptions options;
    options.disableOptimizer = true;   // (this glslang has no optimizer: built without SPIRV-Tools)
    glslang::GlslangToSpv(*program.getIntermediate(lang), spirv, &logger, &options);
    if (spirv.empty())
    {
        error = "no SPIR-V: " + logger.getAllMessages();
        return false;
    }

    // SPIR-V to HLSL, shader model 5 (what every backend compiles: vs_5_0 / ps_5_0). Clip space
    // left as written: Dolphin's post-processing vertex shader already writes D3D's (y up), the
    // one our HLSL shaders use on every backend.
    try
    {
        spirv_cross::CompilerHLSL cross(std::move(spirv));
        spirv_cross::CompilerHLSL::Options ho;
        ho.shader_model = 50;
        cross.set_hlsl_options(ho);
        spirv_cross::CompilerGLSL::Options co = cross.get_common_options();
        co.vertex.fixup_clipspace = false;
        co.vertex.flip_vert_y = false;
        cross.set_common_options(co);
        hlsl = cross.compile();
    }
    catch (const std::exception& e)
    {
        error = std::string("SPIRV-Cross: ") + e.what();
        return false;
    }
    return true;
}
