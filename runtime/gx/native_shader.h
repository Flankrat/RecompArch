// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Shaders the Vulkan and OpenGL backends take in their own language (shader_language.h), without
// vkd3d-shader: GLSL into SPIR-V with glslang for Vulkan, and GLSL text as it is for OpenGL, whose
// driver compiles it.
//
// Both backends tell the two paths apart by the text and by the code: GLSL starts with "#version",
// and the code made from it with the header below, where vkd3d-shader's DXBC starts with "DXBC". So
// one run can mix them: whatever is still written in HLSL keeps going through vkd3d-shader.
#include "gfx.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// What a shader reads, from the "//@" line GlslShader (shader_language.cpp) writes into it
struct NativeShaderInterface
{
    uint32_t vertexInputs = 0;   // vertex elements (gfx.h GfxVtx_*); each one's location is its number
    uint32_t textures = 0;       // bit i: texture i with sampler i; and the kNative* bits below
    uint32_t readsXf = 0;        // the XF memory
};

enum : uint32_t
{
    kNativeTexture1UsesSampler0 = 1u << 16,   // texture 1 is read with sampler 0 (quad_shaders.cpp)
    // Vulkan: each texture and its sampler are one descriptor, at the texture's binding (the
    // post-processing shaders, whose sampler2D arguments can't be a texture and a sampler apart)
    kNativeCombinedSamplers = 1u << 17,
};

// Start of a native shader's code; the SPIR-V or the text follows
struct NativeShaderHeader
{
    char magic[4];   // "RSPV" SPIR-V, "RGLS" GLSL text
    uint32_t payloadBytes;
    NativeShaderInterface shaderInterface;
};

// Whether a shader's source is GLSL for the native path
bool Native_IsGlsl(const std::string& source);
// GLSL to code for a backend: SPIR-V for Vulkan, else the text. Thread-safe, and threads don't wait
// for each other.
bool Native_CompileGlsl(GfxStage stage, const std::string& glsl, bool toSpirv, std::vector<uint8_t>& code, std::string& error);

// Whether `code` is a native shader's (true for a cut-off one too; Native_CodeValid tells those)
bool Native_IsCode(const std::vector<uint8_t>& code);
bool Native_CodeValid(const std::vector<uint8_t>& code);
// The parts of valid code; the payload points into `code`
const NativeShaderHeader& Native_Header(const std::vector<uint8_t>& code);
inline const uint8_t* Native_Payload(const std::vector<uint8_t>& code) { return code.data() + sizeof(NativeShaderHeader); }

// The shader cache's name for Vulkan's native code. Goes up when the same GLSL would give other code
// (this file's format, glslang's version or options).
constexpr const char* kNativeVertexTag = "spirv1_vs", *kNativePixelTag = "spirv1_ps";
