// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The shading language the GX shader generators write (shadergen.cpp, ubershader.cpp).
//
// The generators have one body of text for every backend, as Dolphin's do: the arithmetic is
// spelled the HLSL way (float4, lerp, frac...), and a header in front of GLSL text defines those
// names (Dolphin: SHADER_HEADER in VideoBackends/Vulkan/ShaderCompiler.cpp, CreateHeader in
// VideoBackends/OGL/ProgramShaderCache.cpp, both under "hlsl to glsl function translation"). What a
// #define can't bridge is written per language: inputs and outputs, constant blocks, textures, and
// the few places where HLSL converts a number to a truth value by itself.
//
//   HLSL        Direct3D 11, and every backend while native shaders are off (through vkd3d-shader)
//   GlslVulkan  GLSL 4.50 with Vulkan's rules, made into SPIR-V by glslang (native_shader.cpp)
//   GlslOpenGL  GLSL 4.50 core, given to the OpenGL driver as text
//
// The HLSL text never depends on any of this: Direct3D 11's shaders, and the cache files named by
// their text's hash, stay byte for byte what they were.
#include <cstdint>
#include <string>

enum class ShaderLanguage : uint8_t { HLSL, GlslVulkan, GlslOpenGL };

// Chosen once at start, before any shader is made and any compile thread runs (as g_pixelLighting)
extern ShaderLanguage g_shaderLanguage;
inline bool ShaderIsGlsl() { return g_shaderLanguage != ShaderLanguage::HLSL; }
// The backend takes a second blend source (GLSL only: a second output declared where the driver has
// no dual-source blending makes the shader invalid; HLSL's SV_Target1 is then just an unused target)
extern bool g_glslDualSource;
// Whether this run asks for native shaders (RECOMP_NATIVE_SHADERS=1). Off by default until they are
// proven on real drivers. Vulkan and OpenGL then don't need vkd3d-shader.
bool NativeShadersWanted();

// Text written once for both languages, with the places that differ marked @{HLSL@|GLSL@}:
// returns it with only this language's side of each mark. Marks don't nest.
std::string ShaderText(const char* markedText);

// ------------------------------------------------------------------------------- GLSL pieces
//
// Interface numbers both stages and the backends agree on. Vertex inputs use the vertex element's
// number (gfx.h GfxVtx_*) as their location.
enum : uint32_t
{
    kGlslVaryingColor0 = 0,         // and colour 1 at 1
    kGlslVaryingClipPosition = 2,
    kGlslVaryingNormal = 3,         // per-pixel lighting only
    kGlslVaryingViewPosition = 4,   // per-pixel lighting only
    kGlslVaryingTexture0 = 5,       // eight of them
};

// The text every GLSL shader starts with: the version, a line that tells the backend which vertex
// inputs and textures the shader has (native_shader.h ReadGlslInterface), the HLSL names, and the
// functions of kGlslD3DFunctions that `body` calls. `body` follows it.
std::string GlslShader(bool vertexStage, uint32_t vertexInputs, uint32_t textures, bool readsXf, const std::string& body);

// "layout(...) uniform <name>": the constant block's declaration line, without its brace
std::string GlslConstantBlock(bool vertexStage, const char* name);
// The XF memory as a buffer texture, and xfWord(i), one of its floats
std::string GlslXfBuffer(bool vertexStage);
// Texture i with its sampler, as SAMPLED(i), and TEXTURE_TYPE for a function's parameter
std::string GlslTextures(uint32_t textures);
// A GX vertex shader's outputs: gl_Position, the point size and clip distances where
// used, and the values the pixel shader interpolates
std::string GlslVertexOutputs(uint32_t texgenCount);
