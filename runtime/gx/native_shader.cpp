// Copyright 2022 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// GLSL to SPIR-V with glslang for the Vulkan backend's native shaders (native_shader.h), adapted
// for RecompArch from Dolphin 413bd3d VideoCommon/Spirv.cpp (CompileShaderToSPV).
// Modified for RecompArch (used here under GPL-2.0-or-later; see CREDITS.md): no includes, glslang's default limits, no optimizer (this
// program's glslang is built without SPIRV-Tools), and the code container of native_shader.h.
#include "native_shader.h"

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <SPIRV/GlslangToSpv.h>

#include <cstdio>
#include <cstring>

namespace
{
const char kSpirvMagic[4] = {'R', 'S', 'P', 'V'};
const char kGlslMagic[4] = {'R', 'G', 'L', 'S'};

// glslang's process-wide start (counted: glsl_hlsl.cpp starts it too), kept until the program ends
bool GlslangReady()
{
    static const bool ready = glslang::InitializeProcess();
    return ready;
}

bool CompileToSpirv(GfxStage stage, const std::string& glsl, std::vector<unsigned int>& spirv, std::string& error)
{
    if (!GlslangReady())
    {
        error = "glslang couldn't start";
        return false;
    }
    const EShLanguage language = stage == GfxStage::Vertex ? EShLangVertex : EShLangFragment;
    const EShMessages messages = (EShMessages)(EShMsgDefault | EShMsgSpvRules | EShMsgVulkanRules);
    const char* source = glsl.data();
    const int length = (int)glsl.size();
    // (the program is destroyed before the shader it holds: declared after it)
    glslang::TShader shader(language);
    glslang::TProgram program;
    shader.setStringsWithLengths(&source, &length, 1);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
    if (!shader.parse(GetDefaultResources(), 450, ECoreProfile, false, true, messages))
    {
        error = shader.getInfoLog();
        return false;
    }
    // one shader still has to be linked into a program of its own before it gives SPIR-V
    program.addShader(&shader);
    if (!program.link(messages) || !program.getIntermediate(language))
    {
        error = program.getInfoLog();
        return false;
    }
    spv::SpvBuildLogger logger;
    glslang::SpvOptions options;
    options.disableOptimizer = true;
    options.stripDebugInfo = true;
    glslang::GlslangToSpv(*program.getIntermediate(language), spirv, &logger, &options);
    if (spirv.empty()) error = "no SPIR-V: " + logger.getAllMessages();
    return !spirv.empty();
}

NativeShaderInterface ReadInterface(const std::string& glsl)
{
    NativeShaderInterface found;
    const size_t line = glsl.find("//@ stage=");
    const size_t inputs = line == std::string::npos ? line : glsl.find("inputs=", line);
    if (inputs != std::string::npos)
        std::sscanf(glsl.c_str() + inputs, "inputs=%x textures=%x xf=%u", &found.vertexInputs, &found.textures, &found.readsXf);
    return found;
}
}   // namespace

bool Native_IsGlsl(const std::string& source) { return source.compare(0, 8, "#version") == 0; }

bool Native_CompileGlsl(GfxStage stage, const std::string& glsl, bool toSpirv, std::vector<uint8_t>& code, std::string& error)
{
    std::vector<unsigned int> spirv;
    const void* payload = glsl.data();
    size_t payloadBytes = glsl.size();
    if (toSpirv)
    {
        if (!CompileToSpirv(stage, glsl, spirv, error)) return false;
        payload = spirv.data();
        payloadBytes = spirv.size() * sizeof(spirv[0]);
    }
    NativeShaderHeader header{};
    std::memcpy(header.magic, toSpirv ? kSpirvMagic : kGlslMagic, sizeof(header.magic));
    header.payloadBytes = (uint32_t)payloadBytes;
    header.shaderInterface = ReadInterface(glsl);
    code.resize(sizeof(header) + payloadBytes);
    std::memcpy(code.data(), &header, sizeof(header));
    std::memcpy(code.data() + sizeof(header), payload, payloadBytes);
    return true;
}

bool Native_IsCode(const std::vector<uint8_t>& code)
{
    return code.size() >= 4 && (std::memcmp(code.data(), kSpirvMagic, 4) == 0 || std::memcmp(code.data(), kGlslMagic, 4) == 0);
}

bool Native_CodeValid(const std::vector<uint8_t>& code)
{
    return Native_IsCode(code) && code.size() >= sizeof(NativeShaderHeader) &&
           code.size() == sizeof(NativeShaderHeader) + Native_Header(code).payloadBytes;
}

const NativeShaderHeader& Native_Header(const std::vector<uint8_t>& code)
{
    return *reinterpret_cast<const NativeShaderHeader*>(code.data());
}
